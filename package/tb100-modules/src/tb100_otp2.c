#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/init.h>
#include <linux/fs.h>
#include <linux/io.h>
#include <linux/interrupt.h>
#include <linux/mutex.h>
#include <linux/wait.h>
#include <linux/sched.h>
#include <linux/slab.h>
#include <linux/platform_device.h>
#include <linux/miscdevice.h>
#include <linux/debugfs.h>
#include <linux/seq_file.h>
#include <linux/uaccess.h>

/* Workaround für GCC-ARC Inline-Assembler-Fehler (lp_start / lp_end in uaccess.h) */
static inline unsigned long tb100_otp_copy_to_user(void __user *to, const void *from, unsigned long n)
{
	if (!access_ok(VERIFY_WRITE, to, n))
		return n;
	memcpy((__force void *)to, from, n);
	return 0;
}

static inline unsigned long tb100_otp_copy_from_user(void *to, const void __user *from, unsigned long n)
{
	if (!access_ok(VERIFY_READ, from, n))
		return n;
	memcpy(to, (__force const void *)from, n);
	return 0;
}

#undef copy_to_user
#undef copy_from_user
#define copy_to_user(to, from, n)	tb100_otp_copy_to_user((to), (from), (n))
#define copy_from_user(to, from, n)	tb100_otp_copy_from_user((to), (from), (n))

/* Hardware-Register-Offsets des TB100 OTP Controllers */
#define OTP_REG_CMD		0x00
#define OTP_REG_CTRL		0x04
#define OTP_REG_TIMING		0x88
#define OTP_REG_DATA_HIGH	0x8c

/* Control-Bits */
#define OTP_CTRL_WR_EN		BIT(0)
#define OTP_CTRL_RD_EN		BIT(1)
#define OTP_CTRL_IRQ_ACK	BIT(3)
#define OTP_CTRL_PROG_OK	BIT(17)	/* 0x20000 */
#define OTP_CTRL_IRQ_EN		BIT(17)

/* IOCTL-Kommandos (exakt aus dem Original-Binary) */
#define OTP_IOC_WRITE_BITS	0x800c4c51U	/* -0x7ff3b3af */
#define OTP_IOC_READ_WORD	0xc0084c53U	/* -0x3ff7b3ad */
#define OTP_IOC_READ_SHADOW	0x800c4c55U	/* -0x7ff3b3ab */

struct otp_shadow_req {
	u32 count;
	u32 bit_addr;
	u32 __user *buf;
};

struct otp_word_req {
	u32 bit_addr;
	u32 __user *val;
};

struct otp_write_req {
	u32 count;
	u32 __user *addrs;
	u32 __user *results;
};

struct tb100_otp_dev {
	struct mutex lock;		/* +0x00 */
	void __iomem *base;		/* +0x0c */
	wait_queue_head_t wq;		/* +0x10 */
	u32 irq_cnt;			/* +0x18 */
	u32 active;			/* +0x1c */
	struct miscdevice miscdev;	/* +0x20 */
	int irq;			/* +0x5c */
	int irq_registered;		/* +0x60 */
	struct dentry *dbg_dir;		/* +0x64 */
};
/* --- Low-Level Hardware-Zugriffe --- */

static irqreturn_t tb100_otp_irq(int irq, void *dev_id)
{
	struct tb100_otp_dev *otp = dev_id;
	u32 ctrl;

	otp->irq_cnt++;
	wake_up_interruptible(&otp->wq);

	ctrl = readl(otp->base + OTP_REG_CTRL);
	ctrl = (ctrl & ~OTP_CTRL_IRQ_EN) | OTP_CTRL_IRQ_ACK;
	writel(ctrl, otp->base + OTP_REG_CTRL);

	return IRQ_HANDLED;
}

static int otp_wait_irq(struct tb100_otp_dev *otp, u32 prev_cnt)
{
	return wait_event_interruptible(otp->wq, otp->irq_cnt != prev_cnt);
}

static int otp_rd_byte(struct tb100_otp_dev *otp, u8 *buf, const u32 *bit_addrs, int count)
{
	int i;

	if (count < 1)
		return 0;

	if (bit_addrs[0] > 0x1fff)
		return -EINVAL;

	for (i = 0; i < count; i++) {
		u32 addr = bit_addrs[i];
		u32 reg_off, shift, val, prev_cnt, ctrl;

		if ((int)addr < 0x400) {
			u32 tmp = ((int)addr < 0) ? (addr + 7) : addr;
			u32 byte_idx = (tmp >> 3) + 0x10;
			shift = (byte_idx & 3) << 3;
			reg_off = byte_idx & ~3U;
		} else {
			shift = 0;
			reg_off = OTP_REG_DATA_HIGH;
		}

		ctrl = readl(otp->base + OTP_REG_CTRL);
		writel(ctrl | OTP_CTRL_RD_EN, otp->base + OTP_REG_CTRL);

		prev_cnt = otp->irq_cnt;
		writel(addr, otp->base + OTP_REG_CMD);

		if (otp->irq_cnt == prev_cnt && otp->active)
			otp_wait_irq(otp, prev_cnt);

		val = readl(otp->base + reg_off);

		ctrl = readl(otp->base + OTP_REG_CTRL);
		writel(ctrl & ~OTP_CTRL_RD_EN, otp->base + OTP_REG_CTRL);

		buf[i] = (u8)(val >> shift);
	}

	return 0;
}

static int otp_wr_bit(struct tb100_otp_dev *otp, u32 *bit_addrs, int count)
{
	int i, err = 0;

	if (count < 1)
		return 0;

	if (bit_addrs[0] > 0x1fff)
		return -EINVAL;

	for (i = 0; i < count; i++) {
		u32 addr = bit_addrs[i];
		u32 prev_cnt, ctrl;

		ctrl = readl(otp->base + OTP_REG_CTRL);
		writel(ctrl | OTP_CTRL_WR_EN, otp->base + OTP_REG_CTRL);

		prev_cnt = otp->irq_cnt;
		writel(addr, otp->base + OTP_REG_CMD);

		if (otp->irq_cnt == prev_cnt && otp->active)
			otp_wait_irq(otp, prev_cnt);

		ctrl = readl(otp->base + OTP_REG_CTRL);
		writel(ctrl & ~OTP_CTRL_WR_EN, otp->base + OTP_REG_CTRL);

		if (!(ctrl & OTP_CTRL_PROG_OK)) {
			err = -EIO;
			bit_addrs[i] ^= 0x80000000U;
		}
	}

	return err;
}

static int otp_rd_shadowreg(struct tb100_otp_dev *otp, u32 bit_addr, u32 *dst, int count)
{
	int i;

	if (bit_addr >= 0x400 || (int)(count * 0x20 + bit_addr) >= 0x400)
		return -EINVAL;

	for (i = 0; i < count; i++) {
		u32 tmp = ((int)bit_addr < 0) ? (bit_addr + 7) : bit_addr;
		u32 reg_off = ((tmp >> 3) + 0x10U) & ~3U;

		dst[i] = readl(otp->base + reg_off);
		bit_addr += 0x20;
	}

	return 0;
}
/* --- File-Operations & IOCTL --- */

static int otp_open(struct inode *inode, struct file *file)
{
	struct miscdevice *mdev = file->private_data;
	struct tb100_otp_dev *otp = container_of(mdev, struct tb100_otp_dev, miscdev);

	file->private_data = otp;
	return 0;
}

static int otp_release(struct inode *inode, struct file *file)
{
	return 0;
}

static long tb100_otp_ioctl(struct file *file, unsigned int cmd, unsigned long arg)
{
	struct tb100_otp_dev *otp = file->private_data;
	void __user *uarg = (void __user *)arg;
	int ret = 0;

	if (!otp)
		return -ENODEV;

	if (mutex_lock_interruptible(&otp->lock))
		return -ERESTARTSYS;

	switch (cmd) {
	case OTP_IOC_READ_SHADOW: {
		struct otp_shadow_req req;
		u32 *kbuf;

		if (copy_from_user(&req, uarg, sizeof(req))) {
			ret = -EFAULT;
			break;
		}
		if (req.count == 0 || req.count > 0x100) {
			ret = -EINVAL;
			break;
		}
		kbuf = kzalloc(req.count * sizeof(u32), GFP_KERNEL);
		if (!kbuf) {
			ret = -ENOMEM;
			break;
		}
		ret = otp_rd_shadowreg(otp, req.bit_addr, kbuf, req.count);
		if (!ret && copy_to_user(req.buf, kbuf, req.count * sizeof(u32)))
			ret = -EFAULT;
		kfree(kbuf);
		break;
	}

	case OTP_IOC_READ_WORD: {
		struct otp_word_req req;
		u32 base_addr, word_val = 0;
		u8 byte_val;
		int bit;

		if (copy_from_user(&req, uarg, sizeof(req))) {
			ret = -EFAULT;
			break;
		}
		base_addr = req.bit_addr & ~0x1fU;
		for (bit = 0; bit < 32; bit += 8) {
			u32 cur = base_addr + bit;
			ret = otp_rd_byte(otp, &byte_val, &cur, 1);
			if (ret)
				break;
			word_val |= ((u32)byte_val << bit);
		}
		if (!ret && copy_to_user(req.val, &word_val, sizeof(word_val)))
			ret = -EFAULT;
		break;
	}

	case OTP_IOC_WRITE_BITS: {
		struct otp_write_req req;
		u32 *kaddrs;

		if (copy_from_user(&req, uarg, sizeof(req))) {
			ret = -EFAULT;
			break;
		}
		if (req.count == 0 || req.count > 0x100) {
			ret = -EINVAL;
			break;
		}
		kaddrs = kzalloc(req.count * sizeof(u32), GFP_KERNEL);
		if (!kaddrs) {
			ret = -ENOMEM;
			break;
		}
		if (copy_from_user(kaddrs, req.addrs, req.count * sizeof(u32))) {
			kfree(kaddrs);
			ret = -EFAULT;
			break;
		}
		ret = otp_wr_bit(otp, kaddrs, req.count);
		if (copy_to_user(req.results, kaddrs, req.count * sizeof(u32)))
			ret = -EFAULT;
		kfree(kaddrs);
		break;
	}

	default:
		ret = -ENOTTY;
		break;
	}

	mutex_unlock(&otp->lock);
	return ret;
}

static const struct file_operations tb100_otp_fops = {
	.owner		= THIS_MODULE,
	.open		= otp_open,
	.release	= otp_release,
	.unlocked_ioctl	= tb100_otp_ioctl,
	.llseek		= noop_llseek,
};

/* --- Debugfs --- */

static int tb100_otp_show_status(struct seq_file *s, void *unused)
{
	struct tb100_otp_dev *otp = s->private;

	if (!otp)
		return -ENODEV;

	seq_printf(s, "irq_cnt: %u\n", otp->irq_cnt);
	return 0;
}

static int tb100_otp_debugfs_open(struct inode *inode, struct file *file)
{
	return single_open(file, tb100_otp_show_status, inode->i_private);
}

static const struct file_operations tb100_otp_debugfs_fops = {
	.owner		= THIS_MODULE,
	.open		= tb100_otp_debugfs_open,
	.read		= seq_read,
	.llseek		= seq_lseek,
	.release	= single_release,
};

/* --- Platform Driver Probe / Remove --- */

static int tb100_otp_probe(struct platform_device *pdev)
{
	struct tb100_otp_dev *otp;
	struct resource *res;
	u32 timing;
	int ret;

	res = platform_get_resource(pdev, IORESOURCE_MEM, 0);
	if (!res) {
		dev_err(&pdev->dev, "missing memory resource\n");
		return -EINVAL;
	}

	otp = devm_kzalloc(&pdev->dev, sizeof(*otp), GFP_KERNEL);
	if (!otp)
		return -ENOMEM;

	otp->irq = platform_get_irq(pdev, 0);
	if (otp->irq < 0) {
		dev_err(&pdev->dev, "missing irq resource\n");
		return -ENODEV;
	}

	if (!devm_request_mem_region(&pdev->dev, res->start, resource_size(res), pdev->name)) {
		dev_err(&pdev->dev, "memory region busy\n");
		return -EBUSY;
	}

	otp->base = devm_ioremap(&pdev->dev, res->start, resource_size(res));
	if (!otp->base) {
		dev_err(&pdev->dev, "ioremap failed\n");
		return -ENOMEM;
	}

	mutex_init(&otp->lock);
	init_waitqueue_head(&otp->wq);
	otp->irq_cnt = 0;
	otp->active = 2;

	otp->miscdev.minor = MISC_DYNAMIC_MINOR;
	otp->miscdev.name = "otp";
	otp->miscdev.fops = &tb100_otp_fops;
	otp->miscdev.parent = &pdev->dev;

	ret = misc_register(&otp->miscdev);
	if (ret) {
		dev_err(&pdev->dev, "misc_register failed: %d\n", ret);
		return ret;
	}

	ret = devm_request_irq(&pdev->dev, otp->irq, tb100_otp_irq, 0, pdev->name, otp);
	if (ret) {
		dev_err(&pdev->dev, "request_irq failed: %d\n", ret);
		misc_deregister(&otp->miscdev);
		return ret;
	}
	otp->irq_registered = 1;

	/* Timing-Register 0x88 wie im Original konfigurieren */
	timing = readl(otp->base + OTP_REG_TIMING);
	timing = (timing & 0xfff003ffU) | 0x29800U;
	timing = (timing & 0xfffffc00U) | 0x298U;
	writel(timing, otp->base + OTP_REG_TIMING);

	otp->dbg_dir = debugfs_create_dir("otp", NULL);
	if (!IS_ERR_OR_NULL(otp->dbg_dir))
		debugfs_create_file("status", 0444, otp->dbg_dir, otp, &tb100_otp_debugfs_fops);

	platform_set_drvdata(pdev, otp);
	dev_info(&pdev->dev, "TB100 OTP driver initialized (/dev/otp)\n");
	return 0;
}

static int tb100_otp_remove(struct platform_device *pdev)
{
	struct tb100_otp_dev *otp = platform_get_drvdata(pdev);

	if (!otp)
		return -ENODEV;

	debugfs_remove_recursive(otp->dbg_dir);
	misc_deregister(&otp->miscdev);
	return 0;
}

static const struct of_device_id tb100_otp_of_match[] = {
	{ .compatible = "abilis,tb100-otp" },
	{ /* sentinel */ }
};
MODULE_DEVICE_TABLE(of, tb100_otp_of_match);

static struct platform_driver tb100_otp_driver = {
	.probe		= tb100_otp_probe,
	.remove		= tb100_otp_remove,
	.driver		= {
		.name		= "tb100-otp",
		.owner		= THIS_MODULE,
		.of_match_table	= tb100_otp_of_match,
	},
};

module_platform_driver(tb100_otp_driver);

MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("Abilis TB100 OTP Controller Driver");
MODULE_AUTHOR("reconstructed");

