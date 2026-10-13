#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""mix_reader.py —— RA2/YR (.mix) 归档读取器：索引自证解析、按名/按内容查找、解包。

用法:
  py -3 tools/mix_reader.py list <mix> [--limit N]
  py -3 tools/mix_reader.py probe <mix>              # 打印索引自证结果与候选格式
  py -3 tools/mix_reader.py find <mix> <子串>          # 按内容子串找成员（无需文件名 CRC）
  py -3 tools/mix_reader.py extract <mix> <内容子串> <输出文件>
  py -3 tools/mix_reader.py extract-by-id <mix> <id-hex> <输出文件>
"""
import sys, os, struct, argparse, zlib

def crc_table():
    t = []
    for i in range(256):
        c = i << 24
        for _ in range(8):
            c = ((c << 1) ^ 0x04C11DB7) & 0xFFFFFFFF if (c & 0x80000000) else ((c << 1) & 0xFFFFFFFF)
        t.append(c)
    return t
TBL = crc_table()

def crc_be(name):
    c = 0xFFFFFFFF
    for b in name.upper().encode('latin1'):
        c = ((c << 8) & 0xFFFFFFFF) ^ TBL[((c >> 24) ^ b) & 0xFF]
    return c

def crc_le(name):
    c = 0xFFFFFFFF
    for b in name.upper().encode('latin1'):
        c = ((c >> 8) ^ TBL[(c ^ b) & 0xFF]) & 0xFFFFFFFF
    return c

ORDERS = {'id,off,size': (0,1,2), 'off,size,id': (1,2,0), 'off,id,size': (1,0,2)}

def _consistent(ents, n, allow_first_small=True):
    if not ents: return False
    spans = []
    for i, (o, s) in enumerate(ents):
        if s <= 0 or s > n or o < 0 or o + s > n: return False
        if not allow_first_small and o < 0x1000: return False
        spans.append((o, o + s))
    spans.sort()
    for a, b in zip(spans, spans[1:]):
        if b[0] < a[1]: return False
    return True

def detect(path, min_run=64):
    d = open(path, 'rb').read()
    n = len(d)
    best = None
    for start in range(0, 0x4000):
        for order_name, (fi, fj, fk) in ORDERS.items():
            # 先用少量条目试，再逐步加长
            ents = []
            k = 0
            while k < min_run and start + (k+1)*12 <= n:
                a, b, c = struct.unpack_from('<III', d, start + k*12)
                f = [a, b, c]
                ents.append((f[fi], f[fk]))   # (offset, size)；另一个是 id
                k += 1
            if not ents: continue
            # 只要求 (off,size) 合法且互不重叠
            ok = True
            spans = []
            for (o, s) in ents:
                if s <= 0 or o + s > n: ok = False; break
                spans.append((o, o+s))
            if not ok: continue
            spans.sort()
            if any(spans[i+1][0] < spans[i][1] for i in range(len(spans)-1)): continue
            # 命中：尽量往前扩一点，判断 max off 之后的区域像不像头部
            best = (start, order_name, fi, fj, fk)
            break
        if best: break
    if not best: return d, None, None
    start, order_name, fi, fj, fk = best
    # 推断条目数：从 start 连续解析，直到不合法或超出文件
    ents = []
    k = 0
    while start + (k+1)*12 <= n:
        a, b, c = struct.unpack_from('<III', d, start + k*12)
        f = [a, b, c]
        o, s, cid = f[fi], f[fk], f[fj]
        if s <= 0 or o + s > n: break
        ents.append((cid, o, s))
        k += 1
    return d, order_name, ents

def open_mix(path):
    d, order, ents = detect(path)
    return d, order, ents

def cmd_probe(path):
    d, order, ents = open_mix(path)
    print('文件 %s  (%d 字节)' % (os.path.basename(path), len(d)))
    print('头 24 字节: %s' % d[:24].hex())
    print('索引格式 = %s' % order)
    if not ents:
        print('未识别出索引'); return
    print('条目数 = %d' % len(ents))
    idx_end = None
    for cid, o, s in ents[:5]:
        print('   id=%08X off=%d size=%d head=%s' % (cid, o, s, d[o:o+12].hex()))
    print('   最小 off=%d  最大 off+size=%d' % (min(e[1] for e in ents), max(e[1]+e[2] for e in ents)))
    # 索引区应在最小 off 之前
    print('   推断索引结束 = %d' % min(e[1] for e in ents))
    for nm in ('SHEART.MAP', 'RULESMD.INI', 'RA2MD.CSF', 'MAPSMD.MIX'):
        be, le = crc_be(nm), crc_le(nm)
        print('   %-12s BE=%08X %s | LE=%08X %s' % (nm, be, 'HIT' if any(e[0]==be for e in ents) else '-',
                                                     le, 'HIT' if any(e[0]==le for e in ents) else '-'))

def cmd_list(path, limit):
    d, order, ents = open_mix(path)
    print('%s: %s, %d 条' % (os.path.basename(path), order, len(ents or [])))
    for cid, o, s in (ents or [])[:limit]:
        print('  %08X  off=%-12d size=%-10d head=%s' % (cid, o, s, d[o:o+16].hex()))

def cmd_find(path, needle):
    d, order, ents = open_mix(path)
    nb = needle.encode('latin1')
    hits = []
    for cid, o, s in ents or []:
        if d.find(nb, o, o+s) >= 0: hits.append((cid, o, s))
    print('内容含 %r 的成员: %d' % (needle, len(hits)))
    for cid, o, s in hits[:20]:
        print('  id=%08X off=%d size=%d' % (cid, o, s))
    return hits

def uncompress(data):
    """MIX 内文件可能是压缩的：前 2 字节标志 + 解压后长度。尝试 deflate / zlib 原样。"""
    if len(data) < 4: return data, 'raw'
    flag = struct.unpack_from('<H', data, 0)[0]
    if flag in (0, 0xFFFF): return data[2:] if flag == 0 else data, 'raw'
    # 常见：0x0001/0x0002/0x0004 → zlib/deflate/LZO
    for start in (2, 4):
        for wbits in (15, -15):
            try:
                out = zlib.decompress(data[start:], wbits)
                return out, 'deflate@%d' % start
            except Exception: pass
    return data, 'unknown(flag=0x%04X)' % flag

def cmd_extract(path, needle, out):
    d, order, ents = open_mix(path)
    nb = needle.encode('latin1')
    for cid, o, s in ents or []:
        if d.find(nb, o, o+s) >= 0:
            body, how = uncompress(d[o:o+s])
            open(out, 'wb').write(body)
            print('已导出 id=%08X (%s, %d → %d 字节) → %s' % (cid, how, s, len(body), out))
            return 0
    print('未找到内容含 %r 的成员' % needle); return 1

def cmd_extract_id(path, hexid, out):
    d, order, ents = open_mix(path)
    want = int(hexid, 16)
    for cid, o, s in ents or []:
        if cid == want:
            body, how = uncompress(d[o:o+s])
            open(out, 'wb').write(body)
            print('已导出 id=%08X (%s, %d → %d 字节) → %s' % (cid, how, s, len(body), out))
            return 0
    print('索引中无 id=%08X' % want); return 1

if __name__ == '__main__':
    ap = argparse.ArgumentParser()
    sub = ap.add_subparsers(dest='cmd')
    p1 = sub.add_parser('probe'); p1.add_argument('mix')
    p2 = sub.add_parser('list'); p2.add_argument('mix'); p2.add_argument('--limit', type=int, default=10)
    p3 = sub.add_parser('find'); p3.add_argument('mix'); p3.add_argument('needle')
    p4 = sub.add_parser('extract'); p4.add_argument('mix'); p4.add_argument('needle'); p4.add_argument('out')
    p5 = sub.add_parser('extract-by-id'); p5.add_argument('mix'); p5.add_argument('id'); p5.add_argument('out')
    a = ap.parse_args()
    if a.cmd == 'probe': cmd_probe(a.mix)
    elif a.cmd == 'list': cmd_list(a.mix, a.limit)
    elif a.cmd == 'find': cmd_find(a.mix, a.needle)
    elif a.cmd == 'extract': sys.exit(cmd_extract(a.mix, a.needle, a.out))
    elif a.cmd == 'extract-by-id': sys.exit(cmd_extract_id(a.mix, a.id, a.out))
    else: ap.print_help()