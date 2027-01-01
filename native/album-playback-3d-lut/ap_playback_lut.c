/* Apache-2.0 / GPL-3.0. Album Movie Playback Real-Time 17^3 3D-LUT Controller.
 *
 * Bridges A7M4 Album Movie Playback (appFw.so) to Sony's live CP InfraBB -> VEF
 * PathProcessPbResize 3D-LUT pipeline (QID 0x92840747, cmds 0x0166/0x0167/0x0165/0x0162):
 *   - Strictly gated to true Album Playback (g_shoot_mode 0x7FDB4B8 == 4 PLAY_STILL ||
 *     5 PLAY_MOVIE_STREAM, never Live Rec 2/3) AND Log clip gamma (g_pb_gamma_enum
 *     0x8003360 == 0xB S-Log3/ARRI/RED || 0xC S-Log2) AND Movie clips (g_pb_content_info[0] == 1 || 2)
 *     AND Display LUT ON (g_display_lut == 0).
 *   - Priority 1 (Embedded LUT metadata, b_isLutDataEmbedded != 0 at +0xFFC / filename +0xFFD):
 *       1) Built-in preset cube names (SL3SG3Ctos709 / SL3SG3tos709 / SL3SG3CtoR709-800 / SL3SG3toR709-800)
 *       2) Matching registered User LUT slot 1..16 (/log/lut/LUT%03d.LUT -> Playback DMM 0x62A dword_8A8B114)
 *       3) External SD sidecar /PRIVATE/M4ROOT/GENERAL/LUT/<name>.cube uploaded by Sony sequence_embedded_lut_apply
 *   - Priority 2 (S-Log3 / S-Log3.Cine movie without embedded LUT, CaptureGammaEquation 0x54 / 0x55 at +0xACC):
 *       Applies active Select LUT (g_select_lut: 1=s709, 2=709(800%), 3..18=User1..16 if slot exists);
 *       leaves S-Log3 pass-through (0) or empty User slot bypassed.
 *   - Non-Log movies (Rec.709 / HLG / S-Cinetone / Standard), Still Photos, Thumbnail Index,
 *     Display LUT OFF, and Shooting Mode ALWAYS force VEF LUT OFF ({0,0,0,0}) cleanly.
 *
 * Freestanding AArch64 C: zero .data, zero relocs, zero forbidden strings, 100% ASLR-safe.
 */
#include <stdint.h>
#include "ap_common_util.h"

typedef uint32_t u32;
typedef uint64_t u64;
typedef int32_t  s32;

/* Stock appFw.so InfraBB IPC & DMM helpers (bound via module.ld) */
extern void ap_bb_ipc_send(u32 qid, const void *msg, u32 msg_len, void *reply, u32 reply_len);
extern u32  ap_bb_ipc_err(u32 raw_status);
extern u32  ap_send_lut_dmm(u32 sel, u32 exist, u32 *out_h, u32 *out_sz);
extern u32  native_send_lut_dmm_buf(void *lut_buf);
extern void ap_lut_send_vef_bypass(u32 bypass);

/* Stock appFw.so model globals (bound via module.ld) */
extern volatile u32     dword_8A8B0FC;        /* 0x8A8B0FC: DMM 0x62A CP-side LUT handle (idx 1, DMA dst) */
extern volatile u32     dword_8A8B114;        /* 0x8A8B114: DMM 0x62A AP-side staging handle (idx 0, DMA src) */
extern volatile u32     g_shoot_mode;         /* 0x7FDB4B8: true model::system_mode_t (2=REC_STILL, 3=REC_MOVIE, 4=PLAY_STILL, 5=PLAY_MOVIE_STREAM, 6=THUMBNAIL) */
extern volatile u32     g_pb_gamma_enum;      /* 0x8003360: PRM 0x10FB decoded PB clip gamma (0xB=S-Log3/ARRI/RED, 0xC=S-Log2, 0xE=HLG, 0x15=Unknown) */
extern volatile u32     g_display_lut;        /* 0x7FF1908: PRM 2068 (0=ON, 1=OFF) */
extern volatile u32     g_select_lut;         /* 0x7FEEAF8: 0=S-Log3, 1=s709, 2=709(800%), 3..18=User1..16 */
extern volatile u32     g_setting_gamut;      /* 0x7FEC798: 0=SG3.Cine, 1=SG3, 2=sub */
extern volatile u32     g_setting_gamut2;     /* 0x7FEC7A0: sub gamut when primary==2 */
extern volatile u32     g_exist_user_lut[];   /* 0x806A250: u32[16] (1=exists) */
extern volatile u32     g_user_lut_gamut[];   /* 0x806C3E8: u32[16] (1=SG3.Cine, 0=SG3) */
extern volatile uint8_t g_user_lut_name[];    /* 0x806A7C8: 16 x 64-byte slot names */
extern volatile uint8_t g_pb_content_info[];  /* 0x7FCE108: active playback content_info */

enum {
    INFRABB_QID          = 0x92840747u,
    INFRABB_TYPE         = 0x200Du,
    INFRABB_FLAGS        = 0x8001u,
    CMD_VIDEO_SET_LUT    = 0x0162u,
    CMD_VIDEO_SET_LOOK   = 0x0165u,
    CMD_VIDEO_SET_GAMUT  = 0x0166u,
    CMD_VIDEO_SET_BASE   = 0x0167u,
    /* Verified from CP SendVEF_PathSetLookname (0x1a6a5c) + VEF table 0x00b85850 + CP_GET_LOOKNAME (0x458d68):
     *   CMD 0x0166 InputGamut: 0 = S-Gamut3, 1 = S-Gamut3.Cine
     *   CMD 0x0165 Preset look_id: 2 = 709(800%) [mlut 2/10], 3 = s709 [mlut 3/11]; User: is_user=1, look_id=0 [mlut 6/12] */
    CP_GAMUT_SG3         = 0u,
    CP_GAMUT_SG3_CINE    = 1u,
    CP_LOOK_709_800      = 2u,
    CP_LOOK_S709         = 3u,
    PB_USER_LUT_BYTES    = 0xBB80u, /* 17^3 * 3 * 3 + pad = 48000 B (exact CP k60_mlut_user_lut check) */
    PB_USER_LUT_MIN_SZ   = 48124u,  /* 48000 B LUT + 124 B config trailer */
    CI_OFF_TYPE          = 0x000u,  /* u32: 0=Still, 1/2=Movie (set_select_out_param 0x36127e0) */
    CI_OFF_GAMMA_EQ      = 0xACCu,  /* u32: CaptureGammaEquation (0x54=S-Log3, 0x55=S-Log3.Cine) */
    CI_OFF_COLOR_PRIM    = 0xAD0u,  /* u32: ColorPrimaries (0x34=S-Gamut3, 0x35=S-Gamut3.Cine) */
    CI_OFF_LUT_EMBEDDED  = 0xFFCu,  /* u8:  b_isLutDataEmbedded (0/1) */
    CI_OFF_LUT_FILENAME  = 0xFFDu,  /* char[64]: embedded LUT filename */
    GAMMA_USER1_LOGC3    = 0x41u,   /* ARRI LogC3 / AWG3 (libmpr SetFirstMetaForNRT) */
    GAMMA_USER2_LOG3G10  = 0x42u,   /* RED Log3G10 / RWG (libmpr SetFirstMetaForNRT) */
    GAMMA_USER3_VLOG     = 0x43u,   /* Panasonic V-Log / V-Gamut (libmpr SetFirstMetaForNRT) */
    GAMMA_USER4_FLOG2    = 0x44u,   /* FUJIFILM F-Log2 / F-Gamut (libmpr SetFirstMetaForNRT) */
    GAMMA_USER5_FLOG2C   = 0x45u,   /* FUJIFILM F-Log2 C / F-Gamut C (libmpr SetFirstMetaForNRT) */
    GAMMA_SLOG3          = 0x54u,   /* libmpr 0x10eae8 -> 0x11016c (Sony UL 06.04) */
    GAMMA_SLOG3_CINE     = 0x55u,   /* libmpr 0x10eaf0 -> 0x10eaf8 (Sony UL 06.05) */
    PRIM_SGAMUT3         = 0x34u,   /* libmpr 0x10ffa4 (Sony UL 03.01.04) */
    PRIM_SGAMUT3_CINE    = 0x35u,   /* libmpr 0x10ffac (Sony UL 03.01.05) */
    USER_LUT_SLOTS       = 16u,
    USER_LUT_NAME_STRIDE = 64u,
};

/* All module state is zero-initialized in unified RW PT_LOAD[27] .bss */
static u32     g_pblut_sent_valid;
static u32     g_pblut_sent_on;
static u32     g_pblut_sent_gamut;
static u32     g_pblut_sent_is_user;
static u32     g_pblut_sent_look;
static u32     g_pblut_sent_handle;
static u32     g_pblut_sent_user_key;
static u32     g_pblut_base_sent;
static u32     g_pblut_dmm_slot_key;
static u32     g_pblut_ext_valid;
static u32     g_pblut_ext_handle;
static u32     g_pblut_ext_gen;
static uint8_t g_pblut_ext_name[64];

static __attribute__((noinline)) u32 is_playback_mode(void)
{
    return ((g_shoot_mode - 4u) <= 1u && (g_pb_gamma_enum - 0xBu) <= 1u) ? 1u : 0u;
}

static inline u32 rd_ci_u32(u32 off)
{
    return *(const volatile u32 *)(g_pb_content_info + off);
}

static u32 bb_send_msg(const void *msg, u32 len)
{
    u32 reply[3] = { 0u, 0u, 0u };
    ap_bb_ipc_send(INFRABB_QID, msg, len, reply, 12u);
    return ap_bb_ipc_err(reply[2]);
}

static void bb_fill_hdr(uint8_t *buf, u32 cmd_id, u32 total_len)
{
    buf[0] = (uint8_t)(INFRABB_TYPE & 0xFFu);
    buf[1] = (uint8_t)(INFRABB_TYPE >> 8);
    buf[2] = (uint8_t)(cmd_id & 0xFFu);
    buf[3] = (uint8_t)(cmd_id >> 8);
    buf[4] = (uint8_t)(total_len & 0xFFu);
    buf[5] = (uint8_t)(total_len >> 8);
    buf[6] = (uint8_t)(INFRABB_FLAGS & 0xFFu);
    buf[7] = (uint8_t)(INFRABB_FLAGS >> 8);
}

static u32 bb_send_input_gamut(u32 gamut)
{
    uint8_t msg[12];
    for (u32 i = 0u; i < sizeof(msg); ++i) msg[i] = 0u;
    bb_fill_hdr(msg, CMD_VIDEO_SET_GAMUT, 10u);
    msg[8] = (uint8_t)(gamut ? 1u : 0u);
    msg[9] = 0u;
    return bb_send_msg(msg, 10u);
}

static u32 bb_send_base_setting(u32 b0, u32 b1)
{
    uint8_t msg[12];
    for (u32 i = 0u; i < sizeof(msg); ++i) msg[i] = 0u;
    bb_fill_hdr(msg, CMD_VIDEO_SET_BASE, 10u);
    msg[8] = (uint8_t)(b0 ? 1u : 0u);
    msg[9] = (uint8_t)(b1 ? 1u : 0u);
    return bb_send_msg(msg, 10u);
}

static u32 bb_send_lookname(u32 is_user, u32 look_id, u32 dmm_handle, u32 lut_size)
{
    union {
        u32     w[5];
        uint8_t b[20];
    } msg;
    for (u32 i = 0u; i < 5u; ++i) msg.w[i] = 0u;
    bb_fill_hdr(msg.b, CMD_VIDEO_SET_LOOK, 20u);
    msg.b[8]  = (uint8_t)(is_user ? 1u : 0u);
    msg.b[9]  = (uint8_t)(look_id & 0xFFu);
    msg.w[3]  = dmm_handle;
    msg.w[4]  = lut_size;
    return bb_send_msg(msg.b, 20u);
}

static u32 bb_send_set_lut(u32 panel_evf, u32 main_out, u32 sub_out)
{
    uint8_t msg[12];
    for (u32 i = 0u; i < sizeof(msg); ++i) msg[i] = 0u;
    bb_fill_hdr(msg, CMD_VIDEO_SET_LUT, 12u);
    msg[8]  = 0u; /* InternalRec: always 0 during playback */
    msg[9]  = (uint8_t)(panel_evf ? 1u : 0u);
    msg[10] = (uint8_t)(main_out ? 1u : 0u);
    msg[11] = (uint8_t)(sub_out ? 1u : 0u);
    return bb_send_msg(msg, 12u);
}

static u32 str_eq_64(const uint8_t *a, const char *b)
{
    for (u32 i = 0u; i < 64u; ++i) {
        uint8_t ca = a[i];
        uint8_t cb = (uint8_t)b[i];
        if (ca != cb)
            return 0u;
        if (ca == 0u)
            return 1u;
    }
    return 1u;
}

static u32 str_eq_u8_64(const uint8_t *a, const uint8_t *b)
{
    for (u32 i = 0u; i < 64u; ++i) {
        if (a[i] != b[i])
            return 0u;
        if (a[i] == 0u)
            return 1u;
    }
    return 1u;
}

/* Compare embedded filename (may include ".cube") against registered User LUT slot name
 * (which may omit or include ".cube", matching Sony's slot naming convention). */
static u32 match_user_lut_name(const uint8_t *embedded, const uint8_t *slot_name)
{
    if (!embedded[0] || !slot_name[0])
        return 0u;
    if (str_eq_u8_64(embedded, slot_name))
        return 1u;
    u32 i = 0u;
    while (i < 58u && slot_name[i] != 0u && embedded[i] == slot_name[i])
        ++i;
    if (slot_name[i] == 0u &&
        embedded[i] == '.' &&
        (embedded[i + 1u] == 'c' || embedded[i + 1u] == 'C') &&
        (embedded[i + 2u] == 'u' || embedded[i + 2u] == 'U') &&
        (embedded[i + 3u] == 'b' || embedded[i + 3u] == 'B') &&
        (embedded[i + 4u] == 'e' || embedded[i + 4u] == 'E') &&
        embedded[i + 5u] == 0u)
        return 1u;
    return 0u;
}

static void copy_name_64(uint8_t dst[64], const volatile uint8_t *src)
{
    u32 i = 0u;
    for (; i < 63u; ++i) {
        uint8_t c = src[i];
        dst[i] = c;
        if (c == 0u)
            break;
    }
    for (; i < 64u; ++i)
        dst[i] = 0u;
}

static u32 resolve_clip_gamut(u32 fallback_cp_gamut)
{
    u32 prim = rd_ci_u32(CI_OFF_COLOR_PRIM);
    if (prim == PRIM_SGAMUT3_CINE)
        return CP_GAMUT_SG3_CINE; /* CP VIDEO_SET_INPUT_GAMUT: 1 = S-Gamut3.Cine */
    if (prim == PRIM_SGAMUT3)
        return CP_GAMUT_SG3;      /* CP VIDEO_SET_INPUT_GAMUT: 0 = S-Gamut3 */
    return fallback_cp_gamut ? CP_GAMUT_SG3_CINE : CP_GAMUT_SG3;
}

static u32 resolve_menu_rec_gamut(void)
{
    u32 g = g_setting_gamut;
    if (g == 2u)
        g = g_setting_gamut2;
    /* AP menu PRMID 1439: 0 = S-Gamut3.Cine -> CP 1; 1 = S-Gamut3 -> CP 0 */
    return (g == 1u) ? CP_GAMUT_SG3 : CP_GAMUT_SG3_CINE;
}

/* Commit desired Playback LUT state to CP InfraBB with exact ordering (0x0166 -> 0x0167 -> 0x0165 -> 0x0162)
 * and deduplication cache so repeated sync calls emit zero redundant IPCs.
 * user_mode: 0 = preset, 1 = Sony S-Log3 User LUT (vef_bypass_l1d=0), 2 = ARRI 0x41/RED 0x42 User LUT (vef_bypass_l1d=1). */
static void commit_pblut_state(u32 on, u32 gamut, u32 user_mode, u32 look_id,
                               u32 dmm_handle, u32 user_key, u32 force_refresh)
{
    if (!on) {
        if (g_pblut_sent_on || (force_refresh && g_pblut_sent_valid)) {
            (void)bb_send_set_lut(0u, 0u, 0u);
        }
        if (g_pblut_sent_is_user > 1u) {
            ap_lut_send_vef_bypass(0u);
            g_pblut_sent_is_user = 0u;
        }
        g_pblut_sent_valid = 1u;
        g_pblut_sent_on = 0u;
        return;
    }

    u32 is_user = (user_mode != 0u) ? 1u : 0u;
    u32 vef_bypass = (user_mode > 1u) ? 1u : 0u;
    u32 need_cfg = force_refresh ||
                   !g_pblut_sent_valid ||
                   !g_pblut_base_sent ||
                   g_pblut_sent_gamut != gamut ||
                   g_pblut_sent_is_user != user_mode ||
                   g_pblut_sent_look != look_id ||
                   g_pblut_sent_handle != dmm_handle ||
                   g_pblut_sent_user_key != user_key;

    if (need_cfg) {
        if (is_user || g_pblut_sent_is_user > 1u)
            ap_lut_send_vef_bypass(vef_bypass);
        (void)bb_send_input_gamut(gamut);
        if (!g_pblut_base_sent || force_refresh) {
            (void)bb_send_base_setting(0u, 0u);
            g_pblut_base_sent = 1u;
        }
        (void)bb_send_lookname(is_user, look_id, is_user ? dmm_handle : 0u,
                               is_user ? PB_USER_LUT_BYTES : 0u);
        g_pblut_sent_gamut    = gamut;
        g_pblut_sent_is_user  = user_mode;
        g_pblut_sent_look     = look_id;
        g_pblut_sent_handle   = dmm_handle;
        g_pblut_sent_user_key = user_key;
    }

    if (!g_pblut_sent_on || need_cfg) {
        (void)bb_send_set_lut(1u, 1u, 1u);
    }
    g_pblut_sent_valid = 1u;
    g_pblut_sent_on    = 1u;
}

static u32 load_user_slot_to_pb_dmm(u32 sel_3_to_18, u32 force_reload, u32 *out_handle)
{
    u32 key = 0x100u + (sel_3_to_18 - 3u);
    if (!force_reload && g_pblut_dmm_slot_key == key &&
        dword_8A8B0FC != 0u && dword_8A8B114 != 0u) {
        *out_handle = dword_8A8B0FC;
        return 1u;
    }
    u32 h = 0u, sz = 0u;
    ap_util_ensure_dmm62a();
    if (!ap_send_lut_dmm(sel_3_to_18, 1u, &h, &sz)) {
        g_pblut_dmm_slot_key = 0u;
        return 0u;
    }
    if (!h)
        h = dword_8A8B0FC;
    if (!h || sz < PB_USER_LUT_MIN_SZ) {
        g_pblut_dmm_slot_key = 0u;
        return 0u;
    }
    g_pblut_dmm_slot_key = key;
    *out_handle = h;
    return 1u;
}

/* Invalidate cached DMM slot key when a registered User LUT slot is deleted/replaced. */
void ap_pblut_invalidate_dmm_cache(void)
{
    g_pblut_dmm_slot_key = 0u;
}

/* Reset all cached playback LUT state on STR resume / power-on (0 IPCs while CP wakes). */
void ap_pblut_on_power_on(void)
{
    g_pblut_sent_valid    = 0u;
    g_pblut_sent_on       = 0u;
    g_pblut_sent_gamut    = 0u;
    g_pblut_sent_is_user  = 0u;
    g_pblut_sent_look     = 0u;
    g_pblut_sent_handle   = 0u;
    g_pblut_sent_user_key = 0u;
    g_pblut_base_sent     = 0u;
    g_pblut_dmm_slot_key  = 0u;
    g_pblut_ext_valid     = 0u;
    g_pblut_ext_handle    = 0u;
    g_pblut_ext_gen       = 0u;
    for (u32 i = 0u; i < 64u; ++i)
        g_pblut_ext_name[i] = 0u;
}

/* Turn VEF Playback LUT OFF cleanly when leaving Playback mode / entering Shooting mode.
 * Zero IPCs and zero external model reads if Playback LUT was never activated! */
void ap_pblut_force_off(void)
{
    if (g_pblut_sent_on) {
        (void)bb_send_set_lut(0u, 0u, 0u);
    }
    if (g_pblut_sent_is_user > 1u) {
        ap_lut_send_vef_bypass(0u);
    }
    g_pblut_sent_on      = 0u;
    g_pblut_sent_valid   = 0u;
    g_pblut_sent_is_user = 0u;
    g_pblut_dmm_slot_key = 0u;
    g_pblut_ext_valid    = 0u;
}

/* Evaluate live Album Playback clip metadata & LUT settings, and synchronize CP VEF. */
void ap_pblut_sync(u32 force_refresh)
{
    if (!is_playback_mode()) {
        ap_pblut_force_off();
        return;
    }

    /* Master Display LUT viewing toggle (PRMID 2068: 0=ON, 1=OFF). */
    if (g_display_lut != 0u) {
        commit_pblut_state(0u, 0u, 0u, 0u, 0u, 0u, force_refresh);
        return;
    }

    /* Strictly Movie clips only (0=Still Photo, 1/2=Movie). Never apply to Still Photos! */
    u32 ctype = rd_ci_u32(CI_OFF_TYPE);
    if (ctype != 1u && ctype != 2u) {
        commit_pblut_state(0u, 0u, 0u, 0u, 0u, 0u, force_refresh);
        return;
    }

    u32 gamma = rd_ci_u32(CI_OFF_GAMMA_EQ);
    u32 is_slog3 = (gamma == GAMMA_SLOG3 || gamma == GAMMA_SLOG3_CINE) ? 1u : 0u;
    u32 is_custom_log = ((gamma - GAMMA_USER1_LOGC3) <= (GAMMA_USER5_FLOG2C - GAMMA_USER1_LOGC3)) ? 1u : 0u;
    u32 b_embedded = (u32)g_pb_content_info[CI_OFF_LUT_EMBEDDED];

    /* Priority 1: Embedded LUT metadata (sidecar/registered User LUT or built-in preset). */
    if (b_embedded != 0u) {
        uint8_t fname[64];
        copy_name_64(fname, g_pb_content_info + CI_OFF_LUT_FILENAME);

        if (!is_custom_log) {
            if (str_eq_64(fname, "SL3SG3Ctos709.cube")) {
                commit_pblut_state(1u, CP_GAMUT_SG3_CINE, 0u, CP_LOOK_S709, 0u, 0u, force_refresh);
                return;
            }
            if (str_eq_64(fname, "SL3SG3tos709.cube")) {
                commit_pblut_state(1u, CP_GAMUT_SG3, 0u, CP_LOOK_S709, 0u, 0u, force_refresh);
                return;
            }
            if (str_eq_64(fname, "SL3SG3CtoR709-800.cube")) {
                commit_pblut_state(1u, CP_GAMUT_SG3_CINE, 0u, CP_LOOK_709_800, 0u, 0u, force_refresh);
                return;
            }
            if (str_eq_64(fname, "SL3SG3toR709-800.cube")) {
                commit_pblut_state(1u, CP_GAMUT_SG3, 0u, CP_LOOK_709_800, 0u, 0u, force_refresh);
                return;
            }
        }

        /* Check registered User LUT slots 1..16 (indices 0..15). */
        for (u32 i = 0u; i < USER_LUT_SLOTS; ++i) {
            if (g_exist_user_lut[i] != 1u)
                continue;
            uint8_t sname[64];
            copy_name_64(sname, g_user_lut_name + i * USER_LUT_NAME_STRIDE);
            if (!match_user_lut_name(fname, sname))
                continue;
            u32 h = 0u;
            if (load_user_slot_to_pb_dmm(i + 3u, force_refresh, &h)) {
                /* g_user_lut_gamut[i]: 1=SG3.Cine -> CP 1; 0=SG3 -> CP 0.
                 * Custom LogC3/Log3G10 clips force CP_GAMUT_SG3 (0 -> lookname 12). */
                u32 fb_gamut = (g_user_lut_gamut[i] == 1u) ? CP_GAMUT_SG3_CINE : CP_GAMUT_SG3;
                u32 gamut = is_custom_log ? CP_GAMUT_SG3 : resolve_clip_gamut(fb_gamut);
                commit_pblut_state(1u, gamut, 1u + is_custom_log, 0u, h, 0x100u + i, force_refresh);
                return;
            }
            break;
        }

        /* External SD sidecar /PRIVATE/M4ROOT/GENERAL/LUT/<name>.cube loaded by sequence_embedded_lut_apply. */
        if (g_pblut_ext_valid && g_pblut_ext_handle && str_eq_u8_64(fname, g_pblut_ext_name)) {
            u32 fb_gamut = (gamma == GAMMA_SLOG3_CINE) ? CP_GAMUT_SG3_CINE : resolve_menu_rec_gamut();
            u32 gamut = is_custom_log ? CP_GAMUT_SG3 : resolve_clip_gamut(fb_gamut);
            commit_pblut_state(1u, gamut, 1u + is_custom_log, 0u, g_pblut_ext_handle,
                               0x20000u + g_pblut_ext_gen, force_refresh);
            return;
        }
    }

    /* Priority 2: Log movie (S-Log3 / S-Log3.Cine / ARRI LogC3 / RED Log3G10) -> active Select LUT. */
    if (!is_slog3 && !is_custom_log) {
        commit_pblut_state(0u, 0u, 0u, 0u, 0u, 0u, force_refresh);
        return;
    }

    u32 sel = g_select_lut;
    if (!is_custom_log && (sel == 1u || sel == 2u)) {
        u32 fb_gamut = (gamma == GAMMA_SLOG3_CINE) ? CP_GAMUT_SG3_CINE : resolve_menu_rec_gamut();
        u32 gamut = resolve_clip_gamut(fb_gamut);
        u32 cp_look = (sel == 1u) ? CP_LOOK_S709 : CP_LOOK_709_800;
        commit_pblut_state(1u, gamut, 0u, cp_look, 0u, 0u, force_refresh);
        return;
    }
    if (sel >= 3u && sel <= 18u) {
        u32 idx = sel - 3u;
        if (g_exist_user_lut[idx] == 1u) {
            u32 h = 0u;
            if (load_user_slot_to_pb_dmm(sel, force_refresh, &h)) {
                u32 fb_gamut = (g_user_lut_gamut[idx] == 1u) ? CP_GAMUT_SG3_CINE : CP_GAMUT_SG3;
                u32 gamut = is_custom_log ? CP_GAMUT_SG3 : resolve_clip_gamut(fb_gamut);
                commit_pblut_state(1u, gamut, 1u + is_custom_log, 0u, h, 0x100u + idx, force_refresh);
                return;
            }
        }
    }

    /* S-Log3 pass-through (sel == 0) or empty User LUT slot -> bypass cleanly. */
    commit_pblut_state(0u, 0u, 0u, 0u, 0u, 0u, force_refresh);
}

/* Pre-arm VEF LUT right before mpr::PbStart (called from playback_guard.c when clip passes width guard). */
void ap_pblut_on_pb_start(void)
{
    if (!is_playback_mode())
        return;
    ap_pblut_sync(1u);
}

/* Wrapper at 0x31C4044 inside Sony's sequence_embedded_lut_apply::run (bl 0x313a310):
 * Ensures DMM 0x62A Shooting+Playback handles are opened even on cold-boot -> Album playback! */
u32 port_pblut_send_lut_dmm(void *lut_buf)
{
    g_pblut_dmm_slot_key = 0u;
    ap_util_ensure_dmm62a();
    return native_send_lut_dmm_buf(lut_buf);
}

/* ============================================================================
 * Replacements for Sony's 3 active infra_wrapper_bb stubs in appFw.so
 * (0x35BF0F4 & 0x35BF0FC remain stock `str wzr, [x1]; ret` no-ops):
 *   0x35BF0D4 -> ap_bb_set_lut
 *   0x35BF0E4 -> ap_bb_set_lookname
 *   0x35BF358 -> ap_bb_seq1c5_sync (called by seq 0x1c5 on every playback clip/mode transition)
 * ============================================================================ */

void ap_bb_set_lut(const u32 *in, u32 *err)
{
    (void)in;
    if (err) *err = 0u;
    if (!is_playback_mode()) {
        ap_pblut_force_off();
        return;
    }
    ap_pblut_sync(0u);
}

void ap_bb_set_lookname(const u32 *in, u32 *err)
{
    if (err) *err = 0u;
    if (!is_playback_mode())
        return;

    /* Capture external SD .cube uploads from sequence_embedded_lut_apply (0x31c4090):
     * in[0] = look_sel (1=s709, 2=709-800%, 3..18=User), in[1] = CP DMM 0x62A handle (dword_8A8B0FC),
     * in[2] = size (0xBBFC/0xBB80, or 0 with in[4]==0xBB80 if HQ). */
    if (in && in[0] >= 3u && in[1] != 0u && (in[2] >= PB_USER_LUT_BYTES || in[4] == PB_USER_LUT_BYTES)) {
        g_pblut_dmm_slot_key = 0u;
        g_pblut_ext_handle   = in[1];
        g_pblut_ext_gen      = g_pblut_ext_gen + 1u;
        copy_name_64(g_pblut_ext_name, g_pb_content_info + CI_OFF_LUT_FILENAME);
        g_pblut_ext_valid    = 1u;
    }
    ap_pblut_sync(0u);
}

void ap_bb_seq1c5_sync(const u32 *in, u32 *err)
{
    if (err) *err = 0u;
    u32 is_pb = (in && ((const uint8_t *)in)[4] != 0u) ? 1u : 0u;
    if (!is_pb || !is_playback_mode()) {
        ap_pblut_force_off();
        return;
    }
    ap_pblut_sync(0u);
}
