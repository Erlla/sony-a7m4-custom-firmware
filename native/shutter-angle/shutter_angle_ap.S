/* Method 31: Shutter angle on the dial (MENU -> Exposure/Color -> Exposure -> Shutter Mode / Shutter Angle).
 *
 * The A7 IV firmware carries the FX3's shutter-angle code: the Shutter Mode item (MID 441, Speed / Angle), the angle
 * labels, the angle drive and the dial path. Three things keep it off on this body:
 *   - the item and its two rows have the A7 IV's per-product flag cleared, and the rows carry disable rules (the
 *     builder sets the flags and Erlla's "never disabled" rule, patch_shutter_angle_menu);
 *   - the item's disabled callback (0x01c6c024) returns the shutter-mode property's "unavailable" flag, which the A7 IV
 *     keeps set: shutter_angle_menu_disabled replaces it (leaf +0xa8 RELA) and enables the item in movie, keeping
 *     Sony's answer elsewhere;
 *   - every reader of the angle-availability byte (HAITA entry 0x281, read through the getter 0x0293d634, 14 callers
 *     including the dial dispatcher 0x01baf3e4 and the angle drive 0x026e8b08 itself) sees it set, so the dial answers
 *     "unavailable" (0x026e898c) instead of stepping the angle.
 *
 * shutter_angle_gate replaces that getter (raw B at its first instruction). With the shutter mode on Angle and the
 * camera in movie (Normal Movie and S&Q share system mode 3), it returns a byte that reads 0 (available), so the dial
 * reaches Sony's angle drive; anywhere else it returns the real byte, exactly as the getter did. Nothing is written to
 * the table.
 *
 * The getter is a leaf that only writes x0, and appFw.so is built by GCC 6.4, whose -fipa-ra lets a caller keep values
 * in scratch registers across a call to a leaf it knows: this entry writes nothing but x0 and keeps NZCV.
 *
 * Bindings (build_usb_ssd_ap_uxc.py SHUTTER_ANGLE_BINDINGS):
 *   shutter_angle_mode_word         u32 read by the shutter-mode getter 0x028f6e38 (0 = Speed, 1 = Angle)
 *   shutter_angle_system_mode_word  u32 read by the system-mode getter 0x028ecdf8 (3 = movie)
 *   shutter_angle_inhibit_byte      HAITA entry 0x281, the byte the replaced getter returns
 *   shutter_angle_stock_disabled    Sony's Shutter Mode disabled callback
 *   shutter_angle_stock_value_disabled  Sony's angle-value availability getter (reads property +0x16)
 *   shutter_angle_value_check_cont  0x026e8bd4, after the direct setter's +0x16 read
 *   shutter_angle_stock_value_menu_disabled  Sony's Shutter Angle disabled callback
 *   shutter_angle_value_word        u32 angle row index (0..28) of the Shutter Angle item
 *   shutter_angle_set_value         Sony's direct angle setter void(void **ctx, u32 index)
 *   shutter_angle_step_cont         0x026e8a0c, after the angle step's first instruction
 *
 * The angle value itself is gated by the same property's +0x16 flag ("angle value unavailable"), which the A7 IV also
 * keeps set: the availability-getter table entry (0x0510fec8) and the direct setter's read (0x026e8bd0, used by
 * Sony's Shutter Angle value commit) both answer "available" in movie through shutter_angle_value_disabled /
 * shutter_angle_value_check.
 *
 * The Shutter Angle item (MID 443) lists the angles; its disabled callback (0x01c6a8f4) returns the angle-value
 * property's "unavailable" flag, so shutter_angle_value_menu_disabled replaces it and enables the item in movie with
 * the mode on Angle.
 *
 * The dial reaches Sony's angle step 0x026e8a08(ctx, step), which posts the step to a state machine that never applies
 * it on this body: the angle stays put. shutter_angle_step replaces its first instruction. In movie on Angle, it adds
 * the step to the angle row index, clamps it to the angle rows (10 = 360 deg .. 28), and sets it through Sony's direct
 * setter 0x026e8c68, as the Shutter Angle item's commit does. Step 0 (the setter's own redraw) and every other mode run
 * Sony's step.
 */
    .section .text.shutter_angle_gate, "ax", %progbits
    .balign 4
    .global shutter_angle_gate
    .type shutter_angle_gate, %function
shutter_angle_gate:
    stp     x1, x2, [sp, #-16]!
    mrs     x2, nzcv
    adrp    x0, shutter_angle_mode_word
    ldr     w1, [x0, :lo12:shutter_angle_mode_word]
    cmp     w1, #1                                      /* Angle */
    adrp    x0, shutter_angle_system_mode_word
    ldr     w1, [x0, :lo12:shutter_angle_system_mode_word]
    ccmp    w1, #3, #0, eq                              /* movie; Z clear when not Angle */
    adrp    x0, shutter_angle_inhibit_byte
    add     x0, x0, :lo12:shutter_angle_inhibit_byte
    adr     x1, shutter_angle_available
    csel    x0, x1, x0, eq
    msr     nzcv, x2
    ldp     x1, x2, [sp], #16
    ret
shutter_angle_available:
    .byte   0                                           /* 0 = available */
    .balign 4
    .size shutter_angle_gate, . - shutter_angle_gate

/* int shutter_angle_menu_disabled(void): the Shutter Mode item's disabled callback (called through leaf +0xa8). */
    .section .text.shutter_angle_menu_disabled, "ax", %progbits
    .balign 4
    .global shutter_angle_menu_disabled
    .type shutter_angle_menu_disabled, %function
shutter_angle_menu_disabled:
    adrp    x0, shutter_angle_system_mode_word
    ldr     w0, [x0, :lo12:shutter_angle_system_mode_word]
    cmp     w0, #3                                      /* movie */
    b.eq    1f
    b       shutter_angle_stock_disabled
1:  mov     w0, #0
    ret
    .size shutter_angle_menu_disabled, . - shutter_angle_menu_disabled

/* int shutter_angle_value_menu_disabled(void): the Shutter Angle item's disabled callback (leaf +0xa8). Enabled in
 * movie with the shutter mode on Angle; Sony's answer (the angle-value property's +0x14 flag) elsewhere. */
    .section .text.shutter_angle_value_menu_disabled, "ax", %progbits
    .balign 4
    .global shutter_angle_value_menu_disabled
    .type shutter_angle_value_menu_disabled, %function
shutter_angle_value_menu_disabled:
    adrp    x0, shutter_angle_mode_word
    ldr     w0, [x0, :lo12:shutter_angle_mode_word]
    cmp     w0, #1                                      /* Angle */
    adrp    x0, shutter_angle_system_mode_word
    ldr     w0, [x0, :lo12:shutter_angle_system_mode_word]
    ccmp    w0, #3, #0, eq                              /* movie; Z clear when not Angle */
    b.ne    1f                                          /* Sony's code is out of b.cond range */
    mov     w0, #0
    ret
1:  b       shutter_angle_stock_value_menu_disabled
    .size shutter_angle_value_menu_disabled, . - shutter_angle_value_menu_disabled

/* int shutter_angle_value_disabled(void): angle-value availability getter (table entry 0x0510fec8). */
    .section .text.shutter_angle_value_disabled, "ax", %progbits
    .balign 4
    .global shutter_angle_value_disabled
    .type shutter_angle_value_disabled, %function
shutter_angle_value_disabled:
    adrp    x0, shutter_angle_system_mode_word
    ldr     w0, [x0, :lo12:shutter_angle_system_mode_word]
    cmp     w0, #3                                      /* movie */
    b.eq    1f
    b       shutter_angle_stock_value_disabled
1:  mov     w0, #0
    ret
    .size shutter_angle_value_disabled, . - shutter_angle_value_disabled

/* Replaces `ldrb w0, [x0, #0x16]` at 0x026e8bd0 (x0: the shutter property record). The function uses neither x16 nor
 * the flags across this point (cbz follows). */
    .section .text.shutter_angle_value_check, "ax", %progbits
    .balign 4
    .global shutter_angle_value_check
    .type shutter_angle_value_check, %function
shutter_angle_value_check:
    adrp    x16, shutter_angle_system_mode_word
    ldr     w16, [x16, :lo12:shutter_angle_system_mode_word]
    cmp     w16, #3                                     /* movie */
    b.eq    1f
    ldrb    w0, [x0, #0x16]
    b       shutter_angle_value_check_cont
1:  mov     w0, #0
    b       shutter_angle_value_check_cont
    .size shutter_angle_value_check, . - shutter_angle_value_check

/* void shutter_angle_step(void *ctx, int step): replaces `stp x29, x30, [sp, #-0x40]!` at 0x026e8a08. Sony's step
 * calls out to other units, so its callers keep nothing in scratch registers across it. */
    .section .text.shutter_angle_step, "ax", %progbits
    .balign 4
    .global shutter_angle_step
    .type shutter_angle_step, %function
shutter_angle_step:
    cbz     w1, 2f                                      /* the setter's redraw */
    adrp    x16, shutter_angle_mode_word
    ldr     w16, [x16, :lo12:shutter_angle_mode_word]
    cmp     w16, #1                                     /* Angle */
    adrp    x16, shutter_angle_system_mode_word
    ldr     w16, [x16, :lo12:shutter_angle_system_mode_word]
    ccmp    w16, #3, #0, eq                             /* movie; Z clear when not Angle */
    b.ne    2f
    adrp    x16, shutter_angle_value_word
    ldr     w17, [x16, :lo12:shutter_angle_value_word]
    add     w16, w17, w1
    mov     w9, #10                                     /* 360 deg, the first angle row */
    cmp     w16, w9
    csel    w16, w9, w16, lt
    mov     w9, #28                                     /* the last row */
    cmp     w16, w9
    csel    w16, w9, w16, gt
    cmp     w16, w17
    b.eq    1f                                          /* already at the end */
    stp     x29, x30, [sp, #-16]!
    mov     x29, sp
    stp     x0, xzr, [sp, #-16]!                        /* ctx: the setter reads *ctx */
    mov     x0, sp
    mov     w1, w16
    bl      shutter_angle_set_value
    add     sp, sp, #16
    ldp     x29, x30, [sp], #16
1:  ret
2:  stp     x29, x30, [sp, #-0x40]!
    b       shutter_angle_step_cont
    .size shutter_angle_step, . - shutter_angle_step
