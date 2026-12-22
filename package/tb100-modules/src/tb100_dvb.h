#ifndef _TB100_DVB_H
#define _TB100_DVB_H

#include <linux/device.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include "dvbdev.h"
#include "dvb_frontend.h"

struct tb100_fe_handle {
	struct dvb_frontend *fe;                      /* +0x00 */
	void (*detach)(struct tb100_fe_handle *h);    /* +0x04 */
	struct tb100_fe_handle *child;                /* +0x08 */
};

struct tb100_demux;
struct tb100_dvblpu;

/* Exportierte Symbole aus create_fe.ko */
struct tb100_fe_handle *tb100_attach_fe(struct tb100_fe_handle *prev,
					struct device_node *np, void *arg);
struct tb100_fe_handle *tb100_attach_fe_children(struct tb100_fe_handle *prev,
						 struct device_node *parent, void *arg);
void tb100_detach_fe_and_children(struct tb100_fe_handle *h);

/* Exportierte Symbole aus tb100_adapter.ko */
struct tb100_fe_handle *tb100_adapter_register_frontend(struct device *dev,
							struct device_node *np,
							struct dvb_adapter *dvb_adap);

/* Externe Symbole der Demux- & LPU-Module */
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

#endif /* _TB100_DVB_H */

