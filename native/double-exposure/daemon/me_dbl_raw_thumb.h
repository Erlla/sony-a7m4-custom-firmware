/*
 * me_dbl_raw_thumb.h — RAW Video Playback Thumbnail Card Renderer & Encoder
 *
 * Implements `ME_DBL_OP_RAW_THUMB = 4` for `me_dbl_daemon`:
 *   - Decodes stride-sampled Frame 0 Bayer strips from `/tmp_wbshd/raw_thumb_in.bin`
 *     (Sony RDC6 128 B/tile .SRAW, CinemaDNG 12-bit packed / 16-bit LE .DNG, or RAW16 B2R).
 *   - Performs fast RGGB 2x2 quad demosaic + anti-aliased resampling to 1296x864 (3:2)
 *     or 1280x720 (16:9), A7M4 D65 ColorMatrix, bounded auto-exposure + soft highlight
 *     rolloff + exact sRGB gamma.
 *   - Renders an unobstructed left-side floating glass HUD metadata card with built-in bitmap font.
 *   - Encodes Baseline NEON Q88 JPEG + EXIF APP1 + 160x120 IFD1 thumbnail atomically to
 *     `/tmp_wbshd/raw_thumb_out.jpg`.
 */
#ifndef ME_DBL_RAW_THUMB_H
#define ME_DBL_RAW_THUMB_H

#include <stdint.h>

typedef struct me_dbl_raw_thumb_result {
    uint32_t out_bytes;
    uint16_t width;
    uint16_t height;
    uint8_t  resp_flags;
    uint32_t peak_mem_kb;
} me_dbl_raw_thumb_result_t;

int me_dbl_render_raw_thumb_file(const char *in_path,
                                 const char *out_path,
                                 uint8_t quality,
                                 uint32_t flags,
                                 me_dbl_raw_thumb_result_t *res);

#endif /* ME_DBL_RAW_THUMB_H */
