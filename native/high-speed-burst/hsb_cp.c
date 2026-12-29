/*
 * High-Speed Continuous Burst CP Engine (ARM Thumb-2 freestanding).
 *
 * Placement on mainline:
 *   - Bridges (32 B): .text.vfx_mlut_bridges inside .cp_ext_text (0x010457A0..0x01045B00)
 *   - Logic + tramps: .cp_ext_stream (RX @ 0x02AF8000..0x02B00000)
 *   - Runtime state:  boot-zeroed RW @ 0x00117EC0..0x00117F00 (64 B exact, 12 B after wfm2_state)
 *                     + 4 B Fix-B telemetry @ 0x00117EB8..0x00117EBC (strictly after wfm2_state end 0x00117EB4)
 *   - Zero .data, zero .bss symbols, zero libgcc division, ZERO NV Backup writes!
 *
 * Binary-grounded A7M4 6.01/6.02 CaptureContext offsets (verified in cpapp-b.bin, live logs & Unicorn):
 *   - +0x0038 (u32): raw_sub_type   (COLLAPSED by Sony 0x0030422A: 2 [Lossless] -> 1! Fallback only when slots unpopulated)
 *   - +0x003c (u8):  stl_file_fmt   (slot1_fmt | slot2_fmt: 1=Pure JPEG, 2=RAW-only, 3=RAW+JPEG, 4=HEIF, 6=RAW+HEIF)
 *   - +0x53e8/+0x53ed (u32/u8): Slot 1 stream fmt (0=none, 1=JPEG, 2=RAW, 4=HEIF) & uncollapsed raw_fmt (0=cRAW, 1=Uncomp, 2=LLC)
 *   - +0x53f0/+0x53f5 (u32/u8): Slot 2 stream fmt (0=none, 1=JPEG, 2=RAW, 4=HEIF) & uncollapsed raw_fmt (0=cRAW, 1=Uncomp, 2=LLC)
 *   - +0x0054 (u32): drive_speed    (0=Hi [8fps BOL2G], 1=Mid [6fps BOL2G], 2=Lo [3fps], 3=Hi+ [10fps AfterView])
 *   - +0x0208 (u32): seq_id         (0 on Shot 1 of every burst, increments +1 on Shot 2..N; verified in live RBUF[13])
 *   - +0x0210 (u32): cap_mode       (1=Continuous)
 *   - +0x0694 (u32): sensor_mode    (resolved by BOL_Decision 0x0041EAEC -> SelectStillSensorMode 0x0041DEA0:
 *                                    0xA100 = FF 12-bit 33.17ms, 0xA130 = APS-C 12-bit 22.34ms,
 *                                    0xA000/0xA030 = 14-bit fallback -> must stay stock!)
 *   - +0x0908 (u32): is_apsc_crop   (0=Full-Frame 0xa100, 1=APS-C 0xa130)
 *   - +0x0b60 (u32): bol_mode       (0=AfterView [native Hi+], 3=BOL2G AsyncLV [native Hi/Mid])
 *   - +0x0b64 (u8):  special_sub    (0=normal still)
 *   - +0x1408 (u32): shutter_mode   (0=Mech/EFCS, 1=Non-TD Electronic Shutter)
 *   - +0x5484 (u32): buf13_handle   (DoubleEncode 2nd JPEG buffer handle; 0xFFFFFFFF if not locked)
 *   - +0x5550 (u32): burst_id       (monotonic burst session ExpID; changes on every new burst)
 *   - +0x5554 (u32): bracket_timer  (0=normal continuous)
 *   - +0x555c (u32): multi_frame    (0=normal still; non-zero=Pixel Shift / MFNR / etc.)
 *
 * CP hooks (4 bridges = 32 B in .cp_ext_text, 15 patch sites, zero collision with any mainline hook):
 *   1.  0x003042E8 (hsb_cmd4000_main_bridge):  CMD 0x4000 'HSB1' main dispatcher
 *   2.  0x0030C414 (hsb_cmd4000_pre_bridge):   CMD 0x4000 'HSB1' pre-check dispatcher
 *   3.  0x00415EC0 (hsb_calc_interval_bridge): CalcIntervalTime override (12-bit cRAW + Pure JPEG)
 *   4.  0x00421092 (hsb_opt_dispatch_bridge):  NextCapExclusion_Start AfterView margin trim (10.0 ms -> 3.5 ms, iris-safe)
 *   5.  0x00420B50 (hsb_opt_dispatch_bridge):  NextCapExclusion Timer 3 expiry bl 0x949204 bypass (0 +20/+16.7 ms VD stalls)
 *   6.  0x004053F8 & 0x004050CA (shared):      race-free DoubleEncode 2nd-pass bypass (global 0x014F703F untouched!)
 *   7.  0x003F2CD8 (hsb_opt_dispatch_bridge):  SetBWLimit bypass via Sony native BWLimit-OFF path @ 0x003F2D67 (40% -> 100%)
 *   8a. 0x0041062A (hsb_opt_dispatch_bridge):  Stage_CaptureInit bl 0x0041F0AC wrapper -> zero-stale-state Short-V arm/disarm
 *   8b. 0x00772CBA (hsb_opt_dispatch_bridge):  0x007727da Short-V V_exp (div=2 IMX710, v_floor=360 pairs -> 0 SGC1 band!)
 *   9a. 0x003F3EAA (hsb_opt_dispatch_bridge):  Fix B1 PreAlloc DMM miss OS_Sleep(50) -> OS_Sleep(2) (ARM 0x0055BAF4)
 *   9b. 0x003F374E, 0x00A0548C, 0x003F19F6, 0x00A05C96 (hsb_opt_dispatch_bridge):
 *       Fix B2 race-free ReleaseLock(0x80) missed-pulse recovery on OFF(0x400000) (S2 & 0x40000 guarded!)
 */
#include "hsb_common.h"

typedef uint32_t u32;
typedef uint16_t u16;
typedef uint8_t  u8;

#define CP_IPC_CHAN_FN       0x00ACC4D9u
#define CP_IPC_REPLY_FN      0x007D4DA3u

/* Fix B2 verified stock CP ReleaseManager / Arbiter helpers (all Thumb bit0=1) */
#define CP_RELLOCK_ON_FN     0x009D9463u /* void ReleaseLock_ON(u32 mask)  */
#define CP_RELLOCK_OFF_FN    0x009D94BBu /* void ReleaseLock_OFF(u32 mask) */
#define CP_IS_RELLOCKED_FN   0x009D8F53u /* u32  IsReleaseLocked(u32 mask) (lock-free read-only) */
#define CP_S2_ACTIVE_FN      0x009D8041u /* u32  RelS2Arbiter_GetActive(void *arb) (lock-free read-only) */
#define CP_S2_ARBITER_ADDR   0x01410164u /* RelS2Arbiter singleton (0x01410000 + 0x164; +4 = 0x003D43D1) */
#define CP_ARM_IDLE80_FN     0x00A00BA3u /* void arm 4-5 VD idle 0x80 release ([0x01427240]=0; [0x014F6D42]=1) */

#define CP_READY_A_ADDR      0x00117F10u
#define CP_READY_B_ADDR      0x01565EF0u
#define CP_12B_CAP_ADDR      0x0143C738u /* 12-bit sensor capability bits (bit0=FF, bit1=APS-C) */
#define CP_INSYNC_MODE_ADDR  0x011E1340u /* SyncTask#2 inSync ImagerDriveMode (0x00a2a708 / 0x00a2a7ba) */
#define CP_LIVE_TV_ADDR      0x010FC0E4u /* LiveView base Tv APEX (written @ 0x007b09e8..0x007b0a4a) */
#define ES_FAST_TV_MIN_12B   0x1DAAu     /* 1/12800 s: > 0x1DAA requires 12-bit (0xA100/0xA130) */
#define ES_FAST_TV_MAX_12B   0x1EAAu     /* 1/25600 s: upper bound (strictly rejects 0xFFFF sentinel) */
#define ES_BRK_PROMOTE_LO    0x1AAAu     /* 1/1600 s: 3.0 EV below 1/12800 for AE-bracket pre-promotion */
#define BK_DOUBLE_ENC_ADDR   0x014F703Fu /* 0x014F6FC1 + 0x7E (Backup 0x000300AF DoubleEncode flag) */

/* Boot-zeroed RW block strictly inside 0x00117EC0..0x00117F00 (64 B, 12 B after wfm2_state end 0x00117EB4).
 * Fix-B 4 B telemetry sits at 0x00117EB8..0x00117EBC (4 B guard after wfm2_state and 4 B guard before hsb_state). */
#define HSB_B_TELEM_ADDR     0x00117EB8u
#define HSB_STATE_ADDR       0x00117EC0u

/* Fix B2 atomic lock_sync bits stored in hsb_cp_state_t.lock_sync (offset 0x33) */
#define HSB_LSYNC_400K_HELD     (1u << 0) /* PreAlloc/BufferLock asserted ReleaseLock_ON(0x00400000) */
#define HSB_LSYNC_PULSE80_MISSED (1u << 1) /* 0x003F19F0..F6 0x80 pulse fired while 0x00400000 was held */
#define HSB_PREALLOC_SLEEP_MS   2u        /* Replaces stock 50 ms retry sleep during active HSB burst */

/* CaptureContext field offsets verified in A7M4 6.01/6.02 cpapp-b.bin */
#define CTX_OFF_RAW_SUB      0x0038u     /* COLLAPSED by Sony 0x0030422A (2->1); fallback ONLY when both slot fmts==0 */
#define CTX_OFF_FILE_FMT     0x003Cu
#define CTX_OFF_DRIVE_SPEED  0x0054u
#define CTX_OFF_SEQ_ID       0x0208u
#define CTX_OFF_CAP_MODE     0x0210u
#define CTX_OFF_SENSOR_MODE  0x0694u
#define CTX_OFF_IS_APSC      0x0908u
#define CTX_OFF_BOL_MODE     0x0B60u
#define CTX_OFF_SPECIAL_SUB  0x0B64u
#define CTX_OFF_SHUTTER_MODE 0x1408u
#define CTX_OFF_SLOT1_FMT    0x53E8u     /* u32: Slot 1 stream fmt (0=none, 1=JPEG, 2=RAW, 4=HEIF; copied @ 0x00A03222) */
#define CTX_OFF_SLOT1_RAW    0x53EDu     /* u8:  Slot 1 uncollapsed uc_StillRawFormat (0=cRAW, 1=Uncomp, 2=LLC, 3=none) */
#define CTX_OFF_SLOT2_FMT    0x53F0u     /* u32: Slot 2 stream fmt (0=none, 1=JPEG, 2=RAW, 4=HEIF; copied @ 0x00A03248) */
#define CTX_OFF_SLOT2_RAW    0x53F5u     /* u8:  Slot 2 uncollapsed uc_StillRawFormat (0=cRAW, 1=Uncomp, 2=LLC, 3=none) */
#define CTX_OFF_BUF13_HANDLE 0x5484u
#define CTX_OFF_BURST_ID     0x5550u
#define CTX_OFF_BRACKET_TMR  0x5554u
#define CTX_OFF_MULTI_FRAME  0x555Cu
#define CTX_OFF_BOL_STATE_595C 0x595Cu

/* SyncTask settings struct (LiroSeq, r0 at 0x00445F18 & 0x00449776 -> 0x0046ED4C) verified offsets */
#define SYNC_OFF_FILE_FMT    0x00B8u     /* stl_file_fmt (slot1_fmt | slot2_fmt: 1=JPEG, 2=RAW, 3=RAW+J, 4=HEIF, 6=RAW+H) */
#define SYNC_OFF_RAW_SUB     0x00BCu     /* COLLAPSED by Sony 0x0030422A (2->1); fallback ONLY when both slot fmts==0 */
#define SYNC_OFF_SLOT1_FMT   0x00C8u     /* u32: Slot 1 stream fmt (0=none, 1=JPEG, 2=RAW, 4=HEIF) */
#define SYNC_OFF_SLOT1_RAW   0x00D3u     /* u8:  Slot 1 uncollapsed uc_StillRawFormat (0=cRAW, 1=Uncomp, 2=LLC, 3=none) */
#define SYNC_OFF_SLOT2_FMT   0x00D8u     /* u32: Slot 2 stream fmt (0=none, 1=JPEG, 2=RAW, 4=HEIF) */
#define SYNC_OFF_SLOT2_RAW   0x00E3u     /* u8:  Slot 2 uncollapsed uc_StillRawFormat (0=cRAW, 1=Uncomp, 2=LLC, 3=none) */
#define SYNC_OFF_BRACKET_TMR 0x00E8u     /* bracket/timer (0=normal continuous) */
#define SYNC_OFF_DRIVE_SPEED 0x00F0u     /* drive_speed (0=Hi, 1=Mid, 2=Lo, 3=Hi+) */
#define SYNC_OFF_CAP_MODE    0x00FCu     /* cap_mode (1=Continuous) */

/* IMX710 still sensor modes resolved by SelectStillSensorMode (0x0041DEA0 -> [ctx+0x694]) & SyncTask (0x0046ED4C).
 * Inside 0x007727da (EC_CaptureRaw_CalcExpose.cpp), real 0x00348EA5 ECDrvParam operates in div=2 pair units
 * ([ec+0x44] == 2, [ec+0x1A] v_step == 2) and multiplies by [ec+0x44] only at epilogue 0x007738F8:
 *   - 0xA100 (FF 12-bit):    H_time = 0x0D8F (13.5586 us Q8), VMAX = 2447 (0x098F -> *2 = 4894 = 0x131E)
 *   - 0xA130 (APS-C 12-bit): H_time = 0x0D8F (13.5586 us Q8), VMAX = 1648 (0x0670 -> *2 = 3296 = 0x0CE0)
 *   - 0xA000 (FF 14-bit):    H_time = 0x1CF2 (28.9453 us Q8), VMAX = 2447 (70.829 ms; opt-in Lossless only)
 *   - 0xA030 (APS-C 14-bit): H_time = 0x1CF2 (28.9453 us Q8), VMAX = 1648 (47.702 ms; opt-in Lossless only)
 *   - LiveView 0x5020/C100/C110: H_time = 0x09E4/0x0BAB, VMAX = 1687/472/357 -> strictly rejected! */
#define SENSOR_MODE_FF_14B     0xA000u
#define SENSOR_MODE_APSC_14B   0xA030u
#define SENSOR_MODE_FF_12B     0xA100u
#define SENSOR_MODE_APSC_12B   0xA130u
#define IMX710_FF_VMAX_DIV2    2447u   /* 0x098F (odd! *2 = 4894) */
#define IMX710_APSC_VMAX_DIV2  1648u   /* 0x0670 (even; *2 = 3296) */
#define IMX710_12B_HTIME_MIN   0x0C00u /* strictly > LV 0x09E4 / 0x0BAB */
#define IMX710_12B_HTIME_MAX   0x1000u /* strictly < 14-bit 0x1CF2 (accepts 12-bit 0x0D8F) */
#define IMX710_14B_HTIME_MIN   0x1A00u /* strictly > 12-bit 0x0D8F (accepts 14-bit 0x1CF2) */
#define IMX710_14B_HTIME_MAX   0x2000u
#define IMX710_SHORTV_MIN_SHR  16u     /* 16 pairs = 32 lines (217 us 12b / 463 us 14b >= 0x007BFFD4 15/7 pairs) */
/* Live telemetry showed 4:4015 -> 4:4016 SGC1 kick completion
 * takes 3.055..3.460 ms steady (n=81) and 3.662 ms post-159ms-pause worst-case (n=9):
 *   - FF 12-bit (0xA100, 0x0D8F):    360 -> 361 pairs = 4.895 ms (+1.233 ms > worst SGC1; 20.0 fps untouched!)
 *   - APS-C 12-bit (0xA130, 0x0D8F): 312 pairs = 4.230 ms (+0.770 ms > max steady, +0.568 ms > max post-pause;
 *                                    even parity (1648-312)%2==0; combined w/ Hook 11 -> true 30.0-30.4 fps!)
 *   - 14-bit Lossless (0x1CF2):      170 pairs = 4.921 ms APS-C / 171 pairs = 4.950 ms FF (+1.26 ms > SGC1!) */
#define IMX710_SHORTV_VFLOOR      360u /* FF 12-bit floor: 4.90 ms (0 SGC1 band, unchanged!) */
#define IMX710_SHORTV_VFLOOR_APSC 312u /* APS-C 12-bit floor: 4.23 ms (624 phys lines, +0.57/+0.77 ms SGC1 margin) */
#define IMX710_SHORTV_VFLOOR_14B  170u /* 14-bit floor: 4.92 ms APS-C / 4.95 ms FF (0 SGC1 band!) */

/* Stock Sony A7M4 drive_speed enum at [ctx + 0x54] (verified via TBB @ 0x00415EE6 & 0x00416008) */
#define DRIVE_SPEED_HI         0u /* 8 fps, native BOL2G AsyncLV (ctx->0xb60 == 3, 1x LV frame) */
#define DRIVE_SPEED_MID        1u /* 6 fps, native BOL2G AsyncLV (ctx->0xb60 == 3, 3x LV frames) */
#define DRIVE_SPEED_LO         2u /* 3 fps */
#define DRIVE_SPEED_HI_PLUS    3u /* 10 fps, native AfterView (ctx->0xb60 == 0, no LV switch) */

/* Return address check for shared DoubleEncode bridge (0x004050CA Stage_MainEnc vs 0x004053F8 BufferLock) */
#define MAINENC_DE_RET_VA      0x004050CEu

typedef struct {
    u32 magic;              /* 0x00: HSB_CP_MAGIC ('HSB1') once initialized */
    u8  mode;               /* 0x04: HSB_MODE_* (0=OFF, 1=HIGH_SPEED [Hi+], 2=BOL2G_FAST [Hi+ & Hi]) */
    u8  flags;              /* 0x05: HSB_FLAG_* (bit0=RAW+JPG, bit1=KEEP_VMAX_FLOOR) */
    u16 ff_interval_ms;     /* 0x06: default 50 (20 fps) */
    u16 apsc_interval_ms;   /* 0x08: default 33 (30 fps) */
    u8  last_is_apsc;       /* 0x0A: last active burst crop flag (0=FF, 1=APS-C) */
    u8  last_raw_fmt;       /* 0x0B: last active ctx->0x3c (1=JPEG, 2=RAW, 3=RAW+JPEG) */
    u16 req_count;          /* 0x0C: CMD 0x4000 'HSB1' requests handled */
    u8  last_op;            /* 0x0E: last CMD 0x4000 opcode */
    u8  last_interval_ms;   /* 0x0F: last returned interval_ms (before stock -1) */
    u32 last_val;           /* 0x10: last CMD 0x4000 reply value */
    u16 interval_hits;      /* 0x14: Hook 3 CalcIntervalTime overrides */
    u16 hi_bol2g_hits;      /* 0x16: count of Hi (BOL2G AsyncLV) accelerated hits in mode 2 */
    u16 short_v_calls;      /* 0x18: Hook 8 non-probe ([ec+0x7B]==0) invocations while HSB active */
    u16 last_v_exp_in;      /* 0x1A: last physical stock V_exp (= stock_v * div) seen by Hook 8 */
    u16 last_vmax_seen;     /* 0x1C: last internal [ec+0x04] VMAX seen by Hook 8 */
    u16 last_h_time_q8;     /* 0x1E: last internal [ec+0x00] H_time Q8 seen by Hook 8 */
    u8  last_ec_flags;      /* 0x20: bit0=6A, bit1=6B, bit2=(74==1), bit3=(exp3), bits[7:4]=(div&0xF) */
    u8  short_v_skip_mask;  /* 0x21: sticky HSB_SKIP_* bitmask */
    u16 capinit_armed_hits; /* 0x22: Hook 8a (0x0041062A) Shot 2..N armed count */
    u32 reject_count;       /* 0x24: count of non-eligible Hook 3 calls while HSB active (fixed ABI) */
    /* --- 0x28..0x3F: fixed 64-byte ABI layout --- */
    u32 last_burst_id;      /* 0x28: [ctx+0x5550] burst session ExpID of last eligible CapInit */
    u16 last_seq_id;        /* 0x2C: [ctx+0x0208] 0-based burst frame index of last eligible CapInit */
    u16 last_sensor_mode;   /* 0x2E: [ctx+0x0694] 0xA100 or 0xA130 */
    u8  last_valid;         /* 0x30: 1 if previous CapInit shot was HSB-eligible */
    u8  short_v_armed;      /* 0x31: 1 ONLY inside 0x0041062A -> 0x0041F0AC on Shot 2..N AfterView! */
    u8  nce_bypass_vd;      /* 0x32: 1 armed by Hook 4 (AfterView) -> Hook 5 skips +20/+16.7 ms VD extend */
    u8  lock_sync;          /* 0x33: Fix B2 atomic flags (BIT0=400K_HELD, BIT1=PULSE80_MISSED) */
    u16 short_v_hits;       /* 0x34: Hook 8 Short-V / VMAX-trim hit count */
    u16 nce_margin_hits;    /* 0x36: Hook 4 NextCapExclusion_Start margin trim hit count */
    u16 vd_bypass_hits;     /* 0x38: Hook 5 Timer 3 +20ms VD extend bypass hit count */
    u16 de_skip_hits;       /* 0x3A: Hook 6 DoubleEncode skip at BufferLock hit count */
    u16 bwlimit_hits;       /* 0x3C: Hook 7 SetBWLimit OFF hit count */
    u16 last_v_exp_lines;   /* 0x3E: last physical V_exp (= new_v * div) written by Hook 8 */
} hsb_cp_state_t;

typedef struct {
    u16 prealloc_sleep_hits; /* 0x00117EB8: Fix B1 OS_Sleep(50->2) replacements */
    u16 lock80_recover_hits; /* 0x00117EBA: Fix B2 0x80 missed-pulse recoveries on OFF(0x400000) */
} hsb_b_telem_t;

_Static_assert(sizeof(hsb_cp_state_t) == 64u, "hsb_cp_state_t must be exactly 64 B");
_Static_assert(__builtin_offsetof(hsb_cp_state_t, reject_count) == 0x24u, "reject_count offset ABI");
_Static_assert(__builtin_offsetof(hsb_cp_state_t, short_v_armed) == 0x31u, "short_v_armed offset ABI");
_Static_assert(__builtin_offsetof(hsb_cp_state_t, lock_sync) == 0x33u, "lock_sync offset ABI");
_Static_assert(sizeof(hsb_cp_state_t) <= (0x00117F00u - HSB_STATE_ADDR),
               "hsb_cp_state_t must fit strictly inside 0x00117EC0..0x00117F00");
_Static_assert(sizeof(hsb_b_telem_t) == 4u && (HSB_B_TELEM_ADDR + sizeof(hsb_b_telem_t)) <= HSB_STATE_ADDR,
               "hsb_b_telem_t must fit strictly inside 0x00117EB8..0x00117EC0");

typedef u32  (*cp_ipc_chan_fn)(const void *req);
typedef void (*cp_ipc_reply_fn)(const void *rep, u32 len, u32 chan);
typedef void (*cp_rellock_fn)(u32 mask);
typedef u32  (*cp_is_rellocked_fn)(u32 mask);
typedef u32  (*cp_s2_active_fn)(const void *arbiter);
typedef void (*cp_void_fn)(void);

static inline hsb_cp_state_t *hsb_state(void) {
    return (hsb_cp_state_t *)(uintptr_t)HSB_STATE_ADDR;
}

static inline hsb_b_telem_t *hsb_b_telem(void) {
    return (hsb_b_telem_t *)(uintptr_t)HSB_B_TELEM_ADDR;
}

static inline void hsb_lsync_store(volatile u8 *p, u8 val) {
    __asm__ volatile ("dmb sy" ::: "memory");
    *p = val;
    __asm__ volatile ("dmb sy" ::: "memory");
}

static inline u8 hsb_lsync_or(volatile u8 *p, u8 mask) {
    u32 old, tmp, res;
    __asm__ volatile (
        "dmb sy\n"
        "1:\n"
        "ldrexb %0, [%3]\n"
        "orr %1, %0, %4\n"
        "strexb %2, %1, [%3]\n"
        "cmp %2, #0\n"
        "bne 1b\n"
        "dmb sy\n"
        : "=&r"(old), "=&r"(tmp), "=&r"(res)
        : "r"(p), "r"((u32)mask)
        : "cc", "memory"
    );
    return (u8)old;
}

static inline u8 hsb_lsync_xchg(volatile u8 *p, u8 val) {
    u32 old, res;
    __asm__ volatile (
        "dmb sy\n"
        "1:\n"
        "ldrexb %0, [%2]\n"
        "strexb %1, %3, [%2]\n"
        "cmp %1, #0\n"
        "bne 1b\n"
        "dmb sy\n"
        : "=&r"(old), "=&r"(res)
        : "r"(p), "r"((u32)val)
        : "cc", "memory"
    );
    return (u8)old;
}

static inline u32 rd32_unaligned(const u8 *p) {
    return (u32)p[0] | ((u32)p[1] << 8) | ((u32)p[2] << 16) | ((u32)p[3] << 24);
}

static inline u32 ctx_rd32(const u8 *ctx, u32 off) {
    return *(const volatile u32 *)(ctx + off);
}

static inline u32 ctx_rd8(const u8 *ctx, u32 off) {
    return (u32)(*(const volatile u8 *)(ctx + off));
}

static inline u32 cp_boot_ready(void) {
    return (*(const volatile u32 *)(uintptr_t)CP_READY_A_ADDR == 1u &&
            *(const volatile u32 *)(uintptr_t)CP_READY_B_ADDR == 1u) ? 1u : 0u;
}

static void hsb_clear_transient_state(hsb_cp_state_t *st) {
    st->last_burst_id    = 0u;
    st->last_seq_id      = 0u;
    st->last_sensor_mode = 0u;
    st->last_valid       = 0u;
    st->short_v_armed    = 0u;
    st->nce_bypass_vd    = 0u;
    hsb_lsync_store(&st->lock_sync, 0u);
}

static void hsb_clear_telemetry(hsb_cp_state_t *st) {
    hsb_b_telem_t *bt = hsb_b_telem();
    st->interval_hits       = 0u;
    st->hi_bol2g_hits       = 0u;
    st->reject_count        = 0u;
    st->short_v_calls       = 0u;
    st->last_v_exp_in       = 0u;
    st->last_vmax_seen      = 0u;
    st->last_h_time_q8      = 0u;
    st->last_ec_flags       = 0u;
    st->short_v_skip_mask   = 0u;
    st->short_v_hits        = 0u;
    st->nce_margin_hits     = 0u;
    st->vd_bypass_hits      = 0u;
    st->de_skip_hits        = 0u;
    st->bwlimit_hits        = 0u;
    st->last_v_exp_lines    = 0u;
    st->capinit_armed_hits  = 0u;
    bt->prealloc_sleep_hits = 0u;
    bt->lock80_recover_hits = 0u;
}

static void hsb_ensure_init(void) {
    hsb_cp_state_t *st = hsb_state();
    if (st->magic == HSB_CP_MAGIC)
        return;
    st->mode             = HSB_MODE_OFF;
    st->flags            = 0u;
    st->ff_interval_ms   = HSB_FF_INTERVAL_DEFAULT_MS;
    st->apsc_interval_ms = HSB_APSC_INTERVAL_DEFAULT_MS;
    st->last_is_apsc     = 0u;
    st->last_raw_fmt     = 0u;
    st->req_count        = 0u;
    st->last_op          = 0u;
    st->last_interval_ms = 0u;
    st->last_val         = 0u;
    hsb_clear_transient_state(st);
    hsb_clear_telemetry(st);
    __asm__ volatile ("dmb sy" ::: "memory");
    st->magic            = HSB_CP_MAGIC;
}

/*
 * Resolve true uncollapsed raw_sub across BOTH media slots using Sony's exact priority from
 * CMD 0x402d helper 0x003041EA..0x00304228 (table @ 0x00304238: {1, 3, 2, 0}), intentionally
 * OMITTING Sony's 0x0030422A..0x00304230 collapse (`cmp r0,#2; it eq; moveq r0,#1`):
 *   - Priority: UNCOMP(1) [prio 3] > LLC(2) [prio 2] > COMP/cRAW(0) [prio 1] > none(3/invalid) [prio 0].
 *   - Each per-slot fmt is a single stream enum (0=none, 1=JPEG, 2=RAW, 4=HEIF; OR'd into +0x3C/+0xB8),
 *     matching Sony's exact `cmp fmt, #2` checks @ 0x003041F4/0x00304202/0x00A0EC54/0x003F2D2E.
 *     So RAW+JPEG (slotA=2, slotB=1) and RAW+HEIF (slotA=2, slotB=4) ignore the non-RAW slot's
 *     quality byte, while mixed dual-slot Uncomp(1)+Lossless(2) ALWAYS resolves to 1 (rejected!).
 *   - Fallback to collapsed [ctx+0x38] / [cfg+0xBC] ONLY when BOTH slot fmts == 0 (synthetic tests).
 */
static inline u32 hsb_raw_sub_prio(u32 v) {
    if (v == 1u) return 3u;
    if (v == 2u) return 2u;
    if (v == 0u) return 1u;
    return 0u;
}

static __attribute__((noinline)) u32 hsb_resolve_raw_sub(const u8 *base, u32 is_sync) {
    u32 s1_fmt, s1_raw, s2_fmt, s2_raw, fallback;
    if (is_sync != 0u) {
        s1_fmt   = ctx_rd32(base, SYNC_OFF_SLOT1_FMT);
        s1_raw   = ctx_rd8(base,  SYNC_OFF_SLOT1_RAW);
        s2_fmt   = ctx_rd32(base, SYNC_OFF_SLOT2_FMT);
        s2_raw   = ctx_rd8(base,  SYNC_OFF_SLOT2_RAW);
        fallback = ctx_rd32(base, SYNC_OFF_RAW_SUB);
    } else {
        s1_fmt   = ctx_rd32(base, CTX_OFF_SLOT1_FMT);
        s1_raw   = ctx_rd8(base,  CTX_OFF_SLOT1_RAW);
        s2_fmt   = ctx_rd32(base, CTX_OFF_SLOT2_FMT);
        s2_raw   = ctx_rd8(base,  CTX_OFF_SLOT2_RAW);
        fallback = ctx_rd32(base, CTX_OFF_RAW_SUB);
    }
    if (s1_fmt == 0u && s2_fmt == 0u)
        return fallback;
    u32 r1 = (s1_fmt == 2u) ? s1_raw : 3u;
    u32 r2 = (s2_fmt == 2u) ? s2_raw : 3u;
    return (hsb_raw_sub_prio(r1) > hsb_raw_sub_prio(r2)) ? r1 : r2;
}

/*
 * Master eligibility + sensor-mode gate shared across ALL post-BOL HSB hooks.
 * Enforces:
 *   - HSB active (mode 1 or 2) & CP boot ready
 *   - Non-TD Electronic Shutter (ctx+0x1408 == 1) — NEVER Mechanical/EFCS!
 *   - Continuous Shooting (ctx+0x210 == 1) & Hi+ (drive=3) [or Hi (drive=0) in mode 2]
 *   - Normal still (no bracket, multi-frame, Pixel Shift, special sub-mode)
 *   - File format:
 *       * Pure JPEG (ctx+0x3c == 1) -> ALLOWED (0xA100/0xA130 12-bit only; BIT2 never affects JPEG!)
 *       * RAW-only  (ctx+0x3c == 2) -> ALLOWED for cRAW (raw_sub==0) & Lossless S/M/L (raw_sub==2);
 *                                      Uncompressed (raw_sub==1) stays 100% stock 14-bit!
 *       * RAW+JPEG/HEIF (bit1 set)  -> ALLOWED iff HSB_FLAG_ALLOW_RAW_PLUS_JPG && (raw_sub==0 || raw_sub==2)
 *   - Sensor mode ([ctx+0x694]):
 *       * 0xA100 (FF 12-bit) or 0xA130 (APS-C 12-bit) -> ALLOWED
 *       * 0xA000 (FF 14-bit) or 0xA030 (APS-C 14-bit) -> ALLOWED ONLY iff HSB_FLAG_LOSSLESS_14BIT && raw_fmt!=1 && raw_sub==2!
 *       * Any other non-zero mode (e.g. Uncomp 0xA000/0xA030, 0xE000, 0xA001) -> STRICTLY REJECTED!
 *       * 0 (direct unit test without BOL_Decision) -> fallback to [ctx+0x908] <= 1
 */
static u32 hsb_ctx_eligible_resolve(const u8 *ctx, u32 *out_is_apsc, u32 *out_mode16, u32 *out_is_hi_bol2g) {
    if (out_is_hi_bol2g)
        *out_is_hi_bol2g = 0u;
    if (!ctx || !cp_boot_ready())
        return 0u;

    hsb_cp_state_t *st = hsb_state();
    if (st->magic != HSB_CP_MAGIC)
        return 0u;
    if (st->mode != HSB_MODE_HIGH_SPEED && st->mode != HSB_MODE_BOL2G_FAST)
        return 0u;

    /* 1. Strictly Non-TD Electronic Shutter (Silent Shooting). NEVER Mechanical/EFCS! */
    if (ctx_rd32(ctx, CTX_OFF_SHUTTER_MODE) != 1u)
        return 0u;

    /* 2. Strictly Continuous Shooting (cap_mode == 1). */
    if (ctx_rd32(ctx, CTX_OFF_CAP_MODE) != 1u)
        return 0u;

    /* 3. Drive speed gate: Hi+ (3) always; Hi (0) only in BOL2G_FAST mode; Mid/Lo always stock. */
    u32 drv = ctx_rd32(ctx, CTX_OFF_DRIVE_SPEED);
    if (drv == DRIVE_SPEED_HI_PLUS) {
        /* native AfterView Hi+ */
    } else if (drv == DRIVE_SPEED_HI && st->mode == HSB_MODE_BOL2G_FAST) {
        if (out_is_hi_bol2g)
            *out_is_hi_bol2g = 1u;
    } else {
        return 0u;
    }

    /* 4. Exclude brackets, self-timer, Pixel Shift, Multi-Frame NR, special sub-modes. */
    if (ctx_rd32(ctx, CTX_OFF_BRACKET_TMR) != 0u)
        return 0u;
    if (ctx_rd32(ctx, CTX_OFF_MULTI_FRAME) != 0u)
        return 0u;
    if (ctx_rd8(ctx, CTX_OFF_SPECIAL_SUB) != 0u)
        return 0u;

    /* 5. File format & uncollapsed raw_sub_type gate (cRAW=0, Lossless S/M/L=2, Pure JPEG; Uncomp=1 strictly stock!). */
    u32 raw_fmt = ctx_rd8(ctx, CTX_OFF_FILE_FMT);
    u32 raw_sub = 0u;
    if (raw_fmt == 1u) {
        /* Pure JPEG: ctx+0x38 (raw_sub_type) is irrelevant; sensor_mode gate strictly enforces 0xA100/0xA130! */
    } else if (raw_fmt == 2u || ((st->flags & HSB_FLAG_ALLOW_RAW_PLUS_JPG) != 0u && (raw_fmt & 2u) != 0u)) {
        raw_sub = hsb_resolve_raw_sub(ctx, 0u);
        if (raw_sub != 0u && raw_sub != 2u)
            return 0u; /* Uncompressed RAW (raw_sub==1, incl. mixed dual-slot Uncomp+Lossless) strictly stays 100% stock! */
    } else {
        return 0u;
    }

    /* 6. Authoritative IMX710 sensor-mode gate (0xA100/0xA130 12-bit; 0xA000/0xA030 strictly opt-in 14-bit Lossless). */
    u32 allow_14b_llc = ((st->flags & HSB_FLAG_LOSSLESS_14BIT) != 0u &&
                         raw_fmt != 1u &&
                         raw_sub == 2u) ? 1u : 0u;
    u32 sensor_mode = ctx_rd32(ctx, CTX_OFF_SENSOR_MODE);
    u32 is_apsc;
    u32 mode16;
    if (sensor_mode == SENSOR_MODE_FF_12B) {
        is_apsc = 0u;
        mode16  = SENSOR_MODE_FF_12B;
    } else if (sensor_mode == SENSOR_MODE_APSC_12B) {
        is_apsc = 1u;
        mode16  = SENSOR_MODE_APSC_12B;
    } else if (allow_14b_llc != 0u && sensor_mode == SENSOR_MODE_FF_14B) {
        is_apsc = 0u;
        mode16  = SENSOR_MODE_FF_14B;
    } else if (allow_14b_llc != 0u && sensor_mode == SENSOR_MODE_APSC_14B) {
        is_apsc = 1u;
        mode16  = SENSOR_MODE_APSC_14B;
    } else if (sensor_mode != 0u) {
        return 0u; /* Uncomp 14-bit or special mode -> NEVER override! */
    } else {
        u32 crop = ctx_rd32(ctx, CTX_OFF_IS_APSC);
        if (crop > 1u)
            return 0u;
        is_apsc = crop;
        mode16  = allow_14b_llc ? (is_apsc ? SENSOR_MODE_APSC_14B : SENSOR_MODE_FF_14B)
                                : (is_apsc ? SENSOR_MODE_APSC_12B : SENSOR_MODE_FF_12B);
    }

    if (out_is_apsc) *out_is_apsc = is_apsc;
    if (out_mode16)  *out_mode16  = mode16;
    return 1u;
}

static inline u32 hsb_is_multiframe_cap_mode(u32 cm) {
    return (cm == 8u || cm == 9u || cm == 0x14u || cm == 0x1Bu) ? 1u : 0u;
}

/* Binary-verified A7M4 CMD 0x4014 (0x035f9220..0x035f94c0):
 *   cap_mode == 2    : Continuous AE Bracket (w1=8)
 *   cap_mode == 0x17 : Single AE Bracket (w1=9)
 * NEVER test [LiroSeq+0xE8] / [ctx+0x5554] (burst_count_max), which is 1 on EVERY normal
 * Single Shot (cap_mode=0), Self-Timer Single (cap_mode=0), 3/5/10 on Self-Timer Cont (cap_mode=1),
 * and 3 (or 1 via fn 0x003f22a0) on WB/DRO Bracket (cap_mode=3)! */
static inline u32 hsb_is_bracket_ae(u32 cap_mode) {
    return (cap_mode == 2u || cap_mode == 0x17u) ? 1u : 0u;
}

/* ============================================================================
 * Hook 10a (inAsync): SelectStillSensorMode @ 0x0041DF5A / 0x0041DF9A
 * Promotes Lossless RAW (raw_sub == 2) to native 12-bit 0xA100/0xA130 when HSB is active
 * and HSB_FLAG_LOSSLESS_14BIT is clear. NEVER reads stale [ctx+0x694] (written later at 0x0041ECF6)!
 * ============================================================================ */
u32 hsb_select12_override(const void *ctx_ptr, u32 hw_cap_bit) {
    const u8 *ctx = (const u8 *)ctx_ptr;
    if (!ctx || hw_cap_bit != 1u || !cp_boot_ready())
        return 0u;

    /* Fast Electronic Shutter (> 1/12800 = 0x1DAA .. <= 1/25600 = 0x1EAA):
     * Auto-promote to 12-bit (0xA100/0xA130) for all Non-TD Electronic Shutter formats EXCEPT
     * Uncompressed RAW across M/S/A/P/Auto-ISO/Single/Continuous/Bracket (even when HSB is OFF).
     * Guard <= 0x1EAA rejects 0xFFFF sentinel, and hsb_is_multiframe_cap_mode + [ctx+0x555c]==0
     * match hsb_sync_promote_12bit symmetrically.
     * Alignment with SyncTask inSync (0x011E1340) prevents ImagerDriveMode unmatch when AE
     * Bracketing or rapid AE transitions straddle 1/12800 in either direction:
     *   1) shot_tv > 0x1DAA && shot_tv <= 0x1EAA (hardware necessity for > 1/12800)
     *   2) inSync (0x011E1340) already selected this crop's 12-bit mode (0xA100/0xA130)
     *      for this capture (covers slower +EV bracket shots & rapid AE darkening)
     *   3) AE Bracketing active with LiveView base Tv >= 1/1600 (0x1AAA..0x1EAA), mirroring
     *      hsb_sync_promote_12bit's bracket pre-promotion symmetrically. */
    if (ctx_rd32(ctx, CTX_OFF_SHUTTER_MODE) == 1u) {
        u32 raw_fmt   = ctx_rd8(ctx, CTX_OFF_FILE_FMT);
        u32 is_uncomp = ((raw_fmt & 2u) != 0u && hsb_resolve_raw_sub(ctx, 0u) == 1u);
        u32 cap_mode  = ctx_rd32(ctx, CTX_OFF_CAP_MODE);
        u16 shot_tv   = *(const volatile u16 *)(ctx + 0x149Au);
        if (!is_uncomp && shot_tv <= ES_FAST_TV_MAX_12B &&
            ctx_rd32(ctx, CTX_OFF_MULTI_FRAME) == 0u &&
            !hsb_is_multiframe_cap_mode(cap_mode)) {
            if (shot_tv > ES_FAST_TV_MIN_12B)
                return 1u;
            u32 want_12b = (ctx_rd32(ctx, CTX_OFF_IS_APSC) == 1u)
                               ? SENSOR_MODE_APSC_12B
                               : SENSOR_MODE_FF_12B;
            if (*(const volatile u32 *)(uintptr_t)CP_INSYNC_MODE_ADDR == want_12b)
                return 1u;
            if (hsb_is_bracket_ae(cap_mode)) {
                u16 live_tv = *(const volatile u16 *)(uintptr_t)CP_LIVE_TV_ADDR;
                if (live_tv >= ES_BRK_PROMOTE_LO && live_tv <= ES_FAST_TV_MAX_12B)
                    return 1u;
            }
        }
    }

    hsb_cp_state_t *st = hsb_state();
    if (st->magic != HSB_CP_MAGIC)
        return 0u;
    if (st->mode != HSB_MODE_HIGH_SPEED && st->mode != HSB_MODE_BOL2G_FAST)
        return 0u;
    if ((st->flags & HSB_FLAG_LOSSLESS_14BIT) != 0u)
        return 0u;

    if (ctx_rd32(ctx, CTX_OFF_SHUTTER_MODE) != 1u)
        return 0u;
    if (ctx_rd32(ctx, CTX_OFF_CAP_MODE) != 1u)
        return 0u;
    u32 drv = ctx_rd32(ctx, CTX_OFF_DRIVE_SPEED);
    if (drv != DRIVE_SPEED_HI_PLUS && !(drv == DRIVE_SPEED_HI && st->mode == HSB_MODE_BOL2G_FAST))
        return 0u;
    if (ctx_rd32(ctx, CTX_OFF_BRACKET_TMR) != 0u ||
        ctx_rd32(ctx, CTX_OFF_MULTI_FRAME) != 0u ||
        ctx_rd8(ctx, CTX_OFF_SPECIAL_SUB) != 0u)
        return 0u;

    u32 raw_fmt = ctx_rd8(ctx, CTX_OFF_FILE_FMT);
    if (raw_fmt != 2u && !((st->flags & HSB_FLAG_ALLOW_RAW_PLUS_JPG) != 0u && (raw_fmt & 2u) != 0u))
        return 0u;
    if (hsb_resolve_raw_sub(ctx, 0u) != 2u)
        return 0u; /* Only Lossless (2); cRAW (0) & JPEG (1) already handled by stock 0x00A2A91E; Uncomp (1) stays 14-bit! */
    return 1u;
}

/* Multi-Frame / Pixel Shift detector for SyncTask inSync parity with SelectStillSensorMode (0x0041decc):
 *   - LiroSeq cap_mode [cfg+0xFC] in {8, 9, 0x14, 0x1B} (MFNR/HDR/PixelShift, symmetric w/ inAsync)
 *   - Live [0x011C1F78] != 0 (sole source copied to [ctx+0x555c] @ 0x003f0e1e, matching 0x0041decc)
 * NOTE: NEVER gate on LiroSeq +0x174 (SET_AUTO_REVIEW_TIME), +0x144 (SET_TRINITY_MODE),
 * or +0x148 (SET_INTERVAL_REC), which would desync inSync from inAsync on normal shots! */
static u32 hsb_sync_is_multiframe(const u8 *cfg) {
    if (hsb_is_multiframe_cap_mode(ctx_rd32(cfg, SYNC_OFF_CAP_MODE)))
        return 1u;
    if (*(const volatile u32 *)(uintptr_t)0x011C1F78u != 0u)
        return 1u;
    return 0u;
}

/* ============================================================================
 * Hook 10b (inSync): SyncTask 0x0046ED4C @ 0x00445F18 & 0x00449776
 * Mirrors Hook 10a with exact parity on sync_cfg (orig_r0) so 0x0041DFEC inSync == inAsync!
 * ============================================================================ */
u32 hsb_sync_promote_12bit(u32 stock_mode, const void *sync_cfg_ptr, u32 is_apsc, u32 shutter_mode) {
    if (stock_mode != SENSOR_MODE_FF_14B && stock_mode != SENSOR_MODE_APSC_14B)
        return stock_mode;
    const u8 *cfg = (const u8 *)sync_cfg_ptr;
    if (!cfg || shutter_mode != 1u || !cp_boot_ready())
        return stock_mode;

    /* Fast Electronic Shutter (> 1/12800 = 0x1DAA .. <= 1/25600 = 0x1EAA):
     * SyncTask inSync parity with inAsync (guards 0xFFFF sentinel & Multi-Frame / Pixel Shift!).
     * Under AE Bracketing, pre-promote to 12-bit when LiveView base Tv is within 3.0 EV of
     * 1/12800 (0x1AAA..0x1EAA) so faster -EV bracket shots never hit ImagerDriveMode unmatch
     * while slower HDR brackets (<= 1/1250) and uninitialized live_tv==0 stay 14-bit. */
    {
        u32 raw_fmt   = ctx_rd32(cfg, SYNC_OFF_FILE_FMT);
        u32 is_uncomp = ((raw_fmt & 2u) != 0u && hsb_resolve_raw_sub(cfg, 1u) == 1u);
        u32 cap_mode  = ctx_rd32(cfg, SYNC_OFF_CAP_MODE);
        u16 live_tv   = *(const volatile u16 *)(uintptr_t)CP_LIVE_TV_ADDR;
        u32 need_12b  = (live_tv > ES_FAST_TV_MIN_12B && live_tv <= ES_FAST_TV_MAX_12B) ||
                        (hsb_is_bracket_ae(cap_mode) &&
                         live_tv >= ES_BRK_PROMOTE_LO && live_tv <= ES_FAST_TV_MAX_12B);
        if (!is_uncomp && need_12b && !hsb_sync_is_multiframe(cfg)) {
            u32 cap = *(const volatile u32 *)(uintptr_t)CP_12B_CAP_ADDR;
            if (stock_mode == SENSOR_MODE_FF_14B && is_apsc == 0u && (cap & 1u) != 0u)
                return SENSOR_MODE_FF_12B;
            if (stock_mode == SENSOR_MODE_APSC_14B && is_apsc == 1u && (cap & 2u) != 0u)
                return SENSOR_MODE_APSC_12B;
        }
    }

    hsb_cp_state_t *st = hsb_state();
    if (st->magic != HSB_CP_MAGIC)
        return stock_mode;
    if (st->mode != HSB_MODE_HIGH_SPEED && st->mode != HSB_MODE_BOL2G_FAST)
        return stock_mode;
    if ((st->flags & HSB_FLAG_LOSSLESS_14BIT) != 0u)
        return stock_mode;

    if (ctx_rd32(cfg, SYNC_OFF_CAP_MODE) != 1u)
        return stock_mode;
    if (ctx_rd32(cfg, SYNC_OFF_BRACKET_TMR) != 0u)
        return stock_mode;
    u32 drv = ctx_rd32(cfg, SYNC_OFF_DRIVE_SPEED);
    if (drv != DRIVE_SPEED_HI_PLUS && !(drv == DRIVE_SPEED_HI && st->mode == HSB_MODE_BOL2G_FAST))
        return stock_mode;

    u32 raw_fmt = ctx_rd32(cfg, SYNC_OFF_FILE_FMT);
    if (raw_fmt != 2u && !((st->flags & HSB_FLAG_ALLOW_RAW_PLUS_JPG) != 0u && (raw_fmt & 2u) != 0u))
        return stock_mode;
    if (hsb_resolve_raw_sub(cfg, 1u) != 2u)
        return stock_mode;

    u32 cap = *(const volatile u32 *)(uintptr_t)CP_12B_CAP_ADDR;
    if (stock_mode == SENSOR_MODE_FF_14B && is_apsc == 0u && (cap & 1u) != 0u)
        return SENSOR_MODE_FF_12B;
    if (stock_mode == SENSOR_MODE_APSC_14B && is_apsc == 1u && (cap & 2u) != 0u)
        return SENSOR_MODE_APSC_12B;
    return stock_mode;
}

/* ============================================================================
 * Hook 8a: Stage_CaptureInit @ 0x0041062A (wraps bl 0x0041F0AC -> 0x007727DA)
 * Sole authoritative owner of short_v_armed & burst-sequence tracking!
 * ============================================================================ */
void hsb_capinit_pre(const void *ctx_ptr) {
    const u8 *ctx = (const u8 *)ctx_ptr;
    if (!cp_boot_ready())
        return;
    hsb_cp_state_t *st = hsb_state();
    if (st->magic != HSB_CP_MAGIC)
        return;

    u32 is_apsc = 0u;
    u32 mode16 = 0u;
    u32 is_hi_bol2g = 0u;
    if (!hsb_ctx_eligible_resolve(ctx, &is_apsc, &mode16, &is_hi_bol2g)) {
        st->short_v_armed    = 0u;
        st->last_valid       = 0u;
        st->last_burst_id    = 0u;
        st->last_seq_id      = 0u;
        st->last_sensor_mode = 0u;
        hsb_lsync_store(&st->lock_sync, 0u);
        return;
    }

    /* Reliable Shot 1 vs Shot 2..N burst tracking using Sony's native [ctx+0x5550] (ExpID)
     * and [ctx+0x208] (0-based SeqId; verified 0 on Shot 1 of every burst in live RBUF[13]).
     * Shot 1 ALWAYS keeps stock V_exp = VMAX + Tv for clean LV -> Still mode-switch settle!
     * BOL2G (Hi, ctx+0xb60 == 3) switches LV <-> Still every shot so NEVER arms Short-V! */
    u32 seq_id   = ctx_rd32(ctx, CTX_OFF_SEQ_ID);
    u32 burst_id = ctx_rd32(ctx, CTX_OFF_BURST_ID);
    u32 bol_mode = ctx_rd32(ctx, CTX_OFF_BOL_MODE);

    u32 is_cont_shot = (st->last_valid != 0u &&
                        seq_id > 0u &&
                        seq_id <= 0xFFFFu &&
                        burst_id == st->last_burst_id &&
                        seq_id == ((u32)st->last_seq_id + 1u) &&
                        mode16 == (u32)st->last_sensor_mode) ? 1u : 0u;

    u32 armed = (is_cont_shot != 0u && is_hi_bol2g == 0u && bol_mode == 0u) ? 1u : 0u;
    st->short_v_armed    = (u8)armed;
    st->last_burst_id    = burst_id;
    st->last_seq_id      = (u16)(seq_id & 0xFFFFu);
    st->last_sensor_mode = (u16)mode16;
    st->last_valid       = 1u;
    if (armed != 0u)
        st->capinit_armed_hits++;
}

void hsb_capinit_post(void) {
    if (!cp_boot_ready())
        return;
    hsb_cp_state_t *st = hsb_state();
    if (st->magic == HSB_CP_MAGIC)
        st->short_v_armed = 0u;
}

/* ============================================================================
 * Hook 3: CalcIntervalTime @ 0x00415EC0 (runs AFTER 0x0041062A -> hsb_capinit_post!)
 * Eligible path NEVER writes short_v_armed / burst-seq state (owned solely by Hook 8a).
 * ============================================================================ */
u32 hsb_override_interval_ms(const void *ctx_ptr) {
    const u8 *ctx = (const u8 *)ctx_ptr;
    hsb_cp_state_t *st = hsb_state();
    u32 is_apsc = 0u;
    u32 mode16 = 0u;
    u32 is_hi_bol2g = 0u;

    if (!hsb_ctx_eligible_resolve(ctx, &is_apsc, &mode16, &is_hi_bol2g)) {
        if (cp_boot_ready() && st->magic == HSB_CP_MAGIC) {
            st->short_v_armed = 0u;
            st->last_valid    = 0u;
            st->nce_bypass_vd = 0u;
            hsb_lsync_store(&st->lock_sync, 0u);
            if (st->mode != HSB_MODE_OFF)
                st->reject_count++;
        }
        return 0u;
    }

    u32 ms = is_apsc ? (u32)st->apsc_interval_ms : (u32)st->ff_interval_ms;

    /* Belt-and-suspenders hardware floor clamp (14-bit opt-in Lossless uses 82/59 ms safe floor;
     * 12-bit cRAW, Pure JPEG, and default 12-bit Lossless keep exact 50/33 ms [44/33 ms floor]!) */
    if (mode16 == SENSOR_MODE_FF_14B) {
        if (ms < HSB_FF_14B_INTERVAL_MIN_MS)
            ms = HSB_FF_14B_INTERVAL_DEFAULT_MS;
    } else if (mode16 == SENSOR_MODE_APSC_14B) {
        if (ms < HSB_APSC_14B_INTERVAL_MIN_MS)
            ms = HSB_APSC_14B_INTERVAL_DEFAULT_MS;
    } else {
        u32 floor_ms = is_apsc ? HSB_APSC_INTERVAL_MIN_MS : HSB_FF_INTERVAL_MIN_MS;
        if (ms < floor_ms)
            ms = floor_ms;
    }
    if (ms > HSB_INTERVAL_MAX_MS) ms = HSB_INTERVAL_MAX_MS;

    st->interval_hits++;
    if (is_hi_bol2g)
        st->hi_bol2g_hits++;
    st->last_is_apsc     = (u8)is_apsc;
    st->last_raw_fmt     = (u8)ctx_rd8(ctx, CTX_OFF_FILE_FMT);
    st->last_interval_ms = (u8)ms;
    return ms;
}

/* ============================================================================
 * Hook 4: NextCapExclusion_Start AfterView margin @ 0x00421092
 * ============================================================================ */
u32 hsb_nce_adjust_margin(const void *ctx_ptr, u32 margin_q8, u32 iris_q8) {
    const u8 *ctx = (const u8 *)ctx_ptr;
    u32 stock_m = (margin_q8 <= 0x0A00u) ? 0x0A00u : margin_q8;

    if (!cp_boot_ready())
        return stock_m;

    hsb_cp_state_t *st = hsb_state();
    if (st->magic != HSB_CP_MAGIC)
        return stock_m;

    /* Defense-in-depth disarm at End_Exposure (Hook 8a already disarmed at 0x0041062F). */
    st->short_v_armed = 0u;

    u32 is_hi_bol2g = 0u;
    if (!hsb_ctx_eligible_resolve(ctx, 0, 0, &is_hi_bol2g) ||
        is_hi_bol2g != 0u ||
        ctx_rd32(ctx, CTX_OFF_BOL_MODE) != 0u) {
        st->nce_bypass_vd = 0u;
        st->last_valid    = 0u;
        hsb_lsync_store(&st->lock_sync, 0u);
        return stock_m;
    }

    /* Trim stock 10.0 ms (0x0A00) padding to iris_q8 + 2.5 ms (min 4.0 ms = 0x0400 -> +3.5 ms after -0x80),
     * leaving ~0.20 ms BufLock->f02d margin while keeping full READ0 completion + 1:1 iris step safety. */
    u32 fast_m = iris_q8 + 0x0280u;
    if (fast_m < 0x0400u)
        fast_m = 0x0400u;
    if (fast_m > stock_m)
        fast_m = stock_m;

    st->nce_bypass_vd = 1u;
    st->nce_margin_hits++;
    return fast_m;
}

/* ============================================================================
 * Hook 5: NextCapExclusion Timer 3 expiry bl 0x00949204 @ 0x00420B50
 * ============================================================================ */
u32 hsb_nce_should_bypass_vd(void) {
    if (!cp_boot_ready())
        return 0u;
    hsb_cp_state_t *st = hsb_state();
    if (st->magic != HSB_CP_MAGIC || st->mode == HSB_MODE_OFF || st->nce_bypass_vd == 0u)
        return 0u;
    st->nce_bypass_vd = 0u;
    st->vd_bypass_hits++;
    return 1u;
}

/* ============================================================================
 * Hook 6: Shared DoubleEncode flag check @ 0x004053F8 (BufferLock) & 0x004050CA (Stage_MainEnc)
 * ============================================================================ */
u32 hsb_get_double_encode_flag(const void *ctx_ptr, u32 ret_lr) {
    const u8 *ctx = (const u8 *)ctx_ptr;
    u32 stock_flag = (u32)(*(const volatile u8 *)(uintptr_t)BK_DOUBLE_ENC_ADDR);
    if (!ctx || !cp_boot_ready())
        return stock_flag;

    /* Race-free & leak-free BufferLock <-> Stage_MainEnc pairing:
     *   - Stage_MainEnc (0x004050CE) strictly follows [ctx+0x5484]: if BufferLock skipped
     *     locking buffer 0x13 (handle == 0xFFFFFFFF), ALWAYS skip 2nd pass even if HSB was
     *     toggled OFF mid-shot; if BufferLock DID lock buf 0x13 (!= -1), ALWAYS return
     *     stock_flag so 0x00404C00 cleanly releases buf 0x13!
     *   - BufferLock (0x004053FC) decides once per shot based on HSB eligibility. */
    if ((ret_lr & ~1u) == MAINENC_DE_RET_VA) {
        if (ctx_rd32(ctx, CTX_OFF_BUF13_HANDLE) == 0xFFFFFFFFu)
            return 0u;
        return stock_flag;
    }

    if (hsb_ctx_eligible_resolve(ctx, 0, 0, 0)) {
        hsb_state()->de_skip_hits++;
        return 0u;
    }
    return stock_flag;
}

/* ============================================================================
 * Hook 7: SetBWLimit @ 0x003F2CD8 (native BWLimit-OFF path @ 0x003F2D67)
 * ============================================================================ */
u32 hsb_should_disable_bwlimit(const void *ctx_ptr) {
    const u8 *ctx = (const u8 *)ctx_ptr;
    if (!hsb_ctx_eligible_resolve(ctx, 0, 0, 0))
        return 0u;
    hsb_state()->bwlimit_hits++;
    return 1u;
}

/* ============================================================================
 * Hook 8b: 0x007727da Exposure V_exp / SHR Short-V @ 0x00772CBA
 * Operates in Sony's REAL IMX710 div=2 internal pair units (VMAX=2447/1648,
 * H_time=0x0D8F, [ec+0x44]=2, [ec+0x1A]=2), strictly gated on Hook 8a's
 * scoped short_v_armed == 1 AND [ec+0x7B] == 0 (actual capture, not 0x007746B0 probe).
 * ============================================================================ */
u32 hsb_adjust_exp_vlines(void *ec_ptr, u32 stock_v_lines) {
    if (!ec_ptr || !cp_boot_ready())
        return stock_v_lines;

    hsb_cp_state_t *st = hsb_state();
    if (st->magic != HSB_CP_MAGIC || st->mode == HSB_MODE_OFF)
        return stock_v_lines;

    u8 *ec = (u8 *)ec_ptr;
    u32 f7b = (u32)(*(const volatile u8 *)(ec + 0x7Bu));

    /* Inside 0x00778B18, 0x007790A8 -> 0x007746B0 calls 0x007727DA 1-2x with [ec+0x7B]==1
     * BEFORE the actual capture call at 0x007791FC ([ec+0x7B]==0). Keep range probes 100% stock! */
    if (f7b != 0u) {
        st->short_v_skip_mask |= HSB_SKIP_PROBE_7B;
        return stock_v_lines;
    }

    u32 h_time_q8 = *(const volatile u32 *)(ec + 0x00u);
    u32 vmax      = *(const volatile u32 *)(ec + 0x04u);
    u32 div_mul   = (u32)(*(const volatile u8 *)(ec + 0x44u));
    u32 f6a       = (u32)(*(const volatile u8 *)(ec + 0x6Au));
    u32 f6b       = (u32)(*(const volatile u8 *)(ec + 0x6Bu));
    u32 f74       = *(const volatile u32 *)(ec + 0x74u);
    u32 exp_state = (u32)(*(const volatile u8 *)(ec + 0xF5u));

    /* Record real capture-path diagnostic snapshot (always visible via GET_STATUS arg=6/7/8). */
    st->short_v_calls++;
    u32 phys_mul = (div_mul >= 1u && div_mul <= 4u) ? div_mul : 1u;
    u32 phys_in  = stock_v_lines * phys_mul;
    st->last_v_exp_in  = (u16)(phys_in > 0xFFFFu ? 0xFFFFu : phys_in);
    st->last_vmax_seen = (u16)(vmax & 0xFFFFu);
    st->last_h_time_q8 = (u16)(h_time_q8 & 0xFFFFu);
    st->last_ec_flags  = (u8)((f6a ? 1u : 0u) |
                              (f6b ? 2u : 0u) |
                              ((f74 == 1u) ? 4u : 0u) |
                              ((exp_state == 3u) ? 8u : 0u) |
                              ((div_mul & 0x0Fu) << 4));

    if (st->short_v_armed == 0u) {
        st->short_v_skip_mask |= HSB_SKIP_NOT_ARMED;
        return stock_v_lines;
    }

    if (f6a == 0u) {
        st->short_v_skip_mask |= HSB_SKIP_STILL_6A;
        return stock_v_lines;
    }

    /* Strictly cross-check active mode against expected VMAX, div=2, H_time band, and SGC1 v_floor:
     *   - 0xA100 FF 12-bit / 0xA130 APS-C 12-bit: H_time in [0x0C00, 0x1000), v_floor = 360 pairs (4.88/4.90 ms)
     *   - 0xA000 FF 14-bit / 0xA030 APS-C 14-bit: H_time in [0x1A00, 0x2000), v_floor = 170 pairs (4.92/4.95 ms)
     * Zero cross-admission between 12-bit and 14-bit H_time bands or LiveView (0x09E4/0x0BAB)! */
    u32 expect_vmax;
    u32 htime_min;
    u32 htime_max;
    u32 v_floor_cfg;
    if (st->last_sensor_mode == SENSOR_MODE_FF_12B) {
        expect_vmax = IMX710_FF_VMAX_DIV2;
        htime_min   = IMX710_12B_HTIME_MIN;
        htime_max   = IMX710_12B_HTIME_MAX;
        v_floor_cfg = IMX710_SHORTV_VFLOOR;
    } else if (st->last_sensor_mode == SENSOR_MODE_APSC_12B) {
        expect_vmax = IMX710_APSC_VMAX_DIV2;
        htime_min   = IMX710_12B_HTIME_MIN;
        htime_max   = IMX710_12B_HTIME_MAX;
        v_floor_cfg = IMX710_SHORTV_VFLOOR_APSC;
    } else if (st->last_sensor_mode == SENSOR_MODE_FF_14B) {
        expect_vmax = IMX710_FF_VMAX_DIV2;
        htime_min   = IMX710_14B_HTIME_MIN;
        htime_max   = IMX710_14B_HTIME_MAX;
        v_floor_cfg = IMX710_SHORTV_VFLOOR_14B;
    } else if (st->last_sensor_mode == SENSOR_MODE_APSC_14B) {
        expect_vmax = IMX710_APSC_VMAX_DIV2;
        htime_min   = IMX710_14B_HTIME_MIN;
        htime_max   = IMX710_14B_HTIME_MAX;
        v_floor_cfg = IMX710_SHORTV_VFLOOR_14B;
    } else {
        st->short_v_skip_mask |= HSB_SKIP_VMAX_MISMATCH;
        return stock_v_lines;
    }

    if (div_mul != 2u || vmax != expect_vmax) {
        st->short_v_skip_mask |= HSB_SKIP_VMAX_MISMATCH;
        return stock_v_lines;
    }

    if (h_time_q8 < htime_min || h_time_q8 >= htime_max) {
        st->short_v_skip_mask |= HSB_SKIP_HTIME_REJECT;
        return stock_v_lines;
    }

    if (exp_state == 3u) {
        st->short_v_skip_mask |= HSB_SKIP_EXP_STATE3;
        return stock_v_lines;
    }

    /* Honor IMX710 hardware min_SHR ([ec+0x92]/[ec+0x1E]), 0x007BFFD4 floor ([ec+0x1C]=15/7 pairs),
     * [ec+0x20] assert floor (0x0077ED40), and ~4.9 ms SGC1 kick completion guard (360 12b / 170 14b). */
    u32 tv_lines  = *(const volatile u32 *)(ec + 0x24u);
    u32 min_shr   = (u32)(*(const volatile u16 *)(ec + 0x92u));
    u32 min_shr1c = (u32)(*(const volatile u16 *)(ec + 0x1Cu));
    u32 min_shr1e = (u32)(*(const volatile u16 *)(ec + 0x1Eu));
    u32 min_v20   = (u32)(*(const volatile u16 *)(ec + 0x20u));
    u32 min_ofs   = *(const volatile u32 *)(ec + 0x64u);

    if (min_shr < min_shr1c) min_shr = min_shr1c;
    if (min_shr < min_shr1e) min_shr = min_shr1e;
    if (min_ofs < (vmax >> 2) && min_shr < min_ofs)
        min_shr = min_ofs;
    if (min_shr < IMX710_SHORTV_MIN_SHR)
        min_shr = IMX710_SHORTV_MIN_SHR;

    u32 new_v = tv_lines + min_shr;
    u32 v_floor = min_v20 + min_shr + 2u; /* strictly > [ec+0x20] (0x0077ED40 guard) */
    if (v_floor < v_floor_cfg)
        v_floor = v_floor_cfg;
    if (new_v < v_floor)
        new_v = v_floor;

    /* Zero-reflash runtime fallback (HSB_FLAG_KEEP_VMAX_FLOOR): keep V_exp >= VMAX (SHR = VMAX - Tv) */
    if ((st->flags & HSB_FLAG_KEEP_VMAX_FLOOR) != 0u) {
        if (new_v < vmax)
            new_v = vmax;
    }

    /* Power-of-two V_step ([ec+0x1A] = 2) alignment RELATIVE TO vmax so odd FF VMAX=2447 lands on
     * exact 2447 (*2 = 4894 = 0x131E) under KEEP_VMAX_FLOOR and (new_v - vmax) % step == 0 always! */
    u32 step = (u32)(*(const volatile u16 *)(ec + 0x1Au));
    if (step > 1u && (step & (step - 1u)) == 0u) {
        u32 mask = step - 1u;
        if (new_v >= vmax) {
            u32 rem = (new_v - vmax) & mask;
            if (rem != 0u)
                new_v += (step - rem);
        } else {
            u32 rem = (vmax - new_v) & mask;
            if (rem != 0u)
                new_v += rem;
        }
    }

    /* Never increase above stock V_exp! */
    if (new_v >= stock_v_lines) {
        st->short_v_skip_mask |= HSB_SKIP_GE_STOCK;
        return stock_v_lines;
    }

    /* Sync [ec+0x38] down to new_v when Short-V < [ec+0x38] so 0x00772DB2 (0x0077E9E4 -> 0x0077E8FC)
     * never triggers EC_ASSERT (EC_CommonFunc.cpp:0x1784) or re-clamps V_exp back up to VMAX! */
    u32 cur_min38 = *(const volatile u32 *)(ec + 0x38u);
    if (new_v < cur_min38)
        *(volatile u32 *)(ec + 0x38u) = new_v;

    st->short_v_hits++;
    u32 phys_out = new_v * div_mul;
    st->last_v_exp_lines = (u16)(phys_out > 0xFFFFu ? 0xFFFFu : phys_out);
    return new_v;
}

/* ============================================================================
 * Hook 11 (APS-C 30fps): Stage_EndRead0 OS_Sleep(1) @ 0x00A0B356
 * Skips dead 1.0..2.0 ms uITRON dly_tsk(1) ONLY on eligible APS-C AfterView Hi+
 * bursts (is_apsc == 1, bol_mode == 0, [ctx+0x595C] == 0, BIT1 fallback clear).
 * Keeps FF (is_apsc == 0), BOL2G, Mech, Uncomp, and HSB OFF 100% stock!
 * ============================================================================ */
u32 hsb_endread0_should_skip_sleep(const void *ctx_ptr) {
    const u8 *ctx = (const u8 *)ctx_ptr;
    u32 is_apsc = 0u;
    u32 is_hi_bol2g = 0u;
    if (!cp_boot_ready() || !ctx)
        return 0u;
    if (!hsb_ctx_eligible_resolve(ctx, &is_apsc, 0, &is_hi_bol2g))
        return 0u;
    if (is_apsc != 1u || is_hi_bol2g != 0u)
        return 0u;
    if (ctx_rd32(ctx, CTX_OFF_BOL_MODE) != 0u)
        return 0u;
    if (ctx_rd32(ctx, CTX_OFF_BOL_STATE_595C) != 0u)
        return 0u;
    if ((hsb_state()->flags & HSB_FLAG_KEEP_VMAX_FLOOR) != 0u)
        return 0u;
    return 1u;
}

/* ============================================================================
 * Fix B1: PreAlloc DMM miss sleep @ 0x003F3EAA (OS_Sleep(50) -> OS_Sleep(2))
 * Active ONLY during an eligible HSB burst (mode != OFF && last_valid != 0).
 * ============================================================================ */
u32 hsb_prealloc_sleep_ms(u32 stock_ms) {
    if (!cp_boot_ready())
        return stock_ms;
    hsb_cp_state_t *st = hsb_state();
    if (st->magic != HSB_CP_MAGIC || st->mode == HSB_MODE_OFF || st->last_valid == 0u)
        return stock_ms;
    hsb_b_telem()->prealloc_sleep_hits++;
    return HSB_PREALLOC_SLEEP_MS;
}

/* ============================================================================
 * Fix B2: Race-free ReleaseLock(0x80) missed-pulse recovery on OFF(0x00400000)
 *
 * Hardware timing constraint:
 *   When PreAlloc/BufferLock holds ReleaseLock(0x00400000) across 0x003F19F0..F6's
 *   30-50 us ReleaseLock_OFF(0x80) -> ReleaseLock_ON(0x80) pulse, ReleaseManager drops
 *   the trigger while 0x00400000 is held, and once 0x00A05C96 clears 0x00400000, 0x80
 *   is already back ON, stalling the burst for +102-121 ms until 0x00A00BC0's 5-VD idle
 *   counter clears 0x80!
 *
 * Recovery protocol (strictly atomic via ARMv7 ldrexb/strexb + dmb sy):
 *   1) 0x003F374E & 0x00A0548C (ON 0x400000): record lock_sync = BIT0 (clears stale BIT1).
 *   2) 0x003F19F6 (pre ON 0x80, r4=ctx): if HSB eligible AND (BIT0 set || IsReleaseLocked(0x400000)),
 *      atomically OR BIT1 into lock_sync BEFORE stock ON(0x80) + 0x00A00BA2 run unchanged.
 *   3) 0x00A05C96 (post OFF 0x400000): atomically xchg(lock_sync, 0). Iff BIT1 was set AND
 *      HSB active (last_valid != 0) AND S2 still pressed (0x009D8040(0x01410164) != 0) AND
 *      IsReleaseLocked(0x80) != 0 AND IsReleaseLocked(0x40000) == 0:
 *      issue ReleaseLock_OFF(0x80) -> ReleaseLock_ON(0x80) -> 0x00A00BA2()!
 * ============================================================================ */
void hsb_on_lock400k_on(void) {
    if (!cp_boot_ready())
        return;
    hsb_cp_state_t *st = hsb_state();
    if (st->magic != HSB_CP_MAGIC || st->mode == HSB_MODE_OFF)
        return;
    (void)hsb_lsync_xchg(&st->lock_sync, HSB_LSYNC_400K_HELD);
}

void hsb_on_lock80_on_pre(const void *ctx_ptr) {
    const u8 *ctx = (const u8 *)ctx_ptr;
    if (!hsb_ctx_eligible_resolve(ctx, 0, 0, 0))
        return;
    hsb_cp_state_t *st = hsb_state();
    u32 held = ((*(const volatile u8 *)&st->lock_sync) & HSB_LSYNC_400K_HELD) ? 1u : 0u;
    if (!held)
        held = ((cp_is_rellocked_fn)(uintptr_t)CP_IS_RELLOCKED_FN)(0x00400000u);
    if (held != 0u)
        (void)hsb_lsync_or(&st->lock_sync, HSB_LSYNC_PULSE80_MISSED);
}

void hsb_on_lock400k_off_post(void) {
    if (!cp_boot_ready())
        return;
    hsb_cp_state_t *st = hsb_state();
    if (st->magic != HSB_CP_MAGIC || st->mode == HSB_MODE_OFF)
        return;

    u8 prev = hsb_lsync_xchg(&st->lock_sync, 0u);
    if ((prev & HSB_LSYNC_PULSE80_MISSED) == 0u || st->last_valid == 0u)
        return;

    /* Guard 1: Shutter S2 must STILL be held (prevents phantom shot on user S2 release!) */
    if (*(const volatile u32 *)(uintptr_t)(CP_S2_ARBITER_ADDR + 4u) == 0u)
        return;
    if (((cp_s2_active_fn)(uintptr_t)CP_S2_ACTIVE_FN)((const void *)(uintptr_t)CP_S2_ARBITER_ADDR) == 0u)
        return;

    /* Guard 2: 0x80 must currently be locked AND 0x40000 (active capture) must NOT be locked! */
    cp_is_rellocked_fn is_locked = (cp_is_rellocked_fn)(uintptr_t)CP_IS_RELLOCKED_FN;
    if (is_locked(0x00000080u) == 0u || is_locked(0x00040000u) != 0u)
        return;

    /* Replay the missed 0x80 pulse cleanly and re-arm Sony's 4-5 VD idle release timer */
    ((cp_rellock_fn)(uintptr_t)CP_RELLOCK_OFF_FN)(0x00000080u);
    ((cp_rellock_fn)(uintptr_t)CP_RELLOCK_ON_FN)(0x00000080u);
    ((cp_void_fn)(uintptr_t)CP_ARM_IDLE80_FN)();
    hsb_b_telem()->lock80_recover_hits++;
}

/* ============================================================================
 * CMD 0x4000 'HSB1' IPC Dispatcher (chained ahead of cdng/dcal_cmd4000_*)
 * ============================================================================ */

u32 hsb_is_req(const u8 *req) {
    if (!req || !cp_boot_ready())
        return 0u;
    return ((rd32_unaligned(req + 8u) & 0x00FFFFFFu) == HSB_IPC_TAG24 &&
            rd32_unaligned(req + 16u) == HSB_CP_MAGIC) ? 1u : 0u;
}

u32 hsb_handle_cmd4000(const u8 *req) {
    hsb_ensure_init();
    hsb_cp_state_t *st = hsb_state();
    u8  op  = req[11];
    u32 arg = rd32_unaligned(req + 12u);
    u32 seq = rd32_unaligned(req + 4u);
    u32 val = HSB_STATUS_ERR;

    st->req_count++;
    st->last_op = op;

    switch (op) {
    case HSB_OP_SET_MODE: {
        u32 mode  = arg & 0xFFu;
        u32 flags = (arg >> 8) & 0xFFu;
        if (mode <= HSB_MODE_MAX && (flags & ~HSB_FLAG_MASK) == 0u) {
            st->mode  = (u8)mode;
            st->flags = (u8)flags;
            if (mode == HSB_MODE_OFF)
                hsb_clear_transient_state(st);
            __asm__ volatile ("dmb sy" ::: "memory");
            val = HSB_STATUS_OK;
        } else {
            val = HSB_STATUS_DENY;
        }
        break;
    }
    case HSB_OP_SET_INTERVALS: {
        u32 ff_ms   = arg & 0xFFFFu;
        u32 apsc_ms = (arg >> 16) & 0xFFFFu;
        if (ff_ms >= HSB_FF_INTERVAL_MIN_MS && ff_ms <= HSB_INTERVAL_MAX_MS &&
            apsc_ms >= HSB_APSC_INTERVAL_MIN_MS && apsc_ms <= HSB_INTERVAL_MAX_MS) {
            st->ff_interval_ms   = (u16)ff_ms;
            st->apsc_interval_ms = (u16)apsc_ms;
            __asm__ volatile ("dmb sy" ::: "memory");
            val = HSB_STATUS_OK;
        } else {
            val = HSB_STATUS_DENY;
        }
        break;
    }
    case HSB_OP_GET_STATUS:
        if (arg == 0u) {
            val = ((u32)st->mode) |
                  ((u32)st->flags << 8) |
                  ((u32)st->interval_hits << 16);
        } else if (arg == 1u) {
            val = ((u32)st->ff_interval_ms) | ((u32)st->apsc_interval_ms << 16);
        } else if (arg == 2u) {
            val = ((u32)st->last_is_apsc) |
                  ((u32)st->last_raw_fmt << 8) |
                  ((u32)st->last_interval_ms << 16) |
                  (((u32)st->hi_bol2g_hits & 0xFFu) << 24);
        } else if (arg == 4u) {
            val = ((u32)st->short_v_hits) | ((u32)st->nce_margin_hits << 16);
        } else if (arg == 5u) {
            val = ((u32)(st->vd_bypass_hits & 0xFFu)) |
                  ((u32)(st->de_skip_hits & 0xFFu) << 8) |
                  ((u32)(st->bwlimit_hits & 0xFFu) << 16) |
                  ((u32)((st->last_v_exp_lines >> 4) & 0xFFu) << 24);
        } else if (arg == 6u) {
            val = ((u32)st->short_v_calls) |
                  ((u32)st->short_v_skip_mask << 16) |
                  ((u32)st->last_ec_flags << 24);
        } else if (arg == 7u) {
            val = ((u32)st->last_v_exp_in) | ((u32)st->last_v_exp_lines << 16);
        } else if (arg == 8u) {
            val = ((u32)st->last_vmax_seen) | ((u32)st->last_h_time_q8 << 16);
        } else if (arg == 9u) {
            hsb_b_telem_t *bt = hsb_b_telem();
            val = ((u32)bt->prealloc_sleep_hits) | ((u32)bt->lock80_recover_hits << 16);
        } else {
            val = st->magic;
        }
        break;
    case HSB_OP_RESET:
        st->mode             = HSB_MODE_OFF;
        st->flags            = 0u;
        st->ff_interval_ms   = HSB_FF_INTERVAL_DEFAULT_MS;
        st->apsc_interval_ms = HSB_APSC_INTERVAL_DEFAULT_MS;
        st->last_is_apsc     = 0u;
        st->last_raw_fmt     = 0u;
        st->last_interval_ms = 0u;
        hsb_clear_transient_state(st);
        hsb_clear_telemetry(st);
        __asm__ volatile ("dmb sy" ::: "memory");
        val = HSB_STATUS_OK;
        break;
    default:
        val = HSB_STATUS_ERR;
        break;
    }

    st->last_val = val;
    u32 rep[3] = { 0x40000001u, seq, val };
    u32 chan = ((cp_ipc_chan_fn)(uintptr_t)CP_IPC_CHAN_FN)(req);
    ((cp_ipc_reply_fn)(uintptr_t)CP_IPC_REPLY_FN)(rep, sizeof(rep), chan);
    return 0u;
}
