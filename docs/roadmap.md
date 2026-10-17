# 阶段、验收与缺口

## 原版改造：五个工作日（投入上限，提前遇阻即转后备路线）

| 阶段 | 实施内容 | 验收 | 状态 |
|---|---|---|---|
| 第 1 日 | 兼容与隔离：私有副本、验证挂钩签名、跳过单实例守卫、按配置直接进入场景 | 同一桌面会话中两个真实游戏实例同时存在 | **已达成**：私有副本+硬链接隔离、补丁前逐字节签名校验、跳过 AppMutex 多开、自研钩子 DLL 按 SPAWN.INI 直进遭遇战；两实例同会话并存且都成功开局（`StartScenario TRUE`） |
| 第 2 日 | 推进与观测：主循环暂停、推进帧数、帧边界快照、种子及局身份 | `step(1/4/8)` 帧数正确，暂停时逻辑帧不增长 | **全部达成**：step 精确 1/4/8、暂停零增长、帧边界 seqlock 快照（资金/电力/单位计数/败北）、match_id+seed 重开更换、两实例观测通道互不串局 |
| 第 3 日 | 完整下令：移动/攻击/部署/生产/放置/维修/出售/特殊能力 | 两个受控玩家能独立运营和战斗 | **主体达成**：实体观测（稳定 id）+ 命令通道（move/attack/stop/deploy）+ **同进程双受控玩家**（HumanHouses=2，AI 停摆、双方各自独立受控、已交火掉血）；**生产与放置已打通**（原版路径：新建 `FactoryClass` → `DemandProduction(…, queue=true)` → `Unsuspend` → 落地时 `Object` 释放；实测电厂落地后 `buildings=2 money=9355 power=+200`，见 architecture.md）；**达成**（按第 3 日验收口径"两个受控玩家能独立运营和战斗"）：实体观测、命令通道（move/attack/stop/deploy/produce/place）、双受控玩家、生产/放置/单位出厂、采矿、交战到胜负。**显式推迟**：维修/出售（原版走侧栏"出售模式"，需另找入口）与特殊能力（超武/传送/心灵控制等，属后续阶段）；通信载体按 architecture.md「训练侧通道」实现（共享内存+seqlock 替代 plan 的命名管道，撕裂/串局两风险均已消除）；地形/探索状态**不导出**（未来若加地图通道，必须按已探索掩码过滤） |
| 第 4 日 | 跳过图形处理：跳过绘制/显示提交/音频，处理焦点限制 | 无可见窗口，遭遇战逻辑持续运行 | **达成**：无画面（隐藏窗口）✅、焦点处理 ✅、音频（-noaudio）✅、逻辑持续运行 ✅、跳过绘制调用 ✅（`TacticalClass::Render` 入口改 `ret 12`，单实例 338→3193 帧/秒）、**绘制开/关逐帧对照通过** ✅（须先修好局内随机数播种：改 `Randomizer` 构造函数实参；协议与证据见 architecture.md「跳过绘制」）。另：**开场动画已解决**（影片包置空，CnCNet 同款做法）、**意外全屏已规避**（YR 自带 `Windowed/NoWindowFrame` + cnc-ddraw `windowed=true`）、**载入画面与启动声音已去除**（`SkipLoadingScreen` 跳过 `LoadProgressManager::Draw`；`HideUntilMatch` 进局前隐藏窗口、进局显示；`MuteBeforeMatch` 置零 `VoicesEnabled`/`ScoresPresen` 并在进局恢复），见 architecture.md。**2026-10-17 起更彻底**：`NoWindow=1`/`NoSound=1` 把窗口与声音改到源头（导入表补丁：窗口任何时刻不可见、Bink 音轨 + `DirectSoundCreate` 设备全断），见 architecture.md「更彻底的一版」 |
| 第 5 日 | 八实例验收：并行、重复重开、故障恢复、绘制对照、吞吐 | 八局隔离运行并完成训练闭环 | **达成**：8/8 同时进对局、8 个互异 match_id、合计 1.33 GB / 0.81 核；**确定性+绘制对照** ✅（第 4 日）；**双智能体闭环** ✅（采矿/建造/生产/攻击/胜负）；**60 分钟驻留** ✅（58/58 采样 8/8 隔离）、**100 次重开** ✅（ok=100/fail=0）、**故障恢复** ✅（杀一实例其余继续，重建后以新 match_id 归队）、**吞吐报告** ✅（performance.md） |

## 第 1 日收尾后立刻要做的（进入第 2 日前的对局质量）

1. **对局配置质量**：当前开局数秒即结束（人类仅 MCV、AI 已建成 10+ 建筑）。排查顺序：
   - 出生点：启用 `Spawn_AssignHouses` 补丁（0x68745E / 0x68ACFF）并指定 `SpawnLocations`；
   - 地图：换用正式遭遇战地图（当前是 CnCNet 生成的 `spawnmap.ini` 平坦测试图），并确认 MIX 内地图名的正确写法；
   - 起始单位：`UnitCount` > 0；AI：`AIPlayers`/`AIDifficulty` 与起始建筑（`Bases`）。
2. 双实例进局后确认：命令、观测、配置、日志不串局（第 3 日会全面验证）。

## 验收对照（plan 第 5 节，2026-10-13 更新）

| 验收项 | 证据 | 状态 |
|---|---|---|
| 八实例持续运行一小时；命令、观测、配置、日志不串局 | `scripts/soak8.ps1 -Minutes 60`：逐分钟采样 `alive/inmatch/distinct_matches/ws/frames`；每 5 轮逐实例命令探针（暂停→下令→按步 150 帧→恢复）写入 `.local/evidence/soak8_60min.log` | **达成**：60 分钟 58 次采样**全部** 8/8 存活、8/8 进局、**8 个互异 match_id**（零串局）、工作集合计 1.33 GB、帧号持续递进（末次 344 773..408 732）；88 次命令探针全部 `ok:true`（`moved` 24 次为真，其余受长局寻路/占格影响，见 tooling.md 判据说明） |
| 每实例重复重开 100 次，旧实体标识与旧命令不影响新局 | 命令环在开局时清零（`cmd_write/cmd_done/cmds`）；`match_id` 每局更换、实体 id 表随之重建；`scripts/restart_loop.ps1` 逐轮验证（每轮新 match_id + 暂停下令按步） | **达成**：`inst09` 连续 100 轮 **ok=100 / fail=0 / NO MATCH=0**，每轮新 `match_id`（其中 82 轮读数即已确认新 id，另 18 轮读到的是上一局残留快照——测量假象，脚本已改为"id 变化才接受"，见 tooling.md）、99 次命令探针 `ok:true`；启动耗时 0.8 s（空闲）～43.5 s（八实例驻留期间）；脚本修好读数判定后复跑 20 轮，**20/20 全部 `new_match=True`** |
| 暂停、推进、终局和超时返回统一接口 | `paused/steps` 通道：暂停零增长、`step(1/4/8)` 精确；终局：`ShortGame=1` 下拆掉对方建造厂即结束 | **达成**：交战测试把对方建造厂打到 `hp=0` 后，`house1 defeated=1`、对局判负 |
| 双智能体完成采矿、建造、生产、攻击和胜负闭环 | 双玩家节点（`HumanHouses=2` ⇒ 两个 MCV、两座建造厂）；建造：`produce`+`place`（电厂落地 `power=+200`）；生产：兵工厂→坦克出厂（`units 2→3`）；采矿：矿厂落地后免费矿车自动往返 `money 9519→13019`；攻击→胜负：6 单位把敌方建造厂打到 `hp=0`，随后 `house1 buildings=0 defeated=1`（`ShortGame=1` 判胜负） | **达成**（各环节均有实测证据） |
| 同地图、种子、命令序列下，显示模式与跳过绘制模式的逐帧关键状态及随机数状态一致 | 按步对照协议（探针先行 + 同一对局帧 + 同模式对照）：帧 1/2/5/30/1000/20000 与"移动命令 +900 帧"后，`hash_all/hash_pos/rng` 两种模式**完全一致**；`SkipRender=1` 单实例 338→3193 帧/秒 | **达成** |
| 训练观测不泄露未探索区域、敌方隐藏单位、敌方私有经济 | `SPAWN.INI [Settings] ObsFilter=1` ⇒ obs `version=4`：非本机玩家实体仅在 `TechnoClass::DiscoveredByCurrentPlayer` 时上报；非本机房资金/电力/计数一律 `-1`（`defeated` 仍公开） | **已验证**：`version=4`、`house money=[(0,10000),(1,-1),(2,-1)]`、实体总数 154→145（隐藏项不再上报） |
| 一实例崩溃/超时后其余继续；管理器能单独重建故障实例 | `scripts/fault_injection.ps1`：三实例在跑 → 按路径强杀其一 → 验证其余帧号继续推进 → `scripts/instance_manager.ps1 -Action rebuild` 单独重建 | **已验证**：杀掉 inst12 后 inst10/inst11 帧号 11→2071、116→2174 继续推进；重建后的 inst12 以新 `match_id`（1924861970）重新进局 |

## Mental Omega（mod 版）接入状态（2026-10-13）

| 目标 | 结果 |
|---|---|
| MO 的 exe 是否兼容我们的挂钩 | **兼容**：MO 的 `gamemd.exe` 与原版 `.text/.rdata/.data` **逐字节相同**（只差 8 个 PE 头字节 + 尾部填充） |
| MO 能否加载我们的 DLL | **可以**：Ares 3.0 + Phobos 0.4.0.2 + `yr_hook` 三方共存（见 docs/mental-omega.md 的注入命令与冲突账） |
| 无窗口 | **达成**：进局前隐藏本进程所有可见窗口（含 MO 的模态对话框），后台 400 ms 清扫线程；实测双实例所有窗口 `visible=False` |
| 多实例 | **达成**：mo01/mo02 同时运行（各 64 MB，独立共享内存）；关键是我们独有的 AppMutex 补丁（Ares 不管这一处） |
| 直进对局 | **不走我们的直进**：MO 的开局由 `cncnet5.dll` 的 spawn 流程负责（两处开局调用点被它改写、签名失配后安全跳过，属预期；见 `mental-omega.md` §3.1）。用你们既有的计划任务通道即可进对局 |
| 无声音 / 无图形（MO） | **达成**：`RA_r.ini` 里 `MuteAll=1`（音效+音乐总开关置 0，不恢复）、`SkipRender=1`（`TacticalClass::Render` → `ret 12`）、`SkipLoadingScreen=1`、`Headless=1`，**2026-10-17 起再加 `NoWindow=1`/`NoSound=1`**（导入表补丁：窗口任何时刻不可见 + Bink 音轨/DirectSound 设备全断）；实测走 `VOLKNET-MO-Launch` 时窗口全隐藏（31 次采样 0 次可见）、日志有 `render-stub`/`audio: muted for good`/`nosound: DirectSoundCreate blocked`、对局照常推进 |
| 多实例（MO） | **机制就绪**：任务默认 `MultipleInstances=IgnoreNew` + MO 需提升运行 ⇒ 每实例一个克隆 + 一个任务；`scripts/mo_cluster_prepare.ps1`（克隆、含钩子与配置）与 `scripts/mo_cluster_tasks.ps1`（打印/注册每实例任务，注册需一次提权）已就绪 |
| 速度实测（MO） | **达成**：遭遇战 `GameSpeed=0` 下关绘制 **1294.7** / 开绘制窗口隐藏 **624.5** / 开绘制窗口可见 **452.3** 帧每秒（×2.07、×2.86），均约 1 核；复现配方见 docs/mental-omega.md §6 |

## 本轮需求（R1–R6）状态表（2026-10-18）

| 需求 | 优先级 | 状态 | 交付物 | 证据 |
|---|---|---|---|---|
| **R1** 建造可用性查询：给定类型，三态（可造/不可造含原因/未知），结构同 place 段、异步就绪、独立 seqlock | P0 | ✅ **完成** | obs **v9** `build_*` 段（偏移 2,850,348，`build_seq` 独立 seqlock，`build_mask[2048]` + `build_reason[2048]`）；ctrl opcode 8 `canbuild`（定向 + 全表）；`Bridge.can_build/build_table/build_of`；`yr_observe.py --canbuild/--canbuild-all/--canbuild-type` | 定向：`GAPOWR` 无厂 → `cannot+no_producer_building`；超武 → `unknown+no_type_object`；部署 MCV 后**同类型变 `can`**；全表 573 类型 **15 ms**（can 1 / cannot 560 / unknown 12）；AI 房 can 22。见 bridge-protocol §2.10 |
| **R2** 观测段不得中途停更：停更要有显式状态位说明原因，不能静默失读 | P0 | ✅ **机制完成**（9 个原因里 5 个有实测样本，4 个仅代码路径） | 主段「停更镜像」6×long（+2,854,508，写在主 seqlock 之外）＋ 独立存活段 `reason` 0–8；`DllMain(DETACH)` 写 `reason=4` 收尾 | 已实测：`running`/`pre_match`(冷启动 +0.73s)/`paused`(主段冻结而心跳继续)/`exiting`/`obs_disabled`，外加 `verdict=gone`(pid 消失)。**未实测**：2 载入中（冷启动 60ms 采样未出现，`pre_match` 直接跳 `running`）、6、7、8（8 需回菜单，headless 无法脚本触发）。启动瞬态还抓到**宿主进程写 `exiting` 的假信号**（+0.61s，游戏其实在启动）⇒ 读侧须结合 `pid`/`write_side_alive`。见 bridge-protocol §2.11 的原因码验证表 |
| **R3** 21 个动作落地映射：每个要么实现，要么明确说由 move/attack 承载，问题逐条列出 | P0 | ✅ **完成** | **新增 `docs/action-mapping.md`**（速览表 21/21 + 逐条问题 40+ 条 + 承载关系图 + 实测记录）；新增 ctrl opcode 9 `mission`（通用任务通道，一次打通 9 个动作） | ✅ 实测 7（stop/move/attack/deploy/guard/hunt/retreat）、🟡 未实测 8、⚠️ 危险 1（produce）、❌ 未实现 5（其中 explore→move、auto_attack→attack+guard 已明确承载） |
| **R4** 拒绝原因要能区分「谁的问题」：模型选错 vs 训练侧没算准 | P1 | ✅ **完成**（含诚实限制） | ctrl **v4** 每槽加 `fault`（0/1/2/3/4）+ `pre_state`（1/0/-1/9/-9）+ `pre_reason` + `type_ini_id` + trailer `last_fault`；`FaultOf()` 单点判定；`yr_cmd.FAULT_TEXT/PRE_TEXT` | 实测 `-21→fault=1`、`-32→fault=1`、`-3→fault=1`、`-26→fault=2`。**限制**：`fault=4`（训练侧没算准）规则已实现但本轮无真实触发样本，只作为约定记录 |
| **R5** 只读旁路：极小存活段（帧号/in_match/match_id/defeated），主段失效仍能判断游戏在推进 | P2 | ✅ **完成** | 独立 **72 B** 存活段 `Local\RA_r_live_<hash>`（magic `0x4C724152`，每帧写）；`Obs=0` 时只写它；读侧 `alive_report()` + `verdict`（running/write_side_ok/stalled/**gone**，靠 pid 判进程消失）；`Bridge.alive()/liveness()`，主段缺失时 `state()` 退化不抛异常 | `Obs=0` 实例：主段 `obs_ok=0 main_tick=0`，存活段 1 s 心跳 +8536、`frame=89635 in_match=1 match_id` 正常 ⇒ **主段完全不在了也能判断在推进**；`entities()` 抛明确异常不静默 |
| **R6** 类型名完整性：要么完整，要么同时给 hash 与 INI id | P1 | ✅ **完成** | 类型项 48→**120 B**：`ini_id`（INI 枚举下标）+ `name_len`（≥64 自证截断）+ `ini_name[24]`（INI 段名）；回执侧 `type_ini_id`/`type_ini_name`；库侧 `type_of()` + `_resolve_type()` 双名支持 | 原版 573 条里**12 个显示名重复**（`Light`/`Telephone Pole`/`Army Tent`/`ZZZ Building` 各×4、`Civilian`×3）⇒ 显示名 hash 必然冲突（实测 12 个冲突哈希）；`ini_name` 无空值、最长显示名 45 字符未截断 |

## 第二轮需求（R7–R8）状态表（2026-10-18，obs v10）

| 需求 | 优先级 | 状态 | 落地 | 实测 |
|---|---|---|---|---|
| **R7** mode 枚举回读：v8 无 mode，MODE_NAMES 原出处（已删 NekoMO 段头）无活动来源 | P2 | ✅ **完成** | 找到**引擎权威来源**：`SessionClass::Instance`（0xA8B238，`yrpp/SessionClass.h:59`）+ `GameMode` 字段（`:137`）；枚举 Campaign=0/LAN=3/Internet=4/Skirmish=5（`GeneralDefinitions.h:872`）。obs v10 头部 +`mode`；三态 **-1 读不到** / 0 战役 / 3 LAN / 4 Internet / 5 遭遇战；`yr_observe.MODE_NAMES` 按此建表；`Bridge.state()[mode/mode_name]` | ✅ `mode=5`、`mode_name=skirmish`（spawn 场景）。见 `docs/r7-r8-v10.md` |
| **R8** [已补 cargo 实测 2026-10-18] 矿格储量 + 采矿车明细：v8 只有 overlay 位域（无储量），采矿车无 cargo，`resources` 整块 `available=False` | P2 | 🟡 **矿格完成 / 采矿车货量字段就位（非零路径未实测）** | **矿格**：`ore` 段（独立 seqlock + 逐格 u16 价值 + `ore_total`/`ore_riched`/`ore_truncated`），数据来自引擎自己的 `CellClass::GetContainedTiberiumIndex()` @0x485010 与 `GetContainedTiberiumValue()` @0x485020（不猜偏移，`yrpp/CellClass.h:162-176` 实证）；换局全量重扫 + `OrePerFrame`（默认 4096）增量。**采矿车**：实体 +`cargo`/`cargo_cap`，来源 `TechnoClass::Tiberium` 的 `StorageClass::GetTotalValue()` @0x6C9600 / `GetTotalAmount()` @0x6C9650 | ✅ 矿格：70×73 `cells=5110 riched=88 total_value=23700 truncated=0`，矿格样例 `(64,39,125)…`；164 实体全部读出无崩溃、非采矿单位 `cargo=0` 正确。**cargo 已实测**（2026-10-18）：用修好的 produce 链造出 `Chrono Miner`，`cargo` 在 `0→325→0→375→450→275` 之间跳动（装满→卸货循环），`mission=10 Harvest` 稳定 ⇒ `StorageClass::GetTotalValue()` 工作正常。**收尾已完成（2026-10-18，`docs/r8-tail.md`）**：① `OrePeriod`（默认 300 帧）周期重扫，矿量实时跟随（实测 `ore_pass=2218`，`ore_total` 随采矿 23700→24900→27700 变化）；② `cargo_cap` 改为**价值口径** = `Storage × TiberiumClass::Value`（实测 `20×25=500`，与 `cargo` 峰值吻合，不再出现假「超上限」），并保留 `cargo_units_cap`=数量口径（20） |

## produce 修复后的验收（2026-10-18，inst20）

`py -3 .local/tools/v9_acceptance.py <实例目录>` —— **12/12 通过**（该脚本已支持从 argv 指定实例）。
另附本次 produce 链实测：建造厂→电厂→兵营→兵工厂→矿厂 5 座全部落地，`power_output` +200，
造出 `Chrono Miner` 并采到 `cargo` 变化（0→325→0→375→450…）。详见 `docs/produce-crash.md`。

## 本轮需求验收（R1–R6，2026-10-18，可复跑）

验收脚本 `.local/tools/v9_acceptance.py`（本地，不入库；逻辑与下面逐条一致），对活实例 inst12 跑出 **12/12 通过**：

| 需求 | 检查点 | 实测输出 |
|---|---|---|
| R1 | 三态取值 | `state=can reason=none`（同一进程内还观测过 `cannot`/`unknown`） |
| R1 | 独立 seqlock | `build_state` 含 `build_seq`/`build_can`/`build_cannot`/`build_catalog`/`build_flags`… |
| R1 | 异步就绪 | `state=2 scanned=573/573` |
| R2 | 显式 reason 位 | `reason=running state=1`（另有 paused/obs_disabled/pre_match/exiting 实测样本） |
| R2 | 心跳可判停更 | `verdict=running stalled=False age_ms=31` |
| R4 | 请求侧归属 | `-21 → fault=1`（模型选错） |
| R4 | 引擎侧归属 | `-26 → fault=2`（引擎状态不满足） |
| R4 | pre_state 字段 | `pre=not_checked`（该命令类型不做前置，属正常 `-9` 口径） |
| R5 | 极小存活段字段 | `frame=905039 in_match=1 match_id=1343342042 defeated=0` |
| R5 | 进程存活判定 | `write_side_alive=True verdict=running` |
| R6 | hash + INI id 三件套 | `hash=-2024147706 ini_id=0 ini_name=GAPOWR name_len=18 name=Allied Power Plant` |
| R6 | 截断自证 | `name_truncated=0` |

R3 单独验收：`docs/action-mapping.md` 速览表 **21 行**，动作清单与 `read-inject-bridge-plan.md` §2.4 的 21 项
**逐项、按序完全一致**（缺 0、多 0），每行都有现状 + 承载方式 + 实测列，§2 另有 40+ 条问题清单。

契约测试：`py -3 tools/protocol_contract.py`（静态）与 `--instance`（活实例）**均 exit 0**。

## 待验证/风险

- ~~影子 `gamemd.exe` 进程~~ **已查明**：是用户本机 Mental Omega 栈自身启动的（`Syringe.exe` → `gamemd.exe`，以管理员完整性运行故路径不可读），与本项目实例无关。
- 生态地址来自 CnCNet/yrpp-spawner（固定 commit）与本机字节互证，但"直进对局"分支的实现（`Spawner.cpp`）尚未在本机跑通。
- 本机为"集成补丁"副本：`CopyProtect__Validate` 与 `GetCDIndex` 已被预先修改，替换 exe 后补丁表需同步复核（启动器会因签名不符而拒绝启动，属预期保护）。

## 后备复刻路线（S0–S4）

未启动。S0 数据基础（MIX/INI/类型注册表）待原版路线第 5 日结论后决定是否开工。
