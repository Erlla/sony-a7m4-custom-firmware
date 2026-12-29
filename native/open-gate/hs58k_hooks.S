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
    movw r2,#0x501f
    ldr pc,=0x255feb
1:  ldrb r2,[r0,#8]
    ldrb r3,[r0,#9]
    orrs r2,r2,r3
    beq 2f
    movs r0,#0
    bx lr
2:  b.w k58_zaf_sgc_table_ptr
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
.ltorg
.section .note.GNU-stack,"",%progbits
