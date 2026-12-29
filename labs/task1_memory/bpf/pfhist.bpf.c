/* SPDX-License-Identifier: GPL-2.0 */
/*
 * pfhist.bpf.c - 缺页处理延迟直方图 (课程设计 题目1 扩展)
 *
 * ================= 为什么需要它 =================
 *   memstat 统计的是 "缺页次数" (pgfault), 但次数不反映代价:
 *   一次主缺页(要读磁盘)可能耗时毫秒级, 而次缺页(页已在内存)只需几百纳秒,
 *   两者相差 4~6 个数量级。只看次数无法判断缺页是否成为性能瓶颈。
 *
 *   本程序用 fentry/fexit 挂在内核缺页处理入口 handle_mm_fault() 上,
 *   测量每一次缺页处理的耗时, 按 log2 分桶做直方图, 并区分主/次缺页。
 *
 *   参照: 2022 一等奖 Eunomia 的 funclatency (函数延迟直方图)。
 *
 * ================= 挂载点选择 =================
 *   用 fentry/fexit 而不是 kprobe/kretprobe:
 *     - fentry 是 BTF 驱动的 trampoline, 无需内核栈上保存寄存器, 开销更低
 *     - 参数类型由 BTF 保证, 不必手工猜测寄存器布局
 *   要求内核开启 CONFIG_DEBUG_INFO_BTF (发行版内核默认开启)。
 *
 *   挂 handle_mm_fault 而不是 tracepoint exceptions:page_fault_user:
 *     - tracepoint 只在进入时触发, 测不到处理耗时
 *     - handle_mm_fault 是所有缺页路径的汇聚点 (匿名页/文件页/COW 都经过它)
 *
 * ================= 数据结构 =================
 *   start_map  : tid -> 进入时的时间戳 (fentry 写, fexit 读并删)
 *   hist_map   : log2 桶 -> 次数 (PERCPU_ARRAY, 避免自旋锁争用)
 *   stat_map   : 全局聚合 (总次数/总耗时/最大耗时/主缺页次数)
 *
 * ================= 为什么用 PERCPU_ARRAY 存直方图 =================
 *   缺页是高频事件(每秒可达数十万次), 多个 CPU 同时更新同一个 map 元素
 *   会争用 map 自身的自旋锁。PERCPU_ARRAY 让每个 CPU 写自己的副本,
 *   用户态读取时把所有 CPU 的值相加 —— 开销极低。
 */

#include "vmlinux.h"
#include <bpf/bpf_helpers.h>
#include <bpf/bpf_tracing.h>

char LICENSE[] SEC("license") = "GPL";

/*
 * 直方图桶数。
 *   桶 i 表示耗时落在 [2^i, 2^(i+1)) 纳秒。
 *   64 个桶覆盖 1ns ~ 2^64ns, 足够。
 */
#define MAX_BUCKETS 64

/* 主缺页与次缺页分开统计, 各占一半桶位 */
#define HIST_SETS   2
#define SET_MINOR   0
#define SET_MAJOR   1

struct pf_stat {
	__u64 count;			/* 总缺页次数 */
	__u64 total_ns;			/* 累计耗时 */
	__u64 max_ns;			/* 单次最大耗时 */
	__u64 major_count;		/* 主缺页次数 */
	__u64 major_total_ns;		/* 主缺页累计耗时 */
	__u64 error_count;		/* 处理失败的次数 (OOM/SIGBUS) */
	__u64 retries;
	__u64 dropped;			/* 因 start_map 查不到而丢弃的样本 */
};

/* tid -> fentry 记录的时间戳 */
struct {
	__uint(type, BPF_MAP_TYPE_HASH);
	__uint(max_entries, 16384);
	__type(key, __u32);
	__type(value, __u64);
} start_map SEC(".maps");

/* 直方图: 下标 = set * MAX_BUCKETS + bucket */
struct {
	__uint(type, BPF_MAP_TYPE_PERCPU_ARRAY);
	__uint(max_entries, HIST_SETS * MAX_BUCKETS);
	__type(key, __u32);
	__type(value, __u64);
} hist_map SEC(".maps");

/* 全局聚合统计 */
struct {
	__uint(type, BPF_MAP_TYPE_PERCPU_ARRAY);
	__uint(max_entries, 1);
	__type(key, __u32);
	__type(value, struct pf_stat);
} stat_map SEC(".maps");

/*
 * 只跟踪目标进程 (由用户态写入)。
 *   0  = 不过滤, 统计所有进程 (缺页量极大, 仅用于短时观察)
 *   >0 = 只统计该 pid
 * 用户态在加载后通过 skeleton 的 rodata 传入, BPF 侧只读。
 */
const volatile __u32 target_pid = 0;

/*
 * 计算 log2 桶号。
 *
 * 不用 bpf_log2l() 的原因: 它在部分 libbpf 版本里未导出为 helper,
 * 这里手写一个循环, 编译器会展开成常数次比较, 开销可接受。
 * 64 次迭代的上界保证不会死循环 (verifier 要求有明确上界)。
 */
static __always_inline __u32 log2_bucket(__u64 ns)
{
	__u32 b = 0;
	__u64 v = ns;

	for (int i = 0; i < 63; i++) {
		if (v <= 1)
			break;
		v >>= 1;
		b++;
	}
	return b < MAX_BUCKETS ? b : MAX_BUCKETS - 1;
}

/* 判断返回值是否表示处理失败 */
static __always_inline int is_error(__u32 ret)
{
	return ret & (VM_FAULT_OOM | VM_FAULT_SIGBUS | VM_FAULT_HWPOISON |
		      VM_FAULT_HWPOISON_LARGE | VM_FAULT_SIGSEGV);
}

/*
 * handle_mm_fault() 的签名 (include/linux/mm.h):
 *   vm_fault_t handle_mm_fault(struct vm_area_struct *vma,
 *                              unsigned long address,
 *                              unsigned int flags,
 *                              struct pt_regs *regs);
 *
 * 返回值 vm_fault_t 是位掩码, VM_FAULT_MAJOR 表示这次缺页需要读磁盘。
 */
SEC("fentry/handle_mm_fault")
int BPF_PROG(pf_enter, struct vm_area_struct *vma, unsigned long address,
	     unsigned int flags, struct pt_regs *regs)
{
	__u32 pid = bpf_get_current_pid_tgid() >> 32;
	__u32 tid = (__u32)bpf_get_current_pid_tgid();
	__u64 ts;

	if (target_pid && pid != target_pid)
		return 0;

	ts = bpf_ktime_get_ns();
	bpf_map_update_elem(&start_map, &tid, &ts, BPF_ANY);
	return 0;
}

SEC("fexit/handle_mm_fault")
int BPF_PROG(pf_exit, struct vm_area_struct *vma, unsigned long address,
	     unsigned int flags, struct pt_regs *regs, __u32 ret)
{
	__u32 pid = bpf_get_current_pid_tgid() >> 32;
	__u32 tid = (__u32)bpf_get_current_pid_tgid();
	__u64 *start_ts, now, delta;
	__u32 zero = 0, idx;
	struct pf_stat *st;
	__u64 *cnt;
	int major;

	if (target_pid && pid != target_pid)
		return 0;

	start_ts = bpf_map_lookup_elem(&start_map, &tid);
	if (!start_ts) {
		/*
		 * 查不到时间戳: fentry 被丢弃, 或 start_map 满了。
		 * 计入 dropped 让用户态能发现统计不完整。
		 */
		st = bpf_map_lookup_elem(&stat_map, &zero);
		if (st)
			__sync_fetch_and_add(&st->dropped, 1);
		return 0;
	}

	now = bpf_ktime_get_ns();
	delta = now - *start_ts;
	bpf_map_delete_elem(&start_map, &tid);

	st = bpf_map_lookup_elem(&stat_map, &zero);
	if (!st)
		return 0;
	if (is_error(ret)) {
		__sync_fetch_and_add(&st->error_count, 1);
		return 0;
	}
	if (ret & VM_FAULT_RETRY) {
		__sync_fetch_and_add(&st->retries, 1);
		return 0;
	}

	/* 返回值里的 VM_FAULT_MAJOR 表示主缺页 (需要读磁盘/交换区) */
	major = (ret & VM_FAULT_MAJOR) ? 1 : 0;

	/* 直方图: 按 (是否主缺页, log2 桶) 定位 */
	idx = (__u32)(major ? SET_MAJOR : SET_MINOR) * MAX_BUCKETS +
	      log2_bucket(delta);
	cnt = bpf_map_lookup_elem(&hist_map, &idx);
	if (cnt)
		__sync_fetch_and_add(cnt, 1);

	/* 有效样本 */
	__sync_fetch_and_add(&st->count, 1);
	__sync_fetch_and_add(&st->total_ns, delta);
	if (major) {
		__sync_fetch_and_add(&st->major_count, 1);
		__sync_fetch_and_add(&st->major_total_ns, delta);
	}


	/* 最大值更新: 先读后比较, 竞态下可能丢掉个别峰值, 对统计无实质影响 */
	if (delta > st->max_ns)
		st->max_ns = delta;

	return 0;
}
