"""Collect bounded runs, or independently validate saved text traces offline."""
import argparse
import csv
import json
from pathlib import Path
from statistics import median
import subprocess
import time

HERE = Path(__file__).resolve().parent
STATE = Path('/sys/kernel/sched_ext/state')
MODES = ['plain', 'pi', 'fifo', 'aware', 'cycle']


def check(ok, message):
    if not ok:
        raise ValueError(message)


def verify(path, mode, d, trial):
    actions, events, ids, stats = [], [], [], []
    for line in path.read_text().splitlines():
        kind, *args = line.split()
        if kind == 'action':
            ns, op, *rest = args
            actions.append([int(ns), op, *map(int, rest)])
        elif kind == 'ids':
            ids = list(map(int, args))
        elif kind == 'event':
            events.append(list(map(int, args)))
        elif kind == 'stats':
            stats = list(map(int, args))
        else:
            raise ValueError(line)
    cycle = mode == 'cycle'
    check(len(ids) == len(set(ids)) == (d if cycle else d+2), 'thread count')
    check(set(e[2] for e in events if e[1] == 0) >= set(ids), 'missing switch')
    check(len({e[6] for e in events if e[1] == 0}) == 1, 'CPU migration')
    changes = [(ns, ids.index(t), before, after)
               for ns, kind, t, _, before, after, cpu in events if kind == 2]
    holders, waits = {}, {}
    frames = []
    start = end = rejects = acquired = 0
    base = actions[0][0]

    def follow(t):
        seen = set()
        while t in waits:
            if t in seen:
                return -2
            seen.add(t)
            if waits[t] not in holders:
                return t if t != d else -1
            t = holders[waits[t]]
        return t if seen else -1

    for ns, op, i, k, owner, tip in actions:
        check(0 <= k < d and 0 <= i < len(ids), 'invalid index')
        if op in ('wait', 'reject'):
            check(k in holders and i not in waits, 'invalid request')
            waits[i] = k
            if op == 'reject':
                check(cycle and follow(i) == -2 and len(waits) == d, 'false cycle')
                del waits[i]
                rejects += 1
            else:
                check(follow(i) >= 0, 'unhandled cycle')
                if i == d:
                    check(len(waits) == d and follow(d) == 0, 'incomplete chain')
                    start = ns
        elif op == 'got':
            check(k not in holders and waits.pop(i, k) == k, 'invalid grant')
            holders[k] = i
            acquired += 1
            if i == d:
                end = ns
        elif op == 'release':
            check(holders.pop(k) == i, 'invalid unlock')
        else:
            raise ValueError(op)
        check(holders.get(k, -1) == owner and follow(d) == tip, 'graph mismatch')
        frames.append([round((ns-base)/1e6, 4), op, i, k, tip, holders.copy(), waits.copy()])
    check(not holders and not waits and rejects == int(cycle)
          and acquired == 2*d-int(cycle), 'incomplete unwind')
    if not cycle:
        check(0 < start < end, 'missing wait interval')
    if mode == 'pi':
        for i in range(d):
            times = [(ns, new) for ns, t, old, new in changes if t == i]
            check(any(start <= ns <= end and new == 69 for ns, new in times)
                  and times[-1][1] == 89-i, f'T{i} PI or restoration missing')
    else:
        check(not changes, 'unexpected PI')
    if mode in ('fifo', 'aware'):
        check(len(stats) == 3 and stats[1] > 0 and (stats[0] > 0) == (mode == 'aware'),
              'scheduler counters')
    row = dict(depth=d, mode=mode, trial=trial, wait_ms=round((end-start)/1e6, 4)
               if not cycle else None, boosts=stats[0] if stats else 0,
               normal=stats[1] if stats else 0, fallback=stats[2] if stats else 0,
               rejected=rejects, pi_events=len(changes))
    return dict(**row, ids=ids, frames=frames,
                changes=[[round((ns-base)/1e6, 4), t, a, b] for ns, t, a, b in changes])


def idle():
    for _ in range(50):
        if STATE.read_text().strip() == 'disabled':
            return
        time.sleep(.02)
    raise RuntimeError('sched_ext 仍在运行，停止实验')


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('out', type=Path)
    parser.add_argument('--quick', action='store_true')
    parser.add_argument('--replay', action='store_true')
    args = parser.parse_args()
    out = args.out
    if not args.replay:
        out.mkdir(parents=True)
        (out/'plan.txt').write_text('quick' if args.quick else 'full')
    plan = (out/'plan.txt').read_text().strip()
    check(plan in ('quick', 'full'), 'unknown plan')
    samples, summary = [], []
    for d in ([3] if plan == 'quick' else range(2, 6)):
        for r in range(1, 2 if plan == 'quick' else 6):
            for mode in (MODES if r % 2 else MODES[::-1]):
                path = out/f'{d}-{mode}-{r}.trace'
                if not args.replay:
                    idle()
                    with path.open('x') as stream:
                        subprocess.run(['sudo', '-n', 'timeout', '-k', '1', '8',
                                        str(HERE/'experiment'), mode, str(d)],
                                       stdout=stream, check=True)
                    idle()
                try:
                    samples.append(verify(path, mode, d, r))
                except Exception:
                    print('验证失败', path)
                    raise
        row = dict(depth=d)
        for mode in MODES[:-1]:
            row[mode] = round(median(x['wait_ms'] for x in samples
                                     if x['depth'] == d and x['mode'] == mode), 3)
        print(row, flush=True)
        summary.append(row)
    fields = list(samples[0])[:-3]
    with (out/'samples.csv').open('w', newline='') as stream:
        writer = csv.DictWriter(stream, fields, extrasaction='ignore')
        writer.writeheader()
        writer.writerows(samples)
    html = (HERE/'report.html').read_text(encoding='utf8')
    (out/'index.html').write_text(html.replace('__DATA__', json.dumps([summary, samples])),
                                  encoding='utf8')
    print(f'PASS {len(samples)}')


if __name__ == '__main__':
    main()
