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

/* AArch64 Linux syscall numbers for kernel module loading */
#ifndef __NR_init_module
#define __NR_init_module           105
#endif
#ifndef __NR_finit_module
#define __NR_finit_module          273
#endif
#ifndef SYS_init_module
#define SYS_init_module            __NR_init_module
#endif
#ifndef SYS_finit_module
#define SYS_finit_module           __NR_finit_module
#endif

#define UAS_KMOD_PATH              "/usr/kmod/uas.ko"
#define UAS_MAX_KMOD_BYTES         (512u * 1024u)
/* Verified safe UASP max_sectors_kb ceiling on A7M4 4.9.337-scel xhci-hcd.ko:
 *   xhci_alloc_stream_info allocates num_segs=2 (509 free TRBs at TRBS_PER_SEGMENT=256),
 *   and non-coherent DWC3 GFP_ATOMIC ring expansion draws from the 384 KiB ARM64 atomic_pool.
 *   1024 KiB (2048 sectors <= 256 4KB pages) avoids atomic_pool exhaustion & multi-seg bounce bugs. */
#define UAS_SAFE_MAX_SECTORS_KB    1024u
#define QUEUE_TARGET_NR_REQUESTS   128u

/* v6.71 idle power: event-driven mailbox wakeups via a cross-process (NON-private) futex on
 * st->cmd_seq. usb_ssd_state_t lives in the MAP_SHARED file /tmp_wbshd/usb_ssd_state.bin shared by
 * im.elf (usb_ssd_ap.c), this daemon and the CLI client, so FUTEX_WAIT/FUTEX_WAKE MUST NOT carry
 * FUTEX_PRIVATE_FLAG (the futex key is the shmem inode+offset, not the per-process mm). */
#ifndef SYS_futex
#define SYS_futex                  98
#endif
#define USB_SSD_FUTEX_WAIT         0L          /* FUTEX_WAIT (shared) */
#define USB_SSD_FUTEX_WAKE         1L          /* FUTEX_WAKE (shared) */
#define USB_SSD_FUTEX_WAKE_ALL     0x7fffffffL /* INT_MAX waiters */
#ifndef ETIMEDOUT
#define ETIMEDOUT                  110
#endif

/* Hardware poll cadence (non-mock). Commands never wait for these: they wake the futex in < 1 ms.
 *   OFF (enabled=0)     : nothing to poll -> FUTEX_WAIT with a 60 s safety cap (~0 Hz; the cap only
 *                         bounds a SIGTERM that races the futex entry and refreshes heartbeat_sec).
 *   WAITING             : /proc/udm/fusb VBUS poll every 40 ms (UNCHANGED on purpose: the CC1 path
 *                         needs ~205 ms VBUS-seen -> drd=1 incl. the 150 ms orientation flip, so 40 ms
 *                         keeps worst-case VBUS -> drd=1 < 250 ms before enclosures fall back to
 *                         USB 2.0). The old extra 20 ms mailbox tick is gone: 50 Hz -> 25 Hz wakeups.
 *   READY / other states: health poll every 200 ms (UNCHANGED): 20 Hz -> 5 Hz wakeups. */
#define USB_SSD_OFF_SAFETY_WAIT_MS 60000u
#define USB_SSD_WAITING_POLL_MS    40u
#define USB_SSD_HEALTH_POLL_MS     200u

static volatile sig_atomic_t g_stop = 0;
static const char *g_mock_root = NULL;
static const char *g_cfg_override = NULL;

static uint64_t g_boot_rearm_ms = 0;
static uint64_t g_suspend_boot_delta_ms = 0;
static uint64_t g_suspend_start_mono_ms = 0;
static int g_auto_retrain_done = 0;

static int g_futex_unsupported = 0;

static void on_signal(int sig)
{
    (void)sig;
    g_stop = 1;
}

/* Install SIGINT/SIGTERM WITHOUT SA_RESTART so a blocking FUTEX_WAIT returns -EINTR immediately
 * (musl/glibc signal() would set SA_RESTART). */
static void install_signal_handlers(void)
{
#if defined(__linux__)
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = on_signal;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = 0;
    (void)sigaction(SIGINT, &sa, NULL);
    (void)sigaction(SIGTERM, &sa, NULL);
#else
    signal(SIGINT, on_signal);
    signal(SIGTERM, on_signal);
#endif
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

static int path_exists(const char *abs_path)
{
    char p[512];
    resolve_path(p, sizeof(p), abs_path);
    struct stat sb;
    return (stat(p, &sb) == 0) ? 1 : 0;
}

static int read_binary_file(const char *abs_path, uint8_t *buf, size_t buf_sz)
{
    if (!buf || buf_sz == 0) return -EINVAL;
    char p[512];
    resolve_path(p, sizeof(p), abs_path);
    int fd = open(p, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return -errno;
    size_t total = 0;
    while (total < buf_sz) {
        ssize_t n = read(fd, buf + total, buf_sz - total);
        if (n > 0) {
            total += (size_t)n;
        } else if (n == 0) {
            break;
        } else if (errno == EINTR) {
            continue;
        } else {
            int err = -errno;
            close(fd);
            return err;
        }
    }
    close(fd);
    return (int)total;
}

static int read_symlink(const char *abs_path, char *buf, size_t buf_sz)
{
    if (!buf || buf_sz < 2u) return -EINVAL;
    char p[512];
    resolve_path(p, sizeof(p), abs_path);
    ssize_t n = readlink(p, buf, buf_sz - 1u);
    if (n < 0) return -errno;
    buf[n] = '\0';
    return (int)n;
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
    int want_norm = want ? 1 : 0;
    if (read_fusb(&fi) < 0) return -EIO;
    if ((fi.orientation ? 1 : 0) == want_norm) {
        return 0; /* Already at requested orientation: no-op (no write, no delay) */
    }
    if (g_mock_root) {
        char buf[512];
        snprintf(buf, sizeof(buf),
                 "readouts:\n  vbus[USB_OTG_VBUS_PORT1] =%d\n"
                 "extcon drd=%d(host=1)\n"
                 "extcon typec orientation=%d(flipped=1)\n"
                 "extcon typec ss_operation=%d(enable=1)\n",
                 fi.vbus_port1, fi.drd_host, want_norm, fi.ss_operation);
        return write_text_file("/proc/udm/fusb", buf);
    }
    int rc = write_text_file("/proc/udm/fusb", "typec_flip\n");
    if (rc == 0) {
        usleep(150000);
    }
    return rc;
}

static int fusb_set_drd(int want_host)
{
    fusb_info_t fi;
    int want_norm = want_host ? 1 : 0;
    if (read_fusb(&fi) < 0) return -EIO;
    if ((fi.drd_host ? 1 : 0) == want_norm) return 0;
    if (g_mock_root) {
        char buf[512];
        snprintf(buf, sizeof(buf),
                 "readouts:\n  vbus[USB_OTG_VBUS_PORT1] =%d\n"
                 "extcon drd=%d(host=1)\n"
                 "extcon typec orientation=%d(flipped=1)\n"
                 "extcon typec ss_operation=%d(enable=1)\n",
                 fi.vbus_port1, want_norm, fi.orientation, fi.ss_operation);
        return write_text_file("/proc/udm/fusb", buf);
    }
    return write_text_file("/proc/udm/fusb", "drd_flip\n");
}

static int dwc3_set_power_control(const char *mode)
{
    int rc_parent = 0;
    int rc_child = 0;
    if (strcmp(mode, "on") == 0) {
        /* Wake parent dwc3-of-simple (f1080000.usbs) BEFORE child DWC3 (f10c0000.usb)
         * so dwc3_typec_notification_handler / __dwc3_set_mode never touch suspended clocks! */
        rc_parent = write_text_file(
            "/sys/devices/platform/soc/f1080000.usbs/power/control", "on");
        rc_child = write_text_file(
            "/sys/devices/platform/soc/f1080000.usbs/f10c0000.usb/power/control", "on");
    } else {
        /* Return child DWC3 to "auto" BEFORE parent wrapper */
        rc_child = write_text_file(
            "/sys/devices/platform/soc/f1080000.usbs/f10c0000.usb/power/control", mode);
        rc_parent = write_text_file(
            "/sys/devices/platform/soc/f1080000.usbs/power/control", mode);
    }
    return (rc_child == 0) ? 0 : (rc_parent == 0 ? 0 : rc_child);
}

static int sda_present(void)
{
    char buf[64];
    return (read_text_file("/sys/block/sda/size", buf, sizeof(buf)) >= 0) ? 1 : 0;
}

static int xhci_plat_present(void)
{
    char p[512];
    resolve_path(p, sizeof(p), "/sys/bus/platform/devices");
    DIR *dir = opendir(p);
    if (!dir) return 0;
    int found = 0;
    struct dirent *de;
    while ((de = readdir(dir)) != NULL) {
        if (strncmp(de->d_name, "xhci-hcd", 8) == 0) {
            found = 1;
            break;
        }
    }
    closedir(dir);
    return found;
}

static int portmon_select_cc(uint8_t cc_lane)
{
    if (cc_lane == 1u) return write_text_file("/proc/udm/usb_portMonitor", "3\n");
    if (cc_lane == 2u) return write_text_file("/proc/udm/usb_portMonitor", "4\n");
    return -EINVAL;
}

static uint8_t parse_beets_klog(const char *kbuf, char *line_sig, size_t sig_sz)
{
    if (line_sig && sig_sz > 0) line_sig[0] = '\0';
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
    const char *last_evt = NULL;
    uint8_t lane = 0u;
    if (last_conn && (!last_disc || last_conn > last_disc)) {
        last_evt = last_conn;
        char ch = last_conn[38];
        if (ch == '1') lane = 1u;
        else if (ch == '2') lane = 2u;
    } else if (last_disc) {
        last_evt = last_disc;
        lane = 0u;
    }
    if (last_evt && line_sig && sig_sz > 1) {
        const char *ls = last_evt;
        while (ls > kbuf && ls[-1] != '\n') ls--;
        const char *le = strchr(last_evt, '\n');
        size_t len = le ? (size_t)(le - ls) : strlen(ls);
        if (len >= sig_sz) len = sig_sz - 1;
        memcpy(line_sig, ls, len);
        line_sig[len] = '\0';
    }
    return lane;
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

    long sz = syscall(SYS_syslog, SYSLOG_ACTION_SIZE_BUFFER, NULL, 0);
    if (sz <= 0 || sz > 2 * 1024 * 1024) sz = 256 * 1024;
    char *kbuf = (char *)malloc((size_t)sz + 1);
    if (!kbuf) return 0u;

    char prev_sig[128];
    prev_sig[0] = '\0';
    long n0 = syscall(SYS_syslog, SYSLOG_ACTION_READ_ALL, kbuf, (int)sz);
    if (n0 > 0) {
        kbuf[n0] = '\0';
        (void)parse_beets_klog(kbuf, prev_sig, sizeof(prev_sig));
    }

    (void)write_text_file("/proc/udm/usb_beets", "3\n");

    /* Poll klog promptly (10 ms step, capped at 180 ms) instead of blind 180 ms sleep,
     * returning as soon as a fresh timestamped Beets status line appears. */
    uint8_t lane = 0u;
    uint64_t deadline = mono_ms() + 180ULL;
    for (int iter = 0; ; iter++) {
        if (iter > 0) {
            usleep(10000);
        }
        long n = syscall(SYS_syslog, SYSLOG_ACTION_READ_ALL, kbuf, (int)sz);
        if (n > 0) {
            kbuf[n] = '\0';
            char cur_sig[128];
            lane = parse_beets_klog(kbuf, cur_sig, sizeof(cur_sig));
            if (cur_sig[0] != '\0' && strcmp(cur_sig, prev_sig) != 0) {
                break;
            }
        }
        if (mono_ms() >= deadline) {
            break;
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
        usleep(g_mock_root ? 20000 : 50000);
    }
}

static void wait_sda_and_handles_gone(usb_ssd_state_t *st, uint32_t timeout_ms)
{
    uint64_t deadline = mono_ms() + timeout_ms;
    for (;;) {
        int sda_up = sda_present();
        uint32_t opens = __atomic_load_n(&st->active_open_count, __ATOMIC_ACQUIRE);
        if (!sda_up && opens == 0u) {
            break;
        }
        if (mono_ms() >= deadline) {
            log_msg("WARN: disconnect quiesce timeout (sda_present=%d active_open_count=%u)",
                    sda_up, opens);
            break;
        }
        usleep(g_mock_root ? 20000 : 50000);
    }
}

static void wait_xhci_gone(uint32_t timeout_ms)
{
    uint64_t deadline = mono_ms() + timeout_ms;
    while (xhci_plat_present()) {
        if (mono_ms() >= deadline) {
            log_msg("WARN: timeout waiting for xhci-hcd* platform device to disappear");
            break;
        }
        usleep(g_mock_root ? 20000 : 50000);
    }
}

static void teardown_xhci_ex(uint32_t xhci_timeout_ms, uint32_t post_orient_ms, int restore_pm_auto)
{
    fusb_info_t fi;
    int was_host = (read_fusb(&fi) == 0 && fi.drd_host != 0);
    int had_xhci = xhci_plat_present();

    /* Ensure parent f1080000.usbs + child f10c0000.usb runtime PM stay awake during DRD & orientation flips */
    (void)dwc3_set_power_control("on");

    if (was_host) {
        (void)fusb_set_drd(0);
    }

    /* Poll /sys/bus/platform/devices/xhci-hcd* until xHCI actually disappears BEFORE flipping orientation=0 */
    if (was_host || had_xhci) {
        wait_xhci_gone(g_mock_root ? 400u : xhci_timeout_ms);
        if (!g_mock_root) {
            usleep(150000); /* allow dwc3 host_exit -> device_init / up sem_gadget to finish */
        }
    }

    fusb_info_t fi2;
    int orient_was_set = (read_fusb(&fi2) == 0 && fi2.orientation != 0);
    (void)fusb_set_orientation(0);

    if (restore_pm_auto) {
        /* ONLY restore power/control="auto" on disable / explicit EJECT / SUSPEND,
         * and ONLY AFTER xHCI is gone and orientation flip has settled >= 300 ms! */
        uint32_t settle_ms = (post_orient_ms < 300u) ? 300u : post_orient_ms;
        if (!g_mock_root && (was_host || had_xhci || orient_was_set)) {
            usleep((useconds_t)settle_ms * 1000u);
        }
        (void)dwc3_set_power_control("auto");
    }
}

static void mark_hw_disconnect_if_gone(usb_ssd_state_t *st)
{
    if (st->media_online && !sda_present()) {
        __atomic_or_fetch(&st->flags, USB_SSD_FLAG_HW_DISCONNECTED, __ATOMIC_RELEASE);
        st->last_errno = ENODEV;
        st->cc_lane = 0u;
    } else {
        __atomic_and_fetch(&st->flags, (uint8_t)~USB_SSD_FLAG_HW_DISCONNECTED, __ATOMIC_RELEASE);
        st->last_errno = 0;
    }
}

static int pending_cancel_cmd(const usb_ssd_state_t *st)
{
    if (!st) return 0;
    uint32_t cseq = __atomic_load_n(&st->cmd_seq, __ATOMIC_ACQUIRE);
    if (cseq == st->cmd_ack_seq) return 0;
    uint32_t op = st->cmd_op;
    uint32_t arg = st->cmd_arg;
    return (op == USB_SSD_CMD_SUSPEND ||
            op == USB_SSD_CMD_EJECT ||
            (op == USB_SSD_CMD_SET_ENABLE && arg == 0u)) ? 1 : 0;
}

static int wait_sda_gone_cancelable(const usb_ssd_state_t *st, uint32_t timeout_ms)
{
    uint64_t deadline = mono_ms() + timeout_ms;
    while (sda_present()) {
        if (st && (g_stop || pending_cancel_cmd(st))) {
            return -EINTR;
        }
        if (mono_ms() >= deadline) {
            log_msg("WARN: timeout waiting for /sys/block/sda to disappear");
            break;
        }
        usleep(g_mock_root ? 10000 : 25000);
    }
    return 0;
}

static void wait_sda_gone(uint32_t timeout_ms)
{
    (void)wait_sda_gone_cancelable(NULL, timeout_ms);
}

/* ---------- UASP Auto-Load / Auto-Bind & BOT 4096 KiB Tuning ---------- */

static int ensure_uas_module_loaded(void)
{
    if (path_exists("/sys/module/uas")) {
        return 1;
    }

    if (g_mock_root) {
        char p[512];
        resolve_path(p, sizeof(p), UAS_KMOD_PATH);
        int fd = open(p, O_RDONLY | O_CLOEXEC);
        if (fd < 0) {
            log_msg("UASP: %s unavailable in mock root (errno=%d), continuing with BOT",
                    UAS_KMOD_PATH, errno);
            return 0;
        }
        close(fd);
        (void)write_text_file("/mock/uas_loaded", "1\n");
        log_msg("UASP: loaded %s (mock root)", UAS_KMOD_PATH);
        return 1;
    }

    int fd = open(UAS_KMOD_PATH, O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        log_msg("UASP: %s unavailable (errno=%d: %s), continuing with BOT",
                UAS_KMOD_PATH, errno, strerror(errno));
        return 0;
    }

    long rc = syscall(SYS_finit_module, fd, "", 0);
    if (rc == 0) {
        close(fd);
        log_msg("UASP: loaded %s via finit_module", UAS_KMOD_PATH);
        return 1;
    }
    int err = errno;
    if (err == EEXIST) {
        close(fd);
        log_msg("UASP: module uas already loaded (EEXIST)");
        return 1;
    }

    if (err == ENOSYS) {
        uint8_t *buf = (uint8_t *)malloc(UAS_MAX_KMOD_BYTES + 1u);
        if (!buf) {
            close(fd);
            log_msg("UASP: out of memory allocating init_module buffer, continuing with BOT");
            return 0;
        }
        size_t total = 0;
        int read_err = 0;
        while (total <= UAS_MAX_KMOD_BYTES) {
            ssize_t nr = read(fd, buf + total, (UAS_MAX_KMOD_BYTES + 1u) - total);
            if (nr > 0) {
                total += (size_t)nr;
            } else if (nr == 0) {
                break;
            } else if (errno == EINTR) {
                continue;
            } else {
                read_err = errno;
                break;
            }
        }
        close(fd);
        if (read_err != 0 || total == 0u || total > UAS_MAX_KMOD_BYTES) {
            free(buf);
            log_msg("UASP: invalid %s for init_module (total=%zu err=%d), continuing with BOT",
                    UAS_KMOD_PATH, total, read_err);
            return 0;
        }
        rc = syscall(SYS_init_module, buf, (unsigned long)total, "");
        int err2 = (rc < 0) ? errno : 0;
        free(buf);
        if (rc == 0) {
            log_msg("UASP: loaded %s via init_module (%zu bytes)", UAS_KMOD_PATH, total);
            return 1;
        }
        if (err2 == EEXIST) {
            log_msg("UASP: module uas already loaded (init_module EEXIST)");
            return 1;
        }
        log_msg("UASP: init_module(%s) failed (errno=%d: %s), continuing with BOT",
                UAS_KMOD_PATH, err2, strerror(err2));
        return 0;
    }

    close(fd);
    log_msg("UASP: finit_module(%s) failed (errno=%d: %s), continuing with BOT",
            UAS_KMOD_PATH, err, strerror(err));
    return 0;
}

static int is_usb_iface_name(const char *s)
{
    if (!s || !isdigit((unsigned char)s[0])) return 0;
    const char *p = s;
    while (isdigit((unsigned char)*p)) p++;
    if (*p != '-') return 0;
    p++;
    if (!isdigit((unsigned char)*p)) return 0;
    while (isdigit((unsigned char)*p) || *p == '.') p++;
    if (*p != ':') return 0;
    p++;
    if (!isdigit((unsigned char)*p)) return 0;
    while (isdigit((unsigned char)*p)) p++;
    if (*p != '.') return 0;
    p++;
    if (!isdigit((unsigned char)*p)) return 0;
    while (isdigit((unsigned char)*p)) p++;
    return (*p == '\0') ? 1 : 0;
}

static int iface_to_dev_id(const char *iface_id, char *dev_out, size_t dev_sz)
{
    if (!iface_id || !dev_out || dev_sz == 0) return 0;
    const char *colon = strchr(iface_id, ':');
    if (!colon || colon == iface_id) return 0;
    size_t len = (size_t)(colon - iface_id);
    if (len >= dev_sz) return 0;
    memcpy(dev_out, iface_id, len);
    dev_out[len] = '\0';
    return 1;
}

static int extract_usb_iface_from_path(const char *path, char *out, size_t out_sz)
{
    if (!path || !out || out_sz == 0) return 0;
    int found = 0;
    const char *p = path;
    while (*p) {
        while (*p == '/') p++;
        if (!*p) break;
        const char *seg = p;
        while (*p && *p != '/') p++;
        size_t len = (size_t)(p - seg);
        if (len > 0 && len < 64u && len < out_sz) {
            char tmp[64];
            memcpy(tmp, seg, len);
            tmp[len] = '\0';
            if (is_usb_iface_name(tmp)) {
                memcpy(out, tmp, len + 1u);
                found = 1;
            }
        }
    }
    return found;
}

static int scan_usb_driver_for_iface(const char *drv_dir, char *out, size_t out_sz)
{
    char p[512];
    resolve_path(p, sizeof(p), drv_dir);
    DIR *dir = opendir(p);
    if (!dir) return 0;
    char fallback[64];
    fallback[0] = '\0';
    int found_ss = 0;
    struct dirent *de;
    while ((de = readdir(dir)) != NULL) {
        if (!is_usb_iface_name(de->d_name)) continue;
        if (strncmp(de->d_name, "2-", 2) == 0) {
            snprintf(out, out_sz, "%s", de->d_name);
            found_ss = 1;
            break;
        }
        if (!fallback[0]) {
            snprintf(fallback, sizeof(fallback), "%s", de->d_name);
        }
    }
    closedir(dir);
    if (found_ss) return 1;
    if (fallback[0]) {
        snprintf(out, out_sz, "%s", fallback);
        return 1;
    }
    return 0;
}

static int discover_sda_usb_iface(char *iface_out, size_t iface_sz,
                                  char *dev_out, size_t dev_sz)
{
    char linkbuf[512];
    if (read_symlink("/sys/block/sda/device", linkbuf, sizeof(linkbuf)) > 0 &&
        extract_usb_iface_from_path(linkbuf, iface_out, iface_sz) &&
        iface_to_dev_id(iface_out, dev_out, dev_sz)) {
        return 1;
    }
    if (read_symlink("/sys/block/sda", linkbuf, sizeof(linkbuf)) > 0 &&
        extract_usb_iface_from_path(linkbuf, iface_out, iface_sz) &&
        iface_to_dev_id(iface_out, dev_out, dev_sz)) {
        return 1;
    }
    if (scan_usb_driver_for_iface("/sys/bus/usb/drivers/usb-storage", iface_out, iface_sz) &&
        iface_to_dev_id(iface_out, dev_out, dev_sz)) {
        return 1;
    }
    if (scan_usb_driver_for_iface("/sys/bus/usb/drivers/uas", iface_out, iface_sz) &&
        iface_to_dev_id(iface_out, dev_out, dev_sz)) {
        return 1;
    }
    /* Fallback to standard A7M4 SuperSpeed USB 3.2 port interface */
    snprintf(iface_out, iface_sz, "2-1:1.0");
    snprintf(dev_out, dev_sz, "2-1");
    return 1;
}

static int usb_dev_has_uasp_alt(const char *dev_id)
{
    if (!dev_id || !dev_id[0]) return 0;
    char rel[256];
    snprintf(rel, sizeof(rel), "/sys/bus/usb/devices/%s/descriptors", dev_id);
    uint8_t buf[4096];
    int n = read_binary_file(rel, buf, sizeof(buf));
    if (n < 9) return 0;

    size_t total = (size_t)n;
    size_t off = 0;
    while (off + 2u <= total) {
        uint8_t blen = buf[off];
        uint8_t btype = buf[off + 1u];
        if (blen < 2u || off + (size_t)blen > total) {
            break;
        }
        /* USB Interface Descriptor (bDescriptorType == 4, len >= 9):
         *   +2 bInterfaceNumber   == 0
         *   +5 bInterfaceClass    == 0x08 (Mass Storage)
         *   +6 bInterfaceSubClass == 0x06 (SCSI transparent)
         *   +7 bInterfaceProtocol == 0x62 (UASP) */
        if (btype == 4u && blen >= 9u &&
            buf[off + 2u] == 0x00u &&
            buf[off + 5u] == 0x08u &&
            buf[off + 6u] == 0x06u &&
            buf[off + 7u] == 0x62u) {
            return 1;
        }
        off += (size_t)blen;
    }
    return 0;
}

static int usb_iface_driver_matches(const char *dev_id, const char *iface_id, const char *drv_name)
{
    char rel[256];
    snprintf(rel, sizeof(rel), "/sys/bus/usb/drivers/%s/%s", drv_name, iface_id);
    if (path_exists(rel)) {
        return 1;
    }
    char linkbuf[512];
    snprintf(rel, sizeof(rel), "/sys/bus/usb/devices/%s/driver", iface_id);
    int n = read_symlink(rel, linkbuf, sizeof(linkbuf));
    if (n <= 0 && dev_id && dev_id[0]) {
        snprintf(rel, sizeof(rel), "/sys/bus/usb/devices/%s/%s/driver", dev_id, iface_id);
        n = read_symlink(rel, linkbuf, sizeof(linkbuf));
    }
    if (n > 0) {
        const char *base = strrchr(linkbuf, '/');
        base = base ? (base + 1) : linkbuf;
        if (strcmp(base, drv_name) == 0) {
            return 1;
        }
    }
    return 0;
}

static uint32_t usb_iface_read_protocol(const char *dev_id, const char *iface_id)
{
    char rel[256];
    char buf[64];
    snprintf(rel, sizeof(rel), "/sys/bus/usb/devices/%s/bInterfaceProtocol", iface_id);
    int n = read_text_file(rel, buf, sizeof(buf));
    if (n < 0 && dev_id && dev_id[0]) {
        snprintf(rel, sizeof(rel), "/sys/bus/usb/devices/%s/%s/bInterfaceProtocol", dev_id, iface_id);
        n = read_text_file(rel, buf, sizeof(buf));
    }
    if (n < 0) return 0u;
    return (uint32_t)strtoul(buf, NULL, 16);
}

static int usb_iface_is_uasp_active(const char *dev_id, const char *iface_id)
{
    if (usb_iface_driver_matches(dev_id, iface_id, "uas")) return 1;
    if (usb_iface_read_protocol(dev_id, iface_id) == 0x62u) return 1;
    return 0;
}

static uint32_t read_sda_u32(const char *abs_path)
{
    char buf[64];
    if (read_text_file(abs_path, buf, sizeof(buf)) < 0) {
        return 0u;
    }
    return (uint32_t)strtoul(buf, NULL, 10);
}

static uint32_t read_sda_queue_depth(void)
{
    return read_sda_u32("/sys/block/sda/device/queue_depth");
}

static uint32_t read_sda_max_sectors_kb(void)
{
    return read_sda_u32("/sys/block/sda/queue/max_sectors_kb");
}

static uint32_t read_sda_max_hw_sectors_kb(void)
{
    return read_sda_u32("/sys/block/sda/queue/max_hw_sectors_kb");
}

static uint32_t read_sda_nr_requests(void)
{
    return read_sda_u32("/sys/block/sda/queue/nr_requests");
}

/* Attempt clean handoff from usb-storage (BOT) -> uas (UASP 32-stream) strictly BEFORE media_online=1.
 * Returns:
 *   1        : UASP active and /dev/sda ready under uas
 *   0        : Staying on usb-storage BOT (or cleanly fell back to BOT) with /dev/sda ready
 *  -EINTR    : Aborted immediately due to g_stop or pending SUSPEND/EJECT/DISABLE command
 *  -ENODEV   : Aborted due to VBUS loss (physical disconnect)
 *  -ETIMEDOUT: UASP failed AND fallback re-bind to usb-storage failed to restore /dev/sda
 */
static int try_upgrade_to_uasp(usb_ssd_state_t *st)
{
    if (!st || st->speed_mbps < 5000u || st->media_online) return 0;
    if (__atomic_load_n(&st->active_open_count, __ATOMIC_ACQUIRE) != 0u) return 0;
    if (__atomic_load_n(&st->recording_busy, __ATOMIC_ACQUIRE) != 0u) return 0;
    if (g_stop || pending_cancel_cmd(st)) return -EINTR;

    char iface_id[64];
    char dev_id[64];
    (void)discover_sda_usb_iface(iface_id, sizeof(iface_id), dev_id, sizeof(dev_id));

    if (usb_iface_is_uasp_active(dev_id, iface_id)) {
        return 1;
    }

    if (!usb_dev_has_uasp_alt(dev_id)) {
        return 0;
    }

    if (!ensure_uas_module_loaded()) {
        return 0;
    }

    if (!usb_iface_driver_matches(dev_id, iface_id, "usb-storage")) {
        log_msg("UASP: %s not bound to usb-storage, skipping UASP upgrade", iface_id);
        return 0;
    }

    if (!path_exists("/sys/bus/usb/drivers/uas/bind") ||
        !path_exists("/sys/bus/usb/drivers/usb-storage/unbind")) {
        log_msg("UASP: driver bind/unbind sysfs unavailable, staying on usb-storage BOT");
        return 0;
    }

    if (g_stop || pending_cancel_cmd(st)) return -EINTR;

    char wbuf[80];
    snprintf(wbuf, sizeof(wbuf), "%s\n", iface_id);

    log_msg("UASP: upgrading %s (%s) from usb-storage to uas", iface_id, dev_id);
    int unbind_rc = write_text_file("/sys/bus/usb/drivers/usb-storage/unbind", wbuf);
    if (unbind_rc < 0) {
        fusb_info_t fi_u;
        if ((read_fusb(&fi_u) == 0 && fi_u.vbus_port1 == 0) || !sda_present()) {
            log_msg("UASP: unbind %s failed with physical disconnect (rc=%d)", iface_id, unbind_rc);
            return -ENODEV;
        }
        log_msg("UASP: unbind %s from usb-storage failed (rc=%d), staying on BOT",
                iface_id, unbind_rc);
        return 0;
    }

    if (wait_sda_gone_cancelable(st, g_mock_root ? 200u : 1000u) == -EINTR) {
        return -EINTR;
    }
    if (g_stop || pending_cancel_cmd(st)) return -EINTR;

    fusb_info_t fi;
    if (read_fusb(&fi) == 0 && fi.vbus_port1 == 0) {
        return -ENODEV;
    }
    if (sda_present()) {
        log_msg("UASP: stale /sys/block/sda still present after unbind, skipping uas bind");
        return 0;
    }

    int bind_rc = write_text_file("/sys/bus/usb/drivers/uas/bind", wbuf);
    int uas_found = 0;
    if (bind_rc == 0) {
        uint64_t deadline = mono_ms() + (g_mock_root ? 400ULL : 2500ULL);
        for (;;) {
            if (g_stop || pending_cancel_cmd(st)) {
                return -EINTR;
            }
            if (read_fusb(&fi) == 0 && fi.vbus_port1 == 0) {
                return -ENODEV;
            }
            if (probe_sda_info(st)) {
                uas_found = 1;
                break;
            }
            if (mono_ms() >= deadline) {
                break;
            }
            usleep(g_mock_root ? 20000 : 50000);
        }
    }

    if (uas_found && usb_iface_is_uasp_active(dev_id, iface_id)) {
        return 1;
    }

    /* Automatic safe fallback: abort immediately if canceled or unplugged */
    if (g_stop || pending_cancel_cmd(st)) {
        return -EINTR;
    }
    if (read_fusb(&fi) == 0 && fi.vbus_port1 == 0) {
        return -ENODEV;
    }

    log_msg("UASP: bind/probe failed for %s (bind_rc=%d found=%d), reverting to usb-storage",
            iface_id, bind_rc, uas_found);

    (void)write_text_file("/sys/bus/usb/drivers/uas/unbind", wbuf);
    if (wait_sda_gone_cancelable(st, g_mock_root ? 200u : 1000u) == -EINTR) {
        return -EINTR;
    }
    if (g_stop || pending_cancel_cmd(st)) {
        return -EINTR;
    }
    if (read_fusb(&fi) == 0 && fi.vbus_port1 == 0) {
        return -ENODEV;
    }

    int rebind_rc = write_text_file("/sys/bus/usb/drivers/usb-storage/bind", wbuf);
    int bot_found = 0;
    if (rebind_rc == 0 || rebind_rc == -EBUSY) {
        uint64_t deadline = mono_ms() + (g_mock_root ? 400ULL : 2500ULL);
        for (;;) {
            if (g_stop || pending_cancel_cmd(st)) {
                return -EINTR;
            }
            if (read_fusb(&fi) == 0 && fi.vbus_port1 == 0) {
                return -ENODEV;
            }
            if (probe_sda_info(st)) {
                bot_found = 1;
                break;
            }
            if (mono_ms() >= deadline) {
                break;
            }
            usleep(g_mock_root ? 20000 : 50000);
        }
    }

    if (bot_found) {
        log_msg("UASP upgrade failed -> fell back cleanly to usb-storage BOT");
        return 0;
    }

    log_msg("ERROR: UASP fallback re-bind to usb-storage failed for %s (rebind_rc=%d)",
            iface_id, rebind_rc);
    return -ETIMEDOUT;
}

static int wait_sda_queue_ready_cancelable(usb_ssd_state_t *st, uint32_t timeout_ms)
{
    /* Linux 4.9 sd_probe_async() -> device_add_disk() exposes /sys/block/sda/size and
     * /dev/sda BEFORE partition scan finishes and blk_register_queue() creates
     * /sys/block/sda/queue/{max_sectors_kb,nr_requests,...}. Wait cleanly so every
     * UASP/BOT queue tuning write actually lands on real hardware instead of -ENOENT! */
    uint64_t deadline = mono_ms() + (uint64_t)timeout_ms;
    for (;;) {
        if (read_sda_max_sectors_kb() > 0u && read_sda_nr_requests() > 0u) {
            return 1;
        }
        if (g_stop || (st && pending_cancel_cmd(st))) {
            return -EINTR;
        }
        fusb_info_t fi;
        if (read_fusb(&fi) == 0 && fi.vbus_port1 == 0) {
            return -ENODEV;
        }
        if (mono_ms() >= deadline) {
            return 0;
        }
        usleep(g_mock_root ? 10000 : 20000);
    }
}

static int tune_sda_queue(usb_ssd_state_t *st, int uasp_active)
{
    if (!st) return 0;

    int q_ready = wait_sda_queue_ready_cancelable(st, g_mock_root ? 80u : 1500u);
    if (q_ready < 0) {
        return q_ready; /* -EINTR (canceled) or -ENODEV (VBUS dropped before queue sysfs appeared) */
    }

    char iface_id[64];
    char dev_id[64];
    (void)discover_sda_usb_iface(iface_id, sizeof(iface_id), dev_id, sizeof(dev_id));

    /* 1. Protocol-specific max_sectors / max_sectors_kb tuning (SuperSpeed >= 5000 Mbps only;
     *    USB 2.0 480 Mbps drives keep stock 240-sector / 120 KiB safety limit untouched). */
    int bot_tuned = 0;
    if (st->speed_mbps >= 5000u) {
        if (uasp_active) {
            uint32_t hw_kb = read_sda_max_hw_sectors_kb();
            if (hw_kb == 0u) {
                hw_kb = read_sda_max_sectors_kb();
            }
            uint32_t target_kb = (hw_kb > 0u && hw_kb < UAS_SAFE_MAX_SECTORS_KB)
                ? hw_kb : UAS_SAFE_MAX_SECTORS_KB;
            char val[32];
            snprintf(val, sizeof(val), "%u\n", target_kb);
            if (write_text_file("/sys/block/sda/queue/max_sectors_kb", val) < 0) {
                /* Step down cleanly if VPD max_dev_sectors < max_hw_sectors */
                static const uint32_t fallbacks[] = { 512u, 256u, 128u, 64u };
                for (size_t i = 0; i < sizeof(fallbacks) / sizeof(fallbacks[0]); i++) {
                    uint32_t cand = fallbacks[i];
                    if (cand >= target_kb) continue;
                    uint32_t cur = read_sda_max_sectors_kb();
                    if (cur >= cand) break;
                    snprintf(val, sizeof(val), "%u\n", cand);
                    if (write_text_file("/sys/block/sda/queue/max_sectors_kb", val) == 0) {
                        break;
                    }
                }
            }
        } else {
            if (write_text_file("/sys/block/sda/device/max_sectors", "8192\n") == 0 &&
                write_text_file("/sys/block/sda/queue/max_sectors_kb", "4096\n") == 0) {
                uint32_t kb = read_sda_max_sectors_kb();
                if (kb >= 4096u) {
                    st->max_sectors_kb = kb;
                    bot_tuned = 1;
                }
            }
            if (!bot_tuned) {
                if (write_text_file("/sys/block/sda/device/max_sectors", "4096\n") == 0 &&
                    write_text_file("/sys/block/sda/queue/max_sectors_kb", "2048\n") == 0) {
                    uint32_t kb = read_sda_max_sectors_kb();
                    if (kb >= 2048u) {
                        st->max_sectors_kb = kb;
                        bot_tuned = 1;
                    }
                }
            }
        }
    }

    uint32_t cur_kb = read_sda_max_sectors_kb();
    if (cur_kb > 0u) {
        st->max_sectors_kb = cur_kb;
    }

    /* 2. Block request tag pool, bio merging, CPU completion affinity, and BDI read-ahead
     *    for BOTH UASP (uas) and BOT (usb-storage):
     *      - nr_requests = 128 (fallback 64): prevent AIO burst tag exhaustion
     *      - nomerges = 0: full front/back bio merging
     *      - rq_affinity = 1: keep block softirq completions on CPU 2 / submitting group
     *        without forced cross-CPU IPI1 CSDs onto submitting CPU 0/1 (v6.62 fix)
     *      - read_ahead_kb = 256: prevent 32-64 MiB VPD io_opt read-ahead thrashing RAM */
    int nr_rc = write_text_file("/sys/block/sda/queue/nr_requests", "128\n");
    uint32_t nr_req = read_sda_nr_requests();
    if (nr_rc < 0 || (nr_req > 0u && nr_req < QUEUE_TARGET_NR_REQUESTS)) {
        (void)write_text_file("/sys/block/sda/queue/nr_requests", "64\n");
        nr_req = read_sda_nr_requests();
    }

    (void)write_text_file("/sys/block/sda/queue/nomerges", "0\n");
    (void)write_text_file("/sys/block/sda/queue/rq_affinity", "1\n");
    (void)write_text_file("/sys/block/sda/queue/read_ahead_kb", "256\n");

    /* Switch legacy SCSI block scheduler from CFQ/deadline -> noop when available
     * (eliminates CFQ rotational idle-slice stalls on 10 Gbps UASP NVMe SSDs). */
    char sched_buf[128];
    if (read_text_file("/sys/block/sda/queue/scheduler", sched_buf, sizeof(sched_buf)) >= 0) {
        if (strstr(sched_buf, "noop") != NULL && strstr(sched_buf, "[noop]") == NULL) {
            (void)write_text_file("/sys/block/sda/queue/scheduler", "noop\n");
        }
    }

    uint32_t proto = usb_iface_read_protocol(dev_id, iface_id);
    if (proto == 0u) {
        proto = uasp_active ? 0x62u : 0x50u;
    }
    uint32_t qd = read_sda_queue_depth();
    uint32_t hw_kb = read_sda_max_hw_sectors_kb();
    if (hw_kb == 0u) {
        hw_kb = st->max_sectors_kb;
    }

    if (uasp_active) {
        log_msg("UASP active: %s (proto=%02x, queue_depth=%u, max_sectors_kb=%u, max_hw_sectors_kb=%u, nr_requests=%u)",
                iface_id, proto, qd, st->max_sectors_kb, hw_kb, nr_req);
    } else if (bot_tuned) {
        log_msg("BOT max_sectors tuned: max_sectors_kb=%u (proto=%02x, queue_depth=%u, max_hw_sectors_kb=%u, nr_requests=%u)",
                st->max_sectors_kb, proto, qd, hw_kb, nr_req);
    } else {
        log_msg("BOT queue tuned: %s (proto=%02x, queue_depth=%u, max_sectors_kb=%u, max_hw_sectors_kb=%u, nr_requests=%u)",
                iface_id, proto, qd, st->max_sectors_kb, hw_kb, nr_req);
    }
    return 0;
}

static int bringup_host_for_cc(usb_ssd_state_t *st, uint8_t cc_lane, uint64_t vbus_t0_ms)
{
    /* Verified A7M4 10 Gbps polarity: CC1 -> orientation=1, CC2 -> orientation=0 */
    int want_orient = (cc_lane == 1u) ? 1 : 0;

    for (int attempt = 0; attempt < 2; attempt++) {
        if (pending_cancel_cmd(st)) {
            g_auto_retrain_done = 0;
            clear_dev_info(st);
            st->usb_state = USB_SSD_STATE_WAITING;
            st->last_errno = 0;
            publish_state(st);
            log_msg("Bringup aborted before linkup: pending SUSPEND/EJECT/DISABLE command");
            return -EINTR;
        }
        __atomic_and_fetch(&st->flags, (uint8_t)~USB_SSD_FLAG_HW_DISCONNECTED, __ATOMIC_RELEASE);
        st->last_errno = 0;
        st->cc_lane = cc_lane;
        st->usb_state = USB_SSD_STATE_LINKING;
        publish_state(st);

        if (attempt == 0) {
            log_msg("Detected CC%u -> DWC3 PM=on, portMonitor=%u, DWC3 orientation=%d",
                    (unsigned)cc_lane, cc_lane == 1u ? 3u : 4u, want_orient);
        } else {
            log_msg("Auto-retrain (1/1) re-bringup CC%u -> DWC3 PM=on, portMonitor=%u, DWC3 orientation=%d",
                    (unsigned)cc_lane, cc_lane == 1u ? 3u : 4u, want_orient);
        }

        /* CRITICAL (v6.57): Wake DWC3 + parent f1080000.usbs runtime PM BEFORE portMonitor/orientation!
         * Tightened bringup (v6.59): keep VBUS -> drd=1 < 250 ms so SuperSpeed LFPS Rx.Detect
         * starts promptly before enclosures fall back to USB 2.0 (480 Mbps).
         * fusb_set_orientation() is a zero-write, zero-delay no-op when already at want_orient. */
        (void)dwc3_set_power_control("on");
        if (!g_mock_root) usleep(10000);
        (void)portmon_select_cc(cc_lane);
        if (!g_mock_root) usleep(25000);
        (void)fusb_set_orientation(want_orient);
        (void)fusb_set_drd(1);

        if (attempt == 0 && vbus_t0_ms > 0) {
            uint64_t drd_elapsed = mono_ms() - vbus_t0_ms;
            log_msg("Host DRD=1 asserted for CC%u in %llu ms from VBUS detect",
                    (unsigned)cc_lane, (unsigned long long)drd_elapsed);
        }

        /* Wait up to 4.5s for /dev/sda enumeration; abort promptly on SUSPEND/EJECT/DISABLE! */
        uint64_t deadline = mono_ms() + (g_mock_root ? 500ULL : 4500ULL);
        int found = 0;
        while (!g_stop && !pending_cancel_cmd(st) && mono_ms() < deadline) {
            if (probe_sda_info(st)) {
                found = 1;
                break;
            }
            usleep(g_mock_root ? 20000 : 50000);
        }

        if (pending_cancel_cmd(st)) {
            log_msg("Bringup aborted during enumeration: pending SUSPEND/EJECT/DISABLE command");
            teardown_xhci_ex(1000u, 0u, /*restore_pm_auto=*/0);
            g_auto_retrain_done = 0;
            clear_dev_info(st);
            st->usb_state = USB_SSD_STATE_WAITING;
            st->last_errno = 0;
            publish_state(st);
            return -EINTR;
        }

        if (found) {
            /* 1x bounded auto-retrain on USB 2.0 480 Mbps fallback BEFORE exposing/mounting.
             * NEVER retrain while media_online, recording_busy, or active_open_count != 0! */
            uint32_t rec_busy = __atomic_load_n(&st->recording_busy, __ATOMIC_ACQUIRE);
            uint32_t open_cnt = __atomic_load_n(&st->active_open_count, __ATOMIC_ACQUIRE);
            if (attempt == 0 &&
                st->speed_mbps == 480u &&
                !g_auto_retrain_done &&
                !st->media_online &&
                rec_busy == 0u &&
                open_cnt == 0u &&
                !g_stop &&
                !pending_cancel_cmd(st)) {
                g_auto_retrain_done = 1;
                log_msg("480 Mbps fallback detected -> auto-retrain (1/1) for CC%u (before mount)",
                        (unsigned)cc_lane);
                /* Clean safe teardown: drd=0 -> poll xhci-hcd* gone -> orientation=0, keep PM=on */
                teardown_xhci_ex(3000u, 0u, /*restore_pm_auto=*/0);
                wait_sda_gone(g_mock_root ? 200u : 500u);
                if (!g_mock_root && !pending_cancel_cmd(st)) {
                    usleep(150000); /* brief settle before SuperSpeed re-bringup */
                }

                if (pending_cancel_cmd(st)) {
                    g_auto_retrain_done = 0;
                    clear_dev_info(st);
                    st->usb_state = USB_SSD_STATE_WAITING;
                    st->last_errno = 0;
                    publish_state(st);
                    log_msg("Auto-retrain (1/1) aborted: pending SUSPEND/EJECT/DISABLE command");
                    return -EINTR;
                }

                /* Abort cleanly if user physically unplugged during teardown/settle */
                fusb_info_t fi_after;
                if (read_fusb(&fi_after) == 0 && fi_after.vbus_port1 == 0) {
                    g_auto_retrain_done = 0;
                    clear_dev_info(st);
                    st->usb_state = USB_SSD_STATE_WAITING;
                    st->last_errno = 0;
                    publish_state(st);
                    log_msg("Auto-retrain (1/1) aborted: VBUS lost (physical disconnect)");
                    return -ENODEV;
                }

                clear_dev_info(st);
                continue;
            }

            if (attempt > 0) {
                log_msg("Auto-retrain (1/1) result: speed_mbps=%u (usb_speed_warn=%u)",
                        st->speed_mbps, (unsigned)st->usb_speed_warn);
            }

            /* Upgrade SuperSpeed drives to UASP (32-stream) strictly BEFORE media_online=1,
             * or tune BOT max_sectors (8192 -> 4096 KiB, fallback 4096 -> 2048 KiB). */
            int uasp_active = 0;
            int uas_canceled = 0;
            int vbus_lost = 0;
            if (st->speed_mbps >= 5000u &&
                !st->media_online &&
                !g_stop &&
                !pending_cancel_cmd(st)) {
                int uas_rc = try_upgrade_to_uasp(st);
                if (uas_rc == 1) {
                    uasp_active = 1;
                } else if (uas_rc == -EINTR) {
                    uas_canceled = 1;
                } else if (uas_rc == -ENODEV) {
                    vbus_lost = 1;
                } else if (uas_rc < 0) {
                    log_msg("ERROR: /dev/sda lost during UASP upgrade & BOT fallback (rc=%d)", uas_rc);
                    teardown_xhci_ex(3000u, 0u, /*restore_pm_auto=*/0);
                    clear_dev_info(st);
                    st->last_errno = -uas_rc;
                    st->usb_state = USB_SSD_STATE_ERROR;
                    publish_state(st);
                    return uas_rc;
                }
            }

            if (!vbus_lost && !uas_canceled && !g_stop && !pending_cancel_cmd(st)) {
                int tune_rc = tune_sda_queue(st, uasp_active);
                if (tune_rc == -ENODEV) {
                    vbus_lost = 1;
                } else if (tune_rc == -EINTR) {
                    uas_canceled = 1;
                }
            }

            if (vbus_lost) {
                log_msg("Bringup aborted: VBUS lost during UASP/queue setup (physical disconnect)");
                teardown_xhci_ex(3000u, 0u, /*restore_pm_auto=*/0);
                g_auto_retrain_done = 0;
                clear_dev_info(st);
                st->usb_state = USB_SSD_STATE_WAITING;
                st->last_errno = 0;
                publish_state(st);
                return -ENODEV;
            }

            if (uas_canceled || g_stop || pending_cancel_cmd(st)) {
                log_msg("Bringup aborted before mount: pending SUSPEND/EJECT/DISABLE command");
                teardown_xhci_ex(1000u, 0u, /*restore_pm_auto=*/0);
                g_auto_retrain_done = 0;
                clear_dev_info(st);
                st->usb_state = USB_SSD_STATE_WAITING;
                st->last_errno = 0;
                publish_state(st);
                return -EINTR;
            }

            uint32_t ready_qd = read_sda_queue_depth();
            uint32_t ready_hw_kb = read_sda_max_hw_sectors_kb();
            if (ready_hw_kb == 0u) ready_hw_kb = st->max_sectors_kb;
            uint32_t ready_nr_req = read_sda_nr_requests();

            st->usb_state = USB_SSD_STATE_READY;
            st->media_online = 1u;
            st->last_errno = 0;
            __atomic_and_fetch(&st->flags, (uint8_t)~USB_SSD_FLAG_HW_DISCONNECTED, __ATOMIC_RELEASE);
            __atomic_add_fetch(&st->media_gen, 1u, __ATOMIC_RELEASE);
            publish_state(st);
            log_msg("READY: /dev/sda %s %s (%llu MiB, %u Mbps, proto=%02x, queue_depth=%u, max_sectors_kb=%u, max_hw_sectors_kb=%u, nr_requests=%u) -> SLOT_%u (rm%u)",
                    st->vendor, st->model,
                    (unsigned long long)(st->capacity_bytes / (1024ULL * 1024ULL)),
                    st->speed_mbps, uasp_active ? 0x62u : 0x50u,
                    ready_qd, st->max_sectors_kb, ready_hw_kb, ready_nr_req,
                    (unsigned)(st->target_slot + 1u), (unsigned)(st->target_rm_index + 1u));
            return 0;
        }

        log_msg("ERROR: timed out waiting for /dev/sda after CC%u linkup%s",
                (unsigned)cc_lane, attempt > 0 ? " (auto-retrain 1/1)" : "");
        /* Keep power/control="on" while enabled==1 so rapid unplug/replug never hits DWC3 runtime-suspend oops! */
        teardown_xhci_ex(3000u, 0u, /*restore_pm_auto=*/0);
        st->last_errno = ETIMEDOUT;
        st->usb_state = USB_SSD_STATE_ERROR;
        publish_state(st);
        return -ETIMEDOUT;
    }

    return -ETIMEDOUT;
}

static void unmount_media_if_online_ex(usb_ssd_state_t *st, uint8_t next_state, int wait_sda_gone)
{
    if (st->media_online) {
        st->usb_state = USB_SSD_STATE_EJECTING;
        st->media_online = 0u;
        __atomic_add_fetch(&st->media_gen, 1u, __ATOMIC_RELEASE);
        publish_state(st);
        if (wait_sda_gone) {
            wait_sda_and_handles_gone(st, g_mock_root ? 400u : 4000u);
        } else {
            wait_handles_closed(st, g_mock_root ? 300u : 3000u);
        }
    } else if (wait_sda_gone) {
        wait_sda_and_handles_gone(st, g_mock_root ? 400u : 4000u);
    }
    st->usb_state = next_state;
    publish_state(st);
}

static void unmount_media_if_online(usb_ssd_state_t *st, uint8_t next_state)
{
    unmount_media_if_online_ex(st, next_state, 0);
}

static void resume_from_suspend(usb_ssd_state_t *st, const char *reason)
{
    __atomic_and_fetch(&st->flags, (uint8_t)~USB_SSD_FLAG_HW_DISCONNECTED, __ATOMIC_RELEASE);
    (void)dwc3_set_power_control("on");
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
    log_msg("Resumed from Warm Suspend (%s): DWC3 PM=on & Beets re-armed to DRP/Host (rc=%d)", reason, rc);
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
            mark_hw_disconnect_if_gone(st);
            unmount_media_if_online(st, USB_SSD_STATE_EJECTING);
            teardown_xhci_ex(3000u, 300u, /*restore_pm_auto=*/1);
            (void)buspwr_set_role(BUSPWR_ROLE_SINK);
            g_boot_rearm_ms = 0;
            g_auto_retrain_done = 0;
            clear_dev_info(st);
            __atomic_and_fetch(&st->flags, (uint8_t)~USB_SSD_FLAG_HW_DISCONNECTED, __ATOMIC_RELEASE);
            st->usb_state = USB_SSD_STATE_OFF;
            st->last_errno = 0;
            publish_state(st);
            log_msg("Disabled: restored USB-C to Sink/Peripheral & DWC3 PM=auto");
        } else {
            __atomic_and_fetch(&st->flags, (uint8_t)~USB_SSD_FLAG_HW_DISCONNECTED, __ATOMIC_RELEASE);
            (void)dwc3_set_power_control("on");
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
            log_msg("Enabled: DWC3 PM=on & Beets switched to DRP/Host (target SLOT_%u / rm%u)",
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
            mark_hw_disconnect_if_gone(st);
            unmount_media_if_online(st, USB_SSD_STATE_LINKING);
        }
        cfg->target_slot = new_slot;
        (void)cfg_save(cfg);
        st->target_slot = new_slot;
        st->target_rm_index = usb_ssd_slot_to_rm_index(new_slot);

        if (was_online && probe_sda_info(st)) {
            __atomic_and_fetch(&st->flags, (uint8_t)~USB_SSD_FLAG_HW_DISCONNECTED, __ATOMIC_RELEASE);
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
        mark_hw_disconnect_if_gone(st);
        unmount_media_if_online(st, USB_SSD_STATE_EJECTING);
        teardown_xhci_ex(3000u, 300u, /*restore_pm_auto=*/1);
        (void)buspwr_set_role(BUSPWR_ROLE_SINK);
        g_boot_rearm_ms = 0;
        g_auto_retrain_done = 0;
        clear_dev_info(st);
        __atomic_and_fetch(&st->flags, (uint8_t)~USB_SSD_FLAG_HW_DISCONNECTED, __ATOMIC_RELEASE);
        st->usb_state = USB_SSD_STATE_EJECTED;
        st->last_errno = 0;
        publish_state(st);
        log_msg("Safely ejected: xHCI stopped, DWC3 PM=auto, VBUS cut (enabled=%u preserved)", (unsigned)st->enabled);
        return 0;
    }

    case USB_SSD_CMD_RECONNECT: {
        if (!st->enabled) return -EINVAL;
        __atomic_and_fetch(&st->flags, (uint8_t)~USB_SSD_FLAG_HW_DISCONNECTED, __ATOMIC_RELEASE);
        (void)dwc3_set_power_control("on");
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
        log_msg("Reconnect requested: DWC3 PM=on & Beets re-armed to DRP/Host");
        return 0;
    }

    case USB_SSD_CMD_SUSPEND: {
        /* Quiesce SSD, xHCI, DWC3 & Beets to 100% stock Sink/Device mode BEFORE Sony's
         * Warm Suspend-to-RAM (warm.mode=2) so dwc3-cxd suspends/resumes cleanly without
         * crashing into a cold-boot fallback. Preserves st->enabled & /setting/usb_ssd.bin! */
        if (!st->enabled) return 0;
        mark_hw_disconnect_if_gone(st);
        if (st->media_online) {
            st->usb_state = USB_SSD_STATE_EJECTING;
            st->media_online = 0u;
            __atomic_add_fetch(&st->media_gen, 1u, __ATOMIC_RELEASE);
            publish_state(st);
            wait_handles_closed(st, g_mock_root ? 150u : 500u);
            if (!g_mock_root && !(st->flags & USB_SSD_FLAG_HW_DISCONNECTED)) sync();
        }
        teardown_xhci_ex(1000u, 300u, /*restore_pm_auto=*/1);
        (void)buspwr_set_role(BUSPWR_ROLE_SINK);
        clear_dev_info(st);
        __atomic_and_fetch(&st->flags, (uint8_t)~USB_SSD_FLAG_HW_DISCONNECTED, __ATOMIC_RELEASE);
        g_boot_rearm_ms = 0;
        g_auto_retrain_done = 0;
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

/* Guard Settle re-arm so it NEVER interrupts an already-attached CC/VBUS/host link! */
static int maybe_settle_rearm(usb_ssd_state_t *st)
{
    g_boot_rearm_ms = 0;

    if (!st || !st->enabled || st->usb_state != USB_SSD_STATE_WAITING) {
        log_msg("Settle re-arm skipped: daemon not in WAITING (enabled=%u state=%u)",
                st ? (unsigned)st->enabled : 0u, st ? (unsigned)st->usb_state : 0u);
        return 0;
    }

    fusb_info_t fi;
    if (read_fusb(&fi) < 0) {
        log_msg("Settle re-arm skipped: /proc/udm/fusb unreadable");
        return 0;
    }

    int xhci_up = xhci_plat_present();
    int sda_up = sda_present();
    if (fi.vbus_port1 != 0 || fi.drd_host != 0 || xhci_up || sda_up) {
        log_msg("Settle re-arm skipped: USB attach/host active (vbus=%d drd=%d xhci=%d sda=%d)",
                fi.vbus_port1, fi.drd_host, xhci_up, sda_up);
        return 0;
    }

    uint8_t cc = beets_query_cc_lane();
    if (cc == 1u || cc == 2u) {
        log_msg("Settle re-arm skipped: Beets CC%u already attached (vbus=%d drd=%d)",
                (unsigned)cc, fi.vbus_port1, fi.drd_host);
        return 0;
    }

    /* Re-check VBUS/DRD after Beets query in case attachment occurred mid-query */
    if (read_fusb(&fi) == 0 && (fi.vbus_port1 != 0 || fi.drd_host != 0)) {
        log_msg("Settle re-arm skipped: VBUS/DRD became active during CC check (vbus=%d drd=%d)",
                fi.vbus_port1, fi.drd_host);
        return 0;
    }

    log_msg("Settle re-arm: ensuring Beets DRP/Host after AP USB init");
    (void)buspwr_set_role(BUSPWR_ROLE_DRP_HOST);
    return 1;
}

static void daemon_poll_once(usb_ssd_state_t *st, uint64_t now)
{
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
            uint64_t vbus_t0 = mono_ms();
            g_boot_rearm_ms = 0;
            uint8_t cc = beets_query_cc_lane();
            if (cc == 1u || cc == 2u) {
                (void)bringup_host_for_cc(st, cc, vbus_t0);
            }
        } else {
            if (fi.valid && fi.vbus_port1 == 0) {
                g_auto_retrain_done = 0;
            }
            if (g_boot_rearm_ms && now >= g_boot_rearm_ms) {
                (void)maybe_settle_rearm(st);
            }
        }
    } else if (st->enabled && st->usb_state == USB_SSD_STATE_READY) {
        fusb_info_t fi;
        int vbus_ok = (read_fusb(&fi) == 0 && fi.vbus_port1 == 1);
        int sda_ok = sda_present();
        if (!vbus_ok || !sda_ok) {
            log_msg("Unexpected disconnect detected (vbus_ok=%d sda_ok=%d) -> marking HW disconnect & detaching cleanly",
                    vbus_ok, sda_ok);
            /* Signal hardware disconnect BEFORE media_online=0 so media_common_hook skips
             * blocking fsync_plt(fd) on the dead SCSI handle! */
            __atomic_or_fetch(&st->flags, USB_SSD_FLAG_HW_DISCONNECTED, __ATOMIC_RELEASE);
            st->last_errno = ENODEV;
            st->cc_lane = 0u;
            /* Wait for BOTH /sys/block/sda to disappear AND active_open_count == 0 (up to 4s) */
            unmount_media_if_online_ex(st, USB_SSD_STATE_EJECTING, /*wait_sda_gone=*/1);
            /* Tear down drd=0, poll xhci-hcd* until gone (up to 3s), then orientation=0;
             * KEEP power/control="on" while enabled==1 to prevent DWC3 runtime-suspend oops! */
            teardown_xhci_ex(3000u, 0u, /*restore_pm_auto=*/0);
            fusb_info_t fi_post;
            if ((fi.valid && fi.vbus_port1 == 0) ||
                (read_fusb(&fi_post) == 0 && fi_post.vbus_port1 == 0)) {
                g_auto_retrain_done = 0;
            }
            clear_dev_info(st);
            st->usb_state = USB_SSD_STATE_WAITING;
            publish_state(st);
        }
    } else if (st->enabled && st->usb_state == USB_SSD_STATE_ERROR) {
        /* If user unplugged after error, return to WAITING so replug retries automatically */
        fusb_info_t fi;
        if (read_fusb(&fi) == 0 && fi.vbus_port1 == 0) {
            g_auto_retrain_done = 0;
            clear_dev_info(st);
            __atomic_and_fetch(&st->flags, (uint8_t)~USB_SSD_FLAG_HW_DISCONNECTED, __ATOMIC_RELEASE);
            st->last_errno = 0;
            st->usb_state = USB_SSD_STATE_WAITING;
            publish_state(st);
            log_msg("Unplug after error -> returned to WAITING");
        }
    }
}

/* ---------- v6.71 Event-Driven Main Loop (cross-process futex on st->cmd_seq) ---------- */

static uint64_t daemon_poll_interval_ms(const usb_ssd_state_t *st)
{
    if (st->enabled && st->usb_state == USB_SSD_STATE_WAITING) {
        return g_mock_root ? 20ULL : (uint64_t)USB_SSD_WAITING_POLL_MS;
    }
    return g_mock_root ? 50ULL : (uint64_t)USB_SSD_HEALTH_POLL_MS;
}

/* Legacy fixed loop tick (pre-v6.71), still used for --mock-root runs and as the ENOSYS fallback */
static uint32_t daemon_legacy_loop_sleep_us(const usb_ssd_state_t *st)
{
    if (st->enabled && st->usb_state == USB_SSD_STATE_WAITING) {
        return g_mock_root ? 10000u : 20000u;
    }
    return g_mock_root ? 20000u : 50000u;
}

/* Wake the daemon blocked in daemon_wait_for_cmd() (call AFTER the release-store of cmd_seq) */
static void daemon_futex_wake(usb_ssd_state_t *st)
{
    (void)syscall(SYS_futex, (void *)&st->cmd_seq, USB_SSD_FUTEX_WAKE, USB_SSD_FUTEX_WAKE_ALL,
                  (void *)0, (void *)0, 0L);
}

/* Post a mailbox command (CLI client) and wake the daemon; returns the new cmd_seq */
static uint32_t daemon_post_cmd(usb_ssd_state_t *st, uint32_t op, uint32_t arg)
{
    uint32_t next_seq = __atomic_load_n(&st->cmd_seq, __ATOMIC_ACQUIRE) + 1u;
    if (next_seq == 0u) next_seq = 1u;
    st->cmd_op = op;
    st->cmd_arg = arg;
    __atomic_store_n(&st->cmd_seq, next_seq, __ATOMIC_RELEASE);
    daemon_futex_wake(st);
    return next_seq;
}

/* Block until cmd_seq != seen_seq (FUTEX_WAKE from AP/CLI), timeout_ms elapses, or a signal arrives.
 * The kernel re-checks *cmd_seq == seen_seq atomically, so a command posted after the caller sampled
 * seen_seq returns -EAGAIN immediately (no lost wakeup). */
static void daemon_wait_for_cmd(usb_ssd_state_t *st, uint32_t seen_seq, uint32_t timeout_ms)
{
    if (g_mock_root || g_futex_unsupported) {
        usleep(daemon_legacy_loop_sleep_us(st));
        return;
    }
    if (timeout_ms == 0u) {
        return;
    }
    struct timespec ts;
    ts.tv_sec = (time_t)(timeout_ms / 1000u);
    ts.tv_nsec = (long)(timeout_ms % 1000u) * 1000000L;
    long rc = syscall(SYS_futex, (void *)&st->cmd_seq, USB_SSD_FUTEX_WAIT, (long)seen_seq,
                      (void *)&ts, (void *)0, 0L);
    if (rc != 0) {
        int e = errno;
        if (e != EAGAIN && e != ETIMEDOUT && e != EINTR) {
            /* Kernel without futex on this mapping (should never happen on 4.9 shmem): fall back to
             * the exact pre-v6.71 polling cadence forever. */
            g_futex_unsupported = 1;
            log_msg("WARN: FUTEX_WAIT unsupported (errno=%d) -> legacy %u us mailbox polling",
                    e, daemon_legacy_loop_sleep_us(st));
            usleep(daemon_legacy_loop_sleep_us(st));
        }
    }
}

/* One iteration of the daemon main loop: mailbox -> hardware poll (if due) -> event wait */
static void daemon_loop_iter(usb_ssd_state_t *st, usb_ssd_cfg_t *cfg, uint64_t *next_poll_ms)
{
    /* 1. Process pending UI / CLI mailbox commands */
    uint32_t cseq = __atomic_load_n(&st->cmd_seq, __ATOMIC_ACQUIRE);
    if (cseq != st->cmd_ack_seq) {
        uint32_t op = st->cmd_op;
        uint32_t arg = st->cmd_arg;
        int res = handle_command(st, cfg, op, arg);
        st->cmd_result = res;
        __atomic_store_n(&st->cmd_ack_seq, cseq, __ATOMIC_RELEASE);
        publish_state(st);
        *next_poll_ms = 0; /* Poll VBUS immediately after ENABLE/RESUME/RECONNECT */
    }

    /* 2. Periodic hotplug & health poll (40 ms in WAITING for < 250 ms VBUS->drd=1 bringup).
     *    OFF has nothing to poll (daemon_poll_once() only refreshed heartbeat_sec there). */
    if (!st->enabled) {
        st->heartbeat_sec = mono_sec();
    } else {
        uint64_t now = mono_ms();
        if (now >= *next_poll_ms) {
            *next_poll_ms = now + daemon_poll_interval_ms(st);
            daemon_poll_once(st, now);
        }
    }

    if (g_stop) {
        return;
    }

    /* 3. Sleep until the next poll is due or a new command is posted (whichever comes first) */
    uint32_t seen = __atomic_load_n(&st->cmd_seq, __ATOMIC_ACQUIRE);
    if (seen != __atomic_load_n(&st->cmd_ack_seq, __ATOMIC_ACQUIRE)) {
        return; /* command arrived during the poll: handle it right away */
    }
    uint32_t wait_ms;
    if (!st->enabled) {
        wait_ms = USB_SSD_OFF_SAFETY_WAIT_MS;
    } else {
        uint64_t now = mono_ms();
        if (now >= *next_poll_ms) {
            if (!g_mock_root) return; /* poll overdue (long bringup): re-poll immediately */
            wait_ms = 0u;
        } else {
            wait_ms = (uint32_t)(*next_poll_ms - now);
        }
    }
    daemon_wait_for_cmd(st, seen, wait_ms);
}

static int run_daemon(void)
{
    install_signal_handlers();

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
    st->flags = 0u;
    clear_dev_info(st);

    g_boot_rearm_ms = 0;
    g_suspend_start_mono_ms = 0;
    g_suspend_boot_delta_ms = 0;
    g_auto_retrain_done = 0;
    if (cfg.enabled) {
        log_msg("Boot restore: enabled=1, target=SLOT_%u (rm%u)",
                (unsigned)(cfg.target_slot + 1u), (unsigned)(st->target_rm_index + 1u));
        (void)dwc3_set_power_control("on");
        (void)buspwr_set_role(BUSPWR_ROLE_DRP_HOST);
        st->usb_state = USB_SSD_STATE_WAITING;
        if (!g_mock_root) g_boot_rearm_ms = mono_ms() + 5000ULL;
    } else {
        st->usb_state = USB_SSD_STATE_OFF;
    }
    publish_state(st);

    uint64_t next_poll_ms = 0;
    while (!g_stop) {
        daemon_loop_iter(st, &cfg, &next_poll_ms);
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
    printf("active_open_count=%u recording_busy=%u last_errno=%d flags=0x%02x\n",
           st->active_open_count, st->recording_busy, st->last_errno, (unsigned)st->flags);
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
    uint32_t next_seq = daemon_post_cmd(st, op, arg);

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

#ifndef USB_SSD_NO_MAIN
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
            i++; /* accepted for CLI compatibility */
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
#endif /* USB_SSD_NO_MAIN */
