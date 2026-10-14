#!/usr/bin/env python3
"""暂停/取消暂停往返延迟测量（训练侧视角：写共享内存 → 游戏实际停/动）。

用法：
  py -3 tools/pause_latency.py --instance .local/instances/inst09 [--cycles 5] [--hold-ms 300]

判据：
  * 暂停生效：frames_ran 与 current_frame 双双停止增长
    - frames_ran   = 钩子统计的“跑完的游戏帧”（暂停期间不增）
    - current_frame= 引擎自己的帧计数 0xA8ED84
  * 恢复生效：frames_ran 重新增长
"""
import argparse
import json
import os
import statistics
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import yr_control as yc


def measure_fps(p, window_ms=200.0):
    a = yc.read(p)
    t0 = time.perf_counter()
    time.sleep(window_ms / 1000.0)
    b = yc.read(p)
    return (b['frames_ran'] - a['frames_ran']) / (time.perf_counter() - t0)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--instance', required=True)
    ap.add_argument('--cycles', type=int, default=5)
    ap.add_argument('--hold-ms', type=int, default=300)
    ap.add_argument('--timeout', type=float, default=1.5)
    ap.add_argument('--quiet-ms', type=float, default=3.0, help='判定静止所需的连续无变化窗口')
    ns = ap.parse_args()

    name, p = yc.attach(ns.instance)
    st = yc.read(p)
    if st['magic'] != yc.MAGIC:
        print(json.dumps({'error': 'control block not initialised（游戏没在跑？）', 'name': name}, ensure_ascii=False))
        return 2
    if not st['in_match']:
        print(json.dumps({'error': 'instance not in match', **st}, ensure_ascii=False))
        return 2

    fps = measure_fps(p)
    rows = []
    for i in range(ns.cycles):
        s0 = yc.read(p)
        f0, c0 = s0['frames_ran'], s0['current_frame']
        t0 = time.perf_counter()
        yc.write(p, paused=1, steps=0)
        last_val, last_change, stopped_at, timed_out = f0, t0, None, False
        while True:
            s = yc.read(p)
            now = time.perf_counter()
            if s['frames_ran'] != last_val:
                last_val, last_change = s['frames_ran'], now
            elif (now - last_change) * 1000.0 >= ns.quiet_ms:
                stopped_at = now
                break
            if (now - t0) > ns.timeout:
                stopped_at, timed_out = now, True
                break
        time.sleep(0.02)
        a = yc.read(p)
        time.sleep(0.15)
        b = yc.read(p)
        held = (time.perf_counter() - stopped_at) * 1000.0
        if held < ns.hold_ms:
            time.sleep((ns.hold_ms - held) / 1000.0)
        f_frozen = yc.read(p)
        t1 = time.perf_counter()
        yc.write(p, paused=0, steps=0)
        f_new, c_new = f_frozen['frames_ran'], f_frozen['current_frame']
        while True:
            s = yc.read(p)
            if s['frames_ran'] != f_frozen['frames_ran']:
                f_new, c_new = s['frames_ran'], s['current_frame']
                break
            if (time.perf_counter() - t1) > ns.timeout:
                break
        resume_ms = (time.perf_counter() - t1) * 1000.0
        rows.append({
            'cycle': i + 1,
            'pause_req_to_last_frame_ms': round((last_change - t0) * 1000.0, 3),
            'pause_req_to_stop_confirmed_ms': round((stopped_at - t0) * 1000.0, 3),
            'frames_ran_after_pause_req': last_val - f0,
            'stop_timed_out': timed_out,
            'frames_ran_frozen': a['frames_ran'] == b['frames_ran'],
            'current_frame_frozen': a['current_frame'] == b['current_frame'],
            'current_frame_seen': [a['current_frame'], b['current_frame']],
            'frames_ran_at_resume': f_frozen['frames_ran'],
            'moves_after_resume': c_new != f_frozen['current_frame'],
            'resume_req_to_next_frame_ms': round(resume_ms, 3),
            'frame_after_resume': f_new,
        })
        time.sleep(0.15)

    def col(k):
        return [r[k] for r in rows]
    summary = {
        'fps_while_running': round(fps, 1),
        'frame_period_ms': round(1000.0 / fps, 3) if fps > 0 else None,
        'pause_req_to_last_frame_ms': {'min': min(col('pause_req_to_last_frame_ms')), 'median': statistics.median(col('pause_req_to_last_frame_ms')), 'max': max(col('pause_req_to_last_frame_ms'))},
        'resume_req_to_next_frame_ms': {'min': min(col('resume_req_to_next_frame_ms')), 'median': statistics.median(col('resume_req_to_next_frame_ms')), 'max': max(col('resume_req_to_next_frame_ms'))},
        'all_frozen_frames_ran': all(col('frames_ran_frozen')),
        'all_frozen_current_frame': all(col('current_frame_frozen')),
        'cycles': ns.cycles, 'hold_ms': ns.hold_ms,
    }
    print(json.dumps({'instance': ns.instance, 'summary': summary, 'rows': rows}, ensure_ascii=False, indent=2))
    return 0


if __name__ == '__main__':
    sys.exit(main())
