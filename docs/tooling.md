# 工具与操作约定（原版改造实操手册）

本文只记录"以后一定会再用到、且踩过坑"的东西：脚本入口、布局真源、以及会让人白跑一轮的陷阱。
架构与地址结论见 [architecture.md](architecture.md)，阶段进度见 [roadmap.md](roadmap.md)。

## 1. 常用入口

| 目的 | 命令 |
|---|---|
| 装配实例（拷贝 SyringeEx+DLL、写 SPAWN.INI、影片置空） | `pwsh scripts/instance_deploy.ps1 -InstanceDir .local/instances/instXX -Side 2 -Color 7 -Scenario Barrel.mmx -AIPlayers 0 -HumanHouses 1 -UnitCount 4 -Headless 1 -SkipRender 1 -Seed 4242 -SkipLogoLoad 1 [-NoWindow 1 -NoSound 1] [-ProbeBeginProd 1] [-ShortGame 1]`

`-NoWindow` / `-NoSound` 缺省**跟随 `-Headless`**（Headless 实例默认既无窗口也无声音）；要硬件解码/录音、或想看到窗口时显式给 `-NoWindow 0 -NoSound 0`。`-NoSound 1` 还会把实例 `RA2.INI`/`RA2MD.INI` 的 `[Audio]` 三个音量写 0（引擎启动时会按 INI 设自己的音量，只挡设备可能晚一拍）。 |
| 启动实例 | `Start-Process (Join-Path $inst 'Syringe.exe') -ArgumentList 'gamemd.exe','-i=yr_hook.dll','--handshakes','--detach' -WorkingDirectory $inst` |
| 观测 | `py -3 tools/yr_observe.py --instance .local/instances/instXX [--entities]` |
| 命令 | `py -3 tools/yr_cmd.py --instance … move/attack/stop/deploy/produce [-p1 … -p2 …]` |
| 暂停/推进 | `py -3 tools/yr_control.py --instance … pause/resume/step N` |
| 按步对照（绘制开/关、确定性） | `pwsh scripts/step_compare.ps1 -Instance inst09 -Modes '0,1' -Tail step`；实现 `.local/tools/render_compare.py` |
| 生产/放置闭环 | `pwsh scripts/loop_test.ps1 -Want 'War Factory' -Unit 'Grizzly Battle Tank'` |
| 双受控玩家交战 | `pwsh scripts/combat_test.ps1`（内部 `HumanHouses=2` + `ShortGame=1`） |
| 八实例驻留 | `pwsh scripts/soak8.ps1 -Minutes 60`（每 5 轮采样做一次命令隔离探针） |
| 停止（按路径校验，绝不按进程名） | `py -3 tools/yr_stop.py --instance …` |

## 2. 观测/控制块布局：唯一真源

布局三处必须一致：`native/yr_hook/yr_hook.cpp` 的 `ObsBlock`/`CtrlBlock` ↔ `.local/tools/ra_layout.py` ↔ `tools/yr_observe.py`。
改字段就**递增版本号**（当前 obs `version=3`），训练侧读到不认识的版本要告警。
历史教训：`obs_house_count` 曾在两端顺序不同，所有工具静默读错位。

## 3. 会白跑一轮的陷阱

1. **帧号语义**：`0xA8ED84` 在开局前恒为 0 ⇒ 帧号就是**对局帧号**；对照必须钉在"同一对局帧"，不是同一墙钟时刻。
2. **探针必须先于游戏启动**：否则暂停帧随模式差 3 倍（实测 SR=0 停在第 13 831 帧、SR=1 停在第 42 017 帧），检查点全被跳过。
3. **同模式对照是必需的**：同一模式的两次运行也要逐帧一致，跨模式差异才能归因于"跳过绘制"。
4. **确定性靠 `Randomizer` 构造函数钩子**（`0x65C6D0`，改栈上种子实参）；钩 `0x5C489C` 的"跳过 `Game::InitRandom`"在直进场景路径**不会触发**。
5. **挂钩 size 必须落在指令边界**：`0x4C9FF0` 用 5 会劈开 `8B F1`，调用即崩；用 `.local/tools/xd.py <VA> <len>` 先看字节。
6. **`E8` 后面是 rel32**：扫描调用点要解码相对位移（`.local/tools/callers.py <VA>…`），按绝对地址搜会得到"0 个调用点"的假结论。
7. **命令环跨局存活**：控制块是共享内存，`cmd_write/cmd_done` 必须在开局时清零，否则旧命令会在新局重放。
8. **`Start-Process -ArgumentList` 不会自动加引号**：带空格的参数会被拆成多个 argv（`'War Factory'` → `War` + `Factory`）。要显式加引号。
9. **Python 输出重定向要 `PYTHONUNBUFFERED=1`**：否则进程被超时杀掉时缓冲区丢失，看不到任何输出。
10. **别把脚本命名成 `dis.py`**：会遮蔽标准库 `dis`，capstone 的 `import inspect` 随之炸掉。
11. **`.local` 是 git-ignored**：`rg` 默认不搜进去，找 `.local/tools/*.py` 里的布局定义要显式给路径或加 `-uu`。
12. **绝不在有 `gamemd.exe` 运行时启动新实例**：用户自己的游戏以管理员完整性持有 AutoPlayMutex/AppMutex；所有测试脚本先做占用检查再启动。


## 5. 长测配置经验（2026-10-13）

- **驻留测试不要开 AI 对手**：`AIPlayers=1` 且我方挂机时，8 个实例会在约 10 分钟内全部 `defeated=1`、对局结束、帧号停住（进程还活着但不再推进）。
  要做"持续运行一小时"就设 `AIPlayers=0`；要测交战就单独跑交战脚本。
- **重开循环的等待窗口要留够**：8 实例错峰启动期间 CPU/磁盘争用明显，16 s 的进局等待会失败（表现为 `NO MATCH`）；实测 50 s 稳定。
  另外进程被杀后系统级命名互斥体回收有一小段延迟，循环里停止后要 `Start-Sleep` 数秒再启动下一个实例。
- **命令隔离探针**：逐实例暂停 → 下令 → 按步 150 帧 → 验证位移 → 恢复；输出 JSON 便于日志比对（`.local/tools/soak_cmd.py`）。
  判据说明：`ok/err` 表示"命令是否被该实例接收并执行"（隔离性判据）；`moved` 只是"这 150 帧内是否位移"——长局里单位可能被堵住或目标格不可达，此时 `moved=false` 不代表通道异常（实测 24 万帧后部分实例出现此情况）。
- **短帧距对照有时序敏感性**：按步对照在**帧 1/5/20000 与长程哈希**上逐位可复现，但"暂停后头几帧"（帧 2，偶发帧 30/1000）会出现一次性的差异——机制是暂停生效前游戏可能已自行走了若干帧，短帧距会把这部分差异放大。**判据**：确定性结论看长帧距（≥1000）与"同模式两次运行 + 跨模式对照"的**成对一致**，不要只看帧 2。
- **隐藏窗口也能被截图抓到**：`PrintWindow` 对 `SW_HIDE` 的窗口照样返回画面。要验证"用户看不见"必须查 `IsWindowVisible`（`tools/window_state.ps1 -TargetPid N`）。
- **部署脚本写 INI 用 UTF-8 无 BOM**：模板注释是中文，早先 `-Encoding ASCII` 会把它们写成 `??????`（键值不受影响，但注释全废）。
- **共享内存残留**：实例重启后，新进程进局前仍能读到**上一局的快照**（对象不会被清除）。读数判定新局时必须用 `match_id` 变化来卡（`restart_loop.ps1` 已这么做）。
- **并发测试要用实例级守卫**：脚本里的"已有 gamemd 在跑就退出"必须按**本实例 exe 路径**过滤；用全局 `Name='gamemd.exe'` 时，任何长测都会把新测试挡在门外（踩过：soak/重开循环运行期间，交战脚本直接 ABORT）。
## 4. 验收协议（按步对照）

```text
探针先行 → 控制块一出现就 paused=1 → 逐帧 step 到检查点 →
比较：关键状态（资金/单位计数/全部实体 id-类型-房号-lepton 坐标-血量-目标）+ 随机数状态（rng1/rng2）
→ 同模式复跑一次作为对照 → 再跑命令序列（move/attack）后的状态
```

结论（2026-10-13）：`SkipRender=0` 与 `=1` 在帧 1/2/30/1 000/20 000 及"移动命令 +900 帧"后**哈希完全一致**。
