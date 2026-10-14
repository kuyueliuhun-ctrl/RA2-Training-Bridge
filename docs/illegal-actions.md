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

### 2.5 待做（把 MO 的实值拉出来）

1. **导出 MO 的 rules INI**（在 `expandmo*.mix`/`ra2md.mix` 内）的 `[SuperWeaponTypes]` 与各 SW 段 → 得到「哪个超武受哪种限制」的实值表（哪个 SW `FireIntoShroud=no`、哪些建筑带 `InhibitorRange` 且被哪些 SW 列为 `SW.Inhibitors`）；
2. **确认手动开火主闸**：现在只在 `SW.Next`/`LaunchSW` 路径上找到 inhibitor 调用；手动点击路径（`ClickFire` 0x6CB920 / `Launch` 0x6CC390 附近）要在 Ares/Phobos 里再定位（Phobos 已经 hook 了 0x6CB5EB、0x6CBEF4、0x6DBE74 这些点，可作为起点）；
3. **实测**：用 hook 在 `SuperClass::CanFire`/`ClickFire` 设断点，分别在黑雾格、干扰圈内点超武，看返回值与调用栈 → 直接得到「拒绝发生在哪一层」；
4. 把结果按 §3 的格式**补进本文件与 `action-catalog.json` 的 `mo_superweapon_gates` 数组**。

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
