# produce 崩溃根因定位与修复（2026-10-18，obs v10 期间）

> 结论先行：**`produce` + `place` 已能完整造出建筑并生效**（实测建出 建造厂→电厂→兵营→兵工厂→矿厂 共 5 座，
> 顺带造出采矿车并拿到 cargo 实测数据）。
> 但**原版序列里 `Unsuspend` 这一步会让引擎崩**，因此当前实现**跳过 `Unsuspend`**，代价是「钱不扣」。

## 1. 崩溃点定位（A/B 三分法，干净单实例）

新增诊断键 `ProduceStep`（默认 3），把原版序列拆成三段：

| `ProduceStep` | 执行到 | 结果 |
|---|---|---|
| 1 | 只 `DemandProduction` | ✅ 不崩；`factories: array=1` 稳定；生产段能上报类型；`place` 也成功 |
| 2 | +`SetPrimaryFactory` / `Update_FactoriesQueues` | ✅ 不崩；`array=1` 稳定；`place` 成功（本条为当前默认） |
| 3 | +`Unsuspend(false)` | ❌ **崩**：`factories: array=1 → 0`，随后 `internal error`（复现 4 次） |

**所以崩溃点唯一地落在 `FactoryClass::Unsuspend(false)`**（0x4C9EA0）这一步。
前两步（含 `SetPrimaryFactory` / `Update_FactoriesQueues`）都安全。

### 之前误判过、已排除的因素

| 曾经怀疑 | 排除证据 |
|---|---|
| `HouseClass::FactoryPlants` 为空 | 补 `AddItem(pBld)` 后 `plants=1`，**仍然崩**（`array=1 → 0` 不变）⇒ 不是它 |
| `GameCreate<FactoryClass>` 用错堆 | 改成引擎分配器（`0x7C8E17`，`push 0x74` 与原版 `0x45036C` 一致）+ 构造 `0x4C98B0`，**仍然崩** ⇒ 不是它 |
| `shouldQueue` 传错 | 原版是 `false`（`00450395 push ebx`，ebx=0），已改成 `false`，**仍然崩** ⇒ 不是它 |
| 多实例抢同一组共享内存 | 清理到单实例后复现一致 ⇒ 排除了干扰因素，结论可信 |

> 重要过程教训：中途有多次实验被**多实例**污染（`frame` 在 64630/4326054 之间跳变）。
> 凡与本文件结论冲突的旧记录，先查 `(Get-Process gamemd).Count` 是否 > 2。

## 2. 当前实现（默认 `ProduceStep=2`）

```
FindFactory → 引擎分配器 0x7C8E17(0x74) → 构造 0x4C98B0 → Owner + BuildingClass::Factory 回填
→ DemandProduction(type, owner, false)      ← 必须 false
→ FactoryPlants.AddItem(建筑)（幂等）        ← 让 SetPrimaryFactory 有据可依
→ SetPrimaryFactory / Update_FactoriesQueues
→ [跳过 Unsuspend]                            ← 唯一会崩的一步
```

**代价与收益**：

| 项 | 状态 |
|---|---|
| 建筑能否造出并落地 | ✅ 能（`place` 成功，`buildings: N→N+1`） |
| 建筑是否真生效 | ✅ 是（电厂落地后 `power_output` 立刻 +200） |
| 载具/步兵能否产出 | ✅ 能（实测造出 `Chrono Miner`，实体入表且 `cargo` 实时变化） |
| 钱是否扣 | ❌ **不扣**（扣费在 `Unsuspend` 之后由引擎做）；训练侧自行按 `GetCost` 记账即可 |
| `progress_x1000` | 恒 0（没有 `Unsuspend` 就没有生产进度），但产物照样生成 |

## 3. 顺带的实测收获

### 3.1 R8-b 采矿车 cargo：**拿到非零样本了**

用上面这条链造出 `Chrono Miner` 后连续采样 20 秒：

```
id=141  Chrono Miner  mission=10 (Harvest)
cargo: 0 → 325 → 0 → 375 → 0 → 0 → 275 → 25 → 0 → 25 → 0 → 450 → 0 → 275 → 0 → 450 → 0 → 0 → 375 → 50
```

⇒ `cargo` 字段（`StorageClass::GetTotalValue()` @0x6C9600）**工作正常**，能反映「装满→卸货→再装」循环。
`cargo_cap` 仍恒 0（引擎无直接字段，未解决）。

### 3.2 R1 三态在真实建造链上再次验证

| 时刻 | `GAPILE` | `GAWEAP` | `HARV` | `can` 数 |
|---|---|---|---|---|
| 只有建造厂+电厂 | can | cannot/other_prerequisite | cannot/no_producer_building | 3 |
| 建出兵营后 | — | — | — | — |
| 建出兵工厂后 | — | — | cannot/**other_prerequisite_or_tech** | **15** |
| 建出矿厂后 | — | — | can（可造） | — |

⇒ `build_mask` 会随建筑变化实时更新，三态与原因都正确。

### 3.3 修掉一个读侧越界 bug

`yr_observe.build_cell()` 在 `idx >= len(mask)`（还没评估到该下标）时直接 `mask[idx]` → `IndexError`。
已改为返回 `level=0/unknown` + `note: not evaluated yet`。


## 6. 继续追查 `Unsuspend`（2026-10-18 第二轮，仍未解决）

### 6.1 `Unsuspend` 本身是安全的

反汇编 `0x4C9EA0` 可见它的逻辑很浅：

```
mov ecx,[esi+0x58]      ; Object
test ecx,ecx / jne ...  ; Object 为空则看 SpecialItem
mov al,[esi+0x70]       ; IsSuspended
test al,al / je 0x4C9FA6  ; 没挂起就直接返回
...
call 0x6F47A0           ; Object 的虚函数链（[eax+0x88] 取类型）
```

加入诊断后实测：

```
produce: G0 obj=2344A380 inTechnoArray=1 type=21A95FC8 owner=22472D38 susp=1
produce: G calling Unsuspend
produce: H Unsuspend ok (progress=0 susp=0)   ← 正常返回
produce: house 0 -> Allied Power Plant ...
factories: array=1 plants_total=1             ← 工厂还在
factories: array=0 plants_total=1             ← 引擎随后销毁它
→ internal error
```

⇒ **`Unsuspend` 调用成功、Object 完全有效（在 `TechnoClass::Array` 里、有类型、有 Owner）**，
崩溃发生在**之后的引擎帧处理**里：引擎发现这个工厂「不该存在」就回收了它，随后访问已释放指针而崩。

### 6.2 试过但无效的修法

| 试法 | 结果 |
|---|---|
| `FactoryPlants.AddItem(pBld)` | `plants=1` 了，仍崩（`array=1 → 0`） |
| 引擎分配器 `0x7C8E17` + 构造 `0x4C98B0`（对齐原版 `0x45036C`） | 仍崩 |
| `DemandProduction(..., false)`（原版参数） | 仍崩 |
| `FactoryClass::Array.AddItem(pFactory)` | **代码未执行**：`pBld->Factory` 已有值，不走 `if (!pFactory)` 分支（日志无 `B2` 行）。而 `array=1` 说明引擎确实把工厂放进 Array 了 |

### 6.3 目前的判断（诚实）

`FactoryClass` 的存活依赖原版**侧栏生产记账**的一整套上下文（完工回调、`Production` 计时器启动、
`FactoryPlants` 与 `Primary_For*` 的一致性）。我目前只重建了「对象 + 指针 + 数组登记」，
缺的是「让引擎认为它是自己建的」那条链路。继续硬闯需要逐帧跟踪引擎的工厂校验逻辑（0x4CA??? 族），
成本高且风险大。

**当前策略（已定）**：默认 `ProduceStep=2` —— 跳过 `Unsuspend`。
代价是**不扣钱**、`progress_x1000` 恒 0；收益是**建筑与单位都能造出来并生效**（实测 5 座建筑 + `Chrono Miner`）。
这对训练侧已经够用：钱自己按 `GetCost` 记账，完成与否看「产物有没有出现在实体表」。

### 6.4 本轮顺带修掉的读侧 bug

`yr_observe.prodsupers()`：seqlock 一直冲突时 `buf` 可能未绑定 → `UnboundLocalError`。
已改为显式初始化 + 拿不到一致快照时抛明确异常（而不是用未绑定变量）。
## 4. 训练侧怎么用

- **造建筑**：`produce(type)` → `place(x,y)`，两步都要做；`place` 失败会回 `-26`/`-27`。
- **造单位**：`produce(type)` 即可，产物直接出现在出口；**不需要** `place`。
- **钱**：桥不扣钱，训练侧自己按 `GetCost` 记账（或读 `money` 但不期望它降）。
- **进度**：不要读 `progress_x1000`（恒 0），用「产物是否已出现在实体表」判断完成。
- `ProduceStep` 只在定位问题时用；正常请保持默认 2。
