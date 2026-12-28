/* Serialize focus/shutter at the original Sysnd task admission boundary,
 * perform hardware-safe two-phase async in-lease DMA retrigger inside the
 * native audio driver poll hook (0xa55a48 -> audio_poll_gate), and pace
 * steady-state continuous electronic shutter bursts from CP's hardware
 * exposure-start timestamp W(0x0143ac88) (RawCallbackCamCoreStart_Exposure
 * @ 0x00414340) on the 5 ms Sysnd scheduler tick (0x5dce6c).
 *
 * Root cause fixed (6.03):
 *   On real A7M4 hardware, dma_stop(0) (0xa56c57) writes command 0xbf to
 *   0xf48a1c30 and returns immediately while hardware asserts 0xf48a1c34
 *   (cmd busy) and keeps 0xf48a1c1c (running) high until stop settles.
 *   Calling dma_start(0) (0xa55d73 -> 0xa56bb2) 1us later fails with 0x1003,
 *   causing every burst exposure to chop the prior clip and fall into slow
 *   native Stop + property teardown/setup (~110-150 ms silence, 2:1 drops).
 *
 * Root cause fixed (6.57):
 *   Live v6.56 CP logs (ulogio_blog_cp.bin RBUF[59]/RBUF[61]/RBUF[221]) proved
 *   that CP in-lease rewind itself succeeds in 1.42 ms median (33/33 rc=0),
 *   and physical exposures (RBUF[13] 4:4015 / W(0x0143ac88)) fire at a rock-solid
 *   50.00 ms +/- 0.4 ms, yet electronic shutter kind=17 requests arrive from AP
 *   over BBCON UIPC (ThroughEvent Msg_id=0xb3 @ 0x1b346e -> SendADF_SysRequest
 *   @ 0x1b8e04) with 22.9..101.4 ms Linux scheduling jitter plus dropped shots.
 *   Once an active kind=17 burst lease sees its second shutter (arming exp_sync)
 *   and observes W(0x0143ac88) ticking, the 5 ms Sysnd tick drives steady-state
 *   in-lease rewinds directly from W(0x0143ac88) and suppresses late/catch-up AP
 *   duplicates while preserving single-shot, focus beep, preparing(), and
 *   non-exposure preview fallback.
 */
#include <stdint.h>
typedef uint32_t u32;
typedef uint8_t u8;

#define CTL  ((volatile u32 *)0x1564840u)
#define ACT  ((volatile u32 *)0xfc6ad8u)
#define ACTB ((volatile u8  *)0xfc6ad8u)
#define PIN  ((volatile u32 *)0x121f118u)
#define PINB ((volatile u8  *)0x121f118u)
#define CMNB ((volatile u8  *)0xf57b4cu)
#define HW   ((volatile u32 *)0xf48a1c00u)
#define PROG ((volatile u32 *)0x145b070u)
#define W(a) (*(volatile u32 *)(a))
#define EXP_TS_ADDR 0x0143ac88u
#define EXP_ABSORB_TICKS 2u
#define CAP 16u
#define RW_IMMED_SPIN_MAX 8192u
#define SHUTTER_EXT __attribute__((section(".shutter_ext"), noinline))
#define NOINLINE __attribute__((noinline))

enum {
    RW_IDLE = 0u,
    RW_STOPPING = 1u,
    RW_DEFERRED = 2u,
    RW_POST_START = 3u
};

struct job {
    u32 object, mode;
    u32 request[8];
};

struct state {
    u32 head, count, dispatching, generation, revision;
    struct job jobs[CAP];
    /* Async in-lease DMA retrigger state + deadlock watchdog (20 bytes). */
    u32 rewind_state;
    u32 rewind_kind;
    u32 rewind_stop_issued;
    u32 rewind_ticks;
    u32 busy_ticks;
    /* CP hardware exposure-start sync (W(0x0143ac88), 16 B -> 696 B total,
     * 0x01564a84..0x01564d3c, 612 B clean margin below buffer_audit progress[2] @ 0x01564fa0). */
    u32 exp_armed;
    u32 exp_active;
    u32 exp_last_val;
    u32 exp_ticks_since_rw;
};

static struct state queue;

extern u32 admission_original(void *, const void *);
extern u32 begin_original(void *, const void *, u32);
extern u32 app_admission_original(void *, const void *);
extern u32 audio_poll_original(void *);
u32 sound_admission_guard(void *, const u8 *, u32, u32);
void sound_handoff_tick(void);
void release_focus_reservation(void);

static SHUTTER_EXT u32 schedule(u32 remove) {
    u32 row[2] = {2, (u32)sound_handoff_tick};
    void *scheduler = ((void *(*)(void))0x5dcd63)();
    return ((u32 (*)(void *, void *))(remove ? 0x5dcf13 : 0x5dced3))(scheduler, row);
}

static SHUTTER_EXT void reset_rewind(u32 drop_exp) {
    u32 was = queue.rewind_state;
    queue.rewind_state = RW_IDLE;
    queue.rewind_kind = 0;
    queue.rewind_stop_issued = 0;
    queue.rewind_ticks = 0;
    if (drop_exp) {
        was |= queue.exp_armed;
        queue.exp_armed = 0;
        queue.exp_active = 0;
        queue.exp_ticks_since_rw = 0;
    }
    if (was && !queue.count && !queue.exp_armed) schedule(1);
}

static inline void clear_rewind(void) {
    reset_rewind(1u);
}

/* Common pending is an operation code: 1=Start, 2=Stop. Native Stop may
 * leave a 2 after cancellation before playback; 5DE37A only consumes 1.
 * Main 6.17 fix: PIN[0]==1 is Focus Reservation (stock 0x005ddc3a checks cmp r0,#2
 * and passes PIN[0]==1 straight into begin!); treating PIN[0]==1 as busy deadlocked
 * both electronic shutter (17) and focus beep (4) permanently until reboot! */
static NOINLINE u32 busy(void) {
    volatile u32 *p = PIN, *a = ACT;
    return (p[0] > 1u) | p[6] | a[5] | a[6] | a[18] | a[24] | (CMNB[0x60] == 1u);
}

static NOINLINE u32 enabled(void) {
    volatile u32 *c = CTL;
    return c[1] && c[12] == 6u && !c[13] && (W(0xf4aecc) & 2u);
}

static NOINLINE u32 custom_focus(void) {
    volatile u32 *c = CTL;
    return c[1] && c[26] == 6u && !c[27];
}

/* A staging transaction must not retain native requests that the AP Stop
 * barrier is waiting to complete. New starts are settled before admission. */
NOINLINE u32 preparing(void) {
    volatile u32 *c = CTL;
    return c[1] && (c[13] || c[12] == 5u || c[27] || c[26] == 5u);
}

static NOINLINE void retire_pair(void *object) {
    volatile u8 *cmn = CMNB;
    u32 current = cmn[2];
    if ((current == 4u || current == 17u) && cmn[0] == 1u && PIN[0] == 2u) {
        u32 stop[8];
        for (u32 i = 0; i < 8u; i++) stop[i] = 0;
        ((u8 *)stop)[0] = 2;
        ((u8 *)stop)[2] = (u8)current;
        queue.dispatching = 1;
        admission_original(object, stop);
        queue.dispatching = 0;
    }
}

static NOINLINE void reject(void *object, const void *request) {
    ((void (*)(void *, u32, const void *))0x5ddcc7)(object, 0xe005, request);
}

static SHUTTER_EXT u32 issue_dma_start_in_lease(void) {
    volatile u32 *prog = PROG;
    for (u32 i = 0; i < 4u; i++) prog[i] = 0;
    if (((u32 (*)(void *, const void *, u32))0xa55d73)(
            (void *)0xfc6ad8u, (const void *)0xfc6af4u, 0) != 0) {
        return 0;
    }
    ACT[5] = 1;
    if (queue.exp_armed) queue.exp_ticks_since_rw = 0;
    if ((HW[7] & 3u) != 0u) {
        reset_rewind(0u);
        return 1;
    }
    queue.rewind_state = RW_POST_START;
    queue.rewind_stop_issued = 0;
    queue.rewind_ticks = 0;
    (void)schedule(0);
    return 1;
}

/* Begin a low-jitter in-lease DMA rewind for an already playing custom clip.
 * 1) Perform a short, strictly bounded MMIO wait (~1-2 ms max) so fast HW
 *    stops settle immediately on the exact exposure instant (zero 20 ms
 *    audio-poll quantization and zero +55 ms clip-tail chopping).
 * 2) If HW needs >~1-2 ms, arm sound_handoff_tick (5 ms Sysnd scheduler)
 *    alongside audio_poll_hook (20 ms) so dma_start fires as soon as HW
 *    clears 0xf48a1c34 (cmd busy) and 0xf48a1c1c (running). */
static SHUTTER_EXT u32 begin_in_lease_rewind(u32 kind) {
    volatile u32 *a = ACT;
    if (a[18] != 2u || a[5] != 1u || ACTB[0x41]) return 0;
    if (kind == 17u) {
        if (!queue.exp_armed) {
            u32 cur_exp = W(EXP_TS_ADDR);
            queue.exp_armed = 1u;
            queue.exp_active = (cur_exp != queue.exp_last_val);
            queue.exp_last_val = cur_exp;
        }
        queue.exp_ticks_since_rw = 0u;
    } else {
        queue.exp_armed = 0;
        queue.exp_active = 0;
        queue.exp_ticks_since_rw = 0;
    }
    if (queue.rewind_state == RW_STOPPING && queue.rewind_kind == kind) {
        queue.rewind_ticks = 0;
        (void)schedule(0);
        return 1;
    }
    queue.rewind_kind = kind;
    queue.rewind_ticks = 0;
    queue.rewind_stop_issued = 0;
    queue.rewind_state = RW_STOPPING;

    volatile u32 *hw = HW;
    u32 budget = RW_IMMED_SPIN_MAX;
    while (budget > 0u && (hw[13] & 7u) != 0u) budget--;
    if ((hw[13] & 7u) == 0u) {
        if ((hw[7] & 3u) == 0u || ((u32 (*)(u32))0xa56c57)(0) == 0u) {
            queue.rewind_stop_issued = 1;
        }
    }
    if (queue.rewind_stop_issued) {
        while (budget > 0u && ((hw[13] & 7u) != 0u || (hw[7] & 3u) != 0u)) budget--;
        if ((hw[13] & 7u) == 0u && (hw[7] & 3u) == 0u) {
            if (issue_dma_start_in_lease()) {
                if (queue.exp_armed) (void)schedule(0);
                return 1;
            }
        }
    }
    (void)schedule(0);
    return 1;
}

/* Shared hardware-safe rewind state step, driven by BOTH the fast 5 ms Sysnd
 * tick (sound_handoff_tick, count_watchdog=0) and the 20 ms audio poll hook
 * (sound_audio_poll_hook, count_watchdog=1). All callers run serialized on the
 * single Sysnd task (0x9058003f). Returns 1 while native completion must be
 * suppressed for this tick. */
static SHUTTER_EXT u32 lease_alive(const void *actor, u32 kind) {
    const volatile u32 *a = (const volatile u32 *)actor;
    const volatile u8 *cmn = CMNB;
    return !preparing() && a[6] == 0u && a[24] == 0u &&
           cmn[2] == kind && cmn[0] == 1u && cmn[0x60] != 2u &&
           !((const volatile u8 *)actor)[0x41] &&
           (kind == 17u ? enabled() : custom_focus());
}

static SHUTTER_EXT u32 step_in_lease_rewind_hw(void *actor, u32 count_watchdog) {
    u32 st = queue.rewind_state;
    if (st == RW_IDLE) return 0;

    u32 kind = queue.rewind_kind;
    volatile u32 *a = (volatile u32 *)actor;
    if (!lease_alive(actor, kind)) {
        clear_rewind();
        return 0;
    }

    if (st == RW_DEFERRED) {
        if (!count_watchdog) return 1;
        /* Second shutter arrived while first shot was still waiting on 0x5dea77.
         * Allow a[18]==0 while cmn[0x60]==1 (setup pending); once DMA is active
         * (a[18]==2 && a[5]==1), let shot #1 sound for ~4 audio polls then rewind. */
        if (a[18] != 2u || a[5] == 0u) {
            if (CMNB[0x60] != 1u) clear_rewind();
            return 0;
        }
        if (a[5] != 1u) {
            clear_rewind();
            return 0;
        }
        if (++queue.rewind_ticks < 4u) return 0;
        if (!begin_in_lease_rewind(kind)) {
            clear_rewind();
            return 0;
        }
        return 1;
    }

    if (a[18] != 2u || a[5] != 1u) {
        clear_rewind();
        return 0;
    }

    volatile u32 *hw = HW;
    u32 hw_busy = hw[13] & 7u;
    u32 hw_run = hw[7] & 3u;

    if (st == RW_STOPPING) {
        if (!queue.rewind_stop_issued && hw_busy == 0u) {
            if (hw_run == 0u || ((u32 (*)(u32))0xa56c57)(0) == 0u) {
                queue.rewind_stop_issued = 1;
                hw_busy = hw[13] & 7u;
                hw_run = hw[7] & 3u;
            }
        }
        if (queue.rewind_stop_issued && hw_busy == 0u && hw_run == 0u) {
            if (issue_dma_start_in_lease()) return 1;
        }
        if (count_watchdog && ++queue.rewind_ticks >= 40u) {
            clear_rewind();
            return 0;
        }
        return 1;
    }

    /* st == RW_POST_START: wait for hardware to assert running after 0xf1 start
     * so native 0xa55cd2 does not misread transient hw_run==0 as end-of-clip. */
    if (hw_run != 0u || (count_watchdog && hw_busy == 0u && queue.rewind_ticks >= 2u)) {
        if (queue.exp_armed) queue.exp_ticks_since_rw = 0;
        reset_rewind(0u);
        return 0;
    }
    if (count_watchdog && ++queue.rewind_ticks >= 16u) {
        clear_rewind();
        return 0;
    }
    return 1;
}

/* 5 ms Sysnd-task monitor of CP hardware exposure-start timestamp W(0x0143ac88)
 * (written solely by RawCallbackCamCoreStart_Exposure @ 0x00414340 on every real
 * still exposure). Active only inside an already-open custom kind=17 burst lease
 * once AP has signaled a second shot. Automatically disarms on lease retirement,
 * explicit Stop, preparing(), mute/disable, or focus preemption. */
static NOINLINE void poll_exp_sync_tick(void) {
    u32 *ep = &queue.exp_armed;
    volatile u32 *a = ACT;
    if (!lease_alive((const void *)a, 17u)) goto disarm;
    if (a[18] != 2u || a[5] != 1u) {
        if (CMNB[0x60] != 1u) goto disarm;
        return;
    }
    if (!ep[0]) {
        if (queue.rewind_state == RW_DEFERRED && queue.rewind_kind == 17u) {
            u32 cur_exp = W(EXP_TS_ADDR);
            ep[0] = 1u;
            ep[1] = (cur_exp != ep[2]);
            ep[2] = cur_exp;
            ep[3] = 0u;
        }
        return;
    }
    ep[3]++;
    if (queue.rewind_state != RW_IDLE && queue.rewind_state != RW_DEFERRED) return;
    u32 cur_exp = W(EXP_TS_ADDR);
    if (cur_exp != ep[2]) {
        ep[2] = cur_exp;
        ep[1] = 1u;
        if (ep[3] > EXP_ABSORB_TICKS) {
            (void)begin_in_lease_rewind(17u);
        }
    }
    return;
disarm:
    clear_rewind();
}

/* Native audio poll hook @ 0xa55a48 (r0 = 0xfc6ad8).
 * Return 1 to keep poll registered and skip native completion for this tick;
 * otherwise tail-call audio_poll_original(actor) (0xa55a4c). */
SHUTTER_EXT u32 sound_audio_poll_hook(void *actor) {
    if (step_in_lease_rewind_hw(actor, 1u)) return 1;
    return audio_poll_original(actor);
}

static NOINLINE void cancel(u32 kind) {
    u32 kept = 0, old = queue.count;
    for (u32 i = 0; i < old; i++) {
        struct job *j = &queue.jobs[(queue.head + i) & (CAP - 1)];
        if (((u8 *)j->request)[2] == kind) reject((void *)(j->object & ~3u), j->request);
        else {
            queue.jobs[(queue.head + kept) & (CAP - 1)] = *j;
            kept++;
        }
    }
    queue.count = kept;
    if (old && !kept && queue.rewind_state == RW_IDLE && !queue.exp_armed)
        schedule(1);
}

/* PIN admission, APP admission and common begin share one latest-value queue. */
u32 sound_handoff_admit(void *object, const u8 *request, u32 mode, u32 entry) {
    u32 rkind = request[2], rop = request[0];
    if (queue.dispatching || (rkind != 4u && rkind != 17u)) return 0;
    if (rop == 2u) {
        clear_rewind();
        cancel(rkind);
        release_focus_reservation();
        return 0;
    }
    if (rop != 1u) return 0;
    u32 blocked = preparing();
    if (blocked) {
        clear_rewind();
        cancel(17);
        cancel(4);
        reject(object, request);
        retire_pair(object);
        return 1;
    }
    if (!enabled() && !custom_focus() && !queue.count) return 0;
    volatile u8 *cmn = CMNB, *pinb = PINB;
    u32 current = cmn[2], pin_kind = pinb[0x7e];
    /* Leave unrelated original sounds under native arbitration. For the
     * focus/shutter pair, every new Start supersedes either waiting kind. */
    if (rkind == 4u && !queue.count &&
        current != 4u && current != 17u && pin_kind != 4u && pin_kind != 17u) return 0;
    cancel(17);
    cancel(4);
    /* A same-kind custom event rewinds the active clip via hardware-safe async
     * stop+start inside the existing Sysnd lease. During shutter property setup
     * (cmn[0x60]==1), latch one deferred rewind so shot #2 is not silently lost. */
    volatile u32 *p = PIN, *a = ACT;
    if ((rkind == 4u ? custom_focus() : enabled()) &&
        current == rkind && cmn[0] == 1u &&
        p[0] == 2u && p[6] == 1u && cmn[0x60] != 2u &&
        pinb[0x1c] != 2u && pinb[0x7c] != 2u &&
        !a[6] && !a[24]) {
        if (rkind == 17u && queue.exp_active && a[18] == 2u && a[5] == 1u && !ACTB[0x41]) {
            reject(object, request);
            return 1;
        }
        if (begin_in_lease_rewind(rkind)) {
            reject(object, request);
            return 1;
        }
        if (rkind == 17u && cmn[0x60] == 1u) {
            queue.rewind_state = RW_DEFERRED;
            queue.rewind_kind = 17;
            queue.rewind_stop_issued = 0;
            queue.rewind_ticks = 0;
            (void)schedule(0);
            reject(object, request);
            return 1;
        }
    }
    clear_rewind();
    if (!queue.count && !busy()) return 0;
    if (queue.count == CAP) {
        reject(object, request);
        return 1;
    }
    if (!queue.count) {
        volatile u32 *c = CTL;
        queue.busy_ticks = 0;
        queue.generation = c[8];
        queue.revision = c[9];
    }
    struct job *j = &queue.jobs[(queue.head + queue.count) & (CAP - 1)];
    j->object = (u32)object | entry;
    j->mode = entry == 1u ? mode : 0u;
    for (u32 i = 0; i < 32u; i++) ((u8 *)j->request)[i] = request[i];
    queue.count++;
    if (queue.count == 1u && schedule(0) > 1u) {
        queue.count = 0;
        reject(object, request);
        return 1;
    }
    /* Either kind preempts the active focus/shutter through original Stop.
     * Do not issue another Stop while it is already retiring. */
    retire_pair(object);
    return 1;
}

SHUTTER_EXT void sound_handoff_tick(void) {
    u32 rw = queue.rewind_state;
    if (rw == RW_STOPPING || rw == RW_POST_START) {
        (void)step_in_lease_rewind_hw((void *)0xfc6ad8u, 0u);
    }
    if (queue.exp_armed || queue.rewind_state == RW_DEFERRED) {
        poll_exp_sync_tick();
    }
    if (!queue.count) {
        queue.busy_ticks = 0;
        if (queue.rewind_state == RW_IDLE && !queue.exp_armed)
            schedule(1);
        return;
    }
    if (preparing()) {
        void *object = (void *)(queue.jobs[queue.head].object & ~3u);
        queue.busy_ticks = 0;
        clear_rewind();
        cancel(17);
        cancel(4);
        retire_pair(object);
        return;
    }
    if (busy()) {
        /* Main 6.17 watchdog: never let a wedged Sysnd busy flag silence shutter/focus forever. */
        if (++queue.busy_ticks >= 100u) {
            void *object = (void *)(queue.jobs[queue.head].object & ~3u);
            queue.busy_ticks = 0;
            clear_rewind();
            cancel(17);
            cancel(4);
            retire_pair(object);
        }
        return;
    }
    queue.busy_ticks = 0;
    struct job j = queue.jobs[queue.head];
    queue.head = (queue.head + 1u) & (CAP - 1u);
    queue.count--;
    if (!queue.count && queue.rewind_state == RW_IDLE && !queue.exp_armed)
        schedule(1);
    volatile u32 *c = CTL;
    if (((u8 *)j.request)[2] == 17u &&
        (!enabled() || queue.generation != c[8] || queue.revision != c[9])) {
        reject((void *)(j.object & ~3u), j.request);
        return;
    }
    queue.dispatching = 1;
    sound_admission_guard((void *)(j.object & ~3u), (u8 *)j.request, j.mode, j.object & 3u);
    queue.dispatching = 0;
}

/* Protect the native lookup -> publication gap. After original admission has
 * published its busy/current row, that native state becomes the resource lease
 * until the accepted property callback has actually started and completed.
 * Stop never takes this reader, so it can always retire an existing actor. */
u32 sound_admission_guard(void *object, const u8 *request, u32 mode, u32 entry) {
    u32 held = 0;
    volatile u32 *gate = CTL;
    if (request[0] == 1u && (request[2] == 4u || request[2] == 17u)) {
        u32 value = __atomic_load_n(gate, __ATOMIC_ACQUIRE);
        for (;;) {
            if ((value & 0x80000000u) || value == 0x7fffffffu) {
                reject(object, request);
                return 0;
            }
            if (__atomic_compare_exchange_n(gate, &value, value + 1u, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE))
                break;
        }
        held = 1;
        if (preparing()) {
            __atomic_fetch_sub(gate, 1u, __ATOMIC_RELEASE);
            reject(object, request);
            return 0;
        }
        if (request[2] == 17u) queue.exp_last_val = W(EXP_TS_ADDR);
    }
    u32 rc = entry == 2u ? app_admission_original(object, request) :
             entry == 1u ? begin_original(object, request, mode) :
                           admission_original(object, request);
    if (held) __atomic_fetch_sub(gate, 1u, __ATOMIC_RELEASE);
    return rc;
}
