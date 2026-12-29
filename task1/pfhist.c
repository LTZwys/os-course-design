/*
 * pfhist.c - 缺页处理延迟直方图 用户态加载器 (课程设计 题目1 扩展)
 *
 * ================= 作用 =================
 *   1. 加载 pfhist.bpf.o (fentry/fexit 挂 handle_mm_fault)
 *   2. 采样若干秒后读取 per-CPU 直方图, 汇总成百分位与 ASCII 直方图
 *   3. 支持 -p PID 只盯一个进程, 与 memtest 配合观察缺页代价
 *
 * ================= 典型用法 =================
 *   # 盯住 memtest 的缺页
 *   ./memtest -m 512 -p ./memstat &
 *   sudo ./pfhist -p $(pgrep memtest) -d 10
 *
 *   # 全系统缺页 (量很大, 采样时间要短)
 *   sudo ./pfhist -d 3
 *
 * ================= 编译 =================
 *   见 Makefile (需要 clang / bpftool / libbpf)
 */

#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <signal.h>
#include <unistd.h>
#include <errno.h>
#include <limits.h>
#include <math.h>
#include <time.h>
#include <sys/resource.h>
#include <bpf/bpf.h>
#include <bpf/libbpf.h>

#include "pfhist.bpf.skel.h"

/*
 * 用户态补齐内核类型: skeleton 头文件用的是内核侧的 u32/u64 命名,
 * 而用户态 <linux/types.h> 只提供 __u32/__u64。
 */
typedef unsigned char  u8;
typedef unsigned short u16;
typedef unsigned int   u32;
typedef unsigned long long u64;

/*
 * BPF 侧的 struct pf_stat 在 pfhist.bpf.c 里定义, 用户态看不到。
 * 这里给出镜像定义 —— 字段顺序与类型必须完全一致, 否则读取 map 时错位。
 * (skeleton 头文件不导出 BPF 源码里的结构体定义)
 */
struct pf_stat {
	u64 count;
	u64 total_ns;
	u64 max_ns;
	u64 major_count;
	u64 major_total_ns;
	u64 error_count;
	u64 retries;
	u64 dropped;
};

#define MAX_BUCKETS 64
#define HIST_SETS   2
#define SET_MINOR   0
#define SET_MAJOR   1

static volatile sig_atomic_t stop;
static int verbose;

static void on_sig(int sig)
{
	(void)sig;
	stop = 1;
}

static void usage(const char *p)
{
	printf("用法: %s [选项]\n"
	       "  -p PID     只统计该进程 (默认统计全部进程)\n"
	       "  -d SEC     采样时长秒 (默认 5)\n"
	       "  -i MS      采样间隔毫秒, 周期打印中间结果 (默认 0 = 只打最终)\n"
	       "  -v         打印 libbpf 调试信息\n"
	       "  -h         帮助\n"
	       "\n"
	       "示例:\n"
	       "  sudo %s -d 3                    全系统缺页 3 秒\n"
	       "  sudo %s -p 12345 -d 10          只看 PID 12345 的缺页\n",
	       p, p, p);
}

static double now_sec(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ts.tv_sec + ts.tv_nsec / 1e9;
}

/* 读取 per-CPU 直方图, 把所有 CPU 的值累加到 out[] */
static int read_hist(int hist_fd, __u64 *out, int n)
{
	int ncpus = libbpf_num_possible_cpus();
	__u64 *percpu;
	int i, c;

	if (ncpus <= 0)
		return -1;

	percpu = calloc((size_t)ncpus, sizeof(__u64));
	if (!percpu)
		return -1;

	memset(out, 0, (size_t)n * sizeof(__u64));

	for (i = 0; i < n; i++) {
		__u32 key = (__u32)i;

		if (bpf_map_lookup_elem(hist_fd, &key, percpu) != 0) {
			free(percpu);
			return -1;
		}
		for (c = 0; c < ncpus; c++)
			out[i] += percpu[c];
	}

	free(percpu);
	return 0;
}

/* 读取 per-CPU 聚合统计 */
static int read_stat(int stat_fd, struct pf_stat *total)
{
	int ncpus = libbpf_num_possible_cpus();
	struct pf_stat *percpu;
	__u32 key = 0;
	int c;

	if (ncpus <= 0)
		return -1;

	percpu = calloc((size_t)ncpus, sizeof(*percpu));
	if (!percpu)
		return -1;

	memset(total, 0, sizeof(*total));

	if (bpf_map_lookup_elem(stat_fd, &key, percpu) != 0) {
		free(percpu);
		return -1;
	}

	for (c = 0; c < ncpus; c++) {
		total->count          += percpu[c].count;
		total->total_ns       += percpu[c].total_ns;
		total->major_count    += percpu[c].major_count;
		total->major_total_ns += percpu[c].major_total_ns;
		total->error_count    += percpu[c].error_count;
		total->retries += percpu[c].retries;
		total->dropped        += percpu[c].dropped;
		if (percpu[c].max_ns > total->max_ns)
			total->max_ns = percpu[c].max_ns;
	}

	free(percpu);
	return 0;
}

/* Nearest rank, without rounding down small samples. */
static int percentile(const __u64 *h, int n, __u64 total, unsigned p)
{
	__u64 rank = total / 100 * p + (total % 100 * p + 99) / 100;
	__u64 acc = 0;

	for (int i = 0; i < n; i++) {
		acc += h[i];
		if (total && acc >= rank)
			return i;
	}
	return -1;
}

static void interval(int i)
{
	if (i == 63)
		printf("[%llu, 2^64) ns", 1ULL << 63);
	else if (i >= 0)
		printf("[%llu, %llu) ns", i ? 1ULL << i : 0, 1ULL << (i + 1));
}

/* 打印一个 ASCII 直方图 */
static void print_hist(const __u64 *h, int nbuckets, __u64 total, const char *title)
{
	__u64 maxcnt = 0;
	int i;

	printf("\n-- %s --\n", title);
	if (!total) {
		printf("  (无样本)\n");
		return;
	}

	for (i = 0; i < nbuckets; i++)
		if (h[i] > maxcnt)
			maxcnt = h[i];

	printf("  %-18s %10s %7s\n", "延迟区间", "次数", "占比");

	for (i = 0; i < nbuckets; i++) {
		int bar;

		if (!h[i])
			continue;


		/* 条形长度按最大值归一化到 40 列 */
		bar = maxcnt ? (int)(h[i] * 40 / maxcnt) : 0;
		if (bar == 0)
			bar = 1;

		interval(i);
		printf(" %10llu %6.2f%%  ",
		       (unsigned long long)h[i],
		       100.0 * (double)h[i] / (double)total);

		for (int k = 0; k < bar; k++)
			putchar('#');
		putchar('\n');
	}
}

static void print_report(__u64 *hist, struct pf_stat *st, double elapsed,
			 const char *tag)
{
	__u64 minor_hist[MAX_BUCKETS], major_hist[MAX_BUCKETS];
	__u64 minor_total = 0, major_total = 0;
	int i;

	memcpy(minor_hist, hist + SET_MINOR * MAX_BUCKETS, sizeof(minor_hist));
	memcpy(major_hist, hist + SET_MAJOR * MAX_BUCKETS, sizeof(major_hist));

	for (i = 0; i < MAX_BUCKETS; i++) {
		minor_total += minor_hist[i];
		major_total += major_hist[i];
	}

	printf("\n==================== 缺页延迟直方图 [%s] ====================\n", tag);
	printf("采样时长    : %.2f 秒\n", elapsed);
	printf("有效调用数    : %llu 次 (%.0f 次/秒)\n",
	       (unsigned long long)st->count,
	       elapsed > 0 ? (double)st->count / elapsed : 0.0);
	printf("  主缺页    : %llu 次 (%.2f%%)  设置 MAJOR 标志\n",
	       (unsigned long long)st->major_count,
	       st->count ? 100.0 * (double)st->major_count / (double)st->count : 0.0);
	printf("  次缺页    : %llu 次 (%.2f%%)  未设置 MAJOR 标志\n",
	       (unsigned long long)(st->count - st->major_count),
	       st->count ? 100.0 * (double)(st->count - st->major_count) / (double)st->count : 0.0);
	printf("重试次数    : %llu\n", (unsigned long long)st->retries);
	if (st->error_count)
		printf("  处理失败  : %llu 次 (OOM/SIGBUS 等)\n",
		       (unsigned long long)st->error_count);
	if (st->dropped)
		printf("  丢弃样本  : %llu 次 (fentry 未记录到, 统计不完整!)\n",
		       (unsigned long long)st->dropped);

	if (!st->count) {
		printf("\n没有采到缺页样本。若指定了 -p, 请确认该 PID 存在且正在分配内存。\n");
		return;
	}

	printf("\n耗时统计    :\n");
	printf("  平均      : %10.3f us\n",
	       (double)st->total_ns / (double)st->count / 1000.0);
	printf("  最大      : %10.3f us\n", (double)st->max_ns / 1000.0);
	if (st->major_count)
		printf("  主缺页平均: %10.3f us  (标记为 MAJOR)\n",
		       (double)st->major_total_ns / (double)st->major_count / 1000.0);
	if (st->count > st->major_count)
		printf("  次缺页平均: %10.3f us\n",
		       (double)(st->total_ns - st->major_total_ns) /
		       (double)(st->count - st->major_count) / 1000.0);

	/* 百分位用次缺页的直方图算 (主缺页量通常极小, 混在一起会被淹没) */
	if (minor_total) {
		const unsigned ranks[] = {50, 90, 99};
		for (int j = 0; j < 3; j++) {
			printf("次缺页 P%u ", ranks[j]);
			interval(percentile(minor_hist, MAX_BUCKETS, minor_total, ranks[j]));
			putchar('\n');
		}
	}

	print_hist(minor_hist, MAX_BUCKETS, minor_total, "次缺页延迟分布");
	print_hist(major_hist, MAX_BUCKETS, major_total, "主缺页延迟分布");

	printf("以上为 handle_mm_fault 单次调用耗时，重试和错误单列。\n");
}

int main(int argc, char **argv)
{
	struct pfhist_bpf *skel = NULL;
	struct bpf_link *link_entry = NULL, *link_exit = NULL;
	__u64 hist[HIST_SETS * MAX_BUCKETS];
	struct pf_stat st;
	pid_t target = 0;
	double duration = 5.0, t0, t1;
	long interval_ms = 0;
	int hist_fd, stat_fd, opt, err = 0;
	struct sigaction sa;

	while ((opt = getopt(argc, argv, "p:d:i:vh")) != -1) {
		switch (opt) {
		case 'p': {
			char *end;
			long pid = strtol(optarg, &end, 10);
			if (*end || pid <= 0 || pid > INT_MAX) return 2;
			target = (pid_t)pid;
			break;
		}
		case 'd': duration = atof(optarg); break;
		case 'i': interval_ms = atol(optarg); break;
		case 'v': verbose = 1; break;
		case 'h': usage(argv[0]); return 0;
		default:  usage(argv[0]); return 1;
		}
	}

	if (!isfinite(duration) || duration <= 0 || interval_ms < 0) {
		fprintf(stderr, "-d 必须大于 0\n");
		return 1;
	}

	memset(&sa, 0, sizeof(sa));
	sa.sa_handler = on_sig;
	sigaction(SIGINT, &sa, NULL);
	sigaction(SIGTERM, &sa, NULL);

	if (verbose)
		fprintf(stderr, "libbpf diagnostics enabled\n");	/* 保留默认输出便于排错 */

	skel = pfhist_bpf__open();
	if (!skel) {
		fprintf(stderr, "打开 skeleton 失败 (vmlinux.h / 编译产物是否齐全?)\n");
		return 1;
	}

	/* 通过 rodata 传入目标 PID, BPF 侧只读, verifier 可以做常量折叠优化 */
	skel->rodata->target_pid = (__u32)target;

	err = pfhist_bpf__load(skel);
	if (err) {
		fprintf(stderr, "加载 BPF 失败: %d\n", err);
		fprintf(stderr, "可能原因: 内核未开 CONFIG_DEBUG_INFO_BTF, 或 handle_mm_fault 不可 fentry\n");
		fprintf(stderr, "排查: cat /sys/kernel/btf/vmlinux 是否存在; "
			"sudo bpftool btf dump file /sys/kernel/btf/vmlinux | grep handle_mm_fault\n");
		pfhist_bpf__destroy(skel);
		return 1;
	}

	link_entry = bpf_program__attach(skel->progs.pf_enter);
	if (!link_entry) {
		fprintf(stderr, "挂载 fentry/handle_mm_fault 失败: %s\n", strerror(errno));
		pfhist_bpf__destroy(skel);
		return 1;
	}

	link_exit = bpf_program__attach(skel->progs.pf_exit);
	if (!link_exit) {
		fprintf(stderr, "挂载 fexit/handle_mm_fault 失败: %s\n", strerror(errno));
		bpf_link__destroy(link_entry);
		pfhist_bpf__destroy(skel);
		return 1;
	}

	hist_fd = bpf_map__fd(skel->maps.hist_map);
	stat_fd = bpf_map__fd(skel->maps.stat_map);

	printf("已挂载 handle_mm_fault (fentry+fexit)\n");
	printf("跟踪目标: %s\n", target ? "指定 PID" : "全部进程");
	if (target)
		printf("  PID   = %d\n", (int)target);
	printf("采样时长: %.1f 秒\n", duration);
	printf("按 Ctrl-C 可提前结束并输出当前统计\n");
	t0 = now_sec();
	puts("PFHIST_READY");
	fflush(stdout);

	/* 周期性打印中间结果 */
	if (interval_ms > 0) {
		double remaining;

		while (!stop && (remaining = duration - (now_sec() - t0)) > 0) {
			double wait = interval_ms / 1000.0;
			if (wait > remaining) wait = remaining;
			if (wait > 3600) wait = 3600;
			usleep((useconds_t)(wait * 1e6));

			if (read_stat(stat_fd, &st) == 0 && st.count) {
				printf("  [%.1fs] 已捕获 %llu 次缺页, 平均 %.3f us\n",
				       now_sec() - t0,
				       (unsigned long long)st.count,
				       (double)st.total_ns / (double)st.count / 1000.0);
				fflush(stdout);
			}
		}
	} else {
		while (!stop && (now_sec() - t0) < duration)
			usleep(100000);	/* 100ms 轮询, 避免空转占满 CPU */
	}

	bpf_link__destroy(link_exit);
	link_exit = NULL;
	bpf_link__destroy(link_entry);
	link_entry = NULL;
	t1 = now_sec();

	if (read_hist(hist_fd, hist, HIST_SETS * MAX_BUCKETS) != 0) {
		fprintf(stderr, "读取直方图失败\n");
		err = 1;
		goto out;
	}
	if (read_stat(stat_fd, &st) != 0) {
		fprintf(stderr, "读取统计失败\n");
		err = 1;
		goto out;
	}

	__u64 totals[2] = {};
	for (int i = 0; i < HIST_SETS * MAX_BUCKETS; i++)
		totals[i / MAX_BUCKETS] += hist[i];
	if (totals[1] != st.major_count || totals[0] + totals[1] != st.count || st.dropped) {
		fprintf(stderr, "incomplete histogram or dropped samples\n");
		err = 1;
	}
	printf("PFHIST_COUNTS %llu %llu %llu %llu\n", totals[0], totals[1], st.count, st.dropped);
	print_report(hist, &st, t1 - t0, stop ? "提前结束" : "采样完成");

out:
	bpf_link__destroy(link_exit);
	bpf_link__destroy(link_entry);
	pfhist_bpf__destroy(skel);
	return err;
}
