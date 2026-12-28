#!/usr/bin/env python3
"""Render an offline comparison from the measured medians and per-run CSV."""
import csv, html, sys
from pathlib import Path

folder=Path(sys.argv[1])
def read(name):
    with (folder/name).open() as f:
        return list(csv.DictReader(f))
medians=read('median.csv')
runs=read('summary.csv')
labels={'default':'Linux 默认','fixed':'固定 4 ms','adaptive':'自适应 2 / 4 / 8 ms'}
parts=['''<!doctype html><html lang="zh"><meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<title>调度实验对照</title><style>
body{font:16px/1.6 system-ui;margin:4% auto;padding:0 5%;max-width:1040px;color:#19344b}
h2{border-top:2px solid #183b55;padding-top:18px;margin-top:42px}
section{display:grid;grid-template-columns:repeat(auto-fit,minmax(min(390px,100%),1fr));gap:12px 36px}
.row{display:grid;grid-template-columns:11em 1fr 5em;align-items:center;margin:6px 0;font-size:14px}
b{display:block;height:15px}strong{text-align:right}table{width:100%;font-size:14px;border-collapse:collapse}
td,th{text-align:right;padding:6px;border-bottom:1px solid #dae2e6}
summary{cursor:pointer;margin:32px 0 12px}details{overflow:auto}
</style><h1>处理器调度对照实验</h1>''']
parts.append(f'<p>每组 {len(runs)//6} 轮，图中取中位数。每张图单独定标，横条从零开始。</p>')
for scene,title in [('cpu','固定工作量 · 8 个计算进程'),('mixed','混合负载 · 6 个计算进程和 2 个周期任务')]:
    parts.append(f'<h2>{title}</h2><section>')
    rows=[x for x in medians if x['scene']==scene]
    metrics=[('million_iters_s','每秒百万次迭代 ↑'),('switches','上下文切换次数 ↓')]
    if scene=='mixed':
        metrics += [('p95_ms','唤醒延迟 P95（ms）↓'),('missed_pct','错过周期（%）↓')]
    for key,name in metrics:
        parts.append(f'<div><h3>{name}</h3>')
        peak=max(float(x[key]) for x in rows) or 1
        for row,color in zip(rows,['#70889b','#3979ae','#008775']):
            val=float(row[key])
            parts.append(f'<div class="row">{labels[row["mode"]]}<div><b style="background:{color};width:{100*val/peak}%"></b></div><strong>{val:g}</strong></div>')
        parts.append('</div>')
    parts.append('</section>')
parts.append('<p>延迟只统计实际执行的周期。错过周期越多，单看延迟越容易低估影响。</p>')
parts.append('<details><summary>查看各轮测量值</summary><table>')
for row in [list(runs[0])]+[list(x.values()) for x in runs]:
    parts.append('<tr>'+''.join('<td>'+html.escape(v)+'</td>' for v in row)+'</tr>')
parts.append('</table></details></html>')
(folder/'report.html').write_text('\n'.join(parts),encoding='utf-8')
