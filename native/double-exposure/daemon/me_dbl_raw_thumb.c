/*
 * me_dbl_raw_thumb.c — Fast Stride-Sampled RAW Video Thumbnail Card Renderer
 *
 * Pure C99, zero libm / stdio printf bloat (no snprintf/powf/strerror), Cortex-A53 safe.
 * Matches Sony ILCE-7M4 RDC6 128 B/tile decoding (`sraw_to_cdng.py`) and pre-WB D65
 * ColorMatrix2 (`cdng_format.c`) bit-for-bit.
 */
#if !defined(_WIN32) && !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L
#endif

#include "me_dbl_raw_thumb.h"
#include "../me_dbl_proto.h"
#include "me_dbl_exif.h"
#include "me_dbl_jpeg.h"

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Keep hot Bayer/resampling loops at -O2 while shrinking cold HUD/EXIF formatting helpers */
#if defined(__clang__)
#define RT_COLD_OS __attribute__((noinline, minsize))
#elif defined(__GNUC__)
#define RT_COLD_OS __attribute__((noinline, optimize("Os")))
#else
#define RT_COLD_OS
#endif

/* =========================================================================
 * Portable 64-bit File I/O Helpers
 * ========================================================================= */
static int rt_seek64(FILE *fp, uint64_t off) {
#if defined(_WIN32)
    return _fseeki64(fp, (long long)off, SEEK_SET);
#else
    return fseeko(fp, (off_t)off, SEEK_SET);
#endif
}

static uint64_t rt_file_size64(FILE *fp) {
#if defined(_WIN32)
    if (_fseeki64(fp, 0, SEEK_END) != 0) return 0u;
    long long sz = _ftelli64(fp);
    _fseeki64(fp, 0, SEEK_SET);
    return sz > 0 ? (uint64_t)sz : 0u;
#else
    if (fseeko(fp, 0, SEEK_END) != 0) return 0u;
    off_t sz = ftello(fp);
    fseeko(fp, 0, SEEK_SET);
    return sz > 0 ? (uint64_t)sz : 0u;
#endif
}

static inline uint16_t rt_rd16_le(const uint8_t *p) {
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static inline uint64_t rt_rd64_le(const uint8_t *p) {
    return (uint64_t)p[0]
         | ((uint64_t)p[1] << 8)
         | ((uint64_t)p[2] << 16)
         | ((uint64_t)p[3] << 24)
         | ((uint64_t)p[4] << 32)
         | ((uint64_t)p[5] << 40)
         | ((uint64_t)p[6] << 48)
         | ((uint64_t)p[7] << 56);
}

/* =========================================================================
 * Minimal Pure-C String Builder (zero printf_core linkage)
 * ========================================================================= */
typedef struct rt_str {
    char  *buf;
    size_t len;
    size_t cap;
} rt_str_t;

static RT_COLD_OS void rs_init(rt_str_t *s, char *buf, size_t cap) {
    s->buf = buf;
    s->len = 0u;
    s->cap = cap;
    if (cap > 0u) buf[0] = '\0';
}

static RT_COLD_OS void rs_putc(rt_str_t *s, char c) {
    if (s->len + 1u < s->cap) {
        s->buf[s->len++] = c;
        s->buf[s->len] = '\0';
    }
}

static RT_COLD_OS void rs_puts(rt_str_t *s, const char *str) {
    if (!str) return;
    while (*str) rs_putc(s, *str++);
}

static RT_COLD_OS void rs_put_u32(rt_str_t *s, uint32_t v) {
    char tmp[12];
    size_t n = 0u;
    do {
        tmp[n++] = (char)('0' + (v % 10u));
        v /= 10u;
    } while (v != 0u);
    while (n > 0u) rs_putc(s, tmp[--n]);
}

static RT_COLD_OS void rs_put_u32_pad(rt_str_t *s, uint32_t v, size_t width) {
    char tmp[12];
    size_t n = 0u;
    do {
        tmp[n++] = (char)('0' + (v % 10u));
        v /= 10u;
    } while (v != 0u);
    while (n < width) {
        rs_putc(s, '0');
        width--;
    }
    while (n > 0u) rs_putc(s, tmp[--n]);
}

static RT_COLD_OS void rs_put_hex64_lower(rt_str_t *s, uint64_t v) {
    static const char k_hex[16] = "0123456789abcdef";
    for (int shift = 60; shift >= 0; shift -= 4) {
        rs_putc(s, k_hex[(v >> (unsigned)shift) & 0xFu]);
    }
}

typedef char rt_assert_hdr_clip_uid_off[offsetof(me_dbl_raw_thumb_hdr_t, clip_uid) == 0xb8u ? 1 : -1];
typedef char rt_assert_hdr_raw_dir_off[offsetof(me_dbl_raw_thumb_hdr_t, raw_dir_rel) == 0xc0u ? 1 : -1];
typedef char rt_assert_hdr_dng_sig_off[offsetof(me_dbl_raw_thumb_hdr_t, dng_sig) == 0xe0u ? 1 : -1];
typedef char rt_assert_hdr_reserved_off[offsetof(me_dbl_raw_thumb_hdr_t, reserved) == 0xf8u ? 1 : -1];

static RT_COLD_OS void rt_copy_cstr(char *dst, size_t dst_cap, const char *src, size_t src_max) {
    if (!dst || dst_cap == 0u) return;
    size_t i = 0u;
    if (src) {
        while (i + 1u < dst_cap && i < src_max && src[i] != '\0') {
            dst[i] = src[i];
            i++;
        }
    }
    dst[i] = '\0';
}

/* =========================================================================
 * Sony RDC6 128 B/tile Decoder (bit-exact with sraw_to_cdng.py)
 * ========================================================================= */
static const int32_t k_rdc6_scale14_x2[16] = {
    2, 3, 4, 6, 8, 12, 16, 24, 32, 48, 64, 96, 128, 192, 256, 384
};

static const uint8_t k_rdc6_idx_b[31] = {
     4u,
    15u, 14u, 13u, 12u,
    23u, 22u, 21u, 20u,
    31u, 30u, 29u, 28u,
    39u, 38u, 37u, 36u,
    47u, 46u, 45u, 44u,
    55u, 54u, 53u, 52u,
    63u, 62u, 61u, 60u, 59u, 58u
};

static const uint8_t k_rdc6_idx_a[26] = {
    11u, 10u,  9u,  8u,
    19u, 18u, 17u, 16u,
    27u, 26u, 25u, 24u,
    35u, 34u, 33u, 32u,
    43u, 42u, 41u, 40u,
    51u, 50u, 49u, 48u,
    57u, 56u
};

/* Bit-exact 32,769-point inverse companding function matching build_inv_compand_lut() */
static inline uint16_t rdc6_inv_compand(int32_t x2) {
    if (x2 <= 0) return 0u;
    if (x2 < 8192) {
        int32_t q = x2 >> 3;
        int32_t r = x2 & 7;
        if (r > 4 || (r == 4 && (q & 1))) q++;
        return (uint16_t)q;
    }
    if (x2 < 12288) {
        int32_t d = x2 - 8192;
        int32_t q = 1024 + (d >> 2);
        int32_t r = d & 3;
        if (r > 2 || (r == 2 && (q & 1))) q++;
        return (uint16_t)q;
    }
    if (x2 < 16384) {
        int32_t d = x2 - 12288;
        int32_t q = 2048 + (d >> 1);
        if ((d & 1) && (q & 1)) q++;
        return (uint16_t)q;
    }
    if (x2 < 20480) return (uint16_t)(4096 + (x2 - 16384));
    if (x2 < 24576) return (uint16_t)(8192 + ((x2 - 20480) << 1));
    if (x2 < 28672) return (uint16_t)(16384 + ((x2 - 24576) << 2));
    int32_t v = 32768 + ((x2 - 28672) << 3);
    return (v >= 65535) ? 65535u : (uint16_t)v;
}

static void rdc6_decode_half(const uint8_t h[64], uint16_t a_out[32], uint16_t b_out[32]) {
    uint64_t w0 = rt_rd64_le(h);

    /* Channel B (Green, 8-bit unsigned deltas) */
    uint32_t b_step   = (uint32_t)((w0 >> 59) & 0xFu);
    int32_t  b_b14_x2 = (int32_t)(((w0 >> 45) & 0x3FFFu) << 1);
    uint32_t b_imin   = (uint32_t)((w0 >> 40) & 31u);
    int32_t  b_scale  = k_rdc6_scale14_x2[b_step];

    int32_t vb[32];
    for (uint32_t i = 0u; i < 31u; ++i) vb[i] = (int32_t)h[k_rdc6_idx_b[i]];
    vb[31] = 0;

    for (uint32_t k = 0u; k < 32u; ++k) {
        uint32_t src = (k < b_imin) ? k : ((k == b_imin) ? 31u : (k - 1u));
        int32_t x2 = b_b14_x2 + vb[src] * b_scale;
        if (x2 > 32768) x2 = 32768;
        b_out[k] = rdc6_inv_compand(x2);
    }

    /* Channel A (Red or Blue, 7-bit unsigned deltas packed in 29-byte buffer) */
    uint32_t a_step   = (uint32_t)((w0 >> 28) & 0xFu);
    int32_t  a_b14_x2 = (int32_t)(((w0 >> 14) & 0x3FFFu) << 1);
    uint32_t a_imin   = (uint32_t)((w0 >> 9) & 31u);
    int32_t  a_scale  = k_rdc6_scale14_x2[a_step];

    uint32_t buf29[29];
    buf29[0] = (uint32_t)(h[1] & 1u);
    buf29[1] = (uint32_t)h[0];
    for (uint32_t i = 0u; i < 26u; ++i) buf29[2u + i] = (uint32_t)h[k_rdc6_idx_a[i]];
    buf29[28] = 0u;

    int32_t va[32];
    for (uint32_t grp = 0u; grp < 4u; ++grp) {
        uint32_t o = grp * 7u;
        uint32_t base = grp * 8u;
        uint32_t g0 = buf29[o + 0u];
        uint32_t g1 = buf29[o + 1u];
        uint32_t g2 = buf29[o + 2u];
        uint32_t g3 = buf29[o + 3u];
        uint32_t g4 = buf29[o + 4u];
        uint32_t g5 = buf29[o + 5u];
        uint32_t g6 = buf29[o + 6u];
        uint32_t g7 = buf29[o + 7u];
        va[base + 0u] = (int32_t)(((g0 << 6) | (g1 >> 2)) & 0x7Fu);
        va[base + 1u] = (int32_t)(((g1 << 5) | (g2 >> 3)) & 0x7Fu);
        va[base + 2u] = (int32_t)(((g2 << 4) | (g3 >> 4)) & 0x7Fu);
        va[base + 3u] = (int32_t)(((g3 << 3) | (g4 >> 5)) & 0x7Fu);
        va[base + 4u] = (int32_t)(((g4 << 2) | (g5 >> 6)) & 0x7Fu);
        va[base + 5u] = (int32_t)(((g5 << 1) | (g6 >> 7)) & 0x7Fu);
        va[base + 6u] = (int32_t)(g6 & 0x7Fu);
        va[base + 7u] = (int32_t)((g7 >> 1) & 0x7Fu);
    }
    va[31] = 0;

    for (uint32_t k = 0u; k < 32u; ++k) {
        uint32_t src = (k < a_imin) ? k : ((k == a_imin) ? 31u : (k - 1u));
        int32_t x2 = a_b14_x2 + va[src] * a_scale;
        if (x2 > 32768) x2 = 32768;
        a_out[k] = rdc6_inv_compand(x2);
    }
}

/* Decode one 2-row RDC6 tile-row into active RGGB quads (black-subtracted 16-bit linear) */
static void decode_strip_rdc6(const uint8_t *strip,
                              uint32_t crop_x, uint32_t active_w,
                              uint32_t black,
                              uint16_t *qr, uint16_t *qg, uint16_t *qb) {
    uint32_t ct0 = crop_x >> 6;
    uint32_t ct1 = (crop_x + active_w + 63u) >> 6;
    uint32_t q_start = crop_x >> 1;
    uint32_t q_end   = (crop_x + active_w) >> 1;

    uint8_t h0[64], h1[64];
    uint16_t r_arr[32], gr_arr[32], gb_arr[32], b_arr[32];

    for (uint32_t t = ct0; t < ct1; ++t) {
        const uint8_t *tile = strip + (size_t)t * 128u;
        for (uint32_t i = 0u; i < 8u; ++i) {
            memcpy(h0 + i * 8u, tile + i * 16u, 8u);
            memcpy(h1 + i * 8u, tile + i * 16u + 8u, 8u);
        }
        rdc6_decode_half(h0, r_arr, gr_arr);
        rdc6_decode_half(h1, b_arr, gb_arr);

        uint32_t tile_q0 = t * 32u;
        uint32_t k0 = (tile_q0 < q_start) ? (q_start - tile_q0) : 0u;
        uint32_t k1 = (tile_q0 + 32u > q_end) ? (q_end - tile_q0) : 32u;
        for (uint32_t k = k0; k < k1; ++k) {
            uint32_t qi = (tile_q0 + k) - q_start;
            uint32_t rv = r_arr[k];
            uint32_t gv = ((uint32_t)gr_arr[k] + (uint32_t)gb_arr[k] + 1u) >> 1;
            uint32_t bv = b_arr[k];
            qr[qi] = (uint16_t)((rv > black) ? (rv - black) : 0u);
            qg[qi] = (uint16_t)((gv > black) ? (gv - black) : 0u);
            qb[qi] = (uint16_t)((bv > black) ? (bv - black) : 0u);
        }
    }
}

static inline uint16_t rt_scale_sub_u16(uint32_t v, uint32_t black, uint32_t scale_q16) {
    if (v <= black) return 0u;
    uint32_t d = v - black;
    if (scale_q16 == 65536u) {
        return (d > 65535u) ? 65535u : (uint16_t)d;
    }
    uint64_t s = ((uint64_t)d * (uint64_t)scale_q16 + 32768ULL) >> 16;
    return (s > 65535ULL) ? 65535u : (uint16_t)s;
}

static void decode_strip_dng12(const uint8_t *strip, uint32_t row_stride,
                               uint32_t crop_x, uint32_t active_w,
                               uint32_t black, uint32_t scale_q16,
                               uint16_t *qr, uint16_t *qg, uint16_t *qb) {
    uint32_t quads = active_w >> 1;
    size_t byte_off = (size_t)(crop_x >> 1) * 3u;
    const uint8_t *row0 = strip + byte_off;
    const uint8_t *row1 = strip + row_stride + byte_off;

    for (uint32_t q = 0u; q < quads; ++q) {
        const uint8_t *p0 = row0 + (size_t)q * 3u;
        const uint8_t *p1 = row1 + (size_t)q * 3u;
        uint32_t rv  = ((uint32_t)p0[0] << 4) | ((uint32_t)p0[1] >> 4);
        uint32_t grv = (((uint32_t)p0[1] & 0xFu) << 8) | (uint32_t)p0[2];
        uint32_t gbv = ((uint32_t)p1[0] << 4) | ((uint32_t)p1[1] >> 4);
        uint32_t bv  = (((uint32_t)p1[1] & 0xFu) << 8) | (uint32_t)p1[2];
        uint32_t gv  = (grv + gbv + 1u) >> 1;
        qr[q] = rt_scale_sub_u16(rv, black, scale_q16);
        qg[q] = rt_scale_sub_u16(gv, black, scale_q16);
        qb[q] = rt_scale_sub_u16(bv, black, scale_q16);
    }
}

static void decode_strip_dng16(const uint8_t *strip, uint32_t row_stride,
                               uint32_t crop_x, uint32_t active_w,
                               uint32_t black, uint32_t scale_q16,
                               uint16_t *qr, uint16_t *qg, uint16_t *qb) {
    uint32_t quads = active_w >> 1;
    size_t byte_off = (size_t)crop_x * 2u;
    const uint8_t *row0 = strip + byte_off;
    const uint8_t *row1 = strip + row_stride + byte_off;

    for (uint32_t q = 0u; q < quads; ++q) {
        const uint8_t *p0 = row0 + (size_t)q * 4u;
        const uint8_t *p1 = row1 + (size_t)q * 4u;
        uint32_t rv  = rt_rd16_le(p0);
        uint32_t grv = rt_rd16_le(p0 + 2u);
        uint32_t gbv = rt_rd16_le(p1);
        uint32_t bv  = rt_rd16_le(p1 + 2u);
        uint32_t gv  = (grv + gbv + 1u) >> 1;
        qr[q] = rt_scale_sub_u16(rv, black, scale_q16);
        qg[q] = rt_scale_sub_u16(gv, black, scale_q16);
        qb[q] = rt_scale_sub_u16(bv, black, scale_q16);
    }
}

static void decode_strip_raw16_b2r(const uint8_t *strip,
                                   uint32_t crop_x, uint32_t active_w,
                                   uint32_t black, uint32_t scale_q16,
                                   uint16_t *qr, uint16_t *qg, uint16_t *qb) {
    uint32_t quads = active_w >> 1;
    const uint8_t *base = strip + (size_t)(crop_x >> 1) * 8u;

    for (uint32_t q = 0u; q < quads; ++q) {
        const uint8_t *p = base + (size_t)q * 8u;
        uint32_t rv  = rt_rd16_le(p + 0u);
        uint32_t grv = rt_rd16_le(p + 2u);
        uint32_t gbv = rt_rd16_le(p + 4u);
        uint32_t bv  = rt_rd16_le(p + 6u);
        uint32_t gv  = (grv + gbv + 1u) >> 1;
        qr[q] = rt_scale_sub_u16(rv, black, scale_q16);
        qg[q] = rt_scale_sub_u16(gv, black, scale_q16);
        qb[q] = rt_scale_sub_u16(bv, black, scale_q16);
    }
}

/* =========================================================================
 * Horizontal Resampling (Anti-Aliased Area Box Downsample / Linear Upsample)
 * ========================================================================= */
static void resample_row_h(const uint16_t *qr, const uint16_t *qg, const uint16_t *qb,
                           uint32_t quad_w, uint16_t *dst_rgb, uint32_t out_w) {
    if (quad_w >= out_w) {
        for (uint32_t x = 0u; x < out_w; ++x) {
            uint32_t q0 = (uint32_t)(((uint64_t)x * quad_w) / out_w);
            uint32_t q1 = (uint32_t)(((uint64_t)(x + 1u) * quad_w) / out_w);
            if (q1 <= q0) q1 = q0 + 1u;
            if (q1 > quad_w) q1 = quad_w;
            uint32_t cnt = q1 - q0;
            uint32_t sr = 0u, sg = 0u, sb = 0u;
            for (uint32_t q = q0; q < q1; ++q) {
                sr += qr[q];
                sg += qg[q];
                sb += qb[q];
            }
            uint32_t half = cnt >> 1;
            dst_rgb[x * 3u + 0u] = (uint16_t)((sr + half) / cnt);
            dst_rgb[x * 3u + 1u] = (uint16_t)((sg + half) / cnt);
            dst_rgb[x * 3u + 2u] = (uint16_t)((sb + half) / cnt);
        }
    } else if (quad_w == 1u) {
        for (uint32_t x = 0u; x < out_w; ++x) {
            dst_rgb[x * 3u + 0u] = qr[0];
            dst_rgb[x * 3u + 1u] = qg[0];
            dst_rgb[x * 3u + 2u] = qb[0];
        }
    } else {
        uint32_t denom = (out_w > 1u) ? (out_w - 1u) : 1u;
        for (uint32_t x = 0u; x < out_w; ++x) {
            uint64_t pos_q12 = ((uint64_t)x * (uint64_t)(quad_w - 1u) << 12) / denom;
            uint32_t idx = (uint32_t)(pos_q12 >> 12);
            uint32_t frac = (uint32_t)(pos_q12 & 0xFFFu);
            if (idx + 1u >= quad_w) {
                idx = quad_w - 1u;
                dst_rgb[x * 3u + 0u] = qr[idx];
                dst_rgb[x * 3u + 1u] = qg[idx];
                dst_rgb[x * 3u + 2u] = qb[idx];
            } else {
                uint32_t w0 = 4096u - frac;
                uint32_t w1 = frac;
                dst_rgb[x * 3u + 0u] = (uint16_t)((qr[idx] * w0 + qr[idx + 1u] * w1 + 2048u) >> 12);
                dst_rgb[x * 3u + 1u] = (uint16_t)((qg[idx] * w0 + qg[idx + 1u] * w1 + 2048u) >> 12);
                dst_rgb[x * 3u + 2u] = (uint16_t)((qb[idx] * w0 + qb[idx + 1u] * w1 + 2048u) >> 12);
            }
        }
    }
}

/* =========================================================================
 * A7M4 D65 Color Matrix (inv(CM2) * XYZ_D65_to_sRGB) + Soft Rolloff + sRGB
 *
 * Derived directly from `cdng_format.c::k_cm2_num` (AsShotNeutral = [1,1,1]):
 *   M_cam_to_srgb = M_XYZ_D65_to_sRGB * inv(CM2_ILCE7M4_D65)
 * Normalized to exact row sum = 4096 (Q12) so neutral gray maps bit-exactly.
 * ========================================================================= */
static const int32_t k_a7m4_cam_to_srgb_q12[9] = {
     6702, -1838,  -768,
     -472,  6099, -1531,
      -19, -1325,  5440
};

/* Piecewise sRGB OETF + smooth highlight rolloff (knee at 0.72 linear, asymptotic 1.0):
 *   - k_srgb_lo[0..255]: x_q12 in [0..255]  (x in [0.0000 .. 0.0623], fine shadow toe)
 *   - k_srgb_hi[0..511]: x_q12 = 256 + i*32 (x in [0.0625 .. 4.0547], linear interp)
 */
static const uint8_t k_srgb_lo[256] = {
      0u,   1u,   2u,   2u,   3u,   4u,   5u,   6u,   6u,   7u,   8u,   9u,  10u,  10u,  11u,  12u,
     13u,  13u,  14u,  15u,  15u,  16u,  16u,  17u,  18u,  18u,  19u,  19u,  20u,  20u,  21u,  21u,
     22u,  22u,  23u,  23u,  23u,  24u,  24u,  25u,  25u,  25u,  26u,  26u,  27u,  27u,  27u,  28u,
     28u,  29u,  29u,  29u,  30u,  30u,  30u,  31u,  31u,  31u,  32u,  32u,  32u,  33u,  33u,  33u,
     34u,  34u,  34u,  34u,  35u,  35u,  35u,  36u,  36u,  36u,  36u,  37u,  37u,  37u,  38u,  38u,
     38u,  38u,  39u,  39u,  39u,  40u,  40u,  40u,  40u,  41u,  41u,  41u,  41u,  42u,  42u,  42u,
     42u,  43u,  43u,  43u,  43u,  43u,  44u,  44u,  44u,  44u,  45u,  45u,  45u,  45u,  46u,  46u,
     46u,  46u,  46u,  47u,  47u,  47u,  47u,  48u,  48u,  48u,  48u,  48u,  49u,  49u,  49u,  49u,
     49u,  50u,  50u,  50u,  50u,  50u,  51u,  51u,  51u,  51u,  51u,  52u,  52u,  52u,  52u,  52u,
     53u,  53u,  53u,  53u,  53u,  54u,  54u,  54u,  54u,  54u,  55u,  55u,  55u,  55u,  55u,  55u,
     56u,  56u,  56u,  56u,  56u,  57u,  57u,  57u,  57u,  57u,  57u,  58u,  58u,  58u,  58u,  58u,
     58u,  59u,  59u,  59u,  59u,  59u,  59u,  60u,  60u,  60u,  60u,  60u,  60u,  61u,  61u,  61u,
     61u,  61u,  61u,  62u,  62u,  62u,  62u,  62u,  62u,  63u,  63u,  63u,  63u,  63u,  63u,  64u,
     64u,  64u,  64u,  64u,  64u,  64u,  65u,  65u,  65u,  65u,  65u,  65u,  66u,  66u,  66u,  66u,
     66u,  66u,  66u,  67u,  67u,  67u,  67u,  67u,  67u,  67u,  68u,  68u,  68u,  68u,  68u,  68u,
     68u,  69u,  69u,  69u,  69u,  69u,  69u,  69u,  70u,  70u,  70u,  70u,  70u,  70u,  70u,  71u,
};

static const uint8_t k_srgb_hi[512] = {
     71u,  75u,  79u,  83u,  86u,  90u,  93u,  96u,  99u, 102u, 105u, 107u, 110u, 113u, 115u, 118u,
    120u, 122u, 124u, 127u, 129u, 131u, 133u, 135u, 137u, 139u, 141u, 143u, 145u, 146u, 148u, 150u,
    152u, 153u, 155u, 157u, 158u, 160u, 162u, 163u, 165u, 166u, 168u, 169u, 171u, 172u, 174u, 175u,
    177u, 178u, 179u, 181u, 182u, 184u, 185u, 186u, 188u, 189u, 190u, 191u, 193u, 194u, 195u, 196u,
    198u, 199u, 200u, 201u, 202u, 204u, 205u, 206u, 207u, 208u, 209u, 211u, 212u, 213u, 214u, 215u,
    216u, 217u, 218u, 219u, 220u, 221u, 222u, 223u, 224u, 225u, 226u, 227u, 227u, 228u, 229u, 229u,
    230u, 230u, 231u, 231u, 232u, 232u, 233u, 233u, 234u, 234u, 234u, 235u, 235u, 235u, 236u, 236u,
    236u, 237u, 237u, 237u, 238u, 238u, 238u, 238u, 239u, 239u, 239u, 239u, 240u, 240u, 240u, 240u,
    240u, 241u, 241u, 241u, 241u, 241u, 241u, 242u, 242u, 242u, 242u, 242u, 242u, 242u, 243u, 243u,
    243u, 243u, 243u, 243u, 243u, 243u, 244u, 244u, 244u, 244u, 244u, 244u, 244u, 244u, 244u, 245u,
    245u, 245u, 245u, 245u, 245u, 245u, 245u, 245u, 245u, 245u, 246u, 246u, 246u, 246u, 246u, 246u,
    246u, 246u, 246u, 246u, 246u, 246u, 246u, 246u, 247u, 247u, 247u, 247u, 247u, 247u, 247u, 247u,
    247u, 247u, 247u, 247u, 247u, 247u, 247u, 247u, 247u, 247u, 248u, 248u, 248u, 248u, 248u, 248u,
    248u, 248u, 248u, 248u, 248u, 248u, 248u, 248u, 248u, 248u, 248u, 248u, 248u, 248u, 248u, 248u,
    248u, 249u, 249u, 249u, 249u, 249u, 249u, 249u, 249u, 249u, 249u, 249u, 249u, 249u, 249u, 249u,
    249u, 249u, 249u, 249u, 249u, 249u, 249u, 249u, 249u, 249u, 249u, 249u, 249u, 249u, 249u, 249u,
    250u, 250u, 250u, 250u, 250u, 250u, 250u, 250u, 250u, 250u, 250u, 250u, 250u, 250u, 250u, 250u,
    250u, 250u, 250u, 250u, 250u, 250u, 250u, 250u, 250u, 250u, 250u, 250u, 250u, 250u, 250u, 250u,
    250u, 250u, 250u, 250u, 250u, 250u, 250u, 250u, 250u, 250u, 250u, 250u, 250u, 250u, 251u, 251u,
    251u, 251u, 251u, 251u, 251u, 251u, 251u, 251u, 251u, 251u, 251u, 251u, 251u, 251u, 251u, 251u,
    251u, 251u, 251u, 251u, 251u, 251u, 251u, 251u, 251u, 251u, 251u, 251u, 251u, 251u, 251u, 251u,
    251u, 251u, 251u, 251u, 251u, 251u, 251u, 251u, 251u, 251u, 251u, 251u, 251u, 251u, 251u, 251u,
    251u, 251u, 251u, 251u, 251u, 251u, 251u, 251u, 251u, 251u, 251u, 251u, 251u, 251u, 251u, 251u,
    251u, 251u, 251u, 251u, 251u, 252u, 252u, 252u, 252u, 252u, 252u, 252u, 252u, 252u, 252u, 252u,
    252u, 252u, 252u, 252u, 252u, 252u, 252u, 252u, 252u, 252u, 252u, 252u, 252u, 252u, 252u, 252u,
    252u, 252u, 252u, 252u, 252u, 252u, 252u, 252u, 252u, 252u, 252u, 252u, 252u, 252u, 252u, 252u,
    252u, 252u, 252u, 252u, 252u, 252u, 252u, 252u, 252u, 252u, 252u, 252u, 252u, 252u, 252u, 252u,
    252u, 252u, 252u, 252u, 252u, 252u, 252u, 252u, 252u, 252u, 252u, 252u, 252u, 252u, 252u, 252u,
    252u, 252u, 252u, 252u, 252u, 252u, 252u, 252u, 252u, 252u, 252u, 252u, 252u, 252u, 252u, 252u,
    252u, 252u, 252u, 252u, 252u, 252u, 252u, 252u, 252u, 252u, 252u, 252u, 252u, 252u, 252u, 252u,
    252u, 252u, 252u, 252u, 252u, 252u, 252u, 252u, 252u, 252u, 252u, 252u, 252u, 252u, 252u, 252u,
    252u, 252u, 252u, 252u, 252u, 252u, 253u, 253u, 253u, 253u, 253u, 253u, 253u, 253u, 253u, 255u,
};

static inline uint8_t srgb_from_q12(int32_t x_q12) {
    if (x_q12 <= 0) return 0u;
    if (x_q12 < 256) return k_srgb_lo[x_q12];
    uint32_t off = (uint32_t)(x_q12 - 256);
    uint32_t idx = off >> 5;
    if (idx >= 511u) return 255u;
    uint32_t frac = off & 31u;
    uint32_t v0 = k_srgb_hi[idx];
    uint32_t v1 = k_srgb_hi[idx + 1u];
    return (uint8_t)((v0 * (32u - frac) + v1 * frac + 16u) >> 5);
}

/* =========================================================================
 * Built-In Clean 8x8 ASCII Bitmap Font (0x20..0x7E, MSB = leftmost pixel)
 * ========================================================================= */
static const uint8_t k_font8x8[95][8] = {
    {0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00}, /* 0x20 ' ' */
    {0x18,0x3C,0x3C,0x18,0x18,0x00,0x18,0x00}, /* 0x21 '!' */
    {0x66,0x66,0x24,0x00,0x00,0x00,0x00,0x00}, /* 0x22 '"' */
    {0x6C,0x6C,0xFE,0x6C,0xFE,0x6C,0x6C,0x00}, /* 0x23 '#' */
    {0x18,0x3E,0x60,0x3C,0x06,0x7C,0x18,0x00}, /* 0x24 '$' */
    {0x00,0xC6,0xCC,0x18,0x30,0x66,0xC6,0x00}, /* 0x25 '%' */
    {0x38,0x6C,0x38,0x76,0xDC,0xCC,0x76,0x00}, /* 0x26 '&' */
    {0x18,0x18,0x30,0x00,0x00,0x00,0x00,0x00}, /* 0x27 '\'' */
    {0x0C,0x18,0x30,0x30,0x30,0x18,0x0C,0x00}, /* 0x28 '(' */
    {0x30,0x18,0x0C,0x0C,0x0C,0x18,0x30,0x00}, /* 0x29 ')' */
    {0x00,0x66,0x3C,0xFF,0x3C,0x66,0x00,0x00}, /* 0x2A '*' */
    {0x00,0x18,0x18,0x7E,0x18,0x18,0x00,0x00}, /* 0x2B '+' */
    {0x00,0x00,0x00,0x00,0x00,0x18,0x18,0x30}, /* 0x2C ',' */
    {0x00,0x00,0x00,0x7E,0x00,0x00,0x00,0x00}, /* 0x2D '-' */
    {0x00,0x00,0x00,0x00,0x00,0x18,0x18,0x00}, /* 0x2E '.' */
    {0x06,0x0C,0x18,0x30,0x60,0xC0,0x80,0x00}, /* 0x2F '/' */
    {0x7C,0xC6,0xCE,0xDE,0xF6,0xE6,0x7C,0x00}, /* 0x30 '0' */
    {0x18,0x38,0x78,0x18,0x18,0x18,0x7E,0x00}, /* 0x31 '1' */
    {0x7C,0xC6,0x06,0x1C,0x30,0x66,0xFE,0x00}, /* 0x32 '2' */
    {0x7C,0xC6,0x06,0x3C,0x06,0xC6,0x7C,0x00}, /* 0x33 '3' */
    {0x1C,0x3C,0x6C,0xCC,0xFE,0x0C,0x1E,0x00}, /* 0x34 '4' */
    {0xFE,0xC0,0xFC,0x06,0x06,0xC6,0x7C,0x00}, /* 0x35 '5' */
    {0x3C,0x60,0xC0,0xFC,0xC6,0xC6,0x7C,0x00}, /* 0x36 '6' */
    {0xFE,0xC6,0x0C,0x18,0x30,0x30,0x30,0x00}, /* 0x37 '7' */
    {0x7C,0xC6,0xC6,0x7C,0xC6,0xC6,0x7C,0x00}, /* 0x38 '8' */
    {0x7C,0xC6,0xC6,0x7E,0x06,0x0C,0x78,0x00}, /* 0x39 '9' */
    {0x00,0x18,0x18,0x00,0x00,0x18,0x18,0x00}, /* 0x3A ':' */
    {0x00,0x18,0x18,0x00,0x00,0x18,0x18,0x30}, /* 0x3B ';' */
    {0x0C,0x18,0x30,0x60,0x30,0x18,0x0C,0x00}, /* 0x3C '<' */
    {0x00,0x00,0x7E,0x00,0x00,0x7E,0x00,0x00}, /* 0x3D '=' */
    {0x60,0x30,0x18,0x0C,0x18,0x30,0x60,0x00}, /* 0x3E '>' */
    {0x7C,0xC6,0x0C,0x18,0x18,0x00,0x18,0x00}, /* 0x3F '?' */
    {0x7C,0xC6,0xDE,0xDE,0xDE,0xC0,0x78,0x00}, /* 0x40 '@' */
    {0x38,0x6C,0xC6,0xC6,0xFE,0xC6,0xC6,0x00}, /* 0x41 'A' */
    {0xFC,0xC6,0xC6,0xFC,0xC6,0xC6,0xFC,0x00}, /* 0x42 'B' */
    {0x3C,0x66,0xC0,0xC0,0xC0,0x66,0x3C,0x00}, /* 0x43 'C' */
    {0xF8,0xCC,0xC6,0xC6,0xC6,0xCC,0xF8,0x00}, /* 0x44 'D' */
    {0xFE,0xC0,0xC0,0xF8,0xC0,0xC0,0xFE,0x00}, /* 0x45 'E' */
    {0xFE,0xC0,0xC0,0xF8,0xC0,0xC0,0xC0,0x00}, /* 0x46 'F' */
    {0x3C,0x66,0xC0,0xCE,0xC6,0x66,0x3E,0x00}, /* 0x47 'G' */
    {0xC6,0xC6,0xC6,0xFE,0xC6,0xC6,0xC6,0x00}, /* 0x48 'H' */
    {0x3C,0x18,0x18,0x18,0x18,0x18,0x3C,0x00}, /* 0x49 'I' */
    {0x1E,0x0C,0x0C,0x0C,0xCC,0xCC,0x78,0x00}, /* 0x4A 'J' */
    {0xC6,0xCC,0xD8,0xF0,0xD8,0xCC,0xC6,0x00}, /* 0x4B 'K' */
    {0xC0,0xC0,0xC0,0xC0,0xC0,0xC0,0xFE,0x00}, /* 0x4C 'L' */
    {0xC6,0xEE,0xFE,0xD6,0xC6,0xC6,0xC6,0x00}, /* 0x4D 'M' */
    {0xC6,0xE6,0xF6,0xDE,0xCE,0xC6,0xC6,0x00}, /* 0x4E 'N' */
    {0x7C,0xC6,0xC6,0xC6,0xC6,0xC6,0x7C,0x00}, /* 0x4F 'O' */
    {0xFC,0xC6,0xC6,0xFC,0xC0,0xC0,0xC0,0x00}, /* 0x50 'P' */
    {0x7C,0xC6,0xC6,0xC6,0xD6,0xDE,0x7C,0x06}, /* 0x51 'Q' */
    {0xFC,0xC6,0xC6,0xFC,0xD8,0xCC,0xC6,0x00}, /* 0x52 'R' */
    {0x7C,0xC6,0xC0,0x7C,0x06,0xC6,0x7C,0x00}, /* 0x53 'S' */
    {0x7E,0x18,0x18,0x18,0x18,0x18,0x18,0x00}, /* 0x54 'T' */
    {0xC6,0xC6,0xC6,0xC6,0xC6,0xC6,0x7C,0x00}, /* 0x55 'U' */
    {0xC6,0xC6,0xC6,0xC6,0x6C,0x38,0x10,0x00}, /* 0x56 'V' */
    {0xC6,0xC6,0xC6,0xD6,0xFE,0xEE,0xC6,0x00}, /* 0x57 'W' */
    {0xC6,0x6C,0x38,0x38,0x6C,0xC6,0xC6,0x00}, /* 0x58 'X' */
    {0x66,0x66,0x3C,0x18,0x18,0x18,0x18,0x00}, /* 0x59 'Y' */
    {0xFE,0x0C,0x18,0x30,0x60,0xC0,0xFE,0x00}, /* 0x5A 'Z' */
    {0x3C,0x30,0x30,0x30,0x30,0x30,0x3C,0x00}, /* 0x5B '[' */
    {0xC0,0x60,0x30,0x18,0x0C,0x06,0x02,0x00}, /* 0x5C '\\' */
    {0x3C,0x0C,0x0C,0x0C,0x0C,0x0C,0x3C,0x00}, /* 0x5D ']' */
    {0x10,0x38,0x6C,0xC6,0x00,0x00,0x00,0x00}, /* 0x5E '^' */
    {0x00,0x00,0x00,0x00,0x00,0x00,0x00,0xFF}, /* 0x5F '_' */
    {0x30,0x18,0x0C,0x00,0x00,0x00,0x00,0x00}, /* 0x60 '`' */
    {0x00,0x00,0x78,0x0C,0x7C,0xCC,0x76,0x00}, /* 0x61 'a' */
    {0xC0,0xC0,0xFC,0xC6,0xC6,0xC6,0xFC,0x00}, /* 0x62 'b' */
    {0x00,0x00,0x7C,0xC6,0xC0,0xC6,0x7C,0x00}, /* 0x63 'c' */
    {0x06,0x06,0x7E,0xC6,0xC6,0xC6,0x7E,0x00}, /* 0x64 'd' */
    {0x00,0x00,0x7C,0xC6,0xFE,0xC0,0x7C,0x00}, /* 0x65 'e' */
    {0x1C,0x30,0x7C,0x30,0x30,0x30,0x30,0x00}, /* 0x66 'f' */
    {0x00,0x00,0x7E,0xC6,0xC6,0x7E,0x06,0x7C}, /* 0x67 'g' */
    {0xC0,0xC0,0xFC,0xC6,0xC6,0xC6,0xC6,0x00}, /* 0x68 'h' */
    {0x18,0x00,0x38,0x18,0x18,0x18,0x3C,0x00}, /* 0x69 'i' */
    {0x0C,0x00,0x1C,0x0C,0x0C,0xCC,0x78,0x00}, /* 0x6A 'j' */
    {0xC0,0xC0,0xCC,0xD8,0xF0,0xD8,0xCC,0x00}, /* 0x6B 'k' */
    {0x38,0x18,0x18,0x18,0x18,0x18,0x3C,0x00}, /* 0x6C 'l' */
    {0x00,0x00,0xEC,0xFE,0xD6,0xC6,0xC6,0x00}, /* 0x6D 'm' */
    {0x00,0x00,0xDC,0x66,0x66,0x66,0x66,0x00}, /* 0x6E 'n' */
    {0x00,0x00,0x7C,0xC6,0xC6,0xC6,0x7C,0x00}, /* 0x6F 'o' */
    {0x00,0x00,0xFC,0xC6,0xC6,0xFC,0xC0,0xC0}, /* 0x70 'p' */
    {0x00,0x00,0x7E,0xC6,0xC6,0x7E,0x06,0x06}, /* 0x71 'q' */
    {0x00,0x00,0xDC,0x66,0x60,0x60,0x60,0x00}, /* 0x72 'r' */
    {0x00,0x00,0x7C,0xC0,0x7C,0x06,0xFC,0x00}, /* 0x73 's' */
    {0x30,0x30,0xFC,0x30,0x30,0x36,0x1C,0x00}, /* 0x74 't' */
    {0x00,0x00,0xC6,0xC6,0xC6,0xC6,0x7E,0x00}, /* 0x75 'u' */
    {0x00,0x00,0xC6,0xC6,0x6C,0x38,0x10,0x00}, /* 0x76 'v' */
    {0x00,0x00,0xC6,0xD6,0xFE,0xEE,0x44,0x00}, /* 0x77 'w' */
    {0x00,0x00,0xC6,0x6C,0x38,0x6C,0xC6,0x00}, /* 0x78 'x' */
    {0x00,0x00,0xC6,0xC6,0xC6,0x7E,0x06,0x7C}, /* 0x79 'y' */
    {0x00,0x00,0xFE,0x0C,0x38,0x60,0xFE,0x00}, /* 0x7A 'z' */
    {0x0E,0x18,0x18,0x70,0x18,0x18,0x0E,0x00}, /* 0x7B '{' */
    {0x18,0x18,0x18,0x18,0x18,0x18,0x18,0x00}, /* 0x7C '|' */
    {0x70,0x18,0x18,0x0E,0x18,0x18,0x70,0x00}, /* 0x7D '}' */
    {0x76,0xDC,0x00,0x00,0x00,0x00,0x00,0x00}, /* 0x7E '~' */
};

/* =========================================================================
 * HUD Drawing Primitives (Translucent Rects, Pills, Scaled Crisp Text)
 * ========================================================================= */
static RT_COLD_OS void hud_blend_rect(uint8_t *rgb, uint32_t w, uint32_t h,
                           int32_t x0, int32_t y0, int32_t rw, int32_t rh,
                           uint8_t cr, uint8_t cg, uint8_t cb, uint8_t alpha) {
    if (rw <= 0 || rh <= 0) return;
    int32_t x1 = x0 + rw;
    int32_t y1 = y0 + rh;
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > (int32_t)w) x1 = (int32_t)w;
    if (y1 > (int32_t)h) y1 = (int32_t)h;
    if (x0 >= x1 || y0 >= y1) return;

    uint32_t a = alpha;
    uint32_t ia = 255u - a;
    uint32_t br = (uint32_t)cr * a;
    uint32_t bg = (uint32_t)cg * a;
    uint32_t bb = (uint32_t)cb * a;

    for (int32_t y = y0; y < y1; ++y) {
        uint8_t *row = rgb + ((size_t)y * (size_t)w + (size_t)x0) * 3u;
        for (int32_t x = x0; x < x1; ++x) {
            row[0] = (uint8_t)((row[0] * ia + br + 127u) / 255u);
            row[1] = (uint8_t)((row[1] * ia + bg + 127u) / 255u);
            row[2] = (uint8_t)((row[2] * ia + bb + 127u) / 255u);
            row += 3;
        }
    }
}

static RT_COLD_OS void hud_draw_glyph(uint8_t *rgb, uint32_t w, uint32_t h,
                           int32_t x0, int32_t y0, char ch, int32_t scale,
                           uint8_t cr, uint8_t cg, uint8_t cb) {
    unsigned char uc = (unsigned char)ch;
    if (uc < 0x20u || uc > 0x7Eu) uc = '?';
    const uint8_t *bm = k_font8x8[uc - 0x20u];

    /* 1-pixel scaled drop shadow for high legibility */
    int32_t sh = (scale >= 3) ? 2 : 1;
    for (int32_t row = 0; row < 8; ++row) {
        uint8_t bits = bm[row];
        if (!bits) continue;
        for (int32_t col = 0; col < 8; ++col) {
            if ((bits & (0x80u >> col)) == 0u) continue;
            int32_t px = x0 + col * scale;
            int32_t py = y0 + row * scale;
            for (int32_t dy = 0; dy < scale; ++dy) {
                int32_t sy = py + dy + sh;
                if (sy < 0 || sy >= (int32_t)h) continue;
                uint8_t *rptr = rgb + (size_t)sy * (size_t)w * 3u;
                for (int32_t dx = 0; dx < scale; ++dx) {
                    int32_t sx = px + dx + sh;
                    if (sx < 0 || sx >= (int32_t)w) continue;
                    uint8_t *p = rptr + (size_t)sx * 3u;
                    p[0] = (uint8_t)(p[0] >> 2);
                    p[1] = (uint8_t)(p[1] >> 2);
                    p[2] = (uint8_t)(p[2] >> 2);
                }
            }
        }
    }

    for (int32_t row = 0; row < 8; ++row) {
        uint8_t bits = bm[row];
        if (!bits) continue;
        for (int32_t col = 0; col < 8; ++col) {
            if ((bits & (0x80u >> col)) == 0u) continue;
            int32_t px = x0 + col * scale;
            int32_t py = y0 + row * scale;
            for (int32_t dy = 0; dy < scale; ++dy) {
                int32_t sy = py + dy;
                if (sy < 0 || sy >= (int32_t)h) continue;
                uint8_t *rptr = rgb + (size_t)sy * (size_t)w * 3u;
                for (int32_t dx = 0; dx < scale; ++dx) {
                    int32_t sx = px + dx;
                    if (sx < 0 || sx >= (int32_t)w) continue;
                    uint8_t *p = rptr + (size_t)sx * 3u;
                    p[0] = cr;
                    p[1] = cg;
                    p[2] = cb;
                }
            }
        }
    }
}

static RT_COLD_OS int32_t hud_draw_text(uint8_t *rgb, uint32_t w, uint32_t h,
                                        int32_t x, int32_t y, const char *text,
                                        int32_t scale, int32_t advance,
                                        uint8_t cr, uint8_t cg, uint8_t cb) {
    if (!text) return x;
    while (*text) {
        hud_draw_glyph(rgb, w, h, x, y, *text++, scale, cr, cg, cb);
        x += advance;
    }
    return x;
}

static RT_COLD_OS void hud_draw_text_fitted(uint8_t *rgb, uint32_t w, uint32_t h,
                                            int32_t x, int32_t y, const char *text,
                                            int32_t max_w,
                                            uint8_t cr, uint8_t cg, uint8_t cb) {
    if (!text || !*text || max_w < 16) return;
    size_t len = strlen(text);
    int32_t adv = ((int32_t)(len - 1u) * 17 + 16 <= max_w) ? 17 : 16;
    int32_t limit_x = x + max_w;
    while (*text) {
        if (x + 16 > limit_x) break;
        hud_draw_glyph(rgb, w, h, x, y, *text++, 2, cr, cg, cb);
        x += adv;
    }
}

/* =========================================================================
 * Metadata Formatting Helpers
 * ========================================================================= */
static RT_COLD_OS const char *resolve_res_name(const me_dbl_raw_thumb_hdr_t *hdr) {
    uint8_t rid = hdr->res_id;
    /* Guard against zero-initialized res_id on larger resolutions */
    if (rid == 0u && hdr->active_w >= 3000u) rid = 0xFFu;
    switch (rid) {
        case 0u: return "2.3K 16:9";
        case 1u: return "3.5K 3:2 OG";
        case 2u: return "S35 4.6K 16:9";
        case 3u: return "5.8K 1.2x";
        case 4u: return "7K FF 16:9";
        case 5u: return "7K 3:2 OG";
        case 6u: return "S35 4K 3:2";
        default: break;
    }
    if (hdr->active_w >= 6800u) {
        return ((uint32_t)hdr->active_w * 100u < (uint32_t)hdr->active_h * 165u)
            ? "7K 3:2 OG" : "7K FF 16:9";
    }
    if (hdr->active_w >= 5400u) return "5.8K 1.2x";
    if (hdr->active_w >= 4400u) {
        return ((uint32_t)hdr->active_w * 100u < (uint32_t)hdr->active_h * 165u)
            ? "S35 4K 3:2" : "S35 4.6K 16:9";
    }
    if (hdr->active_w >= 3200u) return "3.5K 3:2 OG";
    return "2.3K 16:9";
}

static RT_COLD_OS void format_fps_str(rt_str_t *s, uint32_t num, uint32_t den) {
    if (num == 0u || den == 0u) {
        rs_puts(s, "--.-p");
        return;
    }
    uint64_t fps_x100_64 = ((uint64_t)num * 100ULL + (uint64_t)(den >> 1)) / (uint64_t)den;
    uint32_t fps_x100 = (fps_x100_64 > 0xFFFFFFFFULL) ? 0xFFFFFFFFu : (uint32_t)fps_x100_64;
    rs_put_u32(s, fps_x100 / 100u);
    rs_putc(s, '.');
    rs_put_u32_pad(s, fps_x100 % 100u, 2u);
    rs_putc(s, 'p');
}

static RT_COLD_OS void format_slot_short(rt_str_t *s, uint8_t slot_flags) {
    int has_s1 = (slot_flags & ME_DBL_RTSLOT_SLOT1) != 0u;
    int has_s2 = (slot_flags & ME_DBL_RTSLOT_SLOT2) != 0u;
    int is_usb = (slot_flags & ME_DBL_RTSLOT_USB_SSD) != 0u;
    if (has_s1 && is_usb)      rs_puts(s, "USB-S1");
    else if (has_s2 && is_usb) rs_puts(s, "USB-S2");
    else if (has_s1)           rs_puts(s, "S1");
    else if (has_s2)           rs_puts(s, "S2");
    else if (is_usb)           rs_puts(s, "USB");
    else                       rs_puts(s, "INT");
}

static RT_COLD_OS void format_clip_label(rt_str_t *s, const me_dbl_raw_thumb_hdr_t *hdr) {
    char clean[25];
    rt_copy_cstr(clean, sizeof(clean), hdr->clip_label, sizeof(hdr->clip_label));
    if (clean[0] != '\0') {
        rs_puts(s, clean);
        return;
    }
    if (hdr->raw_fmt == ME_DBL_RAW_FMT_RDC6 || hdr->raw_fmt == ME_DBL_RAW_FMT_RAW16_B2R) {
        rs_putc(s, 'C');
        rs_put_u32_pad(s, hdr->clip_index, 4u);
        rs_puts(s, ".SRAW");
    } else {
        rs_puts(s, "CDNG");
        rs_put_u32_pad(s, hdr->clip_index, 4u);
    }
}

static RT_COLD_OS void render_hud_overlay(uint8_t *rgb, uint32_t out_w, uint32_t out_h,
                                          const me_dbl_raw_thumb_hdr_t *hdr) {
    /*
     * Unobstructed left-side floating glass HUD card:
     *   - 3:2  (1296x864): x=[28..412], y=[96..380]  (clear of Sony DISP ON & OFF OSD)
     *   - 16:9 (1280x720): x=[28..412], y=[76..360]
     */
    const int32_t cx = 28;
    const int32_t cy = (out_h >= 800u) ? 96 : 76;
    const int32_t cw = 384;
    const int32_t ch = 284;
    const int32_t px = cx + 18;
    const int32_t max_w = (cx + cw - 14) - px; /* 352 px; strictly inside cx + cw - 12 */

    /* Subtle 1 px outer frame */
    hud_blend_rect(rgb, out_w, out_h, cx - 1, cy - 1, cw + 2, 1, 110u, 130u, 155u, 128u);
    hud_blend_rect(rgb, out_w, out_h, cx - 1, cy + ch, cw + 2, 1, 110u, 130u, 155u, 128u);
    hud_blend_rect(rgb, out_w, out_h, cx - 1, cy, 1, ch, 110u, 130u, 155u, 128u);
    hud_blend_rect(rgb, out_w, out_h, cx + cw, cy, 1, ch, 110u, 130u, 155u, 128u);

    /* Crimson header strip (cy+0 .. cy+42) + 2 px separator + translucent dark slate body */
    hud_blend_rect(rgb, out_w, out_h, cx + 2, cy, cw - 2, 42, 192u, 32u, 44u, 232u);
    hud_blend_rect(rgb, out_w, out_h, cx + 2, cy + 42, cw - 2, 2, 110u, 130u, 155u, 140u);
    hud_blend_rect(rgb, out_w, out_h, cx + 2, cy + 44, cw - 2, ch - 44, 10u, 14u, 20u, 172u);

    /* 2 px crimson left accent bar */
    hud_blend_rect(rgb, out_w, out_h, cx, cy, 2, ch, 210u, 38u, 48u, 240u);

    /* Header text: RAW VIDEO (left) + RDC6 / DNG12 / RAW16 (right-aligned) */
    hud_draw_text(rgb, out_w, out_h, px, cy + 13, "RAW VIDEO", 2, 17, 255u, 255u, 255u);
    const char *fmt_tag = "RAW16";
    if (hdr->raw_fmt == ME_DBL_RAW_FMT_RDC6) {
        fmt_tag = "RDC6";
    } else if (hdr->raw_fmt == ME_DBL_RAW_FMT_DNG12) {
        fmt_tag = "DNG12";
    }
    int32_t ft_len = (int32_t)strlen(fmt_tag);
    int32_t ft_w = (ft_len > 0) ? ((ft_len - 1) * 17 + 16) : 0;
    hud_draw_text(rgb, out_w, out_h, cx + cw - 16 - ft_w, cy + 13,
                  fmt_tag, 2, 17, 255u, 244u, 224u);

    /* Row 1 (cy + 54): Mode / Format (e.g. 3.5K 3:2 OG) */
    hud_draw_text_fitted(rgb, out_w, out_h, px, cy + 54, resolve_res_name(hdr),
                         max_w, 252u, 254u, 255u);

    /* Row 2 (cy + 82): Active Resolution + FPS (e.g. 3504x2336  59.94p) */
    char row2[48];
    rt_str_t r2;
    rs_init(&r2, row2, sizeof(row2));
    rs_put_u32(&r2, hdr->active_w);
    rs_putc(&r2, 'x');
    rs_put_u32(&r2, hdr->active_h);
    rs_puts(&r2, "  ");
    format_fps_str(&r2, hdr->fps_num, hdr->fps_den);
    hud_draw_text_fitted(rgb, out_w, out_h, px, cy + 82, row2,
                         max_w, 220u, 232u, 245u);

    /* Row 3 (cy + 110): Duration + Frames (e.g. 00:01  (45f)) */
    uint32_t elapsed_sec = hdr->rec_elapsed_ms / 1000u;
    if (elapsed_sec == 0u && hdr->frames_written > 0u && hdr->fps_num > 0u && hdr->fps_den > 0u) {
        uint64_t es64 = ((uint64_t)hdr->frames_written * (uint64_t)hdr->fps_den + (uint64_t)(hdr->fps_num >> 1))
                        / (uint64_t)hdr->fps_num;
        elapsed_sec = (es64 > 0xFFFFFFFFULL) ? 0xFFFFFFFFu : (uint32_t)es64;
    }
    uint32_t mm = elapsed_sec / 60u;
    uint32_t ss = elapsed_sec % 60u;

    char row3[48];
    rt_str_t r3;
    rs_init(&r3, row3, sizeof(row3));
    rs_put_u32_pad(&r3, mm, 2u);
    rs_putc(&r3, ':');
    rs_put_u32_pad(&r3, ss, 2u);
    rs_puts(&r3, "  (");
    rs_put_u32(&r3, hdr->frames_written);
    rs_puts(&r3, "f)");
    hud_draw_text_fitted(rgb, out_w, out_h, px, cy + 110, row3,
                         max_w, 245u, 248u, 252u);

    /* Row 4 (cy + 138 .. +168): Full-width inner drop-status pill */
    const int32_t pill_x = cx + 14;
    const int32_t pill_w = cw - 28; /* 356 px: cx+14 .. cx+370 */
    const int32_t pill_y = cy + 138;
    const int32_t pill_h = 30;

    char drop_buf[32];
    rt_str_t ds;
    rs_init(&ds, drop_buf, sizeof(drop_buf));
    uint8_t d_tr, d_tg, d_tb;
    if (hdr->frames_dropped == 0u) {
        hud_blend_rect(rgb, out_w, out_h, pill_x, pill_y, pill_w, pill_h, 20u, 92u, 48u, 210u);
        rs_puts(&ds, "0 DROPS  [OK]");
        d_tr = 92u; d_tg = 245u; d_tb = 140u;
    } else {
        hud_blend_rect(rgb, out_w, out_h, pill_x, pill_y, pill_w, pill_h, 185u, 36u, 28u, 225u);
        rs_put_u32(&ds, hdr->frames_dropped);
        rs_puts(&ds, (hdr->frames_dropped == 1u) ? " DROP!" : " DROPS!");
        d_tr = 255u; d_tg = 218u; d_tb = 76u;
    }
    int32_t pill_max_w = pill_w - 16;
    int32_t d_adv = (ds.len > 0u && (int32_t)(ds.len - 1u) * 17 + 16 <= pill_max_w) ? 17 : 16;
    int32_t d_text_w = (ds.len > 0u) ? ((int32_t)(ds.len - 1u) * d_adv + 16) : 0;
    int32_t d_tx = (d_text_w < pill_max_w) ? (pill_x + (pill_w - d_text_w) / 2) : (pill_x + 8);
    hud_draw_text_fitted(rgb, out_w, out_h, d_tx, pill_y + 7, drop_buf,
                         pill_x + pill_w - 8 - d_tx, d_tr, d_tg, d_tb);

    /* Row 5 (cy + 182): WB + ISO (e.g. 4400K  ISO 800) */
    char row5[48];
    rt_str_t r5;
    rs_init(&r5, row5, sizeof(row5));
    if (hdr->wb_kelvin > 0u) {
        rs_put_u32(&r5, hdr->wb_kelvin);
        rs_putc(&r5, 'K');
    }
    if (hdr->iso > 0u) {
        if (r5.len > 0u) rs_puts(&r5, "  ");
        rs_puts(&r5, "ISO ");
        rs_put_u32(&r5, hdr->iso);
    }
    if (r5.len > 0u) {
        hud_draw_text_fitted(rgb, out_w, out_h, px, cy + 182, row5,
                             max_w, 196u, 210u, 224u);
    }

    /* Row 6 (cy + 210): Shutter + Aperture (e.g. 1/100s  F1.4) */
    char row6[48];
    rt_str_t r6;
    rs_init(&r6, row6, sizeof(row6));
    if (hdr->shutter_num > 0u && hdr->shutter_den > 0u) {
        rs_put_u32(&r6, hdr->shutter_num);
        if (hdr->shutter_den != 1u) {
            rs_putc(&r6, '/');
            rs_put_u32(&r6, hdr->shutter_den);
        }
        rs_putc(&r6, 's');
    }
    if (hdr->fnum_num > 0u && hdr->fnum_den > 0u) {
        uint64_t f_x10_64 = ((uint64_t)hdr->fnum_num * 10ULL + (uint64_t)(hdr->fnum_den >> 1))
                            / (uint64_t)hdr->fnum_den;
        uint32_t f_x10 = (f_x10_64 > 0xFFFFFFFFULL) ? 0xFFFFFFFFu : (uint32_t)f_x10_64;
        if (r6.len > 0u) rs_puts(&r6, "  ");
        rs_putc(&r6, 'F');
        rs_put_u32(&r6, f_x10 / 10u);
        rs_putc(&r6, '.');
        rs_put_u32(&r6, f_x10 % 10u);
    }
    if (r6.len > 0u) {
        hud_draw_text_fitted(rgb, out_w, out_h, px, cy + 210, row6,
                             max_w, 196u, 210u, 224u);
    }

    /* 1 px divider (cy + 238 .. +239) */
    hud_blend_rect(rgb, out_w, out_h, cx + 14, cy + 238, cw - 28, 1, 90u, 108u, 130u, 110u);

    /* Row 7 (cy + 250): Clip + Slot (e.g. C0012.SRAW  S1 / C0012.SRAW  USB-S1) */
    char clip_buf[32];
    rt_str_t cs;
    rs_init(&cs, clip_buf, sizeof(clip_buf));
    format_clip_label(&cs, hdr);

    char slot_buf[16];
    rt_str_t ss_buf;
    rs_init(&ss_buf, slot_buf, sizeof(slot_buf));
    format_slot_short(&ss_buf, hdr->slot_flags);

    /* Max 22 chars fit cleanly inside max_w=352 at adv=16; preserve slot suffix */
    size_t max_clip = (ss_buf.len + 2u < 22u) ? (22u - 2u - ss_buf.len) : 12u;
    if (cs.len > max_clip) {
        if (max_clip >= 2u) {
            clip_buf[max_clip - 1u] = '~';
            clip_buf[max_clip] = '\0';
        } else {
            clip_buf[max_clip] = '\0';
        }
    }

    char row7[48];
    rt_str_t r7;
    rs_init(&r7, row7, sizeof(row7));
    rs_puts(&r7, clip_buf);
    rs_puts(&r7, "  ");
    rs_puts(&r7, slot_buf);
    hud_draw_text_fitted(rgb, out_w, out_h, px, cy + 250, row7,
                         max_w, 212u, 224u, 236u);
}

/* =========================================================================
 * Populate Standard Sony EXIF Struct from `me_dbl_raw_thumb_hdr_t`
 * ========================================================================= */
static RT_COLD_OS void build_raw_thumb_exif(const me_dbl_raw_thumb_hdr_t *hdr,
                                            me_dbl_exif_info_t *exif) {
    me_dbl_exif_init(exif);
    exif->has_exif = 1u;
    exif->orientation = 1u;
    exif->has_orientation = 1u;
    exif->color_space = 1u;
    exif->has_color_space = 1u;

    rt_copy_cstr(exif->make, sizeof(exif->make), "SONY", 4u);
    rt_copy_cstr(exif->model, sizeof(exif->model), "ILCE-7M4", 8u);
    rt_copy_cstr(exif->software, sizeof(exif->software), "ILCE-7M4 RAW-VIDEO", 18u);

    if (hdr->year >= 2000u && hdr->year <= 2099u &&
        hdr->month >= 1u && hdr->month <= 12u &&
        hdr->day >= 1u && hdr->day <= 31u) {
        rt_str_t dt;
        rs_init(&dt, exif->datetime, sizeof(exif->datetime));
        rs_put_u32_pad(&dt, hdr->year, 4u);
        rs_putc(&dt, ':');
        rs_put_u32_pad(&dt, hdr->month, 2u);
        rs_putc(&dt, ':');
        rs_put_u32_pad(&dt, hdr->day, 2u);
        rs_putc(&dt, ' ');
        rs_put_u32_pad(&dt, hdr->hour % 24u, 2u);
        rs_putc(&dt, ':');
        rs_put_u32_pad(&dt, hdr->minute % 60u, 2u);
        rs_putc(&dt, ':');
        rs_put_u32_pad(&dt, hdr->second % 60u, 2u);
        rt_copy_cstr(exif->dt_original, sizeof(exif->dt_original), exif->datetime, sizeof(exif->datetime));
        rt_copy_cstr(exif->dt_digitized, sizeof(exif->dt_digitized), exif->datetime, sizeof(exif->datetime));
    }

    if (hdr->iso > 0u) {
        exif->iso = (uint16_t)(hdr->iso > 65535u ? 65535u : hdr->iso);
        exif->has_iso = 1u;
    }
    if (hdr->shutter_num > 0u && hdr->shutter_den > 0u) {
        exif->exposure_time.num = hdr->shutter_num;
        exif->exposure_time.den = hdr->shutter_den;
        exif->exposure_time.present = 1u;
    }
    if (hdr->fnum_num > 0u && hdr->fnum_den > 0u) {
        exif->fnumber.num = hdr->fnum_num;
        exif->fnumber.den = hdr->fnum_den;
        exif->fnumber.present = 1u;
    }
    if (hdr->focal_mm_x10 > 0u) {
        exif->focal_length.num = hdr->focal_mm_x10;
        exif->focal_length.den = 10u;
        exif->focal_length.present = 1u;
    }
    if (hdr->focal_35mm > 0u) {
        exif->focal_35mm = hdr->focal_35mm;
        exif->has_focal_35mm = 1u;
    }
    if ((hdr->exif_flags & ME_DBL_RTEXIF_EV_VALID) != 0u) {
        exif->exp_bias.num = hdr->ev_bias_x10;
        exif->exp_bias.den = 10;
        exif->exp_bias.present = 1u;
    }
    if (hdr->exp_program > 0u) {
        exif->exposure_prog = hdr->exp_program;
        exif->has_exposure_prog = 1u;
    }
    if ((hdr->exif_flags & ME_DBL_RTEXIF_WB_VALID) != 0u) {
        exif->white_balance = hdr->wb_mode;
        exif->has_white_balance = 1u;
    }
    if (hdr->lens_name[0] != '\0') {
        rt_copy_cstr(exif->lens_model, sizeof(exif->lens_model),
                     hdr->lens_name, sizeof(hdr->lens_name));
    }

    /* ImageDescription (IFD0 0x010E): keep human-readable summary */
    rt_str_t desc;
    rs_init(&desc, exif->image_description, sizeof(exif->image_description));
    rs_puts(&desc, "RAW VIDEO ");
    const char *fmt_desc = "RAW16 ";
    if (hdr->raw_fmt == ME_DBL_RAW_FMT_RDC6) {
        fmt_desc = "RDC6 ";
    } else if (hdr->raw_fmt == ME_DBL_RAW_FMT_DNG12) {
        fmt_desc = "DNG12 ";
    }
    rs_puts(&desc, fmt_desc);
    rs_puts(&desc, resolve_res_name(hdr));
    rs_putc(&desc, ' ');
    rs_put_u32(&desc, hdr->active_w);
    rs_putc(&desc, 'x');
    rs_put_u32(&desc, hdr->active_h);
    rs_putc(&desc, ' ');
    format_fps_str(&desc, hdr->fps_num, hdr->fps_den);
    rs_putc(&desc, ' ');
    rs_put_u32(&desc, hdr->frames_written);
    rs_puts(&desc, "f ");
    rs_put_u32(&desc, hdr->frames_dropped);
    rs_puts(&desc, "drop ");
    format_clip_label(&desc, hdr);

    /* UserComment (ExifIFD 0x9286): strict machine-parseable OGRAWV1 link tag
     * (placed within first 2048 B of JPEG by me_dbl_exif_build_app1):
     *   - .SRAW: OGRAWV1|<raw_dir_rel>|S|<16-hex-lowercase-clip_uid>
     *   - .DNG:  OGRAWV1|<raw_dir_rel>|D|<dng_sig>
     * Falls back to human-readable description if link metadata is absent. */
    char dir_rel[33];
    rt_copy_cstr(dir_rel, sizeof(dir_rel), hdr->raw_dir_rel, sizeof(hdr->raw_dir_rel));
    int is_sraw = (hdr->raw_fmt == ME_DBL_RAW_FMT_RDC6 ||
                   hdr->raw_fmt == ME_DBL_RAW_FMT_RAW16_B2R);
    int wrote_link = 0;
    if (dir_rel[0] != '\0') {
        if (is_sraw && hdr->clip_uid != 0ULL) {
            rt_str_t uc;
            rs_init(&uc, exif->user_comment, sizeof(exif->user_comment));
            rs_puts(&uc, "OGRAWV1|");
            rs_puts(&uc, dir_rel);
            rs_puts(&uc, "|S|");
            rs_put_hex64_lower(&uc, hdr->clip_uid);
            wrote_link = 1;
        } else if (!is_sraw) {
            char dsig[25];
            rt_copy_cstr(dsig, sizeof(dsig), hdr->dng_sig, sizeof(hdr->dng_sig));
            if (dsig[0] != '\0') {
                rt_str_t uc;
                rs_init(&uc, exif->user_comment, sizeof(exif->user_comment));
                rs_puts(&uc, "OGRAWV1|");
                rs_puts(&uc, dir_rel);
                rs_puts(&uc, "|D|");
                rs_puts(&uc, dsig);
                wrote_link = 1;
            }
        }
    }
    if (!wrote_link) {
        rt_copy_cstr(exif->user_comment, sizeof(exif->user_comment),
                     exif->image_description, sizeof(exif->image_description));
    }
}

/* =========================================================================
 * Main Entry Point: `me_dbl_render_raw_thumb_file`
 * ========================================================================= */
int me_dbl_render_raw_thumb_file(const char *in_path,
                                 const char *out_path,
                                 uint8_t quality,
                                 uint32_t flags,
                                 me_dbl_raw_thumb_result_t *res) {
    if (!in_path || !out_path) return ME_DBL_ERR_BAD_REQ;
    if (quality == 0u) quality = ME_DBL_RAW_THUMB_DEFAULT_QUALITY;
    if (quality > 100u) quality = 100u;

    FILE *fp = fopen(in_path, "rb");
    if (!fp) return ME_DBL_ERR_IO;

    uint64_t fsize = rt_file_size64(fp);
    if (fsize < ME_DBL_RAW_THUMB_HDR_BYTES) {
        fclose(fp);
        return ME_DBL_ERR_TRUNCATED;
    }

    me_dbl_raw_thumb_hdr_t hdr;
    if (fread(&hdr, 1u, sizeof(hdr), fp) != sizeof(hdr)) {
        fclose(fp);
        return ME_DBL_ERR_IO;
    }

    if (hdr.magic != ME_DBL_RAW_THUMB_MAGIC || hdr.version != ME_DBL_RAW_THUMB_VERSION) {
        fclose(fp);
        return ME_DBL_ERR_BAD_MAGIC;
    }

    /* Validate geometry & stride */
    if (hdr.active_w < 2u || hdr.active_h < 2u ||
        (hdr.active_w & 1u) != 0u || (hdr.active_h & 1u) != 0u ||
        hdr.active_w > 16384u || hdr.active_h > 16384u ||
        (hdr.crop_x & 1u) != 0u ||
        hdr.canvas_w < hdr.active_w ||
        (uint32_t)hdr.crop_x + (uint32_t)hdr.active_w > (uint32_t)hdr.canvas_w ||
        hdr.sampled_tile_rows == 0u || hdr.sampled_tile_rows > 4096u ||
        hdr.tile_row_stride_bytes == 0u || hdr.tile_row_stride_bytes > 131072u) {
        fclose(fp);
        return ME_DBL_ERR_BAD_REQ;
    }

    uint32_t min_stride = 0u;
    switch (hdr.raw_fmt) {
        case ME_DBL_RAW_FMT_RDC6:
            if ((hdr.canvas_w % 64u) != 0u) {
                fclose(fp);
                return ME_DBL_ERR_BAD_REQ;
            }
            min_stride = (uint32_t)hdr.canvas_w * 2u;
            break;
        case ME_DBL_RAW_FMT_DNG12:
            if ((hdr.tile_row_stride_bytes & 1u) != 0u) {
                fclose(fp);
                return ME_DBL_ERR_BAD_REQ;
            }
            min_stride = ((uint32_t)hdr.crop_x + (uint32_t)hdr.active_w) * 3u;
            break;
        case ME_DBL_RAW_FMT_DNG16:
            if ((hdr.tile_row_stride_bytes & 1u) != 0u) {
                fclose(fp);
                return ME_DBL_ERR_BAD_REQ;
            }
            min_stride = ((uint32_t)hdr.crop_x + (uint32_t)hdr.active_w) * 4u;
            break;
        case ME_DBL_RAW_FMT_RAW16_B2R:
            if ((hdr.canvas_w & 1u) != 0u) {
                fclose(fp);
                return ME_DBL_ERR_BAD_REQ;
            }
            min_stride = ((uint32_t)hdr.crop_x + (uint32_t)hdr.active_w) * 4u;
            break;
        default:
            fclose(fp);
            return ME_DBL_ERR_BAD_MODE;
    }

    if (hdr.tile_row_stride_bytes < min_stride) {
        fclose(fp);
        return ME_DBL_ERR_BAD_REQ;
    }

    uint64_t need_bytes = (uint64_t)ME_DBL_RAW_THUMB_HDR_BYTES +
                          (uint64_t)hdr.sampled_tile_rows * (uint64_t)hdr.tile_row_stride_bytes;
    if (fsize < need_bytes) {
        fclose(fp);
        return ME_DBL_ERR_TRUNCATED;
    }

    /* Select output aspect: strict 16x16-aligned 1296x864 (3:2) vs 1280x720 (16:9) */
    const int is_3by2 = ((uint32_t)hdr.active_w * 100u < (uint32_t)hdr.active_h * 165u);
    const uint32_t out_w = is_3by2 ? 1296u : 1280u;
    const uint32_t out_h = is_3by2 ? 864u  : 720u;

    /* Determine black pedestal & linear scale into unified 0..65535 domain */
    uint32_t black = 0u;
    uint32_t scale_q16 = 65536u;
    if (hdr.raw_fmt == ME_DBL_RAW_FMT_RDC6) {
        black = hdr.black_level_override ? (uint32_t)hdr.black_level_override : 512u;
        scale_q16 = 65536u;
    } else if (hdr.raw_fmt == ME_DBL_RAW_FMT_DNG12) {
        uint32_t sh = hdr.bit_shift ? (uint32_t)hdr.bit_shift : 2u;
        if (sh > 12u) sh = 2u;
        black = hdr.black_level_override ? (uint32_t)hdr.black_level_override : (512u >> sh);
        uint32_t span = (4095u > black) ? (4095u - black) : 1u;
        scale_q16 = (uint32_t)(((uint64_t)65535u << 16) / span);
    } else {
        uint32_t sh = (hdr.bit_shift <= 12u) ? (uint32_t)hdr.bit_shift : 0u;
        black = hdr.black_level_override ? (uint32_t)hdr.black_level_override : (512u >> sh);
        scale_q16 = 65536u;
    }

    /* Cap vertical working strips at 480 rows to keep RAM tightly bounded */
    uint32_t in_rows = hdr.sampled_tile_rows;
    uint32_t used_rows = (in_rows > 480u) ? 480u : in_rows;
    uint32_t quad_w = (uint32_t)hdr.active_w >> 1;

    uint8_t  *strip_buf  = (uint8_t  *)malloc(hdr.tile_row_stride_bytes);
    uint16_t *quad_buf   = (uint16_t *)malloc((size_t)quad_w * 3u * sizeof(uint16_t));
    uint16_t *lin_strips = (uint16_t *)malloc((size_t)used_rows * (size_t)out_w * 3u * sizeof(uint16_t));
    uint32_t *hist       = (uint32_t *)calloc(4096u, sizeof(uint32_t));
    if (!strip_buf || !quad_buf || !lin_strips || !hist) {
        free(strip_buf);
        free(quad_buf);
        free(lin_strips);
        free(hist);
        fclose(fp);
        return ME_DBL_ERR_NOMEM;
    }

    uint16_t *qr = quad_buf;
    uint16_t *qg = quad_buf + quad_w;
    uint16_t *qb = quad_buf + quad_w * 2u;

    /* Pass 1: Read & decode sampled strips -> horizontally resampled 16-bit linear camera RGB */
    uint32_t row_stride = hdr.tile_row_stride_bytes >> 1;
    uint32_t y_hist_lo = used_rows / 10u;
    uint32_t y_hist_hi = used_rows - y_hist_lo;
    if (y_hist_hi <= y_hist_lo) {
        y_hist_lo = 0u;
        y_hist_hi = used_rows;
    }
    uint64_t hist_total = 0u;

    int rc = ME_DBL_OK;
    for (uint32_t r = 0u; r < used_rows; ++r) {
        if (used_rows < in_rows) {
            uint32_t src_r = (used_rows > 1u)
                ? (uint32_t)(((uint64_t)r * (uint64_t)(in_rows - 1u)) / (uint64_t)(used_rows - 1u))
                : 0u;
            uint64_t off = (uint64_t)ME_DBL_RAW_THUMB_HDR_BYTES +
                           (uint64_t)src_r * (uint64_t)hdr.tile_row_stride_bytes;
            if (rt_seek64(fp, off) != 0) {
                rc = ME_DBL_ERR_IO;
                break;
            }
        }
        if (fread(strip_buf, 1u, hdr.tile_row_stride_bytes, fp) != hdr.tile_row_stride_bytes) {
            rc = ME_DBL_ERR_TRUNCATED;
            break;
        }

        if (hdr.raw_fmt == ME_DBL_RAW_FMT_RDC6) {
            decode_strip_rdc6(strip_buf, hdr.crop_x, hdr.active_w, black, qr, qg, qb);
        } else if (hdr.raw_fmt == ME_DBL_RAW_FMT_DNG12) {
            decode_strip_dng12(strip_buf, row_stride, hdr.crop_x, hdr.active_w, black, scale_q16, qr, qg, qb);
        } else if (hdr.raw_fmt == ME_DBL_RAW_FMT_DNG16) {
            decode_strip_dng16(strip_buf, row_stride, hdr.crop_x, hdr.active_w, black, scale_q16, qr, qg, qb);
        } else {
            decode_strip_raw16_b2r(strip_buf, hdr.crop_x, hdr.active_w, black, scale_q16, qr, qg, qb);
        }

        uint16_t *dst_row = lin_strips + (size_t)r * (size_t)out_w * 3u;
        resample_row_h(qr, qg, qb, quad_w, dst_row, out_w);

        if (r >= y_hist_lo && r < y_hist_hi) {
            for (uint32_t x = 0u; x < out_w; x += 2u) {
                uint32_t rv = dst_row[x * 3u + 0u];
                uint32_t gv = dst_row[x * 3u + 1u];
                uint32_t bv = dst_row[x * 3u + 2u];
                uint32_t y_lin = (rv + (gv << 1) + bv) >> 2;
                uint32_t bin = y_lin >> 4;
                if (bin > 4095u) bin = 4095u;
                hist[bin]++;
                hist_total++;
            }
        }
    }

    fclose(fp);
    free(strip_buf);
    free(quad_buf);

    if (rc != ME_DBL_OK) {
        free(lin_strips);
        free(hist);
        return rc;
    }

    /* Compute bounded auto-exposure gain (Q12: 4096 == 1.0x full-scale) */
    uint32_t p50 = 1024u, p98 = 16384u;
    if (hist_total > 0u) {
        uint64_t t50 = (hist_total * 50ULL) / 100ULL;
        uint64_t t98 = (hist_total * 98ULL) / 100ULL;
        uint64_t acc = 0u;
        int got50 = 0, got98 = 0;
        for (uint32_t b = 0u; b < 4096u; ++b) {
            acc += hist[b];
            if (!got50 && acc >= t50) { p50 = b * 16u + 8u; got50 = 1; }
            if (!got98 && acc >= t98) { p98 = b * 16u + 8u; got98 = 1; break; }
        }
    }
    free(hist);

    uint32_t gain_q12 = 4096u;
    if (p98 < 256u) {
        /* Near-black frame (e.g. lens cap): avoid boosting sensor noise to mid-grey */
        gain_q12 = 16384u;
    } else {
        uint32_t p50_safe = (p50 > 64u) ? p50 : 64u;
        uint64_t g_mid = (737ULL << 16) / (uint64_t)p50_safe;   /* target p50 -> 0.18 linear */
        uint64_t g_hi  = (3604ULL << 16) / (uint64_t)p98;       /* target p98 -> 0.88 linear */
        uint64_t g_lo  = (g_hi * 65ULL) / 100ULL;
        uint64_t g_cap = (g_hi * 125ULL) / 100ULL;
        uint64_t g = g_mid;
        if (g < g_lo) g = g_lo;
        if (g > g_cap) g = g_cap;
        uint64_t max_gain = (hdr.raw_fmt == ME_DBL_RAW_FMT_DNG12) ? 24576ULL : 65536ULL;
        if (g < 2048ULL) g = 2048ULL;
        if (g > max_gain) g = max_gain;
        gain_q12 = (uint32_t)g;
    }

    /* Pass 2: Vertical bilinear resample + A7M4 D65 ColorMatrix + Auto-Exposure + sRGB LUT */
    size_t out_rgb_bytes = (size_t)out_w * (size_t)out_h * 3u;
    uint8_t *out_rgb = (uint8_t *)malloc(out_rgb_bytes);
    if (!out_rgb) {
        free(lin_strips);
        return ME_DBL_ERR_NOMEM;
    }

    size_t peak_bytes = (size_t)used_rows * (size_t)out_w * 3u * sizeof(uint16_t) + out_rgb_bytes;

    const int32_t m00 = k_a7m4_cam_to_srgb_q12[0];
    const int32_t m01 = k_a7m4_cam_to_srgb_q12[1];
    const int32_t m02 = k_a7m4_cam_to_srgb_q12[2];
    const int32_t m10 = k_a7m4_cam_to_srgb_q12[3];
    const int32_t m11 = k_a7m4_cam_to_srgb_q12[4];
    const int32_t m12 = k_a7m4_cam_to_srgb_q12[5];
    const int32_t m20 = k_a7m4_cam_to_srgb_q12[6];
    const int32_t m21 = k_a7m4_cam_to_srgb_q12[7];
    const int32_t m22 = k_a7m4_cam_to_srgb_q12[8];

    uint32_t y_denom = (out_h > 1u) ? (out_h - 1u) : 1u;
    for (uint32_t y = 0u; y < out_h; ++y) {
        uint32_t s0 = 0u, s1 = 0u, wy1 = 0u, wy0 = 4096u;
        if (used_rows > 1u) {
            uint64_t pos_q12 = ((uint64_t)y * (uint64_t)(used_rows - 1u) << 12) / y_denom;
            s0 = (uint32_t)(pos_q12 >> 12);
            wy1 = (uint32_t)(pos_q12 & 0xFFFu);
            if (s0 + 1u >= used_rows) {
                s0 = used_rows - 1u;
                s1 = s0;
                wy1 = 0u;
                wy0 = 4096u;
            } else {
                s1 = s0 + 1u;
                wy0 = 4096u - wy1;
            }
        }

        const uint16_t *row_a = lin_strips + (size_t)s0 * (size_t)out_w * 3u;
        const uint16_t *row_b = lin_strips + (size_t)s1 * (size_t)out_w * 3u;
        uint8_t *dst = out_rgb + (size_t)y * (size_t)out_w * 3u;

        for (uint32_t x = 0u; x < out_w; ++x) {
            size_t idx = (size_t)x * 3u;
            int32_t rc_cam = (int32_t)(((uint32_t)row_a[idx + 0u] * wy0 +
                                        (uint32_t)row_b[idx + 0u] * wy1 + 2048u) >> 12);
            int32_t gc_cam = (int32_t)(((uint32_t)row_a[idx + 1u] * wy0 +
                                        (uint32_t)row_b[idx + 1u] * wy1 + 2048u) >> 12);
            int32_t bc_cam = (int32_t)(((uint32_t)row_a[idx + 2u] * wy0 +
                                        (uint32_t)row_b[idx + 2u] * wy1 + 2048u) >> 12);

            int32_t sr = (m00 * rc_cam + m01 * gc_cam + m02 * bc_cam + 2048) >> 12;
            int32_t sg = (m10 * rc_cam + m11 * gc_cam + m12 * bc_cam + 2048) >> 12;
            int32_t sb = (m20 * rc_cam + m21 * gc_cam + m22 * bc_cam + 2048) >> 12;

            int32_t xr = (sr > 0) ? (int32_t)(((int64_t)sr * (int64_t)gain_q12) >> 16) : 0;
            int32_t xg = (sg > 0) ? (int32_t)(((int64_t)sg * (int64_t)gain_q12) >> 16) : 0;
            int32_t xb = (sb > 0) ? (int32_t)(((int64_t)sb * (int64_t)gain_q12) >> 16) : 0;

            dst[idx + 0u] = srgb_from_q12(xr);
            dst[idx + 1u] = srgb_from_q12(xg);
            dst[idx + 2u] = srgb_from_q12(xb);
        }
    }

    free(lin_strips);

    /* Pass 3: Render unobstructed left-side floating glass HUD metadata card */
    if ((flags & ME_DBL_RTFLAG_NO_HUD) == 0u) {
        render_hud_overlay(out_rgb, out_w, out_h, &hdr);
    }

    /* Pass 4: Build EXIF APP1 + encode Baseline NEON JPEG + 160x120 IFD1 thumbnail */
    me_dbl_exif_info_t exif;
    build_raw_thumb_exif(&hdr, &exif);

    me_dbl_encode_result_t eres;
    memset(&eres, 0, sizeof(eres));
    rc = me_dbl_jenc_write_rgb_file(out_rgb, out_w, out_h, out_w * 3u,
                                    out_path, quality, flags, &exif, &eres);
    free(out_rgb);
    me_dbl_exif_free(&exif);

    if (rc == ME_DBL_OK && res) {
        uint32_t render_kb = (uint32_t)((peak_bytes + 1023u) / 1024u);
        uint32_t enc_kb = (uint32_t)((out_rgb_bytes + 1023u) / 1024u) + eres.peak_mem_kb;
        res->out_bytes = eres.out_bytes;
        res->width = eres.width;
        res->height = eres.height;
        res->resp_flags = eres.resp_flags;
        res->peak_mem_kb = (render_kb > enc_kb) ? render_kb : enc_kb;
    }

    return rc;
}
