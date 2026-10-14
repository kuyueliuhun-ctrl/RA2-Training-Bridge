# 非法操作清单（引擎实证 + MO 超武扩展位）（2026-10-14）

口径：**「非法」= 引擎（或 MO 的扩展 DLL）拒绝执行该动作 / 让指令静默失败**。本文只登记「能被拦下来」的判定点，并给出地址。

证据分级（每条都标）：`code` = 反编译/反汇编看到判定逻辑；`code+string` = 判定 + 引擎日志串；`source` = 扩展 DLL 的公开源码；`string` = 只在二进制里找到开关名；`address` = 只有函数地址（调用方/语义未展开）；`pending` = 还没拉到。

配套机读清单：`docs/action-catalog.json`（动作三层 + 判定 + 非法条件 + MO 超武开关，可直接被程序消费/追加）。动作总表见 [actions.md](actions.md)。

## 1. 现在已定位的非法操作（引擎内）

| 动作 | 层 | 判定函数 | 地址 | 拒绝条件（实测） | 证据 |
|---|---|---|---|---|---|
| 放置建筑 `PLACE(0xB)` | A→D | `BuildingTypeClass::CanPlaceHere` → 放置核心 | **0x464AC0 → 0x716150** | ① 逐地基格判定：`CellClass::CanThisExistHere` **0x47C620**（地形/占位）；非建筑类走 0x4834A0；② `type+0x1703` 标志为真时跳过判定；③ 起点格等于 `0xB0EB58`/`0xB0EB5A` 特判；④ 地基格越界 → 打 `Invalid tile at (%d, %d)`（串 0x81CE24，引用点 0x4800DC） | `code` |
| 建造/生产 `PRODUCE(0xE)` | A→D | `HouseClass::CanBuild` | **0x4F7870**（三态 1/0/-1） | ① 按 `WhatAmI()` 分派 AircraftType(3)/BuildingType(7)/InfantryType(0x10)/UnitType(0x28)；② 建造上限 `type+0x3B8` 已满 → 0/‑1；③ 工厂表 `0xA83E34`（数量 `0xA83E40`）无可容纳在造物的工厂 → 拒；④ `includeInProduction` 控制「在产算不算已有」 | `code` |
| 开始生产（内部） | D | `HouseClass::Begin_Production` | **0x4FA350** | ① 无法创建目标物 → `…Factory was unable to create the requested object`(0x824858)；② 不能排队建筑 → `…Cannot queue buildings.`(0x8248C0)；③ 无工厂 → `…Unable to create factory`(0x82490C)；④ 无人能建造 → `…No-one can build.`(0x824958)；⑤ 退厂失败 → `…refunding money`(0x8249B0) | `code+string` |
| 捕获/控制 | B/D | `CaptureManagerClass::CanCapture` | **0x471C90** | ① 目标 Owner 与自己相同 → 拒；② 目标类型免疫（`type+0xD35` 非 0）→ 拒；③ 目标正处 `Mission 0x12 Construction` 或 `0x13 Selling` → 拒；④ 控制节点满 → `CannotControlAnyMore` **0x4722A0** | `code` |
| 心灵控制/特殊控制 | B/D | `TechnoClass::CanBePermaMindControlled` / `HouseClass::CanOverpower` / `TemporalClass::CanWarpTarget` / `ParasiteClass::CanInfect` | 0x53C450 / 0x4F9AF0 / 0x71AE50 / 0x62A8E0（+`CanExistOnVictimCell` 0x62AB40） | 目标免疫/不可作用/寄生不可成立 | `address` |
| 进入/装载 `(ENTER/EXIT 0x13/0x7)` | B | `TechnoClass::CanEnter` / `FootClass::CanBeRecruited` / `TeamTypeClass::CanRecruitUnit` | 虚 / 0x4DA230 / 0x6F1320 | 满员、类型不匹配、目标不可进入 → 静默失败 | `pending` |
| 部署/展开 `DEPLOY(0x9)` | A→B | `TechnoClass::CanDeploySlashUnload`（虚，各子类实现） | 虚 | 空间不足（MCV 展开）、单位状态不允许 → 静默失败 | `pending` |
| 出售 `SELL(0x16)/SELLCELL(0x17)` | A→B | `ObjectClass::CanBeSold`（虚） / `Mission_Selling` | 虚 | 在建/不可售/非建筑 → 拒（卖地块事件填充器 `FillEvent_SellCell` 0x4C6650） | `pending` |
| 维修 `REPAIR(0x15)` | A→B | `ObjectClass::CanBeRepaired`（虚） / `ObjectClass::SetRepairState` | 虚 | 非建筑/满血/无维修条件 → 拒 | `pending` |
| 同盟 `ALLY(0x3)` | A→D | `HouseClass::CanAlly` / `MPGameModeClass::CanAllyWith` | **0x501540 / 0x5D5DE0** | 单人无同盟；多机按模式规则 | `address` |
| 电力开关 `POWERON/OFF(1/2)` | A→D | `BuildingTypeClass::CanTogglePower` | inline | 建筑不可切换电源 | `address` |
| **任意目标选择（含迷雾）** | C→D | `DisplayClass::ConvertAction(cell, bool bShrouded, ObjectClass*, Action&)` / `ObjectClass::MouseOverCell(cell, checkFog, ignoreForce)` | 虚 | 目标格处于黑雾/未探索 → 光标非法；引擎把 `bShrouded` 传进判定；配套 `CellClass::IsShrouded` **0x487950**、`MapClass::IsLocationShrouded` **0x586360** | `address` |
| 任务类 `MOVE/ATTACK/GUARD/HARVEST…（32 项）` | B | `MissionClass::Mission_*`（虚 ×32，返回 int） | 虚（虚表待恢复） | 任务状态机返回失败 → 动作中止 | `pending` |

总结成一句话：**放置/建造/生产这条线已经被完全拉开（4 个判定函数 + 5 条日志串）；战斗类动作（捕获、控制）拉到判定函数；任务/装载/出售/维修还停在虚函数（因为该 exe 的结构性 RTTI 被剥离，虚表要先恢复）**。

## 2. MO 超级武器非法（已找到开关名，待逐条实证）

### 2.1 谁在管

- 原版超武判定在 `gamemd.exe`：`SuperClass::CanFire` **0x6CC360**、`ClickFire` **0x6CB920**（点击进门）、`Launch` **0x6CC390**、`StopPreclickAnim` 0x6CB830；充能/就绪 `SetReadiness` 0x6CB820、`HasChargeProgressed` 0x6CBCA0。
- **MO 的额外限制不在 gamemd.exe 里**：MO 装了 **`Ares.dll`(875 KB)** 与 **`Phobos.dll`(1.1 MB)**（游戏目录实证），超武的目标/可用性规则由这两个 DLL 扩展；Phobos 源码在本仓库本地（`.local/analysis/_src/phobos`）。

### 2.2 「有迷雾处不能用」

- **`SW.FireIntoShroud`**（`Ares.dll` 里实测到这串；同族还有 `SW.AutoFire / SW.ManualFire / SW.ShowCameo / SW.Unstoppable / SW.CreateRadarEvent`）→ 控制「该超武能否打到黑雾格」。**默认值/语义待实证**（与你的观察一致：默认不允许）。
- 引擎侧配套：`DisplayClass::ConvertAction(…, bool bShrouded, …)` 与 `CellClass::IsShrouded` 0x487950 / `MapClass::IsLocationShrouded` 0x586360。

### 2.3 「有信号干扰处不能用」

Phobos 的 **inhibitor / designator** 机制（源码级实证，`src/Ext/SWType/SWHelpers.cpp`）：

- 单位/建筑上写 **`InhibitorRange=`**（缺省取 `Sight`）；`[SuperWeapon]` 段写 **`SW.Inhibitors=`**（或 `SW.AnyInhibitor=true` 表示任意带 `InhibitorRange` 的物体）。
- 判定（`SWTypeExt::HasInhibitor`）：**敌方**的、存活、血量>0、不在 limbo、未 deactivated 的物体（建筑还必须 `IsPowerOnline()`），离目标格 ≤ `InhibitorRange` → **该格禁止使用该超武**。
- 反向放行：己方带 **`DesignatorRange=`** 的物体 + `SW.Designators`/`SW.AnyDesignator` → `HasDesignator` 为真则可穿过干扰区；UI 上还能画干扰/指示圈（`ShowDesignatorRange`）。
- 已知调用点：`FireSuperWeapon.cpp:317`（`SW.Next` 连锁发射）、`Detonate.cpp:130`（`LaunchSW` 弹头触发超武）；**手动点击开火的主闸位置待确认**。

### 2.4 其他「某些情况下不能用」的开关（Ares/Phobos，字符串实证）

| 开关 | 作用 | 归属 |
|---|---|---|
| `SW.RangeMinimum / SW.RangeMaximum` | 目标距离上下限，超界即非法 | Phobos |
| `SW.RequiredHouses / SW.ForbiddenHouses` | 按阵营限制可用 | Phobos |
| `SW.AuxBuildings / SW.NegBuildings`、`SW.AuxTechnos / SW.NegTechnos / SW.TechLevel` | 缺少/失去辅助建筑或科技 → 超武不可用 | Ares / Phobos |
| `SW.Link* / SW.Next*` | 连锁发射族，带 `IgnoreInhibitors / IgnoreDesignators` | Phobos |
| `SW.AutoFire / SW.ManualFire / SW.ShowCameo / SW.Unstoppable` | 手动/自动开火与倒计时显示 | Ares |

### 2.5 MO 实值已导出（2026-10-14，`expandmo99.mix` 明文扫描）

MO 的 rules INI 在 **`expandmo99.mix`** 里（该包索引未破解，但内容明文，可直接文本扫描）；解析脚本按行收集 `[Section]` 后按字段过滤，结果落盘 **`.local/mo_sw/sw_restrictions.json`**（含全表）。

| 项 | 数量/内容 |
|---|---|
| `[SuperWeaponTypes]` 条目 | **161** 个超武类型 |
| 带限制字段的 SW 段 | **154** |
| `SW.FireIntoShroud` | **95** 个段（例：`[ChronoSphereSpecial] SW.FireIntoShroud=no`） |
| `SW.Inhibitors` | **96** 个段（例：`[ChronoSphereSpecial] SW.Inhibitors=CACEAS,FAINHI,FAINHIB,RACC,COON,FAJAMM`） |
| `SW.Designators` | **20** 个段（例：`[Team1Special] SW.Designators=SP_RANGE`） |
| `SW.RangeMinimum` / `RangeMaximum` | 4 / 19 |
| `SW.RequiredHouses` / `ForbiddenHouses` | 29 / 13 |
| `SW.AuxBuildings` / `NegBuildings` | 34 / 12 |
| `SW.AutoFire` / `ManualFire` / `ShowCameo` | 23 / 19 / 18 |

**信号干扰源**（带 `InhibitorRange=` 的对象，共 58 个；左=段名，右=范围）：`FAINHI` Signal Inhibitor **10**、`FAINHIB` Signal Inhibitor (AI) **10**、`FAJAMM` Signal Jammer (Do Not Use) **9**、`NASCOM` Sensor Tower **9**、`RACC` Raccoon **6**、`COON` Hovracoon **6**、`YACNST`/`YAGNTC`(Rage Inductor)/`YAPPET`(Psychic Dominator) **6**、`GAAIRC`/`NAAIR`/`YAAIRF`(机场) **12**、`GAHPAD`(Runway) **12**、`MODEV` Mental Omega Device **28/10**、`GAPDOX` Old Chronosphere **60**、`CACRSSX`/`CAVNFLG` **70**、`INTRUDER` Infiltrator **6**、`CACRSSX` **70**。

**指示器**（带 `DesignatorRange=`，可穿过干扰区）：`FABOID` Deployed Boidmachine **64**、`GACLAB` Experimental Warpshop **24**、`SP_RANGE` Range Provider **21**、`STARDUSTC` The Paradox Engine **20**、四家海军船坞 **18**、`LIBRA`/`LIBRA1/2/4` **14/16**、`ACOMA`(Warhawk)/`ACRYO`(Cryocopter) **12**、`GAPOST`(Warpnode)/`NAPRIS`(Field Bureau)/`YAVULT`(Synthesis Vault) **9**。

### 2.6 层级定案：迷雾拒绝发生在「光标/Action」层（静态 + 运行时）

1. **Ares 读取**：`SWTypeExt::LoadFromINI`（Ares 基址 **+0x33370**）把 `SW.FireIntoShroud` 读进 `SWTypeExt+0x1E3`（同一函数还读 `SW.Inhibitors`→+0x480、`SW.Designators`→+0x470、`SW.AutoFire`/`ManualFire`/`ShowCameo`/`Unstoppable`/`AllowPlayer`/`AllowAI` 等）。
2. **闸函数**：`Ares+0x33EB0`（无导出名），被 **`SuperWeaponTypeClass_GetAction`（Ares+0x35A40）** 与 **`RadarClass_GetMouseAction_CustomSWAction`（Ares+0x34D00）** 调用——两者都是**光标/动作**路径（鼠标悬停 → 该格生成什么 Action），不是开火路径。
3. **它调的引擎原语**：`Ares+0x26980` 是 3 条指令的跳板 → 直接 `call 0x586360` = **`MapClass::IsLocationShrouded`**。0x586360 的字节实测为：
   `mov edx,[0x87F924] / mov eax,[edx+eax*4] / test byte [ecx+0x12C],8` → 判定 = **格子对象 0x12C 的位 3**。
4. **返回值**：允许时 `0x7F`，被雾遮时 `0x7E`（`return (local_d != false) + '~'`）→ 光标直接变非法，**点击根本形不成开火动作**。
5. 结论：**「有迷雾处不能用」拦在 CanFire（充能层 0x6CC360，只读 `IsCharged`+0x6F / `OnHold`+0x70）之前，也拦在 ClickFire/Launch（执行层 0x6CB920/0x6CC390）之前**；`ClickFire` 里另有针对 Action=2/7 类超武的「能否放置」前置分支（`0x53A0E0`/`0x53B400`）。
6. 干扰区（信号干扰）：Phobos 的 `HasInhibitor`（源码级：敌方、存活、建筑需 `IsPowerOnline()`、距离 ≤ `InhibitorRange`）目前只在 **`SW.Next` 连锁（FireSuperWeapon.cpp:317）** 与 **`LaunchSW` 弹头触发（Detonate.cpp:130）** 路径上实证；**手动点击路径的主闸仍未定位**（见 §2.8 第 2 条）。

### 2.7 运行时实测工具（hook 自测 `SwFireTest`）

配置（`RA_r.ini` / `SPAWN.INI`）：`SwFireTest=1`、`SwFireTestFrame=N`（进局/进图后第 N 帧触发一次；默认 0 = 关）。日志前缀 `swtest:`：

- 已加载模块基址（判断 Ares/Phobos 是否在场）；
- 迷雾格采样（512×512 网格步长 16，按引擎原语 `cell[0x12C]&8` 判定，**不依赖 MapClass 指针**）；
- 本玩家超武清单（在 `HouseClass` 里用 `DynamicVectorClass<SuperClass*>` 的 vtable 精确匹配出 `Supers` 向量，字段：vtable@+0、Items@+4、Capacity@+8、Count@+0x10 —— 依据 `SuperClass::Grant` 0x6CB560 反编译）；逐个打印 `type/action/charged/onhold/canfire`；
- **Ares 闸直调**：`Ares+0x57C70(表@+0xC1C54, key) → SWTypeExt*`，再 `Ares+0x33EB0(ext, cell) → Action`，对「雾格 / 明格」各调一次并对比；
- 若存在已充能超武则做 `ClickFire` 对照（需进对局）。

实测结果：

| 场景 | 结果 |
|---|---|
| 原版 `inst09`（无 Ares/Phobos） | 模块 Ares=0/Phobos=0；迷雾采样 40 格 = 2 蔽 38 明；**超武清单读出 12 个**（`Supers` 在 `HouseClass+0x254`，action 0..11，均未充能） |
| MO 活目录（计划任务通道） | **Ares=0x6BAC0000、Phobos=0x5ACF0000 已加载**（我们的钩子与 MO 栈共存）；迷雾采样 104 格 = **3 蔽 101 明**（样本雾格 (209,129)、明格 (97,17)）；**Ares 目标闸直调成功：`tested=135` 个超武类型 / `differ=62` / `blockedPairs=62`** |
| **实测结论（MO，2026-10-14）** | 同一个 SW 类型对「雾格 / 明格」返回不同 Action：**有雾格 = 0x7F（拒）**、**可见格 = 0x7E（准）**，且 62 个差异项**全部**是这个方向（`blockedPairs=62` 与 `differ=62` 相等，无反例）→ 迷雾拒绝实锤在**光标/Action 层** |

**踩坑（两个，都已修）**：

1. `Ares+0x57C70` 的第一个参数走 **ECX（`__thiscall`）**，按 `__cdecl` 传两个栈参会直接崩（入口字节：`83 EC 08 / 53 / 8B 5C 24 10`）；
2. 它的第二参数不是数组下标而是 **key**（入口就是 FNV-1a 哈希：`0F B6 C3 / 35 C5 9D 1C 81 / 69 D0 93 01 00 01`）——正确 key = **`SuperWeaponTypeClass*`**（引擎的超武类型数组 `*(void***)0xA8E334` 的元素，索引 = 侧栏超武槽位）。改成「按类型指针取 ext，并用 `*(void**)ext == key` 强校验」后 `tested=135` ✓。

**极性三方交叉验证**（这是「哪边是拒绝」的铁证）：

1. 引擎字节：`0x586360` 尾部 `test byte [eax+0x12C],8 / jne 0x58648C / mov al,1`(0x586483) 与 `xor al,al`(0x58648C, `ret 4`) → **位3=1（有雾）→ 返回 0；位3=0（可见）→ 返回 1**；
2. Ares 代码：`local_d = (cVar2 == '\0')`；`return (local_d != false) + '~'` → 引擎返回 0（有雾）→ `local_d=true` → **0x7F**；返回 1（可见）→ **0x7E**；
3. 运行时实测：雾格 (209,129) → **0x7F**、明格 (97,17) → **0x7E**（62/62 一致）。

**顺带定案（手动开火的干扰判定）**：`SW.Inhibitors` 的使用点找到了——`Ares+0x6D900`（`FUN_1006d900(SWTypeExt* ext, owner, TechnoClass* techno)`）：要求 techno 存活/非 limbo/未隐藏，且**属于敌方**（`owner != 己方` 且非同盟位），再用 `FUN_1006cb30(ext+0x480, …)` 查该 SW 的干扰列表 → 命中即返回 0（禁止）。它没有直接调用者（走**动作处理器的 vtable**），而处理器正是光标闸 `FUN_10033eb0` → `FUN_1006cd50` 链里调的 → **干扰判定也发生在光标/Action 层，不在 `ClickFire`/`Launch`**。

### 2.8 后续（超出「4 步」范围，记录在案）

1. `ClickFire` 实测（需要**已充能超武 + 进对局**：`SwFireTest` 已具备该分支，`supers_found>0` 且 `inMatch=1` 时自动跑）；
2. **MO 进对局**：副本实例（mo01）非提升启动停在「无法启始，请重新安装。」；活目录计划任务能起游戏但只到主菜单——需要提权会话或在你们的 NEKO 通道里跑（`SwFireTest` 在菜单态已能跑，上面的结论即来自菜单壳地图）；
3. 干扰区实测：需要一张带 MO 干扰建筑（`FAINHI`/`FAJAMM`/`RACC`…）的地图，或用 hook 直接放置该类建筑，再复跑 `SwFireTest`（gate 分支会自动带上 `FUN_1006d900` 的处理器检查）；
4. `FUN_1006d900` 的 `param_2/param_3` 语义（owner/techno）与 `ext+0x48c`（疑似「无视干扰」开关）待逐个坐实。

## 3. 追加记录的格式（统一用这个，便于后续自动合并）

```json
{
  "action": "superweapon_fire / place_building / mission_move …",
  "layer": "A | B | C",
  "gate": "函数名或 INI 开关名",
  "va": "0x…（gamemd）或 Ares+0x…/Phobos+0x…",
  "impl": "gamemd | Ares | Phobos | MO-INI",
  "conditions": ["拒绝条件 1", "拒绝条件 2"],
  "evidence": "code | code+string | source | string | address | pending"
}
```

## 4. 证据与命令

| 用途 | 路径/命令 |
|---|---|
| 引擎侧反编译证据 | `.local/ghidra_legality.txt`（CanBuild/CanCapture）、`.local/ghidra_place.txt`（放置核心 0x716150）、`.local/ghidra_illegal.txt`（CanFire/CanThisExistHere/CannotControlAnyMore/IsShrouded） |
| 扩展 DLL 字符串 | 直接扫 `E:\Mental Omega\Ares.dll` / `Phobos.dll` 的 ASCII 串 |
| Phobos 源码 | `.local/analysis/_src/phobos/src/Ext/SWType/`（SWHelpers.cpp / Hooks.cpp / FireSuperWeapon.cpp） |
| MO 对象目录 | `E:\Mental Omega\yr_catalog.txt`（1724 条，含 `Signal Jammer (Do Not Use)`） |
