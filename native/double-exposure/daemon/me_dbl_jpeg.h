/*
 * me_dbl_jpeg.h — Sony-Safe Streaming MCU-Row JPEG Codec & 2-Shot Parallel Blender
 *
 * Features:
 *   - Handles Baseline (SOF0) & Extended Sequential (SOF1) 8-bit JPEG:
 *     Grayscale, YCbCr 4:4:4, 4:2:2 (Sony A7M4 native), 4:2:0, 4:4:0,
 *     standard & custom DHT, 8/16-bit DQT, DRI/RST0..7 markers.
 *   - NEVER rejects Sony APP1 EXIF/XMP or APP2 MPF/ICC segments.
 *   - Peak codec RAM < 4 MiB even on 33 MP (7008x4672) photos.
 *   - Supports DC-only 1/8-scale decode for Tier 2 Ghost Rendering.
 *   - Parallel 2-thread decode (CPUs 0..1) + NEON blend/thumbnail/encode (CPU 2),
 *     never touching RT-shielded CPU 3.
 *   - Exact 8-bit sRGB blend modes (1 Average, 2 Brighten, 3 Darken, 4 Additive).
 *   - Preserves Shot #2 EXIF + ICC, strips stale MPF, regenerates fresh 160x120
 *     blended JPEG thumbnail in-place in a single streaming pass.
 */
#ifndef ME_DBL_JPEG_H
#define ME_DBL_JPEG_H

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#define ME_DBL_JDEC_IO_BUF_SIZE 65536u
#define ME_DBL_JDEC_FAST_BITS   10u
#define ME_DBL_JDEC_FAST_SIZE   (1u << ME_DBL_JDEC_FAST_BITS)

typedef struct me_dbl_huff_dec {
    uint8_t  valid;
    /* Packed 1-load fast Huffman LUT: (sym << 8) | code_len, or 0 if code > FAST_BITS */
    uint16_t fast_lut[ME_DBL_JDEC_FAST_SIZE];
    /* 1-lookup AC-skip table for Tier 2 DC-only & Tier 1 half-IDCT tail skip:
     *   0          = code > FAST_BITS (slow path)
     *   bit 15     = EOB  (low byte = code_len)
     *   bit 14     = ZRL  (low byte = code_len, bits 13:8 = 16)
     *   otherwise  = AC   (low byte = code_len + sz, bits 13:8 = run + 1) */
    uint16_t ac_skip[ME_DBL_JDEC_FAST_SIZE];
    int32_t  maxcode[17];
    int32_t  valoffset[17];
    uint8_t  huffval[256];
} me_dbl_huff_dec_t;

typedef struct me_dbl_comp_info {
    uint8_t id;
    uint8_t h_samp;
    uint8_t v_samp;
    uint8_t tq;
    uint8_t td;
    uint8_t ta;
    int32_t dc_pred;
} me_dbl_comp_info_t;

typedef struct me_dbl_jdec {
    FILE     *fp;
    int       owns_fp;
    uint64_t  stream_start;
    uint64_t  stream_end;
    uint64_t  stream_pos;

    uint8_t  *io_buf;
    size_t    io_pos;
    size_t    io_len;

    uint64_t  bitbuf;
    int       bitcnt;
    int       eof_pad_bits;
    uint8_t   eof_hit;
    uint8_t   marker_hit;
    uint8_t   pending_marker;
    uint8_t   saw_eoi;

    uint16_t  width;
    uint16_t  height;
    uint8_t   num_comp;
    uint8_t   max_h;
    uint8_t   max_v;
    uint16_t  mcu_w;
    uint16_t  mcu_h;
    uint32_t  mcu_cols;
    uint32_t  mcu_rows;
    uint32_t  cur_mcu_row;

    uint16_t  restart_interval;
    uint32_t  mcus_until_rst;

    uint16_t  qtable[4][64];
    uint16_t  qtable_zz[4][64];
    uint8_t   qtable_valid[4];

    me_dbl_huff_dec_t dc_tab[4];
    me_dbl_huff_dec_t ac_tab[4];

    me_dbl_comp_info_t comp[3];
    uint8_t   scan_comp_idx[3];
    uint8_t   scan_num_comp;

    /* Per-MCU decoded 8x8 block scratch (up to 10 blocks) */
    uint8_t   mcu_blocks[3][16][64];
} me_dbl_jdec_t;

typedef struct me_dbl_blend_result {
    uint32_t out_bytes;
    uint16_t width;
    uint16_t height;
    uint8_t  exif_orient;
    uint8_t  resp_flags;
    uint32_t peak_mem_kb;
} me_dbl_blend_result_t;

struct me_dbl_exif_info;

typedef struct me_dbl_encode_result {
    uint32_t out_bytes;
    uint16_t width;
    uint16_t height;
    uint8_t  resp_flags;
    uint32_t peak_mem_kb;
} me_dbl_encode_result_t;

/* Streaming Decoder API */
int  me_dbl_jdec_open_file(me_dbl_jdec_t *dec, const char *path,
                           uint64_t start_off, uint64_t max_len);
int  me_dbl_jdec_open_fp(me_dbl_jdec_t *dec, FILE *fp,
                         uint64_t start_off, uint64_t max_len);
int  me_dbl_jdec_read_mcu_row(me_dbl_jdec_t *dec, uint8_t *rgb_out,
                              uint32_t rgb_stride, uint32_t *out_rows);
int  me_dbl_jdec_read_mcu_row_half(me_dbl_jdec_t *dec, uint8_t *rgb_out,
                                   uint32_t rgb_stride, uint32_t *out_rows);
int  me_dbl_jdec_finish(me_dbl_jdec_t *dec);
int  me_dbl_jdec_decode_dc_only(me_dbl_jdec_t *dec, uint8_t **out_rgb,
                                uint32_t *out_w, uint32_t *out_h);
void me_dbl_jdec_close(me_dbl_jdec_t *dec);

/* In-memory Baseline JPEG Encoder (used for 160x120 EXIF thumbnail) */
int  me_dbl_jenc_encode_mem_rgb(const uint8_t *rgb, uint32_t w, uint32_t h,
                                int quality, uint8_t *dst, size_t dst_cap,
                                size_t *out_len);

/* Atomic Baseline NEON JPEG File Encoder with EXIF APP1 + 160x120 IFD1 Thumbnail */
int  me_dbl_jenc_write_rgb_file(const uint8_t *rgb, uint32_t width, uint32_t height,
                                uint32_t stride, const char *out_path,
                                uint8_t quality, uint32_t flags,
                                const struct me_dbl_exif_info *exif,
                                me_dbl_encode_result_t *res);

/* NEON / Scalar exact 8-bit sRGB row blender */
void me_dbl_blend_rgb_row(uint8_t *dst, const uint8_t *a, const uint8_t *b,
                          size_t nbytes, uint8_t mode);

/* Optional peer-liveness commit hook (installed by me_dbl_daemon for socket RPCs) */
void me_dbl_jpeg_set_commit_hook(int (*fn)(void *ctx), void *ctx);
int  me_dbl_jpeg_commit_allowed(void);

/* Full Parallel Streaming 2-Shot Blend + EXIF/ICC + 160x120 Thumbnail Rebuild */
int  me_dbl_blend_2shot_files(const char *path1, const char *path2,
                              const char *out_path, uint8_t mode,
                              uint8_t quality, uint32_t flags,
                              me_dbl_blend_result_t *res);

#endif /* ME_DBL_JPEG_H */
