/* GPL-3.0. AArch64 Linux AP event worker. All storage retries stay off callbacks. */
#include "event_runtime.h"
#include <stddef.h>

extern void *dlsym(void *, const char *);
#ifdef OG_CP_TRACE
extern void og_cp_trace_poll(uint64_t);
extern void og_cp_trace_stop(void);
#endif
#ifdef OG_MOVIE_ADAPTER
extern void og_movie_adapter_tick(void);
#endif
typedef struct { int64_t seconds, nanoseconds; } timespec64;
typedef struct {
    int (*create)(unsigned long *, const void *, void *(*)(void *), void *);
    int (*join)(unsigned long, void **);
    int (*clock)(int, timespec64 *);
    int (*sleep)(const timespec64 *, timespec64 *);
    int (*open)(const char *, int, ...);
    long (*write)(int, const void *, unsigned long);
    int (*close)(int);
    int (*rename)(const char *, const char *);
    int *(*error)(void);
    int (*statfs)(const char *, void *);
} api;
static api os;
static og_event_log log_queue;
static unsigned long thread;
static uint32_t running, accepting;
static int status;
static int started;
static int last_errno;
static og_event session_header;
static const char directory[]="/tmp_wbshd";
static const char current[]="/tmp_wbshd/opengate-events.bin";
static const char previous[]="/tmp_wbshd/opengate-events.previous.bin";
#ifndef OG_EVENT_FILE_LIMIT
#define OG_EVENT_FILE_LIMIT (256*1024)
#endif
enum { MAX_FILE_BYTES=OG_EVENT_FILE_LIMIT, BATCH=32 };
_Static_assert(MAX_FILE_BYTES>=64*(BATCH+1), "Rotation limit must fit a batch and its header");

static int fail(int value,int error)
{
    __atomic_store_n(&last_errno,error,__ATOMIC_RELAXED);
    __atomic_store_n(&status,value,__ATOMIC_RELEASE);
    return value;
}
int og_event_runtime_status(void) { return __atomic_load_n(&status,__ATOMIC_ACQUIRE); }
int og_event_runtime_errno(void) { return __atomic_load_n(&last_errno,__ATOMIC_RELAXED); }
static int push_timed(og_event event)
{
    event.flags&=~OG_EVENT_TIME_VALID;
    /* AP receive time for relayed CP/AV events, not their device clocks. */
    timespec64 now;
    if (!os.clock(1,&now)) {
        event.monotonic_ns=(uint64_t)now.seconds*1000000000u+(uint64_t)now.nanoseconds;
        event.flags|=OG_EVENT_TIME_VALID;
    }
    return og_event_push(&log_queue,&event);
}
void og_event_runtime_emit(const og_event *input)
{
    if (!__atomic_load_n(&accepting,__ATOMIC_ACQUIRE)) return;
    push_timed(*input);
}
static int write_all(int fd, const void *data, unsigned long size)
{
    const unsigned char *p=data;
    while (size) {
        long n=os.write(fd,p,size);
        if (n<0 && *os.error()==4) continue; /* EINTR */
        if (n<=0) { if (!n) *os.error()=5; return -1; } /* EIO on zero progress */
        p+=n;size-=(unsigned long)n;
    }
    return 0;
}
static void *worker(void *unused)
{
    (void)unused;
    og_event batch[BATCH];
    unsigned bytes=0,n=0,rotate=1,failures=0;
    uint32_t reported_loss=0;
    int fd=-1,recovery_stage=0,recovery_errno=0;
    for (;;) {
        if (fd<0) {
            /* Linux AArch64 statfs is 120 bytes; the first word is f_type.
             * Never fall back onto the tiny persistent /tmp volume, or write
             * below an unmounted RAM directory during early startup. */
            uint64_t filesystem[16];
            if (os.statfs(directory,filesystem)) { fail(-8,*os.error()); goto retry; }
            if (filesystem[0]!=0x01021994u) { fail(-8,95); goto retry; } /* TMPFS_MAGIC */
            if (rotate) {
                if (os.rename(current,previous) && *os.error()!=2) { fail(-4,*os.error()); goto retry; }
                rotate=0;
            }
            fd=os.open(current,0x80000|0x40|0x200|1,0600); /* CLOEXEC|CREAT|TRUNC|WRONLY */
            if (fd<0) { fail(-2,*os.error()); goto retry; }
            if (write_all(fd,&session_header,sizeof(session_header))) { fail(-5,*os.error()); goto retry; }
            bytes=sizeof(session_header);
            __atomic_store_n(&status,0,__ATOMIC_RELEASE);
        }
        if (!n) n=og_event_drain(&log_queue,batch,BATCH);
        if (n) {
            if (bytes+n*sizeof(og_event)>MAX_FILE_BYTES) {
                int result=os.close(fd);fd=-1;rotate=1;
                if (result) { fail(-3,*os.error()); goto retry; }
                continue;
            }
            if (write_all(fd,batch,n*sizeof(og_event))) {
                /* Preserve the complete prefix and any partial tail. Retry
                 * this same batch in a new file; duplicate complete records
                 * have identical session/sequence/content and are deduped. */
                rotate=1;fail(-5,*os.error());goto retry;
            }
            bytes+=n*sizeof(og_event);
            n=0;
            if (recovery_stage) {
                og_event note={.source=OG_SOURCE_AP,.event=OG_EVENT_IO_RECOVERED,
                    .result=recovery_stage,.arg0=(uint32_t)recovery_errno,.arg1=failures};
                /* Queue is shared with producers: retry the notice if full. */
                if (push_timed(note)) recovery_stage=0;
            }
            continue; /* Drain before sleeping, including during shutdown. */
        }
        if (recovery_stage) {
            og_event note={.source=OG_SOURCE_AP,.event=OG_EVENT_IO_RECOVERED,
                .result=recovery_stage,.arg0=(uint32_t)recovery_errno,.arg1=failures};
            if (push_timed(note)) recovery_stage=0;
            continue;
        }
        uint32_t lost=og_event_dropped(&log_queue);
        if (lost!=reported_loss) {
            og_event note={.source=OG_SOURCE_AP,.event=OG_EVENT_DROPPED,.arg0=lost};
            if (push_timed(note)) { reported_loss=lost; continue; }
        }
        if (!__atomic_load_n(&running,__ATOMIC_ACQUIRE) && !n && lost==reported_loss) break;
#ifdef OG_MOVIE_ADAPTER
        og_movie_adapter_tick();
#endif
#ifdef OG_CP_TRACE
        og_cp_trace_poll(session_header.request_id);
#endif
        if (!n) { timespec64 delay={0,20000000};os.sleep(&delay,0); }
        continue;
retry:
        recovery_stage=og_event_runtime_status();recovery_errno=og_event_runtime_errno();failures++;
        if (fd>=0) { os.close(fd);fd=-1; }
        /* Keep the same bounded queue and worker. No reinitialization races
         * with producers, duplicate threads, or dependence on cold boot. */
        if (!__atomic_load_n(&running,__ATOMIC_ACQUIRE)) break;
#ifdef OG_MOVIE_ADAPTER
        og_movie_adapter_tick();
#endif
        { timespec64 delay={1,0};os.sleep(&delay,0); }
    }
#ifdef OG_CP_TRACE
    og_cp_trace_stop();
#endif
    if (fd>=0 && os.close(fd)) fail(-3,*os.error());
    __atomic_store_n(&accepting,0,__ATOMIC_RELEASE);
    __atomic_store_n(&running,0,__ATOMIC_RELEASE);
    return 0;
}
int og_event_runtime_start(uint64_t build_id)
{
    if (started) return og_event_runtime_status();
#define RESOLVE(field,name) do { *(void **)(&os.field)=dlsym(0,name); if (!os.field) return fail(-1,0); } while (0)
    RESOLVE(create,"pthread_create"); RESOLVE(join,"pthread_join");
    RESOLVE(clock,"clock_gettime"); RESOLVE(sleep,"nanosleep");
    RESOLVE(open,"open"); RESOLVE(write,"write"); RESOLVE(close,"close");
    RESOLVE(rename,"rename"); RESOLVE(error,"__errno_location");
    RESOLVE(statfs,"statfs");
#undef RESOLVE
    og_event_log_init(&log_queue);
    __atomic_store_n(&status,0,__ATOMIC_RELEASE);
    __atomic_store_n(&last_errno,0,__ATOMIC_RELAXED);
    timespec64 now;
    if (os.clock(1,&now)) return fail(-1,*os.error());
    uint64_t session=(uint64_t)now.seconds*1000000000u+(uint64_t)now.nanoseconds;
    /* Every rotated file starts with this sequence-zero session header.
     * Collector also captures Linux boot_id to disambiguate camera restarts. */
    session_header=(og_event){.magic=OG_EVENT_MAGIC,.version=1,.source=OG_SOURCE_AP,
        .event=OG_EVENT_SESSION,.request_id=session,.context_id=build_id,.monotonic_ns=session,
        .flags=OG_EVENT_TIME_VALID};
    __atomic_store_n(&running,1,__ATOMIC_RELEASE);
    int error=os.create(&thread,0,worker,0);
    if (error) {
        __atomic_store_n(&running,0,__ATOMIC_RELEASE);
        __atomic_store_n(&accepting,0,__ATOMIC_RELEASE);
        return fail(-6,error);
    }
    __atomic_store_n(&accepting,1,__ATOMIC_RELEASE);
    started=1;
    return 0;
}
int og_event_runtime_stop(void)
{
    if (!started) return og_event_runtime_status();
    /* The owner must first detach/join all producers; emit cannot race stop. */
    __atomic_store_n(&accepting,0,__ATOMIC_RELEASE);
    __atomic_store_n(&running,0,__ATOMIC_RELEASE);
    int error=os.join(thread,0);
    if (error) return fail(-7,error);
    started=0;
    return og_event_runtime_status();
}
