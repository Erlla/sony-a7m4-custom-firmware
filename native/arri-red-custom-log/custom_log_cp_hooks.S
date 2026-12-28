/*
 * Native ISP frontend ARRI LogC3 / AWG3 & RED Log3G10 / REDWideGamutRGB
 * CP bridges & trampolines.
 *
 * Bridges (16 B total in .text.vfx_mlut_bridges @ 0x010457A0..0x01045B00):
 *   - 0x003D072A (B.W, replaces 0029 0d91) -> custom_log_gamma_bridge  -> custom_log_gamma_tramp
 *   - 0x006A4D4A (B.W, replaces f0b5 03af) -> custom_log_matrix_bridge -> custom_log_matrix_tramp
 */
.syntax unified
.arch armv7-a
.thumb

.section .text.vfx_mlut_bridges,"ax",%progbits

.global custom_log_gamma_bridge
.type custom_log_gamma_bridge,%function
.thumb_func
custom_log_gamma_bridge:
    ldr.w   pc, 1f
    .balign 4
1:  .word   custom_log_gamma_tramp

.global custom_log_matrix_bridge
.type custom_log_matrix_bridge,%function
.thumb_func
custom_log_matrix_bridge:
    ldr.w   pc, 1f
    .balign 4
1:  .word   custom_log_matrix_tramp

.section .text.custom_log_tramps,"ax",%progbits

/*
 * Hook @ 0x003D072A (GetMainGamma, post-P3 convergence):
 *   Displaced: cmp r1, #0 (0029); str r1, [sp, #0x34] (0d91)
 *   Live: r0=is_photo (0=LV/Movie, 1=Photo), r1=p_record, sb=caller struct
 *   Preserves all registers and exact entry SP, sets APSR via cmp r1, #0
 *   immediately before jumping to 0x003D072F (beq 0x003D0778).
 */
.global custom_log_gamma_tramp
.type custom_log_gamma_tramp,%function
.thumb_func
custom_log_gamma_tramp:
    push    {r0, r1, r2, r3, ip, lr}
    mov     r2, sb
    bl      custom_log_gamma_select
    str     r0, [sp, #4]
    pop     {r0, r1, r2, r3, ip, lr}
    cmp     r1, #0
    str     r1, [sp, #0x34]
    ldr.w   pc, 1f
    .balign 4
1:  .word   0x003D072F

/*
 * Hook @ 0x006A4D4A (13-illuminant ISP 3x3 matrix calculator):
 *   Displaced: push {r4, r5, r6, r7, lr} (f0b5); add r7, sp, #12 (03af)
 *   Args: r0=out_mat9 (s16[9]), r1=in_ctx
 */
.global custom_log_matrix_tramp
.type custom_log_matrix_tramp,%function
.thumb_func
custom_log_matrix_tramp:
    push    {r0, r1, r2, r3, ip, lr}
    bl      custom_log_matrix_try
    cbz     r0, .Lcl_mat_fallback
    pop     {r0, r1, r2, r3, ip, pc}
.Lcl_mat_fallback:
    pop     {r0, r1, r2, r3, ip, lr}
    push    {r4, r5, r6, r7, lr}
    add     r7, sp, #12
    ldr.w   pc, 1f
    .balign 4
1:  .word   0x006A4D4F

/*
 * Synchronous CMD 0x4000 'OGCP' op=5 (OG_CP_OP_SET_LOG_PROFILE) chain trampolines
 * (lives strictly in .cp_ext_stream — 0 new bytes in .cp_ext_text!):
 *   hsb -> cdng -> custom_log -> dcal -> og_gate -> stock
 */
.global custom_log_cmd4000_main_tramp
.type custom_log_cmd4000_main_tramp,%function
.thumb_func
custom_log_cmd4000_main_tramp:
    push    {r0, r1, r2, r3, ip, lr}
    bl      custom_log_is_ogcp_req
    cbz     r0, .Lcl_main_chain
    ldr     r0, [sp, #0]
    bl      custom_log_handle_cmd4000
    add     sp, sp, #20
    pop     {pc}
.Lcl_main_chain:
    pop     {r0, r1, r2, r3, ip, lr}
    ldr.w   pc, 1f
    .balign 4
1:  .word   custom_log_cmd4000_main_next_sym

.global custom_log_cmd4000_pre_tramp
.type custom_log_cmd4000_pre_tramp,%function
.thumb_func
custom_log_cmd4000_pre_tramp:
    push    {r0, r1, r2, r3, ip, lr}
    bl      custom_log_is_ogcp_req
    cbz     r0, .Lcl_pre_chain
    movs    r0, #0
    add     sp, sp, #20
    pop     {pc}
.Lcl_pre_chain:
    pop     {r0, r1, r2, r3, ip, lr}
    ldr.w   pc, 1f
    .balign 4
1:  .word   custom_log_cmd4000_pre_next_sym

.section .note.GNU-stack,"",%progbits
