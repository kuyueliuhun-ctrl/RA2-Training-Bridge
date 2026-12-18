#!/usr/bin/env python3
r"""ra_r_bridge：RA_r 读写桥的 Python 库（P4；不含 NEKO 壳）。

一个实例对应一个 Bridge 对象。读侧支持的 obs 布局见 yr_observe.SUPPORTED_SIZES，
写走 ctrl v5（命令槽 + status/error/post_state/幂等），时间控制走同一 ctrl 块（paused/steps）。

5 行上手：
    from ra_r_bridge import Bridge
    b = Bridge(r"E:\RA_r\.local\instances\inst01").attach()
    print(b.state()["frame"], len(b.my_units()))
    print(b.terrain()["land"])
    print(b.produce("Allied Power Plant", wait=5)["status_text"])

注意：
- 类型名用**引擎显示名**（`Type->Name`，如 "Allied Power Plant"），可用 `b.find_types("power")` 查。
- 所有写接口默认带 `wait`（秒）：轮询该命令槽的 status，返回 `status/status_text/latency_ms`。
- 读取是 seqlock 一致性快照；地形区与生产段单独按偏移读，同样做一致性检查。
"""
import ctypes
import json
import os
import struct
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import yr_observe as obs      # noqa: E402
import yr_cmd as cmd          # noqa: E402

__all__ = ["Bridge", "RELATION"]


RELATION = {"self": 1, "ally": 2, "enemy": 3, "neutral": 4}
WHATAMI = {"unit": 1, "aircraft": 2, "building": 6, "infantry": 15}


class Bridge:
    def __init__(self, instance: str, wait: float = 5.0):
        self.instance = instance
        self.wait = wait
        self._obs = None      # (name, ptr)
        self._ctrl = None
        self._live = None     # (name, ptr)：极小存活段（R5，主段不可用时仍可用）
        self._obs_error = None
        self._types = {}      # hash -> name（首次读到类型目录后缓存）
        self._types_neg = {}  # hash -> name（无符号键，便于负数 hash 查询）

    # ---------------- 连接 ----------------
    def attach(self, allow_obs_missing: bool = True) -> "Bridge":
        """连上三段：存活段（总有）、观测主段（可缺，Obs=0 时它就不存在）、命令段。

        allow_obs_missing=True（默认）时主段缺失不抛异常，后续 state()/liveness() 会退到存活段。
        """
        self._live = obs.attach_live(self.instance)
        try:
            self._obs = obs.attach(self.instance)
            if not self.obs_ok():
                self._obs_error = "obs 段存在但未初始化/版本不符"
                if not allow_obs_missing:
                    raise SystemExit(self._obs_error)
        except SystemExit as ex:
            if not allow_obs_missing:
                raise
            self._obs = None
            self._obs_error = str(ex)
        self._ctrl = cmd.attach(self.instance)
        return self

    @property
    def mapping_names(self):
        return {"obs": self._obs[0] if self._obs else None,
                "ctrl": self._ctrl[0] if self._ctrl else None,
                "live": self._live[0] if self._live else None}

    def obs_ok(self) -> bool:
        """主段是否可用（magic/version 都对）。Obs=0 的实例这里返回 False。"""
        if not self._obs:
            return False
        s = obs.snapshot(self._obs[1])
        return s["magic"] == obs.MAGIC and s["version"] in obs.SUPPORTED_SIZES

    def version(self) -> int:
        if not self.obs_ok():
            return -1
        return obs.snapshot(self._obs[1])["version"]

    def connected(self) -> bool:
        return self.obs_ok()

    # ---------------- 存活旁路（v9 / R2 + R5） ----------------
    def alive(self, seconds: float = 0.0) -> dict:
        """存活段读取（不需要主段）：帧号/in_match/match_id/defeated/停更原因/是否在推进。

        主段失效（Obs=0、版本不符、暂停导致停更）时，这是唯一能判断"游戏还在不在推进"的口子。
        """
        if not self._live:
            self._live = obs.attach_live(self.instance)
        d = obs.live(self._live[1])
        if d is None:
            return {"error": "存活段未初始化"}
        if seconds > 0:
            f0, w0 = d["frame"], d["writer"]
            time.sleep(seconds)
            b = obs.live(self._live[1])
            if b:
                d = b
                d["frame_delta"] = b["frame"] - f0
                d["heartbeat_delta"] = b["writer"] - w0
                d["progressing"] = bool(b["frame"] > f0)
        d["obs_ok"] = self.obs_ok()
        # 与 liveness() 对齐：alive() 也要能直接判「在推进 / 停更及原因 / 进程没了」
        # （否则调用方拿到 raw 字段后还要自己算 verdict，正是 R2 想消灭的「静默失读」）
        age = d.get("age_ms")
        known_stop = d.get("reason") in (3, 4, 5, 6, 7)
        d["write_side_alive"] = obs._pid_alive(d.get("pid", 0))
        d["stalled"] = bool(age is not None and age > 1500 and not known_stop)
        if not d["write_side_alive"]:
            d["verdict"] = "gone"
        elif d["stalled"]:
            d["verdict"] = "stalled"
        elif d.get("state") == 1:
            d["verdict"] = "running"
        else:
            d["verdict"] = "write_side_ok"
        return d

    def liveness(self, stall_ms: int = 1500) -> dict:
        """一站式：写侧心跳是否在动 + 主段是否在更新 + 停更原因（R2）。"""
        out = obs.alive_report(self.instance, seconds=0.0, stall_ms=stall_ms)
        out["obs_ok"] = self.obs_ok()
        if self._obs_error:
            out["obs_error"] = self._obs_error
        return out

    # ---------------- 读取 ----------------
    def _snap(self) -> dict:
        if not self.obs_ok():
            raise RuntimeError("观测主段不可用（%s）；用 alive()/liveness() 走存活旁路"
                               % (self._obs_error or "obs not ready"))
        return obs.snapshot(self._obs[1])

    def state(self, entities=False, limit=None, **filters) -> dict:
        """头部状态（帧号/资源/计数）；entities=True 时带上过滤后的实体表。

        主段不可用（Obs=0 / 版本不符）时**不抛异常**，改为回存活旁路（R5）+ 明确原因（R2）。
        """
        if not self.obs_ok():
            lv = self.alive(seconds=0.0)
            return {"obs_unavailable": True,
                    "reason": self._obs_error or "obs disabled (Obs=0)",
                    "frame": lv.get("frame"), "in_match": lv.get("in_match"),
                    "match_id": lv.get("match_id"), "defeated": lv.get("defeated"),
                    "user_input_locked": None, "can_operate": False,
                    "live_state": lv.get("state"), "live_reason": lv.get("reason_name"),
                    "live": lv}
        s = self._snap()
        self._cache_types(s["types"])
        ps = obs.prodsupers(self._obs[1], types=s["types"])
        out = {k: s[k] for k in obs.HEADER}
        out["mode_name"] = s["mode_name"]        # v10（R7）：-1 = 读不到
        out["obs_houses"] = s["obs_houses"]
        out.update({"prod_count": ps["prod_count"], "super_count": ps["super_count"]})
        # v9：停更镜像（R2）+ 建造查询状态（R1）
        out["live"] = obs.live_mirror(self._obs[1])
        bs = obs.build(self._obs[1], want_mask=False)
        if bs:
            out.update({"build_state": bs["build_state"], "build_state_name": bs["state_name"],
                        "build_can": bs["build_can"], "build_cannot": bs["build_cannot"],
                        "build_temp": bs["build_temp"], "build_unknown": bs["build_unknown"],
                        "build_total": bs["build_total"], "build_scanned": bs["build_scanned"]})
        if entities:
            ents = self._filter(s["entities"], **filters)
            out["entities_total"] = len(s["entities"])
            out["entities_filtered"] = len(ents)
            out["entities"] = ents[:limit] if limit else ents
        return out

    def map_bounds(self) -> dict:
        """R9：引擎格坐标边界（闭区间，单位=格）。valid=False 时四个值不可用。"""
        s = self._snap()
        return {"valid": bool(s["map_bounds_valid"]),
                "min_x": s["map_min_x"], "min_y": s["map_min_y"],
                "max_x": s["map_max_x"], "max_y": s["map_max_y"]}

    def power_low(self) -> dict:
        """R13：断电累计。frames 单调递增；两次决策各取一次相减 = 期间真实断电帧数。"""
        s = self._snap()
        return {"frames": s["power_low_frames"], "streak": s["power_low_streak"],
                "last_frame": s["power_low_last_frame"],
                "now": s["power_drain"] > s["power_output"]}

    def entities(self, **filters) -> list:
        s = self._snap()
        self._cache_types(s["types"])
        return self._filter(s["entities"], **filters)

    def _filter(self, ents, relation=None, kind=None, house=None, alive=None, controllable=None,
                name=None, visible=None, is_building=None) -> list:
        if isinstance(relation, str):
            relation = RELATION.get(relation, relation)
        if isinstance(kind, str):
            kind = WHATAMI.get(kind, kind)
        out = ents
        if relation is not None:
            out = [e for e in out if e["relation"] == relation]
        if kind is not None:
            out = [e for e in out if e["whatami"] == kind]
        if house is not None:
            out = [e for e in out if e["house"] == house]
        if alive is not None:
            out = [e for e in out if bool(e["alive"]) == bool(alive)]
        if controllable is not None:
            out = [e for e in out if bool(e["controllable"]) == bool(controllable)]
        if visible is not None:
            out = [e for e in out if bool(e["visible"]) == bool(visible)]
        if is_building is not None:
            out = [e for e in out if bool(e["is_building"]) == bool(is_building)]
        if name:
            low = name.lower()
            out = [e for e in out if low in self.name_of(e).lower()]
        return out

    def _cache_types(self, types) -> None:
        for e in types:
            self._types[e["hash"]] = e["name"]
            self._types_neg[e["hash"] & 0xFFFFFFFF] = e["name"]

    def name_of(self, entity) -> str:
        """把实体的 type_hash 解析成类型显示名（不认识的返回 '?'）。"""
        h = entity.get("type_hash")
        if h is None:
            return "?"
        return self._types.get(h) or self._types_neg.get(h & 0xFFFFFFFF) or "?"

    def my_units(self, **kw) -> list:
        return self.entities(relation="self", alive=True, **kw)

    def enemy_units(self, **kw) -> list:
        return self.entities(relation="enemy", alive=True, **kw)

    def find(self, name_substring: str, **kw) -> list:
        return self.entities(name=name_substring, **kw)

    def find_types(self, substring: str, kind=None) -> list:
        """在类型目录里按子串查类型（返回 [{hash, name, kind}]）。"""
        s = self._snap()
        self._cache_types(s["types"])
        low = substring.lower()
        return [e for e in s["types"]
                if low in e["name"].lower() and (kind is None or e["kind"] == kind)]

    def production(self) -> dict:
        """生产队列 + 支援技能（含 type_name 解析）。"""
        s = self._snap()
        self._cache_types(s["types"])
        return obs.prodsupers(self._obs[1], types=s["types"])

    def supers(self, house=None, ready_only=False) -> list:
        out = self.production()["supers"]
        if house is not None:
            out = [e for e in out if e["house"] == house]
        if ready_only:
            out = [e for e in out if e["ready"]]
        return out

    def terrain(self, grid=False, changes=0) -> dict:
        """地形摘要（grid=True 时带整张格阵；changes=N 时带最近 N 条变化）。"""
        t = obs.terrain(self._obs[1], want_grid=True, want_hp=True, want_changes=changes)
        if t is None:
            return {"error": "地形区未写入（ObsTerrain=0 或尚未进局）"}
        out = obs.terrain_summary(t)
        if changes:
            out["changes"] = t.get("changes", [])
        if not grid:
            out.pop("cells", None)
        return out

    def terrain_cell(self, x: int, y: int) -> dict:
        t = obs.terrain(self._obs[1], want_grid=True, want_hp=True)
        if t is None:
            return {"error": "地形区未写入"}
        idx = obs.cell_at(t, x, y)
        if idx is None:
            return {"error": "格子越界", "cell": [x, y]}
        d = obs.decode_cell(t, t["cells"][idx])
        d["x"], d["y"] = x, y
        hp = [e for e in t.get("hp", []) if e["cell"] == idx]
        d["hp"] = hp[0]["hp"] if hp else None
        return d

    def terrain_changes(self, n=20) -> list:
        t = obs.terrain(self._obs[1], want_grid=False, want_hp=False, want_changes=n)
        return t.get("changes", []) if t else []

    # ---------------- 建筑放置查询（v8） ----------------
    @staticmethod
    def cell_of(entity, shift=8):
        """实体世界坐标（lepton，256/格）→ 格坐标 (cx, cy)。canplace/move 都用格坐标。"""
        return (entity["x"] >> shift, entity["y"] >> shift)

    def _name_of_hash(self, h: int) -> str:
        s = self._snap()
        self._cache_types(s["types"])
        return self._types.get(h) or self._types_neg.get(h & 0xFFFFFFFF) or "?"

    def place_state(self) -> dict:
        """放置查询的当前状态（不读掩码）：state 0 无 / 1 扫描中 / 2 完成 / 负 = 错误码。"""
        t = obs.place(self._obs[1], want_mask=False)
        if t is None:
            return {"error": "place 段不可读（需要 v8 DLL）"}
        out = {k: v for k, v in t.items() if k != "mask"}
        out["state"] = t["place_state"]          # 便于分支判断的别名
        out["state_name"] = t["state_name"]
        if t["place_type_hash"]:
            out["type_name"] = self._name_of_hash(t["place_type_hash"])
        return out

    def place_mask(self) -> dict:
        """整张可放掩码（mask 为 bytes，1 = 可放；行优先 i = y*width + x）。"""
        t = obs.place(self._obs[1], want_mask=True)
        return t if t is not None else {"error": "place 段不可读（需要 v8 DLL）"}

    def can_place(self, x: int, y: int):
        """(x,y) 能否放上次查询的建筑类型：True / False / None（越界或还没扫到）"""
        t = obs.place(self._obs[1], want_mask=True)
        if t is None:
            return None
        v = obs.place_cell(t, x, y)
        return None if v is None else bool(v)

    def canplace_wait(self, timeout=15.0) -> dict:
        t0 = time.time()
        while True:
            r = self.place_state()
            if "error" in r or r.get("state") == 2 or r.get("state", 0) < 0:
                return r
            if time.time() - t0 >= timeout:
                r["timeout"] = True
                return r
            time.sleep(0.05)

    def canmove(self, x: int, y: int, req: str = "") -> dict:
        """原生 MapClass::CoordinatesLegal(CellStruct)：1 = legal，-4 = invalid。"""
        return self.cmd("canmove", cell=(int(x), int(y)), req=req)

    def canplace(self, type_name: str, house=-1, timeout=15.0, req="") -> dict:
        """一步到位：启动"能不能放这个建筑"的原生扫描 → 等完成 → 返回结果。

        返回含 state/place_scanned/place_ok/type_name/bbox/mask（mask 为 bytes，1 = 可放）。
        注意：掩码按**格坐标**索引（origin = place_origin_*），实体坐标要先过 cell_of()。
        """
        ack = self.cmd("canplace", type_name=self._resolve_type(type_name), house=house, req=req)
        if ack.get("status") != 1:
            return {"error": ack}
        r = self.canplace_wait(timeout=timeout)
        if r.get("state") != 2:
            return {"ack": ack, **r}
        t = obs.place(self._obs[1], want_mask=True)
        if t is None:
            return {"error": "place 段不可读（需要 v8 DLL）"}
        mask = t.get("mask", b"")
        n = min(t["place_scanned"], len(mask))
        xs, ys, ok = [], [], 0
        for i in range(n):
            if mask[i]:
                ok += 1
                xs.append(i % t["place_width"])
                ys.append(i // t["place_width"])
        out = {k: v for k, v in t.items() if k != "mask"}
        out["state"] = t["place_state"]
        out["state_name"] = t["state_name"]
        out["mask"] = mask
        out["scanned_ok"] = ok
        if xs:
            out["bbox"] = {"x0": min(xs), "y0": min(ys), "x1": max(xs), "y1": max(ys)}
        if t["place_type_hash"]:
            out["type_name"] = self._name_of_hash(t["place_type_hash"])
        out["ack"] = ack
        return out

    # ---------------- 建造可用性（v9 / 需求 R1） ----------------
    def type_of(self, name_or_ini: str) -> dict:
        """在类型目录里按显示名 / INI 段名 / 前缀找类型。

        R6：返回的条目同时带 hash、ini_name（如 "GAPOWR"）、ini_id（列表次序）与 name（显示名），
        名字被截断时 name_truncated=1，训练侧仍能用 hash/INI 身份指代。
        """
        s = self._snap()
        self._cache_types(s["types"])
        want = name_or_ini.lower()
        rows = s["types"][: max(0, s["type_count"])]
        for t in rows:
            if t["name"].lower() == want or t["ini_name"].lower() == want:
                return dict(t)
        for t in rows:
            if want in t["name"].lower() or want in t["ini_name"].lower():
                return dict(t)
        return {}

    def _resolve_type(self, type_name: str) -> str:
        """把 INI 段名 / 显示名统一成**引擎显示名**（命令通道按 Fnv1a(Type->Name) 找类型）。

        R6：类型目录里每条都有 name（显示名）与 ini_name（INI 段名），所以训练侧两种写法都能用；
        没有主段（Obs=0）时只能原样透传（此时用显示名）。
        """
        if not type_name or not self.obs_ok():
            return type_name
        e = self.type_of(type_name)
        return e.get("name") or type_name

    def can_build(self, type_name: str, house=-1, req="") -> dict:
        """R1：给定类型的建造可用性三态（引擎原生 HouseClass::CanBuild）。

        返回字段：state = can 可造（引擎 1）/ cannot 不可造（引擎 0）/ temp 暂不可造（引擎 -1）/
        unknown 未知（超武之类没有建造对象）；reason 1 没有生产建筑 / 2 资金不足 /
        3 到上限或临时不可造 / 4 其它前置 / 9 无类型对象；fault 说明这次交互"谁的问题"（R4）：
        1 模型/调用方、2 引擎规则、3 框架配置、4 前置谓词说可以但引擎拒绝（训练侧没算准）。
        """
        t = self.type_of(type_name) if self.obs_ok() else {}
        ack = self.cmd("canbuild", type_name=self._resolve_type(type_name), house=house, req=req)
        if ack.get("status") != 1:
            return {"error": ack, "fault": ack.get("fault"), "fault_text": ack.get("fault_text")}
        lvl = ack.get("pre_state", 9)
        return {"type_name": t.get("name") or type_name,
                "ini_name": ack.get("type_ini_name") or t.get("ini_name"),
                "ini_id": ack.get("type_ini_id", t.get("ini_id")),
                "hash": ack.get("type_hash", t.get("hash")),
                "level": lvl,
                "state": {1: "can", 0: "cannot", -1: "temp", 9: "unknown"}.get(lvl, "unknown"),
                "reason": ack.get("pre_reason", 0),
                "reason_text": ack.get("pre_reason_text") or cmd.BUILD_REASON_TEXT.get(ack.get("pre_reason", 0), "?"),
                "fault": ack.get("fault"), "fault_text": ack.get("fault_text"),
                "ack": ack}

    def build_state(self) -> dict:
        """建造段当前状态（不读掩码）：state 0 无 / 1 扫描中 / 2 完成 / 负 = 错误码。"""
        t = obs.build(self._obs[1], want_mask=False)
        if t is None:
            return {"error": "建造段不可读（需要 v9 DLL）"}
        out = dict(t)
        out["state"] = t["build_state"]
        return out

    def build_table(self, house=-1, wait=True, timeout=20.0, req="") -> dict:
        """R1：整个类型目录的建造可用性（异步扫描 + 等就绪）。

        返回 state/state_name、计数（can/cannot/temp/unknown）、掩码，以及逐类型 entries。
        """
        ack = self.cmd("canbuild", type_name="", house=house, req=req)
        if ack.get("status") != 1:
            return {"error": ack}
        if wait:
            t0 = time.time()
            while True:
                st = obs.build(self._obs[1], want_mask=False)
                if st is None:
                    return {"error": "建造段不可读", "ack": ack}
                if st["build_state"] == 2 or st["build_state"] < 0 or time.time() - t0 >= timeout:
                    break
                time.sleep(0.05)
        s = self._snap()
        t = obs.build(self._obs[1], want_mask=True)
        out = {k: v for k, v in t.items() if k != "reason"}
        out["state"] = t["build_state"]
        out["state_name"] = t["state_name"]
        out["entries"] = obs.build_entries(t, s["types"])
        out["ack"] = ack
        return out

    def build_of(self, name_or_ini) -> dict:
        """从最近一次建造扫描里取单条裁定（按显示名/INI 段名/hash）。"""
        s = self._snap()
        t = obs.build(self._obs[1], want_mask=True)
        if t is None:
            return {"error": "建造段不可读"}
        key = name_or_ini
        if isinstance(name_or_ini, str) and self.obs_ok():
            e = self.type_of(name_or_ini)
            if e:
                key = e["hash"]
        row = obs.build_cell(t, s["types"], key)
        return row if row else {"error": "还没有裁定（可能扫描未到该下标）", "state": t["build_state"]}

    # ---------------- 原生侧栏（v11 / 需求 R1 正解） ----------------
    def sidebar(self) -> dict:
        """原侧栏 cameo 表 —— 训练侧要的 `sidebar_available`。

        **这是引擎自己算好的「现在能造什么」**，权威来源 `SidebarClass::Instance`（0x87F7E8）。

        重要：侧栏槽位**靠逐步造建筑解锁**（实测）：
          展开 MCV 前    count=0  tabs=[0,0,0,0]
          展开 MCV 后    count=1  tabs=[1,0,0,0]   ← 只有建造厂
          造出电厂后     count=3  tabs=[3,0,0,0]   ← 电厂/矿厂/兵营
          造出兵营+兵工厂 count=15 tabs=[5,3,4,3]  ← 四页全开

        所以「侧栏为空」通常是「还没展开 MCV」，不是桥坏了。
        返回项：abs_type/abs_type_name、index（类别内下标）、tab（页 0..3）、cameo（页内序号）、
        name/ini_name/hash（用类型字典解析出来的）。
        """
        if not self.obs_ok():
            return {"error": "obs 不可读"}
        s = obs.snapshot(self._obs[1])
        return obs.sidebar(self._obs[1], types=s["types"])

    def sidebar_types(self) -> list:
        """只返回可造类型的名字列表（`sidebar_available` 的扁平形态）。"""
        sb = self.sidebar()
        return [it.get("ini_name") or it.get("name") for it in sb.get("cameos", [])]

    # ---------------- Mission（v9 / 需求 R3 的通用承载） ----------------
    def swfire(self, sw_name: str, x: int, y: int, house=-1, **kw) -> dict:
        """开一次支援技能（R3 的 support_power，opcode 10）。

        参数：超武名（SuperWeaponTypeClass::Name，例如 Iron Curtain；obs 的 supers[] 里就是这个名字）、
        目标格 x,y、房号（-1 = 本机玩家）。回执 status：-36 该房没有这个超武、-37 未充能/挂起/被引擎拒；
        pre_state=1 表示"下发前我们确认它已充能"，若此时仍被拒 → fault=4（训练侧没算准）。
        """
        return self.cmd("swfire", unit=house, cell=(x, y), type_name=sw_name, **kw)

    def swfire2(self, sw_name: str, src, dst, post_name: str = "", **kw) -> dict:
        """PreClick 超武两段式（opcode 22）：src=起点格，dst=终点格。

        用于 Chrono Sphere / Chronolift：引擎把起点写进 SuperClass::ChronoMapCoords，ClickFire 的
        终点格才触发 Launch；当前只支持本机玩家。post_name 可指定配套的第二段超武类型名。
        """
        packed = ((int(dst[1]) & 0xFFFF) << 16) | (int(dst[0]) & 0xFFFF)
        return self.cmd("swfire2", unit=packed, cell=(int(src[0]), int(src[1])),
                        type_name=sw_name, type_name2=post_name, **kw)

    def swcharge(self, sw_name: str, house=-1, **kw) -> dict:
        """测试/训练辅助：把指定超武直接设为 ready（opcode 23）。"""
        return self.cmd("swcharge", type_name=sw_name, house=house, **kw)

    def super_of(self, sw_name: str, house=-1):
        """从 obs 的 supers[] 里取指定超武的当前状态（ready/charge_left/flags）。

        supers[] 里只有 type_hash，没有名字 ⇒ 先用类型目录把名字换成 hash 再匹配；
        同名不唯一时（R6 的老问题）返回第一条匹配，调用方可自带 hash。
        """
        t = self.type_of(sw_name) if self.obs_ok() else {}
        h = t.get("hash")
        for e in self.supers(house=house if house >= 0 else None):
            if h is not None and e.get("type_hash") == h:
                e = dict(e)
                e["name"] = t.get("name")
                e["ini_name"] = t.get("ini_name")
                return e
        return None

    def mission(self, unit, name_or_index, target=0, **kw) -> dict:
        """把单位任务设成 Mission 下标（guard/hunt/retreat/enter/capture/unload/repair/…）。

        名字表见 cmd.MISSIONS（与引擎 0x816CAC 的 32 条同名同序）。回执里带 fault/pre_state。
        """
        return self.cmd("mission", unit=unit, target=target, mission=name_or_index, **kw)

    # 逐个动作的别名（对应训练侧 21 个 action code；见 docs/action-mapping.md）
    def guard(self, unit, **kw):      return self.mission(unit, "Guard", **kw)
    def area_guard(self, unit, **kw): return self.mission(unit, "Area Guard", **kw)
    def hunt(self, unit, **kw):       return self.mission(unit, "Hunt", **kw)
    def retreat(self, unit, **kw):    return self.mission(unit, "Retreat", **kw)
    def enter(self, unit, target, **kw):   return self.mission(unit, "Enter", target=target, **kw)
    def capture(self, unit, target, **kw): return self.mission(unit, "Capture", target=target, **kw)
    def harvest(self, unit, **kw):    return self.mission(unit, "Harvest", **kw)
    def return_ore(self, unit, **kw): return self.mission(unit, "Return", **kw)
    def unload(self, unit, target=0, **kw): return self.mission(unit, "Unload", target=target, **kw)
    def repair(self, unit, target=0, **kw): return self.mission(unit, "Repair", target=target, **kw)

    def frame(self) -> int:
        return self.state()["frame"]

    def in_match(self) -> bool:
        return bool(self._snap()["in_match"])

    def user_input_locked(self) -> bool:
        """v12：战役 Lock/Unlock input（含模态/暂停）是否正在锁住玩家输入。"""
        return bool(self._snap()["user_input_locked"])

    def can_operate(self) -> bool:
        """v12：模型现在是否可以下发操作（in_match 且未锁、未败、未暂停）。"""
        return bool(self._snap()["can_operate"])

    def fps(self, seconds=3.0) -> float:
        a = self._snap()
        t0 = time.time()
        time.sleep(seconds)
        b = self._snap()
        return round((b["frame"] - a["frame"]) / max(1e-6, time.time() - t0), 2)

    # ---------------- 写入 ----------------
    def cmd(self, name, unit=0, target=0, cell=None, type_name="", house=-1, req="", wait=None,
            opcode=0, mission=None, raw_p1=None, raw_p2=None) -> dict:
        if not self._ctrl:
            self.attach()
        if wait is None:
            wait = self.wait
        return cmd.send(self._ctrl[1], name, unit=unit, target=target, cell=cell or (0, 0),
                        type_name=type_name, house=house, req=req, wait=wait, opcode=opcode,
                        mission=mission, raw_p1=raw_p1, raw_p2=raw_p2)

    def move(self, unit, x, y, **kw) -> dict:      return self.cmd("move", unit=unit, cell=(x, y), **kw)
    def attack(self, unit, target, **kw) -> dict:  return self.cmd("attack", unit=unit, target=target, **kw)
    def stop(self, unit, **kw) -> dict:            return self.cmd("stop", unit=unit, **kw)
    def deploy(self, unit, **kw) -> dict:
        """部署/展开目标（v14：载具 / 步兵 / 建筑；回执带 post_state / post_text / post_entity_id）。

        - Unit：MCV/可展开载具，可能产生新建筑（post_state=1 时 post_entity_id 可用）；
        - Infantry：GI/Guardian GI 部署或收起（TechnoClass::ClickedEvent(EventType::Deploy)）；
        - Building：切换主要建筑（ClickedEvent，失败时引擎侧兜底 Toggle/SetPrimaryFactory）。
        post_state: -1 不适用 / 0 没有产物 / 1 已确认新建筑 / 2 已受理但当前帧还看不到。
        步兵/建筑没有新建筑产物，通常回 2；训练侧读实体的 is_deployed / is_primary 确认。
        """
        return self.cmd("deploy", unit=unit, **kw)
    def produce(self, type_name, house=-1, legacy=False, **kw) -> dict:
        """生产入口。

        默认走 beginprod3：直接调用引擎 HouseClass::BeginProduction(0x4FA350)，
        由引擎自己扣钱、计时、排队、选工厂。旧 beginprod2 只保留作对照（legacy=True）。
        """
        if legacy:
            return self.beginprod2(type_name, house=house, **kw)
        return self.beginprod3(type_name, house=house, **kw)
    def place(self, x, y, type_name="", house=-1, **kw) -> dict:
        return self.cmd("place", cell=(x, y), type_name=self._resolve_type(type_name), house=house, **kw)
    def beginprod(self, type_name, house=-1, legacy=False, **kw) -> dict:
        """生产入口别名：默认走 beginprod3（引擎 BeginProduction）。

        legacy=True 时走旧 opcode 11：只设 HouseClass::Producing*TypeIndex，
        实测不产任何东西，仅保留作对照。

        返回 status：1 接受；-5 该类型不在这四类里；-7 类型不存在；-8 找不到房。

        默认转发到 beginprod3（引擎 BeginProduction）；旧路径用 legacy=True。
        """
        if legacy:
            return self.cmd("beginprod", type_name=self._resolve_type(type_name), house=house, **kw)
        return self.beginprod3(type_name, house=house, **kw)

    def clickcameo(self, cameo, house=-1, **kw) -> dict:
        """**复现「点侧栏 cameo」**（opcode 12 / v11）—— 真正的原版生产入口。

        内部调 SidebarClass::Activate(control)（虚表 vfn[33] = 0x6D1800 -> 0x6AC210），
        control = 202 + row*2 + col（yrpp/SidebarClass.h:60 ButtonID=202，2 列网格）。

        为什么这才是对的（用户手动操作 + TracePlay 实测）：
          点 cameo -> 该 cameo 的 BuildType::CurrentFactory 得到 FactoryClass
          -> prog 0..54，每 9 帧 +1 -> 到 54 时 susp 0->1 -> 释放产物 -> 工厂销毁
        而 HouseClass::Producing*TypeIndex 全程是 -1（设 index 是错的方向）。

        参数 cameo：页内序号 0..74（也可给完整 control，>=202 时不换算）。
        返回 status：1 = Activate 返回 true；-1 = Activate 返回 false（该位置没 cameo）。
        """
        return self.cmd("clickcameo", unit=cameo, house=house, **kw)

    # ---------------- 侧栏点击（v11：实测可用的原生生产入口） ----------------
    # 为什么用「点击」而不是直接调引擎函数（实测结论，2026-10-18）：
    #   * SidebarClass::Activate(control)（vfn[33]=0x6D1800）**不会**创建工厂——
    #     它处理的是标签页按钮（0xB07C48 的 ShapeButton，stride 0x60），
    #     对 cameo 只做状态查询后就早退（0x6AC2BC 的 cmp 0xCB..0xCF + 0x6AC33A 的索引计算）。
    #   * HouseClass::Producing*TypeIndex 实测全程 -1，手动设它**不产任何东西**。
    #   * 真正能启动生产的、我们验证过的方式：在 cameo 上发一次真实鼠标点击 ——
    #     引擎自己创建 FactoryClass（挂在 BuildType::CurrentFactory）、推进 prog 0..54、
    #     到 54 时 susp=1、释放产物后销毁工厂。
    #   * 点击必须满足两个条件：(1) 游戏窗口在前台；
    #     (2) 坐标是**客户区坐标**换算到屏幕（ClientToScreen），不是屏幕坐标直接给。
    # 坐标来源：StripClass::Location/Cameos 布局（yrpp ButtonID=202, pitch=(63,50)），
    #   但更稳的是直接用视觉格位（见 cameo_cell）。

    CAMEO_ORIGIN = (655, 268)   # 客户端坐标：侧栏第一个 cameo 格子左上角（实测）
    CAMEO_PITCH = (63, 50)
    CAMEO_SIZE = (60, 48)

    def cameoact(self, type_name, **kw) -> dict:
        """**无鼠标点击生产**（opcode 16，NEKO 的 by-type 语义）。

        直接调用侧栏 cameo 的 Action() 虚函数（0x6AAD00）——
        等价于玩家点击该 cameo，但完全不碰鼠标。
        按**类型名**定位 cameo（引擎侧用 Fnv1a 哈希匹配），不依赖索引。
        """
        return self.cmd("cameoact", unit=-1, type_name=type_name, **kw)

    def resolve_type(self, type_name: str) -> dict:
        """按 INI 段名或显示名解析类型身份；**不读侧栏 BuildType**。

        返回类型目录里的 name/hash/ini_name/ini_id/kind；找不到返回 {error:...}。
        训练侧应以 ini_name（或 hash+ini_id）作为主键；显示名只作别名。
        """
        e = self.type_of(type_name) if self.obs_ok() else {}
        if not e:
            return {"error": "type_not_found", "query": type_name}
        return dict(e)

    def build(self, type_name, house=-1, **kw) -> dict:
        """模型唯一生产入口：按类型名/INI 名生产，由 native 自动选工厂。

        不读 BuildType、不关心 tab/cameo、也不要求模型判断哪些能并行：
        native beginprod3 用 WhatAmI + BuildingTypeClass::BuildCat 选生产入口；
        building 与 defense 是两条 lane，可以同时生产。
        """
        e = self.resolve_type(type_name)
        r = self.beginprod3(type_name, house=house, **kw)
        r["resolved_type"] = e
        return r

    def beginprod3(self, type_name, house=-1, **kw) -> dict:
        """**引擎原生生产入口**（opcode 24）：HouseClass::BeginProduction(0x4FA350)。

        这是原版侧栏点击最终进入的函数。native 只传 AbstractType + 类型索引 +
        防御线标志；引擎自己创建 FactoryClass、扣钱、计时、排队、完工。
        不读 BuildType、不碰 cameo、不模拟鼠标。
        """
        return self.cmd("beginprod3", type_name=self._resolve_type(type_name), house=house, **kw)

    def beginprod2(self, type_name, house=-1, **kw) -> dict:
        """**旧的无鼠标旁路**（opcode 14，保留对照）。

        路径：HouseClass::Primary_For* -> FactoryClass -> DemandProduction -> StartProduction。
        它不扣钱、不计时（自行推进度），仅用于排查；默认生产请用 beginprod3。
        """
        return self.cmd("beginprod2", type_name=self._resolve_type(type_name), house=house, **kw)

    def cameo_cell(self, idx):
        """页内 cameo 序号 -> 客户端坐标（格子中心）。实测网格 2 列 × N 行。"""
        row, col = divmod(int(idx), 2)
        ox, oy = self.CAMEO_ORIGIN
        px, py = self.CAMEO_PITCH
        w, h = self.CAMEO_SIZE
        return (ox + col * px + w // 2, oy + row * py + h // 2)

    def _click_client(self, cx, cy, front=True):
        """在游戏窗口客户区坐标 (cx,cy) 发一次真实鼠标点击。"""
        import ctypes
        from ctypes import wintypes
        u32 = ctypes.WinDLL('user32', use_last_error=True)
        hwnd = u32.FindWindowA(None, b"Yuri's Revenge")
        if not hwnd:
            return {'error': '找不到游戏窗口' }
        if front:
            u32.SetForegroundWindow(hwnd)
            import time as _t; _t.sleep(0.35)
        pt = wintypes.POINT(0, 0)
        u32.ClientToScreen(hwnd, ctypes.byref(pt))
        u32.SetCursorPos(pt.x + cx, pt.y + cy)
        import time as _t2; _t2.sleep(0.12)
        u32.mouse_event(0x0002, 0, 0, 0, None)   # LEFTDOWN
        _t2.sleep(0.06)
        u32.mouse_event(0x0004, 0, 0, 0, None)   # LEFTUP
        return {'ok': True, 'client': (cx, cy), 'screen': (pt.x + cx, pt.y + cy)}

    def click_cameo(self, idx, wait=1.2):
        """点侧栏第 idx 个 cameo（页内序号 0..74），走引擎原生生产路径。

        实测：点下去后引擎立刻创建 FactoryClass，prog 0→54（约 9 帧/步）。
        返回点击结果；用 production() / sidebar() 观察效果。
        """
        cx, cy = self.cameo_cell(idx)
        return self._click_client(cx, cy)

    def raw(self, opcode, unit=0, p1=None, p2=None, **kw) -> dict:
        """直接投递 opcode（排查/演练用；p1/p2 可显式给）。"""
        if not self._ctrl:
            self.attach()
        return self.cmd("raw", opcode=opcode, unit=unit, raw_p1=p1, raw_p2=p2, **kw)

    # 时间控制（同一 ctrl 块）
    def pause(self) -> dict:
        if not self._ctrl:
            self.attach()
        cmd.ctypes.memmove(self._ctrl[1] + 8, struct.pack("<l", 1), 4)          # paused
        cmd.ctypes.memmove(self._ctrl[1] + 12, struct.pack("<l", 0), 4)         # steps
        return {"paused": 1}

    def resume(self) -> dict:
        if not self._ctrl:
            self.attach()
        cmd.ctypes.memmove(self._ctrl[1] + 8, struct.pack("<l", 0), 4)
        cmd.ctypes.memmove(self._ctrl[1] + 12, struct.pack("<l", 0), 4)
        return {"paused": 0}

    def step(self, frames=1, wait=True, timeout=10.0) -> dict:
        if not self._ctrl:
            self.attach()
        f0 = cmd.load(self._ctrl[1])["frames_ran"]
        cmd.ctypes.memmove(self._ctrl[1] + 8, struct.pack("<l", 1), 4)
        cmd.ctypes.memmove(self._ctrl[1] + 12, struct.pack("<l", int(frames)), 4)
        if not wait:
            return {"paused": 1, "steps": int(frames)}
        t0 = time.time()
        while time.time() - t0 < timeout:
            d = cmd.load(self._ctrl[1])
            if d["frames_ran"] >= f0 + frames and d["steps"] <= 0:
                return {"paused": 1, "ran": d["frames_ran"] - f0, "seconds": round(time.time() - t0, 3)}
            time.sleep(0.001)
        return {"error": "step 超时", "frames_ran": cmd.load(self._ctrl[1])["frames_ran"]}

    # ---------------- 组合 ----------------
    def wait_frames(self, n, timeout=30.0, poll=0.002) -> bool:
        f0 = self.frame()
        t0 = time.time()
        while time.time() - t0 < timeout:
            if self.frame() - f0 >= n:
                return True
            time.sleep(poll)
        return False

    def wait_for(self, pred, timeout=10.0, poll=0.002):
        t0 = time.time()
        while time.time() - t0 < timeout:
            s = self.state()
            if pred(s):
                return True
            time.sleep(poll)
        return False

    def deploy_my_mcv(self, **kw) -> dict:
        """找本机可展开单位（MCV：cap_flags b1）并展开。"""
        for e in self.my_units():
            if e["cap_flags"] & 2 and not e["is_building"]:
                return self.deploy(e["id"], **kw)
        return {"error": "没找到可展开的 MCV"}

    def snapshot_json(self, **kw) -> str:
        return json.dumps(self.state(entities=True, limit=kw.pop("limit", 0) or None, **kw),
                          ensure_ascii=False, default=str)
