/* R357 MPR Dual-Codec (XAVC S 4K H.264 + XAVC HS 4K H.265/HEVC) x (NTSC 60p + PAL 50p) trampolines (6.92) */
.text
.balign 4

/* Internal leaf helper: checks x20 (state) + x19 (api) + w8 (state+0x770 fps).
 * Clobbers: w8, w9, w10, w11, w12, w13. Preserves: x0..x7, x19..x30.
 * Returns: w8 = 1 on HIT, w8 = 0 on MISS.
 */
.type r357_match_codec_body, %function
r357_match_codec_body:
    /* 1. Check frame rate: (7, 5) NTSC 60p OR (5, 4) PAL 50p */
    ldrb w9, [x19, #0x80]
    cmp  w8, #7
    ccmp w9, #5, #0, eq
    b.eq .Lfps_ok
    cmp  w8, #5
    ccmp w9, #4, #0, eq
    b.ne .Lmiss
.Lfps_ok:
    /* 2. Load unaligned u32 VideoParamComb = [x20+0x768] into w8, VQuality = [x20+0x76c] into w10 */
    ldrb w8, [x20, #0x768]
    ldrb w9, [x20, #0x769]
    orr  w8, w8, w9, lsl #8
    ldrb w9, [x20, #0x76a]
    orr  w8, w8, w9, lsl #16
    ldrb w9, [x20, #0x76b]
    orr  w8, w8, w9, lsl #24

    ldrb w10, [x20, #0x76c]
    ldrb w9,  [x20, #0x76d]
    orr  w10, w10, w9, lsl #8
    ldrb w9,  [x20, #0x76e]
    orr  w10, w10, w9, lsl #16
    ldrb w9,  [x20, #0x76f]
    orr  w10, w10, w9, lsl #24

    ldrb w11, [x19, #0x82]
    ldrb w12, [x19, #0x94]
    ldrb w13, [x19, #0x95]

    /* Case A: vpc == 2 (AVC 4:2:2 10b): vq=0x16, b82=0x51, chroma=2, bitlen=1 */
    cmp  w8, #2
    b.ne .Lchk_vpc0
    cmp  w10, #0x16
    b.ne .Lmiss
    cmp  w11, #0x51
    b.ne .Lmiss
    cmp  w12, #2
    ccmp w13, #1, #0, eq
    b.eq .Lhit
    b    .Lmiss

.Lchk_vpc0:
    /* Case B: vpc == 0 (AVC 4:2:0 8b): vq=0x0d, b82=0x30, chroma=0, bitlen=0 */
    cbnz w8, .Lchk_vpc7
    cmp  w10, #0x0d
    b.ne .Lmiss
    cmp  w11, #0x30
    b.ne .Lmiss
    orr  w9, w12, w13
    cbz  w9, .Lhit
    b    .Lmiss

.Lchk_vpc7:
    /* Case C: vpc == 7 (HEVC 4:2:2 10b): chroma=2, bitlen=1, (vq,b82) in {(0x16,0x51), (0x0c,0x31)} */
    cmp  w8, #7
    b.ne .Lchk_vpc5
    cmp  w12, #2
    ccmp w13, #1, #0, eq
    b.ne .Lmiss
    cmp  w10, #0x16
    b.ne .Lchk_vpc7_100m
    cmp  w11, #0x51
    b.eq .Lhit
    b    .Lmiss
.Lchk_vpc7_100m:
    cmp  w10, #0x0c
    b.ne .Lmiss
    cmp  w11, #0x31
    b.eq .Lhit
    b    .Lmiss

.Lchk_vpc5:
    /* Case D: vpc == 5 (HEVC 4:2:0 10b): chroma=0, bitlen=1, (vq,b82) in {(0x0d,0x30), (0x23,0x4b), (0x2c,0x49)} */
    cmp  w8, #5
    b.ne .Lmiss
    cmp  w12, #0
    ccmp w13, #1, #0, eq
    b.ne .Lmiss
    cmp  w10, #0x0d
    b.ne .Lchk_vpc5_75m
    cmp  w11, #0x30
    b.eq .Lhit
    b    .Lmiss
.Lchk_vpc5_75m:
    cmp  w10, #0x23
    b.ne .Lchk_vpc5_45m
    cmp  w11, #0x4b
    b.eq .Lhit
    b    .Lmiss
.Lchk_vpc5_45m:
    cmp  w10, #0x2c
    b.ne .Lmiss
    cmp  w11, #0x49
    b.eq .Lhit
    b    .Lmiss

.Lhit:
    mov  w8, #1
    ret
.Lmiss:
    mov  w8, wzr
    ret
.size r357_match_codec_body, .-r357_match_codec_body

/* Internal leaf helper for Info lineage validators (0x4912a0 & 0x601150):
 * Input: x10 = info ptr ([x10+0x1d0]=vpc, [x10+0x1d4]=vq, [x10+0x1d8]=fps).
 * Clobbers: w11, w12. Preserves: x0..x10, x13..x30.
 * Returns: w11 = 1 on HIT, w11 = 0 on MISS.
 */
.type r357_match_info_body, %function
r357_match_info_body:
    ldr  w11, [x10, #0x1d8]
    cmp  w11, #7
    b.eq .Linfo_fps_ok
    cmp  w11, #5
    b.ne .Linfo_miss
.Linfo_fps_ok:
    ldr  w11, [x10, #0x1d0]
    ldr  w12, [x10, #0x1d4]
    cmp  w11, #2
    b.ne .Li_vpc0
    cmp  w12, #0x16
    b.eq .Linfo_hit
    b    .Linfo_miss
.Li_vpc0:
    cbnz w11, .Li_vpc7
    cmp  w12, #0x0d
    b.eq .Linfo_hit
    b    .Linfo_miss
.Li_vpc7:
    cmp  w11, #7
    b.ne .Li_vpc5
    cmp  w12, #0x16
    b.eq .Linfo_hit
    cmp  w12, #0x0c
    b.eq .Linfo_hit
    b    .Linfo_miss
.Li_vpc5:
    cmp  w11, #5
    b.ne .Linfo_miss
    cmp  w12, #0x0d
    b.eq .Linfo_hit
    cmp  w12, #0x23
    b.eq .Linfo_hit
    cmp  w12, #0x2c
    b.eq .Linfo_hit
    b    .Linfo_miss
.Linfo_hit:
    mov  w11, #1
    ret
.Linfo_miss:
    mov  w11, wzr
    ret
.size r357_match_info_body, .-r357_match_info_body

/* Hook 1: mg_apply @ 0x514730 (replaces cmp w8, #7) */
.global r357_mpr_check_apply
.hidden r357_mpr_check_apply
.type r357_mpr_check_apply, %function
r357_mpr_check_apply:
    mov  x14, x30
    bl   r357_match_codec_body
    mov  x30, x14
    cbnz w8, mg_apply_hit
    b    mg_apply_miss
.size r357_mpr_check_apply, .-r357_mpr_check_apply

/* Hook 2: r310_mg_observe @ 0x56984c (replaces cmp w8, #7) */
.global r357_mpr_check_observe
.hidden r357_mpr_check_observe
.type r357_mpr_check_observe, %function
r357_mpr_check_observe:
    mov  x14, x30
    bl   r357_match_codec_body
    mov  x30, x14
    cbnz w8, mg_observe_hit
    b    mg_observe_miss
.size r357_mpr_check_observe, .-r357_mpr_check_observe

/* Hook 3: orig Info lineage validator @ 0x4912a0 (replaces ldr w11, [x10, #0x1d0]) */
.global r357_info_4912_check
.hidden r357_info_4912_check
.type r357_info_4912_check, %function
r357_info_4912_check:
    mov  x14, x30
    bl   r357_match_info_body
    mov  x30, x14
    cbnz w11, info_4912_ok
    b    info_4912_miss
.size r357_info_4912_check, .-r357_info_4912_check

/* Hook 4: R66 Info lineage validator @ 0x601150 (replaces ldr w11, [x10, #0x1d0]) */
.global r357_info_6011_check
.hidden r357_info_6011_check
.type r357_info_6011_check, %function
r357_info_6011_check:
    mov  x14, x30
    bl   r357_match_info_body
    mov  x30, x14
    cbnz w11, info_6011_ok
    b    info_6011_miss
.size r357_info_6011_check, .-r357_info_6011_check

.section .note.GNU-stack,"",%progbits
