#ifndef LENSWB_PROTO_H
#define LENSWB_PROTO_H

#include <stddef.h>
#include <stdint.h>

/*
 * lenswb_proto.h — Binary file, eMMC config, and AP<->CP OSAL IPC protocol
 * for 3rd-party E-mount lens optical-transmittance WB compensation ("副厂矫正").
 *
 * 100% wire- and file-compatible with:
 *   - Hearts-Ace/sony-a7r5-custom-firmware (tools/lenswb-studio/LensWB-Studio.html)
 *   - Hearts-Ace lenswb/LENSWB.BIN (LWBC v1, 16..696 B)
 *   - A7M4 CP implementation (native/third-party-lens-wb/lenswb_cp.c)
 */

/* =========================================================================
 * 1. LENSWB.BIN (LWBC v1) Binary Table Format (Little-Endian, 16..696 B)
 * ========================================================================= */
#define LWB_FILE_MAGIC       0x4342574Cu /* "LWBC" */
#define LWB_FILE_VERSION     1u
#define LWB_HEADER_SIZE      16u
#define LWB_ENTRY_SIZE       68u
#define LWB_NAME_LEN         64u
#define LWB_MAX_ENTRIES      10u
#define LWB_FILE_MAX_SIZE    (LWB_HEADER_SIZE + (LWB_MAX_ENTRIES * LWB_ENTRY_SIZE)) /* 696 B */

/* Gain range:
 *   - File parser accepts 180..350 (matches LensWB-Studio.html & upstream).
 *   - Sony A7M4 CP AWB BK4 PRM (0x01229218 +0xd10=304 / +0xd12=208) enforces 209..303.
 *   - Unity (1.0x) = 256. */
#define LWB_GAIN_MIN         180u
#define LWB_GAIN_MAX         350u
#define LWB_CP_GAIN_MIN      209u
#define LWB_CP_GAIN_MAX      303u
#define LWB_GAIN_UNITY       256u

typedef struct {
    uint32_t magic;      /* +0x00: LWB_FILE_MAGIC (0x4342574C) */
    uint16_t version;    /* +0x04: LWB_FILE_VERSION (1) */
    uint16_t entry_size; /* +0x06: LWB_ENTRY_SIZE (68) */
    uint16_t count;      /* +0x08: 0..10 */
    uint16_t reserved;   /* +0x0A: strictly 0 */
    uint32_t crc32;      /* +0x0C: IEEE 802.3 CRC-32 over body [16..16+count*68) */
} lwb_file_header_t;

typedef struct {
    char     name[LWB_NAME_LEN]; /* +0x00..+0x3F: ASCII LensModel (EXIF 0xA434), zero-padded */
    uint16_t r_q8;               /* +0x40: R optical transmittance Q8 (180..350; CP 209..303) */
    uint16_t b_q8;               /* +0x42: B optical transmittance Q8 (180..350; CP 209..303) */
} lwb_file_entry_t;

_Static_assert(sizeof(lwb_file_header_t) == LWB_HEADER_SIZE, "lwb_file_header_t must be 16 B");
_Static_assert(sizeof(lwb_file_entry_t) == LWB_ENTRY_SIZE, "lwb_file_entry_t must be 68 B");

/* =========================================================================
 * 2. LENSWB_CFG.BIN (16 B) Persistent Toggle State on A7M4 /setting/
 * ========================================================================= */
#define LWB_CFG_VERSION      1u
#define LWB_CFG_SIZE         16u

typedef struct {
    uint32_t magic;      /* +0x00: LWB_FILE_MAGIC (0x4342574C) */
    uint32_t version;    /* +0x04: LWB_CFG_VERSION (1) */
    uint32_t enabled;    /* +0x08: 0 (Off) or 1 (On) */
    uint32_t crc32;      /* +0x0C: IEEE 802.3 CRC-32 over bytes [0..12) */
} lwb_cfg_file_t;

_Static_assert(sizeof(lwb_cfg_file_t) == LWB_CFG_SIZE, "lwb_cfg_file_t must be 16 B");

#define LWB_SETTING_DIR      "/setting"
#define LWB_TABLE_PATH       "/setting/LENSWB.BIN"
#define LWB_TABLE_TMP_PATH   "/setting/LENSWB.NEW"
#define LWB_CFG_PATH         "/setting/LENSWB_CFG.BIN"
#define LWB_CFG_TMP_PATH     "/setting/LENSWB_CFG.NEW"

/* =========================================================================
 * 3. AP <-> CP OSAL IPC Wire Protocol (0xE7 "LWBC", FNV-1a-32 @ [12..15])
 * ========================================================================= */
#define LWB_IPC_CP_QUEUE          0x90030001u
#define LWB_IPC_AP_QUEUE          0x80020002u
#define LWB_IPC_TAG               0xE7u
#define LWB_IPC_VER               1u
#define LWB_IPC_MAGIC             LWB_FILE_MAGIC /* "LWBC" @ [4..7] */

#define LWB_OP_LENS_NOTIFY        1u /* CP -> AP, 80 B */
#define LWB_OP_SET_WB             2u /* AP -> CP, 24 B */
#define LWB_OP_QUERY_LENS         3u /* AP -> CP, 16 B */

#define LWB_PKT_LENS_NOTIFY_SIZE  80u
#define LWB_PKT_SET_WB_SIZE       24u
#define LWB_PKT_QUERY_LENS_SIZE   16u

#define LWB_FNV1A_OFFSET          0x811C9DC5u
#define LWB_FNV1A_PRIME           0x01000193u

/* =========================================================================
 * 4. A7M4 MenuDB & UXC String IDs (MID 169 / pub_id 0x0a8)
 * ========================================================================= */
#define LWB_MENU_MID              0x00a9u /* Internal MenuDB MID 169 */
#define LWB_MENU_PUB_ID           0x00a8u /* Public MenuDB ID 168 */
#define LWB_MENU_PARENT_PUB_ID    0x00b6u /* Parent: 镜头补偿 (MID 183 / pub 0x0b6) */
#define LWB_INHIBIT_CAUTION_ID    0x0395u

#define LWB_SID_TITLE             0x0204e911u /* 副厂矫正 */
#define LWB_SID_OPT_ON_HELP       0x0204e912u /* 启用已匹配副厂镜头的白平衡矫正 */
#define LWB_SID_OPT_OFF_HELP      0x0204e913u /* 关闭副厂镜头白平衡矫正（使用原厂白平衡） */
#define LWB_SID_HELP_NO_FILE      0x0204e914u /* 未导入校准文件（SD根目录LENSWB.BIN） */
#define LWB_SID_HELP_NO_INFO      0x0204e915u /* 当前镜头无型号信息，已禁用 */
#define LWB_SID_HELP_NO_MATCH     0x0204e916u /* 当前镜头无匹配校准数据，已禁用 */
#define LWB_SID_HELP_MATCHED      0x0204e917u /* 已匹配当前镜头校准数据；开/关实时生效 */
#define LWB_SID_EMPTY             0x0200a003u

/* =========================================================================
 * 5. Pure Freestanding Inline Codec Helpers (CRC-32, FNV-1a-32, Name Norm)
 * ========================================================================= */
static inline uint16_t lwb_rd16_le(const uint8_t *p) {
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8u));
}

static inline uint32_t lwb_rd32_le(const uint8_t *p) {
    return (uint32_t)p[0]
         | ((uint32_t)p[1] << 8u)
         | ((uint32_t)p[2] << 16u)
         | ((uint32_t)p[3] << 24u);
}

static inline void lwb_wr16_le(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8u) & 0xFFu);
}

static inline void lwb_wr32_le(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8u) & 0xFFu);
    p[2] = (uint8_t)((v >> 16u) & 0xFFu);
    p[3] = (uint8_t)((v >> 24u) & 0xFFu);
}

static inline uint32_t lwb_crc32(const uint8_t *data, size_t len) {
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = 0u; i < len; i++) {
        crc ^= (uint32_t)data[i];
        for (unsigned b = 0u; b < 8u; b++) {
            crc = (crc >> 1u) ^ (0xEDB88320u & (0u - (crc & 1u)));
        }
    }
    return ~crc;
}

/* FNV-1a-32 over wire packet with checksum field [12..15] treated as zero. */
static inline uint32_t lwb_pkt_fnv1a32(const uint8_t *pkt, size_t len) {
    uint32_t h = LWB_FNV1A_OFFSET;
    for (size_t i = 0u; i < len; i++) {
        uint8_t b = (i >= 12u && i < 16u) ? 0u : pkt[i];
        h ^= (uint32_t)b;
        h *= LWB_FNV1A_PRIME;
    }
    return h;
}

static inline uint16_t lwb_clamp_cp_gain(uint16_t q8) {
    if (q8 < LWB_CP_GAIN_MIN) return (uint16_t)LWB_CP_GAIN_MIN;
    if (q8 > LWB_CP_GAIN_MAX) return (uint16_t)LWB_CP_GAIN_MAX;
    return q8;
}

/*
 * Normalize EXIF LensModel / LENSWB.BIN entry name:
 *   - Read until first NUL or 64 bytes.
 *   - Reject any byte < 0x20 or >= 0x7F.
 *   - Trim trailing ASCII space (0x20).
 *   - Reject empty string after trimming.
 *   - Zero-pad out[len..63].
 * Returns normalized byte length (1..64) on success, or 0 on invalid/empty.
 */
static inline size_t lwb_normalize_name(const char *src, char out[LWB_NAME_LEN]) {
    size_t len = 0u;
    for (size_t i = 0u; i < LWB_NAME_LEN; i++) {
        out[i] = '\0';
    }
    if (!src) return 0u;
    while (len < LWB_NAME_LEN && src[len] != '\0') {
        unsigned char c = (unsigned char)src[len];
        if (c < 0x20u || c >= 0x7Fu) {
            for (size_t i = 0u; i < len; i++) out[i] = '\0';
            return 0u;
        }
        out[len] = (char)c;
        len++;
    }
    while (len > 0u && out[len - 1u] == ' ') {
        out[--len] = '\0';
    }
    return len;
}

static inline void lwb_encode_empty_table(uint8_t out[LWB_HEADER_SIZE]) {
    lwb_wr32_le(out + 0u, LWB_FILE_MAGIC);
    lwb_wr16_le(out + 4u, (uint16_t)LWB_FILE_VERSION);
    lwb_wr16_le(out + 6u, (uint16_t)LWB_ENTRY_SIZE);
    lwb_wr16_le(out + 8u, 0u);
    lwb_wr16_le(out + 10u, 0u);
    lwb_wr32_le(out + 12u, 0u);
}

static inline void lwb_encode_cfg(uint8_t out[LWB_CFG_SIZE], uint32_t enabled) {
    uint32_t val = enabled ? 1u : 0u;
    lwb_wr32_le(out + 0u, LWB_FILE_MAGIC);
    lwb_wr32_le(out + 4u, LWB_CFG_VERSION);
    lwb_wr32_le(out + 8u, val);
    lwb_wr32_le(out + 12u, lwb_crc32(out, 12u));
}

static inline int lwb_decode_cfg(const uint8_t in[LWB_CFG_SIZE], uint32_t *out_enabled) {
    uint32_t magic = lwb_rd32_le(in + 0u);
    uint32_t ver   = lwb_rd32_le(in + 4u);
    uint32_t en    = lwb_rd32_le(in + 8u);
    uint32_t crc   = lwb_rd32_le(in + 12u);
    if (magic != LWB_FILE_MAGIC || ver != LWB_CFG_VERSION || en > 1u)
        return 0;
    if (lwb_crc32(in, 12u) != crc)
        return 0;
    if (out_enabled)
        *out_enabled = en;
    return 1;
}

#endif /* LENSWB_PROTO_H */
