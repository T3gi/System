#!/usr/bin/env python3
# lab5_compare.py LOG... - S3 / long-run numbers from UART logs (same method for all three firmwares)
import re, sys, statistics

B64 = re.compile(r'^[A-Za-z0-9+/=]{30,}$')

def lines(path):
    with open(path, 'rb') as f:
        for raw in f.read().split(b'\n'):
            s = raw.decode('utf-8', 'replace').strip('\r')
            if not B64.match(s):
                yield s

def analyze(path):
    ticks, loads, presses = [], [], []
    frames = []            # [start_tick, end_tick, strips, bad]
    pong = 0; last_tick_line = ''
    cur = None; last_t = None; pending = None
    load_in_frame = []
    in_frame = False
    for s in lines(path):
        m = re.match(r'TICK t=(\d+)', s)
        if m:
            if int(m.group(1)) > TMAX:
                continue            # my later appended command runs
            last_t = int(m.group(1)); ticks.append(last_t); last_tick_line = s
            if cur is not None and cur[2] >= 9 and cur[1] is None:
                cur[1] = last_t
            continue
        m = re.match(r'LOAD pct=(\d+)', s)
        if m:
            loads.append(int(m.group(1)))
            if in_frame:
                load_in_frame.append(int(m.group(1)))
            continue
        m = re.search(r'name=capture_start latency_us=(\d+)', s)
        if m:
            presses.append([int(m.group(1)), in_frame]); continue
        if s.startswith('BUTTON capture'):
            cur = [last_t, None, 0, 0]; frames.append(cur); in_frame = True
            if presses:
                presses[-1][1] = False
            continue
        if s.startswith('---STRIP-BEGIN') and cur is not None:
            if 'drop=0 ' not in s:
                cur[3] += 1
            continue
        if s.startswith('---STRIP-END') and cur is not None:
            cur[2] += 1
            if cur[2] >= 9:
                in_frame = False
            continue
        if s.startswith('PONG'):
            pong += 1
    d = [b - a for a, b in zip(ticks, ticks[1:]) if b > a]   # b < a: a reset
    out = {}
    out['ticks'] = len(ticks)
    if d:
        out['period min/med/max'] = (min(d), statistics.median(d), max(d))
        out['viol +-10'] = sum(1 for x in d if abs(x - 1000) > 10)
        out['missed'] = sum(max(0, round(x / 1000) - 1) for x in d)
    normal = [p[0] for p in presses if not p[1]]
    during = [p[0] for p in presses if p[1]]
    out['latency normal n/max'] = (len(normal), max(normal) if normal else None)
    out['latency during n/max'] = (len(during), max(during) if during else None)
    dur = [f[1] - f[0] for f in frames if f[0] is not None and f[1] is not None]
    out['frames'] = len(frames)
    out['frame dur (tick ms) min/max'] = (min(dur), max(dur)) if dur else None
    out['bad strips'] = sum(f[3] for f in frames)
    out['LOAD max all / in frame'] = (max(loads) if loads else None, max(load_in_frame) if load_in_frame else None)
    out['pong'] = pong
    out['last TICK'] = last_tick_line[:90]
    return out

for p in sys.argv[1:]:
    # LOG or LOG:TMAX (ignore TICK lines after t=TMAX ms)
    TMAX = 10 ** 12
    if ':' in p:
        p, tm = p.rsplit(':', 1); TMAX = int(tm)
    print('==', p)
    for k, v in analyze(p).items():
        print('  ', k, v)
