# RA_r 读写桥协议（双端共同真源）

> 状态：**P0 已定稿 · P1 已实现并实测**（2026-10-15）。本文件是我们自己的「读取 + 注入」通道的字段级契约，
> 游戏侧实现 = `native/yr_hook/yr_hook.cpp`，读侧参考实现 = `tools/yr_observe.py`（Python 3，仅标准库）。
> 变更规则：**改布局必须同时改本文件 + 双端代码 + 契约测试**；旧布局不做兼容读取（版本不符直接报错，见 §5）。

## 1. 通道总览

| 通道 | 映射名 | 方向 | 状态 |
|---|---|---|---|
| 观测 obs | `Local\RA_r_obs_<tag>` | 游戏 → 外部 | **v5（本次）** |
| 控制 ctrl | `Local\RA_r_ctrl_<tag>` | 外部 → 游戏 | v1（多槽邮箱，见 §6，P2 升级为 v2） |

- `<tag>` = `Fnv1a(实例目录绝对路径，大写转小写、/ 转 \)` 的 8 位十六进制（同一实例的 obs/ctrl 用同一个 tag）。
- 段内**只由游戏进程写**；外部只读（obs）或写"命令槽 + 序号"（ctrl）。seqlock 约定：`seq` 为奇数 = 正在写，偶数 = 稳定可读。
- 公平口径：`ObsFilter=1` 时只上报"本机玩家可见"的实体（未探明的敌方单位/建筑不出现），并在头部 `obs_filter=1` 自证。

## 2. obs v5 段布局（**权威**）

- `magic = 0x4F724152`（"RArO" 小端）；`version = 5`；`sizeof(ObsBlock) = 1343908` 字节。
- 全部字段 4 字节；字符串为定长 ASCII（含 NUL 填充）。段 = 结构体**原样**平铺，无对齐空洞（x86/4 字节对齐）。

### 2.1 头部（`HEADER`，96 B）

| 偏移 | 字段 | 含义 |
|---|---|---|
| 0 | magic (u32) | `0x4F724152` |
| 4 | version (u32) | `5` |
| 8 | seq | seqlock 序号（奇=写入中） |
| 12 | frame | 引擎帧号（`Unsorted::CurrentFrame` 0xA8ED84） |
| 16 | match_id | 局身份（本 DLL 分配；变化 = 换局，实体 id 全部重置） |
| 20 | seed | `Game::Seed` |
| 24 | in_match | 1 = 已进对局 |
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

### 2.2 类型目录 `types[2048]`（98,304 B，起始偏移 96；每项 48 B）

| 项内偏移 | 字段 | 含义 |
|---|---|---|
| 0 | hash | `Fnv1a(TypeClass::Name)`（与 `yr_catalog.txt` 对照） |
| 4 | kind | 1 建筑 / 2 载具 / 3 步兵 / 4 空军 |
| 8 | sight | 类型视距（格） |
| 12 | ammo | 类型弹药（0 = 不适用） |
| 16 | passengers | 类型载员位（0 = 不可载员） |
| 20 | flags | b0 工程师（步兵） b1 可展开（DeploysInto） b2 可载员 |
| 24 | name[24] | 类型 ID 原文（ASCII） |

目录在**每局开头写一次**（`match_id` 变化时），不再每帧写。

### 2.3 逐房 `obs_houses[8]`（起始偏移 96 + 2048×48 + 4 = 98,404；每项 40 B，前面 1 个 `obs_house_count`）

字段顺序：`index, is_human, money, power_output, power_drain, units, buildings, infantry, aircraft, defeated`。
`ObsFilter=1` 时，非本机玩家的 `money/power_*/units/…` 一律写 `-1`（未知），`defeated` 照写（公开信息）。

### 2.4 实体表 `entities[16384]`（起始偏移 98,404 + 8×40 = 98,724；每项 **76 B**）

| 项内偏移 | 字段 | 含义 |
|---|---|---|
| 0 | id | 局内稳定 id（本 DLL 分配，1 起递增；重开局重置） |
| 4 | whatami | AbstractType（0 Unit / 1 Infantry / 2 Building / 6 Aircraft …） |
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
| 72 | cap_flags | 位域：b0 工程师 b1 可展开 b2 可载员（与类型目录 flags 同义） |

**暂缺字段**：`group`（编组号 0-9）。本版 YRpp 未声明对应成员，需要先从引擎反推偏移（P2 未做，改列 **P3**）；
在此之前「编组」只能通过 ctrl 下发 `assign_group`，读侧拿不到当前编组。

**写入策略**：只写前 `entity_count` 条（不写整表）。每帧写量 ≈ `96 + 4 + 320 + entity_count×76` 字节
（200 实体 ≈ 16 KB/帧；4096 实体 ≈ 311 KB/帧）。实体上限由配置 `ObsMaxEntities` 决定（clamp 200..16384，默认 4096）。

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

**生产 `prod[256]`（24 B/项）**：`house, kind, type_hash, progress_x1000, queued, flags`
（kind 1 建筑 2 载具 3 步兵 4 飞行器；flags b0 完工待放 `IsSuspended`、b1 本机玩家）。
来源：逐房建筑上的 `BuildingClass::Factory` + 逐房 `Primary_For*` + **本 DLL 自建工厂登记表**（三源按指针去重）。

**支援技能 `supers[128]`（24 B/项）**：`house, type_hash, ready, charge_left, recharge_time, flags`
（flags b0 `IsPresent`、b1 `IsSuspended`、b2 `IsOneTime`、b3 `IsPowered`；
`charge_left` = `RechargeTimer.GetTimeLeft()` 剩余充能帧，`recharge_time` = `SuperWeaponTypeClass::RechargeTime`）。

头部：`prod_count / prod_cap / super_count / super_cap`（4×long）。超武类型名可从类型目录解析（目录里 kind=5 的条目 = 超武类型）。

**已知限制（诚实记账）**：ctrl `produce` 能成功建起 `FactoryClass` 且 `DemandProduction/Unsuspend` 返回成功（日志 `produce: house 0 -> ...`），
但引擎随后清掉该工厂的 `Object/QueuedObjects`（实测 `withFactory=0`，建筑未出现在地图上）⇒ **外部驱动生产还差原版侧栏那套记账**，列为待办；
**引擎原生生产（AI/正常侧栏流程）读数正常**：实测 AI 房 `house=1` 在造 `Allied Power Plant`，`progress_x1000=759` ✓。

## 3. 实体 id 语义

- id 由本 DLL 分配（`EntityIdFor(ptr)`：指针 → id 的开放寻址哈希，65536 桶；`EntityPtrFor(id)` 用 id 直接索引，O(1)）。
- **仅在本局内稳定**：`match_id` 变化即全部作废；跨进程/跨局不要持久化 id。
- 反查（控制指令用 id）：`EntityPtrFor` 只保证"本进程当前存活对象"；对象已销毁 → nullptr。

## 4. 配置键（`RA_r.ini` / `SPAWN.INI` 的 `[Settings]`）

| 键 | 默认 | 作用 |
|---|---|---|
| `ObsFilter` | 0 | 1 = 公平可见口径（只给本机玩家可见信息） |
| `ObsMaxEntities` | 4096 | 实体表写入上限（200..16384） |

## 5. 版本与兼容策略

- 布局版本写在头部 `version`。**读侧遇到非本版本直接报错**（`tools/yr_observe.py` 会打印期望/实际版本），不猜布局。
- 旧版历史：v3 = 全知版（实体 200、类型 512、无新字段）；v4 = 同布局 + 可见性过滤；v5 = 类型 2048 + 名称/属性、实体 16384 容量、8 个新实体字段；v6 = v5 + 地形区（§2.6）。**v7 = v6 + 生产队列/支援技能（§2.7）**，本文件即 v7。
- **seqlock 极性**（v6 修正）：``seq` / `terr_seq` 为**奇 = 写入中、偶 = 稳定**，每次写入单调 +2。旧版实现里主 seq 实际恒为偶（写入期间不置奇），读侧只能靠「两次读值相等」兜底；v6 起双端都按标准极性走。
- 段大小 = `sizeof(ObsBlock)`；读侧映射同样大小，若不匹配（旧 DLL）`MapViewOfFile` 会失败并明确报错。

## 6. 控制通道 ctrl（**v3 已实现**，2026-10-15；旧 v1/v2 布局作废）

映射 @@Local\RA_r_ctrl_<tag>@@，magic `0x43724152`（"RArC"），**version 3**，**sizeof(CtrlBlock) = 2432 B**。

### 6.1 布局

| 偏移 | 内容 |
|---|---|
| 0 | magic(u32) |
| 4 | version(u32) = 3 |
| 8 | paused / steps / framesRan / currentFrame / unused / matchId / seed / startFrame / inMatch（9×long） |
| 44 | cmd_write / cmd_done / cmd_err（3×long） |
| 56 | **兼容视图** `long legacy[16][5]` = `{seq, opcode, entity_id, p1, p2}` —— 偏移与历史 v1 完全一致，旧脚本（20 B 步长）继续可用 |
| 376 | **扩展视图** `CtrlSlot slots[16]`，每槽 128 B：10×long `(seq, opcode, entity_id, p1, p2, req_lo, req_hi, type_hash, status, done_frame)` + `type_id[24]` + `error[64]` |
| 2424 | last_status（最近一次 status） |
| 2428 | idempotent_hits（因幂等键重复而跳过执行的命令数） |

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
| -25 | factory allocation failed |
| -26 / -27 | no building awaiting placement / no valid cell near target |

### 6.4 幂等

扩展视图 `req_lo/req_hi` 非 0 时构成请求键：DLL 保留最近 **64** 条 `(req → status, frame)` 记录，重复投递同键**不重复执行**，只回放上次结果并令 `idempotent_hits` +1。（兼容视图客户端不设 req，行为与旧版一致。）

### 6.5 客户端

@@tools/yr_cmd.py@@（`status / slots / move / attack / stop / deploy / produce / place / raw`，选项 `--unit --target --cell --type --house --req --wait --opcode`）：
每次下发都可 `--wait` 轮询本槽 status 并打印 `latency_ms`；退出码 0 = 该命令被接受。

### 6.6 P2 实测（2026-10-15，stock inst09，Barrel.mmx + UnitCount=100）

| 用例 | status | 文本 | 往返 |
|---|---|---|---|
| stop（真实单位 id=141） | 1 | accepted | 2.106 ms |
| move（格 77,118） | 1 | accepted | 1.427 ms |
| raw opcode=99 | -5 | action is invalid | 1.572 ms |
| stop（unit=99999999） | -3 | invalid executor entity | 1.402 ms |
| attack（target=99999999） | -6 | target object not found or not visible | 1.082 ms |
| stop + 同 req 第二次 | 1（回放） | accepted，idempotent_hits 0→1 | 1.597 ms |

⇒ 全部往返 **< 2.2 ms**（验收线 10 ms）；同 req 第二次的 `done_frame` 与第一次相同（74895），证明**没有重复执行**。

### 6.7 其它

- 日志：`ctrl: shared memory ... ready (v3, sizeof=2432 ...)`。
- 兼容视图的存在是为了不打断已有脚本（`.local/tools/day3_*.py` 等按 20 B 步长读写）；新代码请用扩展视图。

## 7. 契约测试（改布局必须过）

```python
import struct, sys; sys.path.insert(0, "tools"); import yr_observe as y
assert y.MAGIC == 0x4F724152 and y.VERSION == 5
assert y.SIZE == 1343908                       # == 游戏侧 sizeof(ObsBlock)
assert y.MAX_TYPE == 2048 and y.MAX_ENT == 16384
assert len(y.ENT) == 19 and len(y.TYPE) == 6
```
（WARNING: 这条断言与 `yr_hook.log` 里的 `obs: shared memory ... (layout v5, sizeof=1343908 ...)` 必须一致。）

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
