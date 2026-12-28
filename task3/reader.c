/*
 * reader.c - 内核管道读端测试程序 (课程设计 题目3)
 *
 * ================= 阻塞 I/O 验证方法 =================
 *   1. 先启动 reader (此时没有写者, 缓冲区为空):
 *        sudo ./reader -d /dev/kpipe0
 *   2. 在另一个终端查看 reader 的进程状态:
 *        ps -o pid,stat,comm -p <reader的pid>
 *        或  awk '{print $3}' /proc/<pid>/stat
 *      状态应为 S (睡眠) —— 说明进程阻塞在驱动的等待队列上, 而不是空转。
 *   3. 再运行 writer 写入数据, reader 会被驱动唤醒并打印。
 *
 * ================= 实现说明 =================
 *   默认使用 "阻塞模式": 直接调用 read(), 缓冲区为空时由驱动把进程挂起。
 *   为了能检测 EOF (所有写者关闭) 和支持超时, 每秒用 SIGALRM 打断一次
 *   read(), 在信号处理后检查驱动状态; 平时进程仍然睡眠在驱动等待队列中。
 *
 * 用法:
 *   ./reader [-d /dev/kpipe0] [-t 超时秒] [-n 最大读取字节数] [-q] [-h]
 *
 * 退出条件:
 *   - 读满 -n 指定的字节数
 *   - 所有写者都已关闭且缓冲区已读空 (EOF 语义)
 *   - 超过 -t 指定的超时时间
 *   - Ctrl-C
 */

#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <signal.h>
#include <time.h>
#include <sys/ioctl.h>

#include "kpipe.h"

static const char *dev_path = "/dev/kpipe0";
static int timeout_sec = 0;		/* 0 = 不超时 */
static long max_bytes = -1;		/* -1 = 不限 */
static int quiet = 0;

static volatile sig_atomic_t tick;
static volatile sig_atomic_t interrupted;

static void on_alarm(int sig)
{
	(void)sig;
	tick = 1;
}

static void on_int(int sig)
{
	(void)sig;
	interrupted = 1;
}

static void usage(const char *p)
{
	fprintf(stderr, "用法: %s [-d 设备] [-t 超时秒] [-n 最大字节数] [-q] [-h]\n"
	       "  -d PATH  设备节点, 默认 /dev/kpipe0\n"
	       "  -t SEC   总超时秒数, 默认不限 (一直阻塞等待)\n"
	       "  -n N     最多读取 N 字节后退出\n"
	       "  -q       不打印数据内容, 只打印统计\n"
	       "  -h       帮助\n"
	       "说明: 缓冲区为空时本进程会被驱动挂起 (阻塞 I/O),\n"
	       "      进程状态为 S (睡眠) 而非 R (运行), CPU 占用接近 0。\n", p);
}

/* 检查是否所有写者都已关闭且缓冲区已读空 */
static int is_eof(int fd, int *seen_writer)
{
	struct kpipe_stats st;

	if (ioctl(fd, KPIPE_IOC_GET_STATS, &st) != 0)
		return 0;

	if (st.open_writers > 0) {
		*seen_writer = 1;
		return 0;
	}

	/* 没有写者了; 若缓冲区也已空, 判定为 EOF */
	if (st.open_writers == 0 && *seen_writer) {
		unsigned int avail = 0;

		if (ioctl(fd, KPIPE_IOC_GET_AVAIL, &avail) == 0 && avail == 0)
			return 1;
	}
	return 0;
}

int main(int argc, char **argv)
{
	int opt, fd;
	char buf[4096];
	long total = 0;
	int seen_writer = 0;
	struct kpipe_stats st;
	struct sigaction sa;
	time_t t_start, t_now;
	int ret = 0;

	while ((opt = getopt(argc, argv, "d:t:n:qh")) != -1) {
		switch (opt) {
		case 'd': dev_path = optarg; break;
		case 't': timeout_sec = atoi(optarg); break;
		case 'n': max_bytes = atol(optarg); break;
		case 'q': quiet = 1; break;
		case 'h': usage(argv[0]); return 0;
		default:  usage(argv[0]); return 1;
		}
	}

	/*
	 * 阻塞模式打开: 不带 O_NONBLOCK, 缓冲区为空时 read() 会睡眠在
	 * 驱动的等待队列上 —— 这正是题目要求验证的阻塞 I/O 行为。
	 */
	fd = open(dev_path, O_RDONLY);
	if (fd < 0) {
		fprintf(stderr, "打开 %s 失败: %s\n", dev_path, strerror(errno));
		fprintf(stderr, "提示: 请先加载模块  sudo insmod kpipe.ko\n");
		return 1;
	}

	/* SIGALRM: 每秒打断一次 read(), 用于 EOF 检测与超时 (不加 SA_RESTART) */
	memset(&sa, 0, sizeof(sa));
	sa.sa_handler = on_alarm;
	sigemptyset(&sa.sa_mask);
	sa.sa_flags = 0;
	sigaction(SIGALRM, &sa, NULL);
	alarm(1);

	memset(&sa, 0, sizeof(sa));
	sa.sa_handler = on_int;
	sigemptyset(&sa.sa_mask);
	sigaction(SIGINT, &sa, NULL);
	sigaction(SIGTERM, &sa, NULL);

	fprintf(stderr, "[reader] pid=%d 已打开 %s (阻塞模式)\n", getpid(), dev_path);
	fprintf(stderr, "[reader] 提示: 另开终端执行 "
	       "'ps -o pid,stat,pcpu,comm -p %d' 观察阻塞状态\n", getpid());
	fprintf(stderr, "[reader] 等待数据中 (缓冲区为空时本进程睡眠)...\n");
	fflush(stdout);

	t_start = time(NULL);

	for (;;) {
		ssize_t n;

		if (interrupted) {
			fprintf(stderr, "\n[reader] 收到中断信号, 退出\n");
			break;
		}

		if (timeout_sec > 0) {
			t_now = time(NULL);
			if (t_now - t_start >= timeout_sec) {
				fprintf(stderr, "\n[reader] 超时 %d 秒未读满, 退出\n", timeout_sec);
				ret = 2;
				break;
			}
		}

		/* 每轮重新定时, 保证阻塞在 read() 里时也能被周期性打断 */
		alarm(1);

		/* 阻塞读: 缓冲区为空时由驱动挂起本进程 */
		size_t want = sizeof(buf);
		if (max_bytes > 0 && max_bytes - total < (long)want)
			want = (size_t)(max_bytes - total);
		n = read(fd, buf, want);

		if (n > 0) {
			total += n;
			if (!quiet) {
				for (ssize_t off = 0; off < n;) {
					ssize_t w = write(STDOUT_FILENO, buf + off, n - off);
					if (w < 0 && errno == EINTR) continue;
					if (w <= 0) return 1;
					off += w;
				}
			}
			if (max_bytes > 0 && total >= max_bytes) {
				fprintf(stderr, "\n[reader] 已读满 %ld 字节, 退出\n", max_bytes);
				break;
			}
			continue;
		}

		if (n == 0) {
			fprintf(stderr, "\n[reader] read 返回 0 (EOF)\n");
			break;
		}

		/* n < 0 */
		if (errno == EINTR) {
			/* 被 SIGALRM 打断: 检查 EOF */
			if (is_eof(fd, &seen_writer)) {
				fprintf(stderr, "\n[reader] 所有写者已关闭且缓冲区已读空, EOF 退出\n");
				break;
			}
			continue;
		}

		fprintf(stderr, "\n[reader] read 失败: %s\n", strerror(errno));
		ret = 1;
		break;
	}

	alarm(0);

	fprintf(stderr, "[reader] 共读取 %ld 字节\n", total);

	if (ioctl(fd, KPIPE_IOC_GET_STATS, &st) == 0) {
		fprintf(stderr, "[reader] 驱动统计: 累计写入=%llu 累计读出=%llu "
		       "读睡眠=%llu 次 写睡眠=%llu 次\n",
		       (unsigned long long)st.bytes_written,
		       (unsigned long long)st.bytes_read,
		       (unsigned long long)st.read_sleeps,
		       (unsigned long long)st.write_sleeps);
		fprintf(stderr, "[reader] 说明: 读睡眠次数 = 缓冲区为空时本进程被驱动挂起的次数\n");
	}

	close(fd);
	return (max_bytes > 0 && total < max_bytes) ? 2 : ret;
}
