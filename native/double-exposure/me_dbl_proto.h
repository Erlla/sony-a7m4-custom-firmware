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
#define ME_DBL_PATH_MAX         256u
#define ME_DBL_DEFAULT_QUALITY  95u

enum me_dbl_op {
    ME_DBL_OP_PING         = 1,
    ME_DBL_OP_RENDER_GHOST = 2,
    ME_DBL_OP_BLEND_2SHOT  = 3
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

/* Compile-time layout assertions (C99-compatible) */
typedef char me_dbl_assert_req_size[sizeof(me_dbl_req_t) == 800u ? 1 : -1];
typedef char me_dbl_assert_resp_size[sizeof(me_dbl_resp_t) == 64u ? 1 : -1];
typedef char me_dbl_assert_ghost_hdr_size[sizeof(me_dbl_ghost_hdr_t) == 64u ? 1 : -1];
typedef char me_dbl_assert_ghost_total[ME_DBL_GHOST_TOTAL_BYTES == 1843264u ? 1 : -1];

#ifdef __cplusplus
}
#endif

#endif /* ME_DBL_PROTO_H */
