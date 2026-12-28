#ifndef LENSWB_AP_H
#define LENSWB_AP_H

#include <stdint.h>
#include "lenswb_proto.h"

/*
 * lenswb_ap.h — Public Stage 1C AP entrypoints & diagnostics for 副厂矫正 (lenswb).
 * Compiled freestanding PIC into Stage 1C PH[28] RX / PH[29] RW.
 */

/* Periodic worker poll (called from mainline tick_worker via lenswb_tick_bl) */
void     lenswb_tick_poll(void);

/* AP inbound 0x80020002 OSAL Rx trampoline (@ 0x035ed3e8) & C handler */
void     lenswb_ap_osal_rx_hook(void);
int      lenswb_ap_handle_rx(const uint8_t *msg, uint32_t src);

/* Warm Suspend / Resume / Cancel lifecycle chain (usb -> me_dbl -> lenswb -> stock) */
void     lenswb_power_off_run_hook(void *self);
void     lenswb_power_on_run_hook(void *self);
void     lenswb_power_off_cancel_run_hook(void *self);

/* MenuDB MID 169 (0x0a9 / pub 0x0a8) callbacks */
uint32_t lenswb_menu_get(void);
void     lenswb_menu_set(uint32_t raw);
int      lenswb_menu_disabled(void);

/* Dynamic 4-state Help Text hook (0x01c147a0 + vtable RELAs 0x058f7b40 / 0x058f86f0) */
uint32_t lenswb_get_menu_help_text_hook(void *menu_db, uint32_t pub_id);

/* Shared Stage 1C commit / caution / direct-disabled chain hooks */
void     lenswb_menu_commit_bypass(void);
void     lenswb_leaf_disabled_caution_hook(void);
int      lenswb_check_leaf_disabled_caution(const void *leaf);
void     lenswb_inhibit_caution_get_data_hook(void *mgr, void *arg1, void *out_buf);
void     lenswb_inhibit_caution_clear_hook(void *mgr, uint32_t id);
uint32_t lenswb_is_item_disabled_direct_hook(void *menu_db, uint32_t pub_id);

/* Live menu repaint hooks (vtable RELAs 0x059a5128 scr7001_1004 & 0x059a50c0 scr7001_1003) */
int      lenswb_scr1004_vt10_hook(void *ctrl, void *ev_ctx, uint32_t ev_id);
int      lenswb_scr1003_vt10_hook(void *ctrl, void *ev_ctx, uint32_t ev_id);

/* Diagnostic getters (for offline Unicorn verification & inspection) */
uint32_t lenswb_diag_get_table_valid(void);
uint32_t lenswb_diag_get_table_count(void);
uint32_t lenswb_diag_get_menu_on(void);
uint32_t lenswb_diag_get_lens_has_model(void);
uint32_t lenswb_diag_get_lens_matched(void);
uint32_t lenswb_diag_get_lens_crc(void);
uint32_t lenswb_diag_get_matched_rb(void);
uint32_t lenswb_diag_get_revision(void);
uint32_t lenswb_diag_get_suspended(void);
uint32_t lenswb_diag_get_boot_state(void);
uint32_t lenswb_diag_get_cp_synced(void);
uint32_t lenswb_diag_get_sd_import_count(void);
uint32_t lenswb_diag_get_emmc_write_count(void);
uint32_t lenswb_diag_get_sync_dirty(void);
uint32_t lenswb_diag_get_rescan_req(void);

#endif /* LENSWB_AP_H */
