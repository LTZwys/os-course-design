# Linux 操作系统课程设计

在一台 Ubuntu 虚拟机上运行六个独立实验和四项联合实验，观察内存、调度、通信、锁、文件系统和块设备如何协作。

本工程包含进程内存排行、缺页处理延迟直方图、管道在线调容和双向唤醒水位。通过 eBPF 分别记录驱动通知之外的读者唤醒与调度切入。保留 v3.0.0 的单锁和多级锁实验。

[下载 v3.1.0](https://github.com/LTZwys/os-course-design/releases/tag/v3.1.0) · [版本变更](CHANGELOG.md) · [技术方案](docs/技术方案与实现说明.md) · [验收记录](docs/六题实现与验收.md)

## 工程导航

| 题目 | 内核与接口 | 用户程序与实验 |
|---|---|---|
| [1 内存](labs/task1_memory/) | `kernel/` 统计模块、`bpf/` 缺页探针 | `user/` 统计工具、`benchmarks/` 分阶段负载 |
| [2 调度](labs/task2_scheduler/) | `bpf/` 调度策略 | `user/` 加载器、`benchmarks/` 调度负载 |
| [3 通信](labs/task3_pipe/) | `kernel/` 字符设备、`include/` 驱动接口 | `user/` 读写程序、`benchmarks/` 基准、`tests/` 扩展校验 |
| [4 同步](labs/task4_locks/) | `kernel/` 锁竞争模块 | `test.sh` |
| [5 文件系统](labs/task5_filesystem/) | 普通镜像或第 6 题块设备 | `user/` SFS、`test.sh` |
| [6 内存盘](labs/task6_ramdisk/) | `kernel/` 块设备驱动 | `test.sh` |

各题的 Makefile 和运行脚本保留在题目目录，编译后仍在该目录调用程序。[跨题实验](experiments/) 和管道测试复用[调度事件探针](common/bpf/)，各自生成所需的 BPF 骨架。[联调](integration/joint.py) 由 `oslab.sh` 启动，[系统测试](tests/) 检查扩展与资源保护，[报告工具](tools/overview.py) 汇总结果。

## 快速开始

已验证 Ubuntu 26.04 x86-64、内核 `7.0.0-56-generic`。建议至少 2 个可用 vCPU、2 GiB 空闲内存。需要与运行内核匹配的头文件、可用的 bpftool、BTF、tracefs、sched_ext，以及允许加载实验模块的签名策略。

在空闲实验虚拟机中使用普通用户，脚本按需调用 sudo。以下命令适用于当前工作树。v3.1.0 发布包沿用旧目录布局。

```bash
# 在当前源码根目录执行
sudo apt install build-essential clang libbpf-dev libelf-dev zlib1g-dev linux-headers-$(uname -r) python3
bpftool version
bash oslab.sh check
bash oslab.sh quick
```

若找不到 bpftool，请先安装与虚拟机内核匹配的 Linux 工具包。切换内核后要重新构建。实验期间不要并行运行其他入口、占用同名设备或加载其他 sched_ext 策略。RAM 盘卸载后数据会丢失。

## 从哪里开始

| 目标 | 命令 | 范围 |
|---|---|---|
| 选择单题 | `bash oslab.sh` | 也可用 `bash oslab.sh 1`，将编号换为 1 至 6 |
| 快速演示 | `bash oslab.sh quick` | 六题和四项联调，调度每组一轮 |
| 完整验收 | `bash oslab.sh full` | 六题和四项联调，调度每组五轮，混合负载 10 秒 |
| 只做联调 | `bash oslab.sh joint` | 1+6 内存、5+6 存储、3+4 阻塞、2+3 通信调度 |
| **内存与管道专项测试** | `bash tests/extensions.sh` | [内存归因和缺页采样](labs/task1_memory/扩展功能说明.md)、[管道与调度事件](labs/task3_pipe/扩展功能说明.md) |
| 单锁实验 | `bash oslab.sh pi quick` | [优先级反转与继承](experiments/priority_inheritance/README.md)，可换为 full |
| 多级锁实验 | `bash oslab.sh chain quick` | [锁链、闭环预检与调度策略](experiments/lock_chain/README.md)，full 跑 100 组 |
| 资源保护 | `bash tests/guards.sh` | 六题构建后运行，检查异常输入、并发启动与已有设备保护 |

**六题 full 不包含专项、单锁、多级锁或资源保护测试**，请根据验收目标分别执行。六题快速与完整测试会打印本轮目录，打开其中的 `index.html` 查看汇总，`scheduler/report.html` 查看调度图表。将目录原名传给 `python3 verify_results.py 结果目录` 复核。专项测试在终端输出，成功标志为 `PASS extensions`。

## 单题演示

以下手动命令需先构建相应模块和工具。项目根目录的 `make` 可构建六题基础程序，扩展测试会自行构建额外依赖。旧入口 `os246.sh` 仅用于第 2、4、6 题。

### 第 1、3、5 题

1. 第 1 题输出五阶段 RSS、缺页变化、连续采样和 Slab 双路径校验，见 memory.csv 与 task1.log。交换区从 /proc/meminfo 获取。
2. 第 3 题 reader 的数据走标准输出，诊断走标准错误。两个 kpipe 设备分别承载往返方向。脚本验证空读、满写、回绕内容和原生 pipe 对照。
3. 第 5 题手动演示可执行 `labs/task5_filesystem/sfs format demo.img`，再用 `echo hello | labs/task5_filesystem/sfs write demo.img hello` 和 `labs/task5_filesystem/sfs cat demo.img hello`。镜像必须为新路径。设备模式只接受 /dev/osram0，使用前 16 MiB。推荐使用 joint 模式自动创建、验证和释放。

### 第 2 题

```bash
sudo python3 labs/task2_scheduler/run.py --rounds 5 --seconds 10 --out trial
python3 labs/task2_scheduler/report.py trial
cat trial/median.csv
cat trial/mixed-1-adaptive.log
cat /sys/kernel/sched_ext/state
```

用浏览器打开 trial/report.html。每个 JSON 包含各进程耗时、CPU 占比、上下文切换、校验值及排序后的唤醒延迟，单位为 ns。log 给出三档预算的分配次数、略过的样本、有效样本和存储错误。summary.csv 保存每轮结果，median.csv 保存中位数。固定工作量场景不使用 seconds 参数。混合场景每组持续 seconds 秒。测试期间避免同时编译、运行其他基准或让虚拟机休眠。

### 第 4 题

```bash
sudo bash labs/task4_locks/test.sh
```

脚本依次加载无锁、自旋锁和互斥锁三种模式并卸载。现场手动观察可在一个终端执行以下命令，另一个终端运行 `sudo dmesg -w | grep --line-buffered oslocks`。完成后按 Ctrl+C 退出日志跟踪。

```bash
sudo insmod labs/task4_locks/oslocks.ko mode=2 threads=4
for i in {1..8}; do sudo ps -eLo pid,stat,wchan:32,comm | grep oslock; sleep 0.5; done
sudo rmmod oslocks
```

### 第 6 题

```bash
sudo bash labs/task6_ramdisk/test.sh
```

测试只接受本次新建的 /dev/osram0，会写入随机数据，验证读回后卸载。按 1 MiB 分块生成并重建随机内容，需要 320 MiB 内核内存和少量用户态缓冲。请勿在队友使用设备时执行。若要联调第 5 题，独立测试结束后单独执行以下命令。

```bash
sudo insmod labs/task6_ramdisk/osram.ko
sudo udevadm settle
lsblk /dev/osram0
# 新盘上可使用 sudo labs/task5_filesystem/sfs format /dev/osram0 及其他 SFS 命令，结束前导出所需数据
sudo rmmod osram
```

卸载会丢失盘中所有内容。第 5 题使用普通镜像时无需加载模块。
