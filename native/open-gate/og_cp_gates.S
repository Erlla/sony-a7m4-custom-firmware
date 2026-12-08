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
    cmp     r2, #6
    blo     .Lcold_vdf_inrange
    movs    r0, #0
    bx      lr
.Lcold_vdf_inrange:
    b.w     cp_ret_1e4ba4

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
    push    {r0, r1, r2, r3, lr}
    bl      og_cp_is_ogcp_req
    cbz     r0, .Lcmd4000_main_stock
    ldr     r0, [sp, #0]
    bl      og_cp_handle_cmd4000
    add     sp, sp, #16
    pop     {pc}
.Lcmd4000_main_stock:
    pop     {r0, r1, r2, r3, lr}
    push    {r4, r5, r6, r7, lr}
    add     r7, sp, #0xc
    b.w     cp_ret_3042ec

/* ---- 1b. CMD 0x4000 pre-check handler (0x30c414) ---- */
    .global og_hot_cmd4000_pre
    .thumb_func
og_hot_cmd4000_pre:
    push    {r0, r1, r2, r3, lr}
    bl      og_cp_is_ogcp_req
    cbz     r0, .Lcmd4000_pre_stock
    movs    r0, #0
    add     sp, sp, #16
    pop     {pc}
.Lcmd4000_pre_stock:
    pop     {r0, r1, r2, r3, lr}
    push    {r4, r5, r6, r7, lr}
    add     r7, sp, #0xc
    b.w     cp_ret_30c418

/* ---- 2a..2d. SGC 0x880/0x8c0 L/R ---- */
    .global og_hot_sgc_880l
    .thumb_func
og_hot_sgc_880l:
    push    {r1, r2, r3, lr}
    movs    r0, #0
    movw    r1, #0x5ec8
    movt    r1, #0x00bf
    bl      og_cp_select_sgc
    pop     {r1, r2, r3, pc}

    .global og_hot_sgc_880r
    .thumb_func
og_hot_sgc_880r:
    push    {r1, r2, r3, lr}
    movs    r0, #1
    movw    r1, #0x6a80
    movt    r1, #0x00bf
    bl      og_cp_select_sgc
    pop     {r1, r2, r3, pc}

    .global og_hot_sgc_8c0l
    .thumb_func
og_hot_sgc_8c0l:
    push    {r1, r2, r3, lr}
    movs    r0, #2
    movw    r1, #0x7638
    movt    r1, #0x00bf
    bl      og_cp_select_sgc
    pop     {r1, r2, r3, pc}

    .global og_hot_sgc_8c0r
    .thumb_func
og_hot_sgc_8c0r:
    push    {r1, r2, r3, lr}
    movs    r0, #3
    movw    r1, #0x81f0
    movt    r1, #0x00bf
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
    push    {r0, r1, r3, ip, lr}
    mov     r0, r2
    bl      og_cp_select_s4
    mov     r2, r0
    pop     {r0, r1, r3, ip, lr}
    b.w     cp_ret_86fc0e

/* ---- 4b. S4 table site B (0x87154e) ---- */
    .global og_hot_s4_b
    .thumb_func
og_hot_s4_b:
    push    {r1, r2, r3, ip, lr}
    ldr     r0, [r0, #0x18]
    bl      og_cp_select_s4
    pop     {r1, r2, r3, ip, lr}
    add.w   r1, r1, r1, lsl #1
    b.w     cp_ret_871554

/* ---- 5a. CP_DRIVE_RECORD getter 1 (0x89b002) ---- */
    .global og_hot_drec_get1
    .thumb_func
og_hot_drec_get1:
    push    {r4, lr}
    movs    r3, #0
    bl      og_cp_drec_get
    pop     {r4, pc}

/* ---- 5b. CP_DRIVE_RECORD getter 2 (0x89b01a) ---- */
    .global og_hot_drec_get2
    .thumb_func
og_hot_drec_get2:
    push    {r4, lr}
    movw    r3, #0x95d8
    movt    r3, #0x00c9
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

/* ---- 6. VDF fit (0x1e4ba0) ---- */
    .global og_hot_vdf_fit
    .thumb_func
og_hot_vdf_fit:
    cmp     r2, #1
    bne     .Lvdf_stock
    push    {r1, r2, r3, ip, lr}
    bl      og_cp_movie_mode
    cmp     r0, #0
    pop     {r1, r2, r3, ip, lr}
    beq     .Lvdf_stock
    movs    r0, #0
    bx      lr
.Lvdf_stock:
    cmp     r2, #6
    blo     .Lvdf_stock_inrange
    movs    r0, #0
    bx      lr
.Lvdf_stock_inrange:
    b.w     cp_ret_1e4ba4

/* ---- 7a/7b/7c. AF/Tracking LCD rects ---- */
    .global og_hot_af0
    .thumb_func
og_hot_af0:
    push    {r0, r1, r3, ip, lr}
    movs    r0, #0
    movw    r1, #0xb560
    movt    r1, #0x00d7
    bl      og_cp_select_lcdfill
    mov     r2, r0
    pop     {r0, r1, r3, ip, lr}
    add.w   r0, r0, r0, lsl #2
    b.w     cp_ret_128564

    .global og_hot_af1
    .thumb_func
og_hot_af1:
    push    {r0, r1, r3, ip, lr}
    movs    r0, #1
    movw    r1, #0xb5d8
    movt    r1, #0x00d7
    bl      og_cp_select_lcdfill
    mov     r2, r0
    pop     {r0, r1, r3, ip, lr}
    orr.w   r1, r1, r1, lsl #2
    b.w     cp_ret_128e34

    .global og_hot_af2
    .thumb_func
og_hot_af2:
    push    {r0, r1, r3, ip, lr}
    movs    r0, #2
    movw    r1, #0xb650
    movt    r1, #0x00d7
    bl      og_cp_select_lcdfill
    mov     r2, r0
    pop     {r0, r1, r3, ip, lr}
    add.w   r1, r5, r5, lsl #2
    b.w     cp_ret_129956

/* ---- 8. Split rule (0x430da2) ---- */
    .global og_hot_split
    .thumb_func
og_hot_split:
    push    {r0, r1, r3, ip, lr}
    mov     r0, r5
    bl      og_cp_split_override
    mov     r2, r0
    pop     {r0, r1, r3, ip, lr}
    b.w     cp_ret_430dac

/* ---- 9. Size class 3 memid (0x431888) ---- */
    .global og_hot_memid
    .thumb_func
og_hot_memid:
    push    {r0, r2, r3, ip, lr}
    bl      og_cp_memid_sc3
    mov     r1, r0
    pop     {r0, r2, r3, ip, lr}
    b.w     cp_ret_43188c

/* ---- 10. Size class 3 output WH (0x4456b4) ---- */
    .global og_hot_outwh
    .thumb_func
og_hot_outwh:
    push    {r1, r2, r3, ip, lr}
    bl      og_cp_outwh_sc3
    pop     {r1, r2, r3, ip, lr}
    b.w     cp_ret_4456b8

/* ---- 11. ISP 405-point 3D-grid SRAM upload dedup (0x3d20b0 & 0x3d20ec) ---- */
    .global og_hot_lut_pre
    .thumb_func
og_hot_lut_pre:
    b.w     og_lut_grid_pre_6db656

    .global og_hot_lut_dedup
    .thumb_func
og_hot_lut_dedup:
    b.w     og_lut_grid_dedup_6db6ea
