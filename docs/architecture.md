# 当前架构与关键机制

> 阶段进度、plan 第 5 节的逐项验收对照与缺口见 [roadmap.md](roadmap.md)；操作约定与陷阱见 [tooling.md](tooling.md)；吞吐与资源数字见 [performance.md](performance.md)。

## 目标与边界

- 原版改造路线：**同一个 Git 仓库、一条实现主线**；Rust 负责进程管理/协议/后备模拟，32 位 C++ 负责原版挂钩，Python 提供训练入口。
- 模块边界（已确立，尚未全部落地）：`protocol` 不依赖游戏内存布局与渲染；`yr_hook` 只在游戏主线程帧边界读写状态；`runner` 只管实例生命周期；`sim` 不依赖窗口/显卡/系统时间/Python；`viewer` 只消费观测并提交命令。
- 本阶段已落地的是「运行与隔离」层：`scripts/`（副本与实例配置）、`tools/`（补丁启动器、调试探针）、`configs/`（集中补丁表）。

## 实例隔离模型

```
E:\RA2YR                     原版安装：只读，永不被修改
  └─ .local/game_base        基准副本：MIX/MMX/美术/字体/DLL 用 NTFS 硬链接（同卷），INI/DAT/EXE 复制
       └─ .local/instances/instNN
                              实例目录：与基准同样的硬链接 + 自己的可写 INI/ddraw.ini/存档/日志
```

- 硬链接把每实例的磁盘开销从约 1.97 GB 降到约 20 MB；实测三份副本合计仅占 59.3 MB。
- **可写文件绝不硬链接**（否则会写回原版安装）：`.ini/.dat/.exe/.sav/.log` 一律复制。
- 游戏全部状态走相对路径（`RA2MD.INI`、`spawn.ini`、`Saved Games`），因此「一实例一目录」即可隔离；注册表不是每实例状态来源。
  - 机器级共享项：`HKLM\SOFTWARE\WOW6432Node\Westwood\Yuri's Revenge`（InstallPath/Serial/Version），仅被启动器使用；`gamemd.exe` 直启时不依赖它。

## 为什么必须打补丁才能直启

本副本 `gamemd.exe`（size 4813072 / SHA256 `7B8A0685…94B6` / 时间戳 2005-03-18 / ImageBase 0x400000 / 入口 0x7CD80F）是"集成补丁"版：

1. **CopyProtect 依赖启动器**：`CopyProtect__IsLauncherRunning` 在直启时返回假 → 进程静默 `exit code 0`（42 ms 内退出，无窗口、无日志，调试探针已确认）。用生态既有做法把三处补丁改为 `mov al,1; retn` 即可脱离启动器。
2. **机器级 AppMutex**：`CreateMutexA` + GUID 名 `29e3bb2a-2f36-11d3-a72c-0090272fa661`（字符串 VRA `0x840F14`），重入即打印 "TibSun is already running...Bail!" 并退出；在 `0x6BBE56` 写 `E9 88 00 00 00` 跳到 `0x6BBEE3` 即整块跳过。
3. 本副本**已被预先打过**：`CopyProtect__Validate`（0x49F7A0）已是 `B0 01 C3`；`GetCDIndex`（0x4A80D0）已是 `B8 02 00 00 00 C3`（no-CD）。因此缺的只有上面前两项。

补丁表集中放在 `configs/gamemd_1001.json`，每项含 `expect`（原始字节，启动时校验）与 `replace`。

## 地址与文件偏移的换算（关键）

本 exe 节表为「RawPtr == VA」的平坦布局（`.text` VA=0x1000/RawPtr=0x1000，`.rdata`、`.data` 同理），
因此在 `.text/.rdata/.data` 区间内 **文件偏移 = VRA − 0x400000**；`.rsrc` 不满足（VA 0x77A000 / RawPtr 0x47E000）。
注：`.data` 的 `VSize(0x367BE4) > RawSize(0x6C000)` 属正常未初始化数据，**不是加壳**。

## 启动序列中的两个机器级互斥体（多实例关键）

`WinMain`（RVA 0x2BB9A0）内的两段互斥体逻辑：

| 顺序 | 名称 | 位置 | 行为 | 处理 |
|---|---|---|---|---|
| 1 | AppMutex `29e3bb2a-2f36-11d3-a72c-0090272fa661`（RVA 0x440F14） | `push` @0x2BBE56，`CreateMutexA` @0x2BBE5F，`cmp eax,0xB7` @0x2BBE70，`jne` @0x2BBE75 | 已存在 → 聚焦已有窗口、打印 "TibSun is already running...Bail!"、`return 0` 退出 | 跳转补丁 0x2BBE56 → 0x2BBEE3（已实施，字节 `E9 88 00 00 00`） |
| 2 | AutoPlayMutex `01AF9993-3492-11d3-8F6F-0060089C05B1`（RVA 0x440EB0） | 0x2BBEE9 起：`OpenMutexA` → `WaitForSingleObject(30000)` → `CreateMutexA` → `Sleep(2500)` 重试环（0x2BBFA7） | 已存在则等待最长 30 s 并重试——**多实例并发启动会被串行化**，与其它 YR 系程序（含用户的 MO）互相阻塞 | 运行器按 3–5 s 错峰启动；后续可改为把 GUID 串按实例改写为唯一名 |

> **与用户自用游戏的交叉影响**：本项目实例运行期间会持有 AutoPlayMutex，用户自己启动的 Mental Omega（同系程序）会被同样串行化（最多等待 30 s）。运行实验前先确认用户不在游戏内，实验后按登记表清理。

> 注意：`CopyProtect__IsLauncherRunning` 是 WinMain 之前的独立子函数（0x49F5C0，内部同样 `CreateMutexA`+`cmp 0xB7`），直启返回假即打印 "Launcher not running....Bail!" 并 `return 0`——这是"必须打补丁才能直启"的直接原因。

## 关键挂钩点（生态证据 + 本地字节互证）

| 用途 | VRA | 原始字节 | 说明 |
|---|---|---|---|
| AppMutex 跳过 | 0x6BBE56 | `68 14 0F 84 00` | `push 0x840F14`；跳至 0x6BBEE3 |
| CopyProtect(×3) | 0x49F5C0 / 0x49F620 / 0x49F7A0 | 见配置 | 回归 `mov al,1; retn` |
| 入口点 | 0x7CD810 (EP 0x7CD80F) | `8B EC 6A FF 68 98 97 7F 00 …` | Syringe 注入点 |
| 命令行解析 | 0x52F639 | `33 DB 83 FF 01 88 1D …` | `-SPAWN/-CD/-DumpTypes` 解析处 |
| **对局逻辑帧起点** | 0x55D360 | `a0 a0 e9 a8 00 …`（恰 5 字节合法边界） | Phobos `MainLoop_FrameStep_Begin`，第 2 日按步推进挂钩点 |
| 对局逻辑帧结束 | 0x55DED5 / 0x55D871 / 0x55DEC1 | `81 C4 B4 01 00 00 C3`（add esp,0x1b4;ret） | 帧结束点；停帧跳转 0x55DEDB |
| 直进对局 | Main_Game 0x48CDD3 / 0x48CFAA | `E8 …（call rel32）` | 改跳自研 StartScenario（**MO 上被 cncnet5.dll 改写 → 签名失配跳过**，见 `mental-omega.md` §3.1） |
| 局身份检测 | 0x683AB0（`ScenarioClass::StartScenario` 入口） | `81 EC EC 00 00 00` | **运行时**挂钩（不在 .inj 里）：置 pending → 执行原入口指令 → 回 0x683AB6；覆盖 MO/Ares 开局路径 |
| 渲染后主循环 | 0x55DDA0 | `B9 60 BC A8 00 E8 86 66 07 00 …` | 绘制相关，第 4 日跳过图形时使用 |

**帧号**：逻辑帧计数读 VA `0xA8ED84`（YRpp `Unsorted::CurrentFrame`）；`0xAA0430` 是消息循环迭代计数，**不是**帧号。

## 训练侧通道：为什么是共享内存（与 plan 的一处显式偏离）

plan 第 2 节写的是“每实例独立的 Windows 命名管道 + 长度前缀 + MessagePack，先避免共享内存撕裂及跨实例覆盖”。实现选择了**每实例命名的共享内存 + seqlock**：

- 命名按实例目录哈希（`Local\RA_r_obs_<hash>`、`Local\RA_r_ctrl_<hash>`）⇒ **不会跨实例覆盖**；
- 快照写入用 seqlock（`seq` 奇=写入中、偶=稳定，读者校验前后一致）⇒ **不会读到撕裂状态**；
- 不暴露任何游戏内存地址，训练侧只看到 id/坐标/血量/计数等语义字段 ⇒ 与 plan 的“训练可见状态”意图一致；
- 帧边界写入 + 命令环（`cmd_write/cmd_done/cmd_err`）⇒ 命令只在帧边界执行，“收到/校验/执行”三段可区分；
- 观测口径可切：`ObsFilter=1` 时头部 `obs_filter=1`（只给本机玩家可见信息，训练默认），默认 0 = 全知（调试用）；**布局版本与口径无关**（现为 v7）。

plan 点名的两个风险（撕裂、串局）都已消除，差异只在传输载体；若日后要跨机器或严格照 plan 的管道协议，同一份字段定义可原样搬进管道帧。

## 启动阶段：把载入画面和声音也去掉（2026-10-13，用户反馈驱动）

去掉开场动画后，启动时仍能看到**遭遇战载入画面**（载入图 + 进度条 + 阵营旗 + "Player1" + 地图预览），并伴有音效。三处各自的处理：

| 目标 | 手段 | 地址/依据 |
|---|---|---|
| 载入画面本体（标题栏/载入图/简介/进度条） | 入口直接返回，不绘制 | `LoadProgressManager::Draw` **0x552D60**（__thiscall 无参，唯一调用点 0x687588 之后无 `add esp`；入口 5 字节恰为一条指令 `B8 58 12 00 00`） |
| 载入阶段的地图预览/玩家行等其余绘制 | **进局前隐藏窗口**，进局那一刻显示并置前 | 按本进程 PID `EnumWindows` 找窗口；隐藏点：安装点、`StartScenario` 前、进局前的每一帧；显示点：`inMatch` 变 1 的帧尾 |
| 启动阶段声音 | 两个原版总开关置 0，进局恢复原值 | `VocClass::VoicesEnabled` **0x8464AC**、`ThemeClass::ScoresPresen` **0xA8EC74**；另在 `ThemeClass::Play`(0x720BB0)/`Queue`(0x720B20) 上加兜底 hook（跳过后 `ret 4`） |

配置项（`SPAWN.INI [Settings]`，默认全开）：`SkipLoadingScreen=1`、`MuteBeforeMatch=1`、`HideUntilMatch=1`。

实测（可见窗口、保留绘制、不关音频）：t=1–2 s 窗口 `visible=False`（载入画面完全不可见），进局瞬间 `window: shown (match start)` 且画面直接是对局；日志同时给出 `audio: muted before match` → `audio: restored after match start`。副作用之一：跳过载入画面绘制后，进局更快（同一配置下 ~5 s → ~3 s）。

注意：**隐藏的窗口仍会被 `PrintWindow` 抓到内容**，所以验证"看不见"必须查 `IsWindowVisible`（`tools/window_state.ps1`），不能只看截图。

### 更彻底的一版：导入表补丁（2026-10-17，`NoWindow` / `NoSound`）

上面那版是「先生出来再藏起来」：窗口创建时带 `WS_VISIBLE`、引擎还会 `ShowWindow`，靠 400ms 清扫线程追着隐藏 ⇒ 启动时能看到**闪一下**（实测残留 1 次可见采样，`class='Yuri's Revenge'`，t≈1.25s，约 50ms），声音也是「先响一会儿再被总开关掐掉」。这一版把两件事都改到**源头**：

| 目标 | 手段 | 细节 |
|---|---|---|
| 窗口永不可见 | 给**所有已加载模块**的导入表打补丁：`CreateWindowExA/W`（摘掉 `WS_VISIBLE`，创建后立刻 `SW_HIDE`）、`ShowWindow`/`ShowWindowAsync`（一律转 `SW_HIDE`）、`SetWindowPos`（去掉 `SWP_SHOWWINDOW`）、`SetWindowLongA/W`（改 `GWL_STYLE` 时摘掉 `WS_VISIBLE`） | 实测命中模块数：CreateWindowExA=4 / ShowWindow=6 / SetWindowPos=5 / SetWindowLongA=2 / CreateWindowExW=4 / SetWindowLongW=5 —— **只补 `gamemd.exe` 不够**：那次残留可见就是 `ddraw.dll`（cnc-ddraw 包装）这类「别的模块」去 Show 的 |
| 全程无声 | ① Bink 视频音轨：`_BinkSetSoundSystem@8` / `_BinkOpenDirectSound@4` / `_BinkSetVolume@8` → 不接音轨 ② **声卡设备**：`DSOUND.dll` 序号 1（`DirectSoundCreate`）→ 直接回 `DSERR_NODRIVER`（引擎走「没有音频设备」分支；实测引擎确实会调它，日志有 `nosound: DirectSoundCreate blocked`）③ 引擎两个总开关 `VocClass::VoicesEnabled`(0x8464AC) / `ThemeClass::ScoresPresen`(0xA8EC74) 在安装点置 0 | 三层都不依赖「进局后恢复」；`NoSound=1` 时 `ThemeClass::Play/Queue` 兜底 hook 也一直挡 |

安装时机：**游戏入口点** `0x7CD810`（`YRHook_ExeRun`）就装好；另外在配置读取点、安装点各兜一次（幂等）。

**踩坑（都是实测踩出来的）**：

1. **Syringe 是以「调试宿主」方式跑游戏的**：进程映像其实是 `Syringe.exe`，`gamemd.exe` 只是被它映射进来的模块 —— 在 `SyringeHandshake` 里 `GetModuleHandleA(nullptr)` 拿到的是 **Syringe.exe**（导入表里没有 `USER32.CreateWindowExA`/`binkw32`/`DSOUND`，实测 `impRVA=0xC326C`，前几个 DLL 是 KERNEL32/USER32/SHELL32/COMCTL32）。必须显式 `GetModuleHandleA("gamemd.exe")`；而 handshake 阶段它**还没**映射（返回 0）⇒ 打补丁必须允许「稍后重试」。
2. **`ThemeClass::ScoresPresen`(0xA8EC74) 所在页在引擎自身初始化前尚未提交**：在 handshake 阶段直接写会 AV 把游戏打死（现象：`syringe.log` 停在 `Handshake: Calling "yr_hook.dll"`，`yr_hook.log` 只到 IAT 那两行，随后进程消失）。所以写之前一律 `VirtualQuery` 判「已提交且可写」，不可写就打 `audio: master switches deferred at ...` 留给安装点。
3. 启动阶段的 `LogFmt` 会丢（主日志缓冲那时还没落盘）⇒ 启动阶段诊断单独写实例目录的 `yr_quiet.log`（`QuietLog()`，直写文件、不走缓冲区）。

实测（原版实例 `Barrel.mmx`，`NoWindow=1 NoSound=1`，Headless）：

- 从启动到进局每 50ms 采样窗口可见性：**156 次采样 0 次可见**（改前：16 次采样里 5 次可见、首次可见 t≈0.6–1.3s）；
- 日志：`nowindow: IAT patched CreateWindowExA=1 ShowWindow=1 SetWindowPos=1 SetWindowLongA=1 (exe-run)`、`nowindow: ShowWindow(cmd=1) -> SW_HIDE`、`nosound: DirectSoundCreate blocked -> DSERR_NODRIVER`；
- 对局照常：进局 ≈8s，帧 8280→24361（3s 内 +16081），`canplace` 等既有功能不受影响；
- 对照（同一份 DLL，`NoWindow=0 NoSound=0`）：窗口在 t≈0.7s 起可见、进局时 `audio: restored after match start` ⇒ 开关是活的，正常带画面/带声音的运行不受影响。
- **MO 活目录**（`E:\Mental Omega`，`RA_r.ini` 加 `NoWindow=1 NoSound=1`）：31 次采样 **0 次可见**、进局 6.1s；日志 `nowindow: ShowWindow(cmd=1) -> SW_HIDE`、`nosound: DirectSoundCreate blocked -> DSERR_NODRIVER`、`audio: muted for good (MuteAll)`、`layout v8`；帧照常推进。


## 运行与清理约定

- **只按登记表终止进程，且终止前校验映像路径**：`tools/yr_launch.py` 把每次启动的 `{instance,pid,exe}` 写入 `.local/state/instances.json`；
  停止一律用 `tools/yr_stop.py`（路径不符则拒绝终止）。**禁止按映像名批量杀**——本机同时运行着用户自用的 Mental Omega（同映像名 `gamemd.exe`），2026-10-13 已发生一次误伤事故。
- 实例目录、日志、证据截图都落在 `.local/`；每次实验后按 PID 清理并复核。
- 本机同时存在两套游戏栈：`E:\RA2YR`（原版 1.001 副本，本项目对象）与 `E:\Mental Omega`（用户自用，Ares+Phobos+Syringe，注册表 InstallPath 指向它）。二者互不影响，但注册表 `Westwood\Yuri's Revenge` 只与启动器有关。

## 直进场景（SPAWN.INI）实现

链路：`Syringe.exe gamemd.exe -i=yr_hook.dll --handshakes --detach` → SyringeEx 在入口点写 INT3 自举 LoadLibrary → `yr_hook.dll` 声明钩子（`.syhks00`）→
`WinMain_LoadSettings(0x6BC0D7)` 读工作目录的 `SPAWN.INI` → `WinMain_NoCDDecision(0x6BD7CB)` 安装 E8 调用点补丁（0x48CDD3 / 0x48CFAA → `Spawn_StartGame`）→
Main_Game 首次调用进入 `Spawn_StartGame` → 设置对局状态 → `ScenarioClass::StartScenario(name, 0, -1)`（VA 0x683AB0）→ 第二次调用返回假结束菜单循环。

**MO 分支**：MO 上那两处调用点补丁被 **cncnet5.dll** 改写（实测 `E8 08 57 73 6B`；它是 cncnet 的"从 SPAWN.INI 开一局"入口，`mental-omega.md` §3.1）⇒ `FAIL` 跳过，开局完全由该 shim 走；因此局身份改用
`ScenarioClass::StartScenario` 入口的**运行时**钩子（+ 帧边界场景键兜底）识别，见 `bridge-protocol.md` §2.8。

**状态设置顺序（`StartSkirmish`）**：ScenarioName → ReadScenarioDescriptions → MPGameMode → GameModeOptions（Money/Bases/AISlots…）→ Game::Seed/TechLevel/PlayerColor →
AI 槽位（**只填 `1..AIPlayers`，其余置 -1**，全填 -1 会被当成空槽位）→ 注册 1 个 `NodeNameType`（PlayerCount==1 → GameMode=Skirmish）→ `Game::InitRandom()` → `GameMode = Skirmish` → `StartScenario`。

**实测踩到的两个坑（已修）**：
1. `Game::ScenarioName`（0xA8B8E0）在 YRpp 中是 `char* const`，且**原流程尚未初始化时为空**——直接 `strcpy_s` 会写 0 地址。现在首次为空时改用自己的 0x200 静态缓冲（日志会打印 "was null -> using own 0x200 buffer"）。
2. 编译 YRpp 头时**不能定义 `WIN32_LEAN_AND_MEAN`**（YRpp 依赖 `<windows.h>` 带来的 `byte` 类型），且必须加 `/utf-8`（源码含中文注释，codepage 936 下会把行尾字节误当转义，产生诡异的行号漂移错误）。

**已知待改进（第 3 日）**：当前对局在数秒内即结束（人类方仅 MCV、AI 已建成 10+ 建筑）——属"对局配置质量"，不是链路问题；涉及出生点选择（`Spawn_AssignHouses` 已就绪但未启用）、地图选择（当前用 CnCNet 生成的 `spawnmap.ini`）、AI 难度与起始单位。

## 第 2 日：帧边界控制（暂停 / 按步推进 / 局身份）

**挂钩点（Phobos `FrameByFrame.cpp` 同款）**

| 用途 | VA | stolen | 行为 |
|---|---|---|---|
| 帧起点 | 0x55D360 | 5 | 暂停且无待执行步数时：走暂停路径并 `return 0x55DEDB`（跳到帧尾，跳过帧体） |
| 帧尾 | 0x55D871 / 0x55DEC1 / 0x55DED5 | 6 | 帧完成：`steps--`、`framesRan++`、采样帧号与种子 |

暂停路径**必须**包含 `Game::CallBack() + Sleep(1)`（等价 Phobos `FrameStepMainLoop`）：否则主循环变成忙等，实测 3 s 内单核跑满（CPU 2.27 s → 修复后 0.14 s）。

**控制通道**：每实例一块命名共享内存 `Local\RA_r_ctrl_<dirhash>`（`CreateFileMapping`，44 字节，magic `RArC`）。
字段：`paused / steps / frames_ran / current_frame / match_id / seed / start_frame / in_match`。
训练侧用 `tools/yr_control.py --instance <dir> {status|pause|resume|step --frames N --wait}` 读写；**不做逐帧文件 IO**，也不暴露内存地址。

**实测（2026-10-13，第 2 日）**
- 暂停 6 s：`frames_ran` 与 `current_frame` **完全不动**（0xA8ED84 = `Unsorted::CurrentFrame`，每完成一帧自增 1）。
- `step(1)`/`step(4)`/`step(8)`：`frames_ran_delta` 与 `current_frame_delta` 分别为 1/4/8，逐次精确。
- 自由运行帧率：窗口化 800×600 下约 250–1000 帧/秒（随渲染负载变化；逻辑节奏不由此计数器决定）。
- 局身份：每次开局生成新的 `match_id` 并采样 `Game::Seed`；实测重开后 `match_id`(403005812→1395740919) 与 `seed` 都变化 → 旧标识自动失效。

**帧边界快照（观测 v1）**：帧尾写入第二块命名共享内存 `Local\RA_r_obs_<dirhash>`（`ObsBlock`，magic `RArO`），**seqlock** 语义（seq 奇=写入中；读侧比较前后 seq 取一致快照，避免撕裂）。
字段：`frame / match_id / seed / in_match / player_index / money / power_output / power_drain / owned_units·buildings·infantry·aircraft·navy / defeated / houses`。
数据来源：`HouseClass::CurrentPlayer`（本机玩家房）——即**玩家可见口径**；`houses` 仅作调试图示，训练默认不使用。
工具：`tools/yr_observe.py --instance <dir> [--loop N --interval S]`。

**实测（第 2 日收口）**
- 运行中：frame 12757 → 15322 持续推进；`money=10000` 与 `Credits` 一致；起始单位数量与 `UnitCount=10` 相符。
- 暂停：连续两次采样 **frame 与 seq 完全相同**（帧尾钩子未执行 → 快照根本不写）。
- `step 4`：frame 15413 → **15417**（恰好 +4），快照随之更新。
- **两实例隔离**：inst01 / inst02 的 `match_id`(858772687 vs 1789959845)、`seed`、frame、单位构成都不同；暂停 inst02 后 inst01 仍在推进（21247 → 继续）——命令通道按实例独立，不串局。

**2026-10-14 补充（引擎自带暂停）**：游戏自己也有一套暂停——`ScenarioClass::PauseGame`（`0x684060`，参数=秒，0=不定时）/ `UnpauseGame`（`0x684180`），引用计数在 `ScenarioClass::Instance +0x62C`；主循环 0x55D360 在该计数非 0 且 `0xA8B238`（= `SessionClass::MPGameMode`，实测 5）为 0/5 时**跳过整帧并 return**。
它已可用 `PauseEngineMode=1` 替换上表的跳帧暂停，并有 `PauseTest` 自测耗时。实测：暂停调用 32–52 µs / 0.4–0.7 ms 生效，取消暂停 46–52 µs / 0.9–1.8 ms 恢复；但**暂停期间主循环空转 7.5k–12.8k 次/秒、单核 74–81%**（跳帧暂停仅 0.8–2.3%），故默认仍用跳帧。细节见 [pause.md](pause.md)。

**已知限制**：暂停期间不跑消息泵（帧体被跳过），窗口 `Responding=False`。对"无画面训练"无影响；第 4 日做无画面改造时一并处理（保留隐藏窗口与必要消息处理）。

## 第 3 日：实体级观测 + 命令通道

**实体观测（`ObsBlock` 内嵌实体表，最多 200 条，帧边界重建）**

| 字段 | 含义 |
|---|---|
| `id` | 局内稳定 ID（DLL 维护 指针→id 表；`match_id` 变化即清空，旧 id 失效；**不暴露内存地址**） |
| `whatami` | `AbstractType`：**1=Unit 2=Aircraft 6=Building 15=Infantry**（0=None；实测踩过：把 1 当步兵会误判） |
| `type_hash` | 类型名字符串的 FNV-1a 哈希（不依赖内部索引表） |
| `house` | 所属房号（`player_index` = 本机玩家） |
| `x,y,z` | 世界坐标（lepton，256 lepton = 1 格） |
| `health / is_building / target_id` | 血量 / 是否建筑 / 当前目标实体 id |

数据源 `TechnoClass::Array`；观测口径为**玩家可见**（当前版本仍包含其它房实体，训练侧过滤由协议层做，见 roadmap）。

**命令通道（`CtrlBlock` 内嵌 16 槽命令环）**：训练侧填槽后 `cmd_write++`，DLL 在**帧起点钩子**（本帧将执行时）于游戏主线程消费并 `cmd_done++`，错误码写 `cmd_err`。
opcode：`1=move(格坐标 p1,p2)` `2=attack(p1=目标实体 id)` `3=stop` `4=deploy`。
执行前用 `TechnoClass::Array` 校验对象仍存活（已消失 → `err=1`，训练侧应视为命令失败）；移动走 `MapClass::TryGetCellAt` + `SetDestination`，攻击走 `SetTarget` + `QueueMission(Mission::Attack, true)`（`true`=立即开始；实测 `false` 不会接战）。

**实测（2026-10-13，第 3 日）**
- move：命令 MCV 从 (74,118) 到 (81,121)，`step 300` 后**精确抵达 (81,121)**（移动 10 格），`cmd_err=0`。
- attack：命令坦克（hp 300）攻击 6 格外的建筑（hp 1000），`step 600` 后距离缩到 1 格且**目标掉血 1000 → 710**，我方 `target_id=17` 已锁定。
- 工具：`tools/yr_observe.py --entities`、`tools/yr_cmd.py {move|attack|stop|deploy}`。

## 同一进程内的多个受控玩家（第 3 日）

配置：`SPAWN.INI [Settings] HumanHouses=N`（默认 1；N>=2 时把前 N 个**非被动房**设为人类控制）。
实现：`HouseClass::IsHumanPlayer = true` + `AITriggersActive = false`，在开局后前 240 帧内反复应用（房屋创建有延迟，幂等）。
设计取舍：**只关"战略 AI 决策"，保留单位任务与自动索敌**（plan.md 要求）——因此受控玩家之间交火时，被攻击方仍会还击。

逐房经济观测：`ObsBlock.obs_houses[8]` = `{index, is_human, money, power_output, power_drain, units, buildings, infantry, aircraft, defeated}`。

**实测（2026-10-13，第 3 日）**
- `AIPlayers=1 + HumanHouses=2` → 场上 4 房，其中房 0、房 1 `is_human=1`（房 2/3 为中立被动房，未动）。
- **AI 确实停摆**：连续 20 s（约 2.5 万帧）房 1 的 `units/buildings/infantry` 计数**完全不变**（对比：AI 运行时同期会建起 30+ 建筑）。
- **两个受控玩家各自独立受控**：房 0 单位 (75,30)→(80,32)、房 1 单位 (74,118)→(79,120)，均**精确抵达**、`cmd_err=0`。
- **双方交火**：我方 4 车突击房 1 目标，`step` 过程中目标掉血 1000→740；我方编队在对方还击下全灭（自动索敌按设计保留）。

## 运营/生产/放置（第 3 日）

**类型目录（catalog）**：每局开始时把建筑/载具/步兵/空军的全部类型导出为 `yr_catalog.txt`（`hash kind name`，561 条），同时在 `ObsBlock.types[512]` 里给出 `{hash, kind}`。训练侧用 FNV-1a(名称) 指代类型（与 DLL 同一算法，含大小写折叠）。注意 `AbstractTypeClass::Name` 在本镜像里是**显示名**（"Allied Power Plant"），不是 INI ID（GAPOWR）。

**命令**：`opcode 5 = produce {p1 = 类型 hash, p2 = 房号(-1=本机玩家)}`；`opcode 4 = deploy`（MCV 展开）。

**已完成并实测**
- `deploy`：`TryToDeploy()`（失败再兜底 `Deploy()`）→ MCV 成功展开为**建造厂**（`owned_buildings 0→1`，实体表出现建筑）。
- 命令分派修正：无执行者实体的命令（produce）必须**在实体查找之前**处理，否则会被 "实体不存在" 拦下（`err=1`）。

**生产阻塞：最新进展（2026-10-13）**
用游戏自己的查找函数 `ObjectTypeClass::FindFactory(false, true, true, pOwner)` 验证：它**能**找到建造厂，但现场是
`FactoryPlants = 0`、`FactoryClass::Array.Count = 0`、`BuildingClass::Factory = NULL` —— 即原版**根本还没为这座建造厂创建 FactoryClass 对象**。
对照实验（`AIPlayers=1`）里，日志捕捉到 `factories: array=0 → array=1`：**原版是"某房第一次请求生产时"才创建工厂对象**（AI 走的就是这条路）。
→ 结论：我们的 `produce` 不该自己去拼工厂，而应调用游戏自己的入口 `HouseClass::BeginProduction`，由它完成"建工厂 + 登记 FactoryPlants + 排产"。

**生产路径：原版真实顺序（2026-10-13 反汇编 + 运行时取证，已取代早先对 0x4FA350 的猜测）**

否证：`ProbeBeginProd=1` + `AIPlayers=1` 跑 120 s，`0x4FA350` **一次都没被调用**（日志无一行）——它不是生产入口。
改法：从 YRpp 已知地址自下而上查调用者。三个只读探针（`FactoryClass` 构造 0x4C98B0、`DemandProduction` 0x4C9C70、`CompletedProduction` 0x4CA1A0）
记录的调用者集中在**同一个函数**（0x4501B4 / 0x450381 / 0x45039F），反汇编该段得到原版顺序：

```asm
; esi = 生产建筑（BuildingClass*）, edi = 要生产的类型, ebx = 0
0045036C  push 0x74                ; sizeof(FactoryClass)
0045036E  call 0x7C8E17            ; 分配
0045037C  call 0x4C98B0            ; FactoryClass 构造（我们探针看到 caller=0x450381）
00450387  mov  [esi+0x524], eax    ; 存进"建筑的" Factory 字段（YRpp BuildingClass::Factory）
00450395  push ebx                 ; shouldQueue = false
00450396  push [esi+0x21C]         ; pOwner = building->Owner
00450397  push edi                 ; pType
0045039A  call 0x4C9C70            ; FactoryClass::DemandProduction(pType, owner, false)
004503AD  call 0x4CA160            ; 取费用
004503B9  call 0x4FF540            ; 房扣费（ecx = owner）
004503C5  call 0x4C9EA0            ; FactoryClass::Unsuspend(false) —— 真正开工
```

**生产/放置已打通（2026-10-13 实测，含证据）**

`produce`（opcode 5）+ `place`（opcode 6）走通原版路径，单实例、`Barrel.mmx`、`Seed=4242`：

| 阶段 | 命令 | 日志/观测证据 |
|---|---|---|
| 展开 | `deploy`(opcode 4, MCV) | `buildings 0→1`，实体 146 = Allied Construction Yard |
| 排产 | `produce`(opcode 5, `Allied Power Plant`) | `produce: new FactoryClass … on Allied Construction Yard`；`DemandProduction(queue) -> 1`；`obj=…`（建筑实例即刻创建、处于 limbo） |
| 推进 | `step(300)` | `prog=21`（建筑产线固定 54 步） |
| 放置 | `place`(opcode 6, 目标格) | `place: Allied Power Plant -> cell (79,122)`；`buildings 1→2`；实体 147 hp=750 |
| 稳定 | `step(300)` 后再看 | `buildings=2 money=9355 power=200/0` —— **钱按造价扣 645、电力 +200，建筑不被清掉** |

关键点：**放置必须在工厂存活时做**（生产完成约在 54 步），落地后立刻把工厂从"生产中"状态释放
（`pF->Object = nullptr; pF->IsSuspended = true;`）——原版是在侧栏流程里做这件事；不做的话完成时产物会被生产管理逻辑清掉、钱也退回来（实测 `buildings 2→1 money 10000`）。

其余实测结论：
- `place` 的目标格用环形搜索 + `BuildingTypeClass::CanPlaceHere` 校验，避开占地冲突（`CanPlaceHere` 地址 `0x464AC0`）。
- 单元产线（兵营/兵工厂）同样按此顺序，但**不需要放置**（单位直接出现在建筑出口）。
- `FactoryClass::Array` 是全局工厂表；`BuildingClass::Factory`（偏移 0x524）是"这座建筑的工厂"。
- 命令环在开局时清零（共享内存跨进程存活，旧命令不得在新局重放）。

**挂钩约定（踩过坑）**：`DEFINE_HOOK` 的 size **必须正好落在指令边界**上——覆盖的前 N 字节若劈开一条指令，该函数一被调用就崩（实例：`0x4C9FF0` 前三条指令共 6 字节，用 5 会劈开 `8B F1`；改成 6 即正常）。
加挂钩前先用反汇编确认边界（`.local/tools/xd.py <VA> <len>`）。

**要点**：原版并不调用某个"BeginProduction"入口；它是**在第一次排产时就地新建 `FactoryClass` 并挂到 `BuildingClass::Factory`**，
再 `DemandProduction` + `Unsuspend`。因此 `produce` 命令按同一顺序实现（`GameCreate<FactoryClass>` → 设 `Owner` → 写 `pBld->Factory` → 补 `FactoryPlants` → `DemandProduction` → `Unsuspend`），
不再用 `GetPrimaryFactory` 去猜（那条路必然找不到工厂，因为对象此前根本不存在）。

**更早的阻塞记录（已被上面取代）**：`produce` 走到工厂判定时返回 `err=9`。诊断日志（`produce-miss`）显示：
建造厂 `Type->Factory=7`（= `AbstractType::BuildingType`）与目标 `whatami=7`、`naval=0` **完全匹配**，但该建筑的 **`BuildingClass::Factory` 指针为 NULL** —— 即原版在我方路径下尚未为该生产建筑建立 `FactoryClass` 实例（正常游戏流程里由建造完成/侧栏排产触发）。
下一步可选：(a) 等待建造完成状态后再试（已验证 13 游戏秒仍为空）；(b) 查找侧栏点击进生产时调用的入口函数；(c) 自行 `GameCreate<FactoryClass>` + `HouseClass::SetPrimaryFactory`（需确认构造参数）。

## 第 4 日：无画面运行（headless）

配置：`SPAWN.INI [Settings] Headless=1`；启动参数加 `-noaudio`（游戏自带开关，关闭音频）。

实现（DLL 内）：
1. 隐藏游戏主窗口：窗口类名就是那条 AppMutex GUID 字符串 `29e3bb2a-…`，`FindWindowA(className, nullptr)` → `ShowWindow(SW_HIDE)`（找不到则下一帧重试）。
2. 每帧强制 `Game::IsFocused = true`（0xA8ED80），避免隐藏后因失焦而暂停。

**实测（2026-10-13）**
- `MainWindowHandle=0`、窗口标题为空 → **无可见窗口**；进程 `Responding=True`。
- 对局逻辑持续运行：帧号 17k+ 持续推进，实体表 151 条，房屋 3 个。
- **隐藏窗口下命令与观测照常**：命令单位 141 从 (74,118) 移动到 (79,120)，精确抵达、`cmd_err=0`。

**未完成（下一轮继续）**：真正的"跳过绘制"。仅隐藏窗口**不降低 CPU**（自走 2.19–2.44 s/3 s ≈ 0.73 核/实例），说明绘制调用仍在执行。
难点与候选路径：`TacticalClass::Render`（0x6D3D10）是**虚函数**（无 `E8 rel32` 直接调用点），直接在函数入口打 `ret` 需先确定其栈清理约定（`ret N`）；或改为在主循环里跳过虚调用序列；或退一步先砍显示提交（`DSurface::Blit_Clip` 0x4BB1FE，生态已验证的做法）。注意 plan.md 的提醒：**跳过绘制前要确认绘制流程里没有夹带动画推进/对象更新/随机数**。

**踩坑记录（共享内存布局必须单一来源）**：本轮发现 Python 侧把 `obs_house_count` 排在了类型数组之前，而 DLL 里它在 `types[512]` 之后——导致探针读到的"房屋数"其实是类型哈希。教训：`ObsBlock`/`CtrlBlock` 的字段顺序只能用一处定义（目前以 DLL 为准 + 工具同步），任何字段调整都要同时改 `tools/yr_observe.py`、`tools/yr_cmd.py` 并做一次往返验证；magic/version 是唯一的自检手段。

## 八实例 + 跳过绘制（2026-10-13 03:00 前后实测）

8 实例全部 `SkipRender=1 + Headless=1`，错峰 9 s 启动：

| 指标 | 数值 |
|---|---|
| 存活 | 8/8 |
| 每实例帧率 | **48–57 帧/秒**（与"绘制开启"时的 ~60 帧/秒几乎相同） |
| 总 CPU | **0.81 核**（5 s 窗口 4.06 s） |
| 每实例 CPU | 8–28 s 累计（新起的实例更低） |

**结论（重要）**：单实例跳过绘制能把主循环从 338 帧/秒推到 **3193 帧/秒**，但**八实例并发时每实例仍只有 ~50 帧/秒，且总 CPU 不变**——说明**八实例场景下的瓶颈不是绘制**（CPU 只用了 0.81/16 核），而是某种全局节流（呈现/计时/调度层面的 pacing）。
后续若要提高多实例吞吐，应从这里查（例如 cnc-ddraw `maxfps`、游戏的 `GameSpeed`/计时器节流），而不是继续优化绘制路径。

## 八实例驻留实测（第 5 日，第 2 次：20 分钟）

`scripts/soak8.ps1`（错峰 10 s 启动 → 每分钟采样 → 结束按路径清理），2026-10-13 02:10–02:32：

| 采样 | 结果 |
|---|---|
| 全部 21 次采样 | **alive=8/8、inmatch=8、distinct_matches=8**（零串局、零掉线） |
| 内存 | 1128 → 1136 MB（8 实例合计，几乎无增长） |
| 帧号 | 单调推进，末次 `frames=64582..78320` |
| 系统空闲内存 | 11.9 GB |

结论：**20 分钟连续驻留无漂移**；计划要求的"持续一小时"尚未跑满（下次可后台跑 60 分钟）。

## 八实例实测（第 5 日，第 1 次）

配置：`Headless=1`、`AIPlayers=0`、`UnitCount=10`、`Barrel.mmx`，8 个实例各自独立目录（硬链接共享只读资源）。
启动方式：每实例 `Syringe.exe gamemd.exe -i=yr_hook.dll --handshakes --detach`，**错峰 10 s**（AutoPlayMutex 会串行化并发启动，最多等待 30 s）。

实测（2026-10-13）

| 指标 | 数值 |
|---|---|
| 存活并进入对局 | **8/8** |
| 互不相同的 `match_id` | **8/8**（零串局） |
| 每实例内存 | ≈165–177 MB（合计 **1.33 GB**） |
| 总 CPU（8 实例同时自走） | **0.81 核**（5 s 窗口内 4.05 s CPU 时间） |
| 单实例循环速率（8 实例并发时） | ≈**60 帧/秒**（单实例独占时可达 250–1000 帧/秒，差异来自并发下的总量守恒与 cnc-ddraw 的 `maxfps` 节流） |
| 全 8 局进入对局耗时 | 错峰启动 80 s + 启动后约 60–90 s |
| 磁盘占用 | 8 实例合计仅比基准多约 160 MB（资源硬链接） |

注意：本次为"能否八局隔离运行"的冒烟结论；计划里第 5 日的完整验收还包含**持续一小时**、**每实例重开 100 次**、**双智能体完成采矿/建造/生产/攻击/胜负闭环**、**绘制开/关的逐帧对照**，以及更规范的吞吐报告（当前速率受 cnc-ddraw `maxfps` 节流影响，需要在报告里标注输入场景）。

## 跳过绘制（无图像的核心，2026-10-13 达成）

**做法**：`TacticalClass::Render`（0x6D3D10）**不是虚函数**——全二进制有 3 个直接调用点（0x4F44DF / 0x4F44F4 / 0x4F4515），调用形态为
`mov ecx,[0x887324]; push arg×3; call 0x6D3D10`，即 `__thiscall`（被调方清 12 字节栈）。
因此把入口 3 字节改成 `C2 0C 00`（`ret 12`，另 2 字节 NOP），**先校验原 prologue `81 EC F4 00 00` 再写**。
配置：`SPAWN.INI [Settings] SkipRender=1`（`instance_deploy.ps1 -SkipRender 1`）。

**实测收益（单实例，Barrel.mmx，Headless=1）**

| 模式 | 主循环帧率 | CPU / 6 s | 每帧 CPU |
|---|---|---|---|
| SkipRender=0 | 338 帧/秒 | 2.66 s | 1.31 ms |
| **SkipRender=1** | **3193 帧/秒**（×9.4） | 4.72 s | **0.25 ms**（÷5.3） |

逻辑与命令不受影响：帧号持续推进、`in_match=1`、移动命令 `cmd_err=0` 且单位按命移动。

**确定性对照的拦路石（2026-10-13 实测）**：即使把 `Seed=4242` 正确写进 `[Settings]`（日志确认 `Seeds=4242`），**开局后观测到的 `Game::Seed` 仍是别的值**（两次运行分别 50753921 / 50805406，互不相同）——说明**游戏在场景装载期间自己重新播种**。
因此"同种子两次运行状态一致"目前不成立，逐帧对照也就无从比对（出生点、初始随机都不同）。
两条后续路线：(a) 在游戏重新播种之后（`StartScenario` 返回后）再写 `Game::Seed` 并重调 `Game::InitRandom()`，把播种点钉死；(b) 找到游戏重新播种的调用点并 hook 它。
在此之前，绘制开/关的一致性只能靠"桩函数只做 ret、函数体完全不执行"这一结构事实来论证。

**固定种子：两次修正，第一次的证据不成立（2026-10-13）**

第一版结论（"两次运行初始位置一致 ⇒ 确定性到手"）**是误判**：出生点来自地图的 `[Multi1] SpawnLocations`，与随机数无关。
按步推进协议（开局前冻结、逐帧 step 到同一对局帧）暴露真相：**同配置两次运行在帧 2 随机数状态就不同**
（`rng=(70,173)` vs `(102,205)`；实体数/编号/坐标则完全一致），且日志里**没有** `seed: forced ...` 那行。
→ 钉在 `0x5C489C` 的"跳过 `Game::InitRandom`"钩子**从未触发**（直进场景路径不经过它），局内随机数一直由游戏按时钟播种。

**现用做法（覆盖所有播种点）**：钩 `Randomizer` 构造函数入口 **`0x65C6D0`**（size 5），把**栈上的种子实参**改成 `Seed`。
反汇编依据：构造函数用 `mov ebp,[esp+0x28]` 从栈上取种子，即函数入口处的 `[esp+4]`（`__thiscall`，1 个栈参数）——
因此在入口用 `R->Stack<DWORD>(0x4, seed)` 改写即可，且对 `ScenarioClass::Random` 与 `Randomizer::Global` 同样生效
（后者在我们读到配置之前就已构造，`g_fixedSeed=0` 时不受影响）。

**绘制开/关对照协议（固定下来，2026-10-13）**

1. 探针必须**先于游戏启动**：否则暂停帧随模式差 3 倍（实测 `SkipRender=0` 停在第 13831 帧、`SkipRender=1` 停在第 42017 帧），检查点全被跳过。
2. 控制块一出现就 `paused=1, steps=0`，用 `step` 推进到**同一对局帧**。`0xA8ED84`（`Unsorted::CurrentFrame`）在开局前恒为 0，
   所以帧号就是**对局帧号**；早期用"同一绝对帧"做的比对因此无效（绝对帧相同 ≠ 对局帧相同）。
3. 每个检查点比较**关键状态**（资金、三类单位计数、全部实体的 id/类型/房号/lepton 坐标/血量/目标）与**随机数状态**（`rng1`/`rng2`，见下文观测块 v3）。
4. 必须有**同模式对照**（同一模式跑两次）：只有同模式两次也逐帧一致，跨模式差异才能归因于"跳过绘制"。

**绘制开/关对照结论（2026-10-13，通过）**

协议：探针先行 → 开局前冻结 → 逐帧 step 到同一对局帧 → 比较关键状态 + 随机数状态；含同模式对照。

| 运行 | 帧 1 | 帧 2 | 帧 30 | 帧 1000 | 帧 20000 | 命令序列后 (+900 帧) |
|---|---|---|---|---|---|---|
| `SkipRender=0` | `56c40777…` | `e9843e00…` | `22af8296…` | `b41410de…` | `e4c72c82…` | `0cd981ea…` rng=(84,187) |
| `SkipRender=1` | `56c40777…` | `e9843e00…` | `22af8296…` | `b41410de…` | `e4c72c82…` | `0cd981ea…` rng=(84,187) |
| `SkipRender=1`（同模式复跑） | 同上 | 同上 | 同上 | 同上 | 同上 | — |

随机数状态亦逐帧一致（帧 2 `(102,205)`、帧 20 000 `(100,203)`）；命令为"移动实体 141 (74,118)→(79,120)"，`cmd_err=0`。
→ **同地图、同种子、同命令序列下，绘制开/关的关键状态与随机数状态逐帧一致**，计划第 4/5 日的这一验收项成立。

**观测口径：全知 vs 玩家可见（2026-10-13）**

同一个布局有两个口径，用 `version` 区分：**3 = 全知**（调试/对照），**4 = 玩家可见**（训练默认口径，`SPAWN.INI [Settings] ObsFilter=1`）。
过滤规则：非本机玩家的实体只在 `TechnoClass::DiscoveredByCurrentPlayer` 为真时上报（隐藏单位、未探明区域不外泄）；
非本机房的资金/电力/各类计数一律给 `-1`（未知），只有 `defeated` 是公开信息。

**观测块 v3（2026-10-13）**：新增 `rng1`/`rng2`（`ScenarioClass::Random.Next1/Next2`，YRpp `Randomizer` 偏移 218+4/218+8）；
布局任何变更都要**同时**改 `native/yr_hook/yr_hook.cpp`（`ObsBlock`）、`tools/yr_observe.py`（`HEADER`）、`.local/tools/render_compare.py`（`OHDR`），并递增 `version` 供训练侧自检。

## 开场动画与"意外全屏"的规避（用户反馈驱动，2026-10-13）

现象：拉起的游戏会**播开场动画**，并且**显示模式会从窗口化变成全屏**（独占全屏会打断用户桌面）。

三条处理（按安全性排序）：

1. **影片包置空（推荐，生态已验证）**：CnCNet 参考安装里的 movies01.mix / movmd03.mix 都是 **0 字节**，心灵终结的 movmo03.mix 同样如此——"置空影片包跳过开场动画"是社区通行做法（单靠 [Intro] Play=no 不足以消除用户看到的开屏动画）。
   现成脚本：scripts/disable_movies.ps1 -GameDir <目录> [-WhatIf|-Restore]：把影片包**移动**到 <目录>.movies_backup 再建 0 字节同名文件，可一键还原；theme*.mix（配乐）不在默认列表内。
   我们在**实例目录**里照做：先 `Remove-Item` 断开硬链接，再新建空文件（**绝不能就地写入**，否则会改到基准副本与原版安装；已实测原版 `movies01.mix` 357 MB / `movies02.mix` 304 MB 保持原样）。
   该步骤已进入 `scripts/instance_deploy.ps1`（默认执行，`-KeepMovies` 可关闭）。
2. **打开 YR 自带的窗口化键**：`RA2MD.INI [Video] Windowed=True` + `NoWindowFrame=True`（CnCNet 安装即如此），与 cnc-ddraw 的 `ddraw.ini [ddraw] windowed=true` 形成双保险。
3. **已对原版安装实施**（2026-10-13，用户同意）：`E:\RA2YR` 的 movies01/02、movmd03 已置空（分别 340.9 / 290.1 / 375.9 MB 移入 `E:\RA2YR\.movies_backup\`），可 `-Restore` 还原。逻辑与资源读取不受影响，仅去掉视频。
4. **真正去掉"开机 logo"的补丁（2026-10-13 实测有效，已默认开启）**：用户看到的开屏画面其实是 **EA/WW 的 logo 过场**（静态图，不是影片包里的视频，所以置空影片不掉）。
   生态做法 `InitGame_SkipLogoAndLoadScreen`：**0x52C5E0 → 0x52C5F8**（`SkipLogoLoad=1`，`SPAWN.INI [Settings]`）。
   实测：t=4s 抓窗口**不再出现 EA GAMES logo**，直接进入载入画面；进局正常（frame 9.4 万）、固定种子 4242、命令精确执行、跳过绘制生效。
   注意两个易踩点：(a) 可选补丁必须在**配置读取之后**的安装点（0x6BD7CB）打，不能在 ExeRun；(b) `0x52CB50`（InitIntro 分支）单独打**不会**去掉 logo，实测仍显示 EA logo——真正起作用的是 0x52C5E0。

5. **不要用的做法**：生态给出的"跳过 Intro 分支"补丁 `0x52CB50 → 0x52CB6E`。本机实测**直接导致游戏起不来**（`yr_hook.log` 只留下 `ExeRun: patches APPLIED`，此后无任何 hook 命中）——与调研结论"该地址不是函数入口、只是函数体内一块"一致，已从补丁表移除。

**实测（2026-10-13 02:40）**：影片包置空 + 窗口化键生效后——启动到进局 ~25 s（此前 30–45 s，且会播片）；窗口实测 **654×518**（屏幕 2048×1280）→ **窗口化确认**；`yr_hook.log` 记录 `headless: own window hidden (hwnd=0x002B11AE)`（Headless=1 时进局后自动隐藏）。

**运维经验**：AutoPlayMutex 会卡住"第 9 个"实例（8 个在跑时新实例长时间停在启动阶段、无窗口、`WinMain_LoadSettings` 不命中）。实例必须**分批错峰**启动，不要并发拉起。

## 观测到的启动时序（实例可用性判据）

示例（inst01，800x600 窗口化）：进程创建 → 主菜单可渲染约需 **25–30 s**（此前窗口客户区为全黑，属正常加载阶段，不是故障）。
等待 30 s 再判定实例状态；判定手段：`Get-Process` 的 `MainWindowTitle/Responding` + `tools/capture_window.ps1` 抓窗口画面。

## 运行方式（当前）

`tools/yr_launch.py`：`CreateProcess(CREATE_SUSPENDED)` → 逐项校验 `expect` → 写入补丁 → `ResumeThread`；任何签名不符即终止且不启动。
`tools/win_debug_probe.py`：最小 Win32 调试探针（无第三方依赖），记录模块加载、一/二次异常、线程、退出码，并支持 API 断点与 `ExitProcess` 栈回溯——这是后续"挂钩签名验证"的基座。
