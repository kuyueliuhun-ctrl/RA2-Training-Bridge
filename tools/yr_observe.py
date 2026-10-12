#!/usr/bin/env python3
"""读取实例的帧边界观测快照（yr_hook.dll 的 ObsBlock，seqlock 一致性读取）。

用法：
  py -3 tools/yr_observe.py --instance .local/instances/inst01
  py -3 tools/yr_observe.py --instance .local/instances/inst01 --loop 5 --interval 0.5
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

MAGIC = 0x4F724152
FIELDS = ["magic", "version", "seq", "frame", "match_id", "seed", "in_match", "player_index",
          "money", "power_output", "power_drain", "owned_units", "owned_buildings",
          "owned_infantry", "owned_aircraft", "owned_navy", "defeated", "houses"]
FMT = "<II" + "l" * (len(FIELDS) - 2)
SIZE = struct.calcsize(FMT)
FILE_MAP_ALL_ACCESS = 0xF001F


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


def attach(instance: str):
    name = "Local\\RA_r_obs_%08X" % fnv1a(os.path.abspath(instance).rstrip('\\'))
    h = k32.CreateFileMappingA(None, None, 0x04, 0, SIZE, name.encode())
    if not h:
        raise SystemExit("CreateFileMapping failed err=%d (name=%s)" % (ctypes.get_last_error(), name))
    p = k32.MapViewOfFile(h, FILE_MAP_ALL_ACCESS, 0, 0, SIZE)
    if not p:
        raise SystemExit("MapViewOfFile failed err=%d" % ctypes.get_last_error())
    return name, p


def read_consistent(p, tries=200):
    """seqlock 读：seq 为偶数且前后一致才算稳定快照。"""
    for _ in range(tries):
        b1 = struct.unpack(FMT, ctypes.string_at(p, SIZE))
        if b1[2] & 1:            # seq 奇 = 正在写
            time.sleep(0.0005)
            continue
        b2 = struct.unpack(FMT, ctypes.string_at(p, SIZE))
        if b1[2] == b2[2]:
            return dict(zip(FIELDS, b2))
        time.sleep(0.0005)
    return dict(zip(FIELDS, struct.unpack(FMT, ctypes.string_at(p, SIZE))))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--instance", required=True)
    ap.add_argument("--loop", type=int, default=0, help="采样次数（0 = 一次）")
    ap.add_argument("--interval", type=float, default=0.5)
    ns = ap.parse_args()

    name, p = attach(ns.instance)
    snap = read_consistent(p)
    if snap["magic"] != MAGIC:
        print(json.dumps({"error": "obs block not initialised (game not running?)", "name": name, "raw": snap}, ensure_ascii=False))
        return 2
    n = ns.loop if ns.loop > 0 else 1
    for i in range(n):
        snap = read_consistent(p)
        print(json.dumps(snap, ensure_ascii=False))
        if i + 1 < n:
            time.sleep(ns.interval)
    return 0


if __name__ == "__main__":
    sys.exit(main())
