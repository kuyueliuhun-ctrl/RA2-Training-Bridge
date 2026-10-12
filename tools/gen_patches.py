#!/usr/bin/env python3
"""从 configs/gamemd_1001.json 生成 native/yr_hook/patches.generated.h（单一事实来源，勿手改产物）。"""
import argparse
import json


def cbytes(s):
    return ", ".join("0x%02X" % int(x, 16) for x in s.split())


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--config", required=True)
    ap.add_argument("--out", required=True)
    ns = ap.parse_args()
    cfg = json.load(open(ns.config, encoding="utf-8"))
    ident = cfg.get("identity", {})
    L = []
    L.append("// 本文件由 tools/gen_patches.py 依据 configs/gamemd_1001.json 生成，请勿手改。")
    L.append("#pragma once")
    L.append("")
    L.append("struct RawPatchEntry { unsigned int addr; const unsigned char* expect; unsigned int expectLen;")
    L.append("                       const unsigned char* replace; unsigned int replaceLen; const char* name; };")
    L.append("")
    L.append("static const unsigned int kGameFileSize = %uu;" % ident.get("size", 0))
    L.append("static const unsigned int kGameCrc32 = %su;" % ident.get("crc32", "0"))
    L.append("static const unsigned int kGameTimestamp = %su;" % ident.get("timestamp", "0"))
    L.append("")
    for i, p in enumerate(cfg["patches"]):
        L.append("static const unsigned char kPatch%d_expect[] = { %s };" % (i, cbytes(p["expect"])))
        L.append("static const unsigned char kPatch%d_replace[] = { %s };" % (i, cbytes(p["replace"])))
    L.append("")
    L.append("static const RawPatchEntry kRawPatches[] = {")
    for i, p in enumerate(cfg["patches"]):
        L.append('    { %s, kPatch%d_expect, sizeof(kPatch%d_expect), kPatch%d_replace, sizeof(kPatch%d_replace), "%s" },'
                 % (p["va"], i, i, i, i, p["name"]))
    L.append("};")
    L.append("static const unsigned int kRawPatchCount = %u;" % len(cfg["patches"]))
    L.append("")
    L.append("static const char* kVerifyOnly[] = { %s };"
             % ", ".join('"%s @ %s"' % (v["name"], v["va"]) for v in cfg.get("verify_only", [])))
    L.append("static const unsigned int kVerifyOnlyCount = %u;" % len(cfg.get("verify_only", [])))
    L.append("")
    open(ns.out, "w", encoding="utf-8").write("\n".join(L))
    print("generated %s: %u patches" % (ns.out, len(cfg["patches"])))


if __name__ == "__main__":
    main()
