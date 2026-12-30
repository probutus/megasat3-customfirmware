/*
 * Driver for the Maxlinear MX58x family of tuners/demods
 * Adapted for Abilis TB100 (Linux 3.10.56 ARC700)
 */

#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/moduleparam.h>
#include <linux/init.h>
#include <linux/delay.h>
#include <linux/firmware.h>
#include <linux/i2c.h>
#include <linux/version.h>
#include <linux/mutex.h>
#include <linux/vmalloc.h>
#include <asm/div64.h>
#include <asm/unaligned.h>
#include "dvb_frontend.h"
#include "tb100_mxl5xx.h"
#include "mxl5xx_regs.h"
#include "mxl5xx_defs.h"

#define BYTE0(v) ((v >>  0) & 0xff)
#define BYTE1(v) ((v >>  8) & 0xff)
#define BYTE2(v) ((v >> 16) & 0xff)
#define BYTE3(v) ((v >> 24) & 0xff)

static LIST_HEAD(mxllist);

struct mxl_base {
	struct list_head mxllist;
	struct list_head mxls;

	u8 adr;
	struct i2c_adapter *i2c;

	u32 count;
	u32 type;
	u32 sku_type;
	u32 chipversion;
	u32 clock;
	u32 fwversion;

	u8 *ts_map;
	u8 can_clkout;
	u8 chan_bond;
	u8 demod_num;
	u8 tuner_num;
	u8 diseqc_init_done[4];

	unsigned long next_tune;

	struct mutex i2c_lock;
	struct mutex status_lock;
	struct mutex tune_lock;

	u8 buf[MXL_HYDRA_OEM_MAX_CMD_BUFF_LEN];
	u32 cmd_size;
	u8 cmd_data[MAX_CMD_DATA];
};

struct mxl {
	struct list_head mxl;

	struct mxl_base *base;
	struct dvb_frontend fe;
	u32 demod;
	u32 tuner;
	u32 tuner_in_use;

	unsigned long tune_time;
};

static void flip_data_in_dword(u32 size, u8 *d)
{
	u32 i;
	u8 t;

	for (i = 0; i < size; i += 4) {
		t = d[i + 3]; d[i + 3] = d[i]; d[i] = t;
		t = d[i + 2]; d[i + 2] = d[i + 1]; d[i + 1] = t;
	}
}

static void convert_endian(u8 flag, u32 size, u8 *d)
{
	u32 i;

	if (!flag)
		return;
	for (i = 0; i < (size & ~3); i += 4) {
		d[i + 0] ^= d[i + 3];
		d[i + 3] ^= d[i + 0];
		d[i + 0] ^= d[i + 3];

		d[i + 1] ^= d[i + 2];
		d[i + 2] ^= d[i + 1];
		d[i + 1] ^= d[i + 2];
	}

	switch (size & 3) {
	case 0:
	case 1:
		break;
	case 2:
		d[i + 0] ^= d[i + 1];
		d[i + 1] ^= d[i + 0];
		d[i + 0] ^= d[i + 1];
		break;
	case 3:
		d[i + 0] ^= d[i + 2];
		d[i + 2] ^= d[i + 0];
		d[i + 0] ^= d[i + 2];
		break;
	}
}

static int i2c_write(struct i2c_adapter *adap, u8 adr, u8 *data, u32 len)
{
	struct i2c_msg msg = {
		.addr = adr,
		.flags = 0,
		.buf = data,
		.len = len,
	};

	return (i2c_transfer(adap, &msg, 1) == 1) ? 0 : -EIO;
}

static int i2c_read(struct i2c_adapter *adap, u8 adr, u8 *data, u32 len)
{
	struct i2c_msg msg = {
		.addr = adr,
		.flags = I2C_M_RD,
		.buf = data,
		.len = len,
	};

	return (i2c_transfer(adap, &msg, 1) == 1) ? 0 : -EIO;
}

static int i2cread(struct mxl *state, u8 *data, int len)
{
	return i2c_read(state->base->i2c, state->base->adr, data, len);
}

static int i2cwrite(struct mxl *state, u8 *data, int len)
{
	return i2c_write(state->base->i2c, state->base->adr, data, len);
}

static int read_register_unlocked(struct mxl *state, u32 reg, u32 *val)
{
	int stat;
	u8 data[MXL_HYDRA_REG_SIZE_IN_BYTES + MXL_HYDRA_I2C_HDR_SIZE] = {
		MXL_HYDRA_PLID_REG_READ, 0x04,
		GET_BYTE(reg, 0), GET_BYTE(reg, 1),
		GET_BYTE(reg, 2), GET_BYTE(reg, 3),
	};

	stat = i2cwrite(state, data,
			MXL_HYDRA_REG_SIZE_IN_BYTES + MXL_HYDRA_I2C_HDR_SIZE);
	if (stat)
		pr_err("mxl5xx: i2c read error 1\n");
	if (!stat)
		stat = i2cread(state, (u8 *)val, MXL_HYDRA_REG_SIZE_IN_BYTES);
	le32_to_cpus(val);
	if (stat)
		pr_err("mxl5xx: i2c read error 2\n");
	return stat;
}

#define DMA_I2C_INTERRUPT_ADDR 0x8000011C
#define DMA_INTR_PROT_WR_CMP   0x08

static int send_command(struct mxl *state, u32 size, u8 *buf)
{
	int stat;
	u32 val, count = 10;

	mutex_lock(&state->base->i2c_lock);
	if (state->base->fwversion > 0x02010109) {
		read_register_unlocked(state, DMA_I2C_INTERRUPT_ADDR, &val);
		if (DMA_INTR_PROT_WR_CMP & val)
			pr_info("mxl5xx: send_command busy\n");
		while ((DMA_INTR_PROT_WR_CMP & val) && --count) {
			mutex_unlock(&state->base->i2c_lock);
			usleep_range(1000, 2000);
			mutex_lock(&state->base->i2c_lock);
			read_register_unlocked(state, DMA_I2C_INTERRUPT_ADDR, &val);
		}
		if (!count) {
			mutex_unlock(&state->base->i2c_lock);
			pr_info("mxl5xx: send_command timeout\n");
			return -EBUSY;
		}
	}
	stat = i2cwrite(state, buf, size);
	mutex_unlock(&state->base->i2c_lock);
	return stat;
}

static int write_register(struct mxl *state, u32 reg, u32 val)
{
	int stat;
	u8 data[MXL_HYDRA_REG_WRITE_LEN] = {
		MXL_HYDRA_PLID_REG_WRITE, 0x08,
		BYTE0(reg), BYTE1(reg), BYTE2(reg), BYTE3(reg),
		BYTE0(val), BYTE1(val), BYTE2(val), BYTE3(val),
	};

	mutex_lock(&state->base->i2c_lock);
	stat = i2cwrite(state, data, sizeof(data));
	mutex_unlock(&state->base->i2c_lock);
	if (stat)
		pr_err("mxl5xx: i2c write error\n");
	return stat;
}

static int write_firmware_block(struct mxl *state,
				u32 reg, u32 size, u8 *regDataPtr)
{
	int stat;
	u8 *buf = state->base->buf;

	mutex_lock(&state->base->i2c_lock);
	buf[0] = MXL_HYDRA_PLID_REG_WRITE;
	buf[1] = size + 4;
	buf[2] = GET_BYTE(reg, 0);
	buf[3] = GET_BYTE(reg, 1);
	buf[4] = GET_BYTE(reg, 2);
	buf[5] = GET_BYTE(reg, 3);
	memcpy(&buf[6], regDataPtr, size);
	stat = i2cwrite(state, buf,
			MXL_HYDRA_I2C_HDR_SIZE +
			MXL_HYDRA_REG_SIZE_IN_BYTES + size);
	mutex_unlock(&state->base->i2c_lock);
	if (stat)
		pr_err("mxl5xx: fw block write failed\n");
	return stat;
}

static int read_register(struct mxl *state, u32 reg, u32 *val)
{
	int stat;
	u8 data[MXL_HYDRA_REG_SIZE_IN_BYTES + MXL_HYDRA_I2C_HDR_SIZE] = {
		MXL_HYDRA_PLID_REG_READ, 0x04,
		GET_BYTE(reg, 0), GET_BYTE(reg, 1),
		GET_BYTE(reg, 2), GET_BYTE(reg, 3),
	};

	mutex_lock(&state->base->i2c_lock);
	stat = i2cwrite(state, data,
			MXL_HYDRA_REG_SIZE_IN_BYTES + MXL_HYDRA_I2C_HDR_SIZE);
	if (stat)
		pr_err("mxl5xx: i2c read error 1\n");
	if (!stat)
		stat = i2cread(state, (u8 *)val, MXL_HYDRA_REG_SIZE_IN_BYTES);
	mutex_unlock(&state->base->i2c_lock);
	le32_to_cpus(val);
	if (stat)
		pr_err("mxl5xx: i2c read error 2\n");
	return stat;
}

static int read_by_mnemonic(struct mxl *state,
			    u32 reg, u8 lsbloc, u8 numofbits, u32 *val)
{
	u32 data = 0, mask = 0;
	int stat;

	stat = read_register(state, reg, &data);
	if (stat)
		return stat;
	mask = MXL_GET_REG_MASK_32(lsbloc, numofbits);
	data &= mask;
	data >>= lsbloc;
	*val = data;
	return 0;
}

static int update_by_mnemonic(struct mxl *state,
			      u32 reg, u8 lsbloc, u8 numofbits, u32 val)
{
	u32 data, mask;
	int stat;

	stat = read_register(state, reg, &data);
	if (stat)
		return stat;
	mask = MXL_GET_REG_MASK_32(lsbloc, numofbits);
	data = (data & ~mask) | ((val << lsbloc) & mask);
	stat = write_register(state, reg, data);
	return stat;
}

static int firmware_is_alive(struct mxl *state)
{
	u32 hb0, hb1;

	if (read_register(state, HYDRA_HEAR_BEAT, &hb0))
		return 0;
	msleep(20);
	if (read_register(state, HYDRA_HEAR_BEAT, &hb1))
		return 0;
	if (!hb0 || !hb1 || hb1 == hb0)
		return 0;
	return 1;
}
static int init(struct dvb_frontend *fe)
{
	return 0;
}

static void release(struct dvb_frontend *fe)
{
	struct mxl *state = fe->demodulator_priv;

	list_del(&state->mxl);
	state->base->count--;
	if (state->base->count == 0) {
		list_del(&state->base->mxllist);
		kfree(state->base);
	}
	kfree(state);
}

static int get_algo(struct dvb_frontend *fe)
{
	return DVBFE_ALGO_HW;
}

static int CfgDemodAbortTune(struct mxl *state)
{
	MXL_HYDRA_DEMOD_ABORT_TUNE_T abortTuneCmd;
	u8 cmdSize = sizeof(abortTuneCmd);
	u8 cmdBuff[MXL_HYDRA_OEM_MAX_CMD_BUFF_LEN];

	abortTuneCmd.demodId = state->demod;
	BUILD_HYDRA_CMD(MXL_HYDRA_ABORT_TUNE_CMD, MXL_CMD_WRITE,
			cmdSize, &abortTuneCmd, cmdBuff);
	return send_command(state, cmdSize + MXL_HYDRA_CMD_HEADER_SIZE, &cmdBuff[0]);
}

static int config_dis(struct mxl *state, u32 id)
{
        int ret;
	MXL58x_DSQ_OP_MODE_T diseqcMsg;
	u8 cmdSize = sizeof(diseqcMsg);
	u8 cmdBuff[MXL_HYDRA_OEM_MAX_CMD_BUFF_LEN];

	if (id >= 4)
		return -EINVAL;

	diseqcMsg.diseqcId = id;
	diseqcMsg.centerFreq = MXL_HYDRA_DISEQC_CARRIER_FREQ_22KHZ;
	diseqcMsg.version = MXL_HYDRA_DISEQC_1_X;
	diseqcMsg.opMode = MXL_HYDRA_DISEQC_TONE_MODE;

	BUILD_HYDRA_CMD(MXL_HYDRA_DISEQC_CFG_MSG_CMD,
			MXL_CMD_WRITE, cmdSize, &diseqcMsg, cmdBuff);
	ret = send_command(state, cmdSize + MXL_HYDRA_CMD_HEADER_SIZE, &cmdBuff[0]);
        pr_info("mxl5xx_config_dis: id=%u ret=%d\n", id, ret);
        return ret;
}

static int send_master_cmd(struct dvb_frontend *fe,
			   struct dvb_diseqc_master_cmd *cmd)
{
	return 0;
}

static int set_parameters(struct dvb_frontend *fe)
{
	struct mxl *state = fe->demodulator_priv;
	struct dtv_frontend_properties *p = &fe->dtv_property_cache;
	MXL_HYDRA_DEMOD_PARAM_T demodChanCfg;
	u8 cmdSize = sizeof(demodChanCfg);
	u8 cmdBuff[MXL_HYDRA_OEM_MAX_CMD_BUFF_LEN];
	u32 srange = 10;
	int stat;

        if (p->frequency < 950000 || p->frequency > 2150000) {
            pr_err("mxl5xx: invalid frequency %u kHz (demod=%u)\n", p->frequency, state->demod);
            return -EINVAL;
        }
        if (p->symbol_rate < 1000000 || p->symbol_rate > 45000000) {
            pr_err("mxl5xx: invalid symbol_rate %u (demod=%u)\n", p->symbol_rate, state->demod);
            return -EINVAL;
        }

	memset(&demodChanCfg, 0, sizeof(demodChanCfg));

	switch (p->delivery_system) {
	case SYS_DSS:
		demodChanCfg.standard = MXL_HYDRA_DSS;
		demodChanCfg.rollOff = MXL_HYDRA_ROLLOFF_AUTO;
		break;
	case SYS_DVBS:
		srange = p->symbol_rate / 1000000;
		if (srange > 10)
			srange = 10;
		demodChanCfg.standard = MXL_HYDRA_DVBS;
		demodChanCfg.rollOff = MXL_HYDRA_ROLLOFF_0_35;
		demodChanCfg.modulationScheme = MXL_HYDRA_MOD_QPSK;
		demodChanCfg.pilots = MXL_HYDRA_PILOTS_OFF;
		break;
	case SYS_DVBS2:
		demodChanCfg.standard = MXL_HYDRA_DVBS2;
		demodChanCfg.rollOff = MXL_HYDRA_ROLLOFF_AUTO;
		demodChanCfg.modulationScheme = MXL_HYDRA_MOD_AUTO;
		demodChanCfg.pilots = MXL_HYDRA_PILOTS_AUTO;
		break;
	default:
		return -EINVAL;
	}

	demodChanCfg.tunerIndex = state->tuner;
	demodChanCfg.demodIndex = state->demod;
	demodChanCfg.frequencyInHz = p->frequency * 1000;
	demodChanCfg.symbolRateInHz = p->symbol_rate;
	demodChanCfg.maxCarrierOffsetInMHz = srange;
	demodChanCfg.spectrumInversion = MXL_HYDRA_SPECTRUM_AUTO;
	demodChanCfg.fecCodeRate = MXL_HYDRA_FEC_AUTO;

	mutex_lock(&state->base->tune_lock);
	if (time_after(jiffies + msecs_to_jiffies(200), state->base->next_tune))
		while (time_before(jiffies, state->base->next_tune))
			msleep(10);
	state->base->next_tune = jiffies + msecs_to_jiffies(100);
	state->tuner_in_use = state->tuner;
	BUILD_HYDRA_CMD(MXL_HYDRA_DEMOD_SET_PARAM_CMD, MXL_CMD_WRITE,
			cmdSize, &demodChanCfg, cmdBuff);
	stat = send_command(state, cmdSize + MXL_HYDRA_CMD_HEADER_SIZE, &cmdBuff[0]);
	mutex_unlock(&state->base->tune_lock);

	pr_info("mxl5xx_tune: demod=%d tuner=%d sys=%d freq=%u sr=%u stat=%d\n",
		state->demod, state->tuner, p->delivery_system,
		p->frequency, p->symbol_rate, stat);

	return stat;
}

static int read_status(struct dvb_frontend *fe, fe_status_t *status)
{
	struct mxl *state = fe->demodulator_priv;
	int stat;
	u32 regData = 0;

	mutex_lock(&state->base->status_lock);
	HYDRA_DEMOD_STATUS_LOCK(state, state->demod);
	stat = read_register(state, (HYDRA_DMD_LOCK_STATUS_ADDR_OFFSET +
				     HYDRA_DMD_STATUS_OFFSET(state->demod)),
			     &regData);
	HYDRA_DEMOD_STATUS_UNLOCK(state, state->demod);
	mutex_unlock(&state->base->status_lock);

	*status = (regData == 1) ?
		(FE_HAS_SIGNAL | FE_HAS_CARRIER | FE_HAS_VITERBI |
		 FE_HAS_SYNC | FE_HAS_LOCK) : 0;

        /*pr_info_ratelimited("mxl5xx: demod=%u tuner=%u freq=%u sr=%u lock=%u\n",
			    state->demod, state->tuner,
			    fe->dtv_property_cache.frequency,
			    fe->dtv_property_cache.symbol_rate,
			    regData);*/
	return stat;
}

static int tune(struct dvb_frontend *fe, bool re_tune,
		unsigned int mode_flags,
		unsigned int *delay, fe_status_t *status)
{
	struct mxl *state = fe->demodulator_priv;
	struct dtv_frontend_properties *p = &fe->dtv_property_cache;
	int r = 0;

	*delay = HZ / 2;
	if (re_tune) {
		r = set_parameters(fe);
		if (r)
			return r;
		state->tune_time = jiffies;
		return 0;
	}
	if (*status & FE_HAS_LOCK)
		return 0;

	r = read_status(fe, status);
	if (r)
		return r;

	if (*status & FE_HAS_LOCK)
		return 0;
/* WTF??
	if (p->delivery_system == SYS_DVBS)
		p->delivery_system = SYS_DVBS2;
	else
		p->delivery_system = SYS_DVBS;
	set_parameters(fe);
*/
	return 0;
}

static int enable_tuner(struct mxl *state, u32 tuner, u32 enable)
{
	int stat = 0;
	MxL_HYDRA_TUNER_CMD ctrlTunerCmd;
	u8 cmdSize = sizeof(ctrlTunerCmd);
	u8 cmdBuff[MXL_HYDRA_OEM_MAX_CMD_BUFF_LEN];
	u32 val = 0, count = 20;

	ctrlTunerCmd.tunerId = tuner;
	ctrlTunerCmd.enable = enable;
	BUILD_HYDRA_CMD(MXL_HYDRA_TUNER_ACTIVATE_CMD, MXL_CMD_WRITE,
			cmdSize, &ctrlTunerCmd, cmdBuff);
	stat = send_command(state, cmdSize + MXL_HYDRA_CMD_HEADER_SIZE, &cmdBuff[0]);
	if (stat)
		return stat;

	read_register(state, HYDRA_TUNER_ENABLE_COMPLETE, &val);
	while (--count && (((val >> tuner) & 1) != enable)) {
		msleep(20);
		read_register(state, HYDRA_TUNER_ENABLE_COMPLETE, &val);
	}
	if (!count)
		return -ETIMEDOUT;

	return 0;
}

static int sleep(struct dvb_frontend *fe)
{
	struct mxl *state = fe->demodulator_priv;
	struct mxl *p;

	CfgDemodAbortTune(state);
	if (state->tuner_in_use != 0xffffffff) {
		mutex_lock(&state->base->tune_lock);
		state->tuner_in_use = 0xffffffff;
		list_for_each_entry(p, &state->base->mxls, mxl) {
			if (p->tuner_in_use == state->tuner)
				break;
		}
		/*if (&p->mxl == &state->base->mxls)
			enable_tuner(state, state->tuner, 0);DONE BY stack */
		mutex_unlock(&state->base->tune_lock);
	}
	return 0;
}
static int read_snr(struct dvb_frontend *fe, u16 *snr)
{
	struct mxl *state = fe->demodulator_priv;
	int stat;
	u32 regData = 0;

	mutex_lock(&state->base->status_lock);
	HYDRA_DEMOD_STATUS_LOCK(state, state->demod);
	stat = read_register(state, (HYDRA_DMD_SNR_ADDR_OFFSET +
				     HYDRA_DMD_STATUS_OFFSET(state->demod)),
			     &regData);
	HYDRA_DEMOD_STATUS_UNLOCK(state, state->demod);
	mutex_unlock(&state->base->status_lock);
        u32 raw_snr = regData & 0xFFFF;
        u32 scaled = raw_snr * 400;
        *snr = (u16)(scaled > 65535 ? 65535 : scaled);
	return stat;
}

static int read_ber(struct dvb_frontend *fe, u32 *ber)
{
	*ber = 0;
	return 0;
}

static int read_signal_strength(struct dvb_frontend *fe, u16 *strength)
{
	struct mxl *state = fe->demodulator_priv;
	int stat;
	u32 regData = 0;
        u32 raw_snr, scaled;

	mutex_lock(&state->base->status_lock);
	HYDRA_DEMOD_STATUS_LOCK(state, state->demod);
	stat = read_register(state, (HYDRA_DMD_STATUS_INPUT_POWER_ADDR +
				     HYDRA_DMD_STATUS_OFFSET(state->demod)),
			     &regData);
	HYDRA_DEMOD_STATUS_UNLOCK(state, state->demod);
	mutex_unlock(&state->base->status_lock);
	*strength = (u16)(regData & 0xFFFF);
	return stat;
}

static int read_ucblocks(struct dvb_frontend *fe, u32 *ucblocks)
{
	*ucblocks = 0;
	return 0;
}

static int get_frontend(struct dvb_frontend *fe)
{
	struct dtv_frontend_properties *p = &fe->dtv_property_cache;

	switch (p->delivery_system) {
	case SYS_DSS:
	case SYS_DVBS:
	case SYS_DVBS2:
		break;
	default:
		return -EINVAL;
	}
	return 0;
}

static struct dvb_frontend_ops mxl_ops = {
	.delsys = { SYS_DVBS, SYS_DVBS2, SYS_DSS },
	.info = {
		.name                = "MXL5XX",
		.frequency_min       = 950000,
		.frequency_max       = 2150000,
		.frequency_stepsize  = 0,
		.frequency_tolerance = 0,
		.symbol_rate_min     = 1000000,
		.symbol_rate_max     = 45000000,
		.caps                = FE_CAN_INVERSION_AUTO |
				       FE_CAN_FEC_AUTO |
				       FE_CAN_QPSK |
				       FE_CAN_2G_MODULATION
	},
	.init                   = init,
	.release                = release,
	.get_frontend_algo      = get_algo,
	.tune                   = tune,
	.read_status            = read_status,
	.sleep                  = sleep,
	.read_snr               = read_snr,
	.read_ber               = read_ber,
	.read_signal_strength   = read_signal_strength,
	.read_ucblocks          = read_ucblocks,
	.get_frontend           = get_frontend,
        .set_frontend           = set_parameters,
	.diseqc_send_master_cmd = send_master_cmd,
};

static struct mxl_base *match_base(struct i2c_adapter *i2c, u8 adr)
{
	struct mxl_base *p;

	list_for_each_entry(p, &mxllist, mxllist)
		if (p->i2c == i2c && p->adr == adr)
			return p;
	return NULL;
}

static void cfg_dev_xtal(struct mxl *state, u32 freq, u32 cap, u32 enable)
{
	if (state->base->can_clkout || !enable)
		SET_REG_FIELD_DATA(AFE_REG_D2A_XTAL_EN_CLKOUT_1P8, enable);

	if (freq == 24000000)
		write_register(state, HYDRA_CRYSTAL_SETTING, 0);
	else
		write_register(state, HYDRA_CRYSTAL_SETTING, 1);

	write_register(state, HYDRA_CRYSTAL_CAP, cap);
}

static u32 get_big_endian(u8 numOfBits, const u8 buf[])
{
	u32 retValue = 0;

	switch (numOfBits) {
	case 24:
		retValue = (((u32)buf[0]) << 16) |
			   (((u32)buf[1]) << 8) | buf[2];
		break;
	case 32:
		retValue = (((u32)buf[0]) << 24) |
			   (((u32)buf[1]) << 16) |
			   (((u32)buf[2]) << 8) | buf[3];
		break;
	default:
		break;
	}
	return retValue;
}

static int write_fw_segment(struct mxl *state,
			    u32 MemAddr, u32 totalSize, u8 *dataPtr)
{
	int status;
	u32 dataCount = 0;
	u32 size = 0;
	u32 origSize = 0;
	u8 *wBufPtr = NULL;
	u32 blockSize = ((MXL_HYDRA_OEM_MAX_BLOCK_WRITE_LENGTH -
			   (MXL_HYDRA_I2C_HDR_SIZE + MXL_HYDRA_REG_SIZE_IN_BYTES)) / 4) * 4;
	u8 wMsgBuffer[MXL_HYDRA_OEM_MAX_BLOCK_WRITE_LENGTH -
		      (MXL_HYDRA_I2C_HDR_SIZE + MXL_HYDRA_REG_SIZE_IN_BYTES)];

	do {
		size = origSize = (((u32)(dataCount + blockSize)) > totalSize) ?
			(totalSize - dataCount) : blockSize;

		if (origSize & 3)
			size = (origSize + 4) & ~3;
		wBufPtr = &wMsgBuffer[0];
		memset((void *)wBufPtr, 0, size);
		memcpy((void *)wBufPtr, (void *)dataPtr, origSize);
		convert_endian(1, size, wBufPtr);
		status = write_firmware_block(state, MemAddr, size, wBufPtr);
		if (status)
			return status;
		dataCount += size;
		MemAddr += size;
		dataPtr += size;
	} while (dataCount < totalSize);

	return status;
}

static int do_firmware_download(struct mxl *state, u8 *mbinBufferPtr, u32 mbinBufferSize)
{
	int status;
	u32 index = 0;
	u32 segLength = 0;
	u32 segAddress = 0;
	MBIN_FILE_T *mbinPtr = (MBIN_FILE_T *)mbinBufferPtr;
	MBIN_SEGMENT_T *segmentPtr;
	MXL_BOOL_E xcpuFwFlag = MXL_FALSE;

	if (mbinPtr->header.id != MBIN_FILE_HEADER_ID) {
		pr_err("%s: Invalid file header ID (%c)\n",
		       __func__, mbinPtr->header.id);
		return -EINVAL;
	}
	status = write_register(state, FW_DL_SIGN_ADDR, 0);
	if (status)
		return status;
	segmentPtr = (MBIN_SEGMENT_T *)(&mbinPtr->data[0]);
	for (index = 0; index < mbinPtr->header.numSegments; index++) {
		if (segmentPtr->header.id != MBIN_SEGMENT_HEADER_ID) {
			pr_err("%s: Invalid segment header ID (%c)\n",
			       __func__, segmentPtr->header.id);
			return -EINVAL;
		}
		segLength = get_big_endian(24, &(segmentPtr->header.len24[0]));
		segAddress = get_big_endian(32, &(segmentPtr->header.address[0]));

		if (state->base->type == MXL_HYDRA_DEVICE_568) {
			if ((((segAddress & 0x90760000) == 0x90760000) ||
			     ((segAddress & 0x90740000) == 0x90740000)) &&
			    (xcpuFwFlag == MXL_FALSE)) {
				SET_REG_FIELD_DATA(PRCM_PRCM_CPU_SOFT_RST_N, 1);
				msleep(200);
				write_register(state, 0x90720000, 0);
				msleep(10);
				xcpuFwFlag = MXL_TRUE;
			}
			status = write_fw_segment(state, segAddress,
						  segLength, (u8 *)segmentPtr->data);
		} else {
			if (((segAddress & 0x90760000) != 0x90760000) &&
			    ((segAddress & 0x90740000) != 0x90740000))
				status = write_fw_segment(state, segAddress,
							  segLength, (u8 *)segmentPtr->data);
		}
		if (status)
			return status;
		segmentPtr = (MBIN_SEGMENT_T *)
			&(segmentPtr->data[((segLength + 3) / 4) * 4]);
	}
	return status;
}

static int check_fw(u8 *mbin, u32 mbin_len)
{
	MBIN_FILE_HEADER_T *fh = (MBIN_FILE_HEADER_T *)mbin;
	u32 flen = (fh->imageSize24[0] << 16) |
		   (fh->imageSize24[1] << 8) | fh->imageSize24[2];
	u8 *fw, cs = 0;
	u32 i;

	if (fh->id != 'M' || fh->fmtVersion != '1' || flen > 0x3FFF0) {
		pr_info("mxl5xx: Invalid FW Header\n");
		return -1;
	}
	fw = mbin + sizeof(MBIN_FILE_HEADER_T);
	for (i = 0; i < flen; i += 1)
		cs += fw[i];
	if (cs != fh->imageChecksum) {
		pr_info("mxl5xx: Invalid FW Checksum\n");
		return -1;
	}
	return 0;
}

static int firmware_download(struct mxl *state, u8 *mbin, u32 mbin_len)
{
	int status;
	u32 regData = 0;
	MXL_HYDRA_SKU_COMMAND_T devSkuCfg;
	u8 cmdSize = sizeof(MXL_HYDRA_SKU_COMMAND_T);
	u8 cmdBuff[sizeof(MXL_HYDRA_SKU_COMMAND_T) + 6];

	if (check_fw(mbin, mbin_len))
		return -1;

	status = SET_REG_FIELD_DATA(PRCM_PRCM_CPU_SOFT_RST_N, 0);
	if (status)
		return status;
	usleep_range(1000, 2000);

	status = write_register(state, HYDRA_RESET_TRANSPORT_FIFO_REG,
				HYDRA_RESET_TRANSPORT_FIFO_DATA);
	if (status)
		return status;
	status = write_register(state, HYDRA_RESET_BBAND_REG,
				HYDRA_RESET_BBAND_DATA);
	if (status)
		return status;
	status = write_register(state, HYDRA_RESET_XBAR_REG,
				HYDRA_RESET_XBAR_DATA);
	if (status)
		return status;

	status = write_register(state, HYDRA_MODULES_CLK_2_REG, HYDRA_DISABLE_CLK_2);
	if (status)
		return status;

	status = read_register(state, HYDRA_PRCM_ROOT_CLK_REG, &regData);
	if (status)
		return status;

	status = do_firmware_download(state, mbin, mbin_len);
	if (status)
		return status;

	status = SET_REG_FIELD_DATA(PRCM_PRCM_CPU_SOFT_RST_N, 1);
	if (status)
		return status;
	msleep(200);

	status = write_register(state, XPT_DMD0_BASEADDR, 0x76543210);
	if (status)
		return status;

	if (!firmware_is_alive(state)) {
		pr_err("mxl5xx: Hydra FW did not start!\n");
		return -EIO;
	}

	pr_info("mxl5xx: Hydra FW alive.\n");
	msleep(50);

	devSkuCfg.skuType = state->base->sku_type;
	BUILD_HYDRA_CMD(MXL_HYDRA_DEV_CFG_SKU_CMD, MXL_CMD_WRITE,
			cmdSize, &devSkuCfg, cmdBuff);
	status = send_command(state, cmdSize + MXL_HYDRA_CMD_HEADER_SIZE, &cmdBuff[0]);

	return status;
}

static int cfg_ts_pad_mux(struct mxl *state, MXL_BOOL_E enableSerialTS)
{
	int status = 0;
	u32 padMuxValue = (enableSerialTS == MXL_TRUE) ? 0 : 3;

	status |= SET_REG_FIELD_DATA(PAD_MUX_DIGIO_09_PINMUX_SEL, padMuxValue);
	status |= SET_REG_FIELD_DATA(PAD_MUX_DIGIO_10_PINMUX_SEL, padMuxValue);
	status |= SET_REG_FIELD_DATA(PAD_MUX_DIGIO_11_PINMUX_SEL, padMuxValue);
	status |= SET_REG_FIELD_DATA(PAD_MUX_DIGIO_12_PINMUX_SEL, padMuxValue);
	status |= SET_REG_FIELD_DATA(PAD_MUX_DIGIO_13_PINMUX_SEL, padMuxValue);
	status |= SET_REG_FIELD_DATA(PAD_MUX_DIGIO_14_PINMUX_SEL, padMuxValue);
	status |= SET_REG_FIELD_DATA(PAD_MUX_DIGIO_15_PINMUX_SEL, padMuxValue);
	status |= SET_REG_FIELD_DATA(PAD_MUX_DIGIO_16_PINMUX_SEL, padMuxValue);
	status |= SET_REG_FIELD_DATA(PAD_MUX_DIGIO_17_PINMUX_SEL, padMuxValue);
	status |= SET_REG_FIELD_DATA(PAD_MUX_DIGIO_18_PINMUX_SEL, padMuxValue);
	status |= SET_REG_FIELD_DATA(PAD_MUX_DIGIO_19_PINMUX_SEL, padMuxValue);
	return status;
}

static int set_drive_strength(struct mxl *state,
			      MXL_HYDRA_TS_DRIVE_STRENGTH_E tsDriveStrength)
{
	int stat = 0;

	stat |= SET_REG_FIELD_DATA(PAD_MUX_PAD_DRV_DIGIO_00, tsDriveStrength);
	stat |= SET_REG_FIELD_DATA(PAD_MUX_PAD_DRV_DIGIO_05, tsDriveStrength);
	stat |= SET_REG_FIELD_DATA(PAD_MUX_PAD_DRV_DIGIO_06, tsDriveStrength);
	stat |= SET_REG_FIELD_DATA(PAD_MUX_PAD_DRV_DIGIO_11, tsDriveStrength);
	stat |= SET_REG_FIELD_DATA(PAD_MUX_PAD_DRV_DIGIO_12, tsDriveStrength);
	stat |= SET_REG_FIELD_DATA(PAD_MUX_PAD_DRV_DIGIO_13, tsDriveStrength);
	stat |= SET_REG_FIELD_DATA(PAD_MUX_PAD_DRV_DIGIO_14, tsDriveStrength);
	stat |= SET_REG_FIELD_DATA(PAD_MUX_PAD_DRV_DIGIO_16, tsDriveStrength);
	stat |= SET_REG_FIELD_DATA(PAD_MUX_PAD_DRV_DIGIO_17, tsDriveStrength);
	stat |= SET_REG_FIELD_DATA(PAD_MUX_PAD_DRV_DIGIO_18, tsDriveStrength);
	stat |= SET_REG_FIELD_DATA(PAD_MUX_PAD_DRV_DIGIO_22, tsDriveStrength);
	stat |= SET_REG_FIELD_DATA(PAD_MUX_PAD_DRV_DIGIO_23, tsDriveStrength);
	stat |= SET_REG_FIELD_DATA(PAD_MUX_PAD_DRV_DIGIO_24, tsDriveStrength);
	stat |= SET_REG_FIELD_DATA(PAD_MUX_PAD_DRV_DIGIO_25, tsDriveStrength);
	stat |= SET_REG_FIELD_DATA(PAD_MUX_PAD_DRV_DIGIO_29, tsDriveStrength);
	stat |= SET_REG_FIELD_DATA(PAD_MUX_PAD_DRV_DIGIO_30, tsDriveStrength);
	stat |= SET_REG_FIELD_DATA(PAD_MUX_PAD_DRV_DIGIO_31, tsDriveStrength);
	return stat;
}

static int config_ts(struct mxl *state, MXL_HYDRA_DEMOD_ID_E demodId,
		     MXL_HYDRA_MPEGOUT_PARAM_T *mpegOutParamPtr)
{
	int status = 0;
	u32 ncoCountMin = 0;
	u32 clkType = 0;

	MXL_REG_FIELD_T xpt_sync_polarity[MXL_HYDRA_DEMOD_MAX] = {
		{XPT_SYNC_POLARITY0}, {XPT_SYNC_POLARITY1},
		{XPT_SYNC_POLARITY2}, {XPT_SYNC_POLARITY3},
		{XPT_SYNC_POLARITY4}, {XPT_SYNC_POLARITY5},
		{XPT_SYNC_POLARITY6}, {XPT_SYNC_POLARITY7} };
	MXL_REG_FIELD_T xpt_clock_polarity[MXL_HYDRA_DEMOD_MAX] = {
		{XPT_CLOCK_POLARITY0}, {XPT_CLOCK_POLARITY1},
		{XPT_CLOCK_POLARITY2}, {XPT_CLOCK_POLARITY3},
		{XPT_CLOCK_POLARITY4}, {XPT_CLOCK_POLARITY5},
		{XPT_CLOCK_POLARITY6}, {XPT_CLOCK_POLARITY7} };
	MXL_REG_FIELD_T xpt_valid_polarity[MXL_HYDRA_DEMOD_MAX] = {
		{XPT_VALID_POLARITY0}, {XPT_VALID_POLARITY1},
		{XPT_VALID_POLARITY2}, {XPT_VALID_POLARITY3},
		{XPT_VALID_POLARITY4}, {XPT_VALID_POLARITY5},
		{XPT_VALID_POLARITY6}, {XPT_VALID_POLARITY7} };
	MXL_REG_FIELD_T xpt_ts_clock_phase[MXL_HYDRA_DEMOD_MAX] = {
		{XPT_TS_CLK_PHASE0}, {XPT_TS_CLK_PHASE1},
		{XPT_TS_CLK_PHASE2}, {XPT_TS_CLK_PHASE3},
		{XPT_TS_CLK_PHASE4}, {XPT_TS_CLK_PHASE5},
		{XPT_TS_CLK_PHASE6}, {XPT_TS_CLK_PHASE7} };
	MXL_REG_FIELD_T xpt_lsb_first[MXL_HYDRA_DEMOD_MAX] = {
		{XPT_LSB_FIRST0}, {XPT_LSB_FIRST1}, {XPT_LSB_FIRST2}, {XPT_LSB_FIRST3},
		{XPT_LSB_FIRST4}, {XPT_LSB_FIRST5}, {XPT_LSB_FIRST6}, {XPT_LSB_FIRST7} };
	MXL_REG_FIELD_T xpt_sync_byte[MXL_HYDRA_DEMOD_MAX] = {
		{XPT_SYNC_FULL_BYTE0}, {XPT_SYNC_FULL_BYTE1},
		{XPT_SYNC_FULL_BYTE2}, {XPT_SYNC_FULL_BYTE3},
		{XPT_SYNC_FULL_BYTE4}, {XPT_SYNC_FULL_BYTE5},
		{XPT_SYNC_FULL_BYTE6}, {XPT_SYNC_FULL_BYTE7} };
	MXL_REG_FIELD_T xpt_enable_output[MXL_HYDRA_DEMOD_MAX] = {
		{XPT_ENABLE_OUTPUT0}, {XPT_ENABLE_OUTPUT1},
		{XPT_ENABLE_OUTPUT2}, {XPT_ENABLE_OUTPUT3},
		{XPT_ENABLE_OUTPUT4}, {XPT_ENABLE_OUTPUT5},
		{XPT_ENABLE_OUTPUT6}, {XPT_ENABLE_OUTPUT7} };
	MXL_REG_FIELD_T xpt_err_replace_sync[MXL_HYDRA_DEMOD_MAX] = {
		{XPT_ERROR_REPLACE_SYNC0}, {XPT_ERROR_REPLACE_SYNC1},
		{XPT_ERROR_REPLACE_SYNC2}, {XPT_ERROR_REPLACE_SYNC3},
		{XPT_ERROR_REPLACE_SYNC4}, {XPT_ERROR_REPLACE_SYNC5},
		{XPT_ERROR_REPLACE_SYNC6}, {XPT_ERROR_REPLACE_SYNC7} };
	MXL_REG_FIELD_T xpt_err_replace_valid[MXL_HYDRA_DEMOD_MAX] = {
		{XPT_ERROR_REPLACE_VALID0}, {XPT_ERROR_REPLACE_VALID1},
		{XPT_ERROR_REPLACE_VALID2}, {XPT_ERROR_REPLACE_VALID3},
		{XPT_ERROR_REPLACE_VALID4}, {XPT_ERROR_REPLACE_VALID5},
		{XPT_ERROR_REPLACE_VALID6}, {XPT_ERROR_REPLACE_VALID7} };
	MXL_REG_FIELD_T xpt_continuous_clock[MXL_HYDRA_DEMOD_MAX] = {
		{XPT_TS_CLK_OUT_EN0}, {XPT_TS_CLK_OUT_EN1},
		{XPT_TS_CLK_OUT_EN2}, {XPT_TS_CLK_OUT_EN3},
		{XPT_TS_CLK_OUT_EN4}, {XPT_TS_CLK_OUT_EN5},
		{XPT_TS_CLK_OUT_EN6}, {XPT_TS_CLK_OUT_EN7} };
	MXL_REG_FIELD_T xpt_nco_clock_rate[MXL_HYDRA_DEMOD_MAX] = {
		{XPT_NCO_COUNT_MIN0}, {XPT_NCO_COUNT_MIN1},
		{XPT_NCO_COUNT_MIN2}, {XPT_NCO_COUNT_MIN3},
		{XPT_NCO_COUNT_MIN4}, {XPT_NCO_COUNT_MIN5},
		{XPT_NCO_COUNT_MIN6}, {XPT_NCO_COUNT_MIN7} };

	demodId = state->base->ts_map[demodId];

	if (MXL_ENABLE == mpegOutParamPtr->enable) {
		cfg_ts_pad_mux(state, MXL_TRUE);
		SET_REG_FIELD_DATA(XPT_ENABLE_PARALLEL_OUTPUT, MXL_FALSE);
	}

	ncoCountMin = (u32)(MXL_HYDRA_NCO_CLK / mpegOutParamPtr->maxMpegClkRate);

	if (state->base->chipversion >= 2) {
		status |= update_by_mnemonic(state,
					     xpt_nco_clock_rate[demodId].regAddr,
					     xpt_nco_clock_rate[demodId].lsbPos,
					     xpt_nco_clock_rate[demodId].numOfBits,
					     ncoCountMin);
	} else {
		SET_REG_FIELD_DATA(XPT_NCO_COUNT_MIN, ncoCountMin);
	}

	if (mpegOutParamPtr->mpegClkType == MXL_HYDRA_MPEG_CLK_CONTINUOUS)
		clkType = 1;

	clkType = 1;

	status |= update_by_mnemonic(state,
				     xpt_continuous_clock[demodId].regAddr,
				     xpt_continuous_clock[demodId].lsbPos,
				     xpt_continuous_clock[demodId].numOfBits,
				     clkType);

	status |= update_by_mnemonic(state,
				     xpt_sync_polarity[demodId].regAddr,
				     xpt_sync_polarity[demodId].lsbPos,
				     xpt_sync_polarity[demodId].numOfBits,
				     mpegOutParamPtr->mpegSyncPol);
	status |= update_by_mnemonic(state,
				     xpt_valid_polarity[demodId].regAddr,
				     xpt_valid_polarity[demodId].lsbPos,
				     xpt_valid_polarity[demodId].numOfBits,
				     mpegOutParamPtr->mpegValidPol);
	status |= update_by_mnemonic(state,
				     xpt_clock_polarity[demodId].regAddr,
				     xpt_clock_polarity[demodId].lsbPos,
				     xpt_clock_polarity[demodId].numOfBits,
				     mpegOutParamPtr->mpegClkPol);
	status |= update_by_mnemonic(state,
				     xpt_sync_byte[demodId].regAddr,
				     xpt_sync_byte[demodId].lsbPos,
				     xpt_sync_byte[demodId].numOfBits,
				     mpegOutParamPtr->mpegSyncPulseWidth);
	status |= update_by_mnemonic(state,
				     xpt_ts_clock_phase[demodId].regAddr,
				     xpt_ts_clock_phase[demodId].lsbPos,
				     xpt_ts_clock_phase[demodId].numOfBits,
				     mpegOutParamPtr->mpegClkPhase);
	status |= update_by_mnemonic(state,
				     xpt_lsb_first[demodId].regAddr,
				     xpt_lsb_first[demodId].lsbPos,
				     xpt_lsb_first[demodId].numOfBits,
				     mpegOutParamPtr->lsbOrMsbFirst);

	status |= update_by_mnemonic(state,
				     xpt_err_replace_sync[demodId].regAddr,
				     xpt_err_replace_sync[demodId].lsbPos,
				     xpt_err_replace_sync[demodId].numOfBits,
				     MXL_FALSE);
	status |= update_by_mnemonic(state,
				     xpt_err_replace_valid[demodId].regAddr,
				     xpt_err_replace_valid[demodId].lsbPos,
				     xpt_err_replace_valid[demodId].numOfBits,
				     MXL_FALSE);

	status |= update_by_mnemonic(state,
				     xpt_enable_output[demodId].regAddr,
				     xpt_enable_output[demodId].lsbPos,
				     xpt_enable_output[demodId].numOfBits,
				     mpegOutParamPtr->enable);
	return status;
}

static int config_mux(struct mxl *state)
{
	SET_REG_FIELD_DATA(XPT_ENABLE_OUTPUT0, 0);
	SET_REG_FIELD_DATA(XPT_ENABLE_OUTPUT1, 0);
	SET_REG_FIELD_DATA(XPT_ENABLE_OUTPUT2, 0);
	SET_REG_FIELD_DATA(XPT_ENABLE_OUTPUT3, 0);
	SET_REG_FIELD_DATA(XPT_ENABLE_OUTPUT4, 0);
	SET_REG_FIELD_DATA(XPT_ENABLE_OUTPUT5, 0);
	SET_REG_FIELD_DATA(XPT_ENABLE_OUTPUT6, 0);
	SET_REG_FIELD_DATA(XPT_ENABLE_OUTPUT7, 0);
	/* 0 = 1:1 TS-Ausgabe (alle 8 Demods auf TS0..TS7), nicht 2:1 Mux! */
	SET_REG_FIELD_DATA(XPT_STREAM_MUXMODE0, 0);
	SET_REG_FIELD_DATA(XPT_STREAM_MUXMODE1, 0);
	return 0;
}

static u8 tsMap1_to_1[MXL_HYDRA_DEMOD_MAX] = {
	MXL_HYDRA_DEMOD_ID_0, MXL_HYDRA_DEMOD_ID_1,
	MXL_HYDRA_DEMOD_ID_2, MXL_HYDRA_DEMOD_ID_3,
	MXL_HYDRA_DEMOD_ID_4, MXL_HYDRA_DEMOD_ID_5,
	MXL_HYDRA_DEMOD_ID_6, MXL_HYDRA_DEMOD_ID_7,
};

static u8 tsMap54x[MXL_HYDRA_DEMOD_MAX] = {
	MXL_HYDRA_DEMOD_ID_2, MXL_HYDRA_DEMOD_ID_3,
	MXL_HYDRA_DEMOD_ID_4, MXL_HYDRA_DEMOD_ID_5,
	MXL_HYDRA_DEMOD_MAX, MXL_HYDRA_DEMOD_MAX,
	MXL_HYDRA_DEMOD_MAX, MXL_HYDRA_DEMOD_MAX,
};

static int load_fw(struct mxl *state, struct mxl5xx_cfg *cfg)
{
	int stat = 0;
	u8 *buf;

	if (cfg->fw)
		return firmware_download(state, cfg->fw, cfg->fw_len);
	if (!cfg->fw_read)
		return -EINVAL;

	buf = vmalloc(0x40000);
	if (!buf)
		return -ENOMEM;

	stat = cfg->fw_read(cfg->fw_priv, buf, 0x40000);
	if (!stat)
		stat = firmware_download(state, buf, 0x40000);
	vfree(buf);
	return stat;
}

static int probe(struct mxl *state, struct mxl5xx_cfg *cfg)
{
	u32 chipver = 0;
	int fw, status, j;
	MXL_HYDRA_MPEGOUT_PARAM_T mpegInterfaceCfg;

	state->base->ts_map = tsMap1_to_1;

	switch (state->base->type) {
	case MXL_HYDRA_DEVICE_544:
		state->base->can_clkout = 0;
		state->base->demod_num = 4;
		state->base->tuner_num = 4;
		state->base->sku_type = MXL_HYDRA_SKU_TYPE_544;
		state->base->ts_map = tsMap54x;
		break;
	case MXL_HYDRA_DEVICE_584:
	default:
		state->base->can_clkout = 0;
		state->base->demod_num = 8;
		state->base->tuner_num = 4;
		state->base->sku_type = MXL_HYDRA_SKU_TYPE_584;
		break;
	}

	SET_REG_FIELD_DATA(PRCM_AFE_REG_CLOCK_ENABLE, 1);
	SET_REG_FIELD_DATA(PRCM_PRCM_AFE_REG_SOFT_RST_N, 1);
	status = GET_REG_FIELD_DATA(PRCM_CHIP_VERSION, &chipver);
	if (status)
		state->base->chipversion = 0;
	else
		state->base->chipversion = (chipver == 2) ? 2 : 1;
	pr_info("mxl5xx: Hydra chip version %u\n", state->base->chipversion);

	cfg_dev_xtal(state, cfg->clk, cfg->cap, 0);

	fw = firmware_is_alive(state);
	if (!fw) {
		status = load_fw(state, cfg);
		if (status)
			return status;
	}

	read_register(state, HYDRA_FIRMWARE_VERSION, &state->base->fwversion);
	pr_info("mxl5xx: FWVer=%08x\n", state->base->fwversion);

        config_mux(state);
        mpegInterfaceCfg.enable = MXL_ENABLE;
        mpegInterfaceCfg.lsbOrMsbFirst = MXL_HYDRA_MPEG_SERIAL_MSB_1ST;
        mpegInterfaceCfg.maxMpegClkRate = 80; /* 0x50 im Original! */
        mpegInterfaceCfg.mpegClkPhase = cfg->ts_clk_phase;
        mpegInterfaceCfg.mpegClkPol = MXL_HYDRA_MPEG_CLK_NEGATIVE; /* 0 im Original! */
        mpegInterfaceCfg.mpegClkType = MXL_HYDRA_MPEG_CLK_GAPPED;  /* 1 im Original! */
        mpegInterfaceCfg.mpegErrorIndication = MXL_HYDRA_MPEG_ERR_INDICATION_DISABLED; /* 2 */
        mpegInterfaceCfg.mpegMode = MXL_HYDRA_MPEG_MODE_SERIAL_3_WIRE; /* 1 im Original! */
        mpegInterfaceCfg.mpegSyncPol = MXL_HYDRA_MPEG_ACTIVE_HIGH; /* 1 */
        mpegInterfaceCfg.mpegSyncPulseWidth = MXL_HYDRA_MPEG_SYNC_WIDTH_BIT; /* 0 */
        mpegInterfaceCfg.mpegValidPol = MXL_HYDRA_MPEG_ACTIVE_HIGH; /* 1 */

	for (j = 0; j < state->base->demod_num; j++) {
		status = config_ts(state, (MXL_HYDRA_DEMOD_ID_E)j,
				   &mpegInterfaceCfg);
		if (status)
			return status;
	}
	set_drive_strength(state, 1);
        write_register(state, 0x90700190, 0x00000000);
        write_register(state, 0x907001B0, 0x00000000);

	/* Alle PIDs durchlassen (XPT_PID_DEFAULT_DROP0..7 = 0), da TB100 im Hardware-Demux filtert */
	SET_REG_FIELD_DATA(XPT_PID_DEFAULT_DROP0, 0);
	SET_REG_FIELD_DATA(XPT_PID_DEFAULT_DROP1, 0);
	SET_REG_FIELD_DATA(XPT_PID_DEFAULT_DROP2, 0);
	SET_REG_FIELD_DATA(XPT_PID_DEFAULT_DROP3, 0);
	SET_REG_FIELD_DATA(XPT_PID_DEFAULT_DROP4, 0);
	SET_REG_FIELD_DATA(XPT_PID_DEFAULT_DROP5, 0);
	SET_REG_FIELD_DATA(XPT_PID_DEFAULT_DROP6, 0);
	SET_REG_FIELD_DATA(XPT_PID_DEFAULT_DROP7, 0);

	/* Tuner-Frontend LNA/RF1-Eingänge für V2 (B0) aktivieren */
	write_register(state, 0x90200028, 0x01000020);
	write_register(state, 0x9020002C, 0x00200000);
	write_register(state, 0x90200034, 0x00004000);
	write_register(state, 0x90200038, 0x20000000);

	/* Exakte XPT-Konfiguration des Abilis TB100 (verifiziert per Register-Dump) */
	write_register(state, 0x90700000, 0x000000ff);
	write_register(state, 0x90700004, 0x03f40400);
	write_register(state, 0x90700008, 0x00000005);
	write_register(state, 0x9070000c, 0x000000ff);
	write_register(state, 0x90700010, 0x0000ff00);
	write_register(state, 0x90700014, 0x000000ff);
	write_register(state, 0x90700018, 0x33333333);
	write_register(state, 0x9070001c, 0x00000000);
	write_register(state, 0x90700020, 0x00000000);
	write_register(state, 0x90700044, 0x00050000);
	write_register(state, 0x90700190, 0x00000003);
	write_register(state, 0x907001b0, 0x00000003);
	write_register(state, 0x907001d0, 0x0000ffff);
	write_register(state, 0x907001d4, 0x00000000);
	write_register(state, 0x90700238, 0x05050505);
	write_register(state, 0x9070023c, 0x00050505);
	write_register(state, 0x90700244, 0x0002b5ad);
	write_register(state, 0x90700248, 0x0000ba07);
	write_register(state, 0x9070024c, 0x76543210);

	/* Exakte Pad-Drive-/Output-Treiber-Register des MxL584 auf dem TB100 */
	write_register(state, 0x90000188, 0x41040800);
	write_register(state, 0x90000194, 0x01100001);
	write_register(state, 0x90000198, 0x01111000);
	write_register(state, 0x9000019c, 0x11000111);
	write_register(state, 0x900001a0, 0x11100011);

/*
	{
		static const u32 regs[] = {
			0x9000016c, 0x90000170, 0x90000174, 0x90000178, 0x9000017c,
			0x90700000, 0x90700008, 0x9070000c, 0x90700010, 0x90700014,
			0x90700018, 0x9070001c, 0x90700020, 0x90700044, 0x90700190,
			0x907001b0, 0x907001d4, 0x9070024c
		};
		int k;
		for (k = 0; k < ARRAY_SIZE(regs); k++) {
			u32 v = 0;
			read_register(state, regs[k], &v);
			pr_info("mxl5xx_reg: %08x = %08x\n", regs[k], v);
		}
	}
*/
	/* Hydra-Firmware anweisen, für alle 8 Demods sämtliche PIDs an den XPT-TS-Ausgang durchzulassen */
	for (j = 0; j < state->base->demod_num; j++) {
		u8 pidCtrlCmd[14];
		u32 d_id = state->base->ts_map[j];

		memset(pidCtrlCmd, 0, sizeof(pidCtrlCmd));
		pidCtrlCmd[0] = MXL_HYDRA_PLID_CMD_WRITE;
		pidCtrlCmd[1] = 0x0c;
		pidCtrlCmd[2] = 0x00;
		pidCtrlCmd[3] = 0x3d; /* MXL_HYDRA_CFG_PID_FILTER_CTRL_CMD */
		pidCtrlCmd[4] = d_id & 0xff; /* demodId (4 Bytes LE) */
		pidCtrlCmd[8] = 0x00;        /* 0 = MXL_HYDRA_TS_PIDS_ALLOW_ALL (4 Bytes LE) */
		send_command(state, 12, pidCtrlCmd);
	}

        enable_tuner(state, 3, 1);

	return 0;
}
/* --- Exportierte TB100-Board-Glue-Helfer --- */

int mxl5xx_get_chipversion(struct i2c_adapter *i2c, u8 adr, u32 *chipver)
{
	struct mxl_base tmp_base;
	struct mxl tmp_state;
	u32 val = 0;
	int ret;

	memset(&tmp_base, 0, sizeof(tmp_base));
	memset(&tmp_state, 0, sizeof(tmp_state));
	tmp_base.i2c = i2c;
	tmp_base.adr = adr;
	mutex_init(&tmp_base.i2c_lock);
	tmp_state.base = &tmp_base;

	ret = read_by_mnemonic(&tmp_state, PRCM_CHIP_VERSION, &val);
	if (ret)
		return ret;
	*chipver = (val == 2) ? 2 : 1;
	return 0;
}

int mxl5xx_set_tuner(struct dvb_frontend *fe, u32 tuner)
{
	struct mxl *state = fe->demodulator_priv;

	if (!state || tuner >= 4)
		return -EINVAL;
	state->tuner = tuner;
	return 0;
}

int mxl5xx_enable_tuner_hw(struct dvb_frontend *fe, u32 tuner, u32 enable)
{
	struct mxl *state = fe->demodulator_priv;

	if (!state || tuner >= 4)
		return -EINVAL;
	return enable_tuner(state, tuner, enable);
}

typedef struct {
	u32 diseqcId;
	u32 msgLength;
	u8 diseqcMsg[32];
	u32 toneBurst;
} MXL_HYDRA_DISEQC_TX_MSG_T;

int mxl5xx_config_diseqc_hw(struct dvb_frontend *fe, u32 tuner, u32 op_mode)
{
	struct mxl *state = fe->demodulator_priv;
	MXL58x_DSQ_OP_MODE_T diseqcMsg;
	u8 cmdSize = sizeof(diseqcMsg);
	u8 cmdBuff[MXL_HYDRA_OEM_MAX_CMD_BUFF_LEN];
	int ret;

	if (!state || tuner >= 4)
		return -EINVAL;

	diseqcMsg.diseqcId = tuner;
	diseqcMsg.centerFreq = MXL_HYDRA_DISEQC_CARRIER_FREQ_22KHZ;
	diseqcMsg.version = MXL_HYDRA_DISEQC_1_X;
	diseqcMsg.opMode = op_mode ? MXL_HYDRA_DISEQC_TONE_MODE : MXL_HYDRA_DISEQC_ENVELOPE_MODE;

	BUILD_HYDRA_CMD(MXL_HYDRA_DISEQC_CFG_MSG_CMD,
	                MXL_CMD_WRITE, cmdSize, &diseqcMsg, cmdBuff);
	ret = send_command(state, cmdSize + MXL_HYDRA_CMD_HEADER_SIZE, &cmdBuff[0]);
	if (!ret)
		state->base->diseqc_init_done[tuner] = 1;
	pr_info("mxl5xx_config_diseqc_hw: id=%u opMode=%u ret=%d\n", tuner, diseqcMsg.opMode, ret);
	return ret;
}

int mxl5xx_diseqc_cmd(struct dvb_frontend *fe, u32 tuner,
                      struct dvb_diseqc_master_cmd *cmd)
{
	struct mxl *state = fe->demodulator_priv;
	MXL_HYDRA_DISEQC_TX_MSG_T diseqcSendMsg;
	u8 cmdSize = sizeof(diseqcSendMsg);
	u8 cmdBuff[MXL_HYDRA_OEM_MAX_CMD_BUFF_LEN];
	int ret;

	if (!state || !cmd || tuner >= 4 || cmd->msg_len > 32)
		return -EINVAL;

	if (!state->base->diseqc_init_done[tuner]) {
		config_dis(state, tuner);
		/* give tuner time to settle */
		msleep(20);
		state->base->diseqc_init_done[tuner] = 1;
	}

	memset(&diseqcSendMsg, 0, sizeof(diseqcSendMsg));
	diseqcSendMsg.diseqcId = tuner;
	diseqcSendMsg.msgLength = cmd->msg_len;
	diseqcSendMsg.toneBurst = 0;
	if (cmd->msg_len >= 4 && cmd->msg[0] == 0xe0 && cmd->msg[1] == 0x10 && cmd->msg[2] == 0x38)
		diseqcSendMsg.toneBurst = (cmd->msg[3] & 0x04) ? 2 : 1;
	memcpy(diseqcSendMsg.diseqcMsg, cmd->msg, cmd->msg_len);
        flip_data_in_dword(32, diseqcSendMsg.diseqcMsg);

	BUILD_HYDRA_CMD(MXL_HYDRA_DISEQC_MSG_CMD,
			MXL_CMD_WRITE, cmdSize, &diseqcSendMsg, cmdBuff);
	ret = send_command(state, cmdSize + MXL_HYDRA_CMD_HEADER_SIZE, &cmdBuff[0]);
	pr_info("mxl5xx_diseqc_cmd: tuner=%u len=%u ret=%d\n", tuner, cmd->msg_len, ret);
	return ret;
}

int mxl5xx_diseqc_burst(struct dvb_frontend *fe, u32 tuner,
			fe_sec_mini_cmd_t burst)
{
	struct dvb_diseqc_master_cmd cmd;

	memset(&cmd, 0, sizeof(cmd));
	cmd.msg_len = 1;
	cmd.msg[0] = (burst == SEC_MINI_B) ? 0xff : 0x00;
	return mxl5xx_diseqc_cmd(fe, tuner, &cmd);
}

int mxl5xx_set_tone_hw(struct dvb_frontend *fe, u32 tuner,
		       fe_sec_tone_mode_t tone)
{
	struct mxl *state = fe->demodulator_priv;
	MXL_HYDRA_DISEQC_CFG_CONT_TONE_T toneMsg;
	u8 cmdSize = sizeof(toneMsg);
	u8 cmdBuff[MXL_HYDRA_OEM_MAX_CMD_BUFF_LEN];

	if (!state || tuner >= 4)
		return -EINVAL;

	if (!state->base->diseqc_init_done[tuner]) {
		config_dis(state, tuner);
		state->base->diseqc_init_done[tuner] = 1;
	}

	toneMsg.diseqcId = tuner;
	toneMsg.contToneFlag = (tone == SEC_TONE_ON) ? 1 : 0;

	BUILD_HYDRA_CMD(MXL_HYDRA_DISEQC_CONT_TONE_CFG, MXL_CMD_WRITE,
			cmdSize, &toneMsg, cmdBuff);
	return send_command(state, cmdSize + MXL_HYDRA_CMD_HEADER_SIZE, cmdBuff);
}

struct dvb_frontend *mxl5xx_attach(struct i2c_adapter *i2c,
				   struct mxl5xx_cfg *cfg,
				   u32 demod, u32 tuner)
{
	struct mxl *state;
	struct mxl_base *base;

	state = kzalloc(sizeof(struct mxl), GFP_KERNEL);
	if (!state)
		return NULL;

	state->demod = demod;
	state->tuner = tuner;
	state->tuner_in_use = 0xffffffff;

	base = match_base(i2c, cfg->adr);
	if (base) {
		if (base->count >= base->demod_num)
			goto fail;
		base->count++;
		state->base = base;
	} else {
		base = kzalloc(sizeof(struct mxl_base), GFP_KERNEL);
		if (!base)
			goto fail;
		base->i2c = i2c;
		base->adr = cfg->adr;
		base->type = cfg->type;
		base->count = 1;
		mutex_init(&base->i2c_lock);
		mutex_init(&base->status_lock);
		mutex_init(&base->tune_lock);
		INIT_LIST_HEAD(&base->mxls);

		state->base = base;
		if (probe(state, cfg) < 0) {
			kfree(base);
			goto fail;
		}
		list_add(&base->mxllist, &mxllist);
	}
	state->fe.ops = mxl_ops;
	state->fe.demodulator_priv = state;
	list_add(&state->mxl, &base->mxls);
	return &state->fe;

fail:
	kfree(state);
	return NULL;
}
EXPORT_SYMBOL_GPL(mxl5xx_attach);

