/*
 * Mechanical / EFCS Bulb Timer CP Hook Trampolines (ARMv7-A Thumb-2, placed in .cp_ext_stream).
 *
 * Bridges (5 x 8 B = 40 B in permanent-RX .og_cp_gates3 @ src/og_cp_gates.S):
 *   1. 0x003f079a (BL,  replaces 15f29cf7: bl #0xa066d6)         -> blbt_cap_start_bridge      -> blbt_cap_start_tramp
 *   2. 0x003f0b84 (B.W, replaces 47f65821: movw r1, #0x7a58)     -> blbt_cap_end_bridge        -> blbt_cap_end_tramp
 *   3. 0x00407674 (BL,  replaces b0f86650: ldrh.w r5, [r0,#0x66])-> blbt_split_sec_bridge      -> blbt_split_sec_tramp
 *   4. 0x00407740 (inline 2 B: 01d1 -> 00bf nop)                 -> 0 B bridge!
 *   5. 0x0040754a (BL,  replaces 1df035f8: bl #0x4245b8)         -> blbt_nonsplit_start_bridge -> blbt_nonsplit_start_tramp
 *   6. 0x00a0baa4 (BL,  replaces 07f0f1fa: bl #0xa1308a)         -> blbt_timer_stop_bridge     -> blbt_timer_stop_tramp
 *
 * AAPCS: every trampoline pushes a multiple of 8 bytes (24 B) before BL/BLX, preserves all
 * callee-saved registers r4..r11, and restores caller SP identically before resuming.
 */
.syntax unified
.arch armv7-a
.thumb

.section .text.blbt_tramps,"ax",%progbits

/* 1. CapMgr::CaptureStart @ 0x003f079a (BL, r0 = 0x0142c33c) */
.balign 4
.global blbt_cap_start_tramp
.type blbt_cap_start_tramp,%function
.thumb_func
blbt_cap_start_tramp:
    push    {r0, r1, r2, r3, ip, lr}
    bl      blbt_on_capture_start
    cbnz    r0, .Lblbt_cs_abort_dup
    pop     {r0, r1, r2, r3, ip, lr}
    ldr.w   pc, .Lblbt_cs_stock_fn
.Lblbt_cs_abort_dup:
    pop     {r0, r1, r2, r3, ip, lr}
    ldr.w   pc, .Lblbt_cs_abort_exit
    .balign 4
.Lblbt_cs_stock_fn:
    .word   0x00a066d7
.Lblbt_cs_abort_exit:
    .word   0x003f0ad3

/* 2. CapMgr::CaptureEnd @ 0x003f0b84 (B.W, replaces movw r1, #0x7a58) */
.balign 4
.global blbt_cap_end_tramp
.type blbt_cap_end_tramp,%function
.thumb_func
blbt_cap_end_tramp:
    push    {r0, r1, r2, r3, ip, lr}
    bl      blbt_on_capture_end
    cbnz    r0, .Lblbt_ce_suppress
    pop     {r0, r1, r2, r3, ip, lr}
    movw    r1, #0x7a58
    ldr.w   pc, .Lblbt_ce_stock_ret
.Lblbt_ce_suppress:
    mov.w   r0, #0x1000
    ldr.w   ip, .Lblbt_ce_fn_9d956b
    blx     ip
    pop     {r0, r1, r2, r3, ip, lr}
    ldr.w   pc, .Lblbt_ce_skip_ret
    .balign 4
.Lblbt_ce_stock_ret:
    .word   0x003f0b89
.Lblbt_ce_fn_9d956b:
    .word   0x009d956b
.Lblbt_ce_skip_ret:
    .word   0x003f0ba7

/* 3. BulbTimerSetup Path A Split @ 0x00407674 (BL, replaces ldrh.w r5, [r0, #0x66]) */
.balign 4
.global blbt_split_sec_tramp
.type blbt_split_sec_tramp,%function
.thumb_func
blbt_split_sec_tramp:
    ldrh.w  r5, [r0, #0x66]
    push    {r0, r1, r2, r3, ip, lr}
    mov     r0, r4
    mov     r1, r5
    bl      blbt_on_split_setup
    mov     r5, r0
    pop     {r0, r1, r2, r3, ip, pc}

/* 5. Stage_ExpStart Path B Non-Split @ 0x0040754a (BL, replaces bl #0x4245b8) */
.balign 4
.global blbt_nonsplit_start_tramp
.type blbt_nonsplit_start_tramp,%function
.thumb_func
blbt_nonsplit_start_tramp:
    push    {r0, r1, r2, r3, ip, lr}
    mov     r0, r4
    bl      blbt_on_nonsplit_start
    cbz     r0, .Lblbt_ns_stock
    mov     r5, r0
    str     r0, [sp, #4]        /* r1 = target ticks */
    ldr     r1, .Lblbt_ns_cb
    str     r1, [sp, #8]        /* r2 = 0x00a0bd57 (Bulb timer expiry ISR cb) */
.Lblbt_ns_stock:
    pop     {r0, r1, r2, r3, ip, lr}
    ldr.w   pc, .Lblbt_ns_timer_start
    .balign 4
.Lblbt_ns_cb:
    .word   0x00a0bd57
.Lblbt_ns_timer_start:
    .word   0x004245b9

/* 6. Timer stop / EXIF save @ 0x00a0baa4 (BL, replaces bl #0xa1308a; [r7, #4] = caller lr of 0x00a0ba98) */
.balign 4
.global blbt_timer_stop_tramp
.type blbt_timer_stop_tramp,%function
.thumb_func
blbt_timer_stop_tramp:
    push    {r0, r1, r2, r3, ip, lr}
    ldr.w   ip, .Lblbt_pbl_stop
    blx     ip
    str     r0, [sp, #0]
    mov     r0, r4
    ldr     r1, [r7, #4]
    bl      blbt_on_timer_stop_post
    pop     {r0, r1, r2, r3, ip, pc}
    .balign 4
.Lblbt_pbl_stop:
    .word   0x00a1308b

/* 7. CapMgr::CaptureStart rejection exit @ 0x003f0ad8 (BL, replaces bl #0xa1538c)
 * Clears PRESS1_HOLD / s2_dirty when CaptureStart is rejected (active_r4 == 0), so rejected
 * shots NEVER suppress CaptureEnd or swallow the next real shutter press! */
.balign 4
.global blbt_cap_reject_tramp
.type blbt_cap_reject_tramp,%function
.thumb_func
blbt_cap_reject_tramp:
    push    {r0, r1, r2, r3, ip, lr}
    bl      blbt_on_capture_reject
    pop     {r0, r1, r2, r3, ip, lr}
    ldr.w   pc, .Lblbt_reject_stock
    .balign 4
.Lblbt_reject_stock:
    .word   0x00a1538d

/* 8. EndRawSequence post-S2RefDec @ 0x003f14e8 (BL, replaces bl #0x3f4e00; r0 = 0x0142c33c)
 * Runs stock S2RefDec(0x0142c33c) first (refcnt 2->1), then immediately clears lingering
 * [0x0142c33c] via 0x00a06700 when s2_dirty && active_r4 == 0! */
.balign 4
.global blbt_end_raw_seq_tramp
.type blbt_end_raw_seq_tramp,%function
.thumb_func
blbt_end_raw_seq_tramp:
    push    {r4, r5, ip, lr}
    mov     r4, r0
    ldr.w   ip, .Lblbt_s2_ref_dec
    blx     ip
    mov     r5, r0
    mov     r0, r4
    bl      blbt_on_end_raw_seq_post
    mov     r0, r5
    pop     {r4, r5, ip, pc}
    .balign 4
.Lblbt_s2_ref_dec:
    .word   0x003f4e01

.section .note.GNU-stack,"",%progbits
