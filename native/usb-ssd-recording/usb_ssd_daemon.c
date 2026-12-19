/* Sony A7M4 USB-C SSD Recording Daemon & CLI Control Tool (Milestone 1A).
 *
 * Verified live on Sony ILCE-7M4 4.9.337-scel:
 *   - Beets DRP/Host: ioctl(/dev/usb/buspwr, 0xf20d, 2); Sink: ioctl(..., 1)
 *   - CC1/CC2 10Gbps polarity:
 *       CC1 -> /proc/udm/usb_portMonitor "3", /proc/udm/fusb orientation=1
 *       CC2 -> /proc/udm/usb_portMonitor "4", /proc/udm/fusb orientation=0
 *   - DWC3 Host activation (bypasses appFw exclusive lock on /dev/usb/otgcore):
 *       /sys/devices/platform/soc/f1080000.usbs/f10c0000.usb/power/control = "on"
 *       /proc/udm/fusb <- "drd_flip" when extcon drd=0
 *   - NEVER reads /proc/usb_otg (stock Sony kernel bug in usb_otgcore.c:proc_read).
 *
 * Supports --mock-root <dir> for complete offline unit testing of persistence,
 * state machine transitions, CC1/CC2 polarity selection, slot switch, eject, and guards.
 */
#define _GNU_SOURCE
#include "usb_ssd_proto.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>

#define IOCTL_BUSPWR_SET_PORT_ROLE 0x0000f20dUL
#define BUSPWR_ROLE_SINK           1UL
#define BUSPWR_ROLE_DRP_HOST       2UL

#ifndef SYSLOG_ACTION_READ_ALL
#define SYSLOG_ACTION_READ_ALL     3
#endif
#ifndef SYSLOG_ACTION_SIZE_BUFFER
#define SYSLOG_ACTION_SIZE_BUFFER  10
#endif

static volatile sig_atomic_t g_stop = 0;
static const char *g_mock_root = NULL;
static const char *g_cfg_override = NULL;
static int g_verbose = 0;

static uint64_t g_boot_rearm_ms = 0;
static uint64_t g_suspend_boot_delta_ms = 0;
static uint64_t g_suspend_start_mono_ms = 0;

static void on_signal(int sig)
{
    (void)sig;
    g_stop = 1;
}

static uint32_t mono_sec(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint32_t)ts.tv_sec;
}

static uint64_t mono_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)ts.tv_nsec / 1000000ULL;
}

static uint64_t boottime_ms(void)
{
    struct timespec ts;
#ifdef CLOCK_BOOTTIME
    if (clock_gettime(CLOCK_BOOTTIME, &ts) == 0) {
        return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)ts.tv_nsec / 1000000ULL;
    }
#endif
    return mono_ms();
}

static void log_msg(const char *fmt, ...)
{
    va_list ap;
    fprintf(stderr, "[usb_ssd %u] ", mono_sec());
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fputc('\n', stderr);
    fflush(stderr);
}

static void resolve_path(char *out, size_t out_sz, const char *abs_path)
{
    if (g_mock_root && g_mock_root[0]) {
        snprintf(out, out_sz, "%s%s", g_mock_root, abs_path);
    } else {
        snprintf(out, out_sz, "%s", abs_path);
    }
}

static int read_text_file(const char *abs_path, char *buf, size_t buf_sz)
{
    char p[512];
    resolve_path(p, sizeof(p), abs_path);
    int fd = open(p, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return -errno;
    ssize_t n = read(fd, buf, buf_sz - 1);
    int err = (n < 0) ? -errno : 0;
    close(fd);
    if (n < 0) return err;
    buf[n] = '\0';
    return (int)n;
}

static int write_text_file(const char *abs_path, const char *text)
{
    char p[512];
    resolve_path(p, sizeof(p), abs_path);
    int flags = O_WRONLY | O_CLOEXEC;
    if (g_mock_root) flags |= O_CREAT | O_TRUNC;
    int fd = open(p, flags, 0644);
    if (fd < 0) return -errno;
    size_t len = strlen(text);
    ssize_t n = write(fd, text, len);
    int err = (n < 0) ? -errno : ((size_t)n == len ? 0 : -EIO);
    close(fd);
    return err;
}

static void trim_copy(char *dst, size_t dst_sz, const char *src)
{
    if (!dst || dst_sz == 0) return;
    if (!src) { dst[0] = '\0'; return; }
    while (*src && isspace((unsigned char)*src)) src++;
    size_t len = strlen(src);
    while (len > 0 && isspace((unsigned char)src[len - 1])) len--;
    if (len >= dst_sz) len = dst_sz - 1;
    memcpy(dst, src, len);
    dst[len] = '\0';
}

/* ---------- Persistent config (/setting/usb_ssd.bin) ---------- */

static void cfg_set_defaults(usb_ssd_cfg_t *c)
{
    memset(c, 0, sizeof(*c));
    c->enabled = 0u;
    c->target_slot = USB_SSD_SLOT_1;
    usb_ssd_cfg_seal(c);
}

static void resolve_cfg_paths(char *dst, size_t dst_sz, char *tmp, size_t tmp_sz)
{
    if (g_cfg_override && g_cfg_override[0]) {
        resolve_path(dst, dst_sz, g_cfg_override);
        snprintf(tmp, tmp_sz, "%s.tmp", dst);
    } else {
        resolve_path(dst, dst_sz, USB_SSD_CFG_PATH);
        resolve_path(tmp, tmp_sz, USB_SSD_CFG_TMP_PATH);
    }
}

static int cfg_load(usb_ssd_cfg_t *out)
{
    char p[512], p_tmp[512];
    resolve_cfg_paths(p, sizeof(p), p_tmp, sizeof(p_tmp));
    int fd = open(p, O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        cfg_set_defaults(out);
        return -errno;
    }
    usb_ssd_cfg_t tmp;
    ssize_t n = read(fd, &tmp, sizeof(tmp));
    close(fd);
    if (n != (ssize_t)sizeof(tmp) || !usb_ssd_cfg_valid(&tmp)) {
        log_msg("config invalid or corrupt at %s, using defaults", p);
        cfg_set_defaults(out);
        return -EINVAL;
    }
    *out = tmp;
    return 0;
}

static int cfg_save(const usb_ssd_cfg_t *in)
{
    usb_ssd_cfg_t c = *in;
    memset(c.reserved, 0, sizeof(c.reserved));
    usb_ssd_cfg_seal(&c);

    char p_tmp[512], p_dst[512];
    resolve_cfg_paths(p_dst, sizeof(p_dst), p_tmp, sizeof(p_tmp));

    int fd = open(p_tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (fd < 0) return -errno;
    ssize_t n = write(fd, &c, sizeof(c));
    if (n != (ssize_t)sizeof(c)) {
        int e = (n < 0) ? -errno : -EIO;
        close(fd);
        unlink(p_tmp);
        return e;
    }
    (void)fsync(fd);
    close(fd);
    if (rename(p_tmp, p_dst) < 0) {
        int e = -errno;
        unlink(p_tmp);
        return e;
    }
    return 0;
}

/* ---------- Shared state mmap (/tmp_wbshd/usb_ssd_state.bin) ---------- */

static usb_ssd_state_t *state_map(int create_init)
{
    char p[512];
    resolve_path(p, sizeof(p), USB_SSD_STATE_PATH);
    int flags = O_RDWR | O_CLOEXEC | (create_init ? O_CREAT : 0);
    int fd = open(p, flags, 0666);
    if (fd < 0) return NULL;
    if (create_init) {
        if (ftruncate(fd, (off_t)sizeof(usb_ssd_state_t)) < 0) {
            close(fd);
            return NULL;
        }
    }
    void *m = mmap(NULL, sizeof(usb_ssd_state_t), PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    close(fd);
    if (m == MAP_FAILED) return NULL;
    usb_ssd_state_t *st = (usb_ssd_state_t *)m;
    if (create_init && (st->magic != USB_SSD_STATE_MAGIC || st->version != USB_SSD_STATE_VERSION)) {
        memset(st, 0, sizeof(*st));
        st->magic = USB_SSD_STATE_MAGIC;
        st->version = USB_SSD_STATE_VERSION;
        snprintf(st->dev_path, sizeof(st->dev_path), "/dev/sda");
    }
    return st;
}

/* ---------- Hardware / Mock Control Primitives ---------- */

typedef struct {
    int valid;
    int vbus_port1;
    int drd_host;
    int orientation;
    int ss_operation;
} fusb_info_t;

static int read_fusb(fusb_info_t *fi)
{
    memset(fi, 0, sizeof(*fi));
    char buf[2048];
    int n = read_text_file("/proc/udm/fusb", buf, sizeof(buf));
    if (n < 0) return n;

    const char *p;
    if ((p = strstr(buf, "readouts:")) != NULL) {
        const char *v1 = strstr(p, "vbus[USB_OTG_VBUS_PORT1]");
        if (v1) {
            const char *eq = strchr(v1, '=');
            if (eq) fi->vbus_port1 = atoi(eq + 1);
        }
    } else if ((p = strstr(buf, "vbus[USB_OTG_VBUS_PORT1]")) != NULL) {
        const char *eq = strchr(p, '=');
        if (eq) fi->vbus_port1 = atoi(eq + 1);
    }

    if ((p = strstr(buf, "extcon drd=")) != NULL) {
        fi->drd_host = atoi(p + 11);
    }
    if ((p = strstr(buf, "extcon typec orientation=")) != NULL) {
        fi->orientation = atoi(p + 25);
    }
    if ((p = strstr(buf, "extcon typec ss_operation=")) != NULL) {
        fi->ss_operation = atoi(p + 26);
    }
    fi->valid = 1;
    return 0;
}

static int buspwr_set_role(unsigned long role)
{
    if (g_mock_root) {
        char val[32];
        snprintf(val, sizeof(val), "%lu\n", role);
        return write_text_file("/mock/buspwr_role", val);
    }
    int fd = open("/dev/usb/buspwr", O_RDWR | O_CLOEXEC);
    if (fd < 0) return -errno;
    int rc = ioctl(fd, IOCTL_BUSPWR_SET_PORT_ROLE, role);
    int err = (rc < 0) ? -errno : 0;
    close(fd);
    return err;
}

static int fusb_set_orientation(int want)
{
    fusb_info_t fi;
    if (read_fusb(&fi) < 0) return -EIO;
    if (fi.orientation == want) return 0;
    if (g_mock_root) {
        char buf[512];
        snprintf(buf, sizeof(buf),
                 "readouts:\n  vbus[USB_OTG_VBUS_PORT1] =%d\n"
                 "extcon drd=%d(host=1)\n"
                 "extcon typec orientation=%d(flipped=1)\n"
                 "extcon typec ss_operation=%d(enable=1)\n",
                 fi.vbus_port1, fi.drd_host, want, fi.ss_operation);
        return write_text_file("/proc/udm/fusb", buf);
    }
    int rc = write_text_file("/proc/udm/fusb", "typec_flip\n");
    usleep(150000);
    return rc;
}

static int fusb_set_drd(int want_host)
{
    fusb_info_t fi;
    if (read_fusb(&fi) < 0) return -EIO;
    if (fi.drd_host == want_host) return 0;
    if (g_mock_root) {
        char buf[512];
        snprintf(buf, sizeof(buf),
                 "readouts:\n  vbus[USB_OTG_VBUS_PORT1] =%d\n"
                 "extcon drd=%d(host=1)\n"
                 "extcon typec orientation=%d(flipped=1)\n"
                 "extcon typec ss_operation=%d(enable=1)\n",
                 fi.vbus_port1, want_host, fi.orientation, fi.ss_operation);
        return write_text_file("/proc/udm/fusb", buf);
    }
    return write_text_file("/proc/udm/fusb", "drd_flip\n");
}

static int dwc3_set_power_control(const char *mode)
{
    return write_text_file("/sys/devices/platform/soc/f1080000.usbs/f10c0000.usb/power/control", mode);
}

static int portmon_select_cc(uint8_t cc_lane)
{
    if (cc_lane == 1u) return write_text_file("/proc/udm/usb_portMonitor", "3\n");
    if (cc_lane == 2u) return write_text_file("/proc/udm/usb_portMonitor", "4\n");
    return -EINVAL;
}

/* Query Beets CC lane (returns 1=CC1, 2=CC2, 0=disconnected/unknown). */
static uint8_t beets_query_cc_lane(void)
{
    if (g_mock_root) {
        char buf[128];
        if (read_text_file("/mock/beets_cc", buf, sizeof(buf)) < 0) return 0;
        if (strstr(buf, "CC1")) return 1u;
        if (strstr(buf, "CC2")) return 2u;
        return 0u;
    }

    (void)write_text_file("/proc/udm/usb_beets", "3\n");
    usleep(180000);

    long sz = syscall(SYS_syslog, SYSLOG_ACTION_SIZE_BUFFER, NULL, 0);
    if (sz <= 0 || sz > 2 * 1024 * 1024) sz = 256 * 1024;
    char *kbuf = (char *)malloc((size_t)sz + 1);
    if (!kbuf) return 0u;
    long n = syscall(SYS_syslog, SYSLOG_ACTION_READ_ALL, kbuf, (int)sz);
    uint8_t lane = 0u;
    if (n > 0) {
        kbuf[n] = '\0';
        const char *last_conn = NULL;
        const char *last_disc = NULL;
        const char *p = kbuf;
        while ((p = strstr(p, "USB Beets IF Driver: Connected with CC")) != NULL) {
            last_conn = p;
            p += 38;
        }
        p = kbuf;
        while ((p = strstr(p, "USB Beets IF Driver: Disconnected")) != NULL) {
            last_disc = p;
            p += 33;
        }
        if (last_conn && (!last_disc || last_conn > last_disc)) {
            char ch = last_conn[38];
            if (ch == '1') lane = 1u;
            else if (ch == '2') lane = 2u;
        }
    }
    free(kbuf);
    return lane;
}

static int probe_sda_info(usb_ssd_state_t *st)
{
    char buf[128];
    if (read_text_file("/sys/block/sda/size", buf, sizeof(buf)) < 0) {
        return 0; /* not present */
    }
    unsigned long long sectors = strtoull(buf, NULL, 10);
    if (sectors == 0) return 0;

    /* Ensure /dev/sda exists (or mock device file exists) */
    char devp[512];
    resolve_path(devp, sizeof(devp), "/dev/sda");
    struct stat sb;
    if (stat(devp, &sb) != 0) return 0;

    st->capacity_bytes = (uint64_t)sectors * 512ULL;

    if (read_text_file("/sys/block/sda/queue/max_sectors_kb", buf, sizeof(buf)) >= 0) {
        st->max_sectors_kb = (uint32_t)strtoul(buf, NULL, 10);
    } else {
        st->max_sectors_kb = 0;
    }

    if (read_text_file("/sys/block/sda/device/vendor", buf, sizeof(buf)) >= 0) {
        trim_copy(st->vendor, sizeof(st->vendor), buf);
    } else {
        st->vendor[0] = '\0';
    }
    if (read_text_file("/sys/block/sda/device/model", buf, sizeof(buf)) >= 0) {
        trim_copy(st->model, sizeof(st->model), buf);
    } else {
        st->model[0] = '\0';
    }

    /* Scan /sys/bus/usb/devices for non-root-hub USB device (idVendor != 1d6b) */
    st->speed_mbps = 0;
    st->usb_vid = 0;
    st->usb_pid = 0;
    st->product[0] = '\0';

    char udir[512];
    resolve_path(udir, sizeof(udir), "/sys/bus/usb/devices");
    DIR *dir = opendir(udir);
    if (dir) {
        struct dirent *de;
        while ((de = readdir(dir)) != NULL) {
            if (de->d_name[0] == '.') continue;
            char rel[256];
            snprintf(rel, sizeof(rel), "/sys/bus/usb/devices/%s/idVendor", de->d_name);
            if (read_text_file(rel, buf, sizeof(buf)) < 0) continue;
            unsigned long vid = strtoul(buf, NULL, 16);
            if (vid == 0x1d6bUL || vid == 0) continue; /* skip Linux xHCI root hubs */

            st->usb_vid = (uint16_t)vid;
            snprintf(rel, sizeof(rel), "/sys/bus/usb/devices/%s/idProduct", de->d_name);
            if (read_text_file(rel, buf, sizeof(buf)) >= 0) {
                st->usb_pid = (uint16_t)strtoul(buf, NULL, 16);
            }
            snprintf(rel, sizeof(rel), "/sys/bus/usb/devices/%s/speed", de->d_name);
            if (read_text_file(rel, buf, sizeof(buf)) >= 0) {
                st->speed_mbps = (uint32_t)strtoul(buf, NULL, 10);
            }
            snprintf(rel, sizeof(rel), "/sys/bus/usb/devices/%s/product", de->d_name);
            if (read_text_file(rel, buf, sizeof(buf)) >= 0) {
                trim_copy(st->product, sizeof(st->product), buf);
            }
            break;
        }
        closedir(dir);
    }

    st->usb_speed_warn = (st->speed_mbps > 0 && st->speed_mbps < 5000u) ? 1u : 0u;
    snprintf(st->dev_path, sizeof(st->dev_path), "/dev/sda");
    return 1;
}

static void clear_dev_info(usb_ssd_state_t *st)
{
    st->media_online = 0;
    st->cc_lane = 0;
    st->usb_speed_warn = 0;
    st->speed_mbps = 0;
    st->capacity_bytes = 0;
    st->max_sectors_kb = 0;
    st->usb_vid = 0;
    st->usb_pid = 0;
    st->vendor[0] = '\0';
    st->model[0] = '\0';
    st->product[0] = '\0';
}

static void publish_state(usb_ssd_state_t *st)
{
    st->heartbeat_sec = mono_sec();
    __atomic_add_fetch(&st->state_seq, 1u, __ATOMIC_RELEASE);
}

static void wait_handles_closed(usb_ssd_state_t *st, uint32_t timeout_ms)
{
    uint64_t deadline = mono_ms() + timeout_ms;
    while (__atomic_load_n(&st->active_open_count, __ATOMIC_ACQUIRE) > 0u) {
        if (mono_ms() >= deadline) {
            log_msg("WARN: timeout waiting for active_open_count=%u to reach 0", st->active_open_count);
            break;
        }
        usleep(50000);
    }
}

static void teardown_xhci_opts(uint32_t drd_settle_ms)
{
    fusb_info_t fi;
    int was_host = (read_fusb(&fi) == 0 && fi.drd_host != 0);
    (void)fusb_set_drd(0);
    if (!g_mock_root && was_host && drd_settle_ms > 0u) {
        usleep((useconds_t)drd_settle_ms * 1000u);
    }
    (void)fusb_set_orientation(0);
    (void)dwc3_set_power_control("auto");
}

static void teardown_xhci(void)
{
    teardown_xhci_opts(1000u);
}

static int bringup_host_for_cc(usb_ssd_state_t *st, uint8_t cc_lane)
{
    /* Verified A7M4 10 Gbps polarity: CC1 -> orientation=1, CC2 -> orientation=0 */
    int want_orient = (cc_lane == 1u) ? 1 : 0;
    st->cc_lane = cc_lane;
    st->usb_state = USB_SSD_STATE_LINKING;
    publish_state(st);

    log_msg("Detected CC%u -> portMonitor=%u, DWC3 orientation=%d",
            (unsigned)cc_lane, cc_lane == 1u ? 3u : 4u, want_orient);

    (void)portmon_select_cc(cc_lane);
    if (!g_mock_root) usleep(150000);
    (void)fusb_set_orientation(want_orient);
    (void)dwc3_set_power_control("on");
    if (!g_mock_root) usleep(150000);
    (void)fusb_set_drd(1);

    /* Wait up to 4.5s for /dev/sda enumeration */
    uint64_t deadline = mono_ms() + (g_mock_root ? 500ULL : 4500ULL);
    while (!g_stop && mono_ms() < deadline) {
        if (probe_sda_info(st)) {
            st->usb_state = USB_SSD_STATE_READY;
            st->media_online = 1u;
            st->last_errno = 0;
            __atomic_add_fetch(&st->media_gen, 1u, __ATOMIC_RELEASE);
            publish_state(st);
            log_msg("READY: /dev/sda %s %s (%llu MiB, %u Mbps, max_sectors_kb=%u) -> SLOT_%u (rm%u)",
                    st->vendor, st->model,
                    (unsigned long long)(st->capacity_bytes / (1024ULL * 1024ULL)),
                    st->speed_mbps, st->max_sectors_kb,
                    (unsigned)(st->target_slot + 1u), (unsigned)(st->target_rm_index + 1u));
            return 0;
        }
        usleep(150000);
    }

    log_msg("ERROR: timed out waiting for /dev/sda after CC%u linkup", (unsigned)cc_lane);
    teardown_xhci();
    st->last_errno = ETIMEDOUT;
    st->usb_state = USB_SSD_STATE_ERROR;
    publish_state(st);
    return -ETIMEDOUT;
}

static void unmount_media_if_online(usb_ssd_state_t *st, uint8_t next_state)
{
    if (st->media_online) {
        st->usb_state = USB_SSD_STATE_EJECTING;
        st->media_online = 0u;
        __atomic_add_fetch(&st->media_gen, 1u, __ATOMIC_RELEASE);
        publish_state(st);
        wait_handles_closed(st, g_mock_root ? 300u : 3000u);
    }
    st->usb_state = next_state;
    publish_state(st);
}

static void resume_from_suspend(usb_ssd_state_t *st, const char *reason)
{
    int rc = buspwr_set_role(BUSPWR_ROLE_DRP_HOST);
    clear_dev_info(st);
    g_suspend_start_mono_ms = 0;
    if (rc < 0) {
        st->last_errno = -rc;
        st->usb_state = USB_SSD_STATE_ERROR;
    } else {
        st->last_errno = 0;
        st->usb_state = USB_SSD_STATE_WAITING;
        if (!g_mock_root) {
            g_boot_rearm_ms = mono_ms() + 2500ULL;
        }
    }
    publish_state(st);
    log_msg("Resumed from Warm Suspend (%s): Beets re-armed to DRP/Host (rc=%d)", reason, rc);
}

static int handle_command(usb_ssd_state_t *st, usb_ssd_cfg_t *cfg, uint32_t op, uint32_t arg)
{
    uint32_t busy = __atomic_load_n(&st->recording_busy, __ATOMIC_ACQUIRE);

    switch (op) {
    case USB_SSD_CMD_SET_ENABLE: {
        uint8_t want = arg ? 1u : 0u;
        if (want == 0u && busy) {
            log_msg("Refusing disable while recording_busy=%u", busy);
            return -EBUSY;
        }
        cfg->enabled = want;
        (void)cfg_save(cfg);
        st->enabled = want;
        if (!want) {
            unmount_media_if_online(st, USB_SSD_STATE_OFF);
            teardown_xhci();
            (void)buspwr_set_role(BUSPWR_ROLE_SINK);
            clear_dev_info(st);
            st->usb_state = USB_SSD_STATE_OFF;
            st->last_errno = 0;
            publish_state(st);
            log_msg("Disabled: restored USB-C to Sink/Peripheral");
        } else {
            int rc = buspwr_set_role(BUSPWR_ROLE_DRP_HOST);
            if (rc < 0) {
                st->last_errno = -rc;
                st->usb_state = USB_SSD_STATE_ERROR;
                publish_state(st);
                return rc;
            }
            st->usb_state = USB_SSD_STATE_WAITING;
            st->last_errno = 0;
            publish_state(st);
            log_msg("Enabled: Beets switched to DRP/Host (target SLOT_%u / rm%u)",
                    (unsigned)(cfg->target_slot + 1u),
                    (unsigned)(usb_ssd_slot_to_rm_index(cfg->target_slot) + 1u));
        }
        return 0;
    }

    case USB_SSD_CMD_SET_SLOT: {
        if (arg > USB_SSD_SLOT_2) return -EINVAL;
        if (busy) {
            log_msg("Refusing slot switch while recording_busy=%u", busy);
            return -EBUSY;
        }
        uint8_t new_slot = (uint8_t)arg;
        if (cfg->target_slot == new_slot) return 0;

        int was_online = st->media_online;
        if (was_online) {
            unmount_media_if_online(st, USB_SSD_STATE_LINKING);
        }
        cfg->target_slot = new_slot;
        (void)cfg_save(cfg);
        st->target_slot = new_slot;
        st->target_rm_index = usb_ssd_slot_to_rm_index(new_slot);

        if (was_online && probe_sda_info(st)) {
            st->media_online = 1u;
            st->usb_state = USB_SSD_STATE_READY;
            __atomic_add_fetch(&st->media_gen, 1u, __ATOMIC_RELEASE);
        }
        publish_state(st);
        log_msg("Target slot switched -> SLOT_%u (rm%u, online=%u)",
                (unsigned)(new_slot + 1u), (unsigned)(st->target_rm_index + 1u),
                (unsigned)st->media_online);
        return 0;
    }

    case USB_SSD_CMD_EJECT: {
        if (busy) {
            log_msg("Refusing safe eject while recording_busy=%u", busy);
            return -EBUSY;
        }
        unmount_media_if_online(st, USB_SSD_STATE_EJECTED);
        teardown_xhci();
        (void)buspwr_set_role(BUSPWR_ROLE_SINK);
        clear_dev_info(st);
        st->usb_state = USB_SSD_STATE_EJECTED;
        st->last_errno = 0;
        publish_state(st);
        log_msg("Safely ejected: xHCI stopped and VBUS cut (enabled=%u preserved)", (unsigned)st->enabled);
        return 0;
    }

    case USB_SSD_CMD_RECONNECT: {
        if (!st->enabled) return -EINVAL;
        int rc = buspwr_set_role(BUSPWR_ROLE_DRP_HOST);
        if (rc < 0) {
            st->last_errno = -rc;
            st->usb_state = USB_SSD_STATE_ERROR;
            publish_state(st);
            return rc;
        }
        clear_dev_info(st);
        st->usb_state = USB_SSD_STATE_WAITING;
        st->last_errno = 0;
        publish_state(st);
        log_msg("Reconnect requested: Beets re-armed to DRP/Host");
        return 0;
    }

    case USB_SSD_CMD_SUSPEND: {
        /* Quiesce SSD, xHCI, DWC3 & Beets to 100% stock Sink/Device mode BEFORE Sony's
         * Warm Suspend-to-RAM (warm.mode=2) so dwc3-cxd suspends/resumes cleanly without
         * crashing into a cold-boot fallback. Preserves st->enabled & /setting/usb_ssd.bin! */
        if (!st->enabled) return 0;
        if (st->media_online) {
            st->usb_state = USB_SSD_STATE_EJECTING;
            st->media_online = 0u;
            __atomic_add_fetch(&st->media_gen, 1u, __ATOMIC_RELEASE);
            publish_state(st);
            wait_handles_closed(st, g_mock_root ? 150u : 500u);
            if (!g_mock_root) sync();
        }
        teardown_xhci_opts(250u);
        (void)buspwr_set_role(BUSPWR_ROLE_SINK);
        clear_dev_info(st);
        g_boot_rearm_ms = 0;
        g_suspend_start_mono_ms = mono_ms();
        g_suspend_boot_delta_ms = boottime_ms() - g_suspend_start_mono_ms;
        st->usb_state = USB_SSD_STATE_SUSPENDED;
        st->last_errno = 0;
        publish_state(st);
        log_msg("Suspended cleanly: xHCI stopped, DWC3->device/auto, Beets->Sink (enabled=1 preserved)");
        return 0;
    }

    case USB_SSD_CMD_RESUME: {
        if (!st->enabled) return 0;
        if (st->usb_state != USB_SSD_STATE_SUSPENDED) return 0;
        resume_from_suspend(st, "AP command");
        return (st->usb_state == USB_SSD_STATE_ERROR) ? -st->last_errno : 0;
    }

    default:
        return -EINVAL;
    }
}

static int run_daemon(void)
{
    signal(SIGINT, on_signal);
    signal(SIGTERM, on_signal);

    usb_ssd_state_t *st = state_map(1);
    if (!st) {
        fprintf(stderr, "Failed to mmap state file (errno=%d: %s)\n", errno, strerror(errno));
        return 1;
    }

    usb_ssd_cfg_t cfg;
    (void)cfg_load(&cfg);

    st->daemon_pid = (uint32_t)getpid();
    st->enabled = cfg.enabled;
    st->target_slot = cfg.target_slot;
    st->target_rm_index = usb_ssd_slot_to_rm_index(cfg.target_slot);
    st->last_errno = 0;
    clear_dev_info(st);

    g_boot_rearm_ms = 0;
    g_suspend_start_mono_ms = 0;
    g_suspend_boot_delta_ms = 0;
    if (cfg.enabled) {
        log_msg("Boot restore: enabled=1, target=SLOT_%u (rm%u)",
                (unsigned)(cfg.target_slot + 1u), (unsigned)(st->target_rm_index + 1u));
        (void)buspwr_set_role(BUSPWR_ROLE_DRP_HOST);
        st->usb_state = USB_SSD_STATE_WAITING;
        if (!g_mock_root) g_boot_rearm_ms = mono_ms() + 5000ULL;
    } else {
        st->usb_state = USB_SSD_STATE_OFF;
    }
    publish_state(st);

    uint64_t next_poll_ms = 0;
    while (!g_stop) {
        /* 1. Process pending UI / CLI mailbox commands */
        uint32_t cseq = __atomic_load_n(&st->cmd_seq, __ATOMIC_ACQUIRE);
        if (cseq != st->cmd_ack_seq) {
            uint32_t op = st->cmd_op;
            uint32_t arg = st->cmd_arg;
            int res = handle_command(st, &cfg, op, arg);
            st->cmd_result = res;
            __atomic_store_n(&st->cmd_ack_seq, cseq, __ATOMIC_RELEASE);
            publish_state(st);
        }

        /* 2. Periodic hotplug & health poll (every 200ms) */
        uint64_t now = mono_ms();
        if (now >= next_poll_ms) {
            next_poll_ms = now + (g_mock_root ? 50ULL : 200ULL);
            st->heartbeat_sec = mono_sec();

            if (st->enabled && st->usb_state == USB_SSD_STATE_SUSPENDED) {
                /* Kernel-guaranteed Warm Resume detection (CLOCK_BOOTTIME advances during
                 * suspend-to-RAM while CLOCK_MONOTONIC pauses) + aborted-suspend safety fallback. */
                uint64_t cur_delta = boottime_ms() - now;
                if (!g_mock_root && cur_delta > g_suspend_boot_delta_ms + 800ULL) {
                    resume_from_suspend(st, "CLOCK_BOOTTIME jump");
                } else if (!g_mock_root && g_suspend_start_mono_ms > 0 &&
                           now >= g_suspend_start_mono_ms + 12000ULL) {
                    resume_from_suspend(st, "suspend timeout fallback");
                }
            } else if (st->enabled && st->usb_state == USB_SSD_STATE_WAITING) {
                fusb_info_t fi;
                if (read_fusb(&fi) == 0 && fi.vbus_port1 == 1) {
                    g_boot_rearm_ms = 0;
                    uint8_t cc = beets_query_cc_lane();
                    if (cc == 1u || cc == 2u) {
                        (void)bringup_host_for_cc(st, cc);
                    }
                } else if (g_boot_rearm_ms && now >= g_boot_rearm_ms) {
                    g_boot_rearm_ms = 0;
                    log_msg("Settle re-arm: ensuring Beets DRP/Host after AP USB init");
                    (void)buspwr_set_role(BUSPWR_ROLE_DRP_HOST);
                }
            } else if (st->enabled && st->usb_state == USB_SSD_STATE_READY) {
                fusb_info_t fi;
                int vbus_ok = (read_fusb(&fi) == 0 && fi.vbus_port1 == 1);
                char szbuf[64];
                int sda_ok = (read_text_file("/sys/block/sda/size", szbuf, sizeof(szbuf)) >= 0);
                if (!vbus_ok || !sda_ok) {
                    log_msg("Unexpected disconnect detected (vbus_ok=%d sda_ok=%d) -> detaching cleanly",
                            vbus_ok, sda_ok);
                    unmount_media_if_online(st, USB_SSD_STATE_WAITING);
                    teardown_xhci();
                    clear_dev_info(st);
                    st->usb_state = USB_SSD_STATE_WAITING;
                    publish_state(st);
                }
            } else if (st->enabled && st->usb_state == USB_SSD_STATE_ERROR) {
                /* If user unplugged after error, return to WAITING so replug retries automatically */
                fusb_info_t fi;
                if (read_fusb(&fi) == 0 && fi.vbus_port1 == 0) {
                    clear_dev_info(st);
                    st->last_errno = 0;
                    st->usb_state = USB_SSD_STATE_WAITING;
                    publish_state(st);
                    log_msg("Unplug after error -> returned to WAITING");
                }
            }
        }

        usleep(g_mock_root ? 20000 : 50000);
    }

    log_msg("Daemon exiting cleanly on signal (leaving current USB state untouched unless disabled)");
    munmap(st, sizeof(*st));
    return 0;
}

/* ---------- CLI Client Commands ---------- */

static const char *state_name(uint8_t s)
{
    switch (s) {
    case USB_SSD_STATE_OFF:       return "OFF";
    case USB_SSD_STATE_WAITING:   return "WAITING";
    case USB_SSD_STATE_LINKING:   return "LINKING";
    case USB_SSD_STATE_READY:     return "READY";
    case USB_SSD_STATE_EJECTING:  return "EJECTING";
    case USB_SSD_STATE_EJECTED:   return "EJECTED";
    case USB_SSD_STATE_ERROR:     return "ERROR";
    case USB_SSD_STATE_SUSPENDED: return "SUSPENDED";
    default:                      return "UNKNOWN";
    }
}

static int cli_print_status(void)
{
    usb_ssd_state_t *st = state_map(0);
    if (!st) {
        fprintf(stderr, "State file not found (is usb_ssd_daemon running?)\n");
        return 1;
    }
    printf("daemon_pid=%u state_seq=%u heartbeat=%u\n", st->daemon_pid, st->state_seq, st->heartbeat_sec);
    printf("enabled=%u target_slot=%u (SLOT_%u / nondev/rm%u) usb_state=%s(%u) media_online=%u media_gen=%u\n",
           st->enabled, st->target_slot, st->target_slot + 1u, st->target_rm_index + 1u,
           state_name(st->usb_state), st->usb_state, st->media_online, st->media_gen);
    printf("cc_lane=%u speed_mbps=%u speed_warn=%u max_sectors_kb=%u capacity_mib=%llu\n",
           st->cc_lane, st->speed_mbps, st->usb_speed_warn, st->max_sectors_kb,
           (unsigned long long)(st->capacity_bytes / (1024ULL * 1024ULL)));
    printf("usb_id=%04x:%04x vendor=\"%s\" model=\"%s\" product=\"%s\"\n",
           st->usb_vid, st->usb_pid, st->vendor, st->model, st->product);
    printf("active_open_count=%u recording_busy=%u last_errno=%d\n",
           st->active_open_count, st->recording_busy, st->last_errno);
    munmap(st, sizeof(*st));
    return 0;
}

static int cli_send_cmd(uint32_t op, uint32_t arg, uint32_t timeout_ms)
{
    usb_ssd_state_t *st = state_map(0);
    if (!st) {
        fprintf(stderr, "State file not found (is usb_ssd_daemon running?)\n");
        return 1;
    }
    uint32_t next_seq = __atomic_load_n(&st->cmd_seq, __ATOMIC_ACQUIRE) + 1u;
    st->cmd_op = op;
    st->cmd_arg = arg;
    __atomic_store_n(&st->cmd_seq, next_seq, __ATOMIC_RELEASE);

    uint64_t deadline = mono_ms() + timeout_ms;
    while (__atomic_load_n(&st->cmd_ack_seq, __ATOMIC_ACQUIRE) != next_seq) {
        if (mono_ms() >= deadline) {
            fprintf(stderr, "Timed out waiting for daemon ack (seq=%u)\n", next_seq);
            munmap(st, sizeof(*st));
            return 2;
        }
        usleep(20000);
    }
    int res = st->cmd_result;
    printf("cmd op=%u arg=%u ack_seq=%u result=%d usb_state=%s media_online=%u\n",
           op, arg, next_seq, res, state_name(st->usb_state), st->media_online);
    munmap(st, sizeof(*st));
    return res == 0 ? 0 : 1;
}

static int cli_set_flag(const char *which, uint32_t val)
{
    usb_ssd_state_t *st = state_map(0);
    if (!st) return 1;
    if (strcmp(which, "recording") == 0) {
        __atomic_store_n(&st->recording_busy, val, __ATOMIC_RELEASE);
    } else if (strcmp(which, "opens") == 0) {
        __atomic_store_n(&st->active_open_count, val, __ATOMIC_RELEASE);
    } else {
        munmap(st, sizeof(*st));
        return 2;
    }
    munmap(st, sizeof(*st));
    return 0;
}

static void usage(const char *prog)
{
    fprintf(stderr,
            "Usage: %s [--mock-root DIR] [-v] <command>\n"
            "Commands:\n"
            "  daemon                Run hotplug & control daemon\n"
            "  status                Print current shared state\n"
            "  enable                Enable USB SSD recording (persisted)\n"
            "  disable               Disable USB SSD recording & restore Sink (persisted)\n"
            "  slot <1|2>            Switch target slot (1=/nondev/rm3, 2=/nondev/rm2)\n"
            "  eject                 Safe unmount & cut VBUS (keeps enabled=1)\n"
            "  reconnect             Re-arm Beets DRP after safe eject or error\n"
            "  suspend               Quiesce SSD/xHCI/Beets to stock Sink before Warm Suspend\n"
            "  resume                Re-arm Beets DRP after Warm Resume\n"
            "  set-recording <0|1>   (Test helper) set recording_busy flag\n"
            "  set-opens <N>         (Test helper) set active_open_count\n",
            prog);
}

int main(int argc, char **argv)
{
    int i = 1;
    while (i < argc && argv[i][0] == '-') {
        if (strcmp(argv[i], "--mock-root") == 0 && i + 1 < argc) {
            g_mock_root = argv[++i];
            i++;
        } else if (strcmp(argv[i], "--cfg-path") == 0 && i + 1 < argc) {
            g_cfg_override = argv[++i];
            i++;
        } else if (strcmp(argv[i], "-v") == 0) {
            g_verbose = 1;
            i++;
        } else {
            usage(argv[0]);
            return 2;
        }
    }
    if (i >= argc) {
        usage(argv[0]);
        return 2;
    }

    const char *cmd = argv[i];
    if (strcmp(cmd, "daemon") == 0) return run_daemon();
    if (strcmp(cmd, "status") == 0) return cli_print_status();
    if (strcmp(cmd, "enable") == 0) return cli_send_cmd(USB_SSD_CMD_SET_ENABLE, 1u, 10000u);
    if (strcmp(cmd, "disable") == 0) return cli_send_cmd(USB_SSD_CMD_SET_ENABLE, 0u, 10000u);
    if (strcmp(cmd, "eject") == 0) return cli_send_cmd(USB_SSD_CMD_EJECT, 0u, 10000u);
    if (strcmp(cmd, "reconnect") == 0) return cli_send_cmd(USB_SSD_CMD_RECONNECT, 0u, 10000u);
    if (strcmp(cmd, "suspend") == 0) return cli_send_cmd(USB_SSD_CMD_SUSPEND, 0u, 10000u);
    if (strcmp(cmd, "resume") == 0) return cli_send_cmd(USB_SSD_CMD_RESUME, 0u, 10000u);
    if (strcmp(cmd, "slot") == 0 && i + 1 < argc) {
        int s = atoi(argv[i + 1]);
        if (s != 1 && s != 2) { usage(argv[0]); return 2; }
        return cli_send_cmd(USB_SSD_CMD_SET_SLOT, (uint32_t)(s - 1), 10000u);
    }
    if (strcmp(cmd, "set-recording") == 0 && i + 1 < argc) {
        return cli_set_flag("recording", (uint32_t)atoi(argv[i + 1]));
    }
    if (strcmp(cmd, "set-opens") == 0 && i + 1 < argc) {
        return cli_set_flag("opens", (uint32_t)atoi(argv[i + 1]));
    }

    usage(argv[0]);
    return 2;
}
