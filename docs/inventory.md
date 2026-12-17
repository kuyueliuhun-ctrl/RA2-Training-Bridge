# 产物汇总清单（截至 2026-10-14）

本仓库在原有"原版改造 + MO 无窗口/多实例接入"基础上，本阶段新增了**速度可控、任务目标可读、触发器可扒、Ghidra 可反编译、动作可判定**五条能力线。

---

## 1. 工具（`tools/`）

| 文件 | 作用 | 状态 |
|---|---|---|
| `tools/mo_triggers.py` | **触发器扒取器**：地图 INI → 双语自然语言（条件/效果）+ 分类（胜利/失败/威胁/目标）+ 目标依赖图；支持单图 MD/JSON 与多图 CSV / 合并大 JSON | ✅ 实测 825 图 / 12000 触发器 |
| `tools/mix_reader.py` | **MIX 归档读取器**：索引自证解析（候选起点×字段序 + 成员互不重叠）、按名/按内容查找、导出（含 deflate 尝试） | ✅ 5 个包可用；3 个加密索引包待解 |
| `tools/ghidra_scripts/DumpFuncs.java` | **批量反编译脚本**：喂地址 → 输出调用者/被调用者 + 反编译 C 代码 | ✅ 已完成 |
| `tools/ghidra_scripts/DumpRtti.java` | **RTTI 普查脚本**：962 个类名串 → type_info → COL → vtable 全链扫描（结论：该 exe 结构性 RTTI 已剥离，vtable 链为 0） | 🆕 |
| `tools/ghidra_scripts/StrXref.java` | **按字符串找引用 + 反编译**：给定子串（如 `SW.FireIntoShroud`）→ 列出所有引用点与所在函数 + 反编译 | 🆕 |
| `tools/ghidra_scripts/FindDisp.java` | **按结构体位移找使用点**：给定偏移（如 `0x1e3`/`0x480`）→ 扫全程序指令操作数 → 定位字段读写点并反编译 | 🆕 |
| `tools/pause_latency.py` | **暂停/恢复往返延迟测量**：写控制块 → 轮询 `frames_ran`/`current_frame` 判定“真的停/动”，多轮输出 min/中位/max | 🆕 |
| `tools/yr_observe.py` | 读观测块 **obs v6**（含地形区：`--terrain` 摘要 / `--terrain-cell X Y` / `--terrain-box` ASCII 图 / `--terrain-kinds` 字典 / `--terrain-changes` 变化 / `--terrain-ppm` 分类图）（seqlock；类型目录带名称/属性；实体 19 字段含 relation/alive/controllable/visible/veterancy/passengers/cap_flags）；过滤 `--entities --relation --kind --house`、测速 `--fps N`；版本不符直接报错 | 更新 |
| `tools/ra_r_bridge.py` | **读写桥 Python 库（P4）**：`Bridge(instance)` → `state/entities/my_units/find_types/production/supers/terrain/terrain_cell/fps/pause/resume/step/cmd/move/attack/stop/deploy/produce/place/deploy_my_mcv`；5 行式上手，**不含 NEKO 壳** | 🆕 |
| `tools/yr_control.py` / `yr_cmd.py` / `yr_launch.py` / `yr_stop.py` | 观测块写入、命令投递、启动、停止；`yr_cmd.py` 已升级 **ctrl v3**（`status`/`slots`/`--req` 幂等/`--wait` + `latency_ms`，退出码 0 = 被接受） | 更新 |
| `tools/gen_patches.py` | 由补丁表生成 `patches.generated.h` | 既有 |
| `tools/capture_window.ps1` / `window_dump*.ps1` / `window_state.ps1` | 窗口截图与状态检查 | 既有 |
| `tools/win_debug_probe.py` | 窗口/绘制调试探针 | 既有 |

## 2. 原生补丁（`native/yr_hook/`）

| 文件 | 内容 |
|---|---|
| `yr_hook.cpp`（80 KB） | 注入 DLL 主体。功能键（`RA_r.ini` 的 `[Settings]`）：`Headless`、`HideUntilMatch`、`SkipRender`、`SkipLoadingScreen`、`MuteAll`、**`ForceGameSpeed`**、**`DumpScenario`**、`ObsFilter`、`Seed`、**`PauseEngineMode`**、**`PauseTest`** / `PauseTestHoldMs`、**`SwFireTest`** / `SwFireTestFrame`（超武运行时自测）、**`ObsMaxEntities`**（观测实体表上限 200..16384，默认 16384）、**`DumpTerrain`**（1 = 开局打印地形/覆盖物/地表物直方图，2 = 另打印逐格样本）、**`ObsTerrain`** / **`ObsTerrainPeriod`**（地形区开关 / 扫描周期，v6）、**`MatchDetect`**（局身份检测 1/0/2，默认 1） |
| `patches.generated.h` | 生成式补丁表（含 MO/原版双签名校验） |
| `build.ps1` | 构建脚本（`CL_EXIT=0` 即成功） |

本阶段在该 DLL 内新增的关键能力：

- **速度可传参**：每帧强制 `GameOptionsClass::GameSpeed`（绝对地址 **`0xA8EB60`**），日志给出 `GameSpeed was N -> forced M` 直证；
- **任务信息读取**：`ScenarioClass::Instance`（指针地址 **`0xA8B230`**）按偏移取 `FileName +0x125C`、`Brief +0x1438`、`Win/Lose +0x143C/+0x1440`、`GlobalVariables +0x1C88`、`LocalVariables +0x248A`、`EndOfGame +0x34AC`；
- **配置读取两处真 bug 修复**：模块目录绝对路径（不再被同名 `RA_r.ini` 串目录）、加载前先查文件存在性（`CCINIClass::LoadINIFile` 会创建空文件）；
- **引擎暂停可调用 + 自测**：`PauseGame(int 秒)` **0x684060** / `UnpauseGame()` **0x684180**（引用计数在 `ScenarioClass::Instance +0x62C`，主循环 0x55D360 据此跳帧；`0xA8B238` = `SessionClass::MPGameMode`，实测 =5）；新增 `PauseEngineMode` / `PauseTest`；`frames_ran` 改为按引擎暂停态门控（暂停期间不再虚涨，也覆盖脚本/影片/失焦暂停）。详见 [pause.md](pause.md)。

## 3. 脚本（`scripts/`，本阶段新增）

| 文件 | 作用 |
|---|---|
| `mo_campaign_speed.ps1` | MO 战役测速：停游戏→还原 `spawn.ini`→写 `RA_r.ini`→拉起→采样帧率→打印+抓日志→停游戏 |
| `mo_fps_run.ps1` | 遭遇战帧率测试（`GameSpeed` 字节级改 `spawn.ini`） |
| `mo_cluster_prepare.ps1` | 多实例硬链接克隆 |
| `mo_cluster_tasks.ps1` | 每实例免 UAC 计划任务（`-Register` 需一次提权） |
| `instance_deploy.ps1` | 实例部署（本阶段新增 `-ForceGameSpeed` / `-GameSpeed` 参数） |

## 4. 文档（`docs/`）

| 文件 | 内容 | 本阶段 |
|---|---|---|
| `game-speed.md` | 速度机制：地址表、读取点、战役钉档、实测曲线、环境注意事项 | 🆕 |
| `mission-objectives.md` | 任务目标定位：文件字段（`[Basic] Brief/Win/Lose`）+ 内存偏移表 + 触发器动作地址 + `SHEART` 实例 | 🆕 |
| `mission-triggers.md` | 触发器工具：语法实证、输出格式、参数语义分层、目标标记与依赖图、**引擎按"键"绑定的机制定案** | 🆕 |
| `mix-reader.md` | MIX 格式现状：自证算法、实测成功/失败包、`expandmo99` 攻坚记录与后续路径 | 🆕 |
| `mo-companion.md` | **NEKO mo_companion 桥核验报告**：三层架构（改版 Phobos 的 MOBridge ⇄ 命名共享内存 ⇄ Python/HTTP/NEKO）、协议 v10 字段表、**21 个引擎动作码 / 11 个 HTTP 端点 / 55 个工具**、实机探针结果、9 条缺陷与风险 | 🆕 |
| `mo-companion-operations.json` | 机读版：动作码表、端点表、状态码、容量、段布局、实测结论、风险清单 | 🆕 |
| `bridge-protocol.md` | **读写桥协议（双端共同真源）**：obs v5 字段级布局（头部/类型目录 2048/逐房/实体 16384×76B，共 1,343,908 B）、字段语义、seqlock 读算法、版本与兼容策略、ctrl v1 现状与 v2 契约、契约测试断言 | 🆕 |
| `terrain-channel.md` | **地形通道（P3）**：逐格地形/障碍读取实测证据（树=TerrainClass/沙袋=Overlay Wall/石块=Overlay IsARock + 完整类型表）、LandType 分布、通道设计（独立映射 + 类型表 + 静态格阵 + 变化环 + 动态 HP 表）、4 项未决 | 🆕 |
| `read-inject-bridge-plan.md` | **自研读取/注入桥方案**：与我们 @@yr_hook@@ 现状对比、协议 v1 草案（obs v5 + ctrl v2）、P0–P5 实施与验收、抄什么/避什么（P0/P1 ✅ 已完成） | 🆕 |
| `ghidra-workflow.md` | Ghidra 工作流：路径/命令/坑（工程目录不能以点号开头）、已有产出 | 🆕 |
| `pause.md` | 引擎暂停：地址与机制、4 个调用点、两种暂停对比、实测耗时（自测 + 训练侧往返 + CPU）与陷阱 | 🆕 |
| `actions.md` | **动作与非法判定地图**：三层动作（网络事件 47 / 单位任务 32 / UI 命令 45）、判定谓词地址与反编译摘录、限制与下一步 | 🆕 |
| `illegal-actions.md` | **非法操作清单**：引擎内已定位的 12 类判定（放置/建造/生产/捕获/迷雾目标/…）+ **MO 超武实值已导出（161 类型 / 95 FireIntoShroud / 96 Inhibitors / 58 干扰源对象）+ 层级定案（迷雾拦在光标层，调 `MapClass::IsLocationShrouded`）+ 运行时自测工具 `SwFireTest`** + 追加格式 | 🆕 |
| `action-catalog.json` | **机读目录**：三层动作全表 + 12 条非法条件 + 8 条 MO 超武开关（给程序/后续自动合并用） | 🆕 |
| `architecture.md` / `mental-omega.md` / `performance.md` / `roadmap.md` / `tooling.md` | 既有架构/MO 接入/性能/路线/工具总览 | ✏️ 局部更新 |

## 5. 数据产物（`E:\RA_r\.local\`，已 gitignore，可重建）

| 路径 | 内容 |
|---|---|
| `.local/triggers/csv/` | **825 个地图的触发器 CSV**（列：map, trigger_id, trigger_name, house, category, objective, objective_phase, objective_kind, unlocks, unlocked_by, conditions_zh/en, effects_zh/en） |
| `.local/triggers/all_triggers.json` | **合并大 JSON**（21.5 MB / 825 图 / 12000 触发器 / 1070 个目标，含 `objectives[]` 依赖字段） |
| `.local/triggers/md/` | 每图 Markdown 报告（含「目标流程」小节） |
| `.local/reports/mix97/` | 从 `expandmo97.mix` 导出的 5 张完整 MO 战役图 |
| `.local/ghidra_funcs*.txt` | 反编译输出（含触发器装载调用链证据） |
| `.local/ghidra_rtti.txt` | RTTI 普查结果（962 类名，类名→type_info→COL→vtable 全链为 0：结构性 RTTI 被剥离） |
| `.local/ghidra_actions.txt` / `ghidra_legality.txt` / `ghidra_place.txt` / `ghidra_event.txt` | 动作层反编译证据：命令初始化 0x52CAD8、`CanBuild` 0x4F7870、`CanCapture` 0x471C90、放置 0x716150、事件填充器 0x4C6650/0x4C66C0/0x4C6970 |
| `.local/mo_sw/sw_restrictions.json` | **MO 超武限制实值**：161 类型 / 154 受限段（95 `FireIntoShroud`、96 `Inhibitors`、20 `Designators`…）/ 58 个带 `InhibitorRange`、`DesignatorRange` 的对象 |
| `.local/ares_strxref.txt` / `ares_gate.txt` / `ares_shroudtest.txt` / `ares_exports.txt` | Ares.dll 反编译证据：`SWTypeExt::LoadFromINI` 0x10033370、迷雾闸 0x10033EB0、跳板 0x10026980→`MapClass::IsLocationShrouded`、1377 条导出名 |
| `.local/ghidra_shroud.txt` / `.local/ghidra_sw_api.txt` | 引擎侧：`MapClass::IsLocationShrouded` 0x586360、`CellClass::IsShrouded` 0x487950、`SuperClass::ClickFire/Launch/CanFire/Grant` |
| `.local/evidence/swfire_*.log` / `swfire_mo_final.log` | 运行时自测日志（原版 inst09 / MO 活目录；final = 已验证的 62/62 结果）；`RA_r.ini.bak` = MO 配置备份 |
| `.local/tools/mo_bridge_probe.py` / `mo_bridge_probe2.py` | mo_companion 桥实机探针（用对方 `real_bridge.shared_memory` 打开映射，读遥测 + 验控制/命令邮箱；非提升进程即可跑） |
| `.local/ares_inhib.txt` | `Ares+0x6D900`（干扰判定）+ `Ares+0x6CD50`（动作处理器调用点）反编译证据 |
| `ghidra_proj/` | Ghidra 分析工程（program `RA_r:/gamemd.exe`，已 gitignore） |

## 6. 关键地址表（可复用）

| 对象 | 地址 |
|---|---|
| 主循环速度字段 `GameOptionsClass::Instance.GameSpeed` | `0xA8EB60` |
| 配置来源 `SessionClass::Instance.Config.GameSpeed` | `0xA8B268` |
| `ScenarioClass::Instance`（指针的地址） | `0xA8B230` |
| 触发器装载器 `TriggerTypeClass::LoadFromINIList` | `0x7275D0` |
| `TriggerTypeClass::FindByNameOrID` | `0x727120` |
| `TEventClass::LoadFromINI` | `0x71F4E0` |
| `TActionClass::LoadFromINI`（参数读取/模式 switch） | `0x6DD5B0` |
| `TActionClass::Execute` | `0x6DD8B0` |
| 段名表（Triggers/Actions/Events） | `0x7F58C8` → `0x844A3C`/`0x844A34`/`0x844A2C` |
| 触发器全局数组 `TriggerClass::Array` / `TriggerTypeClass::Array` | `0xA8EAE8` / `0x8B4178` |
| `TEventClass::Array` / `TActionClass::Array` | `0xB0F1A0` / `0xB0E658` |
| **网络事件名表**（47 条，`Adding event: %s` 用） | `0x82091C` |
| **任务名表**（32 条，`MissionControlClass::Names()`） | `0x816CAC` |
| `MissionControlClass::Array` / `Find` / `FindName` | `0xA8E3A8` / `0x5B3910` / `0x5B3740` |
| 事件填充 `FillEvent_Noopt` / `_SellCell` / `_ProduceAbandonSuspend` | `0x4C66C0` / `0x4C6650` / `0x4C6970` |
| `HouseClass::CanBuild`（三态 1/0/-1） | `0x4F7870` |
| `HouseClass::Begin_Production`（4 条拒绝日志） | `0x4FA350` |
| `BuildingTypeClass::CanPlaceHere` → 放置核心 | `0x464AC0` → `0x716150` |
| `CaptureManagerClass::CanCapture` | `0x471C90` |
| UI 命令名/CSF 键表 | `0x827234`–`0x8278A0` |
| `SuperClass::CanFire` / `ClickFire` / `Launch`（超武） | `0x6CC360` / `0x6CB920` / `0x6CC390` |
| `CellClass::CanThisExistHere`（地基格判定） | `0x47C620` |
| `CellClass::IsShrouded` / `MapClass::IsLocationShrouded`（迷雾） | `0x487950` / `0x586360` |
| `CaptureManagerClass::CannotControlAnyMore` | `0x4722A0` |
| 地图格子指针数组（索引 = y*0x200+x；迷雾位 = cell+0x12C & 8） | `*(void***)0x87F924` |
| `SuperClass::ShowTimers`（静态向量对象；Items=+4、Count=+0x10） | `0xA83D50` |
| 本玩家超武清单 `HouseClass::Supers` | `HouseClass+0x254` |
| Ares：`SWTypeExt::LoadFromINI` / 迷雾闸 / `GetAction` 两处调用者 / `IsLocationShrouded` 跳板 / `SWTypeExt` 哈希表 | `+0x33370` / `+0x33EB0` / `+0x35A40`·`+0x34D00` / `+0x26980` / `+0xC1C54` |

（VA = 文件偏移 + `0x400000`；原版与 MO 的 `.text/.rdata/.data` 逐字节相同，地址通用。）

## 7. 已验证的结论

- **无窗口 / 无声的彻底版（2026-10-17）**：窗口与音频都改成**导入表（IAT）补丁**，在游戏入口点（`0x7CD810`）就装好 —— 窗口在**创建那一刻**就被摘掉 `WS_VISIBLE`（`CreateWindowExA`/`ShowWindow`/`SetWindowPos`/`SetWindowLongA` 四个 thunk），不再出现"先显示再被藏起来"的闪窗；声音掐三层：Bink 视频音轨不接、`DirectSoundCreate` 回 `DSERR_NODRIVER`（引擎按无音频设备运行）、引擎两个总开关在安装点置 0。配置 `NoWindow`/`NoSound`（缺省跟随 `Headless`）。**踩坑记录**：Syringe 是以"调试宿主"方式跑游戏的，`GetModuleHandleA(nullptr)` 拿到的是 **Syringe.exe**（实测 `impRVA=0xC326C`、无 binkw32/dsound），必须显式 `GetModuleHandleA("gamemd.exe")`；另外 `ThemeClass::ScoresPresen`（`0xA8EC74`）所在页在引擎自身初始化前**尚未提交**，在 handshake 阶段写它会 AV 把游戏打死（`syringe.log` 停在 `Handshake: Calling`），所以写入前一律 `VirtualQuery` 判可写、不可写就延后到安装点。证据与实测见 `architecture.md`「启动阶段」。
- **建筑放置查询（obs v8 / ctrl opcode 7，2026-10-17）**：把引擎自己的 `BuildingTypeClass::CanPlaceHere`（`0x464AC0`，与 `place` 同源）逐格问一遍，摊成 1 B/格掩码。实测：Barrel 70×73 = 5110 格全扫 0–15 ms；水中 0 格可放、地形标为占位（建筑/载具）的格 0/186 可放；三种建筑掩码互不相同（785 / 622 / 390）；判定**不看视野**（390 个可放格全在未点亮格上）。MO `SHEART.MAP` 106×130 = 13,780 格 62 ms、`Power Plant` 290 格；MO 上非提升会话也能下发（26.9 ms）。详见 bridge-protocol §2.9。

- **建造可用性段 canbuild（obs v9 / ctrl v4 / opcode 8，2026-10-18 实测）**：新增 `build_mask[2048]` + `build_reason[2048]`（独立 `build_seq`，偏移 2,850,348），逐类型调用引擎自己的 `HouseClass::CanBuild`（VA **0x4F7870**，`__thiscall` + 3 栈参数 `ret 0xC`，capstone 撤销确认三个返回族 1/0/-1）给出**三态**：可造/不可造/未知。原因码是**独立探针**（只查上限的 `CanBuild` + `FindFactory` + `Balance<GetCost()`），未细分的「前置/科技」进兜底桶，与引擎三态并列上报不隐藏。实测（inst12，573 类型）：无建造厂时 `GAPOWR → cannot + no_producer_building`、超武 `NukeSpecial → unknown + no_type_object`、不存在的类型 → `-21`；部署 MCV 后再问**同一类型变 `can`**（查询是活的）；全表 573 类型 **15 ms** 扫完（can 1 / cannot 560 / unknown 12）；AI 房 can 22。详见 bridge-protocol §2.10。
- **停更状态 + 存活旁路（obs v9 / 存活段 v1，2026-10-18 实测）**：主段内加 6×long「停更镜像」（偏移 2,854,508，写在主 seqlock 之外）＋**独立 72 B 存活段** `Local\RA_r_live_<hash>`（magic `0x4C724152`，每帧写、暂停/载入/退出路径都写）。`reason` 0 推进中 / 1 未进局 / 2 载入中 / 3 暂停 / 4 正在退出 / 5 主段被 `Obs=0` 关闭 / 6 引擎未就绪 / 7 写侧异常 / 8 对局结束；`DllMain(DETACH)` 写最后一条 `reason=4`。实测：暂停时主段帧号**冻结**而心跳继续涨（224781→225111，`reason=paused`）；`Obs=0` 实例主段不存在（`obs_ok=0 main_tick=0`）但存活段照常（1 s 涨 8536、`frame=89635 in_match=1`）⇒ 主段失效仍能判断游戏在推进；读侧 `verdict` 分 `running/write_side_ok/stalled/gone`（`gone` = pid 不存在）。详见 bridge-protocol §2.11。
- **类型目录 R6 补全（obs v9，2026-10-18 实测）**：每项 48 → **120 B**，新增 `ini_id`（INI 枚举下标）/`name_len`（≥64 = 被截断，自证）/`ini_name[24]`（INI 段名，如 `GAPOWR`）。**为什么必须**：原版 573 条里 **12 个显示名重复**（`Light`/`Telephone Pole`/`Army Tent`/`ZZZ Building` 各 ×4、`Civilian` ×3），显示名 hash 必然冲突（实测 12 个冲突哈希）⇒ 训练侧唯一指代必须 `hash + ini_id`，名字只给人读。回执侧同步加了 `type_ini_id`/`type_ini_name`（ctrl v4），可对账「引擎拿到的类型是不是我以为的那个」。
- **拒绝归属 fault / pre_state（ctrl v4，需求 R4，2026-10-18 实测）**：每槽加 `fault`（0 无 / 1 请求侧模型选错 / 2 引擎侧状态不满足 / 3 桥或配置 / 4 训练侧没算准=前置谓词说能但引擎拒绝）+ `pre_state`（1/0/-1/9 未问/-9 不做前置）+ `pre_reason`（与 canbuild 原因码同表）+ trailer `last_fault`。实测：不存在类型 `-21→fault=1`、mission 下标越界 `-32→fault=1`、不存在实体 `-3→fault=1`、无待放建筑 `-26→fault=2`。**诚实限制**：`fault=4` 规则已实现但**本轮没拿到真实触发样本**（要「前置说能、引擎说不能」的时序窗口）。详见 bridge-protocol §6.4。
- **外部 produce 危险（2026-10-18 实测，待办 P3b-2 升级）**：ctrl `produce` 走到「工厂建起来 + 排产启动」后，引擎约 1 帧后弹 `Yuri's Revenge has encountered an internal error` 并崩进程；日志固定序列 `produce: house 0 -> …` → `factories: array=1 plants_total=0` → `array=0` → 对话框。**4 次实验 3 次崩、1 次存活数分钟**，未找到稳定触发条件；根因指向前者声明过的空 `FactoryPlants`（原版侧栏记账未补）。**训练侧暂时不要用 produce**。另：曾以为「produce 前的 CanBuild 前置查询」是原因并据此加了 `ProducePrecheck` 开关，第 4 次实验**推翻了该结论**（关掉照样崩），该键现仅作省查询用、缺省 0。详见 bridge-protocol §2.7。
- **21 个动作落地映射（R3，2026-10-18）**：✅ 实测 7（stop/move/attack/deploy/guard/hunt/retreat）、🟡 通道就绪未实测 8（mine/return/repair/capture/enter/unload/repair_building/place_building）、⚠️ 危险 1（produce）、❌ 未实现 5（assign_group/assign_group_batch/support_power + 明确由 move/attack 承载的 explore/auto_attack）。逐条问题见 `docs/action-mapping.md`。

- **速度**：战役默认钉在 2 档；强制 0 档 → 196.5 帧/秒，强制 6 档 → 10.4 帧/秒（×18.9）；遭遇战 `GameSpeed=0` 下关绘制 1294.7 帧/秒。
- **触发器语法**：动作 = 种类 + 6 参数 + 1 尾标记（8 字段，1511 条 100% 正好用完）；事件 = 种类 + 2 参数（3 字段）。
- **关联机制**：引擎按键逐个装载触发器并就地读其 `[Events]`/`[Actions]`；无同名键的记录是编辑器死数据（游戏不读）。
- **目标模型**：1070 个目标 / 476 个带解锁边 / 64 个纯文字叙事标记；叙事型目标的完成由**其他**触发器的 `EVA_ObjectiveComplete` 等宣布。
- **MO 超武非法**（2026-10-14 实测）：`SW.FireIntoShroud=no` 的拒绝发生在**光标/Action 层**——Ares 闸 `+0x33EB0` 调 `MapClass::IsLocationShrouded`(0x586360)，有雾格返回 Action **0x7F（拒）**、可见格 **0x7E（准）**；MO 活目录实测 135 个类型里 62 个有差异、62/62 同向。干扰判定（`SW.Inhibitors`）在同一条光标链的动作处理器里（`Ares+0x6D900`，查 `ext+0x480`），不在 `ClickFire`/`Launch`。
- **观测通道 obs v5**（2026-10-15 实测）：类型目录 512→**2048 且内联名称/视距/弹药/载员/属性位**（实测 `type_count=561`，旧版会被截断到 512）；实体表上限**硬上限 200 → 可配 4096（编译期 16384）**，只写实际数量那部分（`ObsMaxEntities=200` → `entity_count=200` 截断；4096 → 259 全量）；新增 `relation/alive/controllable/visible/veterancy_x100/passengers/max_passengers/cap_flags`，并修掉 `mission` 长期为 0 的占位；实体身份表从 O(n) 线性表换成 65536 桶哈希 + id 反向索引（4096 实体下不再 O(n²)）。帧率对照（Barrel.mmx + 100 单位，SkipRender）：cap=200 → 2698/2651 fps，cap=4096（259 实体）→ 2810/2775 fps ⇒ **多写 59 个实体未见退化**（差在噪声内）。
- **生产/支援技能 obs v7 + 库 P4**（2026-10-15 实测）：obs 段加 `prod[256]`（house/kind/类型显示名/进度/队列/完工待放）与 `supers[128]`（类型名/就绪/剩余充能/总充能），类型目录加超武类型（kind=5）；`sizeof(ObsBlock)=2440684`。实测：AI 房在造 `Allied Power Plant progress_x1000=759` ✓、超武 48 条解析 ✓；`tools/ra_r_bridge.py` 库 5 行式用法通过验收（连接/状态/过滤/地形/超武/fps 2755、pause→step(4)=4 帧 0.003 s→resume、`stop` 2.05 ms + 幂等回放）。**已知限制**：外部 ctrl 驱动的 `produce` 建起的工厂会被引擎清空（建筑未落地），待办 P3b-2；**按要求未做 NEKO 插件壳**。
- **地形通道 obs v6**（2026-10-15 实测）：obs 段内新增地形区（偏移 1,343,908，独立 `terr_seq`，`sizeof(ObsBlock)=2431452`）：逐格 LandType + 覆盖物下标 + 地表物下标 + 桥/遮蔽/占位位；类型字典各 256 项（hash/名称/flags/强度）——**沙袋=Overlay Wall(Sandbags,str=100)、石块=Overlay IsARock(Clear/Sand Rock)、树=TerrainClass(Tree,hp=200)、围墙/栅栏/瓦砾/箱子/矿石/木桥** 全部可分类；可破坏物 HP 稀疏表 + 变化环（抓到矿石蔓延）。**口径：不做人工语义判定，只编码类型身份与真属性，交给模型学**。实测 Death.mmx：124×132=16,368 格、地表物 360、石块 8、矿石 298、遮蔽 8,459 格；与独立探针（`DumpTerrain`）逐项吻合。另修 seqlock 极性（奇=写入中，双端一致）。
- **局身份检测 / MO 可用性修复**（2026-10-16 实测）：`in_match`/`match_id` 原先只在"我们自己的开局路径"里置位，MO 上开局走 `cncnet5.dll` 的 spawn shim（两处调用点补丁签名失配 `E8 08 57 73 6B`；归属证据见 `mental-omega.md` §3.1）⇒ 二者恒 0，**连带 ctrl 命令全被丢弃、生产/支援技能区不写**。现改为双源：引擎 `ScenarioClass::StartScenario`(0x683AB0) 入口**运行时**钩子（先校验 6 字节 `81 EC EC 00 00 00`，不匹配只记日志不写；Ares 站点在函数体内 0x683C70/0x683D05，不抢同一处）+ 帧边界「场景键」兜底（`Fnv1a(地图名)`⊕尺寸⊕房数；**`UniqueID` 局内会变，不能进键**）。原版实测单次 `match: begin #1 via scenario-start`、`match_id` 稳定、`stop` 1.6 ms accepted；**MO 实测** `match: StartScenario entered #1 (hook=1)` + `match: begin #1 ... scen=SHEART.MAP houses=14`、双端 `in_match=1`/`match_id=2133742637`。另：超武枚举改为**本机玩家优先**（MO 单房超武 ≥128 条会吃满上限）。
- **控制通道 ctrl v3**（2026-10-15 实测）：命令槽双视图（兼容视图偏移与旧版逐字节一致 + 扩展视图 128 B/槽），DLL 逐条回填 `status`/`error`/`done_frame`，`req` 幂等（最近 64 条记录，重复只回放不重跑，`idempotent_hits` 计数）。实测 7 条用例：stop/move → `1 accepted`（2.1 / 1.4 ms），opcode=99 → `-5 action is invalid`，unit=99999999 → `-3 invalid executor entity`，target=99999999 → `-6 target object not found or not visible`，同 req 第二次 → 回放且 `done_frame` 与第一次相同（未重复执行）。全部往返 **< 2.2 ms**（验收线 10 ms）。
- **NEKO mo_companion 桥**（2026-10-14 实机核验）：读取=游戏侧改版 Phobos 里的 `MOBridge` 写 4 条命名共享内存（主 v10 / 经济 v1 / 生产 v3 / 标记 v1），Python 用 `mmap` 解析；注入=改版 Phobos 里的一个编译单元（**不是** RPM/注入），全链 **ctypes 0 命中**。引擎侧动作码 **21**、状态码 **8**、NEKO 工具 **55**。本机实测：`connected=True protocol=10`、菜单态可见实体 116、非提升进程 `set_control(True)` 生效、命令邮箱回 `-3` + `invalid player object`。
- **`expandmo99.mix`**：索引被混淆（8/12/16 字节 × 6 种字段序 + 铺满评分 + 尾部索引 + 内容锚定全部排除），内容可明文扫描但成员边界未知。

## 8. 已知缺口 / 下一步候选

- **格外与非矩形有效区**（2026-10-17 发现，未解决）：`MapClass::GetCellIndex = (Y<<9)+X`（512 宽线性索引），`TryGetCellAt` 只校验常数上界 `0x40000`，因此**声明地图区之外**的格也可能读到非空 `CellClass*`（我们在 `move` 里用它做合法性检查：格 (70,73) 与 (90,90) 被判"存在"，而 (100,120) 判空）。目前 terrain 区与 place 掩码都只覆盖 `MapRect`（声明地图区）——**不**把图外格纳入，`can_place` 对图外格一律 `None`。2026-10-19 的 obs v11 已把 `MapCoordBounds` 暴露为 `map_min_x..map_bounds_valid`（R9），并配 `canmove`(25) 逐格确认；`place` 掩码也已改按 `MapCoordBounds` 扫描（125×125 图 = 15,625 格，实测 ok=5934），terrain/ore 仍按 `MapRect`。
- **spawn 生成的位置可能落在地图声明区之外**（同上）：`Barrel.mmx` 声明的 `Size=0,0,70,73`，但其 `[Waypoints] 0` 解码是 (74,118)，本机单位被生成在 (74..106,118..122) ⇒ 实体表里出现"格坐标在地图外"的单位（`obs` 的 x/y 是世界坐标，除以 256 得格坐标，口径已由受控实验核对）。这会让"按实体位置查地形/放置掩码"回 `None`。待查：是我们 spawn 流程取起始点的路径问题，还是该测试地图自身 waypoint 越界。

1. 叙事型目标的"宣布方 ↔ 目标"对应（把 `EVA_ObjectiveComplete`/`mission:obj*` 的触发器挂到对应目标上）→ 阶段奖励闭环；
2. `expandmo99.mix` 加密索引（含 `ra2md.mix`/`ra2.mix`/`langmd.mix`/`thememo.mix`）→ 走 Ghidra 锚定 MIX 读取器；
3. 运行时"哪条触发器已触发"接入观测通道（`TriggerClass::Array` + `OccuredEvents` 位图）；
4. 触发器参数角色的精修（用已反编译的参数模式 switch + `GetMode` 表）；
5. **虚表恢复**（该 exe 结构性 RTTI 已剥离）：`.rdata` 扫连续代码指针数组 + `构造函数写 vtable` 的交叉引用聚类 → 解锁 32 个 `Mission_*` / `ClickedEvent` / `ClickedMission` 的逐个反编译；
6. `MEGAMISSION`(0x4) 的执行/校验入口（层 A → 层 B 的落点）；
7. **MO 超武非法**：✅ 已闭环——实值导出（161 类型 / 95 `FireIntoShroud` / 96 `Inhibitors` / 58 干扰源对象）+ 迷雾闸运行时实测（`tested=135` / `differ=62` / `blockedPairs=62`：雾格 0x7F 拒、明格 0x7E 准）+ 干扰判定点定位（`Ares+0x6D900`，查 `ext+0x480`）。**剩余（超出 4 步）**：带干扰建筑的实局复跑、`ClickFire` 实测（需已充能超武 + 进对局）；
8. 虚函数（`ObjectClass::CanBeSold/CanBeRepaired`、`TechnoClass::CanDeploySlashUnload`、手动开火主闸）逐个定位。
9. **自研桥**（见 `read-inject-bridge-plan.md`）：**P0 ✅**（协议真源 `docs/bridge-protocol.md`，含契约断言，实测 `SIZE=1343908` 与游戏侧 `sizeof` 一致）、**P1 ✅**（obs v5：类型 2048+名称/属性、实体上限可配、8 个新实体字段、哈希身份表、`tools/yr_observe.py` 重写、实测无帧率退化）；**P2 ✅**（ctrl v3：双视图命令槽 + 逐条 status/error/done_frame + `req` 幂等）；**P3a ✅**（obs v6 地形通道）；**P3b ✅**（obs v7 生产/支援技能，AI 原生生产读数已验）；**P4 ✅**（`tools/ra_r_bridge.py`，不做 NEKO 壳）；**剩余**：P3b-2（外部驱动生产的侧栏记账）、`group`（编组号）偏移反推、P5 授权门与审计；门与审计。**MO 可用性修复 ✅（2026-10-16）**：局身份检测脱离"自研开局路径"，MO 上 `in_match`/`match_id` 与命令通道恢复（`bridge-protocol.md` §2.8）。
