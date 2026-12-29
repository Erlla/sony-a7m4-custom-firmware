/* GPL-3.0. Reclaim retired/dead slots in R49/R55/R310 FJ results[16] & joined[16]
 * when all 16 slots are occupied, preventing permanent 4KFF 0x5002 -> 0x0b20 fallback
 * after 16 SetMovieParam/EnterRec transactions without a cold reboot.
 *
 * All addresses resolve via PC-relative linker symbols (100% ASLR-safe, zero .data). */
#include <stddef.h>
#include <stdint.h>
#include "ap_common_util.h"

extern void *memset(void *dst, int value, size_t n);

extern unsigned char fj_results_sym[];   /* 0x09311e10: 16 x 0x70 B (struct result_slot) */
extern unsigned char fj_joined_sym[];    /* 0x093125a0: 16 x 0xe0 B (struct rj_result) */
extern unsigned char fj_binding_sym[];   /* 0x09312518: 2 x 0x40 B (struct request_binding) */
extern uint32_t fj_live_fn(const void *origin);
extern uint32_t fj_same_fn(const void *a, const void *b);

#define FJ_SLOTS           16u
#define FJ_RESULT_STRIDE   0x70u
#define FJ_RESULT_VAL_SIZE 0x68u
#define FJ_RESULT_COMMIT   0x68u
#define FJ_JOINED_STRIDE   0xe0u
#define FJ_BIND_STRIDE     0x40u

#define FJ_FLAG_PARTIAL        0x0001u
#define FJ_FLAG_SOURCE_EXPIRED 0x0002u
#define FJ_FLAG_CANCELLED      0x0004u
#define FJ_FLAG_DESTROYED      0x0008u
#define FJ_FLAG_DUPLICATE_SET  0x0200u
#define FJ_DEAD_MASK           (FJ_FLAG_SOURCE_EXPIRED | FJ_FLAG_CANCELLED | FJ_FLAG_DESTROYED)

#define rd32(p, off)      ap_util_rd32_le((p) + (off))
#define wr32(p, off, v)   ap_util_wr32_le((p) + (off), (v))
#define zero_bytes(p, n)  memset((p), 0, (n))
#ifdef AP_MAINLINE_SHARED_UTIL
#define rd64(p, off)      cdng_rd64((p) + (off))
#define wr64(p, off, v)   cdng_wr64((p) + (off), (v))
#else
static inline uint64_t rd64(const unsigned char *p, uint32_t off)
{
    return (uint64_t)ap_util_rd32_le(p + off) | ((uint64_t)ap_util_rd32_le(p + off + 4u) << 32);
}

static inline void wr64(unsigned char *p, uint32_t off, uint64_t v)
{
    ap_util_wr32_le(p + off, (uint32_t)v);
    ap_util_wr32_le(p + off + 4u, (uint32_t)(v >> 32));
}
#endif

static uint32_t slot_pinned_by_binding(uint32_t slot)
{
    for (uint32_t k = 0; k < 2u; ++k) {
        const unsigned char *b = fj_binding_sym + k * FJ_BIND_STRIDE;
        if (rd32(b, 0x30u) != 0u && rd32(b, 0x34u) == slot)
            return 1u;
    }
    return 0u;
}

/* Called from port_fj_note_set_alloc under the already-held FJ `occupied` lock
 * when `reserved == 16`. Reclaims the oldest (smallest creation_cookie) dead,
 * non-inflight, unpinned slot, zeroes its paired joined[slot], and publishes
 * the new Set record with ordinal = slot + 1 (keeping ordinal in 1..16).
 * Returns recycled slot index (0..15) on success, or -1 if all 16 are live. */
int32_t og_fj_note_set_reclaim(const void *origin, int32_t result, uint32_t site)
{
    int32_t best = -1;
    uint64_t best_cookie = ~UINT64_C(0);

    for (uint32_t i = 0; i < FJ_SLOTS; ++i) {
        const unsigned char *r = fj_results_sym + i * FJ_RESULT_STRIDE;
        if (rd32(r, 0x4cu) != 0u) /* inflight != 0 */
            continue;
        if (slot_pinned_by_binding(i))
            continue;
        uint32_t flags = rd32(r, 0x28u);
        if ((flags & FJ_DEAD_MASK) == 0u && fj_live_fn(r) != 0u)
            continue;
        uint64_t cookie = rd64(r, 0x10u);
        if (best < 0 || cookie < best_cookie) {
            best = (int32_t)i;
            best_cookie = cookie;
        }
    }
    if (best < 0)
        return -1;

    uint32_t slot = (uint32_t)best;
    unsigned char *dst = fj_results_sym + slot * FJ_RESULT_STRIDE;
    unsigned char *joined = fj_joined_sym + slot * FJ_JOINED_STRIDE;

    /* Unpublish slot and wipe both joined[slot] and results[slot].value. */
    __atomic_store_n((uint32_t *)(dst + FJ_RESULT_COMMIT), 0u, __ATOMIC_RELEASE);
    zero_bytes(joined, FJ_JOINED_STRIDE);
    zero_bytes(dst, FJ_RESULT_VAL_SIZE);

    uint32_t flags = FJ_FLAG_PARTIAL | (fj_live_fn(origin) ? 0u : FJ_FLAG_SOURCE_EXPIRED);
    for (uint32_t i = 0; i < FJ_SLOTS; ++i) {
        if (i == slot)
            continue;
        unsigned char *other = fj_results_sym + i * FJ_RESULT_STRIDE;
        if (__atomic_load_n((uint32_t *)(other + FJ_RESULT_COMMIT), __ATOMIC_ACQUIRE) == 0u)
            continue;
        if (fj_same_fn(origin, other) != 0u) {
            flags |= FJ_FLAG_DUPLICATE_SET;
            wr32(other, 0x28u, rd32(other, 0x28u) | FJ_FLAG_DUPLICATE_SET);
        }
    }

    __builtin_memcpy(dst, origin, 24u);
    wr32(dst, 0x18u, site);
    wr32(dst, 0x1cu, (uint32_t)result);
    wr64(dst, 0x20u, (uint64_t)(slot + 1u));
    wr32(dst, 0x28u, flags);
    __atomic_store_n((uint32_t *)(dst + FJ_RESULT_COMMIT), 1u, __ATOMIC_RELEASE);
    return best;
}
