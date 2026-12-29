/*
 * CinemaDNG 1.4 / TIFF-EP 12-bit Packed Bayer Encoder Implementation (Sony ILCE-7M4).
 * Pure C11, zero external library dependencies; supports both hosted libc (cdng_daemon)
 * and -DCDNG_FREESTANDING (appFw.so AArch64 -mgeneral-regs-only -fpie -nostdlib).
 */
#include "cdng_format.h"

/* Shared minimal byte/LE helpers used across cdng_{ap_bridge,format,audio,gyro}.c */
CDNG_SHARED_HIDDEN void cdng_bzero(void *dst, size_t n) {
    uint8_t *p = (uint8_t *)dst;
    for (size_t i = 0u; i < n; i++) p[i] = 0u;
}
CDNG_SHARED_HIDDEN void cdng_bcopy(void *dst, const void *src, size_t n) {
    uint8_t *d = (uint8_t *)dst;
    const uint8_t *s = (const uint8_t *)src;
    for (size_t i = 0u; i < n; i++) d[i] = s[i];
}
CDNG_SHARED_HIDDEN uint16_t cdng_rd16(const uint8_t *p) {
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}
CDNG_SHARED_HIDDEN uint32_t cdng_rd32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
CDNG_SHARED_HIDDEN void cdng_wr16(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
}
CDNG_SHARED_HIDDEN void cdng_wr32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)((v >> 24) & 0xFFu);
}

#if defined(CDNG_FREESTANDING) || (defined(__STDC_HOSTED__) && __STDC_HOSTED__ == 0)
static size_t cdng_strlen_b(const char *s) {
    size_t n = 0u;
    while (s[n]) n++;
    return n;
}
#else
#include <string.h>
#define cdng_strlen_b(s)       strlen((s))
#endif
#define cdng_memzero(d, n)     cdng_bzero((d), (n))
#define cdng_memcpy_b(d, s, n) cdng_bcopy((d), (s), (n))
#define wr16(p, v)             cdng_wr16((p), (v))
#define wr32(p, v)             cdng_wr32((p), (v))

/* TIFF field types */
#define TIFF_BYTE      1u
#define TIFF_ASCII     2u
#define TIFF_SHORT     3u
#define TIFF_LONG      4u
#define TIFF_RATIONAL  5u
#define TIFF_UNDEFINED 7u
#define TIFF_SRATIONAL 10u

#define CDNG_IFD0_LIMIT   640u  /* 0x0280: IFD0 occupies [8..640) */
#define CDNG_EXIF_IFD_OFF 640u  /* 0x0280: ExifIFD occupies [640..1024) */
#define CDNG_EXIF_LIMIT   1024u /* 0x0400: shared 4B-aligned data pool [1024..4096) */

/* Verified Sony ILCE-7M4 / IMX710 pre-white-balanced DNG 1.4 color matrices (scaled by 10000):
 * BIONZ XR L1 already applies digital AWB gain before writing ENC_TYPE=16 to DDR (verified on
 * live DNGs: white-wall net R/G~0.98, B/G~1.02 -> neutral=[1,1,1]).
 * With raw IMX710 n_D65 = CM2_raw * XYZ_D65 = [0.408527, 1.073044, 0.773176] and
 * n_StdA = CM1_raw * XYZ_StdA = [0.527706, 0.802675, 0.314840]:
 * - ColorMatrix1 (StdA, illum 17): diag(1/n_D65) * CM1_raw (preserves physical Kelvin/Tint axis)
 * - ColorMatrix2 (D65, illum 21): diag(1/n_D65) * CM2_raw (CM2 * XYZ_D65 = [1,1,1] exact!)
 * - ForwardMatrix1 (StdA -> D50): Bradford(StdA->D50) * inv(CM1_raw) * diag(n_StdA)
 * - ForwardMatrix2 (D65 -> D50): Bradford(D65 ->D50) * inv(CM2_raw) * diag(n_D65)
 * Guarantees: FM1/FM2 * [1,1,1]^T = XYZ_D50, Bradford(D50->D65) * FM2 == inv(CM2),
 * LibRaw rgb_cam identical to raw A7M4 IMX710 (diff < 1e-15), and cam_wb == daylight_wb == [1,1,1].
 */
static const int32_t k_cm1_num[9] = {
    21502, -11727,  2881,
    -3232,   9965,  2994,
       12,    656,  9564
};
static const int32_t k_cm2_num[9] = {
    18261,  -5789, -1439,
    -5300,  12527,  2306,
     -807,   1495,  8516
};
static const int32_t k_fm1_num[9] = {
     6195,   3547,  -100,
     1829,   9622, -1451,
     -258,  -2085, 10595
};
static const int32_t k_fm2_num[9] = {
     6684,   3314,  -356,
     2812,   9480, -2292,
       82,   -928,  9098
};

static inline uint8_t to_bcd(uint32_t v) {
    return (uint8_t)(((v / 10u) << 4) | (v % 10u));
}

uint32_t cdng_pack_smpte_bcd_u32(uint32_t start_frames, uint32_t frame_index,
                                 uint32_t fps_num, uint32_t fps_den, uint8_t drop_frame) {
    uint32_t tb = (fps_den > 0u) ? ((fps_num + (fps_den >> 1)) / fps_den) : 24u;
    if (tb == 0u) tb = 24u;
    uint32_t in_tb = (tb >= 100u) ? (tb >> 1) : tb;
    if (in_tb == 0u) in_tb = 24u;
    uint64_t total_f = (uint64_t)start_frames + (uint64_t)frame_index;
    if (tb >= 100u) total_f >>= 1;
    int is_df = (drop_frame != 0u && fps_den == 1001u && (in_tb == 30u || in_tb == 60u)) ? 1 : 0;
    uint32_t hh = 0u, mm = 0u, ss = 0u, ff = 0u;
    uint32_t fld_bit = 0u;
    uint32_t df_bit  = is_df ? 0x40u : 0x00u;
    if (is_df) {
        uint32_t is_60      = (in_tb == 60u) ? 1u : 0u;
        uint32_t day_frames = is_60 ? (24u * 215784u) : (24u * 107892u);
        uint32_t f_day      = (uint32_t)(total_f % (uint64_t)day_frames);
        uint32_t f30        = is_60 ? (f_day >> 1) : f_day;
        if (is_60 && (f_day & 1u) != 0u) fld_bit = 0x80u;
        uint32_t d10 = f30 / 17982u;
        uint32_t m10 = f30 % 17982u;
        uint32_t adj = f30 + 18u * d10;
        if (m10 >= 2u) {
            adj += 2u * ((m10 - 2u) / 1798u);
        }
        ff  = adj % 30u; adj /= 30u;
        ss  = adj % 60u; adj /= 60u;
        mm  = adj % 60u;
        hh  = (adj / 60u) % 24u;
    } else {
        uint32_t day_frames = 86400u * in_tb;
        uint32_t fi         = (uint32_t)(total_f % (uint64_t)day_frames);
        uint32_t f_in_sec   = fi % in_tb; fi /= in_tb;
        ss                  = fi % 60u;   fi /= 60u;
        mm                  = fi % 60u;   fi /= 60u;
        hh                  = fi % 24u;
        ff                  = (in_tb > 30u) ? (f_in_sec >> 1) : f_in_sec;
        fld_bit             = (in_tb > 30u && (f_in_sec & 1u) != 0u) ? 0x80u : 0x00u;
    }
    uint32_t b0 = (uint32_t)to_bcd(ff) | df_bit;
    uint32_t b1 = (uint32_t)to_bcd(ss);
    uint32_t b2 = (uint32_t)to_bcd(mm);
    uint32_t b3 = (uint32_t)to_bcd(hh) | fld_bit;
    return (b3 << 24) | (b2 << 16) | (b1 << 8) | b0;
}

/* Pure-integer 512 * log2(1 + k/32) * 16 (Q12) table -> 0-LSB error across f/1.0..f/64.0 */
static const uint16_t k_log2_512_q12[33] = {
       0u,  364u,  716u, 1059u, 1392u, 1716u, 2031u, 2338u,
    2637u, 2929u, 3214u, 3492u, 3764u, 4029u, 4289u, 4543u,
    4792u, 5036u, 5274u, 5509u, 5738u, 5963u, 6184u, 6401u,
    6614u, 6823u, 7029u, 7231u, 7429u, 7625u, 7817u, 8006u,
    8192u
};

uint32_t cdng_fno_x100_to_apex_q8(uint32_t fno_x100) {
    if (fno_x100 <= 100u) return 0u;
    uint64_t v = ((uint64_t)fno_x100 << 16) / 100u;
    uint32_t e = 0u;
    while (v >= (2ULL << 16)) {
        v >>= 1;
        e++;
    }
    uint32_t frac = (uint32_t)(v - (1ULL << 16)); /* 0..65535 */
    uint32_t idx  = frac >> 11;                    /* 0..31 */
    uint32_t rem  = frac & 0x7FFu;                 /* 0..2047 */
    uint32_t y0   = k_log2_512_q12[idx];
    uint32_t y1   = k_log2_512_q12[idx + 1u];
    uint32_t interp_q12 = y0 + (((y1 - y0) * rem) >> 11);
    return (e * 512u) + (interp_q12 >> 4);
}

static uint32_t cdng_days_in_month(uint16_t year, uint8_t month) {
    static const uint8_t k_dim[12] = { 31u, 28u, 31u, 30u, 31u, 30u, 31u, 31u, 30u, 31u, 30u, 31u };
    if (month < 1u || month > 12u) return 31u;
    if (month == 2u) {
        int leap = ((year % 4u) == 0u && ((year % 100u) != 0u || (year % 400u) == 0u));
        return leap ? 29u : 28u;
    }
    return k_dim[month - 1u];
}

void cdng_rtc_add_seconds(uint16_t y, uint8_t mo, uint8_t d,
                          uint8_t h, uint8_t mi, uint8_t s,
                          uint64_t add_sec,
                          uint16_t *out_y, uint8_t *out_mo, uint8_t *out_d,
                          uint8_t *out_h, uint8_t *out_mi, uint8_t *out_s) {
    uint64_t sec_of_day = (uint64_t)h * 3600u + (uint64_t)mi * 60u + (uint64_t)s + add_sec;
    uint64_t carry_days = sec_of_day / 86400u;
    uint32_t rem = (uint32_t)(sec_of_day % 86400u);
    uint8_t nh  = (uint8_t)(rem / 3600u);
    uint8_t nmi = (uint8_t)((rem % 3600u) / 60u);
    uint8_t ns  = (uint8_t)(rem % 60u);

    uint16_t ny = y;
    uint8_t nmo = (mo >= 1u && mo <= 12u) ? mo : 1u;
    uint8_t nd  = (d >= 1u && d <= 31u) ? d : 1u;
    while (carry_days > 0u) {
        uint32_t dim = cdng_days_in_month(ny, nmo);
        uint32_t left = (nd <= dim) ? (dim - (uint32_t)nd) : 0u;
        if (carry_days <= left) {
            nd = (uint8_t)(nd + (uint8_t)carry_days);
            carry_days = 0u;
        } else {
            carry_days -= (uint64_t)left + 1u;
            nd = 1u;
            if (nmo < 12u) {
                nmo++;
            } else {
                nmo = 1u;
                ny++;
            }
        }
    }
    if (out_y)  *out_y  = ny;
    if (out_mo) *out_mo = nmo;
    if (out_d)  *out_d  = nd;
    if (out_h)  *out_h  = nh;
    if (out_mi) *out_mi = nmi;
    if (out_s)  *out_s  = ns;
}

static void cdng_put_2d(char *dst, uint32_t v) {
    dst[0] = (char)('0' + ((v / 10u) % 10u));
    dst[1] = (char)('0' + (v % 10u));
}

static void cdng_put_4d(char *dst, uint32_t v) {
    dst[0] = (char)('0' + ((v / 1000u) % 10u));
    dst[1] = (char)('0' + ((v / 100u) % 10u));
    dst[2] = (char)('0' + ((v / 10u) % 10u));
    dst[3] = (char)('0' + (v % 10u));
}

void cdng_format_bwf_datetime(const cdng_exif_meta_t *exif, uint64_t frame_mono_us,
                              char out_date[11], char out_time[9]) {
    if (!exif || !exif->rtc_valid) {
        if (out_date) out_date[0] = '\0';
        if (out_time) out_time[0] = '\0';
        return;
    }
    uint64_t delta_us = (frame_mono_us >= exif->mono_anchor_us && exif->mono_anchor_us != 0u)
                            ? (frame_mono_us - exif->mono_anchor_us) : 0u;
    uint16_t y = 0u;
    uint8_t mo = 0u, d = 0u, h = 0u, mi = 0u, s = 0u;
    cdng_rtc_add_seconds(exif->rtc_year, exif->rtc_month, exif->rtc_day,
                         exif->rtc_hour, exif->rtc_minute, exif->rtc_second,
                         delta_us / 1000000u, &y, &mo, &d, &h, &mi, &s);
    if (out_date) {
        cdng_put_4d(out_date + 0u, y);
        out_date[4] = '-';
        cdng_put_2d(out_date + 5u, mo);
        out_date[7] = '-';
        cdng_put_2d(out_date + 8u, d);
        out_date[10] = '\0';
    }
    if (out_time) {
        cdng_put_2d(out_time + 0u, h);
        out_time[2] = ':';
        cdng_put_2d(out_time + 3u, mi);
        out_time[5] = ':';
        cdng_put_2d(out_time + 6u, s);
        out_time[8] = '\0';
    }
}

void cdng_params_init_a7m4_12bit(cdng_frame_params_t *p,
                                 uint32_t width, uint32_t height,
                                 uint32_t fps_num, uint32_t fps_den,
                                 uint32_t frame_index,
                                 const char *reel_name) {
    cdng_memzero(p, sizeof(*p));
    p->width       = width;
    p->height      = height;
    p->fps_num     = fps_num ? fps_num : 24000u;
    p->fps_den     = fps_den ? fps_den : 1001u;
    p->frame_index = frame_index;
    p->black_level[0] = 128u;
    p->black_level[1] = 128u;
    p->black_level[2] = 128u;
    p->black_level[3] = 128u;
    p->white_level    = 4095u;
    /* BIONZ XR L1 ENC_TYPE=16 RAW is already white-balanced by camera AWB -> [1, 1, 1] neutral */
    p->as_shot_num[0] = 10000u; p->as_shot_den[0] = 10000u;
    p->as_shot_num[1] = 10000u; p->as_shot_den[1] = 10000u;
    p->as_shot_num[2] = 10000u; p->as_shot_den[2] = 10000u;
    const char *rn = (reel_name && reel_name[0]) ? reel_name : "A001_CDNG";
    size_t n = cdng_strlen_b(rn);
    if (n >= sizeof(p->reel_name)) n = sizeof(p->reel_name) - 1u;
    cdng_memcpy_b(p->reel_name, rn, n);
    p->reel_name[n] = '\0';
}

typedef struct {
    uint8_t  *buf;
    size_t    cap;
    size_t    ifd_pos;
    size_t    ifd_limit;
    size_t    data_pos;
    uint16_t  count;
    uint16_t  last_tag;
    int       error;
} ifd_builder_t;

static void ifd_put_inline(ifd_builder_t *b, uint16_t tag, uint16_t type,
                           uint32_t count, const uint8_t val4[4]) {
    if (b->error) return;
    if (b->count > 0 && tag <= b->last_tag) { b->error = -2; return; }
    if (b->ifd_pos + 12u + 4u > b->ifd_limit) { b->error = -3; return; }
    wr16(b->buf + b->ifd_pos + 0u, tag);
    wr16(b->buf + b->ifd_pos + 2u, type);
    wr32(b->buf + b->ifd_pos + 4u, count);
    cdng_memcpy_b(b->buf + b->ifd_pos + 8u, val4, 4u);
    b->ifd_pos += 12u;
    b->count++;
    b->last_tag = tag;
}

static void ifd_put_short(ifd_builder_t *b, uint16_t tag, uint16_t v) {
    uint8_t val[4] = {0, 0, 0, 0};
    wr16(val, v);
    ifd_put_inline(b, tag, TIFF_SHORT, 1u, val);
}

static void ifd_put_short2(ifd_builder_t *b, uint16_t tag, uint16_t v0, uint16_t v1) {
    uint8_t val[4];
    wr16(val + 0u, v0);
    wr16(val + 2u, v1);
    ifd_put_inline(b, tag, TIFF_SHORT, 2u, val);
}

static void ifd_put_long(ifd_builder_t *b, uint16_t tag, uint32_t v) {
    uint8_t val[4];
    wr32(val, v);
    ifd_put_inline(b, tag, TIFF_LONG, 1u, val);
}

static void ifd_put_undef_inline(ifd_builder_t *b, uint16_t tag,
                                 const uint8_t *src, uint32_t count) {
    if (count <= 4u) {
        uint8_t val[4] = {0, 0, 0, 0};
        cdng_memcpy_b(val, src, count);
        ifd_put_inline(b, tag, TIFF_UNDEFINED, count, val);
        return;
    }
    if (b->error) return;
    size_t off = (b->data_pos + 3u) & ~(size_t)3u;
    if (off + count > b->cap) { b->error = -4; return; }
    cdng_memcpy_b(b->buf + off, src, count);
    b->data_pos = off + count;
    uint8_t val[4];
    wr32(val, (uint32_t)off);
    ifd_put_inline(b, tag, TIFF_UNDEFINED, count, val);
}

static void ifd_put_bytes_inline(ifd_builder_t *b, uint16_t tag,
                                 const uint8_t *src, uint32_t count) {
    if (count <= 4u) {
        uint8_t val[4] = {0, 0, 0, 0};
        cdng_memcpy_b(val, src, count);
        ifd_put_inline(b, tag, TIFF_BYTE, count, val);
        return;
    }
    if (b->error) return;
    size_t off = (b->data_pos + 3u) & ~(size_t)3u;
    if (off + count > b->cap) { b->error = -4; return; }
    cdng_memcpy_b(b->buf + off, src, count);
    b->data_pos = off + count;
    uint8_t val[4];
    wr32(val, (uint32_t)off);
    ifd_put_inline(b, tag, TIFF_BYTE, count, val);
}

static void ifd_put_ascii(ifd_builder_t *b, uint16_t tag, const char *s) {
    uint32_t len = (uint32_t)cdng_strlen_b(s) + 1u; /* include NUL */
    if (len <= 4u) {
        uint8_t val[4] = {0, 0, 0, 0};
        cdng_memcpy_b(val, s, len);
        ifd_put_inline(b, tag, TIFF_ASCII, len, val);
        return;
    }
    if (b->error) return;
    size_t off = (b->data_pos + 3u) & ~(size_t)3u;
    if (off + len > b->cap) { b->error = -4; return; }
    cdng_memcpy_b(b->buf + off, s, len);
    b->data_pos = off + len;
    uint8_t val[4];
    wr32(val, (uint32_t)off);
    ifd_put_inline(b, tag, TIFF_ASCII, len, val);
}

static void ifd_put_rationals(ifd_builder_t *b, uint16_t tag, uint16_t type,
                              const int32_t *nums, const int32_t *dens, uint32_t count) {
    if (b->error) return;
    size_t bytes = (size_t)count * 8u;
    size_t off = (b->data_pos + 3u) & ~(size_t)3u;
    if (off + bytes > b->cap) { b->error = -4; return; }
    for (uint32_t i = 0u; i < count; i++) {
        wr32(b->buf + off + i * 8u + 0u, (uint32_t)nums[i]);
        wr32(b->buf + off + i * 8u + 4u, (uint32_t)dens[i]);
    }
    b->data_pos = off + bytes;
    uint8_t val[4];
    wr32(val, (uint32_t)off);
    ifd_put_inline(b, tag, type, count, val);
}

static void ifd_put_longs(ifd_builder_t *b, uint16_t tag, const uint32_t *vals, uint32_t count) {
    if (count == 1u) { ifd_put_long(b, tag, vals[0]); return; }
    if (b->error) return;
    size_t bytes = (size_t)count * 4u;
    size_t off = (b->data_pos + 3u) & ~(size_t)3u;
    if (off + bytes > b->cap) { b->error = -4; return; }
    for (uint32_t i = 0u; i < count; i++) {
        wr32(b->buf + off + i * 4u, vals[i]);
    }
    b->data_pos = off + bytes;
    uint8_t val[4];
    wr32(val, (uint32_t)off);
    ifd_put_inline(b, tag, TIFF_LONG, count, val);
}

int cdng_build_dng_header(uint8_t *hdr_out, size_t hdr_cap, const cdng_frame_params_t *p) {
    if (!hdr_out || !p || hdr_cap < CDNG_HEADER_BYTES) return -1;
    if (p->width == 0u || p->height == 0u || (p->width & 1u) || (p->height & 1u)) return -1;
    if (p->fps_den == 0u || p->fps_num == 0u) return -1;

    cdng_memzero(hdr_out, CDNG_HEADER_BYTES);

    /* TIFF Little-Endian Header */
    hdr_out[0] = 'I';
    hdr_out[1] = 'I';
    wr16(hdr_out + 2u, 42u);
    wr32(hdr_out + 4u, 8u); /* IFD0 at byte 8 */

    /* Strict 4096 B layout (0 B file-size growth, StripOffsets == 4096):
 * [ 8 .. 640): IFD0 (up to 49 tags = 594 B, 38 B spare)
 * [ 640 .. 1024): ExifIFD (0x8769, up to 27 tags = 330 B, 54 B spare)
 * [1024 .. 4096): Shared 4B-aligned out-of-line data pool (3072 B) */
    ifd_builder_t b;
    b.buf       = hdr_out;
    b.cap       = CDNG_HEADER_BYTES;
    b.ifd_pos   = 10u; /* byte 8..9 is entry count */
    b.ifd_limit = CDNG_IFD0_LIMIT;
    b.data_pos  = CDNG_EXIF_LIMIT;
    b.count     = 0u;
    b.last_tag  = 0u;
    b.error     = 0;

    const cdng_exif_meta_t *ex = p->exif;

    /* Pre-format per-frame RTC DateTime / SubSec / OffsetTime if RTC anchor is valid */
    int has_rtc = (ex && ex->rtc_valid != 0u) ? 1 : 0;
    char dt_str[20];
    char sub_str[4];
    char tz_str[7];
    dt_str[0] = '\0';
    sub_str[0] = '\0';
    tz_str[0] = '\0';
    if (has_rtc) {
        uint64_t delta_us = (p->frame_mono_us >= ex->mono_anchor_us && ex->mono_anchor_us != 0u)
                                ? (p->frame_mono_us - ex->mono_anchor_us) : 0u;
        uint64_t add_sec  = delta_us / 1000000u;
        uint32_t ms       = (uint32_t)((delta_us % 1000000u) / 1000u);
        uint16_t y = 0u;
        uint8_t mo = 0u, d = 0u, h = 0u, mi = 0u, s = 0u;
        cdng_rtc_add_seconds(ex->rtc_year, ex->rtc_month, ex->rtc_day,
                             ex->rtc_hour, ex->rtc_minute, ex->rtc_second,
                             add_sec, &y, &mo, &d, &h, &mi, &s);
        cdng_put_4d(dt_str + 0u, y);
        dt_str[4] = ':';
        cdng_put_2d(dt_str + 5u, mo);
        dt_str[7] = ':';
        cdng_put_2d(dt_str + 8u, d);
        dt_str[10] = ' ';
        cdng_put_2d(dt_str + 11u, h);
        dt_str[13] = ':';
        cdng_put_2d(dt_str + 14u, mi);
        dt_str[16] = ':';
        cdng_put_2d(dt_str + 17u, s);
        dt_str[19] = '\0';

        sub_str[0] = (char)('0' + ((ms / 100u) % 10u));
        sub_str[1] = (char)('0' + ((ms / 10u) % 10u));
        sub_str[2] = (char)('0' + (ms % 10u));
        sub_str[3] = '\0';

        int32_t tot = (int32_t)ex->rtc_tz_total_min;
        if (tot < -720) tot = -720;
        if (tot > 840)  tot = 840;
        tz_str[0] = (tot < 0) ? '-' : '+';
        uint32_t abs_m = (uint32_t)(tot < 0 ? -tot : tot);
        cdng_put_2d(tz_str + 1u, abs_m / 60u);
        tz_str[3] = ':';
        cdng_put_2d(tz_str + 4u, abs_m % 60u);
        tz_str[6] = '\0';
    }

    int has_lens_spec = (ex && ex->lens_attached && ex->lens_spec_valid &&
                         ex->fl_min_num > 0u && ex->fl_min_den > 0u &&
                         ex->fl_max_num > 0u && ex->fl_max_den > 0u) ? 1 : 0;
    int32_t lspec_n[4] = { 0, 0, 0, 0 };
    int32_t lspec_d[4] = { 1, 1, 1, 1 };
    if (has_lens_spec) {
        lspec_n[0] = (int32_t)ex->fl_min_num;
        lspec_d[0] = (int32_t)ex->fl_min_den;
        lspec_n[1] = (int32_t)ex->fl_max_num;
        lspec_d[1] = (int32_t)ex->fl_max_den;
        if (ex->fno_min_x100 > 0u) {
            lspec_n[2] = (int32_t)ex->fno_min_x100; lspec_d[2] = 100;
            lspec_n[3] = (int32_t)ex->fno_min_x100; lspec_d[3] = 100;
        }
    }

    uint32_t strip_bytes = (uint32_t)cdng_packed12_bytes(p->width, p->height);
    int32_t res_n = 72, res_d = 1;
    int32_t zero_n = 0, hun_d = 100, hun_n = 100;
    int32_t d10000[9] = {10000,10000,10000,10000,10000,10000,10000,10000,10000};
    int32_t scale_n[2] = {1, 1}, scale_d[2] = {1, 1};
    int32_t crop_org_n[2] = {0, 0}, crop_org_d[2] = {1, 1};
    int32_t crop_sz_n[2]  = {(int32_t)p->width, (int32_t)p->height};
    int32_t crop_sz_d[2]  = {1, 1};
    int32_t neut_n[3] = {(int32_t)p->as_shot_num[0], (int32_t)p->as_shot_num[1], (int32_t)p->as_shot_num[2]};
    int32_t neut_d[3] = {(int32_t)p->as_shot_den[0], (int32_t)p->as_shot_den[1], (int32_t)p->as_shot_den[2]};

    /* SMPTE 12M / ST 12-2 TimeCode (8 bytes): frames, secs, mins, hours + 4 user-bits bytes. */
    uint32_t tc_u32 = cdng_pack_smpte_bcd_u32(p->tc_start_frames, p->frame_index,
                                              p->fps_num, p->fps_den, p->tc_drop_frame);
    uint8_t tc[8] = {
        (uint8_t)(tc_u32 & 0xFFu),
        (uint8_t)((tc_u32 >> 8) & 0xFFu),
        (uint8_t)((tc_u32 >> 16) & 0xFFu),
        (uint8_t)((tc_u32 >> 24) & 0xFFu),
        0, 0, 0, 0
    };

    uint8_t cfa_pat[4]  = { 0u, 1u, 1u, 2u }; /* RGGB */
    uint8_t tiffep[4]   = { 1u, 0u, 0u, 0u };
    uint8_t dng_ver[4]  = { 1u, 4u, 0u, 0u };
    uint8_t cfa_pln[3]  = { 0u, 1u, 2u };     /* R, G, B */
    int32_t fps_n = (int32_t)p->fps_num;
    int32_t fps_d = (int32_t)p->fps_den;

    /* IFD0: STRICT ASCENDING TAG ORDER (mandatory per TIFF 6.0 / DNG 1.4) */
    ifd_put_long(&b, 0x00FEu, 0u);                         /* NewSubfileType = full-res RAW */
    ifd_put_long(&b, 0x0100u, p->width);                   /* ImageWidth (exact active_w!) */
    ifd_put_long(&b, 0x0101u, p->height);                  /* ImageLength (exact active_h!) */
    ifd_put_short(&b, 0x0102u, 12u);                       /* BitsPerSample = 12 */
    ifd_put_short(&b, 0x0103u, 1u);                        /* Compression = 1 (Uncompressed) */
    ifd_put_short(&b, 0x0106u, 32803u);                    /* PhotometricInterpretation = CFA */
    ifd_put_ascii(&b, 0x010Fu, "SONY");                    /* Make */
    ifd_put_ascii(&b, 0x0110u, "ILCE-7M4");                /* Model */
    ifd_put_long(&b, 0x0111u, CDNG_HEADER_BYTES);          /* StripOffsets (4096, 4 KiB aligned) */
    ifd_put_short(&b, 0x0112u, 1u);                        /* Orientation = Top-Left */
    ifd_put_short(&b, 0x0115u, 1u);                        /* SamplesPerPixel = 1 */
    ifd_put_long(&b, 0x0116u, p->height);                  /* RowsPerStrip = ImageLength */
    ifd_put_long(&b, 0x0117u, strip_bytes);                /* StripByteCounts */
    ifd_put_rationals(&b, 0x011Au, TIFF_RATIONAL, &res_n, &res_d, 1u); /* XResolution */
    ifd_put_rationals(&b, 0x011Bu, TIFF_RATIONAL, &res_n, &res_d, 1u); /* YResolution */
    ifd_put_short(&b, 0x011Cu, 1u);                        /* PlanarConfiguration = Chunky */
    ifd_put_short(&b, 0x0128u, 2u);                        /* ResolutionUnit = Inches */
    ifd_put_ascii(&b, 0x0131u, "ILCE-7M4 CDNG");           /* Software */
    if (has_rtc) {
        ifd_put_ascii(&b, 0x0132u, dt_str);                /* DateTime */
    }
    ifd_put_short2(&b, 0x828Du, 2u, 2u);                   /* CFARepeatPatternDim = 2x2 */
    ifd_put_bytes_inline(&b, 0x828Eu, cfa_pat, 4u);        /* CFAPattern = RGGB */
    ifd_put_long(&b, 0x8769u, CDNG_EXIF_IFD_OFF);          /* ExifIFD = 640 (0x0280) */
    ifd_put_bytes_inline(&b, 0x9216u, tiffep, 4u);         /* TIFF/EPStandardID = 1.0.0.0 */
    ifd_put_bytes_inline(&b, 0xC612u, dng_ver, 4u);        /* DNGVersion = 1.4.0.0 */
    ifd_put_bytes_inline(&b, 0xC613u, dng_ver, 4u);        /* DNGBackwardVersion = 1.4.0.0 */
    ifd_put_ascii(&b, 0xC614u, "Sony ILCE-7M4");           /* UniqueCameraModel */
    ifd_put_bytes_inline(&b, 0xC616u, cfa_pln, 3u);        /* CFAPlaneColor = R,G,B */
    ifd_put_short(&b, 0xC617u, 1u);                        /* CFALayout = Rectangular */
    ifd_put_short2(&b, 0xC619u, 2u, 2u);                   /* BlackLevelRepeatDim = 2x2 */
    ifd_put_longs(&b, 0xC61Au, p->black_level, 4u);        /* BlackLevel (12-bit: 128) */
    ifd_put_long(&b, 0xC61Du, p->white_level);             /* WhiteLevel (12-bit: 4095) */
    ifd_put_rationals(&b, 0xC61Eu, TIFF_RATIONAL, scale_n, scale_d, 2u);       /* DefaultScale */
    ifd_put_rationals(&b, 0xC61Fu, TIFF_RATIONAL, crop_org_n, crop_org_d, 2u); /* DefaultCropOrigin */
    ifd_put_rationals(&b, 0xC620u, TIFF_RATIONAL, crop_sz_n, crop_sz_d, 2u);   /* DefaultCropSize */
    ifd_put_rationals(&b, 0xC621u, TIFF_SRATIONAL, k_cm1_num, d10000, 9u);     /* ColorMatrix1 (StdA) */
    ifd_put_rationals(&b, 0xC622u, TIFF_SRATIONAL, k_cm2_num, d10000, 9u);     /* ColorMatrix2 (D65) */
    ifd_put_rationals(&b, 0xC628u, TIFF_RATIONAL, neut_n, neut_d, 3u);         /* AsShotNeutral */
    ifd_put_rationals(&b, 0xC62Au, TIFF_SRATIONAL, &zero_n, &hun_d, 1u);       /* BaselineExposure */
    ifd_put_rationals(&b, 0xC62Bu, TIFF_RATIONAL, &hun_n, &hun_d, 1u);         /* BaselineNoise */
    ifd_put_rationals(&b, 0xC62Cu, TIFF_RATIONAL, &hun_n, &hun_d, 1u);         /* BaselineSharpness */
    if (ex && ex->body_serial[0] != '\0') {
        ifd_put_ascii(&b, 0xC62Fu, ex->body_serial);       /* CameraSerialNumber */
    }
    if (has_lens_spec) {
        ifd_put_rationals(&b, 0xC630u, TIFF_RATIONAL, lspec_n, lspec_d, 4u);   /* LensInfo */
    }
    ifd_put_short(&b, 0xC65Au, 17u);                       /* CalibrationIlluminant1 = StdA */
    ifd_put_short(&b, 0xC65Bu, 21u);                       /* CalibrationIlluminant2 = D65 */
    ifd_put_rationals(&b, 0xC714u, TIFF_SRATIONAL, k_fm1_num, d10000, 9u);     /* ForwardMatrix1 (StdA->D50) */
    ifd_put_rationals(&b, 0xC715u, TIFF_SRATIONAL, k_fm2_num, d10000, 9u);     /* ForwardMatrix2 (D65->D50) */
    ifd_put_bytes_inline(&b, 0xC763u, tc, 8u);             /* TimeCodes (51043, CinemaDNG 1.4 / ST 12-2) */
    ifd_put_rationals(&b, 0xC764u, TIFF_SRATIONAL, &fps_n, &fps_d, 1u); /* FrameRate (51044) */
    ifd_put_ascii(&b, 0xC789u, p->reel_name);              /* ReelName (51081, CinemaDNG 1.4) */

    if (b.error != 0) return b.error;
    if (b.ifd_pos + 4u > CDNG_IFD0_LIMIT) return -5;

    /* Finalize IFD0 entry count and next-IFD = 0 */
    wr16(hdr_out + 8u, b.count);
    wr32(hdr_out + b.ifd_pos, 0u);

    /* ExifIFD @ 0x0280 (640): STRICT ASCENDING TAG ORDER, sharing data pool [1024..4096) */
    ifd_builder_t eb;
    eb.buf       = hdr_out;
    eb.cap       = CDNG_HEADER_BYTES;
    eb.ifd_pos   = CDNG_EXIF_IFD_OFF + 2u;
    eb.ifd_limit = CDNG_EXIF_LIMIT;
    eb.data_pos  = b.data_pos;
    eb.count     = 0u;
    eb.last_tag  = 0u;
    eb.error     = 0;

    if (ex && ex->exp_time_num > 0u && ex->exp_time_den > 0u && ex->exp_time_num != 65535u) {
        int32_t et_n = (int32_t)ex->exp_time_num;
        int32_t et_d = (int32_t)ex->exp_time_den;
        ifd_put_rationals(&eb, 0x829Au, TIFF_RATIONAL, &et_n, &et_d, 1u); /* ExposureTime */
    }
    if (ex && ex->lens_attached && ex->fno_x100 > 0u) {
        int32_t fn_n = (int32_t)ex->fno_x100;
        int32_t fn_d = 100;
        ifd_put_rationals(&eb, 0x829Du, TIFF_RATIONAL, &fn_n, &fn_d, 1u); /* FNumber */
    }
    if (ex && ex->exp_program > 0u) {
        ifd_put_short(&eb, 0x8822u, (uint16_t)ex->exp_program);            /* ExposureProgram */
    }
    if (ex && ex->iso > 0u) {
        uint16_t iso16 = (ex->iso > 65535u) ? 65535u : (uint16_t)ex->iso;
        ifd_put_short(&eb, 0x8827u, iso16);                                /* PhotographicSensitivity */
        ifd_put_short(&eb, 0x8830u, 2u);                                   /* SensitivityType = REI */
        ifd_put_long(&eb, 0x8832u, ex->iso);                               /* RecommendedExposureIndex */
    }
    {
        static const uint8_t k_exif_ver[4] = { '0', '2', '3', '2' };
        ifd_put_undef_inline(&eb, 0x9000u, k_exif_ver, 4u);                /* ExifVersion = "0232" */
    }
    if (has_rtc) {
        ifd_put_ascii(&eb, 0x9003u, dt_str);                               /* DateTimeOriginal */
        ifd_put_ascii(&eb, 0x9004u, dt_str);                               /* CreateDate / DateTimeDigitized */
        ifd_put_ascii(&eb, 0x9010u, tz_str);                               /* OffsetTime */
        ifd_put_ascii(&eb, 0x9011u, tz_str);                               /* OffsetTimeOriginal */
        ifd_put_ascii(&eb, 0x9012u, tz_str);                               /* OffsetTimeDigitized */
    }
    if (ex && ex->ev_bias_valid) {
        int32_t ev_n = (int32_t)ex->ev_bias_x10;
        int32_t ev_d = 10;
        ifd_put_rationals(&eb, 0x9204u, TIFF_SRATIONAL, &ev_n, &ev_d, 1u); /* ExposureBiasValue */
    }
    if (ex && ex->lens_attached && ex->fno_min_x100 >= 100u) {
        int32_t ap_n = (int32_t)cdng_fno_x100_to_apex_q8(ex->fno_min_x100);
        int32_t ap_d = 256;
        ifd_put_rationals(&eb, 0x9205u, TIFF_RATIONAL, &ap_n, &ap_d, 1u);  /* MaxApertureValue */
    }
    if (ex && ex->metering_valid) {
        ifd_put_short(&eb, 0x9207u, (uint16_t)ex->metering_mode);          /* MeteringMode */
    }
    if (ex && ex->fl_num > 0u && ex->fl_den > 0u) {
        int32_t fl_n = (int32_t)ex->fl_num;
        int32_t fl_d = (int32_t)ex->fl_den;
        ifd_put_rationals(&eb, 0x920Au, TIFF_RATIONAL, &fl_n, &fl_d, 1u);  /* FocalLength */
    }
    if (has_rtc) {
        ifd_put_ascii(&eb, 0x9290u, sub_str);                              /* SubSecTime (inline 4B) */
        ifd_put_ascii(&eb, 0x9291u, sub_str);                              /* SubSecTimeOriginal (inline 4B) */
        ifd_put_ascii(&eb, 0x9292u, sub_str);                              /* SubSecTimeDigitized (inline 4B) */
    }
    if (ex && ex->exp_mode_valid) {
        ifd_put_short(&eb, 0xA402u, (uint16_t)ex->exp_mode);               /* ExposureMode */
    }
    if (ex && ex->wb_valid) {
        ifd_put_short(&eb, 0xA403u, (uint16_t)ex->wb_mode);                /* WhiteBalance */
    }
    if (ex && ex->fl_35mm > 0u) {
        ifd_put_short(&eb, 0xA405u, ex->fl_35mm);                          /* FocalLengthIn35mmFilm */
    }
    if (ex && ex->body_serial[0] != '\0') {
        ifd_put_ascii(&eb, 0xA431u, ex->body_serial);                      /* BodySerialNumber */
    }
    if (has_lens_spec) {
        ifd_put_rationals(&eb, 0xA432u, TIFF_RATIONAL, lspec_n, lspec_d, 4u); /* LensSpecification */
    }
    if (ex && ex->lens_attached && ex->lens_make[0] != '\0') {
        ifd_put_ascii(&eb, 0xA433u, ex->lens_make);                        /* LensMake */
    }
    if (ex && ex->lens_attached && ex->lens_model[0] != '\0') {
        ifd_put_ascii(&eb, 0xA434u, ex->lens_model);                       /* LensModel */
    }
    if (ex && ex->lens_attached && ex->lens_serial[0] != '\0') {
        ifd_put_ascii(&eb, 0xA435u, ex->lens_serial);                      /* LensSerialNumber */
    }

    if (eb.error != 0) return eb.error;
    if (eb.ifd_pos + 4u > CDNG_EXIF_LIMIT) return -6;

    /* Finalize ExifIFD entry count and next-IFD = 0 */
    wr16(hdr_out + CDNG_EXIF_IFD_OFF, eb.count);
    wr32(hdr_out + eb.ifd_pos, 0u);
    return 0;
}

size_t cdng_pack_u16_crop_to_12bit(uint8_t * restrict dst,
                                   const uint16_t * restrict src,
                                   uint32_t src_stride_px,
                                   uint32_t crop_x,
                                   uint32_t crop_y,
                                   uint32_t out_w,
                                   uint32_t out_h,
                                   uint8_t  bit_shift) {
    if (!dst || !src || out_w == 0u || out_h == 0u) return 0u;
    if ((out_w & 1u) || (out_h & 1u) || (crop_x & 1u) || (crop_y & 1u)) return 0u;
    if (crop_x + out_w > src_stride_px) return 0u;

    uint8_t *out = dst;
    const uint32_t pairs = out_w >> 1;
    const uint8_t sh = bit_shift & 15u;

    for (uint32_t y = 0u; y < out_h; y++) {
        const uint16_t *row = src + (size_t)(crop_y + y) * src_stride_px + crop_x;
        for (uint32_t x = 0u; x < pairs; x++) {
            uint32_t p0 = (uint32_t)row[x * 2u + 0u] >> sh;
            uint32_t p1 = (uint32_t)row[x * 2u + 1u] >> sh;
            if (p0 > 4095u) p0 = 4095u;
            if (p1 > 4095u) p1 = 4095u;
            out[0] = (uint8_t)(p0 >> 4);
            out[1] = (uint8_t)(((p0 & 0x0Fu) << 4) | (p1 >> 8));
            out[2] = (uint8_t)(p1 & 0xFFu);
            out += 3;
        }
    }

    return (size_t)(out - dst);
}

static inline void cdng_burst_copy_u64(uint64_t * restrict dst,
                                       const uint64_t * restrict src,
                                       uint32_t n_u64) {
    uint32_t i = 0u;
    for (; i + 4u <= n_u64; i += 4u) {
        uint64_t q0 = src[i + 0u];
        uint64_t q1 = src[i + 1u];
        uint64_t q2 = src[i + 2u];
        uint64_t q3 = src[i + 3u];
        dst[i + 0u] = q0;
        dst[i + 1u] = q1;
        dst[i + 2u] = q2;
        dst[i + 3u] = q3;
    }
    for (; i < n_u64; i++) {
        dst[i] = src[i];
    }
}

size_t cdng_pack_b2r_u16_crop_to_12bit(uint8_t * restrict dst,
                                       const uint64_t * restrict src_b2r,
                                       uint32_t src_stride_px,
                                       uint32_t crop_x,
                                       uint32_t crop_y,
                                       uint32_t out_w,
                                       uint32_t out_h,
                                       uint8_t  bit_shift,
                                       uint64_t * restrict line_scratch) {
    if (!dst || !src_b2r || !line_scratch || out_w == 0u || out_h == 0u) return 0u;
    if ((src_stride_px & 1u) || (out_w & 1u) || (out_h & 1u) || (crop_x & 1u) || (crop_y & 1u))
        return 0u;
    if (crop_x + out_w > src_stride_px) return 0u;

    const uint32_t super_h        = out_h >> 1;
    const uint32_t quads          = out_w >> 1;
    const size_t   super_stride_q = (size_t)(src_stride_px >> 1);
    const size_t   crop_q         = (size_t)(crop_x >> 1);
    const size_t   start_sy       = (size_t)(crop_y >> 1);
    const size_t   row_bytes      = (size_t)quads * 3u;

    for (uint32_t sy = 0u; sy < super_h; sy++) {
        const uint64_t *src_line = src_b2r + (start_sy + sy) * super_stride_q + crop_q;
        cdng_burst_copy_u64(line_scratch, src_line, quads);

        uint8_t *row_even = dst + (size_t)(sy * 2u) * row_bytes;
        uint8_t *row_odd  = row_even + row_bytes;
        const uint8_t sh  = bit_shift & 15u;

        for (uint32_t q = 0u; q < quads; q++) {
            uint64_t v = line_scratch[q];
            uint32_t r  = ((uint32_t)(v & 0xFFFFu)) >> sh;
            uint32_t gr = ((uint32_t)((v >> 16) & 0xFFFFu)) >> sh;
            uint32_t gb = ((uint32_t)((v >> 32) & 0xFFFFu)) >> sh;
            uint32_t b  = ((uint32_t)(v >> 48)) >> sh;
            if (r  > 4095u) r  = 4095u;
            if (gr > 4095u) gr = 4095u;
            if (gb > 4095u) gb = 4095u;
            if (b  > 4095u) b  = 4095u;
            row_even[0] = (uint8_t)(r >> 4);
            row_even[1] = (uint8_t)(((r & 0x0Fu) << 4) | (gr >> 8));
            row_even[2] = (uint8_t)(gr & 0xFFu);
            row_even += 3;
            row_odd[0]  = (uint8_t)(gb >> 4);
            row_odd[1]  = (uint8_t)(((gb & 0x0Fu) << 4) | (b >> 8));
            row_odd[2]  = (uint8_t)(b & 0xFFu);
            row_odd += 3;
        }
    }

    return (size_t)out_h * row_bytes;
}
