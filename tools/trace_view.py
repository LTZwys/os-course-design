"""Read scheduler trace files. Times are relative to the actual lock request."""
from pathlib import Path


def require(condition):
    if not condition:
        raise ValueError('调度记录缺失或与锁操作不一致')


def records(path):
    fields = {}
    for line in Path(path).read_text(encoding='utf8').splitlines():
        kind, *args = line.split()
        fields.setdefault(kind,[]).append(args)
    return fields


def kernel(fields, names):
    events = sorted(tuple(map(int,r)) for r in fields['event'])
    for t,kind,a,b,old,new,cpu in events:
        if kind == 0:
            text = f'切换  {names[a]} → {names[b]}'
        elif kind == 1:
            text = f'唤醒  {names[a]}'
        elif kind == 2:
            text = f'{names[a]} 优先级 {old} → {new}'
        else:
            raise ValueError('未知调度事件')
        yield t,kind,a,b,old,new,cpu,text


def details(events, start, actions):
    lines = [(t, f'CPU {cpu:<3}  {text}') for t,_,_,_,_,_,cpu,text in events]
    lines.extend((t,'程序     '+text) for t,text in actions)
    return [f'{(t-start)/1e6:10.4f}    {text}' for t,text in sorted(lines,key=lambda pair:pair[0])]


def single(path, inherit):
    fields = records(path)
    low,med,high,cpu = map(int, fields['threads'][0])
    names = {low:'低',med:'中',high:'高',-1:'其他',0:'—'}
    held,start,release,end,m0,m1 = map(int,fields['markers'][0])
    events = list(kernel(fields,names))
    actions = [(held,'低优先级线程持锁'),(start,'高优先级线程请求锁'),
               (release,'低优先级线程开始解锁'),(end,'高优先级线程获得锁'),
               (m0,'中优先级线程开始计算'),(m1,'中优先级线程结束计算')]
    switches = [(t,b) for t,k,a,b,*_ in events if k==0 and start<=t<=end]
    changes = [(t,old,new) for t,k,a,b,old,new,*_ in events if k==2 and a==low and old!=new]
    wakes = [t for t,k,a,*_ in events if k==1 and a==high and release<=t<=end]
    require(held<start<release<=end and switches and wakes)
    require([(a,b) for _,a,b in changes]==([(89,69),(69,89)] if inherit else []))
    def first(tid,after=start):
        return next((t for t,b in switches if b==tid and t>=after),None)
    def stamp(t):
        return '—' if t is None else f'{(t-start)/1e6:.4f}'
    require(first(low) is not None and first(high,wakes[0]) is not None)
    result = [f'CPU {cpu}', f'{low}/{med}/{high}',
              stamp(changes[0][0]) if changes else '—',stamp(first(med)),stamp(first(low)),
              stamp(release),stamp(changes[1][0]) if changes else '—',stamp(wakes[0]),
              stamp(first(high,wakes[0])),stamp(end)]
    return result,details(events,start,actions)


def chain(path):
    fields = records(path)
    ids = list(map(int,fields['ids'][0]))
    names = {tid:f'T{i}' for i,tid in enumerate(ids)}
    names.update({-1:'其他',0:'—'})
    actions = [(int(t),op,int(i),int(k),int(owner),int(tip))
               for t,op,i,k,owner,tip in fields['action']]
    cycle = 'cycle' in path.name
    depth = len(ids) if cycle else len(ids)-2
    if not cycle:
        names[ids[-1]]='干扰'
    events = list(kernel(fields,names))
    ops = {'got':'获得','release':'开始释放','wait':'请求','reject':'请求被拒绝'}
    log = [(t,f'T{i} {ops[op]} 锁{chr(65+k)}') for t,op,i,k,_,_ in actions]
    edges = {}
    start = end = None
    for t,op,i,k,owner,tip in actions:
        if op in ('wait','reject'):
            edges[i] = owner
            if op=='reject' or i==depth:
                start = t
                route = [i]
                while route[-1] in edges and len(route)<=depth:
                    route.append(edges[route[-1]])
                if cycle:
                    require(op=='reject' and route[-1]==i and len(set(route))==depth)
                    return ' → '.join(f'T{x}' for x in route),details(events,t,log)
                require(route==list(range(depth,-1,-1)) and tip==0)
        if op=='got' and i==depth:
            end=t
    require(not cycle and start is not None and end is not None and start<end)
    switches = [(t,b,c) for t,k,a,b,_,_,c,_ in events if k==0 and start<=t<=end and b in ids]
    require(switches and len({c for _,_,c in switches})==1)
    def first(tid):
        value = next((t for t,b,_ in switches if b==tid),None)
        return '—' if value is None else f'{(value-start)/1e6:.4f}'
    result = [f'CPU {switches[0][2]}', str(ids[0]),
              names[switches[0][1]], *[first(t) for t in ids[:depth+1]],
              fields['stats'][0][0],f'{(end-start)/1e6:.4f}']
    return (result,' → '.join(f'T{x}' for x in route)),details(events,start,log)


def comparison(folder, key):
    if key=='7':
        plain,a = single(folder/'plain-100-1.trace',False)
        pi,b = single(folder/'pi-100-1.trace',True)
        labels = ['处理器','线程号（低 / 中 / 高）','低优先级线程提升优先级',
                  '中优先级线程首次调入','低优先级线程恢复运行','低优先级线程开始解锁',
                  '低优先级线程恢复优先级','高优先级线程被唤醒','高优先级线程恢复运行','高优先级线程获得锁']
        rows = [('事件','普通互斥锁','优先级继承锁'),*zip(labels,plain,pi)]
        return [('中优先级线程计算 100 毫秒 · 第 1 轮',rows)], [('普通互斥锁',a),('优先级继承锁',b)]
    (fifo,route),a = chain(folder/'3-fifo-1.trace')
    (aware,other),b = chain(folder/'3-aware-1.trace')
    cycle,c = chain(folder/'3-cycle-1.trace')
    require(route==other)
    labels = ['处理器','T0 线程号','首先调入的实验线程',
              'T0 首次调入','T1 首次调入','T2 首次调入','T3 首次调入','优先入队次数','T3 获得锁']
    rows = [('事件','普通队列','依赖感知'),*zip(labels,fifo,aware)]
    blocks = [('等待关系  '+route+'  ·  第 1 轮',rows),
              ('单独测试循环等待',[('将形成的循环','请求处理'),(cycle,'拒绝')])]
    return blocks,[('普通队列',a),('依赖感知',b),('循环等待',c)]
