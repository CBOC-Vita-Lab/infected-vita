#!/usr/bin/env python3
"""Reports from the guest profiler (config.txt aot_prof=1, vita/app/src/app_prof.h).

usage: gprof_report.py gprof.txt [--top N]                        the raw totals: every key, the full table
       gprof_report.py log.txt [--from SEC] [--to SEC] [--top N]  the [gprof] lines of a log (top lists of each second only)

Keys: F:<guest function entry pc> = that function's compiled code; H:<import stub pc> = inside, or blocked in, that system call
(named from tools/imports.tsv); none = no mark yet. A small leaf function that the compiler inlines (up to 16 instructions)
and a function replaced by a native hook carry no mark of their own: their time is in the caller.
"""
import argparse
import os
import re
import sys

ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
ap.add_argument('file')
ap.add_argument('--from', dest='t0', type=float, default=0, help='log only: first second')
ap.add_argument('--to', dest='t1', type=float, default=1e9, help='log only: last second')
ap.add_argument('--top', type=int, default=0, help='rows per table (default: all for gprof.txt, 25 for a log)')
ap.add_argument('--imports', default=os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..', 'tools', 'imports.tsv'))
a = ap.parse_args()

names = {}
try:
    with open(a.imports) as f:
        for line in f:
            p = line.rstrip('\n').split('\t')
            if len(p) >= 4:
                try:
                    names[int(p[0], 16)] = p[3]
                except ValueError:
                    pass
except OSError:
    print('(no %s: system calls stay unnamed)' % a.imports, file=sys.stderr)


def name(key):
    if key.startswith('H:'):
        return key + ' ' + names.get(int(key[2:], 16), '?')
    return key


# Totals over the run: ms (and calls) per key, apart for normal and spike frames.
ms = {}                   # key -> [normal, spike]
calls = {}                # H:key -> [normal, spike]
frames = [0, 0]
total_ms = [0.0, 0.0]
head = []

with open(a.file, errors='ignore') as f:
    lines = f.read().splitlines()

if lines and lines[0] == 'gprof-raw 1':
    for line in lines[1:]:
        p = line.split()
        if not p:
            continue
        if p[0] == 'config':
            head.append(line)
        elif p[0] == 'frames':
            frames = [int(p[1]), int(p[2])]
        elif p[0] == 'ms':
            total_ms = [float(p[1]), float(p[2])]
        elif p[0] == 'key':
            ms[p[1]] = [float(p[2]), float(p[3])]
        elif p[0] == 'hle':
            calls['H:' + p[1]] = [int(p[2]), int(p[3])]
else:
    a.top = a.top or 25
    window = None             # (normal frames, spike frames) of the second being read
    for line in lines:
        m = re.match(r'\[\s*([\d.]+) c\d\] \[gprof\] (.*)', line)
        if not m or not a.t0 <= float(m.group(1)) <= a.t1:
            continue
        body = m.group(2)
        w = re.match(r'window [\d.]+s frames=(\d+) spike=(\d+) \| ms/frame normal ([\d.]+) spike ([\d.]+)', body)
        if w:
            window = (int(w.group(1)) - int(w.group(2)), int(w.group(2)))
            for i in (0, 1):
                frames[i] += window[i]
                total_ms[i] += float(w.group(3 + i)) * window[i]
            continue
        h = re.match(r'([SN]) (top|hle calls/frame) ?(.*)', body)
        if not h or window is None:
            continue
        i = 1 if h.group(1) == 'S' else 0
        if h.group(2) == 'top':
            for item in h.group(3).split(')', 1)[-1].split('|'):
                p = item.split()
                if len(p) == 3 and p[2].endswith('%'):
                    ms.setdefault(p[0], [0.0, 0.0])[i] += float(p[1]) * window[i]
        else:
            for item in h.group(3).split('|'):
                p = item.split()
                if len(p) == 2 and p[0].startswith('H:'):
                    calls.setdefault(p[0], [0.0, 0.0])[i] += float(p[1]) * window[i]
    if frames[0] and not ms:
        head.append('the log has top lists only for seconds with a spike frame; use gprof.txt for a run without any')

nf, sf = frames
if nf + sf == 0:
    sys.exit('no frames: not a gprof.txt or a log with [gprof] lines, or nothing was sampled')
for line in head:
    print(line)
print('frames %d (spike %d = %.1f %%) | ms/frame all %.2f normal %.2f spike %.2f' % (
    nf + sf, sf, 100.0 * sf / (nf + sf), sum(total_ms) / (nf + sf), total_ms[0] / max(nf, 1), total_ms[1] / max(sf, 1)))


def limit(rows):
    return rows[:a.top] if a.top else rows


print('\nby time: ms per frame over all frames')
print('%-44s %8s %6s %6s %8s %8s' % ('key', 'ms/frame', '%', 'sum %', 'normal', 'spike'))
running = 0.0
for k in limit(sorted(ms, key=lambda k: -sum(ms[k]))):
    n, s = ms[k]
    share = 100.0 * (n + s) / max(sum(total_ms), 1e-9)
    running += share
    print('%-44s %8.3f %5.1f%% %5.1f%% %8.3f %8.3f' % (name(k), (n + s) / (nf + sf), share, running, n / max(nf, 1), s / max(sf, 1)))

if sf and nf:
    print('\nwhat a spike frame has more of than a normal one: ms per frame')
    print('%-44s %8s %8s %8s' % ('key', 'extra', 'spike', 'normal'))
    extra = sorted(ms, key=lambda k: -(ms[k][1] / sf - ms[k][0] / nf))
    for k in (extra[:a.top or 30]):
        n, s = ms[k]
        if s / sf - n / nf <= 0:
            break
        print('%-44s %+8.3f %8.3f %8.3f' % (name(k), s / sf - n / nf, s / sf, n / nf))

if calls:
    print('\nsystem calls per frame')
    print('%-44s %8s %8s %8s' % ('key', 'all', 'normal', 'spike'))
    for k in limit(sorted(calls, key=lambda k: -sum(calls[k]))):
        n, s = calls[k]
        print('%-44s %8.1f %8.1f %8.1f' % (name(k), (n + s) / (nf + sf), n / max(nf, 1), s / max(sf, 1)))
