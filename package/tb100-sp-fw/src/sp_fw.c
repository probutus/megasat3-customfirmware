/*
 * tb100_sp_fw.c
 * ARC600 Stream Processor Firmware
 *
 * Reconstructed from conversation history (Parts 1A, 1B, 2, 3)
 * Includes Debug Ring Buffer at 0xFFF02000
 */

#include <stdint.h>
#include <stdarg.h>
#include <stddef.h>

/* =========================================================================
 * ARC600 Core & Auxiliary Registers
 * ========================================================================= */
#define AUX_STATUS32            0x0A
#define AUX_COUNT0              0x21
#define AUX_CONTROL0            0x22
#define AUX_LIMIT0              0x23
#define AUX_COUNT1              0x100
#define AUX_CONTROL1            0x101
#define AUX_LIMIT1              0x102

#define STATUS32_HALT_BIT       (1U << 0)
#define STATUS32_IRQ_EN_MASK    ((1U << 1) | (1U << 2))
#define TIMER_CTRL_IE           (1U << 0)
#define TIMER_DEFAULT_LIMIT     0x1C71C71CUL

/* =========================================================================
 * Memory-Mapped I/O
 * ========================================================================= */
#define UART_BASE               0xFF201000UL
#define UART_THR                (*(volatile uint32_t *)(UART_BASE + 0x00))
#define UART_IER                (*(volatile uint32_t *)(UART_BASE + 0x04))
#define UART_FCR                (*(volatile uint32_t *)(UART_BASE + 0x08))
#define UART_LCR                (*(volatile uint32_t *)(UART_BASE + 0x0C))
#define UART_LSR                (*(volatile uint32_t *)(UART_BASE + 0x14))

#define UART_LCR_8N1            0x03U
#define UART_FCR_FIFO_EN        0x01U
#define UART_LSR_TX_MASK        0x60U
#define UART_LSR_TX_BUSY        0x20U
#define UART_INIT_TEST_BYTE     0x5AU

#define SYS_ERR_STATUS          (*(volatile uint32_t *)0xFF200000UL)
#define SYS_ERR_CODE            (*(volatile uint32_t *)0xFF200004UL)
#define SYS_ERR_FATAL_FLAG      0xFFFFFFFFUL

#define IPC_MBOX_RX             0xFE001000UL
#define IPC_MBOX_TX             0xFE002000UL
#define IPC_REG_CTRL_IDX        0
#define IPC_REG_MASK_IDX        2
#define IPC_REG_IRQ_OFF         0x18UL
#define IPC_RX_CTRL_INIT        0x710U
#define IPC_RX_IRQ_ENABLE       (1U << 4)
#define IPC_TX_HOST_IRQ_TRIG    (1U << 20)

#define PERIPH1_BASE            0xFF307000UL
#define TS_QUEUE_BASE           0xFF317000UL
#define PERIPH2_BASE            0xFF318000UL

#define DEMUX_REG(idx)          (*(volatile uint32_t *)(TS_QUEUE_BASE + ((idx) * 4U)))
#define PERIPH2_REG(idx)        (*(volatile uint32_t *)(PERIPH2_BASE + ((idx) * 4U)))

#define DEMUX_REG_CH_ENABLE     16
#define DEMUX_REG_DMA_TRIG      68
#define DEMUX_REG_CH_IRQ_EN     72
#define DEMUX_REG_GLB_CTRL      128
#define DEMUX_REG_GLB_IRQ_MASK  129
#define DEMUX_SLOT_CFG_OFF      0x240UL
#define DEMUX_SLOT_CFG_STRIDE   0x14UL

#define DEMUX_GLB_CTRL_INIT     ((1U << 30) | (2U << 26) | (3U << 28) | (1U << 22))
#define PERIPH2_GLB_CTRL_INIT   ((1U << 30) | (1U << 26) | (1U << 22))
#define GLB_IRQ_MASK_INIT       0xFFFF03FFUL
#define DMA_TRIG_CH_MASK(ch)    (((1U << 16) | 1U) << (ch))

#define SHARED_DRAM_BASE        0xC0000000UL
#define TS_RING_BUF_SIZE        0xBC0UL
#define TS_RING_DESC_OFF        0x5E00UL
#define TS_RING_DESC_STRIDE     0x18UL
#define ZC_LLI_FLAG_COMPLETED   (1U << 3)

/* =========================================================================
 * Shared SRAM Layout
 * ========================================================================= */
#define SRAM_MBOX_IN            ((volatile uint16_t *)0xFFF00000UL)
#define SRAM_MBOX_OUT           ((volatile uint16_t *)0xFFF00100UL)
#define EVENT_RING_RD           (*(volatile uint16_t *)0xFFF00200UL)
#define EVENT_RING_WR           (*(volatile uint16_t *)0xFFF00202UL)
#define EVENT_RING_DATA         ((volatile uint8_t  *)0xFFF00204UL)

#define EVENT_TYPE_DEMUX_DATA   0x01U
#define EVENT_PAYLOAD_LEN       3U

#define IRQ_EVENT_MAILBOX       (1U << 0)
#define IRQ_EVENT_DEMUX_DMA     (1U << 1)
#define IRQ_EVENT_PERIPH2       (1U << 2)
#define IRQ_EVENT_ALL_MASK      (IRQ_EVENT_MAILBOX | IRQ_EVENT_DEMUX_DMA | IRQ_EVENT_PERIPH2)

#define ERR_OK                  0
#define ERR_NOMEM               (-12)
#define ERR_EINVAL              (-22)
#define ERR_ENOSPC              (-28)

#define FW_HEAP_SIZE            1024U
#define MAX_SESSIONS            8
#define MAX_PRIV_DATA_LEN       32U
#define MAX_COMMANDS            13
#define CMD_ARG_VAR_LEN         0xFFFFU

#define FW_INFO_NAME_LEN        20U
#define FW_INFO_DATE_LEN        11U
#define FW_INFO_TIME_LEN        12U
#define CMD_REPLY_ERR_LEN       8U
#define CMD_REPLY_INFO_LEN      0x38U
#define CMD_REPLY_STATE_LEN     0x4CU
#define CMD_REPLY_SESS_LEN      0x0CU
#define CMD_REPLY_ACK_LEN       8U

/* Debug Ring Buffer */
#define DEBUG_RING_PHYS         0xFFF02000UL
#define DEBUG_RING_SIZE         1024

typedef struct {
    volatile uint32_t head;
    volatile uint32_t magic;
    uint8_t           data[DEBUG_RING_SIZE];
} debug_ring_t;

#define g_debug_ring ((volatile debug_ring_t *)DEBUG_RING_PHYS)

typedef int (*cmd_func_t)(volatile uint8_t *out_buf, const volatile uint8_t *in_buf, uint16_t arg_len);

typedef struct {
    cmd_func_t handler;
    uint16_t   expected_arg;
    uint16_t   reply_len;
} cmd_entry_t;

typedef struct {
    uint32_t is_active;
    uint32_t session_type;
    uint16_t pid_filter;
    uint16_t filter_id;
    uint32_t zc_lli_addr;
    uint8_t  priv_data[MAX_PRIV_DATA_LEN];
    uint8_t  priv_len;
    uint8_t  reserved[3];
} sp_session_t;

/* Globals */
volatile uint32_t g_tick_offset      = 0;
volatile uint32_t g_irq_events       = 0;
volatile uint32_t g_demux_irq_mask   = 0;
volatile uint32_t g_periph2_irq_mask = 0;

static uint32_t     *g_mbox_rx_ptr  = NULL;
static uint32_t     *g_mbox_tx_ptr  = NULL;
static volatile int  g_uart_cr_flag = 0;

static uint8_t     g_fw_major = 1;
static uint8_t     g_fw_minor = 0;
static const char *g_fw_name  = "tb100_sp";
static const char *g_fw_date  = __DATE__;
static const char *g_fw_time  = __TIME__;

static sp_session_t g_sessions[MAX_SESSIONS];

static uint8_t g_heap[FW_HEAP_SIZE] __attribute__((aligned(4)));
static size_t  g_heap_offset = 0;

/* =========================================================================
 * Helpers
 * ========================================================================= */
static void *fw_malloc(size_t size)
{
    size = (size + 3U) & ~3U;
    if (g_heap_offset + size > sizeof(g_heap)) return NULL;
    void *ptr = &g_heap[g_heap_offset];
    g_heap_offset += size;
    return ptr;
}

uint32_t __mulsi3(uint32_t a, uint32_t b)
{
    uint32_t res = 0;
    while (b > 0) {
        if (b & 1U) res += a;
        a <<= 1;
        b >>= 1;
    }
    return res;
}

static inline void cpu_enable_irq(void)
{
    uint32_t st = __builtin_arc_lr(AUX_STATUS32);
    __builtin_arc_sr(st | STATUS32_IRQ_EN_MASK, AUX_STATUS32);
}

static inline void cpu_disable_irq(void)
{
    uint32_t st = __builtin_arc_lr(AUX_STATUS32);
    __builtin_arc_sr(st & ~STATUS32_IRQ_EN_MASK, AUX_STATUS32);
}

static void uart_init(void)
{
    UART_IER = 0;
    UART_THR = UART_INIT_TEST_BYTE;
    UART_LCR = UART_LCR_8N1;
    UART_FCR = UART_FCR_FIFO_EN;
}

static void uart_puts(const char *str)
{
    while (*str != '\0') {
        if (*str == '\n' && g_uart_cr_flag != 0) {
            while ((UART_LSR & UART_LSR_TX_MASK) == UART_LSR_TX_BUSY) {}
            UART_THR = '\r';
        }
        if (g_uart_cr_flag != 0) {
            while ((UART_LSR & UART_LSR_TX_MASK) == UART_LSR_TX_BUSY) {}
        }
        UART_THR = (uint8_t)*str++;
    }
    g_uart_cr_flag = 0;
}

static void uart_put_uint(uint32_t val, int base)
{
    char buf[12];
    int i = 0;
    if (val == 0) {
        uart_puts("0");
        return;
    }
    if (base == 16) {
        while (val > 0) {
            uint32_t rem = val & 0x0FU;
            buf[i++] = (rem < 10) ? (char)('0' + rem) : (char)('a' + (rem - 10));
            val >>= 4;
        }
    } else {
        while (val > 0) {
            uint32_t q = 0, r = 0;
            for (int bit = 31; bit >= 0; bit--) {
                r = (r << 1) | ((val >> bit) & 1U);
                if (r >= 10U) {
                    r -= 10U;
                    q |= (1U << bit);
                }
            }
            buf[i++] = (char)('0' + r);
            val = q;
        }
    }
    while (i > 0) {
        char c[2] = { buf[--i], '\0' };
        uart_puts(c);
    }
}

static void fw_printf(const char *fmt, ...)
{
    va_list args;
    va_start(args, fmt);
    while (*fmt) {
        if (*fmt == '%' && *(fmt + 1) != '\0') {
            fmt++;
            if (*fmt == 's') {
                const char *s = va_arg(args, const char *);
                uart_puts(s ? s : "(null)");
            } else if (*fmt == 'd') {
                int v = va_arg(args, int);
                if (v < 0) { uart_puts("-"); v = -v; }
                uart_put_uint((uint32_t)v, 10);
            } else if (*fmt == 'x') {
                uart_put_uint(va_arg(args, uint32_t), 16);
            }
        } else {
            char c[2] = { *fmt, '\0' };
            uart_puts(c);
        }
        fmt++;
    }
    va_end(args);
}

static void timer_init(int timer_id, uint32_t limit, int enable)
{
    if (timer_id == 0) {
        __builtin_arc_sr(enable ? TIMER_CTRL_IE : 0U, AUX_CONTROL0);
        __builtin_arc_sr(limit, AUX_LIMIT0);
        __builtin_arc_sr(0U, AUX_COUNT0);
    } else {
        __builtin_arc_sr(enable ? TIMER_CTRL_IE : 0U, AUX_CONTROL1);
        __builtin_arc_sr(limit, AUX_LIMIT1);
        __builtin_arc_sr(0U, AUX_COUNT1);
    }
}

static void notify_host_cpu(void)
{
    if (g_mbox_tx_ptr != NULL) {
        volatile uint32_t *tx_reg = (volatile uint32_t *)(*g_mbox_tx_ptr);
        tx_reg[IPC_REG_IRQ_OFF / 4] = IPC_TX_HOST_IRQ_TRIG;
    }
}

static void event_ring_push(uint8_t ev_type, uint8_t session_id, uint8_t filter_id)
{
    uint8_t wr = (uint8_t)(EVENT_RING_WR & 0xFFU);
    EVENT_RING_DATA[wr++] = EVENT_PAYLOAD_LEN;
    EVENT_RING_DATA[wr++] = ev_type;
    EVENT_RING_DATA[wr++] = session_id;
    EVENT_RING_DATA[wr++] = filter_id;
    EVENT_RING_WR = (uint16_t)wr;
    notify_host_cpu();
}

static void print_banner(void)
{
    fw_printf("FW: %d.%d - %s - %s - %s\n",
              g_fw_major, g_fw_minor, g_fw_name, g_fw_date, g_fw_time);
}

static int mailbox_init(void)
{
    EVENT_RING_RD = 0;
    EVENT_RING_WR = 0;
    g_mbox_tx_ptr = (uint32_t *)fw_malloc(sizeof(uint32_t));
    if (g_mbox_tx_ptr != NULL) {
        *g_mbox_tx_ptr = IPC_MBOX_TX;
        g_mbox_rx_ptr = (uint32_t *)fw_malloc(sizeof(uint32_t));
        if (g_mbox_rx_ptr != NULL) {
            *g_mbox_rx_ptr = IPC_MBOX_RX;
            volatile uint32_t *rx_reg = (volatile uint32_t *)(*g_mbox_rx_ptr);
            rx_reg[IPC_REG_MASK_IDX] |= IPC_RX_IRQ_ENABLE;
            rx_reg[IPC_REG_CTRL_IDX]  = IPC_RX_CTRL_INIT;
            cpu_enable_irq();
            return ERR_OK;
        }
    }
    return ERR_NOMEM;
}

static int periph1_init(void)
{
    volatile uint32_t *p1 = (volatile uint32_t *)PERIPH1_BASE;
    p1[0]  = (2U << 4);
    p1[22] = 0U;
    p1[13] = 0x10U;
    p1[12] = 0U;
    p1[1]  = 4U;
    return ERR_OK;
}

static int ts_queues_init(void)
{
    DEMUX_REG(DEMUX_REG_GLB_CTRL)     = DEMUX_GLB_CTRL_INIT;
    DEMUX_REG(DEMUX_REG_GLB_IRQ_MASK) = GLB_IRQ_MASK_INIT;
    for (int ch = 0; ch < MAX_SESSIONS; ch++) {
        volatile uint32_t *desc = (volatile uint32_t *)(SHARED_DRAM_BASE + TS_RING_DESC_OFF + (ch * TS_RING_DESC_STRIDE));
        desc[0] = SHARED_DRAM_BASE + (ch * TS_RING_BUF_SIZE);
        desc[1] = SHARED_DRAM_BASE + (ch * TS_RING_BUF_SIZE);
        desc[2] = TS_RING_BUF_SIZE;
    }
    return ERR_OK;
}

static int periph2_init(void)
{
    PERIPH2_REG(DEMUX_REG_GLB_CTRL)     = PERIPH2_GLB_CTRL_INIT;
    PERIPH2_REG(DEMUX_REG_GLB_IRQ_MASK) = GLB_IRQ_MASK_INIT;
    return ERR_OK;
}

/* =========================================================================
 * Debug Ring
 * ========================================================================= */
static void debug_ring_init(void)
{
    g_debug_ring->head  = 0;
    g_debug_ring->magic = 0xDEB60001UL;
}

static void debug_ring_putc(char c)
{
    uint32_t pos = g_debug_ring->head;
    g_debug_ring->data[pos & (DEBUG_RING_SIZE - 1)] = (uint8_t)c;
    g_debug_ring->head = (pos + 1) & (DEBUG_RING_SIZE - 1);
}

static void debug_ring_puts(const char *s)
{
    while (*s)
        debug_ring_putc(*s++);
}

/* =========================================================================
 * Command Handlers
 * ========================================================================= */
static void copy_padded_str(volatile uint8_t *dst, const char *src, size_t max_len)
{
    size_t i = 0;
    while (i < max_len && src[i] != '\0') {
        dst[i] = (uint8_t)src[i];
        i++;
    }
    while (i < max_len)
        dst[i++] = 0;
}

static int handle_get_fw_info(volatile uint8_t *out, const volatile uint8_t *in, uint16_t arg_len)
{
    (void)in; (void)arg_len;
    out[0] = g_fw_major;
    out[1] = g_fw_minor;
    copy_padded_str(&out[2],  g_fw_name, FW_INFO_NAME_LEN);
    copy_padded_str(&out[22], g_fw_date, FW_INFO_DATE_LEN);
    copy_padded_str(&out[33], g_fw_time, FW_INFO_TIME_LEN);
    return ERR_OK;
}

static int handle_get_sp_state(volatile uint8_t *out, const volatile uint8_t *in, uint16_t arg_len)
{
    (void)in; (void)arg_len;
    volatile uint32_t *out32 = (volatile uint32_t *)out;
    for (int ch = 0; ch < MAX_SESSIONS; ch++) {
        out32[ch * 2]     = g_sessions[ch].is_active;
        out32[ch * 2 + 1] = ((uint32_t)g_sessions[ch].filter_id << 16) | g_sessions[ch].pid_filter;
    }
    out32[16] = g_tick_offset;
    return ERR_OK;
}

static int handle_create_session(volatile uint8_t *out, const volatile uint8_t *in, uint16_t arg_len)
{
    (void)arg_len;
    int ch = 0;
    while (ch < MAX_SESSIONS && g_sessions[ch].is_active != 0)
        ch++;
    if (ch >= MAX_SESSIONS) return ERR_ENOSPC;
    g_sessions[ch].is_active    = 1;
    g_sessions[ch].session_type = *(const volatile uint16_t *)in;
    g_sessions[ch].zc_lli_addr  = 0;
    g_sessions[ch].priv_len     = 0;
    out[0] = (uint8_t)ch;
    return ERR_OK;
}

static int handle_delete_session(volatile uint8_t *out, const volatile uint8_t *in, uint16_t arg_len)
{
    (void)out; (void)arg_len;
    uint8_t ch = in[0];
    if (ch >= MAX_SESSIONS) return ERR_EINVAL;
    DEMUX_REG(DEMUX_REG_CH_ENABLE) &= ~(1U << ch);
    g_sessions[ch].is_active   = 0;
    g_sessions[ch].zc_lli_addr = 0;
    return ERR_OK;
}

static int handle_add_filter(volatile uint8_t *out, const volatile uint8_t *in, uint16_t arg_len)
{
    (void)arg_len;
    uint8_t ch = in[0];
    if (ch >= MAX_SESSIONS || !g_sessions[ch].is_active) return ERR_EINVAL;
    uint16_t pid = *(const volatile uint16_t *)(in + 2);
    g_sessions[ch].pid_filter = pid;
    g_sessions[ch].filter_id  = (uint16_t)(ch + 1);
    volatile uint32_t *slot_reg = (volatile uint32_t *)(TS_QUEUE_BASE + DEMUX_SLOT_CFG_OFF + (ch * DEMUX_SLOT_CFG_STRIDE));
    slot_reg[0] = pid;
    *(volatile uint16_t *)out = g_sessions[ch].filter_id;
    return ERR_OK;
}

static int handle_delete_filter(volatile uint8_t *out, const volatile uint8_t *in, uint16_t arg_len)
{
    (void)out; (void)arg_len;
    uint8_t ch = in[0];
    if (ch >= MAX_SESSIONS) return ERR_EINVAL;
    g_sessions[ch].pid_filter = 0;
    g_sessions[ch].filter_id  = 0;
    return ERR_OK;
}

static int handle_set_session_data(volatile uint8_t *out, const volatile uint8_t *in, uint16_t arg_len)
{
    (void)out; (void)arg_len;
    uint8_t ch  = in[0];
    uint8_t len = in[1];
    if (ch >= MAX_SESSIONS || len > MAX_PRIV_DATA_LEN) return ERR_EINVAL;
    for (uint8_t i = 0; i < len; i++)
        g_sessions[ch].priv_data[i] = in[2 + i];
    g_sessions[ch].priv_len = len;
    return ERR_OK;
}

static int handle_start_session(volatile uint8_t *out, const volatile uint8_t *in, uint16_t arg_len)
{
    (void)out; (void)arg_len;
    uint8_t ch = in[0];
    if (ch >= MAX_SESSIONS || !g_sessions[ch].is_active) return ERR_EINVAL;
    DEMUX_REG(DEMUX_REG_CH_ENABLE) &= ~(1U << ch);
    DEMUX_REG(DEMUX_REG_DMA_TRIG)   = DMA_TRIG_CH_MASK(ch);
    DEMUX_REG(DEMUX_REG_CH_IRQ_EN)  = (1U << ch);
    DEMUX_REG(DEMUX_REG_CH_ENABLE) |= (1U << ch);
    return ERR_OK;
}

static int handle_stop_session(volatile uint8_t *out, const volatile uint8_t *in, uint16_t arg_len)
{
    (void)out; (void)arg_len;
    uint8_t ch = in[0];
    if (ch >= MAX_SESSIONS) return ERR_EINVAL;
    DEMUX_REG(DEMUX_REG_CH_ENABLE) &= ~(1U << ch);
    return ERR_OK;
}

static int handle_create_zc_session(volatile uint8_t *out, const volatile uint8_t *in, uint16_t arg_len)
{
    (void)arg_len;
    int ch = 0;
    while (ch < MAX_SESSIONS && g_sessions[ch].is_active != 0)
        ch++;
    if (ch >= MAX_SESSIONS) return ERR_ENOSPC;
    g_sessions[ch].is_active    = 1;
    g_sessions[ch].session_type = *(const volatile uint16_t *)(in + 2);
    g_sessions[ch].zc_lli_addr  = 0;
    out[0] = (uint8_t)ch;
    return ERR_OK;
}

static int handle_add_zc_llis_req(volatile uint8_t *out, const volatile uint8_t *in, uint16_t arg_len)
{
    (void)out; (void)arg_len;
    uint32_t ch       = *(const volatile uint32_t *)in;
    uint32_t lli_addr = *(const volatile uint32_t *)(in + 4);
    if (ch >= MAX_SESSIONS || !g_sessions[ch].is_active) return ERR_EINVAL;
    g_sessions[ch].zc_lli_addr = lli_addr;
    return ERR_OK;
}

static int handle_get_session_data(volatile uint8_t *out, const volatile uint8_t *in, uint16_t arg_len)
{
    (void)arg_len;
    uint8_t ch = in[0];
    if (ch >= MAX_SESSIONS || !g_sessions[ch].is_active) return ERR_EINVAL;
    uint8_t len = g_sessions[ch].priv_len;
    out[0] = len;
    for (uint8_t i = 0; i < len; i++)
        out[1 + i] = g_sessions[ch].priv_data[i];
    return ERR_OK;
}

/* =========================================================================
 * Command Table
 * ========================================================================= */
static cmd_entry_t g_cmd_table[MAX_COMMANDS]  
    __attribute__((section(".cmd_table"))) = {
    [0]  = { NULL,                     0x0000, 0x0000 },
    [1]  = { handle_get_fw_info,       0x0001, 0x0034 },
    [2]  = { handle_get_sp_state,      0x0001, 0x0048 },
    [3]  = { handle_create_session,    0x000C, 0x0008 },
    [4]  = { handle_delete_session,    0x0001, 0x0004 },
    [5]  = { handle_add_filter,        0x0008, 0x0008 },
    [6]  = { handle_delete_filter,     0x0002, 0x0004 },
    [7]  = { handle_set_session_data,  0x00FC, 0x0004 },
    [8]  = { handle_start_session,     0x0001, 0x0004 },
    [9]  = { handle_stop_session,      0x0001, 0x0004 },
    [10] = { handle_create_zc_session, 0x0004, 0x0008 },
    [11] = { handle_add_zc_llis_req,   0x0008, 0x0004 },
    [12] = { handle_get_session_data,  0x00FC, 0x0100 },
};

/* =========================================================================
 * Dispatcher & Main
 * ========================================================================= */
static void cmd_mailbox_process(void)
{
    volatile uint16_t *in_buf  = SRAM_MBOX_IN;
    volatile uint16_t *out_buf = SRAM_MBOX_OUT;
    uint16_t cmd_id  = in_buf[0];
    uint16_t arg_len = in_buf[1];
    int status = ERR_EINVAL;

    if (cmd_id > 0 && cmd_id < MAX_COMMANDS && g_cmd_table[cmd_id].handler != NULL) {
        uint16_t exp = g_cmd_table[cmd_id].expected_arg;
        if (exp == 0x00FC || exp == CMD_ARG_VAR_LEN || exp == arg_len) {
            status = g_cmd_table[cmd_id].handler(
                (volatile uint8_t *)(out_buf + 4),
                (const volatile uint8_t *)(in_buf + 2),
                arg_len);
        }
    }

    out_buf[0] = cmd_id;
    out_buf[1] = (status >= 0) ? g_cmd_table[cmd_id].reply_len : CMD_REPLY_ERR_LEN;
    *(volatile int32_t *)(out_buf + 2) = status;

    if (status < 0) {
        g_uart_cr_flag = 1;
        fw_printf("cmd_handler.c: Cmd %d error %d\n", cmd_id, status);
        debug_ring_puts("cmd error\n");
    }
    notify_host_cpu();
}

static void handle_demux_dma_events(void)
{
    uint32_t mask = g_demux_irq_mask;
    g_demux_irq_mask = 0;
    for (int ch = 0; ch < MAX_SESSIONS; ch++) {
        if ((mask & (1U << ch)) && g_sessions[ch].is_active) {
            volatile uint32_t *desc = (volatile uint32_t *)(SHARED_DRAM_BASE + TS_RING_DESC_OFF + (ch * TS_RING_DESC_STRIDE));
            desc[1] = desc[0];
            if (g_sessions[ch].zc_lli_addr != 0) {
                volatile uint32_t *lli = (volatile uint32_t *)g_sessions[ch].zc_lli_addr;
                lli[3] |= ZC_LLI_FLAG_COMPLETED;
            }
            event_ring_push(EVENT_TYPE_DEMUX_DATA, (uint8_t)ch, (uint8_t)g_sessions[ch].filter_id);
        }
    }
}

static uint32_t wait_irq_event(uint32_t mask)
{
    while ((g_irq_events & mask) == 0) {}
    return g_irq_events & mask;
}

static void clear_irq_event(uint32_t mask)
{
    cpu_disable_irq();
    g_irq_events &= ~mask;
    cpu_enable_irq();
}

int main(void)
{
    volatile uint8_t *p = (volatile uint8_t *)0xFFF02000;
    int err,i;
    for (i = 0; i < 2048; i++)
        p[i] = (uint8_t)(i & 0xFF);
    debug_ring_init();
    debug_ring_puts("tb100_sp_fw started\n");

    uart_init();
    uart_puts("* _init_startup() *\n");
    print_banner();

    err = periph2_init();
    if (err == ERR_OK) err = ts_queues_init();
    if (err == ERR_OK) err = periph1_init();

    if (err == ERR_OK) {
        g_tick_offset = 0;
        timer_init(0, TIMER_DEFAULT_LIMIT, 1);
        fw_printf("Init complete\n");
        debug_ring_puts("Init complete\n");
        mailbox_init();

        while (1) {
            uint32_t ev = wait_irq_event(IRQ_EVENT_ALL_MASK);
            if (ev & IRQ_EVENT_MAILBOX) {
                clear_irq_event(IRQ_EVENT_MAILBOX);
                cmd_mailbox_process();
            }
            if (ev & IRQ_EVENT_DEMUX_DMA) {
                clear_irq_event(IRQ_EVENT_DEMUX_DMA);
                handle_demux_dma_events();
            }
            if (ev & IRQ_EVENT_PERIPH2) {
                clear_irq_event(IRQ_EVENT_PERIPH2);
                g_periph2_irq_mask = 0;
                notify_host_cpu();
            }
        }
    }

    fw_printf("exit with error: %d\n", err);
    SYS_ERR_CODE   = (uint32_t)err;
    SYS_ERR_STATUS = SYS_ERR_FATAL_FLAG;
    while (1) {
        __builtin_arc_sr(STATUS32_HALT_BIT, AUX_STATUS32);
    }
    return err;
}
