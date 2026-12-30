/* Method 33: Frame Guides, commit bypass.
 *
 * Chained into Sony's menu commit at 0x050bbec4 (x20 = the leaf being committed): the fifteen Frame Guides leaves keep
 * their value in /setting/frame_guides.dat (frame_guides_ap.c), so Sony's PRM commit is skipped for them and their
 * dormant Time-lapse parameters are never written. The leaves are two contiguous runs: frame_guides_leaf_va + 0xc0 * i
 * for guides 0..9 and frame_guides_leaf_b_va + 0xc0 * i for guides 10..14. Any other leaf goes on to
 * frame_guides_prev_menu_commit_bypass. */
    .section .text.frame_guides_menu_commit_bypass, "ax", %progbits
    .balign 4
    .global frame_guides_menu_commit_bypass
    .type frame_guides_menu_commit_bypass, %function
frame_guides_menu_commit_bypass:
    adrp    x16, frame_guides_leaf_va
    add     x16, x16, :lo12:frame_guides_leaf_va
    sub     x16, x20, x16
    cmp     x16, #(10 * 0xc0)
    b.lo    2f
    adrp    x16, frame_guides_leaf_b_va
    add     x16, x16, :lo12:frame_guides_leaf_b_va
    sub     x16, x20, x16
    cmp     x16, #(5 * 0xc0)
    b.hs    1f
2:  b       frame_guides_commit_skip_ret
1:  b       frame_guides_prev_menu_commit_bypass
    .size frame_guides_menu_commit_bypass, . - frame_guides_menu_commit_bypass
