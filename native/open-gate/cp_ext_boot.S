/*
 * Primary CP cold-boot & post-MMU hooks (ARM mode) for unified main CP.
 *
 * Layout:
 *   - .boot_entry   @ 0x001086D4 (16 B, MMU disabled, single core):
 *       jumps to .boot_helper @ 0x01045670.
 *   - .boot_helper  @ 0x01045670 (ARM):
 *       1) Copies 64 KB (.stream RX payload) from ROM storage (VA 0x01048000 = file 0xF40000)
 *          to carved-out top of SOLID DRAM (PA/VA 0x02AF0000..0x02B00000; 0xD6EEB4 shrunk
 *          from 0x029D8000 -> 0x029C8000).
 *       2) Cleans D-cache lines on 0x02AF0000..0x02B00000 before MMU enable.
 *       3) Maps 0x01045000 (+0x1000, RWX attr=14) via 0x108768 so .boot_helper,
 *          cp_ext_post_mmu_init, and Thumb-2 bridges in 0x01045780..0x01046000 stay executable.
 *       4) Replays displaced instructions at 0x1086D4..0x1086E0 and returns to 0x1086E4.
 *   - cp_ext_post_mmu_init @ .boot_helper (ARM, hooked at 0x00574D30 BL 0x005788D0,
 *     single-core, IRQs disabled, right after SOLID MMU context 0x0147A2A8 is initialized):
 *       1) Calls stock 0x005788D0.
 *       2) Calls SOLID mmu_map 0x005821C8(0x0147A2A8, 0x02AF0000, 0x10000, 0x02AF0000, 0x0F, 1, -1)
 *          to map 0x02AF0000..0x02B00000 permanently RX (AP=7, XN=0, exact R356 contract)
 *          before ANY RTOS task or interrupt starts.
 */
.syntax unified
.arch armv7-a
.arm

.section .boot_entry,"ax",%progbits
.global cp_ext_boot_entry
cp_ext_boot_entry:
    ldr r0,1f
    add r0,r10,r0
    blx r0
1:  .word 0x00f1d670            /* 0x01045670 - 0x00128000 (sl) */

.section .boot_helper,"ax",%progbits
.global cp_ext_boot_helper
cp_ext_boot_helper:
    push {r0-r12,lr}
    mrs r0,apsr
    push {r0,r1}
    /* Copy 64 KB (0x10000) from ROM file 0xF40000 (r10+0xF20000) to PA 0x02AF0000 (r10+0x029C8000). */
    ldr r0,=0x00f20000
    add r0,r0,r10
    ldr r1,=0x029c8000          /* 0x02AF0000 - 0x00128000 (sl) */
    add r1,r1,r10
    mov r5,r1
    add r2,r1,#0x10000
2:  ldr r3,[r0],#4
    str r3,[r1],#4
    cmp r1,r2
    blo 2b
    /* Clean D-cache lines before MMU enable & secondary core release. */
    mov r0,r5
3:  mcr p15,0,r0,c7,c10,1
    add r0,r0,#32
    cmp r0,r2
    blo 3b
    dsb sy
    /* Map 0x01045000 (4 KB) -> initialized .data tail (.boot_helper + bridges). */
    ldr r0,=0x01045000
    mov r1,#0x1000
    ldr r2,[r4,#0x13c]
    ldr r3,[r4,#0x144]
    sub r2,r2,r3
    add r2,r2,r0
    add r2,r2,r10
    mov r3,#14
    ldr r12,=0x00108768
    blx r12
    pop {r0,r1}
    msr apsr_nzcvqg,r0
    pop {r0-r12,lr}
    mov r0,#0
    ldr r6,[r4,#0x170]
    mov r1,#0x400
    add lr,lr,#4
    bx lr

/* Hooked at 0x00574D30 (BL 0x005788D0), ARM mode, single core, IRQs off. */
.global cp_ext_post_mmu_init
cp_ext_post_mmu_init:
    push {r0-r3,r12,lr}
    ldr r12,=0x005788d0
    blx r12
    sub sp,sp,#16
    mov r0,#0x0f                /* attr = RX (AP=7, XN=0) */
    str r0,[sp,#0]
    mov r0,#1
    str r0,[sp,#4]
    mvn r0,#0
    str r0,[sp,#8]
    ldr r0,=0x0147a2a8          /* SOLID MMU context */
    ldr r1,=0x02af0000          /* VA */
    mov r2,#0x10000             /* 64 KB */
    mov r3,r1                   /* PA = VA */
    ldr r12,=0x005821c8         /* SOLID mmu_map */
    blx r12
    add sp,sp,#16
    pop {r0-r3,r12,pc}
.ltorg
.section .note.GNU-stack,"",%progbits
