#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/mman.h>

/* Exact Physical Addresses from /proc/iomem (fff00000.tb10x-stream-proc) */
#define ARC_IRAM_PHYS    0x000F0000UL  /* 000f0000-000fffff : ARC600 IRAM (64 KB) */
#define ARC_IRAM_SIZE    0x00010000UL

#define ARC_RESET_PAGE   0xFF106000UL  /* ff10600c : ARC600 Reset/Run Control */
#define ARC_RESET_OFF    0x0000000CUL

#define IPC_IRQ_PAGE     0xFE001000UL  /* fe001018 : Host -> ARC600 IRQ Trigger */
#define IPC_IRQ_OFF      0x00000018UL

#define SRAM_PHYS_BASE   0xFFF00000UL  /* fff00000-fff00304 : Mailbox + Event Ring */
#define SRAM_MAP_SIZE    0x00001000UL

#define MBOX_IN_OFFSET   0x000UL
#define MBOX_OUT_OFFSET  0x100UL

static uint8_t parse_hex_byte(const char *p)
{
    char buf[3] = { p[0], p[1], '\0' };
    return (uint8_t)strtoul(buf, NULL, 16);
}

static int load_ihex_firmware(const char *hex_path, volatile uint8_t *iram_base, size_t iram_size)
{
    FILE *fp = fopen(hex_path, "r");
    if (!fp) {
        perror("fopen(firmware.hex)");
        return -1;
    }

    char line[512];
    uint32_t upper_addr = 0;
    size_t total_bytes = 0;

    while (fgets(line, sizeof(line), fp)) {
        if (line[0] != ':') continue;

        uint8_t len   = parse_hex_byte(&line[1]);
        uint16_t addr = ((uint16_t)parse_hex_byte(&line[3]) << 8) | parse_hex_byte(&line[5]);
        uint8_t type  = parse_hex_byte(&line[7]);

        if (type == 0x00) {
            uint32_t phys_off = upper_addr + addr;
            if (phys_off + len > iram_size) {
                fprintf(stderr, "Error: Address 0x%08x exceeds 64 KB IRAM!\n", phys_off);
                fclose(fp);
                return -1;
            }
            for (uint8_t i = 0; i < len; i++) {
                iram_base[phys_off + i] = parse_hex_byte(&line[9 + i * 2]);
            }
            total_bytes += len;
        } else if (type == 0x01) {
            break;
        } else if (type == 0x04) {
            uint16_t high = ((uint16_t)parse_hex_byte(&line[9]) << 8) | parse_hex_byte(&line[11]);
            upper_addr = (uint32_t)high << 16;
        }
    }

    fclose(fp);
    __sync_synchronize();
    printf("Loaded %zu bytes from '%s' into ARC600 IRAM (0x000F0000).\n", total_bytes, hex_path);
    return 0;
}

static int send_mbox_cmd(volatile uint8_t *sram_base,
                         volatile uint32_t *irq_reg,
                         uint16_t cmd_id,
                         uint16_t arg_len,
                         const void *in_payload,
                         size_t in_bytes)
{
    volatile uint16_t *in_buf  = (volatile uint16_t *)(sram_base + MBOX_IN_OFFSET);
    volatile uint16_t *out_buf = (volatile uint16_t *)(sram_base + MBOX_OUT_OFFSET);

    out_buf[0] = 0xFFFF;
    out_buf[1] = 0;
    *(volatile int32_t *)(out_buf + 2) = -1;

    in_buf[0] = cmd_id;
    in_buf[1] = arg_len;
    if (in_payload && in_bytes > 0) {
        memcpy((void *)(in_buf + 2), in_payload, in_bytes);
    }

    __sync_synchronize();
    *irq_reg = 0x10U; /* Exact value written by kernel xfer(): *(uint32_t *)reg = 0x10 */

    for (int i = 0; i < 500; i++) {
        usleep(1000);
        __sync_synchronize();
        if (out_buf[0] == cmd_id) {
            int32_t ret = *(volatile int32_t *)(out_buf + 2);
            printf("[CMD %2u] Reply len=%u, ret_code=%d\n", out_buf[0], out_buf[1], ret);
            if (cmd_id == 1 && ret == 0) {
                volatile uint8_t *info = (volatile uint8_t *)(out_buf + 4);
                printf("         -> FW Version %u.%u: %.20s | %.11s | %.8s\n",
                       info[0], info[1], &info[2], &info[22], &info[33]);
            }
            return ret;
        }
    }

    printf("[CMD %2u] Timeout waiting for ARC600 response!\n", cmd_id);
    return -1;
}

int main(int argc, char *argv[])
{
    const char *fw_file = (argc > 1) ? argv[1] : "/lib/firmware/tb100_sp_fw.hex";

    int fd = open("/dev/mem", O_RDWR | O_SYNC);
    if (fd < 0) {
        perror("open(/dev/mem)");
        return 1;
    }

    volatile uint8_t *iram    = mmap(NULL, ARC_IRAM_SIZE, PROT_READ | PROT_WRITE, MAP_SHARED, fd, ARC_IRAM_PHYS);
    volatile uint8_t *rst_pg  = mmap(NULL, 0x1000, PROT_READ | PROT_WRITE, MAP_SHARED, fd, ARC_RESET_PAGE);
    volatile uint8_t *irq_pg  = mmap(NULL, 0x1000, PROT_READ | PROT_WRITE, MAP_SHARED, fd, IPC_IRQ_PAGE);
    volatile uint8_t *sram    = mmap(NULL, SRAM_MAP_SIZE, PROT_READ | PROT_WRITE, MAP_SHARED, fd, SRAM_PHYS_BASE);

    if (iram == MAP_FAILED || rst_pg == MAP_FAILED || irq_pg == MAP_FAILED || sram == MAP_FAILED) {
        perror("mmap");
        close(fd);
        return 1;
    }

    volatile uint32_t *reset_reg = (volatile uint32_t *)(rst_pg + ARC_RESET_OFF);
    volatile uint32_t *irq_reg   = (volatile uint32_t *)(irq_pg + IPC_IRQ_OFF);

    printf("Holding ARC600 in reset (0xFF10600C = 0)...\n");
    *reset_reg = 0;
    __sync_synchronize();
    usleep(10000);

    if (load_ihex_firmware(fw_file, iram, ARC_IRAM_SIZE) != 0) {
        return 1;
    }

    printf("Releasing ARC600 reset (0xFF10600C = 1)...\n");
    *reset_reg = 1;
    __sync_synchronize();
    usleep(50000);

    printf("Sending Kernel IPC Commands...\n");
    send_mbox_cmd(sram, irq_reg, 1, 0, NULL, 0); /* Cmd 1: sp_cmd_get_fw_info */
    send_mbox_cmd(sram, irq_reg, 2, 0, NULL, 0); /* Cmd 2: sp_cmd_get_sp_state */

    munmap((void *)sram, SRAM_MAP_SIZE);
    munmap((void *)irq_pg, 0x1000);
    munmap((void *)rst_pg, 0x1000);
    munmap((void *)iram, ARC_IRAM_SIZE);
    close(fd);
    return 0;
}

