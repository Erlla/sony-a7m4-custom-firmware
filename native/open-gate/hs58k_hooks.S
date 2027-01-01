.syntax unified
.arch armv7-a
.thumb
.section .text.k58_hooks,"ax",%progbits

.macro k58_bridge name,target
.global \name
.type \name,%function
.thumb_func
\name:
    ldr.w pc,1f
    .balign 4
1:  .word \target
.size \name,.-\name
.endm

k58_bridge k58_main_descriptor_bridge, k58_main_descriptor_tramp
k58_bridge k58_defaults_bridge,        k58_defaults_tramp
k58_bridge k58_log_index_bridge,       k58_log_index_tramp
k58_bridge k58_zaf_table_bridge,       k58_zaf_table_tramp
k58_bridge k58_zpd_range_bridge,       k58_zpd_range_tramp
k58_bridge k58_upm_mode_bridge,        k58_upm_mode_tramp
k58_bridge k58_upm_check_bridge,       k58_upm_check_tramp
k58_bridge k58_arfocus_window_bridge,  k58_arfocus_window_impl
k58_bridge k58_slvsec_policy_bridge,   k58_slvsec_policy_tramp
k58_bridge k58_lmb_100p_bridge,        k58_lmb_100p_tramp
k58_bridge k60_zpd_hw_table_bridge,    k60_zpd_hw_table_impl
k58_bridge k60_zpd_grid_desc_bridge,   k60_zpd_grid_desc_tramp
k58_bridge k60_zpd_area_desc_bridge,   k60_zpd_area_desc_tramp
k58_bridge k60_idt_aspect_r9_bridge,   k60_idt_aspect_r9_tramp
k58_bridge k60_idt_aspect_r5_bridge,   k60_idt_aspect_r5_tramp
k58_bridge k60_af_aspect_bridge,       k60_af_aspect_tramp

.section .text.k58_hooks_stream,"ax",%progbits

.global k58_main_descriptor_tramp
.type k58_main_descriptor_tramp,%function
.thumb_func
k58_main_descriptor_tramp:
    ldr r1,[r0]
    movw r2,#0x882
    cmp r1,r2
    it eq
    moveq.w r1,#0x880
    movw r2,#0x822
    cmp r1,r2
    it eq
    movweq r1,#0x821
    movw r2,#0x5220
    cmp r1,r2
    it eq
    movweq r1,#0x5002
    movw r2,#0x5020
    ldr pc,=0x25598f
.size k58_main_descriptor_tramp,.-k58_main_descriptor_tramp

.global k58_defaults_tramp
.type k58_defaults_tramp,%function
.thumb_func
k58_defaults_tramp:
    movw r1,#0x882
    cmp r0,r1
    it eq
    moveq.w r0,#0x880
    movw r1,#0x822
    cmp r0,r1
    it eq
    movweq r0,#0x821
    movw r1,#0x5220
    cmp r0,r1
    it eq
    movweq r0,#0x5002
    movw r1,#0x5020
    ldr pc,=0x2562e9
.size k58_defaults_tramp,.-k58_defaults_tramp

.global k58_log_index_tramp
.type k58_log_index_tramp,%function
.thumb_func
k58_log_index_tramp:
    cmp r0,#30
    it eq
    moveq r0,#9
    cmp r0,#31
    it eq
    moveq r0,#23
    cmp r0,#33
    it eq
    moveq r0,#5
    ldr r1,=0x104c6b0
    ldr pc,=0x89b9f3
.size k58_log_index_tramp,.-k58_log_index_tramp

.global k58_zaf_table_tramp
.type k58_zaf_table_tramp,%function
.thumb_func
k58_zaf_table_tramp:
    ldr r1,[r0]
    movw r2,#0x882
    cmp r1,r2
    beq 1f
    movw r2,#0x822
    cmp r1,r2
    beq 1f
    movw r2,#0x5220
    cmp r1,r2
    beq 1f
    movw r2,#0x501f
    ldr pc,=0x255feb
1:  ldrb r2,[r0,#8]
    ldrb r3,[r0,#9]
    orrs r2,r2,r3
    beq 2f
    movs r0,#0
    bx lr
2:  mov r0,r1
    b.w k58_zaf_sgc_table_ptr
.size k58_zaf_table_tramp,.-k58_zaf_table_tramp

.macro k58_e2_alias name,continuation
.global \name
.type \name,%function
.thumb_func
\name:
    movw r12,#0x882
    cmp r0,r12
    it eq
    moveq.w r0,#0x880
    movw r12,#0x822
    cmp r0,r12
    it eq
    movweq r0,#0x821
    movw r12,#0x5220
    cmp r0,r12
    it eq
    movweq r0,#0x5002
    push {r4-r7,lr}
    add r7,sp,#12
    ldr pc,=\continuation
.size \name,.-\name
.endm
k58_e2_alias k58_zpd_range_tramp,0x93d37f

.macro k58_e3_alias name,continuation
.global \name
.type \name,%function
.thumb_func
\name:
    movw r12,#0x882
    cmp r1,r12
    it eq
    moveq.w r1,#0x880
    movw r12,#0x822
    cmp r1,r12
    it eq
    movweq r1,#0x821
    push {r4-r7,lr}
    add r7,sp,#12
    ldr pc,=\continuation
.size \name,.-\name
.endm
k58_e3_alias k58_upm_mode_tramp,0x457ca1
k58_e3_alias k58_upm_check_tramp,0xa24e6d

.global k58_arfocus_orig_call
.type k58_arfocus_orig_call,%function
.thumb_func
k58_arfocus_orig_call:
    push {r4-r7,lr}
    add r7,sp,#12
    ldr pc,=0x9452c9
.size k58_arfocus_orig_call,.-k58_arfocus_orig_call

.global k58_slvsec_policy_tramp
.type k58_slvsec_policy_tramp,%function
.thumb_func
k58_slvsec_policy_tramp:
    ldr r0,=0x011d09e8
    ldr r0,[r0]
    movw r1,#0x882
    cmp r0,r1
    beq 1f
    ldr r0,=0x89965d
    blx r0
    ldr pc,=0x3459c1
1:  ldr pc,=0x3459e9
.size k58_slvsec_policy_tramp,.-k58_slvsec_policy_tramp

/* ImagerCtrl vtable[+0xFC] (0xC9831C -> stock 0x89ACCC): prevent OOB reads on
 * 30-entry ROM seamless-group table 0xFB401C for custom indices 30..33. */
.global k58_seamless_group_bridge
.type k58_seamless_group_bridge,%function
.thumb_func
k58_seamless_group_bridge:
    ldrb r1,[r1]
    ldrb r2,[r2]
    cmp r1,r2
    beq 1f
    cmp r1,#30
    bhs 2f
    cmp r2,#30
    bhs 2f
    ldr r0,=0x00fb401c
    ldr r1,[r0,r1,lsl #2]
    ldr r2,[r0,r2,lsl #2]
    cmp r1,r2
    beq 1f
2:  movs r0,#1
    bx lr
1:  movs r0,#0
    bx lr
.size k58_seamless_group_bridge,.-k58_seamless_group_bridge

/* 0x5220 (3.2K 100p) LMB/CutOut metadata enable at cp_UpdateLmbEnableFlags+0x8A (0x476066).
 * Clear a6[1]=0 strictly when active1_mode (0x011D0D28) == 0x5220; all other modes untouched.
 * Non-linking B entry because LR holds v7. */
.global k58_lmb_100p_tramp
.type k58_lmb_100p_tramp,%function
.thumb_func
k58_lmb_100p_tramp:
    cbz r1,1f
    push {r2,r4}
    ldr r4,=0x011d0d28
    ldr r4,[r4]
    movw r2,#0x5220
    cmp r4,r2
    it eq
    moveq r1,#0
    pop {r2,r4}
1:  strb.w r1,[r12,#1]
    ldr pc,=0x47606b
.size k58_lmb_100p_tramp,.-k58_lmb_100p_tramp

/* S35 4K 3:2 (0x0822) ZPD Movie S35 Table 3 31-row (65x31 @ y0=16) & IDT/AF aspect trampolines */
.global k60_zpd_grid_desc_tramp
.type k60_zpd_grid_desc_tramp,%function
.thumb_func
k60_zpd_grid_desc_tramp:
    push {r0,r1,r2,r3,r4,lr}
    bl k60_zpd_grid_desc_impl
    cbz r0,1f
    add sp,sp,#16
    pop {r4,pc}
1:  pop {r0,r1,r2,r3,r4,lr}
    push {r7,lr}
    mov r7,sp
    ldr pc,=0x00a3cc9b
.size k60_zpd_grid_desc_tramp,.-k60_zpd_grid_desc_tramp

.global k60_zpd_area_desc_tramp
.type k60_zpd_area_desc_tramp,%function
.thumb_func
k60_zpd_area_desc_tramp:
    push {r0,r1,r2,r3,r4,lr}
    bl k60_zpd_area_desc_impl
    cbz r0,1f
    add sp,sp,#16
    pop {r4,pc}
1:  pop {r0,r1,r2,r3,r4,lr}
    push {r4-r7,lr}
    add r7,sp,#12
    ldr pc,=0x00a3cc05
.size k60_zpd_area_desc_tramp,.-k60_zpd_area_desc_tramp

.global k60_idt_aspect_r9_tramp
.type k60_idt_aspect_r9_tramp,%function
.thumb_func
k60_idt_aspect_r9_tramp:
    push.w {r1-r4,r12,lr}
    mrs r4,apsr
    mov r0,r9
    bl k60_idt_aspect_impl
    msr apsr_nzcvqg,r4
    pop.w {r1-r4,r12,pc}
.size k60_idt_aspect_r9_tramp,.-k60_idt_aspect_r9_tramp

.global k60_idt_aspect_r5_tramp
.type k60_idt_aspect_r5_tramp,%function
.thumb_func
k60_idt_aspect_r5_tramp:
    push.w {r1-r4,r12,lr}
    mrs r4,apsr
    mov r0,r5
    bl k60_afwin_aspect_impl
    msr apsr_nzcvqg,r4
    pop.w {r1-r4,r12,pc}
.size k60_idt_aspect_r5_tramp,.-k60_idt_aspect_r5_tramp

.global k60_af_aspect_tramp
.type k60_af_aspect_tramp,%function
.thumb_func
k60_af_aspect_tramp:
    push.w {r1-r4,r12,lr}
    mrs r4,apsr
    bl k60_af_aspect_impl
    msr apsr_nzcvqg,r4
    pop.w {r1-r4,r12,pc}
.size k60_af_aspect_tramp,.-k60_af_aspect_tramp
.ltorg
.section .note.GNU-stack,"",%progbits
