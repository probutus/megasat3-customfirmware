#include <linux/module.h>
#include <linux/platform_device.h>
#include <linux/of.h>
#include <linux/of_platform.h>
#include <linux/slab.h>
#include <linux/list.h>
#include <linux/err.h>
#include <linux/fs.h>
#include <linux/file.h>
#include <linux/kthread.h>
#include <linux/delay.h>
#include <linux/mutex.h>
#include <linux/sched.h>
#include <linux/wait.h>
#include <linux/atomic.h>
#include <linux/spinlock.h>
#include <linux/dvb/dmx.h>
#include <asm/uaccess.h>

#include "dvbdev.h"
#include "dvb_demux.h"
#include "dmxdev.h"
#include "dvb_frontend.h"
#include "tb100_dvb.h"

#define LPU_IOC_RESET   0x40044c3d
#define LPU_IOC_GET_CFG 0x80044c3c
#define LPU_IOC_SET_CFG 0x40044c3b

static LIST_HEAD(tb100_adapter_list);
static DEFINE_SPINLOCK(tb100_adapter_list_lock);

struct tb100_adapter_priv {
	struct list_head list;
	struct dvb_adapter *dvb_adapter; /* Offset 0x00 */
	struct tb100_fe_handle *fe_wrap; /* Offset 0x04 */
	struct tb100_demux *demux;       /* Offset 0x08 */
	struct tb100_dvblpu *dvblpu;     /* Offset 0x0c */

	/* Native LPU -> DVR0 Kernel-Brücke */
	struct dvb_device *sec_dev;
	struct dvb_device *dvr_dev;
	struct dvb_device *dmx_dev;
	struct dmxdev *dmxdev;

	struct file_operations orig_dmx_fops;
	struct file_operations wrap_dmx_fops;

	/* Zero-Copy Verschränkung für sec0 */
	struct file_operations orig_sec_fops;
	struct file_operations wrap_sec_fops;
	struct file *active_sec_file;
	atomic_t userspace_zc_active; /* 0 = Kernel-Pump, 1 = Pause angefordert, 2 = Userspace aktiv */
	wait_queue_head_t pump_wq;

	struct mutex pump_lock;
	struct task_struct *pump_task;
};

static long tb100_wrap_dmx_ioctl(struct file *file, unsigned int cmd, unsigned long arg)
{
	struct dmxdev_filter *dmxdevfilter = file ? file->private_data : NULL;
	struct dmxdev *dmxdev = dmxdevfilter ? dmxdevfilter->dev : NULL;
	struct tb100_adapter_priv *priv = NULL;
	struct dvb_device *iter;

	if (dmxdev && dmxdev->dvbdev && dmxdev->dvbdev->adapter) {
		list_for_each_entry(iter, &dmxdev->dvbdev->adapter->device_list, list_head) {
			if (iter->type == DVB_DEVICE_DEMUX && iter->fops) {
				priv = container_of(iter->fops, struct tb100_adapter_priv, wrap_dmx_fops);
				break;
			}
		}
	}

	if (!priv || !priv->orig_dmx_fops.unlocked_ioctl) {
		pr_err("tb100_adapter: wrap_dmx_ioctl: missing priv or orig unlocked_ioctl\n");
		return -ENODEV;
	}

	if (cmd == DMX_SET_PES_FILTER && arg) {
		struct dmx_pes_filter_params *p = (struct dmx_pes_filter_params *)arg;
		long ret;

		p->input = DMX_IN_FRONTEND;
		p->output = DMX_OUT_DECODER;
		p->pes_type = DMX_PES_OTHER;
		p->flags = DMX_IMMEDIATE_START;

		ret = priv->orig_dmx_fops.unlocked_ioctl(file, cmd, arg);
		if (ret == 0 && dmxdevfilter)
			dmxdevfilter->params.pes.output = DMX_OUT_TS_TAP;
		else if (ret < 0)
			pr_err("tb100_adapter: DMX_SET_PES_FILTER(pid=%u) failed: %ld\n", p->pid, ret);
		return ret;
	}

	return priv->orig_dmx_fops.unlocked_ioctl(file, cmd, arg);
}

static int tb100_wrap_sec_open(struct inode *inode, struct file *file)
{
	struct dvb_device *dvbdev = file->private_data;
	struct tb100_adapter_priv *priv;
	int ret;

	if (!dvbdev || !dvbdev->fops)
		return -ENODEV;

	priv = container_of(dvbdev->fops, struct tb100_adapter_priv, wrap_sec_fops);

	/* 1. Pump-Thread anweisen, seinen internen LPU-Kontext freizugeben */
	if (atomic_cmpxchg(&priv->userspace_zc_active, 0, 1) != 0)
		return -EBUSY;

	wake_up_interruptible(&priv->pump_wq);

	/* 2. Warten, bis der Pump-Thread orig_sec_fops.release() abgeschlossen hat */
	if (!wait_event_timeout(priv->pump_wq,
				atomic_read(&priv->userspace_zc_active) == 2,
				msecs_to_jiffies(1000))) {
		pr_err("tb100_adapter[%d]: timeout waiting for pump thread release (state=%d)\n",
		       priv->dvb_adapter ? priv->dvb_adapter->num : -1,
		       atomic_read(&priv->userspace_zc_active));
		atomic_set(&priv->userspace_zc_active, 0);
		wake_up_interruptible(&priv->pump_wq);
		return -EBUSY;
	}

	/* 3. Reguläres open() des LPU-Treibers für Userspace aufrufen */
	ret = priv->orig_sec_fops.open(inode, file);
	if (ret < 0) {
		pr_err("tb100_adapter[%d]: orig_sec_fops.open failed: %d\n",
		       priv->dvb_adapter ? priv->dvb_adapter->num : -1, ret);
		atomic_set(&priv->userspace_zc_active, 0);
		wake_up_interruptible(&priv->pump_wq);
		return ret;
	}

	priv->active_sec_file = file;
	pr_info("tb100_adapter[%d]: sec0 handed over to userspace Zero-Copy\n",
		priv->dvb_adapter->num);
	return 0;
}

static int tb100_wrap_sec_release(struct inode *inode, struct file *file)
{
	struct tb100_adapter_priv *priv = NULL, *iter;
	unsigned long flags;
	int ret = 0;

	spin_lock_irqsave(&tb100_adapter_list_lock, flags);
	list_for_each_entry(iter, &tb100_adapter_list, list) {
		if (iter->active_sec_file == file) {
			priv = iter;
			priv->active_sec_file = NULL;
			break;
		}
	}
	spin_unlock_irqrestore(&tb100_adapter_list_lock, flags);

	if (priv && priv->orig_sec_fops.release)
		ret = priv->orig_sec_fops.release(inode, file);

	if (priv) {
		pr_info("tb100_adapter[%d]: sec0 released by userspace, resuming kernel pump\n",
			priv->dvb_adapter->num);
		atomic_set(&priv->userspace_zc_active, 0);
		wake_up_interruptible(&priv->pump_wq);
	}

	return ret;
}
static int tb100_open_lpu_internal(struct tb100_adapter_priv *priv, struct file *dummy_file)
{
	mm_segment_t old_fs;
	u32 val = 0;
	int ret;
	int adap_num = priv->dvb_adapter ? priv->dvb_adapter->num : -1;

	if (!priv->sec_dev || !priv->orig_sec_fops.open)
		return -ENODEV;

	memset(dummy_file, 0, sizeof(*dummy_file));
	dummy_file->f_flags = O_RDONLY | O_NONBLOCK;
	dummy_file->private_data = priv->sec_dev;

	ret = priv->orig_sec_fops.open(NULL, dummy_file);
	if (ret < 0)
		return ret;

	if (priv->orig_sec_fops.unlocked_ioctl) {
		long r1, r2, r3;

		old_fs = get_fs();
		set_fs(KERNEL_DS);
		val = 0;
		r1 = priv->orig_sec_fops.unlocked_ioctl(dummy_file, LPU_IOC_RESET, 0);
		r2 = priv->orig_sec_fops.unlocked_ioctl(dummy_file, LPU_IOC_GET_CFG, (unsigned long)&val);
		r3 = priv->orig_sec_fops.unlocked_ioctl(dummy_file, LPU_IOC_SET_CFG, 0);
		set_fs(old_fs);

		pr_info("tb100_adapter[%d]: LPU internal init: reset=%ld get_cfg=%ld (val=0x%x) set_cfg=%ld\n",
			adap_num, r1, r2, val, r3);
	}

	return 0;
}

static void tb100_close_lpu_internal(struct tb100_adapter_priv *priv, struct file *dummy_file)
{
	if (priv->orig_sec_fops.release)
		priv->orig_sec_fops.release(NULL, dummy_file);
	memset(dummy_file, 0, sizeof(*dummy_file));
}

static int tb100_lpu_pump_fn(void *data)
{
	struct tb100_adapter_priv *priv = data;
	struct file dummy_file;
	bool lpu_open = false;
	struct sched_param param = { .sched_priority = 10 };
	u8 *buf;
	mm_segment_t old_fs;
	loff_t pos = 0;
	int adap_num = priv->dvb_adapter ? priv->dvb_adapter->num : -1;

	sched_setscheduler(current, SCHED_FIFO, &param);

	pr_info("tb100_adapter[%d]: LPU pump thread starting...\n", adap_num);

	buf = kmalloc(188 * 348, GFP_KERNEL);
	if (!buf) {
		pr_err("tb100_adapter[%d]: kmalloc failed for LPU buffer\n", adap_num);
		return -ENOMEM;
	}

	while (!kthread_should_stop()) {
		ssize_t n;

		/* 1. Prüfen, ob Userspace (minisatip) Zero-Copy angefordert hat */
		if (atomic_read(&priv->userspace_zc_active) == 1) {
			if (lpu_open) {
				tb100_close_lpu_internal(priv, &dummy_file);
				lpu_open = false;
			}
			atomic_set(&priv->userspace_zc_active, 2);
			wake_up_interruptible(&priv->pump_wq);

			wait_event_interruptible(priv->pump_wq,
				atomic_read(&priv->userspace_zc_active) == 0 || kthread_should_stop());
			continue;
		}

		/* 2. Internes LPU-Handle öffnen, falls noch nicht aktiv */
		if (!lpu_open) {
			if (tb100_open_lpu_internal(priv, &dummy_file) == 0) {
				lpu_open = true;
			} else {
				wait_event_interruptible_timeout(priv->pump_wq,
					atomic_read(&priv->userspace_zc_active) != 0 || kthread_should_stop(),
					msecs_to_jiffies(50));
				continue;
			}
		}

		/* 3. Regulärer LPU -> DVR0 Pump-Betrieb */
		old_fs = get_fs();
		set_fs(KERNEL_DS);
		n = priv->orig_sec_fops.read(&dummy_file, (char __user *)buf, 188 * 348, &pos);
		set_fs(old_fs);

		if (n >= 188) {
			size_t offset = 0;
			n -= (n % 188);

			while (offset < n && !kthread_should_stop() &&
			       atomic_read(&priv->userspace_zc_active) == 0) {
				ssize_t free_sp, to_write = 0;

				if (!priv->dmxdev || !priv->dmxdev->dvr_buffer.data)
					break;

				spin_lock_irq(&priv->dmxdev->lock);
				free_sp = dvb_ringbuffer_free(&priv->dmxdev->dvr_buffer);
				free_sp -= (free_sp % 188);
				to_write = min_t(ssize_t, n - offset, free_sp);

				if (to_write >= 188) {
					dvb_ringbuffer_write(&priv->dmxdev->dvr_buffer,
							     buf + offset, to_write);
					offset += to_write;
				}
				spin_unlock_irq(&priv->dmxdev->lock);

				if (to_write >= 188) {
					wake_up_interruptible(&priv->dmxdev->dvr_buffer.queue);
				} else {
					wait_event_interruptible_timeout(
						priv->dmxdev->dvr_buffer.queue,
						dvb_ringbuffer_free(&priv->dmxdev->dvr_buffer) >= (188 * 64) ||
						atomic_read(&priv->userspace_zc_active) != 0 ||
						kthread_should_stop(),
						msecs_to_jiffies(5));
				}
			}

			if (n < (188 * 174) && atomic_read(&priv->userspace_zc_active) == 0) {
				wait_event_interruptible_timeout(priv->pump_wq,
					atomic_read(&priv->userspace_zc_active) != 0 || kthread_should_stop(),
					msecs_to_jiffies(3));
			}

		} else if (n == -EAGAIN || n == -EWOULDBLOCK || n == 0) {
			wait_event_interruptible_timeout(priv->pump_wq,
				atomic_read(&priv->userspace_zc_active) != 0 || kthread_should_stop(),
				msecs_to_jiffies(4));
		} else {
			if (n != -ERESTARTSYS && n != -EINTR) {
				pr_err_ratelimited("tb100_adapter[%d]: LPU read error: %zd\n",
						   adap_num, n);
				wait_event_interruptible_timeout(priv->pump_wq,
					atomic_read(&priv->userspace_zc_active) != 0 || kthread_should_stop(),
					msecs_to_jiffies(20));
			}
		}
	}

	if (lpu_open)
		tb100_close_lpu_internal(priv, &dummy_file);
	kfree(buf);
	pr_info("tb100_adapter[%d]: LPU pump thread stopped cleanly\n", adap_num);
	return 0;
}

struct tb100_fe_handle *tb100_adapter_register_frontend(struct device *dev,
                                                        struct device_node *np,
                                                        struct dvb_adapter *dvb_adap)
{
	struct tb100_fe_handle *fe_wrap;
	int ret;

	fe_wrap = tb100_attach_fe_children(NULL, np, dev);
	if (!fe_wrap) {
		ret = -ENXIO;
		goto err_msg;
	}

	if (!IS_ERR(fe_wrap)) {
		if (!fe_wrap->fe) {
			ret = -ENXIO;
			goto err_detach_wrap;
		}
		ret = dvb_register_frontend(dvb_adap, fe_wrap->fe);
		if (ret >= 0)
			return fe_wrap;

		dvb_frontend_detach(fe_wrap->fe);
err_detach_wrap:
		tb100_detach_fe_and_children(fe_wrap);
	} else {
		ret = PTR_ERR(fe_wrap);
	}

err_msg:
	dev_err(dev, "Frontend creation failed.\n");
	return ERR_PTR(ret);
}
EXPORT_SYMBOL(tb100_adapter_register_frontend);
static int tb100_adapter_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct device_node *np = dev->of_node;
	struct device_node *child_np;
	struct platform_device *ts_mux_pdev, *wfb_pdev, *sp_pdev;
	struct tb100_adapter_priv *priv;
	struct tb100_fe_handle *fe_wrap;
	struct list_head *pos, *tmp;
	u32 tsin_port;
	u32 phandle;
	u8 tsin_flags = 0;
	short adapter_nums[2] = { 0, -1 };
	int ret;

	if (!np)
		return -EINVAL;

	ret = of_property_read_u32(np, "tsin-port", &tsin_port);
	if (ret)
		return ret;

	ret = of_property_read_u32(np, "adapter-ts-mux", &phandle);
	if (ret)
		return ret;
	child_np = of_find_node_by_phandle(phandle);
	if (!child_np)
		return -EINVAL;
	ts_mux_pdev = of_find_device_by_node(child_np);
	of_node_put(child_np);
	if (!ts_mux_pdev)
		return -EINVAL;

	ret = of_property_read_u32(np, "adapter-wfb", &phandle);
	if (ret)
		return ret;
	child_np = of_find_node_by_phandle(phandle);
	if (!child_np)
		return -EINVAL;
	wfb_pdev = of_find_device_by_node(child_np);
	of_node_put(child_np);
	if (!wfb_pdev)
		return -EINVAL;

	ret = of_property_read_u32(np, "adapter-stream-proc", &phandle);
	if (ret)
		return ret;
	child_np = of_find_node_by_phandle(phandle);
	if (!child_np)
		return -EINVAL;
	sp_pdev = of_find_device_by_node(child_np);
	of_node_put(child_np);
	if (!sp_pdev)
		return -EINVAL;

	if (of_find_property(np, "tsin-parallel", NULL))
		tsin_flags |= 0x01;
	if (of_find_property(np, "tsin-clk-falling", NULL))
		tsin_flags |= 0x02;
	if (of_find_property(np, "tsin-lsb-first", NULL))
		tsin_flags |= 0x04;

	priv = kzalloc(sizeof(*priv), GFP_KERNEL);
	if (!priv)
		return -ENOMEM;

	mutex_init(&priv->pump_lock);
	init_waitqueue_head(&priv->pump_wq);
	atomic_set(&priv->userspace_zc_active, 0);
	platform_set_drvdata(pdev, priv);

	priv->dvb_adapter = kzalloc(sizeof(*priv->dvb_adapter), GFP_KERNEL);
	if (!priv->dvb_adapter) {
		ret = -ENOMEM;
		goto err_free_priv;
	}

	adapter_nums[0] = (short)tsin_port;
	ret = dvb_register_adapter(priv->dvb_adapter,
	                           "Abilis TB100 DVB framework",
	                           THIS_MODULE, dev, adapter_nums);
	if (ret < 0)
		goto err_free_adapter;

	fe_wrap = tb100_attach_fe_children(NULL, np, dev);
	if (!fe_wrap) {
		ret = -ENXIO;
		dev_err(dev, "Frontend creation failed.\n");
		priv->fe_wrap = ERR_PTR(ret);
	} else if (!IS_ERR(fe_wrap)) {
		if (!fe_wrap->fe) {
			ret = -ENXIO;
			goto err_detach_wrap;
		}
		ret = dvb_register_frontend(priv->dvb_adapter, fe_wrap->fe);
		if (ret < 0) {
			dvb_frontend_detach(fe_wrap->fe);
err_detach_wrap:
			tb100_detach_fe_and_children(fe_wrap);
			dev_err(dev, "Frontend creation failed.\n");
			priv->fe_wrap = ERR_PTR(ret);
			goto err_unreg_adapter;
		}
		priv->fe_wrap = fe_wrap;
	} else {
		ret = PTR_ERR(fe_wrap);
		tb100_detach_fe_and_children(fe_wrap);
		dev_err(dev, "Frontend creation failed.\n");
		priv->fe_wrap = fe_wrap;
		goto err_unreg_adapter;
	}

	priv->demux = tb100_demux_create(priv->dvb_adapter, ts_mux_pdev, wfb_pdev,
	                                 tsin_port, tsin_port + 0x10, tsin_flags,
	                                 tsin_port + 0x10, tsin_port + 0x20);
	if (IS_ERR(priv->demux)) {
		ret = PTR_ERR(priv->demux);
		goto err_cleanup_devices;
	}

	priv->dvblpu = tb100_dvblpu_create(priv->dvb_adapter, sp_pdev,
	                                   tsin_port + 0x10, tsin_port + 0x10);
	if (!priv->dvblpu) {
		ret = -ENODEV;
		tb100_demux_release(priv->demux);
		goto err_cleanup_devices;
	}

	{
		struct dvb_device *dvbdev;

		list_for_each_entry(dvbdev, &priv->dvb_adapter->device_list, list_head) {
			if (dvbdev->type == DVB_DEVICE_SEC)
				priv->sec_dev = dvbdev;
			else if (dvbdev->type == DVB_DEVICE_DVR)
				priv->dvr_dev = dvbdev;
			else if (dvbdev->type == DVB_DEVICE_DEMUX)
				priv->dmx_dev = dvbdev;
		}

		if (priv->dmx_dev && priv->dmx_dev->fops) {
			priv->orig_dmx_fops = *priv->dmx_dev->fops;
			priv->wrap_dmx_fops = *priv->dmx_dev->fops;
			priv->wrap_dmx_fops.unlocked_ioctl = tb100_wrap_dmx_ioctl;
			priv->dmx_dev->fops = &priv->wrap_dmx_fops;
		}

		if (priv->sec_dev && priv->sec_dev->fops) {
			priv->orig_sec_fops = *priv->sec_dev->fops;
			priv->wrap_sec_fops = *priv->sec_dev->fops;
			priv->wrap_sec_fops.open = tb100_wrap_sec_open;
			priv->wrap_sec_fops.release = tb100_wrap_sec_release;
			priv->sec_dev->fops = &priv->wrap_sec_fops;
		}

		spin_lock(&tb100_adapter_list_lock);
		list_add(&priv->list, &tb100_adapter_list);
		spin_unlock(&tb100_adapter_list_lock);

		if (priv->sec_dev && priv->dvr_dev) {
			priv->dmxdev = priv->dvr_dev->priv;
			priv->pump_task = kthread_run(tb100_lpu_pump_fn, priv,
			                              "tb100_lpu_%d", priv->dvb_adapter->num);
			if (IS_ERR(priv->pump_task)) {
				pr_err("tb100_adapter: kthread_run failed for adapter %d\n",
				       priv->dvb_adapter->num);
				priv->pump_task = NULL;
			} else {
				dev_info(dev, "Adapter %d: native LPU -> dvr0 kernel pump active (Zero-Copy interlock v2)\n",
				         priv->dvb_adapter->num);
			}
		}
	}

	return 0;

err_cleanup_devices:
	list_for_each_safe(pos, tmp, &priv->dvb_adapter->device_list) {
		struct dvb_device *dvbdev = list_entry(pos, struct dvb_device, list_head);
		if (dvbdev->type == DVB_DEVICE_FRONTEND) {
			dvb_unregister_frontend(dvbdev->priv);
			dvb_frontend_detach(dvbdev->priv);
			if (priv->fe_wrap) {
				tb100_detach_fe_and_children(priv->fe_wrap);
				priv->fe_wrap = NULL;
			}
		}
	}

err_unreg_adapter:
	dvb_unregister_adapter(priv->dvb_adapter);
err_free_adapter:
	kfree(priv->dvb_adapter);
err_free_priv:
	kfree(priv);
	platform_set_drvdata(pdev, NULL);
	return ret;
}

static int tb100_adapter_remove(struct platform_device *pdev)
{
	struct tb100_adapter_priv *priv = platform_get_drvdata(pdev);
	struct list_head *pos, *tmp;
	unsigned long flags;

	if (!priv)
		return 0;

	spin_lock_irqsave(&tb100_adapter_list_lock, flags);
	list_del(&priv->list);
	spin_unlock_irqrestore(&tb100_adapter_list_lock, flags);

	if (priv->pump_task) {
		wake_up_interruptible(&priv->pump_wq);
		send_sig(SIGKILL, priv->pump_task, 1);
		kthread_stop(priv->pump_task);
		priv->pump_task = NULL;
	}

	tb100_demux_release(priv->demux);
	tb100_dvblpu_destroy(priv->dvblpu);

	list_for_each_safe(pos, tmp, &priv->dvb_adapter->device_list) {
		struct dvb_device *dvbdev = list_entry(pos, struct dvb_device, list_head);
		if (dvbdev->type == DVB_DEVICE_FRONTEND) {
			dvb_unregister_frontend(dvbdev->priv);
			dvb_frontend_detach(dvbdev->priv);
			if (priv->fe_wrap) {
				tb100_detach_fe_and_children(priv->fe_wrap);
				priv->fe_wrap = NULL;
			}
		}
	}

	dvb_unregister_adapter(priv->dvb_adapter);
	kfree(priv->dvb_adapter);
	kfree(priv);
	platform_set_drvdata(pdev, NULL);

	return 0;
}

static const struct of_device_id tb100_adapter_dt_ids[] = {
	{ .compatible = "abilis,tb100-dvb-adapter" },
	{ /* sentinel */ }
};
MODULE_DEVICE_TABLE(of, tb100_adapter_dt_ids);

static struct platform_driver tb100_adapter_plat_driver = {
	.probe  = tb100_adapter_probe,
	.remove = tb100_adapter_remove,
	.driver = {
		.name           = "tb100_adapter",
		.owner          = THIS_MODULE,
		.of_match_table = tb100_adapter_dt_ids,
	},
};

module_platform_driver(tb100_adapter_plat_driver);

MODULE_VERSION("0.2.8");
MODULE_DESCRIPTION("Generic DVB framework adapter driver with native LPU->DVR pump & Zero-Copy interlock for Abilis TB100.");
MODULE_AUTHOR("Christian Ruppert <christian.ruppert@abilis.com>");
MODULE_LICENSE("GPL");

