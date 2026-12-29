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
 *   shutter_angle_exposure_mode_word, shutter_angle_sq_rate_word, shutter_angle_file_format_word,
 *   shutter_angle_movie_rate_words  exposure mode, S&Q capture rate, movie file format and its record rates
 *   shutter_angle_cp_send           Sony's AP->CP send 0x035ed6e0; shutter_angle_request_id its request-id counter
 *   shutter_angle_shut_drive_cont   0x035f60b0, after the set_shut_drive builder's first instruction
 *   shutter_angle_stock_mode_commit Sony's Shutter Mode commit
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

/* The exposure. The A7 IV's CP has no shutter-angle exposure: its shutter is a 16-bit APEX code (0x1000 = 1 s, 256 per
 * stop) that the AP only steps through set_shut_drive (CP command 0x401C), and Sony's angle sequence sends a step of 0.
 * shutter_angle_cp.S teaches the CP's set_shut_drive handler an absolute form, marked by 0xA5 in the flag byte with the
 * code in bytes 10..11 (0 = off), which feeds Sony's own shutter-code override.
 *
 * u32 shutter_angle_code(void): the code for the current angle and frame rate in movie on Angle, else 0. "Movie" is a
 *   movie or S&Q exposure mode (5..16), not system mode 3: Sony's mode change flips the exposure mode before it sends
 *   its own set_shut_drive, which shutter_angle_shut_drive then turns into the angle's code. Leaves x1..x8 alone.
 *   code = 0x1000 + 256*log2(frame rate) + 256*log2(360 / angle), each term rounded (<= 1/256 stop off; NTSC's 1/1.001
 *   is 0.4/256 stop and is left out). S&Q uses its capture rate. */
    .section .text.shutter_angle_code, "ax", %progbits
    .balign 4
    .global shutter_angle_code
    .type shutter_angle_code, %function
shutter_angle_code:
    adrp    x9, shutter_angle_mode_word
    ldr     w9, [x9, :lo12:shutter_angle_mode_word]
    cmp     w9, #1                                      /* Angle */
    b.ne    9f
    adrp    x11, shutter_angle_exposure_mode_word
    ldr     w11, [x11, :lo12:shutter_angle_exposure_mode_word]
    sub     w9, w11, #5                                 /* movie 5..9, S&Q 10..14, flexible 15 / 16 */
    cmp     w9, #11
    b.hi    9f
    adrp    x9, shutter_angle_value_word
    ldr     w9, [x9, :lo12:shutter_angle_value_word]
    subs    w9, w9, #10                                 /* angle row -> 0 = 360 deg */
    csel    w9, wzr, w9, lt
    cmp     w9, #18
    mov     w10, #18
    csel    w9, w10, w9, gt
    adr     x10, shutter_angle_angle_log
    ldrh    w0, [x10, w9, uxtw #1]
    sub     w10, w11, #10                               /* S&Q: 10..14, 16 (flexible) */
    cmp     w10, #4
    ccmp    w11, #16, #4, hi                            /* Z set when 10..14, else compare with 16 */
    b.ne    1f
    adrp    x9, shutter_angle_sq_rate_word
    ldr     w9, [x9, :lo12:shutter_angle_sq_rate_word]
    cmp     w9, #16
    b.hs    9f
    adr     x10, shutter_angle_sq_rate_log
    b       2f
1:  adrp    x9, shutter_angle_file_format_word
    ldr     w9, [x9, :lo12:shutter_angle_file_format_word]
    sub     w9, w9, #6                                  /* 6..10 = HS 4K, S 4K, S HD, S-I 4K, S-I HD */
    cmp     w9, #4
    b.hi    9f
    mov     w10, #0x28                                  /* their rate words are 0x28 apart */
    adrp    x11, shutter_angle_movie_rate_words
    add     x11, x11, :lo12:shutter_angle_movie_rate_words
    umaddl  x11, w9, w10, x11
    ldr     w9, [x11]
    cmp     w9, #8
    b.hs    9f
    adr     x10, shutter_angle_movie_rate_log
2:  ldrh    w9, [x10, w9, uxtw #1]
    add     w0, w0, w9
    add     w0, w0, #0x1000
    ret
9:  mov     w0, #0
    ret
    .size shutter_angle_code, . - shutter_angle_code

    .section .rodata.shutter_angle_logs, "a", %progbits
    .balign 2
shutter_angle_angle_log:        /* 256*log2(360/angle): 360 300 270 240 216 210 180 172.8 150 144 120 90 86.4 72 45 30
                                 * 22.5 11.25 5.6 */
    .hword  0, 67, 106, 150, 189, 199, 256, 271, 323, 338, 406, 512, 527, 594, 768, 918, 1024, 1280, 1538
shutter_angle_movie_rate_log:   /* 256*log2(fps), movie rate enum: 59.94 50 29.97 25 23.976 119.88 100 24 */
    .hword  1512, 1445, 1256, 1189, 1174, 1768, 1701, 1174
shutter_angle_sq_rate_log:      /* S&Q capture rate enum: 240 200 120 100 60 50 30 25 15 12 8 6 4 3 2 1 */
    .hword  2024, 1957, 1768, 1701, 1512, 1445, 1256, 1189, 1000, 918, 768, 662, 512, 406, 256, 0

/* void shutter_angle_send(u32 request_id, u32 code): an absolute set_shut_drive to the CP (code 0 = override off). */
    .section .text.shutter_angle_send, "ax", %progbits
    .balign 4
    .global shutter_angle_send
    .type shutter_angle_send, %function
shutter_angle_send:
    stp     x29, x30, [sp, #-32]!
    mov     x29, sp
    mov     w9, #5                                      /* {u8 5, u8 0, u16 0x401C} */
    movk    w9, #0x401c, lsl #16
    stp     w9, w0, [sp, #16]                           /* + u32 request id */
    mov     w9, #0xa500                                 /* step 0, flag 0xA5, u16 code */
    orr     w9, w9, w1, lsl #16
    str     w9, [sp, #24]
    mov     w0, #1
    movk    w0, #0x9003, lsl #16                        /* CP queue 0x90030001 */
    add     x1, sp, #16
    mov     x2, #12
    mov     w3, #0
    mov     x4, #0
    mov     x5, #0
    bl      shutter_angle_cp_send
    ldp     x29, x30, [sp], #32
    ret
    .size shutter_angle_send, . - shutter_angle_send

/* Replaces `stp x29, x30, [sp, #-0x30]!` at Sony's set_shut_drive builder 0x035f60ac(params, out), which every 0x401C
 * goes through (Sony's angle sequence after each angle change, its mode changes, and the speed dial). With a code (movie
 * on Angle) it sends that code under Sony's request id (params[0]) instead of Sony's step; otherwise Sony's step goes
 * out, which also ends the CP's override. */
    .section .text.shutter_angle_shut_drive, "ax", %progbits
    .balign 4
    .global shutter_angle_shut_drive
    .type shutter_angle_shut_drive, %function
shutter_angle_shut_drive:
    stp     x29, x30, [sp, #-32]!
    mov     x29, sp
    mov     x2, x0                                      /* shutter_angle_code keeps x1..x8 */
    bl      shutter_angle_code
    cbz     w0, 1f
    stp     x19, x20, [sp, #16]
    ldr     w19, [x2]                                   /* Sony's request id */
    mov     x20, x1
    mov     w1, w0
    mov     w0, w19
    bl      shutter_angle_send
    str     wzr, [x20]                                  /* as Sony's builder */
    ldp     x19, x20, [sp, #16]
    ldp     x29, x30, [sp], #32
    ret
1:  mov     x0, x2
    ldp     x29, x30, [sp], #32
    stp     x29, x30, [sp, #-0x30]!
    b       shutter_angle_shut_drive_cont
    .size shutter_angle_shut_drive, . - shutter_angle_shut_drive

/* void shutter_angle_send_current(void): the current code (0 outside movie on Angle) under a fresh request id. */
    .section .text.shutter_angle_send_current, "ax", %progbits
    .balign 4
    .global shutter_angle_send_current
    .type shutter_angle_send_current, %function
shutter_angle_send_current:
    stp     x29, x30, [sp, #-32]!
    mov     x29, sp
    str     x19, [sp, #16]
    bl      shutter_angle_request_id
    mov     w19, w0
    bl      shutter_angle_code
    mov     w1, w0
    mov     w0, w19
    bl      shutter_angle_send
    ldr     x19, [sp, #16]
    ldp     x29, x30, [sp], #32
    ret
    .size shutter_angle_send_current, . - shutter_angle_send_current

/* The Shutter Mode item's commit (leaf +0x88): Sony's commit, then the code for Angle or 0 for Speed. */
    .section .text.shutter_angle_mode_commit, "ax", %progbits
    .balign 4
    .global shutter_angle_mode_commit
    .type shutter_angle_mode_commit, %function
shutter_angle_mode_commit:
    stp     x29, x30, [sp, #-32]!
    mov     x29, sp
    str     x19, [sp, #16]
    bl      shutter_angle_stock_mode_commit
    mov     w19, w0
    bl      shutter_angle_send_current
    mov     w0, w19
    ldr     x19, [sp, #16]
    ldp     x29, x30, [sp], #32
    ret
    .size shutter_angle_mode_commit, . - shutter_angle_mode_commit

/* Replaces Sony's system-mode setter 0x027e4204 (`str w0, [system mode word]; ret`, reached only through a vtable
 * slot, so its callers assume the full call ABI). Leaving movie sends code 0, so photo gets Sony's shutter back; coming
 * back to movie on Angle sends the angle's code. The first set after boot (from 0) sends nothing: the CP link may not
 * be up yet. */
    .section .text.shutter_angle_system_mode_set, "ax", %progbits
    .balign 4
    .global shutter_angle_system_mode_set
    .type shutter_angle_system_mode_set, %function
shutter_angle_system_mode_set:
    adrp    x1, shutter_angle_system_mode_word
    ldr     w2, [x1, :lo12:shutter_angle_system_mode_word]
    str     w0, [x1, :lo12:shutter_angle_system_mode_word]
    cmp     w2, w0
    ccmp    w2, #0, #4, ne                              /* Z set when unchanged or from boot's 0 */
    b.eq    1f
    cmp     w2, #3
    ccmp    w0, #3, #4, ne                              /* Z set when leaving or entering movie */
    b.eq    shutter_angle_send_current
1:  ret
    .size shutter_angle_system_mode_set, . - shutter_angle_system_mode_set
