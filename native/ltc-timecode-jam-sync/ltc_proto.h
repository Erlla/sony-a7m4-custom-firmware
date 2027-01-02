/*
 * ltc_proto.h — Wire/ABI definitions, UXC SIDs, state/error enums, and
 * pure fixed-point SMPTE 12M timecode helpers for v6.82 Part C:
 * 3.5mm Mic-In One-Shot LTC Timecode Jam-Sync (Sony ILCE-7M4 6.02, AP-only).
 *
 * Shared between:
 *   - Freestanding AArch64 AP module (ltc_sync_ap.c in Stage 1C PH[28]/PH[29])
 *   - Host / Unicorn offline verification suites (tests/verify_ltc_*.py)
 *
 * Strictly fixed-width little-endian integers, zero pointers, zero FP/SIMD.
 */
#ifndef LTC_PROTO_H
#define LTC_PROTO_H

#include <stddef.h>
#include <stdint.h>

/* =========================================================================
 * 1. MenuDB Slot (Group 0x0a TC/UB[6], MID 170 / pub 0x0a9) & UXC SIDs
 * ========================================================================= */
#define LTC_MENU_GROUP_ID         0x0Au
#define LTC_MENU_MID              0x00AAu      /* MID 170 (dormant leaf 0x05979f50) */
#define LTC_MENU_PUB_ID           0x00A9u      /* public menu_item_id (hidden from RemotePresenter) */
#define LTC_MENU_PARENT_PUB_ID    0x0CA4u      /* TC/UB group parent */
#define LTC_MENU_PUB_TC_FORMAT    0x0167u      /* Group 0x0a[2] MID 0x16a, leaf 0x05904fd0 (PRM 0x620) */
#define LTC_MENU_PUB_TC_RUN       0x0168u      /* Group 0x0a[3] MID 0x16b, leaf 0x05901638 (PRM 0x621) */
#define LTC_MENU_PUB_TC_MAKE      0x0169u      /* Group 0x0a[4] MID 0x16c, leaf 0x059023e8 (PRM 0x622) */
#define LTC_MENU_LEAF_VA          0x05979F50u
#define LTC_INHIBIT_CAUTION_ID    0x0395u
#define LTC_EV_UI_TICK            0x020F0000u
#define LTC_SCR_1003_ID           0x02D6u

/* 12 Shared UXC String IDs (slots 0x0204e918..0x0204e923 across 34 languages) */
#define LTC_SID_TITLE             0x0204E918u  /* 3.5mm LTC同步 / 3.5mm LTC Sync */
#define LTC_SID_HELP_READY        0x0204E919u  /* 从3.5mm麦口读取LTC时间码并一键同步（仅视频/S&Q待机）。 */
#define LTC_SID_VAL_READY         0x0204E91Au  /* 按OK同步 / Press OK */
#define LTC_SID_VAL_SYNCING       0x0204E91Bu  /* 检测中... / Syncing... */
#define LTC_SID_VAL_NO_LTC        0x0204E91Cu  /* 未检测到LTC / No LTC */
#define LTC_SID_CAUT_OK           0x0204E91Du  /* LTC时间码同步成功 / LTC timecode synced. */
#define LTC_SID_CAUT_NO_LTC       0x0204E91Eu  /* 未检测到LTC信号（请插3.5mm麦口） */
#define LTC_SID_CAUT_LEVEL        0x0204E91Fu  /* 音频电平过低或削波，请检查麦口电平 */
#define LTC_SID_CAUT_MODE         0x0204E920u  /* 仅视频/S&Q待机模式可用 */
#define LTC_SID_CAUT_REC          0x0204E921u  /* 录制中或RAW录制时不可同步LTC */
#define LTC_SID_CAUT_USBSTR       0x0204E922u  /* USB流式传输开启时不可同步LTC */
#define LTC_SID_HELP_FREERUN      0x0204E923u  /* 已同步外部LTC；建议将Time Code Run设为Free Run */

/* Existing shared Stage 1C / stock UXC SIDs */
#define LTC_SID_FMT_VAR1          0x0204E8BBu  /* "${v1}" live right-side value template */
#define LTC_SID_EMPTY             0x0200A003u

/* =========================================================================
 * 2. OSAL Queue IDs, ADT flow[5], DMM, and CP BB UIPC 0x200d Constants
 * ========================================================================= */
#define LTC_OSAL_DYN_ALLOC_CMD    0x2Au
#define LTC_OSAL_DYN_MSGQ_POOL    0x2D9u

/* ZQ av-cam.bin ADT (Audio Data Transfer, flow[5] FMTCNV splitter) */
#define LTC_ADT_QID               0x827F0741u
#define LTC_DF_MAGIC              0xA0A0A0A0u
#define LTC_DF_HDR_BYTES          0x18u
#define LTC_ADT_CAT               0x200Cu
#define LTC_ADT_CMD_SET_FMT       0x1000u      /* 20 B payload: SET_OUTPUT_FORMAT_PARAM */
#define LTC_ADT_CMD_STREAM_MODE   0x1001u      /* 16 B payload: UVC_STREAMING_MODE (1=START, 0=STOP) */
#define LTC_ADT_REP_SET_FMT       0x2000u
#define LTC_ADT_REP_STREAM_MODE   0x2001u
#define LTC_ADT_NTF_OUT_FMT       0x3000u      /* 88 B (0x58) payload: OUT_FORMAT_NOTIFY */
#define LTC_ADT_NTF_MIN_BYTES     0x58u
#define LTC_ADT_DISCONT_BIT       0x80000000u  /* pay+0x40 bit 31: packet drop / discontinuity */
#define LTC_ADT_CRE24_MASK        0x00FFFFFFu  /* pay+0x40 bits[23:0]: 24-bit 960 kHz audio cre_time */

/* AP DMM (Data Memory Manager) */
#define LTC_DMM_QID               0x0061003Cu
#define LTC_DMM_CMD_FREE_UNIT     0x0023u
#define LTC_DMM_FREE_MSG_BYTES    40u
#define LTC_DMM_PHYS_MIN          0x400000000ULL
#define LTC_DMM_PHYS_END          0x500000000ULL
#define LTC_PA_MAX_BUF            (16u * 1024u * 1024u)

/* CP InfraBB UIPC 0x200d (Timecode & Audio Front-End Control) */
#define LTC_BB_QID                0x92840747u
#define LTC_UIPC_CAT              0x200Du
#define LTC_UIPC_FLAGS            0x8001u

/* Audio front-end IPC commands (0x200d) */
#define LTC_UIPC_CMD_OUTPIN_MUTE  0x0322u      /* 10 B sync:  byte+8: 0=UNMUTE, 1=MUTE */
#define LTC_UIPC_CMD_SET_INPUT    0x0334u      /* 14 B sync:  bytes+8..+13: type, ch, dly, bit, flg, 0 */
#define LTC_UIPC_CMD_REC_LEVEL    0x0339u      /* 10 B async: byte+8=ch(0), byte+9=level(0..31) */
#define LTC_UIPC_CMD_WIND_NR      0x033Fu      /* 10 B sync:  byte+8: 0=OFF, 1=AUTO, 2=ON */

#define LTC_INPUT_TYPE_INT_MIC    0x01u        /* CP AudioIp Internal Mic */
#define LTC_INPUT_TYPE_EXT_MIC35  0x05u        /* CP AudioIp 3.5mm External Mic */

/* Timecode IPC commands (0x200d) */
#define LTC_UIPC_CMD_TC_MODE      0x0400u      /* 10 B sync:  byte+8: 0=Preset, 1=Regenerate */
#define LTC_UIPC_CMD_DF_MODE      0x0401u      /* 10 B sync:  byte+8: 0=DF, 1=NDF */
#define LTC_UIPC_CMD_TC_RUN       0x0402u      /* 10 B sync:  byte+8: 0=Rec Run, 1=Free Run */
#define LTC_UIPC_CMD_SET_TC       0x0404u      /* 12 B sync:  bytes+8..+11: HH, MM, SS, FF */

/* PRM IDs (for native_prop_ui_notify 0x0256d4ec under 0x02ee71e8/0x02ee6ec4) */
#define LTC_PRM_ID_DF_MODE        0x0620u      /* 0=DF, 1=NDF, 2="-" */
#define LTC_PRM_ID_TC_RUN         0x0621u      /* 0=Rec Run, 1=Free Run */
#define LTC_PRM_ID_TC_MODE        0x0622u      /* 0=Preset, 1=Regenerate */
#define LTC_PRM_ID_SCR1003_REFRESH 0x1B83u     /* scr7001_1003 in-place force-repaint counter */

/* v6.85 Read-Only CP 0xE9 "LTCT" Live Timecode Query (AP <-> CP QID 0x90030001) */
#define LTC_CP_IPC_QUEUE          0x90030001u
#define LTC_CP_IPC_TAG            0xE9u
#define LTC_CP_IPC_VER            1u
#define LTC_CP_IPC_MAGIC          0x5443544Cu  /* "LTCT" LE */
#define LTC_CP_OP_GET_TC_REQ      1u           /* 16 B AP -> CP */
#define LTC_CP_OP_GET_TC_REP      2u           /* 32 B CP -> AP */
#define LTC_CP_GET_TC_REQ_BYTES   16u
#define LTC_CP_GET_TC_REP_BYTES   32u
#define LTC_CP_GET_TC_TMO_MS      250u
#define LTC_CP_GET_TC_POLL_MS     25u

/* v6.84/v6.85/v6.26 Item 3: Automatic Free-Run TC Catch-Up on S&Q Exit */
#define LTC_SQ_TC_ENTER_GRACE_US        1500000ULL  /* 1.5 s entry grace (covers ~130 ms stock + ~520 ms RAW-ON HAITA clamp + 100 ms tick) */
#define LTC_SQ_TC_PAUSE_MAX_AGE_US      2000000ULL  /* Max 2.0 s age for latched T_pause_mono_us (matches 1.5 s entry grace) */
#define LTC_SQ_TC_SETTLE_US              400000ULL  /* 400 ms settle after stock S&Q -> Normal Movie (CP 03/12 +133-196 ms) */
#define LTC_SQ_TC_POST_CARRIER_SETTLE_US 650000ULL  /* 650 ms settle after RAW/OG/MR/k32 carrier 1->0 (CP 03/01+03/12+03/18 take 364-474 ms) */
#define LTC_SQ_TC_CANCEL_GRACE_US     400000ULL   /* Cancel if tc_run!=1 or tc_make!=0 persists 400 ms */
#define LTC_SQ_TC_CARRIER_MAX_WAIT_US 4000000ULL  /* Max 4.0 s hold in SETTLING while RAW/OG/MR carrier restores */
#define LTC_SQ_TC_RATE_GRACE_US       2500000ULL  /* Max 2.5 s grace for transient fps/df mismatch on S&Q -> Movie */
#define LTC_SQ_TC_MAX_SUSPEND_US   (30ULL * 86400ULL * 1000000ULL) /* 30-day udate sanity clamp */
#define LTC_SQ_TC_UDATE_RETRY_MAX  10u         /* Max lazy wake udate retries in ltc_tick_poll */

/* Bounded IPC & capture timing constants */
#define LTC_TMO_ADT_CMD_MS        300u
#define LTC_TMO_ADT_STOP_MS       200u
#define LTC_TMO_ADT_POLL_MS       50u
#define LTC_TMO_DMM_FREE_MS       500u
#define LTC_TMO_BB_SYNC_MS        500u
#define LTC_CAPTURE_BUDGET_MS     2500u
#define LTC_UNMUTE_SETTLE_MS      50u
#define LTC_INPUT_SETTLE_MS       90u          /* 3.5mm analog bias settle time after 0x0334(0x05) */
#define LTC_DRAIN_MAX_MSGS        64u
#define LTC_PENDING_CAUT_TTL_US   500000ULL    /* Expire stale completion caution if Menu exited */
#define LTC_MENU_STALE_US         500000ULL    /* scr7001_1003 heartbeat staleness threshold */

/* Audio & latency compensation defaults (48 kHz PCM, 960 kHz VFC clock) */
#define LTC_SAMPLE_RATE_HZ        48000u
#define LTC_VFC_RATE_HZ           960000u
#define LTC_DEFAULT_PIPE_DELAY_US 80000u       /* Calibrated 80 ms ADC + CP + ADT DMA pipeline delay (C1773.MP4 + CP VFC) */
#define LTC_DEFAULT_UIPC_DELAY_US 2000u        /* UIPC 0x404 AP -> CP latch transit delay */
#define LTC_SYNC_WORD_LSB_FIRST   0xBFFCu      /* Bits 64..79 = 0,0,1*12,0,1 */

/* =========================================================================
 * 3. Wire/ABI Structs (Exact Byte Layouts Verified vs appFw.so & cdng_audio.c)
 * ========================================================================= */
typedef struct __attribute__((packed)) {
    uint32_t src_qid;       /* +0x00 */
    uint32_t magic;         /* +0x04: LTC_DF_MAGIC (0xA0A0A0A0) */
    uint16_t count;         /* +0x08: 1 */
    uint16_t total_len16;   /* +0x0a: 24 + payload_len */
    uint32_t first_off;     /* +0x0c: 24 (0x18) */
    uint32_t total_len32;   /* +0x10: 24 + payload_len */
    uint32_t reserved;      /* +0x14: 0 */
} ltc_df_hdr_t;

typedef struct __attribute__((packed)) {
    uint16_t cat;           /* +0x00: 0x200C */
    uint16_t cmd;           /* +0x02: 0x1000 */
    uint16_t len;           /* +0x04: 20 */
    uint16_t flags;         /* +0x06: 1 */
    uint32_t dst_osal_id;   /* +0x08: g_ltc.adt_qid */
    uint32_t format;        /* +0x0c: 0 = 48 kHz 16-bit LE 2ch */
    uint8_t  bits;          /* +0x10: 0x10 (16-bit) */
    uint8_t  pad[3];        /* +0x11..+0x13 */
} ltc_adt_set_fmt_t;

typedef struct __attribute__((packed)) {
    uint16_t cat;           /* +0x00: 0x200C */
    uint16_t cmd;           /* +0x02: 0x1001 */
    uint16_t len;           /* +0x04: 16 */
    uint16_t flags;         /* +0x06: 1 */
    uint8_t  mode;          /* +0x08: 1 = START, 0 = STOP */
    uint8_t  pad[7];        /* +0x09..+0x0f */
} ltc_adt_stream_mode_t;

typedef struct __attribute__((packed)) {
    uint16_t cat;           /* +0x00: 0x200C */
    uint16_t cmd;           /* +0x02: 0x3000 */
    uint16_t len;           /* +0x04: 0x0058 (88) */
    uint16_t flags;         /* +0x06 */
    uint32_t reserved_08;   /* +0x08 */
    uint32_t unit_handle;   /* +0x0c: DMM unit handle -> DmmFreeUnit(0x0023) */
    uint64_t buff_adr;      /* +0x10: PA base of ring buffer */
    uint32_t buff_size;     /* +0x18: PA ring buffer size in bytes */
    uint32_t reserved_1c;   /* +0x1c */
    uint64_t data_adr;      /* +0x20: segment 0 PA */
    uint32_t data_size;     /* +0x28: segment 0 bytes */
    uint32_t reserved_2c;   /* +0x2c */
    uint64_t data_adr1;     /* +0x30: wrap segment 1 PA */
    uint32_t data_size1;    /* +0x38: wrap segment 1 bytes */
    uint32_t reserved_3c;   /* +0x3c */
    uint32_t cre_time_flags; /* +0x40: bit31=discontinuity (0x80000000), bits[23:0]=24-bit 960 kHz cre_time */
    uint32_t gap_ticks;      /* +0x44: 960 kHz VFC gap ticks on discontinuity */
    uint32_t sysv_time;      /* +0x48: video V-sync SYSV latch (NOT audio cre_time!) */
    uint32_t cp_info_64;     /* +0x4c: CP audio_info+0x64 word (NOT upper bits of cre_time!) */
    uint64_t reserved_50;    /* +0x50 */
} ltc_adt_ntf_out_fmt_t;

typedef struct __attribute__((packed)) {
    uint16_t cmd;           /* +0x00: 0x0023 (DmmFreeUnit) */
    uint16_t reserved_02;   /* +0x02 */
    uint32_t reserved_04;   /* +0x04 */
    uint32_t unit_handle;   /* +0x08 */
    uint8_t  pad[28];       /* +0x0c..+0x27 */
} ltc_dmm_free_unit_t;

typedef struct __attribute__((packed)) {
    uint16_t cat;           /* +0x00: 0x200D */
    uint16_t cmd;           /* +0x02: 0x0322 / 0x0339 / 0x033F / 0x0400..0x0404 */
    uint16_t len;           /* +0x04: 10 or 12 */
    uint16_t flags;         /* +0x06: 0x8001 */
} ltc_uipc_hdr_t;

typedef struct __attribute__((packed)) {
    ltc_uipc_hdr_t hdr;     /* +0x00..+0x07 */
    uint8_t        val;     /* +0x08: 0/1/2 payload byte */
    uint8_t        pad;     /* +0x09: 0 */
} ltc_uipc_u8_req_t;

typedef struct __attribute__((packed)) {
    ltc_uipc_hdr_t hdr;     /* +0x00..+0x07 (cmd=0x0334, len=14) */
    uint8_t        type;    /* +0x08: 0x01=IntMic, 0x05=3.5mm ExtMic */
    uint8_t        ch;      /* +0x09: 2 */
    uint8_t        dly;     /* +0x0a: delayChange (0) */
    uint8_t        bit;     /* +0x0b: bitDepth (0) */
    uint8_t        flg;     /* +0x0c: flag (0) */
    uint8_t        pad;     /* +0x0d: 0 */
} ltc_uipc_set_input_req_t;

typedef struct __attribute__((packed)) {
    ltc_uipc_hdr_t hdr;     /* +0x00..+0x07 (cmd=0x0339, len=10) */
    uint8_t        ch;      /* +0x08: 0 */
    uint8_t        level;   /* +0x09: 0..31 */
} ltc_uipc_rec_level_req_t;

typedef struct __attribute__((packed)) {
    ltc_uipc_hdr_t hdr;     /* +0x00..+0x07 (cmd=0x0404, len=12) */
    uint8_t        hh;      /* +0x08: 0..23 */
    uint8_t        mm;      /* +0x09: 0..59 */
    uint8_t        ss;      /* +0x0a: 0..59 */
    uint8_t        ff;      /* +0x0b: 0..23 / 0..24 / 0..29 */
} ltc_uipc_set_tc_req_t;

typedef struct __attribute__((packed)) {
    ltc_uipc_hdr_t hdr;     /* +0x00..+0x07 */
    uint32_t       err;     /* +0x08..+0x0b: 0 = OK */
} ltc_uipc_reply_t;

/* Verified appFw.so udate_get_date_time (0x03797334 -> 0x03796ea4..0x03796ee4) */
typedef struct {
    uint16_t year;          /* +0x00 */
    uint8_t  month;         /* +0x02: 1..12 */
    uint8_t  day;           /* +0x03: 1..31 */
    uint8_t  hour;          /* +0x04: 0..23 */
    uint8_t  minute;        /* +0x05: 0..59 */
    uint8_t  second;        /* +0x06: 0..59 */
    uint8_t  pad0;          /* +0x07 */
    uint16_t msec;          /* +0x08: 0..999 */
    uint16_t pad1;          /* +0x0a */
    uint32_t type;          /* +0x0c */
} ltc_ds_date_time_t;

/* v6.85 CP 0xE9 "LTCT" GET_TC wire request (16 B) & reply (32 B) */
typedef struct __attribute__((packed)) {
    uint8_t  tag;           /* +0x00: 0xE9 */
    uint8_t  ver;           /* +0x01: 1 */
    uint8_t  op;            /* +0x02: 1 (LTC_CP_OP_GET_TC_REQ) */
    uint8_t  rsv;           /* +0x03: 0 */
    uint32_t magic;         /* +0x04..+0x07: 0x5443544C ("LTCT" LE) */
    uint32_t seq;           /* +0x08..+0x0b: request sequence number */
    uint32_t fnv1a32;       /* +0x0c..+0x0f: FNV-1a-32 over [0..16) with [12..15]=0 */
} ltc_cp_get_tc_req_t;

typedef struct __attribute__((packed)) {
    uint8_t  tag;           /* +0x00: 0xE9 */
    uint8_t  ver;           /* +0x01: 1 */
    uint8_t  op;            /* +0x02: 2 (LTC_CP_OP_GET_TC_REP) */
    uint8_t  valid;         /* +0x03: 1 if tear-free & range-valid, else 0 */
    uint32_t magic;         /* +0x04..+0x07: 0x5443544C ("LTCT" LE) */
    uint32_t seq;           /* +0x08..+0x0b: echoed request seq */
    uint32_t fnv1a32;       /* +0x0c..+0x0f: FNV-1a-32 over [0..32) with [12..15]=0 */
    uint8_t  hh;            /* +0x10: 0..23 */
    uint8_t  mm;            /* +0x11: 0..59 */
    uint8_t  ss;            /* +0x12: 0..59 */
    uint8_t  ff;            /* +0x13: 0..29 (base-rate FF) */
    uint8_t  half_step;     /* +0x14: 0/1 (50p/60p CP half-frame phase) */
    uint8_t  s_tc_mode;     /* +0x15: CP [0x0121fcc0] (1=RecRun, 2=FreeRun) */
    uint8_t  sq_flag;       /* +0x16: CP StateManager+8 (0/1) */
    uint8_t  fps_idx;       /* +0x17: CP [0x0121fcc4] */
    uint8_t  rsv[8];        /* +0x18..+0x1f: 0 */
} ltc_cp_get_tc_rep_t;

_Static_assert(sizeof(ltc_df_hdr_t) == 24u,             "ltc_df_hdr_t must be 24 B");
_Static_assert(sizeof(ltc_adt_set_fmt_t) == 20u,        "ltc_adt_set_fmt_t must be 20 B");
_Static_assert(sizeof(ltc_adt_stream_mode_t) == 16u,    "ltc_adt_stream_mode_t must be 16 B");
_Static_assert(sizeof(ltc_adt_ntf_out_fmt_t) == 88u,    "ltc_adt_ntf_out_fmt_t must be 88 B");
_Static_assert(sizeof(ltc_dmm_free_unit_t) == 40u,      "ltc_dmm_free_unit_t must be 40 B");
_Static_assert(sizeof(ltc_uipc_hdr_t) == 8u,            "ltc_uipc_hdr_t must be 8 B");
_Static_assert(sizeof(ltc_uipc_u8_req_t) == 10u,        "ltc_uipc_u8_req_t must be 10 B");
_Static_assert(sizeof(ltc_uipc_set_input_req_t) == 14u, "ltc_uipc_set_input_req_t must be 14 B");
_Static_assert(sizeof(ltc_uipc_rec_level_req_t) == 10u, "ltc_uipc_rec_level_req_t must be 10 B");
_Static_assert(sizeof(ltc_uipc_set_tc_req_t) == 12u,    "ltc_uipc_set_tc_req_t must be 12 B");
_Static_assert(sizeof(ltc_uipc_reply_t) == 12u,         "ltc_uipc_reply_t must be 12 B");
_Static_assert(sizeof(ltc_ds_date_time_t) == 16u,       "ltc_ds_date_time_t must be 16 B");
_Static_assert(sizeof(ltc_cp_get_tc_req_t) == 16u,      "ltc_cp_get_tc_req_t must be 16 B");
_Static_assert(sizeof(ltc_cp_get_tc_rep_t) == 32u,      "ltc_cp_get_tc_rep_t must be 32 B");

/* =========================================================================
 * 4. Runtime State, Error, Caution & Timecode Enums / Structs
 * ========================================================================= */
typedef enum {
    LTC_STATE_IDLE    = 0u,
    LTC_STATE_SYNCING = 1u,
    LTC_STATE_SYNCED  = 2u,
    LTC_STATE_FAILED  = 3u
} ltc_state_e;

typedef enum {
    LTC_SQ_TC_IDLE     = 0u,
    LTC_SQ_TC_TRACKING = 1u,
    LTC_SQ_TC_ARMED    = 2u,
    LTC_SQ_TC_SETTLING = 3u,
    LTC_SQ_TC_FIRING   = 4u,
    LTC_SQ_TC_FETCHING = 5u
} ltc_sq_tc_state_e;

typedef enum {
    LTC_SQ_OP_NONE         = 0u,
    LTC_SQ_OP_FETCH_ANCHOR = 1u,
    LTC_SQ_OP_SEND_CATCHUP = 2u
} ltc_sq_tc_worker_op_e;

typedef enum {
    LTC_ERR_NONE       = 0u,
    LTC_ERR_NO_LTC     = 1u,
    LTC_ERR_LEVEL      = 2u,
    LTC_ERR_MODE       = 3u,
    LTC_ERR_REC        = 4u,
    LTC_ERR_USB_STREAM = 5u,
    LTC_ERR_ABORT      = 6u,
    LTC_ERR_IPC        = 7u
} ltc_err_e;

/* 1-based caution selector mapping into ltc_caution_sids[kind - 1] */
typedef enum {
    LTC_CAUT_NONE      = 0u,
    LTC_CAUT_OK        = 1u,  /* LTC_SID_CAUT_OK     (0x0204e91d) */
    LTC_CAUT_NO_LTC    = 2u,  /* LTC_SID_CAUT_NO_LTC (0x0204e91e) */
    LTC_CAUT_LEVEL     = 3u,  /* LTC_SID_CAUT_LEVEL  (0x0204e91f) */
    LTC_CAUT_MODE      = 4u,  /* LTC_SID_CAUT_MODE   (0x0204e920) */
    LTC_CAUT_REC       = 5u,  /* LTC_SID_CAUT_REC    (0x0204e921) */
    LTC_CAUT_USBSTR    = 6u   /* LTC_SID_CAUT_USBSTR (0x0204e922) */
} ltc_caution_kind_e;

typedef struct {
    uint8_t hh;       /* 0..23 */
    uint8_t mm;       /* 0..59 */
    uint8_t ss;       /* 0..59 */
    uint8_t ff;       /* 0..23 / 0..24 / 0..29 */
    uint8_t df;       /* 0=NDF, 1=DF (only valid when fps_base==30) */
    uint8_t fps_base; /* 24, 25, or 30 */
    uint8_t channel;  /* 0=Left, 1=Right */
    uint8_t valid;    /* 1=populated */
} ltc_tc_t;

typedef struct {
    ltc_tc_t tc;            /* Validated second frame (TC_curr) */
    uint32_t sample_idx;    /* Sample index within current packet where bit 79 completed */
    uint32_t bit_len_q8;    /* Locked Q8 samples/bit at completion */
    uint8_t  channel;       /* Winning channel (0=L, 1=R) */
    uint8_t  pad[3];
} ltc_decode_hit_t;

/* Per-channel fixed-point SMPTE 12M bi-phase mark decoder state (zero FP/SIMD) */
typedef struct {
    int32_t  dc_q8;
    int32_t  peak_env;
    int32_t  max_peak_env;
    int8_t   level_state;     /* -1 or +1 Schmitt output (0 = uninitialized) */
    uint8_t  half_seen;       /* 1 = saw first half-bit pulse */
    uint8_t  have_prev;       /* 1 = prev_tc valid for consecutive monotonic check */
    uint8_t  pad0;
    uint32_t samples_since_edge;
    uint32_t first_half_q8;
    uint32_t bit_len_q8;      /* Q8 samples/bit (5120=30, 5125=29.97, 6144=25, 6400=24, 6406=23.976) */
    uint64_t sr_lo;           /* Bits 0..63 */
    uint16_t sr_hi;           /* Bits 64..79 (sync word = 0xBFFC) */
    uint16_t bits_since_prev;
    uint32_t edge_count;
    uint32_t clip_samples;
    uint32_t total_samples;
    ltc_tc_t prev_tc;
} ltc_ch_dec_t;

typedef struct {
    ltc_ch_dec_t ch[2];       /* ch[0] = Left, ch[1] = Right */
} ltc_dual_dec_t;

/* =========================================================================
 * 5. Inline Little-Endian & Pure Integer SMPTE 12M Timecode Helpers
 * ========================================================================= */
static inline uint16_t ltc_rd16_le(const uint8_t *p) {
    return (uint16_t)p[0] | ((uint16_t)p[1] << 8u);
}

static inline uint32_t ltc_rd32_le(const uint8_t *p) {
    return (uint32_t)p[0] |
           ((uint32_t)p[1] << 8u) |
           ((uint32_t)p[2] << 16u) |
           ((uint32_t)p[3] << 24u);
}

static inline uint64_t ltc_rd64_le(const uint8_t *p) {
    return (uint64_t)ltc_rd32_le(p) | ((uint64_t)ltc_rd32_le(p + 4u) << 32u);
}

static inline void ltc_wr16_le(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8u) & 0xFFu);
}

static inline void ltc_wr32_le(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8u) & 0xFFu);
    p[2] = (uint8_t)((v >> 16u) & 0xFFu);
    p[3] = (uint8_t)((v >> 24u) & 0xFFu);
}

/* FNV-1a-32 over [0..len) with checksum field bytes [12..15] treated as 0 */
static inline uint32_t ltc_cp_fnv1a32(const uint8_t *buf, uint32_t len) {
    uint32_t h = 0x811C9DC5u;
    for (uint32_t i = 0u; i < len; i++) {
        uint8_t b = (i >= 12u && i < 16u) ? 0u : buf[i];
        h ^= (uint32_t)b;
        h *= 0x01000193u;
    }
    return h;
}

static inline void ltc_cp_encode_get_tc_req(uint8_t out[LTC_CP_GET_TC_REQ_BYTES], uint32_t seq) {
    out[0] = (uint8_t)LTC_CP_IPC_TAG;
    out[1] = (uint8_t)LTC_CP_IPC_VER;
    out[2] = (uint8_t)LTC_CP_OP_GET_TC_REQ;
    out[3] = 0u;
    ltc_wr32_le(out + 4u,  LTC_CP_IPC_MAGIC);
    ltc_wr32_le(out + 8u,  seq);
    ltc_wr32_le(out + 12u, 0u);
    ltc_wr32_le(out + 12u, ltc_cp_fnv1a32(out, LTC_CP_GET_TC_REQ_BYTES));
}

/* Decode CP 0xE9 "LTCT" GET_TC 32 B reply:
 *   Returns  1: valid framing + CRC + seq AND valid == 1 with in-range hh/mm/ss/ff
 *   Returns -1: valid framing + CRC + seq BUT valid == 0 (or out-of-range TC)
 *   Returns  0: non-matching tag/ver/op/magic/seq or bad FNV-1a-32 checksum */
static inline int ltc_cp_decode_get_tc_rep(const uint8_t *buf, uint32_t len,
                                           uint32_t expect_seq,
                                           ltc_cp_get_tc_rep_t *out) {
    if (!buf || !out || len < LTC_CP_GET_TC_REP_BYTES) return 0;
    if (buf[0] != (uint8_t)LTC_CP_IPC_TAG ||
        buf[1] != (uint8_t)LTC_CP_IPC_VER ||
        buf[2] != (uint8_t)LTC_CP_OP_GET_TC_REP) {
        return 0;
    }
    if (ltc_rd32_le(buf + 4u) != LTC_CP_IPC_MAGIC) return 0;
    if (ltc_rd32_le(buf + 8u) != expect_seq) return 0;
    uint32_t got_crc = ltc_rd32_le(buf + 12u);
    if (got_crc != ltc_cp_fnv1a32(buf, LTC_CP_GET_TC_REP_BYTES)) return 0;

    out->tag       = buf[0];
    out->ver       = buf[1];
    out->op        = buf[2];
    out->valid     = buf[3];
    out->magic     = LTC_CP_IPC_MAGIC;
    out->seq       = expect_seq;
    out->fnv1a32   = got_crc;
    out->hh        = buf[16];
    out->mm        = buf[17];
    out->ss        = buf[18];
    out->ff        = buf[19];
    out->half_step = (uint8_t)(buf[20] & 1u);
    out->s_tc_mode = buf[21];
    out->sq_flag   = buf[22];
    out->fps_idx   = buf[23];
    for (uint32_t i = 0u; i < 8u; i++) out->rsv[i] = buf[24u + i];

    if (out->valid != 1u ||
        out->hh >= 24u || out->mm >= 60u || out->ss >= 60u || out->ff >= 30u) {
        return -1;
    }
    return 1;
}

static inline uint8_t ltc_wind_nr_prm_to_wire(uint32_t prm_val) {
    /* Verified from appFw.so 0x035bb57c jump table @ 0x04bf9a20:
     *   0 (Auto) -> wire 1; 1 (On) -> wire 2; 2/3/4 (Off/"-") -> wire 0. */
    if (prm_val == 0u) return 1u;
    if (prm_val == 1u) return 2u;
    return 0u;
}

static inline int ltc_tc_is_valid(const ltc_tc_t *tc) {
    if (!tc) return 0;
    if (tc->hh >= 24u || tc->mm >= 60u || tc->ss >= 60u) return 0;
    uint8_t max_ff = tc->fps_base;
    if (max_ff != 24u && max_ff != 25u && max_ff != 30u) return 0;
    if (tc->ff >= max_ff) return 0;
    if (tc->df && max_ff == 30u && tc->ss == 0u && tc->ff < 2u && (tc->mm % 10u) != 0u) {
        return 0; /* Invalid dropped frame number in 29.97 DF */
    }
    return 1;
}

static inline ltc_tc_t ltc_tc_step(ltc_tc_t tc) {
    uint8_t max_ff = tc.fps_base;
    if (max_ff != 24u && max_ff != 25u && max_ff != 30u) max_ff = 30u;
    tc.ff++;
    if (tc.ff >= max_ff) {
        tc.ff = 0u;
        tc.ss++;
        if (tc.ss >= 60u) {
            tc.ss = 0u;
            tc.mm++;
            if (tc.mm >= 60u) {
                tc.mm = 0u;
                tc.hh++;
                if (tc.hh >= 24u) {
                    tc.hh = 0u;
                }
            }
            if (tc.df && max_ff == 30u && (tc.mm % 10u) != 0u) {
                tc.ff = 2u;
            }
        }
    }
    return tc;
}

static inline ltc_tc_t ltc_tc_step_n(ltc_tc_t tc, uint32_t n) {
    for (uint32_t i = 0u; i < n; i++) {
        tc = ltc_tc_step(tc);
    }
    return tc;
}

static inline int ltc_tc_eq_hmsf(const ltc_tc_t *a, const ltc_tc_t *b) {
    return (a->hh == b->hh && a->mm == b->mm && a->ss == b->ss && a->ff == b->ff) ? 1 : 0;
}

static inline uint32_t ltc_frame_duration_us(uint8_t fps_base, uint8_t df, uint32_t bit_len_q8) {
    if (fps_base == 24u) {
        /* 23.976 fps -> bit_len_q8 ~ 6406 (41708 us), 24.000 fps -> 6400 (41667 us) */
        return (bit_len_q8 >= 6403u) ? 41708u : 41667u;
    }
    if (fps_base == 25u) {
        return 40000u;
    }
    /* 30 / 29.97: 29.97 DF or bit_len_q8 >= 5123 -> 33367 us, 30.000 -> 33333 us */
    if (df || bit_len_q8 >= 5123u) {
        return 33367u;
    }
    return 33333u;
}

/* =========================================================================
 * 6. O(1) Closed-Form DF/NDF 24h Math & Pure-Integer Gregorian udate Diff
 *    (Zero loops, zero FP/SIMD, zero __udivti3 libcalls)
 * ========================================================================= */
static inline uint32_t ltc_tc_total_frames_24h(uint8_t fps_base, uint8_t df) {
    if (fps_base == 24u) return 2073600u; /* 24 * 3600 * 24 */
    if (fps_base == 25u) return 2160000u; /* 24 * 3600 * 25 */
    if (df)              return 2589408u; /* 24 * 6 * 17982 (29.97 DF) */
    return 2592000u;                      /* 24 * 3600 * 30 */
}

static inline uint32_t ltc_tc_to_frame_idx(const ltc_tc_t *tc) {
    if (!tc) return 0u;
    uint32_t fps = (tc->fps_base == 24u || tc->fps_base == 25u || tc->fps_base == 30u)
                       ? (uint32_t)tc->fps_base : 30u;
    uint32_t raw = ((uint32_t)tc->hh * 3600u + (uint32_t)tc->mm * 60u + (uint32_t)tc->ss) * fps
                   + (uint32_t)tc->ff;
    if (tc->df && fps == 30u) {
        uint32_t total_min = (uint32_t)tc->hh * 60u + (uint32_t)tc->mm;
        uint32_t dropped = 2u * (total_min - total_min / 10u);
        return (raw >= dropped) ? (raw - dropped) : 0u;
    }
    uint32_t total = ltc_tc_total_frames_24h((uint8_t)fps, 0u);
    return raw % total;
}

static inline ltc_tc_t ltc_frame_idx_to_tc(uint32_t idx, uint8_t fps_base, uint8_t df) {
    uint8_t fps = (fps_base == 24u || fps_base == 25u || fps_base == 30u) ? fps_base : 30u;
    uint8_t use_df = (df && fps == 30u) ? 1u : 0u;
    uint32_t total = ltc_tc_total_frames_24h(fps, use_df);
    idx %= total;
    if (use_df) {
        uint32_t d = idx / 17982u;
        uint32_t m = idx % 17982u;
        if (m < 2u) {
            idx += 18u * d;
        } else {
            idx += 18u * d + 2u * ((m - 2u) / 1798u);
        }
    }
    ltc_tc_t out;
    out.ff       = (uint8_t)(idx % (uint32_t)fps);
    idx         /= (uint32_t)fps;
    out.ss       = (uint8_t)(idx % 60u);
    idx         /= 60u;
    out.mm       = (uint8_t)(idx % 60u);
    idx         /= 60u;
    out.hh       = (uint8_t)(idx % 24u);
    out.df       = use_df;
    out.fps_base = fps;
    out.channel  = 0u;
    out.valid    = 1u;
    return out;
}

/* Overflow-free 128/32 unsigned divide using base-2^32 long division (zero __udivti3!).
 * Precondition: hi < d (guaranteed for all <= 30-day elapsed intervals). */
static inline uint64_t ltc_udiv128_by_u32(uint64_t hi, uint64_t lo, uint32_t d, uint32_t *out_rem) {
    uint64_t rem = hi % (uint64_t)d;
    uint64_t q   = 0u;
    uint64_t cur0 = (rem << 32u) | (lo >> 32u);
    uint64_t q0   = cur0 / (uint64_t)d;
    rem = cur0 - q0 * (uint64_t)d;
    uint64_t cur1 = (rem << 32u) | (lo & 0xFFFFFFFFULL);
    uint64_t q1   = cur1 / (uint64_t)d;
    rem = cur1 - q1 * (uint64_t)d;
    q = (q0 << 32u) | q1;
    if (out_rem) *out_rem = (uint32_t)rem;
    return q;
}

static inline uint64_t ltc_sq_tc_elapsed_frames(uint64_t elapsed_us,
                                                uint32_t rate_num, uint32_t rate_den) {
    if (rate_num == 0u || rate_den == 0u) return 0u;
    uint32_t denom = 1000000u * rate_den;
    __uint128_t prod = (__uint128_t)elapsed_us * (__uint128_t)rate_num + (__uint128_t)(denom >> 1u);
    return ltc_udiv128_by_u32((uint64_t)(prod >> 64u), (uint64_t)prod, denom, 0);
}

static inline int64_t ltc_days_from_civil(int32_t y, uint32_t m, uint32_t d) {
    y -= (m <= 2u) ? 1 : 0;
    int32_t era = (y >= 0 ? y : y - 399) / 400;
    uint32_t yoe = (uint32_t)(y - era * 400);
    uint32_t doy = (153u * (m + (m > 2u ? (uint32_t)-3 : 9u)) + 2u) / 5u + d - 1u;
    uint32_t doe = yoe * 365u + yoe / 4u - yoe / 100u + doy;
    return (int64_t)era * 146097LL + (int64_t)doe - 719468LL;
}

static inline int ltc_udate_is_valid(const ltc_ds_date_time_t *dt) {
    if (!dt) return 0;
    if (dt->year < 2000u || dt->year > 2199u) return 0;
    if (dt->month < 1u || dt->month > 12u) return 0;
    uint32_t y = dt->year;
    uint32_t is_leap = (((y % 4u) == 0u && (y % 100u) != 0u) || ((y % 400u) == 0u)) ? 1u : 0u;
    uint32_t max_d = 31u;
    if (dt->month == 2u) {
        max_d = is_leap ? 29u : 28u;
    } else if (dt->month == 4u || dt->month == 6u || dt->month == 9u || dt->month == 11u) {
        max_d = 30u;
    }
    if (dt->day < 1u || dt->day > max_d) return 0;
    if (dt->hour >= 24u || dt->minute >= 60u || dt->second >= 60u || dt->msec >= 1000u) return 0;
    return 1;
}

static inline int ltc_udate_diff_us(const ltc_ds_date_time_t *from, const ltc_ds_date_time_t *to,
                                    uint64_t *out_delta_us) {
    if (!out_delta_us || !ltc_udate_is_valid(from) || !ltc_udate_is_valid(to)) return 0;
    int64_t d0 = ltc_days_from_civil((int32_t)from->year, from->month, from->day);
    int64_t d1 = ltc_days_from_civil((int32_t)to->year, to->month, to->day);
    int64_t dd = d1 - d0;
    if (dd < -1 || dd > 31) return 0;
    int64_t s0 = (int64_t)from->hour * 3600LL + (int64_t)from->minute * 60LL + (int64_t)from->second;
    int64_t s1 = (int64_t)to->hour * 3600LL + (int64_t)to->minute * 60LL + (int64_t)to->second;
    int64_t diff_ms = (dd * 86400LL + (s1 - s0)) * 1000LL + ((int64_t)to->msec - (int64_t)from->msec);
    if (diff_ms < 0LL) return 0;
    uint64_t diff_us = (uint64_t)diff_ms * 1000ULL;
    if (diff_us > LTC_SQ_TC_MAX_SUSPEND_US) return 0;
    *out_delta_us = diff_us;
    return 1;
}

#endif /* LTC_PROTO_H */
