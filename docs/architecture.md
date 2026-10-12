# 当前架构与关键机制（第 1 工作日）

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

## 关键挂钩点（生态证据 + 本地字节互证）

| 用途 | VRA | 原始字节 | 说明 |
|---|---|---|---|
| AppMutex 跳过 | 0x6BBE56 | `68 14 0F 84 00` | `push 0x840F14`；跳至 0x6BBEE3 |
| CopyProtect(×3) | 0x49F5C0 / 0x49F620 / 0x49F7A0 | 见配置 | 回归 `mov al,1; retn` |
| 入口点 | 0x7CD810 (EP 0x7CD80F) | `8B EC 6A FF 68 98 97 7F 00 …` | Syringe 注入点 |
| 命令行解析 | 0x52F639 | `33 DB 83 FF 01 88 1D …` | `-SPAWN/-CD/-DumpTypes` 解析处 |
| 主循环（渲染后） | 0x55DDA0 | `B9 60 BC A8 00 E8 86 66 07 00 …` | 逐帧挂钩首选（第 2 日） |
| 直进对局 | Main_Game 0x48CDD3 / 0x48CFAA | `E8 …（call rel32）` | 改跳自研 StartScenario |

## 运行与清理约定

- **只按记录的 PID 终止进程，禁止按映像名批量杀**（本机同时运行着用户的 Mental Omega 实例，按名杀会误伤）。
- 实例目录、日志、证据截图都落在 `.local/`；每次实验后按 PID 清理并复核。
- 本机同时存在两套游戏栈：`E:\RA2YR`（原版 1.001 副本，本项目对象）与 `E:\Mental Omega`（用户自用，Ares+Phobos+Syringe，注册表 InstallPath 指向它）。二者互不影响，但注册表 `Westwood\Yuri's Revenge` 只与启动器有关。

## 运行方式（当前）

`tools/yr_launch.py`：`CreateProcess(CREATE_SUSPENDED)` → 逐项校验 `expect` → 写入补丁 → `ResumeThread`；任何签名不符即终止且不启动。
`tools/win_debug_probe.py`：最小 Win32 调试探针（无第三方依赖），记录模块加载、一/二次异常、线程、退出码，并支持 API 断点与 `ExitProcess` 栈回溯——这是后续"挂钩签名验证"的基座。
