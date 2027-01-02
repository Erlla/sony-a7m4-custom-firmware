/* Apache-2.0 / GPL-3.0. AP -> CP Native 17^3 VFX MLUT UIPC sender & S-Log3 ISP sync bridge.
 * Ported from xcsilent/a7iv-video-extensions (commit 32c744a) into main's unified PT_LOAD[26]/PT_LOAD[27]
 * pure firmware-branch module (zero dead-slot fragmentation, 100% ASLR-safe PC-relative addressing):
 *
 * 1. Replaces compiled-out no-op stubs (0x35E7A60 SetDisplayLut, 0x35E7A68 SetLutParam,
 *    0x35E7A70 ApplyLut, 0x35E7A78 SetUserLut) with 56-byte 'LUT1' UIPC messages to CP Task 160 (0x92AE085A).
 * 2. Synchronizes CP ISP Picture Profile (0x4056), Creative Look (0x402F), DRO (0x4010),
 *    and S-Log3 Base ISO (0x4029 pp_min=20/ISO 800, pp_max=41/ISO 102400) across BOTH
 *    single-command updates AND bulk mode/playback-return sync (0x4063, 0x35ED960)
 *    using live AP model globals (zero stale-cache race across Photo <-> Movie/S&Q or Playback <-> Rec):
 *      - Active when Movie/S&Q dial (!DirectRec, 3 <= shoot_mode <= 6) AND (log_shooting != 0 || 12 <= pp <= 15).
 *      - Leaves Photo mode (shoot_mode < 3), Direct Rec from Photo, and normal Movie (Log OFF, PP < 12) untouched.
 */
#include <stdint.h>
#include "ap_common_util.h"
#include "og_fw_sync.h"

typedef uint32_t u32;
typedef uint64_t u64;
typedef int32_t  s32;

extern s32  osal_valloc_msg_wait(u32 qid, void **msg, u32 sz, u32 tmo);
extern s32  osal_snd_msg(u32 qid, void *msg);
extern s32  osal_free_msg(u32 qid, void *msg);
extern u32  ap_next_seq_token(void);
extern void ap_uipc_trace(u32 cmd_id, const void *payload, u64 sz);
extern s32  ap_infra_exec_wait(u32 dest, const void *cmd, u64 cmd_sz, u32 api_id, void *reply, u64 reply_sz);
extern void ap_bulk4063_detail(const u32 *input, u32 *status);
extern u32  ap_dmm62a_open(void);
extern u32  ap_send_lut_dmm(u32 sel, u32 exist, u32 *out_h, u32 *out_sz);
extern void lut_n6_capture(const u32 *tuple);
extern void ap_log_print_37258d4(const char *fmt, u32 arg);
extern s32  libc_remove(const char *path);
extern void native_caution_guard_enter(void *guard);
extern void native_dial_inhibit_caution(void *guard);
extern void native_caution_guard_leave(void *guard);
extern void native_shoot_open_screen(void *ctrl, const u32 *open_scr, const u32 *ret_scr);
extern void ap_pblut_sync(u32 force_refresh);
extern void ap_pblut_force_off(void);

extern volatile u32 lut_n6_context_sequence; /* 0x08F77400 */
extern volatile u32 lut_n6_context_words[3]; /* 0x08F77404..0x08F7740C */
extern volatile u32 lut_n6_domain_ok;        /* 0x08F77410 */

extern volatile u32 dword_8A8B0FC;
extern volatile u32 dword_8A8B114;
extern volatile u64 qword_8A8B100;
/* Live AP model globals (verified from SetLut_ctor 0x3231984 / ISO ctor 0x3222FEC / getters) */
extern volatile u32 g_shoot_mode;         /* 0x7FDB4B8: model::system_mode_t (2=REC_STILL, 3=REC_MOVIE/S&Q, 4=PLAY_STILL, 5=PLAY_MOVIE_STREAM, 6=THUMBNAIL) */
extern volatile u32 g_direct_rec;         /* 0x7FE28D8: 0=Direct Rec ON (from Photo), 1=OFF */
extern volatile u32 g_still_movie_switch; /* 0x8002328: 0=Still dial, 1=Movie/S&Q dial */
extern volatile u32 g_log_shooting;       /* 0x7FEC770: 0=OFF, 1=Flexible ISO */
extern volatile u32 g_setting_gamut;      /* 0x7FEC798: 0=SG3.Cine, 1=SG3, 2=sub */
extern volatile u32 g_setting_gamut2;     /* 0x7FEC7A0: sub gamut when primary==2 */
extern volatile u32 g_display_lut;        /* 0x7FF1908: Display LUT (PRMID 2068: 0=ON, 1=OFF) */
extern volatile u32 g_iso;                /* 0x7FEE2D8: setting_iso_sensitivity_t (0..41) */
extern volatile u32 g_picture_prof;       /* 0x7FEEAC8: 0=OFF, 1..11=PP, 12..15=PPLUT1..4 */
extern volatile u32 g_select_lut;         /* 0x7FEEAF8: 0=S-Log3, 1=s709, 2=709(800%), 3..18=User1..16 */
extern volatile u32 g_dro_mode;           /* 0x7FEEA50: PRM 0x068F .act DRO mode (0=OFF, 1=ON) */
extern volatile u32 g_dro_level;          /* 0x7FF3C50: DRO level (0=Auto, 1..5=Lv1..Lv5) */
extern volatile u32 g_creative_style_plus;/* 0x7FEEA70: PRM 0x0690 .act style_mode (0..15, 16=OFF, 17..18) */
extern volatile u32 g_creative_look_opt[];/* 0x802CE08: PRM 0x163A..164B .act look_id[18] (0..11) */
extern volatile u32 g_auto_customize_mode;/* 0x80752D0: PRM 0x240B .act (1=Auto Customize / My Image Style) */
extern volatile u32 g_iso_min;            /* 0x802ED68: Auto ISO min (0..41) */
extern volatile u32 g_iso_max;            /* 0x802EE40: Auto ISO max (0..41) */
extern volatile u32 g_exist_user_lut[];   /* 0x806A250: u32[16] */
extern volatile u32 g_user_lut_gamut[];   /* 0x806C3E8: u32[16] (1=SG3.Cine, 0=SG3) */
extern volatile u32 g_pplut_link[];       /* 0x806CF78: 4 slots, stride 0x38 (14 u32) */
extern volatile u32 g_pb_gamma_enum;      /* 0x8003360: PRM 0x10FB decoded PB clip gamma (0xB=S-Log3/ARRI/RED, 0xC=S-Log2) */

/* Owned 4 x u32 zero-initialized state in unified RW PT_LOAD[27] .bss:
 * [2]=sent_on, [3]=last_sent_log_profile (0=Sony, 1=ARRI, 2=RED, 3=V-Log, 4=F-Log2, 5=F-Log2 C) */
volatile u32 g_lut_isp_state[4];
volatile u32 g_log_profile_mode; /* 0=Sony S-Log3, 1=ARRI, 2=RED, 3=V-Log, 4=F-Log2, 5=F-Log2 C */
volatile u32 g_custcl_transition_hold; /* 1 while MR/adapter/4KFF/CDNG transitions hold domain_ok=0 */

/* Main 6.10: Cache Sony's last real (pre-override) Movie/S&Q DRO (0x4010), Creative Look (0x402F),
 * PP1..PP11 (0x4056), and ISO pp_min/pp_max (0x4029) payloads so exiting Log Shooting or PPLUT1..4
 * cleanly restores CP DRO, Creative Look, pre-existing PP1..PP11, and ISO limits! */
static struct {
    uint8_t dro_valid;
    uint8_t cl_valid;
    uint8_t iso_valid;
    uint8_t pp_valid;
    uint8_t dro_val;
    uint8_t cl_val;
    uint8_t iso_pp_id;
    uint8_t iso_pp_min;
    uint8_t iso_pp_max;
    uint8_t pp_id;
    uint8_t cl_sliders_valid;
    uint8_t cl_sliders[7];
    uint8_t pp_payload[48];
} g_saved;

/* v6.16 (#1187): Track last sent LUT1 op=3 DMM tuple (sel, phys, size) so
 * ap_lut_sync_after_mr_load() skips redundant op=3 right after ap_bulk4063_post_lut(),
 * while user LUT slot switches/re-imports, delete, Playback, en=0, and STR suspend always resend. */
static struct {
    u64 phys;
    u32 size;
    u32 sel;
    u32 valid;
} g_last_lut3;

void ap_lut_invalidate_dmm_cache(void)
{
    g_last_lut3.valid = 0u;
}

static void send_lut_words(u32 op, const u32 *src, u32 count, u32 *a2);

static void send_lut3_dmm(u64 phys, u32 sz, u32 sel, u32 dedup_mode, u32 *a2)
{
    u32 same = (g_last_lut3.valid && g_last_lut3.phys == phys &&
                g_last_lut3.size == sz && g_last_lut3.sel == sel) ? 1u : 0u;
    if (dedup_mode == 1u && same) {
        if (a2)
            *a2 = 0u;
        return;
    }
    u32 w[4] = { (u32)phys, (u32)(phys >> 32), sz, (dedup_mode == 2u && same) ? 4u : 0u };
    send_lut_words(3u, w, 4u, a2);
    g_last_lut3.phys  = phys;
    g_last_lut3.size  = sz;
    g_last_lut3.sel   = sel;
    g_last_lut3.valid = (phys && sz) ? 1u : 0u;
}

extern void ap_pblut_invalidate_dmm_cache(void);

#define MLUT_REMOTE_QID 0x92AE085Au
#define MLUT_CTL_MAGIC  0x4C555431u  /* 'LUT1' */
#define INFRA_CP_DEST   0x90030001u

static u32 resolve_live_apply_mode(void);
static u32 resolve_rec_gamut(void);
u32 ap_lut_effective_log_profile(void);
void ap_lut_send_log_profile_now(void);

static void send_lut_words(u32 op, const u32 *src, u32 count, u32 *a2)
{
    if (op == 1u && (count <= 9u || !src || src[9] == 0u))
        g_last_lut3.valid = 0u;
    void *buf = 0;
    if (src && osal_valloc_msg_wait(MLUT_REMOTE_QID, &buf, 0x38u, 1u) == 0 && buf) {
        volatile u32 *m = (volatile u32 *)buf;
        m[0] = MLUT_CTL_MAGIC;
        m[1] = op;
        for (u32 i = 0u; i < 12u; ++i)
            m[2u + i] = (i < count) ? src[i] : 0u;
        if (osal_snd_msg(MLUT_REMOTE_QID, buf) != 0)
            (void)osal_free_msg(MLUT_REMOTE_QID, buf);
    }
    if (a2)
        *a2 = 0u;
}

/* sub_35E7A60 (SetDisplayLut) & sub_35E7A70 (ApplyLut):
 * Sends live CP apply_mode to CP op=2:
 *   0 = PPLUT1..4 (bake LUT into Rec out0 + Monitor out1..3)
 *   1 = Log Shooting ON + Display LUT ON  (Rec out0 pure S-Log3, Monitor out1..3 LUT)
 *   2 = Display LUT OFF / Log Shooting OFF (Rec out0 + Monitor out1..3 pure S-Log3) */
void ap_lut_apply(const u32 *a1, u32 *a2)
{
    (void)a1;
    u32 mode = resolve_live_apply_mode();
    send_lut_words(2u, &mode, 1u, a2);
    if ((g_shoot_mode - 4u) <= 1u)
        ap_pblut_sync(1u);
}

/* sub_35E7A78: SetUserLut(a1, a2) -> resolves DMM 0x62A CP phys + off, sends {lo, hi, sz} to CP op=3 */
static u32 resolve_live_sel(void);

void ap_lut_set_user(const u32 *a1, u32 *a2)
{
    u64 phys = (a1 && a1[2]) ? (qword_8A8B100 + (u64)a1[3]) : 0ULL;
    u32 sz   = (a1 && a1[2]) ? a1[4] : 0u;
    send_lut3_dmm(phys, sz, resolve_live_sel(), 0u, a2);
}

/* Fill exact Sony 48-byte 0x4056 set_param_picture_profile_msg payload (msg+8..msg+55).
 * Matches sub_35E2430 byte-for-byte: on=1 -> PP8/PP9 S-Log3 + S-Gamut3.Cine(11)/S-Gamut3(10);
 * on=0 -> exact PP OFF defaults. */
static void fill_pp_payload(uint8_t *p, u32 on, u32 gamut_cine)
{
    for (u32 i = 0u; i < 48u; ++i)
        p[i] = 0u;
    p[16] = 1u;  /* msg+24: black_gamma_range = Middle */
    p[20] = 4u;  /* msg+28: knee_max_point    = 100% */
    p[21] = 1u;  /* msg+29: knee_sensitivity  = Mid */
    p[22] = 8u;  /* msg+30: knee_point        = 95% */
    p[27] = 2u;  /* msg+35: detail_bw_balance = Type3 */
    p[28] = 7u;  /* msg+36: detail_limit      = 7 */
    if (on) {
        p[0]  = gamut_cine ? 11u : 10u; /* msg+8:  color_mode = S-Gamut3.Cine(11) / S-Gamut3(10) */
        p[18] = 12u;                    /* msg+26: gamma      = S-Log3(12) */
        p[23] = 5u;                     /* msg+31: knee_slope = +5 (matches factory PP8/PP9) */
        p[25] = 0xF9u;                  /* msg+33: detail     = -7 (Sony PP8/PP9 default) */
        p[46] = 1u;                     /* msg+54: pp_enable  = ON */
    }
}

/* Patch 0x4029 ISO payload (6 bytes: [0]=iso, [1]=auto_min, [2]=auto_max, [3]=pp_min, [4]=pp_max, [5]=0)
 * so CP EC sets S-Log3 Base ISO = 800 (dword_FAEA74 = 20) instead of Base ISO 100 (11 -> +3.0 EV bug). */
static void patch_iso_slog3(uint8_t *p)
{
    if (p[1] && p[1] < 20u)
        p[1] = 20u; /* auto_min >= ISO 800 */
    if (p[2] && p[2] < 20u)
        p[2] = 20u; /* auto_max >= ISO 800 */
    p[3] = 20u;     /* pp_min = ISO 800 (CP Base ISO) */
    p[4] = 41u;     /* pp_max = ISO 102400 (matches factory PP8) */
}

/* Exact equivalent of sub_35E2EB0 (iso_sensitivity_convert_to_iso_speed): 0->0, 1..41->v+6 */
static u32 iso_to_wire(u32 v)
{
    return ((v - 1u) < 41u) ? (v + 6u) : 0u;
}

static void fill_iso_payload(uint8_t *p, u32 on)
{
    for (u32 i = 0u; i < 8u; ++i)
        p[i] = 0u;
    p[0] = (uint8_t)iso_to_wire(g_iso);
    p[1] = (uint8_t)iso_to_wire(g_iso_min);
    p[2] = (uint8_t)iso_to_wire(g_iso_max);
    if (on)
        patch_iso_slog3(p);
}

static void send_iso_uipc(u32 tok, u32 on)
{
    union {
        u32 w[4];
        uint8_t b[16];
    } iso;
    iso.w[0] = 0x40290005u;
    iso.w[1] = tok;
    fill_iso_payload(&iso.b[8], on);
    ap_uipc_trace(0x4029u, &iso.b[8], 8u);
    (void)ap_infra_exec_wait(INFRA_CP_DEST, iso.b, 16u, 0u, 0, 0u);
}

static void send_u32_infra(u32 cmd_id, u32 tok, u32 val)
{
    u32 msg[3];
    msg[0] = (cmd_id << 16) | 5u;
    msg[1] = tok;
    msg[2] = val;
    ap_uipc_trace(cmd_id, &msg[2], 4u);
    (void)ap_infra_exec_wait(INFRA_CP_DEST, msg, 12u, 0u, 0, 0u);
}

static void send_iso_uipc_restore(u32 tok, u32 pp)
{
    /* For PP1..PP11, only send 0x4029 if we hold the matching PP's cached pp_min/pp_max;
     * otherwise let Sony's own SetPictureProfile / MR recall sequence own 0x4029! */
    if (pp >= 1u && pp <= 11u && (!g_saved.iso_valid || g_saved.iso_pp_id != pp))
        return;
    union {
        u32 w[4];
        uint8_t b[16];
    } iso;
    iso.w[0] = 0x40290005u;
    iso.w[1] = tok;
    fill_iso_payload(&iso.b[8], 0u);
    if (pp >= 1u && pp <= 11u) {
        iso.b[8u + 3u] = g_saved.iso_pp_min;
        iso.b[8u + 4u] = g_saved.iso_pp_max;
    }
    ap_uipc_trace(0x4029u, &iso.b[8], 8u);
    (void)ap_infra_exec_wait(INFRA_CP_DEST, iso.b, 16u, 0u, 0, 0u);
}

static u32 resolve_live_cl_pair(u32 *out_sm)
{
    u32 sm = g_creative_style_plus;
    if (sm == 16u || sm > 18u)
        return 12u;
    u32 idx = sm - (sm > 16u);
    u32 lk = g_creative_look_opt[idx];
    if (idx >= 16u && !lk)
        lk = idx - 6u; /* matches 0x290e6ac -> 0x9008800 lazy init ([16]->10, [17]->11) */
    if (out_sm)
        *out_sm = sm;
    return lk;
}

static void send_log_isp_restore(u32 pp)
{
    u32 tok = ap_next_seq_token();
    if (pp == 0u || (pp <= 11u && g_saved.pp_valid && g_saved.pp_id == pp)) {
        union {
            u32 w[14];
            uint8_t b[56];
        } pp_msg;
        pp_msg.w[0] = 0x40560005u;
        pp_msg.w[1] = tok;
        if (pp == 0u) {
            fill_pp_payload(&pp_msg.b[8], 0u, 0u);
        } else {
            for (u32 i = 0u; i < 48u; ++i)
                pp_msg.b[8u + i] = g_saved.pp_payload[i];
        }
        ap_uipc_trace(0x4056u, &pp_msg.b[8], 48u);
        (void)ap_infra_exec_wait(INFRA_CP_DEST, pp_msg.b, 56u, 0u, 0, 0u);
    }
    if (g_saved.dro_valid || pp == 0u) {
        u32 dv = g_saved.dro_val;
        if (!g_saved.dro_valid) {
            u32 lv = g_dro_level;
            dv = (g_dro_mode != 1u) ? 0u : ((lv == 0u || lv > 5u) ? 1u : (lv + 2u));
        }
        send_u32_infra(0x4010u, tok, dv);
    }
    if (g_saved.cl_valid || pp == 0u) {
        static const uint8_t k_cl_wire[12] = {
            0u, 3u, 2u, 1u, 16u, 15u, 17u, 18u, 5u, 13u, 19u, 20u
        };
        u32 cv = g_saved.cl_val;
        if (!g_saved.cl_valid) {
            u32 lk = resolve_live_cl_pair(0);
            cv = (lk <= 11u) ? (u32)k_cl_wire[lk] : 0xFFu;
        }
        send_u32_infra(0x402Fu, tok, cv);
    }
    if (g_saved.cl_sliders_valid) {
        static const uint16_t cl_cmds[7] = {
            0x4030u, 0x4031u, 0x4032u, 0x40F3u, 0x40F4u, 0x40F5u, 0x40F7u
        };
        for (u32 i = 0u; i < 7u; ++i)
            send_u32_infra((u32)cl_cmds[i], tok, (u32)g_saved.cl_sliders[i]);
    }
    send_iso_uipc_restore(tok, pp);
}

static void send_log_isp_uipc(u32 on, u32 gamut_cine)
{
    u32 tok = ap_next_seq_token();
    if (on) {
        send_u32_infra(0x4010u, tok, 0u);    /* DRO = OFF (prevents shadow lift washout on S-Log3!) */
        send_u32_infra(0x402Fu, tok, 0xFFu); /* Creative Look = OFF (lets PP color_mode select S-Gamut3) */
    }
    union {
        u32 w[14];
        uint8_t b[56];
    } pp;
    pp.w[0] = 0x40560005u;
    pp.w[1] = tok;
    fill_pp_payload(&pp.b[8], on, gamut_cine);
    ap_uipc_trace(0x4056u, &pp.b[8], 48u);
    (void)ap_infra_exec_wait(INFRA_CP_DEST, pp.b, 56u, 0u, 0, 0u);
    send_iso_uipc(tok, on);
}

static u32 is_movie_live(void)
{
    return (g_still_movie_switch && g_direct_rec && g_shoot_mode == 3u) ? 1u : 0u;
}

/* Live stateless check: returns 1 iff Log Shooting is active in Movie/S&Q (not Photo/Direct-Rec).
 * Used to disable Custom Creative Look (MID 1589) in menus AND force n6_capture domain_ok = 0. */
u32 ap_lut_log_shooting_active(void)
{
    return (is_movie_live() && g_log_shooting) ? 1u : 0u;
}

/* Effective custom Log profile (0=Sony S-Log3, 1=ARRI, 2=RED, 3=V-Log, 4=F-Log2, 5=F-Log2 C).
 * Strictly gated to Movie/S&Q with Log Shooting ON (never Photo, Direct-Rec, PPLUT, or Log OFF). */
u32 ap_lut_effective_log_profile(void)
{
    u32 m = __atomic_load_n(&g_log_profile_mode, __ATOMIC_ACQUIRE);
    if (m == 0u || m > 5u)
        return 0u;
    return ap_lut_log_shooting_active() ? m : 0u;
}

void ap_lut_send_log_profile_now(void)
{
    u32 eff = ap_lut_effective_log_profile();
    g_lut_isp_state[3] = eff;
    (void)og_fw_cp_set_log_profile(eff);
    (void)og_fw_mpr_set_log_profile(eff);
}

/* Set CP VEF Album Playback L1D bypass flag (0=Sony S-Log3, 1=ARRI 0x41/RED 0x42) via LUT1 op=3
 * unused word m[5] (bit1=VEF-only, bit0=bypass), leaving Camera Shooting g[0x68..0x70] untouched. */
void ap_lut_send_vef_bypass(u32 bypass)
{
    g_last_lut3.valid = 0u;
    u32 w[4] = { 0u, 0u, 0u, 2u | (bypass ? 1u : 0u) };
    send_lut_words(3u, w, 4u, 0);
}

static void sync_log_profile_if_needed(void)
{
    if (ap_lut_effective_log_profile() != 0u || g_lut_isp_state[3] != 0u)
        ap_lut_send_log_profile_now();
}

/* Main 6.07: Disable/gray-out Custom Creative Look (MID 1589) whenever EITHER Log Shooting is
 * active in Movie/S&Q OR Picture Profile (PP1..PP11 / PPLUT1..4) is enabled. Never uses transient
 * g_custcl_transition_hold so MID 1589 never flickers gray during mode transitions. */
u32 ap_custcl_menu_disabled(void)
{
    return (ap_lut_log_shooting_active() || g_picture_prof != 0u) ? 1u : 0u;
}

/* v6.15 (#1166): Suppress Custom Creative Look CP domain_ok (via port_lut_n6_effective_pp AND
 * ap_lut_sync_custcl_domain) whenever Log Shooting is active, CP Log ISP teardown is pending,
 * OR Movie/S&Q (g_shoot_mode==3) has an active MR/adapter/4KFF/CDNG/Legacy-OG transition hold. */
u32 ap_lut_n6_suppressed(void)
{
    return (ap_lut_log_shooting_active() || g_lut_isp_state[2] != 0u ||
            (g_shoot_mode == 3u &&
             __atomic_load_n(&g_custcl_transition_hold, __ATOMIC_ACQUIRE) != 0u)) ? 1u : 0u;
}

extern void og_refresh_custcl_transition_hold(void);

static volatile u32 g_custcl_sync_busy;

static void call_n6_capture_pair(u32 sm, u32 lk)
{
    if (__atomic_exchange_n(&g_custcl_sync_busy, 1u, __ATOMIC_ACQ_REL))
        return;
    u32 tuple[3] = { lut_n6_context_words[0], sm, lk };
    lut_n6_capture(tuple);
    __atomic_store_n(&g_custcl_sync_busy, 0u, __ATOMIC_RELEASE);
}

/* Immediately resync Custom Creative Look n6_control.domain_ok whenever Log Shooting, Picture Profile
 * (including MR1..3 <-> M dial load via CMD 0x4057 or direct PP menu toggle), Movie <-> Photo, or
 * Movie/S&Q transition hold changes, so Native DCP ctl never races P3G/EV_E4 across an active switch. */
void ap_lut_sync_custcl_domain(void)
{
    u32 s1 = __atomic_load_n(&lut_n6_context_sequence, __ATOMIC_ACQUIRE);
    if (!s1 || (s1 & 1u))
        return;
    u32 sm = lut_n6_context_words[1];
    u32 lk = lut_n6_context_words[2];
    u32 dom = __atomic_load_n(&lut_n6_domain_ok, __ATOMIC_ACQUIRE);
    if (s1 != __atomic_load_n(&lut_n6_context_sequence, __ATOMIC_ACQUIRE))
        return;
    if (ap_lut_n6_suppressed() || g_picture_prof != 0u) {
        if (dom)
            call_n6_capture_pair(sm, lk);
        return;
    }
    if (dom || (g_shoot_mode - 2u) > 1u)
        return;
    if (g_auto_customize_mode != 1u) {
        lk = resolve_live_cl_pair(&sm);
    } else if (sm == 16u) {
        return;
    }
    if (lk <= 11u)
        call_n6_capture_pair(sm, lk);
}

/* Live stateless check from AP model globals: returns 1 iff Movie/S&Q dial (not Photo/Direct-Rec/Playback)
 * AND (Log Shooting ON || PPLUT1..4). Mirrors Sony sub_35143C8 (switch!=0 && direct_rec!=0). */
static u32 is_log_isp_active(u32 *out_cine)
{
    if (!is_movie_live())
        return 0u;
    u32 pp = g_picture_prof;
    u32 log = g_log_shooting;
    if (!log && (pp - 12u) >= 4u)
        return 0u;
    if (out_cine)
        *out_cine = (!log || (ap_lut_effective_log_profile() == 0u && resolve_rec_gamut() == 0u)) ? 1u : 0u;
    return 1u;
}

static u32 resolve_live_apply_mode(void)
{
    if (!is_log_isp_active(0))
        return 2u;
    if (!g_log_shooting)
        return 0u; /* PPLUT1..4 -> bake Rec out0 + Monitor out1..3 */
    return g_display_lut ? 2u : 1u; /* Log Shooting ON: Display LUT ON(0)->1 (Monitor-only), OFF(1)->2 */
}

static u32 sync_log_isp(const u32 *a1)
{
    u32 cine = 1u;
    if (is_log_isp_active(&cine)) {
        send_log_isp_uipc(1u, cine);
        g_lut_isp_state[2] = 1u;
        return 1u;
    } else if (g_lut_isp_state[2]) {
        g_lut_isp_state[2] = 0u;
        u32 pp = a1 ? a1[3] : g_picture_prof;
        send_log_isp_restore(pp);
    }
    return 0u;
}

/* Hook at 0x35F4A74 (BL sub_37279DC inside sub_35F4968 single 0x4056): enforce S-Log3 if live Log Shooting active */
void ap_pp_hook(u32 cmd_id, uint8_t *payload, u64 sz)
{
    u32 cine = 1u;
    if (payload) {
        u32 pp = g_picture_prof;
        if (pp >= 1u && pp <= 11u && payload[46] != 0u) {
            for (u32 i = 0u; i < 48u; ++i)
                g_saved.pp_payload[i] = payload[i];
            g_saved.pp_id = (uint8_t)pp;
            g_saved.pp_valid = 1u;
        }
        /* Main 6.10: Always inject S-Log3 PP when Log Shooting / PPLUT1..4 is active,
         * even if pre-existing PP1..PP11 left payload[46] == 1! */
        if (is_log_isp_active(&cine))
            fill_pp_payload(payload, 1u, cine);
    }
    ap_uipc_trace(cmd_id, payload, sz);
}

/* Hook at 0x35F5560 (BL sub_37279DC inside sub_35F5508 single 0x402F): force Creative Look OFF if live Log Shooting active */
void ap_cl_hook(u32 cmd_id, uint8_t *payload, u64 sz)
{
    if (payload) {
        if (is_movie_live()) {
            g_saved.cl_val = payload[0];
            g_saved.cl_valid = 1u;
        }
        if (is_log_isp_active(0))
            payload[0] = 0xFFu;
    }
    ap_uipc_trace(cmd_id, payload, sz);
}

/* Hook at 0x35F7CBC (BL sub_37279DC inside sub_35F7C64 single 0x4010 DRO): force DRO OFF if live Log Shooting active */
void ap_dro_hook(u32 cmd_id, uint8_t *payload, u64 sz)
{
    if (payload) {
        if (is_movie_live()) {
            g_saved.dro_val = payload[0];
            g_saved.dro_valid = 1u;
        }
        if (is_log_isp_active(0))
            payload[0] = 0u;
    }
    ap_uipc_trace(cmd_id, payload, sz);
}

/* Hook at 0x35F66FC (BL sub_37279DC inside sub_35F6678 single 0x4029 ISO): enforce S-Log3 Base ISO 800 */
void ap_iso_hook(u32 cmd_id, uint8_t *payload, u64 sz)
{
    if (payload && sz >= 5u) {
        if (is_movie_live()) {
            u32 pp = g_picture_prof;
            if (pp <= 11u) {
                g_saved.iso_pp_id = (uint8_t)pp;
                g_saved.iso_pp_min = payload[3];
                g_saved.iso_pp_max = payload[4];
                g_saved.iso_valid = 1u;
            }
        }
        if (is_log_isp_active(0))
            patch_iso_slog3(payload);
    }
    ap_uipc_trace(cmd_id, payload, sz);
}

/* Hook at 0x35EEE70 (BL sub_37279DC inside 0x35ED960 bulk 0x4063 sync on Boot / Photo->Movie / Playback->Rec):
 * buf = &s[2], sz = 0x884. Enforces DRO=OFF, Creative Look=OFF (+ zero sliders), PP=S-Log3, and 0x4029 Base ISO 800 atomically! */
void ap_bulk4063_hook(u32 cmd_id, uint8_t *buf, u64 sz)
{
    u32 cine = 1u;
    sync_log_profile_if_needed();
    if (buf && sz >= 0x710u) {
        if (is_movie_live()) {
            g_saved.dro_val = buf[0xB0];
            g_saved.dro_valid = 1u;
            g_saved.cl_val = buf[0x1C0];
            g_saved.cl_valid = 1u;
            g_saved.cl_sliders[0] = buf[0x1CCu]; /* 0x4030 Contrast */
            g_saved.cl_sliders[1] = buf[0x1D8u]; /* 0x4031 Saturation */
            g_saved.cl_sliders[2] = buf[0x1E4u]; /* 0x4032 Sharpness */
            g_saved.cl_sliders[3] = buf[0x6DCu]; /* 0x40F3 Highlights */
            g_saved.cl_sliders[4] = buf[0x6E8u]; /* 0x40F4 Shadows */
            g_saved.cl_sliders[5] = buf[0x6F4u]; /* 0x40F5 Fade */
            g_saved.cl_sliders[6] = buf[0x70Cu]; /* 0x40F7 Clarity */
            g_saved.cl_sliders_valid = 1u;
            u32 pp = g_picture_prof;
            if (pp <= 11u) {
                g_saved.iso_pp_id = (uint8_t)pp;
                g_saved.iso_pp_min = buf[0x198u + 3u];
                g_saved.iso_pp_max = buf[0x198u + 4u];
                g_saved.iso_valid = 1u;
            }
            if (pp >= 1u && pp <= 11u && buf[0x2A4u + 46u] != 0u) {
                for (u32 i = 0u; i < 48u; ++i)
                    g_saved.pp_payload[i] = buf[0x2A4u + i];
                g_saved.pp_id = (uint8_t)pp;
                g_saved.pp_valid = 1u;
            }
        }
        if (is_log_isp_active(&cine)) {
            buf[0xB0] = 0u;    /* 0x4010 DRO = OFF (&s[46]) */
            patch_iso_slog3(buf + 0x198u); /* 0x4029 ISO (&s[104..105]): pp_min=20 (ISO 800), pp_max=41 */
            uint8_t *cl = buf + 0x1C0u;
            cl[0]  = 0xFFu;     /* 0x402F Creative Look = OFF (&s[114]) */
            cl[12] = 0u;        /* 0x4030 Contrast = 0 (&s[117]) */
            cl[24] = 0u;        /* 0x4031 Saturation = 0 (&s[120]) */
            cl[36] = 0u;        /* 0x4032 Sharpness = 0 (&s[123]) */
            uint8_t *hi = buf + 0x6DCu;
            hi[0]  = 0u;        /* 0x40F3 Highlights = 0 (&s[441]) */
            hi[12] = 0u;        /* 0x40F4 Shadows = 0 (&s[444]) */
            hi[24] = 0u;        /* 0x40F5 Fade = 0 (&s[447]) */
            hi[48] = 0u;        /* 0x40F7 Clarity = 0 (&s[453]) */
            /* Main 6.10: Always inject S-Log3 PP even when pre-existing PP1..PP11 set buf[0x2A4+46]==1! */
            fill_pp_payload(buf + 0x2A4u, 1u, cine);
            ap_lut_apply(0, 0);
        }
    }
    ap_uipc_trace(cmd_id, buf, sz);
}

void ap_util_ensure_dmm62a(void)
{
    if (!dword_8A8B0FC || !dword_8A8B114)
        (void)ap_dmm62a_open();
}

static void ensure_boot_user_lut(u32 sel, u32 ex, u32 dedup_mode)
{
    if (sel <= 2u || ex != 1u)
        return;
    u32 h = 0u, sz = 0u;
    ap_util_ensure_dmm62a();
    u32 ok = ap_send_lut_dmm(sel, 1u, &h, &sz);
    u64 phys = (ok && sz >= 48124u && h && h == dword_8A8B0FC) ? qword_8A8B100 : 0ULL;
    send_lut3_dmm(phys, phys ? 0xBB80u : 0u, sel, dedup_mode, 0);
}

static u32 resolve_live_sel(void)
{
    u32 pp = g_picture_prof;
    return (!g_log_shooting && pp - 12u < 4u) ? g_pplut_link[(pp - 12u) * 14u] : g_select_lut;
}

static u32 resolve_live_ex(u32 idx)
{
    return (idx < 16u) ? g_exist_user_lut[idx] : 0u;
}

static u32 resolve_slot_gamut(u32 idx)
{
    return resolve_live_ex(idx) == 1u ? g_user_lut_gamut[idx] : 1u;
}

static u32 resolve_rec_gamut(void)
{
    u32 g = g_setting_gamut;
    return (g == 2u) ? g_setting_gamut2 : g;
}

static void fill_bulk_lut_a1(u32 *a1, u32 en)
{
    u32 sel = resolve_live_sel();
    u32 idx = sel - 3u;
    u32 ex  = resolve_live_ex(idx);
    a1[0]  = sel;
    a1[1]  = ex;
    a1[2]  = 0u;
    a1[3]  = g_picture_prof;
    a1[4]  = g_log_shooting;
    a1[5]  = 0u;
    a1[6]  = resolve_slot_gamut(idx);
    a1[7]  = 0u;
    a1[8]  = 0u;
    a1[9]  = en;
    a1[10] = 0u;
    a1[11] = 0u;
}

static void send_apply_lut_cur(u32 en)
{
    g_lut_isp_state[2] = en;
    ap_lut_apply(0, 0);
}

static void send_boot_lut_core(u32 dedup_mode)
{
    u32 a1[12];
    u32 en = is_log_isp_active(0);
    u32 eff = ap_lut_effective_log_profile();
    fill_bulk_lut_a1(a1, en);
    a1[5] = eff;
    /* Main 6.10: PPLUT1..4 always outputs S-Gamut3.Cine from ISP, so force rec_gamut=0 (SG3.Cine).
     * Path C: Custom Log (ARRI/RED) always uses S-Gamut3 carrier (r_gamut=1 -> lookname 12) and
     * bypasses Sony built-in s709/709(800%) presets (sel 1..2 -> 0 pass-through). */
    if (eff != 0u) {
        if (a1[0] == 1u || a1[0] == 2u)
            a1[0] = 0u;
        a1[7] = 1u;
    } else {
        a1[7] = (!a1[4] && (a1[3] - 12u) < 4u) ? 0u : resolve_rec_gamut();
    }
    if (en)
        ensure_boot_user_lut(a1[0], a1[1], dedup_mode);
    send_apply_lut_cur(en);
    send_lut_words(1u, a1, 12u, 0);
}

static void send_boot_lut(void)
{
    sync_log_profile_if_needed();
    send_boot_lut_core(0u);
}

/* v6.15 (#1148/#1150) + v6.16 (#1187): Post-switch LUT1 replay after OG/CDNG/4KFF carrier rebuilds.
 * Uses dedup_mode=2 (LUT_OP3_IDEMPOTENT) when unchanged and preserves pending g_lut_isp_state[2]==1. */
void ap_lut_replay_after_switch(void)
{
    if (!is_movie_live())
        return;
    u32 prev_isp = g_lut_isp_state[2];
    sync_log_profile_if_needed();
    send_boot_lut_core(2u);
    if (prev_isp && !g_lut_isp_state[2])
        g_lut_isp_state[2] = prev_isp;
}

void ap_lut_sync_log_profile_live(void)
{
    ap_lut_send_log_profile_now();
    if (is_log_isp_active(0) || g_lut_isp_state[2])
        (void)sync_log_isp(0);
    send_boot_lut_core(0u);
}

/* Main 6.10 + v6.15 (#1148/#1150) + v6.16 (#1187): Resync S-Log3/3D-LUT CP state AND CustCL domain
 * after MR1..3 <-> M recall (CMD 0x4057). Uses dedup_mode=1 so redundant identical LUT1 op=3 right
 * after ap_bulk4063_post_lut() is skipped while slot/DMM changes and post-en=0/suspend always send. */
void ap_lut_sync_after_mr_load(void)
{
    g_saved.dro_valid = 0u;
    g_saved.cl_valid = 0u;
    g_saved.cl_sliders_valid = 0u;
    g_saved.iso_valid = 0u;
    g_saved.pp_valid = 0u;
    sync_log_profile_if_needed();
    u32 en = is_log_isp_active(0);
    if (en || g_lut_isp_state[2])
        (void)sync_log_isp(0);
    /* Main 6.12: Always push live LUT1 op=2/1 to CP Task 160 on every MR switch even if
     * g_lut_isp_state[2] was already 0 (e.g. M PPLUT4 -> MR1 PP=OFF after prior sync). */
    send_boot_lut_core(1u);
    ap_lut_sync_custcl_domain();
}

/* Hook at 0x359EFB4 (BL ap_Imaging_SetBulkSettings4063_Detail inside ap_Imaging_SetBulkSettings4063):
 * Runs on Cold Boot, Sleep-Wake, Photo<->Movie/S&Q, and Playback<->Rec.
 * After the bulk reply, restore the live slot and replay LUT1 op=3/2/1.
 * Gate Custom CL resync on live shooting (C2=2 REC_STILL, C3=3 REC_MOVIE) so Playback C4/C5
 * (g_shoot_mode in {4,5}) never clears completed_key=0 or posts spurious EV_E4 in Playback. */
void ap_bulk4063_post_lut(const u32 *input, u32 *status)
{
    ap_bulk4063_detail(input, status);
    if (input) {
        ap_pblut_force_off();
        send_boot_lut();
        if (g_shoot_mode == 3u)
            og_refresh_custcl_transition_hold();
        if ((g_shoot_mode - 2u) <= 1u)
            call_n6_capture_pair(input[0x3eu], input[0x3fu]);
    }
}

/* sub_35E7A68: SetLutParam(a1, a2) -> syncs CP S-Log3 ISP (0x4010+0x402F+0x4056+0x4029),
 * live Display/PPLUT apply_mode (op=2), and sends 'LUT1' op=1. SetUserLut owns the DMM transfer. */
void ap_lut_set_param(const u32 *a1, u32 *a2)
{
    u32 n = 12u;
    u32 tmp[12];
    const u32 *send_src = a1;
    if (a1) {
        for (u32 i = 0u; i < 12u; ++i)
            tmp[i] = a1[i];
        u32 eff = ap_lut_effective_log_profile();
        tmp[5] = eff;
        if (eff != 0u) {
            if (tmp[0] == 1u || tmp[0] == 2u)
                tmp[0] = 0u;
            tmp[7] = 1u;
        }
        send_src = tmp;
        sync_log_profile_if_needed();
        if (!sync_log_isp(tmp))
            n = 9u; /* zero-pads en(a1[9])=0, is_pp=0, smode=0 in send_lut_words */
        ap_lut_apply(tmp, 0);
        ap_lut_sync_custcl_domain();
    }
    send_lut_words(1u, send_src, n, a2);
}

/* Main 6.11: Hook 0x3527420 (BL 0x37258d4 "Initial lut_data:%d", slot1=1..16) inside Sony's
 * single-slot User LUT delete handler (0x35271f0). Sony only clears RAM/Backup.bin flags and
 * never unlinks LUT files or stage1's .slot%03d.bin persistence metadata, causing deleted slots
 * to leak disk space and resurrect on reboot. Delete all 9 per-slot files under /log/lut/. */
static void remove_lut_slot_file(const char *prefix, u32 slot1, const char *suffix)
{
    char path[40];
    u32 n = 0u;
    while (*prefix && n < 20u)
        path[n++] = *prefix++;
    path[n++] = '0';
    path[n++] = (char)('0' + (slot1 / 10u));
    path[n++] = (char)('0' + (slot1 % 10u));
    while (*suffix && n < 39u)
        path[n++] = *suffix++;
    path[n] = '\0';
    (void)libc_remove(path);
}

void port_user_lut_delete_cleanup(const char *fmt, u32 slot1)
{
    ap_log_print_37258d4(fmt, slot1);
    if (slot1 >= 1u && slot1 <= 16u) {
        ap_pblut_invalidate_dmm_cache();
        ap_lut_invalidate_dmm_cache();
        remove_lut_slot_file("/log/lut/LUT", slot1, ".LUT");
        remove_lut_slot_file("/log/lut/LUT", slot1, ".LUT.bak");
        remove_lut_slot_file("/log/lut/LUT", slot1, ".LUT.tmp");
        remove_lut_slot_file("/log/lut/LUT", slot1, ".cube");
        remove_lut_slot_file("/log/lut/LUT", slot1, ".cube.bak");
        remove_lut_slot_file("/log/lut/LUT", slot1, ".cube.tmp");
        remove_lut_slot_file("/log/lut/.slot", slot1, ".bin");
        remove_lut_slot_file("/log/lut/.slot", slot1, ".tmp");
        remove_lut_slot_file("/log/lut/.slot", slot1, ".bak");
    }
}

/* Main 6.28: Runtime handler when turning any of the 4 Still-Photo dials (Front Dial, Rear Dial L,
 * Rear Dial R, Control Wheel) assigned to Custom Creative Look (MID 1589 = 0x635) inside
 * Shoot_controller::execute_dial_function (0x01be7f04):
 *   - Ignores step == 0 or null ctrl.
 *   - When inhibited (Picture Profile ON or Movie/S&Q Log Shooting ON), displays Sony's standard
 *     dial-inhibit caution (0x026e898c, identical to stock Creative Look dial handler 0x01baec44).
 *   - Otherwise requests menu screen 0x2d6 (return screen 0x351) via Shoot_controller::request_open_screen
 *     (0x01b8ec90) and stamps queue_record[+0x12] = 2 (matching menu_request.S @ 0x08fba100) so
 *     0x08fba1e8 -> 0x02217fd4(0x635) opens the Custom Creative Look selector 0xD9, where Issue #52
 *     (0x0904fc00) maps all 4 dials directly to scroll looks with live preview. */
void ap_dial_exec_custcl(void *ctrl, s32 step, u32 dial_type)
{
    (void)dial_type;
    if (!ctrl || step == 0)
        return;
    if (ap_custcl_menu_disabled()) {
        u64 guard[4];
        native_caution_guard_enter(guard);
        native_dial_inhibit_caution(guard);
        native_caution_guard_leave(guard);
        return;
    }
    uint8_t *mgr = *(uint8_t **)((uint8_t *)ctrl + 8u);
    uint8_t *old_tail = mgr ? *(uint8_t **)(mgr + 0x1c8u) : (uint8_t *)0;
    u32 s_open = 0x2d6u;
    u32 s_ret = 0x351u;
    native_shoot_open_screen(ctrl, &s_open, &s_ret);
    if (mgr && old_tail && *(uint8_t **)(mgr + 0x1c8u) != old_tail)
        old_tail[0x12] = 2u;
}
