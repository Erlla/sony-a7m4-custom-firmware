/* GPL-3.0. Unified video-mode OpenGate + 0x5002 3.5K OG/HD direct-switching adapter. */
#ifndef OG_MOVIE_ADAPTER_H
#define OG_MOVIE_ADAPTER_H
#include <stdint.h>
#include "movie_format.h"

void og_movie_adapter_bind(void);
void og_movie_adapter_tick(void);
int og_movie_adapter_busy(void);
uint32_t og_movie_adapter_active_mode(void);
int og_35k_hd_active(void);
int og_fps_lock_hs4k_active(void);
int og_fps_lock_s4k_kind(void);
int og_live_movie_active(void);
uint32_t og_deferred_ff_raw(void);
void og_movie_adapter_clear_for_stock_override(void);
void og_movie_adapter_restore_stock_alias(uint32_t alias);
void og_movie_adapter_before_stock_commit(uint32_t alias);
void og_build_ordinary_hint(const og_native_values *native, og_mode mode,
                            const og_movie_observation *obs, og_movie_config *out);
int port_hs_fps_leaf_disabled(void);
int port_s4k_fps_leaf_disabled(void);

/* Lock-free native event hooks called from event_bridge / cp_format_trace. */
void og_movie_adapter_on_native_activity(void);
void og_movie_adapter_on_power_on(void);
void og_movie_adapter_on_seq_assigned(uint64_t token);
void og_movie_adapter_on_seq_return(uint64_t token);
void og_movie_adapter_on_enter_rec(int32_t result);
void og_movie_adapter_on_exit_rec(int32_t result);
int og_movie_adapter_before_cp_format(uint8_t size, uint8_t sysfr);
void og_movie_adapter_on_cp_reply(uint8_t size, uint8_t sysfr, uint32_t reply_code);
void og_movie_adapter_on_rec_state(int recording, int writer_busy);
void port_vdf_set_yuv_layout_ipc(uint32_t ch, const uint8_t *req, uint32_t req_len,
                                 uint8_t *rep, uint32_t rep_len);

/* Diagnostics / test inspection helpers. */
uint32_t og_movie_adapter_phase(void);
const og_movie_switch *og_movie_adapter_engine(void);
uint32_t og_rec_start_blocked_reason(void);
#endif
