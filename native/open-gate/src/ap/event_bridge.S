/* GPL-3.0. Unified AP event bridge assembly thunks (chains port_sequence_run -> previous_sequence_run R358 wrapper). */
    .arch armv8-a+fp+simd
    .text
    .balign 4
    .macro callback name,id,index
    .global \name
    .type \name,%function
\name:
    stp x29,x30,[sp,#-224]!
    mov x29,sp
    stp x0,x1,[sp,#16]
    stp x2,x3,[sp,#32]
    stp x4,x5,[sp,#48]
    stp x6,x7,[sp,#64]
    mrs x9,nzcv
    stp x8,x9,[sp,#80]
    stp q0,q1,[sp,#96]
    stp q2,q3,[sp,#128]
    stp q4,q5,[sp,#160]
    stp q6,q7,[sp,#192]
    mov w1,#\id
    bl port_trace_mpr_callback
    ldp q6,q7,[sp,#192]
    ldp q4,q5,[sp,#160]
    ldp q2,q3,[sp,#128]
    ldp q0,q1,[sp,#96]
    ldp x8,x9,[sp,#80]
    msr nzcv,x9
    ldp x6,x7,[sp,#64]
    ldp x4,x5,[sp,#48]
    ldp x2,x3,[sp,#32]
    ldp x0,x1,[sp,#16]
    adrp x16,port_previous_mpr_callbacks
    add x16,x16,:lo12:port_previous_mpr_callbacks
    ldr x16,[x16,#(\index*8)]
    ldp x29,x30,[sp],#224
    br x16
    .size \name,.-\name
    .endm
    callback port_mpr_enter_callback,0x1030,0
    callback port_mpr_stopped_callback,0x1007,1
    callback port_mpr_written_callback,0x1009,2
    callback port_mpr_all_written_callback,0x100a,3
    callback port_mpr_exit_callback,0x1031,4
    callback port_mpr_started_callback,0x1006,5

    .macro save_run_registers
    stp x0,x1,[sp,#16]
    stp x2,x3,[sp,#32]
    stp x4,x5,[sp,#48]
    stp x6,x7,[sp,#64]
    mrs x9,nzcv
    stp x8,x9,[sp,#80]
    stp q0,q1,[sp,#96]
    stp q2,q3,[sp,#128]
    stp q4,q5,[sp,#160]
    stp q6,q7,[sp,#192]
    .endm
    .macro restore_run_registers
    ldp q6,q7,[sp,#192]
    ldp q4,q5,[sp,#160]
    ldp q2,q3,[sp,#128]
    ldp q0,q1,[sp,#96]
    ldp x8,x9,[sp,#80]
    msr nzcv,x9
    ldp x6,x7,[sp,#64]
    ldp x4,x5,[sp,#48]
    ldp x2,x3,[sp,#32]
    ldp x0,x1,[sp,#16]
    .endm

    .global port_mpr_rec_start
    .type port_mpr_rec_start,%function
port_mpr_rec_start:
    stp x29,x30,[sp,#-224]!
    mov x29,sp
    save_run_registers
    bl port_trace_rec_start
    restore_run_registers
    ldp x29,x30,[sp],#224
    b previous_mpr_rec_start
    .size port_mpr_rec_start,.-port_mpr_rec_start

/* Chain into R358's previous_sequence_run (0x9303c94), which saves/restores and executes blr x1. */
    .global port_sequence_run
    .type port_sequence_run,%function
port_sequence_run:
    stp x29,x30,[sp,#-224]!
    mov x29,sp
    save_run_registers
    mov w1,#0
    bl port_trace_sequence_run
    restore_run_registers
    ldp x29,x30,[sp],#224
    b previous_sequence_run
    .size port_sequence_run,.-port_sequence_run

    .global port_sequence_return
    .type port_sequence_return,%function
port_sequence_return:
    stp x29,x30,[sp,#-224]!
    mov x29,sp
    save_run_registers
    mov x0,x20
    mov w1,#1
    bl port_trace_sequence_run
    restore_run_registers
    ldp x29,x30,[sp],#224
    b previous_sequence_return
    .size port_sequence_return,.-port_sequence_return

    .global port_enter_registered
    .type port_enter_registered,%function
port_enter_registered:
    stp x29,x30,[sp,#-224]!
    mov x29,sp
    save_run_registers
    bl port_trace_enter_registered
    restore_run_registers
    ldp x29,x30,[sp],#224
    mov x0,x23
    b continue_enter_registered
    .size port_enter_registered,.-port_enter_registered

    .global port_enter_accepted
    .type port_enter_accepted,%function
port_enter_accepted:
    str w1,[x0,#8]
    stp x29,x30,[sp,#-224]!
    mov x29,sp
    save_run_registers
    bl port_trace_enter_accepted
    restore_run_registers
    ldp x29,x30,[sp],#224
    b continue_enter_accepted
    .size port_enter_accepted,.-port_enter_accepted

/* Patch at R358 fn_9306e84 (0x9306f04): accept BOTH R358's UI wrapper return addr (x12=0x93073fc)
 * AND OpenGate's Phase-3 FF commit bridge return addr (og_r358_commit_ff_ret).
 * Leaf-safe: preserves x30 and all registers except x13 (clobbered on nomatch at 0x9306f0c). */
    .global og_r358_match_lr
    .type og_r358_match_lr,%function
og_r358_match_lr:
    cmp x8,x12
    b.eq 1f
    adrp x13,og_r358_commit_ff_ret
    add x13,x13,:lo12:og_r358_commit_ff_ret
    cmp x8,x13
    b.ne 2f
1:
    b r358_find_slot_match
2:
    b r358_find_slot_nomatch
    .size og_r358_match_lr,.-og_r358_match_lr

/* int og_r358_commit_ff(uint32_t alias)
 * Executes R358 S-FF (0x1606) / HS-FF (0x1607) commit from OpenGate's background Phase 3
 * with a genuine R358 slot frame (r358_slot_enter -> stock_commit -> r358_post_dispatch -> r358_slot_exit).
 * Returns 0 on accepted dispatch, non-zero R358 error code (or -1) on immediate rejection. */
    .global og_r358_commit_ff
    .type og_r358_commit_ff,%function
og_r358_commit_ff:
    sub sp,sp,#0x100
    stp x29,x30,[sp]
    mov x29,sp
    stp x19,x20,[sp,#0x20]
    mov w19,w0
    add x0,sp,#0xc0
    sub x1,sp,#0x240
    mov x2,sp
    mov x3,xzr
    mov x4,xzr
    bl r358_slot_enter
    sub sp,sp,#0x1e0
    mov w0,w19
    bl og_r358_commit_ff_inner
og_r358_commit_ff_ret:
    add sp,sp,#0x1e0
    mov w19,w0
    add x0,sp,#0xc0
    bl r358_slot_exit
    mov w0,w19
    ldp x19,x20,[sp,#0x20]
    ldp x29,x30,[sp]
    add sp,sp,#0x100
    ret
    .size og_r358_commit_ff,.-og_r358_commit_ff

    .type og_r358_commit_ff_inner,%function
og_r358_commit_ff_inner:
    stp x29,x30,[sp,#-0x60]!
    mov x29,sp
    stp x19,x20,[sp,#0x10]
    mov w19,w0
    bl og_native_menu_stock_commit
    adrp x8,r358_frontend_state
    add x8,x8,:lo12:r358_frontend_state
    ldr w9,[x8]
    ldr w10,[x8,#8]
    cbz w9,1f
    cbnz w10,1f
    mov x0,x29
    bl r358_post_dispatch
    adrp x8,r358_frontend_state
    add x8,x8,:lo12:r358_frontend_state
    ldr w0,[x8,#8]
    b 2f
1:
    mov w0,w10
    cbnz w0,2f
    mov w0,#-1
2:
    ldp x19,x20,[sp,#0x10]
    ldp x29,x30,[sp],#0x60
    ret
    .size og_r358_commit_ff_inner,.-og_r358_commit_ff_inner

/* Main 7.07/7.10: XAVC HS 3.5K HD (1920x1080 HEVC LongGOP, res==2) playback + dedicated album badge hooks.
 * Stock appFw.so classifies (codec==1 HEVC, gop==0 LongGOP) ONLY for res==3 (4K -> 5 XAVC HS 4K)
 * and res==4 (8K -> 6 XAVC HS 8K, unused on A7M4), falling through to 0 (UNKNOWN) for res==2:
 *   - 0x360556c & 0x3605618 (internal classifiers used by BOTH playback gates 0x22657bc [x21+0xa88 in 2..5]
 *       & 0x24749a0 [x0+0xb0c] AND UI): return 5 (XAVC HS) for res==2 and res==3 so 100% of Sony's playback
 *       engine accepts and plays XAVC HS 3.5K HD (proven on camera in 7.07)!
 *   - 0x360cc88 (sidb_GetMoviePlayInfo -> ds_movie_param_t[+0x14] -> is_movie_playable_content):
 *       return 5 (XAVC HS) for res==2 and res==3.
 *   - og_hevc_hd_ui_fmt_54dc (hooked ONLY at the 3 UI view-model callers 0x3612b34 / 0x3613d74 / 0x3614fb4
 *       that populate [x23,#0xa80] -> 0x242e758 album badge icon switch):
 *       return 6 ONLY for valid HEVC LongGOP 1920x1080 (maps to patched 0x020024dc "XAVC HS HD" bitmap!),
 *       tail-branching to stock 0x36054dc for all other clips! */
    .global og_hevc_hd_fmt_556c
    .type og_hevc_hd_fmt_556c,%function
og_hevc_hd_fmt_556c:
    cmp w1,#2
    b.eq 1f
    cmp w1,#3
    b.eq 1f
    b hevc_hd_556c_miss
1:
    b hevc_hd_556c_hit
    .size og_hevc_hd_fmt_556c,.-og_hevc_hd_fmt_556c

    .global og_hevc_hd_fmt_5618
    .type og_hevc_hd_fmt_5618,%function
og_hevc_hd_fmt_5618:
    cmp w1,#2
    b.eq 1f
    cmp w1,#3
    b.eq 1f
    b hevc_hd_5618_miss
1:
    b hevc_hd_5618_hit
    .size og_hevc_hd_fmt_5618,.-og_hevc_hd_fmt_5618

    .global og_hevc_hd_fmt_cc88
    .type og_hevc_hd_fmt_cc88,%function
og_hevc_hd_fmt_cc88:
    cmp w3,#2
    b.eq 1f
    cmp w3,#3
    b.eq 1f
    b hevc_hd_cc88_miss
1:
    b hevc_hd_cc88_hit
    .size og_hevc_hd_fmt_cc88,.-og_hevc_hd_fmt_cc88

    .global og_hevc_hd_ui_fmt_54dc
    .type og_hevc_hd_ui_fmt_54dc,%function
og_hevc_hd_ui_fmt_54dc:
    ldrb w1,[x0,#0x26]
    cbz w1,1f
    ldr w1,[x0,#0x28]
    cmp w1,#1
    b.ne 1f
    ldr w1,[x0,#0x2c]
    cbnz w1,1f
    ldr w1,[x0,#0x30]
    cmp w1,#2
    b.ne 1f
    mov w0,#6
    ret
1:
    b stock_sidb_54dc
    .size og_hevc_hd_ui_fmt_54dc,.-og_hevc_hd_ui_fmt_54dc
