/* Milestone 1C (v6.34): Minimal PIC/ASLR-safe AArch64 assembly hooks for MAIN_704 appFw.so. */
    .text
    .balign 4

/* 1. Commit bypass hook @ 0x050bbec4:
 *    Skip stock PRM 0x82c/0x82b/0x82a/0x82e commit side effects when x20 == MID 0x45d (0x594e548),
 *    MID 0x45c (0x596b110), MID 0x45b (0x596b050), OR MID 0x45e (0x5960400); otherwise chain to
 *    MAIN_704 port_dcal_menu_commit_bypass (0x93a120c). */
    .global usb_menu_commit_bypass
    .type usb_menu_commit_bypass, %function
usb_menu_commit_bypass:
    adrp x16, usb_menu_045d_leaf_va
    add  x16, x16, :lo12:usb_menu_045d_leaf_va
    cmp  x20, x16
    b.eq 1f
    adrp x16, usb_menu_045c_leaf_va
    add  x16, x16, :lo12:usb_menu_045c_leaf_va
    cmp  x20, x16
    b.eq 1f
    adrp x16, usb_menu_045b_leaf_va
    add  x16, x16, :lo12:usb_menu_045b_leaf_va
    cmp  x20, x16
    b.eq 1f
    adrp x16, usb_menu_045e_leaf_va
    add  x16, x16, :lo12:usb_menu_045e_leaf_va
    cmp  x20, x16
    b.eq 1f
    adrp x16, hsb_menu_0123_leaf_va
    add  x16, x16, :lo12:hsb_menu_0123_leaf_va
    cmp  x20, x16
    b.eq 1f
    b    main_dcal_menu_commit_bypass
1:
    b    usb_menu_commit_skip_ret
    .size usb_menu_commit_bypass, .-usb_menu_commit_bypass

/* 2. Disabled / non-clickable leaf caution hook @ 0x01c0ec78:
 *    x1 = clicked leaf pointer; x19/x20/x21 callee-saved.
 *    If usb_check_leaf_disabled_caution(x1) returns != 0, branch cleanly to epilogue 0x01c0ec2c
 *    (either after setting our USB inhibit caution, or silently for non-clickable 0x45b/0x45e!);
 *    otherwise restore x1 and chain to MAIN_704 port_custcl_disabled_caution (0x93a118c). */
    .global usb_leaf_disabled_caution_hook
    .type usb_leaf_disabled_caution_hook, %function
usb_leaf_disabled_caution_hook:
    stp  x1, x30, [sp, #-16]!
    mov  x0, x1
    bl   usb_check_leaf_disabled_caution
    ldp  x1, x30, [sp], #16
    cbnz w0, 1f
    b    prev_usb_leaf_disabled_caution
1:
    b    stock_leaf_caution_epilogue
    .size usb_leaf_disabled_caution_hook, .-usb_leaf_disabled_caution_hook

/* 3. Manual TC preset cancel hook (vtable slot 0x059dc3a0 -> 0x0358c940):
 *    Pure R_AARCH64_RELATIVE virtual method with 0 direct B/BL callers.
 *    Saves/restores AAPCS64 argument & frame registers x0..x7, x29, x30 across
 *    ltc_notify_manual_tc_preset() (zero FP/SIMD), then tail-jumps to 0x0358c940. */
    .global ltc_manual_tc_preset_hook
    .type ltc_manual_tc_preset_hook, %function
ltc_manual_tc_preset_hook:
    stp  x0, x1, [sp, #-80]!
    stp  x2, x3, [sp, #16]
    stp  x4, x5, [sp, #32]
    stp  x6, x7, [sp, #48]
    stp  x29, x30, [sp, #64]
    bl   ltc_notify_manual_tc_preset
    ldp  x29, x30, [sp, #64]
    ldp  x6, x7, [sp, #48]
    ldp  x4, x5, [sp, #32]
    ldp  x2, x3, [sp, #16]
    ldp  x0, x1, [sp], #80
    b    stock_seq_set_tc_preset
    .size ltc_manual_tc_preset_hook, .-ltc_manual_tc_preset_hook

/* 4. TC Run set T_pause latch hook (vtable slot 0x059dc3f0 -> 0x0358ca54):
 *    Pure R_AARCH64_RELATIVE virtual method with 0 direct B/BL callers.
 *    Passes requested tc_run *(uint32_t *)(x0 + 0x14) (0=RecRun, 1=FreeRun)
 *    to ltc_notify_tc_run_set() while preserving x0..x7, x29, x30, sp,
 *    then tail-jumps to 0x0358ca54. */
    .global ltc_tc_run_set_hook
    .type ltc_tc_run_set_hook, %function
ltc_tc_run_set_hook:
    stp  x0, x1, [sp, #-80]!
    stp  x2, x3, [sp, #16]
    stp  x4, x5, [sp, #32]
    stp  x6, x7, [sp, #48]
    stp  x29, x30, [sp, #64]
    cbz  x0, 1f
    ldr  w0, [x0, #0x14]
    bl   ltc_notify_tc_run_set
1:
    ldp  x29, x30, [sp, #64]
    ldp  x6, x7, [sp, #48]
    ldp  x4, x5, [sp, #32]
    ldp  x2, x3, [sp, #16]
    ldp  x0, x1, [sp], #80
    b    stock_seq_set_tc_run
    .size ltc_tc_run_set_hook, .-ltc_tc_run_set_hook
