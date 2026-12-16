/*
 * Stage 0 + Stage 1/2 Display Color Calibration AP Bridge & Persistent Manager (AArch64 freestanding).
 *
 * Responsibilities (polled at 50 Hz from og_movie_adapter_tick() once ap_dcal_stage0_enable() is set):
 *   1. Boot / Resume Auto-Load: loads /setting/dcal.bin (712 B, magic 'DCL2', IEEE CRC32),
 *      uploads both LCD (L=0) and EVF (L=2) profiles to CP via CMD 0x4000 'DCAL', and commits live.
 *   2. Native SD Card Auto-Import & Reset (every ~3 s via Sony Fsys_Open/Read/Close/Rename/Remove):
 *      - Checks A:/PRIVATE/DCAL/dcal.bin, B:/PRIVATE/DCAL/dcal.bin, A:/DCAL/dcal.bin, B:/DCAL/dcal.bin:
 *        validates CRC32, atomically persists to /setting/dcal.bin, pushes live to CP, and renames
 *        SD file to *.applied so it imports once cleanly.
 *      - Checks A:/PRIVATE/DCAL/dcal_reset.txt (and B:/ / DCAL/ variants):
 *        removes /setting/dcal.bin, resets CP profiles live to factory, and deletes the reset flag.
 *   3. Live SSH tmpfs Bridge (/tmp_wbshd/dcal.req -> /tmp_wbshd/dcal.rsp):
 *      - Forwards CP ops 1..16 (Stage 0 + Stage 1/2) via Sony's mutex-serialized CMD 0x4000 'DCAL'.
 *      - Handles AP meta ops 0x100..0x104 (reload/save/delete /setting/dcal.bin, query AP state, bypass).
 *
 * 100% NON-DESTRUCTIVE: ZERO NV Backup writes!
 */
#include "og_sys.h"
#include "og_config.h"
#include "og_fw_sync.h"
#include "dcal_common.h"
#include <stddef.h>
#include <stdint.h>

extern uintptr_t previous_cp_movie_format(uintptr_t destination, const void *input, uintptr_t input_bytes,
                                          uintptr_t command, void *output, uintptr_t output_bytes);
extern int32_t fsys_open_plt(const char *path, void **out_handle, uint32_t mode);
extern int32_t fsys_read_plt(void *handle, void *buf, uint32_t len);
extern int32_t fsys_close_plt(void *handle);
extern int32_t fsys_remove_plt(const char *path);
extern int32_t fsys_rename_plt(const char *old_path, const char *new_path);

typedef struct {
    uint32_t op;
    uint32_t arg;
} dcal_op_t;

typedef struct {
    uint32_t  magic;
    uint32_t  seq;
    uint32_t  count;
    uint32_t  reserved;
    dcal_op_t ops[DCAL_MAX_OPS];
} dcal_req_file_t;

typedef struct {
    uint32_t status;
    uint32_t value;
} dcal_res_t;

typedef struct {
    uint32_t   magic;
    uint32_t   seq;
    uint32_t   count;
    uint32_t   ok_count;
    dcal_res_t results[DCAL_MAX_OPS];
} dcal_rsp_file_t;

static const char dcal_req_path[]        = "/tmp_wbshd/dcal.req";
static const char dcal_rsp_path[]        = "/tmp_wbshd/dcal.rsp";
static const char dcal_tmp_path[]        = "/tmp_wbshd/dcal.rsp.tmp";
static const char dcal_save_tmp_path[]   = "/tmp_wbshd/dcal_save.bin";
static const char dcal_setting_dir[]     = "/setting";
static const char dcal_setting_path[]    = "/setting/dcal.bin";
static const char dcal_setting_tmp[]     = "/setting/dcal.tmp";

static uint32_t dcal_enabled;
static uint32_t dcal_busy;
static uint32_t dcal_seq;
static uint32_t dcal_boot_loaded;
static uint32_t dcal_sd_tick;
static uint32_t dcal_cp_ready;
static uint32_t dcal_reapply_pending;
static uint32_t dcal_reapply_delay;
static uint32_t dcal_ap_loaded_ok;
static uint32_t dcal_sd_import_count;
static uint32_t dcal_sd_reset_count;
static uint32_t dcal_cp_push_count;
static dcal_req_file_t dcal_req_buf;
static dcal_rsp_file_t dcal_rsp_buf;
static dcal_file_t     dcal_file_buf;

/* Lock-free UI -> Worker mailbox (serialized on ap_dcal_stage0_poll thread, zero UI blocking) */
#define DCAL_MB_NONE  0u
#define DCAL_MB_LIVE  1u
#define DCAL_MB_SAVE  2u
#define DCAL_MB_RESET 3u

static uint32_t    dcal_ui_mb_lock;
static uint32_t    dcal_ui_mb_cmd;
static uint32_t    dcal_ui_mb_dirty;
static dcal_file_t dcal_ui_mb_file;
static uint32_t    dcal_ui_mb_seq;
static uint32_t    dcal_ui_mb_done_seq;
static int32_t     dcal_ui_mb_last_rc;

static inline long dcal_unlink(const char *path) {
    register long x0 __asm__("x0") = OG_AT_FDCWD;
    register long x1 __asm__("x1") = (long)path;
    register long x2 __asm__("x2") = 0;
    register long x8 __asm__("x8") = 35; /* __NR_unlinkat */
    __asm__ volatile ("svc #0" : "+r"(x0) : "r"(x1), "r"(x2), "r"(x8) : "memory");
    return x0;
}

static inline void dcal_wr16(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
}

static inline void dcal_wr32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static inline uint32_t dcal_rd32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint32_t dcal_crc32(const uint8_t *data, size_t len) {
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = 0; i < len; i++) {
        crc ^= (uint32_t)data[i];
        for (unsigned b = 0; b < 8u; b++)
            crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
    }
    return ~crc;
}

static int dcal_validate_file(const dcal_file_t *f) {
    if (f->magic != DCAL_FILE_MAGIC || f->version != DCAL_FILE_VERSION || f->size != DCAL_FILE_SIZE)
        return 0;
    const uint8_t *raw = (const uint8_t *)f;
    return (dcal_crc32(raw + 16u, DCAL_FILE_SIZE - 16u) == f->crc32) ? 1 : 0;
}

static int dcal_cp_rpc(uint8_t op, uint32_t arg, uint32_t *out_val) {
    uint8_t req[20];
    uint8_t rep[12];
    for (unsigned i = 0; i < sizeof(req); i++) req[i] = 0;
    for (unsigned i = 0; i < sizeof(rep); i++) rep[i] = 0;

    uint32_t seq = __atomic_add_fetch(&dcal_seq, 1u, __ATOMIC_RELAXED);
    /* Match stock appFw.so 0x35f8bb8..0x35f8bd4 & og_fw_sync.c wire header:
     *   req[0]=5 (AP->CP request), req[1]=0, req[2..3]=0x4000, req[4..7]=0x8000xxxx.
     *   CP replies with rep[0]=1 (0x40000001), rep[4..7]=req[4..7], rep[8..11]=val. */
    dcal_wr16(req + 0, 5u);
    dcal_wr16(req + 2, (uint16_t)OG_CP_IPC_CMD);
    dcal_wr32(req + 4, 0x80000000u | (seq & 0x7FFFFFFFu));
    req[8] = 0xFEu;
    req[9] = 0x44u;  /* 'D' */
    req[10] = 0x43u; /* 'C' */
    req[11] = op;
    dcal_wr32(req + 12, arg);
    dcal_wr32(req + 16, DCAL_CP_MAGIC);

    (void)previous_cp_movie_format(OG_CP_IPC_DEST, req, sizeof(req), OG_CP_IPC_CMD, rep, sizeof(rep));
    if (dcal_rd32(rep) != 0x40000001u || dcal_rd32(rep + 4) != dcal_rd32(req + 4))
        return -1;
    if (out_val)
        *out_val = dcal_rd32(rep + 8);
    return 0;
}

static int dcal_push_lcd_delta_to_cp(uint32_t master_en, const dcal_profile_t *p, uint32_t dirty) {
    uint32_t val = 0u;
    uint32_t eff_flags = master_en ? (p->flags & 0x3Fu) : 0u;

    if (dirty & DCAL_DIRTY_GAIN) {
        for (uint32_t c = 0u; c < 3u; c++) {
            uint32_t g = p->gain_q8[c];
            if (g > 512u) g = 256u;
            if (dcal_cp_rpc(DCAL_OP_SET_GAIN, (c << 16) | g, &val) != 0 || val != DCAL_STATUS_OK)
                return -1;
        }
    }
    if (dirty & DCAL_DIRTY_MTX2) {
        for (uint32_t i = 0u; i < 9u; i++) {
            uint32_t u16_bits = (uint32_t)(uint16_t)p->mtx2[i];
            if (dcal_cp_rpc(DCAL_OP_SET_MTX2, (i << 16) | u16_bits, &val) != 0 || val != DCAL_STATUS_OK)
                return -1;
        }
    }
    if ((dirty & DCAL_DIRTY_GAMMA) && (eff_flags & (DCAL_F_GAMMA_DIRECT | DCAL_F_GAMMA_SCALE))) {
        for (uint32_t c = 0u; c < 3u; c++) {
            for (uint32_t i = 0u; i < 49u; i += 2u) {
                uint32_t v0 = (uint32_t)(p->gamma[c][i] & 0x7FFu);
                uint32_t v1 = (i + 1u < 49u) ? (uint32_t)(p->gamma[c][i + 1u] & 0x7FFu) : 0u;
                uint32_t packed = (c << 28) | (i << 22) | (v0 << 11) | v1;
                if (dcal_cp_rpc(DCAL_OP_SET_GAMMA_PAIR, packed, &val) != 0 || val != DCAL_STATUS_OK)
                    return -1;
            }
        }
    }
    if (dirty & DCAL_DIRTY_FLAGS) {
        if (dcal_cp_rpc(DCAL_OP_SET_FLAGS, eff_flags, &val) != 0 || val != DCAL_STATUS_OK)
            return -1;
    }
    if (dcal_cp_rpc(DCAL_OP_COMMIT, 0u, &val) != 0 || val != DCAL_STATUS_OK)
        return -1;
    dcal_cp_push_count++;
    return 0;
}

static int dcal_push_file_to_cp(const dcal_file_t *f) {
    /* Main 6.06: LCD-only calibration (disp=0). EVF (disp=2) stays 100% factory stock. */
    return dcal_push_lcd_delta_to_cp(f->master_enable, &f->lcd, DCAL_DIRTY_ALL);
}

static int dcal_read_exact_linux(const char *path, void *buf, size_t len) {
    uint8_t extra = 0u;
    long fd = og_openat(path, OG_O_RDONLY | OG_O_CLOEXEC, 0);
    if (fd < 0)
        return 0;
    long n = og_read(fd, buf, len);
    long more = og_read(fd, &extra, 1u);
    long cl = og_close(fd);
    return (n == (long)len && more == 0 && cl == 0) ? 1 : 0;
}

static int dcal_atomic_save_setting(const dcal_file_t *f) {
    long fd = og_openat(dcal_setting_tmp, OG_O_WRONLY | OG_O_CREAT | OG_O_TRUNC | OG_O_CLOEXEC, 0600);
    if (fd < 0)
        return -1;
    long n = og_write(fd, f, sizeof(*f));
    long sy = og_fsync(fd);
    long cl = og_close(fd);
    if (n != (long)sizeof(*f) || sy != 0 || cl != 0 || og_rename(dcal_setting_tmp, dcal_setting_path) != 0)
        return -1;
    long dfd = og_openat(dcal_setting_dir, OG_O_RDONLY | OG_O_CLOEXEC, 0);
    if (dfd >= 0) {
        (void)og_fsync(dfd);
        (void)og_close(dfd);
    }
    return 0;
}

static int dcal_load_and_push_setting(void) {
    if (!dcal_read_exact_linux(dcal_setting_path, &dcal_file_buf, sizeof(dcal_file_buf)))
        return 0;
    if (!dcal_validate_file(&dcal_file_buf))
        return -1;
    if (dcal_push_file_to_cp(&dcal_file_buf) != 0)
        return -2;
    dcal_ap_loaded_ok = 1u;
    return 1;
}

static int dcal_read_exact_fsys(const char *path, void *buf, uint32_t len) {
    void *handle = 0;
    if (fsys_open_plt(path, &handle, 1u) != 0 || !handle)
        return 0;
    int32_t got = fsys_read_plt(handle, buf, len);
    uint8_t extra = 0u;
    int32_t more = (got == (int32_t)len) ? fsys_read_plt(handle, &extra, 1u) : -1;
    (void)fsys_close_plt(handle);
    return (got == (int32_t)len && more == 0) ? 1 : 0;
}

static int dcal_exists_fsys(const char *path) {
    void *handle = 0;
    if (fsys_open_plt(path, &handle, 1u) != 0 || !handle)
        return 0;
    (void)fsys_close_plt(handle);
    return 1;
}

static void dcal_poll_sd_import(void) {
    static const char reset_paths[4][36] = {
        "A:/PRIVATE/DCAL/dcal_reset.txt",
        "B:/PRIVATE/DCAL/dcal_reset.txt",
        "A:/DCAL/dcal_reset.txt",
        "B:/DCAL/dcal_reset.txt",
    };
    static const char import_paths[4][36] = {
        "A:/PRIVATE/DCAL/dcal.bin",
        "B:/PRIVATE/DCAL/dcal.bin",
        "A:/DCAL/dcal.bin",
        "B:/DCAL/dcal.bin",
    };
    static const char applied_paths[4][40] = {
        "A:/PRIVATE/DCAL/dcal.bin.applied",
        "B:/PRIVATE/DCAL/dcal.bin.applied",
        "A:/DCAL/dcal.bin.applied",
        "B:/DCAL/dcal.bin.applied",
    };

    /* Emergency / user SD reset takes priority */
    for (unsigned i = 0u; i < 4u; i++) {
        if (dcal_exists_fsys(reset_paths[i])) {
            uint32_t val = 0u;
            (void)dcal_unlink(dcal_setting_path);
            (void)dcal_cp_rpc(DCAL_OP_RESET_PROFILE, 3u, &val);
            (void)fsys_remove_plt(reset_paths[i]);
            dcal_ap_loaded_ok = 0u;
            dcal_sd_reset_count++;
            return;
        }
    }

    /* Auto-import valid dcal.bin from SD slot 1 (A:) or slot 2 (B:) */
    for (unsigned i = 0u; i < 4u; i++) {
        if (dcal_read_exact_fsys(import_paths[i], &dcal_file_buf, sizeof(dcal_file_buf))) {
            if (dcal_validate_file(&dcal_file_buf)) {
                if (dcal_atomic_save_setting(&dcal_file_buf) == 0 &&
                    dcal_push_file_to_cp(&dcal_file_buf) == 0) {
                    (void)fsys_remove_plt(applied_paths[i]);
                    (void)fsys_rename_plt(import_paths[i], applied_paths[i]);
                    dcal_ap_loaded_ok = 1u;
                    dcal_sd_import_count++;
                }
            }
            return;
        }
    }
}

static int dcal_handle_ap_meta(uint32_t op, uint32_t arg, uint32_t *out_val) {
    uint32_t cp_val = 0u;
    switch (op) {
    case DCAL_AP_RELOAD_SETTING: {
        int r = dcal_load_and_push_setting();
        *out_val = (r > 0) ? DCAL_STATUS_OK : (r == 0 ? 0xDC000000u : DCAL_STATUS_ERR);
        return 0;
    }
    case DCAL_AP_SAVE_TMP_SETTING: {
        if (!dcal_read_exact_linux(dcal_save_tmp_path, &dcal_file_buf, sizeof(dcal_file_buf))) {
            *out_val = DCAL_STATUS_ERR;
            return 0;
        }
        (void)dcal_unlink(dcal_save_tmp_path);
        if (!dcal_validate_file(&dcal_file_buf) ||
            dcal_atomic_save_setting(&dcal_file_buf) != 0 ||
            dcal_push_file_to_cp(&dcal_file_buf) != 0) {
            *out_val = DCAL_STATUS_ERR;
            return 0;
        }
        dcal_ap_loaded_ok = 1u;
        *out_val = DCAL_STATUS_OK;
        return 0;
    }
    case DCAL_AP_DELETE_SETTING:
        (void)dcal_unlink(dcal_setting_path);
        (void)dcal_cp_rpc(DCAL_OP_RESET_PROFILE, 3u, &cp_val);
        dcal_ap_loaded_ok = 0u;
        *out_val = DCAL_STATUS_OK;
        return 0;
    case DCAL_AP_GET_STATE:
        *out_val = ((dcal_ap_loaded_ok & 1u) << 31) |
                   ((dcal_boot_loaded & 1u) << 30) |
                   ((dcal_sd_import_count & 0x3Fu) << 16) |
                   ((dcal_sd_reset_count & 0x3Fu) << 8) |
                   (dcal_cp_push_count & 0xFFu);
        return 0;
    case DCAL_AP_SET_BYPASS:
        if (dcal_cp_rpc(DCAL_OP_SET_FLAGS, (3u << 24) | (arg ? DCAL_F_BYPASS : 0u), &cp_val) == 0) {
            *out_val = cp_val;
            return 0;
        }
        *out_val = DCAL_STATUS_ERR;
        return -1;
    default:
        *out_val = DCAL_STATUS_ERR;
        return -1;
    }
}

static void dcal_mb_lock(void) {
    while (__atomic_exchange_n(&dcal_ui_mb_lock, 1u, __ATOMIC_ACQUIRE)) {}
}

static void dcal_mb_unlock(void) {
    __atomic_store_n(&dcal_ui_mb_lock, 0u, __ATOMIC_RELEASE);
}

/* Called by ap_dcal_ui.c when opening overlay: returns 1 if valid calibration exists, 0 if stock. */
int ap_dcal_bridge_get_loaded(dcal_file_t *out) {
    if (!out) return 0;
    dcal_mb_lock();
    int loaded = 0;
    if (dcal_ui_mb_cmd == DCAL_MB_RESET) {
        loaded = 0;
    } else if (dcal_ui_mb_cmd == DCAL_MB_LIVE || dcal_ui_mb_cmd == DCAL_MB_SAVE) {
        *out = dcal_ui_mb_file;
        loaded = 1;
    } else if (dcal_ap_loaded_ok != 0u) {
        *out = dcal_file_buf;
        loaded = 1;
    }
    dcal_mb_unlock();
    return loaded;
}

/* Called by ap_dcal_ui.c on slider/chip interaction (non-blocking, coalesced at 50 Hz on worker thread). */
uint32_t ap_dcal_bridge_post_live(const dcal_file_t *f, uint32_t dirty_mask) {
    if (!f) return 0u;
    dcal_mb_lock();
    dcal_ui_mb_file = *f;
    if (dcal_ui_mb_cmd == DCAL_MB_LIVE)
        dcal_ui_mb_dirty |= dirty_mask;
    else
        dcal_ui_mb_dirty = dirty_mask;
    if (dcal_ui_mb_cmd != DCAL_MB_SAVE)
        dcal_ui_mb_cmd = DCAL_MB_LIVE;
    uint32_t seq = ++dcal_ui_mb_seq;
    dcal_mb_unlock();
    return seq;
}

uint32_t ap_dcal_bridge_post_save(const dcal_file_t *f) {
    if (!f) return 0u;
    dcal_mb_lock();
    dcal_ui_mb_file = *f;
    dcal_ui_mb_dirty = DCAL_DIRTY_ALL;
    dcal_ui_mb_cmd = DCAL_MB_SAVE;
    uint32_t seq = ++dcal_ui_mb_seq;
    dcal_mb_unlock();
    return seq;
}

uint32_t ap_dcal_bridge_post_reset(void) {
    dcal_mb_lock();
    dcal_ui_mb_cmd = DCAL_MB_RESET;
    dcal_ui_mb_dirty = DCAL_DIRTY_ALL;
    uint32_t seq = ++dcal_ui_mb_seq;
    dcal_mb_unlock();
    return seq;
}

static void dcal_drain_ui_mailbox(void) {
    uint32_t cmd = 0u, dirty = 0u, seq = 0u;
    dcal_file_t f;
    dcal_mb_lock();
    cmd = dcal_ui_mb_cmd;
    if (cmd != DCAL_MB_NONE) {
        dirty = dcal_ui_mb_dirty;
        seq = dcal_ui_mb_seq;
        f = dcal_ui_mb_file;
        dcal_ui_mb_cmd = DCAL_MB_NONE;
        dcal_ui_mb_dirty = 0u;
    }
    dcal_mb_unlock();
    if (cmd == DCAL_MB_NONE)
        return;

    int rc = -1;
    if (cmd == DCAL_MB_RESET) {
        uint32_t val = 0u;
        (void)dcal_unlink(dcal_setting_path);
        rc = (dcal_cp_rpc(DCAL_OP_RESET_PROFILE, 0u, &val) == 0 && val == DCAL_STATUS_OK) ? 0 : -1;
        dcal_mb_lock();
        dcal_ap_loaded_ok = 0u;
        dcal_mb_unlock();
    } else {
        f.magic = DCAL_FILE_MAGIC;
        f.version = DCAL_FILE_VERSION;
        f.size = DCAL_FILE_SIZE;
        f.crc32 = dcal_crc32((const uint8_t *)&f + 16u, DCAL_FILE_SIZE - 16u);
        if (cmd == DCAL_MB_SAVE) {
            if (dcal_atomic_save_setting(&f) == 0 &&
                dcal_push_lcd_delta_to_cp(f.master_enable, &f.lcd, DCAL_DIRTY_ALL) == 0) {
                dcal_mb_lock();
                dcal_file_buf = f;
                dcal_ap_loaded_ok = 1u;
                dcal_mb_unlock();
                rc = 0;
            }
        } else {
            if (dcal_push_lcd_delta_to_cp(f.master_enable, &f.lcd, dirty) == 0) {
                dcal_mb_lock();
                dcal_file_buf = f;
                dcal_ap_loaded_ok = 1u;
                dcal_mb_unlock();
                rc = 0;
            }
        }
    }
    __atomic_store_n(&dcal_ui_mb_last_rc, (int32_t)rc, __ATOMIC_RELEASE);
    __atomic_store_n(&dcal_ui_mb_done_seq, seq, __ATOMIC_RELEASE);
}

void ap_dcal_stage0_enable(void) {
    __atomic_store_n(&dcal_enabled, 1u, __ATOMIC_RELEASE);
}

/* Main 6.19: Event-driven CP readiness & STR-wake reapply (replaces blind 0.5 s CMD 0x4000 polling).
 * Never issues blocking ap_infra_exec_wait (0x035ed6e0) during cold-boot early init, STR suspend,
 * or STR resume before Sony's own CMD 0x4000 receives 0xf000 from an awake CP! */
void ap_dcal_on_power_on(void) {
    __atomic_store_n(&dcal_cp_ready, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&dcal_reapply_delay, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&dcal_reapply_pending, 1u, __ATOMIC_RELEASE);
}

void ap_dcal_on_cp_ready(void) {
    __atomic_store_n(&dcal_cp_ready, 1u, __ATOMIC_RELEASE);
    __atomic_store_n(&dcal_reapply_pending, 1u, __ATOMIC_RELEASE);
    __atomic_store_n(&dcal_reapply_delay, 10u, __ATOMIC_RELEASE); /* 200 ms settle at 50 Hz */
}

void ap_dcal_stage0_poll(void) {
    if (!__atomic_load_n(&dcal_enabled, __ATOMIC_ACQUIRE))
        return;
    if (__atomic_exchange_n(&dcal_busy, 1u, __ATOMIC_ACQ_REL))
        return;

    /* 1. Event-driven boot auto-load & STR-wake one-shot reapply (strictly gated on dcal_cp_ready) */
    uint32_t cp_ready = __atomic_load_n(&dcal_cp_ready, __ATOMIC_ACQUIRE);
    if (cp_ready) {
        uint32_t delay = __atomic_load_n(&dcal_reapply_delay, __ATOMIC_ACQUIRE);
        if (delay > 0u) {
            __atomic_store_n(&dcal_reapply_delay, delay - 1u, __ATOMIC_RELEASE);
        } else if (!dcal_boot_loaded) {
            int r = dcal_load_and_push_setting();
            /* Mark done if file absent (0) or loaded (>0) or corrupt (-1); retry only if CP IPC failed (-2) */
            if (r != -2) {
                dcal_boot_loaded = 1u;
                __atomic_store_n(&dcal_reapply_pending, 0u, __ATOMIC_RELEASE);
            } else {
                __atomic_store_n(&dcal_reapply_delay, 25u, __ATOMIC_RELEASE);
            }
        } else if (__atomic_exchange_n(&dcal_reapply_pending, 0u, __ATOMIC_ACQ_REL)) {
            if (dcal_ap_loaded_ok &&
                dcal_file_buf.master_enable && (dcal_file_buf.lcd.flags & DCAL_F_ENABLE)) {
                uint32_t live_cnt = 1u;
                if (dcal_cp_rpc(DCAL_OP_GET_STATUS, 2u, &live_cnt) == 0) {
                    if (live_cnt == 0u)
                        (void)dcal_push_file_to_cp(&dcal_file_buf);
                } else {
                    __atomic_store_n(&dcal_reapply_pending, 1u, __ATOMIC_RELEASE);
                    __atomic_store_n(&dcal_reapply_delay, 25u, __ATOMIC_RELEASE);
                }
            }
        }
    }

    /* 1b. Drain live/save/reset commands posted by the Playback LCD Calibration UI */
    dcal_drain_ui_mailbox();

    /* 2. Periodic SD card auto-import / reset check (~every 3 s at 50 Hz, only once CP is ready) */
    if (cp_ready) {
        if (++dcal_sd_tick >= 150u) {
            dcal_sd_tick = 0u;
            dcal_poll_sd_import();
        }
    } else {
        dcal_sd_tick = 0u;
    }

    /* 3. Fast tmpfs SSH bridge poll (/tmp_wbshd/dcal.req -> /tmp_wbshd/dcal.rsp) */
    long fd = og_openat(dcal_req_path, OG_O_RDONLY | OG_O_CLOEXEC, 0);
    if (fd >= 0) {
        long n = og_read(fd, &dcal_req_buf, sizeof(dcal_req_buf));
        (void)og_close(fd);
        (void)dcal_unlink(dcal_req_path);

        if (n >= 16L && dcal_req_buf.magic == DCAL_REQ_MAGIC &&
            dcal_req_buf.count >= 1u && dcal_req_buf.count <= DCAL_MAX_OPS &&
            n >= (long)(16u + dcal_req_buf.count * 8u)) {
            uint32_t cnt = dcal_req_buf.count;
            uint32_t ok_cnt = 0u;
            dcal_rsp_buf.magic = DCAL_RSP_MAGIC;
            dcal_rsp_buf.seq = dcal_req_buf.seq;
            dcal_rsp_buf.count = cnt;
            for (uint32_t i = 0u; i < cnt; i++) {
                uint32_t op = dcal_req_buf.ops[i].op;
                uint32_t arg = dcal_req_buf.ops[i].arg;
                uint32_t val = 0u;
                int rc = (op >= 0x100u)
                    ? dcal_handle_ap_meta(op, arg, &val)
                    : dcal_cp_rpc((uint8_t)(op & 0xFFu), arg, &val);
                dcal_rsp_buf.results[i].status = (rc == 0) ? 0u : 0xFFFFFFFFu;
                dcal_rsp_buf.results[i].value = val;
                if (rc == 0) ok_cnt++;
            }
            dcal_rsp_buf.ok_count = ok_cnt;
            unsigned long out_bytes = 16ul + (unsigned long)cnt * 8ul;
            long wfd = og_openat(dcal_tmp_path, OG_O_WRONLY | OG_O_CREAT | OG_O_TRUNC | OG_O_CLOEXEC, 0644);
            if (wfd >= 0) {
                (void)og_write(wfd, &dcal_rsp_buf, out_bytes);
                (void)og_close(wfd);
                (void)og_rename(dcal_tmp_path, dcal_rsp_path);
            }
        }
    }

    __atomic_store_n(&dcal_busy, 0u, __ATOMIC_RELEASE);
}
