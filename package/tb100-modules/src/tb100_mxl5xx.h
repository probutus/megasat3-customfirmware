#ifndef _TB100_MXL5XX_H_
#define _TB100_MXL5XX_H_

#include <linux/types.h>
#include <linux/i2c.h>
#include "dvb_frontend.h"

struct mxl5xx_cfg {
	u8   adr;
	u8   type;
	u32  cap;
	u32  clk;
	u32  ts_clk;
	u32  ts_clk_phase;

	u8  *fw;
	u32  fw_len;

	int (*fw_read)(void *priv, u8 *buf, u32 len);
	void *fw_priv;
};

struct dvb_frontend *mxl5xx_attach(struct i2c_adapter *i2c,
				   struct mxl5xx_cfg *cfg,
				   u32 demod, u32 tuner);

int mxl5xx_set_tuner(struct dvb_frontend *fe, u32 tuner);
int mxl5xx_enable_tuner_hw(struct dvb_frontend *fe, u32 tuner, u32 enable);
int mxl5xx_diseqc_cmd(struct dvb_frontend *fe, u32 tuner,
		      struct dvb_diseqc_master_cmd *cmd);
int mxl5xx_diseqc_burst(struct dvb_frontend *fe, u32 tuner,
			fe_sec_mini_cmd_t burst);
int mxl5xx_config_diseqc_hw(struct dvb_frontend *fe, u32 tuner, u32 op_mode);
int mxl5xx_set_tone_hw(struct dvb_frontend *fe, u32 tuner,
		       fe_sec_tone_mode_t tone);
int mxl5xx_get_chipversion(struct i2c_adapter *i2c, u8 adr, u32 *chipver);

#endif

