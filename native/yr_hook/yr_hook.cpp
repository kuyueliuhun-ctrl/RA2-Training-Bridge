// yr_hook.dll —— 原版《尤里的复仇》1.001 改造钩子（32 位，Syringe/SyringeEx 注入）
//
// 功能：
//   v1  脱离启动器直接运行（CopyProtect）+ 多实例（跳过机器级 AppMutex）
//   v2  按配置直接进入遭遇战：工作目录下存在 SPAWN.INI 时，把 Main_Game 的两处开局调用点
//       改跳到本 DLL 的 Spawn_StartGame，按 SPAWN.INI 设置对局状态后调用原版
//       ScenarioClass::StartScenario，跳过主菜单交互。
//
// 依据（本地取证，见 .local/analysis/spawn_minimal_plan.md 与 _src/yrpp-spawner-main）：
//   Main_Game 调用点 0x48CDD3 / 0x48CFAA（VA），原调用目标 0x52D9A0（菜单循环）；
//   一次性闸门：首次返回真进入循环体，第二次返回假结束循环（否则死循环）；
//   离线单机：只注册 1 个玩家节点 -> PlayerCount==1 -> GameMode=Skirmish，不 InitNetwork。
#define SYR_VER 2
// 注意：不要定义 WIN32_LEAN_AND_MEAN —— YRpp 依赖 <windows.h> 提供的 byte 类型（rpcndr.h）。
#include <windows.h>
#include <stdio.h>
#include <string.h>
#include <stdarg.h>
#include "Syringe.h"
#include "patches.generated.h"

// ---- YRpp（原版类型与地址声明）---------------------------------------------------------
#include <Helpers/Macro.h>
#include <Unsorted.h>
#include <CCINIClass.h>
#include <SessionClass.h>
#include <Randomizer.h>
#include <GameModeOptionsClass.h>
#include <GameOptionsClass.h>
#include <ScenarioClass.h>
#include <RulesClass.h>
#include <HouseClass.h>
#include <MPGameModeClass.h>
#include <WWMouseClass.h>
#include <MapClass.h>
#include <TacticalClass.h>
#include <FactoryClass.h>
#include <BuildingTypeClass.h>
#include <UnitTypeClass.h>
#include <InfantryTypeClass.h>
#include <AircraftTypeClass.h>
#include <UnitClass.h>
#include <CellClass.h>
#include <OverlayTypeClass.h>
#include <TerrainClass.h>       // 内含 TerrainTypeClass.h（树/岩石等地表物）
#include <FactoryClass.h>       // 生产队列（v7；已在别处包含，这里显式声明依赖）
#include <SuperClass.h>         // v7：支援技能（就绪/剩余充能帧）
#include <Memory.h>

// ---- 窗口控制：启动阶段隐藏、进局显示（只按本进程 PID 找窗口，不依赖窗口标题）------------
namespace { void LogFmt(char const* fmt, ...); void FlushLog(); }   // 定义在后面；窗口/静音 thunk 也用它
namespace {
struct FindWndCtx { DWORD pid; HWND titled; HWND any; };
BOOL CALLBACK FindWndProc(HWND h, LPARAM lp)
{
    FindWndCtx* c = reinterpret_cast<FindWndCtx*>(lp);
    DWORD pid = 0;
    GetWindowThreadProcessId(h, &pid);
    if (pid != c->pid || GetWindow(h, GW_OWNER) != nullptr)
        return TRUE;
    if (!c->any)
        c->any = h;
    wchar_t title[64] = { 0 };
    if (!c->titled && GetWindowTextW(h, title, 63) > 0)
        c->titled = h;
    return TRUE;
}
HWND FindOwnWindow()
{
    FindWndCtx c; c.pid = GetCurrentProcessId(); c.titled = nullptr; c.any = nullptr;
    EnumWindows(&FindWndProc, reinterpret_cast<LPARAM>(&c));
    return c.titled ? c.titled : c.any;
}
// 把所有"本进程且当前可见"的顶层窗口藏起来；对话框（#32770）连标题/正文一起记日志，信息不丢
struct HideCtx { DWORD pid; int hidden; int dialogs; };
BOOL CALLBACK HideWndProc(HWND h, LPARAM lp)
{
    HideCtx* c = reinterpret_cast<HideCtx*>(lp);
    DWORD pid = 0;
    GetWindowThreadProcessId(h, &pid);
    if (pid != c->pid || !IsWindowVisible(h))
        return TRUE;
    wchar_t cls[64] = { 0 };
    GetClassNameW(h, cls, 63);
    static char lastDialog[256] = { 0 };
    if (wcscmp(cls, L"#32770") == 0) {
        // 对话框：把标题与静态文本记下来（ANSI，兼容 MO 的中文 GBK 文本）；同一对话框只记一次
        char title[256] = { 0 };
        GetWindowTextA(h, title, 255);
        if (lstrcmpA(title, lastDialog) != 0) {
            lstrcpynA(lastDialog, title, sizeof(lastDialog));
            LogFmt("window: dialog detected: %s", title);
            HWND child = FindWindowExA(h, nullptr, "Static", nullptr);
            while (child) {
                char text[512] = { 0 };
                GetWindowTextA(child, text, 511);
                if (text[0])
                    LogFmt("window: dialog text: %.400s", text);
                child = FindWindowExA(h, child, "Static", nullptr);
            }
        }
        c->dialogs++;
    }
    ShowWindow(h, SW_HIDE);
    c->hidden++;
    return TRUE;
}
int HideAllOwnWindows()
{
    HideCtx c; c.pid = GetCurrentProcessId(); c.hidden = 0; c.dialogs = 0;
    EnumWindows(&HideWndProc, reinterpret_cast<LPARAM>(&c));
    return c.hidden;
}
}

static void SetOwnWindowVisible(bool visible, char const* why)
{
    HWND h = FindOwnWindow();
    if (!h)
        return;
    if (visible) {
        ShowWindow(h, SW_SHOW);
        SetForegroundWindow(h);
    } else {
        ShowWindow(h, SW_HIDE);
    }
    LogFmt("window: %s (%s)", visible ? "shown" : "hidden", why);
}

// ---- 无窗口 / 无声：导入表（IAT）补丁（2026-10-17）-----------------------------------------
// 目标：训练实例"从来没有过"窗口与声音，而不是"先生出来再藏起来"。
//   · 窗口：把 gamemd.exe 导入表里的 CreateWindowExA / ShowWindow / SetWindowPos / SetWindowLongA
//     换成 thunk —— 创建时摘掉 WS_VISIBLE、Show 一律转 SW_HIDE、SetWindowPos 去掉 SWP_SHOWWINDOW、
//     改样式时也摘掉 WS_VISIBLE。DDraw/输入需要的那个 HWND 照旧创建（隐藏态一直跑得好好的），
//     但**任何时刻都不会变可见** ⇒ 没有闪窗，载入画面/进度条那张窗口也不会出现。
//   · 声音：三层一起掐 ——
//     ① Bink 视频音轨：_BinkSetSoundSystem@8 / _BinkOpenDirectSound@4 / _BinkSetVolume@8
//     ② 声卡设备：DSOUND 序号 1（DirectSoundCreate）→ 直接回 DSERR_NODRIVER，引擎走"没有音频设备"分支
//     ③ 引擎总开关：VocClass::VoicesEnabled (0x8464AC) / ThemeClass::ScoresPresen (0xA8EC74) 在
//        **进程启动**（SyringeHandshake）就置 0，不再等到 WinMain 中途的安装点
// 开关：NoWindow / NoSound（-1 = 跟随 Headless）。thunk 里查运行期标志，配置说"不要"时原样透传，
//      所以带画面/带声音的正常运行不受影响。
// 启动阶段专用日志：直接写文件，不经过主日志缓冲（handshake 阶段主缓冲还没落盘，实测会丢）
static void QuietLog(char const* fmt, ...)
{
    char path[MAX_PATH]{};
    HMODULE self = nullptr;
    if (!GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            reinterpret_cast<LPCSTR>(&QuietLog), &self) ||
        !GetModuleFileNameA(self, path, MAX_PATH))
        return;
    for (int i = (int)lstrlenA(path) - 1; i >= 0; --i)
        if (path[i] == 92) { path[i + 1] = 0; break; }
    lstrcatA(path, "yr_quiet.log");
    char line[512]{};
    va_list ap;
    va_start(ap, fmt);
    int n = _vsnprintf_s(line, sizeof(line) - 3, _TRUNCATE, fmt, ap);
    va_end(ap);
    if (n < 0)
        return;
    line[n++] = 13;
    line[n++] = 10;
    HANDLE h = CreateFileA(path, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                           OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE)
        return;
    DWORD w = 0;
    WriteFile(h, line, (DWORD)n, &w, nullptr);
    CloseHandle(h);
}

static int  g_noWindow = 1;          // 1 = 窗口永不可见（配置读到之前先按训练口径挡住）
static int  g_noSound  = 1;          // 1 = 全程无声
static bool g_iatPatched = false;
static long g_winCreated = 0, g_winCreateBlocked = 0, g_winShowBlocked = 0, g_winPosBlocked = 0, g_winStyleBlocked = 0;
static long g_binkBlocked = 0, g_dsBlocked = 0;
static unsigned char g_voicesOrig = 1, g_scoresOrig = 1;   // 引擎两个音频总开关的启动原值（用于恢复）

// 在已加载模块的导入表里把某个函数（或序号）换成 repl，返回原函数地址
static void* PatchImport(HMODULE mod, char const* dllName, char const* funcName, int ordinal, void* repl)
{
    if (!mod)
        return nullptr;
    unsigned char* base = reinterpret_cast<unsigned char*>(mod);
    IMAGE_DOS_HEADER* dos = reinterpret_cast<IMAGE_DOS_HEADER*>(base);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE)
        return nullptr;
    IMAGE_NT_HEADERS* nt = reinterpret_cast<IMAGE_NT_HEADERS*>(base + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE)
        return nullptr;
    DWORD rva = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT].VirtualAddress;
    if (!rva)
        return nullptr;
    for (IMAGE_IMPORT_DESCRIPTOR* imp = reinterpret_cast<IMAGE_IMPORT_DESCRIPTOR*>(base + rva); imp->Name; ++imp) {
        char const* name = reinterpret_cast<char const*>(base + imp->Name);
        if (lstrcmpiA(name, dllName) != 0)
            continue;
        DWORD ofsRva = imp->OriginalFirstThunk ? imp->OriginalFirstThunk : imp->FirstThunk;
        IMAGE_THUNK_DATA* oft = reinterpret_cast<IMAGE_THUNK_DATA*>(base + ofsRva);
        IMAGE_THUNK_DATA* iat = reinterpret_cast<IMAGE_THUNK_DATA*>(base + imp->FirstThunk);
        for (; oft->u1.Function; ++oft, ++iat) {
            bool match = false;
            if (oft->u1.Ordinal & IMAGE_ORDINAL_FLAG)
                match = (ordinal > 0) && ((int)(oft->u1.Ordinal & 0xFFFF) == ordinal);
            else if (funcName) {
                IMAGE_IMPORT_BY_NAME* n = reinterpret_cast<IMAGE_IMPORT_BY_NAME*>(base + oft->u1.AddressOfData);
                match = (lstrcmpA(reinterpret_cast<char const*>(n->Name), funcName) == 0);
            }
            if (!match)
                continue;
            void** slot = reinterpret_cast<void**>(&iat->u1.Function);
            DWORD old = 0;
            if (!VirtualProtect(slot, sizeof(void*), PAGE_EXECUTE_READWRITE, &old))
                return nullptr;
            void* orig = *slot;
            *slot = repl;
            VirtualProtect(slot, sizeof(void*), old, &old);
            return orig;
        }
    }
    return nullptr;
}

// --- 窗口 thunk（user32）---
typedef HWND (WINAPI *PFN_CreateWindowExA)(DWORD, LPCSTR, LPCSTR, DWORD, int, int, int, int, HWND, HMENU, HINSTANCE, LPVOID);
typedef BOOL (WINAPI *PFN_ShowWindow)(HWND, int);
typedef BOOL (WINAPI *PFN_SetWindowPos)(HWND, HWND, int, int, int, int, UINT);
typedef LONG (WINAPI *PFN_SetWindowLongA)(HWND, int, LONG);
static PFN_CreateWindowExA Real_CreateWindowExA = nullptr;
static PFN_ShowWindow      Real_ShowWindow = nullptr;
static PFN_SetWindowPos    Real_SetWindowPos = nullptr;
static PFN_SetWindowLongA  Real_SetWindowLongA = nullptr;
typedef HWND (WINAPI *PFN_CreateWindowExW)(DWORD, LPCWSTR, LPCWSTR, DWORD, int, int, int, int, HWND, HMENU, HINSTANCE, LPVOID);
typedef BOOL (WINAPI *PFN_ShowWindowAsync)(HWND, int);
static PFN_CreateWindowExW   Real_CreateWindowExW = nullptr;
static PFN_ShowWindowAsync   Real_ShowWindowAsync = nullptr;
// 全模块打补丁：游戏窗口也可能由 ddraw.dll（cnc-ddraw 包装）之类的**别的模块**去 Show/SetWindowPos，
// 只改 gamemd.exe 的导入表挡不住（实测残留 1 次可见：class='Yuri's Revenge'，t≈1.25s，约 50ms）。
typedef BOOL (WINAPI *PFN_EnumProcessModules)(HANDLE, HMODULE*, DWORD, LPDWORD);
static int PatchEverywhere(char const* dllName, char const* funcName, int ordinal, void* repl, void** origOut)
{
    HMODULE self = nullptr;
    if (!GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            reinterpret_cast<LPCSTR>(&PatchEverywhere), &self))
        return 0;
    HMODULE k32 = GetModuleHandleA("kernel32.dll");
    PFN_EnumProcessModules pEnum = k32
        ? reinterpret_cast<PFN_EnumProcessModules>(GetProcAddress(k32, "K32EnumProcessModules")) : nullptr;
    if (!pEnum) {
        HMODULE psapi = LoadLibraryA("psapi.dll");
        if (psapi)
            pEnum = reinterpret_cast<PFN_EnumProcessModules>(GetProcAddress(psapi, "EnumProcessModules"));
    }
    if (!pEnum)
        return 0;
    HMODULE mods[512]{};
    DWORD needed = 0;
    if (!pEnum(GetCurrentProcess(), mods, sizeof(mods), &needed))
        return 0;
    int hits = 0;
    for (DWORD i = 0; i < needed / sizeof(HMODULE) && i < 512; ++i) {
        if (!mods[i] || mods[i] == self)
            continue;
        if (void* o = PatchImport(mods[i], dllName, funcName, ordinal, repl)) {
            if (origOut && !*origOut)
                *origOut = o;
            ++hits;
        }
    }
    return hits;
}

HWND WINAPI T_CreateWindowExA(DWORD exStyle, LPCSTR cls, LPCSTR title, DWORD style,
                              int x, int y, int w, int h, HWND parent, HMENU menu, HINSTANCE inst, LPVOID param)
{
    DWORD const requested = style;
    if (g_noWindow)
        style &= ~(DWORD)WS_VISIBLE;
    HWND hwnd = Real_CreateWindowExA(exStyle, cls, title, style, x, y, w, h, parent, menu, inst, param);
    ++g_winCreated;
    if (g_noWindow && (requested & WS_VISIBLE)) {
        ++g_winCreateBlocked;
        if (g_winCreateBlocked <= 4) {
            char cname[64] = { 0 };
            lstrcpynA(cname, cls ? cls : "?", sizeof(cname));
            LogFmt("nowindow: CreateWindowExA class='%s' style=%08X -> WS_VISIBLE stripped (hwnd=%08X)",
                   cname, (unsigned)requested, (unsigned)(uintptr_t)hwnd);
            FlushLog();
        }
        if (hwnd)
            Real_ShowWindow(hwnd, SW_HIDE);
    }
    return hwnd;
}
HWND WINAPI T_CreateWindowExW(DWORD exStyle, LPCWSTR cls, LPCWSTR title, DWORD style,
                              int x, int y, int w, int h, HWND parent, HMENU menu, HINSTANCE inst, LPVOID param)
{
    DWORD const requested = style;
    if (g_noWindow)
        style &= ~(DWORD)WS_VISIBLE;
    HWND hwnd = Real_CreateWindowExW(exStyle, cls, title, style, x, y, w, h, parent, menu, inst, param);
    ++g_winCreated;
    if (g_noWindow && (requested & WS_VISIBLE)) {
        ++g_winCreateBlocked;
        if (g_winCreateBlocked <= 4) {
            LogFmt("nowindow: CreateWindowExW style=%08X -> WS_VISIBLE stripped (hwnd=%08X)",
                   (unsigned)requested, (unsigned)(uintptr_t)hwnd);
            FlushLog();
        }
        if (hwnd)
            Real_ShowWindow(hwnd, SW_HIDE);
    }
    return hwnd;
}
BOOL WINAPI T_ShowWindowAsync(HWND hwnd, int cmd)
{
    if (g_noWindow && cmd != SW_HIDE) {
        ++g_winShowBlocked;
        cmd = SW_HIDE;
    }
    return Real_ShowWindowAsync ? Real_ShowWindowAsync(hwnd, cmd) : TRUE;
}
BOOL WINAPI T_ShowWindow(HWND hwnd, int cmd)
{
    if (g_noWindow && cmd != SW_HIDE) {
        ++g_winShowBlocked;
        if (g_winShowBlocked <= 4) {
            LogFmt("nowindow: ShowWindow(cmd=%d) -> SW_HIDE", cmd);
            FlushLog();
        }
        cmd = SW_HIDE;
    }
    return Real_ShowWindow(hwnd, cmd);
}
BOOL WINAPI T_SetWindowPos(HWND hwnd, HWND after, int x, int y, int cx, int cy, UINT flags)
{
    if (g_noWindow && (flags & SWP_SHOWWINDOW)) {
        ++g_winPosBlocked;
        flags &= ~(UINT)SWP_SHOWWINDOW;
    }
    return Real_SetWindowPos(hwnd, after, x, y, cx, cy, flags);
}
LONG WINAPI T_SetWindowLongA(HWND hwnd, int index, LONG value)
{
    if (g_noWindow && index == GWL_STYLE && (value & WS_VISIBLE)) {
        ++g_winStyleBlocked;
        value &= ~(LONG)WS_VISIBLE;
    }
    return Real_SetWindowLongA(hwnd, index, value);
}

// --- 声音 thunk（binkw32 视频音轨 + dsound 设备）---
typedef int   (__stdcall *PFN_BinkSetSoundSystem)(void*, unsigned);
typedef void* (__stdcall *PFN_BinkOpenDirectSound)(unsigned);
typedef void  (__stdcall *PFN_BinkSetVolume)(void*, int);
static PFN_BinkSetSoundSystem Real_BinkSetSoundSystem = nullptr;
static PFN_BinkOpenDirectSound Real_BinkOpenDirectSound = nullptr;
static PFN_BinkSetVolume Real_BinkSetVolume = nullptr;
typedef HRESULT (WINAPI *PFN_DirectSoundCreate)(void const*, void**, void*);
static PFN_DirectSoundCreate Real_DirectSoundCreate = nullptr;

int __stdcall T_BinkSetSoundSystem(void* a, unsigned b)
{
    if (!g_noSound)
        return Real_BinkSetSoundSystem ? Real_BinkSetSoundSystem(a, b) : 0;
    if (++g_binkBlocked <= 2) {
        LogFmt("nosound: BinkSetSoundSystem(%p,%u) blocked (视频音轨不接)", a, b);
        FlushLog();
    }
    return 1;   // 假装成功，但不接任何音轨
}
void* __stdcall T_BinkOpenDirectSound(unsigned flags)
{
    if (!g_noSound)
        return Real_BinkOpenDirectSound ? Real_BinkOpenDirectSound(flags) : nullptr;
    if (++g_binkBlocked <= 2)
        LogFmt("nosound: BinkOpenDirectSound(%u) -> NULL", flags);
    return nullptr;
}
void __stdcall T_BinkSetVolume(void* bink, int volume)
{
    if (!g_noSound) {
        if (Real_BinkSetVolume)
            Real_BinkSetVolume(bink, volume);
        return;
    }
    if (Real_BinkSetVolume)
        Real_BinkSetVolume(bink, -100000);   // 静音（Bink 允许设成很小的音量）
}
HRESULT WINAPI T_DirectSoundCreate(void const* guid, void** out, void* outer)
{
    if (!g_noSound)
        return Real_DirectSoundCreate(guid, out, outer);
    if (out)
        *out = nullptr;
    if (++g_dsBlocked <= 2) {
        LogFmt("nosound: DirectSoundCreate blocked -> DSERR_NODRIVER (引擎按无音频设备运行)");
        FlushLog();
    }
    return (HRESULT)0x88780078;   // DSERR_NODRIVER
}

// 进程启动时安装（SyringeHandshake 调用；早于 WinMain，所以窗口从一开始就不可见）
static void InstallQuietPatches(char const* where)
{
    if (g_iatPatched)
        return;
    // 注意（2026-10-17 实测）：Syringe 是以"调试宿主"方式跑游戏的 —— 进程映像其实是 Syringe.exe，
    // gamemd.exe 作为被加载模块存在。所以不能拿 GetModuleHandleA(nullptr)，必须显式取 "gamemd.exe"。
    HMODULE exe = GetModuleHandleA("gamemd.exe");
    QuietLog("quiet: called (where=%s) gamemdMod=%08X", where, (unsigned)(uintptr_t)exe);
    if (!exe) {
        char selfPath[MAX_PATH]{};
        GetModuleFileNameA(nullptr, selfPath, MAX_PATH);
        QuietLog("quiet: gamemd.exe not mapped yet (process image='%s') -> retry later", selfPath);
        return;   // 还没映射：留给后面的调用点重试（ExeRun / 配置读取 / 安装点）
    }
    // 诊断：把导入目录前几个描述符打出来（IAT 走查失败时用来定位）
    {
        unsigned char* base = reinterpret_cast<unsigned char*>(exe);
        IMAGE_DOS_HEADER* dos = reinterpret_cast<IMAGE_DOS_HEADER*>(base);
        if (dos->e_magic == IMAGE_DOS_SIGNATURE) {
            IMAGE_NT_HEADERS* nt = reinterpret_cast<IMAGE_NT_HEADERS*>(base + dos->e_lfanew);
            DWORD rva = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT].VirtualAddress;
            QuietLog("quiet: diag mod=%08X impRVA=%08X firstDLL='%s'",
                     (unsigned)(uintptr_t)exe, (unsigned)rva,
                     rva ? reinterpret_cast<char const*>(base + reinterpret_cast<IMAGE_IMPORT_DESCRIPTOR*>(base + rva)->Name) : "(none)");
            if (rva) {
                int shown = 0;
                for (IMAGE_IMPORT_DESCRIPTOR* d = reinterpret_cast<IMAGE_IMPORT_DESCRIPTOR*>(base + rva);
                     d->Name && shown < 20; ++d, ++shown)
                    QuietLog("quiet:   import[%d]='%s'", shown, reinterpret_cast<char const*>(base + d->Name));
            }
        } else {
            QuietLog("quiet: bad DOS magic=%04X at mod=%08X", (unsigned)dos->e_magic, (unsigned)(uintptr_t)exe);
        }
    }
    void* c1 = (void*)PatchEverywhere("USER32.dll", "CreateWindowExA", 0, (void*)&T_CreateWindowExA, (void**)&Real_CreateWindowExA);
    void* c2 = (void*)PatchEverywhere("USER32.dll", "ShowWindow", 0, (void*)&T_ShowWindow, (void**)&Real_ShowWindow);
    void* c3 = (void*)PatchEverywhere("USER32.dll", "SetWindowPos", 0, (void*)&T_SetWindowPos, (void**)&Real_SetWindowPos);
    void* c4 = (void*)PatchEverywhere("USER32.dll", "SetWindowLongA", 0, (void*)&T_SetWindowLongA, (void**)&Real_SetWindowLongA);
    void* c5 = (void*)PatchEverywhere("USER32.dll", "CreateWindowExW", 0, (void*)&T_CreateWindowExW, (void**)&Real_CreateWindowExW);
    void* c6 = (void*)PatchEverywhere("USER32.dll", "ShowWindowAsync", 0, (void*)&T_ShowWindowAsync, (void**)&Real_ShowWindowAsync);
    void* c7 = (void*)PatchEverywhere("USER32.dll", "SetWindowLongW", 0, (void*)&T_SetWindowLongA, (void**)&Real_SetWindowLongA);
    QuietLog("quiet: user32 CreateWindowExA=%08X ShowWindow=%08X SetWindowPos=%08X SetWindowLongA=%08X",
             (unsigned)(uintptr_t)c1, (unsigned)(uintptr_t)c2, (unsigned)(uintptr_t)c3, (unsigned)(uintptr_t)c4);
    QuietLog("quiet: win patches (modules hit) CreateWindowExA=%d ShowWindow=%d SetWindowPos=%d SetWindowLongA=%d CreateWindowExW=%d ShowWindowAsync=%d SetWindowLongW=%d",
             (int)(uintptr_t)c1, (int)(uintptr_t)c2, (int)(uintptr_t)c3, (int)(uintptr_t)c4,
             (int)(uintptr_t)c5, (int)(uintptr_t)c6, (int)(uintptr_t)c7);
    g_iatPatched = ((int)(uintptr_t)c1 > 0 && (int)(uintptr_t)c2 > 0) ? true : false;   // 视频/声卡那几项见下方
    QuietLog("quiet: install done where=%s patched=%d", where, g_iatPatched ? 1 : 0);
    LogFmt("nowindow: IAT patched CreateWindowExA=%d ShowWindow=%d SetWindowPos=%d SetWindowLongA=%d (%s)",
           c1 ? 1 : 0, c2 ? 1 : 0, c3 ? 1 : 0, c4 ? 1 : 0, where);

    void* b1 = (void*)PatchEverywhere("binkw32.dll", "_BinkSetSoundSystem@8", 0, (void*)&T_BinkSetSoundSystem, (void**)&Real_BinkSetSoundSystem);
    void* b2 = (void*)PatchEverywhere("binkw32.dll", "_BinkOpenDirectSound@4", 0, (void*)&T_BinkOpenDirectSound, (void**)&Real_BinkOpenDirectSound);
    void* b3 = (void*)PatchEverywhere("binkw32.dll", "_BinkSetVolume@8", 0, (void*)&T_BinkSetVolume, (void**)&Real_BinkSetVolume);
    void* b4 = (void*)PatchEverywhere("DSOUND.dll", nullptr, 1, (void*)&T_DirectSoundCreate, (void**)&Real_DirectSoundCreate);
    QuietLog("quiet: sound patches (modules hit) BinkSetSoundSystem=%d BinkOpenDirectSound=%d BinkSetVolume=%d DirectSoundCreate=%d",
             (int)(uintptr_t)b1, (int)(uintptr_t)b2, (int)(uintptr_t)b3, (int)(uintptr_t)b4);
    QuietLog("quiet: bink SetSoundSystem=%08X OpenDirectSound=%08X SetVolume=%08X | dsound#1=%08X",
             (unsigned)(uintptr_t)b1, (unsigned)(uintptr_t)b2, (unsigned)(uintptr_t)b3, (unsigned)(uintptr_t)b4);
    LogFmt("nosound: IAT patched BinkSetSoundSystem=%d BinkOpenDirectSound=%d BinkSetVolume=%d DirectSoundCreate(ord1)=%d (%s)",
           b1 ? 1 : 0, b2 ? 1 : 0, b3 ? 1 : 0, b4 ? 1 : 0, where);
    FlushLog();
}

// 引擎两个音频总开关：启动即置 0（原值留到需要恢复时用）
// 注意（2026-10-17 实测踩坑）：ThemeClass::ScoresPresen 在 0xA8EC74，属于引擎"运行时才提交"的
// 全局区 —— 在 SyringeHandshake（进程启动）时该页还没提交，直接写会 AV 把游戏打死
// （现象：syringe.log 停在 Handshake: Calling，yr_hook.log 只到 IAT 那两行）。
// 所以这里每次写之前都先 VirtualQuery 确认"已提交且可写"，不可写就跳过并报 deferred，
// 留给后面真正的安装点（0x6BD7CB，引擎已初始化完）再置零。
static bool WritableByteAt(unsigned va)
{
    MEMORY_BASIC_INFORMATION mbi{};
    if (VirtualQuery(reinterpret_cast<void*>(va), &mbi, sizeof(mbi)) == 0)
        return false;
    if (mbi.State != MEM_COMMIT)
        return false;
    DWORD const w = PAGE_READWRITE | PAGE_WRITECOPY | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY;
    return (mbi.Protect & w) != 0;
}
static bool g_masterSaved = false;
static bool g_mastersZeroed = false;
static void SaveAndZeroMasterSwitches(char const* where)
{
    bool const voicesOk = WritableByteAt(0x8464ACu);
    bool const scoresOk = WritableByteAt(0xA8EC74u);
    if (!voicesOk || !scoresOk) {
        LogFmt("audio: master switches deferred at %s (writable: voices=%d scores=%d)",
               where, voicesOk ? 1 : 0, scoresOk ? 1 : 0);
        return;
    }
    if (!g_masterSaved) {
        g_voicesOrig = *reinterpret_cast<volatile unsigned char*>(0x8464ACu);
        g_scoresOrig = *reinterpret_cast<volatile unsigned char*>(0xA8EC74u);
        g_masterSaved = true;
    }
    *reinterpret_cast<volatile unsigned char*>(0x8464ACu) = 0;
    *reinterpret_cast<volatile unsigned char*>(0xA8EC74u) = 0;
    if (!g_mastersZeroed) {
        g_mastersZeroed = true;
        LogFmt("audio: master switches zeroed at %s (orig voices=%d scores=%d)",
               where, (int)g_voicesOrig, (int)g_scoresOrig);
    }
}
static void RestoreMasterSwitches(char const* why)
{
    if (!g_masterSaved)
        return;
    *reinterpret_cast<volatile unsigned char*>(0x8464ACu) = g_voicesOrig;
    *reinterpret_cast<volatile unsigned char*>(0xA8EC74u) = g_scoresOrig;
    LogFmt("audio: master switches restored (voices=%d scores=%d; %s)",
           (int)g_voicesOrig, (int)g_scoresOrig, why);
    FlushLog();
}

// 跳过整个函数体用的裸桩：调用约定必须与被跳过的函数一致（各自清栈字节数）
extern "C" __declspec(naked) void Stub_Ret0() { __asm { ret } }
extern "C" __declspec(naked) void Stub_Ret4() { __asm { ret 4 } }

namespace {

void LogFmt(char const* fmt, ...);   // 前向声明：EnsureCtrl 早于其定义使用
void FlushLog();                    // 同上：ProcessCommands 早于其定义使用

// ---- 控制块 v3（每实例一份命名共享内存；训练侧读写，无需逐帧文件 IO）-------------------
// 命令槽有**两个视图**，都按同一个下标（cmd_write % 16）寻址：
//   ① 兼容视图 legacy[16][5]：与历史版本逐字节一致（旧脚本按 20B 步长读写仍然有效）
//   ② 扩展视图 slots[16]：多幂等键/类型文本，并由 DLL 回填 status/done_frame/error
// 新客户端两个视图都写（基本字段一致）；DLL 永远把执行结果写进扩展视图。
// 幂等：扩展视图 req_lo/req_hi 非 0 时，同一 req 只执行一次（重复投递回放上次结果）。
struct CtrlSlot
{
    long seq;          // 1..（非 0 表示该槽有效）
    long opcode;       // 1=move 2=attack 3=stop 4=deploy 5=produce 6=place
    long entity_id;    // 执行者实体 id（produce/place 时是房号；-1 = 本机玩家）
    long p1, p2;       // 参数（move/place：格坐标 x,y；attack：目标实体 id；produce：类型哈希）
    long req_lo;       // 幂等键低 32 位（0 = 不做幂等）
    long req_hi;       // 幂等键高 32 位
    long type_hash;    // 类型哈希（produce/place 便于人读；0 = 忽略）
    long status;       // DLL 回填：0 未处理 / 1 接受 / 负值 = 错误码（见 §状态码）
    long done_frame;   // DLL 回填：执行时的引擎帧号
    char type_id[24];  // 类型 ID 文本（诊断用，可空）
    char error[64];    // DLL 回填：错误文本（空 = 接受）
};

struct CtrlBlock
{
    unsigned int magic;         // 'RArC'
    unsigned int version;       // 3
    volatile long paused;       // 1 = 暂停（跳过帧体）
    volatile long steps;        // 还需执行的帧数
    volatile long framesRan;    // 已执行帧数（帧尾自增）
    volatile long currentFrame; // 帧尾采样到的游戏帧号(0xA8ED84)
    volatile long unused;
    volatile long matchId;      // 局身份：开局时生成，重开后更换（旧标识失效）
    volatile long seed;         // Game::Seed(0xA8ED94) 当前值
    volatile long startFrame;   // 本局开始时的帧号（帧边界基准）
    volatile long inMatch;      // 1 = 已通过 StartScenario 进入对局
    volatile long cmd_write;    // 训练侧：已写入命令数（单调）
    volatile long cmd_done;     // DLL：已执行命令数（单调）
    volatile long cmd_err;      // 最近一次命令执行错误码（= status 为负时的 status）
    long legacy[16][5];         // 兼容视图（偏移与历史版本完全一致）
    CtrlSlot slots[16];         // v3 扩展视图
    volatile long last_status;  // v3：最近一次 status（1 = 接受 / 负 = 错误码）
    volatile long idempotent_hits;  // v3：因幂等键重复而跳过执行的命令数
};
static const unsigned int kCtrlMagic = 0x43724152u;  // "RArC"
CtrlBlock* g_ctrl = nullptr;
char g_ctrlName[128] = {0};

unsigned int Fnv1a(char const* s)
{
    unsigned int h = 2166136261u;
    for (; *s; ++s) {
        char c = *s;
        if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
        if (c == '/') c = 92;
        h ^= (unsigned char)c;
        h *= 16777619u;
    }
    return h;
}

void EnsureCtrl()
{
    if (g_ctrl)
        return;
    char dir[MAX_PATH]{};
    GetModuleFileNameA(nullptr, dir, MAX_PATH);
    for (int i = (int)lstrlenA(dir) - 1; i >= 0; --i) {
        if (dir[i] == 92) { dir[i] = 0; break; }
    }
    unsigned int h = Fnv1a(dir);
    if (g_ctrlName[0])
        _snprintf_s(g_ctrlName, sizeof(g_ctrlName), _TRUNCATE, "Local\\%s", g_ctrlName);
    else
        _snprintf_s(g_ctrlName, sizeof(g_ctrlName), _TRUNCATE, "Local\\RA_r_ctrl_%08X", h);
    HANDLE hm = CreateFileMappingA(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, sizeof(CtrlBlock), g_ctrlName);
    if (!hm) {
        LogFmt("ctrl: CreateFileMapping('%s') failed err=%lu", g_ctrlName, GetLastError());
        return;
    }
    void* p = MapViewOfFile(hm, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(CtrlBlock));
    if (!p) {
        LogFmt("ctrl: MapViewOfFile failed err=%lu", GetLastError());
        return;
    }
    g_ctrl = reinterpret_cast<CtrlBlock*>(p);
    if (g_ctrl->magic != kCtrlMagic) {
        memset(g_ctrl, 0, sizeof(CtrlBlock));
        g_ctrl->magic = kCtrlMagic;
        g_ctrl->version = 3;   // v3：命令槽扩展视图（status/done_frame/error + 幂等键）+ 兼容视图
    }
    LogFmt("ctrl: shared memory '%s' ready (v3, sizeof=%u, paused=%ld steps=%ld)",
           g_ctrlName, (unsigned)sizeof(CtrlBlock), g_ctrl->paused, g_ctrl->steps);
}

// ---- 观测快照（帧边界写入；seqlock：seq 奇=写入中，偶=稳定）-------------------------
// ---- 观测段容量（v5）------------------------------------------------------------------
// v5 相比 v3/v4：类型目录 512 -> 2048 且**带名称**与类型级属性；实体表上限可配（默认 4096，
// 编译期上限 16384）；实体新增 relation/alive/controllable/visible/veterancy/passengers/cap_flags。
// 写入策略：只写「实际数量」那部分（entity_count 条），读侧按 count 截断 —— 每帧写量正比于场上实体数。
static const long kObsTypeCap   = 2048;
static const long kObsEntityCap = 16384;
static int  g_obsMaxEntities    = 4096;      // ObsMaxEntities（clamp 200..kObsEntityCap）
static const long kObsTypeFlag_Engineer   = 1;   // 步兵：工程师
static const long kObsTypeFlag_Deployable = 2;   // 有 DeploysInto（可展开/落地）
static const long kObsTypeFlag_Transport  = 4;   // 可载员（type->Passengers > 0）

// 类型目录条目（训练侧用 hash 指代类型，v5 起同时带名称/视距/载员等类型级属性）
struct ObsTypeEntry
{
    long hash;
    long kind;
    long sight;        // 类型视距（格）
    long ammo;         // 类型弹药（0 = 不适用）
    long passengers;   // 类型载员位
    long flags;        // kObsTypeFlag_*
    char name[24];     // 类型 ID（TypeClass::Name，ASCII）
};

// 单个房屋的经济/控制状态（供多受控玩家使用）
struct ObsHouse
{
    long index;
    long is_human;      // 是否由我们（人类）控制
    long money;
    long power_output;
    long power_drain;
    long units;
    long buildings;
    long infantry;
    long aircraft;
    long defeated;
};

// 单个实体（训练侧只见到局内稳定 id，不暴露内存地址）
struct ObsEntity
{
    long id;          // 局内稳定 ID（本 DLL 分配；重开后作废）
    long whatami;     // AbstractType（0=Unit 1=Infantry 2=Building 6=Aircraft …）
    long type_index;  // 类型注册表索引
    long house;       // 所属房号（本机玩家 = player_index）
    long x, y, z;     // 世界坐标（lepton；256 lepton = 1 格）
    long health;      // 当前血量
    long mission;     // 当前任务（Mission 枚举）
    long is_building; // 1 = 建筑
    long target_id;   // 当前目标实体 id（0 = 无 / 不在表内）
    // ---- v5 追加（前 11 项顺序与 v4 完全一致）----
    long relation;       // 1=self 2=ally 3=enemy 4=neutral
    long alive;          // IsAlive && Health > 0
    long controllable;   // 本机玩家拥有且存活（建筑同样为 1，按 is_building 区分）
    long visible;        // 本机玩家可见（公平口径关闭时恒为 1）
    long veterancy_x100; // Veterancy * 100（0/100/200 = 新兵/老兵/精英）
    long passengers;     // 当前载员数
    long max_passengers; // 类型载员位（0 = 不可载员）
    long cap_flags;      // 位域：b0 工程师 b1 可展开 b2 可载员
};

// ---- 生产队列 / 支援技能（v7）----------------------------------------------------------
// 生产：把 FactoryClass 的当前产物 + 进度 + 队列长度摊出来（训练侧不用去猜侧栏状态）。
// 支援技能：逐房列出 SuperClass（类型 hash + 就绪 + 剩余充能帧），配合 ctrl 的 SW 触发即可闭环。
static const long kObsProdCap  = 256;
static const long kObsSuperCap = 128;
static const long kObsProdFlag_Suspended = 1;   // 已完工待放（IsSuspended）
static const long kObsProdFlag_Mine      = 2;   // 该房是本机玩家
static const long kObsSuperFlag_Present   = 1;
static const long kObsSuperFlag_Suspended = 2;
static const long kObsSuperFlag_OneTime   = 4;
static const long kObsSuperFlag_Powered   = 8;
static int g_obsProduction = 1;   // ObsProduction
static int g_obsProdDebug  = 0;   // ObsProdDebug（1 = 每 300 帧打一行生产来源诊断）

struct ObsProdEntry
{
    long house;          // 房号
    long kind;           // 1 建筑 2 载具 3 步兵 4 飞行器（与类型目录 kind 同口径）
    long type_hash;      // 产物类型 hash（0 = 未知）
    long progress_x1000; // 进度（0..1000；54 步制换算）
    long queued;         // 该工厂队列里还排着几件
    long flags;          // kObsProdFlag_*
};

struct ObsSuperEntry
{
    long house;
    long type_hash;      // 超武类型 hash（SuperWeaponTypeClass::Name）
    long ready;          // 1 = 可发射
    long charge_left;    // 剩余充能帧（RechargeTimer 剩余）
    long recharge_time;  // 类型充能总帧数
    long flags;          // kObsSuperFlag_*
};
// ---- 地形区（v6）----------------------------------------------------------------------
// 逐格地形：地板类型 + 覆盖物（沙袋/围墙/石块/矿石/箱子）+ 地表物（树/装饰）+ 占位对象 + 桥 + 遮蔽。
// 设计口径（用户定）：**不做人工语义判定**（既不猜「可碾」也不猜「挡路」），而是把引擎解析出的
// 类型身份与真属性原样编码：格阵只存类型字典下标，字典带 hash（跨会话稳定）+ 名称 + flags + 强度；
// 可破坏物（树等）的当前 HP 另用稀疏表给。模型自己从 (类型, 属性, HP 变化) 里学语义。
static const long kObsTerrMax       = 512 * 512;   // 格阵容量（地图超限则截断并置位）
static const long kObsPlaceMax      = 512 * 512;   // v8：建筑放置查询的格阵容量（与地形区同口径）
static const long kObsPlaceHdrLongs = 16;          // v8：放置查询头部字段数（16×long = 64 B）
static const long kObsTerrDictCap   = 256;         // 类型字典容量（用引擎数组下标直存）
static const long kObsTerrHpCap     = 2048;        // 可破坏物 HP 稀疏表容量
static const long kObsTerrChangeCap = 256;         // 变化环容量

// 格阵位域（u32）：
//   [0:3] LandType  [4] 有覆盖物 [5:12] 覆盖物下标 [13] 有地表物 [14:21] 地表物下标
//   [22] 桥 [23] 遮蔽 [24] 建筑 [25] 载具 [26] 步兵 [27] 飞行器 [28] 箱子 [29] 墙类 [30] 岩石 [31] 保留
static const unsigned int kCellLandMask  = 0xFu;
static const unsigned int kCellHasOv     = 1u << 4;
static const int          kCellOvShift   = 5;
static const unsigned int kCellHasTe     = 1u << 13;
static const int          kCellTeShift   = 14;
static const unsigned int kCellBridge    = 1u << 22;
static const unsigned int kCellShrouded  = 1u << 23;
static const unsigned int kCellBuilding  = 1u << 24;
static const unsigned int kCellUnit      = 1u << 25;
static const unsigned int kCellInfantry  = 1u << 26;
static const unsigned int kCellAircraft  = 1u << 27;
static const unsigned int kCellCrate     = 1u << 28;
static const unsigned int kCellWall      = 1u << 29;   // 写侧便利位（覆盖物 Wall=1）
static const unsigned int kCellRock      = 1u << 30;   // 写侧便利位（覆盖物 IsARock=1）

// 覆盖物 flags 位（与 kCellWall/kCellRock 同源，放在字典里更全）
static const long kOvFlag_Wall = 1, kOvFlag_Rock = 2, kOvFlag_Rubble = 4, kOvFlag_Tiberium = 8,
                  kOvFlag_Crate = 16, kOvFlag_Explodes = 32, kOvFlag_Chain = 64, kOvFlag_Overrides = 128;
// 地表物 flags 位
static const long kTeFlag_Flammable = 1, kTeFlag_Water = 2, kTeFlag_Tiberium = 4,
                  kTeFlag_Veinhole = 8, kTeFlag_Animated = 16;

struct ObsTerrDictEntry
{
    unsigned int hash;   // FNV-1a(类型名)：与实体 type_index 同口径，跨会话/跨局稳定
    long flags;          // 覆盖物 kOvFlag_* / 地表物 kTeFlag_*
    long strength;       // 类型强度（覆盖物 Strength；地表物 Strength）
    char name[24];       // 类型 ID
};

struct ObsTerrHpEntry { long cell; long hp; };            // 可破坏物当前血量（稀疏）
struct ObsTerrChange  { long frame; long cell; unsigned int old_packed; unsigned int new_packed; };

static int  g_placeScan      = 1;      // PlaceScan（1 = 允许 canplace 查询；0 = 直接回 -5）
static long g_placePerFrame  = 8192;   // PlaceScanPerFrame（每帧评估多少格；越大越快、单帧越重）
static int g_obsTerrain       = 1;   // ObsTerrain（1 = 写地形区）
static int g_obsTerrainPeriod = 4;   // ObsTerrainPeriod（每 N 帧扫一次变化；换图时立即全写）
static unsigned int g_terrCur[kObsTerrMax]  = {0};   // 本次扫描结果（scratch）
static unsigned int g_terrPrev[kObsTerrMax] = {0};   // 上次写入共享内存的结果（用于 diff）
static long g_terrPrevCells = 0;
static long g_terrPrevMatch = -1;
static long g_terrChangeWrite = 0;   // 变化环写入计数（单调）

// ---- 局身份检测（v7.1）：不依赖"我们自己开局"这条路径 --------------------------------------
// 背景：MO 上开局走 cncnet5.dll（其 .patch 表把 WinMain 两处开局调用点改写到 0x6BBC24E0，
//       即它自己的 "从 SPAWN.INI 开一局" 入口——不是 Ares；证据见 docs/mental-omega.md §3.1）
// （实测字节 E8 08 57 73 6B），我们的补丁签名失配跳过 ⇒ Spawn_StartGame 不运行
// ⇒ ctrl->inMatch 恒 0 ⇒ obs 的 in_match/match_id 恒 0，且 ProcessCommands 直接返回
// （命令被静默丢弃）、生产/支援技能区不写。
// 办法：在引擎自己的 ScenarioClass::StartScenario(0x683AB0) 入口挂**运行时**钩子
// （先校验字节，不匹配就只记日志不写），并在帧边界用"场景键变化"兜底；
// 身份提交统一走 BeginMatch()，三个来源（开局路径 / 钩子 / 观测）共用同一处记账。
static int  g_matchDetect   = 1;         // MatchDetect（0 = 关掉检测，退回旧行为）
static long g_matchScenHook = 0;         // 0=未尝试 1=已装 -1=签名失配跳过
static long g_scenStartSeen = 0;         // StartScenario 入口进入次数（裸钩子内自增）
static long volatile g_scenPending = 0;  // 已进入 StartScenario，等场景就绪再提交身份
static long g_scenKey       = 0;         // 当前场景键（0 = 无场景）
static long g_matchBegin    = 0;         // 本进程已提交的局数

struct ObsBlock
{
    unsigned int magic;          // 'RArO'
    unsigned int version;        // 2
    volatile long seq;           // 序号（奇=写入中 / 偶=可读）
    volatile long frame;         // 帧号（帧边界）
    volatile long match_id;
    volatile long seed;
    volatile long in_match;
    volatile long player_index;  // 本机玩家房号（ArrayIndex）
    volatile long money;
    volatile long power_output;
    volatile long power_drain;
    volatile long owned_units;
    volatile long owned_buildings;
    volatile long owned_infantry;
    volatile long owned_aircraft;
    volatile long owned_navy;
    volatile long defeated;
    volatile long houses;        // 场上房屋数（调试用；训练默认只给玩家可见信息）
    volatile long entity_count;  // 有效实体数（<= kMaxEntities）
    volatile long type_count;    // 类型目录条目数（catalog）
    volatile long rng1;          // 局内随机数状态（ScenarioClass::Random.Next1）
    volatile long rng2;          // 局内随机数状态（ScenarioClass::Random.Next2）
    volatile long obs_filter;    // v5：1 = 公平可见口径（只给本机玩家可见信息）
    volatile long max_entities;  // v5：实体表编译期容量（读侧完整性校验用）
    ObsTypeEntry types[kObsTypeCap];      // 类型目录（kind 1=建筑 2=载具 3=步兵 4=空军）
    volatile long obs_house_count;
    ObsHouse obs_houses[8];      // 逐房经济（受控玩家可多于一房）
    ObsEntity entities[kObsEntityCap];    // 实体表（帧边界重写；只用前 entity_count 条）
    // ---- v6：地形区（独立 seqlock；换图全写，之后只写变化的格子）----
    volatile long terr_seq;           // 奇=写入中 / 偶=可读（与主 seq 独立）
    volatile long terr_frame;         // 最近一次写入的帧号
    volatile long terr_match_id;      // 地图身份（= match_id；换局/换图时变化）
    volatile long terr_width;
    volatile long terr_height;
    volatile long terr_origin_x;      // MapRect.X
    volatile long terr_origin_y;      // MapRect.Y
    volatile long terr_cells;         // 已写入格数 = width*height（截断时为容量）
    volatile long terr_truncated;     // 1 = 地图超出 kObsTerrMax，只写了前 terr_cells 格
    volatile long terr_scan_frame;    // 扫描时引擎帧号
    volatile long terr_change_write;  // 变化环写入计数（单调；读侧按此判断新旧）
    volatile long terr_hp_count;      // HP 稀疏表条数（可破坏物）
    volatile long terr_overlay_count; // 覆盖物字典条数
    volatile long terr_terrain_count; // 地表物字典条数
    ObsTerrDictEntry terrOverlay[kObsTerrDictCap];
    ObsTerrDictEntry terrTerrain[kObsTerrDictCap];
    ObsTerrHpEntry   terrHp[kObsTerrHpCap];
    ObsTerrChange    terrChanges[kObsTerrChangeCap];
    unsigned int     terrCells[kObsTerrMax];
    // ---- v7：生产队列 + 支援技能（逐帧重写，量很小）----
    volatile long prod_count;
    volatile long prod_cap;
    volatile long super_count;
    volatile long super_cap;
    ObsProdEntry  prod[kObsProdCap];
    ObsSuperEntry supers[kObsSuperCap];
    // ---- v8：建筑放置查询（"这格能不能放这个建筑"的**原生裁定**；按请求增量扫描）----
    // 语义：对查询类型 T 与房 H，逐格调用引擎自己的 BuildingTypeClass::CanPlaceHere(0x464AC0)，
    //       结果 1 B/格写进 place_mask（行优先：i = y*width + x，坐标 = origin + 下标）。
    //       place_state：0 = 无结果/已作废，1 = 扫描中，2 = 完成，负 = 错误码（同 ctrl status 口径）。
    //       独立 seqlock（place_seq），每批写入前后各 +1（奇=写入中）。
    volatile long place_seq;
    volatile long place_frame;        // 最近一批写入时的引擎帧号
    volatile long place_match_id;     // 局身份（换局作废）
    volatile long place_type_hash;    // 查询类型（BuildingTypeClass::Name 的 Fnv1a）
    volatile long place_house;        // 查询房号（ArrayIndex）
    volatile long place_state;        // 见上
    volatile long place_total;        // 需要评估的格数（= width*height，超容量则截断）
    volatile long place_scanned;      // 已评估格数
    volatile long place_ok;           // 已评估里"可放"的格数
    volatile long place_width;
    volatile long place_height;
    volatile long place_origin_x;     // MapRect.X（与地形区同一坐标口径）
    volatile long place_origin_y;     // MapRect.Y
    volatile long place_req_lo;       // 请求标识（原样回填 ctrl 的幂等键）
    volatile long place_req_hi;
    volatile long place_flags;        // b0 = 地图超容量被截断
    unsigned char place_mask[kObsPlaceMax];   // 1 = 引擎裁定"可放"
};
static const unsigned int kObsMagic = 0x4F724152u;  // "RArO"
ObsBlock* g_obs = nullptr;

// 观测口径开关（EnsureObs 需要它决定写入的版本号，所以定义放在这里）
static int g_obsFilter = 0;   // 1 = 只给"本机玩家可见"信息；0 = 全知（调试）

void EnsureObs()
{
    if (g_obs)
        return;
    char name[128];
    char dir[MAX_PATH]{};
    GetModuleFileNameA(nullptr, dir, MAX_PATH);
    for (int i = (int)lstrlenA(dir) - 1; i >= 0; --i) {
        if (dir[i] == 92) { dir[i] = 0; break; }
    }
    _snprintf_s(name, sizeof(name), _TRUNCATE, "Local\\RA_r_obs_%08X", Fnv1a(dir));
    HANDLE hm = CreateFileMappingA(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, sizeof(ObsBlock), name);
    if (!hm) {
        LogFmt("obs: CreateFileMapping('%s') failed err=%lu", name, GetLastError());
        return;
    }
    void* p = MapViewOfFile(hm, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(ObsBlock));
    if (!p) {
        LogFmt("obs: MapViewOfFile failed err=%lu", GetLastError());
        return;
    }
    g_obs = reinterpret_cast<ObsBlock*>(p);
    if (g_obs->magic != kObsMagic) {
        memset(g_obs, 0, sizeof(ObsBlock));
        g_obs->magic = kObsMagic;
        g_obs->version = 8;          // v8：v7 全部内容 + 建筑放置查询（place_mask + place_* 头）
    }
    g_obs->obs_filter = g_obsFilter ? 1 : 0;
    g_obs->max_entities = kObsEntityCap;
    LogFmt("obs: shared memory '%s' ready (layout v8, sizeof=%u, typeCap=%ld, entityCap=%ld, maxEntities=%d, terrCap=%ld, prodCap=%ld, superCap=%ld, placeCap=%ld)",
           name, (unsigned)sizeof(ObsBlock), kObsTypeCap, kObsEntityCap, g_obsMaxEntities, kObsTerrMax, kObsProdCap, kObsSuperCap, kObsPlaceMax);
}

// ---- 实体身份表（指针 -> 局内稳定 id）------------------------------------------------
// v5：512 项线性表 -> 开放寻址哈希 + id 反向索引。原来每登记/查询一次都是 O(n)，
// 实体上限提到 4096 后会退化成 O(n²)（一帧 1600 万次比较），必须换掉。
static const int kEntHashSize = 65536;   // 2 的幂；桶数 = 指针哈希槽位
static const int kEntIdCap    = 65536;   // 每局最多分配这么多 id（超出则该实体不上报）
void* g_entHashPtr[kEntHashSize] = {nullptr};
long  g_entHashId[kEntHashSize] = {0};
void* g_entPtrById[kEntIdCap] = {nullptr};
int   g_entUsed = 0;
long  g_nextEntityId = 1;
long  g_entMatchId = -1;

static inline unsigned int EntBucket(void* ptr)
{
    unsigned int v = (unsigned int)(uintptr_t)ptr;
    v = (v >> 4) ^ (v >> 17);
    v *= 2654435761u;
    return v & (unsigned int)(kEntHashSize - 1);
}

void ResetEntityTable()
{
    memset(g_entHashPtr, 0, sizeof(g_entHashPtr));
    memset(g_entHashId, 0, sizeof(g_entHashId));
    memset(g_entPtrById, 0, sizeof(g_entPtrById));
    g_entUsed = 0;
    g_nextEntityId = 1;
}

long EntityIdFor(void* ptr)
{
    if (!ptr)
        return 0;
    unsigned int const b = EntBucket(ptr);
    for (unsigned int i = 0; i < (unsigned int)kEntHashSize; ++i) {
        unsigned int const idx = (b + i) & (unsigned int)(kEntHashSize - 1);
        if (g_entHashPtr[idx] == ptr)
            return g_entHashId[idx];
        if (!g_entHashPtr[idx])
            break;                       // 空桶：未登记
    }
    if (g_entUsed >= kEntHashSize * 3 / 4 || g_nextEntityId >= kEntIdCap)
        return 0;
    for (unsigned int i = 0; i < (unsigned int)kEntHashSize; ++i) {
        unsigned int const idx = (b + i) & (unsigned int)(kEntHashSize - 1);
        if (!g_entHashPtr[idx]) {
            g_entHashPtr[idx] = ptr;
            g_entHashId[idx] = g_nextEntityId;
            g_entPtrById[g_nextEntityId] = ptr;
            ++g_nextEntityId;
            ++g_entUsed;
            return g_entHashId[idx];
        }
    }
    return 0;
}

void* EntityPtrFor(long id)
{
    if (id <= 0 || id >= kEntIdCap)
        return nullptr;
    return g_entPtrById[id];
}

static int g_humanHouses = 1;   // 运行期值（配置区在文件后方，避免移动定义）
static int g_headless = 0;
static int g_skipRender = 0;
// 战役模式速度强制：-1 = 关；0..6 = 每帧把 GameOptionsClass::Instance.GameSpeed(0xA8EB60) 钉在这个档。
// 背景：战役任务开局会把速度写成固定档（玩家传的 GameSpeed 传参不生效），所以用每帧强制覆盖来夺回控制权。
static int g_forceGameSpeed = -1;
static int g_dumpScenario = 0;      // 1 = 开局打印任务信息（简报文本 + 非零全局/局部变量）
static int g_dumpTerrain  = 0;      // 1 = 开局打印地形/覆盖物/地表物直方图（P3 地形通道前置探测）；2 = 另打印逐格样本

// ---- ScenarioClass 布局（已验证：dump 实测 FileName/UIName + 静态引用点 + 头文件锚点三方吻合）----
//   Instance 指针的地址 = 0xA8B230；以下均为"相对实例指针"的偏移：
//     +0x125C char FileName[0x104]   任务文件名（实测 "SHEART.MAP"）
//     +0x13BA char UIName[0x20]      任务显示名 CSF 键（实测 "MAP:TITHEART"）
//     +0x1434 const char* Intro      开场影片
//     +0x1438 const char* Brief      ★ 任务简报/目标文本（INI 键 Brief=，静态证实于 0x68A02F）
//     +0x143C const char* Win        ★ 胜利文本    +0x1440 Lose   +0x1444 Action
//     +0x1448 PostScore  +0x144C PreMapSelect
//     +0x1450 wchar_t Briefing[0x400]  宽字符简报缓冲
//     +0x1C50 char BriefingCSF[0x20]
//     +0x1C88 Variable GlobalVariables[50]   ★ 全局变量（41 字节/个：char Name[40]; char Value;）
//     +0x248A Variable LocalVariables[100]   ★ 局部变量
//     +0x34AA bool VariablesChanged   +0x34AC bool EndOfGame
static const unsigned kScenarioInstance = 0xA8B230u;
static const unsigned kOffFileName = 0x125C;
static const unsigned kOffBrief    = 0x1438;
static const unsigned kOffWin      = 0x143C;
static const unsigned kOffLose     = 0x1440;
static const unsigned kOffGlobals  = 0x1C88;
static const unsigned kOffLocals   = 0x248A;
static const unsigned kVarStride   = 41;
static const unsigned kOffEndOfGame = 0x34AC;
static unsigned int g_forceSpeedWrites = 0;   // 实际改写过多少次（日志节流用）
static int g_fixedSeed = 0;          // >0 = 固定种子（确定性实验）：钉住 Game::Seed 与场景 RNG
static int g_probeBeginProd = 0;     // 1 = 记录 BeginProduction 的实参（学习生产语义，不改变行为）
static int g_skipIntroBranch = 0;    // 1 = InitIntro 分支跳过（0x52CB50 -> 0x52CB6E）：去掉 Intro/EA_WWLOGO
static int g_skipLogoLoad = 0;       // 1 = InitGame 的 logo+载入画面跳过（0x52C5E0 -> 0x52C5F8）
static int g_skipLoadingScreen = 1;  // 1 = 不绘制"遭遇战载入画面"（LoadProgressManager::Draw 直接返回）
static int g_muteBeforeMatch = 1;    // 1 = 进局前静音：VocClass::VoicesEnabled=0 且 ThemeClass::ScoresPresen=0，进局恢复
static int g_muteAll = 0;            // 1 = 全程静音（含对局内）：两个总开关一直为 0，且挡住 ThemeClass 播/排队
static const char* g_configFile = "SPAWN.INI";  // 实际生效的配置文件名（日志用）
static int g_hideUntilMatch = 1;     // 1 = 进局前隐藏游戏窗口（载入画面/地图预览一概看不见），进局立即显示
static bool g_windowShown = false;   // 进局后只显示一次
static bool g_windowHidden = false;  // 启动阶段隐藏一次后置位（日志只打一次）
static int g_hideTick = 0;           // 进局前的复查节流计数
// （g_voicesOrig / g_scoresOrig 已上移到文件前部的"无窗口/无声"段声明：那里在启动时就抓原值）
// ---- 引擎自带暂停（ScenarioClass::PauseGame / UnpauseGame，2026-10-14）------------------------
// 反编译依据（Ghidra 12.1.4；VA = 文件偏移 + 0x400000；原版与 MO 的 .text 逐字节相同）：
//   TActionClass::Execute（0x6DD8B0）case 0x6E（动作 "Pause game"）：mov ecx,[esi+0x90] → call 0x684060
//   FUN_00684060（287 B，__fastcall，ECX=时长秒）：Scenario[+0x620]=当前时间、[+0x628]=时长*60、[+0x630]=1
//        （定时暂停）；随后 Scenario[+0x62C]++ —— 0x62C 是**暂停引用计数**
//   FUN_00684180（186 B）：Scenario[+0x62C]--，减到 0 才真正恢复（+0x35A2=0、0xA8ED9C=0、修正 +0x614 计时）
//   主循环 FUN_0055D360（本 DLL 的帧起点钩子就在它入口 0x55D360）：单机模式（0xA8B238==0 或 5）下
//        若 Scenario[+0x62C] != 0 → 泵消息/绘制后直接 return ⇒ **整帧逻辑被跳过**（这就是引擎的暂停）
//   另两个调用点：0x53B612（失焦自动暂停 FUN_0053B560）、0x657CA0/0x657CC8（雷达影片播放期间暂停）
static const unsigned kPauseGameVa   = 0x684060u;
static const unsigned kUnpauseGameVa = 0x684180u;
static const unsigned kOffPauseRef   = 0x62Cu;      // ScenarioClass::Instance + 0x62C：暂停引用计数
static const unsigned kGameModeField = 0xA8B238u;   // 主循环判定"单机模式"用的字段（0/5 才跳帧）

static int  g_pauseEngine = 0;        // 1 = 控制通道 paused=1 时用引擎真实暂停（PauseGame）而不是跳帧
static int  g_pauseTest = 0;          // >0 = 自测 N 次"引擎暂停 + 取消暂停"并打印耗时
static int  g_pauseTestHoldMs = 400;  // 自测每次暂停保持多久（墙钟毫秒）
static bool g_enginePaused = false;   // 引擎暂停当前是否由本 DLL 持有

static long long QpcNow()
{
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    return t.QuadPart;
}

static double QpcUs(long long a, long long b)
{
    static long long freq = 0;
    if (!freq) {
        LARGE_INTEGER f;
        QueryPerformanceFrequency(&f);
        freq = f.QuadPart ? f.QuadPart : 1;
    }
    return (double)(b - a) * 1000000.0 / (double)freq;
}

static long PauseRefCount()   // Scenario[+0x62C]：>0 表示引擎处于暂停
{
    const unsigned s = *reinterpret_cast<volatile unsigned*>(kScenarioInstance);
    return s ? *reinterpret_cast<volatile long*>(s + kOffPauseRef) : -1;
}

static long GameModeField()   // 0xA8B238：主循环只有它是 0/5 时才走"暂停跳帧"分支
{
    return *reinterpret_cast<volatile long*>(kGameModeField);
}

// 请求引擎暂停：时长 0 = 不定时，直到 EngineUnpause 释放（引用计数 +1）
static void EnginePause(char const* why)
{
    const long long t0 = QpcNow();
    reinterpret_cast<void(__fastcall*)(int)>(kPauseGameVa)(0);
    const long long t1 = QpcNow();
    g_enginePaused = true;
    LogFmt("pause: ENGINE pause (%s): call=%.1f us, Scenario+0x62C=%ld, mode@0x%08X=%ld",
           why, QpcUs(t0, t1), PauseRefCount(), kGameModeField, GameModeField());
}

// 释放引擎暂停：引用计数 -1；减到 0 时引擎自行恢复显示与计时
static void EngineUnpause(char const* why)
{
    const long long t0 = QpcNow();
    reinterpret_cast<void(__fastcall*)()>(kUnpauseGameVa)();
    const long long t1 = QpcNow();
    g_enginePaused = false;
    LogFmt("pause: ENGINE unpause (%s): call=%.1f us, Scenario+0x62C=%ld",
           why, QpcUs(t0, t1), PauseRefCount());
}



// ---- 超级武器实测（SwFireTest，2026-10-14）-----------------------------------------------
// 目的：实测「MO/Ares 的超级武器非法条件」在运行时落在哪一层（迷雾格 / 干扰区）。
// 证据链（反编译见 docs/illegal-actions.md、docs/actions.md）：
//   * SuperClass 字段：Type=+0x28、Owner=+0x2C、IsCharged=+0x6F、OnHold=+0x70；
//     CanFire(0x6CC360) 直接读 +0x6F；ClickFire(0x6CB920, __thiscall(this,isPlayer,cell)) -> Launch(0x6CC390)；
//     cell 是 4 字节打包 CellStruct（X 低 16 位、Y 高 16 位，见 Launch 反编译的 CONCAT22）。
//   * SuperWeaponTypeClass+0xB4 = Action（0x6CB920 与 Ares!FUN_10033eb0 都按它分派）。
//   * 迷雾：格子指针数组 = *(void***)0x87F924（指令 8B 15 24 F9 87 00 / 8B 04 82），
//     索引 = y*0x200 + x；MapClass::IsLocationShrouded(0x586360) 判定 = (cell[0x12C] & 8) != 0。
//     Ares 的 SW.FireIntoShroud 闸（Ares!FUN_10033eb0，被 SuperWeaponTypeClass_GetAction 与
//     RadarClass_GetMouseAction_CustomSWAction 调用）在该标志为 0 时调用的正是 0x586360。
//   * 房子的 SW 列表：本函数用「Owner(+0x2C)==本玩家」自校验，在 HouseClass 里扫出 Supers 向量。
static int  g_swFireTest = 0;         // 1 = 进局后跑一次超武实测
static int  g_swFireTestFrame = 600;  // 触发帧（进局后 framesRan）
static bool g_swFireTestDone = false;

static unsigned char* SwCellAt(int x, int y)
{
    if (x < 0 || y < 0 || x >= 512 || y >= 512) return 0;
    void** cells = *reinterpret_cast<void***>(0x87F924u);
    if (!cells) return 0;
    return reinterpret_cast<unsigned char*>(cells[y * 512 + x]);
}

static int SwShroudBit(int x, int y)   // 1 = 该格处于黑雾（不可见），0 = 可见，-1 = 取不到
{
    unsigned char* c = SwCellAt(x, y);
    return c ? ((c[0x12C] & 8) != 0) : -1;
}

static bool SwPtrPlausible(void* p)
{
    unsigned int v = reinterpret_cast<unsigned int>(p);
    if (v < 0x00100000u || v >= 0xC0000000u) return false;
    if (IsBadReadPtr(p, 4)) return false;
    unsigned int vt = *reinterpret_cast<unsigned int*>(p);
    return vt >= 0x00400000u && vt < 0x10000000u;   // vtable 在 .rdata/.data 区
}

// 在 HouseClass 里扫出 Supers 向量（DynamicVectorClass<SuperClass*>）：
//   {void** Items; long Capacity; long IsAllocated?; long Count; ...} —— 用 Owner==me 自校验，避免误判。
// 布局依据（SuperClass::Grant 0x6CB560 反编译 + SuperClass::ShowTimers 静态向量 0xA83D50）：
//   DynamicVectorClass 的成员顺序 = { void* vtable; void** Items; long Capacity; long GrowthStep; long Count; }
//   即 vtable@+0、Items@+4、Capacity@+8、Count@+0x10；同一实例化类型的 vtable 相同 → 用它精确匹配房子里的 Supers。
static long SwFindSupers(void* me, void** out, long maxOut)
{
    if (!me) return 0;
    unsigned char* h = reinterpret_cast<unsigned char*>(me);
    void* vecVt = *reinterpret_cast<void**>(0xA83D50u);
    if (!vecVt) return 0;
    long found = 0;
    for (unsigned int off = 0x100; off < 0x3000 && found == 0; off += 4)
    {
        if (IsBadReadPtr(h + off, 0x18)) continue;
        if (*reinterpret_cast<void**>(h + off) != vecVt) continue;
        void** items = *reinterpret_cast<void***>(h + off + 4);
        long count = *reinterpret_cast<long*>(h + off + 0x10);
        if (count < 0 || count > 64) continue;
        if (count > 0 && (!items || IsBadReadPtr(items, 4))) continue;
        LogFmt("swtest: supers vector candidate at house+0x%X items=%p count=%ld", off, (void*)items, count);
        for (long i = 0; i < count && i < maxOut; ++i)
        {
            if (!items || IsBadReadPtr(items + i, 4)) continue;
            void* sw = items[i];
            if (!SwPtrPlausible(sw)) continue;
            if (me && *reinterpret_cast<void**>(reinterpret_cast<unsigned char*>(sw) + 0x2C) != me) continue;
            out[found++] = sw;
        }
    }
    return found;
}

static void SwFireTestTick()
{
    if (!g_swFireTest || g_swFireTestDone) return;
    if (!g_ctrl) return;
    if (g_ctrl->framesRan < g_swFireTestFrame) return;   // 不进对局也跑（主菜单壳地图同样有格子/Ares 闸）
    g_swFireTestDone = true;

    LogFmt("swtest: ===== start at frame %ld (inMatch=%d) =====", g_ctrl->framesRan, (int)g_ctrl->inMatch);
    LogFmt("swtest: modules gamemd=%p Ares=%p Phobos=%p",
           (void*)GetModuleHandleA("gamemd.exe"), (void*)GetModuleHandleA("Ares.dll"),
           (void*)GetModuleHandleA("Phobos.dll"));

    // 1) 迷雾判定（引擎侧原语）：找一个被雾遮的格子和一个可见格子
    int shX = -1, shY = -1, visX = -1, visY = -1;
    int sampled = 0, nShrouded = 0, nVisible = 0;
    for (int gy = 1; gy < 512; gy += 16)
    {
        for (int gx = 1; gx < 512; gx += 16)
        {
            int bit = SwShroudBit(gx, gy);
            if (bit < 0) continue;          // 地图外的格子（指针为空）
            ++sampled;
            if (bit == 1) { ++nShrouded; if (shX < 0) { shX = gx; shY = gy; } }
            else          { ++nVisible;  if (visX < 0) { visX = gx; visY = gy; } }
        }
    }
    LogFmt("swtest: shroud lattice sampled=%d shrouded=%d visible=%d ; sample shrouded=(%d,%d) visible=(%d,%d)",
           sampled, nShrouded, nVisible, shX, shY, visX, visY);

    // 2) 本玩家的超级武器清单
    HouseClass* me = HouseClass::CurrentPlayer;
    void* supers[16] = { 0 };
    long n = me ? SwFindSupers(me, supers, 16) : 0;
    LogFmt("swtest: player=%p supers_found=%ld", (void*)me, n);
    for (long i = 0; i < n; ++i)
    {
        unsigned char* sw = reinterpret_cast<unsigned char*>(supers[i]);
        unsigned char* type = *reinterpret_cast<unsigned char**>(sw + 0x28);
        int action = type ? *reinterpret_cast<int*>(type + 0xB4) : -1;
        int charged = sw[0x6F] ? 1 : 0;
        int onHold = sw[0x70] ? 1 : 0;
        char canfire = reinterpret_cast<char(__thiscall*)(void*)>(0x6CC360u)(sw);
        LogFmt("swtest: sw[%ld] ptr=%p type=%p action=%d charged=%d onhold=%d canfire=%d",
               i, supers[i], type, action, charged, onHold, (int)canfire);
    }

    // 2b) 直接调用 Ares 的目标闸（不需要拥有超武）：
    //     FUN_10057c70(SWTypeExt 表@Ares+0xC1C54, 类型索引) -> SWTypeExt*；FUN_10033eb0(ext, cell) -> Action
    //     （两者都是 Ares!SW.FireIntoShroud 闸的组成部分；空/可见格的返回值差 = 闸门真的按迷雾拦了下来）
    {
        unsigned char* ares = reinterpret_cast<unsigned char*>(GetModuleHandleA("Ares.dll"));
        if (ares && shX >= 0 && visX >= 0)
        {
            // 调用约定按 Ares!FUN_10057c70 的入口字节定：83 EC 08 / 53 / 8B 5C 24 10（哈希入参在栈）
            //   ⇒ 表地址走 ECX（__thiscall），索引在栈；当成 __cdecl 传两个栈参会崩。
            typedef void* (__thiscall *FetchExt_t)(void*, unsigned int);
            typedef char  (__thiscall *Gate_t)(void*, int);
            FetchExt_t fetch = reinterpret_cast<FetchExt_t>(ares + 0x57C70u);
            Gate_t      gate  = reinterpret_cast<Gate_t>(ares + 0x33EB0u);
            void* table = ares + 0xC1C54u;
            int packedSh  = (shX & 0xFFFF) | ((shY & 0xFFFF) << 16);
            int packedVis = (visX & 0xFFFF) | ((visY & 0xFFFF) << 16);
            LogFmt("swtest: ares-gate enter (ares=%p fetch=%p gate=%p table=%p)", (void*)ares, (void*)fetch, (void*)gate, table);
            // key 不是小整数：Ares+0x57C70 的入参是 SuperWeaponTypeClass*（FNV-1a 哈希键）。
            // 引擎的超武类型数组：Ares 里写的是 *(uint*)(_DAT_00a8e334 + idx*4)，两种解读都试，取有结果的那个。
            int tested = 0, diff = 0, blockedPairs = 0;   // blockedPairs: 有雾格 0x7F(拒) + 可见格 0x7E(准)
            for (int variant = 0; variant < 2 && tested == 0; ++variant)
            {
                void** arr = (variant == 0)
                    ? *reinterpret_cast<void***>(0xA8E334u)
                    : reinterpret_cast<void**>(0xA8E334u);
                if (!arr || IsBadReadPtr(arr, 16)) continue;
                LogFmt("swtest: swtype-array variant%d base=%p sw[0]=%p sw[1]=%p", variant, (void*)arr,
                       (void*)(variant == 0 ? arr[0] : reinterpret_cast<void**>(arr)[0]),
                       (void*)(variant == 0 ? arr[1] : reinterpret_cast<void**>(arr)[1]));
                for (unsigned int idx = 0; idx < 200; ++idx)
                {
                    if (IsBadReadPtr(arr + idx, 4)) break;
                    void* key = arr[idx];
                    if (!SwPtrPlausible(key)) continue;
                    int act0 = *reinterpret_cast<int*>(reinterpret_cast<unsigned char*>(key) + 0xB4);
                    if (act0 < 0 || act0 > 64) continue;
                    void* ext = fetch(table, reinterpret_cast<unsigned int>(key));
                    if (!ext || IsBadReadPtr(ext, 8)) continue;
                    if (*reinterpret_cast<void**>(ext) != key) continue;   // 强校验：ext 首字段 = 类型指针
                    ++tested;
                    char aSh  = gate(ext, packedSh);
                    char aVis = gate(ext, packedVis);
                    if (tested <= 8)
                        LogFmt("swtest: ares-gate swtype[%u] action=%d shroudedCell->0x%02X visibleCell->0x%02X", idx, act0, (unsigned char)aSh, (unsigned char)aVis);
                    if (aSh == 0x7F && aVis == 0x7E) ++blockedPairs;
                    if (aSh != aVis)
                    {
                        ++diff;
                        if (diff <= 12)
                            LogFmt("swtest: ares-gate swtype[%u] action=%d shroudedCell(%d,%d)->0x%02X  visibleCell(%d,%d)->0x%02X",
                                   idx, act0, shX, shY, (unsigned char)aSh, visX, visY, (unsigned char)aVis);
                    }
                }
            }
            LogFmt("swtest: ares-gate tested=%d types, differ=%d, blockedPairs=%d (引擎 0x586360: 位3=1→回0=有雾; Ares 闸 0x7F=拒/0x7E=准)", tested, diff, blockedPairs);
        }
        else
        {
            LogFmt("swtest: ares-gate skipped (Ares=%p shroudCell=%d,%d visibleCell=%d,%d)",
                   (void*)ares, shX, shY, visX, visY);
        }
    }

    // 3) 对已充能的超武做一次「迷雾格 vs 可见格」的 ClickFire 对照
    if (n > 0 && shX >= 0 && visX >= 0 && g_ctrl->inMatch)
    {
        for (long i = 0; i < n; ++i)
        {
            unsigned char* sw = reinterpret_cast<unsigned char*>(supers[i]);
            char canfire = reinterpret_cast<char(__thiscall*)(void*)>(0x6CC360u)(sw);
            if (!sw[0x6F] || !canfire) continue;
            const int cells[2][2] = { { shX, shY }, { visX, visY } };
            for (int k = 0; k < 2; ++k)
            {
                int packed = (cells[k][0] & 0xFFFF) | ((cells[k][1] & 0xFFFF) << 16);
                int charged_before = sw[0x6F] ? 1 : 0;
                int r = reinterpret_cast<int(__thiscall*)(void*, int, int)>(0x6CB920u)(sw, 1, packed);
                int charged_after = sw[0x6F] ? 1 : 0;
                LogFmt("swtest: sw[%ld] ClickFire(player,cell %d,%d shrouded=%d) -> %d  charged %d->%d",
                       i, cells[k][0], cells[k][1], SwShroudBit(cells[k][0], cells[k][1]), r,
                       charged_before, charged_after);
            }
            break;   // 只测第一个可开火的超武，避免连续副作用
        }
    }
    else
    {
        LogFmt("swtest: skip ClickFire (supers=%ld, shroudedCell=%d,%d, visibleCell=%d,%d)",
               n, shX, shY, visX, visY);
    }
    LogFmt("swtest: ===== done =====");
}

// 训练用可选补丁：入口处校验原字节后写入 E9 rel32（与生态 Apply_LJMP 等价）
bool PatchJump5(unsigned int va, unsigned int target, unsigned char const* expect, char const* name)
{
    unsigned char* p = reinterpret_cast<unsigned char*>(va);
    if (memcmp(p, expect, 5) != 0) {
        LogFmt("%s: signature MISMATCH at 0x%08X (got %02X %02X %02X %02X %02X)",
               name, va, p[0], p[1], p[2], p[3], p[4]);
        return false;
    }
    unsigned char code[5];
    code[0] = 0xE9;
    int rel = (int)(target - (va + 5));
    memcpy(code + 1, &rel, 4);
    DWORD old = 0;
    if (!VirtualProtect(p, 5, PAGE_EXECUTE_READWRITE, &old))
        return false;
    memcpy(p, code, 5);
    VirtualProtect(p, 5, old, &old);
    FlushInstructionCache(GetCurrentProcess(), p, 5);
    LogFmt("%s: patched 0x%08X -> 0x%08X", name, va, target);
    return true;
}

// 变长版本：跳过的整条入口指令 > 5 字节时用（多出的字节填 NOP，不劈开指令边界）
bool PatchJumpN(unsigned int va, void const* target, unsigned char const* expect, int n, char const* name)
{
    if (n < 5 || n > 8)
        return false;
    unsigned char* p = reinterpret_cast<unsigned char*>(va);
    if (memcmp(p, expect, n) != 0) {
        LogFmt("%s: signature MISMATCH at 0x%08X (expect %02X %02X %02X %02X %02X, got %02X %02X %02X %02X %02X %02X)",
               name, va, expect[0], expect[1], expect[2], expect[3], expect[4],
               p[0], p[1], p[2], p[3], p[4], p[5]);
        return false;
    }
    unsigned char code[8];
    code[0] = 0xE9;
    int rel = (int)((unsigned int)target - (va + 5));
    memcpy(code + 1, &rel, 4);
    for (int i = 5; i < n; ++i)
        code[i] = 0x90;
    DWORD old = 0;
    if (!VirtualProtect(p, n, PAGE_EXECUTE_READWRITE, &old)) {
        LogFmt("%s: VirtualProtect failed at 0x%08X (err %lu)", name, va, GetLastError());
        return false;
    }
    memcpy(p, code, n);
    VirtualProtect(p, n, old, &old);
    FlushInstructionCache(GetCurrentProcess(), p, n);
    LogFmt("%s: patched 0x%08X -> 0x%08X (%d bytes)", name, va, (unsigned int)target, n);
    return true;
}

// ---- 局身份：ScenarioClass::StartScenario(0x683AB0) 入口钩子 ------------------------------
// 入口第 1 条指令 6 字节：81 EC EC 00 00 00（sub esp,0xEC）。裸桩 = 置 pending → 执行原入口
// 指令 → 跳回 0x683AB6（原函数第 2 条指令），不进/不出栈，调用者无感。
// 为什么不放进 .inj（Syringe 静态挂钩清单）：Ares 在同一函数体内已有站点（0x683C70/0x683D05），
// 静态清单冲突时谁覆盖谁不可控；运行时挂钩能先做字节校验，不匹配就不写（自愈，且可诊断）。
extern "C" __declspec(naked) void Hook_StartScenario_Entry()
{
    __asm {
        inc  dword ptr [g_scenStartSeen]
        mov  dword ptr [g_scenPending], 1
        sub  esp, 0x0EC              // 被跳过的原入口指令
        mov  eax, 0x683AB6           // 原函数第 2 条指令处
        jmp  eax
    }
}

// ---- 跳过绘制：把 TacticalClass::Render(0x6D3D10) 的 vtable 槽位换成桩函数 -----------------
// 依据：TacticalClass::Instance 是 0x887324 处的指针；游戏无 BaseReloc，vtable 里存的就是绝对地址。
// 桩函数用 __stdcall + 与 Render(DSurface*, bool, int) 相同的栈参数个数，栈清理约定由编译器保证。
// 注意：只跳过"画战术视图"这一层，逻辑（Game::CallBack 等）不受影响；必须通过"绘制开/关逐帧对照"验证。
// TacticalClass::Render 不是虚函数（3 个直接调用点：0x4F44DF / 0x4F44F4 / 0x4F4515）。
// 调用形态：mov ecx,[0x887324]; push arg×3; call 0x6D3D10 → __thiscall，被调方清 12 字节栈。
// 因此入口改为 "ret 0xC"（C2 0C 00）即可安全短路整帧战术视图绘制。
static const unsigned char kRenderPrologue[5] = { 0x81, 0xEC, 0xF4, 0x00, 0x00 };   // sub esp,0xF4
static const unsigned char kRenderStub5[5] = { 0xC2, 0x0C, 0x00, 0x90, 0x90 };      // ret 12; nop; nop

// 场景结构探查：把 ScenarioClass 实例里的可打印字符串、以及指向字符串的指针连偏移打出来。
// 已知锚点：Instance 指针在 0xA8B230；struct Variable { char Name[40]; char Value; } = 41 字节；
// GlobalVariables[50] / LocalVariables[100] 紧随其后；头文件注释给出 VariablesChanged = 0x34AA。
static bool ProbeString(unsigned addr, char* out, int cap)
{
    __try {
        const unsigned char* p = reinterpret_cast<const unsigned char*>(addr);
        int n = 0;
        while (n < cap - 1 && p[n] >= 32 && p[n] < 127) { out[n] = static_cast<char>(p[n]); ++n; }
        out[n] = 0;
        return n >= 3;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        out[0] = 0;
        return false;
    }
}

// 触发器对象 dump：TEventClass::Array(0xB0F1A0) / TActionClass::Array(0xB0E658) 是 DynamicVectorClass<T*>
// （Items +0, Capacity +4, Count +8）。本关全部事件/动作都在里面，含操作数（TechnoID/Text 等）。
// ---- 地形探测（P3 地形通道前置）：逐格读 LandType / OverlayTypeIndex / Terrain ----
static char const* LandTypeName(int lt)
{
    switch (lt) {
    case 0: return "Clear";   case 1: return "Road";   case 2: return "Water";
    case 3: return "Rock";    case 4: return "Wall";   case 5: return "Tiberium";
    case 6: return "Beach";   case 7: return "Rough";  case 8: return "Ice";
    case 9: return "Railroad"; case 10: return "Tunnel"; case 11: return "Weeds";
    default: return "?";
    }
}

// 直方图条目：类型名哈希 + 名字 + 计数 + 属性位 + 附带值（覆盖物=Strength，地表物=Health）
struct TerrainHistEntry { unsigned long hash; char name[24]; long count; long flags; long extra; };

static int HistFind(TerrainHistEntry* tab, int n, unsigned long hash)
{
    for (int i = 0; i < n; ++i)
        if (tab[i].hash == hash)
            return i;
    return -1;
}

static void DumpTerrainProbe()
{
    RectangleStruct const& r = MapClass::Instance.MapRect;
    int const w = r.Width, h = r.Height;
    long landCount[16] = {0};
    static const int kHistMax = 64;
    static TerrainHistEntry ovHist[kHistMax] = {};
    static TerrainHistEntry teHist[kHistMax] = {};
    int ovN = 0, teN = 0;
    long cells = 0, ovTotal = 0, teTotal = 0, crateCells = 0, smudgeCells = 0, bridgeCells = 0;
    long rockOv = 0, wallOv = 0, rubbleOv = 0, tibOv = 0, crateOv = 0;
    long flamTe = 0, waterTe = 0;
    int const sampleMax = (g_dumpTerrain >= 2) ? 60 : 0;
    int samples = 0;
    for (int y = r.Y; y < r.Y + h; ++y) {
        for (int x = r.X; x < r.X + w; ++x) {
            CellStruct cs{ (short)x, (short)y };
            CellClass* pC = MapClass::Instance.GetCellAt(cs);
            if (!pC)
                continue;
            ++cells;
            int const lt = (int)pC->LandType;
            if (lt >= 0 && lt < 16)
                ++landCount[lt];
            if (pC->ContainsBridge())
                ++bridgeCells;

            if (pC->SmudgeTypeIndex >= 0)
                ++smudgeCells;
            char ovName[24] = "";
            long ovFlags = 0, ovStr = 0;
            if (pC->OverlayTypeIndex >= 0) {
                OverlayTypeClass* pO = OverlayTypeClass::Array.GetItem(pC->OverlayTypeIndex);
                if (pO) {
                    ++ovTotal;
                    lstrcpynA(ovName, pO->Name, 24);
                    if (pO->Wall)          { ovFlags |= 1; ++wallOv; }
                    if (pO->IsARock)       { ovFlags |= 2; ++rockOv; }
                    if (pO->IsRubble)      { ovFlags |= 4; ++rubbleOv; }
                    if (pO->Tiberium)      { ovFlags |= 8; ++tibOv; }
                    if (pO->Crate)         { ovFlags |= 16; ++crateOv; }
                    ovStr = pO->Strength;
                    unsigned long const hh = Fnv1a(pO->Name);
                    int const k = HistFind(ovHist, ovN, hh);
                    if (k >= 0) { ovHist[k].count++; }
                    else if (ovN < kHistMax) { ovHist[ovN].hash = hh; lstrcpynA(ovHist[ovN].name, pO->Name, 24); ovHist[ovN].count = 1; ovHist[ovN].flags = ovFlags; ovHist[ovN].extra = ovStr; ++ovN; }
                }
            }
            char teName[24] = "";
            long teHp = 0, teFlags = 0;
            TerrainClass* pTer = pC->GetTerrain(false);
            if (pTer) {
                TerrainTypeClass* const pTT = pTer->Type;
                if (pTT) {
                    ++teTotal;
                    lstrcpynA(teName, pTT->Name, 24);
                    teHp = pTer->Health;
                    if (pTT->IsFlammable) { teFlags |= 1; ++flamTe; }
                    if (pTT->WaterBound)  { teFlags |= 2; ++waterTe; }
                    if (pTT->SpawnsTiberium) teFlags |= 4;
                    unsigned long const hh = Fnv1a(pTT->Name);
                    int const k = HistFind(teHist, teN, hh);
                    if (k >= 0) { teHist[k].count++; }
                    else if (teN < kHistMax) { teHist[teN].hash = hh; lstrcpynA(teHist[teN].name, pTT->Name, 24); teHist[teN].count = 1; teHist[teN].flags = teFlags; teHist[teN].extra = teHp; ++teN; }
                }
            }
            if (samples < sampleMax && (ovName[0] || teName[0])) {
                ++samples;
                LogFmt("terrain-cell (%d,%d): land=%s overlay=%s[flags=%ld,str=%ld] terrain=%s[flags=%ld,hp=%ld] smudge=%d tile=%d h=%d",
                       x, y, LandTypeName(lt), ovName[0] ? ovName : "-", ovFlags, ovStr,
                       teName[0] ? teName : "-", teFlags, teHp, pC->SmudgeTypeIndex,
                       pC->IsoTileTypeIndex, (int)pC->Height);
            }
        }
    }
    LogFmt("terrain: map=(%d,%d)+%dx%d cells=%ld bridges=%ld smudges=%ld",
           r.X, r.Y, w, h, cells, bridgeCells, smudgeCells);
    for (int i = 0; i < 16; ++i)
        if (landCount[i])
            LogFmt("terrain-land: %s=%ld", LandTypeName(i), landCount[i]);
    LogFmt("terrain-overlay: total=%ld rocks=%ld walls=%ld rubble=%ld tiberium=%ld crates=%ld kinds=%d",
           ovTotal, rockOv, wallOv, rubbleOv, tibOv, crateOv, ovN);
    for (int i = 0; i < ovN; ++i)
        LogFmt("terrain-overlay-kind: %s count=%ld flags=%ld strength=%ld", ovHist[i].name, ovHist[i].count, ovHist[i].flags, ovHist[i].extra);
    LogFmt("terrain-object: total=%ld flammable=%ld water=%ld kinds=%d", teTotal, flamTe, waterTe, teN);
    for (int i = 0; i < teN; ++i)
        LogFmt("terrain-object-kind: %s count=%ld flags=%ld hp=%ld", teHist[i].name, teHist[i].count, teHist[i].flags, teHist[i].extra);
    // 覆盖物类型总表（分类器真源：不看地图上有没有，先把引擎解析出的属性列全）
    LogFmt("terrain-overlay-types: count=%d", OverlayTypeClass::Array.Count);
    for (int i = 0; i < OverlayTypeClass::Array.Count; ++i) {
        OverlayTypeClass* const pO = OverlayTypeClass::Array.GetItem(i);
        if (!pO)
            continue;
        bool const interesting = pO->Wall || pO->IsARock || pO->IsRubble || pO->Crate || pO->Tiberium
            || pO->Explodes || pO->ChainReaction || pO->IsVeinholeMonster || pO->IsVeins || pO->Overrides;
        if (!interesting)
            continue;
        LogFmt("overlay-type: idx=%d name=%s land=%s str=%ld wall=%d rock=%d rubble=%d crate=%d tib=%d explodes=%d chain=%d veins=%d veinhole=%d overrides=%d flat=%d",
               i, pO->Name, LandTypeName((int)pO->LandType), pO->Strength, (int)pO->Wall, (int)pO->IsARock,
               (int)pO->IsRubble, (int)pO->Crate, (int)pO->Tiberium, (int)pO->Explodes, (int)pO->ChainReaction,
               (int)pO->IsVeins, (int)pO->IsVeinholeMonster, (int)pO->Overrides, (int)pO->DrawFlat);
    }
    FlushLog();
}

static void DumpTriggers()
{
    // 单独写文件：行数可达数百，走主日志会被滚动冲掉
    FILE* fp = nullptr;
    fopen_s(&fp, "yr_triggers.log", "w");
    if (!fp) { LogFmt("triggers: 无法打开 yr_triggers.log"); return; }
    struct Vec { unsigned items; int cap; int count; };
    const struct { unsigned addr; const char* name; } arrays[2] = {
        { 0xB0F1A0u, "TEventClass" }, { 0xB0E658u, "TActionClass" } };
    for (int a = 0; a < 2; ++a) {
        Vec* v = reinterpret_cast<Vec*>(arrays[a].addr);
        fprintf(fp, "=== %s::Array items=0x%08X cap=%d count=%d\n", arrays[a].name, v->items, v->cap, v->count);
        fflush(fp);
        if (!v->items || v->count <= 0 || v->count > 4000)
            continue;
        unsigned* items = reinterpret_cast<unsigned*>(v->items);
        const int lim = (v->count < 400) ? v->count : 400;
        for (int i = 0; i < lim; ++i) {
            unsigned p = 0;
            __try { p = items[i]; } __except (EXCEPTION_EXECUTE_HANDLER) { break; }
            if (p < 0x10000u)
                continue;
            // 前 0x40 字节的十六进制 + 内联字符串（TechnoID/Text/String）
            char hex[3 * 0x40 + 1] = "";
            char strs[256] = "";
            __try {
                for (int k = 0; k < 0x40; ++k)
                    _snprintf_s(hex + k * 3, 4, _TRUNCATE, "%02X ", *reinterpret_cast<unsigned char*>(p + k));
                const char* s = reinterpret_cast<const char*>(p + 0x20);
                int n = 0;
                for (int k = 0; k < 0x30 && n < 200; ++k) {
                    const char c = s[k];
                    if (c >= 32 && c < 127) { strs[n++] = c; strs[n] = 0; }
                    else if (n > 0 && strs[n-1] != '|') { strs[n++] = '|'; strs[n] = 0; }
                }
            } __except (EXCEPTION_EXECUTE_HANDLER) { continue; }
            fprintf(fp, "%s[%d] obj=0x%08X hex=%s str=\"%s\"\n", arrays[a].name, i, p, hex, strs);
        }
        fflush(fp);
    }
    fclose(fp);
    LogFmt("triggers: 已写入 yr_triggers.log");
    FlushLog();
}

static void DumpScenarioStructure()
{
    unsigned char* sc = *reinterpret_cast<unsigned char**>(kScenarioInstance);
    LogFmt("mission: ScenarioClass::Instance = %p", sc);
    if (!sc)
        return;
    char buf[256];
    if (ProbeString(reinterpret_cast<unsigned>(sc + kOffFileName), buf, 128))
        LogFmt("mission: FileName = \"%s\"", buf);
    // ★ 任务简报/目标文本（INI 键 Brief=）
    unsigned briefPtr = *reinterpret_cast<unsigned*>(sc + kOffBrief);
    if (briefPtr && ProbeString(briefPtr, buf, sizeof(buf)))
        LogFmt("mission: Brief = \"%s\"", buf);
    else
        LogFmt("mission: Brief = (空/未设置, ptr=0x%08X)", briefPtr);
    unsigned winPtr = *reinterpret_cast<unsigned*>(sc + kOffWin);
    if (winPtr && ProbeString(winPtr, buf, sizeof(buf)))
        LogFmt("mission: Win = \"%s\"", buf);
    unsigned losePtr = *reinterpret_cast<unsigned*>(sc + kOffLose);
    if (losePtr && ProbeString(losePtr, buf, sizeof(buf)))
        LogFmt("mission: Lose = \"%s\"", buf);
    // ★ 全局/局部变量：任务脚本（触发器动作 GlobalSet/LocalSet 等）用它们表达目标进度
    const unsigned arrays[2] = { kOffGlobals, kOffLocals };
    const int counts[2] = { 50, 100 };
    const char* names[2] = { "global", "local" };
    for (int a = 0; a < 2; ++a) {
        int shown = 0;
        for (int i = 0; i < counts[a] && shown < 12; ++i) {
            unsigned char* v = sc + arrays[a] + static_cast<unsigned>(i) * kVarStride;
            const signed char val = *reinterpret_cast<signed char*>(v + 40);
            if (val == 0)
                continue;
            char nm[41] = "";
            memcpy(nm, v, 40);
            nm[40] = 0;
            LogFmt("mission: %s[%d] name=\"%s\" value=%d", names[a], i, nm, (int)val);
            ++shown;
        }
        if (shown == 0)
            LogFmt("mission: %s 变量均未置位（本期无脚本目标进度或尚未发生）", names[a]);
    }
    LogFmt("mission: EndOfGame=%d", (int)*reinterpret_cast<unsigned char*>(sc + kOffEndOfGame));
    FlushLog();
}

void InstallRenderStub()
{
    static int attempts = 0;
    static bool done = false;
    if (done || attempts > 5)
        return;
    ++attempts;
    unsigned char* target = reinterpret_cast<unsigned char*>(0x6D3D10u);
    if (memcmp(target, kRenderPrologue, sizeof(kRenderPrologue)) != 0) {
        LogFmt("render-stub: prologue MISMATCH at 0x6D3D10 (got %02X %02X %02X %02X %02X)",
               target[0], target[1], target[2], target[3], target[4]);
        FlushLog();
        return;
    }
    DWORD old = 0;
    if (!VirtualProtect(target, sizeof(kRenderStub5), PAGE_EXECUTE_READWRITE, &old)) {
        LogFmt("render-stub: VirtualProtect failed err=%lu", GetLastError());
        FlushLog();
        return;
    }
    memcpy(target, kRenderStub5, sizeof(kRenderStub5));
    VirtualProtect(target, sizeof(kRenderStub5), old, &old);
    FlushInstructionCache(GetCurrentProcess(), target, sizeof(kRenderStub5));
    done = true;
    LogFmt("render-stub: TacticalClass::Render(0x6D3D10) -> ret 12 (战术视图绘制已跳过)");
    FlushLog();
}
static bool g_headlessApplied = false;

// 无画面：隐藏游戏主窗口（窗口类名 = AppMutex GUID 字符串），后续每帧保持"聚焦"，
// 避免游戏因失焦而暂停；窗口本身保留（DDraw/输入仍需要它）。
void ApplyHeadless()
{
    if (g_headlessApplied)
        return;
    // 多实例下窗口类名相同，必须按"进程号 + 顶层窗口"挑选，绝不能只按类名找（会隐藏别的实例）
    struct Ctx { DWORD pid; HWND best; };
    Ctx ctx{ GetCurrentProcessId(), nullptr };
    EnumWindows([](HWND hwnd, LPARAM lp) -> BOOL {
        Ctx* c = reinterpret_cast<Ctx*>(lp);
        DWORD pid = 0;
        GetWindowThreadProcessId(hwnd, &pid);
        if (pid == c->pid && GetWindow(hwnd, GW_OWNER) == nullptr && IsWindowVisible(hwnd)) {
            c->best = hwnd;
            return FALSE;   // 找到即停
        }
        return TRUE;
    }, reinterpret_cast<LPARAM>(&ctx));

    if (!ctx.best) {
        // 没有可见窗口 = 窗口已经被清扫线程藏好了（常态）。这里不能再刷日志——
        // 之前每帧一条，几十秒就把日志缓冲冲爆、把关键结论挤掉。
        g_headlessApplied = true;
        return;
    }
    ShowWindow(ctx.best, SW_HIDE);
    LogFmt("headless: own window hidden (hwnd=0x%08X)", (unsigned)(uintptr_t)ctx.best);
    g_headlessApplied = true;
    FlushLog();
}

// 类型目录落盘（hash kind name），供训练侧做 hash<->名称 对照
void WriteCatalogFile()
{
    char path[MAX_PATH]{};
    if (!GetModuleFileNameA(nullptr, path, MAX_PATH))
        return;
    for (int i = (int)lstrlenA(path) - 1; i >= 0; --i) {
        if (path[i] == 92) { path[i + 1] = 0; break; }
    }
    lstrcatA(path, "yr_catalog.txt");
    HANDLE h = CreateFileA(path, GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE)
        return;
    char line[256];
    auto dump = [&](auto& arr, long kind) {
        for (auto const& pT : arr) {
            if (!pT)
                continue;
            int n = _snprintf_s(line, sizeof(line), _TRUNCATE, "%ld %ld %s\r\n", (long)Fnv1a(pT->Name), kind, pT->Name);
            if (n > 0) {
                DWORD w = 0;
                WriteFile(h, line, (DWORD)n, &w, nullptr);
            }
        }
    };
    dump(BuildingTypeClass::Array, 1);
    dump(UnitTypeClass::Array, 2);
    dump(InfantryTypeClass::Array, 3);
    dump(AircraftTypeClass::Array, 4);
    dump(SuperWeaponTypeClass::Array, 5);   // v7：超武类型（读侧把 super.type_hash 解析成名字）
    CloseHandle(h);
}

// 只在帧边界调用：写完 seq 为偶数，读侧用 seqlock 模式取一致快照
// ---- 地形区写入（v6）------------------------------------------------------------------
// 每 ObsTerrainPeriod 帧扫一遍全图（换图/换局/强制时立即全写）：
//   ① 整图读进 scratch（不碰共享内存）② 与上次写入 diff ③ 只写变化的格 + 变化环 + 可破坏物 HP
static void RefreshTerrDicts(ObsBlock* o)
{
    long ovN = 0;
    int const ovCount = OverlayTypeClass::Array.Count;
    for (int i = 0; i < ovCount && i < (int)kObsTerrDictCap; ++i) {
        OverlayTypeClass* const pO = OverlayTypeClass::Array.GetItem(i);
        if (!pO)
            continue;
        ObsTerrDictEntry& d = o->terrOverlay[i];
        d.hash = (unsigned long)Fnv1a(pO->Name);
        long f = 0;
        if (pO->Wall)        f |= kOvFlag_Wall;
        if (pO->IsARock)     f |= kOvFlag_Rock;
        if (pO->IsRubble)    f |= kOvFlag_Rubble;
        if (pO->Tiberium)    f |= kOvFlag_Tiberium;
        if (pO->Crate)       f |= kOvFlag_Crate;
        if (pO->Explodes)    f |= kOvFlag_Explodes;
        if (pO->ChainReaction) f |= kOvFlag_Chain;
        if (pO->Overrides)   f |= kOvFlag_Overrides;
        d.flags = f;
        d.strength = pO->Strength;
        lstrcpynA(d.name, pO->Name, (int)sizeof(d.name));
        ovN = i + 1;
    }
    o->terr_overlay_count = ovN;
    long teN = 0;
    for (int i = 0; i < TerrainTypeClass::Array.Count; ++i) {
        TerrainTypeClass* const pT = TerrainTypeClass::Array.GetItem(i);
        if (!pT)
            continue;
        int const slot = pT->ArrayIndex;
        if (slot < 0 || slot >= (int)kObsTerrDictCap)
            continue;
        ObsTerrDictEntry& d = o->terrTerrain[slot];
        d.hash = (unsigned long)Fnv1a(pT->Name);
        long f = 0;
        if (pT->IsFlammable)     f |= kTeFlag_Flammable;
        if (pT->WaterBound)      f |= kTeFlag_Water;
        if (pT->SpawnsTiberium)  f |= kTeFlag_Tiberium;
        if (pT->IsVeinhole)      f |= kTeFlag_Veinhole;
        if (pT->IsAnimated)      f |= kTeFlag_Animated;
        d.flags = f;
        d.strength = pT->Strength;
        lstrcpynA(d.name, pT->Name, (int)sizeof(d.name));
        if (slot + 1 > teN)
            teN = slot + 1;
    }
    o->terr_terrain_count = teN;
}

static void WriteTerrain(bool force)
{
    if (!g_obs || !g_obsTerrain)
        return;
    RectangleStruct const& r = MapClass::Instance.MapRect;
    int const w = r.Width, h = r.Height;
    if (w <= 0 || h <= 0)
        return;
    long const frame = g_ctrl ? g_ctrl->currentFrame : 0;
    long const matchId = g_ctrl ? g_ctrl->matchId : 0;
    long const cells = (long)w * (long)h;
    long const cap = (cells <= kObsTerrMax) ? cells : kObsTerrMax;
    bool const mapChanged = (matchId != g_terrPrevMatch) || (cells != g_terrPrevCells);
    if (!force && !mapChanged) {
        int const period = (g_obsTerrainPeriod > 0) ? g_obsTerrainPeriod : 1;
        if (period > 1 && (frame % period) != 0)
            return;
    }

    static ObsTerrHpEntry hpScratch[kObsTerrHpCap];
    long hpN = 0;
    for (long i = 0; i < cap; ++i) {
        CellStruct cs{ (short)(r.X + (i % w)), (short)(r.Y + (i / w)) };
        CellClass* const pC = MapClass::Instance.TryGetCellAt(cs);
        unsigned int packed = 0;
        if (pC) {
            packed |= ((unsigned int)pC->LandType) & kCellLandMask;
            int const oi = pC->OverlayTypeIndex;
            if (oi >= 0 && oi < (int)kObsTerrDictCap) {
                packed |= kCellHasOv | ((unsigned int)oi << kCellOvShift);
                OverlayTypeClass* const pO = OverlayTypeClass::Array.GetItem(oi);
                if (pO) {
                    if (pO->Wall)    packed |= kCellWall;
                    if (pO->IsARock) packed |= kCellRock;
                    if (pO->Crate)   packed |= kCellCrate;
                }
            }
            TerrainClass* const pTer = pC->GetTerrain(false);
            if (pTer) {
                TerrainTypeClass* const pTT = pTer->Type;
                int const ti = pTT ? pTT->ArrayIndex : -1;
                if (ti >= 0 && ti < (int)kObsTerrDictCap) {
                    packed |= kCellHasTe | ((unsigned int)ti << kCellTeShift);
                    if (hpN < kObsTerrHpCap && pTer->Health > 0) {
                        hpScratch[hpN].cell = i;
                        hpScratch[hpN].hp = pTer->Health;
                        ++hpN;
                    }
                }
            }
            if (pC->ContainsBridge())
                packed |= kCellBridge;
            if (pC->IsShrouded())
                packed |= kCellShrouded;
            for (ObjectClass* pObj = pC->FirstObject; pObj; pObj = pObj->NextObject) {
                switch (pObj->WhatAmI()) {
                case AbstractType::Building: packed |= kCellBuilding; break;
                case AbstractType::Unit:     packed |= kCellUnit; break;
                case AbstractType::Infantry: packed |= kCellInfantry; break;
                case AbstractType::Aircraft: packed |= kCellAircraft; break;
                default: break;
                }
            }
        }
        g_terrCur[i] = packed;
    }

    static ObsTerrChange chScratch[kObsTerrChangeCap];
    long changed = 0;
    for (long i = 0; i < cap; ++i) {
        if (!force && !mapChanged && g_terrCur[i] == g_terrPrev[i])
            continue;
        if (changed < kObsTerrChangeCap) {
            chScratch[changed].frame = frame;
            chScratch[changed].cell = i;
            chScratch[changed].old_packed = (force || mapChanged) ? 0u : g_terrPrev[i];
            chScratch[changed].new_packed = g_terrCur[i];
        }
        ++changed;
    }
    if (!force && !mapChanged && changed == 0) {
        g_obs->terr_scan_frame = frame;   // 心跳：扫过但无变化（不动 terr_seq，读侧无需重读）
        return;
    }
    bool const fullWrite = force || mapChanged || (changed > kObsTerrChangeCap);

    g_obs->terr_seq += 1;                          // 奇 = 写入中
    if (fullWrite) {
        g_obs->terr_match_id = matchId;
        g_obs->terr_width = w;
        g_obs->terr_height = h;
        g_obs->terr_origin_x = r.X;
        g_obs->terr_origin_y = r.Y;
        g_obs->terr_cells = cap;
        g_obs->terr_truncated = (cells > kObsTerrMax) ? 1 : 0;
        RefreshTerrDicts(g_obs);
        memcpy(g_obs->terrCells, g_terrCur, (size_t)cap * sizeof(unsigned int));
        g_terrChangeWrite = 0;
        g_obs->terr_change_write = 0;
    } else {
        for (long i = 0; i < changed; ++i) {
            long const c = chScratch[i].cell;
            g_obs->terrCells[c] = g_terrCur[c];
            g_obs->terrChanges[g_terrChangeWrite % kObsTerrChangeCap] = chScratch[i];
            ++g_terrChangeWrite;
        }
        g_obs->terr_change_write = g_terrChangeWrite;
    }
    g_obs->terr_hp_count = hpN;
    for (long i = 0; i < hpN; ++i)
        g_obs->terrHp[i] = hpScratch[i];
    g_obs->terr_frame = frame;
    g_obs->terr_scan_frame = frame;
    g_obs->terr_seq += 1;                          // 偶 = 稳定
    memcpy(g_terrPrev, g_terrCur, (size_t)cap * sizeof(unsigned int));
    g_terrPrevCells = cells;
    g_terrPrevMatch = matchId;
    if (fullWrite)
        LogFmt("terrain(v6): %dx%d cells=%ld truncated=%ld overlayKinds=%ld terrainKinds=%ld hp=%ld",
               w, h, cap, g_obs->terr_truncated, g_obs->terr_overlay_count, g_obs->terr_terrain_count, hpN);
    else
        LogFmt("terrain(v6): %ld cell(s) changed at frame %ld (hp=%ld)", changed, frame, hpN);
    FlushLog();
}

// ---- 生产 / 支援技能写入（v7）----------------------------------------------------------
static long ProdKindOf(AbstractType what)
{
    switch (what) {
    case AbstractType::Building: return 1;
    case AbstractType::Unit:     return 2;
    case AbstractType::Infantry: return 3;
    case AbstractType::Aircraft: return 4;
    default: return 0;
    }
}

// 自建工厂登记表：ctrl produce 拿到的 FactoryClass 指针（引擎后续会不会清 building->Factory 不可靠，
// 我们自己留着指针，每帧读进度/队列，生产表就不会因为引擎字段变化而丢数据）。
static const int kOwnFactoryCap = 64;
static FactoryClass* g_ownFactory[kOwnFactoryCap] = {nullptr};
static long g_ownFactoryHouse[kOwnFactoryCap] = {0};
static long g_ownFactoryType[kOwnFactoryCap] = {0};
static long g_ownFactoryFrame[kOwnFactoryCap] = {0};

static void RegisterOwnFactory(FactoryClass* pF, long house, long typeHash, long frame)
{
    if (!pF)
        return;
    for (int i = 0; i < kOwnFactoryCap; ++i)
        if (g_ownFactory[i] == pF) { g_ownFactoryType[i] = typeHash; g_ownFactoryFrame[i] = frame; return; }
    for (int i = 0; i < kOwnFactoryCap; ++i)
        if (!g_ownFactory[i]) {
            g_ownFactory[i] = pF;
            g_ownFactoryHouse[i] = house;
            g_ownFactoryType[i] = typeHash;
            g_ownFactoryFrame[i] = frame;
            LogFmt("reg-factory: slot=%d p=%08X house=%ld hash=%ld frame=%ld", i, (unsigned)(uintptr_t)pF, house, typeHash, frame);
            FlushLog();
            return;
        }
}

static void WriteProdSupers()
{
    if (!g_obs || !g_obsProduction || !g_obs->in_match)
        return;
    HouseClass* const me = HouseClass::CurrentPlayer;
    long const meIdx = me ? (long)me->ArrayIndex : -1;
    long pn = 0;
    static FactoryClass* seen[kObsProdCap];
    for (long k = 0; k < kObsProdCap; ++k)
        seen[k] = nullptr;

    // 生产来源：① 逐房建筑上的 Factory（含 ctrl produce 自建的）② 逐房 Primary_For*（引擎自己认的
    // 生产主工厂）。两来源按指针去重；FactoryClass::Array 在实测里不含活工厂（Count 恒 0），不用它。
    auto addFactory = [&](FactoryClass* pF, HouseClass* pHouse) {
        if (!pF || !pHouse || pn >= kObsProdCap)
            return;
        for (long k = 0; k < pn; ++k)
            if (seen[k] == pF)
                return;
        TechnoClass* const pObj = pF->Object;
        TechnoTypeClass* pType = nullptr;
        long kind = 0;
        if (pObj) {
            kind = ProdKindOf(pObj->WhatAmI());
            pType = static_cast<TechnoTypeClass*>(pObj->GetType());
        } else if (pF->QueuedObjects.Count > 0) {
            TechnoTypeClass* const pQ = pF->QueuedObjects.GetItem(0);
            if (pQ) {
                pType = pQ;
                kind = ProdKindOf(pQ->WhatAmI());
            }
        }
        long const qn = pF->QueuedObjects.Count;
        if (!pType && qn <= 0)
            return;                              // 空工厂不上报
        seen[pn] = pF;
        ObsProdEntry& e = g_obs->prod[pn];
        e.house = (long)pHouse->ArrayIndex;
        e.kind = kind;
        e.type_hash = pType ? (long)Fnv1a(pType->Name) : 0;
        e.progress_x1000 = pObj ? (long)((double)pF->GetProgress() * 1000.0 / 54.0) : 0;
        e.queued = qn;
        long f = 0;
        if (pF->IsSuspended)   f |= kObsProdFlag_Suspended;
        if (e.house == meIdx)  f |= kObsProdFlag_Mine;
        e.flags = f;
        ++pn;
    };

    for (int h = 0; h < HouseClass::Array.Count; ++h) {
        HouseClass* const pHouse = HouseClass::Array.GetItem(h);
        if (!pHouse)
            continue;
        for (auto const& pBld : pHouse->Buildings) {
            if (pBld)
                addFactory(pBld->Factory, pHouse);
        }
        addFactory(pHouse->Primary_ForBuildings, pHouse);
        addFactory(pHouse->Primary_ForVehicles,  pHouse);
        addFactory(pHouse->Primary_ForInfantry,  pHouse);
        addFactory(pHouse->Primary_ForAircraft,  pHouse);
        addFactory(pHouse->Primary_ForShips,     pHouse);
        addFactory(pHouse->Primary_ForDefenses,  pHouse);
    }
    // 来源③：我们自建的工厂（指针自己留着，不依赖 building->Factory 是否被引擎保留）
    for (int i = 0; i < kOwnFactoryCap; ++i) {
        if (!g_ownFactory[i])
            continue;
        HouseClass* const pHouse = (g_ownFactoryHouse[i] >= 0 && g_ownFactoryHouse[i] < HouseClass::Array.Count)
                                       ? HouseClass::Array.GetItem((int)g_ownFactoryHouse[i]) : me;
        addFactory(g_ownFactory[i], pHouse);
    }
    {   // 诊断（ObsProdDebug=1 时每 300 帧一行）
        static long lastProdLog = -1000;
        long const f = g_ctrl ? g_ctrl->currentFrame : 0;
        if (g_obsProdDebug && f - lastProdLog >= 300) {
            lastProdLog = f;
            long bldTotal = 0, withFactory = 0, objs = 0, queued = 0, prim = 0;
            for (int h = 0; h < HouseClass::Array.Count; ++h) {
                HouseClass* const hp = HouseClass::Array.GetItem(h);
                if (!hp)
                    continue;
                for (auto const& pb : hp->Buildings) {
                    ++bldTotal;
                    if (pb && pb->Factory) { ++withFactory; if (pb->Factory->Object) ++objs; queued += pb->Factory->QueuedObjects.Count; }
                }
                if (hp->Primary_ForBuildings) ++prim;
                if (hp->Primary_ForVehicles) ++prim;
                if (hp->Primary_ForInfantry) ++prim;
            }
            long own = 0; for (int q = 0; q < kOwnFactoryCap; ++q) if (g_ownFactory[q]) ++own;
            LogFmt("prod-scan: frame=%ld bldTotal=%ld withFactory=%ld objects=%ld queued=%ld primaries=%ld own=%ld prod=%ld",
                   f, bldTotal, withFactory, objs, queued, prim, own, pn);
            FlushLog();
        }
    }
    g_obs->prod_count = pn;
    g_obs->prod_cap = kObsProdCap;
    long sn = 0;
    // 枚举顺序：本机玩家优先，再其它房。MO 上实测 house 0 一家就有 ≥128 条超武（正好吃满上限），
    // 顺序枚举会把"我们自己的超武"整段挤出表外——训练侧最关心的恰恰是那部分。
    int order[32];
    int on = 0;
    if (meIdx >= 0 && meIdx < HouseClass::Array.Count && on < 32)
        order[on++] = (int)meIdx;
    for (int h = 0; h < HouseClass::Array.Count && on < 32; ++h) {
        if (h != meIdx)
            order[on++] = h;
    }
    for (int oi = 0; oi < on && sn < kObsSuperCap; ++oi) {
        int const h = order[oi];
        HouseClass* const pH = HouseClass::Array.GetItem(h);
        if (!pH)
            continue;
        for (int i = 0; i < pH->Supers.Count && sn < kObsSuperCap; ++i) {
            SuperClass* const pS = pH->Supers.GetItem(i);
            if (!pS || !pS->Type)
                continue;
            ObsSuperEntry& e = g_obs->supers[sn++];
            e.house = (long)pH->ArrayIndex;
            e.type_hash = (long)Fnv1a(pS->Type->Name);
            e.ready = pS->IsReady ? 1 : 0;
            e.charge_left = pS->RechargeTimer.GetTimeLeft();
            e.recharge_time = pS->Type->RechargeTime;
            long f = 0;
            if (pS->IsPresent)   f |= kObsSuperFlag_Present;
            if (pS->IsSuspended) f |= kObsSuperFlag_Suspended;
            if (pS->IsOneTime)   f |= kObsSuperFlag_OneTime;
            if (pS->Type->IsPowered) f |= kObsSuperFlag_Powered;
            e.flags = f;
        }
    }
    {   // 诊断：每 300 帧打一次生产表来源计数（排查「表为空」）
        static long lastProdLog = -1000;
        long const f = g_ctrl ? g_ctrl->currentFrame : 0;
        if (f - lastProdLog >= 300) {
            lastProdLog = f;
            long bldTotal = 0, withFactory = 0, objs = 0, queued = 0;
            for (int h = 0; h < HouseClass::Array.Count; ++h) {
                HouseClass* const hp = HouseClass::Array.GetItem(h);
                if (!hp)
                    continue;
                for (auto const& pb : hp->Buildings) {
                    ++bldTotal;
                    if (!pb)
                        continue;
                    if (pb->Factory) {
                        ++withFactory;
                        if (pb->Factory->Object) ++objs;
                        queued += pb->Factory->QueuedObjects.Count;
                    }
                }
            }
        }
    }
    g_obs->prod_count = pn;
    g_obs->prod_cap = kObsProdCap;
    g_obs->super_count = sn;
    g_obs->super_cap = kObsSuperCap;
}

// ---- 建筑放置查询（v8）-----------------------------------------------------------------
// 需求：训练侧要"这格能不能放这个建筑"的**原生裁定**，而不是让模型自己猜（地基/地形/邻近/占位…）。
// 做法：逐格调用引擎自己的 BuildingTypeClass::CanPlaceHere(0x464AC0)——与 `place` 命令、侧栏放置
//       幽灵用的是同一个函数——把 1 B/格的结果写进 obs 的 place 段。
// 为什么不是一次算完：满图 512×512 = 262,144 格，逐格调用一帧做完会掉帧；这里**增量扫描**：
//       每帧评估 PlaceScanPerFrame 格，place_state 1=扫描中 / 2=完成；换局换图立即作废。
struct PlaceQuery
{
    BuildingTypeClass* type = nullptr;
    HouseClass*        house = nullptr;
    long houseIdx = -1;
    long typeHash = 0;
    long total = 0, scanned = 0, ok = 0;
    long reqLo = 0, reqHi = 0;
    long w = 0, h = 0, ox = 0, oy = 0;
    bool truncated = false;
    bool active = false;
    DWORD startTick = 0;
};
static PlaceQuery g_place;
static long g_placeDone = 0;      // 完成过的查询数（诊断）
static long g_placeLastMs = 0;    // 上一次查询总耗时（ms，诊断）

static void PlaceReset(char const* why)
{
    g_place = PlaceQuery{};
    if (g_obs) {
        g_obs->place_state = 0;
        g_obs->place_match_id = 0;
        g_obs->place_type_hash = 0;
        g_obs->place_house = -1;
        g_obs->place_total = 0;
        g_obs->place_scanned = 0;
        g_obs->place_ok = 0;
    }
    LogFmt("canplace: reset (%s)", why);
}

static void PlaceAbort(long errCode, char const* why)
{
    g_place.active = false;
    if (g_obs) {
        g_obs->place_state = errCode;
        g_obs->place_scanned = g_place.scanned;
        g_obs->place_ok = g_place.ok;
    }
    LogFmt("canplace: abort state=%ld (%s)", errCode, why);
    FlushLog();
}

static bool PlaceStart(BuildingTypeClass* pType, HouseClass* pHouse, long reqLo, long reqHi)
{
    if (!g_obs || !g_placeScan)
        return false;
    RectangleStruct const& r = MapClass::Instance.MapRect;
    int const w = r.Width, h = r.Height;
    if (w <= 0 || h <= 0) {
        PlaceAbort(-30, "map rect invalid");
        return false;
    }
    long const cells = (long)w * (long)h;
    g_place.type = pType;
    g_place.house = pHouse;
    g_place.houseIdx = (long)pHouse->ArrayIndex;
    g_place.typeHash = (long)Fnv1a(pType->Name);
    g_place.w = w; g_place.h = h; g_place.ox = r.X; g_place.oy = r.Y;
    g_place.total = (cells <= kObsPlaceMax) ? cells : kObsPlaceMax;
    g_place.truncated = (cells > kObsPlaceMax);
    g_place.scanned = 0;
    g_place.ok = 0;
    g_place.reqLo = reqLo;
    g_place.reqHi = reqHi;
    g_place.startTick = GetTickCount();
    g_place.active = true;

    memset(g_obs->place_mask, 0, sizeof(g_obs->place_mask));   // 旧结果立即失效，避免被当新结果读
    g_obs->place_frame = g_ctrl ? g_ctrl->currentFrame : 0;
    g_obs->place_match_id = g_ctrl ? g_ctrl->matchId : 0;
    g_obs->place_type_hash = g_place.typeHash;
    g_obs->place_house = g_place.houseIdx;
    g_obs->place_state = 1;               // 扫描中
    g_obs->place_total = g_place.total;
    g_obs->place_scanned = 0;
    g_obs->place_ok = 0;
    g_obs->place_width = w;
    g_obs->place_height = h;
    g_obs->place_origin_x = r.X;
    g_obs->place_origin_y = r.Y;
    g_obs->place_req_lo = reqLo;
    g_obs->place_req_hi = reqHi;
    g_obs->place_flags = g_place.truncated ? 1 : 0;
    long const per = (g_placePerFrame > 0) ? g_placePerFrame : 4096;
    LogFmt("canplace: start type='%s' hash=%ld house=%ld grid=%dx%d cells=%ld truncated=%d frames~%ld",
           pType->Name, g_place.typeHash, g_place.houseIdx, w, h, g_place.total,
           g_place.truncated ? 1 : 0, (g_place.total + per - 1) / per);
    FlushLog();
    return true;
}

// 帧边界推进（在 WriteObs 的主 seqlock 窗口内调用；place 段有自己的 place_seq）
static void PlaceTick()
{
    if (!g_place.active || !g_obs)
        return;
    if (!g_place.type || !g_place.house) {
        PlaceAbort(-22, "type/house gone");
        return;
    }
    RectangleStruct const& r = MapClass::Instance.MapRect;
    if (r.Width != g_place.w || r.Height != g_place.h || r.X != g_place.ox || r.Y != g_place.oy) {
        PlaceAbort(-31, "map changed during scan");
        return;
    }
    long const batch = (g_placePerFrame > 0) ? g_placePerFrame : 4096;
    g_obs->place_seq += 1;                  // 奇：本批写入中
    for (long k = 0; k < batch && g_place.scanned < g_place.total; ++k) {
        long const i = g_place.scanned;
        CellStruct cs{ (short)(g_place.ox + (i % g_place.w)), (short)(g_place.oy + (i / g_place.w)) };
        bool const can = g_place.type->CanPlaceHere(&cs, g_place.house);
        g_obs->place_mask[i] = can ? 1 : 0;
        if (can)
            ++g_place.ok;
        ++g_place.scanned;
    }
    bool const done = (g_place.scanned >= g_place.total);
    g_obs->place_frame = g_ctrl ? g_ctrl->currentFrame : 0;
    g_obs->place_state = done ? 2 : 1;
    g_obs->place_scanned = g_place.scanned;
    g_obs->place_ok = g_place.ok;
    g_obs->place_seq += 1;                  // 偶：本批可读
    if (done) {
        g_place.active = false;
        g_placeLastMs = (long)(GetTickCount() - g_place.startTick);
        ++g_placeDone;
        LogFmt("canplace: done type='%s' house=%ld cells=%ld ok=%ld took=%ldms",
               g_place.type->Name, g_place.houseIdx, g_place.scanned, g_place.ok, g_placeLastMs);
        FlushLog();
    }
}

// ---- 局身份：一处记账（开局路径 / StartScenario 钩子 / 观测兜底都走这里）--------------------
static void IdemReset();   // 定义在后面；新局要清空幂等环

// 场景键：识别"同一进程内换了局/换了图"。要求地图与房屋都就绪，避免载入中途误判为对局。
static long ScenarioKey()
{
    ScenarioClass* sc = ScenarioClass::Instance;
    if (!sc || HouseClass::Array.Count <= 0)
        return 0;   // 房屋没建起来 = 还没进局（也用于识别"回到菜单"）
    // 场景名来源可能不止一处：ScenarioClass::FileName（地图文件名）→ Game::ScenarioName（开局写的）
    char const* nm = sc->FileName[0] ? sc->FileName : nullptr;
    if (!nm) {
        char* gn = *reinterpret_cast<char**>(0xA8B8E0u);
        if (gn && gn[0]) nm = gn;
    }
    // 注意：UniqueID 看着像"每局盐"，实测**局内会变**（不是稳定标识），绝不能进键。
    // 另外 width/height 在 spawn 生成图上实测是 -1（无效值），只在其为正时参与。
    unsigned int h = nm ? Fnv1a(nm) : 0x811C9DC5u;
    if (sc->Width > 0 && sc->Height > 0)
        h ^= (unsigned int)(sc->Width * 131 + sc->Height) * 3266489917u;
    h ^= (unsigned int)(HouseClass::Array.Count + 1) * 668265263u;
    h &= 0x7FFFFFFFu;
    return h ? (long)h : 1;
}

static void BeginMatch(char const* why)
{
    if (!g_ctrl)
        return;
    ScenarioClass* sc = ScenarioClass::Instance;
    long const frame = *reinterpret_cast<volatile long*>(0xA8ED84u);
    unsigned long m = GetTickCount() ^ (unsigned long)GetCurrentProcessId() ^ (unsigned long)(frame << 7);
    m = m * 2654435761u + 12345u;
    g_ctrl->matchId = (long)(m & 0x7FFFFFFF);
    g_ctrl->seed = Game::Seed;
    g_ctrl->startFrame = frame;
    g_ctrl->inMatch = 1;
    // 新局开始：命令环与幂等环清零（共享内存跨进程存活，旧命令绝不能在新局里重放）
    g_ctrl->cmd_write = 0;
    g_ctrl->cmd_done = 0;
    g_ctrl->cmd_err = 0;
    memset(g_ctrl->legacy, 0, sizeof(g_ctrl->legacy));
    memset(g_ctrl->slots, 0, sizeof(g_ctrl->slots));
    g_ctrl->last_status = 0;
    g_ctrl->idempotent_hits = 0;
    IdemReset();
    g_terrPrevMatch = -1;   // 换局：强制地形区全写（含类型字典刷新）
    g_terrPrevCells = 0;
    g_terrChangeWrite = 0;
    g_scenPending = 0;
    PlaceReset("new match");   // v8：换局作废上一次放置查询结果
    ++g_matchBegin;
    LogFmt("match: begin #%ld via %s frame=%ld id=%ld seed=%ld scen='%.64s' uniq=%d dims=%dx%d houses=%d",
           g_matchBegin, why, frame, g_ctrl->matchId, g_ctrl->seed,
           sc ? sc->FileName : "", sc ? sc->UniqueID : 0,
           sc ? sc->Width : 0, sc ? sc->Height : 0, HouseClass::Array.Count);
    FlushLog();
}

void WriteObs()
{
    if (!g_obs)
        return;
    g_obs->seq += 1;                         // 变奇：开始写（seqlock：奇 = 写入中，偶 = 稳定）

    // 局身份检测（v7.1）：MO/Ares 下我们的开局调用点补丁不生效，但引擎自己的 StartScenario
    // 一定会跑；这里每帧核对"场景键"，变了就提交一局新身份（obs 的 in_match/match_id 与
    // ProcessCommands 的门同源，所以命令通道在 MO 上同样恢复）
    if (g_ctrl && g_matchDetect) {
        static long lastSeen = 0;
        if (g_scenStartSeen != lastSeen) {
            lastSeen = g_scenStartSeen;
            LogFmt("match: StartScenario entered #%ld (hook=%ld)", g_scenStartSeen, g_matchScenHook);
        }
        long const key = ScenarioKey();
        if (g_matchDetect >= 2) {   // MatchDetect=2：诊断模式（键变化/键为 0 时记一行）
            static long dbgN = 0;
            static long dbgLastKey = -1;
            if (key != dbgLastKey || (key == 0 && (dbgN % 240) == 0)) {
                dbgLastKey = key;
                ScenarioClass* dsc = ScenarioClass::Instance;
                LogFmt("match: probe key=%ld sc=%08X file='%.40s' name='%S' dims=%dx%d uniq=%d houses=%d pending=%ld inMatch=%ld",
                       key, (unsigned)(uintptr_t)dsc, dsc ? dsc->FileName : "(null)",
                       dsc ? dsc->Name : L"(null)", dsc ? dsc->Width : 0, dsc ? dsc->Height : 0,
                       dsc ? dsc->UniqueID : 0, HouseClass::Array.Count, g_scenPending, g_ctrl->inMatch);
                FlushLog();
            }
            ++dbgN;
        }
        if (key != g_scenKey) {
            bool const wasLive = (g_scenKey != 0);
            g_scenKey = key;
            if (key)
                BeginMatch(g_scenPending ? "scenario-start" : "scenario-observed");
            else {
                g_ctrl->inMatch = 0;
                g_scenPending = 0;
                LogFmt("match: left scenario (wasLive=%d)", wasLive ? 1 : 0);
                FlushLog();
            }
        }
        else if (key && g_scenPending) {
            BeginMatch("scenario-start-same-key");   // 同图重开：StartScenario 又跑了一次
        }
    }

    g_obs->frame = *reinterpret_cast<volatile long*>(0xA8ED84u);
    g_obs->match_id = g_ctrl ? g_ctrl->matchId : 0;
    g_obs->seed = Game::Seed;
    g_obs->in_match = g_ctrl ? g_ctrl->inMatch : 0;
    HouseClass* me = HouseClass::CurrentPlayer;
    if (me) {
        g_obs->player_index = me->ArrayIndex;
        g_obs->money = me->Balance;
        g_obs->power_output = me->PowerOutput;
        g_obs->power_drain = me->PowerDrain;
        g_obs->owned_units = me->OwnedUnits;
        g_obs->owned_buildings = me->OwnedBuildings;
        g_obs->owned_infantry = me->OwnedInfantry;
        g_obs->owned_aircraft = me->OwnedAircraft;
        g_obs->owned_navy = me->OwnedNavy;
        g_obs->defeated = me->Defeated ? 1 : 0;
    }
    g_obs->houses = HouseClass::Array.Count;

    {   // 诊断：工厂对象数量变化（用于判断原版在什么时机创建 FactoryClass）
        static long lastFC = -1;
        long const fc = FactoryClass::Array.Count;
        if (fc != lastFC) {
            lastFC = fc;
            int plants = 0;
            for (int i = 0; i < HouseClass::Array.Count; ++i) {
                HouseClass* h = HouseClass::Array.GetItem(i);
                if (h) plants += h->FactoryPlants.Count;
            }
            LogFmt("factories: array=%ld plants_total=%d houses=%d", fc, plants, HouseClass::Array.Count);
            FlushLog();
        }
    }

    if (g_dumpScenario || g_dumpTerrain) {
        static bool dumped = false;
        // 注意：MO 上我们的开局钩子不触发（开局走 cncnet5 的 spawn shim），所以按帧号判断
        if (!dumped && g_ctrl && g_ctrl->currentFrame > 60) {
            dumped = true;
            if (g_dumpTerrain) DumpTerrainProbe();
            if (g_dumpScenario) DumpScenarioStructure();
            if (g_dumpScenario >= 2) DumpTriggers();
        }
    }

    if (g_headless) {
        ApplyHeadless();
        Game::IsFocused = true;      // 无画面时强制保持聚焦，防止失焦暂停
    }
    if (g_skipRender)
        InstallRenderStub();

    // 战役速度强制：GameOptionsClass::GameSpeed 是主循环取用的速度字段（0xA8EB60，偏移 0）。
    // 战役路径会在开局把它写成固定档，且只在开局写一次——所以这里每帧校正，写入即生效。
    if (g_forceGameSpeed >= 0) {
        volatile int* spd = reinterpret_cast<volatile int*>(0xA8EB60u);
        const int cur = *spd;
        if (cur != g_forceGameSpeed) {
            ++g_forceSpeedWrites;
            // 前几次记录"被别人改成了什么"——这就是战役钉档行为的直接证据
            if (g_forceSpeedWrites <= 4)
                LogFmt("speed: GameSpeed was %d -> forced %d (write #%u)", cur, g_forceGameSpeed, g_forceSpeedWrites);
            *spd = g_forceGameSpeed;
        }
    }

    // 多受控玩家：把非被动房的前 HumanHouses 个设为人类控制并关掉其战略 AI。
    // 开局后前若干帧反复执行（房屋创建有延迟），幂等。
    if (g_ctrl && g_ctrl->inMatch && g_humanHouses > 1
        && (g_ctrl->currentFrame - g_ctrl->startFrame) < 240) {
        int seen = 0;
        for (int i = 0; i < HouseClass::Array.Count && seen < g_humanHouses; ++i) {
            HouseClass* h = HouseClass::Array.GetItem(i);
            if (!h || !h->Type || h->Type->MultiplayPassive)
                continue;
            if (!h->IsHumanPlayer) {
                h->IsHumanPlayer = true;
                h->AITriggersActive = false;
                LogFmt("multi: house %d (%s) -> human control", h->ArrayIndex, h->Type->Name);
                FlushLog();
            }
            ++seen;
        }
    }

    // 逐房经济快照
    int hn = 0;
    for (int i = 0; i < HouseClass::Array.Count && hn < 8; ++i) {
        HouseClass* h = HouseClass::Array.GetItem(i);
        if (!h)
            continue;
        ObsHouse& o = g_obs->obs_houses[hn];
        o.index = h->ArrayIndex;
        o.is_human = h->IsHumanPlayer ? 1 : 0;
        o.money = h->Balance;
        bool const visible = (!g_obsFilter) || (h == HouseClass::CurrentPlayer);
        o.money = visible ? h->Balance : -1;          // -1 = 未知（不泄露敌方私有经济）
        o.power_output = visible ? h->PowerOutput : -1;
        o.power_drain = visible ? h->PowerDrain : -1;
        o.units = visible ? h->OwnedUnits : -1;
        o.buildings = visible ? h->OwnedBuildings : -1;
        o.infantry = visible ? h->OwnedInfantry : -1;
        o.aircraft = visible ? h->OwnedAircraft : -1;
        o.defeated = h->Defeated ? 1 : 0;             // 胜负是公开信息
        ++hn;
    }
    g_obs->obs_house_count = hn;

    // 实体表：帧边界重建（局身份变化时清空，保证旧 id 失效）
    if (g_obs->match_id != g_entMatchId) {
        ResetEntityTable();
        g_entMatchId = g_obs->match_id;
        // 类型目录（catalog）：每局一次，同时把 hash<->名称 写进日志供训练侧对照
        int tn = 0;
        LogFmt("catalog: begin");
        auto addTypes = [&](auto& arr, long kind) {
            for (auto const& pT : arr) {
                if (!pT || tn >= kObsTypeCap)
                    continue;
                ObsTypeEntry& te = g_obs->types[tn];
                long const h = (long)Fnv1a(pT->Name);
                te.hash = h;
                te.kind = kind;
                te.sight = (long)pT->Sight;
                te.ammo = (long)pT->Ammo;
                te.passengers = (long)pT->Passengers;
                long flags = 0;
                if (pT->DeploysInto) flags |= kObsTypeFlag_Deployable;
                if (pT->Passengers > 0) flags |= kObsTypeFlag_Transport;
                // 该 lambda 对所有类型数组实例化，只有 kind==3（步兵）时才会走到这次解读；
                // 用 reinterpret_cast 绕过「泛型 lambda 里无法按实参类型 static_cast」的限制。
                if (kind == 3 && reinterpret_cast<InfantryTypeClass const*>(pT)->Engineer) flags |= kObsTypeFlag_Engineer;
                te.flags = flags;
                lstrcpynA(te.name, pT->Name, (int)sizeof(te.name));
                ++tn;
                LogFmt("catalog: %ld %ld %s", h, kind, pT->Name);
            }
        };
        addTypes(BuildingTypeClass::Array, 1);
        addTypes(UnitTypeClass::Array, 2);
        addTypes(InfantryTypeClass::Array, 3);
        addTypes(AircraftTypeClass::Array, 4);
        // v7：超武类型也进目录（kind=5，flags b3 = 需电），读侧据此把 super.type_hash 解成名字
        for (auto const& pS : SuperWeaponTypeClass::Array) {
            if (!pS || tn >= kObsTypeCap)
                continue;
            ObsTypeEntry& te = g_obs->types[tn];
            te.hash = (long)Fnv1a(pS->Name);
            te.kind = 5;
            te.sight = 0;
            te.ammo = 0;
            te.passengers = 0;
            te.flags = pS->IsPowered ? 8 : 0;
            lstrcpynA(te.name, pS->Name, (int)sizeof(te.name));
            ++tn;
        }
        g_obs->type_count = tn;
        LogFmt("catalog: end (count=%d)", tn);
        FlushLog();
        WriteCatalogFile();
    }
    // 实体表：帧边界重建（只写前 n 条；读侧按 entity_count 截断）
    int n = 0;
    auto& arr = TechnoClass::Array;
    for (int i = 0; i < arr.Count && n < g_obsMaxEntities; ++i) {
        TechnoClass* pT = arr.GetItem(i);
        if (!pT || pT->InLimbo)
            continue;
        // 玩家可见口径：非本机玩家的实体只在"已发现"时上报（隐藏单位、未探明区域不泄露）
        if (g_obsFilter && pT->Owner != HouseClass::CurrentPlayer && !pT->DiscoveredByCurrentPlayer)
            continue;
        ObsEntity& e = g_obs->entities[n];
        e.id = EntityIdFor(pT);
        if (!e.id)
            continue;
        e.whatami = (long)pT->WhatAmI();
        // 类型标识用类型名哈希（不依赖内部索引表，重开/换版本都稳定可读）
        TechnoTypeClass* const pType = static_cast<TechnoTypeClass*>(pT->GetType());   // 技术单位：类型必为 TechnoTypeClass 派生
        e.type_index = pType ? (long)Fnv1a(pType->Name) : -1;
        HouseClass* const own = pT->Owner;
        e.house = own ? (long)own->ArrayIndex : -1;
        CoordStruct crd = pT->GetCoords();
        e.x = crd.X; e.y = crd.Y; e.z = crd.Z;
        e.health = pT->Health;
        e.mission = (long)pT->GetCurrentMission();   // v5：Mission 枚举（原来是 0 占位）
        e.is_building = (pT->WhatAmI() == AbstractType::Building) ? 1 : 0;
        e.target_id = pT->Target ? EntityIdFor(pT->Target) : 0;
        // ---- v5 追加字段 ----
        long rel = 4;                                 // 4 = neutral
        if (own && me) {
            if (own == me)
                rel = 1;
            else if (own->Type && own->Type->MultiplayPassive)
                rel = 4;                              // 平民/中立房
            else
                rel = me->IsAlliedWith(own) ? 2 : 3;
        }
        long const alive = (pT->IsAlive && pT->Health > 0) ? 1 : 0;
        e.relation = rel;
        e.alive = alive;
        e.controllable = (own && own == me && alive) ? 1 : 0;
        e.visible = (!g_obsFilter) ? 1 : ((own == me || pT->DiscoveredByCurrentPlayer) ? 1 : 0);
        e.veterancy_x100 = (long)(pT->Veterancy.Veterancy * 100.0f);   // VeterancyStruct 内层 float（0/100/200 = 新兵/老兵/精英）
        e.passengers = (long)pT->Passengers.NumPassengers;
        e.max_passengers = pType ? (long)pType->Passengers : 0;
        long cap = 0;
        if (pType) {
            if (pType->DeploysInto) cap |= kObsTypeFlag_Deployable;
            if (pType->Passengers > 0) cap |= kObsTypeFlag_Transport;
            if (e.whatami == (long)AbstractType::Infantry && static_cast<InfantryTypeClass*>(pType)->Engineer)
                cap |= kObsTypeFlag_Engineer;
        }
        e.cap_flags = cap;
        ++n;
    }
    g_obs->entity_count = n;

    // 生产监视（ProbeBeginProd=1）：每 60 帧记录本机玩家的生产建筑与它的工厂对象状态。
    // 注意：先确认 FactoryClass 仍在 FactoryClass::Array 里再解引用（否则可能是已释放指针）。
    if (g_probeBeginProd && g_ctrl && (g_ctrl->currentFrame % 300) == 0) {
        HouseClass* me = HouseClass::CurrentPlayer;
        if (me) {
            int logged = 0;
            for (auto const& pB : me->Buildings) {
                if (!pB || !pB->Type)
                    continue;
                FactoryClass* pf = pB->Factory;
                bool alive = false;
                for (auto const& q : FactoryClass::Array)
                    if (q == pf) { alive = true; break; }
                if (alive && pf)
                    LogFmt("prod-mon: frame=%ld bld=%s factory=%08X arr=%d plants=%d prog=%d obj=%08X susp=%d q=%d",
                           (long)g_ctrl->currentFrame, pB->Type->Name, (unsigned)(uintptr_t)pf,
                           FactoryClass::Array.Count, me->FactoryPlants.Count, pf->GetProgress(),
                           (unsigned)(uintptr_t)pf->Object, (int)pf->IsSuspended, pf->QueuedObjects.Count);
                else
                    LogFmt("prod-mon: frame=%ld bld=%s factory=%08X (DEAD/absent) arr=%d plants=%d",
                           (long)g_ctrl->currentFrame, pB->Type->Name, (unsigned)(uintptr_t)pf,
                           FactoryClass::Array.Count, me->FactoryPlants.Count);
                if (++logged >= 3)
                    break;
            }
            FlushLog();
        }
    }

    // 局内随机数状态（用于"绘制开/关不改变模拟"的对照，plan 第 5 节）
    {
        auto* scen = ScenarioClass::Instance;
        g_obs->rng1 = scen ? (long)scen->Random.Next1 : 0;
        g_obs->rng2 = scen ? (long)scen->Random.Next2 : 0;
    }

    WriteProdSupers();                       // v7：生产队列 + 支援技能（在主 seqlock 窗口内写，读侧一致）
    PlaceTick();                             // v8：放置查询增量扫描（每帧一批）
    g_obs->seq += 1;                         // 变偶：完成（seq 单调 +2，读侧按「奇=写入中」重试）
}

// ---- 类型查找（按名称 hash，覆盖建筑/载具/步兵/空军）----------------------------------
TechnoTypeClass* FindTypeByHash(long hash)
{
    for (auto const& pT : BuildingTypeClass::Array)
        if (pT && (long)Fnv1a(pT->Name) == hash) return pT;
    for (auto const& pT : UnitTypeClass::Array)
        if (pT && (long)Fnv1a(pT->Name) == hash) return pT;
    for (auto const& pT : InfantryTypeClass::Array)
        if (pT && (long)Fnv1a(pT->Name) == hash) return pT;
    for (auto const& pT : AircraftTypeClass::Array)
        if (pT && (long)Fnv1a(pT->Name) == hash) return pT;
    return nullptr;
}

// ---- 命令执行（只在帧边界、游戏主线程上跑）------------------------------------------
bool StillInGame(TechnoClass* p)
{
    auto& arr = TechnoClass::Array;
    for (int i = 0; i < arr.Count; ++i) {
        if (arr.GetItem(i) == p)
            return true;
    }
    return false;
}

// ---- 命令状态码 / 错误文本 / 幂等环（ctrl v3）------------------------------------------
// 对外统一口径：1 = 接受，负值 = 错误码。内部历史 err 编码 → 对外 status 的映射集中在这里。
static long StatusFromErr(long err)
{
    switch (err) {
    case 0:  return 1;    // 接受
    case 1:  return -3;   // 执行者实体无效
    case 2:  return -4;   // 目标格非法
    case 5:  return -5;   // 动作非法/不支持
    case 3:  return -6;   // 目标实体不存在或不可见
    case 4:  return -7;   // 该单位无法执行该动作
    case 6:  return -7;   // 攻击目标设定失败（兜底）
    case 7:  return -21;  // 类型不存在
    case 8:  return -22;  // 房不存在
    case 9:  return -23;  // 没有可生产该类型的建筑
    case 10: return -24;  // 排产被拒（资金/前置/上限）
    case 11: return -25;  // 工厂对象分配失败
    case 12: return -26;  // 没有等待落地的建筑
    case 13: return -27;  // 目标附近找不到可落地格
    case 14: return -29;  // 放置查询被配置关闭（PlaceScan=0）
    case 15: return -28;  // 类型不是建筑（放置判定只对建筑有意义）
    case 16: return -30;  // 放置扫描启动失败（地图尺寸/共享内存）
    default: return -5;
    }
}

static char const* ErrorText(long status)
{
    switch (status) {
    case 0:   return "pending";
    case 1:   return "accepted";
    case -1:  return "control is disabled";
    case -2:  return "unsupported game mode";
    case -3:  return "invalid executor entity";
    case -4:  return "target cell is invalid";
    case -5:  return "action is invalid";
    case -6:  return "target object not found or not visible";
    case -7:  return "unit cannot perform this action";
    case -21: return "type not found";
    case -22: return "house not found";
    case -23: return "no factory building for this type";
    case -24: return "production request rejected";
    case -25: return "factory allocation failed";
    case -26: return "no building awaiting placement";
    case -27: return "no valid cell near target";
    case -28: return "type is not a building";
    case -29: return "placement query disabled (PlaceScan=0)";
    case -30: return "placement scan could not start";
    case -31: return "map changed during placement scan";
    default:  return "unknown";
    }
}

static void SlotSetResult(CtrlSlot& s, long status, long frame)
{
    s.status = status;
    s.done_frame = frame;
    lstrcpynA(s.error, ErrorText(status), (int)sizeof(s.error));
}

// 幂等环：最近 64 个 (req_lo, req_hi) → (status, frame)。req 全 0 表示不做幂等。
static const int kIdemSize = 64;
static long g_idemLo[kIdemSize] = {0};
static long g_idemHi[kIdemSize] = {0};
static long g_idemStatus[kIdemSize] = {0};
static long g_idemFrame[kIdemSize] = {0};
static int  g_idemCount = 0;
static int  g_idemNext = 0;

static int IdemFind(long lo, long hi)
{
    if (!lo && !hi) return -1;
    for (int i = 0; i < g_idemCount; ++i)
        if (g_idemLo[i] == lo && g_idemHi[i] == hi)
            return i;
    return -1;
}

static void IdemRecord(long lo, long hi, long status, long frame)
{
    if (!lo && !hi) return;
    int const i = g_idemNext;
    g_idemLo[i] = lo; g_idemHi[i] = hi; g_idemStatus[i] = status; g_idemFrame[i] = frame;
    g_idemNext = (g_idemNext + 1) % kIdemSize;
    if (g_idemCount < kIdemSize) ++g_idemCount;
}

static void IdemReset() { g_idemCount = 0; g_idemNext = 0; }

void ProcessCommands()
{
    if (!g_ctrl)
        return;
    {   // 诊断：首次进入与 cmd_write 变化时记一行（含 inMatch/paused 供排查）
        static long lastWrite = -1;
        static bool first = false;
        if (!first || g_ctrl->cmd_write != lastWrite) {
            first = true;
            lastWrite = g_ctrl->cmd_write;
            LogFmt("cmd: seen write=%ld done=%ld inMatch=%ld paused=%ld steps=%ld",
                   g_ctrl->cmd_write, g_ctrl->cmd_done, g_ctrl->inMatch, g_ctrl->paused, g_ctrl->steps);
            FlushLog();
        }
    }
    if (!g_ctrl->inMatch)
        return;
    int guard = 0;
    while (g_ctrl->cmd_done < g_ctrl->cmd_write && guard++ < 32) {
        long const idx = g_ctrl->cmd_done % 16;
        long const* lc = g_ctrl->legacy[idx];      // 兼容视图：基本字段的唯一真源
        CtrlSlot& s = g_ctrl->slots[idx];          // 扩展视图：结果回填 + 幂等键
        long const opcode = lc[1];
        long const entId  = lc[2];
        long const p1     = lc[3];
        long const p2     = lc[4];
        long const frame  = g_ctrl->currentFrame;
        // 幂等：同 req 重复投递时回放上次结果，不重复执行
        int const dup = IdemFind(s.req_lo, s.req_hi);
        if (dup >= 0) {
            SlotSetResult(s, g_idemStatus[dup], g_idemFrame[dup]);
            ++g_ctrl->idempotent_hits;
            g_ctrl->cmd_done++;
            continue;
        }
        long err = 0;
        // 查询类命令（canplace，opcode 7）：不依赖执行者实体，先处理。
        // 语义：对"类型 T + 房 H"启动一次逐格原生判定（BuildingTypeClass::CanPlaceHere）扫描，
        //       结果写 obs 的 place 段（place_state 1=扫描中 / 2=完成）；本身没有任何副作用。
        if (opcode == 7) {
            TechnoTypeClass* pT = FindTypeByHash(p1);
            BuildingTypeClass* pBldType = (pT && pT->WhatAmI() == AbstractType::BuildingType)
                                              ? static_cast<BuildingTypeClass*>(pT) : nullptr;
            HouseClass* pOwner = nullptr;
            if (p2 >= 0) {
                if (p2 < HouseClass::Array.Count)
                    pOwner = HouseClass::Array.GetItem((int)p2);
            } else {
                pOwner = HouseClass::CurrentPlayer;
            }
            if (!g_placeScan) {
                err = 14;                   // 配置关闭（PlaceScan=0）
            } else if (!pT) {
                err = 7;                    // 类型不存在
            } else if (!pBldType) {
                err = 15;                   // 该类型不是建筑（放置判定只对建筑有意义）
            } else if (!pOwner) {
                err = 8;                    // 找不到房
            } else if (!PlaceStart(pBldType, pOwner, s.req_lo, s.req_hi)) {
                err = 16;                   // 扫描启动失败（地图/尺寸/共享内存）
            } else {
                lstrcpynA(s.type_id, pBldType->Name, (int)sizeof(s.type_id));
            }
            long const status = StatusFromErr(err);
            SlotSetResult(s, status, frame);
            g_ctrl->last_status = status;
            g_ctrl->cmd_err = (status < 0) ? status : 0;
            IdemRecord(s.req_lo, s.req_hi, status, frame);
            g_ctrl->cmd_done++;
            continue;
        }
        // 无执行者实体的命令（produce）：先处理，避免被实体查找拦下
        if (opcode == 5) {
            TechnoTypeClass* pType = FindTypeByHash(p1);
            HouseClass* pOwner = (p2 >= 0 && p2 < HouseClass::Array.Count)
                                     ? HouseClass::Array.GetItem((int)p2)
                                     : HouseClass::CurrentPlayer;
            if (!pType) {
                err = 7;                    // 类型不存在
            } else if (!pOwner) {
                err = 8;                    // 找不到房
            } else {
                // 按原版顺序（对照 AI 路径反汇编 0x45036C..0x4503C5）：
                //   找生产建筑 -> 建筑的 FactoryClass 为空则新建并挂到 building->Factory
                //   -> DemandProduction(type, owner, 0) -> Unsuspend(false) 真正开工
                BuildingClass* pBld = pType->FindFactory(false, true, true, pOwner);
                if (!pBld) {
                    err = 9;                // 没有能生产该类型的建筑（缺建造厂/工厂）
                } else {
                    FactoryClass* pFactory = pBld->Factory;
                    LogFmt("produce: A found building %s factory=%08X",
                           pBld->Type ? pBld->Type->Name : "?", (unsigned)(uintptr_t)pFactory);
                    FlushLog();
                    if (!pFactory) {
                        LogFmt("produce: B calling GameCreate<FactoryClass>");
                        FlushLog();
                        pFactory = GameCreate<FactoryClass>();
                        LogFmt("produce: C created %08X", (unsigned)(uintptr_t)pFactory);
                        FlushLog();
                        if (!pFactory) {
                            err = 11;       // 工厂对象分配失败
                        } else {
                            pFactory->Owner = pOwner;
                            pBld->Factory = pFactory;
                            LogFmt("produce: D assigned owner+backptr");
                            FlushLog();
                        }
                    }
                    if (pFactory) {
                        LogFmt("produce: E calling DemandProduction(type=%s)", pType->Name);
                        FlushLog();
                        bool const ok = pFactory->DemandProduction(pType, pOwner, true);
                        LogFmt("produce: F DemandProduction(queue) -> %d (progress=%d q=%d obj=%08X susp=%d)",
                               ok ? 1 : 0, pFactory->GetProgress(), pFactory->QueuedObjects.Count,
                               (unsigned)(uintptr_t)pFactory->Object, (int)pFactory->IsSuspended);
                        FlushLog();
                        if (ok) {
                            // 侧栏点击路径同样会做这两步：登记主工厂 + 通知该房更新队列
                            pOwner->SetPrimaryFactory(pFactory, pType->WhatAmI(), pType->Naval, BuildCat::DontCare);
                            pOwner->Update_FactoriesQueues(pType->WhatAmI(), pType->Naval, BuildCat::DontCare);
                            LogFmt("produce: F2 primary+queues updated (plants=%d)", pOwner->FactoryPlants.Count);
                            FlushLog();
                        }
                        if (!ok) {
                            err = 10;       // 排产被拒（资金/前置/上限）
                        } else {
                            LogFmt("produce: G calling Unsuspend");
                            FlushLog();
                            pFactory->Unsuspend(false);
                            LogFmt("produce: H Unsuspend ok (progress=%d susp=%d)",
                                   pFactory->GetProgress(), (int)pFactory->IsSuspended);
                            FlushLog();
                            LogFmt("produce: house %d -> %s (hash=%ld) factory=%08X backptr=%08X",
                                   pOwner->ArrayIndex, pType->Name, p1, (unsigned)(uintptr_t)pFactory,
                                   (unsigned)(uintptr_t)pBld->Factory);
                            RegisterOwnFactory(pFactory, (long)pOwner->ArrayIndex, p1, frame);
                        }
                    }
                }
                FlushLog();
            }
            long const status = StatusFromErr(err);
            SlotSetResult(s, status, frame);
            g_ctrl->last_status = status;
            g_ctrl->cmd_err = (status < 0) ? status : 0;
            IdemRecord(s.req_lo, s.req_hi, status, frame);
            g_ctrl->cmd_done++;
            continue;
        }
        // 无执行者实体的命令（place）：把已生产完成、等待落地的建筑放到地图上
        // entity_id = 房号（-1 = 本机玩家），p1/p2 = 目标格坐标（失败时在附近环形搜索）
        if (opcode == 6) {
            HouseClass* pOwner = (entId >= 0 && entId < HouseClass::Array.Count)
                                     ? HouseClass::Array.GetItem((int)entId)
                                     : HouseClass::CurrentPlayer;
            BuildingClass* pReady = nullptr;
            FactoryClass* pPlaceFactory = nullptr;
            if (pOwner) {
                // ① 本房工厂里"正在生产/已就绪"的建筑对象（原版排产后对象即刻创建、处于 limbo）
                for (auto const& pF : FactoryClass::Array) {
                    if (!pF || pF->Owner != pOwner || !pF->Object)
                        continue;
                    if (pF->Object->WhatAmI() != AbstractType::Building)
                        continue;
                    LogFmt("place-scan: factory %08X obj=%s limbo=%d prog=%d",
                           (unsigned)(uintptr_t)pF, pF->Object->GetType() ? pF->Object->GetType()->Name : "?",
                           pF->Object->InLimbo ? 1 : 0, pF->GetProgress());
                    if (!pReady) {
                        pReady = reinterpret_cast<BuildingClass*>(pF->Object);
                        pPlaceFactory = pF;
                    }
                }
                // ② 该房建筑表里"尚未真正落地"的建筑
                if (!pReady) {
                    for (auto const& pB : pOwner->Buildings) {
                        if (!pB || !pB->Type)
                            continue;
                        if (!pB->ActuallyPlacedOnMap) {
                            LogFmt("place-scan: house-building %s actuallyPlaced=0 limbo=%d",
                                   pB->Type->Name, pB->InLimbo ? 1 : 0);
                            pReady = pB;
                            break;
                        }
                    }
                }
                FlushLog();
            }
            if (!pOwner) {
                err = 8;
            } else if (!pReady) {
                err = 12;                   // 没有等待放置的建筑
            } else {
                int placed = 0;
                short const bx = (short)p1, by = (short)p2;
                for (int r = 0; r <= 6 && !placed; ++r) {
                    for (int dy = -r; dy <= r && !placed; ++dy) {
                        for (int dx = -r; dx <= r && !placed; ++dx) {
                            if (r > 0 && (dx < 0 ? -dx : dx) != r && (dy < 0 ? -dy : dy) != r)
                                continue;
                            CellStruct cs{ (short)(bx + dx), (short)(by + dy) };
                            if (pReady->Type && !pReady->Type->CanPlaceHere(&cs, pOwner))
                                continue;
                            CoordStruct crd = CellClass::Cell2Coord(cs);
                            if (pReady->Unlimbo(crd, static_cast<DirType>(0))) {
                                placed = 1;
                                // 落地后把工厂从"生产中"状态释放：原版会在侧栏流程里做这件事，
                                // 不做的话完成时会被生产管理逻辑当成未登记产物清掉（钱也会退回来）。
                                if (pPlaceFactory) {
                                    pPlaceFactory->Object = nullptr;
                                    pPlaceFactory->IsSuspended = true;
                                }
                                LogFmt("place: %s -> cell (%d,%d) coords=(%d,%d,%d)",
                                       pReady->Type ? pReady->Type->Name : "?", (int)cs.X, (int)cs.Y, crd.X, crd.Y, crd.Z);
                                FlushLog();
                            }
                        }
                    }
                }
                if (!placed) {
                    err = 13;               // 目标附近找不到可落地的格子
                    LogFmt("place-miss: %s around (%d,%d)", pReady->Type ? pReady->Type->Name : "?", (int)bx, (int)by);
                    FlushLog();
                }
            }
            long const status = StatusFromErr(err);
            SlotSetResult(s, status, frame);
            g_ctrl->last_status = status;
            g_ctrl->cmd_err = (status < 0) ? status : 0;
            IdemRecord(s.req_lo, s.req_hi, status, frame);
            g_ctrl->cmd_done++;
            continue;
        }

        TechnoClass* pT = reinterpret_cast<TechnoClass*>(EntityPtrFor(entId));
        if (!pT || !StillInGame(pT)) {
            err = 1;                        // 实体不存在/已消失（训练侧应视为命令失败）
        } else {
            switch (opcode) {
            case 1: {                       // move：目标格坐标
                CellStruct cs{ (short)p1, (short)p2 };
                CellClass* pCell = MapClass::Instance.TryGetCellAt(cs);
                if (pCell)
                    pT->SetDestination(pCell, true);
                else
                    err = 2;
                break;
            }
            case 2: {                       // attack：目标实体
                TechnoClass* pTarget = reinterpret_cast<TechnoClass*>(EntityPtrFor(p1));
                if (pTarget && StillInGame(pTarget)) {
                    pT->SetTarget(pTarget);
                    pT->QueueMission(Mission::Attack, true);   // true = 立即开始该任务
                    if (!pT->Target) {
                        pT->Override_Mission(Mission::Attack, pTarget, nullptr);  // 兜底
                        err = 6;
                    }
                } else {
                    err = 3;
                }
                break;
            }
            case 3:                         // stop：回守卫
                pT->QueueMission(Mission::Guard, false);
                break;
            case 4:                         // deploy：MCV 展开
                if (pT->WhatAmI() == AbstractType::Unit) {
                    UnitClass* pU = reinterpret_cast<UnitClass*>(pT);
                    if (!pU->TryToDeploy())
                        pU->Deploy();       // 兜底：直接置部署任务
                } else {
                    err = 4;
                }
                break;
            default:
                err = 5;
            }
        }
        long const status = StatusFromErr(err);
        SlotSetResult(s, status, frame);
        g_ctrl->last_status = status;
        g_ctrl->cmd_err = (status < 0) ? status : 0;
        IdemRecord(s.req_lo, s.req_hi, status, frame);
        g_ctrl->cmd_done++;
    }
}

// 日志缓冲：MO 的类型目录一次就 ~1858 行（≈100 KB），32 KB 缓冲会把"关键结论行"（如 match: begin）
// 在几秒内滚掉——实测吃过这个亏，所以放大到 256 KB，滚动时保留最近一半。
char g_log[262144];
unsigned int g_logLen = 0;
CRITICAL_SECTION g_logLock;
volatile long g_logLockInit = 0;
void EnsureLogLock() { if (InterlockedCompareExchange(&g_logLockInit, 1, 0) == 0) InitializeCriticalSection(&g_logLock); }

void LogFmt(char const* fmt, ...)
{
    EnsureLogLock();
    EnterCriticalSection(&g_logLock);
    if (g_logLen >= sizeof(g_log) - 512) {
        // 滚动：丢掉最旧的一半，保留最近的日志（长跑时早期行曾整段消失，导致关键结论看不到）
        const unsigned int keep = sizeof(g_log) / 2;
        memmove(g_log, g_log + (g_logLen - keep), keep);
        g_logLen = keep;
    }
    va_list ap;
    va_start(ap, fmt);
    int n = _vsnprintf_s(g_log + g_logLen, sizeof(g_log) - g_logLen, _TRUNCATE, fmt, ap);
    va_end(ap);
    if (n > 0)
        g_logLen += (unsigned int)n;
    if (g_logLen < sizeof(g_log) - 2) {
        g_log[g_logLen++] = 13;
        g_log[g_logLen++] = 10;
    }
    LeaveCriticalSection(&g_logLock);
    OutputDebugStringA(fmt);
}

void FlushLog()
{
    EnsureLogLock();
    // 注意：本函数每条路径都必须释放锁——早先的版本在早返回时漏释放，
    // 导致第一次刷盘之后所有后续 LogFmt 全部死锁（含窗口清扫线程），日志静默丢失。
    EnterCriticalSection(&g_logLock);
    char path[MAX_PATH]{};
    if (GetModuleFileNameA(nullptr, path, MAX_PATH)) {
        for (int i = (int)lstrlenA(path) - 1; i >= 0; --i) {
            if (path[i] == 92) { path[i + 1] = 0; break; }
        }
        lstrcatA(path, "yr_hook.log");
        HANDLE h = CreateFileA(path, GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (h != INVALID_HANDLE_VALUE) {
            DWORD written = 0;
            WriteFile(h, g_log, g_logLen, &written, nullptr);
            CloseHandle(h);
        }
    }
    LeaveCriticalSection(&g_logLock);
}

bool WriteVerified(RawPatchEntry const& p, char const* stage)
{
    unsigned char* target = reinterpret_cast<unsigned char*>(p.addr);
    if (memcmp(target, p.expect, p.expectLen) != 0) {
        LogFmt("%s: signature MISMATCH at 0x%08X (expect 0x%02X, got 0x%02X)", stage, p.addr, p.expect[0], target[0]);
        return false;
    }
    DWORD old = 0;
    if (!VirtualProtect(target, p.replaceLen, PAGE_EXECUTE_READWRITE, &old)) {
        LogFmt("%s: VirtualProtect failed at 0x%08X (err %lu)", stage, p.addr, GetLastError());
        return false;
    }
    memcpy(target, p.replace, p.replaceLen);
    VirtualProtect(target, p.replaceLen, old, &old);
    FlushInstructionCache(GetCurrentProcess(), target, p.replaceLen);
    LogFmt("%s: patched %-32s @0x%08X -> %u bytes", stage, p.name, p.addr, p.replaceLen);
    return true;
}

// 用 5 字节 call rel32（E8）把某个 VA 处的调用改跳到自己人；写入前校验原字节。
bool PatchCallRel32(unsigned int va, void const* fn, unsigned char const* expect)
{
    unsigned char* target = reinterpret_cast<unsigned char*>(va);
    if (memcmp(target, expect, 5) != 0) {
        LogFmt("patch CALL 0x%08X: signature MISMATCH (expect %02X %02X %02X %02X %02X, got %02X %02X %02X %02X %02X)",
               va, expect[0], expect[1], expect[2], expect[3], expect[4],
               target[0], target[1], target[2], target[3], target[4]);
        return false;
    }
    unsigned char code[5];
    code[0] = 0xE8;
    int rel = (int)((unsigned int)fn - (va + 5));
    memcpy(code + 1, &rel, 4);
    DWORD old = 0;
    if (!VirtualProtect(target, 5, PAGE_EXECUTE_READWRITE, &old)) {
        LogFmt("patch CALL 0x%08X: VirtualProtect failed (err %lu)", va, GetLastError());
        return false;
    }
    memcpy(target, code, 5);
    VirtualProtect(target, 5, old, &old);
    FlushInstructionCache(GetCurrentProcess(), target, 5);
    LogFmt("patch CALL 0x%08X -> 0x%08X (rel=%d)", va, (unsigned int)fn, rel);
    return true;
}

// ---- 配置（SPAWN.INI，CnCNet 客户端兼容键名）------------------------------------------
struct SpawnConfig
{
    bool  Enabled = false;
    char  Scenario[260] = "spawnmap.ini";
    int   GameMode = 1;
    int   Credits = 10000;
    int   UnitCount = 0;
    int   GameSpeed = 0;
    int   Seed = 0;
    int   TechLevel = 10;
    int   AIPlayers = 1;
    int   AIDifficulty = 1;
    bool  Bases = true;
    bool  SuperWeapons = true;
    bool  Crates = false;
    bool  ShortGame = false;
    bool  BridgeDestroy = true;
    bool  BuildOffAlly = false;
    bool  MultiEngineer = false;
    bool  FogOfWar = false;
    bool  MCVRedeploy = true;
    wchar_t Name[20] = L"Player";
    int   Color = 5;
    int   Side = 0;
    int   SpawnLocations = -2;
    int   HumanHouses = 1;   // 本进程内由我们控制的玩家房数（>=2 时把其余非被动房也设为人类控制）
    int   Headless = 0;      // 1 = 无画面：隐藏游戏窗口 + 保持"聚焦"状态（逻辑照常推进）
    int   SkipRender = 0;    // 1 = 跳过战术视图绘制（vtable 桩）；需配合"绘制开/关对照"验证
};

SpawnConfig g_cfg;
bool g_installed = false;
bool g_started = false;
char g_scenarioNameBuf[0x200];

// CCINIClass 由游戏自己的文件系统解析相对路径（工作目录 = 实例目录）
// 拼出"本 DLL 所在目录"下的绝对路径（游戏目录 = gamemd.exe 所在目录，也就是本 DLL 所在目录）
static void BuildOwnDirPath(char* out, size_t n, const char* name)
{
    char mod[MAX_PATH] = "";
    HMODULE self = nullptr;
    // 按地址取本模块句柄：直接传函数地址当 HMODULE 是错的（只有模块基址才行）
    if (!GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           reinterpret_cast<LPCSTR>(&BuildOwnDirPath), &self) || !self ||
        !GetModuleFileNameA(self, mod, MAX_PATH)) {
        _snprintf_s(out, n, _TRUNCATE, "%s", name);
        return;
    }
    char* slash = strrchr(mod, '\\');
    if (slash) *(slash + 1) = 0; else mod[0] = 0;
    _snprintf_s(out, n, _TRUNCATE, "%s%s", mod, name);
}

// 只认真实存在的文件（见 LoadSpawnConfig 里的说明）
static bool LocalFileExists(const char* name, char* out, size_t n)
{
    BuildOwnDirPath(out, n, name);
    const DWORD a = GetFileAttributesA(out);
    return (a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY));
}

void LoadSpawnConfig()
{
    // 配置真源：优先 RA_r.ini。
    // 为什么：Mental Omega（Ares/Syringe 栈）的 spawn 流程会**重写 spawn.ini**（实测：我们写进去的
    // Headless=1 被覆盖成 0，Scenario/AIPlayers/Seed 也被换成它自己的值），所以 MO 实例必须把我们的键
    // 放在它不碰的 RA_r.ini 里；原版路径沿用 SPAWN.INI（CnCNet 客户端兼容键名）。
    // 必须用"模块所在目录"的绝对路径：相对名会被游戏按它自己的安装目录/当前目录解析，
    // 曾经导致实例读到了别的目录的同名 RA_r.ini（拿错 Scenario，卡在菜单不进局）。
    // 注意：CCINIClass::LoadINIFile 对不存在的文件会**创建空文件**并返回有效指针，
    // 所以必须先查存在性——否则没有 RA_r.ini 的实例会被读成空配置（Scenario 空 -> 永不进局）。
    char raPath[MAX_PATH] = "";
    char spawnPath[MAX_PATH] = "";
    CCINIClass* ini = nullptr;
    if (LocalFileExists("RA_r.ini", raPath, sizeof(raPath))) {
        ini = CCINIClass::LoadINIFile(raPath);
        g_configFile = "RA_r.ini";
        LogFmt("config: using %s", raPath);
    } else if (LocalFileExists("SPAWN.INI", spawnPath, sizeof(spawnPath))) {
        ini = CCINIClass::LoadINIFile(spawnPath);
        g_configFile = "SPAWN.INI";
        LogFmt("config: using %s", spawnPath);
    }
    if (!ini) {
        LogFmt("spawn: no RA_r.ini / SPAWN.INI in game directory -> normal menu flow");
        return;
    }
    const char* S = "Settings";
    if (ini->GetSection(S)) {
        ini->ReadString(S, "Scenario", g_cfg.Scenario, g_cfg.Scenario, sizeof(g_cfg.Scenario));
        g_cfg.GameMode      = ini->ReadInteger(S, "GameMode", g_cfg.GameMode);
        g_cfg.Credits       = ini->ReadInteger(S, "Credits", g_cfg.Credits);
        g_cfg.UnitCount     = ini->ReadInteger(S, "UnitCount", g_cfg.UnitCount);
        g_cfg.GameSpeed     = ini->ReadInteger(S, "GameSpeed", g_cfg.GameSpeed);
        g_cfg.Seed          = ini->ReadInteger(S, "Seed", g_cfg.Seed);
        g_cfg.TechLevel     = ini->ReadInteger(S, "TechLevel", g_cfg.TechLevel);
        g_cfg.AIPlayers     = ini->ReadInteger(S, "AIPlayers", g_cfg.AIPlayers);
        g_cfg.AIDifficulty  = ini->ReadInteger(S, "AIDifficulty", g_cfg.AIDifficulty);
        g_cfg.Bases         = ini->ReadBool(S, "Bases", g_cfg.Bases);
        g_cfg.SuperWeapons  = ini->ReadBool(S, "Superweapons", g_cfg.SuperWeapons);
        g_cfg.Crates        = ini->ReadBool(S, "Crates", g_cfg.Crates);
        g_cfg.ShortGame     = ini->ReadBool(S, "ShortGame", g_cfg.ShortGame);
        g_cfg.BridgeDestroy = ini->ReadBool(S, "BridgeDestroy", g_cfg.BridgeDestroy);
        g_cfg.BuildOffAlly  = ini->ReadBool(S, "BuildOffAlly", g_cfg.BuildOffAlly);
        g_cfg.MultiEngineer = ini->ReadBool(S, "MultiEngineer", g_cfg.MultiEngineer);
        g_cfg.FogOfWar      = ini->ReadBool(S, "FogOfWar", g_cfg.FogOfWar);
        g_cfg.MCVRedeploy   = ini->ReadBool(S, "MCVRedeploy", g_cfg.MCVRedeploy);
        g_cfg.Color         = ini->ReadInteger(S, "Color", g_cfg.Color);
        g_cfg.Side          = ini->ReadInteger(S, "Side", g_cfg.Side);
        g_cfg.HumanHouses   = ini->ReadInteger(S, "HumanHouses", g_cfg.HumanHouses);
        g_humanHouses       = g_cfg.HumanHouses;
        g_cfg.Headless      = ini->ReadInteger(S, "Headless", g_cfg.Headless);
        g_headless          = g_cfg.Headless;
        g_cfg.SkipRender    = ini->ReadInteger(S, "SkipRender", g_cfg.SkipRender);
        g_skipRender        = g_cfg.SkipRender;
    g_forceGameSpeed    = ini->ReadInteger(S, "ForceGameSpeed", -1);
    g_dumpScenario      = ini->ReadInteger(S, "DumpScenario", 0);
    g_dumpTerrain       = ini->ReadInteger(S, "DumpTerrain", 0);
    g_pauseEngine       = ini->ReadInteger(S, "PauseEngineMode", 0);
    g_pauseTest         = ini->ReadInteger(S, "PauseTest", 0);
    g_pauseTestHoldMs   = ini->ReadInteger(S, "PauseTestHoldMs", 400);
    g_swFireTest        = ini->ReadInteger(S, "SwFireTest", 0);
    g_swFireTestFrame   = ini->ReadInteger(S, "SwFireTestFrame", 600);
        g_fixedSeed         = g_cfg.Seed;   // >0 时启用确定性播种
        g_probeBeginProd    = ini->ReadInteger(S, "ProbeBeginProd", 0);
        g_skipIntroBranch   = ini->ReadInteger(S, "SkipIntro", 0);
        g_skipLogoLoad      = ini->ReadInteger(S, "SkipLogoLoad", 0);
        g_skipLoadingScreen = ini->ReadInteger(S, "SkipLoadingScreen", 1);
        g_muteBeforeMatch   = ini->ReadInteger(S, "MuteBeforeMatch", 1);
        g_muteAll           = ini->ReadInteger(S, "MuteAll", 0);
        // 无窗口 / 无声：-1（缺省）= 跟随 Headless。窗口/声音在进程启动时已按训练口径挡住，
        // 这里按配置决定是否恢复（非 Headless 实例照样能看见画面、听见声音）。
        {
            int const noWin = ini->ReadInteger(S, "NoWindow", -1);
            int const noSnd = ini->ReadInteger(S, "NoSound", -1);
            g_noWindow = (noWin >= 0) ? noWin : (g_cfg.Headless ? 1 : 0);
            g_noSound  = (noSnd >= 0) ? noSnd : (g_cfg.Headless ? 1 : 0);
            if (!g_noSound && !g_muteBeforeMatch && !g_muteAll)
                RestoreMasterSwitches("config: NoSound=0 + MuteBeforeMatch=0 + MuteAll=0");
        }
        g_hideUntilMatch    = ini->ReadInteger(S, "HideUntilMatch", 1);
        g_obsFilter         = ini->ReadInteger(S, "ObsFilter", 0);
        g_obsMaxEntities    = ini->ReadInteger(S, "ObsMaxEntities", 4096);
        g_obsTerrain        = ini->ReadInteger(S, "ObsTerrain", 1);
        g_obsTerrainPeriod  = ini->ReadInteger(S, "ObsTerrainPeriod", 4);
        g_obsProduction     = ini->ReadInteger(S, "ObsProduction", 1);
        g_obsProdDebug      = ini->ReadInteger(S, "ObsProdDebug", 0);
        g_matchDetect       = ini->ReadInteger(S, "MatchDetect", 1);   // 0 = 关掉局身份检测
        g_placeScan         = ini->ReadInteger(S, "PlaceScan", 1);     // 0 = 关闭 canplace 查询
        g_placePerFrame     = ini->ReadInteger(S, "PlaceScanPerFrame", 8192);
        if (g_placePerFrame < 256) g_placePerFrame = 256;
        if (g_placePerFrame > 65536) g_placePerFrame = 65536;
        if (g_obsTerrainPeriod < 1) g_obsTerrainPeriod = 1;
        if (g_obsMaxEntities < 200) g_obsMaxEntities = 200;
        if (g_obsMaxEntities > (int)kObsEntityCap) g_obsMaxEntities = (int)kObsEntityCap;
        LogFmt("config(%s): Headless=%d HideUntilMatch=%d SkipRender=%d SkipLoadingScreen=%d MuteAll=%d MuteBeforeMatch=%d ObsFilter=%d HumanHouses=%d",
               g_configFile, g_cfg.Headless, g_hideUntilMatch, g_cfg.SkipRender, g_skipLoadingScreen, g_muteAll, g_muteBeforeMatch, g_obsFilter, g_cfg.HumanHouses);
        LogFmt("config(%s): ObsMaxEntities=%d entityCap=%d ObsTerrain=%d ObsTerrainPeriod=%d",
               g_configFile, g_obsMaxEntities, (int)kObsEntityCap, g_obsTerrain, g_obsTerrainPeriod);
        LogFmt("config(%s): NoWindow=%d NoSound=%d (IAT thunks=%d)", g_configFile, g_noWindow, g_noSound, g_iatPatched ? 1 : 0);
        LogFmt("config(%s): PlaceScan=%d PlaceScanPerFrame=%ld", g_configFile, g_placeScan, g_placePerFrame);
        LogFmt("config(%s): PauseEngineMode=%d PauseTest=%d PauseTestHoldMs=%d",
               g_configFile, g_pauseEngine, g_pauseTest, g_pauseTestHoldMs);
        char buf[256] = "";
        ini->ReadString(S, "Name", "", buf, sizeof(buf));
        if (buf[0])
            MultiByteToWideChar(CP_UTF8, 0, buf, -1, g_cfg.Name, 20);
        g_cfg.Enabled = true;
    }
    ini->ReadInteger("Multi1", "SpawnLocations", g_cfg.SpawnLocations);
    CCINIClass::UnloadINIFile(ini);
    LogFmt("spawn: %s loaded: Scenario=%s Side=%d Color=%d Credits=%d AIPlayers=%d AIDifficulty=%d GameSpeed=%d Seeds=%d",
           g_configFile,
           g_cfg.Scenario, g_cfg.Side, g_cfg.Color, g_cfg.Credits, g_cfg.AIPlayers, g_cfg.AIDifficulty, g_cfg.GameSpeed, g_cfg.Seed);
}

void LoadSidesStuff()
{
    RulesClass* rules = RulesClass::Instance;
    CCINIClass* ini = CCINIClass::INI_Rules;
    rules->Read_Countries(ini);
    rules->Read_Sides(ini);
    for (auto const& pItem : HouseTypeClass::Array)
        pItem->LoadFromINI(ini);
}

bool StartSkirmish(const char* scenarioName)
{
    if (!scenarioName || scenarioName[0] == 0)
        return false;

    auto pSession = &SessionClass::Instance;
    auto pOptions = &GameModeOptionsClass::Instance;
    auto pGameOpts = &GameOptionsClass::Instance;

    // [1] 场景名（Game::ScenarioName 在 YRpp 里声明为 char* const，直接取地址写入）
    char*& scenarioNamePtr = *reinterpret_cast<char**>(0xA8B8E0u);
    if (!scenarioNamePtr) {
        scenarioNamePtr = g_scenarioNameBuf;
        LogFmt("spawn: Game::ScenarioName was null -> using own 0x200 buffer");
    }
    strcpy_s(scenarioNamePtr, 0x200, scenarioName);
    pSession->ReadScenarioDescriptions();

    // [2] MP 模式对象
    pSession->MPGameMode = MPGameModeClass::Get(g_cfg.GameMode);
    if (!pSession->MPGameMode)
        pSession->MPGameMode = MPGameModeClass::Get(1);

    // [3] 规则选项
    pOptions->MPModeIndex       = g_cfg.GameMode;
    pOptions->Bases             = g_cfg.Bases;
    pOptions->Money             = g_cfg.Credits;
    pOptions->BridgeDestruction = g_cfg.BridgeDestroy;
    pOptions->Crates            = g_cfg.Crates;
    pOptions->ShortGame         = g_cfg.ShortGame;
    pOptions->SWAllowed         = g_cfg.SuperWeapons;
    pOptions->BuildOffAlly      = g_cfg.BuildOffAlly;
    pOptions->GameSpeed         = g_cfg.GameSpeed;
    pOptions->MultiEngineer     = g_cfg.MultiEngineer;
    pOptions->UnitCount         = g_cfg.UnitCount;
    pOptions->AIPlayers         = g_cfg.AIPlayers;
    pOptions->AIDifficulty      = g_cfg.AIDifficulty;
    pOptions->AlliesAllowed     = false;
    pOptions->HarvesterTruce    = false;
    pOptions->FogOfWar          = g_cfg.FogOfWar;
    pOptions->MCVRedeploy       = g_cfg.MCVRedeploy;

    // [4] 全局
    Game::Seed        = g_cfg.Seed;
    Game::TechLevel   = g_cfg.TechLevel;
    Game::PlayerColor = g_cfg.Color;
    pGameOpts->GameSpeed = g_cfg.GameSpeed;

    // [5] AI 槽位：按 AIPlayers 数量填充（槽位 0 归人类玩家），其余显式置 -1。
    //     全填 -1 会被当成"空槽位"直接进游戏；填多了会出现多余的 AI 房。
    for (int i = 0; i < 8; ++i) {
        const bool ai = (i >= 1 && i <= g_cfg.AIPlayers);
        pOptions->AISlots.Difficulties[i] = ai ? g_cfg.AIDifficulty : -1;
        pOptions->AISlots.Countries[i]    = ai ? 0 : -1;
        pOptions->AISlots.Colors[i]       = ai ? i : -1;
        pOptions->AISlots.Allies[i]       = -1;
    }

    // [6] 玩家节点：按 HumanHouses 注册 N 个（原版只给"玩家节点"发 MCV/起始单位，
    //     所以双受控玩家必须注册两个节点）。HumanHouses<2 时保持既有单机行为。
    int const nodeCount = (g_cfg.HumanHouses >= 2) ? g_cfg.HumanHouses : 1;
    for (int i = 0; i < nodeCount; ++i) {
        NodeNameType* node = GameCreate<NodeNameType>();
        if (!node) {
            LogFmt("spawn: GameCreate<NodeNameType> failed (i=%d)", i);
            return false;
        }
        NodeNameType::Array.AddItem(node);
        wchar_t nm[24] = {0};
        _snwprintf_s(nm, _TRUNCATE, L"%s%d", g_cfg.Name, i + 1);
        wcscpy_s(node->Name, nm);
        node->Country = (i == 0) ? g_cfg.Side : (g_cfg.Side + 1);
        node->Color   = (g_cfg.Color + i) & 7;
        node->Time    = -1;
    }
    Game::PlayerCount = NodeNameType::Array.Count;
    LogFmt("spawn: registered %d player node(s) -> PlayerCount=%d", nodeCount, (int)NodeNameType::Array.Count);

    // [7] 随机种子：固定种子时不调用 Game::InitRandom（它会把 Game::Seed 换成时钟值），
    //     改由 0x5C489C 钩子在场景初始化那一刻强制播种。
    if (g_fixedSeed > 0) {
        Game::Seed = g_fixedSeed;
        LogFmt("seed: fixed seed configured (%d) -> defer to scenario-init hook", g_fixedSeed);
    } else {
        Game::InitRandom();
    }

    // [8] GameMode = Skirmish（PlayerCount==1 且非战役）
    pSession->GameMode = GameMode::Skirmish;

    // [9] 真正开局
    LogFmt("spawn: calling StartScenario('%s', briefing=0, campaignIndex=-1), PlayerCount=%d", scenarioName, Game::PlayerCount);
    FlushLog();
    if (g_cfg.Headless || g_hideUntilMatch)
        SetOwnWindowVisible(false, "before StartScenario");   // 载入阶段全程不可见
    if (g_ctrl && g_matchDetect)
        g_scenPending = 1;   // 局身份提交统一交给 WriteObs 的检测（见 BeginMatch）——MO/Ares 路径同样适用
    const bool ok = ScenarioClass::StartScenario(scenarioName, false, -1);
    if (!ok && g_ctrl)
        g_scenPending = 0;   // 没开成：不留 pending
    if (ok && g_ctrl) {
        // 进局：恢复音频总开关（MuteAll 时不恢复——该实例要求全程静音）
        if (g_muteBeforeMatch && !g_muteAll && !g_noSound) {
            *reinterpret_cast<volatile unsigned char*>(0x8464ACu) = g_voicesOrig;
            *reinterpret_cast<volatile unsigned char*>(0xA8EC74u) = g_scoresOrig;
            LogFmt("audio: restored after match start (voices=%d scores=%d)", (int)g_voicesOrig, (int)g_scoresOrig);
        }
    }
    LogFmt("spawn: StartScenario returned %s", ok ? "TRUE" : "FALSE");
    FlushLog();
    return ok;
}

} // namespace

// ---- 起始房屋（可选：SPAWN.INI 指定出生点时使用）---------------------------------------
extern "C" __declspec(dllexport) void __cdecl Spawn_AssignHouses(void)
{
    ScenarioClass::AssignHouses();
    const int count = HouseClass::Array.Count < 8 ? HouseClass::Array.Count : 8;
    for (int i = 0; i < count; ++i) {
        HouseClass* h = HouseClass::Array.GetItem(i);
        if (!h || !h->Type || h->Type->MultiplayPassive)
            continue;
        h->StartingPoint = (g_cfg.SpawnLocations < 0) ? -2 : g_cfg.SpawnLocations;
    }
    LogFmt("spawn: AssignHouses override ran (houses=%d)", count);
}

// ---- 替换 Main_Game 的开局调用点 -------------------------------------------------------
extern "C" __declspec(dllexport) bool __cdecl Spawn_StartGame(void)
{
    if (g_started)
        return false;          // 第二次调用 -> 结束菜单循环

    g_started = true;
    LogFmt("spawn: StartGame invoked (first call)");
    FlushLog();
    Game::IsActive = true;
    Game::InitUIStuff();
    FlushLog();
    LoadSidesStuff();
    LogFmt("spawn: LoadSidesStuff done");
    FlushLog();

    const bool ok = StartSkirmish(g_cfg.Scenario);
    LogFmt("spawn: StartGame finished, StartScenario -> %s", ok ? "TRUE" : "FALSE");
    WWMouseClass::PrepareScreen();
    FlushLog();
    return ok;
}

// ---- 宿主声明 -------------------------------------------------------------------------
declhost(gamemd, kGameCrc32)

// 允许的宿主身份：同一份代码的两个"发行外壳"。
//   • 原版 YR 1.001（我们自己的副本基础）：4 813 072 B / CRC 0x54CC0A13
//   • Mental Omega 的 gamemd.exe：4 816 864 B / CRC 0x1B499086（尾部多 3792 字节填充 + 8 个 PE 头字节）
// 为什么放行 MO 是安全的：我实测两者 .text/.rdata/.data 三节**逐字节相同**，且每个补丁点/挂钩点写入前
// 都要按 expect 字节做签名校验——身份不对就只会"跳过并记日志"，绝不会写坏。
static const unsigned int kGameFileSizeMO = 4816864u;
static const unsigned int kGameCrc32MO = 0x1B499086u;

extern "C" __declspec(dllexport) HRESULT __cdecl SyringeHandshake(SyringeHandshakeInfo* pInfo)
{
    if (!pInfo)
        return E_POINTER;
    const bool stockOk = (pInfo->exeFilesize == kGameFileSize && pInfo->exeCRC == kGameCrc32);
    const bool moOk = (pInfo->exeFilesize == kGameFileSizeMO && pInfo->exeCRC == kGameCrc32MO);
    if ((!stockOk && !moOk) || pInfo->exeTimestamp != kGameTimestamp) {
        if (pInfo->Message && pInfo->cchMessage > 0)
            _snprintf_s(pInfo->Message, pInfo->cchMessage, _TRUNCATE,
                        "not the expected YR 1.001 build (size=%u crc=%08X ts=%08X)",
                        pInfo->exeFilesize, pInfo->exeCRC, pInfo->exeTimestamp);
        return S_FALSE;
    }
    LogFmt("handshake OK (%s): size=%u crc=%08X ts=%08X", moOk ? "Mental Omega" : "stock YR 1.001",
           (unsigned)pInfo->exeFilesize, (unsigned)pInfo->exeCRC, (unsigned)pInfo->exeTimestamp);
    LogFmt("SyringeEx features: ESP=%d ZF=%d Reladdr=%d", (int)SyringeFeatures::ESPModification,
           (int)SyringeFeatures::ZFPreservation, (int)SyringeFeatures::ReladdrInstructionFixup);
    // 进程启动就把"永不显示窗口 / 永不出声"的导入表补丁装上（早于 WinMain，见文件前部注释）
    InstallQuietPatches("handshake");
    SaveAndZeroMasterSwitches("handshake");
    return S_OK;
}

// ---- 入口点：打基础补丁 ----------------------------------------------------------------
DEFINE_HOOK(0x7CD810, YRHook_ExeRun, 0x9)
{
    LogFmt("ExeRun: applying %u raw patches", kRawPatchCount);
    InstallQuietPatches("exe-run");   // 游戏入口点：这里 gamemd.exe 一定已映射
    bool allOk = true;
    for (unsigned int i = 0; i < kRawPatchCount; ++i) {
        if (!WriteVerified(kRawPatches[i], "ExeRun"))
            allOk = false;
    }
    LogFmt("ExeRun: patches %s", allOk ? "APPLIED" : "INCOMPLETE");
    return 0;
}

// ---- 观测 HouseClass::BeginProduction 的真实调用（生产语义学习）--------------------------
// 入口 0x4FA350：__thiscall，4 个栈参数（ret 0x10）。先只记录、不改变行为；
// 等拿到 AI 触发的合法参数样本后，再把 produce 命令改成走这条原版路径。
DEFINE_HOOK(0x4FA350, YRHook_BeginProduction_Probe, 0x5)
{
    if (!g_probeBeginProd)
        return 0;
    GET_STACK(DWORD, a1, 0x4);
    GET_STACK(DWORD, a2, 0x8);
    GET_STACK(DWORD, a3, 0xC);
    GET_STACK(DWORD, a4, 0x10);
    LogFmt("BeginProduction: this=%08X a1=%08X a2=%08X a3=%08X a4=%08X", (unsigned)R->ECX(), a1, a2, a3, a4);
    FlushLog();
    return 0;
}

// ---- 确定性播种：拦下场景初始化里的 call Game::InitRandom（0x5C489C）--------------------
// 背景：Game::InitRandom 自身会做 Game::Seed = <时钟>()，所以配置的种子会被冲掉；
// 该调用点位于场景初始化路径（其后紧跟读 Game::Seed 的日志调用）。
DEFINE_HOOK(0x5C489C, YRHook_ScenarioInitRandom, 0x5)
{
    if (g_fixedSeed > 0) {
        Game::Seed = g_fixedSeed;
        new (&ScenarioClass::Instance->Random) Randomizer((DWORD)g_fixedSeed);
        LogFmt("seed: forced Game::Seed=%d + reseeded scenario RNG (skipped game InitRandom)", g_fixedSeed);
        FlushLog();
        return 0x5C48A1;   // 跳过原 call Game::InitRandom
    }
    return 0;
}

// ---- 确定性播种（正解）：改 Randomizer 构造函数的种子实参 -----------------------------
// 背景：早先钉在 0x5C489C 的"跳过 Game::InitRandom"只在个别路径触发（直进场景实测不触发），
// 因此局内随机数仍由游戏按时钟播种：同配置两次运行在帧 2 就分叉（随机数状态即不同）。
// 构造函数 0x65C6D0 从栈上取种子（反汇编：`mov ebp,[esp+0x28]` = 入口处 [esp+4]），
// 在入口改写这个实参即可覆盖所有播种点（含 ScenarioClass::Random 与 Randomizer::Global）。
DEFINE_HOOK(0x65C6D0, YRHook_RandomizerCtor, 0x5)
{
    if (g_fixedSeed > 0) {
        DWORD orig = R->Stack<DWORD>(0x4);
        R->Stack<DWORD>(0x4, (DWORD)g_fixedSeed);
        LogFmt("seed: Randomizer ctor this=%08X arg=%u -> forced %d (caller %08X)",
               (unsigned)R->ECX(), (unsigned)orig, g_fixedSeed, (unsigned)R->Stack<DWORD>(0x0));
        FlushLog();
    }
    return 0;
}

// ---- 生产语义学习（第 3 日遗留）：谁创建 FactoryClass、谁排产、何时完成 -------------------
// 只记录，不改变行为（ProbeBeginProd=1 打开）。早先猜的 0x4FA350 从未被调用，
// 因此改为从已知地址（YRpp FactoryClass）反查真实调用链。
DEFINE_HOOK(0x4C98B0, YRHook_FactoryCtor_Probe, 0x5)
{
    if (!g_probeBeginProd)
        return 0;
    LogFmt("factory-ctor: this=%08X caller=%08X", (unsigned)R->ECX(), (unsigned)R->Stack<DWORD>(0x0));
    return 0;
}

DEFINE_HOOK(0x4C9C70, YRHook_DemandProduction_Probe, 0x5)
{
    if (!g_probeBeginProd)
        return 0;
    GET_STACK(DWORD, pType, 0x4);
    GET_STACK(DWORD, pOwner, 0x8);
    GET_STACK(DWORD, shouldQueue, 0xC);
    LogFmt("demand-prod: this=%08X pType=%08X pOwner=%08X queue=%u caller=%08X",
           (unsigned)R->ECX(), (unsigned)pType, (unsigned)pOwner, (unsigned)shouldQueue, (unsigned)R->Stack<DWORD>(0x0));
    return 0;
}

// 注意 size=6：该函数前 3 条指令共 6 字节（83 EC 0C / 56 / 8B F1），用 5 会劈开 `8B F1` 导致调用即崩。
DEFINE_HOOK(0x4C9FF0, YRHook_AbandonProduction_Probe, 0x6)
{
    if (!g_probeBeginProd)
        return 0;
    LogFmt("abandon-prod: this=%08X caller=%08X", (unsigned)R->ECX(), (unsigned)R->Stack<DWORD>(0x0));
    return 0;
}

DEFINE_HOOK(0x4CA1A0, YRHook_CompletedProduction_Probe, 0x5)
{
    if (!g_probeBeginProd)
        return 0;
    LogFmt("completed-prod: this=%08X caller=%08X", (unsigned)R->ECX(), (unsigned)R->Stack<DWORD>(0x0));
    return 0;
}

// ---- 载入画面：不绘制 ----------------------------------------------------------------
// LoadProgressManager::Draw (0x552D60)：__thiscall 无参（唯一调用点 0x687588 之后没有 add esp），
// 入口 5 字节恰好是一条指令（B8 58 12 00 00 = mov eax,0x1258），故 5 字节 hook 安全。
// 跳过后窗口不再显示"載入中…/进度条/单位简介/地图预览"那张图，直接进入对局画面。
DEFINE_HOOK(0x552D60, YRHook_LoadScreenDraw, 0x5)
{
    if (g_skipLoadingScreen)
        return (DWORD)(uintptr_t)&Stub_Ret0;   // 直接回到调用者，什么都不画
    return 0;
}

// ---- 音乐兜底：进局前不让 ThemeClass 播/排队 -------------------------------------------
// 正常情况下靠 ThemeClass::ScoresPresen=0 已足够；这里再挡一层，防止有路径绕过该开关。
// 两个入口(0x720BB0 Play / 0x720B20 Queue)都是 __thiscall 1 参 -> ret 4。
DEFINE_HOOK(0x720BB0, YRHook_ThemePlay_Mute, 0x5)
{
    if (g_muteAll || g_noSound || (g_muteBeforeMatch && !(g_ctrl && g_ctrl->inMatch)))
        return (DWORD)(uintptr_t)&Stub_Ret4;
    return 0;
}
DEFINE_HOOK(0x720B20, YRHook_ThemeQueue_Mute, 0x5)
{
    if (g_muteAll || g_noSound || (g_muteBeforeMatch && !(g_ctrl && g_ctrl->inMatch)))
        return (DWORD)(uintptr_t)&Stub_Ret4;
    return 0;
}

// ---- 设置加载点：读 SPAWN.INI ----------------------------------------------------------
DEFINE_HOOK(0x6BC0D7, YRHook_WinMain_LoadSettings, 0x5)
{
    LogFmt("milestone: WinMain_LoadSettings reached");
    InstallQuietPatches("load-settings");
    LoadSpawnConfig();
    EnsureCtrl();
    EnsureObs();
    return 0;
}

// ---- 第 2 日：主循环帧边界（暂停 / 按步推进）------------------------------------------
// 生态依据：Phobos src/Commands/FrameByFrame.cpp DEFINE_HOOK(0x55D360, MainLoop_FrameStep_Begin, 0x5)
//   暂停时跳到帧尾 0x55DEDB（跳过帧体）；帧尾三处（0x55D871/0x55DEC1/0x55DED5, size 6）递减步数。
// ---- 窗口清扫线程 ----------------------------------------------------------------
// 为什么需要线程：游戏一旦停在模态对话框（例如 MO 的"无法启始，请重新安装。"），主循环钩子根本不执行，
// 靠帧钩子无法保持"无窗口"。这里用 400ms 的后台清扫兜底：进局前（或 Headless）持续隐藏本进程所有可见窗口。
static volatile long g_sweepStarted = 0;
DWORD WINAPI WindowSweepThread(LPVOID)
{
    LogFmt("window: sweep thread running (headless=%d hideUntilMatch=%d)", g_cfg.Headless, g_hideUntilMatch);
    int sweeps = 0, hideTotal = 0;
    for (;;) {
        bool const tight = (g_noWindow != 0) || (g_cfg.Headless != 0) || g_hideUntilMatch;
        Sleep(tight ? 150 : 400);
        const bool inMatch = (g_ctrl && g_ctrl->inMatch != 0);
        if (g_cfg.Headless || (g_hideUntilMatch && !inMatch)) {
            const int n = HideAllOwnWindows();
            hideTotal += n;
            if (++sweeps <= 5 || n > 0 || (sweeps % 25) == 0) {
                LogFmt("window: sweep #%d hid=%d total=%d", sweeps, n, hideTotal);
                FlushLog();   // 线程自己刷盘：主线程可能卡在模态对话框里，不会再调 FlushLog
            }
        } else if (g_hideUntilMatch && inMatch && !g_windowShown) {
            g_windowShown = true;
            SetOwnWindowVisible(true, "match start (sweep)");
        }
    }
    return 0;
}

// ---- 引擎暂停自测（PauseTest>0）：回答"一次暂停 / 一次取消暂停各要多久" -------------------------
// 判据（都在游戏主线程上量，不靠外部轮询）：
//   * 暂停"生效" = 帧起点钩子再次进来，而中途**没有**任何帧尾钩子（说明引擎已跳过整帧逻辑）
//   * 恢复"生效" = 取消暂停后第一个走完的帧（帧尾钩子第一次触发）
//   * 暂停期间记主循环迭代数 → 判断引擎暂停是否忙等（CPU 代价）
static int   s_ptPhase = 0;          // 0=待开始 1=暂停中 2=已请求恢复 3=结束
static int   s_ptCycle = 0;
static long  s_ptIter = 0;           // 暂停期间的主循环迭代数
static long  s_ptFrameEnds = 0;      // 暂停期间仍走完"帧尾"的次数（引擎暂停不会跳帧尾）
static long  s_ptFrameBefore = 0;    // 暂停生效时的游戏帧号（0xA8ED84）
static long  s_ptFramesBefore = 0;
static bool  s_ptEffectLogged = false;
static long long s_ptTPause = 0, s_ptTHold = 0, s_ptTResume = 0;

static void PauseSelfTestTick()
{
    if (g_pauseTest <= 0 || !g_ctrl || !g_ctrl->inMatch)
        return;
    if (s_ptPhase == 0) {
        if (g_ctrl->currentFrame - g_ctrl->startFrame < 120)
            return;                                  // 等开局稳定（前 120 帧还有载入/初始化）
        s_ptFramesBefore = g_ctrl->framesRan;
        s_ptIter = 0;
        s_ptFrameEnds = 0;
        s_ptEffectLogged = false;
        s_ptTPause = QpcNow();
        LogFmt("pause-test: cycle %d/%d REQUEST at frame %ld (framesRan=%ld)",
               s_ptCycle + 1, g_pauseTest, g_ctrl->currentFrame, s_ptFramesBefore);
        EnginePause("selftest");
        s_ptPhase = 1;
        FlushLog();
        return;
    }
    if (s_ptPhase != 1)
        return;
    if (!s_ptEffectLogged) {
        s_ptEffectLogged = true;
        s_ptTHold = QpcNow();
        s_ptFrameBefore = *reinterpret_cast<volatile long*>(0xA8ED84u);
        LogFmt("pause-test: EFFECT - %.3f ms from request to first paused loop iteration (framesRan=%ld, gameFrame=%ld)",
               QpcUs(s_ptTPause, s_ptTHold) / 1000.0, g_ctrl->framesRan, s_ptFrameBefore);
        FlushLog();
        return;
    }
    ++s_ptIter;
    const double held = QpcUs(s_ptTHold, QpcNow()) / 1000.0;
    if (held >= (double)g_pauseTestHoldMs) {
        s_ptTResume = QpcNow();
        const long frameAfter = *reinterpret_cast<volatile long*>(0xA8ED84u);
        LogFmt("pause-test: HOLD %.0f ms, %ld loop iterations while paused (%.0f iter/s); gameFrame %ld -> %ld (%s), frameEnds while paused=%ld, Scenario+0x62C=%ld",
               held, s_ptIter, s_ptIter * 1000.0 / (held > 0 ? held : 1.0),
               s_ptFrameBefore, frameAfter, (frameAfter == s_ptFrameBefore) ? "FROZEN" : "ADVANCED",
               s_ptFrameEnds, PauseRefCount());
        EngineUnpause("selftest");
        s_ptPhase = 2;
        FlushLog();
    }
}

static void PauseSelfTestFrameEnd()
{
    if (g_pauseTest <= 0)
        return;
    if (s_ptPhase == 1) {   // 暂停期间仍会走到帧尾（引擎暂停只跳逻辑、不跳帧尾）→ 计数，不打日志
        ++s_ptFrameEnds;
        return;
    }
    if (s_ptPhase != 2)
        return;
    LogFmt("pause-test: RESUME - %.3f ms from unpause call to first completed frame (framesRan=%ld, delta=%ld)",
           QpcUs(s_ptTResume, QpcNow()) / 1000.0,
           g_ctrl ? g_ctrl->framesRan : -1, g_ctrl ? (g_ctrl->framesRan - s_ptFramesBefore) : -1);
    s_ptPhase = 0;
    ++s_ptCycle;
    if (s_ptCycle >= g_pauseTest) {
        s_ptPhase = 3;
        LogFmt("pause-test: DONE (%d cycles)", s_ptCycle);
    }
    FlushLog();
}

DEFINE_HOOK(0x55D360, YRHook_FrameStep_Begin, 0x5)
{
    if (!g_ctrl)
        EnsureCtrl();
    if (g_ctrl && g_ctrl->paused && g_ctrl->steps <= 0) {
        if (g_pauseEngine) {
            // 引擎暂停模式（PauseEngineMode=1）：本帧照常往下走，由引擎自己读到 Scenario[+0x62C] != 0
            // 而跳过整帧逻辑。好处：走引擎自己的暂停路径（消息泵/绘制保留、内部计时被修正），
            // 隐藏窗口下也不会出现"未响应"；代价：暂停期间主循环仍在空转（PauseTest 会量出来）。
            if (!g_enginePaused)
                EnginePause("ctrl paused=1");
            PauseSelfTestTick();
            return 0;
        }
        // 跳帧模式（默认）：维持消息泵与计时（等价 Phobos FrameStepMainLoop 的 CallBack），
        // 但不执行帧体；Sleep(1) 避免忙等把一个核跑满（8 实例时尤其重要）。
        PauseSelfTestTick();
        Game::CallBack();
        Sleep(1);
        return 0x55DEDB;
    }
    if (g_enginePaused && g_pauseTest == 0)
        EngineUnpause("ctrl paused=0");
    PauseSelfTestTick();   // 引擎暂停自测（仅 PauseTest>0 时动作）
    ProcessCommands();     // 本帧会执行：先消费训练侧命令（在游戏主线程上）
    return 0;
}

DEFINE_HOOK_AGAIN(0x55D871, YRHook_FrameStep_End, 0x6)
DEFINE_HOOK_AGAIN(0x55DEC1, YRHook_FrameStep_End, 0x6)
DEFINE_HOOK(0x55DED5, YRHook_FrameStep_End, 0x6)
{
    if (g_ctrl) {
        // 只有"真正跑完一帧游戏逻辑"才计数：引擎暂停（Scenario+0x62C != 0）期间主循环仍会走到帧尾，
        // 但那不是一帧游戏；若照数会给训练侧造成"暂停了帧号还在涨"的假象（含脚本暂停/影片暂停/失焦暂停）。
        if (PauseRefCount() <= 0) {
            if (g_ctrl->steps > 0)
                g_ctrl->steps--;
            g_ctrl->framesRan++;
        }
        g_ctrl->currentFrame = *reinterpret_cast<volatile long*>(0xA8ED84u);
        g_ctrl->seed = Game::Seed;
    }
    // 启动阶段（进局前）保持窗口隐藏：不只隐藏一次——游戏自己（或错误对话框）会重新显示窗口，
    // 这里周期性复查并把任何可见窗口重新藏起来；Headless 则始终隐藏。
    if (!g_cfg.Headless && g_hideUntilMatch) {
        const bool inMatch = (g_ctrl && g_ctrl->inMatch != 0);
        if (!inMatch) {
            if (++g_hideTick >= 16 || !g_windowHidden) {   // 每 16 帧复查一次，避免每帧枚举窗口
                g_hideTick = 0;
                const int n = HideAllOwnWindows();
                if (n > 0 && !g_windowHidden) { g_windowHidden = true; LogFmt("window: hidden (pre-match sweep, %d)", n); }
            }
        } else if (!g_windowShown) {
            g_windowShown = true;
            SetOwnWindowVisible(true, "match start");
        }
    }
    PauseSelfTestFrameEnd();   // 引擎暂停自测：恢复判定（PauseTest>0 时动作）
    SwFireTestTick();          // 超级武器实测（SwFireTest>0 时动作一次）
    WriteObs();          // 帧边界快照（实体/头部/生产/支援技能）
    WriteTerrain(false); // v6：地形区（按 ObsTerrainPeriod 节流；换图立即全写）
    return 0;
}

// ---- CD/NoCD 决策点：此时安装开局调用点补丁（必须早于 Main_Game 的 InitGame）------------
DEFINE_HOOK(0x6BD7CB, YRHook_WinMain_InstallSpawn, 0x5)
{
    LogFmt("milestone: WinMain_NoCDDecision reached (install point for spawn patches)");
    InstallQuietPatches("ncd-decision");

    // 可选：开场 logo/Intro 跳过（此处才是配置已读到的时机；两个补丁分开开关便于定位）
    if (g_skipIntroBranch) {
        static const unsigned char expectIntro[5] = { 0xF6, 0x05, 0x60, 0xE9, 0xA8 };  // test byte [0xA8E960],4
        PatchJump5(0x52CB50u, 0x52CB6Eu, expectIntro, "SkipIntro(InitIntro)");
    }
    if (g_skipLogoLoad) {
        static const unsigned char expectLogo[5] = { 0x8B, 0xD5, 0xB9, 0x20, 0x5F };   // mov edx,ebp; mov ecx,0x825F20
        PatchJump5(0x52C5E0u, 0x52C5F8u, expectLogo, "SkipLogoLoad(InitGame)");
    }
    // 进局前静音：两个原版总开关置 0，原值留到进局时恢复
    //   VocClass::VoicesEnabled (0x8464AC) —— 音效/语音总开关
    //   ThemeClass::ScoresPresen (0xA8EC74) —— 音乐总开关
    if (g_muteBeforeMatch || g_muteAll) {
        // 原值已在 SyringeHandshake（进程启动）抓过并置零，这里只是再确认一次（幂等）
        SaveAndZeroMasterSwitches("install");
        LogFmt("audio: muted%s (orig voices=%d scores=%d)", g_muteAll ? " for good (MuteAll)" : " before match",
               (int)g_voicesOrig, (int)g_scoresOrig);
    }

    // 启动阶段先藏起来：载入画面/地图预览/进度条一概看不见（进局时再显示）
    if (g_cfg.Headless || g_hideUntilMatch) {
        SetOwnWindowVisible(false, "install");
        g_windowHidden = true;
    }
    if (InterlockedCompareExchange(&g_sweepStarted, 1, 0) == 0) {
        HANDLE th = CreateThread(nullptr, 0, &WindowSweepThread, nullptr, 0, nullptr);
        if (th) { CloseHandle(th); LogFmt("window: sweep thread started"); }
    }

    if (g_cfg.Enabled && !g_installed) {
        g_installed = true;
        // 原字节：E8 ?? ?? ?? ??（call 0x52D9A0）
        static const unsigned char expectA[5] = { 0xE8, 0xC8, 0x0B, 0x0A, 0x00 };   // 0x48CDD3
        static const unsigned char expectB[5] = { 0xE8, 0xF1, 0x09, 0x0A, 0x00 };   // 0x48CFAA
        const bool a = PatchCallRel32(0x48CDD3u, (void*)&Spawn_StartGame, expectA);
        const bool b = PatchCallRel32(0x48CFAAu, (void*)&Spawn_StartGame, expectB);
        LogFmt("spawn: call-site patches: 0x48CDD3=%s 0x48CFAA=%s", a ? "ok" : "FAIL", b ? "ok" : "FAIL");

        // 局身份：MO 下上面两处调用点已被 cncnet5.dll 改写（签名失配；见 docs/mental-omega.md §3.1），开局不经过我们，
        // 所以另在引擎自己的 ScenarioClass::StartScenario 入口挂运行时钩子。
        // 位置：0x683AB0，入口 6 字节 = 81 EC EC 00 00 00（sub esp,0xEC）；Ares 的站点在函数体内
        // （0x683C70/0x683D05），不抢同一处。先校验字节，不匹配就不写（自愈）。
        if (g_matchDetect) {
            static const unsigned char expectScen[6] = { 0x81, 0xEC, 0xEC, 0x00, 0x00, 0x00 };
            const bool sc = PatchJumpN(0x683AB0u, (void*)&Hook_StartScenario_Entry, expectScen, 6, "MatchDetect(StartScenario)");
            g_matchScenHook = sc ? 1 : -1;
            LogFmt("match: StartScenario(0x683AB0) entry hook %s", sc ? "installed" : "SKIPPED (signature mismatch)");
        }
        else {
            g_matchScenHook = -2;
            LogFmt("match: detection disabled (MatchDetect=0)");
        }
    }
    FlushLog();
    return 0;
}
