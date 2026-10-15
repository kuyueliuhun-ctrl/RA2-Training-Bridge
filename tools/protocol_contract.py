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
    "VERSION": 5,
    "SIZE": 1343908,          # == 游戏侧 sizeof(ObsBlock)
    "MAX_TYPE": 2048,
    "MAX_ENT": 16384,
    "len(TYPE)": 6,
    "len(ENT)": 19,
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
    }
    bad = []
    for k, v in EXPECT.items():
        if got[k] != v:
            bad.append("%s: 期望 %r，实际 %r" % (k, v, got[k]))
    # 结构尺寸自洽：96 + 2048*48 + 4 + 8*40 + 16384*76
    calc = 8 + 4 * (len(y.HEADER) - 2) + y.MAX_TYPE * (4 * len(y.TYPE) + 24) + 4 \
        + y.MAX_HOUSE * 4 * len(y.HOUSE) + y.MAX_ENT * 4 * len(y.ENT)
    if calc != y.SIZE:
        bad.append("FMT 尺寸自洽失败：%d != %d" % (calc, y.SIZE))
    return bad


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
    if s["entity_count"] > y.MAX_ENT or s["type_count"] > y.MAX_TYPE:
        bad.append("计数越界：entity_count=%d type_count=%d" % (s["entity_count"], s["type_count"]))
    return bad


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--instance", default=None, help="实例目录（给了就顺带校验活段）")
    ns = ap.parse_args()
    bad = check_static()
    if ns.instance:
        bad += check_live(ns.instance)
    if bad:
        print("契约测试失败：")
        for b in bad:
            print("  - " + b)
        return 1
    print("契约测试通过：SIZE=%d VERSION=%d 类型 %d / 实体 %d（%d 字段）"
          % (y.SIZE, y.VERSION, y.MAX_TYPE, y.MAX_ENT, len(y.ENT)))
    return 0


if __name__ == "__main__":
    sys.exit(main())
