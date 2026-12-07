/* R355 CP Issue #4 (Active EIS / UPM ConvertImagerMode 0x5002 Movie vs Still parity):
 * Placed in permanent-RX zero pocket 0x11dfa4..0x11e000 (92 B inside 0x11d000 RX page, covered by prefix CRC).
 * Zero .r324 space consumed; queries permanent-RX .Lready-safe is_movie_mode(0x5002) @ 0xa3052e:
 *   - Cold boot (before .r324 MMU enable) or Still Photo 0x5002: is_movie_mode(0x5002)==0 ->
 *     takes stock Still path (r0/r5 = 5, width=0, height=0) for 100% Still Photo isolation!
 *   - Runtime Movie 0x5002 (FF 4K 60P/50P): is_movie_mode(0x5002)==1 ->
 *     takes Movie REC path (r0/r5 = 0, preserving real sensor width & height) matching 4K 30P/24P (0x0880),
 *     fixing MSG_920114 (mode) & MSG_920174 (width, height) sent to UPM/EIS/Lens task 0x8092054f!
 *   - All other modes (0x5000, 0x5001, 0x5003, 0x5004, 0x2880, 0x28c0, etc.): bit-identical to stock!
 */
.syntax unified
.cpu cortex-a9
.thumb
.section .r355_upm_patch,"ax",%progbits

.global r355_a24e68_5002, r355_457c9c_5002

/* Hooked from 0xa25020 (inside 0xa24e68, called at 0x44eb38):
 * Prologue pushed {r4-r7, lr} + fp = 24 B (8-byte aligned). r0==0 on entry, r1==mode, r4==h, r5==state, r6==w.
 */
.thumb_func
r355_a24e68_5002:
    sub.w r2, r1, #0x5000
    cmp   r2, #4
    bhi   .La_not
    cmp   r2, #3
    beq   .La_not
    cmp   r2, #2
    bne   .La_still
    push  {r1, r3}
    mov   r0, r1
    bl    is_movie_mode_a3052e
    pop   {r1, r3}
    cbz   r0, .La_still
    movs  r0, #0
    b.w   a24e68_movie
.La_not:
    b.w   a24e68_not_500x
.La_still:
    b.w   a24e68_still

/* Hooked from 0x457e56 (inside 0x457c9c ConvertImagerMode, called via 0xa22bdc):
 * Prologue pushed {r4-r7, lr} + {r8-fp} + sub sp,#0x14 = 56 B (8-byte aligned).
 * r5==0 on entry, r1==mode, r6==state, sl==w, sb==h.
 */
.thumb_func
r355_457c9c_5002:
    sub.w r0, r1, #0x5000
    cmp   r0, #4
    bhi   .Lb_not
    cmp   r0, #3
    beq   .Lb_not
    cmp   r0, #2
    bne   .Lb_still
    mov   r0, r1
    bl    is_movie_mode_a3052e
    cbz   r0, .Lb_still
    b.w   fn457c9c_movie
.Lb_not:
    b.w   fn457c9c_not_500x
.Lb_still:
    b.w   fn457c9c_still
