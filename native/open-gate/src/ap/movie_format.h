/* GPL-3.0. Unified Format policy (4K/5.7K OG + 0x5002 3.5K OG/HD) and serialized state machine. */
#ifndef OG_MOVIE_FORMAT_H
#define OG_MOVIE_FORMAT_H
#include <stdint.h>
#include "og.h"

typedef struct {
    og_mode mode;
    uint32_t width, height;
} og_movie_profile;

typedef struct {
    uint32_t xavc_s_4k, frame_rate_24p, quality_422_10_100m;
    uint32_t frame_rate_25p, quality_25p_422_10_140m;
} og_native_values;

typedef struct {
    og_mode mode;
    uint32_t format, frame_rate, quality;
    uint32_t width, height;
} og_movie_config;

typedef enum { OG_READOUT_FULL, OG_READOUT_FORCED_CROP, OG_READOUT_CROP, OG_READOUT_UNKNOWN } og_readout;
typedef struct {
    og_movie_config config;
    uint64_t context_id;
    int movie, ntsc, proxy, recording, writer_busy, ready;
    og_readout readout;
} og_movie_observation;

typedef enum {
    OG_SWITCH_OK, OG_SWITCH_PENDING, OG_SWITCH_BUSY, OG_SWITCH_UNSUPPORTED,
    OG_SWITCH_NOT_READY, OG_SWITCH_SUBMIT_FAILED, OG_SWITCH_APPLY_FAILED,
    OG_SWITCH_BACKEND_FAILED, OG_SWITCH_NOT_SAVED, OG_SWITCH_RECOVERY_FAILED,
    OG_SWITCH_STALE, OG_SWITCH_CANCELLED, OG_SWITCH_INVALID
} og_switch_result;
typedef enum { OG_SWITCH_IDLE, OG_SWITCH_WAITING, OG_SWITCH_APPLIED, OG_SWITCH_FAULT } og_switch_phase;

typedef struct {
    void *user;
    int (*submit)(void *, uint64_t, const og_movie_config *);
    og_status (*apply)(void *, og_mode);
    og_status (*save)(void *, og_mode);
} og_movie_ops;

typedef struct {
    og_native_values native;
    og_movie_ops ops;
    og_movie_config active, target, previous;
    og_switch_phase phase;
    og_switch_result result, failure;
    uint64_t request_id, context_id;
    int recovering, save_pending;
} og_movie_switch;

#ifdef AP_MAINLINE_SHARED_UTIL
int og_mode_is_legacy_og(og_mode m);
int og_mode_is_35k_og(og_mode m);
int og_mode_is_og32(og_mode m);
int og_mode_is_35k_hd(og_mode m);
int og_mode_is_35k(og_mode m);
int og_mode_is_58k(og_mode m);
int og_fps_matches_tv(uint32_t fps, int ntsc);
int og_valid_legacy_og_quality(uint32_t q, int ntsc);
#else
static inline int og_mode_is_legacy_og(og_mode m) { return m == OG_4K_32 || m == OG_57K_32; }
static inline int og_mode_is_35k_og(og_mode m) { return m == OG_35K_HS_OG || m == OG_35K_S_OG; }
static inline int og_mode_is_og32(og_mode m) { return m >= OG_4K_32 && m <= OG_35K_S_OG; }
static inline int og_mode_is_35k_hd(og_mode m) { return m == OG_35K_S_HD || m == OG_35K_HS_HD; }
static inline int og_mode_is_35k(og_mode m) { return m >= OG_35K_HS_OG && m <= OG_35K_HS_HD; }
static inline int og_mode_is_58k(og_mode m) { return m == OG_58K_HS_4K || m == OG_58K_SI_HD; }
static inline int og_fps_matches_tv(uint32_t fps, int ntsc)
{
    return ntsc ? (fps == 0u || fps == 2u || fps == 4u) : (fps == 1u || fps == 3u);
}
/* Valid XAVC S 4K 24p (0x53c: 16/18/22) and 25p (0x53b: 14/18/22) bitrates for Legacy OG. */
static inline int og_valid_legacy_og_quality(uint32_t q, int ntsc)
{
    return ntsc ? (q == 16u || q == 18u || q == 22u)
                : (q == 14u || q == 18u || q == 22u);
}
#endif

extern const og_native_values og_a7m4_values;

const og_movie_profile *og_movie_profile_for(og_mode mode);
og_switch_result og_movie_switch_init(og_movie_switch *, const og_native_values *,
                                      const og_movie_ops *, const og_movie_observation *);
og_switch_result og_movie_target_for(const og_native_values *, og_mode, int ntsc,
                                     const og_movie_config *ordinary, og_movie_config *out);
og_switch_result og_movie_request(og_movie_switch *, const og_movie_config *,
                                  const og_movie_observation *);
og_switch_result og_movie_safe_point(og_movie_switch *, uint64_t,
                                     const og_movie_observation *, int parameters_quiesced);
og_switch_result og_movie_complete(og_movie_switch *, uint64_t, int native_result,
                                   const og_movie_observation *);
#endif
