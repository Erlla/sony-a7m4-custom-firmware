#ifndef BLBT_PROTO_H
#define BLBT_PROTO_H

#include <stddef.h>
#include <stdint.h>

/*
 * blbt_proto.h — Binary persistence and AP->CP OSAL IPC protocol for
 * Mechanical / EFCS Bulb Timer ("BULB定时器设置", 2..900 s) on Sony ILCE-7M4 (6.02).
 *
 * Matches CP implementation in:
 *   native/bulb-timer/bulb_timer_cp.c
 */

/* =========================================================================
 * 1. Wire Constants (AP -> CP OSAL Queue 0x90030001, 16 B, FNV-1a-32 [0..11])
 * ========================================================================= */
#define BLBT_MAGIC             0x54424C42u /* "BLBT" little-endian */

#define BLBT_IPC_CP_QUEUE      0x90030001u
#define BLBT_IPC_AP_QUEUE      0x80020002u
#define BLBT_IPC_TAG           0xE6u
#define BLBT_IPC_VER           1u
#define BLBT_IPC_LEN           16u

#define BLBT_OP_SET            1u
#define BLBT_OP_CANCEL         2u

#define BLBT_SEC_MIN           2u
#define BLBT_SEC_MAX           900u
#define BLBT_SEC_DEFAULT       10u

#define BLBT_FNV1A_OFFSET      2166136261u /* 0x811C9DC5 */
#define BLBT_FNV1A_PRIME       16777619u   /* 0x01000193 */

/* =========================================================================
 * 2. Persistent Config File (/setting/BULB_TIMER.BIN, 16 B Atomic)
 * ========================================================================= */
#define BLBT_CFG_VER           1u
#define BLBT_CFG_SIZE          16u
#define BLBT_SETTING_DIR       "/setting"
#define BLBT_CFG_PATH          "/setting/BULB_TIMER.BIN"
#define BLBT_CFG_TMP_PATH      "/setting/BULB_TIMER.NEW"

typedef struct {
    uint32_t magic;    /* +0x00: BLBT_MAGIC ("BLBT") */
    uint16_t ver;      /* +0x04: BLBT_CFG_VER (1) */
    uint16_t en;       /* +0x06: 0 = OFF, 1 = ON */
    uint32_t sec;      /* +0x08: 2..900 seconds */
    uint32_t fnv1a32;  /* +0x0C: FNV-1a-32 over bytes [0..11] */
} blbt_cfg_file_t;

_Static_assert(sizeof(blbt_cfg_file_t) == BLBT_CFG_SIZE, "blbt_cfg_file_t must be 16 B");

/* =========================================================================
 * 3. Sony Stock Stub Request ABI (sequence_set_bulb_timer @ 0x035e7aa0)
 * ========================================================================= */
typedef struct {
    uint32_t seq_id;
    uint32_t bulb_timer_off; /* PRM 0x065e raw polarity: 0 = ON, 1 = OFF */
    uint32_t exp_sec;        /* PRM 0x23d7 raw seconds: 2..900 */
} blbt_seq_req_t;

_Static_assert(sizeof(blbt_seq_req_t) == 12u, "blbt_seq_req_t must be 12 B");

/* =========================================================================
 * 4. A7M4 MenuDB IDs (Relocated from Group 0x10[3] -> Group 0x05[11])
 *    & Stock 34-Lang / Shared Inhibit Caution Constants (0x0395)
 * ========================================================================= */
#define BLBT_PRM_ID_ONOFF            0x065eu /* PRM 0x065e (0=ON, 1=OFF; notify 0x0256d4ec) */

#define BLBT_MENU_MID_SUB            0x01bcu /* SUB  0x05949288 (BULB定时器设置) */
#define BLBT_MENU_MID_ONOFF          0x01bdu /* LEAF 0x059069f0 (BULB定时器, PRM 0x065e) */
#define BLBT_MENU_MID_TIME           0x01beu /* LEAF 0x0590e148 (曝光时间, PRM 0x23d7, scr 0x96) */

#define BLBT_MENU_PUB_ID_SUB         0x01b0u /* Blocked in RemotePresenter 0x024506b8 */
#define BLBT_MENU_PUB_ID_ONOFF       0x01b1u /* Direct-disabled & LEAF+0xa8 guarded */
#define BLBT_MENU_PUB_ID_TIME        0x01b2u /* Exposure time display/edit */

#define BLBT_INHIBIT_CAUTION_ID      0x0395u /* Shared Stage 1C inhibit caution slot */
#define BLBT_SID_EMPTY               0x0200a003u
#define BLBT_SID_CAUTION_DBL_EXP     0x0200a04cu /* Stock 34-lang "此照相模式下无法使用。" / "Unavailable in this shooting mode." */
#define BLBT_SID_CAUTION_CONT_BURST  0x0204e910u /* Shared 34-lang "当前拍摄模式下不可用" / "Unavailable in this Drive Mode" */
#define BLBT_SID_CAUTION_DISABLED    0x0200a05du /* Stock 34-lang "此功能当前被禁止。" / "This function is currently disabled." */

/* =========================================================================
 * 5. Pure Freestanding Codec Helpers (Zero libc, Zero Relocs)
 * ========================================================================= */
static inline uint16_t blbt_rd16_le(const uint8_t *p) {
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8u));
}

static inline uint32_t blbt_rd32_le(const uint8_t *p) {
    return (uint32_t)p[0]
         | ((uint32_t)p[1] << 8u)
         | ((uint32_t)p[2] << 16u)
         | ((uint32_t)p[3] << 24u);
}

static inline void blbt_wr16_le(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8u) & 0xFFu);
}

static inline void blbt_wr32_le(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8u) & 0xFFu);
    p[2] = (uint8_t)((v >> 16u) & 0xFFu);
    p[3] = (uint8_t)((v >> 24u) & 0xFFu);
}

/* Exact FNV-1a-32 over 12-byte prefix [0..11] (matches bulb_timer_cp.c:blbt_fnv1a32_12). */
static inline uint32_t blbt_fnv1a32_12(const uint8_t *p) {
    uint32_t h = BLBT_FNV1A_OFFSET;
    for (uint32_t i = 0u; i < 12u; i++) {
        h ^= (uint32_t)p[i];
        h *= BLBT_FNV1A_PRIME;
    }
    return h;
}

static inline uint32_t blbt_clamp_sec(uint32_t sec) {
    if (sec < BLBT_SEC_MIN) return BLBT_SEC_MIN;
    if (sec > BLBT_SEC_MAX) return BLBT_SEC_MAX;
    return sec;
}

static inline void blbt_encode_cfg(uint8_t out[BLBT_CFG_SIZE], uint32_t en, uint32_t sec) {
    uint32_t c_en  = en ? 1u : 0u;
    uint32_t c_sec = blbt_clamp_sec(sec);
    blbt_wr32_le(out + 0u, BLBT_MAGIC);
    blbt_wr16_le(out + 4u, (uint16_t)BLBT_CFG_VER);
    blbt_wr16_le(out + 6u, (uint16_t)c_en);
    blbt_wr32_le(out + 8u, c_sec);
    blbt_wr32_le(out + 12u, blbt_fnv1a32_12(out));
}

static inline int blbt_decode_cfg(const uint8_t in[BLBT_CFG_SIZE],
                                  uint32_t *out_en, uint32_t *out_sec) {
    uint32_t magic = blbt_rd32_le(in + 0u);
    uint16_t ver   = blbt_rd16_le(in + 4u);
    uint16_t en    = blbt_rd16_le(in + 6u);
    uint32_t sec   = blbt_rd32_le(in + 8u);
    uint32_t fnv   = blbt_rd32_le(in + 12u);
    if (magic != BLBT_MAGIC || ver != BLBT_CFG_VER || en > 1u) {
        return 0;
    }
    if (blbt_fnv1a32_12(in) != fnv) {
        return 0;
    }
    if (out_en)  *out_en  = (uint32_t)en;
    if (out_sec) *out_sec = blbt_clamp_sec(sec);
    return 1;
}

static inline void blbt_encode_ipc(uint8_t pkt[BLBT_IPC_LEN],
                                   uint8_t op, uint8_t en, uint16_t sec) {
    pkt[0] = (uint8_t)BLBT_IPC_TAG;
    pkt[1] = (uint8_t)BLBT_IPC_VER;
    pkt[2] = op;
    pkt[3] = en ? 1u : 0u;
    blbt_wr32_le(pkt + 4u, BLBT_MAGIC);
    blbt_wr16_le(pkt + 8u, sec);
    blbt_wr16_le(pkt + 10u, 0u);
    blbt_wr32_le(pkt + 12u, blbt_fnv1a32_12(pkt));
}

#endif /* BLBT_PROTO_H */
