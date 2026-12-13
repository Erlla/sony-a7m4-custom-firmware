/* GPL-3.0. Observe the pinned AP 0x4000 transport call and pre-sync CP/MPR before first CP_FMT_SEND.
 * Split into pre/post C helpers invoked by zero-frame-overhead assembly thunks in event_bridge.S
 * so previous_cp_movie_format (0x35ed6e0) always executes with exact stock sp, x29, and LR (0x035f8e34),
 * preserving R310 0x093091f8 frame validation and 4K FF 20B -> 164B CMD 0x4000 expansion! */
#include "movie_adapter.h"
#include <stddef.h>

extern void *memcpy(void *, const void *, size_t);

#define CP_FMT_SLOTS 16u
typedef struct {
    uintptr_t frame_key;
    uint32_t pre_synced;
    uint32_t state; /* 0 = free, 1 = writing, 2 = ready */
} cp_fmt_inflight_t;

static cp_fmt_inflight_t inflight[CP_FMT_SLOTS];

void port_cp_movie_format_pre(uintptr_t destination, const void *input, uintptr_t input_bytes,
                              uintptr_t command, void *output, uintptr_t output_bytes,
                              uintptr_t frame_key)
{
    (void)destination;
    (void)output;
    if (!(command == 0x4000u && input_bytes == 20u && output_bytes == 12u))
        return;
    const uint8_t *in_b = (const uint8_t *)input;
    uint32_t pre_synced = 0u;
    if (in_b[8] != 0xfeu)
        pre_synced = (uint32_t)(og_movie_adapter_before_cp_format(in_b[8], in_b[9]) != 0);

    /* Reclaim any stale entry with the same frame_key (e.g., direct unit tests skipping epilogue). */
    for (uint32_t i = 0; i < CP_FMT_SLOTS; ++i) {
        if (__atomic_load_n(&inflight[i].state, __ATOMIC_ACQUIRE) == 2u &&
            inflight[i].frame_key == frame_key) {
            uint32_t expected = 2u;
            if (__atomic_compare_exchange_n(&inflight[i].state, &expected, 1u, 0,
                                            __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) {
                inflight[i].pre_synced = pre_synced;
                __atomic_store_n(&inflight[i].state, 2u, __ATOMIC_RELEASE);
                return;
            }
        }
    }
    for (uint32_t i = 0; i < CP_FMT_SLOTS; ++i) {
        uint32_t expected = 0u;
        if (__atomic_compare_exchange_n(&inflight[i].state, &expected, 1u, 0,
                                        __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) {
            inflight[i].frame_key = frame_key;
            inflight[i].pre_synced = pre_synced;
            __atomic_store_n(&inflight[i].state, 2u, __ATOMIC_RELEASE);
            return;
        }
    }
}

void port_cp_movie_format_post(uintptr_t frame_key, const void *input, const void *output)
{
    uint32_t pre_synced = 0u;
    int found = 0;
    for (uint32_t i = 0; i < CP_FMT_SLOTS; ++i) {
        if (__atomic_load_n(&inflight[i].state, __ATOMIC_ACQUIRE) == 2u &&
            inflight[i].frame_key == frame_key) {
            uint32_t expected = 2u;
            if (__atomic_compare_exchange_n(&inflight[i].state, &expected, 1u, 0,
                                            __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) {
                pre_synced = inflight[i].pre_synced;
                inflight[i].frame_key = 0u;
                __atomic_store_n(&inflight[i].state, 0u, __ATOMIC_RELEASE);
                found = 1;
                break;
            }
        }
    }
    if (!found)
        return;
    const uint8_t *in_b = (const uint8_t *)input;
    uint32_t reply_code = 0u;
    memcpy(&reply_code, (const uint8_t *)output + 8, 4u);
    og_movie_adapter_on_cp_reply(in_b[8], in_b[9], reply_code);
    if (pre_synced && reply_code != 0xf000u)
        og_movie_adapter_on_power_on();
}
