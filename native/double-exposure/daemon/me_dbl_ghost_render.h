/*
 * me_dbl_ghost_render.h — 3-Tier Fast Ghost Renderer for A7M4 Full-Screen Overlay
 *
 * Pipeline:
 *   Tier 1: Embedded preview JPEG (~1616x1080 via APP2 MPF offset or tail scan)
 *   Tier 2: DC-only 1/8-scale decode (~876x584 for 33MP, skips AC & IDCT)
 *   Tier 3: Full streaming MCU-row JPEG decode fallback (< 2 MiB RAM!)
 *
 * Post-decode:
 *   - EXIF Orientation (1..8) parsing & transform (WYSIWYG sensor raster by
 *     default for Sony camera LiveView alignment; explicit 1..8 rotation/flip
 *     via ME_DBL_GFLAG_APPLY_EXIF_ORIENT)
 *   - Exact separable fractional area-average (box) downscale (zero aliasing;
 *     default full-stretch 3:2 -> 640x480 matching Sony Rear LCD OSD stretch)
 *   - 4x4 Bayer ordered dithering into LE uint16_t RGBA4444 (0xRGBA, alpha=8)
 *   - Writes `/tmp_wbshd/me_dbl_ghost.bin` (64B 'MGH1' header + 3 contiguous
 *     614,400 B planes: Land 640x480, Port CW 480x640, Port CCW 480x640)
 *     atomically via tmp + rename.
 */
#ifndef ME_DBL_GHOST_RENDER_H
#define ME_DBL_GHOST_RENDER_H

#include <stdint.h>

typedef struct me_dbl_ghost_result {
    uint32_t out_bytes;
    uint16_t src_width;
    uint16_t src_height;
    uint8_t  tier_used;     /* 1 = EXIF preview, 2 = DC-only, 3 = full streaming */
    uint8_t  exif_orient;   /* 1..8 */
    uint32_t peak_mem_kb;
    uint32_t generation;
} me_dbl_ghost_result_t;

int me_dbl_render_ghost_file(const char *in_jpg_path,
                             const char *out_ghost_bin_path,
                             uint8_t alpha,
                             uint32_t flags,
                             uint32_t generation,
                             me_dbl_ghost_result_t *res);

/* Exposed for direct unit testing: applies EXIF Orientation 1..8 to RGB24 buffer */
int me_dbl_apply_exif_orient_rgb(const uint8_t *src, uint32_t w, uint32_t h,
                                 uint8_t orient,
                                 uint8_t **out_rgb, uint32_t *out_w, uint32_t *out_h);

#endif /* ME_DBL_GHOST_RENDER_H */
