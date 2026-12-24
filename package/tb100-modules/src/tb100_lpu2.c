/*
 * TB100 LPU skeleton – with get_next_chunk and DMA slot handling.
 *
 * Based on disassembly of lpu_start_session and lpu_get_next_chunk
 * and earlier analysis (256 slots of 0x14 bytes, done = (status & 0x18) == 8).
 */
#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/slab.h>
#include <linux/mutex.h>
#include <linux/delay.h>
#include <linux/dma-mapping.h>
#include <linux/fs.h>
#include <linux/poll.h>
#include <linux/mm.h>
#include <linux/splice.h>

extern int tb100_sp_create_zc_session(void *ptr, u32 value, u32 size);
extern int tb100_sp_delete_session(u32 session_id);
extern int tb100_sp_add_filter(u32 session_id, void *filter);
extern int tb100_sp_start_session(u32 session_id);
extern int tb100_sp_stop_session(u32 session_id);
extern int tb100_sp_add_zc_dma_req(void *req);
extern int tb100_sp_query_zc_dma_req(void *req);
struct sp_event;   /* forward */
extern int tb100_sp_event_handler_register(void (*handler)(void *priv, struct sp_event *ev), void *priv);

#define LPU_SLOT_COUNT  8
#define LPU_PAGE_SIZE   0x2000          /* 8 KiB as seen in alloc calls */

struct lpu_slot {
	void *page;             /* +0x00 */
	void *virt;             /* +0x04 */
	u32   dma_addr;         /* +0x08 */
	u32   len;              /* +0x0c */
	u32   status;           /* +0x10 */
} __packed;

struct lpu_filter {
	u8  type;
	u16 pid;
	u16 flags;
} __packed;

struct lpu_dma_req {
	void *page;
	u32   dma_addr;
	s32   ret;
	u32   field12;
	u32   field16;
};

struct lpu_ctx {
	void *adapter;
	void *fe;
	u32 flags;
	u32 session_id;
	u32 state_flags;
	bool session_valid;         /* true once create succeeded */
	void *session_ctx;
	u32 zc_value;
	struct mutex lock;
	struct lpu_slot slots[LPU_SLOT_COUNT];
	int slot_count;
	int consumer;           /* next slot to consume */
};

static struct lpu_ctx *g_lpu;

static void lpu_event_handler(void *priv, void *ev)
{
	struct lpu_ctx *ctx = priv;
	struct {
		u32 type;
		u32 session_id;
		u32 data[6];
	} *e = ev;

	pr_info("lpu: event type=0x%x session=%u data0=0x%x\n",
		e->type, e->session_id, e->data[0]);

	/* If this is a ZC-done event, mark the corresponding slot as done.
	 * The original query just reads the local status; we set it here.
	 */
	if ((e->type & 0xff) == 1 && ctx && ctx->slot_count > 0) {
		u32 idx = e->data[0] % ctx->slot_count;
		ctx->slots[idx].status = 0x8;   /* done bit */
		pr_info("lpu: marked slot %u as done\n", idx);
	}
}

/* Allocate and submit DMA requests for the slots (simplified loop from start_session) */
static int lpu_alloc_dma_slots(struct lpu_ctx *ctx)
{
	int i, ret;
	struct lpu_dma_req req;

	for (i = 0; i < LPU_SLOT_COUNT; i++) {
		struct lpu_slot *s = &ctx->slots[i];

		s->page = (void *)__get_free_pages(GFP_KERNEL, get_order(LPU_PAGE_SIZE));
		if (!s->page) {
			pr_err("lpu: failed to alloc page for slot %d\n", i);
			return -ENOMEM;
		}
		s->virt = s->page;
		s->len = LPU_PAGE_SIZE;
		s->status = 0;

		/* Real DMA mapping */
		s->dma_addr = dma_map_single(NULL, s->page, LPU_PAGE_SIZE, DMA_FROM_DEVICE);
		if (dma_mapping_error(NULL, s->dma_addr)) {
			pr_err("lpu: dma_map failed for slot %d\n", i);
			free_pages((unsigned long)s->page, get_order(LPU_PAGE_SIZE));
			s->page = NULL;
			return -ENOMEM;
		}
		/* Ensure CPU cache is invalidated before device writes */
		dma_sync_single_for_device(NULL, s->dma_addr, LPU_PAGE_SIZE, DMA_FROM_DEVICE);

		memset(&req, 0, sizeof(req));
		req.page = s->page;
		req.dma_addr = s->dma_addr;
		req.field12 = s->len;

		ret = tb100_sp_add_zc_dma_req(&req);
		if (ret < 0) {
			pr_warn("lpu: add_zc_dma_req slot %d failed: %d\n", i, ret);
			free_pages((unsigned long)s->page, get_order(LPU_PAGE_SIZE));
			s->page = NULL;
			continue;
		}
		s->status = req.ret;
		pr_info("lpu: slot %d submitted (status=0x%x)\n", i, s->status);
	}
	ctx->slot_count = LPU_SLOT_COUNT;
	return 0;
}

/* Simplified lpu_get_next_chunk – polls until a slot is done */
static int lpu_get_next_chunk(struct lpu_ctx *ctx, void **buf, u32 *len)
{
	int i, ret;
	struct lpu_dma_req req;

	if (!ctx->session_valid)
		return -EINVAL;

	for (i = 0; i < ctx->slot_count; i++) {
		int idx = (ctx->consumer + i) % ctx->slot_count;
		struct lpu_slot *s = &ctx->slots[idx];

		if (!s->page)
			continue;

		/* Prefer locally set status (from event handler) */
		if ((s->status & 0x18) == 8) {
			dma_sync_single_for_cpu(NULL, s->dma_addr, s->len, DMA_FROM_DEVICE);
			*buf = s->virt;
			*len = s->len;
			ctx->consumer = (idx + 1) % ctx->slot_count;
			/* Reset status so it can be reused */
			s->status = 0;
			pr_info("lpu: chunk ready slot %d (local status)\n", idx);
			return 0;
		}

		/* Fallback: query the SP */
		memset(&req, 0, sizeof(req));
		req.page = s->page;
		req.dma_addr = s->dma_addr;

		ret = tb100_sp_query_zc_dma_req(&req);
		if (ret < 0)
			continue;

		s->status = req.ret;

		if ((s->status & 0x18) == 8) {
			dma_sync_single_for_cpu(NULL, s->dma_addr, s->len, DMA_FROM_DEVICE);
			*buf = s->virt;
			*len = s->len;
			ctx->consumer = (idx + 1) % ctx->slot_count;
			s->status = 0;
			pr_info("lpu: chunk ready slot %d (query status=0x%x)\n", idx, req.ret);
			return 0;
		}
	}
	return -EAGAIN;
}

static int lpu_start_session(struct lpu_ctx *ctx)
{
	int ret;
	struct lpu_filter filt = { .type = 1, .pid = 0x100, .flags = 0xffff };

	pr_info("lpu: start_session\n");

	ret = tb100_sp_event_handler_register(lpu_event_handler, ctx);
	if (ret)
		pr_warn("lpu: event_handler_register: %d\n", ret);

	ret = tb100_sp_create_zc_session(ctx->session_ctx, ctx->zc_value, 256);
	if (ret < 0) {
		pr_err("lpu: create_zc_session failed: %d\n", ret);
		return ret;
	}
	ctx->session_id = ret;
	ctx->session_valid = true;
	pr_info("lpu: session id = %u\n", ctx->session_id);

	ret = tb100_sp_add_filter(ctx->session_id, &filt);
	if (ret < 0)
		pr_warn("lpu: add_filter: %d\n", ret);

	ret = tb100_sp_start_session(ctx->session_id);
	if (ret < 0) {
		pr_err("lpu: start_session: %d\n", ret);
		return ret;
	}
	ctx->state_flags |= 1;

	/* Allocate and submit DMA slots */
	ret = lpu_alloc_dma_slots(ctx);
	if (ret)
		pr_warn("lpu: dma slot alloc: %d\n", ret);

	pr_info("lpu: session started\n");
	return 0;
}

static void lpu_stop_session(struct lpu_ctx *ctx)
{
	int i;

	if (!ctx->session_valid)
		return;

	pr_info("lpu: stop_session id=%u\n", ctx->session_id);
	tb100_sp_stop_session(ctx->session_id);
	tb100_sp_delete_session(ctx->session_id);

	for (i = 0; i < ctx->slot_count; i++) {
		if (ctx->slots[i].page) {
			dma_unmap_single(NULL, ctx->slots[i].dma_addr,
					 LPU_PAGE_SIZE, DMA_FROM_DEVICE);
			free_pages((unsigned long)ctx->slots[i].page,
				   get_order(LPU_PAGE_SIZE));
			ctx->slots[i].page = NULL;
		}
	}
	ctx->slot_count = 0;
	ctx->session_id = 0;
	ctx->session_valid = false;
	ctx->state_flags &= ~1;
}

static struct lpu_ctx *lpu_create(void *adapter, void *fe, u32 flags)
{
	struct lpu_ctx *ctx;
	printk(KERN_INFO "lpu: lpu_create called\n");
	static u32 dummy_ctx[64];

	ctx = kzalloc(sizeof(*ctx), GFP_KERNEL);
	if (!ctx)
		return NULL;

	mutex_init(&ctx->lock);
	ctx->adapter = adapter;
	ctx->fe = fe;
	ctx->flags = flags;
	ctx->session_ctx = dummy_ctx;
	ctx->zc_value = 1;

	return ctx;
}

struct lpu_ctx *tb100_dvblpu_create(void *adapter, void *fe, u32 flags)
{
	struct lpu_ctx *ctx;
	printk(KERN_INFO "lpu: tb100_dvblpu_create called (adapter=%p fe=%p flags=0x%x)\n",
	       adapter, fe, flags);
	ctx = lpu_create(adapter, fe, flags);
	printk(KERN_INFO "lpu: tb100_dvblpu_create returning %p\n", ctx);
	return ctx;
}
EXPORT_SYMBOL(tb100_dvblpu_create);

void tb100_dvblpu_destroy(struct lpu_ctx *ctx)
{
	if (!ctx)
		return;
	lpu_stop_session(ctx);
	kfree(ctx);
}
EXPORT_SYMBOL(tb100_dvblpu_destroy);

/* -------------------------------------------------------------------------
 * File operations (stubs for /dev/dvb/adapterX/sec0)
 * ------------------------------------------------------------------------- */

static int tb100_lpu_open(struct inode *inode, struct file *file)
{
	struct lpu_ctx *ctx = g_lpu;
	printk(KERN_INFO "lpu: open (ctx=%p)\n", ctx);
	if (!ctx)
		return -ENODEV;
	file->private_data = ctx;
	return 0;
}

static int tb100_lpu_release(struct inode *inode, struct file *file)
{
	printk(KERN_INFO "lpu: release\n");
	return 0;
}

static ssize_t tb100_lpu_read(struct file *file, char __user *buf,
			      size_t count, loff_t *ppos)
{
	struct lpu_ctx *ctx = file->private_data;
	void *chunk;
	u32 len;
	int ret;

	printk(KERN_INFO "lpu: read (count=%zu)\n", count);

	if (!ctx)
		return -ENODEV;

	ret = lpu_get_next_chunk(ctx, &chunk, &len);
	if (ret)
		return 0;   /* no data yet */

	if (len > count)
		len = count;

	/* Avoid copy_to_user on this old ARC kernel (lp_end/lp_start asm issue) */
	if (access_ok(VERIFY_WRITE, buf, len))
		memcpy(buf, chunk, len);
	else
		return -EFAULT;

	return len;
}

static long tb100_lpu_ioctl(struct file *file, unsigned int cmd, unsigned long arg)
{
	struct lpu_ctx *ctx = file->private_data;
	u32 val = 0;

	printk(KERN_INFO "lpu: ioctl cmd=0x%x arg=%lx\n", cmd, arg);

	if (!ctx)
		return -ENODEV;

	switch (cmd) {
	case 0x40044c3d: /* LPU_IOC_RESET */
		printk(KERN_INFO "lpu: LPU_IOC_RESET\n");
		/* Original resets internal state; we just log */
		return 0;

	case 0x80044c3c: /* LPU_IOC_GET_CFG */
		printk(KERN_INFO "lpu: LPU_IOC_GET_CFG\n");
		/* Original returns a config word; we return 0 for now */
		if (arg && access_ok(VERIFY_WRITE, (void __user *)arg, sizeof(val)))
			memcpy((void *)arg, &val, sizeof(val));
		else if (arg)
			return -EFAULT;
		return 0;

	case 0x40044c3b: /* LPU_IOC_SET_CFG */
		printk(KERN_INFO "lpu: LPU_IOC_SET_CFG\n");
		/* Original stores a config value; we accept it */
		return 0;

	default:
		printk(KERN_INFO "lpu: unknown ioctl 0x%x\n", cmd);
		return -ENOTTY;
	}
}

static unsigned int tb100_lpu_poll(struct file *file, poll_table *wait)
{
	struct lpu_ctx *ctx = file->private_data;
	unsigned int mask = 0;

	printk(KERN_INFO "lpu: poll\n");

	if (!ctx)
		return POLLERR;

	/* For now always report readable so the pump thread doesn't block forever */
	mask |= POLLIN | POLLRDNORM;
	return mask;
}

static int tb100_lpu_mmap(struct file *file, struct vm_area_struct *vma)
{
	printk(KERN_INFO "lpu: mmap (offset=%lx size=%lu)\n",
	       vma->vm_pgoff << PAGE_SHIFT,
	       vma->vm_end - vma->vm_start);

	/* Original maps DMA pages; we reject for now */
	return -EINVAL;
}

/* -------------------------------------------------------------------------
 * Additional file operations (reconstructed)
 * ------------------------------------------------------------------------- */

static int tb100_lpu_release_page(struct pipe_inode_info *pipe, struct pipe_buffer *buf)
{
	printk(KERN_INFO "lpu: release_page\n");
	/* Original is mostly a nop or simple page put; we do nothing */
	return 0;
}

static unsigned int tb100_lpu_poll_checker(struct file *file, poll_table *wait)
{
	printk(KERN_INFO "lpu: poll_checker\n");
	/* Original checks internal state; we just call the normal poll */
	return tb100_lpu_poll(file, wait);
}

static ssize_t tb100_lpu_splice_read(struct file *file, loff_t *ppos,
				     struct pipe_inode_info *pipe, size_t len,
				     unsigned int flags)
{
	printk(KERN_INFO "lpu: splice_read (len=%zu)\n", len);
	/* Original splices DMA pages into the pipe.
	 * For now fall back to a simple read into a temporary buffer.
	 */
	return -EINVAL;
}

static const struct file_operations tb100_lpu_fops = {
	.owner          = THIS_MODULE,
	.open           = tb100_lpu_open,
	.release        = tb100_lpu_release,
	.read           = tb100_lpu_read,
	.poll           = tb100_lpu_poll,
	.mmap           = tb100_lpu_mmap,
	.unlocked_ioctl = tb100_lpu_ioctl,
	.splice_read    = tb100_lpu_splice_read,
};

/* Expose fops so the adapter can use them if needed */
const struct file_operations *tb100_lpu_get_fops(void)
{
	return &tb100_lpu_fops;
}
EXPORT_SYMBOL(tb100_lpu_get_fops);
/* -------------------------------------------------------------------------
 * Session data (reconstructed from disassembly)
 * ------------------------------------------------------------------------- */

extern int tb100_sp_set_session_data(u32 session_id, void *data, u16 len);
extern int tb100_sp_get_session_data(u32 session_id, void *data, u16 *len);

static int lpu_set_session_data(struct lpu_ctx *ctx, const void *data, u16 len)
{
	u8 buf[8];
	int ret;

	if (!ctx || !ctx->session_valid)
		return -EINVAL;

	printk(KERN_INFO "lpu: set_session_data id=%u len=%u\n", ctx->session_id, len);

	memset(buf, 0, sizeof(buf));
	if (len > 4)
		len = 4;
	if (data)
		memcpy(buf + 2, data, len);

	ret = tb100_sp_set_session_data(ctx->session_id, buf + 2, len);
	return ret;
}

static int lpu_get_session_data(struct lpu_ctx *ctx, void *data, u16 *len)
{
	u8 buf[16];
	u16 out_len = sizeof(buf);
	int ret;

	if (!ctx || !ctx->session_valid || !len)
		return -EINVAL;

	printk(KERN_INFO "lpu: get_session_data id=%u\n", ctx->session_id);

	ret = tb100_sp_get_session_data(ctx->session_id, buf, &out_len);
	if (ret)
		return ret;

	if (*len > out_len)
		*len = out_len;
	if (data)
		memcpy(data, buf, *len);

	return 0;
}

static void lpu_test_chunk(struct lpu_ctx *ctx)
{
	void *buf;
	u32 len;
	int ret, tries = 5;

	while (tries--) {
		ret = lpu_get_next_chunk(ctx, &buf, &len);
		if (ret == 0) {
			pr_info("lpu: got chunk %p len=%u\n", buf, len);
			return;
		}
		msleep(100);
	}
	pr_info("lpu: no chunk ready yet\n");
}

static int __init lpu_init(void)
{
	pr_info("lpu: skeleton loaded\n");
	g_lpu = lpu_create(NULL, NULL, 0);
	if (!g_lpu)
		return -ENOMEM;

	if (lpu_start_session(g_lpu) == 0)
		lpu_test_chunk(g_lpu);

	return 0;
}

static void __exit lpu_exit(void)
{
	if (g_lpu) {
		tb100_dvblpu_destroy(g_lpu);
		g_lpu = NULL;
	}
	pr_info("lpu: skeleton unloaded\n");
}

module_init(lpu_init);
module_exit(lpu_exit);

MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("TB100 LPU skeleton with get_next_chunk");
MODULE_AUTHOR("reconstructed");
