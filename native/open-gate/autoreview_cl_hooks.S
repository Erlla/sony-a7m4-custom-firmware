/*
 * Auto Review (PreReview) Custom Creative Look CP bridges & trampolines.
 *
 * Bridges (16 B total in .text.vfx_mlut_bridges @ 0x010457A0..0x01045B00):
 *   - 0x0079d918 (B.W, replaces f0b503af) -> arcl_prereview_tone_bridge -> arcl_prereview_tone_tramp
 *   - 0x0022325c (B.W, chains 82f1b099)   -> arcl_prereview_grid_bridge -> arcl_prereview_grid_tramp
 */
.syntax unified
.arch armv7-a
.thumb

.section .text.vfx_mlut_bridges,"ax",%progbits

.global arcl_prereview_tone_bridge
.type arcl_prereview_tone_bridge,%function
.thumb_func
arcl_prereview_tone_bridge:
    ldr.w   pc, 1f
    .balign 4
1:  .word   arcl_prereview_tone_tramp

.global arcl_prereview_grid_bridge
.type arcl_prereview_grid_bridge,%function
.thumb_func
arcl_prereview_grid_bridge:
    ldr.w   pc, 1f
    .balign 4
1:  .word   arcl_prereview_grid_tramp

.section .text.arcl_tramps,"ax",%progbits

/* Mirror of Main Photo 0x00ba4ee2 for PreReview Tone/Gamma @ 0x0079d918. */
.global arcl_prereview_tone_tramp
.type arcl_prereview_tone_tramp,%function
.thumb_func
arcl_prereview_tone_tramp:
    push    {r0, r1, r2, r3, ip, lr}
    mrs     ip, apsr
    push    {r3, ip}
    movw    ip, #0x5ef0
    movt    ip, #0x0156
    ldr.w   ip, [ip]
    cmp     ip, #1
    bne     1f
    ldr     ip, 2f
    blx     ip
1:
    pop     {r3, ip}
    msr     apsr_nzcvqg, ip
    pop     {r0, r1, r2, r3, ip, lr}
    push    {r4, r5, r6, r7, lr}
    add     r7, sp, #12
    ldr.w   pc, 3f
    .balign 4
2:  .word   0x00119805          /* p3_photo_tone_defaults */
3:  .word   0x0079d91d          /* 0x0079d918 + 4 | 1 */

/* Chained ahead of 0x00ba55c0 at 0x0022325c: handles PreReview custom look 3D-LUT grid bind. */
.global arcl_prereview_grid_tramp
.type arcl_prereview_grid_tramp,%function
.thumb_func
arcl_prereview_grid_tramp:
    push    {r0, r1, r2, r3, r4, r5, ip, lr}
    mrs     ip, apsr
    push    {r3, ip}
    mov     r0, sb
    mov     r1, r8
    mov     r2, sl
    bl      arcl_try_bind_prereview
    cmp     r0, #0
    beq     .Larcl_grid_fallback
    and     r2, r0, #1
    str     r2, [sp, #16]       /* saved r2 slot = enable (0 or 1) */
    ldr.w   r0, [r8, #8]
    str     r0, [sp, #8]        /* saved r0 slot = dst ([r8, #8]) */
    pop     {r3, ip}
    msr     apsr_nzcvqg, ip
    pop     {r0, r1, r2, r3, r4, r5, ip, lr}
    ldr.w   r3, [r8, #0x10]
    ldrb    r5, [r3, #0xb]
    ldr.w   r6, [r8, #8]
    ldr.w   pc, 1f
.Larcl_grid_fallback:
    pop     {r3, ip}
    msr     apsr_nzcvqg, ip
    pop     {r0, r1, r2, r3, r4, r5, ip, lr}
    ldr.w   pc, 2f
    .balign 4
1:  .word   0x002233a9          /* grid-bind success continuation (matches 0x0011c532) */
2:  .word   0x00ba55c1          /* existing MAIN_CP grid-bind gate */

.section .note.GNU-stack,"",%progbits
