#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <arpa/inet.h>
#include <sys/stat.h>
#include <sys/ioctl.h>
#include <sys/file.h>
#include <mtd/mtd-user.h>

#define IH_MAGIC 0x27051956
#define IH_NMLEN 32

struct uimage_header {
    uint32_t ih_magic;   /* Image Header Magic Number (0x27051956) */
    uint32_t ih_hcrc;    /* Image Header CRC Checksum */
    uint32_t ih_time;    /* Image Creation Timestamp */
    uint32_t ih_size;    /* Image Data Size */
    uint32_t ih_load;    /* Data Load Address */
    uint32_t ih_ep;      /* Entry Point Address */
    uint32_t ih_dcrc;    /* Image Data CRC Checksum */
    uint8_t  ih_os;      /* Operating System */
    uint8_t  ih_arch;    /* CPU architecture */
    uint8_t  ih_type;    /* Image Type */
    uint8_t  ih_comp;    /* Compression Type */
    uint8_t  ih_name[IH_NMLEN]; /* Image Name */
};

struct flash_partition {
    char name[8];
    uint32_t offset;
    uint32_t size;
    uint32_t load_addr;
    uint32_t boot_addr;
};

struct flash_meta_data {
    char ID[2];
    uint16_t tag;
    uint32_t xtal_clk_hz;
    uint32_t spi_clk_hz;
    uint32_t pll_cfg[2][4];
    uint32_t ddr_cfg[2][32];
    uint32_t max_partitions;
    struct flash_partition part[15];
};

struct tb100_mtd_desc {
    struct mtd_info_user ui;
    int id;
    int fd;
    size_t size;
    size_t eb_size;
    char *name;
    int isNAND;
    int bb;
};

static int verbose = 0;
static struct flash_meta_data sf_mdata;

void usage(const char *prog_name) {
    puts("Abilis System TB10X firmware update tool");
    printf("Usage: %s <command> [options]\n", prog_name);
    puts(" commands:");
    puts("   update   : update MTD partition (includes CRC & verify)");
    puts("   read     : read MTD partition");
    puts("   activate : activate MTD partition for next reboot");
    puts("   compare  : compare MTD partition content with file content");
    puts("   list     : list MTD partitions and active flags");
    putchar('\n');
    puts(" options:");
    puts("   -a             : activate specified partition for next reboot during update command");
    puts("   -n <part_name> : pass MTD device identified by partition name");
    puts("   -f <file>      : binary file, required for: update, read, compare commands");
    puts("   -v             : verbose output");
    putchar('\n');
}
int mtd_open(const char *mtdpath) {
    int fd = open(mtdpath, O_RDWR | O_SYNC);
    if (fd >= 0) {
        /* Exklusives Locking gegen parallele Zugriffe */
        if (flock(fd, LOCK_EX | LOCK_NB) < 0) {
            close(fd);
            return -1;
        }
    }
    return fd;
}

int mtd_close(struct tb100_mtd_desc *mtd) {
    if (!mtd || mtd->fd < 0) {
        return 0;
    }
    flock(mtd->fd, LOCK_UN);
    int ret = close(mtd->fd);
    mtd->fd = -1;
    return ret;
}

int mtd_write_block(int fd, off_t offset, const uint8_t *buf, size_t len) {
    if (lseek(fd, offset, SEEK_SET) < 0) {
        return -errno;
    }
    size_t written = 0;
    while (written < len) {
        ssize_t n = write(fd, buf + written, len - written);
        if (n <= 0) {
            return -errno;
        }
        written += (size_t)n;
    }
    return 0;
}

int mtd_read_block(int fd, off_t offset, uint8_t *buf, size_t len) {
    if (lseek(fd, offset, SEEK_SET) < 0) {
        return -errno;
    }
    size_t total = 0;
    while (total < len) {
        ssize_t n = read(fd, buf + total, len - total);
        if (n < 0) {
            return -errno;
        }
        if (n == 0) {
            break;
        }
        total += (size_t)n;
    }
    return (int)total;
}

int mtd_write(struct tb100_mtd_desc *mtd, int infd, size_t len) {
    if (!mtd || mtd->eb_size == 0) {
        return -1;
    }

    uint8_t *buf = malloc(mtd->eb_size);
    if (!buf) {
        return -errno;
    }

    loff_t offs = 0;
    size_t total_written = 0;
    int ret = 0;

    while (total_written < len) {
        if (offs >= (loff_t)mtd->size) {
            fprintf(stderr, "Error: Partition size exceeded (too many bad blocks?)\n");
            ret = -ENOSPC;
            break;
        }

        if (mtd->isNAND && (offs % mtd->eb_size == 0)) {
            int bad = ioctl(mtd->fd, MEMGETBADBLOCK, &offs);
            if (bad < 0) {
                ret = -errno;
                break;
            }
            if (bad == 1) {
                if (verbose) {
                    printf("mtd_write: skipped bad block found @ 0x%08llx\n", (unsigned long long)offs);
                }
                mtd->bb++;
                offs += mtd->eb_size;
                continue;
            }
        }

        memset(buf, 0xff, mtd->eb_size);
        ssize_t n = read(infd, buf, mtd->eb_size);
        if (n < 0) {
            ret = -errno;
            break;
        }
        if (n == 0) {
            break;
        }

        size_t write_len = mtd->isNAND ? mtd->eb_size : (size_t)n;
        if (mtd_write_block(mtd->fd, (off_t)offs, buf, write_len) < 0) {
            ret = -errno;
            break;
        }

        if (verbose) {
            printf("written %zu bytes @ 0x%llx\n", write_len, (unsigned long long)offs);
        }
        total_written += (size_t)n;
        offs += write_len;
        printf("PROGRESS:write:%d\n", (int)((total_written * 100) / len));
        fflush(stdout);
    }

    free(buf);
    return (ret < 0) ? ret : (int)total_written;
}

int mtd_read(struct tb100_mtd_desc *mtd, int outfd) {
    uint8_t buf[4096];
    ssize_t n;
    size_t bytes = 0;

    if (!mtd) {
        return -1;
    }

    lseek(mtd->fd, 0, SEEK_SET);
    while ((n = read(mtd->fd, buf, sizeof(buf))) > 0) {
        ssize_t w = write(outfd, buf, (size_t)n);
        if (w != n) {
            return -1;
        }
        bytes += (size_t)n;
    }
    return (n < 0) ? -1 : (int)bytes;
}

int mtd_erase_block(int fd, size_t offset, size_t eb_size) {
    struct erase_info_user ei;
    ei.start = (uint32_t)offset;
    ei.length = (uint32_t)eb_size;

    if (verbose) {
        printf("mtd_erase_block @0x%zx (len: 0x%zx) ... ", offset, eb_size);
    }

    int ret = ioctl(fd, MEMERASE, &ei);
    if (verbose) {
        puts(ret == 0 ? "done" : "failed");
    }
    return ret;
}

int mtd_erase(struct tb100_mtd_desc *mtd) {
    int ret = 0;
    loff_t offs = 0;

    while (offs < (loff_t)mtd->size) {
        if (mtd->isNAND) {
            int bad = ioctl(mtd->fd, MEMGETBADBLOCK, &offs);
            if (bad < 0) {
                return bad;
            }
            if (bad == 1) {
                if (verbose) {
                    printf("mtd_erase: skipped bad block found @ 0x%08llx\n", (unsigned long long)offs);
                }
                offs += mtd->eb_size;
                continue;
            }
        }

        ret = mtd_erase_block(mtd->fd, (size_t)offs, mtd->eb_size);
        if (ret < 0) {
            return ret;
        }
        printf("PROGRESS:erase:%d\n", (int)((offs * 100) / mtd->size));
        fflush(stdout);

        offs += mtd->eb_size;
    }
    return ret;
}
static uint32_t calc_crc32(uint32_t crc, const uint8_t *buf, size_t len) {
    crc = ~crc;
    for (size_t i = 0; i < len; i++) {
        crc ^= buf[i];
        for (int k = 0; k < 8; k++) {
            crc = (crc & 1) ? ((crc >> 1) ^ 0xedb88320) : (crc >> 1);
        }
    }
    return ~crc;
}

int verify_uimage_crc(const char *infile, size_t file_size) {
    if (file_size < sizeof(struct uimage_header)) {
        fprintf(stderr, "Error: File too small for uImage header\n");
        return -1;
    }

    int fd = open(infile, O_RDONLY);
    if (fd < 0) {
        return -1;
    }

    struct uimage_header hdr;
    if (read(fd, &hdr, sizeof(hdr)) != sizeof(hdr)) {
        close(fd);
        return -1;
    }

    if (ntohl(hdr.ih_magic) != IH_MAGIC) {
        fprintf(stderr, "Error: Invalid uImage magic (0x%08x != 0x%08x)\n",
                ntohl(hdr.ih_magic), IH_MAGIC);
        close(fd);
        return -1;
    }

    uint32_t expected_hcrc = ntohl(hdr.ih_hcrc);
    struct uimage_header hdr_copy = hdr;
    hdr_copy.ih_hcrc = 0;
    uint32_t actual_hcrc = calc_crc32(0, (const uint8_t *)&hdr_copy, sizeof(hdr_copy));

    if (actual_hcrc != expected_hcrc) {
        fprintf(stderr, "Error: uImage header CRC mismatch (calc: 0x%08x, hdr: 0x%08x)\n",
                actual_hcrc, expected_hcrc);
        close(fd);
        return -1;
    }

    uint32_t data_size = ntohl(hdr.ih_size);
    if (file_size < sizeof(struct uimage_header) + data_size) {
        fprintf(stderr, "Error: Truncated uImage (expected %zu bytes, got %zu bytes)\n",
                sizeof(struct uimage_header) + data_size, file_size);
        close(fd);
        return -1;
    }

    uint32_t expected_dcrc = ntohl(hdr.ih_dcrc);
    uint32_t actual_dcrc = 0;
    uint8_t buf[4096];
    size_t remaining = data_size;

    while (remaining > 0) {
        size_t to_read = (remaining > sizeof(buf)) ? sizeof(buf) : remaining;
        ssize_t n = read(fd, buf, to_read);
        if (n <= 0) {
            fprintf(stderr, "Error: Unexpected EOF while verifying uImage data CRC\n");
            close(fd);
            return -1;
        }
        actual_dcrc = calc_crc32(actual_dcrc, buf, (size_t)n);
        remaining -= (size_t)n;
    }

    close(fd);

    if (actual_dcrc != expected_dcrc) {
        fprintf(stderr, "Error: uImage data CRC mismatch (calc: 0x%08x, hdr: 0x%08x)\n",
                actual_dcrc, expected_dcrc);
        return -1;
    }

    if (verbose) {
        printf("uImage verified: '%.*s' (%u bytes, CRC32: 0x%08x OK)\n",
               IH_NMLEN, hdr.ih_name, data_size, actual_dcrc);
    }
    return 0;
}

int mtd_sanity_check(struct tb100_mtd_desc *mtd, const char *infile, size_t *fsize, int check_crc) {
    struct stat s;

    if (!infile) {
        errno = EINVAL;
        return -errno;
    }
    if (stat(infile, &s) != 0) {
        return -errno;
    }
    if (s.st_size == 0) {
        errno = EINVAL;
        return -errno;
    }
    if (mtd->size < (size_t)s.st_size) {
        errno = EFBIG;
        return -errno;
    }

    if (check_crc && mtd->name && strncmp(mtd->name, "uImage", 6) == 0) {
        if (verify_uimage_crc(infile, (size_t)s.st_size) != 0) {
            errno = EINVAL;
            return -errno;
        }
    }

    *fsize = (size_t)s.st_size;
    return 0;
}

int mtd_lookup(struct tb100_mtd_desc *mtd) {
    if (!mtd) {
        return -1;
    }

    FILE *fp = fopen("/proc/mtd", "r");
    if (!fp) {
        return -1;
    }

    char *line = NULL;
    size_t n = 0;
    int found = 0;
    int id = 0;
    unsigned int size = 0, eb_size = 0;
    char name[256] = {0};

    while (getline(&line, &n, fp) != -1 && !found) {
        /* %255[^\"] verhindert Stack-Buffer-Overflow */
        if (sscanf(line, "mtd%d: %x %x \"%255[^\"]\"", &id, &size, &eb_size, name) >= 4) {
            if (mtd->id == id || (mtd->name && strcasecmp(name, mtd->name) == 0)) {
                found = 1;
            }
        }
    }

    if (found) {
        mtd->id = id;
        mtd->size = size;
        mtd->eb_size = eb_size;
    }

    free(line);
    fclose(fp);
    return found ? 0 : -1;
}
int tb100_read_flash_header(void) {
    int fd = mtd_open("/dev/mtd0");
    if (fd < 0) {
        return -1;
    }
    int ret = mtd_read_block(fd, 0, (uint8_t *)&sf_mdata, sizeof(sf_mdata));
    flock(fd, LOCK_UN);
    close(fd);
    return (ret == (int)sizeof(sf_mdata)) ? 0 : -1;
}

int tb100_write_flash_header(void) {
    uint8_t *env = NULL;
    struct mtd_info_user ui;
    int ret = -1;

    int fd = mtd_open("/dev/mtd0");
    if (fd < 0) {
        return -1;
    }

    if (ioctl(fd, MEMGETINFO, &ui) == 0 && ui.erasesize > 0) {
        if (ui.type == MTD_NANDFLASH) {
            if (mtd_erase_block(fd, 0, ui.erasesize) == 0) {
                ret = mtd_write_block(fd, 0, (uint8_t *)&sf_mdata, sizeof(sf_mdata));
            }
        } else {
            env = malloc(0x1000);
            if (env && mtd_read_block(fd, 0x1000, env, 0x1000) == 0x1000) {
                if (mtd_erase_block(fd, 0, ui.erasesize) == 0) {
                    if (mtd_write_block(fd, 0x1000, env, 0x1000) == 0) {
                        ret = mtd_write_block(fd, 0, (uint8_t *)&sf_mdata, sizeof(sf_mdata));
                    }
                }
            }
        }
    }

    free(env);
    flock(fd, LOCK_UN);
    close(fd);
    return ret;
}

int tb100_activate_partition(struct tb100_mtd_desc *mtd) {
    if (!mtd || !mtd->name) {
        return -1;
    }

    uint16_t tag = sf_mdata.tag;
    if (strncmp(mtd->name, "uImage", 6) == 0) {
        tag = (((uint16_t)mtd->id - 1) & 0x0f) | (tag & 0xfff0);
    } else if (strncmp(mtd->name, "u-boot", 6) == 0) {
        tag = ((((uint16_t)mtd->id - 1) & 0x0f) << 4) | (tag & 0xff0f);
    } else {
        fprintf(stderr, "Error: activate partition failed: invalid partition name '%s'\n", mtd->name);
        return -1;
    }

    sf_mdata.tag = tag;
    int ret = tb100_write_flash_header();
    if (ret != 0) {
        fprintf(stderr, "Error: activate partition failed: %s\n", strerror(errno));
    }
    return ret;
}

int tb100_mtd_read(struct tb100_mtd_desc *mtd, const char *mtdpath, const char *outfile) {
    if (!outfile) {
        fprintf(stderr, "Error: missing output file (-f)\n");
        return -1;
    }

    if (verbose) {
        printf("Dumping '%s' (%s) to '%s'\n", mtdpath, mtd->name, outfile);
    }

    int outfd = open(outfile, O_RDWR | O_CREAT | O_TRUNC, 0644);
    if (outfd < 0) {
        fprintf(stderr, "Error: %s\n", strerror(errno));
        return -1;
    }

    int ret = mtd_read(mtd, outfd);
    if (ret >= 0) {
        printf("tb100_mtd_read successful, %d bytes read out\n", ret);
    }
    close(outfd);
    return ret;
}

int tb100_mtd_compare(struct tb100_mtd_desc *mtd, const char *mtdpath, const char *infile) {
    size_t inlen = 0;
    if (mtd_sanity_check(mtd, infile, &inlen, 0) < 0) {
        fprintf(stderr, "Error: invalid arguments, %s\n", strerror(errno));
        return -1;
    }

    int infd = open(infile, O_RDONLY);
    if (infd < 0) {
        fprintf(stderr, "Error: %s\n", strerror(errno));
        return -1;
    }

    if (ioctl(mtd->fd, MEMGETINFO, &mtd->ui) == 0 && mtd->ui.type == MTD_NANDFLASH) {
        mtd->isNAND = 1;
    }

    uint8_t *file_buf = malloc(mtd->eb_size);
    uint8_t *mtd_buf = malloc(mtd->eb_size);
    if (!file_buf || !mtd_buf) {
        fprintf(stderr, "Error: %s\n", strerror(errno));
        free(file_buf);
        free(mtd_buf);
        close(infd);
        return -1;
    }

    if (verbose) {
        printf("Comparing '%s' (%s) with '%s' (%zu bytes)\n", mtdpath, mtd->name, infile, inlen);
    }

    loff_t offs = 0;
    size_t total_compared = 0;
    int ret = 0;

    while (offs < (loff_t)mtd->size && total_compared < inlen) {
        if (mtd->isNAND && (offs % mtd->eb_size == 0)) {
            int bad = ioctl(mtd->fd, MEMGETBADBLOCK, &offs);
            if (bad < 0) {
                fprintf(stderr, "Error: bad block check failed, %s\n", strerror(errno));
                ret = -1;
                break;
            }
            if (bad == 1) {
                if (verbose) {
                    printf("tb100_mtd_compare: skipped bad block found @ 0x%08llx\n", (unsigned long long)offs);
                }
                offs += mtd->eb_size;
                continue;
            }
        }

        ssize_t n_file = read(infd, file_buf, mtd->eb_size);
        if (n_file < 0) {
            fprintf(stderr, "Error: file read failed, %s\n", strerror(errno));
            ret = -1;
            break;
        }
        if (n_file == 0) {
            break;
        }

        int n_mtd = mtd_read_block(mtd->fd, (off_t)offs, mtd_buf, (size_t)n_file);
        if (n_mtd != (int)n_file) {
            fprintf(stderr, "Error: mtd read failed, %s\n", strerror(errno));
            ret = -1;
            break;
        }

        if (memcmp(file_buf, mtd_buf, (size_t)n_file) != 0) {
            size_t mismatch_offs = 0;
            for (size_t i = 0; i < (size_t)n_file; i++) {
                if (file_buf[i] != mtd_buf[i]) {
                    mismatch_offs = (size_t)offs + i;
                    break;
                }
            }
            fprintf(stderr, "Compare failed: content differs @ 0x%zx\n", mismatch_offs);
            ret = -1;
            break;
        }

        total_compared += (size_t)n_file;
        offs += n_file;
        printf("PROGRESS:verify:%d\n", (int)((total_compared * 100) / inlen));
        fflush(stdout);

    }

    if (ret == 0) {
        printf("Compare successful, %zu bytes match\n", total_compared);
    }

    free(file_buf);
    free(mtd_buf);
    close(infd);
    return ret;
}

int tb100_mtd_update(struct tb100_mtd_desc *mtd, const char *mtdpath, const char *infile) {
    size_t inlen = 0;
    /* Vor dem Löschen: Dateigröße & uImage-CRC32 prüfen */
    int ret = mtd_sanity_check(mtd, infile, &inlen, 1);
    if (ret < 0) {
        fprintf(stderr, "Error: sanity check failed, %s\n", strerror(errno));
        return -1;
    }

    int infd = open(infile, O_RDONLY);
    if (infd < 0) {
        fprintf(stderr, "Error: %s\n", strerror(errno));
        return -1;
    }

    if (ioctl(mtd->fd, MEMGETINFO, &mtd->ui) == 0 && mtd->ui.type == MTD_NANDFLASH) {
        mtd->isNAND = 1;
    }

    printf("Erasing '%s' (%s)\n", mtdpath, mtd->name);
    ret = mtd_erase(mtd);
    if (ret < 0) {
        fprintf(stderr, "Error: erase failed, %s\n", strerror(errno));
        close(infd);
        return -1;
    }

    printf("Updating '%s' (%s) with '%s' (%zu bytes)\n", mtdpath, mtd->name, infile, inlen);
    ret = mtd_write(mtd, infd, inlen);
    close(infd);

    if (ret < 0) {
        fprintf(stderr, "Error: mtd write failed, %s\n", strerror(errno));
        return -1;
    }
    if ((size_t)ret < inlen) {
        fprintf(stderr, "Error: incomplete write (%d of %zu bytes)\n", ret, inlen);
        return -1;
    }

    printf("Update successful, %d bytes written\n", ret);

    /* Automatische Verifizierung direkt nach dem Schreiben */
    return tb100_mtd_compare(mtd, mtdpath, infile);
}
int tb100_mtd_list_part(void) {
    int found = 0;
    uint8_t enable = (uint8_t)sf_mdata.tag;
    FILE *fp = fopen("/proc/mtd", "r");

    if (fp) {
        char *line = NULL;
        size_t n = 0;
        int id = 0;
        unsigned long size = 0, eb_size = 0;
        char name[256] = {0};

        while (getline(&line, &n, fp) != -1) {
            if (sscanf(line, "mtd%d: %lx %lx \"%255[^\"]\"", &id, &size, &eb_size, name) >= 4) {
                const char *unit = "Bytes";
                if (size >= 0x100000) {
                    unit = "MB";
                    size >>= 20;
                } else if (size >= 0x400) {
                    unit = "KB";
                    size >>= 10;
                }
                printf("mtd%d: %s (%lu %s) ", id, name, size, unit);
                if ((enable & 0x0f) + 1 == id) {
                    printf("(2)");
                }
                if ((enable >> 4) + 1 == id) {
                    printf("(1)");
                }
                putchar('\n');
                found++;
            }
        }
        free(line);
        fflush(NULL);
        fclose(fp);
    }
    return found;
}

int tb100_mtd_sync_part(void) {
    puts("Syncing Linux MTD partition to Uboot...");
    return 0;
}

int main(int argc, char **argv) {
    int ret = -1;
    int activate_partition = 0;
    const char *filename = NULL;
    char pathname[4096];
    int c;
    int cmd = 0;

    struct tb100_mtd_desc *mtd = calloc(1, sizeof(struct tb100_mtd_desc));
    if (!mtd) {
        fprintf(stderr, "%s\n", strerror(errno));
        return errno;
    }
    mtd->id = -1;
    mtd->fd = -1;

    while ((c = getopt(argc, argv, "hvan:f:")) != -1) {
        switch (c) {
            case 'a':
                activate_partition = 1;
                break;
            case 'f':
                filename = optarg;
                break;
            case 'n':
                mtd->name = optarg;
                break;
            case 'v':
                verbose = 1;
                break;
            default:
                usage(argv[0]);
                free(mtd);
                return -1;
        }
    }

    if (argc < 2 || argv[optind] == NULL) {
        usage(argv[0]);
        free(mtd);
        return 0;
    }

    if (strcmp(argv[optind], "update") == 0) {
        cmd = 2;
    } else if (strcmp(argv[optind], "read") == 0) {
        cmd = 3;
    } else if (strcmp(argv[optind], "compare") == 0) {
        cmd = 6;
    } else if (strcmp(argv[optind], "list") == 0) {
        cmd = 1;
    } else if (strcmp(argv[optind], "activate") == 0) {
        cmd = 7;
    } else if (strcmp(argv[optind], "sync") == 0) {
        cmd = 5;
    } else {
        usage(argv[0]);
        free(mtd);
        return -1;
    }

    if (tb100_read_flash_header() < 0) {
        fprintf(stderr, "Error: TB100 flash meta data read failed\n");
        free(mtd);
        return -1;
    }

    if (cmd == 1) {
        ret = tb100_mtd_list_part();
    } else if (cmd == 5) {
        ret = tb100_mtd_sync_part();
    } else if (mtd->name == NULL && mtd->id == -1) {
        usage(argv[0]);
        ret = -1;
    } else {
        ret = mtd_lookup(mtd);
        if (ret < 0) {
            fprintf(stderr, "Error: MTD device not found\n");
            ret = -1;
        } else {
            snprintf(pathname, sizeof(pathname), "/dev/mtd%d", mtd->id);
            mtd->fd = mtd_open(pathname);
            if (mtd->fd < 0) {
                fprintf(stderr, "Error: Unable to open '%s', %s\n", pathname, strerror(errno));
                ret = -1;
            } else {
                if (cmd == 3) {
                    ret = tb100_mtd_read(mtd, pathname, filename);
                } else if (cmd == 6) {
                    ret = tb100_mtd_compare(mtd, pathname, filename);
                } else if (cmd == 7) {
                    ret = tb100_activate_partition(mtd);
                } else if (cmd == 2) {
                    ret = tb100_mtd_update(mtd, pathname, filename);
                    if (ret == 0 && activate_partition != 0) {
                        ret = tb100_activate_partition(mtd);
                    }
                }
                mtd_close(mtd);
            }
        }
    }

    free(mtd);
    return ret;
}

