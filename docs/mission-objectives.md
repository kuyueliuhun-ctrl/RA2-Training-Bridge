# 战役任务目标（mission objectives）：文件字段与内存位置

## 一句话

任务目标的**文本**来自任务文件（`.map` 内嵌 INI）的 `[Basic]` 系列键；**运行时**它被读进 `ScenarioClass` 实例（实例指针的地址 **`0xA8B230`**），字段偏移已实测验证。**进度/胜负**则体现在全局/局部变量与 `EndOfGame` 上。

## 文件侧（任务 INI 的字段）

| 键（`[Basic]` 段） | 含义 |
|---|---|
| `Brief` | 任务简报/目标文本 |
| `Win` / `Lose` | 胜利 / 失败文本 |
| `Action` / `Intro` / `PostScore` / `PreMapSelect` | 其它剧情文本与影片 |
| `[Triggers]` / `[Events]` / `[Actions]` | 触发器：脚本化目标（见下） |

另：任务清单在 `MISSIONMD.INI`（`MISSIONS.YRO` 归档）里；`Briefing` 字符串被任务菜单路径用到（引用点 `0x686DF2` 等）。

## 内存侧（`ScenarioClass`，偏移均为「相对实例指针」）

读取方式：`unsigned char* sc = *(unsigned char**)0xA8B230;` 然后按偏移取字段。

| 偏移 | 类型 | 含义 | 验证 |
|---|---|---|---|
| `+0x125C` | `char[0x104]` | 任务文件名 | **实测 dump 出 `SHEART.MAP`** |
| `+0x13BA` | `char[0x20]` | 任务显示名 CSF 键 | **实测 `MAP:TITHEART`** |
| `+0x1434` | `const char*` | `Intro` 影片名 | 静态：`0x68A011 mov [esi+0x1434], eax` |
| **`+0x1438`** | `const char*` | **`Brief` 任务简报/目标文本** | 静态：`0x68A01E push "Brief"; call INI::ReadString` → `0x68A02F mov [esi+0x1438], eax` |
| `+0x143C` / `+0x1440` | `const char*` | `Win` / `Lose` | 静态：紧随其后同模式读取 |
| `+0x1444` / `+0x1448` / `+0x144C` | `const char*` | `Action` / `PostScore` / `PreMapSelect` | 结构序 |
| `+0x1450` | `wchar_t[0x400]` | `Briefing` 宽字符简报缓冲 | 结构序 |
| `+0x1C50` | `char[0x20]` | `BriefingCSF` | 结构序 |
| **`+0x1C88`** | `Variable[50]` | **全局变量** | 与头文件锚点 `unknown_34A0`/`VariablesChanged //34AA` 闭合 |
| **`+0x248A`** | `Variable[100]` | **局部变量** | 同上 |
| `+0x34AA` | `bool` | `VariablesChanged` | 头文件注释 |
| `+0x34AC` | `bool` | **`EndOfGame`** 本局结束 | 头文件注释 |

`struct Variable { char Name[40]; char Value; }` = **41 字节**（纯 char，所以数组落在非 4 字节对齐的偏移上）。

## 目标「进度」怎么读（训练视角）

YR 的战役目标不是一等对象：任务脚本用**触发器动作**表达进度与胜负，可读的抓手是：

| 动作/字段 | 地址 | 用途 |
|---|---|---|
| `GlobalSet` / `GlobalClear` | `0x6E0FA0` / `0x6E0FC0` | 置位/清除全局变量（= 目标达成） |
| `LocalSet` / `LocalClear` | `0x6E2BE0` / `0x6E2C00` | 局部变量 |
| `PrintMessage` | `0x6E0D60` | 弹出任务文本（目标提示常走这里） |
| `PlayerWin` / `PlayerLose` | `0x6E0440` / `0x6E0460` | 胜负 |
| `EndScenario` | `0x6E0480` | 结束本局 |
| `TextTrigger`（动作 0xB） | — | 文本触发 |
| `TActionClass::Array` | 数据 `0xB0E658`，执行 `0x6DD8B0`，读 INI `0x6DD5B0` | 触发器动作表 |

## 用法（已内置）

在 `RA_r.ini`（或实例 `SPAWN.INI`）的 `[Settings]` 里：

```ini
DumpScenario=1     ; 开局打印：实例指针 / FileName / Brief / Win / Lose / 非零 全局·局部变量 / EndOfGame
```

记录形如：

```
mission: ScenarioClass::Instance = 0CCCE550
mission: FileName = "SHEART.MAP"
mission: Brief = "..."        ; 未设置时打印 ptr=0xFFFFFFFF
mission: global[3] name="OBJ1" value=1
mission: EndOfGame=0
```

## 实测记录（2026-10-14）

`SHEART.MAP`（MO 战役，走 `VOLKNET-MO-Launch`）：`FileName="SHEART.MAP"` ✓、**`Brief` 未设置（ptr=-1）**、全局/局部变量全为 0、`EndOfGame=0`。
⇒ 这张任务的目标**不来自 `Brief=` 字段**（MO 的简报走客户端/影片），其进度也不落在脚本变量上；要拿它的目标文本，应转向 `PrintMessage` 弹出文本或任务文件本体（`.map` 内嵌 INI 的 `[Triggers]/[Actions]`）。
