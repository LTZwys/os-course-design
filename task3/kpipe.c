/*
 * kpipe.c - 基于字符设备的内核管道驱动 (课程设计 题目3)
 *
 * ================= 功能 =================
 * 实现一个类似 pipe 的字符设备:
 *   - 一个进程写, 另一个进程从同一设备读
 *   - 环形缓冲区
 *   - 阻塞 I/O: 缓冲区为空时读进程睡眠, 缓冲区满时写进程睡眠
 *   - 支持 O_NONBLOCK 非阻塞模式
 *   - 支持 poll/select (方便用户态做超时控制)
 *   - ioctl 查询缓冲区状态与累计统计
 *
 * ================= 并发设计 =================
 *   单个互斥锁 mutex 保护整个环形缓冲区 (head/tail/count) 以及读写拷贝过程。
 *
 *   为什么用 mutex 而不是 spinlock:
 *     copy_to_user / copy_from_user 可能触发缺页并睡眠, 自旋锁内不允许睡眠;
 *     mutex 允许持有者睡眠, 因此可以在锁内完成拷贝, 逻辑最简单且无竞态。
 *
 *   阻塞 I/O 实现要点:
 *     1. 睡眠前必须释放 mutex, 否则写者无法加锁写入 -> 死锁。
 *     2. 用 wait_event_interruptible(), 条件不满足时睡眠, 被唤醒后重新加锁复查。
 *     3. 条件判断函数内部会加锁, 因此调用 wait_event 时不能持有锁。
 *     4. 每次写入后唤醒读者 (wake_up rq), 每次读走后唤醒写者 (wake_up wq)。
 *
 * ================= 设备节点 =================
 *   /dev/kpipe0, /dev/kpipe1, ...  设备个数由模块参数 nr_devs 决定 (默认 2)
 *   做 RTT 基准测试时需要两个设备 (一个方向一个)。
 *
 * ================= 模块参数 =================
 *   buf_size  单个缓冲区字节数, 默认 65536
 *   nr_devs   设备个数, 默认 2
 *   debug     是否打印热路径调试日志 (1=是, 默认 0, 避免影响基准测试)
 *
 * 编译: make
 * 加载: sudo insmod kpipe.ko
 * 卸载: sudo rmmod kpipe
 */

#define pr_fmt(fmt) KBUILD_MODNAME ": " fmt

#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/init.h>
#include <linux/fs.h>
#include <linux/cdev.h>
#include <linux/uaccess.h>
#include <linux/slab.h>
#include <linux/mutex.h>
#include <linux/wait.h>
#include <linux/sched.h>
#include <linux/poll.h>
#include <linux/device.h>
#include <linux/version.h>

#include "kpipe.h"

#define KPIPE_MAX_DEVS 16

static unsigned int buf_size = 65536;
module_param(buf_size, uint, 0444);
MODULE_PARM_DESC(buf_size, "单个管道缓冲区字节数 (默认 65536)");

static unsigned int nr_devs = 2;
module_param(nr_devs, uint, 0444);
MODULE_PARM_DESC(nr_devs, "设备个数 (默认 2, 即 /dev/kpipe0 /dev/kpipe1)");

static int debug;
module_param(debug, int, 0644);
MODULE_PARM_DESC(debug, "打印热路径调试日志 (0/1)");

/* 热路径调试日志: 默认关闭, 避免刷爆 dmesg 和拖慢基准测试 */
#define kpipe_dbg(fmt, ...) \
	do { \
		if (debug) \
			pr_info(fmt, ##__VA_ARGS__); \
	} while (0)

/* ================= 设备结构 ================= */
struct kpipe_dev {
	struct cdev cdev;

	char *buf;			/* 环形缓冲区 */
	size_t size;			/* 容量 */
	size_t head;			/* 写位置 */
	size_t tail;			/* 读位置 */
	size_t count;			/* 当前可读字节数 */

	struct mutex lock;		/* 保护缓冲区与拷贝过程 */
	wait_queue_head_t rq;		/* 读等待队列 */
	wait_queue_head_t wq;		/* 写等待队列 */

	unsigned int readers;		/* 读方式打开计数 */
	unsigned int writers;		/* 写方式打开计数 */

	/* 累计统计 */
	u64 bytes_written;
	u64 bytes_read;
	u64 write_sleeps;
	u64 read_sleeps;

	int index;
};

static struct kpipe_dev *kpipe_devs;
static dev_t kpipe_devt;		/* 第一个设备号 */
static struct class *kpipe_class;

/* ================= 等待条件 (内部加锁, 调用时不得持有 lock) ================= */
static bool kpipe_readable(struct kpipe_dev *dev)
{
	bool r;

	mutex_lock(&dev->lock);
	r = (dev->count > 0);
	mutex_unlock(&dev->lock);
	return r;
}

static bool kpipe_writable(struct kpipe_dev *dev)
{
	bool r;

	mutex_lock(&dev->lock);
	r = (dev->count < dev->size);
	mutex_unlock(&dev->lock);
	return r;
}

/* ================= open / release ================= */
static int kpipe_open(struct inode *inode, struct file *filp)
{
	struct kpipe_dev *dev = container_of(inode->i_cdev, struct kpipe_dev, cdev);

	filp->private_data = dev;

	mutex_lock(&dev->lock);
	if (filp->f_mode & FMODE_READ)
		dev->readers++;
	if (filp->f_mode & FMODE_WRITE)
		dev->writers++;

	pr_info("kpipe%d: open pid=%d comm=%s mode=%s%s readers=%u writers=%u\n",
		dev->index, current->pid, current->comm,
		(filp->f_mode & FMODE_READ) ? "r" : "",
		(filp->f_mode & FMODE_WRITE) ? "w" : "",
		dev->readers, dev->writers);
	mutex_unlock(&dev->lock);

	return 0;
}

static int kpipe_release(struct inode *inode, struct file *filp)
{
	struct kpipe_dev *dev = filp->private_data;
	bool last_writer = false;

	mutex_lock(&dev->lock);
	if (filp->f_mode & FMODE_READ)
		dev->readers--;
	if (filp->f_mode & FMODE_WRITE) {
		dev->writers--;
		if (dev->writers == 0)
			last_writer = true;
	}

	pr_info("kpipe%d: release pid=%d comm=%s readers=%u writers=%u\n",
		dev->index, current->pid, current->comm,
		dev->readers, dev->writers);
	mutex_unlock(&dev->lock);

	/* 最后一个写者关闭时唤醒读者, 让它们有机会读到 EOF 语义 */
	if (last_writer)
		wake_up_interruptible(&dev->rq);

	return 0;
}

/* ================= read =================
 * 阻塞语义: 缓冲区为空时, 读进程在 rq 上睡眠。
 */
static ssize_t kpipe_read(struct file *filp, char __user *ubuf,
			  size_t cnt, loff_t *off)
{
	struct kpipe_dev *dev = filp->private_data;
	size_t to_read, first, second, tail;
	ssize_t copied = 0;

	if (!cnt)
		return 0;

	for (;;) {
		if (mutex_lock_interruptible(&dev->lock))
			return -ERESTARTSYS;

		if (dev->count > 0)
			break;			/* 有数据, 跳出循环去拷贝 */

		/* 缓冲区空 */
		if (filp->f_flags & O_NONBLOCK) {
			mutex_unlock(&dev->lock);
			return -EAGAIN;
		}

		dev->read_sleeps++;
		mutex_unlock(&dev->lock);	/* 睡眠前必须释放锁 */

		kpipe_dbg("kpipe%d: read pid=%d 缓冲区空, 进入睡眠\n",
			  dev->index, current->pid);

		if (wait_event_interruptible(dev->rq, kpipe_readable(dev)))
			return -ERESTARTSYS;	/* 被信号打断 */

		kpipe_dbg("kpipe%d: read pid=%d 被唤醒\n",
			  dev->index, current->pid);
	}

	/* 持锁拷贝: mutex 允许睡眠, copy_to_user 缺页安全 */
	to_read = min(cnt, dev->count);
	tail = dev->tail;
	first = min(to_read, dev->size - tail);	/* 环尾到数组末尾 */
	second = to_read - first;			/* 回绕到数组开头 */

	if (copy_to_user(ubuf, dev->buf + tail, first))
		goto out_unlock;
	copied = (ssize_t)first;

	if (second) {
		if (copy_to_user(ubuf + first, dev->buf, second))
			goto out_unlock;	/* 已拷贝 first 字节, 下面按实际推进 */
		copied += (ssize_t)second;
	}

out_unlock:
	if (copied > 0) {
		dev->tail = (tail + (size_t)copied) % dev->size;
		dev->count -= (size_t)copied;
		dev->bytes_read += (u64)copied;
	}
	mutex_unlock(&dev->lock);

	if (copied > 0) {
		/* 缓冲区腾出空间, 唤醒阻塞的写进程 */
		wake_up_interruptible(&dev->wq);

		kpipe_dbg("kpipe%d: read pid=%d 读出 %zd 字节\n",
			  dev->index, current->pid, copied);
		return copied;
	}

	return -EFAULT;
}

/* ================= write =================
 * 阻塞语义: 缓冲区满时, 写进程在 wq 上睡眠。
 * 支持部分写入: 空间不足时先写满可用部分, 再睡眠等待。
 */
static ssize_t kpipe_write(struct file *filp, const char __user *ubuf,
			   size_t cnt, loff_t *off)
{
	struct kpipe_dev *dev = filp->private_data;
	size_t done = 0;

	if (!cnt)
		return 0;

	while (done < cnt) {
		size_t space, to_write, first, second, head;
		ssize_t copied = 0;

		if (mutex_lock_interruptible(&dev->lock))
			return done ? (ssize_t)done : -ERESTARTSYS;

		space = dev->size - dev->count;
		if (space == 0) {
			/* 缓冲区满 */
			if (filp->f_flags & O_NONBLOCK) {
				mutex_unlock(&dev->lock);
				return done ? (ssize_t)done : -EAGAIN;
			}

			dev->write_sleeps++;
			mutex_unlock(&dev->lock);	/* 睡眠前必须释放锁 */

			kpipe_dbg("kpipe%d: write pid=%d 缓冲区满, 进入睡眠\n",
				  dev->index, current->pid);

			if (wait_event_interruptible(dev->wq, kpipe_writable(dev)))
				return done ? (ssize_t)done : -ERESTARTSYS;

			kpipe_dbg("kpipe%d: write pid=%d 被唤醒\n",
				  dev->index, current->pid);
			continue;		/* 重新加锁复查 */
		}

		/* 持锁拷贝: 本次最多写满剩余空间 */
		to_write = min(cnt - done, space);
		head = dev->head;
		first = min(to_write, dev->size - head);
		second = to_write - first;

		if (copy_from_user(dev->buf + head, ubuf + done, first))
			goto out_unlock;
		copied = (ssize_t)first;

		if (second) {
			if (copy_from_user(dev->buf, ubuf + done + first, second))
				goto out_unlock;
			copied += (ssize_t)second;
		}

out_unlock:
		if (copied > 0) {
			dev->head = (head + (size_t)copied) % dev->size;
			dev->count += (size_t)copied;
			dev->bytes_written += (u64)copied;
			done += (size_t)copied;
		}
		mutex_unlock(&dev->lock);

		if (copied <= 0)
			return done ? (ssize_t)done : -EFAULT;

		/* 有新数据, 唤醒阻塞的读进程 */
		wake_up_interruptible(&dev->rq);

		kpipe_dbg("kpipe%d: write pid=%d 写入 %zd 字节, 累计 %zu\n",
			  dev->index, current->pid, copied, done);
	}

	return (ssize_t)done;
}

/* ================= poll ================= */
static __poll_t kpipe_poll(struct file *filp, poll_table *wait)
{
	struct kpipe_dev *dev = filp->private_data;
	__poll_t mask = 0;

	poll_wait(filp, &dev->rq, wait);
	poll_wait(filp, &dev->wq, wait);

	mutex_lock(&dev->lock);
	if (dev->count > 0)
		mask |= EPOLLIN | EPOLLRDNORM;
	if (dev->count < dev->size)
		mask |= EPOLLOUT | EPOLLWRNORM;
	mutex_unlock(&dev->lock);

	return mask;
}

/* ================= ioctl ================= */
static long kpipe_ioctl(struct file *filp, unsigned int cmd, unsigned long arg)
{
	struct kpipe_dev *dev = filp->private_data;
	struct kpipe_stats st;
	u32 val;

	switch (cmd) {
	case KPIPE_IOC_GET_SIZE:
		val = (u32)dev->size;
		if (copy_to_user((void __user *)arg, &val, sizeof(val)))
			return -EFAULT;
		return 0;

	case KPIPE_IOC_GET_AVAIL:
		mutex_lock(&dev->lock);
		val = (u32)dev->count;
		mutex_unlock(&dev->lock);
		if (copy_to_user((void __user *)arg, &val, sizeof(val)))
			return -EFAULT;
		return 0;

	case KPIPE_IOC_GET_SPACE:
		mutex_lock(&dev->lock);
		val = (u32)(dev->size - dev->count);
		mutex_unlock(&dev->lock);
		if (copy_to_user((void __user *)arg, &val, sizeof(val)))
			return -EFAULT;
		return 0;

	case KPIPE_IOC_FLUSH:
		mutex_lock(&dev->lock);
		dev->head = dev->tail = dev->count = 0;
		mutex_unlock(&dev->lock);
		wake_up_interruptible(&dev->wq);
		pr_info("kpipe%d: 缓冲区已清空\n", dev->index);
		return 0;

	case KPIPE_IOC_GET_STATS:
		memset(&st, 0, sizeof(st));
		mutex_lock(&dev->lock);
		st.bytes_written = dev->bytes_written;
		st.bytes_read = dev->bytes_read;
		st.write_sleeps = dev->write_sleeps;
		st.read_sleeps = dev->read_sleeps;
		st.open_readers = dev->readers;
		st.open_writers = dev->writers;
		st.buf_size = (u32)dev->size;
		mutex_unlock(&dev->lock);
		if (copy_to_user((void __user *)arg, &st, sizeof(st)))
			return -EFAULT;
		return 0;

	default:
		return -ENOTTY;
	}
}

static const struct file_operations kpipe_fops = {
	.owner          = THIS_MODULE,
	.open           = kpipe_open,
	.release        = kpipe_release,
	.read           = kpipe_read,
	.write          = kpipe_write,
	.poll           = kpipe_poll,
	.unlocked_ioctl = kpipe_ioctl,
	.compat_ioctl   = kpipe_ioctl,
	/*
	 * 不设置 .llseek: 内核对未实现 llseek 的设备返回 -ESPIPE,
	 * 正好符合管道不可定位的语义, 也避免依赖 no_llseek 符号。
	 */
};

/* ================= 模块初始化 ================= */
static int __init kpipe_init(void)
{
	int ret, i;
	char name[32];

	if (nr_devs == 0 || nr_devs > KPIPE_MAX_DEVS) {
		pr_err("nr_devs 必须在 1~%d 之间\n", KPIPE_MAX_DEVS);
		return -EINVAL;
	}
	if (buf_size < 16) {
		pr_err("buf_size 太小 (至少 16 字节)\n");
		return -EINVAL;
	}

	/* 1. 分配设备号 */
	ret = alloc_chrdev_region(&kpipe_devt, 0, nr_devs, KPIPE_NAME);
	if (ret < 0) {
		pr_err("alloc_chrdev_region 失败: %d\n", ret);
		return ret;
	}

	/* 2. 创建设备类 (内核 6.4 起 class_create 只需一个参数) */
#if LINUX_VERSION_CODE >= KERNEL_VERSION(6, 4, 0)
	kpipe_class = class_create(KPIPE_NAME);
#else
	kpipe_class = class_create(THIS_MODULE, KPIPE_NAME);
#endif
	if (IS_ERR(kpipe_class)) {
		ret = PTR_ERR(kpipe_class);
		pr_err("class_create 失败: %d\n", ret);
		goto err_region;
	}

	/* 3. 分配设备结构数组 */
	kpipe_devs = kcalloc(nr_devs, sizeof(struct kpipe_dev), GFP_KERNEL);
	if (!kpipe_devs) {
		ret = -ENOMEM;
		goto err_class;
	}

	/* 4. 逐个初始化设备 */
	for (i = 0; i < nr_devs; i++) {
		struct kpipe_dev *dev = &kpipe_devs[i];

		dev->index = i;
		dev->size = buf_size;
		dev->buf = kzalloc(dev->size, GFP_KERNEL);
		if (!dev->buf) {
			ret = -ENOMEM;
			pr_err("kpipe%d: 缓冲区分配失败\n", i);
			goto err_devs;
		}

		mutex_init(&dev->lock);
		init_waitqueue_head(&dev->rq);
		init_waitqueue_head(&dev->wq);
		dev->head = dev->tail = dev->count = 0;
		dev->readers = dev->writers = 0;

		cdev_init(&dev->cdev, &kpipe_fops);
		dev->cdev.owner = THIS_MODULE;
		ret = cdev_add(&dev->cdev, MKDEV(MAJOR(kpipe_devt), i), 1);
		if (ret) {
			pr_err("kpipe%d: cdev_add 失败: %d\n", i, ret);
			kfree(dev->buf);
			dev->buf = NULL;
			goto err_devs;
		}

		snprintf(name, sizeof(name), "%s%d", KPIPE_DEV_PREFIX, i);
		if (IS_ERR(device_create(kpipe_class, NULL,
					 MKDEV(MAJOR(kpipe_devt), i), NULL, name))) {
			ret = -ENODEV;
			pr_err("kpipe%d: device_create 失败\n", i);
			cdev_del(&dev->cdev);
			kfree(dev->buf);
			dev->buf = NULL;
			goto err_devs;
		}

		pr_info("kpipe%d: 已创建 /dev/%s (major=%d minor=%d, buf=%u 字节)\n",
			i, name, MAJOR(kpipe_devt), i, buf_size);
	}

	pr_info("内核管道驱动加载完成: %u 个设备, 缓冲区 %u 字节, 阻塞 I/O 已启用\n",
		nr_devs, buf_size);
	return 0;

err_devs:
	while (--i >= 0) {
		device_destroy(kpipe_class, MKDEV(MAJOR(kpipe_devt), i));
		cdev_del(&kpipe_devs[i].cdev);
		kfree(kpipe_devs[i].buf);
	}
	kfree(kpipe_devs);
	kpipe_devs = NULL;
err_class:
	class_destroy(kpipe_class);
err_region:
	unregister_chrdev_region(kpipe_devt, nr_devs);
	return ret;
}

/* ================= 模块退出 ================= */
static void __exit kpipe_exit(void)
{
	int i;

	for (i = 0; i < nr_devs; i++) {
		pr_info("kpipe%d: 销毁, 累计写入=%llu 读出=%llu "
			"读睡眠=%llu 写睡眠=%llu\n",
			i, kpipe_devs[i].bytes_written, kpipe_devs[i].bytes_read,
			kpipe_devs[i].read_sleeps, kpipe_devs[i].write_sleeps);
		device_destroy(kpipe_class, MKDEV(MAJOR(kpipe_devt), i));
		cdev_del(&kpipe_devs[i].cdev);
		kfree(kpipe_devs[i].buf);
	}

	kfree(kpipe_devs);
	class_destroy(kpipe_class);
	unregister_chrdev_region(kpipe_devt, nr_devs);

	pr_info("内核管道驱动已卸载\n");
}

module_init(kpipe_init);
module_exit(kpipe_exit);

MODULE_LICENSE("GPL");
MODULE_AUTHOR("OS Course Design");
MODULE_DESCRIPTION("基于字符设备的内核管道驱动, 支持阻塞 I/O (题目3)");
