#!/usr/bin/env python3
"""实例控制通道（共享内存，与 yr_hook.dll 的 CtrlBlock 对应）。

用法：
  py -3 tools/yr_control.py --instance .local/instances/inst01 status
  py -3 tools/yr_control.py --instance .local/instances/inst01 pause
  py -3 tools/yr_control.py --instance .local/instances/inst01 resume
  py -3 tools/yr_control.py --instance .local/instances/inst01 step --frames 4
  py -3 tools/yr_control.py --instance .local/instances/inst01 step --frames 8 --wait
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
STRUCT_FMT = "<IIlllllllll"                  # magic, version + paused/steps/frames/current/unused/matchId/seed/startFrame/inMatch
STRUCT_SIZE = struct.calcsize(STRUCT_FMT)   # 44 字节
FILE_MAP_ALL_ACCESS = 0xF001F


def fnv1a(text: str) -> int:
    h = 2166136261
    for ch in text:
        c = ch.upper() if False else ch
        if 'A' <= c <= 'Z':
            c = c.lower()
        if c == '/':
            c = '\\'
        h ^= ord(c)
        h = (h * 16777619) & 0xFFFFFFFF
    return h


def map_name(instance: str) -> str:
    d = os.path.abspath(instance).rstrip('\\')
    return "Local\\RA_r_ctrl_%08X" % fnv1a(d)


def attach(instance: str):
    name = map_name(instance)
    h = k32.CreateFileMappingA(None, None, 0x04, 0, STRUCT_SIZE, name.encode())
    if not h:
        raise SystemExit("CreateFileMapping failed err=%d (name=%s)" % (ctypes.get_last_error(), name))
    p = k32.MapViewOfFile(h, FILE_MAP_ALL_ACCESS, 0, 0, STRUCT_SIZE)
    if not p:
        raise SystemExit("MapViewOfFile failed err=%d" % ctypes.get_last_error())
    return name, p


FIELDS = ["magic", "version", "paused", "steps", "frames_ran", "current_frame",
          "unused", "match_id", "seed", "start_frame", "in_match"]


def read(p):
    raw = ctypes.string_at(p, STRUCT_SIZE)
    return dict(zip(FIELDS, struct.unpack(STRUCT_FMT, raw)))


def write(p, paused=None, steps=None):
    cur = dict(read(p))
    if paused is not None:
        cur["paused"] = paused
    if steps is not None:
        cur["steps"] = steps
    ctypes.memmove(p, struct.pack(STRUCT_FMT, *[cur[k] for k in FIELDS]), STRUCT_SIZE)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--instance", required=True)
    ap.add_argument("cmd", choices=["status", "pause", "resume", "step", "dump"])
    ap.add_argument("--frames", type=int, default=1)
    ap.add_argument("--wait", action="store_true", help="等待步进完成")
    ap.add_argument("--timeout", type=float, default=10.0)
    ns = ap.parse_args()

    name, p = attach(ns.instance)
    before = read(p)
    if before["magic"] != MAGIC:
        print(json.dumps({"error": "control block not initialised (game not running?)", "name": name, "block": before}, ensure_ascii=False))
        return 2

    if ns.cmd == "status":
        print(json.dumps({"name": name, **before}, ensure_ascii=False))
        return 0
    if ns.cmd == "pause":
        write(p, paused=1, steps=0)
        print(json.dumps({"action": "pause", **read(p)}, ensure_ascii=False))
        return 0
    if ns.cmd == "resume":
        write(p, paused=0, steps=0)
        print(json.dumps({"action": "resume", **read(p)}, ensure_ascii=False))
        return 0
    if ns.cmd == "step":
        write(p, paused=1, steps=ns.frames)
        if ns.wait:
            t0 = time.time()
            while time.time() - t0 < ns.timeout:
                st = read(p)
                if st["steps"] <= 0:
                    break
                time.sleep(0.01)
            after = read(p)
            print(json.dumps({"action": "step", "requested": ns.frames,
                              "frames_ran_delta": after["frames_ran"] - before["frames_ran"],
                              "current_frame_delta": after["current_frame"] - before["current_frame"],
                              **after}, ensure_ascii=False))
        else:
            print(json.dumps({"action": "step", "requested": ns.frames, **read(p)}, ensure_ascii=False))
        return 0
    if ns.cmd == "dump":
        print(json.dumps(before, ensure_ascii=False, indent=2))
        return 0
    return 1


if __name__ == "__main__":
    sys.exit(main())
