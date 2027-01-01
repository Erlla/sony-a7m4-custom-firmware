/*
 * Native ISP frontend Custom Log profiles (CP gamma & 3x3 color matrix hooks) for ILCE-7M4:
 *   - Mode 1: ARRI LogC3 (EI 800) / ARRI Wide Gamut 3 (AWG3)
 *   - Mode 2: RED Log3G10 (IPP2)  / REDWideGamutRGB (RWG)
 *   - Mode 3: Panasonic V-Log     / V-Gamut
 *   - Mode 4: FUJIFILM F-Log2     / F-Gamut
 *   - Mode 5: FUJIFILM F-Log2 C   / F-Gamut C (shares 1D F-Log2 curve with Mode 4)
 *
 * Hook 1: GetMainGamma @ 0x003D072A (LV/Movie, PP ON, Row 31 S-Log3, ctx 0..6)
 * Hook 2: Color matrix builder @ 0x006A4D4A (PP ON, matrix_sel 0x25 / 0x11 S-Gamut3 carrier)
 *
 * Freestanding Thumb-2 C: no .data, no .bss, no libgcc helpers; all tables live in RX .stream.
 */
#include <stdint.h>
#include "custom_log_tables.h"

typedef uint32_t u32;
typedef int32_t  s32;
typedef uint16_t u16;
typedef int16_t  s16;
typedef uint8_t  u8;

#define CP_DESIRED_STATE_G_VA    0x010FE5D0u
#define CP_DESIRED_PP_EN         ((const volatile u32 *)(CP_DESIRED_STATE_G_VA + 0x200u))
#define CUSTOM_LOG_MODE          ((const volatile u32 *)0x01566830u)
#define CUSTOM_LOG_MODE_RW       ((volatile u32 *)0x01566830u)
#define CP_READY_A_VA            0x00117F10u
#define CP_READY_B_VA            0x01565EF0u
#define IQ_MAT_BP_PTR            ((const s32 *)(0x0122C918u + 0x6660u))

#define OG_CP_MAGIC              0x5043474Fu
#define OG_CP_OP_SET_LOG_PROFILE 5u
#define OG_CP_STATUS_OK          0xF000u
#define OG_CP_STATUS_ERR         0xF001u
#define CP_IPC_CHAN_FN           0x00ACC4D9u
#define CP_IPC_REPLY_FN          0x007D4DA3u

typedef s32  (*fn_mat_interp_t)(s32 x, s32 x0, s32 x1, s32 y0, s32 y1);
typedef u32  (*cp_ipc_chan_fn)(const void *req);
typedef void (*cp_ipc_reply_fn)(const void *rep, u32 len, u32 chan);
#define CP_MAT_INTERP    ((fn_mat_interp_t)0x006A8331u)

static inline u32 cl_rd32_le(const u8 *p) {
    return (u32)p[0] | ((u32)p[1] << 8) | ((u32)p[2] << 16) | ((u32)p[3] << 24);
}

static inline u32 cl_cp_boot_ready(void) {
    return (*(const volatile u32 *)(uintptr_t)CP_READY_A_VA == 1u &&
            *(const volatile u32 *)(uintptr_t)CP_READY_B_VA == 1u) ? 1u : 0u;
}

/* Synchronous CMD 0x4000 'OGCP' op=5 (OG_CP_OP_SET_LOG_PROFILE) on CP Infra queue 0x90030001.
 * Serializes *CUSTOM_LOG_MODE updates strictly ahead of 0x4056/0x4063 on the exact same CP task.
 * Note: CP Infra dispatcher 0x00425f1e ALREADY holds CP_DESIRED_MTX_ID (mtx 30) across the
 * entire CMD 0x4000 dispatch and unlocks it at 0x00425f42; do NOT call loc_mtx(30) here. */
u32 custom_log_is_ogcp_req(const u8 *req) {
    if (!req || !cl_cp_boot_ready())
        return 0u;
    return (req[8] == 0xFEu && req[9] == 0x4Fu && req[10] == 0x47u &&
            req[11] == OG_CP_OP_SET_LOG_PROFILE &&
            cl_rd32_le(req + 16u) == OG_CP_MAGIC) ? 1u : 0u;
}

u32 custom_log_handle_cmd4000(const u8 *req) {
    u32 req_mode = (u32)req[12];
    u32 active = *CUSTOM_LOG_MODE_RW;
    u32 status = OG_CP_STATUS_ERR;
    if (req_mode <= CUSTOM_LOG_MODE_MAX) {
        *CUSTOM_LOG_MODE_RW = req_mode;
        if ((active != 0u) != (req_mode != 0u)) {
            volatile u32 *g_tag = (volatile u32 *)(uintptr_t)(CP_DESIRED_STATE_G_VA + 0x94u);
            *g_tag = *g_tag + 1u;
        }
        __asm__ volatile ("dsb sy" ::: "memory");
        active = req_mode;
        status = OG_CP_STATUS_OK;
    }
    u32 rep[3];
    rep[0] = (cl_rd32_le(req) & 0xFFFF0000u) | 1u;
    rep[1] = cl_rd32_le(req + 4u);
    rep[2] = status | ((active & 0xFFu) << 16);
    u32 chan = ((cp_ipc_chan_fn)(uintptr_t)CP_IPC_CHAN_FN)(req);
    ((cp_ipc_reply_fn)(uintptr_t)CP_IPC_REPLY_FN)(rep, sizeof(rep), chan);
    return 0u;
}

static inline s16 ssat16(s32 v) {
    if (v > 32767)
        return 32767;
    if (v < -32768)
        return -32768;
    return (s16)v;
}

u32 custom_log_gamma_select(u32 is_photo, u32 p_record, const u8 *sb) {
    if (is_photo != 0u || p_record == 0u || !sb)
        return p_record;
    u32 mode = *CUSTOM_LOG_MODE;
    if (mode == 0u || mode > CUSTOM_LOG_MODE_MAX)
        return p_record;
    if (*CP_DESIRED_PP_EN == 0u)
        return p_record;
    u32 gamma_tbl_no = *(const u32 *)(const void *)(sb + 0x2Cu);
    if (gamma_tbl_no != 31u)
        return p_record;
    u32 ctx = (u32)sb[0x34u];
    if (ctx >= CUSTOM_LOG_GAMMA_CTXS)
        return p_record;
    u32 g_idx = (mode == CUSTOM_LOG_MODE_FUJI_FLOG2C) ? 3u : (mode - 1u);
    return (u32)(uintptr_t)&k_custom_log_gamma[g_idx][ctx][0];
}

u32 custom_log_matrix_try(s16 *out_mat9, const u8 *in_ctx) {
    if (!out_mat9 || !in_ctx)
        return 0u;
    u32 sel = (u32)in_ctx[0x0Au];
    if (sel != 0x25u && sel != 0x11u)
        return 0u;
    u32 mode = *CUSTOM_LOG_MODE;
    if (mode == 0u || mode > CUSTOM_LOG_MODE_MAX)
        return 0u;
    if (*CP_DESIRED_PP_EN == 0u)
        return 0u;

    const s16 (*tbl)[6] = k_custom_log_matrix[mode - 1u];
    const s32 *bp = IQ_MAT_BP_PTR;
    s32 x = *(const s32 *)(const void *)(in_ctx + 0u);
    u32 idx = 0u;
    while (idx < CUSTOM_LOG_MAT_ILLUMS) {
        if (x >= bp[idx])
            break;
        ++idx;
    }

    s16 v[6];
    for (u32 j = 0u; j < 6u; ++j) {
        if (idx == 0u) {
            v[j] = tbl[0][j];
        } else if (idx >= CUSTOM_LOG_MAT_ILLUMS) {
            v[j] = tbl[CUSTOM_LOG_MAT_ILLUMS - 1u][j];
        } else {
            s32 y = CP_MAT_INTERP(x, bp[idx - 1u], bp[idx],
                                  (s32)tbl[idx - 1u][j], (s32)tbl[idx][j]);
            v[j] = ssat16(y);
        }
    }

    u16 d0 = *(const u16 *)(const void *)(in_ctx + 4u);
    u16 d1 = *(const u16 *)(const void *)(in_ctx + 6u);
    u16 d2 = *(const u16 *)(const void *)(in_ctx + 8u);
    out_mat9[0] = (s16)((s32)d0 + (s32)v[0] + (s32)v[1]);
    out_mat9[1] = (s16)(-(s32)v[0]);
    out_mat9[2] = (s16)(-(s32)v[1]);
    out_mat9[3] = (s16)(-(s32)v[2]);
    out_mat9[4] = (s16)((s32)d1 + (s32)v[2] + (s32)v[3]);
    out_mat9[5] = (s16)(-(s32)v[3]);
    out_mat9[6] = (s16)(-(s32)v[4]);
    out_mat9[7] = (s16)(-(s32)v[5]);
    out_mat9[8] = (s16)((s32)d2 + (s32)v[4] + (s32)v[5]);
    return 1u;
}
