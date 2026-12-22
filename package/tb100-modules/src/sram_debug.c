#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/fs.h>
#include <linux/cdev.h>
#include <linux/device.h>
#include <linux/io.h>
#include <linux/uaccess.h>
#include <linux/firmware.h>
#include <linux/delay.h>

#define DEVICE_NAME         "arc_debug"

/* Bereiche */
#define DEBUG_PHYS          0xFFF02000UL
#define DEBUG_SIZE          0x800UL

#define IRAM_PHYS           0x000F0000UL
#define IRAM_SIZE           0x10000UL

#define RESET_PHYS          0xFF10600CUL

static void __iomem *debug_virt;
static void __iomem *iram_virt;
static void __iomem *reset_reg;

static dev_t dev_num;
static struct cdev debug_cdev;
static struct class *debug_class;

/* Modul-Parameter: Firmware-Dateiname (optional) */
static char *fw_name;
module_param(fw_name, charp, 0444);
MODULE_PARM_DESC(fw_name, "Optional firmware file to load (e.g. tb100_sp_fw.hex)");

/* Einfache sichere Kopierfunktionen (3.10.56-safe) */
static int safe_to_user(void __user *to, const void *from, size_t n)
{
    if (!access_ok(VERIFY_WRITE, to, n))
        return -EFAULT;
    memcpy((void __force *)to, from, n);
    return 0;
}

static int safe_from_user(void *to, const void __user *from, size_t n)
{
    if (!access_ok(VERIFY_READ, from, n))
        return -EFAULT;
    memcpy(to, (const void __force *)from, n);
    return 0;
}

/* Sehr einfacher IHEX-Loader (nur Data-Records) */
static int load_ihex_to_iram(const struct firmware *fw)
{
    const u8 *data = fw->data;
    size_t size = fw->size;
    size_t i = 0;
    uint32_t upper = 0;
    int loaded = 0;

    pr_info("arc_debug: parsing %zu bytes of IHEX\n", size);

    while (i < size) {
        /* Suche nach ':' */
        while (i < size && data[i] != ':')
            i++;
        if (i >= size)
            break;
        i++; /* ':' überspringen */

        /* Mindestens 8 Zeichen für LLAAAATT */
        if (i + 8 > size)
            break;

        unsigned int rec_len, addr, type;
        char hdr[9];
        memcpy(hdr, &data[i], 8);
        hdr[8] = '\0';

        if (sscanf(hdr, "%02x%04x%02x", &rec_len, &addr, &type) != 3) {
            i += 8;
            continue;
        }
        i += 8;

        if (type == 0x00) {                 /* Data Record */
            uint32_t off = upper + addr;
            unsigned int j;
            if (off + rec_len <= IRAM_SIZE && i + rec_len * 2 <= size) {
                for (j = 0; j < rec_len; j++) {
                    char byte_str[3] = { data[i], data[i+1], '\0' };
                    unsigned int byte;
                    if (sscanf(byte_str, "%02x", &byte) == 1) {
                        writeb((u8)byte, iram_virt + off + j);
                        loaded++;
                    }
                    i += 2;
                }
            } else {
                i += rec_len * 2;
            }
        } else if (type == 0x04 && i + 4 <= size) { /* Extended Linear Address */
            char seg_str[5];
            unsigned int seg;
            memcpy(seg_str, &data[i], 4);
            seg_str[4] = '\0';
            if (sscanf(seg_str, "%04x", &seg) == 1)
                upper = (uint32_t)seg << 16;
            i += 4;
        } else if (type == 0x01) {          /* EOF */
            break;
        } else {
            /* Unbekannter Typ – überspringen */
            i += rec_len * 2;
        }

        /* Rest der Zeile (Checksum + Zeilenumbruch) überspringen */
        while (i < size && data[i] != '\n' && data[i] != '\r' && data[i] != ':')
            i++;
    }

    pr_info("arc_debug: loaded %d bytes into IRAM (upper=0x%x)\n", loaded, upper);
    return (loaded > 0) ? 0 : -EINVAL;
}

static ssize_t debug_read(struct file *file, char __user *buf,
                          size_t count, loff_t *ppos)
{
    if (*ppos >= DEBUG_SIZE)
        return 0;
    count = min_t(size_t, count, DEBUG_SIZE - *ppos);
    if (safe_to_user(buf, debug_virt + *ppos, count))
        return -EFAULT;
    *ppos += count;
    return count;
}

static ssize_t debug_write(struct file *file, const char __user *buf,
                           size_t count, loff_t *ppos)
{
    if (*ppos >= DEBUG_SIZE)
        return -ENOSPC;
    count = min_t(size_t, count, DEBUG_SIZE - *ppos);
    if (safe_from_user(debug_virt + *ppos, buf, count))
        return -EFAULT;
    *ppos += count;
    return count;
}

static const struct file_operations debug_fops = {
    .owner = THIS_MODULE,
    .read  = debug_read,
    .write = debug_write,
};

static int __init debug_init(void)
{
    int ret;
    const struct firmware *fw = NULL;

    pr_info("arc_debug: initializing\n");

    /* Debug-Ring immer mappen */
    debug_virt = ioremap(DEBUG_PHYS, DEBUG_SIZE);
    if (!debug_virt) {
        pr_err("arc_debug: failed to map debug ring at 0x%lx\n", DEBUG_PHYS);
        return -ENOMEM;
    }
    pr_info("arc_debug: debug ring mapped at 0x%lx (%lu bytes)\n",
            DEBUG_PHYS, (unsigned long)DEBUG_SIZE);

    /* Aktuellen Ring-Status ausgeben */
    {
        uint32_t magic = readl(debug_virt + 4);
        uint32_t head  = readl(debug_virt);
        pr_info("arc_debug: current ring magic=0x%08x head=%u\n", magic, head);
    }

    /* Optional: Firmware laden */
    if (fw_name && *fw_name) {
        pr_info("arc_debug: firmware parameter given: '%s'\n", fw_name);

        iram_virt = ioremap(IRAM_PHYS, IRAM_SIZE);
        reset_reg = ioremap(RESET_PHYS, 4);
        if (!iram_virt || !reset_reg) {
            pr_err("arc_debug: failed to map IRAM or reset register\n");
            ret = -ENOMEM;
            goto err_unmap;
        }
        pr_info("arc_debug: IRAM and reset register mapped\n");

        /* ARC im Reset halten */
        pr_info("arc_debug: holding ARC600 in reset\n");
        writel(0, reset_reg);
        msleep(10);

        pr_info("arc_debug: requesting firmware '%s'\n", fw_name);
        ret = request_firmware(&fw, fw_name, NULL);
        if (ret) {
            pr_err("arc_debug: request_firmware('%s') failed: %d\n", fw_name, ret);
            goto err_unmap;
        }
        pr_info("arc_debug: firmware size = %zu bytes\n", fw->size);

        ret = load_ihex_to_iram(fw);
        release_firmware(fw);
        if (ret) {
            pr_err("arc_debug: failed to load IHEX into IRAM: %d\n", ret);
            goto err_unmap;
        }

        /* Reset freigeben */
        pr_info("arc_debug: releasing ARC600 from reset\n");
        writel(1, reset_reg);
        msleep(50);
        pr_info("arc_debug: ARC600 released, firmware should be running\n");
    } else {
        pr_info("arc_debug: no firmware parameter, only debug ring available\n");
    }

    /* Character Device anlegen */
    ret = alloc_chrdev_region(&dev_num, 0, 1, DEVICE_NAME);
    if (ret) {
        pr_err("arc_debug: alloc_chrdev_region failed: %d\n", ret);
        goto err_unmap;
    }

    cdev_init(&debug_cdev, &debug_fops);
    ret = cdev_add(&debug_cdev, dev_num, 1);
    if (ret) {
        pr_err("arc_debug: cdev_add failed: %d\n", ret);
        goto err_unreg;
    }

    debug_class = class_create(THIS_MODULE, DEVICE_NAME);
    if (IS_ERR(debug_class)) {
        ret = PTR_ERR(debug_class);
        pr_err("arc_debug: class_create failed\n");
        goto err_cdev;
    }

    device_create(debug_class, NULL, dev_num, NULL, DEVICE_NAME);
    pr_info("arc_debug: /dev/%s ready\n", DEVICE_NAME);
    return 0;

err_cdev:
    cdev_del(&debug_cdev);
err_unreg:
    unregister_chrdev_region(dev_num, 1);
err_unmap:
    if (debug_virt)
        iounmap(debug_virt);
    if (iram_virt)
        iounmap(iram_virt);
    if (reset_reg)
        iounmap(reset_reg);
    return ret;
}

static void __exit debug_exit(void)
{
    device_destroy(debug_class, dev_num);
    class_destroy(debug_class);
    cdev_del(&debug_cdev);
    unregister_chrdev_region(dev_num, 1);
    if (debug_virt) iounmap(debug_virt);
    if (iram_virt)  iounmap(iram_virt);
    if (reset_reg)  iounmap(reset_reg);
}

module_init(debug_init);
module_exit(debug_exit);

MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("ARC debug ring + optional firmware loader");
MODULE_PARM_DESC(fw_name, "Firmware file to load into IRAM (optional)");
