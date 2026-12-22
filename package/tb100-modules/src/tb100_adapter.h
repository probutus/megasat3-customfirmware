#ifndef _TB100_ADAPTER_H
#define _TB100_ADAPTER_H

#include <linux/device.h>
#include <linux/platform_device.h>
#include "dvbdev.h"
#include "dvb_frontend.h"

/* Wrapper-Struktur für TB100-Frontends (Offset 0x00 ist struct dvb_frontend *) */
struct tb100_fe {
	struct dvb_frontend *fe;
	/* weitere interne Felder in tb100_fe.ko */
};

struct tb100_demux;
struct tb100_dvblpu;

/* Exportierte Funktion aus tb100_adapter.ko */
struct tb100_fe *tb100_adapter_register_frontend(struct device *dev,
						 struct platform_device *ts_mux_pdev,
						 struct dvb_adapter *dvb_adap);

/* Externe Funktionen der TB100-Submodule */
extern struct tb100_fe *tb100_attach_fe_children(int idx,
						 struct platform_device *ts_mux_pdev,
						 struct device *dev);
extern void tb100_detach_fe_and_children(struct tb100_fe *fe_wrap);

extern struct tb100_demux *tb100_demux_create(struct dvb_adapter *adap,
					      struct platform_device *ts_mux_pdev,
					      struct platform_device *wfb_pdev,
					      u32 port_in, u32 port_out1,
					      u8 tsin_flags,
					      u32 port_out2, u32 port_out3);
extern void tb100_demux_release(struct tb100_demux *demux);

extern struct tb100_dvblpu *tb100_dvblpu_create(struct dvb_adapter *adap,
						struct platform_device *sp_pdev,
						u32 port_in, u32 port_out);
extern void tb100_dvblpu_destroy(struct tb100_dvblpu *lpu);

#endif /* _TB100_ADAPTER_H */

