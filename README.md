# Linux 操作系统课程设计

在 Ubuntu 虚拟机上通过终端运行六道课设题和两项调度扩展实验。选择题号可查看内存和调度数据、操作字符设备和内存盘、观察内核线程或执行文件命令。

[技术方案](docs/技术方案与实现说明.md) · [验收步骤与记录](docs/六题实现与验收.md) · [版本变更](CHANGELOG.md)

## 工程导航

| 题目 | 内核与接口 | 用户程序与实验 |
|---|---|---|
| [1 内存](labs/task1_memory/) | `kernel/` 统计模块、`bpf/` 缺页探针 | `user/` 统计工具、`benchmarks/` 分阶段负载 |
| [2 调度](labs/task2_scheduler/) | `bpf/` 调度策略 | `user/` 加载器、`benchmarks/` 调度负载 |
| [3 通信](labs/task3_pipe/) | `kernel/` 字符设备、`include/` 驱动接口 | `user/` 读写程序、`benchmarks/` 基准、`tests/` 扩展校验 |
| [4 同步](labs/task4_locks/) | `kernel/` 锁竞争模块 | [线程状态与内核日志](tools/lock_demo.py)、`test.sh` |
| [5 文件系统](labs/task5_filesystem/) | 普通镜像或第 6 题块设备 | `user/` SFS、`test.sh` |
| [6 内存盘](labs/task6_ramdisk/) | `kernel/` 块设备驱动 | [扇区命令行](tools/ram_demo.py)、`test.sh` |

各题的 Makefile 和运行脚本保留在题目目录，编译后仍在该目录调用程序。[跨题实验](experiments/) 和管道测试复用[调度事件探针](common/bpf/)，各自生成所需的 BPF 骨架。[联调](integration/joint.py) 由 `oslab.sh` 启动，[系统测试](tests/) 检查扩展与资源保护，[报告工具](tools/overview.py) 汇总结果。

## 快速开始

已验证 Ubuntu 26.04 x86-64、内核 `7.0.0-56-generic`。建议至少 2 个可用 vCPU、2 GiB 空闲内存。需要与运行内核匹配的头文件、可用的 bpftool、BTF、tracefs、sched_ext，以及允许加载实验模块的签名策略。

在空闲实验虚拟机中使用普通用户，脚本按需调用 sudo。以下命令适用于当前工作树。v3.1.0 发布包沿用旧目录布局。

```bash
# 在当前源码根目录执行
sudo apt install build-essential clang libbpf-dev libelf-dev zlib1g-dev linux-headers-$(uname -r) python3
bpftool version
bash oslab.sh check
bash oslab.sh
```

若找不到 bpftool，请先安装与虚拟机内核匹配的 Linux 工具包。切换内核后要重新构建。实验期间不要并行运行其他入口、占用同名设备或加载其他 sched_ext 策略。RAM 盘卸载后数据会丢失。

## 终端演示

在项目根目录运行 `bash oslab.sh`。用数字选择实验，按回车确认。也可以用 `bash oslab.sh tui --task 6` 直接进入指定实验。

| 编号 | 项目 | 现场操作 |
|---|---|---|
| 1 | 内存使用信息统计 | 对照分配、读写与释放前后的系统和进程内存 |
| 2 | 进程调度 | 比较计算完成时间、切换次数和周期任务的执行情况 |
| 3 | 管道通信 | 选 1 输入文本，选 2 或 3 观察空读、满写阻塞，按回车唤醒对端 |
| 4 | 临界区管理 | 选 1 对照计数，选 2 在同一屏观察线程状态和锁日志 |
| 5 | 简易文件系统 | 选 1 依次输入 `write hello 你好`、`cat hello`、`rm hello`，退出后清除临时镜像 |
| 6 | 新增Linux驱动程序 | 在 `osram >` 输入 `load`，按扇区读写，执行 `test` 后卸载 |
| 7 | [优先级反转与优先级继承](experiments/priority_inheritance/README.md) | 同屏对照两种互斥锁的优先级变化和线程切换 |
| 8 | [多级锁依赖感知调度](experiments/lock_chain/README.md) | 对照调度顺序和等待时间，查看循环请求的处理结果 |

交互终端支持 `bash oslab.sh 1` 到 `bash oslab.sh 8`。脚本或重定向环境请显式使用 `tui --task`，旧脚本菜单与非交互模式中的数字 7、8 仍分别代表 quick、full。

### 第 1 题 · 内存使用信息统计

在同一张表中对照申请前、申请未访问、逐页写入后、逐页读取后和释放后五个阶段。系统的 MemFree、MemAvailable 和测试进程的 VmSize、VmRSS 统一换算为 MiB。新增次缺页是测试进程相邻两次 `ru_minflt` 的差值。各阶段先读取进程信息，再采样系统信息，系统读数还会受其他进程影响。旧日志未记录 VmSize 时显示 `—`。

### 第 2 题 · 进程调度

第一张表比较完成同一批计算任务所用的时间和上下文切换次数。第二张表对照计划次数、实际执行、跳过次数和平均唤醒延迟。跳过的周期没有延迟样本。第三张表显示自适应策略在首轮混合负载下分配各档时间片的次数及占比。

### 扩展实验

- 第 1 题直接显示次缺页处理耗时分布。第 3 题选 5 比较管道通知阈值、驱动通知次数、读进程唤醒和调入次数。
- 选 7 同屏比较普通互斥锁与优先级继承锁。以高优先级线程请求锁为零点，展示中优先级线程计算 100 毫秒时的第 1 轮。两列来自独立实验，各自使用自己的线程号和时钟起点。表中“—”表示等待期间未发生该事件。
- 选 8 查看第 1 轮三级锁依赖下的实际切换。箭头指向正在等待的锁的持有者。调度器的优先入队次数是整轮累计值。线程调入时间来自内核实际切换，取请求发出至取得锁之间的首次调入。循环请求来自单独一轮检测。
- 第 7、8 项按 `l` 查看本轮事件，按 `s` 看汇总，按 `r` 重新采集。日志中 CPU 行来自内核切换、唤醒、优先级事件，程序行来自锁操作和负载标记。负数表示早于请求时刻。只读回放不能重测。完整模式下第 8 项汇总覆盖 2–5 级依赖。
- 交互终端可用 `bash oslab.sh 7` 或 `bash oslab.sh 8` 单独进入。完整规模单项测试使用 `bash oslab.sh tui --task 8 --full`。批量测试使用 `bash oslab.sh quick` 或 `bash oslab.sh full`。

### 第 4 题 · 临界区管理

运行 `bash oslab.sh 4`，在同一个终端选择实验。参考华东师范大学 [Locks and Threads](https://ybwu.org/ecnu-oslabs/projects/lock_thread/docs/thread.html) 的共享计数器对照实验，使用 `oslocks.ko` 创建 4 个内核线程，实验结束后自动卸载模块。

1. **自旋锁**。无锁和自旋锁两轮都从零开始，4 个线程各递增 20 万次。按线程号列出各线程完成循环时看到的共享计数，再对比预期值和最终值。各行是同一变量的快照，不能相加。
2. **互斥锁**。每个线程持锁执行 `msleep(1000)` 后递增共享计数。上方每约 150 毫秒采样线程状态，结合内核日志区分持锁睡眠、等待互斥锁和已完成。下方按时间追加尝试、获锁和释放前的记录。仅在等待线程的睡眠采样、内核唤醒事件与获锁记录匹配时显示“唤醒后”。结束后保留最后一次采样，按回车返回。

建议终端至少 80 列、24 行。如需在另一终端独立查看原始状态，可在选 2 之前从项目根目录运行 `sudo python3 -I tools/lock_demo.py watch`。

## 运行与复核

结果页按回车返回，`l` 查看日志，`q` 退出当前菜单。

在交互终端运行 `bash oslab.sh` 并通过 sudo 验证后，主菜单依次在后台执行第 1、2、3、5 题、管道通知测试及扩展实验 7、8。选题后直接进入该题页面，未开始的测试优先排在下一项，结果自动显示。第 1 题先读取当前系统统计，再显示实验基线及各阶段数据，最后补上次缺页耗时。按回车可以提前返回，后台采集会继续。自动测试结果只在本次会话中复用。交互演示仍现场执行，使用同一设备时会等待当前自动测试释放资源。退出时取消排队项，等待正在执行的测试清理资源。要单独重新测量，可直接运行 `bash oslab.sh 1` 等单题命令。回放模式不启动后台测试。

默认按快速规模运行，调度每组一轮。用 `bash oslab.sh tui --full` 切换到完整规模。用 `python3 tools/tui.py --replay 结果目录` 只读回放现有记录，不加载模块。原始脚本菜单保留在 `bash oslab.sh menu`。

| 目标 | 命令 | 范围 |
|---|---|---|
| 选择单题 | `bash oslab.sh` | 也可用 `bash oslab.sh 1`，在交互终端将编号换为 1 至 8 |
| 快速演示 | `bash oslab.sh quick` | 六题和四项联调，调度每组一轮 |
| 完整验收 | `bash oslab.sh full` | 六题和四项联调，调度每组五轮，混合负载 10 秒 |
| 只做联调 | `bash oslab.sh joint` | 1+6 内存、5+6 存储、3+4 阻塞、2+3 通信调度 |
| **内存与管道专项测试** | `bash tests/extensions.sh` | [内存归因和缺页采样](labs/task1_memory/扩展功能说明.md)、[管道与调度事件](labs/task3_pipe/扩展功能说明.md) |
| 单锁实验 | `bash oslab.sh pi quick` | [优先级反转与继承](experiments/priority_inheritance/README.md)，可换为 full |
| 多级锁实验 | `bash oslab.sh chain quick` | [锁链、闭环预检与调度策略](experiments/lock_chain/README.md)，full 跑 100 组 |
| 资源保护 | `bash tests/guards.sh` | 六题构建后运行，检查异常输入、并发启动与已有设备保护 |

**六题 full 不包含专项、单锁、多级锁或资源保护测试**，请根据验收目标分别执行。批量测试结束后，在 `results/` 中找到本轮带时间戳的 `*-quick-*` 或 `*-full-*` 目录，打开其中的 `index.html` 查看汇总，`scheduler/report.html` 查看调度图表。将目录原名传给 `python3 verify_results.py 结果目录` 复核。专项测试在终端输出，成功标志为 `PASS extensions`。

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

运行 `bash oslab.sh 6` 后，在 `osram >` 下依次输入以下命令。

```text
load
info
write 0 Hello Linux
write 10 操作系统
read 0
read 10
test
unload
q
```

仅操作本次创建并独占打开的内存盘。每次写入一个扇区，文本最多 512 字节。测试会覆盖前 256 MiB，逐块读回并比较校验值，然后恢复本次手动写入的扇区和末扇区。卸载或退出会清空设备。以下命令可单独运行自动测试。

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
