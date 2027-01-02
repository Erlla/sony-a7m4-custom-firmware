/*
 * me_dbl_proto.h — Shared IPC & Ghost Binary Protocol for A7M4 Double Exposure
 *
 * Included by BOTH:
 *   1. Standalone AP Linux daemon (`me_dbl_daemon`, aarch64-linux-musl C99)
 *   2. Freestanding AArch64 `appFw.so` modules (`me_dbl_ap.c`, `me_dbl_ghost.c`,
 *      compiled with `-target aarch64-freestanding-none -mstrict-align
 *      -mgeneral-regs-only -ffreestanding -fno-builtin`)
 *
 * Constraints:
 *   - Uses ONLY `<stdint.h>` (no libc headers, no dynamic types, no pointers).
 *   - All structs have fixed little-endian layout, natural 4-byte field
 *     alignment, zero implicit padding, and compile-time size assertions.
 */
#ifndef ME_DBL_PROTO_H
#define ME_DBL_PROTO_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* =========================================================================
 * 1. Filesystem & Socket Paths
 * ========================================================================= */
#define ME_DBL_SOCK_PATH       "/tmp_wbshd/me_dbl.sock"

#define ME_DBL_STAGE_IN1       "/tmp_wbshd/me_in1.jpg"
#define ME_DBL_STAGE_IN2       "/tmp_wbshd/me_in2.jpg"
#define ME_DBL_STAGE_OUT       "/tmp_wbshd/me_out.jpg"
#define ME_DBL_GHOST_BIN       "/tmp_wbshd/me_dbl_ghost.bin"
#define ME_DBL_RAW_THUMB_IN    "/tmp_wbshd/raw_thumb_in.bin"
#define ME_DBL_RAW_THUMB_OUT   "/tmp_wbshd/raw_thumb_out.jpg"

#define ME_DBL_CFG_PATH        "/setting/me_dbl.dat"
#define ME_DBL_GHOST_ON_PATH   "/setting/ghost8.on"
#define ME_DBL_GHOST_OFF_PATH  "/setting/ghost8.off"

/* =========================================================================
 * 2. Blend Modes & Screen Rotation Enums
 * ========================================================================= */
enum me_dbl_mode {
    ME_DBL_MODE_OFF      = 0, /* 关 / Off */
    ME_DBL_MODE_AVERAGE  = 1, /* 平均 / Average:  (a + b + 1) >> 1 */
    ME_DBL_MODE_BRIGHTEN = 2, /* 亮部 / Brighten: max(a, b) */
    ME_DBL_MODE_DARKEN   = 3, /* 暗部 / Darken:   min(a, b) */
    ME_DBL_MODE_ADDITIVE = 4, /* 叠加 / Additive: min(255, a + b) */
    ME_DBL_MODE_COUNT    = 5
};

/*
 * Matches Sony A7M4 `GraphicsEngine::setScreenRotate` (`appFw` PLT 0x01715240).
 * Note that Portrait CCW is value 3 (NOT 2).
 */
enum me_dbl_rot {
    ME_DBL_ROT_LAND = 0, /* 640x480 Landscape */
    ME_DBL_ROT_CW   = 1, /* 480x640 Portrait CW  */
    ME_DBL_ROT_CCW  = 3  /* 480x640 Portrait CCW */
};

/* Contiguous plane indices inside `/tmp_wbshd/me_dbl_ghost.bin` */
enum me_dbl_ghost_plane {
    ME_DBL_PLANE_LAND  = 0, /* 640x480 Landscape */
    ME_DBL_PLANE_CW    = 1, /* 480x640 Portrait CW (pre-rotated opposite to screen rot) */
    ME_DBL_PLANE_CCW   = 2, /* 480x640 Portrait CCW (pre-rotated opposite to screen rot) */
    ME_DBL_PLANE_COUNT = 3
};

static inline uint32_t me_dbl_rot_to_plane(uint32_t rot) {
    if (rot == (uint32_t)ME_DBL_ROT_CW)  return (uint32_t)ME_DBL_PLANE_CW;
    if (rot == (uint32_t)ME_DBL_ROT_CCW) return (uint32_t)ME_DBL_PLANE_CCW;
    return (uint32_t)ME_DBL_PLANE_LAND;
}

/* =========================================================================
 * 3. Wire RPC Constants & Status Codes
 * ========================================================================= */
/* Little-endian 4CC: 'M','E','D','1' in memory */
#define ME_DBL_RPC_MAGIC        0x3144454Du
#define ME_DBL_RPC_VERSION      1u
#define ME_DBL_PATH_MAX                256u
#define ME_DBL_DEFAULT_QUALITY         95u
#define ME_DBL_RAW_THUMB_DEFAULT_QUALITY 88u

enum me_dbl_op {
    ME_DBL_OP_PING         = 1,
    ME_DBL_OP_RENDER_GHOST = 2,
    ME_DBL_OP_BLEND_2SHOT  = 3,
    ME_DBL_OP_RAW_THUMB    = 4
};

/* Flags for OP_RENDER_GHOST (`req.flags`) */
#define ME_DBL_GFLAG_MAP_MASK      0x00000003u
#define ME_DBL_GFLAG_MAP_STRETCH   0x00000000u /* Full-stretch photo -> 640x480 (default, Sony OSD 3:2 stretch) */
#define ME_DBL_GFLAG_MAP_LETTERBOX 0x00000001u /* Preserve aspect ratio inside 640x480 with A=0 bars */
#define ME_DBL_GFLAG_MAP_CROP      0x00000002u /* Center-crop to 4:3 then scale to 640x480 */
#define ME_DBL_GFLAG_HUD_CUTOUT    0x00000004u /* Optional: zero alpha (A=0) over A7M4 HUD bands */
#define ME_DBL_GFLAG_FORCE_FULL        0x00000008u /* Skip Tier 1 preview & Tier 2 DC-only; force Tier 3 full decode */
#define ME_DBL_GFLAG_NO_DITHER         0x00000010u /* Disable 4x4 Bayer dithering (diagnostic/test only) */
#define ME_DBL_GFLAG_APPLY_EXIF_ORIENT 0x00000020u /* Apply EXIF 1..8 rotate/flip to source pixels (default: WYSIWYG sensor raster) */

/* Flags for OP_BLEND_2SHOT (`req.flags`) */
#define ME_DBL_BFLAG_NONE          0x00000000u /* Default: 4:2:2 output, preserve Shot #2 EXIF, rebuild 160x120 thumb */
#define ME_DBL_BFLAG_NO_EXIF       0x00000001u /* Omit EXIF/ICC copy (minimal JFIF output) */
#define ME_DBL_BFLAG_SUBSAMPLE_444 0x00000002u /* Encode output as 4:4:4 instead of Sony-native 4:2:2 */
#define ME_DBL_BFLAG_SINGLE_THREAD 0x00000004u /* Force single-threaded decode/blend (diagnostic/test) */

/* Flags for OP_RAW_THUMB (`req.flags`) */
#define ME_DBL_RTFLAG_NONE          0x00000000u /* Default: auto 1280x854/720, Q88, HUD bars, EXIF+160x120 IFD1 */
#define ME_DBL_RTFLAG_NO_HUD        0x00000001u /* Omit top/bottom HUD info bars (diagnostic/test) */
#define ME_DBL_RTFLAG_NO_EXIF       0x00000002u /* Omit EXIF APP1 / IFD1 thumbnail */
#define ME_DBL_RTFLAG_SUBSAMPLE_444 0x00000004u /* Encode output as 4:4:4 instead of Sony-native 4:2:2 */

/* Response detail flags (`resp.flags`) */
#define ME_DBL_RFLAG_EXIF_COPIED   0x01u
#define ME_DBL_RFLAG_THUMB_REBUILT 0x02u
#define ME_DBL_RFLAG_ICC_COPIED    0x04u
#define ME_DBL_RFLAG_MPF_STRIPPED  0x08u

/* RPC Status codes (`resp.status`) */
enum me_dbl_status {
    ME_DBL_OK                  =  0,
    ME_DBL_ERR_BAD_REQ         = -1,
    ME_DBL_ERR_BAD_MAGIC       = -2,
    ME_DBL_ERR_BAD_OP          = -3,
    ME_DBL_ERR_BAD_MODE        = -4,
    ME_DBL_ERR_IO              = -5,
    ME_DBL_ERR_JPEG_PARSE      = -6,
    ME_DBL_ERR_JPEG_UNSUP      = -7,
    ME_DBL_ERR_DIM_MISMATCH    = -8,
    ME_DBL_ERR_ORIENT_MISMATCH = -9,
    ME_DBL_ERR_NOMEM           = -10,
    ME_DBL_ERR_TRUNCATED       = -11,
    ME_DBL_ERR_ENCODE          = -12,
    ME_DBL_ERR_INTERNAL        = -13
};

/* =========================================================================
 * 4. Wire RPC Request & Response Structs (fixed-size, LE, 4B-aligned)
 * ========================================================================= */
typedef struct __attribute__((packed, aligned(4))) me_dbl_req {
    uint32_t magic;                     /* +0x00: ME_DBL_RPC_MAGIC ('MED1') */
    uint16_t version;                   /* +0x04: ME_DBL_RPC_VERSION (1) */
    uint16_t opcode;                    /* +0x06: enum me_dbl_op */
    uint32_t seq;                       /* +0x08: caller correlation sequence */
    uint8_t  mode;                      /* +0x0c: OP_BLEND_2SHOT: enum me_dbl_mode (1..4) */
    uint8_t  alpha;                     /* +0x0d: OP_RENDER_GHOST: 1..15 (0 -> default 8) */
    uint8_t  quality;                   /* +0x0e: OP_BLEND_2SHOT: 1..100 (0 -> default 95) */
    uint8_t  reserved_u8;               /* +0x0f: 0 */
    uint32_t flags;                     /* +0x10: ME_DBL_GFLAG_* or ME_DBL_BFLAG_* */
    uint32_t reserved[3];               /* +0x14..+0x1f: 0 */
    char     path1[ME_DBL_PATH_MAX];    /* +0x20: input JPG (ghost) or Shot #1 JPG (blend) */
    char     path2[ME_DBL_PATH_MAX];    /* +0x120: Shot #2 JPG (blend); NUL-terminated */
    char     out_path[ME_DBL_PATH_MAX]; /* +0x220: output ghost.bin or blended out.jpg */
} me_dbl_req_t;                         /* 0x320 = 800 bytes */

typedef struct __attribute__((packed, aligned(4))) me_dbl_resp {
    uint32_t magic;          /* +0x00: ME_DBL_RPC_MAGIC ('MED1') */
    uint16_t version;        /* +0x04: ME_DBL_RPC_VERSION (1) */
    uint16_t opcode;         /* +0x06: echoed opcode */
    uint32_t seq;            /* +0x08: echoed seq */
    int32_t  status;         /* +0x0c: 0 (ME_DBL_OK) or negative enum me_dbl_status */
    uint32_t elapsed_ms;     /* +0x10: wall-clock runtime inside daemon (ms) */
    uint32_t out_bytes;      /* +0x14: output file size in bytes */
    uint16_t out_width;      /* +0x18: output width in pixels */
    uint16_t out_height;     /* +0x1a: output height in pixels */
    uint8_t  tier_used;      /* +0x1c: OP_RENDER_GHOST: 1=EXIF preview, 2=DC-only, 3=full */
    uint8_t  exif_orient;    /* +0x1d: source EXIF orientation (1..8) */
    uint8_t  flags;          /* +0x1e: ME_DBL_RFLAG_* */
    uint8_t  reserved_u8;    /* +0x1f: 0 */
    uint32_t peak_mem_kb;    /* +0x20: working memory peak estimate (KiB) */
    uint32_t detail_code;    /* +0x24: secondary diagnostic code (errno / marker) */
    uint32_t reserved[6];    /* +0x28..+0x3f: 0 */
} me_dbl_resp_t;             /* 0x40 = 64 bytes */

/* =========================================================================
 * 5. Ghost Binary Format (`/tmp_wbshd/me_dbl_ghost.bin`)
 *
 * File layout (total 1,843,264 bytes):
 *   [0x000000 .. 0x00003F] me_dbl_ghost_hdr_t (64 bytes)
 *   [0x000040 .. 0x09603F] Plane 0: Landscape    640x480 RGBA4444 (614,400 B)
 *   [0x096040 .. 0x12C03F] Plane 1: Portrait CW  480x640 RGBA4444 (614,400 B)
 *   [0x12C040 .. 0x1C203F] Plane 2: Portrait CCW 480x640 RGBA4444 (614,400 B)
 *
 * Pixel format: little-endian uint16_t `0xRGBA`:
 *   R = (px >> 12) & 0xF, G = (px >> 8) & 0xF, B = (px >> 4) & 0xF, A = px & 0xF.
 * ========================================================================= */
/* Little-endian 4CC: 'M','G','H','1' in memory */
#define ME_DBL_GHOST_MAGIC         0x3148474Du
#define ME_DBL_GHOST_VERSION       1u
#define ME_DBL_GHOST_W             640u
#define ME_DBL_GHOST_H             480u
#define ME_DBL_GHOST_ALPHA_DEFAULT 8u
#define ME_DBL_GHOST_HDR_BYTES     64u
#define ME_DBL_GHOST_PLANE_BYTES   (ME_DBL_GHOST_W * ME_DBL_GHOST_H * 2u) /* 614,400 B */
#define ME_DBL_GHOST_TOTAL_BYTES   (ME_DBL_GHOST_HDR_BYTES + 3u * ME_DBL_GHOST_PLANE_BYTES) /* 1,843,264 B */

#define ME_DBL_GHOST_PLANE_OFF(idx) \
    (ME_DBL_GHOST_HDR_BYTES + ((uint32_t)(idx) * ME_DBL_GHOST_PLANE_BYTES))

/* Ghost header flags (`hdr.flags`) */
#define ME_DBL_GHDR_FLAG_DITHERED    0x0001u
#define ME_DBL_GHDR_FLAG_HUD_CUTOUT  0x0002u
#define ME_DBL_GHDR_FLAG_LETTERBOX   0x0004u
#define ME_DBL_GHDR_FLAG_CROP        0x0008u

typedef struct __attribute__((packed, aligned(4))) me_dbl_ghost_hdr {
    uint32_t magic;         /* +0x00: ME_DBL_GHOST_MAGIC ('MGH1') */
    uint16_t version;       /* +0x04: ME_DBL_GHOST_VERSION (1) */
    uint16_t flags;         /* +0x06: ME_DBL_GHDR_FLAG_* */
    uint16_t width;         /* +0x08: 640 (Landscape width) */
    uint16_t height;        /* +0x0a: 480 (Landscape height) */
    uint16_t port_width;    /* +0x0c: 480 (Portrait width) */
    uint16_t port_height;   /* +0x0e: 640 (Portrait height) */
    uint8_t  alpha;         /* +0x10: RGBA4444 alpha (default 8) */
    uint8_t  exif_orient;   /* +0x11: source EXIF orientation (1..8) */
    uint8_t  tier_used;     /* +0x12: 1=EXIF preview, 2=DC-only, 3=full */
    uint8_t  plane_count;   /* +0x13: 3 */
    uint32_t plane_bytes;   /* +0x14: 614400 */
    uint32_t plane_off[3];  /* +0x18..+0x23: {64, 614464, 1228864} */
    uint16_t src_w;         /* +0x24: decoded source width before downscale */
    uint16_t src_h;         /* +0x26: decoded source height before downscale */
    uint32_t generation;    /* +0x28: monotonic counter bumped by daemon */
    uint32_t reserved[5];   /* +0x2c..+0x3f: 0 */
} me_dbl_ghost_hdr_t;       /* 0x40 = 64 bytes */

/* =========================================================================
 * 6. RAW Video Thumbnail Input Format (`/tmp_wbshd/raw_thumb_in.bin`)
 *
 * File layout:
 *   [0x0000 .. 0x00FF] me_dbl_raw_thumb_hdr_t (256 bytes, LE, naturally aligned)
 *   [0x0100 .. EOF]    `sampled_tile_rows` consecutive 2-row Bayer strips, each
 *                      `tile_row_stride_bytes` bytes long, uniformly stride-sampled
 *                      across the active vertical span [crop_y, crop_y + active_h):
 *                        - raw_fmt == 6  (RDC6 .SRAW): 128 B/tile (64x2 px),
 *                          `tile_row_stride_bytes == canvas_w * 2` (canvas_w % 64 == 0).
 *                        - raw_fmt == 0  (DNG12 .DNG): CinemaDNG 1.4 12-bit MSB-first
 *                          packed raster, 2 consecutive rows of `tile_row_stride_bytes / 2`
 *                          bytes each (min `active_w * 3 / 2` per row -> `active_w * 3`).
 *                        - raw_fmt == 1  (DNG16 .DNG): 16-bit LE uncompressed raster,
 *                          2 consecutive rows of `tile_row_stride_bytes / 2` bytes each.
 *                        - raw_fmt == 16 (RAW16 B2R .SRAW): 2x2 RGGB quad interleaved
 *                          16-bit LE, `tile_row_stride_bytes >= canvas_w * 4`.
 *
 * RPC usage (`ME_DBL_OP_RAW_THUMB = 4`):
 *   - req.path1    = "/tmp_wbshd/raw_thumb_in.bin"
 *   - req.path2    = "" (unused)
 *   - req.out_path = "/tmp_wbshd/raw_thumb_out.jpg"
 *   - req.quality  = 1..100 (0 -> ME_DBL_RAW_THUMB_DEFAULT_QUALITY = 88)
 *   - req.flags    = ME_DBL_RTFLAG_* (0 = default)
 * ========================================================================= */
/* Little-endian 4CC: 'M','R','T','1' in memory */
#define ME_DBL_RAW_THUMB_MAGIC     0x3154524Du
#define ME_DBL_RAW_THUMB_VERSION   1u
#define ME_DBL_RAW_THUMB_HDR_BYTES 256u

enum me_dbl_raw_fmt {
    ME_DBL_RAW_FMT_DNG12     = 0u,  /* CinemaDNG 12-bit MSB-first packed raster */
    ME_DBL_RAW_FMT_DNG16     = 1u,  /* 16-bit LE uncompressed raster */
    ME_DBL_RAW_FMT_RDC6      = 6u,  /* Sony RDC6 128 B/tile (64x2 px) .SRAW */
    ME_DBL_RAW_FMT_RAW16_B2R = 16u  /* Sony RAW16 2x2 RGGB B2R interleaved .SRAW */
};

/* Slot / storage flags (`hdr.slot_flags`) */
#define ME_DBL_RTSLOT_SLOT1        0x01u
#define ME_DBL_RTSLOT_SLOT2        0x02u
#define ME_DBL_RTSLOT_USB_SSD      0x04u

/* Optional EXIF detail flags (`hdr.exif_flags`) */
#define ME_DBL_RTEXIF_EV_VALID     0x01u
#define ME_DBL_RTEXIF_WB_VALID     0x02u

typedef struct __attribute__((packed, aligned(4))) me_dbl_raw_thumb_hdr {
    uint32_t magic;                 /* +0x00: ME_DBL_RAW_THUMB_MAGIC ('MRT1') */
    uint16_t version;               /* +0x04: ME_DBL_RAW_THUMB_VERSION (1) */
    uint16_t raw_fmt;               /* +0x06: enum me_dbl_raw_fmt (0, 1, 6, 16) */
    uint16_t canvas_w;              /* +0x08: coded width (e.g. 2368, 7040; DNG = active_w) */
    uint16_t canvas_h;              /* +0x0a: coded height (e.g. 1322, 4680; DNG = active_h) */
    uint16_t active_w;              /* +0x0c: active Bayer width (even; e.g. 2334, 7008) */
    uint16_t active_h;              /* +0x0e: active Bayer height (even; e.g. 1314, 4672) */
    uint16_t crop_x;                /* +0x10: even X offset into coded strip (RDC6: 2/6/12; DNG: 0) */
    uint16_t crop_y;                /* +0x12: even Y offset in full frame (metadata reference) */
    uint16_t sampled_tile_rows;     /* +0x14: count of sampled 2-row strips at offset 0x100 */
    uint16_t bit_shift;             /* +0x16: right-shift from 14-bit domain (0=14/16b, 2=12b DNG) */
    uint32_t tile_row_stride_bytes; /* +0x18: exact byte stride per 2-row strip in file */
    uint32_t fps_num;               /* +0x1c: e.g. 25000, 24000, 30000, 50000, 60000 */
    uint32_t fps_den;               /* +0x20: e.g. 1000, 1001 */
    uint32_t frames_written;        /* +0x24: total frames written in clip */
    uint32_t frames_dropped;        /* +0x28: dropped frame count (0 = healthy [OK]) */
    uint32_t rec_elapsed_ms;        /* +0x2c: recording duration in milliseconds */
    uint16_t wb_kelvin;             /* +0x30: white balance Kelvin (e.g. 5600; 0 = omit) */
    int8_t   wb_ab;                 /* +0x32: WB Amber-Blue shift */
    int8_t   wb_gm;                 /* +0x33: WB Green-Magenta shift */
    uint8_t  res_id;                /* +0x34: CDNG_RES_* (0..5, 6=S35 4K 3:2, 0xFF=auto) */
    uint8_t  slot_flags;            /* +0x35: ME_DBL_RTSLOT_* bitmask */
    uint16_t black_level_override;  /* +0x36: 0 = auto (512 RDC6 / 512>>shift DNG), else explicit */
    uint32_t clip_index;            /* +0x38: numeric clip index (e.g. 4 for C0004.SRAW) */
    char     clip_label[24];        /* +0x3c..+0x53: NUL-terminated label (e.g. "C0004.SRAW") */
    uint16_t year;                  /* +0x54: EXIF RTC year (e.g. 2027; 0 = omit DateTime) */
    uint8_t  month;                 /* +0x56: 1..12 */
    uint8_t  day;                   /* +0x57: 1..31 */
    uint8_t  hour;                  /* +0x58: 0..23 */
    uint8_t  minute;                /* +0x59: 0..59 */
    uint8_t  second;                /* +0x5a: 0..59 */
    uint8_t  wb_mode;               /* +0x5b: EXIF 0xA403 (0=Auto, 1=Manual; use exif_flags bit1) */
    uint32_t iso;                   /* +0x5c: EXIF ISO sensitivity (0 = omit) */
    uint32_t shutter_num;           /* +0x60: EXIF ExposureTime numerator (0 = omit) */
    uint32_t shutter_den;           /* +0x64: EXIF ExposureTime denominator (0 = omit) */
    uint32_t fnum_num;              /* +0x68: EXIF FNumber numerator (0 = omit) */
    uint32_t fnum_den;              /* +0x6c: EXIF FNumber denominator (0 = omit) */
    uint16_t focal_mm_x10;          /* +0x70: EXIF FocalLength * 10 (e.g. 500 = 50.0mm; 0 = omit) */
    uint16_t focal_35mm;            /* +0x72: EXIF FocalLengthIn35mmFilm (0 = omit) */
    int16_t  ev_bias_x10;           /* +0x74: EXIF ExposureBiasValue * 10 (valid if exif_flags bit0) */
    uint8_t  exp_program;           /* +0x76: EXIF ExposureProgram (0 = omit) */
    uint8_t  exif_flags;            /* +0x77: ME_DBL_RTEXIF_* */
    char     lens_name[64];         /* +0x78..+0xb7: NUL-terminated LensModel string */
    uint64_t clip_uid;              /* +0xb8..+0xbf: .SRAW 64-bit unique clip UID (header +364) */
    char     raw_dir_rel[32];       /* +0xc0..+0xdf: canonical drive-relative dir ("SONY_RAW/CDNGxxxx") */
    char     dng_sig[24];           /* +0xe0..+0xf7: .DNG identity sig ("YYYYMMDDHHMMSS_frames") */
    uint32_t reserved[2];           /* +0xf8..+0xff: 0 (reserved for future extensions) */
} me_dbl_raw_thumb_hdr_t;           /* 0x100 = 256 bytes */

/* Compile-time layout assertions (C99-compatible) */
typedef char me_dbl_assert_req_size[sizeof(me_dbl_req_t) == 800u ? 1 : -1];
typedef char me_dbl_assert_resp_size[sizeof(me_dbl_resp_t) == 64u ? 1 : -1];
typedef char me_dbl_assert_ghost_hdr_size[sizeof(me_dbl_ghost_hdr_t) == 64u ? 1 : -1];
typedef char me_dbl_assert_ghost_total[ME_DBL_GHOST_TOTAL_BYTES == 1843264u ? 1 : -1];
typedef char me_dbl_assert_raw_thumb_hdr_size[sizeof(me_dbl_raw_thumb_hdr_t) == 256u ? 1 : -1];

#ifdef __cplusplus
}
#endif

#endif /* ME_DBL_PROTO_H */
