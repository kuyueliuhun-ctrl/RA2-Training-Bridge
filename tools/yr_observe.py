#!/usr/bin/env python3
"""读取实例的帧边界观测快照（obs v6：实体表 + 类型目录 + **地形区**）。seqlock 一致性读取。

用法：
  py -3 tools/yr_observe.py --instance .local/instances/inst01 [--entities] [--limit 20]
                            [--house 0] [--relation 3] [--kind 2] [--fps 5] [--loop N --interval S]
  py -3 tools/yr_observe.py --instance DIR --terrain                # 地形摘要（地板/障碍直方图）
  py -3 tools/yr_observe.py --instance DIR --terrain-kinds          # 类型字典（下标/hash/名称/flags）
  py -3 tools/yr_observe.py --instance DIR --terrain-cell 54 34     # 单格详情
  py -3 tools/yr_observe.py --instance DIR --terrain-box 30 20 70 50  # 区域 ASCII 图
  py -3 tools/yr_observe.py --instance DIR --terrain-changes 20     # 最近变化（墙被造/树被烧/矿蔓延…）
  py -3 tools/yr_observe.py --instance DIR --terrain-ppm out.ppm    # 分类图（P6，可视检查）
  py -3 tools/yr_observe.py --instance DIR --canplace [--canplace-wait 5]  # 建筑放置查询（v8）
  py -3 tools/yr_observe.py --instance DIR --canplace-cell 30 30    # 单格：这格能不能放
  py -3 tools/yr_observe.py --instance DIR --canplace-ppm out.pgm   # 可放掩码图（白=可放）

布局版本：v6（2026-10-15 起）。v5 及更早布局不同，本工具会显式报错而不是误读。
  header（96 B）: magic(I) version(I) + 22×long(seq frame match_id seed in_match player_index money
          power_output power_drain owned_* ×5 defeated houses entity_count type_count rng1 rng2
          obs_filter max_entities)
  types[2048]（48 B/项）: hash kind sight ammo passengers flags name[24]（flags: 1 工程师 2 可展开 4 可载员）
  1×long obs_house_count, houses[8]（40 B/项）
  entities[16384]（76 B/项 = 19×long）: id whatami type_hash house x y z health mission is_building
          target_id relation alive controllable visible veterancy_x100 passengers max_passengers cap_flags
          （relation: 1 self 2 ally 3 enemy 4 neutral）
  ---- v6 地形区（独立 seqlock：terr_seq 奇=写入中）----
  14×long: terr_seq terr_frame terr_match_id terr_width terr_height terr_origin_x terr_origin_y
          terr_cells terr_truncated terr_scan_frame terr_change_write terr_hp_count
          terr_overlay_count terr_terrain_count
  terrOverlay[256] / terrTerrain[256]（36 B/项）: hash flags strength name[24]
  terrHp[2048]（8 B/项）: cell hp                       （可破坏物当前血量，稀疏）
  terrChanges[256]（16 B/项）: frame cell old_packed new_packed
  terrCells[262144]（4 B/项）: 见下方位域
  格阵位域: [0:3] LandType [4] 有覆盖物 [5:12] 覆盖物下标 [13] 有地表物 [14:21] 地表物下标
          [22] 桥 [23] 遮蔽 [24] 建筑 [25] 载具 [26] 步兵 [27] 飞行器 [28] 箱子 [29] 墙类 [30] 岩石
  ---- v7 生产/支援技能 ----
  4×long: prod_count prod_cap super_count super_cap
  prod[256]（24 B/项）: house kind type_hash progress_x1000 queued flags（kind 1 建筑 2 载具 3 步兵 4 飞行器；
          flags b0 完工待放 b1 本机玩家）
  supers[128]（24 B/项）: house type_hash ready charge_left recharge_time flags（flags b0 IsPresent b1 挂起
          b2 一次性 b3 需电）
  ---- v8 放置查询（独立 seqlock：place_seq 奇=写入中）----
  16×long: place_seq place_frame place_match_id place_type_hash place_house place_state place_total
          place_scanned place_ok place_width place_height place_origin_x place_origin_y
          place_req_lo place_req_hi place_flags（b0 = 地图超容量被截断）
  place_mask[262144]（1 B/格；1 = 引擎裁定"可放"；行优先 i = y*width + x，坐标 = origin + 下标）
  place_state: 0 无结果/已作废 / 1 扫描中 / 2 完成 / 负 = 错误码（-22 房没了 -28 类型不是建筑
          -29 查询被配置关闭 -30 地图尺寸无效 -31 扫描中换图）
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
VERSION = 8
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
PROD = ["house", "kind", "type_hash", "progress_x1000", "queued", "flags"]
PROD_CAP = 256
SUPER = ["house", "type_hash", "ready", "charge_left", "recharge_time", "flags"]
SUPER_CAP = 128
ENT = ["id", "whatami", "type_hash", "house", "x", "y", "z", "health", "mission", "is_building",
       "target_id", "relation", "alive", "controllable", "visible", "veterancy_x100",
       "passengers", "max_passengers", "cap_flags"]
MAX_ENT = 16384

# ---- 地形区（v6）----
TERR_HDR = ["terr_seq", "terr_frame", "terr_match_id", "terr_width", "terr_height", "terr_origin_x",
            "terr_origin_y", "terr_cells", "terr_truncated", "terr_scan_frame", "terr_change_write",
            "terr_hp_count", "terr_overlay_count", "terr_terrain_count"]
TERR_DICT_FMT = "<III24s"      # hash flags strength name[24] = 36 B
TERR_DICT_SIZE = struct.calcsize(TERR_DICT_FMT)
TERR_DICT_CAP = 256
TERR_HP_CAP = 2048
TERR_CHANGE_CAP = 256
TERR_CELL_CAP = 512 * 512
TERR_MAX = 512 * 512

CELL_LAND_MASK = 0xF
CELL_HAS_OV = 1 << 4
CELL_OV_SHIFT = 5
CELL_HAS_TE = 1 << 13
CELL_TE_SHIFT = 14
CELL_BRIDGE = 1 << 22
CELL_SHROUDED = 1 << 23
CELL_BUILDING = 1 << 24
CELL_UNIT = 1 << 25
CELL_INFANTRY = 1 << 26
CELL_AIRCRAFT = 1 << 27
CELL_CRATE = 1 << 28
CELL_WALL = 1 << 29
CELL_ROCK = 1 << 30

LAND_NAMES = ["Clear", "Road", "Water", "Rock", "Wall", "Tiberium", "Beach", "Rough", "Ice",
              "Railroad", "Tunnel", "Weeds"]
LAND_CHARS = [".", "=", "~", "^", "W", "T", ",", ":", "*", "-", "o", ";"]
OV_FLAGS = {1: "wall", 2: "rock", 4: "rubble", 8: "tiberium", 16: "crate", 32: "explodes",
            64: "chain", 128: "overrides"}
TE_FLAGS = {1: "flammable", 2: "water", 4: "spawns_tiberium", 8: "veinhole", 16: "animated"}

# ---- 区段偏移 ----
FMT = ("<II" + "l" * (len(HEADER) - 2)
       + ("llllll24s") * MAX_TYPE
       + "l"
       + "l" * (MAX_HOUSE * len(HOUSE))
       + "l" * (MAX_ENT * len(ENT)))
FMT_SIZE = struct.calcsize(FMT)            # 基础段字节数（地形区/生产段按偏移单独读）
SIZE_BASE = FMT_SIZE
TERR_OFF = SIZE_BASE
TERR_HDR_SIZE = 4 * len(TERR_HDR)
DICT_OFF = TERR_OFF + TERR_HDR_SIZE
TERR_OFF_OVERLAY = DICT_OFF
TERR_OFF_TERRAIN = DICT_OFF + TERR_DICT_CAP * TERR_DICT_SIZE
TERR_OFF_HP = TERR_OFF_TERRAIN + TERR_DICT_CAP * TERR_DICT_SIZE
TERR_OFF_CHANGES = TERR_OFF_HP + TERR_HP_CAP * 8
TERR_OFF_CELLS = TERR_OFF_CHANGES + TERR_CHANGE_CAP * 16
# 生产/支援技能段（v7）：位于地形区之后，按偏移单独读（主 seq 保护）
PROD_OFF = TERR_OFF_CELLS + TERR_CELL_CAP * 4
PROD_SIZE = 4 * 4 + PROD_CAP * 4 * len(PROD) + SUPER_CAP * 4 * len(SUPER)

# 放置查询段（v8）：位于生产段之后，独立 seqlock（place_seq）
PLACE_HDR = ["place_seq", "place_frame", "place_match_id", "place_type_hash", "place_house",
             "place_state", "place_total", "place_scanned", "place_ok", "place_width", "place_height",
             "place_origin_x", "place_origin_y", "place_req_lo", "place_req_hi", "place_flags"]
PLACE_HDR_SIZE = 4 * len(PLACE_HDR)
PLACE_MASK_CAP = 512 * 512
PLACE_OFF = PROD_OFF + PROD_SIZE
PLACE_MASK_OFF = PLACE_OFF + PLACE_HDR_SIZE
PLACE_STATE = {0: "none", 1: "scanning", 2: "done"}
SIZE = PLACE_MASK_OFF + PLACE_MASK_CAP        # == 游戏侧 sizeof(ObsBlock)


def prodsupers(p, tries=300, types=None):
    """生产队列 + 支援技能（读前后各取一次 seq，保证一致）"""
    seq1 = seq2 = None
    for _ in range(tries):
        seq1 = ctypes.c_int.from_address(p + 8).value
        if seq1 & 1:
            time.sleep(0.0005); continue
        buf = ctypes.string_at(p + PROD_OFF, PROD_SIZE)
        seq2 = ctypes.c_int.from_address(p + 8).value
        if seq1 == seq2:
            break
        time.sleep(0.0005)
    vals = struct.unpack("<%dl" % (PROD_SIZE // 4), buf)
    out = {"prod_count": vals[0], "prod_cap": vals[1], "super_count": vals[2], "super_cap": vals[3]}
    b = 4
    out["prod"] = [dict(zip(PROD, vals[b + i * len(PROD): b + (i + 1) * len(PROD)]))
                   for i in range(min(max(out["prod_count"], 0), PROD_CAP))]
    b += PROD_CAP * len(PROD)
    out["supers"] = [dict(zip(SUPER, vals[b + i * len(SUPER): b + (i + 1) * len(SUPER)]))
                     for i in range(min(max(out["super_count"], 0), SUPER_CAP))]
    if types:
        name_of = {}
        for e in types:
            name_of[e["hash"]] = e["name"]
            name_of[e["hash"] & 0xFFFFFFFF] = e["name"]
        for e in out["prod"] + out["supers"]:
            hk = e["type_hash"]
            e["type_name"] = name_of.get(hk) or name_of.get(hk & 0xFFFFFFFF) or name_of.get((hk + (1 << 32)) & 0xFFFFFFFF) or "?"
    return out

# ---- 放置查询读取（v8）----
def place(p, tries=300, want_mask=True):
    """建筑放置查询结果。place_state: 0 无结果/已作废, 1 扫描中, 2 完成, 负 = 错误码。"""
    raw = None
    for _ in range(tries):
        a = ctypes.string_at(p + PLACE_OFF, PLACE_HDR_SIZE)
        va = struct.unpack("<%dl" % len(PLACE_HDR), a)
        if va[0] & 1:
            time.sleep(0.0005); continue
        b = ctypes.string_at(p + PLACE_OFF, PLACE_HDR_SIZE)
        vb = struct.unpack("<%dl" % len(PLACE_HDR), b)
        if va[0] == vb[0]:
            raw = vb
            break
        time.sleep(0.0005)
    if raw is None:
        return None
    t = dict(zip(PLACE_HDR, raw))
    t["state_name"] = PLACE_STATE.get(t["place_state"],
                                     ("error" if t["place_state"] < 0 else "?"))
    t["truncated"] = 1 if (t["place_flags"] & 1) else 0
    if want_mask and t["place_width"] > 0 and t["place_height"] > 0 and t["place_total"] > 0:
        n = min(t["place_total"], PLACE_MASK_CAP)
        t["mask"] = ctypes.string_at(p + PLACE_MASK_OFF, n)     # bytes: 1 = 可放
    return t


def place_cell(t, x, y):
    """按地图坐标读一个格子的判定：1 = 可放 / 0 = 不可 / None = 越界或还没扫到"""
    gx = x - t["place_origin_x"]
    gy = y - t["place_origin_y"]
    if gx < 0 or gy < 0 or gx >= t["place_width"] or gy >= t["place_height"]:
        return None
    i = gy * t["place_width"] + gx
    mask = t.get("mask", b"")
    if i >= min(t["place_scanned"], len(mask)):
        return None
    return mask[i]


def write_place_pgm(t, path):
    """把可放掩码写成 PGM（P5，白=可放，黑=不可放或未扫描）"""
    w, h = t["place_width"], t["place_height"]
    mask = t.get("mask", b"")
    n = min(t["place_scanned"], len(mask))
    with open(path, "wb") as f:
        f.write(b"P5\n%d %d\n255\n" % (w, h))
        for y in range(h):
            row = bytearray(w)
            base = y * w
            for x in range(w):
                i = base + x
                if i < n and mask[i]:
                    row[x] = 255
            f.write(bytes(row))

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
        raise SystemExit("MapViewOfFile failed err=%d (size=%d；若游戏用旧版 DLL 会映射失败)" % (ctypes.get_last_error(), SIZE))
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
        a = struct.unpack(FMT, ctypes.string_at(p, FMT_SIZE))
        if a[2] & 1:
            time.sleep(0.0005); continue
        b = struct.unpack(FMT, ctypes.string_at(p, FMT_SIZE))
        if a[2] == b[2]:
            break
        time.sleep(0.0005)
    hdr = dict(zip(HEADER, b[:len(HEADER)]))
    tb = len(HEADER)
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
        off = eb + i * len(ENT)
        ents.append(dict(zip(ENT, b[off:off + len(ENT)])))
    hdr["obs_houses"] = houses
    hdr["types"] = types
    hdr["entities"] = ents
    return hdr


# ---- 地形区读取 ----
def terrain(p, want_grid=True, want_hp=True, want_changes=0, tries=300):
    raw_hdr = None
    for _ in range(tries):
        a = ctypes.string_at(p + TERR_OFF, TERR_HDR_SIZE)
        va = struct.unpack("<" + "l" * len(TERR_HDR), a)
        if va[0] & 1:
            time.sleep(0.0005); continue
        b = ctypes.string_at(p + TERR_OFF, TERR_HDR_SIZE)
        vb = struct.unpack("<" + "l" * len(TERR_HDR), b)
        if va[0] == vb[0]:
            raw_hdr = vb
            break
        time.sleep(0.0005)
    if raw_hdr is None:
        return None
    t = dict(zip(TERR_HDR, raw_hdr))

    def dicts(off):
        rows = []
        buf = ctypes.string_at(p + off, TERR_DICT_CAP * TERR_DICT_SIZE)
        for i in range(TERR_DICT_CAP):
            h, f, s, nm = struct.unpack(TERR_DICT_FMT, buf[i * TERR_DICT_SIZE:(i + 1) * TERR_DICT_SIZE])
            rows.append({"index": i, "hash": h, "flags": f, "strength": s,
                         "name": nm.split(b"\0", 1)[0].decode("latin1", "replace")})
        return rows

    t["overlay_dict"] = dicts(TERR_OFF_OVERLAY)
    t["terrain_dict"] = dicts(TERR_OFF_TERRAIN)
    if want_hp:
        t["hp"] = []
        buf = ctypes.string_at(p + TERR_OFF_HP, min(t["terr_hp_count"], TERR_HP_CAP) * 8)
        for i in range(min(t["terr_hp_count"], TERR_HP_CAP)):
            cell, hp = struct.unpack("<ll", buf[i * 8:(i + 1) * 8])
            t["hp"].append({"cell": cell, "hp": hp})
    if want_changes:
        t["changes"] = []
        n = min(t["terr_change_write"], TERR_CHANGE_CAP, want_changes)
        start = t["terr_change_write"] - n
        buf = ctypes.string_at(p + TERR_OFF_CHANGES, TERR_CHANGE_CAP * 16)
        for k in range(n):
            i = (start + k) % TERR_CHANGE_CAP
            fr, cell, old, new = struct.unpack("<llII", buf[i * 16:(i + 1) * 16])
            t["changes"].append({"frame": fr, "cell": cell, "old": old, "new": new})
    if want_grid:
        n = min(t["terr_cells"], TERR_CELL_CAP)
        buf = ctypes.string_at(p + TERR_OFF_CELLS, n * 4)
        t["cells"] = list(struct.unpack("<%dI" % n, buf))
    return t


def cell_at(t, x, y):
    """把地图坐标换成格阵下标（terr_origin 一般 0,0）"""
    gx = x - t["terr_origin_x"]
    gy = y - t["terr_origin_y"]
    if gx < 0 or gy < 0 or gx >= t["terr_width"] or gy >= t["terr_height"]:
        return None
    idx = gy * t["terr_width"] + gx
    if idx >= len(t.get("cells", [])):
        return None
    return idx


def decode_cell(t, packed):
    land = packed & CELL_LAND_MASK
    out = {"packed": packed, "land": land, "land_name": LAND_NAMES[land] if land < len(LAND_NAMES) else "?"}
    if packed & CELL_HAS_OV:
        oi = (packed >> CELL_OV_SHIFT) & 0xFF
        d = t["overlay_dict"][oi]
        out["overlay"] = {"index": oi, "name": d["name"], "hash": d["hash"], "strength": d["strength"],
                          "flags": [n for b, n in OV_FLAGS.items() if d["flags"] & b]}
    if packed & CELL_HAS_TE:
        ti = (packed >> CELL_TE_SHIFT) & 0xFF
        d = t["terrain_dict"][ti]
        out["terrain"] = {"index": ti, "name": d["name"], "hash": d["hash"], "strength": d["strength"],
                          "flags": [n for b, n in TE_FLAGS.items() if d["flags"] & b]}
    for bit, key in ((CELL_BRIDGE, "bridge"), (CELL_SHROUDED, "shrouded"), (CELL_BUILDING, "building"),
                     (CELL_UNIT, "unit"), (CELL_INFANTRY, "infantry"), (CELL_AIRCRAFT, "aircraft"),
                     (CELL_CRATE, "crate"), (CELL_WALL, "wall"), (CELL_ROCK, "rock")):
        if packed & bit:
            out[key] = 1
    return out


def cell_char(t, packed):
    land = packed & CELL_LAND_MASK
    if packed & CELL_HAS_TE:
        return "t"
    if packed & CELL_HAS_OV:
        oi = (packed >> CELL_OV_SHIFT) & 0xFF
        f = t["overlay_dict"][oi]["flags"]
        if f & 1:
            return "w"
        if f & 2:
            return "R"
        if f & 8:
            return "T"
        if f & 16:
            return "C"
        if f & 4:
            return "r"
    if packed & CELL_BRIDGE:
        return "#"
    if packed & CELL_BUILDING:
        return "B"
    if packed & CELL_UNIT:
        return "u"
    if packed & CELL_INFANTRY:
        return "i"
    if packed & CELL_AIRCRAFT:
        return "a"
    return LAND_CHARS[land] if land < len(LAND_CHARS) else "?"


def terrain_summary(t) -> dict:
    cells = t.get("cells", [])
    land = [0] * len(LAND_NAMES)
    ov_count, te_count, walls, rocks, tiberium, crates, bridges, shrouded = (0,) * 8
    occ = {"building": 0, "unit": 0, "infantry": 0, "aircraft": 0}
    ov_kinds, te_kinds = {}, {}
    for packed in cells:
        l = packed & CELL_LAND_MASK
        if l < len(land):
            land[l] += 1
        if packed & CELL_HAS_OV:
            ov_count += 1
            oi = (packed >> CELL_OV_SHIFT) & 0xFF
            ov_kinds[oi] = ov_kinds.get(oi, 0) + 1
            if packed & CELL_WALL:
                walls += 1
            if packed & CELL_ROCK:
                rocks += 1
            f = t["overlay_dict"][oi]["flags"]
            if f & 8:
                tiberium += 1
            if f & 16:
                crates += 1
        if packed & CELL_HAS_TE:
            te_count += 1
            ti = (packed >> CELL_TE_SHIFT) & 0xFF
            te_kinds[ti] = te_kinds.get(ti, 0) + 1
        if packed & CELL_BRIDGE:
            bridges += 1
        if packed & CELL_SHROUDED:
            shrouded += 1
        for bit, key in ((CELL_BUILDING, "building"), (CELL_UNIT, "unit"),
                         (CELL_INFANTRY, "infantry"), (CELL_AIRCRAFT, "aircraft")):
            if packed & bit:
                occ[key] += 1
    return {
        "width": t["terr_width"], "height": t["terr_height"],
        "origin": [t["terr_origin_x"], t["terr_origin_y"]],
        "cells": t.get("cells") and len(cells) or 0, "truncated": t["terr_truncated"],
        "scan_frame": t["terr_scan_frame"], "frame": t["terr_frame"], "match_id": t["terr_match_id"],
        "land": {LAND_NAMES[i]: land[i] for i in range(len(land)) if land[i]},
        "overlay_total": ov_count, "terrain_objects": te_count,
        "walls": walls, "rocks": rocks, "tiberium": tiberium, "crates": crates,
        "bridges": bridges, "shrouded": shrouded, "occupied": occ,
        "overlay_kinds": [{"index": k, "name": t["overlay_dict"][k]["name"], "count": v,
                           "flags": [n for b, n in OV_FLAGS.items() if t["overlay_dict"][k]["flags"] & b]}
                          for k, v in sorted(ov_kinds.items(), key=lambda kv: -kv[1])],
        "terrain_kinds": [{"index": k, "name": t["terrain_dict"][k]["name"], "count": v,
                           "flags": [n for b, n in TE_FLAGS.items() if t["terrain_dict"][k]["flags"] & b]}
                          for k, v in sorted(te_kinds.items(), key=lambda kv: -kv[1])],
        "hp_entries": len(t.get("hp", [])),
    }


def write_ppm(t, path: str) -> None:
    w, h = t["terr_width"], t["terr_height"]
    cells = t["cells"]
    colors = {".": (30, 30, 30), "=": (110, 110, 110), "~": (20, 40, 120), "^": (140, 140, 140),
              "W": (200, 200, 200), "T": (0, 200, 60), ",": (190, 170, 90), ":": (120, 100, 60),
              "*": (200, 220, 255), "-": (150, 120, 80), "o": (90, 60, 30), ";": (60, 120, 40),
              "w": (220, 220, 120), "R": (160, 160, 160), "t": (30, 140, 30), "C": (255, 220, 0),
              "#": (150, 90, 30), "B": (220, 60, 60), "u": (60, 60, 220), "i": (90, 180, 240),
              "a": (240, 120, 200), "?": (255, 0, 255)}
    rows = []
    for y in range(h):
        row = []
        for x in range(w):
            idx = y * w + x
            packed = cells[idx] if idx < len(cells) else 0
            row.extend(colors.get(cell_char(t, packed), (255, 0, 255)))
        rows.append(bytes(row))
    with open(path, "wb") as f:
        f.write(b"P6\n%d %d\n255\n" % (w, h))
        for r in rows:
            f.write(r)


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
    ap.add_argument("--production", action="store_true", help="生产队列 + 支援技能表（v7）")
    ap.add_argument("--terrain", action="store_true", help="地形摘要")
    ap.add_argument("--terrain-kinds", action="store_true", help="类型字典全表")
    ap.add_argument("--terrain-cell", type=int, nargs=2, default=None, metavar=("X", "Y"))
    ap.add_argument("--terrain-box", type=int, nargs=4, default=None, metavar=("X0", "Y0", "X1", "Y1"))
    ap.add_argument("--terrain-changes", type=int, default=0, help="最近 N 条变化")
    ap.add_argument("--terrain-ppm", type=str, default="", help="写分类图（P6）")
    ap.add_argument("--canplace", action="store_true", help="建筑放置查询结果（v8：状态/进度/可放格数/包围盒）")
    ap.add_argument("--canplace-cell", type=int, nargs=2, default=None, metavar=("X", "Y"),
                    help="单格查询结果的读取（1 可放 / 0 不可 / null 未扫到）")
    ap.add_argument("--canplace-ppm", type=str, default="", help="把可放掩码写成 PGM（P5，白=可放）")
    ap.add_argument("--canplace-wait", type=float, default=0.0, help="先等扫描完成（秒）")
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

    if ns.production:
        print(json.dumps(prodsupers(p, types=snap["types"]), ensure_ascii=False, indent=1))
        return 0

    if ns.canplace or ns.canplace_cell or ns.canplace_ppm:
        t = None
        deadline = time.time() + max(0.0, ns.canplace_wait)
        while True:
            t = place(p)
            if t is None or t["place_state"] != 1 or time.time() >= deadline:
                break
            time.sleep(0.05)
        if t is None:
            print(json.dumps({"error": "放置查询段不可读（需要 v8 DLL；或 place_seq 一直为奇）"},
                             ensure_ascii=False))
            return 6
        out = {"state": t["place_state"], "state_name": t["state_name"],
               "frame": t["place_frame"], "match_id": t["place_match_id"],
               "type_hash": t["place_type_hash"], "house": t["place_house"],
               "total": t["place_total"], "scanned": t["place_scanned"], "ok": t["place_ok"],
               "grid": [t["place_width"], t["place_height"]],
               "origin": [t["place_origin_x"], t["place_origin_y"]],
               "truncated": t["truncated"], "seq": t["place_seq"]}
        if t["place_type_hash"]:
            out["type_name"] = next((e["name"] for e in snap["types"]
                                     if e["hash"] == t["place_type_hash"]), "?")
        if ns.canplace_cell:
            x, y = ns.canplace_cell
            v = place_cell(t, x, y)
            out["cell"] = {"x": x, "y": y, "can_place": None if v is None else int(v)}
            print(json.dumps(out, ensure_ascii=False))
            return 0
        if ns.canplace_ppm:
            write_place_pgm(t, ns.canplace_ppm)
            out["ppm"] = ns.canplace_ppm
        mask = t.get("mask", b"")
        n = min(t["place_scanned"], len(mask))
        if n > 0 and t["place_width"] > 0:
            xs, ys, ok = [], [], 0
            for i in range(n):
                if mask[i]:
                    ok += 1
                    xs.append(i % t["place_width"])
                    ys.append(i // t["place_width"])
            out["scanned_ok"] = ok
            if xs:
                out["bbox"] = {"x0": min(xs), "y0": min(ys), "x1": max(xs), "y1": max(ys)}
        print(json.dumps(out, ensure_ascii=False, indent=1))
        return 0

    want_terrain = bool(ns.terrain or ns.terrain_kinds or ns.terrain_cell or ns.terrain_box
                        or ns.terrain_changes or ns.terrain_ppm)
    if want_terrain:
        t = terrain(p, want_grid=True, want_hp=True, want_changes=ns.terrain_changes)
        if not t:
            print(json.dumps({"error": "地形区尚未写入（terr_seq 一直为奇；检查 ObsTerrain 配置与是否进局）"}, ensure_ascii=False))
            return 4
        if ns.terrain_kinds:
            rows = []
            for tag, key, cap in (("overlay", "overlay_dict", t["terr_overlay_count"]),
                                  ("terrain", "terrain_dict", t["terr_terrain_count"])):
                for d in t[key][:max(0, cap)]:
                    rows.append({"kind": tag, **d})
            print(json.dumps({"size": [t["terr_width"], t["terr_height"]],
                              "overlay_count": t["terr_overlay_count"],
                              "terrain_count": t["terr_terrain_count"], "dict": rows},
                             ensure_ascii=False, indent=1))
            return 0
        if ns.terrain_cell:
            idx = cell_at(t, ns.terrain_cell[0], ns.terrain_cell[1])
            if idx is None:
                print(json.dumps({"error": "格子越界", "cell": ns.terrain_cell}, ensure_ascii=False))
                return 5
            d = decode_cell(t, t["cells"][idx])
            d["x"], d["y"] = ns.terrain_cell
            hp = [e for e in t.get("hp", []) if e["cell"] == idx]
            d["hp"] = hp[0]["hp"] if hp else None
            print(json.dumps(d, ensure_ascii=False))
            return 0
        if ns.terrain_box:
            x0, y0, x1, y1 = ns.terrain_box
            lines = []
            for y in range(y0, y1 + 1):
                row = []
                for x in range(x0, x1 + 1):
                    idx = cell_at(t, x, y)
                    row.append(cell_char(t, t["cells"][idx]) if idx is not None and idx < len(t["cells"]) else " ")
                lines.append("%4d %s" % (y, "".join(row)))
            print(json.dumps({"legend": ". Clear/= Road/~ Water/^ Rock/W Wall/T Tiberium/, Beach/: Rough/"
                                        "* Ice/- Rail/o Tunnel/; Weeds | w 墙类/R 岩石/t 树或地表物/"
                                        "C 箱子/# 桥/B 建筑/u 载具/i 步兵/a 飞行器"},
                             ensure_ascii=False))
            print("     " + "".join(str((x0 + i) // 100 % 10) for i in range(x1 - x0 + 1)))
            print("     " + "".join(str((x0 + i) // 10 % 10) for i in range(x1 - x0 + 1)))
            print("     " + "".join(str((x0 + i) % 10) for i in range(x1 - x0 + 1)))
            print("\n".join(lines))
            return 0
        if ns.terrain_ppm:
            write_ppm(t, ns.terrain_ppm)
            s = terrain_summary(t)
            print(json.dumps({"ppm": ns.terrain_ppm, "size": [s["width"], s["height"]],
                              "note": "颜色：地板按类型；障碍覆盖：w 墙/R 石/t 树/C 箱/# 桥/B 建筑/u 载具/i 步兵/a 飞行器"},
                             ensure_ascii=False))
            return 0
        out = terrain_summary(t)
        if ns.terrain_changes:
            out["changes"] = t.get("changes", [])
        if ns.terrain:
            out["hp_sample"] = [{"cell": e["cell"], "hp": e["hp"],
                                 "x": e["cell"] % t["terr_width"] + t["terr_origin_x"],
                                 "y": e["cell"] // t["terr_width"] + t["terr_origin_y"]}
                                for e in t.get("hp", [])[:10]]
        print(json.dumps(out, ensure_ascii=False))
        return 0

    fps = None
    if ns.fps > 0:
        a = snapshot(p); t0 = time.time(); time.sleep(ns.fps); b2 = snapshot(p); t1 = time.time()
        fps = round((b2["frame"] - a["frame"]) / max(1e-6, t1 - t0), 2)

    n = ns.loop if ns.loop > 0 else 1
    for i in range(n):
        s = snapshot(p)
        out = {k: s[k] for k in HEADER}
        out["obs_houses"] = s["obs_houses"]
        ps2 = prodsupers(p)
        out["prod_count"] = ps2["prod_count"]
        out["super_count"] = ps2["super_count"]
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
