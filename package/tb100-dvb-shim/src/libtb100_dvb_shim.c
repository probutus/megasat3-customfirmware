#define _GNU_SOURCE
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <sys/ioctl.h>
#include <linux/dvb/frontend.h>
#include <linux/dvb/dmx.h>

static int (*real_open)(const char *, int, ...) = NULL;
static int (*real_close)(int) = NULL;
static int (*real_ioctl)(int, unsigned long, ...) = NULL;
static ssize_t (*real_read)(int, void *, size_t) = NULL;
static volatile int shim_ready = 0;
static int debug_enabled = 0;
static int kept_fe_fd[8] = { -1, -1, -1, -1, -1, -1, -1, -1 };

#ifndef F_SETPIPE_SZ
#define F_SETPIPE_SZ 1031
#endif

#define SHIM_LOG(...) do { if (debug_enabled) fprintf(stderr, __VA_ARGS__); } while (0)

struct fe_state {
    int is_fe;
    int is_dvr_pipe;
    int real_dvr_fd;
    int lpu_fd;
    int pipe_wr_fd;
    int has_lock;
    volatile int stop_thread;
    pthread_t thread;
    uint32_t sys, freq, sr, mod, ro, inv, pilot, fec;
};

static struct fe_state fds[256];

__attribute__((constructor))
static void init_syms(void) {
    if (shim_ready) return;
    const char *dbg = getenv("TB100_SHIM_DEBUG");
    if (dbg && strcmp(dbg, "1") == 0) {
        debug_enabled = 1;
    }
    for (int i = 0; i < 256; i++) {
        fds[i].is_fe = 0;
        fds[i].is_dvr_pipe = 0;
        fds[i].real_dvr_fd = -1;
        fds[i].lpu_fd = -1;
        fds[i].pipe_wr_fd = -1;
        fds[i].has_lock = 0;
        fds[i].stop_thread = 0;
    }
    real_open  = dlsym(RTLD_NEXT, "open");
    real_close = dlsym(RTLD_NEXT, "close");
    real_ioctl = dlsym(RTLD_NEXT, "ioctl");
    real_read  = dlsym(RTLD_NEXT, "read");
    if (real_open && real_close && real_ioctl && real_read) {
        shim_ready = 1;
    }
}

static void msleep_ns(long ms) {
    struct timespec ts = { .tv_sec = ms / 1000, .tv_nsec = (ms % 1000) * 1000000L };
    nanosleep(&ts, NULL);
}

static void *lpu_pump_thread(void *arg) {
    struct fe_state *st = (struct fe_state *)arg;
    /* 348 * 188 = 65424 Bytes: exakt 188-Byte-aligned & ~64 KB Blockgröße */
    uint8_t buf[188 * 348];
    struct pollfd pfd = { .fd = st->lpu_fd, .events = POLLIN };
    int logged = 0;

    /* Höhere Priorität, damit der LPU-Ringpuffer bei HD-Streams nicht überläuft */
    nice(-10);

    while (!st->stop_thread) {
        int pr = poll(&pfd, 1, 50);
        if (pr <= 0) continue;

        /* Solange Daten im LPU-Kernelpuffer liegen, direkt in großen Blöcken abholen */
        while (!st->stop_thread) {
            ssize_t n = real_read(st->lpu_fd, buf, sizeof(buf));
            if (n <= 0) break;

            if (!logged) {
                SHIM_LOG("[TB100-SHIM] LPU pump delivering %zd TS bytes -> pipe!\n", n);
                logged = 1;
            }
            ssize_t off = 0;
            while (off < n && !st->stop_thread) {
                ssize_t w = write(st->pipe_wr_fd, buf + off, n - off);
                if (w > 0) {
                    off += w;
                } else if (errno == EINTR) {
                    continue;
                } else if (errno == EAGAIN || errno == EWOULDBLOCK) {
                    usleep(500);
                } else {
                    break;
                }
            }
        }
    }
    return NULL;
}

static int open_and_init_lpu(const char *dvr_path) {
    char lpu_path[128];
    snprintf(lpu_path, sizeof(lpu_path), "%s", dvr_path);
    char *p = strstr(lpu_path, "/dvr0");
    if (!p) return -1;

    strcpy(p, "/lpu0");
    int lfd = real_open(lpu_path, O_RDONLY | O_NONBLOCK);
    if (lfd < 0) {
        strcpy(p, "/sec0");
        lfd = real_open(lpu_path, O_RDONLY | O_NONBLOCK);
    }
    if (lfd < 0) {
        SHIM_LOG("[TB100-SHIM] open_and_init_lpu(%s) failed: errno=%d\n", lpu_path, errno);
        return -1;
    }

    uint32_t tmp = 0;
    int r1 = real_ioctl(lfd, 0x40044c3d, 0);
    int r2 = real_ioctl(lfd, 0x80044c3c, &tmp);
    int r3 = real_ioctl(lfd, 0x40044c3b, 0);
    SHIM_LOG("[TB100-SHIM] LPU %s opened->fd=%d (0x4c3d->%d, 0x4c3c->%d [tmp=0x%x], 0x4c3b->%d)\n",
             lpu_path, lfd, r1, r2, tmp, r3);
    return lfd;
}

int open(const char *path, int flags, ...) {
    if (!shim_ready) init_syms();
    mode_t mode = 0;
    if (flags & O_CREAT) {
        va_list ap;
        va_start(ap, flags);
        mode = va_arg(ap, mode_t);
        va_end(ap);
    }

    int is_fe  = (path && strstr(path, "/dev/dvb/adapter") && strstr(path, "/frontend"));
    int is_dvr = (path && strstr(path, "/dev/dvb/adapter") && strstr(path, "/dvr0"));

    if (is_dvr) {
        int real_dvr = real_open(path, flags);
        int lfd = open_and_init_lpu(path);
        int pfd[2];
        if (lfd >= 0 && pipe(pfd) == 0) {
            fcntl(pfd[0], F_SETFL, O_NONBLOCK);
            fcntl(pfd[1], F_SETPIPE_SZ, 1048576);
            int rd_fd = pfd[0];
            if (rd_fd >= 0 && rd_fd < 256) {
                memset(&fds[rd_fd], 0, sizeof(fds[rd_fd]));
                fds[rd_fd].is_dvr_pipe = 1;
                fds[rd_fd].real_dvr_fd = real_dvr;
                fds[rd_fd].lpu_fd = lfd;
                fds[rd_fd].pipe_wr_fd = pfd[1];
                fds[rd_fd].stop_thread = 0;
                pthread_create(&fds[rd_fd].thread, NULL, lpu_pump_thread, &fds[rd_fd]);
                SHIM_LOG("[TB100-SHIM] DVR pipe ready for %s -> pipe_rd=%d (lpu=%d, real_dvr=%d)\n",
                         path, rd_fd, lfd, real_dvr);
                return rd_fd;
            }
            real_close(pfd[0]);
            real_close(pfd[1]);
        }
        if (lfd >= 0) real_close(lfd);
        return real_dvr;
    }

    int use_flags = is_fe ? (O_RDWR | O_NONBLOCK) : flags;
    int fd = -1;
    int adap = -1;

    if (is_fe) {
        const char *ap = strstr(path, "/adapter");
        if (ap) {
            adap = atoi(ap + 8);
            if (adap >= 0 && adap < 8 && kept_fe_fd[adap] >= 0) {
                fd = dup(kept_fe_fd[adap]);
            }
        }
    }

    if (fd < 0) {
        fd = (use_flags & O_CREAT) ? real_open(path, use_flags, mode)
                                   : real_open(path, use_flags);
        if (is_fe && fd >= 0 && adap >= 0 && adap < 8) {
            kept_fe_fd[adap] = dup(fd);
            real_ioctl(fd, FE_SET_FRONTEND_TUNE_MODE, FE_TUNE_MODE_ONESHOT);
        }
    }

    if (fd >= 0 && fd < 256) {
        memset(&fds[fd], 0, sizeof(fds[fd]));
        fds[fd].real_dvr_fd = -1;
        fds[fd].lpu_fd = -1;
        fds[fd].pipe_wr_fd = -1;
        if (is_fe) {
            fds[fd].is_fe = 1;
            fds[fd].sys   = SYS_DVBS2;
            fds[fd].mod   = PSK_8;
            fds[fd].ro    = ROLLOFF_AUTO;
            fds[fd].inv   = INVERSION_AUTO;
            fds[fd].pilot = PILOT_AUTO;
            fds[fd].fec   = FEC_2_3;
            SHIM_LOG("[TB100-SHIM] open(%s)->fd=%d (kept=%d)\n",
                     path, fd, (adap >= 0 && adap < 8) ? kept_fe_fd[adap] : -1);
        }
    }
    return fd;
}

int close(int fd) {
    if (!shim_ready) init_syms();
    if (fd >= 0 && fd < 256) {
        if (fds[fd].is_fe) {
            SHIM_LOG("[TB100-SHIM] close(fd=%d) suppressed (keeping frontend open)\n", fd);
            return 0;
        }
        if (fds[fd].is_dvr_pipe) {
            fds[fd].stop_thread = 1;
            pthread_join(fds[fd].thread, NULL);
            if (fds[fd].pipe_wr_fd >= 0) real_close(fds[fd].pipe_wr_fd);
            if (fds[fd].lpu_fd >= 0) real_close(fds[fd].lpu_fd);
            if (fds[fd].real_dvr_fd >= 0) real_close(fds[fd].real_dvr_fd);
            fds[fd].is_dvr_pipe = 0;
        }
    }
    return real_close(fd);
}

int ioctl(int fd, unsigned long req, ...) {
    if (!shim_ready) init_syms();
    va_list ap;
    va_start(ap, req);
    void *arg = va_arg(ap, void *);
    va_end(ap);

    if (fd >= 0 && fd < 256 && fds[fd].is_dvr_pipe) {
        if (fds[fd].real_dvr_fd >= 0) {
            return real_ioctl(fds[fd].real_dvr_fd, req, arg);
        }
        return 0;
    }

    if (req == DMX_SET_PES_FILTER && arg != NULL) {
        struct dmx_pes_filter_params p = *(struct dmx_pes_filter_params *)arg;
        p.input    = DMX_IN_FRONTEND;
        p.output   = DMX_OUT_DECODER;
        p.pes_type = DMX_PES_OTHER;
        p.flags    = DMX_IMMEDIATE_START;
        int ret = real_ioctl(fd, DMX_SET_PES_FILTER, &p);
        SHIM_LOG("[TB100-SHIM] DMX_SET_PES_FILTER(fd=%d, pid=%u) -> ret=%d\n", fd, p.pid, ret);
        return ret;
    }

    if (fd < 0 || fd >= 256 || !fds[fd].is_fe) {
        return real_ioctl(fd, req, arg);
    }

    if (req == FE_DISEQC_SEND_MASTER_CMD && arg != NULL) {
        struct dvb_diseqc_master_cmd *cmd = (struct dvb_diseqc_master_cmd *)arg;
        int ret = real_ioctl(fd, FE_DISEQC_SEND_MASTER_CMD, cmd);
        SHIM_LOG("[TB100-SHIM] DISEQC_MASTER(fd=%d, cmd=0x%02x) -> %d\n",
                 fd, cmd->msg_len >= 3 ? cmd->msg[2] : 0, ret);
        return ret;
    }

    if (req == FE_SET_VOLTAGE) {
        int v = (int)(intptr_t)arg;
        real_ioctl(fd, FE_SET_TONE, SEC_TONE_OFF);
        int ret = real_ioctl(fd, FE_SET_VOLTAGE, v);
        SHIM_LOG("[TB100-SHIM] FE_SET_VOLTAGE(fd=%d, v=%d) -> %d\n", fd, v, ret);
        return ret;
    }

    if (req == FE_DISEQC_SEND_BURST) {
        int b = (int)(intptr_t)arg;
        int ret = real_ioctl(fd, FE_DISEQC_SEND_BURST, b);
        SHIM_LOG("[TB100-SHIM] DISEQC_BURST(fd=%d, b=%d) -> %d\n", fd, b, ret);
        return ret;
    }

    if (req == FE_SET_TONE) {
        int t = (int)(intptr_t)arg;
        int ret = real_ioctl(fd, FE_SET_TONE, t);
        SHIM_LOG("[TB100-SHIM] FE_SET_TONE(fd=%d, t=%d) -> %d\n", fd, t, ret);
        return ret;
    }

    if (req == FE_READ_STATUS && arg != NULL) {
        fe_status_t st = 0;
        int ret = real_ioctl(fd, FE_READ_STATUS, &st);
        if (ret == 0 && (st & FE_HAS_LOCK)) {
            st |= (FE_HAS_SIGNAL | FE_HAS_CARRIER | FE_HAS_VITERBI | FE_HAS_SYNC | FE_HAS_LOCK);
            fds[fd].has_lock = 1;
        } else {
            fds[fd].has_lock = 0;
        }
        *(fe_status_t *)arg = st;
        return ret;
    }

    if (req == FE_SET_PROPERTY && arg != NULL) {
        struct dtv_properties *in = (struct dtv_properties *)arg;
        int has_tune = 0;
        for (uint32_t i = 0; i < in->num && in->props; i++) {
            uint32_t c = in->props[i].cmd;
            uint32_t d = in->props[i].u.data;
            if (c == DTV_CLEAR) {
                fds[fd].freq  = 0;
                fds[fd].fec   = FEC_2_3;
                fds[fd].mod   = QPSK;
                fds[fd].ro    = ROLLOFF_AUTO;
                fds[fd].inv   = INVERSION_AUTO;
                fds[fd].pilot = PILOT_AUTO;
            }
            else if (c == DTV_DELIVERY_SYSTEM) fds[fd].sys = d;
            else if (c == DTV_FREQUENCY)       fds[fd].freq = d;
            else if (c == DTV_SYMBOL_RATE)     fds[fd].sr = d;
            else if (c == DTV_MODULATION)      fds[fd].mod = d;
            else if (c == DTV_ROLLOFF)         fds[fd].ro = d;
            else if (c == DTV_INVERSION)       fds[fd].inv = d;
            else if (c == DTV_PILOT)           fds[fd].pilot = d;
            else if (c == DTV_INNER_FEC)       fds[fd].fec = (d == FEC_AUTO || d == FEC_NONE) ? FEC_2_3 : d;
            else if (c == DTV_TUNE)            has_tune = 1;
        }
        if (!has_tune || fds[fd].freq == 0) {
            return 0;
        }

        fds[fd].has_lock = 0;

        if (fds[fd].sys == SYS_DVBS) {
            struct dtv_property tprops[7];
            memset(tprops, 0, sizeof(tprops));
            tprops[0].cmd = DTV_CLEAR;
            tprops[1].cmd = DTV_DELIVERY_SYSTEM; tprops[1].u.data = SYS_DVBS;
            tprops[2].cmd = DTV_FREQUENCY;       tprops[2].u.data = fds[fd].freq;
            tprops[3].cmd = DTV_MODULATION;      tprops[3].u.data = QPSK;
            tprops[4].cmd = DTV_SYMBOL_RATE;     tprops[4].u.data = fds[fd].sr;
            tprops[5].cmd = DTV_INNER_FEC;       tprops[5].u.data = fds[fd].fec;
            tprops[6].cmd = DTV_TUNE;            tprops[6].u.data = 0;
            struct dtv_properties tcmd = { .num = 7, .props = tprops };
            int ret = real_ioctl(fd, FE_SET_PROPERTY, &tcmd);
            if (ret < 0 && errno == EIO) {
                SHIM_LOG("[TB100-SHIM] DVB-S EIO (A8297 voltage ramp), retrying after 150ms...\n");
                msleep_ns(150);
                ret = real_ioctl(fd, FE_SET_PROPERTY, &tcmd);
            }
            SHIM_LOG("[TB100-SHIM] DVB-S FE_SET_PROPERTY(fd=%d, freq=%u, sr=%u, fec=%u) -> %d\n",
                     fd, fds[fd].freq, fds[fd].sr, fds[fd].fec, ret);
            return ret;
        }

        struct dtv_property props[9];
        memset(props, 0, sizeof(props));
        props[0].cmd = DTV_DELIVERY_SYSTEM; props[0].u.data = fds[fd].sys;
        props[1].cmd = DTV_FREQUENCY;       props[1].u.data = fds[fd].freq;
        props[2].cmd = DTV_SYMBOL_RATE;     props[2].u.data = fds[fd].sr;
        props[3].cmd = DTV_MODULATION;      props[3].u.data = fds[fd].mod;
        props[4].cmd = DTV_ROLLOFF;         props[4].u.data = fds[fd].ro;
        props[5].cmd = DTV_INVERSION;       props[5].u.data = fds[fd].inv;
        props[6].cmd = DTV_PILOT;           props[6].u.data = fds[fd].pilot;
        props[7].cmd = DTV_INNER_FEC;       props[7].u.data = fds[fd].fec;
        props[8].cmd = DTV_TUNE;            props[8].u.data = 0;
        struct dtv_properties cmdseq = { .num = 9, .props = props };
        int ret = real_ioctl(fd, FE_SET_PROPERTY, &cmdseq);
        if (ret < 0 && errno == EIO) {
            SHIM_LOG("[TB100-SHIM] DVB-S2 EIO (A8297 voltage ramp), retrying after 150ms...\n");
            msleep_ns(150);
            ret = real_ioctl(fd, FE_SET_PROPERTY, &cmdseq);
        }
        SHIM_LOG("[TB100-SHIM] DVB-S2 FE_SET_PROPERTY(fd=%d, freq=%u, sr=%u, mod=%u, fec=%u) -> %d\n",
                 fd, fds[fd].freq, fds[fd].sr, fds[fd].mod, fds[fd].fec, ret);
        return ret;
    }

    if (req == FE_SET_FRONTEND) {
        return 0;
    }

    return real_ioctl(fd, req, arg);
}

