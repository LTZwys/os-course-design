# 操作系统课程设计 · 六题与多级锁依赖实验 v3.0.0

第 1、3 题扩展可用 `bash tests/extensions.sh` 单独验证。见 [进程内存与缺页统计](task1/扩展功能说明.md) 和 [管道容量与唤醒水位](task3/扩展功能说明.md)。请在空闲实验虚拟机上运行。

运行 `bash oslab.sh chain quick` 演示三把锁的五种模式，或用 `bash oslab.sh chain full` 完成 100 组测试。见 [多级锁依赖、闭环预检与 sched_ext 策略](chain/README.md)。实验独立启动，保留原六题和单锁对照入口。

在新版本目录运行 `bash oslab.sh pi quick` 或 `bash oslab.sh pi full`。见 [锁竞争实验与追踪说明](pi/README.md)。此实验独立运行，不进入原六题的 quick / full，原调度算法未变。

在 Ubuntu 26.04 虚拟机内以普通用户运行。旧版目录仍可独立使用。

```bash
cd ~/os-v3.0.0
bash oslab.sh check
bash oslab.sh
```

| 命令 | 行为 |
|---|---|
| `bash oslab.sh 1` 至 `bash oslab.sh 6` | 单项构建和测试。第 5 题镜像测试无需 sudo |
| `bash oslab.sh quick` | 六题及四项联调，调度每组一轮，混合负载 2 秒 |
| `bash oslab.sh full` | 正式验收，调度每组五轮，混合负载 10 秒，内存申请 512 MiB |
| `bash oslab.sh joint` | 只做四项联合实验，重新构建依赖 |
| `bash tests/guards.sh` | 完成构建后单独检查异常输入、并发运行和已有设备保护 |

运行结果按日期、模式和随机后缀分目录保存在 results/。浏览器打开该轮 index.html 查看汇总，scheduler/report.html 查看调度图表。快速和完整模式可用 `python3 verify_results.py 结果目录` 复核，保留原有目录名以识别轮次。脚本按需调用 sudo，若已存在同名模块、盘或调度器，请先确认占用方，避免直接卸载。不要并行运行旧版入口和六题入口。

## 构建与协作

仅支持本次验证过的 x86-64 Ubuntu 环境，建议至少两个可用 vCPU 和 2 GiB 空闲内存。确认 bpftool 可用、内核提供 BTF 和 sched_ext，加载模块须符合虚拟机签名策略。生成文件与运行内核相关，跨虚拟机请重新构建。

```bash
sudo apt install build-essential clang libbpf-dev libelf-dev zlib1g-dev linux-headers-$(uname -r) python3
bpftool version
make clean && make
```

- 合作者的内存统计、字符设备管道和 SFS 分别位于 task1、task3、task5。v1.2.0 保存导入时的源码，不包含对方预编译文件和旧日志。
- task2、task4、task6 延续我方实现。task2 与 v1.1.0 保持一致。os246.sh 保留三题旧入口，六题使用 oslab.sh。
- v1.3.0 为独立模块构建基线，v2.0.0 为六题发布版。用 `git clone OS-v2.0.0.bundle os-v2` 恢复离线仓库。evidence/ 为旧版三题历史数据，六题实测见独立的 v2-evidence.zip。
- 实测版本、限制、代码分工和复现步骤见 [六题实现与验收](六题实现与验收.md)。[原三题说明](技术方案与实现说明.md) 仅记录 v1 阶段。

## 第 1、3、5 题

1. 第 1 题输出五阶段 RSS、缺页变化、连续采样和 Slab 双路径校验，见 memory.csv 与 task1.log。交换区从 /proc/meminfo 获取。
2. 第 3 题 reader 的数据走标准输出，诊断走标准错误。两个 kpipe 设备分别承载往返方向。脚本验证空读、满写、回绕内容和原生 pipe 对照。
3. 第 5 题手动演示可执行 `task5/sfs format demo.img`，再用 `echo hello | task5/sfs write demo.img hello` 和 `task5/sfs cat demo.img hello`。镜像必须为新路径。设备模式只接受 /dev/osram0，使用前 16 MiB。推荐使用 joint 模式自动创建、验证和释放。

## 第 2 题

```bash
sudo python3 task2/run.py --rounds 5 --seconds 10 --out trial
python3 task2/report.py trial
cat trial/median.csv
cat trial/mixed-1-adaptive.log
cat /sys/kernel/sched_ext/state
```

用浏览器打开 trial/report.html。每个 JSON 包含各进程耗时、CPU 占比、上下文切换、校验值及排序后的唤醒延迟，单位为 ns。log 给出三档预算的分配次数、略过的样本、有效样本和存储错误。summary.csv 保存每轮结果，median.csv 保存中位数。固定工作量场景不使用 seconds 参数。混合场景每组持续 seconds 秒。测试期间避免同时编译、运行其他基准或让虚拟机休眠。

## 第 4 题

```bash
sudo bash task4/test.sh
```

脚本依次加载无锁、自旋锁和互斥锁三种模式并卸载。现场手动观察可在一个终端执行以下命令，另一个终端运行 `sudo dmesg -w | grep --line-buffered oslocks`。完成后按 Ctrl+C 退出日志跟踪。

```bash
sudo insmod task4/oslocks.ko mode=2 threads=4
for i in {1..8}; do sudo ps -eLo pid,stat,wchan:32,comm | grep oslock; sleep 0.5; done
sudo rmmod oslocks
```

## 第 6 题

```bash
sudo bash task6/test.sh
```

测试只接受本次新建的 /dev/osram0，会写入随机数据，验证读回后卸载。按 1 MiB 分块生成并重建随机内容，需要 320 MiB 内核内存和少量用户态缓冲。请勿在队友使用设备时执行。若要联调第 5 题，独立测试结束后单独执行以下命令。

```bash
sudo insmod task6/osram.ko
sudo udevadm settle
lsblk /dev/osram0
# 新盘上可使用 sudo task5/sfs format /dev/osram0 及其他 SFS 命令，结束前导出所需数据
sudo rmmod osram
```

卸载会丢失盘中所有内容。第 5 题使用普通镜像时无需加载模块。
