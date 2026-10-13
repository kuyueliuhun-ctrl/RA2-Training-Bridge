#!/usr/bin/env python3
"""读取实例的帧边界观测快照（含实体表）。seqlock 一致性读取。

用法：
  py -3 tools/yr_observe.py --instance .local/instances/inst01 [--entities] [--limit 20] [--house 0] [--loop N --interval S]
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
HEADER = ["magic", "version", "seq", "frame", "match_id", "seed", "in_match", "player_index",
          "money", "power_output", "power_drain", "owned_units", "owned_buildings",
          "owned_infantry", "owned_aircraft", "owned_navy", "defeated", "houses", "entity_count",
          "type_count", "rng1", "rng2"]
TYPE = ["hash", "kind"]
MAX_TYPE = 512
HOUSE = ["index", "is_human", "money", "power_output", "power_drain", "units", "buildings",
         "infantry", "aircraft", "defeated"]
MAX_HOUSE = 8
ENT = ["id", "whatami", "type_hash", "house", "x", "y", "z", "health", "mission", "is_building", "target_id"]
MAX_ENT = 200
FMT = ("<II" + "l" * (len(HEADER) - 2) + "l" * (MAX_TYPE * len(TYPE)) + "l"
       + "l" * (MAX_HOUSE * len(HOUSE)) + "l" * (MAX_ENT * len(ENT)))   # …, types[512], obs_house_count, houses[8], entities[200]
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


def snapshot(p, tries=200):
    for _ in range(tries):
        a = struct.unpack(FMT, ctypes.string_at(p, SIZE))
        if a[2] & 1:
            time.sleep(0.0005); continue
        b = struct.unpack(FMT, ctypes.string_at(p, SIZE))
        if a[2] == b[2]:
            break
        time.sleep(0.0005)
    hdr = dict(zip(HEADER, b[:len(HEADER)]))
    tbase = len(HEADER)
    types = [dict(zip(TYPE, b[tbase + i * len(TYPE): tbase + (i + 1) * len(TYPE)]))
             for i in range(min(hdr["type_count"], MAX_TYPE))]
    hbase = tbase + MAX_TYPE * len(TYPE)
    hcount = b[hbase]
    hbase += 1
    hdr["obs_house_count"] = hcount
    houses = []
    for i in range(min(hcount, MAX_HOUSE)):
        off = hbase + i * len(HOUSE)
        houses.append(dict(zip(HOUSE, b[off:off + len(HOUSE)])))
    ebase = hbase + MAX_HOUSE * len(HOUSE)
    ents = []
    for i in range(min(hdr["entity_count"], MAX_ENT)):
        off = ebase + i * len(ENT)
        ents.append(dict(zip(ENT, b[off:off + len(ENT)])))
    hdr["obs_houses"] = houses
    hdr["types"] = types
    hdr["entities"] = ents
    return hdr


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--instance", required=True)
    ap.add_argument("--entities", action="store_true", help="输出实体表")
    ap.add_argument("--limit", type=int, default=20)
    ap.add_argument("--house", type=int, default=None, help="只看某房号")
    ap.add_argument("--loop", type=int, default=0)
    ap.add_argument("--interval", type=float, default=0.5)
    ns = ap.parse_args()

    name, p = attach(ns.instance)
    snap = snapshot(p)
    if snap["magic"] != MAGIC:
        print(json.dumps({"error": "obs block not initialised", "name": name, "raw": {k: snap[k] for k in HEADER}}, ensure_ascii=False))
        return 2

    n = ns.loop if ns.loop > 0 else 1
    for i in range(n):
        s = snapshot(p)
        out = {k: s[k] for k in HEADER}
        out["obs_houses"] = s["obs_houses"]
        if ns.entities:
            ents = s["entities"]
            if ns.house is not None:
                ents = [e for e in ents if e["house"] == ns.house]
            out["entities"] = ents[: ns.limit]
            out["entities_total"] = len(s["entities"])
        print(json.dumps(out, ensure_ascii=False))
        if i + 1 < n:
            time.sleep(ns.interval)
    return 0


if __name__ == "__main__":
    sys.exit(main())
