/*
 * Native Electronic Shutter Fast Tv (1/10000 - 1/25600) CP Engine
 * for Sony ILCE-7M4 (6.02, cpapp-b.bin, ARMv7-A Thumb-2, placed in .cp_ext_stream).
 *
 * 100% Stateless (0 B RW RAM, 0 .data, 0 .bss, 0 libgcc helpers):
 *   - [0x0148a4ce + 0x04] STAYS 0 IN RAM ALWAYS (NEVER triggers TD stacked-sensor mode!).
 *   - Dynamic max-Tv policy via 10 CP hooks (8 reusing hsb_opt_dispatch_bridge + 2 leaf bridges
 *     in .og_cp_gates3):
 *       * Mechanical / EFCS (!es_is_elec_shutter()) or Movie / S&Q (([ae_ctx+0x314]-1u) < 3u):
 *           strictly locked at stock 1/8000 (0x1D00).
 *       * Electronic / Silent + Uncompressed RAW (pure, RAW+J/H, or dual-slot mixed Uncomp):
 *           conservatively capped at 1/10000 (0x1D55), ALWAYS 14-bit (never 12-bit!).
 *       * Electronic / Silent + JPEG / HEIF / cRAW / Lossless RAW (S/M/L):
 *           unlocked up to 1/25600 (0x1EAA).
 *   - 12-bit Auto-Promotion (> 1/12800 = 0x1DAA -> 0xA100 FF / 0xA130 APS-C) lives in src/hsb_cp.c
 *     at existing hooks 0x0041DF5A/9A (inAsync [ctx+0x149A]) and 0x00445F18/0x00449776 (inSync 0x010FC0E4).
 */
#include <stdint.h>

#define ES_CP_READY_A_VA        0x00117F10u
#define ES_CP_READY_B_VA        0x01565EF0u

/* LiroSeq (0x010FE5D0) verified A7M4 6.02 offsets */
#define ES_LIROSEQ_VA           0x010FE5D0u
#define ES_LIROSEQ_OFF_SCENE06  0x0006u     /* u16 live scene/mode enum copied to [ae_ctx+0x00] @ 0x002e0df2 */
#define ES_LIROSEQ_OFF_MODE1A8  0x01A8u     /* u32 live Movie/S&Q mode enum copied to [ae_ctx+0x310] @ 0x007ae10e */
#define ES_SILENT_SHUTTER_VA    0x010FE8FCu /* LiroSeq + 0x32C (PID 0x40b1: 0=Mech/EFCS, 1=Elec/Silent) */
#define ES_SHUTTER_TYPE_VA      0x010FE900u /* LiroSeq + 0x330 (PID 0x40ce: 2=Elec if ever sent) */

#define ES_MOVIE_RESOLVE_FN     0x002E8F4Du /* Sony pure Thumb-2 helper u32(const u32 *p_1a8, const u16 *p_06) */
#define ES_EV_STEP_MODE_VA      0x014B70A5u /* u8 exposure step mode: 2 = 1/2-stop, 0/3 = 1/3-stop (0x002e6822) */

#define ES_SYNC_OFF_FILE_FMT    0x00B8u     /* u32 stl_file_fmt (bit1 = RAW) */
#define ES_SYNC_OFF_RAW_SUB     0x00BCu     /* u32 collapsed fallback */
#define ES_SYNC_OFF_SLOT1_FMT   0x00C8u     /* u32 Slot1 stream fmt (2=RAW) */
#define ES_SYNC_OFF_SLOT1_RAW   0x00D3u     /* u8  Slot1 uncollapsed raw_sub (0=cRAW, 1=Uncomp, 2=LLC, 3=none) */
#define ES_SYNC_OFF_SLOT2_FMT   0x00D8u     /* u32 Slot2 stream fmt (2=RAW) */
#define ES_SYNC_OFF_SLOT2_RAW   0x00E3u     /* u8  Slot2 uncollapsed raw_sub */

#define ES_CTX_OFF_RAW_SUB      0x0038u
#define ES_CTX_OFF_FILE_FMT     0x003Cu
#define ES_CTX_OFF_SLOT1_FMT    0x53E8u
#define ES_CTX_OFF_SLOT1_RAW    0x53EDu
#define ES_CTX_OFF_SLOT2_FMT    0x53F0u
#define ES_CTX_OFF_SLOT2_RAW    0x53F5u

#define ES_AE_OFF_MOVIE_MODE    0x0314u     /* 0x007abda4: (mode - 1u) < 3u == Movie / S&Q */
#define ES_AE_OFF_GATE_D6A      0x0D6Au     /* u8 gate flag written by Hook 1 (0x0077e75c) */

#define ES_MAX_TV_MECH_STOCK    0x1D00u     /* 1/8000 s (stock mechanical ceiling / 1/2-stop Uncomp RAW grid) */
#define ES_MAX_TV_UNCOMP_RAW    0x1D55u     /* 1/10000 s (14-bit safe cap for Uncompressed RAW in 1/3-stop) */
#define ES_LV_AE_STOCK_CEIL     0x1E80u     /* 1/24000 s (stock Still LV AE ceiling when d6a == 0) */
#define ES_MAX_TV_FAST_ELEC     0x1EAAu     /* 1/25600 s (JPEG / HEIF / cRAW / Lossless RAW) */
#define ES_LV_AE_TD_CEIL        0x1F00u     /* 1/32000 s (stock TD Still LV AE ceiling when d6a != 0) */

static inline uint32_t es_cp_boot_ready(void) {
    return (*(const volatile uint32_t *)(uintptr_t)ES_CP_READY_A_VA == 1u &&
            *(const volatile uint32_t *)(uintptr_t)ES_CP_READY_B_VA == 1u) ? 1u : 0u;
}

static inline uint32_t es_mode314_is_movie(uint32_t m) {
    return ((m - 1u) < 3u) ? 1u : 0u;
}

/*
 * Live Movie/S&Q detector using BOTH:
 *   1. Live LiroSeq sources ([0x010FE5D0+0x1A8] & [0x010FE5D0+0x06]) evaluated via Sony's
 *      pure 0x002e8f4c helper (identical to 0x007ae0d8 -> 0x002e8ea4, BEFORE 0x002e2408 runs!),
 *   2. [ae_ctx+0x314] (and [ae_ctx+0x00] if non-zero) whenever ae_ctx_ptr != NULL.
 * Guarantees Still(Silent ON) -> Movie/S&Q NEVER leaks 0x1EAA on tick 1!
 */
static uint32_t es_is_movie_or_sq_live(const void *ae_ctx_ptr) {
    typedef uint32_t (*movie_resolve_fn)(const void *, const void *);
    const void *p_1a8 = (const void *)(uintptr_t)(ES_LIROSEQ_VA + ES_LIROSEQ_OFF_MODE1A8);
    const void *p_06  = (const void *)(uintptr_t)(ES_LIROSEQ_VA + ES_LIROSEQ_OFF_SCENE06);
    uint32_t m_live = ((movie_resolve_fn)(uintptr_t)ES_MOVIE_RESOLVE_FN)(p_1a8, p_06);
    if (es_mode314_is_movie(m_live)) {
        return 1u;
    }
    if (ae_ctx_ptr != 0) {
        const uint8_t *ae = (const uint8_t *)ae_ctx_ptr;
        uint32_t mode314 = *(const volatile uint32_t *)(ae + ES_AE_OFF_MOVIE_MODE);
        if (es_mode314_is_movie(mode314)) {
            return 1u;
        }
        uint16_t scene_ae = *(const volatile uint16_t *)ae;
        if (scene_ae != 0u) {
            uint32_t m_ae = ((movie_resolve_fn)(uintptr_t)ES_MOVIE_RESOLVE_FN)(p_1a8, ae);
            if (es_mode314_is_movie(m_ae)) {
                return 1u;
            }
        }
    }
    return 0u;
}

static inline uint32_t es_raw_sub_prio(uint32_t v) {
    if (v == 1u) return 3u; /* Uncompressed RAW (highest priority) */
    if (v == 2u) return 2u; /* Lossless Compressed RAW */
    if (v == 0u) return 1u; /* Compressed RAW */
    return 0u;
}

/*
 * Authoritative Non-TD Electronic Shutter predicate (shared with bulb_timer_cp.c).
 * TRUE iff Shutter Type == Electronic OR Silent Mode == ON (LiroSeq+0x32C == 1 || +0x330 == 2).
 * Strictly FALSE for Mechanical / EFCS!
 */
uint32_t es_is_elec_shutter(void) {
    uint32_t silent = *(const volatile uint32_t *)(uintptr_t)ES_SILENT_SHUTTER_VA;
    uint32_t stype  = *(const volatile uint32_t *)(uintptr_t)ES_SHUTTER_TYPE_VA;
    return (silent == 1u || stype == 2u) ? 1u : 0u;
}

/*
 * Uncompressed RAW detector matching Sony 0x003041ea..0x00304238 & hsb_resolve_raw_sub priority:
 * Uncomp(1)[3] > LLC(2)[2] > cRAW(0)[1] > none(3)[0].
 * Covers pure Uncomp RAW, Uncomp RAW+JPEG, Uncomp RAW+HEIF, and Dual-Slot mixed Uncomp+LLC/cRAW.
 */
uint32_t es_is_uncompressed_raw(const void *base_ptr, uint32_t is_sync) {
    if (base_ptr == 0) {
        return 0u;
    }
    const uint8_t *b = (const uint8_t *)base_ptr;
    uint32_t fmt, s1_fmt, s1_raw, s2_fmt, s2_raw, fallback;
    if (is_sync != 0u) {
        fmt      = *(const volatile uint32_t *)(b + ES_SYNC_OFF_FILE_FMT);
        s1_fmt   = *(const volatile uint32_t *)(b + ES_SYNC_OFF_SLOT1_FMT);
        s1_raw   = (uint32_t)(*(const volatile uint8_t *)(b + ES_SYNC_OFF_SLOT1_RAW));
        s2_fmt   = *(const volatile uint32_t *)(b + ES_SYNC_OFF_SLOT2_FMT);
        s2_raw   = (uint32_t)(*(const volatile uint8_t *)(b + ES_SYNC_OFF_SLOT2_RAW));
        fallback = *(const volatile uint32_t *)(b + ES_SYNC_OFF_RAW_SUB);
    } else {
        fmt      = (uint32_t)(*(const volatile uint8_t *)(b + ES_CTX_OFF_FILE_FMT));
        s1_fmt   = *(const volatile uint32_t *)(b + ES_CTX_OFF_SLOT1_FMT);
        s1_raw   = (uint32_t)(*(const volatile uint8_t *)(b + ES_CTX_OFF_SLOT1_RAW));
        s2_fmt   = *(const volatile uint32_t *)(b + ES_CTX_OFF_SLOT2_FMT);
        s2_raw   = (uint32_t)(*(const volatile uint8_t *)(b + ES_CTX_OFF_SLOT2_RAW));
        fallback = *(const volatile uint32_t *)(b + ES_CTX_OFF_RAW_SUB);
    }
    if ((fmt & 2u) == 0u) {
        return 0u; /* Pure JPEG / Pure HEIF */
    }
    uint32_t resolved;
    if (s1_fmt == 0u && s2_fmt == 0u) {
        resolved = fallback;
    } else {
        uint32_t r1 = (s1_fmt == 2u) ? s1_raw : 3u;
        uint32_t r2 = (s2_fmt == 2u) ? s2_raw : 3u;
        resolved = (es_raw_sub_prio(r1) > es_raw_sub_prio(r2)) ? r1 : r2;
    }
    return (resolved == 1u) ? 1u : 0u;
}

/*
 * Dynamic max-Tv ceiling:
 *   - 0      : boot not ready, Mechanical / EFCS, OR Movie / S&Q (100% stock 1/8000 = 0x1D00!)
 *   - 0x1D00 : Electronic + Uncompressed RAW in 1/2-stop step mode ([0x014b70a5] == 2, on-grid 1/8000!)
 *   - 0x1D55 : Electronic + Uncompressed RAW in 1/3-stop step mode (1/10000, 14-bit only)
 *   - 0x1EAA : Electronic + JPEG / HEIF / cRAW / Lossless RAW (1/25600; snaps to 1/24000 in 1/2-stop)
 */
uint32_t es_dynamic_max_tv(void) {
    if (!es_cp_boot_ready() || !es_is_elec_shutter() || es_is_movie_or_sq_live(0)) {
        return 0u;
    }
    if (es_is_uncompressed_raw((const void *)(uintptr_t)ES_LIROSEQ_VA, 1u)) {
        uint32_t step_mode = (uint32_t)(*(const volatile uint8_t *)(uintptr_t)ES_EV_STEP_MODE_VA);
        return (step_mode == 2u) ? ES_MAX_TV_MECH_STOCK : ES_MAX_TV_UNCOMP_RAW;
    }
    return ES_MAX_TV_FAST_ELEC;
}

static inline uint32_t es_ae_d6a_active(const void *ae_ctx_ptr) {
    if (ae_ctx_ptr == 0 || es_is_movie_or_sq_live(ae_ctx_ptr)) {
        return 0u;
    }
    const uint8_t *ae = (const uint8_t *)ae_ctx_ptr;
    return (*(const volatile uint8_t *)(ae + ES_AE_OFF_GATE_D6A) != 0u) ? 1u : 0u;
}

/* Hook 1 (0x0077e75c): returns 1 to proceed into stock 0x0077e777 exclusions + 0x0077deb0 + 0x0077e0d0
 * iff Electronic Still (NOT Mech, NOT Movie/S&Q live OR cached); returns 0 to deny immediately! */
uint32_t es_gate_d6a_eval(const void *ae_ctx_ptr) {
    if (!es_cp_boot_ready() || ae_ctx_ptr == 0 || !es_is_elec_shutter()) {
        return 0u;
    }
    if (es_is_movie_or_sq_live(ae_ctx_ptr)) {
        return 0u; /* Movie / S&Q strictly locked at stock 1/8000 on tick 1 and all ticks! */
    }
    return 1u;
}

/* Hook 2 (0x002cc00a): cap Still LV AE [sp, #0x9c] / [sl, #0x364] / [sl, #0x28] ceiling r8 to
 * es_dynamic_max_tv() across ALL Still modes (NEVER leaking stock TD 0x1F00 = 1/32000!), and
 * fall back cleanly to stock 0x1E80 when lim==0 (Mech / Movie / transition race). */
uint32_t es_ae_9c_eval(const void *ae_ctx_ptr, uint32_t cur_r8) {
    uint32_t lim = es_ae_d6a_active(ae_ctx_ptr) ? es_dynamic_max_tv() : 0u;
    if (lim != 0u) {
        return lim;
    }
    return (cur_r8 == ES_LV_AE_TD_CEIL) ? ES_LV_AE_STOCK_CEIL : cur_r8;
}

/* Hook 3 (0x002cc424): override [sp, #0x94] ceiling1 r4 when [fp+0xd6a]!=0 */
uint32_t es_ae_ceiling1_eval(const void *ae_ctx_ptr, uint32_t cur_r4) {
    if (!es_ae_d6a_active(ae_ctx_ptr)) {
        return cur_r4;
    }
    uint32_t lim = es_dynamic_max_tv();
    return (lim != 0u) ? lim : cur_r4;
}

/* Hook 4 (0x002cc72e): set r6 = min(es_dynamic_max_tv(), sp94_r0) when [fp+0xd6a]!=0 */
uint32_t es_ae_ceiling2_eval(const void *ae_ctx_ptr, uint32_t cur_r6, uint32_t sp94_r0) {
    if (!es_ae_d6a_active(ae_ctx_ptr)) {
        return cur_r6;
    }
    uint32_t lim = es_dynamic_max_tv();
    if (lim == 0u) {
        return cur_r6;
    }
    return (lim < sp94_r0) ? lim : sp94_r0;
}

/* Hook 5 (0x002e6a50): instant re-clamp & zero-fill for manual dial max_tv.
 * Never returns 0x0000 on stale [ae_ctx+0xd6a]==1 transition race (falls back to 0x1D00)! */
uint32_t es_manual_max_tv_eval(const void *ae_ctx_ptr, uint32_t cur_r5) {
    uint32_t lim = es_ae_d6a_active(ae_ctx_ptr) ? es_dynamic_max_tv() : 0u;
    if (lim == 0u) {
        if (cur_r5 == 0u && ae_ctx_ptr != 0 &&
            *(const volatile uint8_t *)((const uint8_t *)ae_ctx_ptr + ES_AE_OFF_GATE_D6A) != 0u) {
            return ES_MAX_TV_MECH_STOCK;
        }
        return cur_r5;
    }
    if (cur_r5 == 0u || cur_r5 > lim) {
        return lim;
    }
    return cur_r5;
}

/* Hook 6 (0x002c9138): supply es_dynamic_max_tv() to r8[] clamp loop when [ae_ctx+0xd6a]!=0 */
uint32_t es_2c9138_eval(const void *ae_ctx_ptr, uint32_t cur_r0) {
    if (!es_ae_d6a_active(ae_ctx_ptr)) {
        return cur_r0;
    }
    uint32_t lim = es_dynamic_max_tv();
    return (lim != 0u) ? lim : cur_r0;
}

/* Hooks 7 & 8 (0x002c9236, 0x002c9888): return 1 to skip mech/BK4 re-clamp when [ae_ctx+0xd6a]!=0 */
uint32_t es_should_skip_ae_clamp(const void *ae_ctx_ptr) {
    if (!es_ae_d6a_active(ae_ctx_ptr)) {
        return 0u;
    }
    return (es_dynamic_max_tv() != 0u) ? 1u : 0u;
}

/* Hooks 9 & 10 (0x0077de54, 0x0077de7e): leaf max-Tv getters (return 0 -> stock path).
 * Preserves exact stock r0 ([ae_ctx+0x4b0]) handling when r3_ovr != 0 (flash sync):
 *   - (orig_r0 | 1u) == 1u -> return 0 so trampoline tail-calls stock 0x00976486 / 0x0097655a!
 *   - otherwise -> return min(r3_ovr, lim) if Elec active & r3_ovr > lim, else 0 (-> returns r3_ovr).
 * When r3_ovr == 0 && sp0_ovr == 0 && lim == 0, trampoline ALWAYS tail-calls stock 0x00976486/0x0097655a
 * (NEVER reads [0x0148a4ce + 4] == 0)! */
uint32_t es_maxtv_leaf_eval(uint32_t orig_r0, uint32_t allow_elec, uint32_t r3_ovr, uint32_t sp0_ovr) {
    if (r3_ovr != 0u) {
        if ((orig_r0 | 1u) == 1u) {
            return 0u; /* Exact stock: tail-call 0x00976486 / 0x0097655a */
        }
        if (allow_elec != 0u) {
            uint32_t lim = es_dynamic_max_tv();
            if (lim != 0u && r3_ovr > lim) {
                return lim;
            }
        }
        return 0u; /* Exact stock: returns r3_ovr */
    }
    if (allow_elec == 0u) {
        return 0u; /* Mech-only caller -> exact stock path */
    }
    uint32_t lim = es_dynamic_max_tv();
    if (lim == 0u) {
        return 0u; /* Trampoline tail-calls stock mech 0x00976486 / 0x0097655a (never 0x0000!) */
    }
    return (sp0_ovr != 0u && sp0_ovr < lim) ? sp0_ovr : lim;
}
