#!/usr/bin/env python3
"""读取实例的帧边界观测快照（obs v5，含实体表与类型目录）。seqlock 一致性读取。

用法：
  py -3 tools/yr_observe.py --instance .local/instances/inst01 [--entities] [--limit 20]
                            [--house 0] [--relation 3] [--kind 2] [--fps 5] [--loop N --interval S]

布局版本：v5（2026-10-15 起）。旧版 v3/v4 布局不同，本工具会显式报错而不是误读。
  header: magic(I) version(I) + 22×long(seq frame match_id seed in_match player_index money
          power_output power_drain owned_units owned_buildings owned_infantry owned_aircraft
          owned_navy defeated houses entity_count type_count rng1 rng2 obs_filter max_entities)
  types[2048]: hash kind sight ammo passengers flags name[24]      （flags: 1 工程师 2 可展开 4 可载员）
  1×long obs_house_count, houses[8]: index is_human money power_output power_drain units
          buildings infantry aircraft defeated
  entities[16384]: id whatami type_hash house x y z health mission is_building target_id
          relation alive controllable visible veterancy_x100 passengers max_passengers cap_flags
          （relation: 1 self 2 ally 3 enemy 4 neutral）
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
VERSION = 5
HEADER = ["magic", "version", "seq", "frame", "match_id", "seed", "in_match", "player_index",
          "money", "power_output", "power_drain", "owned_units", "owned_buildings",
          "owned_infantry", "owned_aircraft", "owned_navy", "defeated", "houses", "entity_count",
          "type_count", "rng1", "rng2", "obs_filter", "max_entities"]
TYPE = ["hash", "kind", "sight", "ammo", "passengers", "flags"]
TYPE_NAME_LEN = 24
MAX_TYPE = 2048
HOUSE = ["index", "is_human", "money", "power_output", "power_drain", "units", "buildings",
         "infantry", "aircraft", "defeated"]
MAX_HOUSE = 8
ENT = ["id", "whatami", "type_hash", "house", "x", "y", "z", "health", "mission", "is_building",
       "target_id", "relation", "alive", "controllable", "visible", "veterancy_x100",
       "passengers", "max_passengers", "cap_flags"]
MAX_ENT = 16384
WRITTEN_ENT = 19          # 实际会写进块的实体字段数（= len(ENT)）
FMT = ("<II" + "l" * (len(HEADER) - 2)
       + ("llllll24s") * MAX_TYPE            # 类型目录：hash/kind/sight/ammo/passengers/flags + name[24]
       + "l"                                # obs_house_count
       + "l" * (MAX_HOUSE * len(HOUSE))
       + "l" * (MAX_ENT * WRITTEN_ENT))
SIZE = struct.calcsize(FMT)
FILE_MAP_ALL_ACCESS = 0xF001F

RELATION = {1: "self", 2: "ally", 3: "enemy", 4: "neutral"}
TYPE_FLAGS = {1: "engineer", 2: "deployable", 4: "transport"}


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
        raise SystemExit("CreateFileMapping failed err=%d (name=%s, size=%d)" % (ctypes.get_last_error(), name, SIZE))
    p = k32.MapViewOfFile(h, FILE_MAP_ALL_ACCESS, 0, 0, SIZE)
    if not p:
        raise SystemExit("MapViewOfFile failed err=%d (size=%d；若游戏用旧版 DLL，块更小会映射失败)" % (ctypes.get_last_error(), SIZE))
    return name, p


def _split_types(tuple_slice, base):
    out = []
    for i in range(MAX_TYPE):
        off = base + i * (len(TYPE) + 1)
        vals = tuple_slice[off: off + len(TYPE)]
        raw = tuple_slice[off + len(TYPE)]
        name = raw.split(b"\0", 1)[0].decode("latin1", "replace")
        out.append(dict(zip(TYPE, vals), name=name))
    return out


def snapshot(p, tries=300):
    a = b = None
    for _ in range(tries):
        a = struct.unpack(FMT, ctypes.string_at(p, SIZE))
        if a[2] & 1:
            time.sleep(0.0005); continue
        b = struct.unpack(FMT, ctypes.string_at(p, SIZE))
        if a[2] == b[2]:
            break
        time.sleep(0.0005)
    hdr = dict(zip(HEADER, b[:len(HEADER)]))
    tb = len(HEADER)
    # 类型目录：先取满 MAX_TYPE，再按 type_count 截断
    tsplit = b[tb: tb + MAX_TYPE * (len(TYPE) + 1)]
    types = _split_types(tsplit, 0)[: max(0, min(hdr["type_count"], MAX_TYPE))]
    hb = tb + MAX_TYPE * (len(TYPE) + 1)
    hcount = b[hb]
    hb += 1
    hdr["obs_house_count"] = hcount
    houses = []
    for i in range(min(hcount, MAX_HOUSE)):
        off = hb + i * len(HOUSE)
        houses.append(dict(zip(HOUSE, b[off:off + len(HOUSE)])))
    eb = hb + MAX_HOUSE * len(HOUSE)
    ents = []
    for i in range(min(hdr["entity_count"], MAX_ENT)):
        off = eb + i * WRITTEN_ENT
        ents.append(dict(zip(ENT, b[off:off + WRITTEN_ENT])))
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
    ap.add_argument("--relation", type=int, default=None, help="只看 relation（1 self 2 ally 3 enemy 4 neutral）")
    ap.add_argument("--kind", type=int, default=None, help="只看 whatami（0 Unit 1 Infantry 2 Building 6 Aircraft …）")
    ap.add_argument("--fps", type=float, default=0.0, help="先采样 N 秒算帧率")
    ap.add_argument("--loop", type=int, default=0)
    ap.add_argument("--interval", type=float, default=0.5)
    ns = ap.parse_args()

    name, p = attach(ns.instance)
    snap = snapshot(p)
    if snap["magic"] != MAGIC:
        print(json.dumps({"error": "obs block not initialised", "name": name,
                          "raw": {k: snap[k] for k in HEADER}}, ensure_ascii=False))
        return 2
    if snap["version"] != VERSION:
        print(json.dumps({"error": "obs layout mismatch: 期望 v%d，实际 v%d（需用新版 yr_hook.dll 重新部署实例）" % (VERSION, snap["version"]),
                          "name": name, "size_expected": SIZE}, ensure_ascii=False))
        return 3

    fps = None
    if ns.fps > 0:
        a = snapshot(p); t0 = time.time(); time.sleep(ns.fps); b2 = snapshot(p); t1 = time.time()
        fps = round((b2["frame"] - a["frame"]) / max(1e-6, t1 - t0), 2)

    n = ns.loop if ns.loop > 0 else 1
    for i in range(n):
        s = snapshot(p)
        out = {k: s[k] for k in HEADER}
        out["obs_houses"] = s["obs_houses"]
        out["layout_size"] = SIZE
        if fps is not None:
            out["fps_sample"] = fps
        if ns.entities:
            ents = s["entities"]
            if ns.house is not None:
                ents = [e for e in ents if e["house"] == ns.house]
            if ns.relation is not None:
                ents = [e for e in ents if e["relation"] == ns.relation]
            if ns.kind is not None:
                ents = [e for e in ents if e["whatami"] == ns.kind]
            out["entities_total"] = len(s["entities"])
            out["entities_filtered"] = len(ents)
            out["entities"] = ents[: ns.limit]
        print(json.dumps(out, ensure_ascii=False))
        if i + 1 < n:
            time.sleep(ns.interval)
    return 0


if __name__ == "__main__":
    sys.exit(main())
