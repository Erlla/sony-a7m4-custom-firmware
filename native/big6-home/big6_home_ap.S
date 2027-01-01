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
 *   big6_system_mode_word        u32 read by the system-mode getter 0x028ecdf8 (2 = stills, 3 = movie)
 *   og_movie_adapter_active_mode Mainline PH[26] lock-free active custom mode (0=stock/FF, 1..4=OG, 5..6=3.5K->HD, 7..8=5.8K 1.2x)
 *   og_r358_ff_active            Mainline PH[26] lock-free 4K FF active flag (1 = 4K FF 50/60p in Normal Movie or S&Q)
 *
 * big6_scan_badge_ret replaces the `ret` at 0x024033f0 of scr7286_0001_presenter::update_apsc_s35 (0x02403374..0x024033f0),
 * where x0 = view_string::param_t* and [x0, #0x30] already holds Sony's stock ResID (0x020064e2 "S35" or 0x020064e8 "FF").
 * Custom scan-mode overrides:
 *   - mode in {1, 2, 3, 4} (OG_4K_32, OG_57K_32, OG_35K_HS_OG, OG_35K_S_OG; incl. S&Q 3.5K OG, 3.5K/7K OG RAW) -> 0x0204e934 ("OG")
 *   - mode in {5, 6} (OG_35K_S_HD, OG_35K_HS_HD; incl. S&Q 3.5K->HD)                                            -> 0x020064e8 ("FF")
 *   - mode in {7, 8} (OG_58K_HS_4K, OG_58K_SI_HD; incl. 5.8K 1.2x RAW)                                          -> 0x0204e935 ("1.2x")
 *   - mode == 9 (OG_32K_100P; 3.2K 100p PAL)                                                                    -> 0x0204e936 ("1.1x")
 *   - mode == 10 (OG_S35_4K_32; S35 4K 3:2 PAL 50p)                                                             -> 0x020064e2 ("S35")
 *   - mode == 0 && og_r358_ff_active() != 0 (4K FF 5638/5639 in Normal Movie or True S&Q 50/60fps)              -> 0x020064e8 ("FF")
 *   - mode == 0 && og_r358_ff_active() == 0 (all stock modes incl. manual APS-C/S35, stock 4K 50/60p,
 *     S&Q parked 1..30fps, Timelapse, 2.3K/7K FF/S35 4.6K RAW)                                                  -> untouched stock!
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

    .section .text.big6_scan_badge_ret, "ax", %progbits
    .balign 4
    .global big6_scan_badge_ret
    .type big6_scan_badge_ret, %function
big6_scan_badge_ret:                                    /* x0 = view_string::param_t*, [x0, #0x30] = stock ResID */
    stp     x29, x30, [sp, #-32]!
    mov     x29, sp
    str     x19, [sp, #16]
    mov     x19, x0
    cbz     x19, .Lbadge_done
    bl      og_movie_adapter_active_mode
    cbz     w0, .Lbadge_check_ff
    cmp     w0, #4
    b.ls    .Lbadge_og                                  /* mode in {1, 2, 3, 4} -> "OG" */
    cmp     w0, #6
    b.ls    .Lbadge_ff                                  /* mode in {5, 6} -> "FF" */
    cmp     w0, #8
    b.ls    .Lbadge_12x                                 /* mode in {7, 8} -> "1.2x" */
    cmp     w0, #9
    b.eq    .Lbadge_11x                                 /* mode == 9 (OG_32K_100P) -> "1.1x" */
    cmp     w0, #10
    b.eq    .Lbadge_s35                                 /* mode == 10 (OG_S35_4K_32) -> stock "S35" */
    b       .Lbadge_done
.Lbadge_check_ff:
    bl      og_r358_ff_active
    cbz     w0, .Lbadge_done                            /* stock mode -> preserve [x19, #0x30] */
.Lbadge_ff:
    mov     w1, #0x64e8
    movk    w1, #0x0200, lsl #16                        /* 0x020064e8 = stock "FF" */
    b       .Lbadge_store
.Lbadge_og:
    mov     w1, #0xe934
    movk    w1, #0x0204, lsl #16                        /* 0x0204e934 = custom "OG" */
    b       .Lbadge_store
.Lbadge_12x:
    mov     w1, #0xe935
    movk    w1, #0x0204, lsl #16                        /* 0x0204e935 = custom "1.2x" */
    b       .Lbadge_store
.Lbadge_11x:
    mov     w1, #0xe936
    movk    w1, #0x0204, lsl #16                        /* 0x0204e936 = custom "1.1x" */
    b       .Lbadge_store
.Lbadge_s35:
    mov     w1, #0x64e2
    movk    w1, #0x0200, lsl #16                        /* 0x020064e2 = stock "S35" */
.Lbadge_store:
    str     w1, [x19, #0x30]
.Lbadge_done:
    mov     x0, x19
    ldr     x19, [sp, #16]
    ldp     x29, x30, [sp], #32
    ret
    .size big6_scan_badge_ret, . - big6_scan_badge_ret
