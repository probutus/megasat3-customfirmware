#include "tb100_dvb.h"
/* Exakte Abilis SDK-Konfigurationsstruktur für stv6120_attach (48 Bytes = 0x30) */
struct stv6120_config {
	u8 addr;            /* +0x00 (+0x0c im Handle): I2C-Adresse */
	u8 pad[3];          /* +0x01 (+0x0d im Handle): Alignment-Padding */
	char name[32];      /* +0x04 (+0x10 im Handle): Device-Node-Name (max. 0x1e Zeichen) */
	u32 xtal;           /* +0x24 (+0x30 im Handle): Quarzfrequenz (clock-frequency) */
	u32 tuner_input;    /* +0x28 (+0x34 im Handle): Tuner-Eingang (tuner-input) */
	u32 Rdiv;           /* +0x2c (+0x38 im Handle): Output-Clock-Divider (output-clkdiv) */
};

/* Gesamtes Handle für STV6120 (64 Bytes = 0x40 -> 64-Byte kmalloc-Slab) */
struct tb100_stv6120_handle {
	struct tb100_fe_handle base;    /* +0x00 .. +0x0b (12 Bytes: fe, detach, child) */
	struct stv6120_config cfg;      /* +0x0c .. +0x3b (48 Bytes) */
	struct i2c_adapter *adap;       /* +0x3c .. +0x3f (4 Bytes) */
};

