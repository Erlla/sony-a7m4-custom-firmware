/*
 * Waveform V2 CP bridges & hook trampolines for Sony ILCE-7M4 (6.02).
 * Ported and adapted from Hearts-Ace/sony-a7r5-custom-firmware (waveform V2).
 *
 * Bridges (40 B total in .text.vfx_mlut_bridges @ 0x010457A0..0x01045B00):
 *   1. 0x002b402a (BL,  replaces 88f850a6: strb.w sl, [r8, #0x650]) -> wfm2_cp_opd_publish_bridge
 *   2. 0x00aa8a96 (B.W, replaces 45ea0104: orr.w  r4, r5, r1)       -> wfm2_cp_vsync_arm_bridge
 *   3. 0x0062bca2 (BL,  replaces 99f8cd01: ldrb.w r0, [sb, #0x1cd]) -> wfm2_cp_vdf_div_bridge
 *   4. 0x001a8ce6 (B.W, replaces 0bf10a01: add.w  r1, fp, #0xa)     -> wfm2_cp_notify_bridge
 *   5. 0x00425efa (B.W, replaces 25f07040: bic    r0, r5, #0xf0000000) -> wfm2_cp_orient_rx_bridge
 */
.syntax unified
.arch armv7-a
.thumb

.section .text.vfx_mlut_bridges,"ax",%progbits

.global wfm2_cp_opd_publish_bridge
.type wfm2_cp_opd_publish_bridge,%function
.thumb_func
wfm2_cp_opd_publish_bridge:
    ldr.w   pc, 1f
    .balign 4
1:  .word   wfm2_cp_opd_publish_hook

.global wfm2_cp_vsync_arm_bridge
.type wfm2_cp_vsync_arm_bridge,%function
.thumb_func
wfm2_cp_vsync_arm_bridge:
    ldr.w   pc, 1f
    .balign 4
1:  .word   wfm2_cp_vsync_arm_hook

.global wfm2_cp_vdf_div_bridge
.type wfm2_cp_vdf_div_bridge,%function
.thumb_func
wfm2_cp_vdf_div_bridge:
    ldr.w   pc, 1f
    .balign 4
1:  .word   wfm2_cp_vdf_div_hook

.global wfm2_cp_notify_bridge
.type wfm2_cp_notify_bridge,%function
.thumb_func
wfm2_cp_notify_bridge:
    ldr.w   pc, 1f
    .balign 4
1:  .word   wfm2_cp_notify_hook

.global wfm2_cp_orient_rx_bridge
.type wfm2_cp_orient_rx_bridge,%function
.thumb_func
wfm2_cp_orient_rx_bridge:
    ldr.w   pc, 1f
    .balign 4
1:  .word   wfm2_cp_orient_rx_hook

/* 1. OPD frame publish hook at 0x002b402a (BL, replaces: strb.w sl, [r8, #0x650]) */
.section .text.wfm2_cp_opd_publish_hook,"ax",%progbits
.balign 4
.global wfm2_cp_opd_publish_hook
.type wfm2_cp_opd_publish_hook,%function
.thumb_func
wfm2_cp_opd_publish_hook:
    strb.w  sl, [r8, #0x650]
    push    {r0, r1, r2, r3, ip, lr}
    mov     r0, r8
    bl      wfm2_cp_on_opd_publish
    pop     {r0, r1, r2, r3, ip, pc}

/* 2. VFXMIX0 VSYNC progressive arm hook at 0x00aa8a96 (B.W, replaces: orr.w r4, r5, r1) */
.section .text.wfm2_cp_vsync_arm_hook,"ax",%progbits
.balign 4
.global wfm2_cp_vsync_arm_hook
.type wfm2_cp_vsync_arm_hook,%function
.thumb_func
wfm2_cp_vsync_arm_hook:
    push    {r0, r1, r2, r3, ip, lr}
    orr.w   r0, r5, r1
    bl      wfm2_cp_override_vsync_arm
    mov     r4, r0
    pop     {r0, r1, r2, r3, ip, lr}
    ldr.w   pc, 1f
    .balign 4
1:  .word   0x00aa8a9b

/* 3. VDF histogram divider clamp hook at 0x0062bca2 (BL, replaces: ldrb.w r0, [sb, #0x1cd]) */
.section .text.wfm2_cp_vdf_div_hook,"ax",%progbits
.balign 4
.global wfm2_cp_vdf_div_hook
.type wfm2_cp_vdf_div_hook,%function
.thumb_func
wfm2_cp_vdf_div_hook:
    cmp     r5, #2
    it      hi
    movhi   r5, #2
    ldrb.w  r0, [sb, #0x1cd]
    bx      lr

/* 4. LiveView histogram notify pack hook at 0x001a8ce6 (B.W, replaces: add.w r1, fp, #0xa) */
.section .text.wfm2_cp_notify_hook,"ax",%progbits
.balign 4
.global wfm2_cp_notify_hook
.type wfm2_cp_notify_hook,%function
.thumb_func
wfm2_cp_notify_hook:
    mov     r1, fp
    bl      wfm2_cp_pack_notify
    ldr.w   pc, 1f
    .balign 4
1:  .word   0x001a8cfb

/* 5. CP queue 0x90030001 early AP->CP LTC GET_TC (0xe9), orientation (0xe8), LensWB (0xe7), & Bulb Timer (0xe6) intercept at 0x00425efa */
.section .text.wfm2_cp_orient_rx_hook,"ax",%progbits
.balign 4
.global wfm2_cp_orient_rx_hook
.type wfm2_cp_orient_rx_hook,%function
.thumb_func
wfm2_cp_orient_rx_hook:
    ldrb    r0, [r6]
    cmp     r0, #0xe9
    beq     .Lltc_tc_rx
    cmp     r0, #0xe8
    beq     .Lwfm2_rx
    cmp     r0, #0xe7
    beq     .Llenswb_rx
    cmp     r0, #0xe6
    bne     1f
    push    {r1, r2, r3, r4, ip, lr}
    mov     r0, r6
    mov     r1, r5
    bl      blbt_cp_handle_rx
    cmp     r0, #0
    pop     {r1, r2, r3, r4, ip, lr}
    beq     1f
    ldr.w   pc, 2f
.Lltc_tc_rx:
    push    {r1, r2, r3, r4, ip, lr}
    mov     r0, r6
    mov     r1, r5
    bl      ltc_tc_cp_handle_rx
    cmp     r0, #0
    pop     {r1, r2, r3, r4, ip, lr}
    beq     1f
    ldr.w   pc, 2f
.Llenswb_rx:
    push    {r1, r2, r3, r4, ip, lr}
    mov     r0, r6
    mov     r1, r5
    bl      lenswb_cp_handle_rx
    cmp     r0, #0
    pop     {r1, r2, r3, r4, ip, lr}
    beq     1f
    ldr.w   pc, 2f
.Lwfm2_rx:
    push    {r1, r2, r3, r4, ip, lr}
    mov     r0, r6
    mov     r1, r5
    bl      wfm2_cp_on_orient_msg
    cmp     r0, #0
    pop     {r1, r2, r3, r4, ip, lr}
    beq     1f
    ldr.w   pc, 2f
1:
    bic     r0, r5, #0xf0000000
    ldr.w   pc, 3f
    .balign 4
2:  .word   0x00425f47          /* native free-msg + loop */
3:  .word   0x00425eff          /* 0x00425efa + 4 | 1 */

.section .note.GNU-stack,"",%progbits
