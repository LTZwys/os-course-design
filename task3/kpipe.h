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

struct kpipe_stats {
	__u64 bytes_written;    /* 累计写入字节数 */
	__u64 bytes_read;       /* 累计读出字节数 */
	__u64 write_sleeps;     /* 写进程因缓冲区满而睡眠的次数 */
	__u64 read_sleeps;      /* 读进程因缓冲区空而睡眠的次数 */
	__u32 open_readers;     /* 当前以读方式打开的进程数 */
	__u32 open_writers;     /* 当前以写方式打开的进程数 */
	__u32 buf_size;         /* 缓冲区容量 */
	__u32 reserved;
};

#endif /* _KPIPE_H_ */
