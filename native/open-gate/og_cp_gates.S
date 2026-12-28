/*
 * Cold-boot safe permanent-RX gates + compact u16 dispatch table in true .rodata
 * dead padding 0x00ba33e0..0x00ba35f0 (528 B, AP=7 XN=0, ZERO touches to CP .data!)
 * + hot Thumb-2 stubs in boot-mapped RX cave 0x0010a000..0x0010d000 (strictly above
 * ARM cold-reset stack 0x00108000..0x0010a000!).
 *
 * Every CP hook branches to its 6-byte gate in .og_cp_gates, which dispatches via
 * og_ready_dispatch checking *(u32*)0x00117f10 == 1 && *(u32*)0x01565ef0 == 1.
 * When NOT ready, it runs the exact stock cold fallback without touching 0x10a000..0x10d000.
 */
    .syntax unified
    .thumb
    .cpu cortex-a9

/* =========================================================================
 * Section 1: Permanent-RX compact gates + u16 dispatch table in 0x00ba33e0..0x00ba35f0
 * ========================================================================= */
    .section .og_cp_gates, "ax", %progbits
    .p2align 2
    .global og_gates_base
og_gates_base:

/* Shared ready dispatcher:
 * Input: ip = byte offset (idx * 4) into og_gate_dispatch_tbl ({u16 cold_off, u16 hot_off}).
 * Preserves ALL registers r0-r11, sp, lr, and APSR flags!
 */
    .thumb_func
og_ready_dispatch:
    push    {r0, r1, r2, r3}
    mrs     r2, apsr
    adr     r3, og_gate_dispatch_tbl
    add     r3, r3, ip
    ldr     r0, .Lready_flag_a
    ldr     r1, [r0]
    cmp     r1, #1
    bne     .Lnot_ready
    ldr     r0, .Lready_flag_b
    ldr     r1, [r0]
    cmp     r1, #1
    bne     .Lnot_ready
    ldrh    r0, [r3, #2]
    ldr     r1, .Lhot_base_thumb
    b       .Ljump
.Lnot_ready:
    ldrh    r0, [r3, #0]
    ldr     r1, .Lcold_base_thumb
.Ljump:
    add     r0, r0, r1
    mov     ip, r0
    msr     apsr_nzcvq, r2
    pop     {r0, r1, r2, r3}
    bx      ip

    .p2align 2
.Lready_flag_a:
    .word   0x00117f10
.Lready_flag_b:
    .word   0x01565ef0
.Lcold_base_thumb:
    .word   0x00ba33e1      /* .Lcold_* labels are even; +1 sets Thumb bit 0 */
.Lhot_base_thumb:
    .word   0x0010a000      /* og_hot_* are .thumb_func (already odd / bit 0 = 1!) */

/* Compact 88-byte dispatch table: 22 x {u16 (cold - 0xba33e0), u16 (hot - 0x10a000)}
 * Stored right inside permanent-RX .rodata 0x00ba33e0..0x00ba35f0 (0 bytes in .data!).
 */
    .p2align 2
    .global og_gate_dispatch_tbl
og_gate_dispatch_tbl:
    .hword  (.Lcold_cmd4000_main - og_gates_base), (og_hot_cmd4000_main - og_hot_base)
    .hword  (.Lcold_cmd4000_pre  - og_gates_base), (og_hot_cmd4000_pre  - og_hot_base)
    .hword  (.Lcold_sgc_880l     - og_gates_base), (og_hot_sgc_880l     - og_hot_base)
    .hword  (.Lcold_sgc_880r     - og_gates_base), (og_hot_sgc_880r     - og_hot_base)
    .hword  (.Lcold_sgc_8c0l     - og_gates_base), (og_hot_sgc_8c0l     - og_hot_base)
    .hword  (.Lcold_sgc_8c0r     - og_gates_base), (og_hot_sgc_8c0r     - og_hot_base)
    .hword  (.Lcold_s0_a         - og_gates_base), (og_hot_s0_a         - og_hot_base)
    .hword  (.Lcold_s0_b         - og_gates_base), (og_hot_s0_b         - og_hot_base)
    .hword  (.Lcold_s4_a         - og_gates_base), (og_hot_s4_a         - og_hot_base)
    .hword  (.Lcold_s4_b         - og_gates_base), (og_hot_s4_b         - og_hot_base)
    .hword  (.Lcold_drec_get1    - og_gates_base), (og_hot_drec_get1    - og_hot_base)
    .hword  (.Lcold_drec_get2    - og_gates_base), (og_hot_drec_get2    - og_hot_base)
    .hword  (.Lcold_drec_build   - og_gates_base), (og_hot_drec_build   - og_hot_base)
    .hword  (.Lcold_vdf_fit      - og_gates_base), (og_hot_vdf_fit      - og_hot_base)
    .hword  (.Lcold_af0          - og_gates_base), (og_hot_af0          - og_hot_base)
    .hword  (.Lcold_af1          - og_gates_base), (og_hot_af1          - og_hot_base)
    .hword  (.Lcold_af2          - og_gates_base), (og_hot_af2          - og_hot_base)
    .hword  (.Lcold_split        - og_gates_base), (og_hot_split        - og_hot_base)
    .hword  (.Lcold_memid        - og_gates_base), (og_hot_memid        - og_hot_base)
    .hword  (.Lcold_outwh        - og_gates_base), (og_hot_outwh        - og_hot_base)
    .hword  (.Lcold_lut_pre      - og_gates_base), (og_hot_lut_pre      - og_hot_base)
    .hword  (.Lcold_lut_dedup    - og_gates_base), (og_hot_lut_dedup    - og_hot_base)

/* Macro: 6-byte permanent-RX gate entry (mov.w ip, #(idx*4); b og_ready_dispatch) */
.macro OG_GATE_ENT name, idx
    .global \name
    .thumb_func
\name:
    mov.w   ip, #(\idx * 4)
    b       og_ready_dispatch
.endm

/* ---- 20 gate entries (19 x 6 B + s4_a 10 B = 124 B) ---- */
OG_GATE_ENT og_gate_cmd4000_main, 0
OG_GATE_ENT og_gate_cmd4000_pre,  1
OG_GATE_ENT og_gate_sgc_880l,     2
OG_GATE_ENT og_gate_sgc_880r,     3
OG_GATE_ENT og_gate_sgc_8c0l,     4
OG_GATE_ENT og_gate_sgc_8c0r,     5
OG_GATE_ENT og_gate_s0_a,         6
OG_GATE_ENT og_gate_s0_b,         7

/* s4_a (0x86fc0a): ip is live on entry (0x12b9bb4), r2 is dead -> load r2 first! */
    .global og_gate_s4_a
    .thumb_func
og_gate_s4_a:
    ldr.w   r2, [ip, #0x18]
    mov.w   ip, #(8 * 4)
    b       og_ready_dispatch

OG_GATE_ENT og_gate_s4_b,         9
OG_GATE_ENT og_gate_drec_get1,   10
OG_GATE_ENT og_gate_drec_get2,   11
OG_GATE_ENT og_gate_drec_build,  12
OG_GATE_ENT og_gate_vdf_fit,     13
OG_GATE_ENT og_gate_af0,         14
OG_GATE_ENT og_gate_af1,         15
OG_GATE_ENT og_gate_af2,         16
OG_GATE_ENT og_gate_split,       17
OG_GATE_ENT og_gate_memid,       18
OG_GATE_ENT og_gate_outwh,       19
OG_GATE_ENT og_gate_lut_pre,     20
OG_GATE_ENT og_gate_lut_dedup,   21

/* ---- 22 compact cold fallbacks ---- */
.Lcold_cmd4000_main:
    push    {r4, r5, r6, r7, lr}
    add     r7, sp, #0xc
    b.w     cp_ret_3042ec

.Lcold_cmd4000_pre:
    push    {r4, r5, r6, r7, lr}
    add     r7, sp, #0xc
    b.w     cp_ret_30c418

.Lcold_sgc_880l:
    movw    r0, #0x5ec8
    movt    r0, #0x00bf
    bx      lr

.Lcold_sgc_880r:
    movw    r0, #0x6a80
    movt    r0, #0x00bf
    bx      lr

.Lcold_sgc_8c0l:
    movw    r0, #0x7638
    movt    r0, #0x00bf
    bx      lr

.Lcold_sgc_8c0r:
    movw    r0, #0x81f0
    movt    r0, #0x00bf
    bx      lr

.Lcold_s0_a:
    movw    r2, #0x401c
    movt    r2, #0x00fb
    ldr.w   r1, [r2, r1, lsl #2]
    b.w     cp_ret_89aa9e

.Lcold_s0_b:
    movw    r2, #0x401c
    movt    r2, #0x00fb
    ldr.w   r3, [r2, r0, lsl #2]
    ldrb    r0, [r1]
    ldr.w   r1, [r2, r0, lsl #2]
    b.w     cp_ret_89ace0

.Lcold_s4_a:
    b.w     cp_ret_86fc0e

.Lcold_s4_b:
    ldr     r0, [r0, #0x18]
    add.w   r1, r1, r1, lsl #1
    b.w     cp_ret_871554

.Lcold_drec_get1:
    mov     r3, r0
    movs    r0, #0
    b.w     cp_ret_89b006

.Lcold_drec_get2:
    mov     r3, r0
    movw    r0, #0x95d8
    b.w     cp_ret_89b020

.Lcold_drec_build:
    push    {r4, r5, r6, r7, lr}
    add     r7, sp, #0xc
    b.w     cp_ret_348ea8

.Lcold_vdf_fit:
    mov     r2, r0
    cmp     r2, r1
    b.w     cp_ret_1e4b7c

.Lcold_af0:
    movw    r2, #0xb560
    movt    r2, #0x00d7
    add.w   r0, r0, r0, lsl #2
    b.w     cp_ret_128564

.Lcold_af1:
    movw    r2, #0xb5d8
    movt    r2, #0x00d7
    orr.w   r1, r1, r1, lsl #2
    b.w     cp_ret_128e34

.Lcold_af2:
    movw    r2, #0xb650
    movt    r2, #0x00d7
    add.w   r1, r5, r5, lsl #2
    b.w     cp_ret_129956

.Lcold_split:
    movw    r2, #0xc9a8
    movt    r2, #0x0143
    ldrb    r2, [r2, #0x10]
    b.w     cp_ret_430dac

.Lcold_memid:
    ldr.w   r1, [r0, #0x8c]
    b.w     cp_ret_43188c

.Lcold_outwh:
    ldr.w   r0, [r0, #0x88]
    b.w     cp_ret_4456b8

.Lcold_lut_pre:
    b.w     cp_fn_6db656

.Lcold_lut_dedup:
    b.w     cp_fn_6db6ea


/* =========================================================================
 * Section 2: Hot entry stubs in RX cave 0x0010a000..0x0010d000 (.og_cp_entry)
 * ========================================================================= */
    .section .og_cp_entry, "ax", %progbits
    .p2align 2
    .global og_hot_base
og_hot_base:

/* ---- 1a. CMD 0x4000 main handler ---- */
    .global og_hot_cmd4000_main
    .thumb_func
og_hot_cmd4000_main:
    push    {r0, r1, r2, r3, ip, lr}
    bl      og_cp_is_ogcp_req
    cbz     r0, .Lcmd4000_main_stock
    ldr     r0, [sp, #0]
    bl      og_cp_handle_cmd4000
.Lret_pop16:
    add     sp, sp, #16
    pop     {ip, pc}
.Lcmd4000_main_stock:
    pop     {r0, r1, r2, r3, ip, lr}
    push    {r4, r5, r6, r7, lr}
    add     r7, sp, #0xc
    b.w     cp_ret_3042ec

/* ---- 1b. CMD 0x4000 pre-check handler (0x30c414) ---- */
    .global og_hot_cmd4000_pre
    .thumb_func
og_hot_cmd4000_pre:
    push    {r0, r1, r2, r3, ip, lr}
    bl      og_cp_is_ogcp_req
    cbz     r0, .Lcmd4000_pre_stock
    movs    r0, #0
    b       .Lret_pop16
.Lcmd4000_pre_stock:
    pop     {r0, r1, r2, r3, ip, lr}
    push    {r4, r5, r6, r7, lr}
    add     r7, sp, #0xc
    b.w     cp_ret_30c418

/* ---- 2a..2d. SGC 0x880/0x8c0 L/R (stock_ptr = 0xbf5ec8 + slot*3000 computed in C) ---- */
    .global og_hot_sgc_880l
    .thumb_func
og_hot_sgc_880l:
    movs    r0, #0
    b       .Lsgc_common

    .global og_hot_sgc_880r
    .thumb_func
og_hot_sgc_880r:
    movs    r0, #1
    b       .Lsgc_common

    .global og_hot_sgc_8c0l
    .thumb_func
og_hot_sgc_8c0l:
    movs    r0, #2
    b       .Lsgc_common

    .global og_hot_sgc_8c0r
    .thumb_func
og_hot_sgc_8c0r:
    movs    r0, #3
.Lsgc_common:
    push    {r1, r2, r3, lr}
    bl      og_cp_select_sgc
    pop     {r1, r2, r3, pc}

/* ---- 3a. S0 regmat site A (0x89aa92) ---- */
    .global og_hot_s0_a
    .thumb_func
og_hot_s0_a:
    push    {r0, r3, ip, lr}
    mov     r0, r1
    bl      og_cp_s0_lookup
    mov     r1, r0
    pop     {r0, r3, ip, lr}
    b.w     cp_ret_89aa9e

/* ---- 3b. S0 regmat site B (0x89acce) ---- */
    .global og_hot_s0_b
    .thumb_func
og_hot_s0_b:
    push    {r4, r5, ip, lr}
    mov     r4, r0
    ldrb    r5, [r1]
    mov     r0, r4
    bl      og_cp_s0_lookup
    mov     r4, r0
    mov     r0, r5
    bl      og_cp_s0_lookup
    mov     r1, r0
    mov     r3, r4
    pop     {r4, r5, ip, lr}
    b.w     cp_ret_89ace0

/* ---- 4a. S4 table site A (0x86fc0a): r2 already loaded with [ip, #0x18] by og_gate_s4_a! ---- */
    .global og_hot_s4_a
    .thumb_func
og_hot_s4_a:
    push    {r0, r1, r3, r4, ip, lr}
    mov     r0, r2
    bl      og_cp_select_s4
    mov     r2, r0
    pop     {r0, r1, r3, r4, ip, lr}
    b.w     cp_ret_86fc0e

/* ---- 4b. S4 table site B (0x87154e) ---- */
    .global og_hot_s4_b
    .thumb_func
og_hot_s4_b:
    push    {r1, r2, r3, r4, ip, lr}
    ldr     r0, [r0, #0x18]
    bl      og_cp_select_s4
    pop     {r1, r2, r3, r4, ip, lr}
    add.w   r1, r1, r1, lsl #1
    b.w     cp_ret_871554

/* ---- 5a. CP_DRIVE_RECORD getter 1 (0x89b002) ---- */
    .global og_hot_drec_get1
    .thumb_func
og_hot_drec_get1:
    push    {r4, lr}
    movs    r3, #0
    b       .Ldrec_get_go

/* ---- 5b. CP_DRIVE_RECORD getter 2 (0x89b01a) ---- */
    .global og_hot_drec_get2
    .thumb_func
og_hot_drec_get2:
    push    {r4, lr}
    movw    r3, #0x95d8
    movt    r3, #0x00c9
.Ldrec_get_go:
    bl      og_cp_drec_get
    pop     {r4, pc}

/* ---- 5c. CP_DRIVE_RECORD runtime builder (0x348ea4) ---- */
    .global og_hot_drec_build
    .thumb_func
og_hot_drec_build:
    push    {r4, r5, r6, lr}
    ldr     r4, [sp, #16]   /* out_rec */
    ldr     r5, [sp, #20]   /* arg5 */
    sub     sp, sp, #8
    str     r4, [sp, #0]
    str     r5, [sp, #4]
    bl      og_cp_drec_build
    add     sp, sp, #8
    pop     {r4, r5, r6, pc}

    .global og_stock_348ea4
    .thumb_func
og_stock_348ea4:
    push    {r4, r5, r6, r7, lr}
    add     r7, sp, #0xc
    b.w     cp_ret_348ea8

/* ---- 6. VDF fit (0x1e4b78): Main 7.16 maps picture 2 (16:9) -> 1 (3:2) at entry for ALL panels (LCD=0, EVF=3, HDMI=2)! ---- */
    .global og_hot_vdf_fit
    .thumb_func
og_hot_vdf_fit:
    cmp     r1, #2
    bne     .Lvdf_stock
    push    {r0, r1, r2, r3, ip, lr}
    bl      og_cp_movie_is_og_32
    cmp     r0, #0
    pop     {r0, r1, r2, r3, ip, lr}
    it      ne
    movne   r1, #1
.Lvdf_stock:
    mov     r2, r0
    cmp     r2, r1
    b.w     cp_ret_1e4b7c

/* ---- 7a/7b/7c. AF/Tracking LCD rects (stock_ptr = 0xd7b560 + which*120 computed in C) ---- */
    .global og_hot_af0
    .thumb_func
og_hot_af0:
    push    {r0, r1, r3, r4, ip, lr}
    movs    r0, #0
    bl      og_cp_select_lcdfill
    mov     r2, r0
    pop     {r0, r1, r3, r4, ip, lr}
    add.w   r0, r0, r0, lsl #2
    b.w     cp_ret_128564

    .global og_hot_af1
    .thumb_func
og_hot_af1:
    push    {r0, r1, r3, r4, ip, lr}
    movs    r0, #1
    bl      og_cp_select_lcdfill
    mov     r2, r0
    pop     {r0, r1, r3, r4, ip, lr}
    orr.w   r1, r1, r1, lsl #2
    b.w     cp_ret_128e34

    .global og_hot_af2
    .thumb_func
og_hot_af2:
    push    {r0, r1, r3, r4, ip, lr}
    movs    r0, #2
    bl      og_cp_select_lcdfill
    mov     r2, r0
    pop     {r0, r1, r3, r4, ip, lr}
    add.w   r1, r5, r5, lsl #2
    b.w     cp_ret_129956

/* ---- 8. Split rule (0x430da2) ---- */
    .global og_hot_split
    .thumb_func
og_hot_split:
    push    {r0, r1, r3, r4, ip, lr}
    mov     r0, r5
    bl      og_cp_split_override
    mov     r2, r0
    pop     {r0, r1, r3, r4, ip, lr}
    b.w     cp_ret_430dac

/* ---- 9. Size class 3 memid (0x431888) + rec/pin WH (0x431890 -> [sl+0x45c/0x45e]) ---- */
    .global og_hot_memid
    .thumb_func
og_hot_memid:
    push    {r0, r2, r3, r4, ip, lr}
    bl      og_cp_memid_sc3
    mov     r4, r0
    str.w   r4, [sl, #0x178]
    ldr     r0, [sp, #0]
    bl      og_cp_recwh_sc3
    cbnz    r0, 1f
    mov     r1, r4
    pop     {r0, r2, r3, r4, ip, lr}
    b.w     cp_ret_431890
1:
    mov     r1, r4
    add     sp, sp, #4
    pop     {r2, r3, r4, ip, lr}
    b.w     cp_ret_4319f2

/* ---- 10. Size class 3 output WH (0x4456b4) ---- */
    .global og_hot_outwh
    .thumb_func
og_hot_outwh:
    push    {r1, r2, r3, r4, ip, lr}
    bl      og_cp_outwh_sc3
    pop     {r1, r2, r3, r4, ip, lr}
    b.w     cp_ret_4456b8

/* ---- 10b. R356 0x44b8e0 hot slot wrapper (0x446d7c):
 *   policy 0 (FF / Legacy OG / Still / stock): run R356 0x110180 untouched
 *   policy 1 (ALL 3.5K Movie 3..6, 1-stripe): bypass R356 0x110180 directly to stock 0x446d7c ---- */
    .global og_hot_wrap_446d7c
    .thumb_func
og_hot_wrap_446d7c:
    push    {r0, r1, r2, r3, ip, lr}
    mrs     ip, apsr
    push    {ip, lr}
    bl      og_cp_446d7c_policy
    pop     {ip, lr}
    msr     apsr_nzcvq, ip
    cbnz    r0, 1f
    pop     {r0, r1, r2, r3, ip, lr}
    b.w     cp_fn_110180
1:  pop     {r0, r1, r2, r3, ip, lr}
    b.w     cp_fn_446d7c

/* ---- 10c. R356 0xba5ba8 hot slot wrapper (0x464ce8): 3.5K OG 2-stripe 3520 align WITHOUT R356 0x113214 16:9 crop! ---- */
    .global og_hot_wrap_464ce8
    .thumb_func
og_hot_wrap_464ce8:
    push    {r0, r1, r2, r3, ip, lr}
    mrs     ip, apsr
    push    {ip, lr}
    mov     r1, lr
    bl      og_cp_patch_35k_og_2stripe
    pop     {ip, lr}
    msr     apsr_nzcvq, ip
    cbnz    r0, 1f
    pop     {r0, r1, r2, r3, ip, lr}
    b.w     cp_fn_113b48
1:  pop     {r0, r1, r2, r3, ip, lr}
    b.w     cp_fn_464ce8

/* ---- 11. Live View 0x5002 sensor mode (0x43029c, replaces mov r0, r8 ; bl 0x44b8d8) ----
 * Tail-branch to cp_fn_44b8d8 with exact stock LR = 0x004302a3 so R356 0x00110bfc &
 * 0x001102f6 recognize Live View family28 (4K FF -> 0x5002, 3.5K -> 0xa1c506) and return to 0x4302a2! */
    .global og_hot_lv_mode
    .thumb_func
og_hot_lv_mode:
    push    {r0, r2, r3, r4, ip, lr}
    mov     r0, r1
    mov     r1, r6
    bl      og_cp_lv_sensor_mode
    mov     r1, r0
    pop     {r0, r2, r3, r4, ip, lr}
    mov     r0, r8
    movw    lr, #0x02a3
    movt    lr, #0x0043
    b.w     cp_fn_44b8d8

/* ---- 12. Recording 24p 0x5002 sensor mode (0x430a30) ---- */
    .global og_hot_rec24_mode
    .thumb_func
og_hot_rec24_mode:
    push    {r0, r1, r2, r3, ip, lr}
    mov     r0, r2
    movs    r1, #1
    mov     r2, r6
    bl      og_cp_rec_sensor_mode
    cbz     r0, .Lrec24_stock
    b       .Lret_pop20
.Lrec24_stock:
    pop     {r0, r1, r2, r3, ip, lr}
    push    {r4, r5, r6, r7, lr}
    add     r7, sp, #0xc
    b.w     cp_ret_430a34

/* ---- 13. Recording 30p/25p 0x5002 sensor mode (0x430b64) ---- */
    .global og_hot_rec30_mode
    .thumb_func
og_hot_rec30_mode:
    push    {r0, r1, r2, r3, ip, lr}
    mov     r0, r2
    movs    r1, #0
    mov     r2, r6
    bl      og_cp_rec_sensor_mode
    cbz     r0, .Lrec30_stock
    b       .Lret_pop20
.Lrec30_stock:
    pop     {r0, r1, r2, r3, ip, lr}
    push    {r4, r5, r6, r7, lr}
    add     r7, sp, #0xc
    b.w     cp_ret_430b68

/* ---- 14. Recording 60p/50p 0x5002 sensor mode (0xa1c7d0) ---- */
/* Main 7.17: 0x4303be (cases 7 & 8 60p/50p) calls R356 gate 0xba5c60 -> 0x112f12 -> 0x110bfc,
 * which clobbers r6 with 0x004302a2 at 0x110c52 before calling 0x110cce: bl 0xa1c7d0 (lr=0x00110cd3).
 * Caller's original r6 (out_bank = CP_NEW_BANK_ADDR or stack preview) is saved at [r4, #8]
 * (after 0x110ccc: ldm r4!, {r0..r3}). Restore it when lr == 0x00110cd3 so 24p -> 60p/50p
 * stages pending_24p=1 and triggers a clean full Sensor/TG/STP/FACE restart! */
    .global og_hot_rec60_mode
    .thumb_func
og_hot_rec60_mode:
    push    {r0, r1, r2, r3, ip, lr}
    mov     r0, r2
    movs    r1, #0
    mov     r2, r6
    movw    r3, #0x0cd3
    movt    r3, #0x0011
    cmp     lr, r3
    it      eq
    ldreq   r2, [r4, #8]
    bl      og_cp_rec_sensor_mode
    cbz     r0, .Lrec60_stock
    b       .Lret_pop20
.Lrec60_stock:
    pop     {r0, r1, r2, r3, ip, lr}
    push    {r4, r5, r6, r7, lr}
    add     r7, sp, #0xc
    b.w     cp_ret_a1c7d4

/* ---- 15. Sensor timing getter (0x89b03a): 0x5002 NTSC 24p -> 0x00c98cf0 (47.952 fps / N=2) ---- */
    .global og_hot_time_get
    .thumb_func
og_hot_time_get:
    push    {r0, r1, r2, r3, ip, lr}
    bl      og_cp_time_override
    cbz     r0, .Ltime_stock
    b       .Lret_pop20
.Lret_zero_pop20:
    movs    r0, #0
.Lret_pop20:
    add     sp, sp, #20
    pop     {pc}
.Ltime_stock:
    pop     {r0, r1, r2, r3, ip, lr}
    mov     r3, r0
    movw    r0, #0x9890
    b.w     cp_ret_89b040

/* ---- 16. R356 is_ff_movie_cp direct RX hook (0x10eb28, inside boot-verified 0x10a000..0x110000) ---- */
    .global og_cp_is_ff_or_35k_movie
    .thumb_func
og_cp_is_ff_or_35k_movie:
    push    {r0, r1, r2, r3, ip, lr}
    bl      og_cp_ff_or_35k_enabled
    cmp     r0, #1
    pop     {r0, r1, r2, r3, ip, lr}
    blo     .Lis_ff_false
    bhi     .Lis_ff_true
    b.w     cp_ret_10eb34
.Lis_ff_true:
    movs    r0, #1
    bx      lr
.Lis_ff_false:
    movs    r0, #0
    bx      lr

/* ---- 17. ISP 405-point 3D-grid SRAM upload dedup (0x3d20b0 & 0x3d20ec) ---- */
    .global og_hot_lut_pre
    .thumb_func
og_hot_lut_pre:
    b.w     og_lut_grid_pre_6db656

    .global og_hot_lut_dedup
    .thumb_func
og_hot_lut_dedup:
    b.w     og_lut_grid_dedup_6db6ea

/* ---- 18. Main 7.12: Native 3:2 aspect override for 3.5K OG (0x4458f2, 0x445de6, 0x445e72) ---- */
    .global og_hot_aspect_55a4
    .thumb_func
og_hot_aspect_55a4:
    push    {r1, r2, r3, r4, ip, lr}
    mov     r0, r6
    bl      og_cp_aspect_35k_og
    pop     {r1, r2, r3, r4, ip, lr}
    cmp     r0, #7
    b.w     cp_ret_4458f6

    .global og_hot_aspect_a38a
    .thumb_func
og_hot_aspect_a38a:
    push    {r0, r1, r2, r4, ip, lr}
    mov     r0, sl
    bl      og_cp_aspect_35k_og
    mov     r3, r0
    pop     {r0, r1, r2, r4, ip, lr}
    b.w     cp_ret_445dea

    .global og_hot_aspect_a38b
    .thumb_func
og_hot_aspect_a38b:
    push    {r1, r2, r3, r4, ip, lr}
    mov     r0, sl
    bl      og_cp_aspect_35k_og
    pop     {r1, r2, r3, r4, ip, lr}
    b.w     cp_ret_445e76

/* ---- 19. Main 7.15: 24p<->30p/60p compat break (0xa1e49a, 0xa1e51e) & NEW->OLD commit (0x9ffcde) ---- */
    .global og_hot_is_same_mode
    .thumb_func
og_hot_is_same_mode:
    push    {r0, r1, r2, r3, ip, lr}
    bl      og_cp_24p_differs
    cbz     r0, .Lis_same_stock
    b       .Lret_zero_pop20
.Lis_same_stock:
    pop     {r0, r1, r2, r3, ip, lr}
    ldr     r2, [r1]
    ldr     r3, [r0]
    b.w     cp_ret_a1e49e

    .global og_hot_is_sensor_compat
    .thumb_func
og_hot_is_sensor_compat:
    push    {r0, r1, r2, r3, ip, lr}
    bl      og_cp_24p_differs
    cbz     r0, .Lis_compat_stock
    b       .Lret_zero_pop20
.Lis_compat_stock:
    pop     {r0, r1, r2, r3, ip, lr}
    push    {r4, r6, r7, lr}
    add     r7, sp, #8
    b.w     cp_ret_a1e522

    .global og_hot_commit_24p
    .thumb_func
og_hot_commit_24p:
    push    {r0, r1, r2, r3, ip, lr}
    bl      og_cp_commit_pending_24p
    pop     {r0, r1, r2, r3, ip, lr}
    push    {r4, r5, r6, r7, lr}
    add     r7, sp, #0xc
    b.w     cp_ret_9ffce2

/* ---- 20. Main 7.16: VDF rect calc (0x1e4da0: picture 2->1 for EVF/LCD/HDMI 3:2) & Tracking box (0x5b08b2: 27/32 vertical fix) ---- */
    .global og_hot_vdf_rect
    .thumb_func
og_hot_vdf_rect:
    cmp     r3, #2
    bne     .Lvdf_rect_stock
    push    {r0, r1, r2, r3, ip, lr}
    bl      og_cp_movie_is_og_32
    cmp     r0, #0
    pop     {r0, r1, r2, r3, ip, lr}
    it      ne
    movne   r3, #1
.Lvdf_rect_stock:
    push    {r7, lr}
    mov     r7, sp
    b.w     cp_ret_1e4da4

    .global og_hot_track_box
    .thumb_func
og_hot_track_box:
    push    {r4, lr}
    mov     r4, r1
    bl      .Ltrack_box_stock
    mov     r1, r4
    bl      og_cp_fix_track_box
    pop     {r4, pc}
.Ltrack_box_stock:
    push    {r4, r5, r6, r7, lr}
    add     r7, sp, #0xc
    b.w     cp_ret_5b08b6

    .global og_hot_clk_guard
    .thumb_func
og_hot_clk_guard:
    mov     r2, fp
    movs    r3, #0
    b       og_cp_clk_dispatch

    .global og_hot_clk_ctl
    .thumb_func
og_hot_clk_ctl:
    movs    r3, #1
    b       og_cp_clk_dispatch

/* ---- 21. Unified DDX bad-pixel correction (0x7d9ea6 load, 0x7dda94 update, 0x7da8b2 clear) ---- */
    .global og_hot_ddx_load
    .thumb_func
og_hot_ddx_load:
    /* Called via bl from 0x7d9ea6: r0..r3 intact, r6=info[5], sb(r9)=sb; maintain 8B SP alignment. */
    push    {r4, lr}
    sub     sp, sp, #8
    str     r6, [sp, #0]
    str     sb, [sp, #4]
    bl      og_cp_ddx_load_hook
    add     sp, sp, #8
    pop     {r4, pc}

    .global og_hot_ddx_update
    .thumb_func
og_hot_ddx_update:
    /* Replaces push {r4-r7, lr}; add r7, sp, #12 at 0x7dda94 (8 regs = 8B SP alignment). */
    push    {r0, r1, r2, r3, r4, r5, ip, lr}
    mrs     r4, apsr
    bl      og_cp_ddx_invalidate_obj
    msr     apsr_nzcvq, r4
    pop     {r0, r1, r2, r3, r4, r5, ip, lr}
    push    {r4, r5, r6, r7, lr}
    add     r7, sp, #0xc
    b.w     cp_ret_7dda98

    .global og_hot_ddx_clear_user
    .thumb_func
og_hot_ddx_clear_user:
    /* Called via bl from 0x7da8b2 (replaces bl 0x7dc8ee): invalidate user DDX before clear. */
    push    {r0, r1, r2, r3, r4, lr}
    ldr     r0, =0x01278394
    bl      og_cp_ddx_invalidate_obj
    pop     {r0, r1, r2, r3, r4, lr}
    b.w     cp_fn_7dc8ee

/* ---- 22. Main 6.10: 4KFF IMYCO1 16:9 proportional crop (3824x2152) + R356 IPC/idle guards ---- */
    .global og_hot_r350_imyco1_tail
    .thumb_func
og_hot_r350_imyco1_tail:
    /* Replaces 0x10e87c inside r350_patch_imyco1_desc (r4 = desc, {r4, lr} pushed).
     * Keep aligned_w/h=3840x2160 and crop_x/y=(0,0) (16px right VFY margin intact),
     * and set disp_w/h & disp_w2/h2 to 3824x2152 (1.77695 vs 16:9=1.77778, 8px aligned)
     * so LCD/EVF preview has zero +0.42% horizontal stretch! */
    ldr     r0, =0x08680ef0
    str     r0, [r4, #0x44]
    str     r0, [r4, #0x4c]
    movs    r0, #0
    pop.w   {r4, lr}
    b.w     cp_fn_10d272

    .global og_hot_r356_on_enqueue
    .thumb_func
og_hot_r356_on_enqueue:
    /* Replaces 0x11231c (bl 0x110020): ignore non-CMD 0x4000 SendSyncReplyPending callers. */
    ldr     r1, =0x010ff2f4     /* cps_native_queued.complete_cb = 0x010ff2f4 + 0x10 */
    adds    r1, #0x10
    movs    r3, #0x21           /* 0x00110021 (Thumb) */
    b       .Lr356_cb_gate

    .global og_hot_r356_on_dequeue
    .thumb_func
og_hot_r356_on_dequeue:
    /* Replaces 0x112ec6 (bl 0x11a690): non-CMD 0x4000 (e.g. 0x409d/0x414d) must not wipe R356_FF_FLAG! */
    ldr     r1, =0x010ff2f4     /* cps_native_active.complete_cb */
    movw    r3, #0xa691         /* 0x0011a691 (Thumb) */
    b       .Lr356_cb_gate

    .global og_hot_r356_on_reply_done
    .thumb_func
og_hot_r356_on_reply_done:
    /* Replaces 0x112ef0 (bl 0x112906): skip CMD 0x4000 owner cleanup for non-CMD 0x4000 replies. */
    ldr     r1, =0x010ff2f4
    movw    r3, #0x2907         /* 0x00112907 (Thumb) */
.Lr356_cb_gate:
    ldr     r1, [r1]
    ldr     r2, =0x0030461d     /* CMD 0x4000 complete_cb */
    cmp     r1, r2
    bne     1f
    movt    r3, #0x0011
    bx      r3
1:  bx      lr

    /* 0x10e85c: preserve native_target(image) and R350 crop. Check channel 1
     * against this image, not a possibly newer LIVE table. A stale descriptor
     * re-arms SyncTask; only SyncTask may consume a pending SET.
     * v6.41: When OG_PROXY_MODE==0 and Log Shooting + Display LUT split is active
     * (g[0x60] low byte == 0 && high 24 bits != 0), ch1 (LCD/EVF) intentionally uses
     * slot 2 @ 1920x1080 (LUT-applied SRC2) while still confirming OG_PROXY_FRAME=1. */
    .global og_proxy_frame
    .thumb_func
og_proxy_frame:
    push    {r5, lr}
    mov     r5, r0
    bl      cp_fn_11b680
    cbz     r0, 9f
    ldr     r1, =0x01451714     /* 0x13ca92: channel 1 disabled => submit returns early */
    ldr     r1, [r1]
    cbz     r1, 9f
    ldr.w   r3, [r5, #0x324]    /* img.chan_to_slot[1] */
    ldr     r5, =0x00117194
    ldr     r1, [r5]            /* r1 = OG_PROXY_MODE (0, 1, 2) */
    mov     r2, r1              /* r2 = .Lproxy_wh index */
    cbnz    r1, 1f
    ldr     r2, =0x010fe630     /* CP_DESIRED_STATE_G + 0x60 */
    ldr     r2, [r2]
    tst     r2, #0xff
    bne     0f
    lsrs    r2, r2, #8
    beq     0f
    movs    r2, #1              /* log_split && pm==0 -> expect slot 2 @ 1920x1080 */
    b       1f
0:  movs    r2, #0              /* normal pm==0 -> expect slot 1 @ 3840x2160 */
    adds    r3, #1
1:  cmp     r3, #2
    bne     8f
    adr     r3, .Lproxy_wh
    ldr     r2, [r3, r2, lsl #2]
    ldr     r3, [r4, #0x3c]
    cmp     r2, r3
    bne     8f
    ldr     r3, [r4, #0x44]
    cmp     r2, r3
    bne     8f
    ldr     r3, [r4, #0x4c]
    cmp     r2, r3
    bne     8f
    adds    r1, #1
    str     r1, [r5, #8]
9:  pop     {r5, pc}
8:  str     r0, [r5, #4]        /* native_target returned 1 */
    pop     {r5, pc}
    .p2align 2
.Lproxy_wh:
    .word   0x08700f00, 0x04380780, 0x02d00500

    /* A constructed 4-slot table is not necessarily the active bank. */
    .global og_cp_r356_4slot_proxy
    .thumb_func
og_cp_r356_4slot_proxy:
    push    {r4, lr}
    mov     r4, r0
    bl      cp_fn_113138
    ldr     r2, =0x00117194
    ldr     r1, [r2]            /* r1 = OG_PROXY_MODE (0=OFF, 1=1080p, 2=720p) */
    mov     r0, r4
    pop.w   {r4, lr}
    b.w     og_cp_apply_4slot_proxy

    /* Main 6.12: SyncTask per-frame 0x44b7c0 (bl 0xa21354) hot handler:
     * Fast path (OG_PROXY_DIRTY==0): returns stock 0xa21354(r0) untouched.
     * Dirty path (after OGCP op=3): atomically updates active frame live+0xb34 (and
     * master 0x011d11b4 when distinct) on SyncTask and returns 1 so SyncTask runs
     * 0x445a38 + 0x00a21675 (tcalc_isp), refreshing BOTH 0x01450d70 & 0x011cf838! */
    .global og_hot_proxy_tcalc
    .thumb_func
og_hot_proxy_tcalc:
    push    {r4, r5, r6, lr}
    mov     r4, r0              /* r4 = 0x011de450 */
    bl      cp_fn_a21354        /* r0 = stock should_run_tcalc */
    ldr     r5, =0x00117194
    ldr     r1, [r5, #4]
    cbz     r1, 9f
    subw    r1, r5, #0x6b4      /* R356_FF_FLAG (0x00116ae0 = 0x00117194 - 0x6b4) */
    ldr     r1, [r1]
    cbz     r1, 9f
    ldr     r4, [r4, #0xc]      /* r4 = live ptr (0x011d0680 or 0x011d5508) */
    cbz     r4, 9f
    ldrb.w  r1, [r4, #0xae4]    /* live valid? */
    cbz     r1, 9f
    ldrb.w  r2, [r4, #0xae5]    /* bank_sel (0 -> +0x20, 1 -> +0x6a8) */
    ldr.w   r1, [r4, #0xb30]    /* 4-slot sensor mode == 0x5002? */
    cmp     r2, #0
    ite     eq
    ldreq   r2, [r4, #0x20]
    ldrne.w r2, [r4, #0x6a8]
    cmp     r1, r2              /* stock 0xa21354: active_bank.mode == [live+0xb30]? */
    bne     9f
    movw    r2, #0x5002
    cmp     r1, r2
    bne     9f
    ldrb.w  r1, [r4, #0xb34]    /* Movie 4-slot enabled? */
    cbz     r1, 9f
    addw    r4, r4, #0xb34      /* r4 = live + 0xb34 */
    ldr     r1, [r4, #0x04]     /* slot0.refcnt == 0? */
    cbnz    r1, 9f
    ldr     r1, [r4, #0x20]     /* slot1.wh1 == 3840x2160? */
    ldr     r6, .Lproxy_wh
    cmp     r1, r6
    bne     9f
    movs    r2, #0
    str     r2, [r5, #8]        /* invalidate previous frame before consuming DIRTY */
    str     r2, [r5, #4]
    dmb     ish                 /* concurrent SET publishes MODE before DIRTY */
    ldr     r5, [r5]
    mov     r0, r4
    mov     r1, r5
    bl      og_cp_apply_4slot_proxy
    ldr     r0, =0x011d11b4     /* master LIVE+0xb34 */
    cmp     r0, r4
    beq     8f
    ldr     r1, [r0, #0x20]
    cmp     r1, r6
    bne     8f
    mov     r1, r5
    bl      og_cp_apply_4slot_proxy
8:  movs    r0, #1
9:  pop     {r4, r5, r6, pc}
    .ltorg

    .global og_hot_r356_yc_mode_id_tail
    .thumb_func
og_hot_r356_yc_mode_id_tail:
    /* Replaces 0x113efc inside 0x113ed0 (yc_mode_identity): r4 = out_identity, frame has sub sp,#4 + {r4-r7,lr}. */
    mov     r0, r4
    bl      og_cp_r356_yc_mode_id_tail
    add     sp, sp, #4
    pop     {r4, r5, r6, r7, pc}

/* =========================================================================
 * Section 3: Permanent-RX Bank-2 Gates in true .rodata padding 0x00ba6594..0x00ba66e8 (340 B, AP=7 XN=0)
 * ========================================================================= */
    .section .og_cp_gates2, "ax", %progbits
    .p2align 2
    .global og_gates2_base
og_gates2_base:

    .thumb_func
og_ready_dispatch2:
    push    {r0, r1, r2, r3}
    mrs     r2, apsr
    adr     r3, og_gate2_dispatch_tbl
    add     r3, r3, ip
    ldr     r0, .L2_ready_flag_a
    ldr     r1, [r0]
    cmp     r1, #1
    bne     .L2_not_ready
    ldr     r0, .L2_ready_flag_b
    ldr     r1, [r0]
    cmp     r1, #1
    bne     .L2_not_ready
    ldrh    r0, [r3, #2]
    ldr     r1, .L2_hot_base_thumb
    b       .L2_jump
.L2_not_ready:
    ldrh    r0, [r3, #0]
    ldr     r1, .L2_cold_base_thumb
.L2_jump:
    add     r0, r0, r1
    mov     ip, r0
    msr     apsr_nzcvq, r2
    pop     {r0, r1, r2, r3}
    bx      ip

    .p2align 2
.L2_ready_flag_a:
    .word   0x00117f10
.L2_ready_flag_b:
    .word   0x01565ef0
.L2_cold_base_thumb:
    .word   0x00ba6595      /* .L2cold_* labels are even; +1 sets Thumb bit 0 */
.L2_hot_base_thumb:
    .word   0x0010a000      /* og_hot_* are .thumb_func (already odd / bit 0 = 1!) */

    .p2align 2
    .global og_gate2_dispatch_tbl
og_gate2_dispatch_tbl:
    .hword  (.L2cold_lv_mode      - og_gates2_base), (og_hot_lv_mode      - og_hot_base)
    .hword  (.L2cold_rec24_mode   - og_gates2_base), (og_hot_rec24_mode   - og_hot_base)
    .hword  (.L2cold_rec30_mode   - og_gates2_base), (og_hot_rec30_mode   - og_hot_base)
    .hword  (.L2cold_rec60_mode   - og_gates2_base), (og_hot_rec60_mode   - og_hot_base)
    .hword  (.L2cold_time_get     - og_gates2_base), (og_hot_time_get     - og_hot_base)
    .hword  (.L2cold_aspect_55a4  - og_gates2_base), (og_hot_aspect_55a4  - og_hot_base)
    .hword  (.L2cold_aspect_a38a  - og_gates2_base), (og_hot_aspect_a38a  - og_hot_base)
    .hword  (.L2cold_aspect_a38b     - og_gates2_base), (og_hot_aspect_a38b     - og_hot_base)
    .hword  (.L2cold_is_same_mode    - og_gates2_base), (og_hot_is_same_mode    - og_hot_base)
    .hword  (.L2cold_is_sensor_compat - og_gates2_base), (og_hot_is_sensor_compat - og_hot_base)
    .hword  (.L2cold_commit_24p      - og_gates2_base), (og_hot_commit_24p      - og_hot_base)
    .hword  (.L2cold_vdf_rect        - og_gates2_base), (og_hot_vdf_rect        - og_hot_base)
    .hword  (.L2cold_track_box       - og_gates2_base), (og_hot_track_box       - og_hot_base)
    .hword  (.L2cold_clk_guard       - og_gates2_base), (og_hot_clk_guard       - og_hot_base)
    .hword  (.L2cold_clk_ctl         - og_gates2_base), (og_hot_clk_ctl         - og_hot_base)

.macro OG_GATE2_ENT name, idx
    .global \name
    .thumb_func
\name:
    mov.w   ip, #(\idx * 4)
    b       og_ready_dispatch2
.endm

OG_GATE2_ENT og_gate_lv_mode,         0
OG_GATE2_ENT og_gate_rec24_mode,      1
OG_GATE2_ENT og_gate_rec30_mode,      2
OG_GATE2_ENT og_gate_rec60_mode,      3
OG_GATE2_ENT og_gate_time_get,        4
OG_GATE2_ENT og_gate_aspect_55a4,     5
OG_GATE2_ENT og_gate_aspect_a38a,     6
OG_GATE2_ENT og_gate_aspect_a38b,     7
OG_GATE2_ENT og_gate_is_same_mode,    8
OG_GATE2_ENT og_gate_is_sensor_compat, 9
OG_GATE2_ENT og_gate_commit_24p,      10
OG_GATE2_ENT og_gate_vdf_rect,        11
OG_GATE2_ENT og_gate_track_box,       12
OG_GATE2_ENT og_gate_clk_guard,       13
OG_GATE2_ENT og_gate_clk_ctl,         14

.L2cold_lv_mode:
    mov     r0, r8
    movw    lr, #0x02a3
    movt    lr, #0x0043
    b.w     cp_fn_44b8d8

.L2cold_rec24_mode:
    push    {r4, r5, r6, r7, lr}
    add     r7, sp, #0xc
    b.w     cp_ret_430a34

.L2cold_rec30_mode:
    push    {r4, r5, r6, r7, lr}
    add     r7, sp, #0xc
    b.w     cp_ret_430b68

.L2cold_rec60_mode:
    push    {r4, r5, r6, r7, lr}
    add     r7, sp, #0xc
    b.w     cp_ret_a1c7d4

.L2cold_time_get:
    mov     r3, r0
    movw    r0, #0x9890
    b.w     cp_ret_89b040

.L2cold_aspect_55a4:
    ldr     r0, [r6, #0x7c]
    cmp     r0, #7
    b.w     cp_ret_4458f6

.L2cold_aspect_a38a:
    ldr.w   r3, [sl, #0x7c]
    b.w     cp_ret_445dea

.L2cold_aspect_a38b:
    ldr.w   r0, [sl, #0x7c]
    b.w     cp_ret_445e76

.L2cold_is_same_mode:
    ldr     r2, [r1]
    ldr     r3, [r0]
    b.w     cp_ret_a1e49e

.L2cold_is_sensor_compat:
    push    {r4, r6, r7, lr}
    add     r7, sp, #8
    b.w     cp_ret_a1e522

.L2cold_commit_24p:
    push    {r4, r5, r6, r7, lr}
    add     r7, sp, #0xc
    b.w     cp_ret_9ffce2

.L2cold_vdf_rect:
    push    {r7, lr}
    mov     r7, sp
    b.w     cp_ret_1e4da4

.L2cold_track_box:
    push    {r4, r5, r6, r7, lr}
    add     r7, sp, #0xc
    b.w     cp_ret_5b08b6

.L2cold_clk_guard:
    b.w     cp_fn_a1b8d8

.L2cold_clk_ctl:
    b.w     cp_fn_42f000

/* =========================================================================
 * Section 4: Permanent-RX Bank-3 Gates in true .rodata tail 0x00f31e40..0x00f32000 (448 B, AP=7 XN=0)
 * ========================================================================= */
    .section .og_cp_gates3, "ax", %progbits
    .p2align 2
    .global og_gates3_base
og_gates3_base:

    .thumb_func
og_ready_dispatch3:
    push    {r0, r1, r2, r3}
    mrs     r2, apsr
    adr     r3, og_gate3_dispatch_tbl
    add     r3, r3, ip
    ldr     r0, .L3_ready_flag_a
    ldr     r1, [r0]
    cmp     r1, #1
    bne     .L3_not_ready
    ldr     r0, .L3_ready_flag_b
    ldr     r1, [r0]
    cmp     r1, #1
    bne     .L3_not_ready
    ldrh    r0, [r3, #2]
    ldr     r1, .L3_hot_base_thumb
    b       .L3_jump
.L3_not_ready:
    ldrh    r0, [r3, #0]
    ldr     r1, .L3_cold_base_thumb
.L3_jump:
    add     r0, r0, r1
    mov     ip, r0
    msr     apsr_nzcvq, r2
    pop     {r0, r1, r2, r3}
    bx      ip

    .p2align 2
.L3_ready_flag_a:
    .word   0x00117f10
.L3_ready_flag_b:
    .word   0x01565ef0
.L3_cold_base_thumb:
    .word   0x00f31e41
.L3_hot_base_thumb:
    .word   0x0010a000

    .p2align 2
    .global og_gate3_dispatch_tbl
og_gate3_dispatch_tbl:
    .hword  (.L3cold_ddx_load       - og_gates3_base), (og_hot_ddx_load       - og_hot_base)
    .hword  (.L3cold_ddx_update     - og_gates3_base), (og_hot_ddx_update     - og_hot_base)
    .hword  (.L3cold_ddx_clear_user - og_gates3_base), (og_hot_ddx_clear_user - og_hot_base)
    .hword  (.L3cold_proxy_tcalc    - og_gates3_base), (og_hot_proxy_tcalc    - og_hot_base)

.macro OG_GATE3_ENT name, idx
    .global \name
    .thumb_func
\name:
    mov.w   ip, #(\idx * 4)
    b       og_ready_dispatch3
.endm

OG_GATE3_ENT og_gate_ddx_load,       0
OG_GATE3_ENT og_gate_ddx_update,     1
OG_GATE3_ENT og_gate_ddx_clear_user, 2
OG_GATE3_ENT og_gate_proxy_tcalc,    3

.L3cold_ddx_load:
    b.w     cp_fn_7d9472

.L3cold_ddx_update:
    push    {r4, r5, r6, r7, lr}
    add     r7, sp, #0xc
    b.w     cp_ret_7dda98

.L3cold_ddx_clear_user:
    b.w     cp_fn_7dc8ee

.L3cold_proxy_tcalc:
    b.w     cp_fn_a21354

/* v6.40: Compact Thumb-2 absolute jump stubs in .og_cp_gates3_code (16 B total),
 * patched by build_og_cp_avcam.py to k60_4kff_apply_4slot & k60_4kff_tcalc_patch in .cp_ext_stream.
 * Shared by og_cp_r356_4slot_proxy (0x110b8c), og_hot_proxy_tcalc (0x44b7c0), and 0x113aee. */
    .section .og_cp_gates3_code, "ax", %progbits
    .p2align 2
    .global og_cp_apply_4slot_proxy
    .global og_cp_apply_4slot_proxy_target
    .thumb_func
og_cp_apply_4slot_proxy:
    ldr.w   pc, og_cp_apply_4slot_proxy_target
    .p2align 2
og_cp_apply_4slot_proxy_target:
    .word   0

    .p2align 2
    .global og_cp_r356_tcalc_proxy
    .global og_cp_r356_tcalc_proxy_target
    .thumb_func
og_cp_r356_tcalc_proxy:
    ldr.w   pc, og_cp_r356_tcalc_proxy_target
    .p2align 2
og_cp_r356_tcalc_proxy_target:
    .word   0

/* 8 B Thumb-2 literal bridge for LensWB exit hook @ 0x00982cf0 -> lenswb_cp_wb_tramp (.cp_ext_stream). */
    .p2align 2
    .global lenswb_wb_bridge
    .global lenswb_wb_bridge_target
    .thumb_func
lenswb_wb_bridge:
    ldr.w   pc, lenswb_wb_bridge_target
    .p2align 2
lenswb_wb_bridge_target:
    .word   0

/* 5 x 8 B = 40 B Thumb-2 literal bridges for Mechanical/EFCS Bulb Timer -> .cp_ext_stream. */
    .p2align 2
    .global blbt_cap_start_bridge
    .global blbt_cap_start_bridge_target
    .thumb_func
blbt_cap_start_bridge:
    ldr.w   pc, blbt_cap_start_bridge_target
    .p2align 2
blbt_cap_start_bridge_target:
    .word   0

    .p2align 2
    .global blbt_cap_end_bridge
    .global blbt_cap_end_bridge_target
    .thumb_func
blbt_cap_end_bridge:
    ldr.w   pc, blbt_cap_end_bridge_target
    .p2align 2
blbt_cap_end_bridge_target:
    .word   0

    .p2align 2
    .global blbt_split_sec_bridge
    .global blbt_split_sec_bridge_target
    .thumb_func
blbt_split_sec_bridge:
    ldr.w   pc, blbt_split_sec_bridge_target
    .p2align 2
blbt_split_sec_bridge_target:
    .word   0

    .p2align 2
    .global blbt_nonsplit_start_bridge
    .global blbt_nonsplit_start_bridge_target
    .thumb_func
blbt_nonsplit_start_bridge:
    ldr.w   pc, blbt_nonsplit_start_bridge_target
    .p2align 2
blbt_nonsplit_start_bridge_target:
    .word   0

    .p2align 2
    .global blbt_timer_stop_bridge
    .global blbt_timer_stop_bridge_target
    .thumb_func
blbt_timer_stop_bridge:
    ldr.w   pc, blbt_timer_stop_bridge_target
    .p2align 2
blbt_timer_stop_bridge_target:
    .word   0

    .p2align 2
    .global blbt_cap_reject_bridge
    .global blbt_cap_reject_bridge_target
    .thumb_func
blbt_cap_reject_bridge:
    ldr.w   pc, blbt_cap_reject_bridge_target
    .p2align 2
blbt_cap_reject_bridge_target:
    .word   0

    .p2align 2
    .global blbt_end_raw_seq_bridge
    .global blbt_end_raw_seq_bridge_target
    .thumb_func
blbt_end_raw_seq_bridge:
    ldr.w   pc, blbt_end_raw_seq_bridge_target
    .p2align 2
blbt_end_raw_seq_bridge_target:
    .word   0

/* 2 x 8 B = 16 B Thumb-2 literal bridges for Fast E-Shutter leaf getters -> .cp_ext_stream. */
    .p2align 2
    .global es_maxtv1_bridge
    .global es_maxtv1_bridge_target
    .thumb_func
es_maxtv1_bridge:
    ldr.w   pc, es_maxtv1_bridge_target
    .p2align 2
es_maxtv1_bridge_target:
    .word   0

    .p2align 2
    .global es_maxtv2_bridge
    .global es_maxtv2_bridge_target
    .thumb_func
es_maxtv2_bridge:
    ldr.w   pc, es_maxtv2_bridge_target
    .p2align 2
es_maxtv2_bridge_target:
    .word   0
