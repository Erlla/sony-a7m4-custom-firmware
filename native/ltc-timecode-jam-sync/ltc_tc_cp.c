/*
 * Read-only 0xE9 "LTCT" GET_TC IPC handler for Sony ILCE-7M4 (6.02) CP
 * (cpapp-b.bin, ARMv7-A Thumb-2, placed in .cp_ext_stream).
 *
 * Multiplexed inside existing wfm2_cp_orient_rx_hook (0x00425efa on CP QID
 * 0x90030001, +0 B in .og_cp_rx / .cp_ext_text / .og_cp_gates3, 0 new CP hooks,
 * 0 idle CPU):
 *   - Request (16 B, AP -> CP 0x90030001, src = AP dynamic tc_qid):
 *       [0]=0xE9, [1]=1 (ver), [2]=1 (OP_GET_TC_REQ), [3]=0
 *       [4..7]="LTCT" (0x5443544C LE), [8..11]=seq (u32 LE),
 *       [12..15]=fnv1a32 over [0..16) with [12..15]=0.
 *   - Reply (32 B, CP -> AP src QID, osal_set_src(rep, 0x90030001)):
 *       [0]=0xE9, [1]=1 (ver), [2]=2 (OP_GET_TC_REP), [3]=valid (0/1)
 *       [4..7]="LTCT" (0x5443544C LE), [8..11]=seq (echoed),
 *       [12..15]=fnv1a32 over [0..32) with [12..15]=0,
 *       [16]=hh, [17]=mm, [18]=ss, [19]=ff, [20]=half_step&1,
 *       [21]=s_tc_mode, [22]=sq_flag, [23]=fps_idx, [24..31]=0.
 *
 * Strictly READ-ONLY on CP TC/InfraBB RAM (0x0106b078, 0x0121fcc0, 0x0121fcc4,
 * 0x00f58100 = StateManager+8 from 0x00600428/0x0060047c).
 * Boot-zeroed diagnostic state sits strictly in 0x00117060..0x0011707F (32 B,
 * explicitly zeroed in k60_mlut_boot_init() -> ltc_tc_cp_boot_init()).
 *
 * Freestanding Thumb-2 C: ZERO .data, ZERO .bss, ZERO libgcc helpers.
 */
#include <stdint.h>

#define LTC_TC_CP_STATE_VA      0x00117060u /* Boot-zeroed RW RAM 0x00117060..0x0011707F (32 B) */

/* Disassembly-verified A7M4 6.02 CP InfraBB TC / StateManager globals (read-only!) */
#define LTC_TC_CP_LIVE_VA       0x0106B078u /* 5 x u32: hh, mm, ss, ff, half_step (0x005fd046 / 0x001bf4f0) */
#define LTC_TC_CP_MODE_VA       0x0121FCC0u /* u32 sTCMode: 1=RecRun, 2=FreeRun, 3=DF-forced (0x005fd09c) */
#define LTC_TC_CP_FPS_IDX_VA    0x0121FCC4u /* u32 fps_idx: 0/1=60p/50p, 2/3=30p/25p, 4=24p (0x005fd052) */
#define LTC_TC_CP_DF_VA         0x0121FCD0u /* u32 sDropFrame: 0=DF enabled, !=0=NDF (0x005fd0ae) */
#define LTC_TC_CP_SQ_FLAG_VA    0x00F58100u /* u32 StateManager+8 (0x00600428=0x00f580f8, 0x0060047c=[r0,#8]) */

/* Locked 0xE9 "LTCT" wire protocol constants */
#define LTC_CP_IPC_CP_QUEUE     0x90030001u
#define LTC_CP_IPC_TAG          0xE9u
#define LTC_CP_IPC_VER          1u
#define LTC_CP_IPC_MAGIC        0x5443544Cu /* "LTCT" little-endian */
#define LTC_CP_OP_GET_TC_REQ    1u
#define LTC_CP_OP_GET_TC_REP    2u
#define LTC_CP_REQ_LEN          16u
#define LTC_CP_REP_LEN          32u
#define LTC_CP_TEAR_RETRIES     4u
#define LTC_CP_SPIN_PASS_ITERS  64u  /* SMP spacing between Pass 1 & Pass 2 (>10x 0x005fd046 window) */
#define LTC_CP_SPIN_BDRY_ITERS  128u /* Extra spacing for boundary confirm (half_step==0 / HH:00:00:00) */

/* Verified A7M4 CP OSAL Thumb helpers (matching lenswb_cp.c & vfx_mlut.c) */
#define LTC_OSAL_VALLOC_VA      0x004CC3ADu /* int (u32 dst_q, void **out, u32 sz, u32 wait_flg) */
#define LTC_OSAL_SET_SRC_VA     0x00ACC4D3u /* void (void *msg, u32 src_q) */
#define LTC_OSAL_SND_MSG_VA     0x004CBCE1u /* int (u32 dst_q, void *msg) */
#define LTC_OSAL_VFREE_VA       0x004CC4A9u /* int (u32 dst_q, void *msg) */
#define LTC_OSAL_MSG_SIZE_VA    0x00ACC73Du /* u32 (const void *msg) */

struct ltc_tc_cp_state {
    uint32_t diag_rx_ok;      /* +0x00: valid 0xE9 LTCT GET_TC requests accepted */
    uint32_t diag_rep_ok;     /* +0x04: 32 B GET_TC replies sent successfully */
    uint32_t diag_err;        /* +0x08: malformed 0xE9 LTCT frames dropped */
    uint32_t diag_send_fail;  /* +0x0C: osal_valloc_wait / osal_snd_msg failures */
    uint32_t diag_tear_retry; /* +0x10: lock-free 2-pass tear-read retry count */
    uint32_t diag_invalid_tc; /* +0x14: replies emitted with valid=0 */
    uint32_t last_seq;        /* +0x18: seq of most recent valid request */
    uint32_t last_src;        /* +0x1C: AP src QID of most recent valid request */
};

_Static_assert(sizeof(struct ltc_tc_cp_state) == 32u,
               "ltc_tc_cp_state must fit strictly inside 0x00117060..0x0011707F");

static inline struct ltc_tc_cp_state *ltc_tc_state(void) {
    return (struct ltc_tc_cp_state *)(uintptr_t)LTC_TC_CP_STATE_VA;
}

static inline void ltc_dmb_sy(void) {
    __asm__ volatile("dmb sy" ::: "memory");
}

static inline uint32_t ltc_irq_save(void) {
    uint32_t cpsr;
    __asm__ volatile(
        "mrs %0, cpsr\n\t"
        "cpsid i\n\t"
        : "=r"(cpsr)
        :
        : "memory"
    );
    return cpsr;
}

static inline void ltc_irq_restore(uint32_t cpsr) {
    __asm__ volatile(
        "msr cpsr_c, %0\n\t"
        :
        : "r"(cpsr)
        : "memory"
    );
}

static void ltc_spin_delay(uint32_t iters) {
    for (uint32_t i = 0u; i < iters; ++i) {
        __asm__ volatile("nop" ::: "memory");
    }
    ltc_dmb_sy();
}

typedef struct {
    uint32_t hh;
    uint32_t mm;
    uint32_t ss;
    uint32_t ff;
    uint32_t half_step;
    uint32_t s_tc_mode;
    uint32_t fps_idx;
    uint32_t s_drop_frame;
    uint32_t sq_flag;
} ltc_tc_snapshot_t;

/* Atomically snapshot ALL 9 read-only TC & InfraBB metadata words under local IRQ mask.
 * Local IRQ mask prevents same-core ISR preemption during the 9-word load; IRQs are ALWAYS
 * restored immediately before any inter-pass SMP spacing delay so a same-core TC task cannot
 * be starved. */
static void ltc_read_snapshot(ltc_tc_snapshot_t *out) {
    const volatile uint32_t *tc = (const volatile uint32_t *)(uintptr_t)LTC_TC_CP_LIVE_VA;
    uint32_t cpsr = ltc_irq_save();
    ltc_dmb_sy();
    out->hh           = tc[0];
    out->mm           = tc[1];
    out->ss           = tc[2];
    out->ff           = tc[3];
    out->half_step    = tc[4];
    out->s_tc_mode    = *(const volatile uint32_t *)(uintptr_t)LTC_TC_CP_MODE_VA;
    out->fps_idx      = *(const volatile uint32_t *)(uintptr_t)LTC_TC_CP_FPS_IDX_VA;
    out->s_drop_frame = *(const volatile uint32_t *)(uintptr_t)LTC_TC_CP_DF_VA;
    out->sq_flag      = *(const volatile uint32_t *)(uintptr_t)LTC_TC_CP_SQ_FLAG_VA;
    ltc_dmb_sy();
    ltc_irq_restore(cpsr);
}

static uint32_t ltc_snap_eq(const ltc_tc_snapshot_t *a, const ltc_tc_snapshot_t *b) {
    return (a->hh == b->hh &&
            a->mm == b->mm &&
            a->ss == b->ss &&
            a->ff == b->ff &&
            a->half_step == b->half_step &&
            a->s_tc_mode == b->s_tc_mode &&
            a->fps_idx == b->fps_idx &&
            a->s_drop_frame == b->s_drop_frame &&
            a->sq_flag == b->sq_flag) ? 1u : 0u;
}

/* Exact fps_idx-specific ff upper bound matching stock 0x00bb6d1c = {29, 24, 29, 24} + 23. */
static uint32_t ltc_max_ff_for_fps(uint32_t fps_idx) {
    if (fps_idx == 0u || fps_idx == 2u) return 30u; /* 60p / 30p: 0..29 */
    if (fps_idx == 1u || fps_idx == 3u) return 25u; /* 50p / 25p: 0..24 */
    if (fps_idx == 4u)                  return 24u; /* 24p:       0..23 */
    return 0u;
}

/* Detect stock 0x005fd3aa..0x005fd3e2 illegal DF non-10th-minute intermediate state (HH:MM:00:00/01).
 * Matches stock 0x005fd09c..0x005fd0c0 DF predicate: (fps_idx in {0, 2}) && (sTCMode==3 || sDropFrame==0).
 * Uses shift/sub loop instead of % to guarantee ZERO libgcc __aeabi_uidivmod helpers. */
static uint32_t ltc_is_illegal_df_torn(const ltc_tc_snapshot_t *s) {
    if ((s->fps_idx != 0u && s->fps_idx != 2u) || s->ss != 0u || s->ff >= 2u || s->mm >= 60u) {
        return 0u;
    }
    if (s->s_tc_mode != 3u && s->s_drop_frame != 0u) {
        return 0u;
    }
    uint32_t m10 = s->mm;
    while (m10 >= 10u) {
        m10 -= 10u;
    }
    return (m10 != 0u) ? 1u : 0u;
}

/* Valid-looking intermediate states exposed by stock 0x005fd046..0x005fd3fa:
 *   - 50p/60p even field (0x005fd07c clears half_step=0 12+ insns before 0x005fd38a ff++)
 *   - Hour / midnight rollover (0x005fd3aa stores ff=0,ss=0,mm=0 6 insns before 0x005fd3f8 hh++) */
static uint32_t ltc_is_boundary_risk(const ltc_tc_snapshot_t *s) {
    if (s->fps_idx <= 1u && s->half_step == 0u) {
        return 1u;
    }
    if (s->mm == 0u && s->ss == 0u && s->ff == 0u) {
        return 1u;
    }
    return 0u;
}

static uint32_t ltc_get32(const uint8_t *p) {
    return (uint32_t)p[0]
         | ((uint32_t)p[1] << 8)
         | ((uint32_t)p[2] << 16)
         | ((uint32_t)p[3] << 24);
}

static void ltc_put32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

/* FNV-1a-32 over bytes[0..n) with bytes[12..15] treated as 0 */
static uint32_t ltc_wire_fnv1a(const uint8_t *p, uint32_t n) {
    uint32_t h = 0x811C9DC5u;
    for (uint32_t i = 0u; i < n; ++i) {
        uint8_t b = (i >= 12u && i < 16u) ? 0u : p[i];
        h ^= (uint32_t)b;
        h *= 0x01000193u;
    }
    return h;
}

/* Explicitly zero CP LTC GET_TC diagnostic RW state at cold boot (called from k60_mlut_boot_init()). */
void ltc_tc_cp_boot_init(void) {
    volatile uint32_t *w = (volatile uint32_t *)(uintptr_t)LTC_TC_CP_STATE_VA;
    for (uint32_t i = 0u; i < (sizeof(struct ltc_tc_cp_state) / 4u); ++i) {
        w[i] = 0u;
    }
    ltc_dmb_sy();
}

/*
 * CP queue 0x90030001 early AP->CP 0xE9 ("LTCT") read-only GET_TC handler
 * (multiplexed in wfm2_cp_orient_rx_hook @ 0x00425efa).
 * Returns 1 if consumed (caller branches to native free-msg @ 0x00425f47), 0 to pass through.
 */
uint32_t ltc_tc_cp_handle_rx(const uint8_t *msg, uint32_t src) {
    /* Require valid cross-CPU AP QID matching CP OSAL rules (0x004cc3d0 / 0x004cbcf0):
     * bit31==1, bits[30:28]!=1 (not CP 0x9xxxxxxx), bit15==0, bits[14:0]!=0. */
    if (msg == 0 || src == 0u ||
        (src & 0x80000000u) == 0u ||
        (src & 0x70000000u) == 0x10000000u ||
        (src & 0x7fffu) == 0u ||
        (src & 0x8000u) != 0u) {
        return 0u;
    }
    if (msg[0] != LTC_CP_IPC_TAG) {
        return 0u;
    }

    typedef uint32_t (*fn_msg_size_t)(const void *);
    uint32_t n = ((fn_msg_size_t)(uintptr_t)LTC_OSAL_MSG_SIZE_VA)(msg);
    if (n < 8u || ltc_get32(msg + 4u) != LTC_CP_IPC_MAGIC) {
        return 0u;
    }

    struct ltc_tc_cp_state *st = ltc_tc_state();
    if (n != LTC_CP_REQ_LEN ||
        msg[1] != LTC_CP_IPC_VER ||
        msg[2] != LTC_CP_OP_GET_TC_REQ ||
        ltc_get32(msg + 12u) != ltc_wire_fnv1a(msg, LTC_CP_REQ_LEN)) {
        st->diag_err++;
        ltc_dmb_sy();
        return 1u;
    }

    uint32_t seq = ltc_get32(msg + 8u);
    st->diag_rx_ok++;
    st->last_seq = seq;
    st->last_src = src;

    /* Hardened lock-free multi-pass tear-free read of live binary TC (0x0106b078..0x0106b088)
     * AND metadata (sTCMode / fps_idx / sDropFrame / sq_flag) inside the same retry loop:
     *   - Each snapshot is locally IRQ-masked (~15 ns) and immediately unmasked before spacing.
     *   - Inter-pass SMP spacing spans >10x stock 0x005fd046..0x005fd3fa's ~15-insn write window.
     *   - Illegal DF non-10th-minute states (HH:MM:00:00/01) trigger explicit retry instead of
     *     returning torn DF TC.
     *   - High-risk boundary states (50p/60p half_step==0 or hour/midnight HH:00:00:00) require
     *     an extra delayed confirmation pass so cross-core torn writes cannot pass twice unchanged. */
    ltc_tc_snapshot_t a;
    ltc_read_snapshot(&a);

    uint32_t matched = 0u;
    for (uint32_t attempt = 0u; attempt < LTC_CP_TEAR_RETRIES; ++attempt) {
        ltc_spin_delay(LTC_CP_SPIN_PASS_ITERS);
        ltc_tc_snapshot_t b;
        ltc_read_snapshot(&b);
        if (!ltc_snap_eq(&a, &b)) {
            a = b;
            st->diag_tear_retry++;
            continue;
        }
        if (ltc_is_illegal_df_torn(&a)) {
            st->diag_tear_retry++;
            ltc_spin_delay(LTC_CP_SPIN_BDRY_ITERS);
            ltc_read_snapshot(&a);
            continue;
        }
        if (ltc_is_boundary_risk(&a)) {
            ltc_spin_delay(LTC_CP_SPIN_BDRY_ITERS);
            ltc_tc_snapshot_t c;
            ltc_read_snapshot(&c);
            if (!ltc_snap_eq(&a, &c)) {
                a = c;
                st->diag_tear_retry++;
                continue;
            }
        }
        matched = 1u;
        break;
    }

    uint32_t max_ff = ltc_max_ff_for_fps(a.fps_idx);
    uint8_t valid = (matched != 0u &&
                     max_ff != 0u &&
                     a.hh < 24u &&
                     a.mm < 60u &&
                     a.ss < 60u &&
                     a.ff < max_ff &&
                     a.half_step <= 1u &&
                     !ltc_is_illegal_df_torn(&a)) ? 1u : 0u;
    if (valid == 0u) {
        st->diag_invalid_tc++;
    }

    typedef int32_t (*fn_valloc_t)(uint32_t, void **, uint32_t, uint32_t);
    typedef void    (*fn_set_src_t)(void *, uint32_t);
    typedef int32_t (*fn_snd_msg_t)(uint32_t, void *);
    typedef int32_t (*fn_vfree_t)(uint32_t, void *);

    void *allocation = 0;
    if (((fn_valloc_t)(uintptr_t)LTC_OSAL_VALLOC_VA)(
            src, &allocation, LTC_CP_REP_LEN, 0u) != 0 ||
        allocation == 0) {
        st->diag_send_fail++;
        ltc_dmb_sy();
        return 1u;
    }

    uint8_t *rep = (uint8_t *)allocation;
    ((fn_set_src_t)(uintptr_t)LTC_OSAL_SET_SRC_VA)(rep, LTC_CP_IPC_CP_QUEUE);
    for (uint32_t i = 0u; i < LTC_CP_REP_LEN; ++i) {
        rep[i] = 0u;
    }
    rep[0] = LTC_CP_IPC_TAG;
    rep[1] = LTC_CP_IPC_VER;
    rep[2] = LTC_CP_OP_GET_TC_REP;
    rep[3] = valid;
    ltc_put32(rep + 4u, LTC_CP_IPC_MAGIC);
    ltc_put32(rep + 8u, seq);
    if (valid != 0u) {
        rep[16] = (uint8_t)a.hh;
        rep[17] = (uint8_t)a.mm;
        rep[18] = (uint8_t)a.ss;
        rep[19] = (uint8_t)a.ff;
        rep[20] = (uint8_t)(a.half_step & 1u);
    }
    rep[21] = (uint8_t)a.s_tc_mode;
    rep[22] = (uint8_t)a.sq_flag;
    rep[23] = (uint8_t)a.fps_idx;
    ltc_put32(rep + 12u, ltc_wire_fnv1a(rep, LTC_CP_REP_LEN));

    if (((fn_snd_msg_t)(uintptr_t)LTC_OSAL_SND_MSG_VA)(src, rep) != 0) {
        (void)((fn_vfree_t)(uintptr_t)LTC_OSAL_VFREE_VA)(src, rep);
        st->diag_send_fail++;
        ltc_dmb_sy();
        return 1u;
    }

    st->diag_rep_ok++;
    ltc_dmb_sy();
    return 1u;
}
