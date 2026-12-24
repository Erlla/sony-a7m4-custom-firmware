/*
 * High-Speed Continuous Burst (HSB1) shared wire, state, and persistence contract
 * for Sony ILCE-7M4 (v6.01/6.02 base, v6.43..v6.50 mainline integration).
 *
 * Shared by:
 *   - CP engine: hsb_cp.c + hsb_cp_hooks.S (ARM Thumb-2 freestanding, .cp_ext_stream)
 *   - AP bridge: hsb_ap.c (AArch64 freestanding, appFw.so)
 *
 * Targets (Electronic Shutter / Silent Shooting, Continuous Hi+, 12-bit cRAW, Pure JPEG, OR Lossless RAW L/M/S):
 *   - Full-Frame (IMX710 mode 0xa100, 7008x4672, 12-bit, 33.170 ms readout): up to 20 fps (50 ms)
 *   - APS-C      (IMX710 mode 0xa130, 4608x3072, 12-bit, 22.340 ms readout): up to ~28.6-30 fps (33 ms)
 *   - Opt-in 14-bit Lossless (HSB_FLAG_LOSSLESS_14BIT, 0xa000/0xa030): ~12.2 fps FF (82 ms) / ~16.9 fps APS-C (59 ms)
 *
 * 100% non-invasive when HSB_MODE_OFF (default on cold boot without /setting/hsb.bin).
 * Zero NV Backup writes; persistence uses /setting/hsb.bin with IEEE CRC32.
 */
#ifndef HSB_COMMON_H
#define HSB_COMMON_H

#include <stdint.h>

/* CMD 0x4000 IPC sentinel (strictly disjoint from 'OGCP' 0x00474FFE and 'DCAL' 0x004344FE) */
#define HSB_IPC_TAG24           0x004253FEu /* req[8..10] = {0xFE, 'S', 'B'} */
#define HSB_CP_MAGIC            0x31425348u /* 'HSB1' little-endian */
#define HSB_FILE_MAGIC          0x31425348u /* 'HSB1' */
#define HSB_FILE_VERSION        1u
#define HSB_FILE_SIZE           28u

#define HSB_REQ_MAGIC           0x31515348u /* 'HSQ1' tmpfs request */
#define HSB_RSP_MAGIC           0x31525348u /* 'HSR1' tmpfs response */
#define HSB_SNAP_MAGIC          0x31535348u /* 'HSS1' tmpfs diagnostic snapshot */
#define HSB_SNAP_VERSION        1u
#define HSB_SNAP_WORDS          9u          /* GET_STATUS selectors 0..8 */

/* Status codes returned in CMD 0x4000 reply word[2] */
#define HSB_STATUS_OK           0x4853F000u
#define HSB_STATUS_ERR          0x4853E001u
#define HSB_STATUS_DENY         0x4853E002u

/* Operating modes (Electronic Shutter 12-bit Lossy cRAW or Pure JPEG only; stock Hi+ uses AfterView b60=0,
 * while stock Hi uses BOL2G AsyncLV b60=3 with 1x 0xc100/0xc110 live-view/AF frame between shots) */
#define HSB_MODE_OFF            0u /* 100% stock Hi+ (10 fps), Hi (8 fps BOL2G), Mid (6 fps), Lo (3 fps) */
#define HSB_MODE_HIGH_SPEED     1u /* Hi+ (drive=3, native AfterView b60=0): FF 20 fps (50ms), APS-C 30 fps (33ms); Hi/Mid/Lo stock */
#define HSB_MODE_BOL2G_FAST     2u /* Hi+ at 20/30 fps AfterView AND Hi (drive=0, native BOL2G b60=3) uncapped (~17.7/22.4 fps w/ LV) */
#define HSB_MODE_MAX            2u

/* Feature flags */
#define HSB_FLAG_ALLOW_RAW_PLUS_JPG (1u << 0) /* Default 0: RAW-only (ctx+0x3c==2) & Pure JPEG (ctx+0x3c==1); bit0 also permits RAW+JPEG/HEIF */
#define HSB_FLAG_KEEP_VMAX_FLOOR    (1u << 1) /* Default 0: Short-V on Shot 2..N (20/30 fps); bit1 keeps V_exp >= VMAX (zero-reflash fallback) */
#define HSB_FLAG_LOSSLESS_14BIT     (1u << 2) /* Default 0: 12-bit 0xa100/0xa130 for Lossless S/M/L (20/28.6 fps); bit2 keeps true 14-bit 0xa000/0xa030 (~12.2/16.9 fps) */
#define HSB_FLAG_MASK               0x00000007u

/* Hook 8 (0x00772CBA) sticky skip-reason bitmask (exposed via GET_STATUS arg=6 bits [23:16]) */
#define HSB_SKIP_NOT_ARMED      (1u << 1)
#define HSB_SKIP_PROBE_7B       (1u << 2) /* [ec+0x7B] != 0 (0x007746B0 range probe) */
#define HSB_SKIP_STILL_6A       (1u << 3) /* [ec+0x6A] == 0 */
#define HSB_SKIP_VMAX_MISMATCH  (1u << 4) /* [ec+0x04] != 2447/1648 or [ec+0x44] != 2 */
#define HSB_SKIP_HTIME_REJECT   (1u << 5) /* [ec+0x00] outside 12-bit 0x0C00..0x1000 (e.g. 14-bit 0x1CF2 / LV 0x09E4) */
#define HSB_SKIP_EXP_STATE3     (1u << 6) /* [ec+0xF5] == 3 long-exp overflow */
#define HSB_SKIP_GE_STOCK       (1u << 7) /* computed new_v >= stock_v_lines */

/* Hardware-grounded IMX710 safe interval bounds (ms passed to CalcIntervalTime before -1 ms at 0x415ed2):
 *   - FF 0xa100 12-bit readout = 33.170 ms; Short-V (v_floor=360 pairs = 4.90 ms) + 3.5 ms NCE -> min 44 ms, default 50 ms (20.0 fps)
 *   - APS-C 0xa130 12-bit readout = 22.340 ms; Short-V (v_floor=360 pairs = 4.88 ms) + 3.5 ms NCE -> min 33 ms, default 33 ms (~29 fps)
 *   - FF 0xa000 14-bit opt-in Lossless readout = 70.829 ms; Short-V (v_floor=170 -> 171 pairs = 4.95 ms) + 3.5 ms NCE -> min 80 ms, default 82 ms (~12.2 fps)
 *   - APS-C 0xa030 14-bit opt-in Lossless readout = 47.702 ms; Short-V (v_floor=170 pairs = 4.92 ms) + 3.5 ms NCE -> min 58 ms, default 59 ms (~16.9 fps) */
#define HSB_FF_INTERVAL_DEFAULT_MS       50u /* 50 - 1 = 49 ms timer -> 20.0 fps */
#define HSB_FF_INTERVAL_MIN_MS           44u /* ~22.7 fps safe FF floor */
#define HSB_APSC_INTERVAL_DEFAULT_MS     33u /* 33 - 1 = 32 ms timer -> ~29-30 fps */
#define HSB_APSC_INTERVAL_MIN_MS         33u /* 30.3 fps safe APS-C floor */
#define HSB_FF_14B_INTERVAL_DEFAULT_MS   82u /* 82 - 1 = 81 ms timer -> ~12.2 fps (14-bit FF Lossless opt-in) */
#define HSB_FF_14B_INTERVAL_MIN_MS       80u /* ~12.5 fps safe 14-bit FF floor */
#define HSB_APSC_14B_INTERVAL_DEFAULT_MS 59u /* 59 - 1 = 58 ms timer -> ~16.9 fps (14-bit APS-C Lossless opt-in) */
#define HSB_APSC_14B_INTERVAL_MIN_MS     58u /* ~17.2 fps safe 14-bit APS-C floor */
#define HSB_INTERVAL_MAX_MS             100u /* Stock Hi+ 10 fps cap */

/* CP CMD 0x4000 opcodes (req[11]) */
#define HSB_OP_SET_MODE         1u /* arg = (flags << 8) | mode */
#define HSB_OP_SET_INTERVALS    2u /* arg = (apsc_ms << 16) | ff_ms */
#define HSB_OP_GET_STATUS       3u /* arg = 0..9:
                                    *   0: mode | flags<<8 | interval_hits<<16
                                    *   1: ff_ms | apsc_ms<<16
                                    *   2: last_is_apsc | last_raw_fmt<<8 | last_iv<<16 | hi_bol2g<<24
                                    *   3: magic ('HSB1')
                                    *   4: short_v_hits | nce_margin_hits<<16
                                    *   5: vd_bypass | de_skip<<8 | bwlimit<<16 | (last_v_exp_phys>>4)<<24
                                    *   6: short_v_calls | short_v_skip_mask<<16 | last_ec_flags<<24
                                    *   7: last_v_exp_in_phys | last_v_exp_out_phys<<16
                                    *   8: last_vmax_seen | last_h_time_q8<<16
                                    *   9: prealloc_sleep_hits | lock80_recover_hits<<16 (v6.51 Fix B) */
#define HSB_OP_RESET            4u /* reset to OFF + factory-safe defaults */
#define HSB_OP_SNAPSHOT         5u /* AP tmpfs-only: query CP selectors 0..8 -> /tmp_wbshd/hsb_state.bin */

/* Persistent /setting/hsb.bin layout (28 B, IEEE CRC32 over bytes [16..28)) */
typedef struct {
    uint32_t magic;            /* HSB_FILE_MAGIC ('HSB1') */
    uint32_t version;          /* HSB_FILE_VERSION (1) */
    uint32_t size;             /* HSB_FILE_SIZE (28) */
    uint32_t crc32;            /* IEEE CRC32 over bytes [16..28) */
    uint8_t  mode;             /* HSB_MODE_* (0..2) */
    uint8_t  flags;            /* HSB_FLAG_* */
    uint16_t ff_interval_ms;   /* 44..100 (default 50) */
    uint16_t apsc_interval_ms; /* 33..100 (default 33) */
    uint16_t reserved0;
    uint32_t reserved1;
} hsb_config_file_t;

_Static_assert(sizeof(hsb_config_file_t) == HSB_FILE_SIZE, "hsb_config_file_t size mismatch");

/* On-demand /tmp_wbshd/hsb_state.bin diagnostic snapshot layout (48 B, IEEE CRC32 over [0..44)) */
typedef struct {
    uint32_t magic;                  /* HSB_SNAP_MAGIC ('HSS1') */
    uint32_t version;                /* HSB_SNAP_VERSION (1) */
    uint32_t words[HSB_SNAP_WORDS];  /* GET_STATUS selectors 0..8 */
    uint32_t crc32;                  /* IEEE CRC32 over bytes [0..44) */
} hsb_state_snap_t;

_Static_assert(sizeof(hsb_state_snap_t) == 48u, "hsb_state_snap_t size mismatch");

#endif /* HSB_COMMON_H */
