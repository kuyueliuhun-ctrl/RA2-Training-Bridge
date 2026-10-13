# Ghidra 反编译工作流（已接通，用于逆向 gamemd.exe）

## 现状（2026-10-14 起可用）

| 项 | 值 |
|---|---|
| Ghidra | `C:\tools\ghidra_12.1.4_PUBLIC`（PUBLIC 12.1.4） |
| Java | 22.0.2（可用，无需再配） |
| 工程 | `E:\RA_r\ghidra_proj`（program: `RA_r:/gamemd.exe`；**已加入 .gitignore**） |
| 全量分析耗时 | **170 秒**，`Analysis succeeded` + `Save succeeded` |
| 反编译导出 | `tools/ghidra_scripts/DumpFuncs.java` → 落盘 `.local/ghidra_funcs.txt` |

## 用法

```powershell
# 首次：导入 + 全量分析（一次性，约 3 分钟）
& 'C:\tools\ghidra_12.1.4_PUBLIC\support\analyzeHeadless.bat' `
  'E:\RA_r\ghidra_proj' RA_r -import 'E:\Mental Omega\gamemd.exe' -analysisTimeoutPerFile 2400

# 之后：按地址反编译（秒级，-noanalysis 复用已存工程）
& 'C:\tools\ghidra_12.1.4_PUBLIC\support\analyzeHeadless.bat' `
  'E:\RA_r\ghidra_proj' RA_r -process gamemd.exe -noanalysis `
  -scriptPath 'E:\RA_r\tools\ghidra_scripts' `
  -postScript DumpFuncs.java 0x6DD5B0 0x71F4E0 0x6DD8B0
```

`DumpFuncs.java` 接受任意多个十六进制地址，输出函数名/入口/体积 + 反编译 C 代码到 `.local/ghidra_funcs.txt`。

## 坑（已踩）

- **工程路径不能含以 `.` 开头的目录名**：`E:\RA_r\.local\ghidra_proj` 直接报错 `Path element starting with '.' is not permitted`；改用 `E:\RA_r\ghidra_proj`。
- 原版与 MO 的 `gamemd.exe` 在 `.text/.rdata/.data` 上逐字节相同，所以**分析一次地址通用**。

## 已用 Ghidra 产出的成果

1. **动作参数读取器**（`0x6DD5B0`，717 字节）：按「参数模式」switch —— case `0`/`0xB` 走直接取值，case `1`/`5` 把 token 当**科技类型名**查表（`*(DAT_00a8eca4 + idx*4)`，否则 `FUN_006f1920`），case `2` … 这就是给 `tools/mo_triggers.py` 渲染"参数语义"所需的模式表来源。
2. 反编译工作流本身（上面两条命令），后续逆向随时可用。

## 待做（用 Ghidra 解锁）

1. 拿 `TActionClass::GetMode` / `GetFlags` 的模式表 → 修好触发器工具的**动作错位** bug（长动作列表解析漂移，表现为 `空动作 None 参数 HK,4,…`）并给参数加人类可读语义。
2. 锚定并反编译 MIX 索引读取器（锚点：`.rdata` 里的 CRC32 表、`.mix` 相关字符串）→ 解决 `expandmo99` 的加密索引。
3. 读出 `TEventClass::Array` / `TActionClass::Array` / `TriggerClass::Array` 容器真实布局 → 接进观测通道，让训练直接读"哪条触发器已触发"。
