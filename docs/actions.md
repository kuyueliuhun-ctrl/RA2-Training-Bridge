# 游戏「操作/动作」与「非法判定」反编译地图（2026-10-14）

结论：**能**。引擎把「玩家能做什么」分成三层，每层在 `gamemd.exe` 里都有可读的枚举/名表；「这一步能不能做」由**独立的一批谓词函数**判定——非虚谓词可直接反编译，也可从 hook 里 call 或挂钩观测。

> 约定：VA = 文件偏移 + `0x400000`；原版与 MO 的 `.text/.rdata/.data` 逐字节相同 → 地址通用。本文标「实测」的条目都是在 `E:\Mental Omega\gamemd.exe` 的字节里直接读出来的。

## 0. 三层动作 + 判定层

| 层 | 载体 | 规模 | 二进制锚点（实测） |
|---|---|---|---|
| A 网络事件（动作的协议层） | `NetworkEvent`（111 字节） | **47 种**（0x00–0x2E） | 事件名表 **0x82091C**；8 个填充器 0x4C6650–0x4C6B60 |
| B 单位任务（动作落到单位） | `Mission` | **32 种** | 任务名表 **0x816CAC**；`MissionControlClass::Array` 0xA8E3A8 |
| C UI 命令（键位/按钮） | `CommandClass` + 45 子类 | **45** | 类名串 0x826980–0x827B20；名称/CSF 键表 0x827234–0x8278A0 |
| D 判定（什么算「非法」） | 一批 `Can*` / `Mission_*` 谓词 | 见 §4 | `CanBuild` 0x4F7870、`CanPlaceHere` 0x464AC0、`CanCapture` 0x471C90、`Begin_Production` 0x4FA350、拒绝日志串 0x824858… |

三层的关系：**C（按键/按钮）→ A（编码成网络事件，多机同步的法律层）→ B（任务落到具体单位，逐帧状态机）**；D 分散在三层里，越往下越细。

配套文件：**非法操作清单** [illegal-actions.md](illegal-actions.md)（哪些动作会在什么条件下被拒绝，含 MO 超武扩展位）；**机读目录** [action-catalog.json](action-catalog.json)（三层动作 + 判定 + 非法条件 + MO 超武开关，可被程序消费/追加）。

## 1. 层 A：网络事件 `NetworkEvent`

结构（`#pragma pack(1)`；字段偏移由填充器反编译实测）：

| 偏移 | 字段 | 实测依据 |
|---|---|---|
| +0 | Kind（1B）= NetworkEvents | 三个填充器都写 `*this = kind` |
| +1 | 未用 | — |
| +2 | HouseIndex（1B） | `this[2] = playerNumber`（-1 → 0xFF） |
| +3 | Timestamp（4B）= `Unsorted::CurrentFrame`(**0xA8ED84**) | `*(dword*)(this+3) = DAT_00a8ed84` |
| +7 | Checksum（4B） | FillEvent_ProduceAbandonSuspend 写 param_4→+7 |
| +0xB | CommandCount（2B）/ +0xD Delay（1B） | 同上（param_5→+0xB、param_6→+0xF） |
| +0xE 起 0x61B | 动作载荷 ExtraData | 同上 |

每次构造都打日志 `Adding event: %s`（0x820BF0），名字取自**名表 0x82091C**。47 条名字（实测读出，顺序 = 枚举值）：

`EMPTY POWERON POWEROFF ALLY MEGAMISSION MEGAMISSION_F IDLE SCATTER DESTRUCT DEPLOY DETONATE PLACE OPTIONS GAMESPEED PRODUCE SUSPEND ABANDON PRIMARY SPECIAL_PLACE EXIT ANIMATION REPAIR SELL SELLCELL SPECIAL FRAMESYNC MESSAGE RESPONSE_TIME FRAMEINFO SAVEGAME ARCHIVE ADDPLAYER TIMING PROCESS_TIME PAGEUSER REMOVEPLAYER LATENCYFUDGE MEGAFRAMEINFO PACKETTIMING ABOUTTOEXIT FALLBACKHOST ADDRESSCHANGE PLANCONNECT PLANCOMMIT PLANNODEDELETE ALLCHEER ABANDON_ALL`

填充器（UI 意图 → 动作）：

| 函数 | 地址 | 用途 |
|---|---|---|
| FillEvent_SellCell | 0x4C6650 | 卖地块（带 CellStruct） |
| FillEvent_Noopt | 0x4C66C0 | 无参动作（POWER/ALLY/…；ESC 菜单也走它） |
| FillEvent_PlayerBased | 0x4C6720 | 带玩家号 |
| FillEvent_Waypoints | 0x4C6780 | 路径点 |
| FillEvent_Animation | 0x4C6800 | 动画触发 |
| FillEvent_ProduceAbandonSuspend | 0x4C6970 | 生产/放弃/暂停 |
| FillEvent_Place / FillEvent_SWPlace | 0x4C6AE0 / 0x4C6B60 | 建筑放置 / 超武放置 |

`MEGAMISSION`(0x4) / `MEGAMISSION_F`(0x5) 是**批量单位指令**的载体 → 里面装的才是层 B 的 Mission。

队列/确认（找不到函数切分但字节是代码）：0x53FE80 `Failed to queue incoming packet`、0x53FEEC `Failed to ack global packet`、0x48B796 / 0x48C129 `queue incoming packet` 系列。

## 2. 层 B：单位任务 Mission（32 个）

名表 `MissionControlClass::Names()` = **0x816CAC**，实测读出 32 条（顺序 = 枚举值；额外与 YRpp `enum class Mission` 逐项一致，互为交叉验证）：

`[0] Sleep [1] Attack [2] Move [3] QMove [4] Retreat [5] Guard [6] Sticky [7] Enter [8] Capture [9] Eaten [10] Harvest [11] Area Guard [12] Return [13] Stop [14] Ambush [15] Hunt [16] Unload [17] Sabotage [18] Construction [19] Selling [20] Repair [21] Rescue [22] Missile [23] Harmless [24] Open [25] Patrol [26] Paradrop Approach [27] Paradrop Overfly [28] Wait [29] Attack Move [30] Spyplane Approach [31] Spyplane Overfly`

- 下标 = 枚举值（`None = -1`）；相关函数：`Find/FindIndex` **0x5B3910**、`FindName` **0x5B3740**、`LoadFromINI` **0x5B3760**、数组 `MissionControlClass::Array` **0xA8E3A8**。
- **执行体是虚函数** `MissionClass::Mission_Xxx()`（32 个，返回 int）：Move/Attack/Guard/Ambush/Harvest/Enter/Capture/Repair/Selling/Construction/Unload/Return/Retreat/Hunt/Stop/Missile/Rescue/Patrol/Wait/Spyplane*/Paradrop* …——返回失败即「这个动作做不下去」，任务层的非法落点。
- **下单入口（虚）**：`QueueMission(Mission, bool start)`、`NextMission()`、`ForceMission(Mission)`。
- **配置化开关**（`MissionControlClass`，对应 `[MissionControl]`）：`NoThreat / Zombie / Recruitable / Paralyzed / Retaliate / Scatter / Rate / AARate`——引擎据此判定「该任务能不能被下达 / 是否自动触发」。

## 3. 层 C：UI 命令 CommandClass（45 个子类）

类名（`.data` 里保留的 RTTI 类名串，实测可读）：`DeployCommandClass GuardCommandClass ScatterCommandClass StopCommandClass ToggleSellCommandClass ToggleRepairCommandClass FollowCommandClass TypeSelectCommandClass PlanningModeCommandClass CombatantSelectCommandClass HealthNavCommandClass VeterancyNavCommandClass CenterBaseCommandClass CenterViewCommandClass AllToCheerCommandClass AllianceCommandClass BeaconPlacementCommandClass SidebarUpCommandClass SidebarDownCommandClass OptionsCommandClass SetView1..4CommandClass View1..4CommandClass SetUnitTab/SetInfantryTab/SetStructureTab/SetDefenseTabCommandClass PrevObjectCommandClass NextObjectCommandClass CreateTeamCommandClass AddTeamCommandClass SelectTeamCommandClass CenterTeamCommandClass TauntCommandClass MultiplayerDebugCommandClass MultiplayerSyncCommandClass ScreenCaptureCommandClass PageUserCommandClass CursorPositionCommandClass DeleteCommandClass CenterREventCommandClass` …

名称 + CSF 键表（`.data` **0x827234–0x8278A0**，实测）：`NextObject / PreviousObject / StopObject / AllToCheer / DeployObject / GuardObject / ScatterObject / CenterView / CenterBase / ToggleAlliance / ToggleRepair / ToggleSell / SidebarUp / SidebarDown / View1..4 / SetView1..4 / Follow / PlanningMode(Cmnd:PlanningMode) / CombatantSelect / TypeSelect / HealthNav(Cmnd:HealthNavigation) / VeterancyNav / MultiplayerDebug` + 对应 `TXT_*`/`Cmnd:*` 显示文案键。

接口（YRpp 声明 + 代码结构一致）：`virtual const char* GetName(); const wchar_t* GetUIName()/GetUICategory()/GetUIDescription(); bool vt_entry_14/18/1C(...); void Execute(DWORD)`。
其中 `vt_entry_18(dwUnk) = ((~dwUnk) >> 11) & 1` 是**命令可用性判定**（按键可用/禁用）。`CommandClass::Array` = `DynamicVectorClass<CommandClass*>`；初始化点 = 主初始化打印 `Init Commands`（串 0x825D08，引用点 **0x52CAD8**，位于 `FUN_0052ba60` 内），随后 `FUN_0052cb90`/`FUN_0052cb50` 建表。

## 4. 判定层：非法在哪里被拦

| 判定 | 地址 | 形态 | 要点 |
|---|---|---|---|
| `HouseClass::CanBuild(TechnoTypeClass const*, bool buildLimitOnly, bool includeInProduction)` | **0x4F7870**（2804 B） | 三态 `1 / 0 / -1` | 按 `WhatAmI()` 分派 AircraftType(3)/BuildingType(7)/InfantryType(0x10)/UnitType(0x28)；查建造上限 `type+0x3B8`、工厂表 0xA83E34（数量 0xA83E40）；`includeInProduction` 控制「在产是否算已有」 |
| `HouseClass::Begin_Production` | **0x4FA350**（1222 B） | 拒绝 + 打日志 | 4 条实测字符串：`Request to Begin_Production of '%s' was rejected.` 后接 `Factory was unable to create the requested object`(0x824858) / `Cannot queue buildings.`(0x8248C0, 引用点 0x4FA538) / `Unable to create factory`(0x82490C, 0x4FA505) / `No-one can build.`(0x824958, 0x4FA48F)；另有 `Failed to exit object from factory - refunding money`(0x8249B0, 0x4FB596) |
| `BuildingTypeClass::CanPlaceHere(CellStruct*, HouseClass*)` | **0x464AC0** → 0x716150 | bool | 0x464AC0 先看 `type+0x1703` 标志位（真则直接 True），否则尾调用 **0x716150**：取类型地基格 `GetFoundationData`(vtbl+0x90)，逐格调 0x47C620 / 0x4834A0；`WhatAmI()==7` 时另有 `type+0xE58` 分支；起点格等于 `0xB0EB58/B0EB5A` 这一对值时特判 |
| `CaptureManagerClass::CanCapture(TechnoClass*)` | **0x471C90**（172 B） | bool | 比 `Owner`(vtbl+0x3C)、查目标 `type+0xD35` 标志、`+0x2CC`、`Mission@@ 字段(`+0x2C` 索引 = +0xAC)：目标处于 `Mission 0x12(Construction)` 或 `0x13(Selling)` 时**拒绝** |
| `TechnoClass::ClickedEvent(NetworkEvents)` / `ClickedMission(Mission, ObjectClass*, CellClass*, ...)` / `CanDeploySlashUnload()` | 虚函数（无地址） | bool | 点击→动作的**对象级门**；每个子类（Unit/Infantry/Building/Aircraft）各自实现，拒绝即「这个单位不能这么做」 |
| `MissionClass::Mission_*` | 虚函数 ×32（无地址） | int | 任务状态机；返回失败 = 动作中止 |
| `ObjectClass::Sell(DWORD)` / `SetRepairState(int)` / `AssignPlanningPath` | 虚函数 | void | 卖/修/路径规划的实体级入口 |

### 4.1 `HouseClass::CanBuild` 摘录（Ghidra 原样）

```c
  switch ((**(code **)(*param_2 + 0x2c))()) {   // WhatAmI()
  case 3:  /* AircraftType */  ... uVar9 = param_2[0xee];  // build limit
           iVar10 = FUN_0049fae0(owner);               // 该方已拥有/在造数
           if (param_2[0xee] <= iVar10) { ... return 0xffffffff; }   // 到上限 → 拒绝
  case 7:  /* BuildingType */  ...
  case 0x10: /* InfantryType */ if (*(char *)((int)param_2 + 0xec6) != 0) { 扫工厂表 DAT_008b410c }
  case 0x28: /* UnitType */    ...
  }
  return 1;                                    // 允许
```

### 4.2 `CaptureManagerClass::CanCapture` 摘录

```c
if (param_2 != 0) {
  if ((**(code **)(*param_2 + 0x3c))() != (**(code **)(*owner + 0x3c))()) {   // Owner 不同
    if (*(char *)((**(code **)(*param_2 + 0x84))() + 0xd35) == 0) {          // 目标类型未被 EMP/免疫
      ... FUN_007105e0() ... (**(code **)(*param_2 + 0x160))() ...            // 多道否决
      if (param_2[0x2b] != 0x13 && param_2[0x2b] != 0x12) return 1;           // 不是 19/18 号任务 → 可捕获
    }
  }
}
```

### 4.3 放置判定 `CanPlaceHere` → `FUN_00716150` 摘录

```c
psVar3 = (**(code **)(*type + 0x90))(1);          // GetFoundationData(IncludeBib)
do {
  if (psVar3 == 0 || (psVar3[0]==0x7fff && psVar3[1]==0x7fff)) {
      if (iVar4 == 7 && type[0x396] != 0) return type[0x396];
      return !bVar1;                                 // 有一格被占 → false
  }
  cell = { baseCell + *psVar3, ... };
  if (iVar4 != 7) { if (!FUN_004834a0(...)) bVar1 = true; else uVar5 = 1; }
  else            { if (!FUN_0047c620(...)) bVar1 = true; else uVar5 = 1; }
} while (true);
```

## 5. 训练侧怎么用

1. **直接问引擎**（只读语义，`__thiscall`，hook 里可 call）：`HouseClass::CanBuild`(0x4F7870)、`BuildingTypeClass::CanPlaceHere`(0x464AC0)、`CaptureManagerClass::CanCapture`(0x471C90) —— 这就是现成的 **action mask** 来源。
2. **配置式**：读 `MissionControlClass::Array`(0xA8E3A8) 拿每个任务的 `Recruitable/Paralyzed/NoThreat/…`。
3. **观测式**：把 `FillEvent_*` + `MissionClass::QueueMission` 挂钩，得到「下发了什么 + 引擎接受/拒绝」的完整序列（比现在只看帧号/实体强得多）。
4. **映射**：训练侧现有 21 个 action code（`move/attack/stop/guard/deploy/explore/produce/load/capture/repair/unload/…`）需要与「NetworkEvent 47 种 + Mission 32 种」建映射表；其中 `deploy/guard/scatter/sell/repair/place` 在层 A 有直接对应项，`move/attack/enter/capture/harvest/unload` 走 `MEGAMISSION` → 层 B。

## 6. 限制（诚实清单）

1. **该 exe 的 MSVC 结构性 RTTI 被剥掉**：962 个类名串在，但 `type_info`/COL/vtable 指针链不存在（962 个类名串里 0 个被任何 dword 引用；`@6B@` vftable 名串 0 条）→ 虚函数（`Mission_*`、`ClickedEvent`、`ClickedMission`）**不能靠 RTTI 直接定位**。恢复路径见 §7.1。
2. Ghidra 有分析缺口：0x464AC0 / 0x53FE80 / 0x53FEEC / 0x5CA752 是真实代码但没被切成函数（0x464AC0 已用 capstone 反汇编确认），反编译前需手动 disassemble 一次。

> **21 个动作的落地状态见 `docs/action-mapping.md`（2026-10-18）**：那份文件逐条给出「已实现 / 通道就绪未实测 / 危险 / 未实现 + 由谁承载」，
> 以及每个动作的问题清单。本节（层 A/B/C 的引擎侧枚举）是它的依据，两者不重复。
3. 引擎对非法动作多数**静默拒绝**（无日志字符串），因此「非法判定」主要靠读代码而非读日志；只有生产/建造路径有实测字符串。
4. 未定位：`MEGAMISSION` 的执行/校验入口、`ClickedMission` 各实现的拒绝分支清单。

## 7. 下一步（可选）

1. **恢复虚表**：`.rdata` 扫「连续代码指针数组」候选 vtable（约 0x7E1000–0x811000），再用「构造函数写 `*(DWORD*)this = vtable`」的交叉引用 + `WhatAmI()` 常量聚类把候选对到类（UnitClass/InfantryClass/BuildingClass/AircraftClass/TechnoClass）→ 就能逐个反编译 32 个 `Mission_*` 与 `ClickedMission`。
2. **定位 MEGAMISSION 执行入口**：从层 A 名表引用点（0x82091C 被引用处）逆推事件分发器。
3. **接进训练通道**：把 `CanBuild/CanPlaceHere/CanCapture` 与任务开关做成 bridge 的只读查询。

## 8. 可复现命令与证据文件

| 目的 | 命令/文件 |
|---|---|
| 类名/名表 | `py -3 .local\tools\strings.py` → `.local/tools/gamemd_strings.txt`（962 条 RTTI 类名） |
| 名表/结构验证 | 直接读 exe：`VA - 0x400000`；事件名表 0x82091C、任务名表 0x816CAC、命令名表 0x827234 |
| 反编译 | `analyzeHeadless.bat E:\RA_r\ghidra_proj RA_r -process gamemd.exe -noanalysis -scriptPath tools\ghidra_scripts -postScript DumpFuncs.java <VA...>` |
| RTTI 普查脚本 | `tools/ghidra_scripts/DumpRtti.java`（962 类名 → 输出 `.local/ghidra_rtti.txt`，结论：vtable 链为 0） |
| 证据文件 | `.local/ghidra_rtti.txt` / `.local/ghidra_legality.txt` / `.local/ghidra_place.txt` / `.local/ghidra_event.txt` / `.local/ghidra_actions.txt` |

## 9. 交叉验证记录（为什么可信）

- **任务层**：二进制名表 32 条（0x816CAC）与 YRpp `enum class Mission` 的 32 个值**逐项同名同序**（含 `Area Guard` 的空格写法）→ 双方独立、结论一致。
- **事件层**：二进制名表 47 条（0x82091C）与 YRpp `enum class NetworkEvents` 的 47 个值逐项一致；三个填充器反编译给出的字段偏移与 YRpp `NetworkEvent` 声明一致（Kind@0、HouseIndex@2、Timestamp@3 = `CurrentFrame`）。
- **谓词层**：`CanBuild` 的三态返回与工厂表结构、`CanCapture` 对 `Mission@@ 字段的比较、`CanPlaceHere` 的地基格循环，都是 Ghidra 直接输出，未做人工改写（摘录只删行）。
