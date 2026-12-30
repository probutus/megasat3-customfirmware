#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/types.h>
#include <linux/mm.h>
#include <linux/dma-mapping.h>
#include <linux/mutex.h>
#include <linux/wait.h>
#include <linux/sched.h>
#include <linux/jiffies.h>
#include <linux/slab.h>
#include <linux/fs.h>
#include <linux/poll.h>
#include <linux/uaccess.h>
static inline unsigned long tb100_copy_to_user(void __user *to, const void *from, unsigned long n)
{
	if (!access_ok(VERIFY_WRITE, to, n))
		return n;
	memcpy((__force void *)to, from, n);
	return 0;
}

static inline unsigned long tb100_copy_from_user(void *to, const void __user *from, unsigned long n)
{
	if (!access_ok(VERIFY_READ, from, n))
		return n;
	memcpy(to, (__force const void *)from, n);
	return 0;
}

#undef copy_to_user
#undef copy_from_user
#define copy_to_user(to, from, n)	tb100_copy_to_user((to), (from), (n))
#define copy_from_user(to, from, n)	tb100_copy_from_user((to), (from), (n))

#include <linux/ioctl.h>
#include <linux/platform_device.h>
#include "dvbdev.h"

#define LPU_RING_SLOTS      256
#define LPU_DMA_PAGE_SZ     0x2000
#define LPU_DEF_CHUNK       0x1f94

#define LPU_IOC_RESET       0x4c33
#define LPU_IOC_START       0x4c36
#define LPU_IOC_GET_CFG     0x80044c3c
#define LPU_IOC_SET_CFG     0x40044c3b
#define LPU_IOC_MMAP_SETUP  0x40044c3d

struct lpu_dma_slot {
	struct page *pg;
	void *kaddr;
	dma_addr_t bus_addr;
	void *hw_lli;
	u32 valid_bytes;
	u32 state;
};

struct tb100_lpu_ctx {
	void *sp_dev;
	struct device *dev;
	struct dvb_adapter *adap;
	struct dvb_device *dvbdev;
	int zc_sess_id;
	bool running;
	bool in_use;
	bool mmap_enabled;
	struct mutex lock;
	wait_queue_head_t wq;
	u32 cfg_chunk;
	u32 prod_idx;
	u32 cons_idx;
	u32 read_offset;
	struct lpu_dma_slot slots[LPU_RING_SLOTS];
};

/* Prototypen der exportierten Funktionen aus tb100_stream_proc_drv2.c */
int tb100_sp_event_handler_register(void *cb, void *ctx);
int tb100_sp_create_zc_session(void *dev_arg, u32 ring_count, void *event_cb);
int tb100_sp_start_session(void *dev_arg, int sess_id);
int tb100_sp_stop_session(void *dev_arg, int sess_id);
int tb100_sp_delete_zc_session(void *dev_arg, int sess_id);
int tb100_sp_delete_session(void *dev_arg, int sess_id);
void *tb100_sp_add_zc_dma_req(void *dev_arg, int sess_id, u32 bus_addr, u32 len, u32 flags);
void tb100_sp_free_zc_dma_req(void *dev_arg, int sess_id, void *lli);
int tb100_sp_query_zc_dma_req(void *dev_arg, int sess_id, void *lli);

/* Reiht einen einzelnen 8-KB-Slot in die Hardware-DMA-Kette ein */
static int lpu_arm_slot(struct tb100_lpu_ctx *ctx, u32 idx)
{
	struct lpu_dma_slot *s = &ctx->slots[idx];
	void *lli;

	if (!s->pg) {
		s->pg = alloc_pages(GFP_KERNEL | __GFP_ZERO, 1); /* 2^1 * 4KB = 8KB */
		if (!s->pg)
			return -ENOMEM;
		s->kaddr = page_address(s->pg);
		s->bus_addr = dma_map_single(ctx->sp_dev, s->kaddr,
					     LPU_DMA_PAGE_SZ, DMA_FROM_DEVICE);
		if (dma_mapping_error(ctx->sp_dev, s->bus_addr)) {
			__free_pages(s->pg, 1);
			s->pg = NULL;
			return -ENOMEM;
		}
	}

	dma_sync_single_for_device(ctx->sp_dev, s->bus_addr,
				   LPU_DMA_PAGE_SZ, DMA_FROM_DEVICE);
	s->valid_bytes = ctx->cfg_chunk;
	s->state = 0;

	lli = tb100_sp_add_zc_dma_req(ctx->sp_dev, ctx->zc_sess_id,
				      (u32)s->bus_addr, ctx->cfg_chunk, 0);
	if (IS_ERR(lli))
		return PTR_ERR(lli);

	s->hw_lli = lli;
	return 0;
}

static void lpu_sp_event_cb(wait_queue_head_t *wq)
{
	if (wq)
		wake_up_interruptible(wq);
}

static int lpu_start_hw(struct tb100_lpu_ctx *ctx)
{
	int ret, i;

	if (ctx->running)
		return 0;

	tb100_sp_event_handler_register(lpu_sp_event_cb, &ctx->wq);

	ret = tb100_sp_create_zc_session(ctx->sp_dev, LPU_RING_SLOTS, lpu_sp_event_cb);
	if (ret < 0)
		return ret;

	ctx->zc_sess_id = ret;
	ctx->prod_idx = 0;
	ctx->cons_idx = 0;
	ctx->read_offset = 0;

	/* Alle 256 Slots allokieren und in den SRAM-LLI-Ring einreihen */
	for (i = 0; i < LPU_RING_SLOTS; i++) {
		ret = lpu_arm_slot(ctx, i);
		if (ret < 0)
			goto err_rollback;
	}

	ret = tb100_sp_start_session(ctx->sp_dev, ctx->zc_sess_id);
	if (ret < 0)
		goto err_rollback;

	ctx->running = true;
	return 0;

err_rollback:
	while (--i >= 0) {
		struct lpu_dma_slot *s = &ctx->slots[i];
		if (s->pg) {
			dma_unmap_single(ctx->sp_dev, s->bus_addr,
					 LPU_DMA_PAGE_SZ, DMA_FROM_DEVICE);
			__free_pages(s->pg, 1);
			s->pg = NULL;
		}
	}
	tb100_sp_delete_zc_session(ctx->sp_dev, ctx->zc_sess_id);
	return ret;
}

static void lpu_stop_hw(struct tb100_lpu_ctx *ctx)
{
	int i;

	if (!ctx->running)
		return;

	tb100_sp_stop_session(ctx->sp_dev, ctx->zc_sess_id);

	for (i = 0; i < LPU_RING_SLOTS; i++) {
		struct lpu_dma_slot *s = &ctx->slots[i];
		if (s->hw_lli) {
			tb100_sp_free_zc_dma_req(ctx->sp_dev, ctx->zc_sess_id, s->hw_lli);
			s->hw_lli = NULL;
		}
		if (s->pg) {
			dma_unmap_single(ctx->sp_dev, s->bus_addr,
					 LPU_DMA_PAGE_SZ, DMA_FROM_DEVICE);
			__free_pages(s->pg, 1);
			s->pg = NULL;
		}
	}

	tb100_sp_delete_zc_session(ctx->sp_dev, ctx->zc_sess_id);
	tb100_sp_delete_session(ctx->sp_dev, ctx->zc_sess_id);
	ctx->running = false;
}

/* Prüft, ob der aktuelle Consumer-Slot vom Stream-Prozessor abgeschlossen wurde */
static int lpu_slot_ready(struct tb100_lpu_ctx *ctx, u32 idx)
{
	struct lpu_dma_slot *s = &ctx->slots[idx];
	int st;

	if (!s->hw_lli)
		return 0;
	if ((s->state & 0x18) == 8)
		return 1;

	st = tb100_sp_query_zc_dma_req(ctx->sp_dev, ctx->zc_sess_id, s->hw_lli);
	if (st < 0)
		return st;

	s->state = (u32)st;
	if (st & 0x10)
		return -EIO; /* Hardware-FIFO-Overflow */
	return ((st & 0x18) == 8) ? 1 : 0;
}

/* Demand-Paging Fault-Handler für echtes Zero-Copy via mmap() */
static int tb100_lpu_fault(struct vm_area_struct *vma, struct vm_fault *vmf)
{
	struct tb100_lpu_ctx *ctx = vma->vm_private_data;
	struct lpu_dma_slot *s;
	u32 idx, valid_len;
	int ret;

	if (!ctx)
		return VM_FAULT_SIGBUS;

	mutex_lock(&ctx->lock);

	if (!ctx->running) {
		ret = lpu_start_hw(ctx);
		if (ret < 0) {
			mutex_unlock(&ctx->lock);
			return VM_FAULT_SIGBUS;
		}
	}

	idx = ctx->cons_idx;

	/* Warten bis der nächste 8-KB-DMA-Deskriptor fertig ist */
	while ((ret = lpu_slot_ready(ctx, idx)) == 0) {
		mutex_unlock(&ctx->lock);
		if (wait_event_interruptible_timeout(ctx->wq,
				lpu_slot_ready(ctx, idx) != 0,
				msecs_to_jiffies(20)) < 0)
			return VM_FAULT_NOPAGE;
		mutex_lock(&ctx->lock);
	}

	if (ret < 0) {
		mutex_unlock(&ctx->lock);
		return VM_FAULT_SIGBUS;
	}

	s = &ctx->slots[idx];
	dma_sync_single_for_cpu(ctx->sp_dev, s->bus_addr,
				LPU_DMA_PAGE_SZ, DMA_FROM_DEVICE);

	/* Längen-Metadaten an Offset 0x1ffc der 8-KB-Page eintragen */
	valid_len = s->valid_bytes;
	if (valid_len < 0x1ffc)
		*(u32 *)((u8 *)s->kaddr + 0x1ffc) = valid_len;

	/* LLI im SRAM freigeben & Slot-Ring weiterschalten */
	tb100_sp_free_zc_dma_req(ctx->sp_dev, ctx->zc_sess_id, s->hw_lli);
	s->hw_lli = NULL;
	s->state = 0;

	/* Page für Userspace-Mapping referenzieren (wird bei MADV_DONTNEED wieder freigegeben) */
	get_page(s->pg);
	vmf->page = s->pg;

	/*
	 * WICHTIG: Neue Page in diesen Ring-Slot einhängen, damit der Hardware-DMA
	 * ohne Unterbrechung weiterläuft, während der Userspace vmf->page liest!
	 */
	__free_pages(s->pg, 1); /* gibt unsere Treiber-Referenz ab; VMA hält get_page() */
	s->pg = NULL;
	lpu_arm_slot(ctx, idx);

	ctx->cons_idx = (idx + 1) % LPU_RING_SLOTS;
	mutex_unlock(&ctx->lock);
	return 0;
}

static const struct vm_operations_struct tb100_lpu_vm_ops = {
	.fault = tb100_lpu_fault,
};

/* Klassischer read()-Pfad (für Abwärtskompatibilität & Tests ohne mmap) */
static ssize_t tb100_lpu_read(struct file *file, char __user *buf,
			      size_t count, loff_t *ppos)
{
	struct tb100_lpu_ctx *ctx = file->private_data;
	ssize_t copied = 0;
	int ret;

	if (!ctx)
		return -ENODEV;

	mutex_lock(&ctx->lock);
	if (!ctx->running) {
		ret = lpu_start_hw(ctx);
		if (ret < 0) {
			mutex_unlock(&ctx->lock);
			return ret;
		}
	}

	while (copied < count) {
		u32 idx = ctx->cons_idx;
		struct lpu_dma_slot *s = &ctx->slots[idx];
		u32 avail, to_copy;

		ret = lpu_slot_ready(ctx, idx);
		if (ret == 0) {
			if (copied > 0 || (file->f_flags & O_NONBLOCK)) {
				if (copied == 0)
					copied = -EAGAIN;
				break;
			}
			mutex_unlock(&ctx->lock);
			if (wait_event_interruptible_timeout(ctx->wq,
					lpu_slot_ready(ctx, idx) != 0,
					msecs_to_jiffies(20)) < 0)
				return -ERESTARTSYS;
			mutex_lock(&ctx->lock);
			continue;
		}
		if (ret < 0) {
			if (copied == 0)
				copied = ret;
			break;
		}

		dma_sync_single_for_cpu(ctx->sp_dev, s->bus_addr,
					LPU_DMA_PAGE_SZ, DMA_FROM_DEVICE);

		avail = s->valid_bytes - ctx->read_offset;
		to_copy = min_t(u32, avail, (u32)(count - copied));

		if (copy_to_user(buf + copied, (u8 *)s->kaddr + ctx->read_offset, to_copy)) {
			if (copied == 0)
				copied = -EFAULT;
			break;
		}

		copied += to_copy;
		ctx->read_offset += to_copy;

		if (ctx->read_offset >= s->valid_bytes) {
			ctx->read_offset = 0;
			tb100_sp_free_zc_dma_req(ctx->sp_dev, ctx->zc_sess_id, s->hw_lli);
			s->hw_lli = NULL;
			lpu_arm_slot(ctx, idx);
			ctx->cons_idx = (idx + 1) % LPU_RING_SLOTS;
		}
	}

	mutex_unlock(&ctx->lock);
	return copied;
}
static unsigned int tb100_lpu_poll(struct file *file, poll_table *wait)
{
	struct tb100_lpu_ctx *ctx = file->private_data;
	unsigned int mask = 0;

	if (!ctx)
		return POLLERR;

	poll_wait(file, &ctx->wq, wait);

	mutex_lock(&ctx->lock);
	if (!ctx->running) {
		if (lpu_start_hw(ctx) < 0) {
			mutex_unlock(&ctx->lock);
			return POLLERR;
		}
	}

	if (lpu_slot_ready(ctx, ctx->cons_idx) > 0)
		mask |= POLLIN | POLLRDNORM;
	mutex_unlock(&ctx->lock);

	return mask;
}

static int tb100_lpu_mmap(struct file *file, struct vm_area_struct *vma)
{
	struct tb100_lpu_ctx *ctx = file->private_data;

	if (!ctx)
		return -ENODEV;

	/* Verhindert mmap(), falls bereits ein klassischer read()-Offset aktiv ist */
	if (ctx->read_offset != 0)
		return -EBUSY;

	vma->vm_private_data = ctx;
	vma->vm_flags |= VM_DONTEXPAND | VM_DONTDUMP;
	vma->vm_ops = &tb100_lpu_vm_ops;

	return 0;
}

static long tb100_lpu_ioctl(struct file *file, unsigned int cmd, unsigned long arg)
{
	struct tb100_lpu_ctx *ctx = file->private_data;
	u32 val;
	int ret = 0;

	if (!ctx)
		return -ENODEV;

	mutex_lock(&ctx->lock);

	switch (cmd) {
	case LPU_IOC_RESET:
		if (ctx->running)
			lpu_stop_hw(ctx);
		ctx->cfg_chunk = LPU_DEF_CHUNK;
		ctx->mmap_enabled = false;
		ctx->read_offset = 0;
		break;

	case LPU_IOC_GET_CFG:
		val = ctx->cfg_chunk;
		if (ctx->mmap_enabled)
			val |= 0x10000000;
		if (arg && copy_to_user((void __user *)arg, &val, sizeof(val)))
			ret = -EFAULT;
		break;

	case LPU_IOC_SET_CFG:
		if (ctx->running && (arg & 0x10000000)) {
			ret = -EBUSY;
			break;
		}
		val = (u32)(arg & 0x00ffffff);
		if (val == 0)
			val = LPU_DEF_CHUNK;
		if (val > 0x1ffc)
			val = 0x1ffc;
		ctx->cfg_chunk = val;
		ctx->mmap_enabled = (arg & 0x10000000) ? true : false;
		break;

	case LPU_IOC_MMAP_SETUP:
		if (ctx->running || arg > 2) {
			ret = -EINVAL;
			break;
		}
		ctx->mmap_enabled = true;
		ctx->cfg_chunk = LPU_DEF_CHUNK;
		break;

	case LPU_IOC_START:
		ret = lpu_start_hw(ctx);
		break;

	default:
		ret = -ENOTTY;
		break;
	}

	mutex_unlock(&ctx->lock);
	return ret;
}

static int tb100_lpu_open(struct inode *inode, struct file *file)
{
	struct dvb_device *dvbdev = file->private_data;
	struct tb100_lpu_ctx *ctx = dvbdev ? dvbdev->priv : NULL;

	if (!ctx)
		return -ENODEV;

	mutex_lock(&ctx->lock);
	if (ctx->in_use) {
		mutex_unlock(&ctx->lock);
		return -EBUSY;
	}
	ctx->in_use = true;
	file->private_data = ctx;
	mutex_unlock(&ctx->lock);

	return 0;
}

static int tb100_lpu_release(struct inode *inode, struct file *file)
{
	struct tb100_lpu_ctx *ctx = file->private_data;

	if (!ctx)
		return 0;

	mutex_lock(&ctx->lock);
	if (ctx->running)
		lpu_stop_hw(ctx);
	ctx->in_use = false;
	mutex_unlock(&ctx->lock);

	return 0;
}

static const struct file_operations tb100_lpu_fops = {
	.owner		= THIS_MODULE,
	.open		= tb100_lpu_open,
	.release	= tb100_lpu_release,
	.read		= tb100_lpu_read,
	.poll		= tb100_lpu_poll,
	.mmap		= tb100_lpu_mmap,
	.unlocked_ioctl	= tb100_lpu_ioctl,
	.llseek		= noop_llseek,
};

static struct dvb_device dvbdev_sec = {
	.priv		= NULL,
	.users		= 1,
	.readers	= 1,
	.writers	= 1,
	.fops		= &tb100_lpu_fops,
};

/*
 * Wird von tb100_adapter.c aufgerufen:
 * tb100_dvblpu_create(priv->dvb_adapter, sp_pdev, tsin_port + 0x10, tsin_port + 0x10)
 */
struct tb100_lpu_ctx *tb100_dvblpu_create(struct dvb_adapter *adap,
					  struct platform_device *sp_pdev,
					  u32 param3, u32 param4)
{
	struct tb100_lpu_ctx *ctx;
	int ret;

	if (!adap)
		return NULL;

	ctx = kzalloc(sizeof(*ctx), GFP_KERNEL);
	if (!ctx)
		return NULL;

	ctx->adap = adap;
	ctx->sp_dev = sp_pdev ? &sp_pdev->dev : NULL;
	ctx->zc_sess_id = -1;
	ctx->cfg_chunk = LPU_DEF_CHUNK;
	mutex_init(&ctx->lock);
	init_waitqueue_head(&ctx->wq);

	ret = dvb_register_device(adap, &ctx->dvbdev, &dvbdev_sec,
				  ctx, DVB_DEVICE_SEC);
	if (ret < 0) {
		kfree(ctx);
		return NULL;
	}

	dev_info(adap->device, "TB100 LPU registered /dev/dvb/adapter%d/sec0 (Zero-Copy ready)\n",
		 adap->num);
	return ctx;
}
EXPORT_SYMBOL(tb100_dvblpu_create);

int tb100_dvblpu_destroy(struct tb100_lpu_ctx *ctx)
{
	if (!ctx)
		return -ENODEV;

	mutex_lock(&ctx->lock);
	if (ctx->running)
		lpu_stop_hw(ctx);
	mutex_unlock(&ctx->lock);

	if (ctx->dvbdev)
		dvb_unregister_device(ctx->dvbdev);

	kfree(ctx);
        return 0;
}
EXPORT_SYMBOL(tb100_dvblpu_destroy);

MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("Abilis TB100 DVB LPU Driver with 8KB Demand-Paging Zero-Copy");
MODULE_AUTHOR("reconstructed");

