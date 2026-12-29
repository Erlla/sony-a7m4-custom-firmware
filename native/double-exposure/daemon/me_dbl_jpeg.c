/*
 * me_dbl_jpeg.c — Sony-Safe Streaming MCU-Row JPEG Codec + ARM64 NEON + Parallel Pipeline
 */
#if !defined(_WIN32)
#define _GNU_SOURCE
#endif

#include "me_dbl_jpeg.h"
#include "me_dbl_exif.h"
#include "../me_dbl_proto.h"

#include <stdlib.h>
#include <string.h>

#if defined(__aarch64__) || defined(__ARM_NEON)
#include <arm_neon.h>
#define ME_DBL_USE_NEON 1
#else
#define ME_DBL_USE_NEON 0
#endif

#if !defined(_WIN32)
#include <pthread.h>
#include <sched.h>
#include <unistd.h>
#else
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif

/* =========================================================================
 * Constants: ITU-T T.81 Zigzag, Annex K Quantization & Huffman Tables
 * ========================================================================= */
static const uint8_t k_zigzag[64] = {
     0,  1,  8, 16,  9,  2,  3, 10,
    17, 24, 32, 25, 18, 11,  4,  5,
    12, 19, 26, 33, 40, 48, 41, 34,
    27, 20, 13,  6,  7, 14, 21, 28,
    35, 42, 49, 56, 57, 50, 43, 36,
    29, 22, 15, 23, 30, 37, 44, 51,
    58, 59, 52, 45, 38, 31, 39, 46,
    53, 60, 61, 54, 47, 55, 62, 63
};

static const uint8_t k_std_luma_qt[64] = {
    16, 11, 10, 16,  24,  40,  51,  61,
    12, 12, 14, 19,  26,  58,  60,  55,
    14, 13, 16, 24,  40,  57,  69,  56,
    14, 17, 22, 29,  51,  87,  80,  62,
    18, 22, 37, 56,  68, 109, 103,  77,
    24, 35, 55, 64,  81, 104, 113,  92,
    49, 64, 78, 87, 103, 121, 120, 101,
    72, 92, 95, 98, 112, 100, 103,  99
};

static const uint8_t k_std_chroma_qt[64] = {
    17, 18, 24, 47, 99, 99, 99, 99,
    18, 21, 26, 66, 99, 99, 99, 99,
    24, 26, 56, 99, 99, 99, 99, 99,
    47, 66, 99, 99, 99, 99, 99, 99,
    99, 99, 99, 99, 99, 99, 99, 99,
    99, 99, 99, 99, 99, 99, 99, 99,
    99, 99, 99, 99, 99, 99, 99, 99,
    99, 99, 99, 99, 99, 99, 99, 99
};

static const uint8_t k_bits_dc_lum[16] = { 0,1,5,1,1,1,1,1,1,0,0,0,0,0,0,0 };
static const uint8_t k_val_dc_lum[12]  = { 0,1,2,3,4,5,6,7,8,9,10,11 };

static const uint8_t k_bits_dc_chr[16] = { 0,3,1,1,1,1,1,1,1,1,1,0,0,0,0,0 };
static const uint8_t k_val_dc_chr[12]  = { 0,1,2,3,4,5,6,7,8,9,10,11 };

static const uint8_t k_bits_ac_lum[16] = { 0,2,1,3,3,2,4,3,5,5,4,4,0,0,1,125 };
static const uint8_t k_val_ac_lum[162] = {
    0x01,0x02,0x03,0x00,0x04,0x11,0x05,0x12,0x21,0x31,0x41,0x06,0x13,0x51,0x61,0x07,
    0x22,0x71,0x14,0x32,0x81,0x91,0xa1,0x08,0x23,0x42,0xb1,0xc1,0x15,0x52,0xd1,0xf0,
    0x24,0x33,0x62,0x72,0x82,0x09,0x0a,0x16,0x17,0x18,0x19,0x1a,0x25,0x26,0x27,0x28,
    0x29,0x2a,0x34,0x35,0x36,0x37,0x38,0x39,0x3a,0x43,0x44,0x45,0x46,0x47,0x48,0x49,
    0x4a,0x53,0x54,0x55,0x56,0x57,0x58,0x59,0x5a,0x63,0x64,0x65,0x66,0x67,0x68,0x69,
    0x6a,0x73,0x74,0x75,0x76,0x77,0x78,0x79,0x7a,0x83,0x84,0x85,0x86,0x87,0x88,0x89,
    0x8a,0x92,0x93,0x94,0x95,0x96,0x97,0x98,0x99,0x9a,0xa2,0xa3,0xa4,0xa5,0xa6,0xa7,
    0xa8,0xa9,0xaa,0xb2,0xb3,0xb4,0xb5,0xb6,0xb7,0xb8,0xb9,0xba,0xc2,0xc3,0xc4,0xc5,
    0xc6,0xc7,0xc8,0xc9,0xca,0xd2,0xd3,0xd4,0xd5,0xd6,0xd7,0xd8,0xd9,0xda,0xe1,0xe2,
    0xe3,0xe4,0xe5,0xe6,0xe7,0xe8,0xe9,0xea,0xf1,0xf2,0xf3,0xf4,0xf5,0xf6,0xf7,0xf8,
    0xf9,0xfa
};

static const uint8_t k_bits_ac_chr[16] = { 0,2,1,2,4,4,3,4,7,5,4,4,0,1,2,119 };
static const uint8_t k_val_ac_chr[162] = {
    0x00,0x01,0x02,0x03,0x11,0x04,0x05,0x21,0x31,0x06,0x12,0x41,0x51,0x07,0x61,0x71,
    0x13,0x22,0x32,0x81,0x08,0x14,0x42,0x91,0xa1,0xb1,0xc1,0x09,0x23,0x33,0x52,0xf0,
    0x15,0x62,0x72,0xd1,0x0a,0x16,0x24,0x34,0xe1,0x25,0xf1,0x17,0x18,0x19,0x1a,0x26,
    0x27,0x28,0x29,0x2a,0x35,0x36,0x37,0x38,0x39,0x3a,0x43,0x44,0x45,0x46,0x47,0x48,
    0x49,0x4a,0x53,0x54,0x55,0x56,0x57,0x58,0x59,0x5a,0x63,0x64,0x65,0x66,0x67,0x68,
    0x69,0x6a,0x73,0x74,0x75,0x76,0x77,0x78,0x79,0x7a,0x82,0x83,0x84,0x85,0x86,0x87,
    0x88,0x89,0x8a,0x92,0x93,0x94,0x95,0x96,0x97,0x98,0x99,0x9a,0xa2,0xa3,0xa4,0xa5,
    0xa6,0xa7,0xa8,0xa9,0xaa,0xb2,0xb3,0xb4,0xb5,0xb6,0xb7,0xb8,0xb9,0xba,0xc2,0xc3,
    0xc4,0xc5,0xc6,0xc7,0xc8,0xc9,0xca,0xd2,0xd3,0xd4,0xd5,0xd6,0xd7,0xd8,0xd9,0xda,
    0xe2,0xe3,0xe4,0xe5,0xe6,0xe7,0xe8,0xe9,0xea,0xf2,0xf3,0xf4,0xf5,0xf6,0xf7,0xf8,
    0xf9,0xfa
};

/* =========================================================================
 * Inline Helpers
 * ========================================================================= */
static inline uint8_t clamp_u8(int32_t v) {
    if (v < 0) return 0u;
    if (v > 255) return 255u;
    return (uint8_t)v;
}

static int seek64_j(FILE *fp, uint64_t off) {
#if defined(_WIN32)
    return _fseeki64(fp, (long long)off, SEEK_SET);
#else
    return fseeko(fp, (off_t)off, SEEK_SET);
#endif
}

static uint64_t file_size64_j(FILE *fp) {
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

static void pin_current_thread_cpu(int cpu_id) {
#if !defined(_WIN32)
    /* Pin to requested CPU in [0..2]; NEVER touch RT-shielded CPU 3 */
    if (cpu_id < 0 || cpu_id > 2) return;
    cpu_set_t set;
    CPU_ZERO(&set);
    CPU_SET(cpu_id, &set);
    (void)sched_setaffinity(0, sizeof(set), &set);
#else
    (void)cpu_id;
#endif
}

/* =========================================================================
 * Buffered Stream Reader
 * ========================================================================= */
static int jdec_fill_io(me_dbl_jdec_t *dec) {
    dec->io_pos = 0;
    dec->io_len = 0;
    if (dec->stream_pos >= dec->stream_end) return 0;
    uint64_t rem = dec->stream_end - dec->stream_pos;
    size_t want = rem < ME_DBL_JDEC_IO_BUF_SIZE ? (size_t)rem : ME_DBL_JDEC_IO_BUF_SIZE;
    size_t got = fread(dec->io_buf, 1u, want, dec->fp);
    dec->io_len = got;
    dec->stream_pos += got;
    return got > 0;
}

static inline int jdec_get_byte(me_dbl_jdec_t *dec) {
    if (dec->io_pos >= dec->io_len) {
        if (!jdec_fill_io(dec)) return -1;
    }
    return (int)dec->io_buf[dec->io_pos++];
}

static int jdec_read_exact(me_dbl_jdec_t *dec, uint8_t *dst, size_t n) {
    while (n > 0) {
        if (dec->io_pos >= dec->io_len) {
            if (!jdec_fill_io(dec)) return 0;
        }
        size_t avail = dec->io_len - dec->io_pos;
        size_t take = avail < n ? avail : n;
        memcpy(dst, dec->io_buf + dec->io_pos, take);
        dec->io_pos += take;
        dst += take;
        n -= take;
    }
    return 1;
}

static int jdec_skip_bytes(me_dbl_jdec_t *dec, size_t n) {
    while (n > 0) {
        size_t avail = dec->io_len - dec->io_pos;
        if (avail >= n) {
            dec->io_pos += n;
            return 1;
        }
        n -= avail;
        dec->io_pos = dec->io_len;
        if (n >= ME_DBL_JDEC_IO_BUF_SIZE) {
            if (dec->stream_pos + n > dec->stream_end) {
                dec->stream_pos = dec->stream_end;
                return 0;
            }
            dec->stream_pos += n;
            if (seek64_j(dec->fp, dec->stream_pos) != 0) return 0;
            return 1;
        }
        if (!jdec_fill_io(dec)) return 0;
    }
    return 1;
}

/* =========================================================================
 * Huffman Table Builder (Decoder)
 * ========================================================================= */
static int build_huff_dec(me_dbl_huff_dec_t *ht, const uint8_t bits[16], const uint8_t *vals, int total) {
    if (total < 0 || total > 256) return -1;
    memset(ht, 0, sizeof(*ht));
    memcpy(ht->huffval, vals, (size_t)total);

    int32_t code = 0;
    int idx = 0;
    for (int len = 1; len <= 16; ++len) {
        int cnt = bits[len - 1];
        if (cnt == 0) {
            ht->maxcode[len] = -1;
            ht->valoffset[len] = 0;
        } else {
            ht->valoffset[len] = idx - code;
            for (int k = 0; k < cnt; ++k) {
                if (idx >= total || code >= (1 << len)) return -1;
                if (len <= (int)ME_DBL_JDEC_FAST_BITS) {
                    int shift = (int)ME_DBL_JDEC_FAST_BITS - len;
                    int base = code << shift;
                    int span = 1 << shift;
                    uint8_t sym = vals[idx];
                    for (int f = 0; f < span; ++f) {
                        ht->fast_sym[base + f] = sym;
                        ht->fast_len[base + f] = (uint8_t)len;
                    }
                }
                code++;
                idx++;
            }
            ht->maxcode[len] = code - 1;
        }
        code <<= 1;
    }
    ht->valid = 1u;
    return 0;
}

static void load_default_huff_tables(me_dbl_jdec_t *dec) {
    if (!dec->dc_tab[0].valid) build_huff_dec(&dec->dc_tab[0], k_bits_dc_lum, k_val_dc_lum, 12);
    if (!dec->dc_tab[1].valid) build_huff_dec(&dec->dc_tab[1], k_bits_dc_chr, k_val_dc_chr, 12);
    if (!dec->ac_tab[0].valid) build_huff_dec(&dec->ac_tab[0], k_bits_ac_lum, k_val_ac_lum, 162);
    if (!dec->ac_tab[1].valid) build_huff_dec(&dec->ac_tab[1], k_bits_ac_chr, k_val_ac_chr, 162);
}

/* =========================================================================
 * Bitstream Reader (MSB-aligned 64-bit bitbuf)
 * ========================================================================= */
static inline void jdec_refill(me_dbl_jdec_t *dec) {
    while (dec->bitcnt <= 56) {
        if (dec->marker_hit || dec->eof_hit) {
            dec->bitcnt += 8;
            dec->eof_pad_bits += 8;
            continue;
        }
        int b = jdec_get_byte(dec);
        if (b < 0) {
            dec->eof_hit = 1u;
            dec->bitcnt += 8;
            dec->eof_pad_bits += 8;
            continue;
        }
        if (b == 0xFF) {
            int b2;
            do {
                b2 = jdec_get_byte(dec);
            } while (b2 == 0xFF);
            if (b2 < 0) {
                dec->eof_hit = 1u;
                dec->bitcnt += 8;
                dec->eof_pad_bits += 8;
                continue;
            }
            if (b2 == 0x00) {
                dec->bitbuf |= ((uint64_t)0xFFu) << (56 - dec->bitcnt);
                dec->bitcnt += 8;
            } else {
                dec->marker_hit = 1u;
                dec->pending_marker = (uint8_t)b2;
                if (b2 == 0xD9) dec->saw_eoi = 1u;
                dec->bitcnt += 8;
                dec->eof_pad_bits += 8;
            }
        } else {
            dec->bitbuf |= ((uint64_t)(uint8_t)b) << (56 - dec->bitcnt);
            dec->bitcnt += 8;
        }
    }
}

static inline int jdec_huff_decode(me_dbl_jdec_t *dec, const me_dbl_huff_dec_t *ht) {
    if (dec->bitcnt < 16) jdec_refill(dec);
    uint32_t idx = (uint32_t)(dec->bitbuf >> (64u - ME_DBL_JDEC_FAST_BITS));
    uint8_t flen = ht->fast_len[idx];
    if (flen) {
        dec->bitbuf <<= flen;
        dec->bitcnt -= flen;
        return (int)ht->fast_sym[idx];
    }
    for (int len = (int)ME_DBL_JDEC_FAST_BITS + 1; len <= 16; ++len) {
        int32_t code = (int32_t)(dec->bitbuf >> (64 - len));
        if (ht->maxcode[len] >= 0 && code <= ht->maxcode[len]) {
            dec->bitbuf <<= len;
            dec->bitcnt -= len;
            int vidx = ht->valoffset[len] + code;
            if (vidx < 0 || vidx >= 256) return -1;
            return (int)ht->huffval[vidx];
        }
    }
    return -1;
}

static inline int32_t jdec_receive_extend(me_dbl_jdec_t *dec, int s) {
    if (s == 0) return 0;
    if (dec->bitcnt < s) jdec_refill(dec);
    uint32_t v = (uint32_t)(dec->bitbuf >> (64 - s));
    dec->bitbuf <<= s;
    dec->bitcnt -= s;
    uint32_t thresh = 1u << (s - 1);
    if (v < thresh) {
        return (int32_t)v - (int32_t)((1u << s) - 1u);
    }
    return (int32_t)v;
}

static inline void jdec_skip_bits(me_dbl_jdec_t *dec, int s) {
    if (s == 0) return;
    if (dec->bitcnt < s) jdec_refill(dec);
    dec->bitbuf <<= s;
    dec->bitcnt -= s;
}

/* =========================================================================
 * Exact Integer 8x8 IDCT (IJG jidctislow: CONST_BITS=13, PASS1_BITS=2)
 * ========================================================================= */
#define IDCT_DESCALE(x, n) (((x) + (1 << ((n) - 1))) >> (n))

static void idct_8x8(const int32_t coef[64], uint8_t out[64]) {
    int32_t ws[64];

    /* Pass 1: rows */
    for (int r = 0; r < 8; ++r) {
        const int32_t *in = coef + r * 8;
        int32_t *w = ws + r * 8;

        if ((in[1] | in[2] | in[3] | in[4] | in[5] | in[6] | in[7]) == 0) {
            int32_t dc = in[0] << 2;
            w[0] = dc; w[1] = dc; w[2] = dc; w[3] = dc;
            w[4] = dc; w[5] = dc; w[6] = dc; w[7] = dc;
            continue;
        }

        int32_t z2 = in[2], z3 = in[6];
        int32_t z1 = (z2 + z3) * 4433;
        int32_t tmp2 = z1 + z3 * (-15137);
        int32_t tmp3 = z1 + z2 * 6270;

        z2 = in[0]; z3 = in[4];
        int32_t tmp0 = (z2 + z3) << 13;
        int32_t tmp1 = (z2 - z3) << 13;

        int32_t tmp10 = tmp0 + tmp3;
        int32_t tmp13 = tmp0 - tmp3;
        int32_t tmp11 = tmp1 + tmp2;
        int32_t tmp12 = tmp1 - tmp2;

        tmp0 = in[7]; tmp1 = in[5]; tmp2 = in[3]; tmp3 = in[1];
        z1 = tmp0 + tmp3;
        z2 = tmp1 + tmp2;
        z3 = tmp0 + tmp2;
        int32_t z4 = tmp1 + tmp3;
        int32_t z5 = (z3 + z4) * 9633;

        tmp0 *= 2446;
        tmp1 *= 16819;
        tmp2 *= 25172;
        tmp3 *= 12299;
        z1 *= (-7373);
        z2 *= (-20995);
        z3 *= (-16069);
        z4 *= (-3196);

        z3 += z5;
        z4 += z5;

        tmp0 += z1 + z3;
        tmp1 += z2 + z4;
        tmp2 += z2 + z3;
        tmp3 += z1 + z4;

        w[0] = IDCT_DESCALE(tmp10 + tmp3, 11);
        w[7] = IDCT_DESCALE(tmp10 - tmp3, 11);
        w[1] = IDCT_DESCALE(tmp11 + tmp2, 11);
        w[6] = IDCT_DESCALE(tmp11 - tmp2, 11);
        w[2] = IDCT_DESCALE(tmp12 + tmp1, 11);
        w[5] = IDCT_DESCALE(tmp12 - tmp1, 11);
        w[3] = IDCT_DESCALE(tmp13 + tmp0, 11);
        w[4] = IDCT_DESCALE(tmp13 - tmp0, 11);
    }

    /* Pass 2: columns */
    for (int c = 0; c < 8; ++c) {
        const int32_t *w = ws + c;
        uint8_t *o = out + c;

        if ((w[8] | w[16] | w[24] | w[32] | w[40] | w[48] | w[56]) == 0) {
            uint8_t dc = clamp_u8(IDCT_DESCALE(w[0], 5) + 128);
            o[0] = dc; o[8] = dc; o[16] = dc; o[24] = dc;
            o[32] = dc; o[40] = dc; o[48] = dc; o[56] = dc;
            continue;
        }

        int32_t z2 = w[16], z3 = w[48];
        int32_t z1 = (z2 + z3) * 4433;
        int32_t tmp2 = z1 + z3 * (-15137);
        int32_t tmp3 = z1 + z2 * 6270;

        int32_t tmp0 = (w[0] + w[32]) << 13;
        int32_t tmp1 = (w[0] - w[32]) << 13;

        int32_t tmp10 = tmp0 + tmp3;
        int32_t tmp13 = tmp0 - tmp3;
        int32_t tmp11 = tmp1 + tmp2;
        int32_t tmp12 = tmp1 - tmp2;

        tmp0 = w[56]; tmp1 = w[40]; tmp2 = w[24]; tmp3 = w[8];
        z1 = tmp0 + tmp3;
        z2 = tmp1 + tmp2;
        z3 = tmp0 + tmp2;
        int32_t z4 = tmp1 + tmp3;
        int32_t z5 = (z3 + z4) * 9633;

        tmp0 *= 2446;
        tmp1 *= 16819;
        tmp2 *= 25172;
        tmp3 *= 12299;
        z1 *= (-7373);
        z2 *= (-20995);
        z3 *= (-16069);
        z4 *= (-3196);

        z3 += z5;
        z4 += z5;

        tmp0 += z1 + z3;
        tmp1 += z2 + z4;
        tmp2 += z2 + z3;
        tmp3 += z1 + z4;

        o[0]  = clamp_u8(IDCT_DESCALE(tmp10 + tmp3, 18) + 128);
        o[56] = clamp_u8(IDCT_DESCALE(tmp10 - tmp3, 18) + 128);
        o[8]  = clamp_u8(IDCT_DESCALE(tmp11 + tmp2, 18) + 128);
        o[48] = clamp_u8(IDCT_DESCALE(tmp11 - tmp2, 18) + 128);
        o[16] = clamp_u8(IDCT_DESCALE(tmp12 + tmp1, 18) + 128);
        o[40] = clamp_u8(IDCT_DESCALE(tmp12 - tmp1, 18) + 128);
        o[24] = clamp_u8(IDCT_DESCALE(tmp13 + tmp0, 18) + 128);
        o[32] = clamp_u8(IDCT_DESCALE(tmp13 - tmp0, 18) + 128);
    }
}

/* =========================================================================
 * Exact Integer 8x8 FDCT (IJG jfdctislow: CONST_BITS=13, PASS1_BITS=2)
 * Outputs coefficients scaled by 8x (exact inverse of idct_8x8).
 * ========================================================================= */
static void fdct_8x8(const int16_t in[64], int32_t out[64]) {
    int32_t ws[64];

    /* Pass 1: rows */
    for (int r = 0; r < 8; ++r) {
        const int16_t *d = in + r * 8;
        int32_t *w = ws + r * 8;

        int32_t tmp0 = d[0] + d[7];
        int32_t tmp7 = d[0] - d[7];
        int32_t tmp1 = d[1] + d[6];
        int32_t tmp6 = d[1] - d[6];
        int32_t tmp2 = d[2] + d[5];
        int32_t tmp5 = d[2] - d[5];
        int32_t tmp3 = d[3] + d[4];
        int32_t tmp4 = d[3] - d[4];

        int32_t tmp10 = tmp0 + tmp3;
        int32_t tmp13 = tmp0 - tmp3;
        int32_t tmp11 = tmp1 + tmp2;
        int32_t tmp12 = tmp1 - tmp2;

        w[0] = (tmp10 + tmp11) << 2;
        w[4] = (tmp10 - tmp11) << 2;

        int32_t z1 = (tmp12 + tmp13) * 4433;
        w[2] = IDCT_DESCALE(z1 + tmp13 * 6270, 11);
        w[6] = IDCT_DESCALE(z1 + tmp12 * (-15137), 11);

        z1 = tmp4 + tmp7;
        int32_t z2 = tmp5 + tmp6;
        int32_t z3 = tmp4 + tmp6;
        int32_t z4 = tmp5 + tmp7;
        int32_t z5 = (z3 + z4) * 9633;

        tmp4 *= 2446;
        tmp5 *= 16819;
        tmp6 *= 25172;
        tmp7 *= 12299;
        z1 *= (-7373);
        z2 *= (-20995);
        z3 *= (-16069);
        z4 *= (-3196);

        z3 += z5;
        z4 += z5;

        w[7] = IDCT_DESCALE(tmp4 + z1 + z3, 11);
        w[5] = IDCT_DESCALE(tmp5 + z2 + z4, 11);
        w[3] = IDCT_DESCALE(tmp6 + z2 + z3, 11);
        w[1] = IDCT_DESCALE(tmp7 + z1 + z4, 11);
    }

    /* Pass 2: columns */
    for (int c = 0; c < 8; ++c) {
        const int32_t *w = ws + c;
        int32_t *o = out + c;

        int32_t tmp0 = w[0] + w[56];
        int32_t tmp7 = w[0] - w[56];
        int32_t tmp1 = w[8] + w[48];
        int32_t tmp6 = w[8] - w[48];
        int32_t tmp2 = w[16] + w[40];
        int32_t tmp5 = w[16] - w[40];
        int32_t tmp3 = w[24] + w[32];
        int32_t tmp4 = w[24] - w[32];

        int32_t tmp10 = tmp0 + tmp3;
        int32_t tmp13 = tmp0 - tmp3;
        int32_t tmp11 = tmp1 + tmp2;
        int32_t tmp12 = tmp1 - tmp2;

        o[0]  = IDCT_DESCALE(tmp10 + tmp11, 2);
        o[32] = IDCT_DESCALE(tmp10 - tmp11, 2);

        int32_t z1 = (tmp12 + tmp13) * 4433;
        o[16] = IDCT_DESCALE(z1 + tmp13 * 6270, 15);
        o[48] = IDCT_DESCALE(z1 + tmp12 * (-15137), 15);

        z1 = tmp4 + tmp7;
        int32_t z2 = tmp5 + tmp6;
        int32_t z3 = tmp4 + tmp6;
        int32_t z4 = tmp5 + tmp7;
        int32_t z5 = (z3 + z4) * 9633;

        tmp4 *= 2446;
        tmp5 *= 16819;
        tmp6 *= 25172;
        tmp7 *= 12299;
        z1 *= (-7373);
        z2 *= (-20995);
        z3 *= (-16069);
        z4 *= (-3196);

        z3 += z5;
        z4 += z5;

        o[56] = IDCT_DESCALE(tmp4 + z1 + z3, 15);
        o[40] = IDCT_DESCALE(tmp5 + z2 + z4, 15);
        o[24] = IDCT_DESCALE(tmp6 + z2 + z3, 15);
        o[8]  = IDCT_DESCALE(tmp7 + z1 + z4, 15);
    }
}

/* =========================================================================
 * JPEG Header Parsing (SOF0/SOF1, DQT, DHT, DRI, SOS; skips ALL APPn/COM)
 * ========================================================================= */
static int parse_dqt(me_dbl_jdec_t *dec, size_t len) {
    while (len > 0) {
        int info = jdec_get_byte(dec);
        if (info < 0) return ME_DBL_ERR_TRUNCATED;
        len--;
        int pq = (info >> 4) & 0xF;
        int tq = info & 0xF;
        if (tq > 3 || (pq != 0 && pq != 1)) return ME_DBL_ERR_JPEG_PARSE;
        size_t need = (pq == 0) ? 64u : 128u;
        if (len < need) return ME_DBL_ERR_JPEG_PARSE;
        uint8_t raw[128];
        if (!jdec_read_exact(dec, raw, need)) return ME_DBL_ERR_TRUNCATED;
        len -= need;
        for (int i = 0; i < 64; ++i) {
            uint16_t v = (pq == 0)
                ? (uint16_t)raw[i]
                : (uint16_t)(((uint16_t)raw[2 * i] << 8) | raw[2 * i + 1]);
            if (v == 0) v = 1;
            dec->qtable[tq][k_zigzag[i]] = v;
        }
        dec->qtable_valid[tq] = 1u;
    }
    return ME_DBL_OK;
}

static int parse_dht(me_dbl_jdec_t *dec, size_t len) {
    while (len > 0) {
        if (len < 17u) return ME_DBL_ERR_JPEG_PARSE;
        int tc_th = jdec_get_byte(dec);
        if (tc_th < 0) return ME_DBL_ERR_TRUNCATED;
        len--;
        int tc = (tc_th >> 4) & 0xF;
        int th = tc_th & 0xF;
        if ((tc != 0 && tc != 1) || th > 3) return ME_DBL_ERR_JPEG_PARSE;

        uint8_t bits[16];
        if (!jdec_read_exact(dec, bits, 16u)) return ME_DBL_ERR_TRUNCATED;
        len -= 16u;
        int total = 0;
        for (int i = 0; i < 16; ++i) total += bits[i];
        if (total > 256 || (size_t)total > len) return ME_DBL_ERR_JPEG_PARSE;

        uint8_t vals[256];
        if (total > 0 && !jdec_read_exact(dec, vals, (size_t)total)) return ME_DBL_ERR_TRUNCATED;
        len -= (size_t)total;

        me_dbl_huff_dec_t *ht = (tc == 0) ? &dec->dc_tab[th] : &dec->ac_tab[th];
        if (build_huff_dec(ht, bits, vals, total) != 0) return ME_DBL_ERR_JPEG_PARSE;
    }
    return ME_DBL_OK;
}

static int parse_sof(me_dbl_jdec_t *dec, size_t len) {
    if (len < 6u) return ME_DBL_ERR_JPEG_PARSE;
    uint8_t hdr[6];
    if (!jdec_read_exact(dec, hdr, 6u)) return ME_DBL_ERR_TRUNCATED;
    uint8_t prec = hdr[0];
    uint16_t h = (uint16_t)(((uint16_t)hdr[1] << 8) | hdr[2]);
    uint16_t w = (uint16_t)(((uint16_t)hdr[3] << 8) | hdr[4]);
    uint8_t nc = hdr[5];

    if (prec != 8u) return ME_DBL_ERR_JPEG_UNSUP;
    if (w == 0u || h == 0u || w > 16384u || h > 16384u) return ME_DBL_ERR_JPEG_UNSUP;
    if (nc != 1u && nc != 3u) return ME_DBL_ERR_JPEG_UNSUP;
    if (len != (size_t)(6u + 3u * nc)) return ME_DBL_ERR_JPEG_PARSE;

    dec->width = w;
    dec->height = h;
    dec->num_comp = nc;
    dec->max_h = 1u;
    dec->max_v = 1u;

    uint32_t total_blocks = 0;
    for (int i = 0; i < (int)nc; ++i) {
        uint8_t c[3];
        if (!jdec_read_exact(dec, c, 3u)) return ME_DBL_ERR_TRUNCATED;
        uint8_t hs = (uint8_t)(c[1] >> 4);
        uint8_t vs = (uint8_t)(c[1] & 0xFu);
        uint8_t tq = c[2];
        if (hs == 0u || hs > 4u || vs == 0u || vs > 4u || tq > 3u) return ME_DBL_ERR_JPEG_UNSUP;
        for (int j = 0; j < i; ++j) {
            if (dec->comp[j].id == c[0]) return ME_DBL_ERR_JPEG_PARSE;
        }
        dec->comp[i].id = c[0];
        dec->comp[i].h_samp = hs;
        dec->comp[i].v_samp = vs;
        dec->comp[i].tq = tq;
        if (hs > dec->max_h) dec->max_h = hs;
        if (vs > dec->max_v) dec->max_v = vs;
        total_blocks += (uint32_t)hs * (uint32_t)vs;
    }
    if (total_blocks > 10u) return ME_DBL_ERR_JPEG_UNSUP;

    /* Validate sampling factors divide max_h / max_v */
    for (int i = 0; i < (int)nc; ++i) {
        if ((dec->max_h % dec->comp[i].h_samp) != 0 ||
            (dec->max_v % dec->comp[i].v_samp) != 0) {
            return ME_DBL_ERR_JPEG_UNSUP;
        }
    }

    dec->mcu_w = (uint16_t)(dec->max_h * 8u);
    dec->mcu_h = (uint16_t)(dec->max_v * 8u);
    dec->mcu_cols = ((uint32_t)w + dec->mcu_w - 1u) / dec->mcu_w;
    dec->mcu_rows = ((uint32_t)h + dec->mcu_h - 1u) / dec->mcu_h;
    return ME_DBL_OK;
}

static int parse_sos(me_dbl_jdec_t *dec, size_t len) {
    if (dec->width == 0u || len < 4u) return ME_DBL_ERR_JPEG_PARSE;
    int ns = jdec_get_byte(dec);
    if (ns < 0) return ME_DBL_ERR_TRUNCATED;
    if (ns != (int)dec->num_comp) return ME_DBL_ERR_JPEG_UNSUP;
    if (len != (size_t)(1 + 2 * ns + 3)) return ME_DBL_ERR_JPEG_PARSE;

    dec->scan_num_comp = (uint8_t)ns;
    uint8_t seen[3] = { 0u, 0u, 0u };
    for (int i = 0; i < ns; ++i) {
        uint8_t b[2];
        if (!jdec_read_exact(dec, b, 2u)) return ME_DBL_ERR_TRUNCATED;
        int found = -1;
        for (int c = 0; c < (int)dec->num_comp; ++c) {
            if (dec->comp[c].id == b[0]) {
                found = c;
                break;
            }
        }
        if (found < 0 || seen[found]) return ME_DBL_ERR_JPEG_PARSE;
        seen[found] = 1u;
        uint8_t td = (uint8_t)(b[1] >> 4);
        uint8_t ta = (uint8_t)(b[1] & 0xFu);
        if (td > 3u || ta > 3u) return ME_DBL_ERR_JPEG_PARSE;
        dec->comp[found].td = td;
        dec->comp[found].ta = ta;
        dec->comp[found].dc_pred = 0;
        dec->scan_comp_idx[i] = (uint8_t)found;
    }

    uint8_t spec[3];
    if (!jdec_read_exact(dec, spec, 3u)) return ME_DBL_ERR_TRUNCATED;
    if (spec[0] != 0u || spec[1] != 63u || spec[2] != 0u) return ME_DBL_ERR_JPEG_UNSUP;

    load_default_huff_tables(dec);
    for (int i = 0; i < ns; ++i) {
        int c = dec->scan_comp_idx[i];
        if (!dec->qtable_valid[dec->comp[c].tq] ||
            !dec->dc_tab[dec->comp[c].td].valid ||
            !dec->ac_tab[dec->comp[c].ta].valid) {
            return ME_DBL_ERR_JPEG_PARSE;
        }
    }

    /* Reset bit reader for entropy-coded scan */
    dec->bitbuf = 0;
    dec->bitcnt = 0;
    dec->eof_pad_bits = 0;
    dec->eof_hit = 0;
    dec->marker_hit = 0;
    dec->pending_marker = 0;
    dec->saw_eoi = 0;
    dec->cur_mcu_row = 0;
    dec->mcus_until_rst = dec->restart_interval;
    return ME_DBL_OK;
}

int me_dbl_jdec_open_fp(me_dbl_jdec_t *dec, FILE *fp, uint64_t start_off, uint64_t max_len) {
    memset(dec, 0, sizeof(*dec));
    if (!fp) return ME_DBL_ERR_IO;

    uint64_t fsz = file_size64_j(fp);
    if (start_off >= fsz) return ME_DBL_ERR_IO;
    uint64_t avail = fsz - start_off;
    uint64_t span = (max_len > 0u && max_len < avail) ? max_len : avail;

    dec->fp = fp;
    dec->owns_fp = 0;
    dec->stream_start = start_off;
    dec->stream_pos = start_off;
    dec->stream_end = start_off + span;

    dec->io_buf = (uint8_t *)malloc(ME_DBL_JDEC_IO_BUF_SIZE);
    if (!dec->io_buf) return ME_DBL_ERR_NOMEM;

    if (seek64_j(fp, start_off) != 0) {
        me_dbl_jdec_close(dec);
        return ME_DBL_ERR_IO;
    }

    uint8_t soi[2];
    if (!jdec_read_exact(dec, soi, 2u) || soi[0] != 0xFFu || soi[1] != 0xD8u) {
        me_dbl_jdec_close(dec);
        return ME_DBL_ERR_JPEG_PARSE;
    }

    int got_sof = 0;
    for (;;) {
        int b = jdec_get_byte(dec);
        if (b < 0) {
            me_dbl_jdec_close(dec);
            return ME_DBL_ERR_TRUNCATED;
        }
        if (b != 0xFF) continue;

        int m;
        do {
            m = jdec_get_byte(dec);
            if (m < 0) {
                me_dbl_jdec_close(dec);
                return ME_DBL_ERR_TRUNCATED;
            }
        } while (m == 0xFF);

        if (m == 0x00 || m == 0x01 || (m >= 0xD0 && m <= 0xD7)) continue;
        if (m == 0xD9) {
            me_dbl_jdec_close(dec);
            return ME_DBL_ERR_JPEG_PARSE;
        }

        uint8_t lb[2];
        if (!jdec_read_exact(dec, lb, 2u)) {
            me_dbl_jdec_close(dec);
            return ME_DBL_ERR_TRUNCATED;
        }
        uint16_t sl = (uint16_t)(((uint16_t)lb[0] << 8) | lb[1]);
        if (sl < 2u) {
            me_dbl_jdec_close(dec);
            return ME_DBL_ERR_JPEG_PARSE;
        }
        size_t payload = (size_t)(sl - 2u);
        int rc = ME_DBL_OK;

        if (m == 0xC0 || m == 0xC1) {
            rc = parse_sof(dec, payload);
            if (rc == ME_DBL_OK) got_sof = 1;
        } else if (m == 0xC2 || m == 0xC3 || (m >= 0xC5 && m <= 0xCF && m != 0xC4 && m != 0xC8 && m != 0xCC)) {
            rc = ME_DBL_ERR_JPEG_UNSUP; /* Progressive / Lossless / Arithmetic unsupported */
        } else if (m == 0xDB) {
            rc = parse_dqt(dec, payload);
        } else if (m == 0xC4) {
            rc = parse_dht(dec, payload);
        } else if (m == 0xDD) {
            if (payload != 2u) {
                rc = ME_DBL_ERR_JPEG_PARSE;
            } else {
                uint8_t dr[2];
                if (!jdec_read_exact(dec, dr, 2u)) rc = ME_DBL_ERR_TRUNCATED;
                else dec->restart_interval = (uint16_t)(((uint16_t)dr[0] << 8) | dr[1]);
            }
        } else if (m == 0xDA) {
            if (!got_sof) {
                rc = ME_DBL_ERR_JPEG_PARSE;
            } else {
                rc = parse_sos(dec, payload);
                if (rc == ME_DBL_OK) return ME_DBL_OK;
            }
        } else {
            /* Skip ALL APP0..APP15 (including Sony APP1 EXIF/XMP & APP2 MPF/ICC), COM, etc. */
            if (!jdec_skip_bytes(dec, payload)) rc = ME_DBL_ERR_TRUNCATED;
        }

        if (rc != ME_DBL_OK) {
            me_dbl_jdec_close(dec);
            return rc;
        }
    }
}

int me_dbl_jdec_open_file(me_dbl_jdec_t *dec, const char *path,
                          uint64_t start_off, uint64_t max_len) {
    memset(dec, 0, sizeof(*dec));
    if (!path) return ME_DBL_ERR_BAD_REQ;
    FILE *fp = fopen(path, "rb");
    if (!fp) return ME_DBL_ERR_IO;
    int rc = me_dbl_jdec_open_fp(dec, fp, start_off, max_len);
    if (rc != ME_DBL_OK) {
        fclose(fp);
        return rc;
    }
    dec->owns_fp = 1;
    return ME_DBL_OK;
}

void me_dbl_jdec_close(me_dbl_jdec_t *dec) {
    if (!dec) return;
    free(dec->io_buf);
    dec->io_buf = NULL;
    if (dec->owns_fp && dec->fp) {
        fclose(dec->fp);
    }
    dec->fp = NULL;
    dec->owns_fp = 0;
}

/* =========================================================================
 * Decode 8x8 Block (Full IDCT or DC-Only) + Restart Handling
 * ========================================================================= */
static int jdec_handle_restart(me_dbl_jdec_t *dec) {
    for (int c = 0; c < (int)dec->num_comp; ++c) {
        dec->comp[c].dc_pred = 0;
    }
    dec->bitbuf = 0;
    dec->bitcnt = 0;
    dec->eof_pad_bits = 0;

    if (dec->marker_hit) {
        if (dec->pending_marker >= 0xD0u && dec->pending_marker <= 0xD7u) {
            dec->marker_hit = 0;
            dec->pending_marker = 0;
            dec->mcus_until_rst = dec->restart_interval;
            return ME_DBL_OK;
        }
        /* Unexpected EOI or other marker mid-stream */
        return ME_DBL_ERR_TRUNCATED;
    }

    /* Scan forward for FF D0..D7 */
    for (;;) {
        int b = jdec_get_byte(dec);
        if (b < 0) return ME_DBL_ERR_TRUNCATED;
        if (b != 0xFF) continue;
        int m;
        do {
            m = jdec_get_byte(dec);
            if (m < 0) return ME_DBL_ERR_TRUNCATED;
        } while (m == 0xFF);
        if (m >= 0xD0 && m <= 0xD7) {
            dec->mcus_until_rst = dec->restart_interval;
            return ME_DBL_OK;
        }
        if (m == 0xD9) {
            dec->saw_eoi = 1u;
            return ME_DBL_ERR_TRUNCATED;
        }
    }
}

static int jdec_decode_block_full(me_dbl_jdec_t *dec, int comp_idx, uint8_t out[64]) {
    me_dbl_comp_info_t *ci = &dec->comp[comp_idx];
    const me_dbl_huff_dec_t *dc_ht = &dec->dc_tab[ci->td];
    const me_dbl_huff_dec_t *ac_ht = &dec->ac_tab[ci->ta];
    const uint16_t *qt = dec->qtable[ci->tq];

    int32_t coef[64];
    memset(coef, 0, sizeof(coef));

    int s = jdec_huff_decode(dec, dc_ht);
    if (s < 0 || s > 15) return ME_DBL_ERR_JPEG_PARSE;
    int32_t diff = jdec_receive_extend(dec, s);
    int64_t dc_sum = (int64_t)ci->dc_pred + (int64_t)diff;
    if (dc_sum < -32768) dc_sum = -32768;
    else if (dc_sum > 32767) dc_sum = 32767;
    ci->dc_pred = (int32_t)dc_sum;
    int64_t dc_q = (int64_t)ci->dc_pred * (int64_t)qt[0];
    if (dc_q < -32768) dc_q = -32768;
    else if (dc_q > 32767) dc_q = 32767;
    coef[0] = (int32_t)dc_q;

    int k = 1;
    while (k < 64) {
        int rs = jdec_huff_decode(dec, ac_ht);
        if (rs < 0) return ME_DBL_ERR_JPEG_PARSE;
        int r = rs >> 4;
        int sz = rs & 0xF;
        if (sz == 0) {
            if (r == 15) {
                k += 16;
                continue;
            }
            break; /* EOB */
        }
        k += r;
        if (k >= 64) return ME_DBL_ERR_JPEG_PARSE;
        int32_t ac = jdec_receive_extend(dec, sz);
        uint8_t pos = k_zigzag[k];
        int64_t ac_q = (int64_t)ac * (int64_t)qt[pos];
        if (ac_q < -32768) ac_q = -32768;
        else if (ac_q > 32767) ac_q = 32767;
        coef[pos] = (int32_t)ac_q;
        k++;
    }

    if (dec->eof_hit && dec->bitcnt < dec->eof_pad_bits) {
        return ME_DBL_ERR_TRUNCATED;
    }

    idct_8x8(coef, out);
    return ME_DBL_OK;
}

static int jdec_decode_block_dc_only(me_dbl_jdec_t *dec, int comp_idx, uint8_t *out_dc) {
    me_dbl_comp_info_t *ci = &dec->comp[comp_idx];
    const me_dbl_huff_dec_t *dc_ht = &dec->dc_tab[ci->td];
    const me_dbl_huff_dec_t *ac_ht = &dec->ac_tab[ci->ta];
    const uint16_t *qt = dec->qtable[ci->tq];

    int s = jdec_huff_decode(dec, dc_ht);
    if (s < 0 || s > 15) return ME_DBL_ERR_JPEG_PARSE;
    int32_t diff = jdec_receive_extend(dec, s);
    int64_t dc_sum = (int64_t)ci->dc_pred + (int64_t)diff;
    if (dc_sum < -32768) dc_sum = -32768;
    else if (dc_sum > 32767) dc_sum = 32767;
    ci->dc_pred = (int32_t)dc_sum;
    int64_t dc_q = (int64_t)ci->dc_pred * (int64_t)qt[0];
    if (dc_q < -32768) dc_q = -32768;
    else if (dc_q > 32767) dc_q = 32767;
    int32_t dc_val = (int32_t)dc_q;
    *out_dc = clamp_u8(((dc_val + 4) >> 3) + 128);

    /* Skip all 63 AC coefficients (no dequant, no IDCT) */
    int k = 1;
    while (k < 64) {
        int rs = jdec_huff_decode(dec, ac_ht);
        if (rs < 0) return ME_DBL_ERR_JPEG_PARSE;
        int r = rs >> 4;
        int sz = rs & 0xF;
        if (sz == 0) {
            if (r == 15) {
                k += 16;
                continue;
            }
            break;
        }
        k += r;
        if (k >= 64) return ME_DBL_ERR_JPEG_PARSE;
        jdec_skip_bits(dec, sz);
        k++;
    }

    if (dec->eof_hit && dec->bitcnt < dec->eof_pad_bits) {
        return ME_DBL_ERR_TRUNCATED;
    }
    return ME_DBL_OK;
}

/* =========================================================================
 * YCbCr -> RGB Row Conversion (NEON + Scalar Exact BT.601 JFIF)
 * ========================================================================= */
static inline void ycbcr_px_to_rgb(int32_t y, int32_t cb, int32_t cr, uint8_t *dst) {
    int32_t cbm = cb - 128;
    int32_t crm = cr - 128;
    dst[0] = clamp_u8(y + ((91881 * crm + 32768) >> 16));
    dst[1] = clamp_u8(y - ((22554 * cbm + 46802 * crm + 32768) >> 16));
    dst[2] = clamp_u8(y + ((116130 * cbm + 32768) >> 16));
}

#if ME_DBL_USE_NEON
static void ycbcr_to_rgb_row_neon(const uint8_t *y_row, const uint8_t *cb_row,
                                  const uint8_t *cr_row, uint8_t *rgb, uint32_t count) {
    uint32_t x = 0;
    const int16x8_t v128 = vdupq_n_s16(128);
    const int16x8_t k_cr_r = vdupq_n_s16(13173); /* 0.402008 * 32768 */
    const int16x8_t k_cb_g = vdupq_n_s16(11277); /* 0.344147 * 32768 */
    const int16x8_t k_cr_g = vdupq_n_s16(23401); /* 0.714142 * 32768 */
    const int16x8_t k_cb_b = vdupq_n_s16(25297); /* 0.772003 * 32768 */

    for (; x + 16u <= count; x += 16u) {
        uint8x16_t vy = vld1q_u8(y_row + x);
        uint8x16_t vcb = vld1q_u8(cb_row + x);
        uint8x16_t vcr = vld1q_u8(cr_row + x);

        int16x8_t yl = vreinterpretq_s16_u16(vmovl_u8(vget_low_u8(vy)));
        int16x8_t yh = vreinterpretq_s16_u16(vmovl_u8(vget_high_u8(vy)));
        int16x8_t cbl = vsubq_s16(vreinterpretq_s16_u16(vmovl_u8(vget_low_u8(vcb))), v128);
        int16x8_t cbh = vsubq_s16(vreinterpretq_s16_u16(vmovl_u8(vget_high_u8(vcb))), v128);
        int16x8_t crl = vsubq_s16(vreinterpretq_s16_u16(vmovl_u8(vget_low_u8(vcr))), v128);
        int16x8_t crh = vsubq_s16(vreinterpretq_s16_u16(vmovl_u8(vget_high_u8(vcr))), v128);

        int16x8_t rl = vaddq_s16(yl, vaddq_s16(crl, vqrdmulhq_s16(crl, k_cr_r)));
        int16x8_t rh = vaddq_s16(yh, vaddq_s16(crh, vqrdmulhq_s16(crh, k_cr_r)));

        int16x8_t gl = vsubq_s16(yl, vaddq_s16(vqrdmulhq_s16(cbl, k_cb_g), vqrdmulhq_s16(crl, k_cr_g)));
        int16x8_t gh = vsubq_s16(yh, vaddq_s16(vqrdmulhq_s16(cbh, k_cb_g), vqrdmulhq_s16(crh, k_cr_g)));

        int16x8_t bl = vaddq_s16(yl, vaddq_s16(cbl, vqrdmulhq_s16(cbl, k_cb_b)));
        int16x8_t bh = vaddq_s16(yh, vaddq_s16(cbh, vqrdmulhq_s16(cbh, k_cb_b)));

        uint8x16x3_t out;
        out.val[0] = vcombine_u8(vqmovun_s16(rl), vqmovun_s16(rh));
        out.val[1] = vcombine_u8(vqmovun_s16(gl), vqmovun_s16(gh));
        out.val[2] = vcombine_u8(vqmovun_s16(bl), vqmovun_s16(bh));
        vst3q_u8(rgb + x * 3u, out);
    }
    for (; x < count; ++x) {
        ycbcr_px_to_rgb(y_row[x], cb_row[x], cr_row[x], rgb + x * 3u);
    }
}
#endif

/* =========================================================================
 * Streaming MCU-Row Decode -> RGB24
 * ========================================================================= */
int me_dbl_jdec_read_mcu_row(me_dbl_jdec_t *dec, uint8_t *rgb_out,
                             uint32_t rgb_stride, uint32_t *out_rows) {
    if (!dec || !rgb_out || dec->cur_mcu_row >= dec->mcu_rows) {
        if (out_rows) *out_rows = 0;
        return ME_DBL_OK;
    }

    uint32_t y_base = dec->cur_mcu_row * (uint32_t)dec->mcu_h;
    uint32_t rows_this = (y_base + dec->mcu_h <= dec->height)
        ? (uint32_t)dec->mcu_h
        : ((uint32_t)dec->height - y_base);

    const uint8_t mh = dec->max_h;
    const uint8_t mv = dec->max_v;
    const int is_422 = (dec->num_comp == 3u &&
                        dec->comp[0].h_samp == 2u && dec->comp[0].v_samp == 1u &&
                        dec->comp[1].h_samp == 1u && dec->comp[1].v_samp == 1u &&
                        dec->comp[2].h_samp == 1u && dec->comp[2].v_samp == 1u);
    const int is_420 = (dec->num_comp == 3u &&
                        dec->comp[0].h_samp == 2u && dec->comp[0].v_samp == 2u &&
                        dec->comp[1].h_samp == 1u && dec->comp[1].v_samp == 1u &&
                        dec->comp[2].h_samp == 1u && dec->comp[2].v_samp == 1u);
    const int is_444 = (dec->num_comp == 3u &&
                        dec->comp[0].h_samp == 1u && dec->comp[0].v_samp == 1u &&
                        dec->comp[1].h_samp == 1u && dec->comp[1].v_samp == 1u &&
                        dec->comp[2].h_samp == 1u && dec->comp[2].v_samp == 1u);

    for (uint32_t mx = 0; mx < dec->mcu_cols; ++mx) {
        if (dec->restart_interval > 0u) {
            if (dec->mcus_until_rst == 0u) {
                int rrc = jdec_handle_restart(dec);
                if (rrc != ME_DBL_OK) return rrc;
            }
            dec->mcus_until_rst--;
        }

        for (uint8_t si = 0; si < dec->scan_num_comp; ++si) {
            int c = dec->scan_comp_idx[si];
            uint32_t nblk = (uint32_t)dec->comp[c].h_samp * (uint32_t)dec->comp[c].v_samp;
            for (uint32_t b = 0; b < nblk; ++b) {
                int brc = jdec_decode_block_full(dec, c, dec->mcu_blocks[c][b]);
                if (brc != ME_DBL_OK) return brc;
            }
        }

        uint32_t x_base = mx * (uint32_t)dec->mcu_w;
        uint32_t cols_this = (x_base + dec->mcu_w <= dec->width)
            ? (uint32_t)dec->mcu_w
            : ((uint32_t)dec->width - x_base);

        if (dec->num_comp == 1u) {
            for (uint32_t ry = 0; ry < rows_this; ++ry) {
                uint8_t *dst = rgb_out + ry * rgb_stride + x_base * 3u;
                const uint8_t *yb = dec->mcu_blocks[0][(ry >> 3) * mh] + (ry & 7u) * 8u;
                for (uint32_t rx = 0; rx < cols_this; ++rx) {
                    uint8_t g = dec->mcu_blocks[0][(ry >> 3) * mh + (rx >> 3)][(ry & 7u) * 8u + (rx & 7u)];
                    (void)yb;
                    dst[rx * 3u + 0u] = g;
                    dst[rx * 3u + 1u] = g;
                    dst[rx * 3u + 2u] = g;
                }
            }
        } else if (is_422) {
            /* Fast path: Sony A7M4 native 4:2:2 (16x8 MCU) */
            for (uint32_t ry = 0; ry < rows_this; ++ry) {
                uint8_t y16[16], cb16[16], cr16[16];
                const uint8_t *y0 = dec->mcu_blocks[0][0] + ry * 8u;
                const uint8_t *y1 = dec->mcu_blocks[0][1] + ry * 8u;
                const uint8_t *cb = dec->mcu_blocks[1][0] + ry * 8u;
                const uint8_t *cr = dec->mcu_blocks[2][0] + ry * 8u;
                memcpy(y16, y0, 8u);
                memcpy(y16 + 8u, y1, 8u);
                for (int k = 0; k < 8; ++k) {
                    cb16[2 * k] = cb[k]; cb16[2 * k + 1] = cb[k];
                    cr16[2 * k] = cr[k]; cr16[2 * k + 1] = cr[k];
                }
                uint8_t *dst = rgb_out + ry * rgb_stride + x_base * 3u;
#if ME_DBL_USE_NEON
                if (cols_this == 16u) {
                    ycbcr_to_rgb_row_neon(y16, cb16, cr16, dst, 16u);
                    continue;
                }
#endif
                for (uint32_t rx = 0; rx < cols_this; ++rx) {
                    ycbcr_px_to_rgb(y16[rx], cb16[rx], cr16[rx], dst + rx * 3u);
                }
            }
        } else if (is_420) {
            /* Fast path: 4:2:0 (16x16 MCU) */
            for (uint32_t ry = 0; ry < rows_this; ++ry) {
                uint8_t y16[16], cb16[16], cr16[16];
                uint32_t by = ry >> 3;
                uint32_t py = ry & 7u;
                uint32_t cy = ry >> 1;
                memcpy(y16,      dec->mcu_blocks[0][by * 2u + 0u] + py * 8u, 8u);
                memcpy(y16 + 8u, dec->mcu_blocks[0][by * 2u + 1u] + py * 8u, 8u);
                const uint8_t *cb = dec->mcu_blocks[1][0] + cy * 8u;
                const uint8_t *cr = dec->mcu_blocks[2][0] + cy * 8u;
                for (int k = 0; k < 8; ++k) {
                    cb16[2 * k] = cb[k]; cb16[2 * k + 1] = cb[k];
                    cr16[2 * k] = cr[k]; cr16[2 * k + 1] = cr[k];
                }
                uint8_t *dst = rgb_out + ry * rgb_stride + x_base * 3u;
#if ME_DBL_USE_NEON
                if (cols_this == 16u) {
                    ycbcr_to_rgb_row_neon(y16, cb16, cr16, dst, 16u);
                    continue;
                }
#endif
                for (uint32_t rx = 0; rx < cols_this; ++rx) {
                    ycbcr_px_to_rgb(y16[rx], cb16[rx], cr16[rx], dst + rx * 3u);
                }
            }
        } else if (is_444) {
            /* Fast path: 4:4:4 (8x8 MCU) */
            for (uint32_t ry = 0; ry < rows_this; ++ry) {
                const uint8_t *yp  = dec->mcu_blocks[0][0] + ry * 8u;
                const uint8_t *cbp = dec->mcu_blocks[1][0] + ry * 8u;
                const uint8_t *crp = dec->mcu_blocks[2][0] + ry * 8u;
                uint8_t *dst = rgb_out + ry * rgb_stride + x_base * 3u;
                for (uint32_t rx = 0; rx < cols_this; ++rx) {
                    ycbcr_px_to_rgb(yp[rx], cbp[rx], crp[rx], dst + rx * 3u);
                }
            }
        } else {
            /* General subsampling path (4:4:0, 4:1:1, arbitrary valid Hi/Vi) */
            uint32_t sx0 = mh / dec->comp[0].h_samp, sy0 = mv / dec->comp[0].v_samp;
            uint32_t sx1 = mh / dec->comp[1].h_samp, sy1 = mv / dec->comp[1].v_samp;
            uint32_t sx2 = mh / dec->comp[2].h_samp, sy2 = mv / dec->comp[2].v_samp;
            for (uint32_t ry = 0; ry < rows_this; ++ry) {
                uint8_t *dst = rgb_out + ry * rgb_stride + x_base * 3u;
                uint32_t y0 = ry / sy0, y1 = ry / sy1, y2 = ry / sy2;
                for (uint32_t rx = 0; rx < cols_this; ++rx) {
                    uint32_t x0 = rx / sx0, x1 = rx / sx1, x2 = rx / sx2;
                    uint8_t Y  = dec->mcu_blocks[0][(y0 >> 3) * dec->comp[0].h_samp + (x0 >> 3)][(y0 & 7u) * 8u + (x0 & 7u)];
                    uint8_t Cb = dec->mcu_blocks[1][(y1 >> 3) * dec->comp[1].h_samp + (x1 >> 3)][(y1 & 7u) * 8u + (x1 & 7u)];
                    uint8_t Cr = dec->mcu_blocks[2][(y2 >> 3) * dec->comp[2].h_samp + (x2 >> 3)][(y2 & 7u) * 8u + (x2 & 7u)];
                    ycbcr_px_to_rgb(Y, Cb, Cr, dst + rx * 3u);
                }
            }
        }
    }

    dec->cur_mcu_row++;
    if (out_rows) *out_rows = rows_this;
    return ME_DBL_OK;
}

int me_dbl_jdec_finish(me_dbl_jdec_t *dec) {
    if (!dec) return ME_DBL_ERR_BAD_REQ;
    if (dec->saw_eoi || (dec->marker_hit && dec->pending_marker == 0xD9u)) {
        return ME_DBL_OK;
    }
    if (dec->eof_hit) return ME_DBL_ERR_TRUNCATED;

    /* Scan trailing padding/fill bytes for EOI (FF D9) */
    for (int limit = 0; limit < 64; ++limit) {
        int b = jdec_get_byte(dec);
        if (b < 0) return ME_DBL_ERR_TRUNCATED;
        if (b != 0xFF) continue;
        int m;
        do {
            m = jdec_get_byte(dec);
            if (m < 0) return ME_DBL_ERR_TRUNCATED;
        } while (m == 0xFF);
        if (m == 0xD9) {
            dec->saw_eoi = 1u;
            return ME_DBL_OK;
        }
    }
    return ME_DBL_ERR_TRUNCATED;
}

/* =========================================================================
 * Tier 2: DC-Only 1/8-Scale Decode (skips AC coefficients & IDCT)
 * ========================================================================= */
int me_dbl_jdec_decode_dc_only(me_dbl_jdec_t *dec, uint8_t **out_rgb,
                               uint32_t *out_w, uint32_t *out_h) {
    if (!dec || !out_rgb || !out_w || !out_h) return ME_DBL_ERR_BAD_REQ;

    uint32_t dw = ((uint32_t)dec->width + 7u) / 8u;
    uint32_t dh = ((uint32_t)dec->height + 7u) / 8u;
    if (dw == 0u || dh == 0u || dw > 2048u || dh > 2048u) return ME_DBL_ERR_JPEG_UNSUP;

    uint8_t *rgb = (uint8_t *)malloc((size_t)dw * (size_t)dh * 3u);
    if (!rgb) return ME_DBL_ERR_NOMEM;

    const uint8_t mh = dec->max_h;
    const uint8_t mv = dec->max_v;

    for (uint32_t my = 0; my < dec->mcu_rows; ++my) {
        for (uint32_t mx = 0; mx < dec->mcu_cols; ++mx) {
            if (dec->restart_interval > 0u) {
                if (dec->mcus_until_rst == 0u) {
                    int rrc = jdec_handle_restart(dec);
                    if (rrc != ME_DBL_OK) { free(rgb); return rrc; }
                }
                dec->mcus_until_rst--;
            }

            uint8_t dc_blk[3][16];
            for (uint8_t si = 0; si < dec->scan_num_comp; ++si) {
                int c = dec->scan_comp_idx[si];
                uint32_t nblk = (uint32_t)dec->comp[c].h_samp * (uint32_t)dec->comp[c].v_samp;
                for (uint32_t b = 0; b < nblk; ++b) {
                    int brc = jdec_decode_block_dc_only(dec, c, &dc_blk[c][b]);
                    if (brc != ME_DBL_OK) { free(rgb); return brc; }
                }
            }

            uint32_t bx0 = mx * mh;
            uint32_t by0 = my * mv;
            for (uint32_t dy = 0; dy < mv && (by0 + dy) < dh; ++dy) {
                for (uint32_t dx = 0; dx < mh && (bx0 + dx) < dw; ++dx) {
                    uint8_t *px = rgb + ((by0 + dy) * dw + (bx0 + dx)) * 3u;
                    if (dec->num_comp == 1u) {
                        uint8_t g = dc_blk[0][dy * dec->comp[0].h_samp + dx];
                        px[0] = g; px[1] = g; px[2] = g;
                    } else {
                        uint32_t x0 = (dx * dec->comp[0].h_samp) / mh;
                        uint32_t y0 = (dy * dec->comp[0].v_samp) / mv;
                        uint32_t x1 = (dx * dec->comp[1].h_samp) / mh;
                        uint32_t y1 = (dy * dec->comp[1].v_samp) / mv;
                        uint32_t x2 = (dx * dec->comp[2].h_samp) / mh;
                        uint32_t y2 = (dy * dec->comp[2].v_samp) / mv;
                        uint8_t Y  = dc_blk[0][y0 * dec->comp[0].h_samp + x0];
                        uint8_t Cb = dc_blk[1][y1 * dec->comp[1].h_samp + x1];
                        uint8_t Cr = dc_blk[2][y2 * dec->comp[2].h_samp + x2];
                        ycbcr_px_to_rgb(Y, Cb, Cr, px);
                    }
                }
            }
        }
    }

    int frc = me_dbl_jdec_finish(dec);
    if (frc != ME_DBL_OK) {
        free(rgb);
        return frc;
    }

    *out_rgb = rgb;
    *out_w = dw;
    *out_h = dh;
    return ME_DBL_OK;
}

/* =========================================================================
 * Exact 8-bit sRGB Blend Row (NEON + Scalar)
 * ========================================================================= */
void me_dbl_blend_rgb_row(uint8_t *dst, const uint8_t *a, const uint8_t *b,
                          size_t nbytes, uint8_t mode) {
    size_t i = 0;
#if ME_DBL_USE_NEON
    switch (mode) {
        case ME_DBL_MODE_AVERAGE:
            for (; i + 16u <= nbytes; i += 16u) {
                vst1q_u8(dst + i, vrhaddq_u8(vld1q_u8(a + i), vld1q_u8(b + i)));
            }
            break;
        case ME_DBL_MODE_BRIGHTEN:
            for (; i + 16u <= nbytes; i += 16u) {
                vst1q_u8(dst + i, vmaxq_u8(vld1q_u8(a + i), vld1q_u8(b + i)));
            }
            break;
        case ME_DBL_MODE_DARKEN:
            for (; i + 16u <= nbytes; i += 16u) {
                vst1q_u8(dst + i, vminq_u8(vld1q_u8(a + i), vld1q_u8(b + i)));
            }
            break;
        case ME_DBL_MODE_ADDITIVE:
            for (; i + 16u <= nbytes; i += 16u) {
                vst1q_u8(dst + i, vqaddq_u8(vld1q_u8(a + i), vld1q_u8(b + i)));
            }
            break;
        default:
            break;
    }
#endif
    switch (mode) {
        case ME_DBL_MODE_AVERAGE:
            for (; i < nbytes; ++i) {
                dst[i] = (uint8_t)(((uint32_t)a[i] + (uint32_t)b[i] + 1u) >> 1);
            }
            break;
        case ME_DBL_MODE_BRIGHTEN:
            for (; i < nbytes; ++i) {
                dst[i] = a[i] > b[i] ? a[i] : b[i];
            }
            break;
        case ME_DBL_MODE_DARKEN:
            for (; i < nbytes; ++i) {
                dst[i] = a[i] < b[i] ? a[i] : b[i];
            }
            break;
        case ME_DBL_MODE_ADDITIVE:
            for (; i < nbytes; ++i) {
                uint32_t s = (uint32_t)a[i] + (uint32_t)b[i];
                dst[i] = (uint8_t)(s > 255u ? 255u : s);
            }
            break;
        default:
            memcpy(dst, b, nbytes);
            break;
    }
}

/* =========================================================================
 * Streaming Baseline JPEG Encoder (File OR Memory Sink)
 * ========================================================================= */
typedef struct me_dbl_huff_enc {
    uint16_t code[256];
    uint8_t  len[256];
} me_dbl_huff_enc_t;

#if defined(__GNUC__) || defined(__clang__)
#define ME_DBL_NOINLINE __attribute__((noinline))
#else
#define ME_DBL_NOINLINE
#endif

typedef struct me_dbl_qrecip {
    uint16_t corr[64];      /* 4 * qt[i] == (8 * qt[i]) >> 1 */
    int16_t  recip[64];     /* ceil(2^(15 + sh) / (2 * qt[i])) in [16384..32514] */
    int16_t  neg_shift[64]; /* -sh in [-8..0] for ARM64 NEON vshlq_s16 */
} me_dbl_qrecip_t;

typedef struct me_dbl_jenc {
    FILE     *fp;           /* File sink (if non-NULL) */
    uint8_t  *mem_dst;      /* Memory sink (if fp == NULL) */
    size_t    mem_cap;
    size_t    mem_pos;
    int       io_err;

    uint8_t  *io_buf;       /* 64 KiB file output buffer */
    size_t    io_pos;

    uint32_t  width;
    uint32_t  height;
    int       is_444;

    uint8_t   qt_lum[64];   /* Natural 8x8 order */
    uint8_t   qt_chr[64];
    me_dbl_qrecip_t qr_lum; /* Precomputed exact 16-bit fixed-point reciprocals */
    me_dbl_qrecip_t qr_chr;
    me_dbl_huff_enc_t dc_lum;
    me_dbl_huff_enc_t dc_chr;
    me_dbl_huff_enc_t ac_lum;
    me_dbl_huff_enc_t ac_chr;

    int32_t   dc_pred[3];
    uint64_t  bitbuf;
    int       bitcnt;
} me_dbl_jenc_t;

static ME_DBL_NOINLINE void jenc_init_qrecip(me_dbl_qrecip_t *qr, const uint8_t qt[64]) {
#if defined(__clang__)
    #pragma clang loop unroll(disable)
#endif
    for (int i = 0; i < 64; ++i) {
        uint32_t q = qt[i] ? (uint32_t)qt[i] : 1u;
        uint32_t d2 = q << 1; /* 2 * q in [2..510] */
        uint32_t sh = 0u;
        while ((1u << (sh + 1u)) < d2) {
            sh++;
        }
        /* Exact IJG-style 16-bit reciprocal: ceil(2^(15 + sh) / (2 * q)) in [16384..32514].
 * Proven 0-LSB bit-exact vs (av + 4*q) / (8*q) for all av in [0..32767] & q in [1..255]. */
        uint32_t recip = ((1u << (15u + sh)) + d2 - 1u) / d2;
        qr->corr[i] = (uint16_t)(q << 2);
        qr->recip[i] = (int16_t)recip;
        qr->neg_shift[i] = (int16_t)(-(int)sh);
    }
}

static void build_huff_enc(me_dbl_huff_enc_t *he, const uint8_t bits[16], const uint8_t *vals) {
    memset(he, 0, sizeof(*he));
    uint32_t code = 0;
    int idx = 0;
    for (int len = 1; len <= 16; ++len) {
        int cnt = bits[len - 1];
        for (int k = 0; k < cnt; ++k) {
            uint8_t sym = vals[idx++];
            he->code[sym] = (uint16_t)code;
            he->len[sym] = (uint8_t)len;
            code++;
        }
        code <<= 1;
    }
}

static void jenc_flush_io(me_dbl_jenc_t *enc) {
    if (!enc->fp || enc->io_pos == 0 || enc->io_err) return;
    if (fwrite(enc->io_buf, 1u, enc->io_pos, enc->fp) != enc->io_pos) {
        enc->io_err = 1;
    }
    enc->io_pos = 0;
}

static inline void jenc_put_byte(me_dbl_jenc_t *enc, uint8_t b) {
    if (enc->io_err) return;
    if (enc->fp) {
        if (enc->io_pos >= ME_DBL_JDEC_IO_BUF_SIZE) jenc_flush_io(enc);
        enc->io_buf[enc->io_pos++] = b;
    } else {
        if (enc->mem_pos < enc->mem_cap) {
            enc->mem_dst[enc->mem_pos++] = b;
        } else {
            enc->io_err = 1;
        }
    }
}

static void jenc_put_bytes(me_dbl_jenc_t *enc, const uint8_t *data, size_t n) {
    if (enc->io_err || n == 0) return;
    if (enc->fp) {
        if (enc->io_pos + n > ME_DBL_JDEC_IO_BUF_SIZE) {
            jenc_flush_io(enc);
            if (n >= ME_DBL_JDEC_IO_BUF_SIZE) {
                if (fwrite(data, 1u, n, enc->fp) != n) enc->io_err = 1;
                return;
            }
        }
        memcpy(enc->io_buf + enc->io_pos, data, n);
        enc->io_pos += n;
    } else {
        if (enc->mem_pos + n <= enc->mem_cap) {
            memcpy(enc->mem_dst + enc->mem_pos, data, n);
            enc->mem_pos += n;
        } else {
            enc->io_err = 1;
        }
    }
}

static inline void jenc_put_bits(me_dbl_jenc_t *enc, uint32_t bits, int n) {
    if (n <= 0) return;
    enc->bitbuf = (enc->bitbuf << n) | (uint64_t)(bits & ((1u << n) - 1u));
    enc->bitcnt += n;
    while (enc->bitcnt >= 8) {
        enc->bitcnt -= 8;
        uint8_t b = (uint8_t)((enc->bitbuf >> enc->bitcnt) & 0xFFu);
        jenc_put_byte(enc, b);
        if (b == 0xFFu) jenc_put_byte(enc, 0x00u);
    }
}

static void jenc_flush_bits(me_dbl_jenc_t *enc) {
    if (enc->bitcnt > 0) {
        int pad = 8 - enc->bitcnt;
        jenc_put_bits(enc, (1u << pad) - 1u, pad);
    }
}

static inline int bit_size_cat(int32_t v) {
    uint32_t av = (uint32_t)(v < 0 ? -v : v);
#if defined(__GNUC__) || defined(__clang__)
    return av ? (32 - __builtin_clz(av)) : 0;
#else
    int n = 0;
    while (av) {
        n++;
        av >>= 1;
    }
    return n;
#endif
}

static ME_DBL_NOINLINE void jenc_encode_block(me_dbl_jenc_t *enc, const int16_t in[64], int comp_idx,
                                              const me_dbl_qrecip_t *qr,
                                              const me_dbl_huff_enc_t *dc_ht,
                                              const me_dbl_huff_enc_t *ac_ht) {
    int32_t dct[64];
    fdct_8x8(in, dct);

    int16_t qcoef[64];
#if defined(__aarch64__)
    const int16x8_t v_max = vdupq_n_s16(1023);
    for (int i = 0; i < 64; i += 8) {
        int32x4_t d_lo = vld1q_s32(dct + i);
        int32x4_t d_hi = vld1q_s32(dct + i + 4);
        int16x8_t v = vcombine_s16(vqmovn_s32(d_lo), vqmovn_s32(d_hi));
        int16x8_t sign = vshrq_n_s16(v, 15);
        uint16x8_t av = vreinterpretq_u16_s16(vabsq_s16(v));
        uint16x8_t corr = vld1q_u16(qr->corr + i);
        int16x8_t recip = vld1q_s16(qr->recip + i);
        int16x8_t nsh = vld1q_s16(qr->neg_shift + i);

        int16x8_t y2 = vreinterpretq_s16_u16(vshrq_n_u16(vaddq_u16(av, corr), 2));
        int16x8_t prod = vqdmulhq_s16(y2, recip);
        int16x8_t mag = vminq_s16(vshlq_s16(prod, nsh), v_max);
        int16x8_t qv = vsubq_s16(veorq_s16(mag, sign), sign);
        vst1q_s16(qcoef + i, qv);
    }
#else
    for (int i = 0; i < 64; ++i) {
        int32_t v = dct[i];
        uint32_t av = (uint32_t)(v < 0 ? -v : v);
        uint32_t y2 = (av + (uint32_t)qr->corr[i]) >> 2;
        uint32_t prod = (y2 * (uint32_t)(uint16_t)qr->recip[i]) >> 15;
        uint32_t mag = prod >> (uint32_t)(-(int)qr->neg_shift[i]);
        if (mag > 1023u) mag = 1023u;
        qcoef[i] = (int16_t)(v < 0 ? -(int32_t)mag : (int32_t)mag);
    }
#endif

    /* DC differential */
    int32_t diff = (int32_t)qcoef[0] - enc->dc_pred[comp_idx];
    enc->dc_pred[comp_idx] = (int32_t)qcoef[0];
    if (diff > 2047) diff = 2047;
    else if (diff < -2047) diff = -2047;

    int s = bit_size_cat(diff);
    jenc_put_bits(enc, dc_ht->code[s], dc_ht->len[s]);
    if (s > 0) {
        uint32_t bits = (diff < 0) ? (uint32_t)(diff + ((1 << s) - 1)) : (uint32_t)diff;
        jenc_put_bits(enc, bits, s);
    }

    /* AC RLE in zigzag order */
    int zero_run = 0;
    for (int k = 1; k < 64; ++k) {
        int32_t ac = (int32_t)qcoef[k_zigzag[k]];
        if (ac == 0) {
            zero_run++;
            continue;
        }
        while (zero_run >= 16) {
            jenc_put_bits(enc, ac_ht->code[0xF0], ac_ht->len[0xF0]);
            zero_run -= 16;
        }
        int sz = bit_size_cat(ac);
        uint8_t sym = (uint8_t)((zero_run << 4) | sz);
        jenc_put_bits(enc, ac_ht->code[sym], ac_ht->len[sym]);
        uint32_t bits = (ac < 0) ? (uint32_t)(ac + ((1 << sz) - 1)) : (uint32_t)ac;
        jenc_put_bits(enc, bits, sz);
        zero_run = 0;
    }
    if (zero_run > 0) {
        jenc_put_bits(enc, ac_ht->code[0x00], ac_ht->len[0x00]); /* EOB */
    }
}

static void jenc_init_tables(me_dbl_jenc_t *enc, int quality) {
    if (quality < 1) quality = 1;
    if (quality > 100) quality = 100;
    int scale = (quality < 50) ? (5000 / quality) : (200 - 2 * quality);
    for (int i = 0; i < 64; ++i) {
        int ql = ((int)k_std_luma_qt[i] * scale + 50) / 100;
        int qc = ((int)k_std_chroma_qt[i] * scale + 50) / 100;
        if (ql < 1) ql = 1; else if (ql > 255) ql = 255;
        if (qc < 1) qc = 1; else if (qc > 255) qc = 255;
        enc->qt_lum[i] = (uint8_t)ql;
        enc->qt_chr[i] = (uint8_t)qc;
    }
    jenc_init_qrecip(&enc->qr_lum, enc->qt_lum);
    jenc_init_qrecip(&enc->qr_chr, enc->qt_chr);
    build_huff_enc(&enc->dc_lum, k_bits_dc_lum, k_val_dc_lum);
    build_huff_enc(&enc->dc_chr, k_bits_dc_chr, k_val_dc_chr);
    build_huff_enc(&enc->ac_lum, k_bits_ac_lum, k_val_ac_lum);
    build_huff_enc(&enc->ac_chr, k_bits_ac_chr, k_val_ac_chr);
}

static void jenc_write_dht_one(me_dbl_jenc_t *enc, uint8_t tc_th,
                               const uint8_t bits[16], const uint8_t *vals, int nval) {
    jenc_put_byte(enc, tc_th);
    jenc_put_bytes(enc, bits, 16u);
    jenc_put_bytes(enc, vals, (size_t)nval);
}

static void jenc_write_headers(me_dbl_jenc_t *enc,
                               const uint8_t *app1_buf, size_t app1_len,
                               const me_dbl_exif_info_t *exif_for_icc) {
    /* SOI */
    jenc_put_byte(enc, 0xFFu);
    jenc_put_byte(enc, 0xD8u);

    if (app1_buf && app1_len > 0u) {
        jenc_put_bytes(enc, app1_buf, app1_len);
    } else {
        /* Minimal JFIF APP0 */
        static const uint8_t jfif[18] = {
            0xFF, 0xE0, 0x00, 0x10, 'J','F','I','F', 0x00,
            0x01, 0x01, 0x00, 0x00, 0x01, 0x00, 0x01, 0x00, 0x00
        };
        jenc_put_bytes(enc, jfif, sizeof(jfif));
    }

    /* Copy APP2 ICC_PROFILE chunks verbatim (never MPF!) */
    if (exif_for_icc && exif_for_icc->icc_count > 0u) {
        for (uint32_t i = 0; i < exif_for_icc->icc_count; ++i) {
            uint16_t plen = exif_for_icc->icc_chunks[i].len;
            uint16_t mlen = (uint16_t)(plen + 2u);
            uint8_t hdr[4] = { 0xFFu, 0xE2u, (uint8_t)(mlen >> 8), (uint8_t)(mlen & 0xFFu) };
            jenc_put_bytes(enc, hdr, 4u);
            jenc_put_bytes(enc, exif_for_icc->icc_chunks[i].data, plen);
        }
    }

    /* DQT: table 0 (lum) + table 1 (chr) in zigzag order */
    uint8_t dqt_hdr[4] = { 0xFFu, 0xDBu, 0x00u, 132u };
    jenc_put_bytes(enc, dqt_hdr, 4u);
    jenc_put_byte(enc, 0x00u);
    for (int i = 0; i < 64; ++i) jenc_put_byte(enc, enc->qt_lum[k_zigzag[i]]);
    jenc_put_byte(enc, 0x01u);
    for (int i = 0; i < 64; ++i) jenc_put_byte(enc, enc->qt_chr[k_zigzag[i]]);

    /* SOF0 */
    uint8_t y_hv = enc->is_444 ? 0x11u : 0x21u; /* 4:4:4 or Sony-native 4:2:2 */
    uint8_t sof0[19] = {
        0xFFu, 0xC0u, 0x00u, 0x11u, 8u,
        (uint8_t)(enc->height >> 8), (uint8_t)(enc->height & 0xFFu),
        (uint8_t)(enc->width >> 8),  (uint8_t)(enc->width & 0xFFu),
        3u,
        1u, y_hv, 0u,
        2u, 0x11u, 1u,
        3u, 0x11u, 1u
    };
    jenc_put_bytes(enc, sof0, sizeof(sof0));

    /* DHT: all 4 standard Annex K tables (len = 2 + 4*(1+16) + 12+162+12+162 = 418) */
    uint8_t dht_hdr[4] = { 0xFFu, 0xC4u, (uint8_t)(418u >> 8), (uint8_t)(418u & 0xFFu) };
    jenc_put_bytes(enc, dht_hdr, 4u);
    jenc_write_dht_one(enc, 0x00u, k_bits_dc_lum, k_val_dc_lum, 12);
    jenc_write_dht_one(enc, 0x10u, k_bits_ac_lum, k_val_ac_lum, 162);
    jenc_write_dht_one(enc, 0x01u, k_bits_dc_chr, k_val_dc_chr, 12);
    jenc_write_dht_one(enc, 0x11u, k_bits_ac_chr, k_val_ac_chr, 162);

    /* SOS */
    static const uint8_t sos[14] = {
        0xFFu, 0xDAu, 0x00u, 0x0Cu, 3u,
        1u, 0x00u, 2u, 0x11u, 3u, 0x11u,
        0x00u, 0x3Fu, 0x00u
    };
    jenc_put_bytes(enc, sos, sizeof(sos));
}

static inline void rgb_px_to_ycbcr_s16(uint8_t r, uint8_t g, uint8_t b,
                                       int16_t *y, int16_t *cb, int16_t *cr) {
    int32_t rv = r, gv = g, bv = b;
    *y  = (int16_t)((( 19595 * rv + 38470 * gv +  7471 * bv + 32768) >> 16) - 128);
    *cb = (int16_t)(((-11056 * rv - 21712 * gv + 32768 * bv + 32768) >> 16));
    *cr = (int16_t)((( 32768 * rv - 27440 * gv -  5328 * bv + 32768) >> 16));
}

#if defined(__aarch64__)
static inline void rgb8_to_ycbcr_s16_neon(uint8x8_t r8, uint8x8_t g8, uint8x8_t b8,
                                          int16x8_t *out_y, int16x8_t *out_cb, int16x8_t *out_cr) {
    uint16x8_t ru = vmovl_u8(r8);
    uint16x8_t gu = vmovl_u8(g8);
    uint16x8_t bu = vmovl_u8(b8);

    uint16x4_t ru_lo = vget_low_u16(ru), ru_hi = vget_high_u16(ru);
    uint16x4_t gu_lo = vget_low_u16(gu), gu_hi = vget_high_u16(gu);
    uint16x4_t bu_lo = vget_low_u16(bu), bu_hi = vget_high_u16(bu);

    /* Y = ((19595*r + 38470*g + 7471*b + 32768) >> 16) - 128 (0-LSB bit-exact) */
    uint32x4_t y_lo = vmull_n_u16(ru_lo, 19595u);
    y_lo = vmlal_n_u16(y_lo, gu_lo, 38470u);
    y_lo = vmlal_n_u16(y_lo, bu_lo, 7471u);
    uint32x4_t y_hi = vmull_n_u16(ru_hi, 19595u);
    y_hi = vmlal_n_u16(y_hi, gu_hi, 38470u);
    y_hi = vmlal_n_u16(y_hi, bu_hi, 7471u);
    uint16x8_t y_u16 = vcombine_u16(vrshrn_n_u32(y_lo, 16), vrshrn_n_u32(y_hi, 16));
    *out_y = vsubq_s16(vreinterpretq_s16_u16(y_u16), vdupq_n_s16(128));

    int16x4_t rs_lo = vreinterpret_s16_u16(ru_lo), rs_hi = vreinterpret_s16_u16(ru_hi);
    int16x4_t gs_lo = vreinterpret_s16_u16(gu_lo), gs_hi = vreinterpret_s16_u16(gu_hi);
    int16x4_t bs_lo = vreinterpret_s16_u16(bu_lo), bs_hi = vreinterpret_s16_u16(bu_hi);

    /* Cb = ((-11056*r - 21712*g + 32768*b + 32768) >> 16) (0-LSB bit-exact) */
    int32x4_t cb_lo = vshll_n_s16(bs_lo, 15);
    cb_lo = vmlsl_n_s16(cb_lo, rs_lo, 11056);
    cb_lo = vmlsl_n_s16(cb_lo, gs_lo, 21712);
    int32x4_t cb_hi = vshll_n_s16(bs_hi, 15);
    cb_hi = vmlsl_n_s16(cb_hi, rs_hi, 11056);
    cb_hi = vmlsl_n_s16(cb_hi, gs_hi, 21712);
    *out_cb = vcombine_s16(vrshrn_n_s32(cb_lo, 16), vrshrn_n_s32(cb_hi, 16));

    /* Cr = ((32768*r - 27440*g - 5328*b + 32768) >> 16) (0-LSB bit-exact) */
    int32x4_t cr_lo = vshll_n_s16(rs_lo, 15);
    cr_lo = vmlsl_n_s16(cr_lo, gs_lo, 27440);
    cr_lo = vmlsl_n_s16(cr_lo, bs_lo, 5328);
    int32x4_t cr_hi = vshll_n_s16(rs_hi, 15);
    cr_hi = vmlsl_n_s16(cr_hi, gs_hi, 27440);
    cr_hi = vmlsl_n_s16(cr_hi, bs_hi, 5328);
    *out_cr = vcombine_s16(vrshrn_n_s32(cr_lo, 16), vrshrn_n_s32(cr_hi, 16));
}
#endif

static ME_DBL_NOINLINE void jenc_encode_8rows(me_dbl_jenc_t *enc, const uint8_t *rgb,
                                              uint32_t rgb_stride, uint32_t valid_rows) {
    uint32_t w = enc->width;
    if (enc->is_444) {
        uint32_t mcus = (w + 7u) / 8u;
        for (uint32_t mx = 0; mx < mcus; ++mx) {
            int16_t yb[64], cbb[64], crb[64];
            uint32_t x0 = mx * 8u;
#if defined(__aarch64__)
            if (x0 + 8u <= w && valid_rows == 8u) {
                for (uint32_t ry = 0; ry < 8u; ++ry) {
                    const uint8_t *row = rgb + (size_t)ry * rgb_stride + (size_t)x0 * 3u;
                    uint8x8x3_t px = vld3_u8(row);
                    int16x8_t yv, cbv, crv;
                    rgb8_to_ycbcr_s16_neon(px.val[0], px.val[1], px.val[2], &yv, &cbv, &crv);
                    vst1q_s16(yb  + ry * 8u, yv);
                    vst1q_s16(cbb + ry * 8u, cbv);
                    vst1q_s16(crb + ry * 8u, crv);
                }
            } else
#endif
            {
                for (uint32_t ry = 0; ry < 8u; ++ry) {
                    uint32_t sr = ry < valid_rows ? ry : (valid_rows - 1u);
                    const uint8_t *row = rgb + (size_t)sr * rgb_stride;
                    for (uint32_t rx = 0; rx < 8u; ++rx) {
                        uint32_t sx = (x0 + rx) < w ? (x0 + rx) : (w - 1u);
                        const uint8_t *p = row + (size_t)sx * 3u;
                        rgb_px_to_ycbcr_s16(p[0], p[1], p[2],
                                            &yb[ry * 8u + rx], &cbb[ry * 8u + rx], &crb[ry * 8u + rx]);
                    }
                }
            }
            jenc_encode_block(enc, yb,  0, &enc->qr_lum, &enc->dc_lum, &enc->ac_lum);
            jenc_encode_block(enc, cbb, 1, &enc->qr_chr, &enc->dc_chr, &enc->ac_chr);
            jenc_encode_block(enc, crb, 2, &enc->qr_chr, &enc->dc_chr, &enc->ac_chr);
        }
    } else {
        /* 4:2:2 (16x8 MCU, exact Sony A7M4 native format) */
        uint32_t mcus = (w + 15u) / 16u;
        for (uint32_t mx = 0; mx < mcus; ++mx) {
            int16_t y0b[64], y1b[64], cbb[64], crb[64];
            uint32_t x0 = mx * 16u;
#if defined(__aarch64__)
            if (x0 + 16u <= w && valid_rows == 8u) {
                for (uint32_t ry = 0; ry < 8u; ++ry) {
                    const uint8_t *row = rgb + (size_t)ry * rgb_stride + (size_t)x0 * 3u;
                    uint8x16x3_t px = vld3q_u8(row);
                    int16x8_t y0, cb0, cr0, y1, cb1, cr1;
                    rgb8_to_ycbcr_s16_neon(vget_low_u8(px.val[0]),
                                           vget_low_u8(px.val[1]),
                                           vget_low_u8(px.val[2]),
                                           &y0, &cb0, &cr0);
                    rgb8_to_ycbcr_s16_neon(vget_high_u8(px.val[0]),
                                           vget_high_u8(px.val[1]),
                                           vget_high_u8(px.val[2]),
                                           &y1, &cb1, &cr1);
                    vst1q_s16(y0b + ry * 8u, y0);
                    vst1q_s16(y1b + ry * 8u, y1);
                    vst1q_s16(cbb + ry * 8u, vshrq_n_s16(vpaddq_s16(cb0, cb1), 1));
                    vst1q_s16(crb + ry * 8u, vshrq_n_s16(vpaddq_s16(cr0, cr1), 1));
                }
            } else
#endif
            {
                for (uint32_t ry = 0; ry < 8u; ++ry) {
                    uint32_t sr = ry < valid_rows ? ry : (valid_rows - 1u);
                    const uint8_t *row = rgb + (size_t)sr * rgb_stride;
                    for (uint32_t cx = 0; cx < 8u; ++cx) {
                        uint32_t sx0 = (x0 + 2u * cx) < w ? (x0 + 2u * cx) : (w - 1u);
                        uint32_t sx1 = (x0 + 2u * cx + 1u) < w ? (x0 + 2u * cx + 1u) : (w - 1u);
                        const uint8_t *p0 = row + (size_t)sx0 * 3u;
                        const uint8_t *p1 = row + (size_t)sx1 * 3u;
                        int16_t y_a, cb_a, cr_a, y_b, cb_b, cr_b;
                        rgb_px_to_ycbcr_s16(p0[0], p0[1], p0[2], &y_a, &cb_a, &cr_a);
                        rgb_px_to_ycbcr_s16(p1[0], p1[1], p1[2], &y_b, &cb_b, &cr_b);

                        if (cx < 4u) {
                            y0b[ry * 8u + 2u * cx]      = y_a;
                            y0b[ry * 8u + 2u * cx + 1u] = y_b;
                        } else {
                            y1b[ry * 8u + 2u * (cx - 4u)]      = y_a;
                            y1b[ry * 8u + 2u * (cx - 4u) + 1u] = y_b;
                        }
                        cbb[ry * 8u + cx] = (int16_t)((cb_a + cb_b) >> 1);
                        crb[ry * 8u + cx] = (int16_t)((cr_a + cr_b) >> 1);
                    }
                }
            }
            jenc_encode_block(enc, y0b, 0, &enc->qr_lum, &enc->dc_lum, &enc->ac_lum);
            jenc_encode_block(enc, y1b, 0, &enc->qr_lum, &enc->dc_lum, &enc->ac_lum);
            jenc_encode_block(enc, cbb, 1, &enc->qr_chr, &enc->dc_chr, &enc->ac_chr);
            jenc_encode_block(enc, crb, 2, &enc->qr_chr, &enc->dc_chr, &enc->ac_chr);
        }
    }
}

int me_dbl_jenc_encode_mem_rgb(const uint8_t *rgb, uint32_t w, uint32_t h,
                               int quality, uint8_t *dst, size_t dst_cap,
                               size_t *out_len) {
    if (!rgb || !dst || w == 0u || h == 0u || w > 4096u || h > 4096u) return ME_DBL_ERR_BAD_REQ;
    me_dbl_jenc_t enc;
    memset(&enc, 0, sizeof(enc));
    enc.mem_dst = dst;
    enc.mem_cap = dst_cap;
    enc.width = w;
    enc.height = h;
    enc.is_444 = 0; /* 4:2:2 compact thumbnail */
    jenc_init_tables(&enc, quality);
    jenc_write_headers(&enc, NULL, 0u, NULL);

    uint32_t stride = w * 3u;
    for (uint32_t y = 0; y < h; y += 8u) {
        uint32_t rows = (y + 8u <= h) ? 8u : (h - y);
        jenc_encode_8rows(&enc, rgb + y * stride, stride, rows);
        if (enc.io_err) return ME_DBL_ERR_ENCODE;
    }

    jenc_flush_bits(&enc);
    jenc_put_byte(&enc, 0xFFu);
    jenc_put_byte(&enc, 0xD9u);
    if (enc.io_err) return ME_DBL_ERR_ENCODE;
    if (out_len) *out_len = enc.mem_pos;
    return ME_DBL_OK;
}

/* =========================================================================
 * Streaming 160x120 Area-Average Thumbnail Accumulator
 * ========================================================================= */
#define ME_DBL_THUMB_W 160u
#define ME_DBL_THUMB_H 120u

typedef struct thumb_accum {
    uint32_t src_w;
    uint32_t src_h;
    uint32_t sum[ME_DBL_THUMB_H * ME_DBL_THUMB_W * 3u];
    uint32_t cnt[ME_DBL_THUMB_H * ME_DBL_THUMB_W];
} thumb_accum_t;

static ME_DBL_NOINLINE void thumb_accum_rows(thumb_accum_t *ta, const uint8_t *rgb,
                                             uint32_t stride, uint32_t y_start, uint32_t n_rows) {
    uint32_t sw = ta->src_w;
    uint32_t sh = ta->src_h;
    if (sw == 0u || sh == 0u || n_rows == 0u) return;

    if (sw < ME_DBL_THUMB_W || sh < ME_DBL_THUMB_H) {
        /* Upscale/small-image path: exact integer DDA (0 udiv; 120/160 are compile-time constants) */
        const uint32_t sy_q = sh / ME_DBL_THUMB_H;
        const uint32_t sy_r = sh % ME_DBL_THUMB_H;
        const uint32_t sx_q = sw / ME_DBL_THUMB_W;
        const uint32_t sx_r = sw % ME_DBL_THUMB_W;
        uint32_t sy = 0u;
        uint32_t sy_rem = 0u;
        for (uint32_t ty = 0u; ty < ME_DBL_THUMB_H; ++ty) {
            if (sy >= y_start && sy < y_start + n_rows) {
                const uint8_t *row = rgb + (size_t)(sy - y_start) * stride;
                uint32_t *sum_row = ta->sum + (size_t)ty * ME_DBL_THUMB_W * 3u;
                uint32_t *cnt_row = ta->cnt + (size_t)ty * ME_DBL_THUMB_W;
                uint32_t sx = 0u;
                uint32_t sx_rem = 0u;
                for (uint32_t tx = 0u; tx < ME_DBL_THUMB_W; ++tx) {
                    const uint8_t *p = row + (size_t)sx * 3u;
                    sum_row[tx * 3u + 0u] += p[0];
                    sum_row[tx * 3u + 1u] += p[1];
                    sum_row[tx * 3u + 2u] += p[2];
                    cnt_row[tx]++;
                    sx += sx_q;
                    sx_rem += sx_r;
                    if (sx_rem >= ME_DBL_THUMB_W) {
                        sx_rem -= ME_DBL_THUMB_W;
                        sx++;
                    }
                }
            }
            sy += sy_q;
            sy_rem += sy_r;
            if (sy_rem >= ME_DBL_THUMB_H) {
                sy_rem -= ME_DBL_THUMB_H;
                sy++;
            }
        }
        return;
    }

    /* Downsample into 160x120 box bins via exact integer DDA/Bresenham (0 udiv!) */
    uint32_t xstep = (sw >= 640u) ? (sw / 320u) : 1u;
    uint32_t ystep = (sh >= 480u) ? (sh / 240u) : 1u;
    if (xstep == 0u) xstep = 1u;
    if (ystep == 0u) ystep = 1u;

    /* Since sw >= 160: xstep == 1 -> tx_step == 160 <= sw; xstep == sw/320 -> tx_step <= sw/2 < sw. */
    const uint32_t tx_step = xstep * ME_DBL_THUMB_W;
    const size_t xstep3 = (size_t)xstep * 3u;
    const size_t row_bytes = (size_t)sw * 3u;

    /* Initialize y_mod = y_start % ystep without udiv (y_start < sh => y_start / ystep < 512). */
    uint32_t y_mod = 0u;
    if (ystep > 1u && y_start > 0u) {
        uint64_t rem = y_start;
#if defined(__clang__)
        #pragma clang loop unroll(disable)
#endif
        for (uint32_t bit = 512u; bit != 0u; bit >>= 1) {
            uint64_t sub = (uint64_t)ystep * bit;
            if (rem >= sub) rem -= sub;
        }
        y_mod = (uint32_t)rem;
    }

    /* Initialize ty = (y_start * 120) / sh & remainder ty_acc without udiv (ty < 120 < 128). */
    uint32_t ty = 0u;
    uint32_t ty_acc = 0u;
    if (y_start > 0u) {
        uint64_t num = (uint64_t)y_start * ME_DBL_THUMB_H;
#if defined(__clang__)
        #pragma clang loop unroll(disable)
#endif
        for (uint32_t bit = 64u; bit != 0u; bit >>= 1) {
            if ((uint64_t)(ty + bit) * sh <= num) ty += bit;
        }
        ty_acc = (uint32_t)(num - (uint64_t)ty * sh);
    }

#if defined(__clang__)
    #pragma clang loop unroll(disable)
#endif
    for (uint32_t r = 0u; r < n_rows; ++r) {
        uint32_t sy = y_start + r;
        if (y_mod == 0u || sy == sh - 1u) {
            uint32_t ty_c = (ty < ME_DBL_THUMB_H) ? ty : (ME_DBL_THUMB_H - 1u);
            const uint8_t *p = rgb + (size_t)r * stride;
            const uint8_t *p_end = p + row_bytes;
            uint32_t *sp = ta->sum + (size_t)ty_c * ME_DBL_THUMB_W * 3u;
            uint32_t *cp = ta->cnt + (size_t)ty_c * ME_DBL_THUMB_W;
            uint32_t tx_acc = 0u;
            uint32_t sr = 0u, sg = 0u, sb = 0u, sc = 0u;
            for (; p < p_end; p += xstep3) {
                sr += p[0];
                sg += p[1];
                sb += p[2];
                sc++;
                tx_acc += tx_step;
                if (tx_acc >= sw) {
                    sp[0] += sr;
                    sp[1] += sg;
                    sp[2] += sb;
                    *cp += sc;
                    sr = sg = sb = sc = 0u;
                    tx_acc -= sw;
                    sp += 3;
                    cp++;
                }
            }
            if (sc != 0u) {
                sp[0] += sr;
                sp[1] += sg;
                sp[2] += sb;
                *cp += sc;
            }
        }
        y_mod++;
        if (y_mod >= ystep) y_mod = 0u;
        ty_acc += ME_DBL_THUMB_H;
        if (ty_acc >= sh) {
            ty_acc -= sh;
            ty++;
        }
    }
}

static void thumb_finalize_rgb(const thumb_accum_t *ta, uint8_t out_rgb[ME_DBL_THUMB_W * ME_DBL_THUMB_H * 3u]) {
    for (uint32_t i = 0; i < ME_DBL_THUMB_W * ME_DBL_THUMB_H; ++i) {
        uint32_t c = ta->cnt[i];
        if (c == 0u) {
            out_rgb[i * 3u + 0u] = 0u;
            out_rgb[i * 3u + 1u] = 0u;
            out_rgb[i * 3u + 2u] = 0u;
        } else {
            uint32_t half = c >> 1;
            out_rgb[i * 3u + 0u] = (uint8_t)((ta->sum[i * 3u + 0u] + half) / c);
            out_rgb[i * 3u + 1u] = (uint8_t)((ta->sum[i * 3u + 1u] + half) / c);
            out_rgb[i * 3u + 2u] = (uint8_t)((ta->sum[i * 3u + 2u] + half) / c);
        }
    }
}

/* =========================================================================
 * Parallel 2-Thread Decode (CPUs 0..1) + Blend/Thumbnail/Encode (CPU 2)
 * ========================================================================= */
#define RING_SLOTS 2

typedef struct decode_pipe {
    me_dbl_jdec_t *dec;
    uint8_t       *slots[RING_SLOTS];
    uint32_t       slot_rows[RING_SLOTS];
    int            slot_state[RING_SLOTS]; /* 0 = empty, 1 = filled */
    uint32_t       strip_h;
    uint32_t       stride;
    int            cpu_id;
    int            err;
    int            done;
    int            abort;
#if !defined(_WIN32)
    pthread_mutex_t mtx;
    pthread_cond_t  cv;
    pthread_t       thr;
#else
    CRITICAL_SECTION   cs;
    CONDITION_VARIABLE cv;
    HANDLE             thr;
#endif
} decode_pipe_t;

static void pipe_lock(decode_pipe_t *p) {
#if !defined(_WIN32)
    pthread_mutex_lock(&p->mtx);
#else
    EnterCriticalSection(&p->cs);
#endif
}

static void pipe_unlock(decode_pipe_t *p) {
#if !defined(_WIN32)
    pthread_mutex_unlock(&p->mtx);
#else
    LeaveCriticalSection(&p->cs);
#endif
}

static void pipe_wait(decode_pipe_t *p) {
#if !defined(_WIN32)
    pthread_cond_wait(&p->cv, &p->mtx);
#else
    SleepConditionVariableCS(&p->cv, &p->cs, INFINITE);
#endif
}

static void pipe_broadcast(decode_pipe_t *p) {
#if !defined(_WIN32)
    pthread_cond_broadcast(&p->cv);
#else
    WakeAllConditionVariable(&p->cv);
#endif
}

static uint32_t lcm_u32(uint32_t a, uint32_t b) {
    if (a == 0u) return b;
    if (b == 0u) return a;
    uint32_t x = a, y = b;
    while (y != 0u) {
        uint32_t t = x % y;
        x = y;
        y = t;
    }
    return (a / x) * b;
}

static int decode_one_strip(me_dbl_jdec_t *dec, uint8_t *dst, uint32_t stride,
                            uint32_t target_rows, uint32_t *out_rows) {
    uint32_t got = 0;
    while (got < target_rows && dec->cur_mcu_row < dec->mcu_rows) {
        uint32_t y_base = dec->cur_mcu_row * (uint32_t)dec->mcu_h;
        uint32_t next_rows = (y_base + dec->mcu_h <= dec->height)
            ? (uint32_t)dec->mcu_h
            : ((uint32_t)dec->height - y_base);
        if (got + next_rows > target_rows) return ME_DBL_ERR_INTERNAL;
        uint32_t r = 0;
        int rc = me_dbl_jdec_read_mcu_row(dec, dst + (size_t)got * stride, stride, &r);
        if (rc != ME_DBL_OK) return rc;
        got += r;
        if (r == 0u) break;
    }
    *out_rows = got;
    if (dec->cur_mcu_row >= dec->mcu_rows) {
        int frc = me_dbl_jdec_finish(dec);
        if (frc != ME_DBL_OK) return frc;
    }
    return ME_DBL_OK;
}

#if !defined(_WIN32)
static void *decode_worker_fn(void *arg)
#else
static DWORD WINAPI decode_worker_fn(LPVOID arg)
#endif
{
    decode_pipe_t *p = (decode_pipe_t *)arg;
    pin_current_thread_cpu(p->cpu_id);

    int slot = 0;
    for (;;) {
        pipe_lock(p);
        while (p->slot_state[slot] != 0 && !p->abort) {
            pipe_wait(p);
        }
        if (p->abort) {
            pipe_unlock(p);
            break;
        }
        pipe_unlock(p);

        uint32_t rows = 0;
        int rc = decode_one_strip(p->dec, p->slots[slot], p->stride, p->strip_h, &rows);

        pipe_lock(p);
        if (rc != ME_DBL_OK) {
            p->err = rc;
            p->done = 1;
            pipe_broadcast(p);
            pipe_unlock(p);
            break;
        }
        p->slot_rows[slot] = rows;
        p->slot_state[slot] = 1;
        int finished = (p->dec->cur_mcu_row >= p->dec->mcu_rows);
        if (finished) p->done = 1;
        pipe_broadcast(p);
        pipe_unlock(p);

        if (finished) break;
        slot = (slot + 1) % RING_SLOTS;
    }

#if !defined(_WIN32)
    return NULL;
#else
    return 0;
#endif
}

static void pipe_abort_and_join(decode_pipe_t *p, int started) {
    if (started) {
        pipe_lock(p);
        p->abort = 1;
        pipe_broadcast(p);
        pipe_unlock(p);
#if !defined(_WIN32)
        pthread_join(p->thr, NULL);
#else
        WaitForSingleObject(p->thr, INFINITE);
        CloseHandle(p->thr);
#endif
    }
#if !defined(_WIN32)
    pthread_cond_destroy(&p->cv);
    pthread_mutex_destroy(&p->mtx);
#else
    DeleteCriticalSection(&p->cs);
#endif
    for (int s = 0; s < RING_SLOTS; ++s) {
        free(p->slots[s]);
        p->slots[s] = NULL;
    }
}

static int pipe_init_start(decode_pipe_t *p, me_dbl_jdec_t *dec,
                           uint32_t strip_h, uint32_t stride, int cpu_id,
                           int threaded, int *out_started) {
    memset(p, 0, sizeof(*p));
    p->dec = dec;
    p->strip_h = strip_h;
    p->stride = stride;
    p->cpu_id = cpu_id;
    *out_started = 0;

    int nslots = threaded ? RING_SLOTS : 1;
    size_t slot_bytes = (size_t)strip_h * (size_t)stride;
    for (int s = 0; s < nslots; ++s) {
        p->slots[s] = (uint8_t *)malloc(slot_bytes);
        if (!p->slots[s]) {
            for (int k = 0; k < s; ++k) { free(p->slots[k]); p->slots[k] = NULL; }
            return ME_DBL_ERR_NOMEM;
        }
    }

#if !defined(_WIN32)
    pthread_mutex_init(&p->mtx, NULL);
    pthread_cond_init(&p->cv, NULL);
#else
    InitializeCriticalSection(&p->cs);
    InitializeConditionVariable(&p->cv);
#endif

    if (threaded) {
#if !defined(_WIN32)
        if (pthread_create(&p->thr, NULL, decode_worker_fn, p) != 0) {
            pipe_abort_and_join(p, 0);
            return ME_DBL_ERR_INTERNAL;
        }
#else
        p->thr = CreateThread(NULL, 0, decode_worker_fn, p, 0, NULL);
        if (!p->thr) {
            pipe_abort_and_join(p, 0);
            return ME_DBL_ERR_INTERNAL;
        }
#endif
        *out_started = 1;
    }
    return ME_DBL_OK;
}

/* Optional peer-liveness/cancel hook installed by me_dbl_daemon during socket RPCs.
 * Returning 0 aborts streaming encode & unlinks .tmp BEFORE final rename so a timed-out
 * or terminated AP RPC never leaves a 15-25 MiB orphan output file on /tmp_wbshd tmpfs. */
static int (*g_blend_commit_check_fn)(void *ctx) = NULL;
static void *g_blend_commit_check_ctx = NULL;

void me_dbl_jpeg_set_commit_hook(int (*fn)(void *ctx), void *ctx) {
    g_blend_commit_check_fn = fn;
    g_blend_commit_check_ctx = ctx;
}

/* =========================================================================
 * Public: Full Streaming 2-Shot JPEG Blend + EXIF/ICC + 160x120 Thumbnail
 * ========================================================================= */
int me_dbl_blend_2shot_files(const char *path1, const char *path2,
                             const char *out_path, uint8_t mode,
                             uint8_t quality, uint32_t flags,
                             me_dbl_blend_result_t *res) {
    if (res) memset(res, 0, sizeof(*res));
    if (!path1 || !path2 || !out_path) return ME_DBL_ERR_BAD_REQ;
    if (mode < ME_DBL_MODE_AVERAGE || mode > ME_DBL_MODE_ADDITIVE) return ME_DBL_ERR_BAD_MODE;
    if (quality == 0u) quality = ME_DBL_DEFAULT_QUALITY;
    if (quality > 100u) quality = 100u;

    /* Pin blend/encode main blend/encode thread to CPU 2 (CPUs 0..1 for decoders, never CPU 3) */
    pin_current_thread_cpu(2);

    /* 1. Scan EXIF/ICC/MPF metadata of Shot #1 & Shot #2 */
    me_dbl_exif_info_t exif1, exif2;
    me_dbl_exif_init(&exif1);
    me_dbl_exif_init(&exif2);
    int rc = me_dbl_exif_scan_file(path1, &exif1);
    if (rc != ME_DBL_OK) goto cleanup_exif;
    rc = me_dbl_exif_scan_file(path2, &exif2);
    if (rc != ME_DBL_OK) goto cleanup_exif;

    /* Orientation compatibility guard */
    if (exif1.orientation != exif2.orientation) {
        rc = ME_DBL_ERR_ORIENT_MISMATCH;
        goto cleanup_exif;
    }

    /* 2. Open both streaming JPEG decoders */
    me_dbl_jdec_t dec1, dec2;
    memset(&dec1, 0, sizeof(dec1));
    memset(&dec2, 0, sizeof(dec2));

    rc = me_dbl_jdec_open_file(&dec1, path1, 0u, 0u);
    if (rc != ME_DBL_OK) goto cleanup_exif;
    rc = me_dbl_jdec_open_file(&dec2, path2, 0u, 0u);
    if (rc != ME_DBL_OK) {
        me_dbl_jdec_close(&dec1);
        goto cleanup_exif;
    }

    /* Pixel dimension compatibility guard */
    if (dec1.width != dec2.width || dec1.height != dec2.height) {
        me_dbl_jdec_close(&dec1);
        me_dbl_jdec_close(&dec2);
        rc = ME_DBL_ERR_DIM_MISMATCH;
        goto cleanup_exif;
    }

    uint32_t width = dec1.width;
    uint32_t height = dec1.height;
    uint32_t stride = width * 3u;
    /* Strip height MUST be exact LCM of both MCU heights (e.g. 24 & 16 -> 48)
 * so neither decoder can ever overflow a strip slot. */
    uint32_t strip_h = lcm_u32(dec1.mcu_h, dec2.mcu_h);
    if (strip_h < 8u) strip_h = 8u;

    /* Enforce strict < 4 MiB streaming working-memory ceiling even for adversarial inputs */
    int threaded = ((flags & ME_DBL_BFLAG_SINGLE_THREAD) == 0u && height >= strip_h * 2u);
    uint64_t strip_bytes = (uint64_t)strip_h * (uint64_t)stride;
    if (threaded && strip_bytes * 5ULL > 3500ULL * 1024ULL) {
        threaded = 0;
    }
    if (strip_bytes * 3ULL > 3500ULL * 1024ULL) {
        rc = ME_DBL_ERR_JPEG_UNSUP;
        goto cleanup_decs;
    }

    /* Validate output path length for atomic `<out_path>.tmp` staging */
    char tmp_path[ME_DBL_PATH_MAX + 8u];
    size_t out_path_len = strlen(out_path);
    if (out_path_len == 0u || out_path_len >= ME_DBL_PATH_MAX) {
        rc = ME_DBL_ERR_BAD_REQ;
        goto cleanup_decs;
    }
    memcpy(tmp_path, out_path, out_path_len);
    memcpy(tmp_path + out_path_len, ".tmp", 5u);

    /* 3. Build clean Shot #2 EXIF APP1 header with reserved 160x120 thumbnail slot */
    int want_exif = ((flags & ME_DBL_BFLAG_NO_EXIF) == 0u);
    uint8_t *app1_buf = NULL;
    size_t app1_len = 0, thumb_len_off = 0, thumb_data_off = 0, thumb_max = 0;
    uint8_t resp_flags = 0u;

    if (want_exif) {
        app1_buf = (uint8_t *)malloc(ME_DBL_EXIF_THUMB_RESERVE + 4096u);
        if (!app1_buf) {
            rc = ME_DBL_ERR_NOMEM;
            goto cleanup_decs;
        }
        rc = me_dbl_exif_build_app1(&exif2, (uint16_t)width, (uint16_t)height,
                                    app1_buf, ME_DBL_EXIF_THUMB_RESERVE + 4096u,
                                    &app1_len, &thumb_len_off, &thumb_data_off, &thumb_max);
        if (rc != ME_DBL_OK) goto cleanup_app1;
        resp_flags |= ME_DBL_RFLAG_EXIF_COPIED;
        if (exif2.icc_count > 0u) resp_flags |= ME_DBL_RFLAG_ICC_COPIED;
        if (exif2.has_mpf)        resp_flags |= ME_DBL_RFLAG_MPF_STRIPPED;
    }

    /* 4. Allocate working buffers (streaming < 4 MiB even on 33MP!) */
    uint8_t *blend_strip = (uint8_t *)malloc((size_t)strip_bytes);
    thumb_accum_t *ta = want_exif ? (thumb_accum_t *)calloc(1u, sizeof(thumb_accum_t)) : NULL;
    uint8_t *enc_io = (uint8_t *)malloc(ME_DBL_JDEC_IO_BUF_SIZE);
    if (!blend_strip || (want_exif && !ta) || !enc_io) {
        rc = ME_DBL_ERR_NOMEM;
        free(blend_strip);
        free(ta);
        free(enc_io);
        goto cleanup_app1;
    }
    if (ta) {
        ta->src_w = width;
        ta->src_h = height;
    }

    /* 5. Open staging `.tmp` file (w+b so IFD1 thumbnail patches in-place before atomic rename) */
    FILE *out_fp = fopen(tmp_path, "w+b");
    if (!out_fp) {
        rc = ME_DBL_ERR_IO;
        free(blend_strip);
        free(ta);
        free(enc_io);
        goto cleanup_app1;
    }

    me_dbl_jenc_t enc;
    memset(&enc, 0, sizeof(enc));
    enc.fp = out_fp;
    enc.io_buf = enc_io;
    enc.width = width;
    enc.height = height;
    enc.is_444 = (flags & ME_DBL_BFLAG_SUBSAMPLE_444) ? 1 : 0;
    jenc_init_tables(&enc, (int)quality);
    jenc_write_headers(&enc, app1_buf, app1_len, want_exif ? &exif2 : NULL);

    /* Peak RAM tracking (bytes) */
    size_t peak_bytes = sizeof(dec1) + sizeof(dec2) + 3u * ME_DBL_JDEC_IO_BUF_SIZE
                      + (size_t)strip_bytes * (size_t)(threaded ? 5u : 3u)
                      + (want_exif ? (sizeof(thumb_accum_t) + ME_DBL_EXIF_THUMB_RESERVE + 4096u) : 0u);

    /* 6. Start parallel 2-thread decode pipes (CPU 0 & CPU 1) */
    decode_pipe_t p1, p2;
    int s1 = 0, s2 = 0;
    rc = pipe_init_start(&p1, &dec1, strip_h, stride, 0, threaded, &s1);
    if (rc != ME_DBL_OK) goto cleanup_out;
    rc = pipe_init_start(&p2, &dec2, strip_h, stride, 1, threaded, &s2);
    if (rc != ME_DBL_OK) {
        pipe_abort_and_join(&p1, s1);
        goto cleanup_out;
    }

    uint32_t y_done = 0;
    int slot = 0;
    while (y_done < height) {
        uint32_t rows1 = 0, rows2 = 0;
        const uint8_t *buf1 = NULL, *buf2 = NULL;

        if (threaded) {
            pipe_lock(&p1);
            while (p1.slot_state[slot] == 0 && !p1.err && !p1.done) pipe_wait(&p1);
            int e1 = p1.err;
            int has1 = p1.slot_state[slot];
            rows1 = p1.slot_rows[slot];
            pipe_unlock(&p1);
            if (e1 != ME_DBL_OK) { rc = e1; break; }
            if (!has1) { rc = ME_DBL_ERR_TRUNCATED; break; }

            pipe_lock(&p2);
            while (p2.slot_state[slot] == 0 && !p2.err && !p2.done) pipe_wait(&p2);
            int e2 = p2.err;
            int has2 = p2.slot_state[slot];
            rows2 = p2.slot_rows[slot];
            pipe_unlock(&p2);
            if (e2 != ME_DBL_OK) { rc = e2; break; }
            if (!has2) { rc = ME_DBL_ERR_TRUNCATED; break; }

            buf1 = p1.slots[slot];
            buf2 = p2.slots[slot];
        } else {
            rc = decode_one_strip(&dec1, p1.slots[0], stride, strip_h, &rows1);
            if (rc != ME_DBL_OK) break;
            rc = decode_one_strip(&dec2, p2.slots[0], stride, strip_h, &rows2);
            if (rc != ME_DBL_OK) break;
            buf1 = p1.slots[0];
            buf2 = p2.slots[0];
        }

        if (rows1 != rows2 || rows1 == 0u) {
            rc = ME_DBL_ERR_TRUNCATED;
            break;
        }

        /* Exact 8-bit sRGB blend (NEON on AArch64) */
        me_dbl_blend_rgb_row(blend_strip, buf1, buf2, (size_t)rows1 * (size_t)stride, mode);

        /* Release decoded strip slots back to producer threads immediately */
        if (threaded) {
            pipe_lock(&p1);
            p1.slot_state[slot] = 0;
            pipe_broadcast(&p1);
            pipe_unlock(&p1);

            pipe_lock(&p2);
            p2.slot_state[slot] = 0;
            pipe_broadcast(&p2);
            pipe_unlock(&p2);

            slot = (slot + 1) % RING_SLOTS;
        }

        /* Accumulate 160x120 thumbnail on the fly */
        if (ta) {
            thumb_accum_rows(ta, blend_strip, stride, y_done, rows1);
        }

        /* Stream-encode 8-row slices into output JPEG */
        for (uint32_t ry = 0; ry < rows1; ry += 8u) {
            uint32_t slice = (ry + 8u <= rows1) ? 8u : (rows1 - ry);
            jenc_encode_8rows(&enc, blend_strip + ry * stride, stride, slice);
            if (enc.io_err) { rc = ME_DBL_ERR_ENCODE; break; }
        }
        if (rc != ME_DBL_OK) break;

        if (g_blend_commit_check_fn && !g_blend_commit_check_fn(g_blend_commit_check_ctx)) {
            rc = ME_DBL_ERR_IO;
            break;
        }

        y_done += rows1;
    }

    pipe_abort_and_join(&p1, s1);
    pipe_abort_and_join(&p2, s2);

    if (rc == ME_DBL_OK) {
        jenc_flush_bits(&enc);
        jenc_put_byte(&enc, 0xFFu);
        jenc_put_byte(&enc, 0xD9u);
        jenc_flush_io(&enc);
        if (enc.io_err) rc = ME_DBL_ERR_ENCODE;
    }

    /* 7. Regenerate & patch fresh 160x120 blended JPEG thumbnail into APP1 IFD1 */
    if (rc == ME_DBL_OK && want_exif && ta) {
        uint8_t thumb_rgb[ME_DBL_THUMB_W * ME_DBL_THUMB_H * 3u];
        uint8_t thumb_jpg[ME_DBL_EXIF_THUMB_RESERVE];
        size_t thumb_sz = 0;
        thumb_finalize_rgb(ta, thumb_rgb);

        int trc = me_dbl_jenc_encode_mem_rgb(thumb_rgb, ME_DBL_THUMB_W, ME_DBL_THUMB_H,
                                             82, thumb_jpg, thumb_max, &thumb_sz);
        if (trc != ME_DBL_OK) {
            trc = me_dbl_jenc_encode_mem_rgb(thumb_rgb, ME_DBL_THUMB_W, ME_DBL_THUMB_H,
                                             60, thumb_jpg, thumb_max, &thumb_sz);
        }
        if (trc == ME_DBL_OK && thumb_sz > 0u && thumb_sz <= thumb_max) {
            /* SOI is 2 bytes before APP1 */
            uint64_t len_file_off = 2u + (uint64_t)thumb_len_off;
            uint64_t data_file_off = 2u + (uint64_t)thumb_data_off;
            uint8_t len_le[4] = {
                (uint8_t)(thumb_sz & 0xFFu),
                (uint8_t)((thumb_sz >> 8) & 0xFFu),
                (uint8_t)((thumb_sz >> 16) & 0xFFu),
                (uint8_t)((thumb_sz >> 24) & 0xFFu)
            };
            if (seek64_j(out_fp, len_file_off) == 0 &&
                fwrite(len_le, 1u, 4u, out_fp) == 4u &&
                seek64_j(out_fp, data_file_off) == 0 &&
                fwrite(thumb_jpg, 1u, thumb_sz, out_fp) == thumb_sz) {
                resp_flags |= ME_DBL_RFLAG_THUMB_REBUILT;
            }
        }
    }

    uint64_t total_out = 0;
    if (rc == ME_DBL_OK) {
        if (fflush(out_fp) != 0) rc = ME_DBL_ERR_IO;
        else total_out = file_size64_j(out_fp);
    }

cleanup_out:
    if (fclose(out_fp) != 0 && rc == ME_DBL_OK) rc = ME_DBL_ERR_IO;
    if (rc == ME_DBL_OK && g_blend_commit_check_fn &&
        !g_blend_commit_check_fn(g_blend_commit_check_ctx)) {
        rc = ME_DBL_ERR_IO;
    }
    if (rc == ME_DBL_OK) {
#if defined(_WIN32)
        remove(out_path);
#endif
        if (rename(tmp_path, out_path) != 0) {
            remove(tmp_path);
            rc = ME_DBL_ERR_IO;
        } else if (res) {
            res->out_bytes = (uint32_t)(total_out <= 0xFFFFFFFFu ? total_out : 0xFFFFFFFFu);
            res->width = (uint16_t)width;
            res->height = (uint16_t)height;
            res->exif_orient = exif2.orientation;
            res->resp_flags = resp_flags;
            res->peak_mem_kb = (uint32_t)((peak_bytes + 1023u) / 1024u);
        }
    } else {
        remove(tmp_path);
    }
    free(blend_strip);
    free(ta);
    free(enc_io);
cleanup_app1:
    free(app1_buf);
cleanup_decs:
    me_dbl_jdec_close(&dec1);
    me_dbl_jdec_close(&dec2);
cleanup_exif:
    me_dbl_exif_free(&exif1);
    me_dbl_exif_free(&exif2);
    return rc;
}
