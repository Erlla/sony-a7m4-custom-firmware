/*
 * Auto Review (Mechanical Shutter PreReview) Custom Creative Look fix for Sony ILCE-7M4 CP.
 *
 * Root cause (verified in cpapp-b.bin):
 *   1. SetPreReviewDevParam (0x0041fe30..0x00420238) calls PreReview Tone/Gamma builder
 *      0x0079d918 (same (ctx, cap) ABI as Main Photo 0x0079d0fa), which was missing the
 *      p3_photo_tone_defaults (0x00119805) hook that 0x0079d0fa receives via 0x00ba4ee2.
 *   2. During PreReview 3D-LUT grid binding at 0x0022325c, the frame enters with
 *      input[1]==1, input[2]==0, q[6]==0, q[12]==0x0b, meta[11]==1, whereas resident
 *      p3_grid_bind_frame (0x0011c4cd) only admits Main Photo (q[12]==6, meta[11]==3).
 *      Consequently p3_grid_bind_frame falls back to enable=0 (ST) for PreReview while
 *      the saved JPEG/HEIF Main Photo uses the Custom Creative Look.
 *
 * Zero-CRC-impact fix (keeps 0x00118000..0x0011e000 100% untouched):
 *   - arcl_prereview_tone_tramp (@ 0x0079d918): invokes p3_photo_tone_defaults(ctx, cap)
 *     when LUT runtime flag *(uint32_t *)0x01565ef0 == 1.
 *   - arcl_try_bind_prereview (@ 0x0022325c, chained ahead of 0x00ba55c0): when both
 *     0x01565ef0 == 1 and 0x01565f0c == 1 and the PreReview custom-look signature matches
 *     (input[0x2e] in [0xc0..0xfe], input[1]==1, input[2]==0, q[6]==0, q[12]==0x0b,
 *     meta[11]==1), binds the Photo 3D-LUT grid via stack copies (q_copy[12]=6,
 *     meta_copy[11]=3) into p3_grid_bind_frame(0x0011c4cd), updates ready[1] = enable so
 *     0x002233c2 retains [dst+0x18]=enable, and jumps to 0x002233a9 with the exact
 *     0x0011c528..0x0011c532 register contract. All non-PreReview frames fall straight
 *     through to 0x00ba55c1.
 */
#include <stdint.h>

#define ARCL_LUT_READY_VA    0x01565ef0u
#define ARCL_GRID_READY_VA   0x01565f0cu
#define ARCL_GRID_BIND_FN_VA 0x0011c4cdu

typedef uint32_t (*p3_grid_bind_frame_fn)(const void *sb_ctx, void *r8_out);

uint32_t arcl_try_bind_prereview(const void *sb_ctx, void *r8_out, const void *sl_input) {
    if (*(const volatile uint32_t *)(uintptr_t)ARCL_LUT_READY_VA != 1u
        || *(const volatile uint32_t *)(uintptr_t)ARCL_GRID_READY_VA != 1u) {
        return 0u;
    }
    if (sb_ctx == 0 || r8_out == 0 || sl_input == 0) {
        return 0u;
    }

    const uint8_t * const *sb_ptrs = (const uint8_t * const *)sb_ctx;
    uint8_t * const *r8_ptrs = (uint8_t * const *)r8_out;
    const uint8_t *input = sb_ptrs[0];
    const uint8_t *q = sb_ptrs[1];
    uint8_t *dst = r8_ptrs[2];
    const uint8_t *meta = r8_ptrs[4];
    uint8_t *ready = r8_ptrs[5];
    if (input == 0 || q == 0 || dst == 0 || meta == 0 || ready == 0) {
        return 0u;
    }

    /* Match strictly Custom Creative Look (0xc0..0xfe) on Mechanical Shutter PreReview */
    uint32_t look_id = input[0x2eu];
    if ((uint32_t)(look_id - 0xc0u) > 0x3eu) {
        return 0u;
    }
    if (input[1u] != 1u || input[2u] != 0u) {
        return 0u;
    }
    if (q[6u] != 0u || q[0x0cu] != 0x0bu || meta[0x0bu] != 1u) {
        return 0u;
    }

    uint8_t q_copy[32];
    uint8_t meta_copy[32];
    for (uint32_t i = 0u; i < 32u; ++i) {
        q_copy[i] = q[i];
        meta_copy[i] = meta[i];
    }
    q_copy[0x0cu] = 6u;
    meta_copy[0x0bu] = 3u;

    const void *sb_copy[2];
    sb_copy[0] = input;
    sb_copy[1] = q_copy;

    void *r8_copy[6];
    r8_copy[0] = 0;
    r8_copy[1] = 0;
    r8_copy[2] = dst;
    r8_copy[3] = 0;
    r8_copy[4] = meta_copy;
    r8_copy[5] = ready;

    uint32_t enable = ((p3_grid_bind_frame_fn)(uintptr_t)ARCL_GRID_BIND_FN_VA)(sb_copy, r8_copy);
    ready[1u] = (uint8_t)(enable & 1u);
    return 0x80000000u | (enable & 1u);
}
