/*
 * Fn-menu 12-tile activation bridge for Custom Creative Look (MID 1589)
 * and Custom Shutter / Focus Sound (MID 1592 / MID 1595) on ILCE-7M4.
 *
 * Hook site (appFw.so ELF VA):
 *   0x021AE62C: bl 0x021ADB9C -> bl port_fn_grid_req
 *
 * External native bindings (6.02-derived AP layout):
 *   native_fn_grid_mid_ptr : 0x028F18F0  (returns pointer to focused Fn-tile MID)
 *   previous_fn_grid_req   : 0x021ADB9C  (stock Fn-tile page request helper)
 *
 * When a custom tile is confirmed or touched in the Fn grid, rewrite the
 * requested page to the normal menu controller (0x2D6) and write the shortcut
 * tag (2 = MID 1589, 3 = MID 1592, 4 = MID 1595) into +0x12 of the queued
 * scene-manager request record so the existing menu_request.S path opens the
 * selector / settings page cleanly. All stock tiles pass through unchanged.
 */
#include <stdint.h>

extern const volatile uint32_t *native_fn_grid_mid_ptr(void);
extern void previous_fn_grid_req(void *pres, const uint32_t *s1,
                                 const uint32_t *s2, const uint32_t *s3);

void port_fn_grid_req(void *pres, const uint32_t *s1,
                      const uint32_t *s2, const uint32_t *s3)
{
    const volatile uint32_t *cur_mid = native_fn_grid_mid_ptr();
    if (pres && s1 && cur_mid) {
        uint8_t tag = 0u;
        if (*cur_mid == 1589u && *s1 == 0x16du) {
            tag = 2u;
        } else if (*cur_mid == 1592u && *s1 == 0x2d7u) {
            tag = 3u;
        } else if (*cur_mid == 1595u && *s1 == 0x2d7u) {
            tag = 4u;
        }
        if (tag) {
            uint8_t *scene_mgr = *(uint8_t **)((uint8_t *)pres + 0x180);
            uint8_t *old_tail = scene_mgr ? *(uint8_t **)(scene_mgr + 0x1c8) : (uint8_t *)0;
            uint32_t target_menu = 0x2d6u;
            previous_fn_grid_req(pres, &target_menu, s2, s3);
            if (scene_mgr && old_tail && *(uint8_t **)(scene_mgr + 0x1c8) != old_tail) {
                old_tail[0x12] = tag;
            }
            return;
        }
    }
    previous_fn_grid_req(pres, s1, s2, s3);
}
