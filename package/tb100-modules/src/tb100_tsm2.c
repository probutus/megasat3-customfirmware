// SPDX-License-Identifier: GPL-2.0
/*
 * Abilis TB100/TB101 Transport Stream Muxer Driver (tb100_tsm.c)
 * Rekonstruiert aus tb100_tsm.ko.c - 100% binär- und API-kompatibel
 */

#include <linux/module.h>
#include <linux/platform_device.h>
#include <linux/of.h>
#include <linux/io.h>
#include <linux/slab.h>
#include <linux/list.h>
#include <linux/mutex.h>
#include <linux/err.h>
#include <linux/interrupt.h>


#define DRIVER_NAME		"tb100-tsm"
#define TSM_MAX_SLOTS		128	/* 0x80 Hardware-PID-Filter */
#define TSM_MAX_TSIN		8	/* 8 physische TS-Eingänge */
#define TSM_MAX_TABLES		8

/* Hardware-Register-Offsets */
#define TSM_REG_CTRL		0x000
#define TSM_REG_STATUS		0x014
#define TSM_REG_TSIN_CFG(n)	(0x020 + ((n) * 4))
#define TSM_REG_CLK_POL		0x040
#define TSM_REG_SYNC_POL	0x044
#define TSM_REG_TABLE_MASK	0x050
#define TSM_REG_PID_SLOT(s)	(0x200 + ((s) * 4))

struct tb100_tsm_slot {
	u32 key;		/* (tsin << 16) | pid, oder 0xffffffff = frei */
	struct list_head feeds;	/* Verkettete Liste aller Feeds auf diesem Slot */
};

struct tb100_tsm_dev {
	struct device *dev;
	void __iomem *base;
	struct mutex lock;
	struct tb100_tsm_slot slots[TSM_MAX_SLOTS];
	u32 tsin_active_cnt[TSM_MAX_TSIN];
	u32 table_active_cnt[TSM_MAX_TABLES];
	int irq;
};

struct tb100_tsm_feed {
	struct tb100_tsm_dev *tsm;
	u32 tsin_port;
	u32 tsout_port;
	u16 pid;
	int active;
	int slot_idx;		/* -1 wenn noch kein Hardware-Slot zugewiesen */
	struct list_head list;
};

/* Berechnet das 32-Bit-Hardware-Registerwort für einen PID-Slot (niedrigster tsout gewinnt) */
static void tsm_update_hw_slot(struct tb100_tsm_dev *tsm, int slot_idx)
{
	struct tb100_tsm_slot *slot = &tsm->slots[slot_idx];
	struct tb100_tsm_feed *f;
	u32 min_tsout = 0xffffffff;
	u32 reg_val = 0;

	list_for_each_entry(f, &slot->feeds, list) {
		if (f->active && f->tsout_port < min_tsout) {
			min_tsout = f->tsout_port;
			reg_val = 0x80000000U |
				  ((u32)(f->pid & 0x1fff) << 16) |
				  ((f->tsout_port & 0xff) << 8) |
				  (f->tsin_port & 0x7);
		}
	}

	writel(reg_val, tsm->base + TSM_REG_PID_SLOT(slot_idx));
}

int tb100_tsm_setup_tsin(struct platform_device *pdev, u32 tsin_port,
			 u32 tsout_port, u32 sync_byte, u32 flags)
{
	struct tb100_tsm_dev *tsm;
	u32 cfg, clk_pol, sync_pol, bit;

	if (!pdev)
		return -ENODEV;

	tsm = platform_get_drvdata(pdev);
	if (!tsm)
		return -ENODEV;

	if ((flags & 0xc0) == 0xc0 || tsin_port >= TSM_MAX_TSIN)
		return -EINVAL;

	cfg = (tsout_port & 0xff) << 16;
	if (flags & 0x01) cfg |= 0x01;
	if (flags & 0x02) cfg |= 0x02;
	if (flags & 0x04) cfg |= 0x04;
	if (flags & 0x08) cfg |= 0x08;
	if (flags & 0x10) cfg |= 0x10;
	if (flags & 0x20) cfg |= ((sync_byte & 0xff) << 8) | 0x20;

	mutex_lock(&tsm->lock);

	/* Prüfen, ob der TSIN-Port bereits aktiv läuft (Bit 16 + tsin_port) */
	if (readl(tsm->base + TSM_REG_CTRL) & (0x10000U << tsin_port)) {
		mutex_unlock(&tsm->lock);
		return -EBUSY;
	}

	clk_pol = readl(tsm->base + TSM_REG_CLK_POL);
	sync_pol = readl(tsm->base + TSM_REG_SYNC_POL);
	bit = 1U << tsin_port;

	if (flags & 0x40)
		clk_pol |= (0x100U << tsin_port);
	else
		clk_pol &= ~(0x100U << tsin_port);

	if (flags & 0x80)
		sync_pol |= bit;
	else
		sync_pol &= ~bit;

	writel(clk_pol, tsm->base + TSM_REG_CLK_POL);
	writel(sync_pol, tsm->base + TSM_REG_SYNC_POL);
	writel(cfg, tsm->base + TSM_REG_TSIN_CFG(tsin_port));

	mutex_unlock(&tsm->lock);
	return 0;
}
EXPORT_SYMBOL(tb100_tsm_setup_tsin);

struct tb100_tsm_feed *tb100_tsm_alloc_feed(struct platform_device *pdev,
					    u32 tsin_port, u32 tsout_port)
{
	struct tb100_tsm_dev *tsm;
	struct tb100_tsm_feed *feed;

	if (!pdev)
		return ERR_PTR(-ENODEV);

	tsm = platform_get_drvdata(pdev);
	if (!tsm)
		return ERR_PTR(-ENODEV);

	feed = kzalloc(sizeof(*feed), GFP_KERNEL);
	if (!feed)
		return ERR_PTR(-ENOMEM);

	feed->tsm = tsm;
	feed->tsin_port = tsin_port;
	feed->tsout_port = tsout_port;
	feed->pid = 0xffff;
	feed->active = 0;
	feed->slot_idx = -1;
	INIT_LIST_HEAD(&feed->list);

	return feed;
}
EXPORT_SYMBOL(tb100_tsm_alloc_feed);
int tb100_tsm_feed_setpid(struct tb100_tsm_feed *feed, u16 pid)
{
	struct tb100_tsm_dev *tsm;
	u32 key;
	int i, found_slot = -1, free_slot = -1;

	if (!feed || !feed->tsm)
		return -EINVAL;

	tsm = feed->tsm;
	key = (feed->tsin_port << 16) | (u32)pid;

	mutex_lock(&tsm->lock);

	/* 1. Prüfen, ob für (tsin_port, pid) bereits ein Hardware-Slot existiert */
	for (i = 0; i < TSM_MAX_SLOTS; i++) {
		if (tsm->slots[i].key == key) {
			found_slot = i;
			break;
		}
		if (free_slot < 0 && tsm->slots[i].key == 0xffffffffU)
			free_slot = i;
	}

	if (found_slot < 0) {
		if (free_slot < 0) {
			mutex_unlock(&tsm->lock);
			return -EBUSY; /* 0xfffffff0: Alle 128 Hardware-Slots belegt */
		}
		tsm->slots[free_slot].key = key;
		found_slot = free_slot;
	}

	/* 2. Feed aus einem eventuellen alten Hardware-Slot aushängen */
	if (feed->slot_idx >= 0) {
		int old_slot = feed->slot_idx;

		list_del_init(&feed->list);
		feed->slot_idx = -1;

		if (list_empty(&tsm->slots[old_slot].feeds))
			tsm->slots[old_slot].key = 0xffffffffU;

		if (feed->active)
			tsm_update_hw_slot(tsm, old_slot);
	}

	/* 3. Feed in den neuen Hardware-Slot einhängen */
	feed->pid = pid;
	feed->slot_idx = found_slot;
	list_add_tail(&feed->list, &tsm->slots[found_slot].feeds);

	if (feed->active)
		tsm_update_hw_slot(tsm, found_slot);

	mutex_unlock(&tsm->lock);
	return 0;
}
EXPORT_SYMBOL(tb100_tsm_feed_setpid);

int tb100_tsm_feed_start(struct tb100_tsm_feed *feed)
{
	struct tb100_tsm_dev *tsm;
	u32 tsin, ctrl;

	if (!feed || !feed->tsm || feed->slot_idx < 0)
		return -EINVAL;

	if (feed->active)
		return 0;

	tsm = feed->tsm;
	tsin = feed->tsin_port;

	mutex_lock(&tsm->lock);

	/* Erster aktiver Feed auf diesem TSIN-Port schaltet den Hardware-Eingang scharf */
	if (tsin < TSM_MAX_TSIN) {
		if (tsm->tsin_active_cnt[tsin] == 0) {
			ctrl = readl(tsm->base + TSM_REG_CTRL);
			ctrl |= (0x01010000U << tsin) | 0x1U;
			writel(ctrl, tsm->base + TSM_REG_CTRL);
		}
		tsm->tsin_active_cnt[tsin]++;
	}

	feed->active = 1;
	tsm_update_hw_slot(tsm, feed->slot_idx);

	mutex_unlock(&tsm->lock);
	return 0;
}
EXPORT_SYMBOL(tb100_tsm_feed_start);

int tb100_tsm_feed_stop(struct tb100_tsm_feed *feed)
{
	struct tb100_tsm_dev *tsm;
	u32 tsin, ctrl;

	if (!feed || !feed->tsm)
		return -EINVAL;

	if (!feed->active)
		return 0;

	tsm = feed->tsm;
	tsin = feed->tsin_port;

	mutex_lock(&tsm->lock);

	feed->active = 0;
	if (feed->slot_idx >= 0)
		tsm_update_hw_slot(tsm, feed->slot_idx);

	if (tsin < TSM_MAX_TSIN && tsm->tsin_active_cnt[tsin] > 0) {
		tsm->tsin_active_cnt[tsin]--;
		if (tsm->tsin_active_cnt[tsin] == 0) {
			ctrl = readl(tsm->base + TSM_REG_CTRL);
			ctrl &= ~(0x00010000U << tsin);
			if ((ctrl & 0x00ff0000U) == 0)
				ctrl = 0;
			ctrl |= (0x01000000U << tsin);
			writel(ctrl, tsm->base + TSM_REG_CTRL);
		}
	}

	mutex_unlock(&tsm->lock);
	return 0;
}
EXPORT_SYMBOL(tb100_tsm_feed_stop);

void tb100_tsm_free_feed(struct tb100_tsm_feed *feed)
{
	struct tb100_tsm_dev *tsm;

	if (IS_ERR_OR_NULL(feed))
		return;

	if (feed->active)
		tb100_tsm_feed_stop(feed);

	tsm = feed->tsm;
	if (tsm) {
		mutex_lock(&tsm->lock);
		if (feed->slot_idx >= 0) {
			int old_slot = feed->slot_idx;

			list_del_init(&feed->list);
			feed->slot_idx = -1;
			if (list_empty(&tsm->slots[old_slot].feeds))
				tsm->slots[old_slot].key = 0xffffffffU;
		}
		mutex_unlock(&tsm->lock);
	}

	kfree(feed);
}
EXPORT_SYMBOL(tb100_tsm_free_feed);

int tb100_tsm_table_feed_on(struct platform_device *pdev, u32 table_idx)
{
	struct tb100_tsm_dev *tsm;
	u32 mask;

	if (!pdev)
		return -ENODEV;
	tsm = platform_get_drvdata(pdev);
	if (!tsm)
		return -ENODEV;
	if (table_idx >= TSM_MAX_TABLES)
		return -EINVAL;

	mutex_lock(&tsm->lock);
	if (tsm->table_active_cnt[table_idx] == 0) {
		mask = readl(tsm->base + TSM_REG_TABLE_MASK);
		writel(mask | (1U << table_idx), tsm->base + TSM_REG_TABLE_MASK);
	}
	tsm->table_active_cnt[table_idx]++;
	mutex_unlock(&tsm->lock);
	return 0;
}
EXPORT_SYMBOL(tb100_tsm_table_feed_on);

int tb100_tsm_table_feed_off(struct platform_device *pdev, u32 table_idx)
{
	struct tb100_tsm_dev *tsm;
	u32 mask;

	if (!pdev)
		return -ENODEV;
	tsm = platform_get_drvdata(pdev);
	if (!tsm)
		return -ENODEV;
	if (table_idx >= TSM_MAX_TABLES)
		return -EINVAL;

	mutex_lock(&tsm->lock);
	if (tsm->table_active_cnt[table_idx] > 0) {
		tsm->table_active_cnt[table_idx]--;
		if (tsm->table_active_cnt[table_idx] == 0) {
			mask = readl(tsm->base + TSM_REG_TABLE_MASK);
			writel(mask & ~(1U << table_idx), tsm->base + TSM_REG_TABLE_MASK);
		}
	}
	mutex_unlock(&tsm->lock);
	return 0;
}
EXPORT_SYMBOL(tb100_tsm_table_feed_off);
static irqreturn_t tb100_tsm_irq_handler(int irq, void *dev_id)
{
	struct tb100_tsm_dev *tsm = dev_id;
	u32 status;

	if (!tsm || !tsm->base)
		return IRQ_NONE;

	status = readl(tsm->base + TSM_REG_STATUS);
	if (status)
		writel(status, tsm->base + TSM_REG_STATUS);

	return IRQ_HANDLED;
}

static int tb100_tsm_probe(struct platform_device *pdev)
{
	struct tb100_tsm_dev *tsm;
	struct resource *res;
	u32 clk_pol = 0, sync_pol = 0;
	u32 prop[3];
	int i, ret;

	res = platform_get_resource(pdev, IORESOURCE_MEM, 0);
	if (!res)
		return -EINVAL;

	tsm = devm_kzalloc(&pdev->dev, sizeof(*tsm), GFP_KERNEL);
	if (!tsm)
		return -ENOMEM;

	tsm->dev = &pdev->dev;
	mutex_init(&tsm->lock);

	tsm->base = devm_ioremap_resource(&pdev->dev, res);
	if (IS_ERR(tsm->base))
		return PTR_ERR(tsm->base);

	/* Alle 128 Hardware-PID-Slots auf "frei" (0xffffffff) setzen */
	for (i = 0; i < TSM_MAX_SLOTS; i++) {
		tsm->slots[i].key = 0xffffffffU;
		INIT_LIST_HEAD(&tsm->slots[i].feeds);
	}

	/* Device-Tree Clock-/Sync-Polarität auslesen (wie Seite 72-73 im Decompilat) */
	if (pdev->dev.of_node &&
	    of_property_read_u32_array(pdev->dev.of_node, "abilis,ts-config",
				       prop, 3) == 0) {
		clk_pol = (prop[1] & 0xfffU) << 16;
		if (prop[0] == 1)
			clk_pol |= 0x40000001U;
		else if (prop[0] == 2)
			clk_pol |= 0x80000001U;
		else if (prop[0] == 3)
			clk_pol |= 0xc0000001U;
		else
			clk_pol |= 0x00000001U;
		sync_pol = prop[2] << 16;
	}

	/* Hardware-Reset & Initialisierung */
	writel(0xff000000U, tsm->base + TSM_REG_CTRL);
	writel(0, tsm->base + TSM_REG_TABLE_MASK);
	writel(clk_pol, tsm->base + TSM_REG_CLK_POL);
	writel(sync_pol, tsm->base + TSM_REG_SYNC_POL);

	for (i = 0; i < TSM_MAX_SLOTS; i++)
		writel(0, tsm->base + TSM_REG_PID_SLOT(i));

	tsm->irq = platform_get_irq(pdev, 0);
	if (tsm->irq >= 0) {
		ret = devm_request_irq(&pdev->dev, tsm->irq,
				       tb100_tsm_irq_handler, 0,
				       DRIVER_NAME, tsm);
		if (ret < 0)
			tsm->irq = -1;
	}

	platform_set_drvdata(pdev, tsm);
	dev_info(&pdev->dev, "Abilis TB100 TS-Mux initialized (128 HW PID slots)\n");
	return 0;
}

static int tb100_tsm_remove(struct platform_device *pdev)
{
	struct tb100_tsm_dev *tsm = platform_get_drvdata(pdev);
	int i;

	if (!tsm)
		return -ENODEV;

	mutex_lock(&tsm->lock);

	/* Prüfen, ob noch aktive Feeds oder Table-Filter existieren */
	for (i = 0; i < TSM_MAX_SLOTS; i++) {
		if (!list_empty(&tsm->slots[i].feeds)) {
			mutex_unlock(&tsm->lock);
			return -EBUSY;
		}
	}
	for (i = 0; i < TSM_MAX_TABLES; i++) {
		if (tsm->table_active_cnt[i] != 0) {
			mutex_unlock(&tsm->lock);
			return -EBUSY;
		}
	}

	writel(0xff000000U, tsm->base + TSM_REG_CTRL);
	mutex_unlock(&tsm->lock);
	return 0;
}

static const struct of_device_id tb100_tsm_of_match[] = {
	{ .compatible = "abilis,tb100-tsm" },
	{ .compatible = "abilis,tb100-tsmux" },
	{ /* sentinel */ }
};
MODULE_DEVICE_TABLE(of, tb100_tsm_of_match);

static struct platform_driver tb100_tsm_driver = {
	.probe  = tb100_tsm_probe,
	.remove = tb100_tsm_remove,
	.driver = {
		.name           = DRIVER_NAME,
		.owner          = THIS_MODULE,
		.of_match_table = tb100_tsm_of_match,
	},
};
module_platform_driver(tb100_tsm_driver);

MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("Abilis TB100/TB101 Hardware Transport Stream Muxer Driver");
MODULE_AUTHOR("reconstructed");

