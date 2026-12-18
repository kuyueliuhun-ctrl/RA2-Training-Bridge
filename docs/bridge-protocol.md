# RA_r 读写桥协议（双端共同真源）

> 状态：**P0 已定稿 · P1 已实现并实测**（2026-10-15）。本文件是我们自己的「读取 + 注入」通道的字段级契约，
> 游戏侧实现 = `native/yr_hook/yr_hook.cpp`，读侧参考实现 = `tools/yr_observe.py`（Python 3，仅标准库）。
> 变更规则：**改布局必须同时改本文件 + 双端代码 + 契约测试**。读侧支持 v14 至 v28，见 §5。

## 1. 通道总览

| 通道 | 映射名 | 方向 | 状态 |
|---|---|---|---|
| 观测 obs | `Local\RA_r_obs_<tag>` | 游戏 → 外部 | **v28（现役）** |
| 控制 ctrl | `Local\RA_r_ctrl_<tag>` | 外部 → 游戏 | **v5（现役，见 §6）** |

- `<tag>` = `Fnv1a(实例目录绝对路径，大写转小写、/ 转 \)` 的 8 位十六进制（同一实例的 obs/ctrl 用同一个 tag）。
- 段内**只由游戏进程写**；外部只读（obs）或写"命令槽 + 序号"（ctrl）。seqlock 约定：`seq` 为奇数 = 正在写，偶数 = 稳定可读。
- 公平口径：`ObsFilter=1` 时只上报"本机玩家可见"的实体（未探明的敌方单位/建筑不出现），并在头部 `obs_filter=1` 自证。

## 2. obs 段布局（**权威**）

- `magic = 0x4F724152`（"RArO" 小端）。v15 大小为 4,078,312 字节，在 v14 尾部追加可建造表、生产中的建筑放置候选、地图合法格掩码（§2.13–§2.15）。v16 大小为 4,078,320 字节，v17–v18 为 4,078,340 字节（§2.16），v19 为 4,079,384 字节（§2.17）。原有区段偏移不变。
- **v14 偏移注**：v14 在每个实体末尾追加 1 个 long（实体 112→116 B），实体之后的区段整体 **+65536**；header 不变。使用绝对偏移时以 `tools/protocol_contract.py` / `tools/yr_observe.py` 的当前值为准。
- 全部字段 4 字节；字符串为定长 ASCII（含 NUL 填充）。段 = 结构体**原样**平铺，无对齐空洞（x86/4 字节对齐）。

### 2.1 头部（`HEADER`，140 B）

| 偏移 | 字段 | 含义 |
|---|---|---|
| 0 | magic (u32) | `0x4F724152` |
| 4 | version (u32) | `23` |
| 8 | seq | seqlock 序号（奇=写入中） |
| 12 | frame | 引擎帧号（`Unsorted::CurrentFrame` 0xA8ED84） |
| 16 | match_id | 局身份（本 DLL 分配；变化 = 换局，实体 id / 地形缓存 / 命令环全部重置）。来源见 §2.8 |
| 20 | seed | `Game::Seed` |
| 24 | in_match | 1 = 已进对局（命令闸：为 0 时 ctrl 命令被丢弃，生产/支援技能区不写）。来源见 §2.8 |
| 28 | player_index | 本机玩家房号（ArrayIndex） |
| 32 | money | 本机玩家余额 |
| 36 | power_output | 电力输出 |
| 40 | power_drain | 电力消耗 |
| 44 | owned_units | 拥有载具数 |
| 48 | owned_buildings | 拥有建筑数 |
| 52 | owned_infantry | 拥有步兵数 |
| 56 | owned_aircraft | 拥有飞行器数 |
| 60 | owned_navy | 拥有海军数 |
| 64 | defeated | 1 = 本机玩家已败 |
| 68 | houses | 场上房屋数 |
| 72 | entity_count | 本次写入的实体条数（≤ max_entities） |
| 76 | type_count | 类型目录条数（≤ 2048） |
| 80 | rng1 | 局内随机数状态 `ScenarioClass::Random.Next1` |
| 84 | rng2 | 同上 Next2 |
| 88 | obs_filter | 1 = 公平可见口径（ObsFilter=1） |
| 92 | max_entities | 实体表**编译期**容量（= 16384，读侧完整性校验用） |
| 96 | mode | **v10（R7）** 本局引擎模式：`-1` 读不到（引擎未就绪）/ `0` 战役 / `3` LAN / `4` Internet / `5` 遭遇战。来源 `SessionClass::Instance.GameMode`（0xA8B238，`yrpp/SessionClass.h:137`；枚举 `GeneralDefinitions.h:872`）。**`-1` 不是战役**，读侧必须区分 |
| 100 | power_low_frames | **v11（R13）** 本局累计断电帧数（单调 +1；`PowerDrain > PowerOutput` 才算断电，相等不算）。两次决策各取一次相减 = 期间真实断电帧数 |
| 104 | power_low_streak | **v11（R13）** 当前连续断电帧数（恢复供电归 0） |
| 108 | power_low_last_frame | **v11（R13）** 最近一次断电的引擎帧号（-1 = 本局还没断过） |
| 112 | map_min_x | **v11（R9）** 格坐标边界左端（含） |
| 116 | map_min_y | **v11（R9）** 格坐标边界上端（含） |
| 120 | map_max_x | **v11（R9）** 格坐标边界右端（含） |
| 124 | map_max_y | **v11（R9）** 格坐标边界下端（含） |
| 128 | map_bounds_valid | **v11（R9）** 1 = 四个边界有效；0 = 引擎未给出（不要把四个 0 当成 `(0,0,0,0)`） |
| 132 | user_input_locked | **v12** 1 = 玩家输入被锁。来源 = `ScenarioClass::Instance->UserInputLocked`（+0x35A2）或全局门 `0xA8ED9C`；战役 Lock/Unlock input（动作 0x2E/0x2F）、模态/暂停都会置位 |
| 136 | can_operate | **v12** 1 = 模型现在可以下发操作（`in_match && !user_input_locked && !defeated && !ctrl.paused`）；为 0 时不要操作 |

> **R9 语义**：这组值来自 `MapClass::MapCoordBounds`（YRpp `MapClass.h`，LTRB，单位=格，闭区间），
> **不是** `MapRect`（`MapRect` 是等距场景矩形，单位=像素/瓦片）。它是**包围盒**，不是"每一格都合法"：
> 实测 125×125 地图的边界是 `1..125`，但角落格仍可能被 `MapClass::CoordinatesLegal` 判非法
> （例如 `(1,1)` / `(125,125)` 返回 0，`(40,40)` / `(60,100)` 返回 1）。训练侧应先用它裁剪候选，再逐格问 `canmove`。

### 2.2 类型目录 `types[2048]`（245,760 B，起始偏移 140；每项 **120 B**）

| 项内偏移 | 字段 | 含义 |
|---|---|---|
| 0 | hash | `Fnv1a(TypeClass::Name)`（与 `yr_catalog.txt` 对照）。**注意：显示名可以重复**（见下） |
| 4 | kind | 1 建筑 / 2 载具 / 3 步兵 / 4 空军 / 5 超武 |
| 8 | sight | 类型视距（格） |
| 12 | ammo | 类型弹药（0 = 不适用） |
| 16 | passengers | 类型载员位（0 = 不可载员） |
| 20 | flags | b0 工程师（步兵） b1 可展开（DeploysInto） b2 可载员（超武条目 b3 = 需电） |
| 24 | **ini_id** | 类别内下标 = `rules(md).ini` 里 `[BuildingTypes]/[VehicleTypes]/[InfantryTypes]/[AircraftTypes]`（超武 `[SuperWeaponTypes]`）的枚举次序；地图/存档里的数字 id 同源 |
| 28 | **name_len** | 显示名真实长度；**≥ 64 表示被截断**（读侧据此判"名字不完整"，不静默） |
| 32 | name[64] | 显示名（`TypeClass::Name`，ASCII；引擎里是 `char[0x31]`） |
| 96 | **ini_name[24]** | INI 段名（`TypeClass::ID`，如 `GAPOWR`；引擎里是 `char[0x18]`） |

**为什么要有 ini_id / ini_name（需求 R6「类型名要么完整，要么同时给 hash 与 INI id」）**：
实测原版目录 573 条里 **12 个显示名重复**（例如 `Light`/`Telephone Pole`/`Army Tent`/`ZZZ Building` 各出现 4 次，`Civilian` 出现 3 次）⇒
**同名类型的 hash 必然相同**（实测冲突哈希 12 个，最多 4 个类型共用）。所以训练侧要唯一指代一个类型，必须用
`hash + ini_id`（或 `ini_name`）；名字只是给人读的。名字被截断时 `name_len ≥ 64` 会自证，不会给出"看着完整"的错名。

目录在**每局开头写一次**（`match_id` 变化时），不再每帧写；同时把 `g_catType/g_catHash/g_catIniId` 三张表按同序填好，供建造查询（§2.10）按下标取类型对象。

### 2.3 逐房 `obs_houses[8]`（起始偏移 132 + 2048×120 + 4 = 245,896；每项 40 B，前面 1 个 `obs_house_count`）

字段顺序：`index, is_human, money, power_output, power_drain, units, buildings, infantry, aircraft, defeated`。
`ObsFilter=1` 时，非本机玩家的 `money/power_*/units/…` 一律写 `-1`（未知），`defeated` 照写（公开信息）。

### 2.4 实体表 `entities[16384]`（起始偏移 246,224；每项 **116 B** = 29×long）

| 项内偏移 | 字段 | 含义 |
|---|---|---|
| 0 | id | 局内稳定 id（本 DLL 分配，1 起递增；重开局重置） |
| 4 | whatami | 原始 AbstractType：**1 Unit / 2 Aircraft / 6 Building / 15 Infantry**（0=None；别用 0/1/2 的旧表）。侧栏 `kind` 是归一化后的 1 建筑/2 单位/3 步兵/4 空军，两套值不要混用 |
| 8 | type_hash | 类型目录里的 `hash`（−1 = 取不到类型） |
| 12 | house | 所属房号（−1 = 无主） |
| 16/20/24 | x,y,z | 世界坐标（lepton；256 lepton = 1 格） |
| 28 | health | 当前血量 |
| 32 | mission | 当前任务（`ObjectClass::GetCurrentMission()`，引擎 Mission 枚举） |
| 36 | is_building | 1 = 建筑 |
| 40 | target_id | 当前目标实体 id（0 = 无 / 不在表内） |
| 44 | relation | 1 self / 2 ally / 3 enemy / 4 neutral（neutral = 平民房 `Type->MultiplayPassive`） |
| 48 | alive | `IsAlive && Health > 0` |
| 52 | controllable | 本机玩家拥有且存活（建筑同样为 1，工具按 `is_building` 区分） |
| 56 | visible | 本机玩家可见（`ObsFilter=0` 时恒为 1） |
| 60 | veterancy_x100 | `Veterancy*100`（0/100/200 = 新兵/老兵/精英） |
| 64 | passengers | 当前载员数 |
| 68 | max_passengers | 类型载员位 |
| 72 | cap_flags | b0 工程师，b1 可部署，b2 可载员；b8/b9 己方建筑扳手状态已知/激活。支持飞机奖励遥测的插件：b10 己方机场型有弹药飞机读数已知，b11/b12 离地/返航，b16–30 剩余弹药；b13 己方机场附近 5 格区域已探明。 |
| 76 | cargo | **v10（R8）** 载货**价值** = `StorageClass::GetTotalValue()` @0x6C9600（`TechnoClass::Tiberium`）；0 = 空 / 非采矿单位 |
| 80 | cargo_cap | **v10（R8）** 载货上限，**价值口径** = `Storage × TiberiumClass::Value`（与 `cargo` 同量纲，实测 `20×25=500`） |
| 84 | cargo_units_cap | **v10（R8）** 载货上限，**数量口径** = `TechnoTypeClass::Storage`（实测采矿车 20）|
| 88 | **unique_id** | **v11（R10）** 引擎 `AbstractClass::UniqueID`（`ScenarioClass::Instance->UniqueID` 单调分配）。**身份键 = (id, unique_id)**：同地址新对象一定换 uid；DLL 也会给新对象分配新 id、旧 id 立即失效 |
| 92 | **max_health** | **v11（R12）** 类型满血量 = `ObjectTypeClass::Strength`；`-1` = 没有类型对象（未知），正数才是满血值。训练侧 `hp_ratio = health / max_health`，不要再用 1000 归一 |
| 96 | **can_deploy** | **v13** 该类型是否支持部署（类型级，不是“当前可执行”）。来源见下；已部署后仍可能为 1，是否已部署看 `is_deployed` |
| 100 | **is_deployed** | **v13** 1 = 当前处于部署完成状态。GI 用 `InfantryClass::IsDeployed()`；载具用 `UnitClass::Deployed`；飞行器没有稳定布尔字段（只保留 `IsDeploying` 过渡，不能拿 Mission 28=Wait 冒充） |
| 104 | **deploy_state** | **v13** 0 未部署 / 1 正在部署 / 2 已部署 / 3 正在取消部署（载具的 `Deploying/Undeploying` + `FootClass::IsDeploying`） |
| 108 | **deploy_kind** | **v13** 0 无 / 1 变成建筑（MCV，`DeploysInto`）/ 2 原地固定（GI，`Deployer`）/ 3 载具模式（换武器/buff，`DeployToFire`/`IsSimpleDeployer`）/ 4 飞行器模式（近似）/ **5 建筑切换主要建筑** |
| 112 | **is_primary** | **v14** 1 = 建筑是所属房的主要建筑（主生产/主防御/主兵营等）；非建筑恒 0 |

**v13/v14 部署口径**：`can_deploy` 是**类型级**能力，来源为步兵 `InfantryTypeClass::Deployer`、载具 `UnitTypeClass::DeploysInto` / `DeployToFire` / `IsSimpleDeployer`、建筑 `BuildingTypeClass::Factory != None`；飞行器暂用 `TechnoTypeClass::DeployTime > 0` 近似。**不要**用 `DeployTime > 0` 判断载具：实测 Stryker IFV `DeployTime=0.021` 但部署无效果；GI `DeployTime=0` 但 `Deployer=1`。`is_deployed` 是当前状态；已部署单位 `can_deploy` 仍可为 1。建筑使用 `is_primary`，不是 `is_deployed`。


v15 的可转换载具从引擎读取展开标志以及当前和待执行的 `Unload` 任务。原生展开刚受理、车辆仍存活时，插件在命令回执之前刷新该车辆的 `deploy_state`，因此同一引擎帧也可能出现新的 `seq`。后续观测在帧末读取当时的部署状态。

**暂缺字段**：`group`（编组号 0-9）。本版 YRpp 未声明对应成员，需要先从引擎反推偏移（P2 未做，改列 **P3**）；
在此之前「编组」只能通过 ctrl 下发 `assign_group`，读侧拿不到当前编组。

**写入策略**：每帧只写 `entity_count` 条实体记录，每条 116 字节。默认允许写满 16384 个实体槽。
可通过 `ObsMaxEntities` 显式调低上限，配置范围为 200 至 16384。头部的 `max_entities` 始终是段容量。

### 2.5 读算法（参考实现 `tools/yr_observe.py`）

```python
a = unpack(block)            # 先读一次
if a.seq & 1: retry          # 写入中
b = unpack(block)
if a.seq != b.seq: retry     # 期间被写过 → 重试（最多 300 次，每次 0.5ms）
use b                        # seq 稳定且为偶 → 一致快照
```
读侧**必须**按 `entity_count / type_count` 截断，不得读满容量；`max_entities` 用于确认读侧布局与游戏侧一致。

### 2.6 地形区（v6，偏移 1,343,908；独立 seqlock @@terr_seq@@）

**口径（重要）**：地形区**只编码引擎解析出的类型身份与真属性**，不做人工语义判定（既不预判「可碾」也不预判「挡路」）——
这些语义由模型从「类型 id + flags + 强度 + HP 变化」自己学。格阵里只放字典下标，字典带 @@hash@@（跨会话稳定）+ 名称 + flags + 强度。

| 区段 | 偏移 | 大小 | 内容 |
|---|---|---|---|
| 头部 | 1,343,908 | 14×4 B | @@terr_seq@@(奇=写入中) @@terr_frame@@ @@terr_match_id@@ @@terr_width@@ @@terr_height@@ @@terr_origin_x@@ @@terr_origin_y@@ @@terr_cells@@ @@terr_truncated@@ @@terr_scan_frame@@ @@terr_change_write@@ @@terr_hp_count@@ @@terr_overlay_count@@ @@terr_terrain_count@@ |
| 覆盖物字典 | 1,343,964 | 256×36 B | @@{hash, flags, strength, name[24]}@@（下标 = 引擎 @@OverlayTypeClass::Array@@ 下标） |
| 地表物字典 | 1,353,180 | 256×36 B | 同上（下标 = @@TerrainTypeClass::ArrayIndex@@） |
| 可破坏物 HP | 1,362,396 | 2048×8 B | @@{cell, hp}@@（稀疏：树等地表物的当前血量） |
| 变化环 | 1,378,780 | 256×16 B | @@{frame, cell, old_packed, new_packed}@@ |
| 格阵 | 1,382,876 | 512×512×4 B | 见下位域（只写 @@terr_cells@@ 个） |

**格阵位域（u32）**：@@[0:3]@@ LandType（0 Clear/1 Road/2 Water/3 Rock/4 Wall/5 Tiberium/6 Beach/7 Rough/8 Ice/9 Rail/10 Tunnel/11 Weeds）@@[4]@@ 有覆盖物 @@[5:12]@@ 覆盖物下标 @@[13]@@ 有地表物 @@[14:21]@@ 地表物下标 @@[22]@@ 桥 @@[23]@@ 遮蔽 @@[24]@@ 建筑 @@[25]@@ 载具 @@[26]@@ 步兵 @@[27]@@ 飞行器 @@[28]@@ 箱子 @@[29]@@ 墙类 @@[30]@@ 岩石 @@[31]@@ 保留。

**字典 flags**：覆盖物 b0 Wall b1 IsARock b2 IsRubble b3 Tiberium b4 Crate b5 Explodes b6 ChainReaction b7 Overrides；
地表物 b0 IsFlammable b1 WaterBound b2 SpawnsTiberium b3 IsVeinhole b4 IsAnimated。
（@@[29]/[30]@@ 与字典 flags 同源，只是便利位；消费方应优先用字典里的完整 flags 与 hash。）

**写入策略**：换图/换局**全写**（含字典刷新）；之后每 @@ObsTerrainPeriod@@ 帧（默认 4）扫一遍，**只写变化的格**并追加变化环；
完全无变化则**不动 @@terr_seq@@**（读侧无需重读）。地图超过 512×512 时截断并置 @@terr_truncated@@。

### 2.7 生产队列 / 支援技能（v7，偏移 2,431,452；主 `seq` 保护）

> **produce 的当前状态（2026-10-18 更新，详见 `docs/produce-crash.md`）**：
> `produce`+`place` 能完整造出建筑并生效（电厂落地 `power_output` +200），也能造出单位（实测 `Chrono Miner`）。
> 但原版序列的最后一步 `FactoryClass::Unsuspend(false)` **会让引擎销毁工厂并崩溃**
> （`factories: array=1 → 0` + `internal error`，复现 4 次），所以默认 `ProduceStep=2` 跳过它。
> 代价：**不扣钱**、`progress_x1000` 恒 0。训练侧按 `GetCost` 自行记账，用「产物是否出现在实体表」判完成。

**生产 `prod[256]`（24 B/项）**：`house, kind, type_hash, progress_x1000, queued, flags`
（kind 1 建筑 2 载具 3 步兵 4 飞行器；flags b0 `IsSuspended`、b1 本机玩家、b2 完工待放、b3 完工状态已知、b4 `FactoryClass::OnHold` 缺钱停工、b5 缺钱状态已知。`OnHold` 不是取消或手动暂停；没有 b5 就不能推断资金状态。）
来源：逐房建筑上的 `BuildingClass::Factory` + 逐房 `Primary_For*` + **本 DLL 自建工厂登记表**（三源按指针去重）。

**支援技能 `supers[128]`（24 B/项）**：`house, type_hash, ready, charge_left, recharge_time, flags`
（flags b0 `IsPresent`、b1 `IsSuspended`、b2 `IsOneTime`、b3 `IsPowered`；
`charge_left` = `RechargeTimer.GetTimeLeft()` 剩余充能帧，`recharge_time` = `SuperWeaponTypeClass::RechargeTime`）。

头部：`prod_count / prod_cap / super_count / super_cap`（4×long）。超武类型名可从类型目录解析（目录里 kind=5 的条目 = 超武类型）。

**已知限制（诚实记账；2026-10-18 加深）**：ctrl `produce` 能成功建起 `FactoryClass` 且 `DemandProduction/Unsuspend` 返回成功（日志 `produce: house 0 -> ...`），
但引擎随后清掉该工厂的 `Object/QueuedObjects`（实测 `withFactory=0`，建筑未出现在地图上）——根因是 `house->FactoryPlants` 始终为空（日志 `plants_total=0`，
即原版侧栏那套记账没补），列为待办 P3b-2。

> **⚠️ 危险（本轮实测，务必先读）**：一旦走到「工厂真的建起来 + 排产启动」这条路径，引擎会在约 1 帧后**弹内部错误并崩掉进程**。
> 崩溃日志序列固定：`produce: house 0 -> Allied Power Plant …` → `factories: array=1 plants_total=0` → `factories: array=0` →
> `window: dialog text: Yuri's Revenge has encountered an internal error`。4 次实验里 **3 次崩、1 次存活数分钟**（同一份 DLL、同场景、同序列），
> **未找到稳定的触发条件** ⇒ **不要在任何训练循环里使用 `produce`**，直到 P3b-2 补齐记账。
> 另：构建期做过一次 A/B，曾以为「produce 前的 `CanBuild` 前置查询」是原因；第 4 次实验推翻了该结论（关掉前置查询照样崩），
> 所以 `ProducePrecheck` 现在只按「省一次查询」保留，缺省 0（见 §4），**不是**安全开关。

**引擎原生生产（AI/正常侧栏流程）读数正常**：实测 AI 房 `house=1` 在造 `Allied Power Plant`，`progress_x1000=759` ✓。

### 2.8 局身份检测（`in_match` / `match_id` 的来源与不变式）

**为什么重要**：`match_id` 是「换局即作废」的总开关——实体 id 表、地形区缓存、命令环都靠它识别新一局；
`in_match` 是命令闸（`ProcessCommands` 在它为 0 时**直接返回**，命令被静默丢弃）与生产/支援技能区（§2.7）的开关。

**旧实现的缺陷（在 MO 上暴露）**：这两个字段原先只在「我们自己的开局路径」里置位（`Spawn_StartGame` →
`ScenarioClass::StartScenario` 返回后）。而 MO 的开局由 `cncnet5.dll` 的 spawn 流程负责（不是 Ares），`WinMain` 的两处开局调用点
已被 **cncnet5.dll** 改写（实测字节 `E8 08 57 73 6B` → 重定向到它自己的 `0x6BBC24E0`；归属证据见 `docs/mental-omega.md` §3.1）。
我们按原字节做签名校验的补丁会 `FAIL` 并安全跳过
⇒ 在 MO 上 `in_match` / `match_id` **恒为 0**，并连带：所有 ctrl 命令被丢弃、生产/支援技能区不写、
地形区不会因换局重建。

**现实现（三个来源，一处记账 `BeginMatch()`）**：

| 来源 | 触发 | 说明 |
|---|---|---|
| `scenario-start` | 引擎 `ScenarioClass::StartScenario` 入口（VA `0x683AB0`，入口 6 字节 `81 EC EC 00 00 00`） | **运行时**挂钩（先校验字节，不匹配就只记日志、不写），覆盖任何开局路径，含 MO/Ares |
| `scenario-observed` | 帧边界发现「场景键」变化 | 兜底：即使上面那处被别的 DLL 占用（签名失配）也能识别 |
| `spawn` | 我们自己的 `Spawn_StartGame`（原版路径） | 等价路径：只置 pending，提交仍由帧边界做 |

**场景键**（识别「同一进程内换了局/换了图」）：`Fnv1a(ScenarioClass::FileName 或 Game::ScenarioName)`
⊕ `Width×131+Height`（仅在为正时）⊕ `HouseClass::Array.Count`；房屋数为 0 时键 = 0（= 不在对局）。

**两个实测教训**（都踩过）：
1. `ScenarioClass::UniqueID` 看着像「每局盐」，其实**局内会变**（实测 1043973 → 1047438），绝不能进键——早期版本把它算进去，
   结果每帧都判定为新局，`match_id` 每帧翻新、命令环每帧被清空；
2. `Width/Height` 在 spawn 生成图上实测是 `-1`（无效值），所以只在为正时参与键。

**提交动作**：`BeginMatch()` 生成新 `match_id`、写 `seed`/`startFrame`、`inMatch = 1`，并**清空**命令环 +
幂等环 + 地形缓存（`g_terrPrevMatch = -1`）；换局时训练侧只需盯 `match_id` 是否变化。

**实测（2026-10-16）**：
- 原版实例（Barrel.mmx + 10 单位）：`match: begin #1 via scenario-start frame=1 id=2037308120`；6 秒后复查 `match_id` 不变、
  `stop` 命令 `1 accepted`（1.6 ms）、`cmd_done=1`（命令通道在检测生效后照常工作）。
- **MO 活目录**（`E:\Mental Omega`，走 `VOLKNET-MO-Launch`）：
  `spawn: call-site patches: 0x48CDD3=FAIL 0x48CFAA=FAIL`（根因仍在）+ `match: StartScenario(0x683AB0) entry hook installed` +
  `match: StartScenario entered #1 (hook=1)` + `match: begin #1 via scenario-start frame=1 id=2133742637 scen=SHEART.MAP houses=14`；
  obs/ctrl 双端 `in_match=1`、`match_id=2133742637`（此前恒为 0），地形区与生产/支援技能区随之开始写入。

**已知限制（诚实记账）**：
1. `in_match` 目前只表达「已进对局」：回到菜单/换局时若场景键不变（同图同房数），它不会回落为 0——
   训练侧应以 `match_id` 变化（而非 `in_match` 跳变）判断换局；
2. 若 `0x683AB0` 被别的 DLL 占用（日志会打印 `SKIPPED (signature mismatch)`）**且**同一进程内同图同房数重开一局，
   兜底键可能不变 ⇒ 该局不会被识别为新局；
3. 配置 `MatchDetect`：1 = 开（默认）、0 = 关（退回旧行为，A/B 排查用）、2 = 另打诊断行。
### 2.9 建筑放置查询 `canplace`（v8，偏移 2,440,684；独立 seqlock `place_seq`）

**目的**：训练侧要的是「这个建筑能不能放在这格」的**原生裁定**，而不是让模型自己猜（地基尺寸、地形、水陆、占位、邻近基地…）。这里把引擎自己的判定逐格问一遍，答案摊成掩码。

**原生判定**：`BuildingTypeClass::CanPlaceHere(CellStruct* cell, HouseClass* owner) const`，VA `0x464AC0`（`__thiscall` + 2 栈参数，`ret 8`）。遭遇战还调用游戏界面的 `DisplayClass::PassesProximityCheck` 检查扩建距离和权限。本机玩家的常规建筑调用摆放界面的 `0x4A9070` 黑幕检查。会绕过该检查的地块转换类型和编辑器模式继续按地基地块检查黑幕。
入口前 12 字节是「可任意放置」类标志的短路（`mov al,[ecx+0x1703]` → 置位即 true），否则尾部转 `0x71614C` 继续判。
**`place` 命令（ctrl opcode 6）用的是同一个函数**——「能不能放」与「放不放得下」是同一口径。

**命令（ctrl opcode 7，无副作用）**：`p1` = 类型 hash（`Fnv1a(BuildingTypeClass::Name)`，客户端给 `--type` 名即可）、`p2` = 房号（`-1` = 本机玩家）。
回执 `1 accepted` 表示扫描已排队；错误：`-21` 类型不存在、`-28` 类型不是建筑（例如给了载具）、`-29` 配置关闭（`PlaceScan=0`）、`-30` 扫描起不来（地图尺寸/共享内存）。

**扫描是异步的**：满图 512×512 = 262,144 格，逐格调用一帧做完会掉帧 ⇒ **每帧评估 `PlaceScanPerFrame` 格**（默认 8192），`place_state` 走 `1 → 2`。

| 段内偏移 | 字段 | 含义 |
|---|---|---|
| +0 | place_seq | 独立 seqlock（奇 = 写入中；每批 ±1） |
| +4 | place_frame | 最近一批写入时的引擎帧号 |
| +8 | place_match_id | 局身份（换局即作废） |
| +12 | place_type_hash | 查询类型（名称 hash） |
| +16 | place_house | 查询房号 |
| +20 | place_state | **0 = 无结果/已作废，1 = 扫描中，2 = 完成，负 = 错误码**（-22 房/类型没了、-28 非建筑、-29 配置关、-30 地图尺寸无效、-31 扫描途中换图） |
| +24 / +28 | place_total / place_scanned | 需评估格数 / 已评估格数 |
| +32 | place_ok | 已评估里「可放」的格数 |
| +36 / +40 | place_width / place_height | 格阵尺寸（v11 起 = `MapClass::Instance.MapCoordBounds` 的宽高；旧版是 `MapRect`） |
| +44 / +48 | place_origin_x / place_origin_y | 格阵原点（同上） |
| +52 / +56 | place_req_lo / place_req_hi | 请求标识（回填 ctrl 幂等键） |
| +60 | place_flags | b0 = 地图超容量被截断 |
| +64 | **place_mask[262144]** | **1 B/格，1 = 可放**；行优先 `i = y*width + x`，坐标 = origin + 下标 |

**坐标口径**：掩码按**格坐标**索引；实体表的 `x/y` 是**世界坐标（lepton，256/格）**，`格 = (x >> 8, y >> 8)`。
已用受控实验核对：把单位移到格 (40,60) → 世界坐标 (10368,15488) = (40.5,60.5)×256，且地形区「该格有载具」位恰好在 (40,60) 亮起。库侧封装为 `Bridge.cell_of(entity)`。

**实测（2026-10-17）**：
- 原版实例（Barrel 70×73 = 5110 格）：全图扫描 **0–15 ms**；`Allied Power Plant` 可放 768 格、`Yuri Construction Yard` 306 格（地基/规则不同 ⇒ 掩码不同）；
  可放格地板分布 = Clear 182 / Road 327 / Rough 259，**水里 0 格**；地形区标为「建筑/载具占位」的格 **12/12 判为不可放**。
- MO 活目录（`SHEART.MAP` 106×130 = 13,780 格）：62 ms 全图，`Power Plant` 可放 290 格（house=3 = 本机玩家），`bbox=(61,18)-(105,98)`。
  MO 上**非提升会话也能下发 canplace**（回执 `1 accepted`，26.9 ms）——写侧权限的旧结论在 ctrl v3 上不成立，见 §6。

**诚实限制**：
1. `CanPlaceHere` 本身不检查黑幕。带 `placement-shroud-guard v1` 的插件在遭遇战或启用 `ObsRespectShroud` 时先检查完整的原生占地，任一占地未探索便排除此位置；不检查开启薄雾时的临时遮蔽。早期插件直接使用 `CanPlaceHere`，因此可能返回黑幕里的位置。
2. v11 起掩码按 `MapCoordBounds` 扫描（格，闭区间），不再用 `MapRect` 的 61×65；实测 125×125 图扫 15,625 格。`MapCoordBounds` 仍是**包围盒**，盒外格一律 `None`；盒内格也以 `CanPlaceHere` 的原生结果为准（不是全 true）；
3. 扫描途中换图 → `place_state = -31`；扫描中再次发起查询 → 旧结果作废、按新类型重扫；
4. 判定是「当前这一帧的世界状态」：建筑/单位移动后要重扫（同 `req` 的重复投递只会回放旧回执，不会重扫——需要重扫请换 `req`）。
### 2.10 建造可用性 canbuild（v9，偏移 2,850,348；独立 seqlock build_seq）

**目的（需求 R1）**：给定类型，桥要能以**三态**回答「可造 / 不可造（含原因）/ 未知」，并且与 place 段同形、异步就绪、带独立 seqlock。

**原生判定**：`HouseClass::CanBuild(TechnoTypeClass const* pItem, bool buildLimitOnly, bool allowIfInProduction)`，VA `0x4F7870`
（`__thiscall` + 3 栈参数，`ret 0xC`；撤销（capstone）确认三类返回点族：`mov eax,1` / `xor eax,eax` / `or eax,0xffffffff`，
对应 YRpp `CanBuildResult { Buildable=1, Unbuildable=0, TemporarilyUnbuildable=-1 }`）。

**命令（ctrl opcode 8，无副作用）**：`p1` = 类型 hash（**0 = 全表扫描**）、`p2` = 房号（`-1` = 本机玩家）。
- **定向查询当场算完**：回执直接给三态 `pre_state`（1 可造 / 0 不可造 / -1 暂不可造 / 9 未知）+ `pre_reason`，`error` 文本同时给人类可读答案；
- **全表查询异步**：每帧评估 `BuildScanPerFrame` 个类型（默认 32），`build_state` 走 `1 → 2`；
- 错误码：`-21`（类型不在目录里）、`-22`（房不存在）、`-33`（`BuildScan=0` 关闭）、`-35`（扫描起不来，如目录为空）、`-34`（扫描途中目录变了）。

| 段内偏移 | 字段 | 含义 |
|---|---|---|
| +0 | build_seq | 独立 seqlock（奇 = 写入中；每批 ±1） |
| +4 | build_frame | 最近一批写入时的引擎帧号 |
| +8 | build_match_id | 局身份（换局即作废） |
| +12 | build_house | 查询房号 |
| +16 | build_state | 0 无结果/已作废 / 1 扫描中 / 2 完成 / 负 = 错误码 |
| +20 / +24 | build_total / build_scanned | 需评估类型数 / 已评估类型数 |
| +28 / +32 / +36 / +40 | build_can / build_cannot / build_temp / build_unknown | 三态计数 |
| +44 / +48 | build_req_lo / build_req_hi | 请求标识（回填 ctrl 幂等键） |
| +52 | build_flags | b0 = 定向单类型查询 |
| +56 | build_type_hash | 定向查询的类型（0 = 全表） |
| +60 | build_catalog | 扫描开始时的类型目录条数（读侧据此确认下标范围） |
| +64 | **build_mask[2048]** | **下标 = 类型目录下标**；0 未知 / 1 可造 / 2 不可造 / 3 暂不可造（引擎 -1） |
| +2112 | **build_reason[2048]** | 原因码：0 无 / 1 没有生产建筑 / 2 资金不足 / 3 到建造上限或临时不可造 / 4 其它（前置/科技/房限制）/ 9 该下标没有可评估的类型对象（超武等） |

**原因码怎么来的（诚实口径）**：引擎只给三态、不给原因，所以原因是**独立探针**的结果，与引擎三态一起上报、两者都不藏：
先问一次「只查建造上限」的 `CanBuild(type, buildLimitOnly=true, …)`，再查 `type->FindFactory(false, true, true, house)`（有没有能生产的建筑）
与 `house->Balance < type->GetCost()`（钱够不够），都不匹配则记「其它」。**未细分**的正是「前置/科技不足」这一类
（引擎内部走建筑前置表，本轮没有把它拆开）；读侧看到的 `other_prerequisite_or_tech` 是**兜底桶**，不是精确判定。

**实测（2026-10-18，stock inst12，Barrel.mmx，573 类型）**：

| 用例 | 结果 |
|---|---|
| 定向 `GAPOWR`（本机房还没有建造厂） | `cannot` + `no_producer_building` |
| 定向 `NukeSpecial`（超武，无建造对象） | `unknown` + `no_type_object` |
| 定向不存在的类型 `NoSuchTypeZZZ` | 命令状态 `-21`，`fault=1`（模型选错） |
| 部署 MCV 出建造厂后再问 `GAPOWR` | **`can`**（同一进程内由不可造变可造 ⇒ 查询是活的，不是缓存） |
| 有建造厂后问 `GAPILE` | `cannot` + `other_prerequisite_or_tech`（要先有电厂，符合规则） |
| 全表扫描（house 0，573 类型） | `state=2`，can 1 / cannot 560 / unknown 12，**15 ms** 扫完（异步分批，不掉帧） |
| 全表扫描（AI 房 house 1 / house 2） | can 22 / cannot 539 / unknown 12（有基地的房能造的明显更多） |
| 原因分布（house 0 全表） | `no_producer_building` 496 + `other_prerequisite_or_tech` 64 |

**诚实限制**：
1. 三态是**引擎口径**：`allowIfInProduction` 固定用侧栏那版（true），所以「已在产」不会被当成「不可造」；
2. 原因码里的「其它」是未细分桶（见上）；
3. 结果是**当前这一帧世界状态**：房子/工厂变化后要换 `req` 重发（同 `req` 只回放旧回执，不会重扫）；
4. 超武（`kind=5`）没有 `TechnoType` 对象 ⇒ 一律 `unknown`；要用支援技能请走超武通道（`supers[128]`）。
### 2.11 停更状态与存活旁路（v9，需求 R2 + R5）

**问题**：观测段一旦停更（对局结束 / 载入中 / 暂停 / 退出），读侧只看到「帧号不动」，无法区分「游戏在推进只是这一帧没写」与「写侧死了/退出了」——这就是**静默失读**。

**做法（两处，一处写）**：
1. **停更镜像**（主段内，偏移 +2,854,508，6×long）：`live_seq, live_writer, live_tick, live_state, live_reason, live_flags`。
   这 6 个字段写在**主 seqlock 之外**，所以主段快照冻结时它们仍在更新（每帧 1 次）。
2. **独立存活段**（R5）：`Local\RA_r_live_<hash>`，magic `0x4C724152`（RArL），**72 B**，进程启动（Syringe 握手）就建立、
   **每帧都写**（含暂停/载入/退出路径）。`Obs=0` 时主段根本不建，只有这一段存在——这就是「主段失效时仍能判断游戏是否在推进」的实现。

| 存活段字段（偏移） | 含义 |
|---|---|
| +0 / +4 | magic / version(=1) |
| +8 | seq（奇 = 写入中） |
| +12 | writer（写侧心跳，每帧 +1） |
| +16 | tick（最后写入时刻 `GetTickCount`；同机可比 ⇒ 读侧算年龄） |
| +20 | frame（引擎帧号） |
| +24 / +28 | in_match / match_id |
| +32 | defeated（本机玩家是否已败） |
| +36 | **state**：1 = 主段在按帧推进 / 0 = 主段停更（原因见 reason） |
| +40 | **reason**：0 推进中 / 1 未进局 / 2 载入中 / 3 暂停 / 4 正在退出 / 5 主段被 `Obs=0` 关闭 / 6 引擎未就绪 / 7 写侧异常 / 8 对局已结束 |
| +44 | houses |
| +48 / +52 | obs_ok / ctrl_ok（本进程是否建起主段 / 命令段） |
| +56 / +60 | main_tick / main_frame（主段**最后一次真正写入**的时刻与帧号 ⇒ 主段陈旧度可算） |
| +64 | pid（写侧进程 id，**每次写入都刷新**：Syringe 是「宿主 + 游戏」两个进程，只写一次会拿到已退出宿主的 pid） |

**原因怎么定**：写侧一处推导（`ComputeLiveReason`）：`Obs=0` → 5；引擎模块还没映射 → 6；`ctrl->inMatch` 且没暂停 → 0；
暂停引用计数 > 0 或训练侧 `paused` → 3；`StartScenario` 已进入但身份未提交 → 2；曾经进过局又回到菜单 → 8；否则 1。
硬置位（退出）优先：`DllMain(DLL_PROCESS_DETACH)` 写最后一条 `reason=4`（不再读任何引擎对象，只写时间戳/心跳/原因），
这样**读到陈旧页面的读侧也能知道是「游戏退出了」**。

**读侧**（`tools/yr_observe.py` / `tools/ra_r_bridge.py`）：
- `alive_report(instance, seconds, stall_ms)` → `{frame, frame_delta, in_match, match_id, defeated, state, reason_name, age_ms, main_age_ms, write_side_alive, stalled, verdict}`；
  `verdict`：`running`（写侧在动且主段在更新）/ `write_side_ok`（写侧在动但主段停更，原因见 reason）/ `stalled`（**写侧自称在跑**却心跳过期 ⇒ 大概率卡死）/ `gone`（pid 已不存在 ⇒ 进程没了）；
- `--live`（CLI）与 `Bridge.alive() / liveness()`（库）；主段不可用时 `Bridge.state()` **不抛异常**，改为回 `{obs_unavailable: true, reason, frame, in_match, match_id, defeated, live_reason}`；
- 需要主段的接口（`entities()/terrain()/build_table()` 等）在无主段时抛**明确异常**，不会静默给空数据。

**实测（2026-10-18，stock inst12）**：

| 用例 | 结果 |
|---|---|
| 正常局内 | `state=1 reason=running age_ms=0`；1 s 采样 `frame_delta=2094 heartbeat_delta=2094 progressing=true verdict=running` |
| `ctrl.pause()`（跳帧暂停） | 主段帧号 **冻结**（224417 → 224417），存活段心跳继续涨（224781 → 225111），`state=0 reason=paused`，`main_age_ms=1172` |
| `resume()` | `frame_delta=960 verdict=running` |
| `Obs=0`（主段不建） | `obs_ok=0 main_tick=0`；存活段 `reason=obs_disabled`、心跳 1 s 涨 8536、`frame=89635 in_match=1 match_id=1988539154` ⇒ **主段完全不在也照样能判断游戏在推进** |
| `Obs=0` 时的库行为 | `Bridge.version() = -1`、`obs_ok() = False`、`state()` 退到 `{obs_unavailable: true, reason: 「obs 未存在/未初始化/版本不符」, frame, in_match, live_reason: obs_disabled}`；`entities()` 抛 `RuntimeError(观测主段不可用…)` |
| 进程已退出（pid 不存在） | `verdict=gone`（`write_side_alive=false`）——**不靠心跳年龄猜**，直接判进程没了 |
| `Bridge.alive(0.5)` / `liveness()` | 两者**字段一致**（都含 `verdict`/`write_side_alive`/`stalled`/`main_age_ms`）：`verdict=running reason=running frame_delta=2338` |

**启动瞬态实测（2026-10-18，干净状态冷启动，60 ms 采样，`reason` 变化序列）**：

```
+0.00s  （无映射）    verdict=gone          ← 游戏还没起
+0.61s  exiting      hb=2 state=0          ← Syringe 宿主进程 --detach 后退出，DllMain 写 reason=4
+0.73s  pre_match    hb=3 state=0          ← gamemd.exe 接手，reason=1（未进局）
+6.19s  running      frame=55 hb=59        ← 进局，reason=0
```

**这张表暴露了两件事，如实记录**：
1. **多进程下的 `exiting` 是假信号**：`+0.61s` 那条是 Syringe **宿主**进程退出写的，游戏本身正在启动。
   ⇒ 读到 `reason=exiting` 时**必须同时看 `write_side_alive`/`pid`**：pid 还在 ⇒ 大概率是宿主退出、游戏仍在（本文件 §2.11 末尾的限制 3 就是这个意思，现在有了实测时间线）；
2. **`reason=loading`(2) 没有出现**：`pre_match` 直接跳到 `running`（中间 5.5 s 的载入期一直是 `pre_match`）。
   说明 `ComputeLiveReason` 里「`StartScenario` 已进入但身份未提交 ⇒ 2」这条分支在这条路径上**不成立**（`ScenarioClass::StartScenario` 钩子在这条 spawn 路径上没被我们命中，或身份提交与载入在时间上不重叠）。
   ⇒ 载入期读侧看到的是 `state=0 reason=pre_match`，**仍然不是静默**（`pre_match` 明确说「还没进局」），所以 R2 的目标满足；
   但「载入中」这个更细的原因**未实现可用性**，故不宣称已验证。

**原因码验证状态（诚实账）**：

| reason | 含义 | 是否实测 | 说明 |
|---|---|---|---|
| 0 | 推进中 | ✅ | 局内常态；`state=1` 且心跳随帧涨 |
| 1 | 未进局 | ✅ | 冷启动 `+0.73s` 那条 |
| 2 | 载入中 | ❌ | **未观测到**（见上，`pre_match` 直接跳 `running`） |
| 3 | 暂停 | ✅ | `ctrl.pause()` 实测 |
| 4 | 正在退出 | ✅ | 进程退出时写入；**注意宿主进程也会写**（见上） |
| 5 | 主段被 `Obs=0` 关闭 | ✅ | `Obs=0` 实例实测 |
| 6 | 引擎未就绪 | ❌ | 代码路径存在（`GameMapped()` 为假时），本轮未构造 |
| 7 | 写侧异常 | ❌ | 同上 |
| 8 | 对局已结束 | ❌ | **未观测到，但代码路径确认可达**：帧边界场景键归零（房屋数组清空/离开场景 ⇒ `ctrl->inMatch=0`）且 `g_liveEverMatch` 为真时返回 8（`yr_hook.cpp` 帧边界分支）。headless 下无法脚本化打完一局，故无活样本 |

> 结论：R2 的**机制**已完成（停更必有显式原因位 + 心跳 + pid，读侧永不静默）；
> 9 个原因里 **5 个有实测样本**，另外 4 个（2/6/7/8）是有代码路径但**没有实测证据**的，这里如实列出，不算「已验证」。

**诚实限制**：
1. `reason` 是**写侧自述**：进程被硬杀时没有最后一条，读侧只能靠 `pid` 不存在判 `gone`（已实现）；
2. `stalled` 只在「写侧自称在跑（reason=0）但心跳过期」时给——载入/暂停/菜单期间不写心跳是正常的（那时 reason 也不是 0），不报 stalled；
3. 多进程现实：Syringe 宿主进程退出时会写 `reason=4`，游戏进程随后的写入会把原因改回真实状态 ⇒ 读到 `exiting` **未必**游戏已退出，要结合 `pid` / `write_side_alive` 判断（如实记录，不粉饰）。
### 2.12 矿格储量 `ore`（v10，偏移 2,985,608；独立 seqlock `ore_seq`；需求 R8）

数据来源是**引擎自己的**接口，不是猜的偏移：

| 接口 | VA | 语义 | 证据 |
|---|---|---|---|
| `CellClass::GetContainedTiberiumIndex()` | 0x485010 | 该格矿种下标（`-1` = 无矿） | `yrpp/CellClass.h:162`（`JMP_THIS`） |
| `CellClass::GetContainedTiberiumValue()` | 0x485020 | 该格矿**价值**（= 储量 × `TiberiumClass::Value`） | `yrpp/CellClass.h:165` |

**头部（16×long = 64 B）**

| 偏移 | 字段 | 含义 |
|---|---|---|
| 0 | ore_seq | 独立 seqlock（奇=写入中/偶=可读；每次写 +2） |
| 4 | ore_frame | 最近一批写入时的引擎帧 |
| 8 | ore_match_id | 局身份（与头部 `match_id` 同源；换局即作废） |
| 12 | ore_width | 格阵宽 |
| 16 | ore_height | 格阵高 |
| 20 | ore_origin_x | 格阵原点 X（`MapRect.X`） |
| 24 | ore_origin_y | 格阵原点 Y |
| 28 | ore_cells | 已写格数（`width*height`，超容量则截断） |
| 32 | ore_truncated | 1 = 地图超 `512×512`，只写了前 `ore_cells` 格 |
| 36 | ore_total | **全图矿价值合计**（可直接当资源量） |
| 40 | ore_riched | **有矿的格数** |
| 44 | ore_reserved[0] | 实际用途：扫描**轮次** `ore_pass`（每扫完一遍 +1；周期重扫开启后持续增长） |
| 48 | ore_reserved[1] | 实际用途：上一遍扫完时的**帧号** `ore_done_frame` |
| 52..60 | ore_reserved[2..4] | 预留 |

**逐格数据**：`ore_cell_value[262144]`，**u16/格**（偏移 2,985,672），行优先，`i = (y-origin_y)*width + (x-origin_x)`。

- `0` = 无矿；`>0` = 该格矿**价值**（已压到 65535 上限）。
- 要「矿石数量」而非价值：除以 `TiberiumClass::Value`（该矿种每单位单价）。
- u16 的理由：单格矿价值实测在百级（见下），量级足够；训练侧主要判断「哪片矿多 / 是否挖空」。

**节奏**：换局（`match_id` 变）或尺寸变化时从头全量重扫；之后每帧推进 `OrePerFrame` 格（默认 4096，clamp 64..65536），
单帧不卡顿。**当前只在换局时重扫**——矿被挖走不会自动跟随；需要按帧矿量的训练侧可读 `ore_total` 周期采样，
或等下一轮加变化环（与 §2.6 地形区的 `terr_changes` 同构）。

**实测**（inst12，Barrel.mmx，70×73）：`ore_cells=5110`、`ore_riched=88`、`ore_total=23700`、`ore_truncated=0`；
矿格样例 `(64,39,125) (65,39,200) (66,39,200) (67,39,175) (64,40,225) (65,40,300)`。

读侧：`obs.ore(p)` → 头部 + `value[]` + `riched_cells[(x,y,value)]`；CLI `--ore` / `--ore-cells N`。

### 2.13 常规观测可建造表（v15，偏移 4,039,152）

游戏在帧末为本机玩家发布 `HouseClass::CanBuild(type, false, true)` 的结果。主 `seq` 同时保护可建造表和它对应的类型目录。玩家或目录变更时立即更新。影响前置科技、建筑、工厂或队列的已知状态发生变化时重新评估，另每 15 个引擎帧刷新一次以覆盖模组特有条件。`BuildScan` 控制 opcode 8 诊断命令，常规观测表随主观测发布。

| 段内偏移 | 字段 | 含义 |
|---|---|---|
| +0 | state | 0 未就绪，1 已评估。已评估且没有可造项是有效结果 |
| +4 | frame | 本表实际评估时的引擎帧号 |
| +8 | match_id | 评估所属对局 |
| +12 | house | 当前玩家房号（`HouseClass::ArrayIndex`） |
| +16 | catalog_count | 有效掩码长度，对应主观测 `type_count` |
| +20 | catalog_stamp | 本进程的类型目录版本号，目录重建时递增 |
| +24 | generation | 本进程完成的评估次数 |
| +28 | reserved | 保留 |
| +32 | mask[2048] | 每项 1 字节，依照 `types` 下标排列。0 未评估（如超武），1 可造，2 不可造，3 暂时不可造 |

`state=0` 表示玩家、对局或类型目录未就绪，也用于玩家已失败或可造类型超出目录容量的情况。诊断日志中的 `obs-build` 给出本次扫描耗时和累计的平均耗时、最大耗时，单位为微秒。

### 2.14 常规观测建筑放置候选（v15，偏移 4,041,232）

插件从本机玩家的建筑、防御主工厂以及自有建筑的工厂读取当前产物，按建筑类型去重。普通建筑从开始生产起检查基地周边，待放置时继续分批检查地图。每帧最多检查 2,048 个格，每种建筑最多检查 512 个格。列表满 128 格后每次更新最多替换 32 格，继续发布其他通过检查的格子。每批用引擎的 `CoordinatesLegal`、`CanPlaceHere`、遭遇战的扩建距离规则和 §2.9 的黑幕规则重新检查所有保留格。尝试放置时，opcode 6 按执行时的局面重新检查这些条件和完工状态。占地尚未探索时返回 `-41`。

- v22 在偏移 4,177,712 追加完整建筑放置位图，总长 262,340 字节，接续后观测大小为 4,440,052 字节。9 个 32 位字段的表头记录状态、对局号、玩家、帧、类型数和格子范围，之后最多 8 条类型记录；每条有 `ini_id`、类型哈希、采样帧、标志、合法格数，以及与地图坐标同序的 32,768 字节位图。低位优先，1 表示通过该局当前放置规则。标志必须为 7，即已采样、产物待放且地图扫描完整。扫描逐格执行 `CanPlaceOrdinaryBuilding`。遭遇战会附加游戏的 `PassesProximityCheck`；其他模式仅在 `EnforceBaseAdjacency=1` 时附加此检查。启用尊重黑幕时也按建筑占地检查视野。结果针对已完成且可放置的普通建筑类型发布，锚点变化时重扫，否则至少每 10 帧刷新。读侧必须核对对局、玩家、帧、地图几何、完整标志和位图格数。
- 完整位图是游戏原生规则在当前模式及当前配置下的合法位置集合。它与地图坐标合法区和累计可玩区域是不同的证据；脚本可将完整格子集直接交给选址器，同时仍保留地图与身份校验。位图没列出的格子不得靠估算扩建范围补入。命令执行仍会按当时游戏状态复核。

| 段内偏移 | 字段 | 含义 |
|---|---|---|
| +0 | state | 0 未就绪，1 已枚举当前产物。无当前产物时 `count=0` |
| +4 | frame | 观测所属引擎帧 |
| +8 | match_id | 对局身份 |
| +12 | house | 当前玩家房号 |
| +16 | count | 有效记录数量，最多 8 种建筑 |
| +20 | reserved | 保留 |
| +24 | types[8] | 每条记录 532 字节 |

每条记录起始处依次为五个 4 字节整数：建筑类型目录的 `ini_id`、显示名哈希 `type_hash`、该条结果的检查 `frame`、候选 `count`、`flags`。`flags` 的 bit 0 表示已有本批结果，bit 1 表示该类型至少一个产物已完成 54 步且待放置。对普通建筑，bit 2 表示本轮已遍历地图边界且没有因容量丢弃格子。对升级则表示宿主代表格和原点别名未被容量裁掉。一批结果只给出已通过检查的格子，缺项可能尚未扫描或已轮换。记录尾部依次为 128 组有符号 16 位坐标 `(x, y)`。常规观测与放置诊断段各自发布，诊断命令见 §2.9。

### 2.15 地图合法格掩码（v15，偏移 4,045,512）

地图边界或对局变化时，游戏按 `MapCoordBounds` 的格坐标矩形分批调用 `MapClass::CoordinatesLegal`。每帧最多检查 16,384 格。与同一对局的观测一起读取时，可复用完整结果，即使已经过去多帧。单位占位和建筑地基由相应的动作判定处理。

段头为八个 4 字节整数，依次是 `state`（0 未完成或不可用，1 完成）、扫描完成时的引擎 `frame`、`match_id`、`origin_x`、`origin_y`、`width`、`height` 和 `reserved`。掩码从段内 +32 开始，共 32,768 字节。格下标 `i = (y - origin_y) * width + x - origin_x`，按行优先存储。格对应 `mask[i >> 3]` 的 bit `i & 7`，1 表示引擎判定坐标合法。§2.13–§2.15 均由主 `seq` 保护。

### 2.16 付款与探索计数（v16–v17）

- v16：偏移 4,078,312 的两个有符号 32 位整数分别是己方未交付产物已付金额和其中已完工待交付的已付金额。不可用时为 `-1`。
- v17：偏移 4,078,320 的五个有符号 32 位整数依次为状态（0 不可用，1 有效）、采样 `frame`、`match_id`、已探索格总数和可用格总数。只在 `ObsRespectShroud=1` 的有效对局发布。格子须同时通过静态坐标合法掩码和 `MapClass::IsWithinUsableArea`。引擎的 `CellClass::AltFlags` 第一次出现 `Mapped` 后计一次；计数不随重新遮盖回退，最多每 15 游戏帧采样一次。结构受主 `seq` 保护，读侧核对局号和帧。

### 2.17 己方资产损失（v19）

- 偏移 4,078,340 起为五个 32 位整数：状态（0 不可用，1 有效）、局号、己方矿车被摧毁次数、己方建筑被摧毁次数、己方建筑转移给其他玩家次数。每局重新归零。
- 后接 64 条 16 字节的循环记录：游戏帧、引擎 `UniqueID`、类型哈希、原因（1 矿车摧毁、2 建筑摧毁、3 建筑转移）。第 `n` 次事件写入 `(n-1) % 64`；累计次数不会因为组间观测或循环覆盖而丢失。读取与实体表使用相同的主 `seq`。
- 使用游戏自身的销毁登记和每帧看到的生命状态、所有权转换。只记录原先属于本地玩家的建筑和矿车。正常出售和单纯从实体表消失不计损失；有显式换主时，即使建筑不再对本地玩家可见也只公开原先属于本地玩家的资产事件。
- 建筑自身修理走 opcode 9 的修理任务、无目标分支：用 `SetRepairState(1)` 开启引擎正常扣费修理；重复请求不会关闭扳手。工程师修理走原有的带目标分支。

### 2.18 玩家累计迷雾与探索范围（v21 / v23）

- v21 从偏移 4,144,944 起追加 32,768 字节 `unexplored_mask`，只标记原生探索扫描还未揭开的可用格。位数等于 `exploration_total - exploration_cells`。
- v23 在 v22（4,440,052 字节）之后追加 32,768 字节 `exploration_playable_mask`，总大小 4,472,820。位图在初始化探索扫描时从清理前的 `unexplored_mask` 复制；完全探索后仍保留。可用格包括原生探索计数范围，与移动候选的装饰边过滤无关。
- 两个位图共用 §2.15 的格坐标、索引和主 `seq`。只在有效的本地玩家视野下发布；读侧检查同一局、采样帧、合法格子和计数。已探索格是可用位图减去未探索位图，无需读黑幕中的实体。

### 2.19 原生移动目标与路径意图（v24–v27）

- v24 在 v23 段尾追加独立 seqlock 表：5 个 `int32` 表头，加最多 16,384 条 52 字节记录（`entity_id, unique_id, goal_x, goal_y, goal_valid, route_count, route_next, route[3][x,y]`），总大小 5,324,808 字节。每帧以 `(frame, match_id)` 对齐主观测，身份键仍为实体表的 `(id, unique_id)`。`route_next` 是当前正在执行/追踪路径点的零基下标，剩余路径包含该下标。
- v25 仅将尾表记录扩展为 60 字节，表偏移不变、总大小 5,455,880 字节；记录为 `entity_id, unique_id, goal_kind, goal_x, goal_y, goal_valid, goal_target_id, route_count, route_next, route[3][x,y]`。`goal_kind`：0 无目标，1 格点目标，2 可安全发布的可见实体目标，3 存在对象目标但未安全发布身份/坐标。无效/不可安全发布目标坐标为 -1，`goal_target_id` 只在匹配到实体表内可见对象时填写。敌方隐藏对象身份不通过该字段泄漏。消费者应按 `goal_kind` 判断，不能由 `goal_valid=0` 推断“确定无目标”。
- v26 在 v25 尾部追加原生 `NavQueue`。表头为 5 个 `int32`：`state, frame, match_id, row_count, capacity`；每个有效实体一条 344 字节记录（6 个 `int32` 行头 + 16 个 20 字节目标项），最多导出 16 个目标项。行头为 `entity_id, unique_id, state, original_count, token_count, truncated`；目标项为 `kind, x, y, valid, target_id`。队列为空是有效数据（`state=1, original_count=0, token_count=0, truncated=0`），段不可用、帧号/局号不一致或行校验失败则不发布该实体字段，不能把不可用当成空队列。v26 总大小为 11,091,996 字节，段偏移为 v25 总大小 5,455,880。
- v27 在 v26 尾部追加独立的原生 `PlanningNodes` 表，布局与 v26 完全相同，偏移 11,091,996，尾表结束总大小 16,728,112 字节。它保存尚未消费的未来规划事件；当前正在执行的事件已经进入 v25 的 `Destination`，不会重复放入 `PlanningNodes`。每个队列最多导出 16 项，`original_count` 与 `truncated` 独立保留。目标项 `kind` 0/1/2/3 分别表示无效、格点、可安全读取的可见对象、不可安全读取的对象；对象坐标与身份仍受可见性过滤约束。
- 消费者若要构造连续路线，应使用 `Destination`，再接**一个已确认的非空原生队列**。当 `NavQueue` 与 `PlanningNodes` 同时非空时，协议只保证两条独立队列都存在，不保证它们的执行先后；应保守地只保留当前 `Destination`，标记路线顺序不确定，并停止用两个队列的坐标做开图收益或队友预留。当前已验证普通的两点规划交接：`PlanningNodes[0]` 在目标切换时变成 `Destination`，随后从 `PlanningNodes` 消失；此证据不等同于证明双队列同时非空时的优先级。
- v27 的军犬实测也观察到上述交接。opcode 31 的原生移动规划偶尔会把请求格调整到相邻格。仅在同一玩家、同一单位的新规划移动事件和对应已安装节点都确认了同一相邻格时，回执才承认该调整。post_state 9 表示路线已排入，不保证每格原样命中。下游按读回的实际路径点估算。
- opcode 3 排入守卫任务。即使已经受理，单位也可能继续走向当前 `Destination`，到达后 `PlanningNodes` 仍可能保留旧点。观测保留原始队列，训练侧在守卫或停止状态只预留当前目标。

### 2.20 己方机动单位损失与间谍渗透（v28）

- v28 在 v27 尾部追加 6 个 `int32` 表头和 256 条 20 字节事件，偏移 `16,728,112`，总大小 `16,733,256` 字节。表头依次为 `state, match_id, total, capacity, mobile_destroyed, spy_infiltrations`。两个分类计数之和等于总事件数，局号变化时归零。
- 事件依次为 `frame, unique_id, actor_type_hash, target_type_hash, kind`。`kind=1` 表示己方机动单位被原生销毁登记证实，`actor_type_hash` 为该单位类型哈希，`target_type_hash=0`。事件同时覆盖矿车和辅助单位，奖励侧按当前规则筛选战斗单位。
- `kind=2` 表示本机玩家成功渗透了非盟友建筑。事件的 `unique_id` 是目标建筑引擎身份，`actor_type_hash` 为 `SPY` 类型哈希，`target_type_hash` 为目标建筑类型哈希。记录点是 `BuildingClass::InfiltratedBy`，移动命令或单位消失本身不会生成渗透事件。
- 循环历史容量为 256 条。事件带从 1 开始的累计序号；当本次采样跨过的序号超出保留历史时，消费者应将该批次标为不完整，不能按当前残存事件补齐缺失值。所有字段由主 `seq` 保护。

## 3. 实体 id 语义

- id 由本 DLL 分配（`EntityIdFor(ptr)`：指针 → id 的开放寻址哈希，65536 桶；`EntityPtrFor(id)` 用 id 直接索引，O(1)）。
- **仅在本局内稳定**：`match_id` 变化即全部作废；跨进程/跨局不要持久化 id。
- **v11（R10）起 id 不复用**：同一指针地址被新对象复用时，`EntityIdFor` 比对 `AbstractClass::UniqueID`；
  不同则**作废旧 id**（`EntityPtrFor(旧id) = nullptr`）并分配新 id。训练侧应同时记录 `unique_id` 作为第二重身份；
  看到「旧 id 消失 + 新 id 出现」是正常换对象，不是漂移。
- **对象销毁**：`WriteObs` 连续两帧没再看到该 id 就把 `EntityPtrFor(id)` 置空（留一帧缓冲给命令路径），
  避免控制指令打到已释放的内存；`EntityPtrFor` 也用最近两帧的 seen 记录兜底。
- 反查（控制指令用 id）：`EntityPtrFor` 只保证"本进程当前存活对象"；对象已销毁/被新对象取代 → nullptr。

## 4. 配置键（`RA_r.ini` / `SPAWN.INI` 的 `[Settings]`）

| 键 | 默认 | 作用 |
|---|---|---|
| `ObsFilter` | 0 | 1 = 公平可见口径（只给本机玩家可见信息） |
| `ObsMaxEntities` | 16384 | 实体表写入上限，可显式调低（200..16384） |
| `MatchDetect` | 1 | 局身份检测：1 = 开 / 0 = 关 / 2 = 另打诊断行（见 §2.8） |
| `PlaceScan` | 1 | 建筑放置查询开关：0 = 关（canplace 直接回 -29） |
| `PlaceScanPerFrame` | 8192 | 放置查询每帧评估格数（clamp 256..65536；越大越快、单帧越重） |
| `Obs` | 1 | 1 = 写主观测段；0 = **不建主段**，只写 72 B 存活段（§2.11，省内存/验证旁路） |
| `BuildScan` | 1 | opcode 8 建造诊断查询开关，0 时查询返回 -33。常规观测可建造表见 §2.13 |
| `BuildScanPerFrame` | 32 | canbuild 全表扫描每帧评估类型数（clamp 1..1024） |
| `OrePerFrame` | 4096 | **v10（R8）** 矿格扫描每帧评估格数（clamp 64..65536）；越小单帧越轻、扫完越慢 |
| `OrePeriod` | 300 | **v10（R8）** 扫完一遍后隔多少帧重扫（0 = 只在换局扫）。矿会被挖走，值越大矿量越滞后 |
| `ProduceStep` | **2** | produce 执行到哪一步：1 只排产 / **2 +主工厂与队列（默认）** / 3 +`Unsuspend`（**危险，会崩**）。见 `docs/produce-crash.md` |
| `ProducePrecheck` | 0 | produce 前是否做一次 `CanBuild` 前置查询（只为把答案记进 `pre_state`）；**不是安全开关**，见 §2.7 |
| `NoWindow` | 1 | 关窗口（IAT 打补丁，`ShowWindow`/`CreateWindowExA`） |
| `NoSound` | 1 | 关声（IAT 打补丁，Bink/DirectSound；`DirectSoundCreate` 回 `DSERR_NODRIVER`） |

## 5. 版本与兼容策略

- 布局版本写在头部 `version`。`tools/yr_observe.py` 按头部版本选择 v14 至 v28 布局，其他版本报错。
- 旧版历史：v3 = 全知版（实体 200、类型 512、无新字段）；v4 = 同布局 + 可见性过滤；v5 = 类型 2048 + 名称/属性、实体 16384 容量、8 个新实体字段；v6 = v5 + 地形区（§2.6）；v7 = v6 + 生产队列/支援技能（§2.7）；v8 = v7 + 建筑放置查询段（§2.9）。
- v9（2026-10-18）：v8 + 建造可用性段（§2.10）+ 停更镜像（§2.11）+ 类型目录每项 48 → **120 B**（加 `ini_id`/`name_len`/`ini_name`，需求 R6）。`sizeof = 2854532`。
- v15 在 v14 尾部增加可建造表、建筑放置候选和地图合法格掩码；v16 追加生产已付金额；v17 追加原生探索计数，并在现有实体标志内新增修理状态。
- v18 与 v17 都是 4,078,340 字节；v18 的黑幕过滤和探索计数改读引擎 `AltCellFlags::Mapped`。旧版的维修状态仍有意义，旧版探索计数不供训练使用。
- v19 追加己方资产损失计数与最近事件。旧版观察仍能读取，但不会生成新版资产损失计数。
- v19 是 4,079,384 字节。新增己方资产损失尾段（局号、可用位、累计矿车击毁/建筑击毁/建筑换主数，以及最近 64 条事件）。累计值用于跨采样间隔结算，事件用于记录可审计的证据；局号变化时清零。旧版读数缺失不等于零。
- v24–v27 追加原生移动目标、NavQueue 和 PlanningNodes 尾表，见 §2.19；此前 v23 区段的偏移保持不变。
- v28 在现有尾部追加机动单位损失与成功间谍渗透事件，见 §2.20；v27 及更早偏移保持不变。
- 新插件在己方实体的 `cap_flags` 中发布飞机读数：位 10 表示弹药已知，位 11、12 分别表示离地和返航，位 16…30 保存剩余弹药。返航要求飞机正在空中，并有实际的机场降落目标或正在执行 `Return` 任务。己方机场的位 13 表示周围 5 格内的有效地块均已探索（开启薄雾时还要求未被薄雾遮蔽）。实体表满时不发布机场区域读数；旧插件未置位时上层保留为未知。
- v14（2026-10-21）：v13 + 实体 `is_primary`（建筑主要建筑，1 个 long）。
  `sizeof(ObsBlock) = 4039152`；`SIZE_BASE = 2146768`；`PLACE_OFF = 3243544` / `BUILD_OFF = 3505752` / `LIVE_MIRROR_OFF = 3509912` / `ORE_OFF = 3509936` / `ORE_CELL_OFF = 3510000`。
- v13（2026-10-21）：v12 + 实体 `can_deploy` / `is_deployed` / `deploy_state` / `deploy_kind`（4 个 long）；`sizeof = 3973616`。
- v12（2026-10-21）：v11 + 头部 `user_input_locked` / `can_operate`（2 个 long；战役 Lock/Unlock input）；`sizeof = 3711472`。
  - v11（2026-10-19）：v10 + 原生侧栏段（`SB_OFF`）+ R9 格边界（头部）+ R10 `unique_id` / R12 `max_health`（实体）+ R13 断电累计（头部）；`sizeof = 3711464`，头部 33 long。
  - v10（2026-10-18）：v9 + 头部 `mode` + 矿格段 + 实体 `cargo/cargo_cap/cargo_units_cap`；`sizeof = 3580360`。
- 另有**独立存活段**（§2.11，`Local\RA_r_live_<hash>`，72 B，v1）：与主段解耦，`Obs=0` 时也存在。
- **v7 之后的行为变更（不改布局）**：局身份检测改为「引擎 `StartScenario` 入口运行时钩子 + 帧边界场景键」双源（§2.8）——MO/Ares 开局路径下 `in_match`/`match_id` 不再是 0。**布局未变**，读侧无需改动。
- **seqlock 极性**（v6 修正）：``seq` / `terr_seq` 为**奇 = 写入中、偶 = 稳定**，每次写入单调 +2。旧版实现里主 seq 实际恒为偶（写入期间不置奇），读侧只能靠「两次读值相等」兜底；v6 起双端都按标准极性走。
- 段大小 = `sizeof(ObsBlock)`；读侧映射同样大小，若不匹配（旧 DLL）`MapViewOfFile` 会失败并明确报错。

## 6. 控制通道 ctrl（**v5**，2026-10-19；旧 v1/v2/v3/v4 布局作废）

映射 @@Local\RA_r_ctrl_<tag>@@，magic `0x43724152`（"RArC"），**version 5**，**sizeof(CtrlBlock) = 3844 B**。

> v5 相对 v4 的变化：槽从 208 B 涨到 **216 B**（加 `post_state`/`post_entity_id`，需求 R11 deploy 后置状态），
> `slots_off=376` 不变，16×216 = 3456 ⇒ trailer 在 3832（`last_status`、`idempotent_hits`、**`last_fault`**）。

### 6.1 布局

| 偏移 | 内容 |
|---|---|
| 0 | magic(u32) |
| 4 | version(u32) = 5 |
| 8 | paused / steps / framesRan / currentFrame / unused / matchId / seed / startFrame / inMatch（9×long） |
| 44 | cmd_write / cmd_done / cmd_err（3×long） |
| 56 | **兼容视图** `long legacy[16][5]` = `{seq, opcode, entity_id, p1, p2}` —— 偏移与历史 v1 完全一致，旧脚本（20 B 步长）继续可用 |
| 376 | **扩展视图** `CtrlSlot slots[16]`，每槽 **216 B**：16×long `(seq, opcode, entity_id, p1, p2, req_lo, req_hi, type_hash, status, done_frame, fault, pre_state, pre_reason, type_ini_id, post_state, post_entity_id)` + `type_id[64]` + `type_ini_name[24]` + `error[64]` |
| 3832 | last_status（最近一次 status） |
| 3836 | idempotent_hits（因幂等键重复而跳过执行的命令数） |
| 3840 | **last_fault**（最近一次 `fault`，见 §6.4） |

两个视图按同一下标 `cmd_write % 16` 寻址：客户端两个视图都写（基本字段一致），**DLL 永远把执行结果写进扩展视图**。

### 6.2 命令与参数

| opcode | 名称 | entity_id | p1 | p2 |
|---|---|---|---|---|
| 1 | move | 执行者实体 id | 目标格 x | 目标格 y |
| 2 | attack | 执行者实体 id | 目标实体 id | — |
| 3 | stop | 执行者实体 id | — | — |
| 4 | deploy | 执行者实体 id | — | — |
| 5 | produce | 房号（-1 = 本机玩家） | 类型名 FNV-1a hash | 房号（兼容位） |
| 6 | place | 房号（-1 = 本机玩家） | 目标格 x | 目标格 y |
| 7 | canplace | 房号（-1 = 本机玩家） | 建筑类型 hash | — |
| 8 | **canbuild** | 房号（-1 = 本机玩家） | 类型 hash（**0 = 全表扫描**） | — |
| 9 | **mission** | 执行者实体 id | Mission 下标 0..31（见 §6.5） | 目标实体 id（0 = 无目标） |

类型 hash = `Fnv1a(TypeClass::Name)`（**显示名**）。注意显示名可能重复（§2.2），所以 `SlotSetType` 会把 `type_ini_id`/`type_ini_name`
一起回填，调用方据此自证「找对了类型」；库侧 `Bridge.type_of()` 支持用 INI 段名（如 `GAPOWR`）反查显示名后再下发。

**deploy 的后置状态（v5 / R11）**：opcode 4 的回执额外带 post_state / post_entity_id。

| post_state | 含义 | 训练侧动作 |
|---|---|---|
| -1 | 不适用（非 deploy） | 忽略 |
| 0 | 没有产生部署产物 | 记 no_effect，不要当成功 |
| 1 | 已确认产生新建筑 | post_entity_id 就是新建筑 id；可立即接管 |
| 2 | 已受理但当前帧还看不到产物（部署动画/延迟） | 继续观测，不要记 no_effect；下一帧/几帧后用实体表确认 |

**v14 扩展**：Infantry/Building 的 deploy 不产生新建筑，回执通常也是 `post_state=2`；训练侧用实体的 `is_deployed`（GI/载具）或 `is_primary`（建筑）确认，不要只等 `post_entity_id`。

实测（2026-10-19，MO E:\Mental Omega，MCV id=1）：回执 status=1、post_state=2、post_entity_id=0；
约 2 s 后实体表出现建造厂（新 id=3、unique_id=1174843、max_health=2500），旧 id=1 的 stop 返回 -3。
即「accepted」与「真的展开了」已经分开；post_state=2 不是失败，是 pending。

### 6.3 状态码（DLL 回填 `status` + `error` + `done_frame`）

| status | 含义 |
|---|---|
| 1 | accepted |
| 0 | pending（尚未处理） |
| -1 / -2 | 预留：控制未开 / 模式不允许（P5 授权门） |
| -3 | invalid executor entity（执行者不存在/已消失） |
| -4 | target cell is invalid |
| -5 | action is invalid（opcode 不支持等） |
| -6 | target object not found or not visible |
| -7 | unit cannot perform this action |
| -21 / -22 | type not found / house not found |
| -23 / -24 | no factory building for this type / production request rejected |
| -25 | engine did not accept the production request（包括生产线忙和工厂分配失败，具体原因见原生游戏日志） |
| -26 / -27 | no building awaiting placement / no valid cell near target |
| -28 / -29 | type is not a building / canplace disabled（`PlaceScan=0`） |
| -30 / -31 | place scan could not start / map changed during scan |
| -32 | **invalid mission index（0..31）** |
| -33 | **canbuild disabled（`BuildScan=0`）** |
| -34 / -35 | **build catalog changed during scan / build scan could not start** |

### 6.4 拒绝归属 fault / pre_state（**需求 R4**，v4 新增）

**要解决的问题**：status 说「被拒了」，但训练侧还要知道**是谁的错**——是模型给了非法输入（选错单位/类型/目标/下标），
还是训练侧自己的预算/前置判定算错了（以为能造、引擎说不能），还是引擎自己拒绝（状态不满足），还是我们把桥配错了。

槽里三个字段一起给（`pre_state`/`pre_reason` 是**下发前**引擎谓词的答案，`status` 是**下发后**的执行结果）：

| 字段 | 取值 | 含义 |
|---|---|---|
| `fault` | 0 | 无（status = 1 或纯引擎拒绝、归属不在两端） |
| | **1** | **请求侧（模型选错）**：实体/类型/目标不存在或非法、opcode 未知、mission 下标越界 |
| | **2** | **引擎侧（状态不满足）**：前置谓词说能，但引擎执行时拒绝（如没有待放建筑、无工厂） |
| | **3** | **桥/配置侧（harness）**：查询被配置关闭、扫描起不来、共享内存问题 |
| | **4** | **训练侧没算准（precheck 不一致）**：`pre_state` 说「可造/可放」，引擎却拒绝 ⇒ 训练侧的模型/预判错了，不是请求格式问题 |
| `pre_state` | 1 | 下发前谓词答「可以」（produce：`CanBuild`；place：`CanPlaceHere`；canbuild：三态之一） |
| | 0 | 答「不可以」 |
| | -1 | 答「暂时不可以」（引擎 `TemporarilyUnbuildable`） |
| | 9 | 未知 / 没问（`ProducePrecheck=0` 时的 produce、超武类型等） |
| | **-9** | 本命令类型不做前置查询（move/attack/stop/deploy/mission 等，属正常） |
| `pre_reason` | 0/1/2/3/4/9 | 与 canbuild 的原因码同表（§2.10）：0 无、1 没有生产建筑、2 资金不足、3 上限/临时、4 其它、9 无类型对象 |

**判定规则（写在一处，`FaultOf(status, preState)`）**：
1. `status == 1` → 0；
2. `status ∈ {-5,-21,-3,-4,-6,-7,-32}`（请求非法） → **1**；
3. `status ∈ {-33,-34,-35,-1,-2}`（配置/桥） → **3**；
4. `preState == 1` 且 `status < 0` → **4**（训练侧算准了「能」，引擎不同意）；
5. 其余（`-23..-31` 等） → **2**。

`type_ini_id` / `type_ini_name`（R6）也在 `SlotSetType` 里回填：`type_hash` 是显示名 hash（可能重复），
这两个字段给出**唯一**的 INI 身份，调用方可用它们对账「我以为是 GAPOWR，引擎拿到的是不是 GAPOWR」。

**实测（2026-10-18，stock inst11/inst12）**：

| 用例 | status | fault | pre_state | 结论 |
|---|---|---|---|---|
| `canbuild` 不存在的类型 | -21 | 1 | -9 | 模型选错 ✓ |
| `mission` 下标 99（raw opcode 9 / p1=99） | -32 | 1 | -9 | 模型选错 ✓ |
| `stop` 实体 999999 | -3 | 1 | -9 | 模型选错 ✓ |
| `place` 没有待放建筑 | -26 | 2 | -9 | 引擎侧 ✓ |
| `canbuild` 且 `BuildScan=0` | -33 | 3 | -9 | 配置侧（构造用例，见下） |
| `produce`（`ProducePrecheck=1` 时） | 1 | 0 | 1 | accepted，前置=可造 ✓ |
| `produce`（`ProducePrecheck=0`） | 1 | 0 | 9 | accepted，未做前置查询 ✓ |

**诚实限制**：fault=4 这条路径**没有在本轮拿到真实触发样本**（需要「前置说能、引擎说不能」的时序窗口，例如钱刚好不够的那一帧）。
规则已实现并有单测式构造（`canbuild` 掩码与 `produce` 前置共用同一个谓词），但没有实测证据 ⇒ 只作为「约定」记录，等训练侧真实数据验证。

### 6.5 Mission 下标表（opcode 9 的 p1 取值）

引擎 `Mission` 枚举，0..31，名表 VA **0x816CAC**（`docs/actions.md` §2 实测读出 32 条并与 YRpp `enum class Mission` 逐项交叉验证）；
**`tools/yr_cmd.py` 的 `MISSIONS` 与这张表逐项一致**（这是唯一权威来源，别手抄）：

| 下标 | 名称 | 下标 | 名称 | 下标 | 名称 | 下标 | 名称 |
|---|---|---|---|---|---|---|---|
| 0 | Sleep | 8 | Capture | 16 | Unload | 24 | Open |
| 1 | Attack | 9 | Eaten | 17 | Sabotage | 25 | Patrol |
| 2 | Move | 10 | Harvest | 18 | Construction | 26 | Paradrop Approach |
| 3 | QMove | 11 | Area Guard | 19 | Selling | 27 | Paradrop Overfly |
| 4 | Retreat | 12 | Return | 20 | Repair | 28 | Wait |
| 5 | Guard | 13 | Stop | 21 | Rescue | 29 | Attack Move |
| 6 | Sticky | 14 | Ambush | 22 | Missile | 30 | Spyplane Approach |
| 7 | Enter | 15 | Hunt | 23 | Harmless | 31 | Spyplane Overfly |

**实测（2026-10-18，inst12，Grizzly）**：`Guard` → obs `mission=5` ✓；`Hunt` → `mission=15` ✓；`Retreat` → `mission=4` ✓；
`raw opcode 9 p1=0` → accepted（Sleep）✓。⇒ opcode 9 是通用「下任务」通道，也是 R3 里多数动作的承载方式（见 `docs/action-mapping.md`）。

> 注意 `13 = Stop` 是**引擎自己的 Stop 任务**，而 ctrl 的 `stop` 动作（opcode 3）下的是 **Guard**（原地守卫），两者语义不同 ——
> 这一点在 `docs/action-mapping.md` 里单列。

### 6.6 幂等

扩展视图 `req_lo/req_hi` 非 0 时构成请求键：DLL 保留最近 **64** 条 `(req → status, frame, fault, pre_state, post_state, post_entity_id)` 记录，重复投递同键**不重复执行**，只回放上次结果并令 `idempotent_hits` +1。
回放的 `post_entity_id` 是**当时**的实体 id；若该对象已被销毁，训练侧应以当前实体表为准，不要把回放 id 当仍然有效。

### 6.7 客户端

@@tools/yr_cmd.py@@（`status / slots / move / attack / stop / deploy / produce / place / raw`，选项 `--unit --target --cell --type --house --req --wait --opcode`）：
每次下发都可 `--wait` 轮询本槽 status 并打印 `latency_ms`；退出码 0 = 该命令被接受。

### 6.8 P2 实测（2026-10-15，stock inst09，Barrel.mmx + UnitCount=100）

| 用例 | status | 文本 | 往返 |
|---|---|---|---|
| stop（真实单位 id=141） | 1 | accepted | 2.106 ms |
| move（格 77,118） | 1 | accepted | 1.427 ms |
| raw opcode=99 | -5 | action is invalid | 1.572 ms |
| stop（unit=99999999） | -3 | invalid executor entity | 1.402 ms |
| attack（target=99999999） | -6 | target object not found or not visible | 1.082 ms |
| stop + 同 req 第二次 | 1（回放） | accepted，idempotent_hits 0→1 | 1.597 ms |

⇒ 全部往返 **< 2.2 ms**（验收线 10 ms）；同 req 第二次的 `done_frame` 与第一次相同（74895），证明**没有重复执行**。

### 6.9 其它

- 日志：`ctrl: shared memory ... ready (v5, sizeof=3844 ...)`、`obs: shared memory ... (layout v14, sizeof=4039152 ...)`、`live: shared memory ... (v1, sizeof=72)`。
- 兼容视图的存在是为了不打断已有脚本（`.local/tools/day3_*.py` 等按 20 B 步长读写）；新代码请用扩展视图。

## 6.10 整批命令通道 plan v1

Local\\RA_r_plan_%08X 使用实例路径的 FNV-1a 哈希命名。它是 ctrl v5 的附加通道，ctrl
本身的 3844 字节布局保持不变。通道包含两个固定区，每区最多 1024 个 CtrlSlot，总大小为
442464 字节。训练侧先完整填写一个区，再用发布游标一次性提交。原生侧只在看到新游标后读取该区，
并在同一游戏帧依次执行区内所有命令。

区头字段依次为 ticket, match_id, count, source_frame, first_seq, issued_frame, error, completed。
全局头包含 magic RArP、version 1、bytes、capacity 1024、banks 2，以及 match_id、published、consumed。
completed 和 consumed 在整区处理完后写入。两个区都处于未完成状态时，写侧返回缓冲区忙，不能拆分成多帧，也不能覆盖旧回执。

每条回执仍使用 ctrl v5 的 CtrlSlot 编码。训练侧同时核对 ticket、match_id、slot、seq、source_frame、issued_frame。
issued_frame 表示原生开始处理该区的帧，路径规划等引擎状态机的 done_frame 可以晚于该帧。非法命令只影响对应槽，整区仍会完成并可读取。

## 7. 契约测试（改布局必须过）

**别再手抄断言**——`tools/protocol_contract.py` 是唯一权威，静态部分（不连游戏）与活实例部分都要跑：

```bash
py -3 tools/protocol_contract.py                          # 静态：布局常量自洽 + sizeof(ObsBlock) == SIZE
py -3 tools/protocol_contract.py --instance .local/instances/inst12   # 活实例：主段/存活段/canbuild 段 + 读侧自证
```

当前断言（v14 / ctrl v5）：

| 量 | 值 |
|---|---|
| obs `version` / `SIZE` | 12 / **3,711,472** |
| `SIZE_BASE` / `PLACE_OFF` / `BUILD_OFF` / `LIVE_MIRROR_OFF` / `ORE_OFF` | 1,819,088 / 2,915,864 / 3,178,072 / 3,182,232 / 3,182,256 |
| 类型项 `TYPE_ENTRY_SIZE` | **120** |
| 实体项 `len(ENT)` / 字节 | **29 字段 / 116 B** |
| 存活段 `LIVE_SIZE` / `LIVE_MAGIC` | 72 / `0x4C724152` |
| ctrl `version` / `SIZE` / 槽大小 / 槽数 | 5 / **3,844** / **216** / 16 |
| 实测（2026-10-21，MO） | `obs SIZE=4039152 VERSION=14 类型 2048 / 实体 16384（29 字段）；ctrl SIZE=3844 VERSION=5 槽 216 B`；AREDDAWN 帧 1 锁、帧 931 解锁；GI 部署/收起、Bulldog 部署、兵营切换主要建筑均验证 |

## 8. 与 mo_companion v10 的对照（为什么要这么设计）

| 维度 | 我们 obs v5 | mo_companion v10 |
|---|---|---|
| 一致性 | seqlock（同） | seqlock |
| 实体容量 | 16384（写 count 条） | 32768 固定 ×132B（每拍全写） |
| 类型标识 | hash + **内联名称/属性**（每局一次） | 24B type_id（每实体重复） |
| 状态字段 | relation/alive/controllable/visible/veterancy/passengers/cap_flags | relation/alive/controllable/visible/capability_flags/… |
| 可见性过滤 | `ObsFilter` 显式开关 + 头自证 | 插件侧过滤 |
| 命令通道 | 多槽 + 序号（v2 起带 status/error_text/幂等） | 单槽 + seq/ack + status + last_error |

## 9. 相关文件

- 游戏侧：`native/yr_hook/yr_hook.cpp`（`ObsBlock`/`WriteObs`/`EntityIdFor`）
- 读侧：`tools/yr_observe.py`（`--entities --relation --kind --house --fps`）
- 命令侧：`tools/yr_cmd.py`（v1）
- 设计背景与实施阶段：`docs/read-inject-bridge-plan.md`
- 对方实现核验：`docs/mo-companion.md`
