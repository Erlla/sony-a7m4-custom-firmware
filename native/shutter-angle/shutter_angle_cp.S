/* Method 31, CP side: an exact shutter code for the shutter angle (CPAPP-B.BIN, Thumb-2, VA = file offset + 0x108000).
 *
 * The A7 IV's CP keeps the shutter as a 16-bit APEX code (0x1000 = 1 s, 256 per stop) and takes it from the AP only as
 * relative steps: set_shut_drive (command 0x401C, handler 0x00305100) adds msg[8] to a running sum and stores the flag
 * msg[9] (Sony sends 0 or 1). Sony's exposure function 0x002e5214 already has a shutter-code override: at 0x002e5982
 * a non-zero u16 at 0x0148b9be replaces the result [r4+0x7c] and clears its rounding flags ([r4+0x1d6], [r4+0x1d4]),
 * but nothing writes that word, and the bank (manual) path leaves through 0x002e6752 straight past it.
 *
 * Two changes (native/open-gate/build_og_cp_avcam.py SHUTTER_ANGLE_CP_PATCHES, --no-shutter-angle to omit):
 *   - 0x00305100 `movw ip, #0xe5d0` -> b.w shutter_angle_cp_drive: a set_shut_drive with flag 0xA5 stores the u16 in
 *     msg[10..11] (0 = off) in the override word; any other flag clears the word and runs Sony's handler. The AP sends
 *     only 0xA5 in movie on Angle, and Sony sends its own step on every mode change, so the override never outlives
 *     the angle (leaving movie for stills used to keep it, locking the shutter).
 *   - 0x002e6752 `b.w 0x2e59b0` -> b.w 0x2e5982: the bank path runs the override block too. With the word at 0 that
 *     block only re-reads [r4+0x7c] and applies Sony's own <= 0x1F00 clamp, which bank codes already meet.
 *
 * The handler is a leaf that uses r0..r3 and ip and returns 1; r0 is the 12-byte message (Sony's handler reads only
 * r0, so the fallback may clobber r1..r3). The bytes are read singly:
 * nothing promises the message's alignment.
 *
 * Bindings (absolute CP VAs): shutter_angle_cp_override 0x0148b9be (RAM), shutter_angle_cp_drive_cont 0x00305104. */
    .syntax unified
    .thumb
    .section .text.shutter_angle_cp_drive, "ax", %progbits
    .balign 4
    .global shutter_angle_cp_drive
    .type shutter_angle_cp_drive, %function
    .thumb_func
shutter_angle_cp_drive:
    movw    r2, #:lower16:shutter_angle_cp_override
    movt    r2, #:upper16:shutter_angle_cp_override
    ldrb    r1, [r0, #9]
    cmp     r1, #0xa5
    bne     1f
    ldrb    r1, [r0, #10]
    ldrb    r3, [r0, #11]
    orr     r1, r1, r3, lsl #8
    strh    r1, [r2]
    movs    r0, #1
    bx      lr
1:  movs    r1, #0                                      /* Sony's own step: the override ends */
    strh    r1, [r2]
    movw    ip, #0xe5d0                                 /* the replaced instruction */
    b.w     shutter_angle_cp_drive_cont
    .size shutter_angle_cp_drive, . - shutter_angle_cp_drive
