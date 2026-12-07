/* GPL-3.0. AP threads share this queue; it is not a cross-processor mailbox. */
#include "event_log.h"

void og_event_log_init(og_event_log *log) { *log=(og_event_log){0}; }

static int acquire(og_event_log *log)
{
    uint32_t expected=0;
    return __atomic_compare_exchange_n(&log->lock,&expected,1,0,
                                       __ATOMIC_ACQUIRE,__ATOMIC_RELAXED);
}
static void release(og_event_log *log)
{
    __atomic_store_n(&log->lock,0,__ATOMIC_RELEASE);
}
uint32_t og_event_dropped(const og_event_log *log)
{
    return __atomic_load_n(&log->dropped,__ATOMIC_RELAXED);
}
int og_event_push(og_event_log *log, const og_event *event)
{
    if (!acquire(log)) {
        __atomic_fetch_add(&log->dropped,1,__ATOMIC_RELAXED);
        return 0;
    }
    if (log->count==OG_EVENT_CAPACITY) {
        __atomic_fetch_add(&log->dropped,1,__ATOMIC_RELAXED);
        release(log);
        return 0;
    }
    og_event item=*event;
    item.magic=OG_EVENT_MAGIC;
    item.version=1;
    item.sequence=++log->sequence;
    item.dropped=og_event_dropped(log);
    log->items[(log->head+log->count)%OG_EVENT_CAPACITY]=item;
    log->count++;
    release(log);
    return 1;
}
unsigned og_event_drain(og_event_log *log, og_event *out, unsigned capacity)
{
    if (!acquire(log)) return 0;
    unsigned count=log->count<capacity?log->count:capacity;
    for (unsigned i=0;i<count;i++) out[i]=log->items[(log->head+i)%OG_EVENT_CAPACITY];
    log->head=(log->head+count)%OG_EVENT_CAPACITY;
    log->count-=count;
    release(log);
    return count;
}
