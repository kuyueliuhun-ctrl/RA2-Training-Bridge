# 地形通道（P3）：逐格地形/障碍读取与分类

> 状态：**可行性已实测（2026-10-15）**；通道尚未实现（本文是设计与证据）。实现载体建议：独立映射 `Local\RA_r_terr_<tag>`（不塞进 obs 段）。

## 1. 结论（先回答问题）

**能传**，而且能传的比"分类"更细：引擎在每个格子上同时暴露
①地板类型 ②覆盖物（Overlay，含沙袋/围墙/石块/矿/箱）③地表物（Terrain 对象，含树/装饰物）④占位对象（建筑/载具/步兵/飞行器）⑤桥与遮蔽位。
用户要的三类障碍**都能分类**，且分类依据来自引擎已解析的类型表（不是我们猜 rules）：

| 用户口径 | 引擎来源 | 实测证据 |
|---|---|---|
| **树**（可被攻击清除） | `CellClass::GetTerrain()` → `TerrainClass`（`Type`/`Health`） | Death.mmx：`Tree` ×354（hp=200）、`Tiberium Tree` ×6（SpawnsTiberium）；Carville.mmx：0（该图装饰画在瓦片上） |
| **沙袋**（可打、部分可碾） | `CellClass::OverlayTypeIndex` → `OverlayTypeClass`（`Wall`/`Strength`） | 实测类型表：`idx=0 name=Sandbags land=Clear str=100 wall=1` |
| **石块**（不可清除） | 同上（`IsARock`）+ 地板 `LandType::Rock` | `Clear Rock #1..#5` / `Sand Rock #1..#5` / `Lunar Rock #1..#6`：`rock=1 land=Rock str=1` |
| 顺带 | —— | 围墙 `Allied Wall/Soviet Wall`（wall=1,str=300）、`Kremlen Walls/`Yuri Citadel Wall（str=300）、`Fence Black/White/Prison Camp`（str=100）、瓦砾 `SYSTEM OVERLAY`（rubble=1）、`Wood Bridge 1/2`（overrides=1）、矿石 `Tiberium/Tiberium (Green)/Gems`（tib=1）、`Goodie Crate/Water Crate`（crate=1） |

## 2. 实测数据（stock inst09，`DumpTerrain` 探针）

| 地图 | 尺寸 | 格子 | LandType 分布 | Overlay | Terrain 对象 | 桥 |
|---|---|---|---|---|---|---|
| Death.mmx | 124×132 | 16,368 | Clear 10,692 / Water 4,189 / **Rough 1,017** / Tiberium 258 / Beach 191 / **Rock 21** | 266（**rock 8** + 矿石 258） | 360（Tree 354 + Tiberium Tree 6） | 0 |
| Carville.mmx | 80×86 | 6,880 | Clear 5,562 / **Rock 577** / Rough 350 / Road 301 / Tiberium 90 | 106（矿石 90 + 桥 16） | 0 | 67 格 |
| Barrel.mmx | —— | —— | （样本见日志） | 沙袋/围墙/矿石 | Tree | —— |

逐格样本（原样日志）：
`@text
terrain-cell (54,34): land=Rough overlay=-[flags=0,str=0] terrain=Tree[flags=0,hp=200] smudge=-1 tile=502 h=0
terrain-cell (64,39): land=Tiberium overlay=Tiberium[flags=8,str=1] terrain=-[flags=0,hp=0] smudge=-1 tile=503 h=0
terrain-cell (42,43): land=Clear overlay=-[flags=0,str=0] terrain=utility pole 1[flags=0,hp=200] smudge=-1 tile=493 h=0
`@
（flags：1 = IsFlammable，2 = WaterBound，4 = SpawnsTiberium；overlay flags：1 Wall、2 IsARock、4 IsRubble、8 Tiberium、16 Crate）

**注意**：有树的地格地板类型是 `Rough`（1017 格），岩石地板是 `Rock`（21 / 577 格）⇒ 只看 `LandType` 就能拿到"粗分类"，但**区分树/沙袋/石块必须看 Overlay/Terrain**（同一个 Clear 瓦片上什么都能放）。

## 3. 通道设计（草案）

独立映射 `Local\RA_r_terr_<tag>`（seqlock，同 obs 的约定）：

| 区段 | 内容 |
|---|---|
| header | magic/version/seq/frame/match_id/width/height/origin(X,Y)/dirty_count |
| 类型表（每图一次） | `overlayTypes[N]`、`terrainTypes[N]`：每项 {hash, name[24], flags, strength}（N = 数组实际条数，实测 ≤ 251） |
| 静态格阵（每图一次 + 变化时） | `cells[W*H]` 每格 u32：LandType(4b) / 有无 Overlay(1b) + overlayIdx(8b) / 有无 Terrain(1b) + terrainIdx(8b) / **障碍类别(4b，写侧预计算)** / 标志(6b：shrouded、explored、bridge、building、crushable?…) |
| 变化环（每帧小量） | `{frame, idx, old_u32, new_u32}` × 256：墙被造/被打掉、树被烧、矿蔓延、箱子被捡、桥被炸 |
| 动态小表（每帧或每 N 帧） | 可破坏障碍的当前 HP（树/墙）：指数很稀疏（Death.mmx 只有 354 棵树）→ `{idx, kind, hp}`，量级几 KB |

**障碍类别（写侧预计算，消费者不用懂引擎）**：
`0 无 / 1 墙类(可打，Wall=1：沙袋/围墙/栅栏) / 2 岩石(IsARock，不可清除) / 3 矿石 / 4 瓦砾 / 5 箱子 / 6 树类(Terrain 对象) / 7 桥`。

**开销**：静态阵 4 B/格 → Death.mmx 65 KB、Carville 27 KB（一次性）；变化环每次变化 16 B；动态 HP 表几 KB/帧。比 obs 段（1.34 MB）小一到两个数量级，且**不逐帧全写**（每 N 帧扫一遍对比或按变化环），对帧率无影响。

## 4. 原始未决项（**已按用户口径落定：不再需要人工判定**）

> 这两项原本是「实现前必须补」的语义缺口；用户决定不补——把类型身份与真属性原样编码，让模型自己学。


1. **"可碾"属性**：`OverlayTypeClass` 里没有 `Crushable`（YRpp 未声明；Stone/树 的可碾性来自 rules 的 `Crushable=` 或引擎自带逻辑）。两条路：① 反推该字段偏移后直接读；② 维护一张名字表（我们已在 `docs/` 记录候选：Sandbags/Fence 可碾，Rock 不可碾）。**先按 ① 做，失败再落 ②**。
2. **树的"挡路"语义**：`TerrainTypeClass` 有 `TemperateOccupationBits/SnowOccupationBits`（占位位），需实测树/灯杆的值来区分"挡路"与"纯装饰"。
3. **细化类别 vs 事实**：类别字段只是便利，类型表里的 name/flags 始终一起传（消费者可自行细化）。
4. **MO 差异**：MO 改了 overlay/terrain 类型集，通道按"类型表 + 索引"设计，天然兼容。

## 5. 相关

- 探针：`native/yr_hook/yr_hook.cpp` 的 `DumpTerrainProbe()`（`DumpTerrain=1|2`，2 = 逐格样本）
- 协议真源：`docs/bridge-protocol.md`（obs/ctrl；地形通道落地后要在此登记）
- 路线：`docs/read-inject-bridge-plan.md` 的 P3
