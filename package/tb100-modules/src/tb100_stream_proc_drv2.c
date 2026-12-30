// SPDX-License-Identifier: GPL-2.0
/*
 * Abilis TB100 ARC600 Stream Processor Driver (tb100_streamproc.c)
 * Kompatibel mit dem originalen tb100_lpu.ko Zero-Copy-Protokoll
 */

#include <linux/module.h>
#include <linux/platform_device.h>
#include <linux/of.h>
#include <linux/io.h>
#include <linux/interrupt.h>
#include <linux/firmware.h>
#include <linux/mutex.h>
#include <linux/spinlock.h>
#include <linux/completion.h>
#include <linux/delay.h>
#include <linux/version.h>
#include <linux/ctype.h>
#include <linux/slab.h>

#define DRIVER_NAME		"tb100-streamproc"
#define TB100_SP_FW_NAME	"tb100_sp_fw.hex"

/* Shared DRAM & interner SRAM des ARC600 (0xC0000000 - 0xC000FFFF) */
#define SHARED_DRAM_PHYS	0xC0000000
#define SHARED_DRAM_SIZE	0x10000
#define SRAM_POOL_OFFSET	0x8000
#define SRAM_POOL_SIZE		0x8000

/* IPC / Mailbox Offsets */
#define IPC_RX_CTRL_OFF		0x00
#define IPC_RX_MASK_OFF		0x08
#define IPC_RX_IRQ_OFF		0x18

#define MBOX_IN_OFFSET		0x000
#define MBOX_OUT_OFFSET		0x100
#define MBOX_IRQ_ACK_OFF	0x004
#define MBOX_EVENT_RING_OFF	0x004

#define MAX_ZC_SESSIONS		9
#define ZC_START_THRESHOLD	16	/* 0x10 LLIs vor Hardware-Trigger */

#if LINUX_VERSION_CODE < KERNEL_VERSION(3, 13, 0)
#define reinit_completion(x)	INIT_COMPLETION(*(x))
#endif

enum tb100_sp_cmd {
	CMD_GET_FW_INFO		= 1,
	CMD_GET_SP_STATE	= 2,
	CMD_CREATE_SESSION	= 3,
	CMD_DELETE_SESSION	= 4,
	CMD_ADD_FILTER		= 5,
	CMD_DELETE_FILTER	= 6,
	CMD_SET_SESSION_DATA	= 7,
	CMD_START_SESSION	= 8,
	CMD_STOP_SESSION	= 9,
	CMD_CREATE_ZC_SESSION	= 0x0a,
	CMD_ADD_ZC_LLIS_REQ	= 0x0b,
	CMD_GET_SESSION_DATA	= 0x0c,
	CMD_QUERY_ZC_DMA_REQ	= 0x0d,
};

struct sp_mbox_req {
	u16 cmd_id;
	u16 arg_len;
	u8 payload[252];
} __packed;

struct sp_mbox_resp {
	u16 cmd_id;
	u16 status_len;
	s32 ret_code;
	u8 out_data[248];
} __packed;

struct sp_create_session_arg {
	u16 field0;
	u16 field1;
	u32 field2;
	u32 field3;
} __packed;

struct sp_add_filter_arg {
	u8 session_id;
	u8 filter_type;
	u16 pid;
	u16 field4;
	u16 field6;
} __packed;

struct sp_delete_filter_arg {
	u8 session_id;
	u8 filter_id;
} __packed;

struct sp_state {
	s32 ret_code;
	u32 word0;
	u16 half0;
	u16 half1;
	u32 word1;
	u16 half2;
	u16 half3;
	u32 word2;
	u16 half4;
	u16 half5;
	u32 word3;
	u16 half6;
	u16 half7;
	u32 word4;
	u16 half8;
	u16 half9;
	u32 word5;
	u16 half10;
	u16 half11;
	u32 word6;
	u16 half12;
	u16 half13;
	u32 word7;
	u16 half14;
	u16 half15;
	u32 word8;
} __packed;

struct sp_event {
	u32 type;
	u32 session_id;
	u32 data[6];
} __packed;

/* 16-Byte Hardware DMA Linked-List-Item (LLI) im ARC600 SRAM */
struct sp_hw_lli {
	u32 dma_addr;		/* +0x00: physische Zieladresse der DMA-Page */
	u32 next_lli_phys;	/* +0x04: physische SRAM-Adresse des nächsten LLI */
	u32 ctrl;		/* +0x08: (pages << 12) | 0x4b8 | chain_bit (0x1) */
	u32 status;		/* +0x0c: Status-Flags (Bit 0x8 = DMA fertig) */
} __packed;

/* Verwaltung pro Zero-Copy-Session (0..8) */
struct sp_zc_session {
	u32 running;		/* +0x00: Hardware-DMA-Kette aktiv */
	u32 queued;		/* +0x04: Anzahl bisher eingereihter LLIs */
	u32 active;		/* +0x08: Session-Ring allokiert (1 = aktiv) */
	u32 base_phys;		/* +0x0c: Physische Startadresse im SRAM */
	u32 last_phys;		/* +0x10: Physische Adresse des letzten LLI */
	u32 wr_phys;		/* +0x14: Aktueller Schreib-Pointer im SRAM */
	u32 count;		/* Anzahl LLIs im Ring */
	void *event_cb;		/* Optionaler Callback aus create_zc_session */
};

/* Event-Ring im Shared DRAM (+0x004) */
struct tb100_event_ring {
	u8 head;		/* +0 */
	u8 head_hi;		/* +1 */
	u8 tail;		/* +2 */
	u8 tail_hi;		/* +3 */
	u8 data[252];		/* Events ab +4 */
} __packed;

typedef void (*tb100_sp_event_cb)(void *priv, struct sp_event *ev);

struct tb100_sp_dev {
	struct device *dev;
	void __iomem *mbox;
	void __iomem *sp_iccm;
	void __iomem *cpuctrl;
	void __iomem *ipc_base;
	void __iomem *shared_dram;
	void __iomem *mbox_irq;

	int cmd_irq;
	int event_irq;

	struct mutex mbox_lock;
	struct completion cmd_done;
	bool firmware_loaded;

	tb100_sp_event_cb event_handler;
	void *event_priv;
	struct mutex event_lock;

	spinlock_t sram_lock;
	u32 sram_next_off;
	struct sp_zc_session zc[MAX_ZC_SESSIONS];
};

static struct tb100_sp_dev *g_sp_dev;
static struct tb100_event_ring __iomem *g_event_ring;

static bool enable_event_irq = true;
module_param(enable_event_irq, bool, 0644);
MODULE_PARM_DESC(enable_event_irq, "Register event IRQ (default: true)");

static inline struct tb100_sp_dev *sp_resolve_dev(void *dev_arg)
{
	struct device *dev = dev_arg;

	if (dev) {
		struct tb100_sp_dev *sp = dev_get_drvdata(dev);
		if (sp)
			return sp;
	}
	return g_sp_dev;
}

static inline void __iomem *sp_sram_phys_to_virt(struct tb100_sp_dev *sp, u32 phys)
{
	if (!sp || !sp->shared_dram)
		return NULL;
	if (phys < SHARED_DRAM_PHYS || phys >= SHARED_DRAM_PHYS + SHARED_DRAM_SIZE)
		return NULL;
	return sp->shared_dram + (phys - SHARED_DRAM_PHYS);
}

/* Einfacher Linear-Allocator im SRAM (0xC0008000 - 0xC000FFFF) */
static u32 sp_sram_alloc_phys(struct tb100_sp_dev *sp, u32 bytes)
{
	unsigned long flags;
	u32 aligned = ALIGN(bytes, 16);
	u32 phys = 0;

	spin_lock_irqsave(&sp->sram_lock, flags);
	if (sp->sram_next_off + aligned <= SRAM_POOL_SIZE) {
		phys = SHARED_DRAM_PHYS + SRAM_POOL_OFFSET + sp->sram_next_off;
		sp->sram_next_off += aligned;
	}
	spin_unlock_irqrestore(&sp->sram_lock, flags);

	return phys;
}

/* Baut die zirkuläre 16-Byte LLI-Verkettung im SRAM auf (wie sp_ll_construct) */
static void sp_ll_construct(struct tb100_sp_dev *sp, u32 base_phys, u32 count)
{
	u32 i;

	for (i = 0; i < count; i++) {
		u32 cur_phys = base_phys + i * sizeof(struct sp_hw_lli);
		u32 next_phys = (i + 1 < count) ? (cur_phys + sizeof(struct sp_hw_lli)) : base_phys;
		void __iomem *lli = sp_sram_phys_to_virt(sp, cur_phys);

		if (!lli)
			continue;
		writel(0, lli + 0x00);
		writel(next_phys, lli + 0x04);
		writel(0, lli + 0x08);
		writel(0, lli + 0x0c);
	}
	wmb();
}
static const char *cmd_name(u16 cmd)
{
	switch (cmd) {
	case CMD_GET_FW_INFO:		return "GET_FW_INFO";
	case CMD_GET_SP_STATE:		return "GET_SP_STATE";
	case CMD_CREATE_SESSION:	return "CREATE_SESSION";
	case CMD_DELETE_SESSION:	return "DELETE_SESSION";
	case CMD_ADD_FILTER:		return "ADD_FILTER";
	case CMD_DELETE_FILTER:		return "DELETE_FILTER";
	case CMD_SET_SESSION_DATA:	return "SET_SESSION_DATA";
	case CMD_START_SESSION:		return "START_SESSION";
	case CMD_STOP_SESSION:		return "STOP_SESSION";
	case CMD_CREATE_ZC_SESSION:	return "CREATE_ZC_SESSION";
	case CMD_ADD_ZC_LLIS_REQ:	return "ADD_ZC_LLIS_REQ";
	case CMD_GET_SESSION_DATA:	return "GET_SESSION_DATA";
	case CMD_QUERY_ZC_DMA_REQ:	return "QUERY_ZC_DMA_REQ";
	default:			return "UNKNOWN";
	}
}

static int hex_nibble(char c)
{
	if (c >= '0' && c <= '9')
		return c - '0';
	if (c >= 'A' && c <= 'F')
		return c - 'A' + 10;
	if (c >= 'a' && c <= 'f')
		return c - 'a' + 10;
	return -1;
}

static int parse_hex_byte(const char *p)
{
	int hi = hex_nibble(p[0]);
	int lo = hex_nibble(p[1]);

	if (hi < 0 || lo < 0)
		return -1;
	return (hi << 4) | lo;
}

static int load_intel_hex(struct tb100_sp_dev *sp, const u8 *data, size_t size)
{
	const char *p = (const char *)data;
	const char *end = p + size;
	u32 ext_linear = 0;
	u32 bytes_written = 0;
	int records = 0;

	while (p < end) {
		char line[512];
		int len, i, type;
		u32 addr;
		const char *lp = p;

		while (lp < end && (*lp == '\r' || *lp == '\n' || *lp == ' ' || *lp == '\t'))
			lp++;
		if (lp >= end)
			break;
		if (*lp != ':')
			return -EINVAL;
		lp++;

		i = 0;
		while (lp < end && *lp != '\r' && *lp != '\n' && i < (int)sizeof(line) - 1)
			line[i++] = *lp++;
		line[i] = 0;
		p = lp;

		if (i < 10)
			continue;

		len = parse_hex_byte(line);
		if (len < 0)
			return -EINVAL;

		addr = (parse_hex_byte(line + 2) << 8) | parse_hex_byte(line + 4);
		type = parse_hex_byte(line + 6);
		records++;

		if (type == 0x00) {
			u32 dest = (ext_linear << 16) | addr;

			if (dest + len > 0x10000)
				return -EINVAL;
			for (i = 0; i < len; i++) {
				int b = parse_hex_byte(line + 8 + i * 2);
				if (b < 0)
					return -EINVAL;
				writeb(b, sp->sp_iccm + dest + i);
				bytes_written++;
			}
		} else if (type == 0x02) {
			ext_linear = ((parse_hex_byte(line + 8) << 8) |
				      parse_hex_byte(line + 10)) << 4;
		} else if (type == 0x04) {
			ext_linear = (parse_hex_byte(line + 8) << 8) |
				     parse_hex_byte(line + 10);
		} else if (type == 0x01) {
			break;
		}
	}

	wmb();
	dev_info(sp->dev, "HEX load finished: %u bytes from %d records\n",
		 bytes_written, records);
	return bytes_written ? 0 : -EINVAL;
}

int tb100_sp_send_cmd(u16 cmd_id, const void *in_data, u16 arg_len,
		      void *out_data, u16 *out_len)
{
	struct tb100_sp_dev *sp = g_sp_dev;
	struct sp_mbox_req req;
	struct sp_mbox_resp resp;
	unsigned long timeout;
	int ret = 0;

	if (!sp || !sp->firmware_loaded)
		return -ENODEV;
	if (arg_len > sizeof(req.payload))
		return -EINVAL;

	mutex_lock(&sp->mbox_lock);

	memset(&req, 0, sizeof(req));
	req.cmd_id = cmd_id;
	req.arg_len = arg_len;
	if (in_data && arg_len > 0)
		memcpy(req.payload, in_data, arg_len);

	memcpy_toio(sp->mbox + MBOX_IN_OFFSET, &req, 4 + arg_len);
	wmb();

	reinit_completion(&sp->cmd_done);
	writel(0x10, sp->ipc_base + IPC_RX_IRQ_OFF);

	timeout = wait_for_completion_timeout(&sp->cmd_done, msecs_to_jiffies(2000));
	if (timeout == 0) {
		dev_err(sp->dev, "IPC timeout for %s\n", cmd_name(cmd_id));
		ret = -ETIMEDOUT;
		goto out;
	}

	memcpy_fromio(&resp, sp->mbox + MBOX_OUT_OFFSET, sizeof(resp));

	if (resp.cmd_id != cmd_id) {
		ret = -EIO;
		goto out;
	}
	if (resp.ret_code < 0) {
		ret = resp.ret_code;
		goto out;
	}

	if (out_data && out_len) {
		u16 copy_len = min_t(u16, *out_len, resp.status_len);
		if (copy_len > 0)
			memcpy(out_data, resp.out_data, copy_len);
		*out_len = copy_len;
	}

out:
	mutex_unlock(&sp->mbox_lock);
	return ret;
}
EXPORT_SYMBOL(tb100_sp_send_cmd);

static irqreturn_t tb100_sp_cmd_irq(int irq, void *dev_id)
{
	struct tb100_sp_dev *sp = dev_id;

	if (sp->mbox_irq)
		writel(0x1, sp->mbox_irq + MBOX_IRQ_ACK_OFF);
	complete(&sp->cmd_done);
	return IRQ_HANDLED;
}

static irqreturn_t tb100_sp_event_irq(int irq, void *dev_id)
{
	struct tb100_sp_dev *sp = dev_id;
	struct sp_event ev;
	u8 head, tail, type, payload_len;
	int count = 0;

	if (!g_event_ring)
		return IRQ_HANDLED;

	rmb();
	head = readb(&g_event_ring->head);
	tail = readb(&g_event_ring->tail);

	while (head != tail && count < 32) {
		type = readb(&g_event_ring->data[head]);
		payload_len = readb(&g_event_ring->data[(head + 1) & 0xff]);

		if (type == 1) {
			u8 i;
			u8 max_copy = min_t(u8, payload_len, (u8)sizeof(ev.data));
			u8 *ev_bytes = (u8 *)ev.data;

			ev.type = type;
			ev.session_id = 0;
			memset(ev.data, 0, sizeof(ev.data));

			for (i = 0; i < max_copy; i++)
				ev_bytes[i] = readb(&g_event_ring->data[(head + 2 + i) & 0xff]);

			mutex_lock(&sp->event_lock);
			if (sp->event_handler)
				sp->event_handler(sp->event_priv, &ev);
			mutex_unlock(&sp->event_lock);
		}

		/* Korrektes Weiterschalten: 1 Byte type + 1 Byte len + payload_len */
		head = (head + 2 + payload_len) & 0xff;
		writeb(head, &g_event_ring->head);
		count++;
	}

	wmb();
	if (sp->mbox_irq)
		writel(0x1, sp->mbox_irq + MBOX_IRQ_ACK_OFF);

	return IRQ_HANDLED;
}
/* -------------------------------------------------------------------------
 * Exported Standard-Session & Filter API (Originalsignaturen mit dev_arg)
 * ------------------------------------------------------------------------- */

int tb100_sp_get_fw_info(void *dev_arg, void *info)
{
	u16 len = 64;

	(void)sp_resolve_dev(dev_arg);
	return tb100_sp_send_cmd(CMD_GET_FW_INFO, NULL, 0, info, &len);
}
EXPORT_SYMBOL(tb100_sp_get_fw_info);

int tb100_sp_get_sp_state(void *dev_arg, void *state)
{
	u16 len = sizeof(struct sp_state);

	(void)sp_resolve_dev(dev_arg);
	return tb100_sp_send_cmd(CMD_GET_SP_STATE, NULL, 0, state, &len);
}
EXPORT_SYMBOL(tb100_sp_get_sp_state);

int tb100_sp_create_session(void *dev_arg, void *params)
{
	struct sp_create_session_arg arg;
	u8 resp[16];
	u16 len = sizeof(resp);
	int ret;

	(void)sp_resolve_dev(dev_arg);
	if (!params)
		return -EINVAL;

	memcpy(&arg, params, sizeof(arg));
	ret = tb100_sp_send_cmd(CMD_CREATE_SESSION, &arg, sizeof(arg), resp, &len);
	if (ret < 0)
		return ret;
	return (len >= 9) ? resp[8] : 0;
}
EXPORT_SYMBOL(tb100_sp_create_session);

static void zc_stop_session_internal(struct tb100_sp_dev *sp, u32 sess)
{
	if (sp && sess < MAX_ZC_SESSIONS)
		sp->zc[sess].running = 0;
}

static void zc_delete_session_internal(struct tb100_sp_dev *sp, u32 sess)
{
	if (!sp || sess >= MAX_ZC_SESSIONS)
		return;
	memset(&sp->zc[sess], 0, sizeof(sp->zc[sess]));
}

int tb100_sp_delete_session(void *dev_arg, u32 session_id)
{
	struct tb100_sp_dev *sp = sp_resolve_dev(dev_arg);
	u8 id = (u8)(session_id & 0xff);
	u8 resp[8];
	u16 len = sizeof(resp);

	if (sp && id < MAX_ZC_SESSIONS && sp->zc[id].active)
		zc_delete_session_internal(sp, id);

	return tb100_sp_send_cmd(CMD_DELETE_SESSION, &id, 1, resp, &len);
}
EXPORT_SYMBOL(tb100_sp_delete_session);

int tb100_sp_add_filter(void *dev_arg, u32 session_id, void *filter)
{
	struct sp_add_filter_arg arg;
	u8 resp[16];
	u16 len = sizeof(resp);
	int ret;

	(void)sp_resolve_dev(dev_arg);
	if (!filter)
		return -EINVAL;

	memcpy(&arg, filter, sizeof(arg));
	arg.session_id = (u8)session_id;

	ret = tb100_sp_send_cmd(CMD_ADD_FILTER, &arg, sizeof(arg), resp, &len);
	if (ret < 0)
		return ret;
	return (len >= 10) ? *(u16 *)&resp[8] : 0;
}
EXPORT_SYMBOL(tb100_sp_add_filter);

int tb100_sp_delete_filter(void *dev_arg, u32 session_id, u32 filter_id)
{
	struct sp_delete_filter_arg arg = {
		.session_id = (u8)session_id,
		.filter_id = (u8)filter_id,
	};
	u8 resp[8];
	u16 len = sizeof(resp);

	(void)sp_resolve_dev(dev_arg);
	return tb100_sp_send_cmd(CMD_DELETE_FILTER, &arg, sizeof(arg), resp, &len);
}
EXPORT_SYMBOL(tb100_sp_delete_filter);

int tb100_sp_start_session(void *dev_arg, u32 session_id)
{
	u8 id = (u8)session_id;
	u8 resp[8];
	u16 len = sizeof(resp);

	(void)sp_resolve_dev(dev_arg);
	return tb100_sp_send_cmd(CMD_START_SESSION, &id, 1, resp, &len);
}
EXPORT_SYMBOL(tb100_sp_start_session);

int tb100_sp_stop_session(void *dev_arg, u32 session_id)
{
	struct tb100_sp_dev *sp = sp_resolve_dev(dev_arg);
	u8 id = (u8)(session_id & 0xff);
	u8 resp[8];
	u16 len = sizeof(resp);
	int ret;

	ret = tb100_sp_send_cmd(CMD_STOP_SESSION, &id, 1, resp, &len);

	if (sp && id < MAX_ZC_SESSIONS && sp->zc[id].active)
		zc_stop_session_internal(sp, id);

	return ret;
}
EXPORT_SYMBOL(tb100_sp_stop_session);

int tb100_sp_set_session_data(void *dev_arg, u32 session_id, void *data, u16 len)
{
	u8 buf[256];
	u8 resp[8];
	u16 out_len = sizeof(resp);

	(void)sp_resolve_dev(dev_arg);
	if (len > 250)
		return -EINVAL;

	buf[0] = (u8)session_id;
	buf[1] = (u8)len;
	if (data && len > 0)
		memcpy(buf + 2, data, len);

	return tb100_sp_send_cmd(CMD_SET_SESSION_DATA, buf, 2 + len, resp, &out_len);
}
EXPORT_SYMBOL(tb100_sp_set_session_data);

int tb100_sp_get_session_data(void *dev_arg, u32 session_id, void *data, u16 *len)
{
	u8 req[2];
	u8 resp[256];
	u16 out_len = sizeof(resp);
	int ret;

	(void)sp_resolve_dev(dev_arg);
	if (!len)
		return -EINVAL;

	req[0] = (u8)session_id;
	req[1] = 0;

	ret = tb100_sp_send_cmd(CMD_GET_SESSION_DATA, req, 2, resp, &out_len);
	if (ret < 0)
		return ret;

	if (out_len > 0 && data) {
		u16 copy = min_t(u16, *len, out_len);
		memcpy(data, resp, copy);
		*len = copy;
	} else {
		*len = 0;
	}
	return 0;
}
EXPORT_SYMBOL(tb100_sp_get_session_data);

int tb100_sp_event_handler_register(void (*handler)(void *priv, struct sp_event *ev),
				    void *priv)
{
	struct tb100_sp_dev *sp = g_sp_dev;

	if (!sp)
		return -ENODEV;

	mutex_lock(&sp->event_lock);
	sp->event_handler = (tb100_sp_event_cb)handler;
	sp->event_priv = priv;
	mutex_unlock(&sp->event_lock);

	return 0;
}
EXPORT_SYMBOL(tb100_sp_event_handler_register);

int tb100_sp_zc_event_handler(void *arg)
{
	return 0;
}
EXPORT_SYMBOL(tb100_sp_zc_event_handler);
/* -------------------------------------------------------------------------
 * Exported Zero-Copy Linked-List DMA API (kompatibel mit tb100_lpu.ko)
 * ------------------------------------------------------------------------- */

int tb100_sp_create_zc_session(void *dev_arg, u32 ring_count, void *event_cb)
{
	struct tb100_sp_dev *sp = sp_resolve_dev(dev_arg);
	struct sp_zc_session *zc;
	u8 payload[4];
	u8 resp[16];
	u16 len = sizeof(resp);
	u32 base_phys;
	s32 sess_id;
	int ret;

	if (!sp)
		return -ENODEV;
	if (ring_count == 0 || ring_count > 512)
		return -EINVAL;

	/* Original sendet 4 Bytes: ring_count als u16 in Bytes 2..3 */
	payload[0] = 0;
	payload[1] = 0;
	payload[2] = (u8)(ring_count & 0xff);
	payload[3] = (u8)((ring_count >> 8) & 0xff);

	ret = tb100_sp_send_cmd(CMD_CREATE_ZC_SESSION, payload, 4, resp, &len);
	if (ret < 0)
		return ret;

	sess_id = -1;
	if (len >= 4) {
		sess_id = *(s32 *)resp;
		if (sess_id == 0 && len >= 8)
			sess_id = *(s32 *)(resp + 4);
	}
	if (sess_id < 0 || sess_id >= MAX_ZC_SESSIONS)
		return -EINVAL;

	base_phys = sp_sram_alloc_phys(sp, ring_count * sizeof(struct sp_hw_lli));
	if (!base_phys) {
		dev_err(sp->dev, "SRAM alloc failed for ZC session %d (%u LLIs)\n",
			sess_id, ring_count);
		return -ENOMEM;
	}

	sp_ll_construct(sp, base_phys, ring_count);

	zc = &sp->zc[sess_id];
	zc->running = 0;
	zc->queued = 0;
	zc->active = 1;
	zc->base_phys = base_phys;
	zc->last_phys = base_phys + (ring_count - 1) * sizeof(struct sp_hw_lli);
	zc->wr_phys = base_phys;
	zc->count = ring_count;
	zc->event_cb = event_cb;

	dev_info(sp->dev, "ZC session %d created: sram=0x%08x count=%u\n",
		 sess_id, base_phys, ring_count);
	return sess_id;
}
EXPORT_SYMBOL(tb100_sp_create_zc_session);

int tb100_sp_delete_zc_session(void *dev_arg, u32 session_id)
{
	struct tb100_sp_dev *sp = sp_resolve_dev(dev_arg);

	if (!sp || session_id >= MAX_ZC_SESSIONS)
		return -EINVAL;

	zc_delete_session_internal(sp, session_id);
	return 0;
}
EXPORT_SYMBOL(tb100_sp_delete_zc_session);

/*
 * Reiht eine physische DMA-Page in den SRAM-LLI-Ring ein.
 * Gibt den virtuellen Kernel-Pointer auf den 16-Byte LLI-Deskriptor zurück!
 */
void *tb100_sp_add_zc_dma_req(void *dev_arg, int session_id,
			      u32 dma_addr, int num_pages)
{
	struct tb100_sp_dev *sp = sp_resolve_dev(dev_arg);
	struct sp_zc_session *zc;
	void __iomem *cur_lli, *prev_lli;
	u32 cur_phys, prev_phys;
	u32 prev_ctrl;

	if (!sp || session_id < 0 || session_id >= MAX_ZC_SESSIONS)
		return ERR_PTR(-EINVAL);

	zc = &sp->zc[session_id];
	if (!zc->active || !zc->base_phys)
		return ERR_PTR(-ENODEV);

	cur_phys = zc->wr_phys;
	prev_phys = (cur_phys == zc->base_phys) ?
		    zc->last_phys : (cur_phys - sizeof(struct sp_hw_lli));

	cur_lli = sp_sram_phys_to_virt(sp, cur_phys);
	prev_lli = sp_sram_phys_to_virt(sp, prev_phys);
	if (!cur_lli || !prev_lli)
		return ERR_PTR(-EFAULT);

	/* Chain-Bit (0x1) im vorherigen LLI setzen, damit DMA weiterläuft */
	prev_ctrl = readl(prev_lli + 0x08);
	writel(prev_ctrl | 0x1, prev_lli + 0x08);

	/* Aktuellen LLI-Deskriptor im SRAM befüllen */
	writel(dma_addr, cur_lli + 0x00);
	writel(((u32)num_pages << 12) | 0x4b8, cur_lli + 0x08);
	writel(0, cur_lli + 0x0c);
	wmb();

	/* Schreib-Pointer im Ring weiterschalten */
	zc->wr_phys = (cur_phys == zc->last_phys) ?
		      zc->base_phys : (cur_phys + sizeof(struct sp_hw_lli));
	zc->queued++;

	/* Sobald 16 (0x10) LLIs eingereiht sind, Hardware-DMA-Kette starten */
	if (zc->queued == ZC_START_THRESHOLD && zc->running == 0) {
		u32 cmd_args[2] = { (u32)session_id, zc->base_phys };
		u8 resp[16];
		u16 rlen = sizeof(resp);
		int ret;

		ret = tb100_sp_send_cmd(CMD_ADD_ZC_LLIS_REQ, cmd_args,
					sizeof(cmd_args), resp, &rlen);
		if (ret >= 0)
			zc->running = 1;
	}

	return (void __force *)cur_lli;
}
EXPORT_SYMBOL(tb100_sp_add_zc_dma_req);

int tb100_sp_query_zc_dma_req(void *dev_arg, int session_id, void *lli_ptr)
{
	void __iomem *lli = (void __iomem __force *)lli_ptr;

	(void)dev_arg;
	(void)session_id;
	if (!lli)
		return -EINVAL;

	rmb();
	return readl(lli + 0x0c);
}
EXPORT_SYMBOL(tb100_sp_query_zc_dma_req);

int tb100_sp_free_zc_dma_req(void *dev_arg, int session_id, void *lli_ptr)
{
	void __iomem *lli = (void __iomem __force *)lli_ptr;
	u32 status;

	(void)dev_arg;
	(void)session_id;
	if (!lli)
		return -EINVAL;

	rmb();
	status = readl(lli + 0x0c);
	if ((status & 0x8) == 0)
		return -EAGAIN; /* -11 (0xfffffff5): DMA noch nicht abgeschlossen */

	writel(0, lli + 0x0c);
	wmb();
	return 0;
}
EXPORT_SYMBOL(tb100_sp_free_zc_dma_req);

/* -------------------------------------------------------------------------
 * Firmware-Start & Platform-Driver Probe / Remove
 * ------------------------------------------------------------------------- */

static int tb100_sp_load_firmware(struct tb100_sp_dev *sp)
{
	const struct firmware *fw;
	struct sp_state state;
	u8 info_buf[64];
	u16 len;
	int ret;

	ret = request_firmware(&fw, TB100_SP_FW_NAME, sp->dev);
	if (ret)
		return ret;

	/* ARC600 anhalten */
	writel(0, sp->cpuctrl);
	wmb();

	ret = load_intel_hex(sp, fw->data, fw->size);
	release_firmware(fw);
	if (ret)
		return ret;

	/* IPC-Interrupts freischalten & ARC600 starten */
	writel(0x710, sp->ipc_base + IPC_RX_CTRL_OFF);
	writel(0x010, sp->ipc_base + IPC_RX_MASK_OFF);
	writel(1, sp->cpuctrl);
	wmb();

	msleep(50);
	sp->firmware_loaded = true;

	len = sizeof(info_buf);
	if (tb100_sp_send_cmd(CMD_GET_FW_INFO, NULL, 0, info_buf, &len) == 0)
		dev_info(sp->dev, "GET_FW_INFO OK\n");

	len = sizeof(state);
	if (tb100_sp_send_cmd(CMD_GET_SP_STATE, NULL, 0, &state, &len) == 0)
		dev_info(sp->dev, "GET_SP_STATE OK (word0=0x%08x)\n", state.word0);

	return 0;
}

static int tb100_sp_probe(struct platform_device *pdev)
{
	struct tb100_sp_dev *sp;
	struct resource *res;
	int ret;

	sp = devm_kzalloc(&pdev->dev, sizeof(*sp), GFP_KERNEL);
	if (!sp)
		return -ENOMEM;

	sp->dev = &pdev->dev;
	mutex_init(&sp->mbox_lock);
	mutex_init(&sp->event_lock);
	spin_lock_init(&sp->sram_lock);
	init_completion(&sp->cmd_done);
	platform_set_drvdata(pdev, sp);

	res = platform_get_resource_byname(pdev, IORESOURCE_MEM, "mbox");
	sp->mbox = devm_ioremap_resource(&pdev->dev, res);
	if (IS_ERR(sp->mbox))
		return PTR_ERR(sp->mbox);

	res = platform_get_resource_byname(pdev, IORESOURCE_MEM, "sp_iccm");
	sp->sp_iccm = devm_ioremap_resource(&pdev->dev, res);
	if (IS_ERR(sp->sp_iccm))
		return PTR_ERR(sp->sp_iccm);

	res = platform_get_resource_byname(pdev, IORESOURCE_MEM, "cpuctrl");
	sp->cpuctrl = devm_ioremap_resource(&pdev->dev, res);
	if (IS_ERR(sp->cpuctrl))
		return PTR_ERR(sp->cpuctrl);

	res = platform_get_resource_byname(pdev, IORESOURCE_MEM, "mbox_irq");
	if (res) {
		sp->mbox_irq = devm_ioremap_resource(&pdev->dev, res);
		if (IS_ERR(sp->mbox_irq))
			sp->mbox_irq = NULL;
	}

	sp->ipc_base = devm_ioremap(&pdev->dev, 0xFE001000, 0x2000);
	if (!sp->ipc_base)
		return -ENOMEM;

	/* Gesamte 64 KB (Shared DRAM + SRAM 0xC0008000..0xC000FFFF) mappen */
	sp->shared_dram = devm_ioremap(&pdev->dev, SHARED_DRAM_PHYS, SHARED_DRAM_SIZE);
	if (!sp->shared_dram)
		return -ENOMEM;

	/* Event-Ring direkt im Shared DRAM (+0x004) verankern */
	g_event_ring = (struct tb100_event_ring __iomem *)(sp->shared_dram + MBOX_EVENT_RING_OFF);

	sp->cmd_irq = platform_get_irq_byname(pdev, "cmd_irq");
	sp->event_irq = platform_get_irq_byname(pdev, "event_irq");
	if (sp->cmd_irq < 0 || sp->event_irq < 0)
		return -EINVAL;

	ret = devm_request_irq(&pdev->dev, sp->cmd_irq, tb100_sp_cmd_irq,
			       0, "tb100-sp-cmd", sp);
	if (ret)
		return ret;

	if (enable_event_irq) {
		ret = devm_request_irq(&pdev->dev, sp->event_irq, tb100_sp_event_irq,
				       0, "tb100-sp-event", sp);
		if (ret)
			return ret;
	}

	g_sp_dev = sp;
	return tb100_sp_load_firmware(sp);
}

static int tb100_sp_remove(struct platform_device *pdev)
{
	struct tb100_sp_dev *sp = platform_get_drvdata(pdev);

	if (sp && sp->cpuctrl)
		writel(0, sp->cpuctrl);
	g_event_ring = NULL;
	g_sp_dev = NULL;
	return 0;
}

static const struct of_device_id tb100_sp_of_match[] = {
	{ .compatible = "abilis,tb100-streamproc" },
	{ /* sentinel */ }
};
MODULE_DEVICE_TABLE(of, tb100_sp_of_match);

static struct platform_driver tb100_sp_driver = {
	.probe = tb100_sp_probe,
	.remove = tb100_sp_remove,
	.driver = {
		.name = DRIVER_NAME,
		.owner = THIS_MODULE,
		.of_match_table = tb100_sp_of_match,
	},
};
module_platform_driver(tb100_sp_driver);

MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("Abilis TB100 ARC600 Stream Processor Driver (Zero-Copy LLI compatible)");
MODULE_AUTHOR("reconstructed");

