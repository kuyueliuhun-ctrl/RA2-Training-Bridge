# 游戏速度（GameSpeed）：机制、地址与可传参用法

## 速查

| 用途 | 键 | 位置 |
|---|---|---|
| 开局写入速度（遭遇战/直进） | `GameSpeed=0..6`（0 最快） | SPAWN.INI / `RA_r.ini` 的 `[Settings]` |
| **每帧强制速度**（战役钉档用这个） | `ForceGameSpeed=-1/0..6`（-1 = 关） | 同上 |
| 部署脚本传参 | `pwsh scripts/instance_deploy.ps1 -GameSpeed 0 -ForceGameSpeed 0 ...` | scripts/instance_deploy.ps1 |

实测参照（MO 遭遇战、`spawnmap.ini`、绘制关）：`GameSpeed=0` ≈ 1295 帧/秒；原版实例跳过绘制单实例可达 3000+ 帧/秒。

## 机制（逆向所得，地址为原版 YR 1.001 / MO 同址）

- **主循环节奏字段**：`GameOptionsClass::Instance.GameSpeed` = 绝对地址 **`0xA8EB60`**（`GameOptionsClass` 的 `Instance` 在 `0xA8EB60`，而 `GameSpeed` 恰好是它的第一个字段，偏移 0）。
  - 关键性质：**这是每帧被读取的活字段**——游戏内选项菜单改速度会立刻改变帧率，说明节奏循环不缓存它。因此**每帧写入即可压过任何"开局只写一次"的钉档**。
- **开局应用点**：`0x5C4997` = `mov [0xA8EB60], eax`，`eax` 来自紧邻它之前从 `[0xA8B268]` 读出的值，而 `0xA8B268` = `SessionClass::Instance.Config`（= `GameModeOptionsClass::Instance` `0xA8B250`）里的 `GameSpeed` 字段。同一函数上方把 `[ebp+0xB1..0xC0]` 的一整块结构复制进 `0xA8B31D/0xA8B258/…/0xA8B268` —— 这就是"spawn 配置 → 会话配置 → 主循环速度"的完整通路。
- **临时覆盖助手**（`0x69BAB0`–`0x69BB64`）：把当前速度存进全局 `0x83ED20`，在某个条件下把速度**强制写成 2**，事后恢复。说明引擎本身就有"运行期改速度"的先例。
- **硬编码写入点**：`0x55D774`、`0x69BAE7` 两处把速度直接写成 **2**（默认/初始化路径）。
- 全部 81 处引用（读/写/取址）已导出：`.local/analysis/_speed_refs.txt`（用 `.local/tools/_refs.py` 复算）。

## 为什么战役会"钉档"

战役任务不是走 spawn 配置那条路：`SessionClass::Config` 里的 `GameSpeed` 由**客户端的 spawn 配置/选项**决定，战役开局把主循环字段写成任务自带的固定档（实测 `SHEART.MAP` 是 **2**），于是 spawn.ini 里传的 `GameSpeed=` 对战役**不生效**——不是硬上限，而是"没有任何人把用户传的值写进主循环字段"。

因此修法是：`ForceGameSpeed=N` 在帧钩子里每帧校正 `0xA8EB60`。日志会记录被谁改回什么值：

```
speed: GameSpeed was 4 -> forced 0 (write #1)
```

这条日志同时就是"战役钉档"的直接证据（第一次写时 `was` 的值就是当时的钉档）。

## 验证状态：**已通过**（2026-10-14，MO 战役实测）

场景：`E:\Mental Omega` 走 `VOLKNET-MO-Launch`；战役 `SHEART.MAP`；`SkipRender=1`（绘制关）；每组采样 15 s、读共享内存 `frame`。

| 配置 | 实测帧率 | 日志证据 |
|---|---|---|
| `ForceGameSpeed=-1`（不干预） | 31.4 帧/秒 | —（战役自己钉在 2 档） |
| `ForceGameSpeed=0` | **196.5 帧/秒**（×6.3） | `speed: GameSpeed was 2 -> forced 0 (write #1)` |
| `ForceGameSpeed=6` | **10.4 帧/秒** | `speed: GameSpeed was 2 -> forced 6 (write #1)` |

结论：
1. **战役确实把速度钉在固定档**（这份 `SHEART.MAP` 实测是 **2** 档），不是硬上限——`GameOptionsClass::GameSpeed` 在任务开局被写成 2，之后再没人动它。
2. **每帧强制覆盖有效**：同一场战役 0 档与 6 档相差 **×18.9**，两端都与既有速度表吻合（6 档 ≈ 10.5）。
3. 因此"战役速度"现在是**可传参变量**：`ForceGameSpeed=0..6`（`-1` = 不干预，保持游戏自身行为）。

顺带两条环境结论（排查踩坑）：
- MO 的直进场景**依赖 cncnet5 shim**：我们自己的注入器启动时没人应用 `spawn.ini` 的 `Scenario`（实测 `Scenario ini load failed`，场景名为空），所以 MO 的场景直进无法绕开该 shim。
  根因已于 2026-10-16 定位：`cncnet5.dll` 用自己的补丁表把引擎主循环的两处调用点（`0x48CDD3`/`0x48CFAA`）改写到它的
  "从 SPAWN.INI 开一局"入口 `0x6BBC24E0`——**它才是开局者**（见 `mental-omega.md` §3.1）。
- 该 shim 在**代理程序（iKuuuVPN）运行时会在加载期崩**（`0xC0000005`，撤下我们的 DLL、换配置都照样崩）；彻底退出代理后立即恢复。

