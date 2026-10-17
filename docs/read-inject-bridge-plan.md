# 自研「读取 + 注入」桥：设计草案与实施计划

> 背景：`docs/mo-companion.md` 核验了 NEKO 那套三层的实现（改版 Phobos ⇄ 命名共享内存 ⇄ Python/HTTP/NEKO 插件）。
> 本文件回答："我们要不要自研、自研成什么样、怎么落地"。

## 0. 一句话结论

**机制我们已经有，且比它更可维护**（游戏侧是我们自己的 Syringe 钩子 `native/yr_hook`，源码在手）；
差距只在**遥测覆盖面**与**命令反馈（状态码/错误文本）**。所以路线不是"重写一套"，而是**扩充我们已有的两条通道 + 补协议文档与 Python 桥**。
目标形态：`yr_hook（游戏侧，源码在手）⇄ 命名共享内存（本仓库定义的协议）⇄ `tools/yr_*` / 可选 NEKO 插件（薄封装）。

## 1. 现状盘点（我们已有什么）

| 已有 | 位置 | 能力 |
|---|---|---|
| 读通道 | `Local\RA_r_obs_<hash>`（magic `'RArO'` 0x4F724152，v3/v4） | seqlock；frame/match/seed/in_match/player/经济/四类单位计数/rng 状态；类型目录 512；逐房 8；实体 200（id/whatami/type_index/house/x,y,z/health/mission/is_building/target_id）；`ObsFilter` 只给"本机玩家可见"信息 |
| 写通道 | `Local\RA_r_ctrl_<hash>` | 多槽命令邮箱（`cmd_write/cmd_done/cmd_err`）+ 5 字段命令（move/attack/stop/deploy/produce…）；引擎真暂停/步进（0x684060/0x684180） |
| 注入 | `native/yr_hook` + SyringeEx | 补丁/钩子/观测/控制/多开；MO 与非 MO 构建都放行（签名校验） |
| 工具 | `tools/yr_observe.py`、`yr_control.py`、`yr_cmd.py`、`yr_launch.py`、`yr_stop.py` | 读写/下发/起停 |
| 文档 | `docs/actions.md`（3 层动作）、`docs/illegal-actions.md`（合法性判定）、`docs/action-catalog.json` | 引擎侧动作与判定已建档 |

**缺口**：无生产队列/侧栏/支援技能/地标/警报/矿格/标记遥测；实体上限 200 且无 visibility/alive/controllable 位；命令无"逐条状态码 + 错误文本"；无协议版本协商与授权门；桥没有独立 Python 库与（可选的）NEKO 插件壳。

## 2. 设计（协议 v1 草案）

### 2.1 分层
```
[游戏侧] yr_hook.dll        读引擎对象 → 写遥测段；轮询命令段 → 执行 → 写状态
[传输层] Windows 命名共享内存  Local\RA_r_obs_<tag> / RA_r_ctrl_<tag>（同 tag = 同实例目录哈希）
[宿主层] Python 库 ra_r_bridge.py（打开/解析/下发，无第三方依赖）
[上层]   tools/yr_*.py（脚本） / 可选 NEKO 插件壳（薄封装，暴露工具即可）
```

### 2.2 遥测段（obs v5，向后兼容 v3/v4：版本号在 header，Python 按版本解析）
- header：`magic 'RArO'`、`version`、`size`、`seq`（seqlock 奇偶）、`frame`、`match_id`、`in_match`、`player_index`、`filter`。
- snapshot：经济/电力/四类计数/`defeated`/可见实体数。
- 逐房（16）：index/is_human/money/power_output/power_drain/units/buildings/infantry/aircraft/defeated。
- 实体（目标 4096）：`id`、`type_hash`、`house`、`relation`(self/ally/enemy/neutral)、`kind`、`alive`、`controllable`、`visible`、`health_ratio`、`x,y,z`、`mission`、`target_id`、`group`、`capability_flags`（工程师/运输/可展开/已展开/弹药/升级槽，位域照抄他们的思路）。
- 类型目录（2048）：`hash/kind/name[24]`（名字直接给上层，省一层对照表）。
- 旁路（独立小段，各带自己的 magic/version/seq）：经济、生产（队列/侧栏/已拥有类型）、玩家标记。
- 写端约定：只有游戏在帧边界写；`seq` 加 1 表示"开始写"（奇数），完成再 +1（偶数）。

### 2.3 命令段（ctrl v2）
- 邮箱：**N 槽环形**（建议 16 槽），每槽 `{seq, opcode, target_kind, a, b, c, type_id[24], flags}`。
- 回执：每槽回写 `status`（0 未处理 / 1 接受 / 负值错误码）+ `error_text[64]` + `done_frame`；同时维护全局 `cmd_done`/`cmd_err` 计数（兼容现有工具）。
- 错误码（建议沿用他们的分层语义，便于对照）：`1` 接受、`-1` 控制未开、`-2` 模式不允许、`-3` 单位无效、`-4` 目标格非法、`-5` 动作非法、`-6` 目标不可见、`-7` 单位无法执行。
- 幂等：发送方带 `request_id`（8 字节 hash），重复投递同 id 只执行一次（避免超时重发导致的双发）。
- 授权门（P3 及以后）：`control_desired/control_active`、模式白名单、网络局 opt-in、急停闩 —— 训练场景默认可关。

### 2.4 动作码（与现有 OPCODES 合并；先做已有 + 高频）
mine / return / retreat / stop / move / attack / repair / capture / enter / repair_building / guard / unload /
assign_group / assign_group_batch / deploy / explore / produce / auto_attack / hunt / place_building / support_power。
（缺哪个补哪个：引擎侧我们已有 `HouseClass::CanBuild` 0x4F7870、放置核心 0x716150、`SuperClass::ClickFire` 0x6CB920 等地址与判定，见 `docs/illegal-actions.md`。）

## 3. 实施阶段

| 阶段 | 交付 | 验收 |
|---|---|---|
| P0 | ✅ **已完成**：`docs/bridge-protocol.md`（obs v5 字段级布局 + 语义 + 版本策略 + ctrl v1/v2 契约 + 契约断言） | 断言通过：`SIZE=1343908`、`MAGIC=0x4F724152`、`VERSION=5`、类型 2048 / 实体 16384 / 实体字段 19 |
| P1 | ✅ **已完成**：obs v5（类型目录 2048 + 名称/视距/弹药/载员/属性位；实体 8 个新字段；`ObsMaxEntities` 可配；身份表换哈希） | 实测见下文「P1 实测」 |
| P2 | ✅ **已完成**（做成 ctrl **v3**：兼容视图 + 扩展视图 + 逐条 status/error/done_frame + 幂等 req） | 实测往返 1.0–2.1 ms（< 10 ms ✓）；同 req 第二次不重复执行（done_frame 相同，idempotent_hits +1） |
| P3a | ✅ **已完成**：地形通道（obs **v6** 地形区：逐格 LandType/覆盖物/地表物 + 类型字典（hash/名称/flags/强度）+ 可破坏物 HP + 变化环）；**口径 = 只编码类型身份与真属性，不做「可碾/挡路」人工判定，交给模型学** | 实测 Death.mmx：124×132=16,368 格、地表物 360（Tree 354 + Tiberium Tree 6）、石块 8、矿石 298、遮蔽 8,459 格；变化环抓到矿石蔓延（old=0x800000 → 含 tiberium overlay）；与独立探针（`DumpTerrain`）逐项吻合；`sizeof(ObsBlock)=2431452` 与读侧契约一致 |
| P3b | ✅ **已完成**（obs **v7**）：生产队列（house/kind/类型显示名/进度/队列/完工待放）+ 支援技能（house/类型名/就绪/剩余充能/总充能） | 实测：AI 房 house=1 造 Allied Power Plant `progress_x1000=759` ✓；超武 48 条（4 房×12）名称/充能解析 ✓；外部 ctrl `produce` 另有已知限制（见 bridge-protocol §2.7） |
| P3b-2 | （待办）外部驱动生产的侧栏记账补齐：让 ctrl `produce` 的产物真正落地 | 见 bridge-protocol §2.7 的实测证据 |
| P3c | ✅ **已完成**（obs **v8** / ctrl opcode 7）：建筑放置查询 `canplace` —— 逐格调用引擎自己的 `BuildingTypeClass::CanPlaceHere`（`0x464AC0`，与 `place` 同源），摊成 1 B/格掩码（`place_state` 1 扫描中 → 2 完成） | 原版 Barrel 70×73 = 5110 格全图 0–15 ms：水中 0 可放、占位格 0/186 可放、三种建筑掩码互异（785/622/390）；MO `SHEART.MAP` 106×130 = 62 ms、`Power Plant` 290 格；见 bridge-protocol §2.9 |
| P4 | ✅ **已完成**：`tools/ra_r_bridge.py`（读状态/实体/类型/生产/超武/地形，下命令，控时间，幂等），**按要求不做 NEKO 插件壳** | 实测：5 行式用法可读状态/命令回执（stop 2.05 ms）；pause→step(4) 实际 4 帧 0.003 s→resume；见 `docs/bridge-library.md` |
| P5 | 授权门（模式白名单/网络 opt-in/急停）+ 审计日志 | 误操作可回放、可急停 |

### P1 实测（2026-10-15，stock 实例 inst09，Headless + SkipRender，Seed 4242）

| 检查项 | 结果 |
|---|---|
| 版本/尺寸 | `version=5`、`layout_size=1343908`，与游戏侧日志 `layout v5, sizeof=1343908` 一致 |
| 类型目录 | `type_count=561`（旧版上限 512 → 不再截断），每项带 `name/sight/ammo/passengers/flags` |
| 实体新字段 | 实局样本 `relation=1 / alive=1 / controllable=1 / visible=1 / mission=5 / veterancy_x100=0 / cap_flags=2`（b1 可展开 = MCV）；`mission` 不再是 0 占位 |
| 关系过滤 | `--relation 1` → 11 条己方；民用单位 → `relation=4`；该局无敌方 → `relation=3` 为 0 |
| 实体上限 | `ObsMaxEntities=200` → `entity_count=200`（截断）；`=4096` → `entity_count=259`（Barrel.mmx + `UnitCount=100`） |
| 帧率 | cap=200：2698.8 / 2651.5 fps；cap=4096（多 59 实体）：2810.5 / 2775.0 fps ⇒ 差异在噪声内，**未见退化** |

## 4. 从对方身上值得抄 / 必须避开的

**值得抄**：seqlock 无锁读；"可见性过滤"作为显式开关（公平性）；能力位域（工程师/运输/可展开/弹药/升级槽）用一个 int 表达；状态码 + 128B 错误文本；版本化映射名 + header 四元组校验；控制授权门与急停闩；协议契约测试（`tests/test_protocol_contract.py` 这类"尺寸/版本/容量"的固定断言）。

**必须避开**：单邮箱无重试/无幂等；`request_id` 截断且可丢字符；跨进程只有进程内锁；每拍全量拷贝整段；区域选择用投影对半切冒充地理区域；旁路失败静默；陈旧度指标定义模糊（"距上次变化"当成帧龄）；字段复用（group_batch 借 target_object_id 传兵种）导致语义要靠 action 猜。

## 5. 复用与风险

- 复用：`native/yr_hook` 的结构体/写入口（`ObsBlock`/`EnsureObs`）、`tools/yr_*.py` 的 attach/读写模式、`native/yr_hook/build.ps1` 构建与 `scripts/instance_deploy.ps1` 部署。
- 风险：实体上限提高会放大每帧写量（4096×~64B ≈ 256KB/帧 ≈ 理论上限 15MB/s@60fps）→ 采用"类型目录 + 只写变化"或分段写；协议升级必须带版本号并同时改双端（用契约测试钉住）。
- 不做：不引入 HTTP/NEKO 依赖（宿主层可选）；不复制对方的闭源 Phobos；不改动非本仓库的第三方文件。
