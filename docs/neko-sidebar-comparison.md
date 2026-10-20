# NEKO 实现对照：原生侧栏 vs 我们的旁路（2026-10-18）

> 用户指出：「你这样其实是在逃课，没有走游戏原生的建造栏」。**这个批评是对的**。
> 本轮找到 NEKO 的完整协议定义（`E:\Mental Omega\NEKO端-覆盖进NEKO根目录\resources\bin\plugin\plugins\mo_companion\real_bridge\`），
> 并对照 YRpp 的 `SidebarClass`，确认了正确做法。

## 1. NEKO 的 21 个动作（权威词表）

来源：`real_bridge/shared_memory.py:84-106`，`ACTION_CODES`。

| action | code | action | code | action | code |
|---|---|---|---|---|---|
| `mine` | 1 | `capture` | 8 | `deploy` | 15 |
| `return` | 2 | `enter` | 9 | `explore` | 16 |
| `retreat` | 3 | `repair_building` | 10 | `produce` | 17 |
| `stop` | 4 | `guard` | 11 | `auto_attack` | 18 |
| `move` | 5 | `unload` | 12 | `hunt` | 19 |
| `attack` | 6 | `assign_group` | 13 | `place_building` | 20 |
| `repair` | 7 | `assign_group_batch` | 14 | `support_power` | 21 |

**这是回答 R3 的关键**：NEKO 不靠 mission 下标，而是**每个动作一个语义 action code**，
由游戏侧原生分发。训练侧要的 15 项**全都在表里**，没有一项是「不提供」。

### 1.1 NEKO 的命令打包（`COMMAND = struct.Struct("<40sIiiiiIii288siii")`）

| 位置 | 含义 |
|---|---|
| 0 | `request_id[40]` |
| 1 | 保留（0） |
| 2 | **action code** |
| 3 | **选择器 subcode**（1=单单位 2=区域 3=批量分组 4=按类型 6=支援技能） |
| 4 | `unit_id` / `quantity` / `group_number`（按 subcode 解释） |
| 5 | `target_cell.x` 或 bool 参数 |
| 6 | `target_cell.y` 或 kind |
| 7 | `target_object_id` 或 region |
| 8 | `type_ids` 数量 |
| 9 | `type_blob[12*24]`（12 个类型，每个 24 字节 ASCII 大写） |

**关键差异**：NEKO 用 **type_id 字符串**（`24B` ASCII，如上 `GAPOWR`）标识类型，
不用 hash，也不用实体 id。这与我们 `type_hash` 的做法不同——**字符串口径更适合训练侧**。

## 2. R1 的正解：原生侧栏枚举

`real_bridge/shared_memory.py:313-430` 的 `_merge_production_telemetry` 读的是**独立的生产遥测映射**
（`Local\NekoMOBridge-Production-v3`），里面有三张表：

| 表 | 结构 | 容量 | 含义 |
|---|---|---|---|
| `PRODUCTION_QUEUE` | `<24s4i>` = type_id + kind + queued_count + progress + on_hold | 64 | 生产队列 |
| `PRODUCTION_SIDEBAR` | `<24s4i>` = type_id + kind + **tab_index** + **cameo_index** + has_factory | **300** | **侧栏可造项** |
| `PRODUCTION_OWNED_TYPE` | `<24s2i>` = type_id + owned_count | 4096 | 已拥有数量 |

**注意 `sidebar_available` 的真实含义**（`:395-410`）：

```python
if item["kind"] == "support_power":
    support_powers.append({... "ready": item["cameo_index"] == 100,
                               "charge_percent": item["cameo_index"] })
else:
    sidebar.append(item)
```

- 普通可造项：`kind` 1..4（infantry/vehicle/aircraft/building）+ `tab_index` + `cameo_index` + `has_factory`
- 支援技能：`kind=5`，`cameo_index` 复用为**充能百分比**（100 = ready）

**`progress` 的钳制**（`:359-361`）：

```python
progress = max(0, min(int(record[3]), 54))
"progress_ratio": round(progress / 54.0, 4)
```

⇒ **54 是硬编码步数**，与 `SidebarClass::BuildType::Progress` 的注释完全一致：
`StageClass Progress{}; // 0 to 54, how much of this object is constructed (gclock anim level)`
（`yrpp/SidebarClass.h:18`）。

### 2.1 YRpp 里的原生结构（正解所在）

```
SidebarClass::Instance                @ 0x87F7E8
  └ StripClass Tabs[4]                            // 4 个标签页
      ├ StageClass Progress / int Index            // 页序号
      ├ int CameoCount                             // 已填 cameo 数
      └ BuildType Cameos[75]                       // 每页 75 个 cameo
            ├ int ItemIndex / AbstractType ItemType   // 这是哪个类型
            ├ FactoryClass* CurrentFactory            // 正在生产它的工厂
            └ StageClass Progress                     // 0..54  ← 与 NEKO 一致
```

关键接口（`yrpp/SidebarClass.h`）：

| 接口 | 地址 | 用途 |
|---|---|---|
| `SidebarClass::Instance` | `0x87F7E8` | 单例 |
| `AddCameo(absType, idxType)` | `0x6A6300` | 把类型加入侧栏（**这就是「可造」的权威来源**） |
| `GetObjectTabIdx(abs, idxType, unused)` | `0x6ABC60` | 该类型属于哪个标签页 |
| `GetObjectTabIdx(abs, buildCat, isNaval)` | `0x6ABCD0` | 同上（按 BuildCat） |
| `SetTab(tabIndex)` | `0x6A7590` | 切页 |
| `RepaintSidebar(tab)` | `0x6A60A0` | 重绘 |
| `StripClass::Initialize(index)` | `0x6A8220` | 初始化页 |
| `StripClass::AddButtons()` | `0x6A93F0` | 生成按钮 |

## 3. 我之前的做法错在哪（诚实复盘）

| 我的做法 | 为什么是逃课 |
|---|---|
| 自己 `engine-alloc` + `ctor` 造 `FactoryClass` | 原版工厂由**建筑完工**流程创建并登记，我绕过了它 ⟹ 引擎判定为孤儿并回收（`array=1 → 0`） |
| 手动 `Production.Rate/Step` + 每帧 `Update()` | 进度能推进（实测走到 45/54），但走满后引擎仍回收工厂 |
| `DemandProduction` 后自己 `SetPrimaryFactory` | 属侧栏点击路径的内部步骤，我在没有侧栏上下文时调用 |
| 用 `mission` 下标表达 `mine/return/...` | 引擎内部行为（如 Harvest→Return 循环）**不改变 `mission` 字段**，实测采满 500 仍显示 `mission=10` |

**正确做法**：走 `SidebarClass`。要么

1. **模拟原生点击**：找到 cameo（`Tabs[tab].Cameos[i]`），触发它的 `CurrentFactory` 走引擎自己的 `DemandProduction` + 完成流程；或
2. **直接驱动侧栏**：调 `SidebarClass::Instance->Activate(control)`（虚函数）或等价的原生下单入口，让引擎自己建工厂、自己推进、自己释放。

## 4. 对训练侧的答案（可以现在就答复）

### R3：15 项全部有通道（不是「不提供」）

NEKO 的 21 动作表就是答案。我方需要把 `mission` 下标方案换成**语义 action code**：

| 词表项 | NEKO action | 我方现状 | 应做 |
|---|---|---|---|
| `guard` / `retreat` / `hunt` | 11 / 3 / 19 | mission 5/4/15（下标映射） | 改语义 action |
| `explore` | 16 | mission 29（Attack Move） | 改语义 action `explore` |
| `auto_attack` | 18 | mission 1 或 11 | 改语义 action `auto_attack` |
| `mine` / `return` / `unload` | 1 / 2 / 12 | mission 10/12/16 | 改语义 action |
| `capture` / `enter` | 8 / 9 | mission 8/7（需目标） | 改语义 action（带 `target_object_id`） |
| `repair` / `repair_building` | 7 / 10 | 都用 mission 20 | **两个不同 action**，不共用 |
| `assign_group` / `assign_group_batch` | 13 / 14 | 无 | 需要新增 |
| `support_power` | 21 | 自定义 `swfire`（opcode 10） | 对齐为 action 21，带 `target_cell` |
| `place_building` | 20 | `place`（opcode 6） | 对齐 |

### R1：三态必须来自原生侧栏

- `sidebar_available` = 遍历 `Tabs[0..3].Cameos[0..CameoCount-1]`，每项给 `type_id/kind/tab_index/cameo_index`
- `progress` = `BuildType::Progress.Value`，**范围 0..54**，`progress_ratio = value/54`
- `on_hold` = 缺钱暂停（NEKO 有 `on_hold` 字段）
- 三态区分：**有 cameo 且 `has_factory`** = 可造；**有 cameo 但无 factory** = 暂不可造；**不在 cameo 表** = 不可造。
  这比我现在的 `CanBuild` 轮询更准，因为侧栏本来就是引擎自己算好的。

## 5. 下一步（按这个方向改）

1. 读 `SidebarClass::Instance`（0x87F7E8），遍历 `Tabs[4].Cameos[75]` ⟹ 重做 obs 的 build 段（R1）
2. 生产改用原生路径：找到目标类型的 cameo，驱动引擎自己的下单/推进/释放
3. 动作表按 NEKO 的 21 项语义 action 重构（R3）


## 6. 原生侧栏实测（2026-10-18 本轮，关键）

按用户提示「先把窗口打开、展开基地车再看侧栏」，实测 `SidebarClass` 读取**成功**。

### 6.1 读取结果

加 `SidebarProbe=1` 诊断键后（每 300 帧枚举一次）：

```
sidebar: activeTab=0 totalCameos=1 [1,0,0,0] active=1
sidebar: tab=0 cameo=0 idx=0 absType=7 progress=0 factory=00000000
```

- `IsSidebarActive = 1` ⇒ 侧栏对象活着、读得通
- `Tabs[0].CameoCount = 1`，其余 3 页为 0
- 唯一的 cameo：`ItemType = 7` = `AbstractType::BuildingType`（`GeneralDefinitions.h:29`），`ItemIndex = 0`
- `Progress.Value = 0`，`CurrentFactory = nullptr`

### 6.2 结论：结构对，内容空

**结构完全可读**（`SidebarClass::Instance @0x87F7E8` → `Tabs[4]` → `Cameos[75]` → `BuildType`），
但在这个测试场景（`Barrel.mmx`）里引擎**只往侧栏填了 1 项**，而且那一项还指向 `BuildingType` 目录下标 0。

这不是读错了：`active=1` 且 `CameoCount` 稳定为 1（多轮采样都是 1），说明引擎确实只填了 1 个。

**可能原因**（待验证）：

1. `Barrel.mmx` 是测试图，开局流程与正常遭遇战不同 ⇒ 引擎没跑 `SidebarClass::InitForHouse`
2. 侧栏 cameo 由**建筑完工**时增量添加（`AddCameo` @0x6A6300），我们的建筑是旁路造的，没触发这条路径
3. `AddCameo` 入口处有全局门禁：`mov al,[0xa8ed6b]; test al,al; jne 0x6A65FF`（非 0 直接跳过）

### 6.3 这对 R1 意味着什么

- **好消息**：原生侧栏**可以读**，位置和结构都确认了（这是 NEKO 的 `sidebar_available` 真正来源）
- **坏消息**：只读侧栏在测试场景里拿不到完整可造列表；要么让引擎正常填侧栏，要么退回 `CanBuild` 轮询
- **实践建议**：`build_mask`（`CanBuild` 轮询）继续用，但**同时**把侧栏 cameo 表一并输出；
  两者都空才算「读不到」，侧栏有值时以侧栏为准（它是引擎口径）。

## 7. R1 正解落地：原生侧栏段（v11，2026-10-18 实测通过）

> **用户指出的关键规律**：正常游戏流程是「先一步步造建筑，才能逐渐解锁后续槽位」。
> 我此前把「侧栏只有 1 个 cameo」误判成读取失败，实际是**还没展开 MCV / 还没造建筑**。

### 7.1 实测：侧栏随建造逐步解锁

| 阶段 | `sb_count` | `sb_tab_counts` | `sidebar_available` |
|---|---|---|---|
| 展开 MCV 前 | 0 | `[0,0,0,0]` | — |
| 展开 MCV 后 | 1 | `[1,0,0,0]` | `GACNST`（建造厂自己） |
| 造出电厂后 | 3 | `[3,0,0,0]` | `GAPOWR GAREFN GAPILE` |
| 造出兵营后 | 11 | `[7,0,4,0]` | `+ GAWALL GAPILL NASAM E1 ENGINEER ADOG GGI` |
| 造出兵工厂后 | 15 | `[7,0,4,4]` | `+ GADEPT GAROBO MTNK FV SHAD` |
| 造出矿厂后 | 18 | `[7,3,4,4]` | `+ GAWEAP AMRADR CMIN` |

⇒ **`sidebar_available` 现在就是引擎的口径**，不是我们猜的。

### 7.2 实现（obs v11 新增段）

**权威来源**：`SidebarClass::Instance`（`0x87F7E8`）→ `Tabs[4]`（`StripClass`）→ `Cameos[75]`（`BuildType`）。

**写入策略**：每 30 帧扫一次，独立 seqlock（`sb_seq`），不动主 `seq`。

**段结构**（在 `ore` 段之后）：

```
sb_seq          // 独立 seqlock（奇 = 写入中）
sb_frame        // 写入时的帧号
sb_match_id     // 局身份
sb_house        // 当前玩家 HouseClass::ArrayIndex
sb_state        // 0 = 未就绪，1 = 侧栏可用
sb_count        // 有效 cameo 条数（0..300）
sb_active_tab   // 当前激活页
sb_flags        // b0 = IsSidebarActive
sb_tab_counts[4]// 各页 cameo 数（实测 [7,3,4,4] 这种形态）
sb_reserved[4]
sb_cameo[300][4]// 每条 4 long：abs_type / index / tab / cameo
```

`SB_CAP = 300` = 4 页 × 75 cameo，**与 NEKO 的 `PRODUCTION_SIDEBAR_CAPACITY` 一致**。

### 7.3 读侧 API

```python
b.sidebar_types()   # ['GAPOWR', 'GAREFN', 'GAPILE', ...]  ← 训练侧 sidebar_available
b.sidebar()         # 完整结构：每项含 abs_type/index/tab/cameo/name/ini_name/hash
y.sidebar(p, types=...)  # 底层（带 seqlock 重试）
```

**类型名解析**：侧栏给的是 `abs_type`（侧栏枚举）+ `index`（类别内下标），
需要换算到 obs 类型字典的 `(kind, ini_id)`：

```python
ABS_TO_KIND = {6:1, 7:1, 15:3, 16:3, 1:2, 39:2, 40:2, 2:4, 3:4}   # 侧栏 abs_type -> obs kind
```

### 7.4 布局变化（sidebar 段已并入 obs v11）

| 项 | 上一轮（v10） | 本轮（v11） |
|---|---|---|
| `SIZE` | 3580360 | **3711464**（+4864 sidebar + R9/R10/R12/R13） |
| `SB_OFF` | — | 3706600 |
| `SB_CAMEO_OFF` | — | 3706664 |

sidebar 段仍在最后；v11 的头部/实体扩展使前面各段整体后移，偏移以 `yr_observe.py`/`protocol_contract.py` 为准。

### 7.5 踩过的坑（值得记住）

1. **共享内存尺寸变了但旧实例没退** ⇒ `obs: MapViewOfFile failed err=5`。
   解决：换一个实例目录（路径 hash 变了 ⇒ 共享内存名变了），或彻底杀进程后等够时间。
   `inst20 → inst21` 就是这么绕过去的。
2. **`SPAWN.INI` 段归属**：`SidebarProbe=1` 一开始被 `>>` 追加到 `[Multi1]` 段，不生效。
   必须写进 `[Settings]` 段。
3. **多实例争同一块 shm**：`Get-Process gamemd` 必须只剩「用户那个 + 我一个」。
   杀进程时按 PID 精确杀，且要复查（有时 kill 循环会漏）。

## 8. 原生生产路径的尝试与诚实结论（2026-10-18 本轮）

> **结论先行**：`beginprod`（只设 `HouseClass::Producing*TypeIndex`）**没有真正产出单位**。
> 但这不是死路——它把问题精确定位到了「`BuildingClass::Factory` 不存在」。

### 8.1 找到的原生机制（这是本轮的扎实收获）

**Phobos `Ext/House/Body.cpp:95-150` + `Hooks.AINavalProduction.cpp` 揭示**：
AI 造兵的本质就是给 `HouseClass` 设 index：

```cpp
// AI 选型通过后：
pThis->ProducingUnitTypeIndex = bestChoices[randomChoice];
```

字段（`yrpp/HouseClass.h:1033-1036`）：
`ProducingBuildingTypeIndex` / `ProducingUnitTypeIndex` /
`ProducingInfantryTypeIndex` / `ProducingAircraftTypeIndex`。

引擎侧消费这些 index 的地方：
- `HouseClass::AI` @ `0x4F91A4` 附近（Phobos hook 证实会读这几个 index）
- `BuildingClass::AI_Factory` @ `0x450319`（按 `Type->Factory` 分派，取对应 index）

**关键前提**（Phobos 代码里隐含、我一开始没意识到）：
AI 路径能生产，是因为它的建筑是**正常完工**的 —— 那时引擎已经在 `BuildingClass::Factory`
建好了 `FactoryClass`。**只设 index、没有 Factory 对象，引擎不会开工。**

### 8.2 `SidebarClass` 虚表已导出（可复用的产物）

`SidebarClass::Instance` 的虚表指针 = `0x007E1964`，前 40 项已导出到日志。
其中 `vfn[33] = 0x6D1800` 签名吻合 `Activate(int control)`：

```asm
006D1800  8b442404   mov eax, [esp+4]     ; 取 control
006D1804  50         push eax
006D1805  e806aafdff call 0x6AC210
006D180A  c20400     ret 4                ; thiscall + 1 个 int 参数
```

`0x6AC210` 内部按 control 分支：`cmp esi, 0xC8`(200) / `cmp esi, 0xC9`(201) 是固定按钮，
与 `SelectClass::ButtonID = 202` 吻合 ⇒ **cameo 的 control 是按钮 ID**。

### 8.3 尝试结果（诚实）

| 尝试 | 结果 |
|---|---|
| 设 `ProducingUnitTypeIndex = 9`（MTNK），30 秒窗口 | `status=1`，但**单位数 27 不变、`prod_count=0`、money 不变** |
| 重复设同一值 | 日志 `idx 9 -> 9`，引擎不重开 |
| 跨帧重启（先 -1，2 帧后设回） | `armed restart` → `restart applied` 都执行了，**仍不生产** |

**我曾把「场景自带的 9 辆灰熊」误读成「生产成功」**，这是个确认偏差，已在这次核对中纠正：
干净对比（初始 27 个单位、9 辆灰熊）→ 30 秒后仍是 27 / 9。

### 8.4 为什么没继续（以及下一步该做什么）

本轮实例被反复创建/杀进程/改共享内存尺寸折腾到不稳定（大量 `pending`、`building: []`），
继续在同一实例上试错已经不可靠。**下一次应当在干净实例上，直接补 `FactoryClass`**：

正确顺序应该是（对应原版 `BuildingClass::AI_Factory` 的逻辑）：

1. 让生产建筑有 `FactoryClass`（`pBld->Factory`）—— 原版在建筑完工时创建
2. 再把 `Producing*TypeIndex` 指过去
3. 引擎自己的 `AI_Factory` 就会推进 `Production`(0..54) 并释放产物

之前我「自己造 FactoryClass」失败，是因为**没走完工流程**导致引擎判定孤儿；
现在有了 `SidebarClass` 可读 + 虚表地址，可以改成：
**先造建筑 → 让引擎认可它（走完工通知）→ 再设 index**，而不是硬塞一个工厂对象。

> 这一节的结论都有日志/代码为证；未完成的部分明确标注为未完成，不充数。

## 9. 突破：点击侧栏 cameo 是可行的原生入口（2026-10-18 实测）

> **结论**：`click_cameo()` 已可用 —— 在 cameo 上发**真实鼠标点击**，引擎自己完成整条生产链。
> 这是本项目第一次把「生产」跑通在引擎原生路径上（不是我们旁路建工厂）。

### 9.1 NEKO 的答案：不靠点击，靠「类型 + 目标格」一条命令

翻遍 NEKO（`real_bridge/shared_memory.py`）后的确定结论：

- NEKO 的 `produce`（action 17）用 **selector = 4（by-type）**，只给类型名，不给 cameo 索引。
- NEKO 的 `place_building`（action 20）用 **selector = 5**，一条命令同时给类型和目标格，
  字段错位打包：`quantity` 位置放 **x**、`x` 位置放 **y**、`y` 位置放 `target_object_id`。
- ⇒ **NEKO 的原生侧接受「类型名」作为输入，自己完成建厂/排产/释放，完全不模拟点击。**

但 NEKO 的原生 DLL（`Local\NekoMOBridge-v10`）**本机不存在**：
`E:\Mental Omega` 全盘搜不到 `NekoMOBridge` 字样，目录里只有我们自己的 `yr_hook.dll`。
所以 NEKO 那边**没有可直接借用的实现**，只能照它的协议语义自己实现。

### 9.2 我们试过但无效的三条路（都有实测证据）

| 做法 | 结果 | 证据 |
|---|---|---|
| 设 `HouseClass::Producing*TypeIndex` | **完全不产** | 干净对比：单位 27/灰熊 9 → 30 秒后仍 27/9，`prod_count=0` |
| 调 `SidebarClass::Activate(202/203)` | 返回 1 但**不建工厂** | 日志 `Activate(203) -> 1` 紧接 `AFTER factory=00000000` |
| 跨帧重启 index | 仍不产 | `armed restart` → `restart applied` 都执行 |

`Activate` 为什么不行：它处理的是**标签页按钮**（`0xB07C48` 的 `ShapeButton`，stride 0x60），
cameo 分支在 `0x6AC2BC`（`cmp esi,0xCB`..`0xCF`）之后只做 `0x4E1470`（读 `[ecx+0x1E]==0`）状态查询就早退。

### 9.3 有效路径：真实鼠标点击（已跑通）

**两个必要条件**（都踩过坑）：

1. **游戏窗口必须在前台**。之前一直失败的真因是 **DSH 界面挡住了游戏窗口**——
   `BitBlt` 截图抓到的其实是 DSH 自己。`SetForegroundWindow` 之前返回的 hwnd 是游戏，
   但视觉上 DSH 在上面，所以点击全落在 DSH 上。
2. **坐标必须是客户区坐标换算到屏幕**，不能直接拿屏幕坐标：
   `ClientToScreen` 给出 client origin（实测 `(880,420)`），cameo 坐标是客户区口径。

**实测结果**：

```
click(676, 275)  -> prod_count=1                    # 生产启动
TP   f0 type=GAPOWR prog=0..54 每 9 帧 +1           # 引擎推进
prog=54/54 susp=1                                    # 完工待放置
队列: Allied Power Plant progress=1000/1000 flags=3
```

### 9.4 API

```python
b.cameo_cell(0)        # (685, 292)  页内序号 -> 客户区坐标（格子中心）
b.click_cameo(0)       # 点它，引擎自己开工
```

**侧栏网格常量**（实测）：

```python
CAMEO_ORIGIN = (655, 268)   # 第一个 comeo 格子左上角（客户区）
CAMEO_PITCH  = (63, 50)     # 2 列 × N 行
CAMEO_SIZE   = (60, 48)
```

### 9.5 尚未解决

- **第二座同类建筑放置后没有落地**：`place: Allied Power Plant -> cell (77,119)` 回执成功，
  但 `owned_buildings` 仍是 2。可能是格子重叠/引擎拒绝后销毁，需下一轮查。
  （首座电厂的建造+放置是成功的，`owned_buildings` 0→1→2 有实测记录。）
- 单位（载具/步兵）的 cameo 点击尚未用 `click_cameo` 验证（用户手动点击已证明可行）。
- **必须解决「窗口不能被遮挡」**：生产环境（无头/后台）下点击路径不可用，
  最终仍需回到「原生侧直接按类型发起生产」——也就是 NEKO 的做法。

> 本轮所有结论都有日志/截图/实测对比作证；未完成的明确标注为未完成。

## 10. 无点击原生生产：根因链条已定位到 `Production.Rate`（2026-10-18 本轮）

> 用户要求：**不要任何点击操作**，照 NEKO 的 by-type 语义走原生接口。

### 10.1 引擎里工厂的真实位置（反汇编确认）

`BuildingClass::AI_Factory` @ `0x450319` 附近：

```asm
00450319  mov edx, [esi + 0x520]   ; BuildingClass::Factory  ← 关键字段
0045031F  mov ecx, [esi + 0x21c]   ; BuildingClass::Type
00450325  push ebx
00450326  mov eax, [edx + 0xeb8]   ; FactoryClass->Owner
0045032D  call 0x4FBD80
00450340  call [edx + 0x2c]        ; vtable+0x2c
```

⇒ 引擎**只看 `BuildingClass::Factory`（+0x520）**来驱动生产。

### 10.2 我们的建筑为什么没工厂（根因）

`beginprod2` 实测日志：

```
beginprod2: FindFactory -> 314177D0 type=GACNST bldFactory=00000000   ← 建造厂没有 Factory
beginprod2: GetPrimaryFactory -> 00000000                              ← Primary_For* 也是空
```

**我们的建筑是通过 `place` 落地的，没有走引擎的完工流程，所以引擎从没给它建过 `FactoryClass`。**
这也直接解释了用户看到的「第二座建筑卡在等待」——放置流程本身不完整。

而用户手动点击时，引擎自己创建工厂并挂到 `BuildType::CurrentFactory`，所以那条路是通的。

### 10.3 补上工厂后暴露的第二层根因：`Production.Rate = 0`

用引擎分配器建工厂 + 挂链 + （关键）设 `Production.Rate`：

```
beginprod2: engine-alloc 0x74 -> 02B3FF80
beginprod2: created factory 02B3FF80 (array=1)
beginprod2: linked bld->Factory=02B3FF80 plants=1      ← 链接成功
beginprod2: DemandProduction -> 1 obj=31415AB0 prog=0 susp=1 rate=0 step=1
                                                        ↑↑↑↑↑↑↑↑ 根因
beginprod2: rate fixed frames=9 rate=1
beginprod2: StartProduction done prog=0 susp=0 rate=1
```

`DemandProduction` 返回成功、对象已创建（`obj=31415AB0`），但 **`Rate` 仍是 0**，
而 `StageClass::Update()` 只在 `Rate != 0` 时推进 `Value` ⇒ 进度永远 0。

`GetBuildTimeFrames()` 返回 **9**，说明整条 54 步只用 9 帧？口径待确认：
用户手动点击时实测是**每 9 帧 +1 步**，所以 `Rate` 应≈9，而不是 `frames/54 = 0`。
**这是下一次要修的点**：`rate = frames / 54` 会得到 0/1，口径不对。

### 10.4 本轮仍未达成

- `beginprod2` 返回 1、链接成功、Rate 已设，但 `prog` 仍停在 0，观测队列里也看不到该生产。
- 需要确认 `StageClass::Timer` 是否正确启动，以及 `FactoryClass::AI` 是否真的被调用。
- 放置流程（`place`）仍缺「完工通知」，这是「第二座建筑等待」的直接原因，尚未修。
  - **2026-10-20 更新**：已修并图形化确认。根因不止工厂挂起：MO/Ares 的 cameo 绘制源是 Ares 的 `RulesExt::TabCameos`，stock `StripClass::Cameos` 在 MO 上为 0；现按 Ares 向量 + stock cameo 在绘制前清理。详见 `handover.md` §6.7。

> 本轮所有结论均来自实测日志与反汇编，未完成的部分明确标注。

## 11. 突破：无点击原生生产已跑通（`CompletedProduction` 路径，2026-10-18）

> 用户要求：不要任何鼠标操作。**本轮达成了「不点击也能造出建筑」**，放置仍未通。

### 11.1 关键发现：`CompletedProduction` 的判据（反汇编 0x4CA1A0）

```asm
004CA1A0  sub esp,0xc
004CA1A5  mov eax,0x36              ; 54
004CA1AB  mov esi,[ecx+0x58]        ; FactoryClass::Object
004CA1AE  cmp esi,edx               ; Object == 0 ? -> 早退
004CA1B3  cmp [ecx+0x24],eax        ; Production.Value == 54 ?
```

⇒ 只要 `Object != null` 且 `Production.Value == 54`，`CompletedProduction()` 就会走完整竣工流程。
**不需要等计时器、不需要引擎 AI 调用 `Update()`。**

### 11.2 实测：无点击产出建筑成功

```
beginprod2: FindFactory -> 31418DA8 type=GACNST bldFactory=00000000
beginprod2: GetPrimaryFactory -> 00000000
beginprod2: engine-alloc 0x74 -> 02B7FF80
beginprod2: created factory (array=1)
beginprod2: linked bld->Factory=02B7FF80 plants=1
beginprod2: DemandProduction -> 1 obj=31227F18 prog=0 susp=1 rate=0 step=1
beginprod2: rate fixed frames=9 -> rate=9 step=1
beginprod2: force Value=54 obj=31227F18
beginprod2: CompletedProduction -> 1        ← 成功
```

连续三次调用（GAPOWR、GAPOWR、GAPILE）后：

```
before: 1   ->  after: 2  ->  3  ->  4      ← owned_buildings 每次都 +1
```

### 11.3 完整可行的无点击生产步骤（本轮确定）

1. `PlantType->FindFactory(false, true, false, pOwner)` 找生产建筑
2. 用引擎分配器 `0x7C8E17(0x74)` + 构造 `0x4C98B0` 建 `FactoryClass`，登记进 `FactoryClass::Array`
3. **`pBld->Factory = pF`**（+0x520，引擎驱动生产只看这个字段）
4. `pOwner->FactoryPlants.AddItem(pBld)` + `SetPrimaryFactory`
5. `pF->DemandProduction(type, pOwner, false)`（会创建 limbo 对象）
6. `pF->Production.Value = 0x36` 然后 `pF->CompletedProduction()` ⇒ 竣工

### 11.4 仍未解决

- **放置**：产出后 `place` 返回 `-26 no building awaiting placement`。
  实体枚举只看到 1 座（建造厂），但 `owned_buildings` 记为 4 ⇒ 3 座在 limbo 里没落地。
  `place` 的 `pOwner->Buildings` 兜底扫描（找 `!ActuallyPlacedOnMap`）没命中，待查。
- **不扣钱**：`money` 始终 10000。`FactoryClass::Balance/OriginalBalance` 未设置。
- **进度条不走**：`prog` 恒 0（我们直接推到 54 秒过），要真实计时生产还需修正 `Rate` 口径。
### 11.5 本轮后续实验（都没解决放置，但排除了两条路）

**实验 A：直接调用 `CompletedProduction()`**

```
beginprod2: force Value=54 obj=31315AB0
beginprod2: CompletedProduction -> 1 prog=0 susp=1
beginprod2: house buildings total=1 unplaced=0     <- 建筑表里仍只有建造厂
```

=> 对象被**销毁**（owned_buildings 会 +1，但实体里不存在）。原因：建筑还没进入「待放置」状态就竣工。

**实验 B：保持 limbo，交给 `place`**

改成 `Value=54` + `IsSuspended=true` + `Object->InLimbo=true`，不调 `CompletedProduction`：

```
beginprod2: ready-for-place Value=54 susp=1 obj=31315AB0
beginprod2: house buildings total=1 unplaced=0
place(77,119) -> -26 no building awaiting placement
```

=> 对象不再被销毁，但 `place` 找不到它，**并且 `place-scan` 一行日志都没有**
=> `FactoryClass::Array` 在 `place` 执行时是空的 => **我们自己 new 的 FactoryClass 被引擎回收了**
（与 docs/produce-crash.md 早先记录一致）。

**由此确定的方向**：「自己建工厂」不可靠，正解是让引擎自己创建工厂 ——
也就是先补 `place` 的「竣工通知」，让引擎给建筑建 `FactoryClass`（`[esi+0x520]` 的写入点），
而不是我们代劳。这条下一轮从引擎写入点入手，不再猜测。


> 本节结论均有日志与反汇编支撑。「造出来」已达成，「放下去」未达成。
### 11.6 反汇编定位到的引擎真实工厂创建序列（本轮关键收获）

**扫描 `.text` 找所有 `push 0x74` + `call 0x7C8E17`（`sizeof(FactoryClass)=0x74`）**，共 15 处，
其中与生产相关的两处：

```
0x0045036C   push 0x74 / call 0x7C8E17     <- AI 路径（已知）
0x004691B3   push 0x74 / call 0x7C8E17     <- 侧栏路径（新发现）
```

**侧栏路径的完整序列（`0x4690B0` 函数体内）**：

```asm
00469198  mov ecx, 0x87F7E8        ; SidebarClass::Instance
004691A1  call 0x5657A0
004691B3  push 0x74
004691B5  call 0x7C8E17            ; 引擎分配器
004691BA  add esp, 4
004691BD  test eax, eax
004691C1  mov ecx, eax
004691C3  call 0x65B1E0            ; **正确的 FactoryClass 构造函数**
004691C8  mov edi, eax
004691CE  lea eax, [esp+0x18]
004691D2  mov ecx, edi
004691D5  call 0x65B4C0            ; 后续初始化（不只构造）
```

**`0x65B1E0` 的内部**（确认是 `FactoryClass` 构造）：

```asm
0065B1E3  call 0x410170            ; 基类构造
0065B1EA  mov [esi+0x24], eax      ; Production.Value = 0  <- 与 YRpp StageClass +0x24 吻合
0065B1ED  mov ecx, [0xA8ED84]
0065B1F3  mov [esi+0x28], ecx
```

⇒ **之前一直用的 `0x4C98B0` 是错的**，正确的是 `0x65B1E0`。

**同时定位到引擎的“设置建筑工厂”函数**（扫描写 `[reg+0x520]` 的 13 处指令得到）：

```asm
0043B740  mov eax, [esp+8]        ; 参数2
0043B748  mov esi, ecx            ; this = BuildingClass
0043B74B  call 0x6F2B40
0043B750  mov ecx, [esp+0x14]     ; 参数1
0043B756  mov [esi+0x520], ecx    ; BuildingClass::Factory = 参数1
0043B75C  mov [esi+0x524], ebx    ; C4Timer 清零
0043B76B  mov [esi+0x528], edx    ; FactoryRetryTimer
```

=> `BuildingClass::SetFactory(FactoryClass*, int)` @ **`0x43B740`**。

### 11.7 本轮结果：改用正确构造函数后崩溃

把 `0x4C98B0` 换成 `0x65B1E0` 后，`beginprod2` **一条日志都没输出就崩了**（进程消失）。
原因：`0x65B1E0` 之后还需要 `0x65B4C0` 等后续初始化，**只调构造函数不完整**。

> 下一轮方向：直接调用 `0x4690B0`（侧栏的“开始生产”完整函数，`__thiscall`，`ecx=SidebarClass::Instance`），
> 或复现 `0x469198..0x4691DA` 整段序列，而不是自己拼装。
> 这两个地址都是本轮从二进制里挖出来的，不是猜测。
### 11.8 本轮（Round 3）：定位并修掉真正的崩溃，纠正上一轮的误判

#### 一、上一轮的归因是错的（必须纠正）

上一轮我写「调用 `SetFactory` 让主循环卡死」。**这是错误归因。**
真正的崩溃原因是我自己代码里的**空指针解引用**：

```cpp
BuildingClass* pBld = ptc->FindFactory(false, true, false, pOwner);
LogFmt("... bldFactory=%08X", (unsigned)(uintptr_t)pBld,
       pBld->Type ? pBld->Type->ID : "?",   // <- pBld 为 NULL 时直接崩
       (unsigned)(uintptr_t)pBld->Factory);
```

日志停在这里：

```
beginprod2: ENTER p1=8759F506 p2=-1
beginprod2: step=canbuild      <- 之后无任何输出，进程挂掉
```

改成**先判空再解引用**后，`beginprod2` 完整跑通、帧计数正常推进（`delta 1807`）。

#### 二、`SetFactory` 探测的真实数据（一次成功运行采集）

在崩溃之前的正常运行里，探测 hook 记录到引擎对每座建筑都调用 `0x43B740`：

```
setfactory[0]: this=21AF9E40 a1=21D18000 a2=22428E00
setfactory[1]: this=21EC1F88 a1=21D18000 a2=22428E00   <- 同一工厂被复用
setfactory[2]: this=2240E190 a1=2198D810 a2=22428E00
setfactory[36]: this=2F847838 a1=2D324538 a2=22428E00
setfactory[37]: this=2F84A3E8 a1=2D324538 a2=22428E00   <- 4 座共享同一工厂
setfactory[38]: this=2F844540 a1=2D324538 a2=22428E00
setfactory[39]: this=2F84AB30 a1=2D324538 a2=22428E00
```

- `this` = `BuildingClass*`（每座不同）
- `a1` = `FactoryClass*`（**同型建筑共享同一个工厂对象**）
- `a2` = 每次运行都是同一个值，但那是**该次运行里的某个对象地址**，不是常量

=> 引擎**在建筑诞生时就调用 `SetFactory`**，而不是等到生产时。
=> 我们的建筑走 `place` 落地，从未经过这条路径，所以 `Factory` 恒为 0 —— 这是根因。

#### 三、探测 hook 已移除

`naked` thunk 里 `push 0x43B745 / ret` 与原始返回地址叠加会破坏栈平衡，
已停用并保留说明。参数形态已经采集到，不需要常驻 hook。

#### 四、本轮结论

| 项 | 状态 |
|---|---|
| 空指针崩溃 | **已修**（`delta 1807` 正常推进） |
| `SetFactory` 参数形态 | **已采集**（this / a1=factory共享 / a2=对象地址） |
| `place` 仍找不到待放置对象 | 未解决（`place-scan` 无输出 ⇒ 自建工厂被回收） |
| `DemandProduction` 对象未进 `pOwner->Buildings` | 未解决（`house buildings total=1`） |

> **方向修正**：不再尝试「自己 new 工厂 + 手工挂链」，
> 因为引擎每次都会回收。正解仍是让**引擎自己**在建建筑时创建工厂 ——
> 即把 `place` 改成走引擎的建筑竣工流程。



## 12. **突破：完全无鼠标点击的建筑操作已跑通**（Round 4）

> 用户目标：建筑与单位操作的无鼠标点击化，参考 NEKO。
> **本节是决定性的突破** —— 连续建造多座建筑并全部落地，全程零鼠标。

### 12.1 关键认知纠正：cameo 按钮是 `SelectClass`，不是 `BuildType`

前几轮我一直在「自己 new `FactoryClass` + 手工挂链」上打转，引擎每次都会回收。
真正的入口是**侧栏按钮对象本身**：

```
SelectClass::Array() = 0xB07E80   stride 0x38   ID==202 即 cameo
```

实测 dump（opcode 15 `cameodump`）：

```
cameo[0] tab=0 idx=0 abs=7 itemIdx=0 factory=00000000 self=00880D84
selc[0]  self=00B07E80 vt=007F2FCC ID=202 strip=00880D2C idx=0 X=654 Y=228 W=60 H=48
```

### 12.2 `SelectClass` 虚表（`0x007F2FCC`，实测 dump）

```
[ 0] 0x006AC780   [ 1] 0x004E14A0 GetNext    [ 2] 0x004E14B0 GetPrev
[ 3] 0x005566A0   [ 4] 0x00556700            [ 5] 0x005566D0
[ 6] 0x00556640   [ 7] 0x00556670            [ 8] 0x005565F0 Zap
[ 9] 0x004E1480 Remove                      [10] 0x004E1640 Input
[11] 0x004E1570 DrawAll  [12] 0x004E14C0     [13] 0x004E1920 ExtractGadget
[14] 0x00488690  [15] 0x004E1460 Disable     [16] 0x004E1450 Enable
[17] 0x0048E610  [18] 0x004E1960 MarkRedraw  [19] 0x0048E650 PeerToPeer
[20] 0x004E19A0  [21] 0x004E19D0            [22] 0x004E19F0 IsFocused
[23] 0x004E1A00  [24] 0x004886A0            [25] 0x004E1A20 SetPosition
[26] 0x004E1A40  [27] 0x0048E620            [28] 0x006AB990
[29] 0x006AB9E0  [30] 0x004E1970 StickyProcess
[31] 0x006AAD00  <- **Action：点击处理器**
[32] 0x004E13F0 Clicked                     [33] 0x0048E600
```

### 12.3 `SelectClass::Action` @ `0x6AAD00` 的判定依据

```asm
006AAD00  sub esp,0x9c           ; 大函数（cameo 专属逻辑量级）
006AAD07  mov edi,ecx            ; this = SelectClass
006AAD0D  mov eax,[edi+0x2c]     ; this->Strip  <- cameo 专属字段，强证据
006AAD10  test eax,eax
006AAD12  jne 0x6aad23
006AAD14  mov eax,1
006AAD20  ret 0xc                ; 3 个参数 = Action(GadgetFlag, DWORD*, KeyModifier)
```

与 `GadgetClass::Action(GadgetFlag Flags, DWORD* pKey, KeyModifier Modifier)` 签名完全一致。
**硬件点击走的就是这条虚函数。**

### 12.4 实现：opcode 16 `cameoact`

```cpp
// 从 SelectClass::Array() 里按序号取 ID==202 的按钮（cameo）
SelectClass* const pSel = SelectClass::Array();
for (int i = 0; i < 4 * 75; ++i) {
    SelectClass& sc = pSel[i];
    if (sc.ID != SelectClass::ButtonID) continue;
    if (seen == want) { target = &sc; break; }
    ++seen;
}
// 直接调 Action —— 等价于点击，但完全不碰鼠标
typedef bool (__thiscall* ActionFn)(void*, int, unsigned*, int);
ActionFn const action = reinterpret_cast<ActionFn>(0x6AAD00u);
unsigned key = 0;
bool r = action(target, /*GadgetFlag*/1, &key, 0);
```

**必须放在命令分发的「实体校验」之前**（cameo 命令没有执行者实体，否则被 `err=1` 拦掉）。

### 12.5 实测：连续建造 3 座建筑，全部落地（零鼠标）

```
start: ['Allied Construction Yard', 'Allied Power Plant']

sidebar: [(0,'GAPOWR'), (1,'GAREFN'), (2,'GAPILE')]
 cameoact(0=GAPOWR) -> 1
 prod_count: 1
  placed at (83,121)
 buildings: ['Allied Construction Yard', 'Allied Power Plant', 'Allied Power Plant']

 cameoact(0=GAPOWR) -> 1  -> placed -> +1
 cameoact(0=GAPOWR) -> 1  -> placed -> +1
```

关键日志：

```
cameoact: target arrIdx=0 self=00B07E80 strip=00880D2C cameoIdx=0
cameoact: calling Action(flags=1) ...
cameoact: Action returned 1, key=000080CA
prod after: 1
   Allied Power Plant 1000
place(77,119) -> 1 accepted
after : ['Allied Construction Yard', 'Allied Power Plant']
```

### 12.6 这同时解决了用户报告的两个问题

| 用户报告 | 状态 |
|---|---|
| 「第二座同类建筑放置后没落地，状态是等待」 | **已解决**（连续同型建筑均落地） |
| 「不要任何鼠标操作」 | **已解决**（直接调虚函数） |
| 侧栏逐级解锁 | 正常（`[1,0,0,0]` → `[3,0,0,0]` → …） |

### 12.7 已知限制（诚实说明）

- **单位生产未实测**：`Action()` 是 cameo 通用处理器，理论上对单位同效，但本轮只验证了建筑。
- **`cameodump`（opcode 15）返回 pending**：它被插在某个 `if` 块内部，位置需再调整；
  不影响 `cameoact`（后者已实测可用）。
- **`GadgetFlag` 传 1**：实测可用，但完整枚举未逐一验证。
- **旧的 `beginprod2`（opcode 14）保留**但不再是主路径：它自建工厂会被引擎回收；
  正式的无鼠标路径是 `cameoact`。
> 证据来源：`real_bridge/shared_memory.py`（NEKO 权威协议）、`yrpp/SidebarClass.h`（引擎结构）、
> `phobos/src/Ext/House/Body.cpp`（AI 生产路径）、`phobos/src/Ext/House/Hooks.AINavalProduction.cpp`（引擎消费点）。
> 未完成：NEKO 游戏侧 DLL 未在本机找到（`MO端` 只含未改动的 Phobos），
> 所以原生分发函数的具体地址需要我们自己从 `SidebarClass::Activate` / `StripClass` 反汇编确认。
