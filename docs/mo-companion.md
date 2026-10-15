# mo_companion（NEKO ⇄ 心灵终结 桥）核验报告

> 核验对象：`E:\Mental Omega\MO端-覆盖进心灵终结根目录\{Phobos.dll, Phobos.pdb}` + `E:\Mental Omega\NEKO端-覆盖进NEKO根目录\resources\bin\plugin\plugins\mo_companion`（v0.23.0）
> 核验方式：**① Python 侧静态读码 ② 游戏侧 PDB 符号解析 ③ 二进制字符串定位 ④ 实机 mmap 探针（本机 MO + 计划任务起游戏）**
> 结论分级：**已实测** / **已读证（文件:行号）** / **推断** / **未验证**

## 0. 一页速览

| 问题 | 结论 | 强度 |
|---|---|---|
| 读取方式 | 游戏侧改版 **Phobos.dll** 建 **Windows 命名共享内存**，Python 侧 `mmap` 解析结构化二进制 | 已实测（本机连上，`native_protocol=10`） |
| 注入方式 | **不是** 进程注入/RPM/WPM：是 Syringe 已有的 Phobos 里新增一个编译单元 `MOBridge`，随游戏进程内读引擎对象并写共享内存 | 已读证（PDB 符号 + DLL 字符串） |
| 是否用 ctypes / 视觉 | 全插件树、全 MO 目录 **ctypes = 0 命中**；无 OCR/截图实现（唯二出现 screenshots 是"禁止从截图推断"的提示词） | 已读证 |
| 引擎侧动作种类 | **21 种**（action code 1–21，唯一命令通道） | 已读证 + 实测（写邮箱收到 ack 与状态码） |
| NEKO 侧工具 | **55 个** `mental_omega_*` `@llm_tool`（去重 55） | 已读证（子代理独立计数） |
| HTTP 接口 | **11 个**（GET 2 / POST 9），本地回环 48971 | 已读证 |
| 状态码 | **8 个**（1 accepted + -1…-7） | 已读证 + 实测（收到 -3 与文本 "invalid player object"） |
| 遥测通道 | **4 条映射**：主 v10 + Economy v1 + Production v3 + Markers v1 | 已实测 |
| 实机能力 | 菜单态就能读到 `frame=1506 mode=campaign`、可见实体 116（敌 56 / 中立 31 / 己 29）、经济与生产遥测；`set_control(True)` 成功（**非提升进程可写**） | 已实测 |

## 1. 三层架构（实测链路）

```
gamemd.exe（MO）+ Phobos.dll（改版：内含 MOBridge 编译单元）
   │  OnGameFrame / OnScenarioEnd / Start 钩子
   │  ① 读引擎对象 → 写 4 条命名共享内存
   │  ② 轮询 COMMAND 邮箱 → 转成引擎命令（21 个 action code）
   ▼  Windows 命名共享内存（Local\NekoMOBridge-*）
本地 HTTP Bridge（127.0.0.1:48971，由 NEKO 侧进程内启动，real_bridge/）
   ▼
NEKO 主进程 → 插件 mo_companion（9466 行 plugin.py + 55 个 llm_tool）
```

## 2. 游戏侧证据（改版 Phobos）

| 证据 | 内容 |
|---|---|
| DLL 字符串（UTF-16） | `Local\NekoMOBridge-v10` @0xcf16c、`-Economy-v1` @0xcf19c、`-Production-v3` @0xcf1d8、`-Markers-v1` @0xcf21c（ASCII 扫不到，必须按 UTF-16 扫） |
| 导入 | `CreateFileMappingW`（ASCII @0xfd31c） |
| PDB 符号（66 个 `MOBridge::`） | `Start`、`OnGameFrame`、`OnScenarioEnd`、`ExecuteCommand`、`ExecuteAssignGroupBatch`、`CommandMailbox`、`CommandStatus`、`ActionCode`、`GameSnapshot`、`EntityRecord`、`HarvesterRecord`、`OreCellRecord`、`LandmarkRecord`、`AlertRecord`、`MarkerRecord`、`EconomyTelemetry`、`ProductionTelemetry`、`SharedHeader`、`SharedMemory`、能力位域常量（`AmmoShift`/`UpgradeSlotMask`/`IsEngineer`/`HasTransportCapacity`/`InTacticalTeam`/`CanDeploy`/`IsDeployed`） |
| 构建来源 | PDB 里的源码路径：`…\NEKO\vendor\Phobos-release-0.4.0.2\yrpp\…` + `MOBridge.cpp` / `MOBridge.h` / `MOBridgeMemory.h` → **上游 Phobos 0.4.0.2 + 一个新增单元**；overlay 只给 DLL+PDB，**不给源码** |
| 枚举（PDB 类型流） | `ActionCode`：`Mine, Return, Retreat, Stop, Move, …`（顺序与 Python `ACTION_CODES` 1..21 一致）；`CommandStatus`：`Accepted, ControlDisabled, UnsupportedMode, InvalidUnit, InvalidTarget, InvalidAction` |
| 字节一致性 | `E:\Mental Omega\Phobos.dll` 与 overlay 里的副本 **SHA-256 相同**（前 16 位 `1d720674ca084e6d`），即线上跑的就是带桥的改版；`Ares.dll` 无任何桥字符串 |

## 3. 协议（读 = seqlock，写 = 单邮箱 + seq/ack）

主映射 `Local\NekoMOBridge-v10`，**SHARED_SIZE = 4,352,100 B**，magic `0x4D4F4E4B`（'N O M K' 小端），协议 10；兼容旧版 v9/v8（仅默认映射名时尝试）。

| 段 | struct | 大小 | 段内偏移 |
|---|---|---|---|
| HEADER | `<IHHI8i128s` | 172 | 0 |
| SNAPSHOT | `<17i` | 68 | 172 |
| HARVESTER ×64 | `<I24siiiffiii` | 60 | 240 |
| ORE_CELL ×128 | `<iii` | 12 | 4080 |
| LANDMARK ×128 | `<I24s48s8i` | 108 | 5616 |
| ALERT ×64 | `<IiiI24s48s5i` | 108 | 19440 |
| ENTITY ×32768 | `<I24s48s6if7i` | 132 | 26352 |
| COMMAND | `<40sIiiiiIii288siii` | 372 | 4351728 |

- **HEADER 字段**：magic/protocol/header_size/shared_size、`telemetry_seq`(12)、`command_seq`(16)、`command_ack_seq`(20)、`control_seq`(24)、`control_ack_seq`(28)、`control_desired`(32)、`control_active`(36)、`last_status`(40)、`last_error[128]`(44)。
- **读**：seq 为奇数→写入中（2ms 重试，最多 20 次）；before==after 且偶数才解码；旁路段 10 次/1ms；耗尽抛 `native telemetry is busy`。
- **写**：写 COMMAND → `command_seq+1` → 轮询 `command_ack_seq` 相等（10ms×~100，默认超时 1.0s，无重试）。
- **旁路三段**：Economy v1 = 40 B（credits/电力/盈余）；Production v3 = 145,670 B（队列 64 + 侧栏 300 + 已拥有类型 4096）；Markers v1 = 364 B（3 个玩家标记）。
- **命令结构语义**：`request_id[40]`、`unit_id`、`action`、`target_mode`(0 无目标/1 格/2 对象/3 编组/4 生产/5 建筑放置/6 支援技能)、`x`/`y`、`target_object_id`、`flags`(1 队伍覆盖 / 2 路径点)、`type_count`、`type_blob[288]`(12×24B 类型名)、`matched/accepted/failed`。

## 4. 操作清单与数量（本仓库最关心的部分）

### 4.1 引擎动作码（21 种，唯一命令通道；shared_memory.py:84-106）

| id | 名称 | 目标模式 | 备注（插件侧） |
|---|---|---|---|
| 1 | mine | 格 | 收割机去矿格开采 |
| 2 | return | 无 | 回基地卸货（拒绝 target_cell） |
| 3 | retreat | 格 | 撤回指定格 |
| 4 | stop | 无 | 停任务并摘除攻击任务 |
| 5 | move | 格 | 支持 override_team / append_waypoint |
| 6 | attack | 对象 | 目标必须 visible |
| 7 | repair | 对象 | self/ally |
| 8 | capture | 对象 | enemy/neutral（含建筑） |
| 9 | enter | 对象 | 登运输载具（计划层 load 落到它） |
| 10 | repair_building | 无/对象 | 付费修理建筑 |
| 11 | guard | 无 | 原地警戒 |
| 12 | unload | 无 | 卸载乘客 |
| 13 | assign_group | 编组 | x=组号 0-9、y=replace |
| 14 | assign_group_batch | 编组 | flags=region、target_object_id=kind、type_blob=类型集（字段复用） |
| 15 | deploy | 无 | MCV 展开等；协议 ≥9 |
| 16 | explore | 无 | 可连排路径点；协议 ≥9 |
| 17 | produce | 生产 | x=quantity 1-50；需 Production 遥测 |
| 18 | auto_attack | 无 | 协议 ≥9 |
| 19 | hunt | 无 | 协议 ≥9 |
| 20 | place_building | 建筑放置 | x/y=格、target_object_id=升级宿主；协议 10 |
| 21 | support_power | 支援技能 | type_id + 目标格；协议 10 |

### 4.2 其它计数
- HTTP 端点 **11**：GET `/v1/health`、`/v1/state`；POST `/v1/entities/query`、`/v1/session/control`、`/v1/actions/harvester`、`/v1/actions/unit`、`/v1/actions/group`、`/v1/actions/production`、`/v1/actions/building-placement`、`/v1/actions/support-power`、`/v1/emergency-stop`。
- 状态码 **8**：1 accepted、-1 控制关闭、-2 网络/不支持模式、-3 单位无效、-4 目标格非法、-5 动作非法、-6 目标对象不可见、-7 该单位无法对该目标执行。
- 计划层动作名 **12**（order_plans.py:230-233）：move/attack/stop/guard/deploy/explore/produce/load/capture/repair/unload/wait（wait 无引擎命令；load 拆成多次 enter）。
- 选择器：`SELECTOR_KINDS` 4（all/infantry/vehicle/aircraft）、`SELECTOR_REGIONS` 5（all/left/right/top/bottom）；插件层 policy 白名单 5/3/15/2/4。
- 容量：实体 32768、采矿车 64、矿格 128、地标 128、警报 64、生产队列 64、侧栏 300、已拥有类型 4096、标记 3、类型选择器 12×24B。
- NEKO 工具 **55**；插件文件 9466 行 / 157 个 def；`@message` 1 个、`@lifecycle` 2 个。
- 落盘：`logs/world_model.jsonl`（事件驱动 + 8MiB 轮转）、`combat_experiments/support_powers/building_placement/runtime_startup.jsonl`、`%LOCALAPPDATA%/NekoMOCompanion/adaptive_learning.json`、`data/strategy_library.sqlite3`。

## 5. 实机实测（本会话探针，2026-10-14）

探针：`.local/tools/mo_bridge_probe.py` / `mo_bridge_probe2.py`（用插件自带的 `real_bridge.shared_memory` 打开映射，非提升进程；游戏由 `VOLKNET-MO-Launch` 计划任务拉起）。

| 观测 | 结果 |
|---|---|
| `health()` | `connected=True, native_protocol=10, power_telemetry=True, production_telemetry=True` |
| 快照 | `frame=1506, mode=campaign, network_game=false, paused=false`；地图 106×130；`house_id=3` |
| 实体 | `visible_entities=116`（enemy 56 / neutral 31 / self 29；building 53 / infantry 38 / vehicle 25）；单条样本字段全部解析成功（object_id/type_id/display_name/relation/kind/cell/mission_id/capability_flags…） |
| 经济/生产 | economy 8 字段齐全；`production.support_powers` 长度 3；队列/侧栏当前为空（菜单态无对局） |
| 控制 | `set_control(True)` → `control_active=True`（**非提升进程可写提升进程的映射**） |
| 命令邮箱 | `commandaction=move, unit_id=0` → **status=-3**；直接打包未知 action=99 → **-3**，`last_error="invalid player object"` → 证明 ack 握手与"状态码 + 128B 错误文本"回读链路真实可用 |

> 说明：-3 是因为 unit_id=0 不是有效玩家对象（原生先校验单位、后校验动作码），不能据此判断"未知动作码=InvalidAction"。

## 6. 发现的问题与风险

1. **Production 头 seq 偏移疑似笔误**：轮询读偏移 **8**（shared_memory.py:328/333），但 `<IHI7i` 布局把 seq 放在 **10**（magic 0-3 / proto 4-5 / **size 6-9** / seq 10）。Economy/Markers 的类型里 seq 恰好在 8，三处写法一致掩盖了差异 → 生产/侧栏/已拥有遥测可能长期"不可用"或读到拼接值，且**静默**。
2. **单命令邮箱**：无队列、无重试、无幂等键；`request_id` 被 `[:39]` 截断且可 ASCII 丢字符；超时（默认 1.0s）抛错后调用方需自建补偿。
3. **跨进程无互斥**：只有进程内 `threading.Lock`；两个桥进程并发写同一邮箱会互相覆盖 seq/ack。
4. **每拍全量拷贝 4.35 MB**（`state()` 里 `self._memory[:SHARED_SIZE]`），0.1s 轮询下开销可观。
5. **region 语义失真**：left/right/top/bottom 是按 x−y / x+y 投影排序后**对半切**，不是地理区域。
6. **陈旧判定名不符实**：`snapshot_age_ms` 是"距上次 seq 变化的时间"，不是帧龄；无 stale 标志与降级。
7. **旁路失败静默**：economy/marker 合并失败直接 return（无 reason），只有 production 会写 reason；帧差 30 帧门限硬编码。
8. **协议版本与端口**：插件配置 base_url=48971，而 server.py 默认 48970；未找到第二消费者或转发说明。
9. **游戏侧闭源**：桥在改版 Phobos 里，overlay 只给 DLL+PDB（无源码）→ 升级 Phobos/MO 需要重新反推或向作者索源。

## 7. 与我们自研栈对比

| 维度 | mo_companion | 我们（`native/yr_hook` + `RA_r_obs`/`RA_r_ctrl`） |
|---|---|---|
| 游戏侧 | 改版 Phobos（闭源，PDB 可见） | 我们自己的 Syringe 钩子 DLL（**源码在手**，可随时重编） |
| 读通道 | 4 条映射（主 + 经济 + 生产 + 标记），实体 32768，seqlock | 1 条 `RA_r_obs_*`（magic 'RArO'，v3/v4），实体 200、类型目录 512、逐房 8、含 rng 状态；seqlock；`ObsFilter` 可见性过滤 |
| 写通道 | 单邮箱 + seq/ack + 状态码 + 128B 错误文本（21 动作） | `RA_r_ctrl_*` 多槽邮箱（5 字段/条，`cmd_write/cmd_done/cmd_err`）+ 引擎暂停/步进（move/attack/stop/deploy/produce 等已通） |
| 遥测丰富度 | 生产队列/侧栏/支援技能/地标/警报/矿格/标记 + 能力位域 | 目前无生产/地标/警报/矿格/标记；实体少但含 z 与 rng |
| 授权门 | control_desired + 模式白名单 + 网络 opt-in + 急停闩 | 无（本机单机训练场景够用） |
| 上层 | 55 工具 + 世界模型 + 策略库（NEKO 生态） | 轻量 Python 工具（`tools/yr_*.py`）+ 文档化协议 |

**结论**：读取与注入的**机制我们已经有**，且比它更"可维护"（源码在手）；差距在**遥测覆盖面**与**命令状态反馈**。

## 8. 下一步

见 `docs/read-inject-bridge-plan.md`（协议草案 + 分阶段实施 + 从对方身上值得抄/必须避开的清单）。

## 9. 证据索引

- Python 侧：`mo_companion/real_bridge/shared_memory.py`（1063 行，字段/偏移/容量逐项见 §3）、`real_bridge/server.py`（12-21 状态码、39-259 端点）、`bridge_client.py`（14-102）、`plugin.py`（154-160、247-408、7701-7921、9154-9187）、`plugin.toml`（26-72）、`tests/`（协议契约与路径安全测试）。
- 游戏侧：`E:\Mental Omega\Phobos.dll`（UTF-16 字符串 @0xcf16c…、`CreateFileMappingW` @0xfd31c）、`MO端-覆盖进心灵终结根目录\Phobos.pdb`（66 个 `MOBridge::` 符号 + 枚举 + 源码路径）。
- 实测：`.local/tools/mo_bridge_probe.py`、`.local/tools/mo_bridge_probe2.py`（输出留档见本会话；可直接重跑复现）。
