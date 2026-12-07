/* GPL-3.0. Production video-mode OpenGate direct-switching adapter.
 * Uses a 2-phase native HD quiesce bounce driven on the event worker thread:
 *   Phase 1: native stock_commit(138 = XAVC S HD) parks CP/AVCAM/MPR outside 4K 24p
 *   Phase 2: og_movie_safe_point() -> og_reconcile(target.mode) with full rollback
 *   Phase 3: native setters + stock_commit(target_alias) reloads target format cleanly
 */
#ifndef OG_MOVIE_ADAPTER_H
#define OG_MOVIE_ADAPTER_H
#include <stdint.h>
#include "movie_format.h"

void og_movie_adapter_bind(void);
void og_movie_adapter_tick(void);
int og_movie_adapter_busy(void);

/* Lock-free native event hooks called from event_bridge / cp_format_trace. */
void og_movie_adapter_on_native_activity(void);
void og_movie_adapter_on_power_on(void);
void og_movie_adapter_on_seq_assigned(uint64_t token);
void og_movie_adapter_on_seq_return(uint64_t token);
void og_movie_adapter_on_enter_rec(int32_t result);
void og_movie_adapter_on_exit_rec(int32_t result);
void og_movie_adapter_on_cp_reply(uint8_t size, uint8_t sysfr, uint32_t reply_code);
void og_movie_adapter_on_rec_state(int recording, int writer_busy);
void port_vdf_set_yuv_layout_ipc(uint32_t ch, const uint8_t *req, uint32_t req_len,
                                 uint8_t *rep, uint32_t rep_len);

/* Diagnostics / test inspection helpers. */
uint32_t og_movie_adapter_phase(void);
const og_movie_switch *og_movie_adapter_engine(void);
#endif
