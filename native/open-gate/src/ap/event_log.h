/* GPL-3.0. Versioned AP event stream. Enqueue never waits for a consumer. */
#ifndef OG_EVENT_LOG_H
#define OG_EVENT_LOG_H
#include <stdint.h>

#define OG_EVENT_MAGIC 0x3145474fu /* OGE1, little endian */
#define OG_EVENT_CAPACITY 256u
enum og_event_source { OG_SOURCE_AP=1, OG_SOURCE_MPR, OG_SOURCE_CP, OG_SOURCE_AV };
enum og_event_kind {
    OG_EVENT_REQUEST=1, OG_EVENT_SUBMIT_RESULT, OG_EVENT_SAFE_POINT,
    OG_EVENT_APPLY_RESULT, OG_EVENT_NATIVE_RESULT, OG_EVENT_COMPLETE,
    OG_EVENT_RECOVERY, OG_EVENT_CANCEL, OG_EVENT_STALE,
    OG_EVENT_WRITER_CLOSED=20, OG_EVENT_CP_STOPPED, OG_EVENT_ISP_STOPPED,
    OG_EVENT_PARAMETERS_COPIED, OG_EVENT_ENCODER_OPENED,
    OG_EVENT_MPR_PARAM_REQUEST=26, OG_EVENT_MPR_PARAM_RESULT,
    OG_EVENT_MPR_ENTER_REQUEST, OG_EVENT_MPR_ENTER_RESULT,
    OG_EVENT_MPR_CALLBACK, OG_EVENT_MPR_INIT_RESULT,
    OG_EVENT_NATIVE_SEQUENCE_ASSIGNED,
    OG_EVENT_NATIVE_SEQUENCE_RUN_BEGIN, OG_EVENT_NATIVE_SEQUENCE_RUN_RETURN,
    OG_EVENT_NATIVE_ENTER_REGISTERED, OG_EVENT_NATIVE_ENTER_ACCEPTED,
    OG_EVENT_MPR_EXIT_REQUEST, OG_EVENT_MPR_EXIT_RESULT,
    OG_EVENT_MPR_CALLBACK_PAYLOAD,
    OG_EVENT_CP_FORMAT_SEND, OG_EVENT_CP_FORMAT_REPLY,
    OG_EVENT_NATIVE_REC_START,
    OG_EVENT_NATIVE_REC_STARTED,
    OG_EVENT_CP_TRACE_STATUS,
    OG_EVENT_MENU_GUARD,
    OG_EVENT_PB_GUARD,
    OG_EVENT_PANEL_REFRESH,
    OG_EVENT_SESSION=250, OG_EVENT_DROPPED=251, OG_EVENT_IO_RECOVERED=252
};
enum { OG_EVENT_TIME_VALID=1, OG_EVENT_TEST_STIMULUS=2,
       OG_EVENT_UNCORRELATED=4, OG_EVENT_RESULT_UNKNOWN=8 };
typedef struct {
    uint32_t magic;
    uint16_t version;
    uint8_t source, event;
    uint64_t sequence, monotonic_ns, request_id, context_id;
    uint32_t mode;
    int32_t result;
    uint32_t arg0, arg1, dropped, flags;
} og_event;
/* Kind 39 carries the native 32-byte callback at bytes [24,56), replacing
 * request_id through arg1. It has no custom request/context/result fields.
 * The first payload word is the native event ID.
 * Kinds 40/41 retain request_id as a local transport-call ID (not a movie
 * transaction). Bytes [32,52)/[32,44) hold the native send/reply packet.
 * They are AP-side observations, not CP/ISP execution or drain events.
 * Kind 42 stores RecStart's 16-byte UserData at [24,40), replacing the two
 * custom IDs. It observes a request, not its acceptance or completion.
 * Kind 43 stores 0x1006's 16-byte UserData at [24,40), its result at [44,48),
 * native parameter word at [48,52), and slot count at [52,56). It does not
 * carry the slot list and is not a writer/encoder-retirement notification. */
_Static_assert(sizeof(og_event)==64, "Event wire layout must be 64 bytes");

typedef struct {
    uint32_t lock, dropped, head, count;
    uint64_t sequence;
    og_event items[OG_EVENT_CAPACITY];
} og_event_log;

/* Initialize before publishing to producers. Do not reset a live log. */
void og_event_log_init(og_event_log *);
int og_event_push(og_event_log *, const og_event *);
unsigned og_event_drain(og_event_log *, og_event *, unsigned capacity);
uint32_t og_event_dropped(const og_event_log *);
#endif
