#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/fs.h>
#include <linux/cdev.h>
#include <linux/device.h>
#include <linux/io.h>
#include <linux/uaccess.h>

#define DEVICE_NAME     "arc_debug"
#define DEBUG_PHYS      0xFFF00400UL          /* frei, parallel möglich */
#define DEBUG_SIZE      0x00000800UL          /* 2 KB für Ringpuffer */

static void __iomem *debug_virt;
static dev_t dev_num;
static struct cdev debug_cdev;
static struct class *debug_class;

static ssize_t debug_read(struct file *file, char __user *buf,
                          size_t count, loff_t *ppos)
{
    if (*ppos >= DEBUG_SIZE)
        return 0;
    count = min(count, (size_t)(DEBUG_SIZE - *ppos));
    if (copy_to_user(buf, debug_virt + *ppos, count))
        return -EFAULT;
    *ppos += count;
    return count;
}

static ssize_t debug_write(struct file *file, const char __user *buf,
                           size_t count, loff_t *ppos)
{
    if (*ppos >= DEBUG_SIZE)
        return -ENOSPC;
    count = min(count, (size_t)(DEBUG_SIZE - *ppos));
    if (copy_from_user(debug_virt + *ppos, buf, count))
        return -EFAULT;
    *ppos += count;
    return count;
}

static loff_t debug_llseek(struct file *file, loff_t off, int whence)
{
    return generic_file_llseek_size(file, off, whence, DEBUG_SIZE, DEBUG_SIZE);
}

static const struct file_operations debug_fops = {
    .owner  = THIS_MODULE,
    .read   = debug_read,
    .write  = debug_write,
    .llseek = debug_llseek,
};

static int __init debug_init(void)
{
    int ret;

    debug_virt = ioremap(DEBUG_PHYS, DEBUG_SIZE);
    if (!debug_virt)
        return -ENOMEM;

    ret = alloc_chrdev_region(&dev_num, 0, 1, DEVICE_NAME);
    if (ret)
        goto err_unmap;

    cdev_init(&debug_cdev, &debug_fops);
    ret = cdev_add(&debug_cdev, dev_num, 1);
    if (ret)
        goto err_unreg;

    debug_class = class_create(THIS_MODULE, DEVICE_NAME);
    if (IS_ERR(debug_class)) {
        ret = PTR_ERR(debug_class);
        goto err_cdev;
    }

    device_create(debug_class, NULL, dev_num, NULL, DEVICE_NAME);
    pr_info("arc_debug: mapped 0x%lx (%zu bytes) -> /dev/%s\n",
            DEBUG_PHYS, DEBUG_SIZE, DEVICE_NAME);
    return 0;

err_cdev:
    cdev_del(&debug_cdev);
err_unreg:
    unregister_chrdev_region(dev_num, 1);
err_unmap:
    iounmap(debug_virt);
    return ret;
}

static void __exit debug_exit(void)
{
    device_destroy(debug_class, dev_num);
    class_destroy(debug_class);
    cdev_del(&debug_cdev);
    unregister_chrdev_region(dev_num, 1);
    iounmap(debug_virt);
}

module_init(debug_init);
module_exit(debug_exit);
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("Parallel ARC debug ring buffer driver");
