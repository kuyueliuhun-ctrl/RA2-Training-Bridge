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
    "VERSION": 8,
    "SIZE": 2702892,          # == 游戏侧 sizeof(ObsBlock)（v8 = v7 + 建筑放置查询段）
    "PLACE_OFF": 2440684,     # 放置查询段起始（紧跟 v7 的生产/支援技能段）
    "len(PLACE_HDR)": 16,
    "PLACE_MASK_CAP": 262144,
    "MAX_TYPE": 2048,
    "MAX_ENT": 16384,
    "len(TYPE)": 6,
    "len(ENT)": 19,
    "TERR_DICT_SIZE": 36,
    "len(TERR_HDR)": 14,
    "SIZE_BASE": 1343908,
    "len(HEADER)": 24,
    "len(HOUSE)": 10,
    "MAX_HOUSE": 8,
}


def check_static() -> list:
    got = {
        "MAGIC": y.MAGIC, "VERSION": y.VERSION, "SIZE": y.SIZE,
        "MAX_TYPE": y.MAX_TYPE, "MAX_ENT": y.MAX_ENT,
        "len(TYPE)": len(y.TYPE), "len(ENT)": len(y.ENT),
        "len(HEADER)": len(y.HEADER), "len(HOUSE)": len(y.HOUSE), "MAX_HOUSE": y.MAX_HOUSE,
        "TERR_DICT_SIZE": y.TERR_DICT_SIZE, "len(TERR_HDR)": len(y.TERR_HDR), "SIZE_BASE": y.SIZE_BASE,
        "PLACE_OFF": y.PLACE_OFF, "len(PLACE_HDR)": len(y.PLACE_HDR), "PLACE_MASK_CAP": y.PLACE_MASK_CAP,
    }
    bad = []
    for k, v in EXPECT.items():
        if got[k] != v:
            bad.append("%s: 期望 %r，实际 %r" % (k, v, got[k]))
    # 结构尺寸自洽：96 + 2048*48 + 4 + 8*40 + 16384*76
    calc = y.SIZE_BASE + 4 * len(y.TERR_HDR) + 2 * y.TERR_DICT_CAP * y.TERR_DICT_SIZE \
        + y.TERR_HP_CAP * 8 + y.TERR_CHANGE_CAP * 16 + y.TERR_CELL_CAP * 4 \
        + 4 * 4 + 4 * (y.PROD_CAP * len(y.PROD) + y.SUPER_CAP * len(y.SUPER)) \
        + y.PLACE_HDR_SIZE + y.PLACE_MASK_CAP
    if calc != y.SIZE:
        bad.append("FMT 尺寸自洽失败：%d != %d" % (calc, y.SIZE))
    return bad


CTRL_EXPECT = {
    "SIZE": 2432,          # == 游戏侧 sizeof(CtrlBlock)（ctrl v3）
    "SLOT_SIZE": 128,
    "legacy_off": 56,      # 兼容视图：与历史 v1 完全一致的偏移
    "slots_off": 376,
    "VERSION": 3,
}


def check_ctrl() -> list:
    """ctrl v3 布局契约（tools/yr_cmd.py 与 native/yr_hook/yr_hook.cpp 必须一致）。"""
    import yr_cmd as c
    got = {"SIZE": c.SIZE, "SLOT_SIZE": c.SLOT_SIZE, "legacy_off": c.off_legacy(),
           "slots_off": c.off_slots(), "VERSION": c.VERSION}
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
    print("契约测试通过：obs SIZE=%d VERSION=%d 类型 %d / 实体 %d（%d 字段）；ctrl SIZE=%d VERSION=%d 槽 %d B"
          % (y.SIZE, y.VERSION, y.MAX_TYPE, y.MAX_ENT, len(y.ENT), c.SIZE, c.VERSION, c.SLOT_SIZE))
    return 0


if __name__ == "__main__":
    sys.exit(main())
