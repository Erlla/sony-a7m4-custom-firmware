/* GPL-3.0. Adaptive 50 Hz active / 10 Hz idle AP background tick worker. */
#include <stdint.h>

extern void *dlsym(void *, const char *);
extern void og_movie_adapter_tick(void);
extern int  og_tick_is_idle(void);
extern void ap_tick_set_dt_ms(uint32_t dt_ms);

typedef struct { int64_t seconds, nanoseconds; } timespec64;
typedef int (*pthread_create_fn)(unsigned long *, const void *, void *(*)(void *), void *);
typedef int (*nanosleep_fn)(const timespec64 *, timespec64 *);

static nanosleep_fn os_sleep;
static unsigned long tick_thread;
static uint32_t tick_started;

/* Exported unconditional per-tick seam (0 B .bss, +8 B PH[26] RX) redirected by Stage 1C
 * (lenswb_tick_bl -> lenswb_tick_poll_hook) so LensWB runs across Still, Movie, RAW ON/OFF,
 * and Menu open while staying strictly outside og_tick_is_idle() (0 Hz Warm Suspend, 10 Hz idle). */
__attribute__((noinline))
void lenswb_tick_poll(void)
{
    __asm__ volatile("" ::: "memory");
}

static void *tick_worker(void *unused)
{
    (void)unused;
    const timespec64 fast_delay = { 0, 20000000 };  /* 20 ms = 50 Hz (active) */
    const timespec64 idle_delay = { 0, 100000000 }; /* 100 ms = 10 Hz (idle) */
    nanosleep_fn sleep_fn = __atomic_load_n(&os_sleep, __ATOMIC_ACQUIRE);
    for (;;) {
        int idle = og_tick_is_idle();
        ap_tick_set_dt_ms(idle ? 100u : 20u);
        sleep_fn(idle ? &idle_delay : &fast_delay, 0);
        og_movie_adapter_tick();
        lenswb_tick_poll();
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
