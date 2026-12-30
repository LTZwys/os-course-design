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

现场演示运行 `bash oslab.sh`，第 1、2、6 题和扩展实验 7、8 直接展示结果。第 1 题的次缺页耗时由独立的 512 MiB 负载测得。第 3、4、5 题按操作选择。也可在终端运行 `bash oslab.sh 3` 直接进入管道菜单。选 1 后输入一行文本，由 writer 写入、reader 读回，空行退出。选 2 或 3 可分别观察空读和满写的睡眠位置，按回车唤醒对端。第 5 题选 1 可在临时镜像上执行 `write hello 你好`、`cat hello`、`rm hello`，退出后清除临时镜像。

### 第 1 题 · 内存使用信息统计

在同一张表中对照申请前、申请未访问、逐页写入后、逐页读取后和释放后五个阶段。系统的 MemFree、MemAvailable 和测试进程的 VmSize、VmRSS 统一换算为 MiB。新增次缺页是测试进程相邻两次 `ru_minflt` 的差值。各阶段先读取进程信息，再采样系统信息，系统读数还会受其他进程影响。旧日志未记录 VmSize 时显示 `—`。

### 扩展实验

- 第 1 题直接显示次缺页处理耗时分布。第 3 题选 5 比较管道通知阈值、驱动通知次数、读进程唤醒和调入次数。
- 选 7 查看优先级反转与优先级继承。改变中优先级线程的干扰时长，比较普通互斥锁和优先级继承锁下高优先级线程等待时间的中位数。
- 选 8 查看多级锁依赖感知调度。分别对比 FIFO 与依赖感知调度、普通互斥锁与优先级继承锁，并显示闭环请求与拒绝次数。默认测试 3 级依赖，完整规模覆盖 2–5 级。
- 交互终端可用 `bash oslab.sh 7` 或 `bash oslab.sh 8` 单独进入。完整规模单项测试使用 `bash oslab.sh tui --task 8 --full`。批量测试使用 `bash oslab.sh quick` 或 `bash oslab.sh full`。

### 第 4 题 · 内核线程与锁

参考华东师范大学 [Locks and Threads](https://ybwu.org/ecnu-oslabs/projects/lock_thread/docs/thread.html) 的共享计数器对照实验。按本题要求，Ubuntu 上通过 Kbuild 编译 `oslocks.ko`，加载时创建内核线程，实验结束后卸载。两个终端都在项目目录运行 `bash oslab.sh 4`。

1. **短临界区**。终端 A 选 1。两轮都从零开始，4 个内核线程各执行 20 万次递增。对照无锁和 spinlock 的最终计数与 800000 的差值。表格按线程号排列，每行是该线程完成循环时看到的共享计数，不能相加，也不代表完成顺序。若无锁组恰好达到预期，可重跑观察。
2. **长临界区**。终端 B 先选 3，终端 A 再选 2。A 显示每个线程尝试、获锁、释放前的内核消息，并与本轮 `dmesg` 核对。持锁期间执行 `msleep(1000)` 再递增。其他线程可以同时尝试，但下一条获锁必须在上一位持有者的释放前记录之后。
3. **睡眠与唤醒**。B 每 150 ms 采样一次 `ps`。结合 A 中的线程号识别持锁者和等待者。持锁者也会睡眠，因此不能只靠 D 状态判断谁在等锁。已完成循环的线程可能停在 S 状态等待卸载。A 通过独立 tracefs 实例按线程名和 PID 匹配 `sched_wakeup`，未采到时不推断唤醒。
4. **分析比较**。选 4 查看两类锁的代价。长临界区用自旋锁会让竞争者忙等，持有普通自旋锁时不可调用睡眠函数。短临界区用 mutex 在无竞争时可走快速路径，竞争时睡眠和调度开销可能超过递增本身。
5. **可选复测**。选 5 输入 `compare 2 200000` 或 `compare 4 200000` 改变并发度。也可输入 `none 4 200000`、`spin 4 200000` 或 `mutex 4`，输入 `q` 返回。

结果页按回车返回，`l` 查看日志，`q` 退出当前菜单。

在交互终端运行 `bash oslab.sh` 并通过 sudo 验证后，主菜单依次在后台执行第 1、2、3、5、6 题、管道通知测试及扩展实验 7、8。选题后直接进入该题页面，未开始的测试优先排在下一项，结果自动显示。第 1 题先读取当前系统统计，再显示实验基线及各阶段数据，最后补上次缺页耗时。按回车可以提前返回，后台采集会继续。自动测试结果只在本次会话中复用。交互演示仍现场执行，使用同一设备时会等待当前自动测试释放资源。退出时取消排队项，等待正在执行的测试清理资源。要单独重新测量，可直接运行 `bash oslab.sh 1` 等单题命令。回放模式不启动后台测试。

默认按快速规模运行，调度每组一轮。用 `bash oslab.sh tui --full` 切换到完整规模。用 `python3 tools/tui.py --replay 结果目录` 只读回放现有记录，不加载模块。原始脚本菜单保留在 `bash oslab.sh menu`。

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
