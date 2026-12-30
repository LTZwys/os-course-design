#!/usr/bin/env python3
import argparse, csv, json, math, os, pathlib, select, statistics, struct, subprocess, time
from contextlib import contextmanager

P = pathlib.Path
root = P(__file__).resolve().parent
scx = P('/sys/kernel/sched_ext')
def state():
    return (scx/'state').read_text().strip()

@contextmanager
def scheduler(mode, path):
    if state() != 'disabled':
        raise RuntimeError('sched_ext already active')
    if mode == 'default':
        yield
        return
    with path.open('w') as log, subprocess.Popen([root/'loader', mode], stdout=subprocess.PIPE,
                                                  stderr=log, text=True) as proc:
        try:
            if not select.select([proc.stdout],[],[],8)[0] or proc.stdout.readline().strip() != 'ready':
                raise RuntimeError('attach failed: '+str(path))
            if state()!='enabled' or (scx/'root/ops').read_text().strip()!='os_slice':
                raise RuntimeError('unexpected scheduler')
            yield
            if state()!='enabled' or proc.poll() is not None:
                raise RuntimeError('scheduler exited early')
        finally:
            proc.terminate()
            try:
                result = proc.communicate(timeout=5)[0]
            except subprocess.TimeoutExpired:
                proc.kill()
                proc.wait()
                raise
            log.write(result)
            if state()!='disabled':
                raise RuntimeError('scheduler still enabled')
        if proc.returncode:
            raise RuntimeError('invalid sample, see '+str(path))

def workload(mode, scene, seconds):
    cpus = sorted(os.sched_getaffinity(0))[-2:]
    if len(cpus)!=2:
        raise RuntimeError('need two vCPUs')
    ready,w = os.pipe()
    r,gate = os.pipe()
    jobs, rows, delays = [],[],[]
    try:
        for i in range(8):
            kind = 'fixed' if scene=='cpu' else ('periodic' if i>=6 else 'busy')
            cpu=cpus[i%2]
            cmd=[root/'bench',mode,kind,str(cpu),str(w),str(r),str(seconds)]
            p=subprocess.Popen(cmd,pass_fds=(w,r),stdout=subprocess.PIPE,text=True)
            jobs.append((p,kind,cpu))
        for _ in jobs:
            if not select.select([ready],[],[],4)[0] or os.read(ready,1)!=b'R':
                raise RuntimeError('worker setup failed')
        os.write(gate,struct.pack('=Q',time.monotonic_ns())*len(jobs))
        for p,kind,cpu in jobs:
            out=p.communicate(timeout=seconds+25)[0].splitlines()
            if p.returncode: raise RuntimeError('worker failure')
            wall,used,units,check,nv,ni,policy=map(int,out[0].split())
            assert policy==(0 if mode=='default' else 7)
            if kind=='periodic': assert len(out)==1+units and 0<units<=100*seconds
            delays.extend(map(int,out[1:]))
            rows.append(dict(pid=p.pid,cpu=cpu,kind=kind,wall_ns=wall,cpu_ns=used,
                             cpu_pct=round(100*used/wall,3),units=units,checksum=check,
                             voluntary=nv,involuntary=ni,policy=policy))
        if scene=='cpu': assert len({x['checksum'] for x in rows})==1
        return rows, sorted(delays)
    finally:
        for p,_,_ in jobs:
            if p.poll() is None: p.kill()
            p.wait()
        for fd in (ready,w,r,gate): os.close(fd)

def main():
    parser=argparse.ArgumentParser()
    parser.add_argument('--rounds',type=int,default=5)
    parser.add_argument('--seconds',type=int,default=30)
    parser.add_argument('--out',type=P,required=True)
    args=parser.parse_args()
    if not (1<=args.rounds<=100 and 1<=args.seconds<=300): parser.error('invalid limits')
    args.out.mkdir(parents=True,exist_ok=False)
    modes=['default','fixed','adaptive']
    records=[]
    for scene in ['cpu','mixed']:
        for i in range(args.rounds):
            for mode in modes[i%3:]+modes[:i%3]:
                prefix=args.out/f'{scene}-{i+1}-{mode}'
                with scheduler(mode,prefix.with_suffix('.log')):
                    rows,late=workload(mode,scene,args.seconds)
                sample = dict(workers=rows,delay_ns=late)
                if scene == 'mixed':
                    sample['planned_releases'] = 200 * args.seconds
                prefix.with_suffix('.json').write_text(json.dumps(sample,indent=2))
                wall=max(x['wall_ns'] for x in rows)/1e9
                rate=sum(x['units'] for x in rows if x['kind']!='periodic')/wall
                row=dict(scene=scene,round=i+1,mode=mode,wall_s=round(wall,4),
                         million_iters_s=round(rate,2),
                         switches=sum(x['voluntary']+x['involuntary'] for x in rows),
                         missed_pct=round(100*(1-len(late)/sample['planned_releases']),2) if late else '')
                for q in [50,95,99]:
                    row[f'p{q}_ms']=round(late[math.ceil(len(late)*q/100)-1]/1e6,4) if late else ''
                print(*row.values(),flush=True)
                records.append(row)
    with (args.out/'summary.csv').open('w',newline='') as f:
        writer=csv.DictWriter(f,fieldnames=records[0])
        writer.writeheader()
        writer.writerows(records)
    with (args.out/'median.csv').open('w',newline='') as f:
        writer=csv.writer(f)
        fields=list(records[0])[3:]
        writer.writerow(['scene','mode',*fields])
        for scene in ['cpu','mixed']:
            for mode in modes:
                group=[x for x in records if x['scene']==scene and x['mode']==mode]
                writer.writerow([scene,mode,*[statistics.median(x[k] for x in group)
                                  if group[0][k]!='' else '' for k in fields]])
if __name__=='__main__': main()
