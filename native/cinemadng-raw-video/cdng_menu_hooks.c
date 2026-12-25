/* Feature C (v6.54): Native 4-Row Independent Movie-Mode CinemaDNG RAW MenuDB,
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
 *       [13] MID  32 (0x020) @ 0x59145b8: RAW视频分辨率  (v6.58 6 opts: `2.3K 16:9` / `3.5K OG 3:2` / `S35 4.6K 16:9` / `5.8K 1.2x` / `7K FF 16:9` / `7K 3:2 OG`, 0x7a..0x7d, 5652, 5653)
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
#include <stddef.h>
#include <stdint.h>

/* UXC String IDs (exclusively allocated in 0x0204e8d0..0x0204e8fd; 0x0204e8f1/f2 unused in v6.64) */
#define CDNG_SID_CAUTION_RAW_LOCK          0x0204e8d6u /* RAW视频开启时不可更改。 */
#define CDNG_SID_CAUTION_SQ_LOCK           0x0204e8d7u /* 请在常规动态影像模式下设置RAW视频。 */
#define CDNG_SID_CAUTION_ENABLE_RAW_FIRST  0x0204e8d8u /* 请先开启RAW视频。 */
#define CDNG_SID_EMPTY                     0x0200a003u

#define CDNG_INHIBIT_CAUTION_ID            0x0395u
#define CDNG_PRM_MOVIE_FILE_FORMAT         0x052cu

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

/* Row 2: MID 32 (0x020 @ 0x59145b8) — RAW视频分辨率 (v6.58 6-opt: 2.3K/3.5K OG/S35 4.6K/5.8K/7K FF/7K OG;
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
        /* v6.70: 3.5K OG Uncompressed (DNG) removes NTSC 60p -> clamp to 30p (PAL 50p & RDC6 SRAW 60p kept) */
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

/* Row 4: MID 72 (0x048 @ 0x5911228) — RAW压缩比 (v6.64 2-mode: `无压缩 (DNG)` 0x127 / `RDC6压缩 (SRAW)` 0x129; opt[1] 0x128 removed) */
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
 * 100% stock passthrough on all unrelated items! */
__attribute__((visibility("default")))
uint32_t cdng_is_item_disabled_direct_hook(void *menu_db, uint32_t pub_id) {
    if (pub_id == 154u) {
        return (uint32_t)ap_cdng_menu_is_disabled();
    }
    if (pub_id == 32u || pub_id == 30u || pub_id == 72u) {
        return (uint32_t)ap_cdng_sub_menu_is_disabled();
    }
    if (cdng_mid_is_conflicting(pub_id) && ap_cdng_interlock_active()) {
        return 1u;
    }
    return stock_is_item_disabled_direct(menu_db, pub_id);
}

/* Individual leaf & submenu RELA disabled hooks (covers cache rebuild & direct leaf+0xa8 calls) */
__attribute__((visibility("default")))
int cdng_leaf_0022_disabled(void) {
    if (ap_cdng_interlock_active()) return 1;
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
static int trigger_cdng_inhibit_caution(uint32_t kind) {
    void *mgr = native_caution_mgr_ptr;
    if (!mgr) return 0;
    uint16_t cid = (uint16_t)CDNG_INHIBIT_CAUTION_ID;
    if (*(const uint16_t *)((const uint8_t *)mgr + 0x18u) == cid) {
        stock_inhibit_caution_clear(mgr, (uint32_t)cid);
    }
    __atomic_store_n(&g_cdng_caution_kind, kind, __ATOMIC_RELEASE);
    native_inhibit_caution_set(mgr, &cid);
    return 1;
}

/* Leaf disabled caution check (chained into 0x01c0ec78 alongside USB SSD & CustCL).
 * Note: MID 34 is copied into RAM leaf_image by native_menu.c, so we match BOTH
 * static 0x594df48 AND leaf+0x64 == 0x052c (PRM_movie_file_format)! */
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
    if (!ap_cdng_interlock_active()) {
        __atomic_store_n(&g_cdng_caution_kind, 0u, __ATOMIC_RELEASE);
        return 0;
    }
    uint32_t prm_id = *(const uint32_t *)((const uint8_t *)leaf + 0x64u);
    if (leaf == (const void *)&stock_leaf_0022_addr ||
        prm_id == CDNG_PRM_MOVIE_FILE_FORMAT ||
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
/* Chained at 0x271a6a8 / 0x271a734 / 0x271a81c / 0x271a914 (port_rec_start_entry) */
__attribute__((visibility("default")))
void cdng_rec_start_entry_hook(void *ctx) {
    if (ap_cdng_on_rec_trigger())
        return; /* RAW视频 == 开 in Normal Movie Mode: handled CinemaDNG Start/Stop, bypassed stock MP4! */
    main_rec_start_entry(ctx);
}

/* Chained at 0x272eb4c (port_rec_start_entry_alt) */
__attribute__((visibility("default")))
void cdng_rec_start_entry_alt_hook(void) {
    if (ap_cdng_on_rec_trigger())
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
