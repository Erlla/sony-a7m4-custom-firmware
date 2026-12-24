/* GPL-3.0 / Apache-2.0. Pure integer AArch64 trampoline for Custom Creative Look
 * (CLOOK) import path builder at p4_library_import + 0x84 (VA 0x09034e04).
 *
 * Hook site:
 *   0x09034e04 (preimage 49078052: mov w9, #0x3a) -> b stub_clook_build_import_path
 *
 * Verified register liveness in appFw.so (0x09034d80..0x09034f50):
 *   Live IN at 0x09034e04:
 *     - sp  : p4_library_import stack frame (0x1980 bytes below saved regs;
 *             path buffer occupies [sp + 0x18d0 .. sp + 0x1980) = 0xB0 = 176 bytes)
 *     - x19 : p4l_context *ctx (callee-saved)
 *     - w20 : uint32_t target_slot (callee-saved)
 *     - w8  : uint32_t candidate idx (copied from w1 at 0x09034dfc)
 *     - x21..x28, x29, x30 : live callee-saved / frame / return regs of p4_library_import
 *   Live OUT at 0x09034ed8 (mp_clook_import_path_cont):
 *     - sp, x19, w20, x21, x23..x28, x29, x30 : preserved untouched
 *     - x22 : &ctx->candidates[idx] (= x19 + 0x44d8 + (uint64_t)w8 * 0xd8)
 *     - x12 : zero-extended path_len written into [sp + 0x18d0] (NUL written at 0x09034f08)
 *     - [sp + 0x18d0 .. sp + 0x18d0 + x12] : formatted card path string
 *
 * 0 FP/SIMD instructions, 0 LSE atomics, 0 .data, 0 relocations (100% ASLR-safe).
 */
    .arch armv8-a
    .text
    .balign 4

    .global stub_clook_build_import_path
    .type stub_clook_build_import_path,%function
stub_clook_build_import_path:
    /* Compute buf = original_sp + 0x18d0 before adjusting sp */
    add     x2, sp, #0x1000
    add     x2, x2, #0x8d0

    /* Compute x22 = &ctx->candidates[idx] (preserved across AAPCS64 C call) */
    mov     w9, #0xd8
    mov     w10, #0x44d8
    umaddl  x9, w8, w9, x19
    add     x22, x9, x10

    /* Save p4_library_import's x29/x30 and call C path formatter */
    stp     x29, x30, [sp, #-16]!
    mov     x0, x19
    mov     w1, w8
    mov     w3, #0xb0           /* exact stack buffer capacity: 0x1980 - 0x18d0 = 176 B */
    bl      clook_format_import_path

    /* Place zero-extended path_len in x12, restore sp/x29/x30, continue at 0x09034ed8 */
    mov     w12, w0
    ldp     x29, x30, [sp], #16
    b       mp_clook_import_path_cont
    .size stub_clook_build_import_path,.-stub_clook_build_import_path
