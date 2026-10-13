# MIX 读取器：tools/mix_reader.py（RA2/YR .mix 归档）

## 用法

```powershell
py -3 tools/mix_reader.py probe <mix>              # 头信息 + 索引格式自证 + CRC 命中测试
py -3 tools/mix_reader.py list  <mix> --limit 20   # 列出成员（id/偏移/大小/头部字节）
py -3 tools/mix_reader.py find  <mix> <子串>        # 按内容找成员（不依赖文件名哈希）
py -3 tools/mix_reader.py extract <mix> <子串> <输出>   # 按内容导出成员（自动尝试 deflate 解压）
py -3 tools/mix_reader.py extract-by-id <mix> <id> <输出>
```

## 索引自证算法（本工具的核心）

不假设头部字段含义，而是扫描文件前 0x4000 字节的每个候选起点 × 3 种字段序
（`id,off,size` / `off,size,id` / `off,id,size`），要求连续 64 条记录同时满足：
① `off+size` 落在文件内 ② 各成员区间**互不重叠**。命中即为索引起点与字段序。

## 实测结果（2026-10-14，MO 目录）

| 归档 | 头部（前 12B） | 结果 |
|---|---|---|
| `expandmo96.mix` | `00000000 891e6201 0000970b` | ✅ 5616 条，序 `off,id,size` |
| `expandmo97.mix` | `00000000 5d1d671d 00003b4c` | ✅ 323 条 |
| `expandmo95.mix` | `00000000 ab09366b 00002e16` | ✅ 1748 条 |
| `expandmo98.mix` | `00000000 b2026a67 000199c0` | ✅ 691 条 |
| `language.mix` | `00000300 fc32f26b 9a134343` | ✅ 461 条 |
| `expandmo99.mix` | `00000000 1e002f65 000070b0` | ❌ 索引未识别（**但内容可按明文扫描**：任务表、rules、地图 INI 都在里面） |
| `ra2md.mix` / `ra2.mix` / `langmd.mix` | `00000300 …` | ❌ 索引未识别（头部 `0x00030000` = MIX + **索引加密**标志） |
| `thememo.mix` | `00000000 5300a534 00008d c3` | ❌ 未识别 |

已确认的事实：成员数据**多为未压缩原文**（地图 INI 可用明文 grep 到），成员区间在数据区连续排列；
`expandmo97/96` 中实测到 `[Triggers]` 段落分别 5 / 35 个成员，可直接导出后喂 `tools/mo_triggers.py`。

## 待办（按优先级）

1. **索引加密分支**：`flags & 0x00020000` 的归档（`ra2md/ra2/langmd`）需实现其索引 XOR 方案——
   这是 RA2/YR 的已知格式变体（TS 之后引入），实现后 `ra2md.mix` 等即可展开。
2. **`expandmo99.mix` 特例**：其余格式相同却识别失败，怀疑其条目数/起点在 0x4000 之外或数据区不连续；
   可用「按内容定位 + 相邻成员边界推断」的退化路径先顶上。
3. **战役地图提取**：`SHEART.MAP` 等战役图打包在上述归档内，导出的 `.map` 直接喂 `tools/mo_triggers.py`，
   即可拿到"摧毁纳米离心机 → 允许胜利"这类触发器的双语条目。

## 与触发器工具的关系

```
MIX ──mix_reader.py extract──▶ .map 文件 ──mo_triggers.py──▶ 双语条件/效果报告 + JSON
```
