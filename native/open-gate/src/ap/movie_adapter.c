/* GPL-3.0. Unified Pure Firmware-Branch OpenGate + 0x5002 3.5K OG/HD direct-switching adapter (main 7.04):
 * - ZERO runtime memory injection (no og_mem.c, no /dev/mem, no /proc/self/mem, no DMA, no dmm_alloc).
 * - Synchronizes libmpr.so (0x4f01/0x4f02, ~20 ns) & CPAPP-B.BIN ('OGCP' CMD 0x4000, <1 ms);
 *   av-cam.bin is 100% stateless (width, height) dispatch.
 * - Supports:
 *     1..2: 4K / 5.7K 3:2 OpenGate (NTSC 24p & PAL 25p, Proxy OFF required)
 *     3..4: 0x5002 3.5K OG (3504x2336 H.265 / H.264, 60/50/30/25/24p, Full-Frame crop override at 60/50p, Proxy OFF)
 *     5..6: 0x5002 3.5K HD (3.5K->1920x1080 H.264 / H.265, 60/50/30/25/24p, Proxy allowed)
 * - Universal park policy (HD 138 park for 4K targets; 4K 137 park for HD targets) prevents CP/MPR tears
 *   and Sony same-format menu no-op hangs across every transition pair.
 */
#include "movie_format.h"
#include "movie_adapter.h"
#include "native_menu.h"
#include "og_fw_sync.h"
#include "og_config.h"

typedef struct { uint32_t id, first, second; } og_setting_req;
typedef struct { uint32_t id, mode1, mode2, sub1, sub2; } og_load_req;
typedef struct { uint32_t id, mr_slot; } og_save_req;

extern const volatile uint32_t *native_mode(void);
extern const volatile uint32_t *native_exposure_mode(void);
extern const volatile uint32_t *native_mr_slot_get(void);
extern const volatile uint32_t *native_mr_sub_get(void);
extern const volatile uint32_t *native_mr_save_sub_get(void);
extern const volatile uint32_t *native_format_get(void);
extern const volatile uint32_t *native_frame_get(void);
extern const volatile uint32_t *native_hs_frame_get(void);
extern const volatile uint32_t *native_shd_frame_get(void);
extern const volatile uint32_t *native_sihd_frame_get(void);
extern const volatile uint32_t *native_s4k60_quality_get(void);
extern const volatile uint32_t *native_quality_get(void);
extern const volatile uint32_t *native_s4k25_quality_get(void);
extern const volatile uint32_t *native_shd60_quality_get(void);
extern const volatile uint32_t *native_shd25_quality_get(void);
extern const volatile uint32_t *native_shd24_quality_get(void);
extern const volatile uint32_t *native_ntsc_get(void);
extern const volatile uint32_t *native_proxy_get(void);
extern const volatile uint32_t *native_proxy_setting_get(void);
extern const volatile uint32_t *native_fn_grid_mid_ptr(void);
extern const volatile uint32_t *native_apsc_get(void);
extern const volatile uint8_t *native_apsc_disabled_get(void);
extern const volatile uint32_t *native_sq_cap_fps_get(void);
extern const volatile uint32_t *native_panel_sel_get(void);
extern const volatile uint32_t r358_frontend_state[8];
extern volatile uint32_t r334_restore_state_sym[12];
extern const volatile uint32_t model_frame_size_sym;
extern uint32_t r359_switch_guard_active(void);
extern uint64_t r359_monotonic_ms(void);
extern void r359_switch_guard_disarm(void);
extern uint32_t r359_prepare_og_exit(void);
extern void native_r312_save_intent(uint32_t wanted);
extern int previous_proxy_leaf_disabled(void);
extern int previous_proxy_opt_on_disabled(void);
extern int previous_apsc_leaf_disabled(void);
extern int previous_apsc_opt_on_disabled(void);
extern int previous_apsc_opt_auto_disabled(void);
extern int previous_apsc_opt_off_disabled(void);
extern void previous_toggle_super_35mm(void *ctx);
extern void previous_set_super_35mm(void *ctx, uint32_t val);
extern int previous_hs_fps_leaf_disabled(void);
extern int previous_s4k_fps_leaf_disabled(void);
extern int previous_sihd_fps_leaf_disabled(void);
extern void stock_set_media_transfer_rate_impl(void *impl, uint32_t slot, uint32_t rate, uint32_t media_type);
extern void stock_eval_movie_media_rate(void *in_req, void *out_buf);
extern void previous_fn_grid_req(void *pres, const uint32_t *s1, const uint32_t *s2, const uint32_t *s3);

extern void native_s4k_frame_set(uint32_t);
extern void native_hs_frame_set(uint32_t);
extern void native_shd_frame_set(uint32_t);
extern void native_sihd_frame_set(uint32_t);
extern void native_s4k60_quality_set(uint32_t);
extern void native_s4k24_quality_set(uint32_t);
extern void native_s4k25_quality_set(uint32_t);
extern void native_shd60_quality_set(uint32_t);
extern void native_shd25_quality_set(uint32_t);
extern void native_shd24_quality_set(uint32_t);
extern void native_model_lock(uint64_t guard[2]);
extern void native_model_unlock(uint64_t guard[2]);
extern void native_model_enter(void *);
extern void native_model_leave(void *);
extern void native_prop_ui_notify(uint32_t prop_id);
extern uint32_t previous_convert_codec_type_str(void *tbl, const void *std_str);
extern uint32_t stock_send_apsc(const og_setting_req *, uint32_t *);
extern uint32_t send_apsc(const og_setting_req *, uint32_t *);
extern void native_size(const og_setting_req *, uint32_t *);
extern void native_apsc_encode(uint32_t, uint32_t, uint8_t *);
extern void previous_r354_send_size(const og_setting_req *, uint32_t *);
extern uint32_t previous_r354_crop_send(const og_setting_req *, uint32_t *);
extern void previous_r356_batch_apsc_encode(uint32_t, uint32_t, uint8_t *);
extern void previous_r355_set_setting_load(const og_load_req *, uint32_t *);
extern void previous_set_setting_save(const og_save_req *, uint32_t *);
extern uint32_t previous_save_expand_mr(void *, uint32_t);
extern int previous_csnd_reclaim_eligible(void);
extern int previous_csnd_resource_tick(uint64_t base, uint32_t revision);
extern uint32_t previous_csnd_private_start(uint64_t base, void *c, uint32_t op, uint32_t slot,
                                            const uint32_t *a, uint32_t deadline);
extern void csnd_event_startup_sym(void);
extern uint8_t csnd_event_run_sym[128];
extern uint8_t csnd_resource_run_sym[2000];
extern void *csnd_native_manager_get_sym(void);
extern void csnd_maintenance_after_exec_sym(void *mgr, void *job);
__attribute__((visibility("hidden")))
extern uint8_t csnd_ap_state_sym[64];
extern int32_t fsys_open_plt(const char *path, void **out_handle, uint32_t mode);
extern int32_t fsys_close_plt(void *handle);
extern uint64_t previous_mr_batch_send(const void *, void *);
extern void previous_mr_cp_format(void *);
extern void previous_vdf_set_yuv_layout_ipc(uint32_t ch, const uint8_t *req, uint32_t req_len,
                                            uint8_t *rep, uint32_t rep_len);
extern void previous_vdf_set_yuv_mute(const uint8_t *req, uint32_t *rep);
extern void previous_rec_start_entry(void *ctx);
extern void ap_lut_sync_custcl_domain(void);
extern void ap_lut_sync_after_mr_load(void);
extern void ap_lut_replay_after_switch(void);
extern void ap_lut_invalidate_dmm_cache(void);
extern uint32_t ap_custcl_menu_disabled(void);
extern int ap_cdng_carrier_sync_pending(void);
extern volatile uint32_t g_lut_isp_state[4];
extern volatile uint32_t g_custcl_transition_hold;
extern void previous_rec_start_entry_alt(void);
extern void previous_rec_start_43(uint64_t mgr, uint32_t id, uint64_t data, uint32_t flags);
extern void previous_rec_start_44(uint64_t mgr, uint32_t id, uint64_t data, uint32_t flags);
extern void previous_rec_start_45(uint64_t mgr, uint32_t id, uint64_t data, uint32_t flags);
extern void previous_option_disabled_caution(void *ctx, uint32_t alias);
extern void native_inhibit_caution_set(void *mgr, const uint16_t *id_ptr);
extern void stock_inhibit_caution_get_data(void *mgr, void *arg1, void *out_buf);
extern void stock_inhibit_caution_clear(void *mgr, uint32_t id);
extern void *volatile native_caution_mgr_ptr;
extern int og_r358_commit_ff(uint32_t alias);
extern void port_ensure_event_runtime(void);
extern void ap_dcal_on_power_on(void);
extern void ap_dcal_on_cp_ready(void);
extern void ap_dcal_on_cp_alive(void);
extern void ap_hsb_on_power_on(void);
extern void ap_hsb_on_cp_ready(void);
extern void ap_hsb_on_cp_alive(void);
extern void ap_cdng_on_power_on(void);
extern void ap_cdng_on_cp_ready(void);
extern void ap_cdng_on_cp_alive(void);
extern void ap_pblut_on_power_on(void);
extern void ap_rp_on_power_ready(void);
extern uint32_t ap_cdng_option_disabled_reason(uint32_t alias);
extern uint32_t ap_cdng_menu_get_mode(void);
extern int ap_cdng_interlock_active(void);
__attribute__((visibility("hidden"))) extern const volatile uint32_t g_still_movie_switch;
__attribute__((visibility("hidden"))) extern const volatile uint32_t g_direct_rec;

enum {
    ALIAS_XAVC_HS_4K = 136u,
    ALIAS_XAVC_S_4K = 137u,
    ALIAS_XAVC_S_HD = 138u,
    ALIAS_XAVC_S_I_HD = 140u,
    ALIAS_FF_S4K = 0x1606u,
    ALIAS_FF_HS4K = 0x1607u,
    RAW_XAVC_HS_4K = 6u,
    RAW_XAVC_S_4K = 7u,
    RAW_XAVC_S_HD = 8u,
    RAW_XAVC_S_I_HD = 10u,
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
    AD_VDF_BLANK_TIMEOUT_TICKS = 110u,
    AD_VDF_BLANK_SETTLE_ENTER = 24u,
    AD_VDF_BLANK_SETTLE_NOENTER = 30u,
    AD_DEADLINE_TICKS = 250u,
    AD_AUTO_SETTLE_TICKS = 20u,
    AD_PROXY_POLL_MS = 100u,
    AD_PROXY_RECHECK_MS = 1000u,
    AD_MISMATCH_DEBOUNCE_TICKS = 50u,
    AD_PRE_MR_DEBOUNCE_TICKS = 10u,
    AD_MR_FF_WAIT_TICKS = 150u,
    AD_PREAPPLY_LCD_REFRESH_EARLY_TICKS = 15u,
    AD_PREAPPLY_LCD_REFRESH_LATE_TICKS = 45u
};

enum {
    AD_IDLE = 0u,
    AD_WAIT_HD_SEQ = 1u,
    AD_WAIT_HD_SETTLE = 2u,
    AD_APPLYING = 3u,
    AD_WAIT_TARGET_SEQ = 4u,
    AD_WAIT_TARGET_SETTLE = 5u,
    AD_WAIT_FF_COMMIT = 6u,
    AD_DEFERRED_COMPLETE = 7u
};

static og_movie_switch adapter_engine;
static uint32_t ad_phase;
static uint32_t ad_settle_ticks;
static uint32_t ad_deadline_ticks;
static uint32_t ad_target_alias;
static uint32_t ad_target_ff_parked;
static uint32_t ad_target_ntsc;
static uint32_t ad_hd_bounced;
static uint32_t ad_park_fmt;
static uint32_t ad_park_cp_size;
static uint32_t og_35k_size_advanced;
static uint64_t ad_req_id;
static og_movie_config ad_target_cfg;

static uint32_t ad_inited;
static uint32_t ad_last_movie;
static uint64_t ad_context_id;
static uint32_t ad_applied_mode;
static uint32_t ad_saved_loaded;
static uint32_t ad_saved_mode;
static uint32_t ad_mpr_standby;
static uint32_t ad_mpr_entered;
static uint32_t ad_preapply_lcd_refresh_stage;
static uint32_t ad_preapply_lcd_refresh_ticks;
static uint32_t ad_idle_settle_ticks;
static uint32_t ad_auto_faulted;
static uint32_t ad_direct_reconcile;
static uint32_t ad_need_cp_verify;
/* Both caches use mode + 1; zero means unknown, not OFF. */
static uint32_t ad_proxy_requested, ad_proxy_confirmed;
static uint32_t ad_proxy_sync_busy, ad_proxy_epoch, ad_proxy_disconnects;
static uint64_t ad_proxy_checked_ms;
static uint32_t ad_proxy_misses;

static uint32_t ad_rec_active;
static uint32_t ad_writer_busy;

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

static uint32_t ad_vdf_blank_active;
static uint32_t ad_vdf_sony_unmuted;
static uint32_t ad_vdf_blank_need_enter;
static uint32_t ad_vdf_blank_mr_done;
static uint32_t ad_vdf_blank_cp_done;
static uint32_t ad_vdf_blank_enter_seen;
static uint32_t ad_vdf_blank_menu_mode;
static uint32_t ad_vdf_blank_need_refresh;
static uint32_t ad_vdf_blank_settle_ticks;
static uint32_t ad_vdf_blank_timeout_ticks;
static uint32_t ad_post_unblank_lcd_refresh_ticks;

/* Independent carrier FPS + bitrate memory across shared Sony backing carriers:
 *   s4k[0]=Stock XAVC S 4K, [1]=4K OG, [2]=5.7K OG, [3]=3.5K HS OG, [4]=3.5K S OG, [5]=4K FF S4K
 *   shd[0]=Stock XAVC S HD, [1]=3.5K S HD, [2]=3.5K HS HD
 * Prevents bitrate (0x53a/0x53b/0x53c, 0x53e/0x53f/0x540) and FPS (0x530, 0x531) edits in one
 * custom or stock format from polluting any other format sharing the same carrier. */
static og_carrier_slots ad_carrier_slots;
static uint32_t ad_carrier_slots_loaded;
static uint32_t ad_carrier_slots_lock;

static uint32_t ad_mr_lock;
static uint32_t ad_mr_loaded;
static uint32_t ad_mr_loaded_once;
static uint32_t ad_mr_loading;
static uint32_t ad_mr_batch_retired;
static int32_t ad_cur_mr_slot;
static uint32_t ad_mr_recall_pending;
static uint32_t ad_deferred_ff_only;
static uint32_t ad_mr_desired_ff;
static uint32_t ad_mr_ff_kicked;
static uint32_t ad_mr_ff_wait_ticks;
static uint32_t ad_mismatch_ticks;
static uint32_t ad_cp_tx_seq;
static uint32_t ad_cp_tx_ok;
static uint32_t ad_last_cp_size;
static uint32_t ad_mr_pre_applied_valid;
static int32_t ad_mr_pre_applied_slot;
static uint32_t ad_mr_pre_applied_mode;
static og_mr_table ad_mr_table;
static og_mr_sq_table ad_sq_mr_table;
static uint32_t ad_legacy_slot0_ff_mode;
static uint32_t ad_proxy_og_caution_active; /* 0=none, 1=Proxy ON on OG, 2=NTSC on 5.8K, 3..6=CDNG option disabled reasons 1..4 */
static uint32_t ad_stale_fw_clear;
static uint32_t ad_cp_maybe_nonzero;
static uint32_t ad_sq_legacy_retire_ticks;
static uint32_t ad_last_ff_applied;
static const uint32_t og_opt_caution_strings[6][4] = {
    { OG_CAUTION_PROXY_ON_SID,         OG_CAUTION_EMPTY_SID, OG_CAUTION_EMPTY_SID, OG_CAUTION_EMPTY_SID }, /* 1: Proxy ON on OG 5641..5644 */
    { OG_CAUTION_58K_NTSC_SID,         OG_CAUTION_EMPTY_SID, OG_CAUTION_EMPTY_SID, OG_CAUTION_EMPTY_SID }, /* 2: NTSC on 5.8K 5650..5651 */
    { OG_CAUTION_CDNG_NEED_RDC6_SID,   OG_CAUTION_EMPTY_SID, OG_CAUTION_EMPTY_SID, OG_CAUTION_EMPTY_SID }, /* 3: CDNG reason 1 (RDC6 required) */
    { OG_CAUTION_CDNG_58K_PAL50_SID,   OG_CAUTION_EMPTY_SID, OG_CAUTION_EMPTY_SID, OG_CAUTION_EMPTY_SID }, /* 4: CDNG reason 2 (5.8K PAL 50p only) */
    { OG_CAUTION_CDNG_FPS_UNSUP_SID,   OG_CAUTION_EMPTY_SID, OG_CAUTION_EMPTY_SID, OG_CAUTION_EMPTY_SID }, /* 5: CDNG reason 3 (FPS unsupported for res) */
    { OG_CAUTION_CDNG_35K_DNG_60P_SID, OG_CAUTION_EMPTY_SID, OG_CAUTION_EMPTY_SID, OG_CAUTION_EMPTY_SID }, /* 6: CDNG reason 4 (3.5K OG DNG 60p unsupported) */
};

static int read_raw_observation(og_movie_observation *out, og_mode mode_hint);
static int carrier_ok_for(const og_movie_observation *obs, og_mode mode);
static og_mode ensure_saved_mode(void);
static void vdf_blank_arm(og_mode prev, og_mode desired_og, uint32_t desired_ff);
static void vdf_blank_arm_menu_switch(og_mode prev, og_mode target);
static void vdf_blank_unblank(void);
static void vdf_blank_tick(void);
int og_sq_mode_active(void);
int og_sq_mode_allowed(uint32_t mode);
int og_sq_ff_crop_override(uint32_t mode);
void og_sq_suspend_ff(void);
int og_movie_dial_active(void);
int og_live_movie_active(void);
int og_movie_or_still_menu_allowed(void);
uint32_t og_deferred_custom_raw(void);
int og_mr_transition_busy(void);
extern uint32_t sq_is_true_sq_stub(void);
extern uint32_t sq_mode_allowed_stub(uint32_t mode);
extern uint32_t sq_ff_crop_override_stub(uint32_t mode);
extern void sq_on_enter_policy_stub(uint32_t site, uint32_t pending_mode);
uint32_t og_current_s4k_legacy_quality(void);
static og_status adapter_save(void *unused, og_mode mode);
static void notify_file_format_ui(void);
static int is_ff_alias(uint32_t alias);
static int r358_ff_active(void);
static void maybe_trigger_lcd_refresh(void);

enum {
    OG_MASK_LEGACY     = (1u << OG_4K_32) | (1u << OG_57K_32),
    OG_MASK_OG32       = OG_MASK_LEGACY | (1u << OG_35K_HS_OG) | (1u << OG_35K_S_OG),
    OG_MASK_35K_HD     = (1u << OG_35K_S_HD) | (1u << OG_35K_HS_HD),
    OG_MASK_58K        = (1u << OG_58K_HS_4K) | (1u << OG_58K_SI_HD),
    OG_MASK_ALL_CUSTOM = OG_MASK_OG32 | OG_MASK_35K_HD | OG_MASK_58K
};

static int is_ntsc_system(void)
{
    const volatile uint32_t *ntsc_p = native_ntsc_get();
    return (!ntsc_p || *ntsc_p == 0u) ? 1 : 0;
}

static int mode_in_mask(og_mode m, uint32_t mask)
{
    return ((unsigned)m < OG_MODE_COUNT && ((mask >> (unsigned)m) & 1u) != 0u) ? 1 : 0;
}

static int any_active_mode_in_mask(uint32_t mask)
{
    if (mode_in_mask((og_mode)__atomic_load_n(&ad_applied_mode, __ATOMIC_ACQUIRE), mask))
        return 1;
    if (__atomic_load_n(&ad_phase, __ATOMIC_ACQUIRE) != AD_IDLE &&
        mode_in_mask(ad_target_cfg.mode, mask))
        return 1;
    if (__atomic_load_n(&ad_inited, __ATOMIC_ACQUIRE) &&
        mode_in_mask(adapter_engine.active.mode, mask))
        return 1;
    return 0;
}

static __attribute__((noinline)) void reset_engine_to_idle_sync(void)
{
    if (!__atomic_load_n(&ad_inited, __ATOMIC_ACQUIRE) ||
        adapter_engine.phase == OG_SWITCH_IDLE)
        return;
    adapter_engine.phase = OG_SWITCH_IDLE;
    adapter_engine.recovering = 0;
    adapter_engine.failure = OG_SWITCH_OK;
    adapter_engine.result = OG_SWITCH_OK;
    adapter_engine.context_id = ad_context_id;
    og_mode app = (og_mode)__atomic_load_n(&ad_applied_mode, __ATOMIC_ACQUIRE);
    og_movie_observation obs;
    if (read_raw_observation(&obs, app) == 0) {
        adapter_engine.active = obs.config;
        adapter_engine.context_id = obs.context_id;
    } else {
        adapter_engine.active.mode = app;
    }
}

static __attribute__((noinline)) int cdng_direct_rec_shadow_blocked(void)
{
    if (ap_cdng_menu_get_mode() == 0u)
        return 0;
    return (g_direct_rec == 0u || g_still_movie_switch == 0u) ? 1 : 0;
}

static void abort_active_phase(int bump_context)
{
    __atomic_store_n(&ad_preapply_lcd_refresh_stage, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&ad_preapply_lcd_refresh_ticks, 0u, __ATOMIC_RELEASE);
    ad_target_ff_parked = 0u;
    if (__atomic_load_n(&ad_phase, __ATOMIC_ACQUIRE) != AD_IDLE) {
        ad_direct_reconcile = 0u;
        __atomic_store_n(&ad_phase, AD_IDLE, __ATOMIC_RELEASE);
        if (bump_context)
            ad_context_id++;
    }
    reset_engine_to_idle_sync();
    if (__atomic_load_n(&ad_vdf_blank_active, __ATOMIC_ACQUIRE) &&
        __atomic_load_n(&ad_vdf_blank_menu_mode, __ATOMIC_ACQUIRE))
        vdf_blank_unblank();
}

static og_mode retire_applied_og_mode(int set_batch_retired, int set_cp_verify)
{
    __atomic_store_n(&ad_preapply_lcd_refresh_stage, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&ad_preapply_lcd_refresh_ticks, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&ad_sq_legacy_retire_ticks, 0u, __ATOMIC_RELEASE);
    og_mode prev = (og_mode)__atomic_load_n(&ad_applied_mode, __ATOMIC_ACQUIRE);
    if (prev != OG_OFF) {
        if (og_fw_apply(OG_OFF, prev, is_ntsc_system()) == OG_OK)
            __atomic_store_n(&ad_cp_maybe_nonzero, 0u, __ATOMIC_RELEASE);
        else
            __atomic_store_n(&ad_stale_fw_clear, 1u, __ATOMIC_RELEASE);
        __atomic_store_n(&ad_applied_mode, (uint32_t)OG_OFF, __ATOMIC_RELEASE);
        __atomic_store_n(&og_35k_size_advanced, 0u, __ATOMIC_RELEASE);
        if (set_batch_retired)
            __atomic_store_n(&ad_mr_batch_retired, 1u, __ATOMIC_RELEASE);
        if (set_cp_verify)
            __atomic_store_n(&ad_need_cp_verify, 1u, __ATOMIC_RELEASE);
        ad_context_id++;
    }
    return prev;
}

static void clear_stale_fw_if_needed(void)
{
    og_mode prev_off = (og_mode)__atomic_load_n(&ad_applied_mode, __ATOMIC_ACQUIRE);
    uint32_t stale_flag = __atomic_load_n(&ad_stale_fw_clear, __ATOMIC_ACQUIRE);
    uint32_t cp_dirty = __atomic_load_n(&ad_cp_maybe_nonzero, __ATOMIC_ACQUIRE);
    uint32_t mpr_cur = 0u;
    int mpr_nonzero = (og_fw_mpr_get_mode(&mpr_cur) == 0 && mpr_cur != (uint32_t)OG_OFF);
    if (stale_flag || prev_off != OG_OFF || mpr_nonzero || cp_dirty) {
        og_mode from_mode = (prev_off != OG_OFF) ? prev_off : (mpr_nonzero ? (og_mode)mpr_cur : OG_OFF);
        if (og_fw_apply(OG_OFF, from_mode, is_ntsc_system()) == OG_OK) {
            __atomic_store_n(&ad_cp_maybe_nonzero, 0u, __ATOMIC_RELEASE);
            __atomic_store_n(&ad_stale_fw_clear, 0u, __ATOMIC_RELEASE);
        }
        __atomic_store_n(&ad_applied_mode, (uint32_t)OG_OFF, __ATOMIC_RELEASE);
        __atomic_store_n(&og_35k_size_advanced, 0u, __ATOMIC_RELEASE);
        __atomic_store_n(&ad_sq_legacy_retire_ticks, 0u, __ATOMIC_RELEASE);
    }
    __atomic_store_n(&ad_need_cp_verify, 0u, __ATOMIC_RELEASE);
}

static void send_35k_ff_crop_pair(uint32_t req_id)
{
    const og_setting_req apsc = { req_id, 2u, 0u };
    const og_setting_req ff = { req_id, 0u, 0u };
    uint32_t r1 = 0u, r2 = 0u;
    stock_send_apsc(&apsc, &r1);
    native_size(&ff, &r2);
}

static void set_s4k_fps_and_quality(uint32_t fps, uint32_t quality, int ntsc)
{
    if (*native_frame_get() != fps)
        native_s4k_frame_set(fps);
    if (ntsc) {
        if (*native_quality_get() != quality)
            native_s4k24_quality_set(quality);
    } else {
        if (*native_s4k25_quality_get() != quality)
            native_s4k25_quality_set(quality);
    }
}

static uint32_t mode_to_carrier_alias(og_mode mode)
{
    if (mode == OG_58K_HS_4K) return ALIAS_XAVC_HS_4K;
    if (mode == OG_58K_SI_HD) return ALIAS_XAVC_S_I_HD;
    if (og_mode_is_35k_hd(mode)) return ALIAS_XAVC_S_HD;
    return ALIAS_XAVC_S_4K;
}

static uint32_t mode_to_carrier_raw(og_mode mode)
{
    if (mode == OG_58K_HS_4K) return RAW_XAVC_HS_4K;
    if (mode == OG_58K_SI_HD) return RAW_XAVC_S_I_HD;
    if (og_mode_is_35k_hd(mode)) return RAW_XAVC_S_HD;
    return RAW_XAVC_S_4K;
}

static int current_mr_slot_idx(void);
static uint32_t og_r359_ff_wanted(void);

static int s4k_carrier_slot_for(og_mode mode, uint32_t fmt, uint32_t alias)
{
    if (mode == OG_4K_32) return 1;
    if (mode == OG_57K_32) return 2;
    if (mode == OG_35K_HS_OG) return 3;
    if (mode == OG_35K_S_OG) return 4;
    if (mode == OG_OFF && (alias == ALIAS_FF_S4K || fmt == RAW_FF_S4K)) return 5;
    if (mode == OG_OFF && fmt == RAW_XAVC_S_4K && !is_ff_alias(alias)) return 0;
    return -1;
}

static int shd_carrier_slot_for(og_mode mode, uint32_t fmt)
{
    if (mode == OG_35K_S_HD) return 1;
    if (mode == OG_35K_HS_HD) return 2;
    if (mode == OG_OFF && fmt == RAW_XAVC_S_HD) return 0;
    return -1;
}

static uint32_t read_s4k_quality_for_fps(uint32_t fps)
{
    const volatile uint32_t *qp = (fps <= 1u) ? native_s4k60_quality_get()
                                : (fps <= 3u) ? native_s4k25_quality_get()
                                              : native_quality_get();
    return qp ? *qp : 0u;
}

static uint32_t read_shd_quality_for_fps(uint32_t fps)
{
    const volatile uint32_t *qp = (fps <= 1u) ? native_shd60_quality_get()
                                : (fps <= 3u) ? native_shd25_quality_get()
                                              : native_shd24_quality_get();
    return qp ? *qp : 0u;
}

static void apply_s4k_quality_for_fps(uint32_t fps, uint32_t q)
{
    if (q == 0u || q >= 30u)
        return;
    if (fps <= 1u) {
        const volatile uint32_t *qp = native_s4k60_quality_get();
        if (!qp || *qp != q)
            native_s4k60_quality_set(q);
    } else if (fps <= 3u) {
        const volatile uint32_t *qp = native_s4k25_quality_get();
        if (!qp || *qp != q)
            native_s4k25_quality_set(q);
    } else {
        const volatile uint32_t *qp = native_quality_get();
        if (!qp || *qp != q)
            native_s4k24_quality_set(q);
    }
}

static void apply_shd_quality_for_fps(uint32_t fps, uint32_t q)
{
    if (q == 0u || q >= 30u)
        return;
    if (fps <= 1u) {
        const volatile uint32_t *qp = native_shd60_quality_get();
        if (!qp || *qp != q)
            native_shd60_quality_set(q);
    } else if (fps <= 3u) {
        const volatile uint32_t *qp = native_shd25_quality_get();
        if (!qp || *qp != q)
            native_shd25_quality_set(q);
    } else {
        const volatile uint32_t *qp = native_shd24_quality_get();
        if (!qp || *qp != q)
            native_shd24_quality_set(q);
    }
}

static void seed_uninitialized_carrier_baselines(og_carrier_slots *s)
{
    const volatile uint32_t *s4k60_p = native_s4k60_quality_get();
    const volatile uint32_t *s4k25_p = native_s4k25_quality_get();
    const volatile uint32_t *s4k24_p = native_quality_get();
    uint32_t b60 = (s4k60_p && *s4k60_p > 0u && *s4k60_p < 30u) ? *s4k60_p : 8u;
    uint32_t b25 = (s4k25_p && *s4k25_p > 0u && *s4k25_p < 30u) ? *s4k25_p : og_a7m4_values.quality_25p_422_10_140m;
    uint32_t b24 = (s4k24_p && *s4k24_p > 0u && *s4k24_p < 30u) ? *s4k24_p : og_a7m4_values.quality_422_10_100m;
    for (unsigned i = 0u; i < OG_S4K_CARRIER_SLOTS; i++) {
        og_carrier_slot *c = &s->s4k[i];
        int is_leg = (i == 1u || i == 2u) ? 1 : 0;
        if (!(c->q_valid & 1u) && !is_leg) {
            c->q60 = (uint8_t)b60;
            c->q_valid |= 1u;
        }
        if (!(c->q_valid & 2u) && i != 5u) {
            uint32_t q = (is_leg && !og_valid_legacy_og_quality(b25, 0))
                             ? og_a7m4_values.quality_25p_422_10_140m : b25;
            c->q25 = (uint8_t)q;
            c->q_valid |= 2u;
        }
        if (!(c->q_valid & 4u) && i != 5u) {
            uint32_t q = (is_leg && !og_valid_legacy_og_quality(b24, 1))
                             ? og_a7m4_values.quality_422_10_100m : b24;
            c->q24 = (uint8_t)q;
            c->q_valid |= 4u;
        }
    }
    const volatile uint32_t *shd60_p = native_shd60_quality_get();
    const volatile uint32_t *shd25_p = native_shd25_quality_get();
    const volatile uint32_t *shd24_p = native_shd24_quality_get();
    uint32_t h60 = (shd60_p && *shd60_p > 0u && *shd60_p < 30u) ? *shd60_p : 23u;
    uint32_t h25 = (shd25_p && *shd25_p > 0u && *shd25_p < 30u) ? *shd25_p : 23u;
    uint32_t h24 = (shd24_p && *shd24_p > 0u && *shd24_p < 30u) ? *shd24_p : 23u;
    for (unsigned i = 0u; i < OG_SHD_CARRIER_SLOTS; i++) {
        og_carrier_slot *c = &s->shd[i];
        if (!(c->q_valid & 1u)) { c->q60 = (uint8_t)h60; c->q_valid |= 1u; }
        if (!(c->q_valid & 2u)) { c->q25 = (uint8_t)h25; c->q_valid |= 2u; }
        if (!(c->q_valid & 4u)) { c->q24 = (uint8_t)h24; c->q_valid |= 4u; }
    }
}

static void ensure_carrier_slots_loaded(void)
{
    if (__atomic_load_n(&ad_carrier_slots_loaded, __ATOMIC_ACQUIRE))
        return;
    og_carrier_slots tmp;
    (void)og_carrier_slots_load(&tmp);
    seed_uninitialized_carrier_baselines(&tmp);
    while (__atomic_exchange_n(&ad_carrier_slots_lock, 1u, __ATOMIC_ACQUIRE)) {}
    if (!__atomic_load_n(&ad_carrier_slots_loaded, __ATOMIC_ACQUIRE)) {
        ad_carrier_slots = tmp;
        __atomic_store_n(&ad_carrier_slots_loaded, 1u, __ATOMIC_RELEASE);
    }
    __atomic_store_n(&ad_carrier_slots_lock, 0u, __ATOMIC_RELEASE);
}

static void save_current_carrier_state_if_applicable(void)
{
    if (og_sq_mode_active())
        return;
    if (__atomic_load_n(&ad_phase, __ATOMIC_ACQUIRE) != AD_IDLE ||
        __atomic_load_n(&ad_mr_loading, __ATOMIC_ACQUIRE) != 0u ||
        __atomic_load_n(&ad_mr_recall_pending, __ATOMIC_ACQUIRE) != 0u)
        return;
    const volatile uint32_t *fmt_p = native_format_get();
    if (!fmt_p)
        return;
    uint32_t fmt = *fmt_p;
    if (fmt != RAW_XAVC_S_4K && fmt != RAW_XAVC_S_HD)
        return;

    ensure_carrier_slots_loaded();

    int live = og_live_movie_active();
    og_mode cur_mode = live ? (og_mode)__atomic_load_n(&ad_applied_mode, __ATOMIC_ACQUIRE)
                            : ensure_saved_mode();
    int ff_act = live ? r358_ff_active() : (r358_ff_active() || og_r359_ff_wanted());
    uint8_t ntsc_b = (uint8_t)is_ntsc_system();
    int changed = 0;
    og_carrier_slots snap;

    while (__atomic_exchange_n(&ad_carrier_slots_lock, 1u, __ATOMIC_ACQUIRE)) {}
    if (fmt == RAW_XAVC_S_4K) {
        const volatile uint32_t *fps_p = native_frame_get();
        int slot = ff_act ? 5 : s4k_carrier_slot_for(cur_mode, fmt, 0u);
        if (slot >= 0 && fps_p && *fps_p <= 4u) {
            uint32_t fps = *fps_p;
            og_carrier_slot *c = &ad_carrier_slots.s4k[slot];
            if (slot == 0 || slot == 3 || slot == 4) {
                if (!c->fps_valid || c->fps != (uint8_t)fps || c->fps_ntsc != ntsc_b) {
                    c->fps = (uint8_t)fps;
                    c->fps_ntsc = ntsc_b;
                    c->fps_valid = 1u;
                    changed = 1;
                }
            }
            uint32_t q = read_s4k_quality_for_fps(fps);
            if (q > 0u && q < 30u) {
                int is_leg = (slot == 1 || slot == 2) ? 1 : 0;
                if (fps <= 1u && !is_leg) {
                    if (!(c->q_valid & 1u) || c->q60 != (uint8_t)q) {
                        c->q60 = (uint8_t)q; c->q_valid |= 1u; changed = 1;
                    }
                } else if ((fps == 2u || fps == 3u) && slot != 5 &&
                           (!is_leg || og_valid_legacy_og_quality(q, 0))) {
                    if (!(c->q_valid & 2u) || c->q25 != (uint8_t)q) {
                        c->q25 = (uint8_t)q; c->q_valid |= 2u; changed = 1;
                    }
                } else if (fps == 4u && slot != 5 &&
                           (!is_leg || og_valid_legacy_og_quality(q, 1))) {
                    if (!(c->q_valid & 4u) || c->q24 != (uint8_t)q) {
                        c->q24 = (uint8_t)q; c->q_valid |= 4u; changed = 1;
                    }
                }
            }
        }
    } else if (fmt == RAW_XAVC_S_HD && !ff_act) {
        const volatile uint32_t *fps_p = native_shd_frame_get();
        int slot = shd_carrier_slot_for(cur_mode, fmt);
        if (slot >= 0 && fps_p && *fps_p <= 4u) {
            uint32_t fps = *fps_p;
            og_carrier_slot *c = &ad_carrier_slots.shd[slot];
            if (!c->fps_valid || c->fps != (uint8_t)fps || c->fps_ntsc != ntsc_b) {
                c->fps = (uint8_t)fps;
                c->fps_ntsc = ntsc_b;
                c->fps_valid = 1u;
                changed = 1;
            }
            uint32_t q = read_shd_quality_for_fps(fps);
            if (q > 0u && q < 30u) {
                if (fps <= 1u) {
                    if (!(c->q_valid & 1u) || c->q60 != (uint8_t)q) {
                        c->q60 = (uint8_t)q; c->q_valid |= 1u; changed = 1;
                    }
                } else if (fps <= 3u) {
                    if (!(c->q_valid & 2u) || c->q25 != (uint8_t)q) {
                        c->q25 = (uint8_t)q; c->q_valid |= 2u; changed = 1;
                    }
                } else {
                    if (!(c->q_valid & 4u) || c->q24 != (uint8_t)q) {
                        c->q24 = (uint8_t)q; c->q_valid |= 4u; changed = 1;
                    }
                }
            }
        }
    }
    if (changed)
        snap = ad_carrier_slots;
    __atomic_store_n(&ad_carrier_slots_lock, 0u, __ATOMIC_RELEASE);

    if (changed && current_mr_slot_idx() == 0)
        (void)og_carrier_slots_save(&snap);
}

static uint32_t restore_s4k_fps_for(og_mode mode, uint32_t fmt, uint32_t alias,
                                    int ntsc, uint32_t fallback_fps)
{
    int slot = s4k_carrier_slot_for(mode, fmt, alias);
    if (slot != 0 && slot != 3 && slot != 4)
        return fallback_fps;
    ensure_carrier_slots_loaded();
    og_carrier_slot c, c0;
    while (__atomic_exchange_n(&ad_carrier_slots_lock, 1u, __ATOMIC_ACQUIRE)) {}
    c = ad_carrier_slots.s4k[slot];
    c0 = ad_carrier_slots.s4k[0];
    __atomic_store_n(&ad_carrier_slots_lock, 0u, __ATOMIC_RELEASE);
    if (c.fps_valid && c.fps_ntsc == (uint8_t)ntsc)
        return (uint32_t)c.fps;
    /* First entry into 3.5K OG right after fixed-24/25p 4K/5.7K OG: prefer Stock S4K's saved FPS over forced 24/25p */
    og_mode applied = (og_mode)__atomic_load_n(&ad_applied_mode, __ATOMIC_ACQUIRE);
    if (slot > 0 && og_mode_is_legacy_og(applied) && c0.fps_valid && c0.fps_ntsc == (uint8_t)ntsc)
        return (uint32_t)c0.fps;
    return fallback_fps;
}

static uint32_t restore_s4k_quality_for(og_mode mode, uint32_t fmt, uint32_t alias,
                                        uint32_t fps, uint32_t fallback_q)
{
    int slot = s4k_carrier_slot_for(mode, fmt, alias);
    if (slot < 0)
        return fallback_q;
    ensure_carrier_slots_loaded();
    og_carrier_slot c;
    while (__atomic_exchange_n(&ad_carrier_slots_lock, 1u, __ATOMIC_ACQUIRE)) {}
    c = ad_carrier_slots.s4k[slot];
    __atomic_store_n(&ad_carrier_slots_lock, 0u, __ATOMIC_RELEASE);
    if (fps <= 1u && (c.q_valid & 1u) && c.q60 > 0u && c.q60 < 30u)
        return (uint32_t)c.q60;
    if ((fps == 2u || fps == 3u) && (c.q_valid & 2u) && c.q25 > 0u && c.q25 < 30u)
        return (uint32_t)c.q25;
    if (fps == 4u && (c.q_valid & 4u) && c.q24 > 0u && c.q24 < 30u)
        return (uint32_t)c.q24;
    return fallback_q;
}

static uint32_t restore_shd_fps_for(og_mode mode, uint32_t fmt, int ntsc, uint32_t fallback_fps)
{
    int slot = shd_carrier_slot_for(mode, fmt);
    if (slot < 0)
        return fallback_fps;
    ensure_carrier_slots_loaded();
    og_carrier_slot c;
    while (__atomic_exchange_n(&ad_carrier_slots_lock, 1u, __ATOMIC_ACQUIRE)) {}
    c = ad_carrier_slots.shd[slot];
    __atomic_store_n(&ad_carrier_slots_lock, 0u, __ATOMIC_RELEASE);
    if (c.fps_valid && c.fps_ntsc == (uint8_t)ntsc)
        return (uint32_t)c.fps;
    return fallback_fps;
}

static uint32_t restore_shd_quality_for(og_mode mode, uint32_t fmt, uint32_t fps, uint32_t fallback_q)
{
    int slot = shd_carrier_slot_for(mode, fmt);
    if (slot < 0)
        return fallback_q;
    ensure_carrier_slots_loaded();
    og_carrier_slot c;
    while (__atomic_exchange_n(&ad_carrier_slots_lock, 1u, __ATOMIC_ACQUIRE)) {}
    c = ad_carrier_slots.shd[slot];
    __atomic_store_n(&ad_carrier_slots_lock, 0u, __ATOMIC_RELEASE);
    if (fps <= 1u && (c.q_valid & 1u) && c.q60 > 0u && c.q60 < 30u)
        return (uint32_t)c.q60;
    if ((fps == 2u || fps == 3u) && (c.q_valid & 2u) && c.q25 > 0u && c.q25 < 30u)
        return (uint32_t)c.q25;
    if (fps == 4u && (c.q_valid & 4u) && c.q24 > 0u && c.q24 < 30u)
        return (uint32_t)c.q24;
    return fallback_q;
}

static void apply_target_carrier_params(const og_movie_config *cfg, int ntsc,
                                        int include_ordinary_non_hd, uint32_t alias,
                                        int restore_quality)
{
    if (og_sq_mode_active())
        return;
    if (og_mode_is_legacy_og(cfg->mode)) {
        uint32_t q = cfg->quality;
        if (restore_quality)
            q = restore_s4k_quality_for(cfg->mode, RAW_XAVC_S_4K, 0u, cfg->frame_rate, q);
        set_s4k_fps_and_quality(cfg->frame_rate, q, ntsc);
    } else if (og_mode_is_35k_og(cfg->mode)) {
        if (*native_frame_get() != cfg->frame_rate)
            native_s4k_frame_set(cfg->frame_rate);
        if (restore_quality) {
            uint32_t q = restore_s4k_quality_for(cfg->mode, RAW_XAVC_S_4K, 0u, cfg->frame_rate, 0u);
            apply_s4k_quality_for_fps(cfg->frame_rate, q);
        }
    } else if (og_mode_is_35k_hd(cfg->mode)) {
        const volatile uint32_t *shd_p = native_shd_frame_get();
        if (!shd_p || *shd_p != cfg->frame_rate)
            native_shd_frame_set(cfg->frame_rate);
        if (restore_quality) {
            uint32_t q = restore_shd_quality_for(cfg->mode, RAW_XAVC_S_HD, cfg->frame_rate, 0u);
            apply_shd_quality_for_fps(cfg->frame_rate, q);
        }
    } else if (cfg->mode == OG_58K_HS_4K) {
        const volatile uint32_t *hs_p = native_hs_frame_get();
        if (!hs_p || *hs_p != 1u)
            native_hs_frame_set(1u);
    } else if (cfg->mode == OG_58K_SI_HD) {
        const volatile uint32_t *sihd_p = native_sihd_frame_get();
        if (!sihd_p || *sihd_p != 1u)
            native_sihd_frame_set(1u);
    } else if (cfg->mode == OG_OFF && alias == ALIAS_FF_S4K) {
        if (restore_quality) {
            uint32_t ff_fps = ntsc ? 0u : 1u;
            uint32_t q = restore_s4k_quality_for(OG_OFF, RAW_FF_S4K, ALIAS_FF_S4K, ff_fps, 0u);
            apply_s4k_quality_for_fps(ff_fps, q);
        }
    } else if (include_ordinary_non_hd && cfg->mode == OG_OFF &&
               !is_ff_alias(alias) && cfg->format == RAW_XAVC_S_4K) {
        if (*native_frame_get() != cfg->frame_rate)
            native_s4k_frame_set(cfg->frame_rate);
        if (restore_quality) {
            uint32_t q = restore_s4k_quality_for(OG_OFF, RAW_XAVC_S_4K, alias, cfg->frame_rate, cfg->quality);
            apply_s4k_quality_for_fps(cfg->frame_rate, q);
        } else if ((ntsc && cfg->frame_rate == og_a7m4_values.frame_rate_24p) ||
                   (!ntsc && cfg->frame_rate == og_a7m4_values.frame_rate_25p)) {
            set_s4k_fps_and_quality(cfg->frame_rate, cfg->quality, ntsc);
        }
    } else if (include_ordinary_non_hd && cfg->mode == OG_OFF &&
               !is_ff_alias(alias) && cfg->format == RAW_XAVC_S_HD) {
        if (restore_quality) {
            const volatile uint32_t *shd_p = native_shd_frame_get();
            uint32_t cur_fps = shd_p ? *shd_p : (ntsc ? 0u : 1u);
            uint32_t want_fps = restore_shd_fps_for(OG_OFF, RAW_XAVC_S_HD, ntsc, cur_fps);
            if (!shd_p || *shd_p != want_fps)
                native_shd_frame_set(want_fps);
            if (want_fps <= 4u) {
                uint32_t q = restore_shd_quality_for(OG_OFF, RAW_XAVC_S_HD, want_fps, 0u);
                apply_shd_quality_for_fps(want_fps, q);
            }
        }
    } else if (include_ordinary_non_hd && cfg->mode == OG_OFF &&
               !is_ff_alias(alias) && cfg->format != RAW_XAVC_S_HD) {
        set_s4k_fps_and_quality(cfg->frame_rate, cfg->quality, ntsc);
    }
}

static void set_ff_carrier_fps(uint32_t alias, int ntsc, int restore_quality)
{
    if (og_sq_mode_active())
        return;
    uint32_t want_ff_fps = ntsc ? 0u : 1u;
    if (alias == ALIAS_FF_HS4K) {
        const volatile uint32_t *hs_p = native_hs_frame_get();
        if (!hs_p || *hs_p != want_ff_fps)
            native_hs_frame_set(want_ff_fps);
    } else {
        const volatile uint32_t *s4k_p = native_frame_get();
        if (!s4k_p || *s4k_p != want_ff_fps)
            native_s4k_frame_set(want_ff_fps);
        if (restore_quality) {
            uint32_t q = restore_s4k_quality_for(OG_OFF, RAW_FF_S4K, ALIAS_FF_S4K, want_ff_fps, 0u);
            apply_s4k_quality_for_fps(want_ff_fps, q);
        }
    }
}

static void mark_deferred_off_state(void)
{
    uint32_t prev_app = __atomic_exchange_n(&ad_applied_mode, (uint32_t)OG_OFF, __ATOMIC_ACQ_REL);
    if (prev_app != (uint32_t)OG_OFF)
        __atomic_store_n(&ad_stale_fw_clear, 1u, __ATOMIC_RELEASE);
    __atomic_store_n(&og_35k_size_advanced, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&ad_need_cp_verify, 1u, __ATOMIC_RELEASE);
    __atomic_store_n(&ad_mr_loaded_once, 1u, __ATOMIC_RELEASE);
    __atomic_store_n(&ad_mr_batch_retired, 0u, __ATOMIC_RELEASE);
}

void og_build_ordinary_hint(const og_native_values *native, og_mode mode,
                            const og_movie_observation *obs, og_movie_config *out)
{
    save_current_carrier_state_if_applicable();
    *out = obs->config;
    out->mode = OG_OFF;
    if (og_sq_mode_active() && og_mode_is_35k(mode)) {
        out->format = og_mode_is_35k_hd(mode) ? RAW_XAVC_S_HD : native->xavc_s_4k;
        out->frame_rate = obs->ntsc ? 0u : 1u;
        out->quality = 0u;
        return;
    }
    if (og_mode_is_legacy_og(mode)) {
        uint32_t fps = obs->ntsc ? native->frame_rate_24p : native->frame_rate_25p;
        out->format = native->xavc_s_4k;
        out->frame_rate = fps;
        out->quality = restore_s4k_quality_for(mode, native->xavc_s_4k, 0u, fps, og_current_s4k_legacy_quality());
    } else if (og_mode_is_35k_og(mode)) {
        const volatile uint32_t *fp = native_frame_get();
        uint32_t cur_fps = fp ? *fp : (obs->ntsc ? 0u : 1u);
        out->format = native->xavc_s_4k;
        out->frame_rate = restore_s4k_fps_for(mode, native->xavc_s_4k, 0u, obs->ntsc, cur_fps);
        out->quality = 0u;
    } else if (mode == OG_58K_HS_4K) {
        out->format = RAW_XAVC_HS_4K;
        out->frame_rate = 1u;
        out->quality = 0u;
    } else if (mode == OG_58K_SI_HD) {
        out->format = RAW_XAVC_S_I_HD;
        out->frame_rate = 1u;
        out->quality = 0u;
    } else {
        const volatile uint32_t *fp = native_shd_frame_get();
        uint32_t cur_fps = fp ? *fp : (obs->ntsc ? 0u : 1u);
        out->format = RAW_XAVC_S_HD;
        out->frame_rate = restore_shd_fps_for(mode, RAW_XAVC_S_HD, obs->ntsc, cur_fps);
        out->quality = 0u;
    }
}

static void mr_lock(void)
{
    while (__atomic_exchange_n(&ad_mr_lock, 1u, __ATOMIC_ACQUIRE)) {}
}

static void mr_unlock(void)
{
    __atomic_store_n(&ad_mr_lock, 0u, __ATOMIC_RELEASE);
}

static int mr_slot_to_idx(uint32_t mr, uint32_t sub)
{
    if (sub >= 5u && sub <= 8u) return (int)(sub - 1u);   /* Movie Card M1..M4 -> [4..7] */
    if (sub >= 9u && sub <= 12u) return (int)(sub + 2u);  /* S&Q Card M1..M4 -> [11..14] */
    if (sub != 0u) return -1;
    if (mr == 0u) return 0;
    if (mr >= 4u && mr <= 6u) return (int)(mr - 3u);      /* Movie Body 1..3 -> [1..3] */
    if (mr >= 7u && mr <= 9u) return (int)(mr + 1u);      /* S&Q Body 1..3 -> [8..10] */
    return -1;
}

static int current_mr_slot_idx(void)
{
    const volatile uint32_t *mr_p = native_mr_slot_get();
    const volatile uint32_t *sub_p = native_mr_sub_get();
    if (mr_p && sub_p)
        return mr_slot_to_idx(*mr_p, *sub_p);
    return (int)__atomic_load_n(&ad_cur_mr_slot, __ATOMIC_ACQUIRE);
}

static void ensure_mr_table_loaded(void)
{
    if (__atomic_load_n(&ad_mr_loaded, __ATOMIC_ACQUIRE))
        return;
    og_mr_table tmp;
    og_mr_sq_table sq_tmp;
    og_mr_table_load_all(&tmp, &sq_tmp);
    mr_lock();
    if (!__atomic_load_n(&ad_mr_loaded, __ATOMIC_ACQUIRE)) {
        ad_mr_table = tmp;
        ad_sq_mr_table = sq_tmp;
        __atomic_store_n(&ad_mr_loaded, 1u, __ATOMIC_RELEASE);
    }
    mr_unlock();
}

static og_mr_entry mr_table_get_entry(int slot_idx)
{
    og_mr_entry e = { (uint8_t)OG_OFF, OG_MR_FF_NONE, 0u, 0u };
    if (slot_idx < 0 || (uint32_t)slot_idx >= OG_MR_TOTAL_SLOTS)
        return e;
    ensure_mr_table_loaded();
    mr_lock();
    if ((uint32_t)slot_idx < OG_MR_SLOTS)
        e = ad_mr_table.slot[slot_idx];
    else
        e = ad_sq_mr_table.slot[(uint32_t)slot_idx - OG_MR_SLOTS];
    mr_unlock();
    return e;
}

static og_status mr_table_set_entry(int slot_idx, uint8_t og_mode, uint8_t ff_mode)
{
    if (slot_idx < 0 || (uint32_t)slot_idx >= OG_MR_TOTAL_SLOTS)
        return OG_OK;
    ensure_mr_table_loaded();
    og_mr_table snap;
    og_mr_sq_table sq_snap;
    mr_lock();
    og_mr_entry *dst = ((uint32_t)slot_idx < OG_MR_SLOTS)
                           ? &ad_mr_table.slot[slot_idx]
                           : &ad_sq_mr_table.slot[(uint32_t)slot_idx - OG_MR_SLOTS];
    dst->og_mode = og_mode;
    dst->ff_mode = ff_mode;
    dst->valid = 1u;
    dst->rsv = 0u;
    snap = ad_mr_table;
    sq_snap = ad_sq_mr_table;
    mr_unlock();
    if (slot_idx == 0)
        __atomic_store_n(&ad_legacy_slot0_ff_mode, OG_MR_FF_NONE, __ATOMIC_RELEASE);
    return og_mr_table_save_all(&snap, &sq_snap);
}

static uint32_t og_r359_ff_wanted(void)
{
    uint32_t loaded = __atomic_load_n(&r334_restore_state_sym[0], __ATOMIC_ACQUIRE);
    uint32_t wanted = __atomic_load_n(&r334_restore_state_sym[1], __ATOMIC_ACQUIRE);
    uint32_t pending = __atomic_load_n(&r334_restore_state_sym[2], __ATOMIC_ACQUIRE);
    uint32_t restoring = __atomic_load_n(&r334_restore_state_sym[3], __ATOMIC_ACQUIRE);
    return (loaded && (wanted || pending || restoring)) ? 1u : 0u;
}

static uint32_t og_mr_sync_ff(uint32_t want_ff, uint32_t persist_intent)
{
    /* Clear R334 restore flags before r359_prepare_og_exit() so it cleanly retires any active FF
     * attempt & R359 state.phase under R359's lock WITHOUT clobbering /setting/uc4k60.intent! */
    r359_switch_guard_disarm();
    __atomic_store_n(&r334_restore_state_sym[1], 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&r334_restore_state_sym[2], 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&r334_restore_state_sym[3], 0u, __ATOMIC_RELEASE);
    uint32_t rc = r359_prepare_og_exit();
    uint32_t w = want_ff ? 1u : 0u;
    __atomic_store_n(&r334_restore_state_sym[0], 1u, __ATOMIC_RELEASE);
    __atomic_store_n(&r334_restore_state_sym[1], w, __ATOMIC_RELEASE);
    __atomic_store_n(&r334_restore_state_sym[2], w, __ATOMIC_RELEASE);
    __atomic_store_n(&r334_restore_state_sym[3], 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&r334_restore_state_sym[10], 0u, __ATOMIC_RELEASE);
    if (persist_intent)
        native_r312_save_intent(w);
    return rc;
}

static void arm_deferred_ff_recall(uint32_t alias, uint32_t persist_slot0)
{
    (void)og_mr_sync_ff(1u, persist_slot0);
    uint8_t want_ff = (alias == ALIAS_FF_HS4K) ? OG_MR_FF_HS4K : OG_MR_FF_S4K;
    if (persist_slot0)
        (void)mr_table_set_entry(0, (uint8_t)OG_OFF, want_ff);
    __atomic_store_n(&ad_mr_desired_ff, want_ff, __ATOMIC_RELEASE);
    __atomic_store_n(&ad_mr_ff_kicked, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&ad_mr_ff_wait_ticks, AD_MR_FF_WAIT_TICKS, __ATOMIC_RELEASE);
    __atomic_store_n(&ad_deferred_ff_only, 1u, __ATOMIC_RELEASE);
    __atomic_store_n(&ad_mr_recall_pending, 1u, __ATOMIC_RELEASE);
    __atomic_store_n(&ad_idle_settle_ticks, AD_AUTO_SETTLE_TICKS, __ATOMIC_RELEASE);
}

/* v6.82 (#262 Fix): Suspend live 4KFF cleanly without erasing uc4k60.intent or og_mr_slots.dat[0],
 * preserving rs->{loaded=1, wanted=1, pending=1} and arming deferred tick fallback for Movie return. */
void og_sq_suspend_ff(void)
{
    if (!r358_ff_active())
        return;
    const volatile uint32_t *fmt_p = native_format_get();
    uint32_t alias = (fmt_p && *fmt_p == RAW_XAVC_HS_4K) ? ALIAS_FF_HS4K : ALIAS_FF_S4K;
    arm_deferred_ff_recall(alias, 0u);
}

int og_sq_mode_allowed(uint32_t mode)
{
    if (!og_sq_mode_active())
        return 1;
    uint32_t r = sq_mode_allowed_stub(mode);
    __asm__ volatile("" : "+r"(r));
    return (int)r;
}

int og_sq_ff_crop_override(uint32_t mode)
{
    uint32_t r = sq_ff_crop_override_stub(mode);
    __asm__ volatile("" : "+r"(r));
    return (int)r;
}

int og_sq_ff_parked(void)
{
    return (og_sq_mode_active() && !og_sq_ff_crop_override(0u)) ? 1 : 0;
}

static uint32_t sq_cap_fps_read(void)
{
    const volatile uint32_t *cf_p = native_sq_cap_fps_get();
    return cf_p ? *cf_p : 0u;
}

static int sq_cap_fps_val_ok(uint32_t cf, og_mode mode)
{
    if (og_mode_is_35k_og(mode))
        return (cf >= 4u && cf <= 7u) ? 1 : 0;
    if (mode == OG_35K_HS_HD)
        return (cf != 2u && cf != 3u) ? 1 : 0;
    return 1;
}

static int normal_movie_dial_active(void)
{
    return (!og_sq_mode_active() && og_movie_dial_active()) ? 1 : 0;
}

static void og_sq_enter_policy(uint32_t site, uint32_t pending_mode)
{
    sq_on_enter_policy_stub(site, pending_mode);
    __asm__ volatile("" ::: "memory");
}

static int r358_ff_active(void)
{
    uint32_t phase = __atomic_load_n(&r358_frontend_state[0], __ATOMIC_ACQUIRE);
    uint32_t applied = __atomic_load_n(&r358_frontend_state[1], __ATOMIC_ACQUIRE);
    return (phase != 0u || applied != 0u) ? 1 : 0;
}

int og_r358_ff_active(void)
{
    return r358_ff_active();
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
uint32_t og_rec_start_blocked_reason(void)
{
    uint32_t reason = 0u;
    if (__atomic_load_n(&ad_phase, __ATOMIC_ACQUIRE) != AD_IDLE) reason |= 1u;
    if (__atomic_load_n(&ad_inited, __ATOMIC_ACQUIRE) && adapter_engine.phase != OG_SWITCH_IDLE) reason |= 2u;
    if (__atomic_load_n(&r358_frontend_state[0], __ATOMIC_ACQUIRE) != 0u) reason |= 4u;
    if (r359_switch_guard_active() != 0u) reason |= 8u;
    if (__atomic_load_n(&ad_mr_loading, __ATOMIC_ACQUIRE) != 0u)
        reason |= 32u;
    else if (__atomic_load_n(&ad_mr_recall_pending, __ATOMIC_ACQUIRE) != 0u &&
             og_movie_dial_active() &&
             og_live_movie_active() &&
             (!__atomic_load_n(&ad_deferred_ff_only, __ATOMIC_ACQUIRE) ||
              __atomic_load_n(&ad_mpr_standby, __ATOMIC_ACQUIRE)) &&
             !(__atomic_load_n(&ad_mr_desired_ff, __ATOMIC_ACQUIRE) != OG_MR_FF_NONE &&
               og_sq_ff_parked()))
        reason |= 32u;
    og_mode applied = (og_mode)__atomic_load_n(&ad_applied_mode, __ATOMIC_ACQUIRE);
    if (applied != OG_OFF && !r358_ff_active()) {
        if (og_mode_is_og32(applied)) {
            /* PRM 0x5a7 (0x28f5218 -> 0x7fec8b0): 0 = PROXY_RECORDING_ON, 1 = OFF, 2 = INVALID. */
            const volatile uint32_t *pr = native_proxy_get();
            if (pr && *pr == 0u) reason |= 16u;
        }
        if (og_sq_mode_active() && !sq_cap_fps_val_ok(sq_cap_fps_read(), applied))
            reason |= 64u;
    }
    return reason;
}

static __attribute__((noinline)) void sync_mr_ff_with_legacy_slot0(int slot_idx,
                                                                   const og_mr_entry *entry,
                                                                   uint32_t desired_og,
                                                                   uint32_t *desired_ff_io)
{
    /* L3 fix: On fresh upgrade (og_mr_slots.dat slot[0].valid==0 & og_mode==OG_OFF), cache active
     * legacy uc4k60.intent 4KFF before leaving slot 0 (e.g. Still MR1..3) and restore it in RAM on
     * return to slot 0 so 4KFF is never dropped until reboot! */
    if (slot_idx != 0) {
        og_mr_entry e0 = mr_table_get_entry(0);
        if (!e0.valid && e0.og_mode == (uint8_t)OG_OFF &&
            (r358_ff_active() || og_r359_ff_wanted())) {
            const volatile uint32_t *fmt_p = native_format_get();
            uint32_t leg = (fmt_p && *fmt_p == RAW_XAVC_HS_4K) ? OG_MR_FF_HS4K : OG_MR_FF_S4K;
            __atomic_store_n(&ad_legacy_slot0_ff_mode, leg, __ATOMIC_RELEASE);
        }
        (void)og_mr_sync_ff((*desired_ff_io) ? 1u : 0u, 0u);
        return;
    }
    if (!entry->valid && desired_og == (uint32_t)OG_OFF) {
        uint32_t leg_ff = __atomic_load_n(&ad_legacy_slot0_ff_mode, __ATOMIC_ACQUIRE);
        if (leg_ff != OG_MR_FF_NONE) {
            *desired_ff_io = leg_ff;
            (void)og_mr_sync_ff(1u, 0u);
        } else if (__atomic_load_n(&ad_cur_mr_slot, __ATOMIC_ACQUIRE) != 0 &&
                   __atomic_load_n(&r334_restore_state_sym[0], __ATOMIC_ACQUIRE) != 0u &&
                   __atomic_load_n(&r334_restore_state_sym[1], __ATOMIC_ACQUIRE) == 0u &&
                   !r358_ff_active()) {
            /* Booted directly on Still/Movie MR1..3 before visiting slot 0: force R334 to reload
             * legacy /setting/uc4k60.intent from disk on return to uninitialized slot 0. */
            __atomic_store_n(&r334_restore_state_sym[0], 0u, __ATOMIC_RELEASE);
        }
        return;
    }
    (void)og_mr_sync_ff((*desired_ff_io) ? 1u : 0u, 1u);
}

int og_mr_transition_busy(void)
{
    return (__atomic_load_n(&ad_mr_loading, __ATOMIC_ACQUIRE) != 0u ||
            __atomic_load_n(&ad_mr_recall_pending, __ATOMIC_ACQUIRE) != 0u) ? 1 : 0;
}

/* Bidirectional Proxy <-> OpenGate mutual exclusion (Direction B: 3:2 OG active -> Proxy Recording disabled;
 * 0x5002 3.5K HD modes 5/6 allow Proxy Recording). Also enforces deferred 3:2 OG lock in Still Photo /
 * cold-boot Playback (v6.90 M7) so users cannot turn Proxy ON and corrupt /setting/open_gate.dat! */
int og_proxy_menu_forbidden(void)
{
    if (r358_ff_active())
        return 0;
    if (og_live_movie_active())
        return any_active_mode_in_mask(OG_MASK_OG32);
    if (og_sq_mode_active() || !og_movie_or_still_menu_allowed())
        return 0;
    uint32_t def = og_deferred_custom_raw();
    if (def >= OG_NATIVE_RAW_4K && def < OG_NATIVE_RAW_4K + (OG_MODE_COUNT - 1u)) {
        og_mode dm = (og_mode)(1u + (def - OG_NATIVE_RAW_4K));
        if (mode_in_mask(dm, OG_MASK_OG32))
            return 1;
    }
    return 0;
}

uint32_t og_movie_adapter_active_mode(void)
{
    if (r358_ff_active()) return (uint32_t)OG_OFF;
    uint32_t m = __atomic_load_n(&ad_applied_mode, __ATOMIC_ACQUIRE);
    return og_sq_mode_allowed(m) ? m : (uint32_t)OG_OFF;
}

/* Lock-free 0x5002 3.5K OG 60p/50p Full-Frame crop override (chained directly over R359's 4 crop hooks;
 * NEVER calls native_prop_pending() so it is 100% safe under mutex 0x89bcb10). */
static int og_35k_og_ff_crop_override_active(void)
{
    const volatile uint32_t *dial = native_mode();
    if (!dial || *dial != OG_DIAL_MOVIE || r358_ff_active()) return 0;
    og_mode applied = (og_mode)__atomic_load_n(&ad_applied_mode, __ATOMIC_ACQUIRE);
    if (!og_mode_is_35k_og(applied)) return 0;
    if (og_sq_mode_active())
        return og_sq_ff_crop_override((uint32_t)applied);
    const volatile uint32_t *fmt = native_format_get();
    const volatile uint32_t *fps = native_frame_get();
    if (!fmt || !fps) return 0;
    uint32_t phase = __atomic_load_n(&ad_phase, __ATOMIC_ACQUIRE);
    if (*fmt != RAW_XAVC_S_4K && phase != AD_WAIT_TARGET_SEQ) return 0;
    return (*fps <= 1u) ? 1 : 0;
}

void port_35k_send_size(const og_setting_req *in, uint32_t *out)
{
    if (in && in->second != 0u && og_35k_og_ff_crop_override_active()) {
        __atomic_store_n(&og_35k_size_advanced, 1u, __ATOMIC_RELEASE);
        const og_setting_req apsc = { in->id, 2u, 0u };
        uint32_t apsc_reply = 0u;
        stock_send_apsc(&apsc, &apsc_reply);
        const og_setting_req ff = { in->id, in->first, 0u };
        native_size(&ff, out);
        return;
    }
    previous_r354_send_size(in, out);
}

uint32_t port_35k_crop_send(const og_setting_req *in, uint32_t *out)
{
    if (in && og_35k_og_ff_crop_override_active()) {
        const og_setting_req full = { in->id, 2u, 0u };
        uint32_t rc = send_apsc(&full, out);
        if (out && *out == 0u && og_35k_og_ff_crop_override_active()) {
            __atomic_store_n(&og_35k_size_advanced, 1u, __ATOMIC_RELEASE);
            const og_setting_req ff = { in->id, 0u, 0u };
            uint32_t size_reply = 0u;
            native_size(&ff, &size_reply);
        }
        return rc;
    }
    if (in && __atomic_exchange_n(&og_35k_size_advanced, 0u, __ATOMIC_ACQ_REL)) {
        uint64_t guard[2] = { 0u, 0u };
        native_model_enter(guard);
        uint32_t sz = __atomic_load_n(&model_frame_size_sym, __ATOMIC_RELAXED);
        native_model_leave(guard);
        if (og_35k_og_ff_crop_override_active()) {
            __atomic_store_n(&og_35k_size_advanced, 1u, __ATOMIC_RELEASE);
        } else if (sz <= 1u && !r358_ff_active()) {
            const og_setting_req ord = { in->id, 0u, sz };
            uint32_t size_reply = 0u;
            native_size(&ord, &size_reply);
        }
    }
    return previous_r354_crop_send(in, out);
}

void port_35k_batch_apsc_encode(uint32_t first, uint32_t second, uint8_t *out)
{
    if (og_35k_og_ff_crop_override_active()) {
        native_apsc_encode(2u, 0u, out);
        return;
    }
    previous_r356_batch_apsc_encode(first, second, out);
}

static void snapshot_live_custom_format(uint8_t *out_og, uint8_t *out_ff)
{
    /* H4 fix: Never snapshot CinemaDNG RAW's hidden shadow carrier into og_mr_slots.dat! */
    if (ap_cdng_interlock_active()) {
        *out_og = (uint8_t)OG_OFF;
        *out_ff = OG_MR_FF_NONE;
        return;
    }
    uint8_t og = (uint8_t)OG_OFF;
    uint8_t ff = OG_MR_FF_NONE;
    const volatile uint32_t *fmt_p = native_format_get();
    if (r358_ff_active() ||
        (og_sq_ff_parked() && og_r359_ff_wanted() &&
         fmt_p && (*fmt_p == RAW_XAVC_HS_4K || *fmt_p == RAW_XAVC_S_4K))) {
        ff = (fmt_p && *fmt_p == RAW_XAVC_HS_4K) ? OG_MR_FF_HS4K : OG_MR_FF_S4K;
    } else {
        uint32_t app = __atomic_load_n(&ad_applied_mode, __ATOMIC_ACQUIRE);
        if (app < OG_MODE_COUNT)
            og = (uint8_t)app;
    }
    *out_og = og;
    *out_ff = ff;
}

/* Hook at 0x035a19b4 (bl 0x035f3ee4 set_setting_save, CMD 0x4058):
 * Snapshots the live custom video format (OG/3.5K/5.8K modes 1..8, S/HS 4K60 FF, or Stock) into
 * /setting/og_mr_slots.dat whenever Movie (mr_slot 4..6) or S&Q (mr_slot 7..9) Body MR1..3 is saved. */
void port_og_set_setting_save(const og_save_req *in, uint32_t *out)
{
    previous_set_setting_save(in, out);
    if (!in || !out || *out != 0u)
        return;
    int slot_idx = mr_slot_to_idx(in->mr_slot, 0u);
    if (slot_idx <= 0)
        return;

    uint8_t og, ff;
    snapshot_live_custom_format(&og, &ff);
    (void)mr_table_set_entry(slot_idx, og, ff);
}

/* Hook at 0x026ae568 (bl 0x026ae22c save_expand_mr_card):
 * Snapshots the live custom video format into /setting/og_mr_slots.dat whenever Movie (sub=5..8 -> [4..7])
 * or S&Q (sub=9..12 -> [11..14]) SD-Card Memory Recall slot M1..M4 is saved. */
uint32_t port_og_save_expand_mr(void *self, uint32_t mr_num)
{
    uint32_t rc = previous_save_expand_mr(self, mr_num);
    if (rc != 0u)
        return rc;
    const volatile uint32_t *sub_p = native_mr_save_sub_get();
    if (!sub_p)
        return rc;
    int slot_idx = mr_slot_to_idx(0u, *sub_p);
    if (slot_idx <= 0)
        return rc;
    uint8_t og, ff;
    snapshot_live_custom_format(&og, &ff);
    (void)mr_table_set_entry(slot_idx, og, ff);
    return rc;
}

/* Hook at 0x08fb0c00 (bl 0x08fb1ad8 reclaim_eligible inside csnd resource_tick_impl):
 * After STR sleep / CP reset, Sony's DMM may coincidentally reissue one of csnd's 6 old handle
 * numbers with the same 51200B size at a DIFFERENT physical address (verdict==0, phys!=old_phys).
 * Original reclaim_eligible rejected bind_diag[6]!=0 (verdict==0), permanently locking csnd in
 * R_HOLD (0x400) until reboot. Accept verdict==0 ONLY when CP owner is completely unbound AND
 * live physical address strictly differs from unit[i].physical (never releasing old handles). */
int port_csnd_reclaim_eligible(void)
{
    if (previous_csnd_reclaim_eligible())
        return 1;
    const uint8_t *base = csnd_resource_run_sym;
    if (*(const volatile uint32_t *)(base + 0x6e8u) != 0u || /* reclaim_attempt */
        *(const volatile uint32_t *)(base + 0x648u) != 0u)   /* bind_collect */
        return 0;
    const volatile uint32_t *bd = (const volatile uint32_t *)(base + 0x568u);
    if (__atomic_load_n(&bd[3], __ATOMIC_ACQUIRE) != 15u ||
        __atomic_load_n(&bd[5], __ATOMIC_ACQUIRE) != 63u ||
        __atomic_load_n(&bd[49], __ATOMIC_ACQUIRE) != 15u)
        return 0;
    if (*(const volatile uint32_t *)(base + 0x070u) != 1u || /* control.state == NT_READY */
        *(const volatile uint32_t *)(base + 0x000u) != 0u || /* allocation.state == NT_EMPTY */
        *(const volatile uint32_t *)(base + 0x304u) != 0u || /* stop_pending */
        *(const volatile uint32_t *)(base + 0x2f0u) != 0u || /* resume_state */
        *(const volatile uint64_t *)(base + 0x468u) != 0u || /* pcm */
        *(const volatile uint64_t *)(base + 0x470u) != 0u)   /* encoded */
        return 0;
    if (__atomic_load_n(&bd[0], __ATOMIC_ACQUIRE) != 0u ||
        __atomic_load_n(&bd[1], __ATOMIC_ACQUIRE) != 0u ||
        __atomic_load_n(&bd[2], __ATOMIC_ACQUIRE) != 1u ||
        __atomic_load_n(&bd[46], __ATOMIC_ACQUIRE) != 0u ||
        __atomic_load_n(&bd[47], __ATOMIC_ACQUIRE) != 0u ||
        __atomic_load_n(&bd[48], __ATOMIC_ACQUIRE) != 1u)
        return 0;
    for (unsigned i = 0u; i < 6u; i++) {
        uint64_t old_phys = *(const volatile uint64_t *)(base + 0x0e0u + i * 0x18u);
        uint32_t old_hdl  = *(const volatile uint32_t *)(base + 0x0e8u + i * 0x18u);
        unsigned at = 16u + 5u * i;
        if (__atomic_load_n(&bd[10u + i], __ATOMIC_ACQUIRE) != old_hdl ||
            __atomic_load_n(&bd[at], __ATOMIC_ACQUIRE) != old_hdl)
            return 0;
        uint32_t verdict = __atomic_load_n(&bd[at + 1u], __ATOMIC_ACQUIRE);
        uint32_t lo      = __atomic_load_n(&bd[at + 2u], __ATOMIC_ACQUIRE);
        uint32_t hi      = __atomic_load_n(&bd[at + 3u], __ATOMIC_ACQUIRE);
        uint32_t cap     = __atomic_load_n(&bd[at + 4u], __ATOMIC_ACQUIRE);
        if (verdict == 4u) {
            if (lo != 0u || hi != 0u || cap != 0u) return 0;
        } else if (verdict == 6u) {
            if (cap == 0u || cap == 51200u) return 0;
        } else if (verdict == 0u) {
            uint64_t live_phys = (uint64_t)lo | ((uint64_t)hi << 32);
            if (cap != 51200u || live_phys == 0u || live_phys == old_phys)
                return 0;
        } else {
            return 0;
        }
    }
    return 1;
}

/* Main 6.21: Eliminate ~5.7 s STR-wake & cold-boot custom shutter sound startup delay.
 * Live 6.20 RAM proved STR sleep can leave a pre-sleep CP_QUERY pending with a 2500-tick (~5.18 s)
 * deadline + 250-tick (~0.52 s) retire wait before CP reset is noticed (while actual recovery takes
 * ~0.1 s), and cold boot waits for an unrelated storage job before spawning CSNDSysnd. */
static uint32_t ad_csnd_wake_seq;
static uint32_t ad_csnd_wake_seen;
static uint32_t ad_csnd_need_cp_wake;
extern void ap_csnd_wake_worker(void);

int og_csnd_wake_pending(void)
{
    return (__atomic_load_n(&ad_csnd_wake_seq, __ATOMIC_ACQUIRE) != ad_csnd_wake_seen) ? 1 : 0;
}

static void csnd_try_eager_cold_boot_start(void)
{
    if (__atomic_load_n((const volatile uint32_t *)(csnd_event_run_sym + 4u), __ATOMIC_ACQUIRE) != 0u)
        return;
    void *h = 0;
    if (fsys_open_plt("/setting/csnd/settings.bin", &h, 1u) == 0 && h != 0) {
        (void)fsys_close_plt(h);
        csnd_event_startup_sym();
        return;
    }
    if (fsys_open_plt("/setting/csnd/settings.bak", &h, 1u) == 0 && h != 0) {
        (void)fsys_close_plt(h);
        csnd_event_startup_sym();
    }
}

/* v6.55 Cold-Boot-Safe CSND RC-1/RC-2 fix: Guarantee CSND_COLD_LOAD (6) & picker_ready=1
 * strictly AFTER EV CamReady (~9.5 s, via 50 Hz og_movie_adapter_tick countdown) AND only after
 * StorageSequenceManager::init (0x03241cfc) has populated all 43 worker threads ([mgr+0x1b40]..[mgr+0x1c90]).
 * Never called synchronously during sequence_boot::run / og_cp_power_ready (0..8.5 s cold boot)! */
static uint32_t ad_csnd_cold_init_ticks;
static uint32_t ad_csnd_cold_init_retries;

static int csnd_ensure_cold_init(void)
{
    if (__atomic_load_n((const volatile uint32_t *)(csnd_ap_state_sym + 0x1cu), __ATOMIC_ACQUIRE) != 0u)
        return 1; /* picker_ready already 1 */
    void *mgr = csnd_native_manager_get_sym();
    if (!mgr)
        return 0;
    const uint8_t *m = (const uint8_t *)mgr;
    if (*(const volatile uint64_t *)(m + 0x1b40u) == 0u ||
        *(const volatile uint64_t *)(m + 0x1c90u) == 0u)
        return 0; /* StorageSequenceManager::init (0x03241cfc) worker threads not ready yet */
    uintptr_t dummy_vt[3] = { 0u, 0u, 0u };
    uintptr_t *dummy_job = dummy_vt;
    csnd_maintenance_after_exec_sym(mgr, &dummy_job);
    return (__atomic_load_n((const volatile uint32_t *)(csnd_ap_state_sym + 0x1cu), __ATOMIC_ACQUIRE) != 0u) ? 1 : 0;
}

/* Hook at 0x08fb0710 (bl 0x08fb0aa0 csnd_resource_tick inside csnd_event_pump, single-threaded on
 * CSNDSysnd): on STR wake, clamp any pre-STR pending CP_QUERY deadline BEFORE fault_capture/shadow
 * and force an immediate R_IDLE -> R_QUERY probe instead of waiting up to 250 ticks (~520 ms). */
int port_csnd_resource_tick(uint64_t base, uint32_t revision)
{
    uint32_t seq = __atomic_load_n(&ad_csnd_wake_seq, __ATOMIC_ACQUIRE);
    if (seq != ad_csnd_wake_seen) {
        ad_csnd_wake_seen = seq;
        uint8_t *run = csnd_resource_run_sym;
        uint32_t state = *(volatile uint32_t *)(run + 0x2c0u); /* run.state */
        uint32_t tick  = *(volatile uint32_t *)(run + 0x2d0u); /* run.tick */
        uint32_t c_st  = *(volatile uint32_t *)(run + 0x070u); /* control.state */
        uint32_t c_op  = *(volatile uint32_t *)(run + 0x0acu); /* control.operation */
        if (state == 10u /* R_QUERY */ && c_st == 2u /* NT_PENDING */ && c_op == 5u /* CP_QUERY */) {
            uint32_t dl = *(volatile uint32_t *)(run + 0x084u);
            if ((int32_t)(dl - tick) > 15) {
                *(volatile uint32_t *)(run + 0x084u) = tick + 15u;
            }
        }
        if (state == 3u /* R_IDLE */ && c_st == 1u /* NT_READY */) {
            *(volatile uint32_t *)(run + 0x444u) = 0u;  /* run.driver_stage = 0 */
            *(volatile uint32_t *)(run + 0x2c0u) = 10u; /* run.state = R_QUERY */
            __atomic_store_n((volatile uint32_t *)(run + 0x224u), 10u, __ATOMIC_RELEASE);
        }
    }
    return previous_csnd_resource_tick(base, revision);
}

/* Hook at 0x08fb4e28 (bl 0x08fb5b74 csnd_private_start inside cp_start): cap read-only CP_QUERY
 * timeout from 2500 ticks (~5.18 s) to 75 ticks (~155 ms) BEFORE c->deadline / recovery_shadow /
 * fault_capture copy it (preserving full 2500-tick timeout for BIND/PREPARE/COMMIT/POLICY). */
uint32_t port_csnd_private_start(uint64_t base, void *c, uint32_t op, uint32_t slot,
                                 const uint32_t *a, uint32_t deadline)
{
    if (op == 5u /* CP_QUERY */) {
        uint32_t tick = *(const volatile uint32_t *)(csnd_resource_run_sym + 0x2d0u);
        if ((int32_t)(deadline - tick) > 75) {
            deadline = tick + 75u;
        }
    }
    return previous_csnd_private_start(base, c, op, slot, a, deadline);
}

static void maybe_cp_hd_park_for_legacy_mr(void)
{
    if (__atomic_load_n(&ad_last_cp_size, __ATOMIC_ACQUIRE) == CP_SIZE_HD)
        return;
    const volatile uint32_t *dial = native_mode();
    if (!dial || *dial != OG_DIAL_MOVIE ||
        __atomic_load_n(&ad_rec_active, __ATOMIC_ACQUIRE) ||
        __atomic_load_n(&ad_writer_busy, __ATOMIC_ACQUIRE))
        return;
    if (og_fw_cp_hd_park(is_ntsc_system()) == OG_OK)
        __atomic_store_n(&ad_last_cp_size, CP_SIZE_HD, __ATOMIC_RELEASE);
}

static void prepare_legacy_og_retire_hd_park(int mark_mr_done)
{
    uint32_t prev = ad_applied_mode;
    const volatile uint32_t *dial = native_mode();
    if ((prev - 1u) >= 2u || !dial || *dial != OG_DIAL_MOVIE)
        return;
    if (!ad_vdf_blank_active || ad_vdf_blank_mr_done) {
        vdf_blank_arm((og_mode)prev, OG_OFF, OG_MR_FF_NONE);
        if (mark_mr_done && ad_vdf_blank_active)
            ad_vdf_blank_mr_done = 1u;
    }
    maybe_cp_hd_park_for_legacy_mr();
}

void og_refresh_custcl_transition_hold(void)
{
    uint32_t busy = (ad_mr_loading | ad_sq_legacy_retire_ticks) != 0u;
    if (!busy) {
        if (((ad_applied_mode - 1u) < 2u && og_sq_mode_active()) ||
            (ad_mr_recall_pending && og_live_movie_active() &&
             !(ad_mr_desired_ff && og_sq_ff_parked())))
            busy = 1u;
        else if (((ad_phase | r358_frontend_state[0]) != 0u ||
                  ap_cdng_carrier_sync_pending() != 0) &&
                 (g_lut_isp_state[2] != 0u || ap_custcl_menu_disabled() != 0u))
            busy = 1u;
    }
    __atomic_store_n(&g_custcl_transition_hold, busy, __ATOMIC_RELEASE);
}

/* Hook at 0x035a1a74 (bl 0x035f3cac inside 0x035a1a4c, called EXCLUSIVELY by the 3 MR load
 * callers for Card M1-M4 CMD 0x40c8 right BEFORE set_setting_load CMD 0x4057):
 * - If port_og_mr_cp_pre (0x034818d4) already pre-applied the target Card M1-M4 custom mode,
 *   preserve it cleanly through CMD 0x40c8 so CMD 0x4057 completes with ZERO bounce!
 * - Otherwise retire any stale CP/MPR OG/3.5K state before Sony sends the card MR blob. */
uint64_t port_og_mr_batch_pre(const void *in, void *out)
{
    if (__atomic_load_n(&ad_mr_pre_applied_valid, __ATOMIC_ACQUIRE))
        return previous_mr_batch_send(in, out);
    __atomic_store_n(&ad_mr_loading, 1u, __ATOMIC_RELEASE);
    __atomic_store_n(&ad_mismatch_ticks, 0u, __ATOMIC_RELEASE);
    abort_active_phase(1);
    prepare_legacy_og_retire_hd_park(0);
    (void)retire_applied_og_mode(1, 0);
    __atomic_store_n(&ad_idle_settle_ticks, AD_AUTO_SETTLE_TICKS, __ATOMIC_RELEASE);
    uint64_t rc = previous_mr_batch_send(in, out);
    __atomic_store_n(&ad_mr_loading, 0u, __ATOMIC_RELEASE);
    return rc;
}

/* Hook at 0x034818d4 (bl 0x034689b8 inside the MR dial switch handler 0x0347f9a8, right BEFORE
 * Sony sends the incoming MR slot's CP_FMT_SEND and calls set_setting_load CMD 0x4057):
 * ctx+0xf77c=mode1 (incoming slot), +0xf780=mode2, +0xf788=sub1, +0xf78c=sub2, +0xfa64=movie_fmt.
 * Pre-applies the incoming slot's custom OG/3.5K mode (1..6, both S and HS) synchronously BEFORE
 * CP_FMT_SEND so CP, libmpr, HEVC 10-bit param rewrite, and 3.5K OG 60/50p FF crop override all
 * land on the VERY FIRST pass with ZERO second bounce! */
void port_og_mr_cp_pre(uint8_t *ctx)
{
    if (!ctx) {
        previous_mr_cp_format(ctx);
        return;
    }
    uint32_t mode1 = *(const uint32_t *)(ctx + 0xf77cu);
    uint32_t mode2 = *(const uint32_t *)(ctx + 0xf780u);
    uint32_t sub1 = *(const uint32_t *)(ctx + 0xf788u);
    uint32_t sub2 = *(const uint32_t *)(ctx + 0xf78cu);
    uint32_t in_fmt = *(const uint32_t *)(ctx + 0xfa64u);
    int is_noop = (mode1 == mode2 && sub1 == sub2) ? 1 : 0;
    if (is_noop) {
        previous_mr_cp_format(ctx);
        return;
    }

    __atomic_store_n(&ad_mr_loading, 1u, __ATOMIC_RELEASE);
    __atomic_store_n(&ad_mr_loaded_once, 1u, __ATOMIC_RELEASE);
    __atomic_store_n(&ad_mismatch_ticks, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&ad_sq_legacy_retire_ticks, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&ad_mr_pre_applied_valid, 0u, __ATOMIC_RELEASE);

    int slot_idx = mr_slot_to_idx(mode1, sub1);
    og_mr_entry entry = mr_table_get_entry(slot_idx);
    int in_sq = og_sq_mode_active();
    int in_timelapse = (in_sq && !og_movie_dial_active()) ? 1 : 0;
    og_mode saved_og = (og_mode)entry.og_mode;
    og_mode desired_og = og_sq_mode_allowed((uint32_t)saved_og) ? saved_og : OG_OFF;
    uint32_t desired_ff = in_timelapse ? OG_MR_FF_NONE : entry.ff_mode;
    og_mode prev = (og_mode)__atomic_load_n(&ad_applied_mode, __ATOMIC_ACQUIRE);

    /* v6.82 R3 C3 (#321 1B): Snapshot pre-clamp PRM 0x055c BEFORE og_sq_enter_policy(0u, desired_og)
     * because Sony already sent synchronous CMD 0x409d(stale crank) before port_og_mr_cp_pre,
     * while sq_stock_cap_fps_commit only enqueues async CMD 0x409d after overwriting AP RAM! */
    uint32_t cf_pre = in_sq ? sq_cap_fps_read() : 0u;
    int bad_sq = (in_sq && desired_og != OG_OFF && !sq_cap_fps_val_ok(cf_pre, desired_og)) ? 1 : 0;

    if (in_sq)
        og_sq_enter_policy(0u, (uint32_t)desired_og);

    /* Main 7.26 Layer 1: Synchronously mute live-view YUV (MSG_ID_INFRABB_VDF_INPUT_SET_YUV_MUTE,
     * cmd 0x014d via 0x35bfba8 -> pure hardware black Y=0/U=128/V=128 across LCD/EVF/HDMI) at t=0ms
     * BEFORE og_fw_apply & CMD 0x4000 when exiting Legacy 4K/5.7K OG, completely hiding the ~350ms
     * PP/LUT color transition flash until MR_LOAD + MPR 0x1030 + settle ticks finish. */
    vdf_blank_arm(prev, desired_og, desired_ff);

    abort_active_phase(1);

    if (!in_timelapse)
        sync_mr_ff_with_legacy_slot0(slot_idx, &entry, (uint32_t)desired_og, &desired_ff);

    int pre_applied = 0;
    int can_pre_apply = 0;
    og_movie_observation pre_obs;

    if (slot_idx >= 0 && desired_og != OG_OFF && desired_ff == OG_MR_FF_NONE && !bad_sq) {
        uint32_t exp_fmt = mode_to_carrier_raw(desired_og);
        if (in_fmt == exp_fmt && read_raw_observation(&pre_obs, desired_og) == 0 &&
            pre_obs.movie && !pre_obs.recording && !pre_obs.writer_busy &&
            carrier_ok_for(&pre_obs, desired_og))
            can_pre_apply = 1;
    }

    /* Main 6.18: Mirror menu switch's HD park (CMD 0x4000 size=5, sysfr=0/1) BEFORE og_fw_apply /
     * retire_applied_og_mode whenever a live Movie MR/dial switch crosses the Legacy 4K/5.7K OG
     * boundary onto a non-HD target while CP is not already in HD. Eliminates CP's 18-32 ms
     * same-format fast path (PAL MR3 4K OG 25p <-> AUTO XAVC S 4K 25p yellow-blue bug). */
    int in_fmt_is_hd = (in_fmt == RAW_XAVC_S_HD || in_fmt == RAW_XAVC_S_I_HD) ? 1 : 0;
    int exiting_legacy = (og_mode_is_legacy_og(prev) && desired_og != prev) ? 1 : 0;
    int entering_legacy = (can_pre_apply && og_mode_is_legacy_og(desired_og) && desired_og != prev) ? 1 : 0;
    if ((exiting_legacy || entering_legacy) && !in_fmt_is_hd)
        maybe_cp_hd_park_for_legacy_mr();

    /* Main 7.23: Restored 1-step zero-bounce MR pre-apply for ALL custom OG/3.5K pairs
     * (including Legacy 4K/5.7K OG -> 3.5K S/HS HD & 3.5K OG) now that CP Main 7.23
     * og_cp_clk_guard holds 4K High Clock (level 3) until 0x9ffcde commits the new sensor bank! */
    if (can_pre_apply) {
        if (og_fw_apply(desired_og, prev, pre_obs.ntsc) == OG_OK) {
            __atomic_store_n(&ad_cp_maybe_nonzero, og_mode_is_58k(desired_og) ? 0u : 1u, __ATOMIC_RELEASE);
            __atomic_store_n(&ad_applied_mode, (uint32_t)desired_og, __ATOMIC_RELEASE);
            if (!og_mode_is_35k_og(desired_og))
                __atomic_store_n(&og_35k_size_advanced, 0u, __ATOMIC_RELEASE);
            __atomic_store_n(&ad_need_cp_verify, 0u, __ATOMIC_RELEASE);
            __atomic_store_n(&ad_mr_pre_applied_slot, (int32_t)slot_idx, __ATOMIC_RELEASE);
            __atomic_store_n(&ad_mr_pre_applied_mode, (uint32_t)desired_og, __ATOMIC_RELEASE);
            __atomic_store_n(&ad_mr_pre_applied_valid, 1u, __ATOMIC_RELEASE);
            if (og_mode_is_og32(desired_og)) {
                __atomic_store_n(&ad_preapply_lcd_refresh_stage, 2u, __ATOMIC_RELEASE);
                __atomic_store_n(&ad_preapply_lcd_refresh_ticks, 0u, __ATOMIC_RELEASE);
            } else {
                __atomic_store_n(&ad_preapply_lcd_refresh_stage, 0u, __ATOMIC_RELEASE);
                __atomic_store_n(&ad_preapply_lcd_refresh_ticks, 0u, __ATOMIC_RELEASE);
            }
            ad_context_id++;
            pre_applied = 1;
        }
    }

    if (!pre_applied) {
        (void)retire_applied_og_mode(1, in_sq);
        if (bad_sq)
            __atomic_store_n(&ad_need_cp_verify, 1u, __ATOMIC_RELEASE);
    }

    if (!in_timelapse) {
        __atomic_store_n(&ad_cur_mr_slot, (int32_t)slot_idx, __ATOMIC_RELEASE);
        __atomic_store_n(&ad_saved_mode, (uint32_t)saved_og, __ATOMIC_RELEASE);
        __atomic_store_n(&ad_saved_loaded, 1u, __ATOMIC_RELEASE);
        __atomic_store_n(&ad_mr_desired_ff, desired_ff, __ATOMIC_RELEASE);
        __atomic_store_n(&ad_mr_ff_kicked, 0u, __ATOMIC_RELEASE);
        __atomic_store_n(&ad_mr_ff_wait_ticks, desired_ff ? AD_MR_FF_WAIT_TICKS : 0u, __ATOMIC_RELEASE);
        __atomic_store_n(&ad_deferred_ff_only, 0u, __ATOMIC_RELEASE);
        __atomic_store_n(&ad_mr_recall_pending,
                         (!pre_applied && slot_idx >= 0 && og_movie_dial_active() &&
                          (desired_og != OG_OFF ||
                           (desired_ff != OG_MR_FF_NONE && !og_sq_ff_parked()))) ? 1u : 0u,
                         __ATOMIC_RELEASE);
    } else {
        __atomic_store_n(&ad_need_cp_verify, 1u, __ATOMIC_RELEASE);
    }
    __atomic_store_n(&ad_auto_faulted, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&ad_idle_settle_ticks, AD_AUTO_SETTLE_TICKS, __ATOMIC_RELEASE);

    uint32_t cp_seq_before = __atomic_load_n(&ad_cp_tx_seq, __ATOMIC_ACQUIRE);
    previous_mr_cp_format(ctx);
    uint32_t cp_seq_after = __atomic_load_n(&ad_cp_tx_seq, __ATOMIC_ACQUIRE);
    uint32_t cp_ok = __atomic_load_n(&ad_cp_tx_ok, __ATOMIC_ACQUIRE);

    if (pre_applied && (cp_seq_after == cp_seq_before || !cp_ok)) {
        /* Fallback if Sony skipped CP_FMT_SEND or CP returned an error: let MR_LOAD/reconcile recover. */
        __atomic_store_n(&ad_mr_pre_applied_valid, 0u, __ATOMIC_RELEASE);
        __atomic_store_n(&ad_need_cp_verify, 1u, __ATOMIC_RELEASE);
        __atomic_store_n(&ad_mr_recall_pending, 1u, __ATOMIC_RELEASE);
    }
    __atomic_store_n(&ad_mr_loading, 0u, __ATOMIC_RELEASE);
}

/* Hook at 0x035a19f4 (bl r355_set_setting_load -> 0x035f3e14, CMD 0x4057):
 * - If port_og_mr_cp_pre already pre-applied the target custom OG/3.5K mode and CP_FMT_SEND succeeded,
 *   preserve the live mode across CMD 0x4057 (wrapping 3.5K OG 60/50p crop override) with ZERO bounce!
 * - Otherwise (fallback or Stock/FF target), retire stale CP/MPR OG state and arm recall cleanly. */
void port_35k_set_setting_load(const og_load_req *in, uint32_t *out)
{
    uint32_t pre_valid = __atomic_exchange_n(&ad_mr_pre_applied_valid, 0u, __ATOMIC_ACQ_REL);
    if (pre_valid && in) {
        int slot_idx = mr_slot_to_idx(in->mode1, in->sub1);
        uint32_t applied = __atomic_load_n(&ad_applied_mode, __ATOMIC_ACQUIRE);
        if (slot_idx == (int)__atomic_load_n(&ad_mr_pre_applied_slot, __ATOMIC_ACQUIRE) &&
            applied != (uint32_t)OG_OFF &&
            applied == __atomic_load_n(&ad_mr_pre_applied_mode, __ATOMIC_ACQUIRE)) {
            __atomic_store_n(&ad_mr_batch_retired, 0u, __ATOMIC_RELEASE);
            __atomic_store_n(&ad_mr_loading, 1u, __ATOMIC_RELEASE);
            int hit = og_35k_og_ff_crop_override_active() ? 1 : 0;
            if (hit) {
                __atomic_store_n(&og_35k_size_advanced, 1u, __ATOMIC_RELEASE);
                send_35k_ff_crop_pair(in->id);
            }
            previous_r355_set_setting_load(in, out);
            if (hit)
                send_35k_ff_crop_pair(in->id);
            __atomic_store_n(&ad_mr_loading, 0u, __ATOMIC_RELEASE);
            goto sync_lut_exit;
        }
    }

    uint32_t batch_retired = __atomic_exchange_n(&ad_mr_batch_retired, 0u, __ATOMIC_ACQ_REL);
    int is_noop = (!in || (in->mode1 == in->mode2 && in->sub1 == in->sub2)) ? 1 : 0;
    int first_idle_sync = (in && is_noop && !__atomic_load_n(&ad_mr_loaded_once, __ATOMIC_ACQUIRE) &&
                           __atomic_load_n(&ad_applied_mode, __ATOMIC_ACQUIRE) == (uint32_t)OG_OFF &&
                           !r358_ff_active()) ? 1 : 0;
    int do_slot_sync = (in && (!is_noop || first_idle_sync || batch_retired)) ? 1 : 0;

    if (do_slot_sync) {
        __atomic_store_n(&ad_mr_loading, 1u, __ATOMIC_RELEASE);
        __atomic_store_n(&ad_mr_loaded_once, 1u, __ATOMIC_RELEASE);
        __atomic_store_n(&ad_mismatch_ticks, 0u, __ATOMIC_RELEASE);

        int slot_idx = mr_slot_to_idx(in->mode1, in->sub1);
        og_mr_entry entry = mr_table_get_entry(slot_idx);
        uint32_t desired_og = entry.og_mode;
        uint32_t desired_ff = entry.ff_mode;

        /* Abort any in-flight OG switch cleanly before CP executes CMD 0x4057. */
        abort_active_phase(1);

        /* v6.15 (#1148/#1150): Ensure Legacy 4K/5.7K OG ALWAYS HD-parks before retiring on
         * sequence_restart_ee (CMD 0x4057-only recall where port_og_mr_cp_pre does not run). */
        prepare_legacy_og_retire_hd_park(0);

        /* Retire any active CP/MPR OG/3.5K state synchronously BEFORE CMD 0x4057 if not already done by batch pre-hook. */
        (void)retire_applied_og_mode(0, 0);

        /* v6.16 (#1187): Early-blank S&Q 4K FF -> Movie Legacy OG / RAW BEFORE 0x5002 -> 0x0b20 retirement. */
        if (og_live_movie_active() && !__atomic_load_n(&ad_vdf_blank_active, __ATOMIC_ACQUIRE))
            vdf_blank_arm(OG_OFF, (og_mode)desired_og, desired_ff);

        /* Sync R359/R334 FF restore state to the target slot. On first-boot upgrade (slot 0 with
         * valid==0 and og==OFF), preserve legacy /setting/uc4k60.intent across MR visits (L3 fix). */
        sync_mr_ff_with_legacy_slot0(slot_idx, &entry, desired_og, &desired_ff);

        __atomic_store_n(&ad_cur_mr_slot, (int32_t)slot_idx, __ATOMIC_RELEASE);
        __atomic_store_n(&ad_saved_mode, desired_og, __ATOMIC_RELEASE);
        __atomic_store_n(&ad_saved_loaded, 1u, __ATOMIC_RELEASE);
        __atomic_store_n(&ad_mr_desired_ff, desired_ff, __ATOMIC_RELEASE);
        __atomic_store_n(&ad_mr_ff_kicked, 0u, __ATOMIC_RELEASE);
        __atomic_store_n(&ad_mr_ff_wait_ticks, desired_ff ? AD_MR_FF_WAIT_TICKS : 0u, __ATOMIC_RELEASE);
        uint32_t need_recall = 0u;
        if (slot_idx >= 0 && og_movie_dial_active()) {
            if ((desired_og != (uint32_t)OG_OFF && og_sq_mode_allowed(desired_og)) ||
                (desired_ff != OG_MR_FF_NONE && !og_sq_ff_parked()))
                need_recall = 1u;
        }
        __atomic_store_n(&ad_mr_recall_pending, need_recall, __ATOMIC_RELEASE);
        __atomic_store_n(&ad_auto_faulted, 0u, __ATOMIC_RELEASE);
        __atomic_store_n(&ad_need_cp_verify, 1u, __ATOMIC_RELEASE);
        __atomic_store_n(&ad_idle_settle_ticks, AD_AUTO_SETTLE_TICKS, __ATOMIC_RELEASE);

        previous_r355_set_setting_load(in, out);
        __atomic_store_n(&ad_mr_loading, 0u, __ATOMIC_RELEASE);
        goto sync_lut_exit;
    }

    og_mode cur_app = (og_mode)__atomic_load_n(&ad_applied_mode, __ATOMIC_ACQUIRE);
    if (og_sq_mode_active() && cur_app != OG_OFF && !og_sq_mode_allowed((uint32_t)cur_app)) {
        prepare_legacy_og_retire_hd_park(0);
        (void)retire_applied_og_mode(0, 1);
    }
    int hit = (in && og_35k_og_ff_crop_override_active()) ? 1 : 0;
    if (hit) {
        __atomic_store_n(&og_35k_size_advanced, 1u, __ATOMIC_RELEASE);
        send_35k_ff_crop_pair(in->id);
    }
    previous_r355_set_setting_load(in, out);
    if (hit)
        send_35k_ff_crop_pair(in->id);
sync_lut_exit:
    if (__atomic_load_n(&ad_vdf_blank_active, __ATOMIC_ACQUIRE))
        __atomic_store_n(&ad_vdf_blank_mr_done, 1u, __ATOMIC_RELEASE);
    og_refresh_custcl_transition_hold();
    ap_lut_sync_after_mr_load();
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

/* Main 6.17 Feature #1 (R2 fix): Dedicated inhibit-caution popup when clicking any of the 4 disabled
 * OpenGate formats (5641..5644) while Proxy Recording (PRM 0x5a7 == 0) is ON.
 * Disabled menu options use Sony's InhibitCautionMgr (*(void**)0x75aabb8, vtable 0x5886640), NOT the
 * general caution table 0x2412ec4:
 * - port_option_disabled_caution (0x1c14f50 + vtable slots 0x58f7cd0/0x58f8880): sets
 *   ad_proxy_og_caution_active=1 and calls native_inhibit_caution_set(mgr, &0x395) (0x019225e4).
 * - port_inhibit_caution_get_data (vt[10] 0x5886690 + vt[16] thunk 0x01922420 -> 0x019222d0):
 *   runs stock 0x019222d0 to populate the 0x70-byte descriptor for 0x395, then swaps ONLY out[+0x00]
 *   to { 0x0204e89bu ("代理录制开启后无法使用片门全开功能"), 0x0200a003u, 0x0200a003u, 0x0200a003u }.
 * - port_inhibit_caution_clear (vt[5] 0x5886668 -> 0x01922274): clears ad_proxy_og_caution_active=0
 *   on popup dismissal so subsequent regular disabled-menu cautions stay 100% stock. */
void port_option_disabled_caution(void *ctx, uint32_t alias)
{
    uint32_t custom_kind = 0u;
    if (alias >= OG_NATIVE_ALIAS_4K && alias <= OG_NATIVE_ALIAS_35K_S_OG) {
        if (og_sq_mode_allowed((uint32_t)og_alias_to_mode(alias))) {
            const volatile uint32_t *pr = native_proxy_get();
            if (pr && *pr == 0u)
                custom_kind = 1u;
        }
    } else if (!og_sq_mode_active()) {
        if (alias == OG_NATIVE_ALIAS_58K_4K || alias == OG_NATIVE_ALIAS_58K_HD) {
            if (is_ntsc_system())
                custom_kind = 2u;
        } else if ((alias >= 0x0071u && alias <= 0x0075u) ||
                   (alias >= 0x007au && alias <= 0x007du) ||
                   alias == OG_NATIVE_ALIAS_CDNG_7K_FF ||
                   alias == OG_NATIVE_ALIAS_CDNG_7K_OG) {
            uint32_t r = ap_cdng_option_disabled_reason(alias);
            if (r >= 1u && r <= 4u)
                custom_kind = 2u + r;
        }
    }
    if (custom_kind) {
        void *mgr = native_caution_mgr_ptr;
        if (mgr) {
            uint16_t cid = (uint16_t)OG_INHIBIT_CAUTION_FALLBACK;
            if (*(const uint16_t *)((const uint8_t *)mgr + 0x18u) == cid)
                stock_inhibit_caution_clear(mgr, (uint32_t)cid);
            __atomic_store_n(&ad_proxy_og_caution_active, custom_kind, __ATOMIC_RELEASE);
            native_inhibit_caution_set(mgr, &cid);
            return;
        }
    }
    __atomic_store_n(&ad_proxy_og_caution_active, 0u, __ATOMIC_RELEASE);
    previous_option_disabled_caution(ctx, alias);
}

void port_inhibit_caution_get_data(void *mgr, void *arg1, void *out_buf)
{
    stock_inhibit_caution_get_data(mgr, arg1, out_buf);
    uint32_t kind = __atomic_load_n(&ad_proxy_og_caution_active, __ATOMIC_ACQUIRE);
    if (!kind || !mgr || !out_buf)
        return;
    uint16_t cur = *(const uint16_t *)((const uint8_t *)mgr + 0x18u);
    if (cur == (uint16_t)OG_INHIBIT_CAUTION_FALLBACK && kind <= 6u) {
        *(const uint32_t **)out_buf = og_opt_caution_strings[kind - 1u];
    } else {
        __atomic_store_n(&ad_proxy_og_caution_active, 0u, __ATOMIC_RELEASE);
    }
}

void port_inhibit_caution_clear(void *mgr, uint32_t id)
{
    /* Main 6.10: Only clear ad_proxy_og_caution_active when clearing fallback caution 0x0395,
     * preventing unrelated caution clears from wiping an active Proxy/5.8K message early. */
    if ((uint16_t)id == (uint16_t)OG_INHIBIT_CAUTION_FALLBACK)
        __atomic_store_n(&ad_proxy_og_caution_active, 0u, __ATOMIC_RELEASE);
    stock_inhibit_caution_clear(mgr, id);
}

/* Main 6.01 (2026-12-09): Disable APS-C / Super 35mm Shooting (PRM 0x5aa) across ALL 8 custom-added
 * video formats (5638/5639 R358 FF + 5641..5646 OG/3.5K) in Normal Movie mode while keeping ALL
 * stock movie formats, Still/Photo mode, and S&Q/Timelapse 100% unrestricted! */
int og_apsc_forbidden(void)
{
    if (!og_movie_dial_active())
        return 0;
    if (r358_ff_active() || (og_sq_ff_parked() && og_r359_ff_wanted()))
        return 1;
    return any_active_mode_in_mask(OG_MASK_ALL_CUSTOM);
}

/* Returns 1 when user manually enabled APS-C S35=On (not forced 4K 60/50p crop) outside R358 FF,
 * keeping bidirectional mutual exclusion consistent across FF 4K (5638/5639) and OG/3.5K (5641..5646). */
int og_manual_apsc_crop_active(void)
{
    if (r358_ff_active())
        return 0;
    og_movie_observation obs;
    if (read_raw_observation(&obs, OG_OFF) != 0)
        return 0;
    return (obs.readout == OG_READOUT_CROP) ? 1 : 0;
}

int port_apsc_leaf_disabled(void)
{
    if (og_apsc_forbidden())
        return 1;
    return previous_apsc_leaf_disabled();
}

int port_apsc_opt_on_disabled(void)
{
    if (og_apsc_forbidden())
        return 1;
    return previous_apsc_opt_on_disabled();
}

int port_apsc_opt_auto_disabled(void)
{
    if (og_apsc_forbidden())
        return 1;
    return previous_apsc_opt_auto_disabled();
}

int port_apsc_opt_off_disabled(void)
{
    if (og_apsc_forbidden())
        return 1;
    return previous_apsc_opt_off_disabled();
}

void port_toggle_super_35mm(void *ctx)
{
    if (og_apsc_forbidden())
        return;
    previous_toggle_super_35mm(ctx);
}

void port_set_super_35mm(void *ctx, uint32_t val)
{
    if (og_apsc_forbidden())
        return;
    previous_set_super_35mm(ctx, val);
}

/* Main 7.08 Items #3 & #4: Lock-free Rec Frame Rate policy queries & leaf-level menu locks.
 * - og_35k_hd_active(): 1 in Movie mode when 3.5K S HD (mode 5) or 3.5K HS HD (mode 6) is active.
 * - og_fps_lock_hs4k_active(): 1 in Movie mode when XAVC HS 4K 60/50P FF (H.265 FF) is active.
 * - og_fps_lock_s4k_kind(): 1 for XAVC S 4K 60/50P FF (H.264 FF), 2 for 4K/5.7K OG (modes 1/2), 0 otherwise.
 * Stock modes, Photo mode, and 3.5K S/HS OG (modes 3 & 4) stay 100% unlocked! */
static __attribute__((noinline)) int og_deferred_35k_hd_active(void)
{
    if (og_sq_mode_active() || !og_movie_or_still_menu_allowed() || og_live_movie_active())
        return 0;
    uint32_t def = og_deferred_custom_raw();
    return (def == (OG_NATIVE_RAW_4K + ((uint32_t)OG_35K_S_HD - 1u)) ||
            def == (OG_NATIVE_RAW_4K + ((uint32_t)OG_35K_HS_HD - 1u))) ? 1 : 0;
}

int og_35k_hd_active(void)
{
    if (r358_ff_active() || og_sq_mode_active())
        return 0;
    if (!og_live_movie_active())
        return og_deferred_35k_hd_active();
    return any_active_mode_in_mask(OG_MASK_35K_HD);
}

int og_fps_lock_hs4k_active(void)
{
    if (og_sq_mode_active())
        return 0;
    if (og_live_movie_active()) {
        if (r358_ff_active()) {
            const volatile uint32_t *fmt = native_format_get();
            return (fmt && *fmt == RAW_XAVC_HS_4K) ? 1 : 0;
        }
        return any_active_mode_in_mask(1u << OG_58K_HS_4K);
    }
    if (!og_movie_or_still_menu_allowed())
        return 0;
    uint32_t def = og_deferred_custom_raw();
    return (def == RAW_FF_HS4K || def == (OG_NATIVE_RAW_4K + ((uint32_t)OG_58K_HS_4K - 1u))) ? 1 : 0;
}

int og_fps_lock_sihd_active(void)
{
    if (og_sq_mode_active())
        return 0;
    if (og_live_movie_active()) {
        if (r358_ff_active())
            return 0;
        return any_active_mode_in_mask(1u << OG_58K_SI_HD);
    }
    if (!og_movie_or_still_menu_allowed())
        return 0;
    return (og_deferred_custom_raw() == (OG_NATIVE_RAW_4K + ((uint32_t)OG_58K_SI_HD - 1u))) ? 1 : 0;
}

int og_fps_lock_s4k_kind(void)
{
    if (og_sq_mode_active())
        return 0;
    if (og_live_movie_active()) {
        if (r358_ff_active()) {
            const volatile uint32_t *fmt = native_format_get();
            return (fmt && *fmt == RAW_XAVC_S_4K) ? 1 : 0;
        }
        return any_active_mode_in_mask(OG_MASK_LEGACY) ? 2 : 0;
    }
    if (!og_movie_or_still_menu_allowed())
        return 0;
    uint32_t def = og_deferred_custom_raw();
    if (def == RAW_FF_S4K)
        return 1;
    if (def == OG_NATIVE_RAW_4K || def == (OG_NATIVE_RAW_4K + 1u))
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

int port_sihd_fps_leaf_disabled(void)
{
    if (og_fps_lock_sihd_active())
        return 1;
    return previous_sihd_fps_leaf_disabled();
}

/* Main 6.21: Lock-free 0x0882 5.8K PAL 50p wire query (returns 7=0xA9, 8=0xAA, or 0).
 * Safe to invoke from 0x359F2CC, 0x35F8DF8, 0x35E5474, and 0x35F2DE0 in any thread/lock context. */
uint32_t og_58k_wire_active(void)
{
    const volatile uint32_t *dial = native_mode();
    /* Main 6.10 + v6.90 H9: Require live Movie dial and block RAW shadow carrier during Photo Direct REC! */
    if (!dial || *dial != OG_DIAL_MOVIE || !normal_movie_dial_active() ||
        r358_ff_active() || is_ntsc_system() || cdng_direct_rec_shadow_blocked())
        return 0u;
    uint32_t phase = __atomic_load_n(&ad_phase, __ATOMIC_ACQUIRE);
    if (phase == AD_WAIT_HD_SEQ || phase == AD_WAIT_HD_SETTLE)
        return 0u;
    og_mode mode = (og_mode)__atomic_load_n(&ad_applied_mode, __ATOMIC_ACQUIRE);
    if (!og_mode_is_58k(mode)) {
        /* Lock-free in-memory hint for 0x40A2/0x40A3 arriving on boot/resume right before 0x359F2CC. */
        if (phase == AD_IDLE && !__atomic_load_n(&ad_mr_loading, __ATOMIC_ACQUIRE) &&
            __atomic_load_n(&ad_need_cp_verify, __ATOMIC_ACQUIRE) &&
            __atomic_load_n(&ad_saved_loaded, __ATOMIC_ACQUIRE)) {
            og_mode saved = (og_mode)__atomic_load_n(&ad_saved_mode, __ATOMIC_ACQUIRE);
            if (og_mode_is_58k(saved))
                mode = saved;
            else
                return 0u;
        } else {
            return 0u;
        }
    }
    const volatile uint32_t *fmt = native_format_get();
    if (!fmt)
        return 0u;
    if (mode == OG_58K_HS_4K) {
        const volatile uint32_t *fp = native_hs_frame_get();
        if ((*fmt != RAW_XAVC_HS_4K && phase != AD_WAIT_TARGET_SEQ) || (fp && *fp != 1u))
            return 0u;
        return (uint32_t)OG_58K_HS_4K;
    }
    const volatile uint32_t *fp = native_sihd_frame_get();
    if ((*fmt != RAW_XAVC_S_I_HD && phase != AD_WAIT_TARGET_SEQ) || (fp && *fp != 1u))
        return 0u;
    return (uint32_t)OG_58K_SI_HD;
}

/* Hooked at 0x359F2CC (single entry covering all 5 CP format_input callers):
 * Promotes saved 5.8K mode synchronously on boot/STR/Photo->Movie/Playback->Movie so CMD 0x4000
 * carries 4K/HEVC/PAL50p/"FULL" + message[19]=0xA9/0xAA on the very first pass with zero bounce. */
void og_58k_prepare_format_input(uint32_t *req)
{
    const volatile uint32_t *dial = native_mode();
    if (!req || !dial || *dial != OG_DIAL_MOVIE || !normal_movie_dial_active() ||
        r358_ff_active() || is_ntsc_system() || cdng_direct_rec_shadow_blocked())
        return;
    uint32_t phase = __atomic_load_n(&ad_phase, __ATOMIC_ACQUIRE);
    if (phase == AD_IDLE && !__atomic_load_n(&ad_mr_loading, __ATOMIC_ACQUIRE) &&
        __atomic_load_n(&ad_need_cp_verify, __ATOMIC_ACQUIRE)) {
        og_mode want = ensure_saved_mode();
        if (og_mode_is_58k(want)) {
            og_movie_observation obs;
            if (read_raw_observation(&obs, want) == 0 &&
                obs.movie && !obs.recording && !obs.writer_busy &&
                carrier_ok_for(&obs, want)) {
                clear_stale_fw_if_needed();
                __atomic_store_n(&ad_applied_mode, (uint32_t)want, __ATOMIC_RELEASE);
                __atomic_store_n(&ad_mr_recall_pending, 0u, __ATOMIC_RELEASE);
                __atomic_store_n(&ad_auto_faulted, 0u, __ATOMIC_RELEASE);
                ad_context_id++;
            }
        }
    }
    if (!og_58k_wire_active())
        return;
    req[1] = 4u;          /* 4K size -> CP message[8]=3 */
    req[2] = 2u;          /* HEVC/HS codec family */
    req[3] = 18u;         /* PAL 50p -> CP message[9]=1 */
    req[4] = 1u;
    req[5] = 0u;
    req[6] = 0x4c4c4655u; /* "FULL" wire marker */
    req[7] = 0u;          /* 10-bit DCE50% YC from CP */
}

/* Main 7.28/7.29: Authoritative lock-free S&Q + Timelapse detection matching Sony's 0x2e28e20 (is_sq)
 * & 0x2e28ec0 (is_timelapse) on exposure_mode (0x2909cc8):
 *   - 0..4, 17..23  : Still
 *   - 5..9, 15      : Normal Movie (P/A/S/M/Flexible/Auto)
 *   - 10..14, 16    : S&Q (P/A/S/M/Flexible/Auto) -- note *native_mode() (system_mode) is STILL 3 in S&Q!
 *   - 24..29        : Timelapse
 * NOTE (Main 7.29 fix): NEVER check *native_mode() == 4/5 here! *native_mode() (0x28ecdf8) is Sony's
 * system_mode where 4 = USB Mass Storage / Playback (non-shooting subsystem). Treating system_mode==4
 * as S&Q grayed out all 8 custom formats when unplugging USB and opening Menu directly before half-press! */
int og_sq_mode_active(void)
{
    const volatile uint32_t *ep = native_exposure_mode();
    if (ep) {
        uint32_t em = *ep;
        if (em < 32u && ((0x3f017c00u >> em) & 1u))
            return 1;
    }
    return 0;
}

/* Main 7.29: Returns 1 whenever the camera is in Normal Movie shooting mode (including Post-USB /
 * Playback Menu while system_mode==4, matching Sony's own MID 34 predicates on exposure_mode 5..9, 15),
 * and 0 in Still (system_mode==1 or exposure_mode 0..4/17..23), S&Q (10..14/16), or Timelapse (24..29). */
int og_movie_dial_active(void)
{
    const volatile uint32_t *dial = native_mode();
    if (dial && *dial == 1u)
        return 0;
    if (og_sq_mode_active()) {
        uint32_t r = sq_is_true_sq_stub();
        __asm__ volatile("" : "+r"(r));
        return (int)r;
    }
    const volatile uint32_t *ep = native_exposure_mode();
    if (ep) {
        uint32_t em = *ep;
        return (em < 32u && ((0x000083e0u >> em) & 1u)) ? 1 : 0;
    }
    return (dial && *dial == OG_DIAL_MOVIE) ? 1 : 0;
}

/* Main 6.09 R5: Returns 1 ONLY when Movie Live View pipeline is active (system_mode==3 && Normal Movie).
 * Returns 0 in Photo (system_mode==1), S&Q/Timelapse, and Playback/Post-USB Menu (system_mode==4). */
int og_live_movie_active(void)
{
    const volatile uint32_t *dial = native_mode();
    return (dial && *dial == OG_DIAL_MOVIE && og_movie_dial_active()) ? 1 : 0;
}

/* Main 6.17 Feature #3: Still Photo mode detection (excludes S&Q 10..14/16 and Timelapse 24..29).
 * Allows selecting all 8 custom movie file formats in Still Photo mode (identical to stock),
 * persisting the deferred selection so switching Still -> Movie jumps straight to that mode. */
int og_still_photo_mode_active(void)
{
    if (og_sq_mode_active())
        return 0;
    const volatile uint32_t *dial = native_mode();
    if (dial && *dial == 1u)
        return 1;
    const volatile uint32_t *ep = native_exposure_mode();
    if (ep) {
        uint32_t em = *ep;
        if (em < 32u && ((0x00fe001fu >> em) & 1u))
            return 1;
    }
    return 0;
}

int og_movie_or_still_menu_allowed(void)
{
    return (og_movie_dial_active() || og_still_photo_mode_active()) ? 1 : 0;
}

/* Main 6.09 R5 + Main 6.17: In non-live-movie menus (Playback/Post-USB Menu OR Still Photo mode),
 * report deferred 4KFF raw so Main Menu / My Menu / Fn accurately highlights 4KFF H.264 / H.265. */
uint32_t og_deferred_ff_raw(void)
{
    if (!og_movie_or_still_menu_allowed() || og_live_movie_active())
        return 0u;
    uint32_t want_ff = og_r359_ff_wanted() ? 1u : 0u;
    if (!want_ff &&
        __atomic_load_n(&ad_mr_recall_pending, __ATOMIC_ACQUIRE) &&
        __atomic_load_n(&ad_mr_desired_ff, __ATOMIC_ACQUIRE) != OG_MR_FF_NONE)
        want_ff = 1u;
    if (!want_ff)
        return 0u;
    const volatile uint32_t *fmt_p = native_format_get();
    if (!fmt_p)
        return 0u;
    if (*fmt_p == RAW_XAVC_S_4K) {
        const volatile uint32_t *fp = native_frame_get();
        if (!fp || *fp <= 1u)
            return RAW_FF_S4K;
    }
    if (*fmt_p == RAW_XAVC_HS_4K) {
        const volatile uint32_t *fp = native_hs_frame_get();
        if (!fp || *fp <= 1u)
            return RAW_FF_HS4K;
    }
    return 0u;
}

/* Main 6.17 Feature #3: Unified non-live-movie custom format getter (Still Photo + Playback/Post-USB).
 * Returns the custom OG/3.5K raw (0x80000001..0x80000006) or 4KFF raw (0x70003504/0x60003504)
 * when the current backing carrier matches the persisted deferred selection; 0 otherwise. */
uint32_t og_deferred_custom_raw(void)
{
    if (!og_movie_or_still_menu_allowed() || og_live_movie_active())
        return 0u;
    og_mode saved = ensure_saved_mode();
    if (saved >= OG_4K_32 && saved < OG_MODE_COUNT) {
        og_movie_observation obs;
        if (read_raw_observation(&obs, saved) == 0 && carrier_ok_for(&obs, saved))
            return OG_NATIVE_RAW_4K + ((uint32_t)saved - 1u);
    }
    return og_deferred_ff_raw();
}

/* Main 6.17 Feature #3: Deferred commit for ALL 8 custom movie formats outside Movie Live View
 * (Still Photo mode AND Playback/Post-USB Menu). Updates Sony's backing carrier + frame rate/quality
 * + persistent intent WITHOUT touching CP/MPR live state so Still Photo stays 100% isolated, and
 * turning the dial Still -> Movie enters the chosen custom format directly on the very first pass. */
int og_movie_adapter_commit_deferred(uint32_t alias)
{
    if (!og_movie_or_still_menu_allowed())
        return OG_SWITCH_UNSUPPORTED;

    int is_ff = (alias == ALIAS_FF_S4K || alias == ALIAS_FF_HS4K) ? 1 : 0;
    og_mode mode = OG_OFF;
    if (!is_ff) {
        mode = og_alias_to_mode(alias);
        if (mode == OG_OFF)
            return OG_SWITCH_INVALID;
    }

    og_movie_observation obs;
    if (read_raw_observation(&obs, mode) != 0)
        return OG_SWITCH_NOT_READY;
    if (obs.recording || obs.writer_busy)
        return OG_SWITCH_BUSY;

    if (is_ff) {
        if (og_manual_apsc_crop_active())
            return OG_SWITCH_UNSUPPORTED;
    } else {
        if ((og_mode_is_og32(mode) && obs.proxy) ||
            (og_mode_is_58k(mode) && obs.ntsc) ||
            (obs.readout != OG_READOUT_FULL && obs.readout != OG_READOUT_FORCED_CROP))
            return OG_SWITCH_UNSUPPORTED;
    }

    port_ensure_event_runtime();
    abort_active_phase(0);
    /* Main 6.10: Reset adapter_engine.phase alongside abort_active_phase(0) so AD_DEFERRED_COMPLETE
     * cannot leave adapter_engine wedged in OG_SWITCH_WAITING. */
    if (__atomic_load_n(&ad_inited, __ATOMIC_ACQUIRE) &&
        adapter_engine.phase != OG_SWITCH_IDLE) {
        adapter_engine.phase = OG_SWITCH_IDLE;
        adapter_engine.result = OG_SWITCH_OK;
    }

    int slot_idx = current_mr_slot_idx();
    uint32_t persist_slot0 = (slot_idx == 0) ? 1u : 0u;

    if (og_live_movie_active() &&
        __atomic_load_n(&ad_applied_mode, __ATOMIC_ACQUIRE) != (uint32_t)OG_OFF)
        (void)retire_applied_og_mode(0, 1);

    if (is_ff) {
        save_current_carrier_state_if_applicable();
        set_ff_carrier_fps(alias, obs.ntsc, 1);
        uint32_t base_alias = (alias == ALIAS_FF_HS4K) ? 136u : ALIAS_XAVC_S_4K;
        (void)og_native_menu_stock_commit(base_alias);

        mark_deferred_off_state();
        __atomic_store_n(&ad_auto_faulted, 0u, __ATOMIC_RELEASE);
        __atomic_store_n(&ad_saved_mode, (uint32_t)OG_OFF, __ATOMIC_RELEASE);
        __atomic_store_n(&ad_saved_loaded, 1u, __ATOMIC_RELEASE);
        if (persist_slot0)
            (void)og_record_save(OG_OFF);

        arm_deferred_ff_recall(alias, persist_slot0);

        if (__atomic_load_n(&ad_inited, __ATOMIC_ACQUIRE) && adapter_engine.phase == OG_SWITCH_IDLE) {
            og_movie_observation after;
            if (read_raw_observation(&after, OG_OFF) == 0)
                adapter_engine.active = after.config;
            else
                adapter_engine.active.mode = OG_OFF;
        }
        notify_file_format_ui();
        return OG_SWITCH_OK;
    }

    og_movie_config ordinary, target;
    og_build_ordinary_hint(&og_a7m4_values, mode, &obs, &ordinary);
    og_switch_result tr = og_movie_target_for(&og_a7m4_values, mode, obs.ntsc, &ordinary, &target);
    if (tr != OG_SWITCH_OK)
        return tr;

    if (r358_ff_active() || og_r359_ff_wanted())
        (void)og_mr_sync_ff(0u, persist_slot0);

    apply_target_carrier_params(&target, obs.ntsc, 0, alias, 1);

    uint32_t carrier_alias = mode_to_carrier_alias(mode);
    (void)og_native_menu_stock_commit(carrier_alias);

    mark_deferred_off_state();
    __atomic_store_n(&ad_auto_faulted, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&ad_mr_desired_ff, OG_MR_FF_NONE, __ATOMIC_RELEASE);
    __atomic_store_n(&ad_deferred_ff_only, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&ad_mr_recall_pending, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&ad_mr_ff_kicked, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&ad_idle_settle_ticks, AD_AUTO_SETTLE_TICKS, __ATOMIC_RELEASE);

    if (persist_slot0) {
        (void)og_record_save(mode);
        (void)mr_table_set_entry(0, (uint8_t)mode, OG_MR_FF_NONE);
    }
    __atomic_store_n(&ad_saved_mode, (uint32_t)mode, __ATOMIC_RELEASE);
    __atomic_store_n(&ad_saved_loaded, 1u, __ATOMIC_RELEASE);

    if (__atomic_load_n(&ad_inited, __ATOMIC_ACQUIRE) && adapter_engine.phase == OG_SWITCH_IDLE)
        adapter_engine.active = target;
    notify_file_format_ui();
    return OG_SWITCH_OK;
}

/* Main 6.09 R5: Clear any stale OG/3.5K or deferred 4KFF state/intent when a stock video format
 * is explicitly chosen outside Movie Live View (Photo My Menu, S&Q/Timelapse, or Playback/USB Menu).
 * Prevents OG_SWITCH_NOT_READY rejections and prevents maybe_auto_reconcile_idle() from snapping
 * back to the previous OG/3.5K or 4KFF mode when returning to Movie Live View! */
void og_movie_adapter_clear_for_stock_override(void)
{
    save_current_carrier_state_if_applicable();
    int slot_idx = current_mr_slot_idx();
    uint32_t persist_intent = (slot_idx == 0) ? 1u : 0u;
    if (r358_ff_active() || og_r359_ff_wanted())
        (void)og_mr_sync_ff(0u, persist_intent);
    __atomic_store_n(&ad_mr_desired_ff, OG_MR_FF_NONE, __ATOMIC_RELEASE);
    __atomic_store_n(&ad_deferred_ff_only, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&ad_mr_recall_pending, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&ad_mr_ff_kicked, 0u, __ATOMIC_RELEASE);
    mark_deferred_off_state();
    if (__atomic_load_n(&ad_phase, __ATOMIC_ACQUIRE) == AD_DEFERRED_COMPLETE) {
        __atomic_store_n(&ad_phase, AD_IDLE, __ATOMIC_RELEASE);
        adapter_engine.phase = OG_SWITCH_IDLE;
        adapter_engine.result = OG_SWITCH_OK;
    }
    if (slot_idx == 0) {
        (void)og_record_save(OG_OFF);
        (void)mr_table_set_entry(0, (uint8_t)OG_OFF, OG_MR_FF_NONE);
        __atomic_store_n(&ad_saved_mode, (uint32_t)OG_OFF, __ATOMIC_RELEASE);
        __atomic_store_n(&ad_saved_loaded, 1u, __ATOMIC_RELEASE);
    } else {
        (void)adapter_save(0, OG_OFF);
    }
    if (__atomic_load_n(&ad_inited, __ATOMIC_ACQUIRE) &&
        adapter_engine.phase == OG_SWITCH_IDLE &&
        (adapter_engine.active.mode != OG_OFF ||
         adapter_engine.active.format == RAW_FF_S4K ||
         adapter_engine.active.format == RAW_FF_HS4K)) {
        og_movie_observation obs;
        if (read_raw_observation(&obs, OG_OFF) == 0)
            adapter_engine.active = obs.config;
        else
            adapter_engine.active.mode = OG_OFF;
    }
}

void og_movie_adapter_restore_stock_alias(uint32_t alias)
{
    if (og_sq_mode_active())
        return;
    int ntsc = is_ntsc_system();
    if (alias == ALIAS_FF_S4K) {
        uint32_t ff_fps = ntsc ? 0u : 1u;
        uint32_t q = restore_s4k_quality_for(OG_OFF, RAW_FF_S4K, ALIAS_FF_S4K, ff_fps, 0u);
        apply_s4k_quality_for_fps(ff_fps, q);
    } else if (alias == ALIAS_XAVC_S_4K) {
        const volatile uint32_t *fp = native_frame_get();
        uint32_t cur_fps = fp ? *fp : (ntsc ? 0u : 1u);
        uint32_t fps = restore_s4k_fps_for(OG_OFF, RAW_XAVC_S_4K, 0u, ntsc, cur_fps);
        if (!fp || *fp != fps)
            native_s4k_frame_set(fps);
        if (fps <= 4u) {
            uint32_t q = restore_s4k_quality_for(OG_OFF, RAW_XAVC_S_4K, 0u, fps, 0u);
            apply_s4k_quality_for_fps(fps, q);
        }
    } else if (alias == ALIAS_XAVC_S_HD) {
        const volatile uint32_t *fp = native_shd_frame_get();
        uint32_t cur_fps = fp ? *fp : (ntsc ? 0u : 1u);
        uint32_t fps = restore_shd_fps_for(OG_OFF, RAW_XAVC_S_HD, ntsc, cur_fps);
        if (!fp || *fp != fps)
            native_shd_frame_set(fps);
        if (fps <= 4u) {
            uint32_t q = restore_shd_quality_for(OG_OFF, RAW_XAVC_S_HD, fps, 0u);
            apply_shd_quality_for_fps(fps, q);
        }
    }
}

void og_movie_adapter_before_stock_commit(uint32_t alias)
{
    if (alias != ALIAS_FF_S4K && alias != ALIAS_FF_HS4K &&
        (og_r359_ff_wanted() ||
         __atomic_load_n(&ad_mr_desired_ff, __ATOMIC_ACQUIRE) != OG_MR_FF_NONE))
        og_movie_adapter_clear_for_stock_override();
    else
        save_current_carrier_state_if_applicable();
    og_movie_adapter_restore_stock_alias(alias);
}

uint32_t og_current_s4k_legacy_quality(void)
{
    int ntsc = is_ntsc_system();
    const volatile uint32_t *qp = ntsc ? native_quality_get() : native_s4k25_quality_get();
    return qp ? *qp : (ntsc ? og_a7m4_values.quality_422_10_100m : og_a7m4_values.quality_25p_422_10_140m);
}

/* Main 7.27/7.28: Remove SD/CFexpress card speed-class restrictions for ALL movie formats across Slot 1 & Slot 2.
 * 1) port_set_media_transfer_rate (0x26f992c -> 0x26f8f78): promotes mounted cards (media_type != 0) to
 *    (0xffffffff, 4) so media_transfer_rate_under_{100,200,400,600,1350}mbps = OVER_*.
 * 2) port_eval_movie_media_rate (0x264cb54 -> 0x35a734c): defense-in-depth alongside libmpr M9_MediaRateInhBypass,
 *    clearing out[0x38/0x3c/0x40/0x44] (0x1718/0x1719 inhibit cause & 0x171b/0x171c writing inhibit) while
 *    keeping valid flags out[0x34/0x35] and all other status/empty/lock/full fields 100% intact. */
void port_set_media_transfer_rate(void *impl, uint32_t slot, uint32_t rate, uint32_t media_type)
{
    if (media_type != 0u) {
        rate = 0xffffffffu;
        media_type = 4u;
    }
    stock_set_media_transfer_rate_impl(impl, slot, rate, media_type);
}

void port_eval_movie_media_rate(void *in_req, void *out_buf)
{
    stock_eval_movie_media_rate(in_req, out_buf);
    if (out_buf) {
        uint8_t *p = (uint8_t *)out_buf;
        *(uint32_t *)(p + 0x38u) = 0u;
        *(uint32_t *)(p + 0x3cu) = 0u;
        *(uint32_t *)(p + 0x40u) = 0u;
        *(uint32_t *)(p + 0x44u) = 0u;
    }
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

void port_rec_start_entry(void *ctx)
{
    if (!og_rec_start_blocked_reason())
        previous_rec_start_entry(ctx);
}

void port_rec_start_entry_alt(void)
{
    if (!og_rec_start_blocked_reason())
        previous_rec_start_entry_alt();
}

void port_rec_start_guard_43(uint64_t mgr, uint32_t id, uint64_t data, uint32_t flags)
{
    if (!og_rec_start_blocked_reason())
        previous_rec_start_43(mgr, id, data, flags);
}

void port_rec_start_guard_44(uint64_t mgr, uint32_t id, uint64_t data, uint32_t flags)
{
    if (!og_rec_start_blocked_reason())
        previous_rec_start_44(mgr, id, data, flags);
}

void port_rec_start_guard_45(uint64_t mgr, uint32_t id, uint64_t data, uint32_t flags)
{
    if (!og_rec_start_blocked_reason())
        previous_rec_start_45(mgr, id, data, flags);
}

typedef struct {
    const char *ptr;
    uint64_t len;
} og_std_string_view;

static int og_streq_n(const char *a, uint64_t len, const char *lit, uint64_t lit_len)
{
    if (!a || len != lit_len)
        return 0;
    for (uint64_t i = 0u; i < lit_len; i++) {
        if (a[i] != lit[i])
            return 0;
    }
    return 1;
}

/* Hook at 0x34bfba8 (bl 0x2e8d094 convert_codec_type_string_to_code):
 * Recognizes the 4 XAVC HS 3.5K HD (1920x1080 HEVC 10-bit) videoCodec strings emitted by
 * libmpr.so H15/H16 so MEDIAPRO.XML parsing populates the XAVC HS (0x13) + 1920x1080 (0x07)
 * format descriptor instead of returning 0 (unknown). */
uint32_t port_convert_codec_type_str(void *tbl, const void *std_str)
{
    if (std_str) {
        const og_std_string_view *sv = (const og_std_string_view *)std_str;
        if (og_streq_n(sv->ptr, sv->len, "HEVC_1920_1080_M42210P@L4HT", 27u))
            return 0x1307061du;
        if (og_streq_n(sv->ptr, sv->len, "HEVC_1920_1080_M42210P@L41HT", 28u))
            return 0x1307061eu;
        if (og_streq_n(sv->ptr, sv->len, "HEVC_1920_1080_M10P@L4MT", 24u))
            return 0x1307081du;
        if (og_streq_n(sv->ptr, sv->len, "HEVC_1920_1080_M10P@L41MT", 25u))
            return 0x1307081eu;
    }
    return previous_convert_codec_type_str(tbl, std_str);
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

static void build_default_lcd_vdf_pkt(uint8_t pkt[VDF_YUV_LAYOUT_LEN], uint8_t enable)
{
    for (unsigned i = 0u; i < VDF_YUV_LAYOUT_LEN; i++)
        pkt[i] = 0u;
    pkt[0] = 0x0du; pkt[1] = 0x20u;
    pkt[2] = 0x4bu; pkt[3] = 0x01u;
    pkt[4] = 0x28u; pkt[5] = 0x00u;
    pkt[6] = 0x01u; pkt[7] = 0x80u;
    pkt[8] = enable;
    pkt[9] = 0x00u;
    pkt[10] = 0x01u;
    pkt[16] = 0x80u; pkt[17] = 0x02u;
    pkt[18] = 0xe0u; pkt[19] = 0x01u;
    pkt[32] = 0x03u;
}

/* Main 7.26: Real hardware live-view black-screen mute via Sony's MSG_ID_INFRABB_VDF_INPUT_SET_YUV_MUTE
 * (cmd 0x014d on 0x92840747, hooked at 0x035990c4 -> 0x035bfba8).
 * Passing req[2]=0 is 100% lock-free (bypasses mutex 0x8a933b0) and sends pure black (Y=0, U=0x80,
 * V=0x80) across LCD, EVF, and HDMI simultaneously. Premature Sony unmute calls (req[0]==0) during
 * the blank window are intercepted and replayed cleanly upon unblank so [0x8a9339c] stays synced. */
void port_vdf_set_yuv_mute(const uint8_t *req, uint32_t *rep)
{
    if (req && req[0] == 0u && __atomic_load_n(&ad_vdf_blank_active, __ATOMIC_ACQUIRE) != 0u) {
        if (req[2] != 0u)
            __atomic_store_n(&ad_vdf_sony_unmuted, 1u, __ATOMIC_RELEASE);
        if (rep)
            *rep = 0u;
        return;
    }
    previous_vdf_set_yuv_mute(req, rep);
}

static void vdf_blank_start(uint32_t menu_mode, uint32_t need_enter)
{
    if (__atomic_load_n(&ad_rec_active, __ATOMIC_ACQUIRE) ||
        __atomic_load_n(&ad_writer_busy, __ATOMIC_ACQUIRE))
        return;
    if (!__atomic_load_n(&ad_vdf_blank_active, __ATOMIC_ACQUIRE))
        __atomic_store_n(&ad_vdf_sony_unmuted, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&ad_vdf_blank_mr_done, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&ad_vdf_blank_cp_done, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&ad_vdf_blank_enter_seen, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&ad_vdf_blank_menu_mode, menu_mode, __ATOMIC_RELEASE);
    __atomic_store_n(&ad_vdf_blank_need_refresh, 1u, __ATOMIC_RELEASE);
    __atomic_store_n(&ad_vdf_blank_settle_ticks, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&ad_vdf_blank_need_enter, need_enter, __ATOMIC_RELEASE);
    __atomic_store_n(&ad_vdf_blank_timeout_ticks, AD_VDF_BLANK_TIMEOUT_TICKS, __ATOMIC_RELEASE);
    __atomic_store_n(&ad_vdf_blank_active, 1u, __ATOMIC_RELEASE);
    const uint8_t mute_req[6] = { 1u, 0u, 0u, 0u, 1u, 0u };
    uint32_t rep = 0u;
    previous_vdf_set_yuv_mute(mute_req, &rep);
}

static void vdf_blank_arm(og_mode prev, og_mode desired_og, uint32_t desired_ff)
{
    /* Main 6.14 + v6.16 (#1187): Black-mask exiting/entering Legacy 4K/5.7K OG, AND
     * early-blank retiring 0x5002 (4K FF, e.g. S&Q MR1 -> Movie MR1) into Legacy OG or
     * CinemaDNG RAW BEFORE 0x5002 -> 0x0b20 retirement hides the 1.1s APS-C crop bounce. */
    uint32_t p_leg = ((uint32_t)prev - 1u) < 2u;
    uint32_t d_leg = ((uint32_t)desired_og - 1u) < 2u;
    if (!(p_leg | d_leg) || desired_og == prev) {
        if (!r358_ff_active() || desired_ff != OG_MR_FF_NONE ||
            !og_live_movie_active() || og_sq_mode_active() ||
            (!d_leg && ap_cdng_menu_get_mode() == 0u))
            return;
    }
    uint32_t need_enter = (p_leg && desired_og != OG_OFF && !d_leg && desired_ff == OG_MR_FF_NONE) ? 1u : 0u;
    vdf_blank_start(0u, need_enter);
}

static void vdf_blank_arm_menu_switch(og_mode prev, og_mode target)
{
    if (((((uint32_t)prev - 1u) >= 2u) && (((uint32_t)target - 1u) >= 2u)) || prev == target)
        return;
    if (__atomic_load_n(&ad_vdf_blank_active, __ATOMIC_ACQUIRE)) {
        if (!__atomic_load_n(&ad_vdf_blank_menu_mode, __ATOMIC_ACQUIRE)) {
            __atomic_store_n(&ad_vdf_blank_menu_mode, 1u, __ATOMIC_RELEASE);
            __atomic_store_n(&ad_vdf_blank_settle_ticks, 0u, __ATOMIC_RELEASE);
        }
        return;
    }
    vdf_blank_start(1u, 1u);
}

static void vdf_blank_unblank(void)
{
    if (!__atomic_exchange_n(&ad_vdf_blank_active, 0u, __ATOMIC_ACQ_REL))
        return;
    __atomic_store_n(&ad_vdf_blank_menu_mode, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&ad_vdf_blank_settle_ticks, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&ad_vdf_blank_timeout_ticks, 0u, __ATOMIC_RELEASE);
    uint32_t need_refresh = __atomic_exchange_n(&ad_vdf_blank_need_refresh, 0u, __ATOMIC_ACQ_REL);
    if (need_refresh) {
        /* Main 6.20 fix: Refresh VDF YUV layout BEFORE lifting black mute so 4K/5.7K OG -> non-OG
         * transitions snap straight from black to 16:9 (instead of staying stuck in 3:2 when
         * finish_switch_cycle's maybe_trigger_lcd_refresh was skipped during ad_vdf_blank_active).
         * Also arm a 300ms follow-up refresh to cover async R358 4KFF post-unblank CP_FMT_SEND. */
        maybe_trigger_lcd_refresh();
        __atomic_store_n(&ad_post_unblank_lcd_refresh_ticks, AD_PREAPPLY_LCD_REFRESH_EARLY_TICKS, __ATOMIC_RELEASE);
    }
    uint32_t sony_un = __atomic_exchange_n(&ad_vdf_sony_unmuted, 0u, __ATOMIC_ACQ_REL);
    uint32_t rep = 0u;
    if (sony_un) {
        const uint8_t sync_req[6] = { 0u, 0u, 1u, 0u, 1u, 0u };
        previous_vdf_set_yuv_mute(sync_req, &rep);
    }
    const uint8_t unmute_req[6] = { 0u, 0u, 0u, 0u, 1u, 0u };
    previous_vdf_set_yuv_mute(unmute_req, &rep);
}

static void vdf_blank_tick(void)
{
    if (!__atomic_load_n(&ad_vdf_blank_active, __ATOMIC_ACQUIRE))
        return;
    uint32_t settle = __atomic_load_n(&ad_vdf_blank_settle_ticks, __ATOMIC_ACQUIRE);
    if (settle > 0u) {
        if (settle == 1u) {
            vdf_blank_unblank();
            return;
        }
        __atomic_store_n(&ad_vdf_blank_settle_ticks, settle - 1u, __ATOMIC_RELEASE);
        return;
    }
    if (!__atomic_load_n(&ad_vdf_blank_menu_mode, __ATOMIC_ACQUIRE)) {
        uint32_t mr_done = __atomic_load_n(&ad_vdf_blank_mr_done, __ATOMIC_ACQUIRE);
        uint32_t need_enter = __atomic_load_n(&ad_vdf_blank_need_enter, __ATOMIC_ACQUIRE);
        uint32_t enter_seen = __atomic_load_n(&ad_vdf_blank_enter_seen, __ATOMIC_ACQUIRE);
        uint32_t cp_done = __atomic_load_n(&ad_vdf_blank_cp_done, __ATOMIC_ACQUIRE);
        if (mr_done && ((need_enter && enter_seen) || (!need_enter && (enter_seen || cp_done)))) {
            __atomic_store_n(&ad_vdf_blank_settle_ticks,
                             need_enter ? AD_VDF_BLANK_SETTLE_ENTER : AD_VDF_BLANK_SETTLE_NOENTER,
                             __ATOMIC_RELEASE);
            return;
        }
    }
    uint32_t to = __atomic_load_n(&ad_vdf_blank_timeout_ticks, __ATOMIC_ACQUIRE);
    if (to <= 1u) {
        vdf_blank_unblank();
        return;
    }
    __atomic_store_n(&ad_vdf_blank_timeout_ticks, to - 1u, __ATOMIC_RELEASE);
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
    if (__atomic_load_n(&ad_vdf_blank_active, __ATOMIC_ACQUIRE))
        return;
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
            __atomic_thread_fence(__ATOMIC_ACQUIRE);
            uint32_t e2 = __atomic_load_n(&ad_yuv_epoch, __ATOMIC_ACQUIRE);
            if (e1 == e2)
                captured = 1;
        }
    }
    if (!captured)
        build_default_lcd_vdf_pkt(pkt, 1u);

    uint8_t rep[VDF_YUV_REPLY_LEN];
    for (unsigned i = 0u; i < VDF_YUV_REPLY_LEN; i++)
        rep[i] = 0u;
    previous_vdf_set_yuv_layout_ipc(VDF_IPC_CHANNEL, pkt, VDF_YUV_LAYOUT_LEN,
                                    rep, VDF_YUV_REPLY_LEN);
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

static int carrier_ok_for(const og_movie_observation *obs, og_mode mode)
{
    if (og_mode_is_legacy_og(mode)) {
        if (obs->config.format != og_a7m4_values.xavc_s_4k ||
            obs->proxy || obs->readout != OG_READOUT_FULL)
            return 0;
        if (obs->ntsc)
            return obs->config.frame_rate == og_a7m4_values.frame_rate_24p &&
                   og_valid_legacy_og_quality(obs->config.quality, 1);
        return obs->config.frame_rate == og_a7m4_values.frame_rate_25p &&
               og_valid_legacy_og_quality(obs->config.quality, 0);
    }
    if (og_mode_is_35k_og(mode)) {
        return obs->config.format == og_a7m4_values.xavc_s_4k &&
               !obs->proxy &&
               (obs->readout == OG_READOUT_FULL || obs->readout == OG_READOUT_FORCED_CROP) &&
               (og_sq_mode_active() || og_fps_matches_tv(obs->config.frame_rate, obs->ntsc));
    }
    if (og_mode_is_35k_hd(mode)) {
        return obs->config.format == RAW_XAVC_S_HD &&
               (obs->readout == OG_READOUT_FULL || obs->readout == OG_READOUT_FORCED_CROP) &&
               (og_sq_mode_active() || og_fps_matches_tv(obs->config.frame_rate, obs->ntsc));
    }
    if (mode == OG_58K_HS_4K) {
        return !obs->ntsc && obs->config.format == RAW_XAVC_HS_4K &&
               obs->config.frame_rate == 1u &&
               (obs->readout == OG_READOUT_FULL || obs->readout == OG_READOUT_FORCED_CROP);
    }
    if (mode == OG_58K_SI_HD) {
        return !obs->ntsc && obs->config.format == RAW_XAVC_S_I_HD &&
               obs->config.frame_rate == 1u &&
               (obs->readout == OG_READOUT_FULL || obs->readout == OG_READOUT_FORCED_CROP);
    }
    return 0;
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

static int read_raw_observation(og_movie_observation *out, og_mode mode_hint)
{
    const volatile uint32_t *dial = native_mode();
    const volatile uint32_t *fmt_p = native_format_get();
    const volatile uint32_t *fps_p = native_frame_get();
    const volatile uint32_t *hs_fps_p = native_hs_frame_get();
    const volatile uint32_t *shd_fps_p = native_shd_frame_get();
    const volatile uint32_t *sihd_fps_p = native_sihd_frame_get();
    const volatile uint32_t *qual24_p = native_quality_get();
    const volatile uint32_t *qual25_p = native_s4k25_quality_get();
    const volatile uint32_t *ntsc_p = native_ntsc_get();
    const volatile uint32_t *proxy_p = native_proxy_get();
    const volatile uint32_t *apsc_p = native_apsc_get();
    if (!dial || !fmt_p || !fps_p || !qual24_p || !qual25_p || !ntsc_p || !proxy_p || !apsc_p)
        return -1;

    uint32_t movie = og_movie_dial_active() ? 1u : 0u;
    uint32_t live_movie = (*dial == OG_DIAL_MOVIE && movie) ? 1u : 0u;
    uint32_t prev_movie = __atomic_load_n(&ad_last_movie, __ATOMIC_ACQUIRE);
    if (!ad_context_id || live_movie != prev_movie) {
        __atomic_store_n(&ad_last_movie, live_movie, __ATOMIC_RELEASE);
        __atomic_store_n(&ad_auto_faulted, 0u, __ATOMIC_RELEASE);
        __atomic_store_n(&ad_need_cp_verify, 1u, __ATOMIC_RELEASE);
        __atomic_store_n(&ad_mismatch_ticks, 0u, __ATOMIC_RELEASE);
        if (!live_movie) __atomic_store_n(&ad_mpr_standby, 0u, __ATOMIC_RELEASE);
        ad_context_id++;
    }

    uint32_t fmt = *fmt_p;
    int ntsc = (*ntsc_p == 0u) ? 1 : 0;      /* 0=NTSC, 1=PAL */
    int in_sq = og_sq_mode_active();
    uint32_t fps = in_sq ? (ntsc ? 0u : 1u) :
                   (og_mode_is_35k_hd(mode_hint) ? (shd_fps_p ? *shd_fps_p : 0u) :
                    (mode_hint == OG_58K_HS_4K) ? (hs_fps_p ? *hs_fps_p : 0u) :
                    (mode_hint == OG_58K_SI_HD) ? (sihd_fps_p ? *sihd_fps_p : 0u) : *fps_p);
    uint32_t qual = (in_sq || og_mode_is_35k(mode_hint) || og_mode_is_58k(mode_hint))
                        ? 0u
                        : ((mode_hint == OG_OFF && fmt == RAW_XAVC_S_4K)
                               ? read_s4k_quality_for_fps(fps)
                               : (ntsc ? *qual24_p : *qual25_p));
    /* Bidirectional Proxy <-> OpenGate mutual exclusion (Direction A: Proxy ON -> OG greyed out):
     * PRM 0x5a7 (0x28f5218 -> 0x7fec8b0), proven by convert2proxyParams (0x3605b38) & live 6.99/7.00 dumps:
     * 0 = PROXY_RECORDING_ON, 1 = PROXY_RECORDING_OFF, 2 = INVALID. */
    uint32_t proxy_raw = *proxy_p;
    int proxy = (proxy_raw == 0u) ? 1 : 0;
    uint32_t apsc = *apsc_p;                 /* 0=On, 1=Auto, 2=Off */
    const volatile uint8_t *apsc_meta = native_apsc_disabled_get();
    /* Forced 4K 60p/50p APS-C crop depends on the CURRENT 4K format's FPS (PRM 0x52f for HS 4K,
     * PRM 0x530 for S 4K), NEVER on shd_fps (PRM 0x531) when mode_hint is 3.5K HD! */
    uint32_t cur_4k_fps = (fmt == RAW_XAVC_HS_4K && hs_fps_p) ? *hs_fps_p :
                          (fmt == RAW_XAVC_S_4K ? *fps_p : (ntsc ? 0u : 1u));
    int apsc_forced = apsc_meta && apsc_meta[0x1b] != 0u &&
                      (in_sq ? og_sq_ff_crop_override(0u)
                             : ((ntsc && cur_4k_fps == 0u) || (!ntsc && cur_4k_fps == 1u))) &&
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
    return 0;
}

static og_mode ensure_saved_mode(void)
{
    if (!__atomic_load_n(&ad_saved_loaded, __ATOMIC_ACQUIRE)) {
        int slot_idx = current_mr_slot_idx();
        og_mr_entry e = mr_table_get_entry(slot_idx);
        og_mode m = (og_mode)e.og_mode;
        __atomic_store_n(&ad_cur_mr_slot, (int32_t)slot_idx, __ATOMIC_RELEASE);
        __atomic_store_n(&ad_saved_mode, (uint32_t)m, __ATOMIC_RELEASE);
        __atomic_store_n(&ad_saved_loaded, 1u, __ATOMIC_RELEASE);
        if (slot_idx > 0 && (e.og_mode != (uint8_t)OG_OFF || e.ff_mode != OG_MR_FF_NONE)) {
            __atomic_store_n(&ad_mr_desired_ff, e.ff_mode, __ATOMIC_RELEASE);
            __atomic_store_n(&ad_mr_ff_wait_ticks, e.ff_mode ? AD_MR_FF_WAIT_TICKS : 0u, __ATOMIC_RELEASE);
            __atomic_store_n(&ad_mr_recall_pending, 1u, __ATOMIC_RELEASE);
            if (!r358_ff_active())
                (void)og_mr_sync_ff(e.ff_mode ? 1u : 0u, 0u);
        }
        return m;
    }
    return (og_mode)__atomic_load_n(&ad_saved_mode, __ATOMIC_ACQUIRE);
}

static uint32_t retire_active_ff_for_og(void)
{
    if (current_mr_slot_idx() == 0)
        return r359_prepare_og_exit();
    return og_mr_sync_ff(0u, 0u);
}

static int adapter_submit(void *unused, uint64_t request_id, const og_movie_config *target)
{
    (void)unused;
    if (__atomic_load_n(&ad_phase, __ATOMIC_ACQUIRE) != AD_IDLE)
        return -1;
    uint32_t alias = (target->mode == OG_OFF)
                         ? raw_to_alias(target->format)
                         : mode_to_carrier_alias(target->mode);
    if (!alias) return -2;

    port_ensure_event_runtime();
    if (request_id != 0u) {
        ad_direct_reconcile = 0u;
        if (!adapter_engine.recovering)
            __atomic_store_n(&ad_auto_faulted, 0u, __ATOMIC_RELEASE);
    }
    save_current_carrier_state_if_applicable();
    __atomic_store_n(&ad_mismatch_ticks, 0u, __ATOMIC_RELEASE);
    ad_req_id = request_id;
    ad_target_cfg = *target;
    ad_target_alias = alias;
    ad_target_ff_parked = 0u;
    ad_target_ntsc = (uint32_t)is_ntsc_system();
    clear_phase_signals();

    /* Main 7.29: Deferred non-live-view commit (e.g. Post-USB Mass Storage or Playback Menu where
     * system_mode == 4 while exposure_mode is Normal Movie 5..9, 15): CP/MPR are NOT in Live View
     * standby (no CP_FMT_SEND / 0x1030 arrives until half-press shutter), so immediately commit the
     * backing Sony carrier + save target->mode, mark ad_need_cp_verify=1, and complete cleanly on the
     * next tick; entering Movie Live View (system_mode 4->3) then applies target->mode synchronously
     * inside og_movie_adapter_before_cp_format() with ZERO bounce! */
    const volatile uint32_t *dial = native_mode();
    if (!dial || *dial != OG_DIAL_MOVIE) {
        if (r358_ff_active() && retire_active_ff_for_og() != 0u)
            return -3;
        if (target->mode == OG_OFF && is_ff_alias(alias)) {
            /* Main 6.09 R5: Ensure 60p (NTSC) / 50p (PAL) frame rate on the target 4K carrier so
             * r326_flush & maybe_auto_reconcile_idle restore 4KFF cleanly upon returning to Live View! */
            set_ff_carrier_fps(alias, (int)ad_target_ntsc, 1);
        } else {
            apply_target_carrier_params(target, (int)ad_target_ntsc, 0, alias, 1);
        }
        __atomic_store_n(&ad_applied_mode, (uint32_t)OG_OFF, __ATOMIC_RELEASE);
        __atomic_store_n(&og_35k_size_advanced, 0u, __ATOMIC_RELEASE);
        __atomic_store_n(&ad_need_cp_verify, 1u, __ATOMIC_RELEASE);
        (void)adapter_save(0, target->mode);
        if (target->mode == OG_OFF && is_ff_alias(alias)) {
            /* Main 6.09 R5: Commit stock base carrier (136/137) FIRST (R358 0x930cbb0 clears
             * r334_restore_state & uc4k60.intent on stock aliases), THEN arm r334_restore_state +
             * uc4k60.intent + mr_table[0] + ad_mr_recall_pending so returning to Live View (4->3)
             * reliably activates 4KFF! */
            uint32_t base_alias = (alias == ALIAS_FF_HS4K) ? 136u : ALIAS_XAVC_S_4K;
            (void)og_native_menu_stock_commit(base_alias);
            uint32_t persist_intent = (current_mr_slot_idx() == 0) ? 1u : 0u;
            arm_deferred_ff_recall(alias, persist_intent);
        } else {
            if (og_r359_ff_wanted()) {
                uint32_t persist_intent = (current_mr_slot_idx() == 0) ? 1u : 0u;
                (void)og_mr_sync_ff(0u, persist_intent);
            }
            __atomic_store_n(&ad_mr_desired_ff, OG_MR_FF_NONE, __ATOMIC_RELEASE);
            __atomic_store_n(&ad_mr_recall_pending, 0u, __ATOMIC_RELEASE);
            __atomic_store_n(&ad_mr_ff_kicked, 0u, __ATOMIC_RELEASE);
            (void)og_native_menu_stock_commit(alias);
        }
        __atomic_store_n(&ad_phase, AD_DEFERRED_COMPLETE, __ATOMIC_RELEASE);
        return 0;
    }

    /* Universal park policy (Main 7.10):
     * - 4K-backed targets (OG 1..4, FF, ordinary non-HD, or OG 1..4 -> stock HD): park on XAVC S HD (138).
     * - HD-backed targets (3.5K HD 5..6, or exiting 3.5K HD 5..6 -> stock HD): park on XAVC S-I HD (140,
     *   RAW=10, CP_SIZE_HD=5), which is 100% Full-Frame 1.0x at ALL frame rates (60/50/30/25/24p) and
     *   NEVER triggers the APS-C 1.5x crop zoom seen when parking on XAVC S 4K 60p/50p (137)!
     * Skip park bounce when cur_fmt is already a non-HD park carrier (RAW=10 or RAW=7 for HD targets,
     * or RAW=8 for 4K targets) so the single target commit guarantees a full CP/AVCAM/MPR reload. */
    uint32_t cur_fmt = *native_format_get();
    uint32_t applied = __atomic_load_n(&ad_applied_mode, __ATOMIC_ACQUIRE);
    int use_si_hd_park = og_mode_is_35k_hd(target->mode) ||
                         (target->mode == OG_OFF && target->format == RAW_XAVC_S_HD && cur_fmt == RAW_XAVC_S_HD);
    uint32_t park_alias = use_si_hd_park ? ALIAS_XAVC_S_I_HD : ALIAS_XAVC_S_HD;
    uint32_t park_fmt = use_si_hd_park ? RAW_XAVC_S_I_HD : RAW_XAVC_S_HD;
    uint32_t park_cp_size = CP_SIZE_HD;

    int can_skip_park = 0;
    if (use_si_hd_park) {
        if (cur_fmt == RAW_XAVC_S_I_HD) {
            if (r358_ff_active() && retire_active_ff_for_og() != 0u)
                return -3;
            can_skip_park = 1;
        } else if (cur_fmt == RAW_XAVC_S_4K) {
            if (r358_ff_active() && retire_active_ff_for_og() != 0u)
                return -3;
            park_fmt = RAW_XAVC_S_4K;
            park_cp_size = CP_SIZE_4K;
            can_skip_park = 1;
        }
    } else if (cur_fmt == RAW_XAVC_S_HD && !r358_ff_active()) {
        /* v6.16 (#1186 Bug 1): Never issue a guaranteed-no-op stock_commit(138) when cur_fmt is
         * ALREADY RAW_XAVC_S_HD (even if applied is OG_4K_32 / 5.7K / 3.5K OG / 5.8K). */
        can_skip_park = 1;
    }
    ad_park_fmt = park_fmt;
    ad_park_cp_size = park_cp_size;

    if (can_skip_park) {
        vdf_blank_arm_menu_switch((og_mode)applied, target->mode);
        if (!use_si_hd_park && og_mode_is_legacy_og((og_mode)applied))
            maybe_cp_hd_park_for_legacy_mr();
        ad_hd_bounced = 0u;
        ad_settle_ticks = 1u;
        ad_deadline_ticks = AD_DEADLINE_TICKS;
        __atomic_store_n(&ad_phase, AD_WAIT_HD_SETTLE, __ATOMIC_RELEASE);
        notify_file_format_ui();
    } else {
        /* Main 7.00/7.18: Cleanly retire active FF before park commit (only clears uc4k60.intent on slot 0). */
        if (r358_ff_active() && retire_active_ff_for_og() != 0u)
            return -3;
        vdf_blank_arm_menu_switch((og_mode)applied, target->mode);
        if (park_alias == ALIAS_XAVC_S_I_HD && !og_sq_mode_active()) {
            /* Main 7.20: Align XAVC S-I HD Rec Frame Rate (PRM 0x533) with the target/current HD
             * frame rate (0..4 = 60/50/30/25/24p) before parking on 140 so manual menu switching
             * into/out of 3.5K S/HS HD never flashes XAVC S-I HD's stale 30P frame rate! */
            uint32_t want_sihd_fps;
            if (og_mode_is_35k_hd(target->mode)) {
                want_sihd_fps = target->frame_rate;
            } else {
                const volatile uint32_t *shd_p = native_shd_frame_get();
                want_sihd_fps = (shd_p && *shd_p <= 4u) ? *shd_p : (ad_target_ntsc ? 0u : 1u);
            }
            if (want_sihd_fps <= 4u) {
                const volatile uint32_t *sihd_p = native_sihd_frame_get();
                if (!sihd_p || *sihd_p != want_sihd_fps)
                    native_sihd_frame_set(want_sihd_fps);
            }
        }
        ad_hd_bounced = 1u;
        ad_deadline_ticks = AD_DEADLINE_TICKS;
        __atomic_store_n(&ad_phase, AD_WAIT_HD_SEQ, __ATOMIC_RELEASE);
        (void)og_native_menu_stock_commit(park_alias);
    }
    return 0;
}

static og_status adapter_apply(void *unused, og_mode mode)
{
    (void)unused;
    og_mode prev = (og_mode)__atomic_load_n(&ad_applied_mode, __ATOMIC_ACQUIRE);
    og_status s = og_fw_apply(mode, prev, (int)ad_target_ntsc);
    if (s == OG_OK) {
        __atomic_store_n(&ad_cp_maybe_nonzero,
                         (mode != OG_OFF && !og_mode_is_58k(mode)) ? 1u : 0u,
                         __ATOMIC_RELEASE);
        __atomic_store_n(&ad_applied_mode, (uint32_t)mode, __ATOMIC_RELEASE);
    }
    return s;
}

static og_status adapter_save(void *unused, og_mode mode)
{
    (void)unused;
    int slot_idx = current_mr_slot_idx();
    __atomic_store_n(&ad_mr_desired_ff, OG_MR_FF_NONE, __ATOMIC_RELEASE);
    __atomic_store_n(&ad_deferred_ff_only, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&ad_mr_recall_pending, 0u, __ATOMIC_RELEASE);
    /* Only Normal Movie M (slot 0) auto-persists format changes to disk.
     * On Movie MR1/MR2/MR3 (slots 1..3), edits stay temporary in RAM until explicit "Camera Set. Memory" save! */
    if (slot_idx != 0) {
        __atomic_store_n(&ad_saved_mode, (uint32_t)mode, __ATOMIC_RELEASE);
        __atomic_store_n(&ad_saved_loaded, 1u, __ATOMIC_RELEASE);
        return OG_OK;
    }
    og_status s = og_record_save(mode);
    if (s == OG_OK) {
        (void)mr_table_set_entry(0, (uint8_t)mode, OG_MR_FF_NONE);
        __atomic_store_n(&ad_saved_mode, (uint32_t)mode, __ATOMIC_RELEASE);
        __atomic_store_n(&ad_saved_loaded, 1u, __ATOMIC_RELEASE);
    }
    return s;
}

static void init_engine_for_movie(void)
{
    og_movie_observation obs;
    og_mode known = (og_mode)__atomic_load_n(&ad_applied_mode, __ATOMIC_ACQUIRE);
    if (read_raw_observation(&obs, known)) return;
    if (!obs.movie || obs.recording || obs.writer_busy) return;
    if (known != OG_OFF && !r358_ff_active() && carrier_ok_for(&obs, known)) {
        const og_movie_profile *prof = og_movie_profile_for(known);
        if (prof) {
            obs.config.mode = known;
            obs.config.width = prof->width;
            obs.config.height = prof->height;
        }
    } else if (known != OG_OFF) {
        if (read_raw_observation(&obs, OG_OFF)) return;
    }
    volatile og_movie_ops runtime_ops;
    runtime_ops.user = 0;
    runtime_ops.submit = adapter_submit;
    runtime_ops.apply = adapter_apply;
    runtime_ops.save = adapter_save;
    og_movie_ops ops = runtime_ops;
    if (og_movie_switch_init(&adapter_engine, &og_a7m4_values, &ops, &obs) == OG_SWITCH_OK)
        __atomic_store_n(&ad_inited, 1u, __ATOMIC_RELEASE);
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
            } else if (r358_ff_active() || !carrier_ok_for(out, adapter_engine.active.mode)) {
                if (read_raw_observation(out, OG_OFF)) return -1;
                adapter_engine.active = out->config;
            } else if (og_mode_is_35k(adapter_engine.active.mode)) {
                adapter_engine.active.frame_rate = out->config.frame_rate;
                adapter_engine.active.quality = out->config.quality;
            } else if (og_mode_is_legacy_og(adapter_engine.active.mode)) {
                adapter_engine.active.quality = out->config.quality;
            }
            save_current_carrier_state_if_applicable();
        }
    } else if (phase == AD_IDLE && !out->movie &&
               __atomic_load_n(&ad_inited, __ATOMIC_ACQUIRE) &&
               adapter_engine.phase == OG_SWITCH_FAULT) {
        adapter_engine.phase = OG_SWITCH_IDLE;
        adapter_engine.result = OG_SWITCH_OK;
    }
    return 0;
}

static int adapter_resolve(uint32_t raw, og_movie_config *out)
{
    uint32_t alias = raw_to_alias(raw);
    if (!alias) return -1;
    save_current_carrier_state_if_applicable();
    uint32_t w, h;
    ordinary_dimensions(raw, &w, &h);
    int ntsc = is_ntsc_system();
    uint32_t fps, qual;
    if (og_sq_mode_active()) {
        fps = ntsc ? 0u : 1u;
        qual = 0u;
    } else {
        fps = *native_frame_get();
        qual = ntsc ? *native_quality_get() : *native_s4k25_quality_get();
        if (raw == RAW_XAVC_S_4K && !is_ff_alias(alias)) {
            fps = restore_s4k_fps_for(OG_OFF, RAW_XAVC_S_4K, alias, ntsc, fps);
            qual = restore_s4k_quality_for(OG_OFF, RAW_XAVC_S_4K, alias, fps, read_s4k_quality_for_fps(fps));
        }
    }
    *out = (og_movie_config){
        .mode = OG_OFF,
        .format = raw,
        .frame_rate = fps,
        .quality = qual,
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

void og_movie_adapter_on_native_activity(void)
{
    if (__atomic_load_n(&ad_phase, __ATOMIC_ACQUIRE) == AD_IDLE)
        __atomic_store_n(&ad_idle_settle_ticks, AD_AUTO_SETTLE_TICKS, __ATOMIC_RELEASE);
}

/* PRM 0x5a7: 0=ON, 1=OFF. Ignore transient invalid readings during menu changes. */
static int desired_cp_proxy_mode(void)
{
    const volatile uint32_t *pr = native_proxy_get();
    uint32_t recording = pr ? *pr : 2u;
    if (recording == 1u)
        return OG_PROXY_OFF;
    if (recording != 0u)
        return -1;
    const volatile uint32_t *ps = native_proxy_setting_get();
    /* PRM 0x5a9 / convert2proxyParams: 16M=0, 9M=1 or 4, 6M=2. */
    switch (ps ? *ps : 3u) {
    case 0u: case 1u: case 4u: return OG_PROXY_1080P;
    case 2u: return OG_PROXY_720P;
    default: return -1;
    }
}

typedef struct { uint32_t id, type, dir, index; } proxy_pin;
typedef struct { const proxy_pin *src; uint32_t connected; const proxy_pin *dst; } proxy_route;
typedef struct {
    uint16_t group, op, bytes, version;
    uint32_t type, dir, index, id, result, reserved;
} proxy_reply;
extern const volatile proxy_route native_pin_routes[50];
extern int previous_proxy_disconnect_reply(proxy_reply *, uint32_t, uint32_t);
extern int previous_proxy_connect(const proxy_pin *, const proxy_pin *, uint32_t);
extern int previous_proxy_connect_alt(const proxy_pin *, const proxy_pin *, uint32_t);

static uint32_t proxy_pin_bit(const proxy_pin *pin)
{
    if (!pin || pin->type != 0u || pin->dir != 2u) return 0u;
    if (pin->id == 0x905a0048u && pin->index == 1u) return 1u; /* VE YC_OUT(1) */
    if (pin->id == 0x827e073fu && pin->index == 3u) return 2u; /* VDT YC_OUT(3) */
    return 0u;
}

/* Upper bits identify the graph lifetime. Never combine late replies with a new graph. */
static void cancel_proxy_off(void)
{
    uint32_t old = __atomic_load_n(&ad_proxy_disconnects, __ATOMIC_ACQUIRE);
    while (!__atomic_compare_exchange_n(&ad_proxy_disconnects, &old, (old | 3u) + 1u,
                                         0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {}
}

int port_proxy_connect(const proxy_pin *src, const proxy_pin *dst, uint32_t reply_id)
{
    if (proxy_pin_bit(src)) cancel_proxy_off();
    return previous_proxy_connect(src, dst, reply_id);
}

int port_proxy_connect_alt(const proxy_pin *src, const proxy_pin *dst, uint32_t reply_id)
{
    if (proxy_pin_bit(src)) cancel_proxy_off();
    return previous_proxy_connect_alt(src, dst, reply_id);
}

/* Observe the transport and the raw business result before 0x35d9280 masks errors.
 * No CP calls on the route manager thread. */
int proxy_observe_disconnect(proxy_reply *rep, uint32_t n, uint32_t reply_id, const proxy_pin *src)
{
    uint32_t old = __atomic_load_n(&ad_proxy_disconnects, __ATOMIC_ACQUIRE);
    uint32_t bit = proxy_pin_bit(src);
    int rc = previous_proxy_disconnect_reply(rep, n, reply_id);
    if (!bit) return rc;
    int ok = !rc && n == sizeof(*rep) && rep->group == 0x1000 && rep->op == 0x8002 &&
             rep->bytes == n && rep->version == 2 && !rep->result && rep->id == src->id &&
             rep->type == src->type && rep->dir == src->dir && rep->index == src->index;
    uint32_t epoch = old & ~3u;
    while ((old & ~3u) == epoch &&
           !__atomic_compare_exchange_n(&ad_proxy_disconnects, &old, ok ? old | bit : old & ~bit,
                                        0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {}
    return rc;
}

static int proxy_routes_idle(void)
{
    uint32_t found = 0;
    for (unsigned i = 0; i < 50; ++i) {
        uint32_t bit = proxy_pin_bit(native_pin_routes[i].src);
        if (bit && native_pin_routes[i].connected != 0u) return 0;
        found |= bit;
    }
    return found == 3u;
}

static int proxy_routes_down(void)
{
    uint32_t state = __atomic_load_n(&ad_proxy_disconnects, __ATOMIC_ACQUIRE);
    if ((state & 3u) != 3u) return 0;
    return proxy_routes_idle() && state == __atomic_load_n(&ad_proxy_disconnects, __ATOMIC_ACQUIRE);
}

static void invalidate_proxy(void)
{
    cancel_proxy_off();
    __atomic_add_fetch(&ad_proxy_epoch, 1u, __ATOMIC_ACQ_REL);
    __atomic_store_n(&ad_proxy_confirmed, 0u, __ATOMIC_RELEASE);
}

static void sync_cp_proxy_mode(int rebuilding)
{
    if (__atomic_load_n(&ad_rec_active, __ATOMIC_ACQUIRE) ||
        __atomic_load_n(&ad_writer_busy, __ATOMIC_ACQUIRE) || !og_live_movie_active()) {
        invalidate_proxy();
        return;
    }
    int want = desired_cp_proxy_mode();
    if (want < 0) {
        invalidate_proxy();
        return;
    }
    if (want != OG_PROXY_OFF) cancel_proxy_off();
    if (rebuilding) {
        __atomic_add_fetch(&ad_proxy_epoch, 1u, __ATOMIC_ACQ_REL);
        __atomic_store_n(&ad_proxy_confirmed, 0u, __ATOMIC_RELEASE);
        if (want != OG_PROXY_OFF) __atomic_store_n(&ad_proxy_requested, 0u, __ATOMIC_RELEASE);
    }
    if (__atomic_exchange_n(&ad_proxy_sync_busy, 1u, __ATOMIC_ACQUIRE)) return;
    uint32_t epoch = __atomic_load_n(&ad_proxy_epoch, __ATOMIC_ACQUIRE);
    uint32_t target = (uint32_t)want + 1u;
    uint32_t requested = __atomic_load_n(&ad_proxy_requested, __ATOMIC_ACQUIRE);
    /* Main 6.10: On graph rebuild (before_cp_format after Photo/Playback/MR), allow SET_PROXY(OFF)
     * whenever all proxy pins are already disconnected (proxy_routes_idle), preventing CP 0x117194
     * from staying permanently stuck ON after disabling Proxy outside Live Movie. */
    if (want == OG_PROXY_OFF && requested != target &&
        !(rebuilding ? proxy_routes_idle() : proxy_routes_down()))
        goto done;
    uint64_t now = r359_monotonic_ms();
    if (requested == target) {
        if (rebuilding || !r358_ff_active()) goto done;
        uint32_t confirmed = __atomic_load_n(&ad_proxy_confirmed, __ATOMIC_ACQUIRE);
        uint32_t interval = confirmed == target ? AD_PROXY_RECHECK_MS : AD_PROXY_POLL_MS;
        if (now >= ad_proxy_checked_ms && now - ad_proxy_checked_ms < interval) goto done;
        ad_proxy_checked_ms = now;
        int observed = og_fw_cp_get_proxy();
        if (epoch != __atomic_load_n(&ad_proxy_epoch, __ATOMIC_ACQUIRE)) goto done;
        __atomic_store_n(&ad_proxy_confirmed, observed == want ? target : 0u, __ATOMIC_RELEASE);
        if (observed == want) {
            ad_proxy_misses = 0u;
            goto done;
        }
        /* An old size gets an immediate correction. Missing frames may retry ON
         * after ten spaced polls, but never authorize an OFF request. */
        if (observed < 0 && (want == OG_PROXY_OFF || ++ad_proxy_misses < 10u)) goto done;
        if (want == OG_PROXY_OFF && !proxy_routes_down()) goto done;
    }
    if (epoch != __atomic_load_n(&ad_proxy_epoch, __ATOMIC_ACQUIRE) || desired_cp_proxy_mode() != want) goto done;
    __atomic_store_n(&ad_proxy_confirmed, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&ad_proxy_requested, 0u, __ATOMIC_RELEASE);
    if (og_fw_cp_set_proxy(want) == OG_OK && epoch == __atomic_load_n(&ad_proxy_epoch, __ATOMIC_ACQUIRE)) {
        __atomic_store_n(&ad_proxy_requested, target, __ATOMIC_RELEASE);
        ad_proxy_checked_ms = now;
        ad_proxy_misses = 0u;
    }
done:
    __atomic_store_n(&ad_proxy_sync_busy, 0u, __ATOMIC_RELEASE);
}

static uint32_t ad_cp_power_sleeping;

void og_cp_power_suspend(void)
{
    __atomic_store_n(&ad_cp_power_sleeping, 1u, __ATOMIC_RELEASE);
    __atomic_store_n(&ad_mismatch_ticks, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&ad_sq_legacy_retire_ticks, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&ad_csnd_cold_init_ticks, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&ad_csnd_cold_init_retries, 0u, __ATOMIC_RELEASE);
    ap_pblut_on_power_on();
    ap_lut_invalidate_dmm_cache();
    ap_dcal_on_power_on();
    ap_hsb_on_power_on();
    ap_cdng_on_power_on();
}

void og_cp_power_ready(void)
{
    __atomic_store_n(&ad_cp_power_sleeping, 0u, __ATOMIC_RELEASE);
    ap_dcal_on_cp_ready();
    ap_hsb_on_cp_ready();
    ap_cdng_on_cp_ready();
    ap_rp_on_power_ready();
    /* Defer CSND cold-boot check until ~3.0 s after CP ready (well past EV CamReady @ 8.5 s) */
    if (__atomic_load_n((const volatile uint32_t *)(csnd_ap_state_sym + 0x1cu), __ATOMIC_ACQUIRE) == 0u) {
        __atomic_store_n(&ad_csnd_cold_init_retries, 4u, __ATOMIC_RELEASE);
        __atomic_store_n(&ad_csnd_cold_init_ticks, 150u, __ATOMIC_RELEASE);
    }
}

void og_cp_sync_reply_observed(void)
{
    if (__atomic_load_n(&ad_cp_power_sleeping, __ATOMIC_ACQUIRE))
        return;
    ap_dcal_on_cp_alive();
    ap_hsb_on_cp_alive();
    ap_cdng_on_cp_alive();
}

void og_movie_adapter_on_power_on(void)
{
    /* Main 6.47: Shooting-screen creation hooks (0x1ddab68 / 0x1e56b2c) fire on EVERY Menu->LiveView
     * exit and Photo/Movie switch while CP remains awake. Do NOT wipe dcal/hsb/cdng cp_ready here
     * (which starved DCAL SD import & HSB in Photo Mode/Playback where Movie CMD 0x4000 never fires);
     * true STR suspend/resume is handled by og_cp_power_suspend() / og_cp_power_ready() via
     * sequence_power_off::run (0x34b84dc) and sequence_boot/power_on/power_off_cancel! */
    __atomic_store_n(&ad_csnd_need_cp_wake, 1u, __ATOMIC_RELEASE);
    __atomic_fetch_add(&ad_csnd_wake_seq, 1u, __ATOMIC_RELEASE);
    ap_csnd_wake_worker();
    invalidate_proxy();
    __atomic_store_n(&ad_proxy_og_caution_active, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&ad_proxy_requested, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&ad_last_cp_size, 0u, __ATOMIC_RELEASE);
    ap_lut_invalidate_dmm_cache();
    int live_movie = og_live_movie_active();
    if (!live_movie) {
        if (__atomic_load_n(&ad_phase, __ATOMIC_ACQUIRE) == AD_IDLE)
            reset_engine_to_idle_sync();
        __atomic_store_n(&ad_preapply_lcd_refresh_stage, 0u, __ATOMIC_RELEASE);
        __atomic_store_n(&ad_preapply_lcd_refresh_ticks, 0u, __ATOMIC_RELEASE);
        __atomic_store_n(&ad_post_unblank_lcd_refresh_ticks, 0u, __ATOMIC_RELEASE);
        if (__atomic_load_n(&ad_vdf_blank_active, __ATOMIC_ACQUIRE)) {
            __atomic_store_n(&ad_vdf_blank_need_refresh, 0u, __ATOMIC_RELEASE);
            vdf_blank_unblank();
        }
    } else if (!__atomic_load_n(&ad_vdf_blank_active, __ATOMIC_ACQUIRE) &&
               !__atomic_load_n(&ad_mpr_standby, __ATOMIC_ACQUIRE) &&
               __atomic_load_n(&ad_phase, __ATOMIC_ACQUIRE) == AD_IDLE) {
        /* Shooting-screen creation hooks (0x1ddab68 / 0x1e56b2c) invoke port_power_on() on every
         * Menu -> Live View exit as well as STR wake. Preserve active VDF blank, pending layout
         * refresh, and pre-apply/post-unblank timers during live Movie switches/settle; only clear
         * stale post-unblank timer on true STR wake before MPR standby enters. */
        __atomic_store_n(&ad_post_unblank_lcd_refresh_ticks, 0u, __ATOMIC_RELEASE);
    }
    __atomic_store_n(&ad_need_cp_verify, 1u, __ATOMIC_RELEASE);
    og_mode applied = (og_mode)__atomic_load_n(&ad_applied_mode, __ATOMIC_ACQUIRE);
    if (applied != OG_OFF && !r358_ff_active()) {
        int ntsc = is_ntsc_system();
        if (!og_movie_dial_active()) {
            /* Main 6.07/6.09: During Photo Direct Rec stop, Sony reverts exposure_mode to Still
             * ~1.06 s BEFORE mpr_exit (0x1031), causing read_raw_observation() to clear ad_mpr_standby
             * before on_power_on() runs ~688 ms before mpr_exit and ~1.40 s before cp_format_send!
             * Also gate on ad_mpr_entered (cleared ONLY in on_exit_rec 0x1031) so CP OG->OFF is
             * strictly deferred to before_cp_format() after 0x1031 + Photo 0x5020 are active! */
            if (__atomic_load_n(&ad_rec_active, __ATOMIC_ACQUIRE) ||
                __atomic_load_n(&ad_writer_busy, __ATOMIC_ACQUIRE) ||
                __atomic_load_n(&ad_mpr_standby, __ATOMIC_ACQUIRE) ||
                __atomic_load_n(&ad_mpr_entered, __ATOMIC_ACQUIRE)) {
                __atomic_store_n(&ad_stale_fw_clear, 1u, __ATOMIC_RELEASE);
                __atomic_store_n(&ad_cp_maybe_nonzero, 1u, __ATOMIC_RELEASE);
            } else {
                if (og_fw_apply(OG_OFF, applied, ntsc) == OG_OK) {
                    __atomic_store_n(&ad_stale_fw_clear, 0u, __ATOMIC_RELEASE);
                    __atomic_store_n(&ad_cp_maybe_nonzero, 0u, __ATOMIC_RELEASE);
                } else {
                    (void)og_fw_mpr_set_mode(OG_OFF, ntsc);
                    __atomic_store_n(&ad_stale_fw_clear, 1u, __ATOMIC_RELEASE);
                    __atomic_store_n(&ad_cp_maybe_nonzero, 1u, __ATOMIC_RELEASE);
                }
                __atomic_store_n(&ad_applied_mode, (uint32_t)OG_OFF, __ATOMIC_RELEASE);
                __atomic_store_n(&og_35k_size_advanced, 0u, __ATOMIC_RELEASE);
            }
        } else {
            __atomic_store_n(&ad_stale_fw_clear, 0u, __ATOMIC_RELEASE);
            if (og_sq_mode_allowed((uint32_t)applied))
                (void)og_fw_mpr_set_mode(applied, ntsc);
        }
    } else {
        __atomic_store_n(&ad_stale_fw_clear, 0u, __ATOMIC_RELEASE);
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
        if (phase == AD_WAIT_HD_SETTLE || phase == AD_WAIT_TARGET_SETTLE) {
            ad_deadline_ticks = AD_DEADLINE_TICKS;
            __atomic_store_n(&ad_phase,
                             phase == AD_WAIT_HD_SETTLE ? AD_WAIT_HD_SEQ : AD_WAIT_TARGET_SEQ,
                             __ATOMIC_RELEASE);
        }
    }
}

void og_movie_adapter_on_seq_return(uint64_t token)
{
    (void)token;
    uint32_t phase = __atomic_load_n(&ad_phase, __ATOMIC_ACQUIRE);
    if (phase == AD_IDLE) {
        __atomic_store_n(&ad_idle_settle_ticks, AD_AUTO_SETTLE_TICKS, __ATOMIC_RELEASE);
    } else if (phase == AD_WAIT_HD_SEQ || phase == AD_WAIT_TARGET_SEQ) {
        uint32_t done = __atomic_add_fetch(&ad_seq_returned, 1u, __ATOMIC_ACQ_REL);
        if (done >= __atomic_load_n(&ad_seq_assigned, __ATOMIC_ACQUIRE)) {
            ad_settle_ticks = 2u;
            __atomic_store_n(&ad_phase,
                             phase == AD_WAIT_HD_SEQ ? AD_WAIT_HD_SETTLE : AD_WAIT_TARGET_SETTLE,
                             __ATOMIC_RELEASE);
        }
    }
}

void og_movie_adapter_on_enter_rec(int32_t result)
{
    __atomic_store_n(&ad_mpr_standby, result == 0 ? 1u : 0u, __ATOMIC_RELEASE);
    if (result == 0) {
        __atomic_store_n(&ad_mpr_entered, 1u, __ATOMIC_RELEASE);
        if (__atomic_load_n(&ad_preapply_lcd_refresh_stage, __ATOMIC_ACQUIRE) == 2u)
            __atomic_store_n(&ad_preapply_lcd_refresh_ticks, AD_PREAPPLY_LCD_REFRESH_EARLY_TICKS, __ATOMIC_RELEASE);
    }
    if (result == 0 && __atomic_load_n(&ad_vdf_blank_active, __ATOMIC_ACQUIRE))
        __atomic_store_n(&ad_vdf_blank_enter_seen, 1u, __ATOMIC_RELEASE);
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
    invalidate_proxy();
    __atomic_store_n(&ad_mpr_standby, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&ad_mpr_entered, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&ad_last_cp_size, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&ad_preapply_lcd_refresh_stage, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&ad_preapply_lcd_refresh_ticks, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&ad_need_cp_verify, 1u, __ATOMIC_RELEASE);
    if (__atomic_load_n(&ad_phase, __ATOMIC_ACQUIRE) == AD_IDLE)
        __atomic_store_n(&ad_idle_settle_ticks, AD_AUTO_SETTLE_TICKS, __ATOMIC_RELEASE);
}

/* Called from port_cp_movie_format() BEFORE forwarding Sony's CP_FMT_SEND (CMD 0x4000).
 * On STR wake, cold boot, Photo->Movie, or Playback->Movie return, pre-applies the active slot's
 * saved OG/3.5K mode (1..6, both S and HS) directly into MPR+CP BEFORE CP processes CMD 0x4000,
 * eliminating the visible ~0.7s second park-and-reload bounce completely! */
int og_movie_adapter_before_cp_format(uint8_t size, uint8_t sysfr)
{
    sync_cp_proxy_mode(1);
    int in_sq = og_sq_mode_active();
    uint32_t app_pre = __atomic_load_n(&ad_applied_mode, __ATOMIC_ACQUIRE);
    /* v6.82 R3 C3 (#321 1A/1C): Snapshot pre-clamp PRM 0x055c BEFORE og_sq_enter_policy(1u, app_pre)
     * because Sony already sent synchronous CMD 0x409d(stale crank) before before_cp_format,
     * while sq_stock_cap_fps_commit mutates AP RAM immediately and only enqueues async CMD 0x409d! */
    uint32_t cf_pre = in_sq ? sq_cap_fps_read() : 0u;
    int pre_bad = (in_sq && app_pre != (uint32_t)OG_OFF &&
                   !sq_cap_fps_val_ok(cf_pre, (og_mode)app_pre)) ? 1 : 0;
    if (in_sq)
        og_sq_enter_policy(1u, app_pre);
    if (!og_movie_dial_active()) {
        /* Main 7.28 / 6.06 / v6.82:
         * - In Timelapse (or standalone S&Q): retire live CP/MPR & suspend FF via #262 seam.
         * - In Still Photo: gate retirement on !ad_mpr_standby && !ad_mpr_entered. */
        if (!__atomic_load_n(&ad_rec_active, __ATOMIC_ACQUIRE) &&
            !__atomic_load_n(&ad_writer_busy, __ATOMIC_ACQUIRE) &&
            (in_sq ||
             (!__atomic_load_n(&ad_mpr_standby, __ATOMIC_ACQUIRE) &&
              !__atomic_load_n(&ad_mpr_entered, __ATOMIC_ACQUIRE)))) {
            if (__atomic_load_n(&ad_applied_mode, __ATOMIC_ACQUIRE) != (uint32_t)OG_OFF) {
                if (in_sq && size != CP_SIZE_HD)
                    prepare_legacy_og_retire_hd_park(1);
                (void)retire_applied_og_mode(0, 1);
            } else {
                clear_stale_fw_if_needed();
            }
        }
        return 0;
    }
    if (app_pre != (uint32_t)OG_OFF && (!og_sq_mode_allowed(app_pre) || pre_bad)) {
        if (size != CP_SIZE_HD)
            prepare_legacy_og_retire_hd_park(1);
        (void)retire_applied_og_mode(0, 1);
    }
    if (__atomic_load_n(&ad_phase, __ATOMIC_ACQUIRE) != AD_IDLE)
        return 0;
    if (__atomic_load_n(&ad_mr_loading, __ATOMIC_ACQUIRE) != 0u)
        return 0;
    if (!__atomic_load_n(&ad_need_cp_verify, __ATOMIC_ACQUIRE) &&
        !__atomic_load_n(&ad_stale_fw_clear, __ATOMIC_ACQUIRE))
        return 0;
    const volatile uint32_t *dial = native_mode();
    if (!dial || *dial != OG_DIAL_MOVIE)
        return 0;

    /* Main 6.17 R2: If user switched from Movie OG/3.5K -> Photo/Playback -> 4KFF (or Stock) and
     * R334 already armed r358_ff_active() BEFORE before_cp_format(), we MUST still clear stale
     * CP/MPR OG/3.5K state back to OG_OFF BEFORE returning early for 4KFF! */
    if (r358_ff_active() || cdng_direct_rec_shadow_blocked()) {
        clear_stale_fw_if_needed();
        return 0;
    }

    og_mode want = ensure_saved_mode();
    if (want == OG_OFF || !og_sq_mode_allowed((uint32_t)want)) {
        /* Main 6.17 / v6.82: Clear stale CP/MPR OG/3.5K state when switching to Stock/4KFF or
         * entering True S&Q from Legacy OG / 5.8K (leaving open_gate.dat untouched). */
        clear_stale_fw_if_needed();
        return 0;
    }

    og_movie_observation obs;
    if (read_raw_observation(&obs, want) != 0)
        return 0;
    if (!obs.movie || obs.recording || obs.writer_busy || !carrier_ok_for(&obs, want))
        return 0;

    if (og_mode_is_legacy_og(want)) {
        uint8_t exp_sysfr = obs.ntsc ? (uint8_t)CP_SYSFR_24P : (uint8_t)CP_SYSFR_25P;
        if (size != (uint8_t)CP_SIZE_4K || sysfr != exp_sysfr)
            return 0;
    } else if (og_mode_is_35k_og(want) || og_mode_is_58k(want)) {
        if (size != (uint8_t)CP_SIZE_4K)
            return 0;
    } else if (og_mode_is_35k_hd(want)) {
        if (size != (uint8_t)CP_SIZE_HD)
            return 0;
    } else {
        return 0;
    }

    if (in_sq) {
        int want_cur_bad = !sq_cap_fps_val_ok(sq_cap_fps_read(), want);
        int want_bad = (!sq_cap_fps_val_ok(cf_pre, want) || want_cur_bad) ? 1 : 0;
        if ((uint32_t)want != app_pre || want_cur_bad)
            og_sq_enter_policy(1u, (uint32_t)want);
        if (pre_bad || want_bad) {
            clear_stale_fw_if_needed();
            __atomic_store_n(&ad_mr_desired_ff, OG_MR_FF_NONE, __ATOMIC_RELEASE);
            __atomic_store_n(&ad_deferred_ff_only, 0u, __ATOMIC_RELEASE);
            __atomic_store_n(&ad_need_cp_verify, 1u, __ATOMIC_RELEASE);
            __atomic_store_n(&ad_mr_recall_pending, 1u, __ATOMIC_RELEASE);
            return 0;
        }
    }

    og_mode prev = (og_mode)__atomic_load_n(&ad_applied_mode, __ATOMIC_ACQUIRE);
    if (og_fw_apply(want, prev, obs.ntsc) != OG_OK)
        return 0;

    __atomic_store_n(&ad_cp_maybe_nonzero, og_mode_is_58k(want) ? 0u : 1u, __ATOMIC_RELEASE);
    __atomic_store_n(&ad_applied_mode, (uint32_t)want, __ATOMIC_RELEASE);
    __atomic_store_n(&ad_stale_fw_clear, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&ad_need_cp_verify, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&ad_mr_desired_ff, OG_MR_FF_NONE, __ATOMIC_RELEASE);
    __atomic_store_n(&ad_deferred_ff_only, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&ad_mr_recall_pending, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&ad_auto_faulted, 0u, __ATOMIC_RELEASE);
    /* Main 6.09: Pre-applied 3:2 OG on cold boot / STR wake skips finish_switch_cycle(), so Sony's
     * boot VDF 0x014b layout can race ahead of CP's 3:2 pipe and leave Rear LCD stretched vertically.
     * Arm a 2-stage zero-blink post-0x1030 LCD VDF refresh (+150 ms & +600 ms) to assert 3:2 geometry. */
    if (og_mode_is_og32(want)) {
        __atomic_store_n(&ad_preapply_lcd_refresh_stage, 2u, __ATOMIC_RELEASE);
        __atomic_store_n(&ad_preapply_lcd_refresh_ticks,
                         __atomic_load_n(&ad_mpr_standby, __ATOMIC_ACQUIRE)
                             ? AD_PREAPPLY_LCD_REFRESH_EARLY_TICKS
                             : 0u,
                         __ATOMIC_RELEASE);
    } else {
        __atomic_store_n(&ad_preapply_lcd_refresh_stage, 0u, __ATOMIC_RELEASE);
        __atomic_store_n(&ad_preapply_lcd_refresh_ticks, 0u, __ATOMIC_RELEASE);
    }
    ad_context_id++;
    return 1;
}

void og_movie_adapter_on_cp_reply(uint8_t size, uint8_t sysfr, uint32_t reply_code)
{
    __atomic_store_n(&ad_cp_tx_ok, (reply_code == CP_REPLY_OK) ? 1u : 0u, __ATOMIC_RELEASE);
    __atomic_add_fetch(&ad_cp_tx_seq, 1u, __ATOMIC_ACQ_REL);
    if (reply_code == CP_REPLY_OK) {
        __atomic_store_n(&ad_last_cp_size, (uint32_t)size, __ATOMIC_RELEASE);
        og_cp_power_ready();
        csnd_try_eager_cold_boot_start();
        if (__atomic_exchange_n(&ad_csnd_need_cp_wake, 0u, __ATOMIC_ACQ_REL)) {
            __atomic_fetch_add(&ad_csnd_wake_seq, 1u, __ATOMIC_RELEASE);
            ap_csnd_wake_worker();
        }
    }
    if (__atomic_load_n(&ad_vdf_blank_active, __ATOMIC_ACQUIRE))
        __atomic_store_n(&ad_vdf_blank_cp_done, 1u, __ATOMIC_RELEASE);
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
    if (recording || writer_busy) invalidate_proxy();
}

static void set_switch_faulted(uint32_t fault)
{
    __atomic_store_n(&ad_auto_faulted, fault, __ATOMIC_RELEASE);
    if (fault) {
        __atomic_store_n(&ad_mr_recall_pending, 0u, __ATOMIC_RELEASE);
        __atomic_store_n(&ad_deferred_ff_only, 0u, __ATOMIC_RELEASE);
    }
}

static void fail_current_switch(int native_err)
{
    if (__atomic_load_n(&ad_vdf_blank_active, __ATOMIC_ACQUIRE) &&
        __atomic_load_n(&ad_vdf_blank_menu_mode, __ATOMIC_ACQUIRE))
        vdf_blank_unblank();
    set_switch_faulted(1u);
    __atomic_store_n(&ad_idle_settle_ticks, AD_AUTO_SETTLE_TICKS, __ATOMIC_RELEASE);
    if (ad_direct_reconcile) {
        ad_direct_reconcile = 0u;
        __atomic_store_n(&ad_phase, AD_IDLE, __ATOMIC_RELEASE);
        reset_engine_to_idle_sync();
        return;
    }
    og_movie_observation obs;
    if (read_raw_observation(&obs, ad_target_cfg.mode)) {
        __atomic_store_n(&ad_phase, AD_IDLE, __ATOMIC_RELEASE);
        reset_engine_to_idle_sync();
        return;
    }
    __atomic_store_n(&ad_phase, AD_IDLE, __ATOMIC_RELEASE);
    (void)og_movie_complete(&adapter_engine, ad_req_id, native_err, &obs);
    if (__atomic_load_n(&ad_phase, __ATOMIC_ACQUIRE) == AD_IDLE)
        reset_engine_to_idle_sync();
    notify_file_format_ui();
}

static int fw_mode_matches(og_mode expected)
{
    uint32_t wire = og_mode_is_58k(expected) ? (uint32_t)OG_OFF : (uint32_t)expected;
    uint32_t cp_mode = 0u, mpr_mode = 0u;
    if (og_fw_cp_get_mode(&cp_mode) != 0)
        return -1;
    if (og_fw_mpr_get_mode(&mpr_mode) != 0)
        return -1;
    return (cp_mode == wire && mpr_mode == wire) ? 1 : 0;
}

static void sync_slot0_ff_state(void)
{
    if (!og_live_movie_active() || og_sq_ff_parked())
        return;
    if (current_mr_slot_idx() != 0)
        return;
    if (__atomic_load_n(&ad_applied_mode, __ATOMIC_ACQUIRE) != (uint32_t)OG_OFF)
        return;

    uint8_t ff_now;
    if (r358_ff_applied()) {
        const volatile uint32_t *fmt_p = native_format_get();
        ff_now = (fmt_p && *fmt_p == RAW_XAVC_HS_4K) ? OG_MR_FF_HS4K : OG_MR_FF_S4K;
    } else if (!r358_ff_active() && !og_r359_ff_wanted()) {
        ff_now = OG_MR_FF_NONE;
    } else {
        return;
    }

    og_mr_entry cur = mr_table_get_entry(0);
    if (cur.ff_mode != ff_now || (ff_now != OG_MR_FF_NONE && cur.og_mode != (uint8_t)OG_OFF)) {
        (void)mr_table_set_entry(0, (uint8_t)OG_OFF, ff_now);
        if (ff_now != OG_MR_FF_NONE) {
            __atomic_store_n(&ad_saved_mode, (uint32_t)OG_OFF, __ATOMIC_RELEASE);
            __atomic_store_n(&ad_saved_loaded, 1u, __ATOMIC_RELEASE);
        }
    }
}

static void maybe_auto_reconcile_idle(void)
{
    if (__atomic_load_n(&ad_mr_loading, __ATOMIC_ACQUIRE) ||
        __atomic_load_n(&ad_phase, __ATOMIC_ACQUIRE) != AD_IDLE)
        return;
    /* H2 fix: Never leave adapter_engine.phase wedged in WAITING/APPLIED/FAULT when ad_phase==AD_IDLE
     * (e.g., outside Movie dial in Photo/Timelapse, in MR 4KFF, or after a faulted switch). */
    reset_engine_to_idle_sync();
    int in_sq = og_sq_mode_active();
    uint32_t app_sq = __atomic_load_n(&ad_applied_mode, __ATOMIC_ACQUIRE);
    int is_leg_sq = ((app_sq - 1u) < 2u);
    if (!in_sq || !is_leg_sq)
        __atomic_store_n(&ad_sq_legacy_retire_ticks, 0u, __ATOMIC_RELEASE);
    if (in_sq) {
        if (!__atomic_load_n(&ad_rec_active, __ATOMIC_ACQUIRE) &&
            !__atomic_load_n(&ad_writer_busy, __ATOMIC_ACQUIRE)) {
            if (app_sq != (uint32_t)OG_OFF && !og_sq_mode_allowed(app_sq)) {
                if (is_leg_sq) {
                    /* v6.15 (#1148/#1150): Debounce Legacy OG S&Q retirement >= 200 ms across Sony's
                     * 130-160 ms pre-MR window so port_og_mr_cp_pre / port_35k_set_setting_load /
                     * before_cp_format own HD park; if none arrives, idle fallback still HD-parks! */
                    uint32_t st = __atomic_add_fetch(&ad_sq_legacy_retire_ticks, 1u, __ATOMIC_ACQ_REL);
                    if (st < AD_PRE_MR_DEBOUNCE_TICKS)
                        return;
                    __atomic_store_n(&ad_sq_legacy_retire_ticks, 0u, __ATOMIC_RELEASE);
                    prepare_legacy_og_retire_hd_park(1);
                    if (ad_vdf_blank_active)
                        ad_vdf_blank_cp_done = 1u;
                }
                (void)retire_applied_og_mode(0, 1);
                if (__atomic_load_n(&ad_inited, __ATOMIC_ACQUIRE) &&
                    adapter_engine.phase == OG_SWITCH_IDLE &&
                    adapter_engine.active.mode != OG_OFF) {
                    og_movie_observation obs;
                    if (read_raw_observation(&obs, OG_OFF) == 0)
                        adapter_engine.active = obs.config;
                }
            }
            og_sq_enter_policy(2u, 0u);
        }
        if (!og_movie_dial_active())
            return;
    }
    if (__atomic_load_n(&ad_mr_recall_pending, __ATOMIC_ACQUIRE) &&
        __atomic_load_n(&ad_mr_desired_ff, __ATOMIC_ACQUIRE) != OG_MR_FF_NONE) {
        if (r358_ff_applied() || r358_ff_failed()) {
            __atomic_store_n(&ad_mr_recall_pending, 0u, __ATOMIC_RELEASE);
            __atomic_store_n(&ad_deferred_ff_only, 0u, __ATOMIC_RELEASE);
            return;
        }
        /* Main 6.09 R5 + 6.05 Direct-Rec fix + v6.82 S&Q 1..30fps: Keep deferred 4KFF recall armed
         * outside Movie/S&Q(50/60fps) Live View! */
        if (!og_live_movie_active() || og_sq_ff_parked())
            return;
        uint32_t settle = __atomic_load_n(&ad_idle_settle_ticks, __ATOMIC_ACQUIRE);
        if (settle) {
            __atomic_store_n(&ad_idle_settle_ticks, settle - 1u, __ATOMIC_RELEASE);
        } else if (!r358_ff_active() && __atomic_load_n(&ad_mpr_standby, __ATOMIC_ACQUIRE) &&
                   !__atomic_load_n(&ad_mr_ff_kicked, __ATOMIC_ACQUIRE)) {
            /* Active FF recall kick: if Sony's es_flush did not trigger r326_flush after MR standby
             * settled, directly commit the target FF alias on the loaded 4K 60/50p carrier. */
            uint32_t want_ff = __atomic_load_n(&ad_mr_desired_ff, __ATOMIC_ACQUIRE);
            const volatile uint32_t *dial = native_mode();
            const volatile uint32_t *fmt_p = native_format_get();
            const volatile uint32_t *fps_p = (want_ff == OG_MR_FF_HS4K) ? native_hs_frame_get() : native_frame_get();
            uint32_t exp_fmt = (want_ff == OG_MR_FF_HS4K) ? RAW_XAVC_HS_4K : RAW_XAVC_S_4K;
            if (dial && *dial == OG_DIAL_MOVIE && fmt_p && *fmt_p == exp_fmt &&
                !og_manual_apsc_crop_active() &&
                (og_sq_mode_active() || (fps_p && *fps_p <= 1u))) {
                uint32_t ff_alias = (want_ff == OG_MR_FF_HS4K) ? ALIAS_FF_HS4K : ALIAS_FF_S4K;
                if (og_r358_commit_ff(ff_alias) == 0)
                    __atomic_store_n(&ad_mr_ff_kicked, 1u, __ATOMIC_RELEASE);
            } else {
                __atomic_store_n(&ad_mr_recall_pending, 0u, __ATOMIC_RELEASE);
                return;
            }
        }
        uint32_t wait = __atomic_load_n(&ad_mr_ff_wait_ticks, __ATOMIC_ACQUIRE);
        if (wait) {
            __atomic_store_n(&ad_mr_ff_wait_ticks, wait - 1u, __ATOMIC_RELEASE);
            return;
        }
        __atomic_store_n(&ad_mr_recall_pending, 0u, __ATOMIC_RELEASE);
        __atomic_store_n(&ad_deferred_ff_only, 0u, __ATOMIC_RELEASE);
        return;
    }
    uint32_t settle = __atomic_load_n(&ad_idle_settle_ticks, __ATOMIC_ACQUIRE);
    if (settle) {
        __atomic_store_n(&ad_idle_settle_ticks, settle - 1u, __ATOMIC_RELEASE);
        return;
    }
    if (!__atomic_load_n(&ad_mpr_standby, __ATOMIC_ACQUIRE))
        return;
    const volatile uint32_t *dial_idle = native_mode();
    if (!dial_idle || *dial_idle != OG_DIAL_MOVIE)
        return;
    if (!__atomic_load_n(&ad_mr_recall_pending, __ATOMIC_ACQUIRE))
        sync_slot0_ff_state();
    if (__atomic_load_n(&ad_auto_faulted, __ATOMIC_ACQUIRE))
        return;
    if (r358_ff_active() || cdng_direct_rec_shadow_blocked())
        return;

    og_movie_observation obs;
    if (adapter_observe(&obs)) return;
    if (!obs.movie || obs.recording || obs.writer_busy || adapter_engine.phase != OG_SWITCH_IDLE)
        return;

    og_mode saved = ensure_saved_mode();
    og_mode applied = (og_mode)__atomic_load_n(&ad_applied_mode, __ATOMIC_ACQUIRE);
    og_mode check_mode = (applied != OG_OFF) ? applied : saved;
    og_movie_observation check_obs = obs;
    if (check_mode != OG_OFF && check_mode != obs.config.mode)
        (void)read_raw_observation(&check_obs, check_mode);
    int carrier_ok = (check_mode != OG_OFF) ? carrier_ok_for(&check_obs, check_mode) : 0;

    if (applied == OG_OFF || carrier_ok)
        __atomic_store_n(&ad_mismatch_ticks, 0u, __ATOMIC_RELEASE);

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
                (void)read_raw_observation(&obs, OG_OFF);
                adapter_engine.active = obs.config;
            }
        }
    }

    if (saved != OG_OFF && !og_sq_mode_allowed((uint32_t)saved)) {
        __atomic_store_n(&ad_mr_recall_pending, 0u, __ATOMIC_RELEASE);
        return;
    }

    if (saved != OG_OFF && og_sq_mode_active() && !sq_cap_fps_val_ok(sq_cap_fps_read(), saved)) {
        og_sq_enter_policy(2u, (uint32_t)saved);
        return;
    }

    if (saved != OG_OFF && applied == OG_OFF) {
        if (carrier_ok) {
            og_movie_config target;
            if (og_movie_target_for(&og_a7m4_values, saved, obs.ntsc, &check_obs.config, &target) == OG_SWITCH_OK) {
                /* C3 fix: If active.mode was stamped non-OFF while applied==OG_OFF, resync active to
                 * OG_OFF first so og_movie_request's same_config() cannot no-op forever! */
                if (adapter_engine.active.mode != OG_OFF) {
                    (void)read_raw_observation(&obs, OG_OFF);
                    adapter_engine.active = obs.config;
                }
                og_switch_result r = og_movie_request(&adapter_engine, &target, &obs);
                if (r != OG_SWITCH_PENDING && r != OG_SWITCH_OK) {
                    __atomic_store_n(&ad_mr_recall_pending, 0u, __ATOMIC_RELEASE);
                    __atomic_store_n(&ad_auto_faulted, 1u, __ATOMIC_RELEASE);
                }
            } else {
                __atomic_store_n(&ad_mr_recall_pending, 0u, __ATOMIC_RELEASE);
            }
        } else {
            __atomic_store_n(&ad_mr_recall_pending, 0u, __ATOMIC_RELEASE);
            (void)adapter_save(0, OG_OFF);
        }
        return;
    }

    if (__atomic_load_n(&ad_mr_recall_pending, __ATOMIC_ACQUIRE))
        __atomic_store_n(&ad_mr_recall_pending, 0u, __ATOMIC_RELEASE);

    if (applied != OG_OFF && !carrier_ok) {
        /* Main 7.19 fix (live 7.18 diag_718_mr_ff_to_hd): Sony updates AP's Backup.bin model
         * parameters (0x52c/0x530/0x531) ~130-160 ms BEFORE calling port_og_mr_batch_pre /
         * port_35k_set_setting_load. Debounce carrier mismatch for 500 ms so MR dial switches
         * are NEVER clobbered by a spurious HD/S-I HD park commit before MR_LOAD runs! */
        uint32_t mt = __atomic_add_fetch(&ad_mismatch_ticks, 1u, __ATOMIC_ACQ_REL);
        if (mt < AD_MISMATCH_DEBOUNCE_TICKS)
            return;
        __atomic_store_n(&ad_mismatch_ticks, 0u, __ATOMIC_RELEASE);
        if (saved != OG_OFF)
            (void)adapter_save(0, OG_OFF);
        og_movie_config target = obs.config;
        target.mode = OG_OFF;
        ordinary_dimensions(target.format, &target.width, &target.height);
        ad_direct_reconcile = 1u;
        if (adapter_submit(0, 0u, &target) != 0) {
            ad_direct_reconcile = 0u;
            set_switch_faulted(1u);
        }
    }
}

static void finish_switch_cycle(int native_err, const og_movie_observation *obs)
{
    uint32_t was_recovering = adapter_engine.recovering ? 1u : 0u;
    __atomic_store_n(&ad_idle_settle_ticks, AD_AUTO_SETTLE_TICKS, __ATOMIC_RELEASE);
    __atomic_store_n(&ad_phase, AD_IDLE, __ATOMIC_RELEASE);
    og_switch_result cr = OG_SWITCH_OK;
    if (ad_direct_reconcile) {
        ad_direct_reconcile = 0u;
        if (!native_err) adapter_engine.active = obs->config;
    } else {
        cr = og_movie_complete(&adapter_engine, ad_req_id, native_err, obs);
        if (__atomic_load_n(&ad_phase, __ATOMIC_ACQUIRE) == AD_IDLE)
            reset_engine_to_idle_sync();
    }
    set_switch_faulted((native_err || was_recovering || cr != OG_SWITCH_OK) ? 1u : 0u);
    notify_file_format_ui();
    if (!native_err) {
        ap_lut_replay_after_switch();
        if (__atomic_load_n(&ad_vdf_blank_active, __ATOMIC_ACQUIRE))
            __atomic_store_n(&ad_vdf_blank_need_refresh, 1u, __ATOMIC_RELEASE);
        else
            maybe_trigger_lcd_refresh();
    }
    if (__atomic_load_n(&ad_vdf_blank_active, __ATOMIC_ACQUIRE) &&
        __atomic_load_n(&ad_vdf_blank_menu_mode, __ATOMIC_ACQUIRE)) {
        if (native_err)
            vdf_blank_unblank();
        else
            __atomic_store_n(&ad_vdf_blank_settle_ticks, 3u, __ATOMIC_RELEASE);
    }
}

extern void ap_dcal_stage0_poll(void);
extern void ap_hsb_poll(void);
extern void ap_cdng_poll(void);
extern int  ap_dcal_is_enabled(void);
extern int  ap_dcal_is_idle(void);
extern int  ap_hsb_is_enabled(void);
extern int  ap_hsb_is_idle(void);
extern int  ap_cdng_is_enabled(void);
extern int  ap_cdng_is_idle(void);
extern uint32_t ap_dcal_ui_is_open(void);
extern int  og_native_menu_has_staged(void);
extern void ap_tmpfs_poll_begin(int any_enabled, int suspended);
extern int  ap_tmpfs_has_followup(void);

static uint32_t ad_tick_seen;

int og_tick_is_idle(void)
{
    if (!__atomic_load_n(&ad_tick_seen, __ATOMIC_ACQUIRE))
        return 0;
    int can_reconcile = (og_live_movie_active() &&
                         !(__atomic_load_n(&ad_mr_desired_ff, __ATOMIC_ACQUIRE) != OG_MR_FF_NONE &&
                           og_sq_ff_parked())) ? 1 : 0;
    if (__atomic_load_n(&ad_mr_loading, __ATOMIC_ACQUIRE) != 0u ||
        __atomic_load_n(&ad_phase, __ATOMIC_ACQUIRE) != AD_IDLE ||
        __atomic_load_n(&ad_vdf_blank_active, __ATOMIC_ACQUIRE) != 0u ||
        __atomic_load_n(&ad_post_unblank_lcd_refresh_ticks, __ATOMIC_ACQUIRE) != 0u ||
        __atomic_load_n(&ad_preapply_lcd_refresh_ticks, __ATOMIC_ACQUIRE) != 0u ||
        (can_reconcile && __atomic_load_n(&ad_idle_settle_ticks, __ATOMIC_ACQUIRE) != 0u) ||
        __atomic_load_n(&ad_csnd_cold_init_ticks, __ATOMIC_ACQUIRE) != 0u ||
        (can_reconcile && __atomic_load_n(&ad_mr_recall_pending, __ATOMIC_ACQUIRE) != 0u) ||
        (can_reconcile && __atomic_load_n(&ad_mismatch_ticks, __ATOMIC_ACQUIRE) != 0u) ||
        __atomic_load_n(&ad_sq_legacy_retire_ticks, __ATOMIC_ACQUIRE) != 0u ||
        __atomic_load_n(&ad_rec_active, __ATOMIC_ACQUIRE) != 0u ||
        __atomic_load_n(&ad_writer_busy, __ATOMIC_ACQUIRE) != 0u ||
        og_native_menu_has_staged() != 0 ||
        ap_dcal_ui_is_open() != 0u ||
        ap_tmpfs_has_followup() != 0)
        return 0;
    if (!ap_dcal_is_idle() || !ap_hsb_is_idle() || !ap_cdng_is_idle())
        return 0;
    return 1;
}

void og_movie_adapter_tick(void)
{
    if (__atomic_load_n(&ad_mr_loading, __ATOMIC_ACQUIRE))
        return;
    {
        int any_en = (ap_dcal_is_enabled() || ap_hsb_is_enabled() || ap_cdng_is_enabled()) ? 1 : 0;
        int susp   = (__atomic_load_n(&ad_cp_power_sleeping, __ATOMIC_ACQUIRE) != 0u) ? 1 : 0;
        ap_tmpfs_poll_begin(any_en, susp);
    }
    ap_dcal_stage0_poll();
    ap_hsb_poll();
    ap_cdng_poll();
    __atomic_store_n(&ad_tick_seen, 1u, __ATOMIC_RELEASE);
    {
        uint32_t csnd_t = __atomic_load_n(&ad_csnd_cold_init_ticks, __ATOMIC_ACQUIRE);
        if (csnd_t > 0u) {
            if (csnd_t > 1u) {
                __atomic_store_n(&ad_csnd_cold_init_ticks, csnd_t - 1u, __ATOMIC_RELEASE);
            } else {
                __atomic_store_n(&ad_csnd_cold_init_ticks, 0u, __ATOMIC_RELEASE);
                if (!__atomic_load_n(&ad_cp_power_sleeping, __ATOMIC_ACQUIRE) &&
                    !csnd_ensure_cold_init()) {
                    uint32_t rem = __atomic_load_n(&ad_csnd_cold_init_retries, __ATOMIC_ACQUIRE);
                    if (rem > 0u) {
                        __atomic_store_n(&ad_csnd_cold_init_retries, rem - 1u, __ATOMIC_RELEASE);
                        __atomic_store_n(&ad_csnd_cold_init_ticks, 50u, __ATOMIC_RELEASE);
                    }
                }
            }
        }
    }
    vdf_blank_tick();
    uint32_t ff_app = (uint32_t)r358_ff_applied();
    uint32_t prev_ff_app = ad_last_ff_applied;
    ad_last_ff_applied = ff_app;
    uint32_t phase = __atomic_load_n(&ad_phase, __ATOMIC_ACQUIRE);
    if (ff_app && !prev_ff_app && phase == AD_IDLE)
        ap_lut_replay_after_switch();
    og_refresh_custcl_transition_hold();
    ap_lut_sync_custcl_domain();
    if (phase == AD_IDLE) {
        og_native_menu_tick_cleanup();
        if (__atomic_load_n(&ad_phase, __ATOMIC_ACQUIRE) != AD_IDLE)
            return;
        uint32_t post_lr = __atomic_load_n(&ad_post_unblank_lcd_refresh_ticks, __ATOMIC_ACQUIRE);
        if (post_lr > 0u) {
            if (post_lr > 1u) {
                __atomic_store_n(&ad_post_unblank_lcd_refresh_ticks, post_lr - 1u, __ATOMIC_RELEASE);
            } else {
                __atomic_store_n(&ad_post_unblank_lcd_refresh_ticks, 0u, __ATOMIC_RELEASE);
                if (!__atomic_load_n(&ad_vdf_blank_active, __ATOMIC_ACQUIRE) &&
                    og_live_movie_active() &&
                    __atomic_load_n(&ad_mpr_standby, __ATOMIC_ACQUIRE) &&
                    !__atomic_load_n(&ad_rec_active, __ATOMIC_ACQUIRE) &&
                    !__atomic_load_n(&ad_writer_busy, __ATOMIC_ACQUIRE)) {
                    maybe_trigger_lcd_refresh();
                }
            }
        }
        uint32_t lr_ticks = __atomic_load_n(&ad_preapply_lcd_refresh_ticks, __ATOMIC_ACQUIRE);
        if (lr_ticks > 0u) {
            if (lr_ticks > 1u) {
                __atomic_store_n(&ad_preapply_lcd_refresh_ticks, lr_ticks - 1u, __ATOMIC_RELEASE);
            } else if (!__atomic_load_n(&ad_vdf_blank_active, __ATOMIC_ACQUIRE)) {
                og_mode app_lr = (og_mode)__atomic_load_n(&ad_applied_mode, __ATOMIC_ACQUIRE);
                if (og_live_movie_active() && og_mode_is_og32(app_lr) &&
                    __atomic_load_n(&ad_mpr_standby, __ATOMIC_ACQUIRE) &&
                    !__atomic_load_n(&ad_rec_active, __ATOMIC_ACQUIRE) &&
                    !__atomic_load_n(&ad_writer_busy, __ATOMIC_ACQUIRE)) {
                    maybe_trigger_lcd_refresh();
                }
                uint32_t stg = __atomic_load_n(&ad_preapply_lcd_refresh_stage, __ATOMIC_ACQUIRE);
                if (stg > 1u) {
                    __atomic_store_n(&ad_preapply_lcd_refresh_stage, stg - 1u, __ATOMIC_RELEASE);
                    __atomic_store_n(&ad_preapply_lcd_refresh_ticks, AD_PREAPPLY_LCD_REFRESH_LATE_TICKS, __ATOMIC_RELEASE);
                } else {
                    __atomic_store_n(&ad_preapply_lcd_refresh_stage, 0u, __ATOMIC_RELEASE);
                    __atomic_store_n(&ad_preapply_lcd_refresh_ticks, 0u, __ATOMIC_RELEASE);
                }
            }
        }
        if (__atomic_load_n(&ad_mpr_standby, __ATOMIC_ACQUIRE))
            sync_cp_proxy_mode(0);
        maybe_auto_reconcile_idle();
        return;
    }

    if (phase == AD_DEFERRED_COMPLETE) {
        __atomic_store_n(&ad_idle_settle_ticks, AD_AUTO_SETTLE_TICKS, __ATOMIC_RELEASE);
        __atomic_store_n(&ad_phase, AD_IDLE, __ATOMIC_RELEASE);
        if (ad_target_cfg.mode == OG_OFF && is_ff_alias(ad_target_alias)) {
            og_movie_observation obs;
            if (read_raw_observation(&obs, OG_OFF) == 0)
                adapter_engine.active = obs.config;
            else {
                adapter_engine.active = ad_target_cfg;
                adapter_engine.active.format = expected_native_fmt(ad_target_cfg.format);
            }
        } else {
            adapter_engine.active = ad_target_cfg;
        }
        adapter_engine.phase = OG_SWITCH_IDLE;
        adapter_engine.result = OG_SWITCH_OK;
        __atomic_store_n(&ad_auto_faulted, 0u, __ATOMIC_RELEASE);
        notify_file_format_ui();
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
            ad_target_cfg.mode == OG_OFF && is_ff_alias(ad_target_alias) && !ad_target_ff_parked) {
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
                     __atomic_load_n(&ad_cp_size, __ATOMIC_ACQUIRE) == ad_park_cp_size &&
                     *native_format_get() == ad_park_fmt;
            if (!ok) {
                if (!hard_err && ad_deadline_ticks) {
                    ad_deadline_ticks--;
                    return;
                }
                fail_current_switch(-11);
                return;
            }
        } else if (*native_format_get() != ad_park_fmt || r358_ff_active()) {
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

        /* Configure backing frame rate / quality before final target commit:
         * - Restore per-mode isolated bitrate ONLY on explicit user menu switches
         *   (ad_req_id != 0 && !ad_mr_recall_pending), NEVER clobbering MR-recalled bitrates. */
        int restore_q = (ad_req_id != 0u && !__atomic_load_n(&ad_mr_recall_pending, __ATOMIC_ACQUIRE)) ? 1 : 0;
        apply_target_carrier_params(&ad_target_cfg, (int)ad_target_ntsc, 1, ad_target_alias, restore_q);

        if (ad_target_cfg.mode == OG_OFF && ad_target_cfg.format == RAW_XAVC_S_HD &&
            ad_park_fmt == RAW_XAVC_S_HD) {
            int native_err = read_raw_observation(&obs, OG_OFF) ? -22 : 0;
            finish_switch_cycle(native_err, &obs);
            return;
        }

        clear_phase_signals();
        ad_deadline_ticks = AD_DEADLINE_TICKS;
        if (ad_target_cfg.mode == OG_OFF && is_ff_alias(ad_target_alias) && !og_sq_ff_parked()) {
            if (og_r358_commit_ff(ad_target_alias) != 0) {
                /* Main 7.07: Retry transient R358 busy/pending (error 2/6/-1) cleanly on next
                 * ticks without failing (-30) and rolling back to 5.7K OG. */
                ad_settle_ticks = 2u;
                __atomic_store_n(&ad_phase, AD_WAIT_FF_COMMIT, __ATOMIC_RELEASE);
                return;
            }
            __atomic_store_n(&ad_phase, AD_WAIT_TARGET_SEQ, __ATOMIC_RELEASE);
        } else {
            uint32_t commit_alias = ad_target_alias;
            if (ad_target_cfg.mode == OG_OFF && is_ff_alias(ad_target_alias)) {
                ad_target_ff_parked = 1u;
                commit_alias = (ad_target_alias == ALIAS_FF_HS4K) ? ALIAS_XAVC_HS_4K : ALIAS_XAVC_S_4K;
            }
            __atomic_store_n(&ad_phase, AD_WAIT_TARGET_SEQ, __ATOMIC_RELEASE);
            (void)og_native_menu_stock_commit(commit_alias);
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
        if (ad_target_cfg.mode == OG_OFF && is_ff_alias(ad_target_alias) && !ad_target_ff_parked) {
            if (r358_ff_failed())
                hard_err = 1;
            ok = !hard_err && *native_format_get() == exp_fmt;
            /* Wait for ENTER_REC (or ~1s fallback) before completing OG->FF & refreshing LCD so
             * VDF IPC is never issued mid-stream while CP/AVCAM transition HD -> 4K 60p/50p. */
            mode_ok = ok && r358_ff_applied() &&
                      (__atomic_load_n(&ad_enter_seen, __ATOMIC_ACQUIRE) != 0u ||
                       ad_deadline_ticks < 200u);
        } else {
            /* C3 fix: If before_cp_format retired ad_applied_mode back to OG_OFF mid-switch, NEVER
             * let og_movie_complete stamp active.mode=target or persist ad_saved_mode=target! */
            if (ad_target_cfg.mode != OG_OFF &&
                __atomic_load_n(&ad_applied_mode, __ATOMIC_ACQUIRE) != (uint32_t)ad_target_cfg.mode)
                hard_err = 1;
            ok = !hard_err &&
                 __atomic_load_n(&ad_enter_seen, __ATOMIC_ACQUIRE) &&
                 __atomic_load_n(&ad_cp_seen, __ATOMIC_ACQUIRE) &&
                 __atomic_load_n(&ad_cp_reply, __ATOMIC_ACQUIRE) == CP_REPLY_OK &&
                 *native_format_get() == exp_fmt;
            if (ad_target_cfg.mode == OG_OFF) {
                mode_ok = ok;
            } else if (og_mode_is_legacy_og(ad_target_cfg.mode)) {
                mode_ok = ok &&
                          __atomic_load_n(&ad_cp_size, __ATOMIC_ACQUIRE) == CP_SIZE_4K &&
                          __atomic_load_n(&ad_cp_sysfr, __ATOMIC_ACQUIRE) == exp_sysfr;
            } else if (og_mode_is_35k_og(ad_target_cfg.mode) || og_mode_is_58k(ad_target_cfg.mode)) {
                mode_ok = ok && __atomic_load_n(&ad_cp_size, __ATOMIC_ACQUIRE) == CP_SIZE_4K;
            } else {
                mode_ok = ok && __atomic_load_n(&ad_cp_size, __ATOMIC_ACQUIRE) == CP_SIZE_HD;
            }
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

        uint32_t parked_ff = ad_target_ff_parked;
        ad_target_ff_parked = 0u;
        finish_switch_cycle(native_err, &obs);
        if (parked_ff && !native_err) {
            arm_deferred_ff_recall(ad_target_alias, (current_mr_slot_idx() == 0) ? 1u : 0u);
            notify_file_format_ui();
        }
    }
}
