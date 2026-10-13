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
#include <Memory.h>

namespace {

void LogFmt(char const* fmt, ...);   // 前向声明：EnsureCtrl 早于其定义使用
void FlushLog();                    // 同上：ProcessCommands 早于其定义使用

// ---- 控制块（每实例一份命名共享内存；训练侧读写，无需逐帧文件 IO）--------------------
// 训练侧命令（写入槽位后 cmd_write++；DLL 执行后 cmd_done++）
struct CtrlCommand
{
    long seq;        // 非 0 表示该槽有效
    long opcode;     // 1=move(格坐标 p1,p2) 2=attack(p1=目标实体 id) 3=stop 4=deploy
    long entity_id;  // 执行者实体 id
    long p1, p2;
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
    volatile long cmd_err;      // 最近一次命令执行错误码
    CtrlCommand cmds[16];       // 命令环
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
        g_ctrl->version = 2;
    }
    LogFmt("ctrl: shared memory '%s' ready (paused=%ld steps=%ld)", g_ctrlName, g_ctrl->paused, g_ctrl->steps);
}

// ---- 观测快照（帧边界写入；seqlock：seq 奇=写入中，偶=稳定）-------------------------
// 类型目录条目（训练侧用 hash 指代类型，名称对照写在 yr_hook.log）
struct ObsTypeEntry
{
    long hash;
    long kind;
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
};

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
    ObsTypeEntry types[512];     // 类型目录：{hash, kind}（kind 1=建筑 2=载具 3=步兵 4=空军）
    volatile long obs_house_count;
    ObsHouse obs_houses[8];      // 逐房经济（受控玩家可多于一房）
    ObsEntity entities[200];     // 实体表（帧边界重写）
};
static const unsigned int kObsMagic = 0x4F724152u;  // "RArO"
ObsBlock* g_obs = nullptr;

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
        g_obs->version = 1;
    }
    LogFmt("obs: shared memory '%s' ready", name);
}

// ---- 实体身份表（指针 -> 局内稳定 id）------------------------------------------------
static const int kMaxEntities = 200;
static const int kEntTableSize = 512;
void* g_entPtr[kEntTableSize] = {nullptr};
long  g_entId[kEntTableSize] = {0};
int   g_entUsed = 0;
long  g_nextEntityId = 1;
long  g_entMatchId = -1;

void ResetEntityTable()
{
    memset(g_entPtr, 0, sizeof(g_entPtr));
    memset(g_entId, 0, sizeof(g_entId));
    g_entUsed = 0;
    g_nextEntityId = 1;
}

long EntityIdFor(void* ptr)
{
    if (!ptr)
        return 0;
    for (int i = 0; i < g_entUsed; ++i) {
        if (g_entPtr[i] == ptr)
            return g_entId[i];
    }
    if (g_entUsed >= kEntTableSize)
        return 0;
    g_entPtr[g_entUsed] = ptr;
    g_entId[g_entUsed] = g_nextEntityId++;
    ++g_entUsed;
    return g_entId[g_entUsed - 1];
}

void* EntityPtrFor(long id)
{
    if (id <= 0)
        return nullptr;
    for (int i = 0; i < g_entUsed; ++i) {
        if (g_entId[i] == id)
            return g_entPtr[i];
    }
    return nullptr;
}

static int g_humanHouses = 1;   // 运行期值（配置区在文件后方，避免移动定义）
static int g_headless = 0;
static int g_skipRender = 0;
static int g_fixedSeed = 0;          // >0 = 固定种子（确定性实验）：钉住 Game::Seed 与场景 RNG
static int g_probeBeginProd = 0;     // 1 = 记录 BeginProduction 的实参（学习生产语义，不改变行为）
static int g_skipIntroBranch = 0;    // 1 = InitIntro 分支跳过（0x52CB50 -> 0x52CB6E）：去掉 Intro/EA_WWLOGO
static int g_skipLogoLoad = 0;       // 1 = InitGame 的 logo+载入画面跳过（0x52C5E0 -> 0x52C5F8）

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

// ---- 跳过绘制：把 TacticalClass::Render(0x6D3D10) 的 vtable 槽位换成桩函数 -----------------
// 依据：TacticalClass::Instance 是 0x887324 处的指针；游戏无 BaseReloc，vtable 里存的就是绝对地址。
// 桩函数用 __stdcall + 与 Render(DSurface*, bool, int) 相同的栈参数个数，栈清理约定由编译器保证。
// 注意：只跳过"画战术视图"这一层，逻辑（Game::CallBack 等）不受影响；必须通过"绘制开/关逐帧对照"验证。
// TacticalClass::Render 不是虚函数（3 个直接调用点：0x4F44DF / 0x4F44F4 / 0x4F4515）。
// 调用形态：mov ecx,[0x887324]; push arg×3; call 0x6D3D10 → __thiscall，被调方清 12 字节栈。
// 因此入口改为 "ret 0xC"（C2 0C 00）即可安全短路整帧战术视图绘制。
static const unsigned char kRenderPrologue[5] = { 0x81, 0xEC, 0xF4, 0x00, 0x00 };   // sub esp,0xF4
static const unsigned char kRenderStub5[5] = { 0xC2, 0x0C, 0x00, 0x90, 0x90 };      // ret 12; nop; nop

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
        LogFmt("headless: own visible top-level window not found yet (will retry)");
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
    CloseHandle(h);
}

// 只在帧边界调用：写完 seq 为偶数，读侧用 seqlock 模式取一致快照
void WriteObs()
{
    if (!g_obs)
        return;
    g_obs->seq = (g_obs->seq | 1) + 1;      // 变奇：开始写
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

    if (g_headless) {
        ApplyHeadless();
        Game::IsFocused = true;      // 无画面时强制保持聚焦，防止失焦暂停
    }
    if (g_skipRender)
        InstallRenderStub();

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
        o.power_output = h->PowerOutput;
        o.power_drain = h->PowerDrain;
        o.units = h->OwnedUnits;
        o.buildings = h->OwnedBuildings;
        o.infantry = h->OwnedInfantry;
        o.aircraft = h->OwnedAircraft;
        o.defeated = h->Defeated ? 1 : 0;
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
                if (!pT || tn >= 512)
                    continue;
                long h = (long)Fnv1a(pT->Name);
                g_obs->types[tn].hash = h;
                g_obs->types[tn].kind = kind;
                ++tn;
                LogFmt("catalog: %ld %ld %s", h, kind, pT->Name);
            }
        };
        addTypes(BuildingTypeClass::Array, 1);
        addTypes(UnitTypeClass::Array, 2);
        addTypes(InfantryTypeClass::Array, 3);
        addTypes(AircraftTypeClass::Array, 4);
        g_obs->type_count = tn;
        LogFmt("catalog: end (count=%d)", tn);
        FlushLog();
        WriteCatalogFile();
    }
    int n = 0;
    auto& arr = TechnoClass::Array;
    for (int i = 0; i < arr.Count && n < kMaxEntities; ++i) {
        TechnoClass* pT = arr.GetItem(i);
        if (!pT || pT->InLimbo)
            continue;
        ObsEntity& e = g_obs->entities[n];
        e.id = EntityIdFor(pT);
        if (!e.id)
            continue;
        e.whatami = (long)pT->WhatAmI();
        // 类型标识用类型名哈希（不依赖内部索引表，重开/换版本都稳定可读）
        e.type_index = pT->GetType() ? (long)Fnv1a(pT->GetType()->Name) : -1;
        e.house = pT->Owner ? (long)pT->Owner->ArrayIndex : -1;
        CoordStruct crd = pT->GetCoords();
        e.x = crd.X; e.y = crd.Y; e.z = crd.Z;
        e.health = pT->Health;
        e.mission = 0;   // 当前任务字段（MissionClass 内部成员）暂不导出，见 roadmap 第 3 日
        e.is_building = (pT->WhatAmI() == AbstractType::Building) ? 1 : 0;
        e.target_id = pT->Target ? EntityIdFor(pT->Target) : 0;
        ++n;
    }
    g_obs->entity_count = n;

    g_obs->seq = g_obs->seq & ~1L;          // 变偶：完成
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
        CtrlCommand const c = g_ctrl->cmds[idx];
        long err = 0;
        // 无执行者实体的命令（produce）：先处理，避免被实体查找拦下
        if (c.opcode == 5) {
            TechnoTypeClass* pType = FindTypeByHash(c.p1);
            HouseClass* pOwner = (c.p2 >= 0 && c.p2 < HouseClass::Array.Count)
                                     ? HouseClass::Array.GetItem((int)c.p2)
                                     : HouseClass::CurrentPlayer;
            if (!pType) {
                err = 7;                    // 类型不存在
            } else if (!pOwner) {
                err = 8;                    // 找不到房
            } else {
                // 先用游戏自己的查找（等价侧栏逻辑），再看其 FactoryClass 是否就绪
                BuildingClass* pFound = pType->FindFactory(false, true, true, pOwner);
                LogFmt("produce-probe: FindFactory -> %s (FactoryPlants=%d FactoryArray=%d)",
                       pFound && pFound->Type ? pFound->Type->Name : "(null)",
                       pOwner->FactoryPlants.Count, FactoryClass::Array.Count);
                if (pFound && pFound->Factory)
                    LogFmt("produce-probe: found building has Factory ptr=%08X", (unsigned)(uintptr_t)pFound->Factory);
                FlushLog();

                // 生产建筑判定与游戏自身一致：建筑的 Type->Factory == 被生产物的 AbstractType
                FactoryClass* pFactory = nullptr;
                for (auto const& pBld : pOwner->Buildings) {
                    if (pBld && pBld->Type && pBld->Type->Factory == pType->WhatAmI()
                        && pBld->Type->Naval == pType->Naval && pBld->Factory) {
                        pFactory = pBld->Factory;
                        break;
                    }
                }
                if (!pFactory)
                    pFactory = pOwner->GetPrimaryFactory(pType->WhatAmI(), pType->Naval, BuildCat::DontCare);
                if (!pFactory) {
                    LogFmt("produce-miss: house=%d buildings=%d want=(whatami=%d naval=%d) [%s]",
                           pOwner->ArrayIndex, pOwner->Buildings.Count, (int)pType->WhatAmI(), (int)pType->Naval, pType->Name);
                    for (auto const& pBld : pOwner->Buildings) {
                        if (pBld && pBld->Type)
                            LogFmt("   have: %s factory=%d naval=%d hasFactoryPtr=%d",
                                   pBld->Type->Name, (int)pBld->Type->Factory, (int)pBld->Type->Naval, pBld->Factory ? 1 : 0);
                    }
                    FlushLog();
                }
                if (!pFactory) {
                    err = 9;                // 没有对应生产建筑
                } else if (!pFactory->DemandProduction(pType, pOwner, false)) {
                    err = 10;               // 排产被拒（资金/前置/上限）
                } else {
                    LogFmt("produce: house %d -> %s (hash=%ld)", pOwner->ArrayIndex, pType->Name, c.p1);
                    FlushLog();
                }
            }
            g_ctrl->cmd_err = err;
            g_ctrl->cmd_done++;
            continue;
        }
        TechnoClass* pT = reinterpret_cast<TechnoClass*>(EntityPtrFor(c.entity_id));
        if (!pT || !StillInGame(pT)) {
            err = 1;                        // 实体不存在/已消失（训练侧应视为命令失败）
        } else {
            switch (c.opcode) {
            case 1: {                       // move：目标格坐标
                CellStruct cs{ (short)c.p1, (short)c.p2 };
                CellClass* pCell = MapClass::Instance.TryGetCellAt(cs);
                if (pCell)
                    pT->SetDestination(pCell, true);
                else
                    err = 2;
                break;
            }
            case 2: {                       // attack：目标实体
                TechnoClass* pTarget = reinterpret_cast<TechnoClass*>(EntityPtrFor(c.p1));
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
        g_ctrl->cmd_err = err;
        g_ctrl->cmd_done++;
    }
}

char g_log[32768];
unsigned int g_logLen = 0;

void LogFmt(char const* fmt, ...)
{
    if (g_logLen >= sizeof(g_log) - 2)
        return;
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
    OutputDebugStringA(fmt);
}

void FlushLog()
{
    char path[MAX_PATH]{};
    if (!GetModuleFileNameA(nullptr, path, MAX_PATH))
        return;
    for (int i = (int)lstrlenA(path) - 1; i >= 0; --i) {
        if (path[i] == 92) { path[i + 1] = 0; break; }
    }
    lstrcatA(path, "yr_hook.log");
    HANDLE h = CreateFileA(path, GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE)
        return;
    DWORD written = 0;
    WriteFile(h, g_log, g_logLen, &written, nullptr);
    CloseHandle(h);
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
void LoadSpawnConfig()
{
    CCINIClass* ini = CCINIClass::LoadINIFile("SPAWN.INI");
    if (!ini) {
        LogFmt("spawn: no SPAWN.INI in game directory -> normal menu flow");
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
        g_fixedSeed         = g_cfg.Seed;   // >0 时启用确定性播种
        g_probeBeginProd    = ini->ReadInteger(S, "ProbeBeginProd", 0);
        g_skipIntroBranch   = ini->ReadInteger(S, "SkipIntro", 0);
        g_skipLogoLoad      = ini->ReadInteger(S, "SkipLogoLoad", 0);
        LogFmt("config: Headless=%d HumanHouses=%d", g_cfg.Headless, g_cfg.HumanHouses);
        char buf[256] = "";
        ini->ReadString(S, "Name", "", buf, sizeof(buf));
        if (buf[0])
            MultiByteToWideChar(CP_UTF8, 0, buf, -1, g_cfg.Name, 20);
        g_cfg.Enabled = true;
    }
    ini->ReadInteger("Multi1", "SpawnLocations", g_cfg.SpawnLocations);
    CCINIClass::UnloadINIFile(ini);
    LogFmt("spawn: SPAWN.INI loaded: Scenario=%s Side=%d Color=%d Credits=%d AIPlayers=%d AIDifficulty=%d GameSpeed=%d Seeds=%d",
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

    // [6] 玩家节点（离线单机只注册 1 个 -> PlayerCount==1 -> Skirmish 分支）
    NodeNameType* node = GameCreate<NodeNameType>();
    if (!node) {
        LogFmt("spawn: GameCreate<NodeNameType> failed");
        return false;
    }
    NodeNameType::Array.AddItem(node);
    wcscpy_s(node->Name, g_cfg.Name);
    node->Country = g_cfg.Side;
    node->Color   = g_cfg.Color;
    node->Time    = -1;
    Game::PlayerCount = NodeNameType::Array.Count;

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
    const bool ok = ScenarioClass::StartScenario(scenarioName, false, -1);
    if (ok && g_ctrl) {
        // 局身份：每次开局重新生成；旧局标识对训练侧立即失效
        unsigned long m = GetTickCount() ^ (unsigned long)GetCurrentProcessId() ^ (unsigned long)(g_ctrl->currentFrame << 7);
        m = m * 2654435761u + 12345u;
        g_ctrl->matchId = (long)(m & 0x7FFFFFFF);
        g_ctrl->seed = Game::Seed;
        g_ctrl->startFrame = *reinterpret_cast<volatile long*>(0xA8ED84u);
        g_ctrl->inMatch = 1;
        LogFmt("spawn: match identity: id=%ld seed=%ld startFrame=%ld", g_ctrl->matchId, g_ctrl->seed, g_ctrl->startFrame);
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

extern "C" __declspec(dllexport) HRESULT __cdecl SyringeHandshake(SyringeHandshakeInfo* pInfo)
{
    if (!pInfo)
        return E_POINTER;
    if (pInfo->exeFilesize != kGameFileSize || pInfo->exeCRC != kGameCrc32 || pInfo->exeTimestamp != kGameTimestamp) {
        if (pInfo->Message && pInfo->cchMessage > 0)
            _snprintf_s(pInfo->Message, pInfo->cchMessage, _TRUNCATE,
                        "not the expected YR 1.001 build (size=%u crc=%08X ts=%08X)",
                        pInfo->exeFilesize, pInfo->exeCRC, pInfo->exeTimestamp);
        return S_FALSE;
    }
    LogFmt("handshake OK: size=%u crc=%08X ts=%08X", (unsigned)pInfo->exeFilesize, (unsigned)pInfo->exeCRC, (unsigned)pInfo->exeTimestamp);
    LogFmt("SyringeEx features: ESP=%d ZF=%d Reladdr=%d", (int)SyringeFeatures::ESPModification,
           (int)SyringeFeatures::ZFPreservation, (int)SyringeFeatures::ReladdrInstructionFixup);
    return S_OK;
}

// ---- 入口点：打基础补丁 ----------------------------------------------------------------
DEFINE_HOOK(0x7CD810, YRHook_ExeRun, 0x9)
{
    LogFmt("ExeRun: applying %u raw patches", kRawPatchCount);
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

// ---- 设置加载点：读 SPAWN.INI ----------------------------------------------------------
DEFINE_HOOK(0x6BC0D7, YRHook_WinMain_LoadSettings, 0x5)
{
    LogFmt("milestone: WinMain_LoadSettings reached");
    LoadSpawnConfig();
    EnsureCtrl();
    EnsureObs();
    return 0;
}

// ---- 第 2 日：主循环帧边界（暂停 / 按步推进）------------------------------------------
// 生态依据：Phobos src/Commands/FrameByFrame.cpp DEFINE_HOOK(0x55D360, MainLoop_FrameStep_Begin, 0x5)
//   暂停时跳到帧尾 0x55DEDB（跳过帧体）；帧尾三处（0x55D871/0x55DEC1/0x55DED5, size 6）递减步数。
DEFINE_HOOK(0x55D360, YRHook_FrameStep_Begin, 0x5)
{
    if (!g_ctrl)
        EnsureCtrl();
    if (g_ctrl) {
        if (g_ctrl->paused && g_ctrl->steps <= 0) {
            // 暂停路径：维持消息泵与计时（等价 Phobos FrameStepMainLoop 的 CallBack），
            // 但不执行帧体；Sleep(1) 避免忙等把一个核跑满（8 实例时尤其重要）。
            Game::CallBack();
            Sleep(1);
            return 0x55DEDB;
        }
    }
    ProcessCommands();   // 本帧会执行：先消费训练侧命令（在游戏主线程上）
    return 0;
}

DEFINE_HOOK_AGAIN(0x55D871, YRHook_FrameStep_End, 0x6)
DEFINE_HOOK_AGAIN(0x55DEC1, YRHook_FrameStep_End, 0x6)
DEFINE_HOOK(0x55DED5, YRHook_FrameStep_End, 0x6)
{
    if (g_ctrl) {
        if (g_ctrl->steps > 0)
            g_ctrl->steps--;
        g_ctrl->framesRan++;
        g_ctrl->currentFrame = *reinterpret_cast<volatile long*>(0xA8ED84u);
        g_ctrl->seed = Game::Seed;
    }
    WriteObs();   // 帧边界快照
    return 0;
}

// ---- CD/NoCD 决策点：此时安装开局调用点补丁（必须早于 Main_Game 的 InitGame）------------
DEFINE_HOOK(0x6BD7CB, YRHook_WinMain_InstallSpawn, 0x5)
{
    LogFmt("milestone: WinMain_NoCDDecision reached (install point for spawn patches)");

    // 可选：开场 logo/Intro 跳过（此处才是配置已读到的时机；两个补丁分开开关便于定位）
    if (g_skipIntroBranch) {
        static const unsigned char expectIntro[5] = { 0xF6, 0x05, 0x60, 0xE9, 0xA8 };  // test byte [0xA8E960],4
        PatchJump5(0x52CB50u, 0x52CB6Eu, expectIntro, "SkipIntro(InitIntro)");
    }
    if (g_skipLogoLoad) {
        static const unsigned char expectLogo[5] = { 0x8B, 0xD5, 0xB9, 0x20, 0x5F };   // mov edx,ebp; mov ecx,0x825F20
        PatchJump5(0x52C5E0u, 0x52C5F8u, expectLogo, "SkipLogoLoad(InitGame)");
    }
    if (g_cfg.Enabled && !g_installed) {
        g_installed = true;
        // 原字节：E8 ?? ?? ?? ??（call 0x52D9A0）
        static const unsigned char expectA[5] = { 0xE8, 0xC8, 0x0B, 0x0A, 0x00 };   // 0x48CDD3
        static const unsigned char expectB[5] = { 0xE8, 0xF1, 0x09, 0x0A, 0x00 };   // 0x48CFAA
        const bool a = PatchCallRel32(0x48CDD3u, (void*)&Spawn_StartGame, expectA);
        const bool b = PatchCallRel32(0x48CFAAu, (void*)&Spawn_StartGame, expectB);
        LogFmt("spawn: call-site patches: 0x48CDD3=%s 0x48CFAA=%s", a ? "ok" : "FAIL", b ? "ok" : "FAIL");
    }
    FlushLog();
    return 0;
}
