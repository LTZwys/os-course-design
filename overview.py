"""Combine results from one invocation; never mix data from earlier runs."""
from html import escape
from pathlib import Path
import sys

folder = Path(sys.argv[1])
mode = sys.argv[2]
parts = ['''<!doctype html><html lang="zh"><meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<title>OS 课程设计 · 实验记录</title><style>
body{font:16px/1.65 system-ui;max-width:980px;margin:4% auto;padding:0 5%;color:#153047}
h2{border-top:1px solid #bdced6;padding-top:1em;margin-top:2em}
pre{background:#eff5f6;padding:16px;overflow:auto}a{color:#00675d}
</style><h1>操作系统课程设计 · 实验记录</h1>''']
def show(name, keep=lambda line: True):
    lines=(folder/name).read_text(errors='replace').splitlines()
    parts.append('<pre>'+escape('\n'.join(line for line in lines if keep(line)))+'</pre>')

parts.append('<p>'+escape(folder.name)+'</p>')
if mode=='quick':
    parts.append('<p>快速演示只运行一轮，每组混合负载 2 秒，不用于统计结论。</p>')
show('environment.txt')
show('status.txt')
def section(name,title,prefixes):
    if (folder/name).exists():
        parts.append('<h2>'+title+'</h2>')
        show(name,lambda line: line.strip().startswith(prefixes))
        parts.append(f'<a href="{name}">完整记录</a>')

section('task1.log','01　内存申请与触页',('>>>','PASS'))
if (folder/'scheduler').exists():
    parts.append('<h2>02　处理器调度</h2><a href="scheduler/report.html">查看三组对照图和每轮数据</a>')
    show('scheduler/median.csv')
section('task3.log','03　阻塞管道与原生管道',('PASS','RESULT','reader blocked','writer blocked'))
if (folder/'task4.log').exists():
    parts.append('<h2>04　锁竞争</h2><p>模式 0 无锁，1 自旋锁，2 互斥锁。无锁结果可能随运行变化。</p>')
    show('task4.log', lambda line: 'final=' in line)
    parts.append('<a href="task4.log">线程状态与持锁时序</a>')
section('task5.log','05　SFS 镜像',('测试汇总','[失败]'))
if (folder/'task6.log').exists():
    parts.append('<h2>06　内存盘</h2><p>依次记录加载前、加载后、校验后、卸载后的内存状态。</p>')
    show('task6.log')
section('joint.log','联合实验',('MEMORY','VmallocUsed','PASS','POLICY','RESULT','empty pipe'))
parts.append('</html>')
(folder/'index.html').write_text('\n'.join(parts),encoding='utf-8')
