/*
 * LensWB (副厂矫正) CP exit trampoline for Sony ILCE-7M4 (6.02).
 *
 * Placed strictly in .cp_ext_stream (0 new bytes in .cp_ext_text!).
 * Entered via B.W from 0x00982cf0 (preimage 2080 b0bd = strh r0, [r4]; pop {r4, r5, r7, pc})
 * -> 8 B Thumb-2 literal bridge lenswb_wb_bridge in permanent-RX .og_cp_gates3 -> here.
 *
 * ABI at 0x00982cf0:
 *   r0 = computed b_q8 to store into [r4]
 *   r5 = uint16_t *out_r (already stored)
 *   r4 = uint16_t *out_b
 *   SP = 8-byte aligned (after push {r4, r5, r7, lr} at 0x00982c7e)
 */
.syntax unified
.arch armv7-a
.thumb

.section .text.lenswb_cp_wb_tramp,"ax",%progbits
.balign 4
.global lenswb_cp_wb_tramp
.type lenswb_cp_wb_tramp,%function
.thumb_func
lenswb_cp_wb_tramp:
    strh    r0, [r4]
    push    {r0, r1}
    mov     r0, r5
    mov     r1, r4
    bl      lenswb_cp_on_lens_wb
    pop     {r0, r1}
    pop     {r4, r5, r7, pc}

.section .note.GNU-stack,"",%progbits
