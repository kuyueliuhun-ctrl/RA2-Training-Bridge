# 一页报告 · RA2/YR + Mental Omega 自动化改造

**日期**：2026-10-14 ｜ **目标**：让原版与 MO 可无窗口、多实例、速度可控地跑起来，并把任务目标/触发器变成训练可读的结构化信号。

## 交付能力（五条）

1. **速度可控**：`GameSpeed` 可按参数强制（战役默认钉死固定档的问题已解决）；
2. **无窗口 / 无声音 / 无图形多实例**：MO 已接入既有拉起通道，8 实例部署就绪；
3. **任务与触发器可读**：任务信息（简报/胜负/变量）与地图触发器 → 双语结构化数据；
4. **Ghidra 反编译工作流**：4.8 MB 的 `gamemd.exe` 全量分析 170 秒，按地址批量反编译秒级返回；
5. **暂停可控**：引擎自带暂停（`PauseGame` 0x684060 / `UnpauseGame` 0x684180，引用计数）已可从训练通道调用，并实测耗时：**暂停 0.4–0.7 ms 生效、取消暂停 0.9–1.8 ms 恢复**。

## 补丁用法（注入 DLL `yr_hook.dll`）

**1) 放置与注入**——把 `yr_hook.dll` 放进游戏目录，用 Syringe 拉起：

```
原版：Syringe.exe gamemd.exe -i=yr_hook.dll --handshakes --detach
MO  ：Syringe.exe gamemd.exe -i=Ares.dll -i=Phobos.dll -i=yr_hook.dll --args="gamemd.exe -SPAWN -CD -SPEEDCONTROL -LOG"
```

（MO 必须带上自带的 Ares/Phobos，否则进不了对局；原版/ MO 的 `gamemd.exe` 在 `.text/.rdata/.data` 上逐字节相同，补丁地址通用。）

**2) 配置**——写游戏目录（或实例目录）的 `RA_r.ini`，优先于 `SPAWN.INI`，段名 `[Settings]`：

| 键 | 默认 | 含义 |
|---|---|---|
| `Headless` | `0` | `1` = 隐藏游戏窗口（`NoWindow`/`NoSound` 的缺省值跟随它） |
| `NoWindow` | 跟随 `Headless` | `1` = **窗口任何时刻都不出现**：导入表补丁摘掉 `WS_VISIBLE`、`ShowWindow` 一律转 `SW_HIDE`、`SetWindowPos` 去掉 `SWP_SHOWWINDOW`（无闪窗；载入画面那张窗口也不出现）。`0` = 正常显示 |
| `NoSound` | 跟随 `Headless` | `1` = **全程无声**：Bink 视频音轨不接（`BinkSetSoundSystem`/`BinkOpenDirectSound`/`BinkSetVolume`）、`DirectSoundCreate` 直接回 `DSERR_NODRIVER`（引擎按无音频设备运行）、引擎两个音频总开关一直为 0。`0` = 正常出声 |
| `HideUntilMatch` | `1` | `1` = 进局前隐藏窗口，进局立即显示（配 `Headless=0` 才能看到窗口） |
| `SkipRender` | `0` | `1` = 跳过战术视图绘制（速度提升最大的一项） |
| `SkipLoadingScreen` | `1` | `1` = 不绘制遭遇战载入画面 |
| `MuteAll` | `0` | `1` = 全程静音（含对局内） |
| `ForceGameSpeed` | `-1` | `-1` = 不干预（安全默认）；`0..6` = **每帧**把主循环速度字段钉在该档。战役模式默认钉死固定档，用这个夺回控制权 |
| `DumpScenario` | `0` | `1` = 开局打印任务信息（文件名/简报/胜负文本/非零全局·局部变量/EndOfGame）；`2` = 额外把本关事件与动作对象 dump 到 `yr_triggers.log` |
| `ObsFilter` | `0` | `1` = 观测只给"本机玩家可见"信息（隐藏单位/未探明区域/敌方经济不外泄，**训练默认口径**） |
| `Obs` | `1` | `1` = 写主观测段；`0` = **不建主段**，只写 72 B 存活段（§bridge-protocol 2.11；省内存/验证只读旁路） |
| `BuildScan` | `1` | 建造可用性查询开关：`0` = 关（`canbuild` 直接回 `-33`） |
| `BuildScanPerFrame` | `32` | `canbuild` 全表扫描每帧评估类型数（clamp 1..1024） |
| `ProducePrecheck` | `0` | `produce` 前是否做一次 `CanBuild` 前置查询（只为填 `pre_state`；**不是安全开关**，`produce` 本身危险，见 bridge-protocol §2.7） |
| `Seed` | `0` | `>0` = 固定随机种子（确定性对照用） |
| `PauseEngineMode` | `0` | `1` = 控制通道 `paused=1` 改用**引擎自带暂停**（`ScenarioClass::PauseGame` 0x684060 / `UnpauseGame` 0x684180）；代价：暂停期间单核 74–81%（默认跳帧暂停仅 0.8–2.3%） |
| `PauseTest` | `0` | `>0` = 自测 N 轮“引擎暂停 + 取消暂停”并把耗时写进 `yr_hook.log`（`PauseTestHoldMs` 控制每轮保持毫秒） |

**3) 读观测**：`py -3 tools\yr_observe.py --instance "<游戏目录>"` —— 读出帧号、实体目录（`类型哈希 数量 名字`）、控制块与玩家可见过滤后的状态。

**4) 注意事项**：MO 需**提权**启动；**先停游戏再改 `spawn.ini`**（游戏退出会重写它）；不要按进程名杀游戏（用 `VOLKNET-MO-Stop` 或仓库脚本）；`ForceGameSpeed=-1` 时不产生任何行为改变。

## 工具（`tools/`）

```powershell
# 触发器扒取：单图 Markdown/JSON，或多图批量（每图 CSV + 合并大 JSON）
py -3 tools\mo_triggers.py <地图> --out 报告.md --json 数据.json
py -3 tools\mo_triggers.py --all <地图目录...> --csv-dir out\csv --json-all out\all.json

# 暂停/取消暂停往返延迟（训练侧视角：写共享内存 → 实际停/动）
py -3 tools\pause_latency.py --instance .local\instances\inst09 --cycles 5 --hold-ms 300

# MIX 归档：列表 / 按内容查找 / 导出成员
py -3 tools\mix_reader.py probe|list|find|extract <mix> [参数]

# Ghidra 批量反编译（先全量分析一次，之后 -noanalysis 秒级）
& '<ghidra>\support\analyzeHeadless.bat' ghidra_proj RA_r -process gamemd.exe -noanalysis ^
  -scriptPath tools\ghidra_scripts -postScript DumpFuncs.java 0x7275D0 0x71F4E0
```

## 已验证结论

- 速度：战役强制 `0` 档 **196.5 帧/秒** vs 强制 `6` 档 **10.4 帧/秒**（×18.9）；遭遇战 `GameSpeed=0` 关绘制 **1294.7 帧/秒**；
- 触发器语法：动作 = 种类 + 6 参数 + 1 尾标记（1511 条 100% 正好用完）、事件 = 种类 + 2 参数；
- 关联机制：引擎按键逐个装载触发器并就地读其 `[Events]`/`[Actions]`；无同名键的记录是编辑器死数据（游戏不读）；
- 目标模型：825 张图 / 12000 触发器 / **1070 个任务目标**（476 个带解锁边、64 个纯文字叙事标记）；
- 任务目标实例：`SHEART`（苏联第 18 关 Heartwork）目标建筑 = `[NANANA]` **Soviet Nanocentrifuge（纳米离心机）**，训练信号 = 实体类型哈希 `907263657` 计数 1→0；
- 暂停：引擎暂停调用 **32–52 µs**、**0.4–0.7 ms 生效**；取消暂停 **46–52 µs**、**0.9–1.8 ms 恢复**；训练侧往返 0.12 ms（暂停）/ 0.67–1.9 ms（恢复）；延迟量级 = 一个帧周期（本例 0.205 ms/帧）。

## 已知缺口

- `expandmo99.mix`（装战役图）等 4 个包的**索引被混淆**，成员边界未解——走 Ghidra 锚定 MIX 读取器；
- 叙事型目标的"宣布方 ↔ 目标"对应未做（决定了阶段奖励能否闭环）。

## 数据产物（本地，不入库）

`.local/triggers/`（825 个 CSV + 21.5 MB 合并 JSON）、`.local/reports/mix97/`（5 张战役图）、`.local/ghidra_funcs*.txt`（反编译证据）、`ghidra_proj/`（Ghidra 工程）。均可按上面的命令重建。

详见：[pause.md](pause.md)、[inventory.md](inventory.md)（完整清单）、[game-speed.md](game-speed.md)、[mission-triggers.md](mission-triggers.md)、[mission-objectives.md](mission-objectives.md)、[mix-reader.md](mix-reader.md)、[ghidra-workflow.md](ghidra-workflow.md)。
