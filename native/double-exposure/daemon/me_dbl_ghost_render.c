/*
 * me_dbl_ghost_render.c — 3-Tier Fast Ghost Renderer + Area-Average Box Scaler + Bayer RGBA4444
 */
#if !defined(_WIN32) && !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L
#endif
#include "me_dbl_ghost_render.h"
#include "me_dbl_exif.h"
#include "me_dbl_jpeg.h"
#include "../me_dbl_proto.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Canonical 4x4 Bayer ordered dithering matrix (0..15) */
static const uint8_t k_bayer4x4[4][4] = {
    {  0,  8,  2, 10 },
    { 12,  4, 14,  6 },
    {  3, 11,  1,  9 },
    { 15,  7, 13,  5 }
};

static uint64_t get_file_size64(FILE *fp) {
#if defined(_WIN32)
    if (_fseeki64(fp, 0, SEEK_END) != 0) return 0;
    long long sz = _ftelli64(fp);
    _fseeki64(fp, 0, SEEK_SET);
    return sz > 0 ? (uint64_t)sz : 0;
#else
    if (fseeko(fp, 0, SEEK_END) != 0) return 0;
    off_t sz = ftello(fp);
    fseeko(fp, 0, SEEK_SET);
    return sz > 0 ? (uint64_t)sz : 0;
#endif
}

/* =========================================================================
 * EXIF Orientation 1..8 Transform on RGB24 Buffer
 * ========================================================================= */
int me_dbl_apply_exif_orient_rgb(const uint8_t *src, uint32_t w, uint32_t h,
                                 uint8_t orient,
                                 uint8_t **out_rgb, uint32_t *out_w, uint32_t *out_h) {
    if (!src || !out_rgb || !out_w || !out_h || w == 0u || h == 0u) return ME_DBL_ERR_BAD_REQ;
    if (orient < 1u || orient > 8u) orient = 1u;

    uint32_t dw = (orient >= 5u) ? h : w;
    uint32_t dh = (orient >= 5u) ? w : h;
    uint8_t *dst = (uint8_t *)malloc((size_t)dw * (size_t)dh * 3u);
    if (!dst) return ME_DBL_ERR_NOMEM;

    if (orient == 1u) {
        memcpy(dst, src, (size_t)w * (size_t)h * 3u);
    } else {
        for (uint32_t dy = 0; dy < dh; ++dy) {
            uint8_t *drow = dst + (size_t)dy * dw * 3u;
            for (uint32_t dx = 0; dx < dw; ++dx) {
                uint32_t sx = 0, sy = 0;
                switch (orient) {
                    case 2u: /* Flip horizontal */
                        sx = w - 1u - dx; sy = dy; break;
                    case 3u: /* Rotate 180 */
                        sx = w - 1u - dx; sy = h - 1u - dy; break;
                    case 4u: /* Flip vertical */
                        sx = dx; sy = h - 1u - dy; break;
                    case 5u: /* Transpose (mirror + rot 270) */
                        sx = dy; sy = dx; break;
                    case 6u: /* Rotate 90 CW */
                        sx = dy; sy = h - 1u - dx; break;
                    case 7u: /* Transverse (mirror + rot 90) */
                        sx = w - 1u - dy; sy = h - 1u - dx; break;
                    case 8u: /* Rotate 90 CCW */
                        sx = w - 1u - dy; sy = dx; break;
                    default:
                        sx = dx; sy = dy; break;
                }
                const uint8_t *sp = src + ((size_t)sy * w + sx) * 3u;
                drow[dx * 3u + 0u] = sp[0];
                drow[dx * 3u + 1u] = sp[1];
                drow[dx * 3u + 2u] = sp[2];
            }
        }
    }

    *out_rgb = dst;
    *out_w = dw;
    *out_h = dh;
    return ME_DBL_OK;
}

/* =========================================================================
 * Exact Separable Fractional Area-Average (Box) Streaming Scaler
 *
 * Uses exact integer interval overlap:
 *   - Source crop rect: [crop_x0..crop_x0+crop_w), [crop_y0..crop_y0+crop_h)
 *   - Output rect:      dst_w x dst_h (<= 640x640)
 * Peak working RAM: ~24 KiB regardless of source resolution (even 7008x4672!).
 * ========================================================================= */
#define BOX_MAX_DST_W 640u

typedef struct box_scaler {
    uint32_t crop_x0, crop_y0;
    uint32_t crop_w, crop_h;
    uint32_t dst_w, dst_h;
    uint32_t cur_dy;
    uint64_t h_recip; /* ceil(2^(64 + h_sh) / crop_w) - 1? exact mul_hi reciprocal */
    uint32_t h_sh;
    uint64_t v_recip;
    uint32_t v_sh;
    uint32_t row_q8[BOX_MAX_DST_W * 3u];
    uint64_t v_acc[BOX_MAX_DST_W * 3u];
    uint8_t *out_rgb;
    uint32_t out_stride;
} box_scaler_t;

static void box_compute_recip(uint64_t d, uint64_t *out_recip, uint32_t *out_sh) {
    /* Exact 0-LSB unsigned division by d via 64x64->128 mul_hi (single umulh on AArch64,
     * 0 __udivti3 library calls):
     * For non-power-of-2 d, choose sh = ceil(log2(d)) >= 2 so 2^(sh-1) < d < 2^sh.
     * Then recip = ceil(2^(63 + sh) / d) lies strictly in (2^63, 2^64).
     * For any num < 2^40, floor((num * recip) / 2^(63 + sh)) == floor(num / d) bit-exact! */
    uint32_t sh = 0u;
    while ((1ULL << sh) < d) sh++;
    *out_sh = sh;
    if ((1ULL << sh) == d) {
        *out_recip = 0ULL; /* exact power-of-2: pure shift >> sh */
        return;
    }
    /* Compute floor(2^(63 + sh) / d) + 1 via exact 64-step shift-subtract (runs once per image) */
    uint64_t q = 0ULL;
    uint64_t rem = 1ULL << (sh - 1u); /* start from 2^(sh-1) < d, shift left 64 times -> 2^(63+sh) */
    for (int bit = 63; bit >= 0; --bit) {
        rem <<= 1;
        if (rem >= d) {
            rem -= d;
            q |= (1ULL << bit);
        }
    }
    if (rem != 0ULL) q++;
    *out_recip = q;
}

#if defined(__SIZEOF_INT128__)
__extension__ typedef unsigned __int128 me_u128_t;
#endif

static inline uint64_t box_div_fast(uint64_t num, uint64_t d, uint64_t recip, uint32_t sh) {
#if defined(__SIZEOF_INT128__)
    (void)d;
    if (recip == 0ULL) return num >> sh;
    me_u128_t prod = (me_u128_t)num * recip;
    return ((uint64_t)(prod >> 64)) >> (sh - 1u);
#else
    (void)recip; (void)sh;
    return num / d;
#endif
}

static void box_scaler_init(box_scaler_t *bs,
                            uint32_t crop_x0, uint32_t crop_y0,
                            uint32_t crop_w, uint32_t crop_h,
                            uint32_t dst_w, uint32_t dst_h,
                            uint8_t *out_rgb, uint32_t out_stride) {
    memset(bs, 0, sizeof(*bs));
    bs->crop_x0 = crop_x0;
    bs->crop_y0 = crop_y0;
    bs->crop_w = crop_w;
    bs->crop_h = crop_h;
    bs->dst_w = dst_w;
    bs->dst_h = dst_h;
    bs->out_rgb = out_rgb;
    bs->out_stride = out_stride;
    box_compute_recip((uint64_t)crop_w, &bs->h_recip, &bs->h_sh);
    box_compute_recip((uint64_t)crop_h * 256ULL, &bs->v_recip, &bs->v_sh);
}

static void box_scaler_horiz_row(box_scaler_t *bs, const uint8_t *src_row) {
    const uint32_t sw = bs->crop_w;
    const uint32_t dw = bs->dst_w;
    const uint8_t *sptr = src_row + (size_t)bs->crop_x0 * 3u;
    const uint64_t half_sw = (uint64_t)sw >> 1;

    uint32_t sx = 0;
    uint64_t sx0 = 0;
    uint64_t sx1 = (uint64_t)dw;

    for (uint32_t dx = 0; dx < dw; ++dx) {
        uint64_t dx0 = (uint64_t)dx * sw;
        uint64_t dx1 = dx0 + sw;

        while (sx1 <= dx0 && sx + 1u < sw) {
            sx++;
            sx0 = sx1;
            sx1 += dw;
        }

        uint64_t r = 0, g = 0, b = 0;
        uint32_t cur_sx = sx;
        uint64_t cur_s0 = sx0;
        uint64_t cur_s1 = sx1;

        while (cur_s0 < dx1 && cur_sx < sw) {
            uint64_t lo = cur_s0 > dx0 ? cur_s0 : dx0;
            uint64_t hi = cur_s1 < dx1 ? cur_s1 : dx1;
            uint64_t w = hi - lo;
            const uint8_t *p = sptr + (size_t)cur_sx * 3u;
            r += (uint64_t)p[0] * w;
            g += (uint64_t)p[1] * w;
            b += (uint64_t)p[2] * w;
            if (cur_s1 <= dx1) {
                cur_sx++;
                cur_s0 = cur_s1;
                cur_s1 += dw;
            } else {
                break;
            }
        }
        /* Advance outer sx if fully past dx1 */
        if (cur_sx > sx && cur_s0 <= dx1) {
            sx = cur_sx;
            sx0 = cur_s0;
            sx1 = cur_s1;
        }

        bs->row_q8[dx * 3u + 0u] = (uint32_t)box_div_fast(r * 256ULL + half_sw, sw, bs->h_recip, bs->h_sh);
        bs->row_q8[dx * 3u + 1u] = (uint32_t)box_div_fast(g * 256ULL + half_sw, sw, bs->h_recip, bs->h_sh);
        bs->row_q8[dx * 3u + 2u] = (uint32_t)box_div_fast(b * 256ULL + half_sw, sw, bs->h_recip, bs->h_sh);
    }
}

static void box_scaler_feed_row(box_scaler_t *bs, uint32_t src_y, const uint8_t *src_row) {
    if (src_y < bs->crop_y0 || src_y >= bs->crop_y0 + bs->crop_h) return;
    uint32_t sy = src_y - bs->crop_y0;
    uint64_t sy0 = (uint64_t)sy * bs->dst_h;
    uint64_t sy1 = sy0 + bs->dst_h;

    box_scaler_horiz_row(bs, src_row);

    const uint32_t nvals = bs->dst_w * 3u;
    const uint64_t sh = (uint64_t)bs->crop_h;
    const uint64_t denom = sh * 256ULL;
    const uint64_t half_d = denom >> 1;

    while (bs->cur_dy < bs->dst_h) {
        uint64_t dy0 = (uint64_t)bs->cur_dy * sh;
        uint64_t dy1 = dy0 + sh;
        if (dy0 >= sy1) break;

        uint64_t lo = sy0 > dy0 ? sy0 : dy0;
        uint64_t hi = sy1 < dy1 ? sy1 : dy1;
        uint64_t wy = hi - lo;

        for (uint32_t k = 0; k < nvals; ++k) {
            bs->v_acc[k] += (uint64_t)bs->row_q8[k] * wy;
        }

        if (sy1 >= dy1) {
            uint8_t *dst_row = bs->out_rgb + (size_t)bs->cur_dy * bs->out_stride;
            for (uint32_t k = 0; k < nvals; ++k) {
                uint64_t v = box_div_fast(bs->v_acc[k] + half_d, denom, bs->v_recip, bs->v_sh);
                dst_row[k] = (uint8_t)(v > 255ULL ? 255u : v);
                bs->v_acc[k] = 0ULL;
            }
            bs->cur_dy++;
        } else {
            break;
        }
    }
}

/* Compute source crop & destination rect inside (canvas_w, canvas_h) for mapping mode */
static void compute_map_rects(uint32_t src_w, uint32_t src_h,
                              uint32_t canvas_w, uint32_t canvas_h,
                              uint32_t map_mode,
                              uint32_t *cx0, uint32_t *cy0, uint32_t *cw, uint32_t *ch,
                              uint32_t *dx0, uint32_t *dy0, uint32_t *dw, uint32_t *dh) {
    *cx0 = 0; *cy0 = 0; *cw = src_w; *ch = src_h;
    *dx0 = 0; *dy0 = 0; *dw = canvas_w; *dh = canvas_h;

    if (map_mode == ME_DBL_GFLAG_MAP_LETTERBOX) {
        /* Fit inside physical 3:2 panel (mapped to canvas_w x canvas_h) */
        /* For physical 3:2 aspect: container aspect = 3/2 (or 2/3 if canvas_w < canvas_h) */
        uint64_t ref_num = (canvas_w >= canvas_h) ? 3ULL : 2ULL;
        uint64_t ref_den = (canvas_w >= canvas_h) ? 2ULL : 3ULL;
        if ((uint64_t)src_w * ref_den > (uint64_t)src_h * ref_num) {
            /* Wider than container: letterbox vertically */
            uint32_t nh = (uint32_t)(((uint64_t)canvas_h * src_h * ref_num + ((uint64_t)src_w * ref_den / 2ULL))
                                     / ((uint64_t)src_w * ref_den));
            if (nh < 1u) nh = 1u;
            if (nh > canvas_h) nh = canvas_h;
            *dh = nh;
            *dy0 = (canvas_h - nh) / 2u;
        } else if ((uint64_t)src_w * ref_den < (uint64_t)src_h * ref_num) {
            /* Taller than container: pillarbox horizontally */
            uint32_t nw = (uint32_t)(((uint64_t)canvas_w * src_w * ref_den + ((uint64_t)src_h * ref_num / 2ULL))
                                     / ((uint64_t)src_h * ref_num));
            if (nw < 1u) nw = 1u;
            if (nw > canvas_w) nw = canvas_w;
            *dw = nw;
            *dx0 = (canvas_w - nw) / 2u;
        }
    } else if (map_mode == ME_DBL_GFLAG_MAP_CROP) {
        /* Center-crop source to exact canvas_w:canvas_h (4:3) */
        if ((uint64_t)src_w * canvas_h > (uint64_t)src_h * canvas_w) {
            uint32_t nw = (uint32_t)(((uint64_t)src_h * canvas_w) / canvas_h);
            if (nw < 1u) nw = 1u;
            if (nw > src_w) nw = src_w;
            *cw = nw;
            *cx0 = (src_w - nw) / 2u;
        } else if ((uint64_t)src_w * canvas_h < (uint64_t)src_h * canvas_w) {
            uint32_t nh = (uint32_t)(((uint64_t)src_w * canvas_h) / canvas_w);
            if (nh < 1u) nh = 1u;
            if (nh > src_h) nh = src_h;
            *ch = nh;
            *cy0 = (src_h - nh) / 2u;
        }
    }
}

/* Stream-decode an opened me_dbl_jdec_t directly into a pre-allocated RGB24 canvas */
static int stream_decode_into_canvas(me_dbl_jdec_t *dec,
                                     uint32_t canvas_w, uint32_t canvas_h,
                                     uint32_t map_mode,
                                     uint8_t *canvas_rgb,
                                     uint32_t *out_dx0, uint32_t *out_dy0,
                                     uint32_t *out_dw, uint32_t *out_dh,
                                     size_t *out_work_bytes) {
    uint32_t cx0, cy0, cw, ch, dx0, dy0, dw, dh;
    compute_map_rects(dec->width, dec->height, canvas_w, canvas_h, map_mode,
                      &cx0, &cy0, &cw, &ch, &dx0, &dy0, &dw, &dh);

    memset(canvas_rgb, 0, (size_t)canvas_w * (size_t)canvas_h * 3u);
    if (out_dx0) *out_dx0 = dx0;
    if (out_dy0) *out_dy0 = dy0;
    if (out_dw)  *out_dw  = dw;
    if (out_dh)  *out_dh  = dh;

    uint32_t stride = (uint32_t)dec->width * 3u;
    size_t strip_bytes = (size_t)dec->mcu_h * (size_t)stride;
    uint8_t *strip = (uint8_t *)malloc(strip_bytes);
    box_scaler_t *bs = (box_scaler_t *)malloc(sizeof(box_scaler_t));
    if (!strip || !bs) {
        free(strip);
        free(bs);
        return ME_DBL_ERR_NOMEM;
    }

    box_scaler_init(bs, cx0, cy0, cw, ch, dw, dh,
                    canvas_rgb + ((size_t)dy0 * canvas_w + dx0) * 3u,
                    canvas_w * 3u);

    uint32_t y = 0;
    int rc = ME_DBL_OK;
    while (dec->cur_mcu_row < dec->mcu_rows) {
        uint32_t got = 0;
        rc = me_dbl_jdec_read_mcu_row(dec, strip, stride, &got);
        if (rc != ME_DBL_OK) break;
        for (uint32_t r = 0; r < got; ++r) {
            box_scaler_feed_row(bs, y + r, strip + (size_t)r * stride);
        }
        y += got;
    }

    if (rc == ME_DBL_OK) {
        rc = me_dbl_jdec_finish(dec);
    }

    if (out_work_bytes) {
        *out_work_bytes = sizeof(*dec) + ME_DBL_JDEC_IO_BUF_SIZE + strip_bytes + sizeof(box_scaler_t);
    }
    free(strip);
    free(bs);
    return rc;
}

/* Stream-decode an opened preview me_dbl_jdec_t via 4x4 luma / 2x2 chroma half-IDCT
 * directly into the box scaler (e.g. Sony 1616x1080 MPF -> 808x540 -> 640x480 RGBA4444). */
static int stream_decode_half_into_canvas(me_dbl_jdec_t *dec,
                                          uint32_t canvas_w, uint32_t canvas_h,
                                          uint32_t map_mode,
                                          uint8_t *canvas_rgb,
                                          uint32_t *out_dx0, uint32_t *out_dy0,
                                          uint32_t *out_dw, uint32_t *out_dh,
                                          size_t *out_work_bytes) {
    uint32_t half_w = ((uint32_t)dec->width + 1u) >> 1;
    uint32_t half_h = ((uint32_t)dec->height + 1u) >> 1;
    uint32_t hmcu_h = (uint32_t)dec->max_v * 4u;

    uint32_t cx0, cy0, cw, ch, dx0, dy0, dw, dh;
    compute_map_rects(half_w, half_h, canvas_w, canvas_h, map_mode,
                      &cx0, &cy0, &cw, &ch, &dx0, &dy0, &dw, &dh);

    memset(canvas_rgb, 0, (size_t)canvas_w * (size_t)canvas_h * 3u);
    if (out_dx0) *out_dx0 = dx0;
    if (out_dy0) *out_dy0 = dy0;
    if (out_dw)  *out_dw  = dw;
    if (out_dh)  *out_dh  = dh;

    uint32_t stride = half_w * 3u;
    size_t strip_bytes = (size_t)hmcu_h * (size_t)stride;
    uint8_t *strip = (uint8_t *)malloc(strip_bytes);
    box_scaler_t *bs = (box_scaler_t *)malloc(sizeof(box_scaler_t));
    if (!strip || !bs) {
        free(strip);
        free(bs);
        return ME_DBL_ERR_NOMEM;
    }

    box_scaler_init(bs, cx0, cy0, cw, ch, dw, dh,
                    canvas_rgb + ((size_t)dy0 * canvas_w + dx0) * 3u,
                    canvas_w * 3u);

    uint32_t y = 0;
    int rc = ME_DBL_OK;
    while (dec->cur_mcu_row < dec->mcu_rows) {
        uint32_t got = 0;
        rc = me_dbl_jdec_read_mcu_row_half(dec, strip, stride, &got);
        if (rc != ME_DBL_OK) break;
        for (uint32_t r = 0; r < got; ++r) {
            box_scaler_feed_row(bs, y + r, strip + (size_t)r * stride);
        }
        y += got;
    }

    if (rc == ME_DBL_OK) {
        rc = me_dbl_jdec_finish(dec);
    }

    if (out_work_bytes) {
        *out_work_bytes = sizeof(*dec) + ME_DBL_JDEC_IO_BUF_SIZE + strip_bytes + sizeof(box_scaler_t);
    }
    free(strip);
    free(bs);
    return rc;
}

static int scale_rgb_mem_into_canvas(const uint8_t *src_rgb, uint32_t src_w, uint32_t src_h,
                                     uint32_t canvas_w, uint32_t canvas_h,
                                     uint32_t map_mode,
                                     uint8_t *canvas_rgb,
                                     uint32_t *out_dx0, uint32_t *out_dy0,
                                     uint32_t *out_dw, uint32_t *out_dh) {
    uint32_t cx0, cy0, cw, ch, dx0, dy0, dw, dh;
    compute_map_rects(src_w, src_h, canvas_w, canvas_h, map_mode,
                      &cx0, &cy0, &cw, &ch, &dx0, &dy0, &dw, &dh);
    memset(canvas_rgb, 0, (size_t)canvas_w * (size_t)canvas_h * 3u);
    if (out_dx0) *out_dx0 = dx0;
    if (out_dy0) *out_dy0 = dy0;
    if (out_dw)  *out_dw  = dw;
    if (out_dh)  *out_dh  = dh;

    box_scaler_t *bs = (box_scaler_t *)malloc(sizeof(box_scaler_t));
    if (!bs) return ME_DBL_ERR_NOMEM;
    box_scaler_init(bs, cx0, cy0, cw, ch, dw, dh,
                    canvas_rgb + ((size_t)dy0 * canvas_w + dx0) * 3u,
                    canvas_w * 3u);
    uint32_t stride = src_w * 3u;
    for (uint32_t y = 0; y < src_h; ++y) {
        box_scaler_feed_row(bs, y, src_rgb + (size_t)y * stride);
    }
    free(bs);
    return ME_DBL_OK;
}

/* =========================================================================
 * 4x4 Bayer Ordered Dither -> LE uint16_t RGBA4444 (0xRGBA)
 *
 * Exact integer form of:
 *   q4 = clamp(floor((ch + (bayer[y&3][x&3] - 7.5)/16.0 * 17.0 + 8.5) / 17.0), 0, 15)
 * Multiply numerator & denominator by 32:
 *   num = ch*32 + (2*bayer - 15)*17 + 272
 *   q4  = clamp(num / 544, 0, 15)
 * ========================================================================= */
static inline uint16_t dither_rgba4444_px(uint8_t r, uint8_t g, uint8_t b,
                                          uint8_t alpha, uint32_t x, uint32_t y,
                                          int use_dither) {
    int32_t r4, g4, b4;
    if (use_dither) {
        int32_t bias = ((int32_t)k_bayer4x4[y & 3u][x & 3u] * 2 - 15) * 17 + 272;
        r4 = ((int32_t)r * 32 + bias) / 544;
        g4 = ((int32_t)g * 32 + bias) / 544;
        b4 = ((int32_t)b * 32 + bias) / 544;
    } else {
        r4 = ((int32_t)r * 15 + 127) / 255;
        g4 = ((int32_t)g * 15 + 127) / 255;
        b4 = ((int32_t)b * 15 + 127) / 255;
    }
    if (r4 < 0) r4 = 0; else if (r4 > 15) r4 = 15;
    if (g4 < 0) g4 = 0; else if (g4 > 15) g4 = 15;
    if (b4 < 0) b4 = 0; else if (b4 > 15) b4 = 15;
    return (uint16_t)(((uint32_t)r4 << 12) | ((uint32_t)g4 << 8) |
                      ((uint32_t)b4 << 4)  | ((uint32_t)alpha & 0xFu));
}

static inline int is_land_hud_band(uint32_t x, uint32_t y) {
    /* Verified A7M4 scr0132_0001 Landscape HUD bands (#7) */
    return (y < 78u || y >= 367u || x < 78u || x >= 566u);
}

static inline int is_port_hud_band(uint32_t u, uint32_t v) {
    /* Verified A7M4 scr0132_0001 Portrait HUD bands (#7) */
    return (v < 76u || v >= 541u || u < 79u || u >= 403u);
}

/* =========================================================================
 * Public: 3-Tier Fast Ghost Render -> `/tmp_wbshd/me_dbl_ghost.bin`
 * ========================================================================= */
int me_dbl_render_ghost_file(const char *in_jpg_path,
                             const char *out_ghost_bin_path,
                             uint8_t alpha,
                             uint32_t flags,
                             uint32_t generation,
                             me_dbl_ghost_result_t *res) {
    if (res) memset(res, 0, sizeof(*res));
    if (!in_jpg_path || !out_ghost_bin_path) return ME_DBL_ERR_BAD_REQ;
    if (alpha == 0u) alpha = ME_DBL_GHOST_ALPHA_DEFAULT;
    if (alpha > 15u) alpha = 15u;

    uint32_t map_mode = flags & ME_DBL_GFLAG_MAP_MASK;
    int apply_exif = ((flags & ME_DBL_GFLAG_APPLY_EXIF_ORIENT) != 0u);
    int use_dither = ((flags & ME_DBL_GFLAG_NO_DITHER) == 0u);
    int hud_cutout = ((flags & ME_DBL_GFLAG_HUD_CUTOUT) != 0u);
    int force_full = ((flags & ME_DBL_GFLAG_FORCE_FULL) != 0u);

    /* 1. Scan EXIF / MPF metadata */
    me_dbl_exif_info_t exif;
    me_dbl_exif_init(&exif);
    int rc = me_dbl_exif_scan_file(in_jpg_path, &exif);
    if (rc != ME_DBL_OK) {
        me_dbl_exif_free(&exif);
        return rc;
    }

    uint8_t orient = (exif.orientation >= 1u && exif.orientation <= 8u) ? exif.orientation : 1u;
    /* If applying EXIF 5..8 (which swaps W/H), decode-scale directly into 480x640 then orient -> 640x480 */
    uint32_t pre_w = (apply_exif && orient >= 5u) ? ME_DBL_GHOST_H : ME_DBL_GHOST_W;
    uint32_t pre_h = (apply_exif && orient >= 5u) ? ME_DBL_GHOST_W : ME_DBL_GHOST_H;

    uint8_t *pre_rgb = (uint8_t *)malloc((size_t)ME_DBL_GHOST_W * (size_t)ME_DBL_GHOST_H * 3u);
    if (!pre_rgb) {
        me_dbl_exif_free(&exif);
        return ME_DBL_ERR_NOMEM;
    }

    uint32_t act_x0 = 0, act_y0 = 0, act_w = pre_w, act_h = pre_h;
    uint16_t src_w = 0, src_h = 0;
    uint8_t tier_used = 0;
    size_t work_peak = (size_t)ME_DBL_GHOST_W * (size_t)ME_DBL_GHOST_H * 3u;

    /* Probe main image dimensions first (for Tier 1 orientation consistency & Tier 2 threshold) */
    uint16_t main_w = 0, main_h = 0;
    {
        me_dbl_jdec_t probe;
        if (me_dbl_jdec_open_file(&probe, in_jpg_path, 0u, 0u) == ME_DBL_OK) {
            main_w = probe.width;
            main_h = probe.height;
            me_dbl_jdec_close(&probe);
        }
    }

    /* 2. Tier 1: Embedded Preview JPEG (APP2 MPF offset or trailing FF D8..FF D9) */
    if (!force_full) {
        FILE *fp = fopen(in_jpg_path, "rb");
        if (fp) {
            uint64_t fsz = get_file_size64(fp);
            uint64_t prev_off = 0;
            uint32_t prev_sz = 0;
            uint16_t pw = 0, ph = 0;
            uint8_t prev_orient = 0;
            if (me_dbl_exif_find_preview(fp, fsz, &exif, &prev_off, &prev_sz, &pw, &ph, &prev_orient) == 0) {
                /* Verify preview aspect orientation matches main raster (no mismatched rotated preview) */
                int aspect_ok = 1;
                if (main_w > 0u && main_h > 0u) {
                    if ((main_w > main_h && pw < ph) || (main_w < main_h && pw > ph)) {
                        aspect_ok = 0;
                    }
                }
                if (aspect_ok) {
                    me_dbl_jdec_t pdec;
                    if (me_dbl_jdec_open_fp(&pdec, fp, prev_off, (uint64_t)prev_sz) == ME_DBL_OK) {
                        size_t wb = 0;
                        int use_half = (pdec.width >= pre_w * 2u &&
                                        pdec.height >= pre_h * 2u &&
                                        pdec.max_h <= 2u && pdec.max_v <= 2u &&
                                        (pdec.num_comp == 1u || pdec.num_comp == 3u));
                        int drc = use_half
                            ? stream_decode_half_into_canvas(&pdec, pre_w, pre_h, map_mode,
                                                             pre_rgb, &act_x0, &act_y0, &act_w, &act_h, &wb)
                            : stream_decode_into_canvas(&pdec, pre_w, pre_h, map_mode,
                                                        pre_rgb, &act_x0, &act_y0, &act_w, &act_h, &wb);
                        if (drc == ME_DBL_OK) {
                            src_w = pdec.width;
                            src_h = pdec.height;
                            tier_used = 1u;
                            if (wb + ME_DBL_GHOST_W * ME_DBL_GHOST_H * 3u > work_peak) {
                                work_peak = wb + ME_DBL_GHOST_W * ME_DBL_GHOST_H * 3u;
                            }
                        }
                        me_dbl_jdec_close(&pdec);
                    }
                }
            }
            fclose(fp);
        }
    }

    /* 3. Tier 2: DC-Only 1/8-Scale Decode (used for large photos >= 1280px when no preview) */
    if (tier_used == 0u && !force_full && (main_w >= 1280u || main_h >= 960u)) {
        me_dbl_jdec_t dc_dec;
        if (me_dbl_jdec_open_file(&dc_dec, in_jpg_path, 0u, 0u) == ME_DBL_OK) {
            uint8_t *dc_rgb = NULL;
            uint32_t dc_w = 0, dc_h = 0;
            if (me_dbl_jdec_decode_dc_only(&dc_dec, &dc_rgb, &dc_w, &dc_h) == ME_DBL_OK) {
                size_t dc_bytes = sizeof(dc_dec) + ME_DBL_JDEC_IO_BUF_SIZE +
                                  (size_t)dc_w * (size_t)dc_h * 3u +
                                  (size_t)ME_DBL_GHOST_W * (size_t)ME_DBL_GHOST_H * 3u;
                if (dc_bytes > work_peak) work_peak = dc_bytes;
                if (scale_rgb_mem_into_canvas(dc_rgb, dc_w, dc_h, pre_w, pre_h, map_mode,
                                              pre_rgb, &act_x0, &act_y0, &act_w, &act_h) == ME_DBL_OK) {
                    src_w = (uint16_t)dc_w;
                    src_h = (uint16_t)dc_h;
                    tier_used = 2u;
                }
                free(dc_rgb);
            }
            me_dbl_jdec_close(&dc_dec);
        }
    }

    /* 4. Tier 3: Full Streaming MCU-Row Decode Fallback */
    if (tier_used == 0u) {
        me_dbl_jdec_t fdec;
        rc = me_dbl_jdec_open_file(&fdec, in_jpg_path, 0u, 0u);
        if (rc != ME_DBL_OK) {
            free(pre_rgb);
            me_dbl_exif_free(&exif);
            return rc;
        }
        size_t wb = 0;
        rc = stream_decode_into_canvas(&fdec, pre_w, pre_h, map_mode,
                                       pre_rgb, &act_x0, &act_y0, &act_w, &act_h, &wb);
        src_w = fdec.width;
        src_h = fdec.height;
        me_dbl_jdec_close(&fdec);
        if (rc != ME_DBL_OK) {
            free(pre_rgb);
            me_dbl_exif_free(&exif);
            return rc;
        }
        tier_used = 3u;
        if (wb + ME_DBL_GHOST_W * ME_DBL_GHOST_H * 3u > work_peak) {
            work_peak = wb + ME_DBL_GHOST_W * ME_DBL_GHOST_H * 3u;
        }
    }

    if (!me_dbl_jpeg_commit_allowed()) {
        free(pre_rgb);
        me_dbl_exif_free(&exif);
        return ME_DBL_ERR_IO;
    }

    /* 5. Optional EXIF Orientation 1..8 Transform (when ME_DBL_GFLAG_APPLY_EXIF_ORIENT set) */
    uint8_t *land_rgb = pre_rgb;
    if (apply_exif && orient != 1u) {
        uint8_t *rot_rgb = NULL;
        uint32_t rw = 0, rh = 0;
        rc = me_dbl_apply_exif_orient_rgb(pre_rgb, pre_w, pre_h, orient, &rot_rgb, &rw, &rh);
        free(pre_rgb);
        pre_rgb = NULL;
        if (rc != ME_DBL_OK || rw != ME_DBL_GHOST_W || rh != ME_DBL_GHOST_H) {
            free(rot_rgb);
            me_dbl_exif_free(&exif);
            return rc != ME_DBL_OK ? rc : ME_DBL_ERR_INTERNAL;
        }
        land_rgb = rot_rgb;
        /* In EXIF-oriented letterbox mode, mark active region full so alpha applies uniformly */
        act_x0 = 0; act_y0 = 0; act_w = ME_DBL_GHOST_W; act_h = ME_DBL_GHOST_H;
    }

    /* 6. Convert Landscape 640x480 RGB24 -> Bayer-Dithered RGBA4444 (0xRGBA LE u16) */
    uint16_t *plane_land = (uint16_t *)malloc(ME_DBL_GHOST_PLANE_BYTES);
    uint16_t *plane_rot  = (uint16_t *)malloc(ME_DBL_GHOST_PLANE_BYTES);
    if (!plane_land || !plane_rot) {
        free(plane_land);
        free(plane_rot);
        free(land_rgb);
        me_dbl_exif_free(&exif);
        return ME_DBL_ERR_NOMEM;
    }

    size_t stage2_mem = (size_t)ME_DBL_GHOST_W * (size_t)ME_DBL_GHOST_H * 3u +
                        2u * ME_DBL_GHOST_PLANE_BYTES;
    if (stage2_mem > work_peak) work_peak = stage2_mem;

    for (uint32_t y = 0; y < ME_DBL_GHOST_H; ++y) {
        const uint8_t *row = land_rgb + (size_t)y * ME_DBL_GHOST_W * 3u;
        uint16_t *dst = plane_land + (size_t)y * ME_DBL_GHOST_W;
        int y_in = (y >= act_y0 && y < act_y0 + act_h);
        for (uint32_t x = 0; x < ME_DBL_GHOST_W; ++x) {
            int in_active = y_in && (x >= act_x0 && x < act_x0 + act_w);
            uint8_t a = in_active ? alpha : 0u;
            const uint8_t *p = row + x * 3u;
            dst[x] = dither_rgba4444_px(p[0], p[1], p[2], a, x, y, use_dither);
        }
    }
    free(land_rgb);
    land_rgb = NULL;

    /* 7. Build 64-byte 'MGH1' Header */
    me_dbl_ghost_hdr_t hdr;
    memset(&hdr, 0, sizeof(hdr));
    hdr.magic = ME_DBL_GHOST_MAGIC;
    hdr.version = ME_DBL_GHOST_VERSION;
    hdr.flags = (uint16_t)((use_dither ? ME_DBL_GHDR_FLAG_DITHERED : 0u) |
                           (hud_cutout ? ME_DBL_GHDR_FLAG_HUD_CUTOUT : 0u) |
                           (map_mode == ME_DBL_GFLAG_MAP_LETTERBOX ? ME_DBL_GHDR_FLAG_LETTERBOX : 0u) |
                           (map_mode == ME_DBL_GFLAG_MAP_CROP ? ME_DBL_GHDR_FLAG_CROP : 0u));
    hdr.width = ME_DBL_GHOST_W;
    hdr.height = ME_DBL_GHOST_H;
    hdr.port_width = ME_DBL_GHOST_H;
    hdr.port_height = ME_DBL_GHOST_W;
    hdr.alpha = alpha;
    hdr.exif_orient = orient;
    hdr.tier_used = tier_used;
    hdr.plane_count = ME_DBL_PLANE_COUNT;
    hdr.plane_bytes = ME_DBL_GHOST_PLANE_BYTES;
    hdr.plane_off[0] = ME_DBL_GHOST_PLANE_OFF(0);
    hdr.plane_off[1] = ME_DBL_GHOST_PLANE_OFF(1);
    hdr.plane_off[2] = ME_DBL_GHOST_PLANE_OFF(2);
    hdr.src_w = src_w;
    hdr.src_h = src_h;
    hdr.generation = generation;

    /* 8. Write atomically to `<out_path>.tmp` -> rename to `<out_path>` */
    char tmp_path[ME_DBL_PATH_MAX + 8u];
    size_t out_len_s = strlen(out_ghost_bin_path);
    if (out_len_s >= ME_DBL_PATH_MAX) {
        free(plane_land);
        free(plane_rot);
        me_dbl_exif_free(&exif);
        return ME_DBL_ERR_BAD_REQ;
    }
    memcpy(tmp_path, out_ghost_bin_path, out_len_s);
    memcpy(tmp_path + out_len_s, ".tmp", 5u);

    FILE *ofp = fopen(tmp_path, "wb");
    if (!ofp) {
        free(plane_land);
        free(plane_rot);
        me_dbl_exif_free(&exif);
        return ME_DBL_ERR_IO;
    }

    int werr = 0;
    /* Header */
    if (fwrite(&hdr, 1u, sizeof(hdr), ofp) != sizeof(hdr)) werr = 1;

    /* Plane 0: Landscape 640x480 (apply optional HUD cutout onto output copy so CW/CCW stay clean) */
    if (!werr) {
        if (hud_cutout) {
            for (uint32_t y = 0; y < ME_DBL_GHOST_H; ++y) {
                for (uint32_t x = 0; x < ME_DBL_GHOST_W; ++x) {
                    uint16_t px = plane_land[y * ME_DBL_GHOST_W + x];
                    if (is_land_hud_band(x, y)) px &= 0xFFF0u;
                    plane_rot[y * ME_DBL_GHOST_W + x] = px;
                }
            }
            if (fwrite(plane_rot, 1u, ME_DBL_GHOST_PLANE_BYTES, ofp) != ME_DBL_GHOST_PLANE_BYTES) werr = 1;
        } else {
            if (fwrite(plane_land, 1u, ME_DBL_GHOST_PLANE_BYTES, ofp) != ME_DBL_GHOST_PLANE_BYTES) werr = 1;
        }
    }

    /* Plane 1: Portrait CW 480x640 (verified A7M4: plane_cw[v*480 + u] = land[(479-u)*640 + v]) */
    if (!werr) {
        for (uint32_t v = 0; v < ME_DBL_GHOST_W; ++v) {
            uint16_t *dst = plane_rot + (size_t)v * ME_DBL_GHOST_H;
            for (uint32_t u = 0; u < ME_DBL_GHOST_H; ++u) {
                uint16_t px = plane_land[(ME_DBL_GHOST_H - 1u - u) * ME_DBL_GHOST_W + v];
                if (hud_cutout && is_port_hud_band(u, v)) px &= 0xFFF0u;
                dst[u] = px;
            }
        }
        if (fwrite(plane_rot, 1u, ME_DBL_GHOST_PLANE_BYTES, ofp) != ME_DBL_GHOST_PLANE_BYTES) werr = 1;
    }

    /* Plane 2: Portrait CCW 480x640 (verified A7M4: plane_ccw[v*480 + u] = land[u*640 + (639-v)]) */
    if (!werr) {
        for (uint32_t v = 0; v < ME_DBL_GHOST_W; ++v) {
            uint16_t *dst = plane_rot + (size_t)v * ME_DBL_GHOST_H;
            uint32_t sx = ME_DBL_GHOST_W - 1u - v;
            for (uint32_t u = 0; u < ME_DBL_GHOST_H; ++u) {
                uint16_t px = plane_land[u * ME_DBL_GHOST_W + sx];
                if (hud_cutout && is_port_hud_band(u, v)) px &= 0xFFF0u;
                dst[u] = px;
            }
        }
        if (fwrite(plane_rot, 1u, ME_DBL_GHOST_PLANE_BYTES, ofp) != ME_DBL_GHOST_PLANE_BYTES) werr = 1;
    }

    if (fflush(ofp) != 0) werr = 1;
    if (fclose(ofp) != 0) werr = 1;

    free(plane_land);
    free(plane_rot);
    me_dbl_exif_free(&exif);

    if (werr || !me_dbl_jpeg_commit_allowed()) {
        remove(tmp_path);
        return ME_DBL_ERR_IO;
    }

#if defined(_WIN32)
    remove(out_ghost_bin_path);
#endif
    if (rename(tmp_path, out_ghost_bin_path) != 0) {
        remove(tmp_path);
        return ME_DBL_ERR_IO;
    }

    if (res) {
        res->out_bytes = ME_DBL_GHOST_TOTAL_BYTES;
        res->src_width = src_w;
        res->src_height = src_h;
        res->tier_used = tier_used;
        res->exif_orient = orient;
        res->peak_mem_kb = (uint32_t)((work_peak + 1023u) / 1024u);
        res->generation = generation;
    }
    return ME_DBL_OK;
}
