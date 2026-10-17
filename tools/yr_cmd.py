#!/usr/bin/env python3
"""向实例下命令（ctrl v3：兼容视图 + 扩展视图，带 status/done_frame/error 回填与幂等键）。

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
  prefix: 2×u32 + 12×long      legacy[16][5]      slots[16]（10×long + 24s type_id + 64s error）
  末尾: last_status, idempotent_hits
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
VERSION = 3
SLOTS = 16
FLDS = ["magic", "version", "paused", "steps", "frames_ran", "current_frame", "unused", "match_id",
        "seed", "start_frame", "in_match", "cmd_write", "cmd_done", "cmd_err"]
SLOT_BODY = "llllllllll24s64s"    # 10 longs + type_id[24] + error[64] = 128 B
SLOT_FMT = "<" + SLOT_BODY
SLOT_SIZE = struct.calcsize(SLOT_FMT)
FMT = ("<II" + "l" * (len(FLDS) - 2) + "l" * (SLOTS * 5) + SLOT_BODY * SLOTS + "ll")
SIZE = struct.calcsize(FMT)
FILE_MAP_ALL_ACCESS = 0xF001F
OPCODES = {"move": 1, "attack": 2, "stop": 3, "deploy": 4, "produce": 5, "place": 6,
           "canplace": 7}   # canplace：启动"这格能不能放这个建筑"的原生判定扫描（结果在 obs 的 place 段）
STATUS_TEXT = {
    0: "pending", 1: "accepted", -1: "control is disabled", -2: "unsupported game mode",
    -3: "invalid executor entity", -4: "target cell is invalid", -5: "action is invalid",
    -6: "target object not found or not visible", -7: "unit cannot perform this action",
    -21: "type not found", -22: "house not found", -23: "no factory building for this type",
    -24: "production request rejected", -25: "factory allocation failed",
    -26: "no building awaiting placement", -27: "no valid cell near target",
    -28: "type is not a building", -29: "placement query disabled (PlaceScan=0)",
    -30: "placement scan could not start", -31: "map changed during placement scan",
}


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


def load(p) -> dict:
    raw = ctypes.string_at(p, SIZE)
    vals = struct.unpack(FMT, raw)
    d = dict(zip(FLDS, vals[: len(FLDS)]))
    d["cmds"] = [list(vals[len(FLDS) + i * 5: len(FLDS) + (i + 1) * 5]) for i in range(SLOTS)]
    slot_base = len(FLDS) + SLOTS * 5
    slots = []
    for i in range(SLOTS):
        f = vals[slot_base + i * 12: slot_base + (i + 1) * 12]   # 每槽 12 个 tuple 元素（10 long + 24s + 64s）
        slots.append({
            "seq": f[0], "opcode": f[1], "entity_id": f[2], "p1": f[3], "p2": f[4],
            "req_lo": f[5], "req_hi": f[6], "type_hash": f[7], "status": f[8], "done_frame": f[9],
            "type_id": f[10].split(b"\0", 1)[0].decode("latin1", "replace"),
            "error": f[11].split(b"\0", 1)[0].decode("latin1", "replace"),
        })
    d["slots"] = slots
    d["last_status"] = vals[-2]
    d["idempotent_hits"] = vals[-1]
    return d


def write_slot(p, idx: int, legacy5: list, slot: dict) -> None:
    p_leg = off_legacy() + idx * 5 * 4
    ctypes.memmove(p + p_leg, struct.pack("<5l", *legacy5), 20)
    blob = struct.pack(SLOT_FMT,
                       slot["seq"], slot["opcode"], slot["entity_id"], slot["p1"], slot["p2"],
                       slot["req_lo"], slot["req_hi"], slot["type_hash"], 0, 0,
                       slot.get("type_id", "").encode("latin1")[:23].ljust(24, b"\0"),
                       b"\0" * 64)
    ctypes.memmove(p + off_slots() + idx * SLOT_SIZE, blob, SLOT_SIZE)


def read_slot(p, idx: int) -> dict:
    raw = ctypes.string_at(p + off_slots() + idx * SLOT_SIZE, SLOT_SIZE)
    f = struct.unpack(SLOT_FMT, raw)
    return {"seq": f[0], "opcode": f[1], "entity_id": f[2], "p1": f[3], "p2": f[4],
            "req_lo": f[5], "req_hi": f[6], "type_hash": f[7], "status": f[8], "done_frame": f[9],
            "type_id": f[10].split(b"\0", 1)[0].decode("latin1", "replace"),
            "error": f[11].split(b"\0", 1)[0].decode("latin1", "replace")}


def send(p, cmd, unit=0, target=0, cell=(0, 0), type_name="", house=-1, req="", wait=0.0,
         opcode=0) -> dict:
    """下一条命令（库入口）。返回 {status, status_text, error, done_frame, latency_ms, ...}。

    cmd: move/attack/stop/deploy/produce/place/raw（raw 时要给 opcode）
    """
    d = load(p)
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
    if cmd == "move":
        p1, p2 = cell
    elif cmd == "attack":
        p1 = target
    elif cmd == "produce":
        if not type_name:
            return {"error": "produce 需要 type_name"}
        p1 = signed32(fnv1a(type_name))
        p2 = house
        type_id = type_name
    elif cmd == "place":
        p1, p2 = cell
        type_id = type_name
    elif cmd == "canplace":
        if not type_name:
            return {"error": "canplace 需要 type_name"}
        p1 = signed32(fnv1a(type_name))     # p1 = 类型 hash（服务端按它查建筑类型）
        p2 = house                          # p2 = 房号（-1 = 本机玩家）
        type_id = type_name

    seq = d["cmd_write"] + 1
    idx = d["cmd_write"] % SLOTS
    legacy5 = [seq, op, unit, p1, p2]
    lo, hi = req_key(req) if req else (0, 0)
    slot = {"seq": seq, "opcode": op, "entity_id": unit, "p1": p1, "p2": p2,
            "req_lo": lo, "req_hi": hi, "type_hash": signed32(fnv1a(type_name)) if type_name else 0,
            "type_id": type_id}
    t0 = time.perf_counter()
    write_slot(p, idx, legacy5, slot)
    ctypes.memmove(p + 8 + 4 * (FLDS.index("cmd_write") - 2), struct.pack("<l", seq), 4)
    result = {"queued": cmd, "opcode": op, "unit": unit, "p1": p1, "p2": p2,
              "slot": idx, "seq": seq, "req": req or None, "cmd_write": seq}
    if wait > 0:
        deadline = time.perf_counter() + wait
        st = 0
        while time.perf_counter() < deadline:
            st = read_slot(p, idx)["status"]
            if st != 0:
                break
            time.sleep(0.0005)
        s = read_slot(p, idx)
        result.update({"status": s["status"], "status_text": STATUS_TEXT.get(s["status"], "?"),
                       "error": s["error"], "done_frame": s["done_frame"],
                       "latency_ms": round((time.perf_counter() - t0) * 1000.0, 3)})
    else:
        after = read_slot(p, idx)
        result.update({"status": after["status"], "status_text": STATUS_TEXT.get(after["status"], "?")})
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
               house=ns.house, req=ns.req, wait=ns.wait, opcode=ns.opcode)
    if "error" in res and "status" not in res:
        print(json.dumps(res, ensure_ascii=False))
        return 2
    print(json.dumps(res, ensure_ascii=False))
    return 0 if res.get("status", 1) == 1 else 1


if __name__ == "__main__":
    sys.exit(main())
