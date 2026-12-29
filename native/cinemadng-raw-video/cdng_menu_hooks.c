/* Native 4-Row Independent Movie-Mode CinemaDNG RAW MenuDB,
 * Full `Shooting > Image Quality/Rec` Grey-Out Interlock & Movie REC Interception Hooks.
 *
 * Designed for Stage 1C PH[28] RX / PH[29] RW, 100% freestanding PIC/ASLR-safe:
 *   - Compiles with: -target aarch64-freestanding-none -mcpu=cortex_a53-neon-fp_armv8
 *     -mgeneral-regs-only -mno-outline-atomics -mstrict-align -mbranch-protection=none
 *     -fpie -Os -Wall -Wextra -Werror -ffreestanding -fno-builtin -fno-stack-protector
 *   - ZERO .data, ZERO static pointers, ZERO dynamic relocations, ZERO LSE atomics.
 *   - 4 Contiguous Movie-Only MenuDB Leaves inside Group 0 (`Shooting > Image Quality/Rec`,
 *     immediately below `慢和快设置` MID 75, ZERO added RELAs):
 *       [12] MID 154 (0x09a) @ 0x5929cb8: RAW视频       (`关` / `开`, 2 opts, 0x241/0x242)
 *       [13] MID  32 (0x020) @ 0x59145b8: RAW视频分辨率  (6 opts: `2.3K 16:9` / `3.5K OG 3:2` / `S35 4.6K 16:9` / `5.8K 1.2x` / `7K FF 16:9` / `7K 3:2 OG`, 0x7a..0x7d, 5652, 5653)
 *       [14] MID  30 (0x01e) @ 0x590a898: RAW视频帧率    (`24p / 25p / 30p / 50p / 60p`, 5 opts, 0x71..0x75, NTSC/PAL vis + live per-res disable)
 *       [15] MID  72 (0x048) @ 0x5911228: RAW压缩比      (`无压缩 (DNG)` / `RDC6压缩 (SRAW)`, 2 active opts 0x127 & 0x129; opt[1] 0x128 stock hidden col19=0)
 *   - Grey-out interlock:
 *       * When `RAW视频 == 关` (or not in Normal Movie Mode): MID 32, 30, 72 grey out with
 *         `"请先开启RAW视频。"` (or S&Q caution when in S&Q).
 *       * When `RAW视频 == 开` in Normal Movie Mode (`ap_cdng_interlock_active() == 1`):
 *         MID 34 (File Format), MID 35..71 (Movie Settings), MID 75..116 (S&Q Settings),
 *         MID 171..174 (Proxy Settings), MID 175 (APS-C S35) grey out with `"RAW视频开启时不可更改。"`.
 *       * `cdng_set_super_35mm_hook` permits ONLY `ap_cdng_want_apsc_val()` (`2`=OFF for FF 2.3K/3.5K OG)
 *         so our own carrier enforcer never self-blocks!
 *       * Layer 2 MPR RecStart guard (`cdng_rec_start_guard_43/44/45_hook`) delegates to
 *         `ap_cdng_should_block_mpr_rec_cmd()` so Photo Direct Movie REC (prop `0x10ff`) never freezes!
 *   - 100% stock passthrough on EVERY hook when `RAW视频 == 关` or outside Normal Movie Mode!
 */
#if defined(__clang__) && defined(__aarch64__)
#pragma clang attribute push (__attribute__((target("no-neon,no-fp-armv8,no-sha2,no-aes"))), apply_to = function)
#endif

#include <stddef.h>
#include <stdint.h>

/* UXC String IDs (exclusively allocated in 0x0204e8d0..0x0204e8fd; 0x0204e8f1/f2 unused) */
#define CDNG_SID_CAUTION_RAW_LOCK          0x0204e8d6u /* RAW视频开启时不可更改。 */
#define CDNG_SID_CAUTION_SQ_LOCK           0x0204e8d7u /* 请在常规动态影像模式下设置RAW视频。 */
#define CDNG_SID_CAUTION_ENABLE_RAW_FIRST  0x0204e8d8u /* 请先开启RAW视频。 */
#define CDNG_SID_EMPTY                     0x0200a003u

#define CDNG_INHIBIT_CAUTION_ID            0x0395u
#define CDNG_PRM_MOVIE_FILE_FORMAT         0x052cu
#define CDNG_MENU_PUB_FILE_FORMAT          34u         /* 0x0022: 文件格式 */
#define CDNG_SCR_1003_ID                   0x02D6u     /* scr7001_1003 controller id (+0x178) */
#define CDNG_EV_UI_TICK                    0x020F0000u /* UI tick event passed to vt+0x10 */
#define CDNG_PRM_ID_SCR1003_REFRESH        0x1b83u     /* scr7001_1003 in-place refresh PRM */

#pragma GCC visibility push(hidden)
/* PH[26] cdng_ap_bridge.c exports (bound dynamically from MAIN_CASE/ap_build.json) */
extern uint32_t ap_cdng_menu_get_mode(void);
extern void     ap_cdng_menu_set_mode(uint32_t raw);
extern void     ap_cdng_menu_commit(uint32_t alias);
extern int      ap_cdng_menu_is_disabled(void);
extern int      ap_cdng_sub_menu_is_disabled(void);
extern uint32_t ap_cdng_res_get(void);
extern void     ap_cdng_res_set(uint32_t raw);
extern void     ap_cdng_res_commit(uint32_t alias);
extern uint32_t ap_cdng_fps_get(void);
extern void     ap_cdng_fps_set(uint32_t raw);
extern void     ap_cdng_fps_commit(uint32_t alias);
extern uint32_t ap_cdng_comp_get(void);
extern void     ap_cdng_comp_set(uint32_t raw);
extern void     ap_cdng_comp_commit(uint32_t alias);
extern uint32_t ap_cdng_option_disabled_reason(uint32_t alias);
extern uint32_t ap_cdng_want_apsc_val(void);
extern int      ap_cdng_interlock_active(void);
extern int      ap_cdng_should_block_stock_rec(void);
extern int      ap_cdng_should_block_mpr_rec_cmd(void);
extern int      ap_cdng_is_recording(void);
extern int      ap_cdng_on_rec_trigger(void);

/* Stock / mainline callbacks chained when RAW视频 == 关 */
extern uint32_t stock_is_item_disabled_direct(void *menu_db, uint32_t pub_id); /* 0x01c0e334 */
extern int      stock_leaf_0022_disabled(void);                                /* 0x01c83604 */
extern int      stock_sub_0023_disabled(void);                                 /* 0x01c835cc */
extern int      stock_sub_004b_disabled(void);                                 /* 0x01c7e3bc */
extern int      main_leaf_00ac_disabled(void);                                 /* port_proxy_leaf_disabled */
extern int      stock_leaf_00ad_disabled(void);                                /* 0x01c7b47c */
extern int      stock_leaf_00ae_disabled(void);                                /* 0x01c7b32c */
extern int      main_leaf_00af_disabled(void);                                 /* port_apsc_leaf_disabled */
extern void     main_toggle_super_35mm(void *ctx);                             /* port_toggle_super_35mm */
extern void     main_set_super_35mm(void *ctx, uint32_t val);                  /* port_set_super_35mm */

/* Caution & REC chain targets */
extern void     native_inhibit_caution_set(void *mgr, const uint16_t *cid); /* 0x019225e4 */
extern void     stock_inhibit_caution_clear(void *mgr, uint32_t id);        /* 0x01922274 */
extern void    *native_caution_mgr_ptr;                                     /* 0x075aabb8 */
extern void     prev_inhibit_caution_get_data(void *mgr, void *arg1, void *out_buf);
extern void     prev_inhibit_caution_clear(void *mgr, uint32_t id);

extern void     main_rec_start_entry(void *ctx);                            /* port_rec_start_entry */
extern void     main_rec_start_entry_alt(void);                             /* port_rec_start_entry_alt */
extern void     main_rec_start_guard_43(uint64_t mgr, uint32_t id, uint64_t data, uint32_t flags);
extern void     main_rec_start_guard_44(uint64_t mgr, uint32_t id, uint64_t data, uint32_t flags);
extern void     main_rec_start_guard_45(uint64_t mgr, uint32_t id, uint64_t data, uint32_t flags);
#ifdef STAGE1C_DREC_4KFF
extern int      drec_4kff_on_rec_start_43(uint64_t mgr, uint32_t id, uint64_t data, uint32_t flags);
extern int      drec_4kff_is_active(void);
#endif
extern void     main_update_rec_frame_lcd(uint8_t *presenter);              /* r355_update_rec_frame_lcd */
extern void     main_update_rec_frame_evf(uint8_t *presenter);              /* r355_update_rec_frame_evf */

/* Leaf & Submenu static anchor addresses (resolved PC-relatively via linker script) */
extern uint8_t  cdng_menu_009a_leaf_va;  /* 0x05929cb8 (MID 154 RAW视频) */
extern uint8_t  cdng_menu_0020_leaf_va;  /* 0x059145b8 (MID  32 RAW视频分辨率, in_MenuDB_ctor=False) */
extern uint8_t  cdng_menu_001e_leaf_va;  /* 0x0590a898 (MID  30 RAW视频帧率, in_MenuDB_ctor=False) */
extern uint8_t  cdng_menu_0048_leaf_va;  /* 0x05911228 (MID  72 RAW压缩比) */
extern uint8_t  stock_leaf_0022_addr;    /* 0x0594df48 (MID  34 文件格式) */
extern uint8_t  stock_sub_0023_addr;     /* 0x05937460 (MID  35 动态影像设置) */
extern uint8_t  stock_sub_004b_addr;     /* 0x05940218 (MID  75 慢和快设置) */
extern uint8_t  stock_sub_00ab_addr;     /* 0x05953e48 (MID 171 Proxy设置) */
extern uint8_t  stock_leaf_00ac_addr;    /* 0x05978830 (MID 172 Proxy录制) */
extern uint8_t  stock_leaf_00ad_addr;    /* 0x0597a3d0 (MID 173 Proxy文件格式) */
extern uint8_t  stock_leaf_00ae_addr;    /* 0x059770a0 (MID 174 Proxy记录设置) */
extern uint8_t  stock_leaf_00af_addr;    /* 0x05915f88 (MID 175 APS-C/S35拍摄) */

/* Pre-RAW Snapshot & Restore Engine PH[26] + stock bindings (resolved PC-relatively, zero GOT) */
extern int      og_native_menu_commit(uint32_t alias);
extern uint64_t cdng_og_native_menu_commit_orig_cont(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3,
                                                     uint64_t a4, uint64_t a5, uint64_t a6, uint64_t a7);
extern int      og_r358_commit_ff(uint32_t alias);           /* PH[26] R358 slot_enter/stock_commit/post_dispatch/slot_exit */
extern void     og_movie_adapter_before_stock_commit(uint32_t alias); /* PH[26] save carrier + restore stock/4KFF bitrate */
extern uint32_t og_movie_adapter_active_mode(void);
extern int      og_movie_adapter_busy(void);
extern int      og_r358_ff_active(void);
extern uint32_t og_deferred_custom_raw(void);
extern int      og_live_movie_active(void);
extern int      og_sq_mode_active(void);
extern int      og_sq_ff_parked(void);                       /* PH[26] 1 iff S&Q & cap_fps not 50/60 */
extern int      og_native_menu_has_staged(void);             /* PH[26] 1 iff MID 34 selection staged */
extern int      ltc_is_syncing(void);                        /* PH[28] LTC sync guard */
extern void     sq_slots_restore_same_config_hook(uint32_t alias); /* PH[28] live same_config slot restore */
extern const volatile uint32_t ad_mr_loading;                /* PH[27] adapter MR load in progress */
extern const volatile uint32_t ad_mr_recall_pending;         /* PH[27] adapter MR recall pending */
extern const volatile uint32_t ad_idle_settle_ticks;         /* PH[27] adapter idle settle countdown */
extern const volatile uint32_t ad_need_cp_verify;            /* PH[27] adapter pending CP verify */
extern const volatile uint64_t ad_req_id;                    /* PH[27] monotonic adapter_submit request id */
extern const volatile uint8_t  cdng_boot_synced;             /* PH[27] 1 once ap_cdng_poll synced cdng_cfg.bin */
extern const volatile uint32_t cdng_carrier_sync_pending;    /* PH[27] 1 while RAW shadow carrier enforce pending */
extern const volatile uint32_t r358_frontend_state[8];       /* 0x093133a8: [0]=phase, [1]=applied */
extern const volatile uint32_t r334_restore_state_sym[12];   /* 0x09314b90: [0]=loaded, [1]=wanted */
extern const volatile uint32_t *native_mr_slot_get(void);    /* 0x028ea800 */
extern const volatile uint32_t *native_mr_sub_get(void);     /* 0x028ea878 */
extern const volatile uint32_t *native_format_get(void);     /* 0x028f3ee0 (PRM 0x52c) */
extern const volatile uint32_t *native_hs_frame_get(void);   /* 0x028f3f58 (PRM 0x52f) */
extern const volatile uint32_t *native_frame_get(void);      /* 0x028f3f80 (PRM 0x530) */
extern const volatile uint32_t *native_shd_frame_get(void);  /* 0x028f3fa8 (PRM 0x531) */
extern const volatile uint32_t *native_si4k_frame_get(void); /* 0x028f3fd0 (PRM 0x532) */
extern const volatile uint32_t *native_ntsc_get(void);       /* 0x0290a420 */
extern const volatile uint32_t *native_proxy_get(void);      /* 0x028f5218 */
extern const volatile uint32_t *native_apsc_get(void);       /* 0x028f5290 (PRM 0x5aa .act @ 0x07fec918) */
extern const volatile uint32_t *native_apsc_set_get(void);   /* 0x028f52a4 (PRM 0x5aa .set @ 0x07fec920) */
extern void     native_s4k_frame_set(uint32_t raw);          /* 0x01ccb638 */
extern void     native_shd_frame_set(uint32_t raw);          /* 0x01ccb5b4 */
extern void     stock_proxy_commit(uint32_t alias);          /* 0x01cd75d0 */
extern void     stock_apsc_commit(uint32_t alias);           /* 0x01cd2fd8 */
extern void     stock_shd_frame_commit(uint32_t alias);      /* 0x01cd7190 */

/* MID 34 (文件格式) UI display lock & scr7001_1003 in-place refresh (shared Stage 1C bindings) */
extern uint32_t prev_cdng_get_menu_value_text(void *menu_db, uint32_t pub_id, void *out_var_container); /* -> stock 0x01c07fd0 */
extern int      prev_cdng_scr1003_vt10(void *ctrl, void *ev_ctx, uint32_t ev_id);                        /* -> stock 0x019d7310 */
extern void     lwb_native_menu_state_refresh_item(void *ctrl, uint32_t pub_id);                         /* 0x01c1ec5c */
extern void     ltc_stock_prm_lock(void *guard);                                                         /* 0x02ee71e8 */
extern void     ltc_stock_prm_unlock(void *guard);                                                       /* 0x02ee6ec4 */
extern void     ltc_stock_prm_notify(uint32_t prm_id);                                                   /* 0x0256d4ec */
extern volatile uint32_t *ltc_prm_scr1003_refresh_ptr(void);                                             /* 0x02916fa8 */
extern void    *ltc_prm_scr1003_refresh_meta(void);                                                      /* 0x02916fbc */
#pragma GCC visibility pop

/* Zero-initialized .bss globals */
static volatile uint32_t g_cdng_caution_kind;        /* 0=none, 1=raw_lock, 2=sq_lock, 3=enable_raw_first */
static volatile uint32_t g_cdng_rec_frame_lcd_forced;/* 1 while LCD red REC frame is driven by CDNG */
static volatile uint32_t g_cdng_rec_frame_evf_forced;/* 1 while EVF red REC frame is driven by CDNG */

/* Pure uint32_t caution string table (ZERO pointers -> 0 relocs under -fpie!) */
static const uint32_t cdng_caution_sids[3][4] = {
    { CDNG_SID_CAUTION_RAW_LOCK,         CDNG_SID_EMPTY, CDNG_SID_EMPTY, CDNG_SID_EMPTY }, /* kind 1 */
    { CDNG_SID_CAUTION_SQ_LOCK,          CDNG_SID_EMPTY, CDNG_SID_EMPTY, CDNG_SID_EMPTY }, /* kind 2 */
    { CDNG_SID_CAUTION_ENABLE_RAW_FIRST, CDNG_SID_EMPTY, CDNG_SID_EMPTY, CDNG_SID_EMPTY }, /* kind 3 */
};

/* ============================================================================
 * 1. Native 4-Row Independent RAW Menu Callbacks
 * ============================================================================ */
/* Row 1: MID 154 (0x09a @ 0x5929cb8) — RAW视频 (`关` / `开`) */
__attribute__((visibility("default")))
uint32_t cdng_menu_009a_get(void) {
    return ap_cdng_menu_get_mode();
}

__attribute__((visibility("default")))
void cdng_menu_009a_set(uint32_t raw) {
    ap_cdng_menu_set_mode(raw);
}

__attribute__((visibility("default")))
void cdng_menu_009a_commit(uint32_t alias) {
    ap_cdng_menu_commit(alias);
}

__attribute__((visibility("default")))
int cdng_menu_009a_disabled(void) {
    return ap_cdng_menu_is_disabled();
}

static uint32_t cdng_res_raw_to_alias(uint32_t raw) {
    if (raw == 0u) return 0x007au;
    if (raw == 1u) return 0x007bu;
    if (raw == 2u) return 0x007cu;
    if (raw == 3u) return 0x007du;
    if (raw == 4u) return 5652u;
    if (raw == 5u) return 5653u;
    return 0u;
}

/* Row 2: MID 32 (0x020 @ 0x59145b8) — RAW视频分辨率 (6-opt: 2.3K/3.5K OG/S35 4.6K/5.8K/7K FF/7K OG;
 * res >= 2 strictly requires RDC6 compression [comp == 2], 5.8K requires PAL 50p). */
__attribute__((visibility("default")))
uint32_t cdng_menu_0020_get(void) {
    uint32_t r = ap_cdng_res_get();
    if (r > 5u) r = 1u;
    if (ap_cdng_comp_get() != 2u && r >= 2u) r = 1u;
    return r;
}

__attribute__((visibility("default")))
void cdng_menu_0020_set(uint32_t raw) {
    if (raw > 5u) raw = 1u;
    if (ap_cdng_comp_get() != 2u && raw >= 2u) raw = 1u;
    uint32_t al = cdng_res_raw_to_alias(raw);
    if (raw >= 2u && (!al || ap_cdng_option_disabled_reason(al) != 0u)) raw = 1u;
    ap_cdng_res_set(raw);
}

__attribute__((visibility("default")))
void cdng_menu_0020_commit(uint32_t alias) {
    if (alias != 0x7au && alias != 0x7bu && alias != 0x7cu &&
        alias != 0x7du && alias != 5652u && alias != 5653u)
        return;
    if (ap_cdng_comp_get() != 2u && alias != 0x7au && alias != 0x7bu)
        return;
    if (ap_cdng_option_disabled_reason(alias) != 0u)
        return;
    ap_cdng_res_commit(alias);
}

__attribute__((visibility("default")))
int cdng_menu_0020_disabled(void) {
    return ap_cdng_sub_menu_is_disabled();
}

/* Row 3: MID 30 (0x01e @ 0x590a898) — RAW视频帧率 (`24p / 25p / 30p / 50p / 60p`, NTSC/PAL + resolution-guarded) */
__attribute__((visibility("default")))
uint32_t cdng_menu_001e_get(void) {
    return ap_cdng_fps_get();
}

__attribute__((visibility("default")))
void cdng_menu_001e_set(uint32_t raw) {
    uint32_t res = cdng_menu_0020_get();
    if (res == 1u && ap_cdng_comp_get() != 2u && raw == 5u) {
        /* 3.5K OG Uncompressed (DNG) removes NTSC 60p -> clamp to 30p (PAL 50p & RDC6 SRAW 60p kept) */
        raw = 3u;
    } else if (res == 3u) {
        /* 5.8K 1.2x: PAL 50p ONLY */
        raw = 4u;
    } else if (res == 4u) {
        /* 7K FF 16:9: 24/25/30p ONLY */
        if (raw == 4u) raw = 2u;
        else if (raw == 5u) raw = 3u;
    } else if (res == 5u) {
        /* 7K 3:2 OG: 24/25p ONLY */
        if (raw == 4u) raw = 2u;
        else if (raw == 3u || raw == 5u) raw = 1u;
    }
    ap_cdng_fps_set(raw);
}

__attribute__((visibility("default")))
void cdng_menu_001e_commit(uint32_t alias) {
    if (alias < 0x71u || alias > 0x75u) return;
    if (ap_cdng_option_disabled_reason(alias) != 0u) return;
    uint32_t res = cdng_menu_0020_get();
    if (res == 1u && ap_cdng_comp_get() != 2u && alias == 0x75u) return;
    if (res == 3u && alias != 0x74u) return;
    if (res == 4u && (alias == 0x74u || alias == 0x75u)) return;
    if (res == 5u && (alias == 0x73u || alias == 0x74u || alias == 0x75u)) return;
    ap_cdng_fps_commit(alias);
}

__attribute__((visibility("default")))
int cdng_menu_001e_disabled(void) {
    return ap_cdng_sub_menu_is_disabled();
}

/* Row 4: MID 72 (0x048 @ 0x5911228) — RAW压缩比 (2-mode: `无压缩 (DNG)` 0x127 / `RDC6压缩 (SRAW)` 0x129; opt[1] 0x128 removed) */
__attribute__((visibility("default")))
uint32_t cdng_menu_0048_get(void) {
    uint32_t c = ap_cdng_comp_get();
    return (c == 2u) ? 2u : 0u;
}

__attribute__((visibility("default")))
void cdng_menu_0048_set(uint32_t raw) {
    ap_cdng_comp_set((raw == 2u) ? 2u : 0u);
}

__attribute__((visibility("default")))
void cdng_menu_0048_commit(uint32_t alias) {
    if (alias != 0x127u && alias != 0x129u) return;
    ap_cdng_comp_commit(alias);
}

__attribute__((visibility("default")))
int cdng_menu_0048_disabled(void) {
    return ap_cdng_sub_menu_is_disabled();
}

/* ============================================================================
 * 2. Complete Grey-Out Interlock on Shooting > Image Quality/Rec Conflicting MIDs
 * ============================================================================ */
/* NOTE: MenuDB vt+0x8e0 (0x01c0e334) receives Sony PUBLIC ID (`pub_id`) in w1!
 * In appFw.so's pub_id <-> internal_mid table (0x03ed8dd0 / 0x03ed5c28), internal MID 158
 * and MID 159 share pub_id=0x9e, so for internal MID >= 159: `pub_id = internal_mid - 1`:
 *   - MID 32, 30, 72, 154             -> pub_id 32, 30, 72, 154 (our 4 RAW rows!)
 *   - MID 34 (File Format)            -> pub_id 34  (0x022)
 *   - MID 35..71 (Movie Settings)     -> pub_id 35..71
 *   - MID 75..116 (S&Q Settings)      -> pub_id 75..116
 *   - MID 171 (Proxy Settings)        -> pub_id 170 (0x0aa)  [sub+0x30 == NULL!]
 *   - MID 172..174 (Proxy children)   -> pub_id 171..173 (0x0ab..0x0ad)
 *   - MID 175 (APS-C/Super 35mm)      -> pub_id 174 (0x0ae)  [pub_id 175 is MID 176!] */
static int cdng_mid_is_conflicting(uint32_t pub_id) {
    if (pub_id == 34u || pub_id == 35u || pub_id == 75u || pub_id == 170u || pub_id == 174u)
        return 1;
    /* All submenu children of MID 35 (Movie Settings: pub 36..71), MID 75 (S&Q Settings: pub 76..116),
     * and MID 171 (Proxy Settings: pub 171..173) — protects My Menu & Fn Menu shortcuts too! */
    if (pub_id >= 36u && pub_id <= 71u)
        return 1;
    if (pub_id >= 76u && pub_id <= 116u)
        return 1;
    if (pub_id >= 171u && pub_id <= 173u)
        return 1;
    return 0;
}

/* MenuDB vt+0x8e0 (0x58f8348 & 0x58f8ef8, replacing 0x01c0e334):
 * Runs BEFORE Sony's cached leaf lookup (vt+0xb10), so toggling `RAW视频` immediately
 * greys out or restores both the 3 RAW sub-rows (MID 32/30/72) AND all 5 conflicting
 * stock items (including MID 171 / pub_id 170 Proxy Settings whose submenu+0x30 is NULL!).
 * Keeps MID 34 (pub_id 34) greyed/locked consistently in Still Photo & non-S&Q Playback
 * on MR slot 0 while RAW=ON so editing RAW's shadow format cannot erase pre-RAW snapshot!
 * 100% stock passthrough on all unrelated items! */
static int cdng_sq_is_slot0(void);
static int cdng_raw_mid34_locked(void) {
    if (ap_cdng_interlock_active())
        return 1;
    if (ap_cdng_menu_get_mode() != 0u && !og_sq_mode_active() && cdng_sq_is_slot0())
        return 1;
    return 0;
}

__attribute__((visibility("default")))
uint32_t cdng_is_item_disabled_direct_hook(void *menu_db, uint32_t pub_id) {
    if (pub_id == 154u) {
        return (uint32_t)ap_cdng_menu_is_disabled();
    }
    if (pub_id == 32u || pub_id == 30u || pub_id == 72u) {
        return (uint32_t)ap_cdng_sub_menu_is_disabled();
    }
    if (pub_id == CDNG_MENU_PUB_FILE_FORMAT && cdng_raw_mid34_locked()) {
        return 1u;
    }
    if (cdng_mid_is_conflicting(pub_id) && ap_cdng_interlock_active()) {
        return 1u;
    }
    return stock_is_item_disabled_direct(menu_db, pub_id);
}

/* Individual leaf & submenu RELA disabled hooks (covers cache rebuild & direct leaf+0xa8 calls) */
__attribute__((visibility("default")))
int cdng_leaf_0022_disabled(void) {
    if (cdng_raw_mid34_locked()) return 1;
    return stock_leaf_0022_disabled();
}

__attribute__((visibility("default")))
int cdng_sub_0023_disabled(void) {
    if (ap_cdng_interlock_active()) return 1;
    return stock_sub_0023_disabled();
}

__attribute__((visibility("default")))
int cdng_sub_004b_disabled(void) {
    if (ap_cdng_interlock_active()) return 1;
    return stock_sub_004b_disabled();
}

__attribute__((visibility("default")))
int cdng_leaf_00ac_disabled(void) {
    if (ap_cdng_interlock_active()) return 1;
    return main_leaf_00ac_disabled();
}

__attribute__((visibility("default")))
int cdng_leaf_00ad_disabled(void) {
    if (ap_cdng_interlock_active()) return 1;
    return stock_leaf_00ad_disabled();
}

__attribute__((visibility("default")))
int cdng_leaf_00ae_disabled(void) {
    if (ap_cdng_interlock_active()) return 1;
    return stock_leaf_00ae_disabled();
}

__attribute__((visibility("default")))
int cdng_leaf_00af_disabled(void) {
    if (ap_cdng_interlock_active()) return 1;
    return main_leaf_00af_disabled();
}

/* Custom-key APS-C S35 interlock while RAW视频 == 开 in Normal Movie Mode.
 * NOTE: Allow ONLY `val == ap_cdng_want_apsc_val()` (`2`=OFF for FF 2.3K/3.5K OG)
 * through so our own carrier enforcer NEVER self-blocks! */
__attribute__((visibility("default")))
void cdng_toggle_super_35mm_hook(void *ctx) {
    if (ap_cdng_interlock_active()) return;
    main_toggle_super_35mm(ctx);
}

__attribute__((visibility("default")))
void cdng_set_super_35mm_hook(void *ctx, uint32_t val) {
    if (ap_cdng_interlock_active() && val != ap_cdng_want_apsc_val()) return;
    main_set_super_35mm(ctx, val);
}

/* ============================================================================
 * 3. Inhibit Caution Prompts for Greyed-Out Leaves & Submenus
 * ============================================================================ */
void cdng_inhibit_caution_clear_hook(void *mgr, uint32_t id);

static int trigger_cdng_inhibit_caution(uint32_t kind) {
    void *mgr = native_caution_mgr_ptr;
    if (!mgr) return 0;
    uint16_t cid = (uint16_t)CDNG_INHIBIT_CAUTION_ID;
    /* Clear ALL shared 0x0395 owners via head of chain (cdng -> me_dbl -> lenswb ->
     * blbt -> usb -> ltc -> main -> stock) so stale downstream flags can never hijack the popup! */
    cdng_inhibit_caution_clear_hook(mgr, (uint32_t)cid);
    __atomic_store_n(&g_cdng_caution_kind, kind, __ATOMIC_RELEASE);
    native_inhibit_caution_set(mgr, &cid);
    return 1;
}

/* Leaf disabled caution check (chained into 0x01c0ec78 alongside USB SSD & CustCL).
 * Note: MID 34 is copied into RAM leaf_image by native_menu.c, so we match BOTH
 * static 0x594df48 AND leaf+0x64 == 0x052c (PRM_movie_file_format)!
 * Also matches child leaves 36..71 (parent_pub 0x23), 76..116 (parent_pub 0x4b),
 * and 172..174 (parent_pub 0xaa) via leaf+0x14 (zero MenuDB collisions) for My Menu / Fn shortcuts! */
__attribute__((visibility("default")))
int cdng_check_leaf_disabled_caution(const void *leaf) {
    if (!leaf) {
        __atomic_store_n(&g_cdng_caution_kind, 0u, __ATOMIC_RELEASE);
        return 0;
    }
    if (leaf == (const void *)&cdng_menu_009a_leaf_va) {
        if (ap_cdng_menu_is_disabled()) {
            return trigger_cdng_inhibit_caution(2u); /* 请在常规动态影像模式下设置RAW视频。 */
        }
        __atomic_store_n(&g_cdng_caution_kind, 0u, __ATOMIC_RELEASE);
        return 0;
    }
    if (leaf == (const void *)&cdng_menu_0020_leaf_va ||
        leaf == (const void *)&cdng_menu_001e_leaf_va ||
        leaf == (const void *)&cdng_menu_0048_leaf_va) {
        if (ap_cdng_menu_is_disabled()) {
            return trigger_cdng_inhibit_caution(2u); /* S&Q/Timelapse caution */
        }
        if (ap_cdng_sub_menu_is_disabled()) {
            return trigger_cdng_inhibit_caution(3u); /* 请先开启RAW视频。 */
        }
        __atomic_store_n(&g_cdng_caution_kind, 0u, __ATOMIC_RELEASE);
        return 0;
    }
    int mid34_locked = cdng_raw_mid34_locked();
    int interlock = ap_cdng_interlock_active();
    if (!mid34_locked && !interlock) {
        __atomic_store_n(&g_cdng_caution_kind, 0u, __ATOMIC_RELEASE);
        return 0;
    }
    uint32_t prm_id = *(const uint32_t *)((const uint8_t *)leaf + 0x64u);
    if (mid34_locked &&
        (leaf == (const void *)&stock_leaf_0022_addr ||
         prm_id == CDNG_PRM_MOVIE_FILE_FORMAT)) {
        return trigger_cdng_inhibit_caution(1u); /* RAW视频开启时不可更改。 */
    }
    if (!interlock) {
        __atomic_store_n(&g_cdng_caution_kind, 0u, __ATOMIC_RELEASE);
        return 0;
    }
    uint32_t parent_pub = *(const uint32_t *)((const uint8_t *)leaf + 0x14u);
    if (leaf == (const void *)&stock_leaf_0022_addr ||
        prm_id == CDNG_PRM_MOVIE_FILE_FORMAT ||
        parent_pub == 0x23u || parent_pub == 0x4bu || parent_pub == 0xaau ||
        leaf == (const void *)&stock_leaf_00ac_addr ||
        leaf == (const void *)&stock_leaf_00ad_addr ||
        leaf == (const void *)&stock_leaf_00ae_addr ||
        leaf == (const void *)&stock_leaf_00af_addr) {
        return trigger_cdng_inhibit_caution(1u); /* RAW视频开启时不可更改。 */
    }
    __atomic_store_n(&g_cdng_caution_kind, 0u, __ATOMIC_RELEASE);
    return 0;
}

/* Submenu disabled caution check (called from 0x01c0ec18 trampoline for MID 35, 75, 171). */
__attribute__((visibility("default")))
int cdng_check_submenu_disabled_caution(const void *sub) {
    if (!sub || !ap_cdng_interlock_active()) {
        __atomic_store_n(&g_cdng_caution_kind, 0u, __ATOMIC_RELEASE);
        return 0;
    }
    if (sub == (const void *)&stock_sub_0023_addr ||
        sub == (const void *)&stock_sub_004b_addr ||
        sub == (const void *)&stock_sub_00ab_addr) {
        return trigger_cdng_inhibit_caution(1u); /* RAW视频开启时不可更改。 */
    }
    __atomic_store_n(&g_cdng_caution_kind, 0u, __ATOMIC_RELEASE);
    return 0;
}

__attribute__((visibility("default")))
void cdng_inhibit_caution_get_data_hook(void *mgr, void *arg1, void *out_buf) {
    prev_inhibit_caution_get_data(mgr, arg1, out_buf);
    uint32_t kind = __atomic_load_n(&g_cdng_caution_kind, __ATOMIC_ACQUIRE);
    if (!kind || !mgr || !out_buf) return;
    uint16_t cur = *(const uint16_t *)((const uint8_t *)mgr + 0x18u);
    if (cur == (uint16_t)CDNG_INHIBIT_CAUTION_ID) {
        uint32_t idx = (kind >= 1u && kind <= 3u) ? (kind - 1u) : 0u;
        *(const uint32_t **)out_buf = cdng_caution_sids[idx];
    } else {
        __atomic_store_n(&g_cdng_caution_kind, 0u, __ATOMIC_RELEASE);
    }
}

__attribute__((visibility("default")))
void cdng_inhibit_caution_clear_hook(void *mgr, uint32_t id) {
    if ((uint16_t)id == (uint16_t)CDNG_INHIBIT_CAUTION_ID) {
        __atomic_store_n(&g_cdng_caution_kind, 0u, __ATOMIC_RELEASE);
    }
    prev_inhibit_caution_clear(mgr, id);
}

/* ============================================================================
 * 4. Movie REC Start/Stop Interception & Stock MP4 Backstop
 * ============================================================================ */
/* Shared C5 defense-in-depth wrapper: while one-shot LTC sync holds shared ADT flow[5],
 * block starting a new CinemaDNG RAW recording (allow stopping an active one). */
__attribute__((visibility("default")))
int cdng_try_rec_trigger(void) {
    if (ap_cdng_should_block_stock_rec()) {
        if (!ap_cdng_is_recording() && ltc_is_syncing())
            return 1;
        return ap_cdng_on_rec_trigger();
    }
    return 0;
}

/* Chained at 0x271a6a8 / 0x271a734 / 0x271a81c / 0x271a914 (port_rec_start_entry) */
__attribute__((visibility("default")))
void cdng_rec_start_entry_hook(void *ctx) {
    if (cdng_try_rec_trigger())
        return; /* RAW视频 == 开 in Normal Movie Mode: handled CinemaDNG Start/Stop, bypassed stock MP4! */
    main_rec_start_entry(ctx);
}

/* Chained at 0x272eb4c (port_rec_start_entry_alt) */
__attribute__((visibility("default")))
void cdng_rec_start_entry_alt_hook(void) {
    if (cdng_try_rec_trigger())
        return; /* RAW视频 == 开 in Normal Movie Mode: handled CinemaDNG Start/Stop, bypassed stock MP4! */
    main_rec_start_entry_alt();
}

/* Hard MPR RecStart backstops at 0x24f1824 (cmd 0x43), 0x24f17f8 (cmd 0x44), 0x24f17cc (cmd 0x45):
 * Blocks stock MP4 while RAW视频 == 开 in Normal Movie Live View, EXCEPT when Sony's own
 * Photo Direct Movie REC transition (prop 0x10ff @ 0x8003408) is already in flight! */
__attribute__((visibility("default")))
void cdng_rec_start_guard_43_hook(uint64_t mgr, uint32_t id, uint64_t data, uint32_t flags) {
    if (ap_cdng_should_block_mpr_rec_cmd())
        return;
#ifdef STAGE1C_DREC_4KFF
    if (drec_4kff_on_rec_start_43(mgr, id, data, flags))
        return;
#endif
    main_rec_start_guard_43(mgr, id, data, flags);
}

__attribute__((visibility("default")))
void cdng_rec_start_guard_44_hook(uint64_t mgr, uint32_t id, uint64_t data, uint32_t flags) {
    if (ap_cdng_should_block_mpr_rec_cmd())
        return;
    main_rec_start_guard_44(mgr, id, data, flags);
}

__attribute__((visibility("default")))
void cdng_rec_start_guard_45_hook(uint64_t mgr, uint32_t id, uint64_t data, uint32_t flags) {
    if (ap_cdng_should_block_mpr_rec_cmd())
        return;
    main_rec_start_guard_45(mgr, id, data, flags);
}

/* ============================================================================
 * 5. Live View Native Red Recording Emphasis Frame (LCD 0x0218e5d8 & EVF 0x0219a1a8)
 *    Chained cleanly ahead of r355_update_rec_frame_{lcd,evf}; restores presenter
 *    fields immediately after call so stock state is never left dirty!
 *    100% stock passthrough when CinemaDNG is not actively recording.
 * ============================================================================ */
#define CDNG_LCD_OFF_INT_REC   0x3f528u /* [presenter+0x3f528]: 1=internal REC, 0/2=STBY */
#define CDNG_LCD_OFF_EMPH_DIS  0x3f9e8u /* [presenter+0x3f9e8]: 0=Red Rec Frame ON, 1=OFF */
#define CDNG_LCD_OFF_EXT_REC   0x3fa08u /* [presenter+0x3fa08]: 1=external REC active */
#define CDNG_LCD_OFF_SUPPRESS  0x42308u /* [presenter+0x42308]: 0=not suppressed */

#define CDNG_EVF_OFF_INT_REC   0x37870u /* [presenter+0x37870]: 1=internal REC, 0/2=STBY */
#define CDNG_EVF_OFF_EXT_REC   0x37ce0u /* [presenter+0x37ce0]: 1=external REC active */
#define CDNG_EVF_OFF_SUPPRESS  0x3abf0u /* [presenter+0x3abf0]: 0=not suppressed */
#define CDNG_EVF_OFF_EMPH_DIS  0x41db0u /* [presenter+0x41db0]: 0=Red Rec Frame ON, 1=OFF */

__attribute__((visibility("default")))
void cdng_update_rec_frame_lcd_hook(uint8_t *presenter) {
    if (!presenter) {
        main_update_rec_frame_lcd(presenter);
        return;
    }
    if (ap_cdng_is_recording()) {
        uint32_t *p_emph = (uint32_t *)(presenter + CDNG_LCD_OFF_EMPH_DIS);
        uint32_t *p_ext  = (uint32_t *)(presenter + CDNG_LCD_OFF_EXT_REC);
        uint32_t *p_sup  = (uint32_t *)(presenter + CDNG_LCD_OFF_SUPPRESS);
        uint32_t s_emph = *p_emph, s_ext = *p_ext, s_sup = *p_sup;
        *p_emph = 0u;
        *p_ext  = 1u;
        *p_sup  = 0u;
        __atomic_store_n(&g_cdng_rec_frame_lcd_forced, 1u, __ATOMIC_RELEASE);
        main_update_rec_frame_lcd(presenter);
        *p_emph = s_emph;
        *p_ext  = s_ext;
        *p_sup  = s_sup;
        return;
    }
    if (__atomic_exchange_n(&g_cdng_rec_frame_lcd_forced, 0u, __ATOMIC_ACQ_REL)) {
        uint32_t *p_emph = (uint32_t *)(presenter + CDNG_LCD_OFF_EMPH_DIS);
        uint32_t *p_int  = (uint32_t *)(presenter + CDNG_LCD_OFF_INT_REC);
        uint32_t *p_ext  = (uint32_t *)(presenter + CDNG_LCD_OFF_EXT_REC);
        uint32_t s_emph = *p_emph, s_int = *p_int, s_ext = *p_ext;
        *p_emph = 0u;
        *p_int  = 2u; /* guaranteed hide branch (0x0218d7cc: visible=0) */
        *p_ext  = 0u;
        main_update_rec_frame_lcd(presenter);
        *p_emph = s_emph;
        *p_int  = s_int;
        *p_ext  = s_ext;
        return;
    }
    main_update_rec_frame_lcd(presenter);
}

__attribute__((visibility("default")))
void cdng_update_rec_frame_evf_hook(uint8_t *presenter) {
    if (!presenter) {
        main_update_rec_frame_evf(presenter);
        return;
    }
    if (ap_cdng_is_recording()) {
        uint32_t *p_emph = (uint32_t *)(presenter + CDNG_EVF_OFF_EMPH_DIS);
        uint32_t *p_ext  = (uint32_t *)(presenter + CDNG_EVF_OFF_EXT_REC);
        uint32_t *p_sup  = (uint32_t *)(presenter + CDNG_EVF_OFF_SUPPRESS);
        uint32_t s_emph = *p_emph, s_ext = *p_ext, s_sup = *p_sup;
        *p_emph = 0u;
        *p_ext  = 1u;
        *p_sup  = 0u;
        __atomic_store_n(&g_cdng_rec_frame_evf_forced, 1u, __ATOMIC_RELEASE);
        main_update_rec_frame_evf(presenter);
        *p_emph = s_emph;
        *p_ext  = s_ext;
        *p_sup  = s_sup;
        return;
    }
    if (__atomic_exchange_n(&g_cdng_rec_frame_evf_forced, 0u, __ATOMIC_ACQ_REL)) {
        uint32_t *p_emph = (uint32_t *)(presenter + CDNG_EVF_OFF_EMPH_DIS);
        uint32_t *p_int  = (uint32_t *)(presenter + CDNG_EVF_OFF_INT_REC);
        uint32_t *p_ext  = (uint32_t *)(presenter + CDNG_EVF_OFF_EXT_REC);
        uint32_t s_emph = *p_emph, s_int = *p_int, s_ext = *p_ext;
        *p_emph = 0u;
        *p_int  = 2u; /* guaranteed hide branch (0x02198240: visible=0) */
        *p_ext  = 0u;
        main_update_rec_frame_evf(presenter);
        *p_emph = s_emph;
        *p_int  = s_int;
        *p_ext  = s_ext;
        return;
    }
    main_update_rec_frame_evf(presenter);
}

/* ============================================================================
 * 6. Pre-RAW Movie Settings Snapshot & Bounded Non-Blocking Restore Engine
 *    Captures the user's pre-RAW MID 34 File Format (all 15 stock/FF/OG/5.8K modes),
 *    APS-C/S35 (MID 175), Proxy (MID 172), MID 38/39 FPS, and TV system into atomic
 *    24-byte /setting/cdng_prev.bin ('CDPR', schema=1, CRC32) on 0 -> 1, preserves
 *    the snapshot across multi-resolution switches, cold reboot/STR, and mid-restore
 *    re-enable, and restores the exact pre-RAW settings cleanly on 1 -> 0!
 * ============================================================================ */
#define CDNG_PREV_SYS_UNLINKAT  35L
#define CDNG_PREV_SYS_RENAMEAT  38L
#define CDNG_PREV_SYS_OPENAT    56L
#define CDNG_PREV_SYS_CLOSE     57L
#define CDNG_PREV_SYS_READ      63L
#define CDNG_PREV_SYS_WRITE     64L
#define CDNG_PREV_SYS_FSYNC     82L

#define CDNG_PREV_AT_FDCWD      (-100L)
#define CDNG_PREV_O_RDONLY      0x00000L
#define CDNG_PREV_O_WRONLY      0x00001L
#define CDNG_PREV_O_CREAT       0x00040L
#define CDNG_PREV_O_TRUNC       0x00200L
#define CDNG_PREV_O_CLOEXEC     0x80000L

#define CDNG_PREV_MAGIC         0x52504443u /* 'CDPR' little-endian */
#define CDNG_SQ_MAGIC           0x51534443u /* 'CDSQ' little-endian */
#define CDNG_CFG_DISK_MAGIC     0x46434443u /* 'CDCF' little-endian (cdng_proto.h) */
#define CDNG_CFG_DISK_VERSION   1u
#define CDNG_CFG_FLAG_MENU_ON   0x01u
#define CDNG_CFG_FLAG_MODE_SHF  1u
#define CDNG_CFG_FLAG_MODE_MSK  0x06u
#define CDNG_CFG_FLAG_V4_SHF    4u
#define CDNG_CFG_FLAG_V4_MSK    0xF0u
#define CDNG_PREV_SCHEMA        1u
#define CDNG_PREV_FLAG_VALID    0x01u
#define CDNG_PREV_MAX_STEPS     20u
#define CDNG_SQ_MAX_STEPS       20u
#define CDNG_SQ_SETTLE_TICKS    5u
#define CDNG_SQ_SLOT0_DEBOUNCE  5u

#define CDNG_PREV_RAW_FF_S4K    0x70003504u
#define CDNG_PREV_RAW_FF_HS4K   0x60003504u
#define CDNG_PREV_RAW_OG_BASE   0x80000001u

#define CDNG_PREV_ALIAS_HS4K    136u
#define CDNG_PREV_ALIAS_S4K     137u
#define CDNG_PREV_ALIAS_SHD     138u
#define CDNG_PREV_ALIAS_SI4K    139u
#define CDNG_PREV_ALIAS_SIHD    140u
#define CDNG_PREV_ALIAS_FF_S4K  5638u
#define CDNG_PREV_ALIAS_FF_HS4K 5639u
#define CDNG_PREV_ALIAS_OG_4K   5641u
#define CDNG_PREV_ALIAS_OG_35HS 5643u
#define CDNG_PREV_ALIAS_OG_35S  5644u
#define CDNG_PREV_ALIAS_OG_35SH 5645u
#define CDNG_PREV_ALIAS_OG_35HH 5646u
#define CDNG_PREV_ALIAS_58K_4K  5650u
#define CDNG_PREV_ALIAS_58K_HD  5651u

#define CDNG_PREV_ALIAS_PROXY_ON  0x26eu
#define CDNG_PREV_ALIAS_APSC_ON   0x279u
#define CDNG_PREV_ALIAS_APSC_OFF  0x27bu
#define CDNG_PREV_ALIAS_S4K_60P   0x09eu
#define CDNG_PREV_ALIAS_S4K_30P   0x0a0u
#define CDNG_PREV_ALIAS_S4K_25P   0x0a1u
#define CDNG_PREV_ALIAS_SHD_60P   0x0aau

#define CDNG_PREV_DONE_APSC       0x01u
#define CDNG_PREV_DONE_PRE_APSC   0x02u

#define CDNG_SQ_DONE_PRE_APSC     0x01u
#define CDNG_SQ_DONE_APSC         0x02u
#define CDNG_SQ_DONE_PROXY        0x04u

typedef struct {
    uint32_t magic;       /* +0x00: CDNG_PREV_MAGIC ('CDPR') */
    uint32_t schema;      /* +0x04: 1 */
    uint16_t fmt_alias;   /* +0x08: 136..140, 5638/5639, 5641..5646, 5650/5651 */
    uint8_t  apsc_raw;    /* +0x0A: 0=ON, 1=AUTO, 2=OFF, 0xFF=unknown */
    uint8_t  proxy_raw;   /* +0x0B: 0=ON, 1=OFF, 0xFF=unknown */
    uint8_t  s4k_fps;     /* +0x0C: MID 38 raw 0..4, 0xFF=unknown */
    uint8_t  shd_fps;     /* +0x0D: MID 39 raw 0..6, 0xFF=unknown */
    uint8_t  ntsc;        /* +0x0E: 0=NTSC, 1=PAL */
    uint8_t  flags;       /* +0x0F: CDNG_PREV_FLAG_VALID */
    uint32_t reserved;    /* +0x10: 0 */
    uint32_t crc32;       /* +0x14: IEEE CRC32 over bytes [0x00..0x13] */
} cdng_prev_file_t;

_Static_assert(sizeof(cdng_prev_file_t) == 24u, "cdng_prev_file_t must be 24 bytes");

/* Exact 32-byte on-disk layout of /setting/cdng_cfg.bin (cdng_proto.h cdng_cfg_file_t) */
typedef struct {
    uint32_t magic;
    uint32_t version;
    uint32_t size;
    uint32_t crc32;
    uint8_t  mode;
    uint8_t  bit_shift;
    uint8_t  target_slot;
    uint8_t  flags;
    uint16_t memid_override;
    uint16_t out_width;
    uint16_t out_height;
    uint16_t fps_code;
    uint8_t  compress_mode;
    uint8_t  res_id;
    uint8_t  fps_id;
    uint8_t  pad;
} cdng_cfg_disk_t;

_Static_assert(sizeof(cdng_cfg_disk_t) == 32u, "cdng_cfg_disk_t must be 32 bytes");

static const char cdng_prev_file_path[] = "/setting/cdng_prev.bin";
static const char cdng_prev_tmp_path[]  = "/setting/cdng_prev.tmp";
static const char cdng_sq_file_path[]   = "/setting/cdng_sq_prev.bin";
static const char cdng_sq_tmp_path[]    = "/setting/cdng_sq_prev.tmp";
static const char cdng_cfg_file_path[]  = "/setting/cdng_cfg.bin";
static const char cdng_prev_dir_path[]  = "/setting";

/* Zero-initialized .bss state in PH[29] RW */
static cdng_prev_file_t  g_cdng_prev_snap;
static volatile uint32_t g_cdng_prev_snap_valid;
static volatile uint32_t g_cdng_prev_restore_pending;
static volatile uint32_t g_cdng_prev_legacy_og_exit;
static volatile uint32_t g_cdng_prev_boot_checked;
static volatile uint32_t g_cdng_prev_shadow_dirty;
static volatile uint32_t g_cdng_internal_commit_depth;
static volatile uint32_t g_cdng_user_mid34_commit_depth;
static volatile uint32_t g_cdng_prev_gen;
static volatile uint32_t g_cdng_mid34_ui_rev;
static uint32_t          g_cdng_mid34_ui_seen_rev;
static volatile uint32_t g_cdng_prev_lock;
static uint32_t          g_cdng_prev_restore_steps;
static uint32_t          g_cdng_prev_wait_ticks;
static uint32_t          g_cdng_prev_done_mask;
static uint32_t          g_cdng_prev_pre_apsc_tries;
static uint32_t          g_cdng_prev_step2_apsc_tries;

/* Dedicated S&Q RAW-shadow snapshot & restore state (separate from cdng_prev.bin) */
static cdng_prev_file_t  g_cdng_sq_snap;
static volatile uint32_t g_cdng_sq_valid;
static volatile uint32_t g_cdng_sq_restore_pending;
static volatile uint32_t g_cdng_sq_boot_checked;
static volatile uint32_t g_cdng_sq_boot_raw_on;
static volatile uint32_t g_cdng_boot_disk_probe;
static volatile uint32_t g_cdng_boot_probe_saw_synced;

__attribute__((visibility("default")))
void cdng_raw_boot_probe_invalidate(void);
static uint32_t          g_cdng_sq_restore_steps;
static uint32_t          g_cdng_sq_settle_ticks;
static uint32_t          g_cdng_sq_wait_ticks;
static uint32_t          g_cdng_sq_done_mask;
static uint32_t          g_cdng_sq_pre_apsc_tries;
static uint32_t          g_cdng_sq_step2_apsc_tries;
static uint8_t           g_cdng_sq_baseline_valid;
static uint32_t          g_cdng_sq_base_fmt;
static uint32_t          g_cdng_sq_base_og_m;
static uint32_t          g_cdng_sq_base_ff;
static uint64_t          g_cdng_sq_base_req_id;
static uint32_t          g_cdng_sq_own_commits;
static uint8_t           g_cdng_sq_exhaust_blocked;
static uint16_t          g_cdng_sq_exhaust_alias;
static uint64_t          g_cdng_sq_exhaust_req_id;
static uint8_t           g_cdng_sq_was_slot0;
static uint32_t          g_cdng_sq_slot0_debounce;

/* Pure ARMv8.0 entry-hook continuation replaying exact displaced first instruction:
 *   - og_native_menu_commit (+0 = 0x093a4744): sub sp, sp, #0xd0 (ff4303d1) */
__asm__(
    ".section .text.cdng_og_native_menu_commit_orig_cont,\"ax\",@progbits\n"
    ".balign 4\n"
    ".hidden cdng_og_native_menu_commit_orig_cont\n"
    ".type cdng_og_native_menu_commit_orig_cont, %function\n"
    "cdng_og_native_menu_commit_orig_cont:\n"
    "  sub sp, sp, #0xd0\n"
    "  b orig_og_native_menu_commit_plus4\n"
    ".size cdng_og_native_menu_commit_orig_cont, . - cdng_og_native_menu_commit_orig_cont\n"
    ".text\n"
);

static inline long cdng_prev_svc(long nr, long a0, long a1, long a2, long a3) {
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

static void cdng_prev_bcopy(void *dst, const void *src, size_t n) {
    uint8_t *d = (uint8_t *)dst;
    const uint8_t *s = (const uint8_t *)src;
    for (size_t i = 0u; i < n; ++i)
        d[i] = s[i];
}

static uint32_t cdng_prev_crc32(const uint8_t *p, size_t n) {
    uint32_t c = 0xFFFFFFFFu;
    for (size_t i = 0u; i < n; ++i) {
        c ^= (uint32_t)p[i];
        for (unsigned b = 0u; b < 8u; ++b)
            c = (c & 1u) ? ((c >> 1) ^ 0xEDB88320u) : (c >> 1);
    }
    return ~c;
}

static int cdng_prev_alias_valid(uint16_t al) {
    if (al >= CDNG_PREV_ALIAS_HS4K && al <= CDNG_PREV_ALIAS_SIHD) return 1;
    if (al == CDNG_PREV_ALIAS_FF_S4K || al == CDNG_PREV_ALIAS_FF_HS4K) return 1;
    if (al >= CDNG_PREV_ALIAS_OG_4K && al <= CDNG_PREV_ALIAS_OG_35HH) return 1;
    if (al == CDNG_PREV_ALIAS_58K_4K || al == CDNG_PREV_ALIAS_58K_HD) return 1;
    return 0;
}

static int cdng_prev_alias_is_custom(uint16_t al) {
    return (al >= CDNG_PREV_ALIAS_FF_S4K) ? 1 : 0;
}

static int cdng_prev_alias_forbids_proxy(uint16_t al) {
    return (al >= CDNG_PREV_ALIAS_OG_4K && al <= CDNG_PREV_ALIAS_OG_35S) ? 1 : 0;
}

static int cdng_prev_mode_is_raw_og(uint32_t m) {
    return (m == 1u || m == 4u || m == 7u) ? 1 : 0;
}

static uint16_t cdng_prev_effective_alias(uint16_t saved_al, int is_ntsc) {
    if (is_ntsc) {
        if (saved_al == CDNG_PREV_ALIAS_58K_4K) return CDNG_PREV_ALIAS_HS4K;
        if (saved_al == CDNG_PREV_ALIAS_58K_HD) return CDNG_PREV_ALIAS_SIHD;
    }
    return saved_al;
}

/* Pure if-chain mapping all 15 supported pre-RAW MID 34 aliases to UXC title SIDs
 * (zero switch jump table -> zero .rodata relocations under -fpie). */
static uint32_t cdng_prev_alias_to_title_sid(uint16_t al) {
    if (al == CDNG_PREV_ALIAS_HS4K)    return 0x0200a467u; /* XAVC HS 4K */
    if (al == CDNG_PREV_ALIAS_S4K)     return 0x0200a469u; /* XAVC S 4K */
    if (al == CDNG_PREV_ALIAS_SHD)     return 0x0200a46au; /* XAVC S HD */
    if (al == CDNG_PREV_ALIAS_SI4K)    return 0x0200a46bu; /* XAVC S-I 4K */
    if (al == CDNG_PREV_ALIAS_SIHD)    return 0x0200a46du; /* XAVC S-I HD */
    if (al == CDNG_PREV_ALIAS_FF_S4K)  return 0x021c6e00u; /* 4K FF S */
    if (al == CDNG_PREV_ALIAS_FF_HS4K) return 0x021c6e01u; /* 4K FF HS */
    if (al == CDNG_PREV_ALIAS_OG_4K)   return 0x0204e894u;
    if (al == 5642u)                   return 0x0204e895u;
    if (al == CDNG_PREV_ALIAS_OG_35HS) return 0x0204e896u;
    if (al == CDNG_PREV_ALIAS_OG_35S)  return 0x0204e897u;
    if (al == CDNG_PREV_ALIAS_OG_35SH) return 0x0204e898u;
    if (al == CDNG_PREV_ALIAS_OG_35HH) return 0x0204e899u;
    if (al == CDNG_PREV_ALIAS_58K_4K)  return 0x0204e89cu;
    if (al == CDNG_PREV_ALIAS_58K_HD)  return 0x0204e89du;
    return 0u;
}

static int cdng_sq_alias_allowed(uint16_t al) {
    if (al >= CDNG_PREV_ALIAS_HS4K && al <= CDNG_PREV_ALIAS_SIHD) return 1;
    if (al == CDNG_PREV_ALIAS_FF_S4K || al == CDNG_PREV_ALIAS_FF_HS4K) return 1;
    if (al >= CDNG_PREV_ALIAS_OG_35HS && al <= CDNG_PREV_ALIAS_OG_35HH) return 1;
    return 0;
}

static int cdng_sq_is_slot0(void) {
    const volatile uint32_t *mr_p = native_mr_slot_get();
    const volatile uint32_t *sub_p = native_mr_sub_get();
    if (!mr_p || !sub_p) return 1;
    return (*mr_p == 0u && *sub_p == 0u) ? 1 : 0;
}

static int cdng_sq_snap_same(const cdng_prev_file_t *a, const cdng_prev_file_t *b) {
    return (a->fmt_alias == b->fmt_alias &&
            a->apsc_raw  == b->apsc_raw &&
            a->proxy_raw == b->proxy_raw &&
            a->ntsc      == b->ntsc) ? 1 : 0;
}

static int cdng_prev_validate_file_ex(const cdng_prev_file_t *f, uint32_t magic, int sq_only) {
    if (!f) return 0;
    if (f->magic != magic || f->schema != CDNG_PREV_SCHEMA) return 0;
    if ((f->flags & CDNG_PREV_FLAG_VALID) == 0u) return 0;
    if (sq_only ? !cdng_sq_alias_allowed(f->fmt_alias) : !cdng_prev_alias_valid(f->fmt_alias)) return 0;
    if (f->ntsc > 1u) return 0;
    if (f->crc32 != cdng_prev_crc32((const uint8_t *)f, 20u)) return 0;
    return 1;
}

static int cdng_prev_read_file_ex(const char *path, uint32_t magic, int sq_only, cdng_prev_file_t *out) {
    uint8_t extra = 0u;
    long fd = cdng_prev_svc(CDNG_PREV_SYS_OPENAT, CDNG_PREV_AT_FDCWD,
                            (long)path,
                            CDNG_PREV_O_RDONLY | CDNG_PREV_O_CLOEXEC, 0L);
    if (fd < 0)
        return 0;
    long n = cdng_prev_svc(CDNG_PREV_SYS_READ, fd, (long)out, (long)sizeof(*out), 0L);
    long more = cdng_prev_svc(CDNG_PREV_SYS_READ, fd, (long)&extra, 1L, 0L);
    long closed = cdng_prev_svc(CDNG_PREV_SYS_CLOSE, fd, 0L, 0L, 0L);
    if (n != (long)sizeof(*out) || more != 0L || closed != 0L)
        return 0;
    return cdng_prev_validate_file_ex(out, magic, sq_only);
}

static int cdng_prev_read_file(cdng_prev_file_t *out) {
    return cdng_prev_read_file_ex(cdng_prev_file_path, CDNG_PREV_MAGIC, 0, out);
}

static void cdng_prev_sync_dir(void) {
    long dfd = cdng_prev_svc(CDNG_PREV_SYS_OPENAT, CDNG_PREV_AT_FDCWD,
                             (long)cdng_prev_dir_path,
                             CDNG_PREV_O_RDONLY | CDNG_PREV_O_CLOEXEC, 0L);
    if (dfd >= 0) {
        (void)cdng_prev_svc(CDNG_PREV_SYS_FSYNC, dfd, 0L, 0L, 0L);
        (void)cdng_prev_svc(CDNG_PREV_SYS_CLOSE, dfd, 0L, 0L, 0L);
    }
}

static void cdng_prev_write_file_ex(const char *tmp_path, const char *path, const cdng_prev_file_t *f) {
    long fd = cdng_prev_svc(CDNG_PREV_SYS_OPENAT, CDNG_PREV_AT_FDCWD,
                            (long)tmp_path,
                            CDNG_PREV_O_WRONLY | CDNG_PREV_O_CREAT |
                            CDNG_PREV_O_TRUNC | CDNG_PREV_O_CLOEXEC, 0600L);
    if (fd < 0)
        return;
    long n = cdng_prev_svc(CDNG_PREV_SYS_WRITE, fd, (long)f, (long)sizeof(*f), 0L);
    long synced = cdng_prev_svc(CDNG_PREV_SYS_FSYNC, fd, 0L, 0L, 0L);
    long closed = cdng_prev_svc(CDNG_PREV_SYS_CLOSE, fd, 0L, 0L, 0L);
    if (n != (long)sizeof(*f) || synced != 0L || closed != 0L)
        return;
    if (cdng_prev_svc(CDNG_PREV_SYS_RENAMEAT, CDNG_PREV_AT_FDCWD, (long)tmp_path,
                      CDNG_PREV_AT_FDCWD, (long)path) != 0L)
        return;
    cdng_prev_sync_dir();
}

static void cdng_prev_write_file(const cdng_prev_file_t *f) {
    cdng_prev_write_file_ex(cdng_prev_tmp_path, cdng_prev_file_path, f);
}

static void cdng_prev_unlink_file_ex(const char *path, const char *tmp_path) {
    (void)cdng_prev_svc(CDNG_PREV_SYS_UNLINKAT, CDNG_PREV_AT_FDCWD,
                        (long)path, 0L, 0L);
    (void)cdng_prev_svc(CDNG_PREV_SYS_UNLINKAT, CDNG_PREV_AT_FDCWD,
                        (long)tmp_path, 0L, 0L);
    cdng_prev_sync_dir();
}

static void cdng_prev_unlink_file(void) {
    cdng_prev_unlink_file_ex(cdng_prev_file_path, cdng_prev_tmp_path);
}

static int cdng_prev_capture_live(cdng_prev_file_t *out) {
    uint16_t al = 0u;
    const volatile uint32_t *fmt_p = native_format_get();
    if (og_r358_ff_active() != 0) {
        if (fmt_p && *fmt_p == 6u) al = CDNG_PREV_ALIAS_FF_HS4K;
        else if (fmt_p && *fmt_p == 7u) al = CDNG_PREV_ALIAS_FF_S4K;
    }
    if (al == 0u) {
        uint32_t m = og_movie_adapter_active_mode();
        if (m >= 1u && m <= 6u) al = (uint16_t)(CDNG_PREV_ALIAS_OG_4K + (m - 1u));
        else if (m == 7u) al = CDNG_PREV_ALIAS_58K_4K;
        else if (m == 8u) al = CDNG_PREV_ALIAS_58K_HD;
    }
    if (al == 0u) {
        uint32_t def = og_deferred_custom_raw();
        if (def == CDNG_PREV_RAW_FF_S4K) al = CDNG_PREV_ALIAS_FF_S4K;
        else if (def == CDNG_PREV_RAW_FF_HS4K) al = CDNG_PREV_ALIAS_FF_HS4K;
        else if (def >= CDNG_PREV_RAW_OG_BASE && def <= (CDNG_PREV_RAW_OG_BASE + 5u))
            al = (uint16_t)(CDNG_PREV_ALIAS_OG_4K + (def - CDNG_PREV_RAW_OG_BASE));
        else if (def == (CDNG_PREV_RAW_OG_BASE + 6u)) al = CDNG_PREV_ALIAS_58K_4K;
        else if (def == (CDNG_PREV_RAW_OG_BASE + 7u)) al = CDNG_PREV_ALIAS_58K_HD;
    }
    if (al == 0u && fmt_p && *fmt_p >= 6u && *fmt_p <= 10u) {
        al = (uint16_t)(130u + *fmt_p);
    }
    if (!cdng_prev_alias_valid(al))
        return 0;

    /* Snapshot PRM 0x5aa .set (0x028f52a4 -> 0x07fec920) rather than HAITA-overridden .act
     * (0x028f5290 -> 0x07fec918) so stock 4K 60p/50p with user APS-C=AUTO/OFF never flips .set to ON! */
    const volatile uint32_t *apsc_set_p = native_apsc_set_get();
    const volatile uint32_t *proxy_p    = native_proxy_get();
    const volatile uint32_t *f4_p       = native_frame_get();
    const volatile uint32_t *fh_p       = native_shd_frame_get();
    const volatile uint32_t *ntsc_p     = native_ntsc_get();

    out->magic     = CDNG_PREV_MAGIC;
    out->schema    = CDNG_PREV_SCHEMA;
    out->fmt_alias = al;
    out->apsc_raw  = (apsc_set_p && *apsc_set_p <= 2u) ? (uint8_t)*apsc_set_p : 0xFFu;
    out->proxy_raw = (proxy_p && *proxy_p <= 1u) ? (uint8_t)*proxy_p : 0xFFu;
    out->s4k_fps   = (f4_p && *f4_p <= 4u) ? (uint8_t)*f4_p : 0xFFu;
    out->shd_fps   = (fh_p && *fh_p <= 6u) ? (uint8_t)*fh_p : 0xFFu;
    out->ntsc      = (ntsc_p && *ntsc_p <= 1u) ? (uint8_t)*ntsc_p : 0u; /* 0=NTSC, 1=PAL */
    out->flags     = CDNG_PREV_FLAG_VALID;
    out->reserved  = 0u;
    out->crc32     = cdng_prev_crc32((const uint8_t *)out, 20u);
    return 1;
}

static int cdng_prev_current_matches(uint16_t target_al) {
    const volatile uint32_t *fmt_p = native_format_get();
    uint32_t og_m = og_movie_adapter_active_mode();
    int ff = og_r358_ff_active();
    if (target_al == CDNG_PREV_ALIAS_FF_S4K)
        return (ff != 0 && og_m == 0u && fmt_p && *fmt_p == 7u) ? 1 : 0;
    if (target_al == CDNG_PREV_ALIAS_FF_HS4K)
        return (ff != 0 && og_m == 0u && fmt_p && *fmt_p == 6u) ? 1 : 0;
    if (target_al >= CDNG_PREV_ALIAS_OG_4K && target_al <= CDNG_PREV_ALIAS_OG_35HH)
        return (ff == 0 && og_m == (uint32_t)(target_al - CDNG_PREV_ALIAS_OG_4K + 1u)) ? 1 : 0;
    if (target_al == CDNG_PREV_ALIAS_58K_4K)
        return (ff == 0 && og_m == 7u) ? 1 : 0;
    if (target_al == CDNG_PREV_ALIAS_58K_HD)
        return (ff == 0 && og_m == 8u) ? 1 : 0;
    if (target_al >= CDNG_PREV_ALIAS_HS4K && target_al <= CDNG_PREV_ALIAS_SIHD)
        return (ff == 0 && og_m == 0u && fmt_p && *fmt_p == (uint32_t)(target_al - 130u)) ? 1 : 0;
    return 0;
}

static void cdng_internal_menu_commit(uint32_t alias) {
    (void)__atomic_add_fetch(&g_cdng_internal_commit_depth, 1u, __ATOMIC_ACQ_REL);
    (void)og_native_menu_commit(alias);
    (void)__atomic_sub_fetch(&g_cdng_internal_commit_depth, 1u, __ATOMIC_ACQ_REL);
}

/* Drop 50/60p HAITA on the CURRENT format using its exact matching FPS PRM:
 *   - fmt == 6 (XAVC HS 4K)  -> PRM 0x52f (native_hs_frame_get @ 0x028f3f58)
 *   - fmt == 7 (XAVC S 4K)   -> PRM 0x530 (native_frame_get @ 0x028f3f80)
 *   - fmt == 9 (XAVC S-I 4K) -> PRM 0x532 (native_si4k_frame_get @ 0x028f3fd0)
 * Called ONLY in Step 0 (BEFORE Step 1 commits target_al), NEVER inside Step 2! */
static int cdng_prev_clear_haita_for_apsc_off(int is_ntsc) {
    const volatile uint32_t *fmt_p = native_format_get();
    if (!fmt_p)
        return 0;
    uint32_t fmt = *fmt_p;
    if (fmt == 7u) {
        const volatile uint32_t *f4_p = native_frame_get();
        if (f4_p && *f4_p <= 1u) {
            native_s4k_frame_set(is_ntsc ? 2u : 3u);
            stock_shd_frame_commit(is_ntsc ? CDNG_PREV_ALIAS_S4K_30P : CDNG_PREV_ALIAS_S4K_25P);
            g_cdng_prev_wait_ticks = 3u;
            return 1;
        }
        return 0;
    }
    if (fmt == 6u) {
        const volatile uint32_t *fhs_p = native_hs_frame_get();
        if (fhs_p && *fhs_p <= 1u) {
            cdng_internal_menu_commit(CDNG_PREV_ALIAS_SHD);
            g_cdng_prev_wait_ticks = 5u;
            return 1;
        }
        return 0;
    }
    if (fmt == 9u) {
        const volatile uint32_t *fsi_p = native_si4k_frame_get();
        if (fsi_p && *fsi_p <= 1u) {
            cdng_internal_menu_commit(CDNG_PREV_ALIAS_SHD);
            g_cdng_prev_wait_ticks = 5u;
            return 1;
        }
        return 0;
    }
    return 0;
}

static void cdng_prev_finish_cleanup(uint32_t expected_gen) {
    while (__atomic_exchange_n(&g_cdng_prev_lock, 1u, __ATOMIC_ACQUIRE)) {}
    if (__atomic_load_n(&g_cdng_prev_gen, __ATOMIC_ACQUIRE) == expected_gen) {
        __atomic_store_n(&g_cdng_prev_restore_pending, 0u, __ATOMIC_RELEASE);
        __atomic_store_n(&g_cdng_prev_legacy_og_exit, 0u, __ATOMIC_RELEASE);
        __atomic_store_n(&g_cdng_prev_snap_valid, 0u, __ATOMIC_RELEASE);
        __atomic_store_n(&g_cdng_prev_shadow_dirty, 0u, __ATOMIC_RELEASE);
        (void)__atomic_add_fetch(&g_cdng_mid34_ui_rev, 1u, __ATOMIC_ACQ_REL);
        g_cdng_prev_restore_steps = 0u;
        g_cdng_prev_wait_ticks = 0u;
        g_cdng_prev_done_mask = 0u;
        g_cdng_prev_pre_apsc_tries = 0u;
        g_cdng_prev_step2_apsc_tries = 0u;
        cdng_prev_unlink_file();
        cdng_raw_boot_probe_invalidate();
    }
    __atomic_store_n(&g_cdng_prev_lock, 0u, __ATOMIC_RELEASE);
}

/* Background-thread safe MID 34 format commit:
 * On the background tick thread (no Sony UI R358 slot frame on stack), calling bare
 * og_native_menu_commit(5638/5639) when stock_path()==1 (og_movie_adapter_active_mode()==0
 * && !og_sq_ff_parked()) hits bare stock_commit(0x1606/0x1607) -> r358_find_slot NULL -> err=6!
 * Routing live 5638/5639 stock-path commits through og_movie_adapter_before_stock_commit() +
 * og_r358_commit_ff() executes inside a real r358_slot_enter/post_dispatch/slot_exit frame (rc=0)! */
static void cdng_commit_format_bg(uint16_t target_al) {
    (void)__atomic_add_fetch(&g_cdng_internal_commit_depth, 1u, __ATOMIC_ACQ_REL);
    if ((target_al == CDNG_PREV_ALIAS_FF_S4K || target_al == CDNG_PREV_ALIAS_FF_HS4K) &&
        og_movie_adapter_active_mode() == 0u && !og_sq_ff_parked()) {
        og_movie_adapter_before_stock_commit((uint32_t)target_al);
        (void)og_r358_commit_ff((uint32_t)target_al);
        (void)__atomic_sub_fetch(&g_cdng_internal_commit_depth, 1u, __ATOMIC_ACQ_REL);
        return;
    }
    (void)og_native_menu_commit((uint32_t)target_al);
    (void)__atomic_sub_fetch(&g_cdng_internal_commit_depth, 1u, __ATOMIC_ACQ_REL);
}

/* Lazy cold-boot reader for /setting/cdng_cfg.bin:
 * Mirrors cdng_validate_cfg() + cdng_cfg_decode_4row() in cdng_ap_bridge.c so
 * cdng_sq_restore_is_pending() can suppress premature PRM 0x055c clamps on cold boot
 * directly in S&Q before cdng_cp_ready=1 & cdng_reapply_delay load cdng_cfg.bin. */
static int cdng_cfg_disk_raw_enabled(void) {
    cdng_cfg_disk_t cfg;
    uint8_t extra = 0u;
    long fd = cdng_prev_svc(CDNG_PREV_SYS_OPENAT, CDNG_PREV_AT_FDCWD,
                            (long)cdng_cfg_file_path,
                            CDNG_PREV_O_RDONLY | CDNG_PREV_O_CLOEXEC, 0L);
    if (fd < 0)
        return 0;
    long n = cdng_prev_svc(CDNG_PREV_SYS_READ, fd, (long)&cfg, (long)sizeof(cfg), 0L);
    long more = cdng_prev_svc(CDNG_PREV_SYS_READ, fd, (long)&extra, 1L, 0L);
    long closed = cdng_prev_svc(CDNG_PREV_SYS_CLOSE, fd, 0L, 0L, 0L);
    if (n != (long)sizeof(cfg) || more != 0L || closed != 0L)
        return 0;
    if (cfg.magic != CDNG_CFG_DISK_MAGIC || cfg.version != CDNG_CFG_DISK_VERSION ||
        cfg.size != sizeof(cfg))
        return 0;
    if (cfg.mode > 2u || cfg.bit_shift > 4u || cfg.target_slot > 1u)
        return 0;
    if (cfg.out_width == 0u || cfg.out_height == 0u ||
        (cfg.out_width & 1u) || (cfg.out_height & 1u) ||
        cfg.out_width > 7040u || cfg.out_height > 4688u)
        return 0;
    if (cfg.compress_mode > 2u || cfg.res_id > 5u || cfg.fps_id > 5u)
        return 0;
    if (cdng_prev_crc32((const uint8_t *)&cfg + 16u, sizeof(cfg) - 16u) != cfg.crc32)
        return 0;
    if ((cfg.flags & CDNG_CFG_FLAG_MENU_ON) != 0u)
        return 1;
    if (cfg.fps_id == 0u) {
        uint32_t v4 = ((uint32_t)(cfg.flags & CDNG_CFG_FLAG_V4_MSK)) >> CDNG_CFG_FLAG_V4_SHF;
        if (v4 >= 1u && v4 <= 8u)
            return 1;
        uint32_t lm = ((uint32_t)(cfg.flags & CDNG_CFG_FLAG_MODE_MSK)) >> CDNG_CFG_FLAG_MODE_SHF;
        if (lm == 1u || lm == 2u)
            return 1;
    }
    return 0;
}

static void cdng_sq_reset_counters(void) {
    g_cdng_sq_restore_steps = 0u;
    g_cdng_sq_settle_ticks = CDNG_SQ_SETTLE_TICKS;
    g_cdng_sq_wait_ticks = 0u;
    g_cdng_sq_done_mask = 0u;
    g_cdng_sq_pre_apsc_tries = 0u;
    g_cdng_sq_step2_apsc_tries = 0u;
    g_cdng_sq_baseline_valid = 0u;
    g_cdng_sq_own_commits = 0u;
    g_cdng_sq_exhaust_blocked = 0u;
    g_cdng_sq_exhaust_alias = 0u;
}

/* One-shot boot probe of /setting/cdng_cfg.bin (when check_cfg_disk!=0) & /setting/cdng_sq_prev.bin.
 * Performs file I/O outside g_cdng_prev_lock so CP-IPC before_cp_format never stalls on lock. */
static void cdng_sq_boot_probe_once(int check_cfg_disk) {
    if (__atomic_load_n(&g_cdng_sq_boot_checked, __ATOMIC_ACQUIRE))
        return;
    int raw_on = check_cfg_disk ? cdng_cfg_disk_raw_enabled() : 1;
    cdng_prev_file_t sq_disk;
    int sq_ok = 0;
    if (raw_on)
        sq_ok = cdng_prev_read_file_ex(cdng_sq_file_path, CDNG_SQ_MAGIC, 1, &sq_disk);
    while (__atomic_exchange_n(&g_cdng_prev_lock, 1u, __ATOMIC_ACQUIRE)) {}
    if (!__atomic_load_n(&g_cdng_sq_boot_checked, __ATOMIC_ACQUIRE)) {
        __atomic_store_n(&g_cdng_sq_boot_checked, 1u, __ATOMIC_RELEASE);
        __atomic_store_n(&g_cdng_sq_boot_raw_on, (raw_on && sq_ok) ? 1u : 0u, __ATOMIC_RELEASE);
        if (raw_on && sq_ok && !__atomic_load_n(&g_cdng_sq_valid, __ATOMIC_ACQUIRE)) {
            cdng_prev_bcopy(&g_cdng_sq_snap, &sq_disk, sizeof(sq_disk));
            __atomic_store_n(&g_cdng_sq_valid, 1u, __ATOMIC_RELEASE);
            cdng_sq_reset_counters();
            __atomic_store_n(&g_cdng_sq_restore_pending, 1u, __ATOMIC_RELEASE);
        }
    }
    __atomic_store_n(&g_cdng_prev_lock, 0u, __ATOMIC_RELEASE);
}

static int cdng_sq_observe_live(cdng_prev_file_t *out) {
    const volatile uint32_t *fmt_p = native_format_get();
    if (!fmt_p) return 0;
    uint32_t fmt = *fmt_p;
    uint32_t og_m = og_movie_adapter_active_mode();
    uint32_t fs_phase = __atomic_load_n(&r358_frontend_state[0], __ATOMIC_ACQUIRE);
    uint32_t fs_applied = __atomic_load_n(&r358_frontend_state[1], __ATOMIC_ACQUIRE);
    uint32_t rs_loaded = __atomic_load_n(&r334_restore_state_sym[0], __ATOMIC_ACQUIRE);
    uint32_t rs_wanted = __atomic_load_n(&r334_restore_state_sym[1], __ATOMIC_ACQUIRE);
    int parked = og_sq_ff_parked();

    if (fs_phase != 0u) return 0;

    uint16_t al = 0u;
    if (og_m != 0u) {
        if (og_m >= 3u && og_m <= 6u)
            al = (uint16_t)(CDNG_PREV_ALIAS_OG_4K + (og_m - 1u));
        else
            return 0;
    } else if (parked) {
        if (rs_loaded != 0u && rs_wanted == 1u) {
            if (fmt == 7u) al = CDNG_PREV_ALIAS_FF_S4K;
            else if (fmt == 6u) al = CDNG_PREV_ALIAS_FF_HS4K;
            else return 0;
        } else if (fs_applied != 0u) {
            return 0; /* transient 50/60 -> 1..30 revoke in flight */
        } else if (fmt >= 6u && fmt <= 10u) {
            al = (uint16_t)(130u + fmt);
        }
    } else {
        if (fs_applied == 1u) {
            if (fmt == 7u) al = CDNG_PREV_ALIAS_FF_S4K;
            else if (fmt == 6u) al = CDNG_PREV_ALIAS_FF_HS4K;
            else return 0;
        } else if (rs_loaded != 0u && rs_wanted == 1u) {
            return 0; /* transient 1..30 -> 50/60 or Timelapse -> S&Q FF auto-restore in flight */
        } else if (fmt >= 6u && fmt <= 10u) {
            al = (uint16_t)(130u + fmt);
        }
    }

    if (!cdng_sq_alias_allowed(al))
        return 0;

    const volatile uint32_t *apsc_set_p = native_apsc_set_get();
    const volatile uint32_t *proxy_p    = native_proxy_get();
    const volatile uint32_t *ntsc_p     = native_ntsc_get();

    out->magic     = CDNG_SQ_MAGIC;
    out->schema    = CDNG_PREV_SCHEMA;
    out->fmt_alias = al;
    out->apsc_raw  = (apsc_set_p && *apsc_set_p <= 2u) ? (uint8_t)*apsc_set_p : 0xFFu;
    out->proxy_raw = (proxy_p && *proxy_p <= 1u) ? (uint8_t)*proxy_p : 0xFFu;
    out->s4k_fps   = 0xFFu;
    out->shd_fps   = 0xFFu;
    out->ntsc      = (ntsc_p && *ntsc_p <= 1u) ? (uint8_t)*ntsc_p : 0u;
    out->flags     = CDNG_PREV_FLAG_VALID;
    out->reserved  = 0u;
    out->crc32     = cdng_prev_crc32((const uint8_t *)out, 20u);
    return 1;
}

static int cdng_sq_current_matches(uint16_t target_al) {
    const volatile uint32_t *fmt_p = native_format_get();
    uint32_t og_m = og_movie_adapter_active_mode();
    uint32_t fs_phase = __atomic_load_n(&r358_frontend_state[0], __ATOMIC_ACQUIRE);
    uint32_t fs_applied = __atomic_load_n(&r358_frontend_state[1], __ATOMIC_ACQUIRE);
    uint32_t rs_loaded = __atomic_load_n(&r334_restore_state_sym[0], __ATOMIC_ACQUIRE);
    uint32_t rs_wanted = __atomic_load_n(&r334_restore_state_sym[1], __ATOMIC_ACQUIRE);

    if (target_al == CDNG_PREV_ALIAS_FF_S4K || target_al == CDNG_PREV_ALIAS_FF_HS4K) {
        uint32_t want_fmt = (target_al == CDNG_PREV_ALIAS_FF_S4K) ? 7u : 6u;
        if (og_m != 0u || !fmt_p || *fmt_p != want_fmt)
            return 0;
        if (og_sq_ff_parked())
            return (rs_loaded != 0u && rs_wanted == 1u) ? 1 : 0;
        return (fs_phase == 0u && fs_applied == 1u) ? 1 : 0;
    }
    if (target_al >= CDNG_PREV_ALIAS_OG_35HS && target_al <= CDNG_PREV_ALIAS_OG_35HH) {
        return (fs_phase == 0u && fs_applied == 0u &&
                og_m == (uint32_t)(target_al - CDNG_PREV_ALIAS_OG_4K + 1u)) ? 1 : 0;
    }
    if (target_al >= CDNG_PREV_ALIAS_HS4K && target_al <= CDNG_PREV_ALIAS_SIHD) {
        return (fs_phase == 0u && fs_applied == 0u &&
                !(rs_loaded != 0u && rs_wanted == 1u) &&
                og_m == 0u && fmt_p && *fmt_p == (uint32_t)(target_al - 130u)) ? 1 : 0;
    }
    return 0;
}

static int cdng_sq_poll_step(int live_movie) {
    /* One-shot boot load of /setting/cdng_sq_prev.bin (handles S&Q -> Normal Movie RAW ON -> Power Off -> S&Q) */
    if (!__atomic_load_n(&g_cdng_sq_boot_checked, __ATOMIC_ACQUIRE))
        cdng_sq_boot_probe_once(0);

    /* Normal Movie Live View (RAW ON, BEFORE cdng_carrier_enforce_step()): arm S&Q restore
     * whenever a valid S&Q snapshot exists so returning to True S&Q restores S&Q cleanly! */
    if (live_movie) {
        g_cdng_sq_was_slot0 = (uint8_t)cdng_sq_is_slot0();
        g_cdng_sq_slot0_debounce = 0u;
        if (__atomic_load_n(&g_cdng_sq_valid, __ATOMIC_ACQUIRE)) {
            cdng_sq_reset_counters();
            __atomic_store_n(&g_cdng_sq_restore_pending, 1u, __ATOMIC_RELEASE);
        }
        return 0;
    }

    /* Strictly True S&Q Live View only (never Still, Playback, or Timelapse), slot 0 only! */
    if (!og_sq_mode_active() || !og_live_movie_active()) {
        g_cdng_sq_was_slot0 = (uint8_t)cdng_sq_is_slot0();
        g_cdng_sq_slot0_debounce = 0u;
        return 0;
    }
    if (!cdng_sq_is_slot0()) {
        g_cdng_sq_was_slot0 = 0u;
        g_cdng_sq_slot0_debounce = CDNG_SQ_SLOT0_DEBOUNCE;
        return 0;
    }
    if (!g_cdng_sq_was_slot0) {
        g_cdng_sq_was_slot0 = 1u;
        if (g_cdng_sq_slot0_debounce == 0u)
            g_cdng_sq_slot0_debounce = CDNG_SQ_SLOT0_DEBOUNCE;
    }

    if (__atomic_load_n(&g_cdng_sq_restore_pending, __ATOMIC_ACQUIRE) != 0u) {
        /* Immediately yield to user MID 34 open/staging or user-initiated format/mode commit! */
        if (og_native_menu_has_staged() != 0) {
            __atomic_store_n(&g_cdng_sq_restore_pending, 0u, __ATOMIC_RELEASE);
            g_cdng_sq_baseline_valid = 0u;
            return 0;
        }
        const volatile uint32_t *fmt_cur_p = native_format_get();
        uint32_t cur_fmt = fmt_cur_p ? *fmt_cur_p : 0u;
        uint32_t cur_og_m = og_movie_adapter_active_mode();
        uint32_t fs_phase = __atomic_load_n(&r358_frontend_state[0], __ATOMIC_ACQUIRE);
        uint32_t fs_applied = __atomic_load_n(&r358_frontend_state[1], __ATOMIC_ACQUIRE);
        uint32_t rs_loaded = __atomic_load_n(&r334_restore_state_sym[0], __ATOMIC_ACQUIRE);
        uint32_t rs_wanted = __atomic_load_n(&r334_restore_state_sym[1], __ATOMIC_ACQUIRE);
        uint32_t cur_ff = (fs_applied != 0u ? 1u : 0u) |
                          ((rs_loaded != 0u && rs_wanted == 1u) ? 2u : 0u);
        uint64_t cur_req_id = __atomic_load_n(&ad_req_id, __ATOMIC_ACQUIRE);
        uint32_t mr_busy = (__atomic_load_n(&ad_mr_loading, __ATOMIC_ACQUIRE) != 0u ||
                            __atomic_load_n(&ad_mr_recall_pending, __ATOMIC_ACQUIRE) != 0u) ? 1u : 0u;

        if (g_cdng_sq_baseline_valid != 0u) {
            if (cur_req_id != g_cdng_sq_base_req_id) {
                __atomic_store_n(&g_cdng_sq_restore_pending, 0u, __ATOMIC_RELEASE);
                g_cdng_sq_baseline_valid = 0u;
                return 0;
            }
            if (g_cdng_sq_own_commits == 0u && !mr_busy) {
                if ((g_cdng_sq_base_og_m == 1u || g_cdng_sq_base_og_m == 2u ||
                     g_cdng_sq_base_og_m == 7u || g_cdng_sq_base_og_m == 8u) &&
                    cur_og_m == 0u && fs_phase == 0u) {
                    /* Normal-Movie-only mode retired on S&Q entry -> update baseline, do not cancel */
                    g_cdng_sq_base_og_m = 0u;
                    g_cdng_sq_base_fmt = cur_fmt;
                    g_cdng_sq_base_ff = cur_ff;
                } else if (cur_og_m != g_cdng_sq_base_og_m ||
                           cur_fmt != g_cdng_sq_base_fmt ||
                           cur_ff != g_cdng_sq_base_ff ||
                           fs_phase != 0u) {
                    __atomic_store_n(&g_cdng_sq_restore_pending, 0u, __ATOMIC_RELEASE);
                    g_cdng_sq_baseline_valid = 0u;
                    return 0;
                }
            }
        }

        if (og_movie_adapter_busy() || fs_phase != 0u ||
            __atomic_load_n(&ad_mr_loading, __ATOMIC_ACQUIRE) != 0u) {
            g_cdng_sq_wait_ticks = 2u;
            return 1;
        }
        if (!g_cdng_sq_baseline_valid) {
            g_cdng_sq_base_fmt = cur_fmt;
            g_cdng_sq_base_og_m = cur_og_m;
            g_cdng_sq_base_ff = cur_ff;
            g_cdng_sq_base_req_id = cur_req_id;
            g_cdng_sq_baseline_valid = 1u;
        }
        if (g_cdng_sq_settle_ticks > 0u) {
            g_cdng_sq_settle_ticks--;
            return 1;
        }
        if (g_cdng_sq_wait_ticks > 0u) {
            g_cdng_sq_wait_ticks--;
            return 1;
        }

        if (__atomic_exchange_n(&g_cdng_prev_lock, 1u, __ATOMIC_ACQUIRE) != 0u)
            return 1;
        uint32_t pending = __atomic_load_n(&g_cdng_sq_restore_pending, __ATOMIC_ACQUIRE);
        uint32_t snap_ok = __atomic_load_n(&g_cdng_sq_valid, __ATOMIC_ACQUIRE);
        cdng_prev_file_t snap;
        if (snap_ok)
            cdng_prev_bcopy(&snap, &g_cdng_sq_snap, sizeof(snap));
        __atomic_store_n(&g_cdng_prev_lock, 0u, __ATOMIC_RELEASE);

        if (!pending)
            return 0;
        if (!snap_ok || !cdng_sq_alias_allowed(snap.fmt_alias)) {
            __atomic_store_n(&g_cdng_sq_restore_pending, 0u, __ATOMIC_RELEASE);
            g_cdng_sq_baseline_valid = 0u;
            return 1;
        }
        if (++g_cdng_sq_restore_steps > CDNG_SQ_MAX_STEPS) {
            /* On retry exhaustion, block observe from overwriting valid
             * /setting/cdng_sq_prev.bin with cropped Stock unless user changes format! */
            cdng_prev_file_t cur_obs;
            g_cdng_sq_exhaust_blocked = 1u;
            g_cdng_sq_exhaust_alias   = cdng_sq_observe_live(&cur_obs) ? cur_obs.fmt_alias : 0xFFFFu;
            g_cdng_sq_exhaust_req_id  = __atomic_load_n(&ad_req_id, __ATOMIC_ACQUIRE);
            __atomic_store_n(&g_cdng_sq_restore_pending, 0u, __ATOMIC_RELEASE);
            g_cdng_sq_baseline_valid = 0u;
            return 1;
        }

        const volatile uint32_t *apsc_set_p = native_apsc_set_get();
        const volatile uint32_t *proxy_p    = native_proxy_get();
        const volatile uint32_t *fmt_p      = native_format_get();
        uint32_t cur_apsc_set = (apsc_set_p && *apsc_set_p <= 2u) ? *apsc_set_p : 0xFFu;
        uint8_t  want_apsc    = snap.apsc_raw;
        uint16_t target_al    = snap.fmt_alias;

        /* Step 0: Clear manual APS-C ON (e.g. after Normal Movie S35 4.6K RAW) before Step 1.
         * Never mutate Normal Movie FPS PRMs in S&Q; bounce via 138 if 4K 50/60p HAITA blocks! */
        if ((g_cdng_sq_done_mask & CDNG_SQ_DONE_PRE_APSC) == 0u) {
            int need_clear = 0;
            uint32_t clear_raw = 2u; /* OFF */
            if (cur_apsc_set == 0u) {
                if (want_apsc == 1u || want_apsc == 2u) {
                    need_clear = 1;
                    clear_raw = (uint32_t)want_apsc;
                } else if (cdng_prev_alias_is_custom(target_al)) {
                    need_clear = 1;
                    clear_raw = 2u;
                }
            } else if ((want_apsc == 1u || want_apsc == 2u) &&
                       cur_apsc_set != 0xFFu && cur_apsc_set != (uint32_t)want_apsc) {
                need_clear = 1;
                clear_raw = (uint32_t)want_apsc;
            }
            if (need_clear && g_cdng_sq_pre_apsc_tries < 3u) {
                uint32_t fmt_v = fmt_p ? *fmt_p : 0u;
                int on_4k = (fmt_v == 6u || fmt_v == 7u || fmt_v == 9u) ? 1 : 0;
                if (on_4k && (!og_sq_ff_parked() || g_cdng_sq_pre_apsc_tries > 0u)) {
                    g_cdng_sq_pre_apsc_tries++;
                    g_cdng_sq_own_commits++;
                    cdng_internal_menu_commit(CDNG_PREV_ALIAS_SHD);
                    g_cdng_sq_base_req_id = __atomic_load_n(&ad_req_id, __ATOMIC_ACQUIRE);
                    g_cdng_sq_wait_ticks = 5u;
                    return 1;
                }
                g_cdng_sq_pre_apsc_tries++;
                stock_apsc_commit(CDNG_PREV_ALIAS_APSC_ON + clear_raw);
                g_cdng_sq_wait_ticks = 3u;
                return 1;
            }
            g_cdng_sq_done_mask |= CDNG_SQ_DONE_PRE_APSC;
        }

        /* Step 1: Restore S&Q File Format (live 50/60fps 4KFF via og_r358_commit_ff, parked 1..30fps 4KFF, 3.5K, Stock) */
        if (!cdng_sq_current_matches(target_al)) {
            g_cdng_sq_own_commits++;
            cdng_commit_format_bg(target_al);
            g_cdng_sq_base_req_id = __atomic_load_n(&ad_req_id, __ATOMIC_ACQUIRE);
            g_cdng_sq_wait_ticks = 5u;
            return 1;
        }

        /* Step 2: Restore Stock APS-C ON (never on custom modes) & Proxy ON (unless 5643/5644),
         * then clear g_cdng_sq_restore_pending = 0 keeping g_cdng_sq_valid = 1! */
        if ((g_cdng_sq_done_mask & CDNG_SQ_DONE_APSC) == 0u) {
            if (want_apsc <= 2u && !(cdng_prev_alias_is_custom(target_al) && want_apsc == 0u)) {
                if (cur_apsc_set != 0xFFu && cur_apsc_set != (uint32_t)want_apsc &&
                    g_cdng_sq_step2_apsc_tries < 1u) {
                    g_cdng_sq_step2_apsc_tries++;
                    stock_apsc_commit(CDNG_PREV_ALIAS_APSC_ON + (uint32_t)want_apsc);
                    g_cdng_sq_wait_ticks = 3u;
                    return 1;
                }
            }
            g_cdng_sq_done_mask |= CDNG_SQ_DONE_APSC;
        }

        if ((g_cdng_sq_done_mask & CDNG_SQ_DONE_PROXY) == 0u) {
            if (snap.proxy_raw == 0u && !cdng_prev_alias_forbids_proxy(target_al)) {
                if (proxy_p && *proxy_p != 0u) {
                    g_cdng_sq_done_mask |= CDNG_SQ_DONE_PROXY;
                    stock_proxy_commit(CDNG_PREV_ALIAS_PROXY_ON);
                    g_cdng_sq_wait_ticks = 3u;
                    return 1;
                }
            }
            g_cdng_sq_done_mask |= CDNG_SQ_DONE_PROXY;
        }

        __atomic_store_n(&g_cdng_sq_restore_pending, 0u, __ATOMIC_RELEASE);
        g_cdng_sq_baseline_valid = 0u;
        return 1;
    }

    /* Settled True S&Q (pending == 0, slot 0): suppress observe while adapter is still recalling
     * MR / settling / verifying CP, plus 5-tick slot0-entry debounce on mr_slot != 0 -> 0. */
    if (og_movie_adapter_busy() ||
        __atomic_load_n(&r358_frontend_state[0], __ATOMIC_ACQUIRE) != 0u ||
        og_native_menu_has_staged() != 0 ||
        __atomic_load_n(&ad_mr_loading, __ATOMIC_ACQUIRE) != 0u ||
        __atomic_load_n(&ad_mr_recall_pending, __ATOMIC_ACQUIRE) != 0u ||
        __atomic_load_n(&ad_idle_settle_ticks, __ATOMIC_ACQUIRE) != 0u ||
        __atomic_load_n(&ad_need_cp_verify, __ATOMIC_ACQUIRE) != 0u)
        return 0;

    if (g_cdng_sq_slot0_debounce > 0u) {
        g_cdng_sq_slot0_debounce--;
        return 0;
    }

    cdng_prev_file_t live;
    if (!cdng_sq_observe_live(&live))
        return 0;

    if (g_cdng_sq_exhaust_blocked != 0u) {
        uint64_t cur_req = __atomic_load_n(&ad_req_id, __ATOMIC_ACQUIRE);
        if (g_cdng_sq_exhaust_alias == 0xFFFFu) {
            g_cdng_sq_exhaust_alias = live.fmt_alias;
            return 0;
        }
        if (live.fmt_alias == g_cdng_sq_exhaust_alias &&
            cur_req == g_cdng_sq_exhaust_req_id)
            return 0;
        g_cdng_sq_exhaust_blocked = 0u;
        g_cdng_sq_exhaust_alias = 0u;
    }

    if (__atomic_exchange_n(&g_cdng_prev_lock, 1u, __ATOMIC_ACQUIRE) != 0u)
        return 0;
    if (__atomic_load_n(&g_cdng_sq_restore_pending, __ATOMIC_ACQUIRE) == 0u &&
        ap_cdng_menu_get_mode() != 0u) {
        int changed = (!__atomic_load_n(&g_cdng_sq_valid, __ATOMIC_ACQUIRE) ||
                       !cdng_sq_snap_same(&g_cdng_sq_snap, &live)) ? 1 : 0;
        if (changed) {
            cdng_prev_bcopy(&g_cdng_sq_snap, &live, sizeof(live));
            __atomic_store_n(&g_cdng_sq_valid, 1u, __ATOMIC_RELEASE);
            cdng_prev_write_file_ex(cdng_sq_tmp_path, cdng_sq_file_path, &live);
        }
    }
    __atomic_store_n(&g_cdng_prev_lock, 0u, __ATOMIC_RELEASE);
    return 0;
}

/* Exported to sq_custom_ap.c (sq_on_enter_policy_hook): returns 1 while S&Q RAW-shadow restore
 * is armed/in-progress — including cold boot directly in S&Q before cdng_cfg.bin loads —
 * so Normal Movie RAW=3.5K OG never prematurely clamps S&Q PRM 0x055c! */
__attribute__((visibility("default")))
int cdng_sq_restore_is_pending(void) {
    if (!cdng_sq_is_slot0())
        return 0;
    if (!__atomic_load_n(&g_cdng_sq_boot_checked, __ATOMIC_ACQUIRE) &&
        !__atomic_load_n(&g_cdng_sq_valid, __ATOMIC_ACQUIRE) &&
        !__atomic_load_n(&g_cdng_sq_restore_pending, __ATOMIC_ACQUIRE)) {
        cdng_sq_boot_probe_once(ap_cdng_menu_get_mode() == 0u ? 1 : 0);
    }
    if (ap_cdng_menu_get_mode() == 0u) {
        if (__atomic_load_n(&cdng_boot_synced, __ATOMIC_ACQUIRE) != 0u ||
            __atomic_load_n(&g_cdng_sq_boot_raw_on, __ATOMIC_ACQUIRE) == 0u)
            return 0;
    }
    return (__atomic_load_n(&g_cdng_sq_restore_pending, __ATOMIC_ACQUIRE) != 0u) ? 1 : 0;
}

/* Hook 1 (called from PH[26] cdng_menu_persist_and_sync): capture on 0->1, arm restore on 1->0.
 * Strictly guard cdng_prev.bin / cdng_sq_prev.bin capture & dirty tracking on MR slot 0 so
 * toggling RAW in MR1..3 NEVER overwrites MR0's pre-RAW snapshot with an MR1..3 format! */
__attribute__((visibility("default")))
void cdng_prev_on_toggle_hook(uint32_t prev_en, uint32_t en, uint32_t prev_res) {
    int slot0 = cdng_sq_is_slot0();
    if (en != 0u) {
        int in_nm_live_s0 = (slot0 && og_live_movie_active() != 0 && !og_sq_mode_active()) ? 1 : 0;
        while (__atomic_exchange_n(&g_cdng_prev_lock, 1u, __ATOMIC_ACQUIRE)) {}
        (void)__atomic_add_fetch(&g_cdng_prev_gen, 1u, __ATOMIC_ACQ_REL);
        __atomic_store_n(&g_cdng_prev_boot_checked, 1u, __ATOMIC_RELEASE);
        __atomic_store_n(&g_cdng_prev_restore_pending, 0u, __ATOMIC_RELEASE);
        __atomic_store_n(&g_cdng_prev_legacy_og_exit, 0u, __ATOMIC_RELEASE);
        g_cdng_prev_restore_steps = 0u;
        g_cdng_prev_wait_ticks = 0u;
        g_cdng_prev_done_mask = 0u;
        g_cdng_prev_pre_apsc_tries = 0u;
        g_cdng_prev_step2_apsc_tries = 0u;
        if (in_nm_live_s0) {
            __atomic_store_n(&g_cdng_prev_shadow_dirty, 1u, __ATOMIC_RELEASE);
        }

        /* Only capture when on MR slot 0 and no valid pre-RAW snapshot is already armed in RAM or
         * on disk, so multi-res switches, MR1..3 toggles, cold reboot while RAW ON, or mid-restore
         * OFF->ON NEVER overwrite MR0's original pre-RAW state! */
        if (prev_en == 0u && !__atomic_load_n(&g_cdng_prev_snap_valid, __ATOMIC_ACQUIRE)) {
            cdng_prev_file_t disk;
            if (cdng_prev_read_file(&disk)) {
                cdng_prev_bcopy(&g_cdng_prev_snap, &disk, sizeof(disk));
                __atomic_store_n(&g_cdng_prev_snap_valid, 1u, __ATOMIC_RELEASE);
                __atomic_store_n(&g_cdng_prev_shadow_dirty, 1u, __ATOMIC_RELEASE);
            } else if (slot0) {
                if (!in_nm_live_s0) {
                    __atomic_store_n(&g_cdng_prev_shadow_dirty, 0u, __ATOMIC_RELEASE);
                }
                cdng_prev_file_t snap;
                if (cdng_prev_capture_live(&snap)) {
                    cdng_prev_bcopy(&g_cdng_prev_snap, &snap, sizeof(snap));
                    __atomic_store_n(&g_cdng_prev_snap_valid, 1u, __ATOMIC_RELEASE);
                    cdng_prev_write_file(&snap);
                }
            }
        }
        /* on 0 -> 1 in MR slot 0, seed g_cdng_sq_snap if not already valid and
         * pre-RAW alias is S&Q-allowed (136..140, 5638/5639, 5643..5646); MR1..3 never seeds! */
        __atomic_store_n(&g_cdng_sq_boot_raw_on, 0u, __ATOMIC_RELEASE);
        if (prev_en == 0u) {
            __atomic_store_n(&g_cdng_sq_boot_checked, 1u, __ATOMIC_RELEASE);
            if (!__atomic_load_n(&g_cdng_sq_valid, __ATOMIC_ACQUIRE)) {
                cdng_prev_file_t sq_disk;
                if (cdng_prev_read_file_ex(cdng_sq_file_path, CDNG_SQ_MAGIC, 1, &sq_disk)) {
                    cdng_prev_bcopy(&g_cdng_sq_snap, &sq_disk, sizeof(sq_disk));
                    __atomic_store_n(&g_cdng_sq_valid, 1u, __ATOMIC_RELEASE);
                    cdng_sq_reset_counters();
                    __atomic_store_n(&g_cdng_sq_restore_pending, 1u, __ATOMIC_RELEASE);
                } else if (slot0 &&
                           __atomic_load_n(&g_cdng_prev_snap_valid, __ATOMIC_ACQUIRE) &&
                           cdng_sq_alias_allowed(g_cdng_prev_snap.fmt_alias)) {
                    cdng_prev_bcopy(&g_cdng_sq_snap, &g_cdng_prev_snap, sizeof(g_cdng_sq_snap));
                    g_cdng_sq_snap.magic    = CDNG_SQ_MAGIC;
                    g_cdng_sq_snap.s4k_fps  = 0xFFu;
                    g_cdng_sq_snap.shd_fps  = 0xFFu;
                    g_cdng_sq_snap.reserved = 0u;
                    g_cdng_sq_snap.crc32    = cdng_prev_crc32((const uint8_t *)&g_cdng_sq_snap, 20u);
                    __atomic_store_n(&g_cdng_sq_valid, 1u, __ATOMIC_RELEASE);
                    cdng_sq_reset_counters();
                    __atomic_store_n(&g_cdng_sq_restore_pending, 1u, __ATOMIC_RELEASE);
                    cdng_prev_write_file_ex(cdng_sq_tmp_path, cdng_sq_file_path, &g_cdng_sq_snap);
                }
            }
            (void)__atomic_add_fetch(&g_cdng_mid34_ui_rev, 1u, __ATOMIC_ACQ_REL);
        }
        cdng_raw_boot_probe_invalidate();
        __atomic_store_n(&g_cdng_prev_lock, 0u, __ATOMIC_RELEASE);
        return;
    }

    /* Handle BOTH 1 -> 0 AND pre-sync 0 -> 0 (when cdng_cfg.bin on
     * disk had RAW=ON or S&Q/prev shadow state was armed before cdng_boot_synced settled). */
    if (prev_en != 0u ||
        __atomic_load_n(&cdng_boot_synced, __ATOMIC_ACQUIRE) == 0u ||
        __atomic_load_n(&g_cdng_sq_valid, __ATOMIC_ACQUIRE) != 0u ||
        __atomic_load_n(&g_cdng_sq_restore_pending, __ATOMIC_ACQUIRE) != 0u ||
        __atomic_load_n(&g_cdng_sq_boot_raw_on, __ATOMIC_ACQUIRE) != 0u ||
        __atomic_load_n(&g_cdng_prev_snap_valid, __ATOMIC_ACQUIRE) != 0u) {
        while (__atomic_exchange_n(&g_cdng_prev_lock, 1u, __ATOMIC_ACQUIRE)) {}
        (void)__atomic_add_fetch(&g_cdng_prev_gen, 1u, __ATOMIC_ACQ_REL);
        __atomic_store_n(&g_cdng_prev_boot_checked, 1u, __ATOMIC_RELEASE);
        /* on RAW -> OFF, always clear S&Q shadow state & unlink cdng_sq_prev.bin */
        __atomic_store_n(&g_cdng_sq_boot_checked, 1u, __ATOMIC_RELEASE);
        __atomic_store_n(&g_cdng_sq_boot_raw_on, 0u, __ATOMIC_RELEASE);
        __atomic_store_n(&g_cdng_sq_valid, 0u, __ATOMIC_RELEASE);
        __atomic_store_n(&g_cdng_sq_restore_pending, 0u, __ATOMIC_RELEASE);
        cdng_sq_reset_counters();
        cdng_prev_unlink_file_ex(cdng_sq_file_path, cdng_sq_tmp_path);

        if (!__atomic_load_n(&g_cdng_prev_snap_valid, __ATOMIC_ACQUIRE)) {
            cdng_prev_file_t disk;
            if (cdng_prev_read_file(&disk)) {
                cdng_prev_bcopy(&g_cdng_prev_snap, &disk, sizeof(disk));
                __atomic_store_n(&g_cdng_prev_snap_valid, 1u, __ATOMIC_RELEASE);
                __atomic_store_n(&g_cdng_prev_shadow_dirty, 1u, __ATOMIC_RELEASE);
            }
        }
        int legacy_dirty = (slot0 && prev_en != 0u &&
                            !__atomic_load_n(&g_cdng_prev_snap_valid, __ATOMIC_ACQUIRE) &&
                            (prev_res == 1u || prev_res == 3u || prev_res == 5u ||
                             cdng_prev_mode_is_raw_og(og_movie_adapter_active_mode()))) ? 1 : 0;
        int in_nm_live_off = (slot0 && prev_en != 0u &&
                              og_live_movie_active() != 0 && !og_sq_mode_active()) ? 1 : 0;
        if (in_nm_live_off || legacy_dirty) {
            __atomic_store_n(&g_cdng_prev_shadow_dirty, 1u, __ATOMIC_RELEASE);
        }
        g_cdng_prev_restore_steps = 0u;
        g_cdng_prev_wait_ticks = 0u;
        g_cdng_prev_done_mask = 0u;
        g_cdng_prev_pre_apsc_tries = 0u;
        g_cdng_prev_step2_apsc_tries = 0u;
        if (__atomic_load_n(&g_cdng_prev_shadow_dirty, __ATOMIC_ACQUIRE) == 0u) {
            /* Non-live Still/Playback or MR1..3 OFF->ON->OFF never applied a shadow carrier to MR0! */
            __atomic_store_n(&g_cdng_prev_snap_valid, 0u, __ATOMIC_RELEASE);
            __atomic_store_n(&g_cdng_prev_legacy_og_exit, 0u, __ATOMIC_RELEASE);
            __atomic_store_n(&g_cdng_prev_restore_pending, 0u, __ATOMIC_RELEASE);
            cdng_prev_unlink_file();
        } else if (__atomic_load_n(&g_cdng_prev_snap_valid, __ATOMIC_ACQUIRE)) {
            __atomic_store_n(&g_cdng_prev_legacy_og_exit, 0u, __ATOMIC_RELEASE);
            __atomic_store_n(&g_cdng_prev_restore_pending, 1u, __ATOMIC_RELEASE);
        } else if (legacy_dirty) {
            /* Legacy upgrade fallback (when RAW ON has no cdng_prev.bin on disk). */
            __atomic_store_n(&g_cdng_prev_legacy_og_exit, 1u, __ATOMIC_RELEASE);
            __atomic_store_n(&g_cdng_prev_restore_pending, 1u, __ATOMIC_RELEASE);
        } else {
            __atomic_store_n(&g_cdng_prev_shadow_dirty, 0u, __ATOMIC_RELEASE);
            __atomic_store_n(&g_cdng_prev_legacy_og_exit, 0u, __ATOMIC_RELEASE);
            __atomic_store_n(&g_cdng_prev_restore_pending, 0u, __ATOMIC_RELEASE);
        }
        cdng_raw_boot_probe_invalidate();
        (void)__atomic_add_fetch(&g_cdng_mid34_ui_rev, 1u, __ATOMIC_ACQ_REL);
        __atomic_store_n(&g_cdng_prev_lock, 0u, __ATOMIC_RELEASE);
    }
}

/* Hook 2 (called from PH[26] ap_cdng_poll when !ap_cdng_is_recording() after disarm drains):
 *   - cur_en != 0: S&Q RAW-shadow arm/restore/observe engine (/setting/cdng_sq_prev.bin).
 *   - cur_en == 0: Normal Movie pre-RAW boot-resume probe & bounded restore (/setting/cdng_prev.bin).
 * Strictly guards MR0 snapshot capture, shadow_dirty, and restore against MR1..3! */
__attribute__((visibility("default")))
int cdng_prev_poll_step_hook(int live_movie) {
    int slot0 = cdng_sq_is_slot0();
    if (ap_cdng_menu_get_mode() != 0u) {
        if (!__atomic_load_n(&g_cdng_prev_boot_checked, __ATOMIC_ACQUIRE)) {
            cdng_prev_file_t disk;
            int disk_ok = cdng_prev_read_file(&disk);
            while (__atomic_exchange_n(&g_cdng_prev_lock, 1u, __ATOMIC_ACQUIRE)) {}
            if (!__atomic_load_n(&g_cdng_prev_boot_checked, __ATOMIC_ACQUIRE)) {
                if (disk_ok) {
                    __atomic_store_n(&g_cdng_prev_shadow_dirty, 1u, __ATOMIC_RELEASE);
                    if (!__atomic_load_n(&g_cdng_prev_snap_valid, __ATOMIC_ACQUIRE)) {
                        cdng_prev_bcopy(&g_cdng_prev_snap, &disk, sizeof(disk));
                        __atomic_store_n(&g_cdng_prev_snap_valid, 1u, __ATOMIC_RELEASE);
                        (void)__atomic_add_fetch(&g_cdng_mid34_ui_rev, 1u, __ATOMIC_ACQ_REL);
                    }
                }
                __atomic_store_n(&g_cdng_prev_boot_checked, 1u, __ATOMIC_RELEASE);
            }
            __atomic_store_n(&g_cdng_prev_lock, 0u, __ATOMIC_RELEASE);
        }
        if (slot0 && live_movie && !og_sq_mode_active() &&
            __atomic_load_n(&ad_mr_loading, __ATOMIC_ACQUIRE) == 0u &&
            __atomic_load_n(&ad_mr_recall_pending, __ATOMIC_ACQUIRE) == 0u) {
            /* If user toggled RAW ON while on MR1..3 and just returned to MR0 live Movie,
             * load existing disk snapshot first; only if none exists on disk, lazily capture MR0's
             * pre-RAW format BEFORE cdng_carrier_enforce_step() modifies it! */
            if (!__atomic_load_n(&g_cdng_prev_snap_valid, __ATOMIC_ACQUIRE)) {
                cdng_prev_file_t snap;
                int from_disk = cdng_prev_read_file(&snap);
                int have_snap = from_disk ? 1 : cdng_prev_capture_live(&snap);
                if (have_snap) {
                    while (__atomic_exchange_n(&g_cdng_prev_lock, 1u, __ATOMIC_ACQUIRE)) {}
                    if (!__atomic_load_n(&g_cdng_prev_snap_valid, __ATOMIC_ACQUIRE) &&
                        ap_cdng_menu_get_mode() != 0u) {
                        cdng_prev_bcopy(&g_cdng_prev_snap, &snap, sizeof(snap));
                        __atomic_store_n(&g_cdng_prev_snap_valid, 1u, __ATOMIC_RELEASE);
                        if (!from_disk) {
                            cdng_prev_write_file(&snap);
                        }
                        (void)__atomic_add_fetch(&g_cdng_mid34_ui_rev, 1u, __ATOMIC_ACQ_REL);
                    }
                    __atomic_store_n(&g_cdng_prev_lock, 0u, __ATOMIC_RELEASE);
                }
            }
            __atomic_store_n(&g_cdng_prev_shadow_dirty, 1u, __ATOMIC_RELEASE);
        }
        return cdng_sq_poll_step(live_movie);
    }

    if (!__atomic_load_n(&g_cdng_prev_boot_checked, __ATOMIC_ACQUIRE)) {
        cdng_prev_file_t disk;
        cdng_prev_file_t sq_disk;
        int disk_ok = cdng_prev_read_file(&disk);
        int sq_disk_ok = cdng_prev_read_file_ex(cdng_sq_file_path, CDNG_SQ_MAGIC, 1, &sq_disk);
        if (__atomic_exchange_n(&g_cdng_prev_lock, 1u, __ATOMIC_ACQUIRE) != 0u)
            return 1;
        int unlink_sq = 0;
        if (!__atomic_load_n(&g_cdng_prev_boot_checked, __ATOMIC_ACQUIRE)) {
            if (sq_disk_ok ||
                __atomic_load_n(&g_cdng_sq_valid, __ATOMIC_ACQUIRE) != 0u ||
                __atomic_load_n(&g_cdng_sq_restore_pending, __ATOMIC_ACQUIRE) != 0u ||
                __atomic_load_n(&g_cdng_sq_boot_raw_on, __ATOMIC_ACQUIRE) != 0u) {
                unlink_sq = sq_disk_ok;
                __atomic_store_n(&g_cdng_sq_boot_checked, 1u, __ATOMIC_RELEASE);
                __atomic_store_n(&g_cdng_sq_boot_raw_on, 0u, __ATOMIC_RELEASE);
                __atomic_store_n(&g_cdng_sq_valid, 0u, __ATOMIC_RELEASE);
                __atomic_store_n(&g_cdng_sq_restore_pending, 0u, __ATOMIC_RELEASE);
                cdng_sq_reset_counters();
            }
            if (!__atomic_load_n(&g_cdng_prev_restore_pending, __ATOMIC_ACQUIRE) && disk_ok) {
                cdng_prev_bcopy(&g_cdng_prev_snap, &disk, sizeof(disk));
                __atomic_store_n(&g_cdng_prev_snap_valid, 1u, __ATOMIC_RELEASE);
                __atomic_store_n(&g_cdng_prev_shadow_dirty, 1u, __ATOMIC_RELEASE);
                __atomic_store_n(&g_cdng_prev_legacy_og_exit, 0u, __ATOMIC_RELEASE);
                g_cdng_prev_restore_steps = 0u;
                g_cdng_prev_wait_ticks = 0u;
                g_cdng_prev_done_mask = 0u;
                g_cdng_prev_pre_apsc_tries = 0u;
                g_cdng_prev_step2_apsc_tries = 0u;
                __atomic_store_n(&g_cdng_prev_restore_pending, 1u, __ATOMIC_RELEASE);
            }
            __atomic_store_n(&g_cdng_prev_boot_checked, 1u, __ATOMIC_RELEASE);
        }
        __atomic_store_n(&g_cdng_prev_lock, 0u, __ATOMIC_RELEASE);
        if (unlink_sq) {
            cdng_prev_unlink_file_ex(cdng_sq_file_path, cdng_sq_tmp_path);
            cdng_raw_boot_probe_invalidate();
        }
    }

    if (!__atomic_load_n(&g_cdng_prev_restore_pending, __ATOMIC_ACQUIRE))
        return 0;

    if (ap_cdng_is_recording())
        return 1;
    /* Strictly require MR slot 0 Normal Movie Live View (matching cdng_carrier_enforce_step):
     * defers cleanly during MR1..3, MR recall/loading, Playback/Post-USB Menu, Still/S&Q dial,
     * and Photo Direct REC. */
    if (!slot0 || !live_movie || og_sq_mode_active() ||
        __atomic_load_n(&ad_mr_loading, __ATOMIC_ACQUIRE) != 0u ||
        __atomic_load_n(&ad_mr_recall_pending, __ATOMIC_ACQUIRE) != 0u) {
        return 1;
    }

    if (g_cdng_prev_wait_ticks > 0u) {
        g_cdng_prev_wait_ticks--;
        return 1;
    }
    if (og_movie_adapter_busy()) {
        g_cdng_prev_wait_ticks = 2u;
        return 1;
    }

    if (__atomic_exchange_n(&g_cdng_prev_lock, 1u, __ATOMIC_ACQUIRE) != 0u)
        return 1;
    uint32_t gen0 = __atomic_load_n(&g_cdng_prev_gen, __ATOMIC_ACQUIRE);
    uint32_t pending = __atomic_load_n(&g_cdng_prev_restore_pending, __ATOMIC_ACQUIRE);
    uint32_t legacy = __atomic_load_n(&g_cdng_prev_legacy_og_exit, __ATOMIC_ACQUIRE);
    uint32_t snap_ok = __atomic_load_n(&g_cdng_prev_snap_valid, __ATOMIC_ACQUIRE);
    cdng_prev_file_t snap;
    if (snap_ok)
        cdng_prev_bcopy(&snap, &g_cdng_prev_snap, sizeof(snap));
    __atomic_store_n(&g_cdng_prev_lock, 0u, __ATOMIC_RELEASE);

    if (!pending)
        return 0;

    if (legacy) {
        if (!cdng_prev_mode_is_raw_og(og_movie_adapter_active_mode()) ||
            ++g_cdng_prev_restore_steps > 6u) {
            cdng_prev_finish_cleanup(gen0);
            return 1;
        }
        cdng_internal_menu_commit(CDNG_PREV_ALIAS_S4K);
        g_cdng_prev_wait_ticks = 5u;
        return 1;
    }

    if (!snap_ok || ++g_cdng_prev_restore_steps > CDNG_PREV_MAX_STEPS) {
        cdng_prev_finish_cleanup(gen0);
        return 1;
    }

    const volatile uint32_t *ntsc_p = native_ntsc_get();
    uint8_t cur_tv = (ntsc_p && *ntsc_p <= 1u) ? (uint8_t)*ntsc_p : 0u; /* 0=NTSC, 1=PAL */
    int is_ntsc = (cur_tv == 0u) ? 1 : 0;
    uint16_t target_al = cdng_prev_effective_alias(snap.fmt_alias, is_ntsc);
    if (!cdng_prev_alias_valid(target_al)) {
        cdng_prev_finish_cleanup(gen0);
        return 1;
    }

    const volatile uint32_t *apsc_act_p = native_apsc_get();
    const volatile uint32_t *apsc_set_p = native_apsc_set_get();
    const volatile uint32_t *proxy_p    = native_proxy_get();
    const volatile uint32_t *f4_p       = native_frame_get();
    const volatile uint32_t *fh_p       = native_shd_frame_get();

    uint32_t cur_apsc_act = (apsc_act_p && *apsc_act_p <= 2u) ? *apsc_act_p : 0xFFu;
    uint32_t cur_apsc_set = (apsc_set_p && *apsc_set_p <= 2u) ? *apsc_set_p : 0xFFu;
    uint8_t  want_apsc    = snap.apsc_raw;

    /* Step 0 (Pre-format APS-C restore & HAITA clear):
     * Whenever want_apsc is non-ON (AUTO=1 or OFF=2) OR target_al is a custom FF/OG/5.8K mode,
     * clear any 50/60p HAITA on the CURRENT format and restore non-ON APS-C BEFORE Step 1!
     * This eliminates Step 1 <-> Step 2 ping-pong when restoring HS 4K / S-I 4K with APS-C=AUTO/OFF. */
    int need_pre_apsc = 0;
    uint32_t pre_apsc_raw = 2u; /* OFF */
    if (want_apsc == 1u || want_apsc == 2u) {
        need_pre_apsc = 1;
        pre_apsc_raw = (uint32_t)want_apsc;
    } else if (cdng_prev_alias_is_custom(target_al)) {
        need_pre_apsc = 1;
        pre_apsc_raw = 2u; /* OFF */
    }
    if ((g_cdng_prev_done_mask & CDNG_PREV_DONE_PRE_APSC) == 0u) {
        int step0_need_set = (need_pre_apsc && cur_apsc_set != 0xFFu && cur_apsc_set != pre_apsc_raw) ? 1 : 0;
        int step0_need_act = (cdng_prev_alias_is_custom(target_al) &&
                              !cdng_prev_current_matches(target_al) &&
                              cur_apsc_act == 0u) ? 1 : 0;
        if (step0_need_set || step0_need_act) {
            if (cdng_prev_clear_haita_for_apsc_off(is_ntsc))
                return 1;
            if (step0_need_set && g_cdng_prev_pre_apsc_tries < 2u) {
                g_cdng_prev_pre_apsc_tries++;
                stock_apsc_commit(CDNG_PREV_ALIAS_APSC_ON + pre_apsc_raw);
                g_cdng_prev_wait_ticks = 3u;
                return 1;
            }
            if (step0_need_act && g_cdng_prev_pre_apsc_tries < 2u) {
                g_cdng_prev_pre_apsc_tries++;
                stock_apsc_commit(CDNG_PREV_ALIAS_APSC_OFF);
                g_cdng_prev_wait_ticks = 3u;
                return 1;
            }
        }
        g_cdng_prev_done_mask |= CDNG_PREV_DONE_PRE_APSC;
    }

    /* Step 1: Restore MID 34 File Format (live 5638/5639 stock-path via og_r358_commit_ff!) */
    if (!cdng_prev_current_matches(target_al)) {
        cdng_commit_format_bg(target_al);
        g_cdng_prev_wait_ticks = 5u;
        return 1;
    }

    /* Step 2: Restore APS-C (MID 175: 0=ON 0x279, 1=AUTO 0x27a, 2=OFF 0x27b).
     * Non-ON want_apsc (AUTO/OFF) was already restored in Step 0 before Step 1;
     * NEVER force APS-C ON (0) onto custom FF/OG/5.8K modes, and NEVER bounce MID 34 here! */
    if ((g_cdng_prev_done_mask & CDNG_PREV_DONE_APSC) == 0u) {
        if (want_apsc <= 2u && !(cdng_prev_alias_is_custom(target_al) && want_apsc == 0u)) {
            if (cur_apsc_set != 0xFFu && cur_apsc_set != (uint32_t)want_apsc &&
                g_cdng_prev_step2_apsc_tries < 1u) {
                g_cdng_prev_step2_apsc_tries++;
                stock_apsc_commit(CDNG_PREV_ALIAS_APSC_ON + (uint32_t)want_apsc);
                g_cdng_prev_wait_ticks = 3u;
                return 1;
            }
        }
        g_cdng_prev_done_mask |= CDNG_PREV_DONE_APSC;
    }

    /* Step 3: Restore MID 38 (PRM 0x530: XAVC S 4K 137 & 3.5K HS/S OG 5643/5644) or
     * MID 39 (PRM 0x531: XAVC S HD 138 & 3.5K S/HS HD 5645/5646) FPS if TV system unchanged.
     * Runs AFTER Step 2 so restoring 4K 50/60p doesn't block APS-C OFF/AUTO.
     * (HS 4K 136 / S-I 4K 139 / S-I HD 140 FPS PRMs were never mutated by RAW carrier enforcer.) */
    if (snap.ntsc == cur_tv) {
        if ((target_al == CDNG_PREV_ALIAS_S4K ||
             target_al == CDNG_PREV_ALIAS_OG_35HS ||
             target_al == CDNG_PREV_ALIAS_OG_35S) && snap.s4k_fps <= 4u) {
            uint32_t want_fps = (uint32_t)snap.s4k_fps;
            if (f4_p && *f4_p != want_fps) {
                native_s4k_frame_set(want_fps);
                stock_shd_frame_commit(CDNG_PREV_ALIAS_S4K_60P + want_fps);
                g_cdng_prev_wait_ticks = 3u;
                return 1;
            }
        } else if ((target_al == CDNG_PREV_ALIAS_SHD ||
                    target_al == CDNG_PREV_ALIAS_OG_35SH ||
                    target_al == CDNG_PREV_ALIAS_OG_35HH) && snap.shd_fps <= 6u) {
            uint32_t want_fps = (uint32_t)snap.shd_fps;
            if (fh_p && *fh_p != want_fps) {
                native_shd_frame_set(want_fps);
                stock_shd_frame_commit(CDNG_PREV_ALIAS_SHD_60P + want_fps);
                g_cdng_prev_wait_ticks = 3u;
                return 1;
            }
        }
    }

    /* Step 4: Restore Proxy (MID 172: 0=ON 0x26e) unless target is OG 3:2 (5641..5644) */
    if (snap.proxy_raw == 0u && !cdng_prev_alias_forbids_proxy(target_al)) {
        if (proxy_p && *proxy_p != 0u) {
            stock_proxy_commit(CDNG_PREV_ALIAS_PROXY_ON);
            g_cdng_prev_wait_ticks = 3u;
            return 1;
        }
    }

    /* All restore steps converged -> unlink /setting/cdng_prev.bin & clear RAM state! */
    cdng_prev_finish_cleanup(gen0);
    return 1;
}

/* Hook 3 (called from PH[26] ap_cdng_is_idle): keep tick runtime at 50 Hz ONLY while:
 *   - Normal Movie Live View has cur_en == 0 && g_cdng_prev_restore_pending != 0, OR
 *   - True S&Q Live View (slot 0) has cur_en != 0 && g_cdng_sq_restore_pending != 0.
 * Returns 0 everywhere else so standby sleeps cleanly at 10 Hz! */
__attribute__((visibility("default")))
int cdng_prev_is_pending_hook(void) {
#ifdef STAGE1C_DREC_4KFF
    if (drec_4kff_is_active())
        return 1;
#endif
    if (ap_cdng_menu_get_mode() != 0u) {
        if (__atomic_load_n(&g_cdng_sq_restore_pending, __ATOMIC_ACQUIRE) == 0u)
            return 0;
        if (!og_sq_mode_active() || !og_live_movie_active())
            return 0;
        return cdng_sq_is_slot0() ? 1 : 0;
    }
    if (__atomic_load_n(&g_cdng_prev_restore_pending, __ATOMIC_ACQUIRE) == 0u)
        return 0;
    if (og_sq_mode_active() || !cdng_sq_is_slot0())
        return 0;
    return og_live_movie_active() ? 1 : 0;
}

/* Pure read-only atomic getters & lock-free, zero-side-effect shadow/restore
 * predicate for sq_custom_ap.c across ALL dials AND the 10-tick cold-boot pre-sync window
 * (0 spinlocks acquired, 0 cdng_prev/cdng_sq state mutations, 0 TOCTOU races with ap_cdng_poll,
 * and 0 steady-state syscalls once cdng_boot_synced & g_cdng_prev_boot_checked settle). */
__attribute__((visibility("default")))
uint32_t cdng_raw_prev_restore_pending_get(void) {
    return __atomic_load_n(&g_cdng_prev_restore_pending, __ATOMIC_ACQUIRE);
}

__attribute__((visibility("default")))
uint32_t cdng_raw_prev_boot_checked_get(void) {
    return __atomic_load_n(&g_cdng_prev_boot_checked, __ATOMIC_ACQUIRE);
}

__attribute__((visibility("default")))
void cdng_raw_boot_probe_invalidate(void) {
    __atomic_store_n(&g_cdng_boot_disk_probe, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&g_cdng_boot_probe_saw_synced, 0u, __ATOMIC_RELEASE);
}

__attribute__((visibility("default")))
int cdng_raw_shadow_or_restore_active(void) {
    if (ap_cdng_menu_get_mode() != 0u ||
        __atomic_load_n(&cdng_carrier_sync_pending, __ATOMIC_ACQUIRE) != 0u ||
        __atomic_load_n(&g_cdng_prev_restore_pending, __ATOMIC_ACQUIRE) != 0u) {
        return 1;
    }
    uint32_t synced = (uint32_t)__atomic_load_n(&cdng_boot_synced, __ATOMIC_ACQUIRE);
    if (__atomic_load_n(&g_cdng_sq_restore_pending, __ATOMIC_ACQUIRE) != 0u &&
        synced == 0u &&
        __atomic_load_n(&g_cdng_sq_boot_raw_on, __ATOMIC_ACQUIRE) != 0u) {
        return 1;
    }
    uint32_t prev_chk = __atomic_load_n(&g_cdng_prev_boot_checked, __ATOMIC_ACQUIRE);
    if (synced != 0u && prev_chk != 0u) {
        __atomic_store_n(&g_cdng_boot_probe_saw_synced, 1u, __ATOMIC_RELEASE);
        return 0;
    }
    if (__atomic_exchange_n(&g_cdng_boot_probe_saw_synced, 0u, __ATOMIC_ACQ_REL) != 0u) {
        __atomic_store_n(&g_cdng_boot_disk_probe, 0u, __ATOMIC_RELEASE);
    }
    uint32_t m = __atomic_load_n(&g_cdng_boot_disk_probe, __ATOMIC_ACQUIRE);
    if (m == 0u) {
        cdng_prev_file_t tmp;
        uint32_t calc = 1u; /* bit 0: probed */
        if (cdng_cfg_disk_raw_enabled())
            calc |= 2u;     /* bit 1: /setting/cdng_cfg.bin has RAW=ON */
        if (cdng_prev_read_file(&tmp))
            calc |= 4u;     /* bit 2: /setting/cdng_prev.bin valid on disk */
        if (cdng_prev_read_file_ex(cdng_sq_file_path, CDNG_SQ_MAGIC, 1, &tmp))
            calc |= 8u;     /* bit 3: /setting/cdng_sq_prev.bin valid on disk */
        __atomic_store_n(&g_cdng_boot_disk_probe, calc, __ATOMIC_RELEASE);
        m = calc;
    }
    if (synced == 0u && (m & (2u | 8u)) != 0u) {
        return 1;
    }
    if (prev_chk == 0u && (m & 4u) != 0u) {
        return 1;
    }
    return 0;
}

__attribute__((visibility("default")))
void cdng_raw_on_nonlive_user_format_commit(void) {
    if (!cdng_sq_is_slot0() ||
        __atomic_load_n(&g_cdng_user_mid34_commit_depth, __ATOMIC_ACQUIRE) == 0u ||
        ap_cdng_menu_get_mode() != 0u) {
        return;
    }
    if (__atomic_load_n(&g_cdng_prev_restore_pending, __ATOMIC_ACQUIRE) != 0u) {
        cdng_prev_finish_cleanup(__atomic_load_n(&g_cdng_prev_gen, __ATOMIC_ACQUIRE));
        return;
    }
    if (__atomic_load_n(&g_cdng_prev_boot_checked, __ATOMIC_ACQUIRE) == 0u) {
        uint32_t m = __atomic_load_n(&g_cdng_boot_disk_probe, __ATOMIC_ACQUIRE);
        if (m == 0u) {
            (void)cdng_raw_shadow_or_restore_active();
            m = __atomic_load_n(&g_cdng_boot_disk_probe, __ATOMIC_ACQUIRE);
        }
        if ((m & 4u) != 0u &&
            (__atomic_load_n(&cdng_boot_synced, __ATOMIC_ACQUIRE) != 0u || (m & 2u) == 0u)) {
            __atomic_store_n(&g_cdng_prev_boot_checked, 1u, __ATOMIC_RELEASE);
            cdng_prev_finish_cleanup(__atomic_load_n(&g_cdng_prev_gen, __ATOMIC_ACQUIRE));
        }
    }
}

/* Exact user MID 34 commit attribution on og_native_menu_commit @ 0x093a4744 (+0 B PH[26]).
 * Forwards all x0..x7 inputs and full 64-bit x0 return register transparently (stock_commit @ 0x01cd2f18
 * is void in C++ and leaves &sp[0x28] in x0, which ALREADY ran sq_slots_restore_stock_hook synchronously!).
 * Every rejected path in og_native_menu_commit returns og_switch_result >= 2 (OG_SWITCH_BUSY=2..INVALID=12),
 * so checking (req1 != req0 || (uint32_t)rc <= 1u) catches both OG_SWITCH_PENDING (1, including
 * init_engine_for_movie request_id 0->1 == req0 collisions) and OG_SWITCH_OK (0, same_config).
 * When exiting RAW shadow/pending state on a live same_config commit (req1 == req0 && rc == 0),
 * sq_slots_restore_same_config_hook immediately overwrites departing RAW shadow PRMs (e.g. 24p on 5644)
 * before the next idle tick can save, and commits same-carrier Normal Movie LV FPS changes to CP/MPR! */
__attribute__((visibility("default")))
uint64_t cdng_og_native_menu_commit_entry_hook(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3,
                                               uint64_t a4, uint64_t a5, uint64_t a6, uint64_t a7) {
    int track_user = (__atomic_load_n(&g_cdng_internal_commit_depth, __ATOMIC_ACQUIRE) == 0u &&
                      ap_cdng_menu_get_mode() == 0u) ? 1 : 0;
    uint64_t req0 = 0u;
    int had_raw_shadow = 0;
    uint32_t pre_fmt = 0xFFFFFFFFu;
    uint32_t pre_s4k_fps = 0xFFFFFFFFu;
    uint32_t pre_shd_fps = 0xFFFFFFFFu;
    if (track_user) {
        req0 = __atomic_load_n(&ad_req_id, __ATOMIC_ACQUIRE);
        had_raw_shadow = cdng_raw_shadow_or_restore_active();
        if (had_raw_shadow) {
            const volatile uint32_t *fmt_p = native_format_get();
            const volatile uint32_t *f4_p  = native_frame_get();
            const volatile uint32_t *fh_p  = native_shd_frame_get();
            if (fmt_p) pre_fmt     = *fmt_p;
            if (f4_p)  pre_s4k_fps = *f4_p;
            if (fh_p)  pre_shd_fps = *fh_p;
        }
        (void)__atomic_add_fetch(&g_cdng_user_mid34_commit_depth, 1u, __ATOMIC_ACQ_REL);
    }
    uint64_t rc = cdng_og_native_menu_commit_orig_cont(a0, a1, a2, a3, a4, a5, a6, a7);
    if (track_user) {
        uint64_t req1 = __atomic_load_n(&ad_req_id, __ATOMIC_ACQUIRE);
        if (req1 != req0 || (uint32_t)rc <= 1u) {
            cdng_raw_on_nonlive_user_format_commit();
        }
        if (had_raw_shadow != 0 && cdng_raw_shadow_or_restore_active() == 0) {
            uint32_t al32 = (uint32_t)a0;
            if (og_live_movie_active() != 0 && req1 == req0 && (uint32_t)rc == 0u) {
                sq_slots_restore_same_config_hook(al32);
            }
            if (og_live_movie_active() != 0 && !og_sq_mode_active() &&
                req1 == req0 && !og_movie_adapter_busy()) {
                if ((al32 == CDNG_PREV_ALIAS_S4K || al32 == CDNG_PREV_ALIAS_FF_S4K ||
                     (al32 >= CDNG_PREV_ALIAS_OG_4K && al32 <= CDNG_PREV_ALIAS_OG_35S)) &&
                    pre_fmt == 7u) {
                    const volatile uint32_t *f4_p = native_frame_get();
                    if (f4_p && *f4_p <= 4u && *f4_p != pre_s4k_fps) {
                        stock_shd_frame_commit(CDNG_PREV_ALIAS_S4K_60P + *f4_p);
                    }
                } else if ((al32 == CDNG_PREV_ALIAS_SHD ||
                            al32 == CDNG_PREV_ALIAS_OG_35SH ||
                            al32 == CDNG_PREV_ALIAS_OG_35HH) &&
                           pre_fmt == 8u) {
                    const volatile uint32_t *fh_p = native_shd_frame_get();
                    if (fh_p && *fh_p <= 6u && *fh_p != pre_shd_fps) {
                        stock_shd_frame_commit(CDNG_PREV_ALIAS_SHD_60P + *fh_p);
                    }
                }
            }
        }
        (void)__atomic_sub_fetch(&g_cdng_user_mid34_commit_depth, 1u, __ATOMIC_ACQ_REL);
    }
    return rc;
}

/* ============================================================================
 * 7. Lock Greyed-Out MID 34 (文件格式) UI Display Text to Pre-RAW Format
 *    - Hooked via MenuDB::get_menu_value_text (0x01c07fd0) chain:
 *        usb -> ltc -> cdng -> stock 0x01c07fd0
 *    - Strictly lock-free on UI thread; never active in S&Q, Still, Photo Direct REC,
 *      when RAW=OFF, or before g_cdng_prev_snap_valid is release-stored.
 *    - scr7001_1003 vt+0x10 hook triggers one-shot in-place PRM 0x1b83 repaint on
 *      g_cdng_mid34_ui_rev changes (cold-boot load, toggle, restore convergence).
 * ============================================================================ */
__attribute__((visibility("default")))
uint32_t cdng_get_menu_value_text_hook(void *menu_db, uint32_t pub_id, void *out_var_container) {
    if (pub_id == CDNG_MENU_PUB_FILE_FORMAT &&
        cdng_raw_mid34_locked() != 0 &&
        cdng_sq_is_slot0() != 0 &&
        __atomic_load_n(&g_cdng_prev_snap_valid, __ATOMIC_ACQUIRE) != 0u) {
        uint16_t saved_al = __atomic_load_n(&g_cdng_prev_snap.fmt_alias, __ATOMIC_RELAXED);
        const volatile uint32_t *ntsc_p = native_ntsc_get();
        int is_ntsc = (ntsc_p && *ntsc_p == 1u) ? 0 : 1; /* 0=NTSC, 1=PAL */
        uint16_t eff_al = cdng_prev_effective_alias(saved_al, is_ntsc);
        uint32_t sid = cdng_prev_alias_to_title_sid(eff_al);
        if (sid != 0u) {
            if (out_var_container) {
                *(uint32_t *)((uint8_t *)out_var_container + 0x2e4u) = 0u;
            }
            return sid;
        }
    }
    return prev_cdng_get_menu_value_text(menu_db, pub_id, out_var_container);
}

static void cdng_scr1003_force_repaint_inplace(void) {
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
        ltc_stock_prm_notify(CDNG_PRM_ID_SCR1003_REFRESH);
    }
    ltc_stock_prm_unlock(&guard);
}

__attribute__((visibility("default")))
int cdng_scr1003_vt10_hook(void *ctrl, void *ev_ctx, uint32_t ev_id) {
    int ret = prev_cdng_scr1003_vt10(ctrl, ev_ctx, ev_id);
    if (ctrl && ev_id == CDNG_EV_UI_TICK &&
        *(const uint32_t *)((const uint8_t *)ctrl + 0x178u) == CDNG_SCR_1003_ID) {
        uint32_t rev = __atomic_load_n(&g_cdng_mid34_ui_rev, __ATOMIC_ACQUIRE);
        if (rev != g_cdng_mid34_ui_seen_rev) {
            g_cdng_mid34_ui_seen_rev = rev;
            lwb_native_menu_state_refresh_item(ctrl, CDNG_MENU_PUB_FILE_FORMAT);
            cdng_scr1003_force_repaint_inplace();
        }
    }
    return ret;
}

#if defined(__clang__) && defined(__aarch64__)
#pragma clang attribute pop
#endif
