/* GPL-3.0. Unified AP event bridge assembly thunks (chains port_sequence_run -> previous_sequence_run R358 wrapper). */
    .arch armv8-a+fp+simd
    .text
    .balign 4
    /* Only the route manager's disconnect has the source pin at caller FP+0x30.
     * Other users of the native receive path must keep their original ABI. */
    .global port_proxy_disconnect_reply
    .type port_proxy_disconnect_reply,%function
port_proxy_disconnect_reply:
    ldr x3,[x29,#8]
    adrp x4,native_disconnect_return
    add x4,x4,:lo12:native_disconnect_return
    cmp x3,x4
    b.eq 1f
    b previous_proxy_disconnect_reply
1:
    ldr x3,[x29]
    add x3,x3,#0x30
    b proxy_observe_disconnect
    .size port_proxy_disconnect_reply,.-port_proxy_disconnect_reply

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

    .macro callback name,id,index
    .global \name
    .type \name,%function
\name:
    stp x29,x30,[sp,#-224]!
    mov x29,sp
    save_run_registers
    mov w1,#\id
    bl port_trace_mpr_callback
    restore_run_registers
    adrp x16,port_previous_mpr_callbacks
    add x16,x16,:lo12:port_previous_mpr_callbacks
    ldr x16,[x16,#(\index*8)]
    ldp x29,x30,[sp],#224
    br x16
    .size \name,.-\name
    .endm
    callback port_mpr_enter_callback,0x1030,0
    callback port_mpr_stopped_callback,0x1007,1
    callback port_mpr_all_written_callback,0x100a,2
    callback port_mpr_exit_callback,0x1031,3
    callback port_mpr_started_callback,0x1006,4

    .global port_sequence_return
    .type port_sequence_return,%function
port_sequence_return:
    stp x29,x30,[sp,#-224]!
    mov x29,sp
    save_run_registers
    mov x0,x20
    bl port_on_sequence_return
    restore_run_registers
    ldp x29,x30,[sp],#224
    b previous_sequence_return
    .size port_sequence_return,.-port_sequence_return

/* v6.96: All 4 R310 single-hop caller-x29-sensitive hooks in hand-written assembly so
 * src/event_bridge.c stays compiled with -fno-omit-frame-pointer without ever breaking
 * R310's single-hop caller FP checks:
 *   - 0x09306340 / 0x093064f4 (mpr_SetMovieRecParam) -> 0x0930b77c -> 0x0930b5b0 requires
 *     [x29, #8] == 0x035a7af8 AND x28 - [[x29], #0x10] == 0x2b0 (x28 is callee-saved).
 *     Fast path (x0 == saved_x0: 4K FF / Stock / Legacy OG / 5.8K): restores x0..x7, x29, x30, sp
 *     and tail-branches `b previous_mpr_set_movie_param_1/2` with 100% unmodified Sony frame.
 *     Slow path (x0 != saved_x0: HEVC OG_35K_HS_* stack copy): keeps x0 = copy ptr, restores x1..x7
 *     AND restores Sony's caller x29 via `ldr x29, [sp]` strictly BEFORE `bl previous_mpr_set_movie_param_1/2`.
 *   - 0x09308bf8 / 0x09308dac (mpr_EnterRec / mpr_ExitRec) -> 0x09308a60 requires BOTH
 *     [x29, #8] == 0x035a7b78/0x035a7bb8 AND x29 + 0x68 == x0 (saved arg0).
 *     Saves/restores x0..x7 + x29, x30 + sp and tail-branches `b previous_mpr_enter_rec/exit_rec`. */
    .macro mpr_set_movie_param_hook name,target
    .global \name
    .type \name,%function
\name:
    sub sp,sp,#0x240
    stp x29,x30,[sp]
    mov x29,sp
    stp x0,x1,[sp,#0x10]
    stp x2,x3,[sp,#0x20]
    stp x4,x5,[sp,#0x30]
    stp x6,x7,[sp,#0x40]
    add x1,sp,#0x50
    bl port_mpr_set_movie_param_prepare
    ldr x9,[sp,#0x10]
    ldp x6,x7,[sp,#0x40]
    ldp x4,x5,[sp,#0x30]
    ldp x2,x3,[sp,#0x20]
    ldr x1,[sp,#0x18]
    cmp x0,x9
    b.ne 1f
    ldp x29,x30,[sp]
    add sp,sp,#0x240
    b \target
1:
    ldr x29,[sp]
    bl \target
    ldp x29,x30,[sp]
    add sp,sp,#0x240
    ret
    .size \name,.-\name
    .endm
    mpr_set_movie_param_hook port_mpr_set_movie_param_1,previous_mpr_set_movie_param_1
    mpr_set_movie_param_hook port_mpr_set_movie_param_2,previous_mpr_set_movie_param_2

    .macro mpr_rec_activity_hook name,target
    .global \name
    .type \name,%function
\name:
    stp x29,x30,[sp,#-0x50]!
    mov x29,sp
    stp x0,x1,[sp,#0x10]
    stp x2,x3,[sp,#0x20]
    stp x4,x5,[sp,#0x30]
    stp x6,x7,[sp,#0x40]
    bl og_movie_adapter_on_native_activity
    ldp x6,x7,[sp,#0x40]
    ldp x4,x5,[sp,#0x30]
    ldp x2,x3,[sp,#0x20]
    ldp x0,x1,[sp,#0x10]
    ldp x29,x30,[sp],#0x50
    b \target
    .size \name,.-\name
    .endm
    mpr_rec_activity_hook port_mpr_enter_rec,previous_mpr_enter_rec
    mpr_rec_activity_hook port_mpr_exit_rec,previous_mpr_exit_rec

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
    .macro hevc_hd_fmt_hook name,reg,hit,miss
    .global \name
    .type \name,%function
\name:
    cmp \reg,#2
    b.eq 1f
    cmp \reg,#3
    b.eq 1f
    b \miss
1:
    b \hit
    .size \name,.-\name
    .endm
    hevc_hd_fmt_hook og_hevc_hd_fmt_556c,w1,hevc_hd_556c_hit,hevc_hd_556c_miss
    hevc_hd_fmt_hook og_hevc_hd_fmt_5618,w1,hevc_hd_5618_hit,hevc_hd_5618_miss
    hevc_hd_fmt_hook og_hevc_hd_fmt_cc88,w3,hevc_hd_cc88_hit,hevc_hd_cc88_miss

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

/* Main 6.04 fix: Live 6.03 proved that C wrapper port_cp_movie_format @ 0x035f8e30 shifted sp by
 * 0x80 and changed 0x35ed6e0's saved LR from 0x035f8e34 to 0x093a1ba8, causing R310's 0x093091f8
 * frame validator ([x8,#8]==0x035f8e34 && [x8]==x8+0xa0) to return 0 on 100% of CMD 0x4000 calls.
 * As a result, r310_ca_encode NEVER expanded 4K FF CMD 0x4000 from 20B -> 164B, CP R356_FF_FLAG
 * (0x00116ae0) stayed 0, and 4K FF stayed in 0x0b20 (2334x1314) for every LV and recording.
 *
 * Fix:
 *   - port_cp_movie_format (hooked at 0x035f8e30 via BL): run pre-sync/trace, restore ALL regs +
 *     exact stock sp/x29/x30 (0x035f8e34), and tail-branch directly to previous_cp_movie_format
 *     (0x35ed6e0) with a 100% unmodified stock stack frame!
 *   - port_cp_movie_format_epilogue (hooked at 0x035f8e44 via B): run post-trace/on_cp_reply
 *     after 0x35ed6e0 returns, then replay stock epilogue (ldp x19,x20,[sp,#0x10]; ldp x29,x30,[sp],#0x50; ret). */
    .global port_cp_movie_format
    .type port_cp_movie_format,%function
port_cp_movie_format:
    stp x29,x30,[sp,#-224]!
    mov x29,sp
    save_run_registers
    ldr x6,[sp]               /* caller x29 (0x35f8ba0 frame key) */
    bl port_cp_movie_format_pre
    restore_run_registers
    ldp x29,x30,[sp],#224
    b previous_cp_movie_format
    .size port_cp_movie_format,.-port_cp_movie_format

    .global port_cp_movie_format_epilogue
    .type port_cp_movie_format_epilogue,%function
port_cp_movie_format_epilogue:
    stp x29,x30,[sp,#-224]!
    mov x29,sp
    save_run_registers
    ldr x0,[sp]               /* caller x29 (0x35f8ba0 frame key) */
    mov x1,x19                /* 20B CMD 0x4000 input buffer (x29 + 0x38) */
    add x2,x0,#0x28           /* 12B CMD 0x4000 reply buffer (x29 + 0x28) */
    bl port_cp_movie_format_post
    restore_run_registers
    ldp x29,x30,[sp],#224
    ldp x19,x20,[sp,#0x10]
    ldp x29,x30,[sp],#0x50
    ret
    .size port_cp_movie_format_epilogue,.-port_cp_movie_format_epilogue

/* Main 6.06: XAVC S 4K 60p/50p (PRM 0x53a) expanded bitrate mapper (18 stock 0x6c8 sites).
 * Input: w0 = PRM 0x53a raw value, x28 = output parameter struct.
 *   8  (200M 4:2:2 10bit) -> [x28,#0xd0]=0x12, [x28,#0xd4]=1
 *   13 (150M 4:2:0 8bit)  -> [x28,#0xd0]=0x10, [x28,#0xd4]=0
 *   14 (140M 4:2:2 10bit) -> [x28,#0xd0]=0x0f, [x28,#0xd4]=1
 *   23 (50M  4:2:2 10bit) -> [x28,#0xd0]=0x08, [x28,#0xd4]=1
 *   25 (50M  4:2:0 8bit)  -> [x28,#0xd0]=0x08, [x28,#0xd4]=0
 * Returns w0 = 1 if matched, 0 otherwise; preserves ALL other registers (x1..x28). */
    .global port_map_s4k60_recset
    .type port_map_s4k60_recset,%function
port_map_s4k60_recset:
    cmp w0,#8
    b.eq 1f
    cmp w0,#13
    b.eq 2f
    cmp w0,#14
    b.eq 3f
    cmp w0,#23
    b.eq 4f
    cmp w0,#25
    b.eq 5f
    mov w0,#0
    ret
1:
    mov w0,#0x12
    b 6f
3:
    mov w0,#0x0f
    b 6f
4:
    mov w0,#0x08
6:
    str w0,[x28,#0xd0]
    mov w0,#1
    str w0,[x28,#0xd4]
    ret
2:
    mov w0,#0x10
    b 7f
5:
    mov w0,#0x08
7:
    stp w0,wzr,[x28,#0xd0]
    mov w0,#1
    ret
    .size port_map_s4k60_recset,.-port_map_s4k60_recset

/* Main 6.06: XAVC S 4K 60p/50p (PRM 0x53a) status/SD-speed ID mapper at 0x2edd83c.
 * Input: w2 = PRM 0x53a raw value. Sets w21 to Sony native bitrate status ID and branches to 0x2edd628. */
    .global port_map_s4k60_status_id
    .type port_map_s4k60_status_id,%function
port_map_s4k60_status_id:
    mov w21,#0x10
    cmp w2,#8
    b.eq 1f
    mov w21,#0x11
    cmp w2,#13
    b.eq 1f
    mov w21,#0x12
    cmp w2,#14
    b.eq 1f
    mov w21,#0x1a
    cmp w2,#23
    b.eq 1f
    mov w21,#0x1b
    cmp w2,#25
    b.eq 1f
    mov w21,#0
1:
    b s4k60_status_done
    .size port_map_s4k60_status_id,.-port_map_s4k60_status_id

/* Main 6.07/6.08: Fix 4KFF H.264 140M/50M crash AND snapback in Sony's Inhibit Solver:
 *   - 0x24d1688 (port_inhibit_map_s4k60_val):
 *       1) ONLY when called from 0x24d1740 (set_value, LR == 0x24d17d0) — NOT from the 4 read-only
 *          inhibit query callers (0x24d1834/0x24d18a8/0x24d192c/0x24d1990) — save the real requested
 *          value w2 into .bss og_inhibit_real_53a / og_inhibit_real_563 (including stock 8/13 so
 *          picking genuine 200M/150M clears any prior 14/23/25!).
 *       2) For ALL 5 callers, map 14/23 -> 8 (4:2:2 10bit) and 25 -> 13 (4:2:0 8bit) so the solver
 *          never returns INT_MIN.
 *   - 0x24d1d38 (port_inhibit_wb1_restore, br x4) & 0x24d1e48 (port_inhibit_wb2_restore, br x5):
 *       All 3 branches of both inhibit_solve() writeback paths converge at these two tail-calls with
 *       w1 = prm_id, w2 = solved_raw_value. Restore w2 = real ONLY when w2 stays in the equivalent
 *       class (w2==8 && real in {14,23}, or w2==13 && real==25); if a genuine constraint forced a
 *       different class (e.g. 8->13), preserve the solver's decision untouched! */
    .global port_inhibit_map_s4k60_val
    .type port_inhibit_map_s4k60_val,%function
port_inhibit_map_s4k60_val:
    cmp w1,#0x53a
    b.eq 10f
    cmp w1,#0x563
    b.ne 3f
10:
    adrp x8,inhibit_set_val_ret
    add x8,x8,:lo12:inhibit_set_val_ret
    cmp x30,x8
    b.ne 1f
    cmp w1,#0x53a
    b.eq 11f
    adrp x9,og_inhibit_real_563
    str w2,[x9,:lo12:og_inhibit_real_563]
    b 1f
11:
    adrp x9,og_inhibit_real_53a
    str w2,[x9,:lo12:og_inhibit_real_53a]
1:
    cmp w2,#14
    b.eq 2f
    cmp w2,#23
    b.eq 2f
    cmp w2,#25
    b.ne 3f
    mov w2,#13
    b 3f
2:
    mov w2,#8
3:
    stp x29,x30,[sp,#-0x40]!
    b inhibit_map_val_cont
    .size port_inhibit_map_s4k60_val,.-port_inhibit_map_s4k60_val

    .macro inhibit_wb_restore name,reg
    .global \name
    .type \name,%function
\name:
    cmp w1,#0x53a
    b.eq 1f
    cmp w1,#0x563
    b.ne 9f
    adrp x8,og_inhibit_real_563
    ldr w9,[x8,:lo12:og_inhibit_real_563]
    b 2f
1:
    adrp x8,og_inhibit_real_53a
    ldr w9,[x8,:lo12:og_inhibit_real_53a]
2:
    cmp w2,#8
    b.ne 3f
    cmp w9,#14
    b.eq 4f
    cmp w9,#23
    b.ne 9f
4:
    mov w2,w9
    b 9f
3:
    cmp w2,#13
    b.ne 9f
    cmp w9,#25
    b.ne 9f
    mov w2,w9
9:
    br \reg
    .size \name,.-\name
    .endm
    inhibit_wb_restore port_inhibit_wb1_restore,x4
    inhibit_wb_restore port_inhibit_wb2_restore,x5

/* Main 6.08 (Bug #2): Fn menu direct-dial handler (0x1ba5b6c @ 0x1ba5b94: cmp w0, #0x335).
 * Stock only calls leaf->commit (0x1c1855c) when item_id == 0x335, skipping commit for MID 34
 * (0x22, File Format) and relying on leaf->set alone. Also commit for MID 34 so Fn direct dial
 * switches cleanly across all 8 custom movie formats + stock without leaving staged=1! */
    .global port_fn_dial_commit_mid34
    .type port_fn_dial_commit_mid34,%function
port_fn_dial_commit_mid34:
    cmp w0,#0x335
    b.eq 1f
    cmp w0,#0x22
    b.eq 1f
    b fn_dial_commit_miss
1:
    b fn_dial_commit_hit
    .size port_fn_dial_commit_mid34,.-port_fn_dial_commit_mid34

/* Main 6.09 R4: Custom Key (C1/C2/etc. -> scr7036_0009 0xd4) & Fn sublist (scr0135_0002 0xc3)
 * deferred onClose commit bridge @ 0x1f064bc (sole epilogue of 0x1f05820, replacing `mov sp, x29`).
 *
 * R358 wraps 0x1f0581c (0x9307370: r358_slot_enter -> bl 0x1f05820 -> r358_slot_exit) and runs
 * r358_post_dispatch at 0x1f0591c (before the screen transition loop 0x1f05f10..0x1f06034 /
 * 0x1f06238 / 0x1f06520). Unlike Main Menu and Fn direct dial, scr7036_0009 (C1/C2 popup) and
 * scr0135_0002 (Fn sublist) only queue closing the screen on ENTER/touch and call leaf_commit
 * (0x1c1855c) inside onClose() AFTER 0x1f0591c has already run, leaving slot->state==2 to be
 * aborted (err=8) by r358_slot_exit (0x93071d8 -> 0x9307a84).
 *
 * At 0x1f064bc (sole exit of 0x1f05820, while x29 is still the live 0x1f05820 frame), check
 * lock-free whether THIS frame's R358 slot has unconsumed state==2; skip with zero overhead for
 * all other events, and flush via r358_post_dispatch(x29) only when onClose staged state==2! */
    .global port_ui_post_transition_dispatch
    .type port_ui_post_transition_dispatch,%function
port_ui_post_transition_dispatch:
    mov sp,x29
    ldp x8,x9,[x29]
    adrp x10,r358_ui_wrapper_ret
    add x10,x10,:lo12:r358_ui_wrapper_ret
    cmp x9,x10
    b.ne 1f
    add x10,x29,#0x240
    cmp x8,x10
    b.ne 1f
    ldr x9,[x8,#0xc0]
    cbz x9,1f
    ldr w10,[x8,#0xc8]
    cmp w10,#0xf
    b.hi 1f
    mov w11,#0x58
    adrp x12,r358_slot_table
    add x12,x12,:lo12:r358_slot_table
    umaddl x11,w10,w11,x12
    ldr w12,[x11,#0x50]
    cmp w12,#2
    b.ne 1f
    ldr x12,[x11,#0x18]
    cmp x12,x9
    b.ne 1f
    ldr x12,[x11,#0x28]
    cmp x12,x29
    b.ne 1f
    ldr x12,[x11,#0x30]
    cmp x12,x8
    b.ne 1f
    mov x0,x29
    bl r358_post_dispatch
1:
    b ui_dispatch_epilogue_cont
    .size port_ui_post_transition_dispatch,.-port_ui_post_transition_dispatch

/* Main 6.09: Fix 4KFF H.264 50M (raw 23/25) immediate crash at sequence_change_hdmi_resolution.cpp:235
 * (0x3183384) and the other 3 stock `sub w0, w0, #4; cmp w0, #0x12` chroma/bit-depth switch sites
 * (0x3183068 HDMI S&Q, 0x3489f28, 0x348a4e4). Maps 23 -> 8 (4:2:2 10bit) & 25 -> 13 (4:2:0 8bit)
 * before `sub w0, w0, #4`, preserving x1..x30 completely (no LR clobber)! */
    .macro s4k60_sub4_hook name,cont
    .global \name
    .type \name,%function
\name:
    cmp w0,#23
    b.eq 1f
    cmp w0,#25
    b.ne 2f
    mov w0,#13
    b 2f
1:
    mov w0,#8
2:
    sub w0,w0,#4
    b \cont
    .size \name,.-\name
    .endm
    s4k60_sub4_hook port_s4k60_hdmi_sq,s4k60_hdmi_sq_cont
    s4k60_sub4_hook port_s4k60_hdmi_nml,s4k60_hdmi_nml_cont
    s4k60_sub4_hook port_s4k60_seq_a,s4k60_seq_a_cont
    s4k60_sub4_hook port_s4k60_seq_b,s4k60_seq_b_cont

    .bss
    .balign 4
    .global og_inhibit_real_53a
og_inhibit_real_53a:
    .space 4
    .global og_inhibit_real_563
og_inhibit_real_563:
    .space 4
    .text
    .balign 4

/* Main 6.07: Media-rate evaluator (0x36180ac) S 4K branches @ 0x3619288 (Normal Movie) & 0x3618364 (S&Q).
 * Stock checks `sub w0, w0, #4; cmp w0, #0x12`, which accepts 14 (140M) but asserts (0x255f/0x2218) on
 * 23 (50M 4:2:2 10bit) and 25 (50M 4:2:0 8bit). Route 23 -> 50M VPC=2 and 25 -> 50M VPC=0! */
    .macro media_rate_s4k_hook name,cont,lbl422,lbl420
    .global \name
    .type \name,%function
\name:
    cmp w0,#23
    b.eq 1f
    cmp w0,#25
    b.eq 2f
    sub w0,w0,#4
    b \cont
1:
    add x1,x29,#0x90
    mov w0,#0x32
    b \lbl422
2:
    add x1,x29,#0x90
    mov w0,#0x32
    b \lbl420
    .size \name,.-\name
    .endm
    media_rate_s4k_hook port_media_rate_s4k_nml,media_rate_nml_cont,media_rate_nml_422,media_rate_nml_420
    media_rate_s4k_hook port_media_rate_s4k_sq,media_rate_sq_cont,media_rate_sq_422,media_rate_sq_420

/* Main 6.13: Reclaim dead/retired slots across AP R49/R55/R310 lineage tables when full,
 * preventing permanent 4KFF 0x5002 -> 0x0b20 degradation after 16 transactions (or 64 PO F3s).
 *
 * 1) port_fj_note_set_alloc @ 0x09303f68 (replaces `cmp w25, #0x10`):
 *    Live: x23=&occupied (held), x21=origin, w19=result, w20=site, x8=0x09311000, w25=reserved.
 *    Normal path (w25 < 16): branches untouched to 0x09303fac (fj_note_set_normal).
 *    Full path (w25 == 16): calls og_fj_note_set_reclaim(origin, result, site) under held lock;
 *    returns slot >= 0 -> unlock @ 0x09304064, else -1 -> stock set_dropped++ @ 0x09303f70. */
    .global port_fj_note_set_alloc
    .type port_fj_note_set_alloc,%function
port_fj_note_set_alloc:
    cmp w25,#16
    b.eq 0f
    b fj_note_set_normal
0:
    mov x0,x21
    mov w1,w19
    mov w2,w20
    bl og_fj_note_set_reclaim
    tbnz w0,#31,1f
    b fj_note_set_unlock
1:
    b fj_note_set_drop
    .size port_fj_note_set_alloc,.-port_fj_note_set_alloc

/* 2) port_fd_registered_reclaim @ 0x09302d00 (replaces `cmp w9, #0x10`):
 *    Live: x8=&occupied (held), x19=manager, x20=s, x22=sequence, w9=slot (0..15 or 16).
 *    Clobbers ONLY dead x10..x17. Evicts oldest FH_DESTROYED (0x20), else oldest
 *    FH_RETIRED && !(FH_LIVE|FH_RUNNING) (0x02 && !0x09) by min creation_cookie (+0x10). */
    .global port_fd_registered_reclaim
    .type port_fd_registered_reclaim,%function
port_fd_registered_reclaim:
    cmp w9,#16
    b.eq 0f
    b fd_registered_store
0:
    adrp x10,fd_ledger_sym
    add x10,x10,:lo12:fd_ledger_sym
    mov w11,#0
    mov w14,#16                  /* tier1 best slot (FH_DESTROYED) */
    mov x15,#-1                  /* tier1 min creation_cookie */
    mov w16,#16                  /* tier2 best slot (FH_RETIRED & !LIVE & !RUNNING) */
    mov x17,#-1                  /* tier2 min creation_cookie */
1:
    ldr w12,[x10,#0x38]          /* state */
    ldr x13,[x10,#0x10]          /* creation_cookie */
    tbz w12,#5,2f                /* FH_DESTROYED (0x20)? */
    cmp w14,#16
    b.eq 11f
    cmp x13,x15
    b.hs 3f
11:
    mov w14,w11
    mov x15,x13
    b 3f
2:
    tbz w12,#1,3f                /* FH_RETIRED (0x02)? */
    tbnz w12,#0,3f               /* !FH_LIVE (0x01)? */
    tbnz w12,#3,3f               /* !FH_RUNNING (0x08)? */
    cmp w16,#16
    b.eq 21f
    cmp x13,x17
    b.hs 3f
21:
    mov w16,w11
    mov x17,x13
3:
    add x10,x10,#0x40
    add w11,w11,#1
    cmp w11,#16
    b.ne 1b
    cmp w14,#16
    b.ne 4f
    cmp w16,#16
    b.eq 5f
    mov w9,w16
    b fd_registered_store
4:
    mov w9,w14
    b fd_registered_store
5:
    b fd_registered_drop
    .size port_fd_registered_reclaim,.-port_fd_registered_reclaim

/* 3) port_po_factory_reclaim @ 0x093015c8 (replaces `b #0x9301610` when all 64 slots occupied):
 *    Live: x0=ticket, x1=record, x8=&ledger_lock (held), x9=cookie, x11=&stats.capacity_drops.
 *    Clobbers ONLY dead x10, x12..x16. Evicts oldest PO_F3_HISTORY (phase==3) by min record_cookie (+0x10). */
    .global port_po_factory_reclaim
    .type port_po_factory_reclaim,%function
port_po_factory_reclaim:
    adrp x10,po_slots_sym
    add x10,x10,:lo12:po_slots_sym
    mov w12,#64
    mov x15,#0                   /* best_ptr */
    mov x16,#-1                  /* min record_cookie */
1:
    ldr w13,[x10,#0x38]          /* phase */
    cmp w13,#3                   /* PO_F3_HISTORY? */
    b.ne 2f
    ldr x14,[x10,#0x10]          /* record_cookie */
    cbz x15,11f
    cmp x14,x16
    b.hs 2f
11:
    mov x15,x10
    mov x16,x14
2:
    add x10,x10,#0x40
    subs w12,w12,#1
    b.ne 1b
    cbz x15,3f
    add x10,x15,#0x20            /* po_factory_write expects x10 == &slot + 0x20 */
    b po_factory_write
3:
    b po_factory_drop
    .size port_po_factory_reclaim,.-port_po_factory_reclaim

/* Main 6.17: Picture Profile ON + Custom Creative Look hang fix (3 surgical hooks):
 * 1) port_lut_n6_domain_report @ 0x09006460 (replaces `cbz w8, #0x09006480` inside n6_step):
 *    When w8 == (intent.off | domain) == 0 (non-Off custom look requested while PP is ON / !domain),
 *    report -0x582 via p4c_report(-0x582, 0) instead of skipping p4c_report forever!
 * 2) port_lut_gui_set_error @ 0x0903e118 (replaces `cmn w0, #0x57f` at p4_gui set_error):
 *    Handle -0x582 by writing "已开启图片配置文件，自定义创意外观不会生效" into p4_gui_context->status (+0x22d4).
 * 3) port_lut_ui_bind_label @ 0x0904ed00 (replaces `mov w8, #-1` at lut_ui_bind_label):
 *    Bind UXC 0x0204e89a for localized 34-language rendering of the PP-ON prompt. */
    .global port_lut_n6_domain_report
    .type port_lut_n6_domain_report,%function
port_lut_n6_domain_report:
    cbnz w8,1f
    mov w0,#-0x582
    mov w1,#0
    bl lut_p4c_report
    b lut_n6_report_done_cont
1:
    b lut_n6_report_ok_cont
    .size port_lut_n6_domain_report,.-port_lut_n6_domain_report

    .global port_lut_gui_set_error
    .type port_lut_gui_set_error,%function
port_lut_gui_set_error:
    cmn w0,#0x582
    b.eq 1f
    cmn w0,#0x57f
    b lut_gui_set_error_cont
1:
    b og_lut_write_pp_status
    .size port_lut_gui_set_error,.-port_lut_gui_set_error

    .global port_lut_ui_bind_label
    .type port_lut_ui_bind_label,%function
port_lut_ui_bind_label:
    stp x29,x30,[sp,#-64]!
    mov x29,sp
    stp x0,x1,[sp,#16]
    stp x2,x3,[sp,#32]
    str x4,[sp,#48]
    bl og_lut_ui_bind_pp_label
    cbnz w0,1f
    ldp x29,x30,[sp],#64
    ret
1:
    ldr x4,[sp,#48]
    ldp x2,x3,[sp,#32]
    ldp x0,x1,[sp,#16]
    ldp x29,x30,[sp],#64
    mov w8,#-1
    b lut_ui_bind_label_cont
    .size port_lut_ui_bind_label,.-port_lut_ui_bind_label

/* Main 6.21: Native 17^3 VFX MLUT 3D-LUT HAITA availability & PP12..15 clamp stubs
 * (linked into unified PT_LOAD[26] RX, 100% ASLR-safe via .rela.dyn R_AARCH64_RELATIVE). */
    .global ap_lut_avail_lt_2
    .type ap_lut_avail_lt_2,%function
ap_lut_avail_lt_2:
    cmp w0,#2
    cset w0,lo
    ret
    .size ap_lut_avail_lt_2,.-ap_lut_avail_lt_2

    .global ap_lut_avail_lt_3
    .type ap_lut_avail_lt_3,%function
ap_lut_avail_lt_3:
    cmp w0,#3
    cset w0,lo
    ret
    .size ap_lut_avail_lt_3,.-ap_lut_avail_lt_3

    .global ap_lut_avail_lt_19
    .type ap_lut_avail_lt_19,%function
ap_lut_avail_lt_19:
    cmp w0,#19
    cset w0,lo
    ret
    .size ap_lut_avail_lt_19,.-ap_lut_avail_lt_19

    .global ap_lut_pp_clamp
    .type ap_lut_pp_clamp,%function
ap_lut_pp_clamp:
    ldr w0,[x0,#4]
    cmp w0,#0xb
    csel w0,wzr,w0,hi
    ret
    .size ap_lut_pp_clamp,.-ap_lut_pp_clamp

    .global ap_lut_pp_clamp4063
    .type ap_lut_pp_clamp4063,%function
ap_lut_pp_clamp4063:
    ldr w0,[x19,#0x104]
    cmp w0,#0xb
    csel w0,wzr,w0,hi
    ret
    .size ap_lut_pp_clamp4063,.-ap_lut_pp_clamp4063

/* Main 6.21: 0x0882 5.8K PAL 50p wire hooks (strictly passive when og_58k_wire_active() == 0,
 * leaving Stock / R359 4KFF / Legacy OG / 3.5K OG & HD 100% untouched):
 *   1) port_58k_format_input @ 0x359F2CC (replaces `stp x29, x30, [sp, #-0x20]!`):
 *      rewrites req[1..7] = {4, 2, 18, 1, 0, "FULL", 0} when 5.8K PAL 50p is active.
 *   2) port_58k_format_wire  @ 0x35F8DF8 (replaces `ldrh w0, [x29, #0x3a]`):
 *      writes message[19] (FP+0x4B) = 0xA9 (5.8K->4K) or 0xAA (5.8K->HD) for "FULL" 4K packets.
 *   3) port_58k_apsc_wire    @ 0x35E5474 (replaces `cmp w0, #1`):
 *      forces APS-C wire w0=2 (Full Frame) when 5.8K PAL 50p is active.
 *   4) port_58k_frame_size_wire @ 0x35F2DE0 (replaces `ldr w0, [x0, #8]`):
 *      forces frame_size wire w0=0 (Full Frame) when 5.8K PAL 50p is active. */
    .global port_58k_format_input
    .type port_58k_format_input,%function
port_58k_format_input:
    stp x29,x30,[sp,#-32]!
    stp x0,x1,[sp,#16]
    bl og_58k_prepare_format_input
    ldp x0,x1,[sp,#16]
    ldp x29,x30,[sp],#32
    stp x29,x30,[sp,#-0x20]!
    b native_58k_format_input_cont
    .size port_58k_format_input,.-port_58k_format_input

    .global port_58k_format_wire
    .type port_58k_format_wire,%function
port_58k_format_wire:
    ldr w8,[x19,#4]
    cmp w8,#4
    b.ne 1f
    ldr w8,[x19,#0x18]
    mov w9,#0x4655
    movk w9,#0x4c4c,lsl #16
    cmp w8,w9
    b.ne 1f
    str x30,[sp,#-16]!
    bl og_58k_wire_active
    ldr x30,[sp],#16
    cmp w0,#7
    b.eq 2f
    cmp w0,#8
    b.ne 1f
    mov w8,#0xaa
    strb w8,[x29,#0x4b]
    b 1f
2:
    mov w8,#0xa9
    strb w8,[x29,#0x4b]
1:
    ldrh w0,[x29,#0x3a]
    b native_58k_format_wire_cont
    .size port_58k_format_wire,.-port_58k_format_wire

    .global port_58k_apsc_wire
    .type port_58k_apsc_wire,%function
port_58k_apsc_wire:
    stp x0,x1,[sp,#-32]!
    stp x2,x30,[sp,#16]
    bl og_58k_wire_active
    mov w9,w0
    ldp x2,x30,[sp,#16]
    ldp x0,x1,[sp],#32
    cbz w9,1f
    mov w0,#2
1:
    cmp w0,#1
    b native_58k_apsc_wire_cont
    .size port_58k_apsc_wire,.-port_58k_apsc_wire

    .global port_58k_frame_size_wire
    .type port_58k_frame_size_wire,%function
port_58k_frame_size_wire:
    ldr w0,[x0,#8]
    stp x0,x1,[sp,#-32]!
    stp x2,x30,[sp,#16]
    bl og_58k_wire_active
    mov w9,w0
    ldp x2,x30,[sp,#16]
    ldp x0,x1,[sp],#32
    cbz w9,1f
    mov w0,#0
1:
    b native_58k_frame_size_wire_cont
    .size port_58k_frame_size_wire,.-port_58k_frame_size_wire

/* Main 6.04: Disable Custom Creative Look (MID 1589 = 0x635) & suppress its CP color whenever
 * Log Shooting is active in Movie/S&Q (ap_lut_log_shooting_active() != 0), 100% ASLR-safe:
 *   1) port_lut_n6_effective_pp @ 0x09005a60 (replaces `blr x8` inside n6_capture):
 *      calls stock PP getter x8 (0x1c6345c); if 0 and Log Shooting is active, returns 0x100 so
 *      n6_capture forces domain_ok=0 and Native DCP ctl sends P3G_OFF to unload CP LUT.
 *   2) port_custcl_cache_flag @ 0x01c1ee98 (replaces `ldr x5, [x2, #0xb0]`):
 *      marks cache[0x635]+1 = 1 (has_disable_b0) at boot.
 *   3) port_custcl_cached_disable_fn @ 0x01c1ed84 (replaces `ldr x0, [x21, #0xb0]`):
 *      returns &port_custcl_is_disabled when leaf* == &CustCL_635 (0x08f60000).
 *   4) port_custcl_direct_disable_fn @ 0x01c07634 (replaces `ldr x0, [x0, #0xb0]`):
 *      returns &port_custcl_is_disabled when leaf* == &CustCL_635 (0x08f60000). */
    .global port_lut_n6_effective_pp
    .type port_lut_n6_effective_pp,%function
port_lut_n6_effective_pp:
    stp x29,x30,[sp,#-16]!
    mov x29,sp
    blr x8
    cbnz w0,1f
    bl ap_lut_n6_suppressed
    cbz w0,1f
    mov w0,#0x100
1:
    ldp x29,x30,[sp],#16
    ret
    .size port_lut_n6_effective_pp,.-port_lut_n6_effective_pp

    .global port_custcl_is_disabled
    .type port_custcl_is_disabled,%function
port_custcl_is_disabled:
    b ap_custcl_menu_disabled
    .size port_custcl_is_disabled,.-port_custcl_is_disabled

    .global port_custcl_cache_flag
    .type port_custcl_cache_flag,%function
port_custcl_cache_flag:
    cmp w1,#0x635
    b.ne 1f
    mov x5,#1
    b custcl_cache_flag_cont
1:
    ldr x5,[x2,#0xb0]
    b custcl_cache_flag_cont
    .size port_custcl_cache_flag,.-port_custcl_cache_flag

    .global port_custcl_cached_disable_fn
    .type port_custcl_cached_disable_fn,%function
port_custcl_cached_disable_fn:
    adrp x0,custcl_leaf_635_sym
    add x0,x0,:lo12:custcl_leaf_635_sym
    cmp x21,x0
    b.ne 1f
    adrp x0,port_custcl_is_disabled
    add x0,x0,:lo12:port_custcl_is_disabled
    b custcl_cached_disable_cont
1:
    ldr x0,[x21,#0xb0]
    b custcl_cached_disable_cont
    .size port_custcl_cached_disable_fn,.-port_custcl_cached_disable_fn

    .global port_custcl_direct_disable_fn
    .type port_custcl_direct_disable_fn,%function
port_custcl_direct_disable_fn:
    adrp x1,custcl_leaf_635_sym
    add x1,x1,:lo12:custcl_leaf_635_sym
    cmp x0,x1
    b.ne 1f
    adrp x0,port_custcl_is_disabled
    add x0,x0,:lo12:port_custcl_is_disabled
    b custcl_direct_disable_cont
1:
    ldr x0,[x0,#0xb0]
    b custcl_direct_disable_cont
    .size port_custcl_direct_disable_fn,.-port_custcl_direct_disable_fn

    /* Main 6.09: MenuFacade::showDisabledItemCaution @ 0x01c0ec78 (replaces `ldr x0, [x1, #0x80]`):
     * CustCL_0x635 (0x8f60000) has +0x80 == 0 and +0xb8 == 0x4e21, so stock 0x01c0ec7c fell into
     * hardcoded 0x3b98 -> generic "This function is currently disabled" (caution 0x395).
     * Redirect x1 to stock CreativeLook_0x1f2 (0x5923b08) at 0x01c0ec80 so CustCL executes the
     * exact stock InhibitCautionMgr::vt[0](mgr, &(0x5923b08+0x64)=&0x0690) path (caution 0x2b5:
     * "Cannot perform this operation or setting... Picture Profile: On" / Log Shooting: On). */
    .global port_custcl_disabled_caution
    .type port_custcl_disabled_caution,%function
port_custcl_disabled_caution:
    adrp x0,custcl_leaf_635_sym
    add x0,x0,:lo12:custcl_leaf_635_sym
    cmp x1,x0
    b.ne 1f
    adrp x1,cl_leaf_1f2_sym
    add x1,x1,:lo12:cl_leaf_1f2_sym
    b custcl_caution_vt0_path
1:
    ldr x0,[x1,#0x80]
    b custcl_caution_cbz_path
    .size port_custcl_disabled_caution,.-port_custcl_disabled_caution

/* Main 6.12: Serialize synchronous (reply != NULL, x22 != 0) callers of stock ap_infra_exec_wait
 * (0x035ed6e0) BEFORE inserting (api_id, &promise) into RB-tree 0x8a99ae0 (0x035ed79c) and
 * allocating on UIPC 0x90030001 (0x035ed86c).
 *
 * Root cause proved from live 6.11 hang: stock 0x035ed6e0 acquires mutex 0x8a999c8 ONLY at 0x035ed880
 * AFTER RB-tree insert. When the 50 Hz worker calls cp_ogcp_rpc(api_id=0x4000) concurrently with
 * Seq 0xf3 calling CMD 0x4000, the thread blocked on 0x8a999c8 steals the leftmost RB-tree match
 * (0x035ed2a8) when CP replies on 0x80020002 -> permanent AB-BA deadlock (GMSGQ 2 A=1, GMSGQ 1 A=2,
 * GMSGQ 3E0 C=0).
 *
 * Fix: og_infra_sync_mtx (.bss zero-initialized pthread_mutex_t, identical to stock 0x8a999c8) is
 * acquired at 0x035ed798 (leaving sp/x29/[x29,#8] 100% untouched for R310 0x093091f8!) and released
 * at 0x035ed8e4 right after unlocking 0x8a999c8 (strict LIFO order, zero re-entrancy, zero impact
 * on reply == NULL async callers). */
    .global port_infra_sync_enter
    .type port_infra_sync_enter,%function
port_infra_sync_enter:
    cbz x22,1f
    adrp x0,og_infra_sync_mtx
    add x0,x0,:lo12:og_infra_sync_mtx
    adrp x16,stock_mutex_lock_183b6d4
    add x16,x16,:lo12:stock_mutex_lock_183b6d4
    blr x16
    b infra_sync_enter_cont
1:
    b infra_sync_skip_rbtree
    .size port_infra_sync_enter,.-port_infra_sync_enter

    .global port_infra_sync_exit
    .type port_infra_sync_exit,%function
port_infra_sync_exit:
    stp x29,x30,[sp,#-32]!
    mov x29,sp
    adrp x16,stock_unique_lock_dtor_183b730
    add x16,x16,:lo12:stock_unique_lock_dtor_183b730
    blr x16
    cbz x22,1f
    adrp x8,og_infra_sync_mtx
    add x8,x8,:lo12:og_infra_sync_mtx
    str x8,[sp,#16]
    add x0,sp,#16
    adrp x16,stock_unique_lock_dtor_183b730
    add x16,x16,:lo12:stock_unique_lock_dtor_183b730
    blr x16
    mov w8,#1
    movk w8,#0x9003,lsl #16
    cmp w23,w8
    b.ne 1f
    bl og_cp_sync_reply_observed
1:
    ldp x29,x30,[sp],#32
    ret
    .size port_infra_sync_exit,.-port_infra_sync_exit

    .bss
    .balign 8
    .global og_infra_sync_mtx
og_infra_sync_mtx:
    .space 64
    .text
    .balign 4

/* Main 6.09: Skip stock PRM 0x809 (VF HDR Display) 0x01c0a2dc + 0x0256dee8 commit side effects
 * for MID 0x42c (LCD Calibration, leaf 0x5933850) at 0x050bbec4 (replaces `ldr x0, [x19]`).
 * PIE/ASLR-safe via adrp+add against dcal_menu_leaf_va; matches Custom LUT / Custom CL bypass. */
    .global port_dcal_menu_commit_bypass
    .type port_dcal_menu_commit_bypass,%function
port_dcal_menu_commit_bypass:
    adrp x16,dcal_menu_leaf_va
    add  x16,x16,:lo12:dcal_menu_leaf_va
    cmp  x20,x16
    b.eq 1f
    ldr  x0,[x19]
    b    dcal_menu_commit_orig_ret
1:
    b    dcal_menu_commit_skip_ret
    .size port_dcal_menu_commit_bypass,.-port_dcal_menu_commit_bypass

/* Main 6.28: Still-Photo 4-Dial (Front Dial, Rear Dial L, Rear Dial R, Control Wheel) Custom Creative Look
 * (MID 1589 = 0x635) runtime support inside execute_dial_function (0x01be7f04):
 *   1) port_dial_lock_custcl @ 0x01be803c (replaces `cmp w20, #0x59b`):
 *      includes 0x635 in the dial-lock (w25 != 0) Operation Lock caution (0x3ea) whitelist.
 *   2) port_dial_exec_custcl @ 0x01be81ec (replaces `b.ne #0x1be80c0` right after `cmp w20, #0x59b`):
 *      dispatches 0x635 to ap_dial_exec_custcl(ctrl=x21, step=w22, dial_type=w24) and returns cleanly. */
    .global port_dial_lock_custcl
    .type port_dial_lock_custcl,%function
port_dial_lock_custcl:
    cmp  w20,#0x59b
    b.eq 1f
    cmp  w20,#0x635
    b.eq 1f
    b    dial_lock_not_locked
1:
    b    dial_lock_caution_3ea
    .size port_dial_lock_custcl,.-port_dial_lock_custcl

    .global port_dial_exec_custcl
    .type port_dial_exec_custcl,%function
port_dial_exec_custcl:
    b.eq 1f
    cmp  w20,#0x635
    b.ne 2f
    mov  x0,x21
    mov  w1,w22
    mov  w2,w24
    bl   ap_dial_exec_custcl
    b    dial_exec_done_cont
1:
    b    dial_exec_59b_cont
2:
    b    dial_exec_assert_cont
    .size port_dial_exec_custcl,.-port_dial_exec_custcl

/* Main 6.52: Resume unified LCD + EVF movie_rec_time formatter @ 0x0241ccac
 * (single 4-byte B hook overwrote `mov w0, #-1` [0x12800000] -> resumes at 0x0241ccb0). */
    .global stock_movie_rec_time_resume
    .type stock_movie_rec_time_resume,%function
stock_movie_rec_time_resume:
    mov  w0,#-1
    b    stock_movie_rec_time_cont
    .size stock_movie_rec_time_resume,.-stock_movie_rec_time_resume

/* Main 6.63: Hide all 12 custom-repurposed dormant MenuDB leaves from Sony's stock PTP
 * RemotePresenter (`remote_presenter::is_menu_supported` @ 0x024506b8, preimage `fd7bbea9`).
 *
 * Root cause (live v6.62 Still Format -> HEIF black-screen SIGABRT & cold-bootloop risk):
 *   Stage 1C activated dormant Still-HEIF Alt leaves MID 32 (pub 0x20, RAW视频分辨率) and
 *   MID 30 (pub 0x1e, RAW视频帧率) with col19=1. Switching Still Format -> HEIF in any
 *   non-RAW-only mode triggers RemotePresenter (even with no PC/USB remote!) to append
 *   MID 32 onto MID 14 in PTP 0xD203 (0x0248317c) and MID 30 onto MID 12 in PTP 0xD252
 *   (0x02483988), overflowing set_data_enum<u8, 4u> (0x02482648: cmp w0, #3) -> assert at
 *   remote_presenter.h:656 -> SIGABRT, plus corrupting enable flags via is_menu_disabled().
 *
 * Safety proof (appFw.so):
 *   - All 580 callers of 0x024506b8 are strictly RemotePresenter (79) +
 *     ptp::is_device_prop_supported (501); 0 in-camera MenuDB UI callers, 0 .rela.dyn refs.
 *   - All 13 filtered pub_ids had col19 == 0 in stock A7M4 6.02 (0 stock PTP properties lost).
 *   - Pure ARMv8.0-A ALU/branch (100 B RX, 0 LSE, 0 FP/SIMD, 100% ASLR-safe PC-relative). */
    .global og_remote_presenter_is_menu_supported_hook
    .type og_remote_presenter_is_menu_supported_hook,%function
og_remote_presenter_is_menu_supported_hook:
    cmp  w0,#0x01e              /* CDNG MID 30    (RAW视频帧率)    — fixes PTP 0xD252 HEIF assert */
    b.eq 1f
    cmp  w0,#0x020              /* CDNG MID 32    (RAW视频分辨率)  — fixes PTP 0xD203 HEIF assert */
    b.eq 1f
    cmp  w0,#0x048              /* CDNG MID 72    (RAW压缩比) */
    b.eq 1f
    cmp  w0,#0x09a              /* CDNG MID 154   (RAW视频)        — stops bogus PTP exposure */
    b.eq 1f
    sub  w8,w0,#0x0a8           /* LENSWB MID 169 (0x0a8) + LTC MID 170 (0x0a9) */
    cmp  w8,#1
    b.ls 1f
    cmp  w0,#0x122              /* HSB  MID 0x123 (高速连拍)       — stops bogus PTP 0xD12F */
    b.eq 1f
    cmp  w0,#0x1b0              /* BLBT MID 0x1bc (BULB定时器设置) — hides unverified PTP 0xD2A4..0xD2A8 */
    b.eq 1f
    cmp  w0,#0x1e7              /* DBL  MID 0x1f3 (多重曝光)       — stops bogus PTP exposure */
    b.eq 1f
    cmp  w0,#0x41a              /* DCAL MID 0x42c (LCD Calibration) */
    b.eq 1f
    cmp  w0,#0x430              /* WFM2 MID 0x443 (波形图显示) */
    b.eq 1f
    cmp  w0,#0x433              /* HIST MID 0x446 (直方图水平线) */
    b.eq 1f
    sub  w8,w0,#0x448           /* USB  MID 0x45b..0x45e (pub 0x448..0x44b) */
    cmp  w8,#3
    b.ls 1f
    stp  x29,x30,[sp,#-0x20]!
    b    stock_rp_is_menu_supported_cont
1:
    mov  w0,#0
    ret
    .size og_remote_presenter_is_menu_supported_hook,.-og_remote_presenter_is_menu_supported_hook

/* Path C: Map Custom Log (0x41..0x45: ARRI LogC3 / RED Log3G10 / Panasonic V-Log / FUJIFILM F-Log2 /
 * FUJIFILM F-Log2 C) CaptureGammaEquation -> 0x0b (S-Log3) at all 6 sidb::Select default `mov w0, #0x15`
 * sites (0x3612c68/0x3613ea8/0x36150e8/0x360dcfc/0x360ee4c/0x360ffb4) so g_pb_gamma_enum (0x8003360)
 * passes all 6 Sony playback gates (seq 0x1c4/0x1c5/OSD/ap_playback_lut.c) while g_pb_content_info+0xACC
 * retains raw 0x41..0x45. Pure ARMv8.0-A (24 B RX, 0 LSE, 0 FP/SIMD, clobbers only w0/x30/NZCV). */
    .global og_pblut_map_unknown_gamma
    .type og_pblut_map_unknown_gamma,%function
og_pblut_map_unknown_gamma:
    sub  w0,w1,#0x41
    cmp  w0,#4
    mov  w0,#0x15
    b.hi 1f
    mov  w0,#0x0b
1:
    ret
    .size og_pblut_map_unknown_gamma,.-og_pblut_map_unknown_gamma

/* v6.82 PH[26] -> PH[28] (Stage 1C sq_custom_ap.c) S&Q policy seam stubs (36 B total;
 * each called via exactly 1 BL in PH[26] and exported in ap_build.json sq_seam_sites). */
    .global sq_is_true_sq_stub
    .type sq_is_true_sq_stub,%function
sq_is_true_sq_stub:
    mov  w0,#0
    ret
    .size sq_is_true_sq_stub,.-sq_is_true_sq_stub

    .global sq_mode_allowed_stub
    .type sq_mode_allowed_stub,%function
sq_mode_allowed_stub:
    mov  w0,#0
    ret
    .size sq_mode_allowed_stub,.-sq_mode_allowed_stub

    .global sq_ff_crop_override_stub
    .type sq_ff_crop_override_stub,%function
sq_ff_crop_override_stub:
    mov  w0,#0
    ret
    .size sq_ff_crop_override_stub,.-sq_ff_crop_override_stub

    .global sq_on_enter_policy_stub
    .type sq_on_enter_policy_stub,%function
sq_on_enter_policy_stub:
    b    og_sq_suspend_ff
    .size sq_on_enter_policy_stub,.-sq_on_enter_policy_stub

    .global sq_cap_fps_option_disabled_stub
    .type sq_cap_fps_option_disabled_stub,%function
sq_cap_fps_option_disabled_stub:
    mov  x0,#0
    ret
    .size sq_cap_fps_option_disabled_stub,.-sq_cap_fps_option_disabled_stub
