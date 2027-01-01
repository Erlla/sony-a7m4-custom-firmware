/*
 * cine_ei_ap.c — Stage 1C PH[28] Cine EI / Cine EI Quick AP Runtime + Double Exposure Still Fn Hooks
 *
 * Implements:
 *   1. Dual Base ISO (800 / 3200) Cine EI / Cine EI Quick runtime in PH[28] (+0 B PH[26] growth!):
 *      - Strict live-movie gate: g_still_movie_switch && g_direct_rec && g_shoot_mode == 3u
 *        (never activates in Photo, Direct REC from Photo, or Album Playback!).
 *      - Exact shared ABI with CP vfx_mlut.c: 'LUT1' op = 5u (A7M4_MLUT_OP_SET_EI_GAIN = 5u),
 *        payload { active (0/1), ei (160..51200), base_iso (800 or 3200) }.
 *      - lock_base_iso_high(): locks PRMID 8074 (0x806CF10/18/28) to 20 (ISO 3200) under Sony's
 *        model_lock (0x2EE71E8/0x2EE6EC4), clamps g_base_iso <= 1 (prevents __noreturn 0x364BADC),
 *        clamps SwitchEI / EI_Auto / EI_Low / EI_High, and syncs PRMID 8085..8087 latitude offsets.
 *      - Replaces PH[26] patch_iso_slog3 BL sites so ALL 0x4029 / Bulk 0x4063 / MR / SetLutParam
 *        paths lock physical sensor gain to Base ISO 800 (wire 20) or 3200 (wire 26) in Cine EI /
 *        Cine EI Quick while keeping Flexible ISO & PPLUT1..4 at S-Log3 floor (pp_min=20, pp_max=41).
 *      - Chains cleanly over mainline ap_iso_hook (0x35F66FC), log_profile_bulk4063_hook (0x35EEE70),
 *        ap_bulk4063_post_lut (0x359EFB4), ap_lut_set_param (0x35E7A68), ap_lut_sync_after_mr_load,
 *        plus hooks ISO4029Post (0x35A0974) & SetExposureIndex (0x35E7C68), preserving g_saved restore!
 *      - 6 tiny HAITA availability stubs (lt_4/lt_3/lt_15/lt_26/lt_14/lt_13) for PRMIDs
 *        1438, 1636..1640, and 8085..8087.
 *   2. Double Exposure Still Fn Menu runtime hooks (full-text sublist + Off/On tile icon):
 *      - me_dbl_fn_belt_gate_hook @ 0x021ae194: excludes fid 0x01e7 from icon-only 0xc3 belt -> opens
 *        aux_scr 0xd4 (scr7036_0009) with crisp full-text rows.
 *      - me_dbl_fn_tile_icon_hook @ 0x021af3ec: returns 0x02002f3c (Off) when me_dbl_menu_01f3_get()==0,
 *        else 0x02002f7b (On) for the Fn Grid tile, leaving scr7036_0009 text rows untouched.
 *
 * Strict constraints:
 *   - Compiled with COMPILE_FLAGS_NOINL_OUT: 0 LSE, 0 RCPC, 0 FP/SIMD, 0 non-FP x29/w29, 0 .data, 0 relocs.
 */
#if defined(__clang__) && defined(__aarch64__)
#pragma clang attribute push (__attribute__((target("no-neon,no-fp-armv8,no-sha2,no-aes"))), apply_to = function)
#endif

#include <stddef.h>
#include <stdint.h>

typedef uint32_t u32;
typedef uint64_t u64;

/* Exact shared ABI with CP vfx_mlut.c (op=4 stays CUSTOM_LOG_MODE; op=5 is SET_EI_GAIN). */
#define CINE_EI_MLUT_OP_SET_EI_GAIN 5u

#pragma GCC visibility push(hidden)
/* Stock A7M4 6.02 functions */
extern u32  ap_next_seq_token(void);                        /* 0x035e7de4 */
extern void ap_iso4029_exec(const void *a1, u32 *a2);       /* 0x035f6678 */
extern void cine_ei_model_lock(void *guard);                /* 0x02ee71e8 */
extern void cine_ei_model_unlock(void *guard);              /* 0x02ee6ec4 */

/* Stock A7M4 6.02 live AP model globals */
extern volatile u32 cine_ei_shoot_mode;                     /* 0x07fdb4b8 */
extern volatile u32 cine_ei_direct_rec;                     /* 0x07fe28d8: 0=DirectRec ON, 1=OFF */
extern volatile u32 cine_ei_still_movie_switch;             /* 0x08002328: 0=Still, 1=Movie/S&Q */
extern volatile u32 cine_ei_log_shooting;                   /* 0x07fec770: 0=Off, 1=Flex, 2=Quick, 3=CineEI */
extern volatile u32 cine_ei_picture_prof;                   /* 0x07feeac8: 0=Off, 1..11=PP, 12..15=PPLUT */
extern volatile u32 cine_ei_base_iso[4];                    /* 0x07fee3c0: PRMID 1636 (0=Low 800, 1=High 3200) */
extern volatile u32 cine_ei_base_iso_switch_ei[4];          /* 0x07fee3e8: PRMID 1637 (8..13) */
extern volatile u32 cine_ei_ei_auto[4];                     /* 0x07fee420: PRMID 1638 (1..19) */
extern volatile u32 cine_ei_ei_low[4];                      /* 0x07fee458: PRMID 1639 (1..13) */
extern volatile u32 cine_ei_ei_high[4];                     /* 0x07fee490: PRMID 1640 (7..19) */
extern volatile u32 cine_ei_base_iso_high[8];               /* 0x0806cf10: PRMID 8074 ([0]/[2]/[6]=20 -> 3200) */
extern volatile u32 cine_ei_ev_auto[4];                     /* 0x0806d168: PRMID 8085 */
extern volatile u32 cine_ei_ev_low[4];                      /* 0x0806d198: PRMID 8086 */
extern volatile u32 cine_ei_ev_high[4];                     /* 0x0806d1c8: PRMID 8087 */

/* Mainline PH[26] / PH[27] bindings (dynamically resolved from MAIN_CASE module.elf) */
extern volatile u32     main_lut_isp_state[4];              /* g_lut_isp_state in PH[27] */
extern const volatile uint8_t main_lut_g_saved[66];         /* g_saved in PH[27]: [2]=iso_valid, [6]=iso_pp_id */
extern void main_send_lut_words(u32 op, const u32 *src, u32 count, u32 *a2);
extern void main_send_iso_uipc(u32 tok, u32 on);
extern void main_ap_iso_hook(u32 cmd_id, uint8_t *payload, u64 sz);
extern void main_ap_bulk4063_post_lut(const u32 *input, u32 *status);
extern void main_ap_lut_set_param(const u32 *a1, u32 *a2);
extern void orig_ap_lut_sync_after_mr_load(void);

/* Stage 1C PH[28] peer chain targets */
extern void log_profile_bulk4063_hook(u32 cmd_id, uint8_t *buf, u64 sz);
extern u32  me_dbl_menu_01f3_get(void);
#pragma GCC visibility pop

/* Zero-initialized .bss state in PH[29] */
static volatile u32 g_cine_ei_prev_base;
static volatile u32 g_cine_ei_last_sent_active;
static volatile u32 g_cine_ei_last_sent_ei;
static volatile u32 g_cine_ei_last_sent_base;
static volatile u32 g_cine_ei_sync_count;

/* Model EI index (0..25) -> numeric EI (verified against 0x2E8E9D4 convert_model_exposure_index). */
static const uint16_t k_ei_index_to_val[26] = {
    160u,   200u,   250u,   320u,   400u,   500u,   640u,   800u,
    1000u,  1250u,  1600u,  2000u,  2500u,  3200u,  4000u,  5000u,
    6400u,  8000u,  10000u, 12800u, 16000u, 20000u, 25600u, 32000u,
    40000u, 51200u,
};

/* Strict live-movie gate (preserves mainline g_shoot_mode == 3u invariant!). */
static u32 cine_ei_is_movie_live(void) {
    return (cine_ei_still_movie_switch != 0u &&
            cine_ei_direct_rec != 0u &&
            cine_ei_shoot_mode == 3u) ? 1u : 0u;
}

static u32 cine_ei_is_log_isp_active(void) {
    if (!cine_ei_is_movie_live())
        return 0u;
    u32 pp = cine_ei_picture_prof;
    return (cine_ei_log_shooting != 0u || (pp - 12u) < 4u) ? 1u : 0u;
}

/* Live Cine EI / Cine EI Quick resolver from AP model globals.
 * Returns 1 iff strict live Movie/S&Q (g_shoot_mode == 3u) AND g_log_shooting in {2=Quick, 3=Cine EI}. */
__attribute__((visibility("default")))
u32 cine_ei_resolve_state(u32 *out_ei, u32 *out_base_iso) {
    u32 log = cine_ei_log_shooting;
    if (!cine_ei_is_movie_live() || (log != 2u && log != 3u))
        return 0u;
    u32 idx, base_iso;
    if (log == 2u) {
        idx = cine_ei_ei_auto[0];
        u32 sw = cine_ei_base_iso_switch_ei[0];
        if (sw < 8u || sw > 13u)
            sw = 13u; /* default switch threshold: 3200 EI */
        base_iso = (idx >= sw) ? 3200u : 800u;
    } else {
        u32 high = (cine_ei_base_iso[0] == 1u) ? 1u : 0u;
        idx = high ? cine_ei_ei_high[0] : cine_ei_ei_low[0];
        base_iso = high ? 3200u : 800u;
    }
    if (idx >= 26u)
        idx = (base_iso == 3200u) ? 13u : 7u;
    if (out_ei)
        *out_ei = (u32)k_ei_index_to_val[idx];
    if (out_base_iso)
        *out_base_iso = base_iso;
    return 1u;
}

/* Lock High Base ISO model value + shadow copies (PRMID 8074: 0x806CF10/18/28) to 20 (ISO 3200)
 * under Sony's reentrant model_lock (0x2EE71E8/0x2EE6EC4), clamp g_base_iso <= 1 (prevents
 * __noreturn sub_364BADC abort), clamp SwitchEI / EI_Auto / EI_Low / EI_High, and sync
 * PRMID 8085/8086/8087 latitude offsets. */
__attribute__((visibility("default")))
void cine_ei_lock_base_iso_high(void) {
    u64 guard[4];
    guard[0] = 0ULL;
    guard[1] = 0ULL;
    guard[2] = 0ULL;
    guard[3] = 0ULL;
    cine_ei_model_lock(guard);

    cine_ei_base_iso_high[0] = 20u;
    cine_ei_base_iso_high[2] = 20u;
    cine_ei_base_iso_high[6] = 20u;

    if (cine_ei_base_iso[0] > 1u) {
        cine_ei_base_iso[0] = 0u;
        cine_ei_base_iso[2] = 0u;
    }
    u32 sw = cine_ei_base_iso_switch_ei[0];
    if (sw - 8u > 5u) {
        sw = 13u;
        cine_ei_base_iso_switch_ei[0] = 13u;
        cine_ei_base_iso_switch_ei[2] = 13u;
    }
    u32 ea = cine_ei_ei_auto[0];
    if (ea - 1u >= 19u) {
        ea = 7u;
        cine_ei_ei_auto[0] = 7u;
        cine_ei_ei_auto[2] = 7u;
    }
    u32 el = cine_ei_ei_low[0];
    if (el - 1u >= 13u) {
        el = 7u;
        cine_ei_ei_low[0] = 7u;
        cine_ei_ei_low[2] = 7u;
    }
    u32 eh = cine_ei_ei_high[0];
    if (eh - 7u >= 13u) {
        eh = 13u;
        cine_ei_ei_high[0] = 13u;
        cine_ei_ei_high[2] = 13u;
    }
    u32 eva = (ea < sw) ? (ea - 1u) : (ea - 7u);
    cine_ei_ev_auto[0] = eva;
    cine_ei_ev_auto[2] = eva;
    cine_ei_ev_low[0]  = el - 1u;
    cine_ei_ev_low[2]  = el - 1u;
    cine_ei_ev_high[0] = eh - 7u;
    cine_ei_ev_high[2] = eh - 7u;

    cine_ei_model_unlock(guard);
}

/* Replaces ALL PH[26] calls to patch_iso_slog3(uint8_t *p) (ap_iso_hook, ap_bulk4063_hook,
 * fill_iso_payload -> send_iso_uipc -> send_log_isp_uipc):
 *   - Cine EI / Cine EI Quick: locks physical sensor ISO to Base 800 (20) or Base 3200 (26).
 *   - Flexible ISO / PPLUT1..4: preserves S-Log3 Base ISO floor (pp_min=20, pp_max=41). */
__attribute__((visibility("default")))
void cine_ei_patch_iso_slog3(uint8_t *p) {
    if (!p)
        return;
    u32 base_iso = 800u;
    if (cine_ei_resolve_state(0, &base_iso)) {
        uint8_t bw = (base_iso == 3200u) ? 26u : 20u;
        p[0] = bw;
        p[1] = bw;
        p[2] = bw;
        p[3] = bw;
        p[4] = 41u;
        return;
    }
    if (p[1] && p[1] < 20u)
        p[1] = 20u;
    if (p[2] && p[2] < 20u)
        p[2] = 20u;
    p[3] = 20u;
    p[4] = 41u;
}

/* Sync CP EIGAIN via 'LUT1' op = 5u (A7M4_MLUT_OP_SET_EI_GAIN = 5u) and optional physical 0x4029 ISO. */
__attribute__((visibility("default")))
void cine_ei_sync_uipc(u32 sync_iso, u32 *a2) {
    cine_ei_lock_base_iso_high();

    u32 ei = 800u, base_iso = 800u;
    u32 active = cine_ei_resolve_state(&ei, &base_iso);
    u32 prev = __atomic_load_n(&g_cine_ei_prev_base, __ATOMIC_ACQUIRE);
    if (active) {
        __atomic_store_n(&g_cine_ei_prev_base, base_iso, __ATOMIC_RELEASE);
        main_lut_isp_state[1] = base_iso;
        if (sync_iso && prev != base_iso)
            main_send_iso_uipc(ap_next_seq_token(), 1u);
        u32 msg[3] = { 1u, ei, base_iso };
        __atomic_store_n(&g_cine_ei_last_sent_active, 1u, __ATOMIC_RELEASE);
        __atomic_store_n(&g_cine_ei_last_sent_ei, ei, __ATOMIC_RELEASE);
        __atomic_store_n(&g_cine_ei_last_sent_base, base_iso, __ATOMIC_RELEASE);
        __atomic_fetch_add(&g_cine_ei_sync_count, 1u, __ATOMIC_ACQ_REL);
        main_send_lut_words(CINE_EI_MLUT_OP_SET_EI_GAIN, msg, 3u, a2);
    } else if (prev != 0u || a2 != 0) {
        __atomic_store_n(&g_cine_ei_prev_base, 0u, __ATOMIC_RELEASE);
        main_lut_isp_state[1] = 0u;
        if (sync_iso && prev != 0u)
            main_send_iso_uipc(ap_next_seq_token(), cine_ei_is_log_isp_active());
        u32 msg[3] = { 0u, 800u, 800u };
        __atomic_store_n(&g_cine_ei_last_sent_active, 0u, __ATOMIC_RELEASE);
        __atomic_store_n(&g_cine_ei_last_sent_ei, 800u, __ATOMIC_RELEASE);
        __atomic_store_n(&g_cine_ei_last_sent_base, 800u, __ATOMIC_RELEASE);
        __atomic_fetch_add(&g_cine_ei_sync_count, 1u, __ATOMIC_ACQ_REL);
        main_send_lut_words(CINE_EI_MLUT_OP_SET_EI_GAIN, msg, 3u, a2);
    }
}

/* Hook at 0x35F66FC (replaces BL ap_iso_hook): clamps BaseISO/EI before mainline captures g_saved
 * and invokes cine_ei_patch_iso_slog3 + ap_uipc_trace. */
__attribute__((visibility("default")))
void cine_ei_iso_hook(u32 cmd_id, uint8_t *payload, u64 sz) {
    if (cine_ei_is_log_isp_active())
        cine_ei_lock_base_iso_high();
    main_ap_iso_hook(cmd_id, payload, sz);
}

/* Hook at 0x35A0974 (replaces BL ap_iso4029_exec): pushes 'LUT1' op=5 strictly AFTER synchronous
 * 0x4029 WaitReply completes so crossing Base 800<->3200 never flashes monitor ahead of sensor ISO. */
__attribute__((visibility("default")))
void cine_ei_iso_post_hook(const void *a1, u32 *a2) {
    ap_iso4029_exec(a1, a2);
    if (cine_ei_is_log_isp_active() || __atomic_load_n(&g_cine_ei_prev_base, __ATOMIC_ACQUIRE) != 0u)
        cine_ei_sync_uipc(0u, 0);
}

/* Hook at 0x35E7C68 (replaces ap_Stub_SetExposureIndex): drives Base ISO (800/3200) + CP EIGAIN. */
__attribute__((visibility("default")))
void cine_ei_set(const u32 *a1, u32 *a2) {
    (void)a1;
    cine_ei_sync_uipc(1u, a2);
}

/* Hook at 0x35EEE70 (chains before log_profile_bulk4063_hook -> main_bulk4063_hook):
 * locks BaseISO/EI before bulk 0x4063 patches buf+0x198 via hooked cine_ei_patch_iso_slog3. */
__attribute__((visibility("default")))
void cine_ei_bulk4063_hook(u32 cmd_id, uint8_t *buf, u64 sz) {
    cine_ei_lock_base_iso_high();
    log_profile_bulk4063_hook(cmd_id, buf, sz);
}

/* Hook at 0x359EFB4 (chains over main_ap_bulk4063_post_lut): replays 'LUT1' op=5 after boot /
 * Photo<->Movie / Playback<->Rec bulk sync. */
__attribute__((visibility("default")))
void cine_ei_bulk4063_post_hook(const u32 *input, u32 *status) {
    main_ap_bulk4063_post_lut(input, status);
    if (input)
        cine_ei_sync_uipc(0u, 0);
}

/* Hook at 0x35E7A68 (chains over main_ap_lut_set_param): syncs 'LUT1' op=5 after SetLutParam.
 * When exiting Cine EI to Log OFF with pre-existing PP1..11, unlocks CP physical ISO from wire 20/26
 * ONLY if mainline g_saved did not already hold matching PP iso_pp_min/iso_pp_max (preserves g_saved!). */
__attribute__((visibility("default")))
void cine_ei_lut_set_param_hook(const u32 *a1, u32 *a2) {
    u32 had_saved_iso = 0u;
    if (a1 && a1[3] >= 1u && a1[3] <= 11u) {
        if (main_lut_g_saved[2] != 0u && main_lut_g_saved[6] == (uint8_t)a1[3])
            had_saved_iso = 1u;
    }
    main_ap_lut_set_param(a1, a2);
    u32 unlock_iso = (!cine_ei_is_log_isp_active() && a1 && a1[3] != 0u && !had_saved_iso) ? 1u : 0u;
    cine_ei_sync_uipc(unlock_iso, 0);
}

/* Hook replacing PH[26] B ap_lut_sync_after_mr_load: ensures MR1..3 <-> M recall locks BaseISO/EI
 * and resyncs 'LUT1' op=5 (including Cine EI -> Log OFF / Flexible ISO reset). */
__attribute__((visibility("default")))
void cine_ei_sync_after_mr_load_hook(void) {
    cine_ei_lock_base_iso_high();
    orig_ap_lut_sync_after_mr_load();
    cine_ei_sync_uipc(0u, 0);
}

/* Diagnostic getters for offline Unicorn verification */
__attribute__((visibility("default")))
u32 cine_ei_diag_get_prev_base(void) {
    return __atomic_load_n(&g_cine_ei_prev_base, __ATOMIC_ACQUIRE);
}

__attribute__((visibility("default")))
u32 cine_ei_diag_get_last_ei(void) {
    return __atomic_load_n(&g_cine_ei_last_sent_ei, __ATOMIC_ACQUIRE);
}

__attribute__((visibility("default")))
u32 cine_ei_diag_get_last_active(void) {
    return __atomic_load_n(&g_cine_ei_last_sent_active, __ATOMIC_ACQUIRE);
}

__attribute__((visibility("default")))
u32 cine_ei_diag_get_sync_count(void) {
    return __atomic_load_n(&g_cine_ei_sync_count, __ATOMIC_ACQUIRE);
}

/* =========================================================================
 * Tiny Pure-AArch64 HAITA Availability Stubs (6 x 12 B = 72 B)
 * + Double Exposure Still Fn Menu Runtime Hooks (0x021ae194 & 0x021af3ec)
 * Zero LSE, zero RCPC, zero FP/SIMD, strict standard x29 FP chain.
 * ========================================================================= */
__asm__(
    ".section .text.cine_ei_avail_stubs,\"ax\",%progbits\n"
    ".balign 4\n"

    ".global cine_ei_avail_lt_4\n"
    ".type cine_ei_avail_lt_4, %function\n"
    "cine_ei_avail_lt_4:\n"
    "  cmp  w0, #4\n"
    "  cset w0, lo\n"
    "  ret\n"
    ".size cine_ei_avail_lt_4, .-cine_ei_avail_lt_4\n"

    ".global cine_ei_avail_lt_3\n"
    ".type cine_ei_avail_lt_3, %function\n"
    "cine_ei_avail_lt_3:\n"
    "  cmp  w0, #3\n"
    "  cset w0, lo\n"
    "  ret\n"
    ".size cine_ei_avail_lt_3, .-cine_ei_avail_lt_3\n"

    ".global cine_ei_avail_lt_15\n"
    ".type cine_ei_avail_lt_15, %function\n"
    "cine_ei_avail_lt_15:\n"
    "  cmp  w0, #15\n"
    "  cset w0, lo\n"
    "  ret\n"
    ".size cine_ei_avail_lt_15, .-cine_ei_avail_lt_15\n"

    ".global cine_ei_avail_lt_26\n"
    ".type cine_ei_avail_lt_26, %function\n"
    "cine_ei_avail_lt_26:\n"
    "  cmp  w0, #26\n"
    "  cset w0, lo\n"
    "  ret\n"
    ".size cine_ei_avail_lt_26, .-cine_ei_avail_lt_26\n"

    ".global cine_ei_avail_lt_14\n"
    ".type cine_ei_avail_lt_14, %function\n"
    "cine_ei_avail_lt_14:\n"
    "  cmp  w0, #14\n"
    "  cset w0, lo\n"
    "  ret\n"
    ".size cine_ei_avail_lt_14, .-cine_ei_avail_lt_14\n"

    ".global cine_ei_avail_lt_13\n"
    ".type cine_ei_avail_lt_13, %function\n"
    "cine_ei_avail_lt_13:\n"
    "  cmp  w0, #13\n"
    "  cset w0, lo\n"
    "  ret\n"
    ".size cine_ei_avail_lt_13, .-cine_ei_avail_lt_13\n"

    /* Double Exposure Still Fn Menu:
     * 1) me_dbl_fn_belt_gate_hook @ 0x021ae194 (replaces `sub w19, w19, #0x5cb` [732e1751]):
     *    At 0x021ae194, w20 == 0 (verified from 0x021ae14c..0x021ae178); returning via 0x021ae13c
     *    excludes fid 0x01e7 (MID 0x1f3) from the icon-only 0xc3 belt so Fn opens aux_scr 0xd4
     *    (scr7036_0009) with crisp full-text rows. */
    ".section .text.me_dbl_fn_belt_gate_hook,\"ax\",%progbits\n"
    ".balign 4\n"
    ".global me_dbl_fn_belt_gate_hook\n"
    ".type me_dbl_fn_belt_gate_hook, %function\n"
    "me_dbl_fn_belt_gate_hook:\n"
    "  cmp  w19, #0x1e7\n"
    "  b.ne 1f\n"
    "  b    me_dbl_fn_belt_ret_false\n"
    "1:\n"
    "  sub  w19, w19, #0x5cb\n"
    "  b    me_dbl_fn_belt_gate_cont\n"
    ".size me_dbl_fn_belt_gate_hook, .-me_dbl_fn_belt_gate_hook\n"

    /* 2) me_dbl_fn_tile_icon_hook @ 0x021af3ec (replaces `cmp w1, #0x575` [3fd41571]):
     *    Fn Grid tile icon resolver uint32_t fn_get_tile_icon(void *self, uint32_t fid).
     *    For fid 0x01e7 (Double Exposure), returns 0x02002f3c (Off icon) when mode == 0,
     *    else 0x02002f7b (On overlapping-frames icon). Does NOT affect scr7036_0009 text rows. */
    ".section .text.me_dbl_fn_tile_icon_hook,\"ax\",%progbits\n"
    ".balign 4\n"
    ".global me_dbl_fn_tile_icon_hook\n"
    ".type me_dbl_fn_tile_icon_hook, %function\n"
    "me_dbl_fn_tile_icon_hook:\n"
    "  cmp  w1, #0x1e7\n"
    "  b.eq 1f\n"
    "  cmp  w1, #0x575\n"
    "  b    me_dbl_fn_tile_icon_cont\n"
    "1:\n"
    "  stp  x29, x30, [sp, #-16]!\n"
    "  mov  x29, sp\n"
    "  bl   me_dbl_menu_01f3_get\n"
    "  movz w1, #0x2f3c\n"
    "  movk w1, #0x0200, lsl #16\n"
    "  movz w2, #0x2f7b\n"
    "  movk w2, #0x0200, lsl #16\n"
    "  cmp  w0, #0\n"
    "  csel w0, w1, w2, eq\n"
    "  ldp  x29, x30, [sp], #16\n"
    "  ret\n"
    ".size me_dbl_fn_tile_icon_hook, .-me_dbl_fn_tile_icon_hook\n"
);

#if defined(__clang__) && defined(__aarch64__)
#pragma clang attribute pop
#endif
