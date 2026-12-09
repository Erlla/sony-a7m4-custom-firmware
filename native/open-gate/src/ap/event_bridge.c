/* GPL-3.0. Unified AP event bridge chaining over R358's separate SetMovieParam / EnterRec / ExitRec hooks. */
#include "og.h"
#include "event_runtime.h"
#include "movie_adapter.h"
#include "og_config.h"
#include <stddef.h>

extern void *memcpy(void *, const void *, size_t);
extern int previous_mpr_init(const void *);
extern int previous_mpr_set_movie_param_1(const void *);
extern int previous_mpr_set_movie_param_2(const void *);
extern int previous_mpr_enter_rec(const void *);
extern int previous_mpr_exit_rec(const void *);
extern void previous_sequence_assign(void *, uint32_t, uint64_t, void *);
extern void port_mpr_enter_callback(const void *);
extern void port_mpr_stopped_callback(const void *);
extern void port_mpr_written_callback(const void *);
extern void port_mpr_all_written_callback(const void *);
extern void port_mpr_exit_callback(const void *);
extern void port_mpr_started_callback(const void *);

void (*port_previous_mpr_callbacks[6])(const void *);
static uint32_t boot_state, init_seen;

static void start_once(void)
{
    uint32_t expected = 0;
    if (__atomic_compare_exchange_n(&boot_state, &expected, 1, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
        int result = og_event_runtime_start(OG_EVENT_BUILD_ID);
        __atomic_store_n(&boot_state, result ? 0u : 2u, __ATOMIC_RELEASE);
    }
}
static void emit(unsigned kind, int result, uint32_t a, uint32_t b, unsigned flags)
{
    og_event event = { .source = OG_SOURCE_AP, .event = (uint8_t)kind, .result = result,
                       .arg0 = a, .arg1 = b, .flags = flags | OG_EVENT_UNCORRELATED };
    og_event_runtime_emit(&event);
}
void port_ensure_event_runtime(void) { start_once(); }
void port_power_on(void)
{
    start_once();
    og_movie_adapter_on_power_on();
}
int port_mpr_init(const void *input)
{
    start_once();
    uint32_t expected = 0;
    int first = __atomic_compare_exchange_n(&init_seen, &expected, 1, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
    _Alignas(8) unsigned char copy[0x1f0];
    memcpy(copy, input, sizeof(copy));
    const unsigned offsets[6] = { 0x38, 0x50, 0x60, 0x68, 0x40, 0x48 };
    void (* volatile wrappers[6])(const void *);
    wrappers[0] = port_mpr_enter_callback;
    wrappers[1] = port_mpr_stopped_callback;
    wrappers[2] = port_mpr_written_callback;
    wrappers[3] = port_mpr_all_written_callback;
    wrappers[4] = port_mpr_exit_callback;
    wrappers[5] = port_mpr_started_callback;
    if (!first) {
        for (unsigned i = 0; i < 6; i++) {
            void (*original)(const void *) = *(void (**)(const void *))(copy + offsets[i]);
            if (original != port_previous_mpr_callbacks[i]) {
                int result = previous_mpr_init(input);
                emit(OG_EVENT_MPR_INIT_RESULT, result, 0, 0, 0);
                return result;
            }
        }
    }
    for (unsigned i = 0; i < 6; i++) {
        void (**slot)(const void *) = (void (**)(const void *))(copy + offsets[i]);
        if (first) port_previous_mpr_callbacks[i] = *slot;
        if (*slot) *slot = wrappers[i];
    }
    int result = previous_mpr_init(copy);
    emit(OG_EVENT_MPR_INIT_RESULT, result, 1, 0, 0);
    return result;
}
extern uint32_t og_movie_adapter_active_mode(void);

static void rewrite_hevc_slot(unsigned char *buf, size_t comb_off, size_t vq_off, uint32_t mode)
{
    uint32_t *comb = (uint32_t *)(buf + comb_off);
    uint32_t *vq = (uint32_t *)(buf + vq_off);
    if (mode == (uint32_t)OG_35K_HS_OG) {
        if (*comb == 0u) *comb = 5u;      /* AVC 4K 4:2:0 8b  -> HEVC 4K 4:2:0 10b */
        else if (*comb == 2u) *comb = 7u; /* AVC 4K 4:2:2 10b -> HEVC 4K 4:2:2 10b */
        if (*vq == 0x0au) *vq = 0x0eu;    /* 60M -> 50M (stock HEVC 4K 30/25/24p)  */
    } else if (mode == (uint32_t)OG_35K_HS_HD) {
        if (*comb == 1u) *comb = 6u;      /* AVC HD 4:2:0 8b  -> HEVC HD 4:2:0 10b */
        else if (*comb == 3u) *comb = 8u; /* AVC HD 4:2:2 10b -> HEVC HD 4:2:2 10b */
        if (*vq == 0x06u) *vq = 0x08u;    /* 16M -> 25M (stock HEVC HD 30/25/24p)  */
    }
}

static const void *maybe_rewrite_movie_param(const void *input, unsigned char copy[0x1d8])
{
    uint32_t mode = og_movie_adapter_active_mode();
    if (!input || (mode != (uint32_t)OG_35K_HS_OG && mode != (uint32_t)OG_35K_HS_HD))
        return input;
    memcpy(copy, input, 0x1d8u);
    /* Rewrite ONLY main recording stream (+0x178/+0x17c). +0x1a6/+0x1a8/+0x1ac is the
     * Proxy stream (convert2proxyParams @ 0x3605b28) and MUST remain untouched so
     * Proxy Recording in XAVC HS 3.5K HD keeps its valid H.264 proxy codec/bitrate! */
    rewrite_hevc_slot(copy, 0x178u, 0x17cu, mode);
    return copy;
}

int port_mpr_set_movie_param_1(const void *input)
{
    og_movie_adapter_on_native_activity();
    emit(OG_EVENT_MPR_PARAM_REQUEST, 0, 0, 0, OG_EVENT_RESULT_UNKNOWN);
    _Alignas(8) unsigned char copy[0x1d8];
    const void *arg = maybe_rewrite_movie_param(input, copy);
    int result = previous_mpr_set_movie_param_1(arg);
    emit(OG_EVENT_MPR_PARAM_RESULT, result, 0, 0, 0);
    return result;
}
int port_mpr_set_movie_param_2(const void *input)
{
    og_movie_adapter_on_native_activity();
    emit(OG_EVENT_MPR_PARAM_REQUEST, 0, 1, 0, OG_EVENT_RESULT_UNKNOWN);
    _Alignas(8) unsigned char copy[0x1d8];
    const void *arg = maybe_rewrite_movie_param(input, copy);
    int result = previous_mpr_set_movie_param_2(arg);
    emit(OG_EVENT_MPR_PARAM_RESULT, result, 1, 0, 0);
    return result;
}
int port_mpr_enter_rec(const void *input)
{
    og_movie_adapter_on_native_activity();
    emit(OG_EVENT_MPR_ENTER_REQUEST, 0, 0, 0, OG_EVENT_RESULT_UNKNOWN);
    int result = previous_mpr_enter_rec(input);
    emit(OG_EVENT_MPR_ENTER_RESULT, result, 0, 0, 0);
    return result;
}
int port_mpr_exit_rec(const void *input)
{
    og_movie_adapter_on_native_activity();
    emit(OG_EVENT_MPR_EXIT_REQUEST, 0, 0, 0, OG_EVENT_RESULT_UNKNOWN);
    int result = previous_mpr_exit_rec(input);
    emit(OG_EVENT_MPR_EXIT_RESULT, result, 0, 0, 0);
    return result;
}
void port_trace_mpr_callback(const uint32_t *payload, unsigned id)
{
    og_event event = { .source = OG_SOURCE_MPR, .event = OG_EVENT_MPR_CALLBACK,
                       .arg0 = id, .arg1 = payload[1], .flags = OG_EVENT_UNCORRELATED };
    if (id == 0x1030 || id == 0x1031 || id == 0x1007 || id == 0x1006) event.result = (int32_t)payload[2];
    else if (id == 0x100a || id == 0x1009) event.result = (int32_t)payload[1];
    else event.flags |= OG_EVENT_RESULT_UNKNOWN;
    og_event_runtime_emit(&event);
    if (id == 0x1030) og_movie_adapter_on_enter_rec((int32_t)payload[2]);
    else if (id == 0x1031) {
        og_movie_adapter_on_exit_rec((int32_t)payload[2]);
        if (payload[2] == 0u) og_movie_adapter_on_rec_state(0, 0);
    }
    else if (id == 0x1006 && payload[2] == 0u) og_movie_adapter_on_rec_state(1, 1);
    else if (id == 0x1007) og_movie_adapter_on_rec_state(0, payload[2] == 0u ? 1 : 0);
    else if (id == 0x100a) og_movie_adapter_on_rec_state(0, 0);
    if (id == 0x1006) {
        og_event started = { .source = OG_SOURCE_MPR, .event = OG_EVENT_NATIVE_REC_STARTED,
                             .result = (int32_t)payload[2], .arg0 = payload[1], .arg1 = payload[3],
                             .flags = OG_EVENT_UNCORRELATED };
        memcpy((unsigned char *)&started + offsetof(og_event, request_id), payload + 8, 16);
        og_event_runtime_emit(&started);
    }
    if (id == 0x1007 || id == 0x1009) {
        og_event detail = { .source = OG_SOURCE_MPR, .event = OG_EVENT_MPR_CALLBACK_PAYLOAD,
                            .flags = OG_EVENT_UNCORRELATED | OG_EVENT_RESULT_UNKNOWN };
        memcpy((unsigned char *)&detail + offsetof(og_event, request_id), payload, 32);
        og_event_runtime_emit(&detail);
    }
}
void port_trace_rec_start(const unsigned char *input)
{
    og_event event = { .source = OG_SOURCE_AP, .event = OG_EVENT_NATIVE_REC_START,
                       .flags = OG_EVENT_UNCORRELATED | OG_EVENT_RESULT_UNKNOWN };
    memcpy((unsigned char *)&event + offsetof(og_event, request_id), input + 0x28, 16);
    og_event_runtime_emit(&event);
}
void port_sequence_assign(void *sequence, uint32_t family, uint64_t token, void *manager)
{
    previous_sequence_assign(sequence, family, token, manager);
    if (family == 0xf3) {
        emit(OG_EVENT_NATIVE_SEQUENCE_ASSIGNED, 0, (uint32_t)(token >> 32),
             (uint32_t)token, OG_EVENT_RESULT_UNKNOWN);
        og_movie_adapter_on_seq_assigned(token);
    }
}
void port_trace_sequence_run(const void *sequence, unsigned returned)
{
    const unsigned char *header = *(const unsigned char *const *)((const unsigned char *)sequence + 8);
    if (*(const uint32_t *)(header + 8) == 0xf3) {
        uint64_t token = *(const uint64_t *)(header + 16);
        emit(returned ? OG_EVENT_NATIVE_SEQUENCE_RUN_RETURN : OG_EVENT_NATIVE_SEQUENCE_RUN_BEGIN,
             0, (uint32_t)(token >> 32), (uint32_t)token, OG_EVENT_RESULT_UNKNOWN);
        if (returned) og_movie_adapter_on_seq_return(token);
    }
}
static void trace_enter_future(const void *payload, unsigned event, int result, unsigned flags)
{
    const uintptr_t *promise = *(const uintptr_t *const *)payload;
    if (!promise || !*promise) return;
    uint64_t future = *promise;
    emit(event, result, (uint32_t)(future >> 32), (uint32_t)future, flags);
}
void port_trace_enter_registered(const unsigned char *node, unsigned inserted)
{
    if ((inserted & 0xffu) && *(const uint32_t *)(node + 8) == 0x1030)
        trace_enter_future(*(const void *const *)(node + 16), OG_EVENT_NATIVE_ENTER_REGISTERED,
                           0, OG_EVENT_RESULT_UNKNOWN);
}
void port_trace_enter_accepted(const void *payload, int result)
{
    trace_enter_future(payload, OG_EVENT_NATIVE_ENTER_ACCEPTED, result, 0);
}
