/* GPL-3.0. Linux AP worker. No filesystem/network operations in emit. */
#ifndef OG_EVENT_RUNTIME_H
#define OG_EVENT_RUNTIME_H
#include "event_log.h"
/* AP startup/shutdown owner must serialize these calls. Startup resolves the
 * existing process's libc/pthread ABI; no extra daemon or credentials. */
/* build_id is the first 64 bits of the recorded source/build SHA-256. */
int og_event_runtime_start(uint64_t build_id);
int og_event_runtime_stop(void);
void og_event_runtime_emit(const og_event *);
/* Negative means worker/storage failure. Queue loss is in event.dropped. */
int og_event_runtime_status(void);
int og_event_runtime_errno(void);
#endif
