#!/usr/bin/env python3
"""按登记表停止本项目启动的游戏实例。

安全规则（2026-10-13 事故后确立）：**只终止登记表里、且映像路径等于该实例目录下 gamemd.exe 的进程**。
同机可能存在用户自用的其它同映像名游戏（例如 Mental Omega），按映像名批量终止会误伤。
"""
import argparse
import ctypes
import json
import os
import sys
from ctypes import wintypes as wt

k32 = ctypes.WinDLL("kernel32", use_last_error=True)
PROCESS_QUERY_LIMITED_INFORMATION = 0x1000
PROCESS_TERMINATE = 0x0001
PROCESS_SYNCHRONIZE = 0x00100000
ERROR_ACCESS_DENIED = 5


def image_path(pid):
    h = k32.OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, False, pid)
    if not h:
        return None
    try:
        size = wt.DWORD(32768)
        buf = ctypes.create_unicode_buffer(size.value)
        if k32.QueryFullProcessImageNameW(h, 0, buf, ctypes.byref(size)):
            return buf.value
        return None
    finally:
        k32.CloseHandle(h)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--state", default=".local/state/instances.json")
    ap.add_argument("--all", action="store_true", help="停止登记表内全部实例")
    ap.add_argument("--instance", default=None, help="只停止某个实例目录")
    ap.add_argument("--dry-run", action="store_true")
    ns = ap.parse_args()

    st = os.path.abspath(ns.state)
    if not os.path.exists(st):
        print("no state file:", st)
        return 1
    with open(st, encoding="utf-8") as fh:
        db = json.load(fh)

    kept, results = [], []
    for rec in db.get("instances", []):
        pid = int(rec["pid"])
        want = os.path.normcase(os.path.abspath(rec["exe"]))
        if ns.instance and os.path.normcase(os.path.abspath(rec["instance"])) != os.path.normcase(os.path.abspath(ns.instance)):
            kept.append(rec)
            continue
        actual = image_path(pid)
        if actual is None:
            results.append({"pid": pid, "action": "skip", "reason": "process gone or unreadable"})
            continue
        if os.path.normcase(os.path.abspath(actual)) != want:
            results.append({"pid": pid, "action": "refuse", "reason": f"image path mismatch: {actual} != {want}"})
            kept.append(rec)
            continue
        if ns.dry_run:
            results.append({"pid": pid, "action": "would-kill", "path": actual})
            kept.append(rec)
            continue
        h = k32.OpenProcess(PROCESS_TERMINATE | PROCESS_SYNCHRONIZE, False, pid)
        if not h:
            err = ctypes.get_last_error()
            results.append({"pid": pid, "action": "refuse", "reason": f"OpenProcess failed err={err}"})
            kept.append(rec)
            continue
        k32.TerminateProcess(h, 0)
        k32.WaitForSingleObject(h, 5000)
        k32.CloseHandle(h)
        results.append({"pid": pid, "action": "killed", "path": actual})

    if not ns.dry_run:
        db["instances"] = kept
        with open(st, "w", encoding="utf-8") as fh:
            json.dump(db, fh, ensure_ascii=False, indent=2)
    print(json.dumps({"results": results, "remaining": len(kept)}, ensure_ascii=False, indent=2))
    return 0


if __name__ == "__main__":
    sys.exit(main())
