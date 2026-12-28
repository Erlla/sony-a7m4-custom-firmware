/*
 * Native Electronic Shutter Fast Tv (1/10000 - 1/25600) CP Hook Trampolines
 * (ARMv7-A Thumb-2, placed in .cp_ext_stream).
 *
 * Hooks 1-8 piggyback on existing hsb_opt_dispatch_bridge (+0 B in .cp_ext_text, +0 B in .og_cp_gates3):
 *   1. 0x0077e75c (lr16=0xE761) -> es_gate_d6a_tramp  (preserves stock 0x0077e777 exclusions/0x77deb0/0x77e0d0)
 *   2. 0x002cc00a (lr16=0xC00F) -> es_ae_9c_tramp     (Still LV AE ceiling cap; zero 0x1F00 leak!)
 *   3. 0x002cc424 (lr16=0xC429) -> es_ae_ceiling1_tramp
 *   4. 0x002cc72e (lr16=0xC733) -> es_ae_ceiling2_tramp
 *   5. 0x002e6a50 (lr16=0x6A55) -> es_manual_max_tv_tramp
 *   6. 0x002c9138 (lr16=0x913D) -> es_2c9138_tramp
 *   7. 0x002c9236 (lr16=0x923B) -> es_2c9236_tramp
 *   8. 0x002c9888 (lr16=0x988D) -> es_2c9888_tramp
 *
 * Hooks 9-10 use two 8 B bridges in .og_cp_gates3 (+16 B total):
 *   9.  0x0077de54 (B.W es_maxtv1_bridge) -> es_maxtv1_tramp
 *   10. 0x0077de7e (B.W es_maxtv2_bridge) -> es_maxtv2_tramp
 *
 * AAPCS: every trampoline maintains strict 8-byte SP alignment across BL and preserves
 * all callee-saved registers r4..r11 (and live caller-saved regs at mid-function sites).
 */
.syntax unified
.arch armv7-a
.thumb

.section .text.es_tramps,"ax",%progbits

/* Hook 1: 0x0077e75c (prologue pushed {r4, r5, r7, lr}, r5 = ae_ctx, r1 = flash_ctx)
 * If es_gate_d6a_eval(ae_ctx)==0 (Mech, Movie/S&Q, boot not ready): return 0 immediately (stock A7M4).
 * If ==1 (Elec Still): restore r1 (flash_ctx) and resume stock 0x0077e777 so stock exclusions
 * ([r5+0x804]==2, [r5+0x2e8]/[r5+0x2ec]), 0x0077deb0 ([0x014b7098]/[0x01a0cd13]), and 0x0077e0d0 run! */
.balign 4
.global es_gate_d6a_tramp
.type es_gate_d6a_tramp,%function
.thumb_func
es_gate_d6a_tramp:
    push    {r1, r2, r3, ip}
    mov     r0, r5
    bl      es_gate_d6a_eval
    cbz     r0, .Les_d6a_deny
    pop     {r1, r2, r3, ip}
    ldr.w   pc, .Les_d6a_cont
.Les_d6a_deny:
    add     sp, sp, #16
    pop     {r4, r5, r7, pc}
    .balign 4
.Les_d6a_cont:
    .word   0x0077e777

/* Hook 2: 0x002cc00a (replaces strh.w r8, [sp, #0x9c] right after 0x002cbff8..0x002cc006; fp = ae_ctx) */
.balign 4
.global es_ae_9c_tramp
.type es_ae_9c_tramp,%function
.thumb_func
es_ae_9c_tramp:
    push    {r0, r1, r2, r3, ip, lr}
    mov     r0, fp
    mov     r1, r8
    bl      es_ae_9c_eval
    mov     r8, r0
    pop     {r0, r1, r2, r3, ip, lr}
    strh.w  r8, [sp, #0x9c]
    bx      lr

/* Hook 3: 0x002cc424 (replaces strh.w r4, [sp, #0x94]; fp = ae_ctx, r0 live) */
.balign 4
.global es_ae_ceiling1_tramp
.type es_ae_ceiling1_tramp,%function
.thumb_func
es_ae_ceiling1_tramp:
    push    {r0, r1, r2, r3, ip, lr}
    mov     r0, fp
    mov     r1, r4
    bl      es_ae_ceiling1_eval
    mov     r4, r0
    pop     {r0, r1, r2, r3, ip, lr}
    strh.w  r4, [sp, #0x94]
    bx      lr

/* Hook 4: 0x002cc72e (replaces strh.w r6, [sp, #0x94]; fp = ae_ctx, r0 = [sp, #0x94]) */
.balign 4
.global es_ae_ceiling2_tramp
.type es_ae_ceiling2_tramp,%function
.thumb_func
es_ae_ceiling2_tramp:
    push    {r0, r1, r2, r3, ip, lr}
    mov     r2, r0
    mov     r0, fp
    mov     r1, r6
    bl      es_ae_ceiling2_eval
    mov     r6, r0
    pop     {r0, r1, r2, r3, ip, lr}
    strh.w  r6, [sp, #0x94]
    bx      lr

/* Hook 5: 0x002e6a50 (replaces strh r5, [r7, #-0x1e]; r4 = ae_ctx) */
.balign 4
.global es_manual_max_tv_tramp
.type es_manual_max_tv_tramp,%function
.thumb_func
es_manual_max_tv_tramp:
    push    {r0, r1, r2, r3, ip, lr}
    mov     r0, r4
    mov     r1, r5
    bl      es_manual_max_tv_eval
    mov     r5, r0
    pop     {r0, r1, r2, r3, ip, lr}
    strh    r5, [r7, #-0x1e]
    bx      lr

/* Hook 6: 0x002c9138 (replaces movw r1, #0xa4ce; caller [sp, #0x68] = ae_ctx -> [sp, #0x80] after 24 B push) */
.balign 4
.global es_2c9138_tramp
.type es_2c9138_tramp,%function
.thumb_func
es_2c9138_tramp:
    push    {r0, r1, r2, r3, ip, lr}
    mov     r1, r0
    ldr     r0, [sp, #0x80]
    bl      es_2c9138_eval
    str     r0, [sp, #0]
    pop     {r0, r1, r2, r3, ip, lr}
    movw    r1, #0xa4ce
    bx      lr

/* Hook 7: 0x002c9236 (replaces movt r0, #0x148; r0=0xb80e & r1 live; caller [sp, #0x68] = ae_ctx) */
.balign 4
.global es_2c9236_tramp
.type es_2c9236_tramp,%function
.thumb_func
es_2c9236_tramp:
    push    {r0, r1, r2, r3, ip, lr}
    ldr     r0, [sp, #0x80]
    bl      es_should_skip_ae_clamp
    cbnz    r0, .Les_2c9236_skip
    pop     {r0, r1, r2, r3, ip, lr}
    movt    r0, #0x148
    bx      lr
.Les_2c9236_skip:
    pop     {r0, r1, r2, r3, ip, lr}
    ldr.w   pc, .Les_2c9236_target
    .balign 4
.Les_2c9236_target:
    .word   0x002c926f

/* Hook 8: 0x002c9888 (replaces movw r0, #0xa4ce; caller [sp, #0x68] = ae_ctx) */
.balign 4
.global es_2c9888_tramp
.type es_2c9888_tramp,%function
.thumb_func
es_2c9888_tramp:
    push    {r0, r1, r2, r3, ip, lr}
    ldr     r0, [sp, #0x80]
    bl      es_should_skip_ae_clamp
    cbnz    r0, .Les_2c9888_skip
    pop     {r0, r1, r2, r3, ip, lr}
    movw    r0, #0xa4ce
    bx      lr
.Les_2c9888_skip:
    pop     {r0, r1, r2, r3, ip, lr}
    ldr.w   pc, .Les_2c9888_target
    .balign 4
.Les_2c9888_target:
    .word   0x002c9a49

/* Hook 9: 0x0077de54 leaf max-Tv getter 1 (8 callers; exact stock tail -> 0x00976487, NEVER reads [0x0148a4ce+4]==0!) */
.balign 4
.global es_maxtv1_tramp
.type es_maxtv1_tramp,%function
.thumb_func
es_maxtv1_tramp:
    push    {r0, r1, r2, r3, ip, lr}
    /* r0 = orig_r0 ([ae_ctx+0x4b0]), r1 = allow_elec */
    mov     r2, r3              /* r2 = r3 override */
    ldr     r3, [sp, #24]       /* r3 = caller [sp, #0] override */
    bl      es_maxtv_leaf_eval
    cbz     r0, .Les_mtv1_stock
    add     sp, sp, #20
    pop     {pc}
.Les_mtv1_stock:
    pop     {r0, r1, r2, r3, ip, lr}
    mov     r2, r0
    ldr     r0, [sp, #4]
    cbz     r3, 1f
    orr     r1, r2, #1
    cmp     r1, #1
    bne     2f
    ldr.w   pc, 3f
1:  ldr     r3, [sp, #0]
    cbnz    r3, 2f
    ldr.w   pc, 3f              /* ALWAYS tail-call stock mech 0x00976486 (never [0x0148a4ce+4]==0!) */
2:  mov     r0, r3
    bx      lr
    .balign 4
3:  .word   0x00976487

/* Hook 10: 0x0077de7e leaf max-Tv getter 2 (15 callers; exact stock tail -> 0x0097655B, NEVER reads [0x0148a4ce+4]==0!) */
.balign 4
.global es_maxtv2_tramp
.type es_maxtv2_tramp,%function
.thumb_func
es_maxtv2_tramp:
    push    {r0, r1, r2, r3, ip, lr}
    /* r0 = orig_r0 ([ae_ctx+0x4b0]), r1 = allow_elec */
    mov     r2, r3              /* r2 = r3 override */
    ldr     r3, [sp, #24]       /* r3 = caller [sp, #0] override */
    bl      es_maxtv_leaf_eval
    cbz     r0, .Les_mtv2_stock
    add     sp, sp, #20
    pop     {pc}
.Les_mtv2_stock:
    pop     {r0, r1, r2, r3, ip, lr}
    mov     r2, r0
    ldrd    r0, r1, [sp, #4]
    cbz     r3, 1f
    orr     r2, r2, #1
    cmp     r2, #1
    bne     2f
    ldr.w   pc, 3f
1:  ldr     r3, [sp, #0]
    cbnz    r3, 2f
    ldr.w   pc, 3f              /* ALWAYS tail-call stock mech 0x0097655a (never [0x0148a4ce+4]==0!) */
2:  mov     r0, r3
    bx      lr
    .balign 4
3:  .word   0x0097655b

.section .note.GNU-stack,"",%progbits
