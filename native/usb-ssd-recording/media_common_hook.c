/* Milestone 1B: libInfraMediaCommon.so dual-slot USB-C SSD proxy hooks.
 *
 * Compiled freestanding PIC (-fpie -mgeneral-regs-only -mno-outline-atomics) and
 * injected into an appended RX/RW PT_LOAD pair of A7M4 6.02 libInfraMediaCommon.so.
 *
 * Hooks:
 *   - mcmn_drv_rm_mount  (0x3be50)
 *   - mcmn_drv_rm_open   (0x3ba78)
 *   - mcmn_drv_rm_reject (0x3bd10)
 *
 * When /tmp_wbshd/usb_ssd_state.bin indicates enabled=1 & media_online=1 for a
 * slot's rm_index (Slot 1 -> rm_index 2 "/nondev/rm3"; Slot 2 -> rm_index 1
 * "/nondev/rm2"), opens /dev/sda with O_RDWR|O_DIRECT|O_CLOEXEC, initializes
 * Linux kernel AIO via mcmn_drv_default_setup_async, and populates verified
 * CFexpress Type A VPG (Slot 1, 0x8701) or SDXC UHS-II V90 (Slot 2, 0x8202)
 * mcmn_drv_info descriptors. The non-owned slot passes straight through to stock
 * code concurrently.
 */
#include <stdint.h>
#include "usb_ssd_proto.h"

/* Linux AArch64 syscall numbers */
#define SYS_openat 56L
#define SYS_close  57L
#define SYS_munmap 215L
#define SYS_mmap   222L

#define AT_FDCWD_VAL   (-100L)
#define O_RDWR_VAL     0x00002
#define O_DIRECT_VAL   0x10000
#define O_CLOEXEC_VAL  0x80000
#define PROT_READ_VAL  1L
#define PROT_WRITE_VAL 2L
#define MAP_SHARED_VAL 1L

/* Sony libInfraMediaCommon error codes (verified in disassembly) */
#define MCMN_OK                0x00000000u
#define MCMN_ERR_INVALID_PARAM 0x80000001u
#define MCMN_ERR_UNSUPPORTED   0x80000002u
#define MCMN_ERR_IO            0x80000004u
#define MCMN_ERR_FLUSH         0x80000005u
#define MCMN_ERR_BUSY          0x80000006u
#define MCMN_ERR_MEDIA_REMOVED 0x80010002u

/* Stock libInfraMediaCommon.so symbols resolved via linker script (PC-relative) */
extern uint32_t mcmn_drv_rm_getrmindex(const char *name);
extern uint32_t mcmn_drv_default_setup_async(void *devctrl);
extern void     mcmn_drv_default_cleanup_async(void *devctrl);
extern uint32_t mcmn_drv_default_getsizero(void *devctrl, uint64_t *sec_sz,
                                           uint64_t *sec_cnt, uint32_t *is_ro);
extern void     mcmn_drv_default_updateinfo_supportasync(void *devctrl);
extern uint32_t mcmn_drv_default_release(void *devctrl);
extern void     mcmn_drv_default_updatestatus(void *devctrl, uint32_t a1);
extern int      open64_plt(const char *path, int flags, int mode);
extern int      close_plt(int fd);
extern int      fsync_plt(int fd);

/* Stock entry trampolines defined in inline asm at bottom of file */
extern uint32_t orig_rm_mount(void *rootdevctrl, uint32_t flag);
extern uint32_t orig_rm_open(void *devctrl);
extern uint32_t orig_rm_reject(const char *dev_name, uint8_t flag);

/* Zero-initialized .bss state in our appended RW segment */
static volatile usb_ssd_state_t *g_state;
static uint8_t  g_usb_mounted[3];
static uint32_t g_usb_open_cnt[3];
static char     g_dev_path[3][32];

/* Raw AArch64 Linux syscall helpers */
static inline long raw_syscall4(long nr, long a0, long a1, long a2, long a3)
{
    register long x8 __asm__("x8") = nr;
    register long x0 __asm__("x0") = a0;
    register long x1 __asm__("x1") = a1;
    register long x2 __asm__("x2") = a2;
    register long x3 __asm__("x3") = a3;
    __asm__ volatile("svc #0"
                     : "+r"(x0)
                     : "r"(x8), "r"(x1), "r"(x2), "r"(x3)
                     : "memory", "cc");
    return x0;
}

static inline long raw_syscall6(long nr, long a0, long a1, long a2,
                                long a3, long a4, long a5)
{
    register long x8 __asm__("x8") = nr;
    register long x0 __asm__("x0") = a0;
    register long x1 __asm__("x1") = a1;
    register long x2 __asm__("x2") = a2;
    register long x3 __asm__("x3") = a3;
    register long x4 __asm__("x4") = a4;
    register long x5 __asm__("x5") = a5;
    __asm__ volatile("svc #0"
                     : "+r"(x0)
                     : "r"(x8), "r"(x1), "r"(x2), "r"(x3), "r"(x4), "r"(x5)
                     : "memory", "cc");
    return x0;
}

static void zero_mem(void *dst, uint32_t len)
{
    volatile uint8_t *p = (volatile uint8_t *)dst;
    for (uint32_t i = 0; i < len; i++) {
        p[i] = 0u;
    }
}

static void copy_dev_path(char dst[32], const volatile char *src)
{
    uint32_t i = 0;
    if (src && src[0] == '/') {
        for (; i < 31u; i++) {
            char c = src[i];
            dst[i] = c;
            if (c == '\0') return;
        }
        dst[31] = '\0';
        return;
    }
    static const char fallback[] = "/dev/sda";
    for (i = 0; i < sizeof(fallback); i++) {
        dst[i] = fallback[i];
    }
}

static volatile usb_ssd_state_t *usb_cmn_get_state(void)
{
    volatile usb_ssd_state_t *cur = __atomic_load_n(&g_state, __ATOMIC_ACQUIRE);
    if (cur) {
        if (cur->magic == USB_SSD_STATE_MAGIC && cur->version == USB_SSD_STATE_VERSION) {
            return cur;
        }
        return (volatile usb_ssd_state_t *)0;
    }

    long fd = raw_syscall4(SYS_openat, AT_FDCWD_VAL, (long)USB_SSD_STATE_PATH,
                           (long)(O_RDWR_VAL | O_CLOEXEC_VAL), 0L);
    if (fd < 0) {
        return (volatile usb_ssd_state_t *)0;
    }

    long addr = raw_syscall6(SYS_mmap, 0L, 4096L,
                             PROT_READ_VAL | PROT_WRITE_VAL,
                             MAP_SHARED_VAL, fd, 0L);
    (void)raw_syscall4(SYS_close, fd, 0L, 0L, 0L);
    if ((uintptr_t)addr > (uintptr_t)-4096L) {
        return (volatile usb_ssd_state_t *)0;
    }

    volatile usb_ssd_state_t *mapped = (volatile usb_ssd_state_t *)(uintptr_t)addr;
    volatile usb_ssd_state_t *expected = (volatile usb_ssd_state_t *)0;
    if (!__atomic_compare_exchange_n(&g_state, &expected, mapped, 0,
                                     __ATOMIC_RELEASE, __ATOMIC_ACQUIRE)) {
        (void)raw_syscall4(SYS_munmap, addr, 4096L, 0L, 0L);
        mapped = expected;
    }

    if (mapped && mapped->magic == USB_SSD_STATE_MAGIC &&
        mapped->version == USB_SSD_STATE_VERSION) {
        return mapped;
    }
    return (volatile usb_ssd_state_t *)0;
}

static void dec_u32_clamped(volatile uint32_t *ptr)
{
    uint32_t cur = __atomic_load_n(ptr, __ATOMIC_ACQUIRE);
    while (cur > 0u) {
        if (__atomic_compare_exchange_n(ptr, &cur, cur - 1u, 1,
                                        __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
            break;
        }
    }
}

/* Virtual vtable methods wired onto USB-SSD devctrl / rootdevctrl */

static uint32_t usb_cmn_unmount(void *rootdevctrl)
{
    if (rootdevctrl) {
        uint8_t *root = (uint8_t *)rootdevctrl;
        uint32_t rm_idx = *(uint32_t *)(root + 0x244);
        if (rm_idx <= 2u) {
            g_usb_mounted[rm_idx] = 0u;
        }
    }
    return MCMN_OK;
}

static uint32_t usb_cmn_setmediapower(void *rootdevctrl, uint32_t on)
{
    (void)rootdevctrl;
    (void)on;
    return MCMN_OK;
}

static uint32_t usb_cmn_checkmediaexist(void *rootdevctrl)
{
    if (!rootdevctrl) return MCMN_ERR_MEDIA_REMOVED;
    uint8_t *root = (uint8_t *)rootdevctrl;
    uint32_t rm_idx = *(uint32_t *)(root + 0x244);
    if (rm_idx > 2u) return MCMN_ERR_MEDIA_REMOVED;
    return usb_ssd_owns_rm(usb_cmn_get_state(), rm_idx) ? MCMN_OK : MCMN_ERR_MEDIA_REMOVED;
}

static uint32_t usb_cmn_flush(void *devctrl)
{
    uint8_t *dev = (uint8_t *)devctrl;
    int32_t fd = *(int32_t *)(dev + 0x98);
    if (fd >= 0) {
        if (fsync_plt(fd) < 0) {
            return MCMN_ERR_FLUSH;
        }
    }
    return MCMN_OK;
}

static void usb_cmn_updatestatus(void *devctrl, uint32_t a1)
{
    mcmn_drv_default_updatestatus(devctrl, a1);
    uint8_t *dev = (uint8_t *)devctrl;
    uint8_t *root = *(uint8_t **)(dev + 0x80);
    if (!root) return;
    uint32_t rm_idx = *(uint32_t *)(root + 0x244);
    if (rm_idx > 2u) return;

    volatile usb_ssd_state_t *st = usb_cmn_get_state();
    if (!usb_ssd_owns_rm(st, rm_idx)) {
        uint32_t flags = *(uint32_t *)(dev + 0xa4);
        flags = (flags & ~1u) | 2u; /* clear READY (bit 0), set REMOVED (bit 1) */
        *(uint32_t *)(dev + 0xa4) = flags;
    }
}

/* Virtual PG (VPG / VSC) hardware control callback wired at dev + 0x770.
 * Matches mcmn_drv_default_pg_ctl (0x24168..0x24a24) and nvme_vpgp4_pg_ctl_impl
 * (0x32548..0x32c48) contracts for cmd 0..10. Uses linear branches (no switch
 * table) to stay strictly PIC with zero .rela.rodata relocations. */
static uint32_t usb_cmn_pg_ctl_impl(void *devctrl, uint32_t cmd, void *arg)
{
    if (!devctrl || cmd > 10u) {
        return MCMN_ERR_INVALID_PARAM;
    }
    uint8_t *dev = (uint8_t *)devctrl;

    if (cmd == 8u) {
        /* GetPGState: arg is uint32_t *out_state (0=idle, 1=recording, 2=suspended) */
        if (!arg) return MCMN_ERR_INVALID_PARAM;
        *(uint32_t *)arg = (*(uint32_t *)(dev + 0x67c) != 0u) ? 1u : 0u;
        return MCMN_OK;
    }
    if (cmd == 9u) {
        /* DiscardRecording / post-format VPG reset */
        return MCMN_OK;
    }
    if (cmd == 2u) {
        /* AllocWriteRange: caller reads out_writeStreamIndex from arg + 0x10
         * and verifies it is < info.max_streams (*(uint32_t *)(dev + 0x168)). */
        if (!arg) return MCMN_ERR_INVALID_PARAM;
        uint32_t max_streams = *(uint32_t *)(dev + 0x168);
        if (max_streams > 8u) max_streams = 8u;
        for (uint32_t i = 0; i < max_streams; i++) {
            if (*(uint32_t *)(dev + 0x1b8 + i * 0x20u) == 0u) {
                *(uint32_t *)((uint8_t *)arg + 0x10) = i;
                return MCMN_OK;
            }
        }
        return MCMN_ERR_BUSY;
    }
    if (cmd == 6u) {
        /* Resume: arg = { u32 isResumed, u32 recStatus, stream[max_streams]*0x18 }.
         * Report clean idle state (isResumed=0, recStatus=0, empty streams). */
        if (!arg) return MCMN_ERR_INVALID_PARAM;
        uint32_t max_streams = *(uint32_t *)(dev + 0x168);
        if (max_streams > 8u) max_streams = 8u;
        *(uint32_t *)((uint8_t *)arg + 0) = 0u;
        *(uint32_t *)((uint8_t *)arg + 4) = 0u;
        zero_mem((uint8_t *)arg + 8, max_streams * 0x18u);
        return MCMN_OK;
    }
    if (cmd == 10u) {
        /* GetPGC: matches nvme_vpgp4_pg_ctl_impl (0x32c2c -> 0x80000002) */
        return MCMN_ERR_UNSUPPORTED;
    }
    /* cmd 0 (AllocDirEntRange), 1 (ReleaseDirEntryRange), 3 (ReleaseWriteRange),
     * 4 (StartRecording), 5 (StopRecording), 7 (Suspend) */
    return MCMN_OK;
}

static void usb_cmn_fill_media_id(uint8_t *dev, uint8_t *info,
                                  volatile usb_ssd_state_t *st,
                                  uint32_t rm_idx, uint64_t sec_cnt)
{
    /* Populate deterministic non-zero 64-byte Media ID in both info + 0x54
     * (copied into drive_info + 0xb0 by libInfraFsys.so) and dev + 0x680,
     * with dev + 0x6c0 = 0x40 matching mcmn_drv_nvme_open (0x3531c..0x35368). */
    uint8_t *id = info + 0x54;
    zero_mem(id, 0x40u);

    id[0] = 'U'; id[1] = 'S'; id[2] = 'B'; id[3] = 'S';
    id[4] = 'S'; id[5] = 'D'; id[6] = '0'; id[7] = '1';

    uint16_t vid = st ? st->usb_vid : 0u;
    uint16_t pid = st ? st->usb_pid : 0u;
    id[8]  = (uint8_t)(vid & 0xffu);
    id[9]  = (uint8_t)((vid >> 8) & 0xffu);
    id[10] = (uint8_t)(pid & 0xffu);
    id[11] = (uint8_t)((pid >> 8) & 0xffu);

    id[12] = (uint8_t)(rm_idx & 0xffu);
    id[13] = (uint8_t)((rm_idx >> 8) & 0xffu);
    id[14] = (uint8_t)((rm_idx >> 16) & 0xffu);
    id[15] = (uint8_t)((rm_idx >> 24) & 0xffu);

    for (uint32_t i = 0; i < 8u; i++) {
        id[16u + i] = (uint8_t)((sec_cnt >> (i * 8u)) & 0xffu);
    }
    if (st) {
        for (uint32_t i = 0; i < 16u; i++) {
            uint8_t c = (uint8_t)st->vendor[i];
            id[24u + i] = c;
            if (c == 0u) break;
        }
        for (uint32_t i = 0; i < 24u; i++) {
            uint8_t c = (uint8_t)st->model[i];
            id[40u + i] = c;
            if (c == 0u) break;
        }
    }

    uint8_t *dev_id = dev + 0x680;
    for (uint32_t i = 0; i < 0x40u; i++) {
        dev_id[i] = id[i];
    }
    *(uint32_t *)(dev + 0x6c0) = 0x40u;
}

static uint32_t usb_cmn_setpgtype_impl(void *devctrl, uint32_t pg_type)
{
    uint8_t *dev = (uint8_t *)devctrl;
    uint8_t *info = dev + 0xa0;
    uint64_t sec_sz = *(uint64_t *)(info + 0x10);
    if (sec_sz == 0u) sec_sz = 512u;

    /* Clear PG runtime fields info+0x98..+0xcf, PG slot tables, and callback */
    zero_mem(info + 0x98, 0x38u);
    zero_mem(dev + 0x1b8, 0x100u); /* writeRangeInfo[0..7] */
    zero_mem(dev + 0x5b8, 0xc0u);  /* dirEntrySlot[0..7] */
    *(uint32_t *)(dev + 0x678) = 8u; /* sentinel: no active dirEntrySlot (matches 0x22618) */
    *(uint32_t *)(dev + 0x67c) = 0u; /* idle (not recording) */
    *(void **)(dev + 0x770) = (void *)0;

    if (pg_type == 0u) {
        *(uint32_t *)(info + 0xd0) = 3u;
        return MCMN_OK;
    }

    if (pg_type == 3u || pg_type == 4u) {
        /* CFexpress Type A VPG (matching mcmn_drv_nvme_vpgp4_setpgtype_impl @ 0x33124):
         *   info+0xb0 / +0xc0 = 0x40000 sectors (128 MiB, valid in [0x40000..0x100000])
         *   info+0xb8         = 0 (disable lower-LBA rejection in 0x242bc so exFAT
         *                       data LBAs starting at 131072 are accepted) */
        *(uint32_t *)(info + 0x98) = pg_type;
        *(uint64_t *)(info + 0xa0) = 0x200000ULL / sec_sz;  /* 2 MiB RU */
        *(uint64_t *)(info + 0xa8) = 0x2000000ULL / sec_sz; /* 32 MiB AU */
        *(uint64_t *)(info + 0xb0) = 0x40000ULL;            /* 128 MiB in sectors */
        *(uint64_t *)(info + 0xb8) = 0ULL;                  /* no min-LBA floor */
        *(uint64_t *)(info + 0xc0) = 0x40000ULL;            /* 128 MiB in sectors */
        *(uint32_t *)(info + 0xc8) = 4u;                    /* max write streams */
        *(uint32_t *)(info + 0xcc) = 8u;                    /* max dir entry slots */
        *(uint32_t *)(info + 0xd0) = 0x640u;                /* 1600 Mbps = VPG200 (200 MB/s) */
        *(void **)(dev + 0x770) = (void *)&usb_cmn_pg_ctl_impl;
        return MCMN_OK;
    }

    if (pg_type == 1u || pg_type == 2u) {
        /* SDXC UHS-II U3 / VSC V90 (matching mmc setpgtype_impl @ 0x2b1a8..0x2b224) */
        uint64_t ru_sec = 0x80000ULL / sec_sz;  /* 512 KiB */
        uint64_t au_sec = 0x400000ULL / sec_sz; /* 4 MiB */
        *(uint32_t *)(info + 0x98) = pg_type;
        *(uint64_t *)(info + 0xa0) = au_sec;
        *(uint64_t *)(info + 0xa8) = ru_sec;
        *(uint64_t *)(info + 0xb0) = ru_sec;
        *(uint64_t *)(info + 0xb8) = 0ULL;
        *(uint64_t *)(info + 0xc0) = (pg_type == 2u) ? (ru_sec * 8ULL) : 0ULL;
        *(uint32_t *)(info + 0xc8) = (pg_type == 2u) ? 1u : 0u;
        *(uint32_t *)(info + 0xcc) = (pg_type == 2u) ? 8u : 1u;
        *(uint32_t *)(info + 0xd0) = (pg_type == 2u) ? 0x2d0u : 0xf0u; /* V90 (720 Mbps) / U3 */
        *(void **)(dev + 0x770) = (void *)&usb_cmn_pg_ctl_impl;
        return MCMN_OK;
    }

    return MCMN_OK;
}

static uint32_t usb_cmn_release(void *devctrl)
{
    uint8_t *dev = (uint8_t *)devctrl;
    uint8_t *root = *(uint8_t **)(dev + 0x80);
    uint32_t rm_idx = root ? *(uint32_t *)(root + 0x244) : 3u;

    int32_t fd = *(int32_t *)(dev + 0x98);
    if (fd >= 0) {
        (void)fsync_plt(fd);
    }
    if (*(void **)(dev + 0x6c8) != (void *)0) {
        mcmn_drv_default_cleanup_async(devctrl);
    }

    uint32_t rc = mcmn_drv_default_release(devctrl);

    if (rm_idx <= 2u) {
        dec_u32_clamped(&g_usb_open_cnt[rm_idx]);
    }
    volatile usb_ssd_state_t *st = usb_cmn_get_state();
    if (st) {
        dec_u32_clamped(&st->active_open_count);
    }
    return rc;
}

/* Hooked entry points */

__attribute__((visibility("default")))
uint32_t usb_cmn_rm_mount_hook(void *rootdevctrl, uint32_t flag)
{
    if (rootdevctrl) {
        uint8_t *root = (uint8_t *)rootdevctrl;
        uint8_t *rdevinfo = *(uint8_t **)(root + 0x68);
        if (rdevinfo) {
            const char *dev_name = *(const char **)(rdevinfo + 0x08);
            if (dev_name) {
                uint32_t rm_idx = mcmn_drv_rm_getrmindex(dev_name);
                volatile usb_ssd_state_t *st = usb_cmn_get_state();
                if (rm_idx <= 2u && usb_ssd_owns_rm(st, rm_idx)) {
                    *(uint32_t *)(root + 0x244) = rm_idx;
                    copy_dev_path(g_dev_path[rm_idx], st->dev_path);
                    *(const char **)(root + 0x78) = g_dev_path[rm_idx];
                    *(void **)(root + 0x248) = (void *)&usb_cmn_unmount;
                    *(void **)(root + 0x270) = (void *)&usb_cmn_setmediapower;
                    *(void **)(root + 0x278) = (void *)&usb_cmn_checkmediaexist;
                    g_usb_mounted[rm_idx] = 1u;
                    return MCMN_OK;
                }
            }
        }
    }
    return orig_rm_mount(rootdevctrl, flag);
}

__attribute__((visibility("default")))
uint32_t usb_cmn_rm_open_hook(void *devctrl)
{
    if (!devctrl) {
        return orig_rm_open(devctrl);
    }
    uint8_t *dev = (uint8_t *)devctrl;
    uint8_t *root = *(uint8_t **)(dev + 0x80);
    if (!root) {
        return orig_rm_open(devctrl);
    }
    uint32_t rm_idx = *(uint32_t *)(root + 0x244);
    if (rm_idx > 2u) {
        return orig_rm_open(devctrl);
    }

    volatile usb_ssd_state_t *st = usb_cmn_get_state();
    int owned = usb_ssd_owns_rm(st, rm_idx);
    if (!g_usb_mounted[rm_idx] && !owned) {
        return orig_rm_open(devctrl);
    }
    if (!owned) {
        g_usb_mounted[rm_idx] = 0u;
        return MCMN_ERR_MEDIA_REMOVED;
    }

    const char *path = *(const char **)(root + 0x78);
    if (!path || path[0] != '/') {
        copy_dev_path(g_dev_path[rm_idx], st->dev_path);
        path = g_dev_path[rm_idx];
        *(const char **)(root + 0x78) = path;
    }
    *(const char **)(dev + 0x70) = path;

    int fd = open64_plt(path, O_RDWR_VAL | O_DIRECT_VAL | O_CLOEXEC_VAL, 0);
    if (fd < 0) {
        return MCMN_ERR_IO;
    }
    *(int32_t *)(dev + 0x98) = fd;

    if (mcmn_drv_default_setup_async(devctrl) != 0u) {
        *(void **)(dev + 0x6c8) = (void *)0;
    }

    uint8_t *info = dev + 0xa0;
    zero_mem(info, 0xe8u);

    uint64_t sec_sz = 0u;
    uint64_t sec_cnt = 0u;
    uint32_t is_ro = 0u;
    uint32_t sz_rc = mcmn_drv_default_getsizero(devctrl, &sec_sz, &sec_cnt, &is_ro);
    if (sz_rc != 0u || sec_sz == 0u || sec_cnt == 0u) {
        if (*(void **)(dev + 0x6c8) != (void *)0) {
            mcmn_drv_default_cleanup_async(devctrl);
        }
        (void)close_plt(fd);
        *(int32_t *)(dev + 0x98) = -1;
        return sz_rc ? sz_rc : MCMN_ERR_IO;
    }

    *(uint32_t *)(info + 0x00) = 0x60u;
    *(uint32_t *)(info + 0x04) = is_ro ? 0x10001u : 1u;
    *(uint64_t *)(info + 0x10) = sec_sz;
    *(uint64_t *)(info + 0x18) = sec_cnt;
    *(uint64_t *)(info + 0x20) = 0ULL;
    *(uint64_t *)(info + 0x28) = ((rm_idx == USB_SSD_RM_INDEX_SLOT1)
                                      ? 0x2000000ULL : 0x400000ULL) / sec_sz;
    *(uint64_t *)(info + 0x30) = 1ULL;
    *(uint64_t *)(info + 0x38) = 0ULL;
    *(uint32_t *)(info + 0x40) = 0x400u;
    *(uint32_t *)(info + 0x44) = 0xffu;
    *(uint32_t *)(info + 0x48) = 0x3fu;

    if (rm_idx == USB_SSD_RM_INDEX_SLOT1) {
        /* Slot 1 (/nondev/rm3): CFexpress Type A (devType 0xa) + VPG */
        *(uint32_t *)(info + 0x4c) = 0x8701u;
        *(uint32_t *)(info + 0x50) = 0xf0u;
        *(uint32_t *)(info + 0x94) = 0x09u;
    } else {
        /* Slot 2 (/nondev/rm2): SDXC UHS-II V90 (devType 0x3) */
        *(uint32_t *)(info + 0x4c) = 0x8202u;
        *(uint32_t *)(info + 0x50) = 0xf0u;
        *(uint32_t *)(info + 0x94) = 0x07u;
    }
    *(uint32_t *)(info + 0xd0) = 3u;
    *(uint32_t *)(info + 0xe4) = 3u;

    usb_cmn_fill_media_id(dev, info, st, rm_idx, sec_cnt);
    mcmn_drv_default_updateinfo_supportasync(devctrl);

    *(uint32_t *)(dev + 0x6c4) = 0x400000u; /* 4 MiB max single I/O (Stage 0 peak 568.85 MiB/s) */
    *(void **)(dev + 0x6d8) = (void *)&usb_cmn_release;
    *(void **)(dev + 0x6e8) = (void *)&usb_cmn_updatestatus;
    *(void **)(dev + 0x718) = (void *)&usb_cmn_flush;
    *(void **)(dev + 0x770) = (void *)0;
    *(void **)(dev + 0x7f0) = (void *)&usb_cmn_setpgtype_impl;
    *(uint32_t *)(dev + 0x678) = 8u;
    *(uint32_t *)(dev + 0x67c) = 0u;

    if (rm_idx == USB_SSD_RM_INDEX_SLOT1) {
        /* Match mcmn_drv_nvme_open @ 0x374a8: enable VPG immediately on CFexpress
         * (sets dev + 0x770 = usb_cmn_pg_ctl_impl). */
        (void)usb_cmn_setpgtype_impl(devctrl, 3u);
    }

    g_usb_mounted[rm_idx] = 1u;
    __atomic_add_fetch(&g_usb_open_cnt[rm_idx], 1u, __ATOMIC_ACQ_REL);
    __atomic_add_fetch(&st->active_open_count, 1u, __ATOMIC_ACQ_REL);
    return MCMN_OK;
}

__attribute__((visibility("default")))
uint32_t usb_cmn_rm_reject_hook(const char *dev_name, uint8_t flag)
{
    if (dev_name) {
        uint32_t rm_idx = mcmn_drv_rm_getrmindex(dev_name);
        if (rm_idx <= 2u) {
            /* ONLY intercept reject when USB SSD was actually mounted/open on this slot!
             * If a physical CFexpress/SD card is being rejected so USB SSD can take over
             * (g_usb_mounted==0 && g_usb_open_cnt==0), we MUST forward to orig_rm_reject
             * so Sony cleanly unmounts/releases the physical card first. */
            if (g_usb_mounted[rm_idx] ||
                __atomic_load_n(&g_usb_open_cnt[rm_idx], __ATOMIC_ACQUIRE) > 0u) {
                g_usb_mounted[rm_idx] = 0u;
                return MCMN_OK;
            }
        }
    }
    return orig_rm_reject(dev_name, flag);
}

/* Stock entry trampolines (exact 1st stock instruction + branch to stock+4) */
__asm__(
    ".section .text.trampolines, \"ax\", @progbits\n"
    ".align 2\n"
    ".globl orig_rm_mount\n"
    "orig_rm_mount:\n"
    "  stp x29, x30, [sp, #-0x60]!\n"
    "  b stock_rm_mount_cont\n"
    ".globl orig_rm_open\n"
    "orig_rm_open:\n"
    "  ldr x1, [x0, #0x80]\n"
    "  b stock_rm_open_cont\n"
    ".globl orig_rm_reject\n"
    "orig_rm_reject:\n"
    "  stp x29, x30, [sp, #-0x50]!\n"
    "  b stock_rm_reject_cont\n"
);
