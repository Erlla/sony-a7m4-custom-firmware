/*
 * k32_100p_ap.c — Stage 1C PH[28] Dual Extended-HS AP Subsystem (v6.99):
 *   - OG_32K_100P  =  9u (alias 5658, raw 0x80000009, dis 0xffef, tag 0xAC, PAL 100p, 3200x1792)
 *   - OG_S35_4K_32 = 10u (alias 5659, raw 0x8000000a, dis 0xffee, tag 0xAB, PAL  50p, 3840x2560 3:2)
 *
 * Implements BOTH PAL-only XAVC HS (format=6) extended modes in Stage 1C PH[28] RX / PH[29] RW
 * with +0 B PH[26] growth:
 *   1. Native 24th & 25th MID 34 File Format rows cloned from XAVC HS 4K (136) right after 5651
 *      (both PAL-only, Proxy OFF, S&Q/RAW excluded, Photo-DirectREC supported for normal Still dial,
 *      APS-C forced OFF on wire & locked in MID 175), plus expanded k32_option_cache[6032 * 24] in PH[29] BSS (repoints RELA
 *      0x5a12a28 so aliases 5658..6018 never overflow PH[27]'s 5656-entry og_native_option_cache).
 *   2. Exact shared ABI with Track A (@v699-s35-cp-av-mpr):
 *      - Mode IDs = OG_32K_100P (9u) & OG_S35_4K_32 (10u), returned by hooked
 *        og_movie_adapter_active_mode() for BIG6 ("1.1x" / "S35") and Shutter Angle (100p / 50p).
 *      - CP CMD 0x4000 wire:
 *          * mode  9 (3.2K 100p):  req[1..7] = {4, 2, 21 (100p), 1, 0, "FULL", 0}, message[19] = 0xAC
 *          * mode 10 (S35 4K 3:2): req[1..7] = {4, 2, 18 ( 50p), 1, 0, "FULL", 0}, message[19] = 0xAB
 *        CP APS-C & frame_size wire forced to Full Frame (2 / 0); CP 'OGCP' stays 0.
 *      - libmpr.so RPC: codex_mpr_3504_record_v1_1416(OG_MPR_OP_SET_MODE=0x4f01, mode=9|10|0, pal=1, seq).
 *   3. Mode-specific stock pipeline hooks:
 *      - Mode 9 (3.2K 100p) ONLY: VDT 0x35BD1F8 (rate=21), convert2MovieMainParams 0x3619810,
 *        HUD fps 0x2442310, HS rec setting normalize 0x1C364C8, item hide/remap 0x1C0F12C /
 *        0x1C10CD4 / 0x1C0DF90 / 0x1C10A34 / 0x1C10B34, SetMovieRecParam 100p override & guarded
 *        PCIe Gen2 UPM IPC (0x8092090C). Mode 10 stays 100% passive on ALL 100p hooks (native 50p,
 *        all 5 stock HS 4K bitrates 200M/150M/100M/75M/45M, standard Gen1 PCIe, restoring Gen1 when
 *        switching 9 -> 10!).
 *      - Mode 10 (S35 4K 3:2) ONLY: AP AF window send hook at 0x18B7C08 (BL 0x183C8E0) sets
 *        *(uint32_t *)(x2 + 0x270) = 1u (payload ptr x2 = [x29 + 0x78]) so CP cpActAfWindow skips
 *        its strict 16:9 assertion on 3:2 readout.
 *   4. Per-slot MR1..7 persistence (/setting/og_k32_100p.dat schema v2: uint8_t slot_mode[8]
 *      with backward-compatible v1 bitmask loader) + C1 bootloop guard + H1 post-CMD-0x4000 resync.
 *
 * Strict constraints:
 *   - Compiled with COMPILE_FLAGS_NOINL_OUT: 0 LSE, 0 RCPC, 0 FP/SIMD, 0 non-FP x29/w29, 0 .data, 0 relocs.
 */
#if defined(__clang__) && defined(__aarch64__)
#pragma clang attribute push (__attribute__((target("no-neon,no-fp-armv8,no-sha2,no-aes"))), apply_to = function)
#endif

#include "stage1c_util.h"
#include <stddef.h>
#include <stdint.h>

typedef uint32_t u32;
typedef uint64_t u64;
typedef int32_t  s32;
typedef int (*k32_pred_fn)(void);
typedef s32 (*k32_mpr_api_fn)(u32 op, uintptr_t a1, uintptr_t a2, uintptr_t a3);

#define OG_32K_100P             9u
#define OG_S35_4K_32            10u

#define K32_ALIAS               5658u
#define K32_RAW                 0x80000009u
#define K32_DISABLE_IDX         0xffefu
#define K32_TITLE_SID           0x0204e937u
#define K32_HELP_SID            0x0204e938u

#define S35_ALIAS               5659u
#define S35_RAW                 0x8000000au
#define S35_DISABLE_IDX         0xffeeu
#define S35_TITLE_SID           0x0204e939u
#define S35_HELP_SID            0x0204e93au

#define S35_ALIAS_FF_S4K        5638u
#define S35_ALIAS_FF_HS4K       5639u
#define S35_ALIAS_OG_4K         5641u
#define S35_ALIAS_OG_57K        5642u
#define S35_ALIAS_35K_HS_OG     5643u
#define S35_ALIAS_35K_S_OG      5644u
#define S35_ALIAS_35K_S_HD      5645u
#define S35_ALIAS_35K_HS_HD     5646u
#define S35_ALIAS_58K_4K        5650u
#define S35_ALIAS_58K_HD        5651u
#define S35_RAW_FF_S4K          0x70003504u
#define S35_RAW_FF_HS4K         0x60003504u
#define S35_APSC_ALIAS_OFF      0x027bu
#define S35_SETTLE_TICKS        7u   /* 7 * 20 ms = 140 ms async seq 0x3d74 settle */
#define S35_MAX_TICKS           25u  /* 25 * 20 ms = 500 ms bounded hard cap */

/* Covers stock + custom aliases (0..5661) AND SA07 libaf.so items (5900..6018) indexed by
 * MenuDB::init_cache (0x01c1ee10) / 0x01c1eb40 / 0x01c1fa78 / 0x01c1faf4 without overflowing
 * into neighboring PH[29] BSS (g_rt / g_sa07_af_bridge). */
#define K32_OPTION_CACHE_SLOTS  6032u

#define K32_MPR_OP_SET_MODE     0x4f01u
#define K32_MPR_OP_GET_STATE    0x4f02u
#define K32_UPM_QID_PCIE_SPEED  0x8092090Cu
#define K32_PERSIST_MAGIC       0x3132334Bu /* "K321" */
#define K32_PERSIST_SCHEMA_V1   1u
#define K32_PERSIST_SCHEMA_V2   2u

#define K32_SYS_OPENAT          56L
#define K32_SYS_CLOSE           57L
#define K32_SYS_READ            63L
#define K32_AT_FDCWD            (-100L)

#pragma GCC visibility push(hidden)
/* Stock A7M4 6.02 menu registration, UI notify, OSAL, dlsym & getters */
extern void k32_register_option(void *m, const void *a, const void *b);     /* 0x01cd0fe4 */
extern void k32_register_parent(void *m, const void *a, const void *b);     /* 0x01cd1934 */
extern void k32_register_secondary(void *m, const void *a, const void *b);  /* 0x01cd29f8 */
extern void k32_register_canonical(void *m, const void *a, const void *b);  /* 0x01cd2bec */
extern void k32_enqueue_movie_format(const void *msg);                      /* 0x024ef9bc */
extern void k32_enqueue_apsc(const void *msg);                              /* 0x024f1014 */
extern void k32_notify_prop(u32 prop_id);                                   /* 0x0256d4ec */
extern void k32_model_lock(u64 guard[2]);                                   /* 0x02ee71e8 */
extern void k32_model_unlock(u64 guard[2]);                                 /* 0x02ee6ec4 */
extern void k32_haita_flush(void);                                          /* 0x0252fc78 */
extern s32  k32_osal_valloc(u32 qid, void **msg, u32 sz, u32 tmo);          /* 0x01718130 */
extern s32  k32_osal_send(u32 qid, void *msg);                              /* 0x017169c0 */
extern s32  k32_osal_free(u32 qid, void *msg);                              /* 0x01718450 */
extern void *k32_plt_dlsym(void *handle, const char *sym);                  /* 0x017166a0 */

extern const volatile u32 *native_format_get(void);                         /* 0x028f3ee0 */
extern const volatile u32 *native_hs_frame_get(void);                       /* 0x028f3f58 */
extern void                native_hs_frame_set(u32 raw);                    /* 0x01ccb6bc */
extern const volatile u32 *native_frame_get(void);                          /* 0x028f3f80 */
extern const volatile u32 *native_si4k_frame_get(void);                     /* 0x028f3fd0 */
extern const volatile u32 *native_ntsc_get(void);                           /* 0x0290a420 */
extern const volatile u32 *native_proxy_get(void);                          /* 0x028f5218 */
extern const volatile u32 *native_apsc_get(void);                           /* 0x028f5290: 0=On(.act), 1=Auto, 2=Off */
extern const volatile u32 *native_apsc_set_get(void);                       /* 0x028f52a4: 0=On(.set), 1=Auto, 2=Off */
extern const volatile u32 *native_mr_slot_get(void);                        /* 0x028ea800 */
extern const volatile u32 *native_mr_sub_get(void);                         /* 0x028ea878 */
extern const volatile u32 *native_mr_save_sub_get(void);                    /* 0x028ea8a0 */
extern const volatile u32 *native_direct_rec_get(void);                     /* 0x028ede5c */

/* Mainline PH[26] / PH[27] bindings */
extern volatile uintptr_t  k32_rp_record_api_slot;                          /* 0x09310008 */
extern const volatile u32  r358_frontend_state[8];                          /* 0x093133a8 */
extern uint8_t             main_leaf_image[0xc0];                           /* PH[27] leaf_image */
extern k32_pred_fn         main_stock_disabled;                             /* PH[27] stock_disabled (137) */
extern k32_pred_fn         main_stock_disabled_hd;                          /* PH[27] stock_disabled_hd (138) */
extern k32_pred_fn         main_stock_disabled_hs4k;                        /* PH[27] stock_disabled_hs4k (136) */
extern k32_pred_fn         main_stock_disabled_sihd;                        /* PH[27] stock_disabled_sihd (140) */
extern void               *main_og_engine;                                  /* PH[27] native_menu.c engine ptr */
extern volatile u32        ad_phase;                                        /* PH[27] */
extern volatile u32        ad_applied_mode;                                 /* PH[27] */
extern volatile u32        ad_mr_loading;                                   /* PH[27] */
extern volatile u32        ad_need_cp_verify;                               /* PH[27] */
extern volatile u32        ad_mpr_standby;                                  /* PH[27] */
extern volatile u32        ad_rec_active;                                   /* PH[27] */
extern volatile u32        ad_writer_busy;                                  /* PH[27] */
extern volatile u32        ad_cp_tx_seq;                                    /* PH[27] */

extern int  og_movie_dial_active(void);
extern int  og_live_movie_active(void);
extern int  og_movie_or_still_menu_allowed(void);
extern int  og_sq_mode_active(void);
extern int  og_sq_ff_parked(void);
extern u32  og_movie_adapter_active_mode(void);
extern int  og_r358_ff_active(void);
extern int  og_r358_commit_ff(u32 alias);
extern void og_movie_adapter_before_stock_commit(u32 alias);
extern int  og_movie_adapter_busy(void);
extern int  ap_cdng_interlock_active(void);
extern void stock_apsc_commit(u32 alias);                                   /* 0x01cd2fd8 */
extern int  cdng_raw_mid34_locked(void);
extern u32  cdng_internal_commit_depth_get(void);
extern void cdng_sq_cancel_restore_for_user_commit(void);

extern int  orig_og_native_menu_install(const void *source, void *leaf_map, void *option_map,
                                        void *parent_map, void *secondary_map, void *canonical_map,
                                        const u32 *titles);
extern u32  orig_og_native_menu_get(void);
extern void orig_og_native_menu_set(u32 value);
extern int  og_native_menu_commit(u32 alias);
extern u32  orig_og_58k_wire_active(void);
extern void orig_og_58k_prepare_format_input(u32 *req);
extern int  orig_og_fps_lock_hs4k_active(void);
extern int  orig_og_proxy_menu_forbidden(void);
extern int  orig_og_apsc_forbidden(void);

/* Stage 1C peer chain targets */
typedef struct {
    u32 id;
    u32 mode1;
    u32 mode2;
    u32 sub1;
    u32 sub2;
} k32_load_req_t;

typedef struct {
    u32 id;
    u32 mr_slot;
} k32_save_req_t;

extern void log_profile_set_setting_load_hook(const k32_load_req_t *in, u32 *out);
extern void log_profile_set_setting_save_hook(const k32_save_req_t *in, u32 *out);
extern u32  log_profile_save_expand_mr_hook(void *self, u32 mr_num);
extern int  sq_custom_option_disabled_hook(u32 alias, u32 *out);
extern void sq_idle_tick_cleanup_hook(void);
extern void prev_k32_power_off_run(void *seq);
extern void prev_k32_power_on_run(void *seq);
extern void prev_k32_power_off_cancel_run(void *seq);

/* PH[28] displaced-prologue orig trampolines for PH[26] Fix A2/A3 hooks (+0 B PH[26]) */
extern u32  k32_og_rec_start_blocked_reason_orig(void);
extern int  k32_og_tick_is_idle_orig(void);
extern void k32_finish_switch_cycle_orig(int native_err, const void *obs);
extern void k32_fail_current_switch_orig(int native_err);
extern void k32_abort_active_phase_orig(int bump_context);
#pragma GCC visibility pop

/* Expanded option cache (0..6031, 6032 * 24 = 144,768 B) in PH[29] BSS — repoints RELA 0x5a12a28
 * so aliases 5658..6018 never overflow PH[27]'s 5656-entry og_native_option_cache! */
__attribute__((visibility("default")))
_Alignas(8) uint8_t k32_option_cache[K32_OPTION_CACHE_SLOTS * 24u];

/* Expanded 25-row MID 34 table in PH[29] BSS (23 mainline + 5658 3.2K 100p + 5659 S35 4K 3:2). */
_Alignas(8) static uint8_t k32_rows25[25u][0x80u];

typedef struct {
    u32 magic;
    u32 schema;   /* 1 */
    u32 mr_bits;  /* v1 bitmask: bit i == 1 -> OG_32K_100P (9) */
    u32 check;
} k32_persist_v1_t;

typedef struct {
    u32     magic;        /* K32_PERSIST_MAGIC ("K321") */
    u32     schema;       /* K32_PERSIST_SCHEMA_V2 (2u) */
    uint8_t slot_mode[8]; /* 0=off, 9=OG_32K_100P, 10=OG_S35_4K_32 */
    u32     check;        /* s1c_crc32 over bytes [0..15] */
} k32_persist_v2_t;

_Static_assert(sizeof(k32_persist_v1_t) == 16u, "k32_persist_v1_t must be 16 bytes");
_Static_assert(sizeof(k32_persist_v2_t) == 20u, "k32_persist_v2_t must be 20 bytes");

typedef struct {
    volatile u32 active_mode;      /* 0, OG_32K_100P (9), or OG_S35_4K_32 (10) */
    volatile u32 transition_mode;  /* 0, 9, or 10 while direct commit or pending promotion is in-flight */
    volatile u32 pending_mode;     /* 0, 9, or 10 while waiting for OG/4KFF -> HS 4K switch */
    volatile u32 pending_stale_ticks; /* idle non-HS4K/non-retired ticks before clearing orphaned pending_mode */
    volatile u32 resync_settle_ticks; /* bounded post-resync REC-block settle ticks (<= 25 = 500 ms) */
    volatile u32 resync_cp_seq;       /* snapshot of ad_cp_tx_seq before k32_resync_cp(1u) */
    volatile u32 resync_cp_seen;      /* 1 once ad_cp_tx_seq advanced after k32_resync_cp(1u) */
    volatile u32 staged_mode;      /* 0, 9, or 10 while MID 34 UI staged 0x80000009 / 0x8000000a */
    volatile u32 staged_age;
    volatile u32 persist_loaded;
    uint8_t      slot_mode[8];     /* saved intent (0/9/10) per Movie MR slot 0..7 */
    volatile u32 active_slot;      /* Movie slot index 0..7 for which active_mode was armed */
    volatile u32 pending_slot;     /* Movie slot index 0..7 for which pending_mode was armed */
    volatile u32 slot_override;    /* 1 when user changed mode temporarily on MR1..7 without MR save */
    volatile u32 override_slot;    /* MR slot 1..7 covered by slot_override */
    volatile u32 mr_pre_active;    /* 1 while inside port_og_mr_cp_pre -> CMD 0x4000 */
    volatile u32 mr_pre_want_mode; /* 0, 9, or 10 wanted by incoming MR slot in port_og_mr_cp_pre */
    volatile s32 mr_target_slot;   /* incoming MR slot index during port_og_mr_cp_pre */
    volatile u32 mr_pre_promoted;  /* 1 iff k32_prepare_format_input_hook pre-applied during mr_pre */
    volatile u32 resync_guard;     /* re-entrancy guard around k32_resync_cp(1u) */
    volatile u32 mpr_mode_sent;    /* last mode sent to libmpr.so (0, 9, or 10) */
    volatile u32 mpr_seq;
    volatile u32 pcie_gen2;        /* 1 while we boosted PCIe ch0 to Gen2 (mode 9 ONLY!) */
    volatile u32 suspended;        /* 1 during Warm Suspend / Power Off */
    volatile u32 pcie_ipc_count;   /* diagnostic counter */
    volatile u32 pcie_last_gen;    /* diagnostic last requested gen */
    volatile u32 mpr_set_count;    /* diagnostic counter */
    volatile u32 row_installed;    /* 1 once 24th & 25th rows installed */
    volatile uintptr_t cached_mpr_api;
} k32_state_t;

static k32_state_t g_k32;

/* 2-Stage Non-Blocking S35->Full-Frame Auto-Off Sequencer State (PH[29] BSS, 0 .data).
 * Option 1A (Movie/S&Q dial ONLY), Option 2A (manual APS-C = On .set==0 ONLY),
 * Uniform S35 4K 3:2 (5659). */
typedef struct {
    volatile u32 active;      /* [0] 1 while Stage 1 -> Stage 2 is armed */
    volatile u32 alias;       /* [1] target custom MID 34 alias */
    volatile u32 slot_tag;    /* [2] (mr_sub << 16) | mr_slot at Stage 1 arming */
    volatile u32 was_sq;      /* [3] og_sq_mode_active() snapshot at Stage 1 arming */
    volatile u32 wait_ticks;  /* [4] remaining 20 ms settle ticks for async seq 0x3d74 */
    volatile u32 max_ticks;   /* [5] bounded total elapsed ticks (hard cap S35_MAX_TICKS) */
    volatile u32 dispatching; /* [6] 1 during Stage 2 dispatch (gap-free REC lock & recursion guard) */
    volatile u32 apsc_bypass; /* [7] 1 strictly around our own stock_apsc_commit(0x27b) */
    volatile u32 diag_stage1; /* [8] diagnostic: Stage 1 arms */
    volatile u32 diag_stage2; /* [9] diagnostic: Stage 2 dispatches */
    volatile u32 diag_sync;   /* [10] diagnostic: Non-live Movie/S&Q sync auto-offs */
    volatile u32 diag_aborts; /* [11] diagnostic: aborts / timeouts / cancellations */
} s35_pending_t;

static s35_pending_t g_s35_pending;

/* Pure .rodata 28-byte synthetic meta block ([0x1b]==1) for s35_apsc_forced_meta_hook()
 * (0 .data, 0 relocs — fixes PH[26] read_raw_observation's buggy BL 0x028fc254 PRM 0x08cb check). */
static const uint8_t s35_forced_crop_meta[0x1cu] = {
    0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u,
    0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u,
    0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u,
    0u, 0u, 0u, 1u,
};

static long k32_sys4(long nr, long a0, long a1, long a2, long a3) {
    register long x8 __asm__("x8") = nr;
    register long x0 __asm__("x0") = a0;
    register long x1 __asm__("x1") = a1;
    register long x2 __asm__("x2") = a2;
    register long x3 __asm__("x3") = a3;
    __asm__ volatile("svc #0" : "+r"(x0) : "r"(x8), "r"(x1), "r"(x2), "r"(x3) : "memory");
    return x0;
}

static u32 k32_rd32(const void *p, size_t off) {
    return *(const u32 *)((const uint8_t *)p + off);
}

static void k32_wr32(void *p, size_t off, u32 v) {
    *(u32 *)((uint8_t *)p + off) = v;
}

static void k32_wrptr(void *p, size_t off, const void *v) {
    *(const void **)((uint8_t *)p + off) = v;
}

static u32 k32_mode_valid(u32 m) {
    return (m == OG_32K_100P || m == OG_S35_4K_32) ? 1u : 0u;
}

static u32 k32_alias_to_mode(u32 alias) {
    if (alias == K32_ALIAS) return OG_32K_100P;
    if (alias == S35_ALIAS) return OG_S35_4K_32;
    return 0u;
}

static u32 k32_raw_to_mode(u32 raw) {
    if (raw == K32_RAW) return OG_32K_100P;
    if (raw == S35_RAW) return OG_S35_4K_32;
    return 0u;
}

static u32 k32_mode_to_raw(u32 mode) {
    if (mode == OG_32K_100P)  return K32_RAW;
    if (mode == OG_S35_4K_32) return S35_RAW;
    return 0u;
}

static u32 k32_persist_v1_checksum(u32 mr_bits) {
    return (mr_bits ^ 0x5A32100Fu) * 0x01000193u;
}

static int k32_mr_slot_to_idx(u32 mr, u32 sub) {
    if (sub >= 5u && sub <= 8u)
        return (int)(sub - 1u); /* Movie Card M1..M4 -> [4..7] */
    if (sub != 0u)
        return -1;
    if (mr == 0u)
        return 0;
    if (mr >= 4u && mr <= 6u)
        return (int)(mr - 3u);  /* Movie Body 1..3 -> [1..3] */
    return -1;
}

static int k32_current_mr_slot_idx(void) {
    const volatile u32 *mr_p = native_mr_slot_get();
    const volatile u32 *sub_p = native_mr_sub_get();
    if (!mr_p || !sub_p)
        return 0;
    return k32_mr_slot_to_idx(*mr_p, *sub_p);
}

static void k32_ensure_persist_loaded(void) {
    if (__atomic_load_n(&g_k32.persist_loaded, __ATOMIC_ACQUIRE))
        return;
    static const char path[] = "/setting/og_k32_100p.dat";
    union {
        k32_persist_v1_t v1;
        k32_persist_v2_t v2;
    } f;
    s1c_memzero(&f, sizeof(f));
    long fd = k32_sys4(K32_SYS_OPENAT, K32_AT_FDCWD, (long)path, 0L, 0L);
    if (fd >= 0L) {
        long n = k32_sys4(K32_SYS_READ, fd, (long)&f, (long)sizeof(f), 0L);
        (void)k32_sys4(K32_SYS_CLOSE, fd, 0L, 0L, 0L);
        if (n == (long)sizeof(k32_persist_v2_t) &&
            f.v2.magic == K32_PERSIST_MAGIC &&
            f.v2.schema == K32_PERSIST_SCHEMA_V2 &&
            f.v2.check == s1c_crc32((const uint8_t *)&f.v2, 16u)) {
            for (u32 i = 0u; i < 8u; ++i) {
                u32 m = f.v2.slot_mode[i];
                __atomic_store_n(&g_k32.slot_mode[i], k32_mode_valid(m) ? (uint8_t)m : 0u, __ATOMIC_RELEASE);
            }
        } else if (n == (long)sizeof(k32_persist_v1_t) &&
                   f.v1.magic == K32_PERSIST_MAGIC &&
                   f.v1.schema == K32_PERSIST_SCHEMA_V1 &&
                   f.v1.check == k32_persist_v1_checksum(f.v1.mr_bits)) {
            for (u32 i = 0u; i < 8u; ++i) {
                uint8_t m = ((f.v1.mr_bits >> i) & 1u) ? (uint8_t)OG_32K_100P : 0u;
                __atomic_store_n(&g_k32.slot_mode[i], m, __ATOMIC_RELEASE);
            }
        }
    }
    __atomic_store_n(&g_k32.persist_loaded, 1u, __ATOMIC_RELEASE);
}

static void k32_save_persist(void) {
    static const char tmp_path[] = "/setting/og_k32_100p.tmp";
    static const char dst_path[] = "/setting/og_k32_100p.dat";
    static const char sync_dir[] = "/setting";
    k32_persist_v2_t f;
    f.magic = K32_PERSIST_MAGIC;
    f.schema = K32_PERSIST_SCHEMA_V2;
    for (u32 i = 0u; i < 8u; ++i) {
        u32 m = __atomic_load_n(&g_k32.slot_mode[i], __ATOMIC_ACQUIRE);
        f.slot_mode[i] = k32_mode_valid(m) ? (uint8_t)m : 0u;
    }
    f.check = s1c_crc32((const uint8_t *)&f, 16u);
    (void)s1c_write_atomic_vfs(tmp_path, dst_path, sync_dir, &f, sizeof(f), 0644L);
}

static u32 k32_slot_mode(int slot) {
    k32_ensure_persist_loaded();
    if (slot < 0 || slot >= 8)
        return 0u;
    u32 m = __atomic_load_n(&g_k32.slot_mode[slot], __ATOMIC_ACQUIRE);
    return k32_mode_valid(m) ? m : 0u;
}

static u32 k32_slot_wants_auto_promote(int slot) {
    if (slot < 0 || slot >= 8)
        return 0u;
    if (__atomic_load_n(&g_k32.slot_override, __ATOMIC_ACQUIRE) &&
        (int)__atomic_load_n(&g_k32.override_slot, __ATOMIC_ACQUIRE) == slot)
        return 0u;
    return k32_slot_mode(slot);
}

static u32 k32_slot_saved_mode(void) {
    return k32_slot_wants_auto_promote(k32_current_mr_slot_idx());
}

/* Persist the FULL slot_mode[0..7] table (ALL Movie slots 0..7) whenever any slot changes. */
static void k32_persist_slot_mode(int slot, u32 mode) {
    k32_ensure_persist_loaded();
    if (slot < 0 || slot >= 8)
        return;
    uint8_t clean = k32_mode_valid(mode) ? (uint8_t)mode : 0u;
    uint8_t cur = __atomic_load_n(&g_k32.slot_mode[slot], __ATOMIC_ACQUIRE);
    __atomic_store_n(&g_k32.slot_mode[slot], clean, __ATOMIC_RELEASE);
    if (clean != cur)
        k32_save_persist();
}

static void k32_set_slot_saved(u32 mode) {
    k32_ensure_persist_loaded();
    int slot = k32_current_mr_slot_idx();
    if (slot < 0 || slot >= 8)
        return;
    u32 clean = k32_mode_valid(mode) ? mode : 0u;
    if (slot == 0) {
        __atomic_store_n(&g_k32.slot_override, 0u, __ATOMIC_RELEASE);
        k32_persist_slot_mode(0, clean);
        return;
    }
    /* MR1..7 runtime menu changes remain temporary until explicit Memory Recall Save
     * (k32_set_setting_save_hook / k32_save_expand_mr_hook). When temporarily changing away
     * from a saved MR slot mode, arm slot_override so SetMovieRecParam won't re-promote
     * during this visit while preserving the saved MR mode on disk. */
    if (clean == k32_slot_mode(slot)) {
        __atomic_store_n(&g_k32.slot_override, 0u, __ATOMIC_RELEASE);
    } else {
        __atomic_store_n(&g_k32.override_slot, (u32)slot, __ATOMIC_RELEASE);
        __atomic_store_n(&g_k32.slot_override, 1u, __ATOMIC_RELEASE);
    }
}

/* =========================================================================
 * Core State & Hardware Predicates (PAL-only, Proxy OFF, Normal Movie only)
 * ========================================================================= */
static u32 k32_is_pal(void) {
    const volatile u32 *p = native_ntsc_get();
    return (p && *p != 0u) ? 1u : 0u; /* 0=NTSC, 1=PAL */
}

static u32 k32_is_proxy_off(void) {
    const volatile u32 *p = native_proxy_get();
    return (p && *p == 1u) ? 1u : 0u; /* 0=ON, 1=OFF */
}

static inline u32 k32_is_direct_rec(void) {
    const volatile u32 *drec = native_direct_rec_get();
    return (drec && *drec == 0u) ? 1u : 0u;
}

/* Pure lock-free manual APS-C=ON check (matches direct_rec_4kff_ap.c:270-275 & r359/ap_ack.c:579):
 * PRM 0x05aa: 0=On, 1=Auto, 2=Off. Manual On sets BOTH .act==0 and .set==0; Sony's forced 4K 50p
 * Haita crop sets .act==0 while .set remains 1 (Auto) or 2 (Off), so forced 50p stays allowed! */
static inline u32 k32_manual_apsc_on(void) {
    const volatile u32 *act = native_apsc_get();
    const volatile u32 *set = native_apsc_set_get();
    return (act && *act == 0u && set && *set == 0u) ? 1u : 0u;
}

/* Option 2A direct manual APS-C/S35=On check via PRM 0x05aa .set (0x028f52a4 -> 0x07fec920):
 * 0=On (manual), 1=Auto (incl. Auto+APS-C lens, untouched!), 2=Off.
 * NEVER touches buggy native_apsc_disabled_get (0x028fc254, PRM 0x08cb)! */
static inline u32 s35_apsc_set_on(void) {
    const volatile u32 *set = native_apsc_set_get();
    return (set && *set == 0u) ? 1u : 0u;
}

/* Option 1A + Option 2A menu gate:
 * - Movie / S&Q dial (og_movie_dial_active() != 0, incl. Movie/S&Q Playback/USB):
 *   un-gray all 12 custom MID 34 formats even when manual APS-C = On (.set == 0).
 * - Still Photo dial (og_movie_dial_active() == 0):
 *   keep all 12 custom formats grayed out while Still APS-C = On (.set == 0)! */
static u32 s35_apsc_blocks_menu(void) {
    if (!s35_apsc_set_on())
        return 0u;
    return og_movie_dial_active() ? 0u : 1u;
}

/* Replaces buggy BL 0x028fc254 (PRM 0x08cb) inside PH[26] read_raw_observation():
 * Returns non-NULL [0x1b]==1 iff user .set != 0 (Auto/Off -> forced 4K 50/60p crop in BOTH
 * Normal Movie & True S&Q), and NULL iff .set == 0 (manual APS-C=On -> OG_READOUT_CROP). */
__attribute__((visibility("default")))
const uint8_t *s35_apsc_forced_meta_hook(void) {
    const volatile u32 *set = native_apsc_set_get();
    if (!set || *set == 0u)
        return (const uint8_t *)0;
    return s35_forced_crop_meta;
}

static u32 s35_custom_alias_to_raw(u32 alias) {
    if (alias == S35_ALIAS_FF_S4K)
        return S35_RAW_FF_S4K;
    if (alias == S35_ALIAS_FF_HS4K)
        return S35_RAW_FF_HS4K;
    if (alias >= S35_ALIAS_OG_4K && alias <= S35_ALIAS_35K_HS_HD)
        return 0x80000001u + (alias - S35_ALIAS_OG_4K);
    if (alias == S35_ALIAS_58K_4K)
        return 0x80000007u;
    if (alias == S35_ALIAS_58K_HD)
        return 0x80000008u;
    if (alias == K32_ALIAS)
        return K32_RAW;
    if (alias == S35_ALIAS)
        return S35_RAW;
    return 0u;
}

static u32 s35_current_slot_tag(void) {
    const volatile u32 *mr_p = native_mr_slot_get();
    const volatile u32 *sub_p = native_mr_sub_get();
    if (!mr_p || !sub_p)
        return 0u;
    return ((*sub_p & 0xffffu) << 16) | (*mr_p & 0xffffu);
}

static void s35_pending_clear(u32 count_abort) {
    u32 was = __atomic_exchange_n(&g_s35_pending.active, 0u, __ATOMIC_ACQ_REL);
    __atomic_store_n(&g_s35_pending.alias, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&g_s35_pending.wait_ticks, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&g_s35_pending.max_ticks, 0u, __ATOMIC_RELEASE);
    if (was && count_abort)
        __atomic_fetch_add(&g_s35_pending.diag_aborts, 1u, __ATOMIC_ACQ_REL);
}

static void s35_commit_apsc_off(void) {
    __atomic_add_fetch(&g_s35_pending.apsc_bypass, 1u, __ATOMIC_ACQ_REL);
    stock_apsc_commit(S35_APSC_ALIAS_OFF);
    __atomic_sub_fetch(&g_s35_pending.apsc_bypass, 1u, __ATOMIC_ACQ_REL);
}

static u32 k32_is_normal_live_movie(void) {
    return (og_live_movie_active() && !og_sq_mode_active()) ? 1u : 0u;
}

static u32 k32_carrier_ok(void) {
    if (!k32_is_pal() || !k32_is_proxy_off())
        return 0u;
    if (ap_cdng_interlock_active() || og_r358_ff_active() || k32_manual_apsc_on())
        return 0u;
    if (__atomic_load_n(&ad_applied_mode, __ATOMIC_ACQUIRE) != 0u)
        return 0u;
    const volatile u32 *fmt = native_format_get();
    const volatile u32 *hs  = native_hs_frame_get();
    if (!fmt || *fmt != 6u)
        return 0u;
    if (hs && *hs != 1u)
        return 0u;
    return 1u;
}

/* Returns OG_32K_100P (9u), OG_S35_4K_32 (10u), or 0u when neither is live-active. */
__attribute__((visibility("default")))
u32 k32_live_active_mode(void) {
    u32 m = __atomic_load_n(&g_k32.active_mode, __ATOMIC_ACQUIRE);
    if (!k32_mode_valid(m))
        return 0u;
    if (!k32_is_normal_live_movie())
        return 0u;
    if (__atomic_load_n(&g_k32.mr_pre_active, __ATOMIC_ACQUIRE)) {
        if (__atomic_load_n(&g_k32.mr_pre_want_mode, __ATOMIC_ACQUIRE) != m)
            return 0u;
        if (ap_cdng_interlock_active() || og_r358_ff_active() ||
            __atomic_load_n(&ad_applied_mode, __ATOMIC_ACQUIRE) != 0u)
            return 0u;
        return m;
    }
    int slot = k32_current_mr_slot_idx();
    if (slot < 0 || (u32)slot != __atomic_load_n(&g_k32.active_slot, __ATOMIC_ACQUIRE))
        return 0u;
    return k32_carrier_ok() ? m : 0u;
}

/* Strictly 1u ONLY for 3.2K 100p (mode 9) so ALL 100p-only HUD/menu/RecSetting hooks stay
 * 100% passive on S35 4K 3:2 (mode 10)! */
__attribute__((visibility("default")))
u32 k32_is_live_active(void) {
    return (k32_live_active_mode() == OG_32K_100P) ? 1u : 0u;
}

/* Returns deferred mode (9u or 10u) outside live Normal Movie (Still/Playback), else 0u. */
__attribute__((visibility("default")))
u32 k32_deferred_active_mode(void) {
    if (k32_is_normal_live_movie())
        return 0u;
    if (!og_movie_or_still_menu_allowed() || og_sq_mode_active())
        return 0u;
    u32 saved = k32_slot_saved_mode();
    if (!k32_mode_valid(saved))
        return 0u;
    return k32_carrier_ok() ? saved : 0u;
}

/* Exported for cdng_menu_hooks.c: returns 0u, 9u (3.2K 100p), or 10u (S35 4K 3:2). */
__attribute__((visibility("default")))
u32 k32_is_deferred_active(void) {
    return k32_deferred_active_mode();
}

static u32 k32_active_or_deferred_mode(void) {
    u32 m = k32_live_active_mode();
    if (m)
        return m;
    m = __atomic_load_n(&g_k32.transition_mode, __ATOMIC_ACQUIRE);
    if (k32_mode_valid(m))
        return m;
    m = __atomic_load_n(&g_k32.pending_mode, __ATOMIC_ACQUIRE);
    if (k32_mode_valid(m))
        return m;
    return k32_deferred_active_mode();
}

/* =========================================================================
 * libmpr.so RPC (OG_MPR_OP_SET_MODE = 0x4f01, mode = 9 | 10 | 0) & Guarded PCIe Gen2
 * ========================================================================= */
static k32_mpr_api_fn k32_resolve_mpr_api(void) {
    uintptr_t p = __atomic_load_n(&k32_rp_record_api_slot, __ATOMIC_ACQUIRE);
    if (p)
        return (k32_mpr_api_fn)p;
    p = __atomic_load_n(&g_k32.cached_mpr_api, __ATOMIC_ACQUIRE);
    if (p)
        return (k32_mpr_api_fn)p;
    static const char sym[] = "codex_mpr_3504_record_v1_1416";
    void *fn = k32_plt_dlsym((void *)0, sym);
    if (fn) {
        __atomic_store_n(&g_k32.cached_mpr_api, (uintptr_t)fn, __ATOMIC_RELEASE);
        return (k32_mpr_api_fn)fn;
    }
    return (k32_mpr_api_fn)0;
}

static u32 k32_mpr_set_mode(u32 mode) {
    k32_mpr_api_fn api = k32_resolve_mpr_api();
    if (!api)
        return 0u;
    u32 seq = __atomic_add_fetch(&g_k32.mpr_seq, 1u, __ATOMIC_ACQ_REL);
    s32 rc = api(K32_MPR_OP_SET_MODE, (uintptr_t)mode, (uintptr_t)1u /* PAL */, (uintptr_t)seq);
    if (rc == 1) {
        __atomic_store_n(&g_k32.mpr_mode_sent, mode, __ATOMIC_RELEASE);
        __atomic_fetch_add(&g_k32.mpr_set_count, 1u, __ATOMIC_ACQ_REL);
        return 1u;
    }
    return 0u;
}

/* Query live libmpr state via OG_MPR_OP_GET_STATE (0x4f02) so any intermediate
 * clear_stale_fw_if_needed() clobber back to 0 self-heals 100% before VIDEO_ENC_OPEN! */
static void k32_mpr_ensure_mode(u32 wm) {
    k32_mpr_api_fn api = k32_resolve_mpr_api();
    if (!api)
        return;
    if (__atomic_load_n(&g_k32.mpr_mode_sent, __ATOMIC_ACQUIRE) != wm ||
        api(K32_MPR_OP_GET_STATE, 0u, 0u, 0u) != (s32)wm) {
        (void)k32_mpr_set_mode(wm);
    }
}

/* Guarded PCIe Gen2 UPM IPC (0x8092090C — mode 9 ONLY):
 *   - NEVER fires while suspended (g_k32.suspended != 0)
 *   - NEVER fires while RAW Video USB SSD interlock is active (RAW needs Gen3!)
 *   - NEVER drops to Gen1 outside live Normal Movie (Photo mode is natively Gen3!) */
static void k32_set_pcie_gen(u32 gen) {
    if (__atomic_load_n(&g_k32.suspended, __ATOMIC_ACQUIRE))
        return;
    if (ap_cdng_interlock_active())
        return;
    void *msg = (void *)0;
    if (k32_osal_valloc(K32_UPM_QID_PCIE_SPEED, &msg, 4u, 1u) != 0 || !msg)
        return;
    *(volatile u32 *)msg = gen;
    if (k32_osal_send(K32_UPM_QID_PCIE_SPEED, msg) != 0) {
        (void)k32_osal_free(K32_UPM_QID_PCIE_SPEED, msg);
        return;
    }
    __atomic_store_n(&g_k32.pcie_last_gen, gen, __ATOMIC_RELEASE);
    __atomic_fetch_add(&g_k32.pcie_ipc_count, 1u, __ATOMIC_ACQ_REL);
}

static void k32_resync_cp(u32 force_format) {
    u32 msg[4];
    msg[0] = 0x71u;
    msg[1] = 1u;
    msg[2] = 0u;
    msg[3] = 0u;
    k32_enqueue_apsc(msg);
    if (force_format) {
        msg[0] = 0xF3u;
        k32_enqueue_movie_format(msg);
    }
}

static void k32_notify_ui(u32 prop_id) {
    u64 guard[2] = { 0u, 0u };
    k32_model_lock(guard);
    k32_notify_prop(prop_id);
    k32_model_unlock(guard);
}

static void k32_retire(u32 clear_saved) {
    u32 was_active = __atomic_exchange_n(&g_k32.active_mode, 0u, __ATOMIC_ACQ_REL);
    __atomic_store_n(&g_k32.transition_mode, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&g_k32.pending_mode, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&g_k32.pending_stale_ticks, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&g_k32.resync_settle_ticks, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&g_k32.resync_cp_seen, 0u, __ATOMIC_RELEASE);
    if (clear_saved)
        k32_set_slot_saved(0u);
    if (__atomic_load_n(&g_k32.mpr_mode_sent, __ATOMIC_ACQUIRE) != 0u)
        (void)k32_mpr_set_mode(0u);
    if (was_active) {
        k32_notify_ui(1327u); /* PRM 0x52f HS frame rate */
        k32_notify_ui(1335u); /* PRM 0x537 HS rec setting */
    }
}

/* Lock-free wire query matching og_58k_wire_active() contract.
 * Returns OG_32K_100P (9u -> 0xAC) or OG_S35_4K_32 (10u -> 0xAB), else 0u. */
__attribute__((visibility("default")))
u32 k32_wire_active(void) {
    if (!k32_is_normal_live_movie())
        return 0u;
    if (!k32_is_pal() || !k32_is_proxy_off())
        return 0u;
    if (ap_cdng_interlock_active() || og_r358_ff_active())
        return 0u;
    if (__atomic_load_n(&ad_applied_mode, __ATOMIC_ACQUIRE) != 0u)
        return 0u;
    u32 phase = __atomic_load_n(&ad_phase, __ATOMIC_ACQUIRE);
    if (phase == 1u || phase == 2u) /* AD_WAIT_HD_SEQ / AD_WAIT_HD_SETTLE */
        return 0u;
    if (__atomic_load_n(&g_k32.mr_pre_active, __ATOMIC_ACQUIRE)) {
        u32 want = __atomic_load_n(&g_k32.mr_pre_want_mode, __ATOMIC_ACQUIRE);
        if (!k32_mode_valid(want))
            return 0u;
        return (__atomic_load_n(&g_k32.active_mode, __ATOMIC_ACQUIRE) == want) ? want : 0u;
    }
    if (k32_manual_apsc_on())
        return 0u;
    int slot = k32_current_mr_slot_idx();
    if (slot < 0)
        return 0u;
    u32 trans = __atomic_load_n(&g_k32.transition_mode, __ATOMIC_ACQUIRE);
    if (k32_mode_valid(trans))
        return trans;
    u32 active = __atomic_load_n(&g_k32.active_mode, __ATOMIC_ACQUIRE);
    if (k32_mode_valid(active) && (u32)slot != __atomic_load_n(&g_k32.active_slot, __ATOMIC_ACQUIRE))
        active = 0u;
    if (!k32_mode_valid(active)) {
        if (phase == 0u && !__atomic_load_n(&ad_mr_loading, __ATOMIC_ACQUIRE) &&
            (__atomic_load_n(&ad_need_cp_verify, __ATOMIC_ACQUIRE) || k32_is_direct_rec())) {
            u32 want = k32_slot_wants_auto_promote(slot);
            if (k32_mode_valid(want)) {
                const volatile u32 *fmt = native_format_get();
                const volatile u32 *hs  = native_hs_frame_get();
                if (fmt && *fmt == 6u && (!hs || *hs == 1u))
                    return want;
            }
        }
        return 0u;
    }
    const volatile u32 *fmt = native_format_get();
    const volatile u32 *hs  = native_hs_frame_get();
    if (!fmt || *fmt != 6u)
        return 0u;
    if (hs && *hs != 1u)
        return 0u;
    return active;
}

/* Chained at PH[26] port_58k_format_input -> BL og_58k_prepare_format_input:
 * Promotes saved 3.2K 100p (9) or S35 4K 3:2 (10) synchronously on cold boot / STR /
 * Photo->Movie / Playback->Movie / MR-load pre-apply (port_og_mr_cp_pre) so CMD 0x4000
 * carries req[3]=21 (100p) + 0xAC OR req[3]=18 (50p) + 0xAB on the very first pass,
 * and immediately disarms on slot changes to unrelated slots. */
__attribute__((visibility("default")))
void k32_prepare_format_input_hook(u32 *req) {
    u32 in_mr_pre = __atomic_load_n(&g_k32.mr_pre_active, __ATOMIC_ACQUIRE);
    if (!in_mr_pre &&
        __atomic_load_n(&g_k32.transition_mode, __ATOMIC_ACQUIRE) == 0u &&
        __atomic_load_n(&g_k32.active_mode, __ATOMIC_ACQUIRE) != 0u) {
        int cur = k32_current_mr_slot_idx();
        if (cur < 0 || (u32)cur != __atomic_load_n(&g_k32.active_slot, __ATOMIC_ACQUIRE)) {
            if (!__atomic_load_n(&ad_rec_active, __ATOMIC_ACQUIRE) &&
                !__atomic_load_n(&ad_writer_busy, __ATOMIC_ACQUIRE)) {
                k32_retire(0u);
                __atomic_store_n(&g_k32.slot_override, 0u, __ATOMIC_RELEASE);
            }
        } else if (!k32_is_normal_live_movie() &&
                   !__atomic_load_n(&ad_rec_active, __ATOMIC_ACQUIRE) &&
                   !__atomic_load_n(&ad_writer_busy, __ATOMIC_ACQUIRE)) {
            k32_retire(0u);
        }
    }
    if (req && k32_is_normal_live_movie() && k32_is_pal() && k32_is_proxy_off() &&
        !ap_cdng_interlock_active() && !og_r358_ff_active() &&
        __atomic_load_n(&ad_applied_mode, __ATOMIC_ACQUIRE) == 0u &&
        __atomic_load_n(&ad_phase, __ATOMIC_ACQUIRE) == 0u) {
        if (in_mr_pre) {
            int tgt = (int)__atomic_load_n(&g_k32.mr_target_slot, __ATOMIC_ACQUIRE);
            u32 want = __atomic_load_n(&g_k32.mr_pre_want_mode, __ATOMIC_ACQUIRE);
            if (k32_mode_valid(want) && tgt >= 0) {
                if (__atomic_load_n(&g_k32.active_mode, __ATOMIC_ACQUIRE) != want) {
                    if (k32_mpr_set_mode(want)) {
                        __atomic_store_n(&g_k32.active_slot, (u32)tgt, __ATOMIC_RELEASE);
                        __atomic_store_n(&g_k32.active_mode, want, __ATOMIC_RELEASE);
                        __atomic_store_n(&g_k32.mr_pre_promoted, 1u, __ATOMIC_RELEASE);
                        __atomic_store_n(&ad_need_cp_verify, 0u, __ATOMIC_RELEASE);
                    }
                } else {
                    __atomic_store_n(&g_k32.active_slot, (u32)tgt, __ATOMIC_RELEASE);
                    __atomic_store_n(&g_k32.mr_pre_promoted, 1u, __ATOMIC_RELEASE);
                }
            }
        } else {
            int slot = k32_current_mr_slot_idx();
            u32 want = k32_slot_wants_auto_promote(slot);
            if (!__atomic_load_n(&ad_mr_loading, __ATOMIC_ACQUIRE) &&
                __atomic_load_n(&g_k32.active_mode, __ATOMIC_ACQUIRE) == 0u &&
                (__atomic_load_n(&ad_need_cp_verify, __ATOMIC_ACQUIRE) || k32_is_direct_rec()) &&
                k32_mode_valid(want) && k32_carrier_ok()) {
                if (k32_mpr_set_mode(want)) {
                    __atomic_store_n(&g_k32.active_slot, (u32)slot, __ATOMIC_RELEASE);
                    __atomic_store_n(&g_k32.active_mode, want, __ATOMIC_RELEASE);
                    __atomic_store_n(&ad_need_cp_verify, 0u, __ATOMIC_RELEASE);
                }
            }
        }
    }
    u32 wm = req ? k32_wire_active() : 0u;
    if (k32_mode_valid(wm)) {
        req[1] = 4u;                              /* 4K size -> CP message[8]=3 */
        req[2] = 2u;                              /* HEVC/HS codec family */
        req[3] = (wm == OG_32K_100P) ? 21u : 18u; /* 21=100p (3.2K 100p), 18=PAL 50p (S35 4K 3:2) */
        req[4] = 1u;
        req[5] = 0u;
        req[6] = 0x4c4c4655u;                     /* "FULL" wire marker */
        req[7] = 0u;                              /* 10-bit DCE50% YC from CP */
        return;
    }
    orig_og_58k_prepare_format_input(req);
}

/* Chained at port_58k_apsc_wire & port_58k_frame_size_wire BL og_58k_wire_active:
 * Forces Full Frame (APS-C=2, frame_size=0) on CP wire for BOTH mode 9 & mode 10! */
__attribute__((visibility("default")))
u32 k32_or_58k_wire_active_hook(void) {
    u32 wm = k32_wire_active();
    if (k32_mode_valid(wm))
        return wm;
    return orig_og_58k_wire_active();
}

static void k32_maybe_restore_pcie_gen1(void) {
    if (!__atomic_exchange_n(&g_k32.pcie_gen2, 0u, __ATOMIC_ACQ_REL))
        return;
    /* L2 fix: restore PCIe Gen1 for ALL Movie formats (fmt 6..10 incl. XAVC S/S-I HD 8/10
     * AND when switching 9 -> 10 on fmt=6!), while NEVER touching PCIe in Photo (!movie -> Gen3),
     * Photo Direct REC (drec==0), RAW USB SSD (Gen3), or Warm Suspend! */
    const volatile u32 *fmt = native_format_get();
    u32 movie_ok = (!k32_is_direct_rec() && og_live_movie_active()) ? 1u : 0u;
    if (movie_ok && fmt && (*fmt >= 6u && *fmt <= 10u) &&
        !__atomic_load_n(&g_k32.suspended, __ATOMIC_ACQUIRE) &&
        !ap_cdng_interlock_active()) {
        k32_set_pcie_gen(1u);
    }
}

/* Chained BEFORE port_mpr_set_movie_param_1/2 (0x361E568 & 0x361E65C):
 *   - Mode 9 (3.2K 100p): patches rec_param +0x180=8 (100p) & +0x17C=46/22 (280M/200M),
 *     boosts PCIe to Gen2, and forces H1 k32_resync_cp(1u) on post-CMD 0x4000 promotion.
 *   - Mode 10 (S35 4K 3:2): ZERO 100p rec_param overrides, ZERO PCIe Gen2 boost (restores Gen1
 *     if leaving mode 9 -> 10!), keeps libmpr mode=10, and forces H1 k32_resync_cp(1u) on promotion.
 *   - Mode 0: retires any stale active mode (guarded on !ad_rec_active && !ad_writer_busy) and
 *     restores PCIe Gen1 across all Movie formats 6..10 (never in Still or Photo Direct REC). */
__attribute__((visibility("default")))
void k32_before_set_movie_rec_param(uint8_t *rec_param) {
    u32 live_movie = k32_is_normal_live_movie();
    u32 drec_pre_cmd = (k32_is_direct_rec() &&
                        !__atomic_load_n(&ad_mpr_standby, __ATOMIC_ACQUIRE)) ? 1u : 0u;
    int cur_slot = k32_current_mr_slot_idx();
    if (!__atomic_load_n(&g_k32.mr_pre_active, __ATOMIC_ACQUIRE) &&
        __atomic_load_n(&g_k32.transition_mode, __ATOMIC_ACQUIRE) == 0u &&
        __atomic_load_n(&g_k32.active_mode, __ATOMIC_ACQUIRE) != 0u) {
        if (cur_slot < 0 || (u32)cur_slot != __atomic_load_n(&g_k32.active_slot, __ATOMIC_ACQUIRE)) {
            if (!__atomic_load_n(&ad_rec_active, __ATOMIC_ACQUIRE) &&
                !__atomic_load_n(&ad_writer_busy, __ATOMIC_ACQUIRE)) {
                k32_retire(0u);
                __atomic_store_n(&g_k32.slot_override, 0u, __ATOMIC_RELEASE);
            }
        }
    }

    u32 promoted_here = 0u;
    if (live_movie && !drec_pre_cmd &&
        __atomic_load_n(&g_k32.active_mode, __ATOMIC_ACQUIRE) == 0u &&
        __atomic_load_n(&g_k32.transition_mode, __ATOMIC_ACQUIRE) == 0u &&
        __atomic_load_n(&ad_phase, __ATOMIC_ACQUIRE) == 0u &&
        !__atomic_load_n(&ad_mr_loading, __ATOMIC_ACQUIRE) &&
        k32_carrier_ok()) {
        u32 want = k32_slot_wants_auto_promote(cur_slot);
        if (k32_mode_valid(want) && k32_mpr_set_mode(want)) {
            __atomic_store_n(&g_k32.active_slot, (u32)cur_slot, __ATOMIC_RELEASE);
            __atomic_store_n(&g_k32.active_mode, want, __ATOMIC_RELEASE);
            promoted_here = 1u;
        }
    }

    /* Pre-CMD-0x4000 Direct REC SetMovieRecParam #1 (active_mode still 0 and ad_mpr_standby == 0):
     * defer cleanly to k32_prepare_format_input_hook() 57 ms later so we never send premature
     * H1 k32_resync_cp(1u), libmpr mode, or Still-teardown PCIe Gen2! */
    if (drec_pre_cmd &&
        __atomic_load_n(&g_k32.active_mode, __ATOMIC_ACQUIRE) == 0u &&
        __atomic_load_n(&g_k32.transition_mode, __ATOMIC_ACQUIRE) == 0u) {
        return;
    }

    u32 wm = k32_wire_active();
    if (wm == OG_32K_100P) {
        k32_mpr_ensure_mode(OG_32K_100P);
        if (rec_param) {
            u32 comb = *(const u32 *)(rec_param + 0x178u);
            if (comb == 5u || comb == 7u) {
                *(u32 *)(rec_param + 0x180u) = 8u;                      /* 100.0000 fps */
                *(u32 *)(rec_param + 0x17cu) = (comb == 7u) ? 46u : 22u;/* 280M 4:2:2 / 200M 4:2:0 */
                if (rec_param[0x1a6u] != 0u)
                    *(u32 *)(rec_param + 0x1b0u) = 8u;                  /* defensive proxy 100p */
            }
            if (!__atomic_load_n(&g_k32.suspended, __ATOMIC_ACQUIRE) && !ap_cdng_interlock_active()) {
                k32_set_pcie_gen(2u);
                __atomic_store_n(&g_k32.pcie_gen2, 1u, __ATOMIC_RELEASE);
            }
        }
        /* H1 fix: whenever active_mode promoted 0 -> 9 post-CMD 0x4000, force CP 0x71 + 0xF3 resync. */
        if (promoted_here && __atomic_exchange_n(&g_k32.resync_guard, 1u, __ATOMIC_ACQ_REL) == 0u) {
            k32_resync_cp(1u);
            __atomic_store_n(&g_k32.resync_guard, 0u, __ATOMIC_RELEASE);
        }
        return;
    }

    if (wm == OG_S35_4K_32) {
        k32_mpr_ensure_mode(OG_S35_4K_32);
        /* S35 4K 3:2 runs at real PAL 50p on standard Gen1 PCIe: restore Gen1 if leaving mode 9 -> 10! */
        k32_maybe_restore_pcie_gen1();
        /* H1 fix: whenever active_mode promoted 0 -> 10 post-CMD 0x4000, force CP 0x71 + 0xF3 resync. */
        if (promoted_here && __atomic_exchange_n(&g_k32.resync_guard, 1u, __ATOMIC_ACQ_REL) == 0u) {
            k32_resync_cp(1u);
            __atomic_store_n(&g_k32.resync_guard, 0u, __ATOMIC_RELEASE);
        }
        return;
    }

    if (__atomic_load_n(&g_k32.active_mode, __ATOMIC_ACQUIRE) != 0u &&
        !__atomic_load_n(&ad_rec_active, __ATOMIC_ACQUIRE) &&
        !__atomic_load_n(&ad_writer_busy, __ATOMIC_ACQUIRE)) {
        k32_retire(0u);
    }
    k32_maybe_restore_pcie_gen1();
}

/* =========================================================================
 * MR Load / Pre-Apply / Save Hooks (M <-> Body MR1..3 <-> Card M1..M4)
 * ========================================================================= */
__attribute__((visibility("default")))
void k32_mr_cp_pre_begin(const uint8_t *ctx) {
    if (!ctx)
        return;
    u32 mode1 = *(const volatile u32 *)(ctx + 0xf77cu);
    u32 mode2 = *(const volatile u32 *)(ctx + 0xf780u);
    u32 sub1  = *(const volatile u32 *)(ctx + 0xf788u);
    u32 sub2  = *(const volatile u32 *)(ctx + 0xf78cu);
    if (mode1 == mode2 && sub1 == sub2)
        return;
    s35_pending_clear(1u);
    u32 in_fmt = *(const volatile u32 *)(ctx + 0xfa64u);
    k32_ensure_persist_loaded();
    int dst_slot = k32_mr_slot_to_idx(mode1, sub1);
    __atomic_store_n(&g_k32.slot_override, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&g_k32.mr_pre_promoted, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&g_k32.mr_target_slot, (s32)dst_slot, __ATOMIC_RELEASE);
    u32 want = 0u;
    if (dst_slot >= 0 && in_fmt == 6u && k32_is_normal_live_movie() &&
        k32_is_pal() && k32_is_proxy_off() && !ap_cdng_interlock_active()) {
        want = k32_slot_mode(dst_slot);
    }
    __atomic_store_n(&g_k32.mr_pre_want_mode, want, __ATOMIC_RELEASE);
    __atomic_store_n(&g_k32.mr_pre_active, 1u, __ATOMIC_RELEASE);
    u32 cur_active = __atomic_load_n(&g_k32.active_mode, __ATOMIC_ACQUIRE);
    if (!k32_mode_valid(want)) {
        if (cur_active != 0u ||
            __atomic_load_n(&g_k32.pending_mode, __ATOMIC_ACQUIRE) != 0u ||
            __atomic_load_n(&g_k32.mpr_mode_sent, __ATOMIC_ACQUIRE) != 0u) {
            k32_retire(0u);
        }
    } else if (cur_active == want) {
        __atomic_store_n(&g_k32.active_slot, (u32)dst_slot, __ATOMIC_RELEASE);
        __atomic_store_n(&g_k32.mr_pre_promoted, 1u, __ATOMIC_RELEASE);
    } else if (cur_active != 0u) {
        /* Switching 9 <-> 10 across MR slots: disarm old mode cleanly so zero 0xAC/0xAB cross-leak! */
        k32_retire(0u);
    }
}

__attribute__((visibility("default")))
void k32_mr_cp_pre_end(void) {
    __atomic_store_n(&g_k32.mr_pre_active, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&g_k32.mr_pre_want_mode, 0u, __ATOMIC_RELEASE);
}

__attribute__((visibility("default")))
void k32_set_setting_load_hook(const k32_load_req_t *in, u32 *out) {
    k32_ensure_persist_loaded();
    if (in) {
        int is_noop = (in->mode1 == in->mode2 && in->sub1 == in->sub2) ? 1 : 0;
        int dst_slot = k32_mr_slot_to_idx(in->mode1, in->sub1);
        u32 pre_prom = __atomic_exchange_n(&g_k32.mr_pre_promoted, 0u, __ATOMIC_ACQ_REL);
        if (!is_noop) {
            s35_pending_clear(1u);
            u32 want = (dst_slot >= 0) ? k32_slot_mode(dst_slot) : 0u;
            u32 cur_active = __atomic_load_n(&g_k32.active_mode, __ATOMIC_ACQUIRE);
            __atomic_store_n(&g_k32.slot_override, 0u, __ATOMIC_RELEASE);
            if (pre_prom && dst_slot >= 0 && k32_mode_valid(want) &&
                cur_active == want &&
                (int)__atomic_load_n(&g_k32.active_slot, __ATOMIC_ACQUIRE) == dst_slot) {
                /* Already pre-applied synchronously in port_og_mr_cp_pre + CMD 0x4000 */
            } else if (!k32_mode_valid(want)) {
                if (cur_active != 0u ||
                    __atomic_load_n(&g_k32.pending_mode, __ATOMIC_ACQUIRE) != 0u ||
                    __atomic_load_n(&g_k32.mpr_mode_sent, __ATOMIC_ACQUIRE) != 0u) {
                    k32_retire(0u);
                }
            } else if (cur_active != 0u &&
                       ((int)__atomic_load_n(&g_k32.active_slot, __ATOMIC_ACQUIRE) != dst_slot ||
                        cur_active != want)) {
                k32_retire(0u);
            }
        }
    }
    log_profile_set_setting_load_hook(in, out);
}

static u32 k32_current_saveable_mode(void) {
    if (ap_cdng_interlock_active())
        return 0u;
    u32 m = k32_live_active_mode();
    if (k32_mode_valid(m))
        return m;
    m = __atomic_load_n(&g_k32.pending_mode, __ATOMIC_ACQUIRE);
    return k32_mode_valid(m) ? m : 0u;
}

__attribute__((visibility("default")))
void k32_set_setting_save_hook(const k32_save_req_t *in, u32 *out) {
    log_profile_set_setting_save_hook(in, out);
    if (!in || !out || *out != 0u)
        return;
    if (in->mr_slot < 4u || in->mr_slot > 6u)
        return;
    int slot_idx = (int)(in->mr_slot - 3u); /* Movie Body MR1..3 -> [1..3] */
    k32_persist_slot_mode(slot_idx, k32_current_saveable_mode());
    if (__atomic_load_n(&g_k32.slot_override, __ATOMIC_ACQUIRE) &&
        (int)__atomic_load_n(&g_k32.override_slot, __ATOMIC_ACQUIRE) == slot_idx) {
        __atomic_store_n(&g_k32.slot_override, 0u, __ATOMIC_RELEASE);
    }
}

__attribute__((visibility("default")))
u32 k32_save_expand_mr_hook(void *self, u32 mr_num) {
    u32 rc = log_profile_save_expand_mr_hook(self, mr_num);
    if (rc != 0u)
        return rc;
    const volatile u32 *sub_p = native_mr_save_sub_get();
    if (!sub_p)
        return rc;
    u32 sub = *sub_p;
    if (sub < 5u || sub > 8u)
        return rc;
    int slot_idx = (int)(sub - 1u); /* Movie Card M1..M4 -> [4..7] */
    k32_persist_slot_mode(slot_idx, k32_current_saveable_mode());
    if (__atomic_load_n(&g_k32.slot_override, __ATOMIC_ACQUIRE) &&
        (int)__atomic_load_n(&g_k32.override_slot, __ATOMIC_ACQUIRE) == slot_idx) {
        __atomic_store_n(&g_k32.slot_override, 0u, __ATOMIC_RELEASE);
    }
    return rc;
}

/* =========================================================================
 * MenuDB MID 34 24th & 25th Row Registration, S35-Ungray Predicates & Commit Machine
 * ========================================================================= */
static int s35_menu_disabled_common(k32_pred_fn stock_fn, u32 require_proxy_off, u32 flags) {
    if (!og_movie_or_still_menu_allowed())
        return 1;
    if (cdng_raw_mid34_locked())
        return 1;
    if (og_sq_mode_active() && !(flags & 2u))
        return 1;
    if (s35_apsc_blocks_menu())
        return 1;
    if ((flags & 1u) && !k32_is_pal())
        return 1;
    if (require_proxy_off) {
        const volatile u32 *pr = native_proxy_get();
        if (!pr || *pr == 0u)
            return 1;
    }
    if (og_movie_adapter_busy() ||
        !main_og_engine ||
        *(const volatile u32 *)((const uint8_t *)main_og_engine + 0x80u) != 0u ||
        __atomic_load_n(&ad_rec_active, __ATOMIC_ACQUIRE) ||
        __atomic_load_n(&ad_writer_busy, __ATOMIC_ACQUIRE))
        return 1;
    if (stock_fn && stock_fn())
        return 1;
    return 0;
}

static int s35_menu_disabled_ff_common(k32_pred_fn stock_fn) {
    if (!og_movie_or_still_menu_allowed() || cdng_raw_mid34_locked())
        return 1;
    if (s35_apsc_blocks_menu())
        return 1;
    if (og_movie_adapter_busy() ||
        __atomic_load_n(&ad_rec_active, __ATOMIC_ACQUIRE) ||
        __atomic_load_n(&ad_writer_busy, __ATOMIC_ACQUIRE))
        return 1;
    if (stock_fn && stock_fn())
        return 1;
    return 0;
}

__attribute__((visibility("default")))
int s35_menu_disabled_legacy_og(void) { return s35_menu_disabled_common(main_stock_disabled, 1u, 0u); }
__attribute__((visibility("default")))
int s35_menu_disabled_35k_og(void)    { return s35_menu_disabled_common(main_stock_disabled, 1u, 2u); }
__attribute__((visibility("default")))
int s35_menu_disabled_hd(void)        { return s35_menu_disabled_common(main_stock_disabled_hd, 0u, 2u); }
__attribute__((visibility("default")))
int s35_menu_disabled_58k_4k(void)    { return s35_menu_disabled_common(main_stock_disabled_hs4k, 0u, 1u); }
__attribute__((visibility("default")))
int s35_menu_disabled_58k_hd(void)    { return s35_menu_disabled_common(main_stock_disabled_sihd, 0u, 1u); }
__attribute__((visibility("default")))
int s35_menu_disabled_ff_s4k(void)    { return s35_menu_disabled_ff_common(main_stock_disabled); }
__attribute__((visibility("default")))
int s35_menu_disabled_ff_hs4k(void)   { return s35_menu_disabled_ff_common(main_stock_disabled_hs4k); }

int k32_menu_disabled(void) {
    if (!og_movie_or_still_menu_allowed() || og_sq_mode_active())
        return 1;
    if (!k32_is_pal() || !k32_is_proxy_off())
        return 1;
    if (cdng_raw_mid34_locked() || s35_apsc_blocks_menu())
        return 1;
    if (og_movie_adapter_busy() ||
        __atomic_load_n(&ad_rec_active, __ATOMIC_ACQUIRE) ||
        __atomic_load_n(&ad_writer_busy, __ATOMIC_ACQUIRE))
        return 1;
    if (main_stock_disabled_hs4k && main_stock_disabled_hs4k())
        return 1;
    return 0;
}

static int s35_eval_custom_alias_disabled(u32 alias, u32 *out) {
    int dis = 0;
    if (alias == K32_ALIAS || alias == S35_ALIAS)
        dis = k32_menu_disabled();
    else if (alias == S35_ALIAS_FF_S4K)
        dis = s35_menu_disabled_ff_s4k();
    else if (alias == S35_ALIAS_FF_HS4K)
        dis = s35_menu_disabled_ff_hs4k();
    else if (alias == S35_ALIAS_OG_4K || alias == S35_ALIAS_OG_57K)
        dis = s35_menu_disabled_legacy_og();
    else if (alias == S35_ALIAS_35K_HS_OG || alias == S35_ALIAS_35K_S_OG)
        dis = s35_menu_disabled_35k_og();
    else if (alias == S35_ALIAS_35K_S_HD || alias == S35_ALIAS_35K_HS_HD)
        dis = s35_menu_disabled_hd();
    else if (alias == S35_ALIAS_58K_4K)
        dis = s35_menu_disabled_58k_4k();
    else if (alias == S35_ALIAS_58K_HD)
        dis = s35_menu_disabled_58k_hd();
    else
        return 0;
    if (out)
        *out = (u32)dis;
    return 1;
}

u32 k32_native_menu_get(void) {
    if (!og_movie_or_still_menu_allowed())
        return orig_og_native_menu_get();
    if (__atomic_load_n(&g_s35_pending.active, __ATOMIC_ACQUIRE) != 0u &&
        og_live_movie_active() &&
        s35_current_slot_tag() == __atomic_load_n(&g_s35_pending.slot_tag, __ATOMIC_ACQUIRE) &&
        (og_sq_mode_active() ? 1u : 0u) == __atomic_load_n(&g_s35_pending.was_sq, __ATOMIC_ACQUIRE)) {
        u32 raw = s35_custom_alias_to_raw(__atomic_load_n(&g_s35_pending.alias, __ATOMIC_ACQUIRE));
        if (raw != 0u)
            return raw;
    }
    u32 staged = __atomic_load_n(&g_k32.staged_mode, __ATOMIC_ACQUIRE);
    if (k32_mode_valid(staged))
        return k32_mode_to_raw(staged);
    u32 cur = k32_active_or_deferred_mode();
    if (k32_mode_valid(cur))
        return k32_mode_to_raw(cur);
    return orig_og_native_menu_get();
}

void k32_native_menu_set(u32 value) {
    u32 m = k32_raw_to_mode(value);
    if (k32_mode_valid(m)) {
        __atomic_store_n(&g_k32.staged_mode, m, __ATOMIC_RELEASE);
        __atomic_store_n(&g_k32.staged_age, 0u, __ATOMIC_RELEASE);
        return;
    }
    __atomic_store_n(&g_k32.staged_mode, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&g_k32.staged_age, 0u, __ATOMIC_RELEASE);
    orig_og_native_menu_set(value);
}

static int k32_commit_enter(u32 target_mode) {
    if (!k32_mode_valid(target_mode) || k32_menu_disabled() || s35_apsc_set_on())
        return 4; /* OG_SWITCH_UNSUPPORTED */
    if (!k32_is_normal_live_movie()) {
        /* Deferred commit (Still Photo / Playback / Post-USB Menu):
         * Retire any OG/4KFF onto XAVC HS 4K (136) carrier, set PAL 50p (1), save slot intent. */
        (void)og_native_menu_commit(136u);
        const volatile u32 *hs = native_hs_frame_get();
        if (!hs || *hs != 1u)
            native_hs_frame_set(1u);
        __atomic_store_n(&g_k32.active_mode, 0u, __ATOMIC_RELEASE);
        __atomic_store_n(&g_k32.pending_mode, 0u, __ATOMIC_RELEASE);
        __atomic_store_n(&g_k32.pending_stale_ticks, 0u, __ATOMIC_RELEASE);
        __atomic_store_n(&g_k32.resync_settle_ticks, 0u, __ATOMIC_RELEASE);
        __atomic_store_n(&g_k32.resync_cp_seen, 0u, __ATOMIC_RELEASE);
        k32_set_slot_saved(target_mode);
        k32_notify_ui(1324u); /* PRM 0x52c file format */
        k32_notify_ui(1327u); /* PRM 0x52f HS fps */
        k32_notify_ui(1335u); /* PRM 0x537 HS rec setting */
        return 0; /* OG_SWITCH_OK */
    }

    if (k32_live_active_mode() == target_mode)
        return 0; /* Already active on exact target mode */

    int cur_slot = k32_current_mr_slot_idx();
    if (cur_slot < 0)
        return 4; /* OG_SWITCH_UNSUPPORTED */

    /* If currently on OG 1..8 or 4KFF, cleanly retire through PH[26]'s engine onto XAVC HS 4K (136),
     * then arm pending_mode so finish_switch_cycle() / tick promotes immediately on AD_IDLE
     * (persisting ONLY after k32_mpr_set_mode(target_mode) succeeds!). Clear pending_mode on any
     * immediate commit rejection (rc != OG_SWITCH_OK && rc != OG_SWITCH_PENDING) so REC never wedges. */
    if (__atomic_load_n(&ad_applied_mode, __ATOMIC_ACQUIRE) != 0u || og_r358_ff_active()) {
        __atomic_store_n(&g_k32.pending_slot, (u32)cur_slot, __ATOMIC_RELEASE);
        __atomic_store_n(&g_k32.pending_stale_ticks, 0u, __ATOMIC_RELEASE);
        __atomic_store_n(&g_k32.pending_mode, target_mode, __ATOMIC_RELEASE);
        int rc = og_native_menu_commit(136u);
        if (rc != 0 && rc != 1) {
            __atomic_store_n(&g_k32.pending_mode, 0u, __ATOMIC_RELEASE);
            __atomic_store_n(&g_k32.pending_stale_ticks, 0u, __ATOMIC_RELEASE);
        }
        return rc;
    }

    /* Direct transition (Stock -> 9/10 OR 9 <-> 10): C1 bootloop guard — call
     * k32_mpr_set_mode(target_mode) FIRST, BEFORE arming active_mode or persisting
     * /setting/og_k32_100p.dat, so a failed libmpr RPC can NEVER leave a persistent bootloop! */
    const volatile u32 *fmt = native_format_get();
    const volatile u32 *hs  = native_hs_frame_get();
    u32 old_fmt = fmt ? *fmt : 0u;
    u32 old_hs  = hs  ? *hs  : 0u;

    __atomic_store_n(&g_k32.pending_mode, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&g_k32.pending_stale_ticks, 0u, __ATOMIC_RELEASE);
    if (!k32_mpr_set_mode(target_mode)) {
        return 2; /* OG_SWITCH_NOT_READY: nothing armed or persisted */
    }

    /* Keep active_mode = 0 across og_native_menu_commit(136u) so PH[26] stock_path() == 1 cleanly,
     * while transition_mode = target_mode feeds k32_wire_active() AND blocks REC across the entire
     * commit + VFS fsync (k32_set_slot_saved) + k32_resync_cp(1u) + UI notify sequence (MEDIUM-1)! */
    __atomic_store_n(&g_k32.active_mode, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&g_k32.transition_mode, target_mode, __ATOMIC_RELEASE);
    if (old_hs != 1u)
        native_hs_frame_set(1u);
    int rc = og_native_menu_commit(136u);
    __atomic_store_n(&g_k32.active_slot, (u32)cur_slot, __ATOMIC_RELEASE);
    __atomic_store_n(&g_k32.active_mode, target_mode, __ATOMIC_RELEASE);
    k32_set_slot_saved(target_mode);
    if (old_fmt == 6u) {
        /* Same carrier fmt=6 (Stock HS 4K -> 9/10 OR 9 <-> 10): arm bounded post-resync settle
         * guard (CP reply + 2 ticks, hard cap 25 ticks = 500 ms) BEFORE enqueuing 0x71 + 0xF3
         * and BEFORE dropping transition_mode so REC stays blocked until CP 0x4000 settles! */
        __atomic_store_n(&g_k32.resync_cp_seq, __atomic_load_n(&ad_cp_tx_seq, __ATOMIC_ACQUIRE), __ATOMIC_RELEASE);
        __atomic_store_n(&g_k32.resync_cp_seen, 0u, __ATOMIC_RELEASE);
        __atomic_store_n(&g_k32.resync_settle_ticks, 25u, __ATOMIC_RELEASE);
        k32_resync_cp(1u);
    } else if (old_fmt == 7u || old_fmt == 9u) {
        /* v6.17 (#1209): Entering 3.2K 100p / S35 4K 3:2 from XAVC S 4K (7) or XAVC S-I 4K (9):
         * Sony Haita sees forced-4K-50p .act 0->0 and omits seq 0x71, leaving CP with stale
         * bp+0x250=2 / bp+0x254=1. Force seq 0x71 (SetAPSCMode(0) + SetImagerFrameSize(0)). */
        k32_resync_cp(0u);
    }
    k32_notify_ui(1324u);
    k32_notify_ui(1327u);
    k32_notify_ui(1335u);
    __atomic_store_n(&g_k32.transition_mode, 0u, __ATOMIC_RELEASE);
    return rc;
}

int k32_native_menu_commit(u32 alias) {
    if (__atomic_load_n(&g_s35_pending.dispatching, __ATOMIC_ACQUIRE) != 0u)
        return 2; /* OG_SWITCH_BUSY: Stage 2 dispatch in flight on tick thread */
    __atomic_store_n(&g_k32.staged_mode, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&g_k32.staged_age, 0u, __ATOMIC_RELEASE);

    u32 custom_raw = s35_custom_alias_to_raw(alias);
    if (custom_raw == 0u) {
        s35_pending_clear(1u);
    } else if (cdng_internal_commit_depth_get() == 0u &&
               !ap_cdng_interlock_active() &&
               !cdng_raw_mid34_locked()) {
        if (!og_movie_dial_active()) {
            /* Option 1A: Still Photo / Timelapse dial NEVER auto-disables Still APS-C! */
            s35_pending_clear(1u);
            if (s35_apsc_set_on())
                return k32_mode_valid(k32_alias_to_mode(alias)) ? 4 : 3; /* OG_SWITCH_UNSUPPORTED */
        } else {
            u32 dis = 1u;
            (void)s35_eval_custom_alias_disabled(alias, &dis);
            if (!dis) {
                u32 need_apsc = s35_apsc_set_on();
                u32 was_armed = __atomic_load_n(&g_s35_pending.active, __ATOMIC_ACQUIRE);
                if (og_live_movie_active()) {
                    if (need_apsc || was_armed) {
                        u32 slot_tag = s35_current_slot_tag();
                        u32 cur_sq = og_sq_mode_active() ? 1u : 0u;
                        cdng_sq_cancel_restore_for_user_commit();
                        if (was_armed &&
                            (__atomic_load_n(&g_s35_pending.slot_tag, __ATOMIC_ACQUIRE) != slot_tag ||
                             __atomic_load_n(&g_s35_pending.was_sq, __ATOMIC_ACQUIRE) != cur_sq)) {
                            was_armed = 0u;
                        }
                        if (was_armed && !need_apsc) {
                            /* LOW-2: CAS-update alias while Stage 2 has not claimed it; if Stage 2
                             * already exchanged alias->0 or set dispatching=1, reject with BUSY! */
                            u32 cur_al = __atomic_load_n(&g_s35_pending.alias, __ATOMIC_ACQUIRE);
                            if (cur_al == 0u ||
                                __atomic_load_n(&g_s35_pending.dispatching, __ATOMIC_ACQUIRE) != 0u ||
                                !__atomic_compare_exchange_n(&g_s35_pending.alias, &cur_al, alias, 0,
                                                             __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
                                return 2; /* OG_SWITCH_BUSY */
                            }
                            return 1; /* OG_SWITCH_PENDING */
                        }
                        __atomic_store_n(&g_s35_pending.alias, alias, __ATOMIC_RELEASE);
                        __atomic_store_n(&g_s35_pending.slot_tag, slot_tag, __ATOMIC_RELEASE);
                        __atomic_store_n(&g_s35_pending.was_sq, cur_sq, __ATOMIC_RELEASE);
                        __atomic_store_n(&g_s35_pending.wait_ticks, S35_SETTLE_TICKS, __ATOMIC_RELEASE);
                        __atomic_store_n(&g_s35_pending.max_ticks, 0u, __ATOMIC_RELEASE);
                        __atomic_store_n(&g_s35_pending.active, 1u, __ATOMIC_RELEASE);
                        __atomic_fetch_add(&g_s35_pending.diag_stage1, 1u, __ATOMIC_ACQ_REL);
                        if (need_apsc)
                            s35_commit_apsc_off();
                        return 1; /* OG_SWITCH_PENDING */
                    }
                } else {
                    /* Non-live Movie / S&Q (Playback / Post-USB on Movie/S&Q dial):
                     * Synchronous stock_apsc_commit(0x27b) + sq_stock_haita_flush() (zero live CP race!). */
                    s35_pending_clear(0u);
                    if (need_apsc) {
                        cdng_sq_cancel_restore_for_user_commit();
                        s35_commit_apsc_off();
                        k32_haita_flush();
                        __atomic_fetch_add(&g_s35_pending.diag_sync, 1u, __ATOMIC_ACQ_REL);
                        if (s35_apsc_set_on())
                            return k32_mode_valid(k32_alias_to_mode(alias)) ? 4 : 3;
                    }
                }
            }
        }
    }

    u32 target_mode = k32_alias_to_mode(alias);
    if (k32_mode_valid(target_mode))
        return k32_commit_enter(target_mode);
    u32 was_live = k32_live_active_mode();
    if (was_live != 0u ||
        __atomic_load_n(&g_k32.pending_mode, __ATOMIC_ACQUIRE) != 0u ||
        k32_slot_saved_mode() != 0u) {
        k32_retire(1u);
    }
    int rc = og_native_menu_commit(alias);
    if (was_live != 0u && k32_is_normal_live_movie()) {
        if (alias == 136u) {
            /* Exiting 3.2K 100p / S35 4K 3:2 -> stock XAVC HS 4K (same fmt=6): force CP resync to clear 0xAC/0xAB! */
            k32_resync_cp(1u);
        } else if (alias == 137u || alias == 139u) {
            /* v6.17 (#1209): Exiting 3.2K 100p / S35 4K 3:2 -> stock XAVC S 4K (137) or XAVC S-I 4K (139):
             * Sony Haita sees .act 0->0 and omits seq 0x71, leaving CP at Full Frame (0,0) on stock 4K 50p
             * (0x0b20 + GetInfo.cpp:1891). Force seq 0x71 to restore SetAPSCMode(2) / SetImagerFrameSize(1). */
            k32_resync_cp(0u);
        }
    }
    return rc;
}

struct k32_opt_pair   { u32 key, pad; const void *value; };
struct k32_alias_pair { u32 key, value; };

static void k32_fill_cloned_row(uint8_t *dst, const uint8_t *tmpl,
                                u32 alias, u32 title_sid, u32 help_sid,
                                u32 raw_val, u32 dis_idx) {
    s1c_memcpy(dst, tmpl, 0x80u);
    k32_wr32(dst, 0x00u, alias);
    k32_wr32(dst, 0x04u, alias);
    k32_wr32(dst, 0x08u, title_sid);
    k32_wr32(dst, 0x10u, help_sid);
    k32_wr32(dst, 0x34u, raw_val);
    u32 dis_w = k32_rd32(dst, 0x74u);
    k32_wr32(dst, 0x74u, (dis_w & 0xffff0000u) | dis_idx);
}

/* Hook replacing PH[26] og_movie_register -> BL og_native_menu_install:
 * Extends MID 34 from 23 rows -> 25 rows by cloning XAVC HS 4K (136) into aliases
 * 5658 (XAVC HS 3.2K 100p) and 5659 (XAVC HS S35 4K 3:2) right after 5651. */
__attribute__((visibility("default")))
int k32_native_menu_install_hook(const void *source, void *leaf_map, void *option_map,
                                 void *parent_map, void *secondary_map, void *canonical_map,
                                 const u32 *titles) {
    int ok = orig_og_native_menu_install(source, leaf_map, option_map, parent_map,
                                         secondary_map, canonical_map, titles);
    if (!ok)
        return 0;

    u32 n = k32_rd32(main_leaf_image, 0x54u);
    const uint8_t *src = *(const uint8_t *const *)(main_leaf_image + 0x58u);
    if (!src || n == 0u || n > 23u)
        return ok;

    u32 hs4k_idx = n;
    u32 ins = 0u;
    for (u32 i = 0u; i < n; ++i) {
        u32 a = k32_rd32(src + i * 0x80u, 0u);
        if (a == 136u)
            hs4k_idx = i;
        if (a == 5651u)
            ins = i + 1u;
    }
    if (hs4k_idx >= n)
        return ok;
    if (ins == 0u)
        ins = hs4k_idx;

    for (u32 i = 0u; i < ins; ++i)
        s1c_memcpy(k32_rows25[i], src + i * 0x80u, 0x80u);

    const uint8_t *hs4k_tmpl = src + hs4k_idx * 0x80u;
    k32_fill_cloned_row(k32_rows25[ins + 0u], hs4k_tmpl,
                        K32_ALIAS, K32_TITLE_SID, K32_HELP_SID, K32_RAW, K32_DISABLE_IDX);
    k32_fill_cloned_row(k32_rows25[ins + 1u], hs4k_tmpl,
                        S35_ALIAS, S35_TITLE_SID, S35_HELP_SID, S35_RAW, S35_DISABLE_IDX);

    for (u32 i = ins; i < n; ++i)
        s1c_memcpy(k32_rows25[i + 2u], src + i * 0x80u, 0x80u);

    k32_wr32(main_leaf_image, 0x54u, n + 2u);
    k32_wrptr(main_leaf_image, 0x58u, k32_rows25);
    k32_wrptr(main_leaf_image, 0x78u, (const void *)k32_native_menu_get);
    k32_wrptr(main_leaf_image, 0x80u, (const void *)k32_native_menu_set);
    k32_wrptr(main_leaf_image, 0x88u, (const void *)k32_native_menu_commit);

    struct k32_opt_pair   opt_p[2]   = {
        { K32_ALIAS, 0u, k32_rows25[ins + 0u] },
        { S35_ALIAS, 0u, k32_rows25[ins + 1u] },
    };
    struct k32_alias_pair par_p[2]   = {
        { K32_ALIAS, 34u },
        { S35_ALIAS, 34u },
    };
    struct k32_alias_pair canon_p[2] = {
        { K32_ALIAS, K32_ALIAS },
        { S35_ALIAS, S35_ALIAS },
    };
    k32_register_option(option_map, opt_p, opt_p + 2);
    k32_register_parent(parent_map, par_p, par_p + 2);
    k32_register_secondary(secondary_map, canon_p, canon_p + 2);
    k32_register_canonical(canonical_map, canon_p, canon_p + 2);

    __atomic_store_n(&g_k32.row_installed, 1u, __ATOMIC_RELEASE);
    return 1;
}

/* Chained at PH[26] custom_option_disabled BLs (before sq_custom_option_disabled_hook):
 * Evaluates ALL 12 custom MID 34 formats live (bypasses stale vtB menu cache & buggy 0x028fc254!). */
__attribute__((visibility("default")))
int k32_custom_option_disabled_hook(u32 alias, u32 *out) {
    if (s35_eval_custom_alias_disabled(alias, out))
        return 1;
    return sq_custom_option_disabled_hook(alias, out);
}

/* Chained at PH[26] BLs to og_fps_lock_hs4k_active / og_proxy_menu_forbidden / og_apsc_forbidden */
__attribute__((visibility("default")))
int k32_fps_lock_hs4k_active_hook(void) {
    if (k32_active_or_deferred_mode() != 0u)
        return 1;
    return orig_og_fps_lock_hs4k_active();
}

__attribute__((visibility("default")))
int k32_proxy_menu_forbidden_hook(void) {
    if (k32_active_or_deferred_mode() != 0u)
        return 1;
    return orig_og_proxy_menu_forbidden();
}

__attribute__((visibility("default")))
int k32_apsc_forbidden_hook(void) {
    if (__atomic_load_n(&g_s35_pending.apsc_bypass, __ATOMIC_ACQUIRE) != 0u)
        return 0;
    if (k32_active_or_deferred_mode() != 0u)
        return 1;
    return orig_og_apsc_forbidden();
}

/* Returns 1u iff current 4K carrier is a forced 50p/60p APS-C crop mode where PRM 0x05aa .act
 * stays 0 (On) permanently even after .set transitions to 2 (Off), matching read_raw_observation(). */
static u32 s35_is_forced_4k_hi_fps_crop(void) {
    const volatile u32 *fmt_p = native_format_get();
    if (!fmt_p)
        return 0u;
    u32 fmt = *fmt_p;
    if (fmt != 6u && fmt != 7u && fmt != 9u)
        return 0u;
    if (og_sq_mode_active())
        return og_sq_ff_parked() ? 0u : 1u;
    u32 pal = k32_is_pal();
    const volatile u32 *fps_p = (fmt == 6u) ? native_hs_frame_get()
                              : ((fmt == 7u) ? native_frame_get() : native_si4k_frame_get());
    u32 fps = fps_p ? *fps_p : (pal ? 1u : 0u);
    return ((pal && fps == 1u) || (!pal && fps == 0u)) ? 1u : 0u;
}

/* Stage 2 of 2-stage S35->Full-Frame Auto-Off Sequencer (post-tick on 50 Hz tick thread ONLY,
 * called from lenswb_tick_poll() right after og_movie_adapter_tick() returns — NEVER inside AD_IDLE!):
 *   - 1-instruction fast-path return when g_s35_pending.active == 0u (0 external calls).
 *   - S35_MAX_TICKS (25 = 500 ms) ticks reliably every 20 ms even when ad_phase != 0 or ad_mr_loading != 0.
 *   - Guards Stage 2 launch cleanly on adapter/MR/REC/writer/R358/suspend quiescence.
 *   - Secondary timing hardening: after wait_ticks reaches 0, if .act is still 0 (On) on a non-forced-crop
 *     carrier, keeps waiting (bounded by S35_MAX_TICKS = 25) so slow seq 0x3d74 under load never hits
 *     OG_SWITCH_UNSUPPORTED in og_movie_request(). */
__attribute__((visibility("default")))
void s35_stage2_tick_step(void) {
    if (__atomic_load_n(&g_s35_pending.active, __ATOMIC_ACQUIRE) == 0u)
        return;

    u32 target_alias = __atomic_load_n(&g_s35_pending.alias, __ATOMIC_ACQUIRE);
    if (s35_custom_alias_to_raw(target_alias) == 0u ||
        !og_live_movie_active() ||
        k32_is_direct_rec() ||
        ap_cdng_interlock_active() ||
        cdng_raw_mid34_locked() ||
        __atomic_load_n(&g_k32.suspended, __ATOMIC_ACQUIRE) != 0u ||
        s35_current_slot_tag() != __atomic_load_n(&g_s35_pending.slot_tag, __ATOMIC_ACQUIRE) ||
        (og_sq_mode_active() ? 1u : 0u) != __atomic_load_n(&g_s35_pending.was_sq, __ATOMIC_ACQUIRE)) {
        s35_pending_clear(1u);
        return;
    }

    u32 elapsed = __atomic_add_fetch(&g_s35_pending.max_ticks, 1u, __ATOMIC_ACQ_REL);
    if (elapsed > S35_MAX_TICKS) {
        s35_pending_clear(1u);
        return;
    }

    if (__atomic_load_n(&ad_phase, __ATOMIC_ACQUIRE) != 0u ||
        __atomic_load_n(&ad_mr_loading, __ATOMIC_ACQUIRE) != 0u ||
        __atomic_load_n(&ad_rec_active, __ATOMIC_ACQUIRE) != 0u ||
        __atomic_load_n(&ad_writer_busy, __ATOMIC_ACQUIRE) != 0u ||
        og_movie_adapter_busy() != 0 ||
        __atomic_load_n(&r358_frontend_state[0], __ATOMIC_ACQUIRE) != 0u) {
        return;
    }

    u32 wt = __atomic_load_n(&g_s35_pending.wait_ticks, __ATOMIC_ACQUIRE);
    if (wt > 0u) {
        __atomic_store_n(&g_s35_pending.wait_ticks, wt - 1u, __ATOMIC_RELEASE);
        if (wt > 1u)
            return;
    }

    if (s35_apsc_set_on()) {
        s35_pending_clear(1u);
        return;
    }
    const volatile u32 *apsc_act = native_apsc_get();
    if (apsc_act && *apsc_act == 0u && !s35_is_forced_4k_hi_fps_crop()) {
        return;
    }

    /* LOW-1 / LOW-2: Claim dispatching=1 BEFORE atomically exchanging alias & active so
     * concurrent UI commits get OG_SWITCH_BUSY (2) and an in-flight alias update can never
     * be silently overwritten or dropped in the claim window! */
    __atomic_store_n(&g_s35_pending.dispatching, 1u, __ATOMIC_SEQ_CST);
    target_alias = __atomic_exchange_n(&g_s35_pending.alias, 0u, __ATOMIC_ACQ_REL);
    u32 was_active = __atomic_exchange_n(&g_s35_pending.active, 0u, __ATOMIC_ACQ_REL);
    __atomic_store_n(&g_s35_pending.slot_tag, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&g_s35_pending.was_sq, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&g_s35_pending.wait_ticks, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&g_s35_pending.max_ticks, 0u, __ATOMIC_RELEASE);

    if (was_active == 0u || target_alias == 0u) {
        __atomic_store_n(&g_s35_pending.dispatching, 0u, __ATOMIC_RELEASE);
        return;
    }

    u32 dis = 1u;
    if (s35_custom_alias_to_raw(target_alias) == 0u ||
        s35_apsc_set_on() ||
        !s35_eval_custom_alias_disabled(target_alias, &dis) ||
        dis) {
        __atomic_fetch_add(&g_s35_pending.diag_aborts, 1u, __ATOMIC_ACQ_REL);
        __atomic_store_n(&g_s35_pending.dispatching, 0u, __ATOMIC_RELEASE);
        return;
    }

    __atomic_fetch_add(&g_s35_pending.diag_stage2, 1u, __ATOMIC_ACQ_REL);

    if (target_alias == S35_ALIAS_FF_S4K || target_alias == S35_ALIAS_FF_HS4K) {
        if (__atomic_load_n(&g_k32.active_mode, __ATOMIC_ACQUIRE) != 0u ||
            __atomic_load_n(&g_k32.pending_mode, __ATOMIC_ACQUIRE) != 0u ||
            k32_slot_saved_mode() != 0u) {
            k32_retire(1u);
        }
        if (og_sq_ff_parked() || og_movie_adapter_active_mode() != 0u) {
            (void)og_native_menu_commit(target_alias);
        } else {
            og_movie_adapter_before_stock_commit(target_alias);
            (void)og_r358_commit_ff(target_alias);
        }
    } else if (target_alias == K32_ALIAS || target_alias == S35_ALIAS) {
        __atomic_store_n(&g_k32.staged_mode, 0u, __ATOMIC_RELEASE);
        __atomic_store_n(&g_k32.staged_age, 0u, __ATOMIC_RELEASE);
        (void)k32_commit_enter(k32_alias_to_mode(target_alias));
    } else {
        if (__atomic_load_n(&g_k32.active_mode, __ATOMIC_ACQUIRE) != 0u ||
            __atomic_load_n(&g_k32.pending_mode, __ATOMIC_ACQUIRE) != 0u ||
            k32_slot_saved_mode() != 0u) {
            k32_retire(1u);
        }
        (void)og_native_menu_commit(target_alias);
    }
    __atomic_store_n(&g_s35_pending.dispatching, 0u, __ATOMIC_RELEASE);
}

/* Chained into PH[26] og_movie_adapter_tick -> sq_idle_tick_cleanup_hook AND invoked immediately
 * at clean finish_switch_cycle() completion (Fix A3):
 *   - Fix A1: Strictly forbids pending_mode promotion AND active_mode auto-retire while recording
 *     (ad_rec_active != 0) or media writer drain (ad_writer_busy != 0) is active!
 *   - Round-2 HIGH-1: Outer idle gate depends ONLY on ad_phase==0 && !ad_mr_loading && !ad_rec_active
 *     && !ad_writer_busy; any idle non-HS4K / still-applied OG / still-active 4KFF state increments
 *     pending_stale_ticks and clears at >= 10 ticks (200 ms), preventing any permanent REC wedge!
 *   - Round-2 MEDIUM-1: Holds transition_mode across MPR RPC + VFS fsync + k32_resync_cp(1u) + UI
 *     notify + k32_haita_flush() AND arms a bounded post-resync settle guard (ad_cp_tx_seq change
 *     + 2 ticks, hard cap 25 ticks = 500 ms) so REC stays blocked until async 0xF3 settles! */
static void k32_idle_tick_k32_body(void) {
    if (__atomic_load_n(&g_k32.staged_mode, __ATOMIC_ACQUIRE) != 0u) {
        if (__atomic_add_fetch(&g_k32.staged_age, 1u, __ATOMIC_ACQ_REL) >= 5u) {
            __atomic_store_n(&g_k32.staged_mode, 0u, __ATOMIC_RELEASE);
            __atomic_store_n(&g_k32.staged_age, 0u, __ATOMIC_RELEASE);
        }
    }
    u32 rst = __atomic_load_n(&g_k32.resync_settle_ticks, __ATOMIC_ACQUIRE);
    if (rst > 0u) {
        if (!k32_is_normal_live_movie() || k32_is_direct_rec() || ap_cdng_interlock_active() ||
            __atomic_load_n(&g_k32.active_mode, __ATOMIC_ACQUIRE) == 0u) {
            __atomic_store_n(&g_k32.resync_settle_ticks, 0u, __ATOMIC_RELEASE);
            __atomic_store_n(&g_k32.resync_cp_seen, 0u, __ATOMIC_RELEASE);
        } else {
            if (!__atomic_load_n(&g_k32.resync_cp_seen, __ATOMIC_ACQUIRE) &&
                __atomic_load_n(&ad_cp_tx_seq, __ATOMIC_ACQUIRE) !=
                    __atomic_load_n(&g_k32.resync_cp_seq, __ATOMIC_ACQUIRE)) {
                __atomic_store_n(&g_k32.resync_cp_seen, 1u, __ATOMIC_RELEASE);
                if (rst > 2u)
                    rst = 2u;
            } else {
                rst -= 1u;
            }
            __atomic_store_n(&g_k32.resync_settle_ticks, rst, __ATOMIC_RELEASE);
            if (rst == 0u)
                __atomic_store_n(&g_k32.resync_cp_seen, 0u, __ATOMIC_RELEASE);
        }
    }
    u32 pm = __atomic_load_n(&g_k32.pending_mode, __ATOMIC_ACQUIRE);
    if (k32_mode_valid(pm)) {
        int cur_slot = k32_current_mr_slot_idx();
        if (cur_slot < 0 || (u32)cur_slot != __atomic_load_n(&g_k32.pending_slot, __ATOMIC_ACQUIRE) ||
            !k32_is_normal_live_movie() || k32_is_direct_rec() || !k32_is_pal() || !k32_is_proxy_off() ||
            ap_cdng_interlock_active()) {
            __atomic_store_n(&g_k32.pending_mode, 0u, __ATOMIC_RELEASE);
            __atomic_store_n(&g_k32.pending_stale_ticks, 0u, __ATOMIC_RELEASE);
        } else if (__atomic_load_n(&ad_phase, __ATOMIC_ACQUIRE) == 0u &&
                   !__atomic_load_n(&ad_mr_loading, __ATOMIC_ACQUIRE) &&
                   !__atomic_load_n(&ad_rec_active, __ATOMIC_ACQUIRE) &&
                   !__atomic_load_n(&ad_writer_busy, __ATOMIC_ACQUIRE)) {
            const volatile u32 *fmt = native_format_get();
            if (__atomic_load_n(&ad_applied_mode, __ATOMIC_ACQUIRE) == 0u &&
                !og_r358_ff_active() && fmt && *fmt == 6u) {
                const volatile u32 *hs = native_hs_frame_get();
                if (!hs || *hs != 1u)
                    native_hs_frame_set(1u);
                __atomic_store_n(&g_k32.transition_mode, pm, __ATOMIC_RELEASE);
                __atomic_store_n(&g_k32.pending_mode, 0u, __ATOMIC_RELEASE);
                __atomic_store_n(&g_k32.pending_stale_ticks, 0u, __ATOMIC_RELEASE);
                if (k32_mpr_set_mode(pm)) {
                    __atomic_store_n(&g_k32.active_slot, (u32)cur_slot, __ATOMIC_RELEASE);
                    __atomic_store_n(&g_k32.active_mode, pm, __ATOMIC_RELEASE);
                    k32_set_slot_saved(pm);
                    __atomic_store_n(&g_k32.resync_cp_seq,
                                     __atomic_load_n(&ad_cp_tx_seq, __ATOMIC_ACQUIRE), __ATOMIC_RELEASE);
                    __atomic_store_n(&g_k32.resync_cp_seen, 0u, __ATOMIC_RELEASE);
                    __atomic_store_n(&g_k32.resync_settle_ticks, 25u, __ATOMIC_RELEASE);
                    k32_resync_cp(1u);
                    k32_notify_ui(1324u);
                    k32_notify_ui(1327u);
                    k32_notify_ui(1335u);
                    k32_haita_flush();
                }
                __atomic_store_n(&g_k32.transition_mode, 0u, __ATOMIC_RELEASE);
            } else if (__atomic_add_fetch(&g_k32.pending_stale_ticks, 1u, __ATOMIC_ACQ_REL) >= 10u) {
                __atomic_store_n(&g_k32.pending_mode, 0u, __ATOMIC_RELEASE);
                __atomic_store_n(&g_k32.pending_stale_ticks, 0u, __ATOMIC_RELEASE);
            }
        } else {
            __atomic_store_n(&g_k32.pending_stale_ticks, 0u, __ATOMIC_RELEASE);
        }
    } else if (__atomic_load_n(&g_k32.active_mode, __ATOMIC_ACQUIRE) != 0u &&
               __atomic_load_n(&g_k32.transition_mode, __ATOMIC_ACQUIRE) == 0u &&
               !__atomic_load_n(&g_k32.mr_pre_active, __ATOMIC_ACQUIRE) &&
               !__atomic_load_n(&ad_rec_active, __ATOMIC_ACQUIRE) &&
               !__atomic_load_n(&ad_writer_busy, __ATOMIC_ACQUIRE)) {
        if (k32_live_active_mode() == 0u)
            k32_retire(0u);
    }
}

__attribute__((visibility("default")))
void k32_idle_tick_cleanup_hook(void) {
    sq_idle_tick_cleanup_hook();
    k32_idle_tick_k32_body();
}

/* Fix A2 (v6.11, +0 B PH[26]): Entry hook on PH[26] og_rec_start_blocked_reason().
 * MUST stay 100% lock-free (atomic loads ONLY — ZERO mutex calls, preserving 0x89bcb10 invariant!).
 * Sets bit 7 (128u) whenever k32 pending_mode, transition_mode, resync_settle_ticks, or S35 auto-off is active. */
__attribute__((visibility("default")))
u32 k32_og_rec_start_blocked_reason_hook(void) {
    u32 reason = k32_og_rec_start_blocked_reason_orig();
    if (__atomic_load_n(&g_k32.pending_mode, __ATOMIC_ACQUIRE) != 0u ||
        __atomic_load_n(&g_k32.transition_mode, __ATOMIC_ACQUIRE) != 0u ||
        __atomic_load_n(&g_k32.resync_settle_ticks, __ATOMIC_ACQUIRE) != 0u ||
        __atomic_load_n(&g_s35_pending.active, __ATOMIC_ACQUIRE) != 0u ||
        __atomic_load_n(&g_s35_pending.dispatching, __ATOMIC_ACQUIRE) != 0u) {
        reason |= 128u;
    }
    return reason;
}

/* v6.26: Lock-free carrier-busy predicate for LTC S&Q TC catch-up FSM (MEDIUM-2).
 * True while 3.2K 100p / S35 4K 3:2 async resync or S35->FF 2-stage switch is in flight. */
__attribute__((visibility("default")))
int k32_carrier_busy(void) {
    return (__atomic_load_n(&g_k32.pending_mode, __ATOMIC_ACQUIRE) != 0u ||
            __atomic_load_n(&g_k32.transition_mode, __ATOMIC_ACQUIRE) != 0u ||
            __atomic_load_n(&g_k32.resync_settle_ticks, __ATOMIC_ACQUIRE) != 0u ||
            __atomic_load_n(&g_s35_pending.active, __ATOMIC_ACQUIRE) != 0u ||
            __atomic_load_n(&g_s35_pending.dispatching, __ATOMIC_ACQUIRE) != 0u) ? 1 : 0;
}

/* Fix A2 (v6.11, +0 B PH[26]): Entry hook on PH[26] og_tick_is_idle().
 * Keeps tick_worker at 50 Hz (20 ms) while k32 pending_mode / transition_mode / resync_settle_ticks / staged_mode
 * OR S35->FF 2-stage auto-off sequencer is active. */
__attribute__((visibility("default")))
int k32_og_tick_is_idle_hook(void) {
    if (__atomic_load_n(&g_k32.pending_mode, __ATOMIC_ACQUIRE) != 0u ||
        __atomic_load_n(&g_k32.transition_mode, __ATOMIC_ACQUIRE) != 0u ||
        __atomic_load_n(&g_k32.resync_settle_ticks, __ATOMIC_ACQUIRE) != 0u ||
        __atomic_load_n(&g_k32.staged_mode, __ATOMIC_ACQUIRE) != 0u ||
        __atomic_load_n(&g_s35_pending.active, __ATOMIC_ACQUIRE) != 0u ||
        __atomic_load_n(&g_s35_pending.dispatching, __ATOMIC_ACQUIRE) != 0u) {
        return 0;
    }
    return k32_og_tick_is_idle_orig();
}

/* Fix A3 (v6.11, +0 B PH[26]): Entry hook on PH[26] finish_switch_cycle(native_err, obs).
 *   - Round-2 HIGH-1: Clears pending_mode + pending_stale_ticks immediately whenever native_err != 0
 *     OR og_movie_complete() entered recover() (ad_phase != 0u) OR switch did not retire OG/4KFF
 *     (ad_applied_mode != 0u || og_r358_ff_active()), eliminating any permanent REC wedge!
 *   - On clean retired completion (ad_phase == AD_IDLE && ad_applied_mode == 0 && !r358_ff && !rec && !writer),
 *     immediately invokes k32_idle_tick_cleanup_core(0u) on the exact completion tick. */
__attribute__((visibility("default")))
void k32_finish_switch_cycle_hook(int native_err, const void *obs) {
    k32_finish_switch_cycle_orig(native_err, obs);
    if (native_err != 0 ||
        __atomic_load_n(&ad_phase, __ATOMIC_ACQUIRE) != 0u ||
        __atomic_load_n(&ad_applied_mode, __ATOMIC_ACQUIRE) != 0u ||
        og_r358_ff_active()) {
        __atomic_store_n(&g_k32.pending_mode, 0u, __ATOMIC_RELEASE);
        __atomic_store_n(&g_k32.pending_stale_ticks, 0u, __ATOMIC_RELEASE);
        return;
    }
    if (!__atomic_load_n(&ad_rec_active, __ATOMIC_ACQUIRE) &&
        !__atomic_load_n(&ad_writer_busy, __ATOMIC_ACQUIRE)) {
        k32_idle_tick_k32_body();
    }
}

/* Fix A3 safety (v6.11, +0 B PH[26]): Entry hooks on PH[26] fail_current_switch & abort_active_phase.
 * Immediately clear pending_mode, resync_settle_ticks & g_s35_pending on any switch timeout/failure/MR-abort! */
__attribute__((visibility("default")))
void k32_fail_current_switch_hook(int native_err) {
    __atomic_store_n(&g_k32.pending_mode, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&g_k32.pending_stale_ticks, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&g_k32.resync_settle_ticks, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&g_k32.resync_cp_seen, 0u, __ATOMIC_RELEASE);
    s35_pending_clear(1u);
    k32_fail_current_switch_orig(native_err);
}

__attribute__((visibility("default")))
void k32_abort_active_phase_hook(int bump_context) {
    __atomic_store_n(&g_k32.pending_mode, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&g_k32.pending_stale_ticks, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&g_k32.resync_settle_ticks, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&g_k32.resync_cp_seen, 0u, __ATOMIC_RELEASE);
    s35_pending_clear(1u);
    k32_abort_active_phase_orig(bump_context);
}

/* Chained into Stage 1C Warm Suspend / Resume power chain (after ltc, before stock 0x34b84b0/a5c0/a328).
 * Guarantees 0x8092090C PCIe IPC is NEVER sent during suspend and clears any in-flight pending/settle state! */
__attribute__((visibility("default")))
void k32_power_off_run_hook(void *seq) {
    __atomic_store_n(&g_k32.suspended, 1u, __ATOMIC_RELEASE);
    __atomic_store_n(&g_k32.pcie_gen2, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&g_k32.pending_mode, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&g_k32.pending_stale_ticks, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&g_k32.transition_mode, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&g_k32.resync_settle_ticks, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&g_k32.resync_cp_seen, 0u, __ATOMIC_RELEASE);
    s35_pending_clear(1u);
    prev_k32_power_off_run(seq);
}

__attribute__((visibility("default")))
void k32_power_on_run_hook(void *seq) {
    prev_k32_power_on_run(seq);
    __atomic_store_n(&g_k32.suspended, 0u, __ATOMIC_RELEASE);
}

__attribute__((visibility("default")))
void k32_power_off_cancel_run_hook(void *seq) {
    prev_k32_power_off_cancel_run(seq);
    __atomic_store_n(&g_k32.suspended, 0u, __ATOMIC_RELEASE);
}

/* Record Setting & Rec Frame Rate menu virtualization (mode 9 ONLY — zero overrides on mode 10!):
 *   item 220 (200M 4:2:2) -> 280M 4:2:2 10bit (text 0x0200A4CF, r8 0x02003B2A, r9 0x02003BDB)
 *   item 221 (150M 4:2:0) -> 200M 4:2:0 10bit (text 0x0200A4C7, r8 0x02003AA6, r9 0x02003AA7)
 *   item 150 (50p)        -> 100p             (text 0x0200A1E6, r8 0x02003A6A, r9 0x02003A6B) */
__attribute__((visibility("default")))
u32 k32_item_res(u32 item, u32 kind) {
    if (!k32_is_live_active())
        return 0u;
    if (item == 220u)
        return kind == 0u ? 0x0200a4cfu : (kind == 1u ? 0x02003b2au : 0x02003bdbu);
    if (item == 221u)
        return kind == 0u ? 0x0200a4c7u : (kind == 1u ? 0x02003aa6u : 0x02003aa7u);
    if (item == 150u)
        return kind == 0u ? 0x0200a1e6u : (kind == 1u ? 0x02003a6au : 0x02003a6bu);
    return 0u;
}

/* Diagnostic helpers for offline Unicorn tests */
__attribute__((visibility("default")))
u32 k32_diag_get_state(u32 which) {
    if (which >= 12u && which < 20u)
        return (u32)__atomic_load_n(&g_k32.slot_mode[which - 12u], __ATOMIC_ACQUIRE);
    switch (which) {
    case 0u: return __atomic_load_n(&g_k32.active_mode, __ATOMIC_ACQUIRE);
    case 1u: return __atomic_load_n(&g_k32.pcie_gen2, __ATOMIC_ACQUIRE);
    case 2u: return __atomic_load_n(&g_k32.pcie_ipc_count, __ATOMIC_ACQUIRE);
    case 3u: return __atomic_load_n(&g_k32.pcie_last_gen, __ATOMIC_ACQUIRE);
    case 4u: return __atomic_load_n(&g_k32.mpr_mode_sent, __ATOMIC_ACQUIRE);
    case 5u: return __atomic_load_n(&g_k32.mpr_set_count, __ATOMIC_ACQUIRE);
    case 6u: return __atomic_load_n(&g_k32.suspended, __ATOMIC_ACQUIRE);
    case 7u: return __atomic_load_n(&g_k32.row_installed, __ATOMIC_ACQUIRE);
    case 8u: {
        u32 bits = 0u;
        for (u32 i = 0u; i < 8u; ++i) {
            if (k32_mode_valid(__atomic_load_n(&g_k32.slot_mode[i], __ATOMIC_ACQUIRE)))
                bits |= (1u << i);
        }
        return bits;
    }
    case 9u:  return __atomic_load_n(&g_k32.active_slot, __ATOMIC_ACQUIRE);
    case 10u: return __atomic_load_n(&g_k32.mr_pre_active, __ATOMIC_ACQUIRE);
    case 11u: return __atomic_load_n(&g_k32.slot_override, __ATOMIC_ACQUIRE);
    case 20u: return __atomic_load_n(&g_k32.pending_mode, __ATOMIC_ACQUIRE);
    case 21u: return __atomic_load_n(&g_k32.transition_mode, __ATOMIC_ACQUIRE);
    case 22u: return __atomic_load_n(&g_k32.pending_stale_ticks, __ATOMIC_ACQUIRE);
    case 23u: return __atomic_load_n(&g_k32.resync_settle_ticks, __ATOMIC_ACQUIRE);
    case 24u: return __atomic_load_n(&g_k32.resync_cp_seen, __ATOMIC_ACQUIRE);
    default:  return 0u;
    }
}

_Static_assert(sizeof(s35_pending_t) == 12u * sizeof(u32), "s35_pending_t must be 12 u32 words");

__attribute__((visibility("default")))
u32 s35_diag_get_state(u32 which) {
    if (which >= 12u)
        return 0u;
    const volatile u32 *w = (const volatile u32 *)&g_s35_pending;
    return __atomic_load_n(&w[which], __ATOMIC_ACQUIRE);
}

__attribute__((visibility("default")))
void k32_diag_set_active_for_test(u32 active, u32 mr_bits) {
    int slot = k32_current_mr_slot_idx();
    u32 mode = (active == OG_S35_4K_32) ? OG_S35_4K_32 : (active ? OG_32K_100P : 0u);
    uint8_t fill_m = (uint8_t)(mode ? mode : OG_32K_100P);
    __atomic_store_n(&g_k32.persist_loaded, 1u, __ATOMIC_RELEASE);
    for (u32 i = 0u; i < 8u; ++i) {
        __atomic_store_n(&g_k32.slot_mode[i], ((mr_bits >> i) & 1u) ? fill_m : 0u, __ATOMIC_RELEASE);
    }
    __atomic_store_n(&g_k32.active_slot, (u32)(slot >= 0 ? slot : 0), __ATOMIC_RELEASE);
    __atomic_store_n(&g_k32.slot_override, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&g_k32.mr_pre_active, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&g_k32.mr_pre_want_mode, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&g_k32.mr_pre_promoted, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&g_k32.transition_mode, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&g_k32.pending_mode, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&g_k32.pending_stale_ticks, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&g_k32.resync_settle_ticks, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&g_k32.resync_cp_seen, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&g_k32.active_mode, mode, __ATOMIC_RELEASE);
}

/* =========================================================================
 * Pure-PIC AArch64 Trampolines (0 LSE, 0 RCPC, 0 FP/SIMD, strict x29 FP!)
 * ========================================================================= */
__asm__(
    /* 1) og_movie_adapter_active_mode entry hook (replaces `stp x29, x30, [sp, #-0x20]!`):
     *    Returns OG_32K_100P (9) or OG_S35_4K_32 (10) when live-active, else resumes mainline. */
    ".section .text.k32_active_mode_hook,\"ax\",%progbits\n"
    ".balign 4\n"
    ".global k32_og_movie_adapter_active_mode_hook\n"
    ".type k32_og_movie_adapter_active_mode_hook, %function\n"
    "k32_og_movie_adapter_active_mode_hook:\n"
    "  stp  x29, x30, [sp, #-16]!\n"
    "  mov  x29, sp\n"
    "  bl   k32_live_active_mode\n"
    "  ldp  x29, x30, [sp], #16\n"
    "  cbz  w0, 1f\n"
    "  ret\n"
    "1:\n"
    "  stp  x29, x30, [sp, #-0x20]!\n"
    "  b    orig_og_movie_adapter_active_mode_plus4\n"
    ".size k32_og_movie_adapter_active_mode_hook, .-k32_og_movie_adapter_active_mode_hook\n"

    /* 2) og_native_option_predicate entry hook (replaces `cmp w0, #0x23b`):
     *    Maps ALL 9 custom MID 34 dis_ids (0xffef, 0xffee, 0xfffe, 0xfff0, 0xfffd,
     *    0xfffa, 0xfff9, 0xfffc, 0xfffb) to Option-1A/2A S35-ungray predicates in PH[28]. */
    ".section .text.k32_option_pred_hook,\"ax\",%progbits\n"
    ".balign 4\n"
    ".global k32_native_option_predicate_hook\n"
    ".type k32_native_option_predicate_hook, %function\n"
    "k32_native_option_predicate_hook:\n"
    "  mov  w8, #0xffef\n"
    "  cmp  w0, w8\n"
    "  b.eq .Lk32_p_k32\n"
    "  mov  w8, #0xffee\n"
    "  cmp  w0, w8\n"
    "  b.eq .Lk32_p_k32\n"
    "  mov  w8, #0xfffe\n"
    "  cmp  w0, w8\n"
    "  b.eq .Lk32_p_og\n"
    "  mov  w8, #0xfff0\n"
    "  cmp  w0, w8\n"
    "  b.eq .Lk32_p_35k_og\n"
    "  mov  w8, #0xfffd\n"
    "  cmp  w0, w8\n"
    "  b.eq .Lk32_p_hd\n"
    "  mov  w8, #0xfffa\n"
    "  cmp  w0, w8\n"
    "  b.eq .Lk32_p_58k_4k\n"
    "  mov  w8, #0xfff9\n"
    "  cmp  w0, w8\n"
    "  b.eq .Lk32_p_58k_hd\n"
    "  mov  w8, #0xfffc\n"
    "  cmp  w0, w8\n"
    "  b.eq .Lk32_p_ff_s4k\n"
    "  mov  w8, #0xfffb\n"
    "  cmp  w0, w8\n"
    "  b.eq .Lk32_p_ff_hs4k\n"
    "  cmp  w0, #0x23b\n"
    "  b    orig_og_native_option_predicate_plus4\n"
    ".Lk32_p_k32:\n"
    "  adrp x0, k32_menu_disabled\n"
    "  add  x0, x0, :lo12:k32_menu_disabled\n"
    "  ret\n"
    ".Lk32_p_og:\n"
    "  adrp x0, s35_menu_disabled_legacy_og\n"
    "  add  x0, x0, :lo12:s35_menu_disabled_legacy_og\n"
    "  ret\n"
    ".Lk32_p_35k_og:\n"
    "  adrp x0, s35_menu_disabled_35k_og\n"
    "  add  x0, x0, :lo12:s35_menu_disabled_35k_og\n"
    "  ret\n"
    ".Lk32_p_hd:\n"
    "  adrp x0, s35_menu_disabled_hd\n"
    "  add  x0, x0, :lo12:s35_menu_disabled_hd\n"
    "  ret\n"
    ".Lk32_p_58k_4k:\n"
    "  adrp x0, s35_menu_disabled_58k_4k\n"
    "  add  x0, x0, :lo12:s35_menu_disabled_58k_4k\n"
    "  ret\n"
    ".Lk32_p_58k_hd:\n"
    "  adrp x0, s35_menu_disabled_58k_hd\n"
    "  add  x0, x0, :lo12:s35_menu_disabled_58k_hd\n"
    "  ret\n"
    ".Lk32_p_ff_s4k:\n"
    "  adrp x0, s35_menu_disabled_ff_s4k\n"
    "  add  x0, x0, :lo12:s35_menu_disabled_ff_s4k\n"
    "  ret\n"
    ".Lk32_p_ff_hs4k:\n"
    "  adrp x0, s35_menu_disabled_ff_hs4k\n"
    "  add  x0, x0, :lo12:s35_menu_disabled_ff_hs4k\n"
    "  ret\n"
    ".size k32_native_option_predicate_hook, .-k32_native_option_predicate_hook\n"

    /* 3) 0x35F8DF8 format_wire hook (chains before PH[26] port_58k_format_wire):
     *    Writes 0xAC (mode 9) or 0xAB (mode 10) into message[19] (FP+0x4B),
     *    else tail-branches to port_58k_format_wire (5.8K 0xA9/0xAA + stock). */
    ".section .text.k32_format_wire_hook,\"ax\",%progbits\n"
    ".balign 4\n"
    ".global k32_format_wire_hook\n"
    ".type k32_format_wire_hook, %function\n"
    "k32_format_wire_hook:\n"
    "  ldr  w8, [x19, #4]\n"
    "  cmp  w8, #4\n"
    "  b.ne 2f\n"
    "  ldr  w8, [x19, #0x18]\n"
    "  mov  w9, #0x4655\n"
    "  movk w9, #0x4c4c, lsl #16\n"
    "  cmp  w8, w9\n"
    "  b.ne 2f\n"
    "  stp  x0, x30, [sp, #-16]!\n"
    "  bl   k32_wire_active\n"
    "  mov  w8, w0\n"
    "  ldp  x0, x30, [sp], #16\n"
    "  cmp  w8, #9\n"
    "  b.eq 3f\n"
    "  cmp  w8, #10\n"
    "  b.ne 2f\n"
    "  mov  w8, #0xab\n"
    "  b    4f\n"
    "3:\n"
    "  mov  w8, #0xac\n"
    "4:\n"
    "  strb w8, [x29, #0x4b]\n"
    "  ldrh w0, [x29, #0x3a]\n"
    "  b    k32_native_format_wire_cont\n"
    "2:\n"
    "  b    main_port_58k_format_wire\n"
    ".size k32_format_wire_hook, .-k32_format_wire_hook\n"

    /* 4) 0x361E568 / 0x361E65C SetMovieRecParam hooks (chain BEFORE PH[26] port_mpr_set_movie_param_1/2):
     *    Preserve x0..x7 across k32_before_set_movie_rec_param(x0) with strict standard FP frame. */
    ".section .text.k32_set_movie_param_hooks,\"ax\",%progbits\n"
    ".balign 4\n"
    ".global k32_set_movie_param_1_hook\n"
    ".type k32_set_movie_param_1_hook, %function\n"
    "k32_set_movie_param_1_hook:\n"
    "  stp  x29, x30, [sp, #-80]!\n"
    "  mov  x29, sp\n"
    "  stp  x0, x1, [sp, #16]\n"
    "  stp  x2, x3, [sp, #32]\n"
    "  stp  x4, x5, [sp, #48]\n"
    "  stp  x6, x7, [sp, #64]\n"
    "  bl   k32_before_set_movie_rec_param\n"
    "  ldp  x6, x7, [sp, #64]\n"
    "  ldp  x4, x5, [sp, #48]\n"
    "  ldp  x2, x3, [sp, #32]\n"
    "  ldp  x0, x1, [sp, #16]\n"
    "  ldp  x29, x30, [sp], #80\n"
    "  b    main_port_mpr_set_movie_param_1\n"
    ".size k32_set_movie_param_1_hook, .-k32_set_movie_param_1_hook\n"

    ".global k32_set_movie_param_2_hook\n"
    ".type k32_set_movie_param_2_hook, %function\n"
    "k32_set_movie_param_2_hook:\n"
    "  stp  x29, x30, [sp, #-80]!\n"
    "  mov  x29, sp\n"
    "  stp  x0, x1, [sp, #16]\n"
    "  stp  x2, x3, [sp, #32]\n"
    "  stp  x4, x5, [sp, #48]\n"
    "  stp  x6, x7, [sp, #64]\n"
    "  bl   k32_before_set_movie_rec_param\n"
    "  ldp  x6, x7, [sp, #64]\n"
    "  ldp  x4, x5, [sp, #48]\n"
    "  ldp  x2, x3, [sp, #32]\n"
    "  ldp  x0, x1, [sp, #16]\n"
    "  ldp  x29, x30, [sp], #80\n"
    "  b    main_port_mpr_set_movie_param_2\n"
    ".size k32_set_movie_param_2_hook, .-k32_set_movie_param_2_hook\n"

    /* 5) 0x35BD1F8 (infra_vdt_set_output_pin_format_param): force rate = 21 (100p) for
     *    VDT_OUT_YC_PIN_REC_MAIN (0x101) & VDT_OUT_YC_PIN_PROXY (0x303) ONLY when k32_wire_active() == 9. */
    ".section .text.k32_vdt_rate_hook,\"ax\",%progbits\n"
    ".balign 4\n"
    ".global k32_vdt_rate_hook\n"
    ".type k32_vdt_rate_hook, %function\n"
    "k32_vdt_rate_hook:\n"
    "  ldr  w0, [x29, #0x58]\n"
    "  cmp  w0, #0x101\n"
    "  b.eq 2f\n"
    "  cmp  w0, #0x303\n"
    "  b.ne 1f\n"
    "2:\n"
    "  stp  x1, x2, [sp, #-32]!\n"
    "  stp  x3, x30, [sp, #16]\n"
    "  bl   k32_wire_active\n"
    "  mov  w9, w0\n"
    "  ldp  x3, x30, [sp, #16]\n"
    "  ldp  x1, x2, [sp], #32\n"
    "  cmp  w9, #9\n"
    "  b.ne 1f\n"
    "  mov  w0, #21\n"
    "  b    k32_native_vdt_rate_cont\n"
    "1:\n"
    "  ldr  w0, [x19, #0xc]\n"
    "  b    k32_native_vdt_rate_cont\n"
    ".size k32_vdt_rate_hook, .-k32_vdt_rate_hook\n"

    /* 6) 0x3619810 (convert2MovieMainParams unified epilogue):
     *    Align remaining-time & rate-check outputs (*x21 = 8 100p, *x20 = 46/22 280M/200M) for mode 9 ONLY. */
    ".section .text.k32_conv_main_hook,\"ax\",%progbits\n"
    ".balign 4\n"
    ".global k32_convert_main_params_epilogue\n"
    ".type k32_convert_main_params_epilogue, %function\n"
    "k32_convert_main_params_epilogue:\n"
    "  bl   k32_is_live_active\n"
    "  cbz  w0, 1f\n"
    "  cbz  x19, 1f\n"
    "  cbz  x20, 1f\n"
    "  cbz  x21, 1f\n"
    "  ldr  w1, [x21]\n"
    "  cmp  w1, #5\n"
    "  b.ne 1f\n"
    "  ldr  w0, [x19]\n"
    "  cmp  w0, #5\n"
    "  ccmp w0, #7, #4, ne\n"
    "  b.ne 1f\n"
    "  mov  w1, #8\n"
    "  str  w1, [x21]\n"
    "  mov  w2, #46\n"
    "  mov  w3, #22\n"
    "  cmp  w0, #7\n"
    "  csel w2, w2, w3, eq\n"
    "  str  w2, [x20]\n"
    "1:\n"
    "  ldp  x19, x20, [sp, #0x10]\n"
    "  b    k32_native_convert_main_cont\n"
    ".size k32_convert_main_params_epilogue, .-k32_convert_main_params_epilogue\n"

    /* 7) 0x2442310 (translator_movie_rec_frame_rate::translate, case 6 = XAVC HS 4K):
     *    Display 100p (rate=6) on LiveView HUD & Main1 tile ONLY when mode 9 is active. */
    ".section .text.k32_hud_fps_hook,\"ax\",%progbits\n"
    ".balign 4\n"
    ".global k32_hud_fps_hook\n"
    ".type k32_hud_fps_hook, %function\n"
    "k32_hud_fps_hook:\n"
    "  stp  x1, x2, [sp, #-32]!\n"
    "  stp  x3, x30, [sp, #16]\n"
    "  bl   k32_is_live_active\n"
    "  mov  w9, w0\n"
    "  ldp  x3, x30, [sp, #16]\n"
    "  ldp  x1, x2, [sp], #32\n"
    "  cbz  w9, 1f\n"
    "  mov  w0, #6\n"
    "  b    k32_native_hud_fps_cont\n"
    "1:\n"
    "  ldr  w0, [x20, #0xf8]\n"
    "  b    k32_native_hud_fps_cont\n"
    ".size k32_hud_fps_hook, .-k32_hud_fps_hook\n"

    /* 8) 0x1C364C8 (HS Rec Setting getter tail after model_lock release):
     *    Normalize hidden 50p bitrates (16->8 for 4:2:2; 21/26->12 for 4:2:0) ONLY for mode 9. */
    ".section .text.k32_hs_rec_norm_hook,\"ax\",%progbits\n"
    ".balign 4\n"
    ".global k32_hs_rec_setting_get_tail\n"
    ".type k32_hs_rec_setting_get_tail, %function\n"
    "k32_hs_rec_setting_get_tail:\n"
    "  cmp  w20, #16\n"
    "  ccmp w20, #21, #4, ne\n"
    "  ccmp w20, #26, #4, ne\n"
    "  b.ne 1f\n"
    "  bl   k32_is_live_active\n"
    "  cbz  w0, 1f\n"
    "  cmp  w20, #16\n"
    "  mov  w0, #8\n"
    "  mov  w1, #12\n"
    "  csel w20, w0, w1, eq\n"
    "1:\n"
    "  mov  w0, w20\n"
    "  b    k32_native_hs_rec_setting_get_cont\n"
    ".size k32_hs_rec_setting_get_tail, .-k32_hs_rec_setting_get_tail\n"

    /* 9) 0x1C0F12C (menu item visibility gate): hide 100M/75M/45M (items 222..224) ONLY for mode 9. */
    ".section .text.k32_item_vis_hook,\"ax\",%progbits\n"
    ".balign 4\n"
    ".global k32_item_visible_hook\n"
    ".type k32_item_visible_hook, %function\n"
    "k32_item_visible_hook:\n"
    "  sub  w3, w1, #222\n"
    "  cmp  w3, #2\n"
    "  b.hi 1f\n"
    "  stp  x0, x1, [sp, #-32]!\n"
    "  str  x30, [sp, #16]\n"
    "  bl   k32_is_live_active\n"
    "  ldr  x30, [sp, #16]\n"
    "  cbnz w0, 2f\n"
    "  ldp  x0, x1, [sp], #32\n"
    "1:\n"
    "  mov  w3, #0x15d8\n"
    "  b    k32_native_item_visible_cont\n"
    "2:\n"
    "  add  sp, sp, #32\n"
    "  mov  w0, #0\n"
    "  ret\n"
    ".size k32_item_visible_hook, .-k32_item_visible_hook\n"

    /* 10) 0x1C10CD4 / 0x1C0DF90 / 0x1C10A34 / 0x1C10B34:
     *     Remap items 220/221/150 -> native 280M 4:2:2 / 200M 4:2:0 / 100p ONLY for mode 9. */
    ".section .text.k32_item_res_hooks,\"ax\",%progbits\n"
    ".balign 4\n"
    ".global k32_item_text_hook\n"
    ".type k32_item_text_hook, %function\n"
    "k32_item_text_hook:\n"
    "  mov  w2, #0\n"
    "  adr  x3, .Lk32_nat_item_text\n"
    "  b    .Lk32_res_dispatch\n"
    ".size k32_item_text_hook, .-k32_item_text_hook\n"

    ".global k32_item_text_raw_hook\n"
    ".type k32_item_text_raw_hook, %function\n"
    "k32_item_text_raw_hook:\n"
    "  mov  w2, #0\n"
    "  adr  x3, .Lk32_nat_item_text_raw\n"
    "  b    .Lk32_res_dispatch\n"
    ".size k32_item_text_raw_hook, .-k32_item_text_raw_hook\n"

    ".global k32_item_grid_r8_hook\n"
    ".type k32_item_grid_r8_hook, %function\n"
    "k32_item_grid_r8_hook:\n"
    "  mov  w2, #1\n"
    "  adr  x3, .Lk32_nat_item_grid_r8\n"
    "  b    .Lk32_res_dispatch\n"
    ".size k32_item_grid_r8_hook, .-k32_item_grid_r8_hook\n"

    ".global k32_item_grid_r9_hook\n"
    ".type k32_item_grid_r9_hook, %function\n"
    "k32_item_grid_r9_hook:\n"
    "  mov  w2, #2\n"
    "  adr  x3, .Lk32_nat_item_grid_r9\n"
    ".Lk32_res_dispatch:\n"
    "  sub  w4, w1, #220\n"
    "  cmp  w4, #1\n"
    "  b.ls .Lk32_res_hit\n"
    "  cmp  w1, #150\n"
    "  b.ne .Lk32_res_native\n"
    ".Lk32_res_hit:\n"
    "  stp  x0, x1, [sp, #-32]!\n"
    "  stp  x3, x30, [sp, #16]\n"
    "  mov  w0, w1\n"
    "  mov  w1, w2\n"
    "  bl   k32_item_res\n"
    "  ldp  x3, x30, [sp, #16]\n"
    "  cbnz w0, .Lk32_res_ret\n"
    "  ldp  x0, x1, [sp], #32\n"
    ".Lk32_res_native:\n"
    "  br   x3\n"
    ".Lk32_res_ret:\n"
    "  add  sp, sp, #32\n"
    "  ret\n"
    ".Lk32_nat_item_text:\n"
    "  stp  x29, x30, [sp, #-0x50]!\n"
    "  b    k32_native_item_text_cont\n"
    ".Lk32_nat_item_text_raw:\n"
    "  mov  w3, #0x2b36\n"
    "  b    k32_native_item_text_raw_cont\n"
    ".Lk32_nat_item_grid_r8:\n"
    "  stp  x29, x30, [sp, #-0x50]!\n"
    "  b    k32_native_item_grid_r8_cont\n"
    ".Lk32_nat_item_grid_r9:\n"
    "  stp  x29, x30, [sp, #-0x50]!\n"
    "  b    k32_native_item_grid_r9_cont\n"
    ".size k32_item_grid_r9_hook, .-k32_item_grid_r9_hook\n"

    /* 11) 0x18B7C08 (BL 0x183c8e0 in view_mp_af_window::send_to_mp_distributor):
     *     Verified via disassembly: x1 = x29 + 0x120 (8B header {0x11, size}), x2 = [x29 + 0x78]
     *     (AF window payload buffer s). When OG_S35_4K_32 (10) is live-active, set *(u32*)(x2 + 0x270) = 1u
     *     so CP cpActAfWindow skips its strict 16:9 assertion on 3:2 S35 4K readout. */
    ".section .text.s35_af_window_send_hook,\"ax\",%progbits\n"
    ".balign 4\n"
    ".global s35_af_window_send_hook\n"
    ".type s35_af_window_send_hook, %function\n"
    "s35_af_window_send_hook:\n"
    "  cbz  x2, 1f\n"
    "  stp  x29, x30, [sp, #-48]!\n"
    "  mov  x29, sp\n"
    "  stp  x0, x1, [sp, #16]\n"
    "  str  x2, [sp, #32]\n"
    "  bl   k32_live_active_mode\n"
    "  mov  w9, w0\n"
    "  ldr  x2, [sp, #32]\n"
    "  ldp  x0, x1, [sp, #16]\n"
    "  ldp  x29, x30, [sp], #48\n"
    "  cmp  w9, #10\n"
    "  b.ne 1f\n"
    "  mov  w9, #1\n"
    "  str  w9, [x2, #0x270]\n"
    "1:\n"
    "  b    k32_native_mp_send\n"
    ".size s35_af_window_send_hook, .-s35_af_window_send_hook\n"

    /* 12) Fix A2/A3 (+0 B PH[26]): Displaced-prologue orig trampolines for PH[26] entry hooks
     *     (og_rec_start_blocked_reason, og_tick_is_idle, finish_switch_cycle, fail_current_switch,
     *     abort_active_phase). Pure 2-insn PIC stubs: 0 LSE, 0 RCPC, 0 FP/SIMD, 0 x29 writes. */
    ".section .text.k32_fixa_orig_tramps,\"ax\",%progbits\n"
    ".balign 4\n"
    ".global k32_og_rec_start_blocked_reason_orig\n"
    ".type k32_og_rec_start_blocked_reason_orig, %function\n"
    "k32_og_rec_start_blocked_reason_orig:\n"
    "  stp  x29, x30, [sp, #-0x20]!\n"
    "  b    orig_og_rec_start_blocked_reason_plus4\n"
    ".size k32_og_rec_start_blocked_reason_orig, .-k32_og_rec_start_blocked_reason_orig\n"

    ".global k32_og_tick_is_idle_orig\n"
    ".type k32_og_tick_is_idle_orig, %function\n"
    "k32_og_tick_is_idle_orig:\n"
    "  stp  x29, x30, [sp, #-0x10]!\n"
    "  b    orig_og_tick_is_idle_plus4\n"
    ".size k32_og_tick_is_idle_orig, .-k32_og_tick_is_idle_orig\n"

    ".global k32_finish_switch_cycle_orig\n"
    ".type k32_finish_switch_cycle_orig, %function\n"
    "k32_finish_switch_cycle_orig:\n"
    "  stp  x29, x30, [sp, #-0x30]!\n"
    "  b    orig_finish_switch_cycle_plus4\n"
    ".size k32_finish_switch_cycle_orig, .-k32_finish_switch_cycle_orig\n"

    ".global k32_fail_current_switch_orig\n"
    ".type k32_fail_current_switch_orig, %function\n"
    "k32_fail_current_switch_orig:\n"
    "  sub  sp, sp, #0x60\n"
    "  b    orig_fail_current_switch_plus4\n"
    ".size k32_fail_current_switch_orig, .-k32_fail_current_switch_orig\n"

    ".global k32_abort_active_phase_orig\n"
    ".type k32_abort_active_phase_orig, %function\n"
    "k32_abort_active_phase_orig:\n"
    "  stp  x29, x30, [sp, #-0x10]!\n"
    "  b    orig_abort_active_phase_plus4\n"
    ".size k32_abort_active_phase_orig, .-k32_abort_active_phase_orig\n"
);

#if defined(__clang__) && defined(__aarch64__)
#pragma clang attribute pop
#endif
