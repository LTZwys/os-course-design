/*
 * memtest.c - 内存申请/访问/释放 测试程序 (课程设计 题目1)
 *
 * 分阶段改变内存占用, 并在每个阶段调用 memstat 记录系统内存状态:
 *
 *   阶段 0  基线           : 不做任何分配
 *   阶段 1  申请未访问     : malloc(MB) 但一个字节都不碰
 *                             -> 观察: MemFree 基本不变 (延迟分配)
 *   阶段 2  写访问(逐页)   : 每页写入 1 字节, 触发缺页异常
 *                             -> 观察: MemFree 下降, pgfault 大量增加
 *   阶段 3  读访问         : 逐页读取 (页已在内存, 不应再产生缺页)
 *   阶段 4  释放           : free()
 *                             -> 观察: MemFree 回升, 但 pgfault 不回退(累计值)
 *
 * 用法:
 *   ./memtest [-m 申请大小MB] [-p memstat路径] [-c 输出CSV]
 *
 * 编译: gcc -O2 -Wall -o memtest memtest.c
 */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/wait.h>
#include <sys/resource.h>
#include <time.h>

static size_t g_size_mb = 512;
static const char *g_memstat = "./memstat";
static int g_csv = 0;

static double now_sec(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ts.tv_sec + ts.tv_nsec / 1e9;
}

/* 调用 memstat 采样一次 */
static void sample(const char *tag)
{
	pid_t pid = fork();
	int status;

	if (pid == 0) {
		char *argv[8];
		int n = 0;

		argv[n++] = (char *)g_memstat;
		argv[n++] = "-t";
		argv[n++] = (char *)tag;
		if (g_csv)
			argv[n++] = "-c";
		argv[n] = NULL;
		execv(g_memstat, argv);
		/* execv 失败 */
		perror("execv memstat");
		_exit(127);
	} else if (pid > 0) {
		if (waitpid(pid, &status, 0) != pid || !WIFEXITED(status) || WEXITSTATUS(status)) exit(1);
	} else {
		perror("fork"); exit(1);
	}
}

/* 本进程状态: 虚拟地址空间、常驻内存和缺页次数 */
struct proc_stat {
	long size_kb;
	long rss_kb;
	long minflt;
	long majflt;
};

static void read_proc_stat(struct proc_stat *s)
{
	FILE *fp;
	char line[256];
	struct rusage ru;

	s->size_kb = s->rss_kb = -1;
	s->minflt = s->majflt = 0;

	fp = fopen("/proc/self/status", "r");
	if (fp) {
		while (fgets(line, sizeof(line), fp)) {
			if (strncmp(line, "VmSize:", 7) == 0)
				s->size_kb = atol(line + 7);
			else if (strncmp(line, "VmRSS:", 6) == 0)
				s->rss_kb = atol(line + 6);
		}
		fclose(fp);
	}
	if (s->size_kb < 0 || s->rss_kb < 0) {
		fprintf(stderr, "无法读取 /proc/self/status 中的 VmSize 或 VmRSS\n");
		exit(EXIT_FAILURE);
	}
	if (getrusage(RUSAGE_SELF, &ru) != 0) {
		perror("getrusage");
		exit(EXIT_FAILURE);
	}
	s->minflt = ru.ru_minflt;
	s->majflt = ru.ru_majflt;
}

static void report(const char *tag, struct proc_stat *base)
{
	struct proc_stat cur;
	double t = now_sec();

	read_proc_stat(&cur);
	printf(">>> [%s] t=%.2fs  VmSize=%ld kB  VmRSS=%ld kB (%+ld kB)  "
	       "本进程 minflt=%ld (+%ld) majflt=%ld (+%ld)\n",
	       tag, t, cur.size_kb, cur.rss_kb, cur.rss_kb - base->rss_kb,
	       cur.minflt, cur.minflt - base->minflt,
	       cur.majflt, cur.majflt - base->majflt);
	sample(tag);
}

static void usage(const char *p)
{
	printf("用法: %s [-m MB] [-p memstat路径] [-c]\n"
	       "  -m MB   申请内存大小, 默认 512\n"
	       "  -p PATH memstat 可执行文件路径, 默认 ./memstat\n"
	       "  -c      memstat 以 CSV 模式输出\n", p);
}

int main(int argc, char **argv)
{
	int opt;
	size_t size;
	char *buf;
	struct proc_stat base;
	long page_size = sysconf(_SC_PAGESIZE);
	size_t npages;
	volatile unsigned char sink = 0;

	while ((opt = getopt(argc, argv, "m:p:ch")) != -1) {
		switch (opt) {
		case 'm': g_size_mb = (size_t)atol(optarg); break;
		case 'p': g_memstat = optarg; break;
		case 'c': g_csv = 1; break;
		case 'h': usage(argv[0]); return 0;
		default:  usage(argv[0]); return 1;
		}
	}

	size = g_size_mb * 1024UL * 1024UL;
	npages = size / (size_t)page_size;

	printf("### memtest 启动: 申请 %zu MB (%zu 页, 页大小 %ld B), PID=%d\n",
	       g_size_mb, npages, page_size, getpid());
	printf("### 提示: 可在另一个终端执行 'watch -n1 ./memstat' 实时观察\n\n");

	read_proc_stat(&base);

	/* ---------- 阶段 0: 基线 ---------- */
	printf("========== 阶段 0: 基线 (未申请任何内存) ==========\n");
	report("0-基线", &base);

	/* ---------- 阶段 1: 申请但不访问 ---------- */
	printf("========== 阶段 1: malloc(%zu MB) 但不访问 ==========\n", g_size_mb);
	buf = (char *)malloc(size);
	if (!buf) {
		fprintf(stderr, "malloc %zu MB 失败\n", g_size_mb);
		return 1;
	}
	printf("    malloc 返回 %p, 未触碰任何字节\n", (void *)buf);
	report("1-申请未访问", &base);

	/* ---------- 阶段 2: 逐页写访问 ---------- */
	printf("========== 阶段 2: 逐页写访问 (每页 1 字节) ==========\n");
	printf("    预计触发约 %zu 次缺页异常\n", npages);
	for (size_t i = 0; i < npages; i++)
		buf[i * (size_t)page_size] = (char)(i & 0xff);
	printf("    写访问完成\n");
	report("2-写访问后", &base);

	/* ---------- 阶段 3: 逐页读访问 ---------- */
	printf("========== 阶段 3: 逐页读访问 ==========\n");
	for (size_t i = 0; i < npages; i++)
		sink ^= (unsigned char)buf[i * (size_t)page_size];
	printf("    读访问完成 (校验和 %u), 页已在内存, 不应再产生缺页\n", sink);
	report("3-读访问后", &base);

	/* ---------- 阶段 4: 释放 ---------- */
	printf("========== 阶段 4: free() 释放 ==========\n");
	free(buf);
	buf = NULL;
	printf("    free 完成\n");
	report("4-释放后", &base);

	printf("\n### 实验结束。请对比各阶段 MemFree / pgfault / VmRSS 的变化。\n");
	printf("### 预期结论:\n");
	printf("###   1. 只申请不访问: MemFree 几乎不变 (虚拟内存已分配, 物理页未分配)\n");
	printf("###   2. 写访问后    : MemFree 下降约 %zu MB, pgfault 增加约 %zu 次\n",
	       g_size_mb, npages);
	printf("###   3. 读访问后    : pgfault 基本不再增加 (页已在物理内存)\n");
	printf("###   4. 释放后      : MemFree 回升; pgfault 是累计值, 不会回退\n");
	return 0;
}
