/* Method 32: BIG6 Home screen in movie (Sony's cinema-line home screen, scr7286_0001).
 *
 * The A7 IV firmware carries the FX3's BIG6 Home screen: its controller and presenter, the BIG6 tile widget
 * (view_tp_button_01_for_big6), the home_screen_state setting (OFF / ON_CURSOR_OFF / ON_CURSOR_ON / TEMP_OFF), the
 * HOME custom-key function (HOME_ON / HOME_OFF events 0x02160028 / 0x02160029) and the Shooting Screen > Swipe Down
 * setting whose "Open Home Screen" row maps a swipe down to the same events. What keeps it off on this body:
 *   - the open-Home routine 0x01bc3f84 opens the screen only when the home_screen_state record's +0x14 inhibit byte is
 *     0 (record +0x15..+0x18: per-state inhibits, +0x17 gates the cursor);
 *   - the HOME function (custom-key slot 0x03f92e68, key 0x58a) has no menu type on the A7 IV, and the Swipe Down
 *     item, its two rows and its Shooting Screen page are hidden (the builder sets those bytes, patch_big6_home).
 *
 * big6_home_state_ret replaces the `ret` of the home_screen_state record getter 0x02930d00: in movie (system mode 3)
 * it clears the record's inhibit bytes +0x14..+0x18 before returning it, so the open-Home routine and the controller
 * read them as clear. big6_swipe_down_ret does the same for the Swipe Down record (getter 0x028fa6d8; +0x14 item,
 * +0x15 Open Home Screen row, +0x16 Off row), which only its menu item reads.
 *
 * Both getters are leaves that write only x0, and appFw.so is built by GCC 6.4, whose -fipa-ra lets a caller keep
 * values in scratch registers across a call to a leaf it knows: these entries write nothing but x0 and memory, and keep
 * NZCV.
 *
 * Bindings (build_usb_ssd_ap_uxc.py BIG6_BINDINGS):
 *   big6_system_mode_word  u32 read by the system-mode getter 0x028ecdf8 (2 = stills, 3 = movie)
 */
    .section .text.big6_home_state_ret, "ax", %progbits
    .balign 4
    .global big6_home_state_ret
    .type big6_home_state_ret, %function
big6_home_state_ret:                                    /* x0 = home_screen_state record 0x081a89f8 */
    stp     x1, x2, [sp, #-16]!
    mrs     x2, nzcv
    adrp    x1, big6_system_mode_word
    ldr     w1, [x1, :lo12:big6_system_mode_word]
    cmp     w1, #3                                      /* movie */
    b.ne    1f
    str     wzr, [x0, #0x14]                            /* inhibits: whole screen, OFF, ON_CURSOR_OFF, ON_CURSOR_ON */
    strb    wzr, [x0, #0x18]                            /* TEMP_OFF */
1:  msr     nzcv, x2
    ldp     x1, x2, [sp], #16
    ret
    .size big6_home_state_ret, . - big6_home_state_ret

    .section .text.big6_swipe_down_ret, "ax", %progbits
    .balign 4
    .global big6_swipe_down_ret
    .type big6_swipe_down_ret, %function
big6_swipe_down_ret:                                    /* x0 = Swipe Down record 0x07ff13f8 */
    str     wzr, [x0, #0x14]                            /* inhibits: item, Open Home Screen, Off (and +0x17) */
    ret
    .size big6_swipe_down_ret, . - big6_swipe_down_ret
