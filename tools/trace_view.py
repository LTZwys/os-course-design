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


def single(path, inherit):
    fields = records(path)
    low,med,high,cpu = map(int, fields['threads'][0])
    names = {low:f'L-{low}',med:f'M-{med}',high:f'H-{high}',-1:'其他',0:'—'}
    held,start,release,end,m0,m1 = map(int,fields['markers'][0])
    events = list(kernel(fields,names))
    switches = [(t,b) for t,k,a,b,*_ in events if k==0 and start<=t<=end]
    changes = [(t,old,new) for t,k,a,b,old,new,*_ in events if k==2 and a==low and old!=new]
    wakes = [t for t,k,a,*_ in events if k==1 and a==high and release<=t<=end]
    require(held<start<release<=end and switches and wakes)
    require([(a,b) for _,a,b in changes]==([(89,69),(69,89)] if inherit else []))
    require(any(b==low for _,b in switches) and
            any(b==high and t>=wakes[0] for t,b in switches))
    # The unlock marker precedes pthread_mutex_unlock. Its return may even
    # occur after the high-priority thread has acquired and released the lock.
    require(m0<=m1)
    timeline = [(held,'程序','mutex_lock',f'{names[low]} 已持锁'),
                (start,'程序','mutex_lock',f'{names[high]} 请求锁'),
                (release,'程序','mutex_unlock',f'{names[low]} 开始解锁'),
                (end,'程序','mutex_lock',f'{names[high]} 获得锁')]
    for t,op in ((m0,'compute_begin'),(m1,'compute_end')):
        if start<=t<=end:
            timeline.append((t,'程序',op,names[med]))
    for t,k,a,b,old,new,c,_ in events:
        if not start<=t<=end:
            continue
        if k==0:
            op,desc = 'sched_switch',f'{names[a]} → {names[b]}'
        elif k==1:
            op,desc = 'sched_wakeup',names[a]
        else:
            op,desc = 'sched_pi_setprio',f'{names[a]} prio={old} → {new}'
        timeline.append((t,'内核',op,desc if c==cpu else f'{desc} [CPU {c}]'))
    lines = [(f'{(t-start)/1e6:9.4f}',src,op,desc)
             for t,src,op,desc in sorted(timeline,key=lambda x:x[0])]
    label = '优先级继承锁' if inherit else '普通互斥锁'
    header = f'{label}   CPU {cpu}   低 L={low}   中 M={med}   高 H={high}'
    return (header,lines),(path.name,path.read_text(encoding='utf8').splitlines())


def chain(path, mode):
    fields = records(path)
    ids = list(map(int,fields['ids'][0]))
    cycle = mode=='cycle'
    require(len(ids)==(3 if cycle else 5) and len(set(ids))==len(ids))
    names = {tid:f'T{i}' for i,tid in enumerate(ids)}
    if not cycle:
        names[ids[-1]]='干扰'
    names.update({-1:'其他',0:'—'})
    events = list(kernel(fields,names))
    actions = [(int(t),op,int(i),int(k),int(owner),int(tip))
               for t,op,i,k,owner,tip in fields['action']]
    owners,edges = {},{}
    start = end = None
    timeline = []
    aware = mode=='aware'
    previous = -1
    for t,op,i,k,owner,tip in actions:
        require(0<=k<3 and 0<=i<(3 if cycle else 4))
        lock = chr(65+k)
        if op in ('wait','reject'):
            require(owners.get(k)==owner and i not in edges)
            # Follow the candidate edge without adding a rejected request.
            route = [i,owner]
            while route[-1] in edges and route[-1] not in route[:-1]:
                route.append(edges[route[-1]])
            chain_text = ' → '.join(f'T{x}' for x in route)
            if op=='reject':
                require(cycle and start is None and route==[0,2,1,0])
                start = t
                text = f'T{i} 请求 {lock} 被拒绝  {chain_text}'
            else:
                require(len(set(route))==len(route))
                edges[i] = owner
                text = f'T{i} 等待 {lock}  {chain_text}'
                if i==3:
                    require(not cycle and start is None and route==[3,2,1,0] and tip==0)
                    start = t
        elif op=='got':
            require(k not in owners and owner==i)
            owners[k] = i
            edges.pop(i,None)
            text = f'T{i} 获得 {lock}'
            if i==3:
                require(k==2 and start is not None)
                end = t
        elif op=='release':
            require(owners.pop(k,None)==i and owner==-1)
            text = f'T{i} 开始释放 {lock}'
        else:
            raise ValueError('未知锁操作')
        if aware and tip>=0 and tip!=previous:
            text += f'  目标 T{tip}'
        previous = tip
        timeline.append((t,'程序',op,text))
    require(start is not None and not owners and not edges)
    require(cycle or (end is not None and start<end))
    # Keep the lock setup, then show every recorded scheduling event through unwind.
    stop = actions[-1][0]
    cpus = set()
    for t,kind,a,b,old,new,cpu,_ in events:
        if not start<=t<=stop:
            continue
        if kind==0:
            cpus.add(cpu)
            op,text = 'sched_switch',f'{names[a]} → {names[b]}'
        elif kind==1:
            op,text = 'sched_wakeup',names[a]
        else:
            op,text = 'sched_pi_setprio',f'{names[a]} prio={old} → {new}'
        timeline.append((t,'内核',op,text))
    require(len(cpus)==1)
    if not cycle:
        require(any(start<=t<=end and kind==0 and b in ids
                    for t,kind,a,b,*_ in events))
    header = f'CPU {cpus.pop()}  '+'  '.join(f'{names[tid]}={tid}' for tid in ids)
    note = ('T0 请求被拒绝时为 0' if cycle else
            f'T3 请求时为 0    获锁 {(end-start)/1e6:.4f} ms    整轮优先入队 {int(fields["stats"][0][0])} 次')
    rows = [(f'{(t-start)/1e6:9.4f}',src,op,text)
            for t,src,op,text in sorted(timeline,key=lambda x:x[0])]
    return (header,note,rows),(path.name,path.read_text(encoding='utf8').splitlines())


def comparison(folder, key):
    if key=='7':
        plain,a = single(folder/'plain-100-1.trace',False)
        pi,b = single(folder/'pi-100-1.trace',True)
        return [plain,pi], [a,b]
    pairs = [chain(folder/f'3-{mode}-1.trace',mode) for mode in ('fifo','aware','cycle')]
    return [block for block,_ in pairs],[log for _,log in pairs]
