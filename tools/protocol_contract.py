#!/usr/bin/env python3
"""读写桥协议契约测试（P0）。改布局/容量后必须先过这个，再改双端代码。

用法：
  py -3 tools/protocol_contract.py                     # 只校验常量与结构尺寸
  py -3 tools/protocol_contract.py --instance DIR      # 额外校验活的观测段（版本/max_entities/尺寸自证）
"""
import argparse
import sys
import os
import struct

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import yr_observe as y   # noqa: E402

EXPECT = {
    "MAGIC": 0x4F724152,
    "VERSION": 28,
    "SIZE": 16733256,         # == 游戏侧 sizeof(ObsBlock)
    "SIZE_V14": 4039152,
    "ROUTE_INTENT_OFF": 4472820,
    "ROUTE_INTENT_ROWS_OFF": 4472840,
    "ROUTE_INTENT_ROW_SIZE_V24": 52,
    "ROUTE_INTENT_ROW_SIZE_V25": 60,
    "SIZE_V24": 5324808,
    "SIZE_V25": 5455880,
    "SIZE_V26": 11091996,
    "SIZE_V27": 16728112,
    "NATIVE_PLANNING_ROUTE_OFF": 11091996,
    "NATIVE_NAV_QUEUE_ROW_SIZE": 344,
    "COMBAT_EVENTS_OFF": 16728112,
    "COMBAT_EVENTS_HDR_SIZE": 24,
    "COMBAT_EVENT_SIZE": 20,
    "COMBAT_EVENT_HISTORY": 256,
    "PLACE_OFF": 3243544,     # 放置查询段起始（v14 实体 +4 B，整体后移）
    "BUILD_OFF": 3505752,     # 建造可用性段起始（紧跟放置掩码）
    "LIVE_MIRROR_OFF": 3509912,   # 停更镜像（主 seqlock 之外写）
    "len(PLACE_HDR)": 16,
    "PLACE_MASK_CAP": 262144,
    "len(BUILD_HDR)": 16,
    "BUILD_HDR_SIZE": 64,
    "BUILD_CAP": 2048,
    "len(LIVE_MIRROR)": 6,
    "TYPE_ENTRY_SIZE": 120,   # v9（R6）：8×long + name[64] + ini_name[24]
    "MAX_TYPE": 2048,
    "MAX_ENT": 16384,
    "len(TYPE)": 8,
    "len(ENT)": 29,       # v14：+ is_primary
    "TERR_DICT_SIZE": 36,
    "len(TERR_HDR)": 14,
    "SIZE_BASE": 2146768,
    "len(HEADER)": 35,   # v12：+ user_input_locked / can_operate
    "len(HOUSE)": 10,
    "MAX_HOUSE": 8,
    "LIVE_SIZE": 72,          # v9（R5）：独立存活段
    "LIVE_MAGIC": 0x4C724152,
    "ORE_OFF": 3509936,           # v10（R8）：矿格段（独立 seqlock）
    "ORE_CELL_OFF": 3510000,
    "ORE_CAP": 262144,
    "len(ORE_HDR)": 16,
}


def check_static() -> list:
    got = {
        "MAGIC": y.MAGIC, "VERSION": y.VERSION, "SIZE": y.SIZE,
        "SIZE_V14": y.SIZE_V14, "ROUTE_INTENT_OFF": y.ROUTE_INTENT_OFF,
        "ROUTE_INTENT_ROWS_OFF": y.ROUTE_INTENT_ROWS_OFF,
        "ROUTE_INTENT_ROW_SIZE_V24": y.ROUTE_INTENT_FMT.size,
        "ROUTE_INTENT_ROW_SIZE_V25": y.ROUTE_INTENT_FMT_V25.size,
        "SIZE_V24": y.SIZE_V24,
        "SIZE_V25": y.SIZE_V25,
        "SIZE_V26": y.SIZE_V26,
        "SIZE_V27": y.SIZE_V27,
        "NATIVE_PLANNING_ROUTE_OFF": y.NATIVE_PLANNING_ROUTE_OFF,
        "NATIVE_NAV_QUEUE_ROW_SIZE": y.NATIVE_NAV_QUEUE_ROW_SIZE,
        "COMBAT_EVENTS_OFF": y.COMBAT_EVENTS_OFF,
        "COMBAT_EVENTS_HDR_SIZE": y.COMBAT_EVENTS_HDR_FMT.size,
        "COMBAT_EVENT_SIZE": y.COMBAT_EVENT_FMT.size,
        "COMBAT_EVENT_HISTORY": y.COMBAT_EVENT_HISTORY,
        "MAX_TYPE": y.MAX_TYPE, "MAX_ENT": y.MAX_ENT,
        "len(TYPE)": len(y.TYPE), "len(ENT)": len(y.ENT),
        "len(HEADER)": len(y.HEADER), "len(HOUSE)": len(y.HOUSE), "MAX_HOUSE": y.MAX_HOUSE,
        "TERR_DICT_SIZE": y.TERR_DICT_SIZE, "len(TERR_HDR)": len(y.TERR_HDR), "SIZE_BASE": y.SIZE_BASE,
        "PLACE_OFF": y.PLACE_OFF, "len(PLACE_HDR)": len(y.PLACE_HDR), "PLACE_MASK_CAP": y.PLACE_MASK_CAP,
        "BUILD_OFF": y.BUILD_OFF, "len(BUILD_HDR)": len(y.BUILD_HDR), "BUILD_HDR_SIZE": y.BUILD_HDR_SIZE,
        "BUILD_CAP": y.BUILD_CAP, "LIVE_MIRROR_OFF": y.LIVE_MIRROR_OFF,
        "len(LIVE_MIRROR)": len(y.LIVE_MIRROR), "TYPE_ENTRY_SIZE": y.TYPE_ENTRY_SIZE,
        "LIVE_SIZE": y.LIVE_SIZE, "LIVE_MAGIC": y.LIVE_MAGIC,
        "ORE_OFF": y.ORE_OFF, "ORE_CELL_OFF": y.ORE_CELL_OFF, "ORE_CAP": y.ORE_CAP,
        "len(ORE_HDR)": len(y.ORE_HDR),
    }
    bad = []
    for k, v in EXPECT.items():
        if got[k] != v:
            bad.append("%s: 期望 %r，实际 %r" % (k, v, got[k]))
    # 校验 v14 前缀，以及当前尾部；v15–23 不移动旧区段的起始偏移。
    calc = y.SIZE_BASE + 4 * len(y.TERR_HDR) + 2 * y.TERR_DICT_CAP * y.TERR_DICT_SIZE \
        + y.TERR_HP_CAP * 8 + y.TERR_CHANGE_CAP * 16 + y.TERR_CELL_CAP * 4 \
        + 4 * 4 + 4 * (y.PROD_CAP * len(y.PROD) + y.SUPER_CAP * len(y.SUPER)) \
        + y.PLACE_HDR_SIZE + y.PLACE_MASK_CAP \
        + y.BUILD_HDR_SIZE + 2 * y.BUILD_CAP + 4 * len(y.LIVE_MIRROR) \
        + y.ORE_HDR_SIZE + 2 * y.ORE_CAP \
        + y.SB_HDR_SIZE + 4 * 4 * y.SB_CAP   # v11：原生侧栏段
    if calc != y.SIZE_V14:
        bad.append("v14 前缀尺寸自洽失败：%d != %d" % (calc, y.SIZE_V14))
    calc = y.NATIVE_NAV_QUEUE_OFF + y.NATIVE_NAV_QUEUE_HDR_FMT.size + y.MAX_ENT * y.NATIVE_NAV_QUEUE_ROW_SIZE
    if calc != y.SIZE_V26:
        bad.append("v26 尾部尺寸自洽失败：%d != %d" % (calc, y.SIZE_V26))
    calc = y.NATIVE_PLANNING_ROUTE_OFF + y.NATIVE_NAV_QUEUE_HDR_FMT.size + y.MAX_ENT * y.NATIVE_NAV_QUEUE_ROW_SIZE
    if calc != y.SIZE_V27:
        bad.append("v27 尾部尺寸自洽失败：%d != %d" % (calc, y.SIZE_V27))
    calc = y.COMBAT_EVENTS_OFF + y.COMBAT_EVENTS_HDR_FMT.size + y.COMBAT_EVENT_HISTORY * y.COMBAT_EVENT_FMT.size
    if calc != y.SIZE or y.SUPPORTED_SIZES.get(y.VERSION) != y.SIZE:
        bad.append("v28 尾部尺寸自洽失败：%d != %d" % (calc, y.SIZE))
    return bad


CTRL_EXPECT = {
    "SIZE": 3844,          # == 游戏侧 sizeof(CtrlBlock)（ctrl v5 = v4 + post_state/post_entity_id）
    "SLOT_SIZE": 216,      # 16×long + type_id[64] + type_ini_name[24] + error[64]
    "legacy_off": 56,      # 兼容视图：与历史 v1 完全一致的偏移（v5 未动 legacy 视图）
    "slots_off": 376,
    "VERSION": 5,
    "PLAN_ABI": (0x50724152, 1, 442464, 1024, 2),
    "PLAN_HEADER": 32, "PLAN_BANK": 32, "PLAN_STRIDE": 221216,
}


def check_ctrl() -> list:
    """ctrl v5 与 plan v1 的布局契约。"""
    import yr_cmd as c
    got = {"SIZE": c.SIZE, "SLOT_SIZE": c.SLOT_SIZE, "legacy_off": c.off_legacy(),
           "slots_off": c.off_slots(), "VERSION": c.VERSION, "PLAN_ABI": c.PLAN_ABI,
           "PLAN_HEADER": c.PLAN_HEADER.size, "PLAN_BANK": c.PLAN_BANK.size, "PLAN_STRIDE": c.PLAN_STRIDE}
    return ["%s: 期望 %r，实际 %r" % (k, v, got[k]) for k, v in CTRL_EXPECT.items() if got[k] != v]


def check_live(instance: str) -> list:
    name, p = y.attach(instance)
    s = y.snapshot(p)
    bad = []
    if s["magic"] != y.MAGIC:
        bad.append("观测段未初始化（magic=%#x，name=%s）" % (s["magic"], name))
        return bad
    if s["version"] != y.VERSION:
        bad.append("版本不符：游戏侧 %d，读侧期望 %d" % (s["version"], y.VERSION))
    if s["max_entities"] != y.MAX_ENT:
        bad.append("max_entities 不符：游戏侧 %d，读侧期望 %d" % (s["max_entities"], y.MAX_ENT))
    t = y.terrain(p, want_grid=False, want_hp=False)
    if t is None:
        bad.append("地形区未写入（terr_seq 一直为奇；检查 ObsTerrain 配置）")
    elif t["terr_width"] * t["terr_height"] != t["terr_cells"] and not t["terr_truncated"]:
        bad.append("地形区格数不符：%dx%d != %d" % (t["terr_width"], t["terr_height"], t["terr_cells"]))
    if s["entity_count"] > y.MAX_ENT or s["type_count"] > y.MAX_TYPE:
        bad.append("计数越界：entity_count=%d type_count=%d" % (s["entity_count"], s["type_count"]))
    # v11（R9/R10/R12）：局内应有格边界；实体身份/满血量字段必须可读
    if s["in_match"] and not s["map_bounds_valid"]:
        bad.append("局内 map_bounds_valid=0（R9 没写进来）")
    for e in (s.get("entities") or [])[:8]:
        if e.get("unique_id", 0) <= 0:
            bad.append("实体 id=%s 的 unique_id=%s（R10 没写进来）" % (e.get("id"), e.get("unique_id")))
            break
        if e.get("max_health", -2) == -2:
            bad.append("实体 id=%s 缺 max_health（R12 没写进来）" % e.get("id"))
            break
    # v9（R1）：建造段可读性/自洽
    b = y.build(p, want_mask=False)
    if b is None:
        bad.append("建造段不可读（build_seq 一直为奇）")
    else:
        if b["build_scanned"] > b["build_total"]:
            bad.append("建造段进度越界：scanned=%d total=%d" % (b["build_scanned"], b["build_total"]))
        if b["build_catalog"] > y.BUILD_CAP:
            bad.append("建造段目录数越界：%d" % b["build_catalog"])
        if b["build_state"] == 2 and b["build_scanned"] != b["build_total"] and b["build_total"]:
            bad.append("建造段完成但进度不符：%d/%d" % (b["build_scanned"], b["build_total"]))
    # v9（R6）：类型目录名字完整性（截断必须自证）
    for t in s["types"]:
        if t["name_len"] > 0 and t["name_len"] != len(t["name"]) and not t["name_truncated"]:
            bad.append("类型名字长度不自证：hash=%d name_len=%d len=%d" % (t["hash"], t["name_len"], len(t["name"])))
            break
    # v9（R2）：停更镜像可读（state/reason 由写侧明确给出，读侧不猜）
    lm = y.live_mirror(p)
    if lm is None:
        bad.append("停更镜像不可读（live_tick/live_reason）")
    elif lm["reason_name"] == "?":
        bad.append("停更原因码不认识：%d" % lm["live_reason"])
    # v9（R5）：独立存活段
    try:
        lname, lq = y.attach_live(instance)
        lv = y.live(lq)
        if lv is None:
            bad.append("存活段未初始化（magic 不符，name=%s）" % lname)
        else:
            if lv["obs_ok"] != 1:
                bad.append("存活段 obs_ok=0（主段没建起来，检查 Obs 配置）")
            if lv["frame"] <= 0:
                bad.append("存活段 frame=%d（写侧还没跑到帧边界？）" % lv["frame"])
    except SystemExit as ex:
        bad.append("存活段打不开：%s" % ex)
    return bad


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--instance", default=None, help="实例目录（给了就顺带校验活段）")
    ns = ap.parse_args()
    bad = check_static() + check_ctrl()
    if ns.instance:
        bad += check_live(ns.instance)
    if bad:
        print("契约测试失败：")
        for b in bad:
            print("  - " + b)
        return 1
    import yr_cmd as c
    print("契约测试通过：obs SIZE=%d VERSION=%d 类型 %d / 实体 %d（%d 字段）；ctrl SIZE=%d VERSION=%d 槽 %d B；plan v%d %d×%d B"
          % (y.SIZE, y.VERSION, y.MAX_TYPE, y.MAX_ENT, len(y.ENT), c.SIZE, c.VERSION,
             c.SLOT_SIZE, c.PLAN_VERSION, c.PLAN_BANKS, c.PLAN_CAPACITY))
    return 0


if __name__ == "__main__":
    sys.exit(main())
