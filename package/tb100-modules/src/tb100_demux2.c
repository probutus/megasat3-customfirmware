// SPDX-License-Identifier: GPL-2.0
/*
 * Abilis TB100 Hardware DVB Demux Driver (tb100_demux.c)
 * Drop-in kompatibel mit tb100_adapter.c und tb100_tsmux.ko
 */

#include <linux/module.h>
#include <linux/platform_device.h>
#include <linux/slab.h>
#include <linux/list.h>
#include <linux/err.h>

#include "dvbdev.h"
#include "dvb_demux.h"
#include "dmxdev.h"
#include "tb100_demux.h"

/* Externe TS-Mux-Hardware-API (aus tb100_tsmux.ko, verifiziert via nm -u) */
extern int tb100_tsm_setup_tsin(struct device *tsmux_dev, u32 tsin_port,
				u32 tsout_port, u32 mode, u32 flags);
extern void *tb100_tsm_alloc_feed(struct device *tsmux_dev,
				  u32 tsin_port, u32 tsout_port);
extern void tb100_tsm_free_feed(void *hw_filter);
extern int tb100_tsm_feed_setpid(void *hw_filter, u16 pid);
extern int tb100_tsm_feed_start(void *hw_filter);
extern int tb100_tsm_feed_stop(void *hw_filter);

struct tb100_dmx_feed {
	struct dmx_ts_feed ts_feed;	/* +0x00 */
	struct tb100_demux *parent;
	u16 pid;
	int active;
	void *hw_filter;		/* TS-Mux Hardware-Filter-Handle */
};

struct tb100_demux {
	struct dmx_demux dmx;
	struct dmxdev dmxdev;
	struct dvb_adapter *adap;
	struct device *tsmux_dev;
	struct device *wfb_dev;
	u32 tsin_port;
	u32 tsout_port;
	u32 tsin_flags;
	u32 param7;
	u32 param8;
	struct dmx_frontend hw_fe;
	struct dmx_frontend *active_fe;
	struct list_head fe_list;
};

static int tb100_dmx_open(struct dmx_demux *demux)
{
	return 0;
}

static int tb100_dmx_close(struct dmx_demux *demux)
{
	return 0;
}

static int tb100_dmx_write(struct dmx_demux *demux, const char __user *buf,
			   size_t count)
{
	return -ENOSYS;
}

static int tb100_dmx_add_frontend(struct dmx_demux *demux,
				  struct dmx_frontend *frontend)
{
	return -ENOSYS;
}

static int tb100_dmx_remove_frontend(struct dmx_demux *demux,
				     struct dmx_frontend *frontend)
{
	return -ENOSYS;
}

static struct list_head *tb100_dmx_get_frontends(struct dmx_demux *demux)
{
	struct tb100_demux *tdmx = container_of(demux, struct tb100_demux, dmx);

	return &tdmx->fe_list;
}

static int tb100_dmx_connect_frontend(struct dmx_demux *demux,
				      struct dmx_frontend *frontend)
{
	struct tb100_demux *tdmx = container_of(demux, struct tb100_demux, dmx);

	if (tdmx->active_fe)
		return -EBUSY;
	if (frontend != &tdmx->hw_fe)
		return -EINVAL;

	tdmx->active_fe = frontend;
	return 0;
}

static int tb100_dmx_disconnect_frontend(struct dmx_demux *demux)
{
	struct tb100_demux *tdmx = container_of(demux, struct tb100_demux, dmx);

	if (!tdmx->active_fe)
		return -EINVAL;

	tdmx->active_fe = NULL;
	return 0;
}

static int tb100_dmx_get_pes_pids(struct dmx_demux *demux, u16 *pids)
{
	memset(pids, 0xff, 5 * sizeof(u16));
	return 0;
}

static int tb100_dmx_ts_set(struct dmx_ts_feed *feed, u16 pid, int ts_type,
                            enum dmx_ts_pes pes_type,
                            size_t circular_buffer_size, struct timespec timeout)
{
        struct tb100_dmx_feed *tfeed = container_of(feed, struct tb100_dmx_feed, ts_feed);

	/*
	 * Original prüft exakt:
	 * circular_buffer_size == 0, timeout == 0 und (ts_type & ~0x4) == 0
	 * (ts_type == TS_PACKET (1) oder TS_DECODER (4))
	 */

        if (circular_buffer_size != 0 || timeout.tv_sec != 0 || timeout.tv_nsec != 0 ||
            (ts_type & ~0x4) != 0)
                return -EINVAL;

	tfeed->pid = pid;
	return tb100_tsm_feed_setpid(tfeed->hw_filter, pid);
}

static int tb100_dmx_ts_start(struct dmx_ts_feed *feed)
{
	struct tb100_dmx_feed *tfeed = container_of(feed, struct tb100_dmx_feed, ts_feed);
	int ret;

	if (!tfeed->hw_filter)
		return -EINVAL;

	ret = tb100_tsm_feed_start(tfeed->hw_filter);
	if (ret < 0)
		return ret;

	tfeed->active = 1;
	return 0;
}

static int tb100_dmx_ts_stop(struct dmx_ts_feed *feed)
{
	struct tb100_dmx_feed *tfeed = container_of(feed, struct tb100_dmx_feed, ts_feed);
	int ret;

	if (!tfeed->hw_filter)
		return -EINVAL;

	ret = tb100_tsm_feed_stop(tfeed->hw_filter);
	if (ret < 0)
		return ret;

	tfeed->active = 0;
	return 0;
}

static int tb100_dmx_allocate_ts_feed(struct dmx_demux *demux,
				      struct dmx_ts_feed **feed,
				      dmx_ts_cb callback)
{
	struct tb100_demux *tdmx = container_of(demux, struct tb100_demux, dmx);
	struct tb100_dmx_feed *tfeed;
	void *hw_filt;

	tfeed = kzalloc(sizeof(*tfeed), GFP_KERNEL);
	if (!tfeed)
		return -ENOMEM;

	hw_filt = tb100_tsm_alloc_feed(tdmx->tsmux_dev,
				       tdmx->tsin_port,
				       tdmx->tsout_port);
	if (IS_ERR(hw_filt)) {
		int err = PTR_ERR(hw_filt);

		kfree(tfeed);
		return err;
	}
	if (!hw_filt) {
		kfree(tfeed);
		return -EBUSY;
	}

	tfeed->parent = tdmx;
	tfeed->hw_filter = hw_filt;
	tfeed->pid = 0xffff;
	tfeed->active = 0;

	tfeed->ts_feed.is_filtering = 0;
	tfeed->ts_feed.parent = demux;
	tfeed->ts_feed.priv = NULL;
	tfeed->ts_feed.set = tb100_dmx_ts_set;
	tfeed->ts_feed.start_filtering = tb100_dmx_ts_start;
	tfeed->ts_feed.stop_filtering = tb100_dmx_ts_stop;

	*feed = &tfeed->ts_feed;
	return 0;
}

static int tb100_dmx_release_ts_feed(struct dmx_demux *demux,
				     struct dmx_ts_feed *feed)
{
	struct tb100_dmx_feed *tfeed = container_of(feed, struct tb100_dmx_feed, ts_feed);

	if (!tfeed)
		return -EINVAL;

	if (tfeed->active)
		tb100_dmx_ts_stop(feed);

	if (tfeed->hw_filter) {
		tb100_tsm_free_feed(tfeed->hw_filter);
		tfeed->hw_filter = NULL;
	}

	kfree(tfeed);
	return 0;
}

static int tb100_dmx_allocate_section_feed(struct dmx_demux *demux,
					   struct dmx_section_feed **feed,
					   dmx_section_cb callback)
{
	return -ENOSYS;
}

static int tb100_dmx_release_section_feed(struct dmx_demux *demux,
					  struct dmx_section_feed *feed)
{
	return -ENOSYS;
}
/*
 * Wird von tb100_adapter.c aufgerufen:
 * tb100_demux_create(priv->dvb_adapter, ts_mux_pdev, wfb_pdev,
 *                    tsin_port, tsin_port + 0x10, tsin_flags,
 *                    tsin_port + 0x10, tsin_port + 0x20);
 */
struct tb100_demux *tb100_demux_create(struct dvb_adapter *adap,
				       struct platform_device *ts_mux_pdev,
				       struct platform_device *wfb_pdev,
				       u32 tsin_port, u32 tsout_port,
				       u8 tsin_flags, u32 param7, u32 param8)
{
	struct tb100_demux *tdmx;
	int ret;

	if (!adap || !ts_mux_pdev)
		return ERR_PTR(-EINVAL);

	tdmx = kzalloc(sizeof(*tdmx), GFP_KERNEL);
	if (!tdmx)
		return ERR_PTR(-ENOMEM);

	tdmx->adap = adap;
	tdmx->tsmux_dev = &ts_mux_pdev->dev;
	tdmx->wfb_dev = wfb_pdev ? &wfb_pdev->dev : NULL;
	tdmx->tsin_port = tsin_port;
	tdmx->tsout_port = tsout_port;
	tdmx->tsin_flags = tsin_flags;
	tdmx->param7 = param7;
	tdmx->param8 = param8;

	INIT_LIST_HEAD(&tdmx->fe_list);

	ret = tb100_tsm_setup_tsin(tdmx->tsmux_dev, tsin_port, tsout_port,
				   0x47, tsin_flags | 0x40);
	if (ret < 0) {
		kfree(tdmx);
		return ERR_PTR(ret);
	}

	tdmx->dmx.capabilities = DMX_TS_FILTERING | DMX_MEMORY_BASED_FILTERING;
	/*tdmx->dmx.filternum = 128;
	tdmx->dmx.feednum = 128;*/
	tdmx->dmx.open = tb100_dmx_open;
	tdmx->dmx.close = tb100_dmx_close;
	tdmx->dmx.write = tb100_dmx_write;
	tdmx->dmx.allocate_ts_feed = tb100_dmx_allocate_ts_feed;
	tdmx->dmx.release_ts_feed = tb100_dmx_release_ts_feed;
	tdmx->dmx.allocate_section_feed = tb100_dmx_allocate_section_feed;
	tdmx->dmx.release_section_feed = tb100_dmx_release_section_feed;
	tdmx->dmx.add_frontend = tb100_dmx_add_frontend;
	tdmx->dmx.remove_frontend = tb100_dmx_remove_frontend;
	tdmx->dmx.get_frontends = tb100_dmx_get_frontends;
	tdmx->dmx.connect_frontend = tb100_dmx_connect_frontend;
	tdmx->dmx.disconnect_frontend = tb100_dmx_disconnect_frontend;
	tdmx->dmx.get_pes_pids = tb100_dmx_get_pes_pids;

	tdmx->hw_fe.source = DMX_FRONTEND_0;
	list_add_tail(&tdmx->hw_fe.connectivity_list, &tdmx->fe_list);

	tdmx->dmxdev.filternum = 128;
	tdmx->dmxdev.demux = &tdmx->dmx;
	tdmx->dmxdev.capabilities = 0;

	ret = dvb_dmxdev_init(&tdmx->dmxdev, adap);
	if (ret < 0) {
		kfree(tdmx);
		return ERR_PTR(ret);
	}

	tdmx->dmx.connect_frontend(&tdmx->dmx, &tdmx->hw_fe);

	dev_info(adap->device, "TB100 DVB Demux registered (tsin=%u -> tsout=0x%x)\n",
		 tsin_port, tsout_port);
	return tdmx;
}
EXPORT_SYMBOL(tb100_demux_create);

void tb100_demux_release(struct tb100_demux *tdmx)
{
	if (IS_ERR_OR_NULL(tdmx))
		return;

	tdmx->dmx.disconnect_frontend(&tdmx->dmx);
	dvb_dmxdev_release(&tdmx->dmxdev);
	kfree(tdmx);
}
EXPORT_SYMBOL(tb100_demux_release);

MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("Abilis TB100 Hardware DVB Demux Driver");
MODULE_AUTHOR("reconstructed");

