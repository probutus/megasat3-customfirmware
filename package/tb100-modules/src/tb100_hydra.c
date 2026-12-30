/*
 * Abilis TB100 Board-Glue & Allegro A8297 LNB-Controller für mxl5xx
 */
#include <linux/types.h>
#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/init.h>
#include <linux/slab.h>
#include <linux/i2c.h>
#include <linux/delay.h>
#include <linux/list.h>
#include <linux/mutex.h>
#include <linux/kobject.h>
#include <linux/sysfs.h>
#include <linux/interrupt.h>
#include <linux/workqueue.h>
#include <linux/firmware.h>
#include <linux/gpio.h> 
#include "dvb_frontend.h"
#include "tb100_mxl5xx.h"
#include "tb100_allegro.h"
#include "mxl5xx_defs.h"

struct hydra_dev_cfg {
	u32 reserved0;      /* +0x00 */
	u32 dev_id;         /* +0x04 */
	u32 chip_type;      /* +0x08 */
	u8 fw_ver[5];       /* +0x0c */
	u8 api_ver[5];      /* +0x11 */
	u8 pad[2];          /* +0x16 */
	u32 max_demods;     /* +0x18 */
	u32 chip_id;        /* +0x1c */
	u8 private_data[0xb0];
};

/* /sys/lnb_conf/ Konfiguration (identisch zum Original-Treiber) */
struct lnb_conf_state {
	struct kobject kobj;
	u32 mode;           /* 0=Quattro, 1=Quad, 2=DiSEqC1.0, 3=Off, 4=Unicable-XBar */
	u32 rfin[4];        /* Zuordnung / Band-Maske für Tuner 0..3 */
	u32 diseqc_only;
	u32 voltage_boost;
	u32 default_tuner;
	u32 active_ports;
        u32 uni_dsq_id;
        u32 uni_opmode;
        u32 uni_a8297_r1;
};

#define MAX_HYDRA_DEVS 4

struct tb100_tuner_slot {
	bool active;
	u32 last_band_cfg;
	struct a8297_tctrl *tctrl;
	struct mutex lock;
};

struct tb100_hydra_dev {
	bool in_use;
	u8 dev_id;
	u8 addr;
	u32 chip_type;
	u32 chip_ver;
	struct i2c_adapter *adap;
	struct lnb_conf_state lnb_conf;
	bool sysfs_created;
	struct tb100_tuner_slot tuners[4];
	struct list_head fe_list;
};

struct tb100_fe_priv {
	struct list_head list;
	struct tb100_hydra_dev *hdev;
	struct dvb_frontend *inner_fe;
	struct dvb_frontend outer_fe;
	u32 demod_idx;
	u32 assigned_tuner;
	fe_sec_voltage_t voltage;
	fe_sec_tone_mode_t tone;
	fe_sec_mini_cmd_t burst;
	bool has_diseqc_cmd;
	struct dvb_diseqc_master_cmd last_cmd;
        u32 last_freq;
        u32 last_sr;
        u32 last_sys; 
};

static struct tb100_hydra_dev hydra_devs[MAX_HYDRA_DEVS];
static DEFINE_MUTEX(hydra_global_lock);

/* --- Allegro A8297 I2C-Helfer --- */

irqreturn_t a8297_isr(int irq, void *dev_id)
{
	struct a8297_dev *dev = dev_id;

	if (dev && dev->irq_enabled && !dev->fault_pending)
		schedule_work(&dev->fault_work);
	return IRQ_HANDLED;
}
EXPORT_SYMBOL(a8297_isr);

static int a8297_write_ctrl(struct a8297_dev *dev, u8 val)
{
	u8 buf[2] = { 0x00, val };
	struct i2c_msg msg = {
		.addr = dev->client->addr,
		.flags = 0,
		.len = 2,
		.buf = buf,
	};
	int ret = i2c_transfer(dev->client->adapter, &msg, 1);

	if (ret == 1) {
		dev->reg_ctrl_shadow = val;
		return 0;
	}
	dev_err(&dev->client->dev, "a8297 i2c write failed: %d\n", ret);
	return -EIO;
}

static int a8297_write_reg1(struct a8297_dev *dev, u8 val)
{
	u8 buf[2] = { 0x01, val };
	struct i2c_msg msg = {
		.addr = dev->client->addr,
		.flags = 0,
		.len = 2,
		.buf = buf,
	};
	int ret = i2c_transfer(dev->client->adapter, &msg, 1);

	if (ret == 1) {
		dev->reg_tone_shadow = val;
		return 0;
	}
	dev_err(&dev->client->dev, "a8297 reg1 i2c write failed: %d\n", ret);
	return -EIO;
}

static int a8297_read_regs(struct a8297_dev *dev, u8 *r0, u8 *r1)
{
	static const u8 reg_addr0 = 0x00;
	static const u8 reg_addr1 = 0x01;
	static u8 val0, val1;
	int ret;

	if (!dev || !dev->client)
		return -ENODEV;

	/* 1. Register-Adresse 0x00 schreiben (1 Byte) + STOP */
	ret = i2c_master_send(dev->client, &reg_addr0, 1);
	if (ret != 1) {
		dev_err(&dev->client->dev, "a8297 reg0 write addr failed: %d\n", ret);
		return (ret < 0) ? ret : -EIO;
	}

	/* 2. Status-Register 0 direkt lesen (1 Byte) + STOP */
	ret = i2c_master_recv(dev->client, &val0, 1);
	if (ret != 1) {
		dev_err(&dev->client->dev, "a8297 reg0 read data failed: %d\n", ret);
		return (ret < 0) ? ret : -EIO;
	}

	/* 3. Register-Adresse 0x01 schreiben (1 Byte) + STOP */
	ret = i2c_master_send(dev->client, &reg_addr1, 1);
	if (ret != 1) {
		dev_err(&dev->client->dev, "a8297 reg1 write addr failed: %d\n", ret);
		return (ret < 0) ? ret : -EIO;
	}

	/* 4. Status-Register 1 direkt lesen (1 Byte) + STOP */
	ret = i2c_master_recv(dev->client, &val1, 1);
	if (ret != 1) {
		dev_err(&dev->client->dev, "a8297 reg1 read data failed: %d\n", ret);
		return (ret < 0) ? ret : -EIO;
	}

	if (r0)
		*r0 = val0;
	if (r1)
		*r1 = val1;

	return 0;
}

static void a8297_ensure_awake(struct a8297_dev *dev)
{
	u8 dummy0 = 0, dummy1 = 0;
	int want_en = dev->en_gpio.active_low ? 0 : 1;   /* bei act_low=0 -> 1 (EIN) */
	int want_rst = dev->rst_gpio.active_low ? 1 : 0; /* bei act_low=1 -> 1 (Reset frei!) */

	if (dev->awake_done &&
	    (!dev->has_en || gpio_get_value(dev->en_gpio.gpio) == want_en) &&
	    (!dev->has_rst || gpio_get_value(dev->rst_gpio.gpio) == want_rst))
		return;

	pr_info("a8297_wakeup: addr=0x%02x setting EN(%d)->%d, RST(%d)->%d\n",
		dev->client ? dev->client->addr : 0,
		dev->en_gpio.gpio, want_en,
		dev->rst_gpio.gpio, want_rst);

	/* 1. Enable aktivieren (1) */
	if (dev->has_en && gpio_is_valid(dev->en_gpio.gpio)) {
		gpio_set_value(dev->en_gpio.gpio, want_en);
		msleep(dev->en_gpio.postdelay_ms ? dev->en_gpio.postdelay_ms : 10);
	}

	/* 2. Reset freigeben (1) */
	if (dev->has_rst && gpio_is_valid(dev->rst_gpio.gpio)) {
		gpio_set_value(dev->rst_gpio.gpio, want_rst);
		msleep(dev->rst_gpio.postdelay_ms ? dev->rst_gpio.postdelay_ms : 10);
	}

	dev->awake_done = 1;

	a8297_read_regs(dev, &dummy0, &dummy1);
	pr_info("a8297_wakeup: addr=0x%02x dummy read -> r0=0x%02x, r1=0x%02x\n",
		dev->client ? dev->client->addr : 0, dummy0, dummy1);
}

static void a8297_sleep_if_idle(struct a8297_dev *dev)
{
	int off_en = dev->en_gpio.active_low ? 1 : 0;   /* bei act_low=0 -> 0 (AUS) */
	int off_rst = dev->rst_gpio.active_low ? 0 : 1; /* bei act_low=1 -> 0 (Reset aktiv!) */

	if (!dev->awake_done)
		return;

	if ((dev->reg_ctrl_shadow & 0x88) != 0)
		return;

	pr_info("a8297_sleep: addr=0x%02x putting chip to sleep\n",
		dev->client ? dev->client->addr : 0);

	if (dev->has_rst && gpio_is_valid(dev->rst_gpio.gpio))
		gpio_set_value(dev->rst_gpio.gpio, off_rst);

	if (dev->has_en && gpio_is_valid(dev->en_gpio.gpio))
		gpio_set_value(dev->en_gpio.gpio, off_en);

	dev->reg_ctrl_shadow = 0;
	dev->reg_tone_shadow = 0;
	dev->awake_done = 0;
}

static int a8297_verify_ok(struct a8297_tctrl *tctrl, bool wait_tone_idle)
{
	struct a8297_dev *dev;
	u8 r0 = 0, r1 = 0;
	u8 ch, volt_mask, tone_mask;
	int retry, ret = 0;

	if (!tctrl || !tctrl->parent)
		return 0;

	dev = tctrl->parent;
	ch = tctrl->channel & 1;

	volt_mask = (1 << ch) | (1 << (ch + 4));
	tone_mask = (1 << (ch + 2));

	/* 1. Einmaliger Dummy-Read zum Löschen eventueller Einschalt-Latches */
	mutex_lock(&dev->lock);
	a8297_read_regs(dev, &r0, &r1);
	mutex_unlock(&dev->lock);
	pr_info("a8297_verify: LNB%u (ch=%u) dummy read -> r0=0x%02x, r1=0x%02x (volt_mask=0x%02x, tone_mask=0x%02x)\n",
		ch + 1, ch, r0, r1, volt_mask, tone_mask);
	msleep(10);

	/* 2. Live-Status prüfen (bis zu 30x = 600ms für Kaltstart-Rampe von 0V auf 18V) */
	for (retry = 0; retry < 35; retry++) {
		mutex_lock(&dev->lock);
		ret = a8297_read_regs(dev, &r0, &r1);
		mutex_unlock(&dev->lock);
		if (ret)
			return ret;

		pr_info("a8297_verify: LNB%u (ch=%u) try=%d -> r0=0x%02x, r1=0x%02x\n",
			ch + 1, ch, retry, r0, r1);

		if (r0 & volt_mask) {
			if (retry < 30) {
				msleep(20);
				continue;
			}
			dev_err(&dev->client->dev,
				"a8297 LNB%u (ch %u) voltage fault (r0=0x%02x, mask=0x%02x)\n",
				ch + 1, ch, r0, volt_mask);
			return -EIO;
		}

		if (wait_tone_idle && (r1 & tone_mask)) {
			msleep(10);
			continue;
		}

		pr_info("a8297_verify: LNB%u (ch=%u) OK! (r0=0x%02x, r1=0x%02x)\n",
			ch + 1, ch, r0, r1);
		return 0;
	}

	dev_err(&dev->client->dev,
		"a8297 LNB%u (ch %u) tone busy timeout (r1=0x%02x, mask=0x%02x)\n",
		ch + 1, ch, r1, tone_mask);
	return -EIO;
}
/* --- Sysfs /sys/lnb_conf/* --- */

struct lnb_sysfs_attr {
	struct attribute attr;
	int id; /* 0=mode, 1..4=rfin0..3, 5=diseqc_only */
};

static ssize_t lnb_sysfs_show(struct kobject *kobj, struct attribute *attr, char *buf)
{
	struct lnb_conf_state *lc = container_of(kobj, struct lnb_conf_state, kobj);
	struct lnb_sysfs_attr *la = container_of(attr, struct lnb_sysfs_attr, attr);

	switch (la->id) {
	case 0:
		return scnprintf(buf, PAGE_SIZE, "%u\n", lc->mode);
	case 1:
	case 2:
	case 3:
	case 4:
		return scnprintf(buf, PAGE_SIZE, "%u\n", lc->rfin[la->id - 1]);
	case 5:
		return scnprintf(buf, PAGE_SIZE, "%u\n", lc->diseqc_only);
	case 6:
		return scnprintf(buf, PAGE_SIZE, "%u\n", lc->voltage_boost);
	case 7:
		return scnprintf(buf, PAGE_SIZE, "%u\n", lc->default_tuner);
	case 8:
		return scnprintf(buf, PAGE_SIZE, "%u\n", lc->active_ports);
	case 9:
		return scnprintf(buf, PAGE_SIZE, "%u\n", lc->uni_dsq_id);
        case 10:
                return scnprintf(buf, PAGE_SIZE, "%u\n", lc->uni_opmode);
        case 11:
                return scnprintf(buf, PAGE_SIZE, "%u\n", lc->uni_a8297_r1);
	default:
		return -EINVAL;
	}
}

static ssize_t lnb_sysfs_store(struct kobject *kobj, struct attribute *attr,
			       const char *buf, size_t count)
{
	struct lnb_conf_state *lc = container_of(kobj, struct lnb_conf_state, kobj);
	struct lnb_sysfs_attr *la = container_of(attr, struct lnb_sysfs_attr, attr);
	unsigned int val;

	if (kstrtouint(buf, 0, &val))
		return -EINVAL;

	switch (la->id) {
	case 0:
		if (val > 4)
			return -EINVAL;
		lc->mode = val;
		break;
	case 1:
	case 2:
	case 3:
	case 4:
		lc->rfin[la->id - 1] = val & 0x13;
		break;
	case 5:
		lc->diseqc_only = val ? 1 : 0;
		break;
	case 6:
		lc->voltage_boost = val ? 1 : 0;
		break;
	case 7:
		lc->default_tuner = val & 3;
		break;
	case 8:
		lc->active_ports = val & 0xf;
		break;
	case 9:
		lc->uni_dsq_id = val & 3;
		break;
        case 10:
                lc->uni_opmode = val ? 1 : 0;
                break;
        case 11:
                lc->uni_a8297_r1 = val & 0xff;
                break;
	default:
		return -EINVAL;
	}
	return count;
}

static const struct sysfs_ops lnb_sysfs_ops = {
	.show = lnb_sysfs_show,
	.store = lnb_sysfs_store,
};

static struct lnb_sysfs_attr attr_mode = { .attr = { .name = "mode", .mode = 0644 }, .id = 0 };
static struct lnb_sysfs_attr attr_rfin0 = { .attr = { .name = "rfin0", .mode = 0644 }, .id = 1 };
static struct lnb_sysfs_attr attr_rfin1 = { .attr = { .name = "rfin1", .mode = 0644 }, .id = 2 };
static struct lnb_sysfs_attr attr_rfin2 = { .attr = { .name = "rfin2", .mode = 0644 }, .id = 3 };
static struct lnb_sysfs_attr attr_rfin3 = { .attr = { .name = "rfin3", .mode = 0644 }, .id = 4 };
static struct lnb_sysfs_attr attr_diseqc = { .attr = { .name = "diseqc_only", .mode = 0644 }, .id = 5 };
static struct lnb_sysfs_attr attr_boost = { .attr = { .name = "voltage_boost", .mode = 0644 }, .id = 6 };
static struct lnb_sysfs_attr attr_default = { .attr = { .name = "default_tuner", .mode = 0644 }, .id = 7 };
static struct lnb_sysfs_attr attr_active = { .attr = { .name = "active_ports", .mode = 0644 }, .id = 8 };
static struct lnb_sysfs_attr attr_uni_dsq_id = { .attr = { .name = "uni_dsq_id", .mode = 0644 }, .id = 9 };

static struct lnb_sysfs_attr attr_uni_opmode = { .attr = { .name = "uni_opmode", .mode = 0644 }, .id = 10 };
static struct lnb_sysfs_attr attr_uni_a8297_r1 = { .attr = { .name = "uni_a8297_r1", .mode = 0644 }, .id = 11 };
static struct attribute *lnb_default_attrs[] = {
	&attr_mode.attr,
	&attr_rfin0.attr,
	&attr_rfin1.attr,
	&attr_rfin2.attr,
	&attr_rfin3.attr,
	&attr_diseqc.attr,
	&attr_boost.attr,
	&attr_default.attr,
	&attr_active.attr,
	&attr_uni_dsq_id.attr,
        &attr_uni_opmode.attr,
        &attr_uni_a8297_r1.attr,
        NULL,
};

static struct kobj_type lnb_ktype = {
	.sysfs_ops = &lnb_sysfs_ops,
	.default_attrs = lnb_default_attrs,
};
/* --- Tuner-Auswahl & LNB-Matrix-Steuerung --- */

static u32 tb100_select_tuner(struct tb100_fe_priv *priv)
{
	struct tb100_hydra_dev *hdev = priv->hdev;
	u32 mode = hdev->lnb_conf.mode;
	u32 want_bits = 0;
	u32 i;

	if (mode == 4)
		return hdev->lnb_conf.default_tuner & 3;

	/* Auf dem TB100 liegt RFIN1 am Gehäuse auf Tuner 3 (a8297@9 tctrl2) */
	if (mode == 1 || mode == 2) {
		static const u32 demod_to_tuner[4] = { 3, 2, 1, 0 };
		u32 demod = priv->demod_idx & 3;
		return demod_to_tuner[demod];
	}

	if (priv->voltage == SEC_VOLTAGE_18)
		want_bits |= 0x01;
	if (priv->tone == SEC_TONE_ON)
		want_bits |= 0x02;

	for (i = 0; i < 4; i++) {
		if ((hdev->lnb_conf.rfin[i] & 0x03) == want_bits)
			return i;
	}
	return 3;
}

static int a8297_set_voltage_hw(struct a8297_tctrl *tctrl, fe_sec_voltage_t volt)
{
	struct a8297_dev *dev;
	u8 val, vbits, en_bit;
	int ret;

	if (!tctrl || !tctrl->parent) {
		pr_err("tb100_hydra: a8297_set_voltage_hw: tctrl not bound (check A8297 I2C probe)!\n");
		return -ENODEV;
	}

	dev = tctrl->parent;
	mutex_lock(&dev->lock);

	en_bit = (tctrl->channel == 0) ? 0x08 : 0x80;

	if (volt == SEC_VOLTAGE_OFF) {
		if (!dev->awake_done) {
			mutex_unlock(&dev->lock);
			return 0;
		}

		val = dev->reg_ctrl_shadow & ~en_bit;
		pr_info("a8297_set_voltage: addr=0x%02x ch=%u OFF -> ctrl=0x%02x\n",
			dev->client ? dev->client->addr : 0, tctrl->channel, val);
		ret = a8297_write_ctrl(dev, val);
		if (!ret) {
			u8 r1 = 0;
			if (val & 0x08)
				r1 |= 0x01;
			if (val & 0x80)
				r1 |= 0x10;
			a8297_write_reg1(dev, r1);
		}

		a8297_sleep_if_idle(dev);
		mutex_unlock(&dev->lock);
		return ret;
	}

	/* Spannung einschalten (13V / 18V): Chip zuerst per GPIO aufwecken */
	a8297_ensure_awake(dev);

	val = dev->reg_ctrl_shadow;
	if (!(val & en_bit)) {
		a8297_write_ctrl(dev, val & ~en_bit);
		msleep(5);
	}

	if (volt == SEC_VOLTAGE_13)
		vbits = dev->voltage_boost ? 0x02 : 0x00;
	else
		vbits = dev->voltage_boost ? 0x05 : 0x04;

	if (tctrl->channel == 0)
		val = (val & 0xf0) | 0x08 | vbits;
	else
		val = (val & 0x0f) | 0x80 | (vbits << 4);

	pr_info("a8297_set_voltage: addr=0x%02x ch=%u volt=%s (boost=%u) -> ctrl=0x%02x\n",
		dev->client ? dev->client->addr : 0, tctrl->channel,
		(volt == SEC_VOLTAGE_13) ? "13V" : "18V",
		dev->voltage_boost, val);

	ret = a8297_write_ctrl(dev, val);
	if (!ret) {
		u8 r1 = 0;
		if (val & 0x08)
			r1 |= 0x01;
		if (val & 0x80)
			r1 |= 0x10;
		a8297_write_reg1(dev, r1);
	}
	mutex_unlock(&dev->lock);

	if (!ret)
		msleep(150);

	return ret;
}

static int tb100_apply_lnb_and_tuner(struct tb100_fe_priv *priv)
{
	struct tb100_hydra_dev *hdev = priv->hdev;
	struct tb100_tuner_slot *slot;
	u32 tuner = tb100_select_tuner(priv);
	u32 mode = hdev->lnb_conf.mode;
	u32 band_cfg;
	fe_sec_voltage_t target_volt = priv->voltage;
	fe_sec_tone_mode_t target_tone = priv->tone;
	int ret = 0;

	if (mode == 3) {
		if (tuner < 4 && hdev->tuners[tuner].tctrl)
			a8297_set_voltage_hw(hdev->tuners[tuner].tctrl, SEC_VOLTAGE_OFF);
		return -ENODEV;
	}

	if (mode == 4) {
		if (tuner >= 4)
			tuner = 0;
		priv->assigned_tuner = tuner;
		mxl5xx_set_tuner(priv->inner_fe, tuner);
		slot = &hdev->tuners[tuner];
		mutex_lock(&slot->lock);
		if (!slot->active) {
			if (slot->tctrl && slot->tctrl->parent)
				((struct a8297_dev *)slot->tctrl->parent)->voltage_boost =
					hdev->lnb_conf.voltage_boost;
			a8297_set_voltage_hw(slot->tctrl, SEC_VOLTAGE_13);
			a8297_verify_ok(slot->tctrl, false);
			ret = mxl5xx_enable_tuner_hw(priv->inner_fe, tuner, 1);
			if (!ret) {
				msleep(200);
				slot->active = true;
			}
		}
		mutex_unlock(&slot->lock);
		return ret;
	}

	if (tuner >= 4)
		tuner = 0;

	priv->assigned_tuner = tuner;
	mxl5xx_set_tuner(priv->inner_fe, tuner);
	slot = &hdev->tuners[tuner];

	if (slot->tctrl && slot->tctrl->parent)
		((struct a8297_dev *)slot->tctrl->parent)->voltage_boost =
			hdev->lnb_conf.voltage_boost;

	mutex_lock(&slot->lock);

	if (!slot->active) {
		ret = mxl5xx_enable_tuner_hw(priv->inner_fe, tuner, 1);
		if (ret) {
			mutex_unlock(&slot->lock);
			return ret;
		}
		/* Tuner nach Aktivierung einschwingen lassen */
		msleep(300);
		slot->active = true;
	}

	/* Originalfirmware /sys/lnb_conf/mode: 0=Quattro, 1=Quad, 2=OneLNB/MiniDiSEqC, 3=Off */
	if (mode == 0) {
		u32 r = hdev->lnb_conf.rfin[tuner];
		target_volt = (r & 0x01) ? SEC_VOLTAGE_18 : SEC_VOLTAGE_13;
		target_tone = (r & 0x02) ? SEC_TONE_ON : SEC_TONE_OFF;
	} else if (target_volt == SEC_VOLTAGE_OFF) {
		target_volt = SEC_VOLTAGE_13;
		priv->voltage = SEC_VOLTAGE_13;
	}

	band_cfg = (target_volt & 0x0f) |
		   ((target_tone & 0x0f) << 4) |
		   ((priv->burst & 0x0f) << 8) |
		   (mode << 16);

	if (slot->last_band_cfg != band_cfg || priv->has_diseqc_cmd) {
		/* Vor Spannungs-/DiSEqC-Wechsel 22-kHz-Dauerton kurz abschalten */
		mxl5xx_set_tone_hw(priv->inner_fe, tuner, SEC_TONE_OFF);

		pr_info("tb100_apply_lnb: Mode=%u diseqc_only=%u priv_volt=%d target_volt=%d tone=%d burst=%d\n",
			mode, hdev->lnb_conf.diseqc_only, priv->voltage, target_volt, target_tone, priv->burst);

		ret = a8297_set_voltage_hw(slot->tctrl, target_volt);
		if (ret) {
			pr_err("tb100_apply_lnb: a8297_set_voltage_hw failed ret=%d\n", ret);
			mutex_unlock(&slot->lock);
			return ret;
		}

		if (target_volt != SEC_VOLTAGE_OFF) {
			/* Prueft r0 (Overcurrent) und r1 (Voltage OK) */
			ret = a8297_verify_ok(slot->tctrl, false);
			if (ret) {
				pr_err("tb100_apply_lnb: a8297_verify_ok failed (ret=%d)\n", ret);
				mutex_unlock(&slot->lock);
				return ret;
			}
		}

		/* Mode 2 = DiSEqC 1.0 (Sat A/B): nur 4-Byte Master-Command senden */
		if (mode == 2 && priv->has_diseqc_cmd) {
			pr_info("tb100_diseqc: tuner=%u msg=%02x %02x %02x %02x\n",
				tuner, priv->last_cmd.msg[0], priv->last_cmd.msg[1],
				priv->last_cmd.msg[2], priv->last_cmd.msg[3]);
			msleep(30);
			mxl5xx_diseqc_cmd(priv->inner_fe, tuner, &priv->last_cmd);
			msleep(150);
		}
		priv->has_diseqc_cmd = false;

		if (target_tone == SEC_TONE_ON)
			mxl5xx_set_tone_hw(priv->inner_fe, tuner, SEC_TONE_ON);

		/* LNB-Oszillator / Spannungsumschaltung (13/18V & 22kHz) einschwingen lassen */
		msleep(100);

		slot->last_band_cfg = band_cfg;
	}

	mutex_unlock(&slot->lock);
	return 0;
}

/* --- Wrapper-Callbacks für struct dvb_frontend_ops --- */

static int tb100_fe_init(struct dvb_frontend *fe)
{
	struct tb100_fe_priv *priv = fe->demodulator_priv;
        pr_info("TB100_CALL: init demod=%u\n", priv->demod_idx);

	if (priv->inner_fe->ops.init)
		return priv->inner_fe->ops.init(priv->inner_fe);
	return 0;
}

static int tb100_fe_set_voltage(struct dvb_frontend *fe, fe_sec_voltage_t voltage)
{
        struct tb100_fe_priv *priv = fe->demodulator_priv;
        struct tb100_hydra_dev *hdev = priv->hdev;

        priv->voltage = voltage;

        if (hdev && hdev->lnb_conf.mode == 4) {
                u32 tuner = hdev->lnb_conf.default_tuner & 3;
                struct tb100_tuner_slot *slot = &hdev->tuners[tuner];
                int ret = 0;

                if (voltage == SEC_VOLTAGE_OFF)
                        return 0;

                priv->assigned_tuner = tuner;
                mxl5xx_set_tuner(priv->inner_fe, tuner);

                mutex_lock(&slot->lock);
                if (!slot->active) {
                        if (slot->tctrl && slot->tctrl->parent)
                                ((struct a8297_dev *)slot->tctrl->parent)->voltage_boost =
                                        hdev->lnb_conf.voltage_boost;
                        a8297_set_voltage_hw(slot->tctrl, SEC_VOLTAGE_13);
                        a8297_verify_ok(slot->tctrl, false);
                        ret = mxl5xx_enable_tuner_hw(priv->inner_fe, tuner, 1);
                        if (!ret) {
                                msleep(200);
                                slot->active = true;
                        }
                }
                if (!ret && slot->tctrl) {
                        ret = a8297_set_voltage_hw(slot->tctrl, voltage);
                        if (!ret && voltage == SEC_VOLTAGE_18)
                                ret = a8297_verify_ok(slot->tctrl, false);
                }
                mutex_unlock(&slot->lock);
                return ret;
        }

        /* Bei SEC_VOLTAGE_OFF direkt abschalten, falls kein anderer Demod den Tuner nutzt */
        if (voltage == SEC_VOLTAGE_OFF) {
                struct tb100_hydra_dev *hdev = priv->hdev;
                u32 tuner = priv->assigned_tuner & 3;
                struct tb100_tuner_slot *slot = &hdev->tuners[tuner];
                struct tb100_fe_priv *other;
                bool in_use = false;

                mutex_lock(&slot->lock);
                list_for_each_entry(other, &hdev->fe_list, list) {
                        if (other != priv && other->assigned_tuner == tuner &&
                            other->voltage != SEC_VOLTAGE_OFF) {
                                in_use = true;
                                break;
                        }
                }
                if (!in_use && slot->tctrl) {
                        a8297_set_voltage_hw(slot->tctrl, SEC_VOLTAGE_OFF);
                        slot->last_band_cfg = 0xffffffff;
                }
                mutex_unlock(&slot->lock);
        }
        return 0;
}

static int tb100_fe_sleep(struct dvb_frontend *fe)
{
	struct tb100_fe_priv *priv = fe->demodulator_priv;
	fe_sec_voltage_t saved_volt = priv->voltage;
	int ret;

	priv->last_freq = 0;
	ret = tb100_fe_set_voltage(fe, SEC_VOLTAGE_OFF);
        if (priv->inner_fe && priv->inner_fe->ops.sleep) 
                priv->inner_fe->ops.sleep(priv->inner_fe);
	if (saved_volt != SEC_VOLTAGE_OFF)
		priv->voltage = saved_volt;
	return ret;
}

static void tb100_fe_release(struct dvb_frontend *fe)
{
	struct tb100_fe_priv *priv = fe ? fe->demodulator_priv : NULL;

	if (!priv)
		return;

	mutex_lock(&hydra_global_lock);
	list_del(&priv->list);
	mutex_unlock(&hydra_global_lock);

	if (priv->inner_fe && priv->inner_fe->ops.release)
		priv->inner_fe->ops.release(priv->inner_fe);

	kfree(priv);
	module_put(THIS_MODULE);
}

static int tb100_fe_get_algo(struct dvb_frontend *fe)
{
	return DVBFE_ALGO_HW;
}

static void tb100_normalize_dtv_cache(struct dtv_frontend_properties *p)
{
	if (p->delivery_system == SYS_DVBS2) {
		if (p->modulation == QAM_AUTO || p->modulation == 0)
			p->modulation = PSK_8;
		if (p->rolloff == ROLLOFF_AUTO)
			p->rolloff = ROLLOFF_35;
	} else {
		p->delivery_system = SYS_DVBS;
		p->modulation = QPSK;
		p->rolloff = ROLLOFF_35;
		p->pilot = PILOT_OFF;
	}
	if (p->fec_inner == 0)
		p->fec_inner = FEC_AUTO;
}

static int tb100_fe_set_frontend(struct dvb_frontend *fe)
{
	struct tb100_fe_priv *priv = NULL;
	int ret;

        if (!fe || !fe->demodulator_priv) {
            pr_err("tb100_hydra: NULL fe or demodulator_priv\n");
            return -ENODEV;
        }

        priv = fe->demodulator_priv;

        tb100_normalize_dtv_cache(&fe->dtv_property_cache);
        pr_info("TB100_CALL: set_frontend demod=%u freq=%u\n", priv->demod_idx, fe->dtv_property_cache.frequency);

	ret = tb100_apply_lnb_and_tuner(priv);
	if (ret)
		return ret;

	priv->inner_fe->dtv_property_cache = fe->dtv_property_cache;
	if (priv->inner_fe->ops.set_frontend)
		ret = priv->inner_fe->ops.set_frontend(priv->inner_fe);
	else
		ret = priv->inner_fe->ops.tune(priv->inner_fe, true, 0, NULL, NULL);
	fe->dtv_property_cache = priv->inner_fe->dtv_property_cache;
	return ret;
}

static int tb100_fe_tune(struct dvb_frontend *fe, bool re_tune,
			 unsigned int mode_flags,
			 unsigned int *delay, fe_status_t *status)
{
	struct tb100_fe_priv *priv = fe ? fe->demodulator_priv : NULL;
	bool do_tune;
	int ret;

	if (!fe || !priv || !priv->inner_fe) {
		pr_err_ratelimited("tb100_hydra: NULL fe=%p priv=%p inner_fe=%p\n",
		                   fe, priv, priv ? priv->inner_fe : NULL);
		return -ENODEV;
	}

        tb100_normalize_dtv_cache(&fe->dtv_property_cache);
	if (!priv || !priv->inner_fe) {
		pr_err("tb100_fe_tune: ERROR priv=%p inner_fe=%p\n",
		       priv, priv ? priv->inner_fe : NULL);
		return -ENODEV;
	}

	do_tune = re_tune ||
		  (fe->dtv_property_cache.frequency >= 950000 &&
		   fe->dtv_property_cache.symbol_rate >= 1000000 &&
		   (priv->last_freq != fe->dtv_property_cache.frequency ||
		    priv->last_sr != fe->dtv_property_cache.symbol_rate ||
		    priv->last_sys != fe->dtv_property_cache.delivery_system));

	if (do_tune) {
		ret = tb100_apply_lnb_and_tuner(priv);
		if (ret) {
			pr_err("tb100_fe_tune: ERROR tb100_apply_lnb_and_tuner failed (demod=%u, ret=%d)\n",
			       priv->demod_idx, ret);
			return ret;
		}
		pr_info("tb100_fe_tune: OK apply_lnb (demod=%u, tuner=%u, freq=%u, sr=%u, sys=%u)\n",
			priv->demod_idx, priv->assigned_tuner,
			fe->dtv_property_cache.frequency,
			fe->dtv_property_cache.symbol_rate,
			fe->dtv_property_cache.delivery_system);
	}

	priv->inner_fe->dtv_property_cache = fe->dtv_property_cache;

	if (!priv->inner_fe->ops.tune) {
		pr_err("tb100_fe_tune: ERROR inner_fe->ops.tune is NULL (demod=%u)\n",
		       priv->demod_idx);
		return -ENOSYS;
	}

	ret = priv->inner_fe->ops.tune(priv->inner_fe, do_tune,
				       mode_flags, delay, status);
	if (ret) {
		pr_err("tb100_fe_tune: ERROR inner_fe->ops.tune failed (demod=%u, do_tune=%d, ret=%d)\n",
		       priv->demod_idx, do_tune, ret);
	}

	fe->dtv_property_cache = priv->inner_fe->dtv_property_cache;

	if (ret == 0 && do_tune) {
		priv->last_freq = fe->dtv_property_cache.frequency;
		priv->last_sr = fe->dtv_property_cache.symbol_rate;
		priv->last_sys = fe->dtv_property_cache.delivery_system;
	}

	return ret;
}

static int tb100_fe_read_status(struct dvb_frontend *fe, fe_status_t *status)
{
	struct tb100_fe_priv *priv = fe->demodulator_priv;

	return priv->inner_fe->ops.read_status(priv->inner_fe, status);
}

static int tb100_fe_read_snr(struct dvb_frontend *fe, u16 *snr)
{
	struct tb100_fe_priv *priv = fe->demodulator_priv;

	return priv->inner_fe->ops.read_snr(priv->inner_fe, snr);
}

static int tb100_fe_read_ber(struct dvb_frontend *fe, u32 *ber)
{
	struct tb100_fe_priv *priv = fe->demodulator_priv;

	return priv->inner_fe->ops.read_ber(priv->inner_fe, ber);
}

static int tb100_fe_read_signal_strength(struct dvb_frontend *fe, u16 *strength)
{
	struct tb100_fe_priv *priv = fe->demodulator_priv;

	return priv->inner_fe->ops.read_signal_strength(priv->inner_fe, strength);
}

static int tb100_fe_read_ucblocks(struct dvb_frontend *fe, u32 *ucblocks)
{
	struct tb100_fe_priv *priv = fe->demodulator_priv;

	return priv->inner_fe->ops.read_ucblocks(priv->inner_fe, ucblocks);
}

static int tb100_fe_get_frontend(struct dvb_frontend *fe)
{
	struct tb100_fe_priv *priv = fe->demodulator_priv;
	int ret;

	priv->inner_fe->dtv_property_cache = fe->dtv_property_cache;
	ret = priv->inner_fe->ops.get_frontend(priv->inner_fe);
	fe->dtv_property_cache = priv->inner_fe->dtv_property_cache;
	return ret;
}
/* old implementation
static int tb100_fe_set_voltage(struct dvb_frontend *fe, fe_sec_voltage_t voltage)
{
	struct tb100_fe_priv *priv = fe->demodulator_priv;

	if (voltage == SEC_VOLTAGE_OFF)
		return 0;

	priv->voltage = voltage;
	return 0;
}
*/

static int tb100_fe_set_tone(struct dvb_frontend *fe, fe_sec_tone_mode_t tone)
{
	struct tb100_fe_priv *priv = fe->demodulator_priv;

	priv->tone = tone;
	return 0;
}

static int tb100_fe_diseqc_send_master_cmd(struct dvb_frontend *fe,
					  struct dvb_diseqc_master_cmd *cmd)
{
	struct tb100_fe_priv *priv = fe->demodulator_priv;
	struct tb100_hydra_dev *hdev = priv->hdev;

	if (hdev->lnb_conf.mode == 4) {
		u32 tuner = hdev->lnb_conf.default_tuner & 3;
		u32 dsq_id = hdev->lnb_conf.uni_dsq_id & 3;
		struct tb100_tuner_slot *slot = &hdev->tuners[tuner];
		int ret;

		priv->assigned_tuner = tuner;
		mxl5xx_set_tuner(priv->inner_fe, tuner);
		pr_info("tb100_unicable: tuner=%u dsq=%u len=%u msg=%02x %02x %02x %02x %02x\n",
			tuner, dsq_id, cmd->msg_len,
			cmd->msg_len > 0 ? cmd->msg[0] : 0,
			cmd->msg_len > 1 ? cmd->msg[1] : 0,
			cmd->msg_len > 2 ? cmd->msg[2] : 0,
			cmd->msg_len > 3 ? cmd->msg[3] : 0,
			cmd->msg_len > 4 ? cmd->msg[4] : 0);

		mutex_lock(&slot->lock);

		/* 1. Sicherstellen, dass Tuner im MxL584 aktiv ist */
		if (!slot->active) {
			if (slot->tctrl && slot->tctrl->parent)
				((struct a8297_dev *)slot->tctrl->parent)->voltage_boost =
					hdev->lnb_conf.voltage_boost;
			a8297_set_voltage_hw(slot->tctrl, SEC_VOLTAGE_13);
			a8297_verify_ok(slot->tctrl, false);
			ret = mxl5xx_enable_tuner_hw(priv->inner_fe, tuner, 1);
			if (!ret) {
				msleep(200);
				slot->active = true;
			}
		}

		/* 2. Fuer Unicable-Telegramm (EN 50494 / EN 50607) zwingend 18V anlegen */
		if (slot->tctrl) {
			a8297_set_voltage_hw(slot->tctrl, SEC_VOLTAGE_18);
			a8297_verify_ok(slot->tctrl, false);
			/* LNB-Mikrocontroller Boot-/Einschwingzeit nach 0V/13V -> 18V */
			msleep(350);

			if (slot->tctrl->parent) {
				u8 r1 = hdev->lnb_conf.uni_a8297_r1 & 0x0f;
				if (slot->tctrl->channel & 1)
					r1 <<= 4;
				a8297_write_reg1(slot->tctrl->parent, r1);
			}
		}

		/* 3. DiSEqC-Hardware im MxL584 konfigurieren und 20 ms einschwingen */
		mxl5xx_config_diseqc_hw(priv->inner_fe, dsq_id,
					hdev->lnb_conf.uni_opmode);
		msleep(20);

		/* 4. Telegramm senden und 100 ms Uebertragung abwarten */
		ret = mxl5xx_diseqc_cmd(priv->inner_fe, dsq_id, cmd);
		if (!ret)
			msleep(100);

		/* 5. Nach dem Senden wieder auf 13V Ruhespannung absenken */
		if (slot->tctrl)
			a8297_set_voltage_hw(slot->tctrl, SEC_VOLTAGE_13);

		mutex_unlock(&slot->lock);
		return ret;
	}
	return 0;
}

static int tb100_fe_diseqc_send_burst(struct dvb_frontend *fe,
				      fe_sec_mini_cmd_t burst)
{
	struct tb100_fe_priv *priv = fe->demodulator_priv;

	priv->burst = burst;
	return 0;
}

static struct dvb_frontend_ops tb100_outer_ops = {
	.delsys = { SYS_DVBS, SYS_DVBS2, SYS_DSS },
	.info = {
		.name                = "MaxLinear MxL584 (OpenSource)",
		.frequency_min       = 950000,
		.frequency_max       = 2150000,
		.frequency_stepsize  = 0,
		.frequency_tolerance = 0,
		.symbol_rate_min     = 1000000,
		.symbol_rate_max     = 45000000,
		.caps                = FE_CAN_INVERSION_AUTO |
				       FE_CAN_FEC_AUTO |
				       FE_CAN_QPSK |
				       FE_CAN_2G_MODULATION |
                                       FE_CAN_RECOVER
	},
	.init                   = tb100_fe_init,
	.sleep                  = tb100_fe_sleep,
	.release                = tb100_fe_release,
	.get_frontend_algo      = tb100_fe_get_algo,
	.tune                   = tb100_fe_tune,
	.read_status            = tb100_fe_read_status,
	.read_snr               = tb100_fe_read_snr,
	.read_ber               = tb100_fe_read_ber,
	.read_signal_strength   = tb100_fe_read_signal_strength,
	.read_ucblocks          = tb100_fe_read_ucblocks,
        .set_frontend           = tb100_fe_set_frontend,
	.get_frontend           = tb100_fe_get_frontend,
	.set_voltage            = tb100_fe_set_voltage,
	.set_tone               = tb100_fe_set_tone,
	.diseqc_send_master_cmd = tb100_fe_diseqc_send_master_cmd,
	.diseqc_send_burst      = tb100_fe_diseqc_send_burst,
};
/* --- Exportierte Einstiegspunkte für create_fe.c --- */

int hydra_device_register(struct i2c_adapter *adap, u8 addr, struct hydra_dev_cfg *cfg)
{
	struct tb100_hydra_dev *hdev = NULL;
	u32 chipver = 2;
	int i, ret;

	if (!adap || !cfg)
		return -EINVAL;

	mutex_lock(&hydra_global_lock);
	for (i = 0; i < MAX_HYDRA_DEVS; i++) {
		if (!hydra_devs[i].in_use) {
			hdev = &hydra_devs[i];
			memset(hdev, 0, sizeof(*hdev));
			hdev->in_use = true;
			hdev->dev_id = i;
			break;
		}
	}
	mutex_unlock(&hydra_global_lock);

	if (!hdev)
		return -ENOMEM;

	hdev->adap = adap;
	hdev->addr = addr;
	hdev->chip_type = cfg->chip_type;
	INIT_LIST_HEAD(&hdev->fe_list);

	for (i = 0; i < 4; i++) {
		mutex_init(&hdev->tuners[i].lock);
		hdev->tuners[i].last_band_cfg = 0xffffffff;
	}

	/* Standardmäßig Single-LNB-Modus (3) + RFIN1-Zuordnung wie im Original */
	hdev->lnb_conf.mode = 3;
	hdev->lnb_conf.rfin[0] = 0;
	hdev->lnb_conf.rfin[1] = 1;
	hdev->lnb_conf.rfin[2] = 2;
	hdev->lnb_conf.rfin[3] = 3;
	hdev->lnb_conf.diseqc_only = 0;
	hdev->lnb_conf.voltage_boost = 0;
	hdev->lnb_conf.default_tuner = 0;
	hdev->lnb_conf.active_ports = 0;
        hdev->lnb_conf.uni_dsq_id = 0;
        hdev->lnb_conf.uni_opmode = 0;
        hdev->lnb_conf.uni_a8297_r1 = 3;

	/* Chip-Version auslesen (1 = A1, 2 = B0) */
	if (mxl5xx_get_chipversion(adap, addr, &chipver) == 0)
		hdev->chip_ver = chipver;
	else
		hdev->chip_ver = 2;

	cfg->dev_id = hdev->dev_id;
	cfg->chip_id = (hdev->chip_ver == 2) ? 0x584 : 0x581;
	cfg->max_demods = (cfg->chip_type == 1) ? 8 : 4;

	ret = kobject_init_and_add(&hdev->lnb_conf.kobj, &lnb_ktype, NULL, "lnb_conf");
	if (ret == 0)
		hdev->sysfs_created = true;
	else
		pr_warn("tb100_hydra: /sys/lnb_conf konnte nicht erstellt werden (%d)\n", ret);

	pr_info("tb100_hydra: Registered MxL58x dev_id=%u on I2C 0x%02x (chip_ver=%u)\n",
		hdev->dev_id, addr, hdev->chip_ver);
	return 0;
}
EXPORT_SYMBOL(hydra_device_register);

void hydra_device_unregister(struct hydra_dev_cfg *cfg)
{
	struct tb100_hydra_dev *hdev;

	if (!cfg || cfg->dev_id >= MAX_HYDRA_DEVS)
		return;

	mutex_lock(&hydra_global_lock);
	hdev = &hydra_devs[cfg->dev_id];
	if (hdev->in_use) {
		if (hdev->sysfs_created) {
			kobject_put(&hdev->lnb_conf.kobj);
			hdev->sysfs_created = false;
		}
		hdev->in_use = false;
	}
	mutex_unlock(&hydra_global_lock);
}
EXPORT_SYMBOL(hydra_device_unregister);

static void tb100_bind_a8297(struct tb100_hydra_dev *hdev, void *lnb_head)
{
	struct list_head *head;
	struct a8297_dev *adev;

	if (!lnb_head)
		return;

	/* create_fe.c übergibt ((u8 *)&a8297_tctrl_list - 0x80) */
	head = (struct list_head *)((u8 *)lnb_head + 0x80);
	list_for_each_entry(adev, head, list) {
		if (adev->tctrl1.index < 4)
			hdev->tuners[adev->tctrl1.index].tctrl = &adev->tctrl1;
		if (adev->tctrl2.index < 4)
			hdev->tuners[adev->tctrl2.index].tctrl = &adev->tctrl2;
	}
}

static u32 tb100_map_clk_phase(int ts_clk_phase)
{
	switch (ts_clk_phase) {
	case 90:
		return MXL_HYDRA_MPEG_CLK_PHASE_SHIFT_90_DEG;
	case 180:
		return MXL_HYDRA_MPEG_CLK_PHASE_SHIFT_180_DEG;
	case 270:
		return MXL_HYDRA_MPEG_CLK_PHASE_SHIFT_270_DEG;
	default:
		return MXL_HYDRA_MPEG_CLK_PHASE_SHIFT_0_DEG;
	}
}

struct dvb_frontend *hydra_fe_sat_attach(void *fw_ver_ptr, u8 dev_id,
					 u32 demod_idx, int ts_clk_phase,
					 void *lnb_head)
{
	struct tb100_hydra_dev *hdev;
	struct tb100_fe_priv *priv;
	struct mxl5xx_cfg mcfg;
	const struct firmware *fw = NULL;
	const char *fw_name;
	struct dvb_frontend *inner;

	if (dev_id >= MAX_HYDRA_DEVS)
		return NULL;

	hdev = &hydra_devs[dev_id];
	if (!hdev->in_use || demod_idx >= 8)
		return NULL;

	tb100_bind_a8297(hdev, lnb_head);

        if (hdev->chip_ver <2) {
                pr_err("tb100_hydra: Chip revision A0 not supported!\n");
                return NULL;
        }

	fw_name = "dvb-fe-mxl5xx.fw";

	if (request_firmware(&fw, fw_name, &hdev->adap->dev) != 0) {
		pr_err("tb100_hydra: Firmware %s nicht gefunden!\n", fw_name);
		return NULL;
	}

	memset(&mcfg, 0, sizeof(mcfg));
	mcfg.adr = hdev->addr;
	mcfg.type = (hdev->chip_type == 3) ? MXL_HYDRA_DEVICE_544 : MXL_HYDRA_DEVICE_584;
	mcfg.clk = 24000000;
	mcfg.cap = 12;
	mcfg.ts_clk = 69;
	mcfg.ts_clk_phase = tb100_map_clk_phase(ts_clk_phase);
	mcfg.fw = (u8 *)fw->data;
	mcfg.fw_len = fw->size;

	inner = mxl5xx_attach(hdev->adap, &mcfg, demod_idx, 3);
	release_firmware(fw);

	if (!inner) {
		pr_err("tb100_hydra: mxl5xx_attach failed for demod %u\n", demod_idx);
		return NULL;
	}

	priv = kzalloc(sizeof(*priv), GFP_KERNEL);
	if (!priv) {
		if (inner->ops.release)
			inner->ops.release(inner);
		return NULL;
	}

	priv->hdev = hdev;
	priv->inner_fe = inner;
	priv->demod_idx = demod_idx;
	priv->assigned_tuner = 0;
	priv->voltage = SEC_VOLTAGE_OFF;
	priv->tone = SEC_TONE_OFF;
	priv->burst = SEC_MINI_A;
	priv->outer_fe.ops = tb100_outer_ops;
	priv->outer_fe.demodulator_priv = priv;

	mutex_lock(&hydra_global_lock);
	list_add_tail(&priv->list, &hdev->fe_list);
	mutex_unlock(&hydra_global_lock);
	pr_info("tb100_hydra: Attached demod %u (ts_clk_phase=%d)\n",
		demod_idx, ts_clk_phase);
        try_module_get(THIS_MODULE);
	return &priv->outer_fe;
}
EXPORT_SYMBOL(hydra_fe_sat_attach);

MODULE_DESCRIPTION("Open-Source MaxLinear MxL58x / Allegro A8297 Driver for Abilis TB100");
MODULE_AUTHOR("Open-Source Port (based on dddvb by Ralph & Marcus Metzler)");
MODULE_LICENSE("GPL");

