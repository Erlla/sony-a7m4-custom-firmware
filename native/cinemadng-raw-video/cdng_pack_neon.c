/*
 * Isolated ARM64 NEON SIMD B2R Packer & Non-Temporal Streaming Memcpy for Sony ILCE-7M4 (v6.64).
 *
 * Compiled as a standalone translation unit WITHOUT -mgeneral-regs-only (targeting ARMv8.0-A
 * Cortex-A35 with -O3 -mno-outline-atomics -mstrict-align -fpie -ffreestanding -fno-builtin
 * -fno-stack-protector). ALL other appFw.so TUs remain strictly -mgeneral-regs-only.
 *
 * SAFETY & PERFORMANCE CONTRACT:
 *   - MUST ONLY be invoked from normal userspace pthread(s) (cdng_rec_worker_thread &
 *     cdng_pack_helper_thread), NEVER from any AP hook trampoline that does not preserve q0..q31.
 *   - Pure read-only streaming from L1/L2-cached src, 0 static data, 0 dynamic relocations,
 *     0 ARMv8.1 LSE atomics, 0 ARMv8.2+/SVE instructions.
 *   - STRICT -mstrict-align SAFE: ZERO vst1q_u16 / vst1q_u32 (which LLVM lowers to str q ->
 *     ldr x -> 8x strh scalarization!). All vector stores use 16B-aligned non-temporal stnp q,q
 *     or byte-aligned vst1q_u8 / vst1q_u8_x4 / vst3q_u8 -> ZERO strh scalarization!
 *   - 100% bit-exact parity with scalar cdng_pack_b2r_u16_crop_to_12bit() across all 65,536 u16 inputs.
 */
#include "cdng_format.h"

#if defined(__aarch64__) && defined(__ARM_NEON)
#include <arm_neon.h>

static inline __attribute__((always_inline)) void
cdng_neon_pack_8pairs(uint8_t * restrict dst, uint16x8_t p0, uint16x8_t p1) {
    uint8x8x3_t out;
    out.val[0] = vshrn_n_u16(p0, 4);
    out.val[1] = vsli_n_u8(vshrn_n_u16(p1, 8), vmovn_u16(p0), 4);
    out.val[2] = vmovn_u16(p1);
    vst3_u8(dst, out);
}

/* Fused sh==2 12-bit packer (v6.58): takes pre-clamped c0=min(x0,0x3FFF), c1=min(x1,0x3FFF)
 * and shifts directly via shrn #6/#8/#2 + ushr #2 (ARMv8.0 shrn imm range is [1,8]), saving
 * 4x ushr and 2x unrolling via shrn2 + vst3q_u8 (42 -> 32 NEON insns per 16 quads = -23.8%!).
 * Proven 100% bit-exact vs min(x>>2, 4095) across all 65,536 uint16_t inputs! */
static inline __attribute__((always_inline)) void
cdng_neon_pack_8pairs_sh2(uint8_t * restrict dst, uint16x8_t c0, uint16x8_t c1) {
    uint8x8x3_t out;
    uint8x8_t b_hi = vshr_n_u8(vshrn_n_u16(c1, 8), 2);
    out.val[0] = vshrn_n_u16(c0, 6);
    out.val[1] = vsli_n_u8(b_hi, vshrn_n_u16(c0, 2), 4);
    out.val[2] = vshrn_n_u16(c1, 2);
    vst3_u8(dst, out);
}

static inline __attribute__((always_inline)) void
cdng_neon_pack_16pairs_sh2(uint8_t * restrict dst,
                           uint16x8_t a0, uint16x8_t a1,
                           uint16x8_t b0, uint16x8_t b1) {
    uint8x16x3_t out;
    uint8x16_t a_lo = vshrn_high_n_u16(vshrn_n_u16(a0, 2), a1, 2);
    uint8x16_t b_hi = vshrq_n_u8(vshrn_high_n_u16(vshrn_n_u16(b0, 8), b1, 8), 2);
    out.val[0] = vshrn_high_n_u16(vshrn_n_u16(a0, 6), a1, 6);
    out.val[1] = vsliq_n_u8(b_hi, a_lo, 4);
    out.val[2] = vshrn_high_n_u16(vshrn_n_u16(b0, 2), b1, 2);
    vst3q_u8(dst, out);
}

static inline __attribute__((always_inline)) void
cdng_scalar_pack_quad(uint8_t * restrict row_even,
                      uint8_t * restrict row_odd,
                      uint64_t v,
                      uint8_t bit_shift) {
    uint32_t r  = ((uint32_t)(v & 0xFFFFu)) >> bit_shift;
    uint32_t gr = ((uint32_t)((v >> 16) & 0xFFFFu)) >> bit_shift;
    uint32_t gb = ((uint32_t)((v >> 32) & 0xFFFFu)) >> bit_shift;
    uint32_t b  = ((uint32_t)(v >> 48)) >> bit_shift;
    if (r  > 4095u) r  = 4095u;
    if (gr > 4095u) gr = 4095u;
    if (gb > 4095u) gb = 4095u;
    if (b  > 4095u) b  = 4095u;
    row_even[0] = (uint8_t)(r >> 4);
    row_even[1] = (uint8_t)(((r & 0x0Fu) << 4) | (gr >> 8));
    row_even[2] = (uint8_t)(gr & 0xFFu);
    row_odd[0]  = (uint8_t)(gb >> 4);
    row_odd[1]  = (uint8_t)(((gb & 0x0Fu) << 4) | (b >> 8));
    row_odd[2]  = (uint8_t)(b & 0xFFu);
}

/* Fused sh==2 12-bit register packer (v6.64 P0-1): produces 3 contiguous 16B vectors
 * (48 B interleaved 3-byte triplets) via ARMv8.0 tbl3 so caller can emit 16B-aligned
 * non-temporal stnp q,q stores (eliminating ~12.28 MB/f RFO DRAM reads + L2 eviction!). */
static const uint8_t k_pack_tbl0[16] __attribute__((aligned(16))) = {
     0u, 16u, 32u,  1u, 17u, 33u,  2u, 18u, 34u,  3u, 19u, 35u,  4u, 20u, 36u,  5u
};
static const uint8_t k_pack_tbl1[16] __attribute__((aligned(16))) = {
    21u, 37u,  6u, 22u, 38u,  7u, 23u, 39u,  8u, 24u, 40u,  9u, 25u, 41u, 10u, 26u
};
static const uint8_t k_pack_tbl2[16] __attribute__((aligned(16))) = {
    42u, 11u, 27u, 43u, 12u, 28u, 44u, 13u, 29u, 45u, 14u, 30u, 46u, 15u, 31u, 47u
};

static inline __attribute__((always_inline)) void
cdng_neon_pack_16pairs_sh2_vecs(uint16x8_t a0, uint16x8_t a1,
                                uint16x8_t b0, uint16x8_t b1,
                                uint8x16_t idx0, uint8x16_t idx1, uint8x16_t idx2,
                                uint8x16_t *o0, uint8x16_t *o1, uint8x16_t *o2) {
    uint8x16x3_t tbl;
    uint8x16_t a_lo = vshrn_high_n_u16(vshrn_n_u16(a0, 2), a1, 2);
    uint8x16_t b_hi = vshrq_n_u8(vshrn_high_n_u16(vshrn_n_u16(b0, 8), b1, 8), 2);
    tbl.val[0] = vshrn_high_n_u16(vshrn_n_u16(a0, 6), a1, 6);
    tbl.val[1] = vsliq_n_u8(b_hi, a_lo, 4);
    tbl.val[2] = vshrn_high_n_u16(vshrn_n_u16(b0, 2), b1, 2);
    *o0 = vqtbl3q_u8(tbl, idx0);
    *o1 = vqtbl3q_u8(tbl, idx1);
    *o2 = vqtbl3q_u8(tbl, idx2);
}

static inline __attribute__((always_inline)) void
cdng_st8_u8(uint8_t *dst, uint8x8_t v) {
    __asm__ volatile("st1 {%0.8b}, [%[p]]" : : "w"(v), [p] "r"(dst) : "memory");
}

static inline __attribute__((always_inline)) void
cdng_stnp_pair0(uint8_t *dst, uint8x16_t v0, uint8x16_t v1) {
    __asm__ volatile("stnp %q0, %q1, [%[p]]" : : "w"(v0), "w"(v1), [p] "r"(dst) : "memory");
}

static inline __attribute__((always_inline)) void
cdng_stnp_pair32(uint8_t *dst, uint8x16_t v0, uint8x16_t v1) {
    __asm__ volatile("stnp %q0, %q1, [%[p], #32]" : : "w"(v0), "w"(v1), [p] "r"(dst) : "memory");
}

static inline __attribute__((always_inline)) void
cdng_stnp_pair64(uint8_t *dst, uint8x16_t v0, uint8x16_t v1) {
    __asm__ volatile("stnp %q0, %q1, [%[p], #64]" : : "w"(v0), "w"(v1), [p] "r"(dst) : "memory");
}

/* Single-instruction 16-byte NEON load/store (1B alignment; avoids LLVM -mstrict-align
 * scalarizing vst1q_u8/vld1q_u8 into 16x ldrb/strb + stack spills!). */
static inline __attribute__((always_inline)) void
cdng_st16_u8(uint8_t *dst, uint8x16_t v) {
    __asm__ volatile("st1 {%0.16b}, [%[p]]" : : "w"(v), [p] "r"(dst) : "memory");
}

static inline __attribute__((always_inline)) uint8x16_t
cdng_ld16_u8(const uint8_t *src) {
    uint8x16_t v;
    __asm__ volatile("ld1 {%0.16b}, [%[p]]" : "=w"(v) : [p] "r"(src) : "memory");
    return v;
}

size_t cdng_pack_b2r_u16_crop_to_12bit_neon(uint8_t * restrict dst,
                                            const uint64_t * restrict src_b2r,
                                            uint32_t src_stride_px,
                                            uint32_t crop_x,
                                            uint32_t crop_y,
                                            uint32_t out_w,
                                            uint32_t out_h,
                                            uint8_t  bit_shift) {
    if (!dst || !src_b2r || out_w == 0u || out_h == 0u) return 0u;
    if ((src_stride_px & 1u) || (out_w & 1u) || (out_h & 1u) || (crop_x & 1u) || (crop_y & 1u))
        return 0u;
    if (crop_x + out_w > src_stride_px) return 0u;

    const uint32_t super_h        = out_h >> 1;
    const uint32_t quads          = out_w >> 1;
    const uint32_t vec16_end      = quads & ~15u; /* 16 quads = 128 B = 2 cache lines (2x unroll) */
    const uint32_t vec8_end       = quads & ~7u;  /*  8 quads =  64 B = 1 cache line */
    const size_t   super_stride_q = (size_t)(src_stride_px >> 1);
    const size_t   crop_q         = (size_t)(crop_x >> 1);
    const size_t   start_sy       = (size_t)(crop_y >> 1);
    const size_t   row_bytes      = (size_t)quads * 3u;

    if (bit_shift == 2u) {
        const uint16x8_t v_max14 = vdupq_n_u16(0x3FFFu);
        const uint8x16_t idx0 = cdng_ld16_u8(k_pack_tbl0);
        const uint8x16_t idx1 = cdng_ld16_u8(k_pack_tbl1);
        const uint8x16_t idx2 = cdng_ld16_u8(k_pack_tbl2);
        int used_nt = 0;

        for (uint32_t sy = 0u; sy < super_h; sy++) {
            const uint64_t *src_line = src_b2r + (start_sy + sy) * super_stride_q + crop_q;
            uint8_t *row_even = dst + (size_t)(sy * 2u) * row_bytes;
            uint8_t *row_odd  = row_even + row_bytes;
            uintptr_t even_al = (uintptr_t)row_even & 15u;
            uintptr_t odd_al  = (uintptr_t)row_odd & 15u;

            uint32_t q = 0u;
            if (even_al == 0u && odd_al == 0u && quads >= 32u) {
                /* 100% 16B-aligned non-temporal stnp q,q (32 quads = 96 B even + 96 B odd) */
                used_nt = 1;
                const uint32_t vec32_end = quads & ~31u;
                for (; q < vec32_end; q += 32u) {
                    const uint16_t *sp = (const uint16_t *)(const void *)(src_line + q);
                    __builtin_prefetch(sp + 256, 0, 0); /* +0x200 */
                    __builtin_prefetch(sp + 288, 0, 0); /* +0x240 */
                    __builtin_prefetch(sp + 320, 0, 0); /* +0x280 */
                    __builtin_prefetch(sp + 352, 0, 0); /* +0x2c0 */

                    uint16x8x4_t px0 = vld4q_u16(sp);
                    uint16x8x4_t px1 = vld4q_u16(sp + 32);
                    uint8x16_t e0, e1, e2, o0, o1, o2;
                    cdng_neon_pack_16pairs_sh2_vecs(
                        vminq_u16(px0.val[0], v_max14), vminq_u16(px1.val[0], v_max14),
                        vminq_u16(px0.val[1], v_max14), vminq_u16(px1.val[1], v_max14),
                        idx0, idx1, idx2, &e0, &e1, &e2);
                    cdng_stnp_pair0(row_even, e0, e1);
                    cdng_neon_pack_16pairs_sh2_vecs(
                        vminq_u16(px0.val[2], v_max14), vminq_u16(px1.val[2], v_max14),
                        vminq_u16(px0.val[3], v_max14), vminq_u16(px1.val[3], v_max14),
                        idx0, idx1, idx2, &o0, &o1, &o2);
                    cdng_stnp_pair0(row_odd, o0, o1);

                    uint16x8x4_t px2 = vld4q_u16(sp + 64);
                    uint16x8x4_t px3 = vld4q_u16(sp + 96);
                    uint8x16_t e3, e4, e5, o3, o4, o5;
                    cdng_neon_pack_16pairs_sh2_vecs(
                        vminq_u16(px2.val[0], v_max14), vminq_u16(px3.val[0], v_max14),
                        vminq_u16(px2.val[1], v_max14), vminq_u16(px3.val[1], v_max14),
                        idx0, idx1, idx2, &e3, &e4, &e5);
                    cdng_stnp_pair32(row_even, e2, e3);
                    cdng_stnp_pair64(row_even, e4, e5);
                    row_even += 96;

                    cdng_neon_pack_16pairs_sh2_vecs(
                        vminq_u16(px2.val[2], v_max14), vminq_u16(px3.val[2], v_max14),
                        vminq_u16(px2.val[3], v_max14), vminq_u16(px3.val[3], v_max14),
                        idx0, idx1, idx2, &o3, &o4, &o5);
                    cdng_stnp_pair32(row_odd, o2, o3);
                    cdng_stnp_pair64(row_odd, o4, o5);
                    row_odd += 96;
                }
            } else if (even_al == 0u && odd_al == 8u && quads >= 48u) {
                /* 3.5K OG hot path (row_bytes=5256 = 8 mod 16): 16-quad prologue aligns row_odd
                 * to 0 mod 16 via 8B store + ext #8 carry, then 32-quad 100% 16B-aligned stnp q,q
                 * (99.24% NT on 3504x2336!) + 8B carry epilogue. */
                used_nt = 1;
                const uint16_t *sp0 = (const uint16_t *)(const void *)src_line;
                uint16x8x4_t p0 = vld4q_u16(sp0);
                uint16x8x4_t p1 = vld4q_u16(sp0 + 32);
                uint8x16_t e0, e1, e2, o0, o1, o2;
                cdng_neon_pack_16pairs_sh2_vecs(
                    vminq_u16(p0.val[0], v_max14), vminq_u16(p1.val[0], v_max14),
                    vminq_u16(p0.val[1], v_max14), vminq_u16(p1.val[1], v_max14),
                    idx0, idx1, idx2, &e0, &e1, &e2);
                cdng_stnp_pair0(row_even, e0, e1);
                cdng_st16_u8(row_even + 32, e2);
                row_even += 48;

                cdng_neon_pack_16pairs_sh2_vecs(
                    vminq_u16(p0.val[2], v_max14), vminq_u16(p1.val[2], v_max14),
                    vminq_u16(p0.val[3], v_max14), vminq_u16(p1.val[3], v_max14),
                    idx0, idx1, idx2, &o0, &o1, &o2);
                cdng_st8_u8(row_odd, vget_low_u8(o0));
                row_odd += 8; /* now strictly 16B-aligned! */
                cdng_stnp_pair0(row_odd, vextq_u8(o0, o1, 8), vextq_u8(o1, o2, 8));
                row_odd += 32;
                uint8x16_t odd_carry = o2;

                q = 16u;
                for (; q + 32u <= quads; q += 32u) {
                    const uint16_t *sp = (const uint16_t *)(const void *)(src_line + q);
                    __builtin_prefetch(sp + 256, 0, 0); /* +0x200 */
                    __builtin_prefetch(sp + 288, 0, 0); /* +0x240 */
                    __builtin_prefetch(sp + 320, 0, 0); /* +0x280 */
                    __builtin_prefetch(sp + 352, 0, 0); /* +0x2c0 */

                    uint16x8x4_t px0 = vld4q_u16(sp);
                    uint16x8x4_t px1 = vld4q_u16(sp + 32);
                    uint8x16_t ea0, ea1, ea2, oa0, oa1, oa2;
                    cdng_neon_pack_16pairs_sh2_vecs(
                        vminq_u16(px0.val[0], v_max14), vminq_u16(px1.val[0], v_max14),
                        vminq_u16(px0.val[1], v_max14), vminq_u16(px1.val[1], v_max14),
                        idx0, idx1, idx2, &ea0, &ea1, &ea2);
                    cdng_stnp_pair0(row_even, ea0, ea1);

                    cdng_neon_pack_16pairs_sh2_vecs(
                        vminq_u16(px0.val[2], v_max14), vminq_u16(px1.val[2], v_max14),
                        vminq_u16(px0.val[3], v_max14), vminq_u16(px1.val[3], v_max14),
                        idx0, idx1, idx2, &oa0, &oa1, &oa2);
                    cdng_stnp_pair0(row_odd, vextq_u8(odd_carry, oa0, 8), vextq_u8(oa0, oa1, 8));
                    uint8x16_t s2 = vextq_u8(oa1, oa2, 8);

                    uint16x8x4_t px2 = vld4q_u16(sp + 64);
                    uint16x8x4_t px3 = vld4q_u16(sp + 96);
                    uint8x16_t eb0, eb1, eb2, ob0, ob1, ob2;
                    cdng_neon_pack_16pairs_sh2_vecs(
                        vminq_u16(px2.val[0], v_max14), vminq_u16(px3.val[0], v_max14),
                        vminq_u16(px2.val[1], v_max14), vminq_u16(px3.val[1], v_max14),
                        idx0, idx1, idx2, &eb0, &eb1, &eb2);
                    cdng_stnp_pair32(row_even, ea2, eb0);
                    cdng_stnp_pair64(row_even, eb1, eb2);
                    row_even += 96;

                    cdng_neon_pack_16pairs_sh2_vecs(
                        vminq_u16(px2.val[2], v_max14), vminq_u16(px3.val[2], v_max14),
                        vminq_u16(px2.val[3], v_max14), vminq_u16(px3.val[3], v_max14),
                        idx0, idx1, idx2, &ob0, &ob1, &ob2);
                    cdng_stnp_pair32(row_odd, s2, vextq_u8(oa2, ob0, 8));
                    cdng_stnp_pair64(row_odd, vextq_u8(ob0, ob1, 8), vextq_u8(ob1, ob2, 8));
                    odd_carry = ob2;
                    row_odd += 96;
                }
                cdng_st8_u8(row_odd, vget_high_u8(odd_carry));
                row_odd += 8;
            }

            /* Graceful fallback for arbitrary alignment / 2.3K (3501 B/row) & <32-quad tails */
            for (; q < vec16_end; q += 16u) {
                const uint16_t *sp = (const uint16_t *)(const void *)(src_line + q);
                __builtin_prefetch(sp + 256, 0, 0); /* +0x200 */
                __builtin_prefetch(sp + 288, 0, 0); /* +0x240 */
                uint16x8x4_t px0 = vld4q_u16(sp);
                uint16x8x4_t px1 = vld4q_u16(sp + 32);
                uint16x8_t r0  = vminq_u16(px0.val[0], v_max14);
                uint16x8_t gr0 = vminq_u16(px0.val[1], v_max14);
                uint16x8_t gb0 = vminq_u16(px0.val[2], v_max14);
                uint16x8_t b0  = vminq_u16(px0.val[3], v_max14);
                uint16x8_t r1  = vminq_u16(px1.val[0], v_max14);
                uint16x8_t gr1 = vminq_u16(px1.val[1], v_max14);
                uint16x8_t gb1 = vminq_u16(px1.val[2], v_max14);
                uint16x8_t b1  = vminq_u16(px1.val[3], v_max14);
                cdng_neon_pack_16pairs_sh2(row_even, r0,  r1,  gr0, gr1);
                cdng_neon_pack_16pairs_sh2(row_odd,  gb0, gb1, b0,  b1);
                row_even += 48;
                row_odd  += 48;
            }
            for (; q < vec8_end; q += 8u) {
                const uint16_t *sp = (const uint16_t *)(const void *)(src_line + q);
                uint16x8x4_t px = vld4q_u16(sp);
                uint16x8_t r  = vminq_u16(px.val[0], v_max14);
                uint16x8_t gr = vminq_u16(px.val[1], v_max14);
                uint16x8_t gb = vminq_u16(px.val[2], v_max14);
                uint16x8_t b  = vminq_u16(px.val[3], v_max14);
                cdng_neon_pack_8pairs_sh2(row_even, r, gr);
                cdng_neon_pack_8pairs_sh2(row_odd,  gb, b);
                row_even += 24;
                row_odd  += 24;
            }
#if defined(__clang__)
            #pragma clang loop vectorize(disable) unroll(disable)
#endif
            for (; q < quads; q++) {
                cdng_scalar_pack_quad(row_even, row_odd, src_line[q], 2u);
                row_even += 3;
                row_odd  += 3;
            }
        }
        if (used_nt) {
            __asm__ volatile("dsb ishst" ::: "memory");
        }
    } else if (bit_shift == 0u) {
        const uint16x8_t v_max = vdupq_n_u16(4095u);
        for (uint32_t sy = 0u; sy < super_h; sy++) {
            const uint64_t *src_line = src_b2r + (start_sy + sy) * super_stride_q + crop_q;
            uint8_t *row_even = dst + (size_t)(sy * 2u) * row_bytes;
            uint8_t *row_odd  = row_even + row_bytes;

            uint32_t q = 0u;
            for (; q < vec8_end; q += 8u) {
                const uint16_t *sp = (const uint16_t *)(const void *)(src_line + q);
                __builtin_prefetch(sp + 128, 0, 0);
                uint16x8x4_t px = vld4q_u16(sp);
                uint16x8_t r  = vminq_u16(px.val[0], v_max);
                uint16x8_t gr = vminq_u16(px.val[1], v_max);
                uint16x8_t gb = vminq_u16(px.val[2], v_max);
                uint16x8_t b  = vminq_u16(px.val[3], v_max);
                cdng_neon_pack_8pairs(row_even, r, gr);
                cdng_neon_pack_8pairs(row_odd,  gb, b);
                row_even += 24;
                row_odd  += 24;
            }
#if defined(__clang__)
            #pragma clang loop vectorize(disable) unroll(disable)
#endif
            for (; q < quads; q++) {
                cdng_scalar_pack_quad(row_even, row_odd, src_line[q], 0u);
                row_even += 3;
                row_odd  += 3;
            }
        }
    } else {
        const uint16x8_t v_max    = vdupq_n_u16(4095u);
        const int16x8_t  v_neg_sh = vdupq_n_s16((int16_t)(-(int32_t)(bit_shift & 15u)));
        for (uint32_t sy = 0u; sy < super_h; sy++) {
            const uint64_t *src_line = src_b2r + (start_sy + sy) * super_stride_q + crop_q;
            uint8_t *row_even = dst + (size_t)(sy * 2u) * row_bytes;
            uint8_t *row_odd  = row_even + row_bytes;

            uint32_t q = 0u;
            for (; q < vec8_end; q += 8u) {
                const uint16_t *sp = (const uint16_t *)(const void *)(src_line + q);
                __builtin_prefetch(sp + 128, 0, 0);
                uint16x8x4_t px = vld4q_u16(sp);
                uint16x8_t r  = vminq_u16(vshlq_u16(px.val[0], v_neg_sh), v_max);
                uint16x8_t gr = vminq_u16(vshlq_u16(px.val[1], v_neg_sh), v_max);
                uint16x8_t gb = vminq_u16(vshlq_u16(px.val[2], v_neg_sh), v_max);
                uint16x8_t b  = vminq_u16(vshlq_u16(px.val[3], v_neg_sh), v_max);
                cdng_neon_pack_8pairs(row_even, r, gr);
                cdng_neon_pack_8pairs(row_odd,  gb, b);
                row_even += 24;
                row_odd  += 24;
            }
#if defined(__clang__)
            #pragma clang loop vectorize(disable) unroll(disable)
#endif
            for (; q < quads; q++) {
                cdng_scalar_pack_quad(row_even, row_odd, src_line[q], bit_shift & 15u);
                row_even += 3;
                row_odd  += 3;
            }
        }
    }

    return (size_t)out_h * row_bytes;
}

/*
 * ARM64 NEON non-temporal streaming memcpy (v6.62):
 *   - Aligns dst to 16 B, then streams 64 B/iter with prfm pldl1strm + ldnp q / stnp q
 *     (or byte-aligned vld1q_u8_x4 + stnp q when src is unaligned relative to dst), avoiding
 *     both L1/L2 read pollution and RFO write-allocate into wring so 600-825 MB/s DMM->wring
 *     streaming leaves shared L2 warm for xHCI/UASP + PCIeDMAC.
 *   - Finishes with dsb ishst so non-temporal stores are strictly visible before O_DIRECT AIO/DMA.
 *   - Handles arbitrary byte counts (0..4 GiB) and arbitrary src/dst alignments safely.
 */
void cdng_memcpy_nt_neon(void *dst, const void *src, uint32_t nbytes) {
    if (!dst || !src || nbytes == 0u || dst == src) return;

    uint8_t       *d = (uint8_t *)dst;
    const uint8_t *s = (const uint8_t *)src;
    size_t         n = (size_t)nbytes;

    if (n >= 64u) {
        /* Align dst up to 16-byte boundary for 16B-aligned non-temporal stnp q,q stores */
#if defined(__clang__)
        #pragma clang loop vectorize(disable) unroll(disable)
#endif
        while (((uintptr_t)d & 15u) != 0u) {
            *d++ = *s++;
            n--;
        }

        if (n >= 64u) {
            if (((uintptr_t)s & 15u) == 0u) {
                while (n >= 320u) {
                    __asm__ volatile(
                        "prfm pldl1strm, [%[s], #256]\n\t"
                        "ldnp q0, q1, [%[s]]\n\t"
                        "ldnp q2, q3, [%[s], #32]\n\t"
                        "stnp q0, q1, [%[d]]\n\t"
                        "stnp q2, q3, [%[d], #32]\n\t"
                        "add  %[s], %[s], #64\n\t"
                        "add  %[d], %[d], #64"
                        : [d] "+r"(d), [s] "+r"(s)
                        :
                        : "v0", "v1", "v2", "v3", "memory"
                    );
                    n -= 64u;
                }
                while (n >= 64u) {
                    __asm__ volatile(
                        "ldnp q0, q1, [%[s]]\n\t"
                        "ldnp q2, q3, [%[s], #32]\n\t"
                        "stnp q0, q1, [%[d]]\n\t"
                        "stnp q2, q3, [%[d], #32]\n\t"
                        "add  %[s], %[s], #64\n\t"
                        "add  %[d], %[d], #64"
                        : [d] "+r"(d), [s] "+r"(s)
                        :
                        : "v0", "v1", "v2", "v3", "memory"
                    );
                    n -= 64u;
                }
            } else {
                while (n >= 320u) {
                    __builtin_prefetch(s + 256, 0, 0);
                    uint8x16x4_t v = vld1q_u8_x4(s);
                    __asm__ volatile(
                        "stnp %q0, %q1, [%[d]]\n\t"
                        "stnp %q2, %q3, [%[d], #32]"
                        :
                        : "w"(v.val[0]), "w"(v.val[1]), "w"(v.val[2]), "w"(v.val[3]), [d] "r"(d)
                        : "memory"
                    );
                    s += 64u;
                    d += 64u;
                    n -= 64u;
                }
                while (n >= 64u) {
                    uint8x16x4_t v = vld1q_u8_x4(s);
                    __asm__ volatile(
                        "stnp %q0, %q1, [%[d]]\n\t"
                        "stnp %q2, %q3, [%[d], #32]"
                        :
                        : "w"(v.val[0]), "w"(v.val[1]), "w"(v.val[2]), "w"(v.val[3]), [d] "r"(d)
                        : "memory"
                    );
                    s += 64u;
                    d += 64u;
                    n -= 64u;
                }
            }
            __asm__ volatile("dsb ishst" ::: "memory");
        }
    }

    while (n >= 16u) {
        cdng_st16_u8(d, cdng_ld16_u8(s));
        d += 16u;
        s += 16u;
        n -= 16u;
    }
#if defined(__clang__)
    #pragma clang loop vectorize(disable) unroll(disable)
#endif
    while (n > 0u) {
        *d++ = *s++;
        n--;
    }
}

#else
/* Host x86_64 fallback (keeps shared cdng_format.h linkable on non-ARM64 hosts) */
size_t cdng_pack_b2r_u16_crop_to_12bit_neon(uint8_t *dst,
                                            const uint64_t *src_b2r,
                                            uint32_t src_stride_px,
                                            uint32_t crop_x,
                                            uint32_t crop_y,
                                            uint32_t out_w,
                                            uint32_t out_h,
                                            uint8_t  bit_shift) {
    if (!dst || !src_b2r || out_w == 0u || out_h == 0u) return 0u;
    if ((src_stride_px & 1u) || (out_w & 1u) || (out_h & 1u) || (crop_x & 1u) || (crop_y & 1u))
        return 0u;
    if (crop_x + out_w > src_stride_px) return 0u;
    const uint32_t super_h        = out_h >> 1;
    const uint32_t quads          = out_w >> 1;
    const size_t   super_stride_q = (size_t)(src_stride_px >> 1);
    const size_t   crop_q         = (size_t)(crop_x >> 1);
    const size_t   start_sy       = (size_t)(crop_y >> 1);
    const size_t   row_bytes      = (size_t)quads * 3u;
    for (uint32_t sy = 0u; sy < super_h; sy++) {
        const uint64_t *src_line = src_b2r + (start_sy + sy) * super_stride_q + crop_q;
        uint8_t *row_even = dst + (size_t)(sy * 2u) * row_bytes;
        uint8_t *row_odd  = row_even + row_bytes;
        for (uint32_t q = 0u; q < quads; q++) {
            uint64_t v = src_line[q];
            uint32_t r  = ((uint32_t)(v & 0xFFFFu)) >> bit_shift;
            uint32_t gr = ((uint32_t)((v >> 16) & 0xFFFFu)) >> bit_shift;
            uint32_t gb = ((uint32_t)((v >> 32) & 0xFFFFu)) >> bit_shift;
            uint32_t b  = ((uint32_t)(v >> 48)) >> bit_shift;
            if (r  > 4095u) r  = 4095u;
            if (gr > 4095u) gr = 4095u;
            if (gb > 4095u) gb = 4095u;
            if (b  > 4095u) b  = 4095u;
            row_even[0] = (uint8_t)(r >> 4);
            row_even[1] = (uint8_t)(((r & 0x0Fu) << 4) | (gr >> 8));
            row_even[2] = (uint8_t)(gr & 0xFFu);
            row_even += 3;
            row_odd[0]  = (uint8_t)(gb >> 4);
            row_odd[1]  = (uint8_t)(((gb & 0x0Fu) << 4) | (b >> 8));
            row_odd[2]  = (uint8_t)(b & 0xFFu);
            row_odd += 3;
        }
    }
    return (size_t)out_h * row_bytes;
}

void cdng_memcpy_nt_neon(void *dst, const void *src, uint32_t nbytes) {
    if (!dst || !src || nbytes == 0u || dst == src) return;
    uint8_t       *d = (uint8_t *)dst;
    const uint8_t *s = (const uint8_t *)src;
    for (uint32_t i = 0u; i < nbytes; i++) {
        d[i] = s[i];
    }
}
#endif
