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
 * ================= 扩展功能 (题目3 增强) =================
 *   1. 运行时扩容 (KPIPE_IOC_SET_SIZE)
 *      不卸载模块就能调整缓冲区容量, 已有数据按原有顺序保留。
 *      底层用 vmalloc 而不是 kmalloc —— 容量可能很大, kmalloc 要求物理连续
 *      内存, 大块分配容易失败; vmalloc 只需虚拟连续。
 *
 *   2. 唤醒水位线 (KPIPE_IOC_SET_WMARK)
 *      原始实现每次写入后都 wake_up 读者、每次读走后都 wake_up 写者。
 *      批量传输时数据是"少量多次"到达的, 每次都唤醒会造成大量无效唤醒和
 *      上下文切换。水位线让驱动攒够 low 字节才唤醒读者、腾出 high 字节才
 *      唤醒写者, 用延迟换吞吐。
 *
 *      默认 low = high = 1, 即"有数据/有空间就唤醒", 与原始行为完全一致。
 *
 *      短消息未达水位时，首个延迟通知约 10 ms 后补发，后续请求不推迟期限。
 *      stats 里的 wakeups_skipped 可以量化被跳过的唤醒次数。
 *
 * 编译: make
 * 加载: sudo insmod kpipe.ko
 * 卸载: sudo rmmod kpipe
 */

#define pr_fmt(fmt) KBUILD_MODNAME ": " fmt

#include <linux/module.h>
#include <linux/workqueue.h>
#include <linux/kernel.h>
#include <linux/init.h>
#include <linux/fs.h>
#include <linux/cdev.h>
#include <linux/uaccess.h>
#include <linux/slab.h>
#include <linux/vmalloc.h>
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

/*
 * 水位线默认值: 1 表示"有数据/有空间就唤醒", 与未启用水位线时行为一致。
 * 只作为 ioctl 未设置时的初值, 运行时可通过 KPIPE_IOC_SET_WMARK 修改。
 */
static unsigned int wmark_low = 1;
module_param(wmark_low, uint, 0444);
MODULE_PARM_DESC(wmark_low, "读唤醒水位线: count>=该值才唤醒读者 (默认 1)");

static unsigned int wmark_high = 1;
module_param(wmark_high, uint, 0444);
MODULE_PARM_DESC(wmark_high, "写唤醒水位线: 空闲>=该值才唤醒写者 (默认 1)");

/* 扩容上限: 防止误传巨大值耗尽内核内存 */
#define KPIPE_MAX_BUF_SIZE (256u * 1024 * 1024)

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

	/* 唤醒统计 (水位线扩展) */
	u64 wakeups_reader;		/* 通知读者的次数 */
	u64 wakeups_writer;		/* 通知写者的次数 */
	u64 wakeups_skipped;		/* 因未达水位线而跳过的唤醒次数 */
	u64 resizes;			/* 运行时扩容次数 */

	/* 唤醒水位线: count>=wmark_low 才唤醒读者, 空闲>=wmark_high 才唤醒写者 */
	size_t wmark_low;
	size_t wmark_high;

	struct delayed_work notify;
	bool pending_read, pending_write;
	int index;
};

/* Caller holds dev->lock. Count notifications, not context switches. */
static void notify_queue(struct kpipe_dev *dev, bool reader)
{
	if (reader) {
		dev->pending_read = false;
		dev->wakeups_reader++;
		wake_up_interruptible(&dev->rq);
	} else {
		dev->pending_write = false;
		dev->wakeups_writer++;
		wake_up_interruptible(&dev->wq);
	}
}

static void notify_later(struct kpipe_dev *dev, bool reader)
{
	if (reader)
		dev->pending_read = true;
	else
		dev->pending_write = true;
	dev->wakeups_skipped++;
	/* Further small transfers must not postpone the first deadline. */
	schedule_delayed_work(&dev->notify, msecs_to_jiffies(10));
}

static void flush_notifications(struct work_struct *work)
{
	struct kpipe_dev *dev = container_of(to_delayed_work(work),
					    struct kpipe_dev, notify);

	mutex_lock(&dev->lock);
	if (dev->pending_read && dev->count)
		notify_queue(dev, true);
	if (dev->pending_write && dev->count < dev->size)
		notify_queue(dev, false);
	dev->pending_read = dev->pending_write = false;
	mutex_unlock(&dev->lock);
}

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

	/*
	 * 最后一个写者关闭时**无条件**唤醒读者, 让它们有机会读到 EOF 语义。
	 *
	 * 这是水位线的 stall 保险: 若 wmark_low > 1 且写入量始终达不到它,
	 * 读者会一直睡在 rq 上。写者关闭意味着"不会再有数据了",
	 * 此时必须让读者醒来把缓冲区里剩下的数据读走, 否则数据永远取不到。
	 */
	if (last_writer) {
		mutex_lock(&dev->lock);
		notify_queue(dev, true);
		mutex_unlock(&dev->lock);
	}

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

		/*
		 * 水位线判定: 腾出的空间达到 wmark_high 才唤醒写者。
		 * wmark_high == 1 时等价于"有空间就唤醒" (原始行为)。
		 */
		if (dev->size - dev->count >= dev->wmark_high)
			notify_queue(dev, false);
		else
			notify_later(dev, false);
	}
	mutex_unlock(&dev->lock);

	return copied > 0 ? copied : -EFAULT;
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

			/*
			 * 缓冲区满, 本进程即将睡眠。
			 * 此时**必须**无条件唤醒读者 —— 否则没有读者来取数据,
			 * 本进程永远等不到空间, 与读者互相等待形成死锁。
			 * 这是水位线不能省的例外。
			 */
			if (dev->count > 0) {
				notify_queue(dev, true);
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

			/*
			 * 水位线判定: 攒够 wmark_low 字节才唤醒读者。
			 * wmark_low == 1 时等价于"有数据就唤醒" (原始行为)。
			 *
			 * 例外: 缓冲区写满时必须唤醒 (见上方睡眠前逻辑),
			 * 否则写者会与读者互相等待。
			 */
			if (dev->count >= dev->wmark_low || dev->count >= dev->size)
				notify_queue(dev, true);
			else
				notify_later(dev, true);
		}
		mutex_unlock(&dev->lock);

		if (copied <= 0)
			return done ? (ssize_t)done : -EFAULT;

		/* 有新数据, 唤醒阻塞的读进程 */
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

/* ================= 运行时扩容 / 水位线设置 (题目3 扩展) ================= */

/*
 * 运行时调整缓冲区容量, 已有数据按原有顺序保留。
 *
 * 必须在持有 dev->lock 的情况下调用 (调用方负责加锁), 因为要读写
 * head/tail/count 并替换 dev->buf。
 *
 * 用 vmalloc 而不是 kmalloc:
 *   kmalloc 要求物理连续内存, 容量上百 MB 时几乎必然失败;
 *   vmalloc 只需虚拟地址连续, 大块分配可靠得多。
 *   代价是 vmalloc 的内存无法直接 DMA, 且有页表开销 —— 对管道无所谓。
 *
 * 数据搬移: 环形缓冲区里 [tail, tail+count) 可能跨越数组末尾回绕,
 * 扩容后按"从 0 开始线性排列"重新摆放, 这样新缓冲区的 tail = 0,
 * 后续读写逻辑不用改。
 *
 * 返回 0 成功, 负 errno 失败 (失败时原缓冲区保持不变)。
 */
static int kpipe_do_resize(struct kpipe_dev *dev, size_t new_size)
{
	char *new_buf;
	size_t n, first;

	if (new_size < 16)
		return -EINVAL;
	if (new_size > KPIPE_MAX_BUF_SIZE)
		return -EINVAL;
	/* 不能缩到比已有数据还小, 否则装不下 */
	if (new_size < dev->count || new_size < dev->wmark_high ||
	    new_size < dev->wmark_low)
		return -EBUSY;

	if (new_size == dev->size)
		return 0;

	new_buf = vmalloc(new_size);
	if (!new_buf)
		return -ENOMEM;

	/* 按顺序把已有数据搬到新缓冲区开头 */
	n = dev->count;
	if (n) {
		first = min(n, dev->size - dev->tail);	/* 环尾到数组末尾 */
		memcpy(new_buf, dev->buf + dev->tail, first);
		if (n > first)				/* 回绕部分 */
			memcpy(new_buf + first, dev->buf, n - first);
	}
	/* 尾部清零, 避免把旧数据暴露给后续读取 (也便于调试时看到干净内存) */
	if (new_size > n)
		memset(new_buf + n, 0, new_size - n);

	vfree(dev->buf);
	dev->buf = new_buf;
	dev->size = new_size;
	dev->tail = 0;			/* 数据已线性化到开头 */
	dev->head = n % new_size;	/* 接着往后写 */
	dev->resizes++;

	return 0;
}

/*
 * 设置唤醒水位线。
 *
 * 取值约束:
 *   low  >= 1 且 <= size   —— 超过容量永远达不到, 会导致读者永久 stall
 *   high >= 1 且 <= size   —— 同理
 * 超出范围直接拒绝, 而不是静默钳位: 让调用方明确知道设置无效。
 */
static int kpipe_set_wmark(struct kpipe_dev *dev,
			   const struct kpipe_wmark *wm)
{
	if (wm->low < 1 || wm->high < 1)
		return -EINVAL;
	if (wm->low > dev->size || wm->high > dev->size)
		return -EINVAL;

	dev->wmark_low = wm->low;
	dev->wmark_high = wm->high;
	return 0;
}

/* ================= ioctl ================= */
static long kpipe_ioctl(struct file *filp, unsigned int cmd, unsigned long arg)
{
	struct kpipe_dev *dev = filp->private_data;
	struct kpipe_stats st;
	struct kpipe_wmark wm;
	u32 val;
	int ret;

	switch (cmd) {
	case KPIPE_IOC_GET_SIZE:
		mutex_lock(&dev->lock);
		val = (u32)dev->size;
		mutex_unlock(&dev->lock);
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
		notify_queue(dev, false);
		mutex_unlock(&dev->lock);
		pr_info("kpipe%d: 缓冲区已清空\n", dev->index);
		return 0;

	case KPIPE_IOC_GET_STATS_V1:
	case KPIPE_IOC_GET_STATS:
		BUILD_BUG_ON(offsetof(struct kpipe_stats, wakeups_reader) != sizeof(struct kpipe_stats_v1));
		memset(&st, 0, sizeof(st));
		mutex_lock(&dev->lock);
		st.bytes_written = dev->bytes_written;
		st.bytes_read = dev->bytes_read;
		st.write_sleeps = dev->write_sleeps;
		st.read_sleeps = dev->read_sleeps;
		st.open_readers = dev->readers;
		st.open_writers = dev->writers;
		st.buf_size = (u32)dev->size;
		st.wakeups_reader = dev->wakeups_reader;
		st.wakeups_writer = dev->wakeups_writer;
		st.wakeups_skipped = dev->wakeups_skipped;
		st.resizes = dev->resizes;
		st.wmark_low = (u32)dev->wmark_low;
		st.wmark_high = (u32)dev->wmark_high;
		mutex_unlock(&dev->lock);
		if (copy_to_user((void __user *)arg, &st, _IOC_SIZE(cmd)))
			return -EFAULT;
		return 0;

	case KPIPE_IOC_SET_SIZE:
		if (copy_from_user(&val, (void __user *)arg, sizeof(val)))
			return -EFAULT;

		mutex_lock(&dev->lock);
		ret = kpipe_do_resize(dev, (size_t)val);
		if (ret == 0) {
			notify_queue(dev, false);
			notify_queue(dev, true);
			pr_info("kpipe%d: 容量调整为 %u 字节 (保留 %zu 字节数据)\n",
				dev->index, val, dev->count);
		}
		mutex_unlock(&dev->lock);
		return ret;

	case KPIPE_IOC_SET_WMARK:
		if (copy_from_user(&wm, (void __user *)arg, sizeof(wm)))
			return -EFAULT;

		mutex_lock(&dev->lock);
		ret = kpipe_set_wmark(dev, &wm);
		if (ret == 0) {
			/*
			 * 水位线调低后, 原来被跳过的唤醒可能现在该补上:
			 * 无条件唤醒一次, 让等待者重新复查条件。
			 */
			notify_queue(dev, true);
			notify_queue(dev, false);
			pr_info("kpipe%d: 水位线 low=%u high=%u\n",
				dev->index, wm.low, wm.high);
		}
		mutex_unlock(&dev->lock);
		return ret;

	case KPIPE_IOC_GET_WMARK:
		memset(&wm, 0, sizeof(wm));
		mutex_lock(&dev->lock);
		wm.low = (u32)dev->wmark_low;
		wm.high = (u32)dev->wmark_high;
		mutex_unlock(&dev->lock);
		if (copy_to_user((void __user *)arg, &wm, sizeof(wm)))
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
	if (buf_size < 16 || buf_size > KPIPE_MAX_BUF_SIZE) {
		pr_err("buf_size 须在 16 字节至 256 MiB 之间\n");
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
		/*
		 * 用 vzalloc 而不是 kzalloc: 扩容后容量可能很大,
		 * kmalloc 要求物理连续内存, 大块必然失败。
		 * vzalloc = vmalloc + 清零, 与 kpipe_do_resize 的 vfree 配对。
		 */
		dev->buf = vzalloc(dev->size);
		if (!dev->buf) {
			ret = -ENOMEM;
			pr_err("kpipe%d: 缓冲区分配失败\n", i);
			goto err_devs;
		}

		mutex_init(&dev->lock);
		INIT_DELAYED_WORK(&dev->notify, flush_notifications);
		init_waitqueue_head(&dev->rq);
		init_waitqueue_head(&dev->wq);
		dev->head = dev->tail = dev->count = 0;
		dev->readers = dev->writers = 0;

		/*
		 * 水位线初值: 模块参数默认 1, 但要钳位到容量以内 ——
		 * 若 buf_size 被设得比 wmark 还小, 水位线永远达不到,
		 * 读者会永久 stall。
		 */
		dev->wmark_low = wmark_low ? min_t(size_t, wmark_low, dev->size) : 1;
		dev->wmark_high = wmark_high ? min_t(size_t, wmark_high, dev->size) : 1;
		dev->wakeups_reader = dev->wakeups_writer = 0;
		dev->wakeups_skipped = dev->resizes = 0;

		cdev_init(&dev->cdev, &kpipe_fops);
		dev->cdev.owner = THIS_MODULE;
		ret = cdev_add(&dev->cdev, MKDEV(MAJOR(kpipe_devt), i), 1);
		if (ret) {
			pr_err("kpipe%d: cdev_add 失败: %d\n", i, ret);
			vfree(dev->buf);
			dev->buf = NULL;
			goto err_devs;
		}

		snprintf(name, sizeof(name), "%s%d", KPIPE_DEV_PREFIX, i);
		if (IS_ERR(device_create(kpipe_class, NULL,
					 MKDEV(MAJOR(kpipe_devt), i), NULL, name))) {
			ret = -ENODEV;
			pr_err("kpipe%d: device_create 失败\n", i);
			cdev_del(&dev->cdev);
			vfree(dev->buf);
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
		cancel_delayed_work_sync(&kpipe_devs[i].notify);
		vfree(kpipe_devs[i].buf);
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
		cancel_delayed_work_sync(&kpipe_devs[i].notify);
		vfree(kpipe_devs[i].buf);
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
