#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/init.h>
#include <linux/slab.h>
#include <linux/i2c.h>
#include <linux/of.h>
#include <linux/of_gpio.h>
#include <linux/of_i2c.h>
#include <linux/gpio.h>
#include <linux/delay.h>
#include <linux/list.h>
#include <linux/mutex.h>
#include <linux/debugfs.h>
#include <linux/seq_file.h>
#include <linux/interrupt.h>
#include <linux/workqueue.h>

#include "dvb_frontend.h"
#include "stv090x.h"
#include "stv6120.h"
#include "lnbh24.h"
#include "tb100_dvb.h"

struct tb100_gpio_desc {
	int gpio;
	int active_low;
	u32 delay_ms;
	u32 postdelay_ms;
};

/*
 * Shared-Context für Multi-Demodulator-Chips (Hydra MxL584/544 & MxL258/254)
 * Gesamtgröße: 0xe4 Bytes (0xd0 Bytes Chip-Config + 0x14 Bytes Liste/Refcount)
 */
struct hydra_dev_cfg {
	u32 reserved0;          /* +0x00 */
	u32 dev_id;             /* +0x04 */
	u32 chip_type;          /* +0x08 */
	u8 fw_ver[5];           /* +0x0c */
	u8 api_ver[5];          /* +0x11 */
	u8 pad[2];              /* +0x16 */
	u32 max_demods;         /* +0x18 */
	u32 chip_id;            /* +0x1c */
	u8 private_data[0xb0];  /* +0x20 .. +0xcf */
};

struct tb100_shared_ctx {
	struct hydra_dev_cfg cfg;   /* +0x00 .. +0xcf */
	struct i2c_adapter *adap;   /* +0xd0 */
	u8 addr;                    /* +0xd4 */
	int refcount;               /* +0xdc */
	struct list_head list;      /* +0xe0 */
};

static LIST_HEAD(hydra_dev_list);
static LIST_HEAD(mxl25x_dev_list);
static DEFINE_MUTEX(tb100_fe_lock);

static int parse_gpio(const char *name, struct device_node *np,
		      struct device *dev, struct tb100_gpio_desc *out)
{
	char prop_name[64];
	enum of_gpio_flags flags = 0;
	unsigned long gflags;
	int gpio;

	if (!out || !np)
		return -EINVAL;

	snprintf(prop_name, sizeof(prop_name), "%s-gpio", name);
	gpio = of_get_named_gpio_flags(np, prop_name, 0, &flags);
	if (gpio < 0)
		return -ENODEV;

	out->gpio = gpio;
	out->active_low = (flags & OF_GPIO_ACTIVE_LOW) ? 1 : 0;

	snprintf(prop_name, sizeof(prop_name), "%s-delay", name);
	if (of_property_read_u32(np, prop_name, &out->delay_ms) != 0)
		out->delay_ms = 5;

	snprintf(prop_name, sizeof(prop_name), "%s-postdelay", name);
	if (of_property_read_u32(np, prop_name, &out->postdelay_ms) != 0)
		out->postdelay_ms = 5;

	gflags = out->active_low ? GPIOF_OUT_INIT_HIGH : GPIOF_OUT_INIT_LOW;
	if (dev) {
		if (devm_gpio_request_one(dev, out->gpio, gflags, name) != 0)
			return -EBUSY;
	} else {
		if (gpio_request_one(out->gpio, gflags, name) != 0)
			return -EBUSY;
	}
	return 0;
}

static void tb100_gpio_set(struct tb100_gpio_desc *g, int asserted)
{
	int val = asserted ? 1 : 0;

	if (g->active_low)
		val = !val;
	gpio_set_value_cansleep(g->gpio, val);
}

static int tb100_fe_parse_i2c(struct device_node *np,
			      struct i2c_adapter **adap, u8 *addr)
{
	struct device_node *i2c_np;
	u32 vals[2];

	if (of_property_read_u32_array(np, "i2c-device", vals, 2) != 0)
		return -EINVAL;

	i2c_np = of_find_node_by_phandle(vals[0]);
	if (!i2c_np)
		return -EINVAL;

	*adap = of_find_i2c_adapter_by_node(i2c_np);
	of_node_put(i2c_np);
	if (!*adap)
		return -ENODEV;

	*addr = (u8)(vals[1] & 0xff);
	return 0;
}

/* --- Dummy FE --- */

static void tb100_detach_dummy_fe(struct tb100_fe_handle *h)
{
	kfree(h);
}

static struct tb100_fe_handle *tb100_attach_dummy_fe(struct tb100_fe_handle *prev,
						     struct device_node *np, void *arg)
{
	struct tb100_fe_handle *h;
	struct dvb_frontend *(*attach_fn)(void) = NULL;
	const char *sym = "dvb_dummy_fe_qpsk_attach";

	if (prev)
		return ERR_PTR(-EINVAL);

	if (of_device_is_compatible(np, "abilis,dummy-ofdm"))
		sym = "dvb_dummy_fe_ofdm_attach";
	else if (of_device_is_compatible(np, "abilis,dummy-qam"))
		sym = "dvb_dummy_fe_qam_attach";

	h = kzalloc(sizeof(*h), GFP_KERNEL);
	if (!h)
		return ERR_PTR(-ENOMEM);

	h->detach = tb100_detach_dummy_fe;

	attach_fn = __symbol_get(sym);
	if (!attach_fn) {
		request_module("dvb_dummy_fe");
		attach_fn = __symbol_get(sym);
	}
	if (!attach_fn) {
		pr_err("DVB: Unable to find symbol %s()\n", sym);
		kfree(h);
		return ERR_PTR(-ENODEV);
	}

	h->fe = attach_fn();
	__symbol_put(sym);

	if (!h->fe) {
		kfree(h);
		return ERR_PTR(-ENODEV);
	}
	return h;
}

/* --- LNBH24 / LNBP24 SEC Controller --- */

struct tb100_lnb_handle {
	struct tb100_fe_handle base;
	struct i2c_adapter *adap;
};

static void tb100_detach_lnbp24(struct tb100_fe_handle *h)
{
	struct tb100_lnb_handle *lh = container_of(h, struct tb100_lnb_handle, base);

	if (lh->adap)
		put_device(&lh->adap->dev);
	kfree(lh);
}

static struct tb100_fe_handle *tb100_attach_lnbp24(struct tb100_fe_handle *prev,
						   struct device_node *np, void *arg)
{
	struct tb100_lnb_handle *lh;
	struct i2c_adapter *adap;
	u8 addr;
	struct dvb_frontend *(*attach_fn)(struct dvb_frontend *, struct i2c_adapter *,
					  u8, u8, u8);
	struct dvb_frontend *fe;
	int ret;

	if (!prev)
		return ERR_PTR(-EINVAL);

	ret = tb100_fe_parse_i2c(np, &adap, &addr);
	if (ret < 0)
		return ERR_PTR(ret);

	lh = kzalloc(sizeof(*lh), GFP_KERNEL);
	if (!lh) {
		put_device(&adap->dev);
		return ERR_PTR(-ENOMEM);
	}

	lh->base.detach = tb100_detach_lnbp24;
	lh->base.child = prev;
	lh->adap = adap;

	attach_fn = __symbol_get("lnbh24_attach");
	if (!attach_fn) {
		request_module("lnbh24");
		attach_fn = __symbol_get("lnbh24_attach");
	}
	if (!attach_fn) {
		pr_err("DVB: Unable to find symbol lnbh24_attach()\n");
		put_device(&adap->dev);
		kfree(lh);
		return ERR_PTR(-ENODEV);
	}

	fe = attach_fn(prev->fe, adap, 0, 0, addr);
	__symbol_put("lnbh24_attach");

	if (!fe) {
		put_device(&adap->dev);
		kfree(lh);
		return ERR_PTR(-ENODEV);
	}

	lh->base.fe = fe;
	return &lh->base;
}

/* --- STV0900 / STV0903 Demodulator --- */

struct tb100_stv090x_handle {
	struct tb100_fe_handle base;
	struct stv090x_config cfg;
	struct i2c_adapter *adap;
};

static void tb100_detach_stv090x(struct tb100_fe_handle *h)
{
	struct tb100_stv090x_handle *sh = container_of(h, struct tb100_stv090x_handle, base);

	if (sh->adap)
		put_device(&sh->adap->dev);
	kfree(sh);
}

static struct tb100_fe_handle *tb100_attach_stv090x(struct tb100_fe_handle *prev,
						    struct device_node *np, void *arg)
{
	struct tb100_stv090x_handle *sh;
	struct i2c_adapter *adap;
	u8 addr;
	u32 demod_idx = 0, xtal = 0;
	struct dvb_frontend *(*attach_fn)(const struct stv090x_config *,
					  struct i2c_adapter *, enum stv090x_demodulator);
	int ret;

	if (prev)
		return ERR_PTR(-EINVAL);

	if (of_property_read_u32(np, "demod-index", &demod_idx) != 0 ||
	    of_property_read_u32(np, "clock-frequency", &xtal) != 0)
		return ERR_PTR(-EINVAL);

	ret = tb100_fe_parse_i2c(np, &adap, &addr);
	if (ret < 0)
		return ERR_PTR(ret);

	sh = kzalloc(sizeof(*sh), GFP_KERNEL);
	if (!sh) {
		put_device(&adap->dev);
		return ERR_PTR(-ENOMEM);
	}

	sh->base.detach = tb100_detach_stv090x;
	sh->adap = adap;

	sh->cfg.device = of_device_is_compatible(np, "abilis-st,stv0900") ?
			 STV0900 : STV0903;
	sh->cfg.demod_mode = of_find_property(np, "stv090x-dual-mode", NULL) ?
			     STV090x_DUAL : STV090x_SINGLE;
	sh->cfg.clk_mode = of_find_property(np, "stv090x-clk-ext", NULL) ?
			   STV090x_CLK_EXT : STV090x_CLK_INT;
	sh->cfg.xtal = xtal;
	sh->cfg.address = addr;
	sh->cfg.ts1_mode = STV090x_TSMODE_SERIAL_CONTINUOUS;
	sh->cfg.ts2_mode = STV090x_TSMODE_SERIAL_CONTINUOUS;
	sh->cfg.repeater_level = STV090x_RPTLEVEL_16;

	attach_fn = __symbol_get("stv090x_attach");
	if (!attach_fn) {
		request_module("stv090x");
		attach_fn = __symbol_get("stv090x_attach");
	}
	if (!attach_fn) {
		pr_err("DVB: Unable to find symbol stv090x_attach()\n");
		put_device(&adap->dev);
		kfree(sh);
		return ERR_PTR(-ENODEV);
	}

	sh->base.fe = attach_fn(&sh->cfg, adap,
				demod_idx ? STV090x_DEMODULATOR_1 : STV090x_DEMODULATOR_0);
	__symbol_put("stv090x_attach");

	if (!sh->base.fe) {
		put_device(&adap->dev);
		kfree(sh);
		return ERR_PTR(-ENODEV);
	}

	return tb100_attach_fe_children(&sh->base, np, arg);
}

/* --- STV6120 Silicon Tuner --- */

static void tb100_detach_stv6120(struct tb100_fe_handle *h)
{
	struct tb100_stv6120_handle *th = container_of(h, struct tb100_stv6120_handle, base);

	if (th->adap)
		put_device(&th->adap->dev);
	kfree(th);
}

static struct tb100_fe_handle *tb100_attach_stv6120(struct tb100_fe_handle *prev,
						    struct device_node *np, void *arg)
{
	struct tb100_stv6120_handle *th;
	struct i2c_adapter *adap;
	u8 addr;
	u32 tuner_idx = 0, tuner_in = 0, xtal = 0, clkdiv = 0;
	struct dvb_frontend *(*attach_fn)(struct dvb_frontend *, struct i2c_adapter *,
					  const struct stv6120_config *, int);
	struct dvb_frontend *fe;
	int ret;

	if (!prev)
		return ERR_PTR(-EINVAL);

	if (of_property_read_u32(np, "tuner-index", &tuner_idx) != 0 ||
	    of_property_read_u32(np, "tuner-input", &tuner_in) != 0 ||
	    of_property_read_u32(np, "clock-frequency", &xtal) != 0)
		return ERR_PTR(-EINVAL);

	ret = tb100_fe_parse_i2c(np, &adap, &addr);
	if (ret < 0)
		return ERR_PTR(ret);

	th = kzalloc(sizeof(*th), GFP_KERNEL);
	if (!th) {
		put_device(&adap->dev);
		return ERR_PTR(-ENOMEM);
	}

	th->base.detach = tb100_detach_stv6120;
	th->base.child = prev;
	th->adap = adap;

	strncpy(th->cfg.name, np->name, sizeof(th->cfg.name) - 1);
	th->cfg.addr = addr;
	th->cfg.xtal = xtal;
        th->cfg.tuner_input = tuner_in;
	th->cfg.Rdiv = (of_property_read_u32(np, "output-clkdiv", &clkdiv) == 0) ? clkdiv : 1;

	attach_fn = __symbol_get("stv6120_attach");
	if (!attach_fn) {
		request_module("stv6120");
		attach_fn = __symbol_get("stv6120_attach");
	}
	if (!attach_fn) {
		pr_err("DVB: Unable to find symbol stv6120_attach()\n");
		put_device(&adap->dev);
		kfree(th);
		return ERR_PTR(-ENODEV);
	}

	fe = attach_fn(prev->fe, adap, &th->cfg, tuner_idx ? 1 : 0);
	__symbol_put("stv6120_attach");

	if (!fe) {
		put_device(&adap->dev);
		kfree(th);
		return ERR_PTR(-ENODEV);
	}

	th->base.fe = fe;
	return &th->base;
}

/* --- MxL101SF DVB-T Demodulator --- */

struct tb100_mxl101_handle {
	struct tb100_fe_handle base;
	u8 priv_cfg[20];
	struct i2c_adapter *adap;
};

static void tb100_detach_mxl101(struct tb100_fe_handle *h)
{
	struct tb100_mxl101_handle *mh = container_of(h, struct tb100_mxl101_handle, base);

	if (mh->adap)
		put_device(&mh->adap->dev);
	kfree(mh);
}

static struct tb100_fe_handle *tb100_attach_mxl101(struct tb100_fe_handle *prev,
						   struct device_node *np, void *arg)
{
	struct tb100_mxl101_handle *mh;
	struct i2c_adapter *adap;
	u8 addr;
	int splitter_gpio;
	int (*reg_fn)(struct i2c_adapter *, u8, void *);
	struct dvb_frontend *(*attach_fn)(void *, struct i2c_adapter *, u8, int);
	int ret;

	if (prev)
		return ERR_PTR(-EINVAL);

	ret = tb100_fe_parse_i2c(np, &adap, &addr);
	if (ret < 0)
		return ERR_PTR(ret);

	splitter_gpio = of_get_named_gpio(np, "splitter-gpio", 0);
	if (splitter_gpio < 0) {
		pr_err("Error: splitter-gpio not specified for MXL101\n");
		put_device(&adap->dev);
		return ERR_PTR(-EINVAL);
	}

	if (arg) {
		if (devm_gpio_request_one(arg, splitter_gpio, GPIOF_OUT_INIT_LOW, "splitter") != 0) {
			put_device(&adap->dev);
			return ERR_PTR(-EBUSY);
		}
	}

	mh = kzalloc(sizeof(*mh), GFP_KERNEL);
	if (!mh) {
		put_device(&adap->dev);
		return ERR_PTR(-ENOMEM);
	}

	mh->base.detach = tb100_detach_mxl101;
	mh->adap = adap;

	reg_fn = __symbol_get("mxl101SF_device_register");
	if (!reg_fn) {
		request_module("mxl101");
		reg_fn = __symbol_get("mxl101SF_device_register");
	}
	if (!reg_fn) {
		pr_err("DVB: Unable to find symbol mxl101SF_device_register()\n");
		put_device(&adap->dev);
		kfree(mh);
		return ERR_PTR(-ENODEV);
	}

	ret = reg_fn(adap, addr, mh->priv_cfg);
	__symbol_put("mxl101SF_device_register");
	if (ret != 0) {
		pr_err("Error in mxl101SF_device_register!\n");
		put_device(&adap->dev);
		kfree(mh);
		return ERR_PTR(-ENODEV);
	}

	attach_fn = __symbol_get("mxl101SF_fe_ofdm_attach");
	if (!attach_fn) {
		request_module("mxl101");
		attach_fn = __symbol_get("mxl101SF_fe_ofdm_attach");
	}
	if (!attach_fn) {
		pr_err("DVB: Unable to find symbol mxl101SF_fe_ofdm_attach()\n");
		put_device(&adap->dev);
		kfree(mh);
		return ERR_PTR(-ENODEV);
	}

	mh->base.fe = attach_fn(&mh->priv_cfg[12], adap, addr, splitter_gpio);
	__symbol_put("mxl101SF_fe_ofdm_attach");

	if (!mh->base.fe) {
		pr_err("Error in mxl101SF_fe_ofdm_attach!\n");
		put_device(&adap->dev);
		kfree(mh);
		return ERR_PTR(-ENODEV);
	}

	return &mh->base;
}

struct tb100_shared_handle {
	struct tb100_fe_handle base;
	struct tb100_shared_ctx *ctx;
};

extern struct list_head a8297_tctrl_list;
extern bool a8297_node_is_ready(struct device_node *np);

static void tb100_detach_mxl5xx(struct tb100_fe_handle *h)
{
	struct tb100_shared_handle *sh = container_of(h, struct tb100_shared_handle, base);
	struct tb100_shared_ctx *ctx = sh->ctx;
	void (*unreg_fn)(struct hydra_dev_cfg *);

	if (ctx) {
		mutex_lock(&tb100_fe_lock);
		put_device(&ctx->adap->dev);
		ctx->refcount--;
		if (ctx->refcount <= 0) {
			unreg_fn = __symbol_get("hydra_device_unregister");
			if (unreg_fn) {
				unreg_fn(&ctx->cfg);
				__symbol_put("hydra_device_unregister");
			}
			list_del(&ctx->list);
			kfree(ctx);
		}
		mutex_unlock(&tb100_fe_lock);
	}
	kfree(sh);
}

static struct tb100_fe_handle *tb100_attach_hydra(struct device_node *np, int chip_type)
{
	struct tb100_shared_ctx *ctx = NULL, *iter;
	struct tb100_shared_handle *sh;
	struct i2c_adapter *adap;
	struct device_node *lnb_np;
	u8 addr;
	u32 demod_idx = 0, ts_clk_phase = 0;
	int (*reg_fn)(struct i2c_adapter *, u8, struct hydra_dev_cfg *);
	struct dvb_frontend *(*attach_fn)(void *, u8, u32, int, void *);
	void *lnb_head = NULL;
	int ret;

	if (of_property_read_u32(np, "demod-index", &demod_idx) != 0)
		return ERR_PTR(-EINVAL);

	of_property_read_u32(np, "ts-clk-phase", &ts_clk_phase);

	lnb_np = of_parse_phandle(np, "lnb_supply0", 0);
	if (lnb_np) {
		bool ready = a8297_node_is_ready(lnb_np);

		of_node_put(lnb_np);
		if (!ready)
			return ERR_PTR(-EPROBE_DEFER);
	}

	ret = tb100_fe_parse_i2c(np, &adap, &addr);
	if (ret < 0)
		return ERR_PTR(ret);

	sh = kzalloc(sizeof(*sh), GFP_KERNEL);
	if (!sh) {
		put_device(&adap->dev);
		return ERR_PTR(-ENOMEM);
	}
	sh->base.detach = tb100_detach_mxl5xx;

	mutex_lock(&tb100_fe_lock);
	list_for_each_entry(iter, &hydra_dev_list, list) {
		if (iter->adap == adap && iter->addr == addr) {
			ctx = iter;
			break;
		}
	}

	if (!ctx) {
		ctx = kzalloc(sizeof(*ctx), GFP_KERNEL);
		if (!ctx) {
			mutex_unlock(&tb100_fe_lock);
			put_device(&adap->dev);
			kfree(sh);
			return ERR_PTR(-ENOMEM);
		}
		ctx->adap = adap;
		ctx->addr = addr;
		ctx->cfg.chip_type = chip_type;
		ctx->cfg.max_demods = (chip_type == 1) ? 8 : 4;

		reg_fn = __symbol_get("hydra_device_register");
		if (!reg_fn) {
			mutex_unlock(&tb100_fe_lock);
			request_module("mxl584");
			mutex_lock(&tb100_fe_lock);
			reg_fn = __symbol_get("hydra_device_register");
		}
		if (!reg_fn) {
			pr_err("DVB: Unable to find symbol hydra_device_register()\n");
			kfree(ctx);
			mutex_unlock(&tb100_fe_lock);
			put_device(&adap->dev);
			kfree(sh);
			return ERR_PTR(-ENODEV);
		}

		ret = reg_fn(adap, addr, &ctx->cfg);
		__symbol_put("hydra_device_register");
		if (ret != 0) {
			pr_err("Error in hydra_device_register!\n");
			kfree(ctx);
			mutex_unlock(&tb100_fe_lock);
			put_device(&adap->dev);
			kfree(sh);
			return ERR_PTR(-ENODEV);
		}
		list_add(&ctx->list, &hydra_dev_list);
	}

	if (!list_empty(&a8297_tctrl_list))
		lnb_head = (void *)((u8 *)&a8297_tctrl_list - 0x80);

	attach_fn = __symbol_get("hydra_fe_sat_attach");
	if (!attach_fn) {
		mutex_unlock(&tb100_fe_lock);
		request_module("mxl584");
		mutex_lock(&tb100_fe_lock);
		attach_fn = __symbol_get("hydra_fe_sat_attach");
	}
	if (!attach_fn) {
		pr_err("DVB: Unable to find symbol hydra_fe_sat_attach()\n");
		mutex_unlock(&tb100_fe_lock);
		put_device(&adap->dev);
		kfree(sh);
		return ERR_PTR(-ENODEV);
	}

	sh->base.fe = attach_fn((void *)((u8 *)&ctx->cfg + 0x0c),
				(u8)ctx->cfg.dev_id,
				demod_idx, (int)ts_clk_phase, lnb_head);
	__symbol_put("hydra_fe_sat_attach");

	if (!sh->base.fe) {
		pr_err("Error in mxl attach!\n");
		mutex_unlock(&tb100_fe_lock);
		put_device(&adap->dev);
		kfree(sh);
		return ERR_PTR(-ENODEV);
	}

	ctx->refcount++;
	sh->ctx = ctx;
	mutex_unlock(&tb100_fe_lock);
	return &sh->base;
}

static struct tb100_fe_handle *tb100_attach_mxl584(struct tb100_fe_handle *prev,
						   struct device_node *np, void *arg)
{
	return prev ? ERR_PTR(-EINVAL) : tb100_attach_hydra(np, 1);
}

static struct tb100_fe_handle *tb100_attach_mxl544(struct tb100_fe_handle *prev,
						   struct device_node *np, void *arg)
{
	return prev ? ERR_PTR(-EINVAL) : tb100_attach_hydra(np, 3);
}

static void tb100_detach_mxl25x(struct tb100_fe_handle *h)
{
	struct tb100_shared_handle *sh = container_of(h, struct tb100_shared_handle, base);
	struct tb100_shared_ctx *ctx = sh->ctx;

	if (ctx) {
		mutex_lock(&tb100_fe_lock);
		put_device(&ctx->adap->dev);
		ctx->refcount--;
		if (ctx->refcount <= 0) {
			list_del(&ctx->list);
			kfree(ctx);
		}
		mutex_unlock(&tb100_fe_lock);
	}
	kfree(sh);
}

static struct tb100_fe_handle *tb100_attach_mxl25x_common(struct device_node *np, int chip_type)
{
	struct tb100_shared_ctx *ctx = NULL, *iter;
	struct tb100_shared_handle *sh;
	struct i2c_adapter *adap;
	u8 addr;
	u32 demod_idx = 0;
	int (*reg_fn)(struct i2c_adapter *, u8, struct hydra_dev_cfg *);
	struct dvb_frontend *(*attach_fn)(void *, u8, u32);
	int ret;

	if (of_property_read_u32(np, "demod-index", &demod_idx) != 0)
		return ERR_PTR(-EINVAL);

	ret = tb100_fe_parse_i2c(np, &adap, &addr);
	if (ret < 0)
		return ERR_PTR(ret);

	sh = kzalloc(sizeof(*sh), GFP_KERNEL);
	if (!sh) {
		put_device(&adap->dev);
		return ERR_PTR(-ENOMEM);
	}
	sh->base.detach = tb100_detach_mxl25x;

	mutex_lock(&tb100_fe_lock);
	list_for_each_entry(iter, &mxl25x_dev_list, list) {
		if (iter->adap == adap && iter->addr == addr) {
			ctx = iter;
			break;
		}
	}

	if (!ctx) {
		ctx = kzalloc(sizeof(*ctx), GFP_KERNEL);
		if (!ctx) {
			mutex_unlock(&tb100_fe_lock);
			put_device(&adap->dev);
			kfree(sh);
			return ERR_PTR(-ENOMEM);
		}
		ctx->adap = adap;
		ctx->addr = addr;
		ctx->cfg.chip_type = chip_type;

		reg_fn = __symbol_get("mxl258_device_register");
		if (!reg_fn) {
			mutex_unlock(&tb100_fe_lock);
			request_module("mxl258");
			mutex_lock(&tb100_fe_lock);
			reg_fn = __symbol_get("mxl258_device_register");
		}
		if (!reg_fn) {
			pr_err("DVB: Unable to find symbol mxl258_device_register()\n");
			kfree(ctx);
			mutex_unlock(&tb100_fe_lock);
			put_device(&adap->dev);
			kfree(sh);
			return ERR_PTR(-ENODEV);
		}

		ret = reg_fn(adap, addr, &ctx->cfg);
		__symbol_put("mxl258_device_register");
		if (ret != 0) {
			pr_err("Error in mxl258_device_register!\n");
			kfree(ctx);
			mutex_unlock(&tb100_fe_lock);
			put_device(&adap->dev);
			kfree(sh);
			return ERR_PTR(-ENODEV);
		}
		list_add(&ctx->list, &mxl25x_dev_list);
	}

	attach_fn = __symbol_get("mxl25x_fe_qam_attach");
	if (!attach_fn) {
		mutex_unlock(&tb100_fe_lock);
		request_module("mxl258");
		mutex_lock(&tb100_fe_lock);
		attach_fn = __symbol_get("mxl25x_fe_qam_attach");
	}
	if (!attach_fn) {
		pr_err("DVB: Unable to find symbol mxl25x_fe_qam_attach()\n");
		mutex_unlock(&tb100_fe_lock);
		put_device(&adap->dev);
		kfree(sh);
		return ERR_PTR(-ENODEV);
	}

	sh->base.fe = attach_fn((void *)((u8 *)&ctx->cfg + 0x14),
				(u8)ctx->cfg.dev_id, demod_idx);
	__symbol_put("mxl25x_fe_qam_attach");

	if (!sh->base.fe) {
		pr_err("Error in mxl258 attach!\n");
		mutex_unlock(&tb100_fe_lock);
		put_device(&adap->dev);
		kfree(sh);
		return ERR_PTR(-ENODEV);
	}

	ctx->refcount++;
	sh->ctx = ctx;
	mutex_unlock(&tb100_fe_lock);
	return &sh->base;
}

static struct tb100_fe_handle *tb100_attach_mxl258(struct tb100_fe_handle *prev,
						   struct device_node *np, void *arg)
{
	return prev ? ERR_PTR(-EINVAL) : tb100_attach_mxl25x_common(np, 2);
}

static struct tb100_fe_handle *tb100_attach_mxl254(struct tb100_fe_handle *prev,
						   struct device_node *np, void *arg)
{
	return prev ? ERR_PTR(-EINVAL) : tb100_attach_mxl25x_common(np, 4);
}

/* --- Frontend Match-Tabelle (12 Einträge wie im Original .rodata) --- */

struct tb100_fe_match {
	const char *compatible;
	struct tb100_fe_handle *(*attach)(struct tb100_fe_handle *prev,
					  struct device_node *np, void *arg);
};

static const struct tb100_fe_match tb100_fe_table[] = {
	{ "abilis-st,stv0900",  tb100_attach_stv090x },
	{ "abilis-st,stv0903",  tb100_attach_stv090x },
	{ "abilis-st,stv6120",  tb100_attach_stv6120 },
	{ "abilis-st,lnbp24",   tb100_attach_lnbp24 },
	{ "abilis-mxl,mxl584",  tb100_attach_mxl584 },
	{ "abilis-mxl,mxl544",  tb100_attach_mxl544 },
	{ "abilis-mxl,mxl101",  tb100_attach_mxl101 },
	{ "abilis-mxl,mxl254",  tb100_attach_mxl254 },
	{ "abilis-mxl,mxl258",  tb100_attach_mxl258 },
	{ "abilis,dummy-ofdm",  tb100_attach_dummy_fe },
	{ "abilis,dummy-qpsk",  tb100_attach_dummy_fe },
	{ "abilis,dummy-qam",   tb100_attach_dummy_fe },
};

struct tb100_fe_handle *tb100_attach_fe(struct tb100_fe_handle *prev,
					struct device_node *np, void *arg)
{
	struct tb100_gpio_desc rst_gpio, en_gpio;
	int i;

	for (i = 0; i < ARRAY_SIZE(tb100_fe_table); i++) {
		if (of_device_is_compatible(np, tb100_fe_table[i].compatible)) {
			if (parse_gpio("enable", np, arg, &en_gpio) == 0)
				tb100_gpio_set(&en_gpio, 1);

			if (parse_gpio("reset", np, arg, &rst_gpio) == 0) {
				tb100_gpio_set(&rst_gpio, 1);
				msleep(rst_gpio.delay_ms);
				tb100_gpio_set(&rst_gpio, 0);
				msleep(rst_gpio.postdelay_ms);
			}
			return tb100_fe_table[i].attach(prev, np, arg);
		}
	}
	return ERR_PTR(-ENODEV);
}
EXPORT_SYMBOL(tb100_attach_fe);

struct tb100_fe_handle *tb100_attach_fe_children(struct tb100_fe_handle *prev,
						 struct device_node *parent, void *arg)
{
	struct device_node *child = NULL;
	struct tb100_fe_handle *res = prev;

	while ((child = of_get_next_available_child(parent, child)) != NULL) {
		res = tb100_attach_fe(res, child, arg);
		if (IS_ERR_OR_NULL(res)) {
			pr_err("Could not initialise front end node %s: %ld\n",
			       child->name ? child->name : "<no-node>",
			       PTR_ERR(res));
			tb100_detach_fe_and_children(prev);
			of_node_put(child);
			return res;
		}
		prev = res;
	}
	return res;
}
EXPORT_SYMBOL(tb100_attach_fe_children);

void tb100_detach_fe_and_children(struct tb100_fe_handle *h)
{
	struct tb100_fe_handle *next;

	while (!IS_ERR_OR_NULL(h)) {
		next = h->child;
		if (h->detach)
			h->detach(h);
		h = next;
	}
}
EXPORT_SYMBOL(tb100_detach_fe_and_children);

struct a8297_tctrl {
	u32 index;                 /* +0x00: tctrl1-index / tctrl2-index (0..3) */
	u32 channel;               /* +0x04: 0 = Ausgang 1 (tctrl1), 1 = Ausgang 2 (tctrl2) */
	struct i2c_client *client; /* +0x08: I2C-Client (0x08 oder 0x09) */
	void *parent;              /* +0x0c: Zeiger auf struct a8297_dev */
};

struct a8297_dev {
	struct i2c_client *client;        /* +0x00 */
	u32 lnb_index;                    /* +0x04 */
	struct mutex lock;                /* +0x08 (12 Bytes auf ARC ohne DEBUG_MUTEXES) */
	int irq_enabled;                  /* +0x14 */
	struct tb100_gpio_desc rst_gpio;  /* +0x18 (16 Bytes) */
	struct tb100_gpio_desc en_gpio;   /* +0x28 (16 Bytes) */
	int irq_gpio;                     /* +0x38 */
	struct work_struct fault_work;    /* +0x3c (20 Bytes) */
	u32 work_pad;                     /* +0x4c -> füllt auf +0x50 auf */
	int fault_pending;                /* +0x50 */
	u8 reg_ctrl_shadow;               /* +0x54 */
	u8 has_rst;                       /* +0x55 */
	u8 has_en;                        /* +0x56 */
	u8 pad57;                         /* +0x57 */
	struct a8297_tctrl tctrl1;        /* +0x58 (16 Bytes) */
	struct a8297_tctrl tctrl2;        /* +0x68 (16 Bytes) */
	u32 voltage_boost;                /* +0x78 */
	struct dentry *debugfs_dir;       /* +0x7c */
	struct list_head list;            /* +0x80 */
};

LIST_HEAD(a8297_tctrl_list);
EXPORT_SYMBOL(a8297_tctrl_list);

static struct dentry *a8297_debugfs_root;

static void a8297_fault_worker(struct work_struct *work)
{
	struct a8297_dev *dev = container_of(work, struct a8297_dev, fault_work);
	int status;

	dev->fault_pending = 1;
	mutex_lock(&dev->lock);
	status = i2c_smbus_read_byte_data(dev->client, 0x00);
	if (status >= 0) {
		dev_warn(&dev->client->dev,
			 "Allegro A8297 (index %u) fault/status IRQ: 0x%02x\n",
			 dev->lnb_index, status);
	}
	mutex_unlock(&dev->lock);
	msleep(100);
	dev->fault_pending = 0;
}

static int a8297_show_status(struct seq_file *s, void *unused)
{
	struct a8297_dev *dev = s->private;
	int st = i2c_smbus_read_byte_data(dev->client, 0x00);

	seq_printf(s, "a8297 lnb-index=%u addr=0x%02x tctrl1=%u tctrl2=%u shadow=0x%02x reg0=0x%02x\n",
		   dev->lnb_index, dev->client->addr,
		   dev->tctrl1.index, dev->tctrl2.index,
		   dev->reg_ctrl_shadow, st < 0 ? 0 : st);
	return 0;
}

static int a8297_debugfs_open(struct inode *inode, struct file *file)
{
	return single_open(file, a8297_show_status, inode->i_private);
}

static const struct file_operations a8297_debugfs_fops = {
	.open    = a8297_debugfs_open,
	.read    = seq_read,
	.llseek  = seq_lseek,
	.release = single_release,
};

static int a8297_i2c_probe(struct i2c_client *client,
			   const struct i2c_device_id *id)
{
	struct device_node *np = client->dev.of_node;
	struct a8297_dev *dev;
	char dbg_name[32];
	int irq_gpio;

	if (!np) {
		dev_err(&client->dev, "No device tree\n");
		return -EINVAL;
	}

	if (!i2c_check_functionality(client->adapter, I2C_FUNC_I2C)) {
		dev_err(&client->dev, "Need I2C_FUNC_I2C\n");
		return -ENODEV;
	}

	dev = devm_kzalloc(&client->dev, sizeof(*dev), GFP_KERNEL);
	if (!dev)
		return -ENOMEM;

	dev->client = client;
        dev->voltage_boost = 0; 
	mutex_init(&dev->lock);
	INIT_WORK(&dev->fault_work, a8297_fault_worker);
	i2c_set_clientdata(client, dev);

	of_property_read_u32(np, "lnb-index", &dev->lnb_index);
	of_property_read_u32(np, "tctrl1-index", &dev->tctrl1.index);
	of_property_read_u32(np, "tctrl2-index", &dev->tctrl2.index);

	dev->tctrl1.channel = 0;
	dev->tctrl1.client  = client;
	dev->tctrl1.parent  = dev;

	dev->tctrl2.channel = 1;
	dev->tctrl2.client  = client;
	dev->tctrl2.parent  = dev;

	if (parse_gpio("reset", np, &client->dev, &dev->rst_gpio) == 0) {
		dev->has_rst = 1;
		tb100_gpio_set(&dev->rst_gpio, 1);
		msleep(dev->rst_gpio.delay_ms);
		tb100_gpio_set(&dev->rst_gpio, 0);
		msleep(dev->rst_gpio.postdelay_ms);
	}

	if (parse_gpio("enable", np, &client->dev, &dev->en_gpio) == 0) {
		dev->has_en = 1;
		tb100_gpio_set(&dev->en_gpio, 1);
		msleep(dev->en_gpio.delay_ms);
		msleep(dev->en_gpio.postdelay_ms);
	}

	irq_gpio = of_get_named_gpio(np, "interrupt-gpio", 0);
	if (irq_gpio >= 0 &&
	    devm_gpio_request_one(&client->dev, irq_gpio, GPIOF_IN, "a8297-irq") == 0) {
		int irq = gpio_to_irq(irq_gpio);

		dev->irq_gpio = irq_gpio;
		if (irq >= 0) {
			irq_handler_t isr_fn = __symbol_get("a8297_isr");

			if (!isr_fn) {
				request_module("mxl584");
				isr_fn = __symbol_get("a8297_isr");
			}
			if (isr_fn) {
				if (devm_request_irq(&client->dev, irq, isr_fn,
						     IRQF_TRIGGER_RISING | IRQF_TRIGGER_FALLING,
						     "a8297", dev) == 0) {
					dev->irq_enabled = 1;
				} else {
					dev_err(&client->dev, "Request a8297 IRQ failed\n");
				}
				__symbol_put("a8297_isr");
			}
		}
	}

	mutex_lock(&tb100_fe_lock);
	list_add_tail(&dev->list, &a8297_tctrl_list);
	mutex_unlock(&tb100_fe_lock);

	if (!IS_ERR_OR_NULL(a8297_debugfs_root)) {
		snprintf(dbg_name, sizeof(dbg_name), "a8297@%d", dev->lnb_index);
		dev->debugfs_dir = debugfs_create_file(dbg_name, 0444, a8297_debugfs_root,
						       dev, &a8297_debugfs_fops);
	}

	pr_info("Probed %s on I2C%d @ %d, enable gpio %d, reset gpio %d\n",
		client->name, i2c_adapter_id(client->adapter), client->addr,
		dev->has_en ? dev->en_gpio.gpio : -1,
		dev->has_rst ? dev->rst_gpio.gpio : -1);

	return 0;
}

static int a8297_i2c_remove(struct i2c_client *client)
{
	struct a8297_dev *dev = i2c_get_clientdata(client);

	dev->irq_enabled = 0;
	cancel_work_sync(&dev->fault_work);

	mutex_lock(&tb100_fe_lock);
	list_del(&dev->list);
	mutex_unlock(&tb100_fe_lock);

	if (!IS_ERR_OR_NULL(dev->debugfs_dir))
		debugfs_remove(dev->debugfs_dir);

	if (dev->has_en)
		tb100_gpio_set(&dev->en_gpio, 0);

	pr_info("Removed A8297 module\n");
	return 0;
}

bool a8297_node_is_ready(struct device_node *np)
{
	struct a8297_dev *iter;
	bool found = false;

	mutex_lock(&tb100_fe_lock);
	list_for_each_entry(iter, &a8297_tctrl_list, list) {
		if (iter->client && iter->client->dev.of_node == np) {
			found = true;
			break;
		}
	}
	mutex_unlock(&tb100_fe_lock);
	return found;
}
EXPORT_SYMBOL(a8297_node_is_ready);

static const struct i2c_device_id a8297_id_table[] = {
	{ "a8297", 0 },
	{ }
};
MODULE_DEVICE_TABLE(i2c, a8297_id_table);

static const struct of_device_id a8297_of_match[] = {
	{ .compatible = "abilis-allegro,a8297" },
	{ }
};
MODULE_DEVICE_TABLE(of, a8297_of_match);

static struct i2c_driver a8297_driver = {
	.driver = {
		.name           = "a8297",
		.owner          = THIS_MODULE,
		.of_match_table = of_match_ptr(a8297_of_match),
	},
	.probe    = a8297_i2c_probe,
	.remove   = a8297_i2c_remove,
	.id_table = a8297_id_table,
};

static int __init a8297_init(void)
{
	BUILD_BUG_ON(offsetof(struct a8297_dev, lock) != 0x08);
	BUILD_BUG_ON(offsetof(struct a8297_dev, irq_enabled) != 0x14);
	BUILD_BUG_ON(offsetof(struct a8297_dev, irq_gpio) != 0x38);
	BUILD_BUG_ON(offsetof(struct a8297_dev, fault_work) != 0x3c);
	BUILD_BUG_ON(offsetof(struct a8297_dev, fault_pending) != 0x50);
	BUILD_BUG_ON(offsetof(struct a8297_dev, reg_ctrl_shadow) != 0x54);
	BUILD_BUG_ON(offsetof(struct a8297_dev, tctrl1) != 0x58);
	BUILD_BUG_ON(offsetof(struct a8297_dev, tctrl2) != 0x68);
	BUILD_BUG_ON(offsetof(struct a8297_dev, voltage_boost) != 0x78);
	BUILD_BUG_ON(offsetof(struct a8297_dev, debugfs_dir) != 0x7c);
	BUILD_BUG_ON(offsetof(struct a8297_dev, list) != 0x80);
        BUILD_BUG_ON(sizeof(struct stv6120_config) != 0x30);
        BUILD_BUG_ON(sizeof(struct tb100_stv6120_handle) != 0x40);
        BUILD_BUG_ON(offsetof(struct tb100_stv6120_handle, cfg.addr) != 0x0c);
        BUILD_BUG_ON(offsetof(struct tb100_stv6120_handle, cfg.name) != 0x10);
        BUILD_BUG_ON(offsetof(struct tb100_stv6120_handle, cfg.xtal) != 0x30);
        BUILD_BUG_ON(offsetof(struct tb100_stv6120_handle, cfg.tuner_input) != 0x34);
        BUILD_BUG_ON(offsetof(struct tb100_stv6120_handle, cfg.Rdiv) != 0x38);
        BUILD_BUG_ON(offsetof(struct tb100_stv6120_handle, adap) != 0x3c);

	a8297_debugfs_root = debugfs_create_dir("a8297", NULL);
	if (IS_ERR(a8297_debugfs_root))
		a8297_debugfs_root = NULL;

	return i2c_add_driver(&a8297_driver);
}

static void __exit a8297_exit(void)
{
	i2c_del_driver(&a8297_driver);
	if (a8297_debugfs_root)
		debugfs_remove(a8297_debugfs_root);
}

module_init(a8297_init);
module_exit(a8297_exit);

MODULE_DESCRIPTION("Abilis TB10x DVB Frontend Wrapper (create_fe) & Allegro A8297 Driver");
MODULE_AUTHOR("Abilis Systems");
MODULE_LICENSE("GPL");

