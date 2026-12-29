/*
 * procstat.c - 进程内存归因 Top-N (课程设计 题目1 扩展)
 *
 * ================= 为什么需要它 =================
 *   memstat 回答的是 "系统用了多少内存", 但排查内存问题时真正需要的是
 *   "谁在用"。/proc/meminfo 的 MemFree/AnonPages 是全系统聚合值,
 *   无法定位到具体进程。本程序补上这一层: 扫 /proc/<pid>/status,
 *   按 VmRSS 降序输出 Top-N。
 *
 *   参照: oscomp proj19 "实时统计进程内存使用及检测内存泄漏"。
 *
 * ================= 数据来源 =================
 *   /proc/<pid>/status  -> VmRSS / VmSwap / VmSize / Threads / Uid
 *   /proc/<pid>/comm    -> 进程名 (status 里也有 Name, 但 comm 更短)
 *
 *   为什么读 status 而不是 statm:
 *     statm 只有裸数字, 且字段含义随版本变化; status 是带标签的键值对,
 *     字段名稳定, 缺字段时只是少一行, 不会错位。
 *
 * ================= 字段含义 =================
 *   VmSize  虚拟地址空间大小 (含未分配物理页的部分, 不可用于判断占用)
 *   VmRSS   驻留物理内存 (Resident Set Size) —— 判断占用的主要依据
 *   VmSwap  被换出到 swap 的内存
 *   RssAnon 匿名页 (堆/栈/私有映射, 有交换空间时可换出)
 *   RssFile 文件页 (页缓存, 可回收)
 *   RssShmem 共享内存页
 *
 *   注意: RssAnon + RssFile + RssShmem ≈ VmRSS, 但内核版本不同可能缺项。
 *
 * ================= 用法 =================
 *   ./procstat              默认 Top 10
 *   ./procstat -n 20        Top 20
 *   ./procstat -s swap      按 VmSwap 排序 (找被换出的进程)
 *   ./procstat -c           CSV 输出
 *   ./procstat -k           只看内核线程 (RssAnon == 0 且 VmSize 极小)
 *   ./procstat -a           显示全部进程 (不限 Top-N)
 *
 * 编译: gcc -O2 -Wall -o procstat procstat.c
 */

#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <dirent.h>
#include <ctype.h>
#include <unistd.h>
#include <sys/types.h>

#define STATUS_PATH_FMT "/proc/%d/status"
#define COMM_PATH_FMT   "/proc/%d/comm"

#define MAX_PROCS 4096

/* 一个进程的内存画像 */
struct pstat {
	pid_t pid;
	char comm[32];
	unsigned long vm_size_kb;	/* 虚拟地址空间 */
	unsigned long vm_rss_kb;	/* 驻留物理内存 */
	unsigned long vm_swap_kb;	/* 换出到 swap */
	unsigned long rss_anon_kb;	/* 匿名页 */
	unsigned long rss_file_kb;	/* 文件页 (可回收) */
	unsigned long rss_shmem_kb;	/* 共享内存 */
	unsigned long threads;
	unsigned long uid;
	int has_rss_detail;		/* 内核是否提供 RssAnon/RssFile/RssShmem */
};

/* 排序键 */
enum sort_key {
	SORT_RSS,
	SORT_SWAP,
	SORT_SIZE,
	SORT_ANON
};

static enum sort_key sort_by = SORT_RSS;
static int top_n = 10;
static int csv_mode;
static int show_all;
static int kernel_only;

static int cmp_desc(const void *a, const void *b)
{
	const struct pstat *x = a, *y = b;
	unsigned long vx, vy;

	switch (sort_by) {
	case SORT_SWAP: vx = x->vm_swap_kb;  vy = y->vm_swap_kb;  break;
	case SORT_SIZE: vx = x->vm_size_kb;  vy = y->vm_size_kb;  break;
	case SORT_ANON: vx = x->rss_anon_kb; vy = y->rss_anon_kb; break;
	default:        vx = x->vm_rss_kb;   vy = y->vm_rss_kb;   break;
	}

	if (vx != vy)
		return vx > vy ? -1 : 1;	/* 降序 */
	return x->pid < y->pid ? -1 : (x->pid > y->pid);	/* pid 升序稳定输出 */
}

/* 判断字符串是否全为数字 (用于识别 /proc 下的 pid 目录) */
static int is_pid_dir(const char *s)
{
	if (!*s)
		return 0;
	for (const char *p = s; *p; p++)
		if (!isdigit((unsigned char)*p))
			return 0;
	return 1;
}

/* 读取 /proc/<pid>/comm */
static void read_comm(pid_t pid, char *buf, size_t n)
{
	char path[64];
	FILE *fp;
	size_t len;

	snprintf(path, sizeof(path), COMM_PATH_FMT, pid);
	fp = fopen(path, "r");
	if (!fp) {
		snprintf(buf, n, "?");
		return;
	}
	if (!fgets(buf, (int)n, fp))
		snprintf(buf, n, "?");
	fclose(fp);

	len = strlen(buf);
	if (len && buf[len - 1] == '\n')
		buf[len - 1] = '\0';
}

/*
 * 读取 /proc/<pid>/status 的内存相关字段。
 * 返回 0 表示成功读取到一个存在的进程。
 *
 * 进程可能在我们读取期间退出: fopen 失败或读不到 VmRSS 都视为"已消失",
 * 静默跳过 (扫描 /proc 天然是竞态的, 不该为此报错)。
 */
static int read_pstat(pid_t pid, struct pstat *ps)
{
	char path[64], line[256];
	FILE *fp;
	int got_rss = 0;

	memset(ps, 0, sizeof(*ps));
	ps->pid = pid;

	snprintf(path, sizeof(path), STATUS_PATH_FMT, pid);
	fp = fopen(path, "r");
	if (!fp)
		return -1;

	read_comm(pid, ps->comm, sizeof(ps->comm));

	while (fgets(line, sizeof(line), fp)) {
		/* 每行形如 "VmRSS:       1234 kB" */
		char *colon = strchr(line, ':');
		unsigned long v;

		if (!colon)
			continue;
		*colon = '\0';

		/* 字段值可能带 " kB" 后缀, 也可能没有 (Threads/Uid) */
		if (sscanf(colon + 1, " %lu", &v) != 1)
			continue;

		if (!strcmp(line, "VmRSS")) {
			ps->vm_rss_kb = v;
			got_rss = 1;
		} else if (!strcmp(line, "VmSize")) {
			ps->vm_size_kb = v;
		} else if (!strcmp(line, "VmSwap")) {
			ps->vm_swap_kb = v;
		} else if (!strcmp(line, "RssAnon")) {
			ps->rss_anon_kb = v;
			ps->has_rss_detail = 1;
		} else if (!strcmp(line, "RssFile")) {
			ps->rss_file_kb = v;
		} else if (!strcmp(line, "RssShmem")) {
			ps->rss_shmem_kb = v;
		} else if (!strcmp(line, "Threads")) {
			ps->threads = v;
		} else if (!strcmp(line, "Uid")) {
			ps->uid = v;	/* 第一个数字是 real uid */
		}
	}
	fclose(fp);

	/*
	 * 读不到 VmRSS 说明:
	 *   - 进程已退出 (status 读到一半消失)
	 *   - 内核线程 (无用户地址空间, 整行都不存在)
	 * 两种情况都不该计入用户进程排行, 但内核线程在 -k 模式下要看。
	 */
	if (!got_rss)
		return -1;

	return 0;
}

/* 扫描 /proc, 收集所有进程 */
static int scan_procs(struct pstat *arr, int max)
{
	DIR *dir;
	struct dirent *de;
	int n = 0;

	dir = opendir("/proc");
	if (!dir) {
		perror("opendir /proc");
		return -1;
	}

	while ((de = readdir(dir)) != NULL) {
		pid_t pid;

		if (!is_pid_dir(de->d_name))
			continue;

		pid = (pid_t)atol(de->d_name);
		if (pid <= 0)
			continue;

		if (n >= max)
			break;

		if (read_pstat(pid, &arr[n]) == 0)
			n++;
	}

	closedir(dir);
	return n;
}

/* Empty cmdline is ambiguous (e.g. zombies). Use the kernel's flag. */
static int is_kernel_thread(pid_t pid)
{
	char path[64], line[512];
	int flag = 0;
	FILE *fp;

	snprintf(path, sizeof(path), STATUS_PATH_FMT, pid);
	fp = fopen(path, "r");
	if (!fp)
		return 0;
	while (fgets(line, sizeof(line), fp))
		if (sscanf(line, "Kthread: %d", &flag) == 1)
			break;
	fclose(fp);
	return flag == 1;
}

/* 采集内核线程 (它们没有 VmRSS, 只记录 pid/comm/线程数) */
static int scan_kthreads(struct pstat *arr, int max)
{
	DIR *dir;
	struct dirent *de;
	int n = 0;

	dir = opendir("/proc");
	if (!dir) {
		perror("opendir /proc");
		return -1;
	}

	while ((de = readdir(dir)) != NULL) {
		pid_t pid;
		struct pstat *ps;

		if (!is_pid_dir(de->d_name) || n >= max)
			continue;

		pid = (pid_t)atol(de->d_name);
		if (pid <= 0 || !is_kernel_thread(pid))
			continue;

		ps = &arr[n++];
		memset(ps, 0, sizeof(*ps));
		ps->pid = pid;
		read_comm(pid, ps->comm, sizeof(ps->comm));
		/* 内核线程无内存画像, vm_rss_kb 保持 0 */
	}

	closedir(dir);
	return n;
}

static void print_human(struct pstat *arr, int n, int shown)
{
	unsigned long sum_rss = 0, sum_swap = 0, sum_anon = 0, sum_file = 0;
	int i;

	for (i = 0; i < n; i++) {
		sum_rss += arr[i].vm_rss_kb;
		sum_swap += arr[i].vm_swap_kb;
		sum_anon += arr[i].rss_anon_kb;
		sum_file += arr[i].rss_file_kb;
	}

	printf("==================== 进程内存归因 Top %d (共 %d 个进程) ====================\n",
	       shown, n);
	printf("%-8s %-20s %10s %10s %10s %10s %6s\n",
	       "PID", "COMM", "VmRSS(kB)", "VmSwap(kB)", "RssAnon", "RssFile", "THR");

	for (i = 0; i < shown; i++) {
		struct pstat *p = &arr[i];

		printf("%-8d %-20.20s %10lu %10lu %10lu %10lu %6lu\n",
		       p->pid, p->comm, p->vm_rss_kb, p->vm_swap_kb,
		       p->rss_anon_kb, p->rss_file_kb, p->threads);
	}

	if (kernel_only) {
		printf("\n说明: 内核线程没有用户地址空间, /proc/<pid>/status 里不存在 VmRSS 行,\n");
		printf("      因此各项内存占用均为 0 —— 它们不占用户态内存, 不计入内存归因。\n");
		printf("      判断内核自身内存应看 /proc/meminfo 的 Slab / KernelStack / PageTables。\n");
		return;
	}

	printf("\n-- 汇总 (全部 %d 个进程) --\n", n);
	printf("  RSS 合计    : %12lu kB (%8.1f MB)\n", sum_rss, sum_rss / 1024.0);
	printf("  Swap 合计   : %12lu kB (%8.1f MB)\n", sum_swap, sum_swap / 1024.0);
	if (sum_anon || sum_file) {
		printf("  匿名页合计  : %12lu kB (%8.1f MB)  有交换空间时可换出\n",
		       sum_anon, sum_anon / 1024.0);
		printf("  文件页合计  : %12lu kB (%8.1f MB)  干净页通常可回收\n",
		       sum_file, sum_file / 1024.0);
	}
	printf("\n说明:\n");
	printf("  VmRSS   = 驻留物理内存, 判断进程占用以此为准\n");
	printf("  RssAnon = 匿名页(堆/栈/私有映射), 可能换出\n");
	printf("  RssFile = 文件页(页缓存), 脏页通常需要先回写\n");
	printf("  共享页可能重复计数，RSS 合计不等于系统实际物理占用\n");
}

static void print_csv(struct pstat *arr, int shown)
{
	int i;

	printf("pid,comm,vm_rss_kb,vm_swap_kb,vm_size_kb,rss_anon_kb,rss_file_kb,"
	       "rss_shmem_kb,threads,uid\n");

	for (i = 0; i < shown; i++) {
		struct pstat *p = &arr[i];

		printf("%d,", p->pid);
		putchar('"');
		for (const char *c = p->comm; *c; c++) {
			if (*c == '"') putchar('"');
			putchar(*c);
		}
		printf("\",%lu,%lu,%lu,%lu,%lu,%lu,%lu,%lu\n",
		       p->vm_rss_kb, p->vm_swap_kb, p->vm_size_kb,
		       p->rss_anon_kb, p->rss_file_kb, p->rss_shmem_kb,
		       p->threads, p->uid);
	}
}

static void usage(const char *p)
{
	printf("用法: %s [选项]\n"
	       "  -n N      显示前 N 个进程 (默认 10; 0 表示全部)\n"
	       "  -s KEY    排序键: rss(默认) | swap | size | anon\n"
	       "  -a        显示全部进程 (等价于 -n 0)\n"
	       "  -k        只看内核线程 (无用户地址空间, 无 VmRSS)\n"
	       "  -c        CSV 输出\n"
	       "  -h        帮助\n"
	       "\n"
	       "示例:\n"
	       "  %s                    RSS 最高的 10 个进程\n"
	       "  %s -n 20 -s swap      被换出最多的 20 个进程\n"
	       "  %s -c > procs.csv     导出全部进程供绘图\n",
	       p, p, p, p);
}

int main(int argc, char **argv)
{
	struct pstat *arr;
	int n, shown;
	int opt;

	while ((opt = getopt(argc, argv, "n:s:akch")) != -1) {
		switch (opt) {
		case 'n':
			top_n = atoi(optarg);
			if (top_n < 0)
				top_n = 0;
			break;
		case 's':
			if (!strcmp(optarg, "rss"))       sort_by = SORT_RSS;
			else if (!strcmp(optarg, "swap")) sort_by = SORT_SWAP;
			else if (!strcmp(optarg, "size")) sort_by = SORT_SIZE;
			else if (!strcmp(optarg, "anon")) sort_by = SORT_ANON;
			else {
				fprintf(stderr, "未知排序键: %s (可选 rss|swap|size|anon)\n",
					optarg);
				return 1;
			}
			break;
		case 'a': show_all = 1; break;
		case 'k': kernel_only = 1; break;
		case 'c': csv_mode = 1; break;
		case 'h': usage(argv[0]); return 0;
		default:  usage(argv[0]); return 1;
		}
	}

	arr = calloc(MAX_PROCS, sizeof(*arr));
	if (!arr) {
		fprintf(stderr, "内存不足\n");
		return 1;
	}

	n = kernel_only ? scan_kthreads(arr, MAX_PROCS)
			: scan_procs(arr, MAX_PROCS);
	if (n < 0) {
		free(arr);
		return 1;
	}

	if (n == 0) {
		printf("没有扫描到进程\n");
		free(arr);
		return 0;
	}

	qsort(arr, (size_t)n, sizeof(*arr), cmp_desc);

	shown = n;
	if (!show_all && top_n > 0 && top_n < n)
		shown = top_n;

	if (csv_mode)
		print_csv(arr, shown);
	else
		print_human(arr, n, shown);

	free(arr);
	return 0;
}
