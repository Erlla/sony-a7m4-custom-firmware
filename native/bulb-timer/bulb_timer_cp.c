/*
 * Mechanical / EFCS Bulb Timer (BULB定时器, 2..900 s) CP Engine
 * for Sony ILCE-7M4 (6.02, cpapp-b.bin, ARMv7-A Thumb-2, placed in .cp_ext_stream).
 *
 * Hardware & Firmware Proof:
 *   - HW Timer ch=0 (hw_id=12, 0xf104e000, intno=0x1a9) @ exact 31,000 ticks/s (31 ticks/ms).
 *   - Strict Mechanical / EFCS gate: [r4 + 0x988] == 0 AND !es_is_elec_shutter().
 *   - Strict Bulb-mode gate at CaptureStart (0x003f079a): live shooting Tv *(u16*)0x010FC0E4
 *     in [0x0A00, 0x0B00) (covers 0x0AAA stock, 0x0AAB 1/3-stop wheel round-trip, 0x0A80 1/2-stop;
 *     strictly rejects 0x0000 uninit and ALL timed shutters >= 0x0B00 [30s..1/25600] & Movie/S&Q!).
 *   - Supports BOTH exposure paths in Stage_ExpStart:
 *       Path A (Split Bulb, [r4+0x984]==1): 0x00407674 sets r5 = sec; inline 0x00407740 nop saves [r4+0x974].
 *       Path B (Non-Split,  [r4+0x984]==0 && [r4+0x997]==1): 0x0040754a sets r1=r5=sec*31000, r2=0x00a0bd57.
 *   - Exact EXIF ExposureTime & Long Exposure NR ([r4+0x5574]==1):
 *       0x00a0baa4 post-pblTimerStop sets [r4+0x5948]=1 on normal expiry (keeps exact target ticks in [r4+0x974])
 *       vs [r4+0x5948]=0 on early abort/PowerOff (lets 0x00a0baba save live HW elapsed ticks).
 *   - IPC 0xE6 "BLBT" (16 B on AP->CP queue 0x90030001, dispatched in wfm2_cp_orient_rx_hook):
 *       [0]=0xE6, [1]=1 (ver), [2]=op (1=SET, 2=CANCEL), [3]=en (0/1),
 *       [4..7]="BLBT" (0x54424C42 LE), [8..9]=u16 sec (2..900), [10..11]=u16 flags (0),
 *       [12..15]=fnv1a32(bytes[0..11]).
 *   - Boot-zeroed RW state strictly inside 0x00117040..0x0011705F (32 B, zeroed in k60_mlut_boot_init).
 *
 * Freestanding Thumb-2 C: ZERO .data, ZERO .bss, ZERO libgcc helpers.
 */
#include <stdint.h>

#define BLBT_CP_STATE_VA        0x00117040u /* Boot-zeroed unused RW RAM 0x00117040..0x0011705F (32 B) */
#define BLBT_MAGIC              0x54424C42u /* "BLBT" little-endian */

#define BLBT_IPC_AP_QUEUE       0x80020002u
#define BLBT_IPC_TAG            0xE6u
#define BLBT_IPC_VER            1u
#define BLBT_IPC_LEN            16u
#define BLBT_OP_SET             1u
#define BLBT_OP_CANCEL          2u

#define BLBT_SEC_MIN            2u
#define BLBT_SEC_MAX            900u
#define BLBT_TICKS_PER_SEC      31000u

#define BLBT_STATE_IDLE            0u
#define BLBT_STATE_PRESS1_HOLD     1u
#define BLBT_STATE_TIMING_RELEASED 2u
#define BLBT_STATE_DONE_ABORT      3u

#define BLBT_PATH_NONE          0u
#define BLBT_PATH_SPLIT         1u
#define BLBT_PATH_NONSPLIT      2u

#define CP_READY_A_VA           0x00117F10u
#define CP_READY_B_VA           0x01565EF0u
#define CP_LIVE_TV_VA           0x010FC0E4u /* u16 live shooting Tv published by 0x007b0982 */
#define CP_OSAL_MSG_SIZE_FN     0x00ACC73Du /* u32 (const void *msg) */
#define CP_BULB_S2_OFF_CB_FN    0x00413ECDu /* void CaifCom_Cb_BulbS2Off(void) — ISR/task safe */
#define CP_BULB_S2_CLEAR_FN     0x00A06701u /* u32  BulbS2Clear(void *s2_obj) — clears [0x0142c33c] & refcnt */

/* Intermediate split callers of 0x00a0ba98 (even Thumb PCs of return addresses) */
#define BLBT_SPLIT_RET_1        0x00407862u /* bl #0xa0ba98 @ 0x0040785e -> lr 0x00407863 */
#define BLBT_SPLIT_RET_2        0x00407C2Au /* bl #0xa0ba98 @ 0x00407c26 -> lr 0x00407c2b */

extern uint32_t es_is_elec_shutter(void);

struct blbt_cp_state {
    uint32_t magic;       /* +0x00: BLBT_MAGIC ('BLBT') once configured via IPC */
    uint8_t  en;          /* +0x04: 0 = OFF (stock passthrough), 1 = ON */
    uint8_t  state;       /* +0x05: 0=IDLE, 1=PRESS1_HOLD, 2=TIMING_RELEASED, 3=DONE_ABORT */
    uint8_t  aborted;     /* +0x06: 1 if early abort (OP_CANCEL / 2nd press / PowerOff) */
    uint8_t  path;        /* +0x07: 0=none, 1=Path A Split, 2=Path B Non-Split */
    uint16_t sec;         /* +0x08: target duration in seconds (2..900) */
    uint8_t  s2_dirty;    /* +0x0A: sticky 1 while [0x0142c33c] latch may lack a trailing 0x00a06700 */
    uint8_t  pad;         /* +0x0B: reserved / alignment */
    uint32_t active_r4;   /* +0x0C: active CaptureContext r4 during light-frame Bulb exposure */
    uint32_t final_ticks; /* +0x10: last armed target/final ticks */
    uint32_t seq;         /* +0x14: monotonic update/arm sequence counter */
    uint32_t diag_rx_ok;  /* +0x18: valid 0xE6 BLBT IPC frames accepted */
    uint32_t diag_err;    /* +0x1C: rejected/malformed 0xE6 BLBT frames */
};

_Static_assert(sizeof(struct blbt_cp_state) == 32u,
               "blbt_cp_state must fit strictly inside 0x00117040..0x0011705F");

static inline struct blbt_cp_state *blbt_state(void) {
    return (struct blbt_cp_state *)(uintptr_t)BLBT_CP_STATE_VA;
}

static inline void blbt_dmb_sy(void) {
    __asm__ volatile("dmb sy" ::: "memory");
}

static inline uint32_t blbt_cp_boot_ready(void) {
    return (*(const volatile uint32_t *)(uintptr_t)CP_READY_A_VA == 1u &&
            *(const volatile uint32_t *)(uintptr_t)CP_READY_B_VA == 1u) ? 1u : 0u;
}

static uint16_t blbt_get16(const uint8_t *p) {
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t blbt_get32(const uint8_t *p) {
    return (uint32_t)p[0]
         | ((uint32_t)p[1] << 8)
         | ((uint32_t)p[2] << 16)
         | ((uint32_t)p[3] << 24);
}

/* FNV-1a-32 over wire packet header bytes [0..11] */
static uint32_t blbt_fnv1a32_12(const uint8_t *p) {
    uint32_t h = 2166136261u;
    for (uint32_t i = 0u; i < 12u; ++i) {
        h ^= (uint32_t)p[i];
        h *= 16777619u;
    }
    return h;
}

/*
 * Active Bulb-mode predicate for CaptureStart (0x003f079a):
 *   - Must be Mechanical / EFCS (!es_is_elec_shutter()).
 *   - Live shooting Tv (*(u16*)0x010FC0E4) must lie in [0x0A00, 0x0B00):
 *       0x0AAA (stock Bulb), 0x0AAB (1/3-stop wheel round-trip), 0x0A80 (1/2-stop).
 *     Strictly rejects 0x0000 (boot/uninit), ALL timed shutters >= 0x0B00 (30s..1/25600),
 *     and Movie/S&Q (>= 0x1200) so normal timed shots NEVER enter PRESS1_HOLD!
 */
static uint32_t blbt_is_bulb_mode(void) {
    if (!blbt_cp_boot_ready()) {
        return 0u;
    }
    if (es_is_elec_shutter() != 0u) {
        return 0u;
    }
    uint16_t tv = *(const volatile uint16_t *)(uintptr_t)CP_LIVE_TV_VA;
    return (tv >= 0x0A00u && tv < 0x0B00u) ? 1u : 0u;
}

static inline uint32_t blbt_is_armed_config(const struct blbt_cp_state *st) {
    return (st->magic == BLBT_MAGIC &&
            st->en == 1u &&
            st->sec >= BLBT_SEC_MIN &&
            st->sec <= BLBT_SEC_MAX) ? 1u : 0u;
}

/* Explicitly zero CP Bulb Timer RW state at cold boot (called from k60_mlut_boot_init()). */
void blbt_cp_boot_init(void) {
    volatile uint32_t *w = (volatile uint32_t *)(uintptr_t)BLBT_CP_STATE_VA;
    for (uint32_t i = 0u; i < (sizeof(struct blbt_cp_state) / 4u); ++i) {
        w[i] = 0u;
    }
    blbt_dmb_sy();
}

/*
 * Early AP->CP queue 0x90030001 intercept for 0xE6 "BLBT" (16 B).
 * Returns 1 if consumed (caller frees msg & loops via 0x00425f47), 0 to pass to stock CP.
 */
uint32_t blbt_cp_handle_rx(const uint8_t *msg, uint32_t src) {
    if (msg == 0 || src != BLBT_IPC_AP_QUEUE) {
        return 0u;
    }
    if (msg[0] != BLBT_IPC_TAG) {
        return 0u;
    }
    uint32_t sz = ((uint32_t (*)(const void *))(uintptr_t)CP_OSAL_MSG_SIZE_FN)(msg);
    if (sz != BLBT_IPC_LEN) {
        return 0u;
    }
    if (blbt_get32(msg + 4u) != BLBT_MAGIC) {
        return 0u;
    }

    struct blbt_cp_state *st = blbt_state();
    uint8_t  ver   = msg[1];
    uint8_t  op    = msg[2];
    uint8_t  en    = msg[3];
    uint16_t sec   = blbt_get16(msg + 8u);
    uint32_t f_exp = blbt_fnv1a32_12(msg);
    uint32_t f_got = blbt_get32(msg + 12u);

    if (ver != BLBT_IPC_VER || f_got != f_exp) {
        st->diag_err++;
        blbt_dmb_sy();
        return 1u;
    }

    if (op == BLBT_OP_SET) {
        if (en > 1u || (en == 1u && (sec < BLBT_SEC_MIN || sec > BLBT_SEC_MAX))) {
            st->diag_err++;
            blbt_dmb_sy();
            return 1u;
        }
        st->magic = BLBT_MAGIC;
        if (sec >= BLBT_SEC_MIN && sec <= BLBT_SEC_MAX) {
            st->sec = sec;
        }
        st->en = en;
        if (en == 0u && st->active_r4 == 0u) {
            st->state   = BLBT_STATE_IDLE;
            st->aborted = 0u;
            st->path    = BLBT_PATH_NONE;
        }
        st->seq++;
        st->diag_rx_ok++;
        blbt_dmb_sy();
        return 1u;
    }

    if (op == BLBT_OP_CANCEL) {
        st->magic = BLBT_MAGIC;
        st->seq++;
        st->diag_rx_ok++;
        if (st->state == BLBT_STATE_PRESS1_HOLD ||
            st->state == BLBT_STATE_TIMING_RELEASED ||
            st->active_r4 != 0u) {
            st->aborted = 1u;
            st->state   = BLBT_STATE_DONE_ABORT;
            blbt_dmb_sy();
            ((void (*)(void))(uintptr_t)CP_BULB_S2_OFF_CB_FN)();
        } else {
            st->aborted = 0u;
            st->state   = BLBT_STATE_IDLE;
            blbt_dmb_sy();
        }
        return 1u;
    }

    st->diag_err++;
    blbt_dmb_sy();
    return 1u;
}

/*
 * Hook 1: CapMgr::CaptureStart @ 0x003f079a (replaces bl #0xa066d6; s2_obj = 0x0142c33c).
 * Returns 0 to tail-call stock 0x00a066d6(s2_obj), or 1 to abort a duplicate 2nd CaptureStart
 * cleanly via 0x003f0ad3 (after triggering CaifCom_Cb_BulbS2Off).
 */
uint32_t blbt_on_capture_start(void *s2_obj) {
    if (!blbt_cp_boot_ready()) {
        return 0u;
    }
    struct blbt_cp_state *st = blbt_state();
    if (st->magic != BLBT_MAGIC) {
        return 0u;
    }

    /* Duplicate 2nd S2 press while a timed Bulb exposure is actively in-flight
     * (active_r4 != 0, covering BOTH CP-suppressed quick-tap [TIMING_RELEASED] AND
     * AP-suppressed >100ms release [PRESS1_HOLD], REGARDLESS of st->en in case OP_SET(en=0)
     * arrived mid-exposure): abort active Bulb immediately and discard duplicate CaptureStart!
     * Strictly requires active_r4 != 0 so a rejected/stale shot NEVER swallows a real shutter press! */
    if (st->active_r4 != 0u &&
        (st->state == BLBT_STATE_TIMING_RELEASED || st->state == BLBT_STATE_PRESS1_HOLD)) {
        st->aborted = 1u;
        st->state   = BLBT_STATE_DONE_ABORT;
        st->seq++;
        blbt_dmb_sy();
        ((void (*)(void))(uintptr_t)CP_BULB_S2_OFF_CB_FN)();
        return 1u;
    }

    /* Sticky self-healing S2 latch cleanup (runs BEFORE st->en / Bulb-mode checks on CapMgr task):
     * even if OP_SET(en=0) or idle OP_CANCEL reset state->IDLE after a suppressed-release Bulb
     * Timer shot, clear any lingering [0x0142c33c]==1 via stock 0x00a06700 BEFORE 0x00a066d6 runs! */
    if (st->s2_dirty != 0u && st->active_r4 == 0u && s2_obj != 0) {
        if (*(const volatile uint8_t *)s2_obj != 0u) {
            ((uint32_t (*)(void *))(uintptr_t)CP_BULB_S2_CLEAR_FN)(s2_obj);
        }
        st->s2_dirty = 0u;
        if (st->state == BLBT_STATE_DONE_ABORT) {
            st->state = BLBT_STATE_IDLE;
        }
        blbt_dmb_sy();
    }

    /* Arm PRESS1_HOLD strictly when Bulb Timer ON AND in Mechanical/EFCS Bulb mode (never clobber active_r4)!
     * Normal timed shutters (1/8000..30s) & Electronic Shutter NEVER enter PRESS1_HOLD. */
    if (st->active_r4 == 0u && blbt_is_armed_config(st) && blbt_is_bulb_mode()) {
        st->state       = BLBT_STATE_PRESS1_HOLD;
        st->aborted     = 0u;
        st->path        = BLBT_PATH_NONE;
        st->s2_dirty    = 1u;
        st->active_r4   = 0u;
        st->final_ticks = 0u;
        st->seq++;
        blbt_dmb_sy();
        return 0u;
    }

    if (st->active_r4 == 0u) {
        st->state   = BLBT_STATE_IDLE;
        st->aborted = 0u;
        st->path    = BLBT_PATH_NONE;
        blbt_dmb_sy();
    }
    return 0u;
}

/*
 * Hook 2: CapMgr::CaptureEnd @ 0x003f0b84 (replaces movw r1, #0x7a58).
 * Returns 1 to suppress 1st S2 release (PRESS1_HOLD -> TIMING_RELEASED, keeps [0x0142c33c]==1,
 * calls 0x009d956a(0x1000) and resumes at 0x003f0ba7); returns 0 for stock passthrough (0x003f0b89).
 */
uint32_t blbt_on_capture_end(void) {
    if (!blbt_cp_boot_ready()) {
        return 0u;
    }
    struct blbt_cp_state *st = blbt_state();
    if (st->magic != BLBT_MAGIC) {
        return 0u;
    }

    if (blbt_is_armed_config(st) &&
        st->state == BLBT_STATE_PRESS1_HOLD &&
        st->aborted == 0u) {
        st->state    = BLBT_STATE_TIMING_RELEASED;
        st->s2_dirty = 1u;
        st->seq++;
        blbt_dmb_sy();
        return 1u;
    }

    /* Passthrough (long-hold late release, 2nd-press abort release, en==0, or normal timed shot):
     * stock 0x00a06700 is about to clear [0x0142c33c]=0 -> clear s2_dirty.
     * Never clear st->aborted while active_r4 != 0! */
    st->s2_dirty = 0u;
    if (st->state == BLBT_STATE_TIMING_RELEASED) {
        st->aborted = 1u;
        st->state   = BLBT_STATE_DONE_ABORT;
    } else if (st->state == BLBT_STATE_DONE_ABORT && st->active_r4 == 0u) {
        st->state   = BLBT_STATE_IDLE;
        st->aborted = 0u;
    }
    blbt_dmb_sy();
    return 0u;
}

/*
 * Hook 3: BulbTimerSetup (Path A Split Bulb) @ 0x00407674 (replaces ldrh.w r5, [r0, #0x66]).
 * Returns target seconds in r5 when armed for a Mechanical/EFCS light frame; else stock_sec.
 */
uint32_t blbt_on_split_setup(void *cap_ctx_ptr, uint32_t stock_sec) {
    if (!blbt_cp_boot_ready() || cap_ctx_ptr == 0) {
        return stock_sec;
    }
    struct blbt_cp_state *st = blbt_state();
    if (!blbt_is_armed_config(st) || st->aborted != 0u) {
        return stock_sec;
    }

    const uint8_t *r4 = (const uint8_t *)cap_ctx_ptr;
    /* Exclude Long Exposure NR dark frame ([r4+0x5574]==1) and Electronic Shutter ([r4+0x988]!=0) */
    if (*(const volatile uint8_t *)(r4 + 0x5574u) != 0u) {
        return stock_sec;
    }
    if (*(const volatile uint32_t *)(r4 + 0x988u) != 0u || es_is_elec_shutter() != 0u) {
        return stock_sec;
    }

    st->active_r4   = (uint32_t)(uintptr_t)r4;
    st->path        = BLBT_PATH_SPLIT;
    st->final_ticks = (uint32_t)st->sec * BLBT_TICKS_PER_SEC;
    blbt_dmb_sy();
    return (uint32_t)st->sec;
}

/*
 * Hook 5: Stage_ExpStart (Path B Non-Split Bulb) @ 0x0040754a (replaces bl #0x4245b8).
 * Returns target ticks (sec * 31000) to override pblTimerStart(0, ticks, 0x00a0bd57) and saves
 * [r4 + 0x974] = ticks; returns 0 for stock passthrough (r5 = 0xFFFFFFFF, r2 = 0x0040becd).
 */
uint32_t blbt_on_nonsplit_start(void *cap_ctx_ptr) {
    if (!blbt_cp_boot_ready() || cap_ctx_ptr == 0) {
        return 0u;
    }
    struct blbt_cp_state *st = blbt_state();
    if (!blbt_is_armed_config(st) || st->aborted != 0u) {
        return 0u;
    }

    uint8_t *r4 = (uint8_t *)cap_ctx_ptr;
    /* Strictly Mechanical/EFCS light-frame Bulb: [r4+0x5574]==0, [r4+0x997]==1, [r4+0x988]==0 */
    if (*(const volatile uint8_t *)(r4 + 0x5574u) != 0u) {
        return 0u;
    }
    if (*(const volatile uint8_t *)(r4 + 0x997u) != 1u) {
        return 0u;
    }
    if (*(const volatile uint32_t *)(r4 + 0x988u) != 0u || es_is_elec_shutter() != 0u) {
        return 0u;
    }

    uint32_t ticks = (uint32_t)st->sec * BLBT_TICKS_PER_SEC;
    *(volatile uint32_t *)(r4 + 0x974u) = ticks;
    st->active_r4   = (uint32_t)(uintptr_t)r4;
    st->path        = BLBT_PATH_NONSPLIT;
    st->final_ticks = ticks;
    blbt_dmb_sy();
    return ticks;
}

/*
 * Hook 6: 0x00a0ba98 timer stop / EXIF save @ 0x00a0baa4 (runs RIGHT AFTER pblTimerStop).
 * Only acts on final light-frame stop (never on intermediate split stops 0x0040785e/0x00407c26
 * and never on LENR dark frame [r4+0x5574]==1).
 *   - Normal expiry -> sets [r4+0x5948]=1 so [r4+0x974] keeps exact target ticks.
 *   - Early abort / PowerOff -> sets [r4+0x5948]=0 so 0x00a0baba saves live HW elapsed ticks.
 */
void blbt_on_timer_stop_post(void *cap_ctx_ptr, uint32_t caller_lr) {
    if (!blbt_cp_boot_ready() || cap_ctx_ptr == 0) {
        return;
    }
    struct blbt_cp_state *st = blbt_state();
    if (st->magic != BLBT_MAGIC || st->active_r4 != (uint32_t)(uintptr_t)cap_ctx_ptr) {
        return;
    }

    uint8_t *r4 = (uint8_t *)cap_ctx_ptr;
    if (*(const volatile uint8_t *)(r4 + 0x5574u) != 0u) {
        return;
    }

    uint32_t lr_even = caller_lr & ~1u;
    if (lr_even == BLBT_SPLIT_RET_1 || lr_even == BLBT_SPLIT_RET_2) {
        return; /* Intermediate split boundary — exposure still running */
    }

    uint32_t pwr_abort   = ((*(const volatile uint32_t *)(r4 + 0x5A7Cu)) & 0x20u) ? 1u : 0u;
    uint32_t was_aborted = (st->aborted != 0u || pwr_abort != 0u) ? 1u : 0u;

    *(volatile uint8_t *)(r4 + 0x5948u) = was_aborted ? 0u : 1u;
    st->active_r4 = 0u;
    st->aborted   = 0u;
    st->state     = pwr_abort ? BLBT_STATE_IDLE : BLBT_STATE_DONE_ABORT;
    st->seq++;
    blbt_dmb_sy();
}

/*
 * Hook 7: CapMgr::CaptureStart rejection exit @ 0x003f0ad8 (replaces bl #0xa1538c).
 * Reached ONLY on CaptureStart rejection (0x003f07dc / 0x003f07f2 -> 0x003f0ad2) or on
 * duplicate 2nd-press abort (where active_r4 != 0!).
 * When active_r4 == 0, clears PRESS1_HOLD & s2_dirty so rejected shots NEVER suppress
 * CaptureEnd (0x003f0b84) or leave stale state that could affect the next shutter press!
 */
void blbt_on_capture_reject(void) {
    if (!blbt_cp_boot_ready()) {
        return;
    }
    struct blbt_cp_state *st = blbt_state();
    if (st->magic != BLBT_MAGIC || st->active_r4 != 0u || st->state != BLBT_STATE_PRESS1_HOLD) {
        return; /* Only undo freshly armed PRESS1_HOLD; never clobber 2nd-press abort under preemption! */
    }
    st->state    = BLBT_STATE_IDLE;
    st->aborted  = 0u;
    st->path     = BLBT_PATH_NONE;
    st->s2_dirty = 0u;
    st->seq++;
    blbt_dmb_sy();
}

/*
 * Hook 8: EndRawSequence post-S2RefDec @ 0x003f14e8 (runs RIGHT AFTER stock 0x003f4e00(0x0142c33c)).
 * When a Bulb Timer shot finishes (s2_dirty == 1 && active_r4 == 0), immediately invokes stock
 * 0x00a06700(0x0142c33c) so s2_on drops 1->0, refcnt drops 1->0 (firing Slot 4 ReleaseLock_OFF(0x200)
 * immediately), and BulbS2Get() (0x00432d48) returns 0 right after the shot completes!
 * Belt-and-suspenders fallback cleanup in blbt_on_capture_start() is also retained.
 */
void blbt_on_end_raw_seq_post(void *s2_obj) {
    if (!blbt_cp_boot_ready() || s2_obj == 0) {
        return;
    }
    struct blbt_cp_state *st = blbt_state();
    if (st->magic != BLBT_MAGIC) {
        return;
    }
    if (st->s2_dirty != 0u && st->active_r4 == 0u) {
        if (*(const volatile uint8_t *)s2_obj != 0u) {
            ((uint32_t (*)(void *))(uintptr_t)CP_BULB_S2_CLEAR_FN)(s2_obj);
        }
        st->s2_dirty = 0u;
        if (st->state == BLBT_STATE_DONE_ABORT) {
            st->state = BLBT_STATE_IDLE;
        }
        st->seq++;
        blbt_dmb_sy();
    }
}
