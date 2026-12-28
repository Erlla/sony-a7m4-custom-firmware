/*
 * lenswb_ap.c — Freestanding AArch64 AP Manager for 副厂矫正 (3rd-Party Lens WB)
 * on Sony ILCE-7M4 (6.02, Stage 1C PH[28] RX / PH[29] RW).
 *
 * Strict constraints:
 *   - Compiled via build_stage1c.py COMPILE_FLAGS (-target aarch64-freestanding-none
 *     -mno-outline-atomics -mstrict-align -fpie -Os -ffreestanding -fno-builtin
 *     -fno-stack-protector); ARMv8.0 Cortex-A53 userspace-safe code (no LSE atomics).
 *   - 0 .data, 0 relocs, 0 ARMv8.1 LSE atomics, 0 libc dependencies.
 *   - 100% compatible with Hearts-Ace LensWB-Studio.html & LENSWB.BIN (LWBC v1).
 */
#include "lenswb_ap.h"
#include <stddef.h>
#include <stdint.h>

/* =========================================================================
 * 1. External Bindings (resolved PC-relatively via build_stage1c.py; 0 GOT)
 * ========================================================================= */
#pragma GCC visibility push(hidden)

/* Native SD FSYS PLTs (proven in ap_dcal_bridge.c & me_dbl_ap.c) */
extern int32_t  me_plt_fsys_get_drive_letter(const char *dev_path);                   /* 0x01715450 */
extern int32_t  me_plt_fsys_open(const char *path, void **out_handle, uint32_t mode); /* 0x01716260 */
extern int32_t  me_plt_fsys_read(void *handle, void *buf, uint32_t len);              /* 0x01715ae0 */
extern int32_t  me_plt_fsys_close(void *handle);                                      /* 0x01717a60 */

/* Native OSAL PLTs */
extern int      ap_plt_osal_alloc(uint32_t qid, void **out, uint32_t size, uint32_t flags); /* 0x01718130 */
extern int      ap_plt_osal_send(uint32_t qid, void *msg);                            /* 0x017169c0 */
extern int      ap_plt_osal_free(uint32_t qid, void *msg);                            /* 0x01718450 */
extern void     ap_plt_osal_set_src(void *msg, uint32_t src);                         /* 0x017153f0 */
extern int      lwb_plt_osal_msg_size(void *msg);                                     /* 0x017165f0 */

/* Native Caution / MenuDB / Repaint helpers */
extern void     native_inhibit_caution_set(void *mgr, const uint16_t *cid);           /* 0x019225e4 */
extern void     stock_inhibit_caution_clear(void *mgr, uint32_t id);                  /* 0x01922274 */
extern void    *native_caution_mgr_ptr;                                               /* 0x075aabb8 */
extern uint32_t stock_get_menu_help_text(void *menu_db, uint32_t pub_id);             /* 0x01c0e0bc */
extern void     lwb_native_menu_state_refresh_item(void *ctrl, uint32_t pub_id);      /* 0x01c1ec5c */
extern const volatile uint32_t *lwb_native_get_active_submenu_pub_id(void);           /* 0x02915f1c */
extern void     lwb_native_scr1004_repaint(void *ctrl, void *ev_ctx);                 /* 0x0221d418 */
extern int      lwb_stock_scr1004_vt10(void *ctrl, void *ev_ctx, uint32_t ev_id);     /* 0x019d7998 */
extern int      lwb_stock_scr1003_vt10(void *ctrl, void *ev_ctx, uint32_t ev_id);     /* 0x019d7310 */

/* Static anchors & Stage 1C chains */
extern uint8_t  lwb_menu_00a9_leaf_va;                                                /* 0x0597f270 */
extern uint32_t prev_lenswb_is_item_disabled_direct(void *menu_db, uint32_t pub_id);  /* 0x01c0e334 */
extern void     prev_lenswb_inhibit_caution_get_data(void *mgr, void *arg1, void *out_buf);
extern void     prev_lenswb_inhibit_caution_clear(void *mgr, uint32_t id);
extern void     prev_lenswb_power_off_run(void *self);                                /* -> blbt_power_off_run_hook */
extern void     prev_lenswb_power_on_run(void *self);                                 /* -> blbt_power_on_run_hook */
extern void     prev_lenswb_power_off_cancel_run(void *self);                         /* -> blbt_power_off_cancel_run_hook */
extern void     blbt_tick_poll(void);                                                 /* Bulb Timer tick */
extern void     ltc_tick_poll(void);                                                  /* LTC sync tick */
#ifdef STAGE1C_DREC_4KFF
extern void     drec_4kff_tick(void);                                                 /* Direct REC 4KFF tick */
extern void     drec_4kff_cancel(void);                                               /* Direct REC 4KFF cancel */
#endif

#pragma GCC visibility pop

/* =========================================================================
 * 2. Direct Linux AArch64 Syscalls & Freestanding Utilities
 * ========================================================================= */
#define LWB_NR_UNLINKAT       35L
#define LWB_NR_RENAMEAT       38L
#define LWB_NR_OPENAT         56L
#define LWB_NR_CLOSE          57L
#define LWB_NR_READ           63L
#define LWB_NR_WRITE          64L
#define LWB_NR_FSYNC          82L
#define LWB_NR_CLOCK_GETTIME  113L

#define LWB_AT_FDCWD          (-100L)
#define LWB_O_RDONLY          0L
#define LWB_O_WRONLY          1L
#define LWB_O_CREAT           0100L
#define LWB_O_TRUNC           01000L
#define LWB_O_CLOEXEC         02000000L
#define LWB_CLOCK_MONOTONIC   1L

#define LWB_SD_CHECK_INTERVAL_MS 500u  /* Pure-RAM Fsys_GetDriveLetter edge check cadence */
#define LWB_SD_RETRY_INTERVAL_MS 500u  /* Bounded retry spacing on transient Fsys_Open error */
#define LWB_SD_MAX_RETRIES       4u    /* Bounded per-slot retries per mount / Warm Resume */
#define LWB_POLL_INTERVAL_MS     1000u /* 1 s periodic QUERY_LENS(force=0) when table loaded */

#define LWB_BOOT_UNINIT       0u
#define LWB_BOOT_DONE         2u

#define LWB_SD_RES_OPEN_FAIL  0
#define LWB_SD_RES_INVALID    1
#define LWB_SD_RES_IMPORTED   2

#define LWB_CAUTION_NONE      0u
#define LWB_CAUTION_NO_FILE   1u
#define LWB_CAUTION_NO_INFO   2u
#define LWB_CAUTION_NO_MATCH  3u

/* Pure uint32_t caution table (ZERO pointers -> 0 relocs under -fpie!) */
static const uint32_t lwb_caution_sids[3][4] = {
    { LWB_SID_HELP_NO_FILE,  LWB_SID_EMPTY, LWB_SID_EMPTY, LWB_SID_EMPTY }, /* reason 1 */
    { LWB_SID_HELP_NO_INFO,  LWB_SID_EMPTY, LWB_SID_EMPTY, LWB_SID_EMPTY }, /* reason 2 */
    { LWB_SID_HELP_NO_MATCH, LWB_SID_EMPTY, LWB_SID_EMPTY, LWB_SID_EMPTY }, /* reason 3 */
};

static inline long lwb_sys1(long nr, long a0) {
    register long x8 __asm__("x8") = nr;
    register long x0 __asm__("x0") = a0;
    __asm__ volatile("svc #0" : "+r"(x0) : "r"(x8) : "memory");
    return x0;
}

static inline long lwb_sys2(long nr, long a0, long a1) {
    register long x8 __asm__("x8") = nr;
    register long x0 __asm__("x0") = a0;
    register long x1 __asm__("x1") = a1;
    __asm__ volatile("svc #0" : "+r"(x0) : "r"(x8), "r"(x1) : "memory");
    return x0;
}

static inline long lwb_sys3(long nr, long a0, long a1, long a2) {
    register long x8 __asm__("x8") = nr;
    register long x0 __asm__("x0") = a0;
    register long x1 __asm__("x1") = a1;
    register long x2 __asm__("x2") = a2;
    __asm__ volatile("svc #0" : "+r"(x0) : "r"(x8), "r"(x1), "r"(x2) : "memory");
    return x0;
}

static inline long lwb_sys4(long nr, long a0, long a1, long a2, long a3) {
    register long x8 __asm__("x8") = nr;
    register long x0 __asm__("x0") = a0;
    register long x1 __asm__("x1") = a1;
    register long x2 __asm__("x2") = a2;
    register long x3 __asm__("x3") = a3;
    __asm__ volatile("svc #0" : "+r"(x0) : "r"(x8), "r"(x1), "r"(x2), "r"(x3) : "memory");
    return x0;
}

static void lwb_memzero(void *dst, size_t n) {
    uint8_t *p = (uint8_t *)dst;
    for (size_t i = 0u; i < n; i++) p[i] = 0u;
}

static void lwb_memcpy(void *dst, const void *src, size_t n) {
    uint8_t *d = (uint8_t *)dst;
    const uint8_t *s = (const uint8_t *)src;
    for (size_t i = 0u; i < n; i++) d[i] = s[i];
}

static int lwb_memeq(const uint8_t *a, const uint8_t *b, size_t n) {
    for (size_t i = 0u; i < n; i++) {
        if (a[i] != b[i]) return 0;
    }
    return 1;
}

static int lwb_name_eq(const char a[LWB_NAME_LEN], const char b[LWB_NAME_LEN]) {
    for (size_t i = 0u; i < LWB_NAME_LEN; i++) {
        if (a[i] != b[i]) return 0;
        if (a[i] == '\0') return 1;
    }
    return 1;
}

/* =========================================================================
 * 3. Zero-Initialized .bss State (PH[29] RW)
 * ========================================================================= */
typedef struct {
    char     name[LWB_NAME_LEN];
    uint16_t r_q8;
    uint16_t b_q8;
} lwb_ram_entry_t;

typedef struct {
    volatile uint32_t lock;
    volatile uint32_t send_lock;       /* Try-lock serializing SET_WB IPC (order: send_lock -> lock) */
    volatile uint32_t cfg_io_lock;     /* Try-lock serializing /setting/LENSWB_CFG.NEW (order: cfg_io_lock -> lock) */

    /* Lifecycle, drive-letter edge detection & timers */
    volatile uint32_t boot_state;      /* 0=UNINIT, 2=DONE */
    volatile uint32_t suspended;       /* 1 during Warm Suspend (0 Hz poll/IPC) */
    volatile uint32_t rescan_req;      /* Atomic power_on/cancel -> tick_worker SD rescan trigger */
    char              last_d[2];       /* Last observed drive letter for Slot 1 / Slot 2 (tick_worker only) */
    uint8_t           retry_rem[2];    /* Remaining bounded Fsys_Open retries per slot (tick_worker only) */
    uint8_t           slot0_has_file;  /* 1 iff Slot 1 currently owns a valid/0-byte LENSWB.BIN */
    uint8_t           emmc_exists;     /* 1 iff emmc_raw mirrors current /setting/LENSWB.BIN */
    uint8_t           pad0[2];
    uint32_t          emmc_raw_len;
    volatile uint32_t sd_import_count; /* Number of table changes applied from SD */
    volatile uint32_t emmc_write_count;/* Number of atomic /setting/LENSWB.BIN writes performed */
    uint64_t          last_sd_check_ms;
    uint64_t          retry_next_ms[2];
    uint64_t          last_poll_ms;
    uint64_t          fallback_ms;     /* fallback clock if monotonic syscall returns 0 */

    /* Parsed calibration table (up to 10 entries) */
    volatile uint32_t table_valid;     /* 1 iff valid table with count >= 1 loaded */
    volatile uint32_t table_count;
    lwb_ram_entry_t   entries[LWB_MAX_ENTRIES];

    /* Persistent user toggle (preserved across OEM <-> 3rd-party lens swaps!) */
    volatile uint32_t menu_on;
    volatile uint32_t cfg_gen;         /* Monotonic generation for /setting/LENSWB_CFG.BIN */
    volatile uint32_t cfg_dirty;       /* Pending /setting/LENSWB_CFG.BIN persist */
    volatile uint32_t cfg_persisted_valid;
    volatile uint32_t cfg_persisted_on;

    /* Mounted lens state from CP LENS_NOTIFY */
    volatile uint32_t lens_has_model;
    volatile uint32_t lens_crc;
    char              lens_name[LWB_NAME_LEN];
    volatile uint32_t lens_matched;
    volatile uint16_t matched_r_q8;
    volatile uint16_t matched_b_q8;

    /* Sync, UI repaint & caution state */
    volatile uint32_t need_query;
    volatile uint32_t sync_gen;        /* Monotonic generation for strictly ordered SET_WB IPC */
    volatile uint32_t sync_dirty;
    volatile uint32_t cp_synced;
    volatile uint32_t revision;
    uint32_t          ui_seen_rev_1004;
    uint32_t          ui_seen_rev_1003;
    volatile uint32_t caution_reason;  /* 0=none, 1=no_file, 2=no_info, 3=no_match */

    /* Static I/O scratch buffers & cached eMMC mirror (in PH[29] .bss — zero heap, zero stack bloat) */
    uint8_t           emmc_raw[LWB_FILE_MAX_SIZE];
    uint8_t           io_buf[LWB_FILE_MAX_SIZE + 4u];
    lwb_ram_entry_t   parse_tmp[LWB_MAX_ENTRIES];
} lwb_ap_state_t;

static lwb_ap_state_t g_lwb;

static inline void lwb_lock_acquire(void) {
    while (__atomic_exchange_n(&g_lwb.lock, 1u, __ATOMIC_ACQUIRE) != 0u) {
        /* tiny critical section */
    }
}

static inline void lwb_lock_release(void) {
    __atomic_store_n(&g_lwb.lock, 0u, __ATOMIC_RELEASE);
}

static uint64_t lwb_now_ms(void) {
    struct {
        int64_t tv_sec;
        int64_t tv_nsec;
    } ts;
    ts.tv_sec = 0;
    ts.tv_nsec = 0;
    if (lwb_sys2(LWB_NR_CLOCK_GETTIME, LWB_CLOCK_MONOTONIC, (long)&ts) == 0L && ts.tv_sec >= 0) {
        uint64_t ms = (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)ts.tv_nsec / 1000000ULL;
        if (ms != 0ULL) {
            return ms;
        }
    }
    g_lwb.fallback_ms += 100ULL;
    return g_lwb.fallback_ms;
}

/* =========================================================================
 * 4. Atomic eMMC File I/O & LENSWB.BIN Parser
 * ========================================================================= */
static void lwb_unlink_vfs(const char *path) {
    (void)lwb_sys3(LWB_NR_UNLINKAT, LWB_AT_FDCWD, (long)path, 0L);
}

static int lwb_write_atomic_vfs(const char *tmp_path, const char *dst_path,
                                const char *sync_dir, const void *buf, size_t len) {
    long fd = lwb_sys4(LWB_NR_OPENAT, LWB_AT_FDCWD, (long)tmp_path,
                       LWB_O_WRONLY | LWB_O_CREAT | LWB_O_TRUNC | LWB_O_CLOEXEC, 0600L);
    if (fd < 0L) return 0;
    const uint8_t *src = (const uint8_t *)buf;
    size_t sent = 0u;
    while (sent < len) {
        long w = lwb_sys3(LWB_NR_WRITE, fd, (long)(src + sent), (long)(len - sent));
        if (w <= 0L) {
            (void)lwb_sys1(LWB_NR_CLOSE, fd);
            lwb_unlink_vfs(tmp_path);
            return 0;
        }
        sent += (size_t)w;
    }
    long sy = lwb_sys1(LWB_NR_FSYNC, fd);
    long cl = lwb_sys1(LWB_NR_CLOSE, fd);
    if (sy != 0L || cl != 0L ||
        lwb_sys4(LWB_NR_RENAMEAT, LWB_AT_FDCWD, (long)tmp_path, LWB_AT_FDCWD, (long)dst_path) < 0L) {
        lwb_unlink_vfs(tmp_path);
        return 0;
    }
    if (sync_dir) {
        long dfd = lwb_sys4(LWB_NR_OPENAT, LWB_AT_FDCWD, (long)sync_dir,
                            LWB_O_RDONLY | LWB_O_CLOEXEC, 0L);
        if (dfd >= 0L) {
            (void)lwb_sys1(LWB_NR_FSYNC, dfd);
            (void)lwb_sys1(LWB_NR_CLOSE, dfd);
        }
    }
    return 1;
}

/* Read up to max_len + 1 bytes; returns bytes read (0..max_len+1), or -1 on open/read error. */
static int lwb_read_vfs_bounded(const char *path, uint8_t *buf, size_t max_len) {
    long fd = lwb_sys4(LWB_NR_OPENAT, LWB_AT_FDCWD, (long)path,
                       LWB_O_RDONLY | LWB_O_CLOEXEC, 0L);
    if (fd < 0L) return -1;
    size_t got = 0u;
    size_t cap = max_len + 1u;
    while (got < cap) {
        long r = lwb_sys3(LWB_NR_READ, fd, (long)(buf + got), (long)(cap - got));
        if (r < 0L) {
            (void)lwb_sys1(LWB_NR_CLOSE, fd);
            return -1;
        }
        if (r == 0L) break;
        got += (size_t)r;
    }
    (void)lwb_sys1(LWB_NR_CLOSE, fd);
    return (int)got;
}

static int lwb_persist_cfg(uint32_t enabled) {
    uint8_t raw[LWB_CFG_SIZE];
    lwb_encode_cfg(raw, enabled ? 1u : 0u);
    return lwb_write_atomic_vfs(LWB_CFG_TMP_PATH, LWB_CFG_PATH, LWB_SETTING_DIR, raw, sizeof(raw));
}

static void lwb_persist_cfg_sync(void) {
    int ok;
retry_cfg:
    if (__atomic_exchange_n(&g_lwb.cfg_io_lock, 1u, __ATOMIC_ACQ_REL) != 0u) {
        /* Active writer holds cfg_io_lock and will loop on cfg_gen mismatch, or tick_worker
         * will flush cfg_dirty. Zero spin / zero LENSWB_CFG.NEW race! */
        return;
    }
    ok = 1;
    for (;;) {
        lwb_lock_acquire();
        uint32_t on  = g_lwb.menu_on ? 1u : 0u;
        uint32_t gen = g_lwb.cfg_gen;
        if (g_lwb.cfg_persisted_valid != 0u && g_lwb.cfg_persisted_on == on) {
            g_lwb.cfg_dirty = 0u;
            lwb_lock_release();
            break;
        }
        lwb_lock_release();

        if (!lwb_persist_cfg(on)) {
            __atomic_store_n(&g_lwb.cfg_dirty, 1u, __ATOMIC_RELEASE);
            ok = 0;
            break;
        }

        lwb_lock_acquire();
        g_lwb.cfg_persisted_on    = on;
        g_lwb.cfg_persisted_valid = 1u;
        if (g_lwb.cfg_gen == gen) {
            g_lwb.cfg_dirty = 0u;
            lwb_lock_release();
            break;
        }
        lwb_lock_release();
    }
    __atomic_store_n(&g_lwb.cfg_io_lock, 0u, __ATOMIC_RELEASE);
    if (ok && __atomic_load_n(&g_lwb.cfg_dirty, __ATOMIC_ACQUIRE) != 0u) {
        goto retry_cfg;
    }
}

static uint32_t lwb_load_cfg(void) {
    uint8_t raw[LWB_CFG_SIZE + 2u];
    int n = lwb_read_vfs_bounded(LWB_CFG_PATH, raw, LWB_CFG_SIZE);
    uint32_t en = 0u;
    if (n == (int)LWB_CFG_SIZE && lwb_decode_cfg(raw, &en)) {
        return en;
    }
    return 0u;
}

/*
 * Parse & validate a binary LENSWB.BIN image (LWBC v1):
 *   - Strict header check: magic="LWBC", version=1, entry_size=68, count in 0..10, reserved=0.
 *   - Strict exact file size: len == 16 + count * 68.
 *   - Strict IEEE CRC-32 over body bytes [16..len) (0x00000000 when count==0).
 *   - Each entry: valid normalized ASCII LensModel (1..64 B) and r_q8/b_q8 in 180..350.
 * Returns 1 on valid file (out_count set to 0..10), 0 on invalid.
 */
static int lwb_parse_table(const uint8_t *buf, size_t len,
                           lwb_ram_entry_t out[LWB_MAX_ENTRIES], uint32_t *out_count) {
    if (!buf || len < LWB_HEADER_SIZE || len > LWB_FILE_MAX_SIZE)
        return 0;
    uint32_t magic      = lwb_rd32_le(buf + 0u);
    uint16_t version    = lwb_rd16_le(buf + 4u);
    uint16_t entry_size = lwb_rd16_le(buf + 6u);
    uint16_t count      = lwb_rd16_le(buf + 8u);
    uint16_t reserved   = lwb_rd16_le(buf + 10u);
    uint32_t crc        = lwb_rd32_le(buf + 12u);

    if (magic != LWB_FILE_MAGIC || version != LWB_FILE_VERSION ||
        entry_size != LWB_ENTRY_SIZE || count > LWB_MAX_ENTRIES || reserved != 0u) {
        return 0;
    }
    size_t body_len = (size_t)count * LWB_ENTRY_SIZE;
    if (len != LWB_HEADER_SIZE + body_len)
        return 0;

    uint32_t calc_crc = (body_len == 0u) ? 0u : lwb_crc32(buf + LWB_HEADER_SIZE, body_len);
    if (calc_crc != crc)
        return 0;

    for (uint32_t i = 0u; i < (uint32_t)count; i++) {
        const uint8_t *ep = buf + LWB_HEADER_SIZE + (size_t)i * LWB_ENTRY_SIZE;
        if (lwb_normalize_name((const char *)ep, out[i].name) == 0u)
            return 0;
        uint16_t r_q8 = lwb_rd16_le(ep + 64u);
        uint16_t b_q8 = lwb_rd16_le(ep + 66u);
        if (r_q8 < LWB_GAIN_MIN || r_q8 > LWB_GAIN_MAX ||
            b_q8 < LWB_GAIN_MIN || b_q8 > LWB_GAIN_MAX) {
            return 0;
        }
        out[i].r_q8 = r_q8;
        out[i].b_q8 = b_q8;
    }
    *out_count = (uint32_t)count;
    return 1;
}

/* Re-match g_lwb.lens_name against g_lwb.entries (caller MUST hold g_lwb.lock).
 * Computes match in locals and writes g_lwb.lens_matched ONCE cleanly so lock-free UI
 * readers in lwb_disabled_reason_code() never observe a transient torn NO_MATCH! */
static void lwb_rematch_locked(void) {
    uint32_t matched = 0u;
    uint16_t r_q8    = (uint16_t)LWB_GAIN_UNITY;
    uint16_t b_q8    = (uint16_t)LWB_GAIN_UNITY;
    if (g_lwb.table_valid && g_lwb.lens_has_model) {
        uint32_t cnt = g_lwb.table_count;
        if (cnt > LWB_MAX_ENTRIES) cnt = LWB_MAX_ENTRIES;
        for (uint32_t i = 0u; i < cnt; i++) {
            if (lwb_name_eq(g_lwb.lens_name, g_lwb.entries[i].name)) {
                matched = 1u;
                r_q8    = g_lwb.entries[i].r_q8;
                b_q8    = g_lwb.entries[i].b_q8;
                break;
            }
        }
    }
    g_lwb.matched_r_q8 = r_q8;
    g_lwb.matched_b_q8 = b_q8;
    __atomic_store_n(&g_lwb.lens_matched, matched, __ATOMIC_RELEASE);
}

/* =========================================================================
 * 5. AP -> CP OSAL IPC Senders (QUERY_LENS 16 B, SET_WB 24 B)
 * ========================================================================= */
static int lwb_send_query_lens(uint8_t force) {
    uint8_t *msg = NULL;
    if (ap_plt_osal_alloc(LWB_IPC_CP_QUEUE, (void **)&msg, LWB_PKT_QUERY_LENS_SIZE, 0u) != 0 || !msg) {
        return 0;
    }
    ap_plt_osal_set_src(msg, LWB_IPC_AP_QUEUE);
    lwb_memzero(msg, LWB_PKT_QUERY_LENS_SIZE);
    msg[0] = (uint8_t)LWB_IPC_TAG;
    msg[1] = (uint8_t)LWB_IPC_VER;
    msg[2] = (uint8_t)LWB_OP_QUERY_LENS;
    msg[3] = force ? 1u : 0u;
    lwb_wr32_le(msg + 4u, LWB_IPC_MAGIC);
    lwb_wr32_le(msg + 8u, 0u);
    lwb_wr32_le(msg + 12u, lwb_pkt_fnv1a32(msg, LWB_PKT_QUERY_LENS_SIZE));
    if (ap_plt_osal_send(LWB_IPC_CP_QUEUE, msg) != 0) {
        (void)ap_plt_osal_free(LWB_IPC_CP_QUEUE, msg);
        return 0;
    }
    return 1;
}

static int lwb_send_set_wb_raw(uint8_t active, uint32_t crc, uint16_t r_q8, uint16_t b_q8) {
    uint8_t *msg = NULL;
    if (ap_plt_osal_alloc(LWB_IPC_CP_QUEUE, (void **)&msg, LWB_PKT_SET_WB_SIZE, 0u) != 0 || !msg) {
        return 0;
    }
    ap_plt_osal_set_src(msg, LWB_IPC_AP_QUEUE);
    lwb_memzero(msg, LWB_PKT_SET_WB_SIZE);
    msg[0] = (uint8_t)LWB_IPC_TAG;
    msg[1] = (uint8_t)LWB_IPC_VER;
    msg[2] = (uint8_t)LWB_OP_SET_WB;
    msg[3] = active ? 1u : 0u;
    lwb_wr32_le(msg + 4u, LWB_IPC_MAGIC);
    lwb_wr32_le(msg + 8u, active ? crc : 0u);
    lwb_wr16_le(msg + 16u, active ? lwb_clamp_cp_gain(r_q8) : (uint16_t)LWB_GAIN_UNITY);
    lwb_wr16_le(msg + 18u, active ? lwb_clamp_cp_gain(b_q8) : (uint16_t)LWB_GAIN_UNITY);
    lwb_wr32_le(msg + 20u, 0u);
    lwb_wr32_le(msg + 12u, lwb_pkt_fnv1a32(msg, LWB_PKT_SET_WB_SIZE));
    if (ap_plt_osal_send(LWB_IPC_CP_QUEUE, msg) != 0) {
        (void)ap_plt_osal_free(LWB_IPC_CP_QUEUE, msg);
        return 0;
    }
    return 1;
}

/* Strictly serialize SET_WB transmission under send_lock (lock order: send_lock -> g_lwb.lock;
 * NEVER holds g_lwb.lock during ap_plt_osal_send). Monotonic sync_gen guarantees stale active=0
 * can NEVER overwrite a newer active=1 on CP! */
static int lwb_sync_wb_to_cp(void) {
    int sent_ok;
retry_send:
    if (__atomic_exchange_n(&g_lwb.send_lock, 1u, __ATOMIC_ACQ_REL) != 0u) {
        /* Active sender holds send_lock and will loop to flush our newer sync_gen
         * (or tick_worker will flush sync_dirty==1). Zero spin / zero reordering! */
        return 0;
    }
    sent_ok = 1;
    for (;;) {
        uint8_t  active;
        uint32_t crc;
        uint16_t r_q8, b_q8;
        uint32_t gen;

        lwb_lock_acquire();
        gen = g_lwb.sync_gen;
        if (g_lwb.table_valid && g_lwb.lens_matched && g_lwb.menu_on && g_lwb.lens_has_model) {
            active = 1u;
            crc    = g_lwb.lens_crc;
            r_q8   = g_lwb.matched_r_q8;
            b_q8   = g_lwb.matched_b_q8;
        } else {
            active = 0u;
            crc    = 0u;
            r_q8   = (uint16_t)LWB_GAIN_UNITY;
            b_q8   = (uint16_t)LWB_GAIN_UNITY;
        }
        lwb_lock_release();

        if (!lwb_send_set_wb_raw(active, crc, r_q8, b_q8)) {
            lwb_lock_acquire();
            g_lwb.sync_dirty = 1u;
            lwb_lock_release();
            sent_ok = 0;
            break;
        }

        lwb_lock_acquire();
        g_lwb.cp_synced = 1u;
        if (g_lwb.sync_gen == gen) {
            g_lwb.sync_dirty = 0u;
            lwb_lock_release();
            break;
        }
        /* State mutated while ap_plt_osal_send was in flight -> send newer generation! */
        lwb_lock_release();
    }
    __atomic_store_n(&g_lwb.send_lock, 0u, __ATOMIC_RELEASE);
    /* ARMv8 STLR(send_lock=0) -> LDAR(sync_dirty) cannot reorder: zero missed updates! */
    if (sent_ok && __atomic_load_n(&g_lwb.sync_dirty, __ATOMIC_ACQUIRE) != 0u) {
        goto retry_send;
    }
    return sent_ok;
}

/* =========================================================================
 * 6. Cold-Boot eMMC Load & Drive-Letter Edge-Detected SD1/SD2 Import
 *    (zero 2.8 s cold-boot timeout, live late-mount /
 *     USB-disconnect / hot-swap / Warm-Resume rescan, bounded Fsys_Open retries,
 *     Slot 1 priority over Slot 2, and zero redundant eMMC wear!)
 * ========================================================================= */
static char lwb_slot_drive(unsigned slot) {
    static const char dev_rm3[] = "/nondev/rm3"; /* Slot 1 */
    static const char dev_rm2[] = "/nondev/rm2"; /* Slot 2 */
    int32_t ch = me_plt_fsys_get_drive_letter(slot == 0u ? dev_rm3 : dev_rm2);
    if (ch >= 'a' && ch <= 'z')
        ch -= ('a' - 'A');
    return (ch >= 'A' && ch <= 'Z') ? (char)ch : '\0';
}

/* Read <drive>:/LENSWB.BIN via Sony PrFILE2 FSYS (strictly read-only; NEVER deletes SD file).
 * Returns byte count (0..LWB_FILE_MAX_SIZE+1), or -1 if absent / open error. */
static int lwb_read_sd_file(char drive, uint8_t *buf, size_t max_len) {
    char path[20];
    static const char suffix[] = ":/LENSWB.BIN";
    path[0] = drive;
    for (size_t i = 0u; i < sizeof(suffix); i++) {
        path[1u + i] = suffix[i];
    }
    void *handle = NULL;
    if (me_plt_fsys_open(path, &handle, 1u) != 0 || !handle) {
        return -1;
    }
    size_t got = 0u;
    size_t cap = max_len + 1u;
    while (got < cap) {
        int32_t r = me_plt_fsys_read(handle, buf + got, (uint32_t)(cap - got));
        if (r < 0) {
            (void)me_plt_fsys_close(handle);
            return -1;
        }
        if (r == 0) break;
        got += (size_t)r;
    }
    (void)me_plt_fsys_close(handle);
    return (int)got;
}

static void lwb_install_table(const lwb_ram_entry_t *entries, uint32_t count,
                              int force_cfg_zero, int is_sd_update, uint32_t cold_cfg_on) {
    uint32_t valid = (count > 0u && count <= LWB_MAX_ENTRIES) ? 1u : 0u;

    lwb_lock_acquire();
    g_lwb.table_valid = valid;
    g_lwb.table_count = valid ? count : 0u;
    for (uint32_t i = 0u; i < LWB_MAX_ENTRIES; i++) {
        if (i < g_lwb.table_count && entries) {
            g_lwb.entries[i] = entries[i];
        } else {
            lwb_memzero(&g_lwb.entries[i], sizeof(g_lwb.entries[i]));
        }
    }
    if (!is_sd_update) {
        /* Cold boot: preserve persisted LENSWB_CFG.BIN preference in RAM (effective WB
         * stays 0 whenever table_valid==0; late SD import keeps live RAM g_lwb.menu_on!). */
        g_lwb.menu_on = force_cfg_zero ? 0u : (cold_cfg_on ? 1u : 0u);
    } else if (force_cfg_zero || !valid) {
        g_lwb.menu_on = 0u;
        if (force_cfg_zero) {
            g_lwb.cfg_persisted_valid = 0u;
            g_lwb.cfg_gen++;
            g_lwb.cfg_dirty = 1u;
        }
    }
    /* Note: when is_sd_update && valid && !force_cfg_zero, keep g_lwb.menu_on untouched
     * from live RAM under g_lwb.lock — NEVER re-read /setting/LENSWB_CFG.BIN outside lock! */

    lwb_rematch_locked();
    g_lwb.cp_synced = 0u;
    g_lwb.sync_gen++;
    if (is_sd_update) {
        g_lwb.sync_dirty = 1u;
    }
    if (!is_sd_update || !g_lwb.lens_has_model) {
        g_lwb.need_query = 1u;
    }
    g_lwb.revision++;
    if (is_sd_update) {
        g_lwb.sd_import_count++;
    }
    lwb_lock_release();

    if (force_cfg_zero) {
        lwb_persist_cfg_sync();
    }
    if (is_sd_update) {
        /* Live refresh open 镜头补偿 menu via revision++ above AND immediately resync CP! */
        (void)lwb_sync_wb_to_cp();
    }
}

/* Cold boot: immediately load existing /setting/LENSWB.BIN & LENSWB_CFG.BIN (0 stall!). */
static void lwb_cold_boot_init(void) {
    uint32_t cnt = 0u;
    uint32_t cfg_on = lwb_load_cfg();
    int n = lwb_read_vfs_bounded(LWB_TABLE_PATH, g_lwb.io_buf, LWB_FILE_MAX_SIZE);
    if (n >= (int)LWB_HEADER_SIZE && (size_t)n <= LWB_FILE_MAX_SIZE &&
        lwb_parse_table(g_lwb.io_buf, (size_t)n, g_lwb.parse_tmp, &cnt)) {
        g_lwb.emmc_exists  = 1u;
        g_lwb.emmc_raw_len = (uint32_t)n;
        lwb_memcpy(g_lwb.emmc_raw, g_lwb.io_buf, (size_t)n);
        if (cnt > 0u) {
            lwb_install_table(g_lwb.parse_tmp, cnt, 0, 0, cfg_on);
        } else {
            lwb_install_table(NULL, 0u, 0, 0, cfg_on);
        }
    } else {
        g_lwb.emmc_exists  = 0u;
        g_lwb.emmc_raw_len = 0u;
        lwb_install_table(NULL, 0u, 0, 0, cfg_on);
    }
    __atomic_store_n(&g_lwb.boot_state, LWB_BOOT_DONE, __ATOMIC_RELEASE);
}

/* Try scanning one SD slot; returns LWB_SD_RES_IMPORTED / INVALID / OPEN_FAIL. */
static int lwb_try_import_slot(char drive) {
    int n = lwb_read_sd_file(drive, g_lwb.io_buf, LWB_FILE_MAX_SIZE);
    if (n < 0) return LWB_SD_RES_OPEN_FAIL;

    if (n == 0) {
        /* 0-byte SD clear file -> 16 B valid empty count=0 table */
        uint8_t empty_hdr[LWB_HEADER_SIZE];
        lwb_encode_empty_table(empty_hdr);
        /* Zero redundant eMMC wear guard: skip write/resync if already cleared! */
        if (g_lwb.emmc_exists != 0u &&
            g_lwb.emmc_raw_len == LWB_HEADER_SIZE &&
            lwb_memeq(g_lwb.emmc_raw, empty_hdr, LWB_HEADER_SIZE) &&
            __atomic_load_n(&g_lwb.table_valid, __ATOMIC_ACQUIRE) == 0u &&
            __atomic_load_n(&g_lwb.menu_on, __ATOMIC_ACQUIRE) == 0u) {
            return LWB_SD_RES_IMPORTED;
        }
        if (lwb_write_atomic_vfs(LWB_TABLE_TMP_PATH, LWB_TABLE_PATH, LWB_SETTING_DIR,
                                 empty_hdr, sizeof(empty_hdr))) {
            g_lwb.emmc_exists  = 1u;
            g_lwb.emmc_raw_len = LWB_HEADER_SIZE;
            lwb_memcpy(g_lwb.emmc_raw, empty_hdr, LWB_HEADER_SIZE);
            __atomic_add_fetch(&g_lwb.emmc_write_count, 1u, __ATOMIC_RELEASE);
        }
        lwb_install_table(NULL, 0u, 1, 1, 0u);
        return LWB_SD_RES_IMPORTED;
    }

    if ((size_t)n <= LWB_FILE_MAX_SIZE) {
        uint32_t cnt = 0u;
        if (lwb_parse_table(g_lwb.io_buf, (size_t)n, g_lwb.parse_tmp, &cnt)) {
            /* Zero redundant eMMC wear guard: byte-identical to already-loaded /setting/LENSWB.BIN! */
            if (g_lwb.emmc_exists != 0u &&
                g_lwb.emmc_raw_len == (uint32_t)n &&
                lwb_memeq(g_lwb.emmc_raw, g_lwb.io_buf, (size_t)n) &&
                ((cnt > 0u) == (__atomic_load_n(&g_lwb.table_valid, __ATOMIC_ACQUIRE) != 0u))) {
                return LWB_SD_RES_IMPORTED;
            }
            if (lwb_write_atomic_vfs(LWB_TABLE_TMP_PATH, LWB_TABLE_PATH, LWB_SETTING_DIR,
                                     g_lwb.io_buf, (size_t)n)) {
                g_lwb.emmc_exists  = 1u;
                g_lwb.emmc_raw_len = (uint32_t)n;
                lwb_memcpy(g_lwb.emmc_raw, g_lwb.io_buf, (size_t)n);
                __atomic_add_fetch(&g_lwb.emmc_write_count, 1u, __ATOMIC_RELEASE);
            }
            lwb_install_table(g_lwb.parse_tmp, cnt, (cnt == 0u) ? 1 : 0, 1, 0u);
            return LWB_SD_RES_IMPORTED;
        }
    }
    /* Invalid/corrupt SD file -> ignore and keep existing /setting/LENSWB.BIN intact */
    return LWB_SD_RES_INVALID;
}

/* Pure-RAM drive-letter edge detector + bounded retry scanner (~500 ms cadence).
 * Exclusively owned by tick_worker: consumes atomic rescan_req from power hooks cleanly! */
static void lwb_sd_poll_step(uint64_t now_ms) {
    if (__atomic_exchange_n(&g_lwb.rescan_req, 0u, __ATOMIC_ACQ_REL) != 0u) {
        g_lwb.last_d[0]        = '\0';
        g_lwb.last_d[1]        = '\0';
        g_lwb.retry_rem[0]     = 0u;
        g_lwb.retry_rem[1]     = 0u;
        g_lwb.retry_next_ms[0] = 0ULL;
        g_lwb.retry_next_ms[1] = 0ULL;
        g_lwb.slot0_has_file   = 0u;
        g_lwb.last_sd_check_ms = 0ULL;
        g_lwb.last_poll_ms     = 0ULL;
    }

    if (g_lwb.last_sd_check_ms != 0ULL &&
        now_ms >= g_lwb.last_sd_check_ms &&
        (now_ms - g_lwb.last_sd_check_ms) < (uint64_t)LWB_SD_CHECK_INTERVAL_MS) {
        return;
    }
    g_lwb.last_sd_check_ms = now_ms;

    char drives[2];
    drives[0] = lwb_slot_drive(0u);
    drives[1] = lwb_slot_drive(1u);
    if (drives[1] == drives[0]) {
        drives[1] = '\0';
    }

    for (unsigned s = 0u; s < 2u; s++) {
        char d = drives[s];
        if (d == '\0') {
            g_lwb.last_d[s]        = '\0';
            g_lwb.retry_rem[s]     = 0u;
            g_lwb.retry_next_ms[s] = 0ULL;
            if (s == 0u) {
                g_lwb.slot0_has_file = 0u;
            }
        } else if (d != g_lwb.last_d[s]) {
            /* Drive-letter rising/change edge: late cold-boot mount, USB MSC remount,
             * card hot-swap, or Warm Resume rescan! */
            g_lwb.last_d[s]        = d;
            g_lwb.retry_rem[s]     = (uint8_t)LWB_SD_MAX_RETRIES;
            g_lwb.retry_next_ms[s] = now_ms;
            if (s == 0u) {
                g_lwb.slot0_has_file = 0u;
            }
        }
    }

    /* Priority 1: Slot 1 (/nondev/rm3) */
    if (drives[0] != '\0' && g_lwb.retry_rem[0] > 0u && now_ms >= g_lwb.retry_next_ms[0]) {
        int res = lwb_try_import_slot(drives[0]);
        if (res == LWB_SD_RES_IMPORTED) {
            g_lwb.retry_rem[0]   = 0u;
            g_lwb.retry_rem[1]   = 0u; /* Slot 1 priority suppresses Slot 2 overwrite */
            g_lwb.slot0_has_file = 1u;
            return;
        }
        if (res == LWB_SD_RES_INVALID) {
            g_lwb.retry_rem[0]   = 0u;
            g_lwb.slot0_has_file = 0u;
        } else {
            /* Transient post-mount Fsys_Open error or absent file -> bounded retry */
            g_lwb.retry_rem[0]--;
            g_lwb.retry_next_ms[0] = now_ms + (uint64_t)LWB_SD_RETRY_INTERVAL_MS;
        }
    }

    /* Priority 2: Slot 2 (/nondev/rm2) ONLY when Slot 1 does not own a valid/0-byte file */
    if (drives[1] != '\0' && g_lwb.slot0_has_file == 0u &&
        g_lwb.retry_rem[1] > 0u && now_ms >= g_lwb.retry_next_ms[1]) {
        int res = lwb_try_import_slot(drives[1]);
        if (res == LWB_SD_RES_IMPORTED || res == LWB_SD_RES_INVALID) {
            g_lwb.retry_rem[1] = 0u;
        } else {
            g_lwb.retry_rem[1]--;
            g_lwb.retry_next_ms[1] = now_ms + (uint64_t)LWB_SD_RETRY_INTERVAL_MS;
        }
    }
}

/* =========================================================================
 * 7. Periodic Worker Poll & Warm Suspend/Resume Power Hooks
 * ========================================================================= */
static void lwb_tick_poll_inner(void) {
    uint64_t now_ms = lwb_now_ms();

    /* Cold boot: immediately load existing /setting/LENSWB.BIN (0 stall, no 2.8 s timeout) */
    if (__atomic_load_n(&g_lwb.boot_state, __ATOMIC_ACQUIRE) != LWB_BOOT_DONE) {
        lwb_cold_boot_init();
    }

    /* Drive-letter edge detection (~500 ms pure-RAM Fsys_GetDriveLetter; 0 steady-state disk I/O) */
    lwb_sd_poll_step(now_ms);

    /* Flush any pending /setting/LENSWB_CFG.BIN persist if contended or transient VFS failure */
    if (__atomic_load_n(&g_lwb.cfg_dirty, __ATOMIC_ACQUIRE) != 0u) {
        lwb_persist_cfg_sync();
    }

    /* Retry any pending SET_WB sync if an earlier immediate send encountered contention/IPC failure */
    if (__atomic_load_n(&g_lwb.sync_dirty, __ATOMIC_ACQUIRE) != 0u) {
        (void)lwb_sync_wb_to_cp();
    }

    /* Send forced lens query on cold boot completion, warm wake, or explicit request */
    if (__atomic_load_n(&g_lwb.need_query, __ATOMIC_ACQUIRE) != 0u) {
        if (lwb_send_query_lens(1u)) {
            __atomic_store_n(&g_lwb.need_query, 0u, __ATOMIC_RELEASE);
            g_lwb.last_poll_ms = now_ms;
        }
        return;
    }

    /* Periodic ~1 s hot-swap lens poll ONLY when a calibration table is loaded (0 IPC when no table!) */
    if (__atomic_load_n(&g_lwb.table_valid, __ATOMIC_ACQUIRE) == 0u) {
        return;
    }
    if (g_lwb.last_poll_ms == 0ULL ||
        (now_ms >= g_lwb.last_poll_ms && (now_ms - g_lwb.last_poll_ms) >= (uint64_t)LWB_POLL_INTERVAL_MS)) {
        if (lwb_send_query_lens(0u)) {
            g_lwb.last_poll_ms = now_ms;
        }
    }
}

__attribute__((visibility("default")))
void lenswb_tick_poll(void) {
    /* 0 Hz in Warm Suspend: zero SD/eMMC I/O and zero OSAL IPC for lenswb, blbt & ltc! */
    if (__atomic_load_n(&g_lwb.suspended, __ATOMIC_ACQUIRE) != 0u) {
        return;
    }
    lwb_tick_poll_inner();
    blbt_tick_poll();
    ltc_tick_poll();
#ifdef STAGE1C_DREC_4KFF
    drec_4kff_tick();
#endif
}

__attribute__((visibility("default")))
void lenswb_power_off_run_hook(void *self) {
#ifdef STAGE1C_DREC_4KFF
    drec_4kff_cancel();
#endif
    __atomic_store_n(&g_lwb.suspended, 1u, __ATOMIC_RELEASE);
    __atomic_store_n(&g_lwb.cp_synced, 0u, __ATOMIC_RELEASE);
    prev_lenswb_power_off_run(self);
}

__attribute__((visibility("default")))
void lenswb_power_on_run_hook(void *self) {
    prev_lenswb_power_on_run(self);
    /* Warm Resume: signal atomic rescan_req consumed exclusively by tick_worker
     * (zero non-atomic last_d/retry_rem races!) and trigger immediate CP query + re-sync. */
    __atomic_store_n(&g_lwb.rescan_req, 1u, __ATOMIC_RELEASE);
    __atomic_store_n(&g_lwb.cp_synced, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&g_lwb.need_query, 1u, __ATOMIC_RELEASE);
    __atomic_store_n(&g_lwb.suspended, 0u, __ATOMIC_RELEASE);
}

__attribute__((visibility("default")))
void lenswb_power_off_cancel_run_hook(void *self) {
    prev_lenswb_power_off_cancel_run(self);
    __atomic_store_n(&g_lwb.rescan_req, 1u, __ATOMIC_RELEASE);
    __atomic_store_n(&g_lwb.cp_synced, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&g_lwb.need_query, 1u, __ATOMIC_RELEASE);
    __atomic_store_n(&g_lwb.suspended, 0u, __ATOMIC_RELEASE);
}

/* =========================================================================
 * 8. AP Inbound 0x80020002 OSAL Rx Handler (0x035ed3e8)
 * ========================================================================= */
__attribute__((visibility("default")))
int lenswb_ap_handle_rx(const uint8_t *msg, uint32_t src) {
    (void)src;
    if (!msg) return 0;
    if (msg[0] != (uint8_t)LWB_IPC_TAG || msg[1] != (uint8_t)LWB_IPC_VER ||
        msg[2] != (uint8_t)LWB_OP_LENS_NOTIFY) {
        return 0;
    }
    if (lwb_rd32_le(msg + 4u) != LWB_IPC_MAGIC) {
        return 0;
    }
    if (lwb_plt_osal_msg_size((void *)msg) < (int)LWB_PKT_LENS_NOTIFY_SIZE) {
        return 0;
    }
    uint32_t pkt_fnv = lwb_rd32_le(msg + 12u);
    if (lwb_pkt_fnv1a32(msg, LWB_PKT_LENS_NOTIFY_SIZE) != pkt_fnv) {
        return 0;
    }

    uint32_t has_lens = (msg[3] != 0u) ? 1u : 0u;
    uint32_t pkt_crc  = lwb_rd32_le(msg + 8u);
    char norm_name[LWB_NAME_LEN];
    lwb_memzero(norm_name, sizeof(norm_name));

    if (has_lens) {
        size_t nlen = lwb_normalize_name((const char *)(msg + 16u), norm_name);
        uint32_t calc_crc = (nlen > 0u) ? lwb_crc32((const uint8_t *)norm_name, nlen) : 0u;
        if (nlen > 0u && calc_crc == 0u) calc_crc = 1u;
        if (nlen == 0u || calc_crc != pkt_crc) {
            has_lens = 0u;
            pkt_crc = 0u;
            lwb_memzero(norm_name, sizeof(norm_name));
        }
    } else {
        pkt_crc = 0u;
    }

    lwb_lock_acquire();
    uint32_t prev_has     = g_lwb.lens_has_model;
    uint32_t prev_crc     = g_lwb.lens_crc;
    uint32_t prev_matched = g_lwb.lens_matched;
    uint16_t prev_r       = g_lwb.matched_r_q8;
    uint16_t prev_b       = g_lwb.matched_b_q8;

    g_lwb.lens_has_model = has_lens;
    g_lwb.lens_crc       = pkt_crc;
    lwb_memcpy(g_lwb.lens_name, norm_name, LWB_NAME_LEN);
    lwb_rematch_locked();

    if (g_lwb.lens_has_model != prev_has ||
        g_lwb.lens_crc       != prev_crc ||
        g_lwb.lens_matched   != prev_matched ||
        g_lwb.matched_r_q8   != prev_r ||
        g_lwb.matched_b_q8   != prev_b) {
        g_lwb.revision++;
    }
    g_lwb.sync_gen++;
    g_lwb.sync_dirty = 1u;
    lwb_lock_release();

    /* Immediately synchronize WB transmittance state to CP (clears on OEM/unmatched,
     * auto-restores on calibrated 3rd-party lens when g_lwb.menu_on == 1!). */
    (void)lwb_sync_wb_to_cp();
    return 1;
}

/* =========================================================================
 * 9. MenuDB MID 169 (0x0a9 / pub 0x0a8) Callbacks, Dynamic Help & Caution
 * ========================================================================= */
static uint32_t lwb_disabled_reason_code(void) {
    if (__atomic_load_n(&g_lwb.table_valid, __ATOMIC_ACQUIRE) == 0u)
        return LWB_CAUTION_NO_FILE;
    if (__atomic_load_n(&g_lwb.lens_has_model, __ATOMIC_ACQUIRE) == 0u)
        return LWB_CAUTION_NO_INFO;
    if (__atomic_load_n(&g_lwb.lens_matched, __ATOMIC_ACQUIRE) == 0u)
        return LWB_CAUTION_NO_MATCH;
    return LWB_CAUTION_NONE;
}

static uint32_t lwb_current_help_sid(void) {
    uint32_t reason = lwb_disabled_reason_code();
    if (reason == LWB_CAUTION_NO_FILE)  return LWB_SID_HELP_NO_FILE;
    if (reason == LWB_CAUTION_NO_INFO)  return LWB_SID_HELP_NO_INFO;
    if (reason == LWB_CAUTION_NO_MATCH) return LWB_SID_HELP_NO_MATCH;
    return LWB_SID_HELP_MATCHED;
}

/* opt[0] @ 0x04048cf0 = 开 (On, raw=1); opt[1] @ 0x04048d70 = 关 (Off, raw=0). */
__attribute__((visibility("default")))
int lenswb_menu_disabled(void) {
    return (lwb_disabled_reason_code() != LWB_CAUTION_NONE) ? 1 : 0;
}

__attribute__((visibility("default")))
uint32_t lenswb_menu_get(void) {
    if (lwb_disabled_reason_code() != LWB_CAUTION_NONE) {
        return 0u; /* Blocked -> display 关 (raw=0) while preserving persisted g_lwb.menu_on! */
    }
    return __atomic_load_n(&g_lwb.menu_on, __ATOMIC_ACQUIRE) ? 1u : 0u;
}

__attribute__((visibility("default")))
void lenswb_menu_set(uint32_t raw) {
    if (raw > 1u) return;
    if (lwb_disabled_reason_code() != LWB_CAUTION_NONE) return;

    lwb_lock_acquire();
    g_lwb.menu_on = raw;
    g_lwb.cfg_gen++;
    g_lwb.cfg_dirty = 1u;
    g_lwb.sync_gen++;
    g_lwb.sync_dirty = 1u;
    g_lwb.revision++;
    lwb_lock_release();

    lwb_persist_cfg_sync();
    (void)lwb_sync_wb_to_cp();
}

__attribute__((visibility("default")))
uint32_t lenswb_get_menu_help_text_hook(void *menu_db, uint32_t pub_id) {
    if (pub_id == LWB_MENU_PUB_ID) {
        return lwb_current_help_sid();
    }
    return stock_get_menu_help_text(menu_db, pub_id);
}

__attribute__((visibility("default")))
uint32_t lenswb_is_item_disabled_direct_hook(void *menu_db, uint32_t pub_id) {
    if (pub_id == LWB_MENU_PUB_ID) {
        return (uint32_t)lenswb_menu_disabled();
    }
    return prev_lenswb_is_item_disabled_direct(menu_db, pub_id);
}

static int lwb_trigger_inhibit_caution(uint32_t reason) {
    void *mgr = native_caution_mgr_ptr;
    if (!mgr || reason < LWB_CAUTION_NO_FILE || reason > LWB_CAUTION_NO_MATCH) {
        return 0;
    }
    uint16_t cid = (uint16_t)LWB_INHIBIT_CAUTION_ID;
    /* Clear downstream shared 0x0395 owners (usb + main) and reset mgr+0x18 if active */
    prev_lenswb_inhibit_caution_clear(mgr, (uint32_t)cid);
    __atomic_store_n(&g_lwb.caution_reason, reason, __ATOMIC_RELEASE);
    native_inhibit_caution_set(mgr, &cid);
    return 1;
}

__attribute__((visibility("default")))
int lenswb_check_leaf_disabled_caution(const void *leaf) {
    if (!leaf) {
        __atomic_store_n(&g_lwb.caution_reason, LWB_CAUTION_NONE, __ATOMIC_RELEASE);
        return 0;
    }
    if (leaf == (const void *)&lwb_menu_00a9_leaf_va) {
        uint32_t reason = lwb_disabled_reason_code();
        if (reason != LWB_CAUTION_NONE) {
            return lwb_trigger_inhibit_caution(reason);
        }
        __atomic_store_n(&g_lwb.caution_reason, LWB_CAUTION_NONE, __ATOMIC_RELEASE);
        return 0;
    }
    __atomic_store_n(&g_lwb.caution_reason, LWB_CAUTION_NONE, __ATOMIC_RELEASE);
    return 0;
}

__attribute__((visibility("default")))
void lenswb_inhibit_caution_get_data_hook(void *mgr, void *arg1, void *out_buf) {
    prev_lenswb_inhibit_caution_get_data(mgr, arg1, out_buf);
    uint32_t reason = __atomic_load_n(&g_lwb.caution_reason, __ATOMIC_ACQUIRE);
    if (reason < LWB_CAUTION_NO_FILE || reason > LWB_CAUTION_NO_MATCH || !mgr || !out_buf) {
        return;
    }
    uint16_t cur = *(const uint16_t *)((const uint8_t *)mgr + 0x18u);
    if (cur == (uint16_t)LWB_INHIBIT_CAUTION_ID) {
        *(const uint32_t **)out_buf = lwb_caution_sids[reason - 1u];
    } else {
        __atomic_store_n(&g_lwb.caution_reason, LWB_CAUTION_NONE, __ATOMIC_RELEASE);
    }
}

__attribute__((visibility("default")))
void lenswb_inhibit_caution_clear_hook(void *mgr, uint32_t id) {
    if ((uint16_t)id == (uint16_t)LWB_INHIBIT_CAUTION_ID) {
        __atomic_store_n(&g_lwb.caution_reason, LWB_CAUTION_NONE, __ATOMIC_RELEASE);
    }
    prev_lenswb_inhibit_caution_clear(mgr, id);
}

/* =========================================================================
 * 10. Live Menu Repaint Hooks on Lens Hot-Swap (Chained via Vtable RELAs!)
 *     - 0x059a5128 (scr7001_1004, scene 0x2d7): chains 0x019d7998 (preserving
 *       R359's 0x08fb9440 Custom Shutter Sound hook!), refreshes leaf cache
 *       [0x059f3070] via 0x01c1ec5c(ctrl, 0x0a8), and calls scr7001_1004
 *       repaint 0x0221d418(ctrl, ev_ctx) ONLY when ev_ctx != NULL and the
 *       active submenu (0x02915f1c) is 镜头补偿 (0x000000b6).
 *     - 0x059a50c0 (scr7001_1003, scene 0x2d6): chains 0x019d7310, then
 *       refreshes leaf cache [0x059f3070] via 0x01c1ec5c(ctrl, 0x0a8).
 * ========================================================================= */
#define LWB_EV_UI_TICK        0x020f0000u
#define LWB_SCR_1003_ID       0x02d6u
#define LWB_SCR_1004_ID       0x02d7u

__attribute__((visibility("default")))
int lenswb_scr1004_vt10_hook(void *ctrl, void *ev_ctx, uint32_t ev_id) {
    int ret = lwb_stock_scr1004_vt10(ctrl, ev_ctx, ev_id);
    if (ctrl && ev_id == LWB_EV_UI_TICK &&
        *(const uint32_t *)((const uint8_t *)ctrl + 0x178u) == LWB_SCR_1004_ID) {
        uint32_t rev = __atomic_load_n(&g_lwb.revision, __ATOMIC_ACQUIRE);
        if (rev != g_lwb.ui_seen_rev_1004) {
            g_lwb.ui_seen_rev_1004 = rev;
            lwb_native_menu_state_refresh_item(ctrl, LWB_MENU_PUB_ID);
            if (ev_ctx) {
                const volatile uint32_t *sub_p = lwb_native_get_active_submenu_pub_id();
                if (sub_p && *sub_p == LWB_MENU_PARENT_PUB_ID) {
                    lwb_native_scr1004_repaint(ctrl, ev_ctx);
                }
            }
        }
    }
    return ret;
}

__attribute__((visibility("default")))
int lenswb_scr1003_vt10_hook(void *ctrl, void *ev_ctx, uint32_t ev_id) {
    int ret = lwb_stock_scr1003_vt10(ctrl, ev_ctx, ev_id);
    if (ctrl && ev_id == LWB_EV_UI_TICK &&
        *(const uint32_t *)((const uint8_t *)ctrl + 0x178u) == LWB_SCR_1003_ID) {
        uint32_t rev = __atomic_load_n(&g_lwb.revision, __ATOMIC_ACQUIRE);
        if (rev != g_lwb.ui_seen_rev_1003) {
            g_lwb.ui_seen_rev_1003 = rev;
            lwb_native_menu_state_refresh_item(ctrl, LWB_MENU_PUB_ID);
        }
    }
    return ret;
}

/* =========================================================================
 * 11. Diagnostic Getters
 * ========================================================================= */
__attribute__((visibility("default")))
uint32_t lenswb_diag_get_table_valid(void) {
    return __atomic_load_n(&g_lwb.table_valid, __ATOMIC_ACQUIRE);
}

__attribute__((visibility("default")))
uint32_t lenswb_diag_get_table_count(void) {
    return __atomic_load_n(&g_lwb.table_count, __ATOMIC_ACQUIRE);
}

__attribute__((visibility("default")))
uint32_t lenswb_diag_get_menu_on(void) {
    return __atomic_load_n(&g_lwb.menu_on, __ATOMIC_ACQUIRE);
}

__attribute__((visibility("default")))
uint32_t lenswb_diag_get_lens_has_model(void) {
    return __atomic_load_n(&g_lwb.lens_has_model, __ATOMIC_ACQUIRE);
}

__attribute__((visibility("default")))
uint32_t lenswb_diag_get_lens_matched(void) {
    return __atomic_load_n(&g_lwb.lens_matched, __ATOMIC_ACQUIRE);
}

__attribute__((visibility("default")))
uint32_t lenswb_diag_get_lens_crc(void) {
    return __atomic_load_n(&g_lwb.lens_crc, __ATOMIC_ACQUIRE);
}

__attribute__((visibility("default")))
uint32_t lenswb_diag_get_matched_rb(void) {
    lwb_lock_acquire();
    uint32_t rb = ((uint32_t)g_lwb.matched_b_q8 << 16u) | (uint32_t)g_lwb.matched_r_q8;
    lwb_lock_release();
    return rb;
}

__attribute__((visibility("default")))
uint32_t lenswb_diag_get_revision(void) {
    return __atomic_load_n(&g_lwb.revision, __ATOMIC_ACQUIRE);
}

__attribute__((visibility("default")))
uint32_t lenswb_diag_get_suspended(void) {
    return __atomic_load_n(&g_lwb.suspended, __ATOMIC_ACQUIRE);
}

__attribute__((visibility("default")))
uint32_t lenswb_diag_get_boot_state(void) {
    return __atomic_load_n(&g_lwb.boot_state, __ATOMIC_ACQUIRE);
}

__attribute__((visibility("default")))
uint32_t lenswb_diag_get_cp_synced(void) {
    return __atomic_load_n(&g_lwb.cp_synced, __ATOMIC_ACQUIRE);
}

__attribute__((visibility("default")))
uint32_t lenswb_diag_get_sd_import_count(void) {
    return __atomic_load_n(&g_lwb.sd_import_count, __ATOMIC_ACQUIRE);
}

__attribute__((visibility("default")))
uint32_t lenswb_diag_get_emmc_write_count(void) {
    return __atomic_load_n(&g_lwb.emmc_write_count, __ATOMIC_ACQUIRE);
}

__attribute__((visibility("default")))
uint32_t lenswb_diag_get_sync_dirty(void) {
    return __atomic_load_n(&g_lwb.sync_dirty, __ATOMIC_ACQUIRE);
}

__attribute__((visibility("default")))
uint32_t lenswb_diag_get_rescan_req(void) {
    return __atomic_load_n(&g_lwb.rescan_req, __ATOMIC_ACQUIRE);
}

/* =========================================================================
 * 12. Thin PIC AArch64 Assembly Trampolines (Zero .data / Zero Relocs)
 * ========================================================================= */
__asm__(
    /* 1. AP Inbound 0x80020002 OSAL Rx hook @ 0x035ed3e8:
     *    Entry: x19 = msg, w20 = src, w22 = qid, x29 = caller FP.
     *    Fast path (msg[0] != 0xE7): executes original `ldrb w0, [x19]` and branches
     *    to 0x035ed3ec with zero stack traffic.
     *    Consumed path: branches to 0x035ed484 (which calls osal_free(w22, [x29,#0x60])
     *    and loops back to 0x035ed380 — do NOT double-free here!). */
    ".section .text.lenswb_ap_osal_rx_hook,\"ax\",%progbits\n"
    ".balign 4\n"
    ".global lenswb_ap_osal_rx_hook\n"
    ".type lenswb_ap_osal_rx_hook, %function\n"
    "lenswb_ap_osal_rx_hook:\n"
    "  ldrb w0, [x19]\n"
    "  cmp  w0, #0xe7\n"
    "  b.ne 2f\n"
    "  stp  x29, x30, [sp, #-16]!\n"
    "  mov  x0, x19\n"
    "  mov  w1, w20\n"
    "  bl   lenswb_ap_handle_rx\n"
    "  mov  w16, w0\n"
    "  ldp  x29, x30, [sp], #16\n"
    "  cbnz w16, 1f\n"
    "  ldrb w0, [x19]\n"
    "2:\n"
    "  b    lwb_osal_rx_unhandled_ret\n"
    "1:\n"
    "  b    lwb_osal_rx_consumed_ret\n"
    ".size lenswb_ap_osal_rx_hook, .-lenswb_ap_osal_rx_hook\n"

    /* 2. MenuDB commit bypass (chained me_dbl -> lenswb -> usb):
     *    Skip stock PRM 0x5a5 commit side effects when x20 == MID 169 leaf 0x0597f270. */
    ".section .text.lenswb_menu_commit_bypass,\"ax\",%progbits\n"
    ".balign 4\n"
    ".global lenswb_menu_commit_bypass\n"
    ".type lenswb_menu_commit_bypass, %function\n"
    "lenswb_menu_commit_bypass:\n"
    "  adrp x16, lwb_menu_00a9_leaf_va\n"
    "  add  x16, x16, :lo12:lwb_menu_00a9_leaf_va\n"
    "  cmp  x20, x16\n"
    "  b.eq 1f\n"
    "  b    prev_lenswb_menu_commit_bypass\n"
    "1:\n"
    "  b    usb_menu_commit_skip_ret\n"
    ".size lenswb_menu_commit_bypass, .-lenswb_menu_commit_bypass\n"

    /* 3. Leaf disabled caution hook (chained me_dbl -> lenswb -> usb):
     *    x1 = clicked leaf pointer; if handled, jump to epilogue 0x01c0ec2c. */
    ".section .text.lenswb_leaf_disabled_caution_hook,\"ax\",%progbits\n"
    ".balign 4\n"
    ".global lenswb_leaf_disabled_caution_hook\n"
    ".type lenswb_leaf_disabled_caution_hook, %function\n"
    "lenswb_leaf_disabled_caution_hook:\n"
    "  stp  x1, x30, [sp, #-16]!\n"
    "  mov  x0, x1\n"
    "  bl   lenswb_check_leaf_disabled_caution\n"
    "  ldp  x1, x30, [sp], #16\n"
    "  cbnz w0, 1f\n"
    "  b    prev_lenswb_leaf_disabled_caution\n"
    "1:\n"
    "  b    stock_leaf_caution_epilogue\n"
    ".size lenswb_leaf_disabled_caution_hook, .-lenswb_leaf_disabled_caution_hook\n"
);
