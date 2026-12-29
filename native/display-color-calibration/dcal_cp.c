/*
 * Stage 0 + Stage 1/2 Display Color Calibration CP Engine (ARM Thumb-2 freestanding).
 *
 * Lives in .cp_ext_stream (RX @ 0x02AF8000), state in auto-zeroed CP BSS @ 0x01566040..0x01566800.
 * Zero .data, zero .bss symbols, zero libgcc division, ZERO NV Backup writes!
 *
 * Stage 0 hardware-verified VPH P1 (0xF42A7300..0xF42A7C63) truths:
 *   - Post-Blend (OSD + image uniformly calibrated), immediate effect (no extra latch).
 *   - 0xF42A7328 RGB Gain: hardware BGR ([23:16]=B, [15:8]=G, [7:0]=R); Sony's 0x00AC7B6E
 *     takes (R, G, B, phys_ch) in RGB order and maps R->[7:0], G->[15:8], B->[23:16].
 *   - 0xF42A7300..7310 MTX2: 3x3 RGB Q9 signed 11-bit (512 = 1.0x), enabled by default.
 *   - 0xF42A7400/7480/7C00 Gamma SRAM: 49x3 RGB 11-bit (0..2047, 1024 = 1.0), stride 0x62 in 0x00AC7CC0.
 *   - Active display on P1: *(u32*)0xF42A732C == 0x500 -> EVF (L=2), else LCD (L=0).
 *
 * 3 single-caller zero-flicker CP hooks (r4 = logical_disp at all 3 sites):
 *   - 0x00AC25E2 (bl 0x00AC7B6E): dcal_hook_rgb_gain
 *   - 0x004C06EC (bl 0x00AC7BC0): dcal_hook_mtx2
 *   - 0x004C06FC (bl 0x00AC7CC0): dcal_hook_gamma
 */
#include "dcal_common.h"

typedef uint32_t u32;
typedef uint16_t u16;
typedef int16_t  s16;
typedef int32_t  s32;
typedef uint8_t  u8;

#define CP_IPC_CHAN_FN       0x00ACC4D9u
#define CP_IPC_REPLY_FN      0x007D4DA3u
#define VPH_MASTER_APPLY_FN  0x004BFE81u
#define VPH_WR_RGB_GAIN_FN   0x00AC7B6Fu /* (u32 R, u32 G, u32 B, u32 phys_ch) */
#define VPH_WR_MTX2_FN       0x00AC7BC1u /* (const u16 *mtx9, u32 phys_ch) */
#define VPH_WR_GAMMA_FN      0x00AC7CC1u /* (const u16 *gam49x3_stride62, u32 phys_ch) */

/* Auto-zeroed CP BSS block (0x01566040..0x01566800 = 1984 B, cleared by 0x00574CE4). */
#define DCAL_STATE_ADDR      0x01566040u
#define CP_READY_A_ADDR      0x00117F10u
#define CP_READY_B_ADDR      0x01565EF0u

#define VPH_WS_BASE          0x01C61DA8u
#define VPH_WS_STRIDE        0x000082B2u
#define VPH_WS_ACT_HDR_OFF   0x00005368u
#define VPH_WS_ACT_PROF_OFF  0x000054A0u
#define VPH_WS_GAMMA_OFF     0x00005522u
#define VPH_WS_GAIN_OFF      0x00001F5Au
#define VPH_RT_BASE          0x01C921A0u
#define VPH_RT_STRIDE        0x000000C4u
#define VPH_P1_WIDTH_REG     0xF42A732Cu
#define VPH_P1_GAIN_REG      0xF42A7328u

typedef struct {
    u32 flags;
    u16 gain_q8[3];         /* R, G, B in Q8 (256 = 1.0x) */
    s16 mtx2[9];            /* 3x3 RGB Q9 (512 = 1.0x) */
    u16 gamma[3][49];       /* 49x3 RGB (0..2047 direct or Q10 scale) */
    u8  stock_gain_valid;
    u8  stock_mtx2_valid;
    u8  stock_gam_valid;
    u8  gam_uploading;      /* 1 while 75-packet gamma upload is in flight (prevents torn LUT on VPH reapply) */
    u8  stock_gain[3];      /* R, G, B (u8, 128 = 1.0x) */
    u8  reserved1;
    u16 stock_mtx2[9];      /* raw 11-bit Q9 */
    u16 stock_gamma[3][49]; /* raw 11-bit (stride 49 u16 = 0x62 B) */
    u16 pad_end;
} dcal_cp_slot_t;

typedef struct {
    u32 magic;
    u32 poke_addr;
    u32 req_count;
    u32 last_op;
    u32 last_val;
    u32 hook_hits_gain;
    u32 hook_hits_mtx2;
    u32 hook_hits_gamma;
    u32 live_apply_count;
    dcal_cp_slot_t slot[1]; /* [0]=LCD (L=0); EVF (L=2) stays 100% factory passthrough */
} dcal_cp_state_t;

/* Reserve 0x015667E0..0x015667FF (32 B) for hs58k_pipeline_hooks.S K60_COPY1_SAVE_VA. */
_Static_assert(sizeof(dcal_cp_state_t) <= (0x015667E0u - DCAL_STATE_ADDR), "dcal_cp_state_t overlaps K60_COPY1_SAVE_VA");

typedef u32  (*cp_ipc_chan_fn)(const void *req);
typedef void (*cp_ipc_reply_fn)(const void *rep, u32 len, u32 chan);
typedef void (*vph_master_apply_fn)(u32 logical_disp);
typedef void (*vph_gamma_write_fn)(u32 idx, u32 val11);
typedef void (*vph_rgb_gain_fn)(u32 r, u32 g, u32 b, u32 phys_ch);
typedef void (*vph_mtx2_fn)(const u16 *mtx9, u32 phys_ch);
typedef void (*vph_gamma_fn)(const u16 *gam49x3, u32 phys_ch);

static inline dcal_cp_state_t *dcal_state(void) {
    return (dcal_cp_state_t *)DCAL_STATE_ADDR;
}

static inline u32 rd32_unaligned(const u8 *p) {
    return (u32)p[0] | ((u32)p[1] << 8) | ((u32)p[2] << 16) | ((u32)p[3] << 24);
}

static inline u32 cp_boot_ready(void) {
    return (*(const volatile u32 *)CP_READY_A_ADDR == 1u &&
            *(const volatile u32 *)CP_READY_B_ADDR == 1u) ? 1u : 0u;
}

static inline s32 disp_to_slot(u32 disp) {
    /* LCD-only calibration (L=0). EVF (L=2) stays 100% factory passthrough. */
    if (disp == 0u) return 0;
    return -1;
}

static inline u32 active_p1_disp(void) {
    /* Hardware verified in Stage 0: 0xF42A732C == 0x500 (1280) for EVF, 0x2D0 (720) for LCD. */
    return (*(const volatile u32 *)VPH_P1_WIDTH_REG == 0x00000500u) ? 2u : 0u;
}

static inline u32 lcd_vph_mode(void) {
    /* Verified in CP 0x004BFEAE & 0x00AC2C76 (VPH_RT[L=0] + 0x28 = 0x01C921C8):
     *   0     = normal shooting / playback (Gamma Display Assist OFF)
     *   1..20 = Monitor LUT / Gamma Display Assist active (S-Log2, S-Log3, HLG, etc.) */
    return *(const volatile u32 *)(VPH_RT_BASE + 0x28u);
}

static inline s32 sign_extend_s11(u16 raw) {
    s32 v = (s32)(raw & 0x7FFu);
    if (v & 0x400) v -= 0x800;
    return v;
}

static inline u16 clamp_s11(s32 v) {
    if (v > 1023) v = 1023;
    if (v < -1024) v = -1024;
    return (u16)(v & 0x7FF);
}

static inline u32 clamp_u8_gain(u32 v) {
    if (v < 1u) return 1u;
    if (v > 255u) return 255u;
    return v;
}

static inline u16 clamp_u11(u32 v) {
    return (v > 2047u) ? 2047u : (u16)v;
}

/* Evaluate a 49-pt VPH P1 1D LUT on Sony's exact hardware knot grid (0x00AB2172):
 *   i =  0..16 -> X[i] = i * 16                 (0..256, step 16)
 *   i = 16..48 -> X[i] = 256 + (i - 16) * 32    (256..1280, step 32; i=40 -> 1024 = 1.0)
 * Pure shift-only integer arithmetic (zero libgcc division).
 * For DIRECT LUTs, super-white y > 1280 extrapolates with the [40..48] slope;
 * for Q10 SCALE LUTs, y >= 1280 clamps to lut[48]. */
static u16 dcal_eval_vph_lut(const u16 *lut, u32 y, u32 is_direct) {
    if (y < 256u) {
        u32 idx  = y >> 4;
        u32 frac = y & 15u;
        u32 v0 = (u32)(lut[idx] & 0x7FFu);
        u32 v1 = (u32)(lut[idx + 1u] & 0x7FFu);
        return clamp_u11((v0 * (16u - frac) + v1 * frac + 8u) >> 4);
    }
    if (y < 1280u) {
        u32 d    = y - 256u;
        u32 idx  = 16u + (d >> 5);
        u32 frac = d & 31u;
        u32 v0 = (u32)(lut[idx] & 0x7FFu);
        u32 v1 = (u32)(lut[idx + 1u] & 0x7FFu);
        return clamp_u11((v0 * (32u - frac) + v1 * frac + 16u) >> 5);
    }
    u32 top = (u32)(lut[48] & 0x7FFu);
    if (!is_direct || y == 1280u)
        return (u16)top;
    u32 w100 = (u32)(lut[40] & 0x7FFu);
    u32 slope = (top > w100) ? (top - w100) : 0u; /* delta over [1024..1280] = 256 units */
    return clamp_u11(top + (((y - 1280u) * slope + 128u) >> 8));
}

static void dcal_init_slot_identity(dcal_cp_slot_t *s) {
    s->flags = 0u;
    s->gain_q8[0] = 256u;
    s->gain_q8[1] = 256u;
    s->gain_q8[2] = 256u;
    for (u32 i = 0u; i < 9u; i++)
        s->mtx2[i] = (i == 0u || i == 4u || i == 8u) ? 512 : 0;
    for (u32 c = 0u; c < 3u; c++) {
        for (u32 i = 0u; i < 49u; i++)
            s->gamma[c][i] = 1024u;
    }
}

static void dcal_ensure_init(void) {
    dcal_cp_state_t *st = dcal_state();
    if (st->magic != DCAL_CP_MAGIC) {
        dcal_init_slot_identity(&st->slot[0]);
        st->magic = DCAL_CP_MAGIC;
    }
}

/* ============================================================================
 * 3 Single-Caller Zero-Flicker VPH P1 Hardware Hooks
 * ============================================================================ */

static void dcal_emit_gain(dcal_cp_slot_t *s, u32 r, u32 g, u32 b, u32 phys_ch) {
    if ((s->flags & DCAL_F_ENABLE) && !(s->flags & DCAL_F_BYPASS) && (s->flags & DCAL_F_GAIN)) {
        r = clamp_u8_gain((r * (u32)s->gain_q8[0] + 128u) >> 8);
        g = clamp_u8_gain((g * (u32)s->gain_q8[1] + 128u) >> 8);
        b = clamp_u8_gain((b * (u32)s->gain_q8[2] + 128u) >> 8);
    }
    ((vph_rgb_gain_fn)VPH_WR_RGB_GAIN_FN)(r, g, b, phys_ch);
}

static void dcal_emit_mtx2(dcal_cp_slot_t *s, const u16 *stock_mtx, u32 phys_ch) {
    if ((s->flags & DCAL_F_ENABLE) && !(s->flags & DCAL_F_BYPASS) && (s->flags & DCAL_F_MTX2)) {
        u16 out[9];
        s32 b[9];
        /* Hardware-verified: Sony VPH MTX2 (0xF42A7300..0xF42A7310) stores 3x3 RGB Q9
         * coefficients in column-major (transposed) order: hw[col * 3 + row] = M[row][col].
         * Unpack stock_mtx -> logical row-major b[], compute M_out = M_cal * M_sony, and pack
         * back in column-major hardware order so asymmetric matrices (Saturation) keep white neutral! */
        for (u32 row = 0u; row < 3u; row++) {
            for (u32 col = 0u; col < 3u; col++)
                b[row * 3u + col] = sign_extend_s11(stock_mtx[col * 3u + row]);
        }
        for (u32 row = 0u; row < 3u; row++) {
            s32 a0 = (s32)s->mtx2[row * 3u + 0u];
            s32 a1 = (s32)s->mtx2[row * 3u + 1u];
            s32 a2 = (s32)s->mtx2[row * 3u + 2u];
            for (u32 col = 0u; col < 3u; col++) {
                s32 sum = a0 * b[0u + col] + a1 * b[3u + col] + a2 * b[6u + col];
                out[col * 3u + row] = clamp_s11((sum + 256) >> 9);
            }
        }
        ((vph_mtx2_fn)VPH_WR_MTX2_FN)(out, phys_ch);
    } else {
        ((vph_mtx2_fn)VPH_WR_MTX2_FN)(stock_mtx, phys_ch);
    }
}

static void dcal_emit_gamma(dcal_cp_slot_t *s, const u16 *stock_gam, u32 phys_ch) {
    __asm__ volatile ("dmb sy" ::: "memory");
    u32 f = s->flags;
    if ((f & DCAL_F_ENABLE) && !(f & DCAL_F_BYPASS) &&
        !s->gam_uploading &&
        (f & (DCAL_F_GAMMA_DIRECT | DCAL_F_GAMMA_SCALE))) {
        u16 out[3 * 49];
        u32 gda_active = (lcd_vph_mode() != 0u) ? 1u : 0u;
        if (f & DCAL_F_GAMMA_DIRECT) {
            for (u32 c = 0u; c < 3u; c++) {
                for (u32 i = 0u; i < 49u; i++) {
                    if (gda_active) {
                        /* Compose panel 1D LUT AFTER Sony's Monitor LUT / Gamma Display Assist
                         * on Sony's 16/32 VPH hardware knot grid instead of overwriting stock_gam! */
                        u32 g_sony = (u32)(stock_gam[c * 49u + i] & 0x7FFu);
                        out[c * 49u + i] = dcal_eval_vph_lut(s->gamma[c], g_sony, 1u);
                    } else {
                        out[c * 49u + i] = clamp_u11(s->gamma[c][i]);
                    }
                }
            }
        } else {
            /* Scale Sony's active curve (preserves Sunny Weather / -2..+2 and GDA).
             * When GDA is active, evaluate Q10 scale at post-GDA luminance g_sony. */
            for (u32 c = 0u; c < 3u; c++) {
                for (u32 i = 0u; i < 49u; i++) {
                    u32 g_sony = (u32)(stock_gam[c * 49u + i] & 0x7FFu);
                    u32 sc = gda_active
                        ? (u32)dcal_eval_vph_lut(s->gamma[c], g_sony, 0u)
                        : (u32)(s->gamma[c][i] & 0x7FFu); /* Q10: 1024 = 1.0x */
                    out[c * 49u + i] = clamp_u11((g_sony * sc + 512u) >> 10);
                }
            }
        }
        ((vph_gamma_fn)VPH_WR_GAMMA_FN)(out, phys_ch);
    } else {
        ((vph_gamma_fn)VPH_WR_GAMMA_FN)(stock_gam, phys_ch);
    }
}

void dcal_hook_rgb_gain(u32 r, u32 g, u32 b, u32 phys_ch, u32 disp) {
    if (disp_to_slot(disp) < 0 || phys_ch != 1u) {
        ((vph_rgb_gain_fn)VPH_WR_RGB_GAIN_FN)(r, g, b, phys_ch);
        return;
    }
    dcal_ensure_init();
    dcal_cp_state_t *st = dcal_state();
    dcal_cp_slot_t *s = &st->slot[0];
    st->hook_hits_gain++;
    s->stock_gain[0] = (u8)r;
    s->stock_gain[1] = (u8)g;
    s->stock_gain[2] = (u8)b;
    s->stock_gain_valid = 1u;
    dcal_emit_gain(s, r, g, b, phys_ch);
}

void dcal_hook_mtx2(const u16 *mtx9, u32 phys_ch, u32 disp) {
    if (disp_to_slot(disp) < 0 || phys_ch != 1u || !mtx9) {
        ((vph_mtx2_fn)VPH_WR_MTX2_FN)(mtx9, phys_ch);
        return;
    }
    dcal_ensure_init();
    dcal_cp_state_t *st = dcal_state();
    dcal_cp_slot_t *s = &st->slot[0];
    st->hook_hits_mtx2++;
    for (u32 i = 0u; i < 9u; i++)
        s->stock_mtx2[i] = mtx9[i];
    s->stock_mtx2_valid = 1u;
    dcal_emit_mtx2(s, mtx9, phys_ch);
}

void dcal_hook_gamma(const u16 *gam49x3, u32 phys_ch, u32 disp) {
    if (disp_to_slot(disp) < 0 || phys_ch != 1u || !gam49x3) {
        ((vph_gamma_fn)VPH_WR_GAMMA_FN)(gam49x3, phys_ch);
        return;
    }
    dcal_ensure_init();
    dcal_cp_state_t *st = dcal_state();
    dcal_cp_slot_t *s = &st->slot[0];
    st->hook_hits_gamma++;
    for (u32 i = 0u; i < 3u * 49u; i++)
        s->stock_gamma[0][i] = gam49x3[i];
    s->stock_gam_valid = 1u;
    dcal_emit_gamma(s, gam49x3, phys_ch);
}

/* Populate LCD (L=0) stock cache fallback from CP VPH workspace if boot occurred before first hook hit. */
static void dcal_seed_stock_from_workspace(dcal_cp_slot_t *s) {
    u32 base = VPH_WS_BASE;
    if (!s->stock_gain_valid) {
        /* Stage 0 verified: L0 NV GAIN at +0x1F5A is [B, R]; G is 128 */
        u8 b = *(const volatile u8 *)(base + VPH_WS_GAIN_OFF + 0u);
        u8 r = *(const volatile u8 *)(base + VPH_WS_GAIN_OFF + 1u);
        if (b == 0u) b = 128u;
        if (r == 0u) r = 128u;
        s->stock_gain[0] = r;
        s->stock_gain[1] = 128u;
        s->stock_gain[2] = b;
        s->stock_gain_valid = 1u;
    }
    if (!s->stock_mtx2_valid) {
        const volatile u16 *src = (const volatile u16 *)(base + VPH_WS_ACT_PROF_OFF + 0x2Cu);
        for (u32 i = 0u; i < 9u; i++)
            s->stock_mtx2[i] = src[i];
        /* Sanity: if workspace wasn't active yet (all zeros), fall back to identity */
        if (s->stock_mtx2[0] == 0u && s->stock_mtx2[4] == 0u && s->stock_mtx2[8] == 0u) {
            for (u32 i = 0u; i < 9u; i++)
                s->stock_mtx2[i] = (i == 0u || i == 4u || i == 8u) ? 512u : 0u;
        }
        s->stock_mtx2_valid = 1u;
    }
    if (!s->stock_gam_valid) {
        /* Workspace active gamma @ +0x5522 has 0x70-byte channel stride (56 u16); pack to 49 u16 */
        for (u32 c = 0u; c < 3u; c++) {
            const volatile u16 *src = (const volatile u16 *)(base + VPH_WS_GAMMA_OFF + c * 0x70u);
            for (u32 i = 0u; i < 49u; i++)
                s->stock_gamma[c][i] = src[i] & 0x7FFu;
        }
        s->stock_gam_valid = 1u;
    }
}

static void dcal_apply_live(u32 req_disp) {
    dcal_cp_state_t *st = dcal_state();
    /* LCD-only: NEVER touch VPH P1 registers while EVF (L=2) is active! */
    if (active_p1_disp() != 0u)
        return;
    if (req_disp != 3u && req_disp != 0u)
        return;
    dcal_cp_slot_t *s = &st->slot[0];
    dcal_seed_stock_from_workspace(s);

    /* Re-verify LCD is still active on P1 before each register block and immediately after;
     * if the eye sensor flipped LCD->EVF mid-apply, invoke VPH_MASTER_APPLY(2) to immediately
     * restore factory EVF registers without leaving transient LCD calibration in EVF P1. */
    if (active_p1_disp() != 0u)
        return;
    dcal_emit_gain(s, s->stock_gain[0], s->stock_gain[1], s->stock_gain[2], 1u);
    __asm__ volatile ("dsb sy" ::: "memory");
    if (active_p1_disp() != 0u) {
        ((vph_master_apply_fn)VPH_MASTER_APPLY_FN)(2u);
        return;
    }
    dcal_emit_mtx2(s, s->stock_mtx2, 1u);
    __asm__ volatile ("dsb sy" ::: "memory");
    if (active_p1_disp() != 0u) {
        ((vph_master_apply_fn)VPH_MASTER_APPLY_FN)(2u);
        return;
    }
    dcal_emit_gamma(s, &s->stock_gamma[0][0], 1u);
    __asm__ volatile ("dsb sy" ::: "memory");
    if (active_p1_disp() != 0u) {
        ((vph_master_apply_fn)VPH_MASTER_APPLY_FN)(2u);
        return;
    }
    st->live_apply_count++;
}

/* ============================================================================
 * CMD 0x4000 'DCAL' IPC Dispatcher (Stage 0 ops 1..6 + Stage 1/2 ops 10..16)
 * ============================================================================ */

u32 dcal_is_req(const u8 *req) {
    if (!req || !cp_boot_ready())
        return 0u;
    return ((rd32_unaligned(req + 8u) & 0x00FFFFFFu) == 0x004344FEu &&
            rd32_unaligned(req + 16u) == DCAL_CP_MAGIC) ? 1u : 0u;
}

static u32 dcal_peek_allowed(u32 a) {
    if (a & 3u)
        return 0u;
    if (a >= 0xF42A7000u && a <= 0xF42A7FFCu) return 1u;
    if (a >= 0xF42A0D00u && a <= 0xF42A0DFCu) return 1u;
    if (a >= 0x01C61DA8u && a <= 0x01C8BFFCu) return 1u;
    if (a >= 0x01C921A0u && a <= 0x01C925FCu) return 1u;
    if (a >= 0x014648D0u && a <= 0x014648FCu) return 1u;
    if (a >= DCAL_STATE_ADDR && a <= 0x015667FCu) return 1u;
    return 0u;
}

static u32 dcal_poke_allowed(u32 a) {
    if (a & 3u)
        return 0u;
    if (a >= 0xF42A7300u && a <= 0xF42A736Cu) return 1u;
    if (a >= 0xF42A7400u && a <= 0xF42A7460u) return 1u;
    if (a >= 0xF42A7480u && a <= 0xF42A74E0u) return 1u;
    if (a >= 0xF42A7C00u && a <= 0xF42A7C60u) return 1u;
    return 0u;
}

static u32 dcal_write_gamma_scaled(u32 arg) {
    u32 disp = (arg >> 24) & 0xFFu;
    u32 ch = (arg >> 16) & 0xFFu;
    u32 scale = arg & 0xFFFFu;
    if ((disp != 0u && disp != 2u) || ch > 2u || scale > 320u)
        return DCAL_STATUS_ERR;

    static const u32 gamma_fns[3] = { 0x00AA08DDu, 0x00AA091Bu, 0x00AA0959u };
    vph_gamma_write_fn wr_fn = (vph_gamma_write_fn)gamma_fns[ch];
    u32 src_base = VPH_WS_BASE + disp * VPH_WS_STRIDE + VPH_WS_GAMMA_OFF + ch * 0x70u;
    for (u32 i = 0u; i < 49u; i++) {
        u32 orig = *(const volatile u16 *)(src_base + (i << 1));
        u32 scaled = (orig * scale + 128u) >> 8;
        if (scaled > 2047u) scaled = 2047u;
        wr_fn(i, scaled);
    }
    __asm__ volatile ("dsb sy" ::: "memory");
    return DCAL_STATUS_OK;
}

u32 dcal_handle_cmd4000(const u8 *req) {
    dcal_ensure_init();
    dcal_cp_state_t *st = dcal_state();
    u8 op = req[11];
    u32 arg = rd32_unaligned(req + 12u);
    u32 seq = rd32_unaligned(req + 4u);
    u32 val = DCAL_STATUS_ERR;

    st->req_count++;
    st->last_op = (u32)op;

    switch (op) {
    /* ---- Stage 0 ops (1..6, preserved verbatim) ---- */
    case DCAL_OP_PEEK32:
        val = dcal_peek_allowed(arg) ? *(const volatile u32 *)arg : DCAL_STATUS_DENY;
        break;
    case DCAL_OP_SET_ADDR:
        if (dcal_poke_allowed(arg)) {
            st->poke_addr = arg;
            val = DCAL_STATUS_OK;
        } else {
            st->poke_addr = 0u;
            val = DCAL_STATUS_DENY;
        }
        break;
    case DCAL_OP_POKE32:
        if (st->poke_addr && dcal_poke_allowed(st->poke_addr)) {
            volatile u32 *p = (volatile u32 *)st->poke_addr;
            *p = arg;
            __asm__ volatile ("dsb sy" ::: "memory");
            val = *p;
        } else {
            val = DCAL_STATUS_DENY;
        }
        break;
    case DCAL_OP_REAPPLY_VPH:
        if (arg == 0u || arg == 2u) {
            ((vph_master_apply_fn)VPH_MASTER_APPLY_FN)(arg);
            val = DCAL_STATUS_OK;
        }
        break;
    case DCAL_OP_GET_INFO: {
        u32 b0 = *(const volatile u32 *)(VPH_RT_BASE + 0u * VPH_RT_STRIDE + 0x10u) & 0xFFu;
        u32 b2 = *(const volatile u32 *)(VPH_RT_BASE + 2u * VPH_RT_STRIDE + 0x10u) & 0xFFu;
        u32 m0 = *(const volatile u32 *)(VPH_RT_BASE + 0u * VPH_RT_STRIDE + 0x28u) & 0xFFu;
        u32 m2 = *(const volatile u32 *)(VPH_RT_BASE + 2u * VPH_RT_STRIDE + 0x28u) & 0xFFu;
        val = b0 | (b2 << 8) | (m0 << 16) | (m2 << 24);
        break;
    }
    case DCAL_OP_WRITE_GAMMA_SCALE:
        val = dcal_write_gamma_scaled(arg);
        break;

    /* ---- Stage 1/2 ops (10..16) ---- */
    case DCAL_OP_SET_FLAGS: {
        u32 disp = (arg >> 24) & 0xFFu;
        u32 f = arg & 0x3Fu;
        if (disp == 3u) {
            /* Special: set/clear bypass bit on LCD slot (EVF stays factory passthrough) */
            if (f & DCAL_F_BYPASS)
                st->slot[0].flags |= DCAL_F_BYPASS;
            else
                st->slot[0].flags &= ~DCAL_F_BYPASS;
            dcal_apply_live(0u);
            val = DCAL_STATUS_OK;
        } else {
            if (disp_to_slot(disp) >= 0) {
                st->slot[0].gam_uploading = 0u;
                __asm__ volatile ("dmb sy" ::: "memory");
                st->slot[0].flags = f;
                val = DCAL_STATUS_OK;
            } else {
                val = DCAL_STATUS_DENY;
            }
        }
        break;
    }
    case DCAL_OP_SET_GAIN: {
        s32 si = disp_to_slot((arg >> 24) & 0xFFu);
        u32 ch = (arg >> 16) & 0xFFu;
        u32 g = arg & 0xFFFFu;
        if (si >= 0 && ch < 3u && g <= 512u) {
            st->slot[0].gain_q8[ch] = (u16)g;
            val = DCAL_STATUS_OK;
        } else if (si < 0) {
            val = DCAL_STATUS_DENY;
        }
        break;
    }
    case DCAL_OP_SET_MTX2: {
        s32 si = disp_to_slot((arg >> 24) & 0xFFu);
        u32 idx = (arg >> 16) & 0xFFu;
        if (si >= 0 && idx < 9u) {
            s16 v = (s16)(arg & 0xFFFFu);
            if (v > 1023) v = 1023;
            if (v < -1024) v = -1024;
            st->slot[0].mtx2[idx] = v;
            val = DCAL_STATUS_OK;
        } else if (si < 0) {
            val = DCAL_STATUS_DENY;
        }
        break;
    }
    case DCAL_OP_SET_GAMMA_PAIR: {
        u32 si = (arg >> 30) & 3u;
        u32 ch = (arg >> 28) & 3u;
        u32 idx = (arg >> 22) & 0x3Fu;
        u32 v0 = (arg >> 11) & 0x7FFu;
        u32 v1 = arg & 0x7FFu;
        if (si == 0u && ch < 3u && idx < 49u) {
            if (ch == 0u && idx == 0u) {
                st->slot[0].gam_uploading = 1u;
                __asm__ volatile ("dmb sy" ::: "memory");
            }
            st->slot[0].gamma[ch][idx] = (u16)v0;
            if (idx + 1u < 49u)
                st->slot[0].gamma[ch][idx + 1u] = (u16)v1;
            if (ch == 2u && idx + 1u >= 48u) {
                __asm__ volatile ("dmb sy" ::: "memory");
                st->slot[0].gam_uploading = 0u;
            }
            val = DCAL_STATUS_OK;
        } else if (si != 0u) {
            val = DCAL_STATUS_DENY;
        }
        break;
    }
    case DCAL_OP_COMMIT:
        if (arg == 0u || arg == 3u) {
            __asm__ volatile ("dmb sy" ::: "memory");
            st->slot[0].gam_uploading = 0u;
            __asm__ volatile ("dmb sy" ::: "memory");
            dcal_apply_live(0u);
            val = DCAL_STATUS_OK;
        } else if (arg == 2u) {
            val = DCAL_STATUS_DENY;
        }
        break;
    case DCAL_OP_GET_STATUS:
        if (arg == 0u) {
            u32 act = active_p1_disp();
            val = ((act & 0xFu) << 28) |
                  ((st->slot[0].flags & 0xFFu) << 8) |
                  ((st->hook_hits_gain + st->hook_hits_mtx2 + st->hook_hits_gamma) & 0xFFu);
        } else if (arg == 1u) {
            val = ((st->hook_hits_gain & 0x3FFu) << 20) |
                  ((st->hook_hits_mtx2 & 0x3FFu) << 10) |
                  (st->hook_hits_gamma & 0x3FFu);
        } else if (arg == 2u) {
            val = st->live_apply_count;
        } else {
            val = st->magic;
        }
        break;
    case DCAL_OP_RESET_PROFILE:
        if (arg == 0u || arg == 3u) {
            st->slot[0].gam_uploading = 0u;
            dcal_init_slot_identity(&st->slot[0]);
            dcal_apply_live(0u);
            val = DCAL_STATUS_OK;
        } else if (arg == 2u) {
            val = DCAL_STATUS_DENY;
        }
        break;
    default:
        val = DCAL_STATUS_ERR;
        break;
    }

    st->last_val = val;
    u32 rep[3] = { 0x40000001u, seq, val };
    u32 chan = ((cp_ipc_chan_fn)CP_IPC_CHAN_FN)(req);
    ((cp_ipc_reply_fn)CP_IPC_REPLY_FN)(rep, sizeof(rep), chan);
    return 0u;
}
