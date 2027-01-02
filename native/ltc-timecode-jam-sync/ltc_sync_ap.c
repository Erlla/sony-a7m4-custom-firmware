/*
 * ltc_sync_ap.c — Freestanding AArch64 AP Module for v6.82 Part C:
 * 3.5mm Mic-In One-Shot SMPTE 12M LTC Timecode Jam-Sync (Sony ILCE-7M4 6.02).
 *
 * Deployed into Stage 1C PH[28] RX (0x09400000) / PH[29] RW (0x09420000), AP-only:
 *   - CP +0 B, av-cam.bin +0 B, 0 new ext2 files/inodes, 0 background daemons.
 *   - 0.00% idle CPU & 0 B idle mmap (short-lived pthread spawned strictly on OK click).
 *   - Strictly compiled freestanding PIC (-mcpu=cortex_a53-neon-fp_armv8 -mgeneral-regs-only
 *     -mno-outline-atomics -mstrict-align -fpie -Os/-O2 -Wall -Wextra -Werror):
 *     0 .data, 0 relocs, 0 ARMv8.1 LSE atomics, 0 FP/SIMD, 0 libc dependencies.
 *
 * Mandatory safety guardrails enforced:
 *   1. Boot-once 3 dynamic OSAL QIDs (adt_qid, dmm_qid, bb_qid), NEVER freed.
 *   2. Bounded timeouts on ALL OSAL receives (300-500 ms; NEVER infinite -1).
 *   3. Exact cdng_audio.c ADT flow[5] sequence: pre-drain -> 0x1000 -> 0x1001(1) ->
 *      overflow-safe PA [0x400000000, 0x500000000) /dev/mem O_SYNC mmap -> unconditional
 *      DmmFreeUnit(0x0061003C, 0x0023) + osal_free_msg on EVERY 0x3000 -> 0x1001(0) STOP ->
 *      final 64-msg drain -> munmap + close(/dev/mem).
 *   4. Audio front-end auto-assist (0x0322 OutPinMute, 0x033f Wind NR, 0x0339 RecLevel < 4)
 *      unconditionally saved & restored on BOTH success AND timeout/error/Warm Suspend abort.
 *   5. Strict conflict guards (CinemaDNG REC, Movie/S&Q REC, USB Streaming, non-Movie/S&Q
 *      Standby, double-click, Warm Suspend) checked in menu_disabled, on click, and right
 *      before UIPC 0x200d / 0x0404.
 *   6. Dual-channel (L & R independently decoded) fixed-point SMPTE 12M bi-phase mark
 *      decoder (23.976/24/25/29.97/29.97DF/30, 50p 0..24, 60p 0..29), consecutive-2-frame
 *      monotonic verification, sample_idx + 960 kHz cre_time jitter-cancelled latency
 *      compensation, nanosleep frame-edge alignment, and UIPC 0x200d (0x400/0x401/0x402/0x404)
 *      + PRM sync under recursive lock 0x02ee71e8/0x02ee6ec4.
 */
/* Strictly enforce zero FP/SIMD registers & instructions even when built with
 * build_stage1c.py's -mcpu=cortex_a53-neon-fp_armv8 (where Zig's +aes/+sha2
 * features otherwise re-enable NEON/FP in LLVM 19!) or -O2 -mcpu=generic. */
#if defined(__clang__) && defined(__aarch64__)
#pragma clang attribute push (__attribute__((target("no-neon,no-fp-armv8,no-sha2,no-aes"))), apply_to = function)
#endif

#include "ltc_sync_ap.h"
#ifdef STAGE1C_SHARED_UTIL
#include "stage1c_util.h"
#endif
#include <stddef.h>
#include <stdint.h>

/* =========================================================================
 * 1. External Bindings (PC-Relative via Stage 1C Linker Script; 0 GOT)
 * ========================================================================= */
#pragma GCC visibility push(hidden)

/* Disassembly-verified A7M4 appFw.so OSAL & dynamic loader PLTs */
extern int32_t ltc_plt_osal_dynamic_id(uint32_t cmd, uint32_t pool_id, void *out_qid);        /* 0x017164f0 */
extern int32_t ltc_plt_osal_alloc(uint32_t qid, void **msg, uint32_t sz, uint32_t wait);      /* 0x01718130 */
extern int32_t ltc_plt_osal_set_src(void *msg, uint32_t src_qid);                             /* 0x017153f0 */
extern int32_t ltc_plt_osal_send(uint32_t qid, void *msg);                                    /* 0x017169c0 */
extern int32_t ltc_plt_osal_rcv_tmo(uint32_t qid, void **out_msg, uint32_t tmo_ms);           /* 0x01716820 */
extern int32_t ltc_plt_osal_free(uint32_t qid, void *msg);                                    /* 0x01718450 */
extern void   *ltc_plt_dlsym(void *handle, const char *symbol);                               /* 0x017166a0 */

/* Verified recursive PRM lock/notify/observer/NVRAM-flush & mode/conflict/format/audio/TC getters */
extern void                    ltc_stock_prm_lock(void *guard);               /* 0x02ee71e8 */
extern void                    ltc_stock_prm_unlock(void *guard);             /* 0x02ee6ec4 */
extern void                    ltc_stock_prm_notify(uint32_t prm_id);         /* 0x0256d4ec */
extern void                    ltc_stock_prm_observer_notify(uint32_t prm_id);/* 0x0256c714 -> 0x0256c550(id, 1) */
extern void                    ltc_stock_nvram_flush(void);                   /* 0x0252fb04 */

extern int                     ap_cdng_is_recording(void);                    /* PH[26] CinemaDNG REC */
extern uint32_t                ltc_cdng_interlock_active(void);               /* PH[26] -> ap_cdng_interlock_active */
extern int                     ltc_usb_is_recording(void);                    /* usb_menu_045d_disabled (MPR 0x1006) */
extern const volatile uint32_t cdng_carrier_sync_pending;                     /* PH[27] 1 while RAW carrier sync pending */
extern const volatile uint32_t ad_mr_loading;                                 /* PH[27] 1 while MR load in progress */
extern const volatile uint32_t ad_mr_recall_pending;                          /* PH[27] 1 while MR recall pending */
extern int                     og_movie_adapter_busy(void);                   /* PH[26] 1 while OG/FF adapter busy */
extern int                     k32_carrier_busy(void);                        /* PH[28] 1 while 3.2K/S35 async switch busy */
extern int                     ltc_stock_is_recording_183f394(void);    /* 0x0183f394 (stock PTP 0xD0D3 gate) */
extern const volatile uint32_t *ltc_prm_usb_streaming_state(void);        /* 0x028ed3c0 */
extern int                     ltc_is_usb_streaming_delayed(void);        /* 0x0193285c (takes 0x02ee71e8) */
extern const volatile uint32_t *ltc_prm_usb_streaming_delayed_ptr(void);  /* 0x0291b578 (lock-free [0x0805ea18]) */
extern const volatile uint32_t *ltc_native_mode_get(void);              /* 0x028ecdf8 (system_mode 0x7fdb4b8) */
extern const volatile uint32_t *ltc_native_exposure_mode_get(void);     /* 0x02909cc8 */

extern const volatile uint32_t *ltc_native_ntsc_get(void);              /* 0x0290a420 (0=NTSC, 1=PAL) */
extern const volatile uint32_t *ltc_native_format_get(void);            /* 0x028f3ee0 (6..10) */
extern const volatile uint32_t *ltc_native_hs_frame_get(void);          /* 0x028f3f58 (PRM 0x52f) */
extern const volatile uint32_t *ltc_native_frame_get(void);             /* 0x028f3f80 (PRM 0x530) */
extern const volatile uint32_t *ltc_native_shd_frame_get(void);         /* 0x028f3fa8 (PRM 0x531) */
extern const volatile uint32_t *ltc_native_si4k_frame_get(void);        /* 0x028f3fd0 (PRM 0x532) */
extern const volatile uint32_t *ltc_native_sihd_frame_get(void);        /* 0x028f3ff8 (PRM 0x533) */
extern int                     ltc_native_sq_is_24p(void);              /* 0x01930488 (S&Q Rec FPS 0x028f4548..4638 == 4) */

extern const volatile uint32_t *ltc_prm_audio_rec_get(void);            /* 0x028f6320 (PRM 0x614: 0=ON, 1=OFF) */
extern const volatile uint32_t *ltc_prm_rec_level_get(void);            /* 0x028f6348 (PRM 0x615: 0..31) */
extern const volatile uint32_t *ltc_prm_wind_nr_get(void);              /* 0x028f6398 (PRM 0x617: 0..4) */
extern const volatile uint32_t *ltc_prm_jack_mic_get(void);             /* 0x028fcba0 (PRM 0x907: 0=OFF, 1=ON) */

/* AP adf_set_input (0x035c0df0..0x035c0f18) dedup cache (PC-relative ADRP+LDRB, 0 GOT/relocs!) */
extern const volatile uint8_t   ltc_adf_cache_type;                     /* 0x08a932a0 */
extern const volatile uint8_t   ltc_adf_cache_ch;                       /* 0x05d40412 */
extern const volatile uint8_t   ltc_adf_cache_bit_depth;                /* 0x08a93338 */
extern const volatile uint8_t   ltc_adf_cache_delay_change;             /* 0x08a93368 */
extern const volatile uint8_t   ltc_adf_cache_flag;                     /* 0x08a93388 */

extern volatile uint32_t       *ltc_prm_df_mode_ptr(void);              /* 0x028f6500 (PRM 0x620: 0=DF, 1=NDF, 2="-") */
extern void                    *ltc_prm_df_mode_meta(void);             /* 0x028f6514 (+0x08 shadow ptr) */
extern volatile uint32_t       *ltc_prm_tc_run_ptr(void);               /* 0x028f6528 (PRM 0x621: 0=Rec, 1=Free) */
extern void                    *ltc_prm_tc_run_meta(void);              /* 0x028f653c (+0x08 shadow ptr) */
extern volatile uint32_t       *ltc_prm_tc_mode_ptr(void);              /* 0x028f6550 (PRM 0x622: 0=Preset, 1=Regen) */
extern void                    *ltc_prm_tc_mode_meta(void);             /* 0x028f6564 (+0x08 shadow ptr) */
extern volatile uint32_t       *ltc_prm_scr1003_refresh_ptr(void);      /* 0x02916fa8 (PRM 0x1b83 @ 0x08059970) */
extern void                    *ltc_prm_scr1003_refresh_meta(void);     /* 0x02916fbc (0x08059978, +0x08 shadow ptr) */

/* v6.84/v6.85 Item 3: Sony hardware RTC (udate_get_date_time; live TC fetched via CP 0xE9 "LTCT") */
extern int32_t                  ltc_udate_get_date_time(ltc_ds_date_time_t *out); /* 0x03797334 -> 0x03796df8 (0 == OK) */

/* Native Caution / MenuDB / Repaint helpers & Stage 1C chains */
extern void     native_inhibit_caution_set(void *mgr, const uint16_t *cid);                    /* 0x019225e4 */
extern void    *native_caution_mgr_ptr;                                                        /* 0x075aabb8 */
extern void     lwb_native_menu_state_refresh_item(void *ctrl, uint32_t pub_id);               /* 0x01c1ec5c */
extern uint8_t  ltc_menu_00aa_leaf_va;                                                         /* 0x05979f50 */

extern uint32_t prev_ltc_get_menu_value_text(void *menu_db, uint32_t pub_id, void *var_cont);  /* -> usb_get_menu_value_text_hook */
extern uint32_t prev_ltc_get_menu_help_text(void *menu_db, uint32_t pub_id);                   /* -> lenswb_get_menu_help_text_hook */
extern uint32_t prev_ltc_is_item_disabled_direct(void *menu_db, uint32_t pub_id);              /* -> stock 0x01c0e334 */
extern void     prev_ltc_inhibit_caution_get_data(void *mgr, void *arg1, void *out_buf);       /* -> main */
extern void     prev_ltc_inhibit_caution_clear(void *mgr, uint32_t id);                        /* -> main */
extern void     ltc_head_inhibit_caution_clear(void *mgr, uint32_t id);                        /* -> cdng_inhibit_caution_clear_hook (head of 0x0395 chain!) */
extern int      prev_ltc_scr1003_vt10(void *ctrl, void *ev_ctx, uint32_t ev_id);               /* -> lenswb_scr1003_vt10_hook */
extern void     prev_ltc_power_off_run(void *self);                                            /* -> stock 0x034b84b0 */
extern void     prev_ltc_power_on_run(void *self);                                             /* -> stock 0x034ba5c0 */
extern void     prev_ltc_power_off_cancel_run(void *self);                                     /* -> stock 0x034ba328 */

#pragma GCC visibility pop

typedef int (*ltc_pthread_create_fn)(unsigned long *tid, const void *attr,
                                     void *(*start)(void *), void *arg);
typedef int (*ltc_pthread_join_fn)(unsigned long tid, void **retval);

/* =========================================================================
 * 2. Direct Linux AArch64 Syscalls & Freestanding Utilities
 * ========================================================================= */
#define LTC_NR_OPENAT            56L
#define LTC_NR_CLOSE             57L
#define LTC_NR_NANOSLEEP         101L
#define LTC_NR_CLOCK_GETTIME     113L
#define LTC_NR_SCHED_SETAFFINITY 122L
#define LTC_NR_MUNMAP            215L
#define LTC_NR_MMAP              222L

#define LTC_AT_FDCWD             (-100L)
#define LTC_O_RDWR               2L
#define LTC_O_CLOEXEC            02000000L
#define LTC_O_SYNC               04010000L
#define LTC_PROT_RW              3L
#define LTC_MAP_SHARED           1L
#define LTC_CLOCK_MONOTONIC      1L

typedef struct {
    int64_t tv_sec;
    int64_t tv_nsec;
} ltc_timespec_t;

#ifndef STAGE1C_SHARED_UTIL
static inline long ltc_sys2(long nr, long a0, long a1) {
    register long x8 __asm__("x8") = nr;
    register long x0 __asm__("x0") = a0;
    register long x1 __asm__("x1") = a1;
    __asm__ volatile("svc #0" : "+r"(x0) : "r"(x8), "r"(x1) : "memory");
    return x0;
}
#endif

static inline long ltc_sys3(long nr, long a0, long a1, long a2) {
    register long x8 __asm__("x8") = nr;
    register long x0 __asm__("x0") = a0;
    register long x1 __asm__("x1") = a1;
    register long x2 __asm__("x2") = a2;
    __asm__ volatile("svc #0" : "+r"(x0) : "r"(x8), "r"(x1), "r"(x2) : "memory");
    return x0;
}

static inline long ltc_sys4(long nr, long a0, long a1, long a2, long a3) {
    register long x8 __asm__("x8") = nr;
    register long x0 __asm__("x0") = a0;
    register long x1 __asm__("x1") = a1;
    register long x2 __asm__("x2") = a2;
    register long x3 __asm__("x3") = a3;
    __asm__ volatile("svc #0" : "+r"(x0) : "r"(x8), "r"(x1), "r"(x2), "r"(x3) : "memory");
    return x0;
}

static inline long ltc_sys6(long nr, long a0, long a1, long a2, long a3, long a4, long a5) {
    register long x8 __asm__("x8") = nr;
    register long x0 __asm__("x0") = a0;
    register long x1 __asm__("x1") = a1;
    register long x2 __asm__("x2") = a2;
    register long x3 __asm__("x3") = a3;
    register long x4 __asm__("x4") = a4;
    register long x5 __asm__("x5") = a5;
    __asm__ volatile("svc #0" : "+r"(x0) : "r"(x8), "r"(x1), "r"(x2), "r"(x3), "r"(x4), "r"(x5) : "memory");
    return x0;
}

#ifdef STAGE1C_SHARED_UTIL
#define ltc_memzero s1c_memzero
#define ltc_memcpy  s1c_memcpy
#define ltc_sleep_us s1c_sleep_us

static uint64_t ltc_monotonic_us(void) {
    uint64_t us = 0ULL;
    return s1c_monotonic_us(&us) ? us : 0ULL;
}
#else
static __attribute__((noinline)) void ltc_memzero(void *dst, size_t n) {
    uint8_t *p = (uint8_t *)dst;
    for (size_t i = 0u; i < n; i++) p[i] = 0u;
}

static __attribute__((noinline)) void ltc_memcpy(void *dst, const void *src, size_t n) {
    uint8_t *d = (uint8_t *)dst;
    const uint8_t *s = (const uint8_t *)src;
    for (size_t i = 0u; i < n; i++) d[i] = s[i];
}

static uint64_t ltc_monotonic_us(void) {
    ltc_timespec_t ts;
    ts.tv_sec = 0;
    ts.tv_nsec = 0;
    if (ltc_sys2(LTC_NR_CLOCK_GETTIME, LTC_CLOCK_MONOTONIC, (long)&ts) < 0L || ts.tv_sec < 0) {
        return 0u;
    }
    return (uint64_t)ts.tv_sec * 1000000ULL + (uint64_t)(ts.tv_nsec / 1000L);
}

static void ltc_sleep_us(uint32_t us) {
    if (us == 0u) return;
    ltc_timespec_t req;
    req.tv_sec  = (int64_t)(us / 1000000u);
    req.tv_nsec = (int64_t)(us % 1000000u) * 1000L;
    (void)ltc_sys2(LTC_NR_NANOSLEEP, (long)&req, 0L);
}
#endif

/* Pure uint32_t caution table (ZERO pointers -> ZERO relocs under -fpie!) */
static const uint32_t ltc_caution_sids[6][4] = {
    { LTC_SID_CAUT_OK,     LTC_SID_EMPTY, LTC_SID_EMPTY, LTC_SID_EMPTY }, /* 1: LTC_CAUT_OK */
    { LTC_SID_CAUT_NO_LTC, LTC_SID_EMPTY, LTC_SID_EMPTY, LTC_SID_EMPTY }, /* 2: LTC_CAUT_NO_LTC */
    { LTC_SID_CAUT_LEVEL,  LTC_SID_EMPTY, LTC_SID_EMPTY, LTC_SID_EMPTY }, /* 3: LTC_CAUT_LEVEL */
    { LTC_SID_CAUT_MODE,   LTC_SID_EMPTY, LTC_SID_EMPTY, LTC_SID_EMPTY }, /* 4: LTC_CAUT_MODE */
    { LTC_SID_CAUT_REC,    LTC_SID_EMPTY, LTC_SID_EMPTY, LTC_SID_EMPTY }, /* 5: LTC_CAUT_REC */
    { LTC_SID_CAUT_USBSTR, LTC_SID_EMPTY, LTC_SID_EMPTY, LTC_SID_EMPTY }, /* 6: LTC_CAUT_USBSTR */
};

static const char ltc_dev_mem_path[]    = "/dev/mem";
static const char ltc_sym_pt_create[]   = "pthread_create";
static const char ltc_sym_pt_join[]     = "pthread_join";

/* =========================================================================
 * 3. Zero-Initialized .bss State (PH[29] RW, ~1 KiB total, 0 .data!)
 * ========================================================================= */
typedef struct {
    volatile uint32_t lock;             /* Leaf spinlock for RAM state / formatted string */
    volatile uint32_t join_lock;        /* Serializes pthread_join reaping (UI / tick / suspend) */

    /* Boot-once dynamic OSAL QIDs (NEVER freed — Guardrail #1!) */
    uint32_t          adt_qid;
    uint32_t          dmm_qid;
    uint32_t          bb_qid;

    /* Worker lifecycle */
    volatile uint32_t state;            /* ltc_state_e */
    volatile uint32_t last_err;         /* ltc_err_e */
    volatile uint32_t abort_req;        /* 1 -> abort capture / sleep immediately */
    volatile uint32_t suspended;        /* 1 -> Warm Suspend in progress */
    volatile uint32_t worker_done;      /* 1 -> worker exited, ready to pthread_join */
    volatile uint32_t worker_tid_valid; /* 1 -> worker_tid holds an unjoined pthread_t */
    unsigned long     worker_tid;

    /* UI synchronization & 0x0395 caution ownership */
    volatile uint32_t ui_rev;           /* Monotonic counter bumped on state/value changes */
    uint32_t          ui_seen_rev_1003; /* Last ui_rev painted by scr1003_vt10_hook */
    volatile uint32_t pending_caution;  /* Worker -> UI thread completion popup (ltc_caution_kind_e) */
    volatile uint32_t caution_kind;     /* Active 0x0395 owner kind (ltc_caution_kind_e) */
    volatile uint64_t pending_caution_us;   /* CLOCK_MONOTONIC timestamp when pending_caution armed */
    volatile uint64_t last_scr1003_tick_us; /* CLOCK_MONOTONIC timestamp of last scr7001_1003 UI tick */

    /* Tunable pipeline latency overrides (0 -> defaults 80,000 us / 2,000 us) */
    uint32_t          pipe_delay_override_us;
    uint32_t          uipc_delay_override_us;
    uint32_t          delay_override_valid;

    /* Worker-local /dev/mem O_SYNC cached mapping (closed & unmapped on worker exit) */
    int               mem_fd;           /* stored as (fd + 1), 0 == closed */
    void             *map_va;
    uint64_t          map_pg;
    size_t            map_len;

    /* Last synced timecode & pre-formatted right-side "${v1}" string (<= 16 chars) */
    ltc_tc_t          last_tc;
    char              last_val_text[24];

    /* Telemetry / diagnostic counters */
    volatile uint32_t sync_count;
    volatile uint32_t pkt_count;
    volatile uint32_t dmm_free_count;
    volatile uint32_t discont_count;

    /* Worker-exclusive dual-channel decoder (placed in PH[29] .bss -> zero stack bloat!) */
    ltc_dual_dec_t    dec;

    /* v6.84/v6.85 Item 3: Automatic Free-Run TC Catch-Up on S&Q Exit */
    volatile uint32_t  sq_tc_lock;              /* Leaf RAM lock for tracked/anchor state */
    volatile uint32_t  sq_tc_state;             /* ltc_sq_tc_state_e */
    volatile uint32_t  sq_tc_worker_op;         /* ltc_sq_tc_worker_op_e */
    volatile uint32_t  sq_tc_abort_req;         /* 1 -> abort catch-up/fetch worker */
    volatile uint32_t  sq_tc_worker_done;       /* 1 -> S&Q TC worker exited, ready to join */
    volatile uint32_t  sq_tc_worker_tid_valid;  /* 1 -> sq_tc_worker_tid holds unjoined pthread_t */
    volatile uint32_t  sq_tc_manual_cancel;     /* 1 -> explicit manual TC preset or LTC jam-sync */
    unsigned long      sq_tc_worker_tid;

    /* Boot-once dynamic AP QID dedicated to CP 0xE9 "LTCT" GET_TC (NEVER freed!) */
    uint32_t           tc_qid;
    uint32_t           tc_ipc_seq;

    uint8_t            sq_tracked_valid;
    uint8_t            sq_tracked_fps_base;
    uint8_t            sq_tracked_df;
    uint8_t            sq_pause_from_hook;
    uint8_t            sq_suspend_udate_valid;
    volatile uint8_t   sq_suspend_pending_wake;
    uint8_t            sq_suspend_wake_retries;
    uint8_t            sq_had_carrier_wait;

    uint32_t           sq_tracked_rate_num;
    uint32_t           sq_tracked_rate_den;
    uint64_t           sq_enter_grace_start_us;
    uint64_t           sq_pause_mono_us;
    uint64_t           sq_fetch_pause_mono_us;

    ltc_tc_t           sq_anchor_tc;
    uint32_t           sq_anchor_rate_num;
    uint32_t           sq_anchor_rate_den;
    uint64_t           sq_anchor_mono_us;
    uint64_t           sq_anchor_accum_suspend_us;

    uint64_t           sq_settle_start_mono_us;
    uint64_t           sq_cancel_mismatch_start_us;
    uint64_t           sq_carrier_wait_start_us;
    uint64_t           sq_rate_mismatch_start_us;
    ltc_ds_date_time_t sq_suspend_sleep_udate;

    volatile uint32_t  sq_tc_catchup_count;
    volatile uint32_t  sq_tc_cancel_count;
    volatile uint32_t  sq_tc_fetch_ok_count;
    volatile uint32_t  sq_tc_fetch_fail_count;
    ltc_tc_t           sq_tc_last_target_tc;
} ltc_ap_state_t;

static ltc_ap_state_t g_ltc;

static inline void ltc_lock_acquire(void) {
    while (__atomic_exchange_n(&g_ltc.lock, 1u, __ATOMIC_ACQUIRE) != 0u) {
        /* leaf RAM critical section only */
    }
}

static inline void ltc_lock_release(void) {
    __atomic_store_n(&g_ltc.lock, 0u, __ATOMIC_RELEASE);
}

static inline void ltc_sq_tc_lock_acquire(void) {
    while (__atomic_exchange_n(&g_ltc.sq_tc_lock, 1u, __ATOMIC_ACQUIRE) != 0u) {
        /* leaf RAM critical section only */
    }
}

static inline void ltc_sq_tc_lock_release(void) {
    __atomic_store_n(&g_ltc.sq_tc_lock, 0u, __ATOMIC_RELEASE);
}

/* =========================================================================
 * 4. Strict Conflict & Mode Guards + Camera Base-FPS / PRM Snapshots
 * ========================================================================= */
static int ltc_is_movie_exp_mode(uint32_t em) {
    return ((em >= 5u && em <= 9u) || em == 15u) ? 1 : 0;
}

static int ltc_is_sq_exp_mode(uint32_t em) {
    return ((em >= 10u && em <= 14u) || em == 16u) ? 1 : 0;
}

static int ltc_is_movie_or_sq_live_mode(void) {
    uint64_t guard = 0u;
    ltc_stock_prm_lock(&guard);
    const volatile uint32_t *mode_p = ltc_native_mode_get();
    const volatile uint32_t *em_p   = ltc_native_exposure_mode_get();
    uint32_t sys_mode = mode_p ? *mode_p : 0u;
    uint32_t exp_mode = em_p   ? *em_p   : 0u;
    ltc_stock_prm_unlock(&guard);

    return (sys_mode == 3u && (ltc_is_movie_exp_mode(exp_mode) || ltc_is_sq_exp_mode(exp_mode))) ? 1 : 0;
}

static int ltc_is_adt_stolen(void) {
    if (ap_cdng_is_recording() != 0) {
        return 1;
    }
    const volatile uint32_t *usb_st = ltc_prm_usb_streaming_state();
    if ((usb_st && *usb_st != 0u) || ltc_is_usb_streaming_delayed() != 0) {
        return 1;
    }
    return 0;
}

/* Returns LTC_ERR_NONE if Movie/S&Q Standby & conflict-free, else exact ltc_err_e. */
static uint32_t ltc_check_conflict_guard(void) {
    /* 1. CinemaDNG recording OR RAW Video enabled in standby (prevents ADT flow[5] collision!) */
    if (ap_cdng_is_recording() != 0 || ltc_cdng_interlock_active() != 0u) {
        return LTC_ERR_REC;
    }
    /* 2. Movie/S&Q recording (!standby): real MPR 0x1006 OR stock PTP 0xD0D3 gate */
    if (ltc_usb_is_recording() != 0 || ltc_stock_is_recording_183f394() != 0) {
        return LTC_ERR_REC;
    }
    /* 3. USB Streaming (UVC/UAC): PRM 0x028ed3c0 OR delayed-stream 0x0193285c */
    const volatile uint32_t *usb_st = ltc_prm_usb_streaming_state();
    if ((usb_st && *usb_st != 0u) || ltc_is_usb_streaming_delayed() != 0) {
        return LTC_ERR_USB_STREAM;
    }
    /* 4. Movie / S&Q Standby ONLY under recursive PRM lock 0x02ee71e8/0x02ee6ec4 */
    if (!ltc_is_movie_or_sq_live_mode()) {
        return LTC_ERR_MODE;
    }
    return LTC_ERR_NONE;
}

static uint32_t ltc_err_to_caution(uint32_t err) {
    if (err == LTC_ERR_REC)        return LTC_CAUT_REC;
    if (err == LTC_ERR_USB_STREAM) return LTC_CAUT_USBSTR;
    if (err == LTC_ERR_MODE)       return LTC_CAUT_MODE;
    if (err == LTC_ERR_LEVEL)      return LTC_CAUT_LEVEL;
    if (err == LTC_ERR_NO_LTC || err == LTC_ERR_IPC) return LTC_CAUT_NO_LTC;
    return LTC_CAUT_NONE;
}

typedef struct {
    uint32_t is_sq;
    uint32_t cam_base_fps;  /* 24, 25, or 30 */
    uint32_t cam_df_prm;    /* PRM 0x620: 0=DF, 1=NDF, 2="-" */
    uint32_t cam_tc_run;    /* PRM 0x621: 0=Rec Run, 1=Free Run */
    uint32_t cam_tc_mode;   /* PRM 0x622: 0=Preset, 1=Regenerate */
    uint32_t audio_rec;     /* PRM 0x614: 0=ON, 1=OFF */
    uint32_t rec_level;     /* PRM 0x615: 0..31 */
    uint32_t wind_nr;       /* PRM 0x617: 0..4 */
    uint32_t jack_mic;      /* PRM 0x907: 0=unplugged, 1=3.5mm plugged */
    uint8_t  adf_orig_type; /* AP adf_set_input dedup cache 0x08a932a0 */
    uint8_t  pad[3];
} ltc_cam_snapshot_t;

static void ltc_snapshot_camera_prms(ltc_cam_snapshot_t *out) {
    ltc_memzero(out, sizeof(*out));
    uint64_t guard = 0u;
    ltc_stock_prm_lock(&guard);

    const volatile uint32_t *em_p   = ltc_native_exposure_mode_get();
    const volatile uint32_t *ntsc_p = ltc_native_ntsc_get();
    const volatile uint32_t *fmt_p  = ltc_native_format_get();

    uint32_t em   = em_p   ? *em_p   : 0u;
    uint32_t ntsc = ntsc_p ? *ntsc_p : 0u; /* 0 = NTSC, 1 = PAL */
    uint32_t fmt  = fmt_p  ? *fmt_p  : 7u;

    out->is_sq = ltc_is_sq_exp_mode(em) ? 1u : 0u;

    /* Determine active Movie/S&Q base TC rate (24 / 25 / 30):
     *   PAL (ntsc == 1) -> always 25 (covers 25p, 50p, 100p).
     *   NTSC (ntsc == 0) in S&Q -> query Sony's native S&Q Rec FPS helper 0x01930488
     *     (which reads S&Q format 0x01c16870 + S&Q Rec FPS PRMs 0x028f4548..0x028f4638).
     *   NTSC (ntsc == 0) in Movie -> inspect active Movie format's frame-rate PRM. */
    if (ntsc == 1u) {
        out->cam_base_fps = 25u;
    } else if (out->is_sq != 0u) {
        out->cam_base_fps = 30u; /* refined cleanly outside lock below via 0x01930488 */
    } else {
        const volatile uint32_t *fp = 0;
        if (fmt == 6u)      fp = ltc_native_hs_frame_get();
        else if (fmt == 7u) fp = ltc_native_frame_get();
        else if (fmt == 8u) fp = ltc_native_shd_frame_get();
        else if (fmt == 9u) fp = ltc_native_si4k_frame_get();
        else if (fmt == 10u) fp = ltc_native_sihd_frame_get();
        else                fp = ltc_native_frame_get();

        uint32_t fps_raw = fp ? *fp : 2u;
        if (fps_raw == 4u) {
            out->cam_base_fps = 24u;
        } else if (fps_raw == 1u || fps_raw == 3u || fps_raw == 6u) {
            out->cam_base_fps = 25u;
        } else {
            out->cam_base_fps = 30u;
        }
    }

    const volatile uint32_t *df_p   = ltc_prm_df_mode_ptr();
    const volatile uint32_t *run_p  = ltc_prm_tc_run_ptr();
    const volatile uint32_t *tcm_p  = ltc_prm_tc_mode_ptr();
    const volatile uint32_t *arec_p = ltc_prm_audio_rec_get();
    const volatile uint32_t *lvl_p  = ltc_prm_rec_level_get();
    const volatile uint32_t *wnr_p  = ltc_prm_wind_nr_get();
    const volatile uint32_t *jm_p   = ltc_prm_jack_mic_get();

    out->cam_df_prm    = df_p   ? *df_p   : 1u;
    out->cam_tc_run    = run_p  ? *run_p  : 0u;
    out->cam_tc_mode   = tcm_p  ? *tcm_p  : 0u;
    out->audio_rec     = arec_p ? *arec_p : 0u;
    out->rec_level     = lvl_p  ? *lvl_p  : 16u;
    out->wind_nr       = wnr_p  ? *wnr_p  : 3u;
    out->jack_mic      = jm_p   ? *jm_p   : 0u;
    out->adf_orig_type = ltc_adf_cache_type;

    ltc_stock_prm_unlock(&guard);

    /* Query S&Q Rec FPS (0x01930488 acquires recursive 0x02ee71e8 internally) */
    if (ntsc == 0u && out->is_sq != 0u) {
        out->cam_base_fps = (ltc_native_sq_is_24p() != 0) ? 24u : 30u;
    }
}

static void ltc_write_prm_u32_synced(volatile uint32_t *val_ptr, void *meta_ptr,
                                     uint32_t prm_id, uint32_t new_val) {
    uint32_t changed = 0u;
    uint64_t guard = 0u;
    ltc_stock_prm_lock(&guard);
    if (val_ptr) {
        if (*val_ptr != new_val) {
            *val_ptr = new_val;
            changed = 1u;
        }
    }
    if (meta_ptr) {
        volatile uint32_t *sh = *(volatile uint32_t * const *)((const uint8_t *)meta_ptr + 8u);
        if (sh) {
            *sh = new_val;
        }
    }
    if (changed) {
        /* Matches stock TC setters 0x01ca8648/0x01ca873c/0x01ca8830 verbatim:
         * queue NVRAM deque (0x0256d4ec) AND dispatch AP PRM observers (0x0256c714). */
        ltc_stock_prm_notify(prm_id);
        ltc_stock_prm_observer_notify(prm_id);
    }
    ltc_stock_prm_unlock(&guard);
}

/* =========================================================================
 * 5. Fixed-Point Dual-Channel SMPTE 12M Bi-Phase Mark LTC Decoder
 *    (Pure integer, zero FP/SIMD, zero heap, polarity-invariant)
 * ========================================================================= */
static uint32_t ltc_seed_bit_len_q8(uint32_t fps_base) {
    if (fps_base == 24u) return 6400u; /* 25.000 samp/bit @ 48 kHz */
    if (fps_base == 25u) return 6144u; /* 24.000 samp/bit @ 48 kHz */
    return 5120u;                      /* 20.000 samp/bit @ 48 kHz */
}

static uint8_t ltc_classify_fps(uint32_t bit_len_q8, uint8_t ff_seen,
                                const ltc_tc_t *prev_opt, uint8_t curr_ff, uint8_t df) {
    /* Confirm via exact frame-wrap when observed, else classify via bit_len_q8 thresholds */
    if (prev_opt && prev_opt->valid) {
        if (prev_opt->ff == 23u && curr_ff == 0u && !df) return 24u;
        if (prev_opt->ff == 24u && curr_ff == 0u && !df) return 25u;
        if (prev_opt->ff == 29u && (curr_ff == 0u || (df && curr_ff == 2u))) return 30u;
    }
    uint8_t fps;
    if (bit_len_q8 < 5632u) {
        fps = 30u;
    } else if (bit_len_q8 < 6272u) {
        fps = 25u;
    } else {
        fps = 24u;
    }
    if (ff_seen >= 25u) fps = 30u;
    else if (ff_seen == 24u && fps < 25u) fps = 25u;
    if (df) fps = 30u;
    return fps;
}

static void ltc_ch_init(ltc_ch_dec_t *c, uint32_t seed_q8) {
    ltc_memzero(c, sizeof(*c));
    c->bit_len_q8 = seed_q8;
}

__attribute__((visibility("default")))
void ltc_decoder_init(ltc_dual_dec_t *dec, uint32_t seed_fps_base) {
    if (!dec) return;
    uint32_t seed = ltc_seed_bit_len_q8(seed_fps_base);
    ltc_ch_init(&dec->ch[0], seed);
    ltc_ch_init(&dec->ch[1], seed);
}

__attribute__((visibility("default")))
void ltc_decoder_on_discontinuity(ltc_dual_dec_t *dec) {
    if (!dec) return;
    for (uint32_t k = 0u; k < 2u; k++) {
        dec->ch[k].have_prev       = 0u;
        dec->ch[k].half_seen       = 0u;
        dec->ch[k].bits_since_prev = 0u;
        dec->ch[k].prev_tc.valid   = 0u;
    }
}

static int ltc_ch_push_bit(ltc_ch_dec_t *c, uint32_t bit, uint8_t ch_idx,
                           uint32_t sample_idx, ltc_decode_hit_t *out_hit) {
    c->sr_lo = (c->sr_lo >> 1u) | ((uint64_t)(c->sr_hi & 1u) << 63u);
    c->sr_hi = (uint16_t)((c->sr_hi >> 1u) | ((bit & 1u) << 15u));
    if (c->have_prev && c->bits_since_prev < 0xFFFFu) {
        c->bits_since_prev++;
    }

    if (c->sr_hi != LTC_SYNC_WORD_LSB_FIRST) {
        return 0;
    }

    /* Decode SMPTE 12M BCD fields from sr_lo (bits 0..63, LSB-first) */
    uint64_t lo = c->sr_lo;
    uint32_t ff_u = (uint32_t)(lo & 0xFu);
    uint32_t ff_t = (uint32_t)((lo >> 8u) & 0x3u);
    uint32_t df   = (uint32_t)((lo >> 10u) & 0x1u);
    uint32_t ss_u = (uint32_t)((lo >> 16u) & 0xFu);
    uint32_t ss_t = (uint32_t)((lo >> 24u) & 0x7u);
    uint32_t mm_u = (uint32_t)((lo >> 32u) & 0xFu);
    uint32_t mm_t = (uint32_t)((lo >> 40u) & 0x7u);
    uint32_t hh_u = (uint32_t)((lo >> 48u) & 0xFu);
    uint32_t hh_t = (uint32_t)((lo >> 56u) & 0x3u);

    if (ff_u >= 10u || ss_u >= 10u || ss_t >= 6u ||
        mm_u >= 10u || mm_t >= 6u || hh_u >= 10u) {
        c->have_prev = 0u;
        return 0;
    }

    uint32_t ff = ff_u + ff_t * 10u;
    uint32_t ss = ss_u + ss_t * 10u;
    uint32_t mm = mm_u + mm_t * 10u;
    uint32_t hh = hh_u + hh_t * 10u;

    if (hh >= 24u || mm >= 60u || ss >= 60u || ff >= 30u) {
        c->have_prev = 0u;
        return 0;
    }

    ltc_tc_t curr;
    curr.hh       = (uint8_t)hh;
    curr.mm       = (uint8_t)mm;
    curr.ss       = (uint8_t)ss;
    curr.ff       = (uint8_t)ff;
    curr.df       = (uint8_t)df;
    curr.fps_base = ltc_classify_fps(c->bit_len_q8, (uint8_t)ff,
                                     c->have_prev ? &c->prev_tc : 0, (uint8_t)ff, (uint8_t)df);
    curr.channel  = ch_idx;
    curr.valid    = 1u;

    if (!ltc_tc_is_valid(&curr)) {
        c->have_prev = 0u;
        return 0;
    }

    /* Consecutive-2-frame monotonic verification:
     *   - bits_since_prev in [79..81]
     *   - prev.df == curr.df
     *   - tc_step(prev, fps_base, df) == curr (with exact 29.97 DF minute rollover!) */
    if (c->have_prev &&
        c->bits_since_prev >= 79u && c->bits_since_prev <= 81u &&
        c->prev_tc.df == curr.df) {
        ltc_tc_t prev_check = c->prev_tc;
        prev_check.fps_base = curr.fps_base;
        ltc_tc_t expected = ltc_tc_step(prev_check);
        if (ltc_tc_eq_hmsf(&expected, &curr)) {
            if (out_hit) {
                out_hit->tc         = curr;
                out_hit->sample_idx = sample_idx;
                out_hit->bit_len_q8 = c->bit_len_q8;
                out_hit->channel    = ch_idx;
            }
            c->prev_tc         = curr;
            c->bits_since_prev = 0u;
            return 1;
        }
    }

    c->prev_tc         = curr;
    c->have_prev       = 1u;
    c->bits_since_prev = 0u;
    return 0;
}

static int ltc_ch_feed_sample(ltc_ch_dec_t *c, int32_t sample, uint8_t ch_idx,
                              uint32_t sample_idx, ltc_decode_hit_t *out_hit) {
    c->total_samples++;
    if (sample >= 32500 || sample <= -32500) {
        c->clip_samples++;
    }

    /* 1. Fixed-point DC blocker: dc_q8 += sample - (dc_q8 >> 8) */
    int32_t dc = c->dc_q8 >> 8;
    c->dc_q8 += sample - dc;
    int32_t x = sample - (c->dc_q8 >> 8);
    int32_t ax = (x < 0) ? -x : x;

    /* 2. Adaptive peak envelope & Schmitt hysteresis: hyst = max(64, peak_env >> 4) */
    int32_t decayed = c->peak_env - (c->peak_env >> 10);
    c->peak_env = (ax > decayed) ? ax : decayed;
    if (c->peak_env > c->max_peak_env) {
        c->max_peak_env = c->peak_env;
    }
    int32_t hyst = c->peak_env >> 4;
    if (hyst < 64) hyst = 64;

    if (c->samples_since_edge < 0x100000u) {
        c->samples_since_edge++;
    }

    /* 3. Schmitt trigger edge detection */
    int8_t new_lvl = c->level_state;
    if (new_lvl == 0) {
        if (x >= hyst)       new_lvl = 1;
        else if (x <= -hyst) new_lvl = -1;
        if (new_lvl != 0) {
            c->level_state        = new_lvl;
            c->samples_since_edge = 0u;
        }
        return 0;
    }
    if (new_lvl < 0 && x >= hyst) {
        new_lvl = 1;
    } else if (new_lvl > 0 && x <= -hyst) {
        new_lvl = -1;
    } else {
        return 0;
    }

    /* Edge detected! */
    c->level_state = new_lvl;
    c->edge_count++;
    uint32_t dt_q8 = c->samples_since_edge << 8u;
    c->samples_since_edge = 0u;

    /* 4. Adaptive Bi-Phase Mark PLL (Q8 samples/bit clamped to [4400..7200]) */
    uint32_t bl       = c->bit_len_q8;
    uint32_t min_dt   = bl >> 2u;                  /* 0.25 * T_bit */
    uint32_t max_dt   = (bl * 3u) >> 1u;           /* 1.50 * T_bit */
    uint32_t thresh   = (bl * 3u) >> 2u;           /* 0.75 * T_bit */

    if (dt_q8 < min_dt || dt_q8 > max_dt) {
        c->half_seen = 0u;
        return 0;
    }

    if (dt_q8 >= thresh) {
        /* Long interval -> bit 0 */
        c->half_seen = 0u;
        int32_t err = (int32_t)dt_q8 - (int32_t)bl;
        int32_t next_bl = (int32_t)bl + (err >> 4);
        if (next_bl < 4400) next_bl = 4400;
        if (next_bl > 7200) next_bl = 7200;
        c->bit_len_q8 = (uint32_t)next_bl;
        return ltc_ch_push_bit(c, 0u, ch_idx, sample_idx, out_hit);
    }

    /* Short interval -> first or second half of bit 1 */
    if (!c->half_seen) {
        c->half_seen     = 1u;
        c->first_half_q8 = dt_q8;
        return 0;
    }

    uint32_t full_q8 = c->first_half_q8 + dt_q8;
    if (full_q8 < ((bl * 5u) >> 3u)) {
        /* Too short even as a pair (glitch): re-anchor on second pulse */
        c->first_half_q8 = dt_q8;
        return 0;
    }
    c->half_seen = 0u;
    if (full_q8 <= max_dt) {
        int32_t err = (int32_t)full_q8 - (int32_t)bl;
        int32_t next_bl = (int32_t)bl + (err >> 4);
        if (next_bl < 4400) next_bl = 4400;
        if (next_bl > 7200) next_bl = 7200;
        c->bit_len_q8 = (uint32_t)next_bl;
    }
    return ltc_ch_push_bit(c, 1u, ch_idx, sample_idx, out_hit);
}

static int ltc_decoder_feed_pcm_common(ltc_dual_dec_t *dec, const uint8_t *raw,
                                       uint32_t stereo_frames, int is_24bit,
                                       ltc_decode_hit_t *out_hit) {
    if (!dec || !raw || stereo_frames == 0u) return 0;
    size_t stride = is_24bit ? 6u : 4u;
    size_t off_l  = is_24bit ? 1u : 0u;
    size_t off_r  = is_24bit ? 4u : 2u;
    for (uint32_t i = 0u; i < stereo_frames; i++) {
        const uint8_t *p = raw + (size_t)i * stride;
        int32_t sl = (int16_t)ltc_rd16_le(p + off_l);
        int32_t sr = (int16_t)ltc_rd16_le(p + off_r);
        if (ltc_ch_feed_sample(&dec->ch[0], sl, 0u, i, out_hit)) return 1;
        if (ltc_ch_feed_sample(&dec->ch[1], sr, 1u, i, out_hit)) return 1;
    }
    return 0;
}

__attribute__((visibility("default")))
int ltc_decoder_feed_pcm16(ltc_dual_dec_t *dec, const int16_t *interleaved_lr,
                           uint32_t stereo_frames, ltc_decode_hit_t *out_hit) {
    return ltc_decoder_feed_pcm_common(dec, (const uint8_t *)interleaved_lr, stereo_frames, 0, out_hit);
}

__attribute__((visibility("default")))
int ltc_decoder_feed_pcm24(ltc_dual_dec_t *dec, const uint8_t *interleaved_lr24,
                           uint32_t stereo_frames, ltc_decode_hit_t *out_hit) {
    return ltc_decoder_feed_pcm_common(dec, interleaved_lr24, stereo_frames, 1, out_hit);
}

/* =========================================================================
 * 6. Frame-Edge Latency Compensation, Cross-FPS Rescale & Value Formatting
 * ========================================================================= */
__attribute__((visibility("default")))
void ltc_compute_target_tc(const ltc_tc_t *curr, uint32_t sample_idx, uint32_t pkt_frames,
                           uint32_t bit_len_q8,
                           uint64_t t_pkt_rx_us, uint64_t now_us,
                           uint32_t d_pipe_us, uint32_t d_uipc_us,
                           uint32_t cam_base_fps, int cam_df_active,
                           ltc_tc_t *out_send, uint32_t *out_lead_us) {
    if (!curr || !out_send) return;
    if (pkt_frames == 0u) pkt_frames = 1536u;
    uint32_t rem_samples = (sample_idx < pkt_frames) ? (pkt_frames - 1u - sample_idx) : 0u;

    /* Bit 79 (sample_idx) marks T0 = exact start edge of TC_curr + 1. */
    uint64_t age_us = ((uint64_t)rem_samples * 1000000ULL) / (uint64_t)LTC_SAMPLE_RATE_HZ
                      + (uint64_t)d_pipe_us;
    uint64_t elapsed_us = (now_us >= t_pkt_rx_us) ? (now_us - t_pkt_rx_us) : 0ULL;
    uint64_t total_delay_us = age_us + (uint64_t)d_uipc_us + elapsed_us;

    uint32_t eff_bl_q8 = (bit_len_q8 != 0u) ? bit_len_q8 : ltc_seed_bit_len_q8(curr->fps_base);
    uint32_t t_frame_us = ltc_frame_duration_us(curr->fps_base, curr->df, eff_bl_q8);
    /* Advance k = 1 + total_delay_us / T_frame_us so target_us = k * T_frame_us > total_delay_us.
     * Sleeping `lead = target_us - total_delay_us` lands UIPC 0x0404 at T0 + k * T_frame,
     * which is the exact start of TC_curr + k + 1 (CP 0x001bf4c2 latches directly without +1!). */
    uint64_t k = 1ULL + (total_delay_us / (uint64_t)t_frame_us);
    if (k > 60ULL) k = 60ULL; /* sanity cap (2 s) */

    uint64_t target_us = k * (uint64_t)t_frame_us;

    ltc_tc_t send_tc = ltc_tc_step_n(*curr, (uint32_t)(k + 1ULL));

    /* Cross-FPS safety (50p -> base 25, 60p -> base 30 match 1:1 with 25/30 LTC;
     * mismatched LTC rate e.g. 30 fps LTC into 24p camera rescales FF cleanly). */
    if (cam_base_fps != 24u && cam_base_fps != 25u && cam_base_fps != 30u) {
        cam_base_fps = send_tc.fps_base;
    }
    if (send_tc.fps_base != (uint8_t)cam_base_fps) {
        uint32_t ff_out = ((uint32_t)send_tc.ff * cam_base_fps) / (uint32_t)send_tc.fps_base;
        if (ff_out >= cam_base_fps) ff_out = cam_base_fps - 1u;
        send_tc.ff       = (uint8_t)ff_out;
        send_tc.fps_base = (uint8_t)cam_base_fps;
        send_tc.df       = (cam_base_fps == 30u && cam_df_active) ? 1u : 0u;
        if (send_tc.df && send_tc.ss == 0u && send_tc.ff < 2u && (send_tc.mm % 10u) != 0u) {
            send_tc.ff = 2u;
        }
    }

    /* CP SET_TIMECODE_PRESET (cpapp-b.bin 0x001bf51e -> 0x005fd0c2) rounds 24p FF up to
     * multiples of 4 (0/4/8/12/16/20) whenever codec != 4. Advance <= 3 camera frames so
     * (send_tc.ff & 3) == 0 unconditionally (<= 125 ms extra wait, 0 silent CP rounding!). */
    if (send_tc.fps_base == 24u && (send_tc.ff & 3u) != 0u) {
        uint32_t align_frame_us = (curr->fps_base == 24u)
            ? t_frame_us
            : ((curr->df || eff_bl_q8 >= 5123u) ? 41708u : 41667u);
        uint32_t extra = 0u;
        while ((send_tc.ff & 3u) != 0u && extra < 4u) {
            send_tc = ltc_tc_step(send_tc);
            target_us += (uint64_t)align_frame_us;
            extra++;
        }
    }

    uint64_t lead = (target_us > total_delay_us) ? (target_us - total_delay_us) : 0ULL;
    uint64_t max_lead = (send_tc.fps_base == 24u) ? (4ULL * 41708ULL) : (uint64_t)t_frame_us;
    if (lead > max_lead) lead = max_lead;

    *out_send = send_tc;
    if (out_lead_us) {
        *out_lead_us = (uint32_t)lead;
    }
}

static void ltc_put_2d(char *dst, uint8_t v) {
    dst[0] = (char)('0' + (v / 10u) % 10u);
    dst[1] = (char)('0' + (v % 10u));
}

/* Format live right-side value string <= 16 chars (e.g. "25p 01:23:45:12" or "30DF 01:23:45;12") */
__attribute__((visibility("default")))
void ltc_format_value_str(const ltc_tc_t *tc, char *buf, size_t cap) {
    if (!buf || cap == 0u) return;
    if (!tc || !tc->valid || cap < 17u) {
        buf[0] = '\0';
        return;
    }
    size_t pos = 0u;
    if (tc->fps_base == 24u) {
        buf[pos++] = '2'; buf[pos++] = '4'; buf[pos++] = 'p'; buf[pos++] = ' ';
    } else if (tc->fps_base == 25u) {
        buf[pos++] = '2'; buf[pos++] = '5'; buf[pos++] = 'p'; buf[pos++] = ' ';
    } else if (tc->df) {
        buf[pos++] = '3'; buf[pos++] = '0'; buf[pos++] = 'D'; buf[pos++] = 'F'; buf[pos++] = ' ';
    } else {
        buf[pos++] = '3'; buf[pos++] = '0'; buf[pos++] = 'p'; buf[pos++] = ' ';
    }
    ltc_put_2d(buf + pos, tc->hh); pos += 2u;
    buf[pos++] = ':';
    ltc_put_2d(buf + pos, tc->mm); pos += 2u;
    buf[pos++] = ':';
    ltc_put_2d(buf + pos, tc->ss); pos += 2u;
    buf[pos++] = tc->df ? ';' : ':';
    ltc_put_2d(buf + pos, tc->ff); pos += 2u;
    buf[pos] = '\0';
}

/* =========================================================================
 * 7. OSAL QIDs, ADT flow[5], DMM Free, Cached /dev/mem & CP BB UIPC 0x200d
 * ========================================================================= */
static int ltc_ensure_tc_qid(void) {
    if (g_ltc.tc_qid == 0u) {
        uint32_t q = 0u;
        if (ltc_plt_osal_dynamic_id(LTC_OSAL_DYN_ALLOC_CMD, LTC_OSAL_DYN_MSGQ_POOL, &q) != 0 || q == 0u)
            return 0;
        g_ltc.tc_qid = q;
    }
    return 1;
}

static int ltc_ensure_bb_qid(void) {
    if (g_ltc.bb_qid == 0u) {
        uint32_t q = 0u;
        if (ltc_plt_osal_dynamic_id(LTC_OSAL_DYN_ALLOC_CMD, LTC_OSAL_DYN_MSGQ_POOL, &q) != 0 || q == 0u)
            return 0;
        g_ltc.bb_qid = q;
    }
    return 1;
}

static int ltc_ensure_qids(void) {
    if (g_ltc.adt_qid == 0u) {
        uint32_t q = 0u;
        if (ltc_plt_osal_dynamic_id(LTC_OSAL_DYN_ALLOC_CMD, LTC_OSAL_DYN_MSGQ_POOL, &q) != 0 || q == 0u)
            return 0;
        g_ltc.adt_qid = q;
    }
    if (g_ltc.dmm_qid == 0u) {
        uint32_t q = 0u;
        if (ltc_plt_osal_dynamic_id(LTC_OSAL_DYN_ALLOC_CMD, LTC_OSAL_DYN_MSGQ_POOL, &q) != 0 || q == 0u)
            return 0;
        g_ltc.dmm_qid = q;
    }
    return ltc_ensure_bb_qid();
}

/* Unconditional leak-proof DMM unit release with bounded 500 ms reply timeout */
static void ltc_dmm_free_unit(uint32_t unit_handle) {
    if (g_ltc.dmm_qid == 0u) return;
    void *msg = 0;
    if (ltc_plt_osal_alloc(LTC_DMM_QID, &msg, LTC_DMM_FREE_MSG_BYTES, 1u) != 0 || !msg)
        return;
    uint8_t *m = (uint8_t *)msg;
    ltc_memzero(m, LTC_DMM_FREE_MSG_BYTES);
    ltc_wr16_le(m + 0u, LTC_DMM_CMD_FREE_UNIT);
    ltc_wr32_le(m + 8u, unit_handle);
    (void)ltc_plt_osal_set_src(msg, g_ltc.dmm_qid);
    if (ltc_plt_osal_send(LTC_DMM_QID, msg) != 0) {
        (void)ltc_plt_osal_free(LTC_DMM_QID, msg);
        return;
    }
    __atomic_add_fetch(&g_ltc.dmm_free_count, 1u, __ATOMIC_RELAXED);
    void *rep = 0;
    if (ltc_plt_osal_rcv_tmo(g_ltc.dmm_qid, &rep, LTC_TMO_DMM_FREE_MS) == 0 && rep) {
        (void)ltc_plt_osal_free(g_ltc.dmm_qid, rep);
    }
}

static int ltc_send_adt(const uint8_t *payload, uint16_t plen) {
    uint16_t total = (uint16_t)(LTC_DF_HDR_BYTES + plen);
    void *msg = 0;
    if (ltc_plt_osal_alloc(LTC_ADT_QID, &msg, (uint32_t)total, 1u) != 0 || !msg)
        return 0;
    uint8_t *m = (uint8_t *)msg;
    ltc_memzero(m, total);
    /* 24 B DataflowInfra wrapper header (matches cdng_audio.c verbatim) */
    ltc_wr32_le(m + 0x00u, g_ltc.adt_qid);
    ltc_wr32_le(m + 0x04u, LTC_DF_MAGIC);
    ltc_wr16_le(m + 0x08u, 1u);
    ltc_wr16_le(m + 0x0au, total);
    ltc_wr32_le(m + 0x0cu, LTC_DF_HDR_BYTES);
    ltc_wr32_le(m + 0x10u, (uint32_t)total);
    ltc_wr32_le(m + 0x14u, 0u);
    ltc_memcpy(m + LTC_DF_HDR_BYTES, payload, plen);
    (void)ltc_plt_osal_set_src(msg, g_ltc.adt_qid);
    if (ltc_plt_osal_send(LTC_ADT_QID, msg) != 0) {
        (void)ltc_plt_osal_free(LTC_ADT_QID, msg);
        return 0;
    }
    return 1;
}

static int ltc_parse_adt_rx(const uint8_t *raw, const uint8_t **out_pay, uint32_t *out_plen) {
    if (!raw) return 0;
    const uint8_t *pay = 0;
    uint32_t plen = 0u;
    if (ltc_rd32_le(raw + 4u) == LTC_DF_MAGIC) {
        uint32_t first_off = ltc_rd32_le(raw + 0x0cu);
        uint32_t total_len = ltc_rd32_le(raw + 0x10u);
        if (first_off < LTC_DF_HDR_BYTES || total_len < first_off || total_len > 4096u)
            return 0;
        pay  = raw + first_off;
        plen = total_len - first_off;
    } else if (ltc_rd16_le(raw + 0u) == LTC_ADT_CAT) {
        uint32_t declared = (uint32_t)ltc_rd16_le(raw + 4u);
        if (declared < 12u || declared > 512u)
            return 0;
        pay  = raw;
        plen = declared;
    } else {
        return 0;
    }
    if (plen < 12u || ltc_rd16_le(pay + 0u) != LTC_ADT_CAT)
        return 0;
    *out_pay  = pay;
    *out_plen = plen;
    return 1;
}

static void ltc_unmap_devmem(void) {
    if (g_ltc.map_va && g_ltc.map_len > 0u) {
        (void)ltc_sys3(LTC_NR_MUNMAP, (long)g_ltc.map_va, (long)g_ltc.map_len, 0L);
    }
    g_ltc.map_va  = 0;
    g_ltc.map_pg  = 0u;
    g_ltc.map_len = 0u;
    if (g_ltc.mem_fd > 0) {
        (void)ltc_sys3(LTC_NR_CLOSE, (long)(g_ltc.mem_fd - 1), 0L, 0L);
        g_ltc.mem_fd = 0;
    }
}

/* Cached page-aligned /dev/mem O_SYNC mapping for ADT ring */
static const uint8_t *ltc_map_pa(uint64_t buff_adr, uint32_t buff_size) {
    uint64_t pg_base = buff_adr & ~(uint64_t)4095u;
    size_t   pg_off  = (size_t)(buff_adr - pg_base);
    size_t   map_len = (pg_off + (size_t)buff_size + 4095u) & ~(size_t)4095u;
    if (g_ltc.map_va && g_ltc.map_pg == pg_base && g_ltc.map_len == map_len) {
        return (const uint8_t *)g_ltc.map_va + pg_off;
    }
    if (g_ltc.map_va && g_ltc.map_len > 0u) {
        (void)ltc_sys3(LTC_NR_MUNMAP, (long)g_ltc.map_va, (long)g_ltc.map_len, 0L);
        g_ltc.map_va  = 0;
        g_ltc.map_pg  = 0u;
        g_ltc.map_len = 0u;
    }
    if (g_ltc.mem_fd <= 0) {
        long fd = ltc_sys4(LTC_NR_OPENAT, LTC_AT_FDCWD, (long)ltc_dev_mem_path,
                           LTC_O_RDWR | LTC_O_SYNC | LTC_O_CLOEXEC, 0L);
        if (fd < 0L) return 0;
        g_ltc.mem_fd = (int)fd + 1;
    }
    long va = ltc_sys6(LTC_NR_MMAP, 0L, (long)map_len, LTC_PROT_RW,
                       LTC_MAP_SHARED, (long)(g_ltc.mem_fd - 1), (long)pg_base);
    if (va < 0L && va >= -4095L) {
        return 0;
    }
    g_ltc.map_va  = (void *)va;
    g_ltc.map_pg  = pg_base;
    g_ltc.map_len = map_len;
    return (const uint8_t *)g_ltc.map_va + pg_off;
}

static void ltc_drain_adt_queue(void) {
    for (uint32_t i = 0u; i < LTC_DRAIN_MAX_MSGS; i++) {
        void *rx = 0;
        if (ltc_plt_osal_rcv_tmo(g_ltc.adt_qid, &rx, 0u) != 0 || !rx)
            break;
        const uint8_t *pay = 0;
        uint32_t plen = 0u;
        if (ltc_parse_adt_rx((const uint8_t *)rx, &pay, &plen) &&
            ltc_rd16_le(pay + 2u) == LTC_ADT_NTF_OUT_FMT &&
            plen >= LTC_ADT_NTF_MIN_BYTES) {
            ltc_dmm_free_unit(ltc_rd32_le(pay + 0x0cu));
        }
        (void)ltc_plt_osal_free(g_ltc.adt_qid, rx);
    }
}

static int ltc_wait_adt_reply(uint16_t expect_cmd, uint32_t max_ms) {
    uint32_t waited = 0u;
    while (waited < max_ms) {
        uint32_t step = (max_ms - waited > 25u) ? 25u : (max_ms - waited);
        void *rx = 0;
        if (ltc_plt_osal_rcv_tmo(g_ltc.adt_qid, &rx, step) != 0 || !rx) {
            waited += step;
            continue;
        }
        const uint8_t *pay = 0;
        uint32_t plen = 0u;
        int matched = 0;
        int ok = 0;
        if (ltc_parse_adt_rx((const uint8_t *)rx, &pay, &plen)) {
            uint16_t cmd = ltc_rd16_le(pay + 2u);
            if (cmd == LTC_ADT_NTF_OUT_FMT && plen >= LTC_ADT_NTF_MIN_BYTES) {
                ltc_dmm_free_unit(ltc_rd32_le(pay + 0x0cu));
            } else if (cmd == expect_cmd) {
                matched = 1;
                ok = (ltc_rd32_le(pay + 8u) == 0u) ? 1 : 0;
            }
        }
        (void)ltc_plt_osal_free(g_ltc.adt_qid, rx);
        if (matched) return ok;
        waited += 1u;
    }
    return 0;
}

/* Stock appFw.so 0x035b6e80 OK reply status codes for CP BB UIPC 0x200d */
static int ltc_bb_err_is_ok(uint32_t rerr) {
    return (rerr == 0u ||
            rerr == 0x00580000u ||
            rerr == 0x0058E009u ||
            rerr == 0x00590000u ||
            rerr == 0x00590010u ||
            rerr == 0x005A0000u) ? 1 : 0;
}

/* Bounded-timeout (500 ms) sync UIPC 0x200d transaction on CP BB 0x92840747.
 * Never uses stock ap_bb_ipc_send's infinite (-1) timeout!
 * Real CP replies set rcmd = (want_cmd | 0x1000) (e.g. 0x0404 -> 0x1404, 0x0322 -> 0x1322,
 * 0x0339 -> 0x1339, 0x033f -> 0x133f, 0x0400..0x0402 -> 0x1400..0x1402).
 * Returns: 1 = sent & reply OK; -1 = sent but reply err/timeout; 0 = alloc/send failed. */
static int ltc_bb_send_sync(const uint8_t *req, uint32_t req_len, uint32_t *out_err) {
    if (g_ltc.bb_qid == 0u || !req || req_len < 8u) return 0;

    /* Drain any stale replies from bb_qid before sending */
    for (uint32_t i = 0u; i < 8u; i++) {
        void *stale = 0;
        if (ltc_plt_osal_rcv_tmo(g_ltc.bb_qid, &stale, 0u) != 0 || !stale) break;
        (void)ltc_plt_osal_free(g_ltc.bb_qid, stale);
    }

    void *msg = 0;
    if (ltc_plt_osal_alloc(LTC_BB_QID, &msg, req_len, 1u) != 0 || !msg)
        return 0;
    ltc_memcpy(msg, req, req_len);
    (void)ltc_plt_osal_set_src(msg, g_ltc.bb_qid);
    if (ltc_plt_osal_send(LTC_BB_QID, msg) != 0) {
        (void)ltc_plt_osal_free(LTC_BB_QID, msg);
        return 0;
    }

    uint16_t want_cmd = ltc_rd16_le(req + 2u);
    uint16_t rep_cmd  = (uint16_t)(want_cmd | 0x1000u);
    uint32_t waited = 0u;
    while (waited < LTC_TMO_BB_SYNC_MS) {
        uint32_t step = (LTC_TMO_BB_SYNC_MS - waited > 50u) ? 50u : (LTC_TMO_BB_SYNC_MS - waited);
        void *rep = 0;
        if (ltc_plt_osal_rcv_tmo(g_ltc.bb_qid, &rep, step) != 0 || !rep) {
            waited += step;
            continue;
        }
        const uint8_t *rb = (const uint8_t *)rep;
        uint16_t rcat = ltc_rd16_le(rb + 0u);
        uint16_t rcmd = ltc_rd16_le(rb + 2u);
        uint32_t rerr = ltc_rd32_le(rb + 8u);
        (void)ltc_plt_osal_free(g_ltc.bb_qid, rep);
        if (rcat == LTC_UIPC_CAT &&
            (rcmd == rep_cmd || rcmd == want_cmd || rcmd == (uint16_t)(want_cmd | 0x8000u))) {
            if (out_err) *out_err = rerr;
            return ltc_bb_err_is_ok(rerr) ? 1 : -1;
        }
        waited += 1u;
    }
    return -1;
}

static int ltc_uipc_send_u8_sync(uint16_t cmd, uint8_t val) {
    uint8_t buf[10];
    ltc_memzero(buf, sizeof(buf));
    ltc_wr16_le(buf + 0u, LTC_UIPC_CAT);
    ltc_wr16_le(buf + 2u, cmd);
    ltc_wr16_le(buf + 4u, 10u);
    ltc_wr16_le(buf + 6u, LTC_UIPC_FLAGS);
    buf[8] = val;
    buf[9] = 0u;
    uint32_t err = 0u;
    return ltc_bb_send_sync(buf, sizeof(buf), &err);
}

static int ltc_uipc_send_set_input(uint8_t type, uint8_t ch, uint8_t dly, uint8_t bit, uint8_t flg) {
    uint8_t buf[14];
    ltc_memzero(buf, sizeof(buf));
    ltc_wr16_le(buf + 0u, LTC_UIPC_CAT);
    ltc_wr16_le(buf + 2u, LTC_UIPC_CMD_SET_INPUT);
    ltc_wr16_le(buf + 4u, 14u);
    ltc_wr16_le(buf + 6u, LTC_UIPC_FLAGS);
    buf[8]  = type;
    buf[9]  = ch;
    buf[10] = dly;
    buf[11] = bit;
    buf[12] = flg;
    buf[13] = 0u;
    uint32_t err = 0u;
    return ltc_bb_send_sync(buf, sizeof(buf), &err);
}

static int ltc_adf_type_is_valid(uint8_t t) {
    return ((t >= 1u && t <= 8u) || t == 0x80u || t == 0x81u) ? 1 : 0;
}

static int ltc_uipc_send_rec_level(uint8_t level) {
    uint8_t buf[10];
    ltc_memzero(buf, sizeof(buf));
    ltc_wr16_le(buf + 0u, LTC_UIPC_CAT);
    ltc_wr16_le(buf + 2u, LTC_UIPC_CMD_REC_LEVEL);
    ltc_wr16_le(buf + 4u, 10u);
    ltc_wr16_le(buf + 6u, LTC_UIPC_FLAGS);
    buf[8] = 0u;    /* ch = 0 */
    buf[9] = level; /* 0..31 */
    uint32_t err = 0u;
    /* CP 0x005fb0d0 replies 0x1339 to src; consuming it synchronously keeps bb_qid 0-leak! */
    return ltc_bb_send_sync(buf, sizeof(buf), &err);
}

static int ltc_uipc_send_set_tc(const ltc_tc_t *tc) {
    if (!tc) return 0;
    uint8_t buf[12];
    ltc_memzero(buf, sizeof(buf));
    ltc_wr16_le(buf + 0u, LTC_UIPC_CAT);
    ltc_wr16_le(buf + 2u, LTC_UIPC_CMD_SET_TC);
    ltc_wr16_le(buf + 4u, 12u);
    ltc_wr16_le(buf + 6u, LTC_UIPC_FLAGS);
    buf[8]  = tc->hh;
    buf[9]  = tc->mm;
    buf[10] = tc->ss;
    buf[11] = tc->ff;
    uint32_t err = 0u;
    return (ltc_bb_send_sync(buf, sizeof(buf), &err) == 1) ? 1 : 0;
}

/* Bounded-timeout (250 ms, 25 ms slices) read-only CP 0xE9 "LTCT" GET_TC RPC on QID 0x90030001.
 * Uses dedicated boot-once AP QID g_ltc.tc_qid (ZERO contention with bb_qid or 0x80020002). */
static int ltc_cp_get_tc_rpc(ltc_cp_get_tc_rep_t *out_rep, uint64_t *out_rx_mono_us) {
    if (!out_rep || g_ltc.tc_qid == 0u) return 0;

    /* Pre-drain stale replies from tc_qid before sending */
    for (uint32_t i = 0u; i < 8u; i++) {
        void *stale = 0;
        if (ltc_plt_osal_rcv_tmo(g_ltc.tc_qid, &stale, 0u) != 0 || !stale) break;
        (void)ltc_plt_osal_free(g_ltc.tc_qid, stale);
    }

    uint32_t seq = ++g_ltc.tc_ipc_seq;
    if (seq == 0u) seq = ++g_ltc.tc_ipc_seq;

    void *msg = 0;
    if (ltc_plt_osal_alloc(LTC_CP_IPC_QUEUE, &msg, LTC_CP_GET_TC_REQ_BYTES, 1u) != 0 || !msg) {
        return 0;
    }
#ifdef STAGE1C_SHARED_UTIL
    {
        uint8_t *req_b = (uint8_t *)msg;
        req_b[0] = (uint8_t)LTC_CP_IPC_TAG;
        req_b[1] = (uint8_t)LTC_CP_IPC_VER;
        req_b[2] = (uint8_t)LTC_CP_OP_GET_TC_REQ;
        req_b[3] = 0u;
        ltc_wr32_le(req_b + 4u,  LTC_CP_IPC_MAGIC);
        ltc_wr32_le(req_b + 8u,  seq);
        ltc_wr32_le(req_b + 12u, s1c_fnv1a32_skip12(req_b, LTC_CP_GET_TC_REQ_BYTES));
    }
#else
    ltc_cp_encode_get_tc_req((uint8_t *)msg, seq);
#endif
    (void)ltc_plt_osal_set_src(msg, g_ltc.tc_qid);
    if (ltc_plt_osal_send(LTC_CP_IPC_QUEUE, msg) != 0) {
        (void)ltc_plt_osal_free(LTC_CP_IPC_QUEUE, msg);
        return 0;
    }

    uint32_t waited = 0u;
    uint32_t iters  = 0u;
    while (waited < LTC_CP_GET_TC_TMO_MS && iters < 32u) {
        uint32_t susp = __atomic_load_n(&g_ltc.suspended, __ATOMIC_ACQUIRE);
        if (__atomic_load_n(&g_ltc.sq_tc_manual_cancel, __ATOMIC_ACQUIRE) != 0u ||
            (__atomic_load_n(&g_ltc.sq_tc_abort_req, __ATOMIC_ACQUIRE) != 0u && susp == 0u)) {
            return 0;
        }
        uint32_t rem  = LTC_CP_GET_TC_TMO_MS - waited;
        /* If Warm Suspend hit mid-RPC, do one 0-ms non-blocking check for an already-arrived
         * reply before returning immediately (0 ms suspend latency, 0 leaked replies!). */
        uint32_t step = (susp != 0u) ? 0u : ((rem > LTC_CP_GET_TC_POLL_MS) ? LTC_CP_GET_TC_POLL_MS : rem);
        void *rep = 0;
        int32_t rc = ltc_plt_osal_rcv_tmo(g_ltc.tc_qid, &rep, step);
        uint64_t t_rx = ltc_monotonic_us();
        iters++;
        if (rc != 0 || !rep) {
            if (susp != 0u) {
                return 0;
            }
            waited += step;
            continue;
        }
        ltc_cp_get_tc_rep_t parsed;
        ltc_memzero(&parsed, sizeof(parsed));
#ifdef STAGE1C_SHARED_UTIL
        int dec = 0;
        {
            const uint8_t *rb = (const uint8_t *)rep;
            if (rb[0] == (uint8_t)LTC_CP_IPC_TAG &&
                rb[1] == (uint8_t)LTC_CP_IPC_VER &&
                rb[2] == (uint8_t)LTC_CP_OP_GET_TC_REP &&
                ltc_rd32_le(rb + 4u) == LTC_CP_IPC_MAGIC &&
                ltc_rd32_le(rb + 8u) == seq &&
                ltc_rd32_le(rb + 12u) == s1c_fnv1a32_skip12(rb, LTC_CP_GET_TC_REP_BYTES)) {
                ltc_memcpy(&parsed, rb, LTC_CP_GET_TC_REP_BYTES);
                parsed.half_step &= 1u;
                dec = (parsed.valid == 1u &&
                       parsed.hh < 24u && parsed.mm < 60u &&
                       parsed.ss < 60u && parsed.ff < 30u) ? 1 : -1;
            }
        }
#else
        int dec = ltc_cp_decode_get_tc_rep((const uint8_t *)rep, LTC_CP_GET_TC_REP_BYTES, seq, &parsed);
#endif
        (void)ltc_plt_osal_free(g_ltc.tc_qid, rep);
        if (dec == 1) {
            ltc_memcpy(out_rep, &parsed, sizeof(*out_rep));
            if (out_rx_mono_us) *out_rx_mono_us = t_rx;
            return 1;
        }
        if (dec < 0) {
            /* CP replied with matching seq & valid CRC, but valid==0 / invalid TC */
            return 0;
        }
        waited += 1u;
    }
    return 0;
}

/* =========================================================================
 * 8. One-Shot LTC Capture & Jam-Sync Worker Thread
 * ========================================================================= */
typedef struct {
    uint8_t restore_input;
    uint8_t restore_mute;
    uint8_t restore_wind;
    uint8_t orig_wind_wire;
    uint8_t restore_level;
    uint8_t orig_level;
    uint8_t pad[2];
} ltc_audio_assist_t;

typedef struct {
    uint8_t  have_prev_cre;
    uint8_t  have_vfc_ref;
    uint8_t  pad[2];
    uint32_t prev_cre24;
    uint64_t cre_total_ticks;
    int64_t  min_rx_minus_cre_us;
} ltc_vfc_track_t;

typedef struct {
    uint8_t tc_mode_changed;
    uint8_t orig_tc_mode;
    uint8_t df_mode_changed;
    uint8_t orig_df_mode;
    uint8_t tc_run_changed;
    uint8_t orig_tc_run;
    uint8_t pad[2];
} ltc_tc_prm_undo_t;

/* Sleep in <= 5 ms abortable slices against a fixed CLOCK_MONOTONIC deadline so
 * nanosleep timer slack / scheduling overshoot NEVER accumulates across slices. */
static int ltc_sleep_abortable_until_flag_us(uint64_t deadline_us,
                                             const volatile uint32_t *abort_flag) {
    for (;;) {
        if ((abort_flag && __atomic_load_n(abort_flag, __ATOMIC_ACQUIRE) != 0u) ||
            __atomic_load_n(&g_ltc.suspended, __ATOMIC_ACQUIRE) != 0u) {
            return 0;
        }
        uint64_t now_us = ltc_monotonic_us();
        if (now_us == 0u || now_us >= deadline_us) {
            break;
        }
        uint64_t rem = deadline_us - now_us;
        uint32_t slice = (rem > 5000ULL) ? 5000u : (uint32_t)rem;
        ltc_sleep_us(slice);
    }
    return ((abort_flag == 0 || __atomic_load_n(abort_flag, __ATOMIC_ACQUIRE) == 0u) &&
            __atomic_load_n(&g_ltc.suspended, __ATOMIC_ACQUIRE) == 0u) ? 1 : 0;
}

static int ltc_sleep_abortable_until_us(uint64_t deadline_us) {
    return ltc_sleep_abortable_until_flag_us(deadline_us, &g_ltc.abort_req);
}

static int ltc_sleep_abortable_us(uint32_t wait_us) {
    if (wait_us == 0u) {
        return (__atomic_load_n(&g_ltc.abort_req, __ATOMIC_ACQUIRE) == 0u &&
                __atomic_load_n(&g_ltc.suspended, __ATOMIC_ACQUIRE) == 0u) ? 1 : 0;
    }
    uint64_t now_us = ltc_monotonic_us();
    if (now_us != 0u) {
        return ltc_sleep_abortable_until_us(now_us + (uint64_t)wait_us);
    }
    /* Fallback only if clock_gettime failed */
    uint32_t rem = wait_us;
    while (rem > 0u) {
        if (__atomic_load_n(&g_ltc.abort_req, __ATOMIC_ACQUIRE) != 0u ||
            __atomic_load_n(&g_ltc.suspended, __ATOMIC_ACQUIRE) != 0u) {
            return 0;
        }
        uint32_t slice = (rem > 5000u) ? 5000u : rem;
        ltc_sleep_us(slice);
        rem -= slice;
    }
    return (__atomic_load_n(&g_ltc.abort_req, __ATOMIC_ACQUIRE) == 0u &&
            __atomic_load_n(&g_ltc.suspended, __ATOMIC_ACQUIRE) == 0u) ? 1 : 0;
}

static int ltc_process_adt_packet(const uint8_t *pay, uint32_t plen,
                                  uint64_t t_pkt_rx_us,
                                  ltc_vfc_track_t *vfc,
                                  uint64_t *out_eff_rx_us,
                                  uint32_t *out_pkt_frames,
                                  ltc_decode_hit_t *out_hit) {
    if (plen < LTC_ADT_NTF_MIN_BYTES) return 0;

    uint32_t unit_handle = ltc_rd32_le(pay + 0x0cu);
    uint64_t buff_adr    = ltc_rd64_le(pay + 0x10u);
    uint32_t buff_size   = ltc_rd32_le(pay + 0x18u);
    uint64_t data_adr    = ltc_rd64_le(pay + 0x20u);
    uint32_t data_size   = ltc_rd32_le(pay + 0x28u);
    uint64_t data_adr1   = ltc_rd64_le(pay + 0x30u);
    uint32_t data_size1  = ltc_rd32_le(pay + 0x38u);
    /* Verified av-cam.bin 0x0672dc..0x067344 & libInfraStreamingUsb.so 0x00e6ec / 0x0134b8:
     *   pay+0x40 bit 31     = discontinuity flag (0x80000000)
     *   pay+0x40 bits[23:0] = REAL 24-bit 960 kHz CP audio cre_time (wraps every 17.476 s)
     *   pay+0x48 / pay+0x4c = SYSV V-sync latch & audio_info+0x64 (NEVER read as cre_time!) */
    uint32_t w40         = ltc_rd32_le(pay + 0x40u);
    uint32_t cre24       = w40 & LTC_ADT_CRE24_MASK;

    int got_hit = 0;

    /* Strict overflow-safe PA [0x400000000, 0x500000000) & segment bounds check */
    int ok = (buff_adr >= LTC_DMM_PHYS_MIN) &&
             (buff_size > 0u) &&
             (buff_size <= LTC_PA_MAX_BUF) &&
             (buff_adr <= LTC_DMM_PHYS_END - (uint64_t)buff_size);
    if (ok && data_size > 0u) {
        ok = (data_adr >= buff_adr) &&
             (data_size <= buff_size) &&
             ((data_adr - buff_adr) <= (uint64_t)(buff_size - data_size));
    }
    if (ok && data_size1 > 0u) {
        ok = (data_adr1 >= buff_adr) &&
             (data_size1 <= buff_size) &&
             ((data_adr1 - buff_adr) <= (uint64_t)(buff_size - data_size1));
    }

    if (ok && (data_size > 0u || data_size1 > 0u)) {
        __atomic_add_fetch(&g_ltc.pkt_count, 1u, __ATOMIC_RELAXED);

        /* Detect explicit ADT drop (bit 31) OR unwrapped 24-bit VFC gap > 50 ms (48,000 ticks @ 960 kHz) */
        int discont = ((w40 & LTC_ADT_DISCONT_BIT) != 0u) ? 1 : 0;
        int vfc_usable = 0;
        if (!vfc->have_prev_cre) {
            vfc->prev_cre24      = cre24;
            vfc->cre_total_ticks = 0ULL;
            vfc->have_prev_cre   = 1u;
            vfc->have_vfc_ref    = 0u;
            if (!discont && t_pkt_rx_us != 0u) {
                vfc->min_rx_minus_cre_us = (int64_t)t_pkt_rx_us;
                vfc->have_vfc_ref = 1u;
                vfc_usable = 1;
            }
        } else {
            uint32_t dt_vfc = (cre24 - vfc->prev_cre24) & LTC_ADT_CRE24_MASK;
            vfc->prev_cre24 = cre24;
            if (dt_vfc > 48000u) {
                discont = 1;
            }
            if (dt_vfc == 0u || dt_vfc > 960000u || ((w40 & LTC_ADT_DISCONT_BIT) != 0u)) {
                /* Frozen VFC, huge jump, or explicit bit-31 discontinuity: re-anchor unwrapped base */
                vfc->cre_total_ticks = 0ULL;
                vfc->have_vfc_ref    = 0u;
                if (dt_vfc != 0u && t_pkt_rx_us != 0u) {
                    vfc->min_rx_minus_cre_us = (int64_t)t_pkt_rx_us;
                    vfc->have_vfc_ref = 1u;
                    vfc_usable = 1;
                }
            } else {
                vfc->cre_total_ticks += (uint64_t)dt_vfc;
                vfc_usable = 1;
            }
        }
        if (discont) {
            __atomic_add_fetch(&g_ltc.discont_count, 1u, __ATOMIC_RELAXED);
            ltc_decoder_on_discontinuity(&g_ltc.dec);
        }

        /* Cancel Linux scheduling wake jitter using unwrapped 64-bit 960 kHz cre_total_ticks (25/24 us/tick) */
        uint64_t eff_rx_us = t_pkt_rx_us;
        if (vfc_usable && t_pkt_rx_us != 0u) {
            uint64_t cre_us = (vfc->cre_total_ticks * 25ULL) / 24ULL;
            int64_t  diff   = (int64_t)(t_pkt_rx_us - cre_us);
            if (!vfc->have_vfc_ref || diff < vfc->min_rx_minus_cre_us) {
                vfc->min_rx_minus_cre_us = diff;
                vfc->have_vfc_ref = 1u;
            }
            int64_t jitter = diff - vfc->min_rx_minus_cre_us;
            if (jitter > 0 && jitter <= 40000) {
                eff_rx_us = t_pkt_rx_us - (uint64_t)jitter;
            }
        }

        const uint8_t *base_va = ltc_map_pa(buff_adr, buff_size);
        if (base_va) {
            uint32_t total_in = data_size + data_size1;
            int is_24bit = (total_in == 9216u) &&
                           ((data_size % 6u) == 0u) &&
                           ((data_size1 % 6u) == 0u);
            uint32_t stride = is_24bit ? 6u : 4u;
            uint32_t f0 = data_size / stride;
            uint32_t f1 = data_size1 / stride;
            uint32_t pkt_frames = f0 + f1;

            if (f0 > 0u) {
                const uint8_t *s0 = base_va + (size_t)(data_adr - buff_adr);
                if (is_24bit) got_hit = ltc_decoder_feed_pcm24(&g_ltc.dec, s0, f0, out_hit);
                else          got_hit = ltc_decoder_feed_pcm16(&g_ltc.dec, (const int16_t *)s0, f0, out_hit);
            }
            if (!got_hit && f1 > 0u) {
                const uint8_t *s1 = base_va + (size_t)(data_adr1 - buff_adr);
                if (is_24bit) got_hit = ltc_decoder_feed_pcm24(&g_ltc.dec, s1, f1, out_hit);
                else          got_hit = ltc_decoder_feed_pcm16(&g_ltc.dec, (const int16_t *)s1, f1, out_hit);
                if (got_hit) {
                    out_hit->sample_idx += f0;
                }
            }
            if (got_hit) {
                *out_eff_rx_us  = eff_rx_us;
                *out_pkt_frames = (pkt_frames > 0u) ? pkt_frames : 1536u;
            }
        }
    }

    /* Guardrail #3: UNCONDITIONALLY free shared DMM unit refcount on EVERY 0x3000 packet! */
    ltc_dmm_free_unit(unit_handle);
    return got_hit;
}

static void *ltc_sync_worker_impl(void *arg) {
    (void)arg;
    {
        unsigned long mask = 0x3UL; /* Pin worker strictly to CPU 0..1 (matches cdng_audio.c) */
        (void)ltc_sys3(LTC_NR_SCHED_SETAFFINITY, 0L, (long)sizeof(mask), (long)&mask);
    }

    ltc_audio_assist_t assist;
    ltc_memzero(&assist, sizeof(assist));
    int adt_started = 0;
    int adt_stolen  = 0;

    uint32_t final_state   = LTC_STATE_FAILED;
    uint32_t final_err     = LTC_ERR_NO_LTC;
    uint32_t final_caution = LTC_CAUT_NO_LTC;
    ltc_tc_t synced_tc;
    ltc_memzero(&synced_tc, sizeof(synced_tc));

    /* 1. Pre-flight conflict & suspend check */
    if (__atomic_load_n(&g_ltc.abort_req, __ATOMIC_ACQUIRE) != 0u ||
        __atomic_load_n(&g_ltc.suspended, __ATOMIC_ACQUIRE) != 0u) {
        final_state   = LTC_STATE_IDLE;
        final_err     = LTC_ERR_ABORT;
        final_caution = LTC_CAUT_NONE;
        goto finish;
    }
    uint32_t guard_err = ltc_check_conflict_guard();
    if (guard_err != LTC_ERR_NONE) {
        final_err     = guard_err;
        final_caution = ltc_err_to_caution(guard_err);
        goto finish;
    }
    if (!ltc_ensure_qids()) {
        final_err     = LTC_ERR_IPC;
        final_caution = LTC_CAUT_NO_LTC;
        goto finish;
    }

    /* 2. Snapshot camera Movie/S&Q, FPS, TC & Audio PRMs under recursive lock */
    ltc_cam_snapshot_t snap;
    ltc_snapshot_camera_prms(&snap);
    ltc_decoder_init(&g_ltc.dec, snap.cam_base_fps);

    /* 3. Audio Front-End Auto-Assist (ALWAYS restored in reverse order at cleanup:!
     *    CRITICAL order: 0x0334 (3.5mm External Mic mux) MUST be sent FIRST because CP
     *    0x0334 re-applies CP's cached RecLevel & Wind NR to AudioIp; then 0x0322(0),
     *    0x033f(0), and 0x0339(16) override them cleanly. Arm restore whenever a request
     *    was transmitted (rc != 0), even on timeout. */
    if ((snap.audio_rec == 1u || snap.is_sq != 0u) &&
        snap.jack_mic != 0u &&
        snap.adf_orig_type != LTC_INPUT_TYPE_EXT_MIC35) {
        if (ltc_uipc_send_set_input(LTC_INPUT_TYPE_EXT_MIC35, 2u, 0u, 0u, 0u) != 0) {
            assist.restore_input = 1u;
        }
    }
    if (snap.audio_rec == 1u || snap.is_sq != 0u) {
        if (ltc_uipc_send_u8_sync(LTC_UIPC_CMD_OUTPIN_MUTE, 0u) != 0) {
            assist.restore_mute = 1u;
        }
    }
    if (snap.wind_nr != 3u && snap.wind_nr != 4u) {
        uint8_t orig_wire = ltc_wind_nr_prm_to_wire(snap.wind_nr);
        if (orig_wire != 0u && ltc_uipc_send_u8_sync(LTC_UIPC_CMD_WIND_NR, 0u) != 0) {
            assist.restore_wind   = 1u;
            assist.orig_wind_wire = orig_wire;
        }
    }
    if (snap.rec_level < 4u) {
        if (ltc_uipc_send_rec_level(16u) != 0) {
            assist.restore_level = 1u;
            assist.orig_level    = (uint8_t)snap.rec_level;
        }
    }
    if (assist.restore_input || assist.restore_mute) {
        uint32_t settle_ms = assist.restore_input ? LTC_INPUT_SETTLE_MS : LTC_UNMUTE_SETTLE_MS;
        if (!ltc_sleep_abortable_us(settle_ms * 1000u)) {
            final_state   = LTC_STATE_IDLE;
            final_err     = LTC_ERR_ABORT;
            final_caution = LTC_CAUT_NONE;
            goto cleanup;
        }
    }

    /* 4. Exact cdng_audio.c ADT flow[5] sequence: pre-drain -> 0x1000 -> 0x1001(1) */
    ltc_drain_adt_queue();

    uint8_t msg_setup[20];
    ltc_memzero(msg_setup, sizeof(msg_setup));
    ltc_wr16_le(msg_setup + 0x00u, LTC_ADT_CAT);
    ltc_wr16_le(msg_setup + 0x02u, LTC_ADT_CMD_SET_FMT);
    ltc_wr16_le(msg_setup + 0x04u, 20u);
    ltc_wr16_le(msg_setup + 0x06u, 1u);
    ltc_wr32_le(msg_setup + 0x08u, g_ltc.adt_qid);
    ltc_wr32_le(msg_setup + 0x0cu, 0u);  /* format 0 = 48 kHz 16-bit LE 2ch */
    msg_setup[0x10u] = 0x10u;            /* 16-bit */

    if (!ltc_send_adt(msg_setup, sizeof(msg_setup)) ||
        !ltc_wait_adt_reply(LTC_ADT_REP_SET_FMT, LTC_TMO_ADT_CMD_MS)) {
        final_err     = LTC_ERR_IPC;
        final_caution = LTC_CAUT_NO_LTC;
        goto cleanup;
    }

    uint8_t msg_mode[16];
    ltc_memzero(msg_mode, sizeof(msg_mode));
    ltc_wr16_le(msg_mode + 0x00u, LTC_ADT_CAT);
    ltc_wr16_le(msg_mode + 0x02u, LTC_ADT_CMD_STREAM_MODE);
    ltc_wr16_le(msg_mode + 0x04u, 16u);
    ltc_wr16_le(msg_mode + 0x06u, 1u);
    msg_mode[0x08u] = 1u; /* START */

    /* [M15] Mark adt_started=1 immediately once 0x1001(1) START is sent (BEFORE waiting for
     * 0x2001 reply), so a >300 ms reply timeout still runs 0x1001(0) STOP & ltc_drain_adt_queue()
     * with ZERO DMM unit leak! */
    if (!ltc_send_adt(msg_mode, sizeof(msg_mode))) {
        final_err     = LTC_ERR_IPC;
        final_caution = LTC_CAUT_NO_LTC;
        goto cleanup;
    }
    adt_started = 1;
    if (!ltc_wait_adt_reply(LTC_ADT_REP_STREAM_MODE, LTC_TMO_ADT_CMD_MS)) {
        final_err     = LTC_ERR_IPC;
        final_caution = LTC_CAUT_NO_LTC;
        goto cleanup;
    }

    /* 5. Bounded 2.5 s capture & dual-channel SMPTE 12M decode loop (real CLOCK_MONOTONIC budget) */
    uint64_t t_start_us = ltc_monotonic_us();
    uint32_t fallback_elapsed_ms = 0u;
    uint32_t loop_iters = 0u;
    ltc_vfc_track_t vfc;
    ltc_memzero(&vfc, sizeof(vfc));

    int      got_hit = 0;
    uint64_t hit_rx_us = 0u;
    uint32_t hit_pkt_frames = 1536u;
    ltc_decode_hit_t hit;
    ltc_memzero(&hit, sizeof(hit));

    for (;;) {
        if (__atomic_load_n(&g_ltc.abort_req, __ATOMIC_ACQUIRE) != 0u ||
            __atomic_load_n(&g_ltc.suspended, __ATOMIC_ACQUIRE) != 0u) {
            if (ltc_is_adt_stolen()) adt_stolen = 1;
            final_state   = LTC_STATE_IDLE;
            final_err     = LTC_ERR_ABORT;
            final_caution = LTC_CAUT_NONE;
            goto cleanup;
        }
        uint32_t live_guard = ltc_check_conflict_guard();
        if (live_guard != LTC_ERR_NONE) {
            if (ltc_is_adt_stolen()) adt_stolen = 1;
            final_err     = live_guard;
            final_caution = ltc_err_to_caution(live_guard);
            goto cleanup;
        }
        uint64_t now_loop = ltc_monotonic_us();
        if (t_start_us != 0u && now_loop >= t_start_us) {
            if ((now_loop - t_start_us) >= (uint64_t)LTC_CAPTURE_BUDGET_MS * 1000ULL) {
                break;
            }
        } else if (fallback_elapsed_ms >= LTC_CAPTURE_BUDGET_MS) {
            break;
        }
        if (++loop_iters > 2000u) {
            break;
        }

        void *rx = 0;
        int32_t rrc = ltc_plt_osal_rcv_tmo(g_ltc.adt_qid, &rx, LTC_TMO_ADT_POLL_MS);
        uint64_t t_pkt_rx_us = ltc_monotonic_us();
        if (rrc != 0 || !rx) {
            fallback_elapsed_ms += LTC_TMO_ADT_POLL_MS;
            continue;
        }

        const uint8_t *pay = 0;
        uint32_t plen = 0u;
        if (ltc_parse_adt_rx((const uint8_t *)rx, &pay, &plen) &&
            ltc_rd16_le(pay + 2u) == LTC_ADT_NTF_OUT_FMT) {
            got_hit = ltc_process_adt_packet(pay, plen, t_pkt_rx_us,
                                             &vfc,
                                             &hit_rx_us, &hit_pkt_frames, &hit);
        }
        (void)ltc_plt_osal_free(g_ltc.adt_qid, rx);
        if (got_hit) {
            break;
        }
    }

    if (!got_hit) {
        /* Distinguish faint/clipped audio level failure vs absent/non-LTC signal.
         * Treat 24 <= max_pk < 96 (~ -62..-50 dBFS) as LEVEL even if edges == 0
         * (below 64-LSB Schmitt floor) so -56..-60 dBFS reports low-level instead of NO_LTC. */
        int32_t  pk0 = g_ltc.dec.ch[0].max_peak_env;
        int32_t  pk1 = g_ltc.dec.ch[1].max_peak_env;
        int32_t  max_pk = (pk0 > pk1) ? pk0 : pk1;
        uint32_t edges  = g_ltc.dec.ch[0].edge_count + g_ltc.dec.ch[1].edge_count;
        uint32_t clips  = g_ltc.dec.ch[0].clip_samples + g_ltc.dec.ch[1].clip_samples;
        uint32_t samps  = g_ltc.dec.ch[0].total_samples + g_ltc.dec.ch[1].total_samples;

        int level_bad = ((max_pk >= 24 && max_pk < 96) ||
                         (max_pk < 96 && edges > 100u) ||
                         (samps > 0u && clips > (samps >> 4u))) ? 1 : 0;
        final_err     = level_bad ? LTC_ERR_LEVEL  : LTC_ERR_NO_LTC;
        final_caution = level_bad ? LTC_CAUT_LEVEL : LTC_CAUT_NO_LTC;
        goto cleanup;
    }

    /* 6. Pre-jam UIPC 0x200d TC mode alignment (0x400 Preset, 0x401 DF/NDF, 0x402 Free Run)
     *    + PRM sync (0x0256d4ec + 0x0256c714 observer notify under 0x02ee71e8/0x02ee6ec4).
     *    Track mutated PRMs so abort/failure before 0x0404 restores original TC settings! */
    ltc_tc_prm_undo_t tc_undo;
    ltc_memzero(&tc_undo, sizeof(tc_undo));

    if (snap.cam_tc_mode != 0u) {
        if (ltc_uipc_send_u8_sync(LTC_UIPC_CMD_TC_MODE, 0u) == 1) {
            ltc_write_prm_u32_synced(ltc_prm_tc_mode_ptr(), ltc_prm_tc_mode_meta(),
                                     LTC_PRM_ID_TC_MODE, 0u);
            tc_undo.tc_mode_changed = 1u;
            tc_undo.orig_tc_mode    = (uint8_t)snap.cam_tc_mode;
        }
    }
    int cam_df_active = (snap.cam_df_prm == 0u) ? 1 : 0;
    if (snap.cam_base_fps == 30u && snap.cam_df_prm != 2u) {
        uint32_t want_df_prm = hit.tc.df ? 0u : 1u; /* wire & PRM: 0 = DF, 1 = NDF */
        if (snap.cam_df_prm != want_df_prm) {
            if (ltc_uipc_send_u8_sync(LTC_UIPC_CMD_DF_MODE, (uint8_t)want_df_prm) == 1) {
                ltc_write_prm_u32_synced(ltc_prm_df_mode_ptr(), ltc_prm_df_mode_meta(),
                                         LTC_PRM_ID_DF_MODE, want_df_prm);
                cam_df_active           = (want_df_prm == 0u) ? 1 : 0;
                tc_undo.df_mode_changed = 1u;
                tc_undo.orig_df_mode    = (uint8_t)snap.cam_df_prm;
            }
        }
    }
    if (snap.cam_tc_run != 1u) {
        if (ltc_uipc_send_u8_sync(LTC_UIPC_CMD_TC_RUN, 1u) == 1) {
            ltc_write_prm_u32_synced(ltc_prm_tc_run_ptr(), ltc_prm_tc_run_meta(),
                                     LTC_PRM_ID_TC_RUN, 1u);
            tc_undo.tc_run_changed = 1u;
            tc_undo.orig_tc_run    = (uint8_t)snap.cam_tc_run;
        }
    }

    /* 7. Exact frame-edge latency compensation + fixed CLOCK_MONOTONIC deadline alignment.
     *    Run mutex-taking ltc_check_conflict_guard() BEFORE the final short wait so any
     *    0x02ee71e8 lock latency is absorbed cleanly inside the remaining wait window;
     *    right before 0x0404 run ONLY fast lock-free abort/conflict checks! */
    uint32_t pre_send_err = ltc_check_conflict_guard();
    if (pre_send_err != LTC_ERR_NONE) {
        if (ltc_is_adt_stolen()) adt_stolen = 1;
        final_err     = pre_send_err;
        final_caution = ltc_err_to_caution(pre_send_err);
        goto rollback_tc_prms;
    }

    uint32_t d_pipe = g_ltc.delay_override_valid ? g_ltc.pipe_delay_override_us : LTC_DEFAULT_PIPE_DELAY_US;
    uint32_t d_uipc = g_ltc.delay_override_valid ? g_ltc.uipc_delay_override_us : LTC_DEFAULT_UIPC_DELAY_US;

    uint64_t now_comp = ltc_monotonic_us();
    ltc_tc_t tc_send;
    uint32_t lead_us = 0u;
    ltc_compute_target_tc(&hit.tc, hit.sample_idx, hit_pkt_frames, hit.bit_len_q8,
                          hit_rx_us, now_comp,
                          d_pipe, d_uipc, snap.cam_base_fps, cam_df_active,
                          &tc_send, &lead_us);

    if (lead_us > 0u) {
        if (now_comp != 0u) {
            uint64_t deadline_us = now_comp + (uint64_t)lead_us;
            if (lead_us > 15000u) {
                /* For longer waits (e.g. 24p FF%4 alignment up to 167 ms), re-verify the
                 * mutex-taking conflict guard ~8 ms before deadline so mutex jitter never
                 * spills past the target frame edge! */
                if (!ltc_sleep_abortable_until_us(deadline_us - 8000ULL)) {
                    if (ltc_is_adt_stolen()) adt_stolen = 1;
                    final_state   = LTC_STATE_IDLE;
                    final_err     = LTC_ERR_ABORT;
                    final_caution = LTC_CAUT_NONE;
                    goto rollback_tc_prms;
                }
                pre_send_err = ltc_check_conflict_guard();
                if (pre_send_err != LTC_ERR_NONE) {
                    if (ltc_is_adt_stolen()) adt_stolen = 1;
                    final_err     = pre_send_err;
                    final_caution = ltc_err_to_caution(pre_send_err);
                    goto rollback_tc_prms;
                }
            }
            if (!ltc_sleep_abortable_until_us(deadline_us)) {
                if (ltc_is_adt_stolen()) adt_stolen = 1;
                final_state   = LTC_STATE_IDLE;
                final_err     = LTC_ERR_ABORT;
                final_caution = LTC_CAUT_NONE;
                goto rollback_tc_prms;
            }
        } else if (!ltc_sleep_abortable_us(lead_us)) {
            if (ltc_is_adt_stolen()) adt_stolen = 1;
            final_state   = LTC_STATE_IDLE;
            final_err     = LTC_ERR_ABORT;
            final_caution = LTC_CAUT_NONE;
            goto rollback_tc_prms;
        }
    }

    /* Fast lock-free abort & recording/USB check right before UIPC 0x0404 (0 mutex overhead) */
    if (__atomic_load_n(&g_ltc.abort_req, __ATOMIC_ACQUIRE) != 0u ||
        __atomic_load_n(&g_ltc.suspended, __ATOMIC_ACQUIRE) != 0u) {
        if (ltc_is_adt_stolen()) adt_stolen = 1;
        final_state   = LTC_STATE_IDLE;
        final_err     = LTC_ERR_ABORT;
        final_caution = LTC_CAUT_NONE;
        goto rollback_tc_prms;
    }
    if (ap_cdng_is_recording() != 0 || ltc_cdng_interlock_active() != 0u ||
        ltc_usb_is_recording() != 0) {
        if (ltc_is_adt_stolen()) adt_stolen = 1;
        final_err     = LTC_ERR_REC;
        final_caution = LTC_CAUT_REC;
        goto rollback_tc_prms;
    }
    {
        const volatile uint32_t *usb_st  = ltc_prm_usb_streaming_state();
        const volatile uint32_t *usb_del = ltc_prm_usb_streaming_delayed_ptr();
        if ((usb_st && *usb_st != 0u) ||
            (usb_del && (usb_del[0] == 1u || usb_del[1] == 1u))) {
            adt_stolen    = 1;
            final_err     = LTC_ERR_USB_STREAM;
            final_caution = LTC_CAUT_USBSTR;
            goto rollback_tc_prms;
        }
    }

    if (ltc_uipc_send_set_tc(&tc_send)) {
        synced_tc       = tc_send;
        synced_tc.valid = 1u;
        final_state     = LTC_STATE_SYNCED;
        final_err       = LTC_ERR_NONE;
        final_caution   = LTC_CAUT_OK;
        __atomic_add_fetch(&g_ltc.sync_count, 1u, __ATOMIC_RELAXED);
        /* v6.84/v6.85 Item 3: Explicit LTC jam-sync supersedes any armed S&Q TC catch-up! */
        ltc_sq_tc_lock_acquire();
        uint32_t sq_st = __atomic_load_n(&g_ltc.sq_tc_state, __ATOMIC_RELAXED);
        if (sq_st == LTC_SQ_TC_FETCHING || sq_st == LTC_SQ_TC_ARMED ||
            sq_st == LTC_SQ_TC_SETTLING || sq_st == LTC_SQ_TC_FIRING) {
            __atomic_add_fetch(&g_ltc.sq_tc_cancel_count, 1u, __ATOMIC_RELAXED);
        }
        g_ltc.sq_tracked_valid            = 0u;
        g_ltc.sq_enter_grace_start_us     = 0u;
        g_ltc.sq_pause_mono_us            = 0u;
        g_ltc.sq_pause_from_hook          = 0u;
        g_ltc.sq_fetch_pause_mono_us      = 0u;
        g_ltc.sq_suspend_udate_valid      = 0u;
        __atomic_store_n(&g_ltc.sq_suspend_pending_wake, 0u, __ATOMIC_RELEASE);
        g_ltc.sq_suspend_wake_retries     = 0u;
        g_ltc.sq_anchor_accum_suspend_us  = 0u;
        g_ltc.sq_cancel_mismatch_start_us = 0u;
        __atomic_store_n(&g_ltc.sq_tc_manual_cancel, 0u, __ATOMIC_RELEASE);
        __atomic_store_n(&g_ltc.sq_tc_abort_req, 1u, __ATOMIC_RELEASE);
        __atomic_store_n(&g_ltc.sq_tc_state, LTC_SQ_TC_IDLE, __ATOMIC_RELEASE);
        ltc_sq_tc_lock_release();
        if (tc_undo.tc_mode_changed || tc_undo.df_mode_changed || tc_undo.tc_run_changed) {
            ltc_stock_nvram_flush();
        }
        goto cleanup;
    }

    final_err     = LTC_ERR_IPC;
    final_caution = LTC_CAUT_NO_LTC;

rollback_tc_prms:
    if (tc_undo.tc_run_changed || tc_undo.df_mode_changed || tc_undo.tc_mode_changed) {
        if (tc_undo.tc_run_changed) {
            (void)ltc_uipc_send_u8_sync(LTC_UIPC_CMD_TC_RUN, tc_undo.orig_tc_run);
            ltc_write_prm_u32_synced(ltc_prm_tc_run_ptr(), ltc_prm_tc_run_meta(),
                                     LTC_PRM_ID_TC_RUN, tc_undo.orig_tc_run);
        }
        if (tc_undo.df_mode_changed) {
            (void)ltc_uipc_send_u8_sync(LTC_UIPC_CMD_DF_MODE, tc_undo.orig_df_mode);
            ltc_write_prm_u32_synced(ltc_prm_df_mode_ptr(), ltc_prm_df_mode_meta(),
                                     LTC_PRM_ID_DF_MODE, tc_undo.orig_df_mode);
        }
        if (tc_undo.tc_mode_changed) {
            (void)ltc_uipc_send_u8_sync(LTC_UIPC_CMD_TC_MODE, tc_undo.orig_tc_mode);
            ltc_write_prm_u32_synced(ltc_prm_tc_mode_ptr(), ltc_prm_tc_mode_meta(),
                                     LTC_PRM_ID_TC_MODE, tc_undo.orig_tc_mode);
        }
        ltc_stock_nvram_flush();
    }

cleanup:
    /* Guardrail #3/#4 + C5: Re-check whether CinemaDNG REC or USB Streaming took over
     * shared ADT flow[5] BEFORE sending 0x200C/0x1001(0) STOP so we NEVER kill a live
     * CinemaDNG WAV or USB UAC stream! Still drain our own adt_qid (0 DMM leaks) + munmap. */
    if (ltc_is_adt_stolen()) {
        adt_stolen = 1;
    }
    if (adt_started) {
        if (!adt_stolen) {
            uint8_t msg_stop[16];
            ltc_memzero(msg_stop, sizeof(msg_stop));
            ltc_wr16_le(msg_stop + 0x00u, LTC_ADT_CAT);
            ltc_wr16_le(msg_stop + 0x02u, LTC_ADT_CMD_STREAM_MODE);
            ltc_wr16_le(msg_stop + 0x04u, 16u);
            ltc_wr16_le(msg_stop + 0x06u, 1u);
            msg_stop[0x08u] = 0u; /* STOP */
            if (ltc_send_adt(msg_stop, sizeof(msg_stop))) {
                (void)ltc_wait_adt_reply(LTC_ADT_REP_STREAM_MODE, LTC_TMO_ADT_STOP_MS);
            }
        }
        ltc_drain_adt_queue();
    }
    ltc_unmap_devmem();

    /* Audio front-end reverse-order restore:
     *   1. 0x0339 (RecLevel) & 0x033f (Wind NR) unconditionally first (so subsequent
     *      0x0334 re-applies restored originals rather than temporary boost/off).
     *   2. Re-snapshot live mode/AudioRec/jack_mic/REC/USB under 0x02ee71e8.
     *   3. 0x0322(1) (OutPinMute) under existing guard (NEVER silence Normal Movie
     *      Audio Rec=ON or active REC / USB Streaming).
     *   4. 0x0334 (Input Mux) from live AP adf_set_input dedup cache (defaulting
     *      invalid/zero Movie/S&Q cache to 0x01/0x02/0/0/0), NEVER overriding live
     *      Movie Audio-Rec=ON (0x05) or active REC / USB Streaming! */
    if (assist.restore_level) {
        (void)ltc_uipc_send_rec_level(assist.orig_level);
    }
    if (assist.restore_wind) {
        (void)ltc_uipc_send_u8_sync(LTC_UIPC_CMD_WIND_NR, assist.orig_wind_wire);
    }
    if (assist.restore_mute || assist.restore_input) {
        uint64_t m_guard = 0u;
        ltc_stock_prm_lock(&m_guard);
        const volatile uint32_t *m_mode_p = ltc_native_mode_get();
        const volatile uint32_t *m_em_p   = ltc_native_exposure_mode_get();
        const volatile uint32_t *m_arec_p = ltc_prm_audio_rec_get();
        const volatile uint32_t *m_jm_p   = ltc_prm_jack_mic_get();
        uint32_t now_sys_mode  = m_mode_p ? *m_mode_p : 0u;
        uint32_t now_exp_mode  = m_em_p   ? *m_em_p   : 0u;
        uint32_t now_audio_rec = m_arec_p ? *m_arec_p : 0u;
        uint32_t now_jack_mic  = m_jm_p   ? *m_jm_p   : 0u;
        ltc_stock_prm_unlock(&m_guard);

        int now_is_sq         = ltc_is_sq_exp_mode(now_exp_mode);
        int now_audio_rec_off = (now_audio_rec == 1u) ? 1 : 0;
        int now_any_rec       = (ap_cdng_is_recording() != 0 ||
                                 ltc_usb_is_recording() != 0 ||
                                 ltc_stock_is_recording_183f394() != 0) ? 1 : 0;
        const volatile uint32_t *m_usb_p = ltc_prm_usb_streaming_state();
        int now_usb_stream    = ((m_usb_p && *m_usb_p != 0u) ||
                                 ltc_is_usb_streaming_delayed() != 0) ? 1 : 0;

        if (assist.restore_mute &&
            now_sys_mode == 3u && !now_any_rec && !now_usb_stream &&
            (now_is_sq || now_audio_rec_off)) {
            (void)ltc_uipc_send_u8_sync(LTC_UIPC_CMD_OUTPIN_MUTE, 1u);
        }

        if (assist.restore_input && !now_any_rec && !now_usb_stream) {
            uint8_t live_type = ltc_adf_cache_type;
            uint8_t live_ch   = ltc_adf_cache_ch;
            uint8_t live_dly  = ltc_adf_cache_delay_change;
            uint8_t live_bit  = ltc_adf_cache_bit_depth;
            uint8_t live_flg  = ltc_adf_cache_flag;

            int live_movie_ext_mic = (now_sys_mode == 3u && !now_is_sq && !now_audio_rec_off &&
                                      now_jack_mic != 0u &&
                                      (live_type == 0u || live_type == LTC_INPUT_TYPE_INT_MIC)) ? 1 : 0;

            if (live_type != LTC_INPUT_TYPE_EXT_MIC35 && !live_movie_ext_mic) {
                if (live_type == 0u && now_sys_mode != 3u) {
                    if (live_ch == 0u) live_ch = 2u;
                } else if (!ltc_adf_type_is_valid(live_type)) {
                    live_type = LTC_INPUT_TYPE_INT_MIC;
                    live_ch   = 2u;
                    live_dly  = 0u;
                    live_bit  = 0u;
                    live_flg  = 0u;
                } else if (live_ch == 0u) {
                    live_ch = 2u;
                }
                (void)ltc_uipc_send_set_input(live_type, live_ch, live_dly, live_bit, live_flg);
            }
        }
    }

finish:
    ltc_lock_acquire();
    if (final_state == LTC_STATE_SYNCED && synced_tc.valid) {
        g_ltc.last_tc = synced_tc;
        ltc_format_value_str(&synced_tc, g_ltc.last_val_text, sizeof(g_ltc.last_val_text));
    }
    __atomic_store_n(&g_ltc.last_err, final_err, __ATOMIC_RELEASE);
    __atomic_store_n(&g_ltc.state, final_state, __ATOMIC_RELEASE);
    if (final_caution != LTC_CAUT_NONE) {
        __atomic_store_n(&g_ltc.pending_caution_us, ltc_monotonic_us(), __ATOMIC_RELEASE);
        __atomic_store_n(&g_ltc.pending_caution, final_caution, __ATOMIC_RELEASE);
    }
    __atomic_add_fetch(&g_ltc.ui_rev, 1u, __ATOMIC_RELEASE);
    ltc_lock_release();

    __atomic_store_n(&g_ltc.worker_done, 1u, __ATOMIC_RELEASE);
    return 0;
}

__attribute__((visibility("default")))
void *ltc_sync_worker_entry(void *arg) {
    return ltc_sync_worker_impl(arg);
}

/* =========================================================================
 * 9. Worker Spawn / Reap, S&Q Free-Run TC Catch-Up & Lifecycle Hooks
 * ========================================================================= */
static void ltc_sq_tc_cancel_locked(int count_cancel) {
    uint32_t st = __atomic_load_n(&g_ltc.sq_tc_state, __ATOMIC_RELAXED);
    if (count_cancel &&
        (st == LTC_SQ_TC_FETCHING || st == LTC_SQ_TC_ARMED ||
         st == LTC_SQ_TC_SETTLING || st == LTC_SQ_TC_FIRING)) {
        __atomic_add_fetch(&g_ltc.sq_tc_cancel_count, 1u, __ATOMIC_RELAXED);
    }
    g_ltc.sq_tracked_valid            = 0u;
    g_ltc.sq_enter_grace_start_us     = 0u;
    g_ltc.sq_pause_mono_us            = 0u;
    g_ltc.sq_pause_from_hook          = 0u;
    g_ltc.sq_fetch_pause_mono_us      = 0u;
    g_ltc.sq_suspend_udate_valid      = 0u;
    __atomic_store_n(&g_ltc.sq_suspend_pending_wake, 0u, __ATOMIC_RELEASE);
    g_ltc.sq_suspend_wake_retries     = 0u;
    g_ltc.sq_anchor_accum_suspend_us  = 0u;
    g_ltc.sq_cancel_mismatch_start_us = 0u;
    g_ltc.sq_carrier_wait_start_us    = 0u;
    g_ltc.sq_rate_mismatch_start_us   = 0u;
    g_ltc.sq_had_carrier_wait         = 0u;
    __atomic_store_n(&g_ltc.sq_tc_manual_cancel, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&g_ltc.sq_tc_abort_req, 1u, __ATOMIC_RELEASE);
    __atomic_store_n(&g_ltc.sq_tc_state, LTC_SQ_TC_IDLE, __ATOMIC_RELEASE);
}

static void ltc_sq_tc_rate_for_cam(uint32_t ntsc, uint32_t base_fps,
                                   uint32_t *out_num, uint32_t *out_den) {
    if (base_fps == 24u) {
        if (ntsc == 0u) { *out_num = 24000u; *out_den = 1001u; }
        else            { *out_num = 24u;    *out_den = 1u;    }
    } else if (base_fps == 25u) {
        *out_num = 25u;
        *out_den = 1u;
    } else {
        if (ntsc == 0u) { *out_num = 30000u; *out_den = 1001u; }
        else            { *out_num = 30u;    *out_den = 1u;    }
    }
}

__attribute__((visibility("default")))
uint32_t ltc_sq_tc_frame_idx_from_tc(const ltc_tc_t *tc) {
    return ltc_tc_to_frame_idx(tc);
}

__attribute__((visibility("default")))
void ltc_sq_tc_frame_idx_to_tc(uint32_t idx, uint8_t fps_base, uint8_t df, ltc_tc_t *out_tc) {
    if (!out_tc) return;
    *out_tc = ltc_frame_idx_to_tc(idx, fps_base, df);
}

__attribute__((visibility("default")))
int ltc_sq_tc_udate_diff_us(const ltc_ds_date_time_t *from, const ltc_ds_date_time_t *to,
                            uint64_t *out_delta_us) {
    return ltc_udate_diff_us(from, to, out_delta_us);
}

__attribute__((visibility("default")))
void ltc_sq_tc_compute_target(const ltc_tc_t *anchor, uint64_t elapsed_us,
                              uint32_t rate_num, uint32_t rate_den, uint32_t d_uipc_us,
                              ltc_tc_t *out_target, uint32_t *out_lead_us) {
    if (!anchor || !out_target) return;
    if (rate_num == 0u || rate_den == 0u) {
        ltc_sq_tc_rate_for_cam(anchor->df ? 0u : 1u, anchor->fps_base, &rate_num, &rate_den);
    }
    if (elapsed_us > LTC_SQ_TC_MAX_SUSPEND_US) {
        elapsed_us = LTC_SQ_TC_MAX_SUSPEND_US;
    }

    uint32_t denom = 1000000u * rate_den;
    uint64_t eff_us = elapsed_us + (uint64_t)d_uipc_us;
    __uint128_t num = (__uint128_t)eff_us * (__uint128_t)rate_num + (__uint128_t)(denom - 1u);
    uint64_t k = ltc_udiv128_by_u32((uint64_t)(num >> 64u), (uint64_t)num, denom, 0);

    uint8_t fps = (anchor->fps_base == 24u || anchor->fps_base == 25u || anchor->fps_base == 30u)
                      ? anchor->fps_base : 30u;
    uint8_t df  = (anchor->df && fps == 30u) ? 1u : 0u;
    uint32_t total24  = ltc_tc_total_frames_24h(fps, df);
    uint32_t base_idx = ltc_tc_to_frame_idx(anchor);
    uint32_t target_idx = (uint32_t)((base_idx + (uint32_t)(k % (uint64_t)total24)) % total24);
    ltc_tc_t tgt = ltc_frame_idx_to_tc(target_idx, fps, df);

    /* Align 24p (23.976 / 24) to FF % 4 == 0 matching CP 0x005fd0c2! */
    if (fps == 24u && (tgt.ff & 3u) != 0u) {
        uint32_t extra = 4u - (tgt.ff & 3u);
        k += (uint64_t)extra;
        target_idx = (target_idx + extra) % total24;
        tgt = ltc_frame_idx_to_tc(target_idx, fps, df);
    }

    /* Compute exact send deadline in elapsed_us timebase: floor(k * denom / rate_num) */
    __uint128_t t_num = (__uint128_t)k * (__uint128_t)denom;
    uint64_t target_elapsed_us = ltc_udiv128_by_u32((uint64_t)(t_num >> 64u), (uint64_t)t_num,
                                                    rate_num, 0);
    uint64_t lead = (target_elapsed_us > eff_us) ? (target_elapsed_us - eff_us) : 0ULL;
    uint32_t t_frame_us = (uint32_t)((uint64_t)denom / (uint64_t)rate_num);
    uint64_t max_lead = (fps == 24u) ? (4ULL * (uint64_t)t_frame_us) : (uint64_t)t_frame_us;
    if (lead > max_lead) lead = max_lead;

    *out_target = tgt;
    if (out_lead_us) {
        *out_lead_us = (uint32_t)lead;
    }
}

static int ltc_sq_tc_is_any_rec_or_usb_lockfree(void) {
    if (ap_cdng_is_recording() != 0 || ltc_usb_is_recording() != 0) {
        return 1;
    }
    const volatile uint32_t *usb_st  = ltc_prm_usb_streaming_state();
    const volatile uint32_t *usb_del = ltc_prm_usb_streaming_delayed_ptr();
    if ((usb_st && *usb_st != 0u) ||
        (usb_del && (usb_del[0] == 1u || usb_del[1] == 1u))) {
        return 1;
    }
    return 0;
}

/* v6.25/v6.26: True while RAW/OG/MR/k32/S35 carrier-hop is actively migrating MOV_FMT / FPS / DF PRMs.
 * Always invoked OUTSIDE PRM lock and spinlocks!
 * NEVER poll cdng_sq_restore_is_pending() here: cdng_sq_poll_step(live_movie=1) permanently
 * pre-arms g_cdng_sq_restore_pending=1 throughout Normal Movie whenever RAW Video is ON (it is
 * only cleared inside True S&Q), which would keep carrier_busy==1 forever in Normal Movie! */
static int ltc_sq_tc_carrier_busy(void) {
    if (__atomic_load_n(&cdng_carrier_sync_pending, __ATOMIC_ACQUIRE) != 0u ||
        __atomic_load_n(&ad_mr_loading, __ATOMIC_ACQUIRE) != 0u ||
        __atomic_load_n(&ad_mr_recall_pending, __ATOMIC_ACQUIRE) != 0u ||
        og_movie_adapter_busy() != 0 ||
        k32_carrier_busy() != 0) {
        return 1;
    }
    return 0;
}

/* v6.26 HIGH-2: Lock-free eligibility check while SEND_CATCHUP is in flight / right before 0x0404.
 * Ensures rapid S&Q -> Movie -> S&Q/Photo bounces during 24p lead_us sleep NEVER blast 0x0404 into
 * S&Q/Photo and instead revert cleanly FIRING -> ARMED with the original anchor preserved. */
static int ltc_sq_tc_movie_still_eligible_lockfree(void) {
    const volatile uint32_t *mode_p = ltc_native_mode_get();
    const volatile uint32_t *em_p   = ltc_native_exposure_mode_get();
    const volatile uint32_t *run_p  = ltc_prm_tc_run_ptr();
    const volatile uint32_t *tcm_p  = ltc_prm_tc_mode_ptr();
    uint32_t sys_mode = mode_p ? *mode_p : 0u;
    uint32_t exp_mode = em_p   ? *em_p   : 0u;
    uint32_t tc_run   = run_p  ? *run_p  : 0u;
    uint32_t tc_mode  = tcm_p  ? *tcm_p  : 0u;
    if (sys_mode != 3u || !ltc_is_movie_exp_mode(exp_mode)) return 0;
    if (tc_run != 1u || tc_mode != 0u) return 0;
    if (ltc_sq_tc_carrier_busy() != 0) return 0;
    return 1;
}

static void *ltc_sq_tc_worker_impl(void *arg) {
    (void)arg;
    {
        unsigned long mask = 0x3UL; /* Pin worker strictly to CPU 0..1 */
        (void)ltc_sys3(LTC_NR_SCHED_SETAFFINITY, 0L, (long)sizeof(mask), (long)&mask);
    }

    uint32_t op = __atomic_load_n(&g_ltc.sq_tc_worker_op, __ATOMIC_ACQUIRE);

    /* Op 1: Short-lived (~1-2 ms) CP 0xE9 "LTCT" GET_TC anchor fetch on Movie -> S&Q edge */
    if (op == LTC_SQ_OP_FETCH_ANCHOR) {
        if (__atomic_load_n(&g_ltc.suspended, __ATOMIC_ACQUIRE) != 0u ||
            __atomic_load_n(&g_ltc.sq_tc_abort_req, __ATOMIC_ACQUIRE) != 0u ||
            __atomic_load_n(&g_ltc.sq_tc_manual_cancel, __ATOMIC_ACQUIRE) != 0u ||
            ltc_sq_tc_is_any_rec_or_usb_lockfree() ||
            ltc_stock_is_recording_183f394() != 0) {
            goto fetch_fail;
        }
        if (!ltc_ensure_tc_qid()) {
            goto fetch_fail;
        }

        ltc_cp_get_tc_rep_t rep;
        uint64_t t_rpc_rx_us = 0u;
        ltc_memzero(&rep, sizeof(rep));
        if (!ltc_cp_get_tc_rpc(&rep, &t_rpc_rx_us)) {
            goto fetch_fail;
        }

        /* Re-check cancel/REC/USB after reply arrives.
         * If Warm Suspend hit mid-fetch AFTER a valid CP reply arrived (suspended==1 and
         * no manual_cancel/REC/USB), preserve ARMED so ltc_power_off_run_hook() folds
         * awake time and snapshots udate immediately after joining this worker! */
        uint32_t susp_now = __atomic_load_n(&g_ltc.suspended, __ATOMIC_ACQUIRE);
        if (__atomic_load_n(&g_ltc.sq_tc_manual_cancel, __ATOMIC_ACQUIRE) != 0u ||
            (__atomic_load_n(&g_ltc.sq_tc_abort_req, __ATOMIC_ACQUIRE) != 0u && susp_now == 0u) ||
            ltc_sq_tc_is_any_rec_or_usb_lockfree() ||
            ltc_stock_is_recording_183f394() != 0) {
            goto fetch_fail;
        }

        ltc_sq_tc_lock_acquire();
        uint8_t  fps_base = g_ltc.sq_anchor_tc.fps_base;
        uint8_t  df       = g_ltc.sq_anchor_tc.df;
        uint32_t rate_num = g_ltc.sq_anchor_rate_num;
        uint32_t rate_den = g_ltc.sq_anchor_rate_den;
        uint64_t pause_us = g_ltc.sq_fetch_pause_mono_us;
        ltc_sq_tc_lock_release();

        ltc_tc_t cand;
        cand.hh       = rep.hh;
        cand.mm       = rep.mm;
        cand.ss       = rep.ss;
        cand.ff       = rep.ff;
        cand.df       = (fps_base == 30u && df != 0u) ? 1u : 0u;
        cand.fps_base = fps_base;
        cand.channel  = 0u;
        cand.valid    = 1u;

        if (!ltc_tc_is_valid(&cand)) {
            goto fetch_fail;
        }

        /* Exact anchor timebase:
         *   - When CP already paused (s_tc_mode == 1, Rec Run), CP 0x0106b078 is frozen at
         *     T_pause_mono_us (latched on 0x0358ca54 tc_run=0 / HAITA clamp ~118-148 ms earlier).
         *   - When CP is still Free Run (s_tc_mode != 1), anchor at t_rpc_rx_us.
         *   - On 50p/60p (fps_base 25/30) with CP half_step == 1, subtract half a base-frame
         *     period (rate_den * 1e6 / (2 * rate_num)) so exact 0.5-frame phase is preserved. */
        uint64_t anchor_mono = (rep.s_tc_mode == 1u) ? pause_us : t_rpc_rx_us;
        if (anchor_mono == 0u) {
            anchor_mono = (t_rpc_rx_us != 0u) ? t_rpc_rx_us : pause_us;
        }
        if (anchor_mono == 0u) {
            goto fetch_fail;
        }
        if (rep.half_step == 1u && (fps_base == 25u || fps_base == 30u) &&
            rate_num != 0u && rate_den != 0u) {
            uint64_t half_frame_us = ((uint64_t)rate_den * 1000000ULL) / ((uint64_t)rate_num * 2ULL);
            if (anchor_mono > half_frame_us) {
                anchor_mono -= half_frame_us;
            }
        }

        ltc_sq_tc_lock_acquire();
        g_ltc.sq_anchor_tc            = cand;
        g_ltc.sq_anchor_mono_us       = anchor_mono;
        g_ltc.sq_enter_grace_start_us = 0u;
        g_ltc.sq_pause_mono_us        = 0u;
        g_ltc.sq_pause_from_hook      = 0u;
        __atomic_store_n(&g_ltc.sq_tc_state, LTC_SQ_TC_ARMED, __ATOMIC_RELEASE);
        ltc_sq_tc_lock_release();

        __atomic_add_fetch(&g_ltc.sq_tc_fetch_ok_count, 1u, __ATOMIC_RELAXED);
        __atomic_store_n(&g_ltc.sq_tc_worker_op, LTC_SQ_OP_NONE, __ATOMIC_RELEASE);
        __atomic_store_n(&g_ltc.sq_tc_worker_done, 1u, __ATOMIC_RELEASE);
        return 0;

    fetch_fail:
        __atomic_add_fetch(&g_ltc.sq_tc_fetch_fail_count, 1u, __ATOMIC_RELAXED);
        ltc_sq_tc_lock_acquire();
        ltc_sq_tc_cancel_locked(1);
        ltc_sq_tc_lock_release();
        __atomic_store_n(&g_ltc.sq_tc_worker_op, LTC_SQ_OP_NONE, __ATOMIC_RELEASE);
        __atomic_store_n(&g_ltc.sq_tc_worker_done, 1u, __ATOMIC_RELEASE);
        return 0;
    }

    if (op != LTC_SQ_OP_SEND_CATCHUP) {
        __atomic_store_n(&g_ltc.sq_tc_worker_op, LTC_SQ_OP_NONE, __ATOMIC_RELEASE);
        __atomic_store_n(&g_ltc.sq_tc_worker_done, 1u, __ATOMIC_RELEASE);
        return 0;
    }

    /* Op 2: Frame-aligned UIPC 0x200d / 0x0404 Free-Run catch-up on S&Q -> Movie exit */
    int preserve_for_suspend = 0;
    int rearm_on_bounce = 0;
    int sent_ok = 0;

    if (__atomic_load_n(&g_ltc.suspended, __ATOMIC_ACQUIRE) != 0u) {
        preserve_for_suspend = 1;
        goto done;
    }
    if (__atomic_load_n(&g_ltc.sq_tc_manual_cancel, __ATOMIC_ACQUIRE) != 0u ||
        ltc_sq_tc_is_any_rec_or_usb_lockfree() ||
        ltc_stock_is_recording_183f394() != 0) {
        goto done;
    }
    if (!ltc_sq_tc_movie_still_eligible_lockfree()) {
        rearm_on_bounce = 1;
        goto done;
    }
    if (__atomic_load_n(&g_ltc.sq_tc_abort_req, __ATOMIC_ACQUIRE) != 0u) {
        goto done;
    }

    /* Reuse bb_qid ONLY (ZERO ADT flow[5] / DMM / 0x0334 / 0x0322 / 0x033f / 0x0339 touches!) */
    if (!ltc_ensure_bb_qid()) {
        goto done;
    }

    /* Copy anchor snapshot atomically */
    ltc_sq_tc_lock_acquire();
    ltc_tc_t anchor   = g_ltc.sq_anchor_tc;
    uint32_t rate_num = g_ltc.sq_anchor_rate_num;
    uint32_t rate_den = g_ltc.sq_anchor_rate_den;
    uint64_t a_mono   = g_ltc.sq_anchor_mono_us;
    uint64_t a_susp   = g_ltc.sq_anchor_accum_suspend_us;
    ltc_sq_tc_lock_release();

    if (!anchor.valid) {
        goto done;
    }

    uint32_t d_uipc = g_ltc.delay_override_valid ? g_ltc.uipc_delay_override_us : LTC_DEFAULT_UIPC_DELAY_US;
    uint64_t now_us = ltc_monotonic_us();
    uint64_t awake_us = (now_us != 0u && now_us >= a_mono) ? (now_us - a_mono) : 0ULL;
    uint64_t elapsed_us = awake_us + a_susp;

    ltc_tc_t target_tc;
    uint32_t lead_us = 0u;
    ltc_sq_tc_compute_target(&anchor, elapsed_us, rate_num, rate_den, d_uipc,
                             &target_tc, &lead_us);

    if (lead_us > 0u) {
        if (now_us != 0u) {
            if (!ltc_sleep_abortable_until_flag_us(now_us + (uint64_t)lead_us,
                                                   &g_ltc.sq_tc_abort_req)) {
                if (__atomic_load_n(&g_ltc.suspended, __ATOMIC_ACQUIRE) != 0u) {
                    preserve_for_suspend = 1;
                } else if (__atomic_load_n(&g_ltc.sq_tc_manual_cancel, __ATOMIC_ACQUIRE) == 0u &&
                           !ltc_sq_tc_is_any_rec_or_usb_lockfree() &&
                           !ltc_sq_tc_movie_still_eligible_lockfree()) {
                    rearm_on_bounce = 1;
                }
                goto done;
            }
        } else {
            ltc_sleep_us(lead_us);
        }
    }

    /* Fast lock-free post-wakeup abort, REC/USB & Movie-eligibility check right before UIPC 0x0404 */
    if (__atomic_load_n(&g_ltc.suspended, __ATOMIC_ACQUIRE) != 0u) {
        preserve_for_suspend = 1;
        goto done;
    }
    if (__atomic_load_n(&g_ltc.sq_tc_manual_cancel, __ATOMIC_ACQUIRE) != 0u ||
        ltc_sq_tc_is_any_rec_or_usb_lockfree()) {
        goto done;
    }
    if (!ltc_sq_tc_movie_still_eligible_lockfree()) {
        rearm_on_bounce = 1;
        goto done;
    }
    if (__atomic_load_n(&g_ltc.sq_tc_abort_req, __ATOMIC_ACQUIRE) != 0u) {
        goto done;
    }

    if (ltc_uipc_send_set_tc(&target_tc)) {
        sent_ok = 1;
        ltc_sq_tc_lock_acquire();
        g_ltc.sq_tc_last_target_tc = target_tc;
        ltc_sq_tc_lock_release();
        __atomic_add_fetch(&g_ltc.sq_tc_catchup_count, 1u, __ATOMIC_RELAXED);
    }

done:
    ltc_sq_tc_lock_acquire();
    if (preserve_for_suspend) {
        __atomic_store_n(&g_ltc.sq_tc_state, LTC_SQ_TC_SETTLING, __ATOMIC_RELEASE);
    } else if (rearm_on_bounce) {
        /* v6.26 HIGH-2: Preserve original anchor across rapid S&Q/Photo/carrier bounce during FIRING! */
        g_ltc.sq_settle_start_mono_us     = 0u;
        g_ltc.sq_cancel_mismatch_start_us = 0u;
        g_ltc.sq_carrier_wait_start_us    = 0u;
        g_ltc.sq_rate_mismatch_start_us   = 0u;
        g_ltc.sq_had_carrier_wait         = 0u;
        __atomic_store_n(&g_ltc.sq_tc_abort_req, 0u, __ATOMIC_RELEASE);
        __atomic_store_n(&g_ltc.sq_tc_state, LTC_SQ_TC_ARMED, __ATOMIC_RELEASE);
    } else if (sent_ok) {
        /* v6.26 HIGH-2: Transition FIRING -> TRACKING directly (re-seeding tracked rate/DF from
         * the just-committed Movie anchor) so rapid back-to-back Movie -> S&Q within the 100 ms
         * slow-tick period immediately catches ltc_notify_tc_run_set(0)! */
        uint8_t  tr_fps = g_ltc.sq_anchor_tc.fps_base;
        uint8_t  tr_df  = g_ltc.sq_anchor_tc.df;
        uint32_t tr_num = g_ltc.sq_anchor_rate_num;
        uint32_t tr_den = g_ltc.sq_anchor_rate_den;
        int keep_tracking = (__atomic_load_n(&g_ltc.sq_tc_manual_cancel, __ATOMIC_ACQUIRE) == 0u &&
                             __atomic_load_n(&g_ltc.suspended, __ATOMIC_ACQUIRE) == 0u &&
                             tr_fps != 0u && tr_num != 0u && tr_den != 0u) ? 1 : 0;
        ltc_sq_tc_cancel_locked(0);
        if (keep_tracking) {
            g_ltc.sq_tracked_fps_base = tr_fps;
            g_ltc.sq_tracked_df       = tr_df;
            g_ltc.sq_tracked_rate_num = tr_num;
            g_ltc.sq_tracked_rate_den = tr_den;
            g_ltc.sq_tracked_valid    = 1u;
            __atomic_store_n(&g_ltc.sq_tc_abort_req, 0u, __ATOMIC_RELEASE);
            __atomic_store_n(&g_ltc.sq_tc_state, LTC_SQ_TC_TRACKING, __ATOMIC_RELEASE);
        }
    } else {
        ltc_sq_tc_cancel_locked(1);
    }
    ltc_sq_tc_lock_release();

    __atomic_store_n(&g_ltc.sq_tc_worker_op, LTC_SQ_OP_NONE, __ATOMIC_RELEASE);
    __atomic_store_n(&g_ltc.sq_tc_worker_done, 1u, __ATOMIC_RELEASE);
    return 0;
}

__attribute__((visibility("default")))
void *ltc_sq_tc_worker_entry(void *arg) {
    return ltc_sq_tc_worker_impl(arg);
}

static void ltc_reap_finished_under_join_lock(void) {
    int need_ltc = (__atomic_load_n(&g_ltc.worker_tid_valid, __ATOMIC_ACQUIRE) != 0u &&
                    __atomic_load_n(&g_ltc.worker_done, __ATOMIC_ACQUIRE) != 0u);
    int need_sq  = (__atomic_load_n(&g_ltc.sq_tc_worker_tid_valid, __ATOMIC_ACQUIRE) != 0u &&
                    __atomic_load_n(&g_ltc.sq_tc_worker_done, __ATOMIC_ACQUIRE) != 0u);
    if (!need_ltc && !need_sq) {
        return;
    }
    ltc_pthread_join_fn join_fn = (ltc_pthread_join_fn)ltc_plt_dlsym(0, ltc_sym_pt_join);
    if (need_ltc) {
        unsigned long tid = g_ltc.worker_tid;
        __atomic_store_n(&g_ltc.worker_tid_valid, 0u, __ATOMIC_RELEASE);
        if (join_fn) (void)join_fn(tid, 0);
    }
    if (need_sq) {
        unsigned long tid = g_ltc.sq_tc_worker_tid;
        __atomic_store_n(&g_ltc.sq_tc_worker_tid_valid, 0u, __ATOMIC_RELEASE);
        if (join_fn) (void)join_fn(tid, 0);
    }
}

static void ltc_reap_worker_nonblocking(void) {
    int need_ltc = (__atomic_load_n(&g_ltc.worker_done, __ATOMIC_ACQUIRE) != 0u &&
                    __atomic_load_n(&g_ltc.worker_tid_valid, __ATOMIC_ACQUIRE) != 0u);
    int need_sq  = (__atomic_load_n(&g_ltc.sq_tc_worker_done, __ATOMIC_ACQUIRE) != 0u &&
                    __atomic_load_n(&g_ltc.sq_tc_worker_tid_valid, __ATOMIC_ACQUIRE) != 0u);
    if (!need_ltc && !need_sq) {
        return;
    }
    if (__atomic_exchange_n(&g_ltc.join_lock, 1u, __ATOMIC_ACQ_REL) != 0u) {
        return;
    }
    ltc_reap_finished_under_join_lock();
    __atomic_store_n(&g_ltc.join_lock, 0u, __ATOMIC_RELEASE);
}

static void ltc_join_worker_blocking(void) {
    while (__atomic_exchange_n(&g_ltc.join_lock, 1u, __ATOMIC_ACQ_REL) != 0u) {
        /* wait for any concurrent non-blocking reap */
    }
    ltc_pthread_join_fn join_fn = (ltc_pthread_join_fn)ltc_plt_dlsym(0, ltc_sym_pt_join);
    if (__atomic_load_n(&g_ltc.worker_tid_valid, __ATOMIC_ACQUIRE) != 0u) {
        unsigned long tid = g_ltc.worker_tid;
        __atomic_store_n(&g_ltc.worker_tid_valid, 0u, __ATOMIC_RELEASE);
        if (join_fn) (void)join_fn(tid, 0);
    }
    if (__atomic_load_n(&g_ltc.sq_tc_worker_tid_valid, __ATOMIC_ACQUIRE) != 0u) {
        unsigned long tid = g_ltc.sq_tc_worker_tid;
        __atomic_store_n(&g_ltc.sq_tc_worker_tid_valid, 0u, __ATOMIC_RELEASE);
        if (join_fn) (void)join_fn(tid, 0);
    }
    __atomic_store_n(&g_ltc.join_lock, 0u, __ATOMIC_RELEASE);
}

static int ltc_start_worker_async(void) {
    if (__atomic_load_n(&g_ltc.suspended, __ATOMIC_ACQUIRE) != 0u) {
        return 0;
    }
    ltc_reap_worker_nonblocking();

    while (__atomic_exchange_n(&g_ltc.join_lock, 1u, __ATOMIC_ACQ_REL) != 0u) {
        /* wait briefly */
    }
    ltc_reap_finished_under_join_lock();
    /* Re-check g_ltc.suspended & mutual exclusion with S&Q TC worker INSIDE join_lock */
    uint32_t cur_sq_st = __atomic_load_n(&g_ltc.sq_tc_state, __ATOMIC_ACQUIRE);
    if (__atomic_load_n(&g_ltc.suspended, __ATOMIC_ACQUIRE) != 0u ||
        __atomic_load_n(&g_ltc.worker_tid_valid, __ATOMIC_ACQUIRE) != 0u ||
        __atomic_load_n(&g_ltc.sq_tc_worker_tid_valid, __ATOMIC_ACQUIRE) != 0u ||
        __atomic_load_n(&g_ltc.state, __ATOMIC_ACQUIRE) == LTC_STATE_SYNCING ||
        cur_sq_st == LTC_SQ_TC_FETCHING ||
        cur_sq_st == LTC_SQ_TC_FIRING) {
        __atomic_store_n(&g_ltc.join_lock, 0u, __ATOMIC_RELEASE);
        return 0; /* suspend active, S&Q worker active, or double-click ignored */
    }

    ltc_pthread_create_fn create_fn = (ltc_pthread_create_fn)ltc_plt_dlsym(0, ltc_sym_pt_create);
    if (!create_fn) {
        __atomic_store_n(&g_ltc.last_err, LTC_ERR_IPC, __ATOMIC_RELEASE);
        __atomic_store_n(&g_ltc.state, LTC_STATE_FAILED, __ATOMIC_RELEASE);
        __atomic_store_n(&g_ltc.pending_caution_us, ltc_monotonic_us(), __ATOMIC_RELEASE);
        __atomic_store_n(&g_ltc.pending_caution, LTC_CAUT_NO_LTC, __ATOMIC_RELEASE);
        __atomic_add_fetch(&g_ltc.ui_rev, 1u, __ATOMIC_RELEASE);
        __atomic_store_n(&g_ltc.join_lock, 0u, __ATOMIC_RELEASE);
        return 0;
    }

    __atomic_store_n(&g_ltc.abort_req, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&g_ltc.worker_done, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&g_ltc.pending_caution, LTC_CAUT_NONE, __ATOMIC_RELEASE);
    __atomic_store_n(&g_ltc.last_err, LTC_ERR_NONE, __ATOMIC_RELEASE);
    __atomic_store_n(&g_ltc.state, LTC_STATE_SYNCING, __ATOMIC_RELEASE);
    __atomic_add_fetch(&g_ltc.ui_rev, 1u, __ATOMIC_RELEASE);

    unsigned long tid = 0UL;
    if (create_fn(&tid, 0, ltc_sync_worker_impl, 0) != 0) {
        __atomic_store_n(&g_ltc.last_err, LTC_ERR_IPC, __ATOMIC_RELEASE);
        __atomic_store_n(&g_ltc.state, LTC_STATE_FAILED, __ATOMIC_RELEASE);
        __atomic_store_n(&g_ltc.pending_caution_us, ltc_monotonic_us(), __ATOMIC_RELEASE);
        __atomic_store_n(&g_ltc.pending_caution, LTC_CAUT_NO_LTC, __ATOMIC_RELEASE);
        __atomic_store_n(&g_ltc.worker_done, 1u, __ATOMIC_RELEASE);
        __atomic_add_fetch(&g_ltc.ui_rev, 1u, __ATOMIC_RELEASE);
        __atomic_store_n(&g_ltc.join_lock, 0u, __ATOMIC_RELEASE);
        return 0;
    }

    g_ltc.worker_tid = tid;
    __atomic_store_n(&g_ltc.worker_tid_valid, 1u, __ATOMIC_RELEASE);
    __atomic_store_n(&g_ltc.join_lock, 0u, __ATOMIC_RELEASE);
    return 1;
}

static int ltc_sq_tc_start_worker_async(uint32_t op) {
    if (__atomic_load_n(&g_ltc.suspended, __ATOMIC_ACQUIRE) != 0u) {
        return 0;
    }
    ltc_reap_worker_nonblocking();

    while (__atomic_exchange_n(&g_ltc.join_lock, 1u, __ATOMIC_ACQ_REL) != 0u) {
        /* wait briefly */
    }
    /* Reap any just-finished FETCH_ANCHOR / LTC worker right under join_lock! */
    ltc_reap_finished_under_join_lock();

    /* Mutual exclusion with LTC jam-sync worker and any in-flight S&Q TC worker */
    uint32_t cur_sq_st = __atomic_load_n(&g_ltc.sq_tc_state, __ATOMIC_ACQUIRE);
    if (__atomic_load_n(&g_ltc.suspended, __ATOMIC_ACQUIRE) != 0u ||
        __atomic_load_n(&g_ltc.worker_tid_valid, __ATOMIC_ACQUIRE) != 0u ||
        __atomic_load_n(&g_ltc.sq_tc_worker_tid_valid, __ATOMIC_ACQUIRE) != 0u ||
        __atomic_load_n(&g_ltc.state, __ATOMIC_ACQUIRE) == LTC_STATE_SYNCING ||
        cur_sq_st == LTC_SQ_TC_FETCHING ||
        cur_sq_st == LTC_SQ_TC_FIRING) {
        __atomic_store_n(&g_ltc.join_lock, 0u, __ATOMIC_RELEASE);
        return 0;
    }

    ltc_pthread_create_fn create_fn = (ltc_pthread_create_fn)ltc_plt_dlsym(0, ltc_sym_pt_create);
    if (!create_fn) {
        ltc_sq_tc_lock_acquire();
        ltc_sq_tc_cancel_locked(1);
        ltc_sq_tc_lock_release();
        __atomic_store_n(&g_ltc.join_lock, 0u, __ATOMIC_RELEASE);
        return 0;
    }

    uint32_t next_st = (op == LTC_SQ_OP_FETCH_ANCHOR) ? LTC_SQ_TC_FETCHING : LTC_SQ_TC_FIRING;
    __atomic_store_n(&g_ltc.sq_tc_worker_op, op, __ATOMIC_RELEASE);
    __atomic_store_n(&g_ltc.sq_tc_abort_req, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&g_ltc.sq_tc_worker_done, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&g_ltc.sq_tc_state, next_st, __ATOMIC_RELEASE);

    unsigned long tid = 0UL;
    if (create_fn(&tid, 0, ltc_sq_tc_worker_impl, 0) != 0) {
        ltc_sq_tc_lock_acquire();
        ltc_sq_tc_cancel_locked(1);
        ltc_sq_tc_lock_release();
        __atomic_store_n(&g_ltc.sq_tc_worker_op, LTC_SQ_OP_NONE, __ATOMIC_RELEASE);
        __atomic_store_n(&g_ltc.sq_tc_worker_done, 1u, __ATOMIC_RELEASE);
        __atomic_store_n(&g_ltc.join_lock, 0u, __ATOMIC_RELEASE);
        return 0;
    }

    g_ltc.sq_tc_worker_tid = tid;
    __atomic_store_n(&g_ltc.sq_tc_worker_tid_valid, 1u, __ATOMIC_RELEASE);
    __atomic_store_n(&g_ltc.join_lock, 0u, __ATOMIC_RELEASE);
    return 1;
}

static void ltc_sq_tc_try_resolve_wake_udate(void) {
    if (__atomic_load_n(&g_ltc.sq_suspend_pending_wake, __ATOMIC_ACQUIRE) == 0u) {
        return;
    }

    ltc_sq_tc_lock_acquire();
    if (!g_ltc.sq_suspend_pending_wake || !g_ltc.sq_suspend_udate_valid) {
        __atomic_store_n(&g_ltc.sq_suspend_pending_wake, 0u, __ATOMIC_RELEASE);
        g_ltc.sq_suspend_udate_valid = 0u;
        ltc_sq_tc_lock_release();
        return;
    }
    ltc_ds_date_time_t dt_sleep = g_ltc.sq_suspend_sleep_udate;
    ltc_sq_tc_lock_release();

    ltc_ds_date_time_t dt_wake;
    ltc_memzero(&dt_wake, sizeof(dt_wake));
    int32_t rc = ltc_udate_get_date_time(&dt_wake);
    uint64_t now_mono = ltc_monotonic_us();

    ltc_sq_tc_lock_acquire();
    if (g_ltc.sq_suspend_pending_wake && g_ltc.sq_suspend_udate_valid) {
        if (rc == 0) {
            uint64_t delta_us = 0u;
            if (ltc_udate_diff_us(&dt_sleep, &dt_wake, &delta_us)) {
                g_ltc.sq_anchor_accum_suspend_us += delta_us;
            }
            if (now_mono != 0u) {
                g_ltc.sq_anchor_mono_us = now_mono;
                if (__atomic_load_n(&g_ltc.sq_tc_state, __ATOMIC_RELAXED) == LTC_SQ_TC_SETTLING) {
                    g_ltc.sq_settle_start_mono_us = now_mono;
                }
            }
            g_ltc.sq_suspend_udate_valid = 0u;
            g_ltc.sq_suspend_wake_retries = 0u;
            __atomic_store_n(&g_ltc.sq_suspend_pending_wake, 0u, __ATOMIC_RELEASE);
        } else {
            g_ltc.sq_suspend_wake_retries++;
            if (g_ltc.sq_suspend_wake_retries >= LTC_SQ_TC_UDATE_RETRY_MAX) {
                if (now_mono != 0u) {
                    g_ltc.sq_anchor_mono_us = now_mono;
                }
                g_ltc.sq_suspend_udate_valid = 0u;
                g_ltc.sq_suspend_wake_retries = 0u;
                __atomic_store_n(&g_ltc.sq_suspend_pending_wake, 0u, __ATOMIC_RELEASE);
            }
        }
    }
    ltc_sq_tc_lock_release();
}

__attribute__((visibility("default")))
void ltc_notify_manual_tc_preset(void) {
    ltc_sq_tc_lock_acquire();
    uint32_t st = __atomic_load_n(&g_ltc.sq_tc_state, __ATOMIC_RELAXED);
    if (st == LTC_SQ_TC_FETCHING || st == LTC_SQ_TC_ARMED ||
        st == LTC_SQ_TC_SETTLING || st == LTC_SQ_TC_FIRING) {
        __atomic_store_n(&g_ltc.sq_tc_manual_cancel, 1u, __ATOMIC_RELEASE);
        __atomic_store_n(&g_ltc.sq_tc_abort_req, 1u, __ATOMIC_RELEASE);
    } else {
        g_ltc.sq_tracked_valid        = 0u;
        g_ltc.sq_enter_grace_start_us = 0u;
        g_ltc.sq_pause_mono_us        = 0u;
        g_ltc.sq_pause_from_hook      = 0u;
        __atomic_store_n(&g_ltc.sq_tc_state, LTC_SQ_TC_IDLE, __ATOMIC_RELEASE);
    }
    ltc_sq_tc_lock_release();
}

/* v6.85: Called from sequence_sys_set_timecode_run::run (vtable 0x059dc3f0 -> 0x0358ca54).
 * Latches exact (<1 ms) T_pause_mono_us right when AP sends 0x200d/0x0402(0) to pause CP! */
__attribute__((visibility("default")))
void ltc_notify_tc_run_set(uint32_t run_val) {
    uint64_t now_mono = (run_val == 0u) ? ltc_monotonic_us() : 0u;
    ltc_sq_tc_lock_acquire();
    uint32_t st = __atomic_load_n(&g_ltc.sq_tc_state, __ATOMIC_RELAXED);
    if (st == LTC_SQ_TC_TRACKING && g_ltc.sq_tracked_valid) {
        if (run_val == 0u) {
            if (!g_ltc.sq_pause_from_hook && now_mono != 0u) {
                g_ltc.sq_pause_mono_us   = now_mono;
                g_ltc.sq_pause_from_hook = 1u;
            }
            if (g_ltc.sq_enter_grace_start_us == 0u && now_mono != 0u) {
                g_ltc.sq_enter_grace_start_us = now_mono;
            }
        } else if (run_val == 1u) {
            g_ltc.sq_pause_mono_us        = 0u;
            g_ltc.sq_pause_from_hook      = 0u;
            g_ltc.sq_enter_grace_start_us = 0u;
        }
    }
    ltc_sq_tc_lock_release();
}

__attribute__((visibility("default")))
void ltc_power_off_run_hook(void *self) {
    __atomic_store_n(&g_ltc.suspended, 1u, __ATOMIC_RELEASE);
    __atomic_store_n(&g_ltc.abort_req, 1u, __ATOMIC_RELEASE);
    __atomic_store_n(&g_ltc.sq_tc_abort_req, 1u, __ATOMIC_RELEASE);
    __atomic_store_n(&g_ltc.pending_caution, LTC_CAUT_NONE, __ATOMIC_RELEASE);
    ltc_join_worker_blocking();

    /* v6.84 Item 3: Fold awake S&Q time & snapshot hardware RTC (udate) if armed/settling */
    uint32_t sq_st = __atomic_load_n(&g_ltc.sq_tc_state, __ATOMIC_ACQUIRE);
    if (sq_st == LTC_SQ_TC_ARMED || sq_st == LTC_SQ_TC_SETTLING) {
        uint64_t now_mono = ltc_monotonic_us();
        int need_sleep_udate = 0;
        ltc_sq_tc_lock_acquire();
        if (!g_ltc.sq_suspend_pending_wake) {
            if (now_mono != 0u && now_mono >= g_ltc.sq_anchor_mono_us) {
                g_ltc.sq_anchor_accum_suspend_us += (now_mono - g_ltc.sq_anchor_mono_us);
                g_ltc.sq_anchor_mono_us = now_mono;
            }
            need_sleep_udate = 1;
        }
        ltc_sq_tc_lock_release();

        if (need_sleep_udate) {
            ltc_ds_date_time_t dt_sleep;
            ltc_memzero(&dt_sleep, sizeof(dt_sleep));
            if (ltc_udate_get_date_time(&dt_sleep) == 0 && ltc_udate_is_valid(&dt_sleep)) {
                ltc_sq_tc_lock_acquire();
                g_ltc.sq_suspend_sleep_udate = dt_sleep;
                g_ltc.sq_suspend_udate_valid = 1u;
                g_ltc.sq_suspend_wake_retries = 0u;
                __atomic_store_n(&g_ltc.sq_suspend_pending_wake, 1u, __ATOMIC_RELEASE);
                ltc_sq_tc_lock_release();
            }
        }
    }

    prev_ltc_power_off_run(self);
}

__attribute__((visibility("default")))
void ltc_power_on_run_hook(void *self) {
    prev_ltc_power_on_run(self);
    __atomic_store_n(&g_ltc.abort_req, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&g_ltc.sq_tc_abort_req, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&g_ltc.suspended, 0u, __ATOMIC_RELEASE);

    /* Attempt immediate wake udate read; on early-wake failure ltc_tick_poll retries lazily */
    ltc_sq_tc_try_resolve_wake_udate();
}

__attribute__((visibility("default")))
void ltc_power_off_cancel_run_hook(void *self) {
    prev_ltc_power_off_cancel_run(self);
    __atomic_store_n(&g_ltc.abort_req, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&g_ltc.sq_tc_abort_req, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&g_ltc.suspended, 0u, __ATOMIC_RELEASE);

    ltc_sq_tc_lock_acquire();
    g_ltc.sq_suspend_udate_valid = 0u;
    g_ltc.sq_suspend_wake_retries = 0u;
    __atomic_store_n(&g_ltc.sq_suspend_pending_wake, 0u, __ATOMIC_RELEASE);
    if (__atomic_load_n(&g_ltc.sq_tc_state, __ATOMIC_RELAXED) == LTC_SQ_TC_SETTLING) {
        uint64_t now_mono = ltc_monotonic_us();
        if (now_mono != 0u) g_ltc.sq_settle_start_mono_us = now_mono;
    }
    ltc_sq_tc_lock_release();
}

static void ltc_sq_tc_tick_fsm(void) {
    if (__atomic_load_n(&g_ltc.suspended, __ATOMIC_ACQUIRE) != 0u) {
        return;
    }

    uint32_t sq_st = __atomic_load_n(&g_ltc.sq_tc_state, __ATOMIC_ACQUIRE);
    if (sq_st == LTC_SQ_TC_FETCHING || sq_st == LTC_SQ_TC_FIRING) {
        /* Let in-flight short-lived worker perform final state transition cleanly;
         * abort FIRING immediately if user leaves Normal Movie / tc_run!=1 / carrier resumes! */
        if (ltc_sq_tc_is_any_rec_or_usb_lockfree() ||
            (sq_st == LTC_SQ_TC_FIRING && !ltc_sq_tc_movie_still_eligible_lockfree())) {
            __atomic_store_n(&g_ltc.sq_tc_abort_req, 1u, __ATOMIC_RELEASE);
        }
        return;
    }

    /* Handle explicit manual TC preset cancel immediately */
    if (__atomic_load_n(&g_ltc.sq_tc_manual_cancel, __ATOMIC_ACQUIRE) != 0u) {
        ltc_sq_tc_lock_acquire();
        ltc_sq_tc_cancel_locked(1);
        ltc_sq_tc_lock_release();
        return;
    }

    /* Resolve deferred wake udate outside PRM lock (IPC call) */
    if (__atomic_load_n(&g_ltc.sq_suspend_pending_wake, __ATOMIC_ACQUIRE) != 0u) {
        ltc_sq_tc_try_resolve_wake_udate();
    }

    /* Zero-lock fast path in Photo/Playback/Idle-S&Q when idle (0 IPC, 0 threads, 0 PRM locks) */
    if (sq_st == LTC_SQ_TC_IDLE) {
        const volatile uint32_t *m_p = ltc_native_mode_get();
        if (!m_p || *m_p != 3u) {
            return;
        }
        const volatile uint32_t *e_p = ltc_native_exposure_mode_get();
        uint32_t em_fast = e_p ? *e_p : 0u;
        if (!ltc_is_movie_exp_mode(em_fast)) {
            return;
        }
    }

    /* Atomic PRM snapshot (NO dead PRM 0x363b read; live TC fetched via CP 0xE9 "LTCT" on S&Q edge) */
    uint64_t guard = 0u;
    ltc_stock_prm_lock(&guard);

    const volatile uint32_t *mode_p = ltc_native_mode_get();
    const volatile uint32_t *em_p   = ltc_native_exposure_mode_get();
    const volatile uint32_t *ntsc_p = ltc_native_ntsc_get();
    const volatile uint32_t *fmt_p  = ltc_native_format_get();
    const volatile uint32_t *df_p   = ltc_prm_df_mode_ptr();
    const volatile uint32_t *run_p  = ltc_prm_tc_run_ptr();
    const volatile uint32_t *tcm_p  = ltc_prm_tc_mode_ptr();

    uint32_t sys_mode = mode_p ? *mode_p : 0u;
    uint32_t exp_mode = em_p   ? *em_p   : 0u;
    uint32_t ntsc     = ntsc_p ? *ntsc_p : 0u;
    uint32_t fmt      = fmt_p  ? *fmt_p  : 7u;
    uint32_t df_prm   = df_p   ? *df_p   : 1u;
    uint32_t tc_run   = run_p  ? *run_p  : 0u;
    uint32_t tc_mode  = tcm_p  ? *tcm_p  : 0u;

    int is_movie = (sys_mode == 3u && ltc_is_movie_exp_mode(exp_mode)) ? 1 : 0;
    int is_sq    = (sys_mode == 3u && ltc_is_sq_exp_mode(exp_mode)) ? 1 : 0;

    uint32_t base_fps = 30u;
    if (ntsc == 1u) {
        base_fps = 25u;
    } else if (!is_sq) {
        const volatile uint32_t *fp = 0;
        if (fmt == 6u)       fp = ltc_native_hs_frame_get();
        else if (fmt == 7u)  fp = ltc_native_frame_get();
        else if (fmt == 8u)  fp = ltc_native_shd_frame_get();
        else if (fmt == 9u)  fp = ltc_native_si4k_frame_get();
        else if (fmt == 10u) fp = ltc_native_sihd_frame_get();
        else                 fp = ltc_native_frame_get();
        uint32_t fps_raw = fp ? *fp : 2u;
        if (fps_raw == 4u) base_fps = 24u;
        else if (fps_raw == 1u || fps_raw == 3u || fps_raw == 6u) base_fps = 25u;
        else base_fps = 30u;
    }

    ltc_stock_prm_unlock(&guard);

    const volatile uint32_t *usb_st = ltc_prm_usb_streaming_state();
    int any_rec = (ap_cdng_is_recording() != 0 ||
                   ltc_usb_is_recording() != 0 ||
                   ltc_stock_is_recording_183f394() != 0) ? 1 : 0;
    int usb_stream = ((usb_st && *usb_st != 0u) ||
                      ltc_is_usb_streaming_delayed() != 0) ? 1 : 0;
    int carrier_busy = ltc_sq_tc_carrier_busy();

    uint64_t now_mono = ltc_monotonic_us();
    uint32_t rate_num = 30u, rate_den = 1u;
    ltc_sq_tc_rate_for_cam(ntsc, base_fps, &rate_num, &rate_den);
    uint8_t cur_df = (base_fps == 30u && df_prm == 0u) ? 1u : 0u;

    uint32_t spawn_op = LTC_SQ_OP_NONE;

    ltc_sq_tc_lock_acquire();
    sq_st = __atomic_load_n(&g_ltc.sq_tc_state, __ATOMIC_RELAXED);

    if (sq_st == LTC_SQ_TC_IDLE || sq_st == LTC_SQ_TC_TRACKING) {
        if (is_movie && !any_rec && !usb_stream) {
            if (tc_run == 1u && tc_mode == 0u) {
                /* v6.25: Never latch transient carrier-hop fps/DF while RAW/OG/MR carrier is migrating! */
                if (!carrier_busy) {
                    g_ltc.sq_tracked_fps_base     = (uint8_t)base_fps;
                    g_ltc.sq_tracked_df           = cur_df;
                    g_ltc.sq_tracked_rate_num     = rate_num;
                    g_ltc.sq_tracked_rate_den     = rate_den;
                    g_ltc.sq_tracked_valid        = 1u;
                    g_ltc.sq_enter_grace_start_us = 0u;
                    g_ltc.sq_pause_mono_us        = 0u;
                    g_ltc.sq_pause_from_hook      = 0u;
                    __atomic_store_n(&g_ltc.sq_tc_state, LTC_SQ_TC_TRACKING, __ATOMIC_RELEASE);
                }
            } else if (sq_st == LTC_SQ_TC_TRACKING && g_ltc.sq_tracked_valid && now_mono != 0u) {
                /* 1.5 s entry grace against HAITA early tc_run 1->0 clamp (~130 ms stock, ~520 ms RAW-ON) */
                if (tc_run == 0u && g_ltc.sq_pause_mono_us == 0u) {
                    g_ltc.sq_pause_mono_us = now_mono;
                }
                if (g_ltc.sq_enter_grace_start_us == 0u) {
                    g_ltc.sq_enter_grace_start_us = now_mono;
                } else if (now_mono >= g_ltc.sq_enter_grace_start_us &&
                           (now_mono - g_ltc.sq_enter_grace_start_us) >= LTC_SQ_TC_ENTER_GRACE_US) {
                    g_ltc.sq_tracked_valid        = 0u;
                    g_ltc.sq_enter_grace_start_us = 0u;
                    g_ltc.sq_pause_mono_us        = 0u;
                    g_ltc.sq_pause_from_hook      = 0u;
                    __atomic_store_n(&g_ltc.sq_tc_state, LTC_SQ_TC_IDLE, __ATOMIC_RELEASE);
                }
            } else {
                g_ltc.sq_tracked_valid        = 0u;
                g_ltc.sq_enter_grace_start_us = 0u;
                g_ltc.sq_pause_mono_us        = 0u;
                g_ltc.sq_pause_from_hook      = 0u;
                __atomic_store_n(&g_ltc.sq_tc_state, LTC_SQ_TC_IDLE, __ATOMIC_RELEASE);
            }
        } else if (is_sq && sq_st == LTC_SQ_TC_TRACKING && g_ltc.sq_tracked_valid) {
            int grace_expired = (g_ltc.sq_enter_grace_start_us != 0u && now_mono != 0u &&
                                 now_mono >= g_ltc.sq_enter_grace_start_us &&
                                 (now_mono - g_ltc.sq_enter_grace_start_us) >= LTC_SQ_TC_ENTER_GRACE_US) ? 1 : 0;
            if (any_rec || usb_stream || grace_expired) {
                g_ltc.sq_tracked_valid        = 0u;
                g_ltc.sq_enter_grace_start_us = 0u;
                g_ltc.sq_pause_mono_us        = 0u;
                g_ltc.sq_pause_from_hook      = 0u;
                __atomic_store_n(&g_ltc.sq_tc_state, LTC_SQ_TC_IDLE, __ATOMIC_RELEASE);
            } else {
                /* Movie (Free Run + Preset) -> True S&Q: latch T_pause & Movie rate, spawn 1-shot CP GET_TC! */
                uint64_t pause_us = now_mono;
                if (g_ltc.sq_pause_mono_us != 0u && now_mono >= g_ltc.sq_pause_mono_us &&
                    (now_mono - g_ltc.sq_pause_mono_us) < LTC_SQ_TC_PAUSE_MAX_AGE_US) {
                    pause_us = g_ltc.sq_pause_mono_us;
                }
                ltc_memzero(&g_ltc.sq_anchor_tc, sizeof(g_ltc.sq_anchor_tc));
                g_ltc.sq_anchor_tc.fps_base       = g_ltc.sq_tracked_fps_base;
                g_ltc.sq_anchor_tc.df             = g_ltc.sq_tracked_df;
                g_ltc.sq_anchor_rate_num          = g_ltc.sq_tracked_rate_num;
                g_ltc.sq_anchor_rate_den          = g_ltc.sq_tracked_rate_den;
                g_ltc.sq_fetch_pause_mono_us      = pause_us;
                g_ltc.sq_anchor_mono_us           = pause_us;
                g_ltc.sq_anchor_accum_suspend_us  = 0u;
                g_ltc.sq_settle_start_mono_us     = 0u;
                g_ltc.sq_cancel_mismatch_start_us = 0u;
                g_ltc.sq_carrier_wait_start_us    = 0u;
                g_ltc.sq_rate_mismatch_start_us   = 0u;
                g_ltc.sq_had_carrier_wait         = 0u;
                g_ltc.sq_suspend_udate_valid      = 0u;
                __atomic_store_n(&g_ltc.sq_suspend_pending_wake, 0u, __ATOMIC_RELEASE);
                g_ltc.sq_suspend_wake_retries     = 0u;
                __atomic_store_n(&g_ltc.sq_tc_manual_cancel, 0u, __ATOMIC_RELEASE);
                __atomic_store_n(&g_ltc.sq_tc_abort_req, 0u, __ATOMIC_RELEASE);
                spawn_op = LTC_SQ_OP_FETCH_ANCHOR;
            }
        } else if (!is_movie && !is_sq && sq_st == LTC_SQ_TC_TRACKING && g_ltc.sq_tracked_valid && now_mono != 0u) {
            /* 1.5 s entry grace across transient dial switch (!is_movie && !is_sq) */
            if (g_ltc.sq_enter_grace_start_us == 0u) {
                g_ltc.sq_enter_grace_start_us = now_mono;
            } else if (now_mono >= g_ltc.sq_enter_grace_start_us &&
                       (now_mono - g_ltc.sq_enter_grace_start_us) >= LTC_SQ_TC_ENTER_GRACE_US) {
                g_ltc.sq_tracked_valid        = 0u;
                g_ltc.sq_enter_grace_start_us = 0u;
                g_ltc.sq_pause_mono_us        = 0u;
                g_ltc.sq_pause_from_hook      = 0u;
                __atomic_store_n(&g_ltc.sq_tc_state, LTC_SQ_TC_IDLE, __ATOMIC_RELEASE);
            }
        } else {
            g_ltc.sq_tracked_valid        = 0u;
            g_ltc.sq_enter_grace_start_us = 0u;
            g_ltc.sq_pause_mono_us        = 0u;
            g_ltc.sq_pause_from_hook      = 0u;
            __atomic_store_n(&g_ltc.sq_tc_state, LTC_SQ_TC_IDLE, __ATOMIC_RELEASE);
        }
    } else if (sq_st == LTC_SQ_TC_ARMED) {
        if (is_movie) {
            if (any_rec || usb_stream) {
                ltc_sq_tc_cancel_locked(1);
            } else {
                int init_rate_mismatch = (g_ltc.sq_anchor_tc.fps_base != (uint8_t)base_fps ||
                                          g_ltc.sq_anchor_tc.df != cur_df ||
                                          (g_ltc.sq_anchor_tc.df == 1u && df_prm == 2u)) ? 1 : 0;
                g_ltc.sq_settle_start_mono_us     = now_mono;
                g_ltc.sq_cancel_mismatch_start_us = (!carrier_busy && (tc_run != 1u || tc_mode != 0u)) ? now_mono : 0u;
                g_ltc.sq_carrier_wait_start_us    = carrier_busy ? now_mono : 0u;
                g_ltc.sq_rate_mismatch_start_us   = (!carrier_busy && tc_run == 1u && tc_mode == 0u && init_rate_mismatch)
                                                        ? now_mono : 0u;
                g_ltc.sq_had_carrier_wait         = (carrier_busy || init_rate_mismatch) ? 1u : 0u;
                __atomic_store_n(&g_ltc.sq_tc_state, LTC_SQ_TC_SETTLING, __ATOMIC_RELEASE);
            }
        }
        /* Stay ARMED in S&Q (even during S&Q REC clips!) AND across S&Q -> Photo -> Movie! */
    } else if (sq_st == LTC_SQ_TC_SETTLING) {
        if (is_sq || (!is_movie && sys_mode != 3u) || (!is_movie && !is_sq)) {
            /* User bounced back to S&Q / Photo / Playback during settle: keep armed! */
            g_ltc.sq_cancel_mismatch_start_us = 0u;
            g_ltc.sq_carrier_wait_start_us    = 0u;
            g_ltc.sq_rate_mismatch_start_us   = 0u;
            g_ltc.sq_had_carrier_wait         = 0u;
            __atomic_store_n(&g_ltc.sq_tc_state, LTC_SQ_TC_ARMED, __ATOMIC_RELEASE);
        } else if (any_rec || usb_stream) {
            ltc_sq_tc_cancel_locked(1);
        } else if (__atomic_load_n(&g_ltc.sq_suspend_pending_wake, __ATOMIC_RELAXED) != 0u) {
            /* Wait for deferred wake udate delta before firing */
        } else {
            /* v6.25/v6.26: Hold SETTLING while RAW/OG/MR/k32 carrier-hop migrates MOV_FMT/FPS/DF PRMs
             * (up to 4.0 s fail-safe cap), then wait 650 ms post-carrier settle (HIGH-1: covers
             * 364-474 ms CP 03/01 + 03/12 + 03/18 completion after cdng_carrier_sync_pending clears)! */
            int hold_carrier = 0;
            if (carrier_busy) {
                g_ltc.sq_had_carrier_wait = 1u;
                if (g_ltc.sq_carrier_wait_start_us == 0u) {
                    g_ltc.sq_carrier_wait_start_us = now_mono;
                }
                if (now_mono == 0u || now_mono < g_ltc.sq_carrier_wait_start_us ||
                    (now_mono - g_ltc.sq_carrier_wait_start_us) < LTC_SQ_TC_CARRIER_MAX_WAIT_US) {
                    g_ltc.sq_settle_start_mono_us     = now_mono;
                    g_ltc.sq_cancel_mismatch_start_us = 0u;
                    g_ltc.sq_rate_mismatch_start_us   = 0u;
                    hold_carrier = 1;
                }
            } else {
                if (g_ltc.sq_carrier_wait_start_us != 0u) {
                    /* Carrier just transitioned 1->0: start a clean 650 ms post-carrier settle window! */
                    g_ltc.sq_carrier_wait_start_us = 0u;
                    g_ltc.sq_settle_start_mono_us  = now_mono;
                }
            }

            if (!hold_carrier) {
                if (tc_run != 1u || tc_mode != 0u) {
                    g_ltc.sq_rate_mismatch_start_us = 0u;
                    if (g_ltc.sq_cancel_mismatch_start_us == 0u) {
                        g_ltc.sq_cancel_mismatch_start_us = now_mono;
                    } else if (now_mono >= g_ltc.sq_cancel_mismatch_start_us &&
                               (now_mono - g_ltc.sq_cancel_mismatch_start_us) >= LTC_SQ_TC_CANCEL_GRACE_US) {
                        ltc_sq_tc_cancel_locked(1);
                    }
                } else {
                    g_ltc.sq_cancel_mismatch_start_us = 0u;
                    int rate_mismatch = (g_ltc.sq_anchor_tc.fps_base != (uint8_t)base_fps ||
                                         g_ltc.sq_anchor_tc.df != cur_df ||
                                         (g_ltc.sq_anchor_tc.df == 1u && df_prm == 2u)) ? 1 : 0;
                    if (rate_mismatch) {
                        /* Grace period (2.5 s) for multi-step Sony MOV_FMT/FPS/DF PRM restore on S&Q -> Movie;
                         * mark sq_had_carrier_wait=1 so full 650 ms settle runs AFTER rate converges! */
                        g_ltc.sq_had_carrier_wait     = 1u;
                        g_ltc.sq_settle_start_mono_us = now_mono;
                        if (g_ltc.sq_rate_mismatch_start_us == 0u) {
                            g_ltc.sq_rate_mismatch_start_us = now_mono;
                        } else if (now_mono >= g_ltc.sq_rate_mismatch_start_us &&
                                   (now_mono - g_ltc.sq_rate_mismatch_start_us) >= LTC_SQ_TC_RATE_GRACE_US) {
                            /* Genuine persistent NTSC/PAL/24p/DF family change -> safe cancel */
                            ltc_sq_tc_cancel_locked(1);
                        }
                    } else {
                        g_ltc.sq_rate_mismatch_start_us = 0u;
                        uint64_t need_settle = g_ltc.sq_had_carrier_wait ? LTC_SQ_TC_POST_CARRIER_SETTLE_US
                                                                         : LTC_SQ_TC_SETTLE_US;
                        if (now_mono != 0u && g_ltc.sq_settle_start_mono_us != 0u &&
                            now_mono >= g_ltc.sq_settle_start_mono_us &&
                            (now_mono - g_ltc.sq_settle_start_mono_us) >= need_settle) {
                            spawn_op = LTC_SQ_OP_SEND_CATCHUP;
                        }
                    }
                }
            }
        }
    }

    ltc_sq_tc_lock_release();

    if (spawn_op != LTC_SQ_OP_NONE) {
        (void)ltc_sq_tc_start_worker_async(spawn_op);
    }
}

/* Wired into lenswb_tick_poll:
 *   - 0.00% idle cost in Photo/Playback/Idle-S&Q: returns immediately on cheap atomic loads.
 *   - Tracks Normal Movie Free-Run eligibility & drives v6.85 S&Q TC catch-up FSM (0 idle IPC/threads).
 *   - Promptly reaps finished LTC & catch-up worker pthreads even if user exited Menu early.
 *   - Aborts active sync if camera leaves Movie/S&Q standby or hits conflict.
 *   - Clears/expires stale pending_caution if camera leaves Movie/S&Q or leaves Menu! */
__attribute__((visibility("default")))
void ltc_tick_poll(void) {
    uint32_t st      = __atomic_load_n(&g_ltc.state, __ATOMIC_ACQUIRE);
    uint32_t wval    = __atomic_load_n(&g_ltc.worker_tid_valid, __ATOMIC_ACQUIRE);
    uint32_t sq_wval = __atomic_load_n(&g_ltc.sq_tc_worker_tid_valid, __ATOMIC_ACQUIRE);
    uint32_t pend    = __atomic_load_n(&g_ltc.pending_caution, __ATOMIC_ACQUIRE);

    if (wval != 0u || sq_wval != 0u) {
        ltc_reap_worker_nonblocking();
    }

    if (st == LTC_STATE_SYNCING) {
        if (__atomic_load_n(&g_ltc.suspended, __ATOMIC_ACQUIRE) != 0u ||
            ltc_check_conflict_guard() != LTC_ERR_NONE) {
            __atomic_store_n(&g_ltc.abort_req, 1u, __ATOMIC_RELEASE);
        }
    }

    if (pend != LTC_CAUT_NONE) {
        int expire = 0;
        if (__atomic_load_n(&g_ltc.suspended, __ATOMIC_ACQUIRE) != 0u ||
            !ltc_is_movie_or_sq_live_mode()) {
            expire = 1;
        } else {
            uint64_t now_us = ltc_monotonic_us();
            uint64_t set_us = __atomic_load_n(&g_ltc.pending_caution_us, __ATOMIC_ACQUIRE);
            uint64_t scr_us = __atomic_load_n(&g_ltc.last_scr1003_tick_us, __ATOMIC_ACQUIRE);
            if (now_us != 0u) {
                if (set_us != 0u && now_us >= set_us &&
                    (now_us - set_us) >= LTC_PENDING_CAUT_TTL_US) {
                    expire = 1;
                } else if (scr_us != 0u && now_us >= scr_us &&
                           (now_us - scr_us) >= LTC_MENU_STALE_US) {
                    expire = 1;
                }
            }
        }
        if (expire) {
            __atomic_store_n(&g_ltc.pending_caution, LTC_CAUT_NONE, __ATOMIC_RELEASE);
        }
    }

    /* v6.84 Item 3: Automatic Free-Run TC Catch-Up FSM */
    ltc_sq_tc_tick_fsm();
}

__attribute__((visibility("default")))
int ltc_is_syncing(void) {
    return (__atomic_load_n(&g_ltc.state, __ATOMIC_ACQUIRE) == LTC_STATE_SYNCING) ? 1 : 0;
}

/* =========================================================================
 * 10. MenuDB MID 170 (pub 0x0a9) Callbacks, Value Text, Help Text & Repaint
 * ========================================================================= */
#ifdef STAGE1C_SHARED_UTIL
#define ltc_set_menu_var0_text s1c_set_menu_var0_text
#define ltc_clear_menu_vars    s1c_clear_menu_vars
#else
static void ltc_set_menu_var0_text(void *out_var_container, const char *utf8_str) {
    if (!out_var_container) return;
    uint8_t *vc = (uint8_t *)out_var_container;
    *(uint32_t *)(vc + 0x2e4u) = 1u;
    *(uint32_t *)(vc + 0x00u)  = 1u;
    *(uint8_t  *)(vc + 0x90u)  = 1u;
    char *dst = (char *)(vc + 0x04u);
    for (uint32_t i = 0u; i < 0x81u; i++) dst[i] = '\0';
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

static void ltc_clear_menu_vars(void *out_var_container) {
    if (!out_var_container) return;
    *(uint32_t *)((uint8_t *)out_var_container + 0x2e4u) = 0u;
}

static int ltc_trigger_inhibit_caution(uint32_t kind) {
    void *mgr = native_caution_mgr_ptr;
    if (!mgr || kind < LTC_CAUT_OK || kind > LTC_CAUT_USBSTR) {
        return 0;
    }
    uint16_t cid = (uint16_t)LTC_INHIBIT_CAUTION_ID;
    /* Clear ALL upstream + downstream shared 0x0395 owners from head of chain
     * (cdng -> me_dbl -> lenswb -> blbt -> usb -> ltc -> main -> stock) BEFORE setting
     * our caution_kind so no stale upstream owner can hijack async completion popups! */
    ltc_head_inhibit_caution_clear(mgr, (uint32_t)cid);
    __atomic_store_n(&g_ltc.caution_kind, kind, __ATOMIC_RELEASE);
    native_inhibit_caution_set(mgr, &cid);
    return 1;
}
#endif

__attribute__((visibility("default")))
uint32_t ltc_menu_get(void) {
    return (__atomic_load_n(&g_ltc.state, __ATOMIC_ACQUIRE) == LTC_STATE_SYNCED) ? 1u : 0u;
}

__attribute__((visibility("default")))
void ltc_menu_set(uint32_t raw) {
    (void)raw; /* Direct 1-click action handled via leaf+0x20 == 0x4cf -> ltc_menu_caution_hook */
}

__attribute__((visibility("default")))
int ltc_menu_disabled(void) {
    if (__atomic_load_n(&g_ltc.suspended, __ATOMIC_ACQUIRE) != 0u) {
        return 1;
    }
    return (ltc_check_conflict_guard() != LTC_ERR_NONE) ? 1 : 0;
}

__attribute__((visibility("default")))
uint32_t ltc_is_item_disabled_direct_hook(void *menu_db, uint32_t pub_id) {
    if (pub_id == LTC_MENU_PUB_ID) {
        return (uint32_t)ltc_menu_disabled();
    }
    return prev_ltc_is_item_disabled_direct(menu_db, pub_id);
}

__attribute__((visibility("default")))
uint32_t ltc_menu_value_text(void *menu_db, uint32_t pub_id, void *out_var_container) {
    if (pub_id == LTC_MENU_PUB_ID) {
        uint32_t st = __atomic_load_n(&g_ltc.state, __ATOMIC_ACQUIRE);
        if (st == LTC_STATE_SYNCING) {
            ltc_clear_menu_vars(out_var_container);
            return LTC_SID_VAL_SYNCING;
        }
        if (st == LTC_STATE_SYNCED) {
            char local_txt[24];
            ltc_lock_acquire();
            ltc_memcpy(local_txt, g_ltc.last_val_text, sizeof(local_txt));
            ltc_lock_release();
            if (local_txt[0] != '\0') {
                ltc_set_menu_var0_text(out_var_container, local_txt);
                return LTC_SID_FMT_VAR1; /* "${v1}" -> "25p 01:23:45:12" / "30DF 01:23:45;12" */
            }
        }
        if (st == LTC_STATE_FAILED) {
            ltc_clear_menu_vars(out_var_container);
            return LTC_SID_VAL_NO_LTC;
        }
        ltc_clear_menu_vars(out_var_container);
        return LTC_SID_VAL_READY;
    }
    return prev_ltc_get_menu_value_text(menu_db, pub_id, out_var_container);
}

__attribute__((visibility("default")))
uint32_t ltc_menu_help_sid(void *menu_db, uint32_t pub_id) {
    if (pub_id == LTC_MENU_PUB_ID) {
        uint32_t guard_err = ltc_check_conflict_guard();
        if (guard_err == LTC_ERR_REC)        return LTC_SID_CAUT_REC;
        if (guard_err == LTC_ERR_USB_STREAM) return LTC_SID_CAUT_USBSTR;
        if (guard_err == LTC_ERR_MODE)       return LTC_SID_CAUT_MODE;

        uint32_t st = __atomic_load_n(&g_ltc.state, __ATOMIC_ACQUIRE);
        if (st == LTC_STATE_SYNCED) {
            const volatile uint32_t *run_p = ltc_prm_tc_run_ptr();
            if (run_p && *run_p == 0u) {
                return LTC_SID_HELP_FREERUN; /* Guide user if TC Run is still Rec Run */
            }
            return LTC_SID_CAUT_OK;
        }
        if (st == LTC_STATE_FAILED) {
            uint32_t le = __atomic_load_n(&g_ltc.last_err, __ATOMIC_ACQUIRE);
            if (le == LTC_ERR_LEVEL) return LTC_SID_CAUT_LEVEL;
            return LTC_SID_CAUT_NO_LTC;
        }
        return LTC_SID_HELP_READY;
    }
    return prev_ltc_get_menu_help_text(menu_db, pub_id);
}

/* Called from ltc_leaf_disabled_caution_hook (chained at 0x01c0ec78).
 * Because LEAF 0x05979f50 has +0x20 next_screen == 0x4cf, pressing OK/RIGHT in scr7001_1003
 * routes straight here WITHOUT opening a dummy On/Off submenu:
 *   - Blocked -> triggers Sony 0x0395 caution with exact reason and returns 1.
 *   - Ready   -> spawns short-lived ltc_sync_worker_entry(), sets SYNCING, returns 1 silently.
 *   - Syncing -> ignores double-click silently and returns 1. */
__attribute__((visibility("default")))
int ltc_menu_caution_hook(const void *leaf) {
    if (!leaf) {
        __atomic_store_n(&g_ltc.caution_kind, LTC_CAUT_NONE, __ATOMIC_RELEASE);
        return 0;
    }
    if (leaf != (const void *)&ltc_menu_00aa_leaf_va) {
        __atomic_store_n(&g_ltc.caution_kind, LTC_CAUT_NONE, __ATOMIC_RELEASE);
        return 0;
    }

    if (__atomic_load_n(&g_ltc.suspended, __ATOMIC_ACQUIRE) != 0u) {
        return 1;
    }

    uint32_t guard_err = ltc_check_conflict_guard();
    if (guard_err != LTC_ERR_NONE) {
        uint32_t kind = ltc_err_to_caution(guard_err);
        if (kind >= LTC_CAUT_OK && kind <= LTC_CAUT_USBSTR) {
#ifdef STAGE1C_SHARED_UTIL
            (void)s1c_trigger_inhibit_caution(&g_ltc.caution_kind, kind);
#else
            (void)ltc_trigger_inhibit_caution(kind);
#endif
        }
        return 1;
    }

    if (__atomic_load_n(&g_ltc.state, __ATOMIC_ACQUIRE) == LTC_STATE_SYNCING) {
        return 1; /* Double-click ignored silently */
    }

    (void)ltc_start_worker_async();
    return 1; /* Handled silently without opening submenu */
}

__attribute__((visibility("default")))
void ltc_inhibit_caution_get_data_hook(void *mgr, void *arg1, void *out_buf) {
    prev_ltc_inhibit_caution_get_data(mgr, arg1, out_buf);
    uint32_t kind = __atomic_load_n(&g_ltc.caution_kind, __ATOMIC_ACQUIRE);
    if (kind < LTC_CAUT_OK || kind > LTC_CAUT_USBSTR || !mgr || !out_buf) {
        return;
    }
    uint16_t cur = *(const uint16_t *)((const uint8_t *)mgr + 0x18u);
    if (cur == (uint16_t)LTC_INHIBIT_CAUTION_ID) {
        *(const uint32_t **)out_buf = ltc_caution_sids[kind - 1u];
    } else {
        __atomic_store_n(&g_ltc.caution_kind, LTC_CAUT_NONE, __ATOMIC_RELEASE);
    }
}

__attribute__((visibility("default")))
void ltc_inhibit_caution_clear_hook(void *mgr, uint32_t id) {
    if ((uint16_t)id == (uint16_t)LTC_INHIBIT_CAUTION_ID) {
        __atomic_store_n(&g_ltc.caution_kind, LTC_CAUT_NONE, __ATOMIC_RELEASE);
    }
    prev_ltc_inhibit_caution_clear(mgr, id);
}

#ifdef STAGE1C_SHARED_UTIL
#define ltc_scr1003_force_repaint_inplace s1c_scr1003_force_repaint_inplace
#else
/* Native scr7001_1003 in-place force-repaint matching appFw.so 0x02218d68..0x02218db4:
 * increments PRM 0x1b83 (and its +0x08 shadow if non-NULL) and calls 0x0256d4ec(0x1b83)
 * under recursive lock 0x02ee71e8/0x02ee6ec4. ZERO (tab, group, item) cursor mutation! */
static void ltc_scr1003_force_repaint_inplace(void) {
    uint64_t guard = 0u;
    ltc_stock_prm_lock(&guard);
    volatile uint32_t *val_ptr = ltc_prm_scr1003_refresh_ptr();
    void *meta_ptr = ltc_prm_scr1003_refresh_meta();
    if (val_ptr) {
        uint32_t next = *val_ptr + 1u;
        *val_ptr = next;
        if (meta_ptr) {
            volatile uint32_t *sh = *(volatile uint32_t * const *)((const uint8_t *)meta_ptr + 8u);
            if (sh) {
                *sh = next;
            }
        }
        ltc_stock_prm_notify(LTC_PRM_ID_SCR1003_REFRESH);
    }
    ltc_stock_prm_unlock(&guard);
}
#endif

/* Chained in scr7001_1003 vt+0x10 (0x059a50c0) on UI thread:
 *   - Updates scr1003 heartbeat & reaps completed worker handle non-blockingly.
 *   - On ui_rev change: refreshes pub 0x0a9 + Group 0x0a sibling TC rows (TC Format 0x167,
 *     TC Run 0x168, TC Make 0x169) + native PRM 0x1b83 in-place force-repaint so BOTH
 *     "检测中..." -> "25p 01:23:45:12" AND the Preset/Free Run/DF rows above update
 *     immediately with ZERO menu page jump!
 *   - On pending_caution != 0: pops Sony 0x0395 completion/error dialog ONLY while in Movie/S&Q! */
__attribute__((visibility("default")))
int ltc_scr1003_vt10_hook(void *ctrl, void *ev_ctx, uint32_t ev_id) {
    int ret = prev_ltc_scr1003_vt10(ctrl, ev_ctx, ev_id);
    if (ctrl && ev_id == LTC_EV_UI_TICK &&
        *(const uint32_t *)((const uint8_t *)ctrl + 0x178u) == LTC_SCR_1003_ID) {
        uint64_t now_ui = ltc_monotonic_us();
        if (now_ui != 0u) {
            __atomic_store_n(&g_ltc.last_scr1003_tick_us, now_ui, __ATOMIC_RELEASE);
        }
        ltc_reap_worker_nonblocking();

        uint32_t rev = __atomic_load_n(&g_ltc.ui_rev, __ATOMIC_ACQUIRE);
        if (rev != g_ltc.ui_seen_rev_1003) {
            g_ltc.ui_seen_rev_1003 = rev;
            lwb_native_menu_state_refresh_item(ctrl, LTC_MENU_PUB_ID);
            lwb_native_menu_state_refresh_item(ctrl, LTC_MENU_PUB_TC_FORMAT);
            lwb_native_menu_state_refresh_item(ctrl, LTC_MENU_PUB_TC_RUN);
            lwb_native_menu_state_refresh_item(ctrl, LTC_MENU_PUB_TC_MAKE);
            ltc_scr1003_force_repaint_inplace();
        }

        uint32_t pend = __atomic_exchange_n(&g_ltc.pending_caution, LTC_CAUT_NONE, __ATOMIC_ACQ_REL);
        if (pend >= LTC_CAUT_OK && pend <= LTC_CAUT_USBSTR) {
            if (ltc_is_movie_or_sq_live_mode()) {
#ifdef STAGE1C_SHARED_UTIL
                (void)s1c_trigger_inhibit_caution(&g_ltc.caution_kind, pend);
#else
                (void)ltc_trigger_inhibit_caution(pend);
#endif
            }
        }
    }
    return ret;
}

/* =========================================================================
 * 11. Diagnostic Getters (Offline Unicorn & Runtime Inspection)
 * ========================================================================= */
__attribute__((visibility("default")))
uint32_t ltc_diag_get_state(void) {
    return __atomic_load_n(&g_ltc.state, __ATOMIC_ACQUIRE);
}

__attribute__((visibility("default")))
uint32_t ltc_diag_get_last_err(void) {
    return __atomic_load_n(&g_ltc.last_err, __ATOMIC_ACQUIRE);
}

__attribute__((visibility("default")))
uint32_t ltc_diag_get_ui_rev(void) {
    return __atomic_load_n(&g_ltc.ui_rev, __ATOMIC_ACQUIRE);
}

__attribute__((visibility("default")))
uint32_t ltc_diag_get_pending_caution(void) {
    return __atomic_load_n(&g_ltc.pending_caution, __ATOMIC_ACQUIRE);
}

__attribute__((visibility("default")))
uint32_t ltc_diag_get_suspended(void) {
    return __atomic_load_n(&g_ltc.suspended, __ATOMIC_ACQUIRE);
}

__attribute__((visibility("default")))
uint32_t ltc_diag_get_last_tc_packed(void) {
    ltc_lock_acquire();
    uint32_t packed = ((uint32_t)g_ltc.last_tc.hh << 24u) |
                      ((uint32_t)g_ltc.last_tc.mm << 16u) |
                      ((uint32_t)g_ltc.last_tc.ss << 8u)  |
                      ((uint32_t)g_ltc.last_tc.ff);
    ltc_lock_release();
    return packed;
}

__attribute__((visibility("default")))
uint32_t ltc_diag_get_last_tc_meta(void) {
    ltc_lock_acquire();
    uint32_t meta = ((uint32_t)g_ltc.last_tc.valid << 24u)   |
                    ((uint32_t)g_ltc.last_tc.channel << 16u) |
                    ((uint32_t)g_ltc.last_tc.df << 8u)       |
                    ((uint32_t)g_ltc.last_tc.fps_base);
    ltc_lock_release();
    return meta;
}

__attribute__((visibility("default")))
uint32_t ltc_diag_get_sync_count(void) {
    return __atomic_load_n(&g_ltc.sync_count, __ATOMIC_ACQUIRE);
}

__attribute__((visibility("default")))
uint32_t ltc_diag_get_pkt_count(void) {
    return __atomic_load_n(&g_ltc.pkt_count, __ATOMIC_ACQUIRE);
}

__attribute__((visibility("default")))
uint32_t ltc_diag_get_dmm_free_count(void) {
    return __atomic_load_n(&g_ltc.dmm_free_count, __ATOMIC_ACQUIRE);
}

__attribute__((visibility("default")))
uint32_t ltc_diag_get_discont_count(void) {
    return __atomic_load_n(&g_ltc.discont_count, __ATOMIC_ACQUIRE);
}

__attribute__((visibility("default")))
void ltc_diag_get_last_value_text(char out_buf[24]) {
    if (!out_buf) return;
    ltc_lock_acquire();
    ltc_memcpy(out_buf, g_ltc.last_val_text, 24u);
    ltc_lock_release();
}

__attribute__((visibility("default")))
void ltc_diag_set_pipe_delay_us(uint32_t pipe_us, uint32_t uipc_us) {
    g_ltc.pipe_delay_override_us = pipe_us;
    g_ltc.uipc_delay_override_us = uipc_us;
    g_ltc.delay_override_valid   = 1u;
}

/* v6.84/v6.85 Item 3 S&Q Free-Run TC catch-up diagnostics */
__attribute__((visibility("default")))
uint32_t ltc_diag_get_sq_tc_state(void) {
    return __atomic_load_n(&g_ltc.sq_tc_state, __ATOMIC_ACQUIRE);
}

__attribute__((visibility("default")))
uint32_t ltc_diag_get_sq_tc_catchup_count(void) {
    return __atomic_load_n(&g_ltc.sq_tc_catchup_count, __ATOMIC_ACQUIRE);
}

__attribute__((visibility("default")))
uint32_t ltc_diag_get_sq_tc_cancel_count(void) {
    return __atomic_load_n(&g_ltc.sq_tc_cancel_count, __ATOMIC_ACQUIRE);
}

__attribute__((visibility("default")))
uint32_t ltc_diag_get_sq_tc_fetch_ok_count(void) {
    return __atomic_load_n(&g_ltc.sq_tc_fetch_ok_count, __ATOMIC_ACQUIRE);
}

__attribute__((visibility("default")))
uint32_t ltc_diag_get_sq_tc_fetch_fail_count(void) {
    return __atomic_load_n(&g_ltc.sq_tc_fetch_fail_count, __ATOMIC_ACQUIRE);
}

__attribute__((visibility("default")))
uint32_t ltc_diag_get_sq_tc_anchor_packed(void) {
    ltc_sq_tc_lock_acquire();
    uint32_t packed = ((uint32_t)g_ltc.sq_anchor_tc.hh << 24u) |
                      ((uint32_t)g_ltc.sq_anchor_tc.mm << 16u) |
                      ((uint32_t)g_ltc.sq_anchor_tc.ss << 8u)  |
                      ((uint32_t)g_ltc.sq_anchor_tc.ff);
    ltc_sq_tc_lock_release();
    return packed;
}

__attribute__((visibility("default")))
uint32_t ltc_diag_get_sq_tc_last_target_packed(void) {
    ltc_sq_tc_lock_acquire();
    uint32_t packed = ((uint32_t)g_ltc.sq_tc_last_target_tc.hh << 24u) |
                      ((uint32_t)g_ltc.sq_tc_last_target_tc.mm << 16u) |
                      ((uint32_t)g_ltc.sq_tc_last_target_tc.ss << 8u)  |
                      ((uint32_t)g_ltc.sq_tc_last_target_tc.ff);
    ltc_sq_tc_lock_release();
    return packed;
}

__attribute__((visibility("default")))
uint64_t ltc_diag_get_sq_tc_accum_suspend_us(void) {
    ltc_sq_tc_lock_acquire();
    uint64_t v = g_ltc.sq_anchor_accum_suspend_us;
    ltc_sq_tc_lock_release();
    return v;
}

__attribute__((visibility("default")))
uint64_t ltc_diag_get_sq_tc_pause_mono_us(void) {
    ltc_sq_tc_lock_acquire();
    uint64_t v = g_ltc.sq_pause_mono_us;
    ltc_sq_tc_lock_release();
    return v;
}

__attribute__((visibility("default")))
uint64_t ltc_diag_get_sq_tc_anchor_mono_us(void) {
    ltc_sq_tc_lock_acquire();
    uint64_t v = g_ltc.sq_anchor_mono_us;
    ltc_sq_tc_lock_release();
    return v;
}

__attribute__((visibility("default")))
uint32_t ltc_diag_get_sq_tc_pending_wake(void) {
    return (uint32_t)__atomic_load_n(&g_ltc.sq_suspend_pending_wake, __ATOMIC_ACQUIRE);
}

__attribute__((visibility("default")))
uint32_t ltc_sq_tc_cp_fnv1a32(const uint8_t *buf, uint32_t len) {
#ifdef STAGE1C_SHARED_UTIL
    return s1c_fnv1a32_skip12(buf, (size_t)len);
#else
    return ltc_cp_fnv1a32(buf, len);
#endif
}

/* =========================================================================
 * 12. Thin PIC AArch64 Assembly Trampolines (Zero .data / Zero Relocs)
 * ========================================================================= */
__asm__(
    /* 1. MenuDB commit bypass (chained into 0x050bbec4):
     *    Skip stock commit side effects when x20 == MID 170 leaf 0x05979f50. */
    ".section .text.ltc_menu_commit_bypass,\"ax\",%progbits\n"
    ".balign 4\n"
    ".global ltc_menu_commit_bypass\n"
    ".type ltc_menu_commit_bypass, %function\n"
    "ltc_menu_commit_bypass:\n"
    "  adrp x16, ltc_menu_00aa_leaf_va\n"
    "  add  x16, x16, :lo12:ltc_menu_00aa_leaf_va\n"
    "  cmp  x20, x16\n"
    "  b.eq 1f\n"
    "  b    prev_ltc_menu_commit_bypass\n"
    "1:\n"
    "  b    usb_menu_commit_skip_ret\n"
    ".size ltc_menu_commit_bypass, .-ltc_menu_commit_bypass\n"

    /* 2. Leaf 1-click / disabled caution hook (chained into 0x01c0ec78):
     *    x1 = clicked leaf pointer; if ltc_menu_caution_hook(x1) != 0, branch
     *    to stock epilogue 0x01c0ec2c; else chain to prev_ltc_leaf_disabled_caution. */
    ".section .text.ltc_leaf_disabled_caution_hook,\"ax\",%progbits\n"
    ".balign 4\n"
    ".global ltc_leaf_disabled_caution_hook\n"
    ".type ltc_leaf_disabled_caution_hook, %function\n"
    "ltc_leaf_disabled_caution_hook:\n"
    "  stp  x1, x30, [sp, #-16]!\n"
    "  mov  x0, x1\n"
    "  bl   ltc_menu_caution_hook\n"
    "  ldp  x1, x30, [sp], #16\n"
    "  cbnz w0, 1f\n"
    "  b    prev_ltc_leaf_disabled_caution\n"
    "1:\n"
    "  b    stock_leaf_caution_epilogue\n"
    ".size ltc_leaf_disabled_caution_hook, .-ltc_leaf_disabled_caution_hook\n"
);

#if defined(__clang__) && defined(__aarch64__)
#pragma clang attribute pop
#endif
