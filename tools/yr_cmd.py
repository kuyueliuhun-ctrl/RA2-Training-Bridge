#!/usr/bin/env python3
"""向实例下命令（ctrl v5：兼容视图 + 扩展视图，带 status/done_frame/error 回填与幂等键）。

用法：
  py -3 tools/yr_cmd.py --instance .local/instances/inst01 status
  py -3 tools/yr_cmd.py --instance .local/instances/inst01 stop     --unit 12 --wait 2
  py -3 tools/yr_cmd.py --instance .local/instances/inst01 move     --unit 12 --cell 42 30 --wait 2
  py -3 tools/yr_cmd.py --instance .local/instances/inst01 attack   --unit 12 --target 33 --wait 2
  py -3 tools/yr_cmd.py --instance .local/instances/inst01 produce  --type GAPOWR --wait 3
  py -3 tools/yr_cmd.py --instance .local/instances/inst01 place    --cell 30 30 --wait 3
  py -3 tools/yr_cmd.py --instance .local/instances/inst01 raw --opcode 99 --unit 12 --wait 2
  py -3 tools/yr_cmd.py ... stop --unit 12 --req demo-1        # 同 req 重复投递只执行一次（幂等）
  py -3 tools/yr_cmd.py ... deploy --unit 3 --req demo-2 --wait 1

布局（与 docs/bridge-protocol.md §6 对应；c 端只读本文件的契约测试在 tools/protocol_contract.py）：
  prefix: 2×u32 + 12×long      legacy[16][5]      slots[16]（16×long + 64s type_id + 24s ini_name + 64s error）
  末尾: last_status, idempotent_hits, last_fault

ctrl v5（2026-10-19）：v4 + post_state/post_entity_id（R11 deploy 后置状态）。
旧脚本只按 legacy 视图读写仍然有效；扩展视图槽从 208 B 变成 216 B。
"""
import argparse
import ctypes
import json
import os
import struct
import sys
import time

from ctypes import wintypes as wt

k32 = ctypes.WinDLL("kernel32", use_last_error=True)
k32.CreateFileMappingA.restype = wt.HANDLE
k32.CreateFileMappingA.argtypes = [wt.HANDLE, ctypes.c_void_p, wt.DWORD, wt.DWORD, wt.DWORD, ctypes.c_char_p]
k32.MapViewOfFile.restype = ctypes.c_void_p
k32.MapViewOfFile.argtypes = [wt.HANDLE, wt.DWORD, wt.DWORD, wt.DWORD, ctypes.c_size_t]

MAGIC = 0x43724152
VERSION = 5
SLOTS = 16
FLDS = ["magic", "version", "paused", "steps", "frames_ran", "current_frame", "unused", "match_id",
        "seed", "start_frame", "in_match", "cmd_write", "cmd_done", "cmd_err"]
# 每槽 16×long + type_id[64] + type_ini_name[24] + error[64] = 216 B（ctrl v5；
# R4 归属 + R6 类型身份 + R11 deploy 后置状态）
SLOT_BODY = "llllllllllllllll64s24s64s"
SLOT_FMT = "<" + SLOT_BODY
SLOT_SIZE = struct.calcsize(SLOT_FMT)
PLAN_MAGIC = 0x50724152
PLAN_VERSION = 1
PLAN_BANKS = 2
PLAN_CAPACITY = 1024
PLAN_HEADER = struct.Struct("<5I3i")  # ABI, match, published, consumed
PLAN_BANK = struct.Struct("<8i")      # ticket, match, count, source, first_seq, issued, error, completed
PLAN_STRIDE = PLAN_BANK.size + PLAN_CAPACITY * SLOT_SIZE
PLAN_SIZE = PLAN_HEADER.size + PLAN_BANKS * PLAN_STRIDE
PLAN_ABI = (PLAN_MAGIC, PLAN_VERSION, PLAN_SIZE, PLAN_CAPACITY, PLAN_BANKS)
SLOT_FIELDS = ["seq", "opcode", "entity_id", "p1", "p2", "req_lo", "req_hi", "type_hash",
               "status", "done_frame", "fault", "pre_state", "pre_reason", "type_ini_id",
               "post_state", "post_entity_id",
               "type_id", "type_ini_name", "error"]
FMT = ("<II" + "l" * (len(FLDS) - 2) + "l" * (SLOTS * 5) + SLOT_BODY * SLOTS + "lll")
SIZE = struct.calcsize(FMT)
FILE_MAP_ALL_ACCESS = 0xF001F
OPCODES = {
    "move": 1, "attack": 2, "stop": 3, "deploy": 4, "produce": 5, "place": 6,
    # canplace：启动"这格能不能放这个建筑"的原生判定扫描（结果在 obs 的 place 段）
    "canplace": 7,
    # canmove（v13）：MapClass::CoordinatesLegal(CellStruct)；p1/p2 = 格 x,y。
    # 1 = legal，-4 = target cell invalid；纯查询、无副作用。
    "canmove": 25,
    # canbuild：给定类型的建造可用性（v9；p1 = 类型 hash（0 = 全表），p2 = 房号）。
    #   定向查询当场给出三态：pre_state 1 可造 / 0 不可造 / -1 暂不可造 / 9 未知，pre_reason 给原因
    "canbuild": 8,
    # mission：把单位任务设成 Mission 下标（p1 = 0..31，p2 = 目标实体 id（<=0 = 无目标））
    "mission": 9,
    # swfire：开一次支援技能（p1/p2 = 目标格 x,y；entity_id = 房号；type_name = 超武名 -> type_hash）
    "swfire": 10,
    # beginprod（v11 / R1 正解）：走引擎原生侧栏生产路径 —— 只设 HouseClass::Producing*TypeIndex，
    # 之后引擎自己的 AI 会建工厂、推进进度、释放产物（不碰 FactoryClass/Unsuspend，避开崩溃）。
    # p1 = 类型 hash，p2 = 房号（-1 = 本机玩家）。
    "beginprod": 11,
    # clickcameo（v11）：复现「点侧栏 cameo」—— 真正的原版生产入口。
    # 内部调 SidebarClass::Activate(control)，control = 202 + row*2 + col。
    # p1 = cameo 页内序号（0..74），p2 = 房号（-1 = 本机玩家）。
    "clickcameo": 12,
    # beginprod2（v11，旧旁路）：手工 FactoryClass + DemandProduction；不扣钱/不计时，仅对照。
    "beginprod2": 14,
    # beginprod3（v12）：直接调用 HouseClass::BeginProduction(0x4FA350) = 原版侧栏点击最终入口。
    # 不创建 FactoryClass、不手工推进度；由引擎扣钱/计时/排队。p1 = 类型 hash，p2 = 房号。
    "beginprod3": 24,
    # cameodump（v11）：dump 侧栏 cameo 的 SelectClass 对象与虚表，用于找「被点击」那个虚函数。
    "cameodump": 15,
    # cameoact（v11）：直接调用 cameo 的 Action() 虚函数 = 等价点击，但完全不碰鼠标。
    "cameoact": 16,
    # swfire2：PreClick 超武两段式；p1/p2 = 起点格，unit = 终点格打包 (y<<16)|x，type_name = 超武名。
    "swfire2": 22,
    # swcharge：测试/训练辅助，把指定超武直接设为 ready（不耗时间等充能）。
    "swcharge": 23,
    # Native selection. See training/live_game/bridge_write_ra_r.py for typed payloads.
    "assign_group": 28, "select_group": 29, "select_same": 30,
    "waypoint_move": 31, "selected_move": 32, "selected_attack": 33,
}
STATUS_TEXT = {
    0: "pending", 1: "accepted", -1: "control is disabled", -2: "unsupported game mode",
    -3: "invalid executor entity", -4: "target cell is invalid", -5: "action is invalid",
    -6: "target object not found or not visible", -7: "unit cannot perform this action",
    -21: "type not found", -22: "house not found", -23: "no factory building for this type",
    -24: "production request rejected", -25: "engine did not accept the production request",
    -26: "no building awaiting placement", -27: "no valid cell near target",
    -28: "type is not a building", -29: "placement query disabled (PlaceScan=0)",
    -30: "placement scan could not start", -31: "map changed during placement scan",
    -32: "invalid mission index (0..31)", -33: "build query disabled (BuildScan=0)",
    -34: "type catalog changed during build scan", -35: "build scan could not start",
    -36: "no such superweapon for this house (or not granted)",
    -37: "superweapon not ready / suspended / rejected by engine",
    -38: "not the local player's house (swfire only fires for the local player)",
    -40: "command target is not an owned unit",
    -41: "building foundation contains an unexplored cell",
}

# 归属表（R4 交付：训练侧问「哪些码不该算成模型非法动作」）
# fault 口径与游戏侧一致：1 = 请求侧（模型/调用方给错） 2 = 引擎侧状态不满足
#                          3 = 桥或配置 4 = 训练侧没算准（前置谓词说能、引擎拒绝）
# penalize_model: True  = 计为「模型选了非法动作」，该给惩罚
#                 False = 不该算模型错（训练侧记账/时序/配置的问题，或引擎状态不满足）
STATUS_FAULT = {
    0:  (0, False),   # pending        —— 还没处理，不算任何一侧的错
    1:  (0, False),   # accepted
    -1: (3, False),   # control disabled           —— 桥配置
    -2: (3, False),   # unsupported game mode      —— 桥配置/模式
    -3: (2, False),   # invalid executor entity    —— 训练侧持有过期 id（实体已死），不是模型选错
    -4: (1, True),    # target cell invalid        —— 模型给了越界格
    -5: (1, True),    # action invalid             —— opcode 不存在
    -6: (1, True),    # target not found/visible   —— 模型指了不存在/不可见的目标
    -7: (2, False),   # unit cannot perform        —— 引擎任务状态机拒绝；与 DLL FaultFromStatus 对齐
    -21: (1, True),   # type not found             —— 模型给了不存在的类型名
    -22: (1, True),   # house not found            —— 模型给了不存在的房号
    -23: (2, False),  # no factory for this type   —— 引擎侧状态（还没造出对应工厂）
    -24: (2, False),  # production rejected        —— 引擎侧状态（资金/前置/上限）
    -25: (2, False),  # engine did not accept production —— 引擎侧
    -26: (2, False),  # no building awaiting place —— 训练侧时序（还没完工就去放），不算模型错
    -27: (2, False),  # no valid cell near target  —— 引擎侧（周边都被占）
    -28: (1, True),   # type is not a building     —— 模型把非建筑当建筑放
    -29: (3, False),  # placement query disabled   —— 桥配置
    -30: (3, False),  # place scan could not start —— 桥配置/资源
    -31: (2, False),  # map changed during scan    —— 引擎换图，时序
    -32: (1, True),   # invalid mission index      —— 模型给了越界 mission
    -33: (3, False),  # build query disabled       —— 桥配置
    -34: (2, False),  # catalog changed during scan—— 换局时序；与 DLL FaultFromStatus 对齐
    -35: (3, False),  # build scan could not start —— 桥配置/资源
    -36: (1, True),   # no such superweapon        —— 模型给了该房没有的超武
    -37: (2, False),  # superweapon not ready      —— 引擎侧状态（没充能/被挂起/迷雾闸）
    -38: (1, True),   # not the local player house —— 模型想给 AI 房开超武（桥硬性不允许）
    -40: (1, True),   # executor not owned         —— 选中的 actor 不是本机玩家的单位（2026-12-01，幽灵 actor）
    -41: (1, True),   # building foundation includes an unexplored cell
}


def fault_of(status: int):
    """(fault, penalize_model)；未知码按 -5 的口径处理。"""
    return STATUS_FAULT.get(status, (1, True))
# ---- R4：拒绝原因归属（谁的问题）----
# 1 = 模型/调用方选错（请求本身不成立）  2 = 引擎按自己的规则拒绝（训练侧应能用谓词预判）
# 3 = 训练框架/配置（控制未开、查询被关闭、幂等重放）  4 = 前置谓词说"可以"、引擎仍拒绝 ⇒ 训练侧没算准
FAULT_TEXT = {0: "none", 1: "request/model", 2: "engine", 3: "harness/config",
              4: "precheck-mismatch (trainer-side legality model off)"}
# 前置谓词/查询答案（pre_state）
PRE_TEXT = {-9: "not_checked", 1: "yes", 0: "no", -1: "temporarily_no", 9: "unknown"}
# Command postconditions (ctrl v5).
POST_TEXT = {-1: "not_applicable", 0: "no_effect", 1: "deployed", 2: "pending", 3: "upgrade_attached",
             4: "support_power_charge_consumed", 5: "unit_queued",
             6: "group_assigned", 7: "native_selection", 8: "selected_order_issued",
             9: "native_waypoints_queued"}
# 建造查询原因（pre_reason，与 obs 建造段的 build_reason 同码）
BUILD_REASON_TEXT = {0: "none", 1: "no_producer_building", 2: "insufficient_funds",
                     3: "at_build_limit_or_temporarily_unbuildable",
                     4: "other_prerequisite_or_tech", 9: "no_type_object"}
# Mission 名表（与引擎 0x816CAC 的 32 条同名同序；见 docs/actions.md §2）
MISSIONS = ["Sleep", "Attack", "Move", "QMove", "Retreat", "Guard", "Sticky", "Enter", "Capture",
            "Eaten", "Harvest", "Area Guard", "Return", "Stop", "Ambush", "Hunt", "Unload",
            "Sabotage", "Construction", "Selling", "Repair", "Rescue", "Missile", "Harmless",
            "Open", "Patrol", "Paradrop Approach", "Paradrop Overfly", "Wait", "Attack Move",
            "Spyplane Approach", "Spyplane Overfly"]


def mission_index(name_or_index):
    """Mission 名 → 下标（接受 'area_guard' / 'Area Guard' / '11' / 11）；越界或未知返回 -1。"""
    if isinstance(name_or_index, int):
        return name_or_index if 0 <= name_or_index < len(MISSIONS) else -1
    s = str(name_or_index).strip()
    if s.isdigit():
        v = int(s)
        return v if 0 <= v < len(MISSIONS) else -1
    key = s.lower().replace("_", " ").replace("-", " ")
    for i, m in enumerate(MISSIONS):
        if m.lower() == key:
            return i
    return -1


def fnv1a(text: str) -> int:
    h = 2166136261
    for c in text:
        if 'A' <= c <= 'Z':
            c = c.lower()
        if c == '/':
            c = '\\'
        h ^= ord(c)
        h = (h * 16777619) & 0xFFFFFFFF
    return h


def signed32(v: int) -> int:
    return v - 0x100000000 if v >= 0x80000000 else v


def req_key(text: str) -> tuple:
    """字符串 → 64 位幂等键（FNV-1a 32 位跑两轮，避免与类型 hash 混淆）。"""
    lo = signed32(fnv1a(text))
    hi = signed32(fnv1a(text + "#2"))
    return lo, hi


def attach(instance: str):
    name = "Local\\RA_r_ctrl_%08X" % fnv1a(os.path.abspath(instance).rstrip('\\'))
    h = k32.CreateFileMappingA(None, None, 0x04, 0, SIZE, name.encode())
    if not h:
        raise SystemExit("CreateFileMapping failed err=%d (name=%s, size=%d)" % (ctypes.get_last_error(), name, SIZE))
    p = k32.MapViewOfFile(h, FILE_MAP_ALL_ACCESS, 0, 0, SIZE)
    if not p:
        raise SystemExit("MapViewOfFile failed err=%d (size=%d；旧 DLL 的块更小会映射失败)" % (ctypes.get_last_error(), SIZE))
    return name, p


def off_legacy() -> int:
    return 8 + 4 * (len(FLDS) - 2)


def off_slots() -> int:
    return off_legacy() + SLOTS * 5 * 4


SLOT_ELEMS = len(SLOT_FIELDS)      # 每槽在 unpack 元组里占的元素数（14×long + 3 字符串）


def _slot_from_tuple(f) -> dict:
    d = {k: int(f[i]) for i, k in enumerate(SLOT_FIELDS[:16])}
    d["type_id"] = f[16].split(b"\0", 1)[0].decode("latin1", "replace")
    d["type_ini_name"] = f[17].split(b"\0", 1)[0].decode("latin1", "replace")
    d["error"] = f[18].split(b"\0", 1)[0].decode("latin1", "replace")
    d["status_text"] = STATUS_TEXT.get(d["status"], "?")
    d["fault_text"] = FAULT_TEXT.get(d["fault"], "?")
    d["pre_text"] = PRE_TEXT.get(d["pre_state"], "?")
    d["post_text"] = POST_TEXT.get(d["post_state"], "?")
    if d["pre_reason"]:
        d["pre_reason_text"] = BUILD_REASON_TEXT.get(d["pre_reason"], "?")
    return d


def load(p) -> dict:
    raw = ctypes.string_at(p, SIZE)
    vals = struct.unpack(FMT, raw)
    d = dict(zip(FLDS, vals[: len(FLDS)]))
    d["cmds"] = [list(vals[len(FLDS) + i * 5: len(FLDS) + (i + 1) * 5]) for i in range(SLOTS)]
    slot_base = len(FLDS) + SLOTS * 5
    slots = []
    for i in range(SLOTS):
        f = vals[slot_base + i * SLOT_ELEMS: slot_base + (i + 1) * SLOT_ELEMS]
        slots.append(_slot_from_tuple(f))
    d["slots"] = slots
    d["last_status"] = vals[-3]
    d["idempotent_hits"] = vals[-2]
    d["last_fault"] = vals[-1]
    return d


def pack_slot(slot: dict) -> bytes:
    return struct.pack(SLOT_FMT,
                       slot["seq"], slot["opcode"], slot["entity_id"], slot["p1"], slot["p2"],
                       slot["req_lo"], slot["req_hi"], slot["type_hash"], 0, 0, 0, 0, 0, 0, 0, 0,
                       slot.get("type_id", "").encode("latin1")[:63].ljust(64, b"\0"),
                       slot.get("type_ini_name", "").encode("latin1")[:23].ljust(24, b"\0"),
                       b"\0" * 64)


def write_slot(p, idx: int, legacy5: list, slot: dict) -> None:
    p_leg = off_legacy() + idx * 5 * 4
    blob = pack_slot(slot)
    ctypes.memmove(p + p_leg, struct.pack("<5l", *legacy5), 20)
    ctypes.memmove(p + off_slots() + idx * SLOT_SIZE, blob, SLOT_SIZE)


def read_slot(p, idx: int) -> dict:
    raw = ctypes.string_at(p + off_slots() + idx * SLOT_SIZE, SLOT_SIZE)
    return _slot_from_tuple(struct.unpack(SLOT_FMT, raw))


def _result_fields(s: dict) -> dict:
    """把槽里的回执字段摊平成对训练侧友好的结果（含 R4 归属与 R6 类型身份）。"""
    out = {"status": s["status"], "status_text": s["status_text"],
           "fault": s["fault"], "fault_text": s["fault_text"],
           "pre_state": s["pre_state"], "pre_text": s["pre_text"],
           "pre_reason": s["pre_reason"], "error": s["error"], "done_frame": s["done_frame"],
           "post_state": s["post_state"], "post_text": s["post_text"],
           "post_entity_id": s["post_entity_id"]}
    if s["pre_reason"]:
        out["pre_reason_text"] = s.get("pre_reason_text", "?")
    if s["type_ini_id"] >= 0:
        out["type_ini_id"] = s["type_ini_id"]
    if s["type_ini_name"]:
        out["type_ini_name"] = s["type_ini_name"]
    if s["type_id"]:
        out["type_id"] = s["type_id"]
    return out


def plan_name(instance):
    return "Local\\RA_r_plan_%08X" % fnv1a(os.path.abspath(instance).rstrip("\\"))


def plan_state(q):
    """Read the aligned cursors of a single-producer/single-consumer mapping."""
    abi = struct.unpack("<5I", ctypes.string_at(q, 20))
    if abi != PLAN_ABI:
        raise RuntimeError("Incompatible RA_r command plan ABI: %r" % (abi,))
    # Both peers run on x86/x64. The producer stores a naturally aligned
    # 32-bit cursor only after the payload copy, the consumer uses Interlocked.
    match = ctypes.c_int32.from_address(q + 20).value
    published = ctypes.c_int32.from_address(q + 24).value
    consumed = ctypes.c_int32.from_address(q + 28).value
    if not 0 <= consumed <= published <= consumed + PLAN_BANKS:
        raise RuntimeError("Invalid command plan counters")
    return match, published, consumed


def plan_address(q, ticket):
    return q + PLAN_HEADER.size + (ticket - 1) % PLAN_BANKS * PLAN_STRIDE


def plan_header(q, ticket):
    return PLAN_BANK.unpack(ctypes.string_at(plan_address(q, ticket), PLAN_BANK.size))


class CommandPlan:
    """Prepare one decision in private memory. The only publication is commit()."""
    def __init__(self, p, q, *, count, match_id, frame, max_age, allow_held=False):
        if not 1 <= count <= PLAN_CAPACITY:
            raise ValueError("One decision requires 1..%d commands, got %d" % (PLAN_CAPACITY, count))
        self.p, self.q = p, q
        self.header = load(p)
        self.match_id, self.frame = match_id, frame
        self.max_age, self.allow_held = max_age, allow_held
        self.capacity = count
        self.payload = bytearray()
        self.published = False
        match, written, consumed = plan_state(q)
        if written - consumed == PLAN_BANKS:
            raise BufferError("Both command plan banks are busy")
        if written >= 0x7fffffff:
            raise OverflowError("Command plan ticket overflow")
        self.ticket = written + 1
        self.bank = written % PLAN_BANKS
        self.start = 0
        if written:
            prev, _, size, _, first, *_ = plan_header(q, written)
            if prev == written and 1 <= size <= PLAN_CAPACITY and first >= 1:
                self.start = first + size - 1
        if not 0 <= self.start <= 0x7fffffff - count:
            raise OverflowError("Command sequence overflow")
        self.header["cmd_write"] = self.start

    def valid(self):
        ctrl = load(self.p)
        match, written, consumed = plan_state(self.q)
        return (ctrl["magic"] == MAGIC and ctrl["version"] == VERSION
                and ctrl["in_match"] and (not ctrl["paused"] or self.allow_held)
                and ctrl["paused"] == self.header["paused"]
                and match == self.match_id == ctrl["match_id"] == self.header["match_id"]
                and self.ticket == written + 1 and written - consumed < PLAN_BANKS
                and 0 <= ctrl["current_frame"] - self.frame <= self.max_age)

    def commit(self, deadline=None):
        if self.published or len(self.payload) != self.capacity * SLOT_SIZE:
            raise RuntimeError("Command plan has already been published or is incomplete")
        if not self.valid():
            return False
        packet = PLAN_BANK.pack(self.ticket, self.match_id, self.capacity, self.frame,
                                self.start + 1, -1, 0, 0) + self.payload
        ctypes.memmove(plan_address(self.q, self.ticket), packet, len(packet))
        if not self.valid() or (deadline is not None and time.monotonic() >= deadline):
            return False
        ctypes.c_int32.from_address(self.q + 24).value = self.ticket
        self.published = True
        return True


def read_plan(q, ticket, match_id, count, first_seq):
    """Return a private, complete receipt snapshot or None while the DLL owns it."""
    match, written, consumed = plan_state(q)
    if match != match_id or ticket <= written - PLAN_BANKS or ticket > written:
        raise RuntimeError("Command plan replaced or match changed before receipt")
    if consumed < ticket:
        return None
    address = plan_address(q, ticket)
    raw = ctypes.string_at(address, PLAN_BANK.size + count * SLOT_SIZE)
    got, identity, size, source, first, issued, error, completed = PLAN_BANK.unpack_from(raw)
    if error:
        raise RuntimeError("Native command plan %d rejected, error %d" % (ticket, error))
    if (got, identity, size, first, completed) != (ticket, match_id, count, first_seq, ticket):
        raise RuntimeError("Command plan receipt identity mismatch")
    if issued < source:
        raise RuntimeError("Invalid command plan frame")
    rows = []
    for i in range(count):
        row = _slot_from_tuple(struct.unpack_from(SLOT_FMT, raw, PLAN_BANK.size + i * SLOT_SIZE))
        if row["seq"] != first + i or not row["status"]:
            raise RuntimeError("Command plan receipt missing or out of order at slot %d" % i)
        row.update(issued_frame=issued, source_frame=source)
        rows.append(row)
    if plan_state(q)[0] != match or plan_header(q, ticket)[0] != ticket:
        raise RuntimeError("Command plan changed during receipt read")
    return rows


class CommandBatch:
    """Stage a wave in unused v5 slots. Only the writer lease holder may publish."""
    def __init__(self, p):
        self.p = p
        self.header = load(p)
        self.start = self.header["cmd_write"]
        self.capacity = SLOTS - (self.start - self.header["cmd_done"])
        self.published = False
        if not 0 <= self.capacity <= SLOTS:
            raise RuntimeError("Invalid command ring counters")

    def commit(self):
        current = load(self.p)
        if self.published or current["cmd_write"] != self.start or any(
                current[key] != self.header[key] for key in ("magic", "version", "match_id", "in_match", "paused")):
            raise RuntimeError("Command ring changed before publication")
        # The game sees the previous write index until every slot is populated.
        ctypes.c_int32.from_address(self.p + 4 * FLDS.index("cmd_write")).value = self.header["cmd_write"]
        self.published = True


def send(p, cmd, unit=0, target=0, cell=(0, 0), type_name="", type_name2="", house=-1, req="", wait=0.0,
         opcode=0, mission=None, raw_p1=None, raw_p2=None, batch=None) -> dict:
    """下一条命令（库入口）。返回 {status, status_text, fault, fault_text, pre_state, ...,
    error, done_frame, latency_ms}。

    cmd: move/attack/stop/deploy/produce/place/canplace/canbuild/mission/raw（raw 时要给 opcode）
    mission: 名字（'Guard'/'area_guard'）或 0..31 下标
    """
    if batch is not None and (batch.p != p or batch.published or wait):
        raise ValueError("Invalid command batch")
    d = load(p) if batch is None else batch.header
    if d["magic"] != MAGIC:
        return {"error": "ctrl block not initialised"}
    if d["version"] != VERSION:
        return {"error": "ctrl 块版本不符：游戏侧 %d，本工具期望 %d（需重新部署 yr_hook.dll）"
                         % (d["version"], VERSION)}
    op = opcode if cmd == "raw" else OPCODES.get(cmd)
    if not op:
        return {"error": "未知命令: %s" % cmd}
    p1 = p2 = 0
    type_id = ""
    if cmd == "cameoact":
        # **按类型名**定位 cameo（NEKO 的 by-type 语义）：p1 = 类型名 Fnv1a 哈希。
        # 不带类型名时才退回 p1/p2 当索引用（诊断用）。
        if type_name:
            p1 = signed32(fnv1a(type_name))
            p2 = 0
        else:
            p1 = int(raw_p1) if raw_p1 is not None else 0
            p2 = int(raw_p2) if raw_p2 is not None else 0
    elif cmd == "cameodump":
        p1 = int(raw_p1) if raw_p1 is not None else 0
        p2 = int(raw_p2) if raw_p2 is not None else 0
    elif cmd == "move":
        p1, p2 = cell
    elif cmd == "canmove":
        # 纯坐标查询：p1/p2 = x,y；native 调 MapClass::CoordinatesLegal。
        p1, p2 = int(cell[0]), int(cell[1])
    elif cmd == "attack":
        p1 = target
    elif cmd in ("produce", "beginprod", "beginprod2", "beginprod3"):
        if not type_name:
            return {"error": "%s 需要 type_name" % cmd}
        p1 = signed32(fnv1a(type_name))
        p2 = house
        type_id = type_name
    elif cmd == "clickcameo":
        # p1 = cameo 页内序号（或完整 control），p2 = 房号
        p1 = unit
        p2 = house
        type_id = "cameo%d" % unit
    elif cmd == "place":
        p1, p2 = cell
        type_id = type_name
    elif cmd == "canplace":
        if not type_name:
            return {"error": "canplace 需要 type_name"}
        p1 = signed32(fnv1a(type_name))     # p1 = 类型 hash（服务端按它查建筑类型）
        p2 = house                          # p2 = 房号（-1 = 本机玩家）
        type_id = type_name
    elif cmd == "canbuild":
        # p1 = 类型 hash（0 = 全表异步扫描），p2 = 房号（-1 = 本机玩家）
        p1 = signed32(fnv1a(type_name)) if type_name else 0
        p2 = house
        type_id = type_name
    elif cmd == "swfire":
        # 超武开火（opcode 10）：entity_id = 房号、type_hash = 超武名 hash、p1/p2 = 目标格
        p1, p2 = int(cell[0]), int(cell[1])
        if not type_name:
            return {"error": "swfire 需要 --type（超武名，例如 \"Iron Curtain\"）"}
        type_id = type_name
    elif cmd == "swfire2":
        # PreClick 两段式（opcode 22）：p1/p2 = 起点格；unit = 终点格打包 (y<<16)|x；
        # type_hash = 起点超武名 hash（本机玩家专用）；type_ini_name 可选携带指定后段超武名。
        if not type_name:
            return {"error": "swfire2 需要 type_name（超武名，例如 Chrono Sphere）"}
        p1, p2 = int(cell[0]), int(cell[1])
        type_id = type_name
    elif cmd == "swcharge":
        if not type_name:
            return {"error": "swcharge 需要 type_name（超武名）"}
        p2 = house
        type_id = type_name
    elif cmd in ("raw", "assign_group", "select_group", "select_same", "waypoint_move"):
        # raw：允许直接给 p1/p2（排查/演练全部 opcode 与错误码用，例如 mission 下标越界 → -32）
        p1 = int(raw_p1) if raw_p1 is not None else 0
        p2 = int(raw_p2) if raw_p2 is not None else 0
    elif cmd == "selected_move":
        p1, p2 = cell
    elif cmd == "selected_attack":
        p1 = target
    elif cmd == "mission":
        mi = mission_index(mission) if mission is not None else -1
        if mi < 0:
            return {"error": "未知 mission（给名字或 0..31 下标；名字表见 yr_cmd.MISSIONS）",
                    "missions": MISSIONS}
        p1 = mi                             # p1 = Mission 下标
        p2 = target if target else 0        # p2 = 目标实体 id（0 = 无目标）
        type_id = MISSIONS[mi]

    plan = isinstance(batch, CommandPlan)
    if batch is not None and d["cmd_write"] - batch.start >= batch.capacity:
        raise BufferError("Command batch exceeds available slots")
    seq = d["cmd_write"] + 1
    idx = d["cmd_write"] - batch.start if plan else d["cmd_write"] % SLOTS
    legacy5 = [seq, op, unit, p1, p2]
    lo, hi = req_key(req) if req else (0, 0)
    slot = {"seq": seq, "opcode": op, "entity_id": unit, "p1": p1, "p2": p2,
            "req_lo": lo, "req_hi": hi, "type_hash": signed32(fnv1a(type_name)) if type_name else 0,
            "type_id": type_id,
            "type_ini_name": type_name2 if cmd == "swfire2" else ""}
    t0 = time.perf_counter()
    if plan:
        batch.payload.extend(pack_slot(slot))
    else:
        write_slot(p, idx, legacy5, slot)
    result = {"queued": cmd, "opcode": op, "unit": unit, "p1": p1, "p2": p2,
              "slot": idx, "seq": seq, "req": req or None, "cmd_write": seq}
    if batch is not None:
        if plan:
            result.update(plan_ticket=batch.ticket, plan_bank=batch.bank,
                          plan_match=batch.match_id, plan_count=batch.capacity)
        d["cmd_write"] = seq
        return result
    ctypes.memmove(p + 8 + 4 * (FLDS.index("cmd_write") - 2), struct.pack("<l", seq), 4)
    if wait > 0:
        deadline = time.perf_counter() + wait
        st = 0
        while time.perf_counter() < deadline:
            st = read_slot(p, idx)["status"]
            if st != 0:
                break
            time.sleep(0.0005)
        s = read_slot(p, idx)
        result.update(_result_fields(s))
        result["latency_ms"] = round((time.perf_counter() - t0) * 1000.0, 3)
    else:
        after = read_slot(p, idx)
        result.update(_result_fields(after))
    result["idempotent_hits"] = load(p)["idempotent_hits"]
    return result


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--instance", required=True)
    ap.add_argument("cmd", choices=list(OPCODES.keys()) + ["status", "raw", "slots"])
    ap.add_argument("--unit", type=int, default=0)
    ap.add_argument("--target", type=int, default=0)
    ap.add_argument("--cell", type=int, nargs=2, default=[0, 0])
    ap.add_argument("--type", type=str, default="", help="produce/place/canplace：类型名（yr_catalog.txt 里的显示名，或 Type->Name）")
    ap.add_argument("--house", type=int, default=-1, help="produce/place：目标房号（默认本机玩家）")
    ap.add_argument("--opcode", type=int, default=0, help="raw：直接给 opcode")
    ap.add_argument("--mission", type=str, default="",
                    help="mission：任务名（Guard/Hunt/Area_GUARD…）或 0..31 下标")
    ap.add_argument("--p1", type=int, default=None, help="raw：直接给 p1")
    ap.add_argument("--p2", type=int, default=None, help="raw：直接给 p2")
    ap.add_argument("--req", type=str, default="", help="幂等键（同键重复投递只执行一次）")
    ap.add_argument("--wait", type=float, default=0.0, help="秒：轮询直到本槽 status 非 0，打印往返耗时")
    ns = ap.parse_args()

    name, p = attach(ns.instance)
    d = load(p)
    if d["magic"] != MAGIC:
        print(json.dumps({"error": "ctrl block not initialised", "name": name}, ensure_ascii=False))
        return 2
    if ns.cmd == "status":
        print(json.dumps({**{k: d[k] for k in FLDS}, "last_status": d["last_status"],
                          "last_fault": d["last_fault"],
                          "idempotent_hits": d["idempotent_hits"], "version": d["version"],
                          "size": SIZE}, ensure_ascii=False))
        return 0
    if ns.cmd == "slots":
        rows = [s for s in d["slots"] if s["seq"] != 0]
        print(json.dumps({"version": d["version"], "cmd_write": d["cmd_write"], "cmd_done": d["cmd_done"],
                          "last_status": d["last_status"], "idempotent_hits": d["idempotent_hits"],
                          "slots": rows}, ensure_ascii=False, indent=1))
        return 0
    if ns.cmd == "raw" and not ns.opcode:
        raise SystemExit("raw 需要 --opcode N")

    res = send(p, ns.cmd, unit=ns.unit, target=ns.target, cell=tuple(ns.cell), type_name=ns.type,
               house=ns.house, req=ns.req, wait=ns.wait, opcode=ns.opcode,
               mission=(ns.mission or None), raw_p1=ns.p1, raw_p2=ns.p2)
    if "error" in res and "status" not in res:
        print(json.dumps(res, ensure_ascii=False))
        return 2
    print(json.dumps(res, ensure_ascii=False))
    return 0 if res.get("status", 1) == 1 else 1


if __name__ == "__main__":
    sys.exit(main())
