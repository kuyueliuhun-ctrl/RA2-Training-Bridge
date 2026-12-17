# RA_r 交接报告（接口与接线）

> 日期：2026-10-19  
> 适用代码：`native/yr_hook/yr_hook.cpp`、`tools/ra_r_bridge.py`、`tools/yr_cmd.py`、`tools/yr_observe.py`  
> 结论：原版路线已跑通；训练侧通过 **obs/ctrl/live 三个命名共享内存段** 与游戏通信，Python 侧统一包在 `ra_r_bridge.Bridge`。  
> 注意：`docs/` 下部分旧文档仍写着 obs v7/v9、ctrl v3，**以本报告和当前代码为准**。

---

## 1. 总体结构

```text
训练侧 / Python
  │  Bridge(instance).attach()
  │
  ├── Local\RA_r_obs_<tag>   游戏 → 外部   只读快照（实体/经济/地形/生产/超武）
  ├── Local\RA_r_live_<tag>  游戏 → 外部   极小存活段（主段不可用时判断游戏是否在推进）
  └── Local\RA_r_ctrl_<tag>  外部 → 游戏   命令槽 + 暂停/步进/回执

gamemd.exe
  └─ Syringe.exe 注入 yr_hook.dll
       ├─ SPAWN 直进场景
       ├─ 帧边界观测写入
       └─ 帧起点读取 ctrl 命令并调用引擎原生 API
```

所有运行文件都在 `E:\RA_r\.local\` 下；默认不修改 `E:\RA2YR` 原版安装。

---

## 2. 实例与接线

### 2.1 实例目录

一个实例 = 一个游戏工作目录，例如：

```text
E:\RA_r\.local\instances\inst09\
  ├─ gamemd.exe
  ├─ Syringe.exe
  ├─ yr_hook.dll
  ├─ SPAWN.INI
  ├─ yr_catalog.txt        # 类型目录（可选，观测侧参考）
  └─ yr_hook.log           # 原生日志
```

实例之间用目录隔离；每个实例有自己的 `gamemd.exe`、`SPAWN.INI`、日志和 obs/ctrl 映射。

### 2.2 共享内存标签

`<tag>` 由实例目录绝对路径计算：

- 绝对路径
- 反斜杠 `\\`
- 统一小写
- FNV1a 哈希
- 取 8 位十六进制

三个映射名：

```text
Local\RA_r_obs_<tag>
Local\RA_r_live_<tag>
Local\RA_r_ctrl_<tag>
```

Python 侧不需要手算；`Bridge.attach()` 会算并打开：

```python
from ra_r_bridge import Bridge

b = Bridge(r"E:\RA_r\.local\instances\inst09").attach()
print(b.mapping_names)
# {'obs': 'Local\\RA_r_obs_XXXXXXXX', 'ctrl': 'Local\\RA_r_ctrl_XXXXXXXX', 'live': 'Local\\RA_r_live_XXXXXXXX'}
```

### 2.3 协议版本

| 段 | 当前版本 | 说明 |
|---|---|---|
| obs | **10** | `magic = 0x4F724152`，约 3.58 MB |
| live | **1** | 极小存活段，主 obs 不可用时使用 |
| ctrl | **4** | `magic = 0x43724152`，16 个命令槽 |

版本不符时读侧会明确报错，不要按旧偏移硬读。

---

## 3. 游戏侧接口

### 3.1 obs：游戏 → 外部

观察段由游戏每帧写入，外部只读，使用 seqlock：

- `seq` 奇数 = 正在写
- `seq` 偶数 = 稳定，可读

头部主要字段：

| 字段 | 含义 |
|---|---|
| `frame` | 引擎帧号 |
| `match_id` | 局身份；变化 = 换局，实体 id/命令环/地形缓存重置 |
| `seed` | 当前随机种子 |
| `in_match` | 1 = 已进对局 |
| `player_index` | 本机玩家房号 |
| `money` / `power_output` / `power_drain` | 经济/电力 |
| `owned_units/buildings/infantry/aircraft/navy` | 拥有数量 |
| `defeated` | 本机是否已败 |
| `entity_count` / `type_count` | 本次写入实体/类型条数 |
| `obs_filter` | 1 = 只给本机可见信息 |
| `mode` | -1 未知 / 0 战役 / 3 LAN / 4 Internet / 5 遭遇战 |
| `map_min_x..map_bounds_valid` | v11 R9：格坐标包围盒（不是逐格合法） |
| `power_low_frames/streak/last_frame` | v11 R13：本局断电累计 |

实体表每条至少包含：

```text
id, whatami, type_hash, house, x, y, z, health, mission,
is_building, target_id, relation, alive, controllable,
visible, passengers, max_passengers, cargo, ..., unique_id, max_health,
can_deploy, is_deployed, deploy_state, deploy_kind, is_primary
```

类型目录每条包含 `hash/kind/ini_id/ini_name/name/passengers/flags`；显示名可能重复，唯一标识应使用 `hash + ini_id` 或 `ini_name`。

### 3.2 live：存活旁路

当 `Obs=0`、obs 版本不符或主段停更时，仍可通过 live 判断：

- `frame`
- `in_match`
- `match_id`
- `defeated`
- `live_state` / `live_reason`
- `age_ms`

`Bridge.alive(seconds)` / `liveness()` 使用该段。

### 3.3 ctrl：外部 → 游戏

`CtrlBlock` 有 16 个槽。每次写命令的流程：

1. 外部选槽 `cmd_write % 16`
2. 填 `seq/opcode/entity_id/p1/p2/req/type_hash`
3. 原子递增 `cmd_write`
4. 游戏帧起点消费命令，回填 `status/done_frame/fault/pre_state/error`
5. 外部轮询该槽 `status != 0`

槽字段（按顺序）：

```text
seq, opcode, entity_id, p1, p2, req_lo, req_hi, type_hash,
status, done_frame, fault, pre_state, pre_reason, type_ini_id,
type_id[64], type_ini_name[24], error[64]
```

关键约定：

- `req` 相同 = 幂等键，重复投递只执行一次
- `status = 1` 仅表示“命令被接受”，不等于结果成功；要结合 obs 的实体/生产状态
- `fault`：0 无 / 1 请求侧或模型 / 2 引擎状态 / 3 桥或配置 / 4 前置谓词说能但引擎拒绝
- `pre_state`：-9 未检查 / 1 可以 / 0 不可以 / -1 暂不可以 / 9 未知

### 3.4 opcode 表

当前 `tools/yr_cmd.py` 注册的 opcode：

| opcode | 名称 | 参数约定 |
|---:|---|---|
| 1 | move | `entity_id` 单位，`p1/p2` 目标格 |
| 2 | attack | `entity_id` 单位，`p1` 目标实体 id |
| 3 | stop | `entity_id` 单位 |
| 4 | deploy | `entity_id` 单位（MCV） |
| 5 | produce | `type_hash` 类型，`p2` 房号 |
| 6 | place | `p1/p2` 目标格；`type_hash` 仅回执标识；实际放**第一个待放置对象** |
| 7 | canplace | `type_hash` 建筑，`p2` 房号 |
| 8 | canbuild | `type_hash` 类型，`p2` 房号 |
| 9 | mission | `entity_id` 单位，`p1` Mission 下标，`p2` 目标实体 id |
| 10 | swfire | `type_hash` 超武，`p1/p2` 目标格，`entity_id` 房号 |
| 11 | beginprod | `type_hash` 类型，`p2` 房号；设置侧栏生产 index |
| 12 | clickcameo | `p1` cameo 页内序号，`p2` 房号 |
| 14 | beginprod2 | `type_hash` 类型，`p2` 房号；旧的手工工厂旁路（不扣钱/不计时，仅对照） |
| 15 | cameodump | dump 侧栏 cameo 状态 |
| 16 | cameoact | 按类型名定位 cameo 并调用 `SelectClass::Action` |
| 22 | swfire2 | `p1/p2` 起点格，`entity_id` 终点格打包 `(y<<16)|x`，`type_hash` 超武名 |
| 23 | swcharge | `type_hash` 超武，`p2` 房号；测试/训练辅助，直接设为 ready |
| 24 | beginprod3 | `type_hash` 类型，`p2` 房号；`CanBuild` 预检后调 `HouseClass::BeginProduction`，引擎扣钱/计时/排队 |

## 4. Python 接口：ra_r_bridge.Bridge

### 4.1 快速接线

```python
import sys
sys.path.insert(0, r"E:\RA_r\tools")
from ra_r_bridge import Bridge

b = Bridge(r"E:\RA_r\.local\instances\inst09", wait=5.0).attach()

print(b.state()["frame"])
print(b.state()["money"])
print([(e["id"], b.name_of(e), b.cell_of(e))
       for e in b.my_units()])
```

`Bridge` 默认 `wait=5.0` 秒；每个写方法都会轮询槽回执。

### 4.2 读接口

| 方法 | 用途 |
|---|---|
| `state(entities=False, limit=None, ...)` | 头部 + 可选过滤实体 |
| `entities(**filters)` | 实体表；`relation` 支持 1/2/3/4 或 self/ally/enemy/neutral |
| `my_units()` / `enemy_units()` / `find(name)` | 常用实体查询 |
| `name_of(entity)` | `type_hash` → 显示名 |
| `type_of(name_or_ini)` | 类型目录单条（含 ini_name/ini_id） |
| `production()` | 当前生产队列（建筑/单位/空军），含进度和 flag |
| `supers(house=None, ready_only=False)` | 超武列表、ready、charge_left |
| `terrain()` / `terrain_cell()` / `terrain_changes()` | 地形快照/单格/变化 |
| `can_place(x,y)` / `place_state()` / `place_mask()` | 放置查询 |
| `can_build(type_name)` / `build_table()` | 建造可用性三态 |
| `sidebar()` / `sidebar_types()` | 侧栏 cameo 摘要 |
| `alive()` / `liveness()` | 存活旁路 |

### 4.3 写接口

| 方法 | 用途 |
|---|---|
| `move(unit, x, y)` | 移动 |
| `attack(unit, target_id)` | 攻击 |
| `stop(unit)` | 停止/守卫 |
| `deploy(unit)` | 展开 MCV |
| `resolve_type(name_or_ini)` | 按显示名/INI 名解析类型身份（`hash/ini_name/ini_id/kind`），**不读侧栏 BuildType** |
| `build(type_name)` | **模型唯一生产入口**：解析类型后走 `beginprod3`，引擎自己扣钱/计时/排队 |
| `produce(type_name, legacy=False)` | 默认转发到 `beginprod3`；`legacy=True` 才走旧的 `beginprod2` 旁路（仅供对照） |
| `place(x, y, type_name="")` | 放第一个待放置建筑 |
| `beginprod(type_name, legacy=False)` | 默认转发到 `beginprod3`；`legacy=True` 才设侧栏 index |
| `beginprod3(type_name)` | **引擎原生生产入口**：直接调 `HouseClass::BeginProduction(0x4FA350)`，不在 native 里伪造工厂 |
| `beginprod2(type_name)` | 旧的手工工厂旁路；不扣钱、不计时，仅用于排查 |
| `cameoact(type_name)` | 直接调用 cameo Action；会切换 tab，不推荐训练主路径 |
| `mission(unit, mission, target=0)` | 通用任务；`enter`/`capture` 等别名 |
| `enter(unit, target)` | 步兵进运输载具/建筑 |
| `capture(unit, target)` | 工程师占领 |
| `swfire(sw_name, x, y)` | 单段超武 |
| `swfire2(sw_name, src, dst)` | 两段式；Chrono Sphere 起点/终点 |
| `swcharge(sw_name)` | 测试/训练辅助：直接设为 ready |
| `pause()` / `resume()` / `step(n)` | 帧控制 |
| `raw(opcode, ...)` | 排查用原始命令 |

### 4.4 典型训练调用

```python
# 建筑 + 防御并行（不需要切栏）
b.beginprod3("GAPOWR")      # 建筑
b.beginprod3("GAPILL")      # 防御
p = b.production()["prod"]  # 两条都应出现
b.place(80, 120)
b.place(75, 123)

# 步兵进载具：先把步兵移动到载具相邻格
b.move(gi_id, vx, vy, wait=5)
b.enter(gi_id, ifv_id, wait=5)
# 若第一次 enter 时距离较远，它会设置目的地；到达相邻后请再下一次 enter

# Chrono Sphere 两段式
b.swfire2("Chrono Sphere", (src_x, src_y), (dst_x, dst_y))
```

### 4.5 类型名口径

- `beginprod3` / `produce` / `place` / `canbuild` 同时接受：
  - INI 段名，例如 `GAPOWR`
  - 引擎显示名，例如 `Allied Power Plant`
- 显示名可能重复；训练主键建议用 `ini_name` 或 `hash + ini_id`。
- `place` 的 `type_name` 只用于回执/日志，不参与选择对象；**必须先 `beginprod3` 再 `place`**，且一次 `place` 放当前第一个待放建筑。

### 4.6 不依赖 BuildType 的类型识别与生产 lane

**不要读 `BuildType.ItemType/ItemIndex`。** MO/Ares 的侧栏结构和 stock YR 不同，实测 MO 上 `cameodump` 全是 `abs=0 itemIdx=0`，`cameoact` 返回 `-24`；这不是调用方的问题。

训练侧统一使用：

```python
info = b.resolve_type("GAPILE")
# {name, hash, ini_name, ini_id, kind, ...}
r = b.build("GAPILE")          # 内部 -> beginprod3
```

类型身份来自 **obs 类型目录 + 引擎类型对象**，不是侧栏：

- 显示名 / INI 名 → `hash + ini_id + ini_name`
- `kind`：1 建筑 / 2 载具 / 3 步兵 / 4 空军 / 5 超武
- 建筑再由 native `BuildingTypeClass::BuildCat` 判断普通建筑/防御
- 合法性：native 先调 `HouseClass::CanBuild(type,false,true)`，只有 `Buildable` 才调 `BeginProduction`；`BeginProduction` 自身不拦科技/前置
- 生产 lane 由引擎按类型和工厂自动路由；建筑/防御是两条独立 lane（native 只传防御标志），步兵/载具/空军各自工厂

因此模型只需要输出：

```text
build(type_id, target_cell?)
```

不需要输出 tab、cameo、是否并行，也不需要知道建筑/防御是两条 lane。

如果确实需要把**已点击的 cameo** 映射回类型（只影响 UI/诊断），应另建 shadow map：在 `SidebarClass::AddCameo` 被调用时记录 `(tab, index, type)`，不要从 `BuildType` 反读。当前生产路径不需要这个映射。

---

## 5. 启动与装配

### 5.1 构建 DLL

```powershell
pwsh native/yr_hook/build.ps1
```

产物：

```text
native/yr_hook/build/yr_hook.dll
```

脚本会：

1. 生成 `patches.generated.h`
2. 用 MSVC x86（`vcvars32.bat`）编译
3. 校验 `.syhks00` / `.syexe00` 段和导出

### 5.2 准备实例

```powershell
pwsh scripts/instance_deploy.ps1 `
  -InstanceDir .local\instances\inst09 `
  -Color 7 -Side 2 -Scenario Barrel.mmx `
  -AIPlayers 0 -HumanHouses 1 -UnitCount 6 `
  -Headless 1 -NoWindow 1 -SkipRender 1 `
  -GameSpeed 2 -ObsFilter 1
```

该脚本会：

- 复制 `Syringe.exe`
- 复制最新的 `yr_hook.dll`
- 准备地图
- 按参数生成 `SPAWN.INI`
- 可选关闭影片/声音

### 5.3 启动与显示模式开关

一键切换图形化 / headless：

```powershell
# 图形化：可见窗口 + 正常渲染
pwsh scripts/launch_mode.ps1 -Mode graphical

# headless：无窗口 + SkipRender
pwsh scripts/launch_mode.ps1 -Mode headless
```

- 会先停止目标实例的 `gamemd.exe`，重新部署 `SPAWN.INI`，再启动 Syringe。
- 只停止目标实例；若还有其他 `gamemd.exe` 在跑会拒绝启动（避免 AutoPlayMutex 卡死）。
- 显示/绘制/窗口是启动期配置，**切换必须重启**，不能在不重启的情况下可靠热切换。
- 默认 `-Attempts 2`：图形化偶发 NVIDIA `nvd3dum.dll` 启动崩溃时会自动重试一次。

等价的底层启动：

```powershell
Start-Process -FilePath "$inst\Syringe.exe" -ArgumentList 'gamemd.exe','-i=yr_hook.dll','--handshakes','--detach' -WorkingDirectory $inst
```

旧的可见窗口脚本仍可作回退：

```powershell
pwsh .local/tools/launch_graphical.ps1
```

它内部等价于：

```powershell
Start-Process -FilePath "$inst\Syringe.exe" `
  -ArgumentList 'gamemd.exe','-i=yr_hook.dll','--handshakes','--detach' `
  -WorkingDirectory $inst
```

无画面/训练实例：在 `SPAWN.INI` 使用 `Headless=1`、`NoWindow=1`、`SkipRender=1`。

### 5.4 连接

游戏进入对局（`in_match=1`）后：

```python
b = Bridge(inst).attach()
if not b.connected():
    raise RuntimeError("obs 不可用")
```

重要：

- `Bridge` / `yr_observe` / `yr_cmd` 都按实例目录算共享内存 tag；不要手工拼映射名。
- `in_match` 不够判断换局，**以 `match_id` 变化为准**。
- `ObsFilter=1` 时敌方经济/未探明实体为未知；全知调试用 `0`。
- `HumanHouses=2` 可在同一进程内注册两个受控玩家。

### 5.5 旧启动器说明

`tools/yr_launch.py` 是早期“直接启动 + 校验补丁 + 打补丁”的工具，**不注入 `yr_hook.dll`**，因此不会产生 obs/ctrl 通道。  
需要观测/命令时，使用 `instance_deploy.ps1` + `Syringe.exe` 这条接线。

### 5.6 Mental Omega 的接线

MO 不走 `instance_deploy.ps1`，而是用 `E:\Mental Omega` 的 `Syringe.exe` + 计划任务：

```powershell
Start-ScheduledTask -TaskName 'VOLKNET-MO-Launch'
```

- 配置文件是 `E:\Mental Omega\RA_r.ini`（**不是** `SPAWN.INI`；MO 的 cncnet5 会重写后者）。
- 钩子清单是 `E:\Mental Omega\yr_hook.dll.inj`，Ares 占用的站点已剔除。
- 2026-10-21 已把当前构建（obs v14 / ctrl v5，233,984 B，`7D13404C…`）复制到 MO；旧 DLL/配置/日志在 `_yr_hook_backup_20261019_080537`，重复 hook DLL 归档在 `_yr_hook_archive_20261021`。
- 启动后日志确认 `ctrl v5`、`obs layout v14`、`match: begin`；`Bridge(E:\Mental Omega).attach()` 读取和 `stop` 写入均可用。
- MO 仍有 CopyProtect 两处签名失配、spawn 调用点 FAIL（cncnet5 抢开局），均为已知预期，不影响钩子加载和观测。

---

## 6. 当前已修问题与行为

### 6.1 建筑/防御并行

- `beginprod3` 先 `CanBuild` 预检，再直接调用 `HouseClass::BeginProduction(0x4FA350)`：native 只传类型、类型索引和防御标志，**不创建 FactoryClass、不手工扣钱、不手工推进度**。
- 引擎自己完成：建工厂、扣钱、计时、排队、完工；建筑完工后由 `place` 落地。
- `Bridge.build()` / `produce()` / `beginprod()` 默认走 `beginprod3`；`beginprod2` 只保留作旧旁路（不扣钱/不计时，供对照）。
- 防御由 `BuildingTypeClass::BuildCat == BuildCat::Combat` 识别，native 给 `BeginProduction` 传防御标志；建筑与防御两条 lane 仍可并行。
- 实测（2026-10-19，MO）：
  - `GAPILE`：50000 → 49500，约 14.8 s 完工，`place` 成功
  - `GGI`：49500 → 49250，自动释放，`owned_infantry=1`
  - `GAPILL`：49250 → 48850，防御 lane 完工
  - `GACSPH`（无 Battle Lab）：`-24`，钱不变、队列为空
- native 在 `BeginProduction` 前仍保留 `CanBuild == Buildable` 的硬拦截；实测无 Battle Lab 的 `GACSPH` 返回 `-24`，钱不变、队列为空。
- 引擎入口负责扣钱、计时、排队和完工；不再手工改 `FactoryClass`/`Production.Value`。

### 6.2 Chrono Sphere 两段式

Chrono 是**两个超武**：

- `Chrono Sphere` 记起点
- `Chrono Warp` 落终点

`swfire2` 使用 `HouseClass::Fire_SW`：

```text
Fire_SW(ChronoSphere, src)
Fire_SW(ChronoWarp, dst)
```

前置条件：

- 两个超武都在本机玩家 `Supers` 中
- `Chrono Sphere` ready
- **电力输出严格大于消耗**；`200/200` 会返回 -37，`400/200` 成功

实测单位从 `(78,122)` 到 `(82,122)`。

### 6.3 步兵进载具

`Mission::Enter` 直接 `QueueMission` 会让运输载具消失。当前原生代码对运输载具使用：

```text
Limbo
→ 清 QueueUpToEnter / OnBridge / NextObject
→ AddPassenger
→ Transporter
```

实测 GI → IFV：GI 消失、IFV 保留、`passengers=1`。

限制：

- 只有相邻时直接入舱
- 远距离时 `enter` 只设置目的地；步兵到达相邻格后**再下一次 `enter`**
- 不会自动等待/自动入舱

### 6.4 侧栏视觉清理

`place` 成功后会遍历 4 个 tab 的 cameo，清理：

- `CurrentFactory == pPlaceFactory`
- 或对应工厂 `Object == nullptr`

清理字段：

```text
BuildType::CurrentFactory
BuildType::Progress.Value
BuildType::Progress.Rate
BuildType::Progress.HasChanged
BuildType::Progress.Timer
```

实测 headless：`cameoact` 建 GAPOWR → `place` 后所有 cameo `factory=00000000`。

`cameoact` 本身仍会 `SetTab`；训练侧使用 `beginprod3` 时不触碰侧栏，因此不会出现该视觉状态。

### 6.5 `swcharge`

- opcode 23，测试/训练辅助
- 直接把指定超武设为 ready
- 不替代真实充能逻辑；正式对局可不用

### 6.6 v11 新增字段（R9–R13，2026-10-19 实测）

obs 从 v10 升到 **v11**，ctrl 从 v4 升到 **v5**；Python 侧 yr_observe.VERSION = 11、yr_cmd.VERSION = 5。

| 需求 | 交付 | 读法 |
|---|---|---|
| R9 格坐标边界 | obs 头部 map_min_x / map_min_y / map_max_x / map_max_y / map_bounds_valid | 来源 MapClass::MapCoordBounds（LTRB，单位=格，闭区间）；它是**包围盒**，不是每格都合法。实测 125×125 图边界 1..125，但 (1,1)/(125,125) 的 canmove 仍是 0；候选先按边界裁剪，再逐格问 canmove |
| R10 对象代次 | 实体 unique_id（引擎 AbstractClass::UniqueID）；同时 id 不再复用 | 身份键 = (id, unique_id)。同地址新对象会拿到新 id；对象销毁后连续两帧没再看到就置空 EntityPtrFor。实测 MCV id=1 展开后新建筑 id=3、unique_id=1055261，旧 id stop 返回 -3 |
| R11 deploy 后置状态 | ctrl 槽 post_state / post_entity_id（v5） | -1 不适用 / 0 没有产物 / 1 已确认新建筑（post_entity_id 可直接用）/ 2 已受理但当前帧还看不到（继续观测）。实测 MCV deploy 返回 post_state=2，约 2 s 后建筑才出现在实体表 |
| R12 满血量 | 实体 max_health = ObjectTypeClass::Strength；-1 = 未知 | hp_ratio = health / max_health；实测 MCV 2000/2000、建造厂 2500/2500 |
| R13 断电累计 | obs 头部 power_low_frames / power_low_streak / power_low_last_frame | power_low_frames 本局单调；两次决策各取一次相减 = 期间真实断电帧数。PowerDrain > PowerOutput 才算断电，相等不算。实测卖电厂后 60/80，power_low_frames/streak 均为 4330 |

**R9 的消费端也改了**：`PlaceStart` 之前把 `MapRect`（61×65，场景矩形）当格阵，大地图 x>60/y>64 扫不到；
现在改用 `MapCoordBounds`（125×125 = 15,625 格，实测 ok=5934），`PlaceTick` 的换图检查同步。

**启动崩溃修复（与 R9–R13 同批）**：WritableByteAt 之前只查 MEM_COMMIT 与保护位，没查 PAGE_GUARD；
MuteAll 在 0xA8EC74 命中 guard page 时抛 0x80000001 @ yr_hook+0x973D，游戏直接死。
现在 guard page / PAGE_NOACCESS 一律判为不可写，启动日志会写 audio: master switches deferred，不再崩。

**实测环境**：E:\Mental Omega，Syringe 计划任务，spawnmap 125×125；Bridge(E:\Mental Omega).attach() 读到 layout v11 / ctrl v5；
py -3 tools/protocol_contract.py --instance "E:\Mental Omega" 静态+活段均通过。

### 6.7 侧栏“等待”与建筑落地动画修复（2026-10-20，已图形化确认）

根因有五层：
1. place 直接调 Unlimbo 绕过原版侧栏放置流程，落地后曾把 FactoryClass::IsSuspended 留成 true。
2. 引擎随后会把同一工厂重新写回 IsSuspended=1、Production.Value=54；SetObject/Suspend/CompletedProduction 都没有被调用（实测计数为 0），是直接写字段。
3. MO/Ares 的侧栏绘制源是 Ares 的 RulesExt::TabCameos[4]（DynamicVectorClass<CameoDataStruct>），不是 stock StripClass::Cameos；stock 的 ItemType/ItemIndex 在 MO 上全为 0。Ares 向量里的 CurrentFactory/unknown_10/Progress 才是“等待/就绪”的直接来源。
4. 只按 Value==54/IsSuspended 清理会误杀合法状态：生产完成、仍在 limbo 等待放置的建筑本来就应该显示“就绪”和 cameo 动画。
5. 自动 Unlimbo 会走一条与手动放置不同的捷径：在 0x44D686 提前执行 Place，跳过 BeginMode(0/0/1)，所以建筑落地但没有 buildup 动画。

修法：
- place 仍调用 pReady->Unlimbo(crd, dir)；不再额外调 Place(false)（那会二次 Unlimbo）。
- 新增 g_autoUnlimbo：自动 Unlimbo 前置 1；在 0x44D686（10 字节，push 0 / mov ecx,esi / call [eax+0x4dc]）跳过这次提前 Place。手动路径保持原样（handler 手动执行原 Place）。
- 跳过之后，引擎按正常顺序执行 BeginMode(0/0/1) → Place → ActuallyPlacedOnMap=1；trace 已验证与手动放置同序。
- 落地后彻底释放工厂：Object=null；IsSuspended/IsManual/OnHold=false；Production.Value/Rate=0；Step=1；Timer.Stop()。
- cameo 清理条件改成“工厂已无活产物”：有 Object 且（非建筑或 InLimbo）→ 保留；Object 已落地（InLimbo=0）或 Object=null 且队列空 → 才清；另外 Production.Value 在 1..53 时保留，避免建造中动画被清。
- 扫描 Ares.dll 可写节，找 4 个连续、vtable 相同、CameoCount 与 stock Tabs 一致的 DynamicVectorClass<CameoDataStruct>；缓存为 g_aresCameoVec。
- 在 TabCameoListClass::Draw 入口（0x6A956E，7 字节）清 Ares 向量；在 stock 读取 CurrentFactory 之前（0x6A9812，5 字节）清 stock 条目；SidebarClass::Draw（0x6A6C30，9 字节）仅在 in_match 时兜底。
- place 成功后调 RequestSidebarRepaint()（只置 SidebarNeedsRedraw / SidebarBackgroundNeedsRedraw / 四个 tab 的 AllowedToDraw+NeedsRedraw），否则 Ares 的 cameo 表面会保留旧像素。

验证：
- 手动/自动 trace 对齐：set-build-up → BeginMode(0/0/1) → Place → set-actual。
- 生产完成、未放置时“就绪”正常；建造中进度动画保留。
- place 后侧栏覆盖层消失；自动放置能看到落地 buildup 动画（用户目视确认）。
- 数据侧：place accepted、frame 推进、owned_buildings 增加、production() 清空，进程无崩溃。
- 6.7 验证构建：233,472 B / MD5 2B58FD441A5655F366D4772AFCB0AB86。
- 注意：Ares 向量靠内存扫描定位，换 Ares 版本后要重新确认；opcode 26/27 与 yr_trace.log 是定位用诊断，可后续清理。

**2026-12-04 自动放置重复播放修复**：对齐调用顺序还不够。自动放置先开始施工动画并排入 `Construction`，但引擎之前会等动画接近结束才接手该任务。任务开始时第二次 `BeginMode(Construction)` 会把动画归零。停火线旧版抽查的 20 栋自动放置建筑均出现这个重播；兵营在第一遍已经走到第 24 帧后又重来，最终仍只落地一次。

现在直接放置成功后，只为身份匹配、仍在施工且原生 `Construction` 已排队的产物调用 `NextMission()`。施工任务、动画推进、正式落地仍由引擎处理；升级、原版手动放置和基地车展开不走此分支。跟踪日志按对象 `uid` 记录游戏帧、调用来源和动画进度：两次原生初始化可以发生在同一个游戏帧，此时动画尚未推进。落地后的门开合使用 `Open` 任务和待机状态，不能用待机调用次数推断施工动画重播。

### 6.8 战役侧栏崩溃修复（2026-10-21）

症状：从客户端或直接 Syringe 拉起战役（AREDDAWN.MAP）后数十秒内 C0000005，Ares 异常栈返回地址为 `0x6A9812`，崩溃 EIP 在 `yr_hook.dll` 的 cameo 回调内。

根因：
- `0x6A9812` 的原指令是 `mov ecx,[ecx+0x64]`，cameo 条目指针在 **ECX**；旧实现取 `R->EAX()`，把 EAX 当成条目指针。战役里 EAX=0x90C3C033，`+0x64` 得到的“工厂”是野指针，`FactoryStillShowsCameo` 解引用即崩。
- 根目录的 `yr_hook_prev.dll` / `yr_hook_backup_20261019_184147.dll` 也会被 Syringe 当成独立 hook DLL 加载，导致同一批地址有多份 hook；已移到 `_yr_hook_archive_20261021`。

修法：
- 改用 `R->ECX()`，先 `IsBadReadPtr(e,0x70)`；
- 工厂指针先用 `IsLiveFactory` 验证仍在 `FactoryClass::Array` 中，再调用 `FactoryStillShowsCameo`；
- `SidebarClass::Draw` 的 stock cameo 兜底同样验证 `BuildType::CurrentFactory`。

验证：
- 战役连续两次拉起（60s / 45s）无崩溃；`yr_hook.log` 有 `obs: pre-sidebar`，侧栏绘制路径已实际执行。
- Syringe 日志只识别 `yr_hook.dll`，`Done (2571 hooks added)`。
- 6.8 验证构建：233,984 B / MD5 `3C57CFCAB425968BF71454A6C811BFE2`。

### 6.9 战役控制权标志（obs v12，2026-10-21）

- 引擎字段：`ScenarioClass::UserInputLocked`（`ScenarioClass::Instance + 0x35A2`）与全局输入门 `0xA8ED9C`。战役触发器动作 **0x2E Lock input / 0x2F Unlock input** 会同时改写两者；模态对话框/暂停也会置位。
- obs v12 头部新增 `user_input_locked`（两者任一为 1 即 1）与 `can_operate`（`in_match && !locked && !defeated && !ctrl.paused`）。
- 实测 AREDDAWN：帧 1 的日志为 `control: user_input_locked=1 can_operate=0`，帧 931 变为 `user_input_locked=0 can_operate=1`；中间帧 473 读取仍为锁定。模型应在 `can_operate=0` 时不下发操作。
- 版本/尺寸：obs **v12**，`sizeof(ObsBlock)=3,711,472`；契约测试通过。v12 验证构建 233,984 B / MD5 `942A56CD06712EB8A14DDE402552C2CC`。

### 6.10 部署能力与状态（obs v14，2026-10-21）

- 实体表 v13/v14 新增 5 个 long：`can_deploy`（类型级是否支持部署）、`is_deployed`（是否已部署）、`deploy_state`（0 未部署 / 1 部署中 / 2 已部署 / 3 取消部署中）、`deploy_kind`（0 无 / 1 变建筑 / 2 原地固定 / 3 载具模式 / 4 飞行器模式 / 5 建筑切主要）、`is_primary`（建筑是否主要建筑）。
- 类型来源：步兵 `InfantryTypeClass::Deployer`；载具 `UnitTypeClass::DeploysInto` / `DeployToFire` / `IsSimpleDeployer`；飞行器近似用 `DeployTime > 0`。**不能**把 `DeployTime > 0` 泛化到载具：实测 Stryker IFV `DeployTime=0.021` 但部署无效果，GI `DeployTime=0` 但 `Deployer=1`。
- 状态来源：步兵 `InfantryClass::IsDeployed()`；载具 `UnitClass::Deployed` 与 `Deploying/Undeploying`；飞行器没有稳定布尔字段（Mission 28 是 Wait，不能冒充部署），只保留 `IsDeploying` 过渡；建筑用 `is_primary` 表示主要建筑。
- 实测 AREDDAWN：Bulldog `can_deploy=1/kind=3`，Stryker `can_deploy=0`，GI `can_deploy=1/kind=2`，Engineer `can_deploy=0`；GI `deploy` 后 `is_deployed=1/state=2`，再 deploy 收起回 0；兵营 `deploy` 后 `is_primary` 143→1，再对 178 deploy 则 178→1、143→0。
- 版本/尺寸：obs **v14**，`sizeof(ObsBlock)=4,039,152`；实体 116 B（29×long）；契约测试通过。当前构建 233,984 B / MD5 `7D13404C8BBA1C04649728B873851973`。
- 命令：`deploy`（opcode 4）现已支持 Unit（MCV/可展开载具）、Infantry（GI/Guardian GI 部署/收起，`TechnoClass::ClickedEvent(EventType::Deploy)`）、Building（切换主要建筑；先 ClickedEvent，失败用 `TogglePrimaryFactory`/`SetPrimaryFactory` 兜底，必要时懒建 `FactoryClass`）。

---

## 7. 已验证证据

| 项 | 实例/结果 |
|---|---|
| 建筑+防御并行 | 可见 inst09：GAPOWR + GAPILL 同时生产，tab 0，均落地 |
| 科技前置拦截 | MO 实测：无 Battle Lab 时 `beginprod3("GACSPH")` → -24，钱不变、队列为空；合法 `GAPILE`/`GAPILL`/`GGI` 仍 accepted |
| Chrono 低电力 | 0/200、200/200 → -37，拒绝 |
| Chrono 高电力 | 400/200 → accepted，单位 (78,122)→(82,122) |
| 步兵进载具 | 可见实例 GI→IFV，IFV passengers=1 |
| cameo 清理 | headless：place 后 cameodump 全部 factory=0 |
| 构建 | `native/yr_hook/build/yr_hook.dll` 编译通过 |

日志/脚本：

- `.local/instances/inst09/yr_hook.log`
- `.local/tools/accept15_build.py`
- `.local/tools/accept15_enter.py`
- `.local/tools/accept_power_final.py`
- `.local/tools/accept_cameo_final.py`

---

## 8. 已知限制与下一步

1. `enter` 远距离需要二次下发；可做 pending-enter 自动入舱。
2. `cameoact` 仍切 tab；训练主路径固定用 `beginprod3`。
3. `swcharge` 是测试辅助；若要求完全正式，可移除或加配置门。
4. **模型工具面**应只暴露 `beginprod3`/`build`（及只读查询），不要暴露 `beginprod2`、`legacy=True` 或 `raw`；旧路径只建议调试使用。
4. `docs/bridge-protocol.md`、`docs/bridge-library.md` 已同步到 v12/v5；`docs/r*-answers.md`、`r7-r8-v10.md` 等是历史记录，引用时以本报告和代码为准。
5. 当前工作区改动未提交 git；交接前确认 `native/yr_hook/build/yr_hook.dll` 与实例目录中的 DLL 是同一 hash。

---

## 9. 接手快速检查清单

```text
[ ] pwsh native/yr_hook/build.ps1 成功
[ ] instance_deploy.ps1 成功，实例目录含 Syringe.exe / yr_hook.dll / SPAWN.INI
[ ] Syringe 启动后 in_match=1
[ ] Bridge(inst).attach().connected() == True
[ ] b.state() 能看到 frame/money/power
[ ] beginprod3("GAPOWR") + production() 有记录
[ ] place 成功且建筑实体出现
[ ] b.swfire2(...) 在电力充足时能移动单位
[ ] b.enter(inf, transport) 在相邻格能把 passengers 变成 1
```
