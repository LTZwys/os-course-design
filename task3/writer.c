/*
 * writer.c - 内核管道写端测试程序 (课程设计 题目3)
 *
 * 从标准输入读取字符串, 通过 kpipe 驱动写入设备。
 *
 * 用法:
 *   ./writer [-d /dev/kpipe0] [-n 重复次数] [-b 每次写入字节数]
 *
 * 示例:
 *   echo "hello kernel pipe" | sudo ./writer -d /dev/kpipe0
 *   ./writer -d /dev/kpipe0 < data.txt
 *   # 阻塞测试: 没有读者时写满缓冲区, 写进程会睡眠
 *   sudo ./writer -d /dev/kpipe0 -b 65536 -n 10 </dev/zero
 *
 * 编译: gcc -O2 -Wall -o writer writer.c
 */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <time.h>
#include <sys/ioctl.h>

#include "kpipe.h"

static const char *dev_path = "/dev/kpipe0";
static long repeat = 1;
static size_t block = 0;	/* 0 表示按行/按块读取 stdin */

static void usage(const char *p)
{
	printf("用法: %s [-d 设备] [-n 重复次数] [-b 每次写入字节数] [-h]\n"
	       "  -d PATH  设备节点, 默认 /dev/kpipe0\n"
	       "  -n N     把输入重复写入 N 次 (默认 1)\n"
	       "  -b SIZE  每次写入 SIZE 字节 (默认按 4096 读取 stdin)\n"
	       "  -h       帮助\n"
	       "说明: 从标准输入读取数据并写入设备。\n"
	       "      缓冲区满且无读者时, 本进程会被驱动挂起 (阻塞 I/O)。\n", p);
}

int main(int argc, char **argv)
{
	int opt, fd;
	char *buf;
	size_t bufsz = 4096;
	long total = 0;
	struct timespec t0, t1;

	while ((opt = getopt(argc, argv, "d:n:b:h")) != -1) {
		switch (opt) {
		case 'd': dev_path = optarg; break;
		case 'n': repeat = atol(optarg); break;
		case 'b': block = (size_t)atol(optarg); break;
		case 'h': usage(argv[0]); return 0;
		default:  usage(argv[0]); return 1;
		}
	}

	if (block > 0)
		bufsz = block;

	buf = malloc(bufsz);
	if (!buf) {
		perror("malloc");
		return 1;
	}

	fd = open(dev_path, O_WRONLY);
	if (fd < 0) {
		fprintf(stderr, "打开 %s 失败: %s\n", dev_path, strerror(errno));
		free(buf);
		return 1;
	}

	printf("[writer] pid=%d 已打开 %s (写方式), 缓冲区容量=", getpid(), dev_path);
	{
		unsigned int sz = 0;

		if (ioctl(fd, KPIPE_IOC_GET_SIZE, &sz) == 0)
			printf("%u 字节\n", sz);
		else
			printf("未知\n");
	}
	printf("[writer] 开始从标准输入读取并写入...\n");
	fflush(stdout);

	clock_gettime(CLOCK_MONOTONIC, &t0);

	for (long r = 0; r < repeat; r++) {
		size_t n;

		while ((n = fread(buf, 1, bufsz, stdin)) > 0) {
			size_t off = 0;

			while (off < n) {
				ssize_t w = write(fd, buf + off, n - off);

				if (w < 0) {
					if (errno == EINTR)
						continue;
					fprintf(stderr, "[writer] write 失败: %s\n",
						strerror(errno));
					close(fd);
					free(buf);
					return 1;
				}
				off += (size_t)w;
				total += w;
			}
		}

		if (feof(stdin) && repeat > 1) {
			/* 需要重复写入时, 把 stdin 重新定位到开头 */
			if (fseek(stdin, 0, SEEK_SET) != 0)
				break;
		}
	}

	clock_gettime(CLOCK_MONOTONIC, &t1);
	{
		double el = (t1.tv_sec - t0.tv_sec) + (t1.tv_nsec - t0.tv_nsec) / 1e9;

		printf("[writer] 写入完成: 共 %ld 字节, 耗时 %.3f s\n", total, el);
	}

	{
		struct kpipe_stats st;

		if (ioctl(fd, KPIPE_IOC_GET_STATS, &st) == 0) {
			printf("[writer] 驱动统计: 累计写入=%llu 累计读出=%llu "
			       "写睡眠=%llu 次 读睡眠=%llu 次\n",
			       (unsigned long long)st.bytes_written,
			       (unsigned long long)st.bytes_read,
			       (unsigned long long)st.write_sleeps,
			       (unsigned long long)st.read_sleeps);
		}
	}

	close(fd);
	free(buf);
	return 0;
}
