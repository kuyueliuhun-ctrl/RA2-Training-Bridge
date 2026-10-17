# R3 答复：15 个无通道动作怎么落地（桥方结论，2026-10-18）

> 训练侧问：15 项无通道（mine/return/retreat/repair/capture/enter/repair_building/guard/unload/
> assign_group/assign_group_batch/explore/auto_attack/hunt/support_power），桥方选一条出路并回答。
>
> **结论：选「raw(opcode) 通道」，且已经不需要额外造 opcode**——其中 13 项用现有 opcode 9（mission）
> 或 opcode 1（move），1 项本次新实现（opcode 10 swfire = support_power），1 项明确**不提供**（assign_group/_batch）。
> 另 2 项（explore/auto_attack）不是独立动作，由 move/Area Guard 承载。

## 0. 一页速查表（训练侧可直接照这张表编排）

| 动作 | opcode | entity_id | p1 | p2 | 备注 |
|---|---|---|---|---|---|
| guard | **9** | 执行者实体 id | **5** | 0 | 原地守卫（会还击） |
| retreat | **9** | 执行者实体 id | **4** | 0 | 退向引擎自选方向 |
| hunt | **9** | 执行者实体 id | **15** | 0 | 主动搜索并攻击 |
| enter | **9** | 执行者实体 id | **7** | **载具/建筑实体 id** | 见 §2「move 会不会自动上车」 |
| capture | **9** | 执行者实体 id | **8** | **目标建筑实体 id** | 工程师用 |
| mine | **9** | 执行者实体 id | **10** | 0 | Harvest；不能指定矿格 |
| return | **9** | 执行者实体 id | **12** | 0 | 回引擎自选精炼厂 |
| unload | **9** | 执行者实体 id | **16** | 目标（可 0） | 卸到引擎自选空地 |
| repair | **9** | 执行者实体 id | **20** | **目标实体 id** | 单位/建筑修理 |
| repair_building | **9** | 执行者实体 id | **20** | **目标建筑实体 id** | **与 repair 同一入口** |
| explore | **1** 或 **9** | 执行者实体 id | move: 格 x / 9: **29** | move: 格 y / 9: 目标 | 见 §3 |
| auto_attack | **9** | 执行者实体 id | **11** | 0 | Area Guard（更宽的交战半径） |
| support_power | **10** | **房号**（-1 = 本机） | 目标格 **x** | 目标格 **y** | 超武名放 `type` 字段；见 §4 |
| assign_group | — | — | — | — | **不提供**，见 §5 |
| assign_group_batch | — | — | — | — | **不提供**，见 §5 |

`type_hash` 字段（槽里独立于 p1/p2）在 opcode 10 里承载**超武类型**：客户端把它设成
`Fnv1a(SuperWeaponTypeClass::Name)`，`yr_cmd.py` 传 `--type "Iron Curtain"` 就会自动算好；
opcode 9 的 `p1` 是 mission 下标，不需要 type。

## 0.1 本轮实测（inst12，2026-10-18，单个干净实例）

opcode 9 的 Mission 下标逐个对过 obs 的 `mission` 字段（**6/6 一致**）：

| 下发 | status | obs `mission` | 期望 | 结论 |
|---|---|---|---|---|
| Guard | 1 | 5 | 5 | ✅ |
| Retreat | 1 | 4 | 4 | ✅ |
| Hunt | 1 | 15 | 15 | ✅ |
| Area Guard | 1 | 11 | 11 | ✅ |
| Attack Move | 1 | 29 | 29 | ✅ |
| Sleep | 1 | 0 | 0 | ✅ |

⇒ 训练侧按 §0 的表编排，`p1` 直接写下标即可；`Area Guard`(11) 与 `Attack Move`(29) 也已实证可用。

opcode 10 的拒绝路径（**3/3**）：`-36` 未授予、`-38` 非本机房、`fault` 归属分别为 1/1（见 R4 表）。

## 1. 为什么选 raw(opcode)，而不是给 15 项各造一个 opcode

1. **引擎本来就是任务驱动**：`MissionClass::Mission_*` 是引擎自己的执行体，我们只需把「任务 + 目标」交给
   `QueueMission(m, true)`；每项都造 opcode 等于把引擎的任务表再抄一遍，语义还会漂。
2. **一次实现覆盖 10 项**：opcode 9 已于本轮实测（`Guard`→obs `mission=5`、`Hunt`→15、`Retreat`→4）。
3. **回执语义统一**：全部走同一套 `status/fault/pre_state`，训练侧只需要一张表（本文件 §0），不需要记 15 套参数。

## 2. enter：move 到载具格会不会自动上车？

**不会。** 引擎里「上车」是 `Mission::Enter`（7）+ 目标实体，不是移动的副作用。
移动只是把单位开到载具旁边；是否上车由 `Mission_Enter` 自己判定（距离、载员位、类型限制）。
⇒ 训练侧要做的是：`move` 到载具邻格（或直接）→ 下 `enter`（opcode 9 / p1=7 / p2=载具 id）。
若载具已满/类型不允许，回执会给 `-6`（目标不可用）或 `-7`（该单位做不了），**不会静默成功**。

实测限制（诚实）：本轮没有构造「步兵 + 运输载具」的场景，所以 `enter` 的成功路径**未实测**；
通道与错误码与已实测的 guard/hunt 完全同一条（`QueueMission`），差别只在目标合法性由引擎判。

## 3. explore / auto_attack：不是独立动作

- **explore**：引擎**没有**「探图」任务。两个可选口径：
  - `opcode 1`（move）逐航点推进 —— **推荐**，训练侧自己规划探索路径；
  - `opcode 9 / p1=29`（**Attack Move**）—— 边走边打，适合「向敌方方向推进」，但**不会系统扫图**。
  （`QMove` = 3 是「队列移动」，等价 move 的排队版本，不是探索。）
- **auto_attack**：引擎的「自动攻击」不是一个开关，而是**任务状态**：`Guard`(5) 会还击、
  **`Area Guard`(11)** 交战半径更大。⇒ 用 `opcode 9 / p1=11`；不需要每帧重下 attack。

## 4. support_power：本轮新实现 opcode 10（swfire）

**参数**：`entity_id` = 房号（-1 = 本机玩家）、`type_hash` = 超武类型名 hash、`p1/p2` = 目标格 x/y。
**客户端**：`yr_cmd.py swfire --type "Iron Curtain" --cell 40 60 [--house N]`；
库：`b.swfire("Iron Curtain", 40, 60)`、`b.super_of("Iron Curtain")` 读充能状态。

**引擎入口**：`SuperClass::ClickFire(this, isPlayer, packedCell)` @ **0x6CB920**（`__thiscall`），
`packedCell = (Y << 16) | (X & 0xFFFF)`；内部按 `SuperWeaponTypeClass+0xB4` 的 Action 分派到 `Launch`（0x6CC390）。
调用前先用 `CanFire` @ **0x6CC360** 复核（与既有 swtest 同源）。

**拒绝码**（本轮实测）：

| code | 含义 | 实测 |
|---|---|---|
| `-36` | 该房没有这个超武 / 未授予（`IsPresent=0`） | ✅ house 0 的 Iron Curtain（本机房还没造出来） |
| `-37` | 未充能 / 被挂起 / 引擎拒绝 | 代码路径就绪，**未构造出充能样本** |
| `-38` | 非本机玩家房不允许开火 | ✅ house 1 → `refuse — house 1 is not the local player` |
| `-9` | 目标格无效 | 未测 |

> ⚠️ **本轮最重要的负面发现**：对 **AI 房**超武调用 `ClickFire(isPlayer=1)` **会让引擎崩**
> （实测 house 1 + Paratrooper Drop：日志 `swfire: … packed=0x003C0028 ready=1` 之后立刻
> `Yuri's Revenge has encountered an internal error`）。因此实现里**硬性只允许本机玩家房**（-38），
> 这不是保守，是实测踩出来的。

**未完成的部分（诚实记账）**：本机玩家在测试场景里**没有任何已授予的超武**（`supers[]` 里 12 条全是 `present=0`），
所以 `ClickFire` 的**成功开火路径没有端到端实测**。要拿到这个样本，需要先让本机造出超武建筑，
而那条路要 `produce`（当前会崩，见 P3b-2）⇒ 卡在同一个根因上。训练侧若要现在用 support_power，
建议等本机真有超武后再接；接口与拒绝码已经就位。

## 5. assign_group / assign_group_batch：**不提供**

明确回答：**桥不提供这两个动作**。理由：
1. 引擎里没有对应的 mission（32 项任务表里没有），控制组编号是 `TechnoClass::Group` 字段（YRpp `TechnoClass.h:652`
   声明 `int Group; //0-9`）的**纯 UI 记账**；
2. 该字段的**偏移没有在本仓库核实过**（不能凭 YRpp 声明直接写）；写错会静默改坏别的字段；
3. 原版控制组还与侧栏高亮/编队 UI 耦合，headless 下没有可观测收益。

**训练侧的替代方案**：自己维护 `group_id → [entity_id...]` 的映射即可；下发时循环 `opcode 9` 或 move。
若确实需要引擎侧控制组，请告诉我，我按 RE 流程先核实偏移（约需一轮）。

## 6. 与旧映射文档的关系

本文件是**答复训练侧问询**的口径；`docs/action-mapping.md` 是**21 个动作的完整落地状态**（含实测/未实测/危险）。
两份不冲突：那份回答「实现了没有」，这份回答「怎么调」。
