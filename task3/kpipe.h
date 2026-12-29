/*
 * kpipe.h - 内核管道字符设备驱动 用户态/内核态共用头文件 (课程设计 题目3)
 */
#ifndef _KPIPE_H_
#define _KPIPE_H_

#ifdef __KERNEL__
#include <linux/types.h>
#include <linux/ioctl.h>
#else
#include <stdint.h>
#include <sys/ioctl.h>
/*
 * __u32 / __u64 必须来自 <linux/types.h>。
 * 不要自己 typedef —— asm-generic/int-ll64.h 已经定义了同名类型, 会冲突。
 */
#include <linux/types.h>
#endif

#define KPIPE_NAME        "kpipe"
#define KPIPE_DEV_PREFIX  "kpipe"     /* 设备节点: /dev/kpipe0, /dev/kpipe1 ... */

/* ---- ioctl 命令 ---- */
#define KPIPE_IOC_MAGIC   'K'

/* 取缓冲区总容量 (字节) */
#define KPIPE_IOC_GET_SIZE    _IOR(KPIPE_IOC_MAGIC, 1, __u32)
/* 取当前可读字节数 */
#define KPIPE_IOC_GET_AVAIL   _IOR(KPIPE_IOC_MAGIC, 2, __u32)
/* 取缓冲区剩余可写字节数 */
#define KPIPE_IOC_GET_SPACE   _IOR(KPIPE_IOC_MAGIC, 3, __u32)
/* 清空缓冲区 */
#define KPIPE_IOC_FLUSH       _IO(KPIPE_IOC_MAGIC, 4)
/* 取累计统计: struct kpipe_stats */
#define KPIPE_IOC_GET_STATS   _IOR(KPIPE_IOC_MAGIC, 5, struct kpipe_stats)
/* Preserve the original 48-byte ioctl for existing binaries. */
#define KPIPE_IOC_GET_STATS_V1 _IOR(KPIPE_IOC_MAGIC, 5, struct kpipe_stats_v1)
/* 运行时调整缓冲区容量: 传入新的字节数, 已有数据按顺序保留 (题目3 扩展) */
#define KPIPE_IOC_SET_SIZE    _IOW(KPIPE_IOC_MAGIC, 6, __u32)
/* 运行时调整唤醒水位线: 传入 struct kpipe_wmark (题目3 扩展) */
#define KPIPE_IOC_SET_WMARK   _IOW(KPIPE_IOC_MAGIC, 7, struct kpipe_wmark)
/* 取当前水位线 */
#define KPIPE_IOC_GET_WMARK   _IOR(KPIPE_IOC_MAGIC, 8, struct kpipe_wmark)

/*
 * 唤醒水位线。
 *
 *   low  : 写入后 count >= low 才唤醒读者 (默认 1 = 有数据就唤醒)
 *   high : 读走后 space >= high 才唤醒写者 (默认 1 = 有空间就唤醒)
 *
 * 未达水位时由延迟工作补发通知。
 */
struct kpipe_wmark {
	__u32 low;
	__u32 high;
	__u32 reserved[2];
};

struct kpipe_stats_v1 {
	__u64 bytes_written, bytes_read, write_sleeps, read_sleeps;
	__u32 open_readers, open_writers, buf_size, reserved;
};

struct kpipe_stats {
	__u64 bytes_written;    /* 累计写入字节数 */
	__u64 bytes_read;       /* 累计读出字节数 */
	__u64 write_sleeps;     /* 写进程因缓冲区满而睡眠的次数 */
	__u64 read_sleeps;      /* 读进程因缓冲区空而睡眠的次数 */
	__u32 open_readers;     /* 当前以读方式打开的进程数 */
	__u32 open_writers;     /* 当前以写方式打开的进程数 */
	__u32 buf_size;         /* 缓冲区容量 */
	__u32 reserved;
	/* ---- 以下为扩展字段 (原 reserved 位置之后, 结构体从 48 字节扩到 88) ---- */
	__u64 wakeups_reader;   /* 读队列通知调用数 */
	__u64 wakeups_writer;   /* 写队列通知调用数 */
	__u64 wakeups_skipped;  /* 因未达水位线而跳过的唤醒次数 */
	__u64 resizes;          /* 运行时扩容次数 */
	__u32 wmark_low;        /* 当前读唤醒水位线 */
	__u32 wmark_high;       /* 当前写唤醒水位线 */
};

#endif /* _KPIPE_H_ */
