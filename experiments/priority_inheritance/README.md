# 第 2、4 题扩展实验：锁持有者为什么得不到 CPU？

在单个 vCPU 上让低优先级线程 L 先持有锁 R，高优先级线程 H 请求 R，中优先级线程 M 做无锁计算。比较同一程序使用普通 pthread 互斥锁和 PTHREAD_PRIO_INHERIT 的差别。灵感来自 [PriChain](https://github.com/oscomp/first-prize-osf2025-linux-rtmutex)，继承机制由 Linux 原生 PI-futex / RT-mutex 提供。本项目实现受控复现、线程级 eBPF 事件采集、等待区间分解与交互式回放，仅跟踪这一把已知锁。

## 运行

在 Ubuntu 26.04 x86-64 实验虚拟机项目根目录以普通用户执行。沿用原课设构建依赖，另需可用的 bpftool、tracefs、BTF、sudo 和至少两个可用 CPU。

```bash
bash oslab.sh pi quick
bash oslab.sh pi full
python3 -B experiments/priority_inheritance/test_analysis.py
python3 -B experiments/priority_inheritance/run.py results/example --replay experiments/priority_inheritance/fixtures
```

快速模式运行 0 和 100 ms 两档各一对。完整模式 6 档 × 2 种协议 × 5 轮，轮换每轮的组序。打开终端给出的 index.html，选择干扰强度与轮次。重放可在无 BPF 权限的机器运行，输入为含 .trace 的目录，输出必须为新目录。fixtures 是本次正式测试中 100 ms 的第一对实测样本。

## 实现

1. trial.c 把线程绑定到允许集合中最后一个 CPU。每个工作线程设置 SCHED_FIFO，L/M/H 用户优先级依次为 10/20/30。L 拿锁后放行 H。H 放行 M，自己优先级更高，继续运行直到请求 R 并阻塞。这时普通组中 M 可以抢在 L 前运行；PI 组 L 继承 H 的优先级，先完成持锁计算并解锁。无干扰组仍唤醒 M，但不给它计算负载。
2. L 的持锁计算为 20 ms，M 的工作量为 0 至 500 ms，用 CLOCK_THREAD_CPUTIME_ID 控制。墙钟测量用 CLOCK_MONOTONIC，对齐 bpf_ktime_get_ns。每个进程有 alarm、外部 timeout 与实时 CPU 时间上限。只在实验虚拟机运行，不修改全局实时调度参数，不同时启用 sched_ext。
3. watch.bpf.c 只记录涉及三个目标 TID 的调度切换、唤醒及 PI 变更，过滤无关线程标识。用户态在放行线程前挂载，回收后分离程序并读取 ring buffer，丢事件时拒绝该轮。
4. run.py 取 H 请求前至加锁成功后的窗口，与相邻切换事件的执行区间求交。校验时序、窗口总长、优先级提升与恢复、M 进入顺序，异常直接报错。H 等锁时间包括进入和返回锁操作的开销。切换区间是墙钟估计，可能包含中断和虚拟机暂停。唤醒到调入是等待时间的一部分。
5. 依赖图结合预设的互斥锁 R、用户态标记与观测 TID 生成。事件列中 switch 的优先级属于切出和切入的两个线程。priority 才表示同一线程的优先级变化。本次 L 的内核优先级为 89 → 69 → 89，数值越小越优先。

## 实测

Ubuntu 26.04.1，内核 7.0.0-56-generic，虚拟机共 8 vCPU，试验使用 CPU 7。每个单元取五轮等待中位数。缩短比例按两组中位数计算。

| M 预算 ms | 普通锁 ms | PI 锁 ms | 等待缩短 |
|---:|---:|---:|---:|
| 0 | 20.208 | 20.131 | 0.38% |
| 10 | 30.269 | 20.125 | 33.51% |
| 50 | 70.293 | 20.126 | 71.37% |
| 100 | 120.282 | 20.130 | 83.26% |
| 200 | 220.296 | 20.149 | 90.85% |
| 500 | 520.297 | 20.142 | 96.13% |

M 的工作被推迟到 H 获锁之后，系统仍要完成这部分工作。结果只说明在这组可控负载中高优先级线程的等待下降。持锁者若主动睡眠等待 I/O，优先级提升无法消除这段睡眠。未实现通用死锁检测、多级依赖推断或新的内核锁算法。
