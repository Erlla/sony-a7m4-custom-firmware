/*
 * me_dbl_ghost.h — Freestanding AArch64 Full-Screen Ghost Overlay for A7M4 Stage 1C
 *
 * Target binary : `appFw.so` Stage 1C (`PH[28]` RX @ `0x09400000`, `PH[29]` RW @ `0x09420000`)
 * Architecture  : Option A — Native UXEngine `ZGH` Layer (`view_icon` + `Sprite`)
 *                 re-ordered BEFORE `"AAA"` via `libObj.so` `Window::insertLayerBefore`
 *                 (`0x0010eedc`, resolved via `dlsym("GRM_fbrmRegisterDrawCompletionCb") - 0x0f470c`
 *                 with prologue verification `0xa9bd7bfd`), so hardware GPE composites 100%
 *                 of Sony's LiveView HUD, AF boxes, WFM2, and level crisp ON TOP of the
 *                 ghost overlay with zero CPU per-frame blend and zero `libObj.so` edits.
 *                 Automatic graceful fallback: if the `libObj` prologue check ever fails,
 *                 zeros `A=0` over A7M4's verified HUD bands during texture upload.
 *
 * Build flags required for `me_dbl_ghost.c` in `build_stage1c.py`:
 *   Use `WFM2_COMPILE_FLAGS` (`-target aarch64-freestanding-none -mcpu=cortex_a53`
 *   with ARMv8.0 FP enabled, `-mno-outline-atomics -mstrict-align -mbranch-protection=none
 *   -fpie -Os -std=c11 -Wall -Wextra -Werror -ffreestanding -fno-builtin
 *   -fno-stack-protector -fno-strict-aliasing -fno-sanitize=all -fno-unwind-tables
 *   -fno-asynchronous-unwind-tables -fno-jump-tables -ffunction-sections -fdata-sections
 *   -fvisibility=hidden`), because `ux::wgtsys::Widget::setSize`, `Sprite::setRectSize`,
 *   and `Vector2::Vector2` pass `float` parameters in `s0`/`s1`.
 *   All public functions in this header use integer/pointer types ONLY, so `me_dbl_ap.c`
 *   compiled with `-mgeneral-regs-only` can include and call this header directly.
 *
 * =========================================================================
 * REQUIRED LINKER SCRIPT SYMBOL BINDINGS FOR `build_stage1c.py`
 * =========================================================================
 * 1. Stock `appFw.so` PLTs (all verified on A7M4 6.02 / v6.74):
 *      me_plt_ux_wgtsys              = 0x01717280; // UXEngine::wgtsys()
 *      me_plt_ux_gfxeng              = 0x01715570; // UXEngine::gfxeng()
 *      me_plt_id_gen                 = 0x01716450; // ux::core::ID::genID(const char*)
 *      me_plt_ws_create_layer        = 0x01715880; // WidgetSystem::createLayer(const ID&)
 *      me_plt_ws_notify_draw         = 0x01717050; // WidgetSystem::notifyDraw()
 *      me_plt_wgt_init_sprite        = 0x01716110; // Widget::initSprite(Sprite&, u16)
 *      me_plt_wgt_set_local_pos      = 0x01717260; // Widget::setLocalPos(const Vector2&)
 *      me_plt_wgt_set_size           = 0x01717000; // Widget::setSize(float, float)
 *      me_plt_wgt_set_mode           = 0x017185b0; // Widget::setMode(ux::wgtsys::WidgetMode)
 *      me_plt_vec2_init              = 0x017162f0; // ux::core::Vector2::Vector2(float, float)
 *      me_plt_spr_set_rect_pos       = 0x01716380; // Sprite::setRectPos(u16, const Vector2&)
 *      me_plt_spr_set_rect_size      = 0x017176d0; // Sprite::setRectSize(u16, float, float)
 *      me_plt_sprite_set_rect_size6  = 0x017183a0; // Sprite::setRectSize(u16, float, float, float, float, bool)
 *      me_plt_spr_set_rect_color     = 0x01715a70; // Sprite::setRectColor(u16, const CColor&)
 *      me_plt_ccolor_init            = 0x01715d30; // stella::CColor::CColor(u8,u8,u8,u8)
 *      me_plt_img_set_image          = 0x01717030; // ImageElementBase::setImage(u32, u8)
 *      me_plt_imgdata_ctor           = 0x01715380; // libra::ImageData::ImageData()
 *      me_plt_imgdata_get_res_id     = 0x01716900; // libra::ImageData::getResID()
 *      me_plt_imgdata_sys_get        = 0x01714dd0; // libra::ImageData::sys_getImageData()
 *      me_plt_create_img_param_ctor  = 0x017172b0; // libra::CreateImageParam::CreateImageParam(u16,u16,int)
 *      me_plt_resmgr_create_image    = 0x01715fd0; // ResourceManager::createImage(const Param&, ImageData*) [static]
 *      me_plt_gfximg_get_internal    = 0x01715510; // GraphicsImage::sys_getInternalObject(void*)
 *      me_plt_bmp_wlock              = 0x01717830; // BMP_WriteLockBits(void*, int32_t, void**)
 *      me_plt_bmp_wunlock            = 0x01716d20; // BMP_WriteUnlockBits(void*)
 *      me_plt_set_screen_rotate      = 0x01715240; // GraphicsEngine::setScreenRotate(ScreenRotate)
 *      me_plt_dlsym                  = 0x017166a0; // dlsym(void*, const char*)
 *      me_plt_memcpy                 = 0x017151a0; // memcpy
 *      me_plt_memset                 = 0x01715020; // memset
 *
 * 2. Stock `appFw.so` functions & BSS globals:
 *      me_stock_view_icon_ctor       = 0x0188607c; // view_icon::view_icon() [sizeof = 0x360, Sprite @ +0x248]
 *      me_stock_native_mode          = 0x028ecdf8; // const volatile uint32_t* native_mode(void) [0=INIT, 1=BOOT, 2=REC_STILL, 3=REC_MOVIE, 4=PLAY_STILL, 5=PLAY_MOVIE, 6=THUMB]
 *      me_stock_system_mode_val      = 0x07fdb4b8; // volatile uint32_t model::system_mode_t [2=REC_STILL, 4=PLAY_STILL, 5=PLAY_MOVIE, 6=THUMB]
 *      me_stock_draw_state_var       = 0x05a5d7f8; // volatile uint32_t dcal_ui_draw_state_var [0=immediate draw, 3=idle]
 *      me_stock_direction_val        = 0x080e3180; // volatile uint32_t wfm2_native_direction_val [0=Land, 1=Port1, 2=Port2]
 *      me_stock_mapping_val          = 0x07fe5208; // volatile uint32_t wfm2_native_mapping_val [4=flip-screen mirror]
 *      me_stock_layer_aaa_id         = 0x05dbc130; // const volatile uint32_t ux::core::ID for "AAA"
 *      me_stock_drive_mode_get       = 0x028f5b78; // const volatile uint32_t* drive_mode (PRM 0x05e3 -> *0x07fed138)
 *
 * 3. Dynamic Stage 2 (`PH[26]`, resolved from mainline symbols JSON):
 *      main_dcal_ui_draw_fb          = msyms['port_dcal_ui_draw_fb'];
 *      main_dcal_ui_is_open          = msyms['ap_dcal_ui_is_open'];
 *
 * 4. Branch hooks to wire in `build_stage1c.py`:
 *      - `0x01840094` (sole `drawFramebuffer` callsite, currently `BL port_dcal_ui_draw_fb`):
 *          patch `BL port_dcal_ui_draw_fb` -> `BL me_dbl_draw_fb_hook`
 *      - `0x01f039cc` (optional, sole `GraphicsEngine::setScreenRotate` callsite, currently `BL 0x01715240`):
 *          patch `BL 0x01715240` -> `BL me_dbl_set_screen_rotate_hook`
 *      - GC roots (`-Wl,-u,...`):
 *          `me_dbl_draw_fb_hook`, `me_dbl_set_screen_rotate_hook`
 * =========================================================================
 */
#ifndef ME_DBL_GHOST_UI_H
#define ME_DBL_GHOST_UI_H

#include <stdint.h>
#include "../me_dbl_proto.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Diagnostic bitmask returned by `me_dbl_ghost_get_state_flags()` */
#define ME_DBL_GSTATE_INITIALIZED   (1u << 0)  /* ZGH layer + view_icon created */
#define ME_DBL_GSTATE_Z_REORDERED   (1u << 1)  /* ZGH moved BEFORE "AAA" via Window::insertLayerBefore */
#define ME_DBL_GSTATE_HUD_FALLBACK  (1u << 2)  /* Fallback active: zeroing A=0 on HUD bands during upload */
#define ME_DBL_GSTATE_VISIBLE       (1u << 3)  /* Widget currently in SHOW mode (2) */
#define ME_DBL_GSTATE_ARMED         (1u << 4)  /* Armed for 2-shot ghost display */
#define ME_DBL_GSTATE_PIXELS_READY  (1u << 5)  /* Valid 3-plane ghost buffer loaded */
#define ME_DBL_GSTATE_HIDE_REQ      (1u << 6)  /* Deferred/explicit hide requested */
#define ME_DBL_GSTATE_KILL_SWITCH   (1u << 7)  /* /setting/ghost8.off detected */
#define ME_DBL_GSTATE_PB_ACTIVE     (1u << 8)  /* Playback latch active */
#define ME_DBL_GSTATE_SUSPENDED     (1u << 9)  /* Warm Suspend (STR) active */
#define ME_DBL_GSTATE_IS_EVF        (1u << 10) /* Current liveview screen is EVF (640x428 rect) */
#define ME_DBL_GSTATE_ROT_HOOKED    (1u << 11) /* GraphicsEngine::setScreenRotate hook observed */
#define ME_DBL_GSTATE_BURST_BLOCKED (1u << 12) /* Suppressed by Continuous Shooting drive mode */

/* =========================================================================
 * UI-Thread Hooks (installed in `appFw.so` via `build_stage1c.py`)
 * ========================================================================= */

/*
 * Chained hook on `0x01840094` (replaces `BL port_dcal_ui_draw_fb`).
 * Runs on Sony's UI thread: performs 3-layer isolation check, updates liveview
 * heartbeat, lazily initializes `ZGH` layer + `view_icon`, uploads dirty
 * RGBA4444 plane on generation/orientation change, applies show/hide (`setMode`),
 * and forwards unconditionally to `main_dcal_ui_draw_fb(gfxeng)`.
 */
int32_t me_dbl_draw_fb_hook(void *gfxeng);

/*
 * Optional hook on `0x01f039cc` (replaces `BL GraphicsEngine::setScreenRotate`).
 * Caches exact rotation enum (0=Land, 1=CW, 3=CCW) and forwards to stock PLT.
 */
void me_dbl_set_screen_rotate_hook(void *gfxeng, uint32_t rotate);

/* =========================================================================
 * Cross-Module Control API (called by `me_dbl_ap.c` — thread-safe!)
 * ========================================================================= */

/* Cache Sony `ScreenManager*` from chained `dispatch_event` / `dispatch_event_sys`. */
void me_dbl_ghost_set_screen_mgr(void *screen_mgr);

/*
 * Worker-thread safe: checks `/setting/ghost8.off`, opens & validates
 * `ghost_bin_path` (`me_dbl_ghost_hdr_t` + 3 RGBA4444 planes), `mmap`s into
 * the inactive double-buffer slot, clears `hide_req`, bumps `ghost_ready_gen`,
 * and wakes the OSD loop (`gfxeng[0x310]=0; gfxeng[0x32a]=0; draw_state=0`).
 * Never touches Sony UXEngine/GPE APIs from the worker thread.
 * Returns 0 on success, or negative `ME_DBL_ERR_*` on failure.
 */
int32_t me_dbl_ghost_load_from_file(const char *ghost_bin_path);

/*
 * Test / in-memory helper (also worker-thread safe): publishes an already-loaded
 * `ME_DBL_GHOST_TOTAL_BYTES` buffer (caller retains ownership until
 * `me_dbl_ghost_release_buffers()` or a subsequent load). Useful for Unicorn tests.
 */
int32_t me_dbl_ghost_load_from_mem(const void *buf, uint32_t len);

/*
 * Worker-thread safe: requests immediate hide, marks pixels unready, and safely
 * unmaps any `mmap`ed ghost files once UI thread is not pinning them.
 * Call before unlinking `/tmp_wbshd/me_dbl_ghost.bin` or when disarming.
 */
void me_dbl_ghost_release_buffers(void);

/*
 * Lock-free / callback-safe (may be called from `gp_evtStillWriteFinishedFunc`
 * when Shot #2 arrives!): sets `hide_req = 1` and wakes OSD for immediate hide.
 * Zero UXEngine/widget calls and zero blocking.
 */
void me_dbl_ghost_request_hide(void);

/* Enable/disable armed state (`0` disarms and requests hide; `1` arms). */
void me_dbl_ghost_set_armed(uint32_t armed);

/* Update `/setting/ghost8.off` kill-switch latch (`1` forces permanent hide/no-op). */
void me_dbl_ghost_set_kill_switch(uint32_t killed);

/* Playback lifecycle latches (chained on `mpr::PbStart` / `mpr::PbStop`; zero widget calls!). */
void me_dbl_ghost_on_pb_start(void);
void me_dbl_ghost_on_pb_stop(void);

/* Warm Suspend (STR) lifecycle hooks (`sequence_power_off/on/cancel`). */
void me_dbl_ghost_on_suspend(void);
void me_dbl_ghost_on_resume(void);

/* =========================================================================
 * Diagnostic / Unicorn Verification Getters
 * ========================================================================= */
uint32_t me_dbl_ghost_is_visible(void);
uint32_t me_dbl_ghost_get_state_flags(void);
uint32_t me_dbl_ghost_get_last_plane(void);
uint32_t me_dbl_ghost_get_upload_count(void);
uint32_t me_dbl_ghost_get_last_top_sid(void);

#ifdef __cplusplus
}
#endif

#endif /* ME_DBL_GHOST_UI_H */
