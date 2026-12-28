# Ubuntu 26.04 操作系统课程设计

第 2、4、6 题各自独立。请在 x86-64 Ubuntu 虚拟机内操作。先保存快照，使用与运行内核匹配的头文件。源码目录可复制，生成的内核模块和 BTF 头文件只用于当前内核。

## 编译

```bash
cd ~/os246
sudo apt install build-essential clang libbpf-dev libelf-dev zlib1g-dev linux-headers-$(uname -r)
uname -r
bpftool version
cat /sys/kernel/sched_ext/state
make clean && make
```

若系统已有独立 bpftool 则无需额外安装 linux-tools。检查 CONFIG_SCHED_CLASS_EXT=y 和 CONFIG_DEBUG_INFO_BTF=y。若虚拟机强制模块签名，按本机 MOK 流程为两个模块签名。请勿让测试脚本覆盖已有结果目录。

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
# 由第 5 题初始化并使用此空盘，完成后关闭文件及挂载，按需导出数据
sudo rmmod osram
```

卸载会丢失盘中所有内容。第 5 题使用普通镜像时无需加载模块。
