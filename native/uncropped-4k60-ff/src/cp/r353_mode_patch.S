/* R353 in-place 136-byte patch for 0xa3052e..0xa305b5 (permanent-RX ROM):
 *   0xa3052e (20 B): is_movie_mode(mode)
 *   0xa30542 (36 B): is_still_mode(mode)
 *   0xa30566 (80 B): is_movie_rec_mode(mode) + shared .Lready-guarded 0x5002 bridge
 *
 * Behavior:
 *   - For ALL mode != 0x5002: executes exact mathematically-equivalent stock logic inline (zero .Lready
 *     overhead, bit-identical across all 65,535 non-0x5002 16-bit values & all 32-bit values).
 *   - For mode == 0x5002 during cold boot (before r320_boot_check enables .r324): .Lready routes to
 *     r353_cold_5002 -> returns exact stock (0, 1, 0) without touching .r324.
 *   - For mode == 0x5002 at runtime: .Lready routes to r353_mode_5002(kind) in .r324:
 *     * Movie 0x5002 context -> returns (1, 0, 1) -> SetShootingModeForSync (0x476ad8) outputs
 *       (r4[0]=6, r4[4]=2, r4[8]={0,2,3}) bit-identical to 4K 24P (0x0880) & 4K 25P (0x08c0) across
 *       SteadyShot OFF / Standard / Active, and RC_Calc helpers (0xa2c414, 0xa2cef8) pick Movie REC params!
 *     * Still 0x5002 context -> returns exact stock (0, 1, 0) for 100% Still Photo isolation!
 */
.syntax unified
.cpu cortex-a9
.thumb
.section .r353_mode_patch,"ax",%progbits

.global r353_patch_a3052e, r353_patch_a30542, r353_patch_a30566, r353_cold_5002

.org 0x00
.thumb_func
r353_patch_a3052e:
    movw  r1, #0x5002
    cmp   r0, r1
    beq.n .L5002_movie
    tst.w r0, #0xd000
    ite   eq
    moveq r0, #1
    movne r0, #0
    bx    lr

.org 0x14
.thumb_func
r353_patch_a30542:
    movw  r1, #0x5002
    cmp   r0, r1
    beq.n .L5002_still
    ubfx  r1, r0, #12, #4
    subs  r1, #5
    cmp   r1, #9
    bhi.n .Lret0_still
    movw  r0, #0x2b9
    lsr.w r0, r0, r1
    and   r0, r0, #1
    bx    lr
.Lret0_still:
    movs  r0, #0
    bx    lr

.org 0x38
.thumb_func
r353_patch_a30566:
    movw  r1, #0x5002
    cmp   r0, r1
    beq.n .L5002_rec
    tst.w r0, #0xd000
    bne.n .Lret0_rec
    ubfx  r1, r0, #8, #4
    movw  r0, #0x01b6
    lsr.w r0, r0, r1
    and   r0, r0, #1
    bx    lr
.Lret0_rec:
    movs  r0, #0
    bx    lr
.L5002_movie:
    movs  r0, #0
    b.n   .L5002_common
.L5002_still:
    movs  r0, #1
    b.n   .L5002_common
.L5002_rec:
    movs  r0, #2
.L5002_common:
    movw  r12, #:lower16:.Lpair_5002
    movt  r12, #:upper16:.Lpair_5002
    b.w   r320_ready_entry
.thumb_func
r353_cold_5002:
    cmp   r0, #1
    ite   eq
    moveq r0, #1
    movne r0, #0
    bx    lr
.org 0x7e
.Lpair_5002:
    .word r353_cold_5002
    .word r353_mode_5002
.org 0x88
