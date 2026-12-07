.syntax unified
.thumb
.text
.global r323_prepare_gate,r323_prepare_open_gate,r323_channel_gate,r323_seal_gate
.global r340_deferred_release_hot,r346_stp_set_func_hot
.global r346_tdl_trig_hot,r347_tdl_param_hot,r346_dst_multi_hot
.global r347_vfx_submit_hot,r346_vfx_isr_hot,r348_post_4455a4_hot
.global r349_sgc_5002_hot,r349_cancel_l2_hot,r349_param_l2_hot,r349_sync_emerg_hot
.global r351_stage0_hot
.thumb_func
r323_prepare_gate:
    push {r4,lr}
    sub sp,sp,#8
    str r4,[sp]
    bl r323_prepare
    add sp,sp,#8
    pop {r4,pc}
.thumb_func
r323_prepare_open_gate:
    cbnz r0,.Lopen_non_ch0
    push {r4,lr}
    sub sp,sp,#8
    str r4,[sp]
    movw r3,#0x724b
    movt r3,#0x014f
    bl r323_prepare
    add sp,sp,#8
    pop {r4,pc}
.Lopen_non_ch0:
    /* R350 Bug #1: for IMYCO1 (channel == 1, LCD preview) on 0x5002 targets, trim disp_w/disp_w2
     * 3840 -> 3824 while keeping aligned_w = 3840 (4800 B pitch) for a 16 px VFY filter right margin.
     */
    cmp r0,#1
    bne .Lopen_passthrough
    push {r0-r3,r12,lr}
    mov r0,r2
    mov r1,r4
    bl r350_patch_imyco1_desc
    pop {r0-r3,r12,lr}
.Lopen_passthrough:
    b.w native_prepare_open
.thumb_func
r323_channel_gate:
    push {r1-r4,r12,lr}
    mov r0,r5
    bl r323_channel
    pop {r1-r4,r12,pc}
.thumb_func
r323_seal_gate:
    mov r2,r6
    ldr r3,[sp,#0xa8]
    b.w r323_seal
.thumb_func
r340_deferred_release_hot:
    push {r0-r3,r12,lr}
    bl r339_hold_io_by_mh
    pop {r0-r3,r12,lr}
    b.w original_deferred_release
.thumb_func
r346_stp_set_func_hot:
    mov r2,r9
    b.w r346_stp_set_func
.thumb_func
r346_tdl_trig_hot:
    /* Caller 0x4578fe: r0=tdl_id, r1=trig0, r2=trig1, r4=img+0x10a8, [sp+0x34]=l1_strm, [sp+0x30]=l2_strm. */
    ldr r3,[sp,#0x34]
    ldr r12,[sp,#0x30]
    push {r4,lr}
    sub sp,sp,#8
    str r3,[sp,#0]
    str r12,[sp,#4]
    mov r3,r4
    bl r346_tdl_set_trig
    add sp,sp,#8
    pop {r4,pc}
.thumb_func
r347_tdl_param_hot:
    /* Caller 0x457b30: r0=tdl_id, r1=mode, r2=in0, r3=in1 + 4 stack args [orig_sp+0..12]. */
    push {r4,r5,r6,lr}
    sub sp,sp,#16
    ldr r12,[sp,#32]
    str r12,[sp,#0]
    ldr r12,[sp,#36]
    str r12,[sp,#4]
    ldr r12,[sp,#40]
    str r12,[sp,#8]
    ldr r12,[sp,#44]
    str r12,[sp,#12]
    mov r4,r1
    mov r5,r0
    bl native_tdl_set_param
    mov r1,r4
    mov r2,r5
    bl r347_record_tdl_param
    add sp,sp,#16
    pop {r4,r5,r6,pc}
.thumb_func
r346_dst_multi_hot:
    /* Caller 0x4563da: 4 reg args + 4 stack args [orig_sp+0..12]; r9 (sb) == img + 0xb30 in all 4 StartDst callers. */
    push {r4,lr}
    sub sp,sp,#16
    ldr r12,[sp,#24]
    str r12,[sp,#0]
    ldr r12,[sp,#28]
    str r12,[sp,#4]
    ldr r12,[sp,#32]
    str r12,[sp,#8]
    ldr r12,[sp,#36]
    str r12,[sp,#12]
    bl native_dst_multi
    mov r1,r9
    bl r346_record_dst_multi
    add sp,sp,#16
    pop {r4,pc}
.thumb_func
r347_vfx_submit_hot:
    /* Caller 0x458982: r0=ctx (= r7 - 0x30), r1=c0, r2=c1, r3=c2 + stack args [orig_sp+0]=c3, [orig_sp+4]=hdl_ptr.
     * In StartVfx (0x45897e: sub r0, r7, #0x30), [r7, #0x10] is caller's dest_wh_ptr (img+0x164 or img+0x168).
     * Total stack frame = 24 (push {r4-r8,lr}) + 24 (sub sp,#24) = 48 B (8-byte aligned).
     */
    push {r4,r5,r6,r7,r8,lr}
    sub sp,sp,#24
    movs r8,#0
    sub r12,r7,r0
    cmp r12,#0x30
    bne 1f
    ldr r8,[r7,#0x10]
1:
    mov r4,r0
    mov r5,r1
    mov r6,r2
    mov r7,r3
    ldr r3,[sp,#52]
    bl r347_pre_vfx_submit
    str r0,[sp,#16]
    ldr r12,[sp,#48]
    str r12,[sp,#0]
    ldr r12,[sp,#52]
    str r12,[sp,#4]
    ldr r12,[sp,#56]
    str r12,[sp,#8]
    ldr r12,[sp,#60]
    str r12,[sp,#12]
    mov r0,r4
    mov r1,r5
    mov r2,r6
    mov r3,r7
    bl native_vfx_submit
    ldr r1,[sp,#16]
    mov r2,r5
    mov r3,r8
    bl r347_record_vfx_submit
    add sp,sp,#24
    pop {r4,r5,r6,r7,r8,pc}
.thumb_func
r346_vfx_isr_hot:
    /* Caller 0xa94dca: r0 = r4 = VFX core (0..3). Returns 0 iff completion IRQ was asserted. */
    push {r4,lr}
    bl native_vfx_isr_status
    cbnz r0,1f
    mov r0,r4
    bl r346_record_vfx_isr
    movs r0,#0
1:
    pop {r4,pc}
.thumb_func
r348_post_4455a4_hot:
    /* Caller 0x44599a (inside 0x4455a4):
     * r0..r3 + [orig_sp+0] are args to native_6c618c (0x6c618c).
     * Callee-saved r6 = active/desc bank (LIVE+0x20 or LIVE+0x6a8), sl (r10) = LIVE+0xae4.
     * Frame = 8 (push) + 8 (sub) = 16 B (8-byte aligned).
     */
    push {r4,lr}
    sub sp,sp,#8
    ldr r12,[sp,#16]
    str r12,[sp,#0]
    bl native_6c618c
    mov r4,r0
    mov r0,r6
    mov r1,sl
    mov r2,r4
    bl r348_post_4455a4
    mov r0,r4
    add sp,sp,#8
    pop {r4,pc}
.thumb_func
r349_sgc_5002_hot:
    /* Entered via b.w from 0x255a74 inside leaf fn 0x255988 (mode==0x5002, cm==0, f0c==0, f0d==0).
     * LR is caller of 0x255988 (0x1110a1 for R297, or 0x6c5d33..0x6c62a9 for SGC accessors).
     * Push 6 regs (24 B, 8-byte aligned), call r349_sgc_5002(lr), return result in r0.
     */
    push {r1-r4,r12,lr}
    mov r0,lr
    bl r349_sgc_5002
    pop {r1-r4,r12,pc}
.thumb_func
r349_cancel_l2_hot:
    /* Entered via b.w from 0xa2396a (r0 = img, LR = Stage-2 cancel callsite).
     * Push 6 regs (24 B, 8-byte aligned), record telemetry, then resume via r349_cancel_l2_cold.
     */
    push {r0-r3,r12,lr}
    mov r1,lr
    bl r349_record_cancel_l2
    pop {r0-r3,r12,lr}
    b.w r349_cancel_l2_cold
.thumb_func
r349_param_l2_hot:
    /* Caller 0x454168 (ParamSetL2 -> 0x6c5476): 4 reg args + 3 stack args [orig_sp+0..8] (copy 4 words).
     * Frame = push {r4,lr} (8 B) + sub sp,#16 (16 B) = 24 B (8-byte aligned).
     */
    push {r4,lr}
    sub sp,sp,#16
    ldr r12,[sp,#24]
    str r12,[sp,#0]
    ldr r12,[sp,#28]
    str r12,[sp,#4]
    ldr r12,[sp,#32]
    str r12,[sp,#8]
    ldr r12,[sp,#36]
    str r12,[sp,#12]
    bl native_param_l2
    bl r349_record_param_l2
    add sp,sp,#16
    pop {r4,pc}
.thumb_func
r349_sync_emerg_hot:
    /* Callers 0x43a56e (line 0x37e Slot alloc) & 0x43a5e0 (line 0x399 STP alloc) -> 0x44488c(r0, r1, r2=line).
     * Frame = push {r4,lr} (8 B, 8-byte aligned).
     */
    push {r4,lr}
    mov r4,r2
    bl native_sync_emerg
    mov r1,r4
    bl r349_record_sync_emerg
    pop {r4,pc}
.thumb_func
r351_stage0_hot:
    /* Caller 0x43967e (stage[0] of 0x4394a8 Movie pipeline -> bl #0xa0021c):
     * native_a0021c takes no args and returns 1 (run) or 0 (skip -> 0x439bc2 -> return 5).
     * Callee-saved fp (r11) = ImageParam *img (0x4311f0 already set +0x4b8 mode & +0xfe8 delay),
     * callee-saved r5 = live 24-bit cur_vd (loaded at 0x43966e).
     * Frame = push {r4,lr} (8 B, 8-byte aligned).
     */
    push {r4,lr}
    bl native_a0021c
    cbz r0,1f
    mov r0,r11
    mov r1,r5
    bl r351_stage0_check
1:
    pop {r4,pc}
