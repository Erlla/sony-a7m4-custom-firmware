/* GPL-3.0. Lean 50 Hz AP background tick worker (zero event queue, zero file I/O, zero /tmp_wbshd dependency). */
#include <stdint.h>

extern void *dlsym(void *, const char *);
extern void og_movie_adapter_tick(void);

typedef struct { int64_t seconds, nanoseconds; } timespec64;
typedef int (*pthread_create_fn)(unsigned long *, const void *, void *(*)(void *), void *);
typedef int (*nanosleep_fn)(const timespec64 *, timespec64 *);

static nanosleep_fn os_sleep;
static unsigned long tick_thread;
static uint32_t tick_started;

static void *tick_worker(void *unused)
{
    (void)unused;
    const timespec64 delay = { 0, 20000000 }; /* 20 ms = 50 Hz */
    nanosleep_fn sleep_fn = __atomic_load_n(&os_sleep, __ATOMIC_ACQUIRE);
    for (;;) {
        sleep_fn(&delay, 0);
        og_movie_adapter_tick();
    }
    return 0;
}

int og_event_runtime_start(uint64_t build_id)
{
    (void)build_id;
    if (__atomic_load_n(&tick_started, __ATOMIC_ACQUIRE))
        return 0;
    pthread_create_fn create = (pthread_create_fn)dlsym(0, "pthread_create");
    nanosleep_fn sleep_fn = (nanosleep_fn)dlsym(0, "nanosleep");
    if (!create || !sleep_fn)
        return -1;
    __atomic_store_n(&os_sleep, sleep_fn, __ATOMIC_RELEASE);
    if (create(&tick_thread, 0, tick_worker, 0) != 0)
        return -6;
    __atomic_store_n(&tick_started, 1u, __ATOMIC_RELEASE);
    return 0;
}
