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
mlut_bridge k60_mlut_preserve_e8e_bridge,  k60_mlut_preserve_e8e_tramp
mlut_bridge k60_mlut_preserve_37b0_bridge, k60_mlut_preserve_37b0_tramp
mlut_bridge k60_isp_color_mutex_bridge,    k60_isp_color_mutex_tramp
mlut_bridge k60_mlut_uipc_bridge,          k60_mlut_uipc_tramp

/* Hook at 0xA252CE inside MLUT_RESET (BL ddl_VfxClose @ 0xA940DC), plus hooks at
 * 0x00A940DC (ddl_VfxClose) & 0x00A94ACA (ddl_VfxTransferClose), with compact Thumb-2
 * 4-core SMP Dekker helpers (LDREX/STREX MLUT_CLOSING nesting counter + 1100-tick drain)
 * placed directly in .text.vfx_mlut_bridges (.cp_ext_text) for 0 veneers & compact size. */
.balign 4
.global k60_mlut_on_reset
.type k60_mlut_on_reset,%function
.thumb_func
k60_mlut_on_reset:
    mrs r3, cpsr
    cpsid i
    ldr r0, .Lmlut_gen_va        /* 0x01567FD4: +0=GEN, +4=DRAIN, +12=CAM_HANDLE, +36=BUSY, +40=CLOSING */
    ldr r1, [r0]
    adds r1, #1
    str r1, [r0]
    movs r2, #0
    str r2, [r0, #4]
    str r2, [r0, #12]
    ldr r1, .Lmlut_pre_hdl_va    /* 0x01566018 = MLUT_PRE_HANDLE */
    str r2, [r1]
    dsb sy
    msr cpsr_c, r3
    /* Fall through directly into k60_mlut_close_enter */
.global k60_mlut_close_enter
.type k60_mlut_close_enter,%function
.thumb_func
k60_mlut_close_enter:
    push {r4, r5, r6, lr}
    ldr r4, .Lmlut_gen_va        /* +36=MLUT_T160_BUSY (0x01567FF8), +40=MLUT_CLOSING (0x01567FFC) */
1:  ldrex r1, [r4, #40]
    adds r1, #1
    strex r2, r1, [r4, #40]
    cmp r2, #0
    bne 1b
    dsb sy
    movw r5, #1100
    ldr r6, .Lmlut_os_sleep_va   /* 0x0055BAF4 ARM-mode OS_Sleep (bit0=0!) */
2:  ldr r0, [r4, #36]            /* 0x01567FF8 = MLUT_T160_BUSY */
    cbz r0, 3f
    movs r0, #1
    blx r6
    subs r5, #1
    bne 2b
3:  pop {r4, r5, r6, pc}

/* Preserves r0 (return value of ddl_VfxClose / ddl_VfxTransferClose)! */
.global k60_mlut_close_leave
.type k60_mlut_close_leave,%function
.thumb_func
k60_mlut_close_leave:
    dsb sy
    ldr r3, .Lmlut_gen_va
1:  ldrex r1, [r3, #40]
    cbz r1, 2f
    subs r1, #1
    strex r2, r1, [r3, #40]
    cmp r2, #0
    bne 1b
    dsb sy
    bx lr
2:  clrex
    bx lr

.global k60_mlut_reset_bridge
.type k60_mlut_reset_bridge,%function
.global k60_mlut_reset_tramp
.type k60_mlut_reset_tramp,%function
.thumb_func
k60_mlut_reset_bridge:
k60_mlut_reset_tramp:
    push {r0, r1, r2, r3, r4, lr}
    bl k60_mlut_on_reset
    ldmia sp, {r0, r1, r2, r3}
    ldr r4, .Lvfx_close_entry
    blx r4              /* ddl_VfxClose (0x00A940DD) */
    b .Lvfx_close_epilogue

.global k60_mlut_vfx_close_bridge
.type k60_mlut_vfx_close_bridge,%function
.global k60_mlut_vfx_close_tramp
.type k60_mlut_vfx_close_tramp,%function
.thumb_func
k60_mlut_vfx_close_bridge:
k60_mlut_vfx_close_tramp:
    push {r0, r1, r2, r3, r4, lr}
    ldr r4, .Lvfx_close_resume
    b .Lvfx_close_common

.global k60_mlut_vfx_xfer_close_bridge
.type k60_mlut_vfx_xfer_close_bridge,%function
.global k60_mlut_vfx_xfer_close_tramp
.type k60_mlut_vfx_xfer_close_tramp,%function
.thumb_func
k60_mlut_vfx_xfer_close_bridge:
k60_mlut_vfx_xfer_close_tramp:
    push {r0, r1, r2, r3, r4, lr}
    ldr r4, .Lvfx_xfer_close_resume
.Lvfx_close_common:
    bl k60_mlut_close_enter
    ldmia sp, {r0, r1, r2, r3}
    bl .Lvfx_close_orig
.Lvfx_close_epilogue:
    bl k60_mlut_close_leave      /* preserves r0! */
    add sp, sp, #16
    pop {r4, pc}
.Lvfx_close_orig:
    push {r4, r5, r6, r7, lr}
    add r7, sp, #12
    bx r4
    .balign 4
.Lmlut_gen_va:
    .word 0x01567FD4
.Lmlut_pre_hdl_va:
    .word 0x01566018
.Lmlut_os_sleep_va:
    .word 0x0055BAF4
.Lvfx_close_entry:
    .word 0x00A940DD
.Lvfx_close_resume:
    .word 0x00A940E1
.Lvfx_xfer_close_resume:
    .word 0x00A94ACF

.section .text.vfx_mlut_tramps,"ax",%progbits

/* Hook at 0xA93856 inside sub_A937B0 (unhooked VFX_SH1100_TBL[ch]=0x10100169 writer) */
.balign 4
.global k60_mlut_preserve_37b0_tramp
.type k60_mlut_preserve_37b0_tramp,%function
.thumb_func
k60_mlut_preserve_37b0_tramp:
    mrs r5, cpsr
    cpsid i
    cmp r4, #4
    bhs .L37b0_store
    ldr.w ip, [r6, r4, lsl #2]
    tst.w ip, #0x00200000
    beq .L37b0_store
    bic.w r1, r1, #0x10200000
    and.w ip, ip, #0x10200000
    orr.w r1, r1, ip
.L37b0_store:
    str r1, [sp, #4]
    str r1, [r0, r3]
    str.w r1, [r6, r4, lsl #2]
    dsb sy
    msr cpsr_c, r5
    ldr.w pc, 1f        /* resume at 0x00A93862 (mov r1, r4; dummy readback; dsb sy) */
    .balign 4
1:  .word 0x00A93863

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

/* Hook at 0x0023195A (ISP color selector, immediately after P3 0x00231956 -> 0x00ba5c84):
 * Displaced: ldr.w ip, [fp, #0x204] (dbf8 04c2)
 * Live: fp=g, sb=out_sb, lr=resolved CL (0xFF=OFF, 0xE0=XASTIA, etc.). ip & APSR are dead!
 * Enforces strict mutual exclusion on g[+0x200] (PP_Mode / pp_enable):
 *   - pp_enable != 0 -> force lr = 0xFF (CL OFF), load ip = [fp, #0x204] (PP color_mode)
 *   - pp_enable == 0 -> preserve lr (CL / XASTIA), force ip = 0 (ignore stale PP color_mode) */
.balign 4
.global k60_isp_color_mutex_tramp
.type k60_isp_color_mutex_tramp,%function
.thumb_func
k60_isp_color_mutex_tramp:
    ldr.w ip, [fp, #0x200]
    cmp.w ip, #0
    beq .Lisp_pp_off
    mov.w lr, #0xff
    ldr.w ip, [fp, #0x204]
.Lisp_pp_off:
    ldr.w pc, 1f        /* resume at 0x0023195E (cmp.w lr, #0xff) */
    .balign 4
1:  .word 0x0023195F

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
    b.w k60_mlut_exec_cmd_hook
2:  b.w k60_mlut_uipc_ctl
5:  b.w k60_mlut_config_enable
    .balign 4
1:  .word 0x4C555431
4:  .word 0x4C334443    /* MLUT_CONFIG_ENABLE */

.section .note.GNU-stack,"",%progbits
