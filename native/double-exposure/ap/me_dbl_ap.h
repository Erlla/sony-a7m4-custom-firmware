/*
 * me_dbl_ap.h — Freestanding AArch64 Double Exposure Controller for A7M4 Stage 1C
 *
 * Target binary : `appFw.so` Stage 1C (`PH[28]` RX @ `0x09400000`, `PH[29]` RW @ `0x09420000`)
 * Compiler flags: `COMPILE_FLAGS` (`-target aarch64-freestanding-none
 *                 -mcpu=cortex_a53-neon-fp_armv8 -mgeneral-regs-only -mno-outline-atomics
 *                 -mstrict-align -mbranch-protection=none -fpie -Os -std=c11
 *                 -Wall -Wextra -Werror -ffreestanding -fno-builtin -fno-stack-protector
 *                 -fno-strict-aliasing -fno-sanitize=all -fno-unwind-tables
 *                 -fno-asynchronous-unwind-tables -ffunction-sections -fdata-sections
 *                 -fvisibility=hidden`)
 *
 * Responsibilities:
 *   1. Native MenuDB entry `MID 499 (0x1f3)` (`Group 21 Color/Tone [3]`, `leaf=0x5910f28`,
 *      `pub_id=0x01e7`) with 5 modes (`0=Off, 1=Average, 2=Brighten, 3=Darken, 4=Additive`),
 *      Still File Format guard (`MID 7` + `MID 9` + Sort `MID 15`/`MID 21` + Rec Media
 *      `MID 190`), Continuous Burst Drive Mode guard (`PRM 0x05e3 @ 0x028f5b78 -> *0x07fed138`),
 *      shared `0x0395` inhibit cautions (`0x0204e909` "仅限JPG/RAW+JPG" and `0x0204e910`
 *      "连拍模式下不可用"), commit bypass (`0x050bbec4`), and atomic persistence to
 *      `/setting/me_dbl.dat`.
 *   2. Event-driven dual-slot capture via `dlsym`-chained `libmpr.so`
 *      `_ZN3mpr28gp_evtStillWriteFinishedFuncE` (0 Hz idle CPU).
 *   3. Lazy background worker thread (`me_dbl_worker`, pinned to CPUs 0..2, `nice +10`,
 *      0 Hz idle on futex):
 *        - `/setting/ghost8.off` kill-switch & `/setting/ghost8.on` reboot/STR recovery.
 *        - Slot 1 (`0x1000` / `/nondev/rm3`) & Slot 2 (`0x1010` / `/nondev/rm2`),
 *          Auto-Switch, Sort, and Simult (deduplicated) handling.
 *        - 2-shot state machine: Idle -> Armed -> Shot1Ghost -> Synthesizing ->
 *          SkipComposite (exact composite_uid + 30s timeout guard) -> Armed.
 *        - `/proc/meminfo` (`MemAvailable >= 80 MiB`) & JPEG SOI/EOI (`FF D8 .. FF D9`)
 *          guards; PrFILE2 staging -> `/tmp_wbshd/me_dbl.sock` RPC -> guaranteed `/tmp_wbshd`
 *          cleanup -> atomic same-folder DCF publish (`Fsys_Rename` basename-only) ->
 *          `sidb` (`IssueUniqueId` + `Update(0xffffffff)` + `Flush` + `Select` verify) ->
 *          `DcfNamer` bitmap update under `mpr::thread::normalLock`.
 *   4. Playback long-press Trash (`>= 900 ms` hold on `EV_DELETE_ON/REP/OFF` in Still PB
 *      `system_mode == 4` @ `0x07FDB4B8`) manual 2-shot synthesis using `mpr::ReadStillImage`
 *      (`0x03624054`) tracked `(media_id, cur_uid, prev_uid)`.
 *   5. Lifecycle chains: `drawFramebuffer` boot lazy-init -> `me_dbl_draw_fb_hook`,
 *      `dispatch_event` / `dispatch_event_sys`, `mpr::PbStart` / `mpr::PbStop`,
 *      and Warm Suspend/Resume (`sequence_power_off/on/cancel`).
 */
#ifndef ME_DBL_AP_H
#define ME_DBL_AP_H

#include <stdint.h>
#include "../me_dbl_proto.h"

#ifdef __cplusplus
extern "C" {
#endif

/* UXC String IDs allocated in Stage 1C shared UXC bank (`0x0204e903..0x0204e910`).
 * Shifted cleanly above Path C ARRI/RED Log (`0x0204e8ff..0x0204e902`) for zero collision. */
#define ME_DBL_SID_TITLE              0x0204e903u /* 多重曝光 / Double Exposure */
#define ME_DBL_SID_OPT_OFF            0x0204e904u /* 关 / Off */
#define ME_DBL_SID_OPT_AVERAGE        0x0204e905u /* 平均 / Average */
#define ME_DBL_SID_OPT_BRIGHTEN       0x0204e906u /* 亮部 / Brighten */
#define ME_DBL_SID_OPT_DARKEN         0x0204e907u /* 暗部 / Darken */
#define ME_DBL_SID_OPT_ADDITIVE       0x0204e908u /* 叠加 / Additive */
#define ME_DBL_SID_CAUTION_JPG_ONLY   0x0204e909u /* 仅限JPG/RAW+JPG / JPEG or RAW+JPEG only */
#define ME_DBL_SID_HELP               0x0204e90au
#define ME_DBL_SID_OPT_OFF_HELP       0x0204e90bu
#define ME_DBL_SID_OPT_AVG_HELP       0x0204e90cu
#define ME_DBL_SID_OPT_BRI_HELP       0x0204e90du
#define ME_DBL_SID_OPT_DRK_HELP       0x0204e90eu
#define ME_DBL_SID_OPT_ADD_HELP       0x0204e90fu
#define ME_DBL_SID_CAUTION_CONT_BURST 0x0204e910u /* 连拍模式下不可用 / Unavailable in Cont. Shooting */

/* Sony A7M4 Drive Mode (`model::setting_menu_drive_mode_t`, PRM 0x05e3,
 * lock-free getter `0x028f5b78` -> `.bss 0x07fed138`, default `0` in `model_init_defaults`).
 * Verified enum values (MenuDB leaf `0x05906cf0` `opt_ptr=0x03fd4070`, `0x01911a38..0x01911d20`,
 * `0x01911cec` bracket mask `0x7300`, `model::is_self_timer_mode @ 0x02e29138`,
 * `kikilog_send_KIKILOGID_REQUL_13_7_2 @ 0x02eddc40`):
 *   ALLOWED (0): 0=Single Shooting, 5=Self-timer(Single), 6=Self-portrait, 9=Single Bracket,
 *                15=LPF Bracket (inactive col19=0), 16=Remote Commander (plus unused 10/11)
 *   BLOCKED (1): 1=Cont. Shooting (Lo/Mid/Hi/Hi+ & HSB 20/30fps), 2=Cont. Shooting (Limited),
 *                3=Speed Prior. Cont., 4=Single Burst Shoot., 7=Self-timer(Cont),
 *                8=Cont. Bracket, 12=Focus Bracket (continuous auto-shoot),
 *                13=WB Bracket (active 3-JPEG/press), 14=DRO Bracket (active 3-JPEG/press),
 *                17=Burst Shooting, 18=Motion Shot */
#define ME_DBL_CONT_BURST_MASK ( \
    (1u << 1u)  | \
    (1u << 2u)  | \
    (1u << 3u)  | \
    (1u << 4u)  | \
    (1u << 7u)  | \
    (1u << 8u)  | \
    (1u << 12u) | \
    (1u << 13u) | \
    (1u << 14u) | \
    (1u << 17u) | \
    (1u << 18u)   \
) /* 0x0006719Eu */

typedef char me_dbl_assert_cont_burst_mask[ME_DBL_CONT_BURST_MASK == 0x0006719Eu ? 1 : -1];

/* MenuDB & Inhibit Caution IDs
 * NOTE: Sony's caution_table (*0x05a3a8f0 = 0x05862768, stride 0xa0) has ONLY 0x396 entries
 *       (valid indices 0x0000..0x0395; 0x01922620 enforces `cmp w0, #0x395`). Index 0x0396
 *       lands OOB on an unrelated vtable at 0x05886528 causing instant SIGSEGV/assert reboot.
 *       Share 0x0395u cleanly with main/usb/cdng via the chained clear + get_data hooks. */
#define ME_DBL_MENU_PUB_ID            0x01e7u     /* MID 499 (0x1f3) @ 0x05910f28 */
#define ME_DBL_INHIBIT_CAUTION_ID     0x0395u

/* 2-Shot State Machine states */
enum me_dbl_sm_state {
    ME_DBL_SM_IDLE           = 0,
    ME_DBL_SM_ARMED          = 1,
    ME_DBL_SM_SHOT1_GHOST    = 2,
    ME_DBL_SM_SYNTHESIZING   = 3,
    ME_DBL_SM_SKIP_COMPOSITE = 4
};

/* =========================================================================
 * MenuDB Callbacks, Drive Mode Guard & Caution / Commit Bypass Hooks
 * ========================================================================= */
int      me_dbl_is_cont_burst_mode(void);
uint32_t me_dbl_menu_01f3_get(void);
void     me_dbl_menu_01f3_set(uint32_t raw);
int      me_dbl_menu_01f3_disabled(void);

uint32_t me_dbl_is_item_disabled_direct_hook(void *menu_db, uint32_t pub_id);
int      me_dbl_check_leaf_disabled_caution(const void *leaf);
void     me_dbl_inhibit_caution_get_data_hook(void *mgr, void *arg1, void *out_buf);
void     me_dbl_inhibit_caution_clear_hook(void *mgr, uint32_t id);

/* Assembly trampolines defined in me_dbl_ap.c */
void     me_dbl_menu_commit_bypass(void);
void     me_dbl_leaf_disabled_caution_hook(void);

/* =========================================================================
 * Chained Lifecycle, Input & Playback Hooks
 * ========================================================================= */
int32_t  me_dbl_ap_draw_fb_hook(void *gfxeng);
uint32_t me_dbl_dispatch_event_hook(void *screen_mgr, void *ev, uint32_t w2, uint32_t w3);
uint32_t me_dbl_dispatch_event_sys_hook(void *screen_mgr, void *ev, uint32_t w2, uint32_t w3);
int      me_dbl_read_still_image_hook(const void *in_param);
int      me_dbl_mpr_pb_start_hook(const void *param);
int      me_dbl_mpr_pb_stop_hook(const void *param);
void     me_dbl_power_off_run_hook(void *seq);
void     me_dbl_power_on_run_hook(void *seq);
void     me_dbl_power_off_cancel_run_hook(void *seq);

/* =========================================================================
 * Test / Diagnostic Entry Points (for 2x ASLR Unicorn verification)
 * ========================================================================= */
void     me_dbl_still_write_finished_cb(void *param);
int      me_dbl_worker_process_one(void);
uint32_t me_dbl_ap_get_mode(void);
uint32_t me_dbl_ap_get_sm_state(void);
uint32_t me_dbl_ap_get_last_composite_uid(void);
int32_t  me_dbl_ap_get_last_error(void);
uint32_t me_dbl_ap_get_manual_trigger_count(void);
uint32_t me_dbl_ap_get_blend_success_count(void);
uint32_t me_dbl_ap_get_ghost_success_count(void);
uint32_t me_dbl_ap_get_dcf_update_count(void);
uint32_t me_dbl_ap_is_burst_suppressed(void);

#ifdef __cplusplus
}
#endif

#endif /* ME_DBL_AP_H */
