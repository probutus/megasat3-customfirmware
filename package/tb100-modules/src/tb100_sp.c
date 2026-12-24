#include <linux/module.h>
#include <linux/platform_device.h>
#include <linux/of.h>
#include <linux/io.h>
#include <linux/interrupt.h>
#include <linux/firmware.h>
#include <linux/mutex.h>
#include <linux/completion.h>
#include <linux/delay.h>
#include <linux/version.h>
#include <linux/ctype.h>
#include <linux/slab.h>

#define DRIVER_NAME "tb100-streamproc"
#define TB100_SP_FW_NAME        "tb100_sp_fw.hex"

#define SHARED_DRAM_PHYS        0xC0000000
#define SHARED_DRAM_SIZE        0x7000

#define IPC_RX_CTRL_OFF         0x00
#define IPC_RX_MASK_OFF         0x08
#define IPC_RX_IRQ_OFF          0x18

#define MBOX_IN_OFFSET          0x000
#define MBOX_OUT_OFFSET         0x100
#define MBOX_IRQ_ACK_OFF        0x004

#define MBOX_EVENT_RING_OFF     0x004

#if LINUX_VERSION_CODE < KERNEL_VERSION(3, 13, 0)
#define reinit_completion(x) INIT_COMPLETION(*(x))
#endif

enum tb100_sp_cmd {
	CMD_GET_FW_INFO       = 1,
	CMD_GET_SP_STATE      = 2,
	CMD_CREATE_SESSION    = 3,
	CMD_DELETE_SESSION    = 4,
	CMD_ADD_FILTER        = 5,
	CMD_DELETE_FILTER     = 6,
	CMD_SET_SESSION_DATA  = 7,
	CMD_START_SESSION     = 8,
	CMD_STOP_SESSION      = 9,
	CMD_CREATE_ZC_SESSION = 0xa,
	CMD_ADD_ZC_LLIS_REQ   = 0xb,
	CMD_QUERY_ZC_DMA_REQ  = 0xd,
	CMD_GET_SESSION_DATA  = 0xc,
};

struct sp_mbox_req {
	u16 cmd_id;
	u16 arg_len;
	u8  payload[252];
} __packed;

struct sp_mbox_resp {
	u16 cmd_id;
	u16 status_len;
	s32 ret_code;
	u8  out_data[248];
} __packed;

struct sp_create_session_arg {
	u16 field0;
	u16 field1;
	u32 field2;
	u32 field3;
} __packed;

struct sp_add_filter_arg {
	u8  session_id;
	u8  filter_type;
	u16 pid;
	u16 field4;
	u16 field6;
} __packed;

struct sp_delete_filter_arg {
	u8 session_id;
	u8 filter_id;
} __packed;

struct sp_create_zc_session_arg {
	void *ptr;
	u32 value;
	u32 size;
} __packed;

struct sp_zc_dma_req {
	void *page;
	u32   dma_addr;
	s32   ret;
	u32   field12;
	u32   field16;
	u32   reserved[3];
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
};

static struct tb100_sp_dev *g_sp_dev;

int tb100_sp_send_cmd(u16 cmd_id, const void *in_data, u16 arg_len,
		      void *out_data, u16 *out_len);
int tb100_sp_create_zc_session(void *ptr, u32 value, u32 size);

static const char *cmd_name(u16 cmd)
{
	switch (cmd) {
	case CMD_GET_FW_INFO:       return "GET_FW_INFO";
	case CMD_GET_SP_STATE:      return "GET_SP_STATE";
	case CMD_CREATE_SESSION:    return "CREATE_SESSION";
	case CMD_DELETE_SESSION:    return "DELETE_SESSION";
	case CMD_ADD_FILTER:        return "ADD_FILTER";
	case CMD_DELETE_FILTER:     return "DELETE_FILTER";
	case CMD_SET_SESSION_DATA:  return "SET_SESSION_DATA";
	case CMD_START_SESSION:     return "START_SESSION";
	case CMD_STOP_SESSION:      return "STOP_SESSION";
	case CMD_CREATE_ZC_SESSION: return "CREATE_ZC_SESSION";
	case CMD_ADD_ZC_LLIS_REQ:   return "ADD_ZC_LLIS_REQ";
	case CMD_QUERY_ZC_DMA_REQ:  return "QUERY_ZC_DMA_REQ";
	case CMD_GET_SESSION_DATA:  return "GET_SESSION_DATA";
	default:                    return "UNKNOWN";
	}
}

static int hex_nibble(char c)
{
	if (c >= '0' && c <= '9') return c - '0';
	if (c >= 'A' && c <= 'F') return c - 'A' + 10;
	if (c >= 'a' && c <= 'f') return c - 'a' + 10;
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
			ext_linear = ((parse_hex_byte(line + 8) << 8) | parse_hex_byte(line + 10)) << 4;
		} else if (type == 0x04) {
			ext_linear = (parse_hex_byte(line + 8) << 8) | parse_hex_byte(line + 10);
		} else if (type == 0x01) {
			break;
		}
	}

	wmb();
	dev_info(sp->dev, "HEX load finished: %u bytes from %d records\n", bytes_written, records);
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

	dev_info(sp->dev, "Sending %s (cmd=%u, arg_len=%u)\n", cmd_name(cmd_id), cmd_id, arg_len);
	memcpy_toio(sp->mbox + MBOX_IN_OFFSET, &req, 4 + arg_len);

	reinit_completion(&sp->cmd_done);
	writel(0x10, sp->ipc_base + IPC_RX_IRQ_OFF);

	timeout = wait_for_completion_timeout(&sp->cmd_done, msecs_to_jiffies(2000));
	if (timeout == 0) {
		dev_err(sp->dev, "IPC timeout for %s\n", cmd_name(cmd_id));
		ret = -ETIMEDOUT;
		goto out;
	}

	memcpy_fromio(&resp, sp->mbox + MBOX_OUT_OFFSET, sizeof(resp));
	dev_info(sp->dev, "Response to %s: cmd_id=%u status_len=%u ret_code=%d\n",
		 cmd_name(cmd_id), resp.cmd_id, resp.status_len, resp.ret_code);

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
	dev_info(sp->dev, "CMD IRQ received\n");
	if (sp->mbox_irq)
		writel(0x1, sp->mbox_irq + MBOX_IRQ_ACK_OFF);
	complete(&sp->cmd_done);
	return IRQ_HANDLED;
}

/* Simple event ring structure (inspired by original event_mngt) */
struct tb100_event_ring {
	u8 head;          /* +0 */
	u8 head_hi;       /* +1 */
	u8 tail;          /* +2 */
	u8 tail_hi;       /* +3 */
	u8 data[252];     /* events start at +4 */
};

static bool enable_event_irq = true;
module_param(enable_event_irq, bool, 0644);
MODULE_PARM_DESC(enable_event_irq, "Register event IRQ (default: true)");

static struct tb100_event_ring *g_event_ring;

static irqreturn_t tb100_sp_event_irq(int irq, void *dev_id)
{
	struct tb100_sp_dev *sp = dev_id;
	struct sp_event ev;
	u8 head, tail, type;
	int count = 0;

	dev_info(sp->dev, "EVENT IRQ received\n");

	if (!g_event_ring)
		return IRQ_HANDLED;

	head = g_event_ring->head;
	tail = g_event_ring->tail;

	dev_info(sp->dev, "event ring head=%u tail=%u\n", head, tail);

	while (head != tail && count < 16) {
		type = g_event_ring->data[head];
		dev_info(sp->dev, "event[%u] type=0x%02x\n", head, type);

		if (type == 1) {
			ev.type = type;
			ev.session_id = 0;
			memset(ev.data, 0, sizeof(ev.data));
			ev.data[0] = g_event_ring->data[(head + 1) & 0xff];

			mutex_lock(&sp->event_lock);
			if (sp->event_handler)
				sp->event_handler(sp->event_priv, &ev);
			mutex_unlock(&sp->event_lock);
		}

		head = (head + 1) & 0xff;
		g_event_ring->head = head;
		count++;
	}

	if (sp->mbox_irq)
		writel(0x1, sp->mbox_irq + MBOX_IRQ_ACK_OFF);
	return IRQ_HANDLED;
}

static int tb100_sp_init_shared_dram(struct tb100_sp_dev *sp)
{
	/* Full memset breaks firmware state (create_zc_session returns -13).
	 * Original only touches specific control structures.
	 * Leave the region untouched for now; refine later.
	 */
	if (!sp->shared_dram)
		return -ENODEV;

	dev_info(sp->dev, "shared DRAM mapped (%u bytes) – init deferred\n",
		 SHARED_DRAM_SIZE);
	return 0;
}

static int tb100_sp_load_firmware(struct tb100_sp_dev *sp)
{
	const struct firmware *fw;
	int ret;
	struct sp_state state;
	u16 len;

	ret = request_firmware(&fw, TB100_SP_FW_NAME, sp->dev);
	if (ret)
		return ret;

	writel(0, sp->cpuctrl);
	wmb();

	/* Initialize shared DRAM before loading/starting firmware */
	ret = tb100_sp_init_shared_dram(sp);
	if (ret)
		return ret;

	ret = load_intel_hex(sp, fw->data, fw->size);
	if (ret) {
		release_firmware(fw);
		return ret;
	}

	writel(0x710, sp->ipc_base + IPC_RX_CTRL_OFF);
	writel(0x010, sp->ipc_base + IPC_RX_MASK_OFF);
	writel(1, sp->cpuctrl);
	wmb();
	release_firmware(fw);
	msleep(50);

	sp->firmware_loaded = true;

	{
		u8 buf[64];
		len = sizeof(buf);
		ret = tb100_sp_send_cmd(CMD_GET_FW_INFO, NULL, 0, buf, &len);
		if (ret == 0)
			dev_info(sp->dev, "GET_FW_INFO OK\n");
		else
			dev_err(sp->dev, "GET_FW_INFO failed: %d\n", ret);
	}

	len = sizeof(state);
	ret = tb100_sp_send_cmd(CMD_GET_SP_STATE, NULL, 0, &state, &len);
	if (ret == 0)
		dev_info(sp->dev, "GET_SP_STATE OK (word0=0x%08x)\n", state.word0);
	else
		dev_err(sp->dev, "GET_SP_STATE failed: %d\n", ret);

	return 0;
}

/* -------------------------------------------------------------------------
 * Exported API
 * ------------------------------------------------------------------------- */

int tb100_sp_get_fw_info(void *info)
{
	u16 len = 64;
	return tb100_sp_send_cmd(CMD_GET_FW_INFO, NULL, 0, info, &len);
}
EXPORT_SYMBOL(tb100_sp_get_fw_info);

int tb100_sp_get_sp_state(void *state)
{
	u16 len = sizeof(struct sp_state);
	return tb100_sp_send_cmd(CMD_GET_SP_STATE, NULL, 0, state, &len);
}
EXPORT_SYMBOL(tb100_sp_get_sp_state);

int tb100_sp_create_session(void *params)
{
	struct sp_create_session_arg arg;
	u8 resp[16];
	u16 len = sizeof(resp);
	int ret;

	if (!params)
		return -EINVAL;

	memcpy(&arg, params, sizeof(arg));
	dev_info(g_sp_dev->dev, "create_session: 0x%04x 0x%04x 0x%08x 0x%08x\n",
		 arg.field0, arg.field1, arg.field2, arg.field3);

	ret = tb100_sp_send_cmd(CMD_CREATE_SESSION, &arg, sizeof(arg), resp, &len);
	if (ret < 0)
		return ret;
	return (len >= 9) ? resp[8] : 0;
}
EXPORT_SYMBOL(tb100_sp_create_session);

int tb100_sp_create_zc_session(void *ptr, u32 value, u32 size)
{
	u8 payload[4];
	u8 resp[16];
	u16 len = sizeof(resp);
	int ret;

	/* Original only sends 4 bytes: the value as u16 (see sp_cmd_create_zc_session) */
	payload[0] = 0;
	payload[1] = 0;
	payload[2] = (u8)(value & 0xff);
	payload[3] = (u8)((value >> 8) & 0xff);

	dev_info(g_sp_dev->dev, "create_zc_session: value=0x%x (sending 4 bytes)\n", value);

	ret = tb100_sp_send_cmd(CMD_CREATE_ZC_SESSION, payload, 4, resp, &len);
	if (ret < 0)
		return ret;

	dev_info(g_sp_dev->dev, "create_zc_session resp (%u bytes): %*ph\n",
		 len, min_t(u16, len, 8), resp);

	/* From earlier tests: status_len=8, session id is in the response.
	 * Original returns the id directly; we take the first 4 bytes.
	 * If that yields 0, try offset 4.
	 */
	if (len >= 4) {
		s32 id = *(s32 *)resp;
		if (id == 0 && len >= 8)
			id = *(s32 *)(resp + 4);
		return id;
	}
	return 0;
}
EXPORT_SYMBOL(tb100_sp_create_zc_session);

int tb100_sp_delete_session(u32 session_id)
{
	u8 id = (u8)session_id;
	u8 resp[8];
	u16 len = sizeof(resp);

	dev_info(g_sp_dev->dev, "delete_session: id=%u\n", id);
	return tb100_sp_send_cmd(CMD_DELETE_SESSION, &id, 1, resp, &len);
}
EXPORT_SYMBOL(tb100_sp_delete_session);

int tb100_sp_add_filter(u32 session_id, void *filter)
{
	struct sp_add_filter_arg arg;
	u8 resp[16];
	u16 len = sizeof(resp);
	int ret;

	if (!filter)
		return -EINVAL;

	memcpy(&arg, filter, sizeof(arg));
	arg.session_id = (u8)session_id;

	dev_info(g_sp_dev->dev, "add_filter: sess=%u type=%u pid=0x%04x\n",
		 arg.session_id, arg.filter_type, arg.pid);

	ret = tb100_sp_send_cmd(CMD_ADD_FILTER, &arg, sizeof(arg), resp, &len);
	if (ret < 0)
		return ret;
	return (len >= 10) ? *(u16 *)&resp[8] : 0;
}
EXPORT_SYMBOL(tb100_sp_add_filter);

int tb100_sp_delete_filter(u32 session_id, u32 filter_id)
{
	struct sp_delete_filter_arg arg = {
		.session_id = (u8)session_id,
		.filter_id = (u8)filter_id,
	};
	u8 resp[8];
	u16 len = sizeof(resp);

	dev_info(g_sp_dev->dev, "delete_filter: sess=%u filter=%u\n", session_id, filter_id);
	return tb100_sp_send_cmd(CMD_DELETE_FILTER, &arg, sizeof(arg), resp, &len);
}
EXPORT_SYMBOL(tb100_sp_delete_filter);

int tb100_sp_start_session(u32 session_id)
{
	u8 id = (u8)session_id;
	u8 resp[8];
	u16 len = sizeof(resp);

	dev_info(g_sp_dev->dev, "start_session: id=%u\n", id);
	return tb100_sp_send_cmd(CMD_START_SESSION, &id, 1, resp, &len);
}
EXPORT_SYMBOL(tb100_sp_start_session);

int tb100_sp_stop_session(u32 session_id)
{
	u8 id = (u8)session_id;
	u8 resp[8];
	u16 len = sizeof(resp);

	dev_info(g_sp_dev->dev, "stop_session: id=%u\n", id);
	return tb100_sp_send_cmd(CMD_STOP_SESSION, &id, 1, resp, &len);
}
EXPORT_SYMBOL(tb100_sp_stop_session);

int tb100_sp_set_session_data(u32 session_id, void *data, u16 len)
{
	u8 buf[256];
	u8 resp[8];
	u16 out_len = sizeof(resp);

	if (len > 250)
		return -EINVAL;

	buf[0] = (u8)session_id;
	buf[1] = (u8)len;
	if (data && len > 0)
		memcpy(buf + 2, data, len);

	dev_info(g_sp_dev->dev, "set_session_data: sess=%u len=%u\n", session_id, len);
	return tb100_sp_send_cmd(CMD_SET_SESSION_DATA, buf, 2 + len, resp, &out_len);
}
EXPORT_SYMBOL(tb100_sp_set_session_data);

int tb100_sp_get_session_data(u32 session_id, void *data, u16 *len)
{
	u8 req[2];
	u8 resp[256];
	u16 out_len = sizeof(resp);
	int ret;

	if (!len)
		return -EINVAL;

	req[0] = (u8)session_id;
	req[1] = 0;

	dev_info(g_sp_dev->dev, "get_session_data: sess=%u\n", session_id);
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

int tb100_sp_add_zc_dma_req(void *req)
{
	struct sp_zc_dma_req *arg = req;
	u8 payload[8];
	u8 resp[16];
	u16 len = sizeof(resp);
	int ret;

	if (!req)
		return -EINVAL;

	/* Original sp_cmd_add_zc_llis_req sends arg_len=8:
	 * first two 32-bit words of the request structure
	 */
	memcpy(payload, &arg->page, 8);

	dev_info(g_sp_dev->dev, "add_zc_dma_req: page=%p dma_addr=0x%x (8 bytes)\n",
		 arg->page, arg->dma_addr);

	ret = tb100_sp_send_cmd(CMD_ADD_ZC_LLIS_REQ, payload, 8, resp, &len);
	if (ret < 0)
		return ret;

	if (len >= 4)
		arg->ret = *(s32 *)resp;

	return (len >= 4) ? arg->ret : 0;
}
EXPORT_SYMBOL(tb100_sp_add_zc_dma_req);

int tb100_sp_query_zc_dma_req(void *req)
{
	struct sp_zc_dma_req *arg = req;

	if (!req)
		return -EINVAL;

	/* Original is just: return *(s32 *)((u8 *)req + 12);
	 * It does NOT send a command to the firmware.
	 * The status is written by the hardware / event path into the local structure.
	 */
	return arg->ret;
}
EXPORT_SYMBOL(tb100_sp_query_zc_dma_req);

int tb100_sp_event_handler_register(void (*handler)(void *priv, struct sp_event *ev), void *priv)
{
	struct tb100_sp_dev *sp = g_sp_dev;

	if (!sp)
		return -ENODEV;

	mutex_lock(&sp->event_lock);
	sp->event_handler = (tb100_sp_event_cb)handler;
	sp->event_priv = priv;
	mutex_unlock(&sp->event_lock);

	dev_info(sp->dev, "event handler %sregistered\n", handler ? "" : "un");
	return 0;
}
EXPORT_SYMBOL(tb100_sp_event_handler_register);

int tb100_sp_zc_event_handler(void *arg)
{
	dev_info(g_sp_dev ? g_sp_dev->dev : NULL, "zc_event_handler called (arg=%p)\n", arg);
	return 0;
}
EXPORT_SYMBOL(tb100_sp_zc_event_handler);

static int tb100_sp_probe(struct platform_device *pdev)
{
	struct tb100_sp_dev *sp;
	struct resource *res;
	int ret;

	dev_info(&pdev->dev, "Probing TB100 stream processor\n");

	sp = devm_kzalloc(&pdev->dev, sizeof(*sp), GFP_KERNEL);
	if (!sp)
		return -ENOMEM;

	sp->dev = &pdev->dev;
	mutex_init(&sp->mbox_lock);
	mutex_init(&sp->event_lock);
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

	sp->shared_dram = devm_ioremap(&pdev->dev, SHARED_DRAM_PHYS, SHARED_DRAM_SIZE);
	if (!sp->shared_dram)
		return -ENOMEM;

	sp->cmd_irq = platform_get_irq_byname(pdev, "cmd_irq");
	sp->event_irq = platform_get_irq_byname(pdev, "event_irq");
	if (sp->cmd_irq < 0 || sp->event_irq < 0)
		return -EINVAL;

	ret = devm_request_irq(&pdev->dev, sp->cmd_irq, tb100_sp_cmd_irq, 0, "tb100-sp-cmd", sp);
	if (ret)
		return ret;

	if (enable_event_irq) {
		ret = devm_request_irq(&pdev->dev, sp->event_irq, tb100_sp_event_irq, 0, "tb100-sp-event", sp);
		if (ret)
			return ret;
		dev_info(&pdev->dev, "event IRQ registered\n");
	} else {
		dev_info(&pdev->dev, "event IRQ disabled by module param\n");
	}

	g_sp_dev = sp;

	/* Allocate event ring (similar to original event_mngt_init_alloc) */
	g_event_ring = kzalloc(sizeof(*g_event_ring), GFP_KERNEL);
	if (!g_event_ring)
		return -ENOMEM;

	return tb100_sp_load_firmware(sp);
}

static int tb100_sp_remove(struct platform_device *pdev)
{
	struct tb100_sp_dev *sp = platform_get_drvdata(pdev);
	if (sp && sp->cpuctrl)
		writel(0, sp->cpuctrl);
	g_sp_dev = NULL;
	kfree(g_event_ring);
	g_event_ring = NULL;
	return 0;
}

static const struct of_device_id tb100_sp_of_match[] = {
	{ .compatible = "abilis,tb100-streamproc" },
	{ }
};
MODULE_DEVICE_TABLE(of, tb100_sp_of_match);

static struct platform_driver tb100_sp_driver = {
	.probe  = tb100_sp_probe,
	.remove = tb100_sp_remove,
	.driver = {
		.name = DRIVER_NAME,
		.of_match_table = tb100_sp_of_match,
	},
};
module_platform_driver(tb100_sp_driver);

MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("Abilis TB100 ARC600 Stream Processor Driver");
MODULE_AUTHOR("reconstructed");
