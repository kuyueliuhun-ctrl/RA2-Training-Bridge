# ra_r_bridge：读写桥 Python 库（P4）

> 状态：**已交付并实测**（2026-10-15）。**不含 NEKO 插件壳**（用户明确不做）。
> 库文件：`tools/ra_r_bridge.py`；底层：`tools/yr_observe.py`（obs **v8** 读）+ `tools/yr_cmd.py`（ctrl v3 写，库入口 `send()`）。
> 验收脚本：`.local/tools/p4_bridge_test.py`（本地，不入库）。

## 5 行上手

@python
from ra_r_bridge import Bridge
b = Bridge(r"E:\RA_r\.local\instances\inst01").attach()
print(b.state()["frame"], len(b.my_units()))                  # 帧号 / 己方单位
print(b.terrain()["land"])                                    # 地形直方图
print(b.stop(b.my_units()[0]["id"], wait=3)["status_text"])    # 下命令并等回执
@

## API

| 分类 | 方法 | 说明 |
|---|---|---|
| 连接 | `Bridge(instance, wait=5.0)` / `attach()` / `connected()` / `version()` / `mapping_names` | 实例目录 → obs/ctrl 两个命名映射 |
| 状态 | `state(entities=False, limit=None, relation/kind/house/alive/controllable/visible/name=…)` | 头部 + 可选过滤后的实体表（relation 支持 self/ally/enemy/neutral 字符串） |
| 实体 | `entities(**filters)` / `my_units()` / `enemy_units()` / `find(名字子串)` / `name_of(e)` | 实体带 type_hash，库负责解成显示名 |
| 类型 | `find_types(子串, kind=None)` | 在类型目录里搜（kind 1 建筑 2 载具 3 步兵 4 空军 5 超武） |
| 生产 | `production()` / `supers(house=None, ready_only=False)` | v7 生产队列（进度/队列）与支援技能（就绪/剩余充能） |
| 地形 | `terrain(grid=False, changes=N)` / `terrain_cell(x, y)` / `terrain_changes(N)` | 逐格地形（地板/覆盖物/地表物/HP/变化） |
| 放置 | `canplace(type_name, house=-1, timeout, req)` / `canplace_wait(t)` / `place_state()` / `place_mask()` / `can_place(x, y)` / `cell_of(e)` | **原生「这格能不能放这个建筑」**（obs v8 / ctrl opcode 7）：掩码 bytes，1 = 可放；`cell_of` 把世界坐标转格坐标 |
| 时间 | `fps(seconds)` / `pause()` / `resume()` / `step(frames, wait=True)` / `wait_frames(n)` / `wait_for(pred)` | 走 ctrl 块（paused/steps/frames_ran） |
| 控制 | `cmd(name, unit, target, cell, type_name, house, req, wait, opcode)` / `move()` / `attack()` / `stop()` / `deploy()` / `produce()` / `place()` / `raw()` | 返回 status/status_text/error/done_frame/latency_ms；req = 幂等键 |
| 组合 | `deploy_my_mcv()` / `snapshot_json()` | 常用小流程 |

**类型名口径**：`produce/place` 的 `type_name` 是**引擎显示名**（`Type->Name`，如 Allied Power Plant），不是 INI 的 ID（GAPOWR）；用 `find_types()` 或实例目录的 `yr_catalog.txt` 查。

## 建筑放置查询（obs v8 / ctrl opcode 7，2026-10-17 实测）

```python
r = b.canplace("Allied Power Plant")   # 启动扫描 -> 等完成 -> {state, place_ok, bbox, mask(bytes), type_name}
b.place_state()                         # 只读头部：state 0 无/1 扫描中/2 完成/负 = 错误码
b.place_mask()                          # 整张掩码（bytes，行优先 i = y*width + x，1 = 可放）
b.can_place(40, 60)                     # 单格：True / False / None（越界或还没扫到）
b.cell_of(entity)                       # 实体世界坐标(lepton,256/格) -> 格坐标
```

- 掩码按**格坐标**索引（原点 `place_origin_*`）；实体坐标必须先过 `cell_of()`（受控实验核对过口径：移到格 (40,60) → 世界 (10368,15488)）。
- 异步：每帧评估 `PlaceScanPerFrame` 格（默认 8192），`place_state` 走 1 → 2；**`req` 相同不会重扫**（幂等回放），要重扫请换 `req`。
- 判定不看视野/迷雾；水中不可放、占位格不可放（实测）；`place` 命令与它是同一个原生函数（`0x464AC0`）。
- 耗时：原版 Barrel 70×73 = 5110 格全图 0–15 ms；MO `SHEART.MAP` 106×130 = 13,780 格 62 ms。
## P4 实测（Barrel.mmx + 100 单位，AIPlayers=0，inst09）

| 项 | 结果 |
|---|---|
| 连接 | `connected=true` `version=7`；映射 `Local\RA_r_obs_479C33E6` / `Local\RA_r_ctrl_479C33E6` |
| 状态 | `frame=85624 in_match=1 money=10000 owned_units=44 entity_count=259 super_count=36` |
| 过滤 | `my_units()=119`、`enemy_units()=0`（本局无敌方单位） |
| 地形 | 70×73：Clear 3801 / Road 493 / Water 10 / Rock 116 / Tiberium 122 / Rough 568；地表物 81、墙 91、遮蔽 2550 格 |
| 单格 | `terrain_cell(35,36)` → Clear + shrouded=1 |
| 超武 | 名称解析成功（N U K E !!! / Iron Curtain / Lightning Storm …，各带 recharge_time） |
| 时间控制 | fps 2755 → `pause()` → `step(4)` **实际跑了 4 帧、0.003 s** → `resume()` → fps 2578 |
| 命令 | `stop(unit, req="p4-demo")` → accepted（2.05 ms）；同 req 再发 → 回放且 `idempotent_hits` 递增 |
| 类型查询 | `find_types("power", kind=1)` → Allied Power Plant / Tech Civilian Power Pla |

## 生产读数补充实测（AIPlayers=1，引擎原生生产）

`@text
prod_count 1  {house: 1, kind: 1, type_name: "Allied Power Plant", progress_x1000: 759, queued: 0}
prod-scan: bldTotal=156 withFactory=2 objects=2 prod=2
`@
（外部 ctrl 驱动的生产另有已知限制，见 `docs/bridge-protocol.md` §2.7。）

## 相关

- 协议真源：`docs/bridge-protocol.md`（obs v8 + ctrl v3；§2.9 = 放置查询）
- 地形通道：`docs/terrain-channel.md`
- 路线与阶段：`docs/read-inject-bridge-plan.md`（P3b/P4 已完成；P5 授权门待做）
