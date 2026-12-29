#include <linux/module.h>
#include <linux/kthread.h>
#include <linux/delay.h>
#include <linux/completion.h>
#include <linux/mutex.h>

static unsigned int mode = 1, threads = 4, loops = 200000;
module_param(mode, uint, 0444);
module_param(threads, uint, 0444);
module_param(loops, uint, 0444);

static struct task_struct *workers[16];
static DEFINE_SPINLOCK(short_lock);
static DEFINE_MUTEX(long_lock);
static DECLARE_COMPLETION(start);
static atomic_t done = ATOMIC_INIT(0);
static unsigned int count;
static bool cancel;

static int run(void *arg)
{
	unsigned long id = (unsigned long)arg;
	unsigned int i;

	wait_for_completion(&start);
	if (READ_ONCE(cancel))
		goto park;
	if (mode == 2) {
		pr_info("oslocks %lu 尝试获取锁\n", id);
		mutex_lock(&long_lock);
		pr_info("oslocks %lu 已获取锁，正在访问设备…\n", id);
		msleep(1000);
		count++;
		pr_info("oslocks %lu 即将释放锁 count=%u\n", id, count);
		mutex_unlock(&long_lock);
	} else {
		for (i = 0; i < loops; i++) {
			if (mode == 1) {
				spin_lock(&short_lock);
				count++;
				spin_unlock(&short_lock);
			} else {
				/* Deliberate non-atomic read/modify/write. */
				WRITE_ONCE(count, READ_ONCE(count) + 1);
			}
			if (!(i & 4095))
				cond_resched();
		}
	}
	pr_info("oslocks %lu done snapshot=%u\n", id, READ_ONCE(count));
	if (atomic_inc_return(&done) == threads)
		pr_info("oslocks mode=%u final=%u expected=%u\n",
			mode, count, threads * (mode == 2 ? 1 : loops));
park:
	/* Keep task pointers valid until kthread_stop joins each worker. */
	for (;;) {
		set_current_state(TASK_INTERRUPTIBLE);
		if (kthread_should_stop())
			break;
		schedule();
	}
	__set_current_state(TASK_RUNNING);
	return 0;
}

static void join_workers(unsigned int n)
{
	while (n)
		kthread_stop(workers[--n]);
}

static int __init locks_init(void)
{
	unsigned long i;
	if (mode > 2 || threads < 2 || threads > ARRAY_SIZE(workers) ||
	    !loops || loops > 5000000)
		return -EINVAL;
	for (i = 0; i < threads; i++) {
		workers[i] = kthread_run(run, (void *)i, "oslock%lu", i);
		if (IS_ERR(workers[i])) {
			WRITE_ONCE(cancel, true);
			complete_all(&start);
			join_workers(i);
			return PTR_ERR(workers[i]);
		}
	}
	complete_all(&start);
	return 0;
}

static void __exit locks_exit(void)
{
	join_workers(threads);
}
module_init(locks_init);
module_exit(locks_exit);
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("OS lab: counter races, spinlocks and sleeping mutexes");
