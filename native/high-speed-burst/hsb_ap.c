/*
 * High-Speed Continuous RAW Burst AP Bridge & Persistent Manager (AArch64 freestanding).
 *
 * Self-contained v6.43 module matching ap_dcal_bridge.c / og_fw_sync.c conventions:
 *   - Zero .data, zero static pointers, zero relocations (-fpie -mgeneral-regs-only -Wall -Wextra -Werror).
 *   - Uses Sony's mutex-serialized CMD 0x4000 IPC via previous_cp_movie_format (0x035ed6e0).
 *   - Persists opt-in user setting in /setting/hsb.bin (28 B, magic 'HSB1', IEEE CRC32).
 *     Cold boot with no /setting/hsb.bin defaults to HSB_MODE_OFF -> 100% stock Hi+ 10 fps!
 *   - Supports three control paths:
 *       1) Direct C API for v6.43 in-camera menu / Fn UI: ap_hsb_set_mode(), ap_hsb_get_mode(),
 *          ap_hsb_set_intervals(), ap_hsb_get_cp_status(), ap_hsb_reset().
 *       2) Live tmpfs SSH bridge (/tmp_wbshd/hsb.req -> /tmp_wbshd/hsb.rsp) for zero-reboot testing.
 *       3) SD card trigger files via Sony Fsys (A:/PRIVATE/HSB/ or B:/PRIVATE/HSB/):
 *          hsb_on.txt (enable 20/30 fps), hsb_bol2g.txt (BOL2G fast), hsb_off.txt (disable),
 *          deleted cleanly once applied so it triggers once.
 *   - 100% NON-DESTRUCTIVE: ZERO NV Backup writes!
 */
#include "hsb_common.h"
#include "ap_common_util.h"
#include <stddef.h>
#include <stdint.h>

/* External A7M4 appFw.so / mainline runtime symbols (identical to ap_dcal_bridge.c & og_fw_sync.c) */
extern uintptr_t previous_cp_movie_format(uintptr_t destination, const void *input, uintptr_t input_bytes,
                                          uintptr_t command, void *output, uintptr_t output_bytes);
extern int32_t fsys_open_plt(const char *path, void **out_handle, uint32_t mode);
extern int32_t fsys_close_plt(void *handle);
extern int32_t fsys_remove_plt(const char *path);

/* Exact A7M4 IPC destination (og_fw_sync.h: OG_CP_IPC_DEST) & libInfraFsys.so mode flags */
#define HSB_CP_IPC_DEST    0x90030001u
#define HSB_CP_IPC_CMD     0x4000u
#define HSB_FSYS_O_RDONLY  1u

typedef struct {
    uint32_t magic; /* HSB_REQ_MAGIC */
    uint32_t seq;
    uint32_t op;
    uint32_t arg;
} hsb_tmp_req_t;

typedef struct {
    uint32_t magic; /* HSB_RSP_MAGIC */
    uint32_t seq;
    uint32_t status;
    uint32_t value;
} hsb_tmp_rsp_t;

static const char hsb_setting_dir[]  = "/setting";
static const char hsb_setting_path[] = "/setting/hsb.bin";
static const char hsb_setting_tmp[]  = "/setting/hsb.tmp";
static const char hsb_req_path[]     = "/tmp_wbshd/hsb.req";
static const char hsb_rsp_path[]     = "/tmp_wbshd/hsb.rsp";
static const char hsb_rsp_tmp[]      = "/tmp_wbshd/hsb.rsp.tmp";
static const char hsb_state_path[]   = "/tmp_wbshd/hsb_state.bin";
static const char hsb_state_tmp[]    = "/tmp_wbshd/hsb_state.tmp";

static const char hsb_sd_rel_on[]    = "PRIVATE/HSB/hsb_on.txt";
static const char hsb_sd_rel_bol[]   = "PRIVATE/HSB/hsb_bol2g.txt";
static const char hsb_sd_rel_off[]   = "PRIVATE/HSB/hsb_off.txt";

/* Zero-initialized .bss state (no static pointers -> 0 relocs under -fpie) */
static uint32_t          hsb_ap_enabled;
static uint32_t          hsb_ap_busy;
static uint32_t          hsb_ap_seq;
static uint32_t          hsb_cp_ready;
static uint32_t          hsb_suspended;
static uint32_t          hsb_reapply_pending;
static uint32_t          hsb_reapply_delay;
static uint32_t          hsb_boot_synced;
static uint32_t          hsb_sd_tick;
static uint32_t          hsb_sd_acc_ms;
static uint32_t          hsb_sd_inited;
static char              hsb_sd_last_d0;
static char              hsb_sd_last_d1;
static uint32_t          hsb_last_cp_status;
static uint32_t          hsb_remote_suppressed;
static hsb_config_file_t hsb_cfg;

static uint32_t hsb_want_suppress(const hsb_config_file_t *cfg) {
    if (cfg->magic != HSB_FILE_MAGIC || cfg->mode == HSB_MODE_OFF)
        return 0u;
    if (!ap_tmpfs_gate_is_armed())
        return 0u;
    return (ap_remote_app_active() != 0u) ? 1u : 0u;
}

static void hsb_cfg_defaults(hsb_config_file_t *f) {
    uint8_t *p = (uint8_t *)f;
    for (size_t i = 0u; i < sizeof(*f); i++) p[i] = 0u;
    f->magic            = HSB_FILE_MAGIC;
    f->version          = HSB_FILE_VERSION;
    f->size             = HSB_FILE_SIZE;
    f->mode             = HSB_MODE_OFF;
    f->flags            = 0u;
    f->ff_interval_ms   = HSB_FF_INTERVAL_DEFAULT_MS;
    f->apsc_interval_ms = HSB_APSC_INTERVAL_DEFAULT_MS;
    f->crc32            = ap_util_crc32((const uint8_t *)f + 16u, HSB_FILE_SIZE - 16u);
}

static int hsb_validate_cfg(const hsb_config_file_t *f) {
    if (f->magic != HSB_FILE_MAGIC || f->version != HSB_FILE_VERSION || f->size != HSB_FILE_SIZE)
        return 0;
    if (f->mode > HSB_MODE_MAX)
        return 0;
    if ((f->flags & ~HSB_FLAG_MASK) != 0u)
        return 0;
    if (f->ff_interval_ms < HSB_FF_INTERVAL_MIN_MS || f->ff_interval_ms > HSB_INTERVAL_MAX_MS)
        return 0;
    if (f->apsc_interval_ms < HSB_APSC_INTERVAL_MIN_MS || f->apsc_interval_ms > HSB_INTERVAL_MAX_MS)
        return 0;
    uint32_t calc = ap_util_crc32((const uint8_t *)f + 16u, HSB_FILE_SIZE - 16u);
    return (calc == f->crc32) ? 1 : 0;
}

static int hsb_cp_rpc(uint8_t op, uint32_t arg, uint32_t *out_val) {
    /* Main 6.19 STR safety: NEVER invoke blocking 0x035ed6e0 while CP is asleep/booting */
    if (!__atomic_load_n(&hsb_cp_ready, __ATOMIC_ACQUIRE))
        return 0;

    uint8_t req[20];
    uint8_t rep[12];
    for (unsigned i = 0u; i < sizeof(req); i++) req[i] = 0u;
    for (unsigned i = 0u; i < sizeof(rep); i++) rep[i] = 0u;

    uint32_t seq = __atomic_add_fetch(&hsb_ap_seq, 1u, __ATOMIC_RELAXED);
    /* Exact A7M4 appFw.so CMD 0x4000 wire header (matching og_fw_sync.c & ap_dcal_bridge.c):
     *   req[0]=5, req[1]=0, req[2..3]=0x4000, req[4..7]=0x8000xxxx,
     *   req[8..10]={0xFE,'S','B'}, req[11]=op, req[12..15]=arg, req[16..19]='HSB1'. */
    req[0] = 5u;
    ap_util_wr16_le(req + 2u, (uint16_t)HSB_CP_IPC_CMD);
    ap_util_wr32_le(req + 4u, 0x80000000u | (seq & 0x7FFFFFFFu));
    req[8]  = (uint8_t)(HSB_IPC_TAG24 & 0xFFu);
    req[9]  = (uint8_t)((HSB_IPC_TAG24 >> 8) & 0xFFu);
    req[10] = (uint8_t)((HSB_IPC_TAG24 >> 16) & 0xFFu);
    req[11] = op;
    ap_util_wr32_le(req + 12u, arg);
    ap_util_wr32_le(req + 16u, HSB_CP_MAGIC);

    (void)previous_cp_movie_format(HSB_CP_IPC_DEST, req, sizeof(req), HSB_CP_IPC_CMD, rep, sizeof(rep));
    if (ap_util_rd32_le(rep + 0u) != 0x40000001u || ap_util_rd32_le(rep + 4u) != ap_util_rd32_le(req + 4u))
        return 0;
    uint32_t val = ap_util_rd32_le(rep + 8u);
    if (out_val)
        *out_val = val;
    hsb_last_cp_status = val;
    return 1;
}

static int hsb_push_cfg_to_cp(const hsb_config_file_t *cfg) {
    uint32_t suppress = hsb_want_suppress(cfg);
    uint32_t v1 = 0u, v2 = 0u;
    uint32_t iv_arg = (uint32_t)cfg->ff_interval_ms | ((uint32_t)cfg->apsc_interval_ms << 16);
    uint32_t md_arg = suppress ? 0u : ((uint32_t)cfg->mode | ((uint32_t)cfg->flags << 8));

    if (!hsb_cp_rpc(HSB_OP_SET_INTERVALS, iv_arg, &v1) || v1 != HSB_STATUS_OK)
        return 0;
    if (!hsb_cp_rpc(HSB_OP_SET_MODE, md_arg, &v2) || v2 != HSB_STATUS_OK)
        return 0;
    hsb_remote_suppressed = suppress;
    return 1;
}

static int hsb_save_and_push(const hsb_config_file_t *next) {
    hsb_config_file_t staged = *next;
    staged.magic   = HSB_FILE_MAGIC;
    staged.version = HSB_FILE_VERSION;
    staged.size    = HSB_FILE_SIZE;
    staged.crc32   = ap_util_crc32((const uint8_t *)&staged + 16u, HSB_FILE_SIZE - 16u);
    if (!hsb_validate_cfg(&staged))
        return 0;
    if (!hsb_push_cfg_to_cp(&staged))
        return 0;
    hsb_cfg = staged;
    hsb_boot_synced = 1u;
    (void)ap_util_write_atomic_file(hsb_setting_tmp, hsb_setting_path, hsb_setting_dir,
                                    &hsb_cfg, sizeof(hsb_cfg), 0600, 1);
    return 1;
}

static int hsb_try_consume_sd_flag(char drive, const char *rel) {
    if (!drive)
        return 0;
    char path[48];
    ap_util_build_sd_path(path, drive, rel);

    void *h = 0;
    if (fsys_open_plt(path, &h, HSB_FSYS_O_RDONLY) != 0 || !h)
        return 0;
    (void)fsys_close_plt(h);
    (void)fsys_remove_plt(path);
    return 1;
}

/* ============================================================================
 * Public AP Control API (wired into v6.43 UI / og_movie_adapter_tick & STR hooks)
 * ============================================================================ */

void ap_hsb_enable(void) {
    if (hsb_cfg.magic != HSB_FILE_MAGIC)
        hsb_cfg_defaults(&hsb_cfg);
    __atomic_store_n(&hsb_ap_enabled, 1u, __ATOMIC_RELEASE);
}

/* Main 6.19 / 6.47 STR safety: matches ap_dcal_on_power_on / ap_dcal_on_cp_ready lifecycle.
 * Never invokes blocking previous_cp_movie_format (0x035ed6e0) while CP is asleep/booting! */
void ap_hsb_on_power_on(void) {
    __atomic_store_n(&hsb_suspended, 1u, __ATOMIC_RELEASE);
    __atomic_store_n(&hsb_cp_ready, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&hsb_reapply_delay, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&hsb_reapply_pending, 1u, __ATOMIC_RELEASE);
}

void ap_hsb_on_cp_ready(void) {
    __atomic_store_n(&hsb_suspended, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&hsb_cp_ready, 1u, __ATOMIC_RELEASE);
    __atomic_store_n(&hsb_reapply_pending, 1u, __ATOMIC_RELEASE);
    __atomic_store_n(&hsb_reapply_delay, 10u, __ATOMIC_RELEASE); /* 200 ms settle at 50 Hz */
    hsb_sd_inited = 0u;
    hsb_sd_acc_ms = 0u;
}

int ap_hsb_is_enabled(void) {
    return (__atomic_load_n(&hsb_ap_enabled, __ATOMIC_ACQUIRE) != 0u) ? 1 : 0;
}

int ap_hsb_is_idle(void) {
    if (!__atomic_load_n(&hsb_ap_enabled, __ATOMIC_ACQUIRE))
        return 1;
    if (__atomic_load_n(&hsb_suspended, __ATOMIC_ACQUIRE))
        return 1;
    if (!__atomic_load_n(&hsb_cp_ready, __ATOMIC_ACQUIRE))
        return 0;
    if (!hsb_boot_synced ||
        __atomic_load_n(&hsb_reapply_pending, __ATOMIC_ACQUIRE) != 0u ||
        __atomic_load_n(&hsb_reapply_delay, __ATOMIC_ACQUIRE) != 0u ||
        hsb_want_suppress(&hsb_cfg) != hsb_remote_suppressed)
        return 0;
    return 1;
}

void ap_hsb_on_cp_alive(void) {
    if (!__atomic_load_n(&hsb_cp_ready, __ATOMIC_ACQUIRE) &&
        !__atomic_load_n(&hsb_suspended, __ATOMIC_ACQUIRE)) {
        ap_hsb_on_cp_ready();
    }
}

uint32_t ap_hsb_get_mode(void) {
    if (hsb_cfg.magic != HSB_FILE_MAGIC)
        return HSB_MODE_OFF;
    return (uint32_t)hsb_cfg.mode;
}

uint32_t ap_hsb_get_flags(void) {
    if (hsb_cfg.magic != HSB_FILE_MAGIC)
        return 0u;
    return (uint32_t)hsb_cfg.flags;
}

int ap_hsb_set_mode(uint32_t mode, uint32_t flags) {
    if (mode > HSB_MODE_MAX || (flags & ~HSB_FLAG_MASK) != 0u)
        return 0;
    if (hsb_cfg.magic != HSB_FILE_MAGIC)
        hsb_cfg_defaults(&hsb_cfg);
    hsb_config_file_t next = hsb_cfg;
    next.mode  = (uint8_t)mode;
    next.flags = (uint8_t)flags;
    return hsb_save_and_push(&next);
}

int ap_hsb_set_intervals(uint32_t ff_ms, uint32_t apsc_ms) {
    if (ff_ms < HSB_FF_INTERVAL_MIN_MS || ff_ms > HSB_INTERVAL_MAX_MS ||
        apsc_ms < HSB_APSC_INTERVAL_MIN_MS || apsc_ms > HSB_INTERVAL_MAX_MS)
        return 0;
    if (hsb_cfg.magic != HSB_FILE_MAGIC)
        hsb_cfg_defaults(&hsb_cfg);
    hsb_config_file_t next = hsb_cfg;
    next.ff_interval_ms   = (uint16_t)ff_ms;
    next.apsc_interval_ms = (uint16_t)apsc_ms;
    return hsb_save_and_push(&next);
}

int ap_hsb_get_cp_status(uint32_t selector, uint32_t *out_val) {
    return hsb_cp_rpc(HSB_OP_GET_STATUS, selector, out_val);
}

int ap_hsb_write_snapshot(void) {
    if (!__atomic_load_n(&hsb_cp_ready, __ATOMIC_ACQUIRE))
        return 0;
    hsb_state_snap_t snap;
    snap.magic   = HSB_SNAP_MAGIC;
    snap.version = HSB_SNAP_VERSION;
    for (uint32_t i = 0u; i < HSB_SNAP_WORDS; i++) {
        uint32_t v = 0u;
        if (!hsb_cp_rpc(HSB_OP_GET_STATUS, i, &v))
            return 0;
        snap.words[i] = v;
    }
    snap.crc32 = ap_util_crc32((const uint8_t *)&snap, sizeof(snap) - sizeof(snap.crc32));
    return ap_util_write_atomic_file(hsb_state_tmp, hsb_state_path, 0, &snap, sizeof(snap), 0600, 1);
}

int ap_hsb_reset(void) {
    hsb_config_file_t def;
    hsb_cfg_defaults(&def);
    uint32_t val = 0u;
    if (!hsb_cp_rpc(HSB_OP_RESET, 0u, &val) || val != HSB_STATUS_OK)
        return 0;
    hsb_cfg = def;
    hsb_remote_suppressed = 0u;
    (void)ap_util_unlink(hsb_setting_path);
    return 1;
}

void ap_hsb_poll(void) {
    if (!__atomic_load_n(&hsb_ap_enabled, __ATOMIC_ACQUIRE))
        return;
    if (__atomic_exchange_n(&hsb_ap_busy, 1u, __ATOMIC_ACQ_REL) != 0u)
        return;

    /* Main 6.19 STR safety: strictly gate ALL CP IPC on hsb_cp_ready && settle delay == 0 */
    uint32_t cp_ready = __atomic_load_n(&hsb_cp_ready, __ATOMIC_ACQUIRE);
    if (!cp_ready) {
        hsb_sd_tick = 0u;
        __atomic_store_n(&hsb_ap_busy, 0u, __ATOMIC_RELEASE);
        return;
    }

    uint32_t delay = __atomic_load_n(&hsb_reapply_delay, __ATOMIC_ACQUIRE);
    if (delay > 0u) {
        __atomic_store_n(&hsb_reapply_delay, delay - 1u, __ATOMIC_RELEASE);
        hsb_sd_tick = 0u;
        __atomic_store_n(&hsb_ap_busy, 0u, __ATOMIC_RELEASE);
        return;
    }

    /* 1. One-time boot sync OR STR-wake reapply from /setting/hsb.bin (zero IPC when OFF & absent) */
    if (!hsb_boot_synced) {
        hsb_config_file_t disk;
        if (ap_util_read_exact_file(hsb_setting_path, &disk, sizeof(disk)) && hsb_validate_cfg(&disk)) {
            if (hsb_push_cfg_to_cp(&disk)) {
                hsb_cfg = disk;
                hsb_boot_synced = 1u;
                __atomic_store_n(&hsb_reapply_pending, 0u, __ATOMIC_RELEASE);
            } else {
                __atomic_store_n(&hsb_reapply_delay, 25u, __ATOMIC_RELEASE);
            }
        } else {
            hsb_cfg_defaults(&hsb_cfg);
            hsb_boot_synced = 1u; /* CP cold-boots OFF; zero unnecessary IPC! */
            __atomic_store_n(&hsb_reapply_pending, 0u, __ATOMIC_RELEASE);
        }
    } else if (__atomic_exchange_n(&hsb_reapply_pending, 0u, __ATOMIC_ACQ_REL)) {
        /* STR wake or RPC retry: ensure CP matches effective (possibly App-suppressed) mode/flags */
        if (hsb_cfg.magic == HSB_FILE_MAGIC && (hsb_cfg.mode != HSB_MODE_OFF || hsb_remote_suppressed)) {
            uint32_t want_sup  = hsb_want_suppress(&hsb_cfg);
            uint32_t eff_mode  = want_sup ? HSB_MODE_OFF : (uint32_t)hsb_cfg.mode;
            uint32_t eff_flags = want_sup ? 0u : (uint32_t)hsb_cfg.flags;
            uint32_t st0 = 0u;
            if (!hsb_cp_rpc(HSB_OP_GET_STATUS, 0u, &st0)) {
                __atomic_store_n(&hsb_reapply_pending, 1u, __ATOMIC_RELEASE);
                __atomic_store_n(&hsb_reapply_delay, 25u, __ATOMIC_RELEASE);
            } else if ((st0 & 0xFFu) != eff_mode || ((st0 >> 8) & 0xFFu) != eff_flags) {
                if (!hsb_push_cfg_to_cp(&hsb_cfg)) {
                    __atomic_store_n(&hsb_reapply_pending, 1u, __ATOMIC_RELEASE);
                    __atomic_store_n(&hsb_reapply_delay, 25u, __ATOMIC_RELEASE);
                }
            } else {
                hsb_remote_suppressed = want_sup;
            }
        }
    } else if (hsb_cfg.magic == HSB_FILE_MAGIC) {
        /* Auto-suppress HSB on CP while Creators' App / IEM / Transfer / PC Remote is connected
         * (falls back to stock continuous burst speed without altering hsb_cfg or /setting/hsb.bin),
         * and restore saved HSB config immediately on disconnect. */
        uint32_t want_sup = hsb_want_suppress(&hsb_cfg);
        if (want_sup != hsb_remote_suppressed) {
            int ok;
            if (want_sup) {
                uint32_t v = 0u;
                ok = (hsb_cp_rpc(HSB_OP_SET_MODE, 0u, &v) && v == HSB_STATUS_OK);
                if (ok)
                    hsb_remote_suppressed = 1u;
            } else {
                ok = hsb_push_cfg_to_cp(&hsb_cfg);
            }
            if (!ok) {
                __atomic_store_n(&hsb_reapply_pending, 1u, __ATOMIC_RELEASE);
                __atomic_store_n(&hsb_reapply_delay, 25u, __ATOMIC_RELEASE);
            }
        }
    }

    /* 2. Live SSH tmpfs control bridge (/tmp_wbshd/hsb.req -> /tmp_wbshd/hsb.rsp) */
    hsb_tmp_req_t req;
    if (ap_tmpfs_req_should_probe() &&
        ap_util_read_exact_file(hsb_req_path, &req, sizeof(req)) && req.magic == HSB_REQ_MAGIC) {
        ap_tmpfs_req_mark_handled();
        (void)ap_util_unlink(hsb_req_path);
        hsb_tmp_rsp_t rsp;
        rsp.magic  = HSB_RSP_MAGIC;
        rsp.seq    = req.seq;
        rsp.status = HSB_STATUS_ERR;
        rsp.value  = 0u;

        if (req.op == HSB_OP_SET_MODE) {
            int ok = ap_hsb_set_mode(req.arg & 0xFFu, (req.arg >> 8) & 0xFFu);
            rsp.status = ok ? HSB_STATUS_OK : HSB_STATUS_DENY;
            rsp.value  = hsb_last_cp_status;
        } else if (req.op == HSB_OP_SET_INTERVALS) {
            int ok = ap_hsb_set_intervals(req.arg & 0xFFFFu, (req.arg >> 16) & 0xFFFFu);
            rsp.status = ok ? HSB_STATUS_OK : HSB_STATUS_DENY;
            rsp.value  = hsb_last_cp_status;
        } else if (req.op == HSB_OP_GET_STATUS) {
            uint32_t v = 0u;
            int ok = ap_hsb_get_cp_status(req.arg, &v);
            rsp.status = ok ? HSB_STATUS_OK : HSB_STATUS_ERR;
            rsp.value  = v;
        } else if (req.op == HSB_OP_RESET) {
            int ok = ap_hsb_reset();
            rsp.status = ok ? HSB_STATUS_OK : HSB_STATUS_ERR;
            rsp.value  = hsb_last_cp_status;
        } else if (req.op == HSB_OP_SNAPSHOT) {
            int ok = ap_hsb_write_snapshot();
            rsp.status = ok ? HSB_STATUS_OK : HSB_STATUS_ERR;
            rsp.value  = ok ? (uint32_t)sizeof(hsb_state_snap_t) : 0u;
        }
        (void)ap_util_write_atomic_file(hsb_rsp_tmp, hsb_rsp_path, 0, &rsp, sizeof(rsp), 0600, 1);
    }

    /* 3. SD card trigger poll: instant on boot/STR/drive-change + 30 s fallback when gated,
     *    preserving legacy 150-tick counter for isolated standalone unit harnesses. */
    int do_sd_scan = 0;
    if (ap_tmpfs_gate_is_armed()) {
        do_sd_scan = ap_sd_poll_should_scan(&hsb_sd_acc_ms, &hsb_sd_inited,
                                            &hsb_sd_last_d0, &hsb_sd_last_d1, 0);
    } else if (++hsb_sd_tick >= 150u) {
        hsb_sd_tick = 0u;
        do_sd_scan = 1;
    }
    if (do_sd_scan) {
        char d0 = ap_util_slot_drive(0u);
        char d1 = ap_util_slot_drive(1u);
        if (d1 == d0) d1 = '\0';
        if (hsb_try_consume_sd_flag(d0, hsb_sd_rel_off) || hsb_try_consume_sd_flag(d1, hsb_sd_rel_off)) {
            (void)ap_hsb_reset();
        } else if (hsb_try_consume_sd_flag(d0, hsb_sd_rel_on) || hsb_try_consume_sd_flag(d1, hsb_sd_rel_on)) {
            (void)ap_hsb_set_mode(HSB_MODE_HIGH_SPEED, 0u);
        } else if (hsb_try_consume_sd_flag(d0, hsb_sd_rel_bol) || hsb_try_consume_sd_flag(d1, hsb_sd_rel_bol)) {
            (void)ap_hsb_set_mode(HSB_MODE_BOL2G_FAST, 0u);
        }
    }

    __atomic_store_n(&hsb_ap_busy, 0u, __ATOMIC_RELEASE);
}
