# 训练侧问询答复：R1 / R4 / R6 / R7 / R8（桥方，2026-10-18）

> 前提：训练侧看的是 **obs v8**，而桥已经是 **obs v9 / ctrl v4**。R1/R6 在 v9 里已经实现，
> 本文给出「用哪个字段、怎么调」以及**未实现项的诚实状态**。

## R1 建造可用性（P0）：v9 已有侧边栏等价物，不需要再等

**训练侧原话**：obs v8 没有侧边栏表，`HouseClass::CanBuild` 未接线，`sidebar_available` 恒空。
**现状**：v9 的 build 段就是侧边栏的等价物——逐类型调用引擎自己的 `HouseClass::CanBuild`（VA 0x4F7870）给出三态。

| 训练侧要的 | v9 给什么 | 怎么读 |
|---|---|---|
| `sidebar_available`（能造什么） | `build_mask[i] == 1` 的全部类型 | `Bridge.build_table(house)` → `entries` 里 `level==1`；或 `yr_observe.py --canbuild-all` |
| 三态（可造/不可造/未知） | `build_mask` 0 未知 / 1 可造 / 2 不可造 / 3 暂不可造 | `level` + `level_name` |
| 「不可造」的原因 | `build_reason[2048]`：1 没生产建筑 / 2 资金不足 / 3 上限或临时 / 4 其它前置 / 9 无类型对象 | `reason` + `reason_name` |
| 「读不到」vs「不可造」 | `build_state`：0 未扫 / 1 扫描中 / 2 完成 / **负 = 错误码**（-33 查询关闭、-35 起不来、-34 换局、-22 房没了） | 先看 `state`，负值就是「读不到」，**不会伪装成 cannot** |
| 独立 seqlock | `build_seq`（与 place 段的 `place_seq` 同构） | 读侧已处理 |
| 异步就绪 | `build_state 1 → 2`，每帧 32 个类型（`BuildScanPerFrame`） | 573 类型 **15 ms** 扫完 |

**注意**：`build_mask` 的下标 = **类型目录下标**（不是 hash）；类型目录每项带 `hash/ini_id/ini_name`（v9，R6），
所以训练侧可以稳定地对上自己那份类型表。

**为什么 `sidebar_available` 不必单独一张表**：侧边栏 = 「能造的类型集合」+ 分页顺序；
前者就是 `build_mask`，后者由 `kind`（1 建筑/2 载具/3 步兵/4 空军）+ `ini_id`（INI 枚举次序）还原，
再叠 v7 的 `prod[]`（当前队列/进度）就够下 `produce` 单了。**不建议**再用「类型目录 + 已拥有建筑」去猜——
那正是训练侧明确禁止的做法，而且会错（本机有建造厂不等于能造电厂：实测 `GAPILE` 需要先有电厂）。

**实测**（inst12，573 类型）：无建造厂 → can 0；部署 MCV 出建造厂后 → `GAPOWR` 变 `can`（同一进程内变化）；
全表 `state=2 scanned=573/573`，`can 1 / cannot 560 / unknown 12`；AI 房 can 22、原因分布
`no_producer_building 496 + other_prerequisite_or_tech 64`。

## R4 归属表（P1）：哪些码不该算成「模型选了非法动作」

训练侧要求：确认哪些码意味着「训练侧没算准」（不该计入非法动作惩罚）。码表沿用现有的，不新造码。

**已落地为代码**：`tools/yr_cmd.py` 的 `STATUS_FAULT`（每个码 → `(fault, penalize_model)`）+ `fault_of(status)`；
游戏侧同名口径 `FaultOf()`（ctrl v4 的 `fault` 字段），两边一致。

| status | 含义 | fault | 计入模型惩罚？ | 理由 |
|---|---|---|---|---|
| 1 | accepted | 0 | 否 | 成功 |
| 0 | pending | 0 | 否 | 还没处理 |
| -1 | control is disabled | 3 桥 | 否 | 桥配置 |
| -2 | unsupported game mode | 3 桥 | 否 | 桥配置 |
| **-3** | invalid executor entity | **2 引擎/时序** | **否** | **训练侧持有的是过期 id（实体已死）**，不是模型选错动作 |
| -4 | target cell is invalid | 1 请求 | **是** | 模型给了越界格 |
| -5 | action is invalid | 1 请求 | **是** | opcode 不存在 |
| -6 | target not found / not visible | 1 请求 | **是** | 模型指了不存在/不可见的目标 |
| -7 | unit cannot perform this action | 1 请求 | **是** | 模型让不该做的单位做该动作 |
| -21 | type not found | 1 请求 | **是** | 模型给了不存在的类型 |
| -22 | house not found | 1 请求 | **是** | 模型给了不存在的房号 |
| **-23** | no factory building for this type | **2 引擎** | **否** | 还没造出对应工厂 —— 训练侧若照 `build_mask` 下单就不会撞上 |
| **-24** | production request rejected | **2 引擎** | **否** | 资金/前置/上限（引擎口径） |
| -25 | factory allocation failed | 2 引擎 | 否 | 引擎内部 |
| **-26** | no building awaiting placement | **2 引擎/时序** | **否** | **还没完工就去放**，是训练侧时序，不是模型选错格子 |
| -27 | no valid cell near target | 2 引擎 | 否 | 周边都被占 |
| -28 | type is not a building | 1 请求 | **是** | 模型把非建筑当建筑放 |
| -29 | placement query disabled | 3 桥 | 否 | 配置 |
| -30 | placement scan could not start | 3 桥 | 否 | 配置/资源 |
| -31 | map changed during scan | 2 引擎 | 否 | 换图时序 |
| -32 | invalid mission index | 1 请求 | **是** | 模型给了越界 mission |
| -33 | build query disabled | 3 桥 | 否 | 配置 |
| -34 | catalog changed during build scan | 3 桥 | 否 | 换局时序 |
| -35 | build scan could not start | 3 桥 | 否 | 配置/资源 |
| -36 | no such superweapon (or not granted) | 1 请求 | **是** | 模型给了该房没有的超武 |
| -37 | superweapon not ready / rejected | 2 引擎 | 否 | 没充能/挂起/迷雾闸 |
| -38 | not the local player's house | 1 请求 | **是** | 模型想给 AI 房开超武（桥不允许） |

**训练侧原话点名的三个码的答复**：
- `-23 no factory building for this type` → **不算模型错**（引擎侧状态）
- `-26 no building awaiting placement` → **不算模型错**（训练侧时序）
- `-3 invalid executor entity` → **不算模型错**（训练侧持有过期 id）

另有一个**第四类**「训练侧没算准」（游戏侧 `fault=4`）：前置谓词说「能」而引擎拒绝。
它**不是**某个 status 码，而是「`pre_state==1` 且 `status<0`」的组合判定；本轮没有拿到真实样本（见 r3-answers/action-mapping 的限制说明）。

## R6 类型名完整性（P1）：v9 已修，名字不会再被截断到 24

训练侧原话：`char name[24]` 会截断（`'Allied Construction Yar'`），需要 hash 或 INI id 做唯一键。

**v9 的处置**（三条一起给，缺一不可）：
1. **截断消失**：显示名字段从 `name[24]` → **`name[64]`**（引擎里是 `char[0x31]`）；实测原版 573 条**最长 45 字符**，无截断；
2. **截断可自证**：新增 `name_len`，**≥64 表示被截断**（以后遇到更长的名字，读侧能判「不完整」而不是拿到半截名）；
3. **唯一键**：新增 `ini_id`（INI 枚举下标，类别内序号）+ `ini_name[24]`（INI 段名，如 `GAPOWR`）。

**为什么必须给唯一键**：原版 573 条里 **12 个显示名重复**（`Light` / `Telephone Pole` / `Army Tent` / `ZZZ Building` 各 ×4、
`Civilian` ×3），显示名 hash 必然冲突（实测 12 个冲突哈希）⇒ **`hash` 作为唯一键是不安全的**。
训练侧请用 `hash + ini_id` 或直接用 `ini_name`。

## R7 mode 枚举回读（P2）：目前**没有活动来源**，不建议现在接

训练侧原话：v8 不提供 mode，MODE_NAMES 原出处是已删的 NekoMO 段头，现在无活动来源。

**桥方现状**：确认——obs v8/v9 **都没有** mode 字段；`MODE_NAMES` 在本仓库也**没有**活动来源（NekoMO 段已删）。
我没有找到可复用的权威枚举源，因此**不打算凭猜测新增**（猜错的枚举比没有更糟：训练侧会静默读错模式）。

**可行的两条路（需要训练侧确认口径）**：
1. 训练侧告诉我 mode 的**语义定义**（是「战役/遭遇战/多人」还是「运行模式：headless/窗口」，或别的），
   我去引擎里找对应字段并做证据核验，再进 obs 头；
2. 如果 mode 只是「本局是我们自己 spawn 起的」这类**训练侧自己的信息**，那不该由桥提供——训练侧启动时就知道。

## R8 矿格与采矿车明细（P2，G8）：**未实现**，需要 RE 才能给准数

训练侧原话：v8 只有地表 overlay 位域（无储量），采矿车无 cargo/mission，`resources` 整块 `available=False`。

**桥方现状（诚实）**：
- 矿格**储量**：v6 地形段只有 `overlay` 类型下标（能区分「有矿/没矿/哪种矿」）与地表物 HP，**没有**每格储量数值；
- 采矿车 **cargo**：实体段没有货量字段（`mission` 有——v5 就有，26 号字段，能看出在做 Harvest/Return）；
- `resources` 整块确实 `available=False`，训练侧标得对。

**要做成需要**：
1. `CellClass` 的矿量字段（RA2/YR 里与 `OverlayData`/`Tiberium` 相关）——需先 RE 核实偏移与语义（是「剩余价值」还是「等级」）；
2. 采矿车的货量（`UnitClass`/`FootClass` 上的 harvest 相关字段）——同样需核实；
3. 两者都要有「单位」与「取值范围」的证据，否则给训练侧的数是错的。

**本轮已做的可行性核实**（省下一轮的一部分工作）：
1. **引擎接口确实存在，且不用猜偏移**（本仓库有 YRpp 源码，`.local/analysis/_src/yrpp/CellClass.h:162-176` 实证）：
   - `CellClass::GetContainedTiberiumIndex()` @ **0x485010** → 该格矿种（-1 = 无）；
   - `CellClass::GetContainedTiberiumValue()` @ **0x485020** → 该格矿**价值**（引擎自己的口径，= 储量 × `TiberiumClass::Value`）。
   ⇒ 两者都是**引擎的成员函数**（`JMP_THIS`），直接调用即可拿到准数，**不需要 RE 猜字段偏移**。
2. **地形段现在的粒度**（实测 inst12）：`overlay_dict` 里矿是 `Tiberium` 的 33 个图像帧（idx 133–166，flags=8、strength=1），
   只能回答「这格有没有矿 / 哪种矿」，**没有储量数值** —— 训练侧的判断正确。
3. **地形段塞不进去**：逐格位域 b0–b31 **已用满**（`kCellHasOv`…`kCellRock`），所以矿量必须另开小节（与 §2.10 build 段同构）。

**因此 R8 需要升 v10**（新增 `ore` 小节：逐格 u16 价值 + 矿种下标，独立 seqlock；实体段加 `cargo`）。
这是一次布局变更，会连带契约测试、读侧、文档一起改；本轮时间用在了 R3/R1/R4 这些 P0/P1 上，
所以**本轮没有动布局**——下一轮做，届时给训练侧的 `resources` 块就能真正 `available=True`。
如果你希望 R8 插队到下一轮最前面，回一句即可。
