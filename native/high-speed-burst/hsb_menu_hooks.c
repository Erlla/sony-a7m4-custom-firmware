/*
 * Native Camera Menu Hooks for High-Speed Continuous RAW Burst (`高速连拍`, v6.48).
 *
 * Placement:
 *   - Compiled freestanding PIC into Stage 1C PH[28] RX (`-target aarch64-freestanding-none
 *     -mcpu=cortex_a53-neon-fp_armv8 -mgeneral-regs-only -mno-outline-atomics -mstrict-align
 *     -mbranch-protection=none -fpie -Os -Wall -Wextra -Werror`).
 *   - Zero .data, zero .bss, zero GOT/ABS relocations, zero LSE atomics.
 *   - Calls PH[26] mainline symbols (`ap_hsb_get_mode`, `ap_hsb_get_flags`, `ap_hsb_set_mode`)
 *     resolved dynamically by `build_stage1c.py` from `MAIN_CASE/ap_build.json`.
 *
 * MenuDB Binding (`appFw.so`):
 *   - Group 0x05 (`拍摄 > 拍摄模式` / `Shooting > Drive Mode`) @ 0x050fce18 (cnt=10 untouched):
 *     * [1] MID 0x118 @ 0x05906cf0 (`拍摄模式` / `Drive Mode`, col19=1)
 *     * [4] MID 0x123 @ 0x0592a4f8 (`高速连拍` / `High-Speed Burst`, col19: 0 -> 1)
 *       (Slots [0], [2], [3] submenu, [5] submenu, [6], [9] all have col19=0 on A7M4, so MID 0x123
 *        appears DIRECTLY BELOW `拍摄模式` and above `阶段曝光设置` [7] with ZERO group
 *        array edits, ZERO RELA moves, and ZERO rev_group/rev_page changes!)
 *   - Public menu_item_id: 0x122 -> leaf 0x123 (0 MenuDB code xrefs across appFw.so).
 *   - Visibility: leaf+0x28 = 1 (Still), leaf+0x29 = 0 (Movie) -> visible in Still shooting
 *     modes, cleanly hidden in Movie/S&Q (matching `拍摄模式` 0x118 & Group 0x05).
 *   - Exclusive option array @ 0x04019c70 (opt_cnt: 7 -> 2, sole leaf user 0x0592a4f8):
 *     * opt[0] @ 0x04019c70: alias=0x3f1, raw=1, title=0x0200a024 (`开`/`On`),  help=0x0204e8ca
 *     * opt[1] @ 0x04019cf0: alias=0x3f2, raw=0, title=0x0200a00f (`关`/`Off`), help=0x0204e8cb
 *   - Commit bypass @ 0x050bbec4 (`usb_menu_commit_bypass`): checks `x20 == 0x0592a4f8` so
 *     Sony's stock PRM 0x5e8 commit path is never invoked (ZERO NV Backup writes).
 */
#include <stdint.h>
#include "hsb_common.h"

/* Option aliases on exclusive option array 0x04019c70 (MID 0x123) */
#define HSB_MENU_ALIAS_ON   0x03F1u
#define HSB_MENU_ALIAS_OFF  0x03F2u

/* Dynamic PH[26] mainline bindings (resolved via linker script from ap_build.json; zero GOT) */
#pragma GCC visibility push(hidden)
extern uint32_t ap_hsb_get_mode(void);
extern uint32_t ap_hsb_get_flags(void);
extern int      ap_hsb_set_mode(uint32_t mode, uint32_t flags);
#pragma GCC visibility pop

static void hsb_menu_apply_toggle(uint32_t enable)
{
    uint32_t cur = ap_hsb_get_mode();
    if (enable != 0u) {
        /* Idempotent: avoid duplicate CP RPC + /setting/hsb.bin write when commit follows set,
         * and preserve HSB_MODE_BOL2G_FAST if an advanced user selected it via SSH/SD. */
        if (cur != HSB_MODE_OFF) {
            return;
        }
        (void)ap_hsb_set_mode(HSB_MODE_HIGH_SPEED, ap_hsb_get_flags());
    } else {
        if (cur == HSB_MODE_OFF) {
            return;
        }
        (void)ap_hsb_set_mode(HSB_MODE_OFF, ap_hsb_get_flags());
    }
}

/* Leaf 0x123 +0xA8 (RELA @ 0x0592a5a0): always enabled in Still modes (Group 0x05 is Still-only). */
__attribute__((visibility("default")))
int hsb_menu_0123_disabled(void)
{
    return 0;
}

/* Leaf 0x123 +0x78 (RELA @ 0x0592a570): returns raw 1 (`开`) when HSB active, 0 (`关`) when OFF. */
__attribute__((visibility("default")))
uint32_t hsb_menu_0123_get(void)
{
    return (ap_hsb_get_mode() != HSB_MODE_OFF) ? 1u : 0u;
}

/* Leaf 0x123 +0x80 (RELA @ 0x0592a578): raw 1 -> HSB_MODE_HIGH_SPEED, raw 0 -> HSB_MODE_OFF. */
__attribute__((visibility("default")))
void hsb_menu_0123_set(uint32_t raw)
{
    if (raw == 1u) {
        hsb_menu_apply_toggle(1u);
    } else if (raw == 0u) {
        hsb_menu_apply_toggle(0u);
    }
}

/* Leaf 0x123 +0x88 (RELA @ 0x0592a580): alias 0x3f1 -> ON, alias 0x3f2 -> OFF (idempotent). */
__attribute__((visibility("default")))
void hsb_menu_0123_commit(uint32_t alias)
{
    if (alias == HSB_MENU_ALIAS_ON) {
        hsb_menu_apply_toggle(1u);
    } else if (alias == HSB_MENU_ALIAS_OFF) {
        hsb_menu_apply_toggle(0u);
    }
}
