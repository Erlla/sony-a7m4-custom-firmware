/*
 * direct_rec_4kff_ap.c — Freestanding AArch64 AP Module (-Oz compact):
 * Still-dial Photo Direct REC 4KFF (5638/5639) -> 0x5002 (3504x2336)
 *
 * Freestanding Stage 1C PH[28] RX / PH[29] RW implementation (+0 B PH[26], 0 CP changes):
 *   - Compiles with -target aarch64-freestanding-none -mcpu=cortex_a53-neon-fp_armv8
 *     -mgeneral-regs-only -mno-outline-atomics -mstrict-align -mbranch-protection=none
 *     -fpie -Oz -fno-optimize-sibling-calls -Wall -Wextra -Werror -ffreestanding
 *     -fno-builtin -fno-stack-protector
 *   - ZERO .data, ZERO static pointers, ZERO dynamic RELAs, ZERO LSE, ZERO FP/SIMD.
 *
 * Concurrency & Ownership Guarantees:
 *   - Single 64-bit atomic `state_gen = ((uint64_t)gen << 32) | state` covering ALL 6 states
 *     (IDLE=0 / STAGING=1 / WAIT_STANDBY=2 / COMMITTING=3 / WAIT_FF_APPLIED=4 / REPLAYING=5)
 *     updated exclusively via ARMv8.0-A 64-bit LL/SC CAS (0 LSE, 100% ABA-immune, zero gap).
 *     All busy states (1, 3, 5) are odd (`st & 1u`); idle/wait states (0, 2, 4) are even.
 *   - `tick_last_gen`, `wait_ticks`, `commit_ms`, `commit_seq_before`, and `sweep_ticks` are
 *     strictly `tick_worker`-exclusive (never written by UI thread).
 *   - Real REC STOP `cmd 0x48` (`0x024f1748 -> drec_rec_stop_48_hook -> r328_stop`) and
 *     `lenswb_power_off_run_hook` invoke `drec_4kff_cancel()`.
 *   - `owned_r358_seq` captures `r358_frontend_state[3]` (`0x093133b4`, never 0 on commit):
 *     disarm ONLY fires when `r358_frontend_state[3] == owned_r358_seq`, so a newer Movie-dial
 *     commit can NEVER be falsely revoked.
 *   - Transparent pre-hook `drec_es_flush_pre_hook` at `0x01f0591c` (`bl 0x09307470`) disarms
 *     stale Direct-REC `owned_r358_seq` synchronously on the `es_flush` thread BEFORE `r326_flush`
 *     runs (even when `ad_mpr_standby == 1` on fast Still->Movie entry; `*direct_rec == 0` skips).
 *   - `drec_4kff_tick()` in `DREC_IDLE` ONLY disarms on Still LV (`*mode == 2 && standby == 0`);
 *     on non-Still modes (`BOOT=1` / `Movie=3` / `Playback=4`) or after a 2 s (`100`-tick) watchdog,
 *     immediately clears `sweep_armed = 0` so 50 Hz can NEVER stay locked indefinitely.
 *   - `disarm_lock` (ARMv8.0 LL/SC) serializes `r350_rearm_on_play_exit(1u)` across UI
 *     `272e738_pre`, `es_flush`, and `tick_worker`.
 */
#if defined(__clang__) && defined(__aarch64__)
#pragma clang attribute push (__attribute__((target("no-neon,no-fp-armv8,no-sha2,no-aes"))), apply_to = function)
#endif

#include <stddef.h>
#include <stdint.h>

#pragma GCC visibility push(hidden)

/* Stock Sony PRM getters (0x028e..../0x028f....) */
extern const volatile uint32_t *drec_native_mode_get(void);       /* 0x028ecdf8 -> *0x07fdb4b8: 1=BOOT, 2=REC_STILL, 3=REC_MOVIE/S&Q, 4=PLAY_STILL */
extern const volatile uint32_t *native_direct_rec_get(void);      /* 0x028ede5c: PRM 0x0237 (0=DirectREC ON, 1=OFF) */
extern const volatile uint32_t *native_format_get(void);          /* 0x028f3ee0: 6=HS4K, 7=S4K */
extern const volatile uint32_t *native_hs_frame_get(void);        /* 0x028f3f58: 0=60p, 1=50p */
extern const volatile uint32_t *native_frame_get(void);           /* 0x028f3f80: 0=60p, 1=50p */
extern const volatile uint32_t *native_apsc_get(void);            /* 0x028f5290: 0=On(.act) */
extern const volatile uint32_t *native_apsc_set_get(void);        /* 0x028f52a4: 0=On(.set), 1=Auto, 2=Off */
extern const volatile uint32_t *native_mr_slot_get(void);         /* 0x028ea800: 0=dial, non-0=MR slot */
extern const volatile uint32_t *native_mr_sub_get(void);          /* 0x028ea878: 0=none, non-0=M1..M4 */

/* PH[26] / mainline adapter & CDNG exports */
extern uint32_t ap_cdng_menu_get_mode(void);
extern int      ap_cdng_should_block_mpr_rec_cmd(void);
extern int      og_live_movie_active(void);
extern int      og_sq_mode_active(void);
extern int      og_r358_commit_ff(uint32_t alias);
extern void     main_rec_start_guard_43(uint64_t mgr, uint32_t id, uint64_t data, uint32_t flags);

extern const volatile uint32_t ad_phase;
extern const volatile uint32_t ad_applied_mode;
extern const volatile uint32_t ad_saved_mode;
extern const volatile uint32_t ad_mr_loading;
extern const volatile uint32_t ad_mpr_standby;
extern const volatile uint32_t ad_rec_active;
extern const volatile uint32_t ad_writer_busy;
extern volatile uint32_t       ad_mr_recall_pending;
extern volatile uint32_t       ad_deferred_ff_only;

/* R334 / R358 / R359 fixed AP addresses */
extern const volatile uint32_t r358_frontend_state[4];            /* 0x093133a8: [0]=phase, [1]=applied, [2]=err, [3]=seq */
extern const volatile uint32_t r334_restore_state_sym[12];        /* 0x09314b90: [0]=loaded, [1]=wanted, [2]=pending */
extern uint32_t orig_ue_check_file7(uint32_t *obs);               /* 0x09306b2c: ue_check_file7 */
extern void     r334_load_intent(void);                           /* 0x0930ccc0: lock-free /setting/uc4k60.intent load */
extern uint64_t r359_now(void);                                   /* 0x093810dc: CLOCK_MONOTONIC ms + 1 (0 on err) */
extern int      r359_switch_guard_active(void);                   /* 0x09381010: auto-disarms when phase==0 ready */
extern void     r359_switch_guard_disarm(void);                   /* 0x09381000: stlr wzr, [guard_seq] */
extern void     r350_rearm_on_play_exit(uint32_t arg);            /* 0x09381f3c: disarm applied & arm rs->pending=1 */
extern int      r359_is_normal_movie_mode(void);                  /* 0x09383560 */
extern int      r359_is_ff_frame_rate(void);                      /* 0x093835f8 */
extern void     r328_start(uint64_t mgr, uint32_t id, uint64_t data, uint32_t flags); /* 0x093821ac */
extern void     r328_stop(uint64_t mgr, uint32_t id, uint64_t data, uint32_t flags);  /* 0x09382258 */

#pragma GCC visibility pop

enum {
    DREC_IDLE            = 0u,
    DREC_STAGING         = 1u,
    DREC_WAIT_STANDBY    = 2u,
    DREC_COMMITTING      = 3u,
    DREC_WAIT_FF_APPLIED = 4u,
    DREC_REPLAYING       = 5u,

    /* Real A7M4 *0x07fdb4b8 system_mode enum: 0=INIT, 1=BOOT, 2=REC_STILL, 3=REC_MOVIE/S&Q, 4=PLAY_STILL */
    DREC_SYS_MODE_REC_STILL = 2u,

    DREC_RAW_HS4K        = 6u,
    DREC_RAW_S4K         = 7u,
    DREC_ALIAS_FF_S4K    = 0x1606u,
    DREC_ALIAS_FF_HS4K   = 0x1607u,

    DREC_STANDBY_TMO_MS    = 1200u,
    DREC_STANDBY_TMO_TICKS = 60u,
    DREC_APPLY_TMO_MS      = 1000u,
    DREC_APPLY_TMO_TICKS   = 50u,
    DREC_SWEEP_TMO_TICKS   = 100u,
    DREC_DISARM_MAX_SPINS  = 1000000u,

    /* drec_try_replay rflags */
    DREC_RF_FALLBACK        = 1u,
    DREC_RF_KEEP_OG         = 2u,
    DREC_RF_DROP_ON_FAIL    = 4u,

    /* drec_try_disarm_still_r358 dflags */
    DREC_DF_CLEAR_CLEAN     = 1u,
    DREC_DF_CHECK_STANDBY   = 2u,
};

/* Contiguous diagnostic word indices inside g_drec.w[0..11]:
 *   w[0..1] unused (state/gen live in state_gen); w[2]=sweep_armed; w[3..8]=counters;
 *   w[9] unused (derived from state==DREC_REPLAYING); w[10]=disarm_lock; w[11]=owned_r358_seq. */
enum {
    DREC_W_STATE            = 0u,
    DREC_W_GEN              = 1u,
    DREC_W_SWEEP_ARMED      = 2u,
    DREC_W_DEFERS           = 3u,
    DREC_W_COMMITS          = 4u,
    DREC_W_REPLAYS_FF       = 5u,
    DREC_W_REPLAYS_FALLBACK = 6u,
    DREC_W_CANCELS          = 7u,
    DREC_W_RECOVERIES       = 8u,
    DREC_W_REPLAYING        = 9u,
    DREC_W_DISARM_LOCK      = 10u,
    DREC_W_OWNED_SEQ        = 11u,
    DREC_W_COUNT            = 12u,
};

typedef struct {
    uint64_t mgr;
    uint32_t id;
    uint32_t flags;
    uint32_t has_data;
    uint32_t data_val;
} drec_snap_t;

typedef struct {
    volatile uint64_t state_gen;       /* +0x00: packed (uint64_t)gen << 32 | state */
    volatile uint32_t w[DREC_W_COUNT]; /* +0x08..+0x34: w[10]=disarm_lock, w[11]=owned_r358_seq */

    /* UI-written during STAGING, immutable while state != IDLE (WAIT_*, COMMITTING, REPLAYING) */
    drec_snap_t snap;
    uint64_t    start_ms;

    /* Strictly tick_worker-exclusive (NEVER read or written by UI thread!) */
    uint32_t tick_last_gen;
    uint32_t wait_ticks;
    uint64_t commit_ms;
    uint32_t commit_seq_before;
    uint32_t sweep_ticks;
} drec_4kff_state_t;

_Static_assert(offsetof(drec_4kff_state_t, state_gen) == 0u, "state_gen offset");
_Static_assert(offsetof(drec_4kff_state_t, w) + DREC_W_DISARM_LOCK * 4u == 0x30u, "disarm_lock offset");
_Static_assert(offsetof(drec_4kff_state_t, w) + DREC_W_OWNED_SEQ * 4u == 0x34u, "owned_r358_seq offset for ASM");

/* Zero-initialized .bss in PH[29] RW (hidden linkage so inline ASM pre-hook resolves PC-relatively) */
__attribute__((visibility("hidden"), used)) drec_4kff_state_t g_drec;

static inline uint32_t drec_sg_state(uint64_t sg) { return (uint32_t)sg; }
static inline uint32_t drec_sg_gen(uint64_t sg)   { return (uint32_t)(sg >> 32); }

static __attribute__((noinline)) void drec_inc(uint32_t idx) {
    (void)__atomic_add_fetch(&g_drec.w[idx], 1u, __ATOMIC_RELAXED);
}

/* Pure ARMv8.0-A 64-bit LL/SC CAS returning previous value (prev == expected means success). */
static __attribute__((noinline)) uint64_t drec_cas_sg(uint64_t expected, uint64_t desired) {
    uint64_t old;
    uint32_t st;
    __asm__ volatile(
        "1:\n"
        "  ldaxr %0, [%2]\n"
        "  cmp   %0, %3\n"
        "  b.ne  2f\n"
        "  stlxr %w1, %4, [%2]\n"
        "  cbnz  %w1, 1b\n"
        "  b     3f\n"
        "2:\n"
        "  clrex\n"
        "3:\n"
        : "=&r"(old), "=&r"(st)
        : "r"(&g_drec.state_gen), "r"(expected), "r"(desired)
        : "cc", "memory"
    );
    return old;
}

/* Pure ARMv8.0-A LL/SC atomic clear of state bits -> DREC_IDLE (preserves gen). */
static __attribute__((noinline)) void drec_drop_busy_to_idle(int count_cancel) {
    uint64_t cur, next;
    uint32_t st;
    __asm__ volatile(
        "1:\n"
        "  ldaxr %0, [%3]\n"
        "  and   %1, %0, #0xffffffff00000000\n"
        "  stlxr %w2, %1, [%3]\n"
        "  cbnz  %w2, 1b\n"
        : "=&r"(cur), "=&r"(next), "=&r"(st)
        : "r"(&g_drec.state_gen)
        : "memory"
    );
    if (count_cancel)
        drec_inc(DREC_W_CANCELS);
}

static __attribute__((noinline)) int drec_ad_busy(void) {
    return ((__atomic_load_n(&ad_phase, __ATOMIC_ACQUIRE) |
             __atomic_load_n(&ad_mr_loading, __ATOMIC_ACQUIRE)) != 0u) ? 1 : 0;
}

static __attribute__((noinline)) int drec_og_active(void) {
    return ((__atomic_load_n(&ad_applied_mode, __ATOMIC_ACQUIRE) |
             __atomic_load_n(&ad_saved_mode, __ATOMIC_ACQUIRE)) != 0u) ? 1 : 0;
}

static __attribute__((noinline)) void drec_clear_ad_flags(void) {
    __atomic_store_n(&ad_mr_recall_pending, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&ad_deferred_ff_only, 0u, __ATOMIC_RELEASE);
}

static __attribute__((noinline)) void drec_clear_ownership(void) {
    __atomic_store_n(&g_drec.w[DREC_W_OWNED_SEQ], 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&g_drec.w[DREC_W_SWEEP_ARMED], 0u, __ATOMIC_RELEASE);
}

static __attribute__((noinline)) void drec_arm_owned_seq(uint32_t seq) {
    if (seq == 0u)
        return;
    __atomic_store_n(&g_drec.w[DREC_W_OWNED_SEQ], seq, __ATOMIC_RELEASE);
    __atomic_store_n(&g_drec.w[DREC_W_SWEEP_ARMED], 1u, __ATOMIC_RELEASE);
    g_drec.sweep_ticks = 0u;
}

/* Exact match for R359 is_manual_apsc_crop (0x093836dc): distinguishes explicit APS-C/S35=ON
 * (*act==0 && *set==0) from Sony's forced 4K 60p/50p crop (*act==0 && *set in {1=Auto,2=Off}). */
static __attribute__((noinline)) int drec_common_gates_ok(uint32_t *out_fmt) {
    if (ap_cdng_menu_get_mode() != 0u || og_sq_mode_active() != 0 ||
        drec_ad_busy() != 0 || drec_og_active() != 0)
        return 0;

    /* Strictly exclude Still Body MR1..3 and Still Card M1..M4 (non-zero sub or mr_slot). */
    const volatile uint32_t *p = native_mr_sub_get();
    if (p && *p != 0u)
        return 0;
    p = native_mr_slot_get();
    if (p && *p != 0u)
        return 0;

    p = native_format_get();
    if (!p)
        return 0;
    uint32_t fmt = *p;
    if (fmt != DREC_RAW_HS4K && fmt != DREC_RAW_S4K)
        return 0;
    p = (fmt == DREC_RAW_HS4K) ? native_hs_frame_get() : native_frame_get();
    if (!p || *p > 1u)
        return 0;

    p = native_apsc_get();
    if (p && *p == 0u) {
        p = native_apsc_set_get();
        if (p && *p == 0u)
            return 0;
    }

    if (out_fmt)
        *out_fmt = fmt;
    return 1;
}

static __attribute__((noinline)) int drec_timed_out(uint64_t t0, uint64_t now,
                                                    uint32_t ticks, int is_apply) {
    uint32_t lim_ms    = is_apply ? DREC_APPLY_TMO_MS    : DREC_STANDBY_TMO_MS;
    uint32_t lim_ticks = is_apply ? DREC_APPLY_TMO_TICKS : DREC_STANDBY_TMO_TICKS;
    if (t0 != 0u && now != 0u && now >= t0 && (now - t0) >= (uint64_t)lim_ms)
        return 1;
    return (ticks >= lim_ticks) ? 1 : 0;
}

/* Atomically transitions expected sg0 -> (gen+1, DREC_REPLAYING), runs cmd 0x43 replay
 * with zero handoff gap (g_drec.snap is immutable under DREC_REPLAYING), then drops to IDLE. */
static __attribute__((noinline)) void drec_try_replay(uint64_t sg0,
                                                      const volatile uint32_t *direct_p,
                                                      uint32_t rflags) {
    uint64_t next = (sg0 & 0xffffffff00000000ull) + ((1ull << 32) | DREC_REPLAYING);
    if (drec_cas_sg(sg0, next) != sg0) {
        if (rflags & DREC_RF_DROP_ON_FAIL)
            drec_drop_busy_to_idle(1);
        return;
    }
    int drop_cancel = 1;
    if (*direct_p == 0u) {
        drec_snap_t s = g_drec.snap;
        uint32_t local_data = s.data_val;
        uint64_t data_arg   = s.has_data ? (uint64_t)(uintptr_t)&local_data : 0ull;
        int is_fb   = (rflags & DREC_RF_FALLBACK) ? 1 : 0;
        int keep_og = (rflags & DREC_RF_KEEP_OG)  ? 1 : 0;

        drec_inc(is_fb ? DREC_W_REPLAYS_FALLBACK : DREC_W_REPLAYS_FF);
        if (!keep_og) {
            if (is_fb)
                r359_switch_guard_disarm();
            drec_clear_ad_flags();
        }

        if (is_fb && !keep_og &&
            __atomic_load_n(&r358_frontend_state[0], __ATOMIC_ACQUIRE) != 0u &&
            drec_ad_busy() == 0 && !ap_cdng_should_block_mpr_rec_cmd()) {
            r328_start(s.mgr, s.id, data_arg, s.flags);
        } else {
            main_rec_start_guard_43(s.mgr, s.id, data_arg, s.flags);
        }
        drop_cancel = 0;
    }
    drec_drop_busy_to_idle(drop_cancel);
}

/* Pure ARMv8.0-A LL/SC try-lock / bounded spin-wait on g_drec.w[DREC_W_DISARM_LOCK] (unpeeled). */
static __attribute__((noinline)) int drec_acquire_disarm_lock(int ui_wait) {
    uint32_t tries = ui_wait ? DREC_DISARM_MAX_SPINS : 1u;
    uint32_t acquired;
    uint32_t tmp;
    __asm__ volatile(
        "1:\n"
        "  ldaxr %w0, [%3]\n"
        "  cbnz  %w0, 2f\n"
        "  stxr  %w1, %w4, [%3]\n"
        "  cbnz  %w1, 1b\n"
        "  mov   %w0, #1\n"
        "  b     3f\n"
        "2:\n"
        "  clrex\n"
        "  subs  %w2, %w2, #1\n"
        "  b.eq  4f\n"
        "  yield\n"
        "  b     1b\n"
        "4:\n"
        "  mov   %w0, wzr\n"
        "3:\n"
        : "=&r"(acquired), "=&r"(tmp), "+r"(tries)
        : "r"(&g_drec.w[DREC_W_DISARM_LOCK]), "r"(1u)
        : "cc", "memory"
    );
    return (int)acquired;
}

/* Serializes r350_rearm_on_play_exit(1u) across UI (272e738_pre), es_flush (drec_es_flush_pre_hook),
 * and tick_worker (drec_4kff_tick) via ARMv8.0-A LL/SC disarm_lock.
 * Strictly gated by owned_r358_seq == r358_frontend_state[3] so newer Movie-dial commits are
 * NEVER revoked! */
static __attribute__((noinline)) void drec_try_disarm_still_r358(int ui_wait, uint32_t dflags) {
    if (!drec_acquire_disarm_lock(ui_wait))
        return;

    const volatile uint32_t *r358 = r358_frontend_state;
    __asm__("" : "+r"(r358));
    uint32_t owned   = __atomic_load_n(&g_drec.w[DREC_W_OWNED_SEQ], __ATOMIC_ACQUIRE);
    uint32_t cur_seq = __atomic_load_n(&r358[3], __ATOMIC_ACQUIRE);

    if (owned == 0u || cur_seq != owned) {
        drec_clear_ownership();
    } else if (!(dflags & DREC_DF_CHECK_STANDBY) ||
               __atomic_load_n(&ad_mpr_standby, __ATOMIC_ACQUIRE) == 0u) {
        uint32_t ph  = __atomic_load_n(&r358[0], __ATOMIC_ACQUIRE);
        uint32_t app = __atomic_load_n(&r358[1], __ATOMIC_ACQUIRE);
        if (ph == 0u && app == 1u) {
            r350_rearm_on_play_exit(1u);
            drec_clear_ownership();
            drec_inc(DREC_W_RECOVERIES);
        } else if ((dflags & DREC_DF_CLEAR_CLEAN) && ph == 0u && app == 0u) {
            drec_clear_ownership();
        }
    }

    __atomic_store_n(&g_drec.w[DREC_W_DISARM_LOCK], 0u, __ATOMIC_RELEASE);
}

/* Slow path for transparent es_flush pre-hook (0x01f0591c -> drec_es_flush_pre_hook -> 0x09307470).
 * Runs synchronously BEFORE r326_flush; does NOT gate on ad_mpr_standby==0 because on fast
 * Still->Movie entry, on_enter_rec(0) may already have set ad_mpr_standby=1 while r358[3]
 * still holds our stale Direct-REC owned_r358_seq. Active Direct REC (*direct_rec==0) skips! */
__attribute__((visibility("hidden"), noinline, used))
void drec_es_flush_pre_slow(void) {
    const volatile uint32_t *direct_p = native_direct_rec_get();
    if (!direct_p || *direct_p == 0u)
        return;
    drec_try_disarm_still_r358(1, DREC_DF_CLEAR_CLEAN);
}

/* Transparent ARMv8.0-A pre-hook at 0x01f0591c (replaces `bl 0x09307470`) + compact cmd 0x48 hook:
 *   - Fast path (owned_r358_seq @ g_drec+0x34 == 0): preserves ALL x0..x30, sp, nzcv -> b 0x09307470.
 *   - Slow path (owned_r358_seq != 0): saves ALL x0..x18, nzcv, x29, x30 (16B-aligned sp),
 *     calls drec_es_flush_pre_slow(), restores ALL regs + nzcv -> b 0x09307470. */
__asm__(
    ".section .text.drec_es_flush_pre_hook,\"ax\",@progbits\n"
    ".balign 4\n"
    ".global drec_es_flush_pre_hook\n"
    ".type drec_es_flush_pre_hook, %function\n"
    "drec_es_flush_pre_hook:\n"
    "  sub  sp, sp, #0x10\n"
    "  stp  x16, x17, [sp]\n"
    "  adrp x16, g_drec\n"
    "  add  x16, x16, :lo12:g_drec\n"
    "  add  x16, x16, #0x34\n"
    "  ldar w17, [x16]\n"
    "  cbnz w17, 1f\n"
    "  ldp  x16, x17, [sp], #0x10\n"
    "  b    r358_es_flush_tramp\n"
    "1:\n"
    "  sub  sp, sp, #0xa0\n"
    "  stp  x0,  x1,  [sp, #0x00]\n"
    "  stp  x2,  x3,  [sp, #0x10]\n"
    "  stp  x4,  x5,  [sp, #0x20]\n"
    "  stp  x6,  x7,  [sp, #0x30]\n"
    "  stp  x8,  x9,  [sp, #0x40]\n"
    "  stp  x10, x11, [sp, #0x50]\n"
    "  stp  x12, x13, [sp, #0x60]\n"
    "  stp  x14, x15, [sp, #0x70]\n"
    "  stp  x18, x29, [sp, #0x80]\n"
    "  mrs  x9, nzcv\n"
    "  stp  x9,  x30, [sp, #0x90]\n"
    "  bl   drec_es_flush_pre_slow\n"
    "  ldp  x9,  x30, [sp, #0x90]\n"
    "  msr  nzcv, x9\n"
    "  ldp  x18, x29, [sp, #0x80]\n"
    "  ldp  x14, x15, [sp, #0x70]\n"
    "  ldp  x12, x13, [sp, #0x60]\n"
    "  ldp  x10, x11, [sp, #0x50]\n"
    "  ldp  x8,  x9,  [sp, #0x40]\n"
    "  ldp  x6,  x7,  [sp, #0x30]\n"
    "  ldp  x4,  x5,  [sp, #0x20]\n"
    "  ldp  x2,  x3,  [sp, #0x10]\n"
    "  ldp  x0,  x1,  [sp, #0x00]\n"
    "  add  sp, sp, #0xa0\n"
    "  ldp  x16, x17, [sp], #0x10\n"
    "  b    r358_es_flush_tramp\n"
    ".size drec_es_flush_pre_hook, . - drec_es_flush_pre_hook\n"
    "\n"
    ".section .text.drec_rec_stop_48_hook,\"ax\",@progbits\n"
    ".balign 4\n"
    ".global drec_rec_stop_48_hook\n"
    ".type drec_rec_stop_48_hook, %function\n"
    "drec_rec_stop_48_hook:\n"
    "  stp  x0,  x1,  [sp, #-0x30]!\n"
    "  stp  x2,  x3,  [sp, #0x10]\n"
    "  str  x30,      [sp, #0x20]\n"
    "  bl   drec_4kff_cancel\n"
    "  ldr  x30,      [sp, #0x20]\n"
    "  ldp  x2,  x3,  [sp, #0x10]\n"
    "  ldp  x0,  x1,  [sp], #0x30\n"
    "  b    r328_stop\n"
    ".size drec_rec_stop_48_hook, . - drec_rec_stop_48_hook\n"
    ".text\n"
);

__attribute__((visibility("default")))
int drec_4kff_is_active(void) {
    return ((drec_sg_state(__atomic_load_n(&g_drec.state_gen, __ATOMIC_ACQUIRE)) |
             __atomic_load_n(&g_drec.w[DREC_W_SWEEP_ARMED], __ATOMIC_ACQUIRE)) != 0u) ? 1 : 0;
}

__attribute__((visibility("default")))
void drec_4kff_on_272e738_pre(void) {
    if (__atomic_load_n(&g_drec.w[DREC_W_OWNED_SEQ], __ATOMIC_ACQUIRE) == 0u)
        return;
    const volatile uint32_t *mode_p = drec_native_mode_get();
    if (!mode_p || *mode_p != DREC_SYS_MODE_REC_STILL)
        return;
    drec_try_disarm_still_r358(1, DREC_DF_CHECK_STANDBY);
}

/* Pure ARMv8.0-A LL/SC cancel: bumps gen, preserves odd busy states (1,3,5), drops 2,4 -> 0. */
__attribute__((visibility("default")))
void drec_4kff_cancel(void) {
    uint64_t old, next, hi;
    uint32_t st, old_st;
    __asm__ volatile(
        "1:\n"
        "  ldaxr %0, [%5]\n"
        "  and   %2, %0, #0xffffffff00000000\n"
        "  mov   %w4, %w0\n"
        "  tst   %w4, #1\n"
        "  csel  %w1, %w4, wzr, ne\n"
        "  orr   %1, %2, %1\n"
        "  add   %1, %1, %6\n"
        "  stlxr %w3, %1, [%5]\n"
        "  cbnz  %w3, 1b\n"
        : "=&r"(old), "=&r"(next), "=&r"(hi), "=&r"(st), "=&r"(old_st)
        : "r"(&g_drec.state_gen), "r"(1ull << 32)
        : "cc", "memory"
    );
    if (old_st == DREC_WAIT_STANDBY || old_st == DREC_WAIT_FF_APPLIED)
        drec_inc(DREC_W_CANCELS);
}

__attribute__((visibility("default")))
int drec_4kff_on_rec_start_43(uint64_t mgr, uint32_t id, uint64_t data, uint32_t flags) {
    if (mgr == 0u || id != 0x43u)
        return 0;

    const volatile uint32_t *direct_p = native_direct_rec_get();
    if (!direct_p || *direct_p != 0u)
        return 0;

    drec_4kff_state_t *d = &g_drec;
    __asm__("" : "+r"(d));
    if (drec_sg_state(__atomic_load_n(&d->state_gen, __ATOMIC_ACQUIRE)) != DREC_IDLE)
        return 1;

    const volatile uint32_t *r358 = r358_frontend_state;
    __asm__("" : "+r"(r358));
    if ((__atomic_load_n(&r358[0], __ATOMIC_ACQUIRE) |
         __atomic_load_n(&r358[1], __ATOMIC_ACQUIRE)) != 0u || !drec_common_gates_ok(NULL))
        return 0;

    const volatile uint32_t *r334 = r334_restore_state_sym;
    __asm__("" : "+r"(r334));
    if (__atomic_load_n(&r334[0], __ATOMIC_ACQUIRE) == 0u)
        r334_load_intent();
    if (__atomic_load_n(&r334[1], __ATOMIC_ACQUIRE) != 1u)
        return 0;

    uint64_t cur = __atomic_load_n(&d->state_gen, __ATOMIC_ACQUIRE);
    uint64_t staged;
    for (;;) {
        if (drec_sg_state(cur) != DREC_IDLE)
            return 1;
        staged = cur + ((1ull << 32) | DREC_STAGING);
        uint64_t prev = drec_cas_sg(cur, staged);
        if (prev == cur)
            break;
        cur = prev;
    }

    d->snap.mgr      = mgr;
    d->snap.id       = id;
    d->snap.flags    = flags;
    d->snap.has_data = (data != 0u) ? 1u : 0u;
    d->snap.data_val = (data != 0u) ? *(const uint32_t *)(uintptr_t)data : 0u;
    d->start_ms      = r359_now();

    if (drec_cas_sg(staged, staged + 1u) == staged)
        drec_inc(DREC_W_DEFERS);
    else
        drec_drop_busy_to_idle(1);
    return 1;
}

static __attribute__((noinline)) void drec_tick_idle(drec_4kff_state_t *d) {
    __asm__("" : "+r"(d));
    if (__atomic_load_n(&d->w[DREC_W_SWEEP_ARMED], __ATOMIC_ACQUIRE) == 0u)
        return;
    uint32_t owned = __atomic_load_n(&d->w[DREC_W_OWNED_SEQ], __ATOMIC_ACQUIRE);
    if (owned == 0u || __atomic_load_n(&r358_frontend_state[3], __ATOMIC_ACQUIRE) != owned) {
        drec_clear_ownership();
        return;
    }
    const volatile uint32_t *direct_p = native_direct_rec_get();
    const volatile uint32_t *mode_p   = drec_native_mode_get();
    if (!direct_p || *direct_p == 0u || !mode_p)
        return;
    if (*mode_p != DREC_SYS_MODE_REC_STILL) {
        /* Non-Still mode (BOOT=1 / Movie=3 / Playback=4): immediately drop 50 Hz keep-awake while
         * keeping owned_r358_seq intact for synchronous drec_es_flush_pre_hook / 272e738. */
        __atomic_store_n(&d->w[DREC_W_SWEEP_ARMED], 0u, __ATOMIC_RELEASE);
        return;
    }
    if (__atomic_load_n(&ad_mpr_standby, __ATOMIC_ACQUIRE) == 0u)
        drec_try_disarm_still_r358(0, DREC_DF_CLEAR_CLEAN | DREC_DF_CHECK_STANDBY);
    if (__atomic_load_n(&d->w[DREC_W_SWEEP_ARMED], __ATOMIC_ACQUIRE) != 0u &&
        ++d->sweep_ticks >= DREC_SWEEP_TMO_TICKS) {
        __atomic_store_n(&d->w[DREC_W_SWEEP_ARMED], 0u, __ATOMIC_RELEASE);
    }
}

static __attribute__((noinline)) void drec_tick_active(drec_4kff_state_t *d, uint64_t sg0) {
    __asm__("" : "+r"(d));
    const volatile uint32_t *direct_p = native_direct_rec_get();
    if (!direct_p || *direct_p != 0u) {
        uint64_t next = (sg0 & 0xffffffff00000000ull) + (1ull << 32);
        if (drec_cas_sg(sg0, next) == sg0)
            drec_inc(DREC_W_CANCELS);
        return;
    }

    uint64_t start_ms = d->start_ms;
    if (__atomic_load_n(&d->state_gen, __ATOMIC_ACQUIRE) != sg0)
        return;

    uint32_t g0 = drec_sg_gen(sg0);
    if (d->tick_last_gen != g0) {
        d->tick_last_gen     = g0;
        d->wait_ticks        = 0u;
        d->commit_ms         = 0u;
        d->commit_seq_before = 0u;
    }
    uint32_t ticks = ++d->wait_ticks;
    uint64_t now   = r359_now();
    const volatile uint32_t *r358 = r358_frontend_state;
    __asm__("" : "+r"(r358));

    if (drec_sg_state(sg0) == DREC_WAIT_STANDBY) {
        if (drec_timed_out(start_ms, now, ticks, 0)) {
            drec_try_replay(sg0, direct_p, DREC_RF_FALLBACK);
            return;
        }
        if (__atomic_load_n(&ad_mpr_standby, __ATOMIC_ACQUIRE) == 0u ||
            og_live_movie_active() == 0) {
            return;
        }

        uint32_t fmt = 0u;
        if (!drec_common_gates_ok(&fmt) ||
            r359_is_normal_movie_mode() == 0 ||
            r359_is_ff_frame_rate() == 0 ||
            __atomic_load_n(&r334_restore_state_sym[1], __ATOMIC_ACQUIRE) != 1u) {
            uint32_t rf = DREC_RF_FALLBACK | (drec_og_active() ? DREC_RF_KEEP_OG : 0u);
            drec_try_replay(sg0, direct_p, rf);
            return;
        }

        if (__atomic_load_n(&r358[0], __ATOMIC_ACQUIRE) != 0u ||
            __atomic_load_n(&r358[1], __ATOMIC_ACQUIRE) == 1u) {
            if (drec_cas_sg(sg0, sg0 + 2u) == sg0) {
                drec_arm_owned_seq(__atomic_load_n(&r358[3], __ATOMIC_ACQUIRE));
                d->commit_ms  = now;
                d->wait_ticks = 0u;
            }
            return;
        }

        uint64_t exp = sg0 + 1u; /* DREC_WAIT_STANDBY (2) -> DREC_COMMITTING (3) */
        if (drec_cas_sg(sg0, exp) != sg0)
            return;

        drec_clear_ad_flags();
        uint32_t seq_before = __atomic_load_n(&r358[3], __ATOMIC_ACQUIRE);
        d->commit_seq_before = seq_before;
        drec_inc(DREC_W_COMMITS);

        int rc = og_r358_commit_ff((fmt == DREC_RAW_HS4K) ? DREC_ALIAS_FF_HS4K : DREC_ALIAS_FF_S4K);

        uint32_t seq_after = __atomic_load_n(&r358[3], __ATOMIC_ACQUIRE);
        if (seq_after != 0u && seq_after != seq_before)
            drec_arm_owned_seq(seq_after);

        if (rc == 0 && *direct_p == 0u) {
            if (drec_cas_sg(exp, exp + 1u) == exp) {
                d->commit_ms  = r359_now();
                d->wait_ticks = 0u;
            } else {
                drec_drop_busy_to_idle(1);
            }
            return;
        }

        drec_try_replay(exp, direct_p, DREC_RF_FALLBACK | DREC_RF_DROP_ON_FAIL);
        return;
    }

    uint32_t ph  = __atomic_load_n(&r358[0], __ATOMIC_ACQUIRE);
    uint32_t app = __atomic_load_n(&r358[1], __ATOMIC_ACQUIRE);
    uint32_t err = __atomic_load_n(&r358[2], __ATOMIC_ACQUIRE);
    uint32_t seq = __atomic_load_n(&r358[3], __ATOMIC_ACQUIRE);

    if (__atomic_load_n(&d->w[DREC_W_OWNED_SEQ], __ATOMIC_ACQUIRE) == 0u &&
        seq != 0u && seq != d->commit_seq_before) {
        drec_arm_owned_seq(seq);
    }

    if (ph == 0u && app == 1u && r359_switch_guard_active() == 0 && drec_ad_busy() == 0) {
        drec_try_replay(sg0, direct_p, 0u);
        return;
    }

    if ((ph == 0u && app == 0u && err != 0u) ||
        drec_timed_out(d->commit_ms, now, ticks, 1)) {
        drec_try_replay(sg0, direct_p, DREC_RF_FALLBACK);
    }
}

__attribute__((visibility("default")))
void drec_4kff_tick(void) {
    drec_4kff_state_t *d = &g_drec;
    __asm__("" : "+r"(d));
    uint64_t sg0 = __atomic_load_n(&d->state_gen, __ATOMIC_ACQUIRE);
    uint32_t st  = drec_sg_state(sg0);
    if (st == DREC_IDLE)
        drec_tick_idle(d);
    else if (st == DREC_WAIT_STANDBY || st == DREC_WAIT_FF_APPLIED)
        drec_tick_active(d, sg0);
}

/* Mask ue_check_file7 bit 1 (0x052c agg inhibit) & bit 3 (PRM 0x10ff)
 * ONLY during pre-recording Still-dial Direct REC standby while COMMITTING / WAIT_FF_APPLIED.
 * Strictly preserves bit 0 (debug), bit 2 (per-value inhibit), bit 4/5 (slot1/2 writing),
 * and NEVER masks active recording/writing or Normal Movie mode. */
__attribute__((visibility("default")))
uint32_t drec_ue_check_file7_hook(uint32_t *obs) {
    uint32_t mask = orig_ue_check_file7(obs);
    if (mask == 0u || (mask & ~0x0Au) != 0u)
        return mask;
    uint32_t st = drec_sg_state(__atomic_load_n(&g_drec.state_gen, __ATOMIC_ACQUIRE));
    if (st != DREC_COMMITTING && st != DREC_WAIT_FF_APPLIED)
        return mask;
    if ((__atomic_load_n(&ad_rec_active, __ATOMIC_ACQUIRE) |
         __atomic_load_n(&ad_writer_busy, __ATOMIC_ACQUIRE)) != 0u)
        return mask;
    const volatile uint32_t *direct_p = native_direct_rec_get();
    if (!direct_p || *direct_p != 0u)
        return mask;
    if (obs) {
        obs[1] = 0u;
        obs[3] = 0u;
        obs[6] = 0u;
    }
    return 0u;
}

/* Unified read-only diagnostic getter (0..11). */
__attribute__((visibility("default")))
uint32_t drec_diag_get(uint32_t idx) {
    uint64_t sg = __atomic_load_n(&g_drec.state_gen, __ATOMIC_ACQUIRE);
    if (idx == DREC_W_STATE)     return drec_sg_state(sg);
    if (idx == DREC_W_GEN)       return drec_sg_gen(sg);
    if (idx == DREC_W_REPLAYING) return (drec_sg_state(sg) == DREC_REPLAYING) ? 1u : 0u;
    if (idx >= DREC_W_COUNT)     return 0u;
    return __atomic_load_n(&g_drec.w[idx], __ATOMIC_ACQUIRE);
}

#if defined(__clang__) && defined(__aarch64__)
#pragma clang attribute pop
#endif
