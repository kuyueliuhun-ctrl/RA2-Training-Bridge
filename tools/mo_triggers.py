#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""mo_triggers.py —— 把 YR/MO 地图（.map 内嵌 INI 或独立 .ini）里的触发器扒出来，
渲染成双语自然语言（条件/效果），给出良性/有害分类，并导出结构化 JSON 供训练使用。

用法: py -3 tools/mo_triggers.py <map-or-ini> [--json out.json]
"""
import sys, os, json, re, argparse

EVENT = {
 0x00:('None','空事件'), 0x01:('Entered by','被进入'), 0x02:('Spied by','被间谍渗透'),
 0x03:('Thieved by','被窃取'), 0x04:('Discovered by player','被玩家发现'), 0x05:('House discovered','阵营被发现'),
 0x06:('Attacked by anybody','被任何方攻击'), 0x07:('Destroyed by anybody','被任何方摧毁'),
 0x08:('Any event','任意事件'), 0x09:('All units destroyed','所有单位被摧毁'),
 0x0A:('All buildings destroyed','所有建筑被摧毁'), 0x0B:('All destroyed','全部被摧毁'),
 0x0C:('Credits exceed','资金超过'), 0x0D:('Elapsed time','经过时间'), 0x0E:('Mission timer expired','任务计时器到期'),
 0x0F:('Destroyed buildings count','摧毁建筑数量'), 0x10:('Destroyed units count','摧毁单位数量'),
 0x11:('No factories left','没有工厂剩余'), 0x12:('Civilians evacuated','平民撤离'),
 0x13:('Built building type','建造了建筑类型'), 0x14:('Built unit type','建造了单位类型'),
 0x15:('Built infantry type','建造了步兵类型'), 0x16:('Built aircraft type','建造了飞行器类型'),
 0x17:('Team leaves map','小队离开地图'), 0x18:('Zone entry by','进入区域'),
 0x19:('Crosses horizontal line','跨过水平线'), 0x1A:('Crosses vertical line','跨过垂直线'),
 0x1B:('Global set','全局变量置位'), 0x1C:('Global cleared','全局变量清零'),
 0x1D:('Destroyed fakes all','摧毁所有伪装'), 0x1E:('Low power','电力不足'),
 0x1F:('All bridges destroyed','所有桥梁被摧毁'), 0x20:('Building exists','建筑存在'),
 0x21:('Selected by player','被玩家选中'), 0x22:('Comes near waypoint','接近路径点'),
 0x23:('Enemy in spotlight','敌人进入聚光灯'), 0x24:('Local set','局部变量置位'),
 0x25:('Local cleared','局部变量清零'), 0x26:('First damaged (combat)','首次被战斗伤害'),
 0x27:('Half health (combat)','生命值过半损失(战斗)'), 0x28:('Quarter health (combat)','生命值剩四分之一(战斗)'),
 0x29:('First damaged (any)','首次被任何伤害'), 0x2A:('Half health (any)','生命值过半损失(任意)'),
 0x2B:('Quarter health (any)','生命值剩四分之一(任意)'), 0x2C:('Attacked by house','被指定阵营攻击'),
 0x2D:('Ambient light below','环境光低于'), 0x2E:('Ambient light above','环境光高于'),
 0x2F:('Elapsed scenario time','剧本经过时间'), 0x30:('Destroyed by anything','被任何东西摧毁'),
 0x31:('Pickup crate','拾取箱子'), 0x32:('Pickup crate (any)','拾取任意箱子'), 0x33:('Random delay','随机延迟'),
 0x34:('Credits below','资金低于'), 0x35:('Spy as house','以阵营身份渗透'), 0x36:('Spy as infantry','以步兵身份渗透'),
 0x37:('Destroyed naval units','摧毁海军单位数'), 0x38:('Destroyed land units','摧毁陆军单位数'),
 0x39:('Building does not exist','建筑不存在'), 0x3A:('Power full','电力满'),
 0x3B:('Entered or overflown by','被进入或飞越'), 0x3C:('Tech type exists','科技类型存在'),
 0x3D:("Tech type doesn't exist",'科技类型不存在'),
}

ACTION = {
 0x00:('None','空动作'), 0x01:('WIN - player wins','★胜利（玩家获胜）'),
 0x02:('LOSE - player loses','✖失败（玩家失败）'), 0x03:('Production begins','开始生产'),
 0x04:('Create team (send into map)','创建小队（送入地图）'), 0x05:('Destroy team','销毁小队'),
 0x06:('All to hunt','全部转入搜索'), 0x07:('Reinforcement (team at waypoint)','增援（小队出现在路径点）'),
 0x08:('Drop zone flare','投放区信号弹'), 0x09:('Fire sale','清仓甩卖'),
 0x0A:('Play movie','播放影片'), 0x0B:('Text trigger (show message)','文本触发（弹字幕）'),
 0x0C:('Destroy trigger','销毁触发器'), 0x0D:('Autocreate begins','自动创建开始'),
 0x0E:('Change house','改变阵营'), 0x0F:('ALLOW WIN (unlock victory)','★允许胜利（解锁胜利条件）'),
 0x10:('Reveal all map','揭示整张地图'), 0x11:('Reveal around waypoint','揭示路径点周围'),
 0x12:('Reveal waypoint zone','揭示路径点区域'), 0x13:('Play sound effect','播放音效'),
 0x14:('Play music theme','播放音乐'), 0x15:('Play speech (EVA/SFX)','播放语音'),
 0x16:('Force trigger','强制触发（激活另一触发器）'), 0x17:('Timer start','计时器开始'),
 0x18:('Timer stop','计时器停止'), 0x19:('Timer extend','计时器延长'), 0x1A:('Timer shorten','计时器缩短'),
 0x1B:('Timer set','计时器设为'), 0x1C:('Set global variable','全局变量置位'),
 0x1D:('Clear global variable','全局变量清零'), 0x1E:('Auto base building','AI 自动建造基地'),
 0x1F:('Grow shroud','扩展迷雾'), 0x20:('Destroy attached object','摧毁附属对象'),
 0x21:('Grant one-time super weapon','授予一次性超级武器'), 0x22:('Grant repeating super weapon','授予可重复超级武器'),
 0x23:('Preferred target (tag)','偏好目标（标签）'), 0x24:('All change house','所有单位改换阵营'),
 0x25:('Make ally with house','与阵营结盟'), 0x26:('Make enemy with house','与阵营为敌'),
 0x27:('Change zoom level','改变缩放级别'), 0x28:('Resize player view','调整玩家视野'),
 0x29:('Play animation at waypoint','在路径点播放动画'), 0x2A:('Explosion at waypoint','在路径点爆炸'),
 0x2B:('Create voxel animation','创建体素动画'), 0x2C:('Ion storm start','离子风暴开始'),
 0x2D:('Ion storm stop','离子风暴停止'), 0x2E:('Lock input','锁定玩家输入'),
 0x2F:('Unlock input','解锁玩家输入'), 0x30:('Move camera to waypoint','镜头移到路径点'),
 0x31:('Zoom in','拉近镜头'), 0x32:('Zoom out','拉远镜头'), 0x33:('Reshroud map','重新遮蔽地图'),
 0x34:('Change light behavior','改变光照行为'), 0x35:('Enable trigger','启用触发器'),
 0x36:('Disable trigger','禁用触发器'), 0x37:('Create radar event','创建雷达事件'),
 0x38:('Set local variable','局部变量置位'), 0x39:('Clear local variable','局部变量清零'),
 0x3A:('Meteor shower','流星雨'), 0x3B:('Reduce Tiberium','减少矿石'), 0x3C:('Sell building','出售建筑'),
 0x3D:('Turn off building','关闭建筑'), 0x3E:('Turn on building','开启建筑'),
 0x3F:('Apply 100 damage at waypoint','在路径点造成100伤害'), 0x40:('Small light flash','小光闪'),
 0x41:('Medium light flash','中光闪'), 0x42:('Large light flash','大光闪'),
 0x43:('Announce WIN (EVA)','宣布胜利（EVA）'), 0x44:('Announce LOSE (EVA)','宣布失败（EVA）'),
 0x45:('Force end of game','强制结束本局'), 0x46:('Destroy tag','销毁标签'),
 0x47:('Set ambient step','设置环境光步进'), 0x48:('Set ambient rate','设置环境光变化率'),
 0x49:('Set ambient light','设置环境光'), 0x4A:('AI triggers begin','AI触发器开始'),
 0x4B:('AI triggers stop','AI触发器停止'), 0x4C:('Ratio of AI trigger teams','AI小队比例'),
 0x4D:('Ratio of team aircraft','飞行器比例'), 0x4E:('Ratio of team infantry','步兵比例'),
 0x4F:('Ratio of team units','载具比例'), 0x50:('Reinforcement at waypoint','在路径点增援'),
 0x51:('Wake up self','唤醒自己'), 0x52:('Wake up all sleepers','唤醒所有休眠者'),
 0x53:('Wake up all harmless','唤醒所有无威胁者'), 0x54:('Wake up group','唤醒小队'),
 0x55:('Vein growth','矿脉生长'), 0x56:('Tiberium growth','矿石生长'), 0x57:('Ice growth','冰面生长'),
 0x58:('Particle animation','粒子动画'), 0x59:('Remove particle animation','移除粒子动画'),
 0x5A:('Lightning strike','闪电打击'), 0x5B:('Go berserk','进入狂暴'),
 0x5C:('Activate Firestorm','激活火风暴'), 0x5D:('Deactivate Firestorm','关闭火风暴'),
 0x5E:('Ion cannon strike','离子炮打击'), 0x5F:('Nuke strike','核弹打击'),
 0x60:('Chem missile strike','化学导弹打击'), 0x61:('Toggle train cargo','切换火车货厢'),
 0x62:('Play random sound effect','播放随机音效'), 0x63:('Play sound at waypoint','在路径点播放音效'),
 0x64:('Play ingame movie','播放游戏内影片'), 0x65:('Reshroud at waypoint','在路径点重新遮蔽'),
 0x66:('Lightning storm strike','闪电风暴打击'), 0x67:('Timer text','计时器文本'),
 0x68:('Flash team','高亮小队'), 0x69:('Talk bubble','对话气泡'), 0x6A:('Set object tech level','设置对象科技等级'),
 0x6B:('Reinforcement by chrono','超时空增援'), 0x6C:('Create crate','创建箱子'),
 0x6D:('Iron Curtain','铁幕'), 0x6E:('Pause game','暂停游戏'), 0x6F:('Evict occupiers','驱离驻军'),
 0x70:('Center camera at waypoint','镜头定位到路径点'), 0x71:('Make house cheer','阵营欢呼'),
 0x72:('Set sidebar tab','切换侧边栏页'), 0x73:('Flash cameo','闪烁图标'), 0x74:('Stop sounds','停止音效'),
 0x75:('Play ingame movie and pause','播放影片并暂停'), 0x76:('Clear all smudges','清除所有痕迹'),
 0x77:('Destroy all','摧毁一切'), 0x78:('Destroy all buildings','摧毁所有建筑'),
 0x79:('Destroy all land units','摧毁所有陆军'), 0x7A:('Destroy all naval units','摧毁所有海军'),
 0x7B:('Mind control base','心灵控制基地'), 0x7C:('Restore mind-controlled base','归还被控基地'),
 0x7D:('Create building','创建建筑'), 0x7E:('Restore starting units','恢复起始单位'),
 0x7F:('Chrono screen effect','超时空屏幕特效'), 0x80:('Teleport all','传送所有'),
 0x81:('Set super weapon charge','设置超级武器充能'), 0x82:('Restore starting buildings','恢复起始建筑'),
 0x83:('Flash buildings of type','闪烁指定类型建筑'), 0x84:('SW set recharge time','超级武器:设置充能时间'),
 0x85:('SW reset recharge time','超级武器:重置充能时间'), 0x86:('SW reset','超级武器:重置'),
 0x87:('Set preferred target cell','设置偏好目标格'), 0x88:('Clear preferred target cell','清除偏好目标格'),
 0x89:('Set base center cell','设置基地中心'), 0x8A:('Clear base center cell','清除基地中心'),
 0x8B:('Blackout radar','雷达失效'), 0x8C:('Set defensive target cell','设置防御目标格'),
 0x8D:('Clear defensive target cell','清除防御目标格'), 0x8E:('Retint red','红移'),
 0x8F:('Retint green','绿移'), 0x90:('Retint blue','蓝移'), 0x91:('Jump camera home','镜头回基地'),
}

GOOD = {0x01, 0x0F, 0x43}
BAD = {0x02, 0x44, 0x45}
THREAT = {0x04, 0x07, 0x50, 0x5A, 0x5E, 0x5F, 0x60, 0x66, 0x6B, 0x77, 0x78, 0x79, 0x7A,
          0x7B, 0x3A, 0x6D, 0x3F, 0x2A, 0x5B, 0x80, 0x09}

# 动作参数的角色提示（按 YR 语义；不确定的留空，由值反查补足）
ROLE = {
 0x04: ('小队', '路径点'), 0x05: ('小队',), 0x06: (), 0x07: ('路径点', '小队'),
 0x0A: ('影片名',), 0x0B: ('文本键',), 0x0C: ('触发器',), 0x0E: ('阵营',),
 0x10: (), 0x11: ('路径点',), 0x13: ('音效名',), 0x14: ('音乐主题',), 0x15: ('语音名',),
 0x16: ('触发器',), 0x17: ('时间',), 0x1B: ('时间',), 0x1C: ('全局变量号', '值'), 0x1D: ('全局变量号',),
 0x22: ('超级武器',), 0x23: ('标签',), 0x25: ('阵营',), 0x26: ('阵营',),
 0x29: ('路径点', '动画'), 0x2A: ('路径点',), 0x35: ('触发器',), 0x36: ('触发器',),
 0x38: ('局部变量号', '值'), 0x39: ('局部变量号',), 0x46: ('标签',), 0x50: ('路径点', '小队'),
 0x28: ('路径点', '路径点', '路径点', '路径点'), 0x30: ('路径点',), 0x12: ('路径点',), 0x65: ('路径点',),
 0x53: ('分组号',), 0x54: ('分组号',), 0x63: ('路径点', '音效名'), 0x67: ('文本键',),
 0x68: ('小队',), 0x6B: ('小队', '路径点'), 0x6C: ('箱子类型',), 0x6D: ('阵营',),
 0x70: ('路径点',), 0x7D: ('建筑类型',), 0x83: ('建筑类型',), 0x84: ('超级武器', '时间'),
 0x87: ('格坐标',), 0x89: ('格坐标',), 0x8C: ('格坐标',),
}
EVENT_ROLE = {
 0x01: ('路径点',), 0x02: ('阵营',), 0x03: ('阵营',), 0x06: (), 0x07: (), 0x0C: ('金额',),
 0x0D: ('分钟',), 0x01: ('阵营', '路径点'), 0x0E: (), 0x0F: ('数量',), 0x10: ('数量',), 0x13: ('建筑类型',),
 0x14: ('单位类型',), 0x15: ('步兵类型',), 0x16: ('飞行器类型',), 0x17: ('小队',),
 0x18: ('路径点',), 0x19: ('行号',), 0x1A: ('列号',), 0x1B: ('全局变量号',), 0x1C: ('全局变量号',),
 0x22: ('路径点',), 0x24: ('局部变量号',), 0x25: ('局部变量号',), 0x2C: ('阵营',),
 0x33: ('延迟',), 0x34: ('金额',), 0x3B: ('路径点',), 0x3C: ('对象类型',), 0x3D: ('对象类型',),
}

EVENT_FIELDS = 3      # 实证：种类 + 2 参数（5 张图 99%+ 正好用完）
ACTION_FIELDS = 8     # 实证：种类 + 7 参数，无分隔符（5 张图 100% 正好用完）

def parse_ini_text(path):
    raw = open(path, 'rb').read()
    if not any(mk in raw for mk in (b'[Basic]', b'[Map]', b'[Triggers]')):
        raise SystemExit('未找到地图 INI 段（[Basic]/[Map]/[Triggers]）')
    lines, cur = [], b''
    for c in raw:
        if c == 13: continue
        if c == 10:
            if cur: lines.append(cur)
            cur = b''
        elif 9 <= c < 127: cur += bytes([c])
    if cur: lines.append(cur)
    return [l.decode('latin1') for l in lines]

def parse_sections(lines):
    secs, cur = {}, None
    for ln in lines:
        s = ln.strip()
        m = re.match(r'^\[(.+?)\]', s)
        if m:
            cur = m.group(1); secs.setdefault(cur, []); continue
        if cur and '=' in s and not s.startswith(';'):
            k, v = s.split('=', 1); secs[cur].append((k.strip(), v.strip()))
    return secs

def to_list(secs, name):
    out = {}
    for k, v in secs.get(name, []):
        out[int(k) if k.isdigit() else k] = v
    return out

def build_labels(secs):
    """用地图自身的表，把裸 ID 变成人类可读的名字。值为 (文本, 类别)。"""
    lab = {}
    def add(sec, what, namefield, kind):
        for k, v in secs.get(sec, []):
            parts = [p.strip() for p in v.split(',')]
            nm = parts[namefield] if len(parts) > namefield else ''
            if k.isdigit() and nm and int(k) not in lab:
                lab[int(k)] = ('%s %s' % (what, nm), kind)
    add('TeamTypes', '小队', 1, 'ref')
    add('TaskForces', '特遣队', 1, 'ref')
    add('ScriptTypes', '脚本', 1, 'ref')
    add('Tags', '标签', 1, 'ref')
    add('Triggers', '触发器', 2, 'ref')
    add('Countries', '阵营', 1, 'ref')
    add('Houses', '阵营', 1, 'ref')
    for k, v in secs.get('Waypoints', []):
        if k.isdigit() and int(k) not in lab:
            lab[int(k)] = ('路径点 %s' % k, 'waypoint')
    for k, v in secs.get('VariableNames', []):
        parts = [p.strip() for p in v.split(',')]
        if k.isdigit() and parts and parts[-1] and int(k) not in lab:
            lab[int(k)] = ('变量 %s' % parts[-1], 'var')
    return lab

# 这些角色期待"名称型"取值（会去地图表里反查名字）；其余角色是字面量，不做反查
NAME_ROLES = {'小队', '特遣队', '脚本', '标签', '触发器', '阵营', '超级武器',
              '建筑类型', '单位类型', '步兵类型', '飞行器类型', '对象类型',
              '影片名', '语音名', '音效名', '音乐主题', '动画', '文本键'}

def describe(p, roles, labels, skip_zeros=True):
    """把参数渲染成人话：角色优先；只有无角色时才做值反查，且仅反查"看起来像引用"的大 ID。"""
    out = []
    for i, tok in enumerate(p):
        if not tok: continue
        if skip_zeros and tok in ('0', '-1', ''): continue
        role = roles[i] if roles and i < len(roles) else None
        if role:
            if role in NAME_ROLES and tok.isdigit() and int(tok) in labels \
                    and labels[int(tok)][1] == 'ref':
                out.append('%s=%s' % (role, labels[int(tok)][0]))
            else:
                out.append('%s %s' % (role, tok))
            continue
        if tok.isdigit() and int(tok) >= 100000 and int(tok) in labels:
            out.append(labels[int(tok)][0])
        else:
            out.append(tok)
    return '，'.join(out)

def parse_entries(secs, name, per):
    out = {}
    for k, v in secs.get(name, []):
        f = [x.strip() for x in v.split(',')]
        if not f: continue
        try: n = int(f[0])
        except ValueError: continue
        i, cur = 1, []
        for _ in range(n):
            if i >= len(f): break
            cur.append(f[i:i+per]); i += per
        out[int(k) if k.isdigit() else k] = (cur, f[i:])   # (条目, 尾巴)
    return out

# 目标相关识别：任务目标在 YR/MO 地图里的惯例标记
OBJ_NAME = re.compile(r'(?i)(\[ob\d*\]|\[obj|[^a-z]obj\b|objective|mission:obj|eva_objective)')
OBJ_EVA = re.compile(r'(?i)objective')

def objective_phase(name):
    n = (name or '').lower()
    if '/start/' in n or n.startswith('[ob') and 'start' in n: return ('start', '目标开始')
    if '/end' in n or 'complete' in n: return ('end', '目标完成')
    if 'hint' in n: return ('hint', '目标提示')
    if 'fail' in n: return ('fail', '目标失败')
    return ('', '目标')

def is_objective(t):
    if OBJ_NAME.search(t.get('name') or ''): return True
    for e in t.get('effects', []):
        if e['kind'] == 0x15 and any(OBJ_EVA.search(p) for p in e['params']): return True
        if e['kind'] == 0x0B and any('obj' in p.lower() for p in e['params']): return True
    for c in t.get('conditions', []):
        if 'obj' in (c.get('nl') or '').lower(): return True
    return False

def classify(kinds, objective=False):
    out = []
    if kinds & GOOD: out.append(('胜利相关', 'win'))
    if kinds & BAD: out.append(('失败相关', 'lose'))
    if kinds & THREAT: out.append(('威胁/敌对', 'threat'))
    if objective: out.insert(0, ('目标相关', 'objective'))
    if not (kinds & (GOOD | BAD | THREAT)) and not objective:
        out.append(('无直接胜负影响', 'neutral'))
    return out

def render(path):
    secs = parse_sections(parse_ini_text(path))
    trig = to_list(secs, 'Triggers')
    ev = parse_entries(secs, 'Events', EVENT_FIELDS)
    ac = parse_entries(secs, 'Actions', ACTION_FIELDS)
    labels = build_labels(secs)
    # ---- 目标依赖图：动作记录本身（含无法归属触发器的"孤儿"记录）就是边 -------
    # 0x35 EnableTrigger / 0x16 ForceTrigger 的第一个参数 = 被激活的触发器
    enablers, disablers, win_src = {}, {}, set()
    for src, (entries, tail) in ac.items():
        for e in entries:
            if not e or not e[0].isdigit(): continue
            k = int(e[0]); ps = e[1:]
            tgt = int(ps[0]) if ps and ps[0].lstrip('-').isdigit() else None
            if k in (0x35, 0x16) and tgt is not None: enablers.setdefault(tgt, set()).add(src)
            if k == 0x36 and tgt is not None: disablers.setdefault(tgt, set()).add(src)
            if k in (0x01, 0x0F): win_src.add(src)
    rep = {'file': os.path.basename(path), 'path': path, 'triggers': [], 'summary': {}}
    for tid in sorted(k for k in trig if isinstance(k, int)):
        parts = [p.strip() for p in trig[tid].split(',')]
        house = parts[0] if parts else ''
        name = parts[2] if len(parts) > 2 else ''
        t = {'id': tid, 'name': name, 'house': house, 'flags': parts[3:8],
             'conditions': [], 'effects': [], 'tags': [], 'extra': []}
        evs, evx = ev.get(tid, ([], []))
        acs, acx = ac.get(tid, ([], []))
        t['extra'] = [x for x in (evx + acx) if x][:8]
        for e in evs:
            k = int(e[0]) if e[0].isdigit() else 0
            en, zh = EVENT.get(k, ('Event 0x%X' % k, '事件 0x%X' % k))
            t['conditions'].append({'kind': k, 'en': en, 'zh': zh, 'params': e[1:],
                                    'nl': describe(e[1:], EVENT_ROLE.get(k), labels)})
        for a in acs:
            k = int(a[0]) if a[0].isdigit() else 0
            en, zh = ACTION.get(k, ('Action 0x%X' % k, '动作 0x%X' % k))
            params = list(a[1:])
            # 实证：动作条目 = 种类 + 6 参数 + 1 个尾标记（A/U 之类），尾标记不算参数
            trail = params.pop() if params and len(params[-1]) <= 3 and not params[-1].isdigit() else None
            t['effects'].append({'kind': k, 'en': en, 'zh': zh, 'params': params, 'trail': trail,
                                 'nl': describe(params, ROLE.get(k), labels)})
        own_enables = [int(e['params'][0]) for e in t['effects']
                       if e['kind'] in (0x35, 0x16) and e['params'] and e['params'][0].isdigit()]
        t['unlocks'] = own_enables
        t['unlocked_by'] = sorted(enablers.get(tid, []))
        t['disabled_by'] = sorted(disablers.get(tid, []))
        t['win_linked'] = tid in win_src or any(e['kind'] in (0x01, 0x0F) for e in t['effects'])
        t['text_only'] = (not t['conditions']) and (not t['effects'])
        t['dynamic'] = bool(t['unlocked_by'])
        obj = is_objective(t)
        t['objective'] = obj
        if obj:
            ph, phz = objective_phase(t['name'])
            t['objective_phase'] = ph
            t['objective_phase_zh'] = phz
        t['categories'] = [{'zh': z, 'kind': kk}
                           for z, kk in classify({a['kind'] for a in t['effects']}, obj)]
        rep['triggers'].append(t)
    def name_of(i):
        v = labels.get(i)
        return v[0] if v else str(i)
    rep['objectives'] = [{'trigger_id': t['id'], 'name': t['name'], 'phase': t.get('objective_phase', ''),
                          'dynamic': t['dynamic'], 'text_only': t['text_only'], 'win_linked': t['win_linked'],
                          'unlocks': [name_of(i) for i in t['unlocks']],
                          'unlocked_by': [name_of(i) for i in t['unlocked_by']],
                          'disabled_by': [name_of(i) for i in t['disabled_by']],
                          'phase_zh': t.get('objective_phase_zh', ''),
                          'conditions': [c['zh'] for c in t['conditions']],
                          'effects': [e['zh'] for e in t['effects']],
                          'categories': [c['kind'] for c in t['categories']]}
                         for t in rep['triggers'] if t['objective']]
    rep['summary'] = {'triggers': len(rep['triggers']),
                      'objectives': len(rep['objectives']),
                      'events': sum(len(v[0]) for v in ev.values()),
                      'actions': sum(len(v[0]) for v in ac.values()),
                      'labels': len(labels)}
    return rep

def to_markdown(rep):
    o = ['# 任务触发器报告 / Mission trigger report', '', '- 文件 / File: `%s`' % rep['file'],
         '- 触发器 %d / 事件 %d / 动作 %d / 可解析引用 %d' % (rep['summary']['triggers'],
         rep['summary']['events'], rep['summary']['actions'], rep['summary']['labels']), '']
    for t in rep['triggers']:
        badge = ' / '.join(x['zh'] for x in t['categories']) or '-'
        o.append('## [%s] %s · 阵营 %s · **%s**' % (t['id'], t['name'], t['house'], badge))
        o.append('')
        if t['conditions']:
            o.append('**触发条件 / Conditions**')
            for c in t['conditions']:
                o.append('- %s ／ %s%s' % (c['zh'], c['en'], ('  ' + c['nl']) if c['nl'] else ''))
        else:
            o.append('**触发条件 / Conditions**: 无（开局即评估）')
        o.append('')
        if t['effects']:
            o.append('**触发效果 / Effects**')
            for e in t['effects']:
                o.append('- %s ／ %s%s' % (e['zh'], e['en'], ('  ' + e['nl']) if e['nl'] else ''))
        o.append('')
    objs = rep.get('objectives', [])
    if objs:
        o.append('## 目标流程 / Objective flow')
        o.append('')
        for x in objs:
            bits = []
            if x['phase']: bits.append('阶段=' + x['phase'])
            if x['win_linked']: bits.append('通向胜利')
            if x['text_only']: bits.append('纯文字（无触发器记录）')
            if x['dynamic']: bits.append('后续激活')
            line = '- **%s**（#%s）%s' % (x['name'] or '?', x['trigger_id'],
                                          ('  [' + '，'.join(bits) + ']') if bits else '')
            o.append(line)
            if x['unlocked_by']: o.append('    - 解锁自 / unlocked by: ' + '，'.join(x['unlocked_by']))
            if x['unlocks']: o.append('    - 完成后解锁 / unlocks: ' + '，'.join(x['unlocks']))
            if x['disabled_by']: o.append('    - 会被禁用 / disabled by: ' + '，'.join(x['disabled_by']))
        o.append('')
    return chr(10).join(o)

def to_csv_rows(rep):
    rows = [['map', 'trigger_id', 'trigger_name', 'house', 'category', 'objective', 'objective_phase',
             'objective_kind', 'unlocks', 'unlocked_by',
             'conditions_zh', 'conditions_en', 'effects_zh', 'effects_en']]
    for t in rep['triggers']:
        rows.append([rep['file'], str(t['id']), t['name'], t['house'],
                     '/'.join(x['zh'] for x in t['categories']),
                     ('是' if t['objective'] else ''), t.get('objective_phase', ''),
                     ('动态' if t['dynamic'] else ('静态' if not t['text_only'] else '纯文字')),
                     ' | '.join(str(i) for i in t.get('unlocks', [])),
                     ' | '.join(str(i) for i in t.get('unlocked_by', [])),
                     ' | '.join((c['zh'] + (' ' + c['nl'] if c['nl'] else '')) for c in t['conditions']),
                     ' | '.join(c['en'] for c in t['conditions']),
                     ' | '.join((e['zh'] + (' ' + e['nl'] if e['nl'] else '')) for e in t['effects']),
                     ' | '.join(e['en'] for e in t['effects'])])
    return rows

def write_csv(rows, path):
    import csv
    with open(path, 'w', encoding='utf-8-sig', newline='') as f:
        csv.writer(f).writerows(rows)

def collect(targets):
    files = []
    for t in targets:
        if os.path.isdir(t):
            for dp, dn, fn in os.walk(t):
                for f in fn:
                    if f.lower().endswith(('.map', '.ini')): files.append(os.path.join(dp, f))
        elif any(ch in t for ch in '*?'):
            import glob as _g; files.extend(_g.glob(t))
        else: files.append(t)
    return sorted(set(files))

if __name__ == '__main__':
    ap = argparse.ArgumentParser()
    ap.add_argument('files', nargs='*')
    ap.add_argument('--all', dest='all_paths', nargs='*', default=[])
    ap.add_argument('--out', dest='out')
    ap.add_argument('--json', dest='jsonout')
    ap.add_argument('--csv-dir', dest='csvdir')
    ap.add_argument('--json-all', dest='jsonall')
    ap.add_argument('--md-dir', dest='mddir')
    a = ap.parse_args()
    targets = collect(a.files + a.all_paths)
    if not targets:
        ap.print_help(); sys.exit(1)
    reports = []
    for p in targets:
        try:
            rep = render(p)
        except SystemExit as e:
            print('跳过 %s: %s' % (os.path.basename(p), e)); continue
        reports.append(rep)
        stem = os.path.splitext(os.path.basename(p))[0]
        if a.mddir:
            os.makedirs(a.mddir, exist_ok=True)
            open(os.path.join(a.mddir, stem + '.md'), 'w', encoding='utf-8').write(to_markdown(rep))
        if a.csvdir:
            os.makedirs(a.csvdir, exist_ok=True)
            write_csv(to_csv_rows(rep), os.path.join(a.csvdir, stem + '.csv'))
        if a.out and len(targets) == 1:
            open(a.out, 'w', encoding='utf-8').write(to_markdown(rep))
        if a.jsonout and len(targets) == 1:
            json.dump(rep, open(a.jsonout, 'w', encoding='utf-8'), ensure_ascii=False, indent=2)
        print('%-28s 触发器 %4d / 事件 %5d / 动作 %6d' % (stem, rep['summary']['triggers'],
              rep['summary']['events'], rep['summary']['actions']))
    if a.jsonall:
        merged = {'generated_from': len(reports), 'maps': reports}
        json.dump(merged, open(a.jsonall, 'w', encoding='utf-8'), ensure_ascii=False, indent=1)
        print('合并 JSON: %s  (%d 张图, %d 个触发器)' % (a.jsonall, len(reports),
              sum(len(r['triggers']) for r in reports)))
    if len(targets) == 1 and not any([a.out, a.mddir, a.csvdir, a.jsonout, a.jsonall]):
        sys.stdout.reconfigure(encoding='utf-8'); print(to_markdown(reports[0]))
