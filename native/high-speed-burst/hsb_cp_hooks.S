/*
 * High-Speed Continuous Burst CP bridges & trampolines (ARM Thumb-2, HSB v4 Lossless S/M/L + Fix A/B/C).
 *
 * Bridges (32 B total in .text.vfx_mlut_bridges inside .cp_ext_text 0x010457A0..0x01045B00;
 * +0 B growth over thanks to lr-disambiguated shared dispatcher in .cp_ext_stream!):
 * 1. 0x003042E8 -> hsb_cmd4000_main_bridge -> hsb_cmd4000_main_tramp -> hsb_cmd4000_main_next_sym
 * 2. 0x0030C414 -> hsb_cmd4000_pre_bridge -> hsb_cmd4000_pre_tramp -> hsb_cmd4000_pre_next_sym
 * 3. 0x00415EC0 -> hsb_calc_interval_bridge -> hsb_calc_interval_tramp -> 0x00415F8D (stock CalcIntervalTime_NotTD)
 * 4. Shared 8 B bridge hsb_opt_dispatch_bridge -> hsb_opt_dispatch_tramp (zero clobber on r0..r12):
 * - 0x0041062A (lr=0x0041062F) -> hsb_capinit_tramp (Stage_CaptureInit bl 0x0041F0AC Short-V arm/disarm)
 * - 0x00421092 (lr=0x00421097) -> hsb_nce_margin_tramp (NextCapExclusion_Start AfterView margin)
 * - 0x00420B50 (lr=0x00420B55) -> hsb_nce_vd_tramp (Timer 3 expiry bl 0x949204 VD bypass)
 * - 0x003F2CD8 (lr=0x003F2CDD) -> hsb_bwlimit_tramp (SetBWLimit -> native BWLimit-OFF 0x003F2D67)
 * - 0x00772CBA (lr=0x00772CBF) -> hsb_exp_vlines_tramp (0x007727da Short-V V_exp / SHR: 360 12b / 170 14b)
 * - 0x003F374E (lr=0x003F3753) & 0x00A0548C (lr=0x00A05491) -> hsb_lock400k_on_tramp (Fix B2 ON 0x400000)
 * - 0x003F3EAA (lr=0x003F3EAF) -> hsb_prealloc_sleep_tramp (Fix B1 ARM OS_Sleep(50->2) @ 0x0055BAF4)
 * - 0x003F19F6 (lr=0x003F19FB) -> hsb_lock80_on_tramp (Fix B2 pre ON 0x80 missed-pulse record)
 * - 0x00A05C96 (lr=0x00A05C9B) -> hsb_lock400k_off_tramp (Fix B2 post OFF 0x400000 0x80 recovery)
 * - 0x0041DF5A (lr=0x0041DF5F) & 0x0041DF9A (lr=0x0041DF9F) -> hsb_select12_tramp ( inAsync Lossless 12-bit)
 * - 0x00445F18 (lr=0x00445F1D) & 0x00449776 (lr=0x0044977B) -> hsb_sync_mode_tramp ( inSync Lossless 12-bit)
 * - 0x00A0B356 (lr=0x00A0B35B) -> hsb_endread0_sleep_tramp ( APS-C 30fps Stage_EndRead0 OS_Sleep(1) skip)
 * - 0x004053F8 (lr=0x004053FD) & 0x004050CA (lr=0x004050CF) -> hsb_de_flag_tramp (DoubleEncode bypass)
 *
 * Linker-bound symbols for CMD 0x4000 chaining:
 * - hsb_cmd4000_main_next_sym = cdng_cmd4000_main_bridge | 1 (or dcal_cmd4000_main_bridge | 1 standalone)
 * - hsb_cmd4000_pre_next_sym = cdng_cmd4000_pre_bridge | 1 (or dcal_cmd4000_pre_bridge | 1 standalone)
 */
.syntax unified
.arch armv7-a
.thumb

.section .text.vfx_mlut_bridges,"ax",%progbits

.global hsb_cmd4000_main_bridge
.type hsb_cmd4000_main_bridge,%function
.thumb_func
hsb_cmd4000_main_bridge:
    ldr.w pc, 1f
    .balign 4
1:  .word hsb_cmd4000_main_tramp

.global hsb_cmd4000_pre_bridge
.type hsb_cmd4000_pre_bridge,%function
.thumb_func
hsb_cmd4000_pre_bridge:
    ldr.w pc, 1f
    .balign 4
1:  .word hsb_cmd4000_pre_tramp

.global hsb_calc_interval_bridge
.type hsb_calc_interval_bridge,%function
.thumb_func
hsb_calc_interval_bridge:
    ldr.w pc, 1f
    .balign 4
1:  .word hsb_calc_interval_tramp

.global hsb_opt_dispatch_bridge
.type hsb_opt_dispatch_bridge,%function
.thumb_func
hsb_opt_dispatch_bridge:
    ldr.w pc, 1f
    .balign 4
1:  .word hsb_opt_dispatch_tramp

.section .text.hsb_tramps,"ax",%progbits

.global hsb_cmd4000_main_tramp
.type hsb_cmd4000_main_tramp,%function
.thumb_func
hsb_cmd4000_main_tramp:
    push {r0, r1, r2, r3, ip, lr}
    bl hsb_is_req
    cbz r0, .Lhsb_main_chain
    ldr r0, [sp, #0]
    bl hsb_handle_cmd4000
    add sp, sp, #20
    pop {pc}
.Lhsb_main_chain:
    pop {r0, r1, r2, r3, ip, lr}
    ldr.w pc, 1f
    .balign 4
1:  .word hsb_cmd4000_main_next_sym

.global hsb_cmd4000_pre_tramp
.type hsb_cmd4000_pre_tramp,%function
.thumb_func
hsb_cmd4000_pre_tramp:
    push {r0, r1, r2, r3, ip, lr}
    bl hsb_is_req
    cbz r0, .Lhsb_pre_chain
    movs r0, #0
    add sp, sp, #20
    pop {pc}
.Lhsb_pre_chain:
    pop {r0, r1, r2, r3, ip, lr}
    ldr.w pc, 1f
    .balign 4
1:  .word hsb_cmd4000_pre_next_sym

/*
 * Hook 3: 0x00415EC0 (CalcIntervalTime, strictly Electronic Shutter ctx+0x1408 == 1)
 * Original: 00 f0 64 f8 bl #0x00415F8C (CalcIntervalTime_NotTD)
 */
.global hsb_calc_interval_tramp
.type hsb_calc_interval_tramp,%function
.thumb_func
hsb_calc_interval_tramp:
    push {r0, r1, r2, r3, ip, lr}
    mov r0, r4
    bl hsb_override_interval_ms
    cbz r0, .Lhsb_interval_stock
    add sp, sp, #20
    pop {pc}
.Lhsb_interval_stock:
    pop {r0, r1, r2, r3, ip, lr}
    ldr.w pc, 1f
    .balign 4
1:  .word 0x00415F8D

/*
 * Shared lr-disambiguated dispatcher for all 16 optimization BL sites (+0 B in .cp_ext_text!).
 * Preserves ALL registers r0..r12 & sp intact before branching to each hook trampoline!
 */
.global hsb_opt_dispatch_tramp
.type hsb_opt_dispatch_tramp,%function
.thumb_func
hsb_opt_dispatch_tramp:
    push {r0, r1}
    uxth r0, lr
    movw r1, #0x062F
    cmp r0, r1
    beq .Lgo_capinit
    movw r1, #0x1097
    cmp r0, r1
    beq .Lgo_nce_margin
    movw r1, #0x0B55
    cmp r0, r1
    beq .Lgo_nce_vd
    movw r1, #0x2CDD
    cmp r0, r1
    beq .Lgo_bwlimit
    movw r1, #0x2CBF
    cmp r0, r1
    beq .Lgo_exp_vlines
    movw r1, #0x3753
    cmp r0, r1
    beq .Lgo_lock400k_on
    movw r1, #0x5491
    cmp r0, r1
    beq .Lgo_lock400k_on
    movw r1, #0x3EAF
    cmp r0, r1
    beq .Lgo_prealloc_sleep
    movw r1, #0x19FB
    cmp r0, r1
    beq .Lgo_lock80_on
    movw r1, #0x5C9B
    cmp r0, r1
    beq .Lgo_lock400k_off
    movw r1, #0xDF5F
    cmp r0, r1
    beq .Lgo_select12
    movw r1, #0xDF9F
    cmp r0, r1
    beq .Lgo_select12
    movw r1, #0x5F1D
    cmp r0, r1
    beq .Lgo_sync_mode
    movw r1, #0x977B
    cmp r0, r1
    beq .Lgo_sync_mode
    movw r1, #0xB35B
    cmp r0, r1
    beq .Lgo_endread0_sleep
    /* Fast E-Shutter 1/10000-1/25600 (8 BL sites sharing hsb_opt_dispatch_bridge) */
    movw r1, #0xE761
    cmp r0, r1
    beq .Lgo_es_gate_d6a
    movw r1, #0xC00F
    cmp r0, r1
    beq .Lgo_es_ae_9c
    movw r1, #0xC429
    cmp r0, r1
    beq .Lgo_es_ae_ceiling1
    movw r1, #0xC733
    cmp r0, r1
    beq .Lgo_es_ae_ceiling2
    movw r1, #0x6A55
    cmp r0, r1
    beq .Lgo_es_manual_max_tv
    movw r1, #0x913D
    cmp r0, r1
    beq .Lgo_es_2c9138
    movw r1, #0x923B
    cmp r0, r1
    beq .Lgo_es_2c9236
    movw r1, #0x988D
    cmp r0, r1
    beq .Lgo_es_2c9888
    /* Bulb Timer 6 BL hooks with unique lr16s (frees 48 B in .og_cp_gates3!) */
    movw r1, #0x079F
    cmp r0, r1
    beq .Lgo_blbt_cap_start
    movw r1, #0x7679
    cmp r0, r1
    beq .Lgo_blbt_split_sec
    movw r1, #0x754F
    cmp r0, r1
    beq .Lgo_blbt_nonsplit_start
    movw r1, #0xBAA9
    cmp r0, r1
    beq .Lgo_blbt_timer_stop
    movw r1, #0x0ADD
    cmp r0, r1
    beq .Lgo_blbt_cap_reject
    movw r1, #0x14ED
    cmp r0, r1
    beq .Lgo_blbt_end_raw_seq
    pop {r0, r1}
    b hsb_de_flag_tramp
.Lgo_capinit:
    pop {r0, r1}
    b hsb_capinit_tramp
.Lgo_nce_margin:
    pop {r0, r1}
    b hsb_nce_margin_tramp
.Lgo_nce_vd:
    pop {r0, r1}
    b hsb_nce_vd_tramp
.Lgo_bwlimit:
    pop {r0, r1}
    b hsb_bwlimit_tramp
.Lgo_exp_vlines:
    pop {r0, r1}
    b hsb_exp_vlines_tramp
.Lgo_lock400k_on:
    pop {r0, r1}
    b hsb_lock400k_on_tramp
.Lgo_prealloc_sleep:
    pop {r0, r1}
    b hsb_prealloc_sleep_tramp
.Lgo_lock80_on:
    pop {r0, r1}
    b hsb_lock80_on_tramp
.Lgo_lock400k_off:
    pop {r0, r1}
    b hsb_lock400k_off_tramp
.Lgo_select12:
    pop {r0, r1}
    b hsb_select12_tramp
.Lgo_sync_mode:
    pop {r0, r1}
    b hsb_sync_mode_tramp
.Lgo_endread0_sleep:
    pop {r0, r1}
    b hsb_endread0_sleep_tramp
.Lgo_es_gate_d6a:
    pop {r0, r1}
    b.w es_gate_d6a_tramp
.Lgo_es_ae_9c:
    pop {r0, r1}
    b.w es_ae_9c_tramp
.Lgo_es_ae_ceiling1:
    pop {r0, r1}
    b.w es_ae_ceiling1_tramp
.Lgo_es_ae_ceiling2:
    pop {r0, r1}
    b.w es_ae_ceiling2_tramp
.Lgo_es_manual_max_tv:
    pop {r0, r1}
    b.w es_manual_max_tv_tramp
.Lgo_es_2c9138:
    pop {r0, r1}
    b.w es_2c9138_tramp
.Lgo_es_2c9236:
    pop {r0, r1}
    b.w es_2c9236_tramp
.Lgo_es_2c9888:
    pop {r0, r1}
    b.w es_2c9888_tramp
.Lgo_blbt_cap_start:
    pop {r0, r1}
    b.w blbt_cap_start_tramp
.Lgo_blbt_split_sec:
    pop {r0, r1}
    b.w blbt_split_sec_tramp
.Lgo_blbt_nonsplit_start:
    pop {r0, r1}
    b.w blbt_nonsplit_start_tramp
.Lgo_blbt_timer_stop:
    pop {r0, r1}
    b.w blbt_timer_stop_tramp
.Lgo_blbt_cap_reject:
    pop {r0, r1}
    b.w blbt_cap_reject_tramp
.Lgo_blbt_end_raw_seq:
    pop {r0, r1}
    b.w blbt_end_raw_seq_tramp

/*
 * Hook 8a: 0x0041062A (Stage_CaptureInit, right before 0x0041067E CalcIntervalTime)
 * Original: 0e f0 3f fd bl #0x0041F0AC (calls 0x00A111B4 -> 0x0079FA38 -> 0x00778B18 -> 0x007727DA)
 * Live regs: r0 = r4 = ctx (with post-BOL_Decision [ctx+0x694], [ctx+0xB60], [ctx+0x5550], [ctx+0x208]).
 * AAPCS: preserves r4..r11, 8-byte SP alignment at every BL/BLX, preserves r0 across post-disarm!
 */
.global hsb_capinit_tramp
.type hsb_capinit_tramp,%function
.thumb_func
hsb_capinit_tramp:
    push {r0, r1, r2, r3, ip, lr}
    bl hsb_capinit_pre
    ldr r0, [sp, #0]
    ldr r1, [sp, #4]
    ldr r2, [sp, #8]
    ldr r3, [sp, #12]
    ldr.w ip, 1f
    blx ip
    str r0, [sp, #0]
    bl hsb_capinit_post
    ldr r0, [sp, #0]
    add sp, sp, #20
    pop {pc}
    .balign 4
1:  .word 0x0041F0AD

/*
 * Hook 4: 0x00421092 (NextCapExclusion_Start, strictly Electronic Shutter ctx+0x1408 == 1)
 * Original: b0 f5 20 6f cmp.w r0, #0xa00
 * Followed by: 98 bf (it ls) + 4f f4 20 60 (movls.w r0, #0xa00) [6 bytes skipped via lr + 6 -> 0x0042109C]
 * Live regs: r4 = ctx, r0 = margin_q8, r1 = 0x601c (preserved!), r2 = iris_q8, ip = &ctx->0x9d8 (preserved!).
 */
.global hsb_nce_margin_tramp
.type hsb_nce_margin_tramp,%function
.thumb_func
hsb_nce_margin_tramp:
    push {r1, r2, r3, ip, lr}
    mov r1, r0
    mov r0, r4
    bl hsb_nce_adjust_margin
    pop {r1, r2, r3, ip, lr}
    add lr, lr, #6
    bx lr

/*
 * Hook 5: 0x00420B50 (NextCapExclusion Timer 3 expiry @ 0x00420B00)
 * Original: 28 f1 58 f3 bl #0x00949204 (VD phase check -> returns extra VD count 0 or 1)
 */
.global hsb_nce_vd_tramp
.type hsb_nce_vd_tramp,%function
.thumb_func
hsb_nce_vd_tramp:
    push {r0, r1, r2, r3, ip, lr}
    bl hsb_nce_should_bypass_vd
    cbz r0, .Lhsb_nce_vd_stock
    movs r0, #0
    add sp, sp, #20
    pop {pc}
.Lhsb_nce_vd_stock:
    pop {r0, r1, r2, r3, ip, lr}
    ldr.w pc, 1f
    .balign 4
1:  .word 0x00949205

/*
 * Hook 6: Shared DoubleEncode flag loader:
 * - 0x004053F8 (BufferLock): 90 f8 7e 00 ldrb.w r0, [r0, #0x7e]
 * - 0x004050CA (Stage_MainEnc): 95 f8 7e 00 ldrb.w r0, [r5, #0x7e]
 * Live regs: r4 = ctx in BOTH; lr distinguishes Stage_MainEnc (0x004050CF) vs BufferLock (0x004053FD).
 */
.global hsb_de_flag_tramp
.type hsb_de_flag_tramp,%function
.thumb_func
hsb_de_flag_tramp:
    push {r1, r2, r3, ip, lr}
    mov r0, r4
    mov r1, lr
    bl hsb_get_double_encode_flag
    pop {r1, r2, r3, ip, pc}

/*
 * Hook 7: 0x003F2CD8 (SetBWLimit @ 0x003F2C68)
 * Original: d7 f8 08 a0 ldr.w sl, [r7, #8]
 * Live regs: r2 = ctx (untouched!), r4 = param_out_struct, r7 = frame ptr.
 * When sl == 1 and HSB eligible, jump to Sony's native BWLimit-OFF return @ 0x003F2D67.
 */
.global hsb_bwlimit_tramp
.type hsb_bwlimit_tramp,%function
.thumb_func
hsb_bwlimit_tramp:
    ldr.w sl, [r7, #8]
    cmp.w sl, #1
    bne .Lhsb_bwl_stock
    push {r0, r1, r2, r3, ip, lr}
    mov r0, r2
    bl hsb_should_disable_bwlimit
    cbz r0, .Lhsb_bwl_restore
    pop {r0, r1, r2, r3, ip, lr}
    ldr.w pc, 1f
    .balign 4
1:  .word 0x003F2D67
.Lhsb_bwl_restore:
    pop {r0, r1, r2, r3, ip, lr}
.Lhsb_bwl_stock:
    bx lr

/*
 * Hook 8b: 0x00772CBA (0x007727da Exposure V_exp / SHR calculator)
 * Original: c5 f8 f8 00 str.w r0, [r5, #0xf8]
 * Live regs: r5 = ec_calc_struct, r0 = stock V_exp lines, r1 = r8+lr (MUST preserve!).
 * Stores adjusted (or stock) V_exp lines into [r5, #0xf8] AND returns it in r0!
 */
.global hsb_exp_vlines_tramp
.type hsb_exp_vlines_tramp,%function
.thumb_func
hsb_exp_vlines_tramp:
    push {r1, r2, r3, ip, lr}
    mov r1, r0
    mov r0, r5
    bl hsb_adjust_exp_vlines
    str.w r0, [r5, #0xf8]
    pop {r1, r2, r3, ip, pc}

/*
 * Hook 9a (Fix B1): 0x003F3EAA (PreAlloc DMM miss retry loop)
 * Original: 67 f1 24 ee blx #0x0055BAF4 (ARM-mode OS_Sleep(50), bit0 MUST be 0!)
 * AAPCS: 6-reg push (24 B) maintains strict 8-byte SP alignment across bl & blx ip!
 */
.global hsb_prealloc_sleep_tramp
.type hsb_prealloc_sleep_tramp,%function
.thumb_func
hsb_prealloc_sleep_tramp:
    push {r0, r1, r2, r3, ip, lr}
    bl hsb_prealloc_sleep_ms
    ldr r1, [sp, #4]
    ldr r2, [sp, #8]
    ldr r3, [sp, #12]
    ldr.w ip, 1f
    blx ip
    add sp, sp, #20
    pop {pc}
    .balign 4
1:  .word 0x0055BAF4

/*
 * Hook 9b-1 (Fix B2): 0x003F374E & 0x00A0548C (ReleaseLock_ON(0x00400000))
 * Original: e5 f1 88 f6 / d3 f7 e9 ff bl #0x009D9462 (Thumb)
 * Records atomic BIT0 (clears stale BIT1) then tail-calls stock 0x009D9463.
 */
.global hsb_lock400k_on_tramp
.type hsb_lock400k_on_tramp,%function
.thumb_func
hsb_lock400k_on_tramp:
    push {r0, r1, r2, r3, ip, lr}
    bl hsb_on_lock400k_on
    pop {r0, r1, r2, r3, ip, lr}
    ldr.w pc, 1f
    .balign 4
1:  .word 0x009D9463

/*
 * Hook 9b-2 (Fix B2): 0x003F19F6 (ReleaseLock_ON(0x80) right after OFF(0x80) @ 0x003F19F0)
 * Original: e7 f1 34 f5 bl #0x009D9462 (Thumb); live r4 = ctx, r0 = 0x80.
 * Pre-records BIT1 if 0x00400000 is held (closes 1 us race vs 0x00A05C96), then tail-calls
 * stock 0x009D9463 so stock ON(0x80) + 0x00A00BA2 ALWAYS run!
 */
.global hsb_lock80_on_tramp
.type hsb_lock80_on_tramp,%function
.thumb_func
hsb_lock80_on_tramp:
    push {r0, r1, r2, r3, ip, lr}
    mov r0, r4
    bl hsb_on_lock80_on_pre
    pop {r0, r1, r2, r3, ip, lr}
    ldr.w pc, 1f
    .balign 4
1:  .word 0x009D9463

/*
 * Hook 9b-3 (Fix B2): 0x00A05C96 (ONLY ReleaseLock_OFF(0x00400000) in firmware!)
 * Original: d3 f7 10 fc bl #0x009D94BA (Thumb); live r0 = 0x400000.
 * Executes stock OFF(0x400000) first, then recovers missed 0x80 pulse if S2 held & 0x40000 clear.
 */
.global hsb_lock400k_off_tramp
.type hsb_lock400k_off_tramp,%function
.thumb_func
hsb_lock400k_off_tramp:
    push {r0, r1, r2, r3, ip, lr}
    ldr.w ip, 1f
    blx ip
    str r0, [sp, #0]
    bl hsb_on_lock400k_off_post
    ldr r0, [sp, #0]
    add sp, sp, #20
    pop {pc}
    .balign 4
1:  .word 0x009D94BB

/*
 * Hook 10a ( Lossless S/M/L inAsync): 0x0041DF5A (APS-C) & 0x0041DF9A (FF)
 * Original: 0c f2 e0 f4 / 0c f2 c0 f4 bl #0x00A2A91E (Select12bitCheck, Thumb)
 * Live regs: r4 = ctx (CaptureContext*, note [ctx+0x694] is NOT written yet!),
 * r0 = hw_12b_cap_bit (0/1 from 0x0143C738), r1 = file_fmt, r2 = raw_sub, r3 = cap_mode.
 * AAPCS: 6-reg push (24 B) maintains strict 8-byte SP alignment across bl!
 */
.global hsb_select12_tramp
.type hsb_select12_tramp,%function
.thumb_func
hsb_select12_tramp:
    push {r0, r1, r2, r3, ip, lr}
    mov r1, r0
    mov r0, r4
    bl hsb_select12_override
    cbz r0, .Lhsb_select12_stock
    movs r0, #1
    add sp, sp, #20
    pop {pc}
.Lhsb_select12_stock:
    pop {r0, r1, r2, r3, ip, lr}
    ldr.w pc, 1f
    .balign 4
1:  .word 0x00A2A91F

/*
 * Hook 10b ( Lossless S/M/L inSync): 0x00445F18 & 0x00449776
 * Original: 28 f0 18 ff / 25 f0 e9 fa bl #0x0046ED4C (SyncTask 12-bit mode selector, Thumb)
 * Live regs: r0 = sync_cfg (NOT r4!), r1 = is_apsc (0/1), r2 = shutter_mode (1=Elec),
 * r3 = arg3, [sp+0] = arg4, [sp+4] = arg5.
 * AAPCS: pushes 16 B {r4,r5,r6,lr} + 8 B forwarded stack args = 24 B (strict 8-byte SP alignment
 * at both blx 0x0046ED4D and bl hsb_sync_promote_12bit; caller stack untouched; r4..r11 preserved!).
 */
.global hsb_sync_mode_tramp
.type hsb_sync_mode_tramp,%function
.thumb_func
hsb_sync_mode_tramp:
    push {r4, r5, r6, lr}
    mov r4, r0
    mov r5, r1
    mov r6, r2
    sub sp, sp, #8
    ldr ip, [sp, #24]
    str ip, [sp, #0]
    ldr ip, [sp, #28]
    str ip, [sp, #4]
    ldr.w ip, 1f
    blx ip
    add sp, sp, #8
    mov r1, r4
    mov r2, r5
    mov r3, r6
    bl hsb_sync_promote_12bit
    pop {r4, r5, r6, pc}
    .balign 4
1:  .word 0x0046ED4D

/*
 * Hook 11 ( APS-C 30fps): 0x00A0B356 (Stage_EndRead0 OS_Sleep(1))
 * Original: 50 f7 ce e3 blx #0x0055BAF4 (ARM-mode OS_Sleep(1), bit0 MUST be 0!)
 * Live regs: r4 = ctx (CaptureContext*), r0 = 1 (ms). Return r0 is dead (overwritten @ 0x00A0B35A).
 * AAPCS: 6-reg push (24 B) maintains strict 8-byte SP alignment across bl & blx ip;
 * preserves r4..r11 and restores exact r0=1 on passthrough to ARM 0x0055BAF4!
 */
.global hsb_endread0_sleep_tramp
.type hsb_endread0_sleep_tramp,%function
.thumb_func
hsb_endread0_sleep_tramp:
    push {r0, r1, r2, r3, ip, lr}
    mov r0, r4
    bl hsb_endread0_should_skip_sleep
    cbnz r0, .Lhsb_er0_skip
    ldr r0, [sp, #0]
    ldr r1, [sp, #4]
    ldr r2, [sp, #8]
    ldr r3, [sp, #12]
    ldr.w ip, 1f
    blx ip
.Lhsb_er0_skip:
    add sp, sp, #20
    pop {pc}
    .balign 4
1:  .word 0x0055BAF4
