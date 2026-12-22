#include <linux/module.h>
#include <linux/i2c.h>

static u32 mxl_read(struct i2c_adapter *adap, u32 reg)
{
	u8 cmd[6] = {
		0xFB, 0x04,
		(reg >> 0) & 0xff, (reg >> 8) & 0xff,
		(reg >> 16) & 0xff, (reg >> 24) & 0xff
	};
	u8 val[4] = { 0 };
	struct i2c_msg wmsg = { .addr = 0x60, .flags = 0, .len = 6, .buf = cmd };
	struct i2c_msg rmsg = { .addr = 0x60, .flags = I2C_M_RD, .len = 4, .buf = val };

	if (i2c_transfer(adap, &wmsg, 1) != 1)
		return 0xdeadbeef;
	if (i2c_transfer(adap, &rmsg, 1) != 1)
		return 0xdeadbeef;
	return val[0] | (val[1] << 8) | (val[2] << 16) | (val[3] << 24);
}

static int __init dump_mxl_init(void)
{
	struct i2c_adapter *adap = i2c_get_adapter(0);
	u32 r;

	if (!adap) {
		pr_err("dump_mxl: i2c_get_adapter(0) failed\n");
		return -ENODEV;
	}

	for (r = 0x9000016c; r <= 0x900001a0; r += 4)
		pr_info("ORIG_REG: %08x = %08x\n", r, mxl_read(adap, r));
	for (r = 0x90700000; r <= 0x90700048; r += 4)
		pr_info("ORIG_REG: %08x = %08x\n", r, mxl_read(adap, r));
	for (r = 0x90700170; r <= 0x9070027c; r += 4)
		pr_info("ORIG_REG: %08x = %08x\n", r, mxl_read(adap, r));

	i2c_put_adapter(adap);
	return -ECANCELED;
}

module_init(dump_mxl_init);
MODULE_LICENSE("GPL");

