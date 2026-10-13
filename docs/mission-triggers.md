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
- 动作每条固定 **种类 + 6 参数**，后跟分隔符 `A`/`U`；事件每条固定 **种类 + 3 参数**。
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
