# Mental Omega（MO）版的接入

目标：让 `E:\Mental Omega` 这个 mod 版**无声音、无图形、多实例**地跑起来，并接到既有的免 UAC 拉起通道上。

## 0. 一句话现状（2026-10-13 夜）

- **单实例：已完全达成** —— 走你们既有的 `VOLKNET-MO-Launch` 计划任务，游戏进对局、**窗口全隐藏、全程静音、战场绘制已跳过**，我们的观测通道在非提升会话里也能读到。
- **多实例：机制已就绪，差一次提权注册** —— 计划任务默认 `MultipleInstances=IgnoreNew`（第二次启动会被丢弃），且 MO 的 `gamemd.exe`/`Syringe.exe` 带 `RUNASADMIN`（非提升启动会停在"无法启始，请重新安装。"，实测 `frame` 恒为 0）。所以多实例 = **每实例一个克隆目录 + 每实例一个任务**。

> **2026-10-21 更新**：当前构建为 233,984 B / hash `7D13404C…`（obs v14/ctrl v5）；v14 在 v13 部署字段基础上新增 `is_primary`（建筑主要建筑），并把 `deploy` 命令扩展到步兵（GI/Guardian GI 部署/收起）和建筑（切换主要建筑）；v12 的 `user_input_locked` / `can_operate` 继续有效。此前还修复了 `0x6A9812` cameo 回调误用 EAX 导致的侧栏崩溃，并把会被 Syringe 一并加载的 `yr_hook_prev.dll` / `yr_hook_backup_*.dll` 归档到 `_yr_hook_archive_20261021`。
> 运行日志已确认 `ctrl v5`、`obs layout v14`、`match: begin`，`Bridge` 读和 `stop` 写均可工作；无科技 `beginprod3("GACSPH")` 返回 `-24`。旧 DLL/配置/日志备份在 `_yr_hook_backup_20261019_080537`。
> MO 的 CopyProtect 两处签名失配与 spawn 调用点 FAIL 仍存在（前者是 MO 构建差异，后者是 cncnet5 抢开局，均为已知预期）；不影响本次加载和观测。

## 1. 接入你们通道时改动的三处（只新增，不动任何原有文件）

放在 `E:\Mental Omega\`：

| 文件 | 作用 |
|---|---|
| `yr_hook.dll` | 我们的钩子（无窗口/静音/跳过绘制/观测通道/多开 AppMutex 补丁） |
| `yr_hook.dll.inj` | 挂钩清单，MO 的 Syringe 靠它发现并加载我们的 DLL（已剔除 Ares 占用的站点） |
| `RA_r.ini` | 我们的配置（**不能放 `spawn.ini`**，原因见 §3） |

删除这三个文件即完全回到原状（`yr_hook.log` 是运行日志，可一并删）。

### 1.1 为什么现在能被 Syringe 加载：握手放行了 MO 的构建

MO 的 `gamemd.exe` 是 4,816,864 B / CRC `0x1B499086`，与我们基准的原版 4,813,072 B / CRC `0x54CC0A13` 不同。此前我们的 `SyringeHandshake` 按"文件大小+CRC"判身份，直接把这个构建拒了：

```
SyringeDebugger::FindDLLs: Recognized DLL: "yr_hook.dll"
SyringeDebugger::Handshake: Answers "not the expected YR 1.001 build (size=4816864 crc=1B499086 ...)" (1)
SyringeDebugger::FindDLLs: DLL load was prevented: "yr_hook.dll"
```

现在握手接受**两个已知构建**。放行 MO 是安全的：实测两者 `.text/.rdata/.data` **逐字节相同**（只差 8 个 PE 头字节 + 尾部填充），且每个补丁/挂钩点在写入前都按 `expect` 字节做签名校验——身份不对只会"跳过并记日志"，不会写坏。

## 2. 实测证据（走你们通道，`Start-ScheduledTask -TaskName 'VOLKNET-MO-Launch'`）

`E:\Mental Omega\yr_hook.log`：

```
config(RA_r.ini): Headless=1 HideUntilMatch=1 SkipRender=1 SkipLoadingScreen=1 MuteAll=1 MuteBeforeMatch=0 ObsFilter=1 HumanHouses=1
audio: muted for good (MuteAll) (orig voices=1 scores=0)
window: hidden (install)
window: sweep #1 hid=1 total=1
render-stub: TacticalClass::Render(0x6D3D10) -> ret 12 (战术视图绘制已跳过)
```

- **无窗口**：`window_state.ps1`（查 `IsWindowVisible`）对该进程所有顶层窗口 `visible=False`；后台 400 ms 清扫线程保证游戏/对话框自己弹出时也会被重新隐藏。
- **无声音**：`VoicesEnabled(0x8464AC)` 与 `ThemeClass::ScoresPresen(0xA8EC74)` 全程置 0（`MuteAll=1`，不恢复），`ThemeClass::Play/Queue` 另有兜底 hook。
- **无图形**：`TacticalClass::Render(0x6D3D10)` 入口改 `ret 12`；`SkipLoadingScreen=1` 另把载入画面绘制短路。
- **对局照常推进**：`frame` 连续采样 1222→1383（5 秒，约 32 fps，受 `spawn.ini` 的 `GameSpeed` 节流），`entity_count=114`。
- **观测可读**：非提升会话能**读**提升进程写的共享内存（`Local\RA_r_obs_<目录哈希>`，`version=4` 表示 `ObsFilter=1` 生效，敌方经济一律 `-1`）。写入侧（暂停/按步/下令）需要与被观察进程同权限，这条限制见 §5。

## 3. 配置真源是 `RA_r.ini`，不是 `spawn.ini`

MO 的 spawn 流程会**重写 `spawn.ini`**（实测：写进去的 `Headless=1` 被覆盖成 0，`Scenario/AIPlayers/Seed` 也被换成它自己的值）。所以我们的键一律放 `RA_r.ini`——DLL 先找 `RA_r.ini`，找不到才回落到 `SPAWN.INI`（原版路径沿用后者）。

另：`Scenario/Seed/AIPlayers` 这类**开局键在 MO 上无效**。MO 的开局由 `cncnet5.dll` 的 spawn 流程负责（**不是 Ares**——2026-10-16 复核改正，证据见 §3.1），我们的两处开局调用点补丁在 MO 上会签名失配（`E8 08 57 73 6B` 已被 cncnet5 改写）而**安全跳过**——这是预期行为，不是故障。

> **2026-10-16 更新（重要）**：这两处补丁失效曾连带一个真故障——`in_match`/`match_id` 原先是"我们开局路径"里置位的，
> 于是 MO 上恒为 0，**ctrl 命令被静默丢弃**、生产/支援技能区不写、地形区不因换局重建。
> 现已改为「引擎 `ScenarioClass::StartScenario`(0x683AB0) 入口运行时钩子 + 帧边界场景键」双源检测
> （见 `bridge-protocol.md` §2.8）。MO 活目录实测：`match: StartScenario entered #1 (hook=1)`、
> `match: begin #1 via scenario-start frame=1 id=2133742637 scen=SHEART.MAP houses=14`，obs/ctrl 双端
> `in_match=1`、`match_id=2133742637`（此前恒为 0）。开局键（`Scenario/Seed/AIPlayers`）仍由 MO 自己决定，不由我们指定。

> **同日复核（归因改正）**：抢掉开局点的不是 Ares，而是 **`cncnet5.dll`**——见 §3.1。修法本身与"谁开局"无关，
> 所以不受这条更正影响。

### 3.1 谁抢了 MO 的开局点：是 `cncnet5.dll`，不是 Ares（2026-10-16 复核，改正 2026-10-13 的归因）

`WinMain` 的两处调用点（`0x48CDD3` / `0x48CFAA`）原本调用**引擎主循环 `Main_Game`（`0x52D9A0`，社区名；本仓库早先记作「菜单循环」）**。
MO 活目录里这两处是 `E8 08 57 73 6B` / `E8 31 55 73 6B` —— 改它们的是 **`cncnet5.dll`**：

| 证据 | 内容 |
|---|---|
| 运行时光斑 | 两处 rel32 按**有符号**读是 `+0x6B735708` / `+0x6B735531`，站点 +5 相加后都 = **`0x6BBC24E0`**（先前把它按无符号读成 `0xB4016BE0` 是算错） |
| 模块归属 | `cncnet5.dll`：ImageBase `0x6BBC0000`、SizeOfImage `0xF000`（61,440）⇒ `0x6BBC24E0` = 其 `.text` 的 RVA `0x24E0` |
| **`.patch` 段 = 它自己的补丁表** | 67 条记录（`VA 4B + 长度 4B + 补丁字节`），第 19/20 条正是 `0x48CDD3` / `0x48CFAA`，写入的 5 字节与运行时读到的**逐字节相同** ⇒ 归属闭合 |
| 常量分布 | `0x48CDD3` / `0x48CFAA` 在 `cncnet5.dll` 各出现 1 次；`cncnet5mo.dll` / `Ares.dll` / `Phobos.dll` 各 0 次 |
| 字符串 | `cncnet5.dll` 内含 `SPAWN.INI` / `Scenario` / `GameSpeed` / `SpawnLocations` / `GameID` / `ShortGame` / `-SPAWN` |
| 加载方式 | `gamemd.exe` 的导入表里**没有** `cncnet5.dll` ⇒ 由 Syringe 以 Shim 方式加载（`syringe.log`：`Shim recognized DLL: "cncnet5.dll"`） |

反汇编 `0x6BBC24E0`（它的「从 SPAWN.INI 开一局」入口）：

```asm
6BBC24E0  push ebp / mov ebp,esp / sub esp,18h
6BBC24E6  call 6BBC254D            ; cncnet5 自己的 spawn 处理（读 spawn.ini → 开局）
6BBC24EE  cmp  [ebp-0Ch],-1
6BBC24F2  jne  6BBC24F9            ; 处理成功 → 直接返回它的结果
6BBC24F4  call 0052D9A6            ; 失败 → 回退引擎主循环（入口+6 ⇒ 见下方疑点）
6BBC24FD  ret
```

由此解释三件此前只能猜的事：

1. **`RA_r.ini` 的开局键在 MO 上无效** —— 真正开局的是 cncnet5，它读 **`spawn.ini`**。实测本机：`spawn.ini` 里 `Scenario=SHEART.MAP`，而我们观测到的局面就是 `SHEART.MAP`（地形通道实测 **106×130** 格）；`RA_r.ini` 里根本没有 `Scenario` 键（DLL 回落到默认 `spawnmap.ini`）。**一处待澄清**：本机两份 `spawnmap.ini`（活目录 + 实例副本）都是 `[Map] Size=0,0,61,65`，对不上「117×59」这个数字 —— 记为待查，不影响本条结论。
2. **MO 的场景直进依赖这个 shim** —— shim 本身就是开局者（`game-speed.md` 里那条 `Scenario ini load failed` 实测的同因）。
3. **我们的调用点补丁必然签名失配** —— 位置被 cncnet5 在 Syringe 加载期先写掉了。

**安全核查**：我们 `.inj` 里的 16 个挂钩站点与 cncnet5 的 67 条补丁记录**逐条比对：零重叠**（例：它补 `0x6BC0DC`、我们钩 `0x6BC0D7`，相邻但不重叠）。

**疑点（有静态证据、未在实机触发；不要当「已发生故障」记账）**：回退分支 `call 0x52D9A6` 跳过入口的 `sub esp,0x110`
（入口字节 `81 EC 10 01 00 00`），而该函数的三个出口都是 `pop esi/ebp/ebx; add esp,0x110; ret`
（`0x52E810` / `0x52E858` / `0x52E871`）⇒ 一旦走到回退，栈会多退 0x110，`ret` 从错位处弹返回地址。
可达条件（静态）：`0x6BBC254D` 开头即检查 `[0x6BBC9616]`，为 0 就直接 `mov eax,-1` 返回（cncnet 模式未开）；
或其 spawn 处理 `0x6BBC23D4` 返回假。`-SPAWN` 实测该分支不执行（`[0x6BBC9616]=1`，局面确实开起来了）。

**给未来的提醒**：2026-10-13 把这条写成「已被 Ares 改写」是错的 —— `Ares.dll.inj` 里没有这两个站点，`Phobos` 也没有；
正确归属是 `cncnet5.dll`。修 `in_match`/`match_id` 时改用的是「引擎自己的 `ScenarioClass::StartScenario` 入口」，
与谁开局无关，因此不受这条更正影响（见 `bridge-protocol.md` §2.8）。
## 4. 多实例：每实例一个克隆 + 每个克隆一个任务

```powershell
# ① 准备 N-1 个克隆（硬链接，2.6 GB 资源不占额外空间；每个克隆约 1.6 GB 真实占用是 MO 的可写件）
pwsh scripts/mo_cluster_prepare.ps1 -Count 4          # 生成 E:\Mental Omega-02 .. -04

# ② 注册每实例任务（**需一次提权**；之后永久免 UAC，与你们现有任务同构）
pwsh scripts/mo_cluster_tasks.ps1 -Count 4 -Register

# ③ 起停（每个实例一条）
Start-ScheduledTask -TaskName 'VOLKNET-MO-Launch'        # 主实例（E:\Mental Omega）
Start-ScheduledTask -TaskName 'VOLKNET-MO-Launch-02'     # 克隆 02
```

两点提醒：
1. 你们现有的 `VOLKNET-MO-Stop` 是 `taskkill /F /T /IM gamemd.exe /IM Syringe.exe`——它会杀掉**所有**实例（包括克隆里的），多实例测试时别用它收尾。
2. 同一目录里跑两个实例（把 `VOLKNET-MO-Launch` 的 `MultipleInstances` 改成 `Parallel`）虽然能起来，但两实例共用同一份 `spawn.ini`/`debug.log`/观测通道，训练读数会互相盖掉；**训练请用克隆**。

## 5. 已知限制与下一步

- **侧栏 `BuildType` 字段在 MO 上不可用（2026-10-19）**：当前 hook 的 `cameodump` 在 MO 上 `CameoCount` 为 4/5/4，但所有 cameo 的 `ItemType/ItemIndex` 都是 0；`cameoact("GAPILE")` 返回 `-24`，日志 `type hash ... not found in sidebar`。这是 **MO/Ares 的 SidebarClass/CameoDataStruct 布局与 stock YR 的 `BuildType` 不一致**，不是调用方算错。生产请用 `Bridge.resolve_type()` + `build()`/`beginprod3()`：类型身份来自 obs 类型目录 + 引擎 `WhatAmI`/`BuildCat`，不依赖侧栏字段。`beginprod3` 先 `CanBuild` 预检，再调引擎 `HouseClass::BeginProduction`，由引擎扣钱/计时/排队；`place` 在 MO 上已验证正常。`beginprod2` 仅是旧的手工工厂旁路，不扣钱/不计时。
- **提升是硬要求**（两种失败形态都实测过）：在克隆目录里非提升启动，游戏能起但停在"无法启始，请重新安装。"（`frame` 恒 0）；在活目录 `E:\Mental Omega` 里非提升启动，连 `Syringe.exe` 都起不来（进程根本不出现，活目录里由提升进程创建的文件非提升写不进）。这正是你们用计划任务的原因。我们的钩子对此无影响——它只是把对话框也隐藏并记进日志。
- **命令通道的权限方向**：训练侧若要往提升实例**写**（暂停/按步/下令），写侧要以相同完整性运行（同步提升的计划任务或提权会话）；只读观测不需要。
- **打开局子的两种方式**：目前 MO 的开局继承 `spawn.ini` 的内容（你们客户端写的那份）。要脚本化设对局参数，改 `spawn.ini` 的 `[Settings]` 即可——但**必须保留客户端那套遭遇战模式键**，否则 Phobos 会崩（见 §6.1）。
## 6. 速度实测（遭遇战 / `GameSpeed=0`）

平台：单实例 `E:\Mental Omega`，走 `VOLKNET-MO-Launch`；地图 `spawnmap.ini`，`AIPlayers=1`，`UnitCount=0`；每组采样 15–20 s，读我们共享内存里的 `frame` 计数。

| 形态 | 帧率 | CPU | 内存 |
|---|---|---|---|
| **关闭绘制**（`SkipRender=1`，窗口隐藏） | **1294.7 帧/秒** | 0.99 核 | 369 MB |
| 开启绘制（`SkipRender=0`，窗口隐藏） | **624.5 帧/秒** | 0.99 核 | 369 MB |
| 开启绘制 + 窗口可见（`Headless=0` `HideUntilMatch=0`） | **452.3 帧/秒** | 0.97 核 | 374 MB |

结论：
1. **关绘制 = ×2.07**（隐藏窗口口径）、**×2.86**（和正常游玩形态比）。
2. **把画面呈现到真实窗口**额外吃掉约 28%（624.5 → 452.3）——训练时保持 `Headless=1` 即可省下这部分。
3. 三组都稳定吃满 **约 1 核**：单实例被单线程游戏循环钉住。**吞吐规划按"每实例 1 核"算**（8 实例 ≈ 8 核）。
4. 交叉验证：你们此前自测 `GameSpeed=0` ≈ 501 帧/秒，与这里 452–624 同档（差别来自地图、AI 数、是否挂桥）。
5. 战役模式**测不出差别**：速度被钉在 4 档，节流上限盖住渲染开销——这就是必须用遭遇战的原因。

### 6.1 复现配方（不用客户端也能进遭遇战）

关键在于 `spawn.ini` 必须是**客户端那套完整遭遇战键**，光改 `Scenario`/`GameSpeed` 不够：

```ini
[Settings]
Name=<玩家名>
Scenario=spawnmap.ini          ; 遭遇战走的是这张生成图
UIGameMode=常规作战             ; ← 缺这些键 Phobos 会直接崩（C0000005，可复现；撤下我们的钩子后照样崩，已隔离）
UIMapName=(2) 作用反作用        ; ← 同上：MO 自己的一套对局模式键
PlayerCount=1
Side=10 / Color=10             ; MO 的阵营索引，不是原版的 0-8
AIPlayers=1
GameSpeed=0                    ; 0 = 最快（要测的就是它）
…（其余照 spawn.ini.n36speed.bak 原样）
```

省事做法：直接以 `spawn.ini.n36speed.bak` 为底本，**只把 `GameSpeed=` 改成目标档**，再启动任务。

三条踩过的坑：
1. **先停游戏、再写配置**：游戏退出时会重写/清空 `spawn.ini`，先写后停 = 白写（因此白跑了两轮）。
2. **模板是 UTF-8**（无 BOM），按 GBK 读写会把 `常规作战` 这类中文键写坏。
3. 我们自己的键仍写 `RA_r.ini`；`spawn.ini` 只放对局参数。

### 6.2 可见窗口的额外前提

MO 上"进局后自动显示窗口"那一步走的是 **Ares 的路径**，不经过我们的代码——所以只设 `Headless=0` 不够，窗口仍会被 400 ms 清扫线程按 `HideUntilMatch=1` 藏住。**要可见必须 `Headless=0` 且 `HideUntilMatch=0`**。

另：提升进程（计划任务拉起）的游戏窗口**没法**被普通会话 `PrintWindow` 抓到（返回 False，存出来是黑图）。需要截图就在提权会话里抓，或临时以非提升方式跑。

