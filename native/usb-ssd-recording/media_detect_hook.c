/* Milestone 1B: libInfraMediaDetect.so dual-slot USB-C SSD hotplug proxy hooks.
 *
 * Compiled freestanding PIC (-fpie -mgeneral-regs-only -mno-outline-atomics) and
 * injected into an appended RX/RW PT_LOAD pair of A7M4 6.02 libInfraMediaDetect.so.
 *
 * Zero extra threads! Reuses InfraMediaDetectThreadBase::Main()'s built-in cyclic
 * timer loop (this->m_cycle_time @ +0x70 -> virtual CyclicHander @ 0xc4a0),
 * so every attach / detach / slot-switch runs synchronously on
 * InfraMediaDetectThreadRM's own thread with zero mutex races.
 *
 * v6.71 idle power: Main() @ 0x00d064 reloads m_cycle_time on EVERY loop iteration
 * (0x00d0f4: ldr w1, [x19, #0x70] right before the timed queue wait), so the cyclic
 * period is retuned dynamically after every hook tick:
 *   - 100 ms (10 Hz) whenever USB SSD recording is enabled, a USB SSD is online, a
 *     takeover overlay is applied, or a 300 ms settle / open-count wait is pending;
 *   - 1000 ms (1 Hz) when USB硬盘外录 = 关 and nothing is applied (was a constant
 *     10 Hz). Stock (0xffffffff = infinite) is NOT used, so OFF->ON is still noticed
 *     within <= 1 s without any cross-thread message. Settle/open-wait tick counts stay
 *     in 100 ms units because they only run while the 100 ms period is selected.
 *
 * Hooks:
 *   - InfraMediaDetectThreadRM::ThreadInit           (0x00e9a4)
 *   - InfraMediaDetectThreadRM::ParseInternalMessage (0x010a00)
 *   - InfraMediaDetectThreadRM::Update               (0x00fbf8)
 *   - InfraMediaDetectThreadBase::CyclicHander       (0x00c4a0)
 */
#include <stdint.h>
#include "usb_ssd_proto.h"

#define SYS_openat 56L
#define SYS_close  57L
#define SYS_fstat  80L
#define SYS_munmap 215L
#define SYS_mmap   222L

#define AT_FDCWD_VAL   (-100L)
#define O_RDONLY_VAL   0x00000
#define O_CLOEXEC_VAL  0x80000
#define PROT_READ_VAL  1L
#define MAP_SHARED_VAL 1L

/* Offsets in InfraMediaDetectThreadRM (verified in A7M4 6.02 libInfraMediaDetect.so) */
#define OFF_CYCLE_TIME      0x070u /* uint32_t m_cycle_time (ms) */
#define OFF_MEDIAINFO_BASE  0x108u /* 3 x 0x70-byte MediaInfo slots */
#define MEDIAINFO_STRIDE    0x070u
#define MI_OFF_VALID        0x008u /* uint8_t  enabled */
#define MI_OFF_RM_BITMASK   0x014u /* uint32_t rm_port_bitmask (Slot 1 = 0x5 CFe+SD1, Slot 2 = 0x2 SD2) */
#define OFF_RMDATA_BASE     0x258u /* 3 x 0x18-byte RMDATAInfo entries */
#define RMDATA_STRIDE       0x018u
/* Within each RMDATAInfo entry:
 *   +0x0c: uint32_t prev4 (previous {enabled, hold, port_state, seq})
 *   +0x10: uint8_t  enabled
 *   +0x11: uint8_t  hold
 *   +0x12: uint8_t  port_state (1=IN, 0=OUT)
 *   +0x13: uint8_t  change_seq (0..15)
 *   +0x14: uint32_t extra_status
 */
#define RM_OFF_PREV4    0x0cu
#define RM_OFF_CUR4     0x10u
#define RM_OFF_EXTRA4   0x14u

/* Non-blocking settle delay between OUT and IN on same slot (3 x 100 ms = 300 ms) */
#define USB_DET_SETTLE_TICKS        3u
/* Max extra cyclic ticks waiting for active_open_count == 0 after pulsing OUT (50 x 100 ms = 5 s) */
#define USB_DET_OPEN_WAIT_MAX_TICKS 50u
/* v6.71: dynamic InfraMediaDetectThreadRM cyclic period (ms) */
#define USB_DET_CYCLE_ACTIVE_MS     100u
#define USB_DET_CYCLE_IDLE_MS       1000u

typedef struct {
    uint32_t prev4;
    uint32_t cur4;
    uint32_t extra4;
} rm_snap_t;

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

/* Stock entry trampolines defined in inline asm below */
extern void     orig_thread_init(void *self);
extern uint32_t orig_parse_msg(void *self, uint32_t msg_id, void *obj_msg);
extern void     orig_update(void *self);

/* Zero-initialized .bss state in our appended RW segment */
static volatile const usb_ssd_state_t *g_state;
static void     *g_rm_thread;
static uint8_t   g_in_phys_msg;
static uint8_t   g_updated_in_msg;
static uint8_t   g_in_usb_sync;
static uint8_t   g_phys_captured;  /* bitmask of captured physical rm_data entries (bits 0..2) */
static uint8_t   g_applied_active; /* 0=pass-through, 1=g_applied_mask overlaid */
static uint8_t   g_applied_rm;     /* primary rm_idx driven with want_online (1 or 2) */
static uint8_t   g_applied_mask;   /* full MediaInfo rm_port_bitmask (Slot 1 = 0x5, Slot 2 = 0x2) */
static uint8_t   g_applied_online;  /* 0 or 1 */
static uint8_t   g_settle_ticks;    /* remaining 100 ms cyclic ticks before next OUT->IN edge */
static uint8_t   g_open_wait_ticks; /* elapsed 100 ms cyclic ticks waiting for active_open_count==0 */
static uint32_t  g_applied_gen;
static uint8_t   g_usb_seq[3];
static rm_snap_t g_phys_rm[3];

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

static inline uint8_t *rm_entry_ptr(void *self, uint32_t rm_idx)
{
    return (uint8_t *)self + OFF_RMDATA_BASE + rm_idx * RMDATA_STRIDE;
}

/* Resolve the complete MediaInfo rm_port_bitmask owning `rm_idx`.
 * On A7M4, Slot 1 (CFexpress + SD1 combo) merges m_rm_data[0] (CFe/NVMe) AND
 * m_rm_data[2] (SD1) into one MediaInfo with bitmask 0x5; Slot 2 (SD2) has 0x2. */
static uint8_t slot_rm_mask(void *self, uint32_t rm_idx)
{
    if (rm_idx > 2u) return 0u;
    uint32_t bit = 1u << rm_idx;
    for (uint32_t i = 0u; i < 3u; i++) {
        uint8_t *mi = (uint8_t *)self + OFF_MEDIAINFO_BASE + i * MEDIAINFO_STRIDE;
        if (*(uint8_t *)(mi + MI_OFF_VALID) != 0u) {
            uint32_t mask = *(uint32_t *)(mi + MI_OFF_RM_BITMASK) & 0x7u;
            if (mask & bit) {
                return (uint8_t)mask;
            }
        }
    }
    /* Verified A7M4 fallback before MediaInfo is populated */
    return (rm_idx == USB_SSD_RM_INDEX_SLOT1) ? 0x5u : (uint8_t)bit;
}

static void capture_slot_phys(void *self, uint32_t rm_idx)
{
    uint8_t *e = rm_entry_ptr(self, rm_idx);
    g_phys_rm[rm_idx].prev4  = *(uint32_t *)(e + RM_OFF_PREV4);
    g_phys_rm[rm_idx].cur4   = *(uint32_t *)(e + RM_OFF_CUR4);
    g_phys_rm[rm_idx].extra4 = *(uint32_t *)(e + RM_OFF_EXTRA4);
    g_phys_captured |= (uint8_t)(1u << rm_idx);
}

static void capture_all_phys(void *self)
{
    for (uint32_t i = 0; i < 3u; i++) {
        capture_slot_phys(self, i);
    }
}

static void capture_mask_phys_if_needed(void *self, uint8_t mask)
{
    for (uint32_t k = 0u; k < 3u; k++) {
        if ((mask & (uint8_t)(1u << k)) && !(g_phys_captured & (uint8_t)(1u << k))) {
            capture_slot_phys(self, k);
        }
    }
}

static void write_usb_overlay(void *self, uint32_t rm_idx, uint8_t online, int bump_seq)
{
    uint8_t *e = rm_entry_ptr(self, rm_idx);
    uint32_t old_cur = *(uint32_t *)(e + RM_OFF_CUR4);
    if (bump_seq) {
        g_usb_seq[rm_idx] = (uint8_t)((g_usb_seq[rm_idx] + 1u) & 0x0fu);
    }
    uint32_t new_cur = 1u /* enabled */
                     | ((uint32_t)(online ? 1u : 0u) << 16)
                     | ((uint32_t)g_usb_seq[rm_idx] << 24);
    *(uint32_t *)(e + RM_OFF_PREV4)  = old_cur;
    *(uint32_t *)(e + RM_OFF_CUR4)   = new_cur;
    *(uint32_t *)(e + RM_OFF_EXTRA4) = 0u;
}

/* Overlay ALL ports in `mask`: primary_rm gets `online` (0 or 1), while any sibling
 * combo port (e.g. m_rm_data[0] CFexpress when taking over Slot 1) is forced OUT (0)
 * so InfraMediaDetectThreadRM::Update() never stops early on a parked physical card. */
static void write_usb_mask_overlay(void *self, uint8_t mask, uint32_t primary_rm,
                                   uint8_t online, int bump_seq)
{
    for (uint32_t k = 0u; k < 3u; k++) {
        if (mask & (uint8_t)(1u << k)) {
            write_usb_overlay(self, k, (k == primary_rm) ? online : 0u, bump_seq);
        }
    }
}

static void restore_mask_phys_exact(void *self, uint8_t mask)
{
    for (uint32_t k = 0u; k < 3u; k++) {
        if ((mask & (uint8_t)(1u << k)) && (g_phys_captured & (uint8_t)(1u << k))) {
            uint8_t *e = rm_entry_ptr(self, k);
            *(uint32_t *)(e + RM_OFF_PREV4)  = g_phys_rm[k].prev4;
            *(uint32_t *)(e + RM_OFF_CUR4)   = g_phys_rm[k].cur4;
            *(uint32_t *)(e + RM_OFF_EXTRA4) = g_phys_rm[k].extra4;
        }
    }
}

static void restore_mask_phys_for_update(void *self, uint8_t mask)
{
    for (uint32_t k = 0u; k < 3u; k++) {
        if (!(mask & (uint8_t)(1u << k))) continue;
        uint8_t *e = rm_entry_ptr(self, k);
        uint32_t old_cur = *(uint32_t *)(e + RM_OFF_CUR4);
        if (g_phys_captured & (uint8_t)(1u << k)) {
            *(uint32_t *)(e + RM_OFF_PREV4)  = old_cur;
            *(uint32_t *)(e + RM_OFF_CUR4)   = g_phys_rm[k].cur4;
            *(uint32_t *)(e + RM_OFF_EXTRA4) = g_phys_rm[k].extra4;
        } else {
            g_usb_seq[k] = (uint8_t)((g_usb_seq[k] + 1u) & 0x0fu);
            *(uint32_t *)(e + RM_OFF_PREV4)  = old_cur;
            *(uint32_t *)(e + RM_OFF_CUR4)   = 1u | ((uint32_t)g_usb_seq[k] << 24);
            *(uint32_t *)(e + RM_OFF_EXTRA4) = 0u;
        }
    }
}

static int live_mask_has_in(void *self, uint8_t mask)
{
    for (uint32_t k = 0u; k < 3u; k++) {
        if (mask & (uint8_t)(1u << k)) {
            uint8_t *e = rm_entry_ptr(self, k);
            if (*(e + RM_OFF_CUR4 + 2) != 0u) return 1;
        }
    }
    return 0;
}

static int phys_mask_has_in(uint8_t mask)
{
    for (uint32_t k = 0u; k < 3u; k++) {
        if ((mask & (uint8_t)(1u << k)) && (g_phys_captured & (uint8_t)(1u << k))) {
            if (((g_phys_rm[k].cur4 >> 16) & 0xffu) != 0u) return 1;
        }
    }
    return 0;
}

static volatile const usb_ssd_state_t *usb_det_get_state(void)
{
    volatile const usb_ssd_state_t *cur = __atomic_load_n(&g_state, __ATOMIC_ACQUIRE);
    if (cur) {
        if (cur->magic == USB_SSD_STATE_MAGIC && cur->version == USB_SSD_STATE_VERSION) {
            return cur;
        }
        return (volatile const usb_ssd_state_t *)0;
    }

    long fd = raw_syscall4(SYS_openat, AT_FDCWD_VAL, (long)USB_SSD_STATE_PATH,
                           (long)(O_RDONLY_VAL | O_CLOEXEC_VAL), 0L);
    if (fd < 0) {
        return (volatile const usb_ssd_state_t *)0;
    }

    usb_kstat_t sb;
    sb.st_size = 0;
    if (raw_syscall4(SYS_fstat, fd, (long)(uintptr_t)&sb, 0L, 0L) < 0L ||
        sb.st_size < (int64_t)sizeof(usb_ssd_state_t)) {
        (void)raw_syscall4(SYS_close, fd, 0L, 0L, 0L);
        return (volatile const usb_ssd_state_t *)0;
    }

    long addr = raw_syscall6(SYS_mmap, 0L, 4096L, PROT_READ_VAL,
                             MAP_SHARED_VAL, fd, 0L);
    (void)raw_syscall4(SYS_close, fd, 0L, 0L, 0L);
    if ((uintptr_t)addr > (uintptr_t)-4096L) {
        return (volatile const usb_ssd_state_t *)0;
    }

    volatile const usb_ssd_state_t *mapped = (volatile const usb_ssd_state_t *)(uintptr_t)addr;
    volatile const usb_ssd_state_t *expected = (volatile const usb_ssd_state_t *)0;
    if (!__atomic_compare_exchange_n(&g_state, &expected, mapped, 0,
                                     __ATOMIC_RELEASE, __ATOMIC_ACQUIRE)) {
        (void)raw_syscall4(SYS_munmap, addr, 4096L, 0L, 0L);
        mapped = expected;
    }

    if (mapped && mapped->magic == USB_SSD_STATE_MAGIC &&
        mapped->version == USB_SSD_STATE_VERSION) {
        return mapped;
    }
    return (volatile const usb_ssd_state_t *)0;
}

static void usb_det_sync(void *self)
{
    volatile const usb_ssd_state_t *st = usb_det_get_state();
    uint8_t  want_active = 0u;
    uint8_t  want_rm     = 0u;
    uint8_t  want_mask   = 0u;
    uint8_t  want_online = 0u;
    uint32_t want_gen    = 0u;

    /* Only take over the target slot once a USB SSD is actually online (v6.30 fix):
     * toggling USB硬盘外录 ON or switching target_slot while no SSD is plugged in leaves
     * the physical CFexpress/SD card untouched and mounted (zero premature hot-remove!). */
    if (st && st->enabled && st->media_online && st->target_rm_index <= 2u) {
        want_active = 1u;
        want_rm     = st->target_rm_index;
        want_mask   = slot_rm_mask(self, want_rm);
        want_online = 1u;
        want_gen    = st->media_gen;
    }

    if (want_active == g_applied_active &&
        (!want_active || (want_rm == g_applied_rm &&
                          want_mask == g_applied_mask &&
                          want_online == g_applied_online &&
                          want_gen == g_applied_gen))) {
        return;
    }

    g_in_usb_sync = 1u;

    /* Step 1: If a different slot was previously taken over, restore its physical card(s). */
    if (g_applied_active && (!want_active || g_applied_rm != want_rm || g_applied_mask != want_mask)) {
        uint8_t old_rm     = g_applied_rm;
        uint8_t old_mask   = g_applied_mask;
        uint8_t old_online = g_applied_online;
        /* If USB SSD was online AND a physical card (CFexpress or SD) is parked in old_mask,
         * pulse ALL ports in old_mask OUT first and settle 300 ms so Sony cleanly closes
         * /dev/sda before remounting the physical card. */
        if (old_online && phys_mask_has_in(old_mask)) {
            write_usb_mask_overlay(self, old_mask, old_rm, 0u, 1);
            g_applied_online  = 0u;
            g_settle_ticks    = USB_DET_SETTLE_TICKS;
            g_open_wait_ticks = 0u;
            orig_update(self);
            g_in_usb_sync = 0u;
            return;
        }
        restore_mask_phys_for_update(self, old_mask);
        g_applied_active = 0u;
        g_applied_mask   = 0u;
        g_applied_online = 0u;
    }

    /* Step 2: Apply new USB SSD takeover state if enabled. */
    if (want_active) {
        int switching_slot = (!g_applied_active || g_applied_rm != want_rm || g_applied_mask != want_mask);
        if (switching_slot) {
            capture_mask_phys_if_needed(self, want_mask);
            /* If ANY physical port in want_mask (e.g. m_rm_data[0] CFexpress or m_rm_data[2] SD1)
             * is currently IN while USB SSD is already online, force ALL ports in want_mask OUT
             * and settle 300 ms so Sony rejects & unmounts /dev/nvme0n1 BEFORE mounting /dev/sda. */
            if (live_mask_has_in(self, want_mask) && want_online) {
                write_usb_mask_overlay(self, want_mask, want_rm, 0u, 1);
                g_applied_active  = 1u;
                g_applied_rm      = want_rm;
                g_applied_mask    = want_mask;
                g_applied_online  = 0u;
                g_applied_gen     = 0u;
                g_settle_ticks    = USB_DET_SETTLE_TICKS;
                g_open_wait_ticks = 0u;
                orig_update(self);
                g_in_usb_sync = 0u;
                return;
            }
        } else if (g_applied_online && want_online && want_gen != g_applied_gen) {
            /* Generation bumped while staying online (rapid swap): force OUT -> 300 ms settle -> IN */
            write_usb_mask_overlay(self, want_mask, want_rm, 0u, 1);
            g_applied_online  = 0u;
            g_settle_ticks    = USB_DET_SETTLE_TICKS;
            g_open_wait_ticks = 0u;
            orig_update(self);
            g_in_usb_sync = 0u;
            return;
        }

        write_usb_mask_overlay(self, want_mask, want_rm, want_online, 1);
        g_applied_active = 1u;
        g_applied_rm     = want_rm;
        g_applied_mask   = want_mask;
        g_applied_online = want_online;
        g_applied_gen    = want_gen;
    }

    orig_update(self);
    g_in_usb_sync = 0u;
}

/* v6.71: pick the cyclic period for the NEXT InfraMediaDetectThreadBase::Main() wait */
static void usb_det_retune_cycle(void *self)
{
    volatile const usb_ssd_state_t *st = usb_det_get_state();
    uint32_t want = USB_DET_CYCLE_IDLE_MS;
    if ((st && (st->enabled || st->media_online)) ||
        g_applied_active || g_applied_online ||
        g_settle_ticks || g_open_wait_ticks) {
        want = USB_DET_CYCLE_ACTIVE_MS;
    }
    volatile uint32_t *cyc = (volatile uint32_t *)((uint8_t *)self + OFF_CYCLE_TIME);
    if (*cyc != want) {
        *cyc = want;
    }
}

/* Hooked entry points */

__attribute__((visibility("default")))
void usb_det_thread_init_hook(void *self)
{
    g_rm_thread = self;
    orig_thread_init(self);
    capture_all_phys(self);
    /* Enable built-in cyclic timer on InfraMediaDetectThreadRM's own thread (100 ms active / 1 s OFF) */
    *(uint32_t *)((uint8_t *)self + OFF_CYCLE_TIME) = USB_DET_CYCLE_ACTIVE_MS;
    usb_det_sync(self);
    usb_det_retune_cycle(self);
}

__attribute__((visibility("default")))
uint32_t usb_det_parse_msg_hook(void *self, uint32_t msg_id, void *obj_msg)
{
    if (!g_rm_thread) {
        g_rm_thread = self;
    }
    if (g_applied_active) {
        restore_mask_phys_exact(self, g_applied_mask);
    }
    g_in_phys_msg = 1u;
    g_updated_in_msg = 0u;
    uint32_t ret = orig_parse_msg(self, msg_id, obj_msg);
    g_in_phys_msg = 0u;

    if (!g_updated_in_msg) {
        capture_all_phys(self);
        if (g_applied_active) {
            write_usb_mask_overlay(self, g_applied_mask, g_applied_rm, g_applied_online, 0);
        }
    }
    return ret;
}

__attribute__((visibility("default")))
void usb_det_update_hook(void *self)
{
    if (!g_rm_thread) {
        g_rm_thread = self;
    }
    if (g_in_usb_sync) {
        orig_update(self);
        return;
    }
    if (g_in_phys_msg) {
        capture_all_phys(self);
        if (g_applied_active) {
            write_usb_mask_overlay(self, g_applied_mask, g_applied_rm, g_applied_online, 0);
        }
        g_updated_in_msg = 1u;
    }
    orig_update(self);
}

static void usb_det_cyclic_body(void *self)
{
    if (g_settle_ticks > 0u) {
        g_settle_ticks--;
        if (g_settle_ticks > 0u) {
            return;
        }
    }
    /* v6.57 hot-unplug hardening: while a taken-over slot is pulsed OUT before restoring
     * a parked physical card (e.g. CFexpress in Slot 1), wait until BOTH g_settle_ticks==0
     * AND st->active_open_count==0 (capped at 50 ticks = 5 s) so physical card IN never
     * collides with an in-progress /dev/sda unmount! */
    if (g_applied_active && !g_applied_online) {
        volatile const usb_ssd_state_t *st = usb_det_get_state();
        if (st && __atomic_load_n(&st->active_open_count, __ATOMIC_ACQUIRE) > 0u) {
            if (g_open_wait_ticks < USB_DET_OPEN_WAIT_MAX_TICKS) {
                g_open_wait_ticks++;
                return;
            }
        }
    }
    g_open_wait_ticks = 0u;
    usb_det_sync(self);
}

__attribute__((visibility("default")))
void usb_det_cyclic_hook(void *self)
{
    if (self != g_rm_thread || !self) {
        return;
    }
    usb_det_cyclic_body(self);
    usb_det_retune_cycle(self);
}

/* Stock entry trampolines (exact 1st stock instruction + branch to stock+4) */
__asm__(
    ".section .text.trampolines, \"ax\", @progbits\n"
    ".align 2\n"
    ".globl orig_thread_init\n"
    "orig_thread_init:\n"
    "  stp x29, x30, [sp, #-0x90]!\n"
    "  b stock_thread_init_cont\n"
    ".globl orig_parse_msg\n"
    "orig_parse_msg:\n"
    "  stp x29, x30, [sp, #-0x30]!\n"
    "  b stock_parse_msg_cont\n"
    ".globl orig_update\n"
    "orig_update:\n"
    "  stp x29, x30, [sp, #-0x40]!\n"
    "  b stock_update_cont\n"
);
