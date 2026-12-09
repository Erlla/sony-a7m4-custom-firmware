/* GPL-3.0. Observe the pinned AP 0x4000 transport call and pre-sync CP/MPR before first CP_FMT_SEND. */
#include "event_runtime.h"
#include "movie_adapter.h"
#include <stddef.h>

extern void *memcpy(void *, const void *, size_t);
extern uintptr_t previous_cp_movie_format(uintptr_t, const void *, uintptr_t,
                                          uintptr_t, void *, uintptr_t);
static uint64_t next_call;

static void packet(unsigned kind, uint64_t call, const void *data, size_t bytes)
{
    og_event event = { .source = OG_SOURCE_AP, .event = (uint8_t)kind, .request_id = call,
                       .flags = OG_EVENT_UNCORRELATED | OG_EVENT_RESULT_UNKNOWN };
    memcpy((unsigned char *)&event + offsetof(og_event, context_id), data, bytes);
    og_event_runtime_emit(&event);
}

uintptr_t port_cp_movie_format(uintptr_t destination, const void *input, uintptr_t input_bytes,
                               uintptr_t command, void *output, uintptr_t output_bytes)
{
    /* This call site sends 20 bytes for 0x4000 and receives 12 bytes. Unexpected
     * arguments still reach the original transport, without reading buffers. */
    int observed = command == 0x4000 && input_bytes == 20 && output_bytes == 12;
    uint64_t call = 0;
    int pre_synced = 0;
    if (observed) {
        const uint8_t *in_b = (const uint8_t *)input;
        if (in_b[8] != 0xfeu)
            pre_synced = og_movie_adapter_before_cp_format(in_b[8], in_b[9]);
        call = __atomic_add_fetch(&next_call, 1, __ATOMIC_RELAXED);
        packet(OG_EVENT_CP_FORMAT_SEND, call, input, 20);
    }
    uintptr_t result = previous_cp_movie_format(destination, input, input_bytes,
                                                command, output, output_bytes);
    if (observed) {
        packet(OG_EVENT_CP_FORMAT_REPLY, call, output, 12);
        const uint8_t *in_b = (const uint8_t *)input;
        uint32_t reply_code = 0;
        memcpy(&reply_code, (const uint8_t *)output + 8, 4);
        og_movie_adapter_on_cp_reply(in_b[8], in_b[9], reply_code);
        if (pre_synced && reply_code != 0xf000u)
            og_movie_adapter_on_power_on();
    }
    return result;
}
