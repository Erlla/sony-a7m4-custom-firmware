/*
 * Main 6.71 / 6.72 / 6.73: AP Worker & RemotePresenter Idle Wakeup Optimization (AArch64 freestanding).
 *
 * Zero .data, zero runtime relocations, -mgeneral-regs-only, -mno-outline-atomics, 0 LSE.
 * Optimizes all 5 custom AP background threads + stock RemotePresenter inside im.elf (appFw.so):
 *   1. Uncropped video (tid=824): dead legacy phase3 thread killed at 0x09061ed4 (build patch).
 *   2. CSNDSysnd (tid=817): 0x09049238 skips 2 Hz idle R_QUERY; 0x08fb0410 (admit) + 0x08fb096c
 *      (worker sleep) replace 500 Hz idle polling with race-free futex_wait (100 ms fallback,
 *      <0.1 ms wakeup on shutter/focus sound admit() or STR wake). Active transfers stay 2 ms.
 *   3. M4 JSON IO (tid=827): 0x09032abc + 0x09032acc skip idle 2,400 B snapshot() rebuild and
 *      drop 100 Hz -> 10 Hz when LUT UI is closed and all runtime queues/flags are settled.
 *   4. Native DCP ctl (tid=823): 0x09007a68 drops 100 Hz -> 10 Hz when LUT UI is closed and
 *      n6/p3/p4 state is settled; preserves exact 1 ms healthy WRITE burst & 10 ms active cadence.
 *   5. tick_worker (tid=776): adaptive 20 ms active / 100 ms idle sleep + shared /tmp_wbshd
 *      dir mtime/ctime newfstatat gate (2 Hz, 0 idle *.req openat) + SD drive-change / 30 s gate.
 *   6. RemotePresenter (tid=818, v6.72/v6.73): 0x01f06418 -> port_rp_interval_hook (inside Sony's
 *      model_enter/model_leave critical section) throttles inactive cadence from 92 ms (10.9 Hz)
 *      to 2,000 ms (0.5 Hz, -95.4% CPU while keeping cross-process 90 KB PTP SHM 0x028ed488
 *      continuously fresh <=2 s), with 3 cold-boot + 2 STR-resume warmup updates, 1 trailing
 *      post-disconnect flush, and 0-latency instant wakeup on any live remote connection edge.
 */
#include "ap_common_util.h"
#include <stddef.h>
#include <stdint.h>

#define AP_NR_NEWFSTATAT      79L
#define AP_NR_FUTEX           98L
#define AP_AT_FDCWD           (-100L)
#define AP_FUTEX_WAIT_PRIVATE 128L
#define AP_FUTEX_WAKE_PRIVATE 129L

/* Standard AArch64 asm-generic struct stat (128 bytes) */
typedef struct {
    uint64_t st_dev;
    uint64_t st_ino;
    uint32_t st_mode;
    uint32_t st_nlink;
    uint32_t st_uid;
    uint32_t st_gid;
    uint64_t st_rdev;
    uint64_t pad1;
    int64_t  st_size;
    int32_t  st_blksize;
    int32_t  pad2;
    int64_t  st_blocks;
    int64_t  st_atime_s;
    int64_t  st_atime_ns;
    int64_t  st_mtime_s;
    int64_t  st_mtime_ns;
    int64_t  st_ctime_s;
    int64_t  st_ctime_ns;
    uint32_t unused[2];
} ap_stat64_t;

_Static_assert(sizeof(ap_stat64_t) == 128u, "AArch64 struct stat must be 128 bytes");

typedef struct {
    int64_t tv_sec;
    int64_t tv_nsec;
} ap_timespec64_t;

/* Prebuilt / Sony appFw.so symbols bound in build_unified_ap.py linker script (PC-relative, ASLR-safe) */
extern int32_t  osal_usleep_plt(uint32_t us);
extern uint8_t  csnd_event_run_sym[];
extern uint8_t  csnd_resource_run_sym[];
extern uint8_t  csnd_vol_pending_sym[];
extern uint8_t  csnd_ap_state_sym[];
extern uint8_t  m4_owner_sym[];
extern int32_t  previous_m4_io_step(void);
extern void     previous_m4_sleep(uint64_t ap_bias, uint32_t us);
extern uint8_t  n6_control_sym[];
extern uint8_t  n6_ui_state_sym[];
extern uint8_t  p4_control_sym[];
extern uint8_t  p4_cold_perf_active_sym[];
extern uint64_t p4_desired_seq_sym(void);
extern void     previous_n6_worker_sleep(uint32_t healthy);
extern int      og_csnd_wake_pending(void);

/* Main 6.72/6.73/6.74: RemotePresenter & active App/Smartphone/PC-Remote model getters
 * (all pure PC-relative address arithmetic returning naturally aligned .bss scalars). */
extern uint32_t        rp_product_tier_sym(void);             /* 0x0183ee84 */
extern const uint32_t *rp_state_remote_app_conn_sym(void);    /* 0x028ed410 (pid 0x01b4, uint32_t) */
extern const uint8_t  *rp_ptp_session_num_sym(void);          /* 0x0291c424 (pid 0x1dd3, uint8_t) */
extern const uint32_t *rp_pc_remote_conn_state_sym(void);     /* 0x02909430 (pid 0x10a0, uint32_t) */
extern const uint32_t *rp_is_pc_remote_started_sym(void);     /* 0x028f0a90 (pid 0x0352, uint32_t) */
extern const uint8_t  *rp_debug_force_update_sym(void);       /* 0x028f04cc (pid 0x032d, uint8_t) */
extern const uint32_t *rp_bg_transfer_state_sym(void);        /* 0x0292e8ac (pid 0x3500, uint32_t) */
extern const uint32_t *rp_transfer_only_mode_state_sym(void); /* 0x0292e99c (pid 0x3506, uint32_t) */
extern const uint32_t *rp_usb_mfi_conn_state_sym(void);       /* 0x02930f6c (pid 0x363e, uint32_t) */

static const char ap_tmpfs_dir_path[] = "/tmp_wbshd";

/* Zero-initialized .bss state (0 .data, 0 relocs) */
static uint32_t g_csnd_futex_seq;
static uint32_t g_csnd_futex_sleeping;
static uint32_t g_csnd_last_gen;
static uint32_t g_csnd_gen_burst;

static uint32_t g_tick_dt_ms;
static uint32_t g_tmpfs_gate_armed;
static uint32_t g_tmpfs_probe_now;
static uint32_t g_tmpfs_acc_ms;
static uint32_t g_tmpfs_stat_valid;
static uint32_t g_tmpfs_followup;
static int64_t  g_tmpfs_mtime_s;
static int64_t  g_tmpfs_mtime_ns;
static int64_t  g_tmpfs_ctime_s;
static int64_t  g_tmpfs_ctime_ns;

/* Main 6.72: RemotePresenter idle-throttle .bss state (single struct avoids per-field adrp) */
static struct {
    uint64_t last_seen_notify_us;
    uint32_t inited;
    uint32_t warmup_rem;
    uint32_t was_active;
    uint32_t str_resume_req;
} g_rp;

static inline __attribute__((always_inline)) long ap_opt_sys6(
    long nr, long a0, long a1, long a2, long a3, long a4, long a5)
{
    register long x8 __asm__("x8") = nr;
    register long x0 __asm__("x0") = a0;
    register long x1 __asm__("x1") = a1;
    register long x2 __asm__("x2") = a2;
    register long x3 __asm__("x3") = a3;
    register long x4 __asm__("x4") = a4;
    register long x5 __asm__("x5") = a5;
    __asm__ volatile("svc #0"
                     : "+r"(x0)
                     : "r"(x8), "r"(x1), "r"(x2), "r"(x3), "r"(x4), "r"(x5)
                     : "memory");
    return x0;
}

static inline __attribute__((always_inline)) uint32_t rd_u32_acq(const uint8_t *base, uint32_t off)
{
    return __atomic_load_n((const uint32_t *)(const void *)(base + off), __ATOMIC_ACQUIRE);
}

static inline __attribute__((always_inline)) uint64_t rd_u64_acq(const uint8_t *base, uint32_t off)
{
    return __atomic_load_n((const uint64_t *)(const void *)(base + off), __ATOMIC_ACQUIRE);
}

static inline __attribute__((always_inline)) uint32_t rd_u32_vol(const uint8_t *base, uint32_t off)
{
    return *(const volatile uint32_t *)(const void *)(base + off);
}

/* ============================================================================
 * 1. CSNDSysnd (tid=817): Event-driven futex sleep (500 Hz -> <=10 Hz idle)
 * ============================================================================ */

void ap_csnd_wake_worker(void)
{
    __atomic_add_fetch(&g_csnd_futex_seq, 1u, __ATOMIC_SEQ_CST);
    if (__atomic_load_n(&g_csnd_futex_sleeping, __ATOMIC_SEQ_CST) != 0u) {
        (void)ap_opt_sys6(AP_NR_FUTEX, (long)&g_csnd_futex_seq,
                          AP_FUTEX_WAKE_PRIVATE, 1L, 0L, 0L, 0L);
    }
}

/* Tail-branch hook at 0x08fb0410 (sole return of admit(), after all regs/SP restored). */
void port_csnd_admit_wake(void)
{
    if (rd_u32_acq(csnd_event_run_sym, 0x8cu) != 0u)
        ap_csnd_wake_worker();
}

static int csnd_worker_is_active(void)
{
    uint32_t count = rd_u32_acq(csnd_event_run_sym, 0x8cu);
    uint32_t rev   = rd_u32_acq(csnd_event_run_sym, 0x0cu);
    uint32_t pol   = rd_u32_acq(csnd_event_run_sym, 0x10u);
    uint32_t vol   = rd_u32_acq(csnd_vol_pending_sym, 0x00u);
    uint32_t state = rd_u32_vol(csnd_resource_run_sym, 0x2c0u); /* R_INIT=0, R_IDLE=3 */
    uint32_t init  = rd_u32_vol(csnd_resource_run_sym, 0x2ecu); /* run.initialized */
    uint32_t lscan = rd_u32_vol(csnd_resource_run_sym, 0x2d8u); /* run.last_scan */
    uint32_t gen   = rd_u32_acq(csnd_ap_state_sym, 0x28u);      /* state.generation */

    if (gen != g_csnd_last_gen) {
        g_csnd_last_gen = gen;
        g_csnd_gen_burst = 60u;
    }
    if (g_csnd_gen_burst > 0u) {
        g_csnd_gen_burst--;
        return 1;
    }
    if (count != 0u || rev != pol || vol != 0u || og_csnd_wake_pending() != 0)
        return 1;
    if (state == 3u /* R_IDLE */)
        return 0;
    if (state == 0u /* R_INIT */ && init != 0u && lscan == rev)
        return 0;
    return 1;
}

/* BL hook at 0x08fb096c (replaces `blr x19` usleep(2000) in csnd_event_worker; x19 preserved). */
void port_csnd_worker_sleep(uint32_t us)
{
    if (csnd_worker_is_active()) {
        (void)osal_usleep_plt(us);
        return;
    }
    uint32_t seq = __atomic_load_n(&g_csnd_futex_seq, __ATOMIC_SEQ_CST);
    __atomic_store_n(&g_csnd_futex_sleeping, 1u, __ATOMIC_SEQ_CST);
    if (!csnd_worker_is_active()) {
        ap_timespec64_t ts;
        ts.tv_sec  = 0;
        ts.tv_nsec = 100000000; /* 100 ms max fallback; <0.1 ms wake on admit()/STR */
        (void)ap_opt_sys6(AP_NR_FUTEX, (long)&g_csnd_futex_seq,
                          AP_FUTEX_WAIT_PRIVATE, (long)seq, (long)&ts, 0L, 0L);
    } else {
        __atomic_store_n(&g_csnd_futex_sleeping, 0u, __ATOMIC_RELEASE);
        (void)osal_usleep_plt(us);
        return;
    }
    __atomic_store_n(&g_csnd_futex_sleeping, 0u, __ATOMIC_RELEASE);
}

/* ============================================================================
 * 2. M4 JSON IO (tid=827): Skip idle snapshot() memcpy & drop 100 Hz -> 10 Hz
 * ============================================================================ */

static int m4_is_settled_idle(void)
{
    if (rd_u32_vol(n6_control_sym, 0x10cu) != 0u || rd_u32_vol(n6_ui_state_sym, 0x00u) != 0u)
        return 0;
    if (rd_u32_acq(m4_owner_sym, 0x80u) != 0u) /* owner.closing */
        return 0;
    if (rd_u32_acq(m4_owner_sym, 0x84u) != 0u) /* owner.paused: io_step is a no-op */
        return 1;
    const uint8_t *c = (const uint8_t *)(uintptr_t)rd_u64_acq(m4_owner_sym, 0x08u);
    if (!c)
        return 0;

    /* Initial snapshot must be published at least once before idling */
    if (rd_u32_acq(c, 0x3af58u) == 0u) /* c->snapshot_version */
        return 0;

    /* Ring queue (head @ +0x3ad10, tail @ +0x3ad14) */
    if (rd_u32_acq(c, 0x3ad10u) != rd_u32_acq(c, 0x3ad14u))
        return 0;

    /* Cross-thread handshakes: intent_state (+0x3c988), load_state (+0x3c98c),
     * receipt_state (+0x3c990), lease_state (+0x3c994) */
    uint32_t intent_st  = rd_u32_acq(c, 0x3c988u);
    uint32_t load_st    = rd_u32_acq(c, 0x3c98cu);
    uint32_t receipt_st = rd_u32_acq(c, 0x3c990u);
    uint32_t lease_st   = rd_u32_acq(c, 0x3c994u);
    if (receipt_st == 1u || (load_st == 1u && lease_st == 0u))
        return 0;

    /* Worker-local pending state (+0x40c28..+0x40c48) */
    uint32_t epoch = rd_u32_acq(m4_owner_sym, 0x78u);
    uint32_t pgen  = rd_u32_acq(m4_owner_sym, 0x88u);
    if (rd_u32_vol(c, 0x40c28u) != 0u || /* delete_wait */
        rd_u32_vol(c, 0x40c30u) != 0u || /* apply_wait */
        rd_u32_vol(c, 0x40c34u) != 0u || /* commit_wait */
        rd_u32_vol(c, 0x40c3cu) != 0u || /* need_recover */
        rd_u32_vol(c, 0x40c44u) != epoch ||
        rd_u32_vol(c, 0x40c48u) != pgen)
        return 0;
    if (rd_u32_vol(c, 0x40c38u) != 0u && intent_st == 0u) /* intent_pending */
        return 0;

    /* Verify live owner fields already match last published c->snapshot (+0x3eed8) */
    uint32_t lib_ready = rd_u32_vol(c, 0x0006cu);
    uint32_t exp_ready = (lib_ready != 0u) ? 1u : 0u; /* owner.closing == 0 above */
    uint32_t endpt     = rd_u32_acq(m4_owner_sym, 0x7cu);
    uint32_t w_ready   = rd_u32_acq(m4_owner_sym, 0x34u);
    uint32_t exp_werr  = (w_ready == 2u) ? rd_u32_vol(m4_owner_sym, 0x3cu) : 0u;
    if (rd_u32_vol(c, 0x3eee0u) != exp_ready ||
        rd_u32_vol(c, 0x3eef8u) != epoch ||
        rd_u32_vol(c, 0x3eefcu) != endpt ||
        rd_u32_vol(c, 0x3ef04u) != exp_werr)
        return 0;

    return 1;
}

/* BL hook at 0x09032abc (replaces `bl p4_runtime_io_step` in M4 worker). */
int32_t port_m4_io_step(void)
{
    if (m4_is_settled_idle())
        return 0;
    return previous_m4_io_step();
}

/* BL hook at 0x09032acc (replaces `bl p4_runtime_sleep` in M4 worker). */
void port_m4_sleep(uint64_t ap_bias, uint32_t us)
{
    previous_m4_sleep(ap_bias, m4_is_settled_idle() ? 100000u : us);
}

/* ============================================================================
 * 3. Native DCP ctl (tid=823): Drop 100 Hz -> 10 Hz when settled idle
 * ============================================================================ */

static int n6_is_settled_idle(uint32_t healthy)
{
    if (healthy != 0u)
        return 0;
    if (rd_u32_vol(p4_cold_perf_active_sym, 0x00u) != 0u)
        return 0;
    if (rd_u32_vol(n6_control_sym, 0x10cu) != 0u || rd_u32_vol(n6_ui_state_sym, 0x00u) != 0u)
        return 0;
    if (rd_u32_acq(n6_control_sym, 0x110u) != 0u) /* n6_control.quiesce -> sleeping */
        return 1;
    if (rd_u32_acq(n6_control_sym, 0x004u) != 1u) /* n6_control.started */
        return 0;
    if (rd_u32_acq(n6_control_sym, 0x140u) != 0u) /* owner_retire_notice */
        return 0;
    if (rd_u32_acq(n6_control_sym, 0x134u) != rd_u32_acq(n6_control_sym, 0x138u))
        return 0; /* resume_sequence != resume_handled */

    uint32_t p3_phase = rd_u32_vol(n6_control_sym, 0x150u); /* 0x08f77530: P3A_IDLE=0, P3A_READY=6 */
    uint32_t p3_pend  = rd_u32_vol(n6_control_sym, 0x188u); /* 0x08f77568: p3_control.pending */
    if (p3_pend != 0u || (p3_phase != 0u && p3_phase != 6u))
        return 0;

    if (rd_u32_vol(n6_control_sym, 0x044u) == 0u) /* query_done */
        return 0;

    uint64_t vis_seq  = rd_u64_acq(p4_control_sym, 0x00u); /* 0x08f79790 */
    uint64_t des_seq  = p4_desired_seq_sym();              /* 0x09031018 */
    uint32_t p4_have  = rd_u32_vol(p4_control_sym, 0x50u); /* 0x08f797e0 */
    uint32_t p4_lreq  = rd_u32_vol(p4_control_sym, 0x54u); /* 0x08f797e4 */
    uint32_t p4_deliv = rd_u32_vol(p4_control_sym, 0x68u); /* 0x08f797f8 */
    uint32_t p4_hlth  = rd_u32_vol(p4_control_sym, 0x88u); /* 0x08f79818 */
    uint32_t n6_err   = rd_u32_acq(n6_control_sym, 0x008u);

    if (p4_lreq != 0u || p4_hlth != 0u)
        return 0;
    if (des_seq != 0u && vis_seq != des_seq)
        return 0;
    if (p4_have != 0u && p4_deliv == 0u && n6_err == 0u)
        return 0;

    /* If a photo-mode LUT intent is active with no error, require native refresh completed */
    uint32_t dom_ok  = rd_u32_acq(n6_control_sym, 0x030u); /* 0x08f77410: domain_ok */
    uint32_t m_seq   = rd_u32_acq(n6_control_sym, 0x00cu); /* 0x08f773ec: mail_sequence */
    uint32_t ctx_gen = rd_u32_acq(n6_control_sym, 0x114u); /* 0x08f774f4: context_generation */
    if (dom_ok != 0u && p4_have != 0u && n6_err == 0u && m_seq != 0u && ctx_gen != 0u) {
        uint64_t want = ((uint64_t)m_seq << 32) | (uint64_t)ctx_gen;
        if (rd_u64_acq(n6_control_sym, 0x0d0u) != want) /* 0x08f774b0: completed_key */
            return 0;
    }
    return 1;
}

/* BL hook at 0x09007a68 (replaces `bl worker_sleep` in Native DCP worker). */
void port_n6_worker_sleep(uint32_t healthy)
{
    if (n6_is_settled_idle(healthy)) {
        (void)osal_usleep_plt(100000u);
        return;
    }
    previous_n6_worker_sleep(healthy);
}

/* ============================================================================
 * 4. Shared tick_worker dt_ms, /tmp_wbshd newfstatat gate & SD scan gate
 * ============================================================================ */

void ap_tick_set_dt_ms(uint32_t dt_ms)
{
    __atomic_store_n(&g_tick_dt_ms, dt_ms, __ATOMIC_RELEASE);
}

uint32_t ap_tick_dt_ms(void)
{
    uint32_t dt = __atomic_load_n(&g_tick_dt_ms, __ATOMIC_ACQUIRE);
    return (dt != 0u) ? dt : 20u;
}

void ap_tmpfs_poll_begin(int any_enabled, int suspended)
{
    __atomic_store_n(&g_tmpfs_gate_armed, 1u, __ATOMIC_RELEASE);
    if (!any_enabled || suspended) {
        g_tmpfs_followup = 0u;
        g_tmpfs_stat_valid = 0u;
        g_tmpfs_probe_now = 0u;
        return;
    }
    if (g_tmpfs_followup > 0u) {
        g_tmpfs_followup--;
        g_tmpfs_probe_now = 1u;
        return;
    }
    g_tmpfs_acc_ms += ap_tick_dt_ms();
    if (g_tmpfs_stat_valid && g_tmpfs_acc_ms < 500u) {
        g_tmpfs_probe_now = 0u;
        return;
    }
    g_tmpfs_acc_ms = 0u;

    ap_stat64_t st;
    long rc = ap_opt_sys6(AP_NR_NEWFSTATAT, AP_AT_FDCWD,
                          (long)ap_tmpfs_dir_path, (long)&st, 0L, 0L, 0L);
    if (rc < 0L) {
        /* If /tmp_wbshd does not exist (-ENOENT = -2), skip *.req opens; otherwise fail open. */
        g_tmpfs_stat_valid = 0u;
        g_tmpfs_probe_now = (rc == -2L) ? 0u : 1u;
        return;
    }
    if (!g_tmpfs_stat_valid ||
        st.st_mtime_s != g_tmpfs_mtime_s || st.st_mtime_ns != g_tmpfs_mtime_ns ||
        st.st_ctime_s != g_tmpfs_ctime_s || st.st_ctime_ns != g_tmpfs_ctime_ns) {
        g_tmpfs_mtime_s    = st.st_mtime_s;
        g_tmpfs_mtime_ns   = st.st_mtime_ns;
        g_tmpfs_ctime_s    = st.st_ctime_s;
        g_tmpfs_ctime_ns   = st.st_ctime_ns;
        g_tmpfs_stat_valid = 1u;
        /* Arm 3 active 20 ms followup ticks (>= 60 ms >> 10 ms Linux 4.9 jiffy) so any
         * in-flight same-jiffy `.tmp -> mv` or `O_CREAT -> write()` is guaranteed to be
         * picked up even when parent dir mtime/ctime stays unchanged. */
        g_tmpfs_followup   = 3u;
        g_tmpfs_probe_now  = 1u;
    } else {
        g_tmpfs_probe_now  = 0u;
    }
}

int ap_tmpfs_gate_is_armed(void)
{
    return (__atomic_load_n(&g_tmpfs_gate_armed, __ATOMIC_ACQUIRE) != 0u) ? 1 : 0;
}

int ap_tmpfs_req_should_probe(void)
{
    if (!__atomic_load_n(&g_tmpfs_gate_armed, __ATOMIC_ACQUIRE))
        return 1;
    return (g_tmpfs_probe_now != 0u) ? 1 : 0;
}

void ap_tmpfs_req_mark_handled(void)
{
    g_tmpfs_followup = 5u;
    g_tmpfs_stat_valid = 0u;
    g_tmpfs_acc_ms = 0u;
}

int ap_tmpfs_has_followup(void)
{
    return (g_tmpfs_followup != 0u) ? 1 : 0;
}

int ap_sd_poll_should_scan(uint32_t *acc_ms, uint32_t *inited,
                           char *last_d0, char *last_d1, int ui_open)
{
    char d0 = ap_util_slot_drive(0u);
    char d1 = ap_util_slot_drive(1u);
    if (!*inited || d0 != *last_d0 || d1 != *last_d1) {
        *inited  = 1u;
        *last_d0 = d0;
        *last_d1 = d1;
        *acc_ms  = 0u;
        return 1;
    }
    *acc_ms += ap_tick_dt_ms();
    uint32_t limit = ui_open ? 3000u : 30000u;
    if (*acc_ms >= limit) {
        *acc_ms = 0u;
        return 1;
    }
    return 0;
}

/* ============================================================================
 * 5. RemotePresenter (tid=818, v6.72/v6.73): 0.5 Hz idle throttle w/ 0-latency wake
 * ============================================================================ */

#define AP_RP_IDLE_INTERVAL_US   2000000ULL /* 0.5 Hz (2.0 s) inactive cadence */
#define AP_RP_COLD_WARMUP_COUNT  3u         /* first 3 post-boot updates at stock cadence */
#define AP_RP_STR_WARMUP_COUNT   2u         /* 2 post-STR updates (first immediate 0-latency) */

/* Pure lock-free atomic RAM check (0 syscalls, ~10 ns) for an ACTUALLY CONNECTED Creators' App /
 * Imaging Edge Mobile / Smartphone Transfer / Background Transfer / USB-MFi / PC Remote session.
 * Verified against appFw.R359.so disassembly + live /proc/502/mem standby dump (with home Wi-Fi
 * SSH connected, no App):
 *   - ptp_session_num (0x1dd3, u8) != 0: unconditionally +1 on EVERY INFRA_NOTIFY_CONNECTED_REMOTE_APP
 *     (0x2e99ff0), -1 on DISCONNECTED (0x2e9a96c), 0 on teardown (0x2797d70).
 *   - state_remote_app_connection (0x01b4, u32) != 0: 1=CONNECTED across Remote/Transfer/Both modes.
 *   - pc_remote_connection_state (0x10a0, u32) == 5: strictly CONNECTED (1=STANDBY, 2=CONNECTING,
 *     4=DISCONNECTED occur merely when Smartphone/PC-Remote menu is ON with no client connected!).
 *   - background_transfer_content_transfer_state (0x3500, u32) != 0: 0=IDLE, 1=STARTED.
 *   - send_to_smartphone_by_transfer_only_mode_state (0x3506, u32) != 0: 0=OFF, 1=ACTIVE.
 *   - usb_mfi_connection_state (0x363e, u32) != 0: 0=DISCONNECTED, 1=CONNECTED (wired iOS Creators' App).
 * Never false-triggers on standalone shooting, home Wi-Fi SSH, BT-only link, or menu-ON standby,
 * and NEVER reads inverted-polarity ptp_ip_connect_state (0x0292f5cc) or standby is_pc_remote_started. */
uint32_t ap_remote_app_active(void)
{
    if (__atomic_load_n(rp_ptp_session_num_sym(), __ATOMIC_RELAXED) != 0u)
        return 1u;
    if (__atomic_load_n(rp_state_remote_app_conn_sym(), __ATOMIC_RELAXED) != 0u)
        return 1u;
    if (__atomic_load_n(rp_pc_remote_conn_state_sym(), __ATOMIC_RELAXED) == 5u)
        return 1u;
    if (__atomic_load_n(rp_bg_transfer_state_sym(), __ATOMIC_RELAXED) != 0u)
        return 1u;
    if (__atomic_load_n(rp_transfer_only_mode_state_sym(), __ATOMIC_RELAXED) != 0u)
        return 1u;
    if (__atomic_load_n(rp_usb_mfi_conn_state_sym(), __ATOMIC_RELAXED) != 0u)
        return 1u;
    return 0u;
}

/* Called from og_cp_power_ready() on cold boot / STR resume / power-off cancel. */
void ap_rp_on_power_ready(void)
{
    __atomic_store_n(&g_rp.str_resume_req, 1u, __ATOMIC_RELEASE);
}

/* Invoked by port_rp_interval_hook @ 0x01f06418 while Sony's global model lock (0x2ee71e8)
 * is ALREADY held. Returns wakeup interval_us for x22 before resuming at 0x01f0643c. */
__attribute__((used))
uint64_t ap_rp_compute_interval_us(uint64_t last_notify_us)
{
    uint32_t tier       = rp_product_tier_sym();
    uint32_t remote_app = *rp_state_remote_app_conn_sym();

    /* Exact stock Sony interval logic (0x01f06418..0x01f06438 & 0x01f06544..0x01f06560):
     *   tier == 1:  92,000 us if remote_app == 1, else 292,000 us
     *   tier != 1:  25,333 us if remote_app == 1, else  92,000 us (A7M4 path) */
    uint64_t stock_us;
    if (tier == 1u)
        stock_us = (remote_app == 1u) ? 92000ULL : 292000ULL;
    else
        stock_us = (remote_app == 1u) ? 25333ULL : 92000ULL;

    /* Gate on verified positive live connection/transfer/PC-remote/force flags (never broad
     * Wi-Fi or inverted ptp_ip_connect_state 0x0292f5cc). Shares ap_remote_app_active() for
     * instant 0-latency wakeup across PTP, Creators' App, Background/Transfer-Only, USB-MFi,
     * and PC Remote, plus standby PC-Remote handshake and debug force update. */
    uint32_t active =
        ap_remote_app_active() ||
        (*rp_pc_remote_conn_state_sym() != 0u) ||
        (*rp_is_pc_remote_started_sym() != 0u) ||
        (*rp_debug_force_update_sym() != 0u);

    if (!g_rp.inited) {
        g_rp.inited = 1u;
        g_rp.last_seen_notify_us = last_notify_us;
        g_rp.warmup_rem = AP_RP_COLD_WARMUP_COUNT;
        __atomic_store_n(&g_rp.str_resume_req, 0u, __ATOMIC_RELEASE);
    } else {
        /* Decrement warmup only when [mgr+0x20] actually advanced after a real pcr_notify. */
        if (last_notify_us != g_rp.last_seen_notify_us) {
            g_rp.last_seen_notify_us = last_notify_us;
            if (g_rp.warmup_rem > 0u)
                g_rp.warmup_rem--;
        }
        if (__atomic_exchange_n(&g_rp.str_resume_req, 0u, __ATOMIC_ACQ_REL) != 0u) {
            if (g_rp.warmup_rem < AP_RP_STR_WARMUP_COUNT)
                g_rp.warmup_rem = AP_RP_STR_WARMUP_COUNT;
            g_rp.was_active = active;
            return 0ULL; /* Immediate 0-latency post-STR refresh */
        }
    }

    if (active) {
        if (!g_rp.was_active) {
            g_rp.was_active = 1u;
            return 0ULL; /* Instant 0-latency wakeup on inactive -> active edge */
        }
        return stock_us;
    }

    if (g_rp.was_active) {
        g_rp.was_active = 0u;
        if (g_rp.warmup_rem == 0u)
            g_rp.warmup_rem = 1u; /* 1 trailing stock update to flush post-disconnect state */
    }

    if (g_rp.warmup_rem > 0u)
        return stock_us;

    return AP_RP_IDLE_INTERVAL_US;
}

/* 4-instruction AArch64 trampoline hooked via B at 0x01f06418 (replaces `bl 0x0183ee84`).
 * Entry: x19=mgr ([x19,#0x20]=last_rp_notify_us), x20=model_lock_guard, x0..x18/x22/x30 dead.
 * Exit @ 0x01f0643c (`stock_rp_interval_cont`): x22=interval_us, x19..x21/x23..x29/sp intact. */
__asm__(
    ".section .text.port_rp_interval_hook,\"ax\",@progbits\n"
    ".balign 4\n"
    ".globl port_rp_interval_hook\n"
    ".hidden port_rp_interval_hook\n"
    ".type port_rp_interval_hook, %function\n"
    "port_rp_interval_hook:\n"
    "  ldr x0, [x19, #0x20]\n"
    "  bl  ap_rp_compute_interval_us\n"
    "  mov x22, x0\n"
    "  b   stock_rp_interval_cont\n"
    ".size port_rp_interval_hook, .-port_rp_interval_hook\n"
);
