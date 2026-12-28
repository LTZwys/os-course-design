/*
 * memstat.c - Linux 系统内存使用信息统计程序 (课程设计 题目1)
 *
 * 数据来源 (全部为用户态系统接口):
 *   /proc/meminfo  -> 总内存、空闲内存、可用内存、缓存、交换区、匿名页等
 *   /proc/vmstat   -> 缺页次数(pgfault/pgmajfault)、换入换出、页帧统计
 *   getrusage()    -> 本进程自身的次缺页/主缺页次数
 *
 * 用法:
 *   ./memstat                 人类可读输出一次
 *   ./memstat -t 阶段A        带标签输出 (用于实验分阶段记录)
 *   ./memstat -c              CSV 输出 (便于多次采样做表格/绘图)
 *   ./memstat -c -H           CSV 输出并强制打印表头
 *   ./memstat -w 1 -n 10      每 1 秒采样一次, 共 10 次
 *
 * 编译: gcc -O2 -Wall -o memstat memstat.c
 */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <sys/resource.h>

#define MEMINFO_PATH "/proc/meminfo"
#define VMSTAT_PATH  "/proc/vmstat"

#define MAX_FIELDS 32

struct field {
	const char *key;	/* /proc 文件中的原始字段名 */
	const char *label;	/* 输出列名 */
	const char *unit;	/* 单位 */
	const char *desc;	/* 中文说明 */
	int from_vmstat;	/* 0 = /proc/meminfo, 1 = /proc/vmstat */
};

/* 统计字段表: 覆盖题目要求的 "总内存/空闲内存/页面使用情况(缺页次数)" */
static const struct field fields[] = {
	/* ---------- /proc/meminfo: 容量类 ---------- */
	{ "MemTotal",     "MemTotal",     "kB", "物理内存总量",           0 },
	{ "MemFree",      "MemFree",      "kB", "完全空闲的内存",         0 },
	{ "MemAvailable", "MemAvailable", "kB", "可用内存(内核估算)",     0 },
	{ "Buffers",      "Buffers",      "kB", "块设备缓冲区",           0 },
	{ "Cached",       "Cached",       "kB", "页缓存(Page Cache)",     0 },
	{ "AnonPages",    "AnonPages",    "kB", "匿名页(堆/栈/私有映射)", 0 },
	{ "Mapped",       "Mapped",       "kB", "映射到用户态的页",       0 },
	{ "Shmem",        "Shmem",        "kB", "共享内存/tmpfs",         0 },
	{ "Slab",         "Slab",         "kB", "内核 Slab 占用",         0 },
	{ "Dirty",        "Dirty",        "kB", "脏页(等待回写)",         0 },
	{ "SwapTotal",    "SwapTotal",    "kB", "交换区总量",             0 },
	{ "SwapFree",     "SwapFree",     "kB", "交换区空闲",             0 },

	/* ---------- /proc/vmstat: 页面使用情况 ---------- */
	{ "pgfault",          "pgfault",      "次", "缺页异常总次数(次缺页+主缺页)", 1 },
	{ "pgmajfault",       "pgmajfault",   "次", "主缺页(需要读磁盘/交换区)",    1 },
	{ "pswpin",           "pswpin",       "页", "从 swap 换入的页数",          1 },
	{ "pswpout",          "pswpout",      "页", "换出到 swap 的页数",          1 },
	{ "pgpgin",           "pgpgin",       "kB", "从块设备读入的数据量",        1 },
	{ "pgpgout",          "pgpgout",      "kB", "向块设备写出的数据量",        1 },
	{ "nr_free_pages",    "nr_free_pages","页", "空闲页帧数",                   1 },
	{ "nr_anon_pages",    "nr_anon_pages","页", "匿名页帧数",                   1 },
	{ "nr_file_pages",    "nr_file_pages","页", "文件页帧数",                   1 },
	{ "nr_dirty",         "nr_dirty",     "页", "脏页帧数",                     1 },
	{ "workingset_refault","refault",     "次", "页缓存 refault(被回收后再次访问)", 1 },
};

#define NFIELDS ((int)(sizeof(fields) / sizeof(fields[0])))

/* 每个字段的采样值; -1 表示该字段在当前内核不存在 */
static unsigned long long values[NFIELDS];

/* 较新内核把 workingset_refault 拆成 _anon / _file 两个字段, 这里记录用于合并 */
static unsigned long long refault_anon, refault_file;
static int have_refault_split;

/* 读取整个 /proc 文件, 按 key 匹配填充 values[] */
static int read_proc(const char *path, int want_vmstat)
{
	FILE *fp;
	char line[256];
	char key[64];
	unsigned long long val;

	fp = fopen(path, "r");
	if (!fp)
		return -1;

	while (fgets(line, sizeof(line), fp)) {
		int n;

		/*
		 * /proc/meminfo 形如 "MemTotal:       16384000 kB"  (键后带冒号)
		 * /proc/vmstat  形如 "pgfault 123456"                (键后是空白)
		 * 两种格式都要能解析, 所以先按冒号格式试, 失败再按空白格式试。
		 *
		 * 注意: 不能用 "%63[^: ] %llu" —— 它遇到 "MemFree:" 的冒号就停下,
		 * 后面的数字读不到, 会导致所有 meminfo 字段变成 N/A。
		 */
		n = sscanf(line, "%63[^:]: %llu", key, &val);
		if (n != 2)
			n = sscanf(line, "%63s %llu", key, &val);
		if (n != 2)
			continue;

		/* 记录拆分形式的 refault, 供 collect() 合并 */
		if (want_vmstat) {
			if (strcmp(key, "workingset_refault_anon") == 0) {
				refault_anon = val;
				have_refault_split = 1;
			} else if (strcmp(key, "workingset_refault_file") == 0) {
				refault_file = val;
				have_refault_split = 1;
			}
		}

		for (int i = 0; i < NFIELDS; i++) {
			if (fields[i].from_vmstat != want_vmstat)
				continue;
			if (strcmp(fields[i].key, key) == 0) {
				values[i] = val;
				break;
			}
		}
	}
	fclose(fp);
	return 0;
}

/* 采集全部字段 */
static void collect(void)
{
	for (int i = 0; i < NFIELDS; i++)
		values[i] = (unsigned long long)-1;

	refault_anon = refault_file = 0;
	have_refault_split = 0;

	if (read_proc(MEMINFO_PATH, 0) < 0)
		perror("open " MEMINFO_PATH);
	if (read_proc(VMSTAT_PATH, 1) < 0)
		perror("open " VMSTAT_PATH);

	/*
	 * 内核没有 workingset_refault 但有 _anon/_file 拆分形式时,
	 * 把两者之和填进 refault 字段, 避免一直显示 N/A。
	 */
	if (have_refault_split) {
		for (int i = 0; i < NFIELDS; i++) {
			if (fields[i].from_vmstat &&
			    strcmp(fields[i].key, "workingset_refault") == 0 &&
			    values[i] == (unsigned long long)-1) {
				values[i] = refault_anon + refault_file;
				break;
			}
		}
	}
}

static void timestamp(char *buf, size_t n)
{
	time_t now = time(NULL);
	struct tm tm;

	localtime_r(&now, &tm);
	strftime(buf, n, "%Y-%m-%d %H:%M:%S", &tm);
}

/* 本进程自身缺页统计 (getrusage) */
static void self_faults(unsigned long *minflt, unsigned long *majflt)
{
	struct rusage ru;

	if (getrusage(RUSAGE_SELF, &ru) == 0) {
		*minflt = ru.ru_minflt;
		*majflt = ru.ru_majflt;
	} else {
		*minflt = *majflt = 0;
	}
}

static void print_human(const char *tag)
{
	char ts[32];
	unsigned long minflt, majflt;

	timestamp(ts, sizeof(ts));
	self_faults(&minflt, &majflt);

	printf("==================== 内存统计 [%s] %s ====================\n",
	       tag && *tag ? tag : "-", ts);

	printf("-- 容量信息 (/proc/meminfo) --\n");
	for (int i = 0; i < NFIELDS; i++) {
		if (fields[i].from_vmstat)
			continue;
		if (values[i] == (unsigned long long)-1)
			printf("  %-14s %14s %-3s  %s\n", fields[i].label, "N/A",
			       fields[i].unit, fields[i].desc);
		else
			printf("  %-14s %14llu %-3s  %s\n", fields[i].label,
			       values[i], fields[i].unit, fields[i].desc);
	}

	printf("-- 页面使用情况 (/proc/vmstat) --\n");
	for (int i = 0; i < NFIELDS; i++) {
		if (!fields[i].from_vmstat)
			continue;
		if (values[i] == (unsigned long long)-1)
			printf("  %-14s %14s %-3s  %s\n", fields[i].label, "N/A",
			       fields[i].unit, fields[i].desc);
		else
			printf("  %-14s %14llu %-3s  %s\n", fields[i].label,
			       values[i], fields[i].unit, fields[i].desc);
	}

	printf("-- 本进程缺页 (getrusage) --\n");
	printf("  %-14s %14lu %-3s  %s\n", "minflt", minflt, "次", "本进程次缺页");
	printf("  %-14s %14lu %-3s  %s\n", "majflt", majflt, "次", "本进程主缺页");

	/* 派生的两个直观指标 */
	{
		long long total = (long long)values[0];
		long long freem = (long long)values[1];
		long long avail = (long long)values[2];

		if (total > 0 && freem >= 0) {
			printf("-- 派生指标 --\n");
			printf("  %-14s %14.2f %%   %s\n", "Free%", 100.0 * freem / total,
			       "MemFree / MemTotal");
			if (avail >= 0)
				printf("  %-14s %14.2f %%   %s\n", "Avail%", 100.0 * avail / total,
				       "MemAvailable / MemTotal");
		}
	}
	printf("\n");
}

static void print_csv_header(void)
{
	printf("tag,timestamp");
	for (int i = 0; i < NFIELDS; i++)
		printf(",%s_%s", fields[i].label, fields[i].unit);
	printf(",self_minflt,self_majflt\n");
}

static void print_csv(const char *tag)
{
	char ts[32];
	unsigned long minflt, majflt;

	timestamp(ts, sizeof(ts));
	self_faults(&minflt, &majflt);

	printf("%s,%s", tag && *tag ? tag : "-", ts);
	for (int i = 0; i < NFIELDS; i++) {
		if (values[i] == (unsigned long long)-1)
			printf(",");
		else
			printf(",%llu", values[i]);
	}
	printf(",%lu,%lu\n", minflt, majflt);
}

static void usage(const char *p)
{
	printf("用法: %s [选项]\n"
	       "  -t TAG     本次采样的标签 (如 申请前/申请后/访问后/释放后)\n"
	       "  -c         CSV 输出\n"
	       "  -H         CSV 模式下强制输出表头\n"
	       "  -w SEC     每 SEC 秒采样一次 (默认只采样一次)\n"
	       "  -n CNT     采样次数 (默认 1; -w 模式下 0 表示无限)\n"
	       "  -h         帮助\n", p);
}

int main(int argc, char **argv)
{
	const char *tag = "-";
	int csv = 0, force_header = 0;
	double interval = 0;
	long count = 1;
	int opt;

	while ((opt = getopt(argc, argv, "t:cHw:n:h")) != -1) {
		switch (opt) {
		case 't': tag = optarg; break;
		case 'c': csv = 1; break;
		case 'H': force_header = 1; break;
		case 'w': interval = atof(optarg); break;
		case 'n': count = atol(optarg); break;
		case 'h': usage(argv[0]); return 0;
		default:  usage(argv[0]); return 1;
		}
	}

	if (csv && force_header)
		print_csv_header();

	for (long i = 0; count == 0 || i < count; i++) {
		collect();
		if (csv)
			print_csv(tag);
		else
			print_human(tag);

		if (interval > 0) {
			if (count != 0 && i + 1 >= count)
				break;
			usleep((useconds_t)(interval * 1000000));
		} else {
			break;
		}
	}

	return 0;
}
