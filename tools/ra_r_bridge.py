#!/usr/bin/env python3
r"""ra_r_bridge：RA_r 读写桥的 Python 库（P4；不含 NEKO 壳）。

一个实例 = 一个 Bridge 对象。读走 obs v7（实体/类型目录/地形区/生产/支援技能），
写走 ctrl v3（命令槽 + status/error/幂等），时间控制走同一 ctrl 块（paused/steps）。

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
        self._types = {}      # hash -> name（首次读到类型目录后缓存）
        self._types_neg = {}  # hash -> name（无符号键，便于负数 hash 查询）

    # ---------------- 连接 ----------------
    def attach(self) -> "Bridge":
        self._obs = obs.attach(self.instance)
        self._ctrl = cmd.attach(self.instance)
        return self

    @property
    def mapping_names(self):
        return {"obs": self._obs[0] if self._obs else None, "ctrl": self._ctrl[0] if self._ctrl else None}

    def version(self) -> int:
        return self._snap()["version"]

    def connected(self) -> bool:
        s = self._snap()
        return s["magic"] == obs.MAGIC and s["version"] == obs.VERSION

    # ---------------- 读取 ----------------
    def _snap(self) -> dict:
        if not self._obs:
            self.attach()
        return obs.snapshot(self._obs[1])

    def state(self, entities=False, limit=None, **filters) -> dict:
        """头部状态（帧号/资源/计数）；entities=True 时带上过滤后的实体表。"""
        s = self._snap()
        self._cache_types(s["types"])
        ps = obs.prodsupers(self._obs[1], types=s["types"])
        out = {k: s[k] for k in obs.HEADER}
        out.update({"prod_count": ps["prod_count"], "super_count": ps["super_count"]})
        if entities:
            ents = self._filter(s["entities"], **filters)
            out["entities_total"] = len(s["entities"])
            out["entities_filtered"] = len(ents)
            out["entities"] = ents[:limit] if limit else ents
        return out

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

    def canplace(self, type_name: str, house=-1, timeout=15.0, req="") -> dict:
        """一步到位：启动"能不能放这个建筑"的原生扫描 → 等完成 → 返回结果。

        返回含 state/place_scanned/place_ok/type_name/bbox/mask（mask 为 bytes，1 = 可放）。
        注意：掩码按**格坐标**索引（origin = place_origin_*），实体坐标要先过 cell_of()。
        """
        ack = self.cmd("canplace", type_name=type_name, house=house, req=req)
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

    def frame(self) -> int:
        return self._snap()["frame"]

    def in_match(self) -> bool:
        return bool(self._snap()["in_match"])

    def fps(self, seconds=3.0) -> float:
        a = self._snap()
        t0 = time.time()
        time.sleep(seconds)
        b = self._snap()
        return round((b["frame"] - a["frame"]) / max(1e-6, time.time() - t0), 2)

    # ---------------- 写入 ----------------
    def cmd(self, name, unit=0, target=0, cell=None, type_name="", house=-1, req="", wait=None,
            opcode=0) -> dict:
        if not self._ctrl:
            self.attach()
        if wait is None:
            wait = self.wait
        return cmd.send(self._ctrl[1], name, unit=unit, target=target, cell=cell or (0, 0),
                        type_name=type_name, house=house, req=req, wait=wait, opcode=opcode)

    def move(self, unit, x, y, **kw) -> dict:      return self.cmd("move", unit=unit, cell=(x, y), **kw)
    def attack(self, unit, target, **kw) -> dict:  return self.cmd("attack", unit=unit, target=target, **kw)
    def stop(self, unit, **kw) -> dict:            return self.cmd("stop", unit=unit, **kw)
    def deploy(self, unit, **kw) -> dict:          return self.cmd("deploy", unit=unit, **kw)
    def produce(self, type_name, house=-1, **kw) -> dict:
        return self.cmd("produce", type_name=type_name, house=house, **kw)
    def place(self, x, y, type_name="", house=-1, **kw) -> dict:
        return self.cmd("place", cell=(x, y), type_name=type_name, house=house, **kw)
    def raw(self, opcode, unit=0, **kw) -> dict:
        return self.cmd("raw", opcode=opcode, unit=unit, **kw)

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
