/* GPL-3.0. Unified OpenGate (4K/5.7K 24/25p) + 0x5002 3.5K OG/HD (60/50/30/25/24p) format policy. */
#include "movie_format.h"

/* { xavc_s_4k=7, frame_rate_24p=4, quality_24p_100m_422_10=16, frame_rate_25p=3, quality_25p_140m_422_10=14 } */
const og_native_values og_a7m4_values = { 7u, 4u, 16u, 3u, 14u };

#ifdef AP_MAINLINE_SHARED_UTIL
int og_mode_is_legacy_og(og_mode m) { return m == OG_4K_32 || m == OG_57K_32; }
int og_mode_is_35k_og(og_mode m) { return m == OG_35K_HS_OG || m == OG_35K_S_OG; }
int og_mode_is_og32(og_mode m) { return m >= OG_4K_32 && m <= OG_35K_S_OG; }
int og_mode_is_35k_hd(og_mode m) { return m == OG_35K_S_HD || m == OG_35K_HS_HD; }
int og_mode_is_35k(og_mode m) { return m >= OG_35K_HS_OG && m <= OG_35K_HS_HD; }
int og_mode_is_58k(og_mode m) { return m == OG_58K_HS_4K || m == OG_58K_SI_HD; }
int og_fps_matches_tv(uint32_t fps, int ntsc)
{
    return ntsc ? (fps == 0u || fps == 2u || fps == 4u) : (fps == 1u || fps == 3u);
}
int og_valid_legacy_og_quality(uint32_t q, int ntsc)
{
    return ntsc ? (q == 16u || q == 18u || q == 22u)
                : (q == 14u || q == 18u || q == 22u);
}
#endif

static const og_movie_profile profiles[OG_MODE_COUNT - 1u] = {
    { OG_4K_32,     3840, 2560 },
    { OG_57K_32,    5760, 3840 },
    { OG_35K_HS_OG, 3456, 2304 },
    { OG_35K_S_OG,  3456, 2304 },
    { OG_35K_S_HD,  1920, 1080 },
    { OG_35K_HS_HD, 1920, 1080 },
    { OG_58K_HS_4K, 3840, 2160 },
    { OG_58K_SI_HD, 1920, 1080 },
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
                   og_valid_legacy_og_quality(config->quality, 1);
        return config->frame_rate == native->frame_rate_25p &&
               og_valid_legacy_og_quality(config->quality, 0);
    }
    if (og_mode_is_35k_og(config->mode))
        return config->format == native->xavc_s_4k && og_fps_matches_tv(config->frame_rate, ntsc);
    if (og_mode_is_35k_hd(config->mode))
        return config->format == 8u && og_fps_matches_tv(config->frame_rate, ntsc);
    if (config->mode == OG_58K_HS_4K)
        return !ntsc && config->format == 6u && config->frame_rate == 1u;
    if (config->mode == OG_58K_SI_HD)
        return !ntsc && config->format == 10u && config->frame_rate == 1u;
    return 0;
}

static int readout_ok_for(og_mode mode, og_readout readout, int allow_forced)
{
    if (readout == OG_READOUT_FULL) return 1;
    if ((allow_forced || og_mode_is_35k(mode) || og_mode_is_58k(mode)) &&
        readout == OG_READOUT_FORCED_CROP)
        return 1;
    return 0;
}

static int proxy_ok_for(og_mode mode, int proxy)
{
    if (og_mode_is_35k_hd(mode) || og_mode_is_58k(mode)) return 1;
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
        uint32_t def_qual = ntsc ? native->quality_422_10_100m : native->quality_25p_422_10_140m;
        uint32_t qual = (ordinary && og_valid_legacy_og_quality(ordinary->quality, ntsc))
                            ? ordinary->quality : def_qual;
        *out = (og_movie_config){ mode, native->xavc_s_4k, fps, qual, profile->width, profile->height };
        return OG_SWITCH_OK;
    }
    if (og_mode_is_58k(mode)) {
        if (ntsc) return OG_SWITCH_UNSUPPORTED;
        uint32_t fmt = (mode == OG_58K_HS_4K) ? 6u : 10u;
        *out = (og_movie_config){ mode, fmt, 1u, 0u, profile->width, profile->height };
        return OG_SWITCH_OK;
    }
    uint32_t fmt = og_mode_is_35k_hd(mode) ? 8u : native->xavc_s_4k;
    uint32_t fps = (ordinary && og_fps_matches_tv(ordinary->frame_rate, ntsc))
                       ? ordinary->frame_rate
                       : (ntsc ? 0u : 1u);
    *out = (og_movie_config){ mode, fmt, fps, 0u, profile->width, profile->height };
    return OG_SWITCH_OK;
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
    if (!state->ops.submit(state->ops.user, state->request_id, &state->target))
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
    state->recovering = 0;
    state->failure = OG_SWITCH_OK;
    return submit(state);
}

static og_switch_result recover(og_movie_switch *state, og_switch_result failure)
{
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
    if (request_id != state->request_id || state->phase != OG_SWITCH_WAITING)
        return OG_SWITCH_STALE;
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
    og_status result = state->ops.apply(state->ops.user, state->target.mode);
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
    if (request_id != state->request_id ||
        (state->phase != OG_SWITCH_WAITING && state->phase != OG_SWITCH_APPLIED))
        return OG_SWITCH_STALE;
    if (!observed->movie || observed->context_id != state->context_id) {
        state->phase = OG_SWITCH_FAULT;
        return state->result = OG_SWITCH_NOT_READY;
    }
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
        return state->result = state->failure;
    }
    state->save_pending = state->ops.save(state->ops.user, state->active.mode) != OG_OK;
    return state->result = state->save_pending ? OG_SWITCH_NOT_SAVED : OG_SWITCH_OK;
}
