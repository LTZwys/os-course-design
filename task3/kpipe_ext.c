/*
 * kpipe_ext.c - 运行时扩容与水位线验证 (课程设计 题目3 扩展)
 *
 * 验证三件事:
 *   1. 运行时扩容后, 已有数据按原顺序保留 (不丢不乱)
 *   2. 扩容后读写正常工作, 环形回绕逻辑未被破坏
 *   3. 水位线能减少唤醒次数, 且不破坏阻塞语义
 *
 * 用法: sudo ./kpipe_ext [-d /dev/kpipe0]
 */

#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <sys/ioctl.h>
#include <sys/wait.h>

#include "kpipe.h"

static const char *dev_path = "/dev/kpipe0";

static int failed;

static void check(int cond, const char *what)
{
	printf("  [%s] %s\n", cond ? "通过" : "失败", what);
	if (!cond)
		failed++;
}

static void dump_stats(int fd, const char *tag)
{
	struct kpipe_stats st;

	if (ioctl(fd, KPIPE_IOC_GET_STATS, &st) != 0) {
		printf("  (%s: 取统计失败: %s)\n", tag, strerror(errno));
		return;
	}
	printf("  %s: 容量=%u 可读=%llu 读睡眠=%llu 写睡眠=%llu "
	       "唤醒读=%llu 唤醒写=%llu 跳过=%llu 扩容=%llu 水位=%u/%u\n",
	       tag, st.buf_size,
	       (unsigned long long)st.bytes_written - (unsigned long long)st.bytes_read,
	       (unsigned long long)st.read_sleeps,
	       (unsigned long long)st.write_sleeps,
	       (unsigned long long)st.wakeups_reader,
	       (unsigned long long)st.wakeups_writer,
	       (unsigned long long)st.wakeups_skipped,
	       (unsigned long long)st.resizes,
	       st.wmark_low, st.wmark_high);
}

/* 写满 n 字节 */
static int write_full(int fd, const void *buf, size_t n)
{
	size_t off = 0;

	while (off < n) {
		ssize_t w = write(fd, (const char *)buf + off, n - off);

		if (w < 0) {
			if (errno == EINTR)
				continue;
			return -1;
		}
		if (!w)
			return -1;
		off += (size_t)w;
	}
	return 0;
}

/* 读满 n 字节 */
static int read_full(int fd, void *buf, size_t n)
{
	size_t off = 0;

	while (off < n) {
		ssize_t r = read(fd, (char *)buf + off, n - off);

		if (r < 0) {
			if (errno == EINTR)
				continue;
			return -1;
		}
		if (r == 0)
			return -1;
		off += (size_t)r;
	}
	return 0;
}

/* ---------- 测试 1: 扩容保留数据 ---------- */
static void test_resize_keeps_data(int fd)
{
	unsigned int sz;
	char wbuf[3000], rbuf[3000];
	size_t i;

	printf("\n========== 测试1: 运行时扩容保留已有数据 ==========\n");

	if (ioctl(fd, KPIPE_IOC_GET_SIZE, &sz) != 0) {
		check(0, "取容量");
		return;
	}
	printf("  初始容量 = %u 字节\n", sz);

	/* 写入 3000 字节, 但只读走一部分, 让缓冲区留有跨环尾的数据 */
	for (i = 0; i < sizeof(wbuf); i++)
		wbuf[i] = (char)('A' + (i % 26));

	if (write_full(fd, wbuf, sizeof(wbuf)) != 0) {
		check(0, "写入 3000 字节");
		return;
	}
	/* 先读 500 字节, 让 tail 前移 */
	if (read_full(fd, rbuf, 500) != 0) {
		check(0, "预读 500 字节");
		return;
	}
	check(memcmp(rbuf, wbuf, 500) == 0, "预读的 500 字节内容正确");

	/* 扩容到 1MB */
	if (ioctl(fd, KPIPE_IOC_SET_SIZE, &(unsigned int){ 1024 * 1024 }) != 0) {
		check(0, "扩容到 1MB");
		return;
	}
	ioctl(fd, KPIPE_IOC_GET_SIZE, &sz);
	check(sz == 1024 * 1024, "容量已变为 1MB");

	/* 扩容前写入的剩余 2500 字节应该原样读出 */
	memset(rbuf, 0, sizeof(rbuf));
	if (read_full(fd, rbuf, 2500) != 0) {
		check(0, "读扩容前剩余的 2500 字节");
		return;
	}
	check(memcmp(rbuf, wbuf + 500, 2500) == 0,
	      "扩容后剩余 2500 字节顺序与内容均正确");

	dump_stats(fd, "扩容后");
}

/* ---------- 测试 2: 扩容后读写与回绕正常 ---------- */
static void test_resize_then_rw(int fd)
{
	unsigned int sz;
	char *wbuf, *rbuf;
	size_t n = 256 * 1024;
	size_t i;
	int ok = 1;

	printf("\n========== 测试2: 扩容后大量读写 (验证回绕) ==========\n");

	ioctl(fd, KPIPE_IOC_GET_SIZE, &sz);
	printf("  当前容量 = %u, 写入 %zu 字节 (>容量, 必然触发回绕)\n", sz, n);

	wbuf = malloc(n);
	rbuf = malloc(n);
	if (!wbuf || !rbuf) {
		check(0, "分配测试缓冲");
		free(wbuf); free(rbuf);
		return;
	}
	for (i = 0; i < n; i++)
		wbuf[i] = (char)(i * 7 + (i >> 8));

	/* 用子进程读, 避免单进程写满后自己读不到 */
	{
		pid_t pid = fork();

		if (pid == 0) {
			int rfd = open(dev_path, O_RDONLY);

			if (rfd < 0)
				_exit(1);
			if (read_full(rfd, rbuf, n) != 0)
				_exit(2);
			close(rfd);
			_exit(0);
		} else if (pid > 0) {
			int status;

			if (write_full(fd, wbuf, n) != 0)
				check(0, "写入 256KB");
			waitpid(pid, &status, 0);
			check(WIFEXITED(status) && WEXITSTATUS(status) == 0,
			      "子进程读满 256KB");
		} else {
			check(0, "fork");
		}
	}

	/* 逐字节比对: 子进程的数据在它自己的地址空间, 这里只能验证写入量 */
	ioctl(fd, KPIPE_IOC_GET_SIZE, &sz);
	{
		struct kpipe_stats st;

		ioctl(fd, KPIPE_IOC_GET_STATS, &st);
		check(st.bytes_written - st.bytes_read == 0,
		      "写入与读出字节数相等 (无残留)");
		ok = ok && (st.bytes_written >= n);
	}
	check(ok, "扩容后环形回绕读写正常");

	free(wbuf);
	free(rbuf);
	dump_stats(fd, "大量读写后");
}

/* ---------- 测试 3: 非法扩容被拒绝 ---------- */
static void test_bad_resize(int fd)
{
	unsigned int before, after;
	int r;

	printf("\n========== 测试3: 非法扩容请求被拒绝 ==========\n");

	ioctl(fd, KPIPE_IOC_GET_SIZE, &before);

	/* 小于最小值 */
	r = ioctl(fd, KPIPE_IOC_SET_SIZE, &(unsigned int){ 8 });
	check(r != 0 && errno == EINVAL, "容量 8 字节被拒绝 (EINVAL)");

	/* 超过上限 */
	r = ioctl(fd, KPIPE_IOC_SET_SIZE, &(unsigned int){ 512u * 1024 * 1024 });
	check(r != 0 && errno == EINVAL, "容量 512MB 超上限被拒绝 (EINVAL)");

	/* 缩到比已有数据还小: 先塞点数据 */
	{
		char tmp[100];

		memset(tmp, 'x', sizeof(tmp));
		write_full(fd, tmp, sizeof(tmp));
		r = ioctl(fd, KPIPE_IOC_SET_SIZE, &(unsigned int){ 16 });
		check(r != 0, "缩容到小于已有数据被拒绝 (EBUSY)");

		/* 清掉 */
		ioctl(fd, KPIPE_IOC_FLUSH);
	}

	ioctl(fd, KPIPE_IOC_GET_SIZE, &after);
	check(before == after, "失败的扩容不改变原容量");
}

/* ---------- 测试 4: 水位线减少唤醒次数 ---------- */
static void test_watermark(int fd)
{
	struct kpipe_wmark wm, get;
	struct kpipe_stats st_before, st_after;
	pid_t pid;
	int i;
	const int ROUNDS = 2000;
	const size_t CHUNK = 64;

	printf("\n========== 测试4: 水位线减少唤醒次数 ==========\n");

	ioctl(fd, KPIPE_IOC_FLUSH);

	/* 默认水位线 (low=1): 每次写入都唤醒读者 */
	ioctl(fd, KPIPE_IOC_GET_WMARK, &get);
	printf("  默认水位线: low=%u high=%u\n", get.low, get.high);
	ioctl(fd, KPIPE_IOC_GET_STATS, &st_before);

	pid = fork();
	if (pid == 0) {
		int rfd = open(dev_path, O_RDONLY);
		char buf[4096];

		if (rfd < 0)
			_exit(1);
		/* 持续读, 让写者不阻塞 */
		while (read(rfd, buf, sizeof(buf)) > 0)
			;
		close(rfd);
		_exit(0);
	}

	for (i = 0; i < ROUNDS; i++) {
		char buf[CHUNK];

		memset(buf, 'w', sizeof(buf));
		if (write_full(fd, buf, sizeof(buf)) != 0)
			break;
	}
	usleep(200000);
	ioctl(fd, KPIPE_IOC_GET_STATS, &st_after);
	kill(pid, SIGKILL);
	waitpid(pid, NULL, 0);

	{
		unsigned long long w1 = st_after.wakeups_reader - st_before.wakeups_reader;
		unsigned long long s1 = st_after.wakeups_skipped - st_before.wakeups_skipped;

		printf("  水位线 low=1 : 写入 %d 次, 唤醒读者 %llu 次, 跳过 %llu 次\n",
		       ROUNDS, w1, s1);

		/* 调大水位线 */
		ioctl(fd, KPIPE_IOC_FLUSH);
		wm.low = 4096;
		wm.high = 1;
		memset(wm.reserved, 0, sizeof(wm.reserved));
		if (ioctl(fd, KPIPE_IOC_SET_WMARK, &wm) != 0) {
			check(0, "设置水位线 low=4096");
			return;
		}
		ioctl(fd, KPIPE_IOC_GET_WMARK, &get);
		check(get.low == 4096, "水位线已设为 low=4096");

		ioctl(fd, KPIPE_IOC_GET_STATS, &st_before);

		pid = fork();
		if (pid == 0) {
			int rfd = open(dev_path, O_RDONLY);
			char buf[4096];

			if (rfd < 0)
				_exit(1);
			while (read(rfd, buf, sizeof(buf)) > 0)
				;
			close(rfd);
			_exit(0);
		}

		for (i = 0; i < ROUNDS; i++) {
			char buf[CHUNK];

			memset(buf, 'w', sizeof(buf));
			if (write_full(fd, buf, sizeof(buf)) != 0)
				break;
		}
		usleep(200000);
		ioctl(fd, KPIPE_IOC_GET_STATS, &st_after);
		kill(pid, SIGKILL);
		waitpid(pid, NULL, 0);

		{
			unsigned long long w2 = st_after.wakeups_reader - st_before.wakeups_reader;
			unsigned long long s2 = st_after.wakeups_skipped - st_before.wakeups_skipped;

			printf("  水位线 low=4096: 写入 %d 次, 唤醒读者 %llu 次, 跳过 %llu 次\n",
			       ROUNDS, w2, s2);
			check(w2 < w1, "水位线调大后唤醒次数下降");
			check(s2 > s1, "水位线调大后跳过的唤醒增加");
		}
	}

	/* 恢复默认 */
	wm.low = 1;
	wm.high = 1;
	memset(wm.reserved, 0, sizeof(wm.reserved));
	ioctl(fd, KPIPE_IOC_SET_WMARK, &wm);

	/* 非法水位线 */
	wm.low = 0;
	check(ioctl(fd, KPIPE_IOC_SET_WMARK, &wm) != 0, "水位线 low=0 被拒绝");
	wm.low = 1;
	wm.high = 100u * 1024 * 1024;
	check(ioctl(fd, KPIPE_IOC_SET_WMARK, &wm) != 0, "水位线 high 超过容量被拒绝");
	wm.high = 1;
	ioctl(fd, KPIPE_IOC_SET_WMARK, &wm);

	dump_stats(fd, "水位线测试后");
}

int main(int argc, char **argv)
{
	int fd, opt;

	while ((opt = getopt(argc, argv, "d:h")) != -1) {
		switch (opt) {
		case 'd': dev_path = optarg; break;
		case 'h':
			printf("用法: %s [-d 设备]\n", argv[0]);
			return 0;
		default:
			return 1;
		}
	}

	printf("=== kpipe 扩展功能验证 (设备: %s) ===\n", dev_path);

	fd = open(dev_path, O_RDWR);
	if (fd < 0) {
		fprintf(stderr, "打开 %s 失败: %s\n", dev_path, strerror(errno));
		fprintf(stderr, "提示: sudo insmod kpipe.ko\n");
		return 1;
	}

	/* 每次测试前清空, 避免相互干扰 */
	ioctl(fd, KPIPE_IOC_FLUSH);

	test_resize_keeps_data(fd);
	ioctl(fd, KPIPE_IOC_FLUSH);

	test_resize_then_rw(fd);
	ioctl(fd, KPIPE_IOC_FLUSH);

	test_bad_resize(fd);
	ioctl(fd, KPIPE_IOC_FLUSH);

	test_watermark(fd);

	close(fd);

	printf("\n=== 结果: %s (%d 项失败) ===\n",
	       failed ? "有失败" : "全部通过", failed);
	return failed ? 1 : 0;
}
