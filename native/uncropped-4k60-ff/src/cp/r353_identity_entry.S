/* R351 identity entry: preserves R348/R349/R350 Fix B (bypasses legacy_roi / r306_src_patch_roi on
 * both hot and cold paths, calling Sony's native_src_desc_build 0xa24684 directly so DST performs the
 * single 16:9 crop 3504x1971 -> 3520x2336 and SRC1 maps full 2336 -> 2160 identically on both cores).
 */
.syntax unified
.cpu cortex-a9
.thumb
.section .identity_entry,"ax",%progbits
.balign 4
.macro arm_tail name
.global native_\name
.thumb_func
native_\name:
    ldr r12,=arm_\name
    bx r12
.endm
arm_tail malloc
arm_tail free
arm_tail context
arm_tail wait
arm_tail wait_alt
arm_tail signal
arm_tail signal_alt
.ltorg
.global r316_creator,r316_roi
.thumb_func
r316_creator:
    push {r4-r6,lr}
    mov r4,r0
    mov r5,r1
    mov r6,r2
    bl r316_birth
    ldr r0,[r4,#12]             /* original creator, untouched for its callback */
    ldrd r1,r2,[r0,#8]
    and r2,r2,#1
    orrs r1,r2
    beq .Lcreated
    ldrd r3,r1,[r0]
    add.w r0,r0,r1,asr #1
    tst r1,#1
    beq .Ldirect
    ldr r1,[r0]
    ldr r3,[r1,r3]
.Ldirect:
    mov r1,r5
    mov r2,r6
    blx r3
.Lcreated:
    mov r0,r4
    mov r1,r5
    bl r316_created
    pop {r4-r6,pc}
.thumb_func
r316_roi:
    push {r4-r8,lr}
    sub sp,sp,#32
    mov r4,r0                   /* descriptor */
    mov r5,r1                   /* VFX source structure == image+C10 */
    ldr r6,[sp,#64]             /* original stack argument 2: core */
    movs r8,#0
.Largs:
    add r12,sp,#56
    ldr r7,[r12,r8]
    str r7,[sp,r8]
    adds r8,#4
    cmp r8,#32
    bne .Largs
    bl native_src_desc_build    /* R348/R349/R350/R351 Fix B: direct 0xa24684 (skip r306_src_patch_roi) */
    mov r8,r0
    subw r0,r5,#0xc10
    mov r1,r4
    mov r2,r6
    mov r3,r5
    bl r316_bind
    mov r0,r8
    add sp,sp,#32
    pop {r4-r8,pc}
.section .identity_boot,"ax",%progbits
.global r316_boot
.thumb_func
r316_boot:
    /* Entered only after original 110000 CRC + synchronous RX map succeeds.
     * Keep 11D000..11D400 aspect BSS writable. New code owns only D400..E000. */
    ldr r0,=0x147a2a8
    ldr r1,=0x11d000
    mov.w r2,#0x1000
    mov r3,r1
    movs r6,#0x0e             /* original writable AP1, now executable */
    str r6,[sp]
    movs r6,#1
    str r6,[sp,#4]
    movs r6,#0
    mvns r6,r6
    str r6,[sp,#8]
    ldr r6,=0x5821c8
    blx r6
    cbnz r0,.Lmap_failed
    movw r1,#0x6fe0           /* displaced original BSS clear limit */
    b.w boot_clear_resume
.Lmap_failed:
    b.w boot_not_ready
.ltorg
.section .identity_gate,"ax",%progbits
.global r316_src_gate
.thumb_func
r316_src_gate:
    /* Same already-mapped page as legacy_roi; do not fetch new code when
     * its CRC/mapping failed. Preserve original register and stack arguments. */
    push {r0,r1}
    ldr r0,=0x1565ef0
    ldr r1,[r0]
    cmp r1,#1
    bne .Lcold_src
    ldr r0,=0x117f10
    ldr r1,[r0]
    cmp r1,#1
    bne .Lcold_src
    pop {r0,r1}
    b.w r316_roi
.Lcold_src:
    pop {r0,r1}
    b.w native_src_desc_build
.ltorg
