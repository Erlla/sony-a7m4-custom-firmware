.syntax unified
.arch armv7-a
.thumb

.section .text.vfx_mlut_bridges,"ax",%progbits

.global k60_mlut_boot_bridge
.type k60_mlut_boot_bridge,%function
.thumb_func
k60_mlut_boot_bridge:
    push {r4, lr}
    ldr r4, 1f
    blx r4              /* original sub_AD71A6 */
    ldr r4, 2f
    blx r4              /* k60_mlut_boot_init */
    pop {r4, pc}
    .balign 4
1:  .word 0x00AD71A7
2:  .word k60_mlut_boot_init

.global k60_mlut_pre_bridge
.type k60_mlut_pre_bridge,%function
.thumb_func
k60_mlut_pre_bridge:
    ldr.w pc, 1f
    .balign 4
1:  .word k60_mlut_pre

.global k60_mlut_lookname_bridge
.type k60_mlut_lookname_bridge,%function
.thumb_func
k60_mlut_lookname_bridge:
    ldr.w pc, 1f
    .balign 4
1:  .word k60_mlut_lookname

.global k60_mlut_ei_gain_bridge
.type k60_mlut_ei_gain_bridge,%function
.thumb_func
k60_mlut_ei_gain_bridge:
    ldr.w pc, 1f
    .balign 4
1:  .word k60_mlut_ei_gain

.global k60_mlut_user_lut_bridge
.type k60_mlut_user_lut_bridge,%function
.thumb_func
k60_mlut_user_lut_bridge:
    ldr.w pc, 1f
    .balign 4
1:  .word k60_mlut_user_lut

.global k60_mlut_off_bridge
.type k60_mlut_off_bridge,%function
.thumb_func
k60_mlut_off_bridge:
    ldr.w pc, 1f
    .balign 4
1:  .word k60_mlut_off

/* Hook at 0xA9520A (BL sub_A93DEE): r0=v13, r1=ch, r5=a1 */
.global k60_mlut_frame_bridge
.type k60_mlut_frame_bridge,%function
.thumb_func
k60_mlut_frame_bridge:
    push {r0, r1, r2, r3, r4, lr}
    mov r2, r5
    ldr r4, 1f
    blx r4              /* k60_mlut_frame_apply(v13, ch, a1) */
    pop {r0, r1, r2, r3, r4, lr}
    ldr.w pc, 2f        /* tail-call original sub_A93DEE(v13, ch) */
    .balign 4
1:  .word k60_mlut_frame_apply
2:  .word 0x00A93DEF

/* Hook at 0xA97E7A (BL sub_A929FE): r0=a1, r1=ch */
.global k60_mlut_preserve_bridge
.type k60_mlut_preserve_bridge,%function
.thumb_func
k60_mlut_preserve_bridge:
    push {r0, r1, r2, r3, r4, lr}
    ldr r4, 1f
    blx r4              /* k60_mlut_preserve_bits(a1, ch) */
    pop {r0, r1, r2, r3, r4, lr}
    ldr.w pc, 2f        /* tail-call original sub_A929FE(a1, ch) */
    .balign 4
1:  .word k60_mlut_preserve_bits
2:  .word 0x00A929FF

/* Hook at 0xA97EA0 (BL sub_A939E0 inside sub_A97E8E): r0=a1+0x264, r1=ch */
.global k60_mlut_preserve_e8e_bridge
.type k60_mlut_preserve_e8e_bridge,%function
.thumb_func
k60_mlut_preserve_e8e_bridge:
    push {r0, r1, r2, r3, r4, lr}
    ldr r4, 1f
    blx r4              /* k60_mlut_preserve_bits_sub(a1+0x264, ch) */
    pop {r0, r1, r2, r3, r4, lr}
    ldr.w pc, 2f        /* tail-call original sub_A939E0(a1+0x264, ch) */
    .balign 4
1:  .word k60_mlut_preserve_bits_sub
2:  .word 0x00A939E1

/* Hook at 0xA64ACA (BL sub_A64B04 inside Task 160): r0=msg */
.global k60_mlut_uipc_bridge
.type k60_mlut_uipc_bridge,%function
.thumb_func
k60_mlut_uipc_bridge:
    ldr r1, [r0]
    ldr r2, 1f
    cmp r1, r2
    beq 2f
    ldr r2, 5f
    cmp r1, r2
    beq 6f
    ldr.w pc, 3f        /* tail-call original sub_A64B04(msg) */
2:
    ldr.w pc, 4f        /* tail-call k60_mlut_uipc_ctl(msg) */
    .balign 4
1:  .word 0x4C555431
3:  .word 0x00A64B05
4:  .word k60_mlut_uipc_ctl
5:  .word 0x4C334443    /* MLUT_CONFIG_ENABLE */
6:  ldr.w pc, 7f
    .balign 4
7:  .word k60_mlut_config_enable

.section .note.GNU-stack,"",%progbits
