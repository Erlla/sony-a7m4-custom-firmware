/* Pure Firmware-Branch OpenGate (4K 3:2 3840x2560 & 5.7K 3:2 5760x3840, NTSC 24p & PAL 25p)
 * trampolines and control API for libmpr.so (base: libmpr.R357.so).
 *
 * Placement:
 *   - RX code:  va = 0x642000 (off 0x492000) in PHDR[15] (0x640000) trailing zero gap.
 *   - RW state: va = 0x650200..0x650240 (og_mpr_state, 64 B zero-init) in PHDR[16] (0x650000) .bss tail.
 *   - 100% PC-relative ADRP + ADD/LDR/STR: zero relocations, zero .data/.got, ASLR-safe at any load bias.
 *
 * State layout at og_mpr_state (0x650200):
 *   +0x00 u32 mode              (0=OFF/Stock/FF, 1=4K_32, 2=57K_32; LDAR/STLR)
 *   +0x04 u32 family            (0=NTSC, 1=PAL)
 *   +0x08 u32 seq               (monotonic SET_MODE counter)
 *   +0x0c u32 last_flags        (a3 from last SET_MODE)
 *   +0x10 u32 enc_hits          (H1+H2 SetEncOpenParam/2 override count)
 *   +0x14 u32 clip_hits         (H3 SetMediaProfileClipInfoParam override count)
 *   +0x18 u32 mp4_hits          (H4 elst + H5/H6 mp4size override count)
 *   +0x1c u32 prof_hits         (H7 stsd + H8/H9/H10 prof + H11 prof-pas override count)
 *   +0x20 u32 log_profile_mode  (Path C: 0=S-Log3, 1=ARRI LogC3, 2=RED Log3G10, 3=V-Log, 4=F-Log2, 5=F-Log2 C; LDAR/STLR)
 *   +0x24 u32 meta_nrt_hits     (H22 SetFirstMetaForNRT gamma remap count)
 *   +0x28 u32 meta_klv_hits     (H23 KlvConverter::ExecuteSerialize_Camera tag 0x3210 remap count)
 *
 * Snapshot written by OG_MPR_OP_GET_STATE (0x4f02, out_ptr, >=40, 0):
 *   +0x00 u32 magic       = 0x4d50474f ('OGPM')
 *   +0x04 u32 version     = 1
 *   +0x08..+0x24: the 8 u32 fields above (+0x00..+0x1c, 40 bytes total)
 */
.text
.balign 4

/* =========================================================================
 * H0: Control API gate chained at codex_mpr_3504_record_v1_1416 (0x512cd0)
 *   w0 = op, x1 = a1, x2 = a2, x3 = a3
 *   OG_MPR_OP_SET_MODE        (0x4f01): w1=mode(0..6), w2=family(0/1), w3=flags -> 1 or -22
 *   OG_MPR_OP_GET_STATE       (0x4f02): x1==0 -> mode(0..6); x1!=0 && w2>=40 -> fill 40B, ret 1 (else -22)
 *   OG_MPR_OP_SET_LOG_PROFILE (0x4f03): w1=profile(0=S-Log3, 1=ARRI, 2=RED, 3=V-Log, 4=F-Log2, 5=F-Log2 C; >5 clamped to 0) -> 0
 *   OG_MPR_OP_GET_LOG_PROFILE (0x4f04): -> current log_profile_mode (0..5)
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
    mov  w9, #0x4f03
    cmp  w0, w9
    b.eq .L_og_set_log_profile
    mov  w9, #0x4f04
    cmp  w0, w9
    b.eq .L_og_get_log_profile
    b    r326_api_gate

.L_og_set_log_profile:
    cmp  w1, #5
    csel w10, w1, wzr, ls         /* unsigned <= 5 -> w1, else clamp to 0 */
    adrp x9, og_mpr_state
    add  x9, x9, :lo12:og_mpr_state
    add  x9, x9, #0x20
    stlr w10, [x9]
    mov  w0, wzr
    ret

.L_og_get_log_profile:
    adrp x9, og_mpr_state
    add  x9, x9, :lo12:og_mpr_state
    add  x9, x9, #0x20
    ldar w0, [x9]
    ret

.L_og_set_mode:
    cmp  w1, #10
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
    b.eq .L_enc1_57k
    cmp  w10, #3
    b.eq .L_enc1_35k
    cmp  w10, #4
    b.eq .L_enc1_35k
    cmp  w10, #9
    b.eq .L_enc1_32k
    cmp  w10, #10
    b.ne .L_enc1_stock
    tbnz w25, #0, .L_enc1_4k      /* S35 4K 3:2 (mode 10): HEVC comb {5, 7} -> 3840x2560 */
    b    .L_enc1_stock
.L_enc1_32k:
    mov  w0, #0x0c80              /* 3200 (3.2K 100p) */
    strh w0, [x19, #0x68]
    mov  w0, #0x0700              /* 1792 */
    strh w0, [x19, #0x6a]
    b    .L_enc1_hit
.L_enc1_35k:
    mov  w0, #0x0d80              /* 3456 */
    strh w0, [x19, #0x68]
    mov  w0, #0x0900              /* 2304 */
    strh w0, [x19, #0x6a]
    b    .L_enc1_hit
.L_enc1_57k:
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
    b.eq .L_enc2_57k
    cmp  w10, #3
    b.eq .L_enc2_35k
    cmp  w10, #4
    b.eq .L_enc2_35k
    cmp  w10, #9
    b.eq .L_enc2_32k
    cmp  w10, #10
    b.ne .L_enc2_stock
    tbnz w25, #0, .L_enc2_4k      /* S35 4K 3:2 (mode 10): HEVC comb {5, 7} -> 3840x2560 */
    b    .L_enc2_stock
.L_enc2_32k:
    mov  w0, #0x0c80              /* 3200 (3.2K 100p) */
    strh w0, [x19, #0x68]
    mov  w0, #0x0700              /* 1792 */
    strh w0, [x19, #0x6a]
    b    .L_enc2_hit
.L_enc2_35k:
    mov  w0, #0x0d80              /* 3456 */
    strh w0, [x19, #0x68]
    mov  w0, #0x0900              /* 2304 */
    strh w0, [x19, #0x6a]
    b    .L_enc2_hit
.L_enc2_57k:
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
    b.eq .L_clip_57k
    cmp  w10, #3
    b.eq .L_clip_35k
    cmp  w10, #4
    b.eq .L_clip_35k
    cmp  w10, #9
    b.eq .L_clip_32k
    cmp  w10, #10
    b.ne .L_clip_stock
    tbnz w26, #0, .L_clip_4k      /* S35 4K 3:2 (mode 10): HEVC comb {5, 7} -> 3840x2560 */
    b    .L_clip_stock
.L_clip_32k:
    mov  w0, #0x0c80              /* 3200 (3.2K 100p) */
    mov  w1, #0x0700              /* 1792 */
    b    .L_clip_hit
.L_clip_35k:
    mov  w0, #0x0d80              /* 3456 */
    mov  w1, #0x0900              /* 2304 */
    b    .L_clip_hit
.L_clip_57k:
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
    b.eq .L_mp4_avc_57k
    cmp  w10, #3
    b.eq .L_mp4_avc_35k
    cmp  w10, #4
    b.ne .L_mp4_avc_stock
.L_mp4_avc_35k:
    mov  w6, #0x0900              /* 2304 */
    mov  w7, #0x0d80              /* 3456 */
    b    .L_mp4_avc_hit
.L_mp4_avc_57k:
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
    cmp  w10, #10
    b.eq .L_mp4_hevc_4k
    cmp  w10, #2
    b.eq .L_mp4_hevc_57k
    cmp  w10, #3
    b.eq .L_mp4_hevc_35k
    cmp  w10, #4
    b.eq .L_mp4_hevc_35k
    cmp  w10, #9
    b.ne .L_mp4_hevc_stock
    mov  w6, #0x0700              /* 1792 (3.2K 100p) */
    mov  w7, #0x0c80              /* 3200 */
    b    .L_mp4_hevc_hit
.L_mp4_hevc_35k:
    mov  w6, #0x0900              /* 2304 */
    mov  w7, #0x0d80              /* 3456 */
    b    .L_mp4_hevc_hit
.L_mp4_hevc_57k:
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
 * H7: L4-stsd width check @ 0x224158 (replaces cmp w0, #0xf00; reached by all w > 1440!)
 *   Accepts 5760 (mode==2) and 3504 (mode in {3,4}) while preserving 1920/3840/4096/7680.
 * ========================================================================= */
.global og_mpr_hook_stsd_width
.hidden og_mpr_hook_stsd_width
.type og_mpr_hook_stsd_width, %function
og_mpr_hook_stsd_width:
    adrp x9, og_mpr_state
    add  x9, x9, :lo12:og_mpr_state
    mov  w10, #0x0c80             /* 3200 (3.2K 100p, unconditional for write & playback) */
    cmp  w0, w10
    b.eq .L_stsd_hit
    ldar w10, [x9]
    cmp  w10, #2
    b.eq .L_stsd_chk57
    cmp  w10, #3
    b.eq .L_stsd_chk35
    cmp  w10, #4
    b.ne .L_stsd_stock
.L_stsd_chk35:
    mov  w10, #0x0d80
    cmp  w0, w10
    b.eq .L_stsd_hit
    b    .L_stsd_stock
.L_stsd_chk57:
    mov  w10, #0x1680
    cmp  w0, w10
    b.ne .L_stsd_stock
.L_stsd_hit:
    ldr  w10, [x9, #28]
    add  w10, w10, #1
    str  w10, [x9, #28]
    b    stsd_valid
.L_stsd_stock:
    cmp  w0, #0xf00
    b    stsd_cmp_ret
.size og_mpr_hook_stsd_width, .-og_mpr_hook_stsd_width

/* =========================================================================
 * H8: L4-prof AVC width @ 0x225728 (replaces ldrh w3, [x1, #0x2a])
 *   Note: fn 0x2256fc is called BOTH during MP4 write (0x225e24) AND during MP4
 *   playback/metadata read (0x228d4c IntegPlayGetRecordInfoFromMp4 / 0x110ee8,
 *   0x228fa8 GetRecordInfoFromMp4 / XavcsMovieReader 0x116840).
 *   - 3456 (0x0d80) & legacy 3504 (0x0db0): UNCONDITIONAL -> 3840 (so 3.5K OG S
 *     plays back in Photo mode / mode==0 and any Movie format!).
 *   - 5760 (0x1680): gated on mode==2 (5.7K playback is blocked by playback_guard.c).
 * ========================================================================= */
.global og_mpr_hook_prof_avc
.hidden og_mpr_hook_prof_avc
.type og_mpr_hook_prof_avc, %function
og_mpr_hook_prof_avc:
    ldrh w3, [x1, #0x2a]
    adrp x9, og_mpr_state
    add  x9, x9, :lo12:og_mpr_state
    mov  w10, #0x0d80
    cmp  w3, w10
    b.eq .L_prof_avc_map
    mov  w10, #0x0db0
    cmp  w3, w10
    b.eq .L_prof_avc_map
    ldar w10, [x9]
    cmp  w10, #2
    b.ne .L_prof_avc_ret
    mov  w10, #0x1680
    cmp  w3, w10
    b.ne .L_prof_avc_ret
.L_prof_avc_map:
    mov  w3, #0x0f00
    ldr  w10, [x9, #28]
    add  w10, w10, #1
    str  w10, [x9, #28]
.L_prof_avc_ret:
    b    prof_avc_ret
.size og_mpr_hook_prof_avc, .-og_mpr_hook_prof_avc

/* =========================================================================
 * H9: L4-prof HEVC chroma==2 width @ 0x225b64 (replaces ldrh w0, [x1, #0x2a])
 *   Called on BOTH write and playback/metadata read (0x228d4c/0x228fa8):
 *   - 3456 (0x0d80), legacy 3504 (0x0db0), and 1920 (0x0780, XAVC HS 3.5K HD 4:2:2 10b):
 *     UNCONDITIONAL -> 3840 so Photo mode (mode==0) & cross-format playback succeed!
 *   - 5760 (0x1680): gated on mode==2.
 * ========================================================================= */
.global og_mpr_hook_prof_hevc2
.hidden og_mpr_hook_prof_hevc2
.type og_mpr_hook_prof_hevc2, %function
og_mpr_hook_prof_hevc2:
    ldrh w0, [x1, #0x2a]
    adrp x9, og_mpr_state
    add  x9, x9, :lo12:og_mpr_state
    mov  w10, #0x0d80
    cmp  w0, w10
    b.eq .L_prof_h2_map
    mov  w10, #0x0db0
    cmp  w0, w10
    b.eq .L_prof_h2_map
    mov  w10, #0x0c80             /* 3200 (3.2K 100p 4:2:2, unconditional) */
    cmp  w0, w10
    b.eq .L_prof_h2_map
    cmp  w0, #0x780
    b.eq .L_prof_h2_map
    ldar w10, [x9]
    cmp  w10, #2
    b.ne .L_prof_h2_ret
    mov  w10, #0x1680
    cmp  w0, w10
    b.ne .L_prof_h2_ret
.L_prof_h2_map:
    mov  w0, #0x0f00
    ldr  w10, [x9, #28]
    add  w10, w10, #1
    str  w10, [x9, #28]
.L_prof_h2_ret:
    b    prof_hevc2_ret
.size og_mpr_hook_prof_hevc2, .-og_mpr_hook_prof_hevc2

/* =========================================================================
 * H10: L4-prof HEVC chroma==1 width @ 0x225ba8 (replaces ldrh w0, [x1, #0x2a])
 *   Called on BOTH write and playback/metadata read (0x228d4c/0x228fa8):
 *   - 3456 (0x0d80) & legacy 3504 (0x0db0): UNCONDITIONAL -> 3840 (so 3.5K OG HS
 *     4:2:0 plays back in Photo mode / mode==0 and any Movie format!).
 *   - 5760 (0x1680): gated on mode==2.
 * ========================================================================= */
.global og_mpr_hook_prof_hevc1
.hidden og_mpr_hook_prof_hevc1
.type og_mpr_hook_prof_hevc1, %function
og_mpr_hook_prof_hevc1:
    ldrh w0, [x1, #0x2a]
    adrp x9, og_mpr_state
    add  x9, x9, :lo12:og_mpr_state
    mov  w10, #0x0d80
    cmp  w0, w10
    b.eq .L_prof_h1_map
    mov  w10, #0x0db0
    cmp  w0, w10
    b.eq .L_prof_h1_map
    mov  w10, #0x0c80             /* 3200 (3.2K 100p 4:2:0, unconditional) */
    cmp  w0, w10
    b.eq .L_prof_h1_map
    ldar w10, [x9]
    cmp  w10, #2
    b.ne .L_prof_h1_ret
    mov  w10, #0x1680
    cmp  w0, w10
    b.ne .L_prof_h1_ret
.L_prof_h1_map:
    mov  w0, #0x0f00
    ldr  w10, [x9, #28]
    add  w10, w10, #1
    str  w10, [x9, #28]
.L_prof_h1_ret:
    b    prof_hevc1_ret
.size og_mpr_hook_prof_hevc1, .-og_mpr_hook_prof_hevc1

/* =========================================================================
 * H11: L4-prof-pas width check @ 0x225d6c (replaces cmp w1, #0xf00; reached by all w > 1440!)
 *   Accepts 5760 (mode==2) and 3504 (mode in {3,4}) -> 1:1 PAR while preserving 1920/3840/4096/7680.
 * ========================================================================= */
.global og_mpr_hook_prof_pas
.hidden og_mpr_hook_prof_pas
.type og_mpr_hook_prof_pas, %function
og_mpr_hook_prof_pas:
    adrp x9, og_mpr_state
    add  x9, x9, :lo12:og_mpr_state
    mov  w10, #0x0c80             /* 3200 (3.2K 100p, unconditional for write & playback) */
    cmp  w1, w10
    b.eq .L_pas_hit
    ldar w10, [x9]
    cmp  w10, #2
    b.eq .L_pas_chk57
    cmp  w10, #3
    b.eq .L_pas_chk35
    cmp  w10, #4
    b.ne .L_pas_stock
.L_pas_chk35:
    mov  w10, #0x0d80
    cmp  w1, w10
    b.eq .L_pas_hit
    b    .L_pas_stock
.L_pas_chk57:
    mov  w10, #0x1680
    cmp  w1, w10
    b.ne .L_pas_stock
.L_pas_hit:
    ldr  w10, [x9, #28]
    add  w10, w10, #1
    str  w10, [x9, #28]
    b    prof_pas_valid
.L_pas_stock:
    cmp  w1, #0xf00
    b    prof_pas_cmp_ret
.size og_mpr_hook_prof_pas, .-og_mpr_hook_prof_pas

/* =========================================================================
 * H12: In-Camera Album Playback whitelist @ 0x10cd68
 *   Inside XavcsMovieReader::ConvertLibSizeAndFrameRateToMprStreamProperty (0x10ccec):
 *   Preceded by 0x10cd64: cmp w1, #0x800; replaces 0x10cd68: b.ne #0x10cd14.
 *   UNCONDITIONAL (active in Playback mode even when og_mpr_state.mode == 0!):
 *   - w1 == 0x800 (2048): continue stock DCI-2K path @ 0x10cd6c
 *   - w1 == 0xdb0 (3504): jump to stock 4K FPS switch @ 0x10ce5c (24p->0x1b, 25/30p->0x1c, 50/60p->0x1d)
 *   - All other widths:   jump to stock unknown-width return 0 @ 0x10cd14
 * ========================================================================= */
.global og_mpr_hook_pb_3504
.hidden og_mpr_hook_pb_3504
.type og_mpr_hook_pb_3504, %function
og_mpr_hook_pb_3504:
    b.ne .L_pb_chk3504
    b    pb_2048_cont
.L_pb_chk3504:
    mov  w9, #0x0d80              /* 3456 (7.11 3.5K OG) */
    cmp  w1, w9
    b.eq .L_pb_hit35
    mov  w9, #0x0db0              /* 3504 (legacy 3.5K OG clip compat) */
    cmp  w1, w9
    b.eq .L_pb_hit35
    mov  w9, #0x0c80              /* 3200 (3.2K 100p -> 0x10ce5c handles 100p -> 0x39!) */
    cmp  w1, w9
    b.ne .L_pb_miss
.L_pb_hit35:
    b    pb_4k_fps_switch
.L_pb_miss:
    b    pb_unknown_ret0
.size og_mpr_hook_pb_3504, .-og_mpr_hook_pb_3504

/* =========================================================================
 * H13: GetVideoResolution comb==8 (HEVC FHD 4:2:2 10bit) @ 0xd22b4
 *   Stock table 0x2d3d68[8] is 0xff (unused on stock A7M4), causing XAVC HS 3.5K HD
 *   4:2:2 10-bit to report unknown resolution. Pure branch preserves 100% stock .rodata:
 *   - w19 == 8: return 2 (FHD/1080p, matching comb 1/3/6/10)
 *   - others:   execute stock ldrb w19, [x0, w19, uxtw] and return to 0xd22b8.
 * ========================================================================= */
.global og_mpr_hook_comb8_res
.hidden og_mpr_hook_comb8_res
.type og_mpr_hook_comb8_res, %function
og_mpr_hook_comb8_res:
    cmp  w19, #8
    b.ne .L_c8_res_stock
    mov  w19, #2
    b    comb8_res_ret
.L_c8_res_stock:
    ldrb w19, [x0, w19, uxtw]
    b    comb8_res_ret
.size og_mpr_hook_comb8_res, .-og_mpr_hook_comb8_res

/* =========================================================================
 * H14: ConvertMPFPictureQualityLevel HEVC branch @ 0x11985c (replaces adrp x0, #0x2d6000)
 *   Reached ONLY when comb is in HEVC mask 0x21f0 ({4, 5, 6, 7, 8, 13}).
 *   Stock 12-entry table 0x2d6670 has (4,1)->0x2b and (5,1)->0x2d for 4:2:0 10-bit FHD,
 *   but omits (4,2)->0x2c and (5,2)->0x2e for comb==8 (4:2:2 10-bit FHD), causing
 *   *out_mpf to stay 0x11 (AVC L4.1!) -> broken MEDIAPRO.XML / missing XAVC HS badge!
 *   Pure branch preserves 100% stock .rodata and all stock HEVC/AVC mappings.
 * ========================================================================= */
.global og_mpr_hook_mpf_pql_hevc
.hidden og_mpr_hook_mpf_pql_hevc
.type og_mpr_hook_mpf_pql_hevc, %function
og_mpr_hook_mpf_pql_hevc:
    cmp  w3, #2
    b.ne .L_mpf_stock
    cmp  w2, #4
    b.eq .L_mpf_l4_422
    cmp  w2, #5
    b.ne .L_mpf_stock
    mov  w0, #0x2e                /* HEVC L4.1 M42210P (50/60p) */
    str  w0, [x4]
    ret
.L_mpf_l4_422:
    mov  w0, #0x2c                /* HEVC L4.0 M42210P (24/25/30p) */
    str  w0, [x4]
    ret
.L_mpf_stock:
    adrp x0, mpf_hevc_tbl
    add  x0, x0, :lo12:mpf_hevc_tbl
    mov  w1, #0xc
    b    mpf_pql_loop
.size og_mpr_hook_mpf_pql_hevc, .-og_mpr_hook_mpf_pql_hevc

/* =========================================================================
 * H15: VideoRecFormat -> VideoCodecType enum @ 0x250544 (replaces ldrh w0, [x19, #0x3c])
 *   Reached ONLY for Main HEVC ([x19+0x4c]==0, [x19+4]==5).
 *   Stock 0x245848 rejects width==1920 (returns -1 -> 0x99 INVALID), causing empty
 *   <VideoFrame/> & missing <VideoLayout> in NRT XML and empty codec string in
 *   ConvertVideoCodecTypeName -> unplayable clip & missing XAVC HS badge!
 *   Maps 1920x1080 Main HEVC to synthetic enums 0x9a..0x9d (matching H16 below):
 *     0x9a: profile=1 (4:2:0 10b), level=4 (24/25/30p) -> HEVC_1920_1080_M10P@L4MT
 *     0x9b: profile=2 (4:2:2 10b), level=4 (24/25/30p) -> HEVC_1920_1080_M42210P@L4HT
 *     0x9c: profile=1 (4:2:0 10b), level=5 (50/60p)    -> HEVC_1920_1080_M10P@L41MT
 *     0x9d: profile=2 (4:2:2 10b), level=5 (50/60p)    -> HEVC_1920_1080_M42210P@L41HT
 * ========================================================================= */
.global og_mpr_hook_vct_enum
.hidden og_mpr_hook_vct_enum
.type og_mpr_hook_vct_enum, %function
og_mpr_hook_vct_enum:
    ldrh w0, [x19, #0x3c]
    cmp  w0, #0x780               /* 1920 */
    b.ne .L_vct_enum_stock
    ldrh w1, [x19, #0x3e]
    cmp  w1, #0x438               /* 1080 */
    b.ne .L_vct_enum_stock
    ldr  w9, [x19, #8]            /* profile: 1=M10P, 2=M42210P */
    ldr  w10, [x19, #0x14]        /* level:   4=L4.0, 5=L4.1 */
    cmp  w10, #4
    b.eq .L_vct_l4
    cmp  w10, #5
    b.ne .L_vct_enum_stock
    cmp  w9, #1
    b.eq .L_vct_9c
    cmp  w9, #2
    b.ne .L_vct_enum_stock
    mov  w20, #0x9d
    b    vct_enum_ret
.L_vct_9c:
    mov  w20, #0x9c
    b    vct_enum_ret
.L_vct_l4:
    cmp  w9, #1
    b.eq .L_vct_9a
    cmp  w9, #2
    b.ne .L_vct_enum_stock
    mov  w20, #0x9b
    b    vct_enum_ret
.L_vct_9a:
    mov  w20, #0x9a
    b    vct_enum_ret
.L_vct_enum_stock:
    b    vct_enum_stock
.size og_mpr_hook_vct_enum, .-og_mpr_hook_vct_enum

/* =========================================================================
 * H16: VideoCodecType enum -> std::string @ 0x2466e8 (replaces stp x1, xzr, [x8])
 *   Handles synthetic enums 0x9a..0x9d via stock std::string(const char*) ctor
 *   (0x245568) with PC-relative embedded strings (100% ASLR-safe, zero relocs).
 * ========================================================================= */
.global og_mpr_hook_vct_str
.hidden og_mpr_hook_vct_str
.type og_mpr_hook_vct_str, %function
og_mpr_hook_vct_str:
    ldr  w9, [x0]
    sub  w10, w9, #0x9a
    cmp  w10, #3
    b.hi .L_vct_str_stock
    cbz  w10, .L_vct_s9a
    cmp  w10, #1
    b.eq .L_vct_s9b
    cmp  w10, #2
    b.eq .L_vct_s9c
    adr  x1, .L_vct_str_9d
    b    .L_vct_do_ctor
.L_vct_s9a:
    adr  x1, .L_vct_str_9a
    b    .L_vct_do_ctor
.L_vct_s9b:
    adr  x1, .L_vct_str_9b
    b    .L_vct_do_ctor
.L_vct_s9c:
    adr  x1, .L_vct_str_9c
.L_vct_do_ctor:
    mov  x0, x19
    bl   vct_str_ctor
    b    vct_str_ret
.L_vct_str_stock:
    stp  x1, xzr, [x8]
    b    vct_str_stock

.balign 4
.L_vct_str_9a:
    .asciz "HEVC_1920_1080_M10P@L4MT"
.L_vct_str_9b:
    .asciz "HEVC_1920_1080_M42210P@L4HT"
.L_vct_str_9c:
    .asciz "HEVC_1920_1080_M10P@L41MT"
.L_vct_str_9d:
    .asciz "HEVC_1920_1080_M42210P@L41HT"
.balign 4
.size og_mpr_hook_vct_str, .-og_mpr_hook_vct_str

/* =========================================================================
 * (H17..H20): Extend R357 4KFF (60p/50p) profile & lineage matchers
 * to accept the 3 new XAVC S 4K 60p/50p bitrates (PRM 0x53a):
 *   - 140M 4:2:2 10bit: vpc=2, vq=0x25, b82=0x4f, chroma=2, bitlen=1
 *   -  50M 4:2:2 10bit: vpc=2, vq=0x0e, b82=0x34, chroma=2, bitlen=1
 *   -  50M 4:2:0  8bit: vpc=0, vq=0x0e, b82=0x34, chroma=0, bitlen=0
 * Chains to existing R357 helpers (0x569990 / 0x569ad4) FIRST so all 7 prior
 * profiles behave identically, checking the 3 new profiles only on R357 miss.
 * Clobbers ONLY w8..w13 (and x14 for saved LR), matching R357 ABI exactly.
 * ========================================================================= */
.type og_mpr_match_s4k60_new_codec, %function
og_mpr_match_s4k60_new_codec:
    /* Reload fps = u32([x20 + 0x770]) and b80 = u8([x19 + 0x80]) */
    ldrb w8,  [x20, #0x770]
    ldrb w9,  [x20, #0x771]
    orr  w8,  w8, w9, lsl #8
    ldrb w9,  [x20, #0x772]
    orr  w8,  w8, w9, lsl #16
    ldrb w9,  [x20, #0x773]
    orr  w8,  w8, w9, lsl #24
    ldrb w9,  [x19, #0x80]
    cmp  w8,  #7
    ccmp w9,  #5, #0, eq
    b.eq .L_s4k60_fps_ok
    cmp  w8,  #5
    ccmp w9,  #4, #0, eq
    b.ne .L_s4k60_miss
.L_s4k60_fps_ok:
    ldrb w8,  [x20, #0x768]
    ldrb w9,  [x20, #0x769]
    orr  w8,  w8, w9, lsl #8
    ldrb w9,  [x20, #0x76a]
    orr  w8,  w8, w9, lsl #16
    ldrb w9,  [x20, #0x76b]
    orr  w8,  w8, w9, lsl #24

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

    /* vpc == 2 (AVC 4:2:2 10bit): (vq=0x25, b82=0x4f) or (vq=0x0e, b82=0x34) */
    cmp  w8,  #2
    b.ne .L_s4k60_chk_vpc0
    cmp  w12, #2
    ccmp w13, #1, #0, eq
    b.ne .L_s4k60_miss
    cmp  w10, #0x25
    b.ne .L_s4k60_vpc2_50m
    cmp  w11, #0x4f
    b.eq .L_s4k60_hit
    b    .L_s4k60_miss
.L_s4k60_vpc2_50m:
    cmp  w10, #0x0e
    b.ne .L_s4k60_miss
    cmp  w11, #0x34
    b.eq .L_s4k60_hit
    b    .L_s4k60_miss

.L_s4k60_chk_vpc0:
    /* vpc == 0 (AVC 4:2:0 8bit): (vq=0x0e, b82=0x34) */
    cbnz w8,  .L_s4k60_miss
    orr  w9,  w12, w13
    cbnz w9,  .L_s4k60_miss
    cmp  w10, #0x0e
    b.ne .L_s4k60_miss
    cmp  w11, #0x34
    b.ne .L_s4k60_miss

.L_s4k60_hit:
    mov  w8,  #1
    ret
.L_s4k60_miss:
    mov  w8,  wzr
    ret
.size og_mpr_match_s4k60_new_codec, .-og_mpr_match_s4k60_new_codec

.type og_mpr_match_s4k60_new_info, %function
og_mpr_match_s4k60_new_info:
    ldr  w11, [x10, #0x1d8]
    cmp  w11, #7
    b.eq .L_s4k60_ifps_ok
    cmp  w11, #5
    b.ne .L_s4k60_imiss
.L_s4k60_ifps_ok:
    ldr  w11, [x10, #0x1d0]
    ldr  w12, [x10, #0x1d4]
    cmp  w11, #2
    b.ne .L_s4k60_i_vpc0
    cmp  w12, #0x25
    b.eq .L_s4k60_ihit
    cmp  w12, #0x0e
    b.eq .L_s4k60_ihit
    b    .L_s4k60_imiss
.L_s4k60_i_vpc0:
    cbnz w11, .L_s4k60_imiss
    cmp  w12, #0x0e
    b.ne .L_s4k60_imiss
.L_s4k60_ihit:
    mov  w11, #1
    ret
.L_s4k60_imiss:
    mov  w11, wzr
    ret
.size og_mpr_match_s4k60_new_info, .-og_mpr_match_s4k60_new_info

/* =========================================================================
 * S&Q 4KFF (H17..H20): Match S&Q 4KFF ONLY when is_sq == 1 AND
 * cap_fps in {50, 60} across rec_fps in {0=23.98p, 2=25p, 3=29.97p, 5=50p, 7=59.94p}
 * and all verified S&Q 4K (vpc, vq, b82, chroma, bitlen) tuples.
 * CRITICAL GUARD: Gate r357_match_*_body on is_sq == 0 FIRST so S&Q 2x quick
 * motion (is_sq=1, cap_fps=30, rec_fps=60p) and Timelapse (is_sq=2) ALWAYS MISS!
 * ========================================================================= */
.type og_mpr_load_codec_is_sq, %function
og_mpr_load_codec_is_sq:
    /* Returns w9 = u32([x20 + 0x764]) without clobbering w8 (rec_fps)! Clobbers w9, w10. */
    ldrb w9,  [x20, #0x764]
    ldrb w10, [x20, #0x765]
    orr  w9,  w9, w10, lsl #8
    ldrb w10, [x20, #0x766]
    orr  w9,  w9, w10, lsl #16
    ldrb w10, [x20, #0x767]
    orr  w9,  w9, w10, lsl #24
    ret
.size og_mpr_load_codec_is_sq, .-og_mpr_load_codec_is_sq

.type og_mpr_match_sq_4kff_codec, %function
og_mpr_match_sq_4kff_codec:
    /* Require cap_fps = u16([x20 + 0x77c]) in {50, 60} */
    ldrb w9,  [x20, #0x77c]
    ldrb w10, [x20, #0x77d]
    orr  w9,  w9, w10, lsl #8
    cmp  w9,  #60
    b.eq .L_sqc_cap_ok
    cmp  w9,  #50
    b.ne .L_sqc_miss
.L_sqc_cap_ok:
    /* Reload rec_fps = u32([x20 + 0x770]) and b80 = u8([x19 + 0x80]):
     * accepted pairs: (0,0), (2,2), (3,3), (5,4), (7,5). */
    ldrb w8,  [x20, #0x770]
    ldrb w9,  [x20, #0x771]
    orr  w8,  w8, w9, lsl #8
    ldrb w9,  [x20, #0x772]
    orr  w8,  w8, w9, lsl #16
    ldrb w9,  [x20, #0x773]
    orr  w8,  w8, w9, lsl #24
    ldrb w9,  [x19, #0x80]
    cmp  w8,  #0
    ccmp w9,  #0, #0, eq
    b.eq .L_sqc_fps_ok
    cmp  w8,  #2
    ccmp w9,  #2, #0, eq
    b.eq .L_sqc_fps_ok
    cmp  w8,  #3
    ccmp w9,  #3, #0, eq
    b.eq .L_sqc_fps_ok
    cmp  w8,  #5
    ccmp w9,  #4, #0, eq
    b.eq .L_sqc_fps_ok
    cmp  w8,  #7
    ccmp w9,  #5, #0, eq
    b.ne .L_sqc_miss
.L_sqc_fps_ok:
    /* Load vpc=[x20+0x768], vq=[x20+0x76c], b82=[x19+0x82], chroma=[x19+0x94], bitlen=[x19+0x95] */
    ldrb w8,  [x20, #0x768]
    ldrb w9,  [x20, #0x769]
    orr  w8,  w8, w9, lsl #8
    ldrb w9,  [x20, #0x76a]
    orr  w8,  w8, w9, lsl #16
    ldrb w9,  [x20, #0x76b]
    orr  w8,  w8, w9, lsl #24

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
    cmp  w10, #0xff
    b.hi .L_sqc_miss

    /* vpc in {2, 7} (AVC/HEVC 4K 4:2:2 10b): ch=2, bit=1 */
    cmp  w8,  #2
    b.eq .L_sqc_vpc27
    cmp  w8,  #7
    b.ne .L_sqc_chk_vpc0
.L_sqc_vpc27:
    cmp  w12, #2
    ccmp w13, #1, #0, eq
    b.ne .L_sqc_miss
    orr  w12, w10, w11, lsl #8
    mov  w9,  #((0x51 << 8) | 0x16)
    cmp  w12, w9
    b.eq .L_sqc_hit
    mov  w9,  #((0x4f << 8) | 0x25)
    cmp  w12, w9
    b.eq .L_sqc_hit
    mov  w9,  #((0x31 << 8) | 0x0c)
    cmp  w12, w9
    b.eq .L_sqc_hit
    mov  w9,  #((0x34 << 8) | 0x0e)
    cmp  w12, w9
    b.eq .L_sqc_hit
    b    .L_sqc_miss

.L_sqc_chk_vpc0:
    /* vpc == 0 (AVC 4K 4:2:0 8b): ch=0, bit=0 */
    cbnz w8,  .L_sqc_chk_vpc5
    orr  w9,  w12, w13
    cbnz w9,  .L_sqc_miss
    orr  w12, w10, w11, lsl #8
    mov  w9,  #((0x30 << 8) | 0x0d)
    cmp  w12, w9
    b.eq .L_sqc_hit
    mov  w9,  #((0x31 << 8) | 0x0c)
    cmp  w12, w9
    b.eq .L_sqc_hit
    mov  w9,  #((0x33 << 8) | 0x0a)
    cmp  w12, w9
    b.eq .L_sqc_hit
    mov  w9,  #((0x34 << 8) | 0x0e)
    cmp  w12, w9
    b.eq .L_sqc_hit
    b    .L_sqc_miss

.L_sqc_chk_vpc5:
    /* vpc == 5 (HEVC 4K 4:2:0 10b): ch=0, bit=1 */
    cmp  w8,  #5
    b.ne .L_sqc_miss
    cbnz w12, .L_sqc_miss
    cmp  w13, #1
    b.ne .L_sqc_miss
    orr  w12, w10, w11, lsl #8
    mov  w9,  #((0x30 << 8) | 0x0d)
    cmp  w12, w9
    b.eq .L_sqc_hit
    mov  w9,  #((0x31 << 8) | 0x0c)
    cmp  w12, w9
    b.eq .L_sqc_hit
    mov  w9,  #((0x4b << 8) | 0x23)
    cmp  w12, w9
    b.eq .L_sqc_hit
    mov  w9,  #((0x34 << 8) | 0x0e)
    cmp  w12, w9
    b.eq .L_sqc_hit
    mov  w9,  #((0x49 << 8) | 0x2c)
    cmp  w12, w9
    b.eq .L_sqc_hit
    mov  w9,  #((0x37 << 8) | 0x29)
    cmp  w12, w9
    b.ne .L_sqc_miss

.L_sqc_hit:
    mov  w8,  #1
    ret
.L_sqc_miss:
    mov  w8,  wzr
    ret
.size og_mpr_match_sq_4kff_codec, .-og_mpr_match_sq_4kff_codec

.type og_mpr_match_sq_4kff_info, %function
og_mpr_match_sq_4kff_info:
    /* Require cap_fps = u32([x10 + 0x1f0]) in {50, 60} */
    ldr  w11, [x10, #0x1f0]
    cmp  w11, #60
    b.eq .L_sqi_cap_ok
    cmp  w11, #50
    b.ne .L_sqi_miss
.L_sqi_cap_ok:
    ldr  w11, [x10, #0x1d8]
    cbz  w11, .L_sqi_fps_ok
    cmp  w11, #2
    b.eq .L_sqi_fps_ok
    cmp  w11, #3
    b.eq .L_sqi_fps_ok
    cmp  w11, #5
    b.eq .L_sqi_fps_ok
    cmp  w11, #7
    b.ne .L_sqi_miss
.L_sqi_fps_ok:
    ldr  w11, [x10, #0x1d0]
    ldr  w12, [x10, #0x1d4]
    cmp  w11, #2
    b.eq .L_sqi_vpc27
    cmp  w11, #7
    b.ne .L_sqi_vpc0
.L_sqi_vpc27:
    cmp  w12, #0x16
    b.eq .L_sqi_hit
    cmp  w12, #0x25
    b.eq .L_sqi_hit
    cmp  w12, #0x0c
    b.eq .L_sqi_hit
    cmp  w12, #0x0e
    b.eq .L_sqi_hit
    b    .L_sqi_miss
.L_sqi_vpc0:
    cbnz w11, .L_sqi_vpc5
    cmp  w12, #0x0d
    b.eq .L_sqi_hit
    cmp  w12, #0x0c
    b.eq .L_sqi_hit
    cmp  w12, #0x0a
    b.eq .L_sqi_hit
    cmp  w12, #0x0e
    b.eq .L_sqi_hit
    b    .L_sqi_miss
.L_sqi_vpc5:
    cmp  w11, #5
    b.ne .L_sqi_miss
    cmp  w12, #0x0d
    b.eq .L_sqi_hit
    cmp  w12, #0x0c
    b.eq .L_sqi_hit
    cmp  w12, #0x23
    b.eq .L_sqi_hit
    cmp  w12, #0x0e
    b.eq .L_sqi_hit
    cmp  w12, #0x2c
    b.eq .L_sqi_hit
    cmp  w12, #0x29
    b.ne .L_sqi_miss
.L_sqi_hit:
    mov  w11, #1
    ret
.L_sqi_miss:
    mov  w11, wzr
    ret
.size og_mpr_match_sq_4kff_info, .-og_mpr_match_sq_4kff_info

.global og_mpr_hook_ff_apply
.hidden og_mpr_hook_ff_apply
.type og_mpr_hook_ff_apply, %function
og_mpr_hook_ff_apply:
    mov  x14, x30
    bl   og_mpr_load_codec_is_sq
    cbnz w9,  .L_ff_apply_sq
    bl   r357_match_codec_body
    cbnz w8,  .L_ff_apply_hit
    bl   og_mpr_match_s4k60_new_codec
    b    .L_ff_apply_hit
.L_ff_apply_sq:
    mov  w8,  wzr
    cmp  w9,  #1
    b.ne .L_ff_apply_hit
    bl   og_mpr_match_sq_4kff_codec
.L_ff_apply_hit:
    mov  x30, x14
    cbz  w8,  .L_ff_apply_miss
    b    ff_apply_hit
.L_ff_apply_miss:
    b    ff_apply_miss
.size og_mpr_hook_ff_apply, .-og_mpr_hook_ff_apply

.global og_mpr_hook_ff_observe
.hidden og_mpr_hook_ff_observe
.type og_mpr_hook_ff_observe, %function
og_mpr_hook_ff_observe:
    mov  x14, x30
    bl   og_mpr_load_codec_is_sq
    cbnz w9,  .L_ff_obs_sq
    bl   r357_match_codec_body
    cbnz w8,  .L_ff_obs_hit
    bl   og_mpr_match_s4k60_new_codec
    b    .L_ff_obs_hit
.L_ff_obs_sq:
    mov  w8,  wzr
    cmp  w9,  #1
    b.ne .L_ff_obs_hit
    bl   og_mpr_match_sq_4kff_codec
.L_ff_obs_hit:
    mov  x30, x14
    cbz  w8,  .L_ff_obs_miss
    b    ff_observe_hit
.L_ff_obs_miss:
    b    ff_observe_miss
.size og_mpr_hook_ff_observe, .-og_mpr_hook_ff_observe

.global og_mpr_hook_ff_info_4912
.hidden og_mpr_hook_ff_info_4912
.type og_mpr_hook_ff_info_4912, %function
og_mpr_hook_ff_info_4912:
    mov  x14, x30
    ldr  w11, [x10, #0x94]
    cbnz w11, .L_ff_i4912_sq
    bl   r357_match_info_body
    cbnz w11, .L_ff_i4912_hit
    bl   og_mpr_match_s4k60_new_info
    b    .L_ff_i4912_hit
.L_ff_i4912_sq:
    cmp  w11, #1
    mov  w11, wzr
    b.ne .L_ff_i4912_hit
    bl   og_mpr_match_sq_4kff_info
.L_ff_i4912_hit:
    mov  x30, x14
    cbz  w11, .L_ff_i4912_miss
    b    ff_info_4912_ok
.L_ff_i4912_miss:
    b    ff_info_4912_miss
.size og_mpr_hook_ff_info_4912, .-og_mpr_hook_ff_info_4912

.global og_mpr_hook_ff_info_6011
.hidden og_mpr_hook_ff_info_6011
.type og_mpr_hook_ff_info_6011, %function
og_mpr_hook_ff_info_6011:
    mov  x14, x30
    ldr  w11, [x10, #0x94]
    cbnz w11, .L_ff_i6011_sq
    bl   r357_match_info_body
    cbnz w11, .L_ff_i6011_hit
    bl   og_mpr_match_s4k60_new_info
    b    .L_ff_i6011_hit
.L_ff_i6011_sq:
    cmp  w11, #1
    mov  w11, wzr
    b.ne .L_ff_i6011_hit
    bl   og_mpr_match_sq_4kff_info
.L_ff_i6011_hit:
    mov  x30, x14
    cbz  w11, .L_ff_i6011_miss
    b    ff_info_6011_ok
.L_ff_i6011_miss:
    b    ff_info_6011_miss
.size og_mpr_hook_ff_info_6011, .-og_mpr_hook_ff_info_6011

/* =========================================================================
 * (H21): Reclaim retired/completed slots in MPR native_result
 * entries[16] (@ 0x580010, stride 0xd8) when used == 16 inside mr_api_begin
 * (@ 0x5110d8, replacing `cmp w24, #0x10`).
 *
 * Live at 0x5110d8: x19=s, x20=p, x21=request, x23=&lock_word (held),
 *                   x25=&0x580000, w24=used (0..16).
 * Safe-to-evict invariant: MR_API_RETURNED(bit0)==1, not in active work
 * (!bit4 || bit5), not in active finish (!bit6 || bit12).
 * Tier 1: retired/terminal (MR_CANCELLED|MR_AMBIGUOUS|MR_SOURCE_LOST = 0xe00).
 * Tier 2: completed fallback (MR_FINISH_RETURNED = bit12).
 * Strictly FIFO by minimum 64-bit cookie ([entry+0x20]); reuses 0x511114
 * (memset + populate + unlock) without incrementing `used` past 16.
 * ========================================================================= */
.global og_mpr_hook_mr_alloc
.hidden og_mpr_hook_mr_alloc
.type og_mpr_hook_mr_alloc, %function
og_mpr_hook_mr_alloc:
    cmp  w24, #16
    b.eq .L_mr_full
    b    mr_alloc_normal
.L_mr_full:
    adrp x10, mr_entries_sym
    add  x10, x10, :lo12:mr_entries_sym
    mov  w11, #0
    mov  w14, #16                 /* tier1 best slot */
    mov  x15, #-1                 /* tier1 min cookie */
    mov  w16, #16                 /* tier2 best slot */
    mov  x17, #-1                 /* tier2 min cookie */
.L_mr_scan:
    ldr  w12, [x10, #0x44]        /* flags */
    tbz  w12, #0, .L_mr_next      /* require MR_API_RETURNED */
    tbz  w12, #4, .L_mr_work_ok   /* if MR_WORK_STARTED, require MR_WORK_RETURNED */
    tbz  w12, #5, .L_mr_next
.L_mr_work_ok:
    tbz  w12, #6, .L_mr_fin_ok    /* if MR_FINISH_STARTED, require MR_FINISH_RETURNED */
    tbz  w12, #12, .L_mr_next
.L_mr_fin_ok:
    ldr  x13, [x10, #0x20]        /* cookie */
    tst  w12, #0x0e00             /* MR_CANCELLED | MR_AMBIGUOUS | MR_SOURCE_LOST */
    b.eq .L_mr_tier2
    cmp  w14, #16
    b.eq .L_mr_t1_take
    cmp  x13, x15
    b.hs .L_mr_next
.L_mr_t1_take:
    mov  w14, w11
    mov  x15, x13
    b    .L_mr_next
.L_mr_tier2:
    tbz  w12, #12, .L_mr_next     /* require MR_FINISH_RETURNED */
    cmp  w16, #16
    b.eq .L_mr_t2_take
    cmp  x13, x17
    b.hs .L_mr_next
.L_mr_t2_take:
    mov  w16, w11
    mov  x17, x13
.L_mr_next:
    add  x10, x10, #0xd8
    add  w11, w11, #1
    cmp  w11, #16
    b.ne .L_mr_scan

    cmp  w14, #16
    b.ne .L_mr_have_slot
    cmp  w16, #16
    b.eq .L_mr_drop
    mov  w14, w16
.L_mr_have_slot:
    adrp x26, mr_state_base
    add  x26, x26, :lo12:mr_state_base
    ldr  x27, [x26, #0xd90]       /* next_cookie */
    cmn  x27, #1
    b.eq .L_mr_drop
    mov  w24, w14
    mov  w8, #0xd8
    adrp x9, mr_entries_sym
    add  x9, x9, :lo12:mr_entries_sym
    umaddl x22, w24, w8, x9
    mov  x0, x22
    mov  w1, wzr
    mov  w2, #0xd8
    b    mr_alloc_zero_and_init
.L_mr_drop:
    b    mr_alloc_drop
.size og_mpr_hook_mr_alloc, .-og_mpr_hook_mr_alloc

/* =========================================================================
 * Path C (H22): Remap CaptureGammaEquation inside xavcsMovieMeta::SetFirstMetaForNRT
 * (@ 0x107f64, replacing `uxtb w0, w23` right before table lookup 0x2d5888 / 0x2d5a88).
 *
 * Live at 0x107f64: x1 = adrp(0x2d5000) [MUST PRESERVE], w23 = mcif_gamma,
 *                   x19..x26, x29, x30. Clobbers only dead w0, x9, x10, x11.
 * Behavior:
 *   - ONLY when incoming mcif_gamma == 0x53 (S-Log3) AND log_profile_mode in {1..5}:
 *       mode 1 (ARRI LogC3)       -> w0 = 0x30 (RDD18 0x0041 user1, XML 0x17 "user1")
 *       mode 2 (RED Log3G10)      -> w0 = 0x31 (RDD18 0x0042 user2, XML 0x18 "user2")
 *       mode 3 (Panasonic V-Log)  -> w0 = 0x32 (RDD18 0x0043 user3, XML 0x19 "user3")
 *       mode 4 (FUJIFILM F-Log2)  -> w0 = 0x33 (RDD18 0x0044 user4, XML 0x1a "user4")
 *       mode 5 (FUJIFILM F-Log2C) -> w0 = 0x34 (RDD18 0x0045 user5, XML 0x1b "user5")
 *   - mode == 0 or mcif_gamma != 0x53: 100% stock pass-through.
 * ========================================================================= */
.global og_mpr_hook_nrt_gamma
.hidden og_mpr_hook_nrt_gamma
.type og_mpr_hook_nrt_gamma, %function
og_mpr_hook_nrt_gamma:
    uxtb w0, w23
    cmp  w0, #0x53
    b.ne .L_nrt_gamma_done
    adrp x9, og_mpr_state
    add  x9, x9, :lo12:og_mpr_state
    add  x10, x9, #0x20
    ldar w11, [x10]
    sub  w10, w11, #1
    cmp  w10, #4
    b.hi .L_nrt_gamma_done
    add  w0, w10, #0x30           /* mode 1..5 -> mcif 0x30..0x34 (user1..user5) */
    ldr  w11, [x9, #0x24]
    add  w11, w11, #1
    str  w11, [x9, #0x24]
.L_nrt_gamma_done:
    b    nrt_gamma_ret
.size og_mpr_hook_nrt_gamma, .-og_mpr_hook_nrt_gamma

/* =========================================================================
 * Path C (H23): Remap per-frame RTMD KLV tag 0x3210 (CaptureGammaEquation SMPTE UL)
 * inside mpr::KlvConverter::ExecuteSerialize_Camera (@ 0x19df24, replacing
 * `bl #0x198be8` right after `add x0, x20, #0x238`).
 *
 * Keeps RTMD `rtmd` track 100% consistent with NRT XML + SIDB so Album Playback
 * (`XavcsMovieReader::GetMetadata @ 0x10ea4c`) reads 0x0041..0x0045 (user1..user5).
 * Never mutates caller's McIf::MetaInfo; redirects x0 to const RX byte via PC-relative ADR
 * and tail-branches to klv_gamma_ul_conv (0x198be8) preserving x1, x2, x30.
 * ========================================================================= */
.global og_mpr_hook_klv_gamma
.hidden og_mpr_hook_klv_gamma
.type og_mpr_hook_klv_gamma, %function
og_mpr_hook_klv_gamma:
    ldrb w9, [x0]
    cmp  w9, #0x53
    b.ne .L_klv_gamma_pass
    adrp x9, og_mpr_state
    add  x9, x9, :lo12:og_mpr_state
    add  x10, x9, #0x20
    ldar w11, [x10]
    sub  w10, w11, #1
    cmp  w10, #4
    b.hi .L_klv_gamma_pass
    adr  x0, .L_mcif_user_tbl
    add  x0, x0, w10, uxtw        /* mode 1..5 -> 0x30..0x34 -> UL ...0401..0405 (user1..user5) */
    ldr  w11, [x9, #0x28]
    add  w11, w11, #1
    str  w11, [x9, #0x28]
.L_klv_gamma_pass:
    b    klv_gamma_ul_conv
.balign 4
.L_mcif_user_tbl:
    .byte 0x30, 0x31, 0x32, 0x33, 0x34, 0x00, 0x00, 0x00
.size og_mpr_hook_klv_gamma, .-og_mpr_hook_klv_gamma

/* =========================================================================
 * (H24): hevc_level_chk @ 0x2228b0 (replaces `mov w2, #0x10e0`)
 *   Inputs: w0 = height ([x1, #0x28]), x1 = param struct ([x1, #0x20] = fps_fixed)
 *   - h == 0x700 (1792, 3.2K 100p): jump to stock 4K fps switch (0x222924 -> 100p=0x9c L5.2)
 *   - h in {0x900 (2304), 0xa00 (2560)}: 50p->0x99 (L5.1), >50p->0x9c (L5.2), <50p->0x96 (L5.0)
 *   - All else (incl. stock 8K 0x10e0): execute stock `mov w2, #0x10e0; b 0x2228b4`.
 * ========================================================================= */
.global og_mpr_hook_hevc_level
.hidden og_mpr_hook_hevc_level
.type og_mpr_hook_hevc_level, %function
og_mpr_hook_hevc_level:
    cmp  w0, #0x700
    b.eq .L_hlvl_4k
    cmp  w0, #0x900
    b.eq .L_hlvl_og
    cmp  w0, #0xa00
    b.eq .L_hlvl_og
    mov  w2, #0x10e0
    b    hevc_level_stock_ret
.L_hlvl_4k:
    b    hevc_level_4k_switch
.L_hlvl_og:
    ldr  w0, [x1, #0x20]
    cmp  w0, #0x320, lsl #12
    b.eq .L_hlvl_51
    b.hi .L_hlvl_52
    b    hevc_level_50_ret
.L_hlvl_51:
    b    hevc_level_51_ret
.L_hlvl_52:
    b    hevc_level_52_ret
.size og_mpr_hook_hevc_level, .-og_mpr_hook_hevc_level

/* =========================================================================
 * (H25): NRT XML VideoLayout dimensions @ 0x1181d8 (replaces `strh w0, [x19, #0x3e]`)
 *   BL hook: writes stock height first, then for HEVC VideoParamComb [x20, #0x120] in {5, 7}:
 *     - mode == 9  (3.2K 100p): stores 3200x1792 (0x07000c80) at [x19, #0x3c]
 *     - mode == 10 (S35 4K 3:2): stores 3840x2560 (0x0a000f00) at [x19, #0x3c] and
 *                                aspect enum 3 ("3:2" via 0x2ddacc) at [x19, #0x28]
 * ========================================================================= */
.global og_mpr_hook_nrt_layout
.hidden og_mpr_hook_nrt_layout
.type og_mpr_hook_nrt_layout, %function
og_mpr_hook_nrt_layout:
    strh w0, [x19, #0x3e]
    adrp x9, og_mpr_state
    add  x9, x9, :lo12:og_mpr_state
    ldar w10, [x9]
    cmp  w10, #9
    b.eq .L_nrt_lay_chk_comb
    cmp  w10, #10
    b.ne .L_nrt_lay_done
.L_nrt_lay_chk_comb:
    ldr  w9, [x20, #0x120]
    cmp  w9, #5
    b.eq .L_nrt_lay_apply
    cmp  w9, #7
    b.ne .L_nrt_lay_done
.L_nrt_lay_apply:
    cmp  w10, #10
    b.eq .L_nrt_lay_s35
    mov  w10, #0x0c80
    movk w10, #0x0700, lsl #16
    str  w10, [x19, #0x3c]
    ret
.L_nrt_lay_s35:
    mov  w10, #0x0f00
    movk w10, #0x0a00, lsl #16
    str  w10, [x19, #0x3c]
    mov  w10, #3
    str  w10, [x19, #0x28]
.L_nrt_lay_done:
    ret
.size og_mpr_hook_nrt_layout, .-og_mpr_hook_nrt_layout

/* =========================================================================
 * (H26): CompareResolution 4K branch @ 0x182f30 (replaces `cmp w1, #0x870`)
 *   Accepts 3200x1792 (0xc80 x 0x700), 3456x2304 (0xd80 x 0x900), 3840x2560 (0xf00 x 0xa00)
 *   in addition to stock 3840x2160 (0xf00 x 0x870).
 * ========================================================================= */
.global og_mpr_hook_cmp_res_4k
.hidden og_mpr_hook_cmp_res_4k
.type og_mpr_hook_cmp_res_4k, %function
og_mpr_hook_cmp_res_4k:
    mov  w0, #0x0c80
    cmp  w1, #0x700
    b.eq .L_cres_chk
    mov  w0, #0x0d80
    cmp  w1, #0x900
    b.eq .L_cres_chk
    mov  w0, #0x0f00
    cmp  w1, #0xa00
    b.eq .L_cres_chk
    cmp  w1, #0x870
    b    cmp_res_4k_ret
.L_cres_chk:
    cmp  w3, w0
    cset w0, eq
    ret
.size og_mpr_hook_cmp_res_4k, .-og_mpr_hook_cmp_res_4k

/* =========================================================================
 * (H27): libXavcMp4 packed resolution check @ 0x224f98 (replaces `mov w1, #0x1e00`)
 *   Accepts packed 0x07000c80 (3200x1792), 0x09000d80 (3456x2304), 0x0a000f00 (3840x2560)
 *   -> b 0x224f78; else stock 8K check at 0x224f9c.
 * ========================================================================= */
.global og_mpr_hook_mp4_packed
.hidden og_mpr_hook_mp4_packed
.type og_mpr_hook_mp4_packed, %function
og_mpr_hook_mp4_packed:
    mov  w1, #0x0c80
    movk w1, #0x0700, lsl #16
    cmp  w0, w1
    b.eq .L_pk_hit
    mov  w1, #0x0d80
    movk w1, #0x0900, lsl #16
    cmp  w0, w1
    b.eq .L_pk_hit
    mov  w1, #0x0f00
    movk w1, #0x0a00, lsl #16
    cmp  w0, w1
    b.eq .L_pk_hit
    mov  w1, #0x1e00
    b    mp4_packed_stock_ret
.L_pk_hit:
    b    mp4_packed_hit_ret
.size og_mpr_hook_mp4_packed, .-og_mpr_hook_mp4_packed

/* =========================================================================
 * (H28/H29): HEVC VideoCodecType key width/height @ 0x245860 & 0x245888
 *   Allows 3200x1792 (0xc80 x 0x700), 3456x2304 (0xd80 x 0x900), 3840x2560 (0xf00 x 0xa00)
 *   to map cleanly to 4K HEVC codec key in NRT/playback without returning -1 (INVALID).
 * ========================================================================= */
.global og_mpr_hook_pb_key_w
.hidden og_mpr_hook_pb_key_w
.type og_mpr_hook_pb_key_w, %function
og_mpr_hook_pb_key_w:
    cmp  w0, #0x0c80
    b.eq .L_pkw_4k
    cmp  w0, #0x0d80
    b.eq .L_pkw_4k
    mov  w1, #0x1e00
    b    pb_key_w_stock_ret
.L_pkw_4k:
    b    pb_key_w_4k_ret
.size og_mpr_hook_pb_key_w, .-og_mpr_hook_pb_key_w

.global og_mpr_hook_pb_key_h
.hidden og_mpr_hook_pb_key_h
.type og_mpr_hook_pb_key_h, %function
og_mpr_hook_pb_key_h:
    cmp  w1, #0x0700
    b.eq .L_pkh_4k
    cmp  w1, #0x0900
    b.eq .L_pkh_4k
    cmp  w1, #0x0a00
    b.eq .L_pkh_4k
    mov  w2, #0x10e0
    b    pb_key_h_stock_ret
.L_pkh_4k:
    b    pb_key_h_4k_ret
.size og_mpr_hook_pb_key_h, .-og_mpr_hook_pb_key_h

.section .note.GNU-stack,"",%progbits
