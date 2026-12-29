/* Stage 1C (100% Pure Native A7M4 Inline Menu Rows):
 * appFw.so USB-C SSD Setup > USB Controls, Inline Read-Only SSD Name & Link Speed Rows,
 * Global USB Interlock, Menu Stay-Open on USB SSD Switch & Warm Suspend/Resume Quiesce.
 *
 * Compiled freestanding PIC (-mcpu=cortex_a53-neon-fp_armv8 -mgeneral-regs-only
 * -mno-outline-atomics -fpie -Os) and injected into PH[28] RX (0x9400000) /
 * PH[29] RW (0x9420000) of mainline appFw.so.
 *
 * Pure native menu footprint (ZERO popup screen, ZERO custom OSD overlay, ZERO dcal_ui hooks,
 * Shooting > Media > 摄像媒体设置 MID 190/191 left 100% untouched stock):
 *   1. Shared-memory IPC with /usr/ssh/usb_ssd_daemon (/tmp_wbshd/usb_ssd_state.bin)
 *      + real Movie recording_busy tracking via mainline port_trace_mpr_callback
 *        (0x1006 MPR_STARTED -> busy=1; 0x1007/0x100a/0x1031 -> busy=0; Movie standby
 *        0x1030 no longer greys out Setup > USB > USB硬盘外录!).
 *   2. Single-port USB stack preservation (verified live on 6.29):
 *        - usb_is_supported_hook (@ 0x1c14cb0) & usb_is_visible_hook (@ 0x1c14b90) return 0
 *          strictly for id == 0x449, preserving stock single-port A7M4 USB MSC/MTP/Remote!
 *   3. Menu stay-open on USB SSD media change (scr7001_1001..1005 0x2d4..0x2d7/0x2ed):
 *        - Hooks the 4 callers (0x1ba8e2c/0x1ba8fac/0x1ba9178/0x1ba92f0) of
 *          master_input_eventgp_media_screen_screengp_Other_controller::open_screen (0x1b97d78)
 *          so toggling USB硬盘外录, switching target slot, or plugging/unplugging SSD inside
 *          Setup > USB completes background mount/unmount WITHOUT kicking back to Live View!
 *   4. Warm Suspend/Resume power lifecycle hooks (verified live on 6.31):
 *        - Hooks sequence_power_off::run (vtable 0x59cd9f8 -> 0x34b84b0) to synchronously
 *          quiesce SSD/xHCI/DWC3/Beets back to stock Sink/Device BEFORE Warm Suspend.
 *        - Hooks sequence_power_on::run (0x59cdb10) & sequence_power_off_cancel::run (0x59cdac0)
 *          to send USB_SSD_CMD_RESUME after Sony's power-on USB init completes.
 *   5. Setup > USB (Group 0x3d @ 0x510c5a8, count 6 -> 9; all 7 visible rows fit on 1 page 59/61):
 *        - [5] USB硬盘外录 (MID 0x45d @ 0x594e548): native 开 / 关 toggle + global grey-out
 *              interlock on MID 1113/1120/1121.
 *        - [6] USB硬盘接管插槽 (MID 0x45c @ 0x596b110): native 插槽1 / 插槽2 selector;
 *              greyed out when OFF or recording.
 *        - [7] USB硬盘名称 (MID 0x45b @ 0x596b050): selectable (orange highlight), synced
 *              white/grey with USB硬盘外录, NON-CLICKABLE in both ON & OFF states (leaf+0x20 =
 *              0x4cf routes scr7001_1003 ENTER/RIGHT @ 0x2218054 -> 0x2218364 -> 0x1c14efc ->
 *              silent return 1 without caution or sub-screen!). Right-side value rendered via
 *              Sony's native 0x1c07fd0 (get_menu_value_text, called by scr7001_1003_presenter @
 *              0x221bc28): "-" when OFF; live trimmed SSD name via ${v1} when connected;
 *              "连接中" / "已弹出" / "未连接" otherwise.
 *        - [8] USB连接速率 (MID 0x45e @ 0x5960400): selectable (orange highlight), synced
 *              white/grey with USB硬盘外录, NON-CLICKABLE in both ON & OFF states (leaf+0x20 =
 *              0x4cf -> silent no-op). Right-side value via 0x1c07fd0: "-" when OFF;
 *              "10 Gbps" / "5 Gbps" / "480 Mbps" when connected; "连接中" / "已弹出" / "未连接"
 *              otherwise. */
#include <stddef.h>
#include <stdint.h>
#include "usb_ssd_proto.h"

/* Linux AArch64 syscalls */
#define SYS_openat        56L
#define SYS_close         57L
#define SYS_futex         98L
#define SYS_nanosleep     101L
#define SYS_clock_gettime 113L
#define SYS_munmap        215L
#define SYS_mmap          222L
#define CLOCK_MONOTONIC_VAL 1L

/* cross-process (NON-private) FUTEX_WAKE on st->cmd_seq so usb_ssd_daemon, which now blocks
 * in FUTEX_WAIT instead of a 20/50 ms usleep mailbox poll, handles menu/lifecycle commands in < 1 ms.
 * usb_ssd_state.bin is a MAP_SHARED tmpfs file shared with another process -> FUTEX_PRIVATE_FLAG
 * must NOT be set. */
#define USB_FUTEX_WAKE_VAL      1L
#define USB_FUTEX_WAKE_ALL_VAL  0x7fffffffL

#define AT_FDCWD_VAL   (-100L)
#define O_RDWR_VAL     0x00002
#define O_CLOEXEC_VAL  0x80000
#define PROT_READ_VAL  1L
#define PROT_WRITE_VAL 2L
#define MAP_SHARED_VAL 1L

/* Shared UXC String IDs (allocated in build_stage1c.py @ slots 2213..2239) */
#define USB_SID_CAUTION_USB_LOCK    0x0204e8abu /* USB硬盘外录开启时不可更改。 */
#define USB_SID_CAUTION_INFO_OFF    0x0204e8aeu /* 请先开启USB硬盘外录。 */
#define USB_SID_STATUS_DISCONNECTED 0x0204e8afu /* 未连接 / 未連線 / Not Connected */
#define USB_SID_STATUS_LINKING      0x0204e8b1u /* 连接中 / 連線中 / Linking */
#define USB_SID_STATUS_EJECTED      0x0204e8b2u /* 已弹出 / 已退出 / Ejected */
#define USB_SID_FMT_VAR1            0x0204e8bbu /* "${v1}" template for dynamic right-side text */
#define USB_SID_DASH                0x0204e8bcu /* "-" (when USB硬盘外录 == 关) */
#define USB_SID_SPEED_10G           0x0204e8bdu /* "10 Gbps" */
#define USB_SID_SPEED_5G            0x0204e8beu /* "5 Gbps" */
#define USB_SID_SPEED_480M          0x0204e8bfu /* "480 Mbps" */
#define USB_SID_EMPTY               0x0200a003u

#define USB_INHIBIT_CAUTION_ID      0x0395u
#define USB_SSD_NAME_MAX_CHARS      24u

/* Stock / mainline external bindings (resolved PC-relatively via linker script; hidden = zero GOT) */
#pragma GCC visibility push(hidden)
extern void prev_usb_inhibit_caution_get_data(void *mgr, void *arg1, void *out_buf);
extern void prev_usb_inhibit_caution_clear(void *mgr, uint32_t id);
extern void cdng_inhibit_caution_clear_hook(void *mgr, uint32_t id); /* head of 0x0395 chain */
extern void native_inhibit_caution_set(void *mgr, const uint16_t *cid);
extern void *native_caution_mgr_ptr; /* *(void**)0x75aabb8 */

extern void main_trace_mpr_callback(const uint32_t *payload, uint32_t id); /* 0x93a0510 */
extern void main_cp_power_suspend(void);                                   /* og_cp_power_suspend */
extern void me_dbl_quiesce_for_power_off(void);                            /* PH[28] me_dbl_ap.c */
extern int  ap_cdng_is_recording(void);                                    /* ap_cdng_is_recording */
extern uint32_t stock_get_menu_value_text(void *menu_db, uint32_t mid,
                                          void *out_var_container);        /* 0x1c07fd0 */
extern uint32_t stock_is_supported_inner(void *this_ptr, uint32_t id);     /* 0x1c03ec4 */
extern uint32_t stock_is_visible_inner(void *this_ptr, uint32_t id);       /* 0x1c0efd4 */
extern void stock_media_other_open_screen(void *this_ptr, const uint32_t *p1,
                                          const uint32_t *p2, const uint32_t *p3); /* 0x1b97d78 */
extern void stock_sequence_power_off_run(void *self);                      /* 0x34b84b0 */
extern void stock_sequence_power_on_run(void *self);                       /* 0x34ba5c0 */
extern void stock_sequence_power_off_cancel_run(void *self);               /* 0x34ba328 */

extern int  stock_leaf_1113_disabled(void);
extern int  stock_leaf_1120_disabled(void);
extern int  stock_leaf_1121_disabled(void);

extern uint8_t stock_leaf_1113_addr;  /* 0x59112e8 */
extern uint8_t stock_leaf_1120_addr;  /* 0x5909580 */
extern uint8_t stock_leaf_1121_addr;  /* 0x5907770 */
extern uint8_t usb_menu_045c_leaf_va; /* 0x596b110 */
extern uint8_t usb_menu_045b_leaf_va; /* 0x596b050 */
extern uint8_t usb_menu_045e_leaf_va; /* 0x5960400 */
#pragma GCC visibility pop

/* Zero-initialized .bss globals */
static volatile usb_ssd_state_t *g_state;
static volatile uint32_t g_usb_caution_kind; /* 0=none, 1=usb_lock, 2=slot_off */
static volatile uint32_t g_usb_suppress_exit_cnt; /* recent toggle-OFF / slot-switch media events */
static volatile uint32_t g_rec_busy_local;
static volatile uint32_t g_usb_cmd_lock;     /* pure ARMv8.0 LL/SC mailbox spinlock */
static uint32_t g_usb_last_set_op;           /* set()+commit() dedup (guarded by g_usb_cmd_lock) */
static uint32_t g_usb_last_set_arg;

/* Pure uint32_t inhibit caution string table (zero pointers / zero relocs; indexed by kind - 1) */
static const uint32_t usb_caution_sids[2][4] = {
    { USB_SID_CAUTION_USB_LOCK, USB_SID_EMPTY, USB_SID_EMPTY, USB_SID_EMPTY }, /* kind 1 */
    { USB_SID_CAUTION_INFO_OFF, USB_SID_EMPTY, USB_SID_EMPTY, USB_SID_EMPTY }, /* kind 2 */
};

/* Raw Linux AArch64 syscalls */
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

/* ============================================================================
 * Freestanding string formatting helpers (zero libc, zero .rodata pointers)
 * ============================================================================ */

typedef struct {
    char *buf;
    size_t cap;
    size_t len;
} strbuf_t;

static void sb_init(strbuf_t *sb, char *buf, size_t cap)
{
    sb->buf = buf;
    sb->cap = cap;
    sb->len = 0u;
    if (cap > 0u) buf[0] = '\0';
}

static void sb_putc(strbuf_t *sb, char c)
{
    if (sb->len + 1u < sb->cap) {
        sb->buf[sb->len++] = c;
        sb->buf[sb->len] = '\0';
    }
}

static void sb_puts(strbuf_t *sb, const char *s)
{
    if (!s) return;
    while (*s && sb->len + 1u < sb->cap) {
        sb->buf[sb->len++] = *s++;
    }
    if (sb->cap > 0u) sb->buf[sb->len] = '\0';
}

static void sb_put_trimmed(strbuf_t *sb, const volatile char *src, size_t max_len)
{
    size_t start = 0u;
    size_t end = 0u;
    while (end < max_len && src[end] != '\0') end++;
    while (start < end && (src[start] == ' ' || src[start] == '\t')) start++;
    while (end > start && (src[end - 1u] == ' ' || src[end - 1u] == '\t' ||
                           src[end - 1u] == '\r' || src[end - 1u] == '\n')) {
        end--;
    }
    for (size_t i = start; i < end; i++) {
        char c = src[i];
        if ((unsigned char)c >= 0x20u && (unsigned char)c <= 0x7eu) {
            sb_putc(sb, c);
        }
    }
}

static void sb_put_u64(strbuf_t *sb, uint64_t v)
{
    char tmp[24];
    size_t n = 0u;
    if (v == 0u) {
        sb_putc(sb, '0');
        return;
    }
    while (v > 0u && n < sizeof(tmp)) {
        tmp[n++] = (char)('0' + (v % 10u));
        v /= 10u;
    }
    while (n > 0u) sb_putc(sb, tmp[--n]);
}

/* ============================================================================
 * 1. Shared State IPC with usb_ssd_daemon (/tmp_wbshd/usb_ssd_state.bin)
 * ============================================================================ */

static volatile usb_ssd_state_t *usb_ap_get_state(void)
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
    if (fd < 0) return (volatile usb_ssd_state_t *)0;

    long addr = raw_syscall6(SYS_mmap, 0L, 4096L,
                             PROT_READ_VAL | PROT_WRITE_VAL,
                             MAP_SHARED_VAL, fd, 0L);
    (void)raw_syscall4(SYS_close, fd, 0L, 0L, 0L);
    if ((uintptr_t)addr > (uintptr_t)-4096L) return (volatile usb_ssd_state_t *)0;

    volatile usb_ssd_state_t *mapped = (volatile usb_ssd_state_t *)(uintptr_t)addr;
    volatile usb_ssd_state_t *expected = (volatile usb_ssd_state_t *)0;
    if (!__atomic_compare_exchange_n(&g_state, &expected, mapped, 0,
                                     __ATOMIC_RELEASE, __ATOMIC_ACQUIRE)) {
        (void)raw_syscall4(SYS_munmap, addr, 4096L, 0L, 0L);
        mapped = expected;
    }

    if (mapped && mapped->magic == USB_SSD_STATE_MAGIC &&
        mapped->version == USB_SSD_STATE_VERSION) {
        if (__atomic_load_n(&g_rec_busy_local, __ATOMIC_ACQUIRE) != 0u ||
            ap_cdng_is_recording() != 0) {
            __atomic_store_n(&mapped->recording_busy, 1u, __ATOMIC_RELEASE);
        }
        return mapped;
    }
    return (volatile usb_ssd_state_t *)0;
}

static int usb_ap_is_enabled(void)
{
    volatile usb_ssd_state_t *st = usb_ap_get_state();
    return (st && st->enabled != 0u) ? 1 : 0;
}

static int usb_ap_is_recording(void)
{
    if (__atomic_load_n(&g_rec_busy_local, __ATOMIC_ACQUIRE) != 0u) return 1;
    if (ap_cdng_is_recording() != 0) return 1;
    volatile usb_ssd_state_t *st = usb_ap_get_state();
    return (st && __atomic_load_n(&st->recording_busy, __ATOMIC_ACQUIRE) != 0u) ? 1 : 0;
}

typedef struct {
    long tv_sec;
    long tv_nsec;
} usb_timespec_t;

/* Pure ARMv8.0-A LL/SC CAS (ldaxr/stlxr/clrex, 0 LSE, 0 FP/SIMD). */
static inline int usb_cas_u32(volatile uint32_t *ptr, uint32_t expected, uint32_t desired)
{
    uint32_t cur, status;
    __asm__ volatile(
        "1:\n"
        "  ldaxr %w0, [%2]\n"
        "  cmp   %w0, %w3\n"
        "  b.ne  2f\n"
        "  stlxr %w1, %w4, [%2]\n"
        "  cbnz  %w1, 1b\n"
        "  mov   %w1, #1\n"
        "  b     3f\n"
        "2:\n"
        "  clrex\n"
        "  mov   %w1, #0\n"
        "3:\n"
        : "=&r"(cur), "=&r"(status)
        : "r"(ptr), "r"(expected), "r"(desired)
        : "cc", "memory"
    );
    return (int)status;
}

/* Pure ARMv8.0-A LL/SC spinlock (0 LSE) serializing shared mailbox writes,
 * with 64-yield fast path -> 1 ms nanosleep backoff so a contended AP thread
 * never busy-spins / priority-inverts while another AP thread waits up to 100 ms. */
__attribute__((noinline))
static void usb_cmd_lock_acquire(void)
{
    uint32_t spins = 0u;
    usb_timespec_t ts1;
    ts1.tv_sec = 0;
    ts1.tv_nsec = 1000000L; /* 1 ms */
    for (;;) {
        if (usb_cas_u32(&g_usb_cmd_lock, 0u, 1u)) {
            return;
        }
        if (spins < 64u) {
            spins++;
            __asm__ volatile("yield" ::: "memory");
        } else {
            (void)raw_syscall4(SYS_nanosleep, (long)&ts1, 0L, 0L, 0L);
        }
    }
}

static void usb_cmd_lock_release(void)
{
    __atomic_store_n(&g_usb_cmd_lock, 0u, __ATOMIC_RELEASE);
}

static void usb_ap_wake_daemon(volatile usb_ssd_state_t *st)
{
    (void)raw_syscall6(SYS_futex, (long)(uintptr_t)&st->cmd_seq, USB_FUTEX_WAKE_VAL,
                       USB_FUTEX_WAKE_ALL_VAL, 0L, 0L, 0L);
}

static uint64_t usb_mono_ms(int *ok_out)
{
    usb_timespec_t ts;
    ts.tv_sec = 0;
    ts.tv_nsec = 0;
    if (raw_syscall4(SYS_clock_gettime, CLOCK_MONOTONIC_VAL, (long)&ts, 0L, 0L) != 0L ||
        ts.tv_sec < 0 || ts.tv_nsec < 0) {
        if (ok_out) *ok_out = 0;
        return 0ULL;
    }
    if (ok_out) *ok_out = 1;
    return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)ts.tv_nsec / 1000000ULL;
}

/* True cross-process even/odd seqlock on st->cmd_seq (ABI unchanged, 0 LSE, noinline):
 *   1) Fast path (64 iters): claim even -> odd via ARMv8.0 LL/SC CAS (ldaxr/stlxr); yield if odd.
 *   2) Slow path (single while(!claimed) loop mirroring daemon_post_cmd):
 *      - Even cur: reset odd-tracking state and attempt normal even -> odd LL/SC CAS.
 *      - Odd cur: track (observed_odd, odd_since_ms, have_clk, stale_ticks); reset timer on any
 *        new odd value so back-to-back live writers or winning concurrent recoverers are NEVER stomped.
 *      - Only after the exact same odd cur persists >= 100 ms (monotonic clock with backward-clock
 *        guard; strictly else-branch >= 100 non-EINTR 1 ms sleeps ONLY when CLOCK_MONOTONIC fails)
 *        attempt crashed-odd LL/SC CAS cur -> ((cur + 2u) | 1u) (0xFFFFFFFF -> 1u), retrying cleanly
 *        on CAS fail with ZERO blind-stomp fallback.
 *   3) dmb ish -> write (cmd_op, cmd_arg) -> dmb ish -> stlr(even) (wrapping 0 -> 2). */
__attribute__((noinline))
static uint32_t usb_ap_enqueue_cmd_locked(volatile usb_ssd_state_t *st, uint32_t op, uint32_t arg)
{
    uint32_t odd = 0u;
    int claimed = 0;

    for (uint32_t i = 0u; i < 64u; i++) {
        uint32_t cur = __atomic_load_n(&st->cmd_seq, __ATOMIC_ACQUIRE);
        if ((cur & 1u) == 0u) {
            uint32_t cand = cur + 1u;
            if (usb_cas_u32(&st->cmd_seq, cur, cand)) {
                odd = cand;
                claimed = 1;
                break;
            }
        } else {
            __asm__ volatile("yield" ::: "memory");
        }
    }

    int have_odd = 0;
    uint32_t observed_odd = 0u;
    int have_clk = 0;
    uint64_t odd_since_ms = 0ULL;
    uint32_t stale_ticks = 0u;
    usb_timespec_t ts1;
    ts1.tv_sec = 0;
    ts1.tv_nsec = 1000000L; /* 1 ms */

    while (!claimed) {
        uint32_t cur = __atomic_load_n(&st->cmd_seq, __ATOMIC_ACQUIRE);
        if ((cur & 1u) == 0u) {
            have_odd = 0;
            stale_ticks = 0u;
            uint32_t cand = cur + 1u;
            if (usb_cas_u32(&st->cmd_seq, cur, cand)) {
                odd = cand;
                claimed = 1;
                break;
            }
            continue;
        }

        uint32_t stalled = 0u;
        if (!have_odd || cur != observed_odd) {
            observed_odd = cur;
            odd_since_ms = usb_mono_ms(&have_clk);
            stale_ticks = 0u;
            have_odd = 1;
        } else {
            int ok_now = 0;
            uint64_t now_ms = usb_mono_ms(&ok_now);
            if (have_clk && ok_now) {
                if (now_ms < odd_since_ms) {
                    odd_since_ms = now_ms;
                } else if ((now_ms - odd_since_ms) >= 100ULL) {
                    stalled = 1u;
                }
            } else {
                if (stale_ticks >= 100u) {
                    stalled = 1u;
                }
            }
        }

        if (stalled) {
            uint32_t rec_odd = (cur + 2u) | 1u;
            if (usb_cas_u32(&st->cmd_seq, cur, rec_odd)) {
                odd = rec_odd;
                claimed = 1;
                break;
            }
            continue;
        }

        long slp_rc = raw_syscall4(SYS_nanosleep, (long)&ts1, 0L, 0L, 0L);
        if (slp_rc != -4L && stale_ticks < 100u) {
            stale_ticks++;
        }
    }

    __asm__ volatile("dmb ish" ::: "memory");
    st->cmd_op = op;
    st->cmd_arg = arg;
    __asm__ volatile("dmb ish" ::: "memory");
    uint32_t even = odd + 1u;
    if (even == 0u) even = 2u;
    __atomic_store_n(&st->cmd_seq, even, __ATOMIC_RELEASE);
    return even;
}

static int usb_ap_send_cmd(uint32_t op, uint32_t arg)
{
    volatile usb_ssd_state_t *st = usb_ap_get_state();
    if (!st) return -1;
    usb_cmd_lock_acquire();
    (void)usb_ap_enqueue_cmd_locked(st, op, arg);
    usb_cmd_lock_release();
    usb_ap_wake_daemon(st);
    return 0;
}

/* Send mailbox command and wait synchronously (10ms nanosleep ticks) until daemon ACKs
 * or timeout_ms elapses. Bounded so power-off can never hang if daemon is absent. */
static int usb_ap_send_cmd_sync(uint32_t op, uint32_t arg, uint32_t timeout_ms)
{
    volatile usb_ssd_state_t *st = usb_ap_get_state();
    if (!st) return -1;
    usb_cmd_lock_acquire();
    uint32_t next_seq = usb_ap_enqueue_cmd_locked(st, op, arg);
    usb_cmd_lock_release();
    usb_ap_wake_daemon(st);

    uint32_t max_ticks = (timeout_ms + 9u) / 10u;
    usb_timespec_t ts;
    ts.tv_sec = 0;
    ts.tv_nsec = 10000000L; /* 10 ms */
    for (uint32_t i = 0u; i < max_ticks; i++) {
        uint32_t ack = __atomic_load_n(&st->cmd_ack_seq, __ATOMIC_ACQUIRE);
        if (ack == next_seq) {
            return st->cmd_result;
        }
        (void)raw_syscall4(SYS_nanosleep, (long)&ts, 0L, 0L, 0L);
    }
    return (__atomic_load_n(&st->cmd_ack_seq, __ATOMIC_ACQUIRE) == next_seq) ? st->cmd_result : -110;
}

/* Serialized menu command dispatch with set()+commit() deduplication under g_usb_cmd_lock. */
static void usb_menu_dispatch_cmd(uint32_t op, uint32_t arg, int from_commit)
{
    volatile usb_ssd_state_t *st = usb_ap_get_state();
    if (!st) return;

    usb_cmd_lock_acquire();
    if (from_commit) {
        if (g_usb_last_set_op == op && g_usb_last_set_arg == arg) {
            g_usb_last_set_op = 0u;
            g_usb_last_set_arg = 0u;
            usb_cmd_lock_release();
            return;
        }
        g_usb_last_set_op = 0u;
        g_usb_last_set_arg = 0u;
    }

    uint32_t seq1 = __atomic_load_n(&st->cmd_seq, __ATOMIC_ACQUIRE);
    uint32_t ack_seq = __atomic_load_n(&st->cmd_ack_seq, __ATOMIC_ACQUIRE);
    int same_inflight = 0;
    int already_in_state = 0;
    if ((seq1 & 1u) == 0u) {
        if (seq1 != ack_seq) {
            uint32_t cur_op = st->cmd_op;
            uint32_t cur_arg = st->cmd_arg;
            __asm__ volatile("dmb ish" ::: "memory");
            uint32_t seq2 = __atomic_load_n(&st->cmd_seq, __ATOMIC_ACQUIRE);
            if (seq1 == seq2 && cur_op == op && cur_arg == arg) {
                same_inflight = 1;
            }
        } else {
            if (op == USB_SSD_CMD_SET_ENABLE) {
                already_in_state = ((st->enabled != 0u) == (arg != 0u)) ? 1 : 0;
            } else if (op == USB_SSD_CMD_SET_SLOT) {
                already_in_state = (st->target_slot == (uint8_t)arg) ? 1 : 0;
            }
        }
    }
    if (same_inflight || already_in_state) {
        if (!from_commit) {
            g_usb_last_set_op = op;
            g_usb_last_set_arg = arg;
        }
        usb_cmd_lock_release();
        return;
    }

    if (!from_commit) {
        g_usb_last_set_op = op;
        g_usb_last_set_arg = arg;
    }
    if (op == USB_SSD_CMD_SET_SLOT || (op == USB_SSD_CMD_SET_ENABLE && arg == 0u)) {
        __atomic_store_n(&g_usb_suppress_exit_cnt, 4u, __ATOMIC_RELEASE);
    }
    (void)usb_ap_enqueue_cmd_locked(st, op, arg);
    usb_cmd_lock_release();
    usb_ap_wake_daemon(st);
}

/* Warm Suspend / Resume lifecycle hooks (vtable .rela.dyn replacements):
 *   - sequence_power_off::run (vtable 0x59cd9f8 -> 0x34b84b0):
 *       1) Quiesce mainline/CinemaDNG via main_cp_power_suspend() FIRST.
 *       2) Quiesce any in-flight Double Exposure blend / PrFILE2 / sidb::Flush worker
 *          BEFORE USB_SSD_CMD_SUSPEND tears down /dev/sda.
 *       3) Synchronously quiesce SSD/xHCI/DWC3/Beets back to 100% stock Sink/Device
 *          with 5000 ms timeout (matching daemon's CinemaDNG+MP4 flush window).
 *       4) Chain to stock_sequence_power_off_run(self). */
__attribute__((visibility("default")))
void usb_power_off_run_hook(void *self)
{
    main_cp_power_suspend();
    me_dbl_quiesce_for_power_off();
    if (usb_ap_is_enabled()) {
        (void)usb_ap_send_cmd_sync(USB_SSD_CMD_SUSPEND, 0u, 5000u);
    }
    stock_sequence_power_off_run(self);
}

__attribute__((visibility("default")))
void usb_power_on_run_hook(void *self)
{
    stock_sequence_power_on_run(self);
    if (usb_ap_is_enabled()) {
        (void)usb_ap_send_cmd(USB_SSD_CMD_RESUME, 0u);
    }
}

__attribute__((visibility("default")))
void usb_power_off_cancel_run_hook(void *self)
{
    stock_sequence_power_off_cancel_run(self);
    if (usb_ap_is_enabled()) {
        (void)usb_ap_send_cmd(USB_SSD_CMD_RESUME, 0u);
    }
}

/* Real Movie recording start/stop hook chained onto mainline port_trace_mpr_callback (0x93a0510):
 *   - 0x1006 (MPR_STARTED) with payload[2] == 0 -> recording_busy = 1
 *   - 0x100a (MPR_ALL_WRITTEN) / 0x1031 (MPR_EXIT_REC) -> recording_busy = 0 (NOT prematurely
 *     on 0x1007 MPR_STOPPED while MP4 tail is still flushing to SSD!). Also preserves busy=1 if
 *     ap_cdng_is_recording() is active! */
__attribute__((visibility("default")))
void usb_trace_mpr_callback_hook(const uint32_t *payload, uint32_t id)
{
    uint32_t next_busy = 2u;
    if (id == 0x1006u) {
        if (payload && payload[2] == 0u) {
            next_busy = 1u;
        }
    } else if (id == 0x100au || id == 0x1031u) {
        next_busy = 0u;
    }
    if (next_busy <= 1u) {
        __atomic_store_n(&g_rec_busy_local, next_busy, __ATOMIC_RELEASE);
        volatile usb_ssd_state_t *st = usb_ap_get_state();
        if (st) {
            uint32_t shm_busy = (next_busy != 0u || ap_cdng_is_recording() != 0) ? 1u : 0u;
            __atomic_store_n(&st->recording_busy, shm_busy, __ATOMIC_RELEASE);
        }
    }
    main_trace_mpr_callback(payload, id);
}

/* ============================================================================
 * 2. Setup > USB: USB硬盘外录 (0x45d), USB硬盘接管插槽 (0x45c),
 *    USB硬盘名称 (0x45b, read-only), USB连接速率 (0x45e, read-only)
 * ============================================================================ */

__attribute__((visibility("default")))
int usb_menu_045d_disabled(void)
{
    return usb_ap_is_recording() ? 1 : 0;
}

__attribute__((visibility("default")))
uint32_t usb_menu_045d_get(void)
{
    return usb_ap_is_enabled() ? 1u : 0u;
}

__attribute__((visibility("default")))
void usb_menu_045d_set(uint32_t raw)
{
    if (raw == 1u) {
        usb_menu_dispatch_cmd(USB_SSD_CMD_SET_ENABLE, 1u, 0);
    } else if (raw == 0u) {
        if (!usb_ap_is_recording()) {
            usb_menu_dispatch_cmd(USB_SSD_CMD_SET_ENABLE, 0u, 0);
        }
    }
}

__attribute__((visibility("default")))
void usb_menu_045d_commit(uint32_t alias)
{
    if (alias == 0xd6bu) {
        usb_menu_dispatch_cmd(USB_SSD_CMD_SET_ENABLE, 1u, 1);
    } else if (alias == 0xd6cu) {
        if (!usb_ap_is_recording()) {
            usb_menu_dispatch_cmd(USB_SSD_CMD_SET_ENABLE, 0u, 1);
        }
    }
}

/* Setup > USB > USB硬盘接管插槽 (MID 0x45c @ 0x596b110):
 *   - Pure native 插槽1 (raw 0, alias 0xd65) / 插槽2 (raw 1, alias 0xd66) selector.
 *   - Greyed out when USB硬盘外录 == 关 (caution "请先开启USB硬盘外录。") or recording. */
__attribute__((visibility("default")))
int usb_menu_045c_disabled(void)
{
    if (!usb_ap_is_enabled()) return 1;
    return usb_ap_is_recording() ? 1 : 0;
}

__attribute__((visibility("default")))
uint32_t usb_menu_045c_get(void)
{
    volatile usb_ssd_state_t *st = usb_ap_get_state();
    if (!st) return 0u;
    return (st->target_slot == USB_SSD_SLOT_2) ? 1u : 0u;
}

__attribute__((visibility("default")))
void usb_menu_045c_set(uint32_t raw)
{
    if (!usb_ap_is_enabled() || usb_ap_is_recording()) return;
    if (raw <= 1u) {
        usb_menu_dispatch_cmd(USB_SSD_CMD_SET_SLOT, raw, 0);
    }
}

__attribute__((visibility("default")))
void usb_menu_045c_commit(uint32_t alias)
{
    if (!usb_ap_is_enabled() || usb_ap_is_recording()) return;
    if (alias == 0xd65u) {
        usb_menu_dispatch_cmd(USB_SSD_CMD_SET_SLOT, 0u, 1);
    } else if (alias == 0xd66u) {
        usb_menu_dispatch_cmd(USB_SSD_CMD_SET_SLOT, 1u, 1);
    }
}

/* Setup > USB > USB硬盘名称 (MID 0x45b @ 0x596b050):
 *   - Selectable (orange focus bar), synced white/grey with USB硬盘外录.
 *   - leaf+0x20 = 0x4cf + silent caution hook => completely non-clickable in both ON & OFF!
 *   - Live right-side text rendered via usb_get_menu_value_text_hook (0x1c07fd0). */
__attribute__((visibility("default")))
int usb_menu_045b_disabled(void)
{
    return usb_ap_is_enabled() ? 0 : 1;
}

__attribute__((visibility("default")))
uint32_t usb_menu_045b_get(void)
{
    volatile usb_ssd_state_t *st = usb_ap_get_state();
    if (!st || !st->enabled) return 0u;
    if (st->media_online || st->usb_state == USB_SSD_STATE_READY) return 1u;
    if (st->usb_state == USB_SSD_STATE_LINKING) return 2u;
    if (st->usb_state == USB_SSD_STATE_EJECTING || st->usb_state == USB_SSD_STATE_EJECTED) return 3u;
    return 0u;
}

__attribute__((visibility("default")))
void usb_menu_045b_set(uint32_t raw)
{
    (void)raw;
}

__attribute__((visibility("default")))
void usb_menu_045b_commit(uint32_t alias)
{
    (void)alias;
}

/* Setup > USB > USB连接速率 (MID 0x45e @ 0x5960400):
 *   - Selectable (orange focus bar), synced white/grey with USB硬盘外录.
 *   - leaf+0x20 = 0x4cf + silent caution hook => completely non-clickable in both ON & OFF!
 *   - Live right-side speed rendered via usb_get_menu_value_text_hook (0x1c07fd0). */
__attribute__((visibility("default")))
int usb_menu_045e_disabled(void)
{
    return usb_ap_is_enabled() ? 0 : 1;
}

__attribute__((visibility("default")))
uint32_t usb_menu_045e_get(void)
{
    volatile usb_ssd_state_t *st = usb_ap_get_state();
    if (!st || !st->enabled) return 0u;
    uint32_t speed = st->speed_mbps;
    if (speed >= 10000u) return 1u;
    if (speed >= 5000u) return 2u;
    if (speed >= 480u) return 3u;
    return 0u;
}

__attribute__((visibility("default")))
void usb_menu_045e_set(uint32_t raw)
{
    (void)raw;
}

__attribute__((visibility("default")))
void usb_menu_045e_commit(uint32_t alias)
{
    (void)alias;
}

/* Global USB grey-out interlock on MID 1113 / 1120 / 1121 whenever enabled == 1 */
__attribute__((visibility("default")))
int usb_leaf_1113_disabled(void)
{
    if (usb_ap_is_enabled()) return 1;
    return stock_leaf_1113_disabled();
}

__attribute__((visibility("default")))
int usb_leaf_1120_disabled(void)
{
    if (usb_ap_is_enabled()) return 1;
    return stock_leaf_1120_disabled();
}

__attribute__((visibility("default")))
int usb_leaf_1121_disabled(void)
{
    if (usb_ap_is_enabled()) return 1;
    return stock_leaf_1121_disabled();
}

/* ============================================================================
 * 3. Native Dynamic Right-Side Value Text Engine (0x1c07fd0),
 *    Single-Port USB Stack Preservation (0x449) & Menu Stay-Open
 * ============================================================================ */

/* Write UTF-8 string into Sony's 0x2e8-byte menu value var_container (var[0] layout verified
 * at 0x1873510 & 0x18d6f60: +0x2e4 count, +0x00 mode=1, +0x04..+0x84 UTF-8, +0x88 len, +0x90 init=1). */
static void set_menu_var0_text(void *out_var_container, const char *utf8_str)
{
    if (!out_var_container) return;
    uint8_t *vc = (uint8_t *)out_var_container;
    *(uint32_t *)(vc + 0x2e4u) = 1u;
    *(uint32_t *)(vc + 0x00u)  = 1u;
    *(uint8_t  *)(vc + 0x90u)  = 1u;
    char *dst = (char *)(vc + 0x04u);
    for (uint32_t i = 0u; i < 0x81u; i++) {
        dst[i] = '\0';
    }
    uint32_t len = 0u;
    if (utf8_str) {
        while (utf8_str[len] != '\0' && len < 0x80u) {
            dst[len] = utf8_str[len];
            len++;
        }
    }
    dst[len] = '\0';
    *(uint32_t *)(vc + 0x88u) = len;
    *(uint32_t *)(vc + 0x8cu) = 0u;
}

static void clear_menu_vars(void *out_var_container)
{
    if (!out_var_container) return;
    uint8_t *vc = (uint8_t *)out_var_container;
    *(uint32_t *)(vc + 0x2e4u) = 0u;
}

/* Format live SSD device name (vendor + model, fallback product / "USB-C SSD"), capped cleanly
 * to USB_SSD_NAME_MAX_CHARS so it fits comfortably in Setup > USB's right column without overlap. */
static void format_ssd_short_name(volatile usb_ssd_state_t *st, char *out, size_t cap)
{
    char full[96];
    strbuf_t sb;
    sb_init(&sb, full, sizeof(full));

    sb_put_trimmed(&sb, st->vendor, sizeof(st->vendor));
    size_t after_v = sb.len;
    if (st->model[0] != '\0') {
        /* USB-to-NVMe/SATA bridges often split a single model string across the 8-byte
         * SCSI INQUIRY vendor + 16-byte model fields (e.g. "WDC WDS5" + "00G2B0C-00PXH0").
         * Only insert a space when vendor did not fill all 8 non-space chars. */
        if (after_v > 0u && after_v != 8u) sb_putc(&sb, ' ');
        sb_put_trimmed(&sb, st->model, sizeof(st->model));
    }
    if (sb.len == 0u) {
        sb_put_trimmed(&sb, st->product, sizeof(st->product));
    }
    if (sb.len == 0u) {
        sb_puts(&sb, "USB-C SSD");
    }

    size_t max_chars = USB_SSD_NAME_MAX_CHARS;
    if (max_chars + 1u > cap) max_chars = cap - 1u;
    if (sb.len <= max_chars) {
        for (size_t i = 0u; i <= sb.len; i++) out[i] = full[i];
    } else if (max_chars >= 4u) {
        size_t keep = max_chars - 3u;
        for (size_t i = 0u; i < keep; i++) out[i] = full[i];
        out[keep]      = '.';
        out[keep + 1u] = '.';
        out[keep + 2u] = '.';
        out[keep + 3u] = '\0';
    } else {
        out[0] = '\0';
    }
}

/* Hooked at 0x1c14770 (bl 0x1c07fd0) + vtable slots 0x58f7b10 & 0x58f86c0.
 * Called directly by Sony's Main Menu row renderer (scr7001_1003_presenter @ 0x221bc28)
 * and menu_blackbelt_list (0x1c02614) to populate right-side value text for every row.
 *
 * IMPORTANT: Sony's public MenuDB API (0x1c14748 -> 0x1c07fd0) receives the public
 * menu_item_id (mapped to leaf_id via MenuDB vt+0x740 @ 0x1c10f20 / table 0x8ff8f40):
 *   - 0x448 -> leaf 0x45b (USB硬盘名称 @ 0x596b050)
 *   - 0x44b -> leaf 0x45e (USB连接速率 @ 0x5960400)
 * (0x45b/0x45e as public IDs belong to unrelated stock leaves 0x46e/0x471 and MUST
 * forward untouched to stock_get_menu_value_text!) */
#define USB_MENU_ITEM_ID_SSD_NAME   0x448u
#define USB_MENU_ITEM_ID_LINK_SPEED 0x44bu

__attribute__((visibility("default")))
uint32_t usb_get_menu_value_text_hook(void *menu_db, uint32_t mid, void *out_var_container)
{
    if (mid == USB_MENU_ITEM_ID_SSD_NAME) {
        /* USB硬盘名称 (public menu_item_id 0x448 -> leaf 0x45b) */
        volatile usb_ssd_state_t *st = usb_ap_get_state();
        if (!st || !st->enabled) {
            clear_menu_vars(out_var_container);
            return USB_SID_DASH; /* "-" */
        }
        uint8_t ustate = st->usb_state;
        uint8_t online = st->media_online;
        if (online || ustate == USB_SSD_STATE_READY) {
            char name_buf[32];
            format_ssd_short_name(st, name_buf, sizeof(name_buf));
            set_menu_var0_text(out_var_container, name_buf);
            return USB_SID_FMT_VAR1; /* "${v1}" -> live SSD model name */
        }
        clear_menu_vars(out_var_container);
        if (ustate == USB_SSD_STATE_LINKING) return USB_SID_STATUS_LINKING;
        if (ustate == USB_SSD_STATE_EJECTING || ustate == USB_SSD_STATE_EJECTED) {
            return USB_SID_STATUS_EJECTED;
        }
        return USB_SID_STATUS_DISCONNECTED;
    }

    if (mid == USB_MENU_ITEM_ID_LINK_SPEED) {
        /* USB连接速率 (public menu_item_id 0x44b -> leaf 0x45e) */
        volatile usb_ssd_state_t *st = usb_ap_get_state();
        if (!st || !st->enabled) {
            clear_menu_vars(out_var_container);
            return USB_SID_DASH; /* "-" */
        }
        uint8_t ustate = st->usb_state;
        uint8_t online = st->media_online;
        uint32_t speed = st->speed_mbps;
        if (speed >= 10000u) {
            clear_menu_vars(out_var_container);
            return USB_SID_SPEED_10G;  /* "10 Gbps" */
        }
        if (speed >= 5000u) {
            clear_menu_vars(out_var_container);
            return USB_SID_SPEED_5G;   /* "5 Gbps" */
        }
        if (speed >= 480u) {
            clear_menu_vars(out_var_container);
            return USB_SID_SPEED_480M; /* "480 Mbps" */
        }
        if (speed > 0u) {
            char spd_buf[32];
            strbuf_t sb;
            sb_init(&sb, spd_buf, sizeof(spd_buf));
            sb_put_u64(&sb, speed);
            sb_puts(&sb, " Mbps");
            set_menu_var0_text(out_var_container, spd_buf);
            return USB_SID_FMT_VAR1;
        }
        clear_menu_vars(out_var_container);
        if (online || ustate == USB_SSD_STATE_READY) return USB_SID_DASH;
        if (ustate == USB_SSD_STATE_LINKING) return USB_SID_STATUS_LINKING;
        if (ustate == USB_SSD_STATE_EJECTING || ustate == USB_SSD_STATE_EJECTED) {
            return USB_SID_STATUS_EJECTED;
        }
        return USB_SID_STATUS_DISCONNECTED;
    }

    return stock_get_menu_value_text(menu_db, mid, out_var_container);
}

/* Preserve stock single-port A7M4 USB behavior (direct MSC/MTP/Remote via PRM 0x828):
 *   Repurposing leaves 0x45b/0x45c/0x45d/0x45e with col19=1 flipped Sony's dual-port FX3/A1
 *   feature check (id == 0x449) from 0 -> 1 across 37 USB stack sites, popping up the
 *   dual-port "选择USB连接模式 / 已连接到PORT1。" chooser instead of entering MSC.
 *   Returning 0 strictly for id == 0x449 restores 100% stock single-port PC USB while
 *   keeping 0x45d/0x45c/0x45b/0x45e fully visible in Setup > USB. */
__attribute__((visibility("default")))
uint32_t usb_is_supported_hook(void *this_ptr, uint32_t id)
{
    if (id == 0x449u) return 0u;
    return stock_is_supported_inner(this_ptr, id);
}

__attribute__((visibility("default")))
uint32_t usb_is_visible_hook(void *this_ptr, uint32_t id)
{
    if (id == 0x449u) return 0u;
    return stock_is_visible_inner(this_ptr, id);
}

/* Hooked at the 4 callers (0x1ba8e2c/0x1ba8fac/0x1ba9178/0x1ba92f0) of
 * master_input_eventgp_media_screen_screengp_Other_controller::open_screen (0x1b97d78).
 * Suppresses Sony's stock "card inserted/removed -> exit Menu to Live View" transition
 * strictly while inside Main Menu (scr7001_1001..1004 0x2d4..0x2d7, Option List 0x2ed,
 * and Fn/legacy menu screens 0x0c3..0x0cb) during USB SSD recording or immediate toggle-OFF /
 * slot-switch, letting 0x1931d18 (mount) and 0x1931de8 (unmount) complete in the background! */
__attribute__((visibility("default")))
void usb_media_other_open_screen_hook(void *this_ptr, const uint32_t *p_scr1,
                                      const uint32_t *p_scr2, const uint32_t *p_scr3)
{
    if (this_ptr) {
        uint32_t cur_scr = *(const uint32_t *)((const uint8_t *)this_ptr + 0x18u);
        uint32_t dst2 = p_scr2 ? *p_scr2 : 0x4cfu;
        int in_usb_menu = (cur_scr >= 0x2d4u && cur_scr <= 0x2d7u) ||
                          (cur_scr == 0x2edu) ||
                          (cur_scr == 0x0c3u) || (cur_scr == 0x0c4u) ||
                          (cur_scr >= 0x0c8u && cur_scr <= 0x0cbu);
        if (in_usb_menu && dst2 == 0x4cfu) {
            uint32_t sup = __atomic_load_n(&g_usb_suppress_exit_cnt, __ATOMIC_ACQUIRE);
            if (usb_ap_is_enabled() || sup > 0u) {
                if (sup > 0u) {
                    __atomic_store_n(&g_usb_suppress_exit_cnt, sup - 1u, __ATOMIC_RELEASE);
                }
                return;
            }
        }
    }
    stock_media_other_open_screen(this_ptr, p_scr1, p_scr2, p_scr3);
}

/* ============================================================================
 * 4. Inhibit Caution Prompts & Silent Non-Clickable Interception
 * ============================================================================ */

static int trigger_usb_inhibit_caution(uint32_t kind)
{
    void *mgr = native_caution_mgr_ptr;
    if (!mgr) return 0;
    uint16_t cid = (uint16_t)USB_INHIBIT_CAUTION_ID;
    /* Clear ALL upstream + downstream shared 0x0395 owners via head of chain. */
    cdng_inhibit_caution_clear_hook(mgr, (uint32_t)cid);
    __atomic_store_n(&g_usb_caution_kind, kind, __ATOMIC_RELEASE);
    native_inhibit_caution_set(mgr, &cid);
    return 1;
}

/* Called from usb_leaf_disabled_caution_hook (usb_ssd_hooks.S @ 0x01c0ec78).
 * Returns 1 if handled (branch directly to epilogue 0x01c0ec2c), 0 to fall through.
 *
 * For read-only inline status rows MID 0x45b (USB硬盘名称) & MID 0x45e (USB连接速率):
 *   - When OFF (grey): scr7001_1003 ENTER/RIGHT @ 0x2218048 calls 0x1c14efc -> 0x1c0ec78.
 *   - When ON (white): leaf+0x20 == 0x4cf causes scr7001_1003 @ 0x2218054 -> 0x2218364 ->
 *     0x2218048 -> 0x1c14efc -> 0x1c0ec78!
 *   - Returning 1 directly WITHOUT calling trigger_usb_inhibit_caution() makes BOTH rows
 *     100% silent & non-clickable in BOTH ON (white) and OFF (grey) states while staying
 *     fully selectable (orange focus highlight)! */
__attribute__((visibility("default")))
int usb_check_leaf_disabled_caution(const void *leaf)
{
    if (!leaf) {
        __atomic_store_n(&g_usb_caution_kind, 0u, __ATOMIC_RELEASE);
        return 0;
    }
    if (leaf == (const void *)&usb_menu_045b_leaf_va ||
        leaf == (const void *)&usb_menu_045e_leaf_va) {
        __atomic_store_n(&g_usb_caution_kind, 0u, __ATOMIC_RELEASE);
        return 1; /* silent no-op: selectable (orange focus), completely non-clickable! */
    }
    if (leaf == (const void *)&usb_menu_045c_leaf_va) {
        if (!usb_ap_is_enabled()) {
            return trigger_usb_inhibit_caution(2u); /* 请先开启USB硬盘外录。 */
        }
        __atomic_store_n(&g_usb_caution_kind, 0u, __ATOMIC_RELEASE);
        return 0;
    }
    if (!usb_ap_is_enabled()) {
        __atomic_store_n(&g_usb_caution_kind, 0u, __ATOMIC_RELEASE);
        return 0;
    }
    if (leaf == (const void *)&stock_leaf_1113_addr ||
        leaf == (const void *)&stock_leaf_1120_addr ||
        leaf == (const void *)&stock_leaf_1121_addr) {
        return trigger_usb_inhibit_caution(1u); /* USB硬盘外录开启时不可更改。 */
    }
    __atomic_store_n(&g_usb_caution_kind, 0u, __ATOMIC_RELEASE);
    return 0;
}

__attribute__((visibility("default")))
void usb_inhibit_caution_get_data_hook(void *mgr, void *arg1, void *out_buf)
{
    prev_usb_inhibit_caution_get_data(mgr, arg1, out_buf);
    uint32_t kind = __atomic_load_n(&g_usb_caution_kind, __ATOMIC_ACQUIRE);
    if (!kind || !mgr || !out_buf) return;
    uint16_t cur = *(const uint16_t *)((const uint8_t *)mgr + 0x18u);
    if (cur == (uint16_t)USB_INHIBIT_CAUTION_ID) {
        uint32_t idx = (kind >= 1u && kind <= 2u) ? (kind - 1u) : 0u;
        *(const uint32_t **)out_buf = usb_caution_sids[idx];
    } else {
        __atomic_store_n(&g_usb_caution_kind, 0u, __ATOMIC_RELEASE);
    }
}

__attribute__((visibility("default")))
void usb_inhibit_caution_clear_hook(void *mgr, uint32_t id)
{
    if ((uint16_t)id == (uint16_t)USB_INHIBIT_CAUTION_ID) {
        __atomic_store_n(&g_usb_caution_kind, 0u, __ATOMIC_RELEASE);
    }
    prev_usb_inhibit_caution_clear(mgr, id);
}
