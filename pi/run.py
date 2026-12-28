#!/usr/bin/env python3
"""Collect only the three trial threads. Analysis/report run without sudo."""
import argparse
import csv
import json
import statistics
import subprocess
import time
from pathlib import Path

HERE = Path(__file__).resolve().parent


def require(condition, why):
    if not condition:
        raise ValueError(why)


def analyze(text, mode, load, number):
    lines = text.splitlines()
    require(lines[0].startswith('threads ') and lines[1].startswith('markers '), 'bad trace')
    low, medium, high, cpu = map(int, lines[0].split()[1:])
    names = {low: 'L', medium: 'M', high: 'H', -1: 'other', 0: '-'}
    a, b, c, d, m0, m1 = map(int, lines[1].split()[1:])
    require(a < b < c <= d and b <= m0 <= m1, 'thread order')
    events = sorted([list(map(int, line.split()[1:])) for line in lines[2:]])
    totals = dict.fromkeys(['L','M','H','other'], 0)
    segments, trace, changes = [], [], []
    current, start = 'other', None
    wake, resumed, blocked = None, None, None
    rel = lambda t: round((t-b)/1e6, 6)
    for t, kind, tid, other, old, new, core in events:
        x, y = names[tid], names[other]
        trace.append([rel(t), ['switch','wake','priority'][kind], x,y,old,new,core])
        if kind == 0:
            require(core == cpu and x == current, 'incomplete CPU switch trace')
            if start is not None:
                segments.append([current,rel(start),rel(t)])
                totals[current] += max(0, min(d,t)-max(b,start))
            if x == 'H' and b <= t < c and blocked is None:
                blocked = t
            if y == 'H' and wake is not None and resumed is None:
                resumed = t
            current, start = y,t
        elif kind == 1 and x == 'H' and c <= t <= d:
            wake = t
        elif kind == 2 and x == 'L' and old != new:
            changes.append([rel(t),old,new])
    require(sum(totals.values()) == d-b and blocked and wake and resumed, 'missing wait events')
    require(blocked <= wake <= resumed <= d, 'unexpected wake order')
    pairs = [(old,new) for _,old,new in changes]
    if mode == 'pi':
        require(pairs == [(89,69),(69,89)], 'missing boost or restore')
        require(m0 >= d, 'M ran ahead of inherited owner')
    else:
        require(not pairs and m1 <= c, 'unexpected plain lock order')
    row = dict(mode=mode,load_ms=load,trial=number,wait_ms=rel(d),
               low_ms=totals['L']/1e6,medium_ms=totals['M']/1e6,
               high_ms=totals['H']/1e6,other_ms=totals['other']/1e6,
               wake_to_run_us=(resumed-wake)/1e3,changes=len(changes))
    return dict(row=row,cpu=cpu,tids=[low,medium,high],segments=segments,
                events=trace,changes=changes,held=rel(a),release=rel(c),
                blocked=rel(blocked),wake=rel(wake),resumed=rel(resumed),
                medium=[rel(m0),rel(m1)])


def report(out, data):
    rows = [item['row'] for item in data]
    with (out/'trials.csv').open('w', newline='') as f:
        writer = csv.DictWriter(f, fieldnames=list(rows[0]))
        writer.writeheader()
        writer.writerows(rows)
    summary = []
    for load in sorted({r['load_ms'] for r in rows}):
        medians = []
        for mode in ('plain','pi'):
            subset = [r['wait_ms'] for r in rows if r['mode']==mode and r['load_ms']==load]
            medians.append(statistics.median(subset))
        summary.append([load,*medians,100*(1-medians[1]/medians[0])])
    with (out/'summary.csv').open('w',newline='') as f:
        w = csv.writer(f)
        w.writerow(['load_ms','plain_median_ms','pi_median_ms','reduction_pct'])
        w.writerows(summary)
    payload = json.dumps(dict(data=data,summary=summary),allow_nan=False)
    (out/'events.json').write_text(payload,encoding='utf8')
    html = (HERE/'view.html').read_text(encoding='utf8')
    (out/'index.html').write_text(html.replace('/*DATA*/null',payload),encoding='utf8')
    print('ms: M load | ordinary | PI | reduction')
    for m,x,y,pct in summary:
        print(f'{m:4} {x:9.3f} {y:9.3f} {pct:7.2f}%')


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('out',type=Path)
    parser.add_argument('--quick', action='store_true')
    parser.add_argument('--replay', type=Path, help='rebuild from raw recordings')
    args = parser.parse_args()
    out = args.out
    out.mkdir(parents=True,exist_ok=False)
    data = []
    if args.replay:
        files = sorted(args.replay.glob('*.trace'))
        require(files,'no recordings')
        for f in files:
            mode,ms,i = f.stem.split('-')
            require(mode in ('plain','pi'), 'unknown protocol')
            data.append(analyze(f.read_text(),mode,int(ms),int(i)))
        ids = {(x['row']['mode'],x['row']['load_ms'],x['row']['trial']) for x in data}
        loads = {m for _,m,_ in ids}
        rounds = {i for _,_,i in ids}
        require(len(ids)==len(files) and ids == {(mode,m,i) for mode in ('plain','pi')
                for m in loads for i in rounds}, 'missing or duplicate comparisons')
    else:
        loads = [0,100] if args.quick else [0,10,50,100,200,500]
        for i in range(1, (1 if args.quick else 5)+1):
            for ms in loads:
                modes = ['plain','pi'] if i%2 else ['pi','plain']
                for mode in modes:
                    p = subprocess.run(['sudo','-n','timeout','-k','1','8',str(HERE/'trial'),
                                        mode,str(ms)],text=True,stdout=subprocess.PIPE,check=True,timeout=12)
                    (out/f'{mode}-{ms}-{i}.trace').write_text(p.stdout)
                    item = analyze(p.stdout,mode,ms,i)
                    data.append(item)
                    print(f'{mode} M={ms} round={i} wait={item["row"]["wait_ms"]:.3f} ms',flush=True)
                    if ms >= 200:
                        time.sleep(.65)
    report(out,data)


if __name__ == '__main__':
    main()
