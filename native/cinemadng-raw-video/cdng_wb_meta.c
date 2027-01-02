/*
 * CinemaDNG / .SRAW v3 White Balance Kelvin + AB/GM Metadata Resolver (Pure Stage 1C PH[28]).
 *
 * Root cause fixed (#1114 / #1115):
 *   PH[26] cdng_meta_capture_ui() previously read only native_act_wb_k_get() (0x028f31c4 ->
 *   0x07fe9e50, prop 0x4d8 act_white_balance_color_temp), which is updated solely by CP live
 *   AWB/CWB notify callbacks (0x02e94044 via 0x02ecfab4 / 0x02ed1630). When the user selects
 *   C.Temp./Filter (setting_white_balance == 11, e.g. 2500K), Preset WB (1..9), or Custom WB
 *   (13..15), prop 0x4d8 remains stale (e.g. 3200K) while BIONZ XR L1 bakes the true WB gains
 *   into Bayer pixels. In addition, PH[26] hardcoded wb_ab = 0 and wb_gm = 0 in SRAW headers
 *   and FRM3 frames.
 *
 * Disassembly-verified Sony ILCE-7M4 WB model (stock appFw.so, all leaf getters lock-free):
 *   - 0x028f7590 -> 0x07fee998 (prop 0x68a) setting_white_balance (uint32_t, 0..15):
 *       0: auto (AWB)                  8: fluorescent_daylight (+2)
 *       1: daylight                    9: flash
 *       2: shade                      10: underwater_auto
 *       3: cloudy                     11: color_temp_color_filter (C.Temp./Filter)
 *       4: incandescent               12: custom_setup (transient capture state)
 *       5: fluorescent_warm_white(-1) 13: custom_1
 *       6: fluorescent_cool_white(0)  14: custom_2
 *       7: fluorescent_day_white(+1)  15: custom_3
 *   - C.Temp./Filter (wb == 11), verified in 0x025906a0 (JT2 0x04a85ff4) & HUD 0x024383c4:
 *       0x028fc628 -> 0x07ff3be8 (uint32_t): coarse index 0..74 -> 2500 + idx * 100 K (2500..9900K)
 *       0x02935d10 -> 0x081be258 (prop 0x390a, int32_t): fine Kelvin remainder 0..90 (temp % 100)
 *   - Custom WB 1..3 (wb == 13..15), verified in 0x035e38bc / 0x02eb029c / 0x025909a8 / 0x02438684:
 *       0x02916a30 -> 0x0805a2b8 (uint32_t[4], props 0x1b42..0x1b45):
 *         [0]=CWB1 (0x0a), [1]=CWB2 (0x0b), [2]=CWB3 (0x0c), [3]=Active CWB (0x10)
 *   - AWB / Underwater Auto (wb == 0, 10):
 *       0x028f31c4 -> 0x07fe9e50 (prop 0x4d8) act_white_balance_color_temp (2000..15000K)
 *       0x028f31ec -> 0x07fe9e70 (prop 0x4d9) act_auto_white_balance_color_temp (fallback)
 *   - AB / GM micro-adjust (0x025903b8 JT 0x04a85fc8, 0x0259052c JT 0x04a85fd8, 0x022420d4):
 *       0x0290a830 -> 0x080038a8: per-mode AB array, exact stride 0x60 for slot 0..14
 *         slot = (wb <= 11) ? wb : (wb - 1), wb == 12 invalid -> 0.
 *         int32_t in [-7000, +7000], step 500 (0.5 AB step; + = Amber, - = Blue).
 *       0x0290af38 -> 0x08003e48: per-mode GM array, exact stride 0x60 for wb 0..11
 *         int32_t in [-7000, +7000], step 250 (0.25 GM step; + = Green, - = Magenta).
 *       0x02916be8 -> 0x0805a478 (props 0x1b50..0x1b52, stride 0x20): Custom WB 1..3 (wb 13..15)
 *         total GM (delta_gm + cwb_gm_base in [-7000, +7000]; 0x080042c8..4388 stores only
 *         relative delta_gm in [-14000, +14000], verified in 0x0267e670..0x0267e888 & HUD).
 *     .SRAW v3 int8_t encoding (lossless native A7M4 WB-shift grid ticks):
 *       wb_ab (hdr+360, frm+52): signed half-steps  [-14..+14] (ab_milli / 500, + = Amber, - = Blue)
 *       wb_gm (hdr+361, frm+53): signed quarter-steps [-28..+28] (gm_milli / 250, + = Green, - = Magenta)
 *
 * Pure Stage 1C PH[28] transport (+0 B PH[26], lock-free, atomic snapshot consistency):
 *   sizeof(cdng_exif_meta_t) == 0xd0 (208 B), while its last field lens_serial[20] ends at +0xcc.
 *   Bytes +0xcc..+0xcf are unused struct-alignment padding already copied by cdng_meta_ui_shadow,
 *   cdng_meta_seqlock, cdng_sraw_clip_exif, and cdng_inflight_rdc_exif.
 *   1. cdng_wb_resolve_kelvin_hook() replaces BL 0x028f31c4 inside PH[26] cdng_meta_capture_ui()
 *      (running under Sony's existing native_model_enter/leave), resolves wb_kelvin + wb_ab + wb_gm,
 *      and returns &g_cdng_wb_resolved_k so PH[26] writes m.wb_kelvin directly.
 *   2. cdng_wb_stamp_meta_bcopy_hook() replaces the post-leave shadow cdng_bcopy inside
 *      cdng_meta_capture_ui(), stamping m[0xcc] = (uint8_t)ab and m[0xcd] = (uint8_t)gm BEFORE
 *      copying m into cdng_meta_ui_shadow and cdng_meta_seqlock.
 *   3. cdng_wb_sraw_hdr_entry_hook() & cdng_wb_sraw_frm3_entry_hook() wrap PH[26]
 *      cdng_sraw_build_file_header() & cdng_sraw_build_frm3() via +4 entry trampolines and stamp
 *      hdr[360..361] (from cdng_sraw_clip_exif[0xcc..0xcd]) and frm[52..53] (from ex[0xcc..0xcd]).
 */
#include <stddef.h>
#include <stdint.h>

#if defined(__clang__) && defined(__aarch64__)
#pragma clang attribute push(__attribute__((target("no-lse"))), apply_to = function)
#endif

/* Stock appFw.so lock-free leaf property getters (5-insn adrp+add+add+add+ret) */
extern const volatile uint32_t *wb_native_mode_get(void);          /* 0x028f7590 -> 0x07fee998 */
extern const volatile uint32_t *wb_native_act_k_get(void);         /* 0x028f31c4 -> 0x07fe9e50 */
extern const volatile uint32_t *wb_native_act_auto_k_get(void);    /* 0x028f31ec -> 0x07fe9e70 */
extern const volatile uint32_t *wb_native_ctemp_idx_get(void);     /* 0x028fc628 -> 0x07ff3be8 */
extern const volatile int32_t  *wb_native_ctemp_fine_get(void);    /* 0x02935d10 -> 0x081be258 */
extern const volatile uint32_t *wb_native_cwb_temp_arr_get(void);  /* 0x02916a30 -> 0x0805a2b8 */
extern const volatile uint8_t  *wb_native_ab_base_get(void);            /* 0x0290a830 -> 0x080038a8 */
extern const volatile uint8_t  *wb_native_gm_base_get(void);            /* 0x0290af38 -> 0x08003e48 */
extern const volatile uint8_t  *wb_native_cwb_gm_total_base_get(void);  /* 0x02916be8 -> 0x0805a478 */

/* Mainline PH[26]/PH[27] bindings resolved dynamically from MAIN_CASE module.elf */
extern void cdng_wb_orig_bcopy(void *dst, const void *src, size_t n);
extern const volatile uint8_t cdng_sraw_clip_exif_bytes[208] __attribute__((visibility("hidden")));
extern const volatile uint8_t cdng_sraw_clip_exif_valid __attribute__((visibility("hidden")));

/* +4 entry continuation trampolines in cdng_menu_hooks.S */
extern void cdng_wb_sraw_hdr_orig_cont(uint8_t *hdr, uint64_t num_frames, uint64_t index_off,
                                       uint32_t part_start_frame, uint8_t slot);
extern void cdng_wb_sraw_frm3_orig_cont(uint8_t *frm, uint32_t seq, uint32_t payload_len,
                                        const uint8_t *payload_ptr, uint16_t gyro_bytes,
                                        uint8_t gyro_slots, uint64_t ts_us,
                                        const uint8_t *ex_bytes, uint32_t lmb_seq);

#define CDNG_EXIF_META_BYTES   208u   /* sizeof(cdng_exif_meta_t) == 0xd0 */
#define CDNG_EXIF_PAD_WB_AB    0xccu  /* trailing alignment pad byte 0 -> int8_t wb_ab */
#define CDNG_EXIF_PAD_WB_GM    0xcdu  /* trailing alignment pad byte 1 -> int8_t wb_gm */

#define CDNG_WB_K_MIN          2000u
#define CDNG_WB_K_MAX          15000u
#define CDNG_WB_CTEMP_MIN      2500u
#define CDNG_WB_CTEMP_MAX      9900u
#define CDNG_WB_CTEMP_MAX_IDX  74u
#define CDNG_WB_SHIFT_STRIDE   0x60u
#define CDNG_WB_CWB_GM_STRIDE  0x20u
#define CDNG_WB_SHIFT_LIMIT    7000

/* Standard Sony Alpha nominal preset WB Kelvins for setting_white_balance 1..9 */
static const uint16_t k_cdng_wb_preset_k[9] = {
    5500u, /* 1: daylight */
    7500u, /* 2: shade */
    6000u, /* 3: cloudy */
    3000u, /* 4: incandescent */
    3000u, /* 5: fluorescent_warm_white (-1) */
    4000u, /* 6: fluorescent_cool_white (0) */
    5000u, /* 7: fluorescent_day_white (+1) */
    6500u, /* 8: fluorescent_daylight (+2) */
    5500u, /* 9: flash */
};

/* Zero-initialized .bss scratch (UI-thread writer only, inside cdng_meta_capture_ui) */
static uint32_t g_cdng_wb_resolved_k;
static int8_t   g_cdng_wb_resolved_ab;
static int8_t   g_cdng_wb_resolved_gm;

static uint32_t cdng_wb_sanitize_k(uint32_t k) {
    return (k >= CDNG_WB_K_MIN && k <= CDNG_WB_K_MAX) ? k : 0u;
}

static uint32_t cdng_wb_read_act_k(void) {
    const volatile uint32_t *p = wb_native_act_k_get();
    return p ? cdng_wb_sanitize_k(*p) : 0u;
}

static uint32_t cdng_wb_read_act_auto_k(void) {
    const volatile uint32_t *p = wb_native_act_auto_k_get();
    return p ? cdng_wb_sanitize_k(*p) : 0u;
}

static int8_t cdng_wb_encode_shift(int32_t raw, int32_t step, int32_t max_ticks) {
    if (raw < -CDNG_WB_SHIFT_LIMIT || raw > CDNG_WB_SHIFT_LIMIT)
        return 0;
    int32_t half = step / 2;
    int32_t q = (raw >= 0) ? ((raw + half) / step) : ((raw - half) / step);
    if (q < -max_ticks) q = -max_ticks;
    if (q >  max_ticks) q =  max_ticks;
    return (int8_t)q;
}

/* Hook #1: Replaces `BL 0x028f31c4` (native_act_wb_k_get) inside PH[26] cdng_meta_capture_ui().
 * Executes strictly under Sony's native_model_enter/leave lock on the UI thread.
 * Resolves exact WB Kelvin + AB/GM shift for all 16 Sony setting_white_balance modes (0..15)
 * and returns &g_cdng_wb_resolved_k so PH[26] stores m.wb_kelvin directly. */
__attribute__((visibility("default")))
const volatile uint32_t *cdng_wb_resolve_kelvin_hook(void) {
    uint32_t resolved_k = 0u;
    int8_t   resolved_ab = 0;
    int8_t   resolved_gm = 0;

    const volatile uint32_t *mode_p = wb_native_mode_get();
    if (!mode_p) {
        resolved_k = cdng_wb_read_act_k();
    } else {
        uint32_t wb = *mode_p;
        if (wb == 11u) {
            /* C.Temp./Filter: coarse index 0..74 (2500..9900K) + fine remainder 0..90 (prop 0x390a) */
            const volatile uint32_t *idx_p = wb_native_ctemp_idx_get();
            if (idx_p) {
                uint32_t idx = *idx_p;
                if (idx <= CDNG_WB_CTEMP_MAX_IDX) {
                    uint32_t k = CDNG_WB_CTEMP_MIN + idx * 100u;
                    const volatile int32_t *fine_p = wb_native_ctemp_fine_get();
                    if (fine_p) {
                        int32_t fine = *fine_p;
                        if (fine > 0 && fine <= 99)
                            k += (uint32_t)fine;
                    }
                    if (k > CDNG_WB_CTEMP_MAX)
                        k = CDNG_WB_CTEMP_MAX;
                    resolved_k = k;
                }
            }
        } else if (wb >= 1u && wb <= 9u) {
            /* Preset WB modes (Daylight, Shade, Cloudy, Incandescent, Fluor -1/0/+1/+2, Flash) */
            resolved_k = (uint32_t)k_cdng_wb_preset_k[wb - 1u];
        } else if (wb >= 13u && wb <= 15u) {
            /* Custom WB 1/2/3: prefer per-slot stored Kelvin [0..2], fallback active [3], then live 0x4d8 */
            const volatile uint32_t *cwb_p = wb_native_cwb_temp_arr_get();
            if (cwb_p) {
                resolved_k = cdng_wb_sanitize_k(cwb_p[wb - 13u]);
                if (resolved_k == 0u)
                    resolved_k = cdng_wb_sanitize_k(cwb_p[3u]);
            }
            if (resolved_k == 0u)
                resolved_k = cdng_wb_read_act_k();
        } else if (wb == 12u) {
            /* Custom Setup (transient capture state): active CWB [3], fallback live 0x4d8 */
            const volatile uint32_t *cwb_p = wb_native_cwb_temp_arr_get();
            if (cwb_p)
                resolved_k = cdng_wb_sanitize_k(cwb_p[3u]);
            if (resolved_k == 0u)
                resolved_k = cdng_wb_read_act_k();
        } else if (wb == 0u || wb == 10u) {
            /* AWB (0) & Underwater Auto (10): live prop 0x4d8, fallback live auto prop 0x4d9 */
            resolved_k = cdng_wb_read_act_k();
            if (resolved_k == 0u)
                resolved_k = cdng_wb_read_act_auto_k();
        } else {
            /* Out-of-range enum (> 15): safe live fallback */
            resolved_k = cdng_wb_read_act_k();
        }

        /* Per-mode AB / GM micro-adjust (wb==12 Custom Setup invalid -> 0):
         *   - AB: 0x080038a8 + slot*0x60 for all 15 valid modes (slot = wb<=11 ? wb : wb-1).
         *   - GM: 0x08003e48 + wb*0x60 for wb 0..11; props 0x1b50..0x1b52 (0x0805a478 + (wb-13)*0x20)
         *     total GM for Custom WB 1..3 (wb 13..15) so measured CWB tint + user shift are exact. */
        if (wb <= 11u || (wb >= 13u && wb <= 15u)) {
            uint32_t slot = (wb <= 11u) ? wb : (wb - 1u);
            const volatile uint8_t *ab_base = wb_native_ab_base_get();
            if (ab_base) {
                int32_t raw_ab = *(const volatile int32_t *)(ab_base + slot * CDNG_WB_SHIFT_STRIDE);
                resolved_ab = cdng_wb_encode_shift(raw_ab, 500, 14);
            }
            if (wb >= 13u) {
                const volatile uint8_t *cwb_gm_base = wb_native_cwb_gm_total_base_get();
                if (cwb_gm_base) {
                    int32_t total_gm = *(const volatile int32_t *)(cwb_gm_base + (wb - 13u) * CDNG_WB_CWB_GM_STRIDE);
                    resolved_gm = cdng_wb_encode_shift(total_gm, 250, 28);
                }
            } else {
                const volatile uint8_t *gm_base = wb_native_gm_base_get();
                if (gm_base) {
                    int32_t raw_gm = *(const volatile int32_t *)(gm_base + wb * CDNG_WB_SHIFT_STRIDE);
                    resolved_gm = cdng_wb_encode_shift(raw_gm, 250, 28);
                }
            }
        }
    }

    __atomic_store_n(&g_cdng_wb_resolved_k,  resolved_k,  __ATOMIC_RELEASE);
    __atomic_store_n(&g_cdng_wb_resolved_ab, resolved_ab, __ATOMIC_RELEASE);
    __atomic_store_n(&g_cdng_wb_resolved_gm, resolved_gm, __ATOMIC_RELEASE);
    return &g_cdng_wb_resolved_k;
}

/* Hook #2: Replaces the outlined post-leave shadow copy `cdng_bcopy(&cdng_meta_ui_shadow, &m, 0xd0)`
 * inside PH[26] cdng_meta_capture_ui(). Stamps wb_ab/wb_gm into trailing alignment padding bytes
 * m[0xcc..0xcd] before copying to cdng_meta_ui_shadow, so the immediately following seqlock commit
 * publishes (wb_kelvin, wb_mode, wb_ab, wb_gm) as one atomic snapshot. */
__attribute__((visibility("default")))
void cdng_wb_stamp_meta_bcopy_hook(void *dst_shadow, void *src_m) {
    if (src_m) {
        uint8_t *mb = (uint8_t *)src_m;
        mb[CDNG_EXIF_PAD_WB_AB] = (uint8_t)__atomic_load_n(&g_cdng_wb_resolved_ab, __ATOMIC_ACQUIRE);
        mb[CDNG_EXIF_PAD_WB_GM] = (uint8_t)__atomic_load_n(&g_cdng_wb_resolved_gm, __ATOMIC_ACQUIRE);
    }
    if (dst_shadow && src_m)
        cdng_wb_orig_bcopy(dst_shadow, src_m, CDNG_EXIF_META_BYTES);
}

/* Hook #3: Entry wrapper on PH[26] cdng_sraw_build_file_header().
 * Stamps clip-consistent int8_t wb_ab (hdr+360) and wb_gm (hdr+361) from cdng_sraw_clip_exif. */
__attribute__((visibility("default")))
void cdng_wb_sraw_hdr_entry_hook(uint8_t *hdr, uint64_t num_frames, uint64_t index_off,
                                 uint32_t part_start_frame, uint8_t slot) {
    cdng_wb_sraw_hdr_orig_cont(hdr, num_frames, index_off, part_start_frame, slot);
    if (hdr && cdng_sraw_clip_exif_valid != 0u) {
        hdr[360u] = cdng_sraw_clip_exif_bytes[CDNG_EXIF_PAD_WB_AB];
        hdr[361u] = cdng_sraw_clip_exif_bytes[CDNG_EXIF_PAD_WB_GM];
    }
}

/* Hook #4: Entry wrapper on PH[26] cdng_sraw_build_frm3().
 * Stamps frame-consistent int8_t wb_ab (frm+52) and wb_gm (frm+53) from per-frame exif snapshot. */
__attribute__((visibility("default")))
void cdng_wb_sraw_frm3_entry_hook(uint8_t *frm, uint32_t seq, uint32_t payload_len,
                                  const uint8_t *payload_ptr, uint16_t gyro_bytes,
                                  uint8_t gyro_slots, uint64_t ts_us,
                                  const uint8_t *ex_bytes, uint32_t lmb_seq) {
    cdng_wb_sraw_frm3_orig_cont(frm, seq, payload_len, payload_ptr,
                                gyro_bytes, gyro_slots, ts_us, ex_bytes, lmb_seq);
    if (frm && ex_bytes) {
        frm[52u] = ex_bytes[CDNG_EXIF_PAD_WB_AB];
        frm[53u] = ex_bytes[CDNG_EXIF_PAD_WB_GM];
    }
}

#if defined(__clang__) && defined(__aarch64__)
#pragma clang attribute pop
#endif
