#!/usr/bin/env python3
"""向实例下命令（写入 yr_hook.dll 的命令环，DLL 在帧边界执行）。

用法：
  py -3 tools/yr_cmd.py --instance .local/instances/inst01 move   --unit 7 --cell 42 30
  py -3 tools/yr_cmd.py --instance .local/instances/inst01 attack --unit 7 --target 21
  py -3 tools/yr_cmd.py --instance .local/instances/inst01 stop   --unit 7
  py -3 tools/yr_cmd.py --instance .local/instances/inst01 deploy --unit 3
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
SLOTS = 16
FLDS = ["magic", "version", "paused", "steps", "frames_ran", "current_frame", "unused", "match_id",
        "seed", "start_frame", "in_match", "cmd_write", "cmd_done", "cmd_err"]
FMT = "<II" + "l" * (len(FLDS) - 2) + "l" * (SLOTS * 5)
SIZE = struct.calcsize(FMT)
FILE_MAP_ALL_ACCESS = 0xF001F
OPCODES = {"move": 1, "attack": 2, "stop": 3, "deploy": 4, "produce": 5}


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


def attach(instance: str):
    name = "Local\\RA_r_ctrl_%08X" % fnv1a(os.path.abspath(instance).rstrip('\\'))
    h = k32.CreateFileMappingA(None, None, 0x04, 0, SIZE, name.encode())
    if not h:
        raise SystemExit("CreateFileMapping failed err=%d (name=%s)" % (ctypes.get_last_error(), name))
    p = k32.MapViewOfFile(h, FILE_MAP_ALL_ACCESS, 0, 0, SIZE)
    if not p:
        raise SystemExit("MapViewOfFile failed err=%d" % ctypes.get_last_error())
    return name, p


def load(p):
    raw = ctypes.string_at(p, SIZE)
    vals = struct.unpack(FMT, raw)
    d = dict(zip(FLDS, vals[:len(FLDS)]))
    d["cmds"] = [list(vals[len(FLDS) + i * 5: len(FLDS) + (i + 1) * 5]) for i in range(SLOTS)]
    return d


def store(p, d):
    flat = [d[k] for k in FLDS]
    for c in d["cmds"]:
        flat.extend(c)
    ctypes.memmove(p, struct.pack(FMT, *flat), SIZE)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--instance", required=True)
    ap.add_argument("cmd", choices=list(OPCODES.keys()) + ["status"])
    ap.add_argument("--unit", type=int, default=0)
    ap.add_argument("--target", type=int, default=0)
    ap.add_argument("--cell", type=int, nargs=2, default=[0, 0])
    ap.add_argument("--type", type=str, default="", help="produce：类型名（如 GAPOWR），按 FNV-1a 转 hash 下发")
    ap.add_argument("--house", type=int, default=-1, help="produce：目标房号（默认本机玩家）")
    ns = ap.parse_args()

    name, p = attach(ns.instance)
    d = load(p)
    if d["magic"] != MAGIC:
        print(json.dumps({"error": "ctrl block not initialised", "name": name}, ensure_ascii=False))
        return 2
    if ns.cmd == "status":
        print(json.dumps({k: d[k] for k in FLDS}, ensure_ascii=False))
        return 0

    op = OPCODES[ns.cmd]
    p1 = p2 = 0
    if ns.cmd == "move":
        p1, p2 = ns.cell
    elif ns.cmd == "attack":
        p1 = ns.target
    elif ns.cmd == "produce":
        if not ns.type:
            raise SystemExit("produce 需要 --type <类型名>")
        p1 = signed32(fnv1a(ns.type))
        p2 = ns.house

    idx = d["cmd_write"] % SLOTS
    d["cmds"][idx] = [d["cmd_write"] + 1, op, ns.unit, p1, p2]
    d["cmd_write"] += 1
    store(p, d)
    after = load(p)
    print(json.dumps({"queued": ns.cmd, "unit": ns.unit, "p1": p1, "p2": p2,
                      "cmd_write": after["cmd_write"], "cmd_done": after["cmd_done"],
                      "cmd_err": after["cmd_err"]}, ensure_ascii=False))
    return 0


if __name__ == "__main__":
    sys.exit(main())
