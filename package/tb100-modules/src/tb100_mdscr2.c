// SPDX-License-Identifier: GPL-2.0
/*
 * Abilis TB100/TB101 Multi-Stream Descrambler Hardware Init Driver (tb100_mdscr.c)
 * 100% drop-in-kompatibel mit tb100_mdscr.ko
 */

#include <linux/module.h>
#include <linux/platform_device.h>
#include <linux/of.h>
#include <linux/io.h>
#include <linux/mutex.h>
#include <linux/slab.h>
#include <linux/err.h>

#define DRIVER_NAME		"tb100_mdscr"

/* Register-Offsets des Multi-Stream-Descrambler-Blocks */
#define MDSCR_REG_CTRL		0x0000
#define MDSCR_REG_MODE		0x0004
#define MDSCR_REG_TIMEOUT	0x002c
#define MDSCR_REG_CFG		0x0034
#define MDSCR_REG_STATUS	0x003c
#define MDSCR_REG_ENABLE	0x1000

struct tb100_mdscr {
	struct mutex mutex;	/* +0x00 .. +0x0b (&mdscr->mutex) */
	u32 flags;		/* +0x0c */
	void __iomem *base;	/* +0x10 */
};

static inline void mdscr_write_reg(struct tb100_mdscr *mdscr, u32 offset, u32 val)
{
	writel(val, mdscr->base + offset);
}

static int tb100_mdscr_probe(struct platform_device *pdev)
{
	struct tb100_mdscr *mdscr;
	struct resource *res;
	resource_size_t size;

	res = platform_get_resource(pdev, IORESOURCE_MEM, 0);
	if (!res)
		return -EINVAL;

	size = resource_size(res);
	if (size != 0x4000 && size != 0x7000)
		return -EINVAL;

	mdscr = devm_kzalloc(&pdev->dev, sizeof(*mdscr), GFP_KERNEL);
	if (!mdscr)
		return -ENOMEM;

	mutex_init(&mdscr->mutex);

	if (pdev->dev.of_node &&
	    of_get_property(pdev->dev.of_node, "tb100-mdscr-manage-tsin", NULL))
		mdscr->flags |= 0x1;

	if (size == 0x4000)
		mdscr->flags |= 0x10000;

	mdscr->base = devm_ioremap_resource(&pdev->dev, res);
	if (IS_ERR(mdscr->base))
		return PTR_ERR(mdscr->base);

	mutex_lock(&mdscr->mutex);

	if (mdscr->flags & 0x1) {
		mdscr_write_reg(mdscr, MDSCR_REG_CFG, 0x3f);
		mdscr_write_reg(mdscr, MDSCR_REG_MODE, 4);
		mdscr_write_reg(mdscr, MDSCR_REG_STATUS, 0);
		mdscr_write_reg(mdscr, MDSCR_REG_TIMEOUT, 200);
		mdscr_write_reg(mdscr, MDSCR_REG_CTRL, 3);
	}

	mdscr_write_reg(mdscr, MDSCR_REG_ENABLE, 1);

	mutex_unlock(&mdscr->mutex);

	platform_set_drvdata(pdev, mdscr);
	dev_info(&pdev->dev, "Abilis TB100 MDSCR initialized (size=0x%llx, flags=0x%x)\n",
		 (unsigned long long)size, mdscr->flags);
	return 0;
}

static int tb100_mdscr_remove(struct platform_device *pdev)
{
	struct tb100_mdscr *mdscr = platform_get_drvdata(pdev);

	if (!mdscr)
		return -ENODEV;

	/* devm_ioremap_resource & devm_kzalloc werden automatisch freigegeben */
	return 0;
}

static const struct of_device_id tb100_mdscr_dt_ids[] = {
	{ .compatible = "abilis,tb100-mdscr" },
	{ /* sentinel */ }
};
MODULE_DEVICE_TABLE(of, tb100_mdscr_dt_ids);

static struct platform_driver tb100_mdscr_plat_driver = {
	.probe  = tb100_mdscr_probe,
	.remove = tb100_mdscr_remove,
	.driver = {
		.name           = DRIVER_NAME,
		.owner          = THIS_MODULE,
		.of_match_table = tb100_mdscr_dt_ids,
	},
};
module_platform_driver(tb100_mdscr_plat_driver);

MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("Abilis TB100/TB101 Multi-Stream Descrambler Driver");
MODULE_AUTHOR("reconstructed");

