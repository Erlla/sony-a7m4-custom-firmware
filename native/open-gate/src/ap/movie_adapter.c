/* GPL-3.0. Unified Pure Firmware-Branch OpenGate direct-switching adapter (main 6.96):
 * - ZERO runtime memory injection (no og_mem.c, no /dev/mem, no /proc/self/mem, no DMA, no dmm_alloc).
 * - Synchronizes libmpr.so (0x4f01/0x4f02, ~20 ns) & CPAPP-B.BIN ('OGCP' CMD 0x4000, <1 ms);
 *   av-cam.bin is 100% stateless (width, height) dispatch.
 * - Supports BOTH NTSC 24p (0x530=4, 0x53c=16, CP_SYSFR=2) AND PAL 25p (0x530=3, 0x53b=14, CP_SYSFR=5).
 * - Coordinates cleanly with R359 Uncropped 4K60/50P S-FF (0x1606) & HS-FF (0x1607) with strict
 *   HD-park policy (skips HD park ONLY when cur_fmt==HD && !r358_ff_active() && ad_applied_mode==OG_OFF).
 * - Mid-transition REC guard on cmd 0x43 (normal), 0x44 (simul slot1), 0x45 (simul slot2) silently
 *   suppresses premature REC presses while any OG or R359 FF switch is in flight.
 */
#include "movie_format.h"
#include "movie_adapter.h"
#include "native_menu.h"
#include "native_backend.h"
#include "event_runtime.h"
#include "og_fw_sync.h"
#include "og_config.h"

extern const volatile uint32_t *native_mode(void);
extern const volatile uint32_t *native_format_get(void);
extern const volatile uint32_t *native_frame_get(void);
extern const volatile uint32_t *native_hs_frame_get(void);
extern const volatile uint32_t *native_quality_get(void);
extern const volatile uint32_t *native_s4k25_quality_get(void);
extern const volatile uint32_t *native_ntsc_get(void);
extern const volatile uint32_t *native_proxy_get(void);
extern const volatile uint32_t *native_fn_grid_mid_ptr(void);
extern const volatile uint32_t *native_apsc_get(void);
extern const volatile uint8_t *native_apsc_disabled_get(void);
extern const volatile uint32_t *native_panel_sel_get(void);
extern const volatile uint32_t r358_frontend_state[8];
extern uint32_t r359_switch_guard_active(void);
extern uint32_t r359_prepare_og_exit(void);
extern int previous_proxy_leaf_disabled(void);
extern int previous_proxy_opt_on_disabled(void);
extern int previous_hs_fps_leaf_disabled(void);
extern int previous_s4k_fps_leaf_disabled(void);
extern void previous_fn_grid_req(void *pres, const uint32_t *s1, const uint32_t *s2, const uint32_t *s3);

extern void native_s4k_frame_set(uint32_t);
extern void native_s4k24_quality_set(uint32_t);
extern void native_s4k25_quality_set(uint32_t);
extern void native_model_lock(uint64_t guard[2]);
extern void native_model_unlock(uint64_t guard[2]);
extern void native_prop_ui_notify(uint32_t prop_id);
extern void previous_vdf_set_yuv_layout_ipc(uint32_t ch, const uint8_t *req, uint32_t req_len,
                                            uint8_t *rep, uint32_t rep_len);
extern void previous_update_rec_frame_lcd(uint8_t *presenter);
extern void previous_update_rec_frame_evf(uint8_t *presenter);
extern void previous_rec_start_43(uint64_t mgr, uint32_t id, uint64_t data, uint32_t flags);
extern void previous_rec_start_44(uint64_t mgr, uint32_t id, uint64_t data, uint32_t flags);
extern void previous_rec_start_45(uint64_t mgr, uint32_t id, uint64_t data, uint32_t flags);
extern int og_r358_commit_ff(uint32_t alias);
extern void port_ensure_event_runtime(void);

enum {
    ALIAS_XAVC_S_4K = 137u,
    ALIAS_XAVC_S_HD = 138u,
    ALIAS_FF_S4K = 0x1606u,
    ALIAS_FF_HS4K = 0x1607u,
    RAW_XAVC_HS_4K = 6u,
    RAW_XAVC_S_4K = 7u,
    RAW_XAVC_S_HD = 8u,
    RAW_FF_S4K = 0x70003504u,
    RAW_FF_HS4K = 0x60003504u,
    CP_SIZE_4K = 3u,
    CP_SIZE_HD = 5u,
    CP_SYSFR_25P = 5u,
    CP_SYSFR_24P = 2u,
    CP_REPLY_OK = 0xf000u,
    PROP_MOVIE_FILE_FORMAT = 0x52cu,
    PANEL_SEL_LCD = 1u,
    VDF_IPC_CHANNEL = 0x92840747u,
    VDF_YUV_LAYOUT_LEN = 0x28u,
    VDF_YUV_REPLY_LEN = 0x0cu,
    OG_EVENT_REC_GUARD = 48u,
    AD_DEADLINE_TICKS = 250u,
    AD_AUTO_SETTLE_TICKS = 20u
};

enum {
    AD_IDLE = 0u,
    AD_WAIT_HD_SEQ = 1u,
    AD_WAIT_HD_SETTLE = 2u,
    AD_APPLYING = 3u,
    AD_WAIT_TARGET_SEQ = 4u,
    AD_WAIT_TARGET_SETTLE = 5u,
    AD_WAIT_FF_COMMIT = 6u
};

static og_movie_switch adapter_engine;
static uint32_t ad_phase;
static uint32_t ad_settle_ticks;
static uint32_t ad_deadline_ticks;
static uint32_t ad_target_alias;
static uint32_t ad_target_ntsc;
static uint32_t ad_hd_bounced;
static uint64_t ad_req_id;
static og_movie_config ad_target_cfg;

static uint32_t ad_inited;
static uint32_t ad_last_movie;
static uint64_t ad_context_id;
static uint32_t ad_applied_mode;
static uint32_t ad_saved_loaded;
static uint32_t ad_saved_mode;
static uint32_t ad_mpr_standby;
static uint32_t ad_idle_settle_ticks;
static uint32_t ad_auto_faulted;
static uint32_t ad_direct_reconcile;
static uint32_t ad_need_cp_verify;

static uint32_t ad_rec_active;
static uint32_t ad_writer_busy;
static uint32_t ad_diag_seen;
static uint32_t ad_diag_a0;
static uint32_t ad_diag_a1;

static uint32_t ad_seq_assigned;
static uint32_t ad_seq_returned;
static uint32_t ad_enter_seen;
static int32_t ad_enter_result;
static uint32_t ad_cp_seen;
static uint32_t ad_cp_reply;
static uint32_t ad_cp_error;
static uint32_t ad_cp_size;
static uint32_t ad_cp_sysfr;

static uint32_t ad_yuv_epoch;
static uint32_t ad_yuv_valid;
static uint8_t ad_yuv_pkt[VDF_YUV_LAYOUT_LEN];

static int r358_ff_active(void)
{
    uint32_t phase = __atomic_load_n(&r358_frontend_state[0], __ATOMIC_ACQUIRE);
    uint32_t applied = __atomic_load_n(&r358_frontend_state[1], __ATOMIC_ACQUIRE);
    return (phase != 0u || applied != 0u) ? 1 : 0;
}

static int r358_ff_applied(void)
{
    uint32_t phase = __atomic_load_n(&r358_frontend_state[0], __ATOMIC_ACQUIRE);
    uint32_t applied = __atomic_load_n(&r358_frontend_state[1], __ATOMIC_ACQUIRE);
    return (phase == 0u && applied == 1u) ? 1 : 0;
}

static int r358_ff_failed(void)
{
    uint32_t phase = __atomic_load_n(&r358_frontend_state[0], __ATOMIC_ACQUIRE);
    uint32_t applied = __atomic_load_n(&r358_frontend_state[1], __ATOMIC_ACQUIRE);
    uint32_t err = __atomic_load_n(&r358_frontend_state[2], __ATOMIC_ACQUIRE);
    return (phase == 0u && applied == 0u && err != 0u) ? 1 : 0;
}

/* MUST stay 100% lock-free: cmd 0x43/0x44/0x45 (0x24f17fc/0x24f17d0/0x24f17a4) are
 * dispatched from 0x25310c8 while non-recursive mutex 0x89bcb10 (0x2ee71e8) is HELD!
 * Calling native_prop_pending() (0x24e394c) here self-deadlocks 0x89bcb10 -> watchdog reboot. */
static uint32_t rec_start_blocked_reason(void)
{
    uint32_t reason = 0u;
    if (__atomic_load_n(&ad_phase, __ATOMIC_ACQUIRE) != AD_IDLE) reason |= 1u;
    if (__atomic_load_n(&ad_inited, __ATOMIC_ACQUIRE) && adapter_engine.phase != OG_SWITCH_IDLE) reason |= 2u;
    if (__atomic_load_n(&r358_frontend_state[0], __ATOMIC_ACQUIRE) != 0u) reason |= 4u;
    if (r359_switch_guard_active() != 0u) reason |= 8u;
    if (__atomic_load_n(&ad_applied_mode, __ATOMIC_ACQUIRE) != (uint32_t)OG_OFF && !r358_ff_active()) {
        /* PRM 0x5a7 (0x28f5218 -> 0x7fec8b0): 0 = PROXY_RECORDING_ON, 1 = OFF, 2 = INVALID. */
        const volatile uint32_t *pr = native_proxy_get();
        if (pr && *pr == 0u) reason |= 16u;
    }
    return reason;
}

/* Bidirectional Proxy <-> OpenGate mutual exclusion (Direction B: OG active -> Proxy Recording disabled). */
int og_proxy_menu_forbidden(void)
{
    const volatile uint32_t *dial = native_mode();
    if (!dial || *dial != OG_DIAL_MOVIE)
        return 0;
    if (r358_ff_active())
        return 0;
    if (__atomic_load_n(&ad_applied_mode, __ATOMIC_ACQUIRE) != (uint32_t)OG_OFF)
        return 1;
    if (__atomic_load_n(&ad_phase, __ATOMIC_ACQUIRE) != AD_IDLE &&
        ad_target_cfg.mode != OG_OFF)
        return 1;
    if (__atomic_load_n(&ad_inited, __ATOMIC_ACQUIRE) &&
        adapter_engine.active.mode != OG_OFF)
        return 1;
    return 0;
}

int port_proxy_leaf_disabled(void)
{
    if (og_proxy_menu_forbidden())
        return 1;
    return previous_proxy_leaf_disabled();
}

int port_proxy_opt_on_disabled(void)
{
    if (og_proxy_menu_forbidden())
        return 1;
    return previous_proxy_opt_on_disabled();
}

/* Lock-free Rec Frame Rate policy queries & leaf-level menu locks across NTSC & PAL:
 * - og_fps_lock_hs4k_active(): 1 in Movie mode when XAVC HS 4K 60/50P FF (H.265 FF) is active.
 * - og_fps_lock_s4k_kind(): 1 for XAVC S 4K 60/50P FF (H.264 FF), 2 for 4K/5.7K OG, 0 otherwise.
 * Stock 4K modes and Photo mode remain 100% unlocked. */
int og_fps_lock_hs4k_active(void)
{
    const volatile uint32_t *dial = native_mode();
    if (!dial || *dial != OG_DIAL_MOVIE)
        return 0;
    if (!r358_ff_active())
        return 0;
    const volatile uint32_t *fmt = native_format_get();
    return (fmt && *fmt == RAW_XAVC_HS_4K) ? 1 : 0;
}

int og_fps_lock_s4k_kind(void)
{
    const volatile uint32_t *dial = native_mode();
    if (!dial || *dial != OG_DIAL_MOVIE)
        return 0;
    if (r358_ff_active()) {
        const volatile uint32_t *fmt = native_format_get();
        return (fmt && *fmt == RAW_XAVC_S_4K) ? 1 : 0;
    }
    if (__atomic_load_n(&ad_applied_mode, __ATOMIC_ACQUIRE) != (uint32_t)OG_OFF)
        return 2;
    if (__atomic_load_n(&ad_phase, __ATOMIC_ACQUIRE) != AD_IDLE &&
        ad_target_cfg.mode != OG_OFF)
        return 2;
    if (__atomic_load_n(&ad_inited, __ATOMIC_ACQUIRE) &&
        adapter_engine.active.mode != OG_OFF)
        return 2;
    return 0;
}

int port_hs_fps_leaf_disabled(void)
{
    if (og_fps_lock_hs4k_active())
        return 1;
    return previous_hs_fps_leaf_disabled();
}

int port_s4k_fps_leaf_disabled(void)
{
    if (og_fps_lock_s4k_kind() != 0)
        return 1;
    return previous_s4k_fps_leaf_disabled();
}

/* Fn Menu Grid OK/Tap bridge for Custom Creative Look (MID 1589), Custom Shutter Sound (MID 1592),
 * and Custom Focus Sound (MID 1595): redirects to 0x2d6 + menu.S tag (2 / 3 / 4) so 0x8fba1e8 ->
 * 0x2217fd4(0x635 / 0x638 / 0x63b) initializes the custom selector / sound submenu cleanly. */
void port_fn_grid_req(void *pres, const uint32_t *s1, const uint32_t *s2, const uint32_t *s3)
{
    const volatile uint32_t *cur_mid = native_fn_grid_mid_ptr();
    if (pres && s1 && cur_mid) {
        uint8_t tag = 0u;
        if (*cur_mid == 1589u && *s1 == 0x16du) tag = 2u;
        else if (*cur_mid == 1592u && *s1 == 0x2d7u) tag = 3u;
        else if (*cur_mid == 1595u && *s1 == 0x2d7u) tag = 4u;
        if (tag) {
            uint8_t *scene_mgr = *(uint8_t **)((uint8_t *)pres + 0x180);
            uint8_t *old_tail = scene_mgr ? *(uint8_t **)(scene_mgr + 0x1c8) : (uint8_t *)0;
            uint32_t target_menu = 0x2d6u;
            previous_fn_grid_req(pres, &target_menu, s2, s3);
            if (scene_mgr && old_tail && *(uint8_t **)(scene_mgr + 0x1c8) != old_tail)
                old_tail[0x12] = tag;
            return;
        }
    }
    previous_fn_grid_req(pres, s1, s2, s3);
}

static void emit_rec_guard_event(uint32_t cmd_id, uint32_t reason)
{
    uint32_t ph = __atomic_load_n(&ad_phase, __ATOMIC_ACQUIRE);
    uint32_t rfs = __atomic_load_n(&r358_frontend_state[0], __ATOMIC_ACQUIRE);
    og_event ev = {
        .source = OG_SOURCE_AP,
        .event = (uint8_t)OG_EVENT_REC_GUARD,
        .context_id = ad_context_id,
        .mode = __atomic_load_n(&ad_applied_mode, __ATOMIC_ACQUIRE),
        .result = (int32_t)reason,
        .arg0 = cmd_id,
        .arg1 = ((ph & 0xffu) << 16) | ((rfs & 0xffu) << 8) | ((uint32_t)adapter_engine.phase & 0xffu),
        .flags = OG_EVENT_UNCORRELATED
    };
    og_event_runtime_emit(&ev);
}

void port_rec_start_guard_43(uint64_t mgr, uint32_t id, uint64_t data, uint32_t flags)
{
    uint32_t reason = rec_start_blocked_reason();
    if (reason) {
        emit_rec_guard_event(id, reason);
        return;
    }
    previous_rec_start_43(mgr, id, data, flags);
}

void port_rec_start_guard_44(uint64_t mgr, uint32_t id, uint64_t data, uint32_t flags)
{
    uint32_t reason = rec_start_blocked_reason();
    if (reason) {
        emit_rec_guard_event(id, reason);
        return;
    }
    previous_rec_start_44(mgr, id, data, flags);
}

void port_rec_start_guard_45(uint64_t mgr, uint32_t id, uint64_t data, uint32_t flags)
{
    uint32_t reason = rec_start_blocked_reason();
    if (reason) {
        emit_rec_guard_event(id, reason);
        return;
    }
    previous_rec_start_45(mgr, id, data, flags);
}

static int og_rec_frame_active(void)
{
    return (__atomic_load_n(&ad_applied_mode, __ATOMIC_ACQUIRE) != (uint32_t)OG_OFF &&
            !r358_ff_active()) ? 1 : 0;
}

void port_update_rec_frame_lcd(uint8_t *presenter)
{
    if (presenter && og_rec_frame_active()) {
        uint32_t *emph = (uint32_t *)(presenter + 0x3f9e8u);
        uint32_t saved = *emph;
        *emph = 0u;
        previous_update_rec_frame_lcd(presenter);
        *emph = saved;
        return;
    }
    previous_update_rec_frame_lcd(presenter);
}

void port_update_rec_frame_evf(uint8_t *presenter)
{
    if (presenter && og_rec_frame_active()) {
        uint32_t *emph = (uint32_t *)(presenter + 0x41db0u);
        uint32_t saved = *emph;
        *emph = 0u;
        previous_update_rec_frame_evf(presenter);
        *emph = saved;
        return;
    }
    previous_update_rec_frame_evf(presenter);
}

static int is_ff_alias(uint32_t alias)
{
    return alias == ALIAS_FF_S4K || alias == ALIAS_FF_HS4K;
}

static uint32_t expected_native_fmt(uint32_t raw)
{
    if (raw == RAW_FF_S4K) return RAW_XAVC_S_4K;
    if (raw == RAW_FF_HS4K) return RAW_XAVC_HS_4K;
    return raw;
}

static uint16_t rd16(const uint8_t *p, unsigned off)
{
    return (uint16_t)((uint16_t)p[off] | ((uint16_t)p[off + 1u] << 8));
}

static void notify_file_format_ui(void)
{
    uint64_t guard[2] = { 0u, 0u };
    native_model_lock(guard);
    native_prop_ui_notify(PROP_MOVIE_FILE_FORMAT);
    native_model_unlock(guard);
}

static void emit_panel_refresh_event(uint32_t tag, uint32_t rep_code)
{
    og_event ev = {
        .source = OG_SOURCE_AP,
        .event = OG_EVENT_PANEL_REFRESH,
        .context_id = ad_context_id,
        .mode = __atomic_load_n(&ad_applied_mode, __ATOMIC_ACQUIRE),
        .result = (int32_t)rep_code,
        .arg0 = tag,
        .arg1 = __atomic_load_n(&ad_yuv_epoch, __ATOMIC_ACQUIRE),
        .flags = OG_EVENT_UNCORRELATED
    };
    og_event_runtime_emit(&ev);
}

static int is_fullscreen_lcd_yuv_pkt(const uint8_t *req)
{
    if ((req[8] != 1u && req[8] != 0u) || req[9] != 0u)
        return 0;
    if (rd16(req, 12u) != 0u || rd16(req, 14u) != 0u ||
        rd16(req, 16u) != 640u || rd16(req, 18u) != 480u)
        return 0;
    uint16_t x2 = rd16(req, 20u), y2 = rd16(req, 22u),
             w2 = rd16(req, 24u), h2 = rd16(req, 26u);
    int r2_zero = (x2 == 0u && y2 == 0u && w2 == 0u && h2 == 0u);
    int r2_full = (x2 == 0u && y2 == 0u && w2 == 640u && h2 == 480u);
    return r2_zero || r2_full;
}

void port_vdf_set_yuv_layout_ipc(uint32_t ch, const uint8_t *req, uint32_t req_len,
                                 uint8_t *rep, uint32_t rep_len)
{
    if (ch == VDF_IPC_CHANNEL && req && req_len == VDF_YUV_LAYOUT_LEN &&
        is_fullscreen_lcd_yuv_pkt(req)) {
        __atomic_add_fetch(&ad_yuv_epoch, 1u, __ATOMIC_ACQ_REL);
        for (unsigned i = 0u; i < VDF_YUV_LAYOUT_LEN; i++)
            ad_yuv_pkt[i] = req[i];
        ad_yuv_pkt[8] = 1u;
        __atomic_store_n(&ad_yuv_valid, 1u, __ATOMIC_RELEASE);
        __atomic_add_fetch(&ad_yuv_epoch, 1u, __ATOMIC_ACQ_REL);
    }
    previous_vdf_set_yuv_layout_ipc(ch, req, req_len, rep, rep_len);
}

static void maybe_trigger_lcd_refresh(void)
{
    if (__atomic_load_n(&ad_rec_active, __ATOMIC_ACQUIRE) ||
        __atomic_load_n(&ad_writer_busy, __ATOMIC_ACQUIRE))
        return;
    const volatile uint32_t *panel_sel = native_panel_sel_get();
    if (!panel_sel || *panel_sel != PANEL_SEL_LCD)
        return;

    uint8_t pkt[VDF_YUV_LAYOUT_LEN];
    int captured = 0;
    if (__atomic_load_n(&ad_yuv_valid, __ATOMIC_ACQUIRE)) {
        uint32_t e1 = __atomic_load_n(&ad_yuv_epoch, __ATOMIC_ACQUIRE);
        if ((e1 & 1u) == 0u) {
            for (unsigned i = 0u; i < VDF_YUV_LAYOUT_LEN; i++)
                pkt[i] = ad_yuv_pkt[i];
            uint32_t e2 = __atomic_load_n(&ad_yuv_epoch, __ATOMIC_ACQUIRE);
            if (e1 == e2)
                captured = 1;
        }
    }
    if (!captured) {
        for (unsigned i = 0u; i < VDF_YUV_LAYOUT_LEN; i++)
            pkt[i] = 0u;
        pkt[0] = 0x0du; pkt[1] = 0x20u;
        pkt[2] = 0x4bu; pkt[3] = 0x01u;
        pkt[4] = 0x28u; pkt[5] = 0x00u;
        pkt[6] = 0x01u; pkt[7] = 0x80u;
        pkt[8] = 0x01u;
        pkt[9] = 0x00u;
        pkt[10] = 0x01u;
        pkt[16] = 0x80u; pkt[17] = 0x02u;
        pkt[18] = 0xe0u; pkt[19] = 0x01u;
        pkt[32] = 0x03u;
    }

    uint8_t rep[VDF_YUV_REPLY_LEN];
    for (unsigned i = 0u; i < VDF_YUV_REPLY_LEN; i++)
        rep[i] = 0u;
    previous_vdf_set_yuv_layout_ipc(VDF_IPC_CHANNEL, pkt, VDF_YUV_LAYOUT_LEN,
                                    rep, VDF_YUV_REPLY_LEN);
    uint32_t rep_code = (uint32_t)rep[8] | ((uint32_t)rep[9] << 8) |
                        ((uint32_t)rep[10] << 16) | ((uint32_t)rep[11] << 24);
    emit_panel_refresh_event(captured ? 0x014bu : 0x1014bu, rep_code);
}

static uint32_t raw_to_alias(uint32_t raw)
{
    switch (raw) {
    case 0u: return 130u;
    case 1u: return 131u;
    case 2u: return 132u;
    case 3u: return 133u;
    case 4u: return 134u;
    case 5u: return 135u;
    case 6u: return 136u;
    case 7u: return 137u;
    case 8u: return 138u;
    case 9u: return 139u;
    case 10u: return 140u;
    case 12u: return 141u;
    case 11u: return 142u;
    case RAW_FF_S4K: return ALIAS_FF_S4K;
    case RAW_FF_HS4K: return ALIAS_FF_HS4K;
    default: return 0u;
    }
}

static void ordinary_dimensions(uint32_t raw, uint32_t *w, uint32_t *h)
{
    switch (raw) {
    case 5u: *w = 7680u; *h = 4320u; return;
    case 0u:
    case 6u:
    case 7u:
    case 9u:
    case RAW_FF_S4K:
    case RAW_FF_HS4K: *w = 3840u; *h = 2160u; return;
    case 12u: *w = 4096u; *h = 2160u; return;
    default: *w = 1920u; *h = 1080u; return;
    }
}

static int carrier_ok_for(const og_movie_observation *obs)
{
    if (obs->config.format != og_a7m4_values.xavc_s_4k ||
        obs->proxy || obs->readout != OG_READOUT_FULL)
        return 0;
    if (obs->ntsc)
        return obs->config.frame_rate == og_a7m4_values.frame_rate_24p &&
               obs->config.quality == og_a7m4_values.quality_422_10_100m;
    return obs->config.frame_rate == og_a7m4_values.frame_rate_25p &&
           obs->config.quality == og_a7m4_values.quality_25p_422_10_140m;
}

static void clear_phase_signals(void)
{
    __atomic_store_n(&ad_seq_assigned, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&ad_seq_returned, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&ad_enter_seen, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&ad_enter_result, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&ad_cp_seen, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&ad_cp_reply, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&ad_cp_error, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&ad_cp_size, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&ad_cp_sysfr, 0u, __ATOMIC_RELEASE);
}

static void adapter_trace(void *unused, const og_event *event)
{
    (void)unused;
    og_event_runtime_emit(event);
}

static int read_raw_observation(og_movie_observation *out, og_mode mode_hint)
{
    const volatile uint32_t *dial = native_mode();
    const volatile uint32_t *fmt_p = native_format_get();
    const volatile uint32_t *fps_p = native_frame_get();
    const volatile uint32_t *hs_fps_p = native_hs_frame_get();
    const volatile uint32_t *qual24_p = native_quality_get();
    const volatile uint32_t *qual25_p = native_s4k25_quality_get();
    const volatile uint32_t *ntsc_p = native_ntsc_get();
    const volatile uint32_t *proxy_p = native_proxy_get();
    const volatile uint32_t *apsc_p = native_apsc_get();
    if (!dial || !fmt_p || !fps_p || !qual24_p || !qual25_p || !ntsc_p || !proxy_p || !apsc_p)
        return -1;

    uint32_t movie = (*dial == OG_DIAL_MOVIE) ? 1u : 0u;
    uint32_t prev_movie = __atomic_load_n(&ad_last_movie, __ATOMIC_ACQUIRE);
    if (!ad_context_id || movie != prev_movie) {
        __atomic_store_n(&ad_last_movie, movie, __ATOMIC_RELEASE);
        __atomic_store_n(&ad_auto_faulted, 0u, __ATOMIC_RELEASE);
        __atomic_store_n(&ad_need_cp_verify, 1u, __ATOMIC_RELEASE);
        if (!movie) __atomic_store_n(&ad_mpr_standby, 0u, __ATOMIC_RELEASE);
        ad_context_id++;
    }

    uint32_t fmt = *fmt_p;
    uint32_t fps = *fps_p;
    int ntsc = (*ntsc_p == 0u) ? 1 : 0;      /* 0=NTSC, 1=PAL */
    uint32_t qual = ntsc ? *qual24_p : *qual25_p;
    /* Bidirectional Proxy <-> OpenGate mutual exclusion (Direction A: Proxy ON -> OG greyed out):
     * PRM 0x5a7 (0x28f5218 -> 0x7fec8b0), proven by convert2proxyParams (0x3605b38) & live 6.99/7.00 dumps:
     * 0 = PROXY_RECORDING_ON, 1 = PROXY_RECORDING_OFF, 2 = INVALID. */
    uint32_t proxy_raw = *proxy_p;
    int proxy = (proxy_raw == 0u) ? 1 : 0;
    uint32_t apsc = *apsc_p;                 /* 0=On, 1=Auto, 2=Off */
    const volatile uint8_t *apsc_meta = native_apsc_disabled_get();
    /* Forced 4K 60p/50p APS-C crop depends on the current 4K format's own FPS PRM
     * (PRM 0x52f for XAVC HS 4K, PRM 0x530 for XAVC S 4K). */
    uint32_t cur_4k_fps = (fmt == RAW_XAVC_HS_4K && hs_fps_p) ? *hs_fps_p :
                          (fmt == RAW_XAVC_S_4K ? *fps_p : (ntsc ? 0u : 1u));
    int apsc_forced = apsc_meta && apsc_meta[0x1b] != 0u &&
                      ((ntsc && cur_4k_fps == 0u) || (!ntsc && cur_4k_fps == 1u)) &&
                      (fmt == 6u || fmt == 7u || fmt == 9u);
    og_readout readout = (apsc != 0u) ? OG_READOUT_FULL :
                         (apsc_forced ? OG_READOUT_FORCED_CROP : OG_READOUT_CROP);
    int rec = (int)__atomic_load_n(&ad_rec_active, __ATOMIC_ACQUIRE);
    int wbusy = (int)__atomic_load_n(&ad_writer_busy, __ATOMIC_ACQUIRE);

    uint32_t w = 1920u, h = 1080u;
    if (mode_hint != OG_OFF) {
        const og_movie_profile *prof = og_movie_profile_for(mode_hint);
        if (prof) { w = prof->width; h = prof->height; }
    } else {
        ordinary_dimensions(fmt, &w, &h);
    }

    *out = (og_movie_observation){
        .config = { mode_hint, fmt, fps, qual, w, h },
        .context_id = ad_context_id,
        .movie = (int)movie,
        .ntsc = ntsc,
        .proxy = proxy,
        .recording = rec,
        .writer_busy = wbusy,
        .ready = 1,
        .readout = readout
    };
    uint32_t a0 = ((*dial & 0xffu) << 24) | ((*ntsc_p & 0xffu) << 16) |
                  ((proxy_raw & 0xffu) << 8) | (apsc & 0xffu);
    uint32_t a1 = ((uint32_t)adapter_engine.phase << 16) | ((fmt & 0xffu) << 8) |
                  ((uint32_t)(apsc_forced ? 4u : 0u)) |
                  ((uint32_t)(rec ? 1u : 0u) << 1) | (uint32_t)(wbusy ? 1u : 0u);
    if (!__atomic_load_n(&ad_diag_seen, __ATOMIC_ACQUIRE) ||
        __atomic_load_n(&ad_diag_a0, __ATOMIC_ACQUIRE) != a0 ||
        __atomic_load_n(&ad_diag_a1, __ATOMIC_ACQUIRE) != a1) {
        __atomic_store_n(&ad_diag_a0, a0, __ATOMIC_RELEASE);
        __atomic_store_n(&ad_diag_a1, a1, __ATOMIC_RELEASE);
        __atomic_store_n(&ad_diag_seen, 1u, __ATOMIC_RELEASE);
        og_event diag = {
            .source = OG_SOURCE_AP,
            .event = OG_EVENT_MENU_GUARD,
            .context_id = ad_context_id,
            .mode = (uint32_t)mode_hint,
            .result = (int32_t)((!movie ? 1 : 0) | (proxy ? 4 : 0) |
                                (readout == OG_READOUT_CROP ? 8 : 0) | (rec ? 16 : 0) | (wbusy ? 32 : 0)),
            .arg0 = a0,
            .arg1 = a1,
            .flags = OG_EVENT_UNCORRELATED
        };
        og_event_runtime_emit(&diag);
    }
    return 0;
}

static og_mode ensure_saved_mode(void)
{
    if (!__atomic_load_n(&ad_saved_loaded, __ATOMIC_ACQUIRE)) {
        og_mode m = og_record_load();
        __atomic_store_n(&ad_saved_mode, (uint32_t)m, __ATOMIC_RELEASE);
        __atomic_store_n(&ad_saved_loaded, 1u, __ATOMIC_RELEASE);
        return m;
    }
    return (og_mode)__atomic_load_n(&ad_saved_mode, __ATOMIC_ACQUIRE);
}

static int adapter_submit(void *unused, uint64_t request_id, const og_movie_config *target)
{
    (void)unused;
    if (__atomic_load_n(&ad_phase, __ATOMIC_ACQUIRE) != AD_IDLE)
        return -1;
    uint32_t alias = target->mode == OG_OFF ? raw_to_alias(target->format) : ALIAS_XAVC_S_4K;
    if (!alias) return -2;

    port_ensure_event_runtime();
    if (request_id != 0u) {
        ad_direct_reconcile = 0u;
        if (!adapter_engine.recovering)
            __atomic_store_n(&ad_auto_faulted, 0u, __ATOMIC_RELEASE);
    }
    ad_req_id = request_id;
    ad_target_cfg = *target;
    ad_target_alias = alias;
    ad_target_ntsc = (*native_ntsc_get() == 0u) ? 1u : 0u;
    clear_phase_signals();

    /* Strict HD-park policy (#9 refinement #2):
     * Skip HD park ONLY when already parked in XAVC S HD (8) with neither R358 FF nor OG active.
     * For all other switches (any 4K 6/7/9, FF <-> OG, or exiting OG), perform the ~150 ms HD park
     * before og_fw_apply() so CP/AVCAM/MPR never tear mid-stream or hit CP CMD 0x4000 no-op. */
    uint32_t cur_fmt = *native_format_get();
    uint32_t applied = __atomic_load_n(&ad_applied_mode, __ATOMIC_ACQUIRE);
    if (cur_fmt == RAW_XAVC_S_HD && !r358_ff_active() && applied == (uint32_t)OG_OFF) {
        ad_hd_bounced = 0u;
        ad_settle_ticks = 1u;
        ad_deadline_ticks = AD_DEADLINE_TICKS;
        __atomic_store_n(&ad_phase, AD_WAIT_HD_SETTLE, __ATOMIC_RELEASE);
        notify_file_format_ui();
    } else {
        /* Main 7.00: Cleanly retire active FF & clear uc4k60.intent=0 before HD park so
         * og_native_menu_stock_commit(138) always uses Sony's stock ordinary path without
         * movie_submit owner_tid/slot error=6 or R334 auto-restore pulling 137 back to FF. */
        if (r358_ff_active() && r359_prepare_og_exit() != 0u)
            return -3;
        ad_hd_bounced = 1u;
        ad_deadline_ticks = AD_DEADLINE_TICKS;
        __atomic_store_n(&ad_phase, AD_WAIT_HD_SEQ, __ATOMIC_RELEASE);
        (void)og_native_menu_stock_commit(ALIAS_XAVC_S_HD);
    }
    return 0;
}

static og_status adapter_apply(void *unused, og_mode mode)
{
    (void)unused;
    og_mode prev = (og_mode)__atomic_load_n(&ad_applied_mode, __ATOMIC_ACQUIRE);
    og_status s = og_fw_apply(mode, prev, (int)ad_target_ntsc);
    if (s == OG_OK)
        __atomic_store_n(&ad_applied_mode, (uint32_t)mode, __ATOMIC_RELEASE);
    return s;
}

static og_status adapter_save(void *unused, og_mode mode)
{
    (void)unused;
    og_status s = og_record_save(mode);
    if (s == OG_OK) {
        __atomic_store_n(&ad_saved_mode, (uint32_t)mode, __ATOMIC_RELEASE);
        __atomic_store_n(&ad_saved_loaded, 1u, __ATOMIC_RELEASE);
    }
    return s;
}

static void init_engine_for_movie(void)
{
    og_movie_observation obs;
    og_mode known = (og_mode)__atomic_load_n(&ad_applied_mode, __ATOMIC_ACQUIRE);
    if (read_raw_observation(&obs, OG_OFF)) return;
    if (!obs.movie || obs.recording || obs.writer_busy) return;
    if (known != OG_OFF && !r358_ff_active() && carrier_ok_for(&obs)) {
        const og_movie_profile *prof = og_movie_profile_for(known);
        if (prof) {
            obs.config.mode = known;
            obs.config.width = prof->width;
            obs.config.height = prof->height;
        }
    }
    volatile og_movie_ops runtime_ops;
    runtime_ops.user = 0;
    runtime_ops.submit = adapter_submit;
    runtime_ops.apply = adapter_apply;
    runtime_ops.save = adapter_save;
    og_movie_ops ops = runtime_ops;
    if (og_movie_switch_init(&adapter_engine, &og_a7m4_values, &ops, &obs) == OG_SWITCH_OK) {
        og_movie_set_trace(&adapter_engine, adapter_trace, 0);
        __atomic_store_n(&ad_inited, 1u, __ATOMIC_RELEASE);
    }
}

static int adapter_observe(og_movie_observation *out)
{
    uint32_t phase = __atomic_load_n(&ad_phase, __ATOMIC_ACQUIRE);
    og_mode hint = __atomic_load_n(&ad_inited, __ATOMIC_ACQUIRE) ? adapter_engine.active.mode : OG_OFF;
    if (read_raw_observation(out, hint)) return -1;

    if (phase == AD_IDLE && out->movie) {
        if (!__atomic_load_n(&ad_inited, __ATOMIC_ACQUIRE) ||
            adapter_engine.phase == OG_SWITCH_FAULT ||
            adapter_engine.context_id != out->context_id) {
            init_engine_for_movie();
            if (__atomic_load_n(&ad_inited, __ATOMIC_ACQUIRE) &&
                read_raw_observation(out, adapter_engine.active.mode))
                return -1;
        } else if (adapter_engine.phase == OG_SWITCH_IDLE) {
            if (adapter_engine.active.mode == OG_OFF) {
                adapter_engine.active = out->config;
            } else if (r358_ff_active() || !carrier_ok_for(out)) {
                out->config.mode = OG_OFF;
                ordinary_dimensions(out->config.format, &out->config.width, &out->config.height);
                adapter_engine.active = out->config;
            }
        }
    }
    return 0;
}

static int adapter_resolve(uint32_t raw, og_movie_config *out)
{
    if (!raw_to_alias(raw)) return -1;
    uint32_t w, h;
    ordinary_dimensions(raw, &w, &h);
    int ntsc = (*native_ntsc_get() == 0u) ? 1 : 0;
    *out = (og_movie_config){
        .mode = OG_OFF,
        .format = raw,
        .frame_rate = *native_frame_get(),
        .quality = ntsc ? *native_quality_get() : *native_s4k25_quality_get(),
        .width = w,
        .height = h
    };
    return 0;
}

void og_movie_adapter_bind(void)
{
    og_native_menu_bind(&adapter_engine, adapter_observe, adapter_resolve);
    init_engine_for_movie();
}

int og_movie_adapter_busy(void) { return __atomic_load_n(&ad_phase, __ATOMIC_ACQUIRE) != AD_IDLE; }
uint32_t og_movie_adapter_phase(void) { return __atomic_load_n(&ad_phase, __ATOMIC_ACQUIRE); }
const og_movie_switch *og_movie_adapter_engine(void) { return &adapter_engine; }

void og_movie_adapter_on_native_activity(void)
{
    if (__atomic_load_n(&ad_phase, __ATOMIC_ACQUIRE) == AD_IDLE)
        __atomic_store_n(&ad_idle_settle_ticks, AD_AUTO_SETTLE_TICKS, __ATOMIC_RELEASE);
}

void og_movie_adapter_on_power_on(void)
{
    __atomic_store_n(&ad_need_cp_verify, 1u, __ATOMIC_RELEASE);
    og_mode applied = (og_mode)__atomic_load_n(&ad_applied_mode, __ATOMIC_ACQUIRE);
    if (applied != OG_OFF && !r358_ff_active()) {
        const volatile uint32_t *ntsc_p = native_ntsc_get();
        int ntsc = (!ntsc_p || *ntsc_p == 0u) ? 1 : 0;
        (void)og_fw_mpr_set_mode(applied, ntsc);
    }
}

void og_movie_adapter_on_seq_assigned(uint64_t token)
{
    (void)token;
    uint32_t phase = __atomic_load_n(&ad_phase, __ATOMIC_ACQUIRE);
    if (phase == AD_IDLE) {
        __atomic_store_n(&ad_idle_settle_ticks, AD_AUTO_SETTLE_TICKS, __ATOMIC_RELEASE);
    } else if (phase == AD_WAIT_HD_SEQ || phase == AD_WAIT_HD_SETTLE ||
               phase == AD_WAIT_TARGET_SEQ || phase == AD_WAIT_TARGET_SETTLE) {
        __atomic_fetch_add(&ad_seq_assigned, 1u, __ATOMIC_ACQ_REL);
        if (phase == AD_WAIT_HD_SETTLE) {
            ad_deadline_ticks = AD_DEADLINE_TICKS;
            __atomic_store_n(&ad_phase, AD_WAIT_HD_SEQ, __ATOMIC_RELEASE);
        } else if (phase == AD_WAIT_TARGET_SETTLE) {
            ad_deadline_ticks = AD_DEADLINE_TICKS;
            __atomic_store_n(&ad_phase, AD_WAIT_TARGET_SEQ, __ATOMIC_RELEASE);
        }
    }
}

void og_movie_adapter_on_seq_return(uint64_t token)
{
    (void)token;
    uint32_t phase = __atomic_load_n(&ad_phase, __ATOMIC_ACQUIRE);
    if (phase == AD_IDLE) {
        __atomic_store_n(&ad_idle_settle_ticks, AD_AUTO_SETTLE_TICKS, __ATOMIC_RELEASE);
    } else if (phase == AD_WAIT_HD_SEQ) {
        uint32_t done = __atomic_add_fetch(&ad_seq_returned, 1u, __ATOMIC_ACQ_REL);
        if (done >= __atomic_load_n(&ad_seq_assigned, __ATOMIC_ACQUIRE)) {
            ad_settle_ticks = 2u;
            __atomic_store_n(&ad_phase, AD_WAIT_HD_SETTLE, __ATOMIC_RELEASE);
        }
    } else if (phase == AD_WAIT_TARGET_SEQ) {
        uint32_t done = __atomic_add_fetch(&ad_seq_returned, 1u, __ATOMIC_ACQ_REL);
        if (done >= __atomic_load_n(&ad_seq_assigned, __ATOMIC_ACQUIRE)) {
            ad_settle_ticks = 2u;
            __atomic_store_n(&ad_phase, AD_WAIT_TARGET_SETTLE, __ATOMIC_RELEASE);
        }
    }
}

void og_movie_adapter_on_enter_rec(int32_t result)
{
    __atomic_store_n(&ad_mpr_standby, result == 0 ? 1u : 0u, __ATOMIC_RELEASE);
    uint32_t phase = __atomic_load_n(&ad_phase, __ATOMIC_ACQUIRE);
    if (phase == AD_IDLE) {
        __atomic_store_n(&ad_idle_settle_ticks, AD_AUTO_SETTLE_TICKS, __ATOMIC_RELEASE);
    } else if (phase == AD_WAIT_HD_SEQ || phase == AD_WAIT_HD_SETTLE ||
               phase == AD_WAIT_TARGET_SEQ || phase == AD_WAIT_TARGET_SETTLE) {
        __atomic_store_n(&ad_enter_result, result, __ATOMIC_RELEASE);
        __atomic_store_n(&ad_enter_seen, 1u, __ATOMIC_RELEASE);
    }
}

void og_movie_adapter_on_exit_rec(int32_t result)
{
    (void)result;
    __atomic_store_n(&ad_mpr_standby, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&ad_need_cp_verify, 1u, __ATOMIC_RELEASE);
    if (__atomic_load_n(&ad_phase, __ATOMIC_ACQUIRE) == AD_IDLE)
        __atomic_store_n(&ad_idle_settle_ticks, AD_AUTO_SETTLE_TICKS, __ATOMIC_RELEASE);
}

void og_movie_adapter_on_cp_reply(uint8_t size, uint8_t sysfr, uint32_t reply_code)
{
    uint32_t phase = __atomic_load_n(&ad_phase, __ATOMIC_ACQUIRE);
    if (phase == AD_IDLE) {
        __atomic_store_n(&ad_idle_settle_ticks, AD_AUTO_SETTLE_TICKS, __ATOMIC_RELEASE);
    } else if (phase == AD_WAIT_HD_SEQ || phase == AD_WAIT_HD_SETTLE ||
               phase == AD_WAIT_TARGET_SEQ || phase == AD_WAIT_TARGET_SETTLE) {
        __atomic_store_n(&ad_cp_size, size, __ATOMIC_RELEASE);
        __atomic_store_n(&ad_cp_sysfr, sysfr, __ATOMIC_RELEASE);
        __atomic_store_n(&ad_cp_reply, reply_code, __ATOMIC_RELEASE);
        if (reply_code != CP_REPLY_OK)
            __atomic_store_n(&ad_cp_error, reply_code ? reply_code : 1u, __ATOMIC_RELEASE);
        __atomic_store_n(&ad_cp_seen, 1u, __ATOMIC_RELEASE);
    }
}

void og_movie_adapter_on_rec_state(int recording, int writer_busy)
{
    __atomic_store_n(&ad_rec_active, recording ? 1u : 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&ad_writer_busy, writer_busy ? 1u : 0u, __ATOMIC_RELEASE);
}

static void fail_current_switch(int native_err)
{
    __atomic_store_n(&ad_auto_faulted, 1u, __ATOMIC_RELEASE);
    __atomic_store_n(&ad_idle_settle_ticks, AD_AUTO_SETTLE_TICKS, __ATOMIC_RELEASE);
    if (ad_direct_reconcile) {
        ad_direct_reconcile = 0u;
        __atomic_store_n(&ad_phase, AD_IDLE, __ATOMIC_RELEASE);
        return;
    }
    og_movie_observation obs;
    if (read_raw_observation(&obs, ad_target_cfg.mode)) {
        __atomic_store_n(&ad_phase, AD_IDLE, __ATOMIC_RELEASE);
        return;
    }
    __atomic_store_n(&ad_phase, AD_IDLE, __ATOMIC_RELEASE);
    (void)og_movie_complete(&adapter_engine, ad_req_id, native_err, &obs);
    notify_file_format_ui();
}

static int fw_mode_matches(og_mode expected)
{
    uint32_t cp_mode = 0u, mpr_mode = 0u;
    if (og_fw_cp_get_mode(&cp_mode) != 0)
        return -1;
    if (og_fw_mpr_get_mode(&mpr_mode) != 0)
        return -1;
    return (cp_mode == (uint32_t)expected && mpr_mode == (uint32_t)expected) ? 1 : 0;
}

static void maybe_auto_reconcile_idle(void)
{
    uint32_t settle = __atomic_load_n(&ad_idle_settle_ticks, __ATOMIC_ACQUIRE);
    if (settle) {
        __atomic_store_n(&ad_idle_settle_ticks, settle - 1u, __ATOMIC_RELEASE);
        return;
    }
    if (!__atomic_load_n(&ad_mpr_standby, __ATOMIC_ACQUIRE))
        return;
    if (__atomic_load_n(&ad_auto_faulted, __ATOMIC_ACQUIRE))
        return;
    if (r358_ff_active())
        return;

    og_movie_observation obs;
    if (adapter_observe(&obs)) return;
    if (!obs.movie || obs.recording || obs.writer_busy || adapter_engine.phase != OG_SWITCH_IDLE)
        return;

    og_mode saved = ensure_saved_mode();
    og_mode applied = (og_mode)__atomic_load_n(&ad_applied_mode, __ATOMIC_ACQUIRE);
    int carrier_ok = carrier_ok_for(&obs);

    if (saved != OG_OFF && applied != OG_OFF && carrier_ok &&
        __atomic_load_n(&ad_need_cp_verify, __ATOMIC_ACQUIRE)) {
        int synced = fw_mode_matches(applied);
        if (synced < 0) {
            __atomic_store_n(&ad_idle_settle_ticks, AD_AUTO_SETTLE_TICKS, __ATOMIC_RELEASE);
            return;
        }
        __atomic_store_n(&ad_need_cp_verify, 0u, __ATOMIC_RELEASE);
        if (synced == 0) {
            __atomic_store_n(&ad_applied_mode, (uint32_t)OG_OFF, __ATOMIC_RELEASE);
            applied = OG_OFF;
            if (adapter_engine.active.mode != OG_OFF) {
                adapter_engine.active.mode = OG_OFF;
                ordinary_dimensions(adapter_engine.active.format,
                                    &adapter_engine.active.width,
                                    &adapter_engine.active.height);
                obs.config = adapter_engine.active;
            }
        }
    }

    if (saved != OG_OFF && applied == OG_OFF) {
        if (carrier_ok) {
            og_movie_config target;
            if (og_movie_target_for(&og_a7m4_values, saved, obs.ntsc, 0, &target) == OG_SWITCH_OK) {
                og_switch_result r = og_movie_request(&adapter_engine, &target, &obs);
                if (r != OG_SWITCH_PENDING && r != OG_SWITCH_OK)
                    __atomic_store_n(&ad_auto_faulted, 1u, __ATOMIC_RELEASE);
            }
        } else {
            (void)adapter_save(0, OG_OFF);
        }
        return;
    }

    if (applied != OG_OFF && !carrier_ok) {
        if (saved != OG_OFF)
            (void)adapter_save(0, OG_OFF);
        og_movie_config target = obs.config;
        target.mode = OG_OFF;
        ordinary_dimensions(target.format, &target.width, &target.height);
        ad_direct_reconcile = 1u;
        if (adapter_submit(0, 0u, &target) != 0) {
            ad_direct_reconcile = 0u;
            __atomic_store_n(&ad_auto_faulted, 1u, __ATOMIC_RELEASE);
        }
    }
}

void og_movie_adapter_tick(void)
{
    uint32_t phase = __atomic_load_n(&ad_phase, __ATOMIC_ACQUIRE);
    if (phase == AD_IDLE) {
        maybe_auto_reconcile_idle();
        return;
    }

    if (phase == AD_WAIT_FF_COMMIT) {
        if (ad_settle_ticks) {
            ad_settle_ticks--;
            return;
        }
        clear_phase_signals();
        if (og_r358_commit_ff(ad_target_alias) == 0) {
            ad_deadline_ticks = AD_DEADLINE_TICKS;
            __atomic_store_n(&ad_phase, AD_WAIT_TARGET_SEQ, __ATOMIC_RELEASE);
            return;
        }
        if (ad_deadline_ticks) {
            ad_deadline_ticks--;
            ad_settle_ticks = 2u;
            return;
        }
        fail_current_switch(-30);
        return;
    }

    if (phase == AD_WAIT_HD_SEQ || phase == AD_WAIT_TARGET_SEQ) {
        if (phase == AD_WAIT_TARGET_SEQ &&
            ad_target_cfg.mode == OG_OFF && is_ff_alias(ad_target_alias)) {
            if (r358_ff_failed()) {
                fail_current_switch(-31);
                return;
            }
            if (r358_ff_applied() &&
                *native_format_get() == expected_native_fmt(ad_target_cfg.format)) {
                ad_settle_ticks = 1u;
                __atomic_store_n(&ad_phase, AD_WAIT_TARGET_SETTLE, __ATOMIC_RELEASE);
                return;
            }
        }
        if (ad_deadline_ticks) {
            ad_deadline_ticks--;
            return;
        }
        fail_current_switch(-110);
        return;
    }

    if (phase == AD_WAIT_HD_SETTLE) {
        if (ad_settle_ticks) {
            ad_settle_ticks--;
            return;
        }
        if (ad_hd_bounced) {
            int hard_err = (__atomic_load_n(&ad_enter_seen, __ATOMIC_ACQUIRE) &&
                            __atomic_load_n(&ad_enter_result, __ATOMIC_ACQUIRE) != 0) ||
                           __atomic_load_n(&ad_cp_error, __ATOMIC_ACQUIRE) != 0u;
            int ok = !hard_err && !r358_ff_active() &&
                     __atomic_load_n(&ad_enter_seen, __ATOMIC_ACQUIRE) &&
                     __atomic_load_n(&ad_cp_seen, __ATOMIC_ACQUIRE) &&
                     __atomic_load_n(&ad_cp_reply, __ATOMIC_ACQUIRE) == CP_REPLY_OK &&
                     __atomic_load_n(&ad_cp_size, __ATOMIC_ACQUIRE) == CP_SIZE_HD &&
                     *native_format_get() == RAW_XAVC_S_HD;
            if (!ok) {
                if (!hard_err && ad_deadline_ticks) {
                    ad_deadline_ticks--;
                    return;
                }
                fail_current_switch(-11);
                return;
            }
        } else if (*native_format_get() != RAW_XAVC_S_HD || r358_ff_active()) {
            fail_current_switch(-12);
            return;
        }

        __atomic_store_n(&ad_phase, AD_APPLYING, __ATOMIC_RELEASE);

        og_movie_observation obs;
        if (ad_direct_reconcile) {
            if (adapter_apply(0, ad_target_cfg.mode) != OG_OK) {
                fail_current_switch(-14);
                return;
            }
            (void)adapter_save(0, ad_target_cfg.mode);
        } else {
            if (read_raw_observation(&obs, ad_target_cfg.mode)) {
                fail_current_switch(-13);
                return;
            }
            obs.config = ad_target_cfg;
            og_switch_result sp = og_movie_safe_point(&adapter_engine, ad_req_id, &obs, 1);
            if (sp != OG_SWITCH_OK) {
                fail_current_switch(-(int)sp);
                return;
            }
        }

        /* Configure S4K frame rate & quality for OpenGate target (NTSC 24p/16 or PAL 25p/14).
         * Skip when transitioning OG -> FF (0x1606/0x1607) because R359 manages 60p/50p + 200M. */
        if (ad_target_cfg.mode != OG_OFF) {
            if (*native_frame_get() != ad_target_cfg.frame_rate)
                native_s4k_frame_set(ad_target_cfg.frame_rate);
            if (ad_target_ntsc) {
                if (*native_quality_get() != ad_target_cfg.quality)
                    native_s4k24_quality_set(ad_target_cfg.quality);
            } else {
                if (*native_s4k25_quality_get() != ad_target_cfg.quality)
                    native_s4k25_quality_set(ad_target_cfg.quality);
            }
        } else if (!is_ff_alias(ad_target_alias)) {
            if (*native_frame_get() != ad_target_cfg.frame_rate)
                native_s4k_frame_set(ad_target_cfg.frame_rate);
            if (ad_target_ntsc) {
                if (*native_quality_get() != ad_target_cfg.quality)
                    native_s4k24_quality_set(ad_target_cfg.quality);
            } else {
                if (*native_s4k25_quality_get() != ad_target_cfg.quality)
                    native_s4k25_quality_set(ad_target_cfg.quality);
            }
        }

        if (ad_target_cfg.mode == OG_OFF && ad_target_cfg.format == RAW_XAVC_S_HD) {
            int native_err = read_raw_observation(&obs, OG_OFF) ? -22 : 0;
            uint32_t was_recovering = adapter_engine.recovering ? 1u : 0u;
            __atomic_store_n(&ad_idle_settle_ticks, AD_AUTO_SETTLE_TICKS, __ATOMIC_RELEASE);
            __atomic_store_n(&ad_phase, AD_IDLE, __ATOMIC_RELEASE);
            og_switch_result cr = OG_SWITCH_OK;
            if (ad_direct_reconcile) {
                ad_direct_reconcile = 0u;
                if (!native_err) adapter_engine.active = obs.config;
            } else {
                cr = og_movie_complete(&adapter_engine, ad_req_id, native_err, &obs);
            }
            __atomic_store_n(&ad_auto_faulted, (native_err || was_recovering || cr != OG_SWITCH_OK) ? 1u : 0u,
                             __ATOMIC_RELEASE);
            notify_file_format_ui();
            if (!native_err)
                maybe_trigger_lcd_refresh();
            return;
        }

        clear_phase_signals();
        ad_deadline_ticks = AD_DEADLINE_TICKS;
        if (ad_target_cfg.mode == OG_OFF && is_ff_alias(ad_target_alias)) {
            if (og_r358_commit_ff(ad_target_alias) != 0) {
                /* Retry transient R358 busy/pending (error 2/6/-1) cleanly on subsequent ticks
                 * instead of failing (-30) and rolling back to OpenGate. */
                ad_settle_ticks = 2u;
                __atomic_store_n(&ad_phase, AD_WAIT_FF_COMMIT, __ATOMIC_RELEASE);
                return;
            }
            __atomic_store_n(&ad_phase, AD_WAIT_TARGET_SEQ, __ATOMIC_RELEASE);
        } else {
            __atomic_store_n(&ad_phase, AD_WAIT_TARGET_SEQ, __ATOMIC_RELEASE);
            (void)og_native_menu_stock_commit(ad_target_alias);
        }
        return;
    }

    if (phase == AD_WAIT_TARGET_SETTLE) {
        if (ad_settle_ticks) {
            ad_settle_ticks--;
            return;
        }
        int hard_err = (__atomic_load_n(&ad_enter_seen, __ATOMIC_ACQUIRE) &&
                        __atomic_load_n(&ad_enter_result, __ATOMIC_ACQUIRE) != 0) ||
                       __atomic_load_n(&ad_cp_error, __ATOMIC_ACQUIRE) != 0u;
        uint32_t exp_fmt = expected_native_fmt(ad_target_cfg.format);
        uint32_t exp_sysfr = ad_target_ntsc ? CP_SYSFR_24P : CP_SYSFR_25P;
        int ok, mode_ok;
        if (ad_target_cfg.mode == OG_OFF && is_ff_alias(ad_target_alias)) {
            if (r358_ff_failed())
                hard_err = 1;
            ok = !hard_err && *native_format_get() == exp_fmt;
            /* Wait for ENTER_REC (or ~1s fallback) before completing OG->FF & refreshing LCD so
             * VDF IPC is never issued mid-stream while CP/AVCAM transition HD -> 4K 60p/50p. */
            mode_ok = ok && r358_ff_applied() &&
                      (__atomic_load_n(&ad_enter_seen, __ATOMIC_ACQUIRE) != 0u ||
                       ad_deadline_ticks < 200u);
        } else {
            ok = !hard_err &&
                 __atomic_load_n(&ad_enter_seen, __ATOMIC_ACQUIRE) &&
                 __atomic_load_n(&ad_cp_seen, __ATOMIC_ACQUIRE) &&
                 __atomic_load_n(&ad_cp_reply, __ATOMIC_ACQUIRE) == CP_REPLY_OK &&
                 *native_format_get() == exp_fmt;
            mode_ok = ok && (ad_target_cfg.mode == OG_OFF ||
                             (__atomic_load_n(&ad_cp_size, __ATOMIC_ACQUIRE) == CP_SIZE_4K &&
                              __atomic_load_n(&ad_cp_sysfr, __ATOMIC_ACQUIRE) == exp_sysfr));
        }
        if (!mode_ok && !hard_err && ad_deadline_ticks) {
            ad_deadline_ticks--;
            return;
        }
        int native_err = !ok ? -20 : (!mode_ok ? -21 : 0);

        og_movie_observation obs;
        if (read_raw_observation(&obs, ad_target_cfg.mode)) native_err = -22;
        if (is_ff_alias(ad_target_alias) && !native_err) {
            /* Keep active.format matching the requested target for og_movie_complete(). */
            obs.config.format = ad_target_cfg.format;
            obs.config.frame_rate = ad_target_cfg.frame_rate;
            obs.config.quality = ad_target_cfg.quality;
            ordinary_dimensions(obs.config.format, &obs.config.width, &obs.config.height);
        }

        uint32_t was_recovering = adapter_engine.recovering ? 1u : 0u;
        __atomic_store_n(&ad_idle_settle_ticks, AD_AUTO_SETTLE_TICKS, __ATOMIC_RELEASE);
        __atomic_store_n(&ad_phase, AD_IDLE, __ATOMIC_RELEASE);
        og_switch_result cr = OG_SWITCH_OK;
        if (ad_direct_reconcile) {
            ad_direct_reconcile = 0u;
            if (!native_err) adapter_engine.active = obs.config;
        } else {
            cr = og_movie_complete(&adapter_engine, ad_req_id, native_err, &obs);
        }
        __atomic_store_n(&ad_auto_faulted, (native_err || was_recovering || cr != OG_SWITCH_OK) ? 1u : 0u,
                         __ATOMIC_RELEASE);
        notify_file_format_ui();
        if (!native_err)
            maybe_trigger_lcd_refresh();
    }
}
