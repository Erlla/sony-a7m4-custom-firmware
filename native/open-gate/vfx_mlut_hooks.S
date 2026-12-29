.syntax unified
.arch armv7-a
.thumb

.section .text.vfx_mlut_bridges,"ax",%progbits

.macro mlut_bridge name, target
.global \name
.type \name,%function
.thumb_func
\name:
    ldr.w pc, 1f
    .balign 4
1:  .word \target
.endm

mlut_bridge k60_mlut_boot_bridge,         k60_mlut_boot_tramp
mlut_bridge k60_mlut_pre_bridge,          k60_mlut_pre
mlut_bridge k60_mlut_lookname_bridge,     k60_mlut_lookname
mlut_bridge k60_mlut_ei_gain_bridge,      k60_mlut_ei_gain
mlut_bridge k60_mlut_user_lut_bridge,     k60_mlut_user_lut
mlut_bridge k60_mlut_off_bridge,          k60_mlut_off
mlut_bridge k60_mlut_frame_bridge,        k60_mlut_frame_tramp
mlut_bridge k60_mlut_preserve_bridge,     k60_mlut_preserve_tramp
mlut_bridge k60_mlut_preserve_e8e_bridge, k60_mlut_preserve_e8e_tramp
mlut_bridge k60_mlut_uipc_bridge,         k60_mlut_uipc_tramp

.section .text.vfx_mlut_tramps,"ax",%progbits

.balign 4
.global k60_mlut_boot_tramp
.type k60_mlut_boot_tramp,%function
.thumb_func
k60_mlut_boot_tramp:
    push {r4, lr}
    ldr r4, 1f
    blx r4              /* original sub_AD71A6 */
    bl k60_mlut_boot_init
    pop {r4, pc}
    .balign 4
1:  .word 0x00AD71A7

/* Hook at 0xA9520A (BL sub_A93DEE): r0=v13, r1=ch, r5=a1 */
.balign 4
.global k60_mlut_frame_tramp
.type k60_mlut_frame_tramp,%function
.thumb_func
k60_mlut_frame_tramp:
    push {r0, r1, r2, r3, r4, lr}
    mov r2, r5
    bl k60_mlut_frame_apply /* k60_mlut_frame_apply(v13, ch, a1) */
    pop {r0, r1, r2, r3, r4, lr}
    ldr.w pc, 1f        /* tail-call original sub_A93DEE(v13, ch) */
    .balign 4
1:  .word 0x00A93DEF

/* Hook at 0xA97E7A (BL sub_A929FE): r0=a1, r1=ch */
.balign 4
.global k60_mlut_preserve_tramp
.type k60_mlut_preserve_tramp,%function
.thumb_func
k60_mlut_preserve_tramp:
    push {r0, r1, r2, r3, r4, lr}
    bl k60_mlut_preserve_bits /* k60_mlut_preserve_bits(a1, ch) */
    pop {r0, r1, r2, r3, r4, lr}
    ldr.w pc, 1f        /* tail-call original sub_A929FE(a1, ch) */
    .balign 4
1:  .word 0x00A929FF

/* Hook at 0xA97EA0 (BL sub_A939E0 inside sub_A97E8E): r0=a1+0x264, r1=ch */
.balign 4
.global k60_mlut_preserve_e8e_tramp
.type k60_mlut_preserve_e8e_tramp,%function
.thumb_func
k60_mlut_preserve_e8e_tramp:
    push {r0, r1, r2, r3, r4, lr}
    bl k60_mlut_preserve_bits_sub /* k60_mlut_preserve_bits_sub(a1+0x264, ch) */
    pop {r0, r1, r2, r3, r4, lr}
    ldr.w pc, 1f        /* tail-call original sub_A939E0(a1+0x264, ch) */
    .balign 4
1:  .word 0x00A939E1

/* Hook at 0xA64ACA (BL sub_A64B04 inside Task 160): r0=msg */
.balign 4
.global k60_mlut_uipc_tramp
.type k60_mlut_uipc_tramp,%function
.thumb_func
k60_mlut_uipc_tramp:
    ldr r1, [r0]
    ldr r2, 1f
    cmp r1, r2
    beq 2f
    ldr r2, 4f
    cmp r1, r2
    beq 5f
    ldr.w pc, 3f        /* tail-call original sub_A64B04(msg) */
2:  b.w k60_mlut_uipc_ctl
5:  b.w k60_mlut_config_enable
    .balign 4
1:  .word 0x4C555431
3:  .word 0x00A64B05
4:  .word 0x4C334443    /* MLUT_CONFIG_ENABLE */

.section .note.GNU-stack,"",%progbits
