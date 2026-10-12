#!/usr/bin/env python3
"""最小 Win32 调试探针（无第三方依赖）：启动诊断 + API 断点追踪。

以 DEBUG_PROCESS 启动目标进程，可记录：
  * 进程创建、模块加载/卸载、线程、异常、退出码
  * 指定 API 的调用（int3 断点 + 单步回插），打印参数与 ANSI/UTF-16 字符串
  * ExitProcess 调用点的 EBP 回溯，定位“决定退出的那段代码”

用于原版改造的启动诊断与挂钩签名验证。

用法:
    py -3 tools/win_debug_probe.py [--timeout 20] [--workdir DIR] [--trace] [--stack] -- EXE
"""
import argparse
import ctypes
import os
import struct
import sys
import time
from ctypes import wintypes as wt

kernel32 = ctypes.WinDLL("kernel32", use_last_error=True)
kernel32.WaitForDebugEvent.argtypes = [ctypes.c_void_p, wt.DWORD]
kernel32.WaitForDebugEvent.restype = wt.BOOL
kernel32.ContinueDebugEvent.argtypes = [wt.DWORD, wt.DWORD, wt.DWORD]
kernel32.ContinueDebugEvent.restype = wt.BOOL
kernel32.ReadProcessMemory.argtypes = [wt.HANDLE, ctypes.c_void_p, ctypes.c_void_p, ctypes.c_size_t, ctypes.POINTER(ctypes.c_size_t)]
kernel32.WriteProcessMemory.argtypes = [wt.HANDLE, ctypes.c_void_p, ctypes.c_void_p, ctypes.c_size_t, ctypes.POINTER(ctypes.c_size_t)]

DEBUG_PROCESS = 0x00000001
CREATE_NEW_CONSOLE = 0x00000010
DBG_CONTINUE = 0x00010002
DBG_EXCEPTION_NOT_HANDLED = 0x80010001

EXCEPTION_DEBUG_EVENT, CREATE_THREAD_DEBUG_EVENT, CREATE_PROCESS_DEBUG_EVENT = 1, 2, 3
EXIT_THREAD_DEBUG_EVENT, EXIT_PROCESS_DEBUG_EVENT, LOAD_DLL_DEBUG_EVENT = 4, 5, 6
UNLOAD_DLL_DEBUG_EVENT, OUTPUT_DEBUG_STRING_EVENT = 7, 8

STATUS_BREAKPOINT = 0x80000003
STATUS_SINGLE_STEP = 0x80000004

THREAD_GET_CONTEXT, THREAD_SET_CONTEXT, THREAD_SUSPEND_RESUME = 0x0008, 0x0010, 0x0002
CONTEXT_FULL_I386 = 0x0001003F
OFF_EFLAGS, OFF_EIP, OFF_ESP, OFF_EBP = 192, 184, 196, 180
CTX_SIZE = 0x2CC

# (module, api, [(argindex0based, kind)])  kind: int | strA | strW
TRACE_TABLE = [
    ("kernel32", "CreateMutexA", [(1, "strA")]),
    ("kernel32", "CreateMutexW", [(1, "strW")]),
    ("kernel32", "OpenMutexA", [(1, "strA")]),
    ("kernel32", "OpenMutexW", [(1, "strW")]),
    ("kernel32", "CreateEventA", [(1, "strA")]),
    ("kernel32", "OpenEventA", [(1, "strA")]),
    ("kernel32", "CreateSemaphoreA", [(1, "strA")]),
    ("kernel32", "GetCommandLineA", []),
    ("kernel32", "GetModuleFileNameA", [(0, "int")]),
    ("kernel32", "ExitProcess", [(0, "int")]),
    ("user32", "FindWindowA", [(0, "strA"), (1, "strA")]),
    ("user32", "FindWindowW", [(0, "strW"), (1, "strW")]),
    ("user32", "FindWindowExA", [(2, "strA"), (3, "strA")]),
    ("user32", "CreateWindowExA", [(1, "strA"), (2, "strA")]),
    ("user32", "RegisterClassA", [(0, "int")]),
    ("user32", "MessageBoxA", [(1, "strA"), (2, "strA"), (3, "int")]),
    ("user32", "MessageBoxW", [(1, "strW"), (2, "strW"), (3, "int")]),
    ("advapi32", "RegOpenKeyExA", [(1, "strA")]),
    ("advapi32", "RegOpenKeyExW", [(1, "strW")]),
    ("advapi32", "RegQueryValueExA", [(1, "strA")]),
    ("advapi32", "RegCreateKeyExA", [(1, "strA")]),
    ("advapi32", "RegSetValueExA", [(1, "strA")]),
]


class EXCEPTION_RECORD(ctypes.Structure):
    _fields_ = [("ExceptionCode", wt.DWORD), ("ExceptionFlags", wt.DWORD),
                ("ExceptionRecord", ctypes.c_void_p), ("ExceptionAddress", ctypes.c_void_p),
                ("NumberParameters", wt.DWORD), ("ExceptionInformation", ctypes.c_void_p * 15)]


class EXCEPTION_DEBUG_INFO(ctypes.Structure):
    _fields_ = [("ExceptionRecord", EXCEPTION_RECORD), ("dwFirstChance", wt.DWORD)]


class CREATE_THREAD_DEBUG_INFO(ctypes.Structure):
    _fields_ = [("hThread", wt.HANDLE), ("lpThreadLocalBase", ctypes.c_void_p), ("lpStartAddress", ctypes.c_void_p)]


class CREATE_PROCESS_DEBUG_INFO(ctypes.Structure):
    _fields_ = [("hFile", wt.HANDLE), ("hProcess", wt.HANDLE), ("hThread", wt.HANDLE),
                ("lpBaseOfImage", ctypes.c_void_p), ("dwDebugInfoFileOffset", wt.DWORD), ("nDebugInfoSize", wt.DWORD),
                ("lpThreadLocalBase", ctypes.c_void_p), ("lpStartAddress", ctypes.c_void_p),
                ("lpImageName", ctypes.c_void_p), ("fUnicode", wt.WORD)]


class EXIT_THREAD_DEBUG_INFO(ctypes.Structure):
    _fields_ = [("dwExitCode", wt.DWORD)]


class EXIT_PROCESS_DEBUG_INFO(ctypes.Structure):
    _fields_ = [("dwExitCode", wt.DWORD)]


class LOAD_DLL_DEBUG_INFO(ctypes.Structure):
    _fields_ = [("hFile", wt.HANDLE), ("lpBaseOfDll", ctypes.c_void_p), ("dwDebugInfoFileOffset", wt.DWORD),
                ("nDebugInfoSize", wt.DWORD), ("lpImageName", ctypes.c_void_p), ("fUnicode", wt.WORD)]


class OUTPUT_DEBUG_STRING_INFO(ctypes.Structure):
    _fields_ = [("lpDebugStringData", ctypes.c_void_p), ("fUnicode", wt.WORD), ("nDebugStringLength", wt.WORD)]


class _U(ctypes.Union):
    _fields_ = [("Exception", EXCEPTION_DEBUG_INFO), ("CreateThread", CREATE_THREAD_DEBUG_INFO),
                ("CreateProcessInfo", CREATE_PROCESS_DEBUG_INFO), ("ExitThread", EXIT_THREAD_DEBUG_INFO),
                ("ExitProcess", EXIT_PROCESS_DEBUG_INFO), ("LoadDll", LOAD_DLL_DEBUG_INFO),
                ("DebugString", OUTPUT_DEBUG_STRING_INFO), ("_pad", ctypes.c_byte * 176)]


class DEBUG_EVENT(ctypes.Structure):
    _fields_ = [("dwDebugEventCode", wt.DWORD), ("dwProcessId", wt.DWORD), ("dwThreadId", wt.DWORD), ("u", _U)]


class STARTUPINFOW(ctypes.Structure):
    _fields_ = [("cb", wt.DWORD), ("lpReserved", wt.LPWSTR), ("lpDesktop", wt.LPWSTR), ("lpTitle", wt.LPWSTR),
                ("dwX", wt.DWORD), ("dwY", wt.DWORD), ("dwXSize", wt.DWORD), ("dwYSize", wt.DWORD),
                ("dwXCountChars", wt.DWORD), ("dwYCountChars", wt.DWORD), ("dwFillAttribute", wt.DWORD),
                ("dwFlags", wt.DWORD), ("wShowWindow", wt.WORD), ("cbReserved2", wt.WORD),
                ("lpReserved2", ctypes.c_void_p), ("hStdInput", wt.HANDLE), ("hStdOutput", wt.HANDLE), ("hStdError", wt.HANDLE)]


class PROCESS_INFORMATION(ctypes.Structure):
    _fields_ = [("hProcess", wt.HANDLE), ("hThread", wt.HANDLE), ("dwProcessId", wt.DWORD), ("dwThreadId", wt.DWORD)]


def handle_path(h):
    try:
        buf = ctypes.create_unicode_buffer(1024)
        n = kernel32.GetFinalPathNameByHandleW(h, buf, 1024, 0)
        return buf.value if n else ""
    except Exception:
        return ""


class Mem:
    def __init__(self, h):
        self.h = h

    def rpm(self, addr, size):
        buf = ctypes.create_string_buffer(size)
        n = ctypes.c_size_t()
        ok = kernel32.ReadProcessMemory(self.h, ctypes.c_void_p(addr),
                                        ctypes.cast(buf, ctypes.c_void_p), size, ctypes.byref(n))
        if not ok:
            return b""
        return buf.raw[: n.value]

    def u32(self, addr):
        b = self.rpm(addr, 4)
        return struct.unpack("<I", b)[0] if len(b) == 4 else None

    def u16(self, addr):
        b = self.rpm(addr, 2)
        return struct.unpack("<H", b)[0] if len(b) == 2 else None

    def cstrA(self, addr, limit=200):
        b = self.rpm(addr, limit)
        return b.split(b"\x00")[0].decode("mbcs", "replace")

    def cstrW(self, addr, limit=400):
        b = self.rpm(addr, limit)
        try:
            s = b.decode("utf-16-le", "replace")
        except Exception:
            return ""
        return s.split("\x00")[0]

    def wp(self, addr, data):
        buf = ctypes.create_string_buffer(data, len(data))
        n = ctypes.c_size_t()
        return bool(kernel32.WriteProcessMemory(self.h, ctypes.c_void_p(addr),
                                                ctypes.cast(buf, ctypes.c_void_p), len(data), ctypes.byref(n)))


def resolve_export(mem, base, name, diag=None):
    hdr = mem.rpm(base, 0x400)
    if len(hdr) < 0x400:
        if diag is not None:
            diag.append(f"hdr rpm short ({len(hdr)}) err={ctypes.get_last_error()} base=0x{base:08X}")
        return None
    e_lfanew = struct.unpack_from("<I", hdr, 0x3C)[0]
    if struct.unpack_from("<I", hdr, e_lfanew)[0] != 0x00004550:
        if diag is not None:
            diag.append(f"bad PE sig at 0x{e_lfanew:X} base=0x{base:08X}")
        return None
    opt = e_lfanew + 24
    export_rva = struct.unpack_from("<I", hdr, opt + 0x60 + 0 * 8)[0]
    if not export_rva:
        if diag is not None:
            diag.append(f"no export dir (e_lfanew=0x{e_lfanew:X}) base=0x{base:08X}")
        return None
    ed = mem.rpm(base + export_rva, 40)
    if len(ed) < 40:
        if diag is not None:
            diag.append(f"export dir rpm short ({len(ed)}) rva=0x{export_rva:X} base=0x{base:08X}")
        return None
    n_names = struct.unpack_from("<I", ed, 24)[0]
    n_funcs = struct.unpack_from("<I", ed, 20)[0]
    addr_names = struct.unpack_from("<I", ed, 32)[0]
    addr_funcs = struct.unpack_from("<I", ed, 28)[0]
    addr_ords = struct.unpack_from("<I", ed, 36)[0]
    for i in range(min(n_names, 4096)):
        nr = mem.u32(base + addr_names + 4 * i)
        if nr is None:
            continue
        nm = mem.rpm(base + nr, 64).split(b"\x00")[0].decode("ascii", "replace")
        if nm != name:
            continue
        ordv = mem.u16(base + addr_ords + 2 * i)
        if ordv is None or ordv >= n_funcs:
            return None
        fr = mem.u32(base + addr_funcs + 4 * ordv)
        if fr is None:
            return None
        if export_rva <= fr < export_rva + 0x100000:
            return base + fr
        return None
    return None


class Probe:
    def __init__(self, process, mem, trace, show_stack, debug=False):
        self.h = process
        self.mem = mem
        self.trace = trace
        self.show_stack = show_stack
        self.debug = debug
        self.mods = {}
        self.bps = {}          # addr -> (orig_byte, label, argspec)
        self.pending_ss = set()
        self.hits = {}
        self.t0 = time.time()

    def log(self, s):
        print(f"[{time.time() - self.t0:7.3f}] {s}", flush=True)

    def owner(self, addr):
        for b in sorted(self.mods, reverse=True):
            if addr >= b:
                return f"{os.path.basename(self.mods[b])}+0x{addr - b:X}"
        return f"0x{addr:08X}"

    def install(self, base, modname):
        mod = os.path.basename(modname).lower()
        for m, api, spec in (TRACE_TABLE if self.trace else []):
            if m + ".dll" != mod:
                continue
            diag = []
            addr = resolve_export(self.mem, base, api, diag)
            if not addr and diag and api == TRACE_TABLE[0][1]:
                self.log("  diag: " + "; ".join(diag))
            if not addr:
                if self.debug:
                    self.log(f"export NOT FOUND {m}!{api} in {mod} base=0x{base:08X}")
                continue
            if addr in self.bps:
                continue
            orig = self.mem.rpm(addr, 1)
            if not orig:
                self.log(f"BP read failed {m}!{api} @ 0x{addr:08X}")
                continue
            if self.mem.wp(addr, b"\xcc"):
                self.bps[addr] = (orig, f"{m}!{api}", spec)
                self.log(f"BP install {m}!{api} @ 0x{addr:08X} (orig=0x{orig[0]:02X})")
            else:
                self.log(f"BP write failed {m}!{api} @ 0x{addr:08X} err={ctypes.get_last_error()}")

    def ctx(self, tid):
        h = kernel32.OpenThread(THREAD_GET_CONTEXT | THREAD_SET_CONTEXT | THREAD_SUSPEND_RESUME, False, tid)
        if not h:
            return None, None
        buf = ctypes.create_string_buffer(CTX_SIZE)
        struct.pack_into("<I", buf, 0, CONTEXT_FULL_I386)
        if not kernel32.GetThreadContext(h, buf):
            kernel32.CloseHandle(h)
            return None, None
        return h, buf

    def on_bp(self, tid, addr):
        orig, label, spec = self.bps[addr]
        h, buf = self.ctx(tid)
        if not buf:
            self.log(f"HIT {label} (context unavailable)")
            return
        regs = struct.unpack_from("<8I", buf.raw, 156)
        eip = struct.unpack_from("<I", buf.raw, OFF_EIP)[0]
        esp = struct.unpack_from("<I", buf.raw, OFF_ESP)[0]
        ebp = struct.unpack_from("<I", buf.raw, OFF_EBP)[0]
        n = self.hits.get(addr, 0) + 1
        self.hits[addr] = n
        args = []
        for idx, kind in spec:
            v = self.mem.u32(esp + 4 + 4 * idx)
            if v is None:
                args.append(f"arg{idx}=?")
            elif kind == "strA":
                args.append(f"arg{idx}='{self.mem.cstrA(v, 160) if v else ''}'")
            elif kind == "strW":
                args.append(f"arg{idx}='{self.mem.cstrW(v, 320) if v else ''}'")
            else:
                args.append(f"arg{idx}=0x{v:08X}")
        ret = self.mem.u32(esp)
        self.log(f"HIT#{n} {label} ret={self.owner(ret) if ret else '?'} eip=0x{eip:08X} esp=0x{esp:08X} {' '.join(args)}")
        if self.show_stack and "ExitProcess" in label:
            frame = ebp
            for depth in range(12):
                nxt = self.mem.u32(frame)
                ra = self.mem.u32(frame + 4)
                if not nxt or not ra:
                    break
                self.log(f"    stack[{depth}] {self.owner(ra)}")
                if nxt <= frame:
                    break
                frame = nxt
        # 恢复原字节 + 单步 + 回插
        self.mem.wp(addr, orig)
        struct.pack_into("<I", buf, OFF_EIP, addr)
        eflags = struct.unpack_from("<I", buf.raw, OFF_EFLAGS)[0] | 0x100
        struct.pack_into("<I", buf, OFF_EFLAGS, eflags)
        kernel32.SetThreadContext(h, buf)
        self.pending_ss.add(tid)
        kernel32.CloseHandle(h)

    def on_single_step(self, tid, addr):
        for a, (orig, label, spec) in self.bps.items():
            if a == addr:
                self.mem.wp(a, b"\xcc")
        h, buf = self.ctx(tid)
        if buf:
            eflags = struct.unpack_from("<I", buf.raw, OFF_EFLAGS)[0] & ~0x100
            struct.pack_into("<I", buf, OFF_EFLAGS, eflags)
            kernel32.SetThreadContext(h, buf)
            kernel32.CloseHandle(h)
        self.pending_ss.discard(tid)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--timeout", type=float, default=25.0)
    ap.add_argument("--workdir", default=None)
    ap.add_argument("--args", default="")
    ap.add_argument("--trace", action="store_true", help="追踪 TRACE_TABLE 中的 API")
    ap.add_argument("--stack", action="store_true", help="ExitProcess 时回溯调用栈")
    ap.add_argument("--max-events", type=int, default=8000)
    ap.add_argument("--debug-exports", action="store_true")
    ap.add_argument("exe")
    ns = ap.parse_args()

    exe = os.path.abspath(ns.exe)
    cmdline = '"' + exe + '"' + ((" " + ns.args) if ns.args else "")
    si = STARTUPINFOW()
    si.cb = ctypes.sizeof(STARTUPINFOW)
    pi = PROCESS_INFORMATION()
    if not kernel32.CreateProcessW(None, cmdline, None, None, False, DEBUG_PROCESS | CREATE_NEW_CONSOLE, None,
                                   ns.workdir or os.path.dirname(exe), ctypes.byref(si), ctypes.byref(pi)):
        print("CreateProcess failed:", ctypes.get_last_error())
        return 2

    mem = Mem(pi.hProcess)
    probe = Probe(pi.hProcess, mem, ns.trace, ns.stack, debug=ns.debug_exports)
    print(f"[probe] pid={pi.dwProcessId} exe={exe} trace={ns.trace}", flush=True)
    exit_code = None
    events = 0
    while True:
        if time.time() - probe.t0 > ns.timeout:
            print(f"[probe] TIMEOUT {ns.timeout}s -> terminate")
            kernel32.TerminateProcess(pi.hProcess, 0xDEAD)
            break
        ev = DEBUG_EVENT()
        if not kernel32.WaitForDebugEvent(ctypes.byref(ev), 200):
            if exit_code is not None:
                break
            continue
        events += 1
        code = ev.dwDebugEventCode
        cont = DBG_CONTINUE
        if code == CREATE_PROCESS_DEBUG_EVENT:
            info = ev.u.CreateProcessInfo
            base = info.lpBaseOfImage or 0
            probe.mods[base] = handle_path(info.hFile) or exe
            hd = mem.rpm(base, 0x40)
            probe.log(f"CREATE_PROCESS base=0x{base:08X} entry=0x{(info.lpStartAddress or 0):08X} "
                      f"hdr_len={len(hd)} mz={hd[:2]!r} err={ctypes.get_last_error()}")
            kernel32.CloseHandle(info.hFile)
            probe.install(base, exe)
        elif code == LOAD_DLL_DEBUG_EVENT:
            info = ev.u.LoadDll
            base = info.lpBaseOfDll or 0
            name = handle_path(info.hFile)
            probe.mods[base] = name
            if ns.trace:
                probe.install(base, name)
            kernel32.CloseHandle(info.hFile)
        elif code == UNLOAD_DLL_DEBUG_EVENT:
            base = ev.u.LoadDll.lpBaseOfDll or 0
            probe.mods.pop(base, None)
        elif code == EXCEPTION_DEBUG_EVENT:
            rec = ev.u.Exception.ExceptionRecord
            addr = rec.ExceptionAddress or 0
            first = bool(ev.u.Exception.dwFirstChance)
            if rec.ExceptionCode == STATUS_BREAKPOINT and addr in probe.bps:
                probe.on_bp(ev.dwThreadId, addr)
            elif rec.ExceptionCode == STATUS_SINGLE_STEP and ev.dwThreadId in probe.pending_ss:
                probe.on_single_step(ev.dwThreadId, addr)
            elif rec.ExceptionCode == STATUS_BREAKPOINT and first and addr > 0x7FF00000:
                pass  # WOW64/loader 初始断点，静默
            else:
                probe.log(f"EXCEPTION {'first' if first else 'SECOND'} code=0x{rec.ExceptionCode:08X} "
                          f"addr=0x{addr:08X} [{probe.owner(addr)}] params={rec.NumberParameters}")
                if rec.ExceptionCode != STATUS_BREAKPOINT:
                    cont = DBG_EXCEPTION_NOT_HANDLED
        elif code == EXIT_PROCESS_DEBUG_EVENT:
            exit_code = ev.u.ExitProcess.dwExitCode
            probe.log(f"EXIT_PROCESS code=0x{exit_code:08X} ({exit_code})")
            break
        elif code == CREATE_THREAD_DEBUG_EVENT:
            pass
        elif code == EXIT_THREAD_DEBUG_EVENT:
            pass
        elif code == OUTPUT_DEBUG_STRING_EVENT:
            info = ev.u.DebugString
            s = mem.rpm(info.lpDebugStringData, info.nDebugStringLength)
            txt = s.decode("utf-16-le", "replace") if info.fUnicode else s.decode("mbcs", "replace")
            probe.log(f"DEBUG_STRING {txt!r}")
        if events > ns.max_events:
            print("[probe] event budget exhausted")
            kernel32.TerminateProcess(pi.hProcess, 0)
            break
        kernel32.ContinueDebugEvent(ev.dwProcessId, ev.dwThreadId, cont)

    probe.log(f"done {events} events exit={exit_code}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
