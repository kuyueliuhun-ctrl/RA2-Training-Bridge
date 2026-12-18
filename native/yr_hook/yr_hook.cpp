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
#include <algorithm>
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include <stdarg.h>
#include <unordered_map>
#include <unordered_set>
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
#include <EventClass.h>     // 2026-10-28：deploy 的事件队列路径（EventClass::AddEvent）
#include <HouseClass.h>
#include <TiberiumClass.h>   // v10（R8）：cargo_cap 的价值口径换算需要 TiberiumClass::Value
#include <SidebarClass.h>    // v11（R1 正解）：原生侧栏枚举（NEKO 同款口径）
#include <MPGameModeClass.h>
#include <WWMouseClass.h>
#include <MapClass.h>
#include <DisplayClass.h>
#include <TacticalClass.h>
#include <PlanningTokenClass.h>
#include <FactoryClass.h>
#include <BuildingTypeClass.h>
#include <BuildingClass.h>
#include <UnitTypeClass.h>
#include <InfantryTypeClass.h>
#include <AircraftTypeClass.h>
#include <AircraftClass.h>
#include <BulletClass.h>
#include <UnitClass.h>
#include <InfantryClass.h>
#include <WeaponTypeClass.h>
#include <CellClass.h>
#include <OverlayTypeClass.h>
#include <TerrainClass.h>       // 内含 TerrainTypeClass.h（树/岩石等地表物）
#include <FactoryClass.h>       // 生产队列（v7；已在别处包含，这里显式声明依赖）
#include <SuperClass.h>         // v7：支援技能（就绪/剩余充能帧）
#include <TActionClass.h>
#include <TriggerTypeClass.h>
#include <Memory.h>

// ---- 窗口控制：启动阶段隐藏、进局显示（只按本进程 PID 找窗口，不依赖窗口标题）------------
namespace { void LogFmt(char const* fmt, ...); void FlushLog(); }
static int AresCameoReport(unsigned* addr, int counts[4], int* i1, int* t1, int* v1, unsigned* cf1);
static void RequestSidebarRepaint();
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
    // 关键：guard page 也是 MEM_COMMIT + 可写保护位，但访问会抛 STATUS_GUARD_PAGE_VIOLATION。
    // 2026-10-19 实测：MuteAll 在 0xA8EC74 命中 guard page，进程直接死（0x80000001 @ yr_hook+0x973D）。
    if (mbi.Protect & (PAGE_GUARD | PAGE_NOACCESS))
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
// v10（R8）：矿格扫描的前置声明（定义在 WriteObs 之后，BeginMatch/WriteObs 会先用到）
static void OreTick();
static void OreReset(char const* why);

// ---- 控制块 v3（每实例一份命名共享内存；训练侧读写，无需逐帧文件 IO）-------------------
// 命令槽有**两个视图**，都按同一个下标（cmd_write % 16）寻址：
//   ① 兼容视图 legacy[16][5]：与历史版本逐字节一致（旧脚本按 20B 步长读写仍然有效）
//   ② 扩展视图 slots[16]：多幂等键/类型文本，并由 DLL 回填 status/done_frame/error
// 新客户端两个视图都写（基本字段一致）；DLL 永远把执行结果写进扩展视图。
// 幂等：扩展视图 req_lo/req_hi 非 0 时，同一 req 只执行一次（重复投递回放上次结果）。
struct CtrlSlot
{
    long seq;          // 1..（非 0 表示该槽有效）
    long opcode;       // 1=move 2=attack 3=stop 4=deploy 5=produce 6=place 7=canplace 8=canbuild 9=mission
    long entity_id;    // 执行者实体 id（produce/place/canbuild 时是房号；mission 时是执行者单位；-1 = 本机玩家）
    long p1, p2;       // 参数（move/place：格坐标 x,y；attack：目标实体 id；produce/canplace/canbuild：类型哈希；
                       //       mission：p1 = 任务下标 0..31，p2 = 目标实体 id（<=0 = 无目标））
    long req_lo;       // 幂等键低 32 位（0 = 不做幂等）
    long req_hi;       // 幂等键高 32 位
    long type_hash;    // 类型哈希（produce/place/canplace/canbuild 便于人读；0 = 忽略）
    long status;       // DLL 回填：0 未处理 / 1 接受 / 负值 = 错误码（见 §状态码）
    long done_frame;   // DLL 回填：执行时的引擎帧号
    // ---- v4（需求 R4：「谁的问题」）--------------------------------------------------
    // fault：拒绝归属，训练侧据此分辨"模型选错"还是"训练侧自己没算准"：
    //   0 = 无（接受）            1 = 模型/调用方选错（请求本身不成立：类型/实体/房号/格子/任务下标不存在或越界）
    //   2 = 引擎按自己的规则拒绝（资金/前置/上限/无生产建筑/无待放建筑/附近无空格/单位做不了）
    //   3 = 训练框架或配置（控制未开、模式不支持、查询被配置关闭、幂等重放）
    //   4 = 前置谓词说"可以"、引擎仍拒绝 ⇒ 训练侧的合法性模型没算准（pre_state = 1）
    long fault;
    // pre_state：执行前的**前置谓词**答案（由 DLL 自己问引擎得到的，不是训练侧算的）：
    //   -9 = 未做前置判定   1 = 可以（引擎说行）   0 = 不可以   -1 = 暂不可以   9 = 未知（全表查询还没扫到）
    long pre_state;
    long pre_reason;   // 前置谓词/查询的原因码（canbuild：kBuildReason_*；place：1 可放 / 0 不可放）
    // ---- v4（需求 R6：类型名完整性）----
    // 一个类型在命令回执里有四份可对账的标识：显示名（完整或长度自证）、hash、INI 段名、类别内下标。
    long type_ini_id;      // 类别内下标（INI 列表次序；-1 = 不知道）
    // ---- v5（需求 R11）：deploy 的后置状态（其他 opcode 恒 -1）----
    // post_state：-1 = 不适用（非 deploy） / 0 = 没有产生部署产物 / 1 = 已确认产生部署产物 /
    //             2 = 已受理但当前帧还看不到产物（部署动画/延迟，训练侧应继续观测）
    long post_state;
    long post_entity_id;   // post_state 1 = 部署产物，3 = 升级所在的原建筑（0 = 不适用）
    char type_id[64];      // 显示名（Type->Name，与 obs 类型目录同口径）
    char type_ini_name[24]; // INI 段名（Type->ID，如 "GAPOWR"）
    char error[64];        // DLL 回填：错误文本（空 = 接受）
};

struct CtrlBlock
{
    unsigned int magic;         // 'RArC'
    unsigned int version;       // 5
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
    volatile long last_fault;       // v4：最近一次 fault（0 无 / 1 模型选错 / 2 引擎拒绝 / 3 框架配置 / 4 前置误判）
};
static const unsigned int kCtrlMagic = 0x43724152u;  // "RArC"
CtrlBlock* g_ctrl = nullptr;

// v4（需求 R4）：拒绝归属 —— 训练侧要能判断"是模型选错，还是训练侧自己没算准"。
// 判定规则（写侧一处算，读侧只看字段）：
//   * 先看前置谓词答案 pre_state（由 DLL 直接问引擎得到，不是训练侧算的）：
//       pre_state == 1（前置谓词说"行"）而引擎仍拒绝  ⇒ fault = 4（训练侧的合法性模型没算准）
//       pre_state == 0/-1（前置谓词说"不行"）仍下发   ⇒ fault = 1（模型选错：它自己的掩码就写着不许）
//   * 没有前置谓词的动作（move/attack/mission…）按错误码静态归类（下表 FaultOf）。
static const long kFault_None     = 0;   // 接受，无归属问题
static const long kFault_Request  = 1;   // 模型/调用方选错（请求本身不成立）
static const long kFault_Engine   = 2;   // 引擎按自己的规则拒绝（训练侧应能通过谓词预判）
static const long kFault_Harness  = 3;   // 训练框架/配置（控制未开、模式不支持、查询被配置关闭、幂等重放）
static const long kFault_Precheck = 4;   // 前置谓词说"可以"、引擎仍拒绝 ⇒ 训练侧没算准
// pre_state 取值（前置谓词/查询答案）
static const long kPre_None    = -9;   // 未做前置判定
static const long kPre_No      = 0;    // 前置判定：不可以（引擎 0 = Unbuildable）
static const long kPre_Yes     = 1;    // 前置判定：可以（引擎 1 = Buildable）
static const long kPre_Temp    = -1;   // 前置判定：暂不可以（引擎 -1 = TemporarilyUnbuildable）
static const long kPre_Unknown = 9;    // 未知（如全表查询尚未扫到该类型）
// v5（R11）：deploy 后置状态
static const long kPost_None    = -1;   // 无专门的后置状态
static const long kPost_No      = 0;    // 没有产生部署产物
static const long kPost_Yes     = 1;    // 已确认产生部署产物（post_entity_id 给出新建筑 id）
static const long kPost_Pending = 2;    // 已受理，但当前帧还看不到产物（部署动画/延迟）
static const long kPost_UpgradeAttached = 3; // 升级已安装，post_entity_id 是原建筑。
static const long kPost_PowerChargeConsumed = 4; // 支援技能已消耗充能。
static const long kPost_ProductionQueued = 5;   // 游戏工厂的等待队列确认追加了一件。
static constexpr long kPost_GroupAssigned = 6;
static constexpr long kPost_NativeSelected = 7;
static constexpr long kPost_SelectedOrderIssued = 8;
static constexpr long kPost_WaypointQueued = 9;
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

#include "command_plan.inc"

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
    if (g_ctrl->magic != kCtrlMagic || g_ctrl->version != 5) {
        memset(g_ctrl, 0, sizeof(CtrlBlock));
        g_ctrl->magic = kCtrlMagic;
        g_ctrl->version = 5;   // v5：v4 + post_state/post_entity_id（R11 deploy 后置状态）
    }
    EnsureCommandPlans(h);
    LogFmt("ctrl: shared memory '%s' ready (v5, sizeof=%u, slot=%u, legacy_off=%u, slots_off=%u, paused=%ld steps=%ld)",
           g_ctrlName, (unsigned)sizeof(CtrlBlock), (unsigned)sizeof(CtrlSlot),
           (unsigned)((char*)g_ctrl->legacy - (char*)g_ctrl), (unsigned)((char*)g_ctrl->slots - (char*)g_ctrl),
           g_ctrl->paused, g_ctrl->steps);
}

// ---- 观测快照（帧边界写入；seqlock：seq 奇=写入中，偶=稳定）-------------------------
// ---- 观测段容量（v5）------------------------------------------------------------------
// v5 相比 v3/v4：类型目录 512 -> 2048 且**带名称**与类型级属性；实体表上限可配，默认使用完整段容量。
// 实体新增 relation/alive/controllable/visible/veterancy/passengers/cap_flags。
// 写入策略：只写「实际数量」那部分（entity_count 条），读侧按 count 截断 —— 每帧写量正比于场上实体数。
static const long kObsTypeCap   = 2048;
static const long kObsEntityCap = 16384;
static int  g_obsMaxEntities    = kObsEntityCap;  // 可通过 ObsMaxEntities 调低（200..kObsEntityCap）
static const long kObsTypeFlag_Engineer   = 1;   // 步兵：工程师
static const long kObsTypeFlag_Deployable = 2;   // 有 DeploysInto（可展开/落地）
static const long kObsTypeFlag_Transport  = 4;   // 可载员（type->Passengers > 0）
static constexpr long kObsEntityRepairKnown = 1 << 8; // This own building publishes the wrench state.
static constexpr long kObsEntityRepairActive = 1 << 9;
static constexpr long kObsVehicleCanRepair = 1 << 10; // On vehicles only; aircraft use their own bit layout.
static bool IsRepairDrone(TechnoClass const& actor, TechnoTypeClass const* type)
{
    if (!type || actor.WhatAmI() != AbstractType::Unit || _stricmp(type->ID, "SDRN") != 0)
        return false;
    auto const* weapon = actor.GetWeapon(0);
    return weapon && weapon->WeaponType && weapon->WeaponType->Damage < 0;
}
// Optional v18 fields. Earlier v18 hooks never set AircraftKnown/ AirfieldAreaObserved.
static constexpr long kObsAircraftKnown = 1 << 10;
static constexpr long kObsAircraftAirborne = 1 << 11;
static constexpr long kObsAircraftReturning = 1 << 12;
static constexpr long kObsAirfieldAreaObserved = 1 << 13;
static constexpr int kObsControlGroupShift = 3;
static constexpr long kObsControlSelected = 1 << 7;
static constexpr long kObsControlSelectionKnown = 1 << 14;
static constexpr long kObsControlOnScreen = 1 << 15;
static constexpr int kObsAircraftAmmoShift = 16;
static constexpr long kObsAircraftAmmoMax = 0x7FFF;
static constexpr int kObsAirfieldRadius = 5; // Squared Euclidean in native CellStruct coordinates.
// Shared by type and production flags. Zero means the publisher did not report a lane.
enum class ProductionLane : long {
    Unknown = 0, Construction = 1, Defense = 2, Barracks = 3,
    WarFactory = 4, Airfield = 5, Shipyard = 6,
};
static constexpr int kObsProductionLaneShift = 8;

static long EncodeProductionLane(ProductionLane lane)
{
    return static_cast<long>(lane) << kObsProductionLaneShift;
}

// 类型目录条目（训练侧用 hash 指代类型，v5 起同时带名称/视距/载员等类型级属性）
// v9（需求 R6「类型名完整性」）：name 24 -> 48，并补两个字段，使每个类型**完整可指代**：
//   - name_len：引擎名字的真实长度；>= sizeof(name) 时表示被截断（读侧据此判"不完整"，不再静默）
//   - ini_id  ：该类型在其类别数组里的下标 = rules(md).ini 里 [BuildingTypes]/[VehicleTypes]/
//               [InfantryTypes]/[AircraftTypes] 的枚举次序（地图/存档里的数字 id 同源）
// 口径：类型身份 = hash，或 (kind, ini_id)；名字是给人读的第三份标识。
struct ObsTypeEntry
{
    long hash;         // Fnv1a(name)：跨会话/跨局稳定的主键（命令通道也用它指代类型）
    long kind;         // 1 建筑 2 载具 3 步兵 4 飞行器 5 超武
    long sight;        // 类型视距（格）
    long ammo;         // 类型弹药（0 = 不适用）
    long passengers;   // 类型载员位
    long flags;        // kObsTypeFlag_*
    long ini_id;       // v9（R6）：类别内下标 = rules(md).ini 列表次序（地图/存档数字 id 同源）
    long name_len;     // v9（R6）：显示名真实长度（>= sizeof(name) 表示被截断）
    char name[64];     // v9（R6）：显示名（TypeClass::Name，ASCII；引擎里是 char[0x31]）
    char ini_name[24]; // v9（R6）：INI 段名（TypeClass::ID，如 "GAPOWR"；引擎里是 char[0x18]）
};

// v9：显示名字段长度（读侧按 name_len >= 此值 判截断；写侧用 sizeof(ObsTypeEntry::name)）
static const long kObsTypeNameLen = 64;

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
    long whatami;     // AbstractType（1=Unit 2=Aircraft 6=Building 15=Infantry …；不是 0/1/2 旧表）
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
    // ---- v10（R8）：采矿车/运输的货量 ----
    long cargo;             // 当前载货量 = StorageClass::GetTotalValue()，**价值口径**（0 = 空/不适用）
    long cargo_cap;         // 载货上限，**价值口径** = Storage x TiberiumClass::Value（与 cargo 同量纲）
    long cargo_units_cap;   // 载货上限的**数量口径**（TechnoTypeClass::Storage 原值，如采矿车 20）
    // ---- v11（R10/R12）：身份代次与满血量 ----
    // unique_id：引擎 AbstractClass::UniqueID（ScenarioClass 单调分配；同一地址被新对象复用时必然变化）。
    // 训练侧身份键 = (id, unique_id)；id 本身也做了“不复用”处理（见 EntityIdFor）。
    long unique_id;
    // max_health：类型满血量 = ObjectTypeClass::Strength（-1 = 该实体没有类型对象，未知）。
    long max_health;
    // ---- v13：部署（deploy）能力与状态 ----
    // 类型是否支持部署：InfantryTypeClass::Deployer / UnitTypeClass::DeploysInto、
    // DeployToFire、IsSimpleDeployer；Aircraft 没有专用标志，近似用 DeployTime > 0。
    long can_deploy;
    // 当前是否处于“部署完成”状态：InfantryClass::IsDeployed / UnitClass::Deployed；
    // 飞行器没有稳定布尔字段（不能用 Mission 28=Wait 冒充），只保留 IsDeploying 过渡。
    long is_deployed;
    // 0 = 未部署，1 = 正在部署，2 = 已部署，3 = 正在取消部署。
    long deploy_state;
    // 0 = 无，1 = 变成建筑（MCV），2 = 原地固定（GI），3 = 载具/飞行器模式（换武器/buff），
    // 5 = 建筑切换主要建筑（TogglePrimaryFactory）。
    long deploy_kind;
    // v14：建筑是否为所属房的主要建筑（主生产/主防御/主兵营等）。
    long is_primary;
};

static bool ReadPluginRoute(long id, unsigned int uniqueId, long points[3][2],
                            long& count, long& next);

// ---- 生产队列 / 支援技能（v7）----------------------------------------------------------
// 生产：把 FactoryClass 的当前产物 + 进度 + 队列长度摊出来（训练侧不用去猜侧栏状态）。
// 支援技能：逐房列出 SuperClass（类型 hash + 就绪 + 剩余充能帧），配合 ctrl 的 SW 触发即可闭环。
static const long kObsProdCap  = 256;
static const long kObsSuperCap = 128;
static const long kObsProdFlag_Suspended = 1;   // IsSuspended（可暂停于完工前）
static const long kObsProdFlag_Mine      = 2;   // 该房是本机玩家
static const long kObsProdFlag_Ready     = 4;   // 已完工待放的建筑
static const long kObsProdFlag_ReadyKnown = 8;  // 旧 DLL 仅发布 IsSuspended
static const long kObsProdFlag_FundsHold = 16;  // Factory AI could not pay the next installment
static const long kObsProdFlag_FundsHoldKnown = 32;
static const long kObsProdFlag_NativeUnitQueue = 64;
static constexpr unsigned kObsProdQueueCapacityShift = 16;
static const long kObsSuperFlag_Present   = 1;
static const long kObsSuperFlag_Suspended = 2;
static const long kObsSuperFlag_OneTime   = 4;
static const long kObsSuperFlag_Powered   = 8;
static int g_obsProduction = 1;   // ObsProduction
static bool g_obsPlacementCandidates = true;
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
// ---- v9（需求 R1）建造可用性查询：结构与 place 段同形（16×long 头 + 每下标 1 B 掩码）------
// 语义：对"房 H 能不能造类型 T"逐类型调用引擎自己的 HouseClass::CanBuild(0x4F7870)，
//       三态（可造/不可造/暂不可造）+ 原因码写进 build_mask/build_reason；下标 = 类型目录下标。
//       build_state：0 无结果/已作废，1 扫描中，2 完成，负 = 错误码（同 ctrl status 口径）。
//       独立 seqlock（build_seq），每批写入前后各 +1（奇=写入中）。
static const long kObsBuildMax      = 2048;   // 建造查询容量（= 类型目录容量，下标一一对应）
// v10（R8）：矿格容量（与地形区同口径 512x512；u16/格 ⇒ 512 KB）。
static const long kObsOreMax        = 512 * 512;
// v11（R1）：原生侧栏 cameo 容量。4 页 × 75 cameo = 300（与 NEKO 的 PRODUCTION_SIDEBAR_CAPACITY 一致）。
static const long kObsSidebarMax    = 300;
static const long kObsBuildHdrLongs = 16;     // 建造查询头部字段数（16×long = 64 B）
// build_mask 取值（三态 + 未知）
static const long kBuild_Unknown = 0;   // 未知：还没扫到 / 该下标没有可评估的类型（超武等）
static const long kBuild_Can     = 1;   // 可造（引擎返回 1 = Buildable）
static const long kBuild_Cannot  = 2;   // 不可造（引擎返回 0 = Unbuildable）
static const long kBuild_Temp    = 3;   // 暂不可造（引擎返回 -1 = TemporarilyUnbuildable）
// build_reason 取值（不可造时的原因；引擎返回值为准，细分靠独立探针，见 BuildReasonText）
static const long kBuildReason_None       = 0;
static const long kBuildReason_NoFactory  = 1;   // 找不到能生产该类型的建筑（type->FindFactory）
static const long kBuildReason_NoMoney    = 2;   // 资金不足（Balance < GetCost()）
static const long kBuildReason_LimitTemp  = 3;   // 建造上限/临时不可造（limitOnly 检查为假 或引擎返回 -1）
static const long kBuildReason_Other      = 4;   // 其它（前置/科技/房限制等，未细分）
static const long kBuildReason_NoType     = 9;   // 该下标没有可评估的类型对象（超武 / 目录空洞）
static int  g_buildScan     = 1;    // BuildScan（1 = 允许 canbuild 查询；0 = 直接回 -33）
static long g_buildPerFrame = 32;   // BuildScanPerFrame（每帧评估多少类型；clamp 见 kBuildPerFrame*）
// ProducePrecheck（v9/R4）：1 = produce 前先问一次 HouseClass::CanBuild 把答案记进 pre_state；
// **0 = 缺省**（2026-10-18 实测 A/B 后改成保守值）。
// 证据：同一份 DLL、同一场景、同一序列（部署 MCV → 问 GAPOWR 可造性 → produce GAPOWR）：
//   * ProducePrecheck=1：produce 返回 accepted，但引擎随即释放我们建的工厂（日志 factories: array=1 -> 0，
//     plants_total=0），约 1 帧后弹 "Yuri's Revenge has encountered an internal error"（复现 2 次）；
//   * ProducePrecheck=0：同一序列 produce accepted，实例持续 running 数分钟（无崩溃）。
// 也就是说：**这次前置查询与 produce 组合会让引擎崩**（原因未定位到具体副作用；已知外部 produce 本身
// 就缺原版侧栏那套记账，见 docs/bridge-protocol.md §2.7）。默认关闭，需要 pre_state/fault=4 判定时
// 显式打开，并接受该风险。canbuild 查询本身（573 类型 × 2 次 CanBuild）多次实测无问题。
static int  g_producePrecheck = 0;
// ProduceStep（默认 2）：把 produce 拆段执行。3 会调 FactoryClass::Unsuspend(false)，
// 而实测这一步会让引擎销毁工厂并崩（日志 factories: array=1 -> 0 + internal error，复现 4 次），
// 所以默认停在 2：建筑/单位照样能造出并生效，代价是不扣钱、progress 恒 0。
// 详见 docs/produce-crash.md。  1 = 只 DemandProduction；2 = +主工厂/队列；3 = +开工（危险）
static int  g_produceStep = 2;
// SidebarProbe（诊断）：1 = 每 300 帧枚举一次原生侧栏（SidebarClass），验证 R1 正解可读。
static int  g_sidebarProbe = 0;
// TracePlay：用户手动操作时，逐帧记录游戏状态变化（生产 index / 工厂对象 / 侧栏 cameo / 生产建筑）。
// 只在签名变化时打详细行，避免刷屏。
static int  g_tracePlay = 0;
// SetFactory 探测开关（配置项 SetFactoryProbe，默认开）：记录引擎设置建筑工厂的真实调用。
static int  g_setFactoryProbe = 1;
// beginprod 的「挂起重启」状态：同一帧内 -1 -> want 引擎看不到，必须跨帧。
static int  g_pendingProdHouse = -1;
static int* g_pendingProdSlot = nullptr;
static int  g_pendingProdWant = -1;
static long g_pendingProdFrame = 0;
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

// v15 常规观测中的本机玩家可建造表。和类型目录、经济、实体、生产队列共用主 seq。
// opcode 8 的独立诊断段维持原布局，训练不需要为这张表发命令。
struct ObsBuildAvailability
{
    long state;          // 0 = 未就绪，1 = 已判定（可造项为 0 也是有效结果）
    long frame;          // 引擎执行 CanBuild 的帧，允许复用未变化时的结果
    long match_id;
    long house;
    long catalog_count;
    long catalog_stamp;
    long generation;     // 每次重新评估 +1
    long reserved;
    unsigned char mask[kObsTypeCap]; // 与 types 同下标，kBuild_*
};

static constexpr int kObsPlacementTypeCap = 8;
static constexpr int kObsPlacementCellCap = 128;
static constexpr long kObsPlacementSampled = 1;
static constexpr long kObsPlacementReady = 2;
static constexpr long kObsPlacementComplete = 4;

struct ObsPlacementType
{
    long ini_id;
    long type_hash;
    long frame;   // 本批结果中最早的检查帧，-1 = 尚未发布
    long count;
    long flags;
    short cells[kObsPlacementCellCap][2]; // [x, y]，原生格坐标
};
static_assert(sizeof(ObsPlacementType) == 532);

struct ObsPlacementAvailability
{
    long state;   // 0 = 未就绪，1 = 已枚举生产对象（无对象时 count == 0）
    long frame;
    long match_id;
    long house;
    long count;
    long reserved;
    ObsPlacementType types[kObsPlacementTypeCap];
};
static_assert(sizeof(ObsPlacementAvailability) == 4280);

#include "obs_cell_legality.inc"
#include "obs_cell_passability.inc"

struct ObsPlacementMask
{
    long ini_id, type_hash, frame, flags, count;
    unsigned char bitmap[kObsCellLegalityBytes]; // Row major, low bit first.
};
static_assert(sizeof(ObsPlacementMask) == 32788);

struct ObsPlacementMasks
{
    long state, match_id, house, frame, count;
    long origin_x, origin_y, width, height;
    ObsPlacementMask types[kObsPlacementTypeCap];
};
static_assert(offsetof(ObsPlacementMasks, types) == 36);
static_assert(sizeof(ObsPlacementMasks) == 262340);

static constexpr int kObsLossHistory = 64;
struct ObsLossEvent {
    long frame, unique_id, type_hash, kind;  // 1=miner destroyed, 2=building destroyed, 3=transferred
};

// v28: native evidence for owned mobile-unit losses and successful spy infiltrations.
// Event kind 1 stores the lost mobile type in actor_type_hash. Kind 2 stores SPY in
// actor_type_hash and the infiltrated building type in target_type_hash.
static constexpr int kObsCombatEventHistory = 256;
static constexpr long kCombatEventMobileDestroyed = 1;
static constexpr long kCombatEventSpyInfiltration = 2;
struct ObsCombatEvent {
    long frame;
    unsigned long unique_id; // lost unit for kind 1, infiltrated building for kind 2
    long actor_type_hash;
    long target_type_hash;
    long kind;
};
static_assert(sizeof(ObsCombatEvent) == 20);
struct ObsCombatEvents {
    long state, match_id, total, capacity, mobile_destroyed, spy_infiltrations;
    ObsCombatEvent events[kObsCombatEventHistory];
};
static_assert(sizeof(ObsCombatEvents) == 5144);

struct ObsBlock
{
    unsigned int magic;          // 'RArO'
    unsigned int version;        // kObsVersion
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
    // v10（R7）：本局的引擎模式。来源 SessionClass::Instance.GameMode（0xA8B238；
    // 见 yrpp/SessionClass.h:137 + GeneralDefinitions.h:872 的枚举）。
    // 取值：0 Campaign / 3 LAN / 4 Internet / 5 Skirmish；**-1 = 读不到**（引擎未就绪）。
    // 训练侧不该猜：-1 表示现在没有权威来源，与 0 = 战役 是两件事。
    volatile long mode;
    // ---- v11（R13）：断电累计计数 ----
    // 训练侧按决策采样时，两次采样之间的断电会漏掉；这里给“本局累计断电帧数”的单调计数，
    // 读侧两次决策各取一次、相减就是这段时间内真实的断电帧数（不受采样频率影响）。
    // 口径：HouseClass::PowerDrain > PowerOutput 即为断电；相等不算断。
    volatile long power_low_frames;     // 本局累计断电帧数（单调 +1）
    volatile long power_low_streak;     // 当前连续断电帧数（恢复供电即归 0）
    volatile long power_low_last_frame; // 最近一次断电的帧号（-1 = 本局还没断过）
    // ---- v11（R9）：格坐标边界（引擎 MapClass::MapCoordBounds，单位=格，闭区间）----
    // 与 MapRect（等距场景矩形，单位=像素）不是同一坐标系；训练侧做 move/hunt 候选边界时用这组。
    volatile long map_min_x;
    volatile long map_min_y;
    volatile long map_max_x;
    volatile long map_max_y;
    volatile long map_bounds_valid;    // 1 = 上面四个值有效；0 = 引擎还没给出（不要当 0,0,0,0）
    // ---- v12：玩家控制权 ----
    // 战役的 Lock/Unlock input 触发器（动作 0x2E/0x2F）会改 ScenarioClass::UserInputLocked；
    // 引擎同时把它镜像到全局 0xA8ED9C（真正拦输入的门）。两者任一为 1 即视为锁定。
    volatile long user_input_locked;   // 1 = 当前输入被锁（战役过场/模态/暂停等）
    volatile long can_operate;         // 1 = 模型现在可以下发操作（in_match 且未锁、未败、未暂停）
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
    // ---- v9（R1）：建造可用性查询（"这个房能不能造这个类型"的原生裁定）----
    // 头部 16×long：build_seq build_frame build_match_id build_house build_state build_total
    //   build_scanned build_can build_cannot build_temp build_unknown build_req_lo build_req_hi
    //   build_flags build_type_hash build_catalog
    //   （build_flags b0 = 定向单类型查询；b1 = 类型目录为空；build_catalog = 扫描开始时的目录条数）
    // 掩码：build_mask[i] = kBuild_*（下标 = 类型目录下标）；build_reason[i] = kBuildReason_*
    volatile long build_seq;
    volatile long build_frame;
    volatile long build_match_id;
    volatile long build_house;
    volatile long build_state;
    volatile long build_total;
    volatile long build_scanned;
    volatile long build_can;
    volatile long build_cannot;
    volatile long build_temp;
    volatile long build_unknown;
    volatile long build_req_lo;
    volatile long build_req_hi;
    volatile long build_flags;
    volatile long build_type_hash;
    volatile long build_catalog;
    unsigned char build_mask[kObsBuildMax];
    unsigned char build_reason[kObsBuildMax];
    // ---- v9（R2）：停更/存活状态镜像。权威副本在独立的 Local\RA_r_live_<hash> 段（R5），
    //      两处由 LiveTick() 同一次写入同值落盘；这几个字段在主 seqlock **之外**写，
    //      所以即使主段快照不再更新（暂停/载入/退出），读侧仍能读到"为什么停"。
    volatile long live_seq;      // 镜像自身 seqlock（奇=写入中）
    volatile long live_writer;   // 写侧心跳（每帧 +1）
    volatile long live_tick;     // 最后写入时刻（GetTickCount，同机可比）
    volatile long live_state;    // 1 = 主段在按帧推进 / 0 = 主段停更
    volatile long live_reason;   // kLive_*（0 推进中 / 1 未进局 / 2 载入中 / 3 暂停 / 4 正在退出 / …）
    volatile long live_flags;    // b0 = 独立 live 段已建立 / b1 = 主段本次写入成功
    // ---- v10（R8）：矿格储量（独立 seqlock；与地形区同构：换局全写、之后只写变化格）----
    // 数据来源是**引擎自己的**接口（不是猜偏移）：
    //   CellClass::GetContainedTiberiumIndex() @0x485010 -> 矿种（-1 = 无矿）
    //   CellClass::GetContainedTiberiumValue() @0x485020 -> 该格矿价值（储量 x TiberiumClass::Value）
    // 两者在 yrpp/CellClass.h:162-176 有 JMP_THIS 声明（实证存在）。
    volatile long ore_seq;        // 独立 seqlock（奇=写入中/偶=可读）
    volatile long ore_frame;      // 最近一批写入时的引擎帧号
    volatile long ore_match_id;   // 局身份（换局即作废）
    volatile long ore_width;      // 格阵宽（MapCoordBounds 闭区间）
    volatile long ore_height;     // 格阵高
    volatile long ore_origin_x;   // 格阵原点（MapCoordBounds.Left）
    volatile long ore_origin_y;   // 格阵原点（MapCoordBounds.Top）
    volatile long ore_cells;      // 已写格数（= width*height，超容量则截断）
    volatile long ore_truncated;  // 1 = 地图超 kObsOreMax，只写了前 ore_cells 格
    volatile long ore_total;      // 全图矿价值合计（训练侧可直接当资源量）
    volatile long ore_riched;     // 有矿的格数
    volatile long ore_reserved[5];// [0] 完成的轮数，[1] 上次完成帧（尚未完成时为 -1）
    // 逐格：u16 价值（0 = 无矿）。为什么是 u16：单格矿价值实测在千级，u16 足够；
    // 训练侧主要用它判断哪片矿多 / 是否挖空，量级够用。
    unsigned short ore_cell_value[kObsOreMax];
    // ---- v11（R1 正解）：原生侧栏枚举。权威来源 = SidebarClass::Instance（0x87F7E8）。
    // 侧栏槽位靠逐步造建筑解锁，所以这张表会随局面进展增长——这正是训练侧要的
    // sidebar_available（不是我们猜的「按类型目录轮询 CanBuild」）。
    // 每项 4×long：abs_type(Tab 所属 AbstractType) / idx(该类型的目录下标) /
    //             tab(标签页 0..3) / cameo(页内序号)。类型名/INI 名由读侧用 type 字典解析。
    volatile long sb_seq;         // 独立 seqlock（奇 = 写入中）
    volatile long sb_frame;
    volatile long sb_match_id;
    volatile long sb_house;
    volatile long sb_state;       // 0 = 未就绪；1 = 侧栏可用
    volatile long sb_count;       // 有效 cameo 条数
    volatile long sb_active_tab;  // 当前激活页
    volatile long sb_flags;       // b0 = IsSidebarActive
    volatile long sb_tab_counts[4];  // 各页 cameo 数
    volatile long sb_reserved[4];
    long sb_cameo[kObsSidebarMax][4];   // [abs_type, idx, tab, cameo]
    ObsBuildAvailability current_build; // v15，接在 v14 最后一个字节之后
    ObsPlacementAvailability current_placement; // v15，生产中建筑与防御设施的原生可放格
    ObsCellLegality current_cell_legality; // v15，地图静态合法格
    long production_paid; // v16: own active products still in limbo; -1 if unavailable
    long production_ready_paid; // subset of production_paid that is complete but not delivered
    long exploration_state, exploration_frame, exploration_match_id; // v17: playable cells revealed to the local player
    long exploration_cells, exploration_total;
    // v19: own assets only. Totals survive skipped snapshots; the ring preserves recent evidence.
    long losses_state, losses_match_id, losses_miner, losses_building, losses_transferred;
    ObsLossEvent losses[kObsLossHistory];
    ObsCellPassability current_cell_passability; // v20: static native ground / water movement masks
    // v21: cumulative unexplored playable cells, laid out like current_cell_legality.mask.
    unsigned char unexplored_mask[kObsCellLegalityBytes];
    ObsPlacementMasks current_placement_masks; // v22: complete ready ordinary products.
    unsigned char exploration_playable_mask[kObsCellLegalityBytes]; // v23: static area counted by exploration.
    // v24 append-only movement intent extension. Kept after the v23 tail so all
    // existing entity and section offsets remain valid for legacy readers.
    long route_state, route_frame, route_match_id, route_count, route_capacity;
    struct ObsRouteIntent {
        long entity_id, unique_id;
        long native_goal_kind; // 0 none, 1 cell, 2 safe object cell, 3 object unavailable/unsafe
        long native_goal_x, native_goal_y, native_goal_valid;
        long native_goal_target_id; // matched observable Techno entity, otherwise 0
        long route_count, route_next;
        long route_points[3][2];
    } route_intents[kObsEntityCap];
    // v26: the engine's future navigation queue, independent of plugin routes.
    long nav_queue_state, nav_queue_frame, nav_queue_match_id, nav_queue_count, nav_queue_capacity;
    struct ObsNativeTarget {
        long kind, x, y, valid, target_id;
    };
    struct ObsNativeQueue {
        long entity_id, unique_id, state, count, token_count, truncated;
        ObsNativeTarget tokens[16];
    } nav_queues[kObsEntityCap];
    // v27: unconsumed native planning events. The active event is Destination.
    long planning_route_state, planning_route_frame, planning_route_match_id;
    long planning_route_count, planning_route_capacity;
    ObsNativeQueue planning_routes[kObsEntityCap];
    ObsCombatEvents combat_events; // v28 append-only combat and infiltration event history
};
static_assert(offsetof(ObsBlock, current_build) == 4039152);
static_assert(offsetof(ObsBlock, current_placement) == 4041232);
static_assert(offsetof(ObsBlock, current_cell_legality) == 4045512);
static_assert(offsetof(ObsBlock, production_paid) == 4078312);
static_assert(offsetof(ObsBlock, exploration_state) == 4078320);
static_assert(offsetof(ObsBlock, losses_state) == 4078340);
static_assert(offsetof(ObsBlock, current_cell_passability) == 4079384);
static_assert(offsetof(ObsBlock, unexplored_mask) == 4144944);
static_assert(offsetof(ObsBlock, current_placement_masks) == 4177712);
static_assert(offsetof(ObsBlock, exploration_playable_mask) == 4440052);
static_assert(offsetof(ObsBlock, route_state) == 4472820);
static_assert(offsetof(ObsBlock, nav_queue_state) == 4472820 + 20 + kObsEntityCap * 60);
static_assert(sizeof(ObsBlock::ObsNativeQueue) == 344);
static_assert(offsetof(ObsBlock, planning_route_state) == 11091996);
static_assert(offsetof(ObsBlock, combat_events) == 16728112);
static_assert(sizeof(ObsBlock) == 16733256);
// The instance launcher also looks for the literal layout marker in the DLL.
#define RA_R_OBS_VERSION 28
#define RA_R_STRINGIFY_IMPL(value) #value
#define RA_R_STRINGIFY(value) RA_R_STRINGIFY_IMPL(value)
static const unsigned int kObsVersion = RA_R_OBS_VERSION;
static const unsigned int kObsMagic = 0x4F724152u;  // "RArO"
ObsBlock* g_obs = nullptr;

// 观测口径开关（EnsureObs 需要它决定写入的版本号，所以定义放在这里）
static int g_obsFilter = 0;   // 1 = 只给"本机玩家可见"信息；0 = 全知（调试）
static bool g_obsRespectShroud = false;
// Custom single-player training maps can opt into the same placement range
// as skirmish. The preview bitmap and the place command share this check.
static bool g_enforceBaseAdjacency = false;

static bool ObservationCellExplored(CellClass const* cell)
{
    // DiscoveredByCurrentPlayer can be true even for the other MCV at frame 5
    // with FogOfWar disabled. The shipping engine's Unshroud and
    // IsLocationShrouded set/test Mapped (0x08) at CellClass::AltFlags (+0x12C).
    return cell && (static_cast<unsigned int>(cell->AltFlags)
                    & static_cast<unsigned int>(AltCellFlags::Mapped)) != 0;
}

static bool UsesPlacementShroud()
{
    // The local GUI won't offer placement in the black shroud. Apply the same
    // rule to the control bridge in skirmish even if debug observations are unfiltered.
    return g_obsRespectShroud || SessionClass::IsSkirmish();
}

static bool PlacementFoundationExplored(MapClass const& map, CellStruct origin, CellStruct const* foundation)
{
    auto const explored = [&map](int x, int y) {
        return x >= 0 && y >= 0 && x < kObsCellLegalitySide && y < kObsCellLegalitySide
            && ObservationCellExplored(map.TryGetCellAt(CellStruct{static_cast<short>(x), static_cast<short>(y)}));
    };
    if (!foundation)
        return explored(origin.X, origin.Y);
    // Native placement iterates the type's sentinel-terminated foundation.
    // Keep its exact offsets instead of guessing a rectangle: gates are
    // directional and modded foundations may have holes.
    for (int i = 0; i < kObsCellLegalitySide * kObsCellLegalitySide; ++i) {
        auto const& offset = foundation[i];
        if (offset.X == 0x7FFF && offset.Y == 0x7FFF)
            return i != 0 || explored(origin.X, origin.Y);
        if (!explored(static_cast<int>(origin.X) + offset.X, static_cast<int>(origin.Y) + offset.Y))
            return false;
    }
    return false;
}

static bool PlacementShroudAllows(BuildingTypeClass& type, HouseClass const& house, CellStruct origin)
{
    auto* const foundation = const_cast<CellStruct*>(type.GetFoundationData(true));
    // Display's native placement check exempts terrain conversions and the map editor.
    // Keep the bridge's footprint guard for those cases and for houses other than the local player.
    bool const mapEditMode = *reinterpret_cast<unsigned char const*>(0xA8ED6Bu) != 0;
    if (!SessionClass::IsSkirmish() || &house != HouseClass::CurrentPlayer || type.ToTile || mapEditMode)
        return PlacementFoundationExplored(MapClass::Instance, origin, foundation);
    if (!foundation || (foundation[0].X == 0x7FFF && foundation[0].Y == 0x7FFF))
        return false;
    // Display updates the shroud verdict of the placement cursor with this predicate.
    using NativeCheck = bool(__thiscall*)(DisplayClass*, ObjectTypeClass*, int, CellStruct*, CellStruct*);
    auto const nativeCheck = reinterpret_cast<NativeCheck>(0x4A9070u);
    return nativeCheck(&DisplayClass::Instance, &type, house.ArrayIndex, foundation, &origin);
}

static bool CanPlaceOrdinaryBuilding(BuildingTypeClass& type, HouseClass& house, CellStruct cell)
{
    if (!type.CanPlaceHere(&cell, &house))
        return false;
    if (!SessionClass::IsSkirmish() && !g_enforceBaseAdjacency)
        return true;
    // The skirmish UI also checks base adjacency after the footprint check.
    auto* const foundation = const_cast<CellStruct*>(type.GetFoundationData(true));
    return foundation && DisplayClass::Instance.PassesProximityCheck(&type, house.ArrayIndex, foundation, &cell);
}

static bool ObservationAirfieldAreaObserved(CoordStruct const& coords)
{
    auto const center = CellClass::Coord2Cell(coords);
    auto const& map = MapClass::Instance;
    auto const* scenario = ScenarioClass::Instance;
    bool const thinFog = scenario && scenario->SpecialFlags.FogOfWar;
    bool sampled = false;
    for (int dy = -kObsAirfieldRadius; dy <= kObsAirfieldRadius; ++dy) {
        for (int dx = -kObsAirfieldRadius; dx <= kObsAirfieldRadius; ++dx) {
            if (dx * dx + dy * dy > kObsAirfieldRadius * kObsAirfieldRadius)
                continue;
            CellStruct const pos{static_cast<short>(center.X + dx), static_cast<short>(center.Y + dy)};
            if (!map.IsWithinUsableArea(pos, false))
                continue;
            auto* const cell = map.TryGetCellAt(pos);
            if (!ObservationCellExplored(cell) || (thinFog && cell->IsFogged()))
                return false;
            sampled = true;
        }
    }
    return sampled;
}
#include "obs_exploration.inc"
// Obs（v9 / 需求 R5）：1 = 建并写主观测段（默认）；0 = **不建主段**，只写极小存活段。
// 用途：省内存（主段 2.7 MB）与每帧写量；也是"主段失效时仍能判断游戏是否在推进"的实际用法。
static int g_obsEnabled = 1;
// v11（R13）：断电累计计数（本局内单调）。BeginMatch 清零；只统计 in_match 的帧。
static long g_powerLowFrames = 0;
static long g_powerLowStreak = 0;
static long g_powerLowLastFrame = -1;

void EnsureObs()
{
    if (g_obs)
        return;
    if (!g_obsEnabled) {
        LogFmt("obs: disabled by config (Obs=0) -> only the live segment (RA_r_live) is written");
        return;
    }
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
    if (g_obs->magic != kObsMagic || g_obs->version != kObsVersion) {
        // version 也要查：同名的旧块（v10 及更早）布局不同，必须整块重置——否则读侧会按新偏移误读旧数据
        memset(g_obs, 0, sizeof(ObsBlock));
        g_obs->magic = kObsMagic;
        g_obs->version = kObsVersion;
    }
    g_obs->obs_filter = g_obsFilter ? 1 : 0;
    g_obs->max_entities = kObsEntityCap;
    LogFmt("obs: aircraft-reward-telemetry v2");
    LogFmt("obs: asset-loss-reward-telemetry v1");
    LogFmt("obs: combat-event-reward-telemetry v1");
    LogFmt("obs: placement-shroud-guard v1");
    LogFmt("obs: shared memory '%s' ready (layout v" RA_R_STRINGIFY(RA_R_OBS_VERSION) ", sizeof=%u, typeEntry=%u, typeCap=%ld, entityCap=%ld, maxEntities=%d, terrCap=%ld, prodCap=%ld, superCap=%ld, placeCap=%ld, buildCap=%ld, oreCap=%ld)",
           name, (unsigned)sizeof(ObsBlock), (unsigned)sizeof(ObsTypeEntry), kObsTypeCap, kObsEntityCap,
           g_obsMaxEntities, kObsTerrMax, kObsProdCap, kObsSuperCap, kObsPlaceMax, kObsBuildMax, kObsOreMax);
}
#undef RA_R_STRINGIFY
#undef RA_R_STRINGIFY_IMPL
#undef RA_R_OBS_VERSION

// ---- 实体身份表（指针 -> 局内稳定 id）------------------------------------------------
// v5：512 项线性表 -> 开放寻址哈希 + id 反向索引。原来每登记/查询一次都是 O(n)，
// 实体上限提到 4096 后会退化成 O(n²)（一帧 1600 万次比较），必须换掉。
static const int kEntHashSize = 65536;   // 2 的幂；桶数 = 指针哈希槽位
static const int kEntIdCap    = 65536;   // 每局最多分配这么多 id（超出则该实体不上报）
void* g_entHashPtr[kEntHashSize] = {nullptr};
long  g_entHashId[kEntHashSize] = {0};
void* g_entPtrById[kEntIdCap] = {nullptr};
unsigned long g_entUidById[kEntIdCap] = {0};   // v11（R10）：每个 id 对应的引擎 UniqueID
long  g_entSeenFrame[kEntIdCap] = {0};         // v11（R10）：最近一次在实体表里看到的帧
long  g_obsSeenFrame = -1;                     // 当前/最近一次 WriteObs 的帧（-1 = 还没写过）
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
    memset(g_entUidById, 0, sizeof(g_entUidById));
    memset(g_entSeenFrame, 0, sizeof(g_entSeenFrame));
    g_obsSeenFrame = -1;
    g_entUsed = 0;
    g_nextEntityId = 1;
}

long EntityIdFor(void* ptr)
{
    if (!ptr)
        return 0;
    // v11（R10）：引擎的 AbstractClass::UniqueID 是 ScenarioClass 单调分配的。
    // 指针地址会被复用，但 UniqueID 不会；同地址不同 UniqueID ⇒ 这是新对象，必须换新 id。
    unsigned long const uid = reinterpret_cast<AbstractClass*>(ptr)->UniqueID;
    unsigned int const b = EntBucket(ptr);
    for (unsigned int i = 0; i < (unsigned int)kEntHashSize; ++i) {
        unsigned int const idx = (b + i) & (unsigned int)(kEntHashSize - 1);
        if (g_entHashPtr[idx] == ptr) {
            long const id = g_entHashId[idx];
            if (g_entUidById[id] == uid) {
                // 指针表可能被“两帧没看到”的清理置空；只要对象还活着就恢复。
                g_entPtrById[id] = ptr;
                g_entSeenFrame[id] = g_obsSeenFrame;
                return id;
            }
            // 同一地址已换成新对象：旧 id 立即作废（EntityPtrFor 返回空），分配新 id。
            // 旧 id 不复用；训练侧看到的是“旧 id 消失 + 新 id 出现”，不是“同一 id 变了类型”。
            g_entPtrById[id] = nullptr;
            if (g_nextEntityId >= kEntIdCap)
                return 0;
            long const newId = g_nextEntityId++;
            g_entHashId[idx] = newId;
            g_entPtrById[newId] = ptr;
            g_entUidById[newId] = uid;
            g_entSeenFrame[newId] = g_obsSeenFrame;
            return newId;
        }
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
            g_entUidById[g_nextEntityId] = uid;
            g_entSeenFrame[g_nextEntityId] = g_obsSeenFrame;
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
    // v11（R10）：id 只在“最近两帧仍出现在实体表里”时有效。对象销毁后不再被 WriteObs
    // 标记 seen，2 帧后这里返回空，避免命令打到已释放的内存；同一地址换对象另有 UniqueID 检查。
    if (g_obsSeenFrame >= 0 && g_entSeenFrame[id] + 2 < g_obsSeenFrame)
        return nullptr;
    return g_entPtrById[id];
}

static int g_humanHouses = 1;   // 运行期值（配置区在文件后方，避免移动定义）
static int g_headless = 0;
static int g_skipRender = 0;
// 战役模式速度强制：-1 = 关；0..6 = 每帧把 GameOptionsClass::Instance.GameSpeed(0xA8EB60) 钉在这个档。
// 背景：战役任务开局会把速度写成固定档（玩家传的 GameSpeed 传参不生效），所以用每帧强制覆盖来夺回控制权。
static int g_forceGameSpeed = -1;
// Wall-clock pacing of completed simulation ticks, independent of rendering.
static int g_maxSimulationFps = 0;
static HANDLE g_simulationTimer = nullptr;
static long long g_simulationFrequency = 0;
static long long g_simulationPeriod = 0;
static long long g_simulationReleasedAt = 0;
static long g_simulationMatch = 0;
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
static bool g_humanDemo = false;
static bool g_tankRoundReset = false;
static bool g_campaignRewardTelemetry = false;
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

static void ConfigureSimulationPacer(int maxFps)
{
    if (maxFps != 0 && (maxFps < 15 || maxFps > 1000)) {
        LogFmt("simulation pacing: ignoring MaxSimulationFps=%d (expected 0 or 15..1000)", maxFps);
        maxFps = 0;
    }
    if (maxFps == g_maxSimulationFps)
        return;
    if (g_simulationTimer) {
        CloseHandle(g_simulationTimer);
        g_simulationTimer = nullptr;
    }
    g_maxSimulationFps = 0;
    g_simulationReleasedAt = 0;
    LARGE_INTEGER freq{};
    if (!maxFps || !QueryPerformanceFrequency(&freq) || freq.QuadPart <= 0)
        return;
    g_maxSimulationFps = maxFps;
    g_simulationFrequency = freq.QuadPart;
    g_simulationPeriod = (g_simulationFrequency + maxFps - 1) / maxFps;

    // The high-resolution flag needs modern Windows; fall back to the classic timer.
    constexpr DWORD kHighResolutionTimer = 0x2;
    g_simulationTimer = CreateWaitableTimerExW(nullptr, nullptr, kHighResolutionTimer,
                                              TIMER_MODIFY_STATE | SYNCHRONIZE);
    if (!g_simulationTimer)
        g_simulationTimer = CreateWaitableTimerW(nullptr, FALSE, nullptr);
}

static void PaceCompletedSimulationFrame(bool frameAdvanced)
{
    if (!g_maxSimulationFps)
        return;
    if (!g_ctrl || !g_ctrl->inMatch || g_ctrl->paused || !SessionClass::IsSingleplayer()) {
        g_simulationReleasedAt = 0;
        return;
    }
    if (!frameAdvanced)
        return;  // Several exits share this hook. Pace only a new engine frame.

    long long now = QpcNow();
    if (g_simulationReleasedAt && g_simulationMatch == g_ctrl->matchId) {
        const long long ticks = g_simulationReleasedAt + g_simulationPeriod - now;
        if (ticks > 0) {
            const DWORD ms = static_cast<DWORD>((ticks * 1000 + g_simulationFrequency - 1)
                                               / g_simulationFrequency);
            LARGE_INTEGER due{};
            due.QuadPart = -(ticks * 10000000 + g_simulationFrequency - 1) / g_simulationFrequency;
            if (!g_simulationTimer || !SetWaitableTimer(g_simulationTimer, &due, 0, nullptr, nullptr, FALSE)
                || WaitForSingleObject(g_simulationTimer, ms + 50) == WAIT_FAILED) {
                Sleep(ms);
            }
            now = QpcNow();
        }
    }
    // Do not run a burst to catch up after a slow frame or a pause.
    g_simulationReleasedAt = now;
    g_simulationMatch = g_ctrl->matchId;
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

// ---- 存活旁路 + 停更原因（v9；需求 R2/R5）--------------------------------------------------
// R2：观测段不得中途停更 —— 一旦停更必须有显式状态位说明原因（对局结束/载入中/暂停/退出…），
//     不能静默失读。R5：再给一个**极小**的只读段（帧号 / in_match / match_id / defeated），
//     主段不可用（版本不符、未创建、已停更）时也能判断"游戏是否还在推进"。
// 做法：
//   * 独立共享内存 Local\RA_r_live_<hash>（LiveBlock，72 B），**每帧都写**（含暂停/载入/退出路径）；
//   * obs 头里的 live_* 是同一份值的镜像，写在**主 seqlock 之外**（暂停时主段快照冻结、镜像仍在动）；
//   * "为什么停"由写侧用 reason 明确给出；"是不是死了"由读侧用 tick 差判定（写侧不猜自己在崩）。
static const unsigned int kLiveMagic   = 0x4C724152u;   // "RArL"
static const unsigned int kLiveVersion = 1;
// live_reason：主段停更/状态的原因码
static const long kLive_Running  = 0;   // 局内推进中（主段在更新）
static const long kLive_PreMatch = 1;   // 未进局（菜单 / 尚未开局）
static const long kLive_Loading  = 2;   // 正在载入场景（StartScenario 已进入，局身份尚未提交）
static const long kLive_Paused   = 3;   // 帧被暂停（训练侧 paused 或引擎暂停引用计数 > 0）
static const long kLive_Exiting  = 4;   // 写侧正在退出（进程 detach 时写下的最后一条）
static const long kLive_ObsOff   = 5;   // 主段按配置关闭（Obs=0）：只有 live 段在更新
static const long kLive_NoEngine = 6;   // 引擎尚未就绪（obs 还没开始写）
static const long kLive_Error    = 7;   // 写侧异常（共享内存/映射失败等）
static const long kLive_Ended    = 8;   // 对局已结束 / 退回菜单（曾经进过局）

static const char* LiveReasonText(long r)
{
    switch (r) {
    case kLive_Running:  return "running";
    case kLive_PreMatch: return "pre_match";
    case kLive_Loading:  return "loading";
    case kLive_Paused:   return "paused";
    case kLive_Exiting:  return "exiting";
    case kLive_ObsOff:   return "obs_disabled";
    case kLive_NoEngine: return "engine_not_ready";
    case kLive_Error:    return "writer_error";
    case kLive_Ended:    return "match_ended";
    default:             return "unknown";
    }
}

// 布局（写侧与读侧按偏移读；Python 侧 tools/yr_observe.py 的同名常量必须逐字段一致）
struct LiveBlock
{
    unsigned int magic;      // 'RArL'
    unsigned int version;    // 1
    volatile long seq;       // 奇 = 写入中 / 偶 = 稳定
    volatile long writer;    // 写侧心跳（每帧 +1；读侧据此判断"写侧还活着"）
    volatile long tick;      // 最后写入时刻（GetTickCount，同机可比 → 读侧算陈旧毫秒数）
    volatile long frame;     // 引擎帧号（0xA8ED84）
    volatile long in_match;
    volatile long match_id;
    volatile long defeated;  // 本机玩家是否已判负（0/1）
    volatile long state;     // 1 = 主段在按帧推进 / 0 = 主段停更（原因见 reason）
    volatile long reason;    // kLive_*
    volatile long houses;    // 场上房屋数（诊断）
    volatile long obs_ok;    // 1 = 本进程已建立主段（obs）映射
    volatile long ctrl_ok;   // 1 = 本进程已建立命令段（ctrl）映射
    volatile long main_tick; // 主段最后一次真正写入的时刻
    volatile long main_frame;// 主段最后一次真正写入时的帧号
    volatile long pid;       // 写侧进程 id（判断是否换了进程）
    volatile long reserved;
};
static LiveBlock* g_live = nullptr;
static char  g_liveName[128] = {0};
static long  g_liveForce = -1;        // >=0：硬置位原因（退出/错误/关闭），优先于推导
static long  g_liveEverMatch = 0;     // 曾进过局（用于区分"未进局"与"对局已结束"）
static long  g_liveWrites = 0;        // 写侧心跳累计（诊断）

void EnsureLive()
{
    if (g_live)
        return;
    char dir[MAX_PATH]{};
    GetModuleFileNameA(nullptr, dir, MAX_PATH);
    for (int i = (int)lstrlenA(dir) - 1; i >= 0; --i) {
        if (dir[i] == 92) { dir[i] = 0; break; }
    }
    _snprintf_s(g_liveName, sizeof(g_liveName), _TRUNCATE, "Local\\RA_r_live_%08X", Fnv1a(dir));
    HANDLE hm = CreateFileMappingA(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, sizeof(LiveBlock), g_liveName);
    if (!hm) {
        LogFmt("live: CreateFileMapping('%s') failed err=%lu", g_liveName, GetLastError());
        return;
    }
    void* p = MapViewOfFile(hm, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(LiveBlock));
    if (!p) {
        LogFmt("live: MapViewOfFile failed err=%lu", GetLastError());
        return;
    }
    g_live = reinterpret_cast<LiveBlock*>(p);
    if (g_live->magic != kLiveMagic || g_live->version != (unsigned)kLiveVersion) {
        memset(g_live, 0, sizeof(LiveBlock));
        g_live->magic = kLiveMagic;
        g_live->version = (unsigned)kLiveVersion;
    }
    g_live->pid = (long)GetCurrentProcessId();
    LogFmt("live: shared memory '%s' ready (v%u, sizeof=%u)", g_liveName, kLiveVersion, (unsigned)sizeof(LiveBlock));
}

// 引擎模块是否已经映射：Syringe 是"调试宿主"式加载，handshake 阶段 gamemd.exe 还没进地址空间，
// 那时读引擎全局（0xA8ED84 / ScenarioClass::Instance / HouseClass::Array）就是读未映射页 → AV。
// 实测教训（2026-10-18）：handshake 里无条件 LiveTick 会让进程在 "Handshake: Calling" 那一步直接消失。
static bool GameMapped()
{
    return GetModuleHandleA("gamemd.exe") != nullptr;
}

// 推导当前原因（不含硬置位）
static long ComputeLiveReason()
{
    if (!g_obsEnabled)
        return kLive_ObsOff;          // 主段按配置关闭：只有存活段在更新
    if (!GameMapped())
        return kLive_NoEngine;        // 引擎未映射：只报状态，不碰引擎内存
    if (g_ctrl && g_ctrl->inMatch) {
        long const ref = PauseRefCount();
        if (ref > 0 || (g_ctrl->paused && g_ctrl->steps <= 0))
            return kLive_Paused;
        return kLive_Running;
    }
    long const ref = PauseRefCount();
    if (ref > 0)
        return kLive_Paused;
    if (g_scenPending)
        return kLive_Loading;
    if (g_liveEverMatch)
        return kLive_Ended;
    return kLive_PreMatch;
}

// 每帧调用一次（主路径与暂停路径都要调；mainWrote = 本帧主段是否真的写了快照）
void LiveTick(bool mainWrote, char const* why)
{
    if (!g_live)
        EnsureLive();
    if (!g_live && !g_obs)
        return;
    long const tick = (long)GetTickCount();
    long frame = 0, defeated = 0, houses = 0;
    long const inMatch = (g_ctrl && g_ctrl->inMatch) ? 1 : 0;
    long const matchId = g_ctrl ? g_ctrl->matchId : 0;
    if (GameMapped()) {      // 只有引擎已映射时才读它的全局（否则读未映射页 = AV）
        frame = *reinterpret_cast<volatile long*>(0xA8ED84u);
        HouseClass* me = HouseClass::CurrentPlayer;
        if (me)
            defeated = me->Defeated ? 1 : 0;
        houses = HouseClass::Array.Count;
    }
    if (inMatch)
        g_liveEverMatch = 1;
    long reason = g_liveForce;
    if (reason < 0)
        reason = ComputeLiveReason();
    if (mainWrote) {
        if (g_live) {
            g_live->main_tick = tick;
            g_live->main_frame = frame;
        }
    }
    if (g_live) {
        g_live->seq += 1;                 // 奇：写入中
        g_live->writer += 1;
        g_live->tick = tick;
        g_live->frame = frame;
        g_live->in_match = inMatch;
        g_live->match_id = matchId;
        g_live->defeated = defeated;
        g_live->state = mainWrote ? 1 : 0;
        g_live->reason = reason;
        g_live->houses = houses;
        g_live->obs_ok = g_obs ? 1 : 0;
        g_live->ctrl_ok = g_ctrl ? 1 : 0;
        // 每次都刷新 pid：Syringe 是"宿主 + 游戏"两个进程（--detach 后宿主退出、游戏继续），
        // 只在 EnsureLive 里写一次 pid 会让读侧拿到已退出宿主的 pid（实测踩过）。
        g_live->pid = (long)GetCurrentProcessId();
        g_live->seq += 1;                 // 偶：稳定
        ++g_liveWrites;
    }
    if (g_obs) {   // 镜像（在主 seqlock 之外写，主段冻结时仍然更新）
        g_obs->live_seq += 1;
        g_obs->live_writer = g_live ? g_live->writer : 0;
        g_obs->live_tick = tick;
        g_obs->live_state = mainWrote ? 1 : 0;
        g_obs->live_reason = reason;
        g_obs->live_flags = (g_live ? 1 : 0) | (mainWrote ? 2 : 0);
        g_obs->live_seq += 1;
    }
    if (why && why[0])
        LogFmt("live: state=%d reason=%ld(%s) frame=%ld in_match=%ld defeated=%ld (%s)",
               mainWrote ? 1 : 0, reason, LiveReasonText(reason), frame, inMatch, defeated, why);
}

// 硬置位：进程退出/写侧异常/主段被配置关闭时使用（之后 LiveTick 都用它）
static void LiveForce(long reason, char const* why)
{
    g_liveForce = reason;
    LiveTick(false, why);
}



// ---- 超级武器实测（SwFireTest，2026-10-14）-----------------------------------------------
// 目的：实测「MO/Ares 的超级武器非法条件」在运行时落在哪一层（迷雾格 / 干扰区）。
// 证据链（反编译见 docs/illegal-actions.md、docs/actions.md）：
//   * SuperClass 字段：Type=+0x28、Owner=+0x2C、IsCharged=+0x6F、OnHold=+0x70；
//     CanFire(0x6CC360) 直接读 +0x6F；ClickFire(0x6CB920, isPlayer, const CellStruct&) -> Launch(0x6CC390)；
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

static SuperClass* FindLiveSupportPower(HouseClass const& owner, uintptr_t address,
                                        unsigned long uniqueId, SuperWeaponTypeClass const* type)
{
    for (auto* candidate : owner.Supers) {
        if (candidate && reinterpret_cast<uintptr_t>(candidate) == address && candidate->UniqueID == uniqueId
            && candidate->Type == type && candidate->Owner == &owner)
            return candidate;
    }
    return nullptr;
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
        char const canfire = static_cast<SuperClass*>(supers[i])->CanFire();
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
            auto* sw = static_cast<SuperClass*>(supers[i]);
            if (!sw->IsReady || !sw->CanFire()) continue;
            auto const address = reinterpret_cast<uintptr_t>(sw);
            auto const uniqueId = sw->UniqueID;
            auto const* type = sw->Type;
            auto const ownerId = me->UniqueID;
            const int cells[2][2] = { { shX, shY }, { visX, visY } };
            for (int k = 0; k < 2; ++k)
            {
                CellStruct const cell{static_cast<short>(cells[k][0]), static_cast<short>(cells[k][1])};
                int const charged_before = sw->IsReady ? 1 : 0;
                char const result = sw->ClickFire(true, cell);
                auto* const current = HouseClass::CurrentPlayer;
                sw = current && current == me && current->UniqueID == ownerId
                    ? FindLiveSupportPower(*current, address, uniqueId, type) : nullptr;
                int const charged_after = sw ? int(sw->IsReady) : -1;
                LogFmt("swtest: sw[%ld] ClickFire(player,cell %d,%d shrouded=%d) -> %d  charged %d->%d",
                       i, cells[k][0], cells[k][1], SwShroudBit(cells[k][0], cells[k][1]), (int)result,
                       charged_before, charged_after);
                if (!sw || !sw->IsPresent || !sw->IsReady)
                    break;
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

// ---- SetFactory 探测（本轮）：记录 0x43B740 的每次调用现场 ----
// 引擎自己设置 BuildingClass::Factory 时一定走这里（反汇编 0x43B756 = mov [esi+0x520],ecx）。
// 目的：拿到引擎真实调用时的参数形态，之后我们照同样的形态调用，而不是自己拼装工厂。
// 做法：入口 5 字节改成 jmp 到 thunk；thunk 先记录 ecx/[esp+4]/[esp+8]，
//       再原样执行被覆盖的两条指令（8B 44 24 08 / 53）并跳回 0x43B745。
static BuildingClass* g_autoUnlimbo = nullptr;
static volatile long g_setFactoryHits = 0;
static volatile long g_suspendCalls = 0;
static volatile long g_setObjectCalls = 0;
static volatile long g_completedCalls = 0;
static volatile long g_drawCalls = 0;
static volatile long g_suspendManual = 0;
static volatile long g_unsuspendCalls = 0;
static volatile long g_startProdCalls = 0;
static volatile long g_suspendCaller = 0;
static volatile long g_suspendLastFrame = -1;
static void __cdecl SetFactoryProbe_Log(void* thisPtr, void* a1, void* a2)
{
    if (g_setFactoryHits < 40) {
        LogFmt("setfactory[%ld]: this=%08X a1=%08X a2=%08X",
               g_setFactoryHits, (unsigned)(uintptr_t)thisPtr,
               (unsigned)(uintptr_t)a1, (unsigned)(uintptr_t)a2);
        FlushLog();
    }
    ++g_setFactoryHits;
}

// 裸 thunk：无 prologue，保存现场 -> 调 C 函数 -> 还原 -> 重放 -> 跳回
__declspec(naked) static void SetFactoryProbe_Thunk()
{
    __asm {
        pushad
        pushfd
        // 栈布局修正：pushfd(4) + pushad(32) = 36 字节压在本 thunk 入口 esp 之上。
        // 原调用者的 [esp+4] 现在位于 当前esp + 36 + 4 = esp+40；[esp+8] 在 esp+44。
        mov  eax, [esp+40]      // a1 = 原 [esp+4]  (FactoryClass*)
        mov  edx, [esp+44]      // a2 = 原 [esp+8]
        push edx
        push eax
        push ecx                // this
        call SetFactoryProbe_Log
        add  esp, 12
        popfd
        popad
        // 重放被覆盖的前 5 字节：
        //   0x43B740: 8B 44 24 08   mov eax, [esp+8]
        //   0x43B744: 53            push ebx
        mov  eax, [esp+8]
        push ebx
        // 跳回 0x43B745
        push 0x43B745
        ret
    }
}

bool PatchJumpN(unsigned int va, void const* target, unsigned char const* expect, int n, char const* name);

bool PatchSetFactoryProbe()
{
    static unsigned char const expect[5] = { 0x8B, 0x44, 0x24, 0x08, 0x53 };
    return PatchJumpN(0x43B740, &SetFactoryProbe_Thunk, expect, 5, "setfactory-probe");
}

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
        if (g_obsRespectShroud && !ObservationCellExplored(pC)) {
            // Preserve the unknown marker, not hidden overlay, occupants or land.
            packed = kCellShrouded;
        } else if (pC) {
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
    case AbstractType::Building:
    case AbstractType::BuildingType: return 1;
    case AbstractType::Unit:
    case AbstractType::UnitType: return 2;
    case AbstractType::Infantry:
    case AbstractType::InfantryType: return 3;
    case AbstractType::Aircraft:
    case AbstractType::AircraftType: return 4;
    default: return 0;
    }
}

static ProductionLane ProductionLaneOf(TechnoTypeClass const* type)
{
    if (!type)
        return ProductionLane::Unknown;
    switch (type->WhatAmI()) {
    case AbstractType::BuildingType:
        return static_cast<BuildingTypeClass const*>(type)->BuildCat == BuildCat::Combat
            ? ProductionLane::Defense : ProductionLane::Construction;
    case AbstractType::UnitType:
        return type->Naval ? ProductionLane::Shipyard : ProductionLane::WarFactory;
    case AbstractType::InfantryType: return ProductionLane::Barracks;
    case AbstractType::AircraftType: return ProductionLane::Airfield;
    default: return ProductionLane::Unknown;
    }
}

static FactoryClass* UnitProductionFactory(HouseClass const& house, ProductionLane lane)
{
    switch (lane) {
    case ProductionLane::Barracks: return house.Primary_ForInfantry;
    case ProductionLane::WarFactory: return house.Primary_ForVehicles;
    case ProductionLane::Airfield: return house.Primary_ForAircraft;
    case ProductionLane::Shipyard: return house.Primary_ForShips;
    default: return nullptr;
    }
}

static int UnitProductionQueueCapacity()
{
    auto const* rules = RulesClass::Instance;
    // The engine compares this to QueuedObjects.Count, excluding the active product.
    return rules ? (std::clamp)(rules->MaximumQueuedObjects, 0, 0x7fff) : 0;
}

static_assert(offsetof(HouseClass, AirportDocks) == 0x2d4);
static_assert(offsetof(HouseClass, ActiveAircraftTypes) == 0x558c);
static_assert(offsetof(RulesClass, PadAircraft) == 0xb58);

static long long FreeAircraftOrderDocks(HouseClass const& house)
{
    auto const* rules = RulesClass::Instance;
    if (!rules)
        return 0;

    // House's native production-limit check counts present aircraft plus
    // the factory's active product and waiting entries for every PadAircraft type.
    long long freeDocks = house.AirportDocks;
    auto const* factory = house.Primary_ForAircraft;
    for (auto const* aircraft : rules->PadAircraft) {
        if (!aircraft)
            continue;
        freeDocks -= house.CountOwnedAndPresent(aircraft);
        if (factory)
            freeDocks -= factory->CountTotal(aircraft);
    }
    return freeDocks;
}

static bool RequiresAircraftOrderDock(TechnoTypeClass const* type)
{
    return type->WhatAmI() == AbstractType::AircraftType
        && static_cast<AircraftTypeClass const*>(type)->AirportBound;
}

static BuildingClass* FactoryPlacementProduct(FactoryClass const* factory, HouseClass const* house)
{
    auto* const object = factory ? factory->Object : nullptr;
    if (!object || object->WhatAmI() != AbstractType::Building || object->Owner != house || !object->InLimbo)
        return nullptr;
    auto* const building = static_cast<BuildingClass*>(object);
    return building->ActuallyPlacedOnMap ? nullptr : building;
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
    if (!g_obs)
        return;
    g_obs->production_paid = -1;
    g_obs->production_ready_paid = -1;
    if (!g_obsProduction || !g_obs->in_match)
        return;
    HouseClass* const me = HouseClass::CurrentPlayer;
    long const meIdx = me ? (long)me->ArrayIndex : -1;
    long pn = 0;
    long long paid = 0, readyPaid = 0;
    bool paidValid = meIdx >= 0;
    TechnoClass* paidObjects[kObsProdCap];
    long paidObjectsCount = 0;
    static FactoryClass* seen[kObsProdCap];
    for (long k = 0; k < kObsProdCap; ++k)
        seen[k] = nullptr;

    // 生产来源：① 逐房建筑上的 Factory（含 ctrl produce 自建的）② 逐房 Primary_For*（引擎自己认的
    // 生产主工厂）。两来源按指针去重；FactoryClass::Array 在实测里不含活工厂（Count 恒 0），不用它。
    auto addFactory = [&](FactoryClass* pF, HouseClass* pHouse, ProductionLane lane = ProductionLane::Unknown) {
        if (!pF || !pHouse || pn >= kObsProdCap || (g_obsRespectShroud && pHouse != me))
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
        int const progress = pObj ? pF->GetProgress() : 0;
        e.progress_x1000 = (long)((double)progress * 1000.0 / 54.0);
        e.queued = qn;
        auto const productLane = ProductionLaneOf(pType);
        auto const reportedLane = lane == ProductionLane::Unknown ? productLane : lane;
        long f = kObsProdFlag_ReadyKnown | kObsProdFlag_FundsHoldKnown | EncodeProductionLane(reportedLane);
        if (pF->IsSuspended)   f |= kObsProdFlag_Suspended;
        if (e.house == meIdx)  f |= kObsProdFlag_Mine;
        if (pObj && pF->OnHold && progress < 54) f |= kObsProdFlag_FundsHold;
        if (progress >= 54 && FactoryPlacementProduct(pF, pHouse)) f |= kObsProdFlag_Ready;
        if (pHouse == me && reportedLane == productLane && UnitProductionFactory(*pHouse, reportedLane) == pF) {
            int const waitingCapacity = UnitProductionQueueCapacity();
            if (waitingCapacity > 0) {
                f |= kObsProdFlag_NativeUnitQueue;
                f |= static_cast<long>(static_cast<unsigned>(waitingCapacity) << kObsProdQueueCapacityShift);
            }
        }
        e.flags = f;
        if (pObj && pObj->Owner == me && pObj->InLimbo) {
            // DemandProduction stores the initial charged cost in TechnoClass::Value.
            // Factory AI subtracts each actual payment from Balance, which starts at Value.
            // Queued types have no Object; a placed/delivered Object is already a live asset.
            bool duplicateProduct = false;
            for (long i = 0; i < paidObjectsCount; ++i)
                duplicateProduct |= paidObjects[i] == pObj;
            if (!duplicateProduct) {
                paidObjects[paidObjectsCount++] = pObj;
                if (pF->Balance < 0 || pObj->Value < pF->Balance) {
                    paidValid = false;
                } else {
                    long const payment = pObj->Value - pF->Balance;
                    paid += payment;
                    if (pF->IsDone())
                        readyPaid += payment;
                }
            }
        }
        ++pn;
    };

    for (int h = 0; h < HouseClass::Array.Count; ++h) {
        HouseClass* const pHouse = HouseClass::Array.GetItem(h);
        if (!pHouse)
            continue;
        addFactory(pHouse->Primary_ForBuildings, pHouse, ProductionLane::Construction);
        addFactory(pHouse->Primary_ForVehicles,  pHouse, ProductionLane::WarFactory);
        addFactory(pHouse->Primary_ForInfantry,  pHouse, ProductionLane::Barracks);
        addFactory(pHouse->Primary_ForAircraft,  pHouse, ProductionLane::Airfield);
        addFactory(pHouse->Primary_ForShips,     pHouse, ProductionLane::Shipyard);
        addFactory(pHouse->Primary_ForDefenses,  pHouse, ProductionLane::Defense);
        for (auto const& pBld : pHouse->Buildings) {
            if (pBld)
                addFactory(pBld->Factory, pHouse);
        }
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
    if (paidValid && pn < kObsProdCap && paid <= LONG_MAX) {
        g_obs->production_paid = static_cast<long>(paid);
        g_obs->production_ready_paid = static_cast<long>(readyPaid);
    }
    long sn = 0;
    // 枚举顺序：本机玩家优先，再其它房。MO 上实测 house 0 一家就有 ≥128 条超武（正好吃满上限），
    // 顺序枚举会把"我们自己的超武"整段挤出表外——训练侧最关心的恰恰是那部分。
    int order[32];
    int on = 0;
    if (meIdx >= 0 && meIdx < HouseClass::Array.Count && on < 32)
        order[on++] = (int)meIdx;
    for (int h = 0; h < HouseClass::Array.Count && on < 32; ++h) {
        if (h != meIdx && !g_obsRespectShroud)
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
// 做法：对可见地基逐格调用引擎自己的 BuildingTypeClass::CanPlaceHere(0x464AC0)；
//       与 place 命令采用同样的黑幕检查，把 1 B/格的结果写进 obs 的 place 段。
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
    bool fromBounds = false;      // true = 用 MapCoordBounds；false = 旧 MapRect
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
    // v11（R9）：放置查询原来拿 MapRect（等距场景矩形，单位=像素）当格阵，只有 61×65；
    // 大地图上 x>60 / y>64 的格根本扫不到。改用 MapCoordBounds（格，闭区间）；
    // 它无效时再退回 MapRect，保持旧行为。
    LTRBStruct const& cb = MapClass::Instance.MapCoordBounds;
    long ox = 0, oy = 0, w = 0, h = 0;
    bool const boundsOk = cb.Left >= 0 && cb.Top >= 0 && cb.Left <= cb.Right && cb.Top <= cb.Bottom
                          && cb.Right < 512 && cb.Bottom < 512;
    if (boundsOk) {
        ox = cb.Left; oy = cb.Top;
        w = (long)cb.Right - cb.Left + 1;
        h = (long)cb.Bottom - cb.Top + 1;
    } else {
        RectangleStruct const& r = MapClass::Instance.MapRect;
        ox = r.X; oy = r.Y; w = r.Width; h = r.Height;
    }
    if (w <= 0 || h <= 0) {
        PlaceAbort(-30, "map bounds invalid");
        return false;
    }
    long const cells = (long)w * (long)h;
    g_place.type = pType;
    g_place.house = pHouse;
    g_place.houseIdx = (long)pHouse->ArrayIndex;
    g_place.typeHash = (long)Fnv1a(pType->Name);
    g_place.w = w; g_place.h = h; g_place.ox = ox; g_place.oy = oy;
    g_place.fromBounds = boundsOk;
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
    g_obs->place_origin_x = ox;
    g_obs->place_origin_y = oy;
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
    bool mapChanged = false;
    if (g_place.fromBounds) {
        LTRBStruct const& cb = MapClass::Instance.MapCoordBounds;
        mapChanged = cb.Left != g_place.ox || cb.Top != g_place.oy
                     || (long)cb.Right - cb.Left + 1 != g_place.w
                     || (long)cb.Bottom - cb.Top + 1 != g_place.h;
    } else {
        RectangleStruct const& r = MapClass::Instance.MapRect;
        mapChanged = r.Width != g_place.w || r.Height != g_place.h
                     || r.X != g_place.ox || r.Y != g_place.oy;
    }
    if (mapChanged) {
        PlaceAbort(-31, "map changed during scan");
        return;
    }
    long const batch = (g_placePerFrame > 0) ? g_placePerFrame : 4096;
    auto const& map = MapClass::Instance;
    bool const respectShroud = UsesPlacementShroud();
    g_obs->place_seq += 1;                  // 奇：本批写入中
    for (long k = 0; k < batch && g_place.scanned < g_place.total; ++k) {
        long const i = g_place.scanned;
        CellStruct cs{ (short)(g_place.ox + (i % g_place.w)), (short)(g_place.oy + (i / g_place.w)) };
        bool const can = map.CoordinatesLegal(cs)
            && (!respectShroud || PlacementShroudAllows(*g_place.type, *g_place.house, cs))
            && CanPlaceOrdinaryBuilding(*g_place.type, *g_place.house, cs);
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

// ---- 建造可用性查询（v9；需求 R1）---------------------------------------------------------
// 需求：给定类型，桥以三态返回"可造 / 不可造（含原因）/ 未知"；结构与 place 段相同、异步就绪、
//       独立 seqlock。
// 做法：对"房 H × 类型目录里的每个类型"调用引擎自己的
//       HouseClass::CanBuild(0x4F7870, __thiscall(this, type, buildLimitOnly, allowIfInProduction))
//       —— 与侧栏/生产路径同源，返回三态：1 = Buildable、0 = Unbuildable、-1 = TemporarilyUnbuildable。
//       结果 1 B/类型写进 build_mask（下标 = 类型目录下标），原因码写进 build_reason；
//       类型身份由目录条目给出（hash / kind + ini_id / 名字），不靠下标猜。
// 异步：类型数量大（原版数百、MO 上千），一帧全扫会掉帧 ⇒ 每帧评估 BuildScanPerFrame 个类型；
//       定向单类型查询（p1 = 类型 hash ≠ 0）当场算完，并把答案同时回填到命令槽 pre_state/pre_reason。
// 原因码：引擎 CanBuild 只给三态、不给原因，所以原因是**独立探针**的结果（先问 limitOnly 版，
//       再查 FindFactory / 资金），探针结论与引擎三态一起上报，两者都不藏（见 BuildReasonText）。
static const long kBuildPerFrameMin = 1;
static const long kBuildPerFrameMax = 1024;

struct BuildQuery
{
    HouseClass* house = nullptr;
    long houseIdx = -1;
    long catalog = 0;        // 扫描开始时的类型目录条数（读侧据此确认下标范围）
    long stamp = 0;          // 扫描开始时的目录版本（换局/重建目录时作废）
    long startIdx = 0;
    long total = 0;
    long scanned = 0;
    long can = 0, cannot = 0, temp = 0, unknown = 0;
    long reqLo = 0, reqHi = 0;
    long typeHash = 0;       // 0 = 全表
    bool single = false;
    bool active = false;
    DWORD startTick = 0;
};
static BuildQuery g_build;
static long g_buildDone = 0;      // 完成过的查询数（诊断）
static long g_buildLastMs = 0;    // 上一次查询总耗时（ms，诊断）
// 类型目录 → 引擎类型对象（在 WriteObs 写目录时同序填；下标必须与 obs types[] 一一对应）
static TechnoTypeClass* g_catType[kObsTypeCap] = {nullptr};
static long             g_catHash[kObsTypeCap] = {0};
static long             g_catKind[kObsTypeCap] = {0};
static long             g_catIniId[kObsTypeCap] = {0};   // v9（R6）：类别内下标（INI 列表次序）
static long             g_catStamp = 0;          // 目录版本（每次重建 +1）
static bool             g_catBuildTypesTruncated = false;

static char const* BuildReasonText(long r)
{
    switch (r) {
    case kBuildReason_None:      return "none";
    case kBuildReason_NoFactory: return "no producer building";
    case kBuildReason_NoMoney:   return "insufficient funds";
    case kBuildReason_LimitTemp: return "at build limit or temporarily unbuildable";
    case kBuildReason_Other:     return "other (prerequisite/tech/house restriction)";
    case kBuildReason_NoType:    return "no type object at this index";
    default:                     return "unknown";
    }
}

static char const* BuildStateText(long s)
{
    switch (s) {
    case kBuild_Can:    return "buildable";
    case kBuild_Cannot: return "unbuildable";
    case kBuild_Temp:   return "temporarily_unbuildable";
    default:            return "unknown";
    }
}

// 对单个类型求"不可造"的原因（独立探针，返回 kBuildReason_*）
static long BuildReasonOf(HouseClass* pHouse, TechnoTypeClass* pType, int verdict)
{
    if (verdict > 0)
        return kBuildReason_None;
    // verdict < 0（引擎说"暂不可造"）：YRpp 注释为 TemporarilyUnbuildable（头像变黑）；
    // 实测 0x4F7870 的 5 个 -1 出口里含建造上限分支，所以先单独问一次"只查上限"的那版。
    if ((int)pHouse->CanBuild(pType, true, false) == 0)
        return kBuildReason_LimitTemp;
    if (verdict == 0) {
        if (!pType->FindFactory(false, true, true, pHouse))
            return kBuildReason_NoFactory;
        if (pHouse->Balance < pType->GetCost())
            return kBuildReason_NoMoney;
        return kBuildReason_Other;
    }
    return kBuildReason_LimitTemp;
}

// 评估一个目录下标；返回 build_mask 值，原因写 *reasonOut
// build_mask 取值（1/2/3/0）→ pre_state 取值（1/0/-1/9）：命令回执里 pre_state 统一用"引擎三态"口径，
// 掩码里保留更细的 4 值口径（含"未评估"）；两者都要给，所以这里显式换算（2026-10-18 修：曾把掩码值
// 直接当 pre_state 用，导致读侧把"不可造(2)"误标成 unknown）。
static long BuildPreState(long maskLevel)
{
    switch (maskLevel) {
    case kBuild_Can:    return kPre_Yes;      // 1
    case kBuild_Cannot: return kPre_No;       // 0
    case kBuild_Temp:   return kPre_Temp;     // -1
    default:            return kPre_Unknown;  // 9
    }
}

static long BuildVerdictMask(int verdict)
{
    if (verdict > 0) return kBuild_Can;
    if (verdict == 0) return kBuild_Cannot;
    return kBuild_Temp;
}

static long BuildEvalIndex(HouseClass* pHouse, long i, long* reasonOut)
{
    *reasonOut = kBuildReason_None;
    if (i < 0 || i >= kObsBuildMax)
        return kBuild_Unknown;
    TechnoTypeClass* pType = g_catType[i];
    if (!pType) {                       // 超武条目 / 目录空洞：没有可评估的建造对象
        *reasonOut = kBuildReason_NoType;
        return kBuild_Unknown;
    }
    int const verdict = (int)pHouse->CanBuild(pType, false, true);   // allowIfInProduction = true（侧栏口径）
    if (verdict > 0 && RequiresAircraftOrderDock(pType) && FreeAircraftOrderDocks(*pHouse) <= 0) {
        *reasonOut = kBuildReason_LimitTemp;
        return kBuild_Temp;
    }
    *reasonOut = BuildReasonOf(pHouse, pType, verdict);
    return BuildVerdictMask(verdict);
}

// Only invalidation uses this signature. Every eligibility value comes from CanBuild.
// Progress ticks, movement and cash deductions do not force another catalog pass.
static unsigned BuildAvailabilitySignature(HouseClass const& house, long long freeAircraftDocks)
{
    unsigned signature = 2166136261u;
    auto add = [&](unsigned value) { signature = (signature ^ value) * 16777619u; };
    auto addPointer = [&](void const* value) { add(static_cast<unsigned>(reinterpret_cast<uintptr_t>(value))); };
    auto addCounts = [&](CounterClass const& counts) {
        add(counts.Capacity);
        if (counts.Items) {
            for (int i = 0; i < counts.Capacity; ++i)
                add(counts.Items[i]);
        }
    };
    addPointer(house.Type);
    add(house.TechLevel);
    add(house.SideIndex);
    add(house.IsHumanPlayer);
    add(house.IsInPlayerControl);
    add(house.RecheckTechTree);
    add(house.HasBeenSpied);
    add(house.Side0TechInfiltrated);
    add(house.Side1TechInfiltrated);
    add(house.Side2TechInfiltrated);
    add(house.BarracksInfiltrated);
    add(house.WarFactoryInfiltrated);
    add(house.BuildingAltOwner);
    add(house.UnitAltOwner);
    add(house.InfantryAltOwner);
    add(house.AircraftAltOwner);
    add(house.PowerOutput >= house.PowerDrain);
    add(freeAircraftDocks > 0);
    // Prerequisites, positive BuildLimit (owned) and negative BuildLimit (ever produced).
    addCounts(house.ActiveBuildingTypes);
    addCounts(house.ActiveUnitTypes);
    addCounts(house.ActiveInfantryTypes);
    addCounts(house.ActiveAircraftTypes);
    addCounts(house.OwnedBuildingTypes);
    addCounts(house.OwnedUnitTypes);
    addCounts(house.OwnedInfantryTypes);
    addCounts(house.OwnedAircraftTypes);
    addCounts(house.FactoryProducedBuildingTypes);
    addCounts(house.FactoryProducedUnitTypes);
    addCounts(house.FactoryProducedInfantryTypes);
    addCounts(house.FactoryProducedAircraftTypes);
    for (auto const* building : house.Buildings) {
        if (!building)
            continue;
        add(building->UniqueID);
        addPointer(building->Type);
        addPointer(building->InitialOwner);
        addPointer(building->SecretProduction);
        for (auto const* upgrade : building->Upgrades)
            addPointer(upgrade);
        add(building->InLimbo);
        add(building->ActuallyPlacedOnMap);
        add(building->HasPower);
        add(building->BeingWarpedOut);
        add(building->Deactivated);
    }
    for (auto const* factory : FactoryClass::Array) {
        if (!factory || factory->Owner != &house)
            continue;
        add(factory->UniqueID);
        addPointer(factory->Object);
        add(factory->Production.Value >= 54);
        add(factory->QueuedObjects.Count);
        for (auto const* type : factory->QueuedObjects)
            addPointer(type);
    }
    return signature;
}

static void PublishBuildAvailability(HouseClass const* house)
{
    // A bounded refresh also covers mod-specific prerequisites absent from stock YRpp fields.
    constexpr long refreshFrames = 15;
    static HouseClass const* lastHouse = nullptr;
    static unsigned lastSignature = 0;
    static long lastTimingFrame = 0;
    static long timingSamples = 0;
    static double timingTotalUs = 0.0;
    static double timingMaxUs = 0.0;

    auto& current = g_obs->current_build;
    long const frame = g_obs->frame;
    long const match = g_obs->match_id;
    long const catalogCount = g_obs->type_count;
    if (!g_obs->in_match || !house || !house->Type || house->Defeated
        || !g_catStamp || catalogCount <= 0 || g_catBuildTypesTruncated) {
        if (current.state)
            memset(current.mask, 0, sizeof(current.mask));
        current.state = 0;
        current.frame = frame;
        current.match_id = match;
        current.house = house ? house->ArrayIndex : -1;
        current.catalog_count = 0;
        current.catalog_stamp = 0;
        lastHouse = nullptr;
        return;
    }

    bool const newContext = !current.state || house != lastHouse || current.house != house->ArrayIndex
        || current.match_id != match || current.catalog_stamp != g_catStamp
        || current.catalog_count != catalogCount || frame < current.frame;
    long long const freeAircraftDocks = FreeAircraftOrderDocks(*house);
    unsigned const signature = BuildAvailabilitySignature(*house, freeAircraftDocks);
    if (!newContext && signature == lastSignature && frame - current.frame < refreshFrames)
        return;

    auto const started = QpcNow();
    unsigned char evaluated[kObsTypeCap]{};
    long buildable = 0;
    for (long i = 0; i < catalogCount; ++i) {
        if (auto const* type = g_catType[i]) {
            int verdict = static_cast<int>(house->CanBuild(type, false, true));
            if (verdict > 0 && freeAircraftDocks <= 0 && RequiresAircraftOrderDock(type))
                verdict = -1;
            evaluated[i] = static_cast<unsigned char>(BuildVerdictMask(verdict));
            buildable += evaluated[i] == kBuild_Can;
        }
    }
    double const elapsedUs = QpcUs(started, QpcNow());
    if (newContext) {
        timingSamples = 0;
        timingTotalUs = 0.0;
        timingMaxUs = 0.0;
    }
    ++timingSamples;
    timingTotalUs += elapsedUs;
    if (elapsedUs > timingMaxUs)
        timingMaxUs = elapsedUs;
    bool const changed = newContext || memcmp(current.mask, evaluated, catalogCount) != 0;
    memcpy(current.mask, evaluated, sizeof(current.mask));
    current.frame = frame;
    current.match_id = match;
    current.house = house->ArrayIndex;
    current.catalog_count = catalogCount;
    current.catalog_stamp = g_catStamp;
    ++current.generation;
    current.state = 1;
    lastHouse = house;
    lastSignature = signature;
    if (changed || frame - lastTimingFrame >= 300) {
        lastTimingFrame = frame;
        LogFmt("obs-build: frame=%ld match=%ld house=%ld gen=%ld catalog=%ld buildable=%ld scan_us=%.1f mean_us=%.1f max_us=%.1f scans=%ld",
               frame, match, current.house, current.generation, catalogCount, buildable, elapsedUs,
               timingTotalUs / timingSamples, timingMaxUs, timingSamples);
    }
}

// Placement queries follow actual products in the local building and defense factories.
// Search near owned buildings first, then advance through the map while a product is ready.
struct PlacementRegion
{
    int left, top, width, height;
};

struct PlacementSearch
{
    BuildingTypeClass const* type;
    ObsPlacementType result;
    ObsPlacementMask fullMask;
    unsigned long readyProductId;
    PlacementRegion region;
    int nextAnchor, nextLocalCell, nextMapCell, nextReplacement;
    bool finished, capacityLimited;
    unsigned char visited[kObsCellLegalityBytes];

    void Restart()
    {
        region = {};
        nextAnchor = nextLocalCell = nextMapCell = 0;
        finished = false;
        capacityLimited = false;
        memset(visited, 0, sizeof(visited));
    }

    bool Visit(CellStruct cell)
    {
        int const index = cell.Y * kObsCellLegalitySide + cell.X;
        unsigned char const mask = static_cast<unsigned char>(1u << (index & 7));
        bool const isNew = !(visited[index >> 3] & mask);
        visited[index >> 3] |= mask;
        return isNew;
    }
};

static bool PlacementAnchor(BuildingClass const* building, HouseClass const* house)
{
    return building && building->Owner == house && building->Type
        && building->IsAlive && !building->InLimbo && building->IsOnMap;
}

static bool IsBuildingUpgrade(BuildingTypeClass const& type)
{
    return type.PowersUpBuilding[0] != '\0';
}

static bool CanInstallBuildingUpgrade(BuildingClass* host, BuildingTypeClass const& upgrade,
                                      HouseClass const& owner)
{
    // BuildingClass::CanUpgrade in gamemd 1.001. It checks owner, type and remaining slots.
    using CanUpgrade = bool(__thiscall*)(BuildingClass*, BuildingTypeClass const*, HouseClass const*);
    return reinterpret_cast<CanUpgrade>(0x452670u)(host, &upgrade, &owner);
}

static BuildingClass* UpgradeHostAt(CellStruct cell, MapClass const& map, HouseClass const& owner)
{
    if (!map.CoordinatesLegal(cell))
        return nullptr;
    auto const* mapCell = map.TryGetCellAt(cell);
    // Matches the cell object selection in the engine's upgrade Unlimbo path (0x44087F).
    auto* object = mapCell ? mapCell->GetSomeObject(CoordStruct{}, false) : nullptr;
    if (!object || object->WhatAmI() != AbstractType::Building)
        return nullptr;
    auto* host = static_cast<BuildingClass*>(object);
    return PlacementAnchor(host, &owner) ? host : nullptr;
}

static int InstalledUpgradeCount(BuildingClass const& host, BuildingTypeClass const& upgrade)
{
    int count = 0;
    for (auto const* installed : host.Upgrades)
        count += installed == &upgrade;
    return count;
}

static FactoryClass* ReacquirePlacementFactory(HouseClass const& owner, uintptr_t address,
                                               unsigned long uniqueId)
{
    auto matches = [=](FactoryClass const* candidate) {
        return candidate && reinterpret_cast<uintptr_t>(candidate) == address && candidate->UniqueID == uniqueId;
    };
    if (matches(owner.Primary_ForBuildings))
        return owner.Primary_ForBuildings;
    if (matches(owner.Primary_ForDefenses))
        return owner.Primary_ForDefenses;
    for (auto const* building : owner.Buildings) {
        if (building && building->Owner == &owner && matches(building->Factory))
            return building->Factory;
    }
    return nullptr;
}

static void RefreshUpgradePlacement(PlacementSearch& search, HouseClass const& owner,
                                    MapClass const& map, long frame, bool ready)
{
    ObsPlacementType sample{};
    sample.ini_id = search.result.ini_id;
    sample.type_hash = search.result.type_hash;
    sample.frame = frame;
    sample.flags = kObsPlacementSampled | kObsPlacementComplete | (ready ? kObsPlacementReady : 0);
    bool const respectShroud = UsesPlacementShroud();
    CellStruct aliases[kObsPlacementCellCap]{};
    int aliasCount = 0;
    auto append = [&](CellStruct cell) {
        if (sample.count == kObsPlacementCellCap) {
            sample.flags &= ~kObsPlacementComplete;
            return false;
        }
        sample.cells[sample.count][0] = cell.X;
        sample.cells[sample.count][1] = cell.Y;
        ++sample.count;
        return true;
    };
    for (auto* host : owner.Buildings) {
        if (!PlacementAnchor(host, &owner) || !CanInstallBuildingUpgrade(host, *search.type, owner))
            continue;
        auto const center = CellClass::Coord2Cell(host->GetCoords());
        auto const origin = CellClass::Coord2Cell(host->Location);
        if (respectShroud && !PlacementShroudAllows(*host->Type, owner, origin))
            continue;
        bool const atCenter = UpgradeHostAt(center, map, owner) == host;
        bool const distinctOrigin = center.X != origin.X || center.Y != origin.Y;
        bool const atOrigin = distinctOrigin && UpgradeHostAt(origin, map, owner) == host;
        if (atCenter || atOrigin) {
            if (!append(atCenter ? center : origin))
                break;
            if (atCenter && atOrigin)
                aliases[aliasCount++] = origin; // at most one alias per retained canonical cell
            continue;
        }
        // A custom foundation can leave the visual center empty or have another object on it.
        int const width = std::max<int>(1, host->Type->GetFoundationWidth());
        int const height = std::max<int>(1, host->Type->GetFoundationHeight(false));
        int const left = center.X - width / 2, top = center.Y - height / 2;
        bool found = false;
        for (int y = 0; y < height && !found; ++y) {
            for (int x = 0; x < width && !found; ++x) {
                CellStruct const cell{static_cast<short>(left + x), static_cast<short>(top + y)};
                if (UpgradeHostAt(cell, map, owner) == host) {
                    append(cell);
                    found = true;
                }
            }
        }
        if (!(sample.flags & kObsPlacementComplete))
            break;
    }
    // Give each eligible host a candidate before publishing extra locations for any host.
    for (int i = 0; i < aliasCount; ++i) {
        if (!append(aliases[i]))
            break;
    }
    if (search.result.frame < 0 || (search.result.flags & kObsPlacementReady) != (sample.flags & kObsPlacementReady)
        || search.result.count != sample.count) {
        LogFmt("obs-upgrade-placement: frame=%ld type=%s ready=%d hosts=%ld",
               frame, search.type->ID, ready ? 1 : 0, sample.count);
    }
    search.result = sample;
}

static PlacementRegion NearbyPlacementRegion(BuildingClass const& building,
                                              BuildingTypeClass const& product,
                                              LTRBStruct const& bounds)
{
    // The observation stores the building's visual center. Subtract half the foundation
    // just as the rollout's placement candidates do, then allow for the target foundation.
    CellStruct const center = CellClass::Coord2Cell(building.GetCoords());
    int const width = std::max<int>(1, building.Type->GetFoundationWidth());
    int const height = std::max<int>(1, building.Type->GetFoundationHeight(false));
    int const targetWidth = std::max<int>(1, product.GetFoundationWidth());
    int const targetHeight = std::max<int>(1, product.GetFoundationHeight(false));
    int const margin = std::clamp(product.Adjacent, 2, 12) + 1;
    int const x = center.X - width / 2, y = center.Y - height / 2;
    int const left = std::max<int>(bounds.Left, x - targetWidth - margin);
    int const top = std::max<int>(bounds.Top, y - targetHeight - margin);
    int const right = std::min<int>(bounds.Right, x + width + margin);
    int const bottom = std::min<int>(bounds.Bottom, y + height + margin);
    if (right < left || bottom < top)
        return {};
    return {left, top, right - left + 1, bottom - top + 1};
}

static void RefreshPlacementSearch(PlacementSearch& search, HouseClass const& house,
                                   MapClass const& map, const LTRBStruct& bounds,
                                   long frame, bool ready, bool anchorsChanged, int workBudget)
{
    if (IsBuildingUpgrade(*search.type)) {
        RefreshUpgradePlacement(search, house, map, frame, ready);
        return;
    }
    constexpr long refreshFrames = 10;
    constexpr long fullSampleRefreshFrames = 4;
    constexpr int replacementsPerRefresh = 32;
    bool const wasReady = (search.result.flags & kObsPlacementReady) != 0;
    long const previousCount = search.result.count;
    long const previousFrame = search.result.frame;
    bool const full = previousCount == kObsPlacementCellCap;
    long const minRefreshFrames = search.finished || (!ready && full) ? refreshFrames
        : full ? fullSampleRefreshFrames : 1;
    if (!anchorsChanged && wasReady == ready && previousFrame >= 0
        && frame - previousFrame < minRefreshFrames)
        return;
    if (anchorsChanged || search.finished || wasReady != ready)
        search.Restart();

    ObsPlacementType sample{};
    sample.ini_id = search.result.ini_id;
    sample.type_hash = search.result.type_hash;
    sample.frame = frame;
    bool const respectShroud = UsesPlacementShroud();
    auto& buildingType = *const_cast<BuildingTypeClass*>(search.type);
    auto& owner = *const_cast<HouseClass*>(&house);
    int replacements = 0;
    auto storeIfLegal = [&](CellStruct cell) {
        if (!map.CoordinatesLegal(cell) || (respectShroud && !PlacementShroudAllows(buildingType, owner, cell))
            || !CanPlaceOrdinaryBuilding(buildingType, owner, cell))
            return;
        int index;
        if (sample.count < kObsPlacementCellCap) {
            index = sample.count++;
        } else {
            // Advance the search even when the wire format is full. Rotate part of the
            // sample at a time so one batch cannot displace every existing candidate.
            search.capacityLimited = true;
            index = search.nextReplacement;
            search.nextReplacement = (index + 1) % kObsPlacementCellCap;
            ++replacements;
        }
        sample.cells[index][0] = cell.X;
        sample.cells[index][1] = cell.Y;
    };
    // Each emitted entry has been checked in this engine frame, including reused locations.
    for (int i = 0; i < previousCount; ++i) {
        CellStruct const cell{search.result.cells[i][0], search.result.cells[i][1]};
        search.Visit(cell);
        storeIfLegal(cell);
    }

    int const mapWidth = bounds.Right - bounds.Left + 1;
    int const mapHeight = bounds.Bottom - bounds.Top + 1;
    for (int work = static_cast<int>(previousCount); work < workBudget
         && (ready || sample.count < kObsPlacementCellCap)
         && replacements < replacementsPerRefresh; ++work) {
        CellStruct cell{};
        if (search.nextLocalCell < search.region.width * search.region.height) {
            int const n = search.nextLocalCell++;
            cell.X = static_cast<short>(search.region.left + n % search.region.width);
            cell.Y = static_cast<short>(search.region.top + n / search.region.width);
        } else if (search.nextAnchor < house.Buildings.Count) {
            auto const* building = house.Buildings.GetItem(search.nextAnchor++);
            if (PlacementAnchor(building, &house)) {
                search.region = NearbyPlacementRegion(*building, *search.type, bounds);
                search.nextLocalCell = 0;
            }
            continue;
        } else if (ready && search.nextMapCell < mapWidth * mapHeight) {
            int const n = search.nextMapCell++;
            cell.X = static_cast<short>(bounds.Left + n % mapWidth);
            cell.Y = static_cast<short>(bounds.Top + n / mapWidth);
        } else {
            search.finished = true;
            break;
        }
        if (search.Visit(cell))
            storeIfLegal(cell);
    }
    bool const complete = search.finished && search.nextMapCell == mapWidth * mapHeight
        && !search.capacityLimited;
    sample.flags = kObsPlacementSampled | (ready ? kObsPlacementReady : 0)
        | (complete ? kObsPlacementComplete : 0);
    search.result = sample;
    if (previousFrame < 0 || wasReady != ready || (!previousCount && sample.count)) {
        LogFmt("obs-placement: frame=%ld type=%s ready=%d cells=%ld complete=%d",
               frame, search.type->ID, ready ? 1 : 0, sample.count, complete ? 1 : 0);
    }
}

static void RefreshPlacementMask(PlacementSearch& search, HouseClass const& house,
                                 ObsCellLegality const& legal, long frame, unsigned long readyProductId,
                                 bool anchorsChanged)
{
    constexpr long refreshFrames = 10;
    auto& result = search.fullMask;
    bool const first = !result.flags || search.readyProductId != readyProductId;
    if (!first && !anchorsChanged && frame - result.frame < refreshFrames)
        return;
    auto const started = QpcNow();
    result.ini_id = search.result.ini_id;
    result.type_hash = search.result.type_hash;
    result.frame = frame;
    result.flags = kObsPlacementSampled | kObsPlacementReady | kObsPlacementComplete;
    result.count = 0;
    memset(result.bitmap, 0, sizeof(result.bitmap));
    search.readyProductId = readyProductId;

    auto& buildingType = *const_cast<BuildingTypeClass*>(search.type);
    auto& owner = *const_cast<HouseClass*>(&house);
    bool const respectShroud = UsesPlacementShroud();
    long checked = 0;
    for (long y = 0, index = 0; y < legal.height; ++y) {
        for (long x = 0; x < legal.width; ++x, ++index) {
            auto const bit = static_cast<unsigned char>(1u << (index & 7));
            if (!(legal.mask[index >> 3] & bit))
                continue;
            CellStruct const cell{static_cast<short>(legal.origin_x + x),
                                  static_cast<short>(legal.origin_y + y)};
            if (respectShroud && !PlacementShroudAllows(buildingType, owner, cell))
                continue;
            ++checked;
            if (CanPlaceOrdinaryBuilding(buildingType, owner, cell)) {
                result.bitmap[index >> 3] |= bit;
                ++result.count;
            }
        }
    }
    double const elapsedUs = QpcUs(started, QpcNow());
    if (first || anchorsChanged || frame % 120 < refreshFrames || elapsedUs >= 20000.0)
        LogFmt("obs-placement-mask: frame=%ld type=%s checked=%ld cells=%ld usec=%.0f",
               frame, buildingType.ID, checked, result.count, elapsedUs);
}

static void PublishPlacementAvailability(HouseClass const* house)
{
    static PlacementSearch searches[kObsPlacementTypeCap]{};
    static HouseClass const* lastHouse = nullptr;
    static long lastCatalogStamp = 0;
    static LTRBStruct lastBounds{};
    static unsigned lastAnchorSignature = 0;
    auto& out = g_obs->current_placement;
    auto& masks = g_obs->current_placement_masks;
    auto const& legal = g_obs->current_cell_legality;
    auto const& map = MapClass::Instance;
    auto const& bounds = map.MapCoordBounds;
    long const frame = g_obs->frame, match = g_obs->match_id;
    if (!g_obs->in_match || !house || house->Defeated || !g_obs->map_bounds_valid) {
        out.state = out.count = 0;
        masks.state = masks.count = 0;
        lastHouse = nullptr;
        return;
    }

    bool const contextChanged = !out.state || lastHouse != house || out.match_id != match
        || lastCatalogStamp != g_catStamp || out.house != house->ArrayIndex || frame < out.frame
        || lastBounds.Left != bounds.Left || lastBounds.Top != bounds.Top
        || lastBounds.Right != bounds.Right || lastBounds.Bottom != bounds.Bottom;
    if (!contextChanged && out.frame == frame)
        return;
    if (contextChanged) {
        for (auto& search : searches)
            search.type = nullptr;
        lastHouse = house;
        lastBounds = bounds;
        lastCatalogStamp = g_catStamp;
    }

    struct Product { BuildingTypeClass const* type; bool ready; unsigned long readyId; };
    Product products[kObsPlacementTypeCap]{};
    int productCount = 0;
    auto addFactory = [&](FactoryClass const* factory) {
        auto const* building = FactoryPlacementProduct(factory, house);
        if (!building || !building->Type)
            return;
        bool const ready = factory->GetProgress() >= 54;
        for (int i = 0; i < productCount; ++i) {
            if (products[i].type == building->Type) {
                if (ready && !products[i].ready)
                    products[i].readyId = building->UniqueID;
                products[i].ready |= ready;
                return;
            }
        }
        if (productCount < kObsPlacementTypeCap)
            products[productCount++] = {building->Type, ready, ready ? building->UniqueID : 0};
    };

    addFactory(house->Primary_ForBuildings);
    addFactory(house->Primary_ForDefenses);
    unsigned anchorSignature = 2166136261u;
    auto add = [&](unsigned value) { anchorSignature = (anchorSignature ^ value) * 16777619u; };
    for (auto const* building : house->Buildings) {
        if (building && building->Owner == house)
            addFactory(building->Factory);
        if (PlacementAnchor(building, house)) {
            add(building->UniqueID);
            add(static_cast<unsigned>(reinterpret_cast<uintptr_t>(building->Type)));
            add(static_cast<unsigned>(building->Location.X / 256));
            add(static_cast<unsigned>(building->Location.Y / 256));
        }
    }
    bool const anchorsChanged = contextChanged || anchorSignature != lastAnchorSignature;
    lastAnchorSignature = anchorSignature;
    bool const geometryReady = legal.state == 1 && legal.match_id == match;
    masks.state = geometryReady ? 1 : 0;
    masks.frame = frame;
    masks.match_id = match;
    masks.house = house->ArrayIndex;
    masks.count = 0;
    masks.origin_x = legal.origin_x;
    masks.origin_y = legal.origin_y;
    masks.width = legal.width;
    masks.height = legal.height;

    for (auto& search : searches) {
        bool active = false;
        for (int i = 0; i < productCount; ++i)
            active |= search.type == products[i].type;
        if (!active)
            search.type = nullptr;
    }
    for (int i = 0; i < productCount; ++i) {
        auto const& product = products[i];
        PlacementSearch* search = nullptr;
        PlacementSearch* empty = nullptr;
        for (auto& slot : searches) {
            if (slot.type == product.type)
                search = &slot;
            else if (!slot.type && !empty)
                empty = &slot;
        }
        if (!search) {
            search = empty; // products contains at most as many distinct types as searches
            search->type = product.type;
            search->result = {};
            search->result.ini_id = product.type->ArrayIndex;
            search->result.type_hash = static_cast<long>(Fnv1a(product.type->Name));
            search->result.frame = -1;
            search->fullMask.flags = 0;
            search->nextReplacement = 0;
            search->Restart();
        }
        // Bound total work in every simulation frame, even with multiple active factories.
        int const budget = std::min(512, 2048 / productCount);
        RefreshPlacementSearch(*search, *house, map, bounds, frame, product.ready, anchorsChanged, budget);
        out.types[i] = search->result;
        if (geometryReady && product.ready && !IsBuildingUpgrade(*product.type)) {
            RefreshPlacementMask(*search, *house, legal, frame, product.readyId, anchorsChanged);
            masks.types[masks.count++] = search->fullMask;
        } else {
            search->fullMask.flags = 0;
        }
    }
    out.frame = frame;
    out.match_id = match;
    out.house = house->ArrayIndex;
    out.count = productCount;
    out.state = 1;
}

static bool NativeScreenSelectionAvailable()
{
    return TacticalClass::Instance && !g_headless && !g_skipRender && !g_noWindow;
}

static bool NativeControlGroupsAvailable()
{
    return SessionClass::Instance.GameMode == GameMode::Skirmish;
}

static bool IsNativeMobileType(AbstractType kind)
{
    return kind == AbstractType::Unit || kind == AbstractType::Infantry || kind == AbstractType::Aircraft;
}

static void BuildReset(char const* why)
{
    g_build = BuildQuery{};
    if (g_obs) {
        g_obs->build_state = 0;
        g_obs->build_match_id = 0;
        g_obs->build_type_hash = 0;
        g_obs->build_house = -1;
        g_obs->build_total = 0;
        g_obs->build_scanned = 0;
        g_obs->build_can = 0;
        g_obs->build_cannot = 0;
        g_obs->build_temp = 0;
        g_obs->build_unknown = 0;
    }
    LogFmt("canbuild: reset (%s)", why);
}

static void BuildAbort(long errCode, char const* why)
{
    g_build.active = false;
    if (g_obs) {
        g_obs->build_state = errCode;
        g_obs->build_scanned = g_build.scanned;
        g_obs->build_can = g_build.can;
        g_obs->build_cannot = g_build.cannot;
        g_obs->build_temp = g_build.temp;
        g_obs->build_unknown = g_build.unknown;
    }
    LogFmt("canbuild: abort state=%ld (%s)", errCode, why);
    FlushLog();
}

// 找类型 hash 在目录里的下标（-1 = 没有）
static long BuildFindIndex(long typeHash)
{
    if (!g_obs || !typeHash)
        return -1;
    long const n = g_obs->type_count;
    for (long i = 0; i < n && i < kObsBuildMax; ++i)
        if (g_catHash[i] == typeHash)
            return i;
    return -1;
}

// v4（R6）：把类型身份写进命令槽 —— 名字完整给出，同时给 hash 与 ini_id，
// 三者中任意一个在训练侧丢了都能对上（名字超 48 字节时截断，此时 hash + ini_id 仍是完整标识）。
static void SlotSetType(CtrlSlot& s, TechnoTypeClass* pT)
{
    if (!pT)
        return;
    s.type_hash = (long)Fnv1a(pT->Name);
    s.type_ini_id = -1;
    long const idx = BuildFindIndex(s.type_hash);
    if (idx >= 0)
        s.type_ini_id = g_catIniId[idx];
    lstrcpynA(s.type_id, pT->Name, (int)sizeof(s.type_id));
    lstrcpynA(s.type_ini_name, pT->ID, (int)sizeof(s.type_ini_name));
}

// 启动一次查询。typeHash = 0 → 全表异步；typeHash ≠ 0 → 定向单类型（当场算完）。
// outState/outReason 回填三态答案（全表时为 kPre_Unknown/kBuildReason_None）。
// 返回 false = 启动失败（配置关闭 / 目录为空 / 目录里没有该类型）。
static bool BuildStart(HouseClass* pHouse, long typeHash, long reqLo, long reqHi,
                       long* outState, long* outReason)
{
    *outState = kPre_Unknown;
    *outReason = kBuildReason_None;
    if (!g_obs || !g_buildScan)
        return false;
    long const catalog = g_obs->type_count;
    if (catalog <= 0) {
        BuildAbort(-35, "type catalog empty");
        return false;
    }
    long startIdx = 0, endIdx = catalog;
    if (typeHash) {
        long const idx = BuildFindIndex(typeHash);
        if (idx < 0) {
            LogFmt("canbuild: type hash=%ld not in catalog (count=%ld)", typeHash, catalog);
            return false;
        }
        startIdx = idx;
        endIdx = idx + 1;
    }
    g_build.house = pHouse;
    g_build.houseIdx = (long)pHouse->ArrayIndex;
    g_build.catalog = catalog;
    g_build.stamp = g_catStamp;
    g_build.startIdx = startIdx;
    g_build.total = endIdx - startIdx;
    g_build.scanned = 0;
    g_build.can = g_build.cannot = g_build.temp = g_build.unknown = 0;
    g_build.reqLo = reqLo;
    g_build.reqHi = reqHi;
    g_build.typeHash = typeHash;
    g_build.single = (typeHash != 0);
    g_build.startTick = GetTickCount();
    g_build.active = true;

    g_obs->build_seq += 1;                    // 奇：开始（含清掩码）
    memset(g_obs->build_mask, 0, sizeof(g_obs->build_mask));
    memset(g_obs->build_reason, 0, sizeof(g_obs->build_reason));
    g_obs->build_frame = g_ctrl ? g_ctrl->currentFrame : 0;
    g_obs->build_match_id = g_ctrl ? g_ctrl->matchId : 0;
    g_obs->build_house = g_build.houseIdx;
    g_obs->build_total = g_build.total;
    g_obs->build_scanned = 0;
    g_obs->build_can = 0;
    g_obs->build_cannot = 0;
    g_obs->build_temp = 0;
    g_obs->build_unknown = 0;
    g_obs->build_req_lo = reqLo;
    g_obs->build_req_hi = reqHi;
    g_obs->build_flags = g_build.single ? 1 : 0;
    g_obs->build_type_hash = typeHash;
    g_obs->build_catalog = catalog;
    g_obs->build_state = 1;                   // 扫描中
    if (g_build.single) {                     // 定向：当场算完（调用方要的是"立刻能用的三态"）
        long reason = kBuildReason_None;
        long const st = BuildEvalIndex(pHouse, startIdx, &reason);
        if (startIdx >= 0 && startIdx < kObsBuildMax) {
            g_obs->build_mask[startIdx] = (unsigned char)st;
            g_obs->build_reason[startIdx] = (unsigned char)reason;
        }
        if (st == kBuild_Can) ++g_build.can;
        else if (st == kBuild_Cannot) ++g_build.cannot;
        else if (st == kBuild_Temp) ++g_build.temp;
        else ++g_build.unknown;
        g_build.scanned = 1;
        g_obs->build_scanned = 1;
        g_obs->build_can = g_build.can;
        g_obs->build_cannot = g_build.cannot;
        g_obs->build_temp = g_build.temp;
        g_obs->build_unknown = g_build.unknown;
        g_obs->build_state = 2;               // 完成
        g_build.active = false;
        g_buildLastMs = (long)(GetTickCount() - g_build.startTick);
        ++g_buildDone;
        *outState = BuildPreState(st);        // 命令回执统一用引擎三态口径（1/0/-1/9）
        *outReason = reason;
    }
    g_obs->build_seq += 1;                    // 偶：可读
    LogFmt("canbuild: %s house=%ld catalog=%ld types=%ld idx=%ld -> state=%ld(%s) reason=%ld(%s) took=%ldms frames~%ld",
           g_build.single ? "single" : "table", g_build.houseIdx, catalog, g_build.total,
           startIdx, *outState, BuildStateText(*outState), *outReason, BuildReasonText(*outReason),
           g_build.single ? g_buildLastMs : 0,
           g_build.single ? 0 : ((g_build.total + ((g_buildPerFrame > 0) ? g_buildPerFrame : 32) - 1)
                                 / ((g_buildPerFrame > 0) ? g_buildPerFrame : 32)));
    FlushLog();
    return true;
}

// 帧边界推进（在 WriteObs 的主 seqlock 窗口内调用；build 段有自己的 build_seq）
static void BuildTick()
{
    if (!g_build.active || !g_obs)
        return;
    if (!g_build.house) {
        BuildAbort(-22, "house gone");
        return;
    }
    if (g_catStamp != g_build.stamp || g_obs->type_count != g_build.catalog) {
        BuildAbort(-34, "type catalog changed during scan");
        return;
    }
    long const batch = (g_buildPerFrame > 0) ? g_buildPerFrame : 32;
    g_obs->build_seq += 1;                     // 奇：本批写入中
    for (long k = 0; k < batch && g_build.scanned < g_build.total; ++k) {
        long const i = g_build.startIdx + g_build.scanned;
        long reason = kBuildReason_None;
        long const st = BuildEvalIndex(g_build.house, i, &reason);
        if (i >= 0 && i < kObsBuildMax) {
            g_obs->build_mask[i] = (unsigned char)st;
            g_obs->build_reason[i] = (unsigned char)reason;
        }
        if (st == kBuild_Can) ++g_build.can;
        else if (st == kBuild_Cannot) ++g_build.cannot;
        else if (st == kBuild_Temp) ++g_build.temp;
        else ++g_build.unknown;
        ++g_build.scanned;
    }
    bool const done = (g_build.scanned >= g_build.total);
    g_obs->build_frame = g_ctrl ? g_ctrl->currentFrame : 0;
    g_obs->build_state = done ? 2 : 1;
    g_obs->build_scanned = g_build.scanned;
    g_obs->build_can = g_build.can;
    g_obs->build_cannot = g_build.cannot;
    g_obs->build_temp = g_build.temp;
    g_obs->build_unknown = g_build.unknown;
    g_obs->build_seq += 1;                     // 偶：本批可读
    if (done) {
        g_build.active = false;
        g_buildLastMs = (long)(GetTickCount() - g_build.startTick);
        ++g_buildDone;
        LogFmt("canbuild: done house=%ld types=%ld can=%ld cannot=%ld temp=%ld unknown=%ld took=%ldms",
               g_build.houseIdx, g_build.scanned, g_build.can, g_build.cannot,
               g_build.temp, g_build.unknown, g_buildLastMs);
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
    ResetCommandPlans(g_ctrl->matchId);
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
    BuildReset("new match");   // v9：换局作废上一次建造可用性查询结果
    OreReset("new match");     // v10：换局作废矿格扫描（R8）
    g_powerLowFrames = 0;      // v11：换局清零断电累计（R13）
    g_powerLowStreak = 0;
    g_powerLowLastFrame = -1;
    g_liveEverMatch = 1;
    if (g_liveForce < 0 && g_live)
        LiveTick(false, "match begin");   // R2：进局这个状态变化立刻反映到存活段
    ++g_matchBegin;
    LogFmt("match: begin #%ld via %s frame=%ld id=%ld seed=%ld scen='%.64s' uniq=%d dims=%dx%d houses=%d",
           g_matchBegin, why, frame, g_ctrl->matchId, g_ctrl->seed,
           sc ? sc->FileName : "", sc ? sc->UniqueID : 0,
           sc ? sc->Width : 0, sc ? sc->Height : 0, HouseClass::Array.Count);
    if (SessionClass::IsSkirmish()) {
        static_assert(offsetof(SessionClass, Config) == 0x18);
        static_assert(offsetof(GameModeOptionsClass, SWAllowed) == 0x13);
        LogFmt("match: skirmish options SWAllowed=%d",
               static_cast<int>(SessionClass::Instance.Config.SWAllowed));
    }
    FlushLog();
}

// ---- 每帧"引擎行为 + 局身份"（与观测段是否可用无关）----------------------------------------
// 抽出来的原因：Obs=0（只写存活旁路段，需求 R5）或主段映射失败时，这些行为仍必须每帧跑
// ——否则"关掉观测"会顺手把无画面/跳绘制/钉速度/多受控房和**局身份检测**一起关掉，
// 而局身份是命令通道的门（ctrl->inMatch），那才是真的把桥弄断。
static void FrameBehavior()
{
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
}

static bool IsPrimaryProductionBuilding(const BuildingClass* building)
{
    if (building->IsPrimaryFactory)
        return true;
    const HouseClass* const owner = building->Owner;
    const FactoryClass* const factory = building->Factory;
    return owner && factory
        && (owner->Primary_ForBuildings == factory || owner->Primary_ForDefenses == factory
            || owner->Primary_ForInfantry == factory || owner->Primary_ForVehicles == factory
            || owner->Primary_ForAircraft == factory || owner->Primary_ForShips == factory);
}

static bool IsBuildingConversionPending(UnitClass const& unit)
{
    return unit.Type && unit.Type->DeploysInto
        && (unit.IsDeploying || unit.Deploying
            || unit.CurrentMission == Mission::Unload || unit.QueuedMission == Mission::Unload);
}

// Only a move started by a deploy command is part of a building conversion.
struct BuildingDeployRelocation {
    long matchId;
    unsigned long uniqueId;
    CellStruct cell;
    long startFrame;
};
static std::unordered_map<long, BuildingDeployRelocation> g_buildingDeployRelocations;
static constexpr long kBuildingDeployRelocationFrames = 225;

static bool HasBuildingDeployRelocation(UnitClass const& unit, long entityId)
{
    if (!g_ctrl || g_buildingDeployRelocations.empty())
        return false;
    auto const it = g_buildingDeployRelocations.find(entityId);
    return it != g_buildingDeployRelocations.end() && it->second.matchId == g_ctrl->matchId
        && it->second.uniqueId == unit.UniqueID;
}

struct OwnAssetLife {
    TechnoTypeClass const* type;
    long typeHash;
    long whatami;
    bool building;
    bool selling;
};
static std::unordered_map<unsigned long, OwnAssetLife> g_observedOwnAssets;
static std::unordered_set<unsigned long> g_confirmedOwnDeaths;
static long g_lossCounts[3]{};
static ObsLossEvent g_lossHistory[kObsLossHistory]{};
static long g_combatEventsMatchId = -1;
static long g_combatEventsTotal = 0;
static long g_combatMobileDestroyed = 0;
static long g_combatSpyInfiltrations = 0;
static ObsCombatEvent g_combatEventHistory[kObsCombatEventHistory]{};

static void ResetCombatEvents(long matchId)
{
    g_combatEventsMatchId = matchId;
    g_combatEventsTotal = 0;
    g_combatMobileDestroyed = 0;
    g_combatSpyInfiltrations = 0;
    memset(g_combatEventHistory, 0, sizeof(g_combatEventHistory));
}

static void RecordCombatEvent(long kind, unsigned long uid, long actorTypeHash, long targetTypeHash)
{
    if (!g_ctrl || !g_ctrl->inMatch || !g_ctrl->matchId || !uid
        || (kind != kCombatEventMobileDestroyed && kind != kCombatEventSpyInfiltration))
        return;
    if (g_combatEventsMatchId != g_ctrl->matchId)
        ResetCombatEvents(g_ctrl->matchId);
    long const frame = *reinterpret_cast<volatile long*>(0xA8ED84u);
    g_combatEventHistory[g_combatEventsTotal % kObsCombatEventHistory] =
        {frame, uid, actorTypeHash, targetTypeHash, kind};
    ++g_combatEventsTotal;
    if (kind == kCombatEventMobileDestroyed)
        ++g_combatMobileDestroyed;
    else
        ++g_combatSpyInfiltrations;
}

static void PublishCombatEvents()
{
    if (!g_obs)
        return;
    auto& out = g_obs->combat_events;
    out.state = g_ctrl && g_ctrl->inMatch && g_ctrl->matchId ? 1 : 0;
    out.match_id = g_ctrl ? g_ctrl->matchId : 0;
    out.total = g_combatEventsTotal;
    out.capacity = kObsCombatEventHistory;
    out.mobile_destroyed = g_combatMobileDestroyed;
    out.spy_infiltrations = g_combatSpyInfiltrations;
    memcpy(out.events, g_combatEventHistory, sizeof(g_combatEventHistory));
}

static bool IsMobileAssetKind(AbstractType kind)
{
    return kind == AbstractType::Unit || kind == AbstractType::Infantry
        || kind == AbstractType::Aircraft;
}

static bool IsMinerType(AbstractType kind, TechnoTypeClass const* type)
{
    return type && (type->ResourceGatherer
        || (kind == AbstractType::Unit && static_cast<UnitTypeClass const*>(type)->Harvester));
}

static void RecordSuccessfulSpyInfiltration(BuildingClass* building, HouseClass* infiltrator)
{
    HouseClass* const me = HouseClass::CurrentPlayer;
    if (!building || !building->Owner || !building->Type || !me || infiltrator != me
        || me->IsAlliedWith(building->Owner))
        return;
    RecordCombatEvent(kCombatEventSpyInfiltration, building->UniqueID,
                      (long)Fnv1a("SPY"), (long)Fnv1a(building->Type->Name));
}

static void RecordOwnAssetLoss(unsigned long uid, long typeHash, long kind)
{
    const long index = g_lossCounts[0] + g_lossCounts[1] + g_lossCounts[2];
    const long frame = *reinterpret_cast<volatile long*>(0xA8ED84u);
    g_lossHistory[index % kObsLossHistory] = {frame, (long)uid, typeHash, kind};
    ++g_lossCounts[kind - 1];
}

static void ObserveOwnAssetLife(TechnoClass& entity, HouseClass const* own, HouseClass const* player)
{
    const AbstractType kind = entity.WhatAmI();
    const bool building = kind == AbstractType::Building;
    if (!building && !IsMobileAssetKind(kind))
        return;
    const unsigned long uid = entity.UniqueID;
    if (g_confirmedOwnDeaths.find(uid) != g_confirmedOwnDeaths.end())
        return;
    auto it = g_observedOwnAssets.find(uid);
    if (own != player && it == g_observedOwnAssets.end())
        return;
    auto* const type = static_cast<TechnoTypeClass const*>(entity.GetType());
    const bool alive = entity.IsAlive && entity.Health > 0;
    const bool selling = kind == AbstractType::Building && entity.GetCurrentMission() == Mission::Selling;
    if (it != g_observedOwnAssets.end()) {
        const OwnAssetLife prior = it->second;
        if (type != prior.type || own != player || !alive) {
            if (type == prior.type && own && own != player && prior.building)
                RecordOwnAssetLoss(uid, prior.typeHash, 3);
            else if (type == prior.type && own == player && !alive && !prior.selling && !selling) {
                g_confirmedOwnDeaths.insert(uid);
                if (prior.building) {
                    RecordOwnAssetLoss(uid, prior.typeHash, 2);
                } else {
                    RecordCombatEvent(kCombatEventMobileDestroyed, uid, prior.typeHash, 0);
                    if (IsMinerType(static_cast<AbstractType>(prior.whatami), prior.type))
                        RecordOwnAssetLoss(uid, prior.typeHash, 1);
                }
            }
            g_observedOwnAssets.erase(it);
        } else {
            it->second.selling = selling;
            return;
        }
    }
    // Undelivered factory objects are in limbo too; they have never been controlled.
    // After registering a live local asset, its subsequent dead state is valid even in limbo.
    if (own == player && type && uid > 0 && alive && !entity.InLimbo) {
        g_observedOwnAssets.emplace(uid, OwnAssetLife{type, (long)Fnv1a(type->Name), (long)kind, building, selling});
    }
}

static void ObserveRegisteredDestruction(TechnoClass* victim)
{
    if (!g_obs || !g_ctrl || !g_ctrl->inMatch || !g_obs->losses_state || g_obs->losses_match_id != g_ctrl->matchId)
        return;
    HouseClass* const me = HouseClass::CurrentPlayer;
    if (!victim || !me)
        return;
    HouseClass* const owner = victim->Owner;
    if (owner != me) {
        // A captured building can be destroyed before the next observation.
        // Compare its known previous ownership while the native pointer is valid.
        ObserveOwnAssetLife(*victim, owner, me);
        return;
    }
    const AbstractType kind = victim->WhatAmI();
    const bool building = kind == AbstractType::Building;
    const bool mobile = IsMobileAssetKind(kind);
    if (!building && !mobile)
        return;
    const unsigned long uid = victim->UniqueID;
    if (!uid || g_confirmedOwnDeaths.find(uid) != g_confirmedOwnDeaths.end())
        return;
    const auto it = g_observedOwnAssets.find(uid);
    auto* const type = static_cast<TechnoTypeClass const*>(victim->GetType());
    if (!type || (it == g_observedOwnAssets.end() && victim->InLimbo)
        || (building && (victim->GetCurrentMission() == Mission::Selling
            || (it != g_observedOwnAssets.end() && it->second.selling))))
        return;
    g_confirmedOwnDeaths.insert(uid);
    if (it != g_observedOwnAssets.end())
        g_observedOwnAssets.erase(it);
    long const typeHash = (long)Fnv1a(type->Name);
    if (building)
        RecordOwnAssetLoss(uid, typeHash, 2);
    else {
        RecordCombatEvent(kCombatEventMobileDestroyed, uid, typeHash, 0);
        if (IsMinerType(kind, type))
            RecordOwnAssetLoss(uid, typeHash, 1);
    }
}

#include "campaign_destructions.inc"

static bool ReadNativeCellDestination(AbstractClass const* destination, CellStruct& goal)
{
    // Map cells are owned by MapClass::Cells and need not occur in
    // AbstractClass::Array. Resolve their pointer identity before dereferencing.
    static std::unordered_map<AbstractClass const*, int> cellIndices;
    static CellClass** previousItems = nullptr;
    static int previousCapacity = 0;
    static long previousMatch = -1;
    auto const& cells = MapClass::Instance.Cells;
    long const matchId = g_ctrl ? g_ctrl->matchId : 0;
    if (previousMatch != matchId || previousItems != cells.Items
        || previousCapacity != cells.Capacity) {
        cellIndices.clear();
        previousMatch = matchId;
        previousItems = cells.Items;
        previousCapacity = cells.Capacity;
        int const count = std::min(cells.Capacity, MapClass::MaxCells);
        if (cells.Items) {
            for (int i = 0; i < count; ++i) {
                if (cells[i])
                    cellIndices.emplace(cells[i], i);
            }
        }
    }
    auto const found = cellIndices.find(destination);
    if (found == cellIndices.end())
        return false;
    int const index = found->second;
    CellStruct const cell{static_cast<short>(index & 511), static_cast<short>(index >> 9)};
    if (!MapClass::Instance.CoordinatesLegal(cell)
        || MapClass::Instance.TryGetCellAt(cell) != destination)
        return false;
    goal = cell;
    return true;
}

static ObsBlock::ObsNativeTarget ReadNativeNavigationTarget(AbstractClass const* target, int entityCount)
{
    ObsBlock::ObsNativeTarget result{target ? 3 : 0, -1, -1, 0, 0};
    if (!target)
        return result;
    CellStruct cell{};
    if (ReadNativeCellDestination(target, cell)) {
        result = {1, cell.X, cell.Y, 1, 0};
        return result;
    }
    // Pointer identity against this frame's visible entity table requires no
    // dereference or virtual call on an opaque or stale navigation target.
    for (int i = 0; i < entityCount; ++i) {
        auto const& candidate = g_obs->entities[i];
        if (!candidate.visible || candidate.id <= 0 || EntityPtrFor(candidate.id) != target)
            continue;
        cell = CellClass::Coord2Cell(CoordStruct{candidate.x, candidate.y, candidate.z});
        auto* const checked = MapClass::Instance.TryGetCellAt(cell);
        bool const fogged = ScenarioClass::Instance && ScenarioClass::Instance->SpecialFlags.FogOfWar
            && checked && checked->IsFogged();
        bool const hidden = (g_obsRespectShroud || SessionClass::IsSkirmish())
            && (!checked || !ObservationCellExplored(checked) || fogged);
        if (MapClass::Instance.CoordinatesLegal(cell) && checked && !hidden)
            result = {2, cell.X, cell.Y, 1, candidate.id};
        break;
    }
    return result;
}

static ObsBlock::ObsNativeTarget ReadPlanningDestination(TargetClass const& target, int entityCount)
{
    ObsBlock::ObsNativeTarget opaque{3, -1, -1, 0, 0};
    if (target.m_RTTI == static_cast<unsigned char>(AbstractType::Cell)) {
        int const x = target.m_ID % 1000;
        int const y = target.m_ID / 1000;
        if (x < 0 || x >= 512 || y < 0 || y >= 512)
            return opaque;
        CellStruct const cell{static_cast<short>(x), static_cast<short>(y)};
        if (MapClass::Instance.CoordinatesLegal(cell) && MapClass::Instance.TryGetCellAt(cell))
            return {1, x, y, 1, 0};
        return opaque;
    }
    for (int i = 0; i < entityCount; ++i) {
        auto const& candidate = g_obs->entities[i];
        if (!candidate.visible || candidate.id <= 0)
            continue;
        auto* const object = static_cast<AbstractClass*>(EntityPtrFor(candidate.id));
        if (!object)
            continue;
        TargetClass const checked(object);
        if (checked.m_ID == target.m_ID && checked.m_RTTI == target.m_RTTI)
            return ReadNativeNavigationTarget(object, entityCount);
    }
    return opaque;
}

static ObsBlock::ObsNativeTarget ReadPlanningNode(PlanningNodeClass const* node,
                                                FootClass const& owner, int entityCount)
{
    ObsBlock::ObsNativeTarget opaque{3, -1, -1, 0, 0};
    if (!node || IsBadReadPtr(node, sizeof(*node)))
        return opaque;
    auto const& members = node->PlanningMembers;
    if (members.Count < 0 || members.Capacity < members.Count || members.Count > kObsEntityCap
        || (members.Count && (!members.Items
            || IsBadReadPtr(members.Items, members.Count * sizeof(PlanningMemberClass*)))))
        return opaque;
    for (int i = 0; i < members.Count; ++i) {
        auto const* member = members.Items[i];
        if (!member || IsBadReadPtr(member, sizeof(*member)) || member->Owner != &owner)
            continue;
        auto const* event = reinterpret_cast<EventClass const*>(member->Packet);
        if (!event || IsBadReadPtr(event, sizeof(*event)) || !owner.Owner
            || event->HouseIndex != owner.Owner->ArrayIndex || event->Type != EventType::MegaMission)
            return opaque;
        auto const& order = event->MegaMission;
        TargetClass const actor(const_cast<FootClass*>(&owner));
        if (!order.IsPlanningEvent || actor.m_ID != order.Whom.m_ID || actor.m_RTTI != order.Whom.m_RTTI)
            return opaque;
        Mission const mission = static_cast<Mission>(order.Mission);
        // Preserve unsupported orders as opaque tokens so later geometry cannot
        // skip an attack, guard, or another order that changes route execution.
        if (mission != Mission::Move && mission != Mission::QMove
            && mission != Mission::AttackMove && mission != Mission::Patrol)
            return opaque;
        return ReadPlanningDestination(order.Destination, entityCount);
    }
    return opaque;
}

static void WritePlanningRoute(ObsBlock::ObsNativeQueue& output, FootClass const& owner,
                               int entityCount)
{
    output.state = output.count = output.token_count = output.truncated = 0;
    auto const* token = owner.PlanningToken;
    if (!token) {
        output.state = 1;
        return;
    }
    if (IsBadReadPtr(token, sizeof(*token)) || token->OwnerUnit != &owner)
        return;
    auto const& nodes = token->PlanningNodes;
    if (nodes.Count < 0 || nodes.Capacity < nodes.Count)
        return;
    int const tokenCount = std::min(nodes.Count, 16);
    if (tokenCount && (!nodes.Items || IsBadReadPtr(nodes.Items, tokenCount * sizeof(PlanningNodeClass*))))
        return;
    output.state = 1;
    output.count = nodes.Count;
    output.token_count = tokenCount;
    output.truncated = nodes.Count > tokenCount;
    for (int i = 0; i < tokenCount; ++i)
        output.tokens[i] = ReadPlanningNode(nodes.Items[i], owner, entityCount);
}

void WriteObs()
{
    FrameBehavior();                         // 先跑与观测无关的每帧行为（Obs=0 时也要跑）
    EnsureCampaignDestructionStream();
    if (!g_obs) {
        // 主段不可用（Obs=0 只写存活旁路 / 共享内存建立失败）：R2 —— 明确写下"为什么主段没在动"
        LiveTick(false, nullptr);
        return;
    }
    g_obs->seq += 1;                         // 变奇：开始写（seqlock：奇 = 写入中，偶 = 稳定）

    g_obs->frame = *reinterpret_cast<volatile long*>(0xA8ED84u);
    g_obsSeenFrame = g_obs->frame;
    g_obs->match_id = g_ctrl ? g_ctrl->matchId : 0;
    g_obs->seed = Game::Seed;
    g_obs->in_match = g_ctrl ? g_ctrl->inMatch : 0;
    HouseClass* me = HouseClass::CurrentPlayer;
    if (g_obs->losses_match_id != g_obs->match_id) {
        g_observedOwnAssets.clear();
        g_confirmedOwnDeaths.clear();
        memset(g_lossCounts, 0, sizeof(g_lossCounts));
        ResetCombatEvents(g_obs->match_id);
        g_obs->losses_match_id = g_obs->match_id;
        g_obs->losses_miner = g_obs->losses_building = g_obs->losses_transferred = 0;
    }
    g_obs->losses_state = me && g_obs->in_match && g_obs->match_id ? 1 : 0;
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
    } else {
        g_obs->player_index = -1;
    }
    g_obs->houses = HouseClass::Array.Count;

    // Record the difficulty assigned by the engine before the training client
    // can release the startup hold. Passive map houses are not opponents.
    static long difficultyLoggedMatch = 0;
    if (g_obs->in_match && g_obs->match_id > 0 && g_obs->frame > 0 && me
        && g_obs->match_id != difficultyLoggedMatch
        && SessionClass::Instance.GameMode == GameMode::Skirmish) {
        int opponents = 0;
        int difficulty = -1;
        for (int i = 0; i < g_obs->houses; ++i) {
            HouseClass const* house = HouseClass::Array.GetItem(i);
            if (!house || house == me || !house->Type || house->IsNeutral()
                || house->IsObserver() || house->IsControlledByHuman())
                continue;
            ++opponents;
            difficulty = static_cast<int>(house->GetAIDifficultyIndex());
        }
        if (opponents > 0) {
            difficultyLoggedMatch = g_obs->match_id;
            LogFmt("match-ai: id=%lu pid=%lu count=%d difficulty=%d",
                   static_cast<unsigned long>(difficultyLoggedMatch), GetCurrentProcessId(),
                   opponents, opponents == 1 ? difficulty : -1);
            FlushLog();
        }
    }

    // v11（R13）：断电累计。按“引擎帧”累计，训练侧两次决策各取一次再相减即可，
    // 不再依赖“采样恰好落在断电帧”这种碰运气口径。相等不算断电（和 Phobos 的 !HasPower 同口径）。
    if (me && g_obs->in_match) {
        if (me->PowerDrain > me->PowerOutput) {
            ++g_powerLowFrames;
            ++g_powerLowStreak;
            g_powerLowLastFrame = g_obs->frame;
        } else {
            g_powerLowStreak = 0;
        }
    }
    g_obs->power_low_frames = g_powerLowFrames;
    g_obs->power_low_streak = g_powerLowStreak;
    g_obs->power_low_last_frame = g_powerLowLastFrame;

    // v11（R9）：格坐标边界 = MapClass::MapCoordBounds（LTRB，单位=格，闭区间）。
    // 它和 MapRect（场景矩形，单位=像素）不是同一坐标系；只有 valid=1 时训练侧才可用来做候选边界。
    {
        LTRBStruct const& b = MapClass::Instance.MapCoordBounds;
        g_obs->map_min_x = b.Left;
        g_obs->map_min_y = b.Top;
        g_obs->map_max_x = b.Right;
        g_obs->map_max_y = b.Bottom;
        g_obs->map_bounds_valid = (b.Left <= b.Right && b.Top <= b.Bottom
                                   && b.Left >= 0 && b.Top >= 0
                                   && b.Right < 512 && b.Bottom < 512) ? 1 : 0;
    }

    // v12：玩家控制权。UserInputLocked 是 ScenarioClass 的触发器锁；0xA8ED9C 是引擎
    // 输入处理实际查的全局镜像（模态对话框/暂停也会置位）。任一为 1 都不可操作。
    {
        long locked = 0;
        if (GameMapped()) {
            ScenarioClass* const scen = ScenarioClass::Instance;
            if (scen && scen->UserInputLocked)
                locked = 1;
            if (*reinterpret_cast<volatile unsigned char*>(0xA8ED9Cu))
                locked = 1;
        }
        bool const paused = (g_ctrl && g_ctrl->paused);
        long const canOperate = (g_obs->in_match && !locked && !g_obs->defeated && !paused) ? 1 : 0;
        g_obs->user_input_locked = locked;
        g_obs->can_operate = canOperate;
        static long lastLocked = -1;
        if (locked != lastLocked) {
            lastLocked = locked;
            LogFmt("control: user_input_locked=%ld can_operate=%ld paused=%d frame=%ld",
                   locked, canOperate, paused ? 1 : 0, (long)g_obs->frame);
            FlushLog();
        }
    }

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
    bool const newMatch = g_obs->match_id != g_entMatchId;
    if (newMatch) {
        ResetEntityTable();
        g_entMatchId = g_obs->match_id;
    }
    // Mods can load or replace a type array independently of the match ID.
    static void const* lastCatalogArrays[5]{};
    static int lastCatalogCounts[5]{};
    void const* const catalogArrays[5] = {
        BuildingTypeClass::Array.Items, UnitTypeClass::Array.Items, InfantryTypeClass::Array.Items,
        AircraftTypeClass::Array.Items, SuperWeaponTypeClass::Array.Items,
    };
    int const catalogCounts[5] = {
        BuildingTypeClass::Array.Count, UnitTypeClass::Array.Count, InfantryTypeClass::Array.Count,
        AircraftTypeClass::Array.Count, SuperWeaponTypeClass::Array.Count,
    };
    if (newMatch || memcmp(lastCatalogArrays, catalogArrays, sizeof(catalogArrays)) != 0
        || memcmp(lastCatalogCounts, catalogCounts, sizeof(catalogCounts)) != 0) {
        memcpy(lastCatalogArrays, catalogArrays, sizeof(catalogArrays));
        memcpy(lastCatalogCounts, catalogCounts, sizeof(catalogCounts));
        // 类型目录（catalog）：每局一次，同时把 hash<->名称 写进日志供训练侧对照
        int tn = 0;
        g_catBuildTypesTruncated = false;
        LogFmt("catalog: begin");
        memset(g_catType, 0, sizeof(g_catType));
        memset(g_catHash, 0, sizeof(g_catHash));
        memset(g_catKind, 0, sizeof(g_catKind));
        memset(g_catIniId, 0, sizeof(g_catIniId));
        auto addTypes = [&](auto& arr, long kind) {
            for (int i = 0; i < arr.Count; ++i) {
                auto* pT = arr.GetItem(i);
                if (!pT)
                    continue;
                if (tn >= kObsTypeCap) {
                    g_catBuildTypesTruncated = true;
                    break;
                }
                ObsTypeEntry& te = g_obs->types[tn];
                long const h = (long)Fnv1a(pT->Name);
                te.hash = h;
                te.kind = kind;
                te.sight = (long)pT->Sight;
                te.ammo = (long)pT->Ammo;
                te.passengers = (long)pT->Passengers;
                long flags = EncodeProductionLane(ProductionLaneOf(pT));
                if (pT->DeploysInto) flags |= kObsTypeFlag_Deployable;
                if (pT->Passengers > 0) flags |= kObsTypeFlag_Transport;
                // v13：类型级部署标志与实体 can_deploy 同源。只有 Unit/Infantry 有专用标志；
                // 不能用 DeployTime 泛化（Stryker IFV 的 DeployTime 非 0 但不可部署）。
                if (kind == 1) {
                    BuildingTypeClass const* const pBT = reinterpret_cast<BuildingTypeClass const*>(pT);
                    if (pBT->Factory != AbstractType::None) flags |= kObsTypeFlag_Deployable;
                } else if (kind == 2) {
                    UnitTypeClass const* const pUT = reinterpret_cast<UnitTypeClass const*>(pT);
                    if (pUT->DeployToFire || pUT->IsSimpleDeployer) flags |= kObsTypeFlag_Deployable;
                } else if (kind == 3) {
                    InfantryTypeClass const* const pIT = reinterpret_cast<InfantryTypeClass const*>(pT);
                    if (pIT->Deployer) flags |= kObsTypeFlag_Deployable;
                    if (pIT->Engineer) flags |= kObsTypeFlag_Engineer;
                } else if (kind == 4 && pT->DeployTime > 0.0) {
                    flags |= kObsTypeFlag_Deployable;
                }
                te.flags = flags;
                // v9（R6）：类型可完整指代 —— 显示名 + 长度自证 + INI 段名 + 类别内下标
                te.ini_id = (long)i;
                te.name_len = (long)strlen(pT->Name);
                lstrcpynA(te.name, pT->Name, (int)sizeof(te.name));
                lstrcpynA(te.ini_name, pT->ID, (int)sizeof(te.ini_name));
                g_catType[tn] = pT;
                g_catHash[tn] = h;
                g_catKind[tn] = kind;
                g_catIniId[tn] = (long)i;
                ++tn;
                LogFmt("catalog: %ld %ld %ld %ld %s %s", h, kind, (long)i, (long)strlen(pT->Name), pT->Name, pT->ID);
            }
        };
        addTypes(BuildingTypeClass::Array, 1);
        addTypes(UnitTypeClass::Array, 2);
        addTypes(InfantryTypeClass::Array, 3);
        addTypes(AircraftTypeClass::Array, 4);
        // v7：超武类型也进目录（kind=5，flags b3 = 需电），读侧据此把 super.type_hash 解成名字
        for (int i = 0; i < SuperWeaponTypeClass::Array.Count; ++i) {
            auto* pS = SuperWeaponTypeClass::Array.GetItem(i);
            if (!pS || tn >= kObsTypeCap)
                continue;
            ObsTypeEntry& te = g_obs->types[tn];
            te.hash = (long)Fnv1a(pS->Name);
            te.kind = 5;
            te.sight = 0;
            te.ammo = 0;
            te.passengers = 0;
            te.flags = pS->IsPowered ? 8 : 0;
            te.ini_id = (long)i;                       // v9（R6）
            te.name_len = (long)strlen(pS->Name);
            lstrcpynA(te.name, pS->Name, (int)sizeof(te.name));
            lstrcpynA(te.ini_name, pS->ID, (int)sizeof(te.ini_name));
            // 超武没有 TechnoType 对象：canbuild 扫到它只能给"未知"（kBuildReason_NoType）
            g_catType[tn] = nullptr;
            g_catHash[tn] = te.hash;
            g_catKind[tn] = 5;
            g_catIniId[tn] = (long)i;
            ++tn;
        }
        g_obs->type_count = tn;
        ++g_catStamp;                                  // 目录版本 +1（建造扫描据此判断"目录换了"）
        LogFmt("catalog: end (count=%d, stamp=%ld)", tn, g_catStamp);
        FlushLog();
        WriteCatalogFile();
    }
    // 实体表：帧边界重建（只写前 n 条；读侧按 entity_count 截断）
    g_obs->route_state = 1;
    g_obs->route_frame = g_obs->frame;
    g_obs->route_match_id = g_obs->match_id;
    g_obs->route_count = 0;
    g_obs->route_capacity = kObsEntityCap;
    g_obs->nav_queue_state = 1;
    g_obs->nav_queue_frame = g_obs->frame;
    g_obs->nav_queue_match_id = g_obs->match_id;
    g_obs->nav_queue_count = 0;
    g_obs->nav_queue_capacity = kObsEntityCap;
    g_obs->planning_route_state = 1;
    g_obs->planning_route_frame = g_obs->frame;
    g_obs->planning_route_match_id = g_obs->match_id;
    g_obs->planning_route_count = 0;
    g_obs->planning_route_capacity = kObsEntityCap;
    static std::unordered_set<ObjectClass const*> onScreen;
    onScreen.clear();
    bool const publishSelection = me && NativeControlGroupsAvailable();
    if (publishSelection && NativeScreenSelectionAvailable()) {
        int const count = std::clamp(TacticalClass::Instance->SelectableCount, 0, 500);
        for (int i = 0; i < count; ++i)
            onScreen.insert(Unsorted::TacticalSelectables[i].Object);
    }
    int n = 0;
    auto& arr = TechnoClass::Array;
    for (int i = 0; i < arr.Count; ++i) {
        TechnoClass* pT = arr.GetItem(i);
        if (!pT)
            continue;
        HouseClass* const own = pT->Owner;
        if (g_obs->losses_state)
            ObserveOwnAssetLife(*pT, own, me);
        if (n >= g_obsMaxEntities || pT->InLimbo)
            continue;
        if (g_obsFilter && own != me && !pT->DiscoveredByCurrentPlayer)
            continue;
        CoordStruct crd = pT->GetCoords();
        if (g_obsRespectShroud && own != me
            && !ObservationCellExplored(MapClass::Instance.TryGetCellAt(CellClass::Coord2Cell(crd))))
            continue;
        ObsEntity& e = g_obs->entities[n];
        e.id = EntityIdFor(pT);
        if (!e.id)
            continue;
        e.whatami = (long)pT->WhatAmI();
        // 类型标识用类型名哈希（不依赖内部索引表，重开/换版本都稳定可读）
        TechnoTypeClass* const pType = static_cast<TechnoTypeClass*>(pT->GetType());   // 技术单位：类型必为 TechnoTypeClass 派生
        e.type_index = pType ? (long)Fnv1a(pType->Name) : -1;
        e.house = own ? (long)own->ArrayIndex : -1;
        e.x = crd.X; e.y = crd.Y; e.z = crd.Z;
        e.health = pT->Health;
        e.mission = (long)pT->GetCurrentMission();   // v5：Mission 枚举（原来是 0 占位）
        e.is_building = (pT->WhatAmI() == AbstractType::Building) ? 1 : 0;
        // The model does not consume target_id. A stale mission target may be
        // outside explored cells, so leave this raw diagnostic out of shroud mode.
        e.target_id = !g_obsRespectShroud && pT->Target ? EntityIdFor(pT->Target) : 0;
        if (e.target_id)
            g_entSeenFrame[e.target_id] = g_obs->frame;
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
        long canDeploy = 0;
        long deployKind = 0;
        if (pType) {
            bool typeCanDeploy = false;
            switch (pT->WhatAmI()) {
            case AbstractType::Infantry: {
                InfantryTypeClass* const pIT = static_cast<InfantryTypeClass*>(pType);
                if (pIT->Deployer) {
                    typeCanDeploy = true;
                    deployKind = 2;                 // GI/Guardian GI：原地固定
                }
                break;
            }
            case AbstractType::Unit: {
                UnitTypeClass* const pUT = static_cast<UnitTypeClass*>(pType);
                if (pUT->DeploysInto) {
                    typeCanDeploy = true;
                    deployKind = 1;                 // MCV：变成建筑
                } else if (pUT->DeployToFire || pUT->IsSimpleDeployer) {
                    typeCanDeploy = true;
                    deployKind = 3;                 // 天火等：换武器/阵地模式
                }
                break;
            }
            case AbstractType::Aircraft:
                if (pType->DeployTime > 0.0) {
                    typeCanDeploy = true;
                    deployKind = 4;                 // 飞行器：模式/武器/buff（近似）
                }
                break;
            case AbstractType::Building: {
                BuildingClass* const pB = reinterpret_cast<BuildingClass*>(pT);
                // 建筑是否可“部署”看类型的 Factory 字段：兵营/工厂/防御工厂等。
                // 运行期 BuildingClass::Factory 在部分建筑上为空（例如战役兵营），不能拿它当判据。
                if (pB->Type && pB->Type->Factory != AbstractType::None) {
                    typeCanDeploy = true;
                    deployKind = 5;                 // 建筑：切换主要建筑
                }
                break;
            }
            default:
                break;
            }
            // 注意：不能拿 DeployTime > 0 当通用标志。实测 Stryker IFV 的 DeployTime=0.021，
            // 但 TryToDeploy/Deploy 没有任何效果；DeployTime 只是动画/时长字段。
            // 只认真正的部署类型标志；Aircraft 没有专用标志，只能保留 DeployTime 近似。
            canDeploy = typeCanDeploy ? 1 : 0;
            if (pType->Passengers > 0) cap |= kObsTypeFlag_Transport;
            if (e.whatami == (long)AbstractType::Infantry && static_cast<InfantryTypeClass*>(pType)->Engineer)
                cap |= kObsTypeFlag_Engineer;
        }
        if (canDeploy) cap |= kObsTypeFlag_Deployable;
        if (own && own == me && alive && IsRepairDrone(*pT, pType))
            cap |= kObsVehicleCanRepair;
        if (own && own == me && e.whatami == (long)AbstractType::Building) {
            cap |= kObsEntityRepairKnown;
            auto const* building = static_cast<BuildingClass*>(pT);
            if (building->IsBeingRepaired)
                cap |= kObsEntityRepairActive;
            if (alive && g_obsRespectShroud && building->Type
                && building->Type->Factory == AbstractType::AircraftType
                && ObservationAirfieldAreaObserved(crd))
                cap |= kObsAirfieldAreaObserved;
        }
        if (own && own == me && alive && e.whatami == (long)AbstractType::Aircraft) {
            auto const* aircraft = static_cast<AircraftClass*>(pT);
            // Ammo=-1 is unlimited in the engine, and an ammo-less airframe cannot reload.
            if (aircraft->Type && aircraft->Type->AirportBound && aircraft->Type->Ammo > 0
                && aircraft->Ammo >= 0 && aircraft->Ammo <= kObsAircraftAmmoMax) {
                cap |= kObsAircraftKnown | (aircraft->Ammo << kObsAircraftAmmoShift);
                if (aircraft->IsInAir()) {
                    cap |= kObsAircraftAirborne;
                    // The internal IsReturningFromAttackRun can remain set while parked
                    // and during an outbound Move. Match the destination actually used
                    // by the flight landing path, or a dedicated Return mission.
                    if ((aircraft->DockNowHeadingTo && aircraft->Destination == aircraft->DockNowHeadingTo)
                        || e.mission == (long)Mission::Return)
                        cap |= kObsAircraftReturning;
                }
            }
        }
        if (publishSelection && own == me && alive && IsNativeMobileType(pT->WhatAmI())) {
            cap |= kObsControlSelectionKnown;
            if (pT->Group >= 0 && pT->Group <= 9)
                cap |= (pT->Group + 1L) << kObsControlGroupShift;
            if (pT->IsSelected)
                cap |= kObsControlSelected;
            if (onScreen.contains(pT))
                cap |= kObsControlOnScreen;
        }
        e.cap_flags = cap;

        // v13：部署状态。Infantry 用虚函数 IsDeployed；Unit 用 Deployed/Deploying/Undeploying；
        // Aircraft 没有独立布尔字段，不能拿 Mission 28（Wait）冒充；所有 FootClass 的 IsDeploying 作为过渡态。
        long deployed = 0, deploying = 0, undeploying = 0;
        switch (pT->WhatAmI()) {
        case AbstractType::Infantry:
            deployed = reinterpret_cast<InfantryClass*>(pT)->IsDeployed() ? 1 : 0;
            break;
        case AbstractType::Unit: {
            UnitClass* const pU = static_cast<UnitClass*>(pT);
            deployed = pU->Deployed ? 1 : 0;
            deploying = pU->Deploying || IsBuildingConversionPending(*pU)
                || HasBuildingDeployRelocation(*pU, e.id);
            undeploying = pU->Undeploying ? 1 : 0;
            break;
        }
        case AbstractType::Aircraft:
            // AircraftClass 没有 Deployed 布尔字段；Mission 28 是 Wait，不是 Deployed，
            // 不能拿它冒充部署状态。飞行器只保留过渡态（IsDeploying），稳定态暂不猜测。
            break;
        default:
            break;
        }
        if (pT->WhatAmI() != AbstractType::Building && static_cast<FootClass*>(pT)->IsDeploying)
            deploying = 1;
        long const isPrimary = pT->WhatAmI() == AbstractType::Building
            && IsPrimaryProductionBuilding(static_cast<const BuildingClass*>(pT));
        long deployState = 0;
        if (undeploying)
            deployState = 3;
        else if (deploying)
            deployState = 1;
        else if (deployed)
            deployState = 2;
        e.can_deploy = canDeploy;
        e.is_deployed = deployed;
        e.deploy_state = deployState;
        e.deploy_kind = deployKind;
        e.is_primary = isPrimary;
        // v10（R8）：采矿车/运输货量。TechnoClass::Tiberium 是 StorageClass（yrpp/TechnoClass.h:734），
        // 用它自己的接口取（0x6C9600 总价值 / 0x6C9650 总量），不猜字段偏移。
        // 非采矿/运输单位这两个调用也安全（StorageClass 全 0），但为了省时间只对有载货能力的类型调。
        e.cargo = 0;
        e.cargo_cap = 0;
        if (pType && (pType->Passengers > 0 || pType->WhatAmI() == AbstractType::UnitType)) {
            StorageClass const& st = pT->Tiberium;
            int const val = reinterpret_cast<int(__thiscall*)(void const*)>(0x6C9600u)(&st);
            float const amt = reinterpret_cast<float(__thiscall*)(void const*)>(0x6C9650u)(&st);
            e.cargo = (long)val;
            // 载货上限：TechnoTypeClass::Storage（INI 的 Storage= 键，yrpp/TechnoTypeClass.h:381）是**数量**口径，
            // 而 e.cargo 是 StorageClass::GetTotalValue() 的**价值**口径（实测 Chrono Miner：cap=20，cargo 却能到 500）。
            // 两者量纲不同会误导训练侧（看着像「超上限」）。这里统一成**价值口径**：
            //   cargo_cap_value = Storage × TiberiumClass::Value
            // 同时保留原始数量口径到 cargo_units_cap，供需要数量的调用方使用。
            long const unitsCap = (long)pType->Storage;
            // 单价：矿种 0 的 TiberiumClass::Value（Phobos 同款用法 TiberiumClass::Array[idx]->Value）。
            // 只用于把「数量上限」换算成「价值上限」；不同矿种单价不同时会有偏差，属已知近似。
            long unitValue = 0;
            if (TiberiumClass::Array.Count > 0) {
                TiberiumClass* const pTib = TiberiumClass::Array.GetItem(0);
                if (pTib) unitValue = (long)pTib->Value;
            }
            // cargo_cap 统一成**价值口径**（与 cargo 同量纲）；数量口径放 cargo_units_cap。
            e.cargo_cap = (unitValue > 0) ? (unitsCap * unitValue) : unitsCap;
            e.cargo_units_cap = unitsCap;
            (void)amt;
        }
        // v11（R10/R12）：引擎身份代次 + 类型满血量。身份键 = (id, unique_id)。
        e.unique_id = (long)reinterpret_cast<AbstractClass*>(pT)->UniqueID;
        e.max_health = (pType && pType->Strength > 0) ? (long)pType->Strength : -1;
        // Movement intent is published in the append-only v24 table below.
        // Keeping it keyed by (id, UniqueID) prevents a reused entity slot from
        // inheriting a former unit's destination or plugin route.
        if (e.controllable && !e.is_building && pT->WhatAmI() != AbstractType::Building) {
            ObsBlock::ObsRouteIntent& intent = g_obs->route_intents[g_obs->route_count];
            intent.entity_id = e.id;
            intent.unique_id = e.unique_id;
            intent.native_goal_kind = 0;
            intent.native_goal_x = -1;
            intent.native_goal_y = -1;
            intent.native_goal_valid = 0;
            intent.native_goal_target_id = 0;
            intent.route_count = 0;
            intent.route_next = 0;
            for (int j = 0; j < 3; ++j) {
                intent.route_points[j][0] = -1;
                intent.route_points[j][1] = -1;
            }
            auto* const foot = static_cast<FootClass*>(pT);
            AbstractClass* const destination = foot->Destination;
            if (destination) {
                CellStruct goal{};
                if (ReadNativeCellDestination(destination, goal)) {
                    // A controllable unit's ordered cell is its own known intent,
                    // including when scouting an unexplored or fogged cell. No cell
                    // contents are exposed here. Object goals remain visibility-gated.
                    intent.native_goal_kind = 1;
                    intent.native_goal_x = goal.X;
                    intent.native_goal_y = goal.Y;
                    intent.native_goal_valid = 1;
                } else {
                    // Resolve object identity only after the full visible entity table exists.
                    intent.native_goal_kind = 3;
                }
            }
            long routePoints[3][2]{};
            long routeCount = 0;
            long routeNext = 0;
            if (ReadPluginRoute(e.id, static_cast<unsigned int>(e.unique_id),
                                routePoints, routeCount, routeNext)) {
                intent.route_count = routeCount;
                intent.route_next = routeNext;
                memcpy(intent.route_points, routePoints, sizeof(intent.route_points));
            }
            ++g_obs->route_count;
        }
        ++n;
    }
    g_obs->entity_count = n;
    if (g_obs->losses_miner != g_lossCounts[0] || g_obs->losses_building != g_lossCounts[1]
        || g_obs->losses_transferred != g_lossCounts[2]) {
        g_obs->losses_miner = g_lossCounts[0];
        g_obs->losses_building = g_lossCounts[1];
        g_obs->losses_transferred = g_lossCounts[2];
        memcpy(g_obs->losses, g_lossHistory, sizeof(g_lossHistory));
    }
    PublishCombatEvents();
    // At the cap, we cannot prove the absence of a hostile near any airfield.
    if (n >= g_obsMaxEntities) {
        for (int i = 0; i < n; ++i)
            g_obs->entities[i].cap_flags &= ~kObsAirfieldAreaObserved;
    }

    // Resolve intentions against the completed, visibility-filtered entity table.
    for (long ri = 0; ri < g_obs->route_count; ++ri) {
        auto& intent = g_obs->route_intents[ri];
        auto* const owner = static_cast<FootClass*>(EntityPtrFor(intent.entity_id));
        if (!owner || owner->UniqueID != static_cast<unsigned int>(intent.unique_id))
            continue;
        auto const goal = ReadNativeNavigationTarget(owner->Destination, n);
        intent.native_goal_kind = goal.kind;
        intent.native_goal_x = goal.x;
        intent.native_goal_y = goal.y;
        intent.native_goal_valid = goal.valid;
        intent.native_goal_target_id = goal.target_id;

        auto& planning = g_obs->planning_routes[g_obs->planning_route_count++];
        planning.entity_id = intent.entity_id;
        planning.unique_id = intent.unique_id;
        WritePlanningRoute(planning, *owner, n);

        auto& output = g_obs->nav_queues[g_obs->nav_queue_count++];
        output.entity_id = intent.entity_id;
        output.unique_id = intent.unique_id;
        output.state = output.count = output.token_count = output.truncated = 0;
        auto const& queue = owner->NavQueue;
        if (queue.Count < 0 || queue.Capacity < queue.Count)
            continue;
        int const tokenCount = std::min(queue.Count, 16);
        if (tokenCount && (!queue.Items || IsBadReadPtr(queue.Items, tokenCount * sizeof(AbstractClass*))))
            continue;
        output.state = 1;
        output.count = queue.Count;
        output.token_count = tokenCount;
        output.truncated = queue.Count > tokenCount;
        for (int i = 0; i < tokenCount; ++i)
            output.tokens[i] = ReadNativeNavigationTarget(queue.Items[i], n);
    }
    // v11（R10）：把两帧内没再出现的 id 作废。只在实体表写入后扫（O(g_nextEntityId)），
    // 不会在命令路径上做线性扫描；EntityPtrFor 另有 seen 检查兜底。
    for (long id = 1; id < g_nextEntityId; ++id) {
        if (g_entPtrById[id] && g_entSeenFrame[id] + 2 < g_obs->frame)
            g_entPtrById[id] = nullptr;
    }

    // v11（R1 正解，NEKO 同款口径）：原生侧栏枚举诊断。
    // SidebarClass::Instance @0x87F7E8，Tabs[4]，每页 StripClass 有 CameoCount + Cameos[75]，
    // 每个 BuildType 有 ItemIndex/ItemType/CurrentFactory/Progress(0..54)。
    // 这是引擎自己算好的「能造什么」，比轮询 CanBuild 更权威。
    // beginprod 的挂起重启：清 -1 之后隔 2 帧把目标 index 补上，引擎才会启动新一轮。
    if (g_pendingProdSlot && g_ctrl && (g_ctrl->currentFrame - g_pendingProdFrame) >= 2) {
        *g_pendingProdSlot = g_pendingProdWant;
        LogFmt("beginprod: restart applied house=%d -> %d", g_pendingProdHouse, g_pendingProdWant);
        FlushLog();
        g_pendingProdSlot = nullptr;
        g_pendingProdHouse = -1;
        g_pendingProdWant = -1;
    }

    // ---- TracePlay（教学用）：逐帧捕捉「玩家操作触发了什么」 ----
    // 用户手动操作时，把每一次状态变化写清楚：生产 index、工厂对象、侧栏 cameo、生产建筑。
    // 只在「签名变化」时打详细行，避免刷屏；每 600 帧补一条全量快照。
    if (g_tracePlay && g_ctrl) {
        HouseClass* const me = HouseClass::CurrentPlayer;
        if (me) {
            static long sigPrev = -1;
            static long snapPrev = -1000;
            long sig = 0;
            sig = sig * 31 + me->ProducingBuildingTypeIndex;
            sig = sig * 31 + me->ProducingUnitTypeIndex;
            sig = sig * 31 + me->ProducingInfantryTypeIndex;
            sig = sig * 31 + me->ProducingAircraftTypeIndex;
            sig = sig * 31 + FactoryClass::Array.Count;
            {
                long acc = 0;
                for (int i = 0; i < FactoryClass::Array.Count; ++i) {
                    FactoryClass* const pf = FactoryClass::Array.GetItem(i);
                    if (pf) acc += pf->GetProgress() * 7 + (pf->IsSuspended ? 13 : 0) + (i + 1);
                }
                sig = sig * 31 + acc;
            }
            {
                SidebarClass* const pSb = &SidebarClass::Instance;
                long acc = pSb->Tabs[0].CameoCount + pSb->Tabs[1].CameoCount * 3
                         + pSb->Tabs[2].CameoCount * 7 + pSb->Tabs[3].CameoCount * 11;
                sig = sig * 31 + acc;
                long cf = 0;
                for (int t = 0; t < 4; ++t) {
                    StripClass& st = pSb->Tabs[t];
                    int const n = (st.CameoCount > 0 && st.CameoCount <= 75) ? st.CameoCount : 0;
                    for (int c = 0; c < n; ++c)
                        if (st.Cameos[c].CurrentFactory) cf += 1 + t * 5 + c;
                }
                sig = sig * 31 + cf;
            }
            sig = sig * 31 + me->Buildings.Count;
            // 不再用「每 600 帧强制快照」——那会把日志撑爆，反而冲掉真正的操作事件。
            // 只在真实状态变化时记录（sig 已包含全部关键量）。

            if (sig != sigPrev) {
                sigPrev = sig;
                LogFmt("TP @%ld ==== change ====", g_ctrl->currentFrame);
                LogFmt("TP producer: building=%d unit=%d infantry=%d aircraft=%d",
                       me->ProducingBuildingTypeIndex, me->ProducingUnitTypeIndex,
                       me->ProducingInfantryTypeIndex, me->ProducingAircraftTypeIndex);
                LogFmt("TP factories: count=%d", FactoryClass::Array.Count);
                for (int i = 0; i < FactoryClass::Array.Count; ++i) {
                    FactoryClass* const pf = FactoryClass::Array.GetItem(i);
                    if (!pf || !pf->Object)
                        continue;
                    ObjectTypeClass* const ot = pf->Object->GetType();
                    LogFmt("TP   f%d owner=%d obj=%08X type=%s prog=%d/54 susp=%d stage=%d rate=%d step=%d",
                           i, pf->Owner ? (int)pf->Owner->ArrayIndex : -1,
                           (unsigned)(uintptr_t)pf->Object,
                           ot ? ot->ID : "?", pf->GetProgress(),
                           (int)pf->IsSuspended, (int)pf->Production.Value,
                           (int)pf->Production.Rate, (int)pf->Production.Step);
                }
                {
                    SidebarClass* const pSb = &SidebarClass::Instance;
                    LogFmt("TP sidebar: active=%d tab=%d counts=[%d,%d,%d,%d]",
                           (int)pSb->IsSidebarActive, pSb->ActiveTabIndex,
                           pSb->Tabs[0].CameoCount, pSb->Tabs[1].CameoCount,
                           pSb->Tabs[2].CameoCount, pSb->Tabs[3].CameoCount);
                    for (int t = 0; t < 4; ++t) {
                        StripClass& st = pSb->Tabs[t];
                        int const n = (st.CameoCount > 0 && st.CameoCount <= 75) ? st.CameoCount : 0;
                        for (int c = 0; c < n; ++c) {
                            BuildType& bt = st.Cameos[c];
                            if (!bt.CurrentFactory)
                                continue;
                            TechnoTypeClass* const tp2 = g_catType[0];
                            (void)tp2;
                            LogFmt("TP   cf t%d c%d abs=%d idx=%d factory=%08X prog=%d",
                                   t, c, (int)bt.ItemType, bt.ItemIndex,
                                   (unsigned)(uintptr_t)bt.CurrentFactory, bt.Progress.Value);
                        }
                    }
                }
                {
                    int nb = 0;
                    for (auto const& pB : me->Buildings) {
                        if (!pB || !pB->Type)
                            continue;
                        if (pB->Type->Factory == AbstractType::None)
                            continue;
                        ++nb;
                        LogFmt("TP   bld id=%d %s factory=%08X",
                               (int)(uintptr_t)pB, pB->Type->ID,
                               (unsigned)(uintptr_t)pB->Factory);
                    }
                    LogFmt("TP prodBuildings: %d", nb);
                }
            }
            (void)snapPrev;
        }
    }
    // v11（R1 正解）：把原生侧栏枚举进 obs 的 sb 段（独立 seqlock）。
    // 侧栏槽位靠逐步造建筑解锁，所以这张表会随局面进展增长。
    static long lastSidebarWrite = -1000;
    if (g_ctrl && (g_ctrl->currentFrame - lastSidebarWrite) >= 30) {
        lastSidebarWrite = g_ctrl->currentFrame;
        SidebarClass* const pSb = &SidebarClass::Instance;
        ++g_obs->sb_seq;                       // 奇 = 写入中
        g_obs->sb_frame = g_ctrl->currentFrame;
        g_obs->sb_match_id = g_ctrl->matchId;
        g_obs->sb_house = (long)(HouseClass::CurrentPlayer ? HouseClass::CurrentPlayer->ArrayIndex : -1);
        if (pSb) {
            g_obs->sb_state = 1;
            g_obs->sb_active_tab = pSb->ActiveTabIndex;
            g_obs->sb_flags = pSb->IsSidebarActive ? 1 : 0;
            long n = 0;
            for (int tab = 0; tab < 4; ++tab) {
                StripClass& strip = pSb->Tabs[tab];
                int const cnt = strip.CameoCount;
                g_obs->sb_tab_counts[tab] = (cnt > 0 && cnt <= 75) ? cnt : 0;
                if (cnt <= 0 || cnt > 75)
                    continue;
                for (int c = 0; c < cnt && n < kObsSidebarMax; ++c) {
                    BuildType& b = strip.Cameos[c];
                    g_obs->sb_cameo[n][0] = (long)b.ItemType;
                    g_obs->sb_cameo[n][1] = (long)b.ItemIndex;
                    g_obs->sb_cameo[n][2] = (long)tab;
                    g_obs->sb_cameo[n][3] = (long)c;
                    ++n;
                }
            }
            g_obs->sb_count = n;
        } else {
            g_obs->sb_state = 0;
            g_obs->sb_count = 0;
        }
        ++g_obs->sb_seq;                       // 偶 = 写完
    }

    static long lastSidebarProbe = -1000;
    if (g_ctrl && g_sidebarProbe && (g_ctrl->currentFrame - lastSidebarProbe) >= 300) {
        lastSidebarProbe = g_ctrl->currentFrame;
        SidebarClass* const pSide = &SidebarClass::Instance;   // Instance 是引用（0x87F7E8）
        if (pSide) {
            int totalCameos = 0;
            for (int tab = 0; tab < 4; ++tab) {
                StripClass& strip = pSide->Tabs[tab];
                int const n = strip.CameoCount;
                if (n > 0 && n <= 75)
                    totalCameos += n;
            }
            // v11 诊断：导出 SidebarClass 的虚表，用来定位 SidebarClass::Activate(int control)。
            // YRpp 只声明了 `virtual bool Activate(int control) R0;`，没给地址；虚表是唯一可靠来源。
            {
                void*** const vt = reinterpret_cast<void***>(pSide);
                if (vt && vt[0]) {
                    LogFmt("sidebar: vtable=%08X", (unsigned)(uintptr_t)vt[0]);
                    for (int k = 0; k < 40; ++k) {
                        LogFmt("sidebar: vfn[%d]=%08X", k, (unsigned)(uintptr_t)vt[0][k]);
                    }
                    FlushLog();
                }
            }
            LogFmt("sidebar: activeTab=%d totalCameos=%d [%d,%d,%d,%d] active=%d",
                   pSide->ActiveTabIndex, totalCameos,
                   pSide->Tabs[0].CameoCount, pSide->Tabs[1].CameoCount,
                   pSide->Tabs[2].CameoCount, pSide->Tabs[3].CameoCount,
                   (int)pSide->IsSidebarActive);
            FlushLog();
            for (int tab = 0; tab < 4; ++tab) {
                StripClass& strip = pSide->Tabs[tab];
                int const n = strip.CameoCount;
                if (n <= 0 || n > 75)
                    continue;
                for (int c = 0; c < n; ++c) {
                    BuildType& b = strip.Cameos[c];
                    LogFmt("sidebar: tab=%d cameo=%d idx=%d absType=%d progress=%d factory=%08X",
                           tab, c, b.ItemIndex, (int)b.ItemType, b.Progress.Value,
                           (unsigned)(uintptr_t)b.CurrentFactory);
                }
            }
            FlushLog();
        } else {
            LogFmt("sidebar: Instance is null");
        }
    }

    // v10（ProduceStep=4）：手动推进生产计时器。
    // 依据：FactoryClass+0x24 是 Production.Value（StageClass，走满 54 步算完工），
    // StageClass::Update() 只在 Rate!=0 且 Timer 到期时 Value += Step；
    // 而这个 Update 由 FactoryClass::AI() 调——引擎不会对我们自建的工厂调 AI。
    // 所以这里每帧替它调一次。只处理自己的、未挂起的、有产物的工厂。
    if (g_produceStep == 4 && g_ctrl && (g_ctrl->currentFrame & 1) == 0) {
        for (auto const& pF : FactoryClass::Array) {
            if (!pF || !pF->Owner || pF->Owner != HouseClass::CurrentPlayer)
                continue;
            if (!pF->Object)
                continue;
            // DemandProduction 会把 IsSuspended 置 1（等待完工释放）。手动驱动模式下我们自己清掉它，
            // 否则下面的 Update() 永远不会被走到（这也是之前 F4 一行都没打的原因）。
            if (pF->IsSuspended) {
                pF->IsSuspended = false;
                LogFmt("produce: F4a cleared suspended obj=%08X", (unsigned)(uintptr_t)pF->Object);
            }
            if (pF->Production.Rate == 0)
                continue;
            bool const changed = pF->Production.Update();
            if (changed) {
                // 关键探针：Value 走满 54 时，手动置「完工」状态并试着自己释放物件。
                // 依据 CompletedProduction(0x4CA1A0) 的核心逻辑：Object!=null && Value==0x36 时
                //   Object=null; IsSuspended=1; [0x5d]=1; Value=0  ⇒ 物件被「释放」出去。
                if (pF->Production.Value >= 54) {
                    TechnoClass* const pObj = pF->Object;
                    LogFmt("produce: F5 done! value=%d obj=%08X type=%08X -> releasing",
                           54, (unsigned)(uintptr_t)pObj,
                           pObj ? (unsigned)(uintptr_t)pObj->GetType() : 0u);
                    FlushLog();
                    // 调用引擎自己的完成流程
                    bool const okDone = pF->CompletedProduction();
                    LogFmt("produce: F6 CompletedProduction -> %d (value=%d obj=%08X susp=%d)",
                           okDone ? 1 : 0, pF->Production.Value,
                           (unsigned)(uintptr_t)pF->Object, (int)pF->IsSuspended);
                    FlushLog();
                } else if ((pF->Production.Value % 9) == 0) {
                    LogFmt("produce: F4 tick value=%d/%d rate=%d obj=%08X",
                           pF->Production.Value, 54, pF->Production.Rate, (unsigned)(uintptr_t)pF->Object);
                }
            }
        }
    }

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
    // v10（R7）：模式回读。来源 SessionClass::Instance.GameMode（0xA8B238）。
    // 训练侧要能区分「战役 0」与「读不到 -1」——所以引擎没就绪时写 -1，不写 0。
    {
        long mode = -1;
        if (GameMapped()) {
            mode = (long)SessionClass::Instance.GameMode;
        }
        g_obs->mode = mode;
    }

    WriteProdSupers();                       // v7：生产队列 + 支援技能（在主 seqlock 窗口内写，读侧一致）
    PublishBuildAvailability(me);            // v15：本机玩家可建造表随常规观测推送
    UpdateObsCellLegality(g_obs->current_cell_legality, MapClass::Instance,
                          g_obs->frame, g_obs->match_id, g_obs->in_match != 0);
    if (g_obsPlacementCandidates)
        PublishPlacementAvailability(me);
    else {
        g_obs->current_placement = {};
        g_obs->current_placement_masks.state = g_obs->current_placement_masks.count = 0;
    }
    UpdateObsCellPassability(g_obs->current_cell_passability, MapClass::Instance,
                             g_obs->frame, g_obs->match_id, g_obs->in_match != 0);
    UpdateObsExploration(*g_obs, MapClass::Instance, me);
    PlaceTick();                             // v8：放置查询增量扫描（每帧一批）
    BuildTick();                             // v9：建造可用性查询增量扫描（每帧一批；需求 R1）
    OreTick();                               // v10：矿格储量增量扫描（需求 R8）
    g_obs->seq += 1;                         // 变偶：完成（seq 单调 +2，读侧按「奇=写入中」重试）
}

// ---- v10（R8）：矿格储量扫描 --------------------------------------------------------------
// 节奏与地形区一致：换局（match_id 变）时全量重扫，之后每帧刷新一批（OrePerFrame 格）。
// 数据来源是引擎自己的接口：CellClass::GetContainedTiberiumIndex() @0x485010（矿种，-1 = 无）
// 与 CellClass::GetContainedTiberiumValue() @0x485020（该格矿价值）。两者在 yrpp/CellClass.h:162-176
// 有 JMP_THIS 声明（实证存在），所以不需要 RE 猜偏移。
static long g_orePerFrame = 4096;   // OrePerFrame（每帧评估多少格；clamp 见下）
static long g_oreMatch = -1;        // 当前 ore 段对应的 match_id
static long g_oreIdx   = 0;         // 增量游标（格阵行优先下标）
static bool g_oreFull  = false;     // 本轮是否已做过全量
// OrePeriod（v10，R8）：扫完一遍后隔多少帧重扫一遍。矿会被挖走，只靠换局重扫跟不上；
// 0 = 只在换局时扫。每次完整扫描按 OrePerFrame 分批进行。
static long g_orePeriod = 300;
static long g_oreDoneFrame = -1;    // 上一遍扫完时的帧（用于判断是否该重扫）
static long g_orePass = 0;          // 扫描轮次（写入 ore_reserved0，读侧可据此判新旧）

static void OreReset(char const* why)
{
    g_oreMatch = -1;
    g_oreIdx = 0;
    g_oreFull = false;
    LogFmt("ore: reset (%s)", why);
}

static void OreTick()
{
    if (!g_obs)
        return;
    MapClass& map = MapClass::Instance;
    LTRBStruct const& bounds = map.MapCoordBounds;
    long const mid = g_obs->match_id;
    long const frame = g_obs->frame;
    bool const valid = g_obs->in_match && mid && bounds.Left >= 0 && bounds.Top >= 0
        && bounds.Right >= bounds.Left && bounds.Bottom >= bounds.Top
        && bounds.Right < kObsCellLegalitySide && bounds.Bottom < kObsCellLegalitySide;
    long const x0 = valid ? bounds.Left : 0;
    long const y0 = valid ? bounds.Top : 0;
    long const w = valid ? bounds.Right - bounds.Left + 1 : 0;
    long const h = valid ? bounds.Bottom - bounds.Top + 1 : 0;
    long const cells = w * h;
    long const total = cells < kObsOreMax ? cells : kObsOreMax;

    bool const newGrid = mid != g_oreMatch || w != g_obs->ore_width || h != g_obs->ore_height
        || x0 != g_obs->ore_origin_x || y0 != g_obs->ore_origin_y;
    bool const rescan = g_oreFull && g_orePeriod > 0 && g_oreDoneFrame >= 0
        && (frame - g_oreDoneFrame) >= g_orePeriod;
    if (!newGrid && (!total || (g_oreFull && !rescan)))
        return;

    g_obs->ore_seq += 1;   // 地图头、格阵和完成标志统一在独立 seqlock 内发布。
    if (newGrid) {
        g_oreMatch = mid;
        g_orePass = 0;
        g_obs->ore_width = w;
        g_obs->ore_height = h;
        g_obs->ore_origin_x = x0;
        g_obs->ore_origin_y = y0;
        g_obs->ore_cells = total;
        g_obs->ore_truncated = cells > total ? 1 : 0;
        g_obs->ore_match_id = mid;
        g_obs->ore_reserved[0] = 0;
        g_obs->ore_reserved[1] = -1;
        memset(g_obs->ore_cell_value, 0, total * sizeof(g_obs->ore_cell_value[0]));
        LogFmt("ore: new scan origin=(%ld,%ld) %ldx%ld cells=%ld match=%ld truncated=%ld",
               x0, y0, w, h, total, mid, g_obs->ore_truncated);
    } else if (rescan) {
        LogFmt("ore: periodic rescan (every %ld frames, pass=%ld)", g_orePeriod, g_orePass + 1);
    }

    if (newGrid || rescan) {
        g_oreIdx = 0;
        g_oreFull = false;
        g_oreDoneFrame = -1;
        g_obs->ore_frame = -1;
        // 周期重扫从较晚帧开始。保留上次完成帧，读侧可用帧号不同识别部分扫描。
        g_obs->ore_total = 0;
        g_obs->ore_riched = 0;
    }

    if (!total) {
        g_obs->ore_seq += 1;
        return;
    }

    long const from = g_oreIdx;
    long const to = (from + g_orePerFrame < total) ? from + g_orePerFrame : total;
    long riched = 0, totalVal = 0;
    for (long i = from; i < to; ++i) {
        CellStruct const cell{static_cast<short>(x0 + i % w), static_cast<short>(y0 + i / w)};
        CellClass const* const pC = map.CoordinatesLegal(cell) ? map.TryGetCellAt(cell) : nullptr;
        int val = 0;
        if (pC && (!g_obsRespectShroud || ObservationCellExplored(pC))) {
            int const tib = reinterpret_cast<int(__thiscall*)(void const*)>(0x485010u)(pC);
            if (tib >= 0) {
                val = reinterpret_cast<int(__thiscall*)(void const*)>(0x485020u)(pC);
                if (val < 0) val = 0;
                if (val > 65535) val = 65535;
            }
        }
        g_obs->ore_cell_value[i] = (unsigned short)val;
        if (val > 0) { ++riched; totalVal += val; }
    }
    g_obs->ore_riched += riched;
    g_obs->ore_total += totalVal;
    g_obs->ore_frame = frame;
    g_oreIdx = to;
    if (g_oreIdx == total) {
        g_oreFull = true;
        g_oreDoneFrame = frame;
        ++g_orePass;
        g_obs->ore_reserved[0] = g_orePass;
        g_obs->ore_reserved[1] = g_oreDoneFrame;
        LogFmt("ore: scan done pass=%ld cells=%ld riched=%ld total_value=%ld",
               g_orePass, total, g_obs->ore_riched, g_obs->ore_total);
    }
    g_obs->ore_seq += 1;   // 变偶：可读。
}
// ---- 类型查找（按名称 hash，覆盖建筑/载具/步兵/空军）----------------------------------
// 由侧栏 cameo 的 (ItemType, ItemIndex) 反查类型对象。
// 侧栏 BuildType 只存这两个字段，不直接存类型指针；各 Array 的 ItemIndex 就是它的下标。
ObjectTypeClass* TechnoTypeFromCameo(AbstractType abs, int index)
{
    if (index < 0)
        return nullptr;
    // 注意：侧栏 BuildType::ItemType 里存的**不是** AbstractType 枚举值，而是另一套编号。
    // 观测侧已实证的映射（tools/yr_observe.py ABS_NAME）：
    //   7 = building, 16 = infantry, 40 = unit, 2 = aircraft（1/39 也是 unit 类）。
    // 直接按这些数值分派，不要用 AbstractType::BuildingType 之类的枚举比较（会全部落到 default）。
    switch ((int)abs) {
    case 7:
        return (index < BuildingTypeClass::Array.Count) ? BuildingTypeClass::Array.GetItem(index) : nullptr;
    case 16:
        return (index < InfantryTypeClass::Array.Count) ? InfantryTypeClass::Array.GetItem(index) : nullptr;
    case 40: case 1: case 39:
        return (index < UnitTypeClass::Array.Count) ? UnitTypeClass::Array.GetItem(index) : nullptr;
    case 2:
        return (index < AircraftTypeClass::Array.Count) ? AircraftTypeClass::Array.GetItem(index) : nullptr;
    default:
        return nullptr;
    }
}

// ---- Sidebar shadow map（MO/Ares 的 BuildType 布局不可读时的权威替代）----------------
// AddCameo 的实测布局（0x6A6423 处）：
//   StripClass*  = EDI
//   CameoCount   = [strip + 0x54]
//   Cameos[]     = strip + 0x58，stride 0x34，ItemIndex @+0，ItemType @+4
// 这里只记录 AddCameo 的**入参**和它实际落到的槽位，不读 BuildType。
// 换局时 g_ctrl->matchId 变化，整表重置。
struct ShadowCameo
{
    int tab;
    int cameo;
    int absType;
    int itemIndex;
};
static constexpr int kSidebarTabsOffset = 0x1544;
static constexpr int kSidebarTabStride = 0xF94;
static constexpr int kShadowCameoMax = 4 * 75;
static ShadowCameo g_shadowCameos[kShadowCameoMax];
static int g_shadowCameoCount = 0;
static long g_shadowCameoMatch = -1;

static StripClass* SidebarStripForTab(int tab)
{
    if (tab < 0 || tab >= 4)
        return nullptr;
    return reinterpret_cast<StripClass*>(
        reinterpret_cast<char*>(&SidebarClass::Instance) + kSidebarTabsOffset + tab * kSidebarTabStride);
}

static int SidebarCameoCountForTab(int tab)
{
    StripClass* const p = SidebarStripForTab(tab);
    if (!p)
        return 0;
    int const n = *reinterpret_cast<int*>(reinterpret_cast<char*>(p) + 0x54);
    return (n > 0 && n <= 75) ? n : 0;
}

static void ShadowCameoResetIfNewMatch()
{
    long const mid = g_ctrl ? g_ctrl->matchId : 0;
    if (mid != g_shadowCameoMatch) {
        g_shadowCameoMatch = mid;
        g_shadowCameoCount = 0;
    }
}

// 从**实际 MO/Ares TabDataStruct 布局**快照侧栏 cameo 表，生成 shadow map。
// 不读 stock YR 的旧 BuildType 偏移；也不 hook AddCameo（避免在侧栏构建上下文中重入）。
// 实际布局（0x6A63E5 / 0x6A8716 反汇编）：
//   CameoCount @ strip+0x54，Cameos @ strip+0x58，stride 0x34，ItemIndex @+0，ItemType @+4。
static void RefreshShadowCameosFromSidebar()
{
    ShadowCameoResetIfNewMatch();
    int n = 0;
    for (int tab = 0; tab < 4; ++tab) {
        StripClass* const pStrip = SidebarStripForTab(tab);
        if (!pStrip)
            continue;
        int const cc = SidebarCameoCountForTab(tab);
        for (int ci = 0; ci < cc && n < kShadowCameoMax; ++ci) {
            char* const pCameo = reinterpret_cast<char*>(pStrip) + 0x58 + ci * 0x34;
            int const itemIndex = *reinterpret_cast<int*>(pCameo);
            int const absType = *reinterpret_cast<int*>(pCameo + 4);
            if (itemIndex < 0)
                continue;
            g_shadowCameos[n].tab = tab;
            g_shadowCameos[n].cameo = ci;
            g_shadowCameos[n].absType = absType;
            g_shadowCameos[n].itemIndex = itemIndex;
            ++n;
        }
    }
    g_shadowCameoCount = n;
}

static bool TypeHashMatches(TechnoTypeClass const* pT, long hash)
{
    if (!pT) return false;
    if ((long)Fnv1a(pT->Name) == hash) return true;
    // INI 段名（ID）也作为别名：Bridge 直接传 GAPILE/GAPOWR 时无需先解析显示名。
    return pT->ID && (long)Fnv1a(pT->ID) == hash;
}

TechnoTypeClass* FindTypeByHash(long hash)
{
    for (auto const& pT : BuildingTypeClass::Array)
        if (TypeHashMatches(pT, hash)) return pT;
    for (auto const& pT : UnitTypeClass::Array)
        if (TypeHashMatches(pT, hash)) return pT;
    for (auto const& pT : InfantryTypeClass::Array)
        if (TypeHashMatches(pT, hash)) return pT;
    for (auto const& pT : AircraftTypeClass::Array)
        if (TypeHashMatches(pT, hash)) return pT;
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

static bool IsFriendlyTarget(TechnoClass const* actor, TechnoClass const* target)
{
    return actor->Owner && target->Owner
        && (actor->Owner == target->Owner || actor->Owner->IsAlliedWith(target->Owner));
}

// The command executes at frame start. Publish the conversion in the current
// entity row before the receipt can be read, even if frame end is still pending.
static void PublishAcceptedBuildingConversion(UnitClass* unit, long entityId, long uniqueId)
{
    if (!g_obs || !g_obs->in_match || g_obs->match_id != g_ctrl->matchId || !StillInGame(unit)
        || (long)unit->UniqueID != uniqueId || !unit->IsAlive || unit->InLimbo
        || unit->Health <= 0 || unit->Undeploying || !(IsBuildingConversionPending(*unit)
            || HasBuildingDeployRelocation(*unit, entityId)))
        return;
    for (long i = 0; i < g_obs->entity_count; ++i) {
        auto& entity = g_obs->entities[i];
        if (entity.id == entityId && entity.unique_id == uniqueId && entity.deploy_kind == 1) {
            if (entity.deploy_state != 1) {
                ++g_obs->seq;
                entity.deploy_state = 1;
                ++g_obs->seq;
            }
            return;
        }
    }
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
    case 13: return -27;  // 请求格未能落地
    case 14: return -29;  // 放置查询被配置关闭（PlaceScan=0）
    case 15: return -28;  // 类型不是建筑（放置判定只对建筑有意义）
    case 16: return -30;  // 放置扫描启动失败（地图尺寸/共享内存）
    case 17: return -33;  // 建造查询被配置关闭（BuildScan=0）
    case 18: return -35;  // 建造扫描启动失败（类型目录为空/共享内存）
    case 19: return -21;  // 类型不在类型目录里（canbuild 定向查询）
    case 20: return -32;  // mission 下标越界（只有 0..31 是有效任务）
    case 21: return -36;  // 超武不存在/未授予（swfire）
    case 22: return -37;  // 超武未充能/被挂起（swfire）
    case 23: return -38;  // 非本机玩家房不允许开火（swfire）
    case 25: return -40;  // 命令执行者非己方单位（2026-12-01：修复幽灵 actor）
    case 26: return -41;  // 建筑地基上仍有未探索格
    default: return -5;
    }
}

// 静态归属归类（没有前置谓词可用时的兜底；有前置谓词时由 FaultOf 覆盖）
static long FaultFromStatus(long status)
{
    switch (status) {
    case -1:  return kFault_Harness;   // 控制未开
    case -2:  return kFault_Harness;   // 模式不支持
    // -3：执行者实体无效。口径与训练侧约定一致（见 docs/r1-r4-r6-r7-r8-answers.md R4 表）：
    // 绝大多数是训练侧持有的是**过期 id**（实体已死），不是模型选错动作 ⇒ 归引擎侧/时序，不计模型惩罚。
    case -3:  return kFault_Engine;
    case -4:  return kFault_Request;   // 目标格非法（越界/取不到格子）
    case -5:  return kFault_Request;   // 动作非法/不支持（opcode 不认识）
    case -6:  return kFault_Request;   // 目标对象不存在或不可见
    case -7:  return kFault_Engine;    // 单位做不了（引擎任务状态机拒绝）
    case -21: return kFault_Request;   // 类型不存在
    case -22: return kFault_Request;   // 房不存在
    case -23: return kFault_Engine;    // 没有能生产该类型的建筑
    case -24: return kFault_Engine;    // 排产被拒（资金/前置/上限）
    case -25: return kFault_Engine;    // 引擎未接受生产请求
    case -26: return kFault_Engine;    // 没有等待落地的建筑
    case -27: return kFault_Engine;    // 目标附近找不到可落地格
    case -28: return kFault_Request;   // 类型不是建筑（模型给错了类型）
    case -29: return kFault_Harness;   // 放置查询被配置关闭
    case -30: return kFault_Harness;   // 放置扫描启动失败（地图/共享内存）
    case -31: return kFault_Engine;    // 扫描中换了地图（世界变了）
    case -32: return kFault_Request;   // mission 下标越界
    case -33: return kFault_Harness;   // 建造查询被配置关闭
    case -34: return kFault_Engine;    // 扫描中类型目录变了（换局）
    case -35: return kFault_Harness;   // 建造扫描启动失败
    case -36: return kFault_Request;   // 该房没有这个超武/未授予（模型给错了超武名）
    case -37: return kFault_Engine;    // 超武未充能/被挂起/引擎拒绝
    case -38: return kFault_Request;   // 非本机玩家房不允许开火（模型给错了房号）
    case -40: return kFault_Request;   // 命令目标非己方单位（模型选错了 actor）
    case -41: return kFault_Request;   // 建筑地基上仍有未探索格
    default:  return kFault_Engine;
    }
}

// 归属判定（需求 R4 的判定规则，集中在这里）
static long FaultOf(long status, long preState)
{
    if (status >= 0)
        return kFault_None;
    if (preState == kPre_Yes)
        return kFault_Precheck;        // 前置谓词说"行"、引擎仍拒绝 ⇒ 训练侧没算准
    if (preState == kPre_No || preState == kPre_Temp)
        return kFault_Request;         // 前置谓词说"不行"仍下发 ⇒ 模型选错
    return FaultFromStatus(status);
}

static char const* FaultText(long fault)
{
    switch (fault) {
    case kFault_None:     return "none";
    case kFault_Request:  return "request/model";
    case kFault_Engine:   return "engine";
    case kFault_Harness:  return "harness/config";
    case kFault_Precheck: return "precheck-mismatch (trainer-side model off)";
    default:              return "unknown";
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
    case -25: return "engine did not accept the production request";
    case -26: return "no building awaiting placement";
    case -27: return "no valid cell near target";
    case -28: return "type is not a building";
    case -29: return "placement query disabled (PlaceScan=0)";
    case -30: return "placement scan could not start";
    case -31: return "map changed during placement scan";
    case -32: return "invalid mission index (0..31)";
    case -33: return "build query disabled (BuildScan=0)";
    case -34: return "type catalog changed during build scan";
    case -35: return "build scan could not start";
    case -36: return "superweapon not found or not granted";
    case -37: return "superweapon not charged or suspended";
    case -38: return "foreign house cannot fire superweapon";
    case -40: return "command target is not an owned unit";
    case -41: return "building foundation contains an unexplored cell";
    default:  return "unknown";
    }
}

// 回填结果（fault 由 FaultOf 一处算；pre_state/pre_reason 是 DLL 自己问引擎得到的答案）
static void SlotSetResult(CtrlSlot& s, long status, long frame,
                          long preState = kPre_None, long preReason = 0,
                          long postState = kPost_None, long postEntityId = 0)
{
    s.status = status;
    s.done_frame = frame;
    s.pre_state = preState;
    s.pre_reason = preReason;
    s.post_state = postState;
    s.post_entity_id = postEntityId;
    s.fault = FaultOf(status, preState);
    lstrcpynA(s.error, ErrorText(status), (int)sizeof(s.error));
}

// 幂等环：最近 64 个 (req_lo, req_hi) → (status, frame)。req 全 0 表示不做幂等。
static const int kIdemSize = 64;
static long g_idemLo[kIdemSize] = {0};
static long g_idemHi[kIdemSize] = {0};
static long g_idemStatus[kIdemSize] = {0};
static long g_idemFrame[kIdemSize] = {0};
static long g_idemFault[kIdemSize] = {0};      // v4：重复投递时连归属/前置答案一起回放
static long g_idemPre[kIdemSize] = {0};
static long g_idemPreReason[kIdemSize] = {0};
static long g_idemPost[kIdemSize] = {0};      // 后置状态一起回放
static long g_idemPostEnt[kIdemSize] = {0};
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

static void IdemRecord(long lo, long hi, long status, long frame,
                       long fault = kFault_None, long preState = kPre_None, long preReason = 0,
                       long postState = kPost_None, long postEntityId = 0)
{
    if (!lo && !hi) return;
    int const i = g_idemNext;
    g_idemLo[i] = lo; g_idemHi[i] = hi; g_idemStatus[i] = status; g_idemFrame[i] = frame;
    g_idemFault[i] = fault; g_idemPre[i] = preState; g_idemPreReason[i] = preReason;
    g_idemPost[i] = postState; g_idemPostEnt[i] = postEntityId;
    g_idemNext = (g_idemNext + 1) % kIdemSize;
    if (g_idemCount < kIdemSize) ++g_idemCount;
}

static void IdemReset() { g_idemCount = 0; g_idemNext = 0; }

// 找可供基地车开过去展开的格；只有真正到达该格才重试原生转换。
static CellClass* FindDeployRelocation(UnitClass* pU, BuildingTypeClass* pInto, const CellStruct& origin)
{
    MapClass& map = MapClass::Instance;
    bool const offset = pInto->GetFoundationWidth() > 2 || pInto->GetFoundationHeight(false) > 2;
    auto canPlace = [&](CellStruct cell) {
        if (offset) {
            --cell.X;
            --cell.Y;
        }
        return map.IsWithinUsableArea(cell, false) && pInto->CanPlaceHere(&cell, pU->Owner);
    };
    if (canPlace(origin))
        return nullptr; // 不是可通过挪车解决的地基拒绝
    for (int radius = 1; radius <= 6; ++radius) {
        for (int dy = -radius; dy <= radius; ++dy) {
            for (int dx = -radius; dx <= radius; ++dx) {
                if (dx != -radius && dx != radius && dy != -radius && dy != radius)
                    continue;
                CellStruct const cell{ (short)(origin.X + dx), (short)(origin.Y + dy) };
                if (map.IsWithinUsableArea(cell, false) && canPlace(cell)) {
                    if (CellClass* const pCell = map.TryGetCellAt(cell))
                        return pCell;
                }
            }
        }
    }
    return nullptr;
}

static void AdvanceBuildingDeployRelocations()
{
    if (g_buildingDeployRelocations.empty())
        return;
    if (!g_ctrl->inMatch) {
        g_buildingDeployRelocations.clear();
        return;
    }
    if (PauseRefCount() > 0)
        return;
    long const frame = g_ctrl->currentFrame;
    for (auto it = g_buildingDeployRelocations.begin(); it != g_buildingDeployRelocations.end();) {
        auto const entityId = it->first;
        auto const relocation = it->second;
        auto* const pT = static_cast<TechnoClass*>(EntityPtrFor(entityId));
        if (relocation.matchId != g_ctrl->matchId || !pT || !StillInGame(pT)
            || pT->UniqueID != relocation.uniqueId || pT->WhatAmI() != AbstractType::Unit
            || pT->Owner != HouseClass::CurrentPlayer || !pT->IsAlive || pT->InLimbo || pT->Health <= 0) {
            it = g_buildingDeployRelocations.erase(it);
            continue;
        }
        auto* const unit = static_cast<UnitClass*>(pT);
        auto* const target = MapClass::Instance.TryGetCellAt(relocation.cell);
        auto const cell = unit->GetMapCoords();
        bool const atTarget = cell.X == relocation.cell.X && cell.Y == relocation.cell.Y;
        // A player or the engine can change orders outside the model bridge.
        bool const canceled = !target || !unit->Type || !unit->Type->DeploysInto || unit->Undeploying
            || (unit->Destination && unit->Destination != target) || (!unit->Destination && !atTarget);
        bool const expired = frame < relocation.startFrame
            || frame - relocation.startFrame >= kBuildingDeployRelocationFrames;
        if (canceled || expired || IsBuildingConversionPending(*unit)) {
            LogFmt("deploy: unit ent=%ld relocation cleared reason=%s frame=%ld", entityId,
                   canceled ? "canceled" : expired ? "expired" : "already-converting", frame);
            FlushLog();
            it = g_buildingDeployRelocations.erase(it);
            continue;
        }
        if (!atTarget || (unit->Destination && unit->Locomotor && unit->Locomotor->Is_Moving_Now())) {
            ++it;
            continue;
        }

        // Clear first. A failed retry gives control back on the next observation,
        // and a successful retry may immediately consume the vehicle.
        it = g_buildingDeployRelocations.erase(it);
        bool const started = unit->TryToDeploy();
        if (started)
            PublishAcceptedBuildingConversion(unit, entityId, (long)relocation.uniqueId);
        LogFmt("deploy: unit ent=%ld relocation-arrival cell=%d,%d native=%d frame=%ld",
               entityId, (int)relocation.cell.X, (int)relocation.cell.Y, started ? 1 : 0, frame);
        FlushLog();
    }
}

#include "native_selection.inc"
#include "tank_round_reset.inc"

// Returns false only for a native waypoint awaiting engine confirmation.
static bool ExecuteCommand(CtrlSlot& s, long opcode, long entId, long p1, long p2)
{
        LogFmt("cmd: recv opcode=%ld ent=%ld", opcode, entId);
        FlushLog();
        long const frame  = g_ctrl->currentFrame;
        // 幂等：同 req 重复投递时回放上次结果，不重复执行
        // （req_lo/hi=(0,0) = 不做幂等 —— IdemFind(0,0) 恒 -1，训练侧多数命令走这条）
        int const dup = IdemFind(s.req_lo, s.req_hi);
        if (dup >= 0) {
            SlotSetResult(s, g_idemStatus[dup], g_idemFrame[dup],
                          g_idemPre[dup], g_idemPreReason[dup],
                          g_idemPost[dup], g_idemPostEnt[dup]);
            ++g_ctrl->idempotent_hits;
            return true;
        }
        long err = 0;
        long postState = kPost_None;    // v5（R11）：仅 deploy 会改写
        long postEntityId = 0;
        if (opcode == kTankRoundResetOpcode) {
            long const status = TankRoundResetCommand(entId, p1, p2);
            SlotSetResult(s, status, frame);
            return true;
        }
        if (opcode >= 28 && opcode <= 33) {
            long const status = ApplyNativeSelectionCommand(opcode, entId, p1, p2, postState, postEntityId);
            if (status == kNativeRoutePending)
                return false;
            SlotSetResult(s, status, frame, kPre_None, 0, postState, status == 1 ? postEntityId : 0);
            IdemRecord(s.req_lo, s.req_hi, s.status, frame, s.fault, s.pre_state, s.pre_reason,
                       s.post_state, s.post_entity_id);
            LogFmt("volknet-native-selection-v1: opcode=%ld frame=%ld status=%ld count=%ld",
                   opcode, frame, status, postEntityId);
            FlushLog();
            return true;
        }
        // canmove（opcode 25）：MapClass::CoordinatesLegal(CellStruct)，与 move 目标格校验同源。
        // 只查询、无副作用；p1/p2 = 目标格 x,y。返回 1 = legal，-4 = target cell invalid。
        // 训练侧用它过滤 move/hunt 候选，而不是拿 MapRect 当世界边界。
        if (opcode == 25) {
            CellStruct cell;
            cell.X = (short)p1;
            cell.Y = (short)p2;
            bool const legal = MapClass::Instance.CoordinatesLegal(cell);
            LogFmt("canmove: x=%ld y=%ld legal=%d", (long)cell.X, (long)cell.Y, legal ? 1 : 0);
            SlotSetResult(s, legal ? 1 : -4, frame);
            IdemRecord(s.req_lo, s.req_hi, s.status, frame, s.fault, s.pre_state, s.pre_reason);
            return true;
        }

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
                SlotSetType(s, pBldType);
            }
            long const status = StatusFromErr(err);
            SlotSetResult(s, status, frame);
            g_ctrl->last_status = status;
            g_ctrl->cmd_err = (status < 0) ? status : 0;
            g_ctrl->last_fault = s.fault;
            IdemRecord(s.req_lo, s.req_hi, status, frame, s.fault, s.pre_state, s.pre_reason);
            return true;
        }
        // 查询类命令（canbuild，opcode 8，v9 / 需求 R1）："这个房能不能造这个类型"的**原生三态**。
        // p1 = 类型 hash（0 = 全表异步扫描），p2 = 房号（-1 = 本机玩家）。
        // 定向查询当场算完：pre_state = 1 可造 / 0 不可造 / -1 暂不可造 / 9 未知；pre_reason = 原因码；
        // error 文本同时给出人类可读的答案；obs 的 build 段按下标另存同一答案（全表查询异步就绪）。
        if (opcode == 8) {
            HouseClass* pOwner = nullptr;
            if (p2 >= 0) {
                if (p2 < HouseClass::Array.Count)
                    pOwner = HouseClass::Array.GetItem((int)p2);
            } else {
                pOwner = HouseClass::CurrentPlayer;
            }
            long preState = kPre_None, preReason = 0;
            if (!g_buildScan) {
                err = 17;                       // 配置关闭（BuildScan=0）
            } else if (!pOwner) {
                err = 8;                        // 找不到房
            } else if (!BuildStart(pOwner, p1, s.req_lo, s.req_hi, &preState, &preReason)) {
                err = (p1 && BuildFindIndex(p1) < 0) ? 19 : 18;   // 类型不在目录 / 扫描启动失败
            }
            long const status = StatusFromErr(err);
            SlotSetResult(s, status, frame, (err == 0) ? preState : kPre_None,
                          (err == 0) ? preReason : 0);
            if (err == 0) {
                // 查询类命令：error 文本换成"答案"（比 "accepted" 有用得多）
                if (p1) {
                    SlotSetType(s, FindTypeByHash(p1));
                    if (preReason)
                        _snprintf_s(s.error, sizeof(s.error), _TRUNCATE, "%s: %s",
                                    BuildStateText(preState), BuildReasonText(preReason));
                    else
                        _snprintf_s(s.error, sizeof(s.error), _TRUNCATE, "%s", BuildStateText(preState));
                } else {
                    _snprintf_s(s.error, sizeof(s.error), _TRUNCATE,
                                "full table scan started (%ld types; see obs build segment)",
                                g_build.total);
                }
            }
            g_ctrl->last_status = status;
            g_ctrl->cmd_err = (status < 0) ? status : 0;
            g_ctrl->last_fault = s.fault;
            IdemRecord(s.req_lo, s.req_hi, status, frame, s.fault, s.pre_state, s.pre_reason);
            return true;
        }
        // 无执行者实体的命令（produce）：先处理，避免被实体查找拦下
        if (opcode == 5) {
            TechnoTypeClass* pType = FindTypeByHash(p1);
            HouseClass* pOwner = (p2 >= 0 && p2 < HouseClass::Array.Count)
                                     ? HouseClass::Array.GetItem((int)p2)
                                     : HouseClass::CurrentPlayer;
            long preState = kPre_None, preReason = 0;
            if (!pType) {
                err = 7;                    // 类型不存在
            } else if (!pOwner) {
                err = 8;                    // 找不到房
            } else {
                // v4（R4）：执行前先问一次引擎自己的谓词 HouseClass::CanBuild(0x4F7870)，
                // 答案留在 pre_state：排产若仍被拒，fault 会被判成 4（训练侧的合法性模型没算准）。
                SlotSetType(s, pType);
                if (g_producePrecheck) {
                    preState = (long)pOwner->CanBuild(pType, false, true);
                    preReason = (preState == kPre_Yes) ? kBuildReason_None
                                                       : BuildReasonOf(pOwner, pType, (int)preState);
                }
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
                        // 关键：必须用引擎自己的分配器（0x7C8E17 = operator new 包装；原版在 0x45036C 就是
                        // push 0x74 + call 0x7C8E17，0x74 = sizeof(FactoryClass) = 116），再调构造 0x4C98B0。
                        // 用 GameCreate（GameAllocator 那套堆）实测会被引擎当异物销毁：
                        // 日志 factories: array=1 -> 0，随后弹 internal error（干净实例复现 2 次）。
                        void* const mem = reinterpret_cast<void*(__cdecl*)(size_t)>(0x7C8E17u)(0x74u);
                        LogFmt("produce: B engine-alloc 0x74 -> %08X", (unsigned)(uintptr_t)mem);
                        FlushLog();
                        if (mem) {
                            pFactory = reinterpret_cast<FactoryClass*>(mem);
                            reinterpret_cast<void(__thiscall*)(void*)>(0x4C98B0u)(pFactory);
                            // 关键（2026-10-18 定位）：构造本身**不**把对象登记进 FactoryClass::Array（0x4C98B0 反汇编
                            // 里没有 add 逻辑），引擎的生产管理只认 Array 里的工厂；不在 Array 里的会被当孤儿回收
                            // （日志实证 factories: array=1 -> 0，随后崩）。这里补登记（幂等）。
                            if (FactoryClass::Array.FindItemIndex(pFactory) < 0) {
                                bool const inArr = FactoryClass::Array.AddItem(pFactory);
                                LogFmt("produce: B2 registered into FactoryClass::Array -> %d (count=%d)",
                                       inArr ? 1 : 0, FactoryClass::Array.Count);
                                FlushLog();
                            }
                        }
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
                        // shouldQueue 必须为 false：原版 AI 路径实测是 `push ebx`（ebx=0），见
                        // docs/architecture.md:250-258 的反汇编（00450395 push ebx = shouldQueue=false）。
                        // 传 true 会让引擎只排队不启动（实测：status=1 但 money 不扣、progress 恒 0）。
                        bool const ok = pFactory->DemandProduction(pType, pOwner, false);
                        LogFmt("produce: F DemandProduction(queue) -> %d (progress=%d q=%d obj=%08X susp=%d)",
                               ok ? 1 : 0, pFactory->GetProgress(), pFactory->QueuedObjects.Count,
                               (unsigned)(uintptr_t)pFactory->Object, (int)pFactory->IsSuspended);
                        FlushLog();
                        if (ok && g_produceStep >= 2) {
                            // 侧栏点击路径同样会做这两步：登记主工厂 + 通知该房更新队列。
                            // 先把生产建筑登记进 FactoryPlants（幂等）：这个数组由「建筑正常完工」填，我们不经过那条路。
                            if (pOwner->FactoryPlants.FindItemIndex(pBld) < 0) {
                                bool const added = pOwner->FactoryPlants.AddItem(pBld);
                                LogFmt("produce: F1 registered plant %s -> %d (count=%d cap=%d)",
                                       pBld->Type ? pBld->Type->Name : "?", added ? 1 : 0,
                                       pOwner->FactoryPlants.Count, pOwner->FactoryPlants.Capacity);
                                FlushLog();
                            }
                            pOwner->SetPrimaryFactory(pFactory, pType->WhatAmI(), pType->Naval, BuildCat::DontCare);
                            pOwner->Update_FactoriesQueues(pType->WhatAmI(), pType->Naval, BuildCat::DontCare);
                            LogFmt("produce: F2 primary+queues updated (plants=%d)", pOwner->FactoryPlants.Count);
                            FlushLog();
                        }
                        if (!ok) {
                            err = 10;       // 排产被拒（资金/前置/上限）
                        } else if (g_produceStep == 4) {
                            // ProduceStep=4：**手动驱动**生产计时器，不碰 Unsuspend，也不依赖引擎 FactoryClass::AI。
                            // 依据（反汇编 + YRpp）：
                            //   FactoryClass+0x24 是 Production.Value（StageClass），硬编码走满 54 步算完工；
                            //   StageClass::Update() 只在 Rate != 0 且 Timer 到期时推进 Value；
                            //   0x4C98B0 ctor 把 +0x34(Rate)/+0x38(Step) 都清 0（mov [esi+0x34], ebx / [esi+0x38], ebx），
                            //   Rate 本该由 DemandProduction 按 GetBuildTimeFrames() 设——实测没设上，所以 progress 恒 0。
                            // 这里直接把 Rate 设成整条建造时间（54 步 = 每帧 1 步），Step=1，并 Start 计时器。
                            int const frames = pFactory->GetBuildTimeFrames();
                            int const rate = (frames > 0) ? (frames / 54) : 1;
                            pFactory->Production.Rate = (rate > 0) ? rate : 1;
                            pFactory->Production.Step = 1;
                            pFactory->Production.Timer.Start(pFactory->Production.Rate);
                            LogFmt("produce: F3 manual drive rate=%d step=%d frames=%d value=%d",
                                   pFactory->Production.Rate, pFactory->Production.Step, frames,
                                   pFactory->Production.Value);
                            FlushLog();
                        } else if (g_produceStep >= 3) {
                            // Unsuspend 前诊断：它内部会调 Object 的虚函数（0x6F47A0 里 [eax+0x88] 取类型），
                            // 若 Object 不是有效 Techno 实例就会崩。把关键事实先记下来。
                            {
                                TechnoClass* const pObj = pFactory->Object;
                                bool inArray = false;
                                if (pObj) {
                                    for (auto const& pT : TechnoClass::Array) {
                                        if (pT == pObj) { inArray = true; break; }
                                    }
                                }
                                LogFmt("produce: G0 obj=%08X inTechnoArray=%d type=%08X owner=%08X susp=%d",
                                       (unsigned)(uintptr_t)pObj, inArray ? 1 : 0,
                                       pObj ? (unsigned)(uintptr_t)pObj->GetType() : 0u,
                                       pObj ? (unsigned)(uintptr_t)pObj->Owner : 0u,
                                       (int)pFactory->IsSuspended);
                                FlushLog();
                            }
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
            SlotSetResult(s, status, frame, preState, preReason);
            g_ctrl->last_status = status;
            g_ctrl->cmd_err = (status < 0) ? status : 0;
            g_ctrl->last_fault = s.fault;
            IdemRecord(s.req_lo, s.req_hi, status, frame, s.fault, s.pre_state, s.pre_reason);
            return true;
        }
        // 无执行者实体的命令（place）：把已生产完成、等待落地的建筑放到地图上
        // entity_id = 房号（-1 = 本机玩家），p1/p2 = 目标格坐标（失败时在附近环形搜索）
        // beginprod2（opcode 14）：**无鼠标操作的原生生产**（照 NEKO 的 by-type 语义）。
        // 为什么不是之前的 opcode 11：只设 HouseClass::Producing*TypeIndex 实测不产任何东西。
        // 引擎真正的路径是：
        //   HouseClass::Primary_ForBuildings/Vehicles/Infantry/Aircraft 指向一个 FactoryClass，
        //   BuildingClass::AI_Factory（0x450319 附近）按 Type->Factory 分派，
        //   FactoryClass 自己用 Production.Rate/Step 推进，IsDone 后由引擎释放产物。
        // 所以这里：找生产建筑 -> 取/建它的 FactoryClass -> DemandProduction -> StartProduction
        //           -> 挂到 Primary_For* 和对应侧栏 cameo 的 CurrentFactory 上。
        // 参数：p1 = 类型 hash；p2 = 房号（-1 = 本机玩家）。
        if (opcode == 14) {
            LogFmt("beginprod2: ENTER p1=%08X p2=%ld", (unsigned)p1, p2);
            FlushLog();
            TechnoTypeClass* pType = FindTypeByHash(p1);
            HouseClass* pOwner = (p2 >= 0 && p2 < HouseClass::Array.Count)
                                     ? HouseClass::Array.GetItem((int)p2)
                                     : HouseClass::CurrentPlayer;
            if (!pType) {
                err = 7;
            } else if (!pOwner) {
                err = 8;
            } else {
                AbstractType const abs = pType->WhatAmI();
                FactoryClass** ppPrimary = nullptr;
                char const* what = "?";
                // 建筑和防御是两条独立的生产线（HouseClass::Primary_ForBuildings /
                // Primary_ForDefenses）。防御类型由 BuildingTypeClass::BuildCat == Combat 标识，
                // 对应引擎的 BuildCat::Combat；不能把防御塞进建筑工厂，否则只会 accepted 不产出。
                bool isDefense = false;
                BuildCat buildCat = BuildCat::DontCare;
                if (abs == AbstractType::BuildingType) {
                    isDefense = (static_cast<BuildingTypeClass*>(pType)->BuildCat == BuildCat::Combat);
                    if (isDefense)
                        buildCat = BuildCat::Combat;
                }
                switch (abs) {
                case AbstractType::BuildingType:
                    ppPrimary = isDefense ? &pOwner->Primary_ForDefenses : &pOwner->Primary_ForBuildings;
                    what = isDefense ? "defense" : "building";
                    break;
                case AbstractType::InfantryType:
                    ppPrimary = &pOwner->Primary_ForInfantry; what = "infantry"; break;
                case AbstractType::UnitType:
                    ppPrimary = &pOwner->Primary_ForVehicles; what = "vehicle"; break;
                case AbstractType::AircraftType:
                    ppPrimary = &pOwner->Primary_ForAircraft; what = "aircraft"; break;
                default: break;
                }
                if (!ppPrimary) {
                    err = 5;
                } else {
                    LogFmt("beginprod2: step=canbuild");
                    FlushLog();
                    TechnoTypeClass* const ptc = pType;
                    CanBuildResult const cbr = pOwner->CanBuild(ptc, false, true);
                    // 只有 Buildable 才允许；TemporarilyUnbuildable 也拒绝（无钱/断电/上限等）。
                    // 这里不是侧栏，引擎不会替我们兜底，必须显式拦截，否则模型可以绕过科技。
                    bool const canBuild = (cbr == CanBuildResult::Buildable);
                    LogFmt("beginprod2: type=%s kind=%s canBuild=%d raw=%d primary=%08X",
                           ptc->ID, what, (int)canBuild, (int)cbr, (unsigned)(uintptr_t)*ppPrimary);
                    // 找该类型对应的生产建筑（引擎自己的谓词）
                    BuildingClass* pBld = canBuild ? ptc->FindFactory(false, true, false, pOwner) : nullptr;
                    if (!canBuild) {
                        LogFmt("beginprod2: rejected by CanBuild result=%d for %s", (int)cbr, ptc->ID);
                        err = 24;              // production request rejected (prerequisites/tech)
                    } else if (!pBld) {
                        // 注意：这里必须**先判空再解引用**。之前把 pBld->Type 写在日志里，
                        // pBld 为空时直接崩（实测：日志停在 step=canbuild，进程无输出地挂掉）。
                        LogFmt("beginprod2: FindFactory -> NULL (no factory building for %s)", ptc->ID);
                        err = 23;              // no factory building for this type
                    } else {
                        LogFmt("beginprod2: FindFactory -> %08X type=%s bldFactory=%08X",
                               (unsigned)(uintptr_t)pBld, pBld->Type ? pBld->Type->ID : "?",
                               (unsigned)(uintptr_t)pBld->Factory);
                        FactoryClass* pF = *ppPrimary;
                        if (!pF) {
                            pF = pOwner->GetPrimaryFactory(abs, false, buildCat);
                            LogFmt("beginprod2: GetPrimaryFactory(%s) -> %08X", what, (unsigned)(uintptr_t)pF);
                        }
                        // 实测：HouseClass::Primary_For* 与 GetPrimaryFactory 都是空，
                        // 引擎真正保存工厂的地方是**侧栏 cameo 的 BuildType::CurrentFactory**。
                        // 所以这里把侧栏里匹配该类型的 cameo 找出来，优先用它的 CurrentFactory。
                        {
                            SidebarClass* const pSb = &SidebarClass::Instance;
                            for (int t = 0; t < 4 && !pF; ++t) {
                                StripClass& stc = pSb->Tabs[t];
                                int const n = (stc.CameoCount > 0 && stc.CameoCount <= 75) ? stc.CameoCount : 0;
                                for (int ci = 0; ci < n; ++ci) {
                                    BuildType& bt = stc.Cameos[ci];
                                    if (!bt.CurrentFactory)
                                        continue;
                                    TechnoTypeClass* const btt = bt.CurrentFactory->Object
                                        ? dynamic_cast<TechnoTypeClass*>(bt.CurrentFactory->Object->GetType()) : nullptr;
                                    LogFmt("beginprod2: cameo t%d c%d abs=%d idx=%d factory=%08X objType=%s",
                                           t, ci, (int)bt.ItemType, bt.ItemIndex,
                                           (unsigned)(uintptr_t)bt.CurrentFactory,
                                           btt ? btt->ID : "?");
                                    (void)btt;
                                }
                            }
                        }
                        if (!pF) {
                            // 引擎的 Primary_For* 与 GetPrimaryFactory 都是空（实测），
                            // 说明这个房的工厂从没被建过（我们的建筑是 place 落地的，没走完工流程）。
                            // 照 produce 里验证过的做法：用引擎自己的分配器 + 构造函数建一个，
                            // 再挂到 building->Factory / FactoryPlants / Primary 上，让引擎自己驱动。
                            void* const mem = reinterpret_cast<void*(__cdecl*)(size_t)>(0x7C8E17u)(0x74u);
                            LogFmt("beginprod2: engine-alloc 0x74 -> %08X", (unsigned)(uintptr_t)mem);
                            if (mem) {
                                pF = reinterpret_cast<FactoryClass*>(mem);
                                // 关键修正（本轮反汇编定位）：正确的 FactoryClass 构造函数是 **0x65B1E0**，
                                // 不是之前一直误用的 0x4C98B0。证据：0x4691B3 那段引擎自己的工厂创建序列
                                //   push 0x74 / call 0x7C8E17 / mov ecx,eax / call 0x65B1E0
                                // 而 0x65B1E0 内部 `mov [esi+0x24], eax`(Production.Value=0) 与 YRpp 的
                                // StageClass 起点 +0x24 完全吻合。
                                // 注意：0x65B1E0 是真正的 FactoryClass 构造，但它之后还需要 0x65B4C0 等后续初始化，
                                // 只调构造会**崩溃**（已实测：进程直接消失、日志无输出）。
                                // 先回退到可用的 0x4C98B0（不崩、但不被引擎接管），
                                // 下一步改为直接调用侧栏的完整函数 0x4690B0。
                                reinterpret_cast<void(__thiscall*)(void*)>(0x4C98B0u)(pF);
                                if (FactoryClass::Array.FindItemIndex(pF) < 0) {
                                    FactoryClass::Array.AddItem(pF);
                                }
                                pF->Owner = pOwner;
                                LogFmt("beginprod2: created factory %08X (array=%d)",
                                       (unsigned)(uintptr_t)pF, FactoryClass::Array.Count);
                            }
                        }
                        if (!pF) {
                            err = 23;
                        } else {
                            // 关键（本机实测 0x450319）：引擎的 BuildingClass::AI_Factory 用
                            //   [esi+0x520] = BuildingClass::Factory 拿到工厂，再自己驱动。
                            // 我们之前 DemandProduction 后进度恒 0，就是因为**工厂没挂到建筑上**。
                            // 所以这里补三件事：挂到 building->Factory、登记 FactoryPlants、设 Primary。
                            // 关键（本轮探测实测）：引擎给每座建筑都调用 SetFactory(this, factory, flag)，
                            // 参数形态来自 hook 记录：this=BuildingClass*, a1=FactoryClass*(同型共享), a2=常量标志。
                            // 而我们的建筑是 place 落地的、从未走这条路径 => Factory 恒为 0。
                            // 所以直接调引擎自己的 SetFactory(0x43B740)，让它把工厂正确挂上
                            // （连同 C4Timer / FactoryRetryTimer 一起初始化，避免我们手工置字段漏项）。
                            // 【已放弃】调用引擎 SetFactory(0x43B740) 给它挂工厂：
                            //   探测到引擎确实对每座建筑调用它（40 次、a1 同型共享、a2 恒为某个对象地址），
                            //   但**我们主动调用会让主循环卡死**（两次实测：帧计数停住、命令不再被消费，
                            //   a2 传抓到的值或传 NULL 都一样）。它内部还调 0x6F2B40 做链表重算，
                            //   依赖我们没有建立的上下文。撤回，改回直接赋值（安全，不崩）。
                            // 防御工厂不能覆盖建造厂原有的建筑工厂指针；引擎/place 通过
                            // Primary_ForDefenses 与 FactoryClass::Array 找到它，手工完工流程也一样。
                            if (!isDefense || !pBld->Factory)
                                pBld->Factory = pF;
                            if (pOwner->FactoryPlants.FindItemIndex(pBld) < 0) {
                                pOwner->FactoryPlants.AddItem(pBld);
                            }
                            pOwner->SetPrimaryFactory(pF, abs, false, buildCat);
                            LogFmt("beginprod2: linked bld->Factory=%08X primary=%s plants=%d",
                                   (unsigned)(uintptr_t)pBld->Factory, what, pOwner->FactoryPlants.Count);
                            bool const dp = pF->DemandProduction(ptc, pOwner, false);
                            LogFmt("beginprod2: DemandProduction -> %d obj=%08X prog=%d susp=%d rate=%d step=%d",
                                   (int)dp, (unsigned)(uintptr_t)pF->Object,
                                   pF->GetProgress(), (int)pF->IsSuspended,
                                   (int)pF->Production.Rate, (int)pF->Production.Step);
                            // 根因（本轮实测）：DemandProduction 成功后 **rate=0**，
                            // 而 StageClass::Update() 只在 Rate != 0 时推进 Value —— 所以 prog 恒 0。
                            // 用引擎自己的 GetBuildTimeFrames() 算：54 步走完，每步 rate 帧。
                            // （用户手动点击时实测每 9 帧 +1，与此口径一致。）
                            if (pF->Production.Rate <= 0) {
                                int frames = pF->GetBuildTimeFrames();
                                if (frames <= 0) frames = 54 * 9;
                                // 口径（用户手动点击实录）：54 步、每步 9 帧 => Rate = 帧/步。
                                // GetBuildTimeFrames 若返回的是**总帧数**，Rate = 总帧/54；
                                // 若它本身已经是“每步帧数”，则直接用它。这里按总帧数处理，并夹到合理区间。
                                int rate = frames / 54;
                                if (rate < 1) rate = frames > 54 ? 1 : frames;
                                if (rate < 1) rate = 9;
                                pF->Production.Rate = rate;
                                pF->Production.Step = 1;
                                pF->Production.Timer.Start(rate);
                                LogFmt("beginprod2: rate fixed frames=%d -> rate=%d step=1", frames, rate);
                            }
                            pF->IsSuspended = false;
                            // 引擎的 FactoryClass::CompletedProduction @0x4CA1A0 判据（反汇编）：
                            //   [ecx+0x58] (Object) != 0  且  [ecx+0x24] (Production.Value) == 0x36(54)
                            // 满足就走完整竣工流程（释放产物、回收工厂、建筑落地）。
                            // 所以这里直接把 Value 推到 54，再调它 —— 不依赖计时器/引擎 AI 是否调用 Update。
                            // 实测：直接 CompletedProduction 会把对象**销毁**（house buildings 仍是 1、unplaced=0），
                            // 因为建筑需要「先进入待放置状态」才能竣工。所以这里**不**调 CompletedProduction，
                            // 改成只把进度设到 54 并保持 IsSuspended=1（= 完工待放置），
                            // 让已有的 place（opcode 6）去扫描 FactoryClass::Array 里的 limbo 建筑并落地。
                            // 建筑不能把 Value 推到 54：引擎的生产管理会把"已完成"的 limbo 对象
                            // 回收掉，导致紧随其后的 place 找不到对象（-26）。保留在未完成状态，
                            // 只标记 limbo/suspended，让 place 扫描并落地；单位仍可立即完成。
                            bool const isBuildingObj = (pF->Object->WhatAmI() == AbstractType::Building);
                            pF->Production.Value = isBuildingObj ? 0 : 0x36;
                            pF->IsSuspended = true;
                            pF->Object->InLimbo = true;
                            LogFmt("beginprod2: ready-for-place Value=%d susp=1 obj=%08X building=%d",
                                   pF->Production.Value, (unsigned)(uintptr_t)pF->Object, isBuildingObj ? 1 : 0);
                            // 注意：**不调用** CompletedProduction —— 实测它会把对象销毁
                            // （house buildings 仍 1、unplaced=0），因为建筑还没进入待放置状态。
                            // 保持 FactoryClass::Object + susp=1 + InLimbo=1，交给 place（opcode 6）落地。
                            // 竣工后确认对象去哪了：房建筑表里几座、有没有未落地的。
                            {
                                int total = 0, unplaced = 0;
                                for (auto const& pB2 : pOwner->Buildings) {
                                    if (!pB2 || !pB2->Type) continue;
                                    ++total;
                                    bool const placedOnMap = pB2->ActuallyPlacedOnMap;
                                    if (!placedOnMap) {
                                        ++unplaced;
                                        LogFmt("beginprod2:   limbo id=%d %s limbo=%d placed=%d",
                                               (int)(uintptr_t)pB2, pB2->Type->ID,
                                               (int)pB2->InLimbo, (int)placedOnMap);
                                    }
                                }
                                LogFmt("beginprod2: house buildings total=%d unplaced=%d", total, unplaced);
                            }
                            *ppPrimary = pF;
                            if (dp) {
                                SlotSetType(s, ptc);
                                err = 0;
                            } else {
                                err = 23;
                            }
                        }
                    }
                }
            }
            FlushLog();
            SlotSetResult(s, err == 0 ? 1 : -err, frame);
            IdemRecord(s.req_lo, s.req_hi, s.status, frame, s.fault, s.pre_state, s.pre_reason);
            return true;
        }

        // sidebarprobe（opcode 26）：诊断侧栏“等待”用的只读探针。
        // 返回：p1=本机工厂数，p2=其中 IsSuspended 数，type_hash=有 Object 的工厂数，
        //       req_lo=Production.Value>0 的工厂数，req_hi=侧栏 Progress>0 的 cameo 数。
        // 不改变任何游戏状态，仅供定位“等待”绘制来源。
        if (opcode == 26) {
            long total = 0, susp = 0, withObj = 0, progressing = 0;
            HouseClass* const me = HouseClass::CurrentPlayer;
            if (me) {
                for (auto const& pF : FactoryClass::Array) {
                    if (!pF || pF->Owner != me)
                        continue;
                    ++total;
                    if (pF->Object) ++withObj;
                    if (pF->IsSuspended) ++susp;
                    if (pF->Production.Value > 0) ++progressing;
                }
            }
            long cameoProgress = 0, cameoFactory = 0, cameoTotal = 0;
            SidebarClass* const pSb = &SidebarClass::Instance;
            for (int t = 0; t < 4; ++t) {
                StripClass& stc = pSb->Tabs[t];
                int const cc = (stc.CameoCount > 0 && stc.CameoCount <= 75) ? stc.CameoCount : 0;
                cameoTotal += cc;
                for (int ci = 0; ci < cc; ++ci) {
                    BuildType& bt = stc.Cameos[ci];
                    if (bt.Progress.Value > 0) ++cameoProgress;
                    if (bt.CurrentFactory) ++cameoFactory;
                }
            }
            s.p1 = total;
            s.p2 = susp;
            s.type_hash = withObj;
            s.req_lo = progressing;
            s.req_hi = cameoProgress;
            // 额外诊断：队列/速率/步长（只对第一个本机工厂；通常建筑线只有一个）。
            long qn = 0, rate = 0, step = 0, fval = 0;
            unsigned dbgF = 0, dbgObj = 0;
            if (me) {
                for (auto const& pF : FactoryClass::Array) {
                    if (pF && pF->Owner == me) {
                        qn = pF->QueuedObjects.Count;
                        rate = pF->Production.Rate;
                        step = pF->Production.Step;
                        fval = pF->Production.Value;
                        dbgF = (unsigned)(uintptr_t)pF;
                        dbgObj = (unsigned)(uintptr_t)pF->Object;
                        break;
                    }
                }
            }
            s.type_ini_id = qn;
            s.pre_state = rate;
            s.pre_reason = step;
            int const qtab = (p2 >= 0 && p2 < 4) ? (int)p2 : 0;
            int const qci = (p1 >= 0 && p1 < 75) ? (int)p1 : 0;
            StripClass& qstc = pSb->Tabs[qtab];
            BuildType* pb = (qci < qstc.CameoCount) ? &qstc.Cameos[qci] : nullptr;
            unsigned cf = pb ? (unsigned)(uintptr_t)pb->CurrentFactory : 0;
            long cv = pb ? pb->Progress.Value : -1;
            long cr = pb ? pb->Progress.Rate : -1;
            long cty = pb ? (long)pb->ItemType : -1;
            long cix = pb ? (long)pb->ItemIndex : -1;
            char dbg[64]{};
            _snprintf_s(dbg, sizeof(dbg), _TRUNCATE, "t=%d i=%d cf=%08X cv=%ld cr=%ld ty=%ld ix=%ld",
                        qtab, qci, cf, cv, cr, cty, cix);
            lstrcpynA(s.type_id, dbg, (int)sizeof(s.type_id));
            char dbg2[24]{};
            _snprintf_s(dbg2, sizeof(dbg2), _TRUNCATE, "cc=%d d=%ld", (int)qstc.CameoCount, g_drawCalls);
            lstrcpynA(s.type_ini_name, dbg2, (int)sizeof(s.type_ini_name));
            LogFmt("sidebarprobe: factories=%ld susp=%ld obj=%ld prog=%ld cameos=%ld cprog=%ld cfac=%ld",
                   total, susp, withObj, progressing, cameoTotal, cameoProgress, cameoFactory);
            SlotSetResult(s, 1, frame);
            IdemRecord(s.req_lo, s.req_hi, s.status, frame, s.fault, s.pre_state, s.pre_reason);
            return true;
        }

        // arescameo（opcode 27）：只读诊断，报告是否找到 Ares 的 TabCameos 向量。
        if (opcode == 27) {
            unsigned addr = 0;
            int counts[4] = {0, 0, 0, 0};
            int i1 = -1, t1 = -1, v1 = -1;
            unsigned cf1 = 0;
            int const found = AresCameoReport(&addr, counts, &i1, &t1, &v1, &cf1);
            s.p1 = found;
            s.p2 = counts[0];
            char dbg[64]{};
            if (found) {
                _snprintf_s(dbg, sizeof(dbg), _TRUNCATE, "ares=%08X c=%d,%d,%d,%d",
                            addr, counts[0], counts[1], counts[2], counts[3]);
            } else {
                _snprintf_s(dbg, sizeof(dbg), _TRUNCATE, "ares=not found");
            }
            lstrcpynA(s.type_id, dbg, (int)sizeof(s.type_id));
            char dbg2[24]{};
            _snprintf_s(dbg2, sizeof(dbg2), _TRUNCATE, "i=%d t=%d v=%d cf=%08X", i1, t1, v1, cf1);
            lstrcpynA(s.type_ini_name, dbg2, (int)sizeof(s.type_ini_name));
            SlotSetResult(s, 1, frame);
            IdemRecord(s.req_lo, s.req_hi, s.status, frame, s.fault, s.pre_state, s.pre_reason);
            return true;
        }

        // beginprod3（opcode 24）：直接调用引擎的 HouseClass::BeginProduction(0x4FA350)。
        // 这是原版侧栏点击最终会进入的生产入口：由引擎自己选工厂、扣钱、计时、排队。
        // 参数形态来自函数入口反汇编：
        //   ecx = HouseClass*, 4 个栈参数 (ret 0x10)
        //   a1 = AbstractType (6=Building, 7=BuildingType)
        //   a2 = 类型索引（TechnoTypeClass::GetArrayIndex）
        //   a3 = 防御线或海军标志（由该类型对应的原生工厂线路决定）
        //   a4 = 来自队首的内部开工标志；外部下单传 0，忙碌的单位线才能追加等待队列。
        // 桥接 entity_id=1 要求仅追加；若工厂状态在观测后变化，不能因此启动或恢复生产。
        // 与 beginprod2 的区别：不创建 FactoryClass、不手工 DemandProduction、不推进度。
        if (opcode == 24) {
            TechnoTypeClass* const pType = FindTypeByHash(p1);
            HouseClass* const pOwner = (p2 >= 0 && p2 < HouseClass::Array.Count)
                                           ? HouseClass::Array.GetItem((int)p2)
                                           : HouseClass::CurrentPlayer;
            LogFmt("beginprod3: ENTER p1=%08X p2=%ld type=%s house=%08X",
                   (unsigned)p1, p2, pType ? pType->ID : "?", (unsigned)(uintptr_t)pOwner);
            if (!pType) {
                err = 7;
            } else if (!pOwner) {
                err = 8;
            } else if (pOwner->CanBuild(pType, false, true) != CanBuildResult::Buildable) {
                // 引擎的 BeginProduction 本身不拦科技/前置；必须在入口前用 CanBuild 拦一次。
                // 否则会直接造出无 Battle Lab 的 Chronosphere/Tech Center（已实测）。
                LogFmt("beginprod3: rejected by CanBuild for %s (result=%d)",
                       pType->ID, (int)pOwner->CanBuild(pType, false, true));
                err = 24;
            } else if (RequiresAircraftOrderDock(pType) && FreeAircraftOrderDocks(*pOwner) <= 0) {
                LogFmt("beginprod3: rejected by native aircraft dock capacity for %s", pType->ID);
                err = 24;
            } else {
                // 通用：BuildingType / UnitType / InfantryType / AircraftType 都走同一个
                // HouseClass::BeginProduction 入口；absType 直接用 WhatAmI()。
                AbstractType const abs = pType->WhatAmI();
                if (abs != AbstractType::BuildingType && abs != AbstractType::UnitType &&
                    abs != AbstractType::InfantryType && abs != AbstractType::AircraftType) {
                    err = 5;
                } else {
                    auto const lane = ProductionLaneOf(pType);
                    bool const secondaryLane = lane == ProductionLane::Defense || lane == ProductionLane::Shipyard;
                    bool const appendOnly = entId == 1;
                    auto const* factoryBefore = UnitProductionFactory(*pOwner, lane);
                    auto const* activeBefore = factoryBefore ? factoryBefore->Object : nullptr;
                    int const queuedBefore = factoryBefore ? factoryBefore->QueuedObjects.Count : 0;
                    auto const factoryId = factoryBefore ? factoryBefore->UniqueID : 0;
                    bool const canAppend = activeBefore && activeBefore->Owner == pOwner
                        && ProductionLaneOf(static_cast<TechnoTypeClass const*>(activeBefore->GetType())) == lane
                        && !factoryBefore->IsSuspended && !factoryBefore->OnHold
                        && queuedBefore >= 0 && queuedBefore < UnitProductionQueueCapacity();
                    int const idx = pType->GetArrayIndex();
                    typedef int(__thiscall* BeginProductionFn)(HouseClass*, int, int, int, int);
                    BeginProductionFn const fn = reinterpret_cast<BeginProductionFn>(0x4FA350u);
                    int const r = appendOnly && !canAppend ? 3 : fn(pOwner, (int)abs, idx, secondaryLane ? 1 : 0, 0);
                    auto const* factoryAfter = UnitProductionFactory(*pOwner, lane);
                    if (r == 0 && activeBefore && factoryAfter && factoryAfter == factoryBefore
                        && factoryAfter->UniqueID == factoryId && factoryAfter->Object == activeBefore
                        && factoryAfter->QueuedObjects.Count == queuedBefore + 1
                        && factoryAfter->QueuedObjects.GetItem(queuedBefore) == pType) {
                        postState = kPost_ProductionQueued;
                    }
                    LogFmt("beginprod3: type=%s abs=%d idx=%d lane=%ld append_only=%d -> ret=%d queued=%d->%d post=%ld",
                           pType->ID, (int)abs, idx, static_cast<long>(lane), appendOnly ? 1 : 0, r, queuedBefore,
                           factoryAfter ? factoryAfter->QueuedObjects.Count : 0, postState);
                    if (r != 0 && abs == AbstractType::BuildingType) {
                        auto const* factory = lane == ProductionLane::Defense ? pOwner->Primary_ForDefenses : pOwner->Primary_ForBuildings;
                        if (factory)
                            LogFmt("beginprod3: rejected frame=%ld factory=%08X object=%08X queued=%d value=%d rate=%d suspended=%d",
                                   frame, (unsigned)(uintptr_t)factory, (unsigned)(uintptr_t)factory->Object,
                                   factory->QueuedObjects.Count, factory->Production.Value,
                                   factory->Production.Rate, (int)factory->IsSuspended);
                    }
                    err = r != 0 || (appendOnly && postState != kPost_ProductionQueued) ? 25 : 0;
                }
            }
            FlushLog();
            SlotSetResult(s, err == 0 ? 1 : -err, frame, kPre_None, 0, postState);
            IdemRecord(s.req_lo, s.req_hi, s.status, frame, s.fault, s.pre_state, s.pre_reason, s.post_state);
            return true;
        }


        // cameodump（opcode 15）：dump 侧栏 cameo 的 SelectClass 对象与虚表，
        // 目的是找到「被点击」那个虚函数槽位 —— 找到后就能直接调用它，
        // 完全不需要鼠标（这是本轮目标：建筑/单位操作去鼠标化）。
        if (opcode == 15) {
            ShadowCameoResetIfNewMatch();
            int n = 0;
            if (g_shadowCameoCount > 0) {
                // MO/Ares 正解：shadow map 完全不依赖 BuildType 布局。
                for (int i = 0; i < g_shadowCameoCount; ++i) {
                    ShadowCameo const& e = g_shadowCameos[i];
                    TechnoTypeClass* const pT = reinterpret_cast<TechnoTypeClass*>(
                        TechnoTypeFromCameo((AbstractType)e.absType, e.itemIndex));
                    LogFmt("cameo[%d] tab=%d idx=%d abs=%d itemIdx=%d type=%s self=%08X",
                           n, e.tab, e.cameo, e.absType, e.itemIndex,
                           pT ? pT->ID : "?", (unsigned)(uintptr_t)(
                               reinterpret_cast<char*>(SidebarStripForTab(e.tab)) + 0x58 + e.cameo * 0x34));
                    ++n;
                }
            } else {
                // 保底：旧 YR 路径（MO 上通常读不到字段，但至少能看出结构）。
                SidebarClass* const pSb = &SidebarClass::Instance;
                for (int t = 0; t < 4; ++t) {
                    StripClass& stc = pSb->Tabs[t];
                    int const cc = (stc.CameoCount > 0 && stc.CameoCount <= 75) ? stc.CameoCount : 0;
                    for (int ci = 0; ci < cc; ++ci) {
                        BuildType& bt = stc.Cameos[ci];
                        LogFmt("cameo[%d] tab=%d idx=%d abs=%d itemIdx=%d factory=%08X self=%08X",
                               n, t, ci, (int)bt.ItemType, bt.ItemIndex,
                               (unsigned)(uintptr_t)bt.CurrentFactory, (unsigned)(uintptr_t)&bt);
                        ++n;
                    }
                }
            }
            LogFmt("cameo: total=%d (sidebar tabs=%d,%d,%d,%d, shadow=%d)", n,
                   SidebarCameoCountForTab(0), SidebarCameoCountForTab(1),
                   SidebarCameoCountForTab(2), SidebarCameoCountForTab(3),
                   g_shadowCameoCount);
            // 同时 dump SelectClass 数组里的 202 号按钮（每个 cameo 一个），含虚表指针
            SelectClass* const pSel = SelectClass::Array();
            int seen = 0;
            for (int i = 0; i < 4 * 75 && seen < 12; ++i) {
                SelectClass& sc = pSel[i];
                if (sc.ID != SelectClass::ButtonID)
                    continue;
                ++seen;
                LogFmt("selc[%d] self=%08X vt=%08X ID=%d strip=%08X idx=%d X=%d Y=%d W=%d H=%d",
                       i, (unsigned)(uintptr_t)&sc, (unsigned)(uintptr_t)sc.VTable,
                       (int)sc.ID, (unsigned)(uintptr_t)sc.Strip, sc.Index,
                       sc.X, sc.Y, sc.Width, sc.Height);
            }
            LogFmt("selc: total scanned, 202-buttons=%d", seen);
            FlushLog();
            SlotSetResult(s, 1, frame);
            IdemRecord(s.req_lo, s.req_hi, s.status, frame, s.fault, s.pre_state, s.pre_reason);
            return true;
        }
        // repaint（opcode 13）：强制侧栏重绘 + 补齐 cameo 按钮。
        // 背景：截图显示侧栏 cameo 格子是**空的**（数据里有 cameo，画面上没有）。
        // 原因很可能是我们的建筑/MCV 是通过桥强制完成部署的，没走引擎自己的
        // SidebarNeedsRepaint 路径，所以 StripClass::AddButtons 没被调用过。
        if (opcode == 13) {
            SidebarClass* const pSb = &SidebarClass::Instance;
            LogFmt("repaint: before counts=[%d,%d,%d,%d] active=%d",
                   pSb->Tabs[0].CameoCount, pSb->Tabs[1].CameoCount,
                   pSb->Tabs[2].CameoCount, pSb->Tabs[3].CameoCount, pSb->ActiveTabIndex);
            int const tab = (p1 >= 0 && p1 < 4) ? (int)p1 : pSb->ActiveTabIndex;
            pSb->RepaintSidebar(tab);
            LogFmt("repaint: RepaintSidebar(%d) done", tab);
            FlushLog();
            SlotSetResult(s, 1, frame);
            IdemRecord(s.req_lo, s.req_hi, s.status, frame, s.fault, s.pre_state, s.pre_reason);
            return true;
        }

        // clickcameo（opcode 12）：**复现「点侧栏 cameo」**——真正的原版入口。
        // SidebarClass::Activate(int control) @vfn[33]=0x6D1800 -> 0x6AC210。
        // 实测证明生产是这样启动的（用户手动操作 + TracePlay 记录）：
        //   点 cameo -> 该 cameo 的 BuildType::CurrentFactory 得到 FactoryClass
        //   -> prog 0..54 每 9 帧 +1 -> 到 54 时 susp=1 -> 释放产物 -> 工厂销毁
        // 而 HouseClass::Producing*TypeIndex 全程 -1（之前设 index 的做法是错的）。
        // control 编码（yrpp/SidebarClass.h:60 ButtonID=202，2 列网格）：
        //   control = 202 + row*2 + col，row = cameo/2, col = cameo%2
        // 参数：p1 = cameo 线性序号（0..74）；若 p1 >= 202 则当作完整 control 直接传。
        if (opcode == 12) {
            SidebarClass* const pSb = &SidebarClass::Instance;
            // 实测：Activate 内 0x6AC2BC 处 `cmp esi,0xCB` / `cmp esi,0xCF` 划定
            // cameo 区间为 [203, 207)，即 control = 203 + row*2 + col（202 是特殊按钮）。
            long control = p1;
            if (control < 203) {
                int const row = (int)p1 / 2;
                int const col = (int)p1 % 2;
                control = 203 + row * 2 + col;
            }
            LogFmt("clickcameo: cameo=%ld control=%ld activeTab=%d counts=[%d,%d,%d,%d]",
                   p1, control, pSb->ActiveTabIndex,
                   pSb->Tabs[0].CameoCount, pSb->Tabs[1].CameoCount,
                   pSb->Tabs[2].CameoCount, pSb->Tabs[3].CameoCount);
            int const cIdx = (int)p1;
            StripClass& st = pSb->Tabs[(pSb->ActiveTabIndex >= 0 && pSb->ActiveTabIndex < 4)
                                       ? pSb->ActiveTabIndex : 0];
            if (cIdx >= 0 && cIdx < 75 && cIdx < st.CameoCount) {
                BuildType& bt = st.Cameos[cIdx];
                LogFmt("clickcameo: BEFORE abs=%d idx=%d factory=%08X prog=%d",
                       (int)bt.ItemType, bt.ItemIndex,
                       (unsigned)(uintptr_t)bt.CurrentFactory, bt.Progress.Value);
            } else {
                LogFmt("clickcameo: BEFORE cameo %d out of range (count=%d)", cIdx, st.CameoCount);
            }
            FlushLog();
            bool const rv = pSb->Activate((int)control);
            LogFmt("clickcameo: Activate(%ld) -> %d", control, (int)rv);
            if (cIdx >= 0 && cIdx < 75 && cIdx < st.CameoCount) {
                BuildType& bt = st.Cameos[cIdx];
                LogFmt("clickcameo: AFTER  abs=%d idx=%d factory=%08X prog=%d",
                       (int)bt.ItemType, bt.ItemIndex,
                       (unsigned)(uintptr_t)bt.CurrentFactory, bt.Progress.Value);
            }
            // 诊断：直接读 SelectClass 数组（0xB07E80，stride 0x38），找到与 cameo 对应的按钮 ID。
            {
                SelectClass* const arr = SelectClass::Array();
                LogFmt("clickcameo: SelectClass dump (base=%08X stride=0x38)",
                       (unsigned)(uintptr_t)arr);
                for (int i = 0; i < 8; ++i) {
                    SelectClass& sc = arr[i];
                    LogFmt("  sc[%d] ID=%u X=%d Y=%d W=%d H=%d strip=%08X index=%d flags=%08X",
                           i, sc.ID, sc.X, sc.Y, sc.Width, sc.Height,
                           (unsigned)(uintptr_t)sc.Strip, sc.Index, sc.Flags);
                }
                // Strip 的屏幕位置 + 每个 cameo 的偏移，算真实点击坐标
                StripClass& st0 = pSb->Tabs[pSb->ActiveTabIndex < 4 ? pSb->ActiveTabIndex : 0];
                LogFmt("  strip loc=(%d,%d) bounds=(%d,%d,%d,%d) top=%d count=%d",
                       st0.Location.X, st0.Location.Y,
                       st0.Bounds.X, st0.Bounds.Y, st0.Bounds.Width, st0.Bounds.Height,
                       st0.TopRowIndex, st0.CameoCount);
                LogFmt("  cameo pitch=(%d,%d) ButtonID=%d",
                       SelectClass::CameoPitchX(), SelectClass::CameoPitchY(), (int)SelectClass::ButtonID);
            }
            LogFmt("clickcameo: factories=%d", FactoryClass::Array.Count);
            FlushLog();
            SlotSetResult(s, rv ? 1 : -1, frame);
            IdemRecord(s.req_lo, s.req_hi, s.status, frame, s.fault, s.pre_state, s.pre_reason);
            return true;
        }
        // beginprod（opcode 11，v11 / R1 正解）：**走引擎原生侧栏生产路径**。
        // 原版点侧栏 cameo 的本质，就是给 HouseClass 设 Producing*TypeIndex，之后引擎自己的
        // HouseClass::AI 与 BuildingClass::AI_Factory（0x450319）会：
        //   自己找到生产建筑 -> 自己建 FactoryClass -> 自己推进 Production -> 自己释放产物。
        // 我们只设 index，不碰 FactoryClass / Unsuspend / Progress（那些正是之前踩坑的地方）。
        // 字段（yrpp/HouseClass.h:1033-1036）。
        // 参数：p1 = 类型 hash；p2 = 房号（-1 = 本机玩家）。
        if (opcode == 11) {
            TechnoTypeClass* pType = FindTypeByHash(p1);
            HouseClass* pOwner = (p2 >= 0 && p2 < HouseClass::Array.Count)
                                     ? HouseClass::Array.GetItem((int)p2)
                                     : HouseClass::CurrentPlayer;
            if (!pType) {
                err = 7;                       // 类型不存在
            } else if (!pOwner) {
                err = 8;                       // 找不到房
            } else {
                AbstractType const abs = pType->WhatAmI();
                int* pSlot = nullptr;
                char const* slotName = "?";
                switch (abs) {
                case AbstractType::BuildingType:
                    pSlot = &pOwner->ProducingBuildingTypeIndex; slotName = "building"; break;
                case AbstractType::InfantryType:
                    pSlot = &pOwner->ProducingInfantryTypeIndex; slotName = "infantry"; break;
                case AbstractType::UnitType:
                    pSlot = &pOwner->ProducingUnitTypeIndex; slotName = "unit"; break;
                case AbstractType::AircraftType:
                    pSlot = &pOwner->ProducingAircraftTypeIndex; slotName = "aircraft"; break;
                default:
                    break;
                }
                if (!pSlot) {
                    err = 5;                   // 该类型不在这四类里（超武等）
                } else {
                    int const want = pType->GetArrayIndex();
                    int const before = *pSlot;
                    // 引擎在生产完成后**不会**把 index 清回 -1，所以重设同一个值等于没变化（实测第 2/3 次
                    // 就是 `idx 9 -> 9`，引擎不启动新一轮）。
                    // 但**同一帧内**先写 -1 再写 want 也没用：引擎的 AI 只在帧边界看这个字段，看不到中间态。
                    // 所以改成「挂起重启」：这一帧先写 -1，后面若干帧的 tick 再补上 want。
                    if (before == want) {
                        g_pendingProdHouse = (int)pOwner->ArrayIndex;
                        g_pendingProdSlot = pSlot;
                        g_pendingProdWant = want;
                        g_pendingProdFrame = g_ctrl ? g_ctrl->currentFrame : 0;
                        *pSlot = -1;               // 先清，让引擎看到「没有生产」
                        LogFmt("beginprod: house=%d %s armed restart (was %d) -> -1, will set %d in 2 frames",
                               (int)pOwner->ArrayIndex, slotName, before, want);
                        FlushLog();
                    } else {
                        *pSlot = want;
                    }
                    LogFmt("beginprod: house=%d %s idx %d -> %d (type=%s)",
                           (int)pOwner->ArrayIndex, slotName, before, want, pType->ID);
                    // 诊断：该房的生产建筑有没有 Factory 对象。
                    // AI 路径之所以能生产，是因为它的建筑是「正常完工」的，那时引擎已建好 FactoryClass；
                    // 我们的建筑是 place 落地的，很可能没有。
                    {
                        int nB = 0, nF = 0;
                        for (auto const& pB : pOwner->Buildings) {
                            if (!pB || !pB->Type)
                                continue;
                            if (pB->Type->Factory == AbstractType::None)
                                continue;
                            ++nB;
                            if (pB->Factory) ++nF;
                        }
                        LogFmt("beginprod: house=%d productionBuildings=%d withFactory=%d",
                               (int)pOwner->ArrayIndex, nB, nF);
                    }
                    FlushLog();
                    SlotSetType(s, pType);
                    err = 0;                   // 成功
                }
            }
            SlotSetResult(s, err == 0 ? 1 : -err, frame);
            IdemRecord(s.req_lo, s.req_hi, s.status, frame, s.fault, s.pre_state, s.pre_reason);
            return true;
        }
        // swfire（opcode 10，v9 / R3 的 support_power）：让某个房开一次支援技能。
        // 参数分工（槽只有 4 个数值位，正好够）：
        //   entity_id = 房号（-1 = 本机玩家）
        //   type_hash = 超武类型名 hash = Fnv1a(SuperWeaponTypeClass::Name)（obs 的 supers[] 里就是它）
        //   p1 / p2   = 目标格 x / y（引擎只收打包格，打包在下面做）
        // 引擎入口：SuperClass::ClickFire(isPlayer, const CellStruct&) @0x6CB920，
        //   packedCell = (Y << 16) | (X & 0xFFFF)（见 Launch 0x6CC390 的 CONCAT22）；内部按 Type+0xB4 的 Action 分派。
        // 拒绝码：3 房不存在、6 该房没有这个超武/未授予、7 未充能或被挂起、9 目标格无效。
        //
        // swfire2（opcode 22）：给 PreClick 超武（Chrono Sphere）补上“第一段起点 + 第二段终点”。
        //   p1/p2 = 起点格；entity_id = 终点格的打包值 (Y<<16)|X（本机玩家专用）。
        //   引擎把起点放在 SuperClass::ChronoMapCoords（+0x62），ClickFire 的终点格触发 Launch。
        // swcharge（opcode 23）：测试/训练辅助，直接把超武充能好（p2 = 房号）。
        if (opcode == 23) {
            HouseClass* pOwner = (p2 >= 0 && p2 < HouseClass::Array.Count)
                                     ? HouseClass::Array.GetItem((int)p2)
                                     : HouseClass::CurrentPlayer;
            SuperClass* pS = nullptr;
            if (pOwner) {
                for (int i = 0; i < pOwner->Supers.Count && !pS; ++i) {
                    SuperClass* const c = pOwner->Supers.GetItem(i);
                    if (c && c->Type && (long)Fnv1a(c->Type->Name) == s.type_hash)
                        pS = c;
                }
            }
            if (!pOwner) {
                err = 3;
            } else if (!pS) {
                err = 21;
            } else {
                pS->SetReadiness(true);
                pS->IsSuspended = false;
                LogFmt("swcharge: %s ready=%d", pS->Type->Name, pS->IsReady ? 1 : 0);
                FlushLog();
                err = 0;
            }
            long const st = StatusFromErr(err);
            SlotSetResult(s, st, frame);
            g_ctrl->last_status = st;
            g_ctrl->cmd_err = (st < 0) ? st : 0;
            return true;
        }
        if (opcode == 10 || opcode == 22) {
            bool const twoStage = (opcode == 22);
            long preState = kPre_None, preReason = 0;
            LogFmt("swfire2: ENTER op=%ld ent=%ld p1=%ld p2=%ld hash=%08X",
                   opcode, entId, p1, p2, (unsigned)s.type_hash);
            FlushLog();
            HouseClass* pOwner = twoStage
                                     ? HouseClass::CurrentPlayer
                                     : ((entId >= 0 && entId < HouseClass::Array.Count)
                                            ? HouseClass::Array.GetItem((int)entId)
                                            : HouseClass::CurrentPlayer);
            if (!pOwner) {
                err = 3;
                LogFmt("swfire: house %ld not found", entId);
            } else {
                long const swHash = s.type_hash;
                SuperClass* pS = nullptr;
                for (int i = 0; i < pOwner->Supers.Count && !pS; ++i) {
                    SuperClass* const c = pOwner->Supers.GetItem(i);
                    if (c && c->Type && (long)Fnv1a(c->Type->Name) == swHash)
                        pS = c;
                }
                // Chrono Sphere 是两段式：第一段 ChronoSphere 记起点，第二段 ChronoWarp 落终点。
                // AI 路径就是 pOwner->Fire_SW(Sphere, src) + Fire_SW(Warp, dst)。
                SuperClass* pWarp = nullptr;
                char requestedPostType[sizeof(s.type_ini_name)] = {};
                memcpy(requestedPostType, s.type_ini_name, sizeof(requestedPostType));
                requestedPostType[sizeof(requestedPostType) - 1] = '\0';
                if (twoStage) {
                    for (int i = 0; i < pOwner->Supers.Count && !pWarp; ++i) {
                        SuperClass* const c = pOwner->Supers.GetItem(i);
                        if (c && c->Type && c->Type->Type == SuperWeaponType::ChronoWarp
                                && (!requestedPostType[0]
                                    || _stricmp(c->Type->Name, requestedPostType) == 0))
                            pWarp = c;
                    }
                }
                CellStruct const csSrc{ (short)p1, (short)p2 };
                CellStruct csDst = csSrc;
                if (twoStage) {
                    csDst.X = (short)(entId & 0xFFFF);
                    csDst.Y = (short)((entId >> 16) & 0xFFFF);
                }
                CellClass* const pCellSrc = MapClass::Instance.TryGetCellAt(csSrc);
                CellClass* const pCellDst = MapClass::Instance.TryGetCellAt(csDst);
                if (!pS) {
                    err = 21;               // 该房没有这个超武
                    LogFmt("swfire: house %ld has no super with hash %ld (supers=%d)",
                           (long)pOwner->ArrayIndex, swHash, pOwner->Supers.Count);
                } else if (!pS->IsPresent) {
                    err = 21;               // 未授予/未建成
                    LogFmt("swfire: %s not present (house %ld)", pS->Type->Name, (long)pOwner->ArrayIndex);
                } else if (twoStage && !pWarp) {
                    err = 21;               // Chrono Warp 未授予
                    LogFmt("swfire2: Chrono Warp not present for house %ld", (long)pOwner->ArrayIndex);
                } else if (pS->Type->IsPowered
                           && (!pOwner->Is_Powered() || pOwner->PowerOutput <= pOwner->PowerDrain)) {
                    // 低电量或刚好持平（200/200）时 Fire_SW 仍可能返回 true，但引擎不会真正执行；
                    // 明确要求输出严格大于消耗。
                    err = 22;
                    preState = kPre_No;
                    LogFmt("swfire: %s not powered (power %d/%d)", pS->Type->Name,
                           (int)pOwner->PowerOutput, (int)pOwner->PowerDrain);
                } else if (pOwner != HouseClass::CurrentPlayer) {
                    // 只对**本机玩家**开火：ClickFire 的 isPlayer=1 会走「玩家点击」那条路，
                    // 对 AI 房实测直接让引擎崩（2026-10-18，house 1 + Paratrooper Drop，日志 swfire: … 之后即 internal error）。
                    err = 23;               // 非本机玩家房不允许开火
                    LogFmt("swfire: refuse — house %ld is not the local player", (long)pOwner->ArrayIndex);
                } else if (!pS->IsReady || pS->IsSuspended) {
                    err = 22;               // 未充能/挂起：训练侧应先用 supers[] 的 ready 判
                    preState = kPre_No;
                    LogFmt("swfire: %s not ready (ready=%d susp=%d left=%d)", pS->Type->Name,
                           pS->IsReady ? 1 : 0, pS->IsSuspended ? 1 : 0, pS->RechargeTimer.GetTimeLeft());
                } else if (!pCellSrc || !pCellDst) {
                    err = 9;
                } else {
                    // 前置谓词口径：能开（充能好、已授予、格有效）以后，引擎仍可能因迷雾/Ares 闸拒绝
                    preState = kPre_Yes;
                    if (twoStage) {
                        // 与 AI 的 ChronoshiftTeamToTarget 完全同路：先 ChronoSphere(起点)，再 ChronoWarp(终点)。
                        bool const okSphere = pOwner->Fire_SW(pS->Type->ArrayIndex, csSrc);
                        bool const okWarp = pOwner->Fire_SW(pWarp->Type->ArrayIndex, csDst);
                        LogFmt("swfire2: Fire_SW sphere(%d)=%d warp(%d)=%d src=(%d,%d) dst=(%d,%d)",
                               pS->Type->ArrayIndex, okSphere ? 1 : 0, pWarp->Type->ArrayIndex,
                               okWarp ? 1 : 0, (int)csSrc.X, (int)csSrc.Y, (int)csDst.X, (int)csDst.Y);
                        FlushLog();
                        s.type_hash = (long)Fnv1a(pS->Type->Name);
                        s.type_ini_id = -1;
                        lstrcpynA(s.type_id, pS->Type->Name, (int)sizeof(s.type_id));
                        lstrcpynA(s.type_ini_name, pS->Type->ID, (int)sizeof(s.type_ini_name));
                        if (!okSphere || !okWarp)
                            err = 22;
                    } else {
                        LogFmt("swfire: %s house=%ld cell=(%d,%d) ready=%d",
                               pS->Type->Name, (long)pOwner->ArrayIndex, (int)csDst.X, (int)csDst.Y,
                               pS->IsReady ? 1 : 0);
                        FlushLog();
                        char const can = pS->CanFire();
                        if (!can) {
                            err = 22;
                            LogFmt("swfire: CanFire said no (0x6CC360) -> abort");
                            FlushLog();
                        } else {
                            auto const* const type = pS->Type;
                            auto const powerAddress = reinterpret_cast<uintptr_t>(pS);
                            auto const powerId = pS->UniqueID;
                            auto const ownerId = pOwner->UniqueID;
                            bool const wasReady = pS->IsReady;
                            bool const wasOneTime = pS->IsOneTime;
                            s.type_hash = (long)Fnv1a(type->Name);
                            s.type_ini_id = -1;
                            lstrcpynA(s.type_id, type->Name, (int)sizeof(s.type_id));
                            lstrcpynA(s.type_ini_name, type->ID, (int)sizeof(s.type_ini_name));
                            // Launch reads the cell through this reference in both the stock engine and Ares.
                            char const r = pS->ClickFire(true, csDst);
                            auto* const current = HouseClass::CurrentPlayer;
                            bool const sameOwner = current && current == pOwner && current->UniqueID == ownerId;
                            auto const* const after = sameOwner
                                ? FindLiveSupportPower(*current, powerAddress, powerId, type) : nullptr;
                            // Ares can return zero after launching. An immediate charge transition is direct evidence.
                            bool const consumed = sameOwner && wasReady && (after
                                ? !after->IsReady || (wasOneTime && !after->IsPresent) : wasOneTime);
                            if (consumed)
                                postState = kPost_PowerChargeConsumed;
                            else if (!r)
                                err = 22;
                            LogFmt("swfire: ClickFire -> %d (charged now %d consumed=%d)",
                                   (int)r, after ? int(after->IsReady) : -1, consumed ? 1 : 0);
                            FlushLog();
                        }
                    }
                }
            }
            long const st = StatusFromErr(err);
            SlotSetResult(s, st, frame, preState, preReason, postState, postEntityId);
            g_ctrl->last_status = st;
            g_ctrl->cmd_err = (st < 0) ? st : 0;
            g_ctrl->last_fault = s.fault;
            IdemRecord(s.req_lo, s.req_hi, st, frame, s.fault, s.pre_state, s.pre_reason,
                       s.post_state, s.post_entity_id);
            return true;
        }
        if (opcode == 6) {
            HouseClass* pOwner = (entId >= 0 && entId < HouseClass::Array.Count)
                                     ? HouseClass::Array.GetItem((int)entId)
                                     : HouseClass::CurrentPlayer;
            TechnoTypeClass* const pRequested = s.type_hash ? FindTypeByHash(s.type_hash) : nullptr;
            BuildingClass* pReady = nullptr;
            FactoryClass* pPlaceFactory = nullptr;
            auto pickFactory = [&](FactoryClass* pFactory) {
                if (pReady)
                    return;
                auto* const pBuilding = FactoryPlacementProduct(pFactory, pOwner);
                if (!pBuilding || pBuilding->Type != pRequested || pFactory->GetProgress() < 54)
                    return;
                pReady = pBuilding;
                pPlaceFactory = pFactory;
            };
            if (pOwner && pRequested && pRequested->WhatAmI() == AbstractType::BuildingType) {
                // 与 WriteProdSupers 使用同一来源及 54 步完工口径；全局工厂数组不完整。
                pickFactory(pOwner->Primary_ForBuildings);
                pickFactory(pOwner->Primary_ForDefenses);
                for (auto const& pB : pOwner->Buildings) {
                    if (pB && pB->Owner == pOwner)
                        pickFactory(pB->Factory);
                    if (pReady)
                        break;
                }
            }
            long preState = kPre_None, preReason = 0;
            if (!pOwner) {
                err = 8;
            } else if (!pRequested) {
                err = 7;
            } else if (pRequested->WhatAmI() != AbstractType::BuildingType) {
                err = 15;
            } else if (!pReady) {
                err = 12;                   // 该房没有此类型的已完工待放建筑
            } else {
                CellStruct cs{ (short)p1, (short)p2 };
                auto* const pBuildingType = pReady->Type;
                SlotSetType(s, pBuildingType);
                auto const& map = MapClass::Instance;
                bool const upgrade = IsBuildingUpgrade(*pBuildingType);
                bool const validCoords = cs.X == p1 && cs.Y == p2;
                auto* const host = upgrade && validCoords ? UpgradeHostAt(cs, map, *pOwner) : nullptr;
                bool const onMap = validCoords && map.CoordinatesLegal(cs);
                bool const blockedByShroud = onMap && UsesPlacementShroud() && (upgrade
                    ? host && !PlacementShroudAllows(*host->Type, *pOwner, CellClass::Coord2Cell(host->Location))
                    : !PlacementShroudAllows(*pBuildingType, *pOwner, cs));
                if (onMap && !upgrade && UsesPlacementShroud()) {
                    bool const previous = PlacementFoundationExplored(map, cs, pBuildingType->GetFoundationData(true));
                    if (previous == blockedByShroud)
                        LogFmt("place-shroud-difference: frame=%ld type=%s cell=(%d,%d) gui=%d footprint=%d",
                               frame, pBuildingType->ID, (int)cs.X, (int)cs.Y, !blockedByShroud, previous);
                }
                bool const legal = onMap && !blockedByShroud && (upgrade
                    ? host && CanInstallBuildingUpgrade(host, *pBuildingType, *pOwner)
                    : CanPlaceOrdinaryBuilding(*pBuildingType, *pOwner, cs));
                preState = legal ? kPre_Yes : kPre_No;
                preReason = legal ? 1 : 0;
                if (!legal) {
                    err = blockedByShroud ? 26 : 13;
                } else {
                    auto const productAddress = reinterpret_cast<uintptr_t>(pReady);
                    auto const productUniqueId = pReady->UniqueID;
                    auto const factoryAddress = reinterpret_cast<uintptr_t>(pPlaceFactory);
                    auto const factoryUniqueId = pPlaceFactory->UniqueID;
                    auto const hostAddress = reinterpret_cast<uintptr_t>(host);
                    auto const hostUniqueId = host ? host->UniqueID : 0;
                    int const installedBefore = host ? InstalledUpgradeCount(*host, *pBuildingType) : 0;
                    CoordStruct const crd = CellClass::Cell2Coord(cs);
                    // 普通建筑需要保持建造动画顺序。升级分支由引擎更新原建筑并销毁产物。
                    g_autoUnlimbo = upgrade ? nullptr : pReady;
                    bool const unlimboOk = pReady->Unlimbo(crd, static_cast<DirType>(0));
                    g_autoUnlimbo = nullptr;
                    if (!unlimboOk) {
                        err = 13;
                    } else {
                        if (!upgrade) {
                            // Unlimbo starts the buildup and queues Construction. On the command's
                            // frame-tail path the normal mission update can wait until buildup has
                            // almost finished, then restart it. Promote only that queued mission;
                            // the engine still runs Mission_Construction and finalizes placement.
                            // Walls can become overlays inside Unlimbo, so reacquire a live object.
                            for (auto* live : BuildingClass::Array) {
                                if (reinterpret_cast<uintptr_t>(live) != productAddress)
                                    continue;
                                if (live->UniqueID == productUniqueId && live->Owner == pOwner
                                    && !live->InLimbo && !live->ActuallyPlacedOnMap
                                    && live->BState == static_cast<int>(BStateType::Construction)
                                    && live->CurrentMission == Mission::None
                                    && live->QueuedMission == Mission::Construction) {
                                    bool const promoted = live->NextMission();
                                    LogFmt("place-mission: frame=%ld uid=%lu type=%s promoted=%d", frame,
                                           (unsigned long)productUniqueId, pBuildingType->ID, promoted);
                                }
                                break;
                            }
                        }
                        pPlaceFactory = ReacquirePlacementFactory(*pOwner, factoryAddress, factoryUniqueId);
                        if (upgrade) {
                            for (auto* liveHost : pOwner->Buildings) {
                                if (reinterpret_cast<uintptr_t>(liveHost) != hostAddress
                                    || !PlacementAnchor(liveHost, pOwner) || liveHost->UniqueID != hostUniqueId)
                                    continue;
                                int const installedAfter = InstalledUpgradeCount(*liveHost, *pBuildingType);
                                if (installedAfter > installedBefore) {
                                    postState = kPost_UpgradeAttached;
                                    postEntityId = EntityIdFor(liveHost);
                                    LogFmt("place-upgrade: %s host=%s id=%ld cell=(%d,%d) installed=%d->%d",
                                           pBuildingType->ID, liveHost->Type->ID, postEntityId,
                                           (int)cs.X, (int)cs.Y, installedBefore, installedAfter);
                                }
                                break;
                            }
                            if (postState != kPost_UpgradeAttached)
                                err = 13;
                        }
                        bool const sameProduct = pPlaceFactory
                            && reinterpret_cast<uintptr_t>(pPlaceFactory->Object) == productAddress;
                        if (pPlaceFactory && (sameProduct || (upgrade && !pPlaceFactory->Object
                                                             && pPlaceFactory->GetProgress() == 54))) {
                            pPlaceFactory->CompletedProduction();
                        }
                        // The stock placement path releases the house's empty primary factory after
                        // completing the product. Calling it with a product still attached would cancel it.
                        auto* const primary = pBuildingType->BuildCat == BuildCat::Combat
                            ? pOwner->Primary_ForDefenses : pOwner->Primary_ForBuildings;
                        if (pPlaceFactory && pPlaceFactory == primary && !pPlaceFactory->Object
                            && pPlaceFactory->QueuedObjects.Count == 0) {
                            for (auto& tracked : g_ownFactory)
                                if (tracked == pPlaceFactory)
                                    tracked = nullptr;
                            using ReleaseProductionFn = int(__thiscall*)(HouseClass*, AbstractType, int, bool, bool);
                            auto const release = reinterpret_cast<ReleaseProductionFn>(0x4FAA10u);
                            int const result = release(pOwner, AbstractType::BuildingType, pBuildingType->ArrayIndex,
                                                       false, false);
                            pPlaceFactory = ReacquirePlacementFactory(*pOwner, factoryAddress, factoryUniqueId);
                            LogFmt("place-release: frame=%ld type=%s ret=%d released=%d", frame,
                                   pBuildingType->ID, result, pPlaceFactory == nullptr);
                        }
                        int cleared = 0;
                        if (pOwner == HouseClass::CurrentPlayer && (!pPlaceFactory || !pPlaceFactory->Object)) {
                            SidebarClass* const pSb = &SidebarClass::Instance;
                            for (int t = 0; t < 4; ++t) {
                                StripClass& stc = pSb->Tabs[t];
                                int const cc = (stc.CameoCount > 0 && stc.CameoCount <= 75)
                                                   ? stc.CameoCount : 0;
                                for (int ci = 0; ci < cc; ++ci) {
                                    BuildType& bt = stc.Cameos[ci];
                                    if (bt.ItemType != AbstractType::BuildingType
                                        || bt.ItemIndex != pBuildingType->ArrayIndex
                                        || (bt.CurrentFactory && reinterpret_cast<uintptr_t>(bt.CurrentFactory) != factoryAddress))
                                        continue;
                                    bt.CurrentFactory = nullptr;
                                    bt.Progress.Value = 0;
                                    bt.Progress.Rate = 0;
                                    bt.Progress.HasChanged = false;
                                    bt.Progress.Timer.Stop();
                                    stc.NeedsRedraw = true;
                                    ++cleared;
                                }
                            }
                            RequestSidebarRepaint();
                        }
                        if (!err) {
                            LogFmt("place: %s -> cell (%d,%d) factory=%08X cameo_cleared=%d",
                                   pBuildingType->ID, (int)cs.X, (int)cs.Y,
                                   (unsigned)factoryAddress, cleared);
                        }
                    }
                }
            }
            if (err)
                LogFmt("place-miss: type=%s house=%ld cell=(%ld,%ld) err=%ld",
                       pRequested ? pRequested->ID : "?", pOwner ? (long)pOwner->ArrayIndex : -1L,
                       p1, p2, err);
            FlushLog();
            long const status = StatusFromErr(err);
            SlotSetResult(s, status, frame, preState, preReason, postState, postEntityId);
            g_ctrl->last_status = status;
            g_ctrl->cmd_err = (status < 0) ? status : 0;
            g_ctrl->last_fault = s.fault;
            IdemRecord(s.req_lo, s.req_hi, status, frame, s.fault, s.pre_state, s.pre_reason,
                       s.post_state, s.post_entity_id);
            return true;
        }

        // 注意：cameoact 是**无执行者实体**的命令（它操作侧栏按钮，不需要单位），
        // 所以必须放在下面的实体校验之前，否则会被 err=1/-3 拦掉。
        // cameoact（opcode 16）：**无鼠标点击生产** —— 直接调用 cameo 的 Action()。
        // 依据（本轮反汇编）：
        //   SelectClass vtable = 0x007F2FCC；
        //   [31] = 0x6AAD00 = SelectClass::Action(GadgetFlag, DWORD*, KeyModifier)，ret 0xC；
        //   函数首条即读 [edi+0x2C]（SelectClass::Strip），是 cameo 专属逻辑。
        // 硬件点击走的就是这条虚函数，所以直接调用它 = 等价于点击，但完全不碰鼠标。
        // 参数：p1 = cameo 全局序号（0 起），p2 未用。
        if (opcode == 16) {
            // **按类型名定位 cameo**（这才是 NEKO 的 by-type 语义，produce selector=4）。
            // 为什么不按索引：实测 obs 镜像与 SelectClass 实际槽位对不上（idx=1/2 产出同一种建筑），
            // 索引不可靠；而类型名是稳定标识。
            // 做法：p1 = 类型名 hash（Fnv1a），扫 4 个 tab 的 StripClass::Cameos，
            //       用 ItemType + ItemIndex 反查类型名，命中后 SetTab(t) 再点该 cameo。
            unsigned long const wantHash = (unsigned long)p1;
            SelectClass* target = nullptr;
            ShadowCameoResetIfNewMatch();
            {
                SidebarClass* const pSb = &SidebarClass::Instance;
                // MO/Ares 正解：只用 AddCameo shadow map，不读 BuildType。
                for (int i = 0; i < g_shadowCameoCount && !target; ++i) {
                    ShadowCameo const& e = g_shadowCameos[i];
                    TechnoTypeClass* const pT = reinterpret_cast<TechnoTypeClass*>(
                        TechnoTypeFromCameo((AbstractType)e.absType, e.itemIndex));
                    if (!pT)
                        continue;
                    if ((unsigned long)Fnv1a(pT->ID) != wantHash &&
                        (unsigned long)Fnv1a(pT->Name) != wantHash)
                        continue;
                    int const t = e.tab;
                    int const ci = e.cameo;
                    StripClass* const pStrip = SidebarStripForTab(t);
                    if (!pStrip)
                        continue;
                    LogFmt("cameoact: shadow-matched %s at tab=%d cameo=%d", pT->ID, t, ci);
                    if (pSb->ActiveTabIndex != t) {
                        int const prev = pSb->ActiveTabIndex;
                        pSb->SetTab(t);
                        LogFmt("cameoact: SetTab %d -> %d (now %d)", prev, t, pSb->ActiveTabIndex);
                    }
                    SelectClass* const pSel = SelectClass::Array();
                    for (int si = 0; si < 4 * 75; ++si) {
                        SelectClass& sc = pSel[si];
                        if (sc.ID != SelectClass::ButtonID)
                            continue;
                        if (sc.Strip != pStrip || sc.Index != ci)
                            continue;
                        target = &sc;
                        LogFmt("cameoact: slot=%d self=%08X strip=%08X idx=%d",
                               si, (unsigned)(uintptr_t)target,
                               (unsigned)(uintptr_t)sc.Strip, sc.Index);
                        break;
                    }
                }
            }
            if (!target) {
                LogFmt("cameoact: type hash %08X not found in sidebar", (unsigned)wantHash);
                err = 24;
            } else {
                typedef bool (__thiscall* ActionFn)(void*, int, unsigned*, int);
                ActionFn const action = reinterpret_cast<ActionFn>(0x6AAD00u);
                // GadgetFlag: 常见取值 LeftPress/LeftRelease/LeftHeld；先用 1（按下）试。
                // 真实点击是「按下 + 抬起」两个事件（GadgetFlag LeftPress=1, LeftUp=8）。
                // 只发 LeftPress 时 Action 返回 1 但 key=0、生产不启动（实测 GAPILE）；
                // 之前偶然成功是时序巧合。这里按真实点击顺序发两次。
                unsigned key = 0;
                LogFmt("cameoact: Action(LeftPress) ...");
                FlushLog();
                bool const r1 = action(target, 1 /*LeftPress*/, &key, 0);
                LogFmt("cameoact: Action press -> %d key=%08X", (int)r1, key);
                FlushLog();
                bool const r2 = action(target, 8 /*LeftUp*/, &key, 0);
                LogFmt("cameoact: Action up    -> %d key=%08X", (int)r2, key);
            }
            FlushLog();
            SlotSetResult(s, err == 0 ? 1 : -err, frame);
            IdemRecord(s.req_lo, s.req_hi, s.status, frame, s.fault, s.pre_state, s.pre_reason);
            return true;
        }
        TechnoClass* pT = reinterpret_cast<TechnoClass*>(EntityPtrFor(entId));
        if (!pT || !StillInGame(pT)) {
            err = 1;                        // 实体不存在/已消失（训练侧应视为命令失败）
        } else if (pT->Owner != HouseClass::CurrentPlayer) {
            err = 25;                       // 实体非己方（2026-12-01：修复幽灵 actor 问题；24 已被排产拒绝占用）
        } else if (opcode != 4 && pT->WhatAmI() == AbstractType::Unit
                   && (HasBuildingDeployRelocation(*static_cast<UnitClass*>(pT), entId)
                       || IsBuildingConversionPending(*static_cast<UnitClass*>(pT)))) {
            // A command already queued by the policy must not replace the
            // relocation or interrupt the engine after native conversion starts.
            err = 4;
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
                if (IsRepairDrone(*pT, pT->GetTechnoType())) {
                    err = 4;
                    break;
                }
                TechnoClass* pTarget = reinterpret_cast<TechnoClass*>(EntityPtrFor(p1));
                if (pTarget && StillInGame(pTarget) && pTarget->IsAlive
                    && !pTarget->InLimbo && pTarget->Health > 0 && !IsFriendlyTarget(pT, pTarget)) {
                    pT->SetTarget(pTarget);
                    pT->QueueMission(Mission::Attack, true);   // true = 立即开始该任务
                    if (!pT->Target) {
                        pT->Override_Mission(Mission::Attack, pTarget, nullptr);  // 兜底
                        err = 6;
                    }
                    if (pT->Target) {
                        // 2026-10-28：attack 受理后填 post_state=2（已受理，效果待后续帧）。
                        // 复用 deploy 的 kPost_Pending 语义槽，协议布局不变（ctrl v5 该槽
                        // 此前对非 deploy 恒 -1）；训练侧 post_state_of 对非 deploy 只透传
                        // 不裁决，不会把 2 当效果——真实效果（目标 hp 下降/移除）由训练侧
                        // 双快照读回（full_operations.operation_effect 的 attack 分支）。
                        postState = kPost_Pending;
                    }
                } else {
                    err = 3;
                }
                break;
            }
            case 3:                         // stop：回守卫
                pT->QueueMission(Mission::Guard, false);
                break;
            case 4: {                       // deploy：载具展开 / 步兵部署 / 建筑切主要
                AbstractType const wt = pT->WhatAmI();
                if (wt == AbstractType::Infantry) {
                    InfantryClass* const pI = reinterpret_cast<InfantryClass*>(pT);
                    if (!pI->Type || !pI->Type->Deployer) {
                        err = 4;            // 该步兵类型不可部署（如工程师）
                        break;
                    }
                    // 走引擎的对象级部署入口（点击 Deploy 的同一条虚拟函数）；
                    // 失败才退回 ShouldDeploy 请求位（AI 路径）。
                    bool const clicked = pT->ClickedEvent(EventType::Deploy);
                    bool const wantDeploy = !pI->IsDeployed();
                    if (!clicked)
                        pI->ShouldDeploy = wantDeploy;
                    postState = kPost_Pending;
                    LogFmt("deploy: infantry=%d deployed=%d clicked=%d should=%d", (int)pT->GetArrayIndex(),
                           pI->IsDeployed() ? 1 : 0, clicked ? 1 : 0, wantDeploy ? 1 : 0);
                    FlushLog();
                    break;
                }
                if (wt == AbstractType::Building) {
                    BuildingClass* const pB = reinterpret_cast<BuildingClass*>(pT);
                    if (!pB->Type || pB->Type->Factory == AbstractType::None) {
                        err = 4;
                        break;
                    }
                    if (IsPrimaryProductionBuilding(pB)) {
                        postState = kPost_No;
                        LogFmt("deploy: building ent=%ld already-primary", entId);
                    } else {
                        // 玩家操作的原生入口负责选择工厂及其队列。不自行创建或改挂生产队列。
                        bool const clicked = pB->ClickedEvent(EventType::Deploy);
                        postState = clicked ? kPost_Pending : kPost_No;
                        if (!clicked)
                            err = 4;
                        LogFmt("deploy: building ent=%ld native-click=%d", entId, clicked ? 1 : 0);
                    }
                    FlushLog();
                    break;
                }
                if (wt != AbstractType::Unit) {
                    err = 4;
                    break;
                }
                UnitClass* const pU = static_cast<UnitClass*>(pT);
                if (!pU->IsAlive || pU->InLimbo || pU->Health <= 0) {
                    err = 1;
                    break;
                }
                UnitTypeClass* const pUT = pU->Type;
                BuildingTypeClass* const pInto = pUT ? pUT->DeploysInto : nullptr;
                if (!pUT || (!pInto && !pUT->IsSimpleDeployer && !pUT->DeployToFire)) {
                    err = 4;
                    break;
                }
                // TryToDeploy 开始转向时置的是 FootClass::IsDeploying（0x68C）；
                // 单位 AI 会在后续帧继续转换。不再排第二条命令，也不自行造楼或回收车。
                if (pU->IsDeploying || pU->Deploying || pU->Undeploying
                    || pU->CurrentMission == Mission::Unload || pU->QueuedMission == Mission::Unload
                    || HasBuildingDeployRelocation(*pU, entId)) {
                    postState = kPost_Pending;
                    LogFmt("deploy: unit ent=%ld already-in-progress", entId);
                    FlushLog();
                    break;
                }
                if (!pInto) {
                    bool const clicked = pU->ClickedEvent(EventType::Deploy);
                    postState = clicked ? kPost_Pending : kPost_No;
                    if (!clicked)
                        err = 4;
                    LogFmt("deploy: simple-unit ent=%ld native-click=%d", entId, clicked ? 1 : 0);
                    FlushLog();
                    break;
                }

                // 记下入口处的建筑数组长度。TryToDeploy 可能当场消费 pU；
                // 用事先存的房/类型认领新建筑，或确认旧车仍在引擎中后读转向状态。
                HouseClass* const owner = pU->Owner;
                long const uniqueId = (long)pU->UniqueID;
                CellStruct const origin = pU->GetMapCoords();
                int const before = BuildingClass::Array.Count;
                bool const started = pU->TryToDeploy();
                int const after = BuildingClass::Array.Count;
                if (started) {
                    postState = kPost_Pending;
                    for (int i = before; i < after; ++i) {
                        BuildingClass* const pB = BuildingClass::Array.GetItem(i);
                        if (pB && pB->Owner == owner && pB->Type == pInto
                            && pB->IsAlive && !pB->InLimbo && pB->Health > 0) {
                            postEntityId = EntityIdFor(pB);
                            if (postEntityId > 0)
                                postState = kPost_Yes;
                            break;
                        }
                    }
                    if (postState == kPost_Pending)
                        PublishAcceptedBuildingConversion(pU, entId, uniqueId);
                    LogFmt("deploy: unit ent=%ld into=%s native=1 post=%ld bld=%ld before=%d after=%d",
                           entId, pInto->ID, postState, postEntityId, before, after);
                } else if (StillInGame(pU) && pU->IsAlive && !pU->InLimbo && pU->Health > 0) {
                    postState = kPost_No;
                    if (CellClass* const pCell = FindDeployRelocation(pU, pInto, origin)) {
                        pU->SetDestination(pCell, true);
                        if (pU->Destination == pCell) {
                            pU->QueueMission(Mission::Move, true);
                            g_buildingDeployRelocations.insert_or_assign(entId, BuildingDeployRelocation{
                                g_ctrl->matchId, (unsigned long)uniqueId, pCell->MapCoords, frame});
                            postState = kPost_Pending;
                            PublishAcceptedBuildingConversion(pU, entId, uniqueId);
                            LogFmt("deploy: unit ent=%ld relocate to=%d,%d retry-on-arrival",
                                   entId, (int)pCell->MapCoords.X, (int)pCell->MapCoords.Y);
                        }
                    }
                    if (postState == kPost_No) {
                        err = 4;
                        LogFmt("deploy: unit ent=%ld into=%s native=0 retryable", entId, pInto->ID);
                    }
                } else {
                    err = 1;
                    postState = kPost_No;
                    LogFmt("deploy: unit ent=%ld disappeared during native attempt", entId);
                }
                FlushLog();
                break;
            }
            // mission（opcode 9，v9 / 需求 R3 的通用承载）：直接把单位任务设成 Mission 下标。
            // p1 = Mission 枚举下标 0..31（名字表 0x816CAC，见 docs/actions.md §2），
            // p2 = 目标实体 id（<= 0 = 不带目标）。带目标的任务（Enter/Capture/Unload/Repair…）
            // 依赖引擎自己的目标合法性判定，我们只负责把目标挂上再下单（拒绝码走 status）。
            case 9: {
                if (p1 < 0 || p1 > 31) {
                    err = 20;               // mission 下标越界
                    break;
                }
                Mission const m = static_cast<Mission>((int)p1);
                if (m == Mission::Repair && pT->WhatAmI() == AbstractType::Unit) {
                    auto* const target = p2 > 0 ? static_cast<TechnoClass*>(EntityPtrFor(p2)) : nullptr;
                    if (!target || target == pT || !StillInGame(target)
                        || target->Owner != pT->Owner || !target->IsAlive || target->InLimbo
                        || target->Health <= 0 || target->WhatAmI() != AbstractType::Unit) {
                        err = 3;
                        break;
                    }
                    auto const* const targetType = target->GetTechnoType();
                    if (!pT->IsAlive || pT->InLimbo || pT->Health <= 0
                        || !IsRepairDrone(*pT, pT->GetTechnoType()) || !targetType
                        || target->Health >= targetType->Strength) {
                        err = 4;
                        break;
                    }
                    auto const action = pT->MouseOverObject(target, true);
                    auto& events = EventClass::OutList;
                    int const before = events.Count;
                    bool ordered = false;
                    if ((action == Action::Heal || action == Action::GRepair || action == Action::Attack)
                        && before >= 0 && before < EventClass::MAX_EVENTS) {
                        pT->ObjectClickedAction(action, target, false);
                        TargetClass const destination(target);
                        ordered = HasNativeOrder(before, *pT->Owner, *pT, Mission::Attack, destination, false)
                            || HasNativeOrder(before, *pT->Owner, *pT, Mission::Repair, destination, false);
                    }
                    LogFmt("repair_vehicle: ent=%ld target=%ld action=%u accepted=%d",
                           entId, p2, static_cast<unsigned>(action), ordered ? 1 : 0);
                    if (!ordered)
                        err = 4;
                    else
                        postState = kPost_Pending;
                    break;
                }
                if (m == Mission::Repair && p2 <= 0 && pT->WhatAmI() == AbstractType::Building) {
                    auto* const building = static_cast<BuildingClass*>(pT);
                    if (!building->IsAlive || building->InLimbo || building->Health <= 0) {
                        err = 1;
                        break;
                    }
                    if (building->IsBeingRepaired) {
                        // The building might already have accepted a more recent order.
                        // There is nothing to toggle and no new repair effect to claim.
                        postState = kPost_No;
                        break;
                    }
                    if (!building->Type || !building->Type->ClickRepairable
                        || building->Health >= building->Type->Strength) {
                        err = 4;
                        break;
                    }
                    // This is the native paid wrench state, not the engineer's Repair mission.
                    // YRpp defines 1 as On (and -1 as Toggle). The engine owns healing and cost.
                    building->SetRepairState(1);
                    bool const started = building->IsBeingRepaired;
                    postState = started ? kPost_Pending : kPost_No;
                    if (!started)
                        err = 4;
                    LogFmt("repair_building: ent=%ld native_on=%d", entId, started ? 1 : 0);
                    FlushLog();
                    break;
                }
                if (p2 > 0) {
                    TechnoClass* pTgt = reinterpret_cast<TechnoClass*>(EntityPtrFor(p2));
                    if (!pTgt || !StillInGame(pTgt)) {
                        err = 3;            // 目标实体不存在
                        break;
                    }
                    // Enter 是特殊目标交互：直接 QueueMission/ClickedMission 都会让引擎把
                    // 运输载具当成"进入后即消失"的目标（实测 IFV/BlackHawk 消失，乘客没进）。
                    // 对运输载具走 FootClass 的入舱原语（Phobos DoEnterNow 同序）：
                    //   Limbo -> 清链路/桥 -> AddPassenger -> Transporter
                    // 不把载具写入射击目标。相邻才入舱，否则仅安排移动。
                    AbstractType const tw = pTgt->WhatAmI();
                    TechnoTypeClass* const pTransType = pTgt->GetTechnoType();
                    bool const isTransport = ((tw == AbstractType::Unit || tw == AbstractType::Aircraft)
                                              && pTransType && pTransType->Passengers > 0);
                    if (m == Mission::Enter && isTransport) {
                        if (pTgt->Owner != pT->Owner || !pTgt->IsAlive
                            || pTgt->InLimbo || pTgt->Health <= 0) {
                            err = 3;
                            break;
                        }
                        if (pT->WhatAmI() != AbstractType::Infantry || !pT->IsAlive
                            || pT->InLimbo || pT->Health <= 0) {
                            err = 4;
                            break;
                        }
                        auto* const pF = static_cast<InfantryClass*>(pT);
                        TechnoTypeClass const* const passengerType = pF->GetTechnoType();
                        if (!passengerType || passengerType->Size > pTransType->SizeLimit
                            || pTgt->Passengers.NumPassengers >= pTransType->Passengers) {
                            err = 4;
                            break;
                        }
                        CellStruct const a = pT->GetMapCoords();
                        CellStruct const b = pTgt->GetMapCoords();
                        int const dx = (int)a.X - (int)b.X;
                        int const dy = (int)a.Y - (int)b.Y;
                        if (dx >= -1 && dx <= 1 && dy >= -1 && dy <= 1) {
                            if (!pF->Limbo()) {
                                err = 4;
                                break;
                            }
                            pF->SetTarget(nullptr);
                            pF->OnBridge = false;
                            pF->NextObject = nullptr;
                            pF->QueueUpToEnter = nullptr;
                            pF->FrozenStill = true;
                            pF->SetSpeedPercentage(0.0);
                            pTgt->AddPassenger(pF);
                            pF->Transporter = pTgt;
                            LogFmt("mission: Enter direct inf=%d transport=%d passengers=%d/%d",
                                   pF->GetArrayIndex(), pTgt->GetArrayIndex(),
                                   pTgt->Passengers.NumPassengers, pTransType->Passengers);
                            FlushLog();
                            err = 0;
                        } else {
                            CellClass* const pTargetCell = pTgt->GetCell();
                            if (!pTargetCell) {
                                err = 2;
                                break;
                            }
                            pF->SetTarget(nullptr);
                            pF->SetDestination(pTargetCell, true);
                            pF->QueueMission(Mission::Move, true);
                            LogFmt("mission: Enter deferred inf=%d transport=%d dist=(%d,%d) passengers=%d/%d",
                                   pT->GetArrayIndex(), pTgt->GetArrayIndex(), dx, dy,
                                   pTgt->Passengers.NumPassengers, pTransType->Passengers);
                            FlushLog();
                            err = 0;
                        }
                        break;
                    }
                    if (m == Mission::Attack && (!pTgt->IsAlive || pTgt->InLimbo
                        || pTgt->Health <= 0 || IsFriendlyTarget(pT, pTgt))) {
                        err = 3;
                        break;
                    }
                    pT->SetTarget(pTgt);
                    if (m == Mission::Enter) {
                        CellClass* const pTargetCell = pTgt->GetCell();
                        bool const clicked = pT->ClickedMission(m, pTgt, pTargetCell, pTargetCell);
                        LogFmt("mission: Enter clicked=%d inf=%d target=%d cell=(%d,%d)",
                               clicked ? 1 : 0, pT->GetArrayIndex(), pTgt->GetArrayIndex(),
                               pTargetCell ? (int)pTargetCell->MapCoords.X : -1,
                               pTargetCell ? (int)pTargetCell->MapCoords.Y : -1);
                        FlushLog();
                        if (clicked)
                            break;
                    }
                }
                pT->QueueMission(m, true);  // true = 立即开始该任务
                break;
            }
            default:
                err = 5;
            }
        }
        long const status = StatusFromErr(err);
        if (status == 1 && (opcode == 1 || opcode == 2 || opcode == 3 || opcode == 4 || opcode == 9))
            g_pluginWaypointRoutes.erase(entId);
        SlotSetResult(s, status, frame, kPre_None, 0, postState, postEntityId);
        g_ctrl->last_status = status;
        g_ctrl->cmd_err = (status < 0) ? status : 0;
        g_ctrl->last_fault = s.fault;
        IdemRecord(s.req_lo, s.req_hi, status, frame, s.fault, s.pre_state, s.pre_reason,
                   postState, postEntityId);
        return true;
}

#include "command_plan_dispatch.inc"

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
    AdvanceBuildingDeployRelocations();
    if (!g_ctrl->inMatch) {
        AdvancePluginWaypoints();
        return;
    }
    if (!ResumePlanWaypoint()) {
        AdvancePluginWaypoints();
        return;
    }
    // Snapshot the legacy producer once. New arrivals wait for the next
    // frame and cannot starve the independent, whole-plan mailbox.
    long const through = InterlockedCompareExchange(&g_ctrl->cmd_write, 0, 0);
    while (g_ctrl->cmd_done < through) {
        long const idx = g_ctrl->cmd_done % 16;
        long const* lc = g_ctrl->legacy[idx];
        if (!ExecuteCommand(g_ctrl->slots[idx], lc[1], lc[2], lc[3], lc[4]))
            break;
        InterlockedIncrement(&g_ctrl->cmd_done);
        if (g_tankRoundPhase == TankRoundPhase::Commit)
            break;
    }
    if (g_tankRoundPhase != TankRoundPhase::Commit && g_ctrl->cmd_done == through)
        ProcessCommandPlan();
    AdvancePluginWaypoints();
}

// 日志缓冲：MO 的类型目录一次就 ~1858 行（≈100 KB），32 KB 缓冲会把"关键结论行"（如 match: begin）
// 在几秒内滚掉——实测吃过这个亏，所以放大到 256 KB，滚动时保留最近一半。
// 观测用：日志缓冲从 256 KB 提到 4 MB。
// 教训：256 KB 在 TracePlay 这种逐帧输出下几分钟就溢满，滚动会丢掉最旧的一半，
// 长跑时早期事件整段消失（已经因此丢过一次关键证据）。
char g_log[4 * 1024 * 1024];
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
    if (static_cast<DWORD>(g_deferLogThread) == GetCurrentThreadId())
        return;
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
        g_humanDemo         = ini->ReadInteger(S, "HumanDemo", 0) == 1;
        g_tankRoundReset    = ini->ReadInteger(S, "TankRoundReset", 0) == 1;
        g_campaignRewardTelemetry = ini->ReadInteger(S, "CampaignRewardTelemetry", 0) == 1;
        g_cfg.Headless      = ini->ReadInteger(S, "Headless", g_cfg.Headless);
        g_headless          = g_cfg.Headless;
        g_cfg.SkipRender    = ini->ReadInteger(S, "SkipRender", g_cfg.SkipRender);
        g_skipRender        = g_cfg.SkipRender;
    g_forceGameSpeed    = ini->ReadInteger(S, "ForceGameSpeed", -1);
        ConfigureSimulationPacer(ini->ReadInteger(S, "MaxSimulationFps", 0));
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
        g_obsEnabled        = ini->ReadInteger(S, "Obs", 1);          // 0 = 只写存活旁路段（R5）
        g_obsFilter         = ini->ReadInteger(S, "ObsFilter", 0);
        g_obsRespectShroud  = ini->ReadInteger(S, "ObsRespectShroud", 0) != 0;
        g_enforceBaseAdjacency = ini->ReadInteger(S, "EnforceBaseAdjacency", 0) != 0;
        if (g_enforceBaseAdjacency)
            LogFmt("placement: EnforceBaseAdjacency=1 (native display proximity)");
        if (g_obsRespectShroud) g_obsFilter = 1;
        g_obsMaxEntities    = ini->ReadInteger(S, "ObsMaxEntities", kObsEntityCap);
        g_obsTerrain        = ini->ReadInteger(S, "ObsTerrain", 1);
        g_obsTerrainPeriod  = ini->ReadInteger(S, "ObsTerrainPeriod", 4);
        g_obsProduction     = ini->ReadInteger(S, "ObsProduction", 1);
        g_obsPlacementCandidates = ini->ReadInteger(S, "ObsPlacementCandidates", 1) != 0;
        g_obsProdDebug      = ini->ReadInteger(S, "ObsProdDebug", 0);
        g_produceStep       = ini->ReadInteger(S, "ProduceStep", 2);
        if (g_produceStep < 1) g_produceStep = 1;
        if (g_produceStep > 4) g_produceStep = 4;   // 4 = 手动驱动计时器（不碰 Unsuspend）
        LogFmt("config(SPAWN.INI): ProduceStep=%d (1=只排产 2=+主工厂/队列 3=+Unsuspend[危险] 4=手动驱动计时器)", g_produceStep);
        g_matchDetect       = ini->ReadInteger(S, "MatchDetect", 1);   // 0 = 关掉局身份检测
        g_placeScan         = ini->ReadInteger(S, "PlaceScan", 1);     // 0 = 关闭 canplace 查询
        g_placePerFrame     = ini->ReadInteger(S, "PlaceScanPerFrame", 8192);
        if (g_placePerFrame < 256) g_placePerFrame = 256;
        if (g_placePerFrame > 65536) g_placePerFrame = 65536;
        g_producePrecheck   = ini->ReadInteger(S, "ProducePrecheck", 0);  // 缺省 0（打开前先读该键上方注释的依据）
        g_orePerFrame       = ini->ReadInteger(S, "OrePerFrame", 4096);  // v10：矿格每帧评估格数
        if (g_orePerFrame < 64)    g_orePerFrame = 64;
        if (g_orePerFrame > 65536) g_orePerFrame = 65536;
        g_orePeriod         = ini->ReadInteger(S, "OrePeriod", 300);     // v10：扫完一遍后隔多少帧重扫（0 = 不重扫）
        g_sidebarProbe      = ini->ReadInteger(S, "SidebarProbe", 0);    // v11：原生侧栏枚举诊断
        g_tracePlay         = ini->ReadInteger(S, "TracePlay", 0);       // v11：手动操作追踪
        LogFmt("config(SPAWN.INI): TracePlay=%d (1 = 逐帧记录操作触发的变化)", g_tracePlay);
        LogFmt("config(SPAWN.INI): SidebarProbe=%d (1 = 每 300 帧枚举原生侧栏)", g_sidebarProbe);
        if (g_orePeriod < 0)     g_orePeriod = 0;
        if (g_orePeriod > 100000) g_orePeriod = 100000;
        // The explored inventory must refresh as units scout, even if a
        // diagnostic template requested a one-off full scan.
        if (g_obsRespectShroud && (g_orePeriod == 0 || g_orePeriod > 60)) g_orePeriod = 60;
        g_buildScan         = ini->ReadInteger(S, "BuildScan", 1);     // 0 = 关闭 canbuild 查询
        g_buildPerFrame     = ini->ReadInteger(S, "BuildScanPerFrame", 32);
        if (g_buildPerFrame < kBuildPerFrameMin) g_buildPerFrame = kBuildPerFrameMin;
        if (g_buildPerFrame > kBuildPerFrameMax) g_buildPerFrame = kBuildPerFrameMax;
        if (g_obsTerrainPeriod < 1) g_obsTerrainPeriod = 1;
        if (g_obsMaxEntities < 200) g_obsMaxEntities = 200;
        if (g_obsMaxEntities > (int)kObsEntityCap) g_obsMaxEntities = (int)kObsEntityCap;
        LogFmt("config(%s): Headless=%d HideUntilMatch=%d SkipRender=%d SkipLoadingScreen=%d MuteAll=%d MuteBeforeMatch=%d ObsFilter=%d HumanHouses=%d",
               g_configFile, g_cfg.Headless, g_hideUntilMatch, g_cfg.SkipRender, g_skipLoadingScreen, g_muteAll, g_muteBeforeMatch, g_obsFilter, g_cfg.HumanHouses);
        LogFmt("config(%s): ObsRespectShroud=%d OrePeriod=%ld", g_configFile,
               (int)g_obsRespectShroud, g_orePeriod);
        LogFmt("config(%s): ObsMaxEntities=%d entityCap=%d ObsTerrain=%d ObsTerrainPeriod=%d",
               g_configFile, g_obsMaxEntities, (int)kObsEntityCap, g_obsTerrain, g_obsTerrainPeriod);
        LogFmt("config(%s): NoWindow=%d NoSound=%d (IAT thunks=%d)", g_configFile, g_noWindow, g_noSound, g_iatPatched ? 1 : 0);
        LogFmt("config(%s): PlaceScan=%d PlaceScanPerFrame=%ld", g_configFile, g_placeScan, g_placePerFrame);
        LogFmt("config(%s): BuildScan=%d BuildScanPerFrame=%ld Obs=%d (0 = 只写存活旁路段)",
               g_configFile, g_buildScan, g_buildPerFrame, g_obsEnabled);
        LogFmt("config(%s): PauseEngineMode=%d PauseTest=%d PauseTestHoldMs=%d",
               g_configFile, g_pauseEngine, g_pauseTest, g_pauseTestHoldMs);
        LogFmt("config(%s): MaxSimulationFps=%d", g_configFile, g_maxSimulationFps);
    LogFmt("config(%s): PluginWaypointRoute=1", g_configFile);
        LogFmt("native-unit-queue v1: engine-owned waiting slots, append receipt state 5");
        LogFmt("native-aircraft-docks v1: build availability uses engine dock reservations");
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
    // v9（R5）：存活段在进程启动阶段就建立 —— 之后无论进不进局、主段开不开，
    // 外部都能用 Local\RA_r_live_<hash> 判断"这个进程还在不在推进"。
    EnsureLive();
    LiveTick(false, "handshake");
    return S_OK;
}

// ---- 入口点：打基础补丁 ----------------------------------------------------------------
// RA2 1.001 TechnoClass::RegisterDestruction's killer and house overloads:
// verified 51 55 56 8B F1 57 at each entry. These are separate from Phobos's
// interior killer-info hooks; ECX is the victim. Never change the game outcome.
DEFINE_HOOK_AGAIN(0x702D40, YRHook_ObserveDestruction, 0x6)
DEFINE_HOOK(0x703230, YRHook_ObserveDestruction, 0x6)
{
    GET(TechnoClass*, victim, ECX);
    if (g_campaignRewardTelemetry) {
        HouseClass const* attacker = nullptr;
        if (R->Origin() == 0x702D40u) {
            GET_STACK(TechnoClass const*, killer, 0x4);
            attacker = killer ? killer->Owner : nullptr;
        } else {
            attacker = R->Stack<HouseClass const*>(0x4);
        }
        ObserveCampaignDestruction(victim, attacker);
    }
    ObserveRegisteredDestruction(victim);
    return 0;
}

// BuildingClass::InfiltratedBy is reached only after the engine accepts an
// infantry infiltration. Phobos' wrapper calls this original entry directly.
DEFINE_HOOK(0x4571E0, YRHook_ObserveSpyInfiltration, 0x5)
{
    GET(BuildingClass*, building, ECX);
    GET_STACK(HouseClass*, infiltrator, 0x4);
    RecordSuccessfulSpyInfiltration(building, infiltrator);
    return 0;
}

DEFINE_HOOK(0x7CD810, YRHook_ExeRun, 0x9)
{
    LogFmt("ExeRun: applying %u raw patches", kRawPatchCount);
    InstallQuietPatches("exe-run");   // 游戏入口点：这里 gamemd.exe 一定已映射
    EnsureLive();                     // v9（R5）：存活段（幂等）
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

// ---- Ares 侧栏 cameo（MO）------------------------------------------------
// Ares 用 RulesExt::TabCameos[4]（DynamicVectorClass<CameoDataStruct>）替代 stock
// StripClass::Cameos 绘制；stock 字段在 MO 上为 0，所以必须找 Ares 的向量。
struct AresCameo
{
    int itemIndex;          // +0x00
    int itemType;           // +0x04
    unsigned char isAlt;    // +0x08
    unsigned char pad0[3];
    FactoryClass* currentFactory; // +0x0C
    unsigned int unknown10; // +0x10
    int progressValue;      // +0x14
    unsigned char progressChanged; // +0x18
    unsigned char pad1[3];
    unsigned char rest[0x34 - 0x1C];
};
struct AresCameoVec
{
    void* vtable;           // +0x00
    AresCameo* items;       // +0x04
    int capacity;           // +0x08
    unsigned char initialized; // +0x0C
    unsigned char allocated;   // +0x0D
    unsigned short pad0;       // +0x0E
    int count;              // +0x10
    int capacityIncrement;  // +0x14
};
static AresCameoVec* g_aresCameoVec = nullptr;
static int g_aresCameoFound = 0;

static bool AresCameoPlausible(AresCameoVec* v, uintptr_t moduleBase, size_t moduleSize)
{
    if (!v || !v->vtable || !v->initialized)
        return false;
    uintptr_t const vt = (uintptr_t)v->vtable;
    if (vt < moduleBase || vt >= moduleBase + moduleSize)
        return false;
    if (v->count < 0 || v->count > 75 || v->capacity < v->count)
        return false;
    if (v->count > 0) {
        uintptr_t const items = (uintptr_t)v->items;
        if (!items || (items >= moduleBase && items < moduleBase + moduleSize))
            return false;
        for (int i = 0; i < v->count; ++i) {
            AresCameo const& c = v->items[i];
            if (c.itemType < 0 || c.itemType > 40)
                return false;
            if (c.itemIndex < -1 || c.itemIndex > 3000)
                return false;
            if (c.progressValue < 0 || c.progressValue > 1000)
                return false;
        }
    }
    return true;
}

static void FindAresCameos()
{
    if (g_aresCameoFound)
        return;
    HMODULE const h = GetModuleHandleA("Ares.dll");
    if (!h)
        return;
    auto const dos = reinterpret_cast<IMAGE_DOS_HEADER*>(h);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE)
        return;
    auto const nt = reinterpret_cast<IMAGE_NT_HEADERS*>(reinterpret_cast<char*>(h) + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE)
        return;
    size_t const imageSize = nt->OptionalHeader.SizeOfImage;
    auto const sec = IMAGE_FIRST_SECTION(nt);
    for (int si = 0; si < nt->FileHeader.NumberOfSections; ++si) {
        if (!(sec[si].Characteristics & IMAGE_SCN_MEM_WRITE))
            continue;
        unsigned char* p = reinterpret_cast<unsigned char*>(h) + sec[si].VirtualAddress;
        unsigned char* const end = p + sec[si].Misc.VirtualSize;
        for (; p + sizeof(AresCameoVec) * 4 <= end; p += 4) {
            AresCameoVec* const v = reinterpret_cast<AresCameoVec*>(p);
            if (!AresCameoPlausible(&v[0], (uintptr_t)h, imageSize)
                || !AresCameoPlausible(&v[1], (uintptr_t)h, imageSize)
                || !AresCameoPlausible(&v[2], (uintptr_t)h, imageSize)
                || !AresCameoPlausible(&v[3], (uintptr_t)h, imageSize))
                continue;
            if (v[0].vtable != v[1].vtable || v[0].vtable != v[2].vtable || v[0].vtable != v[3].vtable)
                continue;
            if (v[0].count <= 0)
                continue;
            // 4 个 tab 的 cameo 数应与 stock SidebarClass::Tabs 的 CameoCount 一致；
            // stock 字段在 MO 上仍能读到正确的数量（3,0,0,0）。
            SidebarClass* const pSb = &SidebarClass::Instance;
            bool countsMatch = true;
            for (int t = 0; t < 4; ++t) {
                int cc = (pSb->Tabs[t].CameoCount > 0 && pSb->Tabs[t].CameoCount <= 75)
                             ? pSb->Tabs[t].CameoCount : 0;
                if (v[t].count != cc) { countsMatch = false; break; }
            }
            if (!countsMatch)
                continue;
            g_aresCameoVec = v;
            g_aresCameoFound = 1;
            LogFmt("ares-cameo: found vector at %08X counts=%d,%d,%d,%d items=%08X",
                   (unsigned)(uintptr_t)v, v[0].count, v[1].count, v[2].count, v[3].count,
                   (unsigned)(uintptr_t)v[0].items);
            FlushLog();
            return;
        }
    }
}

static int AresCameoReport(unsigned* addr, int counts[4], int* i1, int* t1, int* v1, unsigned* cf1)
{
    FindAresCameos();
    if (!g_aresCameoFound)
        return 0;
    if (addr) *addr = (unsigned)(uintptr_t)g_aresCameoVec;
    for (int i = 0; i < 4; ++i) counts[i] = g_aresCameoVec[i].count;
    if (g_aresCameoVec[0].count > 1) {
        AresCameo const& c = g_aresCameoVec[0].items[1];
        if (i1) *i1 = c.itemIndex;
        if (t1) *t1 = c.itemType;
        if (v1) *v1 = c.progressValue;
        if (cf1) *cf1 = (unsigned)(uintptr_t)c.currentFactory;
    }
    return 1;
}

static void RequestSidebarRepaint()
{
    SidebarClass& sb = SidebarClass::Instance;
    sb.SidebarNeedsRedraw = true;
    sb.SidebarBackgroundNeedsRedraw = true;
    for (int t = 0; t < 4; ++t) {
        sb.Tabs[t].AllowedToDraw = true;
        sb.Tabs[t].NeedsRedraw = true;
    }
}

static void TraceLogFmt(char const* fmt, ...)
{
    char buf[512]{};
    va_list ap;
    va_start(ap, fmt);
    _vsnprintf_s(buf, sizeof(buf), _TRUNCATE, fmt, ap);
    va_end(ap);
    lstrcatA(buf, "\r\n");
    char path[MAX_PATH]{};
    GetModuleFileNameA(nullptr, path, MAX_PATH);
    for (int i = (int)lstrlenA(path) - 1; i >= 0; --i) {
        if (path[i] == 92) { path[i + 1] = 0; break; }
    }
    lstrcatA(path, "yr_trace.log");
    HANDLE h = CreateFileA(path, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE,
                           nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h != INVALID_HANDLE_VALUE) {
        DWORD written = 0;
        WriteFile(h, buf, (DWORD)lstrlenA(buf), &written, nullptr);
        CloseHandle(h);
    }
}

static void TraceBuildingState(char const* tag, BuildingClass const* p, DWORD caller = 0, int mode = -1)
{
    auto const cell = CellClass::Coord2Cell(p->Location);
    TraceLogFmt("%s this=%08X frame=%ld uid=%lu type=%s cell=(%d,%d) own=%d caller=%08X "
                "mode=%d bstate=%d queued=%d build=%d actual=%d limbo=%d mission=%d next=%d status=%d stage=%d rate=%d",
                tag, (unsigned)(uintptr_t)p, *reinterpret_cast<long const*>(0xA8ED84u),
                (unsigned long)p->UniqueID, p->Type ? p->Type->ID : "?", (int)cell.X, (int)cell.Y,
                p->Owner == HouseClass::CurrentPlayer, (unsigned)caller, mode, p->BState, p->QueueBState,
                p->HasBuildUp, p->ActuallyPlacedOnMap, p->InLimbo, (int)p->CurrentMission, (int)p->QueuedMission, p->MissionStatus,
                p->Animation.Value, p->Animation.Rate);
}

DEFINE_HOOK(0x443860, YRHook_Trace_Unlimbo, 6)
{
    BuildingClass* const p = reinterpret_cast<BuildingClass*>(R->ECX());
    if (p) TraceBuildingState("unlimbo", p, R->Stack<DWORD>(0));
    return 0;
}

DEFINE_HOOK(0x445F80, YRHook_Trace_Place, 5)
{
    BuildingClass* const p = reinterpret_cast<BuildingClass*>(R->ECX());
    if (p) TraceBuildingState("place", p, R->Stack<DWORD>(0));
    return 0;
}

DEFINE_HOOK(0x442CCF, YRHook_Trace_HasBuildUp, 7)
{
    BuildingClass* const p = reinterpret_cast<BuildingClass*>(R->ESI());
    if (p) TraceBuildingState("set-build-up", p);
    return 0;
}

DEFINE_HOOK(0x446A6E, YRHook_Trace_ActualPlaced, 7)
{
    BuildingClass* const p = reinterpret_cast<BuildingClass*>(R->EBP());
    if (p) TraceBuildingState("set-actual", p);
    return 0;
}

DEFINE_HOOK(0x447780, YRHook_Trace_BeginMode, 6)
{
    BuildingClass* const p = reinterpret_cast<BuildingClass*>(R->ECX());
    int const mode = R->Stack<int>(0x4);
    if (p) TraceBuildingState("begin-mode", p, R->Stack<DWORD>(0), mode);
    return 0;
}

typedef bool (__fastcall *TraceBoolFn)(void*);

DEFINE_HOOK(0x44D655, YRHook_Trace_UnlimboBranch1, 5)
{
    bool const r = reinterpret_cast<TraceBoolFn>(0x65ae30)(reinterpret_cast<void*>(R->ECX()));
    TraceLogFmt("unlimbo-branch1 this=%08X r=%d", (unsigned)R->ECX(), r ? 1 : 0);
    R->EAX(r ? 1 : 0);
    return 0x44D65A;
}

DEFINE_HOOK(0x44D664, YRHook_Trace_UnlimboBranch2, 5)
{
    bool const r = reinterpret_cast<TraceBoolFn>(0x50b730)(reinterpret_cast<void*>(R->ECX()));
    TraceLogFmt("unlimbo-branch2 owner=%08X r=%d", (unsigned)R->ECX(), r ? 1 : 0);
    R->EAX(r ? 1 : 0);
    return 0x44D669;
}

DEFINE_HOOK(0x44D66D, YRHook_Trace_UnlimboBranch3, 8)
{
    DWORD const lhs = R->EDI();
    DWORD const rhs = *reinterpret_cast<DWORD*>(R->ESI() + 0x21c);
    TraceLogFmt("unlimbo-branch3 edi=%08X owner=%08X eq=%d", lhs, rhs, lhs == rhs ? 1 : 0);
    return (lhs != rhs) ? 0x44D690 : 0x44D675;
}

typedef void (__thiscall *TracePlaceFn)(void*, unsigned char);

// 0x44D686 是 Unlimbo 内部的 push 0 / mov ecx,esi / call [eax+0x4dc]（10 字节）。
// 自动 place 时跳过这次提前 Place，让引擎走后面的正常 mission/buildup 路径。
DEFINE_HOOK(0x44D686, YRHook_AutoUnlimbo_SkipEarlyPlace, 0xA)
{
    auto* const building = reinterpret_cast<BuildingClass*>(R->ESI());
    if (building && building == g_autoUnlimbo) {
        g_autoUnlimbo = nullptr;
        TraceBuildingState("auto-skip-early-place", building);
        return 0x44D690;
    }
    TracePlaceFn const fn = *reinterpret_cast<TracePlaceFn*>(R->EAX() + 0x4dc);
    fn(building, 0);
    return 0x44D690;
}

static bool IsLiveFactory(FactoryClass* pF)
{
    if (!pF)
        return false;
    for (auto const& cur : FactoryClass::Array) {
        if (cur == pF)
            return true;
    }
    return false;
}

static bool FactoryStillShowsCameo(FactoryClass* pF)
{
    if (!pF)
        return false;
    if (pF->Object) {
        // 建筑仍在 limbo = 正在生产/已完工待放，cameo 要保留进度与“就绪”；
        // 已落地（InLimbo=0）的残留 Object 才算过期。
        if (pF->Object->WhatAmI() == AbstractType::Building && !pF->Object->InLimbo)
            return false;
        return true;
    }
    // 生产开始后的一段时间内 FactoryClass::Object 可能仍为空（对象要到完工才挂上），
    // 但 Production.Value 已在 1..53 之间推进；这段必须保留 cameo，否则建造进度动画会消失。
    if (pF->Production.Value > 0 && pF->Production.Value < 54)
        return true;
    return pF->QueuedObjects.Count > 0;
}

// 在 stock cameo 绘制读取 CurrentFactory 之前，把“工厂已空”的 stock BuildType 清掉。
// Ares 的 RulesExt::TabCameos 只是绘制源；stock TabDataStruct 仍会被绘制代码读取。
//
// 注意 0x6A9812 的原指令是 `mov ecx,[ecx+0x64]`：BuildType* 在 **ECX**，不是 EAX。
// 旧实现误读 EAX，把任意值当成 BuildType*，再解引用 +0x64 得到野指针
// （战役实测 EAX=0x90C3C033，崩溃于 FactoryClass 读取）。
DEFINE_HOOK(0x6A9812, YRHook_CameoDraw_ClearStockFactory, 0x5)
{
    if (!g_obs || !g_obs->in_match)
        return 0;
    char* const e = reinterpret_cast<char*>(R->ECX());
    if (!e || IsBadReadPtr(e, 0x70))
        return 0;
    FactoryClass* const f = *reinterpret_cast<FactoryClass**>(e + 0x64);
    // 失效/野工厂指针直接清；仍存活的工厂只在“确实没有产物、队列为空”时清。
    if (f && (!IsLiveFactory(f) || !FactoryStillShowsCameo(f))) {
        *reinterpret_cast<FactoryClass**>(e + 0x64) = nullptr;
        *reinterpret_cast<long*>(e + 0x68) = 0;   // unknown_10 / ready flag
        *reinterpret_cast<long*>(e + 0x6C) = 0;   // Progress.Value
    }
    return 0;
}

static bool AresCameoClearIdle()
{
    FindAresCameos();
    if (!g_aresCameoFound)
        return false;
    bool changed = false;
    for (int t = 0; t < 4; ++t) {
        AresCameoVec& v = g_aresCameoVec[t];
        for (int i = 0; i < v.count; ++i) {
            AresCameo& c = v.items[i];
            FactoryClass* const cf = c.currentFactory;
            bool live = false, active = false;
            if (cf) {
                for (auto const& pF : FactoryClass::Array) {
                    if (pF == cf) {
                        live = true;
                        active = FactoryStillShowsCameo(pF);
                        break;
                    }
                }
            }
            if (!live || !active) {
                if (c.currentFactory || c.progressValue != 0 || c.unknown10 != 0) {
                    c.currentFactory = nullptr;
                    c.unknown10 = 0;
                    c.progressValue = 0;
                    c.progressChanged = 0;
                    changed = true;
                }
            }
        }
    }
    return changed;
}

// TabCameoListClass::Draw 入口（0x6A956E，7 字节 = push ebx/ebp/edi + mov byte [esi+0x3c],0）。
// 必须在这里清，而不是 SidebarClass::Draw 之后：cameo 的实际绘制发生在 SidebarClass::Draw 之前/内部。
DEFINE_HOOK(0x6A956E, YRHook_CameoDrawEntry_ClearAres, 0x7)
{
    if (g_obs && g_obs->in_match)
        AresCameoClearIdle();
    return 0;
}

// 侧栏“等待”最终兜底：在 SidebarClass::Draw（0x6A6C30）前，把本机玩家
// “无产物、无队列却仍处于 IsSuspended/已完工”的工厂强制归零，并清掉指向它的 cameo。
// 根因是引擎/扩展在 place 落地后会把同一工厂重新写成 susp=1、Value=54；SetObject/Suspend
// 都没有被调用（实测计数为 0），因此只能在绘制前覆盖状态。
DEFINE_HOOK(0x6A6C30, YRHook_SidebarDraw_ClearWaiting, 0x9)
{
    // 只在局内跑：主菜单/载入阶段 SidebarClass 与 FactoryClass::Array 尚未建立，
    // 提前访问会触发 Fatal Error（实测 2026-10-20）。
    ++g_drawCalls;
    if (!g_obs || !g_obs->in_match)
        return 0;
    HouseClass* const me = HouseClass::CurrentPlayer;
    if (!me)
        return 0;
    bool changed = false;
    for (auto const& pF : FactoryClass::Array) {
        if (!pF || pF->Owner != me)
            continue;
        if (pF->Object || pF->QueuedObjects.Count > 0)
            continue;                       // 正在生产/排队：保留
        if (pF->IsSuspended || pF->Production.Value != 0) {
            pF->IsSuspended = false;
            pF->IsManual = false;
            pF->OnHold = false;
            pF->Production.Value = 0;
            pF->Production.Rate = 0;
            pF->Production.Step = 1;
            pF->Production.HasChanged = false;
            pF->Production.Timer.Stop();
            changed = true;
        }
    }
    SidebarClass* const pSb = &SidebarClass::Instance;
    for (int t = 0; t < 4; ++t) {
        StripClass& stc = pSb->Tabs[t];
        int const cc = (stc.CameoCount > 0 && stc.CameoCount <= 75) ? stc.CameoCount : 0;
        for (int ci = 0; ci < cc; ++ci) {
            BuildType& bt = stc.Cameos[ci];
            FactoryClass* const cf = bt.CurrentFactory;
            // BuildType::CurrentFactory 可能残留已析构的工厂指针；先验证它仍在
            // FactoryClass::Array 中，再解引用。战役里这条路径同样会被绘制触发。
            bool const invalidFactory = cf && !IsLiveFactory(cf);
            bool const idleFactory = cf && !invalidFactory && cf->Owner == me && !cf->Object
                                     && cf->QueuedObjects.Count == 0;
            if (invalidFactory || idleFactory || (!cf && bt.Progress.Value >= 54)) {
                if (bt.CurrentFactory || bt.Progress.Value != 0) {
                    bt.CurrentFactory = nullptr;
                    bt.Progress.Value = 0;
                    bt.Progress.Rate = 0;
                    bt.Progress.HasChanged = false;
                    bt.Progress.Timer.Stop();
                    stc.NeedsRedraw = true;
                    RequestSidebarRepaint();
                    changed = true;
                }
            }
        }
    }
    // Ares 的侧栏绘制用的是 RulesExt::TabCameos，而不是 stock StripClass::Cameos。
    // 找到该向量后，把“已无产物/无队列的工厂”或“已失效工厂指针”从 cameo 上摘掉，
    // 否则 Ares 会继续按 CurrentFactory 画“等待/0%”。
    FindAresCameos();
    if (g_aresCameoFound) {
        for (int t = 0; t < 4; ++t) {
            AresCameoVec& v = g_aresCameoVec[t];
            for (int i = 0; i < v.count; ++i) {
                AresCameo& c = v.items[i];
                FactoryClass* const cf = c.currentFactory;
                bool live = false, active = false;
                if (cf) {
                    for (auto const& pF : FactoryClass::Array) {
                        if (pF == cf) {
                            live = true;
                            active = FactoryStillShowsCameo(pF);
                            break;
                        }
                    }
                }
                if (!live || !active) {
                    if (c.currentFactory || c.progressValue != 0 || c.unknown10 != 0) {
                        c.currentFactory = nullptr;
                        c.unknown10 = 0;
                        c.progressValue = 0;
                        c.progressChanged = 0;
                        changed = true;
                    }
                }
            }
        }
    }
    if (changed && g_ctrl && (g_ctrl->currentFrame % 30) == 0)
        LogFmt("sidebar-draw: cleared waiting factory/cameo at frame %ld", (long)g_ctrl->currentFrame);
    return 0;
}

// 诊断：记录 FactoryClass::Suspend/Unsuspend/StartProduction 的调用。
// Suspend 入口 5 字节 = mov al,[ecx+0x70] + xor edx,edx，刚好两条完整指令。
DEFINE_HOOK(0x4C9E60, YRHook_Suspend_Probe, 0x5)
{
    ++g_suspendCalls;
    if (R->Stack<DWORD>(0x4))
        ++g_suspendManual;
    g_suspendCaller = (long)R->Stack<DWORD>(0x0);
    if (g_ctrl) g_suspendLastFrame = g_ctrl->currentFrame;
    return 0;
}

// SetObject 入口 4 字节 = sub esp,0xc + push esi。
DEFINE_HOOK(0x4C9E10, YRHook_SetObject_Probe, 0x6)
{
    ++g_setObjectCalls;
    return 0;
}

// Unsuspend 入口 6 字节 = sub esp,0xc + push esi + mov esi,ecx。
DEFINE_HOOK(0x4C9EA0, YRHook_Unsuspend_Probe, 0x6)
{
    ++g_unsuspendCalls;
    return 0;
}

// StartProduction 入口 4 字节 = push esi + mov esi,ecx + push edi。
DEFINE_HOOK(0x4CA5A0, YRHook_StartProduction_Probe, 0x7)
{
    ++g_startProdCalls;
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
    ++g_completedCalls;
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
    EnsureLive();   // v9（R5）：存活段尽早建立——主段可以关（Obs=0），存活段一直在
    EnsureObs();
    LiveTick(false, "settings loaded");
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

#include "human_demo.inc"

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
            LiveTick(false, nullptr);   // v9（R2）：引擎暂停期间主段冻结，存活段照写（原因=paused）
            return 0;
        }
        // 跳帧模式（默认）：维持消息泵与计时（等价 Phobos FrameStepMainLoop 的 CallBack），
        // 但不执行帧体；Sleep(1) 避免忙等把一个核跑满（8 实例时尤其重要）。
        PauseSelfTestTick();
        Game::CallBack();
        Sleep(1);
        LiveTick(false, nullptr);       // v9（R2）：跳帧暂停下主段不更新，存活段照写（原因=paused）
        return 0x55DEDB;
    }
    if (g_enginePaused && g_pauseTest == 0)
        EngineUnpause("ctrl paused=0");
    PauseSelfTestTick();   // 引擎暂停自测（仅 PauseTest>0 时动作）
    // Human demonstrations must contain only local player orders. The shared
    // pause fields above remain available to start the recorder before play.
    if (!g_humanDemo)
        ProcessCommands();     // 本帧会执行：先消费训练侧命令（在游戏主线程上）
    return 0;
}

#include "campaign_result.inc"

DEFINE_HOOK_AGAIN(0x55D871, YRHook_FrameStep_End, 0x6)
DEFINE_HOOK_AGAIN(0x55DEC1, YRHook_FrameStep_End, 0x6)
DEFINE_HOOK(0x55DED5, YRHook_FrameStep_End, 0x6)
{
    bool frameAdvanced = false;
    if (g_ctrl) {
        // 只有"真正跑完一帧游戏逻辑"才计数：引擎暂停（Scenario+0x62C != 0）期间主循环仍会走到帧尾，
        // 但那不是一帧游戏；若照数会给训练侧造成"暂停了帧号还在涨"的假象（含脚本暂停/影片暂停/失焦暂停）。
        if (PauseRefCount() <= 0) {
            if (g_ctrl->steps > 0)
                g_ctrl->steps--;
            g_ctrl->framesRan++;
            if (g_maxSimulationFps)
                frameAdvanced = *reinterpret_cast<volatile long*>(0xA8ED84u) > g_ctrl->currentFrame;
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
    TankRoundResetFrameEnd();
    WriteObs();          // 帧边界快照（实体/头部/生产/支援技能）
    WriteTerrain(false); // v6：地形区（按 ObsTerrainPeriod 节流；换图立即全写）
    // v9（R2/R5）：存活段心跳。mainWrote = 主段这一帧真的写了（Obs=0/映射失败时为 0，原因自动填上）
    LiveTick(g_obs != nullptr, nullptr);
    EnsureCampaignResultStream();
    PaceCompletedSimulationFrame(frameAdvanced);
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

        // SetFactory 探测：记录引擎给建筑设置 FactoryClass 的真实调用现场。
        // 目的：拿到参数形态后，我们照同样形态调用，而不是自己拼装工厂（自己 new 会被引擎回收）。
        // SetFactory 探测 hook 已停用（2026-10-18 实测）：
        // naked thunk 里 push 0x43B745 / ret 与原始返回地址叠加，破坏栈平衡，
        // 导致主循环卡死（帧计数停住）。参数形态已经从一次成功运行中取到，见文档 §11.8，
        // 因此不再需要常驻 hook。
        LogFmt("setfactory-probe: disabled (removed; see docs/neko-sidebar-comparison.md §11.8)");
    }
    FlushLog();
    return 0;
}

// ---- DLL 入口：退出时写下最后一条存活状态（v9 / 需求 R2）------------------------------------
// R2 要求"停更必须说明原因"。进程退出是最常见的停更：共享内存在最后一个句柄关闭时销毁，
// 但若读侧仍持句柄，页面会继续可读而内容是**陈旧的**——这里留下 reason=exiting 的最后一条，
// 让"读到陈旧页面"的读侧也能分清"游戏退出了"而不是"写侧卡死了"。
// 注意：进程终止（lpReserved != NULL）时地址空间正在拆，只做最小写入，不读引擎对象。
static void LiveMarkExit()
{
    if (!g_live)
        return;
    g_live->seq += 1;          // 奇：写入中
    g_live->writer += 1;
    g_live->tick = (long)GetTickCount();
    g_live->state = 0;         // 主段不再更新
    g_live->reason = kLive_Exiting;
    g_live->seq += 1;          // 偶：稳定
}

extern "C" BOOL APIENTRY DllMain(HMODULE hModule, DWORD reason, LPVOID lpReserved)
{
    if (reason == DLL_PROCESS_DETACH) {
        LiveMarkExit();
        if (g_plans)
            UnmapViewOfFile(g_plans);
        if (g_planMapping)
            CloseHandle(g_planMapping);
        if (g_simulationTimer)
            CloseHandle(g_simulationTimer);
        if (!lpReserved)          // 正常 FreeLibrary/线程结束路径下可以安全落盘日志
            FlushLog();
    }
    return TRUE;
}
