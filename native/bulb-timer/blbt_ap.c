/*
 * blbt_ap.c — Freestanding AArch64 AP Manager for Mechanical / EFCS Bulb Timer
 * ("BULB定时器设置", 2..900 s) on Sony ILCE-7M4 (6.02, Stage 1C PH[28] RX / PH[29] RW).
 *
 * Strict constraints:
 *   - Compiled via build_stage1c.py COMPILE_FLAGS (-target aarch64-freestanding-none
 *     -mno-outline-atomics -mstrict-align -fpie -Os -ffreestanding -fno-builtin
 *     -fno-stack-protector); 0 .data, 0 relocs, 0 ARMv8.1 LSE atomics, 0 libc, 0 new threads.
 *   - Verified A7M4 PRM getters, recursive PRM lock/notify & value polarities (appFw.so):
 *       * Stock PRM lock / unlock      : 0x02ee71e8 / 0x02ee6ec4 (recursive mutex; x0 unused)
 *       * Stock PRM change notify      : 0x0256d4ec(prm_id) (invoked under 0x02ee71e8)
 *       * PRM 0x065e Bulb Timer On/Off : 0x028f6eb0 (0x07fee298), 0 = ON, 1 = OFF
 *       * PRM 0x23d7 Bulb Timer Sec    : 0x0291fa0c (0x08074c58), u32 2..900
 *       * PRM 0x0604 Silent Mode       : 0x028f60a0 (0x07fed5d0), 0 = ON (block), 1 = OFF
 *       * PRM 0x060a Shutter Type      : 0x028f6190 (0x07fed690), 0 = Mech, 1 = Elec (block), 2 = Auto
 *       * PRM 0x05e3 Drive Mode        : 0x028f5b78 (0x07fed138), me_dbl_is_cont_burst_mode()
 *
 * Lock hierarchy (strictly acyclic — NEVER nest sleeping locks inside spinlocks):
 *   - io_lock  (try-lock) -> g_blbt.lock (leaf spinlock; NEVER held across VFS syscalls)
 *   - ipc_lock (try-lock) -> g_blbt.lock OR stock PRM lock 0x02ee71e8 (never nested together)
 *   - stock PRM lock 0x02ee71e8 -> 0x0256d4ec(0x065e) (exact stock 0x025d403c..b8 discipline)
 */
#include "blbt_ap.h"
#include <stddef.h>
#include <stdint.h>

/* =========================================================================
 * 1. External Bindings (resolved PC-relatively via build_stage1c.py; 0 GOT)
 * ========================================================================= */
#pragma GCC visibility push(hidden)

/* Native OSAL PLTs */
extern int  ap_plt_osal_alloc(uint32_t qid, void **out, uint32_t size, uint32_t flags); /* 0x01718130 */
extern int  ap_plt_osal_send(uint32_t qid, void *msg);                                  /* 0x017169c0 */
extern int  ap_plt_osal_free(uint32_t qid, void *msg);                                  /* 0x01718450 */
extern void ap_plt_osal_set_src(void *msg, uint32_t src);                               /* 0x017153f0 */

/* Verified Sony A7M4 PRM lock/notify, scalar & metadata getters */
extern void                    blbt_stock_prm_lock(void);          /* 0x02ee71e8: recursive PRM lock */
extern void                    blbt_stock_prm_unlock(void);        /* 0x02ee6ec4: recursive PRM unlock */
extern void                    blbt_stock_prm_notify(uint32_t id); /* 0x0256d4ec: LiveView OSD & dirty-map notify */
extern volatile uint32_t       *blbt_stock_prm_065e_ptr(void);     /* 0x028f6eb0: PRM 0x065e (0=ON, 1=OFF) */
extern void                    *blbt_stock_prm_065e_meta(void);    /* 0x028f6ec4: +0x08 shadow ptr */
extern volatile uint32_t       *blbt_stock_prm_23d7_ptr(void);     /* 0x0291fa0c: PRM 0x23d7 (2..900 s) */
extern void                    *blbt_stock_prm_23d7_meta(void);    /* 0x0291fa20: +0x08 shadow ptr */
extern const volatile uint32_t *blbt_stock_silent_mode_get(void);  /* 0x028f60a0: PRM 0x0604 (0=ON, 1=OFF) */
extern const volatile uint32_t *blbt_stock_shutter_type_get(void); /* 0x028f6190: PRM 0x060a (0=Mech,1=Elec,2=Auto) */

/* Native Caution / MenuDB anchors & Stage 1C chains */
extern void     native_inhibit_caution_set(void *mgr, const uint16_t *cid);              /* 0x019225e4 */
extern void    *native_caution_mgr_ptr;                                                  /* 0x075aabb8 */
extern uint8_t  blbt_menu_01bd_leaf_va;                                                  /* 0x059069f0 */
extern int      blbt_stock_01bd_disabled(void);                                          /* 0x01c6a814 */
extern uint32_t prev_blbt_is_item_disabled_direct(void *menu_db, uint32_t pub_id);       /* 0x01c0e334 */
extern void     prev_blbt_inhibit_caution_get_data(void *mgr, void *arg1, void *out_buf);/* -> usb */
extern void     prev_blbt_inhibit_caution_clear(void *mgr, uint32_t id);                 /* -> usb */
extern void     prev_blbt_power_off_run(void *self);                                     /* 0x034b84b0 */
extern void     prev_blbt_power_on_run(void *self);                                      /* 0x034ba5c0 */
extern void     prev_blbt_power_off_cancel_run(void *self);                              /* 0x034ba328 */

/* Cross-module Stage 1C helpers (direct PC-relative calls inside PH[28]) */
extern int      me_dbl_is_cont_burst_mode(void);
extern uint32_t me_dbl_menu_01f3_get(void);
extern uint32_t me_dbl_ap_get_mode(void);

#pragma GCC visibility pop

/* =========================================================================
 * 2. Direct Linux AArch64 Syscalls & Caution Table (Zero Pointers -> 0 Relocs)
 * ========================================================================= */
#define BLBT_NR_UNLINKAT        35L
#define BLBT_NR_RENAMEAT        38L
#define BLBT_NR_OPENAT          56L
#define BLBT_NR_CLOSE           57L
#define BLBT_NR_READ            63L
#define BLBT_NR_WRITE           64L
#define BLBT_NR_FSYNC           82L

#define BLBT_AT_FDCWD           (-100L)
#define BLBT_O_RDONLY           0L
#define BLBT_O_WRONLY           1L
#define BLBT_O_CREAT            0100L
#define BLBT_O_TRUNC            01000L
#define BLBT_O_CLOEXEC          02000000L

#define BLBT_CAUTION_NONE       0u
#define BLBT_CAUTION_DBL_EXP    1u
#define BLBT_CAUTION_CONT_BURST 2u
#define BLBT_CAUTION_DISABLED   3u

static const uint32_t blbt_caution_sids[3][4] = {
    { BLBT_SID_CAUTION_DBL_EXP,    BLBT_SID_EMPTY, BLBT_SID_EMPTY, BLBT_SID_EMPTY }, /* 1: Double Exposure ON */
    { BLBT_SID_CAUTION_CONT_BURST, BLBT_SID_EMPTY, BLBT_SID_EMPTY, BLBT_SID_EMPTY }, /* 2: Continuous Burst */
    { BLBT_SID_CAUTION_DISABLED,   BLBT_SID_EMPTY, BLBT_SID_EMPTY, BLBT_SID_EMPTY }, /* 3: Silent / E-Shutter / Stock */
};

static inline long blbt_sys1(long nr, long a0) {
    register long x8 __asm__("x8") = nr;
    register long x0 __asm__("x0") = a0;
    __asm__ volatile("svc #0" : "+r"(x0) : "r"(x8) : "memory");
    return x0;
}

static inline long blbt_sys3(long nr, long a0, long a1, long a2) {
    register long x8 __asm__("x8") = nr;
    register long x0 __asm__("x0") = a0;
    register long x1 __asm__("x1") = a1;
    register long x2 __asm__("x2") = a2;
    __asm__ volatile("svc #0" : "+r"(x0) : "r"(x8), "r"(x1), "r"(x2) : "memory");
    return x0;
}

static inline long blbt_sys4(long nr, long a0, long a1, long a2, long a3) {
    register long x8 __asm__("x8") = nr;
    register long x0 __asm__("x0") = a0;
    register long x1 __asm__("x1") = a1;
    register long x2 __asm__("x2") = a2;
    register long x3 __asm__("x3") = a3;
    __asm__ volatile("svc #0" : "+r"(x0) : "r"(x8), "r"(x1), "r"(x2), "r"(x3) : "memory");
    return x0;
}

/* =========================================================================
 * 3. Zero-Initialized .bss State (PH[29] RW)
 * ========================================================================= */
typedef struct {
    volatile uint32_t lock;              /* Leaf spinlock for RAM state only */
    volatile uint32_t io_lock;           /* Try-lock serializing /setting/BULB_TIMER.NEW writes */
    volatile uint32_t ipc_lock;          /* Try-lock serializing PRM 0x065e mirror + CP IPC */

    volatile uint32_t boot_done;
    volatile uint32_t user_touched;
    volatile uint32_t force_off_on_boot; /* Set if Double Exposure turned ON prior to cold boot init */
    volatile uint32_t suspended;

    volatile uint32_t user_en;           /* User setting: 0 = OFF, 1 = ON */
    volatile uint32_t sec;               /* Clamped exposure time: 2..900 s (default 10) */

    volatile uint32_t cfg_gen;           /* Monotonic generation for atomic eMMC persistence */
    volatile uint32_t persist_dirty;     /* Pending /setting/BULB_TIMER.BIN flush */
    volatile uint32_t persisted_valid;   /* Zero redundant eMMC wear guard */
    volatile uint32_t persisted_en;
    volatile uint32_t persisted_sec;

    volatile uint32_t last_065e_valid;       /* 1 once last_written_065e/_set initialized */
    volatile uint32_t last_written_065e;     /* Last PRM 0x065e .act (effective) written by blbt (0=ON, 1=OFF) */
    volatile uint32_t last_written_065e_set; /* Last PRM 0x065e .set (user intent) written by blbt */

    volatile uint32_t sync_gen;          /* Monotonic generation for strictly ordered CP OP_SET */
    volatile uint32_t need_cp_sync;
    volatile uint32_t cancel_pending;    /* Serialized OP_CANCEL pending flag */
    volatile uint32_t cp_synced;
    volatile uint32_t last_cp_en;
    volatile uint32_t last_cp_sec;

    volatile uint32_t caution_reason;    /* 0=none, 1=dbl_exp, 2=cont_burst, 3=disabled */
} blbt_ap_state_t;

static blbt_ap_state_t g_blbt;

static inline void blbt_lock_acquire(void) {
    while (__atomic_exchange_n(&g_blbt.lock, 1u, __ATOMIC_ACQUIRE) != 0u) {
        /* tiny leaf critical section */
    }
}

static inline void blbt_lock_release(void) {
    __atomic_store_n(&g_blbt.lock, 0u, __ATOMIC_RELEASE);
}

/* =========================================================================
 * 4. Serialized Atomic eMMC Persistence (/setting/BULB_TIMER.BIN)
 *    Single-writer serialized via io_lock (non-blocking try-lock + cfg_gen
 *    re-check loop + tick_worker persist_dirty flush -> zero BULB_TIMER.NEW
 *    race, zero stale overwrite, zero priority inversion).
 * ========================================================================= */
static void blbt_unlink_vfs(const char *path) {
    (void)blbt_sys3(BLBT_NR_UNLINKAT, BLBT_AT_FDCWD, (long)path, 0L);
}

static int blbt_write_atomic_vfs(const char *tmp_path, const char *dst_path,
                                 const char *sync_dir, const void *buf, size_t len) {
    long fd = blbt_sys4(BLBT_NR_OPENAT, BLBT_AT_FDCWD, (long)tmp_path,
                        BLBT_O_WRONLY | BLBT_O_CREAT | BLBT_O_TRUNC | BLBT_O_CLOEXEC, 0600L);
    if (fd < 0L) return 0;
    const uint8_t *src = (const uint8_t *)buf;
    size_t sent = 0u;
    while (sent < len) {
        long w = blbt_sys3(BLBT_NR_WRITE, fd, (long)(src + sent), (long)(len - sent));
        if (w <= 0L) {
            (void)blbt_sys1(BLBT_NR_CLOSE, fd);
            blbt_unlink_vfs(tmp_path);
            return 0;
        }
        sent += (size_t)w;
    }
    long sy = blbt_sys1(BLBT_NR_FSYNC, fd);
    long cl = blbt_sys1(BLBT_NR_CLOSE, fd);
    if (sy != 0L || cl != 0L ||
        blbt_sys4(BLBT_NR_RENAMEAT, BLBT_AT_FDCWD, (long)tmp_path,
                  BLBT_AT_FDCWD, (long)dst_path) < 0L) {
        blbt_unlink_vfs(tmp_path);
        return 0;
    }
    if (sync_dir) {
        long dfd = blbt_sys4(BLBT_NR_OPENAT, BLBT_AT_FDCWD, (long)sync_dir,
                             BLBT_O_RDONLY | BLBT_O_CLOEXEC, 0L);
        if (dfd >= 0L) {
            (void)blbt_sys1(BLBT_NR_FSYNC, dfd);
            (void)blbt_sys1(BLBT_NR_CLOSE, dfd);
        }
    }
    return 1;
}

static int blbt_read_exact_vfs(const char *path, uint8_t *buf, size_t exact_len) {
    long fd = blbt_sys4(BLBT_NR_OPENAT, BLBT_AT_FDCWD, (long)path,
                        BLBT_O_RDONLY | BLBT_O_CLOEXEC, 0L);
    if (fd < 0L) return 0;
    size_t got = 0u;
    while (got < exact_len) {
        long r = blbt_sys3(BLBT_NR_READ, fd, (long)(buf + got), (long)(exact_len - got));
        if (r <= 0L) {
            (void)blbt_sys1(BLBT_NR_CLOSE, fd);
            return 0;
        }
        got += (size_t)r;
    }
    uint8_t extra = 0u;
    long more = blbt_sys3(BLBT_NR_READ, fd, (long)&extra, 1L);
    (void)blbt_sys1(BLBT_NR_CLOSE, fd);
    return (got == exact_len && more == 0L) ? 1 : 0;
}

static void blbt_persist_try_sync(void) {
    int ok;
retry_io:
    if (__atomic_exchange_n(&g_blbt.io_lock, 1u, __ATOMIC_ACQ_REL) != 0u) {
        /* Active writer holds io_lock and will loop on cfg_gen mismatch, or tick_worker
         * will flush persist_dirty on the next tick. Zero spin / zero BULB_TIMER.NEW race! */
        return;
    }
    ok = 1;
    for (;;) {
        blbt_lock_acquire();
        uint32_t c_en  = g_blbt.user_en ? 1u : 0u;
        uint32_t c_sec = blbt_clamp_sec(g_blbt.sec);
        uint32_t gen   = g_blbt.cfg_gen;
        if (g_blbt.persisted_valid != 0u &&
            g_blbt.persisted_en == c_en &&
            g_blbt.persisted_sec == c_sec) {
            g_blbt.persist_dirty = 0u;
            blbt_lock_release();
            break;
        }
        blbt_lock_release();

        uint8_t raw[BLBT_CFG_SIZE];
        blbt_encode_cfg(raw, c_en, c_sec);
        if (!blbt_write_atomic_vfs(BLBT_CFG_TMP_PATH, BLBT_CFG_PATH,
                                   BLBT_SETTING_DIR, raw, sizeof(raw))) {
            __atomic_store_n(&g_blbt.persist_dirty, 1u, __ATOMIC_RELEASE);
            ok = 0;
            break;
        }

        blbt_lock_acquire();
        g_blbt.persisted_en    = c_en;
        g_blbt.persisted_sec   = c_sec;
        g_blbt.persisted_valid = 1u;
        if (g_blbt.cfg_gen == gen) {
            g_blbt.persist_dirty = 0u;
            blbt_lock_release();
            break;
        }
        blbt_lock_release();
    }
    __atomic_store_n(&g_blbt.io_lock, 0u, __ATOMIC_RELEASE);
    /* ARMv8 STLR(io_lock=0) -> LDAR(persist_dirty) cannot reorder: zero missed updates! */
    if (ok && __atomic_load_n(&g_blbt.persist_dirty, __ATOMIC_ACQUIRE) != 0u) {
        goto retry_io;
    }
}

/* =========================================================================
 * 5. Runtime Mutual Exclusion & Blocking Predicates
 * ========================================================================= */
/* Non-Double-Exposure blockers (used by blbt_is_enabled() so me_dbl_disabled_reason()
 * never recurses and Double Exposure is NEVER deadlocked in Electronic / Silent mode). */
static int blbt_blocked_non_medbl(void) {
    /* 1. Silent Mode ON (PRM 0x0604 @ 0x028f60a0: 0 = ON, 1 = OFF; forces E-Shutter) */
    const volatile uint32_t *silent_p = blbt_stock_silent_mode_get();
    if (silent_p && *silent_p == 0u) {
        return 1;
    }

    /* 2. Shutter Type == Electronic (PRM 0x060a @ 0x028f6190: 0 = Mech, 1 = Elec, 2 = Auto) */
    const volatile uint32_t *stype_p = blbt_stock_shutter_type_get();
    if (stype_p && *stype_p == 1u) {
        return 1;
    }

    /* 3. Drive Mode is Continuous / Burst / Bracket (PRM 0x05e3 @ 0x028f5b78;
     *    allows Single Shooting 0 & Self-Timer Single 5 [2s/5s/10s]) */
    if (me_dbl_is_cont_burst_mode() != 0) {
        return 1;
    }

    /* 4. Stock MID 0x01bd inhibit (0x01c6a814, acquires recursive 0x02ee71e8) */
    if (blbt_stock_01bd_disabled() != 0) {
        return 1;
    }

    return 0;
}

static uint32_t blbt_disabled_reason(int allow_me_cfg_load) {
    /* 1. Double Exposure (MID 499) ON -> mutually exclusive with Bulb Timer */
    uint32_t dbl_mode = allow_me_cfg_load ? me_dbl_menu_01f3_get() : me_dbl_ap_get_mode();
    if (dbl_mode != 0u) {
        return BLBT_CAUTION_DBL_EXP;
    }

    /* 2. Drive Mode Continuous / Burst / Bracket -> dedicated 34-lang burst caution */
    if (me_dbl_is_cont_burst_mode() != 0) {
        return BLBT_CAUTION_CONT_BURST;
    }

    /* 3. Silent Mode ON, Electronic Shutter, or Stock 0x01c6a814 inhibit */
    const volatile uint32_t *silent_p = blbt_stock_silent_mode_get();
    if (silent_p && *silent_p == 0u) {
        return BLBT_CAUTION_DISABLED;
    }
    const volatile uint32_t *stype_p = blbt_stock_shutter_type_get();
    if (stype_p && *stype_p == 1u) {
        return BLBT_CAUTION_DISABLED;
    }
    if (blbt_stock_01bd_disabled() != 0) {
        return BLBT_CAUTION_DISABLED;
    }

    return BLBT_CAUTION_NONE;
}

static inline uint32_t blbt_compute_eff_en(uint32_t user_en) {
    if (user_en == 0u) {
        return 0u;
    }
    return (blbt_disabled_reason(0) == BLBT_CAUTION_NONE) ? 1u : 0u;
}

/* =========================================================================
 * 6. Synchronized PRM 0x065e/0x23d7 Writes (0x02ee71e8 + 0x0256d4ec)
 *    & Strictly Ordered AP -> CP OSAL IPC Sender (0xE6 "BLBT", 16 B)
 * ========================================================================= */
static int blbt_send_ipc(uint8_t op, uint8_t en, uint16_t sec) {
    uint8_t *msg = NULL;
    if (ap_plt_osal_alloc(BLBT_IPC_CP_QUEUE, (void **)&msg, BLBT_IPC_LEN, 0u) != 0 || !msg) {
        return 0;
    }
    ap_plt_osal_set_src(msg, BLBT_IPC_AP_QUEUE);
    blbt_encode_ipc(msg, op, en, sec);
    if (ap_plt_osal_send(BLBT_IPC_CP_QUEUE, msg) != 0) {
        (void)ap_plt_osal_free(BLBT_IPC_CP_QUEUE, msg);
        return 0;
    }
    return 1;
}

static void blbt_write_stock_prm_065e(uint32_t eff_en, uint32_t user_en) {
    uint32_t prm_act = eff_en  ? 0u : 1u; /* PRM 0x065e .act polarity: 0 = ON, 1 = OFF (effective) */
    uint32_t prm_set = user_en ? 0u : 1u; /* PRM 0x065e .set polarity: preserves user intent while blocked! */
    uint32_t changed = 0u;

    blbt_stock_prm_lock();
    volatile uint32_t *p_en = blbt_stock_prm_065e_ptr();
    if (p_en) {
        if (*p_en != prm_act) {
            *p_en = prm_act;
            changed = 1u;
        }
    }
    void *m_en = blbt_stock_prm_065e_meta();
    if (m_en) {
        volatile uint32_t *sh_en = *(volatile uint32_t * const *)((const uint8_t *)m_en + 8u);
        if (sh_en) {
            *sh_en = prm_set;
        }
    }
    /* Track BOTH .act (effective) and .set (user) values INSIDE 0x02ee71e8 so blbt_tick_poll
     * distinguishes our blocked-state shadow write (.act=1, .set=0) from an external MR1..3
     * Recall=OFF or Camera Settings Reset (.set=1, .act=1)! */
    __atomic_store_n(&g_blbt.last_written_065e, prm_act, __ATOMIC_RELEASE);
    __atomic_store_n(&g_blbt.last_written_065e_set, prm_set, __ATOMIC_RELEASE);
    __atomic_store_n(&g_blbt.last_065e_valid, 1u, __ATOMIC_RELEASE);
    if (changed) {
        blbt_stock_prm_notify(BLBT_PRM_ID_ONOFF); /* 0x0256d4ec(0x065e) under 0x02ee71e8 */
    }
    blbt_stock_prm_unlock();
}

static void blbt_write_stock_prm_23d7(uint32_t sec) {
    uint32_t c_sec = blbt_clamp_sec(sec);

    blbt_stock_prm_lock();
    volatile uint32_t *p_sec = blbt_stock_prm_23d7_ptr();
    if (p_sec) {
        *p_sec = c_sec;
    }
    void *m_sec = blbt_stock_prm_23d7_meta();
    if (m_sec) {
        volatile uint32_t *sh_sec = *(volatile uint32_t * const *)((const uint8_t *)m_sec + 8u);
        if (sh_sec) {
            *sh_sec = c_sec;
        }
    }
    blbt_stock_prm_unlock();
}

/* Strictly serialize ALL OP_CANCEL & OP_SET CP transmissions (+ PRM 0x065e effective mirror)
 * under ipc_lock with sync_gen verification so UI/seq thread and tick_worker can NEVER reorder
 * CP packets or overwrite a newer state with a stale packet. */
static int blbt_ipc_drain(void) {
    int ok;
retry_ipc:
    if (__atomic_exchange_n(&g_blbt.ipc_lock, 1u, __ATOMIC_ACQ_REL) != 0u) {
        /* Active sender holds ipc_lock and will loop to deliver our pending cancel/sync_gen
         * (or tick_worker will retry). Zero spin / zero priority inversion! */
        return 0;
    }
    ok = 1;
    for (;;) {
        /* 1. Prioritize OP_CANCEL (2nd-press Bulb abort) */
        if (__atomic_exchange_n(&g_blbt.cancel_pending, 0u, __ATOMIC_ACQ_REL) != 0u) {
            if (!blbt_send_ipc((uint8_t)BLBT_OP_CANCEL, 0u, 0u)) {
                __atomic_store_n(&g_blbt.cancel_pending, 1u, __ATOMIC_RELEASE);
                ok = 0;
                break;
            }
            continue;
        }

        /* 2. Snapshot current state under leaf lock and determine whether OP_SET is required */
        blbt_lock_acquire();
        uint32_t boot_done = g_blbt.boot_done;
        uint32_t user_en   = g_blbt.user_en;
        uint32_t sec       = blbt_clamp_sec(g_blbt.sec);
        uint32_t gen       = g_blbt.sync_gen;
        uint32_t need_sync = g_blbt.need_cp_sync;
        uint32_t synced    = g_blbt.cp_synced;
        uint32_t prev_en   = g_blbt.last_cp_en;
        uint32_t prev_sec  = g_blbt.last_cp_sec;
        blbt_lock_release();

        if (boot_done == 0u && need_sync == 0u) {
            break;
        }

        uint32_t eff_en = blbt_compute_eff_en(user_en);
        if (need_sync == 0u && synced != 0u && eff_en == prev_en && sec == prev_sec) {
            break;
        }

        /* Mirror effective state into live .act and user intent into .set (+ notify if .act changed)
         * BEFORE IPC so S2 release, countdown UI, LiveView OSD, and MID 0x01bd see effective OFF
         * while blocked, yet .set preserves user intent for MR Recall / Reset detection! */
        blbt_write_stock_prm_065e(eff_en, user_en);

        if (!blbt_send_ipc((uint8_t)BLBT_OP_SET, (uint8_t)eff_en, (uint16_t)sec)) {
            blbt_lock_acquire();
            g_blbt.need_cp_sync = 1u;
            blbt_lock_release();
            ok = 0;
            break;
        }

        blbt_lock_acquire();
        g_blbt.last_cp_en  = eff_en;
        g_blbt.last_cp_sec = sec;
        g_blbt.cp_synced   = 1u;
        if (g_blbt.sync_gen == gen) {
            g_blbt.need_cp_sync = 0u;
        }
        int more = (g_blbt.sync_gen != gen ||
                    __atomic_load_n(&g_blbt.cancel_pending, __ATOMIC_ACQUIRE) != 0u);
        blbt_lock_release();
        if (!more) {
            break;
        }
    }
    __atomic_store_n(&g_blbt.ipc_lock, 0u, __ATOMIC_RELEASE);
    /* ARMv8 STLR(ipc_lock=0) -> LDAR(need_cp_sync/cancel_pending) cannot reorder */
    if (ok && (__atomic_load_n(&g_blbt.need_cp_sync, __ATOMIC_ACQUIRE) != 0u ||
               __atomic_load_n(&g_blbt.cancel_pending, __ATOMIC_ACQUIRE) != 0u)) {
        goto retry_ipc;
    }
    return ok;
}

/* =========================================================================
 * 7. Stock Sequence Stub Hooks (0x035e7aa0 & 0x035e7aa8)
 *    Verified caller stack: 0x032320a0..ec (releases 0x02ee6ec4 before enqueue)
 *    -> 0x03517ff4 -> 0x035a350c -> 0x035e7aa0 (0x02ee71e8 NOT held at entry).
 * ========================================================================= */
__attribute__((visibility("default")))
void blbt_ap_set_bulb_timer_hook(const blbt_seq_req_t *req, uint32_t *out_err) {
    if (out_err) {
        *out_err = 0u;
    }
    if (!req) {
        return;
    }

    uint32_t user_en = (req->bulb_timer_off == 0u) ? 1u : 0u;
    uint32_t cur_sec = __atomic_load_n(&g_blbt.sec, __ATOMIC_ACQUIRE);
    uint32_t sec;
    if (req->exp_sec == 0u) {
        uint32_t live_sec = 0u;
        blbt_stock_prm_lock();
        const volatile uint32_t *p_sec = blbt_stock_prm_23d7_ptr();
        if (p_sec) {
            live_sec = *p_sec;
        }
        blbt_stock_prm_unlock();
        if (live_sec >= BLBT_SEC_MIN && live_sec <= BLBT_SEC_MAX) {
            sec = live_sec;
        } else if (cur_sec >= BLBT_SEC_MIN && cur_sec <= BLBT_SEC_MAX) {
            sec = cur_sec;
        } else {
            sec = BLBT_SEC_DEFAULT;
        }
    } else {
        sec = blbt_clamp_sec(req->exp_sec);
    }

    blbt_write_stock_prm_23d7(sec);

    blbt_lock_acquire();
    g_blbt.user_en       = user_en;
    g_blbt.sec           = sec;
    g_blbt.user_touched  = 1u;
    g_blbt.cfg_gen++;
    g_blbt.persist_dirty = 1u;
    g_blbt.sync_gen++;
    g_blbt.need_cp_sync  = 1u;
    blbt_lock_release();

    blbt_persist_try_sync();
    (void)blbt_ipc_drain();
}

__attribute__((visibility("default")))
void blbt_ap_cancel_bulb_timer_hook(const uint32_t *seq_id, uint32_t *out_err) {
    (void)seq_id;
    if (out_err) {
        *out_err = 0u;
    }
    __atomic_store_n(&g_blbt.cancel_pending, 1u, __ATOMIC_RELEASE);
    (void)blbt_ipc_drain();
}

/* =========================================================================
 * 8. Cold Boot Restore, MR/Reset Sync, Periodic Auto-Resync & Warm Suspend/Resume
 * ========================================================================= */
static void blbt_cold_boot_init(void) {
    uint8_t  raw[BLBT_CFG_SIZE];
    uint32_t loaded_en  = 0u;
    uint32_t loaded_sec = BLBT_SEC_DEFAULT;
    uint32_t loaded_ok  = 0u;

    if (blbt_read_exact_vfs(BLBT_CFG_PATH, raw, sizeof(raw)) &&
        blbt_decode_cfg(raw, &loaded_en, &loaded_sec)) {
        loaded_ok = 1u;
    } else {
        loaded_en  = 0u;
        loaded_sec = BLBT_SEC_DEFAULT;
    }

    blbt_lock_acquire();
    uint32_t touched = g_blbt.user_touched;
    if (!touched) {
        uint32_t force_off = g_blbt.force_off_on_boot;
        g_blbt.user_en = force_off ? 0u : loaded_en;
        g_blbt.sec     = loaded_sec;
        if (loaded_ok) {
            g_blbt.persisted_en    = loaded_en;
            g_blbt.persisted_sec   = loaded_sec;
            g_blbt.persisted_valid = 1u;
            if (force_off && loaded_en != 0u) {
                g_blbt.cfg_gen++;
                g_blbt.persist_dirty = 1u;
            }
        }
    }
    uint32_t use_en  = g_blbt.user_en;
    uint32_t use_sec = blbt_clamp_sec(g_blbt.sec);
    g_blbt.sec       = use_sec;
    g_blbt.sync_gen++;
    g_blbt.need_cp_sync = 1u;
    blbt_lock_release();

    if (!touched) {
        uint32_t eff_en = blbt_compute_eff_en(use_en);
        blbt_write_stock_prm_065e(eff_en, use_en);
        blbt_write_stock_prm_23d7(use_sec);
    }

    __atomic_store_n(&g_blbt.boot_done, 1u, __ATOMIC_RELEASE);
}

__attribute__((visibility("default")))
void blbt_tick_poll(void) {
    /* 0 Hz in Warm Suspend: zero eMMC I/O and zero OSAL IPC! */
    if (__atomic_load_n(&g_blbt.suspended, __ATOMIC_ACQUIRE) != 0u) {
        return;
    }

    /* One-time cold boot load of /setting/BULB_TIMER.BIN -> PRM 0x065e & 0x23d7 */
    if (__atomic_load_n(&g_blbt.boot_done, __ATOMIC_ACQUIRE) == 0u) {
        blbt_cold_boot_init();
    }

    /* Observe external live PRM 0x065e (Setting Reset / MR Recall) & PRM 0x23d7
     * (scr 0x96 OK / MR Recall) under stock PRM lock 0x02ee71e8 / 0x02ee6ec4.
     * Pure-RAM check: 0 eMMC I/O and 0 IPC when unchanged! */
    uint32_t ext_065e_changed = 0u;
    uint32_t ext_user_en      = 0u;
    uint32_t live_sec         = 0u;
    uint32_t cur_blocked      = (blbt_disabled_reason(0) != BLBT_CAUTION_NONE) ? 1u : 0u;

    blbt_stock_prm_lock();
    if (__atomic_load_n(&g_blbt.last_065e_valid, __ATOMIC_ACQUIRE) != 0u) {
        const volatile uint32_t *p_en = blbt_stock_prm_065e_ptr();
        void *m_en = blbt_stock_prm_065e_meta();
        const volatile uint32_t *sh_en =
            m_en ? *(volatile uint32_t * const *)((const uint8_t *)m_en + 8u) : NULL;
        uint32_t last_set = __atomic_load_n(&g_blbt.last_written_065e_set, __ATOMIC_ACQUIRE);
        uint32_t last_act = __atomic_load_n(&g_blbt.last_written_065e, __ATOMIC_ACQUIRE);

        if (sh_en && *sh_en <= 1u && *sh_en != last_set) {
            /* Authoritative .set change (MR1..3 Recall / Camera Settings Reset / stock menu),
             * detected EVEN while blocked (.act == 1 == last_act, .set 0 -> 1)! */
            uint32_t cur_set = *sh_en;
            __atomic_store_n(&g_blbt.last_written_065e_set, cur_set, __ATOMIC_RELEASE);
            if (p_en && *p_en <= 1u) {
                __atomic_store_n(&g_blbt.last_written_065e, *p_en, __ATOMIC_RELEASE);
            }
            ext_user_en      = (cur_set == 0u) ? 1u : 0u;
            ext_065e_changed = 1u;
        } else if (p_en && *p_en <= 1u && *p_en != last_act &&
                   (!cur_blocked || *p_en == 0u)) {
            /* Fallback when only .act changed externally (never misinterpreting blocked HAITA .act=1). */
            uint32_t cur_065e = *p_en;
            __atomic_store_n(&g_blbt.last_written_065e, cur_065e, __ATOMIC_RELEASE);
            ext_user_en      = (cur_065e == 0u) ? 1u : 0u;
            ext_065e_changed = 1u;
        }
    }
    const volatile uint32_t *p_sec = blbt_stock_prm_23d7_ptr();
    if (p_sec) {
        live_sec = *p_sec;
    }
    blbt_stock_prm_unlock();

    if (ext_065e_changed ||
        (live_sec >= BLBT_SEC_MIN && live_sec <= BLBT_SEC_MAX &&
         live_sec != __atomic_load_n(&g_blbt.sec, __ATOMIC_ACQUIRE))) {
        blbt_lock_acquire();
        uint32_t dirty = 0u;
        if (ext_065e_changed) {
            g_blbt.user_en      = ext_user_en;
            g_blbt.need_cp_sync = 1u;
            dirty = 1u;
        }
        if (live_sec >= BLBT_SEC_MIN && live_sec <= BLBT_SEC_MAX &&
            live_sec != g_blbt.sec) {
            g_blbt.sec          = live_sec;
            g_blbt.need_cp_sync = 1u;
            dirty = 1u;
        }
        if (dirty) {
            g_blbt.cfg_gen++;
            g_blbt.persist_dirty = 1u;
            g_blbt.sync_gen++;
        }
        blbt_lock_release();
    }

    /* Flush any pending atomic /setting/BULB_TIMER.BIN persist (serialized via io_lock) */
    if (__atomic_load_n(&g_blbt.persist_dirty, __ATOMIC_ACQUIRE) != 0u) {
        blbt_persist_try_sync();
    }

    /* Pure-RAM check (0 I/O): detect initial sync, Warm Resume, MR/Reset, duration change,
     * cancel, or external state change (Silent / Electronic / Cont. Burst / Double Exposure) */
    uint32_t user_en   = __atomic_load_n(&g_blbt.user_en, __ATOMIC_ACQUIRE);
    uint32_t sec       = blbt_clamp_sec(__atomic_load_n(&g_blbt.sec, __ATOMIC_ACQUIRE));
    uint32_t eff_en    = blbt_compute_eff_en(user_en);

    uint32_t need_sync = __atomic_load_n(&g_blbt.need_cp_sync, __ATOMIC_ACQUIRE);
    uint32_t cancel_p  = __atomic_load_n(&g_blbt.cancel_pending, __ATOMIC_ACQUIRE);
    uint32_t synced    = __atomic_load_n(&g_blbt.cp_synced, __ATOMIC_ACQUIRE);
    uint32_t prev_en   = __atomic_load_n(&g_blbt.last_cp_en, __ATOMIC_ACQUIRE);
    uint32_t prev_sec  = __atomic_load_n(&g_blbt.last_cp_sec, __ATOMIC_ACQUIRE);

    if (cancel_p != 0u || need_sync != 0u || synced == 0u || eff_en != prev_en || sec != prev_sec) {
        (void)blbt_ipc_drain();
    }
}

__attribute__((visibility("default")))
void blbt_power_off_run_hook(void *self) {
    __atomic_store_n(&g_blbt.suspended, 1u, __ATOMIC_RELEASE);
    __atomic_store_n(&g_blbt.cp_synced, 0u, __ATOMIC_RELEASE);
    prev_blbt_power_off_run(self);
}

__attribute__((visibility("default")))
void blbt_power_on_run_hook(void *self) {
    prev_blbt_power_on_run(self);
    /* Warm Resume: keep boot_done == 1 (ZERO eMMC I/O!) and re-sync effective (en, sec) to CP */
    __atomic_store_n(&g_blbt.cp_synced, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&g_blbt.need_cp_sync, 1u, __ATOMIC_RELEASE);
    __atomic_store_n(&g_blbt.suspended, 0u, __ATOMIC_RELEASE);
}

__attribute__((visibility("default")))
void blbt_power_off_cancel_run_hook(void *self) {
    prev_blbt_power_off_cancel_run(self);
    __atomic_store_n(&g_blbt.cp_synced, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&g_blbt.need_cp_sync, 1u, __ATOMIC_RELEASE);
    __atomic_store_n(&g_blbt.suspended, 0u, __ATOMIC_RELEASE);
}

/* =========================================================================
 * 9. MenuDB Disable Hooks, 0x0395 Caution Chain & Reciprocal Double Exposure
 * ========================================================================= */
__attribute__((visibility("default")))
int blbt_menu_01bd_disabled(void) {
    return (blbt_disabled_reason(1) != BLBT_CAUTION_NONE) ? 1 : 0;
}

__attribute__((visibility("default")))
uint32_t blbt_is_item_disabled_direct_hook(void *menu_db, uint32_t pub_id) {
    if (pub_id == BLBT_MENU_PUB_ID_ONOFF) {
        return (uint32_t)blbt_menu_01bd_disabled();
    }
    return prev_blbt_is_item_disabled_direct(menu_db, pub_id);
}

/* Returns effective enabled state (false whenever blocked by Silent Mode, Electronic
 * Shutter, Continuous Burst, or stock 0x01c6a814) so MID 499 Double Exposure is NEVER
 * deadlocked when user enabled Bulb Timer in Mechanical Shutter and switched to E-Shutter. */
__attribute__((visibility("default")))
int blbt_is_enabled(void) {
    if (__atomic_load_n(&g_blbt.user_en, __ATOMIC_ACQUIRE) == 0u) {
        return 0;
    }
    return blbt_blocked_non_medbl() ? 0 : 1;
}

/* Invoked by me_dbl_menu_01f3_set(raw != 0) when user actively turns Double Exposure ON:
 * clears user_en=0, persists /setting/BULB_TIMER.BIN, mirrors PRM 0x065e=1, and syncs
 * OP_SET(en=0) to CP so later turning Double Exposure OFF in Mechanical Shutter never
 * silently surprise-re-enables Bulb Timer. */
__attribute__((visibility("default")))
void blbt_force_disable_for_me_dbl(void) {
    blbt_lock_acquire();
    if (g_blbt.user_en == 0u) {
        if (g_blbt.boot_done == 0u) {
            g_blbt.force_off_on_boot = 1u;
        }
        blbt_lock_release();
        return;
    }
    g_blbt.user_en       = 0u;
    g_blbt.user_touched  = 1u;
    g_blbt.cfg_gen++;
    g_blbt.persist_dirty = 1u;
    g_blbt.sync_gen++;
    g_blbt.need_cp_sync  = 1u;
    blbt_lock_release();

    blbt_persist_try_sync();
    (void)blbt_ipc_drain();
}

static int blbt_trigger_inhibit_caution(uint32_t reason) {
    void *mgr = native_caution_mgr_ptr;
    if (!mgr || reason < BLBT_CAUTION_DBL_EXP || reason > BLBT_CAUTION_DISABLED) {
        return 0;
    }
    uint16_t cid = (uint16_t)BLBT_INHIBIT_CAUTION_ID;
    /* Clear downstream shared 0x0395 owners (usb + main) and reset mgr+0x18 if active */
    prev_blbt_inhibit_caution_clear(mgr, (uint32_t)cid);
    __atomic_store_n(&g_blbt.caution_reason, reason, __ATOMIC_RELEASE);
    native_inhibit_caution_set(mgr, &cid);
    return 1;
}

__attribute__((visibility("default")))
int blbt_check_leaf_disabled_caution(const void *leaf) {
    if (!leaf) {
        __atomic_store_n(&g_blbt.caution_reason, BLBT_CAUTION_NONE, __ATOMIC_RELEASE);
        return 0;
    }
    if (leaf == (const void *)&blbt_menu_01bd_leaf_va) {
        uint32_t reason = blbt_disabled_reason(1);
        if (reason != BLBT_CAUTION_NONE) {
            return blbt_trigger_inhibit_caution(reason);
        }
        __atomic_store_n(&g_blbt.caution_reason, BLBT_CAUTION_NONE, __ATOMIC_RELEASE);
        return 0;
    }
    __atomic_store_n(&g_blbt.caution_reason, BLBT_CAUTION_NONE, __ATOMIC_RELEASE);
    return 0;
}

__attribute__((visibility("default")))
void blbt_inhibit_caution_get_data_hook(void *mgr, void *arg1, void *out_buf) {
    prev_blbt_inhibit_caution_get_data(mgr, arg1, out_buf);
    uint32_t reason = __atomic_load_n(&g_blbt.caution_reason, __ATOMIC_ACQUIRE);
    if (reason < BLBT_CAUTION_DBL_EXP || reason > BLBT_CAUTION_DISABLED || !mgr || !out_buf) {
        return;
    }
    uint16_t cur = *(const uint16_t *)((const uint8_t *)mgr + 0x18u);
    if (cur == (uint16_t)BLBT_INHIBIT_CAUTION_ID) {
        *(const uint32_t **)out_buf = blbt_caution_sids[reason - 1u];
    } else {
        __atomic_store_n(&g_blbt.caution_reason, BLBT_CAUTION_NONE, __ATOMIC_RELEASE);
    }
}

__attribute__((visibility("default")))
void blbt_inhibit_caution_clear_hook(void *mgr, uint32_t id) {
    if ((uint16_t)id == (uint16_t)BLBT_INHIBIT_CAUTION_ID) {
        __atomic_store_n(&g_blbt.caution_reason, BLBT_CAUTION_NONE, __ATOMIC_RELEASE);
    }
    prev_blbt_inhibit_caution_clear(mgr, id);
}

/* =========================================================================
 * 10. Diagnostic Getters
 * ========================================================================= */
__attribute__((visibility("default")))
uint32_t blbt_diag_get_boot_done(void) {
    return __atomic_load_n(&g_blbt.boot_done, __ATOMIC_ACQUIRE);
}

__attribute__((visibility("default")))
uint32_t blbt_diag_get_user_en(void) {
    return __atomic_load_n(&g_blbt.user_en, __ATOMIC_ACQUIRE);
}

__attribute__((visibility("default")))
uint32_t blbt_diag_get_sec(void) {
    return __atomic_load_n(&g_blbt.sec, __ATOMIC_ACQUIRE);
}

__attribute__((visibility("default")))
uint32_t blbt_diag_get_last_cp_en(void) {
    return __atomic_load_n(&g_blbt.last_cp_en, __ATOMIC_ACQUIRE);
}

__attribute__((visibility("default")))
uint32_t blbt_diag_get_last_cp_sec(void) {
    return __atomic_load_n(&g_blbt.last_cp_sec, __ATOMIC_ACQUIRE);
}

__attribute__((visibility("default")))
uint32_t blbt_diag_get_cp_synced(void) {
    return __atomic_load_n(&g_blbt.cp_synced, __ATOMIC_ACQUIRE);
}

__attribute__((visibility("default")))
uint32_t blbt_diag_get_suspended(void) {
    return __atomic_load_n(&g_blbt.suspended, __ATOMIC_ACQUIRE);
}

__attribute__((visibility("default")))
uint32_t blbt_diag_get_blocked(void) {
    return (blbt_disabled_reason(0) != BLBT_CAUTION_NONE) ? 1u : 0u;
}

__attribute__((visibility("default")))
uint32_t blbt_diag_get_last_written_065e(void) {
    return __atomic_load_n(&g_blbt.last_written_065e, __ATOMIC_ACQUIRE);
}

__attribute__((visibility("default")))
uint32_t blbt_diag_get_persist_dirty(void) {
    return __atomic_load_n(&g_blbt.persist_dirty, __ATOMIC_ACQUIRE);
}

/* =========================================================================
 * 11. Thin PIC AArch64 Assembly Trampoline (0x01c0ec78 Caution Chain)
 *     Chained: cdng -> me_dbl -> lenswb -> blbt -> usb -> main -> stock.
 *     Entry: x1 = clicked leaf pointer; if handled, jump to epilogue 0x01c0ec2c.
 * ========================================================================= */
__asm__(
    ".section .text.blbt_leaf_disabled_caution_hook,\"ax\",%progbits\n"
    ".balign 4\n"
    ".global blbt_leaf_disabled_caution_hook\n"
    ".type blbt_leaf_disabled_caution_hook, %function\n"
    "blbt_leaf_disabled_caution_hook:\n"
    "  stp  x1, x30, [sp, #-16]!\n"
    "  mov  x0, x1\n"
    "  bl   blbt_check_leaf_disabled_caution\n"
    "  ldp  x1, x30, [sp], #16\n"
    "  cbnz w0, 1f\n"
    "  b    prev_blbt_leaf_disabled_caution\n"
    "1:\n"
    "  b    stock_leaf_caution_epilogue\n"
    ".size blbt_leaf_disabled_caution_hook, .-blbt_leaf_disabled_caution_hook\n"
);
