# 暂停功能：引擎自带暂停的定位、暴露与实测耗时（2026-10-14）

问题：**把游戏的暂停功能拉出来，并测一次暂停 / 取消暂停要多久。**

结论先说：引擎自带的暂停已经拉出来、可从训练通道调用（`PauseEngineMode=1`）；它本身**极便宜**（调用 30–50 µs、约 0.1–0.7 ms 生效），但**代价在暂停期间**——引擎暂停只跳逻辑、不跳主循环，单核会空转烧掉 74–81%；我们既有的跳帧暂停只有 0.8–2.3%。所以出厂默认仍是跳帧暂停，引擎暂停作为可选项。

## 1. 实测数据

环境：原版 1.001 实例 `.local/instances/inst09`，地图 `Barrel.mmx`，`Headless=1`、`SkipRender=1`、`GameSpeed=0`，自由运行 **≈4100–4900 帧/秒**（帧周期 0.205 ms）。计时用 `QueryPerformanceCounter`（µs 级）。

### A. 引擎暂停函数本体（自测 3 轮，游戏主线程内计时）

| 项 | 第 1 轮 | 第 2 轮 | 第 3 轮 |
|---|---|---|---|
| 暂停调用 `PauseGame(0)` | **41.1 µs** | **32.1 µs** | **32.2 µs** |
| 生效延迟（请求 → 主循环进入暂停态） | **0.667 ms** | **0.385 ms** | **0.387 ms** |
| 暂停期间引擎帧号 `0xA8ED84` | 120 → 120（**冻结**） | 121 → 121 | 122 → 122 |
| 取消暂停调用 `UnpauseGame()` | **47.5 µs** | **45.7 µs** | **51.6 µs** |
| 恢复延迟（调用 → 第一个跑完的帧） | **1.784 ms** | **1.709 ms** | **0.911 ms** |
| 恢复后帧号增量 | +1 | +1 | +1 |

即：**暂停 ≈ 0.4–0.7 ms 生效，取消暂停 ≈ 0.9–1.8 ms 恢复**；函数自身开销几十微秒（相对一帧 0.2 ms 可忽略）。

### B. 训练侧往返（写共享内存 → 游戏实际停/动，5 轮）

| 模式 | 暂停：请求 → 最后一个跑完的帧 | 恢复：请求 → 下一帧 | 计数冻结 |
|---|---|---|---|
| 跳帧暂停（默认 `PauseEngineMode=0`） | 0.101 / **0.124** / 1.589 ms | 1.073 / **1.897** / 3.327 ms | `frames_ran` 与 `current_frame` **双双冻结** |
| 引擎暂停（`PauseEngineMode=1`） | 0.000 / **0.121** / 1.040 ms | 0.540 / **0.665** / 1.654 ms | 同上 |

（min / 中位 / max；`frames_ran_after_pause_req` 为 0–1 帧，即请求后最多再跑完一帧就停住。）

### C. 暂停期间的 CPU（保持暂停 2 秒，进程 CPU 时间增量）

| 模式 | CPU | 机制 |
|---|---|---|
| 跳帧暂停（默认） | 0.016–0.047 s / 2 s = **0.8–2.3% 单核** | 暂停路径自带 `Game::CallBack() + Sleep(1)` |
| 引擎暂停 | 1.484–1.625 s / 2 s = **74–81% 单核** | 引擎暂停只跳逻辑，主循环仍以 **7.5k–12.8k 次/秒**空转 |

## 2. 引擎暂停长什么样（地址与机制，均有反编译证据）

| 项 | VA | 说明 |
|---|---|---|
| `PauseGame`（时长版） | **0x684060** | `__fastcall`，`ECX` = 时长（**秒**）；`0` = 不定时，等 `UnpauseGame` 释放。内部：`Scenario[+0x620] = timeGetTime()>>4`、`Scenario[+0x628] = 秒×60`、`Scenario[+0x630] = 1`（定时暂停），最后 `Scenario[+0x62C]++` |
| `UnpauseGame` | **0x684180** | `Scenario[+0x62C]--`；**减到 0** 才真正恢复：`Scenario[+0x35A2]=0`、`0xA8ED9C=0`、修正 `Scenario[+0x614]` 计时 |
| 主循环 | **0x55D360**（本 DLL 帧起点钩子所在入口） | `if ((`0xA8B238`==0 或 ==5) && Scenario[+0x62C]!=0) { 泵消息 + 绘制; return; }` ⇒ **整帧逻辑被跳过** = 引擎的暂停 |
| `ScenarioClass::Instance` | **0xA8B230**（指针） | `+0x62C` 暂停引用计数（**可重入**）、`+0x620/+0x624/+0x628/+0x630` 定时暂停字段、`+0x614/+0x61C` 已用计时器 |
| `0xA8B238` | `SessionClass::Instance.MPGameMode`（YRpp 头 `DEFINE_REFERENCE(SessionClass, Instance, 0xA8B238u)`） | 主循环只在它是 **0 或 5** 时走暂停跳帧；实测我们的遭遇战实例 = **5**（日志 `mode@0x00A8B238=5`）✅ |
| 计时器 `FUN_006c8c40` | **0x6C8C40** | 反汇编只有两条指令 `call [0x7E1530]; shr eax,4` = `timeGetTime() >> 4`（16 ms tick）⇒ `PauseGame(N)` 的 N 单位 = 秒（N×60 tick × 16 ms ≈ N 秒） |

**谁在用它（4 个调用点）**

- `TActionClass::Execute`（0x6DD8B0）`case 0x6E` —— 地图触发器动作 **`Pause game`（0x6E）**：`mov ecx,[esi+0x90]; call 0x684060`，即**动作参数就是暂停秒数**；
- `0x6E4086`（YRpp 名 `ACTION_FUNC(PauseScenarioFor, 0x6E4080)`）—— 同一形态，参数同样取 `[+0x90]`；
- `FUN_0053B560`（0x53B612，`xor ecx,ecx` → 不定时）—— **失焦自动暂停**；恢复焦点时在 0x53B6E6 调 `UnpauseGame`；
- `FUN_006579e0`（0x657CA0 / 0x657CC8）—— **雷达影片播放期间暂停**，影片结束恢复（字符串 `Radar: Movie full redrawn / Next movie / Movie done`）。

**另一个同名家族（不是我们用的那个）**：`ScenarioClass::PauseGame()` / `ResumeGame()` = **0x683EB0 / 0x683FB0**（YRpp 声明），唯一调用者是 `FUN_0048C8B0`（主菜单/ESC 菜单路径）：它会停音乐、改显示状态、打印 `Paused ElapsedTimer = %ld` / `Resume ElapsedTimer = %ld`。因为**不写 `+0x62C`**，它不会让主循环跳帧——在"循环驱动"的无窗口流程里不能当暂停用。

## 3. 怎么用

```ini
; 游戏目录 RA_r.ini 或实例 SPAWN.INI 的 [Settings]
PauseEngineMode=0       ; 1 = 控制通道 paused=1 改用引擎自带暂停（0x684060 / 0x684180）；0 = 默认跳帧暂停
PauseTest=0             ; >0 = 自测 N 轮"引擎暂停 + 取消暂停"并把耗时写进 yr_hook.log
PauseTestHoldMs=400     ; 自测每轮保持的墙钟毫秒
```

```powershell
# 部署时传参（脚本已支持）
pwsh scripts\instance_deploy.ps1 -InstanceDir .local\instances\inst09 -Scenario Barrel.mmx `-Headless 1 -SkipRender 1 -PauseTest 3 -PauseTestHoldMs 400 -PauseEngineMode 0`

# 训练侧往返延迟（暂停/恢复各 5 轮，输出 min/中位/max）
py -3 tools\pause_latency.py --instance .local\instances\inst09 --cycles 5 --hold-ms 300

# 常规暂停 / 恢复 / 按步（沿用既有通道）
py -3 tools\yr_control.py --instance .local\instances\inst09 pause
py -3 tools\yr_control.py --instance .local\instances\inst09 resume
py -3 tools\yr_control.py --instance .local\instances\inst09 step --frames 4 --wait
```

自测日志长这样（`yr_hook.log`）：

```
pause: ENGINE pause (selftest): call=32.1 us, Scenario+0x62C=1, mode@0x00A8B238=5
pause-test: EFFECT - 0.385 ms from request to first paused loop iteration (framesRan=121, gameFrame=121)
pause-test: HOLD 400 ms, 3008 loop iterations while paused (7518 iter/s); gameFrame 121 -> 121 (FROZEN), frameEnds while paused=3009, Scenario+0x62C=1
pause: ENGINE unpause (selftest): call=45.7 us, Scenario+0x62C=0
pause-test: RESUME - 1.709 ms from unpause call to first completed frame (framesRan=122, delta=1)
```

## 4. 判据与陷阱（都踩过）

1. **`frames_ran` 只在"真正跑完一帧游戏逻辑"时 +1**：引擎暂停期间主循环仍会走到帧尾（实测 7.5k–12.8k 次/秒，`frameEnds while paused=3009`），照数会制造"暂停了帧号还在涨"的假象。现在按 `Scenario[+0x62C] > 0` 门控——顺带把**脚本暂停 / 影片暂停 / 失焦暂停**也一并按住了。修前实测 `frames_ran=361040` vs `current_frame=156669`（2.3 倍失真），修后两者一致。
2. **日志是滚动环形缓冲**（`g_log[32768]`，满了丢最旧一半）：自测第一版在暂停期间每帧打一行 `WARN`，3000+ 行直接把关键行挤掉（日志开头整段消失）。现改为计数上报。
3. **引擎暂停不省 CPU**：暂停路径没有 `Sleep`，一个核会被吃满到 74–81%。要跑 8 实例继续用默认跳帧暂停（0.8–2.3%）。
4. **延迟 ≈ 一个帧周期**：本例 0.2 ms/帧（SkipRender=1 + GameSpeed=0，≈4900 帧/秒）；开绘制（≈340 帧/秒）时对应量级 ≈3 ms。暂停/恢复本身不是瓶颈，帧边界才是。
5. **引擎暂停是引用计数**：连续两次 `PauseGame` 后必须 `UnpauseGame` 两次才恢复；`PauseGame(N)` 带时长时会由主循环自己到期释放（`+0x630` 定时标志）。我们一律用 `PauseGame(0)` + 显式释放，避免和游戏自己的暂停叠加。

## 5. 证据来源

- 反编译：`.local/ghidra_funcs_pause*.txt`（Ghidra 12.1.4，命令见 [ghidra-workflow.md](ghidra-workflow.md)）：`TActionClass::Execute` 0x6DD8B0、主循环 0x55D360、`PauseGame` 0x684060、`UnpauseGame` 0x684180、`PauseGame/ResumeGame` 0x683EB0/0x683FB0、影片暂停 0x6579E0；
- 交叉印证：YRpp 头（`.local/analysis/_src/yrpp/`）给出 `ScenarioClass::PauseGame/ResumeGame`、`SessionClass::Instance = 0xA8B238`、`Action::PauseGame = 0x6E`；
- 运行证据：`.local/evidence/pause_test.log`（第一轮，含日志滚动事故）、`.local/evidence/pause_test2.log`（修好后完整数据）。
