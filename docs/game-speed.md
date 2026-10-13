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

战役任务不是走 spawn 配置那条路：`SessionClass::Config` 里的 `GameSpeed` 由**客户端的 spawn 配置/选项**决定，战役开局沿用选项里的固定档（用户观察到的"默认定在 4 速"），于是 spawn.ini 里传的 `GameSpeed=` 对战役**不生效**——不是硬上限，而是"没有任何人把用户传的值写进主循环字段"。

因此修法是：`ForceGameSpeed=N` 在帧钩子里每帧校正 `0xA8EB60`。日志会记录被谁改回什么值：

```
speed: GameSpeed was 4 -> forced 0 (write #1)
```

这条日志同时就是"战役钉档"的直接证据（第一次写时 `was` 的值就是当时的钉档）。

## 验证状态（2026-10-14 00:15）

- 代码与传参链路**已就绪**：DLL 每帧强制 + 部署脚本 `-GameSpeed/-ForceGameSpeed` + 模板键，全部构建通过。
- **端到端帧率验证未完成**：MO 侧 `cncnet5.dll` 在加载期崩溃（可复现、撤下我们的 DLL 后同样崩、与配置无关；`iKuuuVPN` 在跑，疑为其网络钩子干扰 CnCNet shim 初始化）；原版实例侧我用裸注入器启动时直进场景没触发（应走 `instance_manager.ps1 -Action play` 的 `StartOne`）。
- 下一步：环境恢复后跑 `GameSpeed=0` vs `ForceGameSpeed=6` 两组战役对照，确认帧率按档位变化。
