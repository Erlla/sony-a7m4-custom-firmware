/*
 * Per-lens 2-channel (R_Q8, B_Q8) optical-transmittance WB compensation (副厂矫正 / lenswb)
 * for Sony ILCE-7M4 (6.02) CP (cpapp-b.bin, ARMv7-A Thumb-2, placed in .cp_ext_stream).
 *
 * Ported from Hearts-Ace/sony-a7r5-custom-firmware onto A7M4 verified VAs:
 * - Exit hook at 0x00982cf0 (strh r0, [r4]; pop {r4, r5, r7, pc}) via 8 B bridge in
 * permanent-RX .og_cp_gates3 -> lenswb_cp_wb_tramp -> lenswb_cp_on_lens_wb(out_r, out_b).
 * - Purely lock-free read-only fast path enforcing verified A7M4 AWB BK4 PRM 0x01229218
 * bounds (+0xd10 = 304 max excl, +0xd12 = 208 min excl -> legal range 209..303).
 * - OSAL IPC (tag 0xE7, magic "LWBC", FNV-1a-32 at [12..15] with [12..15]=0) multiplexed
 * inside wfm2_cp_orient_rx_hook (0x00425efa, 0 extra bridge bytes in .cp_ext_text):
 * op=1 LENS_NOTIFY (CP->AP, 80 B): [3]=has_lens, [8..11]=crc32, [16..79]=name[64]
 * op=2 SET_WB (AP->CP, 24 B): [3]=active, [8..11]=crc32, [16..17]=r_q8, [18..19]=b_q8
 * op=3 QUERY_LENS (AP->CP, 16 B): [3]=force
 * - Boot-zeroed RW state in 0x00117020..0x0011703F (32 B, explicitly zeroed in
 * k60_mlut_boot_init -> lenswb_cp_boot_init).
 *
 * Freestanding Thumb-2 C: ZERO .data, ZERO .bss, ZERO libgcc helpers.
 */
#include <stdint.h>

#define LENSWB_CP_STATE_VA       0x00117020u /* Boot-zeroed unused RW RAM 0x00117020..0x0011703F (32 B) */

/* Disassembly-verified A7M4 6.02 CP E-mount lens globals (0x00982c7e, 0x0098f0da, 0x00995f80) */
#define LENSWB_CP_IS_EMOUNT_VA   0x00fba33cu /* uint32_t: 1 == E-mount lens attached */
#define LENSWB_CP_HANDSHAKE_VA   0x01407528u /* uint32_t: >= 2 == lens comm ready (dmb sy after read) */
#define LENSWB_CP_BL_PTR_VA      0x01407744u /* const uint8_t *: BL_LENS_DATA pointer */
#define LENSWB_CP_VALID_3F_VA    0x011bcccfu /* uint8_t: *(0x011bcc90 + 0x3f) == 1 (0x0098f0da(0x3f)) */
#define LENSWB_CP_BL_MODEL_OFF   0x17bu      /* char[64] ASCII LensModel (EXIF 0xA434) */

/* Verified A7M4 AWB BK4 PRM 0x01229218 (+0xd10=304, +0xd12=208) legal Q8 clamp */
#define LENSWB_CP_GAIN_MIN       209u
#define LENSWB_CP_GAIN_MAX       303u

/* Shared 0xE7 "LWBC" wire protocol constants (matching Hearts-Ace r5_lenswb_proto.h) */
#define LENSWB_IPC_AP_QUEUE      0x80020002u
#define LENSWB_IPC_CP_QUEUE      0x90030001u
#define LENSWB_IPC_TAG           0xe7u
#define LENSWB_IPC_VER           1u
#define LENSWB_MAGIC             0x4342574cu /* "LWBC" little-endian */
#define LENSWB_NAME_LEN          64u
#define LENSWB_OP_LENS_NOTIFY    1u
#define LENSWB_OP_SET_WB         2u
#define LENSWB_OP_QUERY_LENS     3u
#define LENSWB_NOTIFY_LEN        80u
#define LENSWB_SET_WB_LEN        24u
#define LENSWB_QUERY_LEN         16u

/* Verified A7M4 CP OSAL Thumb helpers (matching vfx_mlut.c & wfm2_cp.c) */
#define LENSWB_OSAL_VALLOC_VA    0x004cc3adu /* int (u32 dst_q, void **out, u32 sz, u32 wait_flg) */
#define LENSWB_OSAL_SET_SRC_VA   0x00acc4d3u /* void (void *msg, u32 src_q) */
#define LENSWB_OSAL_SND_MSG_VA   0x004cbce1u /* int (u32 dst_q, void *msg) */
#define LENSWB_OSAL_VFREE_VA     0x004cc4a9u /* int (u32 dst_q, void *msg) */
#define LENSWB_OSAL_MSG_SIZE_VA  0x00acc73du /* u32 (const void *msg) */

struct lenswb_cp_state {
    uint32_t active_override; /* 0x00: 0 = stock passthrough, 1 = override active */
    uint32_t active_rb;       /* 0x04: atomic packed (b_q8 << 16) | r_q8 */
    uint32_t last_crc;        /* 0x08: last successfully notified LensModel IEEE CRC-32 */
    uint32_t last_has_lens;   /* 0x0C: last successfully notified has_lens (0 or 1) */
    uint32_t diag_rx_ok;      /* 0x10: valid 0xE7 LWBC frames received */
    uint32_t diag_notify_ok;  /* 0x14: successful LENS_NOTIFY transmissions */
    uint32_t diag_set_ok;     /* 0x18: accepted SET_WB commands */
    uint32_t diag_last_err;   /* 0x1C: last IPC rejection reason (0 = none) */
};

_Static_assert(sizeof(struct lenswb_cp_state) == 32u,
               "lenswb_cp_state must fit strictly inside 0x00117020..0x0011703F");

static inline struct lenswb_cp_state *lwb_state(void) {
    return (struct lenswb_cp_state *)(uintptr_t)LENSWB_CP_STATE_VA;
}

static inline void lwb_dmb_sy(void) {
    __asm__ volatile("dmb sy" ::: "memory");
}

static uint16_t lwb_get16(const uint8_t *p) {
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t lwb_get32(const uint8_t *p) {
    return (uint32_t)p[0]
         | ((uint32_t)p[1] << 8)
         | ((uint32_t)p[2] << 16)
         | ((uint32_t)p[3] << 24);
}

static void lwb_put32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

/* Standard IEEE 802.3 CRC-32 (0xEDB88320, init ~0, xorout ~0) */
static uint32_t lwb_crc32_ieee(const uint8_t *p, uint32_t n) {
    uint32_t c = 0xffffffffu;
    for (uint32_t i = 0u; i < n; ++i) {
        c ^= (uint32_t)p[i];
        for (uint32_t b = 0u; b < 8u; ++b) {
            c = (c >> 1) ^ (0xedb88320u & (0u - (c & 1u)));
        }
    }
    return ~c;
}

/* Shared wire packet FNV-1a-32 checksum over bytes[0..n) with bytes[12..15] treated as 0.
 * Reused across lenswb_cp.c (80/24/16 B), ltc_tc_cp.c (16/32 B), and bulb_timer_cp.c (n=12). */
__attribute__((noinline))
uint32_t cp_wire_fnv1a32(const uint8_t *p, uint32_t n) {
    uint32_t h = 2166136261u;
    for (uint32_t i = 0u; i < n; ++i) {
        uint8_t b = (i >= 12u && i < 16u) ? 0u : p[i];
        h ^= (uint32_t)b;
        h *= 16777619u;
    }
    return h;
}

/* Explicitly zero CP LensWB RW state at cold boot (called from k60_mlut_boot_init). */
void lenswb_cp_boot_init(void) {
    volatile uint32_t *w = (volatile uint32_t *)(uintptr_t)LENSWB_CP_STATE_VA;
    for (uint32_t i = 0u; i < (sizeof(struct lenswb_cp_state) / 4u); ++i) {
        w[i] = 0u;
    }
    lwb_dmb_sy();
}

/*
 * Fast-path exit hook for Sony's E-mount lens WB transmittance getter (0x00982cf0).
 * Strictly read-only on lenswb_cp_state, lock-free, zero OSAL calls.
 */
void lenswb_cp_on_lens_wb(uint16_t *out_r, uint16_t *out_b) {
    const struct lenswb_cp_state *s = lwb_state();
    if (__atomic_load_n(&s->active_override, __ATOMIC_ACQUIRE) == 0u) {
        return;
    }
    uint32_t rb = __atomic_load_n(&s->active_rb, __ATOMIC_ACQUIRE);
    uint16_t r_q8 = (uint16_t)(rb & 0xffffu);
    uint16_t b_q8 = (uint16_t)(rb >> 16);
    if (r_q8 >= LENSWB_CP_GAIN_MIN && r_q8 <= LENSWB_CP_GAIN_MAX &&
        b_q8 >= LENSWB_CP_GAIN_MIN && b_q8 <= LENSWB_CP_GAIN_MAX) {
        *out_r = r_q8;
        *out_b = b_q8;
    }
}

/* Read & normalize live A7M4 E-mount LensModel (bl + 0x17b, 64 B ASCII). */
static uint32_t lwb_read_lens(uint8_t *out_has_lens, uint8_t name[LENSWB_NAME_LEN]) {
    for (uint32_t i = 0u; i < LENSWB_NAME_LEN; ++i) {
        name[i] = 0u;
    }
    uint8_t has_lens = 0u;
    uint32_t cur_crc = 0u;

    uint32_t is_emount = *(const volatile uint32_t *)(uintptr_t)LENSWB_CP_IS_EMOUNT_VA;
    uint32_t handshake = *(const volatile uint32_t *)(uintptr_t)LENSWB_CP_HANDSHAKE_VA;
    lwb_dmb_sy();
    const uint8_t *bl = *(const uint8_t * const volatile *)(uintptr_t)LENSWB_CP_BL_PTR_VA;
    uint8_t valid_3f = *(const volatile uint8_t *)(uintptr_t)LENSWB_CP_VALID_3F_VA;

    if (is_emount == 1u && handshake >= 2u && bl != 0 && valid_3f == 1u) {
        const volatile uint8_t *raw = (const volatile uint8_t *)(bl + LENSWB_CP_BL_MODEL_OFF);
        uint32_t len = 0u;
        uint32_t bad = 0u;
        while (len < LENSWB_NAME_LEN) {
            uint8_t c = raw[len];
            if (c == 0u) {
                break;
            }
            if (c < 0x20u || c >= 0x7fu) {
                bad = 1u;
                break;
            }
            name[len++] = c;
        }
        if (bad == 0u) {
            while (len > 0u && name[len - 1u] == (uint8_t)' ') {
                name[--len] = 0u;
            }
            if (len > 0u) {
                has_lens = 1u;
                cur_crc = lwb_crc32_ieee(name, len);
                if (cur_crc == 0u) {
                    cur_crc = 1u;
                }
            }
        } else {
            for (uint32_t i = 0u; i < LENSWB_NAME_LEN; ++i) {
                name[i] = 0u;
            }
        }
    }

    if (out_has_lens != 0) {
        *out_has_lens = has_lens;
    }
    return cur_crc;
}

static uint32_t lwb_send_notify(uint8_t has_lens, uint32_t lens_crc,
                                const uint8_t name[LENSWB_NAME_LEN]) {
    typedef int32_t (*fn_valloc_t)(uint32_t, void **, uint32_t, uint32_t);
    typedef void    (*fn_set_src_t)(void *, uint32_t);
    typedef int32_t (*fn_snd_msg_t)(uint32_t, void *);
    typedef int32_t (*fn_vfree_t)(uint32_t, void *);

    void *allocation = 0;
    if (((fn_valloc_t)(uintptr_t)LENSWB_OSAL_VALLOC_VA)(
            LENSWB_IPC_AP_QUEUE, &allocation, LENSWB_NOTIFY_LEN, 0u) != 0 ||
        allocation == 0) {
        return 0u;
    }

    uint8_t *q = (uint8_t *)allocation;
    ((fn_set_src_t)(uintptr_t)LENSWB_OSAL_SET_SRC_VA)(q, LENSWB_IPC_CP_QUEUE);
    for (uint32_t i = 0u; i < LENSWB_NOTIFY_LEN; ++i) {
        q[i] = 0u;
    }
    q[0] = LENSWB_IPC_TAG;
    q[1] = LENSWB_IPC_VER;
    q[2] = LENSWB_OP_LENS_NOTIFY;
    q[3] = has_lens;
    lwb_put32(q + 4u, LENSWB_MAGIC);
    lwb_put32(q + 8u, lens_crc);
    for (uint32_t i = 0u; i < LENSWB_NAME_LEN; ++i) {
        q[16u + i] = name[i];
    }
    lwb_put32(q + 12u, cp_wire_fnv1a32(q, LENSWB_NOTIFY_LEN));

    if (((fn_snd_msg_t)(uintptr_t)LENSWB_OSAL_SND_MSG_VA)(LENSWB_IPC_AP_QUEUE, q) != 0) {
        (void)((fn_vfree_t)(uintptr_t)LENSWB_OSAL_VFREE_VA)(LENSWB_IPC_AP_QUEUE, q);
        return 0u;
    }
    lwb_state()->diag_notify_ok++;
    return 1u;
}

static void lwb_handle_query(uint8_t force) {
    struct lenswb_cp_state *s = lwb_state();
    uint8_t name[LENSWB_NAME_LEN];
    uint8_t has_lens = 0u;
    uint32_t cur_crc = lwb_read_lens(&has_lens, name);
    uint32_t prev_crc = __atomic_load_n(&s->last_crc, __ATOMIC_ACQUIRE);
    uint32_t prev_has = __atomic_load_n(&s->last_has_lens, __ATOMIC_ACQUIRE);

    if (cur_crc != prev_crc || (uint32_t)has_lens != prev_has) {
        /* Hot-swap safety: clear active override BEFORE notifying AP; commit last_crc only if send succeeds. */
        __atomic_store_n(&s->active_override, 0u, __ATOMIC_RELEASE);
        lwb_dmb_sy();
        if (lwb_send_notify(has_lens, cur_crc, name) != 0u) {
            __atomic_store_n(&s->last_crc, cur_crc, __ATOMIC_RELEASE);
            __atomic_store_n(&s->last_has_lens, (uint32_t)has_lens, __ATOMIC_RELEASE);
        }
    } else if (force != 0u) {
        (void)lwb_send_notify(has_lens, cur_crc, name);
    }
}

static void lwb_handle_set_wb(const uint8_t *msg) {
    struct lenswb_cp_state *s = lwb_state();
    uint8_t name[LENSWB_NAME_LEN];
    uint8_t cur_has_lens = 0u;
    uint32_t cur_crc = lwb_read_lens(&cur_has_lens, name);
    uint8_t active = msg[3];
    uint32_t pkt_crc = lwb_get32(msg + 8u);

    if (active == 0u) {
        if (pkt_crc == 0u || pkt_crc == cur_crc) {
            __atomic_store_n(&s->active_override, 0u, __ATOMIC_RELEASE);
            lwb_dmb_sy();
            s->diag_set_ok++;
        } else {
            s->diag_last_err = 2u;
        }
        return;
    }

    if (active == 1u) {
        uint16_t r_q8 = lwb_get16(msg + 16u);
        uint16_t b_q8 = lwb_get16(msg + 18u);
        if (cur_has_lens != 0u && cur_crc != 0u && pkt_crc == cur_crc &&
            r_q8 >= LENSWB_CP_GAIN_MIN && r_q8 <= LENSWB_CP_GAIN_MAX &&
            b_q8 >= LENSWB_CP_GAIN_MIN && b_q8 <= LENSWB_CP_GAIN_MAX) {
            __atomic_store_n(&s->active_rb, ((uint32_t)b_q8 << 16) | (uint32_t)r_q8, __ATOMIC_RELEASE);
            lwb_dmb_sy();
            __atomic_store_n(&s->active_override, 1u, __ATOMIC_RELEASE);
            s->diag_set_ok++;
        } else {
            s->diag_last_err = (cur_has_lens == 0u || pkt_crc != cur_crc) ? 3u : 4u;
        }
        return;
    }

    s->diag_last_err = 5u;
}

/*
 * CP queue 0x90030001 early AP->CP 0xE7 ("LWBC") intercept (multiplexed in wfm2_cp_orient_rx_hook).
 * Returns 1 if consumed (caller branches to native free-msg @ 0x00425f47), 0 to pass through.
 */
uint32_t lenswb_cp_handle_rx(const uint8_t *msg, uint32_t src) {
    if (src != LENSWB_IPC_AP_QUEUE || msg == 0) {
        return 0u;
    }
    typedef uint32_t (*fn_msg_size_t)(const void *);
    uint32_t n = ((fn_msg_size_t)(uintptr_t)LENSWB_OSAL_MSG_SIZE_VA)(msg);
    if (n < LENSWB_QUERY_LEN || msg[0] != LENSWB_IPC_TAG || lwb_get32(msg + 4u) != LENSWB_MAGIC) {
        return 0u;
    }

    struct lenswb_cp_state *s = lwb_state();
    if (msg[1] != LENSWB_IPC_VER || lwb_get32(msg + 12u) != cp_wire_fnv1a32(msg, n)) {
        s->diag_last_err = 1u;
        return 1u;
    }

    s->diag_rx_ok++;
    if (msg[2] == LENSWB_OP_QUERY_LENS && n == LENSWB_QUERY_LEN) {
        lwb_handle_query(msg[3]);
    } else if (msg[2] == LENSWB_OP_SET_WB && n == LENSWB_SET_WB_LEN) {
        lwb_handle_set_wb(msg);
    } else {
        s->diag_last_err = 6u;
    }
    return 1u;
}
