# Mental Omega（MO）版的接入

目标：让 `E:\Mental Omega` 这个 mod 版**无声音、无图形、多实例**地跑起来，并接到既有的免 UAC 拉起通道上。

## 0. 一句话现状（2026-10-13 夜）

- **单实例：已完全达成** —— 走你们既有的 `VOLKNET-MO-Launch` 计划任务，游戏进对局、**窗口全隐藏、全程静音、战场绘制已跳过**，我们的观测通道在非提升会话里也能读到。
- **多实例：机制已就绪，差一次提权注册** —— 计划任务默认 `MultipleInstances=IgnoreNew`（第二次启动会被丢弃），且 MO 的 `gamemd.exe`/`Syringe.exe` 带 `RUNASADMIN`（非提升启动会停在"无法启始，请重新安装。"，实测 `frame` 恒为 0）。所以多实例 = **每实例一个克隆目录 + 每实例一个任务**。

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

另：`Scenario/Seed/AIPlayers` 这类**开局键在 MO 上无效**。MO 的开局由 Ares 的 spawn 流程负责，我们的两处开局调用点补丁在 MO 上会签名失配（`E8 08 57 73 6B` 已被 Ares/Phobos 改写）而**安全跳过**——这是预期行为，不是故障。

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

- **提升是硬要求**（两种失败形态都实测过）：在克隆目录里非提升启动，游戏能起但停在"无法启始，请重新安装。"（`frame` 恒 0）；在活目录 `E:\Mental Omega` 里非提升启动，连 `Syringe.exe` 都起不来（进程根本不出现，活目录里由提升进程创建的文件非提升写不进）。这正是你们用计划任务的原因。我们的钩子对此无影响——它只是把对话框也隐藏并记进日志。
- **命令通道的权限方向**：训练侧若要往提升实例**写**（暂停/按步/下令），写侧要以相同完整性运行（同步提升的计划任务或提权会话）；只读观测不需要。
- **打开局子的两种方式**：目前 MO 的开局继承 `spawn.ini` 的内容（你们客户端写的那份）。要脚本化设对局参数，应改 `spawn.ini`（权威是 `spawnmap.ini`，别改）或用客户端；我们这边不碰。
