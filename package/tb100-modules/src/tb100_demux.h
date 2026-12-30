/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Abilis TB100 Hardware DVB Demux Driver Header (tb100_demux.h)
 * Drop-in kompatibel mit tb100_adapter.c und tb100_tsmux.ko
 */

#ifndef _TB100_DEMUX_H_
#define _TB100_DEMUX_H_

#include <linux/types.h>
#include <linux/platform_device.h>
#include "dvbdev.h"

struct tb100_demux;

/* Exportierte API (wird von tb100_adapter.c aufgerufen) */
struct tb100_demux *tb100_demux_create(struct dvb_adapter *adap,
				       struct platform_device *ts_mux_pdev,
				       struct platform_device *wfb_pdev,
				       u32 tsin_port, u32 tsout_port,
				       u8 tsin_flags, u32 param7, u32 param8);

void tb100_demux_release(struct tb100_demux *tdmx);

#endif /* _TB100_DEMUX_H_ */

