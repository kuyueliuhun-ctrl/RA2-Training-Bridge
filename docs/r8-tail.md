# R8 收尾：矿量实时跟随 + 货量上限口径（2026-10-18）

> 两项都是上一轮留下的 R8 尾巴，本轮补齐并实测。**布局未变**（复用 `ore_reserved[5]` 与实体尾部字段）。

## 1. 矿量实时跟随（`OrePeriod`）

**问题**：上一轮的 `ore` 段只在**换局**时全量重扫，矿被挖走后 `ore_total` 不会变，训练侧看到的是开局快照。

**修法**：扫完一遍后隔 `OrePeriod` 帧重新扫一遍（默认 **300** 帧；0 = 退回旧行为）。
5110 格按 `OrePerFrame=4096` 只需 2 帧，周期重扫的代价可忽略。

**实现要点**：
- 新一轮开始时把 `ore_total` / `ore_riched` **清零**再累计（否则会一直加上去）；
- 用预留字段暴露轮次与完成帧，**不改布局**：`ore_reserved[0]` = 轮次 `ore_pass`、`ore_reserved[1]` = 完成帧；
- 读侧把它们命名为 `ore_pass` / `ore_done_frame`（索引不变）。

**实测**（inst20，70×73）：

```
ore_pass = 2218        ← 已周期重扫 2218 轮（上一轮实现时恒为 0）
ore_done_frame = 667319
ore_total = 27700      ← 会随采矿变化（开局 23700 → 24900 → 27700）
ore_riched = 84
```

**训练侧用法**：`ore_pass` 变大 = 有新一轮数据；`ore_total`/`ore_riched` 是最新一轮的完整值。
要判断「矿是不是在减少」，比较不同 `ore_pass` 下的 `ore_total` 即可。

## 2. 货量上限：口径修正（重要）

**发现的问题**：上一版 `cargo` 与 `cargo_cap` **量纲不一致**：

| 字段 | 来源 | 实测（Chrono Miner） |
|---|---|---|
| `cargo` | `StorageClass::GetTotalValue()` | 0…**500**（**价值**） |
| `cargo_cap`（旧） | `TechnoTypeClass::Storage` | **20**（**数量**） |

⇒ 训练侧会误判「cargo 500 > cap 20，超上限了」。**这其实是两个不同量纲**。

**修法**：

| 字段 | 口径 | 公式 | 实测值 |
|---|---|---|---|
| `cargo` | 价值 | `StorageClass::GetTotalValue()` | 0…500 |
| `cargo_cap` | **价值**（与 cargo 同量纲） | `Storage × TiberiumClass::Value` | **500** |
| `cargo_units_cap` | 数量 | `TechnoTypeClass::Storage` | 20 |

`TiberiumClass::Value` 取 `TiberiumClass::Array[0]->Value`（Phobos 同款用法），
实测 `20 × 25 = 500`，与 `cargo` 峰值吻合。

**实测**（同一辆 `Chrono Miner`，25 秒）：

```
cargo: 0 → 125 → 0 → 450 → 0 → 250 → 375 → 150    cap=500  units_cap=20
```

⇒ 全程 `cargo ≤ cap`，不再出现假「超上限」。

**已知近似**：不同矿种单价不同，用矿种 0 的单价换算会有偏差（训练侧若要精确，用 `cargo_units_cap` 自己乘对应矿种单价）。

## 3. 布局（仍是 v10，但实体项 +1 字段）

| 项 | 上一轮 | 本轮 |
|---|---|---|
| 实体字段数 | 21 | **22**（+`cargo_units_cap`） |
| `SIZE` | 3509960 | **3575496** |
| `PLACE_OFF` | 2719216 | 2784752 |
| `BUILD_OFF` | 2981424 | 3046960 |
| `LIVE_MIRROR_OFF` | 2985584 | 3051120 |
| `ORE_OFF` / `ORE_CELL_OFF` | 2985608 / 2985672 | 3051144 / 3051208 |

（实体项 +4 字节 × 16384 = 65536，所以后面整体后移；`ore` 段**头结构未变**。）

游戏侧 `sizeof=3575496` 与读侧一致（日志实证）。契约脚本已同步（静态 exit 0）。

## 4. 新增配置键

| 键 | 默认 | 语义 |
|---|---|---|
| `OrePeriod` | 300 | 扫完一遍后隔多少帧重扫（0 = 只在换局扫）。矿会被挖走，放宽这个值会让矿量滞后 |

## 5. 本轮仍未解决的

| 项 | 状态 |
|---|---|
| `FactoryClass::Unsuspend` 崩溃 | 已定位（`docs/produce-crash.md`），未修；当前默认跳过它 ⇒ 不扣钱、`progress` 恒 0 |
| 不同矿种单价差异 | `cargo_cap` 用矿种 0 的单价近似；精确值需按矿种分别算 |
