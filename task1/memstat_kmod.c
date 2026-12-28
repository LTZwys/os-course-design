/*
 * memstat_kmod.c - 内存统计内核模块 (课程设计 题目1 加分项)
 *
 * 通过 /proc/memstat_kmod 接口输出系统内存关键信息。
 * 与用户态 memstat 相比, 内核模块可直接调用 si_meminfo() / si_mem_available()
 * / all_vm_events() 等内核接口, 不依赖 /proc/meminfo 的文本格式。
 *
 * 输出字段:
 *   [容量]   总内存 / 空闲内存 / 可用内存 / 页缓存 / 匿名页 / Slab / 交换区
 *   [页面]   缺页异常总次数 / 主缺页次数 / 换入换出页数 / 空闲页帧
 *
 * 编译: make kmod
 * 加载: sudo insmod memstat_kmod.ko
 * 查看: cat /proc/memstat_kmod
 * 卸载: sudo rmmod memstat_kmod
 */
#define pr_fmt(fmt) KBUILD_MODNAME ": " fmt

#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/init.h>
#include <linux/proc_fs.h>
#include <linux/seq_file.h>
#include <linux/mm.h>
#include <linux/slab.h>
#include <linux/swap.h>
#include <linux/vmstat.h>

#define PROC_NAME "memstat_kmod"

/*
 * all_vm_events() 定义在 mm/vmstat.c 并以 EXPORT_SYMBOL_GPL 导出,
 * 但声明位于 mm 内部头文件, 对树外模块不可见。
 * 这里显式声明 (签名与内核一致), 避免隐式声明导致编译失败。
 */
extern void all_vm_events(unsigned long *ret);
/* si_mem_available() 声明在 linux/mm.h, 这里再声明一次以兼容不同内核版本 */
extern long si_mem_available(void);

static int memstat_show(struct seq_file *m, void *v)
{
	struct sysinfo si;
	unsigned long *events;
	unsigned long total_kb, free_kb, avail_kb;
	unsigned long slab_pages;

	si_meminfo(&si);

	/*
	 * si.mem_unit 通常等于 PAGE_SIZE, 这里统一换算成 kB。
	 */
	total_kb = si.totalram * (si.mem_unit >> 10);
	free_kb  = si.freeram  * (si.mem_unit >> 10);
	avail_kb = si_mem_available() * (si.mem_unit >> 10);

	/*
	 * 缺页统计存放在 per-CPU 的 vm_event_states 中,
	 * all_vm_events() 是内核导出的聚合接口 (遍历所有在线 CPU 累加),
	 * 结果是近似值, 但对实验观察足够。
	 */
	events = kcalloc(NR_VM_EVENT_ITEMS, sizeof(*events), GFP_KERNEL);
	if (!events) return -ENOMEM;
	all_vm_events(events);

	/* 按页读取，与内核 /proc/meminfo 一致 */
	slab_pages = global_node_page_state_pages(NR_SLAB_RECLAIMABLE_B) +
		     global_node_page_state_pages(NR_SLAB_UNRECLAIMABLE_B);

	seq_printf(m, "=== 内核模块内存统计 (/proc/%s) ===\n", PROC_NAME);

	seq_printf(m, "[容量]\n");
	seq_printf(m, "  MemTotal      : %10lu kB\n", total_kb);
	seq_printf(m, "  MemFree       : %10lu kB\n", free_kb);
	seq_printf(m, "  MemAvailable  : %10lu kB\n", avail_kb);
	seq_printf(m, "  SharedRam     : %10lu kB\n",
		   si.sharedram * (si.mem_unit >> 10));
	seq_printf(m, "  BufferRam     : %10lu kB\n",
		   si.bufferram * (si.mem_unit >> 10));
	seq_printf(m, "  PageCache     : %10lu kB\n",
		   global_node_page_state(NR_FILE_PAGES) * (PAGE_SIZE >> 10));
	seq_printf(m, "  AnonPages     : %10lu kB\n",
		   global_node_page_state(NR_ANON_MAPPED) * (PAGE_SIZE >> 10));
	seq_printf(m, "  Slab          : %10lu kB\n", slab_pages * (PAGE_SIZE >> 10));
	/* si_swapinfo is not exported to modules. Read swap via /proc/meminfo. */

	seq_printf(m, "[页面使用情况]\n");
	seq_printf(m, "  pgfault       : %10lu   缺页异常总次数\n", events[PGFAULT]);
	seq_printf(m, "  pgmajfault    : %10lu   主缺页(需读磁盘)\n", events[PGMAJFAULT]);
	seq_printf(m, "  pswpin        : %10lu   换入页数\n", events[PSWPIN]);
	seq_printf(m, "  pswpout       : %10lu   换出页数\n", events[PSWPOUT]);
	seq_printf(m, "  pgpgin        : %10lu   块设备读入(kB)\n", events[PGPGIN] / 2);
	seq_printf(m, "  pgpgout       : %10lu   块设备写出(kB)\n", events[PGPGOUT] / 2);
	seq_printf(m, "  nr_free_pages : %10lu   空闲页帧\n",
		   global_zone_page_state(NR_FREE_PAGES));

	seq_printf(m, "[派生]\n");
	if (total_kb) {
		/*
		 * 内核代码不能使用浮点 (会用到 SSE 寄存器, 而内核编译时禁用了 SSE),
		 * 所以百分比必须用整数运算: 整数部分 + 两位小数。
		 */
		unsigned long pct_int = (free_kb * 100) / total_kb;
		unsigned long pct_frac = ((free_kb * 100) % total_kb) * 100 / total_kb;

		seq_printf(m, "  Free%%         : %10lu.%02lu\n", pct_int, pct_frac);
	}
	seq_printf(m, "  page_size     : %10lu B\n", PAGE_SIZE);
	seq_printf(m, "  nr_cpus       : %10u\n", num_online_cpus());

	kfree(events);
	return 0;
}

static int memstat_open(struct inode *inode, struct file *file)
{
	return single_open(file, memstat_show, NULL);
}

static const struct proc_ops memstat_proc_ops = {
	.proc_open    = memstat_open,
	.proc_read    = seq_read,
	.proc_lseek   = seq_lseek,
	.proc_release = single_release,
};

static struct proc_dir_entry *memstat_pde;

static int __init memstat_init(void)
{
	memstat_pde = proc_create(PROC_NAME, 0444, NULL, &memstat_proc_ops);
	if (!memstat_pde) {
		pr_err("无法创建 /proc/%s\n", PROC_NAME);
		return -ENOMEM;
	}
	pr_info("已加载, 接口 /proc/%s\n", PROC_NAME);
	return 0;
}

static void __exit memstat_exit(void)
{
	proc_remove(memstat_pde);
	pr_info("已卸载, /proc/%s 已移除\n", PROC_NAME);
}

module_init(memstat_init);
module_exit(memstat_exit);

MODULE_LICENSE("GPL");
MODULE_AUTHOR("OS Course Design");
MODULE_DESCRIPTION("系统内存使用信息统计内核模块 (题目1)");
