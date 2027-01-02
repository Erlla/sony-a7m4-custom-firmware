/* Milestone 1B / v6.63: libInfraMediaCommon.so dual-slot USB-C SSD proxy hooks
 * with Pinned-wring Zero-Copy Cross-File Sliding-Window O_DIRECT Linux AIO
 * (1 MiB UASP-aligned chunking, QD <= 28 continuous across DNG files, +0 B RAM,
 * 0 memcpy_plt, exact LBA-overlap coherency for concurrent metadata I/O).
 *
 * Compiled freestanding PIC (-fpie -mgeneral-regs-only -mno-outline-atomics) and
 * injected into an appended RX/RW PT_LOAD pair of A7M4 6.02 libInfraMediaCommon.so.
 *
 * Fixed-offset .text.upin_abi dispatch table at VA 0x80200 (24 B, pure ARMv8.0):
 *   +0x00 (0x80200): b usb_cmn_dng_pin_ctl   (u32 rm_idx, const void *base, uint64_t size)
 *   +0x04 (0x80204): b usb_cmn_dng_wait_buf  (u32 rm_idx, const void *ptr,  uint64_t len)
 *   +0x08 (0x80208): b usb_cmn_dng_poll_buf  (u32 rm_idx, const void *ptr,  uint64_t len)
 *   +0x0c (0x8020c): movz w0, #0x5055        (0x528a0aa0)
 *   +0x10 (0x80210): movk w0, #0x4e49, lsl16 (0x72a9c920) -> 0x4E495055 ("UPIN")
 *   +0x14 (0x80214): ret                     (0xd65f03c0)
 *
 * Hooks:
 *   - mcmn_drv_rm_mount                   (0x3be50)
 *   - mcmn_drv_rm_open                    (0x3ba78)
 *   - mcmn_drv_rm_reject                  (0x3bd10)
 *   - mcmn_drv_default_updatepginfo_write (0x239c0)
 *
 * Per-devctrl vtable hooks installed on owned USB-SSD slots:
 *   - dev + 0x6c4 : 16 MiB max_io_bytes (0x1000000, unsplit 12 MiB DNG & 16 MiB writes)
 *   - dev + 0x6d8 : usb_cmn_release       (drain pinned + clear pin + fsync + cleanup_async + release + io_destroy)
 *   - dev + 0x6e8 : usb_cmn_updatestatus  (online/disconnect status bits)
 *   - dev + 0x6f8 : usb_cmn_readv         (HW_DISCONNECTED fast-fail + exact LBA overlap drain -> default_readv)
 *   - dev + 0x708 : usb_cmn_writev        (pinned pg_mode==1 sliding-window async QD<=28 OR non-pinned full drain
 *                                          + sync batched AIO QD<=32 OR <2M exact LBA overlap drain -> default_writev)
 *   - dev + 0x718 : usb_cmn_flush         (coalesce ONLY in pg_mode != 0; drain pinned + real fsync_plt when pg_mode == 0)
 *   - dev + 0x750 : usb_cmn_suspend       (clear pg_mode + drain pinned + fsync unless HW_DISCONNECTED)
 *   - dev + 0x770 : usb_cmn_pg_ctl_impl   (PGEnter cmd=4; PGExit cmd=5/7/9 drain pinned + fsync + error table reset)
 *   - dev + 0x798 : usb_cmn_discard       (HW_DISCONNECTED fast-fail + exact LBA overlap drain -> default_discard)
 *   - dev + 0x7b8 : usb_cmn_areadv        (HW_DISCONNECTED fast-fail + exact LBA overlap drain -> default_areadv)
 *   - dev + 0x7c8 : usb_cmn_awritev       (HW_DISCONNECTED fast-fail + exact LBA overlap drain -> default_awritev)
 *   - dev + 0x7d8 : usb_cmn_aflush        (HW_DISCONNECTED fast-fail + full pinned drain -> default_aflush)
 *   - dev + 0x7f0 : usb_cmn_setpgtype_impl(drain pinned + VPG / VSC profile switch & PG table reset)
 */
#include <stdint.h>
#include "usb_ssd_proto.h"

/* Linux AArch64 syscall numbers */
#define SYS_io_setup     0L
#define SYS_io_destroy   1L
#define SYS_io_submit    2L
#define SYS_io_cancel    3L
#define SYS_io_getevents 4L
#define SYS_openat       56L
#define SYS_close        57L
#define SYS_pwrite64     68L
#define SYS_fstat        80L
#define SYS_futex        98L
#define SYS_munmap       215L
#define SYS_mmap         222L

#define AT_FDCWD_VAL          (-100L)
#define O_RDWR_VAL            0x00002
#define O_DIRECT_VAL          0x10000
#define O_CLOEXEC_VAL         0x80000
#define PROT_READ_VAL         1L
#define PROT_WRITE_VAL        2L
#define MAP_SHARED_VAL        0x01L
#define FUTEX_WAIT_PRIVATE_OP 128L
#define FUTEX_WAKE_PRIVATE_OP 129L

/* Linux AArch64 native AIO constants & ABI structs (verified vs libInfraMediaCommon.so) */
#define USB_IOCB_CMD_PWRITE 1u
#define USB_AIO_RING_EVENTS 32L
#define USB_PIN_MAX_SLOTS   32u          /* matches io_setup(32) & sync batch max */
#define USB_PIN_QD_CAP      28u          /* <= 30 UASP tags; leaves >= 2 tags for concurrent metadata! */
#define USB_PIN_SUBWAVE_MIN 4u           /* P1-3 smooth sliding-window refill floor (pins QD=24..28!) */
#define USB_PIN_REAP_TMO_NS 50000000LL   /* 50 ms bounded SYS_io_getevents timeout (NEVER NULL!) */
#define USB_PIN_UNPLUG_TICKS 30u         /* 30 x 50 ms = 1,500 ms max hot-unplug / hung-bridge drain budget */
#define USB_MAX_IO_BYTES      0x1000000u   /* 16 MiB dev+0x6c4 single-call cap (unsplit 12M DNG / 16M writes) */
#define USB_AIO_MIN_BYTES     0x200000ULL  /* 2 MiB threshold for non-pinned Tier-2 sync batched AIO */
#define USB_PIN_AIO_MIN_BYTES 0x1000ULL    /* v6.66: 4 KiB floor for Tier-1 pinned wring RU/cluster splits (1.5M/512K!) */
#define USB_AIO_CHUNK_BYTES   0x100000ULL  /* 1 MiB UASP-aligned chunk (1:1 with uas.ko max_sectors_kb=1024) */

typedef struct {
    void    *iov_base;
    uint64_t iov_len;
} usb_iovec_t;

typedef struct {
    int64_t tv_sec;
    int64_t tv_nsec;
} usb_timespec_t;

/* Linux AArch64 struct stat ABI (asm-generic/stat.h: 128 B, st_size @ +0x30) */
typedef struct {
    uint64_t st_dev;
    uint64_t st_ino;
    uint32_t st_mode;
    uint32_t st_nlink;
    uint32_t st_uid;
    uint32_t st_gid;
    uint64_t st_rdev;
    uint64_t __pad1;
    int64_t  st_size;
    int32_t  st_blksize;
    int32_t  __pad2;
    int64_t  st_blocks;
    int64_t  st_atime_sec;
    int64_t  st_atime_nsec;
    int64_t  st_mtime_sec;
    int64_t  st_mtime_nsec;
    int64_t  st_ctime_sec;
    int64_t  st_ctime_nsec;
    uint32_t __unused[2];
} usb_kstat_t;

_Static_assert(sizeof(usb_kstat_t) == 128u, "aarch64 usb_kstat_t must be 128 bytes");
_Static_assert(__builtin_offsetof(usb_kstat_t, st_size) == 48u, "usb_kstat_t.st_size must be at +0x30");

typedef struct {
    uint64_t aio_data;
    uint32_t aio_key;
    uint32_t aio_reserved1;
    uint16_t aio_lio_opcode;
    int16_t  aio_reqprio;
    uint32_t aio_fildes;
    uint64_t aio_buf;
    uint64_t aio_nbytes;
    int64_t  aio_offset;
    uint64_t aio_reserved2;
    uint32_t aio_flags;
    uint32_t aio_resfd;
} usb_iocb_t;

typedef struct {
    uint64_t data;
    uint64_t obj;
    int64_t  res;
    int64_t  res2;
} usb_io_event_t;

/* Unified per-slot .bss pinned AIO ring (serialized by g_usb_aio_lock[rm_idx]).
 * Reuses iocbs[i]'s aio_buf/aio_offset/aio_nbytes/aio_fildes for exact LBA & buffer
 * overlap tracking, eliminating any redundant metadata table (~10.3 KiB total for 3 slots,
 * +0 B extra dynamic RAM, well within 16 KiB RW .bss!). */
typedef struct {
    usb_iocb_t     iocbs[USB_PIN_MAX_SLOTS];     /* 32 x 64 B = 2048 B: live iff bit i in slot_mask */
    usb_iocb_t    *ptrs[USB_PIN_MAX_SLOTS];      /* 32 x  8 B =  256 B: io_submit pointer scratch */
    usb_io_event_t events[USB_PIN_MAX_SLOTS];    /* 32 x 32 B = 1024 B: io_getevents scratch */
    uint64_t       pin_base;                     /*    8 B: registered wring VA start (0 = inactive) */
    uint64_t       pin_end;                      /*    8 B: registered wring VA end (exclusive) */
    uint32_t       slot_mask;                    /*    4 B: bit i = 1 iff iocbs[i] is in-flight */
    uint32_t       inflight;                     /*    4 B: popcount(slot_mask) */
    int32_t        latched_err;                  /*    4 B: 0=OK, 1=EIO, 2=ENODEV */
    uint32_t       alloc_cursor;                 /*    4 B: round-robin free-slot search hint */
    uint16_t       slot_gen[USB_PIN_MAX_SLOTS];  /*   64 B: defense-in-depth aio_data generation tag */
    uint16_t       next_gen;                     /*    2 B */
    uint16_t       _pad[3];                      /*    6 B */
} usb_pin_ring_t;

_Static_assert(sizeof(usb_iovec_t) == 16u, "usb_iovec_t must be 16 bytes");
_Static_assert(sizeof(usb_timespec_t) == 16u, "usb_timespec_t must be 16 bytes");
_Static_assert(sizeof(usb_iocb_t) == 64u, "usb_iocb_t must be 64 bytes");
_Static_assert(sizeof(usb_io_event_t) == 32u, "usb_io_event_t must be 32 bytes");
_Static_assert(sizeof(usb_pin_ring_t) == 3432u, "usb_pin_ring_t must be 3432 bytes");

/* Sony libInfraMediaCommon error codes (verified in disassembly) */
#define MCMN_OK                0x00000000u
#define MCMN_ERR_INVALID_PARAM 0x80000001u
#define MCMN_ERR_UNSUPPORTED   0x80000002u
#define MCMN_ERR_IO            0x80000004u
#define MCMN_ERR_FLUSH         0x80000005u
#define MCMN_ERR_BUSY          0x80000006u
#define MCMN_ERR_MEDIA_REMOVED 0x80010002u

/* Linux AArch64 errno constants */
#define USB_ERRNO_EINTR        4
#define USB_ERRNO_EIO          5
#define USB_ERRNO_EAGAIN       11
#define USB_ERRNO_EBUSY        16
#define USB_ERRNO_ENODEV       19
#define USB_ERRNO_EINVAL       22

/* Stock libInfraMediaCommon.so symbols resolved via linker script (PC-relative) */
extern uint32_t mcmn_drv_rm_getrmindex(const char *name);
extern uint32_t mcmn_drv_default_setup_async(void *devctrl);
extern void     mcmn_drv_default_cleanup_async(void *devctrl);
extern uint32_t mcmn_drv_default_getsizero(void *devctrl, uint64_t *sec_sz,
                                           uint64_t *sec_cnt, uint32_t *is_ro);
extern void     mcmn_drv_default_updateinfo_supportasync(void *devctrl);
extern uint32_t mcmn_drv_default_release(void *devctrl);
extern void     mcmn_drv_default_updatestatus(void *devctrl, uint32_t a1);
extern uint32_t mcmn_drv_default_readv(void *devctrl, const usb_iovec_t *iov,
                                       uint32_t iovcnt, uint64_t lba,
                                       uint64_t sector_cnt);
extern void     mcmn_drv_default_updatepginfo_write(void *devctrl, uint64_t lba,
                                                    uint64_t sector_cnt);
extern uint32_t mcmn_drv_default_writev(void *devctrl, const usb_iovec_t *iov,
                                        uint32_t iovcnt, uint64_t lba,
                                        uint64_t sector_cnt);
extern uint32_t mcmn_drv_default_discard(void *devctrl, uint64_t lba,
                                         uint64_t sector_cnt);
extern uint32_t mcmn_drv_default_areadv(void *devctrl, const usb_iovec_t *iov,
                                        uint32_t iovcnt, uint64_t lba,
                                        uint64_t sector_cnt, void **async_out);
extern uint32_t mcmn_drv_default_awritev(void *devctrl, const usb_iovec_t *iov,
                                         uint32_t iovcnt, uint64_t lba,
                                         uint64_t sector_cnt, void **async_out);
extern uint32_t mcmn_drv_default_aflush(void *devctrl, void **async_out);
extern int      open64_plt(const char *path, int flags, int mode);
extern int      close_plt(int fd);
extern int      fsync_plt(int fd);
extern int      pthread_mutex_lock_plt(void *mutex);
extern int      pthread_mutex_unlock_plt(void *mutex);

/* Stock entry trampolines defined in inline asm at bottom of file */
extern uint32_t orig_rm_mount(void *rootdevctrl, uint32_t flag);
extern uint32_t orig_rm_open(void *devctrl);
extern uint32_t orig_rm_reject(const char *dev_name, uint8_t flag);
extern void     orig_updatepginfo_write(void *devctrl, uint64_t lba, uint64_t sector_cnt);

/* Zero-initialized .bss state in our appended RW segment (0 dynamic mmap RAM) */
static volatile usb_ssd_state_t *g_state;
static uint8_t        g_usb_mounted[3];
static uint32_t       g_usb_open_cnt[3];
static uint64_t       g_usb_aio_ctx[3];
static uint32_t       g_usb_aio_lock[3];
static uint32_t       g_usb_pin_inflight[3];
static usb_pin_ring_t g_usb_pin_ring[3];
static char           g_dev_path[3][32];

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

static uint32_t usb_cmn_dev_rm_idx(const void *devctrl)
{
    if (!devctrl) return 3u;
    const uint8_t *dev = (const uint8_t *)devctrl;
    const uint8_t *root = *(const uint8_t *const *)(dev + 0x80);
    if (!root) return 3u;
    return *(const uint32_t *)(root + 0x244);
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

    usb_kstat_t sb;
    sb.st_size = 0;
    if (raw_syscall4(SYS_fstat, fd, (long)(uintptr_t)&sb, 0L, 0L) < 0L ||
        sb.st_size < (int64_t)sizeof(usb_ssd_state_t)) {
        (void)raw_syscall4(SYS_close, fd, 0L, 0L, 0L);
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

static int dec_u32_clamped_hit_zero(volatile uint32_t *ptr)
{
    uint32_t cur = __atomic_load_n(ptr, __ATOMIC_ACQUIRE);
    while (cur > 0u) {
        if (__atomic_compare_exchange_n(ptr, &cur, cur - 1u, 1,
                                        __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
            return (cur == 1u) ? 1 : 0;
        }
    }
    return 0;
}

static void dec_u32_clamped(volatile uint32_t *ptr)
{
    (void)dec_u32_clamped_hit_zero(ptr);
}

/* Return 1 when the USB SSD has physically disconnected so blocking fsync_plt(fd)
 * on a dead /dev/sda SCSI handle must be skipped. Clean software eject/disable/
 * slot-switch/suspend keeps USB_SSD_FLAG_HW_DISCONNECTED==0, last_errno!=ENODEV,
 * and cc_lane!=0 while unmount_media_if_online waits for handles to close. */
static int usb_cmn_is_hw_disconnected(volatile const usb_ssd_state_t *st)
{
    if (!st) return 0;
    if ((__atomic_load_n(&st->flags, __ATOMIC_ACQUIRE) & USB_SSD_FLAG_HW_DISCONNECTED) != 0u) {
        return 1;
    }
    if (st->last_errno == USB_ERRNO_ENODEV) {
        return 1;
    }
    if (!st->media_online && st->cc_lane == 0u) {
        return 1;
    }
    return 0;
}

/* Cortex-A53 ARMv8.0-safe (ldaxr/stlxr, 0 LSE) futex mutex per RM slot.
 * Strictly leaf-ordered: no stock mcmn_*, pthread_mutex_*, or fsync_plt is ever
 * called while held (only raw Linux syscalls & register arithmetic). */
static void usb_aio_lock(uint32_t rm_idx)
{
    uint32_t *lk = &g_usb_aio_lock[rm_idx];
    uint32_t expected = 0u;
    if (__atomic_compare_exchange_n(lk, &expected, 1u, 0,
                                    __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) {
        return;
    }
    if (expected != 2u) {
        expected = __atomic_exchange_n(lk, 2u, __ATOMIC_ACQUIRE);
    }
    while (expected != 0u) {
        (void)raw_syscall6(SYS_futex, (long)(uintptr_t)lk,
                           FUTEX_WAIT_PRIVATE_OP, 2L, 0L, 0L, 0L);
        expected = __atomic_exchange_n(lk, 2u, __ATOMIC_ACQUIRE);
    }
}

static void usb_aio_unlock(uint32_t rm_idx)
{
    uint32_t *lk = &g_usb_aio_lock[rm_idx];
    if (__atomic_exchange_n(lk, 0u, __ATOMIC_RELEASE) == 2u) {
        (void)raw_syscall6(SYS_futex, (long)(uintptr_t)lk,
                           FUTEX_WAKE_PRIVATE_OP, 1L, 0L, 0L, 0L);
    }
}

/* Zero-copy synchronous SYS_pwrite64 fallback/rescue directly from caller's iocb->aio_buf
 * when io_submit fails or an io_event completes short / with a transient error. */
static int usb_sync_pwrite_iocb(const usb_iocb_t *cb,
                                int32_t fd,
                                volatile const usb_ssd_state_t *st,
                                int *p_saw_enodev)
{
    if (usb_cmn_is_hw_disconnected(st) || fd < 0) {
        if (usb_cmn_is_hw_disconnected(st)) {
            *p_saw_enodev = 1;
        }
        return -1;
    }
    const uint8_t *buf = (const uint8_t *)(uintptr_t)cb->aio_buf;
    uint64_t total     = cb->aio_nbytes;
    uint64_t base_off  = (uint64_t)cb->aio_offset;
    uint64_t done      = 0ULL;

    while (done < total) {
        if (usb_cmn_is_hw_disconnected(st)) {
            *p_saw_enodev = 1;
            return -1;
        }
        long rc = raw_syscall4(SYS_pwrite64,
                               (long)fd,
                               (long)(uintptr_t)(buf + done),
                               (long)(total - done),
                               (long)(base_off + done));
        if (rc > 0L) {
            uint64_t rem  = total - done;
            uint64_t step = ((uint64_t)rc > rem) ? rem : (uint64_t)rc;
            done += step;
            continue;
        }
        if (rc == -(long)USB_ERRNO_EINTR) {
            continue;
        }
        if (rc == -(long)USB_ERRNO_ENODEV || usb_cmn_is_hw_disconnected(st)) {
            *p_saw_enodev = 1;
        }
        return -1;
    }
    return 0;
}

/* Reap completed pinned AIO events under usb_aio_lock(rm_idx).
 *   min_nr == 0: single non-blocking poll (timeout = {0, 0}), returns >= 0 events reaped or -1 on fatal err.
 *   min_nr  > 0: bounded blocking reap (50 ms per syscall, NEVER NULL; aborts immediately on HW_DISCONNECTED
 *                timeout or after 30 x 50 ms = 1,500 ms hung-bridge budget).
 * Automatically attempts zero-copy SYS_pwrite64 rescue on transient short/EIO completions before releasing slot. */
static int32_t usb_pin_reap_locked(uint32_t rm_idx,
                                   uint32_t min_nr,
                                   volatile const usb_ssd_state_t *st)
{
    uint64_t aio_ctx = __atomic_load_n(&g_usb_aio_ctx[rm_idx], __ATOMIC_ACQUIRE);
    usb_pin_ring_t *ring = &g_usb_pin_ring[rm_idx];
    if (aio_ctx == 0ULL) {
        if (ring->inflight > 0u) {
            ring->latched_err = 2;
        }
        return -1;
    }
    if (ring->inflight == 0u) {
        return 0;
    }

    uint32_t target       = (min_nr > ring->inflight) ? ring->inflight : min_nr;
    uint32_t total_reaped = 0u;
    uint32_t zero_ticks   = 0u;

    for (;;) {
        uint32_t cur_inflight = ring->inflight;
        if (cur_inflight == 0u) {
            break;
        }
        uint32_t rem_min = (target > total_reaped) ? (target - total_reaped) : 0u;
        if (rem_min > cur_inflight) {
            rem_min = cur_inflight;
        }

        usb_timespec_t ts;
        ts.tv_sec  = 0;
        ts.tv_nsec = (rem_min == 0u) ? 0LL : USB_PIN_REAP_TMO_NS;

        long g_rc = raw_syscall6(SYS_io_getevents,
                                 (long)aio_ctx,
                                 (long)rem_min,
                                 (long)cur_inflight,
                                 (long)(uintptr_t)ring->events,
                                 (long)(uintptr_t)&ts,
                                 0L);
        if (g_rc > 0L) {
            if ((uint64_t)g_rc > (uint64_t)cur_inflight) {
                g_rc = (long)cur_inflight;
            }
            zero_ticks = 0u;
            int bad_event = 0;
            for (long k = 0L; k < g_rc; k++) {
                uint64_t ev_data = ring->events[k].data;
                int64_t  ev_res  = ring->events[k].res;
                uint32_t idx     = (uint32_t)(ev_data & 0x1fu);
                uint16_t gen     = (uint16_t)((ev_data >> 32) & 0xffffu);
                if (idx < USB_PIN_MAX_SLOTS &&
                    (ring->slot_mask & (1u << idx)) != 0u &&
                    ring->slot_gen[idx] == gen) {
                    const usb_iocb_t *cb = &ring->iocbs[idx];
                    if (ev_res != (int64_t)cb->aio_nbytes) {
                        if (ev_res == -(int64_t)USB_ERRNO_ENODEV ||
                            usb_cmn_is_hw_disconnected(st)) {
                            ring->latched_err = 2;
                        } else if (ring->latched_err == 0) {
                            int saw_enodev = 0;
                            if (usb_sync_pwrite_iocb(cb, (int32_t)cb->aio_fildes,
                                                     st, &saw_enodev) != 0) {
                                ring->latched_err = saw_enodev ? 2 : 1;
                            }
                        }
                    }
                    ring->slot_mask &= ~(1u << idx);
                    ring->inflight--;
                    __atomic_store_n(&g_usb_pin_inflight[rm_idx], ring->inflight, __ATOMIC_RELEASE);
                } else {
                    if (ev_res == -(int64_t)USB_ERRNO_ENODEV || usb_cmn_is_hw_disconnected(st)) {
                        ring->latched_err = 2;
                    } else if (ring->latched_err == 0) {
                        ring->latched_err = 1;
                    }
                    bad_event = 1;
                }
            }
            if (bad_event) {
                return -1;
            }
            total_reaped += (uint32_t)g_rc;
            if (target == 0u || total_reaped >= target) {
                break;
            }
            continue;
        }
        if (g_rc == 0L) {
            if (target == 0u) {
                break;
            }
            zero_ticks++;
            if (usb_cmn_is_hw_disconnected(st)) {
                ring->latched_err = 2;
                return -1;
            }
            if (zero_ticks >= USB_PIN_UNPLUG_TICKS) {
                if (ring->latched_err < 2) {
                    ring->latched_err = 1;
                }
                return -1;
            }
            continue;
        }
        if (g_rc == -(long)USB_ERRNO_EINTR) {
            continue;
        }
        if (g_rc == -(long)USB_ERRNO_ENODEV || usb_cmn_is_hw_disconnected(st)) {
            ring->latched_err = 2;
        } else if (ring->latched_err == 0) {
            ring->latched_err = 1;
        }
        return -1;
    }

    return (int32_t)total_reaped;
}

static int usb_pin_has_lba_overlap_locked(const usb_pin_ring_t *ring,
                                          uint64_t disk_s,
                                          uint64_t disk_e)
{
    uint32_t mask = ring->slot_mask;
    while (mask != 0u) {
        uint32_t idx = (uint32_t)__builtin_ctz(mask);
        mask &= (mask - 1u);
        const usb_iocb_t *cb = &ring->iocbs[idx];
        uint64_t cb_s = (uint64_t)cb->aio_offset;
        uint64_t cb_e = cb_s + cb->aio_nbytes;
        if (cb_s < disk_e && disk_s < cb_e) {
            return 1;
        }
    }
    return 0;
}

static int32_t usb_pin_drain_lba_overlap_locked(uint32_t rm_idx,
                                                uint64_t disk_s,
                                                uint64_t disk_e,
                                                volatile const usb_ssd_state_t *st)
{
    usb_pin_ring_t *ring = &g_usb_pin_ring[rm_idx];
    if (!usb_pin_has_lba_overlap_locked(ring, disk_s, disk_e)) {
        return 0; /* Disjoint LBA (e.g. FAT/Bitmap/DirEntry) -> 0 syscalls, 0 draining! */
    }
    if (usb_pin_reap_locked(rm_idx, 0u, st) < 0) {
        return -1;
    }
    while (usb_pin_has_lba_overlap_locked(ring, disk_s, disk_e)) {
        if (usb_pin_reap_locked(rm_idx, 1u, st) < 0) {
            return -1;
        }
    }
    return 0;
}

static int usb_pin_has_buf_overlap_locked(const usb_pin_ring_t *ring,
                                          uint64_t buf_s,
                                          uint64_t buf_e)
{
    uint32_t mask = ring->slot_mask;
    while (mask != 0u) {
        uint32_t idx = (uint32_t)__builtin_ctz(mask);
        mask &= (mask - 1u);
        const usb_iocb_t *cb = &ring->iocbs[idx];
        uint64_t cb_s = cb->aio_buf;
        uint64_t cb_e = cb_s + cb->aio_nbytes;
        if (cb_s < buf_e && buf_s < cb_e) {
            return 1;
        }
    }
    return 0;
}

static int32_t usb_pin_drain_buf_overlap_locked(uint32_t rm_idx,
                                                uint64_t buf_s,
                                                uint64_t buf_e,
                                                volatile const usb_ssd_state_t *st)
{
    usb_pin_ring_t *ring = &g_usb_pin_ring[rm_idx];
    if (!usb_pin_has_buf_overlap_locked(ring, buf_s, buf_e)) {
        return 0;
    }
    if (usb_pin_reap_locked(rm_idx, 0u, st) < 0) {
        return -1;
    }
    while (usb_pin_has_buf_overlap_locked(ring, buf_s, buf_e)) {
        if (usb_pin_reap_locked(rm_idx, 1u, st) < 0) {
            return -1;
        }
    }
    return 0;
}

static int32_t usb_pin_drain_all_locked(uint32_t rm_idx,
                                        volatile const usb_ssd_state_t *st)
{
    usb_pin_ring_t *ring = &g_usb_pin_ring[rm_idx];
    while (ring->inflight > 0u) {
        if (usb_pin_reap_locked(rm_idx, 1u, st) < 0) {
            return -1;
        }
    }
    return 0;
}

/* Fast lockless-checked exact LBA-overlap coherency barrier for readv / metadata writev /
 * discard / areadv / awritev. Disjoint LBAs never drain in-flight pinned DNG writes! */
static int usb_cmn_sync_lba_overlap(void *devctrl,
                                    uint64_t lba,
                                    uint64_t sector_cnt,
                                    volatile const usb_ssd_state_t *st)
{
    uint32_t rm_idx = usb_cmn_dev_rm_idx(devctrl);
    if (rm_idx > 2u || !devctrl || sector_cnt == 0ULL) {
        return 0;
    }
    if (__atomic_load_n(&g_usb_pin_inflight[rm_idx], __ATOMIC_ACQUIRE) == 0u) {
        return 0;
    }

    uint8_t *dev = (uint8_t *)devctrl;
    uint64_t sec_sz = *(uint64_t *)(dev + 0xb0);
    if (sec_sz == 0ULL) {
        sec_sz = 512ULL;
    }

    int overflow = (sector_cnt > (0x7fffffffffffffffULL / sec_sz)) ||
                   (lba > ((0x7fffffffffffffffULL / sec_sz) - sector_cnt));

    usb_aio_lock(rm_idx);
    int rc = 0;
    if (g_usb_pin_ring[rm_idx].inflight > 0u) {
        int32_t drc;
        if (overflow) {
            drc = usb_pin_drain_all_locked(rm_idx, st);
        } else {
            uint64_t disk_s = lba * sec_sz;
            uint64_t disk_e = disk_s + sector_cnt * sec_sz;
            drc = usb_pin_drain_lba_overlap_locked(rm_idx, disk_s, disk_e, st);
        }
        if ((drc < 0 && usb_cmn_is_hw_disconnected(st)) ||
            g_usb_pin_ring[rm_idx].latched_err == 2) {
            rc = -1;
        }
    }
    usb_aio_unlock(rm_idx);
    return rc;
}

/* Full drain barrier for aflush / flush(pg==0) / PGExit(5/7/9) / suspend / release / setpgtype.
 * Returns: 0 on clean drain, -2 if ENODEV / HW_DISCONNECTED, -1 on other drain failure/timeout. */
static int32_t usb_cmn_drain_slot(uint32_t rm_idx,
                                  int clear_pin,
                                  volatile const usb_ssd_state_t *st)
{
    if (rm_idx > 2u) {
        return 0;
    }
    if (!clear_pin && __atomic_load_n(&g_usb_pin_inflight[rm_idx], __ATOMIC_ACQUIRE) == 0u) {
        return 0;
    }
    usb_aio_lock(rm_idx);
    usb_pin_ring_t *ring = &g_usb_pin_ring[rm_idx];
    int32_t drc = 0;
    if (ring->inflight > 0u) {
        drc = usb_pin_drain_all_locked(rm_idx, st);
    }
    int32_t ret = 0;
    if (ring->latched_err == 2 || (drc < 0 && usb_cmn_is_hw_disconnected(st))) {
        ret = -2;
    } else if (drc < 0) {
        ret = -1;
    }
    if (clear_pin) {
        __atomic_store_n(&ring->pin_base, 0ULL, __ATOMIC_RELEASE);
        __atomic_store_n(&ring->pin_end,  0ULL, __ATOMIC_RELEASE);
    }
    usb_aio_unlock(rm_idx);
    return ret;
}

static void usb_aio_process_sync_events(const usb_pin_ring_t *ring,
                                        uint32_t n_iocb,
                                        long g_rc,
                                        volatile const usb_ssd_state_t *st,
                                        uint32_t *p_reaped_mask,
                                        uint32_t *p_rescue_mask,
                                        int *p_saw_enodev,
                                        int *p_io_err)
{
    for (long k = 0L; k < g_rc; k++) {
        uint64_t raw_idx = ring->events[k].data;
        if (raw_idx < (uint64_t)n_iocb) {
            uint32_t idx = (uint32_t)raw_idx;
            *p_reaped_mask |= (1u << idx);
            if (ring->events[k].res != (int64_t)ring->iocbs[idx].aio_nbytes) {
                if (ring->events[k].res == -(int64_t)USB_ERRNO_ENODEV ||
                    usb_cmn_is_hw_disconnected(st)) {
                    *p_saw_enodev = 1;
                    *p_io_err = 1;
                } else {
                    *p_rescue_mask |= (1u << idx);
                }
            }
        } else {
            if (ring->events[k].res == -(int64_t)USB_ERRNO_ENODEV ||
                usb_cmn_is_hw_disconnected(st)) {
                *p_saw_enodev = 1;
            }
            *p_io_err = 1;
        }
    }
}

/* ============================================================================
 * Cross-library UPIN ABI entry points (dispatched from .text.upin_abi @ 0x80200)
 * ============================================================================ */

__attribute__((visibility("default"), used))
int32_t usb_cmn_dng_pin_ctl(uint32_t rm_idx, const void *base, uint64_t size)
{
    if (rm_idx > 2u) {
        return -USB_ERRNO_EINVAL;
    }
    volatile usb_ssd_state_t *st = usb_cmn_get_state();

    if (!base && size == 0ULL) {
        /* Unpin mode: drain 100% of in-flight pinned AIO, clear pin range, return & clear latched error */
        usb_aio_lock(rm_idx);
        usb_pin_ring_t *ring = &g_usb_pin_ring[rm_idx];
        int32_t drc = 0;
        if (ring->inflight > 0u) {
            drc = usb_pin_drain_all_locked(rm_idx, st);
        }
        __atomic_store_n(&ring->pin_base, 0ULL, __ATOMIC_RELEASE);
        __atomic_store_n(&ring->pin_end,  0ULL, __ATOMIC_RELEASE);
        int32_t err = ring->latched_err;
        ring->latched_err = 0;
        usb_aio_unlock(rm_idx);

        if (err == 2 || (drc < 0 && usb_cmn_is_hw_disconnected(st))) {
            return -USB_ERRNO_ENODEV;
        }
        if (err != 0 || drc < 0) {
            return -USB_ERRNO_EIO;
        }
        return 0;
    }

    if (!base || size == 0ULL) {
        return -USB_ERRNO_EINVAL;
    }
    uint64_t b = (uint64_t)(uintptr_t)base;
    if ((b & 0xfffULL) != 0ULL || (size & 0xfffULL) != 0ULL || size > (UINT64_MAX - b)) {
        return -USB_ERRNO_EINVAL;
    }

    usb_aio_lock(rm_idx);
    usb_pin_ring_t *ring = &g_usb_pin_ring[rm_idx];
    uint64_t aio_ctx = __atomic_load_n(&g_usb_aio_ctx[rm_idx], __ATOMIC_ACQUIRE);
    if (aio_ctx == 0ULL || usb_cmn_is_hw_disconnected(st)) {
        usb_aio_unlock(rm_idx);
        return -USB_ERRNO_ENODEV;
    }
    if (ring->inflight > 0u) {
        (void)usb_pin_reap_locked(rm_idx, 0u, st);
    }
    if (ring->inflight > 0u) {
        usb_aio_unlock(rm_idx);
        return -USB_ERRNO_EBUSY;
    }
    __atomic_store_n(&ring->pin_end,  b + size, __ATOMIC_RELEASE);
    __atomic_store_n(&ring->pin_base, b,        __ATOMIC_RELEASE);
    ring->latched_err = 0;
    usb_aio_unlock(rm_idx);
    return 0;
}

__attribute__((visibility("default"), used))
int32_t usb_cmn_dng_wait_buf(uint32_t rm_idx, const void *ptr, uint64_t len)
{
    if (rm_idx > 2u || !ptr || len == 0ULL) {
        return -USB_ERRNO_EINVAL;
    }
    uint64_t buf_s = (uint64_t)(uintptr_t)ptr;
    if (len > (UINT64_MAX - buf_s)) {
        return -USB_ERRNO_EINVAL;
    }
    uint64_t buf_e = buf_s + len;
    volatile usb_ssd_state_t *st = usb_cmn_get_state();

    usb_aio_lock(rm_idx);
    usb_pin_ring_t *ring = &g_usb_pin_ring[rm_idx];
    int32_t drc = usb_pin_drain_buf_overlap_locked(rm_idx, buf_s, buf_e, st);
    int32_t err = ring->latched_err;
    usb_aio_unlock(rm_idx);

    if (err == 2 || (drc < 0 && usb_cmn_is_hw_disconnected(st))) {
        return -USB_ERRNO_ENODEV;
    }
    if (err != 0 || drc < 0) {
        return -USB_ERRNO_EIO;
    }
    return 0;
}

__attribute__((visibility("default"), used))
int32_t usb_cmn_dng_poll_buf(uint32_t rm_idx, const void *ptr, uint64_t len)
{
    if (rm_idx > 2u || !ptr || len == 0ULL) {
        return -USB_ERRNO_EINVAL;
    }
    uint64_t buf_s = (uint64_t)(uintptr_t)ptr;
    if (len > (UINT64_MAX - buf_s)) {
        return -USB_ERRNO_EINVAL;
    }
    uint64_t buf_e = buf_s + len;
    volatile usb_ssd_state_t *st = usb_cmn_get_state();

    usb_aio_lock(rm_idx);
    usb_pin_ring_t *ring = &g_usb_pin_ring[rm_idx];
    if (ring->inflight > 0u) {
        (void)usb_pin_reap_locked(rm_idx, 0u, st);
    }
    int32_t err  = ring->latched_err;
    int     busy = usb_pin_has_buf_overlap_locked(ring, buf_s, buf_e);
    usb_aio_unlock(rm_idx);

    if (err != 0) {
        return (err == 2) ? -USB_ERRNO_ENODEV : -USB_ERRNO_EIO;
    }
    return busy ? 1 : 0;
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

static uint32_t usb_cmn_readv(void *devctrl,
                              const usb_iovec_t *iov,
                              uint32_t iovcnt,
                              uint64_t lba,
                              uint64_t sector_cnt)
{
    volatile usb_ssd_state_t *st = usb_cmn_get_state();
    if (usb_cmn_is_hw_disconnected(st)) {
        return MCMN_ERR_MEDIA_REMOVED;
    }
    if (usb_cmn_sync_lba_overlap(devctrl, lba, sector_cnt, st) < 0) {
        return MCMN_ERR_MEDIA_REMOVED;
    }
    return mcmn_drv_default_readv(devctrl, iov, iovcnt, lba, sector_cnt);
}

static uint32_t usb_cmn_discard(void *devctrl, uint64_t lba, uint64_t sector_cnt)
{
    volatile usb_ssd_state_t *st = usb_cmn_get_state();
    if (usb_cmn_is_hw_disconnected(st)) {
        return MCMN_ERR_MEDIA_REMOVED;
    }
    if (usb_cmn_sync_lba_overlap(devctrl, lba, sector_cnt, st) < 0) {
        return MCMN_ERR_MEDIA_REMOVED;
    }
    return mcmn_drv_default_discard(devctrl, lba, sector_cnt);
}

static uint32_t usb_cmn_areadv(void *devctrl,
                               const usb_iovec_t *iov,
                               uint32_t iovcnt,
                               uint64_t lba,
                               uint64_t sector_cnt,
                               void **async_out)
{
    volatile usb_ssd_state_t *st = usb_cmn_get_state();
    if (usb_cmn_is_hw_disconnected(st)) {
        return MCMN_ERR_MEDIA_REMOVED;
    }
    if (usb_cmn_sync_lba_overlap(devctrl, lba, sector_cnt, st) < 0) {
        return MCMN_ERR_MEDIA_REMOVED;
    }
    return mcmn_drv_default_areadv(devctrl, iov, iovcnt, lba, sector_cnt, async_out);
}

static uint32_t usb_cmn_awritev(void *devctrl,
                                const usb_iovec_t *iov,
                                uint32_t iovcnt,
                                uint64_t lba,
                                uint64_t sector_cnt,
                                void **async_out)
{
    volatile usb_ssd_state_t *st = usb_cmn_get_state();
    if (usb_cmn_is_hw_disconnected(st)) {
        return MCMN_ERR_MEDIA_REMOVED;
    }
    if (usb_cmn_sync_lba_overlap(devctrl, lba, sector_cnt, st) < 0) {
        return MCMN_ERR_MEDIA_REMOVED;
    }
    return mcmn_drv_default_awritev(devctrl, iov, iovcnt, lba, sector_cnt, async_out);
}

static uint32_t usb_cmn_aflush(void *devctrl, void **async_out)
{
    volatile usb_ssd_state_t *st = usb_cmn_get_state();
    if (usb_cmn_is_hw_disconnected(st)) {
        return MCMN_ERR_MEDIA_REMOVED;
    }
    int32_t drc = usb_cmn_drain_slot(usb_cmn_dev_rm_idx(devctrl), 0, st);
    if (drc == -2 || usb_cmn_is_hw_disconnected(st)) {
        return MCMN_ERR_MEDIA_REMOVED;
    }
    return mcmn_drv_default_aflush(devctrl, async_out);
}

static uint32_t usb_cmn_flush(void *devctrl)
{
    volatile usb_ssd_state_t *st = usb_cmn_get_state();
    if (usb_cmn_is_hw_disconnected(st)) {
        return MCMN_ERR_MEDIA_REMOVED;
    }
    if (!devctrl) {
        return MCMN_ERR_INVALID_PARAM;
    }
    uint8_t *dev = (uint8_t *)devctrl;

    /* Coalesce fsync ONLY while VPG/VSC PG mode is active (dev+0x67c != 0).
     * When dev+0x67c == 0 (idle, photo, post-PGExit, AND Route B .SRAW
     * Fsys_Flush / Fsys_FlushVolume!), MUST drain any pinned AIO + real fsync_plt(fd)! */
    if (*(uint32_t *)(dev + 0x67c) != 0u) {
        return MCMN_OK;
    }

    int32_t drc = usb_cmn_drain_slot(usb_cmn_dev_rm_idx(devctrl), 0, st);
    if (drc == -2 || usb_cmn_is_hw_disconnected(st)) {
        return MCMN_ERR_MEDIA_REMOVED;
    }
    if (drc < 0) {
        return MCMN_ERR_FLUSH;
    }

    int32_t fd = *(int32_t *)(dev + 0x98);
    if (fd >= 0) {
        if (fsync_plt(fd) < 0) {
            return MCMN_ERR_FLUSH;
        }
    }
    return MCMN_OK;
}

static uint32_t usb_cmn_suspend(void *devctrl)
{
    if (!devctrl) {
        return MCMN_OK;
    }
    uint8_t *dev = (uint8_t *)devctrl;
    *(uint32_t *)(dev + 0x67c) = 0u;
    volatile usb_ssd_state_t *st = usb_cmn_get_state();
    int32_t drc = usb_cmn_drain_slot(usb_cmn_dev_rm_idx(devctrl), 0, st);
    int32_t fd = *(int32_t *)(dev + 0x98);
    if (fd >= 0 && drc != -2 && !usb_cmn_is_hw_disconnected(st)) {
        if (drc < 0 || fsync_plt(fd) < 0) {
            return MCMN_ERR_FLUSH;
        }
    }
    return MCMN_OK;
}

static uint32_t usb_cmn_fallback_writev(void *devctrl,
                                        const usb_iovec_t *iov,
                                        uint32_t iovcnt,
                                        uint64_t lba,
                                        uint64_t sector_cnt,
                                        volatile const usb_ssd_state_t *st)
{
    if (usb_cmn_sync_lba_overlap(devctrl, lba, sector_cnt, st) < 0) {
        return MCMN_ERR_MEDIA_REMOVED;
    }
    return mcmn_drv_default_writev(devctrl, iov, iovcnt, lba, sector_cnt);
}

/* Zero-copy O_DIRECT Linux AIO writev wired at dev + 0x708.
 * ALL FIVE write paths in libInfraMediaCommon.so dispatch through dev + 0x708:
 *   mcmn_drv_write (0x1b320), mcmn_drv_writeandflush (0x1c18c),
 *   mcmn_drv_writev (0x1cca4), mcmn_drv_writevandflush (0x1cf2c),
 *   and mcmn_drv_default_writezeros (0x24d40).
 *
 * Three coherency-preserving execution tiers:
 *   1. Pinned Cross-File Async (pg_mode == 1, >= 2 MiB 4 KiB-aligned, all iovs in [pin_base, pin_end)):
 *      Drains only overlapping LBA/buf slots, maintains a continuous sliding window QD <= 28
 *      (reaping only enough oldest events to make room, NEVER draining to QD=0!), submits
 *      1 MiB zero-copy IOCB_CMD_PWRITE directly from caller wring buffers, and returns immediately!
 *   2. Non-Pinned Sync Batched AIO (>= 2 MiB 4 KiB-aligned, pg_mode == 0 or outside pin range):
 *      Drains all in-flight pinned AIO first (0 aio_ctx aliasing), submits 1 MiB waves up to QD=32,
 *      reaps with bounded 50 ms timeout before returning, rescues transient errors via SYS_pwrite64.
 *   3. Small (< 2 MiB metadata/FAT/DirEntry) or unaligned writes:
 *      Exact LBA-overlap check (disjoint runs 100% concurrently with 0 draining!) -> default_writev. */
static uint32_t usb_cmn_writev(void *devctrl,
                               const usb_iovec_t *iov,
                               uint32_t iovcnt,
                               uint64_t lba,
                               uint64_t sector_cnt)
{
    volatile usb_ssd_state_t *st = usb_cmn_get_state();
    if (usb_cmn_is_hw_disconnected(st)) {
        return MCMN_ERR_MEDIA_REMOVED;
    }
    if (!devctrl || !iov || iovcnt == 0u || sector_cnt == 0u) {
        return usb_cmn_fallback_writev(devctrl, iov, iovcnt, lba, sector_cnt, st);
    }

    uint8_t *dev = (uint8_t *)devctrl;
    uint32_t rm_idx = usb_cmn_dev_rm_idx(devctrl);
    int32_t  fd     = *(int32_t *)(dev + 0x98);
    uint64_t sec_sz = *(uint64_t *)(dev + 0xb0);
    if (rm_idx > 2u || fd < 0 || sec_sz == 0ULL) {
        return usb_cmn_fallback_writev(devctrl, iov, iovcnt, lba, sector_cnt, st);
    }

    uint64_t aio_ctx = __atomic_load_n(&g_usb_aio_ctx[rm_idx], __ATOMIC_ACQUIRE);
    if (aio_ctx == 0ULL) {
        return usb_cmn_fallback_writev(devctrl, iov, iovcnt, lba, sector_cnt, st);
    }

    if (sector_cnt > (0x40000000ULL / sec_sz) ||
        lba > ((0x7fffffffffffffffULL / sec_sz) - sector_cnt)) {
        return usb_cmn_fallback_writev(devctrl, iov, iovcnt, lba, sector_cnt, st);
    }

    uint64_t total_bytes = sector_cnt * sec_sz;
    uint64_t byte_off    = lba * sec_sz;
    if (total_bytes < USB_PIN_AIO_MIN_BYTES || (byte_off & 0xfffULL) != 0ULL) {
        return usb_cmn_fallback_writev(devctrl, iov, iovcnt, lba, sector_cnt, st);
    }

    uint64_t iov_sum = 0ULL;
    for (uint32_t i = 0u; i < iovcnt; i++) {
        uintptr_t base = (uintptr_t)iov[i].iov_base;
        uint64_t  len  = iov[i].iov_len;
        if (base == 0u || len == 0ULL ||
            (base & 0xfffu) != 0u || (len & 0xfffULL) != 0ULL ||
            len > (total_bytes - iov_sum)) {
            return usb_cmn_fallback_writev(devctrl, iov, iovcnt, lba, sector_cnt, st);
        }
        iov_sum += len;
    }
    if (iov_sum != total_bytes) {
        return usb_cmn_fallback_writev(devctrl, iov, iovcnt, lba, sector_cnt, st);
    }

    /* v6.66: Sub-2 MiB writes (< USB_AIO_MIN_BYTES) may ONLY enter the AIO fast path when
     * pg_mode == 1 AND every iov lies inside the active pinned wring [pin_base, pin_end).
     * Reject non-pinned metadata/sidecar writes BEFORE updatepginfo_write (0 double VPG update!). */
    if (total_bytes < USB_AIO_MIN_BYTES) {
        usb_pin_ring_t *r_pre = &g_usb_pin_ring[rm_idx];
        uint64_t pb = __atomic_load_n(&r_pre->pin_base, __ATOMIC_ACQUIRE);
        uint64_t pe = __atomic_load_n(&r_pre->pin_end,  __ATOMIC_ACQUIRE);
        if (*(uint32_t *)(dev + 0x67c) == 0u || pb == 0ULL || pe <= pb) {
            return usb_cmn_fallback_writev(devctrl, iov, iovcnt, lba, sector_cnt, st);
        }
        for (uint32_t i = 0u; i < iovcnt; i++) {
            uint64_t b = (uint64_t)(uintptr_t)iov[i].iov_base;
            uint64_t l = iov[i].iov_len;
            if (b < pb || b >= pe || l > (pe - b)) {
                return usb_cmn_fallback_writev(devctrl, iov, iovcnt, lba, sector_cnt, st);
            }
        }
    }

    /* Stock status check & VPG accounting (executed unlocked so g_usb_aio_lock
     * stays strictly leaf-ordered and never nests outside dev+0x188 pthread_mutex_t). */
    usb_cmn_updatestatus(devctrl, 1u);
    uint32_t dev_flags = *(uint32_t *)(dev + 0xa4);
    if ((dev_flags & 0x1003eu) != 0u) {
        if ((dev_flags & 2u) != 0u) {
            return MCMN_ERR_MEDIA_REMOVED;
        }
        return usb_cmn_fallback_writev(devctrl, iov, iovcnt, lba, sector_cnt, st);
    }
    if (*(uint32_t *)(dev + 0x138) != 0u) {
        mcmn_drv_default_updatepginfo_write(devctrl, lba, sector_cnt);
    }

    usb_aio_lock(rm_idx);
    aio_ctx = __atomic_load_n(&g_usb_aio_ctx[rm_idx], __ATOMIC_ACQUIRE);
    if (aio_ctx == 0ULL) {
        usb_aio_unlock(rm_idx);
        return usb_cmn_is_hw_disconnected(st) ? MCMN_ERR_MEDIA_REMOVED : MCMN_ERR_IO;
    }

    usb_pin_ring_t *ring = &g_usb_pin_ring[rm_idx];

    /* Determine whether every caller iov[i] lies strictly inside registered [pin_base, pin_end)
     * while PG mode (dev+0x67c) is active. */
    int is_pinned = 0;
    if (*(uint32_t *)(dev + 0x67c) != 0u &&
        ring->pin_base != 0ULL && ring->pin_end > ring->pin_base) {
        is_pinned = 1;
        for (uint32_t i = 0u; i < iovcnt; i++) {
            uint64_t b = (uint64_t)(uintptr_t)iov[i].iov_base;
            uint64_t l = iov[i].iov_len;
            if (b < ring->pin_base || b >= ring->pin_end || l > (ring->pin_end - b)) {
                is_pinned = 0;
                break;
            }
        }
    }

    uint32_t iov_idx         = 0u;
    uint64_t iov_pos         = 0ULL;
    uint64_t cur_off         = byte_off;
    uint64_t abandoned_ctx   = 0ULL;
    int      io_err          = 0;
    int      saw_enodev      = 0;
    int      fallback_pwrite = 0;

    if (is_pinned) {
        /* === TIER 1: Pinned Zero-Copy Cross-File Sliding-Window Async AIO (QD <= 28) === */
        if (ring->latched_err != 0) {
            (void)usb_pin_drain_all_locked(rm_idx, st);
            saw_enodev = (ring->latched_err == 2 || usb_cmn_is_hw_disconnected(st)) ? 1 : 0;
            io_err = 1;
        } else {
            if (usb_pin_drain_lba_overlap_locked(rm_idx, byte_off, byte_off + total_bytes, st) < 0) {
                io_err = 1;
                saw_enodev = (ring->latched_err == 2 || usb_cmn_is_hw_disconnected(st)) ? 1 : 0;
            }
            for (uint32_t i = 0u; i < iovcnt && !io_err; i++) {
                uint64_t b_s = (uint64_t)(uintptr_t)iov[i].iov_base;
                uint64_t b_e = b_s + iov[i].iov_len;
                if (usb_pin_drain_buf_overlap_locked(rm_idx, b_s, b_e, st) < 0) {
                    io_err = 1;
                    saw_enodev = (ring->latched_err == 2 || usb_cmn_is_hw_disconnected(st)) ? 1 : 0;
                }
            }
            if (!io_err && ring->inflight > 0u) {
                if (usb_pin_reap_locked(rm_idx, 0u, st) < 0) {
                    io_err = 1;
                    saw_enodev = (ring->latched_err == 2 || usb_cmn_is_hw_disconnected(st)) ? 1 : 0;
                }
            }
            if (!io_err && ring->latched_err != 0) {
                (void)usb_pin_drain_all_locked(rm_idx, st);
                saw_enodev = (ring->latched_err == 2 || usb_cmn_is_hw_disconnected(st)) ? 1 : 0;
                io_err = 1;
            }
        }

        while (iov_idx < iovcnt && !io_err) {
            if (usb_cmn_is_hw_disconnected(st)) {
                ring->latched_err = 2;
                saw_enodev = 1;
                io_err = 1;
                break;
            }

            /* Count remaining chunks for this call (capped at USB_PIN_QD_CAP = 28) */
            uint32_t tmp_idx    = iov_idx;
            uint64_t tmp_pos    = iov_pos;
            uint32_t rem_chunks = 0u;
            while (tmp_idx < iovcnt && rem_chunks < USB_PIN_QD_CAP) {
                uint64_t rem = iov[tmp_idx].iov_len - tmp_pos;
                if (rem == 0ULL) {
                    tmp_idx++;
                    tmp_pos = 0ULL;
                    continue;
                }
                uint64_t take = (rem > USB_AIO_CHUNK_BYTES) ? USB_AIO_CHUNK_BYTES : rem;
                rem_chunks++;
                tmp_pos += take;
                if (tmp_pos >= iov[tmp_idx].iov_len) {
                    tmp_idx++;
                    tmp_pos = 0ULL;
                }
            }
            if (rem_chunks == 0u) {
                break;
            }

            if (fallback_pwrite) {
                for (uint32_t w = 0u; w < rem_chunks; w++) {
                    while (iov_pos >= iov[iov_idx].iov_len) {
                        iov_idx++;
                        iov_pos = 0ULL;
                    }
                    uint64_t rem  = iov[iov_idx].iov_len - iov_pos;
                    uint64_t take = (rem > USB_AIO_CHUNK_BYTES) ? USB_AIO_CHUNK_BYTES : rem;
                    usb_iocb_t tmp_cb;
                    tmp_cb.aio_buf    = (uint64_t)((uintptr_t)iov[iov_idx].iov_base + iov_pos);
                    tmp_cb.aio_nbytes = take;
                    tmp_cb.aio_offset = (int64_t)cur_off;
                    if (usb_sync_pwrite_iocb(&tmp_cb, fd, st, &saw_enodev) != 0) {
                        ring->latched_err = saw_enodev ? 2 : 1;
                        io_err = 1;
                        break;
                    }
                    cur_off += take;
                    iov_pos += take;
                    if (iov_pos >= iov[iov_idx].iov_len) {
                        iov_idx++;
                        iov_pos = 0ULL;
                    }
                }
                continue;
            }

            /* P1-3 smooth sliding-window sub-wave refill (keeps UASP pinned at QD = 24..28!):
             * Submit min(rem_chunks, USB_PIN_QD_CAP - inflight) immediately whenever >= min(rem_chunks, 4)
             * free slots exist; otherwise reap ONLY (min_batch - free_slots) <= 4 oldest events so QD
             * never oscillates down to 16 waiting for a full 12-chunk frame wave! */
            uint32_t free_slots = (ring->inflight < USB_PIN_QD_CAP)
                                      ? (USB_PIN_QD_CAP - ring->inflight)
                                      : 0u;
            uint32_t min_batch  = (rem_chunks < USB_PIN_SUBWAVE_MIN) ? rem_chunks : USB_PIN_SUBWAVE_MIN;
            if (free_slots < min_batch) {
                uint32_t need = min_batch - free_slots;
                if (usb_pin_reap_locked(rm_idx, need, st) < 0 || ring->latched_err != 0) {
                    io_err = 1;
                    saw_enodev = (ring->latched_err == 2 || usb_cmn_is_hw_disconnected(st)) ? 1 : 0;
                    break;
                }
                free_slots = (ring->inflight < USB_PIN_QD_CAP)
                                 ? (USB_PIN_QD_CAP - ring->inflight)
                                 : 0u;
            }
            uint32_t n_wave = (rem_chunks < free_slots) ? rem_chunks : free_slots;
            if (n_wave == 0u) {
                io_err = 1;
                break;
            }

            /* Reserve n_wave free slots from ~ring->slot_mask (guaranteed >= n_wave free!) */
            uint32_t wave_slots[USB_PIN_QD_CAP];
            uint32_t reserved_mask = ring->slot_mask;
            for (uint32_t w = 0u; w < n_wave; w++) {
                while (iov_pos >= iov[iov_idx].iov_len) {
                    iov_idx++;
                    iov_pos = 0ULL;
                }
                uint64_t rem  = iov[iov_idx].iov_len - iov_pos;
                uint64_t take = (rem > USB_AIO_CHUNK_BYTES) ? USB_AIO_CHUNK_BYTES : rem;

                uint32_t free_mask = ~reserved_mask;
                uint32_t cur  = ring->alloc_cursor & 31u;
                uint32_t hi   = free_mask & (~0u << cur);
                uint32_t slot = hi ? (uint32_t)__builtin_ctz(hi) : (uint32_t)__builtin_ctz(free_mask);
                ring->alloc_cursor = (slot + 1u) & 31u;
                reserved_mask |= (1u << slot);
                wave_slots[w] = slot;

                uint16_t gen = (uint16_t)(ring->next_gen + 1u);
                if (gen == 0u) gen = 1u;
                ring->next_gen = gen;
                ring->slot_gen[slot] = gen;

                usb_iocb_t *cb     = &ring->iocbs[slot];
                cb->aio_data       = ((uint64_t)gen << 32) | (uint64_t)slot;
                cb->aio_key        = 0u;
                cb->aio_reserved1  = 0u;
                cb->aio_lio_opcode = USB_IOCB_CMD_PWRITE;
                cb->aio_reqprio    = 0;
                cb->aio_fildes     = (uint32_t)fd;
                cb->aio_buf        = (uint64_t)((uintptr_t)iov[iov_idx].iov_base + iov_pos);
                cb->aio_nbytes     = take;
                cb->aio_offset     = (int64_t)cur_off;
                cb->aio_reserved2  = 0ULL;
                cb->aio_flags      = 0u;
                cb->aio_resfd      = 0u;
                ring->ptrs[w]      = cb;

                cur_off += take;
                iov_pos += take;
                if (iov_pos >= iov[iov_idx].iov_len) {
                    iov_idx++;
                    iov_pos = 0ULL;
                }
            }

            uint32_t submitted = 0u;
            while (submitted < n_wave) {
                long want = (long)(n_wave - submitted);
                long s_rc = raw_syscall4(SYS_io_submit, (long)aio_ctx,
                                         want, (long)(uintptr_t)&ring->ptrs[submitted], 0L);
                if (s_rc > 0L) {
                    if (s_rc > want) s_rc = want;
                    for (long j = 0L; j < s_rc; j++) {
                        uint32_t slot = wave_slots[submitted + (uint32_t)j];
                        ring->slot_mask |= (1u << slot);
                        ring->inflight++;
                    }
                    __atomic_store_n(&g_usb_pin_inflight[rm_idx], ring->inflight, __ATOMIC_RELEASE);
                    submitted += (uint32_t)s_rc;
                    continue;
                }
                if (s_rc == -(long)USB_ERRNO_EINTR) {
                    continue;
                }
                if (s_rc == -(long)USB_ERRNO_EAGAIN && ring->inflight > 0u) {
                    if (usb_pin_reap_locked(rm_idx, 1u, st) < 0 || ring->latched_err != 0) {
                        io_err = 1;
                        saw_enodev = (ring->latched_err == 2 || usb_cmn_is_hw_disconnected(st)) ? 1 : 0;
                        break;
                    }
                    continue;
                }
                if (s_rc == -(long)USB_ERRNO_ENODEV || usb_cmn_is_hw_disconnected(st)) {
                    ring->latched_err = 2;
                    saw_enodev = 1;
                    io_err = 1;
                } else {
                    fallback_pwrite = 1;
                }
                break;
            }

            if (!io_err && submitted < n_wave) {
                for (uint32_t m = submitted; m < n_wave; m++) {
                    if (usb_sync_pwrite_iocb(ring->ptrs[m], fd, st, &saw_enodev) != 0) {
                        ring->latched_err = saw_enodev ? 2 : 1;
                        io_err = 1;
                        break;
                    }
                }
            }
        }
    } else {
        /* === TIER 2: Non-Pinned Sync Batched AIO (QD <= 32, full drain barrier first!) === */
        if (ring->inflight > 0u) {
            if (usb_pin_drain_all_locked(rm_idx, st) < 0 ||
                ring->inflight > 0u ||
                ring->latched_err == 2) {
                saw_enodev = (ring->latched_err == 2 || usb_cmn_is_hw_disconnected(st)) ? 1 : 0;
                io_err = 1;
            }
        }

        while (iov_idx < iovcnt && !io_err) {
            if (usb_cmn_is_hw_disconnected(st)) {
                saw_enodev = 1;
                io_err = 1;
                break;
            }

            uint32_t n_iocb = 0u;
            while (iov_idx < iovcnt && n_iocb < USB_PIN_MAX_SLOTS) {
                uint64_t rem = iov[iov_idx].iov_len - iov_pos;
                if (rem == 0ULL) {
                    iov_idx++;
                    iov_pos = 0ULL;
                    continue;
                }
                uint64_t take = (rem > USB_AIO_CHUNK_BYTES) ? USB_AIO_CHUNK_BYTES : rem;
                usb_iocb_t *cb     = &ring->iocbs[n_iocb];
                cb->aio_data       = (uint64_t)n_iocb;
                cb->aio_key        = 0u;
                cb->aio_reserved1  = 0u;
                cb->aio_lio_opcode = USB_IOCB_CMD_PWRITE;
                cb->aio_reqprio    = 0;
                cb->aio_fildes     = (uint32_t)fd;
                cb->aio_buf        = (uint64_t)((uintptr_t)iov[iov_idx].iov_base + iov_pos);
                cb->aio_nbytes     = take;
                cb->aio_offset     = (int64_t)cur_off;
                cb->aio_reserved2  = 0ULL;
                cb->aio_flags      = 0u;
                cb->aio_resfd      = 0u;
                ring->ptrs[n_iocb] = cb;
                n_iocb++;

                cur_off += take;
                iov_pos += take;
                if (iov_pos >= iov[iov_idx].iov_len) {
                    iov_idx++;
                    iov_pos = 0ULL;
                }
            }
            if (n_iocb == 0u) {
                break;
            }

            uint32_t submitted    = 0u;
            uint32_t reaped       = 0u;
            uint32_t reaped_mask  = 0u;
            uint32_t rescue_mask  = 0u;
            int      reap_aborted = 0;

            if (!fallback_pwrite) {
                uint32_t zero_ticks = 0u;
                while (submitted < n_iocb) {
                    long want = (long)(n_iocb - submitted);
                    long s_rc = raw_syscall4(SYS_io_submit, (long)aio_ctx,
                                             want, (long)(uintptr_t)&ring->ptrs[submitted], 0L);
                    if (s_rc > 0L) {
                        if (s_rc > want) s_rc = want;
                        submitted += (uint32_t)s_rc;
                        zero_ticks = 0u;
                        continue;
                    }
                    if (s_rc == -(long)USB_ERRNO_EINTR) {
                        continue;
                    }
                    if (s_rc == -(long)USB_ERRNO_EAGAIN && reaped < submitted) {
                        long inflight = (long)(submitted - reaped);
                        usb_timespec_t ts;
                        ts.tv_sec  = 0;
                        ts.tv_nsec = USB_PIN_REAP_TMO_NS;
                        long g_rc = raw_syscall6(SYS_io_getevents, (long)aio_ctx, 1L,
                                                 inflight, (long)(uintptr_t)ring->events,
                                                 (long)(uintptr_t)&ts, 0L);
                        if (g_rc > 0L) {
                            if (g_rc > inflight) g_rc = inflight;
                            zero_ticks = 0u;
                            usb_aio_process_sync_events(ring, n_iocb, g_rc, st,
                                                        &reaped_mask, &rescue_mask,
                                                        &saw_enodev, &io_err);
                            reaped += (uint32_t)g_rc;
                            if (!io_err) continue;
                            break;
                        }
                        if (g_rc == 0L) {
                            zero_ticks++;
                            if (usb_cmn_is_hw_disconnected(st)) {
                                saw_enodev = 1;
                                io_err = 1;
                                reap_aborted = 1;
                                break;
                            }
                            if (zero_ticks >= USB_PIN_UNPLUG_TICKS) {
                                io_err = 1;
                                reap_aborted = 1;
                                break;
                            }
                            continue;
                        }
                        if (g_rc == -(long)USB_ERRNO_EINTR) {
                            continue;
                        }
                        if (g_rc == -(long)USB_ERRNO_ENODEV || usb_cmn_is_hw_disconnected(st)) {
                            saw_enodev = 1;
                        }
                        io_err = 1;
                        reap_aborted = 1;
                        break;
                    }
                    if (s_rc == -(long)USB_ERRNO_ENODEV || usb_cmn_is_hw_disconnected(st)) {
                        saw_enodev = 1;
                        io_err = 1;
                    } else {
                        fallback_pwrite = 1;
                    }
                    break;
                }

                /* Reap ALL already-submitted sync iocbs with bounded 50 ms timeout (NEVER NULL!) */
                zero_ticks = 0u;
                while (!reap_aborted && reaped < submitted) {
                    long need = (long)(submitted - reaped);
                    usb_timespec_t ts;
                    ts.tv_sec  = 0;
                    ts.tv_nsec = USB_PIN_REAP_TMO_NS;
                    long g_rc = raw_syscall6(SYS_io_getevents, (long)aio_ctx, need, need,
                                             (long)(uintptr_t)ring->events,
                                             (long)(uintptr_t)&ts, 0L);
                    if (g_rc > 0L) {
                        if (g_rc > need) g_rc = need;
                        zero_ticks = 0u;
                        usb_aio_process_sync_events(ring, n_iocb, g_rc, st,
                                                    &reaped_mask, &rescue_mask,
                                                    &saw_enodev, &io_err);
                        reaped += (uint32_t)g_rc;
                        continue;
                    }
                    if (g_rc == 0L) {
                        zero_ticks++;
                        if (usb_cmn_is_hw_disconnected(st)) {
                            saw_enodev = 1;
                            io_err = 1;
                            break;
                        }
                        if (zero_ticks >= USB_PIN_UNPLUG_TICKS) {
                            io_err = 1;
                            break;
                        }
                        continue;
                    }
                    if (g_rc == -(long)USB_ERRNO_EINTR) {
                        continue;
                    }
                    if (g_rc == -(long)USB_ERRNO_ENODEV || usb_cmn_is_hw_disconnected(st)) {
                        saw_enodev = 1;
                    }
                    io_err = 1;
                    break;
                }

                /* [H11] Never abandon live kernel AIO requests or stale completions in aio_ctx!
                 * Attempt io_cancel on each un-reaped iocb + 1 non-blocking reap; if any iocb
                 * remains in-flight, detach g_usb_aio_ctx[rm_idx] = 0 and call SYS_io_destroy()
                 * after releasing usb_aio_lock so Linux waits for DMA completion on caller buffers
                 * (zero DMA-after-free) and eliminates stale completion poisoning on next writev. */
                if (reaped < submitted) {
                    for (uint32_t m = 0u; m < submitted; m++) {
                        if ((reaped_mask & (1u << m)) == 0u) {
                            usb_io_event_t cancel_ev;
                            long c_rc = raw_syscall4(SYS_io_cancel, (long)aio_ctx,
                                                     (long)(uintptr_t)&ring->iocbs[m],
                                                     (long)(uintptr_t)&cancel_ev, 0L);
                            if (c_rc == 0L) {
                                reaped_mask |= (1u << m);
                                reaped++;
                            }
                        }
                    }
                    if (reaped < submitted) {
                        usb_timespec_t zts;
                        zts.tv_sec  = 0;
                        zts.tv_nsec = 0;
                        long need = (long)(submitted - reaped);
                        long g_rc = raw_syscall6(SYS_io_getevents, (long)aio_ctx, 0L, need,
                                                 (long)(uintptr_t)ring->events,
                                                 (long)(uintptr_t)&zts, 0L);
                        if (g_rc > 0L) {
                            if (g_rc > need) g_rc = need;
                            usb_aio_process_sync_events(ring, n_iocb, g_rc, st,
                                                        &reaped_mask, &rescue_mask,
                                                        &saw_enodev, &io_err);
                            reaped += (uint32_t)g_rc;
                        }
                    }
                    if (reaped < submitted) {
                        abandoned_ctx = __atomic_exchange_n(&g_usb_aio_ctx[rm_idx], 0ULL,
                                                            __ATOMIC_ACQ_REL);
                        ring->slot_mask = 0u;
                        ring->inflight  = 0u;
                        __atomic_store_n(&g_usb_pin_inflight[rm_idx], 0u, __ATOMIC_RELEASE);
                        io_err = 1;
                        break;
                    }
                }
            }

            /* Rescue any short/failed reaped iocbs via zero-copy synchronous SYS_pwrite64 */
            if (!io_err && rescue_mask != 0u) {
                for (uint32_t m = 0u; m < submitted; m++) {
                    if ((rescue_mask & (1u << m)) != 0u) {
                        if (usb_sync_pwrite_iocb(&ring->iocbs[m], fd, st, &saw_enodev) != 0) {
                            io_err = 1;
                            break;
                        }
                    }
                }
            }

            /* Fallback SYS_pwrite64 for any unsubmitted iocbs [submitted .. n_iocb - 1] */
            if (!io_err && submitted < n_iocb) {
                for (uint32_t m = submitted; m < n_iocb; m++) {
                    if (usb_sync_pwrite_iocb(&ring->iocbs[m], fd, st, &saw_enodev) != 0) {
                        io_err = 1;
                        break;
                    }
                }
            }
        }
    }

    usb_aio_unlock(rm_idx);

    if (abandoned_ctx != 0ULL) {
        /* Blocks in kernel until in-flight O_DIRECT DMA completes on caller buffers
         * (zero DMA-after-free) and destroys the poisoned ring. Executed unlocked so
         * usb_cmn_release / concurrent threads never deadlock on g_usb_aio_lock. */
        (void)raw_syscall4(SYS_io_destroy, (long)abandoned_ctx, 0L, 0L, 0L);
    }

    if (io_err) {
        usb_cmn_updatestatus(devctrl, 1u);
        if (saw_enodev || usb_cmn_is_hw_disconnected(st) ||
            ((*(uint32_t *)(dev + 0xa4) & 2u) != 0u)) {
            return MCMN_ERR_MEDIA_REMOVED;
        }
        return MCMN_ERR_IO;
    }
    return MCMN_OK;
}

static void usb_cmn_reset_pg_tables(uint8_t *dev)
{
    *(uint32_t *)(dev + 0x67c) = 0u;
    *(uint32_t *)(dev + 0x678) = 8u;
    zero_mem(dev + 0x1b8, 0x100u); /* writeRangeInfo[0..7] */
    zero_mem(dev + 0x5b8, 0xc0u);  /* dirEntrySlot[0..7] */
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

    if (cmd == 4u) {
        /* StartRecording (PGEnter): enable per-call flush coalescing during PG stream */
        *(uint32_t *)(dev + 0x67c) = 1u;
        return MCMN_OK;
    }
    if (cmd == 5u || cmd == 7u || cmd == 9u) {
        /* StopRecording (5) / Suspend (7) / DiscardRecording (9) (PGExit):
         * clear pg_mode, drain ALL in-flight pinned AIO, and physically commit SSD cache via fsync_plt! */
        *(uint32_t *)(dev + 0x67c) = 0u;
        volatile usb_ssd_state_t *st = usb_cmn_get_state();
        int32_t drc = usb_cmn_drain_slot(usb_cmn_dev_rm_idx(devctrl), 0, st);
        int32_t fd = *(int32_t *)(dev + 0x98);
        if (fd >= 0 && drc != -2 && !usb_cmn_is_hw_disconnected(st)) {
            if (drc < 0 || fsync_plt(fd) < 0) {
                /* mcmn_drv_default_pg_ctl skips 0x22604 when pg_ctl_impl returns non-zero;
                 * reset PG slot tables explicitly so VPG state stays clean on error. */
                usb_cmn_reset_pg_tables(dev);
                return MCMN_ERR_FLUSH;
            }
        }
        return MCMN_OK;
    }
    if (cmd == 8u) {
        /* GetPGState: arg is uint32_t *out_state (0=idle, 1=recording, 2=suspended) */
        if (!arg) return MCMN_ERR_INVALID_PARAM;
        *(uint32_t *)arg = (*(uint32_t *)(dev + 0x67c) != 0u) ? 1u : 0u;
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
    /* cmd 0 (AllocDirEntRange), 1 (ReleaseDirEntryRange), 3 (ReleaseWriteRange) */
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

    /* Drain any in-flight pinned AIO before resetting PG mode/tables */
    (void)usb_cmn_drain_slot(usb_cmn_dev_rm_idx(devctrl), 0, usb_cmn_get_state());

    /* Clear PG runtime fields info+0x98..+0xcf, PG slot tables, and callback */
    zero_mem(info + 0x98, 0x38u);
    usb_cmn_reset_pg_tables(dev);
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
        *(uint32_t *)(info + 0xc8) = 4u;                    /* max write streams (4 x 128M = 512M window) */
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
    volatile usb_ssd_state_t *st = usb_cmn_get_state();

    *(uint32_t *)(dev + 0x67c) = 0u;

    /* Drain ALL in-flight pinned AIO & clear pin range BEFORE fsync/close/io_destroy! */
    int32_t drc = usb_cmn_drain_slot(rm_idx, 1, st);

    int32_t fd = *(int32_t *)(dev + 0x98);
    /* Hot-unplug hardening: only fsync when SSD is still physically attached
     * (clean eject/disable/slot-switch/suspend); skip blocking fsync on dead SCSI device! */
    if (fd >= 0 && drc != -2 && !usb_cmn_is_hw_disconnected(st)) {
        (void)fsync_plt(fd);
    }
    if (*(void **)(dev + 0x6c8) != (void *)0) {
        mcmn_drv_default_cleanup_async(devctrl);
    }

    uint32_t rc = mcmn_drv_default_release(devctrl);

    if (rm_idx <= 2u && dec_u32_clamped_hit_zero(&g_usb_open_cnt[rm_idx])) {
        /* Destroy persistent per-slot Linux AIO context ONLY when open_cnt hits 0.
         * Serialized via leaf-ordered usb_aio_lock so SYS_io_destroy never races writev. */
        usb_aio_lock(rm_idx);
        uint64_t ctx = __atomic_exchange_n(&g_usb_aio_ctx[rm_idx], 0ULL, __ATOMIC_ACQ_REL);
        __atomic_store_n(&g_usb_pin_ring[rm_idx].pin_base, 0ULL, __ATOMIC_RELEASE);
        __atomic_store_n(&g_usb_pin_ring[rm_idx].pin_end,  0ULL, __ATOMIC_RELEASE);
        g_usb_pin_ring[rm_idx].slot_mask   = 0u;
        g_usb_pin_ring[rm_idx].inflight    = 0u;
        g_usb_pin_ring[rm_idx].latched_err = 0;
        __atomic_store_n(&g_usb_pin_inflight[rm_idx], 0u, __ATOMIC_RELEASE);
        usb_aio_unlock(rm_idx);

        if (ctx != 0ULL) {
            (void)raw_syscall4(SYS_io_destroy, (long)ctx, 0L, 0L, 0L);
        }
    }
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

    /* Ensure persistent per-slot Linux AIO context (32 events) for zero-copy usb_cmn_writev */
    if (__atomic_load_n(&g_usb_aio_ctx[rm_idx], __ATOMIC_ACQUIRE) == 0ULL) {
        uint64_t new_ctx = 0ULL;
        long aio_rc = raw_syscall4(SYS_io_setup, USB_AIO_RING_EVENTS,
                                   (long)(uintptr_t)&new_ctx, 0L, 0L);
        if (aio_rc == 0L && new_ctx != 0ULL) {
            uint64_t expected = 0ULL;
            if (!__atomic_compare_exchange_n(&g_usb_aio_ctx[rm_idx], &expected, new_ctx, 0,
                                             __ATOMIC_RELEASE, __ATOMIC_ACQUIRE)) {
                (void)raw_syscall4(SYS_io_destroy, (long)new_ctx, 0L, 0L, 0L);
            }
        }
    }

    *(uint32_t *)(dev + 0x6c4) = USB_MAX_IO_BYTES; /* 16 MiB max single I/O (unsplit 12M DNG / 16M writes) */
    *(void **)(dev + 0x6d8) = (void *)&usb_cmn_release;
    *(void **)(dev + 0x6e8) = (void *)&usb_cmn_updatestatus;
    *(void **)(dev + 0x6f8) = (void *)&usb_cmn_readv;
    *(void **)(dev + 0x708) = (void *)&usb_cmn_writev;
    *(void **)(dev + 0x718) = (void *)&usb_cmn_flush;
    *(void **)(dev + 0x750) = (void *)&usb_cmn_suspend;
    *(void **)(dev + 0x770) = (void *)0;
    *(void **)(dev + 0x798) = (void *)&usb_cmn_discard;
    if (*(void **)(dev + 0x6c8) != (void *)0) {
        *(void **)(dev + 0x7b8) = (void *)&usb_cmn_areadv;
        *(void **)(dev + 0x7c8) = (void *)&usb_cmn_awritev;
        *(void **)(dev + 0x7d8) = (void *)&usb_cmn_aflush;
    }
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

/* Hooked mcmn_drv_default_updatepginfo_write (0x239c0):
 * Stock Sony VPG accounting calls sub_22604 (str wzr, [dev, #0x67c] + wipe writeRangeInfo /
 * dirEntrySlot) on ANY non-RU-multiple (sector_cnt % 4096 != 0) or overlapping/non-sequential
 * write inside an active 128 MiB VPG stream — which on a virtual USB-SSD slot silently kills
 * UPIN Tier-1 async & re-enables blocking fsync_plt(fd) on every frame.
 *
 * Non-USB slots (physical CFexpress/SD) forward 100% untouched to orig_updatepginfo_write.
 * Owned USB-SSD slots safely record dirEntrySlot & advance/retire matching writeRangeInfo
 * entries under dev+0x188 without EVER calling 0x22604 or clearing dev+0x67c. */
__attribute__((visibility("default")))
void usb_cmn_updatepginfo_write_hook(void *devctrl, uint64_t lba, uint64_t sector_cnt)
{
    if (!devctrl) {
        orig_updatepginfo_write(devctrl, lba, sector_cnt);
        return;
    }
    uint8_t *dev = (uint8_t *)devctrl;
    uint32_t rm_idx = usb_cmn_dev_rm_idx(devctrl);
    int owned_usb = (rm_idx <= 2u &&
                     *(void **)(dev + 0x708) == (void *)&usb_cmn_writev &&
                     (g_usb_mounted[rm_idx] != 0u ||
                      __atomic_load_n(&g_usb_open_cnt[rm_idx], __ATOMIC_ACQUIRE) > 0u));
    if (!owned_usb) {
        orig_updatepginfo_write(devctrl, lba, sector_cnt);
        return;
    }

    if (*(uint32_t *)(dev + 0x138) == 0u) {
        return;
    }

    (void)pthread_mutex_lock_plt(dev + 0x188);

    /* Record pending dirEntrySlot if armed (matches stock 0x239fc..0x23a64) */
    uint32_t dir_slot = *(uint32_t *)(dev + 0x678);
    if (dir_slot < 8u) {
        uint8_t *de = dev + 0x5b8 + (uint64_t)dir_slot * 0x18u;
        *(uint32_t *)(de + 0x00) = 2u;
        *(uint64_t *)(de + 0x08) = lba;
        *(uint64_t *)(de + 0x10) = sector_cnt;
        *(uint32_t *)(dev + 0x678) = 8u;
    }

    /* Clamp against info.min_lba (dev + 0x158, matches stock 0x23a68..0x23a84) */
    uint64_t min_lba = *(uint64_t *)(dev + 0x158);
    if (lba < min_lba) {
        uint64_t skip = min_lba - lba;
        if (sector_cnt <= skip) {
            (void)pthread_mutex_unlock_plt(dev + 0x188);
            return;
        }
        sector_cnt -= skip;
        lba = min_lba;
    }
    if (sector_cnt == 0ULL) {
        (void)pthread_mutex_unlock_plt(dev + 0x188);
        return;
    }

    uint64_t wr_end = (sector_cnt > (UINT64_MAX - lba)) ? UINT64_MAX : (lba + sector_cnt);
    uint32_t max_streams = *(uint32_t *)(dev + 0x168);
    if (max_streams > 8u) max_streams = 8u;

    for (uint32_t i = 0u; i < max_streams; i++) {
        uint8_t *slot = dev + 0x1b8 + (uint64_t)i * 0x20u;
        if (*(uint32_t *)(slot + 0x00) != 2u) {
            continue;
        }
        uint64_t s_start = *(uint64_t *)(slot + 0x08);
        uint64_t s_cnt   = *(uint64_t *)(slot + 0x10);
        if (s_cnt == 0ULL) {
            continue;
        }
        uint64_t s_end = (s_cnt > (UINT64_MAX - s_start)) ? UINT64_MAX : (s_start + s_cnt);
        if (lba < s_end && wr_end > s_start) {
            if (wr_end >= s_end) {
                /* Retire completed 128 MiB VPG stream so AllocWriteRange never returns BUSY */
                *(uint32_t *)(slot + 0x00) = 0u;
                *(uint64_t *)(slot + 0x08) = 0ULL;
                *(uint64_t *)(slot + 0x10) = 0ULL;
                *(uint64_t *)(slot + 0x18) = 0ULL;
            } else {
                uint64_t s_cur = *(uint64_t *)(slot + 0x18);
                if (wr_end > s_cur) {
                    *(uint64_t *)(slot + 0x18) = wr_end;
                }
            }
        }
    }

    (void)pthread_mutex_unlock_plt(dev + 0x188);
}

/* Fixed-offset .text.upin_abi dispatch table placed FIRST at VA 0x80200 by build_stage1b.py.
 * Resolved from appFw.so via dlsym("mcmn_drv_rm_open") - 0x3ba78 + ELF e_phoff==0x70000 guard.
 * Pure ARMv8.0 executable instructions (0 relocs in final .so, 0 LSE, 0 non-insn words in .text). */
__asm__(
    ".section .text.upin_abi, \"ax\", @progbits\n"
    ".align 2\n"
    ".globl upin_abi_base\n"
    ".type upin_abi_base, %function\n"
    "upin_abi_base:\n"
    "  b usb_cmn_dng_pin_ctl\n"      /* +0x00 (VA 0x80200): int32_t (u32 rm_idx, const void *base, uint64_t size) */
    "  b usb_cmn_dng_wait_buf\n"     /* +0x04 (VA 0x80204): int32_t (u32 rm_idx, const void *ptr,  uint64_t len)  */
    "  b usb_cmn_dng_poll_buf\n"     /* +0x08 (VA 0x80208): int32_t (u32 rm_idx, const void *ptr,  uint64_t len)  */
    "  movz w0, #0x5055\n"           /* +0x0c (VA 0x8020c): 0x528a0aa0 ('U','P') */
    "  movk w0, #0x4e49, lsl #16\n"  /* +0x10 (VA 0x80210): 0x72a9c920 ('I','N') -> 0x4E495055 ("UPIN") */
    "  ret\n"                        /* +0x14 (VA 0x80214): 0xd65f03c0 */
    ".size upin_abi_base, . - upin_abi_base\n"
);

/* Stock entry trampolines (exact 1st stock instruction + branch to stock+4) */
__asm__(
    ".section .text.trampolines, \"ax\", @progbits\n"
    ".align 2\n"
    ".globl orig_rm_mount\n"
    ".type orig_rm_mount, %function\n"
    "orig_rm_mount:\n"
    "  stp x29, x30, [sp, #-0x60]!\n"
    "  b stock_rm_mount_cont\n"
    ".size orig_rm_mount, . - orig_rm_mount\n"
    ".globl orig_rm_open\n"
    ".type orig_rm_open, %function\n"
    "orig_rm_open:\n"
    "  ldr x1, [x0, #0x80]\n"
    "  b stock_rm_open_cont\n"
    ".size orig_rm_open, . - orig_rm_open\n"
    ".globl orig_rm_reject\n"
    ".type orig_rm_reject, %function\n"
    "orig_rm_reject:\n"
    "  stp x29, x30, [sp, #-0x50]!\n"
    "  b stock_rm_reject_cont\n"
    ".size orig_rm_reject, . - orig_rm_reject\n"
    ".globl orig_updatepginfo_write\n"
    ".type orig_updatepginfo_write, %function\n"
    "orig_updatepginfo_write:\n"
    "  stp x29, x30, [sp, #-0x60]!\n"
    "  b stock_updatepginfo_write_cont\n"
    ".size orig_updatepginfo_write, . - orig_updatepginfo_write\n"
);
