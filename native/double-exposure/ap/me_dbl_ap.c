/*
 * me_dbl_ap.c — Freestanding AArch64 Double Exposure Controller for A7M4 Stage 1C
 *
 * Lives in Stage 1C `PH[28]` RX (`0x09400000`) / `PH[29]` RW (`0x09420000`).
 * Zero `.data`, zero static pointer arrays in `.rodata`, zero dynamic relocations,
 * zero LSE atomics, zero FP/SIMD instructions (`-mgeneral-regs-only`).
 */
#include "me_dbl_ap.h"
#include "me_dbl_banner.h"
#include "me_dbl_ghost.h"
#include "stage1c_util.h"
#include <stddef.h>
#include <stdint.h>

/* =========================================================================
 * 1. External Bindings (resolved via build_stage1c.py linker script; zero GOT)
 * ========================================================================= */
#pragma GCC visibility push(hidden)

/* Stock appFw.so PLTs */
extern void    *me_plt_dlsym(void *handle, const char *symbol);                      /* 0x017166a0 */
extern int32_t  me_plt_fsys_open(const char *path, void **out_handle, uint32_t mode);/* 0x01716260 */
extern int32_t  me_plt_fsys_read(void *handle, void *buf, uint32_t len);             /* 0x01715ae0 */
extern int32_t  me_plt_fsys_write(void *handle, const void *buf, uint32_t len);      /* 0x01715930 */
extern int32_t  me_plt_fsys_seek(void *handle, int64_t off, int32_t whence, uint64_t *pos); /* 0x017162d0 */
extern int32_t  me_plt_fsys_close(void *handle);                                     /* 0x01717a60 */
extern int32_t  me_plt_fsys_remove(const char *path);                                /* 0x01715810 */
extern int32_t  me_plt_fsys_rename(const char *old_path, const char *new_name_only); /* 0x017178b0 */
extern int      me_plt_sidb_select(uint32_t media_id, uint32_t uid, void *rec, int flag);   /* 0x01716bf0 */
extern int      me_plt_sidb_get_media_id(uint32_t uid, uint32_t *out_media_id);      /* 0x01717560 */
extern int      me_plt_mpr_read_still_image(const void *in_param);                   /* 0x01716540 */
extern int      me_plt_mpr_pb_stop(const void *param);                               /* 0x01717270 */

/* Stock appFw.so model getters, globals & caution helpers */
extern const volatile uint32_t *me_stock_jpeg_heif_switch_get(void);/* 0x028f3b9c (MID 7)   */
extern const volatile uint32_t *me_stock_still_fmt_get(void);       /* 0x028f3bec (MID 9)   */
extern const volatile uint32_t *me_stock_sort_slot1_fmt_get(void);  /* 0x028f3cdc (MID 15)  */
extern const volatile uint32_t *me_stock_sort_slot2_fmt_get(void);  /* 0x028f3dc8 (MID 21)  */
extern const volatile uint32_t *me_stock_rec_media_get(void);       /* 0x028f5498 (MID 190) */
extern const volatile uint32_t *me_stock_drive_mode_get(void);      /* 0x028f5b78 (PRM 0x05e3 -> *0x07fed138) */
extern const volatile uint32_t *me_stock_native_mode(void);         /* 0x028ecdf8 -> *0x07fdb4b8 (2=STILL, 3=MOVIE/S&Q, 4=PLAY_STILL) */
extern volatile uint32_t        me_stock_system_mode_val;           /* 0x07FDB4B8: true system_mode (4=PLAY_STILL) */

extern uint8_t  me_dbl_menu_01f3_leaf_va;                                   /* 0x05910f28 */

/* Chained Stage 1C / Stage 2 targets (bound in build_stage1c.py) */
extern uint32_t prev_me_is_item_disabled_direct(void *menu_db, uint32_t pub_id);
extern void     prev_me_inhibit_caution_get_data(void *mgr, void *arg1, void *out_buf);
extern void     prev_me_inhibit_caution_clear(void *mgr, uint32_t id);
extern uint32_t main_dcal_ui_dispatch_event(void *screen_mgr, void *ev, uint32_t w2, uint32_t w3);
extern uint32_t main_dcal_ui_dispatch_event_sys(void *screen_mgr, void *ev, uint32_t w2, uint32_t w3);
extern uint32_t main_dcal_ui_is_open(void);
extern int      main_mpr_pb_start(const void *param);
extern void     prev_me_power_off_run(void *seq);
extern void     prev_me_power_on_run(void *seq);
extern void     prev_me_power_off_cancel_run(void *seq);
extern int      blbt_is_enabled(void);
extern void     blbt_force_disable_for_me_dbl(void);
extern void     raw_thumb_quiesce_for_power_off(void);
extern void     raw_thumb_resume_from_power_off(void);
extern void     sa07_af_quiesce_for_power_off(void);

#pragma GCC visibility pop

/* =========================================================================
 * 2. Constants, Linux AArch64 Syscalls & Pure-C String/Memory Helpers
 * ========================================================================= */
#define ME_NR_UNLINKAT           35L
#define ME_NR_RENAMEAT           38L
#define ME_NR_OPENAT             56L
#define ME_NR_CLOSE              57L
#define ME_NR_READ               63L
#define ME_NR_WRITE              64L
#define ME_NR_PPOLL              73L
#define ME_NR_NEWFSTATAT         79L
#define ME_NR_FSTAT              80L
#define ME_NR_FSYNC              82L
#define ME_NR_FUTEX              98L
#define ME_NR_NANOSLEEP         101L
#define ME_NR_CLOCK_GETTIME     113L
#define ME_NR_SCHED_SETAFFINITY 122L
#define ME_NR_SETPRIORITY       140L
#define ME_NR_SOCKET            198L
#define ME_NR_CONNECT           203L
#define ME_NR_SETSOCKOPT        208L
#define ME_NR_MUNMAP            215L
#define ME_NR_MMAP              222L

#define ME_PROT_RW                3L   /* PROT_READ | PROT_WRITE */
#define ME_MAP_PRIV_ANON       0x22L   /* MAP_PRIVATE | MAP_ANONYMOUS */

#define ME_AT_FDCWD            (-100L)
#define ME_O_RDONLY              0L
#define ME_O_WRONLY              1L
#define ME_O_CREAT               0100L
#define ME_O_TRUNC               01000L
#define ME_O_CLOEXEC             02000000L

#define ME_FUTEX_WAIT_PRIVATE    128L
#define ME_FUTEX_WAKE_PRIVATE    129L
#define ME_CLOCK_MONOTONIC       1L
#define ME_AF_UNIX               1L
#define ME_SOCK_STREAM           1L
#define ME_SOCK_CLOEXEC          02000000L
#define ME_SOL_SOCKET            1L
#define ME_SO_RCVTIMEO           20L
#define ME_SO_SNDTIMEO           21L

#define ME_FSYS_O_RDONLY         0x01u
#define ME_FSYS_O_WRONLY         0x02u
#define ME_FSYS_O_CREAT          0x04u
#define ME_FSYS_O_TRUNC          0x08u
#define ME_FSYS_O_WCREAT         (ME_FSYS_O_WRONLY | ME_FSYS_O_CREAT | ME_FSYS_O_TRUNC) /* 0x0E */
#define ME_FSYS_SEEK_SET         0
#define ME_FSYS_SEEK_END         2

#define ME_MEDIA_SLOT1           0x1000u
#define ME_MEDIA_SLOT2           0x1010u

#define ME_EV_DELETE_ON          0x02030000u
#define ME_EV_DELETE_OFF         0x02030001u
#define ME_EV_DELETE_REP         0x02030002u
#define ME_LONG_PRESS_MS         900u
#define ME_SKIP_COMPOSITE_MS     30000u
#define ME_MIN_MEM_AVAIL_KB      81920u   /* 80 MiB MemAvailable safety floor */
#define ME_MIN_JPG_BYTES         512u
#define ME_MAX_JPG_BYTES         (48u * 1024u * 1024u)
#define ME_SIDB_REC_BYTES        0x620u
#define ME_SIDB_HAS_JPG_OFF      0x0c0u
#define ME_SIDB_JPG_PATH_OFF     0x0c1u
#define ME_SIDB_JPG_PATH_MAX     0x106u
#define ME_SIDB_JPG_SIZE_OFF     0x4e8u

#define ME_LIBMPR_SWF_OFF        0x0037b430ULL
#define ME_LIBMPR_SETFN_OFF      0x001247b8ULL
#define ME_LIBMPR_SETFN_PROLOGUE 0xa9be7bfdu /* stp x29, x30, [sp, #-0x20]! */
#define ME_LIBMPR_DCF_TBL_OFF    0x00398520ULL
#define ME_LIBMPR_DCF_LOCK_OFF   0x003adb10ULL
#define ME_DCF_SLOT_STRIDE       0x5570u
#define ME_DCF_FOLDER_STRIDE     0x04e6u

#define ME_SID_EMPTY             0x0200a003u
#define ME_RING_CAP              16u
#define ME_IO_CHUNK_BYTES        (4u * 1024u)
#define ME_IO_MMAP_BYTES         (512u * 1024u)

#define ME_DBL_CAUTION_NONE       0u
#define ME_DBL_CAUTION_JPG_ONLY   1u
#define ME_DBL_CAUTION_CONT_BURST 2u
#define ME_DBL_CAUTION_BULB_TIMER 3u
#define ME_DBL_SID_CAUTION_BLBT   0x0200a04cu /* Stock 34-lang "此照相模式下无法使用。" / "Unavailable in this shooting mode." */

/* Pure uint32_t tables (zero pointers -> zero relocs under -fpie!) */
static const uint32_t me_dbl_caution_sids_jpg[4] = {
    ME_DBL_SID_CAUTION_JPG_ONLY, ME_SID_EMPTY, ME_SID_EMPTY, ME_SID_EMPTY
};
static const uint32_t me_dbl_caution_sids_burst[4] = {
    ME_DBL_SID_CAUTION_CONT_BURST, ME_SID_EMPTY, ME_SID_EMPTY, ME_SID_EMPTY
};
static const uint32_t me_dbl_caution_sids_blbt[4] = {
    ME_DBL_SID_CAUTION_BLBT, ME_SID_EMPTY, ME_SID_EMPTY, ME_SID_EMPTY
};

static inline long me_sys1(long nr, long a0) {
    register long x8 __asm__("x8") = nr;
    register long x0 __asm__("x0") = a0;
    __asm__ volatile("svc #0" : "+r"(x0) : "r"(x8) : "memory");
    return x0;
}

static inline long me_sys3(long nr, long a0, long a1, long a2) {
    register long x8 __asm__("x8") = nr;
    register long x0 __asm__("x0") = a0;
    register long x1 __asm__("x1") = a1;
    register long x2 __asm__("x2") = a2;
    __asm__ volatile("svc #0" : "+r"(x0) : "r"(x8), "r"(x1), "r"(x2) : "memory");
    return x0;
}

static inline long me_sys4(long nr, long a0, long a1, long a2, long a3) {
    register long x8 __asm__("x8") = nr;
    register long x0 __asm__("x0") = a0;
    register long x1 __asm__("x1") = a1;
    register long x2 __asm__("x2") = a2;
    register long x3 __asm__("x3") = a3;
    __asm__ volatile("svc #0" : "+r"(x0) : "r"(x8), "r"(x1), "r"(x2), "r"(x3) : "memory");
    return x0;
}

static inline long me_sys5(long nr, long a0, long a1, long a2, long a3, long a4) {
    register long x8 __asm__("x8") = nr;
    register long x0 __asm__("x0") = a0;
    register long x1 __asm__("x1") = a1;
    register long x2 __asm__("x2") = a2;
    register long x3 __asm__("x3") = a3;
    register long x4 __asm__("x4") = a4;
    __asm__ volatile("svc #0" : "+r"(x0) : "r"(x8), "r"(x1), "r"(x2), "r"(x3), "r"(x4) : "memory");
    return x0;
}

static inline long me_sys6(long nr, long a0, long a1, long a2, long a3, long a4, long a5) {
    register long x8 __asm__("x8") = nr;
    register long x0 __asm__("x0") = a0;
    register long x1 __asm__("x1") = a1;
    register long x2 __asm__("x2") = a2;
    register long x3 __asm__("x3") = a3;
    register long x4 __asm__("x4") = a4;
    register long x5 __asm__("x5") = a5;
    __asm__ volatile("svc #0" : "+r"(x0) : "r"(x8), "r"(x1), "r"(x2), "r"(x3), "r"(x4), "r"(x5) : "memory");
    return x0;
}

#define me_memzero    s1c_memzero
#define me_memcpy     s1c_memcpy
#define me_unlink_vfs s1c_unlink_vfs

static size_t me_strlen(const char *s) {
    size_t n = 0u;
    if (!s) return 0u;
    while (s[n] != '\0') n++;
    return n;
}

static void me_strlcpy(char *dst, const char *src, size_t cap) {
    if (!dst || cap == 0u) return;
    size_t i = 0u;
    if (src) {
        while (i + 1u < cap && src[i] != '\0') {
            dst[i] = src[i];
            i++;
        }
    }
    dst[i] = '\0';
}

static int me_streq(const char *a, const char *b) {
    size_t i = 0u;
    if (!a || !b) return 0;
    while (a[i] == b[i]) {
        if (a[i] == '\0') return 1;
        i++;
    }
    return 0;
}

static char me_upper(char c) {
    return (c >= 'a' && c <= 'z') ? (char)(c - ('a' - 'A')) : c;
}

static int me_path_is_jpg(const char *p) {
    size_t n = me_strlen(p);
    if (n < 5u) return 0;
    return p[n - 4u] == '.' &&
           me_upper(p[n - 3u]) == 'J' &&
           me_upper(p[n - 2u]) == 'P' &&
           me_upper(p[n - 1u]) == 'G';
}

static uint64_t me_now_ms(void) {
    uint64_t us = 0ULL;
    return s1c_monotonic_us(&us) ? (us / 1000ULL) : 0ULL;
}

static void me_sleep_ms(uint32_t ms) {
    s1c_sleep_us(ms * 1000u);
}

static int me_file_exists_vfs(const char *path) {
    uint8_t st[128];
    return me_sys4(ME_NR_NEWFSTATAT, ME_AT_FDCWD, (long)path, (long)st, 0L) == 0L;
}

static int me_write_atomic_vfs(const char *tmp_path, const char *dst_path,
                               const char *sync_dir, const void *buf, size_t len) {
    return s1c_write_atomic_vfs(tmp_path, dst_path, sync_dir, buf, len, 0644L);
}

/* =========================================================================
 * 3. Dynamic libmpr / libc APIs (resolved via dlsym@plt 0x017166a0)
 * ========================================================================= */
typedef void (*still_write_cb_fn)(void *param);
typedef int  (*pthread_create_fn)(uint64_t *tid, const void *attr, void *(*fn)(void *), void *arg);
typedef int  (*pthread_detach_fn)(uint64_t tid);
typedef uint32_t (*sidb_set_at_fn)(const void *set_ptr, uint32_t idx);
typedef void (*sidb_rec_clear_fn)(void *rec);
typedef int  (*sidb_issue_uid_fn)(uint32_t media_id, uint32_t *out_uid, int flag);
typedef int  (*sidb_update_fn)(uint32_t target_uid, const void *rec, int flag2, int flag3);
typedef int  (*sidb_flush_fn)(uint32_t media_id);
typedef int32_t (*fsys_flush_fn)(void *handle);
typedef int32_t (*fsys_mkdir_fn)(const char *path);
typedef void (*mpr_lock_fn)(void *lock_obj);
typedef uint32_t (*msidconv_get_slot_fn)(void *msidconv_obj, uint32_t media_id);

typedef enum {
    ME_EVT_NONE         = 0,
    ME_EVT_STILL_WRITE  = 1,
    ME_EVT_MANUAL_BLEND = 2,
    ME_EVT_RECOVER_ON   = 3,
    ME_EVT_DISARM       = 4
} me_evt_kind_t;

typedef struct {
    uint32_t kind;
    uint32_t media_id;
    uint32_t uid1;
    uint32_t uid2;
    uint32_t mode;
} me_work_item_t;

typedef struct {
    /* Core config & state machine */
    volatile uint32_t boot_init_done;
    volatile uint32_t cfg_loaded;
    volatile uint32_t mode;             /* enum me_dbl_mode (0..4) */
    volatile uint32_t sm_state;         /* enum me_dbl_sm_state */
    volatile uint32_t kill_switch;      /* 1 when /setting/ghost8.off exists */
    volatile uint32_t caution_active;   /* 0=none, 1=JPG_ONLY, 2=CONT_BURST (shared 0x0395) */
    volatile uint32_t burst_suppressed; /* 1 while suppressed by continuous shooting drive mode */

    /* Worker & event-hook lifecycle */
    volatile uint32_t swf_hook_installed;
    void *volatile   *swf_slot_ptr;
    volatile uint32_t worker_started;
    volatile uint32_t wake_seq;
    volatile uint32_t rpc_seq;
    volatile uint32_t suspending;       /* [H14] 1 during Warm Suspend quiesce */
    volatile uint32_t worker_busy;      /* [H14] 1 while worker is executing a job */
    still_write_cb_fn orig_still_write_cb;

    /* Lock-free ring buffer (16 slots) */
    volatile uint32_t ring_head;
    volatile uint32_t ring_tail;
    volatile uint32_t ring_lock;
    me_work_item_t    ring[ME_RING_CAP];

    /* Shot #1 & Composite skip tracking */
    volatile uint32_t shot1_media_id;
    volatile uint32_t shot1_uid;
    uint32_t shot1_folder;
    uint32_t shot1_file_num;
    char     shot1_path[ME_DBL_PATH_MAX];

    uint32_t composite_uid;
    uint32_t composite_media_id;
    uint64_t skip_until_ms;

    /* Still Playback current/previous photo cache (from mpr::ReadStillImage) */
    volatile uint32_t pb_media_id;
    volatile uint32_t pb_cur_uid;
    volatile uint32_t pb_prev_uid;

    /* Playback Trash long-press state (UI thread only) */
    uint32_t del_held;
    uint32_t del_triggered;
    uint64_t del_down_ms;
    uint32_t del_replay_ev[94];

    /* Resolved dynamic symbols */
    uint32_t             apis_resolved;
    sidb_set_at_fn       fn_sidb_set_at;
    sidb_rec_clear_fn    fn_sidb_rec_clear;
    sidb_issue_uid_fn    fn_sidb_issue_uid;
    sidb_update_fn       fn_sidb_update;
    sidb_flush_fn        fn_sidb_flush;
    fsys_flush_fn        fn_fsys_flush;
    fsys_mkdir_fn        fn_fsys_mkdir;
    mpr_lock_fn          fn_mpr_lock;
    mpr_lock_fn          fn_mpr_unlock;
    msidconv_get_slot_fn fn_get_slot_id;
    void                *obj_msidconv;
    uintptr_t            libmpr_base;

    /* Diagnostics */
    volatile int32_t  last_error;
    volatile uint32_t manual_trigger_count;
    volatile uint32_t blend_success_count;
    volatile uint32_t ghost_success_count;
    volatile uint32_t dcf_update_count;

    /* Serialized /setting/me_dbl.dat persistence & Off-toggle concurrency hardening
     * (appended AFTER worker_busy so suspending @ +0x34 and worker_busy @ +0x38 stay fixed) */
    volatile uint32_t cfg_io_lock;       /* Try-lock serializing /setting/me_dbl.tmp writes */
    volatile uint32_t cfg_gen;           /* Monotonic generation bumped on every set() */
    volatile uint32_t cfg_flushed_gen;   /* Last cfg_gen durably persisted (dirty iff != cfg_gen) */
    volatile uint32_t session_gen;       /* Monotonic generation bumped on every set() */
    volatile uint32_t disarm_pending;    /* Atomic fallback if ME_EVT_DISARM ring push fails */
    volatile uint32_t disarm_gen;        /* session_gen carried by fallback disarm_pending */
    uint32_t          shot1_gen;         /* Worker-only: session_gen when Shot #1 was armed */
    volatile uint64_t cfg_retry_after_ms;/* 1 Hz throttle for draw_fb persist retry */

    /* Worker-only scratch buffers (in PH[29] .bss — zero stack bloat, zero heap!) */
    uint8_t  io_buf[ME_IO_CHUNK_BYTES];
    uint8_t  rec_tmp1[ME_SIDB_REC_BYTES];
    uint8_t  rec_tmp2[ME_SIDB_REC_BYTES];
    uint8_t  rec_out[ME_SIDB_REC_BYTES];
    me_dbl_req_t  rpc_req;
    me_dbl_resp_t rpc_resp;
} me_dbl_ap_state_t;

typedef char me_dbl_assert_suspending_off[offsetof(me_dbl_ap_state_t, suspending) == 0x34u ? 1 : -1];
typedef char me_dbl_assert_worker_busy_off[offsetof(me_dbl_ap_state_t, worker_busy) == 0x38u ? 1 : -1];
typedef char me_dbl_assert_cfg_io_lock_off[offsetof(me_dbl_ap_state_t, cfg_io_lock) == 0x4ccu ? 1 : -1];
typedef char me_dbl_assert_cfg_gen_off[offsetof(me_dbl_ap_state_t, cfg_gen) == 0x4d0u ? 1 : -1];
typedef char me_dbl_assert_cfg_flushed_gen_off[offsetof(me_dbl_ap_state_t, cfg_flushed_gen) == 0x4d4u ? 1 : -1];
typedef char me_dbl_assert_session_gen_off[offsetof(me_dbl_ap_state_t, session_gen) == 0x4d8u ? 1 : -1];
typedef char me_dbl_assert_disarm_pending_off[offsetof(me_dbl_ap_state_t, disarm_pending) == 0x4dcu ? 1 : -1];
typedef char me_dbl_assert_disarm_gen_off[offsetof(me_dbl_ap_state_t, disarm_gen) == 0x4e0u ? 1 : -1];
typedef char me_dbl_assert_shot1_gen_off[offsetof(me_dbl_ap_state_t, shot1_gen) == 0x4e4u ? 1 : -1];

#define ME_CFG_UNINIT  0u
#define ME_CFG_LOADING 1u
#define ME_CFG_READY   2u

static me_dbl_ap_state_t g_me;

static void me_resolve_dyn_apis(void) {
    if (__atomic_load_n(&g_me.apis_resolved, __ATOMIC_ACQUIRE))
        return;
    g_me.fn_sidb_set_at    = (sidb_set_at_fn)me_plt_dlsym(0, "_ZNK4sidb3set2atEj");
    g_me.fn_sidb_rec_clear = (sidb_rec_clear_fn)me_plt_dlsym(0, "_ZN4sidb10recordInfo5clearEv");
    g_me.fn_sidb_issue_uid = (sidb_issue_uid_fn)me_plt_dlsym(0, "_ZN4sidb13IssueUniqueIdEjPjb");
    g_me.fn_sidb_update    = (sidb_update_fn)me_plt_dlsym(0, "_ZN4sidb6UpdateEjRKNS_10recordInfoEbb");
    g_me.fn_sidb_flush     = (sidb_flush_fn)me_plt_dlsym(0, "_ZN4sidb5FlushEj");
    g_me.fn_fsys_flush     = (fsys_flush_fn)me_plt_dlsym(0, "Fsys_Flush");
    g_me.fn_fsys_mkdir     = (fsys_mkdir_fn)me_plt_dlsym(0, "Fsys_Mkdir");
    g_me.fn_mpr_lock       = (mpr_lock_fn)me_plt_dlsym(0, "_ZN3mpr6thread10normalLock4lockEv");
    g_me.fn_mpr_unlock     = (mpr_lock_fn)me_plt_dlsym(0, "_ZN3mpr6thread10normalLock6unlockEv");
    g_me.fn_get_slot_id    = (msidconv_get_slot_fn)me_plt_dlsym(0, "_ZN3mpr8msidconv9GetSlotIDEj");
    g_me.obj_msidconv      = me_plt_dlsym(0, "_ZN3mpr10g_msidconvE");
    void *swf_sym = me_plt_dlsym(0, "_ZN3mpr28gp_evtStillWriteFinishedFuncE");
    if (swf_sym && (uintptr_t)swf_sym > ME_LIBMPR_SWF_OFF) {
        g_me.libmpr_base = (uintptr_t)swf_sym - ME_LIBMPR_SWF_OFF;
    }
    __atomic_store_n(&g_me.apis_resolved, 1u, __ATOMIC_RELEASE);
}

/* =========================================================================
 * 4. Continuous Burst Guard, Still File Format Guard & `/setting/me_dbl.dat`
 * ========================================================================= */
__attribute__((visibility("default")))
int me_dbl_is_cont_burst_mode(void) {
    const volatile uint32_t *dm_p = me_stock_drive_mode_get();
    if (!dm_p) return 0;
    uint32_t dm = *dm_p;
    return (dm < 32u && (((ME_DBL_CONT_BURST_MASK >> dm) & 1u) != 0u)) ? 1 : 0;
}

__attribute__((visibility("default")))
int me_dbl_is_blbt_drive_inhibited(void) {
    const volatile uint32_t *dm_p = me_stock_drive_mode_get();
    if (!dm_p) return 0;
    uint32_t dm = *dm_p;
    return (dm < 32u && (((BLBT_DRIVE_DISALLOW_MASK >> dm) & 1u) != 0u)) ? 1 : 0;
}

__attribute__((visibility("default")))
int me_dbl_is_still_format_jpeg_capable(void) {
    /* Match Sony's own JPEG-active predicate (0x01911300):
     * MID 7 JPEG/HEIF Switch (0x028f3b9c): 0=JPEG, 1=HEIF(4:2:0), 2=HEIF(4:2:2). */
    const volatile uint32_t *jh_p = me_stock_jpeg_heif_switch_get();
    if (jh_p && *jh_p != 0u) return 0;

    const volatile uint32_t *rm_p = me_stock_rec_media_get();
    uint32_t rec_media = rm_p ? *rm_p : 0u;
    if (rec_media == 3u) {
        /* Sort Recording: Slot 1 = MID 15, Slot 2 = MID 21 (0=RAW, 1=JPEG, 2=HEIF) */
        const volatile uint32_t *s1 = me_stock_sort_slot1_fmt_get();
        const volatile uint32_t *s2 = me_stock_sort_slot2_fmt_get();
        uint32_t f1 = s1 ? *s1 : 0u;
        uint32_t f2 = s2 ? *s2 : 0u;
        return (f1 == 1u || f2 == 1u) ? 1 : 0;
    }
    /* Normal / Simult: MID 9 (0=RAW, 1=RAW+JPEG, 2=RAW+HEIF, 3=JPEG, 4=HEIF) */
    const volatile uint32_t *fmt_p = me_stock_still_fmt_get();
    uint32_t fmt = fmt_p ? *fmt_p : 3u;
    return (fmt == 1u || fmt == 3u) ? 1 : 0;
}

static uint32_t me_dbl_disabled_reason(void) {
    const volatile uint32_t *sm_p = me_stock_native_mode();
    if (sm_p && *sm_p == 3u)
        return ME_DBL_CAUTION_BULB_TIMER; /* REC_MOVIE (Movie / S&Q): stock 0x0200a04c */
    if (blbt_is_enabled())
        return ME_DBL_CAUTION_BULB_TIMER;
    if (me_dbl_is_cont_burst_mode())
        return ME_DBL_CAUTION_CONT_BURST;
    if (!me_dbl_is_still_format_jpeg_capable())
        return ME_DBL_CAUTION_JPG_ONLY;
    return ME_DBL_CAUTION_NONE;
}

static uint32_t me_dbl_read_cfg_file(void) {
    uint8_t buf[16];
    int r = s1c_read_vfs_bounded(ME_DBL_CFG_PATH, buf, sizeof(buf) - 1u);
    if (r <= 0) return (uint32_t)ME_DBL_MODE_OFF;
    uint8_t b = buf[0];
    /* Accept both ASCII '0'..'4' and raw binary 0..4 */
    if (b >= (uint8_t)'0' && b <= (uint8_t)'4') return (uint32_t)(b - (uint8_t)'0');
    if (b <= 4u) return (uint32_t)b;
    return (uint32_t)ME_DBL_MODE_OFF;
}

static void me_wake_worker(void) {
    __atomic_add_fetch(&g_me.wake_seq, 1u, __ATOMIC_ACQ_REL);
    (void)me_sys6(ME_NR_FUTEX, (long)&g_me.wake_seq, ME_FUTEX_WAKE_PRIVATE, 1L, 0L, 0L, 0L);
}

static int me_dbl_cfg_is_dirty(void) {
    uint32_t fg = __atomic_load_n(&g_me.cfg_flushed_gen, __ATOMIC_ACQUIRE);
    uint32_t cg = __atomic_load_n(&g_me.cfg_gen, __ATOMIC_ACQUIRE);
    return (fg != cg) ? 1 : 0;
}

/* Serialized atomic eMMC persistence (/setting/me_dbl.dat) with monotonic
 * cfg_flushed_gen handoff (zero lost-update race):
 *   - Writer stores g_me.mode (ACQ_REL), bumps g_me.cfg_gen (SEQ_CST), then calls
 *     me_dbl_persist_try_sync(0u).
 *   - Flusher acquires cfg_io_lock (try-lock normally; bounded <=200ms wait on
 *     power-off when wait_for_lock!=0), snapshots gen = load(cfg_gen, ACQUIRE)
 *     BEFORE mode = load(mode, ACQUIRE), writes atomically (with OFF unlinkat
 *     belt-and-suspenders on error), stores cfg_flushed_gen = gen (RELEASE) only
 *     on success, releases cfg_io_lock (SEQ_CST), then re-checks
 *     cfg_flushed_gen != load(cfg_gen, SEQ_CST) to catch any concurrent bump. */
static void me_dbl_persist_try_sync(uint32_t wait_for_lock) {
    uint32_t waited = 0u;
    int ok;
retry_io:
    if (wait_for_lock) {
        while (__atomic_exchange_n(&g_me.cfg_io_lock, 1u, __ATOMIC_SEQ_CST) != 0u) {
            if (waited >= 40u) {
                return;
            }
            me_sleep_ms(5u);
            waited++;
        }
    } else if (__atomic_exchange_n(&g_me.cfg_io_lock, 1u, __ATOMIC_SEQ_CST) != 0u) {
        return;
    }

    ok = 1;
    for (;;) {
        uint32_t gen = __atomic_load_n(&g_me.cfg_gen, __ATOMIC_ACQUIRE);
        if (__atomic_load_n(&g_me.cfg_flushed_gen, __ATOMIC_ACQUIRE) == gen) {
            break;
        }
        uint32_t mode = __atomic_load_n(&g_me.mode, __ATOMIC_ACQUIRE);
        if (mode >= (uint32_t)ME_DBL_MODE_COUNT) mode = (uint32_t)ME_DBL_MODE_OFF;

        char ch = (char)('0' + (int)mode);
        if (!me_write_atomic_vfs("/setting/me_dbl.tmp", ME_DBL_CFG_PATH, "/setting", &ch, 1u)) {
            if (mode == (uint32_t)ME_DBL_MODE_OFF &&
                __atomic_load_n(&g_me.cfg_gen, __ATOMIC_ACQUIRE) == gen &&
                __atomic_load_n(&g_me.mode, __ATOMIC_ACQUIRE) == (uint32_t)ME_DBL_MODE_OFF) {
                me_unlink_vfs(ME_DBL_CFG_PATH);
                s1c_sync_dir("/setting");
            }
            __atomic_store_n(&g_me.cfg_retry_after_ms, me_now_ms() + 1000ULL, __ATOMIC_RELEASE);
            ok = 0;
            break;
        }

        __atomic_store_n(&g_me.cfg_flushed_gen, gen, __ATOMIC_RELEASE);
        if (__atomic_load_n(&g_me.cfg_gen, __ATOMIC_ACQUIRE) == gen) {
            break;
        }
    }
    __atomic_store_n(&g_me.cfg_io_lock, 0u, __ATOMIC_SEQ_CST);
    if (ok &&
        __atomic_load_n(&g_me.cfg_flushed_gen, __ATOMIC_ACQUIRE) !=
        __atomic_load_n(&g_me.cfg_gen, __ATOMIC_SEQ_CST)) {
        goto retry_io;
    }
}

static uint32_t me_dbl_refresh_kill_switch(void) {
    uint32_t k = me_file_exists_vfs(ME_DBL_GHOST_OFF_PATH) ? 1u : 0u;
    __atomic_store_n(&g_me.kill_switch, k, __ATOMIC_RELEASE);
    me_dbl_ghost_set_kill_switch(k);
    return k;
}

/* =========================================================================
 * 5. Ring Buffer & Lazy Worker Spawn / Event-Hook Installation
 * ========================================================================= */
static int me_ring_push(uint32_t kind, uint32_t media_id, uint32_t uid1,
                        uint32_t uid2, uint32_t mode) {
    while (__atomic_exchange_n(&g_me.ring_lock, 1u, __ATOMIC_ACQUIRE) != 0u) {
        /* tiny critical section */
    }
    int pushed = 0;
    uint32_t head = g_me.ring_head;
    uint32_t tail = __atomic_load_n(&g_me.ring_tail, __ATOMIC_ACQUIRE);
    if ((head - tail) < ME_RING_CAP) {
        me_work_item_t *it = &g_me.ring[head & (ME_RING_CAP - 1u)];
        it->kind = kind;
        it->media_id = media_id;
        it->uid1 = uid1;
        it->uid2 = uid2;
        it->mode = mode;
        __atomic_store_n(&g_me.ring_head, head + 1u, __ATOMIC_RELEASE);
        pushed = 1;
    }
    __atomic_store_n(&g_me.ring_lock, 0u, __ATOMIC_RELEASE);
    if (pushed) {
        me_wake_worker();
    }
    return pushed;
}

static int me_ring_pop(me_work_item_t *out) {
    uint32_t tail = g_me.ring_tail;
    uint32_t head = __atomic_load_n(&g_me.ring_head, __ATOMIC_ACQUIRE);
    if (tail == head) return 0;
    s1c_memcpy(out, &g_me.ring[tail & (ME_RING_CAP - 1u)], sizeof(*out));
    __atomic_store_n(&g_me.ring_tail, tail + 1u, __ATOMIC_RELEASE);
    return 1;
}

static void me_dbl_still_write_finished_impl(void *param);
static void *me_dbl_worker_main(void *arg);

static void me_ensure_swf_hook_installed(void) {
    if (__atomic_load_n(&g_me.swf_hook_installed, __ATOMIC_ACQUIRE))
        return;
    void **slot = (void **)__atomic_load_n(&g_me.swf_slot_ptr, __ATOMIC_ACQUIRE);
    if (!slot) {
        me_resolve_dyn_apis();
        slot = (void **)me_plt_dlsym(0, "_ZN3mpr28gp_evtStillWriteFinishedFuncE");
        if (!slot) return;
        __atomic_store_n(&g_me.swf_slot_ptr, (void *volatile *)slot, __ATOMIC_RELEASE);
    }
    void *cur = __atomic_load_n(slot, __ATOMIC_ACQUIRE);
    if (!cur) return;
    if (cur == (void *)me_dbl_still_write_finished_impl) {
        __atomic_store_n(&g_me.swf_hook_installed, 1u, __ATOMIC_RELEASE);
        return;
    }
    g_me.orig_still_write_cb = (still_write_cb_fn)cur;
    if (__atomic_compare_exchange_n(slot, &cur, (void *)me_dbl_still_write_finished_impl,
                                    0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
        __atomic_store_n(&g_me.swf_hook_installed, 1u, __ATOMIC_RELEASE);
    }
}

static void me_ensure_worker_started(void) {
    if (__atomic_load_n(&g_me.worker_started, __ATOMIC_ACQUIRE))
        return;
    uint32_t expected = 0u;
    if (!__atomic_compare_exchange_n(&g_me.worker_started, &expected, 1u,
                                     0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
        return;
    }
    pthread_create_fn pcreate = (pthread_create_fn)me_plt_dlsym(0, "pthread_create");
    pthread_detach_fn pdetach = (pthread_detach_fn)me_plt_dlsym(0, "pthread_detach");
    if (!pcreate) {
        __atomic_store_n(&g_me.worker_started, 0u, __ATOMIC_RELEASE);
        return;
    }
    uint64_t tid = 0ULL;
    if (pcreate(&tid, NULL, me_dbl_worker_main, NULL) == 0) {
        if (pdetach) pdetach(tid);
    } else {
        __atomic_store_n(&g_me.worker_started, 0u, __ATOMIC_RELEASE);
    }
}

static void me_ensure_cfg_loaded(void) {
    uint32_t st = __atomic_load_n(&g_me.cfg_loaded, __ATOMIC_ACQUIRE);
    if (st == ME_CFG_READY)
        return;
    if (st == ME_CFG_UNINIT) {
        uint32_t expected = ME_CFG_UNINIT;
        if (__atomic_compare_exchange_n(&g_me.cfg_loaded, &expected, ME_CFG_LOADING,
                                        0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
            uint32_t m = me_dbl_read_cfg_file();
            __atomic_store_n(&g_me.mode, m, __ATOMIC_RELEASE);
            __atomic_store_n(&g_me.cfg_flushed_gen,
                             __atomic_load_n(&g_me.cfg_gen, __ATOMIC_ACQUIRE),
                             __ATOMIC_RELEASE);
            uint32_t killed = me_dbl_refresh_kill_switch();
            if (m != (uint32_t)ME_DBL_MODE_OFF) {
                __atomic_store_n(&g_me.sm_state, (uint32_t)ME_DBL_SM_ARMED, __ATOMIC_RELEASE);
                me_dbl_ghost_set_armed(killed ? 0u : 1u);
                if (!killed && me_file_exists_vfs(ME_DBL_GHOST_ON_PATH)) {
                    uint32_t sgen = __atomic_load_n(&g_me.session_gen, __ATOMIC_ACQUIRE);
                    me_ring_push((uint32_t)ME_EVT_RECOVER_ON, 0u, 0u, 0u, sgen);
                }
                me_ensure_swf_hook_installed();
                me_ensure_worker_started();
            } else {
                __atomic_store_n(&g_me.sm_state, (uint32_t)ME_DBL_SM_IDLE, __ATOMIC_RELEASE);
                me_dbl_ghost_set_armed(0u);
            }
            __atomic_store_n(&g_me.boot_init_done, 1u, __ATOMIC_RELEASE);
            __atomic_store_n(&g_me.cfg_loaded, ME_CFG_READY, __ATOMIC_RELEASE);
            return;
        }
    }
    /* Concurrent caller observed ME_CFG_LOADING: wait (bounded) until ME_CFG_READY
     * so neither get() sees stale zero-init 0 nor loader overwrites concurrent set(0). */
    for (uint32_t waited = 0u; waited < 1000u; waited++) {
        if (__atomic_load_n(&g_me.cfg_loaded, __ATOMIC_ACQUIRE) == ME_CFG_READY)
            return;
        me_sleep_ms(1u);
    }
}

/* =========================================================================
 * 6. Dual-Slot Slot Filter, DCF Path Parser, MemInfo & JPEG EOI Guards
 * ========================================================================= */
static uint32_t me_primary_slot_for_simult(void) {
    if (s1c_slot_drive(0u) != '\0') return ME_MEDIA_SLOT1;
    if (s1c_slot_drive(1u) != '\0') return ME_MEDIA_SLOT2;
    return ME_MEDIA_SLOT1;
}

static int me_slot_should_accept_capture(uint32_t media_id) {
    if (media_id != ME_MEDIA_SLOT1 && media_id != ME_MEDIA_SLOT2)
        return 0;
    const volatile uint32_t *rm_p = me_stock_rec_media_get();
    uint32_t rec_media = rm_p ? *rm_p : 0u;
    if (rec_media == 2u) {
        /* Simultaneous Recording: deduplicate so Slot 1 + Slot 2 of the SAME
         * shutter press never pair with each other! */
        return (media_id == me_primary_slot_for_simult()) ? 1 : 0;
    }
    if (rec_media == 3u) {
        /* Sort Recording: only accept a slot configured to write JPEG */
        const volatile uint32_t *s1 = me_stock_sort_slot1_fmt_get();
        const volatile uint32_t *s2 = me_stock_sort_slot2_fmt_get();
        uint32_t f1 = s1 ? *s1 : 0u;
        uint32_t f2 = s2 ? *s2 : 0u;
        if (f1 == 1u && f2 == 1u) return (media_id == me_primary_slot_for_simult()) ? 1 : 0;
        if (media_id == ME_MEDIA_SLOT1) return (f1 == 1u) ? 1 : 0;
        return (f2 == 1u) ? 1 : 0;
    }
    /* Slot 1 (0) or Slot 2 (1), including Auto Switch Media Card (MID 192) */
    return 1;
}

static uint32_t me_parse_u32_dec(const char *s, size_t max_digits, size_t *out_len) {
    uint32_t v = 0u;
    size_t i = 0u;
    while (i < max_digits && s[i] >= '0' && s[i] <= '9') {
        v = v * 10u + (uint32_t)(s[i] - '0');
        i++;
    }
    if (out_len) *out_len = i;
    return v;
}

static uint32_t me_parse_u32_hex(const char *s, size_t *out_len) {
    uint32_t v = 0u;
    size_t i = 0u;
    if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) i = 2u;
    while (i < 16u) {
        char c = s[i];
        uint32_t d;
        if (c >= '0' && c <= '9') d = (uint32_t)(c - '0');
        else if (c >= 'a' && c <= 'f') d = 10u + (uint32_t)(c - 'a');
        else if (c >= 'A' && c <= 'F') d = 10u + (uint32_t)(c - 'A');
        else break;
        v = (v << 4) | d;
        i++;
    }
    if (out_len) *out_len = i;
    return v;
}

/* Parse `<drv>:/DCIM/<nnn><dir5>/<pfx4><nnnn>.JPG` (or `<pfx3><nnnnn>.JPG`).
 * Extracts directory prefix (`B:/DCIM/100MSDCF/`), folder_no (100..999),
 * filename prefix (`DSC` / `_DSC`), digit width (4 or 5), and file_num (1..9999). */
typedef struct {
    char     dir_prefix[64];  /* e.g. "B:/DCIM/100MSDCF/" */
    char     file_prefix[8];  /* e.g. "DSC0" or "DSC" or "_DSC" */
    uint32_t digit_width;     /* 4 or 5 */
    uint32_t folder_no;       /* 100..999 */
    uint32_t folder_pos;      /* byte offset of 3-digit folder_no in dir_prefix */
    uint32_t file_num;        /* 1..9999 */
} me_dcf_info_t;

static int me_parse_dcf_path(const char *path, me_dcf_info_t *out) {
    me_memzero(out, sizeof(*out));
    size_t len = me_strlen(path);
    if (len < 16u || len >= ME_DBL_PATH_MAX) return 0;

    /* Find last '/' separating dir_prefix and filename */
    size_t last_slash = 0u;
    for (size_t i = 0u; i < len; i++) {
        if (path[i] == '/') last_slash = i;
    }
    if (last_slash == 0u || last_slash + 2u >= sizeof(out->dir_prefix))
        return 0;
    me_memcpy(out->dir_prefix, path, last_slash + 1u);
    out->dir_prefix[last_slash + 1u] = '\0';

    /* Find previous '/' for folder number (first 3 digits of folder name) */
    size_t prev_slash = 0u;
    for (size_t i = 0u; i < last_slash; i++) {
        if (path[i] == '/') prev_slash = i;
    }
    size_t dlen = 0u;
    uint32_t fno = me_parse_u32_dec(path + prev_slash + 1u, 3u, &dlen);
    if (dlen != 3u || fno < 100u || fno > 999u) return 0;
    out->folder_no  = fno;
    out->folder_pos = (uint32_t)(prev_slash + 1u);

    /* Parse basename `<prefix><digits>.JPG` */
    const char *base = path + last_slash + 1u;
    size_t blen = len - (last_slash + 1u);
    if (blen < 9u || blen > 12u || !me_path_is_jpg(base)) return 0;
    size_t stem_len = blen - 4u; /* exclude ".JPG" */
    /* Sony DCF always uses 8-char stem: 4-char prefix + 4-digit num (e.g. DSC00042 -> "DSC0"+"0042"
     * or "DSC"+"00042" when stem is "DSC00042"). Keep last 4 digits as file_num (1..9999)! */
    if (stem_len < 5u || stem_len > 8u) return 0;
    size_t num_start = stem_len - 4u;
    size_t flen = 0u;
    uint32_t num = me_parse_u32_dec(base + num_start, 4u, &flen);
    if (flen != 4u || num < 1u || num > 9999u) return 0;
    if (num_start >= sizeof(out->file_prefix)) return 0;
    me_memcpy(out->file_prefix, base, num_start);
    out->file_prefix[num_start] = '\0';
    out->digit_width = 4u;
    out->file_num = num;
    return 1;
}

static void me_format_dcf_name(const me_dcf_info_t *info, uint32_t file_num,
                               const char *ext, char *out_base, size_t cap) {
    size_t plen = me_strlen(info->file_prefix);
    size_t elen = me_strlen(ext);
    if (plen + 4u + elen + 1u > cap) {
        if (cap > 0u) out_base[0] = '\0';
        return;
    }
    me_memcpy(out_base, info->file_prefix, plen);
    out_base[plen + 0u] = (char)('0' + (int)((file_num / 1000u) % 10u));
    out_base[plen + 1u] = (char)('0' + (int)((file_num / 100u) % 10u));
    out_base[plen + 2u] = (char)('0' + (int)((file_num / 10u) % 10u));
    out_base[plen + 3u] = (char)('0' + (int)(file_num % 10u));
    me_memcpy(out_base + plen + 4u, ext, elen + 1u);
}

static void me_join_path(const char *dir, const char *base, char *out, size_t cap) {
    size_t dl = me_strlen(dir);
    size_t bl = me_strlen(base);
    if (dl + bl + 1u > cap) {
        if (cap > 0u) out[0] = '\0';
        return;
    }
    me_memcpy(out, dir, dl);
    me_memcpy(out + dl, base, bl + 1u);
}

static uint32_t me_read_mem_available_kb(void) {
    long fd = me_sys4(ME_NR_OPENAT, ME_AT_FDCWD, (long)"/proc/meminfo",
                      ME_O_RDONLY | ME_O_CLOEXEC, 0L);
    if (fd < 0L) return ME_MIN_MEM_AVAIL_KB; /* offline/sim fallback */
    char buf[1024];
    long r;
    do {
        r = me_sys3(ME_NR_READ, fd, (long)buf, (long)(sizeof(buf) - 1u));
    } while (r == -4L); /* [L7] EINTR retry */
    (void)me_sys1(ME_NR_CLOSE, fd);
    if (r <= 0L) return 0u;
    buf[r] = '\0';
    static const char needle[] = "MemAvailable:";
    size_t nlen = sizeof(needle) - 1u;
    for (long i = 0; i + (long)nlen < r; i++) {
        size_t j = 0u;
        while (j < nlen && buf[i + (long)j] == needle[j]) j++;
        if (j == nlen) {
            const char *p = buf + i + (long)nlen;
            while (*p == ' ' || *p == '\t') p++;
            size_t d = 0u;
            uint32_t kb = me_parse_u32_dec(p, 10u, &d);
            return (d > 0u) ? kb : 0u;
        }
    }
    return 0u;
}

static int me_fsys_exists(const char *path) {
    void *h = NULL;
    if (me_plt_fsys_open(path, &h, ME_FSYS_O_RDONLY) == 0 && h) {
        (void)me_plt_fsys_close(h);
        return 1;
    }
    return 0;
}

/* Validate JPEG SOI (FF D8) + EOI (FF D9 within last 64 bytes) via PrFILE2.
 * Retries briefly (up to 5 x 100 ms) in case card write buffer is still settling. */
static int me_fsys_validate_jpeg(const char *fsys_path, uint32_t *out_size) {
    if (out_size) *out_size = 0u;
    for (uint32_t attempt = 0u; attempt < 5u; attempt++) {
        void *h = NULL;
        if (me_plt_fsys_open(fsys_path, &h, ME_FSYS_O_RDONLY) == 0 && h) {
            uint64_t fsz = 0ULL;
            int ok = 0;
            if (me_plt_fsys_seek(h, 0, ME_FSYS_SEEK_END, &fsz) == 0 &&
                fsz >= (uint64_t)ME_MIN_JPG_BYTES && fsz <= (uint64_t)ME_MAX_JPG_BYTES) {
                uint8_t head[2];
                uint8_t tail[64];
                uint64_t pos = 0ULL;
                if (me_plt_fsys_seek(h, 0, ME_FSYS_SEEK_SET, &pos) == 0 &&
                    me_plt_fsys_read(h, head, 2u) == 2 &&
                    head[0] == 0xFFu && head[1] == 0xD8u) {
                    uint32_t tlen = (fsz >= 64ULL) ? 64u : (uint32_t)fsz;
                    if (me_plt_fsys_seek(h, (int64_t)(fsz - tlen), ME_FSYS_SEEK_SET, &pos) == 0 &&
                        me_plt_fsys_read(h, tail, tlen) == (int32_t)tlen) {
                        for (uint32_t k = 0u; k + 1u < tlen; k++) {
                            if (tail[k] == 0xFFu && tail[k + 1u] == 0xD9u) {
                                ok = 1;
                                break;
                            }
                        }
                    }
                }
            }
            (void)me_plt_fsys_close(h);
            if (ok) {
                if (out_size) *out_size = (uint32_t)fsz;
                return 1;
            }
        }
        me_sleep_ms(100u);
    }
    return 0;
}

/* Acquire a transient 4 KiB-aligned 512 KiB anonymous mmap I/O buffer (0 B permanent
 * PH[29] BSS growth; 8x fewer PrFILE2 Fsys_Read/Write & VFS syscalls). Automatically
 * falls back to static 4 KiB g_me.io_buf if mmap fails under memory pressure. */
static uint8_t *me_io_buf_acquire(uint32_t *out_chunk_sz) {
    long p = me_sys6(ME_NR_MMAP, 0L, (long)ME_IO_MMAP_BYTES,
                     ME_PROT_RW, ME_MAP_PRIV_ANON, -1L, 0L);
    if (p != 0L && (uint64_t)p < (uint64_t)(-4095LL)) {
        *out_chunk_sz = ME_IO_MMAP_BYTES;
        return (uint8_t *)(uintptr_t)p;
    }
    *out_chunk_sz = ME_IO_CHUNK_BYTES;
    return g_me.io_buf;
}

static void me_io_buf_release(uint8_t *buf, uint32_t chunk_sz) {
    if (buf != g_me.io_buf && buf != NULL) {
        (void)me_sys3(ME_NR_MUNMAP, (long)(uintptr_t)buf, (long)chunk_sz, 0L);
    }
}

/* Copy a file from PrFILE2 (`fsys_path`) to AP Linux `/tmp_wbshd/` (`vfs_path`),
 * releasing the PrFILE2 handle immediately on completion or error. */
static int me_copy_fsys_to_vfs(const char *fsys_path, const char *vfs_path, uint32_t *out_bytes) {
    if (out_bytes) *out_bytes = 0u;
    void *h = NULL;
    if (me_plt_fsys_open(fsys_path, &h, ME_FSYS_O_RDONLY) != 0 || !h)
        return 0;
    long fd = me_sys4(ME_NR_OPENAT, ME_AT_FDCWD, (long)vfs_path,
                      ME_O_WRONLY | ME_O_CREAT | ME_O_TRUNC | ME_O_CLOEXEC, 0600L);
    if (fd < 0L) {
        (void)me_plt_fsys_close(h);
        return 0;
    }
    uint32_t chunk_sz = ME_IO_CHUNK_BYTES;
    uint8_t *io_buf = me_io_buf_acquire(&chunk_sz);
    uint32_t total = 0u;
    int ok = 1;
    for (;;) {
        int32_t n = me_plt_fsys_read(h, io_buf, chunk_sz);
        if (n < 0) { ok = 0; break; }
        if (n == 0) break;
        if (total + (uint32_t)n > ME_MAX_JPG_BYTES) { ok = 0; break; }
        uint32_t off = 0u;
        while (off < (uint32_t)n) {
            long w = me_sys3(ME_NR_WRITE, fd, (long)(io_buf + off), (long)((uint32_t)n - off));
            if (w == -4L) continue; /* [L7] EINTR retry */
            if (w <= 0L) { ok = 0; break; }
            off += (uint32_t)w;
        }
        if (!ok) break;
        total += (uint32_t)n;
    }
    me_io_buf_release(io_buf, chunk_sz);
    (void)me_plt_fsys_close(h);
    if (me_sys1(ME_NR_CLOSE, fd) != 0L) ok = 0;
    if (!ok || total < ME_MIN_JPG_BYTES) {
        me_unlink_vfs(vfs_path);
        return 0;
    }
    if (out_bytes) *out_bytes = total;
    return 1;
}

/* Copy `/tmp_wbshd/me_out.jpg` to PrFILE2 staging file, flush, close, and atomic basename rename. */
static int me_copy_vfs_to_fsys_atomic(const char *vfs_path, const char *dir_prefix,
                                      const char *final_base, uint32_t *out_bytes) {
    if (out_bytes) *out_bytes = 0u;
    long fd = me_sys4(ME_NR_OPENAT, ME_AT_FDCWD, (long)vfs_path,
                      ME_O_RDONLY | ME_O_CLOEXEC, 0L);
    if (fd < 0L) return 0;

    char stage_path[ME_DBL_PATH_MAX];
    me_join_path(dir_prefix, "MEDTMP01.JPG", stage_path, sizeof(stage_path));
    (void)me_plt_fsys_remove(stage_path);

    void *h = NULL;
    if (me_plt_fsys_open(stage_path, &h, ME_FSYS_O_WCREAT) != 0 || !h) {
        (void)me_sys1(ME_NR_CLOSE, fd);
        return 0;
    }
    uint32_t chunk_sz = ME_IO_CHUNK_BYTES;
    uint8_t *io_buf = me_io_buf_acquire(&chunk_sz);
    uint32_t total = 0u;
    int ok = 1;
    for (;;) {
        long n = me_sys3(ME_NR_READ, fd, (long)io_buf, (long)chunk_sz);
        if (n == -4L) continue; /* [L7] EINTR retry */
        if (n < 0L) { ok = 0; break; }
        if (n == 0L) break;
        uint32_t off = 0u;
        while (off < (uint32_t)n) {
            int32_t w = me_plt_fsys_write(h, io_buf + off, (uint32_t)n - off);
            if (w <= 0) { ok = 0; break; }
            off += (uint32_t)w;
        }
        if (!ok) break;
        total += (uint32_t)n;
    }
    me_io_buf_release(io_buf, chunk_sz);
    (void)me_sys1(ME_NR_CLOSE, fd);
    if (ok && g_me.fn_fsys_flush) {
        (void)g_me.fn_fsys_flush(h);
    }
    if (me_plt_fsys_close(h) != 0) ok = 0;
    if (!ok || total < ME_MIN_JPG_BYTES) {
        (void)me_plt_fsys_remove(stage_path);
        return 0;
    }
    /* Sony PrFILE2 Fsys_Rename takes (old_full_path, new_basename_ONLY)! */
    if (me_plt_fsys_rename(stage_path, final_base) != 0) {
        (void)me_plt_fsys_remove(stage_path);
        return 0;
    }
    if (out_bytes) *out_bytes = total;
    return 1;
}

/* =========================================================================
 * 7. `/setting/ghost8.on` Persistence & Reboot/STR Recovery
 * ========================================================================= */
static size_t me_fmt_u32_dec(char *dst, uint32_t v) {
    char tmp[12];
    size_t n = 0u;
    if (v == 0u) { dst[0] = '0'; return 1u; }
    while (v > 0u && n < sizeof(tmp)) {
        tmp[n++] = (char)('0' + (int)(v % 10u));
        v /= 10u;
    }
    for (size_t i = 0u; i < n; i++) dst[i] = tmp[n - 1u - i];
    return n;
}

static size_t me_fmt_u32_hex(char *dst, uint32_t v) {
    static const char hex[] = "0123456789abcdef";
    dst[0] = '0'; dst[1] = 'x';
    for (int i = 7; i >= 0; i--) {
        dst[2 + (7 - i)] = hex[(v >> (i * 4)) & 0xFu];
    }
    return 10u;
}

static void me_save_ghost_on_file(uint32_t file_num, uint32_t media_id,
                                  uint32_t folder_no, uint32_t uid, const char *path) {
    char buf[384];
    size_t p = 0u;
    p += me_fmt_u32_dec(buf + p, file_num); buf[p++] = ' ';
    p += me_fmt_u32_dec(buf + p, file_num); buf[p++] = ' ';
    p += me_fmt_u32_hex(buf + p, media_id); buf[p++] = ' ';
    p += me_fmt_u32_dec(buf + p, folder_no); buf[p++] = ' ';
    p += me_fmt_u32_hex(buf + p, uid); buf[p++] = ' ';
    size_t plen = me_strlen(path);
    if (p + plen + 2u > sizeof(buf)) return;
    me_memcpy(buf + p, path, plen);
    p += plen;
    buf[p++] = '\n';
    (void)me_write_atomic_vfs("/setting/ghost8.tmp", ME_DBL_GHOST_ON_PATH, "/setting", buf, p);
}

static int me_load_ghost_on_file(uint32_t *out_file_num, uint32_t *out_media_id,
                                 uint32_t *out_folder, uint32_t *out_uid,
                                 char *out_path, size_t path_cap) {
    char buf[384];
    int r = s1c_read_vfs_bounded(ME_DBL_GHOST_ON_PATH, buf, sizeof(buf) - 2u);
    if (r <= 0) return 0;
    buf[r] = '\0';

    const char *p = buf;
    size_t n = 0u;
    uint32_t fnum = me_parse_u32_dec(p, 5u, &n);
    if (n == 0u) return 0;
    p += n; while (*p == ' ') p++;
    (void)me_parse_u32_dec(p, 5u, &n); /* baseline */
    if (n == 0u) return 0;
    p += n; while (*p == ' ') p++;
    uint32_t mid = me_parse_u32_hex(p, &n);
    if (n == 0u) return 0;
    p += n; while (*p == ' ') p++;
    uint32_t fno = me_parse_u32_dec(p, 4u, &n);
    if (n == 0u) return 0;
    p += n; while (*p == ' ') p++;
    uint32_t uid = me_parse_u32_hex(p, &n);
    if (n == 0u) return 0;
    p += n; while (*p == ' ') p++;
    size_t i = 0u;
    while (p[i] != '\0' && p[i] != '\n' && p[i] != '\r' && i + 1u < path_cap) {
        out_path[i] = p[i];
        i++;
    }
    out_path[i] = '\0';
    if (i < 10u || !me_path_is_jpg(out_path)) return 0;
    *out_file_num = fnum;
    *out_media_id = mid;
    *out_folder   = fno;
    *out_uid      = uid;
    return 1;
}

/* =========================================================================
 * 8. Unix Domain Socket RPC Client (`/tmp_wbshd/me_dbl.sock`)
 * ========================================================================= */
static int me_rpc_call(const me_dbl_req_t *req, me_dbl_resp_t *resp) {
    me_memzero(resp, sizeof(*resp));
    long fd = me_sys3(ME_NR_SOCKET, ME_AF_UNIX, ME_SOCK_STREAM | ME_SOCK_CLOEXEC, 0L);
    if (fd < 0L) return (int)ME_DBL_ERR_IO;

    struct {
        int64_t tv_sec;
        int64_t tv_usec;
    } tv;
    tv.tv_sec = 5; tv.tv_usec = 0;
    (void)me_sys5(ME_NR_SETSOCKOPT, fd, ME_SOL_SOCKET, ME_SO_SNDTIMEO, (long)&tv, (long)sizeof(tv));
    tv.tv_sec = 25; tv.tv_usec = 0;
    (void)me_sys5(ME_NR_SETSOCKOPT, fd, ME_SOL_SOCKET, ME_SO_RCVTIMEO, (long)&tv, (long)sizeof(tv));

    struct {
        uint16_t sun_family;
        char     sun_path[108];
    } addr;
    me_memzero(&addr, sizeof(addr));
    addr.sun_family = (uint16_t)ME_AF_UNIX;
    me_strlcpy(addr.sun_path, ME_DBL_SOCK_PATH, sizeof(addr.sun_path));
    long addr_len = (long)(2u + me_strlen(addr.sun_path) + 1u);

    if (me_sys3(ME_NR_CONNECT, fd, (long)&addr, addr_len) < 0L) {
        (void)me_sys1(ME_NR_CLOSE, fd);
        return (int)ME_DBL_ERR_IO;
    }

    const uint8_t *wptr = (const uint8_t *)req;
    size_t wdone = 0u;
    while (wdone < sizeof(*req)) {
        long w = me_sys3(ME_NR_WRITE, fd, (long)(wptr + wdone), (long)(sizeof(*req) - wdone));
        if (w == -4L) continue; /* [L7] EINTR retry */
        if (w <= 0L) {
            (void)me_sys1(ME_NR_CLOSE, fd);
            return (int)ME_DBL_ERR_IO;
        }
        wdone += (size_t)w;
    }

    uint64_t deadline_ms = me_now_ms() + 25000ULL;
    uint8_t *rptr = (uint8_t *)resp;
    size_t rdone = 0u;
    while (rdone < sizeof(*resp)) {
        if (req->opcode == (uint16_t)ME_DBL_OP_BLEND_2SHOT) {
            struct {
                int32_t fd;
                int16_t events;
                int16_t revents;
            } pfd;
            struct {
                int64_t tv_sec;
                int64_t tv_nsec;
            } pts;
            pfd.fd      = (int32_t)fd;
            pfd.events  = 0x0001; /* POLLIN */
            pfd.revents = 0;
            pts.tv_sec  = 0;
            pts.tv_nsec = 400000000LL; /* 400 ms (~2.5 Hz dot animation during synthesis) */
            long pr = me_sys5(ME_NR_PPOLL, (long)&pfd, 1L, (long)&pts, 0L, 8L);
            if (pr == 0L) {
                me_dbl_banner_tick_anim();
                if (me_now_ms() >= deadline_ms) {
                    (void)me_sys1(ME_NR_CLOSE, fd);
                    return (int)ME_DBL_ERR_IO;
                }
                continue;
            }
            if (pr < 0L) {
                if (pr == -4L) { /* EINTR */
                    if (me_now_ms() >= deadline_ms) {
                        (void)me_sys1(ME_NR_CLOSE, fd);
                        return (int)ME_DBL_ERR_IO;
                    }
                    continue;
                }
                (void)me_sys1(ME_NR_CLOSE, fd);
                return (int)ME_DBL_ERR_IO;
            }
        }
        long r = me_sys3(ME_NR_READ, fd, (long)(rptr + rdone), (long)(sizeof(*resp) - rdone));
        if (r == -4L) continue; /* EINTR */
        if (r <= 0L) {
            (void)me_sys1(ME_NR_CLOSE, fd);
            return (int)ME_DBL_ERR_IO;
        }
        rdone += (size_t)r;
    }
    (void)me_sys1(ME_NR_CLOSE, fd);

    if (resp->magic != ME_DBL_RPC_MAGIC || resp->version != ME_DBL_RPC_VERSION ||
        resp->seq != req->seq) {
        return (int)ME_DBL_ERR_BAD_MAGIC;
    }
    return (int)resp->status;
}

/* =========================================================================
 * 9. SIDB Registration & DcfNamer Cache Update
 * ========================================================================= */
static int me_register_sidb_and_dcf(uint32_t media_id, uint32_t src_uid,
                                    const me_dcf_info_t *dcf, uint32_t out_file_num,
                                    const char *final_path, uint32_t out_size,
                                    uint32_t *out_new_uid) {
    if (out_new_uid) *out_new_uid = 0u;
    me_resolve_dyn_apis();
    if (!g_me.fn_sidb_issue_uid || !g_me.fn_sidb_update || !g_me.fn_sidb_flush)
        return (int)ME_DBL_ERR_INTERNAL;

    /* 1. Read source record (Shot #2) for 12B capture timestamp */
    me_memzero(g_me.rec_tmp2, ME_SIDB_REC_BYTES);
    if (g_me.fn_sidb_rec_clear) g_me.fn_sidb_rec_clear(g_me.rec_tmp2);
    int has_src = (src_uid != 0u && me_plt_sidb_select(media_id, src_uid, g_me.rec_tmp2, 0) == 0);

    /* 2. Issue fresh unique_id on media_id */
    uint32_t new_uid = 0u;
    if (g_me.fn_sidb_issue_uid(media_id, &new_uid, 0) != 0 || new_uid == 0u)
        return (int)ME_DBL_ERR_INTERNAL;

    /* 3. Populate 0x620 B sidb::recordInfo matching libmpr RegisterDcfRecordInfoOnSidb (0xb95b0) */
    me_memzero(g_me.rec_out, ME_SIDB_REC_BYTES);
    if (g_me.fn_sidb_rec_clear) g_me.fn_sidb_rec_clear(g_me.rec_out);
    *(uint32_t *)(g_me.rec_out + 0x000u) = 1u;      /* STILL content */
    *(uint32_t *)(g_me.rec_out + 0x004u) = new_uid;
    *(uint32_t *)(g_me.rec_out + 0x008u) = 0u;
    if (has_src) {
        me_memcpy(g_me.rec_out + 0x00cu, g_me.rec_tmp2 + 0x00cu, 12u); /* 12B timestamp */
    }
    g_me.rec_out[0x01cu] = 1u;
    *(uint32_t *)(g_me.rec_out + 0x020u) = 0u;
    g_me.rec_out[0x024u] = 1u;
    g_me.rec_out[ME_SIDB_HAS_JPG_OFF] = 1u;
    me_strlcpy((char *)(g_me.rec_out + ME_SIDB_JPG_PATH_OFF), final_path, ME_SIDB_JPG_PATH_MAX);
    *(uint32_t *)(g_me.rec_out + ME_SIDB_JPG_SIZE_OFF) = out_size;
    g_me.rec_out[0x619u] = 0u;
    g_me.rec_out[0x61au] = 1u;
    g_me.rec_out[0x61cu] = 1u;

    /* 4. Insert new record via sidb::Update(0xffffffff, &rec, 0, 0) + sidb::Flush(media_id) */
    if (g_me.fn_sidb_update(0xffffffffu, g_me.rec_out, 0, 0) != 0)
        return (int)ME_DBL_ERR_INTERNAL;
    if (g_me.fn_sidb_flush(media_id) != 0)
        return (int)ME_DBL_ERR_INTERNAL;

    /* 5. Verify fresh sidb::Select */
    me_memzero(g_me.rec_tmp1, ME_SIDB_REC_BYTES);
    if (me_plt_sidb_select(media_id, new_uid, g_me.rec_tmp1, 0) != 0)
        return (int)ME_DBL_ERR_INTERNAL;

    /* 6. Update DcfNamer file-number bitmap under mpr::thread::normalLock (libmpr+0x3adb10) */
    if (g_me.libmpr_base != 0u && g_me.fn_mpr_lock && g_me.fn_mpr_unlock &&
        g_me.fn_get_slot_id && g_me.obj_msidconv &&
        dcf->folder_no >= 100u && dcf->folder_no <= 999u &&
        out_file_num >= 1u && out_file_num <= 9999u) {
        const uint32_t *pro = (const uint32_t *)(g_me.libmpr_base + ME_LIBMPR_SETFN_OFF);
        if (*pro == ME_LIBMPR_SETFN_PROLOGUE) {
            uint32_t slot_idx = g_me.fn_get_slot_id(g_me.obj_msidconv, media_id);
            if (slot_idx <= 3u) {
                void *dcf_lock = (void *)(g_me.libmpr_base + ME_LIBMPR_DCF_LOCK_OFF);
                g_me.fn_mpr_lock(dcf_lock);
                uint8_t *slot_ptr = (uint8_t *)(g_me.libmpr_base + ME_LIBMPR_DCF_TBL_OFF) +
                                    (size_t)slot_idx * ME_DCF_SLOT_STRIDE;
                if (slot_ptr[0] != 0u) {
                    uint8_t *fn_tbl = *(uint8_t **)(slot_ptr + 0xb8u);
                    if (fn_tbl) {
                        uint8_t *ent = fn_tbl + (size_t)(dcf->folder_no - 100u) * ME_DCF_FOLDER_STRIDE;
                        uint32_t byte_idx = out_file_num >> 3;
                        uint8_t  bit_mask = (uint8_t)(1u << (out_file_num & 7u));
                        if ((ent[byte_idx] & bit_mask) == 0u) {
                            ent[byte_idx] |= bit_mask;
                            uint16_t cnt = *(uint16_t *)(ent + 0x4e4u);
                            *(uint16_t *)(ent + 0x4e4u) = (uint16_t)(cnt + 1u);
                        }
                        uint16_t hi = *(uint16_t *)(ent + 0x4e2u);
                        if (out_file_num > (uint32_t)hi) {
                            *(uint16_t *)(ent + 0x4e2u) = (uint16_t)out_file_num;
                        }
                        uint16_t fhi = *(uint16_t *)(slot_ptr + 0xc0u);
                        if (dcf->folder_no > (uint32_t)fhi) {
                            *(uint16_t *)(slot_ptr + 0xc0u) = (uint16_t)dcf->folder_no;
                        }
                        __atomic_add_fetch(&g_me.dcf_update_count, 1u, __ATOMIC_RELAXED);
                    }
                }
                g_me.fn_mpr_unlock(dcf_lock);
            }
        }
    }

    if (out_new_uid) *out_new_uid = new_uid;
    return (int)ME_DBL_OK;
}

/* =========================================================================
 * 10. Core Worker Operations (Ghost Render, 2-Shot Blend, Recovery)
 * ========================================================================= */
static int me_select_jpg_path(uint32_t media_id, uint32_t uid, char *out_path, size_t cap) {
    if (out_path && cap > 0u) out_path[0] = '\0';
    if (uid == 0u) return 0;
    me_resolve_dyn_apis();
    me_memzero(g_me.rec_tmp1, ME_SIDB_REC_BYTES);
    if (g_me.fn_sidb_rec_clear) g_me.fn_sidb_rec_clear(g_me.rec_tmp1);
    if (me_plt_sidb_select(media_id, uid, g_me.rec_tmp1, 0) != 0)
        return 0;
    if (g_me.rec_tmp1[ME_SIDB_HAS_JPG_OFF] == 0u)
        return 0;
    const char *p = (const char *)(g_me.rec_tmp1 + ME_SIDB_JPG_PATH_OFF);
    if (!me_path_is_jpg(p))
        return 0;
    me_strlcpy(out_path, p, cap);
    return 1;
}

static int me_run_render_ghost(const char *fsys_path) {
    if (me_dbl_refresh_kill_switch())
        return (int)ME_DBL_OK;
    if (me_read_mem_available_kb() < ME_MIN_MEM_AVAIL_KB)
        return (int)ME_DBL_ERR_NOMEM;
    uint32_t jpg_sz = 0u;
    if (!me_fsys_validate_jpeg(fsys_path, &jpg_sz))
        return (int)ME_DBL_ERR_TRUNCATED;

    uint32_t copied = 0u;
    if (!me_copy_fsys_to_vfs(fsys_path, ME_DBL_STAGE_IN1, &copied))
        return (int)ME_DBL_ERR_IO;

    me_memzero(&g_me.rpc_req, sizeof(g_me.rpc_req));
    g_me.rpc_req.magic   = ME_DBL_RPC_MAGIC;
    g_me.rpc_req.version = ME_DBL_RPC_VERSION;
    g_me.rpc_req.opcode  = (uint16_t)ME_DBL_OP_RENDER_GHOST;
    g_me.rpc_req.seq     = __atomic_add_fetch(&g_me.rpc_seq, 1u, __ATOMIC_RELAXED);
    g_me.rpc_req.alpha   = (uint8_t)ME_DBL_GHOST_ALPHA_DEFAULT;
    g_me.rpc_req.flags   = ME_DBL_GFLAG_MAP_STRETCH;
    me_strlcpy(g_me.rpc_req.path1, ME_DBL_STAGE_IN1, sizeof(g_me.rpc_req.path1));
    me_strlcpy(g_me.rpc_req.out_path, ME_DBL_GHOST_BIN, sizeof(g_me.rpc_req.out_path));

    int rc = me_rpc_call(&g_me.rpc_req, &g_me.rpc_resp);
    me_unlink_vfs(ME_DBL_STAGE_IN1); /* always remove staged JPG immediately */
    if (rc != (int)ME_DBL_OK)
        return rc;

    int32_t lrc = me_dbl_ghost_load_from_file(ME_DBL_GHOST_BIN);
    if (lrc == 0) {
        __atomic_add_fetch(&g_me.ghost_success_count, 1u, __ATOMIC_RELAXED);
    }
    return (int)lrc;
}

static int me_run_blend_pair(uint32_t media_id, const char *path1, const char *path2,
                             uint32_t shot2_uid, uint32_t mode, uint32_t *out_comp_uid) {
    if (out_comp_uid) *out_comp_uid = 0u;
    if (mode < (uint32_t)ME_DBL_MODE_AVERAGE || mode > (uint32_t)ME_DBL_MODE_ADDITIVE)
        return (int)ME_DBL_ERR_BAD_MODE;
    if (me_read_mem_available_kb() < ME_MIN_MEM_AVAIL_KB)
        return (int)ME_DBL_ERR_NOMEM;

    me_dcf_info_t dcf;
    if (!me_parse_dcf_path(path2, &dcf))
        return (int)ME_DBL_ERR_BAD_REQ;

    uint32_t sz1 = 0u, sz2 = 0u;
    if (!me_fsys_validate_jpeg(path1, &sz1) || !me_fsys_validate_jpeg(path2, &sz2))
        return (int)ME_DBL_ERR_TRUNCATED;

    /* Copy both compressed JPGs to /tmp_wbshd/ then release PrFILE2 completely */
    uint32_t c1 = 0u, c2 = 0u;
    if (!me_copy_fsys_to_vfs(path1, ME_DBL_STAGE_IN1, &c1)) {
        me_unlink_vfs(ME_DBL_STAGE_IN1);
        return (int)ME_DBL_ERR_IO;
    }
    if (!me_copy_fsys_to_vfs(path2, ME_DBL_STAGE_IN2, &c2)) {
        me_unlink_vfs(ME_DBL_STAGE_IN1);
        me_unlink_vfs(ME_DBL_STAGE_IN2);
        return (int)ME_DBL_ERR_IO;
    }

    me_memzero(&g_me.rpc_req, sizeof(g_me.rpc_req));
    g_me.rpc_req.magic   = ME_DBL_RPC_MAGIC;
    g_me.rpc_req.version = ME_DBL_RPC_VERSION;
    g_me.rpc_req.opcode  = (uint16_t)ME_DBL_OP_BLEND_2SHOT;
    g_me.rpc_req.seq     = __atomic_add_fetch(&g_me.rpc_seq, 1u, __ATOMIC_RELAXED);
    g_me.rpc_req.mode    = (uint8_t)mode;
    g_me.rpc_req.quality = (uint8_t)ME_DBL_DEFAULT_QUALITY;
    g_me.rpc_req.flags   = ME_DBL_BFLAG_NONE;
    me_strlcpy(g_me.rpc_req.path1, ME_DBL_STAGE_IN1, sizeof(g_me.rpc_req.path1));
    me_strlcpy(g_me.rpc_req.path2, ME_DBL_STAGE_IN2, sizeof(g_me.rpc_req.path2));
    me_strlcpy(g_me.rpc_req.out_path, ME_DBL_STAGE_OUT, sizeof(g_me.rpc_req.out_path));

    int rc = me_rpc_call(&g_me.rpc_req, &g_me.rpc_resp);
    /* Immediately unlink both staged inputs before writing output */
    me_unlink_vfs(ME_DBL_STAGE_IN1);
    me_unlink_vfs(ME_DBL_STAGE_IN2);
    if (rc != (int)ME_DBL_OK) {
        me_unlink_vfs(ME_DBL_STAGE_OUT);
        return rc;
    }

    /* Allocate next unused consecutive DCF file number in Shot #2's folder;
     * [L8] if current folder reached 9999 (or has no free slot), roll over to next DCF folder (100..999). */
    uint32_t out_num = 0u;
    char final_base[32];
    char final_path[ME_DBL_PATH_MAX];
    char probe_base[32];
    char probe_path[ME_DBL_PATH_MAX];
    for (uint32_t cand = dcf.file_num + 1u; cand <= 9999u; cand++) {
        me_format_dcf_name(&dcf, cand, ".JPG", final_base, sizeof(final_base));
        me_join_path(dcf.dir_prefix, final_base, final_path, sizeof(final_path));
        if (me_fsys_exists(final_path)) continue;
        me_format_dcf_name(&dcf, cand, ".ARW", probe_base, sizeof(probe_base));
        me_join_path(dcf.dir_prefix, probe_base, probe_path, sizeof(probe_path));
        if (me_fsys_exists(probe_path)) continue;
        me_format_dcf_name(&dcf, cand, ".HIF", probe_base, sizeof(probe_base));
        me_join_path(dcf.dir_prefix, probe_base, probe_path, sizeof(probe_path));
        if (me_fsys_exists(probe_path)) continue;
        out_num = cand;
        break;
    }
    if (out_num == 0u && dcf.folder_no < 999u) {
        size_t dlen = me_strlen(dcf.dir_prefix);
        if (dlen >= (size_t)dcf.folder_pos + 4u && dcf.dir_prefix[dlen - 1u] == '/') {
            me_resolve_dyn_apis();
            for (uint32_t next_fno = dcf.folder_no + 1u; next_fno <= 999u && out_num == 0u; next_fno++) {
                char roll_dir[64];
                char mk_path[64];
                me_memcpy(roll_dir, dcf.dir_prefix, dlen + 1u);
                roll_dir[dcf.folder_pos + 0u] = (char)('0' + (int)((next_fno / 100u) % 10u));
                roll_dir[dcf.folder_pos + 1u] = (char)('0' + (int)((next_fno / 10u) % 10u));
                roll_dir[dcf.folder_pos + 2u] = (char)('0' + (int)(next_fno % 10u));
                me_memcpy(mk_path, roll_dir, dlen - 1u);
                mk_path[dlen - 1u] = '\0';
                if (g_me.fn_fsys_mkdir) {
                    (void)g_me.fn_fsys_mkdir(mk_path);
                }
                for (uint32_t cand = 1u; cand <= 9999u; cand++) {
                    me_format_dcf_name(&dcf, cand, ".JPG", final_base, sizeof(final_base));
                    me_join_path(roll_dir, final_base, final_path, sizeof(final_path));
                    if (me_fsys_exists(final_path)) continue;
                    me_format_dcf_name(&dcf, cand, ".ARW", probe_base, sizeof(probe_base));
                    me_join_path(roll_dir, probe_base, probe_path, sizeof(probe_path));
                    if (me_fsys_exists(probe_path)) continue;
                    me_format_dcf_name(&dcf, cand, ".HIF", probe_base, sizeof(probe_base));
                    me_join_path(roll_dir, probe_base, probe_path, sizeof(probe_path));
                    if (me_fsys_exists(probe_path)) continue;
                    me_memcpy(dcf.dir_prefix, roll_dir, dlen + 1u);
                    dcf.folder_no = next_fno;
                    out_num = cand;
                    break;
                }
            }
        }
    }
    if (out_num == 0u) {
        me_unlink_vfs(ME_DBL_STAGE_OUT);
        return (int)ME_DBL_ERR_IO;
    }

    uint32_t out_bytes = 0u;
    int w_ok = me_copy_vfs_to_fsys_atomic(ME_DBL_STAGE_OUT, dcf.dir_prefix, final_base, &out_bytes);
    me_unlink_vfs(ME_DBL_STAGE_OUT);
    if (!w_ok) return (int)ME_DBL_ERR_IO;

    uint32_t new_uid = 0u;
    rc = me_register_sidb_and_dcf(media_id, shot2_uid, &dcf, out_num, final_path, out_bytes, &new_uid);
    if (rc != (int)ME_DBL_OK) return rc;

    if (out_comp_uid) *out_comp_uid = new_uid;
    __atomic_add_fetch(&g_me.blend_success_count, 1u, __ATOMIC_RELAXED);
    return (int)ME_DBL_OK;
}

static void me_disarm_worker(int disarm_ghost_if_off) {
    /* Tear down armed Shot #1 base frame, ghost buffers, and /setting/ghost8.on.
     * When mode == OFF and disarm_ghost_if_off != 0, also disarm g_ghost and reset
     * sm_state = IDLE; when mode != OFF, return cleanly to ARMED. */
    me_dbl_ghost_request_hide();
    me_dbl_ghost_release_buffers();
    me_unlink_vfs(ME_DBL_GHOST_BIN);
    me_unlink_vfs(ME_DBL_GHOST_ON_PATH);
    __atomic_store_n(&g_me.shot1_uid, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&g_me.shot1_media_id, 0u, __ATOMIC_RELEASE);
    g_me.shot1_folder   = 0u;
    g_me.shot1_file_num = 0u;
    g_me.shot1_path[0]  = '\0';
    uint32_t cur_mode = __atomic_load_n(&g_me.mode, __ATOMIC_ACQUIRE);
    if (cur_mode == (uint32_t)ME_DBL_MODE_OFF) {
        if (disarm_ghost_if_off) {
            me_dbl_ghost_set_armed(0u);
        }
        __atomic_store_n(&g_me.sm_state, (uint32_t)ME_DBL_SM_IDLE, __ATOMIC_RELEASE);
    } else if (__atomic_load_n(&g_me.sm_state, __ATOMIC_ACQUIRE) !=
               (uint32_t)ME_DBL_SM_SKIP_COMPOSITE) {
        __atomic_store_n(&g_me.sm_state, (uint32_t)ME_DBL_SM_ARMED, __ATOMIC_RELEASE);
    }
}

static void me_clear_shot1_worker(void) {
    me_disarm_worker(0);
}

/* Monotonic wrap-safe max-CAS for full-ring disarm fallback so a delayed lower
 * sgen from a concurrent caller can never overwrite a newer disarm_gen. */
static void me_set_disarm_pending(uint32_t sgen) {
    uint32_t cur = __atomic_load_n(&g_me.disarm_gen, __ATOMIC_ACQUIRE);
    while ((int32_t)(sgen - cur) > 0) {
        if (__atomic_compare_exchange_n(&g_me.disarm_gen, &cur, sgen,
                                        0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
            break;
        }
    }
    __atomic_store_n(&g_me.disarm_pending, 1u, __ATOMIC_RELEASE);
    me_wake_worker();
}

/* Lock-free callback/UI-safe Shot #1 disarm helper (used on Continuous Burst OR non-JPEG/BLBT switch). */
static void me_clear_shot1_async(void) {
    uint32_t st = __atomic_load_n(&g_me.sm_state, __ATOMIC_ACQUIRE);
    uint32_t s1_uid = __atomic_load_n(&g_me.shot1_uid, __ATOMIC_ACQUIRE);
    if (st == (uint32_t)ME_DBL_SM_SHOT1_GHOST || s1_uid != 0u) {
        uint32_t sgen = __atomic_add_fetch(&g_me.session_gen, 1u, __ATOMIC_ACQ_REL);
        __atomic_store_n(&g_me.shot1_uid, 0u, __ATOMIC_RELEASE);
        __atomic_store_n(&g_me.shot1_media_id, 0u, __ATOMIC_RELEASE);
        if (st == (uint32_t)ME_DBL_SM_SHOT1_GHOST) {
            uint32_t cur_mode = __atomic_load_n(&g_me.mode, __ATOMIC_ACQUIRE);
            __atomic_store_n(&g_me.sm_state,
                             (cur_mode != (uint32_t)ME_DBL_MODE_OFF)
                                 ? (uint32_t)ME_DBL_SM_ARMED
                                 : (uint32_t)ME_DBL_SM_IDLE,
                             __ATOMIC_RELEASE);
        }
        me_dbl_ghost_request_hide();
        if (__atomic_load_n(&g_me.worker_started, __ATOMIC_ACQUIRE)) {
            if (!me_ring_push((uint32_t)ME_EVT_DISARM, 0u, sgen, 0u, 0u)) {
                me_set_disarm_pending(sgen);
            }
        } else {
            me_disarm_worker(0);
        }
    }
}

/* Lock-free callback/UI-safe burst suppression helper: marks burst_suppressed=1 and,
 * if a Shot #1 base frame was armed, clears its state immediately and queues ONE
 * ME_EVT_DISARM (with disarm_pending fallback) to release ghost mmap buffers & unlink ghost8.on. */
static void me_suppress_for_burst_async(void) {
    __atomic_store_n(&g_me.burst_suppressed, 1u, __ATOMIC_RELEASE);
    me_clear_shot1_async();
}

static int me_session_cancelled(uint32_t expected_gen) {
    return (__atomic_load_n(&g_me.mode, __ATOMIC_ACQUIRE) == (uint32_t)ME_DBL_MODE_OFF ||
            __atomic_load_n(&g_me.session_gen, __ATOMIC_ACQUIRE) != expected_gen) ? 1 : 0;
}

static void me_handle_still_write(uint32_t media_id, uint32_t uid, uint32_t cap_gen) {
    uint32_t mode = __atomic_load_n(&g_me.mode, __ATOMIC_ACQUIRE);
    if (mode == (uint32_t)ME_DBL_MODE_OFF ||
        __atomic_load_n(&g_me.session_gen, __ATOMIC_ACQUIRE) != cap_gen)
        return;
    if (me_dbl_is_cont_burst_mode()) {
        __atomic_store_n(&g_me.burst_suppressed, 1u, __ATOMIC_RELEASE);
        me_clear_shot1_worker();
        return;
    }
    __atomic_store_n(&g_me.burst_suppressed, 0u, __ATOMIC_RELEASE);
    if (!me_dbl_is_still_format_jpeg_capable() || blbt_is_enabled()) {
        me_clear_shot1_worker();
        return;
    }
    if (!me_slot_should_accept_capture(media_id)) return;

    uint32_t st = __atomic_load_n(&g_me.sm_state, __ATOMIC_ACQUIRE);
    uint64_t now = me_now_ms();
    if (st == (uint32_t)ME_DBL_SM_SKIP_COMPOSITE) {
        if (uid == g_me.composite_uid && media_id == g_me.composite_media_id) {
            __atomic_store_n(&g_me.sm_state, (uint32_t)ME_DBL_SM_ARMED, __ATOMIC_RELEASE);
            return;
        }
        if (now >= g_me.skip_until_ms || uid != g_me.composite_uid) {
            __atomic_store_n(&g_me.sm_state, (uint32_t)ME_DBL_SM_ARMED, __ATOMIC_RELEASE);
            st = (uint32_t)ME_DBL_SM_ARMED;
        }
    }

    char path[ME_DBL_PATH_MAX];
    if (!me_select_jpg_path(media_id, uid, path, sizeof(path))) {
        /* RAW-only or HEIF-only shot — ignore */
        return;
    }

    if (st == (uint32_t)ME_DBL_SM_ARMED || st == (uint32_t)ME_DBL_SM_IDLE) {
        me_dcf_info_t dcf;
        if (!me_parse_dcf_path(path, &dcf)) return;
        __atomic_store_n(&g_me.shot1_media_id, media_id, __ATOMIC_RELEASE);
        __atomic_store_n(&g_me.shot1_uid,      uid,      __ATOMIC_RELEASE);
        g_me.shot1_folder   = dcf.folder_no;
        g_me.shot1_file_num = dcf.file_num;
        g_me.shot1_gen      = cap_gen;
        me_strlcpy(g_me.shot1_path, path, sizeof(g_me.shot1_path));
        __atomic_store_n(&g_me.sm_state, (uint32_t)ME_DBL_SM_SHOT1_GHOST, __ATOMIC_RELEASE);

        if (!me_dbl_refresh_kill_switch()) {
            int grc = me_run_render_ghost(path);
            __atomic_store_n(&g_me.last_error, grc, __ATOMIC_RELEASE);
            if (me_session_cancelled(cap_gen)) {
                me_disarm_worker(1);
                return;
            }
            me_dbl_ghost_set_armed(1u);
            if (grc == (int)ME_DBL_OK) {
                me_save_ghost_on_file(dcf.file_num, media_id, dcf.folder_no, uid, path);
            }
        } else if (me_session_cancelled(cap_gen)) {
            me_disarm_worker(1);
        }
        return;
    }

    if (st == (uint32_t)ME_DBL_SM_SHOT1_GHOST) {
        if (uid == g_me.shot1_uid && media_id == g_me.shot1_media_id)
            return; /* duplicate notification */
        /* Hide & release ghost immediately before synthesis */
        me_dbl_ghost_request_hide();
        me_dbl_ghost_release_buffers();
        me_unlink_vfs(ME_DBL_GHOST_BIN);
        me_unlink_vfs(ME_DBL_GHOST_ON_PATH);
        __atomic_store_n(&g_me.sm_state, (uint32_t)ME_DBL_SM_SYNTHESIZING, __ATOMIC_RELEASE);
        me_dbl_banner_show_synthesizing();

        uint32_t comp_uid = 0u;
        int brc = me_run_blend_pair(media_id, g_me.shot1_path, path, uid, mode, &comp_uid);
        __atomic_store_n(&g_me.last_error, brc, __ATOMIC_RELEASE);
        __atomic_store_n(&g_me.shot1_uid, 0u, __ATOMIC_RELEASE);
        __atomic_store_n(&g_me.shot1_media_id, 0u, __ATOMIC_RELEASE);
        g_me.shot1_folder   = 0u;
        g_me.shot1_file_num = 0u;
        g_me.shot1_path[0]  = '\0';

        if (me_session_cancelled(cap_gen)) {
            me_disarm_worker(1);
            if (brc == (int)ME_DBL_OK && comp_uid != 0u &&
                __atomic_load_n(&g_me.mode, __ATOMIC_ACQUIRE) != (uint32_t)ME_DBL_MODE_OFF) {
                /* Composite file is already written & SIDB-registered while user switched
                 * blend mode (1->2) or rapidly toggled OFF->ON mid-blend: still record
                 * composite_uid + SKIP_COMPOSITE so Sony's trailing DCF callback is skipped. */
                g_me.composite_uid      = comp_uid;
                g_me.composite_media_id = media_id;
                g_me.skip_until_ms      = me_now_ms() + (uint64_t)ME_SKIP_COMPOSITE_MS;
                __atomic_store_n(&g_me.sm_state, (uint32_t)ME_DBL_SM_SKIP_COMPOSITE, __ATOMIC_RELEASE);
                me_dbl_banner_show_done(me_now_ms());
            } else {
                me_dbl_banner_clear();
            }
            return;
        }

        if (brc == (int)ME_DBL_OK && comp_uid != 0u) {
            g_me.composite_uid      = comp_uid;
            g_me.composite_media_id = media_id;
            g_me.skip_until_ms      = me_now_ms() + (uint64_t)ME_SKIP_COMPOSITE_MS;
            __atomic_store_n(&g_me.sm_state, (uint32_t)ME_DBL_SM_SKIP_COMPOSITE, __ATOMIC_RELEASE);
            me_dbl_banner_show_done(me_now_ms());
        } else {
            __atomic_store_n(&g_me.sm_state, (uint32_t)ME_DBL_SM_ARMED, __ATOMIC_RELEASE);
            me_dbl_banner_show_error((brc != (int)ME_DBL_OK) ? brc : (int)ME_DBL_ERR_INTERNAL, me_now_ms());
        }
    }
}

static void me_handle_manual_blend(uint32_t media_id, uint32_t uid1, uint32_t uid2, uint32_t mode) {
    me_dbl_banner_show_synthesizing();
    char p1[ME_DBL_PATH_MAX], p2[ME_DBL_PATH_MAX];
    if (!me_select_jpg_path(media_id, uid2, p2, sizeof(p2))) {
        __atomic_store_n(&g_me.last_error, (int32_t)ME_DBL_ERR_BAD_REQ, __ATOMIC_RELEASE);
        me_dbl_banner_show_error((int32_t)ME_DBL_ERR_BAD_REQ, me_now_ms());
        return;
    }
    int have_p1 = (uid1 != 0u) ? me_select_jpg_path(media_id, uid1, p1, sizeof(p1)) : 0;
    if (!have_p1) {
        /* Fallback: probe descending DCF file numbers in same folder */
        me_dcf_info_t dcf;
        if (me_parse_dcf_path(p2, &dcf)) {
            char b[32];
            for (uint32_t step = 1u; step <= 64u && dcf.file_num > step; step++) {
                me_format_dcf_name(&dcf, dcf.file_num - step, ".JPG", b, sizeof(b));
                me_join_path(dcf.dir_prefix, b, p1, sizeof(p1));
                if (me_fsys_exists(p1)) {
                    have_p1 = 1;
                    break;
                }
            }
        }
    }
    if (!have_p1 || me_streq(p1, p2)) {
        __atomic_store_n(&g_me.last_error, (int32_t)ME_DBL_ERR_BAD_REQ, __ATOMIC_RELEASE);
        me_dbl_banner_show_error((int32_t)ME_DBL_ERR_BAD_REQ, me_now_ms());
        return;
    }
    uint32_t comp_uid = 0u;
    int rc = me_run_blend_pair(media_id, p1, p2, uid2, mode, &comp_uid);
    __atomic_store_n(&g_me.last_error, rc, __ATOMIC_RELEASE);
    if (rc == (int)ME_DBL_OK && comp_uid != 0u) {
        g_me.composite_uid      = comp_uid;
        g_me.composite_media_id = media_id;
        me_dbl_banner_show_done(me_now_ms());
    } else {
        me_dbl_banner_show_error((rc != (int)ME_DBL_OK) ? rc : (int)ME_DBL_ERR_INTERNAL, me_now_ms());
    }
}

static void me_handle_recover_ghost_on(uint32_t cap_gen) {
    if (me_session_cancelled(cap_gen)) {
        if (__atomic_load_n(&g_me.mode, __ATOMIC_ACQUIRE) == (uint32_t)ME_DBL_MODE_OFF ||
            __atomic_load_n(&g_me.shot1_uid, __ATOMIC_ACQUIRE) == 0u) {
            me_unlink_vfs(ME_DBL_GHOST_ON_PATH);
        }
        return;
    }
    if (me_dbl_is_cont_burst_mode()) {
        __atomic_store_n(&g_me.burst_suppressed, 1u, __ATOMIC_RELEASE);
        me_clear_shot1_worker();
        return;
    }
    /* [H12] Never recover Shot #1 ghost if still format is non-JPEG (RAW-only/HEIF) or BULB Timer is active! */
    if (!me_dbl_is_still_format_jpeg_capable() || blbt_is_enabled()) {
        me_clear_shot1_worker();
        return;
    }
    if (me_dbl_refresh_kill_switch()) return;

    uint32_t fnum = 0u, mid = 0u, fno = 0u, uid = 0u;
    char path[ME_DBL_PATH_MAX];
    if (!me_load_ghost_on_file(&fnum, &mid, &fno, &uid, path, sizeof(path))) {
        me_unlink_vfs(ME_DBL_GHOST_ON_PATH);
        return;
    }
    /* Verify Shot #1 still exists in SIDB & on card, and no newer JPG already exists */
    char cur_path[ME_DBL_PATH_MAX];
    if (!me_select_jpg_path(mid, uid, cur_path, sizeof(cur_path)) || !me_streq(cur_path, path)) {
        me_unlink_vfs(ME_DBL_GHOST_ON_PATH);
        return;
    }
    me_dcf_info_t dcf;
    if (me_parse_dcf_path(path, &dcf) && dcf.file_num < 9999u) {
        char next_base[32], next_path[ME_DBL_PATH_MAX];
        me_format_dcf_name(&dcf, dcf.file_num + 1u, ".JPG", next_base, sizeof(next_base));
        me_join_path(dcf.dir_prefix, next_base, next_path, sizeof(next_path));
        if (me_fsys_exists(next_path)) {
            /* Another photo was already taken after Shot #1 — clear stale recovery */
            me_unlink_vfs(ME_DBL_GHOST_ON_PATH);
            return;
        }
    }
    if (me_session_cancelled(cap_gen)) {
        if (__atomic_load_n(&g_me.mode, __ATOMIC_ACQUIRE) == (uint32_t)ME_DBL_MODE_OFF ||
            __atomic_load_n(&g_me.shot1_uid, __ATOMIC_ACQUIRE) == 0u) {
            me_unlink_vfs(ME_DBL_GHOST_ON_PATH);
        }
        return;
    }
    __atomic_store_n(&g_me.shot1_media_id, mid, __ATOMIC_RELEASE);
    __atomic_store_n(&g_me.shot1_uid,      uid, __ATOMIC_RELEASE);
    g_me.shot1_folder   = fno;
    g_me.shot1_file_num = fnum;
    g_me.shot1_gen      = cap_gen;
    me_strlcpy(g_me.shot1_path, path, sizeof(g_me.shot1_path));
    __atomic_store_n(&g_me.sm_state, (uint32_t)ME_DBL_SM_SHOT1_GHOST, __ATOMIC_RELEASE);
    int rc = me_run_render_ghost(path);
    __atomic_store_n(&g_me.last_error, rc, __ATOMIC_RELEASE);
    if (me_session_cancelled(cap_gen)) {
        me_disarm_worker(1);
        return;
    }
    me_dbl_ghost_set_armed(1u);
}

static void me_handle_disarm_evt(uint32_t disarm_gen) {
    if (__atomic_load_n(&g_me.mode, __ATOMIC_ACQUIRE) == (uint32_t)ME_DBL_MODE_OFF) {
        me_disarm_worker(1);
        return;
    }
    /* User toggled back ON or disarmed Shot #1 on inhibit: tear down ONLY stale
     * pre-disarm Shot #1 / ghost (shot1_gen < disarm_gen), NEVER wiping a newer
     * Shot #1' whose shot1_gen >= disarm_gen (post-increment disarm_gen strictly
     * exceeds every pre-disarm shot1_gen, including initial/RECOVER_ON 0). */
    if ((int32_t)(g_me.shot1_gen - disarm_gen) < 0) {
        me_disarm_worker(0);
    }
}

__attribute__((visibility("default")))
int me_dbl_worker_process_one(void) {
    /* [H14] Dekker SEQ_CST handshake with me_dbl_quiesce_for_power_off():
     * never start a new PrFILE2 / sidb::Flush / RPC job while Warm Suspend is active! */
    if (__atomic_load_n(&g_me.suspending, __ATOMIC_SEQ_CST) != 0u)
        return 0;
    __atomic_store_n(&g_me.worker_busy, 1u, __ATOMIC_SEQ_CST);
    if (__atomic_load_n(&g_me.suspending, __ATOMIC_SEQ_CST) != 0u) {
        __atomic_store_n(&g_me.worker_busy, 0u, __ATOMIC_SEQ_CST);
        return 0;
    }
    if (me_dbl_cfg_is_dirty()) {
        me_dbl_persist_try_sync(0u);
    }
    if (__atomic_exchange_n(&g_me.disarm_pending, 0u, __ATOMIC_ACQ_REL) != 0u) {
        me_handle_disarm_evt(__atomic_load_n(&g_me.disarm_gen, __ATOMIC_ACQUIRE));
        __atomic_store_n(&g_me.worker_busy, 0u, __ATOMIC_SEQ_CST);
        return 1;
    }
    me_work_item_t it;
    if (!me_ring_pop(&it)) {
        __atomic_store_n(&g_me.worker_busy, 0u, __ATOMIC_SEQ_CST);
        return 0;
    }
    switch (it.kind) {
    case ME_EVT_STILL_WRITE:
        me_handle_still_write(it.media_id, it.uid1, it.mode);
        break;
    case ME_EVT_MANUAL_BLEND:
        me_handle_manual_blend(it.media_id, it.uid1, it.uid2, it.mode);
        break;
    case ME_EVT_RECOVER_ON:
        me_handle_recover_ghost_on(it.mode);
        break;
    case ME_EVT_DISARM:
        me_handle_disarm_evt(it.uid1);
        break;
    default:
        break;
    }
    __atomic_store_n(&g_me.worker_busy, 0u, __ATOMIC_SEQ_CST);
    return 1;
}

static void *me_dbl_worker_main(void *arg) {
    (void)arg;
    /* Pin strictly to CPUs 0..2 (never touch RT-shielded CPU 3!) and nice +10 */
    uint64_t cpu_mask = 0x7ULL;
    (void)me_sys3(ME_NR_SCHED_SETAFFINITY, 0L, (long)sizeof(cpu_mask), (long)&cpu_mask);
    (void)me_sys3(ME_NR_SETPRIORITY, 0L, 0L, 10L);

    for (;;) {
        uint32_t seen = __atomic_load_n(&g_me.wake_seq, __ATOMIC_ACQUIRE);
        if (me_dbl_worker_process_one())
            continue;
        uint32_t rem_ms = me_dbl_banner_check_timeout_ms(me_now_ms());
        if (me_dbl_cfg_is_dirty() &&
            (rem_ms == 0u || rem_ms > 1000u)) {
            rem_ms = 1000u;
        }
        if (rem_ms > 0u) {
            struct {
                int64_t tv_sec;
                int64_t tv_nsec;
            } fts;
            fts.tv_sec  = (int64_t)(rem_ms / 1000u);
            fts.tv_nsec = (int64_t)(rem_ms % 1000u) * 1000000LL;
            (void)me_sys6(ME_NR_FUTEX, (long)&g_me.wake_seq, ME_FUTEX_WAIT_PRIVATE,
                          (long)seen, (long)&fts, 0L, 0L);
        } else {
            /* 0 Hz idle sleep until next capture/manual/menu event */
            (void)me_sys6(ME_NR_FUTEX, (long)&g_me.wake_seq, ME_FUTEX_WAIT_PRIVATE,
                          (long)seen, 0L, 0L, 0L);
        }
    }
    return NULL;
}

/* =========================================================================
 * 11. Event Callback: `libmpr.so::_ZN3mpr28gp_evtStillWriteFinishedFuncE`
 * ========================================================================= */
static void me_dbl_still_write_finished_impl(void *param) {
    uint32_t media_id = 0u, uid = 0u, err = 1u;
    if (param) {
        const uint8_t *p = (const uint8_t *)param;
        media_id = *(const uint32_t *)(p + 0x08u);
        uid      = *(const uint32_t *)(p + 0x0cu);
        err      = *(const uint32_t *)(p + 0x54u);
    }
    still_write_cb_fn orig = g_me.orig_still_write_cb;
    if (orig) orig(param);

    if (err != 0u || uid == 0u) return;
    if (media_id != ME_MEDIA_SLOT1 && media_id != ME_MEDIA_SLOT2) return;
    uint32_t cap_gen = __atomic_load_n(&g_me.session_gen, __ATOMIC_ACQUIRE);
    if (__atomic_load_n(&g_me.mode, __ATOMIC_ACQUIRE) == (uint32_t)ME_DBL_MODE_OFF) return;

    /* Continuous Burst runtime guard: ignore ALL burst shots (0 STILL_WRITE queued,
     * 0 daemon IPC) and cleanly discard any armed Shot #1 so stale base frame never
     * blends later after returning to Single Shooting. */
    if (me_dbl_is_cont_burst_mode()) {
        me_suppress_for_burst_async();
        return;
    }
    __atomic_store_n(&g_me.burst_suppressed, 0u, __ATOMIC_RELEASE);
    /* [H12] Non-JPEG format or Bulb Timer guard: discard armed Shot #1 & skip queueing. */
    if (!me_dbl_is_still_format_jpeg_capable() || blbt_is_enabled()) {
        me_clear_shot1_async();
        return;
    }

    /* Instant lock-free ghost hide as soon as Shot #2 lands!
     * Strictly ZERO Fsys_* / PrFILE2 / blocking calls on Sony's MPR callback thread;
     * full Simult/Sort slot filtering runs safely in me_handle_still_write() on worker. */
    if (__atomic_load_n(&g_me.sm_state, __ATOMIC_ACQUIRE) == (uint32_t)ME_DBL_SM_SHOT1_GHOST) {
        const volatile uint32_t *rm_p = me_stock_rec_media_get();
        uint32_t rec_media = rm_p ? *rm_p : 0u;
        uint32_t s1_mid = __atomic_load_n(&g_me.shot1_media_id, __ATOMIC_ACQUIRE);
        uint32_t s1_uid = __atomic_load_n(&g_me.shot1_uid, __ATOMIC_ACQUIRE);
        if ((rec_media != 2u || media_id == s1_mid) &&
            (uid != s1_uid || media_id != s1_mid)) {
            me_dbl_ghost_request_hide();
        }
    }
    me_ring_push((uint32_t)ME_EVT_STILL_WRITE, media_id, uid, 0u, cap_gen);
}

/* =========================================================================
 * 12. Native MenuDB Callbacks (MID 499 / 0x1f3) & Inhibit Caution Chain
 * ========================================================================= */
__attribute__((visibility("default")))
int me_dbl_menu_01f3_disabled(void) {
    me_ensure_cfg_loaded();
    /* Gray out in Main Menu & Still Fn Menu whenever inhibited (RAW-only, HEIF,
     * Continuous/Burst Drive Mode, Bulb Timer, Movie/S&Q), even when mode != OFF! */
    return (me_dbl_disabled_reason() != ME_DBL_CAUTION_NONE) ? 1 : 0;
}

__attribute__((visibility("default")))
uint32_t me_dbl_menu_01f3_get(void) {
    me_ensure_cfg_loaded();
    uint32_t m = __atomic_load_n(&g_me.mode, __ATOMIC_ACQUIRE);
    return (m < (uint32_t)ME_DBL_MODE_COUNT) ? m : 0u;
}

__attribute__((visibility("default")))
void me_dbl_menu_01f3_set(uint32_t raw) {
    me_ensure_cfg_loaded();
    if (raw >= (uint32_t)ME_DBL_MODE_COUNT) return;
    if (raw != (uint32_t)ME_DBL_MODE_OFF &&
        me_dbl_disabled_reason() != ME_DBL_CAUTION_NONE)
        return;

    uint32_t sgen = __atomic_add_fetch(&g_me.session_gen, 1u, __ATOMIC_ACQ_REL);
    uint32_t prev = __atomic_exchange_n(&g_me.mode, raw, __ATOMIC_ACQ_REL);
    __atomic_add_fetch(&g_me.cfg_gen, 1u, __ATOMIC_SEQ_CST);
    me_dbl_persist_try_sync(0u);
    uint32_t killed = me_dbl_refresh_kill_switch();

    if (raw == (uint32_t)ME_DBL_MODE_OFF) {
        __atomic_store_n(&g_me.sm_state, (uint32_t)ME_DBL_SM_IDLE, __ATOMIC_RELEASE);
        me_dbl_ghost_set_armed(0u);
        me_dbl_ghost_request_hide();
        if (__atomic_load_n(&g_me.worker_started, __ATOMIC_ACQUIRE)) {
            if (!me_ring_push((uint32_t)ME_EVT_DISARM, 0u, sgen, 0u, 0u)) {
                me_set_disarm_pending(sgen);
            }
        } else {
            me_disarm_worker(1);
        }
    } else {
        blbt_force_disable_for_me_dbl();
        me_ensure_swf_hook_installed();
        me_ensure_worker_started();
        if (prev == (uint32_t)ME_DBL_MODE_OFF ||
            __atomic_load_n(&g_me.sm_state, __ATOMIC_ACQUIRE) == (uint32_t)ME_DBL_SM_IDLE) {
            __atomic_store_n(&g_me.sm_state, (uint32_t)ME_DBL_SM_ARMED, __ATOMIC_RELEASE);
        }
        me_dbl_ghost_set_armed(killed ? 0u : 1u);
    }
    if (me_dbl_cfg_is_dirty() &&
        __atomic_load_n(&g_me.worker_started, __ATOMIC_ACQUIRE) != 0u) {
        me_wake_worker();
    }
}

__attribute__((visibility("default")))
uint32_t me_dbl_is_item_disabled_direct_hook(void *menu_db, uint32_t pub_id) {
    if (pub_id == ME_DBL_MENU_PUB_ID) {
        return (uint32_t)me_dbl_menu_01f3_disabled();
    }
    return prev_me_is_item_disabled_direct(menu_db, pub_id);
}

__attribute__((visibility("default")))
int me_dbl_check_leaf_disabled_caution(const void *leaf) {
    if (!leaf) {
        __atomic_store_n(&g_me.caution_active, ME_DBL_CAUTION_NONE, __ATOMIC_RELEASE);
        return 0;
    }
    if (leaf == (const void *)&me_dbl_menu_01f3_leaf_va) {
        me_ensure_cfg_loaded();
        uint32_t reason = me_dbl_disabled_reason();
        if (reason != ME_DBL_CAUTION_NONE) {
            return s1c_trigger_inhibit_caution(&g_me.caution_active, reason);
        }
        __atomic_store_n(&g_me.caution_active, ME_DBL_CAUTION_NONE, __ATOMIC_RELEASE);
        return 0;
    }
    __atomic_store_n(&g_me.caution_active, ME_DBL_CAUTION_NONE, __ATOMIC_RELEASE);
    return 0;
}

__attribute__((visibility("default")))
void me_dbl_inhibit_caution_get_data_hook(void *mgr, void *arg1, void *out_buf) {
    prev_me_inhibit_caution_get_data(mgr, arg1, out_buf);
    uint32_t reason = __atomic_load_n(&g_me.caution_active, __ATOMIC_ACQUIRE);
    if (reason == ME_DBL_CAUTION_NONE || !mgr || !out_buf)
        return;
    uint16_t cur = *(const uint16_t *)((const uint8_t *)mgr + 0x18u);
    if (cur == (uint16_t)ME_DBL_INHIBIT_CAUTION_ID) {
        if (reason == ME_DBL_CAUTION_BULB_TIMER) {
            *(const uint32_t **)out_buf = me_dbl_caution_sids_blbt;
        } else if (reason == ME_DBL_CAUTION_CONT_BURST) {
            *(const uint32_t **)out_buf = me_dbl_caution_sids_burst;
        } else {
            *(const uint32_t **)out_buf = me_dbl_caution_sids_jpg;
        }
    } else {
        __atomic_store_n(&g_me.caution_active, ME_DBL_CAUTION_NONE, __ATOMIC_RELEASE);
    }
}

__attribute__((visibility("default")))
void me_dbl_inhibit_caution_clear_hook(void *mgr, uint32_t id) {
    if ((uint16_t)id == (uint16_t)ME_DBL_INHIBIT_CAUTION_ID) {
        __atomic_store_n(&g_me.caution_active, ME_DBL_CAUTION_NONE, __ATOMIC_RELEASE);
    }
    prev_me_inhibit_caution_clear(mgr, id);
}

/* =========================================================================
 * 13. Chained Lifecycle, Input (Long-Press Trash) & Playback Hooks
 * ========================================================================= */
/* [H13] Scan slots[3] -> slots[0] and return the HIGHEST non-zero overlay SID
 * (matching me_dbl_ghost.c) so Delete Confirm / Caution / Fn overlays over Playback
 * (slots[0]=0x0f5, slots[1..3]=overlay) are NEVER intercepted by long-press Trash! */
static uint32_t me_ap_screen_mgr_top_sid(const void *screen_mgr) {
    if (!screen_mgr) return 0x4cfu;
    const uintptr_t *slots = (const uintptr_t *)((const uint8_t *)screen_mgr + 0x398u);
    const uint32_t  *ids   = (const uint32_t  *)((const uint8_t *)screen_mgr + 0x3b8u);
    for (int i = 3; i >= 0; i--) {
        if (slots[i] != 0u) return ids[i];
    }
    return 0x4cfu;
}

__attribute__((visibility("default")))
int32_t me_dbl_ap_draw_fb_hook(void *gfxeng) {
    me_dbl_banner_set_gfxeng(gfxeng);
    if (__atomic_load_n(&g_me.cfg_loaded, __ATOMIC_ACQUIRE) != ME_CFG_READY) {
        me_ensure_cfg_loaded();
    }
    if (me_dbl_cfg_is_dirty()) {
        uint64_t now = me_now_ms();
        if (now >= __atomic_load_n(&g_me.cfg_retry_after_ms, __ATOMIC_ACQUIRE)) {
            __atomic_store_n(&g_me.cfg_retry_after_ms, now + 1000ULL, __ATOMIC_RELEASE);
            me_dbl_persist_try_sync(0u);
        }
    }
    uint32_t mode = __atomic_load_n(&g_me.mode, __ATOMIC_ACQUIRE);
    uint32_t bstate = me_dbl_banner_get_state();
    if (mode != (uint32_t)ME_DBL_MODE_OFF) {
        if (!__atomic_load_n(&g_me.swf_hook_installed, __ATOMIC_ACQUIRE)) {
            me_ensure_swf_hook_installed();
        }
        if (me_dbl_is_cont_burst_mode()) {
            me_suppress_for_burst_async();
        } else {
            if (__atomic_load_n(&g_me.burst_suppressed, __ATOMIC_ACQUIRE) != 0u) {
                __atomic_store_n(&g_me.burst_suppressed, 0u, __ATOMIC_RELEASE);
            }
            /* [H12] Clear armed Shot #1 & hide Ghost immediately when RAW-only / HEIF / Bulb Timer active */
            if (!me_dbl_is_still_format_jpeg_capable() || blbt_is_enabled()) {
                me_clear_shot1_async();
            }
        }
        (void)me_dbl_banner_ensure_registered();
    } else if (bstate != (uint32_t)ME_DBL_BANNER_IDLE) {
        (void)me_dbl_banner_ensure_registered();
    }
    if (bstate == (uint32_t)ME_DBL_BANNER_DONE || bstate == (uint32_t)ME_DBL_BANNER_ERROR) {
        (void)me_dbl_banner_check_timeout_ms(me_now_ms());
    }
    return me_dbl_draw_fb_hook(gfxeng);
}

__attribute__((visibility("default")))
int me_dbl_read_still_image_hook(const void *in_param) {
    if (in_param) {
        me_resolve_dyn_apis();
        const uint8_t *p = (const uint8_t *)in_param;
        const void *set_ptr = *(const void * const *)(p + 0x18u);
        uint32_t idx        = *(const uint32_t *)(p + 0x20u);
        if (set_ptr && g_me.fn_sidb_set_at) {
            uint32_t cur_uid = g_me.fn_sidb_set_at(set_ptr, idx);
            uint32_t mid = 0u;
            if (cur_uid != 0u && me_plt_sidb_get_media_id(cur_uid, &mid) == 0 &&
                (mid == ME_MEDIA_SLOT1 || mid == ME_MEDIA_SLOT2)) {
                uint32_t prev_uid = (idx > 0u) ? g_me.fn_sidb_set_at(set_ptr, idx - 1u) : 0u;
                __atomic_store_n(&g_me.pb_media_id, mid, __ATOMIC_RELEASE);
                __atomic_store_n(&g_me.pb_cur_uid,  cur_uid, __ATOMIC_RELEASE);
                __atomic_store_n(&g_me.pb_prev_uid, prev_uid, __ATOMIC_RELEASE);
            }
        }
    }
    return me_plt_mpr_read_still_image(in_param);
}

__attribute__((visibility("default")))
uint32_t me_dbl_dispatch_event_hook(void *screen_mgr, void *ev, uint32_t w2, uint32_t w3) {
    if (screen_mgr) me_dbl_ghost_set_screen_mgr(screen_mgr);
    if (!ev || main_dcal_ui_is_open()) {
        g_me.del_held = 0u;
        g_me.del_triggered = 0u;
        return main_dcal_ui_dispatch_event(screen_mgr, ev, w2, w3);
    }

    uint32_t sys_mode = me_stock_system_mode_val;
    if (sys_mode != 4u || !screen_mgr || me_ap_screen_mgr_top_sid(screen_mgr) != 0x0f5u) {
        /* Outside single-image Still Playback (scr0201_0001): never intercept Menu ? Help,
         * Playback Index, Delete Confirm dialog, or Fn menu — forward 100% stock! */
        g_me.del_held = 0u;
        g_me.del_triggered = 0u;
        return main_dcal_ui_dispatch_event(screen_mgr, ev, w2, w3);
    }

    uint32_t ev_type = *(const uint32_t *)((const uint8_t *)ev + 0u);
    uint32_t ev_id   = *(const uint32_t *)((const uint8_t *)ev + 8u);
    if (ev_type == 0u) {
        if (ev_id == ME_EV_DELETE_ON) {
            /* Hold press-down cleanly to distinguish short delete (<900ms) vs long-press blend (>=900ms) */
            g_me.del_held = 1u;
            g_me.del_triggered = 0u;
            g_me.del_down_ms = me_now_ms();
            me_memcpy(g_me.del_replay_ev, ev, sizeof(g_me.del_replay_ev));
            return w2;
        }
        if (ev_id == ME_EV_DELETE_REP && g_me.del_held) {
            if (!g_me.del_triggered && (me_now_ms() - g_me.del_down_ms) >= (uint64_t)ME_LONG_PRESS_MS) {
                g_me.del_triggered = 1u;
                me_ensure_cfg_loaded();
                uint32_t m = __atomic_load_n(&g_me.mode, __ATOMIC_ACQUIRE);
                if (m < (uint32_t)ME_DBL_MODE_AVERAGE || m > (uint32_t)ME_DBL_MODE_ADDITIVE)
                    m = (uint32_t)ME_DBL_MODE_AVERAGE;
                uint32_t mid  = __atomic_load_n(&g_me.pb_media_id, __ATOMIC_ACQUIRE);
                uint32_t cur  = __atomic_load_n(&g_me.pb_cur_uid,  __ATOMIC_ACQUIRE);
                uint32_t prev = __atomic_load_n(&g_me.pb_prev_uid, __ATOMIC_ACQUIRE);
                if (mid != 0u && cur != 0u) {
                    me_ensure_worker_started();
                    if (!__atomic_load_n(&g_me.worker_started, __ATOMIC_ACQUIRE)) {
                        me_dbl_banner_show_error((int32_t)ME_DBL_ERR_INTERNAL, me_now_ms());
                    } else {
                        /* Show SYNTHESIZING strictly before enqueue so a fast worker cannot
                         * report DONE/ERROR before UI thread sets SYNTHESIZING. */
                        me_dbl_banner_show_synthesizing();
                        if (me_ring_push((uint32_t)ME_EVT_MANUAL_BLEND, mid, prev, cur, m)) {
                            __atomic_add_fetch(&g_me.manual_trigger_count, 1u, __ATOMIC_RELAXED);
                        } else {
                            me_dbl_banner_show_error((int32_t)ME_DBL_ERR_INTERNAL, me_now_ms());
                        }
                    }
                }
            }
            return w2;
        }
        if (ev_id == ME_EV_DELETE_OFF && g_me.del_held) {
            uint32_t was_trig = g_me.del_triggered;
            g_me.del_held = 0u;
            g_me.del_triggered = 0u;
            if (was_trig) {
                /* Long-press handled: suppress normal Sony Delete dialog completely */
                return w2;
            }
            /* Short press (<900ms): replay original EV_DELETE_ON then forward EV_DELETE_OFF */
            (void)main_dcal_ui_dispatch_event(screen_mgr, g_me.del_replay_ev, w2, w3);
            return main_dcal_ui_dispatch_event(screen_mgr, ev, w2, w3);
        }
    }
    return main_dcal_ui_dispatch_event(screen_mgr, ev, w2, w3);
}

__attribute__((visibility("default")))
uint32_t me_dbl_dispatch_event_sys_hook(void *screen_mgr, void *ev, uint32_t w2, uint32_t w3) {
    if (screen_mgr) me_dbl_ghost_set_screen_mgr(screen_mgr);
    return main_dcal_ui_dispatch_event_sys(screen_mgr, ev, w2, w3);
}

__attribute__((visibility("default")))
int me_dbl_mpr_pb_start_hook(const void *param) {
    me_dbl_ghost_on_pb_start();
    return main_mpr_pb_start(param);
}

__attribute__((visibility("default")))
int me_dbl_mpr_pb_stop_hook(const void *param) {
    me_dbl_ghost_on_pb_stop();
    return me_plt_mpr_pb_stop(param);
}

/* [H14] Bounded Warm-Suspend quiesce (up to 4000 ms) waiting for any in-flight
 * me_dbl_worker_main blend / PrFILE2 write / sidb::Flush to finish cleanly before USB-SSD
 * teardown or STR. Idempotent: invoked both by usb_power_off_run_hook and me_dbl_power_off_run_hook. */
__attribute__((visibility("default")))
void me_dbl_quiesce_for_power_off(void) {
    __atomic_store_n(&g_me.suspending, 1u, __ATOMIC_SEQ_CST);
    for (uint32_t waited = 0u; waited < 400u; waited++) {
        if (__atomic_load_n(&g_me.worker_busy, __ATOMIC_SEQ_CST) == 0u)
            break;
        me_sleep_ms(10u);
    }
    raw_thumb_quiesce_for_power_off();
    sa07_af_quiesce_for_power_off();
}

static void me_dbl_resume_from_power_off(void) {
    __atomic_store_n(&g_me.suspending, 0u, __ATOMIC_SEQ_CST);
    if (__atomic_load_n(&g_me.ring_head, __ATOMIC_ACQUIRE) !=
        __atomic_load_n(&g_me.ring_tail, __ATOMIC_ACQUIRE) ||
        __atomic_load_n(&g_me.disarm_pending, __ATOMIC_ACQUIRE) != 0u ||
        me_dbl_cfg_is_dirty()) {
        me_wake_worker();
    }
    raw_thumb_resume_from_power_off();
}

__attribute__((visibility("default")))
void me_dbl_power_off_run_hook(void *seq) {
    me_dbl_quiesce_for_power_off();
    if (me_dbl_cfg_is_dirty()) {
        me_dbl_persist_try_sync(1u);
    }
    me_dbl_banner_clear();
    if (__atomic_load_n(&g_me.mode, __ATOMIC_ACQUIRE) != (uint32_t)ME_DBL_MODE_OFF) {
        me_dbl_ghost_on_suspend();
    }
    prev_me_power_off_run(seq);
}

__attribute__((visibility("default")))
void me_dbl_power_on_run_hook(void *seq) {
    prev_me_power_on_run(seq);
    me_dbl_ghost_on_resume();
    me_dbl_resume_from_power_off();
    if (__atomic_load_n(&g_me.mode, __ATOMIC_ACQUIRE) != (uint32_t)ME_DBL_MODE_OFF) {
        me_ensure_swf_hook_installed();
    }
}

__attribute__((visibility("default")))
void me_dbl_power_off_cancel_run_hook(void *seq) {
    prev_me_power_off_cancel_run(seq);
    me_dbl_ghost_on_resume();
    me_dbl_resume_from_power_off();
}

/* =========================================================================
 * 14. Diagnostic Getters
 * ========================================================================= */
__attribute__((visibility("default")))
uint32_t me_dbl_ap_get_mode(void) {
    return __atomic_load_n(&g_me.mode, __ATOMIC_ACQUIRE);
}

__attribute__((visibility("default")))
uint32_t me_dbl_ap_get_sm_state(void) {
    return __atomic_load_n(&g_me.sm_state, __ATOMIC_ACQUIRE);
}

__attribute__((visibility("default")))
uint32_t me_dbl_ap_get_last_composite_uid(void) {
    return g_me.composite_uid;
}

__attribute__((visibility("default")))
int32_t me_dbl_ap_get_last_error(void) {
    return __atomic_load_n(&g_me.last_error, __ATOMIC_ACQUIRE);
}

__attribute__((visibility("default")))
uint32_t me_dbl_ap_get_manual_trigger_count(void) {
    return __atomic_load_n(&g_me.manual_trigger_count, __ATOMIC_ACQUIRE);
}

__attribute__((visibility("default")))
uint32_t me_dbl_ap_get_blend_success_count(void) {
    return __atomic_load_n(&g_me.blend_success_count, __ATOMIC_ACQUIRE);
}

__attribute__((visibility("default")))
uint32_t me_dbl_ap_get_ghost_success_count(void) {
    return __atomic_load_n(&g_me.ghost_success_count, __ATOMIC_ACQUIRE);
}

__attribute__((visibility("default")))
uint32_t me_dbl_ap_is_burst_suppressed(void) {
    return __atomic_load_n(&g_me.burst_suppressed, __ATOMIC_ACQUIRE);
}

/* =========================================================================
 * 15. Thin PIC AArch64 Assembly Trampolines (x20 / x1 register conventions)
 * ========================================================================= */
__asm__(
    ".section .text.me_dbl_menu_commit_bypass,\"ax\",%progbits\n"
    ".balign 4\n"
    ".global me_dbl_menu_commit_bypass\n"
    ".type me_dbl_menu_commit_bypass, %function\n"
    "me_dbl_menu_commit_bypass:\n"
    "  adrp x16, me_dbl_menu_01f3_leaf_va\n"
    "  add  x16, x16, :lo12:me_dbl_menu_01f3_leaf_va\n"
    "  cmp  x20, x16\n"
    "  b.eq 1f\n"
    "  b    prev_me_menu_commit_bypass\n"
    "1:\n"
    "  b    me_dbl_menu_commit_skip_ret\n"
    ".size me_dbl_menu_commit_bypass, .-me_dbl_menu_commit_bypass\n"

    ".section .text.me_dbl_leaf_disabled_caution_hook,\"ax\",%progbits\n"
    ".balign 4\n"
    ".global me_dbl_leaf_disabled_caution_hook\n"
    ".type me_dbl_leaf_disabled_caution_hook, %function\n"
    "me_dbl_leaf_disabled_caution_hook:\n"
    "  stp  x1, x30, [sp, #-16]!\n"
    "  mov  x0, x1\n"
    "  bl   me_dbl_check_leaf_disabled_caution\n"
    "  ldp  x1, x30, [sp], #16\n"
    "  cbnz w0, 1f\n"
    "  b    prev_me_leaf_disabled_caution\n"
    "1:\n"
    "  b    stock_leaf_caution_epilogue\n"
    ".size me_dbl_leaf_disabled_caution_hook, .-me_dbl_leaf_disabled_caution_hook\n"
);
