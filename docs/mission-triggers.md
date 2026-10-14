# 触发器扒取工具：mo_triggers.py（双语条件/效果报告 + JSON）

## 用途

把 YR/MO 地图里的**触发器**解析成双语自然语言（触发条件 / 触发效果），并分类为**胜利相关 / 失败相关 / 威胁敌对 / 无直接胜负影响**——用于给训练做奖励与惩罚信号。

```powershell
py -3 tools/mo_triggers.py <地图或含地图INI的文件> [--out 报告.md] [--json 结构化.json]
# 例：
py -3 tools/mo_triggers.py 'E:\Mental Omega\MapsMO\Cooperative\coop_scyber.map' `
     --out '.local\reports\trig_coop_scyber.md' --json '.local\reports\trig_coop_scyber.json'
```

已内置两张图的产物：`.local/reports/trig_coop_scyber.md`（167 触发器 / 184 事件 / 662 动作）、`.local/reports/trig_GuardPremier.md`。

## 输出（多地图）

```powershell
# 单图：Markdown / JSON
py -3 tools/mo_triggers.py <地图> --out 报告.md --json 数据.json

# 多图：每图一个 CSV + 一个大 JSON（含所有地图的所有触发器）
py -3 tools/mo_triggers.py --all 'E:\Mental Omega\MapsMO' '.local\reports\mix97' `
     --csv-dir '.local\triggers\csv' --json-all '.local\triggers\all_triggers.json'
```

当前产物（2026-10-14）：**825 张地图 → 825 个 CSV + 合并 JSON（21.5 MB / 12000 个触发器）**，约 59 秒。
分类统计：胜利相关 61 条、失败相关 54 条、威胁/敌对 4134 条（按地图-触发器计）。

**CSV 列**：`map, trigger_id, trigger_name, house, category, conditions_zh, conditions_en, effects_zh, effects_en`（UTF-8 BOM，Excel 直开；多条件/多效果用 ` | ` 连接）。
**JSON 结构**：`{generated_from: N, maps: [{file, path, summary, triggers: [{id, name, house, flags, conditions[], effects[], tags[], categories[], extra[]}]}]}`，
其中每个 condition/effect 含 `{kind, en, zh, params[], nl}`——`nl` 是已经渲染好的人话参数串。

## 任务目标标记（objective）

工具会把"任务目标"单独标出，输出三处：

- JSON 每个触发器带 `objective: true/false`、`objective_phase`（`start`/`end`/`hint`/`fail`）+ 每张地图的 `objectives[]` 汇总段；
- CSV 多两列：`objective`（是/空）与 `objective_phase`；
- Markdown 分类里多一类 **目标相关**。

识别依据（三条任一命中）：

1. 触发器名惯例：`[Ob1]`/`[Ob2]`/`[OBJ]`/`[TAG]/Objective`/`/Objective` 等；
2. 效果含 EVA 语音 `EVA_NewMissionObjective` / `EVA_ObjectiveComplete`（动作 0x15）；
3. 效果含文本触发（0x0B）且文本键带 `obj`（如 `mission:objc`）。

阶段判定：名字含 `/START/` → `start`；含 `/END`/`Complete` → `end`；含 `Hint` → `hint`；含 `Fail` → `fail`。

当前产物：**1070 个目标触发器**（825 张图中），阶段分布 `end` 83 / `start` 15 / `hint` 15，其余为无阶段标记的目标触发器。

### 目标依赖图（从动作记录直接建边）

任务目标本质是**状态机**，而边就写在动作记录里：

| 字段 | 含义 | 来源 |
|---|---|---|
| `unlocks` | 完成后解锁哪些触发器（"完成 1 才给你做 2 的东西"） | 该触发器效果里的 `EnableTrigger 0x35` / `ForceTrigger 0x16` 的第一个参数 |
| `unlocked_by` | 谁会激活它（"后续才出现的新目标"） | 全图**所有**动作记录（含无法归属触发器的"孤儿"记录）里指向它的 0x35/0x16 |
| `disabled_by` | 谁会在某个阶段关掉它 | 0x36 `DisableTrigger` 指向它的记录 |
| `win_linked` | 该触发器或其归属记录直接下发胜利 | 效果里的 `Win 0x01` / `AllowWin 0x0F`（含孤儿记录） |
| `text_only` | **纯文字目标**：`[Triggers]` 里有名字，但没有任何事件/动作记录 | 自身条件与效果皆空 |
| `dynamic` | 后续才被激活 | `unlocked_by` 非空 |

JSON 的 `objectives[]` 携带以上全部字段，Markdown 多出「目标流程 / Objective flow」小节，CSV 多三列（`objective_kind` / `unlocks` / `unlocked_by`）。

当前产物：1070 个目标中 **476 个带解锁边**、**64 个纯文字**、1 个直接通向胜利。

⚠ **数据侧已知现象**：在 `82977534` 这类图里，只有 40/115 条触发器能在 `[Events]`/`[Actions]` 里找到同名键（例如 `01000012` 只存在于 Events 侧）——因此部分目标触发器会显示"无条件无效果"。这不是解析失败（工具会把无法归属的尾巴收进 `extra`），而是这些图的键空间本身不闭合，待进一步查证。

## 参数语义（怎么做出来的）

两层：**角色优先 + 名称反查**。

1. 角色表（`ROLE` / `EVENT_ROLE`）给出"第几个参数是什么"（小队 / 路径点 / 触发器 / 标签 / 全局变量号 / 分钟 / 金额 …）；
2. 名称反查用**地图自己**的 `[TeamTypes]/[TaskForces]/[ScriptTypes]/[Tags]/[Triggers]/[Countries]/[Waypoints]/[VariableNames]`，
   把裸 ID 变成 `小队 XXX` / `触发器 [SET]Allied With Prisoner`；反查**只对引用类标签生效**（路径点/变量号这类不做名称反查，避免把"10 分钟"误标成"路径点 10"）。
3. 没有角色、也不像引用的参数原样输出——宁可裸数字，也不编造语义。

## 地图 INI 里触发器的真实格式（本次逆向确认，写工具别再猜）

```ini
[Triggers]
01000003=Neutral,01000226,[Random] Angry Peasants 01a,0,1,1,1,0
        ;= 阵营,关联ID,触发器名,标志×5
[Events]
01000003=1,1,0,4475
        ;= 条数,种类,参数×3   （此处种类1=EnteredBy 被进入，参数 4475=路径点）
[Actions]
01000003=5,7,1,01000001,0,0,0,0,A,19,7,PyroAttackCommand,0,0,0,0,A,…
        ;= 条数,种类,参数×6,分隔符(A/U),下一条…
```

- **触发器 ↔ 事件/动作靠 ID 关联**（同一 `01000003` 键），不是靠行内列表。
- **动作每条 = 8 个字段：种类 + 6 参数 + 1 个尾标记（`A`/`U` 之类）**——这是实证结论：5 张战役图共 1511 条动作，
  按 8 字段切分**全部正好用完（0 失败）**，按 7 字段则每图失败 2~11 条。尾标记不算参数。
- **事件每条 = 3 个字段：种类 + 2 参数**——5 张图 99%+ 正好用完（余下是带尾巴的异常行，工具会收集到 `extra` 而不丢弃）。
- 早期的"4 字段事件 / 7 字段动作"是错的，会让长列表整体错位（表现为 `空动作 None 参数 HK,4,…`），已修。
- `[Tags]` 形如 `01000004=0,[tag 名],01000003`（标签 → 触发器）。
- ⚠ **坑**：YR 地图的 INI 是**分块交错**存储的，`[Actions]` 可能出现在 `[Basic]` 之前 → 解析必须**全文扫描**，从某个段落起点开始会丢掉整段（本工具已修）。

## 分类规则（训练信号）

| 分类 | 判据（动作种类） |
|---|---|
| **胜利相关** | `Win 0x01`、`AllowWin 0x0F`、`AnnounceWin 0x43` |
| **失败相关** | `Lose 0x02`、`AnnounceLose 0x44`、`ForceEnd 0x45` |
| **威胁/敌对** | 增援 0x07/0x50/0x6B、打击 0x5A/0x5E/0x5F/0x60/0x66、摧毁 0x77-0x7A、心灵控制 0x7B、铁幕 0x6D、爆炸 0x2A、狂暴 0x5B、创建小队 0x04、流星雨 0x3A、造伤 0x3F |
| **无直接胜负影响** | 其余（字幕/影片/音效/计时器/揭示/全局变量/镜头…） |

事件/动作**全表**（事件 0x00-0x3D、动作 0x00-0x91）在 `tools/mo_triggers.py` 顶部的 `EVENT`/`ACTION` 字典里，中英对照；来源为 YRpp `GeneralDefinitions.h` 的 `TriggerEvent`/`TriggerAction` 枚举。

## JSON 结构（供训练直接消费）

```json
{ "file": "coop_scyber.map",
  "summary": {"triggers": 167, "events": 184, "actions": 662},
  "triggers": [
    { "id": 1000003, "name": "[Random] Angry Peasants 01a", "house": "Neutral",
      "conditions": [{"kind": 1, "en": "Entered by", "zh": "被进入", "params": ["0","4475"]}],
      "effects":    [{"kind": 7, "en": "Reinforcement (team at waypoint)", "zh": "增援（小队出现在路径点）", "params": ["1","01000001","0","0","0","0"]}],
      "tags": [{"zh": "威胁/敌对", "kind": "threat"}] } ] }
```

## 训练落地建议（结合运行时）

1. **静态目标清单**：本工具给出的 `胜利相关` / `失败相关` 触发器就是奖励与惩罚的候选锚点。
2. **运行时判定**：`TriggerClass::Array`（`0xA8EAE8`）里每个实例有 `OccuredEvents` 位图与 `Enabled` 标志——按 ID/类型名对应到上表即可判断"本条已触发"；或用实体目录（`yr_catalog.txt`，带类型哈希）观察目标建筑存亡（例：`SHEART` 的 `907263657 Soviet Nanocentrifuge`，1→0 即摧毁）。
3. **当前缺口**：战役地图（如 `SHEART.MAP`）打包在 MIX 里，尚未接入本工具；散图（`MapsMO\Standard|Challenge|Cooperative|Defend`，共 1600+ 张）已可直接解析。补齐方式：写 MIX 读取器（`ra2md.mix` 头 `0x00030000`，索引条目格式待最终确认）或用运行时 dump 落盘成 INI 再喂本工具。

## 目标关联机制的逆向进度（2026-10-14）

### 已确立的调用链

```
FUN_00686b20（任务 INI 装载器，0x68xxxx 段；同时读 Briefing 等场景字段）
   └── TriggerTypeClass::LoadFromINIList  (0x7275D0, 197 字节)   ← 读 [Triggers]
         调用 operator_new / TriggerTypeClass 构造 (0x726C80)
         并在其邻域内（0x7274FF 处）调用 TEventClass::LoadFromINI (0x71F4E0)
=> **events/actions 的记录是在“装载某个触发器类型”的过程中被读取的**，
   也就是说绑定发生在 LoadFromINIList 内部，而不是另一遍独立的遍历。
```

### 观察到的证据

- `TEventClass::LoadFromINI` (0x71F4E0, 208 字节) 的**唯一调用者**位于 `0x7274FF`——落在 `0x7275D0` 的函数体内；
  ⇒ 事件/动作按“正在装载的那个触发器”就地读取。
- `TriggerTypeClass::FindByNameOrID (0x727120, 97 字节)` 存在（按名字或 ID 查触发器），
  被 `TActionClass` 侧（`FindHouseByIndex` 等）使用，说明**运行时引用是“名字或 ID”**。
- `FUN_00686b20` 中未直接出现 `Triggers`/`Events`/`Actions` 字符串字面量（`0x83E0B2/0x844A2C/0x844A34`），
  段名应来自其调用者或更早构造的常量。

### 仍需确认（下一步）

1. `0x7275D0` 内部如何取键、如何决定"这条 Events/Actions 记录属于哪个触发器"——
   若为同名 ID，则部分 MO 地图（如 `82977534`，仅 40/115 可关联）的孤儿记录另有来源（疑为编辑器残留）；
   若为按序/按索引，则工具需要改成按顺序绑定。
2. `FUN_00686b20` 的完整反编译（18.5 KB 文本）里定位 `[Events]`/`[Actions]` 段的读取点，
   以确认它们是否与 `[Triggers]` 在同一遍循环中处理。

### 产物

- 反编译文本：`.local/ghidra_funcs.txt`（`DumpFuncs.java` 已扩展为输出**调用者/被调用者**列表 + 反编译）
- 工程：`ghidra_proj`（program `RA_r:/gamemd.exe`）

### 机制定案：按“键”绑定（2026-10-14 第二轮）

证据链（全部可复查）：

1. **段名表** `0x7F58C8` 起依次指向 `"Triggers"`(0x844A3C) / `"Actions"`(0x844A34) / `"Events"`(0x844A2C)——三段由同一装载器读取。
2. `FUN_007275d0`：`FUN_00526960(段)` 取条数 → `FUN_00526cc0(段, i)` **按序号取键** → `FUN_00726c80(键)` 即 `TriggerTypeClass(key)`。
3. `0x7274E2` 起的装载循环：
   ```
   push 0x58            ; sizeof(TEventClass) = 88
   call 0x7C8E17        ; operator new
   call 0x71E6A0        ; TEventClass 构造
   call 0x71F4E0        ; TEventClass::LoadFromINI —— 就地读该触发器自己的事件
   mov [esi+0x28], edx  ; 挂进链表 (NextEvent)
   jne 0x7274E2         ; 循环 edi 次（条数）
   ```

**结论**：引擎的关联方式 = **按 `[Triggers]` 的键逐个装载，并就地读取该键在 `[Events]`/`[Actions]` 下的记录**——
与 `tools/mo_triggers.py` 现用的"同名 ID 关联"**一致**。

由此推出两件重要事实：

- 地图里 `[Events]`/`[Actions]` 存在、但 `[Triggers]` 无同名键的那些记录（例如 `82977534` 的 `01000012` 等 132 条），
  **游戏根本不会读**——它们是编辑器残留的死数据，工具把它们收进 `extra` 是正确的处理。
- 因此标为 `text_only` 的目标触发器**确实没有条件与效果**：它们是**叙事标记**，
  真正的完成逻辑写在**其他**触发器上（典型是 `EVA_ObjectiveComplete` + `mission:obj*` 文本键）。
  这也解释了为什么这类目标的 `unlocked_by` 为空——它们的"状态"由叙述层驱动，不由 `EnableTrigger` 驱动。

### 对训练的直接含义

叙事型目标的进度信号**不能**从目标触发器自身取，而应从"**别人宣布它完成**"的触发器上取：
即抓所有效果里带 `EVA_ObjectiveComplete` / `EVA_NewMissionObjective` / 文本键含 `obj` 的触发器，
把它们与目标名字做**文本层面的对应**（如 `[Ob2]` ↔ `mission:objc`）。这是下一步可实现的改进。
