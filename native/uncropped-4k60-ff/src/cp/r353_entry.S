.syntax unified
.cpu cortex-a9
.thumb
.section .r320_entry,"ax",%progbits
.balign 4
.global r320_call_multi,r320_get_job,r320_rollback_hook
.thumb_func
r320_call_multi:
    /* Preserve original StartMulti SP, outgoing stack args and saved LR. */
    push {r0,r1}
    ldr r0,[sp,#32]
    ldr r1,=0x311ca110
    cmp r0,r1
    bne 1f
    ldr r0,[sp,#36]
    cbnz r0,1f
    pop {r0,r1}
    movs r0,#1
    bx lr
1:  pop {r0,r1}
    b.w native_multi

.macro observe stage
    push.w {r0-r12,lr}
    ldr r0,[sp,#156]
    ldr r1,=0x127deb
    cmp r0,r1
    bne 9f
    add r0,sp,#184
    mov r1,sp
    add r2,sp,#56
    movs r3,#\stage
    bl native_stage
9:  pop.w {r0-r12,lr}
.endm
.thumb_func
r320_get_job:
    observe 1
    push {r0-r3,r12,lr}
    ldr r0,[sp,#124]
    ldr r1,=0x127deb
    cmp r0,r1
    bne 2f
    ldr r0,=0xa8670b
    cmp r2,r0
    bne 2f
    ldr r1,[sp]
    ldr r2,[sp,#4]
    mov r3,r4
    add r0,sp,#152
    bl r320_get
    str r0,[sp]
    pop {r0-r3,r12,lr}
    b 3f
2:  pop {r0-r3,r12,lr}
    blx r2
3:  observe 2
    mov r8,r0
    b.w get_return
.thumb_func
r320_rollback_hook:
    push {r0-r3,r12,lr}
    ldr r0,[sp,#124]
    ldr r1,=0x127deb
    cmp r0,r1
    bne 4f
    ldr r1,[sp]
    ldr r2,[sp,#64]
    add r0,sp,#152
    bl r320_rollback
    str r0,[sp]
    pop {r0-r3,r12,lr}
    bx lr
4:  pop {r0-r3,r12,lr}
    b.w native_rollback
.ltorg

/* Resident .r320_worker_gate (0x11b7bc..0x11b800, 68 B exact, permanent RX XN=0 AP=7, prefix-CRC):
 * Holds r320_worker_gate (36 B) + 4 x 8 B table-indexed gates = 68 B behind .Lready.
 */
.section .r320_worker_gate,"ax",%progbits
.balign 4
.global r320_worker_gate,r346_mdt_send_gate,r346_stp_set_func_gate
.global r347_vfx_validate_gate,r348_post_4455a4_gate
.thumb_func
r320_worker_gate:
    push {r12,lr}
    adr.w r12,.Lworker_pair
    b.w .Lready
.balign 4
.Lworker_pair: .word .Lworker_cold,r320_worker
.thumb_func
.Lworker_cold:
    pop {r12,lr}
    cmp r0,#6
    bls 1f
    b.w worker_failed_branch
1:
    b.w worker_switch
.balign 4
.thumb_func
r346_mdt_send_gate:
    mov.w r12,#40
    b.w .Lr346_dispatch
.thumb_func
r346_stp_set_func_gate:
    mov.w r12,#48
    b.w .Lr346_dispatch
.thumb_func
r347_vfx_validate_gate:
    mov.w r12,#56
    b.w .Lr346_dispatch
.thumb_func
r348_post_4455a4_gate:
    mov.w r12,#64
    b.w .Lr346_dispatch

/* Resident .r349_cold (0x11a4a8..0x11a4c0, 24 B exact, permanent RX 0x118000..0x11b000, prefix-CRC):
 * Holds cold-boot fallback thunks for 0x255a74 & 0xa2396a (2 x 8 B) + r349_sgc_5002_gate (8 B).
 */
.section .r349_cold,"ax",%progbits
.balign 4
.global r349_sgc_5002_cold,r349_cancel_l2_cold,r349_sgc_5002_gate
.thumb_func
r349_sgc_5002_cold:
    movw r0,#0x1a48
    b.w native_255a78
.thumb_func
r349_cancel_l2_cold:
    ldr.w r1,[r0,#0x8f4]
    b.w native_a2396e
.thumb_func
r349_sgc_5002_gate:
    mov.w r12,#72
    b.w .Lr346_dispatch

/* Resident .r351_gate (0x11ae24..0x11ae30, 12 B exact, permanent RX 0x118000..0x11b000, prefix-CRC):
 * Pure zero alignment padding after 0x11ae22 (pop {r4-r7,pc}) and before 0x11ae30.
 * Guards 0x43967e (stage[0] bl #0xa0021c) behind .Lready using r351_stage0_pair in .r320_gates.
 */
.section .r351_gate,"ax",%progbits
.balign 4
.global r351_stage0_gate
.thumb_func
r351_stage0_gate:
    ldr.w r12,.Lr351_pair_ptr
    b.w .Lready
.balign 4
.Lr351_pair_ptr:
    .word r351_stage0_pair

/* Resident .r349_gates (0x11afe8..0x11b000, 24 B exact, permanent RX 0x118000..0x11b000, prefix-CRC):
 * Holds 3 x 8 B table-indexed Stage-2 freeze telemetry gates behind .Lready.
 */
.section .r349_gates,"ax",%progbits
.balign 4
.global r349_cancel_l2_gate,r349_param_l2_gate,r349_sync_emerg_gate
.thumb_func
r349_cancel_l2_gate:
    mov.w r12,#80
    b.w .Lr346_dispatch
.thumb_func
r349_param_l2_gate:
    mov.w r12,#88
    b.w .Lr346_dispatch
.thumb_func
r349_sync_emerg_gate:
    mov.w r12,#96
    b.w .Lr346_dispatch

/* Resident .r346_gates (0x11b6d4..0x11b700, 44 B, permanent RX XN=0 AP=7, prefix-CRC covered):
 * 5 x 6 B compact .Lready-guarded gates sharing a 16 B table-indexed dispatcher pointing to
 * .r346_gate_table (0x125f94..0x126000, 108 B = 13 pairs, readable from cold boot, extended-CRC covered).
 */
.section .r346_gates,"ax",%progbits
.balign 4
.global r346_tdl_trig_gate,r346_tdl_param_gate,r346_dst_multi_gate
.global r346_vfx_submit_gate,r346_vfx_isr_gate
.thumb_func
r346_tdl_trig_gate:
    mov.w r12,#0
    b.n .Lr346_dispatch
.thumb_func
r346_tdl_param_gate:
    mov.w r12,#8
    b.n .Lr346_dispatch
.thumb_func
r346_dst_multi_gate:
    mov.w r12,#16
    b.n .Lr346_dispatch
.thumb_func
r346_vfx_submit_gate:
    mov.w r12,#24
    b.n .Lr346_dispatch
.thumb_func
r346_vfx_isr_gate:
    mov.w r12,#32
.Lr346_dispatch:
    push {r0}
    ldr r0,.Lr346_tbl
    add r12,r12,r0
    pop {r0}
    b.w .Lready
.balign 4
.Lr346_tbl:
    .word r346_gate_table

.section .r346_gate_table,"a",%progbits
.balign 4
.global r346_gate_table
r346_gate_table:
    .word native_tdl_set_trig,r346_tdl_trig_hot
    .word native_tdl_set_param,r347_tdl_param_hot
    .word native_dst_multi,r346_dst_multi_hot
    .word native_vfx_submit,r347_vfx_submit_hot
    .word native_vfx_isr_status,r346_vfx_isr_hot
    .word native_mdt_send,r346_mdt_send
    .word native_stp_set_func,r346_stp_set_func_hot
    .word native_vfx_validate_4232,r347_vfx_validate
    .word native_6c618c,r348_post_4455a4_hot
    .word r349_sgc_5002_cold,r349_sgc_5002_hot
    .word r349_cancel_l2_cold,r349_cancel_l2_hot
    .word native_param_l2,r349_param_l2_hot
    .word native_sync_emerg,r349_sync_emerg_hot

.section .r320_entry,"ax",%progbits
.thumb_func
r320_worker:
    pop {r12,lr}
    push.w {r0-r12,lr}
    mov r1,r0
    ldr r0,[r4]
    bl r320_failed
    pop.w {r0-r12,lr}
    cmp r0,#6
    bls 1f
    b.w worker_failed_branch
1:
    b.w worker_switch

.section .r320_gates,"ax",%progbits
.balign 4
.global r320_release_gate,r320_stop_gate,r340_deferred_release_gate,r320_ready_entry
.global original_release,original_stop,original_deferred_release,r351_stage0_pair
.thumb_func
r320_release_gate:
    adr.w r12,.Lrelease_pair
    b .Lready
.thumb_func
r340_deferred_release_gate:
    adr.w r12,.Ldefer_pair
    b .Lready
.thumb_func
r320_stop_gate:
    adr.w r12,.Lstop_pair
.thumb_func
r320_ready_entry:
.Lready:
    push {r0-r3}
    mrs r2,apsr
    ldr r0,=0x117f10
    ldr r1,[r0]
    cmp r1,#1
    bne 5f
    ldr r0,=0x1565ef0
    ldr r1,[r0]
    cmp r1,#1
    bne 5f
    add r12,#4
5:  ldr r12,[r12]
    msr apsr_nzcvq,r2
    pop {r0-r3}
    bx r12
.balign 4
.Lrelease_pair: .word original_release,r320_release
.Lstop_pair: .word original_stop,r320_stop
.Ldefer_pair: .word original_deferred_release,r340_deferred_release_hot
r351_stage0_pair: .word native_a0021c,r351_stage0_hot
.thumb_func
original_release:
    push {r4,r5,r7,lr}
    add r7,sp,#8
    b.w release_resume
.thumb_func
original_stop:
    push {r4,r5,r7,lr}
    add r7,sp,#8
    b.w stop_resume
.thumb_func
original_deferred_release:
    push {r4,r5,r6,r7,lr}
    add r7,sp,#0xc
    b.w native_deferred_release_resume
.ltorg

.section .r320_boot_check,"ax",%progbits
.balign 4
.global r320_boot_check
.thumb_func
r320_boot_check:
    ldr r0,=0x10d000
    mov.w r1,#0x3000
    bl native_crc
    ldr r1,=r320_crc
    cmp r0,r1
    bne 8f
    ldr r1,=0x10d000
    mov.w r2,#0x3000
    mov r3,r1
    movs r0,#15
    str r0,[sp]
    movs r0,#1
    str r0,[sp,#4]
    movs r0,#0
    mvns r0,r0
    str r0,[sp,#8]
    ldr r0,=0x147a2a8
    ldr r12,=0x5821c8
    blx r12
    cbnz r0,8f
    b.w r320_boot
8:  b.w boot_not_ready
.ltorg

.section .r320_entry,"ax",%progbits
.global r320_boot
.thumb_func
r320_boot:
    ldr r6,=0x11d000
6:  mov r1,r6
    mov.w r2,#0x1000
    mov r3,r1
    movs r0,#14
    str r0,[sp]
    movs r0,#1
    str r0,[sp,#4]
    movs r0,#0
    mvns r0,r0
    str r0,[sp,#8]
    ldr r0,=0x147a2a8
    ldr r12,=0x5821c8
    blx r12
    cbnz r0,7f
    tst r6,#0x8000
    beq 6f
    add.w r6,r6,#0x8000
    b 6b
6:  movw r1,#0x6fe0
    b.w boot_clear_resume
7:  b.w boot_not_ready
.ltorg
