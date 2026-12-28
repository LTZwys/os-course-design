/*
 * bench.c - 内核管道 vs 原生 pipe 基准测试 (课程设计 题目3 要求6)
 *
 * 测试两项指标:
 *   1. RTT (往返延迟): 父进程写 1 字节 -> 子进程读 1 字节 -> 子进程回写 1 字节
 *                      -> 父进程读 1 字节。重复 N 次, 总耗时 / N = 单次 RTT。
 *   2. 吞吐量: 父进程连续写入 TOTAL 字节, 子进程读空, 统计 MB/s。
 *
 * 两种传输通道:
 *   -t kpipe   使用本实验的字符设备驱动 (/dev/kpipe0 与 /dev/kpipe1, 各一个方向)
 *   -t pipe    使用 Linux 原生 pipe() 系统调用 (两条管道, 各一个方向)
 *
 * 为保证公平, 原生管道的容量会被设置为与 kpipe 缓冲区相同 (-s 参数)。
 *
 * 用法:
 *   sudo ./bench -t kpipe -n 100000 -T 268435456 -c 65536
 *   ./bench -t pipe  -n 100000 -T 268435456 -c 65536
 *
 * 输出: 人类可读结果 + RESULT 行, 便于脚本汇总对比。
 */

#define _GNU_SOURCE
#include <stdio.h>
#include <signal.h>
#include <sched.h>
#include <sys/prctl.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <time.h>
#include <sys/wait.h>
#include <sys/ioctl.h>

/*
 * 注意: 不要 #include <linux/fcntl.h> —— 它会和 glibc 的 <fcntl.h> 冲突
 * (struct flock64 / struct f_owner_ex 重复定义)。
 * F_SETPIPE_SZ 在 glibc 的 <fcntl.h> 里就有 (需 _GNU_SOURCE)。
 */
#include "kpipe.h"

static const char *transport = "pipe";
static const char *dev_a = "/dev/kpipe0";	/* 父 -> 子 */
static const char *dev_b = "/dev/kpipe1";	/* 子 -> 父 */
static long rtt_iters = 100000;
static long warmup_iters = 1000;	/* 预热往返次数, 不计入 RTT 统计 */
static long total_bytes = 256L * 1024 * 1024;
static size_t chunk = 65536;
static int pipe_size = 65536;

static double now_sec(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ts.tv_sec + ts.tv_nsec / 1e9;
}

static void usage(const char *p)
{
	printf("用法: %s [选项]\n"
	       "  -t kpipe|pipe  传输通道 (默认 pipe)\n"
	       "  -a PATH        kpipe 模式: 父->子 方向设备 (默认 /dev/kpipe0)\n"
	       "  -b PATH        kpipe 模式: 子->父 方向设备 (默认 /dev/kpipe1)\n"
	       "  -n N           RTT 测试迭代次数 (默认 100000)\n"
	       "  -T BYTES       吞吐测试总字节数 (默认 268435456 = 256MB)\n"
	       "  -c SIZE        吞吐测试每次写入字节数 (默认 65536)\n"
	       "  -s SIZE        原生管道容量 (默认 65536, 与 kpipe 缓冲区对齐)\n"
	       "  -h             帮助\n", p);
}

/* 写满 n 字节 */
static int write_full(int fd, const char *buf, size_t n)
{
	size_t off = 0;

	while (off < n) {
		ssize_t w = write(fd, buf + off, n - off);

		if (w < 0) {
			if (errno == EINTR)
				continue;
			return -1;
		}
		if (!w) return -1;
		off += (size_t)w;
	}
	return 0;
}

/* 读满 n 字节 */
static int read_full(int fd, char *buf, size_t n)
{
	size_t off = 0;

	while (off < n) {
		ssize_t r = read(fd, buf + off, n - off);

		if (r < 0) {
			if (errno == EINTR)
				continue;
			return -1;
		}
		if (r == 0)
			return -1;	/* EOF */
		off += (size_t)r;
	}
	return 0;
}

/* ---------------- RTT 测试 ---------------- */
static int test_rtt(void)
{
	int p2c[2] = { -1, -1 }, c2p[2] = { -1, -1 };
	pid_t pid;
	double t0, t1;
	char c = 'x';
	long i;

	if (strcmp(transport, "pipe") == 0) {
		if (pipe(p2c) < 0 || pipe(c2p) < 0) {
			perror("pipe");
			return -1;
		}
#ifdef F_SETPIPE_SZ
		/* 与 kpipe 缓冲区容量对齐, 保证公平对比 */
		if (pipe_size > 0) {
			if (fcntl(p2c[1], F_SETPIPE_SZ, pipe_size) != pipe_size) return -1;
			if (fcntl(c2p[1], F_SETPIPE_SZ, pipe_size) != pipe_size) return -1;
		}
#endif
	}

	pid = fork();
	if (pid < 0) {
		perror("fork");
		return -1;
	}

	if (pid == 0) {
		if (prctl(PR_SET_PDEATHSIG, SIGKILL) || getppid() == 1) _exit(1);
		/* ---------- 子进程: 读 1 字节, 回写 1 字节 ---------- */
		int rfd, wfd;
		char rc;

		if (strcmp(transport, "pipe") == 0) {
			close(p2c[1]);
			close(c2p[0]);
			rfd = p2c[0];
			wfd = c2p[1];
		} else {
			rfd = open(dev_a, O_RDONLY);
			wfd = open(dev_b, O_WRONLY);
			if (rfd < 0 || wfd < 0) {
				fprintf(stderr, "[child] open 设备失败: %s\n",
					strerror(errno));
				_exit(1);
			}
		}

		for (i = 0; i < warmup_iters + rtt_iters; i++) {
			if (read_full(rfd, &rc, 1) < 0)
				_exit(1);
			if (write_full(wfd, &rc, 1) < 0)
				_exit(1);
		}

		close(rfd);
		close(wfd);
		_exit(0);
	}

	/* ---------- 父进程 ---------- */
	{
		int wfd, rfd;
		int status;

		if (strcmp(transport, "pipe") == 0) {
			close(p2c[0]);
			close(c2p[1]);
			wfd = p2c[1];
			rfd = c2p[0];
		} else {
			wfd = open(dev_a, O_WRONLY);
			rfd = open(dev_b, O_RDONLY);
			if (wfd < 0 || rfd < 0) {
				fprintf(stderr, "[parent] open 设备失败: %s\n",
					strerror(errno));
				return -1;
			}
		}

		/* 预热: 若干次往返, 让页表/缓存就绪 (子进程也会处理这些往返) */
		for (i = 0; i < warmup_iters; i++) {
			if (write_full(wfd, &c, 1) < 0) {
				fprintf(stderr, "[parent] 预热 write 失败: %s\n",
					strerror(errno));
				kill(pid, SIGKILL);
				waitpid(pid, NULL, 0);
				return -1;
			}
			if (read_full(rfd, &c, 1) < 0) {
				fprintf(stderr, "[parent] 预热 read 失败: %s\n",
					strerror(errno));
				kill(pid, SIGKILL);
				waitpid(pid, NULL, 0);
				return -1;
			}
		}

		t0 = now_sec();
		for (i = 0; i < rtt_iters; i++) {
			if (write_full(wfd, &c, 1) < 0) {
				fprintf(stderr, "[parent] write 失败: %s\n",
					strerror(errno));
				kill(pid, SIGKILL);
				waitpid(pid, NULL, 0);
				return -1;
			}
			if (read_full(rfd, &c, 1) < 0) {
				fprintf(stderr, "[parent] read 失败: %s\n",
					strerror(errno));
				kill(pid, SIGKILL);
				waitpid(pid, NULL, 0);
				return -1;
			}
		}
		t1 = now_sec();

		close(wfd);
		close(rfd);
		if (waitpid(pid, &status, 0) != pid || !WIFEXITED(status) || WEXITSTATUS(status)) return -1;

		{
			double el = t1 - t0;
			double rtt_us = el / (double)rtt_iters * 1e6;

			printf("--- RTT (1 字节往返延迟) ---\n");
			printf("  通道        : %s\n", transport);
			printf("  迭代次数    : %ld\n", rtt_iters);
			printf("  总耗时      : %.3f s\n", el);
			printf("  单次 RTT    : %.3f us\n", rtt_us);
			printf("  单向估算    : %.3f us\n", rtt_us / 2);
			printf("RESULT type=rtt transport=%s iters=%ld elapsed=%.6f "
			       "rtt_us=%.3f\n",
			       transport, rtt_iters, el, rtt_us);
		}
	}

	return 0;
}

/* ---------------- 吞吐量测试 ---------------- */
static int test_throughput(void)
{
	int p2c[2] = { -1, -1 };
	pid_t pid;
	double t0, t1;
	char *buf;
	long sent = 0;

	buf = malloc(chunk);
	if (!buf) {
		perror("malloc");
		return -1;
	}
	memset(buf, 'A', chunk);

	if (strcmp(transport, "pipe") == 0) {
		if (pipe(p2c) < 0) {
			perror("pipe");
			free(buf);
			return -1;
		}
#ifdef F_SETPIPE_SZ
		if (pipe_size > 0)
			if (fcntl(p2c[1], F_SETPIPE_SZ, pipe_size) != pipe_size) return -1;
#endif
	}

	pid = fork();
	if (pid < 0) {
		perror("fork");
		free(buf);
		return -1;
	}

	if (pid == 0) {
		if (prctl(PR_SET_PDEATHSIG, SIGKILL) || getppid() == 1) _exit(1);
		/* ---------- 子进程: 读空 ---------- */
		int rfd;
		char *rb = malloc(chunk);
		long got = 0;

		if (!rb)
			_exit(1);

		if (strcmp(transport, "pipe") == 0) {
			close(p2c[1]);
			rfd = p2c[0];
		} else {
			rfd = open(dev_a, O_RDONLY);
			if (rfd < 0)
				_exit(1);
		}

		while (got < total_bytes) {
			size_t want = (size_t)(total_bytes - got);
			ssize_t n;

			if (want > chunk)
				want = chunk;
			n = read(rfd, rb, want);
			if (n < 0) {
				if (errno == EINTR)
					continue;
				break;
			}
			if (n == 0)
				break;
			got += n;
		}

		close(rfd);
		free(rb);
		_exit(got != total_bytes);
	}

	/* ---------- 父进程: 写入 ---------- */
	{
		int wfd;
		int status;

		if (strcmp(transport, "pipe") == 0) {
			close(p2c[0]);
			wfd = p2c[1];
		} else {
			wfd = open(dev_a, O_WRONLY);
			if (wfd < 0) {
				fprintf(stderr, "[parent] open 失败: %s\n",
					strerror(errno));
				free(buf);
				return -1;
			}
		}

		t0 = now_sec();
		while (sent < total_bytes) {
			size_t want = (size_t)(total_bytes - sent);

			if (want > chunk)
				want = chunk;
			if (write_full(wfd, buf, want) < 0) {
				fprintf(stderr, "[parent] write 失败: %s\n",
					strerror(errno));
				kill(pid, SIGKILL);
				waitpid(pid, NULL, 0);
				return -1;
			}
			sent += (long)want;
		}
		close(wfd);
		if (waitpid(pid, &status, 0) != pid || !WIFEXITED(status) || WEXITSTATUS(status)) return -1;

		t1 = now_sec();
		{
			double el = t1 - t0;
			double mbps = el > 0 ? (double)sent / el / (1024.0 * 1024.0) : 0;

			printf("--- 吞吐量 ---\n");
			printf("  通道        : %s\n", transport);
			printf("  每次写入    : %zu 字节\n", chunk);
			printf("  总传输量    : %ld 字节 (%.1f MB)\n",
			       sent, sent / 1024.0 / 1024.0);
			printf("  总耗时      : %.3f s\n", el);
			printf("  吞吐量      : %.1f MB/s\n", mbps);
			printf("RESULT type=throughput transport=%s chunk=%zu bytes=%ld "
			       "elapsed=%.6f mbps=%.2f\n",
			       transport, chunk, sent, el, mbps);
		}
	}

	free(buf);
	return 0;
}

int main(int argc, char **argv)
{
	int opt;

	while ((opt = getopt(argc, argv, "t:a:b:n:T:c:s:h")) != -1) {
		switch (opt) {
		case 't': transport = optarg; break;
		case 'a': dev_a = optarg; break;
		case 'b': dev_b = optarg; break;
		case 'n': rtt_iters = atol(optarg); break;
		case 'T': total_bytes = atol(optarg); break;
		case 'c': chunk = (size_t)atol(optarg); break;
		case 's': pipe_size = atoi(optarg); break;
		case 'h': usage(argv[0]); return 0;
		default:  usage(argv[0]); return 1;
		}
	}

	if (strcmp(transport, "kpipe") != 0 && strcmp(transport, "pipe") != 0) {
		fprintf(stderr, "-t 只能是 kpipe 或 pipe\n");
		return 1;
	}

	if (rtt_iters <= 0 || total_bytes <= 0 || !chunk) return 2;
	if (getenv("OS246_EXT")) {
		struct sched_param param = {0};
		if (sched_setscheduler(0, 7, &param) || sched_getscheduler(0) != 7) return 1;
		printf("policy=SCHED_EXT\n");
	}
	printf("=== kpipe 基准测试: transport=%s ===\n", transport);

	if (test_rtt() < 0)
		return 1;
	printf("\n");
	if (test_throughput() < 0)
		return 1;

	return 0;
}
