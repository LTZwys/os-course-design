/*
 * sfs.c - 简易文件系统 (课程设计 题目5, 用户态模拟文件系统)
 *
 * ================= 实现方式 =================
 * 用一个普通文件作为 "磁盘镜像", 在其上实现类 Unix 文件系统的完整结构:
 *
 *   +-----------+------------------+------------------+------------------+
 *   | 块 0      | 块 1             | 块 2             | 块 3..4          |
 *   | 超级块    | inode 位图       | 数据块位图       | inode 表         |
 *   +-----------+------------------+------------------+------------------+
 *   | 块 5      | 块 6 ...                                                    |
 *   | 根目录块  | 数据块 (文件内容)                                          |
 *   +-----------+------------------------------------------------------------+
 *
 * ================= 文件操作与底层存储结构的对应关系 =================
 *   创建文件 (touch)
 *     1. 在 inode 位图中分配一个 inode 号
 *     2. 初始化 inode 表中对应的 inode (mode/size/blocks 清零)
 *     3. 在根目录块中追加一个目录项 (ino + 文件名)
 *     -> 元数据落盘: inode 位图 + inode 表 + 目录块
 *
 *   写入文件 (write)
 *     1. 释放该 inode 已占用的数据块 (覆盖写时)
 *     2. 按需在数据块位图中分配块, 填入 inode.blocks[] (直接块)
 *     3. 超出直接块范围时, 分配一个间接块, 块内存储后续块号
 *     4. 更新 inode.size, 回写 inode 表
 *     -> 元数据落盘: 数据块位图 + 间接块 + inode 表
 *
 *   读取文件 (cat)
 *     1. 目录块中按文件名查找 inode 号
 *     2. 读 inode 表得到 size 与块列表
 *     3. 依次读取直接块与间接块指向的数据块
 *
 *   删除文件 (rm)
 *     1. 释放 inode 占用的所有数据块 (含间接块)
 *     2. 释放间接块本身
 *     3. 清除 inode 位图对应位, 清空 inode 表项
 *     4. 从目录块中删除目录项
 *     -> 元数据落盘: 数据块位图 + inode 位图 + inode 表 + 目录块
 *
 * ================= 支持的操作 =================
 *   format  格式化镜像
 *   ls      列目录           touch  创建空文件
 *   write   写入(覆盖/追加)  cat    读取输出
 *   rm      删除             stat   查看元数据
 *   df      空间使用         fsck   一致性检查
 *   shell   交互式命令行
 *
 * ================= 编译 =================
 *   gcc -O2 -Wall -o sfs sfs.c
 */

#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <errno.h>
#include <time.h>
#include <unistd.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <linux/fs.h>
#include <sys/ioctl.h>
#include <sys/sysmacros.h>
#include <sys/file.h>
#include <locale.h>
#include <wchar.h>

/* ================= 常量定义 ================= */
#define SFS_MAGIC        0x53465331u	/* "SFS1" */
#undef BLOCK_SIZE
#define BLOCK_SIZE       4096
#define TOTAL_BLOCKS     4096		/* 镜像大小 16 MB */
#define INODE_COUNT      128
#define INODE_SIZE       64
#define NAME_LEN         28
#define DIRENT_SIZE      32
#define MAX_DIRECT       10
#define INDIRECT_ENTRIES (BLOCK_SIZE / 4)	/* 1024 */
#define ROOT_INO         0

/* 布局 */
#define BLK_SUPER        0
#define BLK_INODE_BMP    1
#define BLK_BLOCK_BMP    2
#define BLK_INODE_TABLE  3
#define INODE_TABLE_BLKS ((INODE_COUNT * INODE_SIZE + BLOCK_SIZE - 1) / BLOCK_SIZE)
#define BLK_ROOT_DIR     (BLK_INODE_TABLE + INODE_TABLE_BLKS)
#define BLK_DATA_START   (BLK_ROOT_DIR + 1)

/* inode 模式 */
#define SFS_FREE 0
#define SFS_FILE 1
#define SFS_DIR  2

/* ================= 磁盘结构 ================= */
struct sfs_super {
	uint32_t magic;
	uint32_t block_size;
	uint32_t total_blocks;
	uint32_t inode_count;
	uint32_t blk_inode_bmp;
	uint32_t blk_block_bmp;
	uint32_t blk_inode_table;
	uint32_t inode_table_blks;
	uint32_t blk_root_dir;
	uint32_t blk_data_start;
	uint32_t root_ino;
	uint32_t free_blocks;
	uint32_t free_inodes;
	uint32_t reserved[BLOCK_SIZE / 4 - 13];
};

/* inode: 恰好 64 字节 */
struct sfs_inode {
	uint32_t mode;			/* SFS_FREE / SFS_FILE / SFS_DIR */
	uint32_t size;			/* 文件字节数 */
	uint32_t blocks[MAX_DIRECT];	/* 直接块号, 0 表示未分配 */
	uint32_t indirect;		/* 一级间接块号, 0 表示未分配 */
	uint32_t ctime;
	uint32_t mtime;
	uint32_t nlink;
};

struct sfs_dirent {
	uint32_t ino;			/* 0 表示空项 */
	char name[NAME_LEN];
};

/* ================= 运行时结构 ================= */
struct sfs {
	FILE *fp;
	char *path;
	struct sfs_super sb;
	uint8_t inode_bmp[INODE_COUNT / 8 + 1];
	uint8_t block_bmp[TOTAL_BLOCKS / 8 + 1];
	int dirty;
};

/* ================= 错误输出 ================= */
static void die(const char *msg)
{
	fprintf(stderr, "错误: %s\n", msg);
	exit(1);
}

static void die_errno(const char *msg)
{
	fprintf(stderr, "错误: %s: %s\n", msg, strerror(errno));
	exit(1);
}

/* ================= 位图操作 ================= */
static int bmp_test(const uint8_t *bmp, uint32_t i)
{
	return (bmp[i / 8] >> (i % 8)) & 1;
}

static void bmp_set(uint8_t *bmp, uint32_t i)
{
	bmp[i / 8] |= (uint8_t)(1u << (i % 8));
}

static void bmp_clear(uint8_t *bmp, uint32_t i)
{
	bmp[i / 8] &= (uint8_t)~(1u << (i % 8));
}

/* ================= 块读写 ================= */
static void blk_read(struct sfs *fs, uint32_t blk, void *buf)
{
	if (blk >= TOTAL_BLOCKS) die("逻辑块越界");
	if (fseek(fs->fp, (long)blk * BLOCK_SIZE, SEEK_SET) != 0)
		die_errno("fseek 读块");
	if (fread(buf, 1, BLOCK_SIZE, fs->fp) != BLOCK_SIZE) {
		if (ferror(fs->fp))
			die_errno("fread 读块");
		die("块读取不完整");
	}
}

static void blk_write(struct sfs *fs, uint32_t blk, const void *buf)
{
	if (blk >= TOTAL_BLOCKS) die("逻辑块越界");
	if (fseek(fs->fp, (long)blk * BLOCK_SIZE, SEEK_SET) != 0)
		die_errno("fseek 写块");
	if (fwrite(buf, 1, BLOCK_SIZE, fs->fp) != BLOCK_SIZE)
		die_errno("fwrite 写块");
	fs->dirty = 1;
}

/* ================= inode 读写 ================= */
static void inode_read(struct sfs *fs, uint32_t ino, struct sfs_inode *out)
{
	uint8_t buf[BLOCK_SIZE];
	uint32_t blk = fs->sb.blk_inode_table + (ino * INODE_SIZE) / BLOCK_SIZE;
	uint32_t off = (ino * INODE_SIZE) % BLOCK_SIZE;

	if (ino >= fs->sb.inode_count)
		die("inode 号越界");

	blk_read(fs, blk, buf);
	memcpy(out, buf + off, INODE_SIZE);
}

static void inode_write(struct sfs *fs, uint32_t ino, const struct sfs_inode *in)
{
	uint8_t buf[BLOCK_SIZE];
	uint32_t blk = fs->sb.blk_inode_table + (ino * INODE_SIZE) / BLOCK_SIZE;
	uint32_t off = (ino * INODE_SIZE) % BLOCK_SIZE;

	if (ino >= fs->sb.inode_count)
		die("inode 号越界");

	blk_read(fs, blk, buf);
	memcpy(buf + off, in, INODE_SIZE);
	blk_write(fs, blk, buf);
}

/* ================= 位图分配 ================= */
static int alloc_inode(struct sfs *fs)
{
	for (uint32_t i = 0; i < fs->sb.inode_count; i++) {
		if (!bmp_test(fs->inode_bmp, i)) {
			bmp_set(fs->inode_bmp, i);
			fs->sb.free_inodes--;
			return (int)i;
		}
	}
	return -1;	/* 无空闲 inode */
}

static void free_inode(struct sfs *fs, uint32_t ino)
{
	if (bmp_test(fs->inode_bmp, ino)) {
		bmp_clear(fs->inode_bmp, ino);
		fs->sb.free_inodes++;
	}
}

static int alloc_block(struct sfs *fs)
{
	for (uint32_t i = fs->sb.blk_data_start; i < fs->sb.total_blocks; i++) {
		if (!bmp_test(fs->block_bmp, i)) {
			bmp_set(fs->block_bmp, i);
			fs->sb.free_blocks--;
			return (int)i;
		}
	}
	return -1;	/* 磁盘已满 */
}

static void free_block(struct sfs *fs, uint32_t blk)
{
	if (blk >= fs->sb.blk_data_start && bmp_test(fs->block_bmp, blk)) {
		bmp_clear(fs->block_bmp, blk);
		fs->sb.free_blocks++;
	}
}

/* ================= 目录操作 ================= */
static void dir_load(struct sfs *fs, struct sfs_dirent *dirs, int *count)
{
	uint8_t buf[BLOCK_SIZE];
	int n = 0;

	blk_read(fs, fs->sb.blk_root_dir, buf);
	memcpy(dirs, buf, BLOCK_SIZE);

	for (int i = 0; i < (int)(BLOCK_SIZE / DIRENT_SIZE); i++)
		if (dirs[i].ino != 0)
			n++;
	*count = n;
}

static void dir_store(struct sfs *fs, struct sfs_dirent *dirs)
{
	uint8_t buf[BLOCK_SIZE];

	memset(buf, 0, BLOCK_SIZE);
	memcpy(buf, dirs, BLOCK_SIZE);
	blk_write(fs, fs->sb.blk_root_dir, buf);
}

/* 按文件名查找, 返回 inode 号, 未找到返回 -1 */
static int dir_find(struct sfs *fs, const char *name)
{
	struct sfs_dirent dirs[BLOCK_SIZE / DIRENT_SIZE];
	int count;

	dir_load(fs, dirs, &count);
	for (size_t i = 0; i < BLOCK_SIZE / DIRENT_SIZE; i++)
		if (dirs[i].ino != 0 && strncmp(dirs[i].name, name, NAME_LEN) == 0)
			return (int)dirs[i].ino;
	return -1;
}

/* 添加目录项 */
static int dir_add(struct sfs *fs, const char *name, uint32_t ino)
{
	struct sfs_dirent dirs[BLOCK_SIZE / DIRENT_SIZE];
	int count;

	dir_load(fs, dirs, &count);

	for (size_t i = 0; i < BLOCK_SIZE / DIRENT_SIZE; i++) {
		if (dirs[i].ino == 0) {
			dirs[i].ino = ino;
			memset(dirs[i].name, 0, NAME_LEN);
			strncpy(dirs[i].name, name, NAME_LEN - 1);
			dir_store(fs, dirs);
			return 0;
		}
	}
	return -1;	/* 目录已满 */
}

/* 删除目录项 */
static int dir_remove(struct sfs *fs, const char *name)
{
	struct sfs_dirent dirs[BLOCK_SIZE / DIRENT_SIZE];
	int count;

	dir_load(fs, dirs, &count);
	for (size_t i = 0; i < BLOCK_SIZE / DIRENT_SIZE; i++) {
		if (dirs[i].ino != 0 && strncmp(dirs[i].name, name, NAME_LEN) == 0) {
			memset(&dirs[i], 0, DIRENT_SIZE);
			dir_store(fs, dirs);
			return 0;
		}
	}
	return -1;
}

/* ================= 文件名合法性检查 ================= */
static void check_name(const char *name)
{
	if (!name || !*name)
		die("文件名不能为空");
	if (strlen(name) >= NAME_LEN) {
		fprintf(stderr, "错误: 文件名过长 (最多 %d 字节)\n", NAME_LEN - 1);
		exit(1);
	}
	if (strchr(name, '/')) {
		fprintf(stderr, "错误: 文件名不能包含 '/'\n");
		exit(1);
	}
	if (strcmp(name, ".") == 0 || strcmp(name, "..") == 0) {
		fprintf(stderr, "错误: 文件名不能是 . 或 ..\n");
		exit(1);
	}
}

/* ================= 文件数据块管理 ================= */

/* 释放 inode 占用的全部数据块 (含间接块) */
static void file_free_blocks(struct sfs *fs, struct sfs_inode *in)
{
	uint32_t ibuf[INDIRECT_ENTRIES];

	for (int i = 0; i < MAX_DIRECT; i++) {
		if (in->blocks[i]) {
			free_block(fs, in->blocks[i]);
			in->blocks[i] = 0;
		}
	}

	if (in->indirect) {
		blk_read(fs, in->indirect, ibuf);
		for (uint32_t i = 0; i < INDIRECT_ENTRIES; i++)
			if (ibuf[i])
				free_block(fs, ibuf[i]);
		free_block(fs, in->indirect);
		in->indirect = 0;
	}

	in->size = 0;
}

/* 读取文件全部内容 */
static uint8_t *file_read_all(struct sfs *fs, struct sfs_inode *in, size_t *out_len)
{
	uint8_t *data;
	size_t off = 0;
	uint32_t ibuf[INDIRECT_ENTRIES];
	uint8_t bbuf[BLOCK_SIZE];

	*out_len = in->size;
	if (in->size == 0)
		return NULL;

	data = malloc(in->size);
	if (!data)
		die("malloc 失败");

	/* 直接块 */
	for (int i = 0; i < MAX_DIRECT && off < in->size; i++) {
		size_t n = in->size - off;

		if (n > BLOCK_SIZE)
			n = BLOCK_SIZE;
		if (in->blocks[i] == 0)
			break;
		blk_read(fs, in->blocks[i], bbuf);
		memcpy(data + off, bbuf, n);
		off += n;
	}

	/* 间接块 */
	if (off < in->size && in->indirect) {
		blk_read(fs, in->indirect, ibuf);
		for (uint32_t i = 0; i < INDIRECT_ENTRIES && off < in->size; i++) {
			size_t n = in->size - off;

			if (n > BLOCK_SIZE)
				n = BLOCK_SIZE;
			if (ibuf[i] == 0)
				break;
			blk_read(fs, ibuf[i], bbuf);
			memcpy(data + off, bbuf, n);
			off += n;
		}
	}

	return data;
}

/* 写入文件内容 (覆盖)
 * 返回值:
 *   0  全部写入成功
 *   1  部分写入 (磁盘空间不足 / 超过单文件上限)。
 *      此时 inode 已按"实际写入的字节数"更新, 调用方**必须**持久化 inode,
 *      否则数据块位图与 inode 不一致, fsck 会报块泄漏。
 *  -1  硬错误
 */
static int file_write_all(struct sfs *fs, struct sfs_inode *in,
			  const uint8_t *data, size_t len)
{
	uint32_t ibuf[INDIRECT_ENTRIES];
	uint8_t bbuf[BLOCK_SIZE];
	size_t off = 0;
	int bi = 0;			/* 当前直接块下标 */
	uint32_t ii = 0;		/* 当前间接块内下标 */
	int need_indirect = 0;

	/* 先释放旧块 */
	file_free_blocks(fs, in);

	if (len == 0) {
		in->size = 0;
		return 0;
	}

	/* 直接块 */
	while (off < len && bi < MAX_DIRECT) {
		int blk = alloc_block(fs);
		size_t n = len - off;

		if (blk < 0)
			goto enospc;
		if (n > BLOCK_SIZE)
			n = BLOCK_SIZE;

		memset(bbuf, 0, BLOCK_SIZE);
		memcpy(bbuf, data + off, n);
		blk_write(fs, (uint32_t)blk, bbuf);

		in->blocks[bi++] = (uint32_t)blk;
		off += n;
	}

	/* 间接块 */
	if (off < len) {
		int iblk = alloc_block(fs);

		if (iblk < 0)
			goto enospc;
		in->indirect = (uint32_t)iblk;
		memset(ibuf, 0, sizeof(ibuf));

		while (off < len && ii < INDIRECT_ENTRIES) {
			int blk = alloc_block(fs);
			size_t n = len - off;

			if (blk < 0) {
				blk_write(fs, in->indirect, ibuf);
				goto enospc;
			}
			if (n > BLOCK_SIZE)
				n = BLOCK_SIZE;

			memset(bbuf, 0, BLOCK_SIZE);
			memcpy(bbuf, data + off, n);
			blk_write(fs, (uint32_t)blk, bbuf);

			ibuf[ii++] = (uint32_t)blk;
			off += n;
		}

		blk_write(fs, in->indirect, ibuf);
		need_indirect = 1;
	}

	if (off < len) {
		/*
		 * 超过单文件上限: 保留已写入的部分, 让 位图/inode/目录项 保持一致,
		 * 不能直接 return -1 (那会导致已分配的数据块泄漏)。
		 */
		fprintf(stderr, "错误: 文件超过单文件上限 (最大 %lu 字节), "
			"仅写入 %zu / %zu 字节\n",
			(unsigned long)((MAX_DIRECT + INDIRECT_ENTRIES) * BLOCK_SIZE),
			off, len);
		in->size = (uint32_t)off;
		in->mtime = (uint32_t)time(NULL);
		return 1;
	}

	in->size = (uint32_t)len;
	in->mtime = (uint32_t)time(NULL);
	(void)need_indirect;
	return 0;

enospc:
	/*
	 * 磁盘空间不足: 同样保留已写入的部分并按实际字节数更新 inode,
	 * 由调用方持久化, 保证 fsck 一致 (不产生块泄漏)。
	 */
	fprintf(stderr, "错误: 磁盘空间不足, 仅写入 %zu / %zu 字节\n", off, len);
	in->size = (uint32_t)off;
	in->mtime = (uint32_t)time(NULL);
	return 1;
}

/* ================= 镜像打开/关闭 ================= */
static void sfs_write_meta(struct sfs *fs)
{
	uint8_t buf[BLOCK_SIZE];

	/* 超级块 */
	memset(buf, 0, BLOCK_SIZE);
	memcpy(buf, &fs->sb, sizeof(fs->sb));
	blk_write(fs, BLK_SUPER, buf);

	/* inode 位图 */
	memset(buf, 0, BLOCK_SIZE);
	memcpy(buf, fs->inode_bmp, sizeof(fs->inode_bmp));
	blk_write(fs, fs->sb.blk_inode_bmp, buf);

	/* 数据块位图 */
	memset(buf, 0, BLOCK_SIZE);
	memcpy(buf, fs->block_bmp, sizeof(fs->block_bmp));
	blk_write(fs, fs->sb.blk_block_bmp, buf);
}

/* One layout, two backends. Never resize a block device. */
static FILE *backend(const char *path, int format)
{
	const int ram = !strcmp(path, "/dev/osram0");
	const off_t bytes = (off_t)TOTAL_BLOCKS * BLOCK_SIZE;
	struct stat st;
	int flags = O_RDWR | O_NOFOLLOW | O_CLOEXEC;
	if (ram) flags |= O_EXCL;
	else if (format) flags |= O_CREAT | O_EXCL;
	int fd = open(path, flags, 0600);
	if (fd < 0 || fstat(fd, &st) || flock(fd, LOCK_EX | LOCK_NB))
		die_errno("打开独占 SFS 后端");
	if (ram) {
		unsigned int maj, min;
		unsigned long long capacity;
		FILE *info = fopen("/sys/block/osram0/dev", "r");
		if (!info || fscanf(info, "%u:%u", &maj, &min) != 2 ||
		    !S_ISBLK(st.st_mode) || st.st_rdev != makedev(maj,min) ||
		    access("/sys/module/osram", F_OK) || ioctl(fd, BLKGETSIZE64, &capacity) ||
		    capacity != 320ULL * 1024 * 1024)
			die("拒绝未知设备或容量");
		fclose(info);
		if (format) {
			char buf[BLOCK_SIZE], zero[BLOCK_SIZE] = {0};
			for (off_t off = 0; off < bytes; off += BLOCK_SIZE)
				if (pread(fd, buf, sizeof(buf), off) != BLOCK_SIZE ||
				    memcmp(buf, zero, sizeof(buf))) die("SFS 区域已有数据");
		}
	} else {
		if (!S_ISREG(st.st_mode)) die("只接受普通镜像或 /dev/osram0");
		if (format && ftruncate(fd, bytes)) die_errno("创建镜像");
		if (!format && st.st_size != bytes) die("镜像长度错误");
	}
	FILE *fp = fdopen(fd, "r+b");
	if (!fp) die_errno("fdopen");
	return fp;
}

static struct sfs *sfs_open(const char *path, int create)
{
	struct sfs *fs = calloc(1, sizeof(*fs));
	uint8_t buf[BLOCK_SIZE];

	if (!fs)
		die("malloc 失败");

	fs->path = strdup(path);
	fs->fp = backend(path, create);
	if (!fs->fp) {
		free(fs->path);
		free(fs);
		die_errno("打开镜像文件");
	}

	blk_read(fs, BLK_SUPER, buf);
	memcpy(&fs->sb, buf, sizeof(fs->sb));

	if (fs->sb.magic != SFS_MAGIC || fs->sb.block_size != BLOCK_SIZE ||
	    fs->sb.total_blocks != TOTAL_BLOCKS || fs->sb.inode_count != INODE_COUNT ||
	    fs->sb.blk_inode_bmp != BLK_INODE_BMP || fs->sb.blk_block_bmp != BLK_BLOCK_BMP ||
	    fs->sb.blk_inode_table != BLK_INODE_TABLE || fs->sb.blk_root_dir != BLK_ROOT_DIR ||
	    fs->sb.blk_data_start != BLK_DATA_START) {
		fprintf(stderr, "错误: %s 不是有效的 SFS 镜像 (magic=0x%08x)\n",
			path, fs->sb.magic);
		fprintf(stderr, "提示: 请先执行  sfs format %s\n", path);
		exit(1);
	}

	blk_read(fs, fs->sb.blk_inode_bmp, buf);
	memcpy(fs->inode_bmp, buf, sizeof(fs->inode_bmp));
	blk_read(fs, fs->sb.blk_block_bmp, buf);
	memcpy(fs->block_bmp, buf, sizeof(fs->block_bmp));

	return fs;
}

static void sfs_close(struct sfs *fs)
{
	if (fs->dirty) {
		sfs_write_meta(fs);
		if (fflush(fs->fp) || fsync(fileno(fs->fp))) die_errno("同步后端");
	}
	if (fclose(fs->fp)) die_errno("关闭后端");
	free(fs->path);
	free(fs);
}

/* ================= 命令实现 ================= */

/* format: 格式化镜像 */
static void cmd_format(const char *path)
{
	FILE *fp;
	struct sfs *fs;
	uint8_t buf[BLOCK_SIZE];
	struct sfs_inode ino;
	struct sfs_dirent dirs[BLOCK_SIZE / DIRENT_SIZE];

	fp = backend(path, 1);
	fs = calloc(1, sizeof(*fs));
	if (!fs) die("malloc 失败");
	fs->path = strdup(path);
	fs->fp = fp;
	if (!fs->fp)
		die_errno("重新打开镜像");

	/* 超级块 */
	memset(&fs->sb, 0, sizeof(fs->sb));
	fs->sb.magic = SFS_MAGIC;
	fs->sb.block_size = BLOCK_SIZE;
	fs->sb.total_blocks = TOTAL_BLOCKS;
	fs->sb.inode_count = INODE_COUNT;
	fs->sb.blk_inode_bmp = BLK_INODE_BMP;
	fs->sb.blk_block_bmp = BLK_BLOCK_BMP;
	fs->sb.blk_inode_table = BLK_INODE_TABLE;
	fs->sb.inode_table_blks = INODE_TABLE_BLKS;
	fs->sb.blk_root_dir = BLK_ROOT_DIR;
	fs->sb.blk_data_start = BLK_DATA_START;
	fs->sb.root_ino = ROOT_INO;
	fs->sb.free_inodes = INODE_COUNT;
	fs->sb.free_blocks = TOTAL_BLOCKS - BLK_DATA_START;

	/* 位图: 标记元数据块为已占用 */
	memset(fs->inode_bmp, 0, sizeof(fs->inode_bmp));
	memset(fs->block_bmp, 0, sizeof(fs->block_bmp));
	for (uint32_t i = 0; i < BLK_DATA_START; i++)
		bmp_set(fs->block_bmp, i);

	/* inode 表清零 */
	memset(buf, 0, BLOCK_SIZE);
	for (uint32_t i = 0; i < INODE_TABLE_BLKS; i++)
		blk_write(fs, BLK_INODE_TABLE + i, buf);

	/* 根目录 inode */
	memset(&ino, 0, sizeof(ino));
	ino.mode = SFS_DIR;
	ino.size = 0;
	ino.blocks[0] = BLK_ROOT_DIR;
	ino.ctime = ino.mtime = (uint32_t)time(NULL);
	ino.nlink = 1;
	inode_write(fs, ROOT_INO, &ino);
	bmp_set(fs->inode_bmp, ROOT_INO);
	fs->sb.free_inodes--;

	/* 根目录块清空 */
	memset(dirs, 0, sizeof(dirs));
	dir_store(fs, dirs);

	sfs_write_meta(fs);
	if (fflush(fs->fp) || fsync(fileno(fs->fp))) die_errno("同步后端");
	if (fclose(fs->fp)) die_errno("关闭后端");
	free(fs->path);
	free(fs);

	printf("格式化完成: %s\n", path);
	printf("  块大小    : %d 字节\n", BLOCK_SIZE);
	printf("  总块数    : %d (镜像 %.1f MB)\n",
	       TOTAL_BLOCKS, (double)TOTAL_BLOCKS * BLOCK_SIZE / 1024 / 1024);
	printf("  inode 数  : %d\n", INODE_COUNT);
	printf("  布局      : 超级块=%d inode位图=%d 块位图=%d inode表=%d~%d "
	       "根目录=%d 数据块=%d~%d\n",
	       BLK_SUPER, BLK_INODE_BMP, BLK_BLOCK_BMP,
	       BLK_INODE_TABLE, BLK_INODE_TABLE + INODE_TABLE_BLKS - 1,
	       BLK_ROOT_DIR, BLK_DATA_START, TOTAL_BLOCKS - 1);
	printf("  单文件上限: %lu 字节 (直接块 %d + 间接块 %d)\n",
	       (unsigned long)((MAX_DIRECT + INDIRECT_ENTRIES) * BLOCK_SIZE),
	       MAX_DIRECT, INDIRECT_ENTRIES);
}

/* printf 的 %s 按字节填充，终端中的汉字通常占两列。 */
static int name_columns(const char *name)
{
	mbstate_t state = {0};
	int columns = 0;

	while (*name) {
		wchar_t ch;
		size_t n = mbrtowc(&ch, name, MB_CUR_MAX, &state);
		if (n == (size_t)-1 || n == (size_t)-2) {
			memset(&state, 0, sizeof(state));
			name++;
			columns++;
			continue;
		}
		int width = wcwidth(ch);
		columns += width < 0 ? 1 : width;
		name += n;
	}
	return columns;
}

/* ls: 列目录 */
static void cmd_ls(const char *path)
{
	struct sfs *fs = sfs_open(path, 0);
	struct sfs_dirent dirs[BLOCK_SIZE / DIRENT_SIZE];
	int count, width = 12;

	dir_load(fs, dirs, &count);

	setlocale(LC_CTYPE, "C.UTF-8");
	for (size_t i = 0; i < BLOCK_SIZE / DIRENT_SIZE; i++) {
		if (dirs[i].ino) {
			int cols = name_columns(dirs[i].name);
			if (cols > width)
				width = cols;
		}
	}
	printf("inode  文件名%*s  大小(B)  块数  修改时间\n",
	       width - name_columns("文件名"), "");

	for (size_t i = 0; i < BLOCK_SIZE / DIRENT_SIZE; i++) {
		struct sfs_inode ino;
		char tbuf[32];
		time_t t;
		int nblk = 0;

		if (dirs[i].ino == 0)
			continue;

		inode_read(fs, dirs[i].ino, &ino);
		for (int k = 0; k < MAX_DIRECT; k++)
			if (ino.blocks[k])
				nblk++;
		if (ino.indirect)
			nblk++;	/* 简化: 只统计间接块本身 */

		t = (time_t)ino.mtime;
		strftime(tbuf, sizeof(tbuf), "%Y-%m-%d %H:%M:%S", localtime(&t));

		printf("%-5u  %s%*s  %7u  %4d  %s\n", dirs[i].ino, dirs[i].name,
		       width - name_columns(dirs[i].name), "", ino.size, nblk, tbuf);
	}

	printf("\n共 %d 个文件\n", count);
	sfs_close(fs);
}

/* touch: 创建空文件 */
static void cmd_touch(const char *path, const char *name)
{
	struct sfs *fs;
	struct sfs_inode ino;
	int ino_num;

	check_name(name);

	fs = sfs_open(path, 0);

	if (dir_find(fs, name) >= 0) {
		fprintf(stderr, "错误: 文件 '%s' 已存在 (EEXIST)\n", name);
		sfs_close(fs);
		exit(1);
	}

	ino_num = alloc_inode(fs);
	if (ino_num < 0) {
		fprintf(stderr, "错误: inode 已用尽 (ENOSPC)\n");
		sfs_close(fs);
		exit(1);
	}

	memset(&ino, 0, sizeof(ino));
	ino.mode = SFS_FILE;
	ino.size = 0;
	ino.ctime = ino.mtime = (uint32_t)time(NULL);
	ino.nlink = 1;
	inode_write(fs, (uint32_t)ino_num, &ino);

	if (dir_add(fs, name, (uint32_t)ino_num) < 0) {
		free_inode(fs, (uint32_t)ino_num);
		fprintf(stderr, "错误: 目录已满 (ENOSPC)\n");
		sfs_close(fs);
		exit(1);
	}

	printf("已创建文件 '%s' (inode=%d)\n", name, ino_num);
	sfs_close(fs);
}

/* write: 写入文件 (覆盖或追加) */
static void cmd_write(const char *path, const char *name, int append,
		      const char *src)
{
	struct sfs *fs;
	struct sfs_inode ino;
	int ino_num;
	uint8_t *data = NULL;
	size_t len = 0;
	uint8_t *final = NULL;
	size_t final_len;

	check_name(name);

	/* 读取输入数据 */
	if (!src || strcmp(src, "-") == 0) {
		size_t cap = 65536;

		data = malloc(cap);
		if (!data)
			die("malloc 失败");
		for (;;) {
			size_t n = fread(data + len, 1, cap - len, stdin);

			len += n;
			if (len < cap)
				break;
			cap *= 2;
			data = realloc(data, cap);
			if (!data)
				die("realloc 失败");
		}
	} else {
		FILE *fp = fopen(src, "rb");
		long sz;

		if (!fp)
			die_errno("打开输入文件");
		fseek(fp, 0, SEEK_END);
		sz = ftell(fp);
		fseek(fp, 0, SEEK_SET);
		if (sz < 0)
			die_errno("ftell");
		len = (size_t)sz;
		data = malloc(len ? len : 1);
		if (!data)
			die("malloc 失败");
		if (len && fread(data, 1, len, fp) != len)
			die_errno("读取输入文件");
		fclose(fp);
	}

	fs = sfs_open(path, 0);

	ino_num = dir_find(fs, name);
	if (ino_num < 0) {
		/* 文件不存在时自动创建 */
		ino_num = alloc_inode(fs);
		if (ino_num < 0) {
			fprintf(stderr, "错误: inode 已用尽 (ENOSPC)\n");
			free(data);
			sfs_close(fs);
			exit(1);
		}
		memset(&ino, 0, sizeof(ino));
		ino.mode = SFS_FILE;
		ino.ctime = (uint32_t)time(NULL);
		ino.nlink = 1;
		inode_write(fs, (uint32_t)ino_num, &ino);
		if (dir_add(fs, name, (uint32_t)ino_num) < 0) {
			free_inode(fs, (uint32_t)ino_num);
			fprintf(stderr, "错误: 目录已满 (ENOSPC)\n");
			free(data);
			sfs_close(fs);
			exit(1);
		}
		printf("文件 '%s' 不存在, 已自动创建 (inode=%d)\n", name, ino_num);
	} else {
		inode_read(fs, (uint32_t)ino_num, &ino);
	}

	if (append && ino.size > 0) {
		/* 追加: 先读出原内容拼接 */
		size_t old_len = 0;
		uint8_t *old = file_read_all(fs, &ino, &old_len);

		final_len = old_len + len;
		final = malloc(final_len ? final_len : 1);
		if (!final)
			die("malloc 失败");
		if (old_len)
			memcpy(final, old, old_len);
		memcpy(final + old_len, data, len);
		free(old);
		free(data);
	} else {
		final = data;
		final_len = len;
	}

	{
		int rc = file_write_all(fs, &ino, final, final_len);

		if (rc < 0) {
			free(final);
			sfs_close(fs);
			exit(1);
		}

		/*
		 * 无论全部写入还是部分写入, 都必须持久化 inode。
		 * 否则数据块位图已标记占用, 而 inode 里没有这些块 -> fsck 报块泄漏。
		 */
		inode_write(fs, (uint32_t)ino_num, &ino);

		if (rc == 1) {
			printf("注意: '%s' 仅写入 %u / %zu 字节 (空间不足或超过单文件上限), "
			       "元数据保持一致\n", name, ino.size, final_len);
			free(final);
			sfs_close(fs);
			exit(1);
		}
	}

	printf("已%s %zu 字节到 '%s' (inode=%d, 文件大小=%u)\n",
	       append ? "追加" : "写入", final_len, name, ino_num, ino.size);

	free(final);
	sfs_close(fs);
}

/* cat: 读取文件输出到 stdout */
static void cmd_cat(const char *path, const char *name)
{
	struct sfs *fs;
	struct sfs_inode ino;
	int ino_num;
	uint8_t *data;
	size_t len;

	check_name(name);

	fs = sfs_open(path, 0);

	ino_num = dir_find(fs, name);
	if (ino_num < 0) {
		fprintf(stderr, "错误: 文件 '%s' 不存在 (ENOENT)\n", name);
		sfs_close(fs);
		exit(1);
	}

	inode_read(fs, (uint32_t)ino_num, &ino);
	data = file_read_all(fs, &ino, &len);

	if (data && len)
		fwrite(data, 1, len, stdout);

	free(data);
	sfs_close(fs);
}

/* rm: 删除文件 */
static void cmd_rm(const char *path, const char *name)
{
	struct sfs *fs;
	struct sfs_inode ino;
	int ino_num;

	check_name(name);

	fs = sfs_open(path, 0);

	ino_num = dir_find(fs, name);
	if (ino_num < 0) {
		fprintf(stderr, "错误: 文件 '%s' 不存在 (ENOENT)\n", name);
		sfs_close(fs);
		exit(1);
	}

	inode_read(fs, (uint32_t)ino_num, &ino);

	/* 释放数据块 -> 清除 inode -> 删除目录项 */
	file_free_blocks(fs, &ino);
	memset(&ino, 0, sizeof(ino));
	inode_write(fs, (uint32_t)ino_num, &ino);
	free_inode(fs, (uint32_t)ino_num);
	dir_remove(fs, name);

	printf("已删除文件 '%s' (inode=%d 已释放)\n", name, ino_num);
	sfs_close(fs);
}

/* stat: 查看元数据 */
static void cmd_stat(const char *path, const char *name)
{
	struct sfs *fs;
	struct sfs_inode ino;
	int ino_num;
	char tbuf[32];
	time_t t;

	check_name(name);

	fs = sfs_open(path, 0);

	ino_num = dir_find(fs, name);
	if (ino_num < 0) {
		fprintf(stderr, "错误: 文件 '%s' 不存在 (ENOENT)\n", name);
		sfs_close(fs);
		exit(1);
	}

	inode_read(fs, (uint32_t)ino_num, &ino);

	printf("文件: %s\n", name);
	printf("  inode 号   : %d\n", ino_num);
	printf("  类型       : %s\n", ino.mode == SFS_DIR ? "目录" : "普通文件");
	printf("  大小       : %u 字节\n", ino.size);
	printf("  占用块数   : %d\n", (int)((ino.size + BLOCK_SIZE - 1) / BLOCK_SIZE));

	printf("  直接块     :");
	for (int i = 0; i < MAX_DIRECT; i++)
		if (ino.blocks[i])
			printf(" %u", ino.blocks[i]);
	printf("%s\n", ino.blocks[0] ? "" : " (无)");

	printf("  间接块     : %s\n", ino.indirect ? "有" : "无");
	if (ino.indirect) {
		uint32_t ibuf[INDIRECT_ENTRIES];
		int n = 0;

		blk_read(fs, ino.indirect, ibuf);
		printf("  间接块内容 :");
		for (uint32_t i = 0; i < INDIRECT_ENTRIES && n < 16; i++)
			if (ibuf[i]) {
				printf(" %u", ibuf[i]);
				n++;
			}
		printf("%s\n", n ? "" : " (空)");
	}

	t = (time_t)ino.ctime;
	strftime(tbuf, sizeof(tbuf), "%Y-%m-%d %H:%M:%S", localtime(&t));
	printf("  创建时间   : %s\n", tbuf);
	t = (time_t)ino.mtime;
	strftime(tbuf, sizeof(tbuf), "%Y-%m-%d %H:%M:%S", localtime(&t));
	printf("  修改时间   : %s\n", tbuf);

	sfs_close(fs);
}

/* df: 空间使用情况 */
static void cmd_df(const char *path)
{
	struct sfs *fs = sfs_open(path, 0);
	uint32_t used_blocks = fs->sb.total_blocks - fs->sb.free_blocks;
	uint32_t used_inodes = fs->sb.inode_count - fs->sb.free_inodes;
	uint32_t data_total = fs->sb.total_blocks - fs->sb.blk_data_start;
	uint32_t data_used = data_total - fs->sb.free_blocks;

	printf("文件系统: %s\n", path);
	printf("  块大小        : %u 字节\n", fs->sb.block_size);
	printf("  总块数        : %u (%.1f MB)\n",
	       fs->sb.total_blocks,
	       (double)fs->sb.total_blocks * BLOCK_SIZE / 1024 / 1024);
	printf("  已用块数      : %u\n", used_blocks);
	printf("  空闲块数      : %u\n", fs->sb.free_blocks);
	printf("  数据块使用    : %u / %u (%.1f%%)\n",
	       data_used, data_total, data_total ? 100.0 * data_used / data_total : 0);
	printf("  inode 使用    : %u / %u (%.1f%%)\n",
	       used_inodes, fs->sb.inode_count,
	       fs->sb.inode_count ? 100.0 * used_inodes / fs->sb.inode_count : 0);
	printf("  单文件上限    : %lu 字节\n",
	       (unsigned long)((MAX_DIRECT + INDIRECT_ENTRIES) * BLOCK_SIZE));

	sfs_close(fs);
}

/* fsck: 一致性检查 */
static void cmd_fsck(const char *path)
{
	struct sfs *fs = sfs_open(path, 0);
	struct sfs_dirent dirs[BLOCK_SIZE / DIRENT_SIZE];
	int count;
	int errors = 0;
	uint32_t blk_ref[TOTAL_BLOCKS];
	uint32_t ino_ref[INODE_COUNT];

	memset(blk_ref, 0, sizeof(blk_ref));
	memset(ino_ref, 0, sizeof(ino_ref));

	printf("=== SFS 一致性检查 ===\n");

	/* 1. 超级块 */
	if (fs->sb.magic != SFS_MAGIC) {
		printf("[错误] 超级块 magic 错误\n");
		errors++;
	} else {
		printf("[通过] 超级块 magic 正确 (0x%08x)\n", fs->sb.magic);
	}

	/* 2. 元数据块必须已标记占用 */
	for (uint32_t i = 0; i < fs->sb.blk_data_start; i++) {
		if (!bmp_test(fs->block_bmp, i)) {
			printf("[错误] 元数据块 %u 未在位图中标记占用\n", i);
			errors++;
		}
	}

	/* 3. 遍历目录项, 统计 inode 与块引用 */
	dir_load(fs, dirs, &count);
	for (size_t i = 0; i < BLOCK_SIZE / DIRENT_SIZE; i++) {
		struct sfs_inode ino;
		uint32_t ibuf[INDIRECT_ENTRIES];

		if (dirs[i].ino == 0)
			continue;

		if (dirs[i].ino >= fs->sb.inode_count) {
			printf("[错误] 目录项 '%s' 的 inode 号 %u 越界\n",
			       dirs[i].name, dirs[i].ino);
			errors++;
			continue;
		}

		if (!bmp_test(fs->inode_bmp, dirs[i].ino)) {
			printf("[错误] 目录项 '%s' 指向未分配的 inode %u\n",
			       dirs[i].name, dirs[i].ino);
			errors++;
		}

		ino_ref[dirs[i].ino]++;

		inode_read(fs, dirs[i].ino, &ino);

		for (int k = 0; k < MAX_DIRECT; k++) {
			if (ino.blocks[k]) {
				if (ino.blocks[k] < fs->sb.blk_data_start ||
				    ino.blocks[k] >= fs->sb.total_blocks) {
					printf("[错误] inode %u 的直接块 %u 越界\n",
					       dirs[i].ino, ino.blocks[k]);
					errors++;
				} else {
					blk_ref[ino.blocks[k]]++;
				}
			}
		}

		if (ino.indirect) {
			if (ino.indirect < fs->sb.blk_data_start ||
			    ino.indirect >= fs->sb.total_blocks) {
				printf("[错误] inode %u 的间接块 %u 越界\n",
				       dirs[i].ino, ino.indirect);
				errors++;
			} else {
				blk_ref[ino.indirect]++;
				blk_read(fs, ino.indirect, ibuf);
				for (uint32_t k = 0; k < INDIRECT_ENTRIES; k++) {
					if (ibuf[k]) {
						if (ibuf[k] < fs->sb.blk_data_start ||
						    ibuf[k] >= fs->sb.total_blocks) {
							printf("[错误] inode %u 间接块内块号 %u 越界\n",
							       dirs[i].ino, ibuf[k]);
							errors++;
						} else {
							blk_ref[ibuf[k]]++;
						}
					}
				}
			}
		}
	}

	/* 4. 检查 inode 泄漏 (已分配但无目录项引用) */
	for (uint32_t i = 1; i < fs->sb.inode_count; i++) {
		if (bmp_test(fs->inode_bmp, i) && ino_ref[i] == 0) {
			printf("[错误] inode %u 已分配但没有目录项引用 (泄漏)\n", i);
			errors++;
		}
		if (!bmp_test(fs->inode_bmp, i) && ino_ref[i] > 0) {
			printf("[错误] inode %u 未分配但被目录项引用\n", i);
			errors++;
		}
	}

	/* 5. 检查数据块泄漏 (位图已占用但无 inode 引用) */
	for (uint32_t i = fs->sb.blk_data_start; i < fs->sb.total_blocks; i++) {
		if (bmp_test(fs->block_bmp, i) && blk_ref[i] == 0) {
			printf("[错误] 数据块 %u 已占用但没有 inode 引用 (泄漏)\n", i);
			errors++;
		}
		if (!bmp_test(fs->block_bmp, i) && blk_ref[i] > 0) {
			printf("[错误] 数据块 %u 未占用但被 inode 引用\n", i);
			errors++;
		}
		if (blk_ref[i] > 1) {
			printf("[错误] 数据块 %u 被引用 %u 次 (重复引用)\n", i, blk_ref[i]);
			errors++;
		}
	}

	/* 6. 空闲计数是否与位图一致 */
	{
		uint32_t cnt = 0;

		for (uint32_t i = fs->sb.blk_data_start; i < fs->sb.total_blocks; i++)
			if (!bmp_test(fs->block_bmp, i))
				cnt++;
		if (cnt != fs->sb.free_blocks) {
			printf("[错误] 空闲块计数不符: 超级块=%u 位图统计=%u\n",
			       fs->sb.free_blocks, cnt);
			errors++;
		} else {
			printf("[通过] 空闲块计数一致 (%u)\n", cnt);
		}
	}
	{
		uint32_t cnt = 0;

		for (uint32_t i = 0; i < fs->sb.inode_count; i++)
			if (!bmp_test(fs->inode_bmp, i))
				cnt++;
		if (cnt != fs->sb.free_inodes) {
			printf("[错误] 空闲 inode 计数不符: 超级块=%u 位图统计=%u\n",
			       fs->sb.free_inodes, cnt);
			errors++;
		} else {
			printf("[通过] 空闲 inode 计数一致 (%u)\n", cnt);
		}
	}

	printf("\n检查结果: %s (%d 个错误)\n",
	       errors == 0 ? "文件系统一致" : "发现不一致", errors);

	sfs_close(fs);
	if (errors)
		exit(1);
}

/* ================= 交互式 shell ================= */
static void cmd_shell(const char *path)
{
	char line[1024];

	printf("SFS 交互式 shell  (镜像: %s)\n", path);
	printf("命令: ls | touch <名> | write <名> [文本] | cat <名> | "
       "rm <名> | stat <名> | df | fsck | help | quit\n");
	printf("提示: write 不带文本时从标准输入读取, 以 Ctrl-D 结束\n\n");

	for (;;) {
		char *cmd, *arg1, *arg2, *saveptr;
		char img[512];

		printf("sfs> ");
		fflush(stdout);

		if (!fgets(line, sizeof(line), stdin))
			break;

		line[strcspn(line, "\n")] = '\0';
		if (!*line)
			continue;

		snprintf(img, sizeof(img), "%s", path);

		cmd = strtok_r(line, " \t", &saveptr);
		arg1 = strtok_r(NULL, " \t", &saveptr);
		arg2 = strtok_r(NULL, "", &saveptr);

		if (!cmd)
			continue;

		/* shell 模式下文件名非法只提示, 不退出整个 shell */
		if (arg1 && (!strcmp(cmd, "touch") || !strcmp(cmd, "cat") ||
			     !strcmp(cmd, "rm") || !strcmp(cmd, "stat") ||
			     !strcmp(cmd, "write"))) {
			if (strlen(arg1) >= NAME_LEN) {
				printf("错误: 文件名过长 (最多 %d 字节)\n", NAME_LEN - 1);
				continue;
			}
			if (strchr(arg1, '/')) {
				printf("错误: 文件名不能包含 '/'\n");
				continue;
			}
		}

		if (!strcmp(cmd, "quit") || !strcmp(cmd, "exit")) {
			break;
		} else if (!strcmp(cmd, "help")) {
			printf("命令: ls | touch <名> | write <名> [文本] | cat <名> | "
			       "rm <名> | stat <名> | df | fsck | quit\n");
		} else if (!strcmp(cmd, "ls")) {
			cmd_ls(img);
		} else if (!strcmp(cmd, "df")) {
			cmd_df(img);
		} else if (!strcmp(cmd, "fsck")) {
			cmd_fsck(img);
		} else if (!strcmp(cmd, "touch")) {
			if (!arg1)
				printf("用法: touch <文件名>\n");
			else
				cmd_touch(img, arg1);
		} else if (!strcmp(cmd, "cat")) {
			if (!arg1)
				printf("用法: cat <文件名>\n");
			else
				cmd_cat(img, arg1);
		} else if (!strcmp(cmd, "rm")) {
			if (!arg1)
				printf("用法: rm <文件名>\n");
			else
				cmd_rm(img, arg1);
		} else if (!strcmp(cmd, "stat")) {
			if (!arg1)
				printf("用法: stat <文件名>\n");
			else
				cmd_stat(img, arg1);
		} else if (!strcmp(cmd, "write")) {
			if (!arg1) {
				printf("用法: write <文件名> [文本]\n");
			} else if (arg2 && *arg2) {
				/* 把文本写入临时文件再调用 */
				FILE *tf = tmpfile();
				char *tmpname;
				char buf[512];

				if (!tf) {
					printf("错误: 无法创建临时文件\n");
					continue;
				}
				fwrite(arg2, 1, strlen(arg2), tf);
				fflush(tf);
				rewind(tf);

				/* 直接用 stdin 重定向不方便, 这里手工写入 */
				{
					struct sfs *fs = sfs_open(img, 0);
					struct sfs_inode ino;
					int ino_num = dir_find(fs, arg1);

					if (ino_num < 0) {
						printf("错误: 文件 '%s' 不存在, 请先 touch\n", arg1);
						sfs_close(fs);
						fclose(tf);
						continue;
					}
					inode_read(fs, (uint32_t)ino_num, &ino);

					{
						size_t len = 0;
						size_t cap = 4096;
						uint8_t *data = malloc(cap);

						if (!data)
							die("malloc 失败");
						for (;;) {
							size_t n = fread(data + len, 1, cap - len, tf);

							len += n;
							if (len < cap)
								break;
							cap *= 2;
							data = realloc(data, cap);
							if (!data)
								die("realloc 失败");
						}

						{
							int rc = file_write_all(fs, &ino, data, len);

							if (rc >= 0) {
								/* 部分写入也要持久化 inode, 保证元数据一致 */
								inode_write(fs, (uint32_t)ino_num, &ino);
								printf("已写入 %u / %zu 字节到 '%s'\n",
								       ino.size, len, arg1);
							} else {
								printf("错误: 写入 '%s' 失败\n", arg1);
							}
						}
						free(data);
					}
					sfs_close(fs);
				}
				fclose(tf);
				(void)tmpname;
				(void)buf;
			} else {
				cmd_write(img, arg1, 0, "-");
			}
		} else {
			printf("未知命令: %s (输入 help 查看帮助)\n", cmd);
		}
	}

	printf("退出 shell\n");
}

/* ================= 主函数 ================= */
static void usage(const char *p)
{
	printf("SFS 简易文件系统 (用户态模拟)\n\n");
	printf("用法: %s <命令> <镜像文件> [参数...]\n\n", p);
	printf("命令:\n");
	printf("  format <img>              格式化镜像 (创建 16MB 文件系统)\n");
	printf("  ls     <img>              列出目录内容\n");
	printf("  touch  <img> <name>       创建空文件\n");
	printf("  write  <img> <name> [-a] [file]\n");
	printf("                            写入文件 (默认覆盖, -a 追加;\n");
	printf("                            file 省略或为 - 时从标准输入读取)\n");
	printf("  cat    <img> <name>       读取文件内容到标准输出\n");
	printf("  rm     <img> <name>       删除文件\n");
	printf("  stat   <img> <name>       查看文件元数据\n");
	printf("  df     <img>              查看空间使用情况\n");
	printf("  fsck   <img>              一致性检查\n");
	printf("  shell  <img>              进入交互式命令行\n");
	printf("\n示例:\n");
	printf("  %s format fs.img\n", p);
	printf("  %s touch  fs.img hello.txt\n", p);
	printf("  echo 'Hello SFS' | %s write fs.img hello.txt\n", p);
	printf("  %s cat    fs.img hello.txt\n", p);
	printf("  %s ls     fs.img\n", p);
	printf("  %s fsck   fs.img\n", p);
}

int main(int argc, char **argv)
{
	const char *cmd, *img;

	if (argc < 3) {
		usage(argv[0]);
		return 1;
	}

	cmd = argv[1];
	img = argv[2];

	if (!strcmp(cmd, "format")) {
		cmd_format(img);
	} else if (!strcmp(cmd, "ls")) {
		cmd_ls(img);
	} else if (!strcmp(cmd, "df")) {
		cmd_df(img);
	} else if (!strcmp(cmd, "fsck")) {
		cmd_fsck(img);
	} else if (!strcmp(cmd, "shell")) {
		cmd_shell(img);
	} else if (!strcmp(cmd, "touch")) {
		if (argc < 4) {
			fprintf(stderr, "用法: %s touch <img> <name>\n", argv[0]);
			return 1;
		}
		cmd_touch(img, argv[3]);
	} else if (!strcmp(cmd, "cat")) {
		if (argc < 4) {
			fprintf(stderr, "用法: %s cat <img> <name>\n", argv[0]);
			return 1;
		}
		cmd_cat(img, argv[3]);
	} else if (!strcmp(cmd, "rm")) {
		if (argc < 4) {
			fprintf(stderr, "用法: %s rm <img> <name>\n", argv[0]);
			return 1;
		}
		cmd_rm(img, argv[3]);
	} else if (!strcmp(cmd, "stat")) {
		if (argc < 4) {
			fprintf(stderr, "用法: %s stat <img> <name>\n", argv[0]);
			return 1;
		}
		cmd_stat(img, argv[3]);
	} else if (!strcmp(cmd, "write")) {
		int append = 0;
		const char *src = "-";
		int i;

		if (argc < 4) {
			fprintf(stderr, "用法: %s write <img> <name> [-a] [file]\n",
				argv[0]);
			return 1;
		}
		for (i = 4; i < argc; i++) {
			if (!strcmp(argv[i], "-a"))
				append = 1;
			else
				src = argv[i];
		}
		cmd_write(img, argv[3], append, src);
	} else {
		fprintf(stderr, "未知命令: %s\n\n", cmd);
		usage(argv[0]);
		return 1;
	}

	return 0;
}
