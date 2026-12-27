// SPDX-License-Identifier: GPL-2.0
/*
 * Abilis Systems TB100 SPI controller driver
 * Reconstructed for Linux 3.10.x (ARC architecture, 8KB PAGE_SIZE)
 */

#include <linux/module.h>
#include <linux/init.h>
#include <linux/interrupt.h>
#include <linux/io.h>
#include <linux/err.h>
#include <linux/slab.h>
#include <linux/dma-mapping.h>
#include <linux/seq_file.h>
#include <linux/of.h>
#include <linux/bitops.h>
#include <linux/vmalloc.h>
#include <linux/mm.h>
#include <asm/cacheflush.h>

#include "tb100_spi.h"

#ifndef CONFIG_ARC
#define dma_cache_wback(addr, size)	do { } while (0)
#define dma_cache_inv(addr, size)	do { } while (0)
#endif

static struct kmem_cache *tb100_spi_xfer_cache;

static struct tb100_spi_lli *tb100_spi_alloc_lli(struct tb100_spi *hw)
{
	int i;

	for (i = 0; i < NUM_LLI_DESC; i++) {
		if (!hw->lli[i]->in_use) {
			struct tb100_spi_lli *desc = hw->lli[i];
			desc->in_use = 1;
			desc->ctrl = LLI_CTRL_DEFAULT;
			desc->reserved = 0;
			return desc;
		}
	}

	dev_err(&hw->master->dev, "%s: not enough lli descriptors\n", __func__);
	return NULL;
}

static void tb100_spi_free_xfer_llis(struct tb100_spi_xfer *xfer)
{
	struct tb100_spi_lli *desc, *tmp;

	list_for_each_entry_safe(desc, tmp, &xfer->tx_lli_list, list) {
		if (desc->in_use) {
			desc->in_use = 0;
			desc->addr = 0xdeadbeef;
			desc->reserved = 0xdeadbeef;
			desc->ctrl = 0xdeadbeef;
		}
		list_del_init(&desc->list);
	}

	list_for_each_entry_safe(desc, tmp, &xfer->rx_lli_list, list) {
		if (desc->in_use) {
			desc->in_use = 0;
			desc->addr = 0xdeadbeef;
			desc->reserved = 0xdeadbeef;
			desc->ctrl = 0xdeadbeef;
		}
		list_del_init(&desc->list);
	}
}

static void tb100_spi_lli_desc_free(struct tb100_spi *hw)
{
	int i;

	for (i = 0; i < NUM_LLI_DESC; i++) {
		if (hw->lli[i])
			dma_pool_free(hw->lli_pool, hw->lli[i],
				      hw->lli[i]->dma_handle);
	}
}

static int debugfs_lli_desc_dump(struct seq_file *s, void *unused)
{
	struct tb100_spi *hw = s->private;
	int i;

	seq_printf(s, "DMA lli descriptors dump for spi @ %p\n", hw->regs);
	seq_puts(s, "--------------------------------------\n");

	for (i = 0; i < NUM_LLI_DESC; i++) {
		struct tb100_spi_lli *desc = hw->lli[i];
		seq_printf(s, "lli[%02d]: cpu_addr: 0x%p ; dma_addr: 0x%08x ; ctrl: 0x%08x\n",
			   i, desc, (u32)desc->dma_handle, desc->ctrl);
	}

	return 0;
}

static int debugfs_show_lli_desc_open(struct inode *inode, struct file *file)
{
	return single_open(file, debugfs_lli_desc_dump, inode->i_private);
}

static const struct file_operations tb100_spi_lli_ops = {
	.owner		= THIS_MODULE,
	.open		= debugfs_show_lli_desc_open,
	.read		= seq_read,
	.llseek		= seq_lseek,
	.release	= single_release,
};

static void setup_dma_scatter(struct scatterlist *sgl, unsigned int nents,
			      unsigned long buf_addr, int len)
{
	struct scatterlist *sg = sgl;
	unsigned int i;
	unsigned int chunk = 0;

	for (i = 0; i < nents; i++) {
		BUG_ON(!sg);

		if (sg->length == 0 && len > 0) {
			struct page *pg;

			chunk = PAGE_SIZE - (buf_addr & ~PAGE_MASK);
			if ((int)chunk > len)
				chunk = len;

			if (is_vmalloc_addr((void *)buf_addr))
				pg = vmalloc_to_page((void *)buf_addr);
			else
				pg = virt_to_page((void *)buf_addr);

			sg_set_page(sg, pg, chunk, buf_addr & ~PAGE_MASK);

			len -= chunk;
			buf_addr += chunk;
		}
		sg = sg_next(sg);
	}

	if (len > 0) {
		printk(KERN_ERR "%s: i = %d, mapped %d bytes from 0x%08lx, remaining %d\n",
		       __func__, i, chunk, buf_addr, len);
		printk(KERN_ERR "%s entered !!! please debug !!!\n", DRIVER_NAME);
		BUG();
	}
}
static int tb100_spi_setup(struct spi_device *spi)
{
	struct tb100_spi *hw = spi_master_get_devdata(spi->master);
	u32 clk_rate;
	u32 ctrl;

	writel(0x80000000, hw->regs + SPI_CTRL);

	ctrl = readl(hw->regs + SPI_CTRL);
	ctrl |= ((spi->mode & 0x0f) << 4) |
		((spi->chip_select - 1) * 0x1000) |
		0x301;
	writel(ctrl, hw->regs + SPI_CTRL);

	writel(1 << (spi->bits_per_word & 0x1f), hw->regs + SPI_CS_EN);
	writel(0xe0, hw->regs + SPI_IRQ_EN);

	hw->target_speed_hz = spi->max_speed_hz;
	clk_rate = clk_get_rate(hw->clk);

	hw->clk_div = (clk_rate + hw->target_speed_hz - 1) / hw->target_speed_hz;
	writel(hw->clk_div, hw->regs + SPI_CLK_DIV);

	hw->actual_speed_hz = clk_rate / hw->clk_div;
	return 0;
}

static int tb100_spi_transfer(struct spi_device *spi, struct spi_message *msg)
{
	struct tb100_spi *hw = spi_master_get_devdata(spi->master);
	struct tb100_spi_xfer *xfer;
	struct spi_transfer *t;
	struct scatterlist *sg;
	struct tb100_spi_lli *desc;
	int ret = -EFAULT;
	unsigned int i;

	msg->actual_length = 0;
	msg->status = -EINPROGRESS;

	if (list_empty(&msg->transfers) || !msg->complete)
		return -EINVAL;

	xfer = kmem_cache_zalloc(tb100_spi_xfer_cache, GFP_ATOMIC);
	if (!xfer)
		return -ENOMEM;

	INIT_LIST_HEAD(&xfer->tx_lli_list);
	INIT_LIST_HEAD(&xfer->rx_lli_list);
	xfer->msg = msg;

	list_for_each_entry(t, &msg->transfers, transfer_list) {
		if (t->bits_per_word > 32 || t->len == 0)
			goto err_cleanup;

		if (!t->tx_buf && !t->rx_buf)
			goto err_cleanup;

		if (t->tx_buf) {
			unsigned long addr = (unsigned long)t->tx_buf;
			xfer->tx_sgt.nents += (t->len + (addr & ~PAGE_MASK) + PAGE_SIZE - 1) >> PAGE_SHIFT;
			xfer->tx_bytes += t->len;
		}
		if (t->rx_buf) {
			unsigned long addr = (unsigned long)t->rx_buf;
			xfer->rx_sgt.nents += (t->len + (addr & ~PAGE_MASK) + PAGE_SIZE - 1) >> PAGE_SHIFT;
			xfer->rx_bytes += t->len;
		}
	}

	if (msg->is_dma_mapped) {
		printk(KERN_WARNING "%s: spi_message is dma mapped !\n", __func__);
		WARN_ON(1);
		printk(KERN_ERR "%s entered !!! please debug !!!\n", DRIVER_NAME);
		BUG();
	}

	if (xfer->tx_sgt.nents &&
	    sg_alloc_table(&xfer->tx_sgt, xfer->tx_sgt.nents, GFP_KERNEL))
		goto err_free_sg;

	if (xfer->rx_sgt.nents &&
	    sg_alloc_table(&xfer->rx_sgt, xfer->rx_sgt.nents, GFP_KERNEL))
		goto err_free_sg;

	list_for_each_entry(t, &msg->transfers, transfer_list) {
		if (t->tx_buf)
			setup_dma_scatter(xfer->tx_sgt.sgl, xfer->tx_sgt.orig_nents,
					  (unsigned long)t->tx_buf, t->len);
		if (t->rx_buf)
			setup_dma_scatter(xfer->rx_sgt.sgl, xfer->rx_sgt.orig_nents,
					  (unsigned long)t->rx_buf, t->len);
	}

	for_each_sg(xfer->tx_sgt.sgl, sg, xfer->tx_sgt.nents, i) {
		unsigned long vaddr = (unsigned long)sg_virt(sg);
		dma_cache_wback(vaddr, sg->length);
		sg_dma_address(sg) = virt_to_phys((void *)vaddr);
	}

	for_each_sg(xfer->rx_sgt.sgl, sg, xfer->rx_sgt.nents, i) {
		unsigned long vaddr = (unsigned long)sg_virt(sg);
		dma_cache_inv(vaddr, sg->length);
		sg_dma_address(sg) = virt_to_phys((void *)vaddr);
	}

	for_each_sg(xfer->tx_sgt.sgl, sg, xfer->tx_sgt.nents, i) {
		desc = tb100_spi_alloc_lli(hw);
		if (!desc)
			goto err_free_sg;

		desc->addr = sg_dma_address(sg);
		desc->ctrl = (sg->length << 12) | LLI_CTRL_DEFAULT;

		if (!list_empty(&xfer->tx_lli_list)) {
			struct tb100_spi_lli *prev = list_entry(xfer->tx_lli_list.prev,
								struct tb100_spi_lli, list);
			prev->reserved = desc->dma_handle;
			prev->ctrl |= LLI_CTRL_NEXT_VALID;
		}
	}

	for_each_sg(xfer->rx_sgt.sgl, sg, xfer->rx_sgt.nents, i) {
		desc = tb100_spi_alloc_lli(hw);
		if (!desc)
			goto err_free_sg;

		if (i == xfer->rx_sgt.nents - 1 && i > 0 &&
		    sg->length < hw->min_rx_dma_len) {
			xfer->rx_tail_buf = sg_virt(sg);
			xfer->rx_tail_len = sg->length;
			desc->addr = virt_to_phys(xfer->dummy_buf);
			desc->ctrl |= LLI_CTRL_DUMMY_FLAG;
			xfer->rx_bytes = (xfer->rx_bytes + DUMMY_BUF_SIZE) - xfer->rx_tail_len;
		} else {
			desc->addr = sg_dma_address(sg);
			desc->ctrl = (sg->length << 12) | LLI_CTRL_DEFAULT;
		}

		if (!list_empty(&xfer->rx_lli_list)) {
			struct tb100_spi_lli *prev = list_entry(xfer->rx_lli_list.prev,
								struct tb100_spi_lli, list);
			prev->reserved = desc->dma_handle;
			prev->ctrl |= LLI_CTRL_NEXT_VALID;
		}
		list_add_tail(&desc->list, &xfer->rx_lli_list);
	}

	list_add_tail(&xfer->queue_entry, &hw->xfer_queue);

	tb100_spi_setup(msg->spi);

	writel(xfer->tx_bytes, hw->regs + SPI_TX_LEN);
	if (xfer->tx_bytes) {
		desc = list_first_entry(&xfer->tx_lli_list, struct tb100_spi_lli, list);
		if (list_is_singular(&xfer->tx_lli_list)) {
			writel(desc->addr, hw->regs + SPI_TX_DMA_ADDR);
		} else {
			writel(desc->ctrl, hw->regs + SPI_TX_LLI_ADDR);
			writel(LLI_CTRL_SINGLE, hw->regs + SPI_TX_LLI_CTRL);
		}
	}

	writel(xfer->rx_bytes, hw->regs + SPI_RX_LEN);
	if (xfer->rx_bytes) {
		desc = list_first_entry(&xfer->rx_lli_list, struct tb100_spi_lli, list);
		if (list_is_singular(&xfer->rx_lli_list)) {
			writel(desc->addr, hw->regs + SPI_RX_DMA_ADDR);
		} else {
			writel(desc->ctrl, hw->regs + SPI_RX_LLI_ADDR);
			writel(LLI_CTRL_SINGLE, hw->regs + SPI_RX_LLI_CTRL);
		}
	}

	for_each_sg(xfer->tx_sgt.sgl, sg, xfer->tx_sgt.nents, i) {
		dma_cache_wback((unsigned long)sg_virt(sg), sg->length);
	}

	if (!(readl(hw->regs + SPI_IRQ_EN) & SPI_STAT_DONE))
		writel(readl(hw->regs + SPI_IRQ_EN) | SPI_STAT_DONE, hw->regs + SPI_IRQ_EN);

	writel(readl(hw->regs + SPI_STAT) | 0x20001, hw->regs + SPI_STAT);
	return 0;

err_free_sg:
	if (xfer->tx_sgt.nents)
		sg_free_table(&xfer->tx_sgt);
	if (xfer->rx_sgt.nents)
		sg_free_table(&xfer->rx_sgt);

err_cleanup:
	msg->status = ret;
	tb100_spi_free_xfer_llis(xfer);
	kmem_cache_free(tb100_spi_xfer_cache, xfer);
	return ret;
}
static irqreturn_t tb100_spi_interrupt(int irq, void *dev_id)
{
	struct device *dev = dev_id;
	struct tb100_spi *hw;
	struct tb100_spi_xfer *xfer = NULL;
	struct scatterlist *sg;
	u32 irq_mask;
	int i;

	if (!dev) {
		printk(KERN_ERR "%s: dev_id is NULL!\n", __func__);
		return IRQ_NONE;
	}

	hw = dev_get_drvdata(dev);
	irq_mask = readl(hw->regs + SPI_IRQ_MASK);

	if (list_empty(&hw->xfer_queue) || !list_is_singular(&hw->xfer_queue)) {
		printk(KERN_ERR "%s: x_queue list is not singular\n", __func__);
		printk(KERN_ERR "%s entered !!! please debug !!!\n", DRIVER_NAME);
		BUG();
	}

	if (readl(hw->regs + SPI_IRQ_STAT) == 0x330) {
		u32 err_data = readl(hw->regs + SPI_ERR_DATA);
		u32 err_addr = readl(hw->regs + SPI_ERR_ADDR);
		int byte_idx = err_addr & 3;

		printk(KERN_INFO "spi_it: detected sts = 0x330\n");
		do {
			u8 *ptr = (u8 *)((err_addr & ~3UL) + byte_idx);
			u8 val = (err_data >> ((byte_idx & 3) << 3)) & 0xff;

			printk(KERN_INFO "%s: write8(0x%08x, 0x%02x)\n", __func__, (u32)ptr, val);
			*ptr = val;
			byte_idx--;
		} while (byte_idx >= 0);
	}

	if (list_empty(&hw->xfer_queue)) {
		printk(KERN_ERR "%s: list is empty !!\n", __func__);
		printk(KERN_ERR "%s entered !!! please debug !!!\n", DRIVER_NAME);
		BUG();
	} else {
		xfer = list_first_entry(&hw->xfer_queue, struct tb100_spi_xfer, queue_entry);
		if (!xfer) {
			printk(KERN_ERR "%s: m is NULL !!\n", __func__);
			printk(KERN_ERR "%s entered !!! please debug !!!\n", DRIVER_NAME);
			BUG();
		} else {
			list_del(&xfer->queue_entry);
		}
	}

	if (irq_mask & SPI_STAT_XFERR) {
		u32 offset;

		xfer->msg->status = -EIO;
		xfer->msg->actual_length = 0;

		printk(KERN_ERR "%s: detected SPI_STAT_XFERR (BUS_ERR_ADDR=0x%08x)\n",
		       __func__, readl(hw->regs + SPI_ERR_ADDR));
		for (offset = 0; offset < 0x58; offset += 4)
			printk(KERN_ERR "%02x: %08x\n", offset, readl(hw->regs + offset));

		printk(KERN_ERR "%s entered !!! please debug !!!\n", DRIVER_NAME);
		BUG();
	}

	if (irq_mask & SPI_STAT_DONE) {
		xfer->msg->status = 0;
		xfer->msg->actual_length = xfer->rx_bytes + xfer->tx_bytes;

		if (xfer->rx_tail_buf) {
			xfer->msg->actual_length += xfer->rx_tail_len - DUMMY_BUF_SIZE;
			memcpy(xfer->rx_tail_buf, xfer->dummy_buf, xfer->rx_tail_len);
		}

		for_each_sg(xfer->rx_sgt.sgl, sg, xfer->rx_sgt.nents, i) {
			dma_cache_inv((unsigned long)sg_virt(sg), sg->length);
		}
	}

	if (xfer->msg->complete)
		xfer->msg->complete(xfer->msg->context);

	tb100_spi_free_xfer_llis(xfer);

	if (xfer->tx_sgt.nents)
		sg_free_table(&xfer->tx_sgt);
	if (xfer->rx_sgt.nents)
		sg_free_table(&xfer->rx_sgt);

	kmem_cache_free(tb100_spi_xfer_cache, xfer);

	writel(irq_mask, hw->regs + SPI_IRQ_MASK);
	return IRQ_HANDLED;
}

static int tb100_spi_probe(struct platform_device *pdev)
{
	struct spi_master *master;
	struct tb100_spi *hw;
	struct resource *res;
	const char *dev_name_str;
	dma_addr_t dma_handle;
	u32 fifo_cfg, dma_cfg, cs_mask;
	unsigned long bit;
	int i, ret;

	master = spi_alloc_master(&pdev->dev, sizeof(*hw));
	if (!master) {
		dev_err(&pdev->dev, "spi_alloc_master failed\n");
		return -ENOMEM;
	}

	master->mode_bits = SPI_CPOL | SPI_CPHA | SPI_CS_HIGH | SPI_LSB_FIRST | SPI_LOOP;
	master->setup = tb100_spi_setup;
	master->transfer = tb100_spi_transfer;

	hw = spi_master_get_devdata(master);
	dev_set_drvdata(&pdev->dev, hw);
	hw->master = master;
	hw->pdev = pdev;

	dev_name_str = dev_name(&pdev->dev);
	hw->lli_pool = dma_pool_create(dev_name_str, &pdev->dev,
				       sizeof(struct tb100_spi_lli), 4, 0);
	if (!hw->lli_pool) {
		dev_err(&pdev->dev, "dma_pool_create() failed\n");
		ret = -ENOMEM;
		goto err_free_master;
	}

	for (i = 0; i < NUM_LLI_DESC; i++) {
		hw->lli[i] = dma_pool_alloc(hw->lli_pool, GFP_KERNEL, &dma_handle);
		if (!hw->lli[i])
			WARN_ON(1);
		else
			hw->lli[i]->dma_handle = dma_handle;
	}

	hw->clk = clk_get(&pdev->dev, NULL);
	if (IS_ERR(hw->clk)) {
		ret = PTR_ERR(hw->clk);
		goto err_free_pool;
	}
	clk_enable(hw->clk);

	res = platform_get_resource(pdev, IORESOURCE_MEM, 0);
	if (!res) {
		dev_err(&pdev->dev, "SPI memory resources not defined\n");
		ret = -EINVAL;
		goto err_clk;
	}

	if (!request_mem_region(res->start, resource_size(res), DRIVER_NAME)) {
		dev_err(&pdev->dev, "SPI region already claimed\n");
		ret = -EBUSY;
		goto err_clk;
	}

	hw->regs = ioremap(res->start, resource_size(res));
	if (!hw->regs) {
		dev_err(&pdev->dev, "SPI region already mapped\n");
		ret = -ENOMEM;
		goto err_release_mem;
	}

	hw->irq = platform_get_irq(pdev, 0);
	if (hw->irq < 0) {
		dev_err(&pdev->dev, "SPI irq not defined\n");
		ret = -ENXIO;
		goto err_iounmap;
	}

	ret = request_threaded_irq(hw->irq, tb100_spi_interrupt, NULL, 0,
				   dev_name_str, &pdev->dev);
	if (ret < 0) {
		dev_err(&pdev->dev, "request_IRQ %d failed (error: %d)\n",
			hw->irq, ret);
		goto err_iounmap;
	}

	INIT_LIST_HEAD(&hw->xfer_queue);

	hw->hw_version = (u16)readl(hw->regs + SPI_VERSION);
	fifo_cfg = readl(hw->regs + SPI_FIFO_CFG);
	hw->fifo_depth = ((fifo_cfg & 0xff) >> 3) * (fifo_cfg >> 8);
	hw->fifo_depth_copy = hw->fifo_depth;

	dma_cfg = readl(hw->regs + SPI_DMA_CFG);
	hw->dma_cfg_b2 = (dma_cfg >> 16) & 0xff;
	hw->dma_cfg_b1 = (dma_cfg >> 8) & 0xff;
	hw->dma_cfg_b0 = dma_cfg & 0xff;
	hw->min_rx_dma_len = hw->fifo_depth + (-2 - (s8)dma_cfg) * 4;

	printk(KERN_INFO "%s: regs @ 0x%p, version %u.%u.%u\n",
	       DRIVER_NAME, hw->regs,
	       (hw->hw_version & 0xf00) >> 8,
	       (hw->hw_version & 0xf0) >> 4,
	       hw->hw_version & 0xf);

	writel(0x0f, hw->regs + SPI_CS_EN);
	cs_mask = readl(hw->regs + SPI_CS_EN);
	for_each_set_bit(bit, (unsigned long *)&cs_mask, 15) {
		master->num_chipselect++;
	}

	{
		static int bus_num;
		master->bus_num = bus_num++;
	}
	master->dev.of_node = pdev->dev.of_node;

	ret = spi_register_master(master);
	if (ret < 0) {
		printk(KERN_ERR "%s: spi_register_master failed: %d\n", DRIVER_NAME, ret);
		free_irq(hw->irq, &pdev->dev);
		goto err_iounmap;
	}

	hw->debugfs_dir = debugfs_create_dir(dev_name(&master->dev), NULL);
	if (hw->debugfs_dir)
		debugfs_create_file("lli_desc", S_IRUGO, hw->debugfs_dir,
				    hw, &tb100_spi_lli_ops);

	return 0;

err_iounmap:
	iounmap(hw->regs);
err_release_mem:
	release_mem_region(res->start, resource_size(res));
err_clk:
	clk_disable(hw->clk);
	clk_put(hw->clk);
err_free_pool:
	tb100_spi_lli_desc_free(hw);
	dma_pool_destroy(hw->lli_pool);
err_free_master:
	kfree(master);
	return ret;
}

static int tb100_spi_remove(struct platform_device *pdev)
{
	struct tb100_spi *hw = dev_get_drvdata(&pdev->dev);
	struct resource *res;

	dev_set_drvdata(&pdev->dev, NULL);

	clk_disable(hw->clk);
	clk_put(hw->clk);
	hw->clk = NULL;

	if (hw->debugfs_dir)
		debugfs_remove_recursive(hw->debugfs_dir);

	if (hw->master) {
		spi_unregister_master(hw->master);
		kfree(hw->master);
	}

	free_irq(hw->irq, &pdev->dev);
	iounmap(hw->regs);

	res = platform_get_resource(pdev, IORESOURCE_MEM, 0);
	if (res)
		release_mem_region(res->start, resource_size(res));

	tb100_spi_lli_desc_free(hw);
	dma_pool_destroy(hw->lli_pool);
	kfree(hw);

	return 0;
}

static const struct of_device_id tb100_spi_of_match[] = {
	{ .compatible = "abilis,tb100-spi" },
	{ /* sentinel */ }
};
MODULE_DEVICE_TABLE(of, tb100_spi_of_match);

static struct platform_driver tb100_spi_driver = {
	.probe		= tb100_spi_probe,
	.remove		= tb100_spi_remove,
	.driver		= {
		.name		= DRIVER_NAME,
		.owner		= THIS_MODULE,
		.of_match_table	= tb100_spi_of_match,
	},
};

static int __init tb100_spi_driver_init(void)
{
	tb100_spi_xfer_cache = kmem_cache_create("tb100_spi_xfer",
						 sizeof(struct tb100_spi_xfer),
						 0, SLAB_HWCACHE_ALIGN, NULL);
	if (!tb100_spi_xfer_cache)
		return -ENOMEM;

	return platform_driver_register(&tb100_spi_driver);
}
device_initcall(tb100_spi_driver_init);

static void __exit tb100_spi_driver_exit(void)
{
	platform_driver_unregister(&tb100_spi_driver);
	kmem_cache_destroy(tb100_spi_xfer_cache);
}
module_exit(tb100_spi_driver_exit);

MODULE_DESCRIPTION("Abilis Systems TB100 SPI Controller Driver");
MODULE_LICENSE("GPL");


