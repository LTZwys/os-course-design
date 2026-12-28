#include <linux/module.h>
#include <linux/blkdev.h>
#include <linux/highmem.h>
#include <linux/vmalloc.h>
#include <linux/version.h>

#define CAPACITY (320UL << 20)
static u8 *storage;
static struct gendisk *disk;
static int major;
static DEFINE_SPINLOCK(io_lock);

static void submit(struct bio *bio)
{
	struct bio_vec bv;
	struct bvec_iter iter;
	sector_t sector = bio->bi_iter.bi_sector;
	size_t pos;
	unsigned long flags;

	if (bio_op(bio) == REQ_OP_FLUSH) {
		bio_endio(bio);
		return;
	}
	if (bio_op(bio) != REQ_OP_READ && bio_op(bio) != REQ_OP_WRITE) {
		bio->bi_status = BLK_STS_NOTSUPP;
		bio_endio(bio);
		return;
	}
	if (sector >= CAPACITY / 512 ||
	    bio->bi_iter.bi_size > CAPACITY - (sector << 9)) {
		bio_io_error(bio);
		return;
	}
	pos = sector << 9;
	bio_for_each_segment(bv, bio, iter) {
		void *base = kmap_local_page(bv.bv_page);
		spin_lock_irqsave(&io_lock, flags);
		if (bio_op(bio) == REQ_OP_WRITE)
			memcpy(storage + pos, base + bv.bv_offset, bv.bv_len);
		else
			memcpy(base + bv.bv_offset, storage + pos, bv.bv_len);
		spin_unlock_irqrestore(&io_lock, flags);
		kunmap_local(base);
		pos += bv.bv_len;
	}
	bio_endio(bio);
}

static const struct block_device_operations ops = {
	.owner = THIS_MODULE,
	.submit_bio = submit,
};

static int __init ram_init(void)
{
	struct queue_limits limits = { .logical_block_size = 512 };
	int err;

	storage = vzalloc(CAPACITY);
	if (!storage)
		return -ENOMEM;
	major = register_blkdev(0, "osram");
	if (major < 0) {
		err = major;
		goto free_storage;
	}
	disk = blk_alloc_disk(&limits, NUMA_NO_NODE);
	if (IS_ERR(disk)) {
		err = PTR_ERR(disk);
		goto unregister;
	}
	disk->major = major;
	disk->minors = 1;
	disk->fops = &ops;
	disk->flags |= GENHD_FL_NO_PART;
	strscpy(disk->disk_name, "osram0", DISK_NAME_LEN);
	set_capacity(disk, CAPACITY / 512);
	err = add_disk(disk);
	if (!err)
		return 0;
	put_disk(disk);
unregister:
	unregister_blkdev(major, "osram");
free_storage:
	vfree(storage);
	return err;
}

static void __exit ram_exit(void)
{
	del_gendisk(disk);
	put_disk(disk);
	unregister_blkdev(major, "osram");
	vfree(storage);
}
module_init(ram_init);
module_exit(ram_exit);
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("OS lab: volatile 320 MiB RAM block device");
