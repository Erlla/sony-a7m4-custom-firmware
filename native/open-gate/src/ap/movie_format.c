/* GPL-3.0. Unified OpenGate (4K/5.7K 24/25p) + 0x5002 3.5K OG/HD (60/50/30/25/24p) format policy. */
#include "movie_format.h"

void og_movie_set_trace(og_movie_switch *state, void (*callback)(void *, const og_event *), void *user)
{
    state->trace = callback;
    state->trace_user = user;
}

static void trace(og_movie_switch *state, unsigned event, uint64_t request,
                  int result, uint32_t arg0, uint32_t arg1)
{
    if (!state->trace) return;
    og_event value = {
        .source = OG_SOURCE_AP, .event = (uint8_t)event,
        .request_id = request, .context_id = state->context_id, .mode = state->target.mode,
        .result = result, .arg0 = arg0, .arg1 = arg1
    };
    state->trace(state->trace_user, &value);
}

static const og_movie_profile profiles[OG_MODE_COUNT - 1u] = {
    { OG_4K_32,     "XAVC S 4K 3:2 24/25P",   3840, 2560, 24000, 1001, 100000000 },
    { OG_57K_32,    "XAVC S 5.7K 3:2 24/25P", 5760, 3840, 24000, 1001, 300000000 },
    { OG_35K_HS_OG, "XAVC HS 3.5K OG",        3456, 2304, 60000, 1001, 200000000 },
    { OG_35K_S_OG,  "XAVC S 3.5K OG",         3456, 2304, 60000, 1001, 200000000 },
    { OG_35K_S_HD,  "XAVC S 3.5K HD",         1920, 1080, 60000, 1001,  50000000 },
    { OG_35K_HS_HD, "XAVC HS 3.5K HD",        1920, 1080, 60000, 1001,  50000000 },
};

const og_movie_profile *og_movie_profile_for(og_mode mode)
{
    if (mode < OG_4K_32 || mode >= OG_MODE_COUNT) return 0;
    return &profiles[(unsigned)mode - 1u];
}

static int same_config(const og_movie_config *a, const og_movie_config *b)
{
    return a->mode == b->mode && a->format == b->format &&
           a->frame_rate == b->frame_rate && a->quality == b->quality &&
           a->width == b->width && a->height == b->height;
}

static int matches_tv_carrier(const og_native_values *native, const og_movie_config *config, int ntsc)
{
    if (og_mode_is_legacy_og(config->mode)) {
        if (config->format != native->xavc_s_4k) return 0;
        if (ntsc)
            return config->frame_rate == native->frame_rate_24p &&
                   config->quality == native->quality_422_10_100m;
        return config->frame_rate == native->frame_rate_25p &&
               config->quality == native->quality_25p_422_10_140m;
    }
    if (og_mode_is_35k_og(config->mode))
        return config->format == native->xavc_s_4k && og_fps_matches_tv(config->frame_rate, ntsc);
    if (og_mode_is_35k_hd(config->mode))
        return config->format == 8u && og_fps_matches_tv(config->frame_rate, ntsc);
    return 0;
}

static int readout_ok_for(og_mode mode, og_readout readout, int allow_forced)
{
    if (readout == OG_READOUT_FULL) return 1;
    if ((allow_forced || og_mode_is_35k(mode)) && readout == OG_READOUT_FORCED_CROP) return 1;
    return 0;
}

static int proxy_ok_for(og_mode mode, int proxy)
{
    if (og_mode_is_35k_hd(mode)) return 1;
    return !proxy;
}

static int valid_target(const og_native_values *native, const og_movie_config *config)
{
    if ((unsigned)config->mode >= OG_MODE_COUNT || !config->width || !config->height) return 0;
    if (config->mode == OG_OFF) return 1;
    const og_movie_profile *profile = og_movie_profile_for(config->mode);
    if (!profile || config->width != profile->width || config->height != profile->height) return 0;
    return matches_tv_carrier(native, config, 1) || matches_tv_carrier(native, config, 0);
}

static int ready_for(const og_native_values *native, const og_movie_config *config,
                     const og_movie_observation *observed)
{
    if (!observed->ready || !observed->movie || observed->recording || observed->writer_busy ||
        !same_config(config, &observed->config)) return 0;
    return config->mode == OG_OFF ||
           (proxy_ok_for(config->mode, observed->proxy) &&
            readout_ok_for(config->mode, observed->readout, 0) &&
            matches_tv_carrier(native, config, observed->ntsc));
}

og_switch_result og_movie_switch_init(og_movie_switch *state, const og_native_values *native,
                                      const og_movie_ops *ops, const og_movie_observation *observed)
{
    if (!state || !native || !ops || !observed || !ops->submit || !ops->apply || !ops->save)
        return OG_SWITCH_INVALID;
    *state = (og_movie_switch){ .native = *native, .ops = *ops,
                                .active = observed->config, .context_id = observed->context_id };
    if (!valid_target(native, &observed->config) || !ready_for(native, &observed->config, observed)) {
        state->phase = OG_SWITCH_FAULT;
        return state->result = OG_SWITCH_NOT_READY;
    }
    state->phase = OG_SWITCH_IDLE;
    return state->result = OG_SWITCH_OK;
}

og_switch_result og_movie_target_for(const og_native_values *native, og_mode mode, int ntsc,
                                     const og_movie_config *ordinary, og_movie_config *out)
{
    if (!native || !out || (unsigned)mode >= OG_MODE_COUNT) return OG_SWITCH_INVALID;
    if (mode == OG_OFF) {
        if (!ordinary || ordinary->mode != OG_OFF || !valid_target(native, ordinary))
            return OG_SWITCH_INVALID;
        *out = *ordinary;
        return OG_SWITCH_OK;
    }
    const og_movie_profile *profile = og_movie_profile_for(mode);
    if (og_mode_is_legacy_og(mode)) {
        uint32_t fps = ntsc ? native->frame_rate_24p : native->frame_rate_25p;
        uint32_t qual = ntsc ? native->quality_422_10_100m : native->quality_25p_422_10_140m;
        *out = (og_movie_config){ mode, native->xavc_s_4k, fps, qual, profile->width, profile->height };
        return OG_SWITCH_OK;
    }
    uint32_t fmt = og_mode_is_35k_hd(mode) ? 8u : native->xavc_s_4k;
    uint32_t fps = (ordinary && og_fps_matches_tv(ordinary->frame_rate, ntsc))
                       ? ordinary->frame_rate
                       : (ntsc ? 0u : 1u);
    *out = (og_movie_config){ mode, fmt, fps, 0u, profile->width, profile->height };
    return OG_SWITCH_OK;
}

og_switch_result og_movie_target(const og_native_values *native, og_mode mode,
                                 const og_movie_config *ordinary, og_movie_config *out)
{
    return og_movie_target_for(native, mode, 1, ordinary, out);
}

static og_switch_result submit(og_movie_switch *state)
{
    if (state->request_id == UINT64_MAX) {
        state->phase = OG_SWITCH_FAULT;
        return state->result = OG_SWITCH_RECOVERY_FAILED;
    }
    state->request_id++;
    state->phase = OG_SWITCH_WAITING;
    state->result = OG_SWITCH_PENDING;
    trace(state, OG_EVENT_REQUEST, state->request_id, OG_SWITCH_PENDING,
          state->target.format, state->target.frame_rate);
    int submitted = state->ops.submit(state->ops.user, state->request_id, &state->target);
    trace(state, OG_EVENT_SUBMIT_RESULT, state->request_id, submitted,
          state->target.quality, state->phase);
    if (!submitted)
        return OG_SWITCH_PENDING;
    if (state->recovering) {
        state->phase = OG_SWITCH_FAULT;
        return state->result = OG_SWITCH_RECOVERY_FAILED;
    }
    state->phase = OG_SWITCH_IDLE;
    return state->result = OG_SWITCH_SUBMIT_FAILED;
}

og_switch_result og_movie_request(og_movie_switch *state, const og_movie_config *target,
                                  const og_movie_observation *observed)
{
    if (!state || !target || !observed || !valid_target(&state->native, target))
        return OG_SWITCH_INVALID;
    if (state->phase == OG_SWITCH_FAULT) return OG_SWITCH_NOT_READY;
    if (state->phase != OG_SWITCH_IDLE || observed->recording || observed->writer_busy)
        return OG_SWITCH_BUSY;
    if (observed->context_id != state->context_id || !ready_for(&state->native, &state->active, observed))
        return OG_SWITCH_NOT_READY;
    if (target->mode != OG_OFF &&
        (!matches_tv_carrier(&state->native, target, observed->ntsc) ||
         !proxy_ok_for(target->mode, observed->proxy) ||
         !readout_ok_for(target->mode, observed->readout, 1)))
        return OG_SWITCH_UNSUPPORTED;
    if (same_config(&state->active, target)) {
        if (state->save_pending) {
            if (state->ops.save(state->ops.user, state->active.mode) != OG_OK)
                return state->result = OG_SWITCH_NOT_SAVED;
            state->save_pending = 0;
        }
        return state->result = OG_SWITCH_OK;
    }
    state->previous = state->active;
    state->target = *target;
    state->recovering = state->cancelled = 0;
    state->failure = OG_SWITCH_OK;
    return submit(state);
}

static og_switch_result recover(og_movie_switch *state, og_switch_result failure)
{
    trace(state, OG_EVENT_RECOVERY, state->request_id, failure, state->recovering, state->previous.mode);
    if (state->recovering) {
        state->phase = OG_SWITCH_FAULT;
        return state->result = OG_SWITCH_RECOVERY_FAILED;
    }
    state->failure = failure;
    state->recovering = 1;
    state->target = state->previous;
    return submit(state);
}

og_switch_result og_movie_safe_point(og_movie_switch *state, uint64_t request_id,
                                     const og_movie_observation *observed, int parameters_quiesced)
{
    if (!state || !observed) return OG_SWITCH_INVALID;
    if (request_id != state->request_id || state->phase != OG_SWITCH_WAITING) {
        trace(state, OG_EVENT_STALE, request_id, OG_SWITCH_STALE, state->phase, 0);
        return OG_SWITCH_STALE;
    }
    if (state->failure == OG_SWITCH_APPLY_FAILED && !state->recovering)
        return OG_SWITCH_APPLY_FAILED;
    if (!observed->movie || observed->context_id != state->context_id) {
        state->phase = OG_SWITCH_FAULT;
        return state->result = OG_SWITCH_NOT_READY;
    }
    if (!parameters_quiesced || observed->recording || observed->writer_busy)
        return OG_SWITCH_BUSY;
    if (observed->config.format != state->target.format ||
        observed->config.frame_rate != state->target.frame_rate ||
        observed->config.quality != state->target.quality)
        return OG_SWITCH_NOT_READY;
    if (state->target.mode != OG_OFF &&
        (!matches_tv_carrier(&state->native, &state->target, observed->ntsc) ||
         !proxy_ok_for(state->target.mode, observed->proxy) ||
         !readout_ok_for(state->target.mode, observed->readout, 0)))
        return OG_SWITCH_UNSUPPORTED;
    if (state->cancelled && !state->recovering) return OG_SWITCH_CANCELLED;
    trace(state, OG_EVENT_SAFE_POINT, request_id, OG_SWITCH_OK, state->phase, 0);
    og_status result = state->ops.apply(state->ops.user, state->target.mode);
    trace(state, OG_EVENT_APPLY_RESULT, request_id, result, state->phase, 0);
    if (result != OG_OK) {
        state->failure = OG_SWITCH_APPLY_FAILED;
        if (result == OG_UNDO_FAILED) {
            state->phase = OG_SWITCH_FAULT;
            return state->result = OG_SWITCH_RECOVERY_FAILED;
        }
        return state->result = OG_SWITCH_APPLY_FAILED;
    }
    state->phase = OG_SWITCH_APPLIED;
    return OG_SWITCH_OK;
}

og_switch_result og_movie_complete(og_movie_switch *state, uint64_t request_id, int native_result,
                                   const og_movie_observation *observed)
{
    if (!state || !observed) return OG_SWITCH_INVALID;
    trace(state, OG_EVENT_NATIVE_RESULT, request_id, native_result, state->phase, observed->ready);
    if (request_id != state->request_id ||
        (state->phase != OG_SWITCH_WAITING && state->phase != OG_SWITCH_APPLIED)) {
        trace(state, OG_EVENT_STALE, request_id, OG_SWITCH_STALE, state->phase, 0);
        return OG_SWITCH_STALE;
    }
    if (!observed->movie || observed->context_id != state->context_id) {
        state->phase = OG_SWITCH_FAULT;
        return state->result = OG_SWITCH_NOT_READY;
    }
    if (state->cancelled && !state->recovering) return recover(state, OG_SWITCH_CANCELLED);
    if (native_result || state->phase != OG_SWITCH_APPLIED ||
        !ready_for(&state->native, &state->target, observed)) {
        og_switch_result failure = state->failure == OG_SWITCH_APPLY_FAILED ?
                                   OG_SWITCH_APPLY_FAILED : OG_SWITCH_BACKEND_FAILED;
        return recover(state, failure);
    }
    state->active = state->target;
    state->phase = OG_SWITCH_IDLE;
    if (state->recovering) {
        state->recovering = 0;
        trace(state, OG_EVENT_COMPLETE, request_id, state->failure, state->active.width, state->active.height);
        return state->result = state->failure;
    }
    state->save_pending = state->ops.save(state->ops.user, state->active.mode) != OG_OK;
    trace(state, OG_EVENT_COMPLETE, request_id, state->save_pending ? OG_SWITCH_NOT_SAVED : OG_SWITCH_OK,
          state->active.width, state->active.height);
    if (state->save_pending)
        return state->result = OG_SWITCH_NOT_SAVED;
    return state->result = OG_SWITCH_OK;
}

og_switch_result og_movie_cancel(og_movie_switch *state, uint64_t request_id)
{
    if (!state) return OG_SWITCH_INVALID;
    if (request_id != state->request_id ||
        (state->phase != OG_SWITCH_WAITING && state->phase != OG_SWITCH_APPLIED))
        return OG_SWITCH_STALE;
    state->cancelled = 1;
    trace(state, OG_EVENT_CANCEL, request_id, OG_SWITCH_CANCELLED, state->phase, 0);
    return OG_SWITCH_PENDING;
}

int og_movie_frame_rate_allowed(const og_movie_switch *state, uint32_t frame_rate)
{
    if (!state || state->phase != OG_SWITCH_IDLE) return 0;
    if (state->active.mode == OG_OFF) return 1;
    if (og_mode_is_35k(state->active.mode)) return frame_rate <= 4u;
    return frame_rate == state->native.frame_rate_24p ||
           frame_rate == state->native.frame_rate_25p;
}

int og_movie_can_record(const og_movie_switch *state, const og_movie_observation *observed)
{
    if (!state || !observed || state->phase != OG_SWITCH_IDLE ||
        observed->context_id != state->context_id) return 0;
    return ready_for(&state->native, &state->active, observed);
}
