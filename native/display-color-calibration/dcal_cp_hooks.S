/*
 * Stage 0 + Stage 1/2 Display Color Calibration CP bridges & trampolines.
 *
 * Bridges (40 B total in .text.vfx_mlut_bridges @ 0x010457A0..0x01045B00):
 *   - 0x003042E8 -> dcal_cmd4000_main_bridge -> dcal_cmd4000_main_tramp -> og_gate_cmd4000_main_sym
 *   - 0x0030C414 -> dcal_cmd4000_pre_bridge  -> dcal_cmd4000_pre_tramp  -> og_gate_cmd4000_pre_sym
 *   - 0x00AC25E2 -> dcal_vph_rgb_gain_bridge -> dcal_vph_rgb_gain_tramp (passes r4=disp)
 *   - 0x004C06EC -> dcal_vph_mtx2_bridge     -> dcal_vph_mtx2_tramp     (passes r4=disp)
 *   - 0x004C06FC -> dcal_vph_gamma_bridge    -> dcal_vph_gamma_tramp    (passes r4=disp)
 */
.syntax unified
.arch armv7-a
.thumb

.section .text.vfx_mlut_bridges,"ax",%progbits

.global dcal_cmd4000_main_bridge
.type dcal_cmd4000_main_bridge,%function
.thumb_func
dcal_cmd4000_main_bridge:
    ldr.w pc, 1f
    .balign 4
1:  .word dcal_cmd4000_main_tramp

.global dcal_cmd4000_pre_bridge
.type dcal_cmd4000_pre_bridge,%function
.thumb_func
dcal_cmd4000_pre_bridge:
    ldr.w pc, 1f
    .balign 4
1:  .word dcal_cmd4000_pre_tramp

.global dcal_vph_rgb_gain_bridge
.type dcal_vph_rgb_gain_bridge,%function
.thumb_func
dcal_vph_rgb_gain_bridge:
    ldr.w pc, 1f
    .balign 4
1:  .word dcal_vph_rgb_gain_tramp

.global dcal_vph_mtx2_bridge
.type dcal_vph_mtx2_bridge,%function
.thumb_func
dcal_vph_mtx2_bridge:
    ldr.w pc, 1f
    .balign 4
1:  .word dcal_vph_mtx2_tramp

.global dcal_vph_gamma_bridge
.type dcal_vph_gamma_bridge,%function
.thumb_func
dcal_vph_gamma_bridge:
    ldr.w pc, 1f
    .balign 4
1:  .word dcal_vph_gamma_tramp

.section .text.dcal_tramps,"ax",%progbits

.global dcal_cmd4000_main_tramp
.type dcal_cmd4000_main_tramp,%function
.thumb_func
dcal_cmd4000_main_tramp:
    push {r0, r1, r2, r3, ip, lr}
    bl dcal_is_req
    cbz r0, .Ldcal_main_chain
    ldr r0, [sp, #0]
    bl dcal_handle_cmd4000
    add sp, sp, #20
    pop {pc}
.Ldcal_main_chain:
    pop {r0, r1, r2, r3, ip, lr}
    ldr.w pc, 1f
    .balign 4
1:  .word og_gate_cmd4000_main_sym

.global dcal_cmd4000_pre_tramp
.type dcal_cmd4000_pre_tramp,%function
.thumb_func
dcal_cmd4000_pre_tramp:
    push {r0, r1, r2, r3, ip, lr}
    bl dcal_is_req
    cbz r0, .Ldcal_pre_chain
    movs r0, #0
    add sp, sp, #20
    pop {pc}
.Ldcal_pre_chain:
    pop {r0, r1, r2, r3, ip, lr}
    ldr.w pc, 1f
    .balign 4
1:  .word og_gate_cmd4000_pre_sym

/* 0x00AC25E2: bl 0x00AC7B6E(r0=R, r1=G, r2=B, r3=phys_ch), r4=logical_disp */
.global dcal_vph_rgb_gain_tramp
.type dcal_vph_rgb_gain_tramp,%function
.thumb_func
dcal_vph_rgb_gain_tramp:
    push {r4, lr}
    sub sp, sp, #8
    str r4, [sp, #0]
    bl dcal_hook_rgb_gain
    add sp, sp, #8
    pop {r4, pc}

/* 0x004C06EC: bl 0x00AC7BC0(r0=mtx9, r1=phys_ch), r4=logical_disp */
.global dcal_vph_mtx2_tramp
.type dcal_vph_mtx2_tramp,%function
.thumb_func
dcal_vph_mtx2_tramp:
    push {r4, lr}
    mov r2, r4
    bl dcal_hook_mtx2
    pop {r4, pc}

/* 0x004C06FC: bl 0x00AC7CC0(r0=gam49x3, r1=phys_ch), r4=logical_disp */
.global dcal_vph_gamma_tramp
.type dcal_vph_gamma_tramp,%function
.thumb_func
dcal_vph_gamma_tramp:
    push {r4, lr}
    mov r2, r4
    bl dcal_hook_gamma
    pop {r4, pc}
