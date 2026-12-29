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

static void require(int ok, const char *what)
{
	if (!ok) {
		perror(what);
		exit(1);
	}
}

#define IO(cmd, ptr) require(ioctl(fd, KPIPE_IOC_##cmd, ptr) == 0, #cmd)

static void resize(int fd, unsigned int size)
{
	IO(SET_SIZE, &size);
}

static struct kpipe_stats stats(int fd)
{
	struct kpipe_stats st;
	IO(GET_STATS, &st);
	return st;
}

/* Test a real blocked syscall, with the peer remaining open throughout. */
static void blocked(int fd, int writer)
{
	char buf[8192] = {0};
	struct kpipe_stats before;
	int status, sleeping = 0;
	pid_t child;

	IO(FLUSH, 0);
	if (writer)
		require(!write_full(fd, buf, sizeof(buf)), "fill");
	before = stats(fd);
	child = fork();
	require(child >= 0, "fork");
	if (!child) {
		alarm(3);
		if (writer)
			_exit(write(fd, "x", 1) != 1);
		_exit(read(fd, buf, 1) != 1 || buf[0] != 'x');
	}
	for (int i = 0; i < 1000; i++) {
		struct kpipe_stats st = stats(fd);
		if (writer ? st.write_sleeps > before.write_sleeps :
			     st.read_sleeps > before.read_sleeps) {
			sleeping = 1;
			break;
		}
		usleep(1000);
	}
	check(sleeping, "peer reached blocking path");
	if (writer)
		check(read(fd, buf, 1) == 1 && buf[0] == 0, "high > 1 short read");
	else
		check(write(fd, "x", 1) == 1, "short write");
	require(waitpid(child, &status, 0) == child, "waitpid");
	check(WIFEXITED(status) && !WEXITSTATUS(status),
	      writer ? "deferred writer notification" : "deferred reader notification");
}

/* Fixed drain pattern isolates notification calls from scheduling noise. */
static unsigned long long batch(int fd, unsigned int low)
{
	struct kpipe_wmark wm = { .low = low, .high = 1 };
	struct kpipe_stats before, after;
	char data[4096], out[4096];

	IO(FLUSH, 0);
	IO(SET_WMARK, &wm);
	before = stats(fd);
	for (int i = 0; i < 32; i++) {
		memset(data, i, sizeof(data));
		for (int j = 0; j < 64; j++)
			require(write(fd, data + j * 64, 64) == 64, "chunk");
		require(!read_full(fd, out, sizeof(out)), "drain");
		check(!memcmp(out, data, sizeof(out)), "batch payload");
	}
	after = stats(fd);
	printf("low=%u calls=%llu skipped=%llu\n", low,
	       after.wakeups_reader - before.wakeups_reader,
	       after.wakeups_skipped - before.wakeups_skipped);
	return after.wakeups_reader - before.wakeups_reader;
}

int main(int argc, char **argv)
{
	struct kpipe_stats_v1 legacy;
	struct kpipe_wmark wm = { .low = 1, .high = 1 }, old;
	unsigned int original, avail;
	unsigned long long base;
	char buf[128], out[128];
	int fd;

	if (argc == 3 && !strcmp(argv[1], "-d"))
		dev_path = argv[2];
	else if (argc != 1)
		return 2;
	alarm(20);
	fd = open(dev_path, O_RDWR);
	require(fd >= 0, "open");
	IO(GET_SIZE, &original);
	IO(GET_WMARK, &old);
	IO(GET_AVAIL, &avail);
	if (avail || stats(fd).open_readers != 1 || stats(fd).open_writers != 1) {
		fprintf(stderr, "requires an idle, empty test device\n");
		return 2;
	}
	IO(GET_STATS_V1, &legacy);
	check(legacy.buf_size == original && sizeof(legacy) == 48, "v1 ABI");
	IO(SET_WMARK, &wm);
	IO(FLUSH, 0);
	resize(fd, 64);
	for (int i = 0; i < 128; i++)
		buf[i] = (char)i;
	require(!write_full(fd, buf, 60) && !read_full(fd, out, 48), "advance");
	require(!write_full(fd, buf + 60, 52), "wrap");
	check(ioctl(fd, KPIPE_IOC_SET_SIZE, &(unsigned){32}) == -1 &&
	      errno == EBUSY, "reject data loss");
	resize(fd, 1024 * 1024);
	check(!read_full(fd, out, 64) && !memcmp(out, buf + 48, 64), "wrapped resize");
	check(ioctl(fd, KPIPE_IOC_SET_SIZE, &(unsigned){8}) == -1 &&
	      errno == EINVAL, "minimum");
	check(ioctl(fd, KPIPE_IOC_SET_SIZE, &(unsigned){512u << 20}) == -1 &&
	      errno == EINVAL, "maximum");
	resize(fd, 8192);
	wm.low = wm.high = 4096;
	IO(SET_WMARK, &wm);
	check(ioctl(fd, KPIPE_IOC_SET_SIZE, &(unsigned){1024}) == -1 &&
	      errno == EBUSY && stats(fd).buf_size == 8192, "reject invalid shrink");
	check(ioctl(fd, KPIPE_IOC_SET_WMARK, &(struct kpipe_wmark){0}) == -1 &&
	      errno == EINVAL, "reject zero watermark");
	blocked(fd, 0);
	blocked(fd, 1);
	base = batch(fd, 1);
	check(batch(fd, 4096) < base, "fewer notification calls");
	resize(fd, original);
	IO(SET_WMARK, &old);
	close(fd);
	printf("kpipe_ext failures=%d\n", failed);
	return failed != 0;
}
