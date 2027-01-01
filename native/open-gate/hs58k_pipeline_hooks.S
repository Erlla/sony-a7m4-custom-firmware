/*
 * Unified Thumb-2 bridges for 5.8K oversampled PAL 50p (mode 0x0882) on main CP.
 * Placed in .text.k58_bridges (0x01045720..0x01046000) so all ROM hooks reach them
 * within +/-16 MB Thumb-2 BL/B.W range, then tail-call into .stream (0x01566010+).
 *
 * All shared hooks cleanly chain to existing main CP / R356 handlers:
 *   - 0x07D50FA -> chains to 0xBA5BFF (R356/LUT copy1)
 *   - 0x0A21E3A -> chains to 0xBA5CD7 (R356/LUT copy2)
 *   - 0x044A5AE -> chains to 0x44B8D1 (og_hot_wrap_446d7c) inside k60_preflight_channels
 *   - 0x0A20550 -> chains to 0x10FD31 (R356 sink_local)
 *   - 0x0A20582 -> chains to 0x10FD3F (R356 sink_global)
 *   - 0x04456B4 -> chains to og_gate_outwh (main OG/3.5K outwh)
 *   - 0x07D9EA6 -> chains to og_gate_ddx_load
 *   - 0x07DDA94 -> chains to og_gate_ddx_upd
 *   - 0x07DA8B2 -> chains to og_gate_ddx_clr
 */
.syntax unified
.arch armv7-a
.thumb

/* ---- Low-address ROM-reachable bridges (0x01045720..0x01046000) ---- */
.section .text.k58_bridges,"ax",%progbits

.macro bridge name,target
.global \name
.type \name,%function
.thumb_func
\name:
    ldr.w pc,1f
    .balign 4
1:  .word \target
.size \name,.-\name
.endm

bridge k60_stream_select_bridge,          k60_stream_select
bridge k60_rc_prepare_call_bridge,        k60_rc_prepare_call
bridge k60_preflight_channel_bridge,      k60_preflight_channels
bridge k60_terminal_active_call_bridge,   k60_terminal_active_bridge
bridge k60_terminal_active_hfr_call_bridge, k60_terminal_active_hfr_bridge
bridge k60_splitee_pfr_guard_bridge,      k60_splitee_pfr_guard
bridge k60_acquire_esram_guard_bridge,    k60_acquire_esram_guard
bridge k60_sink_local_bridge,             k60_sink_local
bridge k60_sink_global_bridge,            k60_sink_global
bridge k60_sink_extra_bridge,             k60_sink_extra
bridge k60_full_format_begin_bridge,      k60_full_format_begin
bridge k60_full_format_end_bridge,        k60_full_format_end
bridge k60_full_format_copy1_bridge,      k60_full_format_copy_1
bridge k60_full_format_copy2_bridge,      k60_full_format_copy_2
bridge k60_full_rc_size_call_bridge,      k60_full_rc_size_bridge
bridge k60_full_prep_size_call_bridge,    k60_full_prepared_size_bridge
bridge k60_profile_prep_wh_bridge,        k60_profile_prepared_wh
bridge k60_profile_rc_wh_bridge,          k60_profile_rc_wh
bridge k60_mode_plans_eq_bridge,          k60_mode_plans_equivalent_impl
bridge k60_stream_bridge_geometry,        k60_stream_prepare_geometry
bridge k60_stream_bridge_nrv,             k60_preview_nrv_query
bridge k60_stream_bridge_ipl0,            k60_preview_ipl0_words
bridge k60_stream_bridge_coefficients,    k60_preview_ipl0_coefficients
bridge k60_stream_bridge_receiver,        k60_preview_key_receiver
bridge k60_stream_bridge_ipl0key,         k60_preview_key_ipl0
bridge k60_stream_bridge_ipl1key,         k60_preview_key_ipl1
bridge k60_stream_bridge_ipl2key,         k60_preview_key_ipl2
bridge k60_stream_bridge_subout,          k60_stream_subout_gate
bridge k60_pfr_read_group_row_bridge,     k60_pfr_read_group_row
bridge k58_ddx_load_call_bridge,          k58_ddx_load_bridge
bridge k58_ddx_upd_call_bridge,           k58_ddx_upd_bridge
bridge k58_ddx_clr_call_bridge,           k58_ddx_clr_bridge
bridge k60_ddx_find_index_call_bridge,    k60_ddx_find_index_bridge

/* ---- .stream implementations (0x01566010..0x01567FC0) ---- */
.section .text.k58_stream_asm,"ax",%progbits

/* 0. Unconditional tail-call trampoline for 0x00A1E48E -> 0x0042FEB5:
 *    When k60_stream_select_try() returns 0 (non-5.8K: 4KFF, 3.5K OG, stock 4K/HD/Still),
 *    pop {r0-r3, r12, lr} restores caller's exact SP, r7, lr=0x00a1e493, r0..r3, r12,
 *    and untouched stack args before jumping straight to stock 0x0042feb5, guaranteeing
 *    R356 Gate 8 provenance (0x00112a8e) passes even after 5.8K PAL 50p initialized
 *    k60_stream_bound != NULL. */
.balign 4
.global k60_stream_select
.type k60_stream_select,%function
.thumb_func
k60_stream_select:
    push.w {r0-r3,r12,lr}
    mov r0,sp
    bl k60_stream_select_try
    cbz r0,1f
    pop.w {r0-r3,r12,pc}
1:  pop.w {r0-r3,r12,lr}
    ldr.w pc,2f
    .balign 4
2:  .word 0x0042feb5
.size k60_stream_select,.-k60_stream_select

/* 1. Format selection (0x30448A, 0x3044F8, 0x7D50FA, 0xA21E3A) */
.global k60_full_format_begin
.type k60_full_format_begin,%function
.thumb_func
k60_full_format_begin:
    push {r0,r2,r3,lr}
    mrs r2,apsr
    ldr r0,=k60_full_format_desired
    ldr r3,[r0]
    bic r3,r3,#15
    add r3,r3,#17
    str r3,[r0]
    dmb ish
    strd r1,r5,[r8,#0x28]
    msr apsr_nzcvq,r2
    pop {r0,r2,r3,pc}

.global k60_full_format_end
.type k60_full_format_end,%function
.thumb_func
k60_full_format_end:
    str.w r0,[r8,#0x5c]
    push.w {r0-r3,r12,lr}
    mov r0,r6
    bl k60_full_format_commit
    pop.w {r0-r3,r12,pc}

.macro fmt_copy name,target
.global \name
.type \name,%function
.thumb_func
\name:
    push {r4-r6,lr}
    ldr r4,=k60_full_format_desired
    ldr r5,[r4]
    dmb ish
    mov r6,r0
    ldr r12,=\target
    blx r12
    ldr r12,=0x11cf8b8
    cmp r6,r12
    bne 2f
    ldr r6,[r4]
    dmb ish
    cmp r5,r6
    it ne
    movne r5,#0
    and r6,r5,#15
    cmp r6,#5
    beq 1f
    cmp r6,#6
    beq 1f
    cmp r6,#7
    beq 1f
    cmp r6,#9
    it ne
    movne r5,#0
1:  dmb ish
    ldr r12,=k60_full_format_snapshot
    str r5,[r12]
2:  pop {r4-r6,pc}
.endm
/* Dedicated 16-byte CP BSS save slot @ 0x015667E0..0x015667EF (auto-zeroed by 0x00574CE4,
 * strictly past dcal_cp_state_t end ~0x0156656C and compile-time guarded by _Static_assert
 * in dcal_cp.c). Serialized by non-recursive mutex 0x1e held across 0x007d50e6..0x007d5128.
 *
 * CRITICAL (4K FF 0x5002 N1WO binding stack invariant):
 *   0x007d50fa -> 0x00ba5bff -> 0x00112e38 reads [sp + 0x108] (caller's [SP_4484bc + 0xB0]
 *   = 4K FF frame_id) plus caller's r6 & r7 to bind the 164B CMD 0x4000 N1WO owner in
 *   0x0011264c. Pushing ANY bytes onto SP before calling 0x00ba5bff shifts [sp + 0x108] off
 *   frame_id, breaking N1WO bind and forcing 4K FF fallback to 0x0b20 + GetInfo.cpp:1891.
 *   Keep SP, r0..r2, and r4..r11 100% UNCHANGED on entry to 0x00ba5bff!
 */
.equ K60_COPY1_SAVE_VA, 0x015667e0

.global k60_full_format_copy_1
.type k60_full_format_copy_1,%function
.thumb_func
k60_full_format_copy_1:
    ldr r12,=K60_COPY1_SAVE_VA
    str lr,[r12,#0]
    str r0,[r12,#4]
    ldr r3,=k60_full_format_desired
    ldr r3,[r3]
    dmb ish
    str r3,[r12,#8]
    ldr r12,=0x00ba5bff
    blx r12
    ldr r12,=K60_COPY1_SAVE_VA
    ldr r1,[r12,#4]
    ldr r2,=0x011cf8b8
    cmp r1,r2
    bne 2f
    ldr r2,[r12,#8]
    ldr r3,=k60_full_format_desired
    ldr r1,[r3]
    dmb ish
    cmp r2,r1
    it ne
    movne r2,#0
    and r3,r2,#15
    cmp r3,#5
    beq 1f
    cmp r3,#6
    beq 1f
    cmp r3,#7
    beq 1f
    cmp r3,#9
    it ne
    movne r2,#0
1:  dmb ish
    ldr r3,=k60_full_format_snapshot
    str r2,[r3]
2:  ldr lr,[r12,#0]
    bx lr
.size k60_full_format_copy_1,.-k60_full_format_copy_1

fmt_copy k60_full_format_copy_2, 0x00ba5cd7

/* 2. UHD selector=3 & profile WH hooks (0x445664, 0x4312A2, 0x431890, 0x4456B4) */
.global k60_full_rc_size_bridge
.type k60_full_rc_size_bridge,%function
.thumb_func
k60_full_rc_size_bridge:
    push {r1-r3,r12,lr}
    sub sp,sp,#4
    mov r0,r6
    bl k60_full_output_selector
    add sp,sp,#4
    pop.w {r1-r3,r12,lr}
    cmp r0,#12
    bx lr

.global k60_full_prepared_size_bridge
.type k60_full_prepared_size_bridge,%function
.thumb_func
k60_full_prepared_size_bridge:
    push {r1-r3,r12,lr}
    mrs r1,apsr
    push {r1}
    mov r0,r11
    bl k60_full_output_selector
    pop {r1}
    msr apsr_nzcvqg,r1
    pop.w {r1-r3,r12,pc}

.global k60_profile_prepared_wh
.type k60_profile_prepared_wh,%function
.thumb_func
k60_profile_prepared_wh:
    push.w {r1-r4,r12,lr}
    mrs r4,apsr
    mov r2,r0
    mov r0,r11
    mov r1,#0x80
    bl k60_profile_output_wh
    msr apsr_nzcvqg,r4
    pop.w {r1-r4,r12,pc}

/* 0x4456B4 (B.W replacing B.W og_gate_outwh): if SplitEE custom return wh to 0x4456B9 (ensuring STP slot 15), else chain og_gate_outwh! */
.global k60_profile_rc_wh
.type k60_profile_rc_wh,%function
.thumb_func
k60_profile_rc_wh:
    push.w {r0-r5,r12,lr}
    mrs r4,apsr
    mov r0,r6
    bl k60_profile_rc_plan_wh
    cbz r0,1f
    str r0,[sp]
    msr apsr_nzcvqg,r4
    pop.w {r0-r5,r12,lr}
    ldr pc,=0x004456b9
1:  msr apsr_nzcvqg,r4
    pop.w {r0-r5,r12,lr}
    ldr pc,=og_gate_outwh_sym

/* 3. SplitEE active binding (0x439990) */
.global k60_terminal_active_bridge
.type k60_terminal_active_bridge,%function
.thumb_func
k60_terminal_active_bridge:
    ldr r12,=0x00a1b5d3
    blx r12
    push.w {r0-r3,r12,lr}
    mrs r12,apsr
    push {r12,lr}
    mov r0,r11
    bl k60_terminal_active
    cmp r0,#0
    bne 1f
    pop {r12,lr}
    msr apsr_nzcvqg,r12
    pop.w {r0-r3,r12,lr}
    ldr pc,=0x00439995
1:  add sp,sp,#32
    movs r4,#5
    ldr pc,=0x00439657

/* 3b. SplitEE active binding in 100p HFR executor sub_4331C4 (0x43363C, o in r9) */
.global k60_terminal_active_hfr_bridge
.type k60_terminal_active_hfr_bridge,%function
.thumb_func
k60_terminal_active_hfr_bridge:
    ldr r12,=0x00a1b5d3
    blx r12
    push.w {r0-r3,r12,lr}
    mrs r12,apsr
    push {r12,lr}
    mov r0,r9
    bl k60_terminal_active
    cmp r0,#0
    bne 1f
    pop {r12,lr}
    msr apsr_nzcvqg,r12
    pop.w {r0-r3,r12,lr}
    ldr pc,=0x00433641
1:  add sp,sp,#32
    movs r6,#5
    ldr pc,=0x0043332f

/* 4. RC preflight Q (0x44A5A0) */
.global k60_rc_prepare_call
.type k60_rc_prepare_call,%function
.thumb_func
k60_rc_prepare_call:
    push.w {r0-r3,r12,lr}
    mrs r12,apsr
    push {r12,lr}
    bl k60_rc_prepare_target
    cmp r0,#0
    bne 1f
    pop {r12,lr}
    msr apsr_nzcvqg,r12
    pop.w {r0-r3,r12,lr}
    ldr pc,=0x004455a5
1:  ldr r0,[sp,#8]
    ldr r1,[sp,#12]
    bl k60_rc_prepare_bound
    cmp r0,#0
    bne 2f
    add sp,sp,#8
    pop.w {r0-r3,r12,lr}
    movs r0,#0
    bx lr
2:  add sp,sp,#8
    pop.w {r0-r3,r12,lr}
    ldr pc,=0x0044a5b3

/* 5. Private 16 KB stack trampoline */
.global k60_stage2_family_on_stack
.type k60_stage2_family_on_stack,%function
.thumb_func
k60_stage2_family_on_stack:
    push {r4,lr}
    mov r4,sp
    bic r2,r2,#7
    mov sp,r2
    push {r4,lr}
    bl k60_family_build
    pop {r4,lr}
    mov sp,r4
    pop {r4,pc}

/* 6. DMM group row sizing (0xAFF302), shifted +0x78 for mainline DmmCfg.bin
 *    (Pool 0x0b +60B, Pool 0x0c +60B):
 *    - PFR pair key 1578 (0x3F84 = 0x3F0C+0x78): 0x25B480 -> 0x303600
 *    - Pool 0x2e (ext 0x689 / unit 1274):
 *        ent[0]  end = 0x43A8 (0x4330+0x78): bump g45@0x01D9C428 mode[0] cap 1->2 + size=0x700000
 *        ent[1..13]  (0x43A8 < r1 < 0x44C0): size=0x700000 (14 x 7.00 MiB = 98.00 MiB <= 102 MiB)
 *        ent[14] end = 0x44C0 (0x4448+0x78): seek cursor 0x01472ADC -> 0x454C (0x44D4+0x78 term) & read
 *    - Pool 0x32 (ext 0x689 fallback, 0x4768 = 0x46F0+0x78): skip so unit 1274 never gets 3.16 MiB */
.global k60_pfr_read_group_row
.type k60_pfr_read_group_row,%function
.thumb_func
k60_pfr_read_group_row:
    push {r4,r5,r6,lr}
    mov r4,r0
    ldr r5,=0x00afc57f
    blx r5
    cmp r0,#0
    bne 2f
    ldr r1,=0x01472adc
    ldr r1,[r1]
    movw r2,#0x3f84
    cmp r1,r2
    beq 3f
    ldr r2,[r4,#8]
    movw r3,#0x689
    cmp r2,r3
    bne 2f
    ldr r2,[r4,#12]
    ldr r3,=0x32a000
    cmp r2,r3
    bne 2f
    movw r2,#0x4768          /* Pool 0x32 ext 0x689 (stock 0x46f0 + 0x78) */
    cmp r1,r2
    beq 7f
    movw r2,#0x43a8          /* Pool 0x2e ent[0] end (stock 0x4330 + 0x78) */
    cmp r1,r2
    blo 2f
    beq 5f
    movw r2,#0x44c0          /* Pool 0x2e ent[14] end (stock 0x4448 + 0x78) */
    cmp r1,r2
    bhi 2f
    beq 4f
    b 6f
5:  ldr r2,=0x01d9c428       /* g45 Pool 0x2e descriptor: bump mode[0] cap 1->2 */
    ldr r3,[r2,#12]
    cmp r3,#0x2e
    bne 6f
    movs r3,#2
    strb r3,[r2,#16]
6:  mov.w r2,#0x700000
    str r2,[r4,#12]
    b 2f
4:  ldr r1,=0x01472adc
    movw r2,#0x454c          /* Pool 0x2e terminator (stock 0x44d4 + 0x78) */
    str r2,[r1]
7:  mov r0,r4
    movs r1,#20
    blx r5
    b 2f
3:  ldr r3,=1f
    sub.w r1,r4,#20
    movs r2,#10
0:  ldr r12,[r1],#4
    ldr lr,[r3],#4
    cmp r12,lr
    bne 2f
    subs r2,#1
    bne 0b
    ldr r2,=0x303600
    str r2,[r4,#12]
    str r2,[r4,#-8]
2:  pop {r4,r5,r6,pc}
.balign 4
1:  .word 0,7,1578,0x25b480,271
    .word 0,7,1578,0x25b480,271

/* 7. Sensor / NRV / IPL0 / cache-key / coefficients hooks (0x0882-only) */
.global k60_preview_nrv_query
.type k60_preview_nrv_query,%function
.thumb_func
k60_preview_nrv_query:
    push {r4,lr}
    sub sp,sp,#8
    ldr r4,[sp,#16]
    str r4,[sp]
    str r8,[sp,#4]
    bl k60_preview_nrv_geometry
    add sp,sp,#8
    pop {r4,pc}

.global k60_preview_ipl0_words
.type k60_preview_ipl0_words,%function
.thumb_func
k60_preview_ipl0_words:
    push {r4,r5,r7,lr}
    add r7,sp,#8
    mov r4,r1
    mov r5,r0
    mov r1,r8
    bl k60_preview_ipl0_source
    cbz r0,2f
    mov r1,r0
    ldr r0,[r8,#0x20]
    movw r2,#0x882
    cmp r0,r2
    beq 5f
    push {r1,r2}
    bl k822_ipl0_2_ptr
    pop {r1,r2}
    b 7f
5:  ldr r0,[r5,#4]
    addw r0,r0,#0x95c
7:  ldr pc,=0x006d81ab
2:  mov r0,r5
    mov r1,r4
    pop.w {r4,r5,r7,lr}
    ldr pc,=0x006d816b

.macro cache_key name,offset,resume
.global k60_preview_key_\name
.type k60_preview_key_\name,%function
.thumb_func
k60_preview_key_\name:
    push.w {r1-r3,r12,lr}
    mrs r12,apsr
    push {r12}
    mov r0,r5
    mov r1,r4
    bl k60_preview_cache_key
    pop {r12}
    msr apsr_nzcvqg,r12
    pop.w {r1-r3,r12,lr}
    str.w r0,[r4,#\offset]
    ldr pc,=\resume+1
.endm
cache_key receiver,0xe8,0x2411be
cache_key ipl0,0xdc,0x2412be
cache_key ipl1,0xe0,0x241602
cache_key ipl2,0xe4,0x24193a

.global k60_preview_ipl0_coefficients
.type k60_preview_ipl0_coefficients,%function
.thumb_func
k60_preview_ipl0_coefficients:
    beq 4f
    push.w {r0-r3,r12,lr}
    mrs r12,apsr
    push {r12,lr}
    ldr r0,[sp,#28]
    ldr r1,=0x0012debb
    cmp r0,r1
    bne 3f
    mov r0,r4
    mov r1,r8
    bl k60_preview_ipl0_source
    cbz r0,3f
    ldr r6,=0x00c01a48
    ldr r0,[r8,#0x20]
    movw r1,#0x5220
    cmp r0,r1
    it ne
    ldrne r6,[r4,#4]
    pop {r12,lr}
    msr apsr_nzcvqg,r12
    pop.w {r0-r3,r12,lr}
    ldr pc,=0x006d86af
3:  pop {r12,lr}
    msr apsr_nzcvqg,r12
    pop.w {r0-r3,r12,lr}
    ldr pc,=0x006d893b
4:  ldr pc,=0x006d86ad

/* 8. SubOut2 / FOPD sync22 isolation gate (0x453384) & master timing tail */
.global k60_stream_subout_gate
.type k60_stream_subout_gate,%function
.thumb_func
k60_stream_subout_gate:
    push.w {r0-r3,r12,lr}
    mrs r12,apsr
    push {r12,lr}
    mov r0,r8
    bl k60_stream_subout2
    cmp r0,#0
    beq 2f
    mov.w r6,#0
    b 3f
2:  add r6,sp,#72
3:  pop {r12,lr}
    msr apsr_nzcvqg,r12
    pop.w {r0-r3,r12,lr}
    ldr pc,=0x0045338b

.global k60_preview_master_timing
.type k60_preview_master_timing,%function
.thumb_func
k60_preview_master_timing:
    push {r4-r7,lr}
    add r7,sp,#12
    push.w {r8-r11}
    sub sp,#4
    mov r4,r0
    ldr pc,=0x0013cfe9

/* 9. Multi-output YC writer filter (chained cleanly to R356 0x10FD31 / 0x10FD3F!) */
.macro writer name,kind,target
.global \name
.type \name,%function
.thumb_func
\name:
    push.w {r0-r12,lr}
    mrs r12,apsr
    push {r12,lr}
    mov r0,r4
    ldr r1,[sp,#0x18c]
    movs r2,#\kind
    add r3,sp,#8
    bl k60_metadata_filter
    cmp r0,#2
    beq 3f
    cmp r0,#0
    bne 1f
    pop {r12,lr}
    msr apsr_nzcvqg,r12
    pop.w {r0-r12,lr}
    ldr pc,=\target
1:  pop {r12,lr}
    msr apsr_nzcvqg,r12
    pop.w {r0-r12,lr}
    mov.w r0,#0
    bx lr
3:  pop {r12,lr}
    msr apsr_nzcvqg,r12
    pop.w {r0-r12,lr}
    b.w k60_native_preview_yc_writer
.endm
writer k60_sink_local,  0, 0x0010fd31
writer k60_sink_global, 1, 0x0010fd3f
writer k60_sink_extra,  2, 0x0044670d

/* 10. Unified 0x0882 SplitEE + Legacy OG + 0x5002 DDX directly in .cp_ext_stream
 *     (eliminates double-bounce through .og_cp_gates3 -> .og_cp_rx while keeping
 *      exact cold-boot ready gate 0x00117f10==1 && 0x01565ef0==1 stock fallbacks!) */
.global k58_ddx_load_bridge
.type k58_ddx_load_bridge,%function
.thumb_func
k58_ddx_load_bridge:
    /* Called via bl from 0x7d9ea6: r0=cache, r1=hw, r2=desc, r3=win, r6=info[5], sb(r9)=sb */
    push {r4,r5,r7,lr}
    ldr r4,=0x00117f10
    ldr r4,[r4]
    cmp r4,#1
    bne .Lk58_ddx_load_cold
    ldr r4,=0x01565ef0
    ldr r4,[r4]
    cmp r4,#1
    bne .Lk58_ddx_load_cold
    push {r0,r1,r2,r3}
    mov r0,r2
    mov r1,r6
    mov r2,r3
    bl k58_ddx_try_select
    mov r5,r0
    pop {r0,r1,r2,r3}
    sub sp,sp,#8
    str r6,[sp,#0]
    str sb,[sp,#4]
    bl og_cp_ddx_load_hook
    add sp,sp,#8
    mov r4,r0
    mov r0,r5
    bl k58_ddx_retire_alloc
    mov r0,r4
    pop {r4,r5,r7,pc}
.Lk58_ddx_load_cold:
    pop {r4,r5,r7,lr}
    ldr pc,=0x007d9473

.global k58_ddx_upd_bridge
.type k58_ddx_upd_bridge,%function
.thumb_func
k58_ddx_upd_bridge:
    /* Replaces push {r4-r7, lr}; add r7, sp, #12 at 0x7dda94 */
    push.w {r0-r5,r12,lr}
    mrs r4,apsr
    ldr r1,=0x00117f10
    ldr r1,[r1]
    cmp r1,#1
    bne 1f
    ldr r1,=0x01565ef0
    ldr r1,[r1]
    cmp r1,#1
    bne 1f
    mov r5,r0
    bl k58_ddx_invalidate_obj
    mov r0,r5
    bl og_cp_ddx_invalidate_obj
1:  msr apsr_nzcvqg,r4
    pop.w {r0-r5,r12,lr}
    push {r4,r5,r6,r7,lr}
    add r7,sp,#0xc
    ldr pc,=0x007dda99

.global k58_ddx_clr_bridge
.type k58_ddx_clr_bridge,%function
.thumb_func
k58_ddx_clr_bridge:
    /* Called via bl from 0x7da8b2 (replaces bl 0x7dc8ee) */
    push {r0-r3,r4,lr}
    ldr r1,=0x00117f10
    ldr r1,[r1]
    cmp r1,#1
    bne 1f
    ldr r1,=0x01565ef0
    ldr r1,[r1]
    cmp r1,#1
    bne 1f
    ldr r4,=0x01278394
    mov r0,r4
    bl k58_ddx_invalidate_obj
    mov r0,r4
    bl og_cp_ddx_invalidate_obj
1:  pop {r0-r3,r4,lr}
    ldr pc,=0x007dc8ef

/* 11. ImagerDefectTable::FindIndex (0x319BD8): ONLY intercept SplitEE sides (r2==1 || r2==2)
 *     for 0x0882, 0x0822 & 0x5220; all other modes (incl. R356 single-EE 0x5002!) fall through untouched! */
.global k60_ddx_find_index_bridge
.type k60_ddx_find_index_bridge,%function
.thumb_func
k60_ddx_find_index_bridge:
    sub r12,r2,#1
    cmp r12,#1
    bhi 3f
    movw r12,#0x5220
    cmp r1,r12
    beq 1f
    movw r12,#0x0882
    cmp r1,r12
    beq 1f
    movw r12,#0x0822
    cmp r1,r12
    beq 1f
3:  push {r4-r7,lr}
    add r7,sp,#12
    ldr pc,=0x00319bdd
1:  movw r0,#0x12c
    bx lr

.ltorg
.section .note.GNU-stack,"",%progbits
