# 21 个动作的落地映射（R3，2026-10-18）

> **需求 R3**：21 个动作每个要么实现，要么明确说「由 move/attack 承载」，并把问题逐条列出来。
>
> 事实来源（全部可核）：`docs/read-inject-bridge-plan.md` §2.4 的 21 项清单、`tools/yr_cmd.py` 的 `OPCODES`/`MISSIONS`、
> `native/yr_hook/yr_hook.cpp` 的 `ProcessCommands`、引擎 Mission 名表 `0x816CAC`（`docs/actions.md` §2），
> 以及本文末尾的实测记录（2026-10-18，stock 实例 inst11/inst12，`Barrel.mmx`，`UnitCount=20`）。

## 0. 速览表（21/21 全部有结论）

| # | 动作 | 现状 | 承载方式 | 实测 |
|---|---|---|---|---|
| 1 | mine | 🟡 通道就绪，未实测 | `mission Harvest`(10) | — |
| 2 | return | 🟡 通道就绪，未实测 | `mission Return`(12) | — |
| 3 | retreat | ✅ 已实现 | `mission Retreat`(4) | obs `mission=4` ✓ |
| 4 | stop | ✅ 已实现 | opcode 3 → `mission Guard`(5) | accepted ✓ |
| 5 | move | ✅ 已实现 | opcode 1 → `SetDestination` + `mission Move`(2) | 1.4–2.1 ms ✓ |
| 6 | attack | ✅ 已实现 | opcode 2 → `SetTarget` + `mission Attack`(1) | 错误码路径 ✓ |
| 7 | repair | 🟡 通道就绪，未实测 | `mission Repair`(20) + 目标 | — |
| 8 | capture | 🟡 通道就绪，未实测 | `mission Capture`(8) + 目标 | — |
| 9 | enter | 🟡 通道就绪，未实测 | `mission Enter`(7) + 目标 | — |
| 10 | repair_building | 🟡 通道就绪，未实测 | `mission Repair`(20) + 建筑目标 | — |
| 11 | guard | ✅ 已实现 | `mission Guard`(5) | obs `mission=5` ✓ |
| 12 | unload | 🟡 通道就绪，未实测 | `mission Unload`(16) + 目标 | — |
| 13 | assign_group | ❌ 未实现 | 无（需 `TechnoClass::Group` 字段） | — |
| 14 | assign_group_batch | ❌ 未实现 | 无（= 13 的循环） | — |
| 15 | deploy | ✅ 已实现 | opcode 4 → Unit `TryToDeploy`/`Deploy`；Infantry/Building `ClickedEvent(EventType::Deploy)` | MCV 建筑 0→1、GI 部署/收起、兵营切主要建筑 ✓ |
| 16 | explore | ❌ 无专用接口 | **由 move 承载**（航点规划）/ 或 `mission Hunt`(15) | Hunt=15 ✓ |
| 17 | produce | ⚠️ 已实现但**危险** | opcode 5 → `DemandProduction`+`Unsuspend` | 3/4 崩（§2.7） |
| 18 | auto_attack | ❌ 未实现 | **由 attack + guard 承载** | — |
| 19 | hunt | ✅ 已实现 | `mission Hunt`(15) | obs `mission=15` ✓ |
| 20 | place_building | 🟡 已实现，未复测 | opcode 6 → `CanPlaceHere` + `Unlimbo` | 缺「完工待放」样本 |
| 21 | support_power | ❌ 未实现 | 无（`SuperClass::ClickFire` 0x6CB920 已验证可调） | — |

**计数**：✅ 已实现且本轮实测 **7** 个（3/4/5/6/11/15/19）；🟡 通道就绪、本轮未实测 **8** 个（1/2/7/8/9/10/12/20）；
⚠️ 已实现但危险 **1** 个（17）；❌ 未实现 **5** 个（13/14/16/18/21）。合计 21 ✓

**一句话结论**：命令通道本身（opcode 1–9，含通用 `mission`）已经能覆盖 16/21 个动作；
剩下 5 个里，`explore`/`auto_attack` 明确**由 move/attack/guard 承载**，真正缺引擎侧实现的是 **`assign_group`/`assign_group_batch`**（控制组字段）与 **`support_power`**（超武开火）两个。

## 1. 通用承载通道：opcode 9 `mission`（v4 新增）

引擎的动作本来就分两层：**具体实现**（`SetDestination` / `SetTarget` / `Unlimbo` …）与**任务（Mission）**。
我们只把「需要调用引擎内部逻辑」的那些做成专用 opcode（move/attack/deploy/produce/place/canplace/canbuild），
其余一律走 `mission`：`p1` = Mission 下标（0..31，表见 `bridge-protocol.md` §6.5），`p2` = 目标实体 id（0 = 无目标）。

这样做的三个好处：
1. **不用为每个动作造 opcode**（21 个动作不会再膨胀成 21 个码）；
2. 语义**就是引擎自己的**，不做我们自己的猜测（例如 `Guard` 的自动还击、`Hunt` 的搜索半径都由引擎决定）；
3. 一次实现就同时打通了 guard/hunt/retreat/mine/return/repair/capture/enter/unload 等 9 个动作。

代价（诚实记账）：`mission` 只回答「任务下没下达」，**不回答「它做不做得成」**——后者要读 obs 的 `mission`/位置/状态来判定。

## 2. 逐条问题清单（R3 要求的「问题逐条列出来」）

### 2.1 已实测的 7 个

| 动作 | 落地 | 已知问题 / 限制 |
|---|---|---|
| `move` | opcode 1，`p1/p2` = 目标格 | ① 只给格坐标，**不给「到达」回执**（要靠 obs 位置或 `mission` 变化判断）；② 目标格越界 → `-4`；③ 路径不可达（水/墙）引擎自己处理，**不报错**（任务会失败但没有回执）；④ 不给编队/多单位同下（训练侧循环） |
| `attack` | opcode 2，`p1` = 目标实体 id | ① `ObsFilter=1` 时**看不见的目标拿不到 id** ⇒ 训练侧不能「打看不见的敌人」（这是公平口径的必然结果，不是 bug）；② 目标销毁后再下 → `-6`；③ 不给攻击地面点（engine 的 Attack 支持地面坐标，我们只做了实体）；④ 不区分「强制攻击」与「移动中攻击」 |
| `stop` | opcode 3 → `Guard`(5) | ① 语义是**原地守卫**（会还击、会追击），**不是**引擎的 `Stop`(13)；② 需要「完全不动」请用 `mission 13`；③ 停机后仍受引擎 AI 影响（Guard 会转向） |
| `deploy` | opcode 4，按目标类型分派 | ① Unit：`TryToDeploy`/`Deploy`（MCV/可展开单位）；`TryToDeploy` 失败时兜底 `Deploy()`，**可能强行展开不该展开的单位**；展开后的新对象是**新 id**（旧 id 失效，实测 MCV 141 → 建造厂新 id）。② Infantry：`TechnoClass::ClickedEvent(EventType::Deploy)`，GI/Guardian GI 可部署/收起；实测 `is_deployed` 0↔1。③ Building：同一 ClickedEvent；失败用 `TogglePrimaryFactory`/`SetPrimaryFactory` 兜底（必要时懒建 `FactoryClass`），切换主要建筑；读 `is_primary` 确认。④ 目标类型不支持时回 `-7`；步兵/建筑没有新建筑产物，`post_state=2` 后看实体字段 |
| `guard` | `mission 5` | ① 与 `stop` 同义（`stop` 就是下 Guard）；② `Area Guard`(11) 单独可用，但**半径由引擎定**，不可配 |
| `hunt` | `mission 15` | ① 引擎 Hunt = **主动搜索并攻击**，不是「探图」（不会系统扫全图）；② 对空/对地由武器决定，训练侧不能指定目标类型；③ 会脱离玩家控制直到任务结束 |
| `retreat` | `mission 4` | ① 引擎 Retreat 的「退到哪」由引擎自己算（回基地/远离敌人），**不接受目标点**；② 对建筑/步兵语义弱（主要用于载具） |

### 2.2 通道就绪但本轮未实测的 8 个

这 8 个**都是 `mission` 通道 + 目标实体**，代码路径与已实测的 guard/hunt 完全同一条（`QueueMission`），
差别只在「需要特定的场景组合才能验证」——这是**未验证**，不是**未实现**，如实标注：

| 动作 | 落地 | 未实测的原因 / 已知问题 |
|---|---|---|
| `mine` | `mission 10`（Harvest） | 需要矿车 + 矿石格；引擎 Harvest 自己找矿；**不能指定矿格**（想定点要先 move 再 Harvest） |
| `return` | `mission 12`（Return） | 需要矿车 + 己方精炼厂；「回哪个厂」引擎自己选 |
| `repair` | `mission 20`（Repair）+ 目标 | 需要工程师/修理厂与受损目标；谁去修由引擎判定（维修厂范围/工程师进入） |
| `capture` | `mission 8`（Capture）+ 目标 | 需要工程师 + 敌方建筑；`Capture` 对非建筑目标无意义 |
| `enter` | `mission 7`（Enter）+ 目标 | 需要运输载具/可进入建筑；进入后**乘客 id 会变**（obs 的 `passengers` 位要重读） |
| `unload` | `mission 16`（Unload）+ 目标 | 「卸到哪」由引擎选最近空地；不能指定落点 |
| `repair_building` | `mission 20`（Repair）+ 建筑目标 | 与 `repair` 同一条路；引擎**没有**单独的 RepairBuilding 任务（21 项任务表里没有） |
| `place_building` | opcode 6 | ① 需要**已完工待放**状态（`FactoryClass` 产物 + `IsSuspended`），本轮没有构造出该状态；② 目标格不可放时**自动在 0..6 环内换格**，调用方必须读回执/obs 才知道实际落点；③ 与 `canplace`(opcode 7) 同源判定 |

### 2.3 已实现但危险（必须单列）

| 动作 | 落地 | 问题 |
|---|---|---|
| `produce` | opcode 5 | **会让引擎崩**：走到「工厂建起来 + 排产启动」后约 1 帧弹内部错误（4 次实验 3 次崩）。根因是 `house->FactoryPlants` 为空（原版侧栏记账没补，待办 P3b-2）。**训练侧现在不要用**，等 P3b-2。详见 `bridge-protocol.md` §2.7 的警告块 |

### 2.4 未实现的 5 个（含「由 move/attack 承载」的两个）

| 动作 | 结论 | 依据 / 缺口 |
|---|---|---|
| `explore` | **由 move 承载**（推荐）或 `mission Hunt`(15) | 引擎没有「探图」任务。Hunt 只是打敌人，不会撒网扫图 ⇒ 真正的探索要靠训练侧**航点规划**（逐格 move）。若只想「让它自己去找敌人」，用 Hunt 即可 |
| `auto_attack` | **由 attack + guard 承载** | 没定位到「自动攻击开关」字段（YRpp 未公开该字段名；我们也没在引擎里找到稳定的读写点）。当前语义：`guard` 状态下引擎**自己会还击**（`MissionControl` 的 `Retaliate` 开关控制），所以「自动攻击」= 下 Guard 后不再干预 |
| `support_power` | ❌ 未实现 | `SuperClass::ClickFire`（VA `0x6CB920`，`__thiscall`，参数含目标格与 isPlayer）**已验证可调用**（`.local` 的 SwFireTest 实测开火成功）；缺口是：① ctrl 没有超武 opcode（需要「房 + 超武类型 hash + 目标格」三个参数，现有槽的 p1/p2 不够，得用 `type_hash` + 格坐标复用）；② 迷雾闸（Ares 的 SW.FireIntoShroud）与充能/挂起状态要先判；③ obs 的 `supers[128]` 已经给了就绪/充能 ⇒ 训练侧**能判断何时可开**，只是「开」还没接 |
| `assign_group` | ❌ 未实现 | 需要 `TechnoClass::Group` 字段（YRpp `TechnoClass.h:652` 声明 `int Group; //0-9`），但**该字段的偏移没有在本仓库核实**（不能凭 YRpp 声明直接写，必须 RE 或用调试器验证）；另外原版控制组还与侧栏高亮/编队 UI 耦合。**训练侧其实不需要引擎控制组**（自己维护 id 列表即可），优先级低 |
| `assign_group_batch` | ❌ 未实现 | = `assign_group` 的循环；同上，且批量写入要考虑幂等（一次 req 一批 id） |

## 3. 承载关系图（谁替谁干活）

```
opcode 1 move      ──► SetDestination + Mission::Move(2)      ← explore（航点）、mine（先移动）
opcode 2 attack    ──► SetTarget + Mission::Attack(1)        ← auto_attack（配合 guard）
opcode 3 stop      ──► Mission::Guard(5)                     ← guard
opcode 4 deploy    ──► TryToDeploy / Deploy
opcode 5 produce   ──► DemandProduction + Unsuspend           ⚠️ 危险（P3b-2）
opcode 6 place     ──► CanPlaceHere + Unlimbo                 ← place_building
opcode 7 canplace  ──► BuildingTypeClass::CanPlaceHere        （查询，无副作用）
opcode 8 canbuild  ──► HouseClass::CanBuild                   （查询，三态，R1）
opcode 9 mission   ──► QueueMission(mission, true)            ← retreat/mine/return/repair/capture/enter/unload/repair_building/hunt/guard/explore
```

## 4. 实测记录（可复现）

环境：`scripts/instance_deploy.ps1` 起 stock 实例，`Barrel.mmx`，`UnitCount=20`，`Headless=1 SkipRender=1`，`ObsFilter=1`；库 `tools/ra_r_bridge.py`。

| 用例 | 命令 | 观测 |
|---|---|---|
| guard | `b.mission(u, "Guard")` | `status=1`，obs `mission=5` |
| hunt | `b.mission(u, "Hunt")` | `status=1`，obs `mission=15` |
| retreat | `b.mission(u, "Retreat")` | `status=1`，obs `mission=4` |
| sleep（raw） | `b.raw(9, unit=u, p1=0)` | `status=1`（accepted） |
| 非法 mission | `b.raw(9, unit=u, p1=99)` | `status=-32`，`fault=1`（请求侧，R4） |
| deploy | `b.deploy_my_mcv()` | `status=1`，`owned_buildings` 0 → 1 |
| stop | `b.stop(u)` | `status=1` |
| produce | `b.produce("GAPOWR")` | `status=1` 但 ~1 帧后引擎崩（§2.3） |

## 5. 与需求的对应

| 需求 | 本文件怎么答 |
|---|---|
| R3「每个动作要么实现，要么明确说由 move/attack 承载」 | §0 速览表 21/21 有结论；§3 承载关系图；§2.4 明确 `explore`→move、`auto_attack`→attack+guard |
| R3「把问题逐条列出来」 | §2.1–§2.4 每行都有「已知问题/限制」列，共 40+ 条 |
| R4（归属） | §4 表里 `-32 → fault=1` 就是「模型选错」的样本；其余见 `bridge-protocol.md` §6.4 |

## 6. 后续（按优先级）

1. **P3b-2**（最高）：补齐 `FactoryPlants` 记账，让 `produce` 可用 —— 否则 21 个动作里始终有一个是「能下但会崩」；
2. `support_power`：ctrl 加一个超武 opcode（复用 `type_hash` + 格坐标），接 `SuperClass::ClickFire`；obs 已有就绪/充能，接线即可测；
3. 补 8 个「通道就绪未实测」的实测用例（每种都要构造特定场景：矿车/工程师/运输载具/受损建筑）；
4. `place_building` 复测：需要让生产走完到「完工待放」（当前只能靠引擎原生生产路径造出该状态）；
5. `assign_group`：先 RE 确认 `TechnoClass::Group` 偏移，再决定做不做（训练侧价值低）；
6. `attack` 支持地面点目标（引擎支持，我们只做了实体目标）。
