/*
 * Shared CP <-> AP wire protocol for Real-Time Exposure Waveform V2 on Sony ILCE-7M4.
 * Ported and adapted from Hearts-Ace/sony-a7r5-custom-firmware (waveform V2) for A7M4:
 *   - 48x89 Stars-and-Bars OPD metering frame (748 B, "WFM3") carried in LiveView
 *     histogram notify packet tail (+0x10a..+0x409).
 *   - 10 aspect ratios matching A7M4 native (3:2, 4:3, 16:9, 1:1) + 6 custom aspect
 *     ratios (17:6, 65:24, 5:4, 7:6, 7:3, 47:20) + OpenGate 3:2 Movie support.
 *   - 12 B AP->CP orientation sync packet (tag 0xe8, "WFMO", ver 1) on CP queue 0x90030001.
 *   - 12 B AP->CP waveform-enable gate packet (tag 0xe8, "WFMO", ver 2): lets CP skip the
 *     48x30 OPD waveform computation while 波形图显示 (apid 0x081b) is OFF.
 */
#ifndef WFM2_PROTOCOL_H
#define WFM2_PROTOCOL_H

#include <stdint.h>

#define WFM2_MAGIC          0x334d4657u /* "WFM3" little-endian */
#define WFM2_COLS           48u         /* Full hardware OPD max width */
#define WFM2_BINS           89u         /* 0..88: exact 1 px/bin on plot_h=89 */
#define WFM2_MAX_ROWS       30u         /* Hardware OPD y_size upper bound */
#define WFM2_COL_BYTES      15u         /* 120 bits >= WFM2_MAX_ROWS + (WFM2_BINS - 1) = 118 bits */
#define WFM2_MASK_BYTES     6u          /* 48 bits: 1 bit per column */
#define WFM2_NOTIFY_AUX_CAP 768u        /* fp + 0x10a .. fp + 0x409 in 0x40a packet */

/* Header flags */
#define WFM2_FLAG_VALID          0x01u /* Fresh valid OPD metering frame */
#define WFM2_FLAG_CLIP_HI        0x02u /* Any column clipped (ire >= 100 or raw_dom >= 4090) */
#define WFM2_FLAG_CRUSH_LO       0x04u /* Any column crushed <= 2% IRE */
#define WFM2_FLAG_ASPECT_CROPPED 0x10u /* Software ROI crop active on smap */

/* Active crop / display aspect ratio IDs for A7M4 (native 0..3 + custom 4..9 @ 0x0011d000) */
#define WFM2_ASPECT_3_2          0u /* Native 3:2 (also OpenGate 3:2 Movie) */
#define WFM2_ASPECT_4_3          1u /* Native 4:3 */
#define WFM2_ASPECT_16_9         2u /* Native 16:9 (still & standard movie/S&Q) */
#define WFM2_ASPECT_1_1          3u /* Native 1:1 */
#define WFM2_ASPECT_17_6         4u /* Custom 17:6 (2.833:1) */
#define WFM2_ASPECT_65_24        5u /* Custom 65:24 (XPan 2.708:1) */
#define WFM2_ASPECT_5_4          6u /* Custom 5:4 (1.250:1) */
#define WFM2_ASPECT_7_6          7u /* Custom 7:6 (1.167:1) */
#define WFM2_ASPECT_7_3          8u /* Custom 7:3 (2.333:1) */
#define WFM2_ASPECT_47_20        9u /* Custom 47:20 (CinemaScope 2.350:1) */
#define WFM2_ASPECT_COUNT        10u

/* Screen UI orientation IDs carried in wfm2_wire_frame.orient and AP->CP WFMO packet */
#define WFM2_ORIENT_LANDSCAPE      0u /* Horizontal UI: screen L->R = sensor x0 -> x1-1 */
#define WFM2_ORIENT_PORTRAIT_CW90  1u /* Vertical UI ((dir==1)!=(map==4)): screen L->R = sensor y1-1 -> y0 */
#define WFM2_ORIENT_PORTRAIT_CCW90 2u /* Vertical UI ((dir==2)!=(map==4)): screen L->R = sensor y0 -> y1-1 */
#define WFM2_ORIENT_COUNT          3u

/* AP -> CP 12-byte one-way orientation sync packet on CP_QUEUE (0x90030001, src 0x80020002) */
#define WFM2_IPC_AP_SRC            0x80020002u
#define WFM2_IPC_CP_QUEUE          0x90030001u
#define WFM2_IPC_ORIENT_TAG        0xe8u
#define WFM2_IPC_ORIENT_VER        1u
#define WFM2_IPC_ORIENT_MAGIC      0x4f4d4657u /* "WFMO" little-endian */
#define WFM2_IPC_ORIENT_XOR        0x5au
#define WFM2_IPC_ORIENT_LEN        12u

/* AP -> CP 12-byte waveform-enable gate packet (same tag/magic/length/queue as orientation):
 *   [0]=0xe8 [1]=2 [2]=on (0=OFF, 1=ON) [3]=on^0xa5 [4..7]="WFMO" [8..11]="WFMO"^0x454e0000^on
 * CP gate state (boot-zeroed): 0 = unknown (legacy: compute), 1 = OFF (skip), 2 = ON (compute).
 * AP only needs to send OFF (and ON after a previous OFF); lost packets self-heal via AP resync. */
#define WFM2_IPC_ENABLE_VER        2u
#define WFM2_IPC_ENABLE_XOR        0xa5u
#define WFM2_IPC_ENABLE_SALT       0x454e0000u
#define WFM2_CP_GATE_UNKNOWN       0u
#define WFM2_CP_GATE_OFF           1u
#define WFM2_CP_GATE_ON            2u

/* Packed in 0x210c200d tail starting at +0x10a (only 2-byte alignment guaranteed). */
struct __attribute__((packed)) wfm2_wire_frame {
    uint32_t magic;                                 /* 0x000: WFM2_MAGIC ("WFM3") */
    uint16_t seq;                                   /* 0x004: monotonic frame counter */
    uint8_t  cols;                                  /* 0x006: WFM2_COLS (48) */
    uint8_t  bins;                                  /* 0x007: WFM2_BINS (89) */
    uint8_t  flags;                                 /* 0x008: WFM2_FLAG_* */
    uint8_t  active_rows;                           /* 0x009: active vertical metering rows (1..30) */
    uint8_t  col_start;                             /* 0x00a: active start col (0..47) */
    uint8_t  col_end;                               /* 0x00b: active end col exclusive (1..48) */
    uint8_t  peak_ire;                              /* 0x00c: frame peak IRE (0..100) */
    uint8_t  floor_ire;                             /* 0x00d: frame floor IRE (0..100) */
    uint8_t  aspect_id;                             /* 0x00e: WFM2_ASPECT_* (0..9) */
    uint8_t  orient;                                /* 0x00f: WFM2_ORIENT_* (0..2) */
    uint8_t  clip_mask[WFM2_MASK_BYTES];            /* 0x010..0x015: bit c = col c clip alert */
    uint8_t  crush_mask[WFM2_MASK_BYTES];           /* 0x016..0x01b: bit c = col c crush alert */
    uint8_t  col_stream[WFM2_COLS][WFM2_COL_BYTES]; /* 0x01c..0x2eb: 48 x 15B LSB-first Stars-and-Bars */
};

_Static_assert(sizeof(struct wfm2_wire_frame) == 748u, "WFM3 wire frame must be 748 bytes");
_Static_assert(__builtin_offsetof(struct wfm2_wire_frame, aspect_id) == 0x0eu, "aspect_id offset must be 0x0e");
_Static_assert(__builtin_offsetof(struct wfm2_wire_frame, orient) == 0x0fu, "orient offset must be 0x0f");
_Static_assert(sizeof(struct wfm2_wire_frame) <= WFM2_NOTIFY_AUX_CAP, "WFM3 wire frame exceeds 768B notify tail");
_Static_assert(WFM2_MAX_ROWS + (WFM2_BINS - 1u) <= WFM2_COL_BYTES * 8u,
               "Stars-and-Bars column stream capacity insufficient");
_Static_assert(WFM2_MASK_BYTES * 8u >= WFM2_COLS, "Column alert mask must cover all columns");

#endif
