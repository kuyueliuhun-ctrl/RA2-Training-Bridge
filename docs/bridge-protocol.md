# RA_r 读写桥协议（双端共同真源）

> 状态：**P0 已定稿 · P1 已实现并实测**（2026-10-15）。本文件是我们自己的「读取 + 注入」通道的字段级契约，
> 游戏侧实现 = `native/yr_hook/yr_hook.cpp`，读侧参考实现 = `tools/yr_observe.py`（Python 3，仅标准库）。
> 变更规则：**改布局必须同时改本文件 + 双端代码 + 契约测试**；旧布局不做兼容读取（版本不符直接报错，见 §5）。

## 1. 通道总览

| 通道 | 映射名 | 方向 | 状态 |
|---|---|---|---|
| 观测 obs | `Local\RA_r_obs_<tag>` | 游戏 → 外部 | **v8（现役）** |
| 控制 ctrl | `Local\RA_r_ctrl_<tag>` | 外部 → 游戏 | **v3（现役，见 §6）** |

- `<tag>` = `Fnv1a(实例目录绝对路径，大写转小写、/ 转 \)` 的 8 位十六进制（同一实例的 obs/ctrl 用同一个 tag）。
- 段内**只由游戏进程写**；外部只读（obs）或写"命令槽 + 序号"（ctrl）。seqlock 约定：`seq` 为奇数 = 正在写，偶数 = 稳定可读。
- 公平口径：`ObsFilter=1` 时只上报"本机玩家可见"的实体（未探明的敌方单位/建筑不出现），并在头部 `obs_filter=1` 自证。

## 2. obs v8 段布局（**权威**）

- `magic = 0x4F724152`（"RArO" 小端）；`version = 8`；`sizeof(ObsBlock) = 2702892` 字节（v6 起含地形区，v7 起含生产/支援技能，v8 起含建筑放置查询）。
- 全部字段 4 字节；字符串为定长 ASCII（含 NUL 填充）。段 = 结构体**原样**平铺，无对齐空洞（x86/4 字节对齐）。

### 2.1 头部（`HEADER`，96 B）

| 偏移 | 字段 | 含义 |
|---|---|---|
| 0 | magic (u32) | `0x4F724152` |
| 4 | version (u32) | `8` |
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

**原生判定**：`BuildingTypeClass::CanPlaceHere(CellStruct* cell, HouseClass* owner) const`，VA `0x464AC0`（`__thiscall` + 2 栈参数，`ret 8`）。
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
| +36 / +40 | place_width / place_height | 格阵尺寸（= `MapClass::Instance.MapRect`） |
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
1. 这是**引擎自己的**判定，不带我们的额外过滤。**判定不看视野/迷雾**：实测（a）390 个可放格**全部**落在此刻未点亮（`shrouded=1`）的格子上、（b）把单位开到某个可放格附近后重扫，该格仍判 1（`ok` 由 390 → 383 只因新位置自身/周边被占）；
2. 掩码只覆盖声明地图区 `MapRect`。实测存在**超出该区的非空格**（引擎 `GetCellIndex = (Y<<9)+X`，512 宽索引；`TryGetCellAt` 只查常数上界 0x40000），我们**不**把图外格纳入掩码，读 `can_place` 一律返回 `None`（待办记在 `inventory.md`）；
3. 扫描途中换图 → `place_state = -31`；扫描中再次发起查询 → 旧结果作废、按新类型重扫；
4. 判定是「当前这一帧的世界状态」：建筑/单位移动后要重扫（同 `req` 的重复投递只会回放旧回执，不会重扫——需要重扫请换 `req`）。
## 3. 实体 id 语义

- id 由本 DLL 分配（`EntityIdFor(ptr)`：指针 → id 的开放寻址哈希，65536 桶；`EntityPtrFor(id)` 用 id 直接索引，O(1)）。
- **仅在本局内稳定**：`match_id` 变化即全部作废；跨进程/跨局不要持久化 id。
- 反查（控制指令用 id）：`EntityPtrFor` 只保证"本进程当前存活对象"；对象已销毁 → nullptr。

## 4. 配置键（`RA_r.ini` / `SPAWN.INI` 的 `[Settings]`）

| 键 | 默认 | 作用 |
|---|---|---|
| `ObsFilter` | 0 | 1 = 公平可见口径（只给本机玩家可见信息） |
| `ObsMaxEntities` | 4096 | 实体表写入上限（200..16384） |
| `MatchDetect` | 1 | 局身份检测：1 = 开 / 0 = 关 / 2 = 另打诊断行（见 §2.8） |
| `PlaceScan` | 1 | 建筑放置查询开关：0 = 关（canplace 直接回 -29） |
| `PlaceScanPerFrame` | 8192 | 放置查询每帧评估格数（clamp 256..65536；越大越快、单帧越重） |

## 5. 版本与兼容策略

- 布局版本写在头部 `version`。**读侧遇到非本版本直接报错**（`tools/yr_observe.py` 会打印期望/实际版本），不猜布局。
- 旧版历史：v3 = 全知版（实体 200、类型 512、无新字段）；v4 = 同布局 + 可见性过滤；v5 = 类型 2048 + 名称/属性、实体 16384 容量、8 个新实体字段；v6 = v5 + 地形区（§2.6）；v7 = v6 + 生产队列/支援技能（§2.7）。**v8 = v7 + 建筑放置查询段（§2.9）**，本文件即 v8。
- **v7 之后的行为变更（不改布局）**：局身份检测改为「引擎 `StartScenario` 入口运行时钩子 + 帧边界场景键」双源（§2.8）——MO/Ares 开局路径下 `in_match`/`match_id` 不再是 0。**布局未变**，读侧无需改动。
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
