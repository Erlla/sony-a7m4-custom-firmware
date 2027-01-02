/* Feature C (v6.48): Minimal PIC/ASLR-safe AArch64 assembly hooks for CinemaDNG native menu. */
    .text
    .balign 4

/* 1. Commit bypass hook chained ahead of usb_menu_commit_bypass @ 0x050bbec4:
 *    Skip stock PRM commit side effects when x20 matches any of our 4 CinemaDNG leaves:
 *      - MID 154 (0x09a @ 0x05929cb8, RAW视频)
 *      - MID  32 (0x020 @ 0x059145b8, RAW视频分辨率)
 *      - MID  30 (0x01e @ 0x0590a898, RAW视频帧率)
 *      - MID  72 (0x048 @ 0x05911228, RAW压缩比)
 *    Otherwise chain cleanly to prev_menu_commit_bypass (usb_menu_commit_bypass). */
    .global cdng_menu_commit_bypass
    .type cdng_menu_commit_bypass, %function
cdng_menu_commit_bypass:
    adrp x16, cdng_menu_009a_leaf_va
    add  x16, x16, :lo12:cdng_menu_009a_leaf_va
    cmp  x20, x16
    b.eq 1f
    adrp x16, cdng_menu_0020_leaf_va
    add  x16, x16, :lo12:cdng_menu_0020_leaf_va
    cmp  x20, x16
    b.eq 1f
    adrp x16, cdng_menu_001e_leaf_va
    add  x16, x16, :lo12:cdng_menu_001e_leaf_va
    cmp  x20, x16
    b.eq 1f
    adrp x16, cdng_menu_0048_leaf_va
    add  x16, x16, :lo12:cdng_menu_0048_leaf_va
    cmp  x20, x16
    b.eq 1f
    b    prev_menu_commit_bypass
1:
    b    cdng_menu_commit_skip_ret
    .size cdng_menu_commit_bypass, .-cdng_menu_commit_bypass

/* 2. Leaf disabled caution hook chained ahead of usb_leaf_disabled_caution_hook @ 0x01c0ec78:
 *    x1 = clicked leaf pointer; x19/x20/x21 callee-saved.
 *    If cdng_check_leaf_disabled_caution(x1) != 0, branch cleanly to epilogue 0x01c0ec2c;
 *    otherwise restore x1 and chain to prev_leaf_disabled_caution. */
    .global cdng_leaf_disabled_caution_hook
    .type cdng_leaf_disabled_caution_hook, %function
cdng_leaf_disabled_caution_hook:
    stp  x1, x30, [sp, #-16]!
    mov  x0, x1
    bl   cdng_check_leaf_disabled_caution
    ldp  x1, x30, [sp], #16
    cbnz w0, 1f
    b    prev_leaf_disabled_caution
1:
    b    stock_leaf_caution_epilogue
    .size cdng_leaf_disabled_caution_hook, .-cdng_leaf_disabled_caution_hook

/* 3. Submenu disabled caution hook @ 0x01c0ec18 (replaces `add x1, x0, #0x18` = 0x91006001):
 *    x0 = clicked submenu pointer (MID 35 @ 0x5937460, MID 75 @ 0x5940218, MID 171 @ 0x5953e48).
 *    If cdng_check_submenu_disabled_caution(x0) != 0, branch cleanly to epilogue 0x01c0ec2c;
 *    otherwise restore x0, execute original `add x1, x0, #0x18`, and continue at 0x01c0ec1c! */
    .global cdng_submenu_disabled_caution_hook
    .type cdng_submenu_disabled_caution_hook, %function
cdng_submenu_disabled_caution_hook:
    stp  x0, x30, [sp, #-16]!
    bl   cdng_check_submenu_disabled_caution
    mov  w16, w0
    ldp  x0, x30, [sp], #16
    cbnz w16, 1f
    add  x1, x0, #0x18
    b    stock_submenu_caution_cont
1:
    b    stock_leaf_caution_epilogue
    .size cdng_submenu_disabled_caution_hook, .-cdng_submenu_disabled_caution_hook

/* 4. Alt REC functor entry guard @ 0x0272e738 (replaces `stp x29, x30, [sp, #-0x90]!` = fd7bb7a9):
 *    Closes the async functor bypass @ 0x0272eb64..0x0272eb80 (which stores &0x0272e738 when
 *    [0x2923bac()] != 0, bypassing 0x0272eb4c!). If RAW视频==1080P in Movie Live View, toggles
 *    CinemaDNG and returns cleanly; otherwise runs stock prologue and continues at 0x0272e73c. */
    .global cdng_rec_start_272e738_hook
    .type cdng_rec_start_272e738_hook, %function
cdng_rec_start_272e738_hook:
    stp  x29, x30, [sp, #-16]!
    bl   cdng_try_rec_trigger
    cbnz w0, 1f
#ifdef STAGE1C_DREC_4KFF
    bl   drec_4kff_on_272e738_pre
#endif
    ldp  x29, x30, [sp], #16
    stp  x29, x30, [sp, #-0x90]!
    b    stock_rec_272e738_cont
1:
    ldp  x29, x30, [sp], #16
    ret
    .size cdng_rec_start_272e738_hook, .-cdng_rec_start_272e738_hook

/* 5. LCD Live View STBY/REC badge hook @ 0x02188468 (replaces `ldr w0, [x0, #0x528]` = 002845b9):
 *    When CinemaDNG recording is active, returns w0 = 1 so Sony's LCD indicator displays native
 *    REC (0x02004185) instead of STBY (0x02004184); otherwise executes exact stock load! */
    .global cdng_lcd_rec_stby_hook
    .type cdng_lcd_rec_stby_hook, %function
cdng_lcd_rec_stby_hook:
    stp  x0, x30, [sp, #-16]!
    bl   ap_cdng_is_recording
    mov  w16, w0
    ldp  x0, x30, [sp], #16
    cbnz w16, 1f
    ldr  w0, [x0, #0x528]
    b    stock_lcd_rec_stby_cont
1:
    mov  w0, #1
    b    stock_lcd_rec_stby_cont
    .size cdng_lcd_rec_stby_hook, .-cdng_lcd_rec_stby_hook

/* 6. CinemaDNG .SRAW v3 WB metadata +4 entry trampolines (pure Stage 1C PH[28], +0 B PH[26]):
 *    Preserve exact PH[26] entry instructions for cdng_sraw_build_file_header (sub sp, sp, #0x70)
 *    and cdng_sraw_build_frm3 (stp x30, x27, [sp, #-0x50]!, keeping 9th stack arg lmb_seq at [sp, #0x50]). */
    .global cdng_wb_sraw_hdr_orig_cont
    .type cdng_wb_sraw_hdr_orig_cont, %function
cdng_wb_sraw_hdr_orig_cont:
    sub  sp, sp, #0x70
    b    orig_cdng_sraw_build_file_header_plus4
    .size cdng_wb_sraw_hdr_orig_cont, .-cdng_wb_sraw_hdr_orig_cont

    .global cdng_wb_sraw_frm3_orig_cont
    .type cdng_wb_sraw_frm3_orig_cont, %function
cdng_wb_sraw_frm3_orig_cont:
    stp  x30, x27, [sp, #-0x50]!
    b    orig_cdng_sraw_build_frm3_plus4
    .size cdng_wb_sraw_frm3_orig_cont, .-cdng_wb_sraw_frm3_orig_cont
