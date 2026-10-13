# Mental Omega（MO）版的接入与现状

目标：让 [E:\Mental Omega](file:///E:/Mental%20Omega) 这个 mod 版也能**无窗口运行**和**多实例并存**，与我们对原版做的事一致。

## 1. 关键前提：MO 的 exe 与原版代码段完全相同

| | 大小 | 说明 |
|---|---|---|
| 原版 YR 1.001（`.local/game_base`） | 4 813 072 B | 我们的挂钩/补丁基准 |
| MO 的 `gamemd.exe` | 4 816 864 B | `_plain_gamemd.exe` 与它**逐字节相同** |

两者差异只有 **8 个 PE 头字节 + 尾部填充**：`0x160` 校验和、`0x1A0/0x1A4` 数字签名目录（MO 的 exe 带签名）。`.text/.rdata/.data` 三个节**逐字节一致**，imagebase 同为 `0x400000`。
⇒ 我们所有挂钩地址、raw patch 签名在 MO 上**照旧成立**（实测：MO 里我们的 DLL 完整跑通，日志与实际行为都对得上）。

## 2. MO 的注入栈与启动方式

- MO 自带 **Syringe 0.7.3.0 mo** + `Ares.dll`(+`.inj`) + `Phobos.dll` + `Blowfish.dll` + `ddraw.dll`(cnc-ddraw) + `BINKW32.DLL`。
- MO 客户端（`MentalOmegaClient.exe`）的启动方式是 `Syringe.exe "gamemd.exe" -SPAWN -CD -SPEEDCONTROL -LOG -AFFINITY:65535`：
  - exe 名**必须带字面引号**，否则 Syringe 只弹一句 `Syringe cannot be run just like that.`（它按原始命令行解析）；
  - `*.dll.inj` 是文本挂钩清单（`地址 = 名字, 长度`），Syringe 用它识别 DLL 并检测冲突。
- 我们改用**自己的注入器**显式加载三方 DLL（实测可行，且不需要 `.inj`）：
  ```powershell
  Syringe.exe gamemd.exe -i=Ares.dll -i=Phobos.dll -i=yr_hook.dll --args="-CD -SPAWN"
  ```
  封装在 `scripts/mo_launch.ps1`（装配见 `scripts/mo_instance.ps1`，用 MO 自带对局配置打底的见 `scripts/mo_spawn_from_mo.ps1`）。
- 另有 `yr_hook.dll.inj` 生成器（`.local/tools/gen_inj.py`）：从 `yr_hook.cpp` 抽挂钩表，**自动剔除 Ares 已占用的站点**，供 MO 的原生 Syringe 使用。

## 3. 与 Ares 的挂钩冲突账（重要）

Ares 的 `Ares.dll.inj` 里有 1420 个站点，与我们重叠 **6 处**：

| 地址 | 我方 | Ares | 处理 |
|---|---|---|---|
| `0x49F5C0` | `CopyProtect__IsLauncherRunning` 补丁 | `CopyProtection_IsLauncherRunning` | 让给 Ares（我们的补丁因签名不符被安全跳过） |
| `0x49F620` | `CopyProtect__NotifyLauncher` 补丁 | `CopyProtection_NotifyLauncher` | 同上 |
| `0x49F7A0` | 只校验不修改 | `CopyProtection_CheckProtectedData` | MO 上跳过校验 |
| `0x4A80D0` | 只校验不修改 | `CD_AlwaysFindYR` | MO 上跳过校验 |
| `0x52C5E0` | `SkipLogoLoad` | `Ares_NoLogo` | MO 上用 Ares 的（`SkipLogoLoad=0`） |
| `0x7CD810` | 我们的 `ExeRun` 钩子（9 字节） | `ExeRun`（9 字节） | 两者共存，**我们的 AppMutex 补丁是 MO 多开的关键** |

多开要点：`0x6BBE56`（机器级 AppMutex 创建）**只有我们打**，Ares 不管；MO 上两个实例并存正是靠它。

## 4. 无窗口：为什么需要后台清扫线程

MO 在我们这种直接启动方式下会弹一个**模态对话框**：`尤里的复仇 / 无法启始，请重新安装。`。模态对话框会**卡住游戏主循环**，于是靠帧钩子做窗口隐藏的常规做法失效（帧钩子根本不执行）。

因此 `yr_hook` 增加了一个 **400 ms 后台清扫线程**：进局前（或 `Headless=1`）持续隐藏本进程所有可见顶层窗口；遇到 `#32770` 对话框时把**标题与正文写进 `yr_hook.log`**（信息不丢，便于诊断）。

实测（mo01/mo02 双实例）：两进程各 64 MB，`window_state.ps1` 查所有窗口 `visible=False`，日志显示 `sweep #1 hid=2` 之后稳定为 0。

## 5. 现状与未完成项

**已达成**：MO 能在 Ares+Phobos+我们的 DLL 三者共存下启动；窗口全程不可见；两个实例同时运行互不干扰；我们的观测/命令通道、种子钉死、开局前静音、载入画面跳过等在原版上验证过的能力在 MO 上同样生效（日志可见 `audio: muted before match`、`ctrl/obs: shared memory ... ready`、`seed: Randomizer ctor ... forced 4242`）。

**未达成**：直接启动 MO 时游戏停在"无法启始，请重新安装。"对话框，**没有进入对局**（原版直进依赖的那两个调用点补丁在 MO 上不会触发）。原因区间已定位：MO 客户端启动时还会写入会话/对局配置（`RA2MD.INI`、`Client\SkirmishSettings.ini`、注册表安装路径等），我们绕开客户端后这些前置条件不全。

**下一步候选**（按性价比排序）：
1. 抓一次 MO 客户端的完整启动过程（进程/命令行/被写入的文件），把缺的会话键补齐；
2. 或者：先用 MO 客户端启动游戏，再由我们的 DLL 负责"无窗口 + 多开 + 观测/命令"（多开需要客户端的第二实例，未验证）；
3. `-SPAWN` 路径已经能走到"分配出生点/初始化地形/生成单位"，说明 MO 的 spawn 流程与我们对得上——把 `spawn.ini` 的会话键补全后大概率能直进对局。

## 6. 顺带修掉的真 bug（影响原版路径）

给日志加锁时，`FlushLog` 的三条返回路径**都没释放锁**——第一次刷盘之后，所有后续 `LogFmt`（包括新加的清扫线程）全部死锁，日志静默丢失。已改为单出口 + 每路径释放。**这个 bug 只存在于本轮加锁之后的构建**，之前的构建没有锁、不受影响。
