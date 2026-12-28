/*
 * me_dbl_banner.h — Non-Blocking Hardware-Proven OSD Status Pill for A7M4 Double Exposure
 *
 * Target binary : `appFw.so` Stage 1C (`PH[28]` RX @ `0x09400000`, `PH[29]` RW @ `0x09420000`)
 * Rendering path: Multiplexes `libObj.so` `PRE_TRAMP` (`0x0f3d8c` -> slot `[libObj+0x2d4f00]`)
 *                 with `PH[26]` DCAL UI (`ap_dcal_ui_pre_present`), painting a compact 1:1
 *                 translucent dark rounded pill directly into `OnBitmap` (supporting both
 *                 `fmt=1` RGBA4444 LE and `fmt=2` RGBA8888 LE `[A,B,G,R]` across LCD/EVF
 *                 and Landscape `640x480` / Portrait `480x640`), flushing ONLY `[y0..y1)`
 *                 via `dc cvac` + `dsb sy`.
 *
 * Zero `libObj.so` edits, zero bytes added to `PH[26]`, zero UI/shutter/playback blocking,
 * zero dynamic relocations, zero LSE atomics, 0 Hz idle CPU overhead.
 */
#ifndef ME_DBL_BANNER_H
#define ME_DBL_BANNER_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Banner state enum */
enum me_dbl_banner_state {
    ME_DBL_BANNER_IDLE         = 0u,
    ME_DBL_BANNER_SYNTHESIZING = 1u,
    ME_DBL_BANNER_DONE         = 2u,
    ME_DBL_BANNER_ERROR        = 3u
};

/* Display durations for completion / error toasts (ms) */
#define ME_DBL_BANNER_DONE_MS   1500u
#define ME_DBL_BANNER_ERROR_MS  2000u

/* =========================================================================
 * Hook & Multiplexer Entry Points (wired in `build_stage1c.py`)
 * ========================================================================= */

/*
 * Intercepts `PH[26]` `ui_open_overlay`'s single `DCALPRE1` `BL 0x017175d0` site
 * so opening DCAL UI never overwrites our multiplexer in `[libObj+0x2d4f00]`.
 * Non-`DCALPRE1` calls (if any) forward directly to `me_plt_reg_draw_comp`.
 */
int32_t me_dbl_dcal_reg_cb_hook(int32_t (*cb)(void *, void *), uint64_t magic);

/*
 * Installed in `[libObj+0x2d4f00]` via `DCALPRE1`:
 *   - `copy_src_bmp != NULL` (`DCALPUSH`): forwards directly to `main_dcal_ui_pre_present`.
 *   - `copy_src_bmp == NULL` (`PRE_TRAMP`): runs `main_dcal_ui_pre_present` when DCAL UI
 *     is open, then overlays the Double Exposure status pill when `state != IDLE`.
 */
int32_t me_dbl_pre_present_mux(void *dst_bmp, void *copy_src_bmp);

/* =========================================================================
 * Thread-Safe Control API (called from UI thread and `me_dbl_worker`)
 * ========================================================================= */

/* Cache Sony `GraphicsEngine*` from `me_dbl_ap_draw_fb_hook` for worker-safe OSD wakeup. */
void     me_dbl_banner_set_gfxeng(void *gfxeng);

/* Idempotently register `me_dbl_pre_present_mux` in `[libObj+0x2d4f00]` (lazy self-init). */
int32_t  me_dbl_banner_ensure_registered(void);

/* Activate pulsing "Synthesizing..." pill (keeps current anim_step if already SYNTHESIZING). */
void     me_dbl_banner_show_synthesizing(void);

/* Advance animated dots ('.' -> '..' -> '...') and pulse indicator (~2.5 Hz during blend). */
void     me_dbl_banner_tick_anim(void);

/* Switch to green "Saved" completion toast for 1.5 s. */
void     me_dbl_banner_show_done(uint64_t now_ms);

/* Switch to red "Failed" / "Size Mismatch" error toast for 2.0 s. */
void     me_dbl_banner_show_error(int32_t err_code, uint64_t now_ms);

/* Immediately clear banner to IDLE and wake OSD once if it was visible. */
void     me_dbl_banner_clear(void);

/*
 * Check DONE/ERROR toast timeout against `now_ms`:
 *   - If expired: atomically clears to IDLE, wakes OSD once for clean repaint, returns 0.
 *   - If still active: returns remaining milliseconds (`> 0`) for relative futex wait.
 *   - If IDLE or SYNTHESIZING: returns 0 (no timed auto-dismiss).
 */
uint32_t me_dbl_banner_check_timeout_ms(uint64_t now_ms);

/* =========================================================================
 * Diagnostic Getters (for 2x ASLR Unicorn verification)
 * ========================================================================= */
uint32_t me_dbl_banner_get_state(void);
uint32_t me_dbl_banner_get_anim_step(void);
int32_t  me_dbl_banner_get_err_code(void);
uint32_t me_dbl_banner_is_registered(void);
uint32_t me_dbl_banner_get_paint_count(void);

#ifdef __cplusplus
}
#endif

#endif /* ME_DBL_BANNER_H */
