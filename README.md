# RA2-Training-Bridge

为 Windows 上的《红色警戒 2：尤里的复仇》1.001 和《心灵终结》提供本地对局训练接口。游戏端插件发布逐帧观测，Python 工具读取局面、下达命令并核对回执。多个游戏实例使用独立目录和共享内存通道。

项目原名 `RA_r`。共享内存名称、`RA_r.ini` 和 Python 模块名保留原有标识。与 VOLKNET 配套使用时，将本仓库检出到 `VOLKNET/ra_r/`。

本仓库提供桥接源码、配置、脚本与协议文档。游戏本体、模组、第三方 DLL、训练权重以及本机 `.local/` 下的材料均需另行准备。早期实验使用的机器路径和运行数据仅供参考。

## 项目致谢

感谢 [Phobos](https://github.com/Phobos-developers/Phobos) 和 [Ares](https://github.com/Ares-Developers/Ares) 的开发者与贡献者。两个项目帮助我们理解游戏引擎的行为，并让训练插件能与《心灵终结》的扩展功能配合工作。

- **Phobos** 的实现为我们核对供电状态、矿物价值和运输载具登乘流程提供了参考。插件也会在诊断时检查 Phobos 模块是否加载。
- **Ares** 的扩展影响生产侧栏与超级武器目标判定。插件针对 Ares 的侧栏图标列表做了兼容处理，并在专项诊断中检查迷雾下的目标判定。相关配置可查阅 [Ares 文档](https://ares-developers.github.io/Ares-docs/)。

同时感谢 [YRpp](https://github.com/Phobos-developers/YRpp) 提供类型声明与钩子宏，[SyringeEx](https://github.com/Phobos-developers/SyringeEx) 提供插件加载工具，以及 [CnCNet yrpp-spawner](https://github.com/CnCNet/yrpp-spawner) 和 [cnc-ddraw](https://github.com/FunkyFr3sh/cnc-ddraw) 项目。使用方式与版本记录见 [third_party.lock](third_party.lock)。本项目采用 [GNU GPL v3](LICENSE)。

## 当前接口

| 任务 | 入口 |
|---|---|
| 查看观测、控制和命令计划的布局 | [桥接协议](docs/bridge-protocol.md)。当前源码提供 obs v28、ctrl v5 和 plan v1，运行中的版本取决于具体实例的插件。 |
| 修改游戏端采集和命令处理 | [yr_hook.cpp](native/yr_hook/yr_hook.cpp)、[命令计划](native/yr_hook/command_plan.inc)、[计划执行](native/yr_hook/command_plan_dispatch.inc) |
| 读取局面或发送命令 | [yr_observe.py](tools/yr_observe.py) 按 `SUPPORTED_SIZES` 识别观测版本，[yr_cmd.py](tools/yr_cmd.py) 处理命令与回执，[ra_r_bridge.py](tools/ra_r_bridge.py) 提供 Python 接口。 |
| 了解模组兼容性 | [Mental Omega 接入记录](docs/mental-omega.md)、[动作映射](docs/action-mapping.md)、[接手记录](docs/handover.md) |

在仓库根目录运行静态协议检查，无需启动游戏。

```powershell
py -3 -B tools/protocol_contract.py
```

构建插件需要 Visual Studio 的 x86 C++ 工具链、Windows SDK 和含 `Syringe.h` 的 YRpp 头文件目录。[构建脚本](native/yr_hook/build.ps1) 接受 `-YrppDir`、`-VcVars32` 和 `-OutDir`。请按本机安装位置指定路径，构建产物默认写入 `native/yr_hook/build/`。

```powershell
pwsh -File native/yr_hook/build.ps1 -YrppDir .local\third_party\yrpp
```

对已装好插件且进入对局的实例，可用 `py -3 -B tools/yr_observe.py --instance .local\instances\inst01 --fps 2` 检查帧推进。将示例路径换成实际运行目录。静态检查不会验证某一实例是否已加载本次构建。

## 早期验证记录

以下结果来自开发期的本机测试，记录了当时的插件能力与测试条件。当前协议和容量以上方接口与静态检查为准。后续设计见 [plan.md](plan.md)。

| 事项 | 状态 | 证据 |
|---|---|---|
| 私有运行副本（不动物件原版安装） | ✅ | `.local/game_base`，1.8 GB 资源用 NTFS 硬链接，每实例仅多占约 20 MB |
| 每实例可写目录隔离 | ✅ | `scripts/game_copy.ps1` + `scripts/instance_config.ps1`（INI/ddraw.ini 为真实副本） |
| 不经启动器直接运行原版 exe | ✅ | CopyProtect 三处补丁，见 `configs/gamemd_1001.json` |
| 跳过单实例守卫 | ✅ | AppMutex 跳转补丁（`0x6BBE56` → `0x6BBEE3`） |
| **两个真实实例同一桌面会话并存** | ✅ | 2026-10-13 00:24，pid 9672(inst01) + 7912(inst02) 同时存活、均进入主菜单并正常渲染；内存补丁逐字节复核；截图 `.local/evidence/inst01.png`、`inst02.png`；按登记表安全停止 |
| 按配置直接进入场景（SPAWN.INI） | ✅ | 自研 `native/yr_hook` 钩子 DLL：改跳 Main_Game 两处开局调用点 → `ScenarioClass::StartScenario`；两实例均返回 TRUE 并进入对局（证据 `.local/evidence/inst01_match.png`、`inst02_match.png`） |
| 32 位钩子注入链（SyringeEx 自建） | ✅ | 自源码构建 `Syringe.exe`（v145 工具集）→ `.syhks00` 钩子安装 + `.syexe00` 宿主校验；`yr_hook.dll` 版本门拒绝非 1.001 |
| **帧边界观测快照** | ✅ | `Local\RA_r_obs_<hash>` seqlock 快照：frame/match_id/seed/资金/电力/单位与建筑计数/败北；暂停时零写入，step 后帧号精确对齐；两实例互不串局 |
| **按步推进（暂停 / step 1·4·8）** | ✅ | 帧起点 0x55D360 + 帧尾 0x55D871/0x55DEC1/0x55DED5 钩子；控制通道 `Local\RA_r_ctrl_<hash>` 共享内存 + `tools/yr_control.py`；实测 step 精确、暂停零增长、CPU 0.14 s/3 s |
| **实体观测 + 下令（第 3 日）** | ✅ | 实体表（id/类型/坐标/血量/目标，200 条）+ 命令环（move/attack/stop/deploy/**produce/place**）+ **同进程双受控玩家**（`HumanHouses=2` 时注册两个玩家节点 ⇒ 两个 MCV + 两座建造厂，各自独立受控并交火）；**生产/放置走通原版路径**：新建 `FactoryClass` → `DemandProduction(queue)` → `Unsuspend` → 落地 `Unlimbo` 并释放工厂；实测电厂落地 `buildings=2 money=9355 power=+200`、兵工厂→坦克出厂 `units 2→3`、6 单位把敌方建造厂打到 hp=12；待做：维修/出售/特殊能力 |
| **训练闭环（第 5 日）** | ✅ | 双受控玩家（两个 MCV/两座建造厂）：**建造**（电厂落地 `power=+200`）、**生产**（兵工厂→坦克出厂）、**采矿**（矿车往返 `money 9519→13019`）、**攻击→胜负**（对方建造厂 `hp=0` ⇒ `house1 defeated=1`）全部实测通过 |
| **八实例并行（第 5 日）** | 🚧 | 冒烟 **8/8 进对局、8 个互异 match_id**（零串局）；60 分钟驻留（逐分钟采样 + 每 5 轮命令隔离探针）；**重开循环**（每轮新 match_id + 命令到位）进行中；见 `.local/evidence/` |
| **无画面运行（第 4 日）** | ✅ | `Headless=1` + `-noaudio`：隐藏窗口、强制保持聚焦；**绘制跳过**：`TacticalClass::Render` 入口改 `ret 12`（单实例 338 → 3193 帧/秒） |
| **启动过程洁净（第 4 日补充）** | ✅ | 开场动画（影片包置空）、开机 logo（`SkipLogoLoad`）、**遭遇战载入画面**（`SkipLoadingScreen`：`LoadProgressManager::Draw` 直接返回）、**启动阶段声音**（`MuteBeforeMatch`：`VoicesEnabled`/`ScoresPresen` 置 0，进局恢复）、**进局前窗口不可见**（`HideUntilMatch`）。实测启动期间 `visible=False`，进局瞬间显示并直接是对局画面 |
| **确定性 + 绘制开/关对照（第 4/5 日）** | ✅ | 局内随机数由 `Randomizer` 构造函数钩子钉死（`Seed=4242`）；按步对照：`SkipRender=0/1` 在帧 1/2/5/30/1000/20000 与"移动命令 +900 帧"后**关键状态与随机数哈希完全一致**（同模式复跑亦一致） |

## 原版单实例验证

```powershell
pwsh scripts/verify_single.ps1 -InstanceDir .local\instances\inst09 -SkipRender 1 -Seed 4242
```

- **自带互斥体守卫**：机器上已有 `gamemd.exe` 在跑（例如用户自己的游戏）时**直接退出不启动**——AutoPlayMutex 会把新实例卡死在启动阶段；
- 一次跑完：抓 t=3s / t=11s 窗口画面（验证没有开场动画）→ 等进局 → 打印帧号/种子/match_id/前几个实体 → 关键日志；
- 结束时按路径校验停掉自己拉起的实例。

## 原版实例准备示例

```powershell
# 1) 准备基准副本（只读资源硬链接，可写文件复制）
pwsh scripts/game_copy.ps1 -Source 'E:\RA2YR' -Dest '.local\game_base'

# 2) 派生实例（同一份基准再次硬链接）
pwsh scripts/game_copy.ps1 -Source '.local\game_base' -Dest '.local\instances\inst01'

# 3) 写实例隔离配置（窗口化 800x600、不抢焦点、关开场动画）
pwsh scripts/instance_config.ps1 -InstanceDir '.local\instances\inst01' -Width 800 -Height 600

# 4) 带补丁启动（暂停启动 → 签名校验 → 打补丁 → 恢复）
py -3 tools/yr_launch.py --instance '.local\instances\inst01'
```

## 目录

- `configs/` —— 集中配置：`gamemd_1001.json`（游戏身份、补丁地址、原始签名与替换字节）
- `scripts/` —— 实例准备与配置
- `tools/` —— `yr_launch.py`（补丁启动器）、`win_debug_probe.py`（调试探针：模块/异常/API 断点/栈回溯）
- `docs/` —— `architecture.md`（当前架构与关键机制）、`roadmap.md`（阶段、验收对照与缺口）、`tooling.md`（操作约定与陷阱：布局真源、挂钩边界、对照协议）、`performance.md`（可复算的吞吐与资源报告）、`mental-omega.md`（MO mod 版的接入现状：exe 兼容性、Ares/Phobos 冲突账、无窗口与多开做法、未完成项）
- `.local/` —— 不入库：游戏副本、实例目录、分析产物、证据截图、第三方源码副本

## 约定

- 建议使用独立副本进行本地测试，保留原始安装与资源文件。
- 补丁一律**先校验原始字节再写入**，不兼容即明确停止加载（见 `tools/yr_launch.py`）。
- 游戏资源、日志、存档、构建产物留在 `.local/`，仓库只保留源码、配置与小型回归样本。
