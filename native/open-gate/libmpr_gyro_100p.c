/*
 * ILCE-7M4 3.2K 100p (0x5220 / tag 0xAC / og_mpr_state.mode == 9) libmpr.so
 * LMB Gyro/RTMD full-chain unlock & 50 Hz -> 100 fps half-slot splitter.
 *
 * Ported from xcsilent/a7iv-video-extensions (Apache-2.0) onto unified mainline
 * libmpr.so PHDR[15] (0x642000+), reading og_mpr_state (0x650200) via LDAR.
 * Compiled with -mcpu=cortex_a53 -mno-outline-atomics (0 LSE, 0 RCPC, zero relocs).
 *
 * Hooks (4 clean stock sites):
 *   1. mpr_hook_lmb_fps_gate   @ 0x109CD0 (xavcsMovieMeta_IsLmbSupportedFrameRate):
 *      Allow LMB ch0 when fps == 100 AND (a1->lmb_state (+0x6C) != 0 OR og_mpr_state.mode == 9).
 *   2. mpr_hook_lmb_sync_vfc   @ 0x1093E0 (xavcsMovieMeta_SyncLmbRingToBatchVfc):
 *      When fr_enum == 8 (100p), clear bit 0 of batch start/end VFC to match 50 Hz LMB slots.
 *   3. mpr_hook_fetch_lmb_100p @ 0x109404 (xavcsMovieMeta_FetchLmbImuSlots):
 *      Split each 50 Hz 20 ms LMB slot into paired even/odd 10 ms half-slots in meta_obj+0xF0
 *      with clamped +half_ms VSYNC synthesis & vsub compensation (W25 == 1, zero NaN).
 *   4. mpr_hook_lmb_pop_100p   @ 0x10A924 (xavcsMovieMeta::WriteMetaInfo):
 *      Skip sub_FD968 pop on even 100p frames so paired odd frame consumes the same 50 Hz slot.
 */
#include <stdint.h>

extern uint64_t mpr_lmb_peek_head(uint64_t ch_ctx, uint32_t vfc);
extern uint64_t mpr_lmb_peek_next(uint64_t ch_ctx, uint32_t vfc);
extern uint64_t mpr_lmb_pop_head(uint64_t ch_ctx);

enum {
    LMB_SLOT_BYTES   = 2084U,
    LMB_IMU_OFF      = 100U,
    LMB_BURST_BYTES  = 180U,
    LMB_OIS_OFF      = 1540U,
    LMB_OIS_STRIDE   = 8U,
    LMB_IBIS_OFF     = 1604U,
    LMB_IBIS_STRIDE  = 12U,
    META_SYNTH_OFF   = 0xF0U,
    META_VFC_VALID   = 0xB2U,
    META_VFC_OFF     = 0x1ECU,
};

static inline uint16_t rd16(const uint8_t *p) {
    return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

static inline void wr16(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)(v & 0xFFU);
    p[1] = (uint8_t)(v >> 8);
}

static inline uint32_t rd32(const uint8_t *p) {
    return (uint32_t)p[0]
         | ((uint32_t)p[1] << 8)
         | ((uint32_t)p[2] << 16)
         | ((uint32_t)p[3] << 24);
}

static inline float rd_f32(const uint8_t *p) {
    union { uint32_t u; float f; } x;
    x.u = rd32(p);
    return x.f;
}

static inline void wr_f32(uint8_t *p, float f) {
    union { uint32_t u; float f; } x;
    x.f = f;
    p[0] = (uint8_t)(x.u & 0xFFU);
    p[1] = (uint8_t)((x.u >> 8) & 0xFFU);
    p[2] = (uint8_t)((x.u >> 16) & 0xFFU);
    p[3] = (uint8_t)((x.u >> 24) & 0xFFU);
}

static void copy_bytes(uint8_t *dst, const uint8_t *src, uint32_t n) {
    for (uint32_t i = 0U; i < n; ++i) dst[i] = src[i];
}

static inline uint32_t burst_sample_count(const uint8_t *b) {
    uint32_t c = (uint32_t)(rd16(b + 1U) >> 12);
    return (c >= 12U) ? 4U : c;
}

static inline int16_t clamp_i16(int32_t v) {
    if (v > 32767) return 32767;
    if (v < -32768) return -32768;
    return (int16_t)v;
}

/* Unconditionally clear 0x0C VSYNC markers across synth bursts 0..1, and if has_vsync && n_avail > 0,
 * stamp a valid marker inside [0, n_avail - 1] with exact vsub tick compensation when target_vidx
 * falls outside [0, n_avail - 1]. Keeps sub_19A36C on the W25 == 1 exact path (never NaN / +500 us). */
static void stamp_synth_vsync(uint8_t *synth, uint32_t n_avail, int has_vsync,
                              int32_t target_vidx, uint32_t vsub_ticks, uint32_t step_ticks) {
    int32_t stamp_idx = -1;
    uint16_t out_vsub = 0U;
    if (has_vsync && n_avail > 0U) {
        if (target_vidx < 0) {
            uint32_t shift = (uint32_t)(-target_vidx);
            uint32_t adj = vsub_ticks + shift * step_ticks;
            if (adj > 0xFFFEU) adj = 0xFFFEU;
            stamp_idx = 0;
            out_vsub = (uint16_t)adj;
        } else if (target_vidx >= (int32_t)n_avail) {
            uint32_t shift = (uint32_t)(target_vidx - (int32_t)n_avail + 1);
            uint32_t delta = shift * step_ticks;
            uint32_t adj = (vsub_ticks >= delta) ? (vsub_ticks - delta) : 0U;
            if (adj > 0xFFFEU) adj = 0xFFFEU;
            stamp_idx = (int32_t)n_avail - 1;
            out_vsub = (uint16_t)adj;
        } else {
            stamp_idx = target_vidx;
            out_vsub = (uint16_t)((vsub_ticks > 0xFFFEU) ? 0xFFFEU : vsub_ticks);
        }
    }

    int32_t cur = 0;
    for (uint32_t bi = 0U; bi < 2U; ++bi) {
        uint8_t *b = synth + LMB_IMU_OFF + bi * LMB_BURST_BYTES;
        uint32_t cnt = burst_sample_count(b);
        for (uint32_t si = 0U; si < cnt; ++si) {
            uint8_t *s = b + 3U + si * 16U;
            s[0] &= (uint8_t)~0x0CU;
            if (cur == stamp_idx) {
                s[0] |= 0x0CU;
                wr16(s + 14U, out_vsub);
            }
            ++cur;
        }
    }
}

__attribute__((used, noinline))
uint64_t mpr_fetch_lmb_100p_c(uint8_t *meta_obj, const uint8_t *frame_meta,
                              uint32_t fr_enum, uint64_t *out_pair, uint64_t ch_ctx) {
    (void)fr_enum;
    out_pair[0] = 0ULL;
    out_pair[1] = 0ULL;
    if (!meta_obj || !frame_meta || frame_meta[META_VFC_VALID] == 0U)
        return 0ULL;

    uint32_t raw_vfc = rd32(frame_meta + META_VFC_OFF);
    if (raw_vfc == 0xFFFFFFFFU)
        return 0ULL;

    uint32_t base_vfc = raw_vfc & ~1U;
    uint32_t is_odd   = raw_vfc & 1U;

    const uint8_t *raw_slot = (const uint8_t *)(uintptr_t)mpr_lmb_peek_head(ch_ctx, base_vfc);
    if (!raw_slot) {
        /* If a preceding odd 100p frame was dropped, drop single orphaned head slot to resync. */
        if (mpr_lmb_peek_next(ch_ctx, base_vfc) != 0ULL) {
            (void)mpr_lmb_pop_head(ch_ctx);
            raw_slot = (const uint8_t *)(uintptr_t)mpr_lmb_peek_head(ch_ctx, base_vfc);
        }
        if (!raw_slot)
            return 0ULL;
    }

    uint8_t *synth = meta_obj + META_SYNTH_OFF;
    copy_bytes(synth, raw_slot, LMB_SLOT_BYTES);

    synth[5] = 0U;
    float fms = rd_f32(raw_slot + 8U);
    float half_ms = fms * 0.5f;
    wr_f32(synth + 8U, half_ms);
    int32_t half_us = (half_ms > 0.0f) ? (int32_t)(half_ms * 1000.0f + 0.5f) : 10000;

    uint32_t n01 = 0U;
    uint32_t n23 = 0U;
    int found_v = 0;
    int32_t vidx = 0;
    uint16_t vsub = 0U;
    for (uint32_t bi = 0U; bi < 4U; ++bi) {
        const uint8_t *b = raw_slot + LMB_IMU_OFF + bi * LMB_BURST_BYTES;
        uint32_t cnt = burst_sample_count(b);
        for (uint32_t si = 0U; si < cnt; ++si) {
            const uint8_t *s = b + 3U + si * 16U;
            if (!found_v && (s[0] & 0x0CU) == 0x0CU) {
                found_v = 1;
                vidx = (int32_t)(n01 + n23);
                vsub = rd16(s + 14U);
            }
            if (bi < 2U) ++n01;
            else ++n23;
        }
    }

    uint16_t hz = rd16(raw_slot + 22U);
    if (hz < 100U || hz > 10000U) hz = 2000U;
    uint32_t ts_res = rd32(raw_slot + 28U);
    if (ts_res == 0U || ts_res > 1000U) ts_res = 1U;
    uint32_t dt_us = (1000000U + (uint32_t)hz / 2U) / (uint32_t)hz;
    uint32_t step_ticks = (dt_us + ts_res / 2U) / ts_res;
    if (step_ticks == 0U) step_ticks = 1U;
    uint32_t raw_vsub_ticks = (vsub == 0xFFFFU) ? 0U : (uint32_t)vsub;

    if (!is_odd) {
        synth[LMB_IMU_OFF + 2U * LMB_BURST_BYTES + 0U] = 0U;
        synth[LMB_IMU_OFF + 2U * LMB_BURST_BYTES + 1U] = 0U;
        synth[LMB_IMU_OFF + 2U * LMB_BURST_BYTES + 2U] = 0U;
        synth[LMB_IMU_OFF + 3U * LMB_BURST_BYTES + 0U] = 0U;
        synth[LMB_IMU_OFF + 3U * LMB_BURST_BYTES + 1U] = 0U;
        synth[LMB_IMU_OFF + 3U * LMB_BURST_BYTES + 2U] = 0U;

        if (found_v && vidx >= (int32_t)n01) {
            stamp_synth_vsync(synth, n01, 1, vidx, raw_vsub_ticks, step_ticks);
        }

        synth[LMB_OIS_OFF + 2U * LMB_OIS_STRIDE]   = 1U;
        synth[LMB_OIS_OFF + 3U * LMB_OIS_STRIDE]   = 1U;
        synth[LMB_IBIS_OFF + 2U * LMB_IBIS_STRIDE] = 1U;
        synth[LMB_IBIS_OFF + 3U * LMB_IBIS_STRIDE] = 1U;
    } else {
        copy_bytes(synth + LMB_IMU_OFF,
                   raw_slot + LMB_IMU_OFF + 2U * LMB_BURST_BYTES,
                   2U * LMB_BURST_BYTES);
        synth[LMB_IMU_OFF + 2U * LMB_BURST_BYTES + 0U] = 0U;
        synth[LMB_IMU_OFF + 2U * LMB_BURST_BYTES + 1U] = 0U;
        synth[LMB_IMU_OFF + 2U * LMB_BURST_BYTES + 2U] = 0U;
        synth[LMB_IMU_OFF + 3U * LMB_BURST_BYTES + 0U] = 0U;
        synth[LMB_IMU_OFF + 3U * LMB_BURST_BYTES + 1U] = 0U;
        synth[LMB_IMU_OFF + 3U * LMB_BURST_BYTES + 2U] = 0U;

        int32_t half_smp = (half_ms > 0.0f)
            ? (int32_t)(half_ms * (float)hz * 0.001f + 0.5f)
            : 20;
        int32_t target_vidx = vidx + half_smp - (int32_t)n01;
        stamp_synth_vsync(synth, n23, found_v, target_vidx, raw_vsub_ticks, step_ticks);

        copy_bytes(synth + LMB_OIS_OFF,
                   raw_slot + LMB_OIS_OFF + 2U * LMB_OIS_STRIDE,
                   2U * LMB_OIS_STRIDE);
        for (uint32_t j = 0U; j < 2U; ++j) {
            uint8_t *e = synth + LMB_OIS_OFF + j * LMB_OIS_STRIDE;
            if (e[0] == 0U) {
                int32_t ts = (int32_t)(int16_t)rd16(e + 2U) - half_us;
                wr16(e + 2U, (uint16_t)clamp_i16(ts));
            }
        }
        synth[LMB_OIS_OFF + 2U * LMB_OIS_STRIDE] = 1U;
        synth[LMB_OIS_OFF + 3U * LMB_OIS_STRIDE] = 1U;

        copy_bytes(synth + LMB_IBIS_OFF,
                   raw_slot + LMB_IBIS_OFF + 2U * LMB_IBIS_STRIDE,
                   2U * LMB_IBIS_STRIDE);
        for (uint32_t j = 0U; j < 2U; ++j) {
            uint8_t *e = synth + LMB_IBIS_OFF + j * LMB_IBIS_STRIDE;
            if (e[0] == 0U) {
                int32_t ts = (int32_t)(int16_t)rd16(e + 4U) - half_us;
                wr16(e + 4U, (uint16_t)clamp_i16(ts));
            }
        }
        synth[LMB_IBIS_OFF + 2U * LMB_IBIS_STRIDE] = 1U;
        synth[LMB_IBIS_OFF + 3U * LMB_IBIS_STRIDE] = 1U;
    }

    out_pair[0] = (uint64_t)(uintptr_t)synth;
    out_pair[1] = 0ULL;
    return 0ULL;
}

__asm__(
    ".section .text.gyro_hooks,\"ax\",@progbits\n"
    ".balign 4\n"

    /* Hook 1: xavcsMovieMeta_IsLmbSupportedFrameRate @ 0x109CD0 (old: CMP W0, #0x3C)
     * X19 holds xavcsMovieMeta *a1. Allow 100p if LMB ch0 is already open (*(a1+0x6C) != 0)
     * OR og_mpr_state.mode (0x650200, LDAR) == 9 (OG_32K_100P). */
    ".global mpr_hook_lmb_fps_gate\n"
    ".hidden mpr_hook_lmb_fps_gate\n"
    ".type mpr_hook_lmb_fps_gate, %function\n"
    "mpr_hook_lmb_fps_gate:\n"
    "  cmp w0, #0x3c\n"
    "  b.ls 1f\n"
    "  cmp w0, #0x64\n"
    "  b.ne 2f\n"
    "  ldr w1, [x19, #0x6c]\n"
    "  cbnz w1, 1f\n"
    "  adrp x1, og_mpr_state\n"
    "  add x1, x1, :lo12:og_mpr_state\n"
    "  ldar w1, [x1]\n"
    "  cmp w1, #9\n"
    "  cset w0, eq\n"
    "  b mpr_ret_109cd8\n"
    "1:\n"
    "  mov w0, #1\n"
    "  b mpr_ret_109cd8\n"
    "2:\n"
    "  mov w0, #0\n"
    "  b mpr_ret_109cd8\n"

    /* Hook 2: sub_109304 @ 0x1093E0 (old: ADD X3, X19, #0x70) */
    ".global mpr_hook_lmb_sync_vfc\n"
    ".hidden mpr_hook_lmb_sync_vfc\n"
    ".type mpr_hook_lmb_sync_vfc, %function\n"
    "mpr_hook_lmb_sync_vfc:\n"
    "  cmp w22, #8\n"
    "  b.ne 1f\n"
    "  and w1, w1, #~1\n"
    "  and w2, w2, #~1\n"
    "1:\n"
    "  add x3, x19, #0x70\n"
    "  b mpr_ret_1093e4\n"

    /* Hook 3: xavcsMovieMeta_FetchLmbImuSlots @ 0x109404 (old: CMP W2, #7) */
    ".global mpr_hook_fetch_lmb_100p\n"
    ".hidden mpr_hook_fetch_lmb_100p\n"
    ".type mpr_hook_fetch_lmb_100p, %function\n"
    "mpr_hook_fetch_lmb_100p:\n"
    "  cmp w2, #8\n"
    "  b.eq mpr_fetch_lmb_100p_c\n"
    "  cmp w2, #7\n"
    "  b mpr_ret_109408\n"

    /* Hook 4: xavcsMovieMeta::WriteMetaInfo @ 0x10A924 (old: ADD X0, X26, #0x74) */
    ".global mpr_hook_lmb_pop_100p\n"
    ".hidden mpr_hook_lmb_pop_100p\n"
    ".type mpr_hook_lmb_pop_100p, %function\n"
    "mpr_hook_lmb_pop_100p:\n"
    "  ldr w0, [x26, #0x48]\n"
    "  cmp w0, #8\n"
    "  b.ne 1f\n"
    "  ldr w0, [x19, #0x1ec]\n"
    "  tbnz w0, #0, 1f\n"
    "  b mpr_skip_pop_10a92c\n"
    "1:\n"
    "  add x0, x26, #0x74\n"
    "  b mpr_ret_10a928\n"
);
