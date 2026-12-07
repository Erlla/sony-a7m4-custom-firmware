/* Pure Firmware-Branch OpenGate (4K 3:2 3840x2560 & 5.7K 3:2 5760x3840, NTSC 24p & PAL 25p)
 * trampolines and control API for libmpr.so (target: main 6.96, base: libmpr.R357.so).
 *
 * Placement:
 *   - RX code:  va = 0x642000 (off 0x492000) in PHDR[15] (0x640000) trailing zero gap.
 *   - RW state: va = 0x650200..0x650240 (og_mpr_state, 64 B zero-init) in PHDR[16] (0x650000) .bss tail.
 *   - 100% PC-relative ADRP + ADD/LDR/STR: zero relocations, zero .data/.got, ASLR-safe at any load bias.
 *
 * State layout at og_mpr_state (0x650200):
 *   +0x00 u32 mode        (0=OFF/Stock/FF, 1=4K_32, 2=57K_32; LDAR/STLR)
 *   +0x04 u32 family      (0=NTSC, 1=PAL)
 *   +0x08 u32 seq         (monotonic SET_MODE counter)
 *   +0x0c u32 last_flags  (a3 from last SET_MODE)
 *   +0x10 u32 enc_hits    (H1+H2 SetEncOpenParam/2 override count)
 *   +0x14 u32 clip_hits   (H3 SetMediaProfileClipInfoParam override count)
 *   +0x18 u32 mp4_hits    (H4 elst + H5/H6 mp4size override count)
 *   +0x1c u32 prof_hits   (H7 stsd + H8/H9/H10 prof + H11 prof-pas override count)
 *
 * Snapshot written by OG_MPR_OP_GET_STATE (0x4f02, out_ptr, >=40, 0):
 *   +0x00 u32 magic       = 0x4d50474f ('OGPM')
 *   +0x04 u32 version     = 1
 *   +0x08..+0x24: the 8 u32 fields above (40 bytes total)
 */
.text
.balign 4

/* =========================================================================
 * H0: Control API gate chained at codex_mpr_3504_record_v1_1416 (0x512cd0)
 *   w0 = op, x1 = a1, x2 = a2, x3 = a3
 *   OG_MPR_OP_SET_MODE  (0x4f01): w1=mode(0..2), w2=family(0/1), w3=flags -> 1 or -22
 *   OG_MPR_OP_GET_STATE (0x4f02): x1==0 -> mode(0..2); x1!=0 && w2>=40 -> fill 40B, ret 1 (else -22)
 *   All other ops: tail-branch to r326_api_gate (0x641338) preserving x0..x7, x29, x30.
 * ========================================================================= */
.global og_mpr_api_gate
.hidden og_mpr_api_gate
.type og_mpr_api_gate, %function
og_mpr_api_gate:
    mov  w9, #0x4f01
    cmp  w0, w9
    b.eq .L_og_set_mode
    mov  w9, #0x4f02
    cmp  w0, w9
    b.eq .L_og_get_state
    b    r326_api_gate

.L_og_set_mode:
    cmp  w1, #2
    b.hi .L_og_einval
    adrp x9, og_mpr_state
    add  x9, x9, :lo12:og_mpr_state
    str  w2, [x9, #4]
    str  w3, [x9, #12]
    ldr  w10, [x9, #8]
    add  w10, w10, #1
    str  w10, [x9, #8]
    stlr w1, [x9]
    mov  w0, #1
    ret

.L_og_get_state:
    adrp x9, og_mpr_state
    add  x9, x9, :lo12:og_mpr_state
    ldar w10, [x9]
    cbnz x1, .L_og_get_snapshot
    mov  w0, w10
    ret

.L_og_get_snapshot:
    cmp  w2, #40
    b.lo .L_og_einval
    mov  w0, #0x474f
    movk w0, #0x4d50, lsl #16     /* 0x4d50474f 'OGPM' */
    str  w0, [x1, #0]
    mov  w0, #1
    str  w0, [x1, #4]
    str  w10, [x1, #8]            /* mode */
    ldr  w10, [x9, #4]
    str  w10, [x1, #12]           /* family */
    ldr  w10, [x9, #8]
    str  w10, [x1, #16]           /* seq */
    ldr  w10, [x9, #12]
    str  w10, [x1, #20]           /* last_flags */
    ldr  w10, [x9, #16]
    str  w10, [x1, #24]           /* enc_hits */
    ldr  w10, [x9, #20]
    str  w10, [x1, #28]           /* clip_hits */
    ldr  w10, [x9, #24]
    str  w10, [x1, #32]           /* mp4_hits */
    ldr  w10, [x9, #28]
    str  w10, [x1, #36]           /* prof_hits */
    ret                           /* w0 == 1 */

.L_og_einval:
    mov  w0, #-22
    ret
.size og_mpr_api_gate, .-og_mpr_api_gate

/* =========================================================================
 * H1: SetEncOpenParam @ 0xd2b74 (replaces ldrh w0, [x27, #4])
 *   Inputs: w25 = VideoParamComb, x27 = &g_videoParamComb[w25], x19 = AvbbcApi_EncOpen*
 *   Clobbers: w0, x9, x10 (all dead at 0xd2b84).
 * ========================================================================= */
.global og_mpr_hook_enc_open_1
.hidden og_mpr_hook_enc_open_1
.type og_mpr_hook_enc_open_1, %function
og_mpr_hook_enc_open_1:
    adrp x9, og_mpr_state
    add  x9, x9, :lo12:og_mpr_state
    ldar w10, [x9]
    cbz  w10, .L_enc1_stock
    cmp  w25, #7
    b.hi .L_enc1_stock
    mov  w0, #0xa5                /* bitmask for combs {0, 2, 5, 7} */
    lsr  w0, w0, w25
    tbz  w0, #0, .L_enc1_stock
    cmp  w10, #1
    b.eq .L_enc1_4k
    cmp  w10, #2
    b.ne .L_enc1_stock
    mov  w0, #0x1680              /* 5760 */
    strh w0, [x19, #0x68]
    mov  w0, #0x0f00              /* 3840 */
    strh w0, [x19, #0x6a]
    b    .L_enc1_hit
.L_enc1_4k:
    mov  w0, #0x0f00              /* 3840 */
    strh w0, [x19, #0x68]
    mov  w0, #0x0a00              /* 2560 */
    strh w0, [x19, #0x6a]
.L_enc1_hit:
    ldr  w10, [x9, #16]
    add  w10, w10, #1
    str  w10, [x9, #16]
    b    enc_open_1_ret
.L_enc1_stock:
    ldrh w0, [x27, #4]
    strh w0, [x19, #0x68]
    ldrh w0, [x27, #6]
    strh w0, [x19, #0x6a]
    b    enc_open_1_ret
.size og_mpr_hook_enc_open_1, .-og_mpr_hook_enc_open_1

/* =========================================================================
 * H2: SetEncOpenParam2 @ 0xd2e54 (replaces ldrh w0, [x27, #4])
 *   Inputs: w25 = VideoParamComb, x27 = &g_videoParamComb[w25], x19 = AvbbcApi_EncOpen*
 *   Clobbers: w0, x9, x10 (all dead at 0xd2e64).
 * ========================================================================= */
.global og_mpr_hook_enc_open_2
.hidden og_mpr_hook_enc_open_2
.type og_mpr_hook_enc_open_2, %function
og_mpr_hook_enc_open_2:
    adrp x9, og_mpr_state
    add  x9, x9, :lo12:og_mpr_state
    ldar w10, [x9]
    cbz  w10, .L_enc2_stock
    cmp  w25, #7
    b.hi .L_enc2_stock
    mov  w0, #0xa5                /* bitmask for combs {0, 2, 5, 7} */
    lsr  w0, w0, w25
    tbz  w0, #0, .L_enc2_stock
    cmp  w10, #1
    b.eq .L_enc2_4k
    cmp  w10, #2
    b.ne .L_enc2_stock
    mov  w0, #0x1680              /* 5760 */
    strh w0, [x19, #0x68]
    mov  w0, #0x0f00              /* 3840 */
    strh w0, [x19, #0x6a]
    b    .L_enc2_hit
.L_enc2_4k:
    mov  w0, #0x0f00              /* 3840 */
    strh w0, [x19, #0x68]
    mov  w0, #0x0a00              /* 2560 */
    strh w0, [x19, #0x6a]
.L_enc2_hit:
    ldr  w10, [x9, #16]
    add  w10, w10, #1
    str  w10, [x9, #16]
    b    enc_open_2_ret
.L_enc2_stock:
    ldrh w0, [x27, #4]
    strh w0, [x19, #0x68]
    ldrh w0, [x27, #6]
    strh w0, [x19, #0x6a]
    b    enc_open_2_ret
.size og_mpr_hook_enc_open_2, .-og_mpr_hook_enc_open_2

/* =========================================================================
 * H3: SetMediaProfileClipInfoParam @ 0xd6874 (replaces ldrh w1, [x0, #6])
 *   Inputs: w26 = VideoParamComb, x0 = &g_videoParamComb[x24], x19 = T_MPF_CLIP_INFO*
 *   Preserves x0 until stock fallback; clobbers w0, w1, x9, x10 (all dead at 0xd6884).
 * ========================================================================= */
.global og_mpr_hook_clip_info
.hidden og_mpr_hook_clip_info
.type og_mpr_hook_clip_info, %function
og_mpr_hook_clip_info:
    adrp x9, og_mpr_state
    add  x9, x9, :lo12:og_mpr_state
    ldar w10, [x9]
    cbz  w10, .L_clip_stock
    cmp  w26, #7
    b.hi .L_clip_stock
    mov  w1, #0xa5                /* bitmask for combs {0, 2, 5, 7} */
    lsr  w1, w1, w26
    tbz  w1, #0, .L_clip_stock
    cmp  w10, #1
    b.eq .L_clip_4k
    cmp  w10, #2
    b.ne .L_clip_stock
    mov  w0, #0x1680              /* 5760 */
    mov  w1, #0x0f00              /* 3840 */
    b    .L_clip_hit
.L_clip_4k:
    mov  w0, #0x0f00              /* 3840 */
    mov  w1, #0x0a00              /* 2560 */
.L_clip_hit:
    strh w1, [x19, #0x112]
    strh w0, [x19, #0x110]
    ldr  w10, [x9, #20]
    add  w10, w10, #1
    str  w10, [x9, #20]
    b    clip_info_ret
.L_clip_stock:
    ldrh w1, [x0, #6]
    ldrh w0, [x0, #4]
    strh w1, [x19, #0x112]
    strh w0, [x19, #0x110]
    b    clip_info_ret
.size og_mpr_hook_clip_info, .-og_mpr_hook_clip_info

/* =========================================================================
 * H4: L3-elst @ 0x11f4e0 (replaces csel w0, w1, w0, ls)
 *   CRITICAL: executes stock csel FIRST while NZCV from 0x11f4d8 is intact!
 *   In 5.7K OG (mode==2), forces w0 = 0 (0-frame edit list for M=1 HEVC).
 * ========================================================================= */
.global og_mpr_hook_elst
.hidden og_mpr_hook_elst
.type og_mpr_hook_elst, %function
og_mpr_hook_elst:
    csel w0, w1, w0, ls
    adrp x9, og_mpr_state
    add  x9, x9, :lo12:og_mpr_state
    ldar w10, [x9]
    cmp  w10, #2
    b.ne .L_elst_ret
    mov  w0, wzr
    ldr  w10, [x9, #24]
    add  w10, w10, #1
    str  w10, [x9, #24]
.L_elst_ret:
    b    elst_ret
.size og_mpr_hook_elst, .-og_mpr_hook_elst

/* =========================================================================
 * H5: L4-mp4size AVC @ 0x222b90 (replaces mov w6, #0x870; skips 0x222b94)
 *   Reached by comb 0, comb 2, and comb 9 (All-I). Guards [x1, #0xc] != 9.
 * ========================================================================= */
.global og_mpr_hook_mp4size_avc
.hidden og_mpr_hook_mp4size_avc
.type og_mpr_hook_mp4size_avc, %function
og_mpr_hook_mp4size_avc:
    adrp x9, og_mpr_state
    add  x9, x9, :lo12:og_mpr_state
    ldar w10, [x9]
    cbz  w10, .L_mp4_avc_stock
    ldr  w6, [x1, #0xc]
    cmp  w6, #9                   /* protect XAVC S-I 4K All-Intra */
    b.eq .L_mp4_avc_stock
    cmp  w10, #1
    b.eq .L_mp4_avc_4k
    cmp  w10, #2
    b.ne .L_mp4_avc_stock
    mov  w6, #0x0f00              /* 3840 */
    mov  w7, #0x1680              /* 5760 */
    b    .L_mp4_avc_hit
.L_mp4_avc_4k:
    mov  w6, #0x0a00              /* 2560 */
    mov  w7, #0x0f00              /* 3840 */
.L_mp4_avc_hit:
    ldr  w10, [x9, #24]
    add  w10, w10, #1
    str  w10, [x9, #24]
    b    mp4size_avc_ret
.L_mp4_avc_stock:
    mov  w6, #0x0870              /* 2160 */
    mov  w7, #0x0f00              /* 3840 */
    b    mp4size_avc_ret
.size og_mpr_hook_mp4size_avc, .-og_mpr_hook_mp4size_avc

/* =========================================================================
 * H6: L4-mp4size HEVC @ 0x222bdc (replaces mov w6, #0x870; skips 0x222be0)
 *   Reached by comb 5 and comb 7 only.
 * ========================================================================= */
.global og_mpr_hook_mp4size_hevc
.hidden og_mpr_hook_mp4size_hevc
.type og_mpr_hook_mp4size_hevc, %function
og_mpr_hook_mp4size_hevc:
    adrp x9, og_mpr_state
    add  x9, x9, :lo12:og_mpr_state
    ldar w10, [x9]
    cbz  w10, .L_mp4_hevc_stock
    cmp  w10, #1
    b.eq .L_mp4_hevc_4k
    cmp  w10, #2
    b.ne .L_mp4_hevc_stock
    mov  w6, #0x0f00              /* 3840 */
    mov  w7, #0x1680              /* 5760 */
    b    .L_mp4_hevc_hit
.L_mp4_hevc_4k:
    mov  w6, #0x0a00              /* 2560 */
    mov  w7, #0x0f00              /* 3840 */
.L_mp4_hevc_hit:
    ldr  w10, [x9, #24]
    add  w10, w10, #1
    str  w10, [x9, #24]
    b    mp4size_hevc_ret
.L_mp4_hevc_stock:
    mov  w6, #0x0870              /* 2160 */
    mov  w7, #0x0f00              /* 3840 */
    b    mp4size_hevc_ret
.size og_mpr_hook_mp4size_hevc, .-og_mpr_hook_mp4size_hevc

/* =========================================================================
 * H7: L4-stsd width check @ 0x224174 (replaces mov w1, #0x1e00)
 *   In 5.7K OG, accepts w0 == 0x1680 (5760) while preserving 0x1e00 (7680).
 * ========================================================================= */
.global og_mpr_hook_stsd_width
.hidden og_mpr_hook_stsd_width
.type og_mpr_hook_stsd_width, %function
og_mpr_hook_stsd_width:
    adrp x9, og_mpr_state
    add  x9, x9, :lo12:og_mpr_state
    ldar w10, [x9]
    cmp  w10, #2
    b.ne .L_stsd_stock
    mov  w10, #0x1680
    cmp  w0, w10
    b.ne .L_stsd_stock
    ldr  w10, [x9, #28]
    add  w10, w10, #1
    str  w10, [x9, #28]
    b    stsd_valid
.L_stsd_stock:
    mov  w1, #0x1e00
    cmp  w0, w1
    b    stsd_cmp_ret
.size og_mpr_hook_stsd_width, .-og_mpr_hook_stsd_width

/* =========================================================================
 * H8: L4-prof AVC width @ 0x225728 (replaces ldrh w3, [x1, #0x2a])
 * ========================================================================= */
.global og_mpr_hook_prof_avc
.hidden og_mpr_hook_prof_avc
.type og_mpr_hook_prof_avc, %function
og_mpr_hook_prof_avc:
    ldrh w3, [x1, #0x2a]
    adrp x9, og_mpr_state
    add  x9, x9, :lo12:og_mpr_state
    ldar w10, [x9]
    cmp  w10, #2
    b.ne .L_prof_avc_ret
    mov  w10, #0x1680
    cmp  w3, w10
    b.ne .L_prof_avc_ret
    mov  w3, #0x0f00
    ldr  w10, [x9, #28]
    add  w10, w10, #1
    str  w10, [x9, #28]
.L_prof_avc_ret:
    b    prof_avc_ret
.size og_mpr_hook_prof_avc, .-og_mpr_hook_prof_avc

/* =========================================================================
 * H9: L4-prof HEVC chroma==2 width @ 0x225b64 (replaces ldrh w0, [x1, #0x2a])
 * ========================================================================= */
.global og_mpr_hook_prof_hevc2
.hidden og_mpr_hook_prof_hevc2
.type og_mpr_hook_prof_hevc2, %function
og_mpr_hook_prof_hevc2:
    ldrh w0, [x1, #0x2a]
    adrp x9, og_mpr_state
    add  x9, x9, :lo12:og_mpr_state
    ldar w10, [x9]
    cmp  w10, #2
    b.ne .L_prof_h2_ret
    mov  w10, #0x1680
    cmp  w0, w10
    b.ne .L_prof_h2_ret
    mov  w0, #0x0f00
    ldr  w10, [x9, #28]
    add  w10, w10, #1
    str  w10, [x9, #28]
.L_prof_h2_ret:
    b    prof_hevc2_ret
.size og_mpr_hook_prof_hevc2, .-og_mpr_hook_prof_hevc2

/* =========================================================================
 * H10: L4-prof HEVC chroma==1 width @ 0x225ba8 (replaces ldrh w0, [x1, #0x2a])
 * ========================================================================= */
.global og_mpr_hook_prof_hevc1
.hidden og_mpr_hook_prof_hevc1
.type og_mpr_hook_prof_hevc1, %function
og_mpr_hook_prof_hevc1:
    ldrh w0, [x1, #0x2a]
    adrp x9, og_mpr_state
    add  x9, x9, :lo12:og_mpr_state
    ldar w10, [x9]
    cmp  w10, #2
    b.ne .L_prof_h1_ret
    mov  w10, #0x1680
    cmp  w0, w10
    b.ne .L_prof_h1_ret
    mov  w0, #0x0f00
    ldr  w10, [x9, #28]
    add  w10, w10, #1
    str  w10, [x9, #28]
.L_prof_h1_ret:
    b    prof_hevc1_ret
.size og_mpr_hook_prof_hevc1, .-og_mpr_hook_prof_hevc1

/* =========================================================================
 * H11: L4-prof-pas width check @ 0x225d88 (replaces mov w0, #0x1e00)
 *   In 5.7K OG, accepts w1 == 0x1680 -> 1:1 PAR while preserving 0x1e00 (7680).
 * ========================================================================= */
.global og_mpr_hook_prof_pas
.hidden og_mpr_hook_prof_pas
.type og_mpr_hook_prof_pas, %function
og_mpr_hook_prof_pas:
    adrp x9, og_mpr_state
    add  x9, x9, :lo12:og_mpr_state
    ldar w10, [x9]
    cmp  w10, #2
    b.ne .L_pas_stock
    mov  w10, #0x1680
    cmp  w1, w10
    b.ne .L_pas_stock
    ldr  w10, [x9, #28]
    add  w10, w10, #1
    str  w10, [x9, #28]
    b    prof_pas_valid
.L_pas_stock:
    mov  w0, #0x1e00
    cmp  w1, w0
    b    prof_pas_cmp_ret
.size og_mpr_hook_prof_pas, .-og_mpr_hook_prof_pas

.section .note.GNU-stack,"",%progbits
