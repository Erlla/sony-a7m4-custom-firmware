/*
 * ltc_sync_ap.h — Public Stage 1C AP entrypoints, decoder API & diagnostics
 * for 3.5mm Mic-In One-Shot LTC Timecode Jam-Sync (Sony ILCE-7M4 6.02).
 *
 * Compiled freestanding PIC (-mcpu=cortex_a53-neon-fp_armv8 -mgeneral-regs-only
 * -mno-outline-atomics -fpie -Os) into Stage 1C PH[28] RX / PH[29] RW.
 *   - 0 .data, 0 relocs, 0 ARMv8.1 LSE atomics, 0 FP/SIMD, 0 libc deps.
 *   - 0.00% idle CPU & 0 B idle mmap (short-lived pthread worker spawned on click only).
 */
#ifndef LTC_SYNC_AP_H
#define LTC_SYNC_AP_H

#include <stddef.h>
#include <stdint.h>
#include "ltc_proto.h"

/* =========================================================================
 * 1. MenuDB MID 170 (0x0aa / pub 0x0a9, LEAF 0x05979f50) Callbacks & Hooks
 * ========================================================================= */
uint32_t ltc_menu_get(void);
void     ltc_menu_set(uint32_t raw);
int      ltc_menu_disabled(void);

/* Dynamic right-side value text hook (chained ahead of usb_get_menu_value_text_hook @ 0x01c07fd0) */
uint32_t ltc_menu_value_text(void *menu_db, uint32_t pub_id, void *out_var_container);

/* Dynamic help text hook (chained ahead of lenswb_get_menu_help_text_hook @ 0x01c0e0bc) */
uint32_t ltc_menu_help_sid(void *menu_db, uint32_t pub_id);

/* Leaf 1-click action & disabled-caution C handler + thin PIC asm trampolines */
int      ltc_menu_caution_hook(const void *leaf);
void     ltc_leaf_disabled_caution_hook(void);
void     ltc_menu_commit_bypass(void);

/* Shared Stage 1C 0x0395 caution & direct-disabled chain hooks */
void     ltc_inhibit_caution_get_data_hook(void *mgr, void *arg1, void *out_buf);
void     ltc_inhibit_caution_clear_hook(void *mgr, uint32_t id);
uint32_t ltc_is_item_disabled_direct_hook(void *menu_db, uint32_t pub_id);

/* =========================================================================
 * 2. Lifecycle, UI Repaint & Tick Reap Hooks
 * ========================================================================= */
/* Warm Suspend / Resume / Cancel chain (usb -> me_dbl -> lenswb -> blbt -> ltc -> stock) */
void     ltc_power_off_run_hook(void *self);
void     ltc_power_on_run_hook(void *self);
void     ltc_power_off_cancel_run_hook(void *self);

/* Live UI repaint + completion popup on UI thread (scr7001_1003 vt+0x10 @ 0x059a50c0) */
int      ltc_scr1003_vt10_hook(void *ctrl, void *ev_ctx, uint32_t ev_id);

/* Optional lightweight periodic poll (reaps finished worker & runs S&Q TC catch-up FSM) */
void     ltc_tick_poll(void);

/* Non-zero while one-shot LTC capture worker is actively running */
int      ltc_is_syncing(void);

/* Optional hook for Stage 1C to notify manual TC preset/reset (0x0358c940 / vtable 0x059dc3a0) */
void     ltc_notify_manual_tc_preset(void);

/* Hook for Stage 1C to notify TC Run set (0x0358ca54 / vtable 0x059dc3f0; 0=RecRun, 1=FreeRun) */
void     ltc_notify_tc_run_set(uint32_t run_val);

/* =========================================================================
 * 3. Fixed-Point Dual-Channel Decoder, Latency Compensation & Worker Entry
 *    (Exported for direct AArch64 Unicorn / host end-to-end verification)
 * ========================================================================= */
void     ltc_decoder_init(ltc_dual_dec_t *dec, uint32_t seed_fps_base);
void     ltc_decoder_on_discontinuity(ltc_dual_dec_t *dec);
int      ltc_decoder_feed_pcm16(ltc_dual_dec_t *dec, const int16_t *interleaved_lr,
                                uint32_t stereo_frames, ltc_decode_hit_t *out_hit);
int      ltc_decoder_feed_pcm24(ltc_dual_dec_t *dec, const uint8_t *interleaved_lr24,
                                uint32_t stereo_frames, ltc_decode_hit_t *out_hit);

void     ltc_compute_target_tc(const ltc_tc_t *curr, uint32_t sample_idx, uint32_t pkt_frames,
                               uint32_t bit_len_q8,
                               uint64_t t_pkt_rx_us, uint64_t now_us,
                               uint32_t d_pipe_us, uint32_t d_uipc_us,
                               uint32_t cam_base_fps, int cam_df_active,
                               ltc_tc_t *out_send, uint32_t *out_lead_us);

void     ltc_format_value_str(const ltc_tc_t *tc, char *buf, size_t cap);

/* Worker thread entry (callable directly in single-threaded Unicorn simulation) */
void    *ltc_sync_worker_entry(void *arg);

/* S&Q Free-Run TC catch-up worker & math helpers */
void    *ltc_sq_tc_worker_entry(void *arg);
void     ltc_sq_tc_compute_target(const ltc_tc_t *anchor, uint64_t elapsed_us,
                                  uint32_t rate_num, uint32_t rate_den, uint32_t d_uipc_us,
                                  ltc_tc_t *out_target, uint32_t *out_lead_us);
int      ltc_sq_tc_udate_diff_us(const ltc_ds_date_time_t *from, const ltc_ds_date_time_t *to,
                                 uint64_t *out_delta_us);
uint32_t ltc_sq_tc_frame_idx_from_tc(const ltc_tc_t *tc);
void     ltc_sq_tc_frame_idx_to_tc(uint32_t idx, uint8_t fps_base, uint8_t df, ltc_tc_t *out_tc);

/* =========================================================================
 * 4. Diagnostic Getters (Offline Unicorn & Runtime Inspection)
 * ========================================================================= */
uint32_t ltc_diag_get_state(void);
uint32_t ltc_diag_get_last_err(void);
uint32_t ltc_diag_get_ui_rev(void);
uint32_t ltc_diag_get_pending_caution(void);
uint32_t ltc_diag_get_suspended(void);
uint32_t ltc_diag_get_last_tc_packed(void);   /* (hh<<24)|(mm<<16)|(ss<<8)|ff */
uint32_t ltc_diag_get_last_tc_meta(void);     /* (channel<<16)|(df<<8)|fps_base */
uint32_t ltc_diag_get_sync_count(void);
uint32_t ltc_diag_get_pkt_count(void);
uint32_t ltc_diag_get_dmm_free_count(void);
uint32_t ltc_diag_get_discont_count(void);
void     ltc_diag_get_last_value_text(char out_buf[24]);
void     ltc_diag_set_pipe_delay_us(uint32_t pipe_us, uint32_t uipc_us);

/* S&Q Free-Run TC catch-up diagnostics */
uint32_t ltc_diag_get_sq_tc_state(void);
uint32_t ltc_diag_get_sq_tc_catchup_count(void);
uint32_t ltc_diag_get_sq_tc_cancel_count(void);
uint32_t ltc_diag_get_sq_tc_fetch_ok_count(void);
uint32_t ltc_diag_get_sq_tc_fetch_fail_count(void);
uint32_t ltc_diag_get_sq_tc_anchor_packed(void);
uint32_t ltc_diag_get_sq_tc_last_target_packed(void);
uint64_t ltc_diag_get_sq_tc_accum_suspend_us(void);
uint64_t ltc_diag_get_sq_tc_pause_mono_us(void);
uint64_t ltc_diag_get_sq_tc_anchor_mono_us(void);
uint32_t ltc_diag_get_sq_tc_pending_wake(void);
uint32_t ltc_sq_tc_cp_fnv1a32(const uint8_t *buf, uint32_t len);

#endif /* LTC_SYNC_AP_H */
