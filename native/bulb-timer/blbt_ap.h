#ifndef BLBT_AP_H
#define BLBT_AP_H

#include <stdint.h>
#include "blbt_proto.h"

/*
 * blbt_ap.h — Public Stage 1C AP entrypoints & diagnostics for
 * Mechanical / EFCS Bulb Timer (BULB定时器设置, 2..900 s).
 * Compiled freestanding PIC into Stage 1C PH[28] RX / PH[29] RW.
 */

/* Stock stub hooks @ 0x035e7aa0 (set_bulb_timer) and 0x035e7aa8 (cancel_bulb_timer) */
void     blbt_ap_set_bulb_timer_hook(const blbt_seq_req_t *req, uint32_t *out_err);
void     blbt_ap_cancel_bulb_timer_hook(const uint32_t *seq_id, uint32_t *out_err);

/* Periodic tick poll (invoked from lenswb_tick_poll; 0 Hz in Warm Suspend, 0 I/O steady-state) */
void     blbt_tick_poll(void);

/* Warm Suspend / Resume / Cancel lifecycle chain (usb -> me_dbl -> lenswb -> blbt -> stock) */
void     blbt_power_off_run_hook(void *self);
void     blbt_power_on_run_hook(void *self);
void     blbt_power_off_cancel_run_hook(void *self);

/* Runtime disable, caution & mutual exclusion hooks (LEAF 0x059069f0+0xa8 RELA 0x05906a98,
 * 0x01c0ec78 caution chain cdng->me_dbl->lenswb->blbt->usb->main->stock, and direct chain) */
int      blbt_menu_01bd_disabled(void);
uint32_t blbt_is_item_disabled_direct_hook(void *menu_db, uint32_t pub_id);
void     blbt_leaf_disabled_caution_hook(void);
int      blbt_check_leaf_disabled_caution(const void *leaf);
void     blbt_inhibit_caution_get_data_hook(void *mgr, void *arg1, void *out_buf);
void     blbt_inhibit_caution_clear_hook(void *mgr, uint32_t id);

/* Effective enabled query & active disable helper for reciprocal Double Exposure (MID 499) */
int      blbt_is_enabled(void);
void     blbt_force_disable_for_me_dbl(void);

/* Diagnostic getters (for offline 2x ASLR Unicorn verification & inspection) */
uint32_t blbt_diag_get_boot_done(void);
uint32_t blbt_diag_get_user_en(void);
uint32_t blbt_diag_get_sec(void);
uint32_t blbt_diag_get_last_cp_en(void);
uint32_t blbt_diag_get_last_cp_sec(void);
uint32_t blbt_diag_get_cp_synced(void);
uint32_t blbt_diag_get_suspended(void);
uint32_t blbt_diag_get_blocked(void);
uint32_t blbt_diag_get_last_written_065e(void);
uint32_t blbt_diag_get_persist_dirty(void);

#endif /* BLBT_AP_H */
