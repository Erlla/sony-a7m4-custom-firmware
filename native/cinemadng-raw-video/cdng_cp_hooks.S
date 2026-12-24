/*
 * CP CinemaDNG RAW DMA Tap Hook Bridges & ABI-Safe Thumb-2 Wrappers (A7M4 v6.43).
 *
 * Two sections:
 *   .cdng_gates  (permanent-RX .rodata tail padding @ 0x00F31FB0..0x00F32000, 80 B free):
 *     3 cold-safe permanent-RX bridges + 1 shared CP_READY_A literal (78 B <= 80 B).
 *     Within +/-16 MiB Thumb-2 BL range of all 3 hook sites:
 *       - 0x00431CFC (11.0 MiB) -> cdng_bridge_raw_sel
 *       - 0x00A1FFE0 ( 5.1 MiB) -> cdng_bridge_dmm_alloc
 *       - 0x0043B54C (11.0 MiB) -> cdng_bridge_frame_done (Step 2 StartL2, strictly post-L1 IRQ)
 *     If boot CRC fails (CP_READY_A != 1), each permanent-RX gate executes the exact
 *     stock fallback without ever touching .cdng_stream!
 *
 *   .cdng_stream (.cp_ext_stream tail @ 0x02AFE200..0x02B00000, 7680 B free):
 *     Full Thumb-2 wrappers preserving every live register and exact stack alignment.
 */
    .syntax unified
    .thumb

    .equ CP_READY_A_VA,        0x00117F10
    .equ CDNG_RING_VA,         0x01566580
    .equ STOCK_DMM_ALLOC_FN,   0x0042C725 /* Thumb bit set */
    .equ STOCK_L1_DONE_FN,     0x00452A69 /* Thumb bit set (0x0043B54C StartL2 bl target) */

/* ============================================================================
 * 1. Permanent-RX Cold-Safe Bridges (.cdng_gates @ 0x00F31FB0, <= 80 B)
 * ============================================================================ */
    .section .cdng_gates, "ax", %progbits
    .p2align 2

    /* Gate 1 (replaces 0x00431CFC: ldr.w r6, [fp, #0xe4]): 26 B */
    .global cdng_bridge_raw_sel
    .thumb_func
cdng_bridge_raw_sel:
    push    {r0}
    ldr     r0, .Lready_va
    ldr     r0, [r0]
    cmp     r0, #1
    pop     {r0}
    bne     1f
    ldr     pc, .Lwrap_raw_sel
1:
    ldr.w   r6, [fp, #0xe4]
    bx      lr

    /* Gate 2 (replaces 0x00A1FFE0: bl 0x0042C724): 20 B */
    .global cdng_bridge_dmm_alloc
    .thumb_func
cdng_bridge_dmm_alloc:
    push    {r4}
    ldr     r4, .Lready_va
    ldr     r4, [r4]
    cmp     r4, #1
    pop     {r4}
    bne     2f
    ldr     pc, .Lwrap_dmm_alloc
2:
    b.w     stock_dmm_alloc

    /* Gate 3 (replaces 0x0043B54C: bl 0x00452A68 inside 0x0043B148 Step 2 StartL2): 20 B */
    .global cdng_bridge_frame_done
    .thumb_func
cdng_bridge_frame_done:
    push    {r5}
    ldr     r5, .Lready_va
    ldr     r5, [r5]
    cmp     r5, #1
    pop     {r5}
    bne     3f
    ldr     pc, .Lwrap_frame_done
3:
    b.w     stock_l1_done

    .p2align 2
.Lready_va:
    .word   CP_READY_A_VA
.Lwrap_raw_sel:
    .word   cdng_wrap_raw_sel
.Lwrap_dmm_alloc:
    .word   cdng_wrap_dmm_alloc
.Lwrap_frame_done:
    .word   cdng_wrap_frame_done

/* ============================================================================
 * 2. Stream Wrappers (.cdng_stream @ 0x02AFE200)
 * ============================================================================ */
    .section .cdng_stream, "ax", %progbits
    .p2align 2

    /* Wrapper 1: Replaces 0x431CFC (ldr.w r6, [fp, #0xe4]).
     * Preserves r0..r5, r7..r12, lr; ONLY writes r6.
     * Note: cdng_bridge_raw_sel runs cmp r0, #1 prior to entry (safe because 0x431CFC sits
     * immediately after blx #0x5866ac and 0x431D00..0x431D10 never reads APSR flags). */
    .global cdng_wrap_raw_sel
    .thumb_func
cdng_wrap_raw_sel:
    ldr.w   r6, [fp, #0xe4]
    push    {r0-r3, r12, lr}
    mrs     r12, apsr
    push    {r12, lr}               /* 8 words total -> 8-byte SP alignment */
    mov     r0, r6
    bl      cdng_cp_select_raw_enc
    mov     r6, r0
    pop     {r12, lr}
    msr     apsr_nzcvq, r12
    pop     {r0-r3, r12, pc}

    /* Wrapper 2: Replaces 0xA1FFE0 (bl 0x0042C724 inside per-frame 0xA1FEFA).
     * Entry args: r0=engine, r1=memid, r2=is_raw, r3=&dmm_handle, [sp]=&out_size, r4=Image*.
     * Calls cdng_cp_promote_memid(r1, r4):
     *   - bit[30:0] = promoted memid (written to r1)
     *   - bit[31]   = 1 -> force r2 = 0 (stock Movie sb=2 ring depth; avoids 0x42c724 sb=6 exhaustion!)
     * Tail-calls stock 0x0042C724 with untouched stack & r0/r3/r4..r12/lr. */
    .global cdng_wrap_dmm_alloc
    .thumb_func
cdng_wrap_dmm_alloc:
    push    {r0, r2, r3, r12, lr}
    sub     sp, sp, #4              /* 6 words -> 8-byte SP alignment */
    mov     r0, r1                  /* arg0 = stock_memid */
    mov     r1, r4                  /* arg1 = Image* */
    bl      cdng_cp_promote_memid
    bic     r1, r0, #0x80000000     /* clean out_memid */
    tst     r0, #0x80000000         /* bit31 == 1 => force r2 = 0 (sb = 2) */
    add     sp, sp, #4              /* non-S ADD preserves APSR flags */
    pop     {r0, r2, r3, r12, lr}   /* POP preserves APSR flags */
    it      ne
    movne   r2, #0
    ldr     pc, .Lstock_dmm_alloc

    /* Wrapper 3: Replaces 0x43B54C (bl 0x00452A68 inside unconditional 0x43B148 Step 2 StartL2).
     * Entry state: r0 = r4 = Image*, lr = 0x0043B551 (returns void).
     * Runs strictly AFTER L1 IRQ completion (eid=0x19) at exact movie frame rate.
     * Fast path (mode == 0): 0-overhead tail-call directly to stock 0x00452A68.
     * Active path: calls stock 0x00452A68(Image*) FIRST (starting read-only L2 & updating [Image+0x11f6]),
     * then calls cdng_cp_publish_frame(Image*) which publishes descriptor+diag & cleans 608 B L1+L2 cache! */
    .global cdng_wrap_frame_done
    .thumb_func
cdng_wrap_frame_done:
    movw    r1, #:lower16:CDNG_RING_VA
    movt    r1, #:upper16:CDNG_RING_VA
    ldr     r2, [r1, #8]            /* r->hdr.mode */
    cbz     r2, 4f
    push    {r4, lr}                /* 2 words -> 8-byte SP alignment */
    mov     r4, r0                  /* preserve Image* */
    ldr     r12, .Lstock_l1_done
    blx     r12                     /* stock 0x00452A68(Image*) runs FIRST */
    mov     r0, r4
    bl      cdng_cp_publish_frame
    pop     {r4, pc}
4:
    ldr     pc, .Lstock_l1_done

    .global cdng_wrap_enc_type
    .thumb_func
cdng_wrap_enc_type:
    push    {r0, r2, r3, r12, lr}
    sub     sp, sp, #4              /* 6 words -> 8-byte SP alignment; preserves live r2=fp & r3=0 */
    mov     r0, r1                  /* arg0 = 15 (CDNG_ENC_TYPE_RAW15) */
    bl      cdng_cp_override_enc_type
    mov     r1, r0                  /* 16 (B2R=ON) when Movie + ARMED, else 15 */
    add     sp, sp, #4
    pop     {r0, r2, r3, r12, lr}
    str.w   r1, [fp, r0]
    bx      lr

    .p2align 2
.Lstock_dmm_alloc:
    .word   STOCK_DMM_ALLOC_FN
.Lstock_l1_done:
    .word   STOCK_L1_DONE_FN

/* ============================================================================
 * 3. Mainline Bridges in .cp_ext_text (.text.vfx_mlut_bridges)
 *    & Trampolines (.cdng_stream):
 *    - cdng_bridge_enc_type (36 B cold-boot-safe gate for 0x0043AF50 str.w r1, [fp, r0])
 *    - CMD 0x4000 chain bridges (16 B): hsb -> cdng -> dcal -> og_gate -> stock
 * ============================================================================ */
    .section .text.vfx_mlut_bridges, "ax", %progbits
    .p2align 2

    /* Cold-safe Gate 4 (replaces 0x0043AF50: str.w r1, [fp, r0]):
     * Stock ENC_TYPE=6 executes inline (0 .cp_ext_stream touches); cold boot (READY_A != 1)
     * falls back inline without ever jumping to unmapped 0x02AF8000! */
    .global cdng_bridge_enc_type
    .type   cdng_bridge_enc_type, %function
    .thumb_func
cdng_bridge_enc_type:
    cmp     r1, #15
    bne     1f
    push    {r0}
    ldr     r0, .Lenc_ready_va
    ldr     r0, [r0]
    cmp     r0, #1
    pop     {r0}
    bne     1f
    ldr.w   pc, .Lwrap_enc_type
1:
    str.w   r1, [fp, r0]
    bx      lr
    .balign 4
.Lenc_ready_va:
    .word   CP_READY_A_VA
.Lwrap_enc_type:
    .word   cdng_wrap_enc_type

    .global cdng_cmd4000_main_bridge
    .type   cdng_cmd4000_main_bridge, %function
    .thumb_func
cdng_cmd4000_main_bridge:
    ldr.w   pc, 1f
    .balign 4
1:  .word   cdng_cmd4000_main_tramp

    .global cdng_cmd4000_pre_bridge
    .type   cdng_cmd4000_pre_bridge, %function
    .thumb_func
cdng_cmd4000_pre_bridge:
    ldr.w   pc, 1f
    .balign 4
1:  .word   cdng_cmd4000_pre_tramp

    /* Cold-safe Gate 5 (replaces 0x00A1E628: ldrb.w r1, [r1, #0x7a] in ComputeRequestedShutCycle):
     * 20 B exact in .cp_ext_text; touches ONLY r1; 0 stack; 0 .cp_ext_stream touches!
     * Reads r->hdr.flags @ 0x015665B0 (boot-zeroed CP BSS). Returns non-zero (0x10) iff armed
     * with CDNG_FLAG_HIGH_FR (50p/60p Movie STBY), bypassing Sony's FORCER #2 halver while
     * preserving stock 24p/25p/30p, slow shutter (req_ss >= 2), and cold-boot safety. */
    .global cdng_gate_stby_fr
    .type   cdng_gate_stby_fr, %function
    .thumb_func
cdng_gate_stby_fr:
    ldrb.w  r1, [r1, #0x7a]
    cbnz    r1, 1f
    ldr     r1, .Lstby_flags_va
    ldr     r1, [r1]
    and.w   r1, r1, #0x10
1:
    bx      lr
    .balign 4
.Lstby_flags_va:
    .word   CDNG_RING_VA + 0x30

    .section .cdng_stream.ipc, "ax", %progbits
    .p2align 2

    .global cdng_cmd4000_main_tramp
    .type   cdng_cmd4000_main_tramp, %function
    .thumb_func
cdng_cmd4000_main_tramp:
    push    {r0, r1, r2, r3, ip, lr}
    bl      cdng_cp_ipc_precheck
    cbz     r0, .Lcdng_main_chain
    ldr     r0, [sp, #0]
    bl      cdng_cp_ipc_handle
    movs    r0, #0
    add     sp, sp, #20
    pop     {pc}
.Lcdng_main_chain:
    pop     {r0, r1, r2, r3, ip, lr}
    ldr.w   pc, 1f
    .balign 4
1:  .word   cdng_cmd4000_main_next_sym

    .global cdng_cmd4000_pre_tramp
    .type   cdng_cmd4000_pre_tramp, %function
    .thumb_func
cdng_cmd4000_pre_tramp:
    push    {r0, r1, r2, r3, ip, lr}
    bl      cdng_cp_ipc_precheck
    cbz     r0, .Lcdng_pre_chain
    movs    r0, #0
    add     sp, sp, #20
    pop     {pc}
.Lcdng_pre_chain:
    pop     {r0, r1, r2, r3, ip, lr}
    ldr.w   pc, 1f
    .balign 4
1:  .word   cdng_cmd4000_pre_next_sym
