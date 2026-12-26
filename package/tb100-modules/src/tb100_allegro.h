#ifndef _TB100_ALLEGRO_H_
#define _TB100_ALLEGRO_H_

#include <linux/types.h>
#include <linux/i2c.h>
#include "dvb_frontend.h"

struct tb100_gpio_desc {
        int gpio;
        int active_low;
        u32 delay_ms;
        u32 postdelay_ms;
};

struct a8297_tctrl {
        u32 index;
        u32 channel;
        struct i2c_client *client;
        void *parent;
};

struct a8297_dev {
	struct i2c_client *client;
	u32 lnb_index;
	struct mutex lock;
	int irq_enabled;
	struct tb100_gpio_desc rst_gpio;
	struct tb100_gpio_desc en_gpio;
	int irq_gpio;
	struct work_struct fault_work;
	u32 awake_done;
	int fault_pending;
	u8 reg_ctrl_shadow;
	u8 has_rst;
	u8 has_en;
	u8 reg_tone_shadow;
	struct a8297_tctrl tctrl1;
	struct a8297_tctrl tctrl2;
	u32 voltage_boost;
	struct dentry *debugfs_dir;
	struct list_head list;
};


#endif

