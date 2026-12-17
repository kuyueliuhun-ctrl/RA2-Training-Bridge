#!/usr/bin/env python3
"""读取实例的帧边界观测快照（obs v14–v28）。seqlock 一致性读取。

用法：
  py -3 tools/yr_observe.py --instance .local/instances/inst01 [--entities] [--limit 20]
                            [--house 0] [--relation 3] [--kind 2] [--fps 5] [--loop N --interval S]
  py -3 tools/yr_observe.py --instance DIR --terrain                # 地形摘要（地板/障碍直方图）
  py -3 tools/yr_observe.py --instance DIR --terrain-kinds          # 类型字典（下标/hash/名称/flags）
  py -3 tools/yr_observe.py --instance DIR --terrain-cell 54 34     # 单格详情
  py -3 tools/yr_observe.py --instance DIR --terrain-box 30 20 70 50  # 区域 ASCII 图
  py -3 tools/yr_observe.py --instance DIR --terrain-changes 20     # 最近变化（墙被造/树被烧/矿蔓延…）
  py -3 tools/yr_observe.py --instance DIR --terrain-ppm out.ppm    # 分类图（P6，可视检查）
  py -3 tools/yr_observe.py --instance DIR --canplace [--canplace-wait 5]  # 建筑放置查询（v8）
  py -3 tools/yr_observe.py --instance DIR --canplace-cell 30 30    # 单格：这格能不能放
  py -3 tools/yr_observe.py --instance DIR --canplace-ppm out.pgm   # 可放掩码图（白=可放）

布局版本：v28。可读取 v14–v28，其他布局会显式报错。
  v28 追加本机单位损失与成功间谍渗透事件。
  v27 追加原生 PlanningNodes 任务目标；v26 追加原生 NavQueue，各导出至多 16 项并标记截断。
  v25 扩展移动意图目标语义；v24 追加引擎格点目标与插件路径点。
  v21 追加本地玩家累计未探索可玩格位图，与探索计数共用帧号，与合法坐标位图共用矩形。
  v20 追加静态地面/水路通行位图；v19 追加本方资产损失记录。
  v18 与 v17 字节布局相同；探索计数改用引擎真实的 AltCellFlags::Mapped。v17 的探索计数不可信。
  v17 追加探索计数、建筑原生维修状态与生产暂停标志；v16 追加在产项目的支付额。
  v15 相比 v14：主快照追加本房可建造表、当前在产建筑的可放置格、地图合法坐标位图。
  v14 相比 v13：实体追加 is_primary（建筑是否主要建筑）。
  v13 相比 v12：实体追加 can_deploy / is_deployed / deploy_state / deploy_kind（部署能力与状态）。
  v12 相比 v11：header 追加 user_input_locked / can_operate（战役 Lock/Unlock input 与等效输入门）。
  v11 相比 v10：①实体加 unique_id / max_health（R10/R12）；②header 加断电累计（R13）与格边界（R9）；
  ③侧栏段（R1）正式计入版本号（此前注释写 v11 但 VERSION 仍是 10）。
  header（35×long）: magic(I) version(I) + seq frame match_id seed in_match player_index money
          power_output power_drain owned_* ×5 defeated houses entity_count type_count rng1 rng2
          obs_filter max_entities mode power_low_frames power_low_streak power_low_last_frame
          map_min_x map_min_y map_max_x map_max_y map_bounds_valid user_input_locked can_operate
  types[2048]（120 B/项）: hash kind sight ammo passengers flags ini_id name_len name[64] ini_name[24]
  entities[16384]（116 B/项 = 29×long）: id whatami type_hash house x y z health mission is_building
          target_id relation alive controllable visible veterancy_x100 passengers max_passengers cap_flags
          cargo cargo_cap cargo_units_cap unique_id max_health
           can_deploy is_deployed deploy_state deploy_kind is_primary
  ---- v6 地形区（独立 seqlock：terr_seq 奇=写入中）----
  14×long: terr_seq terr_frame terr_match_id terr_width terr_height terr_origin_x terr_origin_y
          terr_cells terr_truncated terr_scan_frame terr_change_write terr_hp_count
          terr_overlay_count terr_terrain_count
  terrOverlay[256] / terrTerrain[256]（36 B/项）: hash flags strength name[24]
  terrHp[2048]（8 B/项）: cell hp                       （可破坏物当前血量，稀疏）
  terrChanges[256]（16 B/项）: frame cell old_packed new_packed
  terrCells[262144]（4 B/项）: 见下方位域
  格阵位域: [0:3] LandType [4] 有覆盖物 [5:12] 覆盖物下标 [13] 有地表物 [14:21] 地表物下标
          [22] 桥 [23] 遮蔽 [24] 建筑 [25] 载具 [26] 步兵 [27] 飞行器 [28] 箱子 [29] 墙类 [30] 岩石
  ---- v7 生产/支援技能 ----
  4×long: prod_count prod_cap super_count super_cap
  prod[256]（24 B/项）: house kind type_hash progress_x1000 queued flags（kind 1 建筑 2 载具 3 步兵 4 飞行器；
          flags b0 完工待放 b1 本机玩家）
  supers[128]（24 B/项）: house type_hash ready charge_left recharge_time flags（flags b0 IsPresent b1 挂起
          b2 一次性 b3 需电）
  ---- v8 放置查询（独立 seqlock：place_seq 奇=写入中）----
  16×long: place_seq place_frame place_match_id place_type_hash place_house place_state place_total
          place_scanned place_ok place_width place_height place_origin_x place_origin_y
          place_req_lo place_req_hi place_flags（b0 = 地图超容量被截断）
  place_mask[262144]（1 B/格；1 = 引擎裁定"可放"；行优先 i = y*width + x，坐标 = origin + 下标）
  place_state: 0 无结果/已作废 / 1 扫描中 / 2 完成 / 负 = 错误码（-22 房没了 -28 类型不是建筑
          -29 查询被配置关闭 -30 地图尺寸无效 -31 扫描中换图）
  ---- v9 建造可用性（独立 seqlock：build_seq 奇=写入中；需求 R1）----
  16×long: build_seq build_frame build_match_id build_house build_state build_total build_scanned
          build_can build_cannot build_temp build_unknown build_req_lo build_req_hi build_flags
          build_type_hash build_catalog（build_flags b0 = 定向单类型查询）
  build_mask[2048]（下标 = 类型目录下标；0 未知 1 可造 2 不可造 3 暂不可造）
  build_reason[2048]（0 无 1 无生产建筑 2 资金不足 3 上限/临时 4 其它前置 9 无类型对象）
  build_state: 0 无结果/已作废 / 1 扫描中 / 2 完成 / 负 = 错误码（-33 查询被配置关闭 -35 启动失败
          -34 扫描中类型目录变了）
  ---- v9 停更镜像（需求 R2；写在主 seqlock 之外，主段冻结仍在更新）----
  6×long: live_seq live_writer live_tick live_state live_reason live_flags
          （state: 1 主段在按帧推进 / 0 停更；reason: 0 推进中 1 未进局 2 载入中 3 暂停 4 正在退出
            5 主段被 Obs=0 关闭 6 引擎未就绪 7 写侧异常 8 对局已结束）
"""
import argparse
import ctypes
import json
import os
import struct
import sys
import time
from ctypes import wintypes as wt

k32 = ctypes.WinDLL("kernel32", use_last_error=True)
k32.CreateFileMappingA.restype = wt.HANDLE
k32.CreateFileMappingA.argtypes = [wt.HANDLE, ctypes.c_void_p, wt.DWORD, wt.DWORD, wt.DWORD, ctypes.c_char_p]
k32.MapViewOfFile.restype = ctypes.c_void_p
k32.MapViewOfFile.argtypes = [wt.HANDLE, wt.DWORD, wt.DWORD, wt.DWORD, ctypes.c_size_t]
k32.CloseHandle.argtypes = [wt.HANDLE]
k32.CloseHandle.restype = wt.BOOL

MAGIC = 0x4F724152
VERSION = 28
ROUTE_INTENTS_VERSION = 24
NATIVE_GOAL_KIND_VERSION = 25
NATIVE_NAV_QUEUE_VERSION = 26
NATIVE_PLANNING_ROUTE_VERSION = 27
COMBAT_EVENTS_VERSION = 28
NATIVE_GOAL_NONE, NATIVE_GOAL_CELL, NATIVE_GOAL_OBJECT, NATIVE_GOAL_UNAVAILABLE = range(4)
EXPLORATION_VERSION = 18
ASSET_LOSSES_VERSION = 19
CELL_PASSABILITY_VERSION = 20
UNEXPLORED_VERSION = 21
FULL_MAP_PLACEMENT_VERSION = 22
PLAYABLE_AREA_VERSION = 23
# v10（R7）：引擎模式枚举（yrpp/GeneralDefinitions.h:872 的 GameMode）
#   -1 = 读不到（引擎未就绪）；0 战役 / 3 LAN / 4 Internet / 5 遭遇战
MODE_NAMES = {-1: "unavailable", 0: "campaign", 3: "lan", 4: "internet", 5: "skirmish"}
HEADER = ["magic", "version", "seq", "frame", "match_id", "seed", "in_match", "player_index",
          "money", "power_output", "power_drain", "owned_units", "owned_buildings",
          "owned_infantry", "owned_aircraft", "owned_navy", "defeated", "houses", "entity_count",
          "type_count", "rng1", "rng2", "obs_filter", "max_entities",
          # v10（R7）：本局引擎模式。-1 = 读不到（不要与 0 = 战役 混淆）
          "mode",
          # v11（R13）：断电累计。frames 是本局单调计数；两次决策各取一次相减 = 期间真实断电帧数。
          #   streak = 当前连续断电帧；last_frame = 最近一次断电的帧号（-1 = 本局还没断过）。
          "power_low_frames", "power_low_streak", "power_low_last_frame",
          # v11（R9）：格坐标边界（MapClass::MapCoordBounds，单位=格，闭区间）。
          #   valid=1 才可用；0 = 引擎未给出，不要把四个 0 当成 (0,0,0,0) 边界。
          "map_min_x", "map_min_y", "map_max_x", "map_max_y", "map_bounds_valid",
          # v12：战役 Lock/Unlock input（动作 0x2E/0x2F）与等效全局输入门。
          #   user_input_locked=1（含模态/暂停）时不要下发操作；can_operate 是可直接用的布尔。
          "user_input_locked", "can_operate"]
# 类型目录条目（v9 = 8×long + name[64] + ini_name[24] = 120 B）
#   hash    Fnv1a(显示名)；kind 1 建筑 2 载具 3 步兵 4 飞行器 5 超武
#   ini_id  类别内下标（= rules(md).ini 列表次序，地图/存档数字 id 同源）—— R6
#   name_len 显示名真实长度（>= TYPE_NAME_LEN 表示被截断）—— R6
#   ini_name INI 段名（如 "GAPOWR"）—— R6：类型名不完整时仍有 hash + INI id 可指代
TYPE = ["hash", "kind", "sight", "ammo", "passengers", "flags", "ini_id", "name_len"]
TYPE_NAME_LEN = 64
TYPE_INI_NAME_LEN = 24
MAX_TYPE = 2048
HOUSE = ["index", "is_human", "money", "power_output", "power_drain", "units", "buildings",
         "infantry", "aircraft", "defeated"]
MAX_HOUSE = 8
PROD = ["house", "kind", "type_hash", "progress_x1000", "queued", "flags"]
PROD_CAP = 256
SUPER = ["house", "type_hash", "ready", "charge_left", "recharge_time", "flags"]
SUPER_CAP = 128
ENT = ["id", "whatami", "type_hash", "house", "x", "y", "z", "health", "mission", "is_building",
       "target_id", "relation", "alive", "controllable", "visible", "veterancy_x100",
       "passengers", "max_passengers", "cap_flags",
       # v10（R8）：载货量（价值口径）与上限（价值 / 数量两种口径）
       "cargo", "cargo_cap", "cargo_units_cap",
       # v11（R10/R12）：身份代次 + 类型满血量
       #   unique_id = 引擎 AbstractClass::UniqueID；身份键 = (id, unique_id)，同地址新对象必然换 uid。
       #   max_health = ObjectTypeClass::Strength；-1 = 没有类型对象（未知），正数才是满血值。
       "unique_id", "max_health",
       # v13：部署能力/状态/形态（详见 C++ ObsEntity 注释）
       "can_deploy", "is_deployed", "deploy_state", "deploy_kind",
       # v14：建筑是否主要建筑（主生产/主防御/主兵营等）
       "is_primary"]
MAX_ENT = 16384

# ---- 地形区（v6）----
TERR_HDR = ["terr_seq", "terr_frame", "terr_match_id", "terr_width", "terr_height", "terr_origin_x",
            "terr_origin_y", "terr_cells", "terr_truncated", "terr_scan_frame", "terr_change_write",
            "terr_hp_count", "terr_overlay_count", "terr_terrain_count"]
TERR_DICT_FMT = "<III24s"      # hash flags strength name[24] = 36 B
TERR_DICT_SIZE = struct.calcsize(TERR_DICT_FMT)
TERR_DICT_CAP = 256
TERR_HP_CAP = 2048
TERR_CHANGE_CAP = 256
TERR_CELL_CAP = 512 * 512
TERR_MAX = 512 * 512

CELL_LAND_MASK = 0xF
CELL_HAS_OV = 1 << 4
CELL_OV_SHIFT = 5
CELL_HAS_TE = 1 << 13
CELL_TE_SHIFT = 14
CELL_BRIDGE = 1 << 22
CELL_SHROUDED = 1 << 23
CELL_BUILDING = 1 << 24
CELL_UNIT = 1 << 25
CELL_INFANTRY = 1 << 26
CELL_AIRCRAFT = 1 << 27
CELL_CRATE = 1 << 28
CELL_WALL = 1 << 29
CELL_ROCK = 1 << 30

LAND_NAMES = ["Clear", "Road", "Water", "Rock", "Wall", "Tiberium", "Beach", "Rough", "Ice",
              "Railroad", "Tunnel", "Weeds"]
LAND_CHARS = [".", "=", "~", "^", "W", "T", ",", ":", "*", "-", "o", ";"]
OV_FLAGS = {1: "wall", 2: "rock", 4: "rubble", 8: "tiberium", 16: "crate", 32: "explodes",
            64: "chain", 128: "overrides"}
TE_FLAGS = {1: "flammable", 2: "water", 4: "spawns_tiberium", 8: "veinhole", 16: "animated"}

# ---- 区段偏移 ----
TYPE_ENTRY_FMT = "<" + ("l" * len(TYPE)) + ("%ds" % TYPE_NAME_LEN) + ("%ds" % TYPE_INI_NAME_LEN)
TYPE_ENTRY_SIZE = struct.calcsize(TYPE_ENTRY_FMT)     # v9：120 B
FMT_HEADER = struct.Struct("<II" + "i" * (len(HEADER) - 2))
OBS_SEQ_OFF = 4 * HEADER.index("seq")
OBS_FRAME_OFF = 4 * HEADER.index("frame")
FMT_TYPE = struct.Struct(TYPE_ENTRY_FMT)
FMT_HOUSE = struct.Struct("<" + "i" * len(HOUSE))
FMT_ENTITY = struct.Struct("<" + "i" * len(ENT))
OBS_HOUSE_COUNT_OFF = FMT_HEADER.size + MAX_TYPE * TYPE_ENTRY_SIZE
OBS_ENTITY_OFF = OBS_HOUSE_COUNT_OFF + 4 + MAX_HOUSE * FMT_HOUSE.size
_OBS_ENTITY_COUNT_INDEX = HEADER.index("entity_count")
_OBS_TYPE_COUNT_INDEX = HEADER.index("type_count")
TYPE_ENTRY_BODY = TYPE_ENTRY_FMT[1:]                 # 不带字节序前缀，供整体 FMT 拼接
FMT = ("<II" + "l" * (len(HEADER) - 2)
       + TYPE_ENTRY_BODY * MAX_TYPE
       + "l"
       + "l" * (MAX_HOUSE * len(HOUSE))
       + "l" * (MAX_ENT * len(ENT)))
FMT_SIZE = struct.calcsize(FMT)            # 基础段字节数（地形区/生产段按偏移单独读）
SIZE_BASE = FMT_SIZE
TERR_OFF = SIZE_BASE
TERR_HDR_SIZE = 4 * len(TERR_HDR)
DICT_OFF = TERR_OFF + TERR_HDR_SIZE
TERR_OFF_OVERLAY = DICT_OFF
TERR_OFF_TERRAIN = DICT_OFF + TERR_DICT_CAP * TERR_DICT_SIZE
TERR_OFF_HP = TERR_OFF_TERRAIN + TERR_DICT_CAP * TERR_DICT_SIZE
TERR_OFF_CHANGES = TERR_OFF_HP + TERR_HP_CAP * 8
TERR_OFF_CELLS = TERR_OFF_CHANGES + TERR_CHANGE_CAP * 16
# 生产/支援技能段（v7）：位于地形区之后，按偏移单独读（主 seq 保护）
PROD_OFF = TERR_OFF_CELLS + TERR_CELL_CAP * 4
PROD_SIZE = 4 * 4 + PROD_CAP * 4 * len(PROD) + SUPER_CAP * 4 * len(SUPER)

# 放置查询段（v8）：位于生产段之后，独立 seqlock（place_seq）
PLACE_HDR = ["place_seq", "place_frame", "place_match_id", "place_type_hash", "place_house",
             "place_state", "place_total", "place_scanned", "place_ok", "place_width", "place_height",
             "place_origin_x", "place_origin_y", "place_req_lo", "place_req_hi", "place_flags"]
PLACE_HDR_SIZE = 4 * len(PLACE_HDR)
PLACE_MASK_CAP = 512 * 512
PLACE_OFF = PROD_OFF + PROD_SIZE
PLACE_MASK_OFF = PLACE_OFF + PLACE_HDR_SIZE
PLACE_STATE = {0: "none", 1: "scanning", 2: "done"}

# ---- 建造可用性段（v9，需求 R1）：结构与 place 段同形（16×long 头 + 1 B/下标掩码），独立 seqlock ----
# 语义：对"房 H 能不能造类型 T"逐类型调用引擎自己的 HouseClass::CanBuild(0x4F7870)，三态：
#   掩码取值 0 未知（未扫到/超武没有建造对象）、1 可造、2 不可造、3 暂不可造（引擎 -1）
#   原因码见 BUILD_REASON（引擎只给三态，原因是独立探针：先看"只查上限"那版，再查生产建筑/资金）
BUILD_HDR = ["build_seq", "build_frame", "build_match_id", "build_house", "build_state", "build_total",
             "build_scanned", "build_can", "build_cannot", "build_temp", "build_unknown",
             "build_req_lo", "build_req_hi", "build_flags", "build_type_hash", "build_catalog"]
BUILD_HDR_SIZE = 4 * len(BUILD_HDR)
BUILD_CAP = 2048                     # 容量 = 类型目录容量（下标一一对应）
BUILD_OFF = PLACE_MASK_OFF + PLACE_MASK_CAP
BUILD_MASK_OFF = BUILD_OFF + BUILD_HDR_SIZE
BUILD_REASON_OFF = BUILD_MASK_OFF + BUILD_CAP
BUILD_STATE = {0: "none", 1: "scanning", 2: "done"}
BUILD_LEVEL = {0: "unknown", 1: "can", 2: "cannot", 3: "temp"}
BUILD_REASON = {0: "none", 1: "no_producer_building", 2: "insufficient_funds",
                3: "at_build_limit_or_temporarily_unbuildable", 4: "other_prerequisite_or_tech",
                9: "no_type_object"}

# ---- 停更/存活镜像（v9，需求 R2）：写在主 seqlock **之外**，所以暂停/载入/退出时主段快照冻结，
# 这几个字段仍在更新，读侧据此知道"为什么停"，不会静默失读。权威副本在独立的存活段里
# （Local\\RA_r_live_<hash>，见下面的 LIVE_* / attach_live / alive_report）。
LIVE_MIRROR = ["live_seq", "live_writer", "live_tick", "live_state", "live_reason", "live_flags"]
LIVE_MIRROR_OFF = BUILD_REASON_OFF + BUILD_CAP

# ---- 矿格储量（v10，需求 R8）：独立 seqlock；u16/格 ----
# 数据来源是引擎自己的 CellClass 接口：0x485010 矿种 / 0x485020 该格矿价值。
ORE_HDR = ["ore_seq", "ore_frame", "ore_match_id", "ore_width", "ore_height", "ore_origin_x",
           "ore_origin_y", "ore_cells", "ore_truncated", "ore_total", "ore_riched",
           "ore_reserved0", "ore_reserved1", "ore_reserved2", "ore_reserved3", "ore_reserved4"]
ORE_HDR_SIZE = 4 * len(ORE_HDR)
ORE_CAP = 512 * 512
ORE_OFF = LIVE_MIRROR_OFF + 4 * len(LIVE_MIRROR)
ORE_CELL_OFF = ORE_OFF + ORE_HDR_SIZE
FMT_ORE_HDR = "<%dI" % len(ORE_HDR)
_ORE_CELLS_COUNT_OFF = 4 * ORE_HDR.index("ore_cells")
# ---- v11（R1 正解）：原生侧栏枚举段 ----
# 权威来源 SidebarClass::Instance（0x87F7E8）。侧栏槽位靠逐步造建筑解锁，
# 所以这张表随局面进展增长 —— 这才是训练侧要的 sidebar_available。
SB_CAP = 300                                  # 4 页 × 75 cameo（与 NEKO 一致）
SB_OFF = ORE_CELL_OFF + 2 * ORE_CAP
SB_HDR = ["sb_seq", "sb_frame", "sb_match_id", "sb_house", "sb_state",
          "sb_count", "sb_active_tab", "sb_flags",
          "sb_tab0", "sb_tab1", "sb_tab2", "sb_tab3",
          "sb_reserved0", "sb_reserved1", "sb_reserved2", "sb_reserved3"]
SB_HDR_SIZE = 4 * len(SB_HDR)
SB_CAMEO_OFF = SB_OFF + SB_HDR_SIZE
FMT_SB_HDR = "<%dl" % len(SB_HDR)
FMT_SB_CAMEO = "<%dl" % (4 * SB_CAP)

SIZE_V14 = SB_CAMEO_OFF + 4 * 4 * SB_CAP
# v15：这张表由游戏发布，和头部、类型目录、生产队列共用主 seq。
BUILDABILITY_HDR = ("state", "frame", "match_id", "house", "catalog_count",
                    "catalog_stamp", "generation", "reserved")
BUILDABILITY_OFF = SIZE_V14
BUILDABILITY_FMT = struct.Struct("<8i")
BUILDABILITY_MASK_OFF = BUILDABILITY_OFF + BUILDABILITY_FMT.size
PLACEMENT_OFF = BUILDABILITY_MASK_OFF + MAX_TYPE
PLACEMENT_HDR = ("state", "frame", "match_id", "house", "count", "reserved")
PLACEMENT_FMT = struct.Struct("<6i")
PLACEMENT_TYPES = 8
PLACEMENT_CELLS = 128
PLACEMENT_TYPE_HDR = ("ini_id", "type_hash", "frame", "count", "flags")
PLACEMENT_TYPE_FMT = struct.Struct("<5i")
PLACEMENT_CELL_FMT = struct.Struct("<hh")
PLACEMENT_RECORD_SIZE = PLACEMENT_TYPE_FMT.size + PLACEMENT_CELLS * PLACEMENT_CELL_FMT.size
COORDINATES_OFF = PLACEMENT_OFF + PLACEMENT_FMT.size + PLACEMENT_TYPES * PLACEMENT_RECORD_SIZE
COORDINATES_HDR = ("state", "frame", "match_id", "origin_x", "origin_y", "width", "height", "reserved")
COORDINATES_FMT = struct.Struct("<8i")
COORDINATES_BITS_OFF = COORDINATES_OFF + COORDINATES_FMT.size
PRODUCTION_PAYMENT_OFF = COORDINATES_BITS_OFF + (512 * 512 // 8)
PRODUCTION_PAYMENT_FMT = struct.Struct("<2i")
EXPLORATION_OFF = PRODUCTION_PAYMENT_OFF + PRODUCTION_PAYMENT_FMT.size
EXPLORATION_FMT = struct.Struct("<5i")
ASSET_LOSSES_OFF = EXPLORATION_OFF + EXPLORATION_FMT.size
ASSET_LOSSES_FMT = struct.Struct("<5i")
ASSET_LOSS_EVENT_FMT = struct.Struct("<iIii")
ASSET_LOSS_HISTORY = 64
ASSET_LOSS_REASONS = ("miner_destroyed", "building_destroyed", "building_transferred")
CELL_PASSABILITY_OFF = ASSET_LOSSES_OFF + ASSET_LOSSES_FMT.size + ASSET_LOSS_HISTORY * ASSET_LOSS_EVENT_FMT.size
CELL_PASSABILITY_HDR = ("match_id", "frame", "origin_x", "origin_y", "width", "height")
CELL_PASSABILITY_FMT = struct.Struct("<6i")
CELL_PASSABILITY_MASK_SIZE = 512 * 512 // 8
CELL_PASSABILITY_GROUND_OFF = CELL_PASSABILITY_OFF + CELL_PASSABILITY_FMT.size
CELL_PASSABILITY_WATER_OFF = CELL_PASSABILITY_GROUND_OFF + CELL_PASSABILITY_MASK_SIZE
UNEXPLORED_OFF = CELL_PASSABILITY_WATER_OFF + CELL_PASSABILITY_MASK_SIZE
FULL_MAP_PLACEMENT_OFF = UNEXPLORED_OFF + CELL_PASSABILITY_MASK_SIZE
FULL_MAP_PLACEMENT_HDR = ("state", "match_id", "house", "frame", "count",
                          "origin_x", "origin_y", "width", "height")
FULL_MAP_PLACEMENT_FMT = struct.Struct("<9i")
FULL_MAP_PLACEMENT_TYPE_HDR = ("ini_id", "type_hash", "frame", "flags", "count")
FULL_MAP_PLACEMENT_TYPE_FMT = struct.Struct("<5i")
FULL_MAP_PLACEMENT_RECORD_SIZE = FULL_MAP_PLACEMENT_TYPE_FMT.size + CELL_PASSABILITY_MASK_SIZE
PLAYABLE_AREA_OFF = (FULL_MAP_PLACEMENT_OFF + FULL_MAP_PLACEMENT_FMT.size
                     + PLACEMENT_TYPES * FULL_MAP_PLACEMENT_RECORD_SIZE)
SIZE_V23 = PLAYABLE_AREA_OFF + CELL_PASSABILITY_MASK_SIZE
ROUTE_INTENT_OFF = SIZE_V23
ROUTE_INTENT_HDR = ("route_state", "route_frame", "route_match_id", "route_count", "route_capacity")
ROUTE_INTENT_HDR_FMT = struct.Struct("<5i")
ROUTE_INTENT_FMT = struct.Struct("<13i")
ROUTE_INTENT_ROW_SIZE = ROUTE_INTENT_FMT.size
ROUTE_INTENT_FMT_V25 = struct.Struct("<15i")
ROUTE_INTENT_CAP = MAX_ENT
ROUTE_INTENT_ROWS_OFF = ROUTE_INTENT_OFF + ROUTE_INTENT_HDR_FMT.size
SIZE_V24 = ROUTE_INTENT_ROWS_OFF + ROUTE_INTENT_CAP * ROUTE_INTENT_ROW_SIZE
SIZE_V25 = ROUTE_INTENT_ROWS_OFF + ROUTE_INTENT_CAP * ROUTE_INTENT_FMT_V25.size
NATIVE_NAV_QUEUE_OFF = SIZE_V25
NATIVE_NAV_QUEUE_HDR_FMT = struct.Struct("<5i")
NATIVE_NAV_QUEUE_ROW_HDR_FMT = struct.Struct("<6i")
NATIVE_NAV_TARGET_FMT = struct.Struct("<5i")
NATIVE_NAV_QUEUE_TOKEN_CAP = 16
NATIVE_NAV_QUEUE_ROW_SIZE = NATIVE_NAV_QUEUE_ROW_HDR_FMT.size + NATIVE_NAV_QUEUE_TOKEN_CAP * NATIVE_NAV_TARGET_FMT.size
NATIVE_NAV_QUEUE_ROWS_OFF = NATIVE_NAV_QUEUE_OFF + NATIVE_NAV_QUEUE_HDR_FMT.size
SIZE_V26 = NATIVE_NAV_QUEUE_ROWS_OFF + MAX_ENT * NATIVE_NAV_QUEUE_ROW_SIZE
NATIVE_PLANNING_ROUTE_OFF = SIZE_V26
NATIVE_PLANNING_ROUTE_ROWS_OFF = NATIVE_PLANNING_ROUTE_OFF + NATIVE_NAV_QUEUE_HDR_FMT.size
SIZE_V27 = NATIVE_PLANNING_ROUTE_ROWS_OFF + MAX_ENT * NATIVE_NAV_QUEUE_ROW_SIZE
COMBAT_EVENTS_OFF = SIZE_V27
COMBAT_EVENTS_HDR_FMT = struct.Struct("<6i")
COMBAT_EVENT_FMT = struct.Struct("<iIiii")
COMBAT_EVENT_HISTORY = 256
SIZE_V28 = COMBAT_EVENTS_OFF + COMBAT_EVENTS_HDR_FMT.size + COMBAT_EVENT_HISTORY * COMBAT_EVENT_FMT.size
SIZE = SIZE_V28
SUPPORTED_SIZES = {14: SIZE_V14, 15: PRODUCTION_PAYMENT_OFF, 16: EXPLORATION_OFF,
                   17: ASSET_LOSSES_OFF, 18: ASSET_LOSSES_OFF, 19: CELL_PASSABILITY_OFF,
                   20: UNEXPLORED_OFF, 21: FULL_MAP_PLACEMENT_OFF, 22: PLAYABLE_AREA_OFF, 23: SIZE_V23,
                   24: SIZE_V24, 25: SIZE_V25, 26: SIZE_V26, 27: SIZE_V27, 28: SIZE_V28}

SB_STATE = {0: "unavailable", 1: "ready"}


# ---- 矿格储量（v10，需求 R8）----
def ore(p, want_grid=True, tries=300):
    """读矿格段。返回 dict：头部字段 + （want_grid 时）mask(bytes, u16/格) 与 riched_cells 列表。

    语义：ore_cell_value[i] = 该格矿**价值**（引擎 CellClass::GetContainedTiberiumValue 的口径，
    已压到 u16）；0 = 无矿。价值 / TiberiumClass::Value = 矿石「数量」，训练侧若要数量需除一下。
    """
    for _ in range(tries):
        hdr = struct.unpack(FMT_ORE_HDR, ctypes.string_at(p + ORE_OFF, ORE_HDR_SIZE))
        if not hdr[0] & 1:
            count = max(0, min(hdr[7], ORE_CAP))
            raw = ctypes.string_at(p + ORE_CELL_OFF, 2 * count) if want_grid else b""
            if hdr[0] == ctypes.c_uint32.from_address(p + ORE_OFF).value:
                return _decode_ore(hdr, raw, want_grid)
        time.sleep(0.0005)
    raise RuntimeError("ore: no consistent snapshot")


def decode_ore(raw, want_grid=True):
    """Decode ore from the same immutable copy as the main frame (OreTick runs under its seq)."""
    hdr = struct.unpack_from(FMT_ORE_HDR, raw, ORE_OFF)
    n = max(0, min(hdr[7], ORE_CAP))
    grid = raw[ORE_CELL_OFF:ORE_CELL_OFF + 2 * n] if want_grid else b""
    return _decode_ore(hdr, grid, want_grid)


def _decode_ore(hdr, raw, want_grid):
    out = dict(zip(ORE_HDR, hdr))
    # v10（R8）：预留字段的实际用途（索引不变，只是给了名字）
    out["ore_pass"] = out.pop("ore_reserved0", 0)      # 扫描轮次（每扫完一遍 +1）
    out["ore_done_frame"] = out.pop("ore_reserved1", -1)  # 上一遍扫完时的帧
    if not want_grid:
        return out
    n = len(raw) // 2
    grid = struct.unpack("<%dH" % n, raw) if n else ()
    out["mask"] = raw
    out["value"] = list(grid)
    w = out["ore_width"] or 1
    out["riched_cells"] = [
        (out["ore_origin_x"] + (i % w), out["ore_origin_y"] + (i // w), grid[i])
        for i in range(n) if grid[i] > 0
    ]
    return out

# ---- 独立存活段（v9，需求 R5）：72 B，进程启动就建，每帧都写 ----
LIVE_MAGIC = 0x4C724152
LIVE_HDR = ["magic", "version", "seq", "writer", "tick", "frame", "in_match", "match_id", "defeated",
            "state", "reason", "houses", "obs_ok", "ctrl_ok", "main_tick", "main_frame", "pid", "reserved"]
LIVE_FMT = "<II" + "l" * (len(LIVE_HDR) - 2)
LIVE_SIZE = struct.calcsize(LIVE_FMT)
# 停更/状态原因（rsn）：0 推进中 1 未进局 2 载入中 3 暂停 4 正在退出 5 主段被关闭 6 引擎未就绪 7 写侧异常 8 对局已结束
LIVE_REASON = {0: "running", 1: "pre_match", 2: "loading", 3: "paused", 4: "exiting",
               5: "obs_disabled", 6: "engine_not_ready", 7: "writer_error", 8: "match_ended"}
k32.GetTickCount.restype = wt.DWORD


def sidebar(p, types=None, tries=200):
    """原生侧栏 cameo 表（v11 / R1 正解）。

    侧栏槽位靠**逐步造建筑**解锁：只有建造厂时通常只有 1 个 cameo，
    造出电厂/兵营/兵工厂后会增长到 [5,3,4,3] 这类形态（实测）。
    返回的每一项都是引擎自己算好的「可以造」，不是我们猜的。
    """
    seq1 = seq2 = None
    hdr = cam = None
    for _ in range(tries):
        seq1 = ctypes.c_int.from_address(p + SB_OFF).value
        if seq1 & 1:
            time.sleep(0.0005); continue
        h0 = ctypes.string_at(p + SB_OFF, SB_HDR_SIZE)
        c0 = ctypes.string_at(p + SB_CAMEO_OFF, 4 * 4 * SB_CAP)
        seq2 = ctypes.c_int.from_address(p + SB_OFF).value
        if seq1 == seq2:
            hdr, cam = h0, c0
            break
        time.sleep(0.0005)
    if hdr is None:
        raise RuntimeError("sidebar: no consistent snapshot (seq=%s)" % seq1)
    return _decode_sidebar(struct.unpack(FMT_SB_HDR, hdr), cam, types)


def decode_sidebar(raw, types=None, *, by_kind_ini=None):
    """Decode sidebar from an immutable copy of the main frame."""
    return _decode_sidebar(struct.unpack_from(FMT_SB_HDR, raw, SB_OFF),
                           memoryview(raw)[SB_CAMEO_OFF:SIZE_V14], types, by_kind_ini=by_kind_ini)


def _decode_sidebar(hdr, cam, types, *, by_kind_ini=None):
    out = dict(zip(SB_HDR, hdr))
    out["sb_tab_counts"] = [out.pop("sb_tab%d" % i) for i in range(4)]
    out["sb_state_name"] = SB_STATE.get(out["sb_state"], "unknown")
    out["sb_active"] = bool(out["sb_flags"] & 1)
    n = max(0, min(out["sb_count"], SB_CAP))
    # 类型字典的 kind 与侧栏的 abs_type 是不同枚举，需要换算：
    #   obs kind: 1 建筑 2 载具 3 步兵 4 飞行器 5 超武
    #   侧栏 abs_type: 6 Building 7 BuildingType 15 Infantry 16 InfantryType
    #                 GeneralDefinitions.h：Unit=1 Aircraft=2 Building=6 Infantry=15 UnitType=40
    ABS_TO_KIND = {6: 1, 7: 1, 15: 3, 16: 3, 1: 2, 39: 2, 40: 2, 2: 4, 3: 4}
    if by_kind_ini is None:
        by_kind_ini = {(e.get("kind"), e.get("ini_id")): e for e in (types or ())}
    items = []
    ABS_NAME = {7: "building", 16: "infantry", 40: "unit", 1: "unit", 2: "aircraft"}
    for i in range(n):
        abs_type, idx, tab, cameo = struct.unpack_from("<4i", cam, 16 * i)
        ent = by_kind_ini.get((ABS_TO_KIND.get(abs_type), idx)) or {}
        items.append({
            "abs_type": abs_type,
            "abs_type_name": ABS_NAME.get(abs_type, "type%d" % abs_type),
            "index": idx,
            "tab": tab,
            "cameo": cameo,
            "name": ent.get("name"),
            "ini_name": ent.get("ini_name"),
            "hash": ent.get("hash"),
        })
    out["cameos"] = items
    return out


def prodsupers(p, tries=300, types=None):
    """生产队列 + 支援技能（读前后各取一次 seq，保证一致）"""
    seq1 = seq2 = None
    buf = None
    for _ in range(tries):
        seq1 = ctypes.c_int.from_address(p + 8).value
        if seq1 & 1:
            time.sleep(0.0005); continue
        b0 = ctypes.string_at(p + PROD_OFF, PROD_SIZE)
        seq2 = ctypes.c_int.from_address(p + 8).value
        if seq1 == seq2:
            buf = b0
            break
        time.sleep(0.0005)
    if buf is None:                       # 一直抢不到一致快照：明确报错，不要用未绑定变量
        raise RuntimeError("prodsupers: no consistent snapshot after %d tries (seq=%s)" % (tries, seq1))
    return decode_prodsupers(buf, types=types, offset=0)


def decode_prodsupers(raw, types=None, *, offset=PROD_OFF):
    """Decode production and superweapons from an immutable frame copy."""
    vals = struct.unpack_from("<%dl" % (PROD_SIZE // 4), raw, offset)
    out = {"prod_count": vals[0], "prod_cap": vals[1], "super_count": vals[2], "super_cap": vals[3]}
    b = 4
    out["prod"] = [dict(zip(PROD, vals[b + i * len(PROD): b + (i + 1) * len(PROD)]))
                   for i in range(min(max(out["prod_count"], 0), PROD_CAP))]
    b += PROD_CAP * len(PROD)
    out["supers"] = [dict(zip(SUPER, vals[b + i * len(SUPER): b + (i + 1) * len(SUPER)]))
                     for i in range(min(max(out["super_count"], 0), SUPER_CAP))]
    if types:
        name_of = {}
        for e in types:
            name_of[e["hash"]] = e["name"]
            name_of[e["hash"] & 0xFFFFFFFF] = e["name"]
        for e in out["prod"] + out["supers"]:
            hk = e["type_hash"]
            e["type_name"] = name_of.get(hk) or name_of.get(hk & 0xFFFFFFFF) or name_of.get((hk + (1 << 32)) & 0xFFFFFFFF) or "?"
    return out


def decode_buildability(raw, version):
    """Read the v15 publication's metadata and mask from the same frame copy."""
    if version < 15 or len(raw) < PLACEMENT_OFF:
        return None
    out = dict(zip(BUILDABILITY_HDR, BUILDABILITY_FMT.unpack_from(raw, BUILDABILITY_OFF)))
    out["mask"] = raw[BUILDABILITY_MASK_OFF:PLACEMENT_OFF]
    return out


def decode_placement(raw, version):
    if version < 15 or len(raw) < COORDINATES_OFF:
        return None
    out = dict(zip(PLACEMENT_HDR, PLACEMENT_FMT.unpack_from(raw, PLACEMENT_OFF)))
    if out["state"] != 1 or not 0 <= out["count"] <= PLACEMENT_TYPES:
        return None
    rows = []
    for i in range(out["count"]):
        offset = PLACEMENT_OFF + PLACEMENT_FMT.size + i * PLACEMENT_RECORD_SIZE
        row = dict(zip(PLACEMENT_TYPE_HDR, PLACEMENT_TYPE_FMT.unpack_from(raw, offset)))
        if not 0 <= row["count"] <= PLACEMENT_CELLS:
            continue
        start = offset + PLACEMENT_TYPE_FMT.size
        end = start + row["count"] * PLACEMENT_CELL_FMT.size
        row["cells"] = list(PLACEMENT_CELL_FMT.iter_unpack(memoryview(raw)[start:end]))
        rows.append(row)
    out["entries"] = rows
    return out


def decode_full_map_placement(raw, version, *, coordinates):
    """Decode complete ready-building masks paired with native map coordinates."""
    if version < FULL_MAP_PLACEMENT_VERSION or len(raw) < PLAYABLE_AREA_OFF or coordinates is None:
        return None
    out = dict(zip(FULL_MAP_PLACEMENT_HDR, FULL_MAP_PLACEMENT_FMT.unpack_from(raw, FULL_MAP_PLACEMENT_OFF)))
    geometry = ("origin_x", "origin_y", "width", "height")
    if (out["state"] != 1 or not 0 <= out["count"] <= PLACEMENT_TYPES or not out["match_id"]
            or out["match_id"] != coordinates["match_id"] or not 0 <= coordinates["frame"] <= out["frame"]
            or any(out[key] != coordinates[key] for key in geometry)):
        return None
    x, y, w, h = (out[key] for key in geometry)
    legal = int.from_bytes(coordinates["bitmap"], "little")
    mask_size = (w * h + 7) // 8
    rows = []
    for i in range(out["count"]):
        offset = FULL_MAP_PLACEMENT_OFF + FULL_MAP_PLACEMENT_FMT.size + i * FULL_MAP_PLACEMENT_RECORD_SIZE
        row = dict(zip(FULL_MAP_PLACEMENT_TYPE_HDR, FULL_MAP_PLACEMENT_TYPE_FMT.unpack_from(raw, offset)))
        if row["flags"] != 7 or not 0 <= row["count"] <= w * h:
            continue
        offset += FULL_MAP_PLACEMENT_TYPE_FMT.size
        bitmap = memoryview(raw)[offset:offset + mask_size]
        bits = int.from_bytes(bitmap, "little")
        if bits.bit_length() > w * h or bits & ~legal or bits.bit_count() != row["count"]:
            continue
        cells = []
        for byte_index, byte in enumerate(bitmap):
            while byte:
                lowest_bit = byte & -byte
                index = byte_index * 8 + lowest_bit.bit_length() - 1
                cells.append((x + index % w, y + index // w))
                byte ^= lowest_bit
        row["cells"] = cells
        rows.append(row)
    return {**out, "entries": rows}


def decode_coordinates(raw, version):
    if version < 15 or len(raw) < PRODUCTION_PAYMENT_OFF:
        return None
    out = dict(zip(COORDINATES_HDR, COORDINATES_FMT.unpack_from(raw, COORDINATES_OFF)))
    x, y, w, h = (out[k] for k in ("origin_x", "origin_y", "width", "height"))
    if out["state"] != 1 or not (0 <= x < x+w <= 512 and 0 <= y < y+h <= 512):
        return None
    out["bitmap"] = raw[COORDINATES_BITS_OFF:COORDINATES_BITS_OFF + (w * h + 7) // 8]
    return out


def decode_cell_passability(raw, version):
    """Read static navigation domains in the absolute coordinate frame."""
    if version < CELL_PASSABILITY_VERSION or len(raw) < UNEXPLORED_OFF:
        return None
    header = dict(zip(CELL_PASSABILITY_HDR, CELL_PASSABILITY_FMT.unpack_from(raw, CELL_PASSABILITY_OFF)))
    x, y, w, h = (header[k] for k in ("origin_x", "origin_y", "width", "height"))
    if not header["match_id"] or header["frame"] < 0 or not (0 <= x < x + w <= 512 and 0 <= y < y + h <= 512):
        return None
    size = (w * h + 7) // 8
    return {"ground": {**header, "bitmap": raw[CELL_PASSABILITY_GROUND_OFF:CELL_PASSABILITY_GROUND_OFF + size]},
            "water": {**header, "bitmap": raw[CELL_PASSABILITY_WATER_OFF:CELL_PASSABILITY_WATER_OFF + size]}}


def decode_production_payment(raw, version):
    """Cash invested in the local player's live factory objects, before delivery."""
    if version < 16 or len(raw) < EXPLORATION_OFF:
        return None
    paid, ready_paid = PRODUCTION_PAYMENT_FMT.unpack_from(raw, PRODUCTION_PAYMENT_OFF)
    return (paid, ready_paid) if 0 <= ready_paid <= paid else None


def decode_exploration(raw, version):
    # v17 serialized the same fields, but tested CellClass::Flags rather than the
    # AltFlags bit used by the engine's black shroud. Never score those samples.
    if version < EXPLORATION_VERSION or len(raw) < ASSET_LOSSES_OFF:
        return None
    state, frame, match, cells, total = EXPLORATION_FMT.unpack_from(raw, EXPLORATION_OFF)
    if state == 1 and frame >= 0 and match and 0 <= cells <= total <= 512 * 512 and total:
        return dict(frame=frame, match_id=match & 0xFFFFFFFF, explored_cells=cells, playable_cells=total)
    return None


def decode_unexplored(raw, version, *, exploration, coordinates):
    """Read the plane paired with this main snapshot's exploration count."""
    if (version < UNEXPLORED_VERSION or len(raw) < FULL_MAP_PLACEMENT_OFF
            or exploration is None or coordinates is None):
        return None
    legal_frame = coordinates["frame"]
    if (not 0 <= legal_frame <= exploration["frame"]
            or coordinates["match_id"] & 0xFFFFFFFF != exploration["match_id"]):
        return None

    legal = coordinates["bitmap"]
    bitmap = raw[UNEXPLORED_OFF:UNEXPLORED_OFF + len(legal)]
    bits = int.from_bytes(bitmap, "little")
    remaining = exploration["playable_cells"] - exploration["explored_cells"]
    cells = coordinates["width"] * coordinates["height"]
    if bits.bit_length() > cells or bits & ~int.from_bytes(legal, "little") or bits.bit_count() != remaining:
        return None
    return {**coordinates, "frame": exploration["frame"], "bitmap": bitmap}


def decode_playable_area(raw, version, *, exploration, coordinates, unexplored):
    """Read the static area counted by the same native exploration scan."""
    if (version < PLAYABLE_AREA_VERSION or len(raw) < SIZE_V23
            or unexplored is None or exploration is None or coordinates is None):
        return None
    legal = coordinates["bitmap"]
    bitmap = raw[PLAYABLE_AREA_OFF:PLAYABLE_AREA_OFF + len(legal)]
    bits = int.from_bytes(bitmap, "little")
    if (bits & ~int.from_bytes(legal, "little")
            or int.from_bytes(unexplored["bitmap"], "little") & ~bits
            or bits.bit_count() != exploration["playable_cells"]):
        return None
    return {**coordinates, "bitmap": bitmap}


def decode_asset_losses(raw, version):
    """The local player's proven losses, sampled independently of policy reads."""
    if version < ASSET_LOSSES_VERSION or len(raw) < CELL_PASSABILITY_OFF:
        return None
    state, match, *counts = ASSET_LOSSES_FMT.unpack_from(raw, ASSET_LOSSES_OFF)
    if state != 1 or not match or min(counts) < 0:
        return None
    total = sum(counts)
    events = []
    for index in range(max(0, total - ASSET_LOSS_HISTORY), total):
        base = ASSET_LOSSES_OFF + ASSET_LOSSES_FMT.size
        frame, uid, type_hash, kind = ASSET_LOSS_EVENT_FMT.unpack_from(
            raw, base + index % ASSET_LOSS_HISTORY * ASSET_LOSS_EVENT_FMT.size)
        if frame < 0 or not uid or not 1 <= kind <= len(ASSET_LOSS_REASONS):
            return None
        events.append(dict(sequence=index + 1, frame=frame, unique_id=uid, type_hash=type_hash,
                           reason=ASSET_LOSS_REASONS[kind - 1]))
    return dict(match_id=match & 0xFFFFFFFF, counts=dict(zip(ASSET_LOSS_REASONS, counts)), events=events)


def decode_combat_events(raw, version):
    """Decode the v28 append-only history of native mobile losses and spy infiltrations."""
    if version < COMBAT_EVENTS_VERSION or len(raw) < SIZE_V28:
        return None
    state, match, total, capacity, mobile_destroyed, spy_infiltrations = \
        COMBAT_EVENTS_HDR_FMT.unpack_from(raw, COMBAT_EVENTS_OFF)
    if (state != 1 or not match or capacity != COMBAT_EVENT_HISTORY or min(
            total, mobile_destroyed, spy_infiltrations) < 0
            or total != mobile_destroyed + spy_infiltrations):
        return None
    first = max(0, total - capacity)
    events = []
    base = COMBAT_EVENTS_OFF + COMBAT_EVENTS_HDR_FMT.size
    for index in range(first, total):
        frame, uid, actor_hash, target_hash, kind = COMBAT_EVENT_FMT.unpack_from(
            raw, base + index % capacity * COMBAT_EVENT_FMT.size)
        if (frame < 0 or not uid or not actor_hash
                or kind not in (1, 2) or (kind == 1 and target_hash != 0)
                or (kind == 2 and target_hash == 0)):
            return None
        events.append(dict(sequence=index + 1, frame=frame, unique_id=uid,
                           actor_type_hash=actor_hash, target_type_hash=target_hash, kind=kind))
    return dict(match_id=match & 0xFFFFFFFF, total=total, capacity=capacity,
                history_start_sequence=first + 1 if total else 0,
                history_complete=total <= capacity,
                counts=dict(mobile_destroyed=mobile_destroyed, spy_infiltrations=spy_infiltrations),
                events=events)

# ---- 放置查询读取（v8）----
def place(p, tries=300, want_mask=True):
    """建筑放置查询结果。place_state: 0 无结果/已作废, 1 扫描中, 2 完成, 负 = 错误码。"""
    raw = None
    for _ in range(tries):
        a = ctypes.string_at(p + PLACE_OFF, PLACE_HDR_SIZE)
        va = struct.unpack("<%dl" % len(PLACE_HDR), a)
        if va[0] & 1:
            time.sleep(0.0005); continue
        b = ctypes.string_at(p + PLACE_OFF, PLACE_HDR_SIZE)
        vb = struct.unpack("<%dl" % len(PLACE_HDR), b)
        if va[0] == vb[0]:
            raw = vb
            break
        time.sleep(0.0005)
    if raw is None:
        return None
    t = dict(zip(PLACE_HDR, raw))
    t["state_name"] = PLACE_STATE.get(t["place_state"],
                                     ("error" if t["place_state"] < 0 else "?"))
    t["truncated"] = 1 if (t["place_flags"] & 1) else 0
    if want_mask and t["place_width"] > 0 and t["place_height"] > 0 and t["place_total"] > 0:
        n = min(t["place_total"], PLACE_MASK_CAP)
        t["mask"] = ctypes.string_at(p + PLACE_MASK_OFF, n)     # bytes: 1 = 可放
    return t


def place_cell(t, x, y):
    """按地图坐标读一个格子的判定：1 = 可放 / 0 = 不可 / None = 越界或还没扫到"""
    gx = x - t["place_origin_x"]
    gy = y - t["place_origin_y"]
    if gx < 0 or gy < 0 or gx >= t["place_width"] or gy >= t["place_height"]:
        return None
    i = gy * t["place_width"] + gx
    mask = t.get("mask", b"")
    if i >= min(t["place_scanned"], len(mask)):
        return None
    return mask[i]


def write_place_pgm(t, path):
    """把可放掩码写成 PGM（P5，白=可放，黑=不可放或未扫描）"""
    w, h = t["place_width"], t["place_height"]
    mask = t.get("mask", b"")
    n = min(t["place_scanned"], len(mask))
    with open(path, "wb") as f:
        f.write(b"P5\n%d %d\n255\n" % (w, h))
        for y in range(h):
            row = bytearray(w)
            base = y * w
            for x in range(w):
                i = base + x
                if i < n and mask[i]:
                    row[x] = 255
            f.write(bytes(row))

# ---- 建造可用性读取（v9，需求 R1）----
def build(p, tries=300, want_mask=True):
    """建造可用性查询结果。build_state: 0 无结果/已作废, 1 扫描中, 2 完成, 负 = 错误码。

    返回的 mask/reason 按**类型目录下标**索引（与 types[] 一一对应）。
    """
    raw = None
    for _ in range(tries):
        a = ctypes.string_at(p + BUILD_OFF, BUILD_HDR_SIZE)
        va = struct.unpack("<%dl" % len(BUILD_HDR), a)
        if va[0] & 1:
            time.sleep(0.0005); continue
        b = ctypes.string_at(p + BUILD_OFF, BUILD_HDR_SIZE)
        vb = struct.unpack("<%dl" % len(BUILD_HDR), b)
        if va[0] == vb[0]:
            raw = vb
            break
        time.sleep(0.0005)
    if raw is None:
        return None
    t = dict(zip(BUILD_HDR, raw))
    t["state_name"] = BUILD_STATE.get(t["build_state"], ("error" if t["build_state"] < 0 else "?"))
    t["single"] = 1 if (t["build_flags"] & 1) else 0
    if want_mask:
        n = min(t["build_catalog"], BUILD_CAP)
        t["mask"] = ctypes.string_at(p + BUILD_MASK_OFF, n)
        t["reason"] = ctypes.string_at(p + BUILD_REASON_OFF, n)
    return t


def build_entries(t, types):
    """把建造段的掩码解成逐类型的一行（只给"已评估"的条目）。"""
    out = []
    mask = t.get("mask", b"")
    reasons = t.get("reason", b"")
    n = min(t["build_total"], len(mask)) if t.get("single") else len(mask)
    start = 0
    if t.get("single") and t["build_type_hash"]:
        start = next((i for i, e in enumerate(types) if e["hash"] == t["build_type_hash"]), 0)
        n = 1
    for k in range(n):
        i = start + k
        if i >= len(mask):
            break
        lvl = mask[i]
        rsn = reasons[i] if i < len(reasons) else 0
        e = types[i] if i < len(types) else {}
        out.append({"index": i, "hash": e.get("hash"), "name": e.get("name"), "ini_name": e.get("ini_name"),
                    "ini_id": e.get("ini_id"), "kind": e.get("kind"),
                    "level": lvl, "level_name": BUILD_LEVEL.get(lvl, "?"),
                    "reason": rsn, "reason_name": BUILD_REASON.get(rsn, "?")})
    return out


def build_cell(t, types, hash_or_index):
    """按类型 hash（推荐）或目录下标读一条建造裁定；返回 dict 或 None（还没扫到）。"""
    idx = None
    if isinstance(hash_or_index, str):
        for i, e in enumerate(types):
            if e["name"] == hash_or_index or e["ini_name"] == hash_or_index:
                idx = i
                break
        return None if idx is None else build_cell(t, types, idx)
    idx = int(hash_or_index)
    if idx < 0:
        for i, e in enumerate(types):
            if e["hash"] == (idx & 0xFFFFFFFF) or e["hash"] == idx:
                idx = i
                break
    mask = t.get("mask", b"")
    if idx is None or idx < 0 or idx >= len(mask) or idx >= t["build_scanned"] + (0 if t.get("single") else 0):
        if t["build_state"] == 1 and (idx is None or idx >= t["build_scanned"]):
            return None                     # 扫描还没走到这个下标
    if idx >= len(mask):                      # 类型下标超出本次扫描写入的掩码长度（未评估到）
        e0 = types[idx] if idx < len(types) else {}
        return {"index": idx, "hash": e0.get("hash"), "name": e0.get("name"),
                "ini_name": e0.get("ini_name"), "ini_id": e0.get("ini_id"), "kind": e0.get("kind"),
                "level": 0, "level_name": BUILD_LEVEL.get(0, "unknown"),
                "reason": 0, "reason_name": BUILD_REASON.get(0, "none"),
                "state": t["build_state"], "state_name": t["state_name"],
                "note": "not evaluated yet (index beyond scanned mask)"}
    lvl = mask[idx]
    rsn = t["reason"][idx] if idx < len(t.get("reason", b"")) else 0
    e = types[idx] if idx < len(types) else {}
    return {"index": idx, "hash": e.get("hash"), "name": e.get("name"), "ini_name": e.get("ini_name"),
            "ini_id": e.get("ini_id"), "kind": e.get("kind"),
            "level": lvl, "level_name": BUILD_LEVEL.get(lvl, "?"),
            "reason": rsn, "reason_name": BUILD_REASON.get(rsn, "?"),
            "state": t["build_state"], "state_name": t["state_name"]}


# ---- 独立存活段（v9，需求 R2/R5）----
def attach_live(instance: str):
    """打开极小存活段（72 B）。主段（obs）不可用时也能用它判断游戏是否在推进。"""
    name = "Local\\RA_r_live_%08X" % fnv1a(os.path.abspath(instance).rstrip('\\'))
    h = k32.CreateFileMappingA(None, None, 0x04, 0, LIVE_SIZE, name.encode())
    if not h:
        raise SystemExit("存活段 CreateFileMapping 失败 err=%d (name=%s, size=%d)"
                         % (ctypes.get_last_error(), name, LIVE_SIZE))
    q = k32.MapViewOfFile(h, FILE_MAP_ALL_ACCESS, 0, 0, LIVE_SIZE)
    if not q:
        raise SystemExit("存活段 MapViewOfFile 失败 err=%d（游戏侧是旧版 DLL 时会尺寸不符）"
                         % ctypes.get_last_error())
    return name, q


def live(q, tries=200):
    """读存活段一次（seqlock）。返回 dict；段未初始化时 None。"""
    raw = None
    for _ in range(tries):
        a = struct.unpack(LIVE_FMT, ctypes.string_at(q, LIVE_SIZE))
        if a[2] & 1:
            time.sleep(0.0005); continue
        b = struct.unpack(LIVE_FMT, ctypes.string_at(q, LIVE_SIZE))
        if a[2] == b[2]:
            raw = b
            break
        time.sleep(0.0005)
    if raw is None:
        return None
    d = dict(zip(LIVE_HDR, raw))
    if d["magic"] != LIVE_MAGIC:
        return None
    now = int(k32.GetTickCount())
    d["reason_name"] = LIVE_REASON.get(d["reason"], "?")
    d["age_ms"] = (now - d["tick"]) & 0xFFFFFFFF          # 写侧心跳距今多久（GetTickCount 同机可比）
    d["main_age_ms"] = (now - d["main_tick"]) & 0xFFFFFFFF
    return d


def live_mirror(p) -> dict:
    """主段里的停更镜像（R2）。这几个字段写在主 seqlock **之外**，所以主段快照冻结时仍在更新。"""
    try:
        vals = {}
        for i, k in enumerate(LIVE_MIRROR):
            vals[k] = ctypes.c_int.from_address(p + LIVE_MIRROR_OFF + 4 * i).value
        vals["reason_name"] = LIVE_REASON.get(vals.get("live_reason"), "?")
        vals["age_ms"] = (int(k32.GetTickCount()) - vals.get("live_tick", 0)) & 0xFFFFFFFF
        return vals
    except Exception:                       # noqa: BLE001
        return None


def _pid_alive(pid: int) -> bool:
    """存活段里记的写侧进程还在不在（R5：区分"游戏退出了"与"写侧卡死了"）。"""
    if not pid:
        return False
    k32.OpenProcess.restype = wt.HANDLE
    h = k32.OpenProcess(0x1000, False, int(pid))          # PROCESS_QUERY_LIMITED_INFORMATION
    if not h:
        return False
    try:
        code = wt.DWORD(0)
        if not k32.GetExitCodeProcess(h, ctypes.byref(code)):
            return True                                    # 打不开退出码就当它还活着
        return code.value == 259                           # STILL_ACTIVE
    finally:
        k32.CloseHandle(h)


def alive_report(instance: str, seconds: float = 0.0, stall_ms: int = 1500) -> dict:
    """R2/R5 的一站式判断：读存活段 +（可选）采样一次看帧号是否在推进。

    返回 {frame, in_match, match_id, defeated, state, reason, reason_name, age_ms,
          main_age_ms, progressing, stalled, verdict}
    verdict 取值：
      running           写侧在动、主段也在更新（state=1）
      write_side_ok     写侧在动，但主段没在更新（state=0，原因见 reason_name）—— 例如暂停/载入/退出中
      stalled           写侧心跳本身也停了（age_ms > stall_ms，且原因不是已知的"正常停更"）—— 大概率进程卡死/被杀
      gone              连存活段都读不到（进程没起，或旧版 DLL）
    """
    try:
        name, q = attach_live(instance)
    except SystemExit as ex:
        return {"error": str(ex), "verdict": "gone"}
    a = live(q)
    if a is None:
        return {"error": "存活段未初始化（magic 不符）", "verdict": "gone"}
    out = dict(a)
    if seconds > 0:
        f0, w0 = a["frame"], a["writer"]
        time.sleep(seconds)
        b = live(q)
        if b:
            out["progressing"] = bool(b["frame"] > f0)
            out["frame_delta"] = b["frame"] - f0
            out["heartbeat_delta"] = b["writer"] - w0
            out.update({k: b[k] for k in ("tick", "age_ms", "main_age_ms", "state", "reason", "reason_name",
                                          "frame", "writer", "in_match", "match_id", "defeated")})
    age = out.get("age_ms")
    known_stop = out.get("reason") in (3, 4, 5, 6, 7)      # 暂停/退出/主段关/引擎未就绪/异常
    out["stalled"] = bool(age is not None and age > stall_ms and not known_stop)
    out["write_side_alive"] = _pid_alive(out.get("pid", 0))
    if not out["write_side_alive"]:
        # 进程没了：写侧最后一条（reason=exiting）说明是正常退出；硬杀时没有最后一条，
        # 但 pid 已经不存在 —— 两种情况都该报"不在了"，而不是让上层以为"还活着只是没动"。
        out["verdict"] = "gone"
    elif out["stalled"]:
        out["verdict"] = "stalled"
    elif out.get("state") == 1:
        out["verdict"] = "running"
    else:
        out["verdict"] = "write_side_ok"
    return out


FILE_MAP_ALL_ACCESS = 0xF001F

RELATION = {1: "self", 2: "ally", 3: "enemy", 4: "neutral"}
TYPE_FLAGS = {1: "engineer", 2: "deployable", 4: "transport"}


def fnv1a(text: str) -> int:
    h = 2166136261
    for c in text:
        if 'A' <= c <= 'Z':
            c = c.lower()
        if c == '/':
            c = '\\'
        h ^= ord(c)
        h = (h * 16777619) & 0xFFFFFFFF
    return h


def attach(instance: str):
    name = "Local\\RA_r_obs_%08X" % fnv1a(os.path.abspath(instance).rstrip('\\'))
    h = k32.CreateFileMappingA(None, None, 0x04, 0, SIZE, name.encode())
    if not h:
        raise SystemExit("CreateFileMapping failed err=%d (name=%s, size=%d)" % (ctypes.get_last_error(), name, SIZE))
    try:
        for size in sorted(set(SUPPORTED_SIZES.values()), reverse=True):
            p = k32.MapViewOfFile(h, FILE_MAP_ALL_ACCESS, 0, 0, size)
            if p:
                return name, p
        raise SystemExit("MapViewOfFile failed err=%d (size=%d；若游戏用旧版 DLL 会映射失败)" % (ctypes.get_last_error(), SIZE))
    finally:
        k32.CloseHandle(h)


TYPE_FIELDS = len(TYPE) + 2      # 每个类型条目在 unpack 元组里占的元素数（8×long + name + ini_name）


def snapshot(p, tries=300):
    """Read the base snapshot from a live mapping (diagnostic tools)."""
    seq = ctypes.c_int32.from_address(p + OBS_SEQ_OFF)
    for _ in range(tries):
        before = seq.value
        if not before & 1:
            version = ctypes.c_uint32.from_address(p + 4).value
            size = SUPPORTED_SIZES.get(version, FMT_SIZE) if version >= ROUTE_INTENTS_VERSION else FMT_SIZE
            raw = ctypes.string_at(p, size)
            if seq.value == before:
                return decode_snapshot(raw)
        time.sleep(0.0005)
    raise RuntimeError("obs: no consistent snapshot")


def type_catalog_bytes(raw, type_count):
    """Return the used type catalog rows in engine order."""
    type_start = FMT_HEADER.size
    type_end = type_start + max(0, min(type_count, MAX_TYPE)) * TYPE_ENTRY_SIZE
    return bytes(memoryview(raw)[type_start:type_end])


def copy_training_observation_sections(ptr, size):
    """Copy only the sections used by the training reader, at their original offsets.

    The caller validates the main, ore, and sidebar sequences before using these
    sections. Terrain, diagnostic queries, and the liveness mirror have their
    own readers and are not part of this copy.
    """
    header = ctypes.string_at(ptr, FMT_HEADER.size)
    fields = FMT_HEADER.unpack(header)
    type_count = max(0, min(fields[_OBS_TYPE_COUNT_INDEX], MAX_TYPE))
    entity_count = max(0, min(fields[_OBS_ENTITY_COUNT_INDEX], MAX_ENT))
    ore_header = ctypes.string_at(ptr + ORE_OFF, ORE_HDR_SIZE)
    ore_count, = struct.unpack_from("<I", ore_header, _ORE_CELLS_COUNT_OFF)
    ore_size = 2 * min(ore_count, ORE_CAP)
    houses_size = OBS_ENTITY_OFF - OBS_HOUSE_COUNT_OFF
    tail_size = min(size, ROUTE_INTENT_OFF) - SB_OFF
    parts = (
        (0, header),
        (FMT_HEADER.size, ctypes.string_at(ptr + FMT_HEADER.size, type_count * TYPE_ENTRY_SIZE)),
        (OBS_HOUSE_COUNT_OFF, ctypes.string_at(ptr + OBS_HOUSE_COUNT_OFF,
                                             houses_size + entity_count * FMT_ENTITY.size)),
        (PROD_OFF, ctypes.string_at(ptr + PROD_OFF, PROD_SIZE)),
        (ORE_OFF, ore_header),
        (ORE_CELL_OFF, ctypes.string_at(ptr + ORE_CELL_OFF, ore_size)),
        (SB_OFF, ctypes.string_at(ptr + SB_OFF, tail_size)),
    )
    if size in (SIZE_V24, SIZE_V25, SIZE_V26, SIZE_V27):
        route_header = ctypes.string_at(ptr + ROUTE_INTENT_OFF, ROUTE_INTENT_HDR_FMT.size)
        state, _, _, count, capacity = ROUTE_INTENT_HDR_FMT.unpack(route_header)
        stride = ROUTE_INTENT_FMT_V25.size if size >= SIZE_V25 else ROUTE_INTENT_ROW_SIZE
        used = count * stride if state == 1 and 0 <= count <= min(capacity, ROUTE_INTENT_CAP) else 0
        parts += ((ROUTE_INTENT_OFF, route_header),
                  (ROUTE_INTENT_ROWS_OFF, ctypes.string_at(ptr + ROUTE_INTENT_ROWS_OFF, used)))
    if size in (SIZE_V26, SIZE_V27):
        queue_header = ctypes.string_at(ptr + NATIVE_NAV_QUEUE_OFF, NATIVE_NAV_QUEUE_HDR_FMT.size)
        state, _, _, count, capacity = NATIVE_NAV_QUEUE_HDR_FMT.unpack(queue_header)
        used = count * NATIVE_NAV_QUEUE_ROW_SIZE if state == 1 and 0 <= count <= min(capacity, MAX_ENT) else 0
        parts += ((NATIVE_NAV_QUEUE_OFF, queue_header),
                  (NATIVE_NAV_QUEUE_ROWS_OFF, ctypes.string_at(ptr + NATIVE_NAV_QUEUE_ROWS_OFF, used)))
    if size == SIZE_V27:
        planning_header = ctypes.string_at(ptr + NATIVE_PLANNING_ROUTE_OFF, NATIVE_NAV_QUEUE_HDR_FMT.size)
        state, _, _, count, capacity = NATIVE_NAV_QUEUE_HDR_FMT.unpack(planning_header)
        used = count * NATIVE_NAV_QUEUE_ROW_SIZE if state == 1 and 0 <= count <= min(capacity, MAX_ENT) else 0
        parts += ((NATIVE_PLANNING_ROUTE_OFF, planning_header),
                  (NATIVE_PLANNING_ROUTE_ROWS_OFF, ctypes.string_at(ptr + NATIVE_PLANNING_ROUTE_ROWS_OFF, used)))
    return parts


def decode_type_catalog(catalog):
    types = []
    for row in FMT_TYPE.iter_unpack(catalog):
        item = dict(zip(TYPE, row[:-2]))
        item["name_truncated"] = int(item["name_len"] >= TYPE_NAME_LEN)
        item["name"] = row[-2].split(b"\0", 1)[0].decode("latin1")
        item["ini_name"] = row[-1].split(b"\0", 1)[0].decode("latin1")
        types.append(item)
    return types


def decode_native_nav_queues(view, hdr, in_bounds, *, section_offset=NATIVE_NAV_QUEUE_OFF,
                             field_name="native_nav_queue"):
    state, frame, match, count, capacity = NATIVE_NAV_QUEUE_HDR_FMT.unpack_from(view, section_offset)
    if (state != 1 or frame != hdr["frame"] or match != hdr["match_id"]
            or not 0 <= count <= min(capacity, MAX_ENT)):
        return
    entities = {(e["id"], e["unique_id"]): e for e in hdr["entities"]}
    visible_ids = {e["id"] for e in hdr["entities"] if e["visible"] == 1}
    for index in range(count):
        offset = section_offset + NATIVE_NAV_QUEUE_HDR_FMT.size + index * NATIVE_NAV_QUEUE_ROW_SIZE
        entity_id, unique_id, row_state, original_count, token_count, truncated = NATIVE_NAV_QUEUE_ROW_HDR_FMT.unpack_from(view, offset)
        entity = entities.get((entity_id, unique_id))
        if (entity is None or row_state != 1 or original_count < 0
                or token_count != min(original_count, NATIVE_NAV_QUEUE_TOKEN_CAP)
                or truncated != int(original_count > token_count)):
            continue
        offset += NATIVE_NAV_QUEUE_ROW_HDR_FMT.size
        tokens = []
        for token_index in range(token_count):
            kind, x, y, valid, target_id = NATIVE_NAV_TARGET_FMT.unpack_from(view, offset + token_index * NATIVE_NAV_TARGET_FMT.size)
            safe = (kind in (NATIVE_GOAL_CELL, NATIVE_GOAL_OBJECT) and valid == 1 and in_bounds(x, y)
                    and (kind != NATIVE_GOAL_OBJECT or target_id > 0 and target_id in visible_ids))
            tokens.append({"kind": kind if safe else NATIVE_GOAL_UNAVAILABLE,
                           "valid": safe, "cell": {"x": x, "y": y} if safe else None,
                           "target_id": target_id if safe and kind == NATIVE_GOAL_OBJECT else None})
        entity.update({field_name: tokens, field_name + "_count": original_count,
                       field_name + "_truncated": bool(truncated)})


def decode_snapshot(raw, *, want_types=True):
    """Decode only the used rows of an immutable base snapshot."""
    hdr = dict(zip(HEADER, FMT_HEADER.unpack_from(raw)))
    view = memoryview(raw)
    if want_types:
        hdr["types"] = decode_type_catalog(type_catalog_bytes(raw, hdr["type_count"]))
    house_count_off = OBS_HOUSE_COUNT_OFF
    hcount, = struct.unpack_from("<i", view, house_count_off)
    house_start = house_count_off + 4
    hdr["obs_house_count"] = hcount
    house_end = house_start + max(0, min(hcount, MAX_HOUSE)) * FMT_HOUSE.size
    hdr["obs_houses"] = [dict(zip(HOUSE, row))
                         for row in FMT_HOUSE.iter_unpack(view[house_start:house_end])]
    entity_start = OBS_ENTITY_OFF
    entity_end = entity_start + max(0, min(hdr["entity_count"], MAX_ENT)) * FMT_ENTITY.size
    hdr["entities"] = [dict(zip(ENT, row))
                       for row in FMT_ENTITY.iter_unpack(view[entity_start:entity_end])]
    # v25 changes only the stride of the v24 tail. Require its exact layout;
    # a truncated v25 snapshot must never fall back to the v24 row format.
    version = hdr["version"]
    if version in (ROUTE_INTENTS_VERSION, NATIVE_GOAL_KIND_VERSION, NATIVE_NAV_QUEUE_VERSION,
                   NATIVE_PLANNING_ROUTE_VERSION) and len(view) >= SUPPORTED_SIZES[version]:
        extended = version >= NATIVE_GOAL_KIND_VERSION
        fmt = ROUTE_INTENT_FMT_V25 if extended else ROUTE_INTENT_FMT
        bounds = ((hdr["map_min_x"], hdr["map_min_y"], hdr["map_max_x"], hdr["map_max_y"])
                  if hdr.get("map_bounds_valid") == 1 else None)
        in_bounds = lambda x, y: (0 <= x < 512 and 0 <= y < 512 and
                                  (bounds is None or bounds[0] <= x <= bounds[2]
                                   and bounds[1] <= y <= bounds[3]))
        route_hdr = ROUTE_INTENT_HDR_FMT.unpack_from(view, ROUTE_INTENT_OFF)
        state, route_frame, route_match, route_count, route_capacity = route_hdr
        hdr["route_intents_state"] = state
        hdr["route_intents_frame"] = route_frame
        hdr["route_intents_match_id"] = route_match
        intents = {}
        if (state == 1 and route_frame == hdr["frame"] and route_match == hdr["match_id"]
                and 0 <= route_count <= min(route_capacity, ROUTE_INTENT_CAP)):
            start = ROUTE_INTENT_ROWS_OFF
            end = start + route_count * fmt.size
            visible_entity_ids = {e["id"] for e in hdr["entities"] if e["visible"] == 1} if extended else set()
            for row in fmt.iter_unpack(view[start:end]):
                if extended:
                    entity_id, unique_id, kind, gx, gy, goal_valid, target_id, count, next_index, *points = row
                    if kind in (NATIVE_GOAL_NONE, NATIVE_GOAL_UNAVAILABLE):
                        goal_valid = 0
                    elif (kind not in (NATIVE_GOAL_CELL, NATIVE_GOAL_OBJECT) or goal_valid != 1
                          or not in_bounds(gx, gy)):
                        kind = goal_valid = None
                else:
                    entity_id, unique_id, gx, gy, goal_valid, count, next_index, *points = row
                route_valid = ((count == 0 and next_index == 0 or 0 <= next_index < count <= 3)
                               and all(in_bounds(points[i], points[i+1]) for i in range(0, 2 * count, 2)))
                route = (tuple((points[i], points[i + 1]) for i in range(0, 2 * count, 2))
                         if route_valid else None)
                intent = {
                    "native_goal_valid": bool(goal_valid) if goal_valid in (0, 1) else None,
                    "native_goal_x": gx if goal_valid == 1 else None,
                    "native_goal_y": gy if goal_valid == 1 else None,
                    "route_count": count if route_valid else None,
                    "route_next": next_index if route_valid else None,
                    "route_points": route,
                }
                if extended:
                    intent["native_goal_kind"] = kind
                    intent["native_goal_target_id"] = (target_id if kind == NATIVE_GOAL_OBJECT and target_id > 0
                                                       and target_id in visible_entity_ids else None)
                intents[(entity_id, unique_id)] = intent
        for entity in hdr["entities"]:
            intent = intents.get((entity.get("id"), entity.get("unique_id")))
            if intent:
                entity.update(intent)
        if version >= NATIVE_NAV_QUEUE_VERSION:
            decode_native_nav_queues(view, hdr, in_bounds)
        if version >= NATIVE_PLANNING_ROUTE_VERSION:
            decode_native_nav_queues(view, hdr, in_bounds, section_offset=NATIVE_PLANNING_ROUTE_OFF,
                                     field_name="native_planning_route")
    # v10（R7）：模式名（-1 = 读不到，不要当成战役）
    hdr["mode_name"] = MODE_NAMES.get(hdr.get("mode"), "unknown")
    return hdr


# ---- 地形区读取 ----
def terrain(p, want_grid=True, want_hp=True, want_changes=0, tries=300):
    raw_hdr = None
    for _ in range(tries):
        a = ctypes.string_at(p + TERR_OFF, TERR_HDR_SIZE)
        va = struct.unpack("<" + "l" * len(TERR_HDR), a)
        if va[0] & 1:
            time.sleep(0.0005); continue
        b = ctypes.string_at(p + TERR_OFF, TERR_HDR_SIZE)
        vb = struct.unpack("<" + "l" * len(TERR_HDR), b)
        if va[0] == vb[0]:
            raw_hdr = vb
            break
        time.sleep(0.0005)
    if raw_hdr is None:
        return None
    t = dict(zip(TERR_HDR, raw_hdr))

    def dicts(off):
        rows = []
        buf = ctypes.string_at(p + off, TERR_DICT_CAP * TERR_DICT_SIZE)
        for i in range(TERR_DICT_CAP):
            h, f, s, nm = struct.unpack(TERR_DICT_FMT, buf[i * TERR_DICT_SIZE:(i + 1) * TERR_DICT_SIZE])
            rows.append({"index": i, "hash": h, "flags": f, "strength": s,
                         "name": nm.split(b"\0", 1)[0].decode("latin1", "replace")})
        return rows

    t["overlay_dict"] = dicts(TERR_OFF_OVERLAY)
    t["terrain_dict"] = dicts(TERR_OFF_TERRAIN)
    if want_hp:
        t["hp"] = []
        buf = ctypes.string_at(p + TERR_OFF_HP, min(t["terr_hp_count"], TERR_HP_CAP) * 8)
        for i in range(min(t["terr_hp_count"], TERR_HP_CAP)):
            cell, hp = struct.unpack("<ll", buf[i * 8:(i + 1) * 8])
            t["hp"].append({"cell": cell, "hp": hp})
    if want_changes:
        t["changes"] = []
        n = min(t["terr_change_write"], TERR_CHANGE_CAP, want_changes)
        start = t["terr_change_write"] - n
        buf = ctypes.string_at(p + TERR_OFF_CHANGES, TERR_CHANGE_CAP * 16)
        for k in range(n):
            i = (start + k) % TERR_CHANGE_CAP
            fr, cell, old, new = struct.unpack("<llII", buf[i * 16:(i + 1) * 16])
            t["changes"].append({"frame": fr, "cell": cell, "old": old, "new": new})
    if want_grid:
        n = min(t["terr_cells"], TERR_CELL_CAP)
        buf = ctypes.string_at(p + TERR_OFF_CELLS, n * 4)
        t["cells"] = list(struct.unpack("<%dI" % n, buf))
    return t


def cell_at(t, x, y):
    """把地图坐标换成格阵下标（terr_origin 一般 0,0）"""
    gx = x - t["terr_origin_x"]
    gy = y - t["terr_origin_y"]
    if gx < 0 or gy < 0 or gx >= t["terr_width"] or gy >= t["terr_height"]:
        return None
    idx = gy * t["terr_width"] + gx
    if idx >= len(t.get("cells", [])):
        return None
    return idx


def decode_cell(t, packed):
    land = packed & CELL_LAND_MASK
    out = {"packed": packed, "land": land, "land_name": LAND_NAMES[land] if land < len(LAND_NAMES) else "?"}
    if packed & CELL_HAS_OV:
        oi = (packed >> CELL_OV_SHIFT) & 0xFF
        d = t["overlay_dict"][oi]
        out["overlay"] = {"index": oi, "name": d["name"], "hash": d["hash"], "strength": d["strength"],
                          "flags": [n for b, n in OV_FLAGS.items() if d["flags"] & b]}
    if packed & CELL_HAS_TE:
        ti = (packed >> CELL_TE_SHIFT) & 0xFF
        d = t["terrain_dict"][ti]
        out["terrain"] = {"index": ti, "name": d["name"], "hash": d["hash"], "strength": d["strength"],
                          "flags": [n for b, n in TE_FLAGS.items() if d["flags"] & b]}
    for bit, key in ((CELL_BRIDGE, "bridge"), (CELL_SHROUDED, "shrouded"), (CELL_BUILDING, "building"),
                     (CELL_UNIT, "unit"), (CELL_INFANTRY, "infantry"), (CELL_AIRCRAFT, "aircraft"),
                     (CELL_CRATE, "crate"), (CELL_WALL, "wall"), (CELL_ROCK, "rock")):
        if packed & bit:
            out[key] = 1
    return out


def cell_char(t, packed):
    land = packed & CELL_LAND_MASK
    if packed & CELL_HAS_TE:
        return "t"
    if packed & CELL_HAS_OV:
        oi = (packed >> CELL_OV_SHIFT) & 0xFF
        f = t["overlay_dict"][oi]["flags"]
        if f & 1:
            return "w"
        if f & 2:
            return "R"
        if f & 8:
            return "T"
        if f & 16:
            return "C"
        if f & 4:
            return "r"
    if packed & CELL_BRIDGE:
        return "#"
    if packed & CELL_BUILDING:
        return "B"
    if packed & CELL_UNIT:
        return "u"
    if packed & CELL_INFANTRY:
        return "i"
    if packed & CELL_AIRCRAFT:
        return "a"
    return LAND_CHARS[land] if land < len(LAND_CHARS) else "?"


def terrain_summary(t) -> dict:
    cells = t.get("cells", [])
    land = [0] * len(LAND_NAMES)
    ov_count, te_count, walls, rocks, tiberium, crates, bridges, shrouded = (0,) * 8
    occ = {"building": 0, "unit": 0, "infantry": 0, "aircraft": 0}
    ov_kinds, te_kinds = {}, {}
    for packed in cells:
        l = packed & CELL_LAND_MASK
        if l < len(land):
            land[l] += 1
        if packed & CELL_HAS_OV:
            ov_count += 1
            oi = (packed >> CELL_OV_SHIFT) & 0xFF
            ov_kinds[oi] = ov_kinds.get(oi, 0) + 1
            if packed & CELL_WALL:
                walls += 1
            if packed & CELL_ROCK:
                rocks += 1
            f = t["overlay_dict"][oi]["flags"]
            if f & 8:
                tiberium += 1
            if f & 16:
                crates += 1
        if packed & CELL_HAS_TE:
            te_count += 1
            ti = (packed >> CELL_TE_SHIFT) & 0xFF
            te_kinds[ti] = te_kinds.get(ti, 0) + 1
        if packed & CELL_BRIDGE:
            bridges += 1
        if packed & CELL_SHROUDED:
            shrouded += 1
        for bit, key in ((CELL_BUILDING, "building"), (CELL_UNIT, "unit"),
                         (CELL_INFANTRY, "infantry"), (CELL_AIRCRAFT, "aircraft")):
            if packed & bit:
                occ[key] += 1
    return {
        "width": t["terr_width"], "height": t["terr_height"],
        "origin": [t["terr_origin_x"], t["terr_origin_y"]],
        "cells": t.get("cells") and len(cells) or 0, "truncated": t["terr_truncated"],
        "scan_frame": t["terr_scan_frame"], "frame": t["terr_frame"], "match_id": t["terr_match_id"],
        "land": {LAND_NAMES[i]: land[i] for i in range(len(land)) if land[i]},
        "overlay_total": ov_count, "terrain_objects": te_count,
        "walls": walls, "rocks": rocks, "tiberium": tiberium, "crates": crates,
        "bridges": bridges, "shrouded": shrouded, "occupied": occ,
        "overlay_kinds": [{"index": k, "name": t["overlay_dict"][k]["name"], "count": v,
                           "flags": [n for b, n in OV_FLAGS.items() if t["overlay_dict"][k]["flags"] & b]}
                          for k, v in sorted(ov_kinds.items(), key=lambda kv: -kv[1])],
        "terrain_kinds": [{"index": k, "name": t["terrain_dict"][k]["name"], "count": v,
                           "flags": [n for b, n in TE_FLAGS.items() if t["terrain_dict"][k]["flags"] & b]}
                          for k, v in sorted(te_kinds.items(), key=lambda kv: -kv[1])],
        "hp_entries": len(t.get("hp", [])),
    }


def write_ppm(t, path: str) -> None:
    w, h = t["terr_width"], t["terr_height"]
    cells = t["cells"]
    colors = {".": (30, 30, 30), "=": (110, 110, 110), "~": (20, 40, 120), "^": (140, 140, 140),
              "W": (200, 200, 200), "T": (0, 200, 60), ",": (190, 170, 90), ":": (120, 100, 60),
              "*": (200, 220, 255), "-": (150, 120, 80), "o": (90, 60, 30), ";": (60, 120, 40),
              "w": (220, 220, 120), "R": (160, 160, 160), "t": (30, 140, 30), "C": (255, 220, 0),
              "#": (150, 90, 30), "B": (220, 60, 60), "u": (60, 60, 220), "i": (90, 180, 240),
              "a": (240, 120, 200), "?": (255, 0, 255)}
    rows = []
    for y in range(h):
        row = []
        for x in range(w):
            idx = y * w + x
            packed = cells[idx] if idx < len(cells) else 0
            row.extend(colors.get(cell_char(t, packed), (255, 0, 255)))
        rows.append(bytes(row))
    with open(path, "wb") as f:
        f.write(b"P6\n%d %d\n255\n" % (w, h))
        for r in rows:
            f.write(r)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--instance", required=True)
    ap.add_argument("--entities", action="store_true", help="输出实体表")
    ap.add_argument("--limit", type=int, default=20)
    ap.add_argument("--house", type=int, default=None, help="只看某房号")
    ap.add_argument("--relation", type=int, default=None, help="只看 relation（1 self 2 ally 3 enemy 4 neutral）")
    ap.add_argument("--kind", type=int, default=None, help="只看 whatami（1 Unit 2 Aircraft 6 Building 15 Infantry）")
    ap.add_argument("--fps", type=float, default=0.0, help="先采样 N 秒算帧率")
    ap.add_argument("--loop", type=int, default=0)
    ap.add_argument("--interval", type=float, default=0.5)
    ap.add_argument("--production", action="store_true", help="生产队列 + 支援技能表（v7）")
    ap.add_argument("--terrain", action="store_true", help="地形摘要")
    ap.add_argument("--terrain-kinds", action="store_true", help="类型字典全表")
    ap.add_argument("--terrain-cell", type=int, nargs=2, default=None, metavar=("X", "Y"))
    ap.add_argument("--terrain-box", type=int, nargs=4, default=None, metavar=("X0", "Y0", "X1", "Y1"))
    ap.add_argument("--terrain-changes", type=int, default=0, help="最近 N 条变化")
    ap.add_argument("--terrain-ppm", type=str, default="", help="写分类图（P6）")
    ap.add_argument("--canplace", action="store_true", help="建筑放置查询结果（v8：状态/进度/可放格数/包围盒）")
    ap.add_argument("--canplace-cell", type=int, nargs=2, default=None, metavar=("X", "Y"),
                    help="单格查询结果的读取（1 可放 / 0 不可 / null 未扫到）")
    ap.add_argument("--canplace-ppm", type=str, default="", help="把可放掩码写成 PGM（P5，白=可放）")
    ap.add_argument("--canplace-wait", type=float, default=0.0, help="先等扫描完成（秒）")
    ap.add_argument("--live", action="store_true",
                    help="存活旁路段（v9 / R5）：帧号/in_match/match_id/defeated/停更原因（不依赖主段）")
    ap.add_argument("--live-wait", type=float, default=0.0, help="配合 --live：采样 N 秒判断帧号是否在推进")
    ap.add_argument("--canbuild", action="store_true",
                    help="建造可用性段（v9 / R1）：状态/进度/可造计数（+ --canbuild-all 打全表三态）")
    ap.add_argument("--canbuild-type", type=str, default="", help="单条建造裁定（按类型名或 INI 段名）")
    ap.add_argument("--canbuild-all", action="store_true", help="打印整个类型目录的建造裁定（只列已评估的）")
    ap.add_argument("--ore", action="store_true", help="矿格储量段（v10 / R8）：格数/有矿格数/总价值（+ --ore-cells 列矿格）")
    ap.add_argument("--ore-cells", type=int, default=0, help="列前 N 个矿格 (x,y,value)")
    ns = ap.parse_args()

    # --live 先处理：它读的是独立的小段，主段版本不符/不可用时照样有效（R5 的意义所在）
    if ns.live or ns.live_wait > 0:
        print(json.dumps(alive_report(ns.instance, seconds=ns.live_wait), ensure_ascii=False, indent=1))
        if ns.live and not (ns.canbuild or ns.canbuild_type):
            return 0

    name, p = attach(ns.instance)
    snap = snapshot(p)
    if snap["magic"] != MAGIC:
        # Obs=0（只写存活段）或主段尚未建立：R2/R5 —— 明确报出"主段没用上"以及存活段状态
        try:
            extra = alive_report(ns.instance, seconds=ns.live_wait)
        except Exception as ex:            # noqa: BLE001
            extra = {"error": str(ex)}
        print(json.dumps({"error": "obs block not initialised（主段未建立：Obs=0 或写侧还没到；用 --live 走存活旁路）",
                          "name": name, "live": extra,
                          "raw": {k: snap[k] for k in HEADER}}, ensure_ascii=False))
        return 2
    if snap["version"] not in SUPPORTED_SIZES:
        # R2/R5：主段不可用时也要能说清"为什么"——顺手把存活段一并报出来
        try:
            extra = alive_report(ns.instance, seconds=0.0)
        except Exception as ex:            # noqa: BLE001
            extra = {"error": str(ex)}
        print(json.dumps({"error": "obs layout mismatch: 期望 v%d，实际 v%d（需用新版 yr_hook.dll 重新部署实例）" % (VERSION, snap["version"]),
                          "name": name, "size_expected": SIZE, "live": extra}, ensure_ascii=False))
        return 3

    if ns.production:
        print(json.dumps(prodsupers(p, types=snap["types"]), ensure_ascii=False, indent=1))
        return 0

    if ns.canplace or ns.canplace_cell or ns.canplace_ppm:
        t = None
        deadline = time.time() + max(0.0, ns.canplace_wait)
        while True:
            t = place(p)
            if t is None or t["place_state"] != 1 or time.time() >= deadline:
                break
            time.sleep(0.05)
        if t is None:
            print(json.dumps({"error": "放置查询段不可读（需要 v8 DLL；或 place_seq 一直为奇）"},
                             ensure_ascii=False))
            return 6
        out = {"state": t["place_state"], "state_name": t["state_name"],
               "frame": t["place_frame"], "match_id": t["place_match_id"],
               "type_hash": t["place_type_hash"], "house": t["place_house"],
               "total": t["place_total"], "scanned": t["place_scanned"], "ok": t["place_ok"],
               "grid": [t["place_width"], t["place_height"]],
               "origin": [t["place_origin_x"], t["place_origin_y"]],
               "truncated": t["truncated"], "seq": t["place_seq"]}
        if t["place_type_hash"]:
            out["type_name"] = next((e["name"] for e in snap["types"]
                                     if e["hash"] == t["place_type_hash"]), "?")
        if ns.canplace_cell:
            x, y = ns.canplace_cell
            v = place_cell(t, x, y)
            out["cell"] = {"x": x, "y": y, "can_place": None if v is None else int(v)}
            print(json.dumps(out, ensure_ascii=False))
            return 0
        if ns.canplace_ppm:
            write_place_pgm(t, ns.canplace_ppm)
            out["ppm"] = ns.canplace_ppm
        mask = t.get("mask", b"")
        n = min(t["place_scanned"], len(mask))
        if n > 0 and t["place_width"] > 0:
            xs, ys, ok = [], [], 0
            for i in range(n):
                if mask[i]:
                    ok += 1
                    xs.append(i % t["place_width"])
                    ys.append(i // t["place_width"])
            out["scanned_ok"] = ok
            if xs:
                out["bbox"] = {"x0": min(xs), "y0": min(ys), "x1": max(xs), "y1": max(ys)}
        print(json.dumps(out, ensure_ascii=False, indent=1))
        return 0

    if ns.canbuild or ns.canbuild_type or ns.canbuild_all:
        t = build(p, want_mask=True)
        if t is None:
            print(json.dumps({"error": "建造段不可读（需要 v9 DLL；或 build_seq 一直为奇）"}, ensure_ascii=False))
            return 7
        out = {k: v for k, v in t.items() if k not in ("mask", "reason")}
        out["type_count"] = snap["type_count"]
        if t["build_type_hash"]:
            out["type_name"] = next((e["name"] for e in snap["types"] if e["hash"] == t["build_type_hash"]), "?")
        if ns.canbuild_type:
            want = ns.canbuild_type
            key = None
            for i, e2 in enumerate(snap["types"][: max(0, snap["type_count"])]):
                if e2["name"].lower() == want.lower() or e2["ini_name"].lower() == want.lower():
                    key = i
                    break
            if key is None:
                print(json.dumps({"error": "类型目录里没有这个类型", "want": want,
                                  "hint": "类型名是引擎显示名（如 'Allied Power Plant'）或 INI 段名（如 'GAPOWR'）"},
                                 ensure_ascii=False))
                return 8
            row = build_cell(t, snap["types"], key)
            out["entry"] = row if row else {"index": key, "level": 0, "level_name": "unknown",
                                            "note": "扫描还没走到这个下标（build_state=%d）" % t["build_state"]}
        if ns.canbuild_all:
            rows = build_entries(t, snap["types"])
            out["entries_total"] = len(rows)
            out["entries"] = [r for r in rows if r["level"] != 0]
            out["entries_unknown"] = [r for r in rows if r["level"] == 0][:10]
        print(json.dumps(out, ensure_ascii=False, indent=1))
        return 0

    if ns.ore:
        o = ore(p, want_grid=bool(ns.ore_cells))
        if not ns.ore_cells:
            o.pop("value", None)
        elif ns.ore_cells > 0:
            o["riched_cells"] = o.get("riched_cells", [])[:ns.ore_cells]
            o.pop("value", None)
        o.pop("mask", None)
        print(json.dumps(o, ensure_ascii=False, indent=1))
        return 0

    want_terrain = bool(ns.terrain or ns.terrain_kinds or ns.terrain_cell or ns.terrain_box
                        or ns.terrain_changes or ns.terrain_ppm)
    if want_terrain:
        t = terrain(p, want_grid=True, want_hp=True, want_changes=ns.terrain_changes)
        if not t:
            print(json.dumps({"error": "地形区尚未写入（terr_seq 一直为奇；检查 ObsTerrain 配置与是否进局）"}, ensure_ascii=False))
            return 4
        if ns.terrain_kinds:
            rows = []
            for tag, key, cap in (("overlay", "overlay_dict", t["terr_overlay_count"]),
                                  ("terrain", "terrain_dict", t["terr_terrain_count"])):
                for d in t[key][:max(0, cap)]:
                    rows.append({"kind": tag, **d})
            print(json.dumps({"size": [t["terr_width"], t["terr_height"]],
                              "overlay_count": t["terr_overlay_count"],
                              "terrain_count": t["terr_terrain_count"], "dict": rows},
                             ensure_ascii=False, indent=1))
            return 0
        if ns.terrain_cell:
            idx = cell_at(t, ns.terrain_cell[0], ns.terrain_cell[1])
            if idx is None:
                print(json.dumps({"error": "格子越界", "cell": ns.terrain_cell}, ensure_ascii=False))
                return 5
            d = decode_cell(t, t["cells"][idx])
            d["x"], d["y"] = ns.terrain_cell
            hp = [e for e in t.get("hp", []) if e["cell"] == idx]
            d["hp"] = hp[0]["hp"] if hp else None
            print(json.dumps(d, ensure_ascii=False))
            return 0
        if ns.terrain_box:
            x0, y0, x1, y1 = ns.terrain_box
            lines = []
            for y in range(y0, y1 + 1):
                row = []
                for x in range(x0, x1 + 1):
                    idx = cell_at(t, x, y)
                    row.append(cell_char(t, t["cells"][idx]) if idx is not None and idx < len(t["cells"]) else " ")
                lines.append("%4d %s" % (y, "".join(row)))
            print(json.dumps({"legend": ". Clear/= Road/~ Water/^ Rock/W Wall/T Tiberium/, Beach/: Rough/"
                                        "* Ice/- Rail/o Tunnel/; Weeds | w 墙类/R 岩石/t 树或地表物/"
                                        "C 箱子/# 桥/B 建筑/u 载具/i 步兵/a 飞行器"},
                             ensure_ascii=False))
            print("     " + "".join(str((x0 + i) // 100 % 10) for i in range(x1 - x0 + 1)))
            print("     " + "".join(str((x0 + i) // 10 % 10) for i in range(x1 - x0 + 1)))
            print("     " + "".join(str((x0 + i) % 10) for i in range(x1 - x0 + 1)))
            print("\n".join(lines))
            return 0
        if ns.terrain_ppm:
            write_ppm(t, ns.terrain_ppm)
            s = terrain_summary(t)
            print(json.dumps({"ppm": ns.terrain_ppm, "size": [s["width"], s["height"]],
                              "note": "颜色：地板按类型；障碍覆盖：w 墙/R 石/t 树/C 箱/# 桥/B 建筑/u 载具/i 步兵/a 飞行器"},
                             ensure_ascii=False))
            return 0
        out = terrain_summary(t)
        if ns.terrain_changes:
            out["changes"] = t.get("changes", [])
        if ns.terrain:
            out["hp_sample"] = [{"cell": e["cell"], "hp": e["hp"],
                                 "x": e["cell"] % t["terr_width"] + t["terr_origin_x"],
                                 "y": e["cell"] // t["terr_width"] + t["terr_origin_y"]}
                                for e in t.get("hp", [])[:10]]
        print(json.dumps(out, ensure_ascii=False))
        return 0

    fps = None
    if ns.fps > 0:
        a = snapshot(p); t0 = time.time(); time.sleep(ns.fps); b2 = snapshot(p); t1 = time.time()
        fps = round((b2["frame"] - a["frame"]) / max(1e-6, t1 - t0), 2)

    n = ns.loop if ns.loop > 0 else 1
    for i in range(n):
        s = snapshot(p)
        out = {k: s[k] for k in HEADER}
        out["obs_houses"] = s["obs_houses"]
        ps2 = prodsupers(p)
        out["prod_count"] = ps2["prod_count"]
        out["super_count"] = ps2["super_count"]
        out["layout_size"] = SUPPORTED_SIZES[s["version"]]
        # v9：停更原因（R2：主段冻结时也说得清为什么）+ 建造查询状态（R1）
        out["live"] = live_mirror(p)
        bs = build(p, want_mask=False)
        if bs:
            out["build_state"] = bs["build_state"]
            out["build_state_name"] = bs["state_name"]
            out["build_can"] = bs["build_can"]
            out["build_cannot"] = bs["build_cannot"]
            out["build_temp"] = bs["build_temp"]
        if fps is not None:
            out["fps_sample"] = fps
        if ns.entities:
            ents = s["entities"]
            if ns.house is not None:
                ents = [e for e in ents if e["house"] == ns.house]
            if ns.relation is not None:
                ents = [e for e in ents if e["relation"] == ns.relation]
            if ns.kind is not None:
                ents = [e for e in ents if e["whatami"] == ns.kind]
            out["entities_total"] = len(s["entities"])
            out["entities_filtered"] = len(ents)
            out["entities"] = ents[: ns.limit]
        print(json.dumps(out, ensure_ascii=False))
        if i + 1 < n:
            time.sleep(ns.interval)
    return 0


if __name__ == "__main__":
    sys.exit(main())
