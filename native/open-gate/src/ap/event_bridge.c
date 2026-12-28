/* GPL-3.0. Unified AP runtime bridge chaining over R358's SetMovieParam / EnterRec / ExitRec hooks.
 * Lean production build: zero runtime event serialization or trace-only hooks. */
#include "og.h"
#include "movie_adapter.h"
#include "og_config.h"
#include <stddef.h>

extern void *memcpy(void *, const void *, size_t);
extern int og_event_runtime_start(uint64_t build_id);
extern int previous_mpr_init(const void *);
extern int previous_mpr_set_movie_param_1(const void *);
extern int previous_mpr_set_movie_param_2(const void *);
extern int previous_mpr_enter_rec(const void *);
extern int previous_mpr_exit_rec(const void *);
extern void previous_sequence_assign(void *, uint32_t, uint64_t, void *);
extern void port_mpr_enter_callback(const void *);
extern void port_mpr_stopped_callback(const void *);
extern void port_mpr_all_written_callback(const void *);
extern void port_mpr_exit_callback(const void *);
extern void port_mpr_started_callback(const void *);
extern void ap_dcal_stage0_enable(void);
extern void ap_hsb_enable(void);
extern void ap_cdng_enable(void);
extern void ap_pblut_on_power_on(void);
extern void og_cp_power_suspend(void);
extern void og_cp_power_ready(void);
extern void previous_seq_power_off_enter(void *);
extern uint64_t previous_seq_boot_done(uint32_t, const char *);
extern void previous_seq_power_on_done(void *, void *);

void (*port_previous_mpr_callbacks[5])(const void *);
static uint32_t boot_state, init_seen;

static void start_once(void)
{
    uint32_t expected = 0;
    if (__atomic_compare_exchange_n(&boot_state, &expected, 1, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
        int result = og_event_runtime_start(OG_EVENT_BUILD_ID);
        if (result == 0) {
            ap_dcal_stage0_enable();
            ap_hsb_enable();
            ap_cdng_enable();
        }
        __atomic_store_n(&boot_state, result ? 0u : 2u, __ATOMIC_RELEASE);
    }
}

void port_ensure_event_runtime(void) { start_once(); }

void port_power_on(void)
{
    start_once();
    ap_pblut_on_power_on();
    og_movie_adapter_on_power_on();
}

/* Main 6.47: True STR Suspend / Boot / Resume / Power-Off-Cancel lifecycle hooks (0 conflict with Stage 1C).
 *   - sequence_power_off::run @ 0x34b84dc (1.18 s before CP OFF): clear cp_ready=0 & quiesce CDNG DMA.
 *   - sequence_boot::run sole exit @ 0x317ac44 (runs on BOTH cold boot & STR resume across Photo/Movie/Playback):
 *     ensure 50 Hz tick runtime started (even on PLAY-button Playback boot) & mark CP ready.
 *   - sequence_power_on::run @ 0x34ba614 & sequence_power_off_cancel::run epilogue @ 0x34ba54c: mark CP ready. */
void port_seq_power_off_enter(void *a0)
{
    og_cp_power_suspend();
    previous_seq_power_off_enter(a0);
}

uint64_t port_seq_boot_done(uint32_t a0, const char *a1)
{
    uint64_t ret = previous_seq_boot_done(a0, a1);
    start_once();
    og_cp_power_ready();
    return ret;
}

void port_seq_power_on_done(void *a0, void *a1)
{
    previous_seq_power_on_done(a0, a1);
    if (a1 && *(const uint32_t *)a1 == 0u) {
        start_once();
        og_cp_power_ready();
    }
}

uint64_t port_seq_power_off_cancel_done(uint64_t ret)
{
    og_cp_power_ready();
    return ret;
}

int port_mpr_init(const void *input)
{
    start_once();
    uint32_t expected = 0;
    int first = __atomic_compare_exchange_n(&init_seen, &expected, 1, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
    _Alignas(8) unsigned char copy[0x1f0];
    memcpy(copy, input, sizeof(copy));
    /* Wrap only the 5 functional callbacks (enter/stopped/all_written/exit/started); skip trace-only +0x60. */
    const unsigned offsets[5] = { 0x38, 0x50, 0x68, 0x40, 0x48 };
    void (* volatile wrappers[5])(const void *);
    wrappers[0] = port_mpr_enter_callback;
    wrappers[1] = port_mpr_stopped_callback;
    wrappers[2] = port_mpr_all_written_callback;
    wrappers[3] = port_mpr_exit_callback;
    wrappers[4] = port_mpr_started_callback;
    if (!first) {
        for (unsigned i = 0; i < 5; i++) {
            void (*original)(const void *) = *(void (**)(const void *))(copy + offsets[i]);
            if (original != port_previous_mpr_callbacks[i])
                return previous_mpr_init(input);
        }
    }
    for (unsigned i = 0; i < 5; i++) {
        void (**slot)(const void *) = (void (**)(const void *))(copy + offsets[i]);
        if (first) port_previous_mpr_callbacks[i] = *slot;
        if (*slot) *slot = wrappers[i];
    }
    return previous_mpr_init(copy);
}

static void rewrite_hevc_slot(unsigned char *buf, size_t comb_off, size_t vq_off, uint32_t mode)
{
    uint32_t *comb = (uint32_t *)(buf + comb_off);
    uint32_t *vq = (uint32_t *)(buf + vq_off);
    /* Main 6.10: Only rewrite *vq when *comb matches the expected AVC carrier so Stock XAVC S HD 60M
     * is never corrupted during OG_35K_HS_OG -> Stock XAVC S HD transitions. */
    uint32_t c = *comb;
    if (mode == (uint32_t)OG_35K_HS_OG) {
        if ((c & ~2u) == 0u) {
            *comb = c + 5u; /* AVC 4K 4:2:0/4:2:2 -> HEVC 4K 10b */
            if (*vq == 0x0au) *vq = 0x0eu;   /* 60M -> 50M (stock HEVC 4K 30/25/24p) */
        }
    } else if (mode == (uint32_t)OG_35K_HS_HD) {
        if ((c & ~2u) == 1u) {
            *comb = c + 5u; /* AVC HD 4:2:0/4:2:2 -> HEVC HD 10b */
            uint32_t q = *vq;
            if (q == 0x1fu) *vq = 0x0eu;     /* 40M (S&Q 24p raw=31) -> 50M (syn[140]) */
            else if (q < 8u && ((0xc4u >> q) & 1u)) *vq = 0x08u; /* 16M/21M/12M -> 25M */
        }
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

static int mpr_set_movie_param_common(const void *input, uint32_t idx)
{
    og_movie_adapter_on_native_activity();
    _Alignas(8) unsigned char copy[0x1d8];
    const void *arg = maybe_rewrite_movie_param(input, copy);
    return idx ? previous_mpr_set_movie_param_2(arg) : previous_mpr_set_movie_param_1(arg);
}
int port_mpr_set_movie_param_1(const void *input) { return mpr_set_movie_param_common(input, 0u); }
int port_mpr_set_movie_param_2(const void *input) { return mpr_set_movie_param_common(input, 1u); }

int port_mpr_enter_rec(const void *input)
{
    og_movie_adapter_on_native_activity();
    return previous_mpr_enter_rec(input);
}

int port_mpr_exit_rec(const void *input)
{
    og_movie_adapter_on_native_activity();
    return previous_mpr_exit_rec(input);
}

void port_trace_mpr_callback(const uint32_t *payload, unsigned id)
{
    if (id == 0x1030u) {
        og_movie_adapter_on_enter_rec((int32_t)payload[2]);
    } else if (id == 0x1031u) {
        og_movie_adapter_on_exit_rec((int32_t)payload[2]);
        if (payload[2] == 0u) og_movie_adapter_on_rec_state(0, 0);
    } else if (id == 0x1006u) {
        if (payload[2] == 0u) og_movie_adapter_on_rec_state(1, 1);
    } else if (id == 0x1007u) {
        og_movie_adapter_on_rec_state(0, payload[2] == 0u ? 1 : 0);
    } else if (id == 0x100au) {
        og_movie_adapter_on_rec_state(0, 0);
    }
}

void port_sequence_assign(void *sequence, uint32_t family, uint64_t token, void *manager)
{
    previous_sequence_assign(sequence, family, token, manager);
    if (family == 0xf3u)
        og_movie_adapter_on_seq_assigned(token);
}

void port_on_sequence_return(const void *sequence)
{
    const unsigned char *header = *(const unsigned char *const *)((const unsigned char *)sequence + 8);
    if (*(const uint32_t *)(header + 8) == 0xf3u)
        og_movie_adapter_on_seq_return(*(const uint64_t *)(header + 16));
}
