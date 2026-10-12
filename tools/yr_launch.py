#!/usr/bin/env python3
"""原版 gamemd.exe 启动器（Day-1 阶段）：暂停启动 → 签名校验 → 打补丁 → 恢复运行。

补丁表来自 configs/gamemd_1001.json（集中配置，签名与地址可复核）。
后续由 crates/runner 接管，本脚本作为可复跑的对照实现保留。
"""
import argparse
import ctypes
import json
import os
import sys
import time
from ctypes import wintypes as wt

k32 = ctypes.WinDLL("kernel32", use_last_error=True)
k32.ReadProcessMemory.argtypes = [wt.HANDLE, ctypes.c_void_p, ctypes.c_void_p, ctypes.c_size_t, ctypes.POINTER(ctypes.c_size_t)]
k32.WriteProcessMemory.argtypes = [wt.HANDLE, ctypes.c_void_p, ctypes.c_void_p, ctypes.c_size_t, ctypes.POINTER(ctypes.c_size_t)]

CREATE_SUSPENDED = 0x00000004


class STARTUPINFOW(ctypes.Structure):
    _fields_ = [("cb", wt.DWORD), ("lpReserved", wt.LPWSTR), ("lpDesktop", wt.LPWSTR), ("lpTitle", wt.LPWSTR),
                ("dwX", wt.DWORD), ("dwY", wt.DWORD), ("dwXSize", wt.DWORD), ("dwYSize", wt.DWORD),
                ("dwXCountChars", wt.DWORD), ("dwYCountChars", wt.DWORD), ("dwFillAttribute", wt.DWORD),
                ("dwFlags", wt.DWORD), ("wShowWindow", wt.WORD), ("cbReserved2", wt.WORD),
                ("lpReserved2", ctypes.c_void_p), ("hStdInput", wt.HANDLE), ("hStdOutput", wt.HANDLE), ("hStdError", wt.HANDLE)]


class PROCESS_INFORMATION(ctypes.Structure):
    _fields_ = [("hProcess", wt.HANDLE), ("hThread", wt.HANDLE), ("dwProcessId", wt.DWORD), ("dwThreadId", wt.DWORD)]


def read(h, addr, n):
    buf = ctypes.create_string_buffer(n)
    got = ctypes.c_size_t()
    ok = k32.ReadProcessMemory(h, ctypes.c_void_p(addr), ctypes.cast(buf, ctypes.c_void_p), n, ctypes.byref(got))
    return buf.raw[: got.value] if ok else None


def write(h, addr, data):
    buf = ctypes.create_string_buffer(data, len(data))
    got = ctypes.c_size_t()
    return bool(k32.WriteProcessMemory(h, ctypes.c_void_p(addr), ctypes.cast(buf, ctypes.c_void_p), len(data), ctypes.byref(got)))


def hx(s):
    return bytes(int(x, 16) for x in s.split())


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--config", default="configs/gamemd_1001.json")
    ap.add_argument("--instance", required=True, help="实例目录（工作目录 = 该目录）")
    ap.add_argument("--exe", default=None)
    ap.add_argument("--args", default="")
    ap.add_argument("--no-patch", action="store_true", help="只校验签名与启动，不打补丁（对照用）")
    ap.add_argument("--json", action="store_true", help="输出 JSON 结果")
    ap.add_argument("--state", default=".local/state/instances.json", help="实例进程登记表（只按登记终止）")
    ns = ap.parse_args()

    cfg = json.load(open(ns.config, encoding="utf-8"))
    ib = int(cfg["image_base"], 16)
    inst = os.path.abspath(ns.instance)
    exe = os.path.abspath(ns.exe or os.path.join(inst, "gamemd.exe"))
    report = {"instance": inst, "exe": exe, "steps": [], "ok": False, "pid": None}

    si = STARTUPINFOW()
    si.cb = ctypes.sizeof(STARTUPINFOW)
    pi = PROCESS_INFORMATION()
    cmdline = '"' + exe + '"' + ((" " + ns.args) if ns.args else "")
    if not k32.CreateProcessW(None, cmdline, None, None, False, CREATE_SUSPENDED, None, inst,
                              ctypes.byref(si), ctypes.byref(pi)):
        report["steps"].append({"step": "CreateProcess", "ok": False, "err": ctypes.get_last_error()})
        print(json.dumps(report, ensure_ascii=False) if ns.json else "CreateProcess failed")
        return 2
    report["pid"] = pi.dwProcessId
    report["steps"].append({"step": "CreateProcess(suspended)", "ok": True, "pid": pi.dwProcessId})
    h = pi.hProcess
    bad = False
    for p in cfg["patches"]:
        va = int(p["va"], 16)
        expect = hx(p["expect"])
        actual = read(h, va, len(expect))
        ok = actual == expect
        entry = {"patch": p["name"], "va": p["va"], "signature_ok": ok}
        if not ok:
            entry["actual"] = " ".join(f"{b:02X}" for b in (actual or b"")) or "<read failed>"
            entry["expected"] = p["expect"]
            bad = True
        else:
            if not ns.no_patch:
                okw = write(h, va, hx(p["replace"]))
                entry["written"] = okw
                entry["bytes"] = p["replace"]
                if not okw:
                    bad = True
        report["steps"].append(entry)
    for v in cfg.get("verify_only", []):
        va = int(v["va"], 16)
        pre = hx(v["expect_prefix"])
        actual = read(h, va, len(pre))
        report["steps"].append({"verify": v["name"], "va": v["va"], "match": actual == pre,
                                "actual": " ".join(f"{b:02X}" for b in (actual or b""))})
    if bad:
        k32.TerminateProcess(h, 1)
        report["steps"].append({"step": "abort", "reason": "签名校验/写入失败，已终止进程（不兼容时明确停止加载）"})
        print(json.dumps(report, ensure_ascii=False, indent=2) if ns.json else "signature mismatch -> aborted")
        return 3
    k32.ResumeThread(pi.hThread)
    report["steps"].append({"step": "ResumeThread", "ok": True})
    report["ok"] = True
    # 登记实例进程：后续只按此表 + 路径校验终止，避免误伤同映像名的其他游戏进程
    try:
        st = os.path.abspath(ns.state)
        os.makedirs(os.path.dirname(st), exist_ok=True)
        db = {"instances": []}
        if os.path.exists(st):
            with open(st, encoding="utf-8") as fh:
                db = json.load(fh)
        db["instances"] = [r for r in db.get("instances", []) if r.get("pid") != pi.dwProcessId]
        db["instances"].append({"instance": inst, "pid": pi.dwProcessId, "exe": exe,
                                "started_at": time.strftime("%Y-%m-%dT%H:%M:%S"), "patched": not ns.no_patch})
        with open(st, "w", encoding="utf-8") as fh:
            json.dump(db, fh, ensure_ascii=False, indent=2)
        report["steps"].append({"step": "state-recorded", "file": st})
    except Exception as e:  # 登记失败不影响启动
        report["steps"].append({"step": "state-record-failed", "err": str(e)})
    if ns.json:
        print(json.dumps(report, ensure_ascii=False))
    else:
        print(f"launched pid={pi.dwProcessId} instance={inst} patched={not ns.no_patch}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
