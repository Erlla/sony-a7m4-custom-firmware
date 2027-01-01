/*
 * Pure firmware-branch hooks for Sony A7M4 AVCAM (av-cam.bin, AArch64).
 *
 * Stateless width/height branching layered cleanly on top of AV.R344.bin:
 *   - Placed in pure-zero RX cave 0xffffffc001ce8000..0xffffffc001cf4000
 *     (inside memrsv=0x01000000@0x401000000:ex PAGE_KERNEL_EXEC & LIRO common+0x28 0x1d45000).
 *   - Leaves all stock AV tables (0x381af0, 0x38389c, 0x38393c, 0x39bccc, 0x3b32cc)
 *     and all R344/R329/R328/R236 FF code/data 100% untouched.
 *   - Supports:
 *       * Stock 16:9 4K (3840x2160) & R358 FF -> 100% stock/R344 path
 *       * 4K OpenGate 3:2 (3840x2560)         -> synthetic descriptors 0x2b5..0x2d1 (+0x100000 keys)
 *       * 5.7K OpenGate 3:2 (5760x3840)       -> synthetic descriptors 0x2d2..0x2ee (+0x200000 keys)
 */

    .section .og_av_code, "ax", %progbits
    .p2align 2

/* =========================================================================
 * Hook 1: A3-clip (0x190190, miss path of stock 18-row 0x381af0 lookup)
 * Live: x19 = clip info struct ([+0xb9]=u8 flag, [+0xa0]=u16 w, [+0xa2]=u16 h)
 * Hit : w0 = 16 -> b av_a3_clip_ret_hit (0x1901f0)
 * Miss: bl av_a3_clip_log_fn (0x27274c); b av_a3_clip_ret_miss (0x190194)
 * ========================================================================= */
    .global og_av_a3_clip_hook
og_av_a3_clip_hook:
    ldrb    w10, [x19, #0xb9]
    cmp     w10, #1
    b.ne    .La3_miss
    ldrh    w11, [x19, #0xa0]
    ldrh    w12, [x19, #0xa2]
    cmp     w11, #3840
    b.ne    .La3_chk57
    cmp     w12, #2560
    b.eq    .La3_hit
    b       .La3_miss
.La3_chk57:
    mov     w10, #5760
    cmp     w11, w10
    b.ne    .La3_chk35
    cmp     w12, #3840
    b.eq    .La3_hit
    b       .La3_miss
.La3_chk35:
    mov     w10, #3456
    cmp     w11, w10
    b.ne    .La3_chk32
    mov     w10, #2304
    cmp     w12, w10
    b.eq    .La3_hit
    b       .La3_miss
.La3_chk32:
    mov     w10, #3200
    cmp     w11, w10
    b.ne    .La3_miss
    mov     w10, #1792
    cmp     w12, w10
    b.ne    .La3_miss
.La3_hit:
    mov     w0, #16
    b       av_a3_clip_ret_hit
.La3_miss:
    bl      av_a3_clip_log_fn
    b       av_a3_clip_ret_miss

/* =========================================================================
 * Hook 2a: A0-unit load w22 (0x2137ac, orig: mov w8, w26)
 * Live: w26 = unit row index, x20 = enc open param ([+8]=u16 w, [+0xa]=u16 h)
 *   - 3840x2560 with w26==3: w22=0x486 (4K OG CD unit; do NOT mutate w26 so
 *     both w23==0 and w23!=0 paths stay identical), jump to 0x213800
 *   - 5760x3840 with w26==3: w22=0x477 (5.7K CD unit), jump to 0x213800
 *   - All else: stock w22 = *(u32*)(0x38389c + (w26 << 4)), jump to 0x213800
 * ========================================================================= */
    .global og_av_a0_load_w22
og_av_a0_load_w22:
    cmp     w26, #3
    b.ne    .La0_w22_stock
    ldrh    w8, [x20, #8]
    ldrh    w9, [x20, #0xa]
    cmp     w8, #3840
    b.ne    .La0_w22_chk57
    cmp     w9, #2560
    b.ne    .La0_w22_stock
    mov     w22, #0x486
    b       av_a0_ret_after_w22
.La0_w22_chk57:
    mov     w10, #5760
    cmp     w8, w10
    b.ne    .La0_w22_chk35
    cmp     w9, #3840
    b.ne    .La0_w22_stock
    mov     w22, #0x477
    b       av_a0_ret_after_w22
.La0_w22_chk35:
    mov     w10, #3456
    cmp     w8, w10
    b.ne    .La0_w22_chk32
    mov     w10, #2304
    cmp     w9, w10
    b.ne    .La0_w22_stock
    mov     w22, #0x486
    b       av_a0_ret_after_w22
.La0_w22_chk32:
    mov     w10, #3200
    cmp     w8, w10
    b.ne    .La0_w22_stock
    mov     w10, #1792
    cmp     w9, w10
    b.ne    .La0_w22_stock
    mov     w22, #0x486
    b       av_a0_ret_after_w22
.La0_w22_stock:
    mov     w8, w26
    lsl     x8, x8, #4
    adrp    x9, av_a0_stock_tbl
    add     x9, x9, :lo12:av_a0_stock_tbl
    ldr     w22, [x9, x8]
    b       av_a0_ret_after_w22

/* =========================================================================
 * Hook 2b: A0-unit load x23 (0x213800, orig: adrp+add x23, 0x38389c)
 * NOTE: On real hardware recording, w23 & 0xff != 0 skips 0x2137ac and jumps
 * directly here at 0x213800 with w26 == 3! Handle BOTH 4K OG & 5.7K OG here!
 *   - 3840x2560 with w26==3: x23 = &og_av_a0_4k_tbl (row 3 = {0x486,0x474,0x477,0x47a})
 *   - 5760x3840 with w26==3: x23 = &og_av_a0_57k_tbl (row 3 = {0x477,0x486,0x474,0x47a})
 *   - All else: x23 = 0x38389c
 * ========================================================================= */
    .global og_av_a0_load_x23
og_av_a0_load_x23:
    cmp     w26, #3
    b.ne    .La0_x23_stock
    ldrh    w8, [x20, #8]
    ldrh    w9, [x20, #0xa]
    cmp     w8, #3840
    b.ne    .La0_x23_chk57
    cmp     w9, #2560
    b.ne    .La0_x23_stock
    adrp    x23, og_av_a0_4k_tbl
    add     x23, x23, :lo12:og_av_a0_4k_tbl
    b       av_a0_ret_after_x23
.La0_x23_chk57:
    mov     w10, #5760
    cmp     w8, w10
    b.ne    .La0_x23_chk35
    cmp     w9, #3840
    b.ne    .La0_x23_stock
    adrp    x23, og_av_a0_57k_tbl
    add     x23, x23, :lo12:og_av_a0_57k_tbl
    b       av_a0_ret_after_x23
.La0_x23_chk35:
    mov     w10, #3456
    cmp     w8, w10
    b.ne    .La0_x23_chk32
    mov     w10, #2304
    cmp     w9, w10
    b.ne    .La0_x23_stock
    adrp    x23, og_av_a0_4k_tbl
    add     x23, x23, :lo12:og_av_a0_4k_tbl
    b       av_a0_ret_after_x23
.La0_x23_chk32:
    mov     w10, #3200
    cmp     w8, w10
    b.ne    .La0_x23_stock
    mov     w10, #1792
    cmp     w9, w10
    b.ne    .La0_x23_stock
    adrp    x23, og_av_a0_4k_tbl
    add     x23, x23, :lo12:og_av_a0_4k_tbl
    b       av_a0_ret_after_x23
.La0_x23_stock:
    adrp    x23, av_a0_stock_tbl
    add     x23, x23, :lo12:av_a0_stock_tbl
    b       av_a0_ret_after_x23

/* =========================================================================
 * Hook 3: A1-desc miss fallback (0x21b9cc, orig: mov w0, #-1)
 * Scans 58 synthetic OG descriptors in og_av_descs (0x2b5..0x2ee) using the
 * exact stock match predicate from 0x21b8bc..0x21b9c8.
 * Live search keys (all preserved from stock loop):
 *   w1=[p+0x18], w2=flag, w3=[p+0x1c], w8=[p+0x88], w9=[p+0x8c],
 *   w10=[p+0x20], w11=[p+0x24], w12=[p+0x78], w13=[p+0x38], w14=[p+0x7c],
 *   w15=[p+8] (width), w17=[p+0xa] (height).
 * Scratch (identical to stock loop): x0, x4, x5, x6, x7, x16, x18, w19.
 * ========================================================================= */
    .global og_av_a1_desc_miss
og_av_a1_desc_miss:
    adrp    x18, og_av_descs
    add     x18, x18, :lo12:og_av_descs
    mov     x0, xzr
    mov     w16, #0x90
.La1_loop:
    madd    x5, x0, x16, x18
    ldr     w6, [x5, #0x00]
    cmp     w6, w1
    b.ne    .La1_next
    ldr     w6, [x5, #0x08]
    cmp     w6, w11
    b.ne    .La1_next
    ldr     w6, [x5, #0x0c]
    cmp     w6, w10
    b.ne    .La1_next
    ldr     w6, [x5, #0x10]
    cmp     w6, w13
    b.ne    .La1_next
    ldr     w6, [x5, #0x14]
    cmp     w6, w12
    b.ne    .La1_next
    ldr     w6, [x5, #0x18]
    cmp     w6, w14
    b.ne    .La1_next
    ldrh    w6, [x5, #0x7e]
    cmp     w6, w15
    b.ne    .La1_next
    ldrh    w6, [x5, #0x80]
    cmp     w6, w17
    b.ne    .La1_next
    ldr     w6, [x5, #0x04]
    cbz     w3, .La1_w3_zero
    cmn     w6, #1
    cset    w7, ne
    cmp     w6, w3
    cset    w6, lo
    and     w6, w7, w6
    tbnz    w2, #0, .La1_chk_w8
    b       .La1_chk_7words
.La1_w3_zero:
    cmp     w6, #0
    cset    w6, ne
    tbz     w2, #0, .La1_chk_7words
.La1_chk_w8:
    cmp     w8, #5
    b.ne    .La1_chk_w6
    ldr     w7, [x5, #0x24]
    cmp     w7, #1
    cset    w7, eq
    orr     w6, w6, w7
.La1_chk_w6:
    tbnz    w6, #0, .La1_next
    b       .La1_hit
.La1_chk_7words:
    mov     w6, #1
    mov     w7, #7
    add     x4, x5, #0x40
.La1_7loop:
    ldr     w19, [x4], #4
    cmp     w9, w19
    sub     x7, x7, #1
    csel    w6, wzr, w6, eq
    cbnz    x7, .La1_7loop
    tbnz    w6, #0, .La1_next
.La1_hit:
    add     w0, w0, #0x2b5
    b       av_a1_desc_epilogue
.La1_next:
    add     x0, x0, #1
    cmp     x0, #171
    b.lo    .La1_loop
    mov     w0, #-1
    b       av_a1_desc_epilogue

/* =========================================================================
 * Hook 4: A1-desc getter tail (0xcd5cc4, inside R236 getter 0xcd5ca4)
 * R236 already handled 0x2b1..0x2b4 before reaching 0xcd5cc4.
 *   - 0x2b5 <= w0 < 0x2b5 + 171: return &og_av_descs[w0 - 0x2b5]
 *   - All else: stock 0xffffffc00138393c + (u64)w0 * 0x90
 * ========================================================================= */
    .global og_av_a1_desc_get
og_av_a1_desc_get:
    sub     w8, w0, #0x2b5
    cmp     w8, #171
    b.hs    .La1_get_stock
    mov     w9, #0x90
    adrp    x10, og_av_descs
    add     x10, x10, :lo12:og_av_descs
    umaddl  x0, w8, w9, x10
    ret
.La1_get_stock:
    adrp    x9, av_a1_stock_tbl
    add     x9, x9, :lo12:av_a1_stock_tbl
    mov     w8, #0x90
    umaddl  x0, w0, w8, x9
    ret

/* =========================================================================
 * Hook 5: A2-profile miss fallback (0x21bb64, orig: tbz w8, #0, #0x21bbe0)
 * Live:
 *   w8  = 1 if stock profile matched, 0 if missed
 *   w2  = 1 (AVC) or 2 (HEVC)
 *   w19 = 32-bit profile_key (0x100000+ for 4K OG, 0x200000+ for 5.7K OG, 0x300000+ for 3.5K OG)
 *   For w2==2 (HEVC): x9 = x20+0xe000 (ptr out), x10 = x20+0xe458 (+0x4c out)
 *   For w2==1 (AVC) : x10 = x20+0xdff8 (ptr out), x9 = x20+0xe458 (+0x4c out)
 * ========================================================================= */
    .global og_av_a2_profile_hook
og_av_a2_profile_hook:
    tbnz    w8, #0, .La2_hit_ret
    cmp     w19, #0x100000
    b.lo    .La2_miss_ret
    cmp     w2, #2
    b.eq    .La2_hevc
    cmp     w2, #1
    b.ne    .La2_miss_ret
.La2_avc:
    adrp    x11, og_av_avc_profiles
    add     x11, x11, :lo12:og_av_avc_profiles
    mov     w12, #83
.La2_avc_loop:
    ldr     w15, [x11, #0x20]
    cmp     w15, w19
    b.eq    .La2_avc_found
    add     x11, x11, #0x100
    subs    w12, w12, #1
    b.ne    .La2_avc_loop
    b       .La2_miss_ret
.La2_avc_found:
    ldr     w13, [x11, #0x4c]
    str     x11, [x10]
    str     w13, [x9]
    b       av_a2_ret_hit
.La2_hevc:
    adrp    x11, og_av_hevc_profiles
    add     x11, x11, :lo12:og_av_hevc_profiles
    mov     w12, #88
.La2_hevc_loop:
    ldr     w15, [x11, #0x20]
    cmp     w15, w19
    b.eq    .La2_hevc_found
    add     x11, x11, #0x100
    subs    w12, w12, #1
    b.ne    .La2_hevc_loop
    b       .La2_miss_ret
.La2_hevc_found:
    ldr     w13, [x11, #0x4c]
    str     x11, [x9]
    str     w13, [x10]
.La2_hit_ret:
    b       av_a2_ret_hit
.La2_miss_ret:
    b       av_a2_ret_miss

/* =========================================================================
 * Hook 6: FF 4K60/50P Real Proxy VDT can_rc_resize (0x1de350, orig: ldr w9, [x0])
 * Allows SRC0 (rc_resize) to attach when IMYCO1 is 3824x2152 (16:9
 * proportional 16px right-margin geometry) or legacy 3824x2160 and Proxy target
 * is 1280x720 or 1920x1080 @ <=60fps.
 * All other inputs execute the exact untouched stock 0x1de350 predicate!
 * ========================================================================= */
    .global og_av_ff_proxy_can_resize
og_av_ff_proxy_can_resize:
    ldr     w9, [x0]
    cmp     w9, #3824
    b.ne    .Lfp_stock
    ldr     w8, [x0, #4]
    cmp     w8, #2152
    b.eq    .Lfp_h_ok
    cmp     w8, #2160
    b.ne    .Lfp_stock
.Lfp_h_ok:
    ldr     w10, [x0, #8]
    cmn     w10, #1
    b.eq    .Lfp_stock
    ldr     w12, [x0, #0xc]
    cmn     w12, #1
    b.eq    .Lfp_stock
    ldr     w13, [x0, #0x10]
    cmn     w13, #1
    b.eq    .Lfp_stock
    ldr     w14, [x1, #8]
    cmn     w14, #1
    b.eq    .Lfp_stock
    cbz     w13, .Lfp_fps_ok
    udiv    w12, w12, w13
    cmp     w12, #60
    b.hi    .Lfp_stock
.Lfp_fps_ok:
    ldr     w10, [x1]
    ldr     w11, [x1, #4]
    cmp     w10, #1280
    b.ne    .Lfp_chk1080
    cmp     w11, #720
    b.eq    .Lfp_allow
    b       .Lfp_stock
.Lfp_chk1080:
    cmp     w10, #1920
    b.ne    .Lfp_stock
    cmp     w11, #1080
    b.ne    .Lfp_stock
.Lfp_allow:
    mov     w0, #1
    ret
.Lfp_stock:
    b       av_ff_proxy_can_resize_ret

/* =========================================================================
 * Hook 7: FF 4K60/50P Real Proxy rc_resize aspect size calc (0x1c66a0)
 * Orig: ldrh w9, [x19, #0x2fe]
 * Live: w8 = [x19+0x300] (in_h), w24 = target out_w, w25 = target out_h.
 * For in in {3824x2152, 3824x2160} -> out in {1280x720, 1920x1080}, pass
 * w9=3840, w8=2160 into the aspect check ONLY (true 3824x2152 is reloaded
 * from [x19+0x2fe/+0x300] at 0x1c6834/0x1c6840 for SRC0 DMA) so SRC0 outputs
 * exact 1280x720 / 1920x1080 (4-px aligned!).
 * ========================================================================= */
    .global og_av_ff_proxy_rc_size
og_av_ff_proxy_rc_size:
    ldrh    w9, [x19, #0x2fe]
    cmp     w9, #3824
    b.ne    .Lrc_sz_ret
    cmp     w8, #2152
    b.eq    .Lrc_sz_h_ok
    cmp     w8, #2160
    b.ne    .Lrc_sz_ret
.Lrc_sz_h_ok:
    cmp     w24, #1280
    b.ne    .Lrc_sz_chk1080
    cmp     w25, #720
    b.eq    .Lrc_sz_fix
    b       .Lrc_sz_ret
.Lrc_sz_chk1080:
    cmp     w24, #1920
    b.ne    .Lrc_sz_ret
    cmp     w25, #1080
    b.ne    .Lrc_sz_ret
.Lrc_sz_fix:
    mov     w9, #3840
    mov     w8, #2160
.Lrc_sz_ret:
    b       av_ff_proxy_rc_size_ret

/* =========================================================================
 * Hook 8: FF 4K60/50P Real Proxy rc_resize out_image unit_type (0x1c69cc)
 * Orig: ldr w2, [x19, #0x2c8]
 * When input is 4K unit_type 0x488 (13.27 MB) and resized output is <=1920x1080,
 * allocate out_image from stock 1080p/720p proxy pool 0x487 (3.31 MB, 8 dedicated
 * buffers unused during FF 4K60P) so RDIMG (0x488) and SRC0->Imola ch=1 (0x487)
 * have zero pool contention!
 * ========================================================================= */
    .global og_av_ff_proxy_rc_alloc
og_av_ff_proxy_rc_alloc:
    ldr     w2, [x19, #0x2c8]
    cmp     w2, #0x488
    b.ne    .Lrc_al_ret
    ldr     w8, [x20, #0x98]
    cmp     w8, #1920
    b.hi    .Lrc_al_ret
    ldr     w8, [x20, #0x9c]
    cmp     w8, #1080
    b.hi    .Lrc_al_ret
    mov     w2, #0x487
.Lrc_al_ret:
    b       av_ff_proxy_rc_alloc_ret

/* =========================================================================
 * Hook 9: FF 4K60/50P Real Proxy rc_resize comp metadata unit_type (0x1c75fc)
 * Orig: ldr w8, [x23, #0x98]
 * Keeps output pin image_size_info unit_type consistent (0x487) with Hook 8!
 * ========================================================================= */
    .global og_av_ff_proxy_rc_comp
og_av_ff_proxy_rc_comp:
    ldr     w8, [x23, #0x98]
    ldr     w9, [x19, #0x2c8]
    cmp     w9, #0x488
    b.ne    .Lrc_cp_ret
    cmp     w8, #1920
    b.hi    .Lrc_cp_ret
    ldr     w9, [x23, #0x9c]
    cmp     w9, #1080
    b.hi    .Lrc_cp_ret
    mov     w9, #0x487
    str     w9, [x19, #0x2c8]
.Lrc_cp_ret:
    b       av_ff_proxy_rc_comp_ret

/* =========================================================================
 * Hook 10: Playback aspect fallback (0x2354e4, orig: bl #0x27274c)
 * Live: w19 & 0xffff = width, w21 = height.
 *   - 3200x1792 (3.2K 100p 16:9)          -> w0 = 2, return via 0x23552c.
 *   - 3840x2560 (4K 3:2) / 3456x2304 (3:2)-> w0 = 1, return via 0x23552c.
 * All other sizes call stock error logger (0x27274c) -> b 0x2354e8.
 * ========================================================================= */
    .global og_av_pb_aspect_hook
og_av_pb_aspect_hook:
    uxth    w8, w19
    cmp     w21, #0x700
    b.ne    .Lpb_asp_chk4k32
    cmp     w8, #0xc80
    b.ne    .Lpb_asp_miss
    mov     w0, #2
    b       av_pb_aspect_ret_hit
.Lpb_asp_chk4k32:
    cmp     w21, #0xa00
    b.ne    .Lpb_asp_chk35k32
    cmp     w8, #0xf00
    b.eq    .Lpb_asp_32
    b       .Lpb_asp_miss
.Lpb_asp_chk35k32:
    cmp     w21, #0x900
    b.ne    .Lpb_asp_miss
    cmp     w8, #0xd80
    b.ne    .Lpb_asp_miss
.Lpb_asp_32:
    mov     w0, #1
    b       av_pb_aspect_ret_hit
.Lpb_asp_miss:
    bl      av_a3_clip_log_fn
    b       av_pb_aspect_ret_miss

/* =========================================================================
 * Hook 11: HEVC decoder preset (0x20e7f8, orig: madd x8, x23, x8, x9)
 * Live: x23 = preset idx (0..3), x20 = clip struct ([+0x48]=w, [+0x4a]=h),
 *       x9 = AV_BASE + 0xbaceb0 (stock preset table, stride 0x14), w8 = 0x14.
 * For preset 0/1 on 3840x2560 or 3456x2304 (3:2 HEVC playback), redirect x9
 * to 4096x2560 + 6/3 DPB preset table; all other cases keep stock x9 untouched.
 * ========================================================================= */
    .global og_av_dec_preset_hook
og_av_dec_preset_hook:
    lsr     x8, x23, #1
    cbnz    x8, .Ldec_done
    ldrh    w8, [x20, #0x48]
    sub     w8, w8, #0xd80
    cbnz    w8, .Ldec_chk4k
    ldrh    w8, [x20, #0x4a]
    sub     w8, w8, #0x900
    cbz     w8, .Ldec_hit
    b       .Ldec_done
.Ldec_chk4k:
    ldrh    w8, [x20, #0x48]
    sub     w8, w8, #0xf00
    cbnz    w8, .Ldec_done
    ldrh    w8, [x20, #0x4a]
    sub     w8, w8, #0xa00
    cbnz    w8, .Ldec_done
.Ldec_hit:
    adr     x9, .Ldec_og_tbl
.Ldec_done:
    mov     w8, #0x14
    madd    x8, x23, x8, x9
    b       av_dec_preset_ret
    .p2align 2
.Ldec_og_tbl:
    .word   0x0a001000, 0x00000201, 0x00000002, 0x06070003, 0x00000001
    .word   0x0a001000, 0x00000201, 0x00000002, 0x03070003, 0x00000001

/* =========================================================================
 * Hook 12: READY-queue 6-slot full evict-oldest in
 * sfmc_enc_input_yc sub_1406a0 (0x140740, orig: bl #0x141e7c).
 * Mirrors Sony sibling 0x141784..0x1417b0 with defensive NULL/empty guards.
 * Called via `bl og_av_readyq_evict_enqueue` with:
 *   x0  = x21 = x19 + 0xbb8   (READY queue Q)
 *   x1  = [x19 + 0xbb8]       (sentinel node)
 *   x2  = caller_sp + 8       (&new_entry_64B: main_vfc, sub_vfc, 0x38B pin)
 *   x19 = sfmc_enc_input_yc*  (live, callee-saved)
 *   x20 = pin_ptr             (live on 0x140748 safety fallback, callee-saved)
 *   x30 = AV_BASE + 0x140744  (`cbnz x0, #0x1407ac` safety net preserved)
 * ========================================================================= */
    .p2align 2
    .global og_av_readyq_evict_enqueue
og_av_readyq_evict_enqueue:
    ldr     w8, [x19, #0xdf0]           /* free_cnt = [x19 + 0xbb8 + 0x238] */
    cbnz    w8, .Lrq_tail_enqueue       /* fast path: slot free -> tail-call 0x141e7c */
    cbz     x1, .Lrq_tail_enqueue       /* defensive: NULL sentinel */
    ldr     x9, [x1, #0x48]             /* head = sentinel->next (oldest node) */
    cbz     x9, .Lrq_tail_enqueue       /* defensive: NULL head */
    cmp     x9, x1                      /* defensive: empty list (head == sentinel) */
    b.eq    .Lrq_tail_enqueue
    stp     x2, x30, [sp, #-0x10]!      /* preserve &new_entry_64B and LR; 16B aligned */
    add     x1, x9, #8                  /* x1 = head + 8 (0x38B pin payload) */
    mov     x0, x19                     /* x0 = this (sfmc_enc_input_yc*) */
    bl      av_readyq_release_pin       /* 0x13ff10(x19, head + 8) */
    ldr     x8, [x19, #0xbb8]           /* reload sentinel */
    cbz     x8, .Lrq_restore
    ldr     x1, [x8, #0x48]             /* reload head = sentinel->next */
    cbz     x1, .Lrq_restore
    cmp     x1, x8                      /* defensive: non-empty */
    b.eq    .Lrq_restore
    add     x0, x19, #0xbb8             /* x0 = &READY queue */
    bl      av_readyq_unlink_free       /* 0x141e14(x19 + 0xbb8, head) */
.Lrq_restore:
    ldp     x2, x30, [sp], #0x10        /* restore x2 (&new_entry_64B) & x30 (0x140744) */
    add     x0, x19, #0xbb8             /* x0 = x19 + 0xbb8 (arg0 for 0x141e7c) */
    ldr     x1, [x19, #0xbb8]           /* x1 = sentinel (arg1 for 0x141e7c) */
.Lrq_tail_enqueue:
    b       av_readyq_enqueue           /* tail-call 0x141e7c -> returns to 0x140744 */

/* =========================================================================
 * Hook 13: Right-size delay_vfc ([this + 0x3f0]) for SYSHS.
 * Called via `bl` at all 4 stock `str wN, [this, #0x3f0]` write sites:
 *   - 0x13f6a0 (ctor, x19 = this)      -> bl og_av_set_delay_vfc_x19
 *   - 0x140680 (ENC_OPEN, x19 = this)  -> bl og_av_set_delay_vfc_x19
 *   - 0x140930 (ENC_STOP, x19 = this)  -> bl og_av_set_delay_vfc_x19
 *   - 0x1414ec (rec-end, x20 = this)   -> bl og_av_set_delay_vfc_x20
 * Leaf routine: zero stack use, clobbers ONLY x9, x10, x11 & NZCV
 * (preserves x0..x8, x12..x29, sp).
 * Pointer chain (verified at 0x14066c..0x140674 + LIB_VFC 0x274bec):
 *   sysv_type = *(*(u64*)(*(u64*)this + 8) + 0x14)  (1 = SYSHS, 0 = SYSV)
 * Stores 1 for SYSHS (max 3/6 slots at lag=0, 5/6 at lag=-1, 20-40ms buffer);
 * stores stock 3 for SYSV or any NULL link in the chain.
 * ========================================================================= */
    .p2align 2
    .global og_av_set_delay_vfc_x19
og_av_set_delay_vfc_x19:
    mov     x11, x19
    b       .Ldvfc_common

    .global og_av_set_delay_vfc_x20
og_av_set_delay_vfc_x20:
    mov     x11, x20
.Ldvfc_common:
    mov     w9, #3
    cbz     x11, .Ldvfc_done
    ldr     x10, [x11]
    cbz     x10, .Ldvfc_store
    ldr     x10, [x10, #8]
    cbz     x10, .Ldvfc_store
    ldr     w10, [x10, #0x14]
    cmp     w10, #1
    b.ne    .Ldvfc_store
    mov     w9, #1
.Ldvfc_store:
    str     w9, [x11, #0x3f0]
.Ldvfc_done:
    ret
