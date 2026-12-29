/*
 * AP Waveform V2 & Histogram Level Overlay hooks for Sony ILCE-7M4 (6.02).
 * Ported and adapted from Hearts-Ace/sony-a7r5-custom-firmware (waveform V2).
 *
 * NOTE on A7M4 vs A7R5 DISP Histogram tables (verified by disassembly of appFw.so):
 *   - EVF (0x02185254, 5-col table 0x042ebaf0, No419_Digitallevel idx 6 -> x1==30): hook @ 0x0218538c
 *   - LCD (0x02195eb8, 8-col table 0x042f2b98, No242_Digitallevel idx 5 -> w1==5):  hook @ 0x02195fe4
 *   (Swapped relative to A7R5!)
 */
.text

/* 1. Validator for unlocked menu parameters apid=0x081b (波形图显示) and apid=0x081d (直方图水平线).
 *    Accepts {0, 1}; returning non-zero marks the value valid in check_available_param (0x0295006c).
 */
.section .text.wfm2_val_081b, "ax", %progbits
.balign 4
.global wfm2_val_081b
.type wfm2_val_081b, %function
wfm2_val_081b:
    cmp     w0, #2
    cset    w0, lo
    ret
.size wfm2_val_081b, . - wfm2_val_081b

/* 2a. Hook at 0x0218538c (B): EVF DISP Histogram visibility column on A7M4.
 *     5-col table (0x042ebaf0), x1 = sxtw(widget_id) * 5; widget 6 (No419_Digitallevel) => x1 == 30.
 *     When apid 0x081d == 1 (On; default 0 = Off), return 1 so native dual-axis electronic level
 *     displays simultaneously on Histogram & Waveform EVF screens.
 */
.section .text.wfm2_evf_hist_disp_hook, "ax", %progbits
.balign 4
.global wfm2_evf_hist_disp_hook
.type wfm2_evf_hist_disp_hook, %function
wfm2_evf_hist_disp_hook:
    cmp     x1, #30
    b.ne    .Lwfm2_evf_hist_stock
    adrp    x9, wfm2_native_081d_val
    ldr     w9, [x9, :lo12:wfm2_native_081d_val]
    cmp     w9, #1
    b.ne    .Lwfm2_evf_hist_stock
    mov     w0, #1
    ret
.Lwfm2_evf_hist_stock:
    add     x1, x0, x1
    ldrb    w0, [x1, #3]
    ret
.size wfm2_evf_hist_disp_hook, . - wfm2_evf_hist_disp_hook

/* 2b. Hook at 0x02195fe4 (B): LCD DISP Histogram visibility column on A7M4.
 *     8-col table (0x042f2b98), x1 = sxtw(widget_id); widget 5 (No242_Digitallevel) => w1 == 5.
 *     When apid 0x081d == 1 (On; default 0 = Off), return 1 so native dual-axis electronic level
 *     displays simultaneously on Histogram & Waveform LCD screens.
 */
.section .text.wfm2_lcd_hist_disp_hook, "ax", %progbits
.balign 4
.global wfm2_lcd_hist_disp_hook
.type wfm2_lcd_hist_disp_hook, %function
wfm2_lcd_hist_disp_hook:
    cmp     w1, #5
    b.ne    .Lwfm2_lcd_hist_stock
    adrp    x9, wfm2_native_081d_val
    ldr     w9, [x9, :lo12:wfm2_native_081d_val]
    cmp     w9, #1
    b.ne    .Lwfm2_lcd_hist_stock
    mov     w0, #1
    ret
.Lwfm2_lcd_hist_stock:
    add     x1, x0, x1, lsl #3
    ldrb    w0, [x1, #3]
    ret
.size wfm2_lcd_hist_disp_hook, . - wfm2_lcd_hist_disp_hook

/* 3. Hook at 0x018856fc (B): view_histogram_data::setup(this)
 *    Geometry index [view_histogram + 0x208] sits at [this_data - 0x468]:
 *      0..4 = LiveView / DISP info panel -> V2 hot-toggle dispatcher
 *      5..8 = Playback Y/R/G/B histogram -> stock setup continuation (0x01885700)
 */
.section .text.wfm2_ap_setup_entry, "ax", %progbits
.balign 4
.global wfm2_ap_setup_entry
.type wfm2_ap_setup_entry, %function
wfm2_ap_setup_entry:
    sub     x9, x0, #0x468
    ldr     w9, [x9]
    cmp     w9, #4
    b.ls    wfm2_ap_setup_dispatch
    stp     x29, x30, [sp, #-0x50]!
    b       ap_native_setup_cont
.size wfm2_ap_setup_entry, . - wfm2_ap_setup_entry

.section .text.wfm2_native_setup_trampoline, "ax", %progbits
.balign 4
.global wfm2_native_setup_trampoline
.type wfm2_native_setup_trampoline, %function
wfm2_native_setup_trampoline:
    stp     x29, x30, [sp, #-0x50]!
    b       ap_native_setup_cont
.size wfm2_native_setup_trampoline, . - wfm2_native_setup_trampoline

/* 4. Hook at 0x018857d4 (B): view_histogram_data::update(this) -> cont 0x018857d8 */
.section .text.wfm2_ap_update_entry, "ax", %progbits
.balign 4
.global wfm2_ap_update_entry
.type wfm2_ap_update_entry, %function
wfm2_ap_update_entry:
    sub     x9, x0, #0x468
    ldr     w9, [x9]
    cmp     w9, #4
    b.ls    wfm2_ap_update_dispatch
    ldr     x1, [x0, #0x210]
    b       ap_native_update_cont
.size wfm2_ap_update_entry, . - wfm2_ap_update_entry

.section .text.wfm2_native_update_trampoline, "ax", %progbits
.balign 4
.global wfm2_native_update_trampoline
.type wfm2_native_update_trampoline, %function
wfm2_native_update_trampoline:
    ldr     x1, [x0, #0x210]
    b       ap_native_update_cont
.size wfm2_native_update_trampoline, . - wfm2_native_update_trampoline

/* 5. Commit bypass chained ahead of the previous head at 0x050bbec4:
 *    Skips Sony's PRM commit when x20 is one of the Waveform layout leaves, so the reused
 *    dormant apids (0x0817 / 0x0815 / 0x081a) are never written:
 *      - MID 0x043f @ 0x05928450 (Waveform Position)
 *      - MID 0x043d @ 0x05913fb8 (Waveform Size)
 *      - MID 0x0442 @ 0x05932710 (Waveform Smoothing)
 *    Otherwise chains to wfm2_prev_menu_commit_bypass. */
.section .text.wfm2_menu_commit_bypass, "ax", %progbits
.balign 4
.global wfm2_menu_commit_bypass
.type wfm2_menu_commit_bypass, %function
wfm2_menu_commit_bypass:
    adrp    x16, wfm2_menu_pos_leaf_va
    add     x16, x16, :lo12:wfm2_menu_pos_leaf_va
    cmp     x20, x16
    b.eq    1f
    adrp    x16, wfm2_menu_size_leaf_va
    add     x16, x16, :lo12:wfm2_menu_size_leaf_va
    cmp     x20, x16
    b.eq    1f
    adrp    x16, wfm2_menu_smooth_leaf_va
    add     x16, x16, :lo12:wfm2_menu_smooth_leaf_va
    cmp     x20, x16
    b.eq    1f
    b       wfm2_prev_menu_commit_bypass
1:
    b       wfm2_menu_commit_skip_ret
.size wfm2_menu_commit_bypass, . - wfm2_menu_commit_bypass
