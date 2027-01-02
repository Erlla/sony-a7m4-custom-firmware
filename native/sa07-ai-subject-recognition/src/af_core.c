/*
 * Ported from xcsilent/a7iv-video-extensions (commit 9afeaf8, Apache-2.0).
 * Modification notice (Apache-2.0 Section 4(b)):
 *   - Adapted a7iv_plugin_init() readiness check to validate bridge->magic == A7IV_AP_RAW_BRIDGE_MAGIC
 *     for Stage 1C PH[28] integration (removing dependency on xcsilent ext_state at 0x08F60000).
 */
/*
 * ILCE-7M4 Monolithic Custom AF Subject Model Plugin (/usr/lib/libaf.so or /log/libaf.so).
 *
 * Loaded once at boot by liba7iv_loader.so via a7iv_plugin_init(appfw_base, bridge)
 * (after "rawrec" and "clk").
 *
 * Key architecture guarantees (verified against official 6.02 appFw.so & CPAPP-B.BIN):
 *   - Pure C11, linked strictly against libc / libpthread / libdl (GLIBC <= 2.25),
 *     zero .init_array / .fini_array constructors, zero appFw.so ROM edits, zero RELRO hooks.
 *   - Native Subject Detection integration (Tier 1):
 *       * Wraps stock Subject Detection (raw_page=537 / ui_id=525, 0x0591C7E0) via
 *         a7iv_rb_map_replace_ptr, appending up to 16 imported .afm models directly inside
 *         the stock list (Human / Animal / Bird / <Custom Models...>).
 *       * Main Menu, Live View Fn menu, and Custom Key Subject Detection all share
 *         MAP_PAGES[537] automatically without extra Fn/RELRO patches.
 *       * Chains bridge->on_layout_clk to insert only Manage AF Models (1581) after 525.
 *   - Dual-host automatic routing (AED2 + BED coexistence):
 *       * AED2 (host_slot=4, 4 files: aed2_dic1/2 + aed2_dica/b_s2f) -> Animal (Target=1)
 *       * BED  (host_slot=1, 2 files: bed_dic1/2)                    -> Bird   (Target=2)
 *       * Selecting stock Human/Animal/Bird cleanly unmounts & reloads stock dictionaries.
 *   - AFM1 v1 256-byte header + optional AFMI (70x60 RGBA4444 dual-palette icon),
 *     AFML (34 official A7 IV camera languages), and AFMX (4B-aligned TLV metadata).
 *   - Dynamic string interception via non-RELRO RW .got.plt slot 0x05A580B0
 *     (TextSprite::setString(uint)), resolving real symbol via dlsym() first.
 *   - UI-thread-only Sony GRM 70x60 icon hot-loading (AFMI file icon -> optional stock icon
 *     -> Sony-style synthesized box badge from badge[4] / default_name) with atomic publish-
 *     before-destroy and negative cache.
 *   - On-demand condvar background worker thread executes all blocking I/O, tmpfs staging
 *     (/tmp_wbshd/af_active/), bind mounts, and unlocked two-step CP unload->bind->load.
 */

#define _GNU_SOURCE
#include <dirent.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <time.h>
#include <unistd.h>

#include "af_abi.h"
#include "raw_bridge_abi.h"
#include "a7iv_plugin_abi.h"
#include "a7iv_sony_menu.h"

#pragma GCC visibility push(hidden)

#define AF_PLUGIN_VERSION           1u
#define AF_RESTR_ENABLED            4230u

#define AF_IMPORT_ROWS_MAX          (1u + A7IV_AF_MAX_CARD_FILES) /* row 0=hidden status, 1..32=files */
#define AF_DELETE_ROWS_MAX          (2u + A7IV_AF_MAX_MODELS)     /* row 0=hidden status, 1=Delete All, 2..17=models */

/* Official 6.02 AP menu / property / UI addresses (verified in clk_core.c & IDA) */
#define AF_LANG_VA                  0x07FF05A0u
#define AF_SUBMENU_TPL_VA           0x05928A50u
#define AF_INSERT_SUBMENU_VA        0x01CD148Cu
#define AF_INSERT_CAT_VA            0x01CD16E0u
#define AF_INSERT_GRP_VA            0x01CD1B88u
#define AF_MAP_SUBMENU_VA           0x07614268u
#define AF_MODEL_LOCK_VA            0x02EE71E8u
#define AF_MODEL_UNLOCK_VA          0x02EE6EC4u
#define AF_PROP939_VAL_VA           0x028F17D8u
#define AF_PROP939_SHADOW_VA        0x028F17ECu
#define AF_PROP946_VAL_VA           0x028F18F0u
#define AF_PROP946_SHADOW_VA        0x028F1904u
#define AF_TX_BEGIN_VA              0x0221C9C4u
#define AF_TX_END_VA                0x0221C9E8u
#define AF_PROP946_COMMIT_VA        0x0221CD00u
#define AF_PROP939_COMMIT_VA        0x0221CD34u
#define AF_PROP946_SET_PTR_VA       0x0221DAD8u
#define AF_PROP939_SET_PTR_VA       0x0221DBCCu
#define AF_MEDIA_ID_BASE_VA         0x07FDB188u
#define AF_UI_NOTIFY_VA             0x01F02684u

/* Verified Touch OSD / Custom Key 1373 helpers (IDA sub_1BE40D0 & sub_1BD8B08) */
#define AF_TOUCH_BUSY_PTR_VA        0x01B8CBF4u
#define AF_TOUCH_OPEN_SCR_VA        0x01B94CF4u
#define AF_CKEY_BUSY1_PTR_VA        0x01B8C4ACu
#define AF_CKEY_BUSY2_PTR_VA        0x01B8C4C4u
#define AF_CKEY_GUARD_VA            0x01B8AB44u
#define AF_CKEY_PRE_TOAST_VA        0x01BA08DCu
#define AF_CKEY_OPEN_SCR_VA         0x01B8ED18u
#define AF_SCR_TOGGLE_FEEDBACK      808u
#define AF_SCR_NONE                 1231u
#define AF_UI_SWITCH_SUBJ           1373u

/* Wait time after switching Subject Detection out of Animal/Bird so CP completes unload */
#define AF_CP_UNLOAD_WAIT_US        220000u

typedef void     (*af_set_str_id_fn)(void *sprite, uint32_t str_id);
typedef void     (*af_set_str_text_fn)(void *sprite, const char *text);
typedef void     (*af_on_layout_fn)(uint32_t *layout_buf);
typedef uint32_t (*fsys_get_mount_drives_fn)(void);
typedef int      (*fsys_find_first_fn)(const char *pattern, uint8_t attr_mask, void *find_buf);
typedef int      (*fsys_find_next_fn)(void *find_buf);
typedef int      (*fsys_open_fn)(const char *path, uint64_t *fd_out, int flags);
typedef int      (*fsys_seek_fn)(uint64_t fd, int64_t offset, int whence, uint64_t *out_pos);
typedef int32_t  (*fsys_read_fn)(uint64_t fd, void *buf, uint32_t size);
typedef int      (*fsys_close_fn)(uint64_t fd);

typedef struct {
    void                     *dl_fsys;
    void                     *dl_mpr;
    fsys_get_mount_drives_fn  get_drives;
    fsys_find_first_fn        find_first;
    fsys_find_next_fn         find_next;
    fsys_open_fn              open_fn;
    fsys_seek_fn              seek_fn;
    fsys_read_fn              read_fn;
    fsys_close_fn             close_fn;
    const void               *mpr_msidconv;
    int                       fsys_ok;
} af_fsys_api_t;

typedef struct {
    char     filename[64];
    char     default_name[A7IV_AFM_NAME_BYTES];
    char     default_desc[A7IV_AFM_DESC_BYTES];
    char     disp_name[A7IV_AFM_NAME_BYTES];   /* Resolved for current camera language */
    char     disp_desc[A7IV_AFM_DESC_BYTES];   /* Resolved for current camera language */
    char     badge[A7IV_AFM_BADGE_BYTES];
    char     full_path[256];
    uint32_t total_size;
    uint32_t header_crc32;
    uint32_t icon_offset;
    uint32_t icon_crc32;
    uint32_t i18n_offset;
    uint32_t i18n_size;
    uint16_t flags;
    uint8_t  host_slot;
    uint8_t  section_count;
    uint8_t  subject_class;
    uint8_t  has_icon;
    uint8_t  has_i18n;
    uint8_t  via_fsys;
    uint8_t  switch_enabled;                   /* 1=included in 1373 cycle (526 checkbox), default 1 */
} af_model_entry_t;

typedef struct {
    uint8_t  img_lcd_off[128];
    uint8_t  img_evf_on[128];
    uint8_t  img_evf_off[128];
    uint32_t res_lcd_off;
    uint32_t res_evf_on;
    uint32_t res_evf_off;
    uint32_t icon_crc32;
    uint8_t  is_synth;
    uint8_t  has_lcd_off;
    uint8_t  has_evf_on;
    uint8_t  has_evf_off;
} af_active_aux_icons_t;

typedef struct {
    af_model_entry_t files[A7IV_AF_MAX_CARD_FILES];
    uint32_t         count;
    int              mounted;
    char             drive;
    uint32_t         media_type; /* 3=SD, 9=CFexpress Type A (from 0x07FDB188 + 0x70*slot + 28) */
    uint32_t         rej_count;
    int              last_rej_rc;
    char             status[48];
} af_slot_scan_t;

typedef struct {
    uint8_t  img_norm[128];
    uint8_t  img_sel[128];
    uint32_t res_norm;
    uint32_t res_sel;
    uint32_t icon_crc32;
    uint8_t  has_norm;
    uint8_t  has_sel;
    uint8_t  is_synth;
    uint8_t  pad;
} af_icon_slot_t;

typedef enum {
    AF_JOB_NONE          = 0,
    AF_JOB_RESTORE_STOCK = 1,
    AF_JOB_ACTIVATE      = 2,
    AF_JOB_IMPORT_ONE    = 3,
    AF_JOB_UNMOUNT_ONLY  = 4,
    AF_JOB_SAVE_SWITCH   = 5,
} af_job_kind_t;

typedef struct {
    af_job_kind_t kind;
    char          filename[64];
    char          full_path[256];
    uint32_t      slot;
    uint32_t      expected_size;
    uint32_t      restore_target_hw; /* 0=Human, 1=Animal, 2=Bird, 0xFF=preserve current */
    uint8_t       via_fsys;
    uint8_t       pad[3];
} af_job_t;

typedef struct {
    uint64_t lock_guard;
    void    *tx_ctx;
} af_model_tx_t;

typedef struct {
    uint32_t  *val_p;
    uint32_t **shadow_pp;
    uint32_t   prop_id;
    uint8_t    dirty;
    uint8_t    shadow_synced;
    uint8_t    pad[2];
    void      *tx_ctx;
} af_prop_handle_t;

/* Runtime OS hooks (default to real Linux syscalls; overridable in AF_PLUGIN_TEST) */
typedef int  (*af_mount_bind_fn)(const char *src, const char *dst);
typedef int  (*af_umount_fn)(const char *dst);
typedef void (*af_usleep_fn)(uint32_t usec);

static int af_real_mount_bind(const char *src, const char *dst) {
    return mount(src, dst, NULL, MS_BIND, NULL);
}

static int af_real_umount_detach(const char *dst) {
    return umount2(dst, MNT_DETACH);
}

static void af_real_usleep(uint32_t usec) {
    struct timespec ts;
    ts.tv_sec = (time_t)(usec / 1000000u);
    ts.tv_nsec = (long)(usec % 1000000u) * 1000L;
    while (nanosleep(&ts, &ts) != 0 && errno == EINTR) {}
}

/* ---------- Global Monolithic State ---------- */
static int                       g_plugin_started = 0;
static uintptr_t                 g_appfw_base = 0u;
static a7iv_raw_plugin_bridge_t *g_bridge = NULL;
static af_on_layout_fn           g_prev_on_layout_clk = NULL;
static af_set_str_id_fn          g_orig_set_str_id = NULL;
static int                       g_got_hooked = 0;
static int                       g_merged_hooked = 0;
static int                       g_sw_merged_hooked = 0;
static int                       g_relro_hooked = 0;

/* Saved stock Subject Detection (537/525) & Switch Setting (538/526) callbacks */
static uint32_t (*g_stock_subj_orig_avail)(void)   = NULL;
static uint32_t (*g_stock_subj_orig_get)(void)     = NULL;
static void     (*g_stock_subj_orig_stage)(uint32_t)   = NULL;
static void     (*g_stock_subj_orig_confirm)(uint32_t) = NULL;
static void     (*g_stock_sw_orig_confirm)(uint32_t)   = NULL;
static uint32_t (*g_stock_sw_orig_screen)(void)    = NULL;

/* Saved RELRO hook targets */
static uint64_t g_touch_1373_orig = 0u;
static uint64_t g_ckey_1373_orig  = 0u;
static uint64_t g_prmid1713_orig  = 0u;
static uint64_t g_scr212_enter_orig  = 0u;
static uint64_t g_fn12_enter_orig    = 0u;
static uint64_t g_fn_belt_enter_orig = 0u;
static uint64_t g_fn_port_enter_orig = 0u;
static uint64_t g_fn0001_enter_orig  = 0u;
static uint64_t g_fn0104_enter_orig  = 0u;
static uint64_t g_fn7273_enter_orig  = 0u;

/* Lock-free external PRMID 1713 change guard & optimistic transition override */
static volatile int      g_self_writing = 0;
static volatile int      g_ext_subj_write_pending = 0;
static volatile int      g_active_custom_atomic = 0;
static uint32_t          g_pending_hw_override = 0xFFu;
static uint32_t          g_sw_batch_stock[3] = { 0u, 0u, 0u };
static uint8_t           g_sw_batch_mask = 0u;

static af_mount_bind_fn          g_mount_bind_fn = af_real_mount_bind;
static af_umount_fn              g_umount_fn     = af_real_umount_detach;
static af_usleep_fn              g_usleep_fn     = af_real_usleep;

static char                      g_store_dir[160]   = A7IV_AF_STORE_DIR;
static char                      g_tmp_dir[160]     = A7IV_AF_TMP_DIR;
static char                      g_sabin_dir[160]   = A7IV_AF_SABIN_DIR;
static char                      g_status_path[160] = A7IV_AF_STATUS_PATH;
static char                      g_status_tmp[160]  = A7IV_AF_STATUS_TMP;
static char                      g_slot_override[2][128];
static uint64_t                  g_min_free_override = A7IV_AF_CERT_MIN_FREE_BYTES;

static pthread_mutex_t           g_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t            g_cv = PTHREAD_COND_INITIALIZER;
static pthread_t                 g_worker_tid;
static int                       g_worker_started = 0;
static int                       g_worker_stop = 0;
static af_job_t                  g_pending_job;
static int                       g_has_pending_job = 0;
static int                       g_switch_save_pending = 0;
static int                       g_job_in_flight = 0;
static int                       g_import_in_flight = 0;
static uint32_t                  g_worker_gen = 0u;
static uint32_t                  g_reload_count = 0u;
static uint32_t                  g_bind_count = 0u;
static int                       g_last_err = 0;
static char                      g_last_op[32] = "boot";

static af_fsys_api_t             g_fsys;
static af_model_entry_t          g_store[A7IV_AF_MAX_MODELS];
static uint32_t                  g_store_count = 0u;
static int                       g_active_idx = -1;
static uint8_t                   g_active_slot = A7IV_AFM_SLOT_NONE;
static uint8_t                   g_mounted_slot = A7IV_AFM_SLOT_NONE; /* Actually bound on /usr/sabin (worker/boot only) */
static uint32_t                  g_mounted_hdr_crc = 0u;
static char                      g_mounted_filename[64];
static char                      g_mounted_name[A7IV_AFM_NAME_BYTES];
static uint32_t                  g_active_hdr_crc = 0u;
static char                      g_active_filename[64];
static char                      g_active_name[A7IV_AFM_NAME_BYTES];
static uint32_t                  g_cached_lang = 0xFFFFFFFFu;
static af_slot_scan_t            g_slot_scan[2];
static uint32_t                  g_last_fsys_mask = 0u;
static uint32_t                  g_active_import_slot = 0u;

/* UI thread affinity & 70x60 dynamic GRM icon pool */
static pthread_t                 g_ui_tid;
static int                       g_ui_tid_valid = 0;
static int                       g_icons_dirty = 1;
static int                       g_cold_boot_init = 0;
static af_icon_slot_t            g_icon_slots[A7IV_AF_MAX_MODELS];
static af_active_aux_icons_t     g_active_aux_pool[2];
static uint8_t                   g_active_aux_cur = 0u;
static uint32_t                  g_aux_attempt_crc = 0u;
static uint8_t                   g_aux_attempt_synth = 0u;
static uint8_t                   g_aux_attempted = 0u;
static uint64_t                  g_icon_neg_keys[A7IV_AF_MAX_MODELS];
static uint32_t                  g_icon_neg_count = 0u;
static uint8_t                   g_synth_mask2x[(A7IV_AF_ICON_W * 2u) * (A7IV_AF_ICON_H * 2u)];
static uint8_t                   g_i18n_scratch[A7IV_AF_I18N_MAX_SIZE]; /* Guarded by g_mu */

/* Persistent Sony menu page & row descriptors */
static uint64_t g_merged_subj_page[24];
static uint64_t g_merged_subj_rows[A7IV_AF_MERGED_SUBJ_ROWS_MAX][16];
static uint64_t g_merged_sw_page[24];
static uint64_t g_merged_sw_rows[A7IV_AF_MERGED_SW_ROWS_MAX][16];
static uint64_t g_import_entry_obj[24];
static uint64_t g_import_s1_page_obj[24];
static uint64_t g_import_s1_row_objs[AF_IMPORT_ROWS_MAX][16];
static uint64_t g_import_s2_page_obj[24];
static uint64_t g_import_s2_row_objs[AF_IMPORT_ROWS_MAX][16];
static uint64_t g_delete_page_obj[24];
static uint64_t g_delete_row_objs[AF_DELETE_ROWS_MAX][16];
static uint64_t g_manage_sub_obj[32];
static uint64_t g_media_sub_obj[32];

/* ---------- Sony 16-Color Dual RGBA4444 Palettes & Compact 5x7 Font ---------- */
static const uint16_t k_sony_pal_norm[16] = {
    0x0000u, 0x0004u, 0x0009u, 0x000Du, 0x000Fu, 0x222Fu, 0x333Fu, 0x444Fu,
    0x555Fu, 0x666Fu, 0x777Fu, 0x888Fu, 0x999Fu, 0xAAAFu, 0xCCCFu, 0xDDDFu,
};

static const uint16_t k_sony_pal_sel[16] = {
    0x0000u, 0x0004u, 0x0009u, 0x000Du, 0x000Fu, 0x210Fu, 0x311Fu, 0x421Fu,
    0x521Fu, 0x631Fu, 0x731Fu, 0x842Fu, 0x942Fu, 0xA52Fu, 0xC53Fu, 0xD63Fu,
};

/* Dimmed cool-gray RGBA4444 palette for Face/Eye Priority AF OFF status-bar indicator */
static const uint16_t k_sony_pal_off[16] = {
    0x0000u, 0x0003u, 0x0006u, 0x0009u, 0x000Bu, 0x111Bu, 0x222Bu, 0x222Cu,
    0x333Cu, 0x333Cu, 0x444Cu, 0x444Du, 0x555Du, 0x555Du, 0x666Du, 0x777Du,
};

static const uint8_t k_af_font5x7[38][7] = {
    { 0x0E, 0x11, 0x13, 0x15, 0x19, 0x11, 0x0E }, /* 0 */
    { 0x04, 0x0C, 0x04, 0x04, 0x04, 0x04, 0x0E }, /* 1 */
    { 0x0E, 0x11, 0x01, 0x06, 0x08, 0x10, 0x1F }, /* 2 */
    { 0x1E, 0x01, 0x01, 0x0E, 0x01, 0x01, 0x1E }, /* 3 */
    { 0x02, 0x06, 0x0A, 0x12, 0x1F, 0x02, 0x02 }, /* 4 */
    { 0x1F, 0x10, 0x1E, 0x01, 0x01, 0x11, 0x0E }, /* 5 */
    { 0x0E, 0x10, 0x1E, 0x11, 0x11, 0x11, 0x0E }, /* 6 */
    { 0x1F, 0x01, 0x02, 0x04, 0x08, 0x08, 0x08 }, /* 7 */
    { 0x0E, 0x11, 0x11, 0x0E, 0x11, 0x11, 0x0E }, /* 8 */
    { 0x0E, 0x11, 0x11, 0x0F, 0x01, 0x01, 0x0E }, /* 9 */
    { 0x0E, 0x11, 0x11, 0x1F, 0x11, 0x11, 0x11 }, /* A */
    { 0x1E, 0x11, 0x11, 0x1E, 0x11, 0x11, 0x1E }, /* B */
    { 0x0E, 0x11, 0x10, 0x10, 0x10, 0x11, 0x0E }, /* C */
    { 0x1C, 0x12, 0x11, 0x11, 0x11, 0x12, 0x1C }, /* D */
    { 0x1F, 0x10, 0x10, 0x1E, 0x10, 0x10, 0x1F }, /* E */
    { 0x1F, 0x10, 0x10, 0x1E, 0x10, 0x10, 0x10 }, /* F */
    { 0x0E, 0x11, 0x10, 0x17, 0x11, 0x11, 0x0E }, /* G */
    { 0x11, 0x11, 0x11, 0x1F, 0x11, 0x11, 0x11 }, /* H */
    { 0x0E, 0x04, 0x04, 0x04, 0x04, 0x04, 0x0E }, /* I */
    { 0x07, 0x02, 0x02, 0x02, 0x12, 0x12, 0x0C }, /* J */
    { 0x11, 0x12, 0x14, 0x18, 0x14, 0x12, 0x11 }, /* K */
    { 0x10, 0x10, 0x10, 0x10, 0x10, 0x10, 0x1F }, /* L */
    { 0x11, 0x1B, 0x15, 0x15, 0x11, 0x11, 0x11 }, /* M */
    { 0x11, 0x19, 0x15, 0x13, 0x11, 0x11, 0x11 }, /* N */
    { 0x0E, 0x11, 0x11, 0x11, 0x11, 0x11, 0x0E }, /* O */
    { 0x1E, 0x11, 0x11, 0x1E, 0x10, 0x10, 0x10 }, /* P */
    { 0x0E, 0x11, 0x11, 0x11, 0x15, 0x12, 0x0D }, /* Q */
    { 0x1E, 0x11, 0x11, 0x1E, 0x14, 0x12, 0x11 }, /* R */
    { 0x0F, 0x10, 0x10, 0x0E, 0x01, 0x01, 0x1E }, /* S */
    { 0x1F, 0x04, 0x04, 0x04, 0x04, 0x04, 0x04 }, /* T */
    { 0x11, 0x11, 0x11, 0x11, 0x11, 0x11, 0x0E }, /* U */
    { 0x11, 0x11, 0x11, 0x11, 0x11, 0x0A, 0x04 }, /* V */
    { 0x11, 0x11, 0x11, 0x15, 0x15, 0x1B, 0x11 }, /* W */
    { 0x11, 0x11, 0x0A, 0x04, 0x0A, 0x11, 0x11 }, /* X */
    { 0x11, 0x11, 0x0A, 0x04, 0x04, 0x04, 0x04 }, /* Y */
    { 0x1F, 0x01, 0x02, 0x04, 0x08, 0x10, 0x1F }, /* Z */
    { 0x00, 0x04, 0x04, 0x1F, 0x04, 0x04, 0x00 }, /* + */
    { 0x00, 0x00, 0x00, 0x1F, 0x00, 0x00, 0x00 }, /* - */
};

/* ---------- Utilities: CRC-32, Time, Language, File I/O ---------- */
static const uint32_t k_crc32_tbl[256] = {
    0x00000000u, 0x77073096u, 0xEE0E612Cu, 0x990951BAu, 0x076DC419u, 0x706AF48Fu, 0xE963A535u, 0x9E6495A3u,
    0x0EDB8832u, 0x79DCB8A4u, 0xE0D5E91Eu, 0x97D2D988u, 0x09B64C2Bu, 0x7EB17CBDu, 0xE7B82D07u, 0x90BF1D91u,
    0x1DB71064u, 0x6AB020F2u, 0xF3B97148u, 0x84BE41DEu, 0x1ADAD47Du, 0x6DDDE4EBu, 0xF4D4B551u, 0x83D385C7u,
    0x136C9856u, 0x646BA8C0u, 0xFD62F97Au, 0x8A65C9ECu, 0x14015C4Fu, 0x63066CD9u, 0xFA0F3D63u, 0x8D080DF5u,
    0x3B6E20C8u, 0x4C69105Eu, 0xD56041E4u, 0xA2677172u, 0x3C03E4D1u, 0x4B04D447u, 0xD20D85FDu, 0xA50AB56Bu,
    0x35B5A8FAu, 0x42B2986Cu, 0xDBBBC9D6u, 0xACBCF940u, 0x32D86CE3u, 0x45DF5C75u, 0xDCD60DCFu, 0xABD13D59u,
    0x26D930ACu, 0x51DE003Au, 0xC8D75180u, 0xBFD06116u, 0x21B4F4B5u, 0x56B3C423u, 0xCFBA9599u, 0xB8BDA50Fu,
    0x2802B89Eu, 0x5F058808u, 0xC60CD9B2u, 0xB10BE924u, 0x2F6F7C87u, 0x58684C11u, 0xC1611DABu, 0xB6662D3Du,
    0x76DC4190u, 0x01DB7106u, 0x98D220BCu, 0xEFD5102Au, 0x71B18589u, 0x06B6B51Fu, 0x9FBFE4A5u, 0xE8B8D433u,
    0x7807C9A2u, 0x0F00F934u, 0x9609A88Eu, 0xE10E9818u, 0x7F6A0DBBu, 0x086D3D2Du, 0x91646C97u, 0xE6635C01u,
    0x6B6B51F4u, 0x1C6C6162u, 0x856530D8u, 0xF262004Eu, 0x6C0695EDu, 0x1B01A57Bu, 0x8208F4C1u, 0xF50FC457u,
    0x65B0D9C6u, 0x12B7E950u, 0x8BBEB8EAu, 0xFCB9887Cu, 0x62DD1DDFu, 0x15DA2D49u, 0x8CD37CF3u, 0xFBD44C65u,
    0x4DB26158u, 0x3AB551CEu, 0xA3BC0074u, 0xD4BB30E2u, 0x4ADFA541u, 0x3DD895D7u, 0xA4D1C46Du, 0xD3D6F4FBu,
    0x4369E96Au, 0x346ED9FCu, 0xAD678846u, 0xDA60B8D0u, 0x44042D73u, 0x33031DE5u, 0xAA0A4C5Fu, 0xDD0D7CC9u,
    0x5005713Cu, 0x270241AAu, 0xBE0B1010u, 0xC90C2086u, 0x5768B525u, 0x206F85B3u, 0xB966D409u, 0xCE61E49Fu,
    0x5EDEF90Eu, 0x29D9C998u, 0xB0D09822u, 0xC7D7A8B4u, 0x59B33D17u, 0x2EB40D81u, 0xB7BD5C3Bu, 0xC0BA6CADu,
    0xEDB88320u, 0x9ABFB3B6u, 0x03B6E20Cu, 0x74B1D29Au, 0xEAD54739u, 0x9DD277AFu, 0x04DB2615u, 0x73DC1683u,
    0xE3630B12u, 0x94643B84u, 0x0D6D6A3Eu, 0x7A6A5AA8u, 0xE40ECF0Bu, 0x9309FF9Du, 0x0A00AE27u, 0x7D079EB1u,
    0xF00F9344u, 0x8708A3D2u, 0x1E01F268u, 0x6906C2FEu, 0xF762575Du, 0x806567CBu, 0x196C3671u, 0x6E6B06E7u,
    0xFED41B76u, 0x89D32BE0u, 0x10DA7A5Au, 0x67DD4ACCu, 0xF9B9DF6Fu, 0x8EBEEFF9u, 0x17B7BE43u, 0x60B08ED5u,
    0xD6D6A3E8u, 0xA1D1937Eu, 0x38D8C2C4u, 0x4FDFF252u, 0xD1BB67F1u, 0xA6BC5767u, 0x3FB506DDu, 0x48B2364Bu,
    0xD80D2BDAu, 0xAF0A1B4Cu, 0x36034AF6u, 0x41047A60u, 0xDF60EFC3u, 0xA867DF55u, 0x316E8EEFu, 0x4669BE79u,
    0xCB61B38Cu, 0xBC66831Au, 0x256FD2A0u, 0x5268E236u, 0xCC0C7795u, 0xBB0B4703u, 0x220216B9u, 0x5505262Fu,
    0xC5BA3BBEu, 0xB2BD0B28u, 0x2BB45A92u, 0x5CB36A04u, 0xC2D7FFA7u, 0xB5D0CF31u, 0x2CD99E8Bu, 0x5BDEAE1Du,
    0x9B64C2B0u, 0xEC63F226u, 0x756AA39Cu, 0x026D930Au, 0x9C0906A9u, 0xEB0E363Fu, 0x72076785u, 0x05005713u,
    0x95BF4A82u, 0xE2B87A14u, 0x7BB12BAEu, 0x0CB61B38u, 0x92D28E9Bu, 0xE5D5BE0Du, 0x7CDCEFB7u, 0x0BDBDF21u,
    0x86D3D2D4u, 0xF1D4E242u, 0x68DDB3F8u, 0x1FDA836Eu, 0x81BE16CDu, 0xF6B9265Bu, 0x6FB077E1u, 0x18B74777u,
    0x88085AE6u, 0xFF0F6A70u, 0x66063BCAu, 0x11010B5Cu, 0x8F659EFFu, 0xF862AE69u, 0x616BFFD3u, 0x166CCF45u,
    0xA00AE278u, 0xD70DD2EEu, 0x4E048354u, 0x3903B3C2u, 0xA7672661u, 0xD06016F7u, 0x4969474Du, 0x3E6E77DBu,
    0xAED16A4Au, 0xD9D65ADCu, 0x40DF0B66u, 0x37D83BF0u, 0xA9BCAE53u, 0xDEBB9EC5u, 0x47B2CF7Fu, 0x30B5FFE9u,
    0xBDBDF21Cu, 0xCABAC28Au, 0x53B39330u, 0x24B4A3A6u, 0xBAD03605u, 0xCDD70693u, 0x54DE5729u, 0x23D967BFu,
    0xB3667A2Eu, 0xC4614AB8u, 0x5D681B02u, 0x2A6F2B94u, 0xB40BBE37u, 0xC30C8EA1u, 0x5A05DF1Bu, 0x2D02EF8Du,
};

static uint32_t af_crc32_update(uint32_t crc, const uint8_t *data, size_t len) {
    crc = ~crc;
    for (size_t i = 0u; i < len; ++i) {
        crc = k_crc32_tbl[(crc ^ (uint32_t)data[i]) & 0xFFu] ^ (crc >> 8);
    }
    return ~crc;
}

static uint32_t af_crc32(const void *data, size_t len) {
    return af_crc32_update(0u, (const uint8_t *)data, len);
}

static uint32_t af_header_crc32(const uint8_t hdr[A7IV_AFM_HEADER_SIZE]) {
    uint32_t c = af_crc32_update(0u, hdr, 0x10u);
    return af_crc32_update(c, hdr + 0x14u, A7IV_AFM_HEADER_SIZE - 0x14u);
}

static uint32_t af_get_cur_lang(void) {
    if (!g_appfw_base) return A7IV_AF_LANG_EN;
    uint32_t lang = *(const volatile uint32_t *)(g_appfw_base + AF_LANG_VA);
    return (lang < A7IV_AF_LANG_COUNT) ? lang : A7IV_AF_LANG_EN;
}

static const char *af_tr(const char *en, const char *sc, const char *tc) {
    uint32_t lang = af_get_cur_lang();
    if (lang == A7IV_AF_LANG_ZH_CN) return sc;
    if (lang == A7IV_AF_LANG_ZH_TW) return tc;
    return en;
}

static void af_mark_ui_thread(void) {
    g_ui_tid = pthread_self();
    __atomic_store_n(&g_ui_tid_valid, 1, __ATOMIC_RELEASE);
}

static int af_is_ui_thread(void) {
    if (!__atomic_load_n(&g_ui_tid_valid, __ATOMIC_ACQUIRE)) return 0;
    return pthread_equal(pthread_self(), g_ui_tid) ? 1 : 0;
}

static int af_ensure_dir(const char *dir) {
    if (mkdir(dir, 0755) == 0) return 0;
    return (errno == EEXIST) ? 0 : -1;
}

static int af_is_dir(const char *path) {
    DIR *dp = opendir(path);
    if (!dp) return 0;
    closedir(dp);
    return 1;
}

static off_t af_fd_size(int fd) {
    off_t sz = lseek(fd, 0, SEEK_END);
    if (sz < 0) return -1;
    if (lseek(fd, 0, SEEK_SET) != 0) return -1;
    return sz;
}

static int af_read_file_range(const char *path, uint32_t offset, uint8_t *buf, size_t len) {
    int fd = open(path, O_RDONLY);
    if (fd < 0) return -1;
    if (lseek(fd, (off_t)offset, SEEK_SET) != (off_t)offset) {
        close(fd);
        return -1;
    }
    size_t got = 0u;
    while (got < len) {
        ssize_t r = read(fd, buf + got, len - got);
        if (r < 0) {
            if (errno == EINTR) continue;
            close(fd);
            return -1;
        }
        if (r == 0) break;
        got += (size_t)r;
    }
    close(fd);
    return (got == len) ? 0 : -1;
}

static int af_is_valid_ascii_afm_name(const char *name) {
    if (!name || !name[0]) return 0;
    size_t len = strlen(name);
    if (len < 5u || len > 63u) return 0;
    if (strstr(name, "..") != NULL) return 0;
    char c0 = name[0];
    if (!((c0 >= 'A' && c0 <= 'Z') || (c0 >= 'a' && c0 <= 'z') || (c0 >= '0' && c0 <= '9'))) {
        return 0;
    }
    for (size_t i = 0u; i < len; ++i) {
        char c = name[i];
        int ok = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
                 (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '-';
        if (!ok) return 0;
    }
    const char *ext = name + len - 4u;
    if (ext[0] != '.') return 0;
    char e1 = (ext[1] >= 'A' && ext[1] <= 'Z') ? (char)(ext[1] - 'A' + 'a') : ext[1];
    char e2 = (ext[2] >= 'A' && ext[2] <= 'Z') ? (char)(ext[2] - 'A' + 'a') : ext[2];
    char e3 = (ext[3] >= 'A' && ext[3] <= 'Z') ? (char)(ext[3] - 'A' + 'a') : ext[3];
    return (e1 == 'a' && e2 == 'f' && e3 == 'm') ? 1 : 0;
}

static int af_write_atomic(const char *dir, const char *tmp_name, const char *dst_path,
                           const void *data, size_t len, int do_fsync) {
    if (af_ensure_dir(dir) != 0) return -1;
    char tmp_path[320];
    snprintf(tmp_path, sizeof(tmp_path), "%.159s/%.63s", dir, tmp_name);
    int fd = open(tmp_path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0) return -1;
    const uint8_t *p = (const uint8_t *)data;
    size_t left = len;
    while (left > 0u) {
        ssize_t w = write(fd, p, left);
        if (w < 0) {
            if (errno == EINTR) continue;
            close(fd);
            unlink(tmp_path);
            return -1;
        }
        p += (size_t)w;
        left -= (size_t)w;
    }
    if (do_fsync && fsync(fd) != 0) {
        close(fd);
        unlink(tmp_path);
        return -1;
    }
    if (close(fd) != 0) {
        unlink(tmp_path);
        return -1;
    }
    if (rename(tmp_path, dst_path) != 0) {
        unlink(tmp_path);
        return -1;
    }
    if (do_fsync) {
        int dfd = open(dir, O_RDONLY | O_DIRECTORY);
        if (dfd >= 0) {
            (void)fsync(dfd);
            close(dfd);
        }
    }
    return 0;
}

static int af_read_file_exact(const char *path, uint8_t *buf, size_t max_len, size_t *out_len) {
    int fd = open(path, O_RDONLY);
    if (fd < 0) return -1;
    off_t sz = af_fd_size(fd);
    if (sz < 0 || (uint64_t)sz > (uint64_t)max_len) {
        close(fd);
        return -1;
    }
    size_t want = (size_t)sz;
    size_t got = 0u;
    while (got < want) {
        ssize_t r = read(fd, buf + got, want - got);
        if (r < 0) {
            if (errno == EINTR) continue;
            close(fd);
            return -1;
        }
        if (r == 0) break;
        got += (size_t)r;
    }
    close(fd);
    if (got != want) return -1;
    if (out_len) *out_len = got;
    return 0;
}

/* ---------- Strict .afm v1 (256 B) + AFMI / AFML / AFMX Validator ---------- */
static int af_validate_utf8_field(const char *field, size_t cap, int allow_empty) {
    size_t nul = cap;
    for (size_t i = 0u; i < cap; ++i) {
        if (field[i] == '\0') {
            nul = i;
            break;
        }
        uint8_t ch = (uint8_t)field[i];
        if (ch < 0x20u || ch == 0x7Fu) return -1;
    }
    if (nul >= cap) return -2;
    if (nul == 0u && !allow_empty) return -3;
    for (size_t i = nul; i < cap; ++i) {
        if (field[i] != '\0') return -4;
    }
    return 0;
}

static int af_validate_badge_field(const char badge[A7IV_AFM_BADGE_BYTES]) {
    if (af_validate_utf8_field(badge, A7IV_AFM_BADGE_BYTES, 1) != 0) return -1;
    for (size_t i = 0u; i < A7IV_AFM_BADGE_BYTES && badge[i] != '\0'; ++i) {
        char c = badge[i];
        int ok = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
                 (c >= '0' && c <= '9') || c == '+' || c == '-';
        if (!ok) return -2;
    }
    return 0;
}

static int af_expected_targets_for_slot(uint8_t host_slot, uint32_t out_tids[A7IV_AFM_MAX_SECTIONS],
                                        uint8_t *out_count) {
    switch (host_slot) {
    case A7IV_AFM_SLOT_BED:
        out_tids[0] = A7IV_AFM_TARGET_BED_DIC1;
        out_tids[1] = A7IV_AFM_TARGET_BED_DIC2;
        *out_count = 2u;
        return 0;
    case A7IV_AFM_SLOT_AED2:
        out_tids[0] = A7IV_AFM_TARGET_AED2_DIC1;
        out_tids[1] = A7IV_AFM_TARGET_AED2_DIC2;
        out_tids[2] = A7IV_AFM_TARGET_AED2_DICA_S2F;
        out_tids[3] = A7IV_AFM_TARGET_AED2_DICB_S2F;
        *out_count = 4u;
        return 0;
    default:
        /* [H12] Only verified BED (1) and AED2 (4) slots are supported on A7M4;
         * reject unsupported experimental HUMAN_PDN (2) and HUMAN_TRIO (3). */
        return -1;
    }
}

static int af_validate_header_256(const uint8_t hdr_raw[A7IV_AFM_HEADER_SIZE],
                                  uint64_t actual_file_size,
                                  a7iv_afm_header_v1_t *out_hdr) {
    a7iv_afm_header_v1_t h;
    memcpy(&h, hdr_raw, sizeof(h));

    if (h.magic != A7IV_AFM_MAGIC) return -1;
    if (h.version != A7IV_AFM_VERSION) return -2;
    if (h.hw_profile != A7IV_AFM_HW_PROFILE_A7IV) return -3;
    if ((h.flags & ~A7IV_AFM_FLAG_VALID_MASK) != 0u) return -4;
    if (h.reserved_u8 != 0u) return -5;
    for (size_t i = 0u; i < sizeof(h.reserved); ++i) {
        if (h.reserved[i] != 0u) return -5;
    }
    if (h.total_size < A7IV_AFM_HEADER_SIZE || h.total_size > A7IV_AFM_MAX_FILE_SIZE) return -6;
    if (actual_file_size != 0u && (uint64_t)h.total_size != actual_file_size) return -7;

    if (af_validate_badge_field(h.badge) != 0) return -8;
    if (af_validate_utf8_field(h.default_name, A7IV_AFM_NAME_BYTES, 0) != 0) return -9;
    if (af_validate_utf8_field(h.default_desc, A7IV_AFM_DESC_BYTES, 1) != 0) return -10;
    if (af_validate_utf8_field(h.author, A7IV_AFM_AUTHOR_BYTES, 1) != 0) return -10;

    if (af_header_crc32(hdr_raw) != h.header_crc32) return -11;

    uint32_t exp_tids[A7IV_AFM_MAX_SECTIONS];
    uint8_t exp_cnt = 0u;
    if (af_expected_targets_for_slot(h.host_slot, exp_tids, &exp_cnt) != 0) return -12;
    if (h.section_count != exp_cnt) return -13;

    uint32_t cur_off = A7IV_AFM_HEADER_SIZE;
    for (uint32_t i = 0u; i < A7IV_AFM_MAX_SECTIONS; ++i) {
        const a7iv_afm_section_t *s = &h.sections[i];
        if (i >= exp_cnt) {
            if (s->target_id != 0u || s->offset != 0u || s->size != 0u || s->crc32 != 0u) {
                return -14;
            }
            continue;
        }
        if (s->target_id != exp_tids[i]) return -15;
        uint32_t exp_sz = a7iv_afm_expected_target_size(s->target_id);
        if (exp_sz == 0u || s->size != exp_sz) return -16;
        if (s->offset != cur_off) return -17;
        if (cur_off + s->size < cur_off || cur_off + s->size > h.total_size) return -18;
        cur_off += s->size;
    }

    if (h.flags & A7IV_AFM_FLAG_HAS_ICON) {
        if (h.icon_offset != cur_off || h.icon_size != A7IV_AF_ICON_CHUNK_SIZE ||
            cur_off + h.icon_size < cur_off || cur_off + h.icon_size > h.total_size) {
            return -21;
        }
        cur_off += h.icon_size;
    } else if (h.icon_offset != 0u || h.icon_size != 0u || h.icon_crc32 != 0u) {
        return -22;
    }

    if (h.flags & A7IV_AFM_FLAG_HAS_I18N) {
        if (h.i18n_offset != cur_off || h.i18n_size < A7IV_AF_I18N_HDR_SIZE ||
            h.i18n_size > A7IV_AF_I18N_MAX_SIZE ||
            cur_off + h.i18n_size < cur_off || cur_off + h.i18n_size > h.total_size) {
            return -23;
        }
        cur_off += h.i18n_size;
    } else if (h.i18n_offset != 0u || h.i18n_size != 0u || h.i18n_crc32 != 0u) {
        return -24;
    }

    if (h.flags & A7IV_AFM_FLAG_HAS_EXT) {
        if (h.ext_offset != cur_off || h.ext_size < A7IV_AF_EXT_HDR_SIZE ||
            h.ext_size > A7IV_AF_EXT_HDR_SIZE + A7IV_AF_EXT_MAX_PAYLOAD ||
            cur_off + h.ext_size < cur_off || cur_off + h.ext_size > h.total_size) {
            return -25;
        }
        cur_off += h.ext_size;
    } else if (h.ext_offset != 0u || h.ext_size != 0u || h.ext_crc32 != 0u) {
        return -26;
    }

    if (cur_off != h.total_size) return -19;

    if (out_hdr) *out_hdr = h;
    return 0;
}

static int af_validate_icon_chunk(const uint8_t *raw, size_t len, a7iv_afm_icon_v1_t *out_ic) {
    if (!raw || len != A7IV_AF_ICON_CHUNK_SIZE) return -1;
    a7iv_afm_icon_v1_t ic;
    memcpy(&ic, raw, sizeof(ic));
    if (ic.magic != A7IV_AF_ICON_MAGIC || ic.version != A7IV_AF_ICON_VERSION ||
        ic.format != A7IV_AF_ICON_FMT_IDX4_DUAL ||
        ic.width != A7IV_AF_ICON_W || ic.height != A7IV_AF_ICON_H ||
        ic.payload_bytes != A7IV_AF_ICON_PAYLOAD_BYTES) {
        return -2;
    }
    for (size_t i = 0u; i < sizeof(ic.pad); ++i) {
        if (ic.pad[i] != 0u) return -3;
    }
    uint32_t c = af_crc32_update(0u, raw, 12u);
    c = af_crc32_update(c, raw + 16u, len - 16u);
    if (c != ic.crc32) return -4;
    if (out_ic) *out_ic = ic;
    return 0;
}

static int af_validate_i18n_chunk(const uint8_t *raw, size_t len, uint16_t *out_cnt) {
    if (!raw || len < A7IV_AF_I18N_HDR_SIZE || len > A7IV_AF_I18N_MAX_SIZE) return -1;
    a7iv_afm_i18n_hdr_v1_t ih;
    memcpy(&ih, raw, sizeof(ih));
    if (ih.magic != A7IV_AF_I18N_MAGIC || ih.version != A7IV_AF_I18N_VERSION || ih.reserved != 0u) {
        return -2;
    }
    if (ih.entry_count < 1u || ih.entry_count > A7IV_AF_LANG_COUNT) return -3;
    if (len != A7IV_AF_I18N_HDR_SIZE + (size_t)ih.entry_count * A7IV_AF_I18N_ENTRY_SIZE) return -4;
    uint32_t c = af_crc32_update(0u, raw, 12u);
    c = af_crc32_update(c, raw + 16u, len - 16u);
    if (c != ih.crc32) return -5;

    int prev_lid = -1;
    for (uint32_t i = 0u; i < ih.entry_count; ++i) {
        a7iv_afm_i18n_entry_v1_t ent;
        memcpy(&ent, raw + A7IV_AF_I18N_HDR_SIZE + i * A7IV_AF_I18N_ENTRY_SIZE, sizeof(ent));
        if (ent.lang_id >= A7IV_AF_LANG_COUNT || (int)ent.lang_id <= prev_lid ||
            ent.flags != 0u || ent.reserved != 0u) {
            return -6;
        }
        prev_lid = (int)ent.lang_id;
        if (af_validate_utf8_field(ent.name, A7IV_AFM_I18N_NAME_BYTES, 1) != 0) return -7;
        if (af_validate_utf8_field(ent.desc, A7IV_AFM_I18N_DESC_BYTES, 1) != 0) return -8;
    }
    if (out_cnt) *out_cnt = ih.entry_count;
    return 0;
}

static int af_validate_ext_chunk(const uint8_t *raw, size_t len) {
    if (!raw || len < A7IV_AF_EXT_HDR_SIZE ||
        len > A7IV_AF_EXT_HDR_SIZE + A7IV_AF_EXT_MAX_PAYLOAD) {
        return -1;
    }
    a7iv_afm_ext_hdr_v1_t eh;
    memcpy(&eh, raw, sizeof(eh));
    if (eh.magic != A7IV_AF_EXT_MAGIC || eh.version != A7IV_AF_EXT_VERSION) return -2;
    if (eh.payload_bytes > A7IV_AF_EXT_MAX_PAYLOAD ||
        len != A7IV_AF_EXT_HDR_SIZE + (size_t)eh.payload_bytes) {
        return -3;
    }
    uint32_t c = af_crc32_update(0u, raw, 12u);
    c = af_crc32_update(c, raw + 16u, len - 16u);
    if (c != eh.crc32) return -4;

    size_t pos = A7IV_AF_EXT_HDR_SIZE;
    for (uint32_t i = 0u; i < eh.tlv_count; ++i) {
        if (pos + sizeof(a7iv_afm_tlv_hdr_t) > len) return -5;
        a7iv_afm_tlv_hdr_t th;
        memcpy(&th, raw + pos, sizeof(th));
        pos += sizeof(th);
        size_t pad = (size_t)((4u - (th.length & 3u)) & 3u);
        if (pos + (size_t)th.length + pad > len) return -6;
        for (size_t p = 0u; p < pad; ++p) {
            if (raw[pos + th.length + p] != 0u) return -7;
        }
        pos += (size_t)th.length + pad;
    }
    return (pos == len) ? 0 : -8;
}

static int af_validate_full_buf(const uint8_t *buf, size_t len, a7iv_afm_header_v1_t *out_hdr) {
    if (!buf || len < A7IV_AFM_HEADER_SIZE || len > A7IV_AFM_MAX_FILE_SIZE) return -1;
    a7iv_afm_header_v1_t h;
    int rc = af_validate_header_256(buf, (uint64_t)len, &h);
    if (rc != 0) return rc;

    for (uint32_t i = 0u; i < h.section_count; ++i) {
        const a7iv_afm_section_t *s = &h.sections[i];
        if (af_crc32(buf + s->offset, s->size) != s->crc32) return -20;
    }
    if (h.flags & A7IV_AFM_FLAG_HAS_ICON) {
        if (af_crc32(buf + h.icon_offset, h.icon_size) != h.icon_crc32) return -30;
        if (af_validate_icon_chunk(buf + h.icon_offset, h.icon_size, NULL) != 0) return -31;
    }
    if (h.flags & A7IV_AFM_FLAG_HAS_I18N) {
        if (af_crc32(buf + h.i18n_offset, h.i18n_size) != h.i18n_crc32) return -32;
        if (af_validate_i18n_chunk(buf + h.i18n_offset, h.i18n_size, NULL) != 0) return -33;
    }
    if (h.flags & A7IV_AFM_FLAG_HAS_EXT) {
        if (af_crc32(buf + h.ext_offset, h.ext_size) != h.ext_crc32) return -34;
        if (af_validate_ext_chunk(buf + h.ext_offset, h.ext_size) != 0) return -35;
    }
    if (out_hdr) *out_hdr = h;
    return 0;
}

/* ---------- 34-Language AFML Localized Name/Desc Resolver ---------- */
static uint32_t af_sibling_lang(uint32_t lang) {
    if (lang == A7IV_AF_LANG_PT_BR) return A7IV_AF_LANG_PT;
    if (lang == A7IV_AF_LANG_FR_CA) return A7IV_AF_LANG_FR;
    if (lang == A7IV_AF_LANG_ZH_TW) return A7IV_AF_LANG_ZH_CN;
    if (lang == A7IV_AF_LANG_ZH_CN) return A7IV_AF_LANG_ZH_TW;
    return 0xFFu;
}

static int af_fsys_read_range(const char *fsys_path, uint32_t offset, uint8_t *buf, uint32_t want_len);

static void af_resolve_entry_i18n_locked(af_model_entry_t *e, uint32_t cur_lang) {
    snprintf(e->disp_name, sizeof(e->disp_name), "%s", e->default_name);
    snprintf(e->disp_desc, sizeof(e->disp_desc), "%s", e->default_desc);
    if (!e->has_i18n || e->i18n_size < A7IV_AF_I18N_HDR_SIZE || e->i18n_size > A7IV_AF_I18N_MAX_SIZE) {
        return;
    }

    uint8_t *raw = g_i18n_scratch;
    int rd_rc = e->via_fsys
                    ? af_fsys_read_range(e->full_path, e->i18n_offset, raw, e->i18n_size)
                    : af_read_file_range(e->full_path, e->i18n_offset, raw, e->i18n_size);
    if (rd_rc != 0) {
        return;
    }
    uint16_t cnt = 0u;
    if (af_validate_i18n_chunk(raw, e->i18n_size, &cnt) != 0) {
        return;
    }

    uint32_t chain[3];
    uint32_t n_chain = 0u;
    chain[n_chain++] = cur_lang;
    uint32_t sib = af_sibling_lang(cur_lang);
    if (sib < A7IV_AF_LANG_COUNT) chain[n_chain++] = sib;
    if (cur_lang != A7IV_AF_LANG_EN && sib != A7IV_AF_LANG_EN) chain[n_chain++] = A7IV_AF_LANG_EN;

    int got_name = 0;
    int got_desc = 0;
    for (uint32_t c = 0u; c < n_chain && (!got_name || !got_desc); ++c) {
        uint32_t want = chain[c];
        for (uint32_t i = 0u; i < cnt; ++i) {
            a7iv_afm_i18n_entry_v1_t ent;
            memcpy(&ent, raw + A7IV_AF_I18N_HDR_SIZE + i * A7IV_AF_I18N_ENTRY_SIZE, sizeof(ent));
            if (ent.lang_id == want) {
                if (!got_name && ent.name[0] != '\0') {
                    snprintf(e->disp_name, sizeof(e->disp_name), "%s", ent.name);
                    got_name = 1;
                }
                if (!got_desc && ent.desc[0] != '\0') {
                    snprintf(e->disp_desc, sizeof(e->disp_desc), "%s", ent.desc);
                    got_desc = 1;
                }
                break;
            }
        }
    }
}

static void af_refresh_store_i18n_if_needed_locked(void) {
    uint32_t lang = af_get_cur_lang();
    if (lang == g_cached_lang) return;
    g_cached_lang = lang;
    for (uint32_t i = 0u; i < g_store_count; ++i) {
        af_resolve_entry_i18n_locked(&g_store[i], lang);
    }
}

/* ---------- 70x60 Sony-Style Box Badge Synthesizer & GRM Dynamic Icon Manager ---------- */
static int af_glyph_index(char c) {
    if (c >= '0' && c <= '9') return (int)(c - '0');
    if (c >= 'A' && c <= 'Z') return 10 + (int)(c - 'A');
    if (c >= 'a' && c <= 'z') return 10 + (int)(c - 'a');
    if (c == '+') return 36;
    return 37;
}

static char af_ascii_upper(char c) {
    return (c >= 'a' && c <= 'z') ? (char)(c - 'a' + 'A') : c;
}

static int af_is_upper(char c) { return c >= 'A' && c <= 'Z'; }
static int af_is_lower(char c) { return c >= 'a' && c <= 'z'; }
static int af_is_digit(char c) { return c >= '0' && c <= '9'; }
static int af_is_alnum(char c) { return af_is_upper(c) || af_is_lower(c) || af_is_digit(c); }

static void af_derive_badge_label(const char *explicit_badge, const char *name, char out[4]) {
    if (explicit_badge && explicit_badge[0] != '\0') {
        size_t j = 0u;
        for (size_t i = 0u; explicit_badge[i] != '\0' && j < 3u; ++i) {
            out[j++] = af_ascii_upper(explicit_badge[i]);
        }
        out[j] = '\0';
        for (size_t k = j + 1u; k < 4u; ++k) out[k] = '\0';
        return;
    }

    char compact[32];
    size_t clen = 0u;
    if (name) {
        for (size_t i = 0u; name[i] != '\0' && clen + 1u < sizeof(compact); ++i) {
            if (af_is_alnum(name[i])) {
                compact[clen++] = af_ascii_upper(name[i]);
            }
        }
    }
    compact[clen] = '\0';
    if (clen == 0u) {
        out[0] = 'A'; out[1] = 'F'; out[2] = '\0'; out[3] = '\0';
        return;
    }
    if (clen <= 3u) {
        for (size_t i = 0u; i < clen; ++i) out[i] = compact[i];
        for (size_t i = clen; i < 4u; ++i) out[i] = '\0';
        return;
    }
    /* Prefer first 3 letters when the first word is >= 3 letters (e.g. "Car 2026" -> "CAR") */
    size_t w0 = 0u;
    while (name[w0] != '\0' && af_is_alnum(name[w0])) ++w0;
    if (w0 >= 3u) {
        out[0] = af_ascii_upper(name[0]);
        out[1] = af_ascii_upper(name[1]);
        out[2] = af_ascii_upper(name[2]);
        out[3] = '\0';
        return;
    }
    out[0] = compact[0];
    out[1] = compact[1];
    out[2] = compact[2];
    out[3] = '\0';
}

/* Synthesize a clean Sony-style 70x60 dual-palette AFMI badge icon in-memory (2x supersampled). */
static void af_synth_badge_icon_locked(const char *badge, a7iv_afm_icon_v1_t *out) {
    const uint32_t w2 = A7IV_AF_ICON_W * 2u; /* 140 */
    const uint32_t h2 = A7IV_AF_ICON_H * 2u; /* 120 */
    memset(g_synth_mask2x, 0, sizeof(g_synth_mask2x));

    /* 1. Rounded/chamfered Sony AF target frame (2x: x=18..121, y=24..95, 5 px stroke) */
    for (uint32_t y = 24u; y <= 95u; ++y) {
        for (uint32_t x = 18u; x <= 121u; ++x) {
            int on_border = (x < 23u || x > 116u || y < 29u || y > 90u);
            if (!on_border) continue;
            uint32_t dx = (x < 22u) ? (22u - x) : ((x > 117u) ? (x - 117u) : 0u);
            uint32_t dy = (y < 28u) ? (28u - y) : ((y > 91u) ? (y - 91u) : 0u);
            if (dx + dy > 4u) continue;
            /* Subtle AF corner-bracket look: keep corners strong, break mid-edges slightly */
            if ((y < 29u || y > 90u) && x >= 58u && x <= 81u) continue;
            g_synth_mask2x[y * w2 + x] = 255u;
        }
    }

    /* 2. Centered bold 5x7 badge glyphs inside frame (center (70, 60)) */
    size_t blen = strlen(badge);
    if (blen == 0u) { badge = "AF"; blen = 2u; }
    if (blen > 3u) blen = 3u;
    uint32_t sx = (blen <= 2u) ? 5u : 4u;
    uint32_t sy = 5u;
    uint32_t gw = 5u * sx;
    uint32_t gh = 7u * sy;
    uint32_t gap = (blen <= 2u) ? 6u : 4u;
    uint32_t total_w = (uint32_t)blen * gw + ((uint32_t)blen - 1u) * gap;
    int x0 = 70 - (int)(total_w / 2u);
    int y0 = 60 - (int)(gh / 2u);
    for (size_t gi = 0u; gi < blen; ++gi) {
        const uint8_t *rows = k_af_font5x7[af_glyph_index(badge[gi])];
        int gx = x0 + (int)(gi * (gw + gap));
        for (uint32_t ry = 0u; ry < 7u; ++ry) {
            uint8_t bits = rows[ry];
            for (uint32_t rx = 0u; rx < 5u; ++rx) {
                if ((bits & (1u << (4u - rx))) == 0u) continue;
                int px = gx + (int)(rx * sx);
                int py = y0 + (int)(ry * sy);
                for (uint32_t dy = 0u; dy < sy; ++dy) {
                    for (uint32_t dx = 0u; dx < sx; ++dx) {
                        int fx = px + (int)dx;
                        int fy = py + (int)dy;
                        if (fx >= 0 && fx < (int)w2 && fy >= 0 && fy < (int)h2) {
                            g_synth_mask2x[(uint32_t)fy * w2 + (uint32_t)fx] = 255u;
                        }
                    }
                }
            }
        }
    }

    /* 3. Downsample 2x -> 1x (70x60) + 1 px dark outline + AA halo */
    uint8_t fg[A7IV_AF_ICON_H][A7IV_AF_ICON_W];
    for (uint32_t y = 0u; y < A7IV_AF_ICON_H; ++y) {
        for (uint32_t x = 0u; x < A7IV_AF_ICON_W; ++x) {
            uint32_t s = (uint32_t)g_synth_mask2x[(2u * y) * w2 + (2u * x)] +
                         (uint32_t)g_synth_mask2x[(2u * y) * w2 + (2u * x + 1u)] +
                         (uint32_t)g_synth_mask2x[(2u * y + 1u) * w2 + (2u * x)] +
                         (uint32_t)g_synth_mask2x[(2u * y + 1u) * w2 + (2u * x + 1u)];
            fg[y][x] = (uint8_t)(s >> 2);
        }
    }

    memset(out, 0, sizeof(*out));
    out->magic = A7IV_AF_ICON_MAGIC;
    out->version = A7IV_AF_ICON_VERSION;
    out->format = A7IV_AF_ICON_FMT_IDX4_DUAL;
    out->width = A7IV_AF_ICON_W;
    out->height = A7IV_AF_ICON_H;
    out->payload_bytes = A7IV_AF_ICON_PAYLOAD_BYTES;
    memcpy(out->pal_norm, k_sony_pal_norm, sizeof(k_sony_pal_norm));
    memcpy(out->pal_sel, k_sony_pal_sel, sizeof(k_sony_pal_sel));

    size_t pi = 0u;
    for (uint32_t y = 0u; y < A7IV_AF_ICON_H; ++y) {
        for (uint32_t x = 0u; x < A7IV_AF_ICON_W; x += 2u) {
            uint8_t pair_idx[2];
            for (uint32_t sub = 0u; sub < 2u; ++sub) {
                uint32_t cx = x + sub;
                uint8_t v = fg[y][cx];
                if (v >= 36u) {
                    uint32_t lvl = 5u + (((uint32_t)(v - 36u) * 10u + 99u) / 199u);
                    if (lvl > 15u) lvl = 15u;
                    pair_idx[sub] = (uint8_t)lvl;
                } else {
                    uint32_t nc = 0u;
                    if (y > 0u && fg[y - 1u][cx] > nc) nc = fg[y - 1u][cx];
                    if (y + 1u < A7IV_AF_ICON_H && fg[y + 1u][cx] > nc) nc = fg[y + 1u][cx];
                    if (cx > 0u && fg[y][cx - 1u] > nc) nc = fg[y][cx - 1u];
                    if (cx + 1u < A7IV_AF_ICON_W && fg[y][cx + 1u] > nc) nc = fg[y][cx + 1u];
                    uint32_t nd = 0u;
                    if (y > 0u && cx > 0u && fg[y - 1u][cx - 1u] > nd) nd = fg[y - 1u][cx - 1u];
                    if (y > 0u && cx + 1u < A7IV_AF_ICON_W && fg[y - 1u][cx + 1u] > nd) nd = fg[y - 1u][cx + 1u];
                    if (y + 1u < A7IV_AF_ICON_H && cx > 0u && fg[y + 1u][cx - 1u] > nd) nd = fg[y + 1u][cx - 1u];
                    if (y + 1u < A7IV_AF_ICON_H && cx + 1u < A7IV_AF_ICON_W && fg[y + 1u][cx + 1u] > nd) nd = fg[y + 1u][cx + 1u];
                    uint32_t nd_scaled = (nd * 72u) / 100u;
                    uint32_t os = (nc >= nd_scaled) ? nc : nd_scaled;
                    if (os >= 115u) pair_idx[sub] = 4u;
                    else if (os >= 64u) pair_idx[sub] = 3u;
                    else if (os >= 30u) pair_idx[sub] = 2u;
                    else if (os >= 13u) pair_idx[sub] = 1u;
                    else pair_idx[sub] = 0u;
                }
            }
            out->pixels[pi++] = (uint8_t)((pair_idx[0] << 4) | pair_idx[1]);
        }
    }
}

static void af_stock_fallback_icons(const af_model_entry_t *e, uint32_t *out_norm, uint32_t *out_sel) {
    if (e && (e->flags & A7IV_AFM_FLAG_PREFER_STOCK_ICON)) {
        switch (e->subject_class) {
        case A7IV_AFM_CLASS_CAR_TRAIN:
        case A7IV_AFM_CLASS_VEHICLE:
        case A7IV_AFM_CLASS_MOTORSPORT:
            *out_norm = A7IV_AF_STOCK_ICON_CAR_NORM;
            *out_sel  = A7IV_AF_STOCK_ICON_CAR_SEL;
            return;
        case A7IV_AFM_CLASS_AIRPLANE:
            *out_norm = A7IV_AF_STOCK_ICON_PLANE_NORM;
            *out_sel  = A7IV_AF_STOCK_ICON_PLANE_SEL;
            return;
        case A7IV_AFM_CLASS_INSECT:
            *out_norm = A7IV_AF_STOCK_ICON_INSECT_NORM;
            *out_sel  = A7IV_AF_STOCK_ICON_INSECT_SEL;
            return;
        case A7IV_AFM_CLASS_ANIMAL:
            *out_norm = A7IV_AF_STOCK_ICON_ANIMAL_NORM;
            *out_sel  = A7IV_AF_STOCK_ICON_ANIMAL_SEL;
            return;
        case A7IV_AFM_CLASS_BIRD:
            *out_norm = A7IV_AF_STOCK_ICON_BIRD_NORM;
            *out_sel  = A7IV_AF_STOCK_ICON_BIRD_SEL;
            return;
        case A7IV_AFM_CLASS_HUMAN:
            *out_norm = A7IV_AF_STOCK_ICON_HUMAN_NORM;
            *out_sel  = A7IV_AF_STOCK_ICON_HUMAN_SEL;
            return;
        default:
            break;
        }
    }
    if (e && e->host_slot == A7IV_AFM_SLOT_BED) {
        *out_norm = A7IV_AF_STOCK_ICON_BIRD_NORM;
        *out_sel  = A7IV_AF_STOCK_ICON_BIRD_SEL;
    } else if (e && (e->host_slot == A7IV_AFM_SLOT_HUMAN_PDN || e->host_slot == A7IV_AFM_SLOT_HUMAN_TRIO)) {
        *out_norm = A7IV_AF_STOCK_ICON_HUMAN_NORM;
        *out_sel  = A7IV_AF_STOCK_ICON_HUMAN_SEL;
    } else {
        *out_norm = A7IV_AF_STOCK_ICON_ANIMAL_NORM;
        *out_sel  = A7IV_AF_STOCK_ICON_ANIMAL_SEL;
    }
}

static inline uint64_t af_icon_cache_key(uint32_t crc, uint8_t is_synth) {
    return ((uint64_t)is_synth << 32) | (uint64_t)crc;
}

static inline void af_set_merged_row_icons_atomic(uint32_t store_idx, uint32_t res_norm, uint32_t res_sel) {
    if (store_idx >= A7IV_AF_MAX_MODELS) return;
    /* row_obj[4] is byte offset +0x20: r[8]=res_norm in low 32b, r[9]=res_sel in high 32b */
    uint64_t pair = ((uint64_t)res_sel << 32) | (uint64_t)res_norm;
    __atomic_store_n(&g_merged_subj_rows[A7IV_AF_STOCK_SUBJ_ROWS + store_idx][4], pair, __ATOMIC_RELEASE);
}

static int af_icon_neg_contains_locked(uint64_t key) {
    for (uint32_t i = 0u; i < g_icon_neg_count; ++i) {
        if (g_icon_neg_keys[i] == key) return 1;
    }
    return 0;
}

static void af_icon_neg_add_locked(uint64_t key) {
    if (af_icon_neg_contains_locked(key)) return;
    if (g_icon_neg_count < A7IV_AF_MAX_MODELS) {
        g_icon_neg_keys[g_icon_neg_count++] = key;
    }
}

static void af_destroy_icon_slot_locked(af_icon_slot_t *slot) {
    if (!slot || !g_appfw_base) return;
    typedef void (*imgdata_dtor_fn)(void *);
    imgdata_dtor_fn img_dtor = (imgdata_dtor_fn)(g_appfw_base + A7IV_AF_IMGDATA_DTOR_VA);
    if (slot->has_norm) img_dtor(slot->img_norm);
    if (slot->has_sel)  img_dtor(slot->img_sel);
    memset(slot, 0, sizeof(*slot));
}

static int af_create_icon_from_pal_locked(void *img_buf,
                                          const a7iv_afm_icon_v1_t *chunk,
                                          const uint16_t pal16[16],
                                          uint32_t *out_res_id) {
    if (!g_appfw_base || !img_buf || !chunk || !pal16 || !out_res_id) return -1;
    uintptr_t base = g_appfw_base;

    typedef void     (*img_ctor_fn)(void *);
    typedef void     (*img_dtor_fn)(void *);
    typedef void     (*param_ctor_fn)(void *, uint32_t, uint32_t, uint32_t);
    typedef uint32_t (*resmgr_create_fn)(const void *, void *);
    typedef void    *(*sys_get_fn)(void *);
    typedef void    *(*gfx_int_fn)(void *);
    typedef int      (*bmp_lock_fn)(void *, int, void **);
    typedef void     (*bmp_unlock_fn)(void *);
    typedef uint32_t (*get_resid_fn)(const void *);

    img_ctor_fn      img_ctor      = (img_ctor_fn)(base + A7IV_AF_IMGDATA_CTOR_VA);
    img_dtor_fn      img_dtor      = (img_dtor_fn)(base + A7IV_AF_IMGDATA_DTOR_VA);
    param_ctor_fn    param_ctor    = (param_ctor_fn)(base + A7IV_AF_CREATE_IMG_PARAM_VA);
    resmgr_create_fn resmgr_create = (resmgr_create_fn)(base + A7IV_AF_RESMGR_CREATE_IMG_VA);
    sys_get_fn       sys_get       = (sys_get_fn)(base + A7IV_AF_IMGDATA_SYS_GET_VA);
    gfx_int_fn       gfx_int       = (gfx_int_fn)(base + A7IV_AF_GFXIMG_GET_INT_VA);
    bmp_lock_fn      bmp_lock      = (bmp_lock_fn)(base + A7IV_AF_BMP_WRITE_LOCK_VA);
    bmp_unlock_fn    bmp_unlock    = (bmp_unlock_fn)(base + A7IV_AF_BMP_WRITE_UNLOCK_VA);
    get_resid_fn     get_resid     = (get_resid_fn)(base + A7IV_AF_IMGDATA_GET_RESID_VA);

    img_ctor(img_buf);

    uint64_t param[8];
    memset(param, 0, sizeof(param));
    param_ctor(param, A7IV_AF_ICON_STRIDE, A7IV_AF_ICON_H, 7u /* RGBA4444 */);

    void *bmp = NULL;
    int locked = 0;

    if ((resmgr_create(param, img_buf) & 0xFFu) == 0u) goto fail;
    void *gfx = sys_get(img_buf);
    if (!gfx) goto fail;
    bmp = gfx_int(gfx);
    if (!bmp) goto fail;

    void *pixels = NULL;
    if (bmp_lock(bmp, -1, &pixels) == 0) locked = 1;
    if (!locked || !pixels) goto fail;

    uint16_t *dst = (uint16_t *)pixels;
    memset(dst, 0, (size_t)A7IV_AF_ICON_STRIDE * A7IV_AF_ICON_H * sizeof(uint16_t));

    const uint8_t *src = chunk->pixels;
    size_t pi = 0u;
    for (uint32_t y = 0u; y < A7IV_AF_ICON_H; ++y) {
        uint16_t *row_dst = dst + y * A7IV_AF_ICON_STRIDE + A7IV_AF_ICON_XOFF;
        for (uint32_t x = 0u; x < A7IV_AF_ICON_W; x += 2u) {
            uint8_t b = src[pi++];
            row_dst[x]      = pal16[(b >> 4) & 0x0Fu];
            row_dst[x + 1u] = pal16[b & 0x0Fu];
        }
    }

    bmp_unlock(bmp);
    locked = 0;

    uint32_t rid = get_resid(img_buf);
    if (rid == 0u || rid == 0xFFFFFFFFu) goto fail;

    *out_res_id = rid;
    return 0;

fail:
    if (locked && bmp) bmp_unlock(bmp);
    img_dtor(img_buf);
    *out_res_id = 0u;
    return -1;
}

static int af_find_live_icon_slot_locked(uint32_t icon_crc, uint8_t is_synth) {
    for (uint32_t s = 0u; s < A7IV_AF_MAX_MODELS; ++s) {
        if (g_icon_slots[s].has_norm && g_icon_slots[s].has_sel &&
            g_icon_slots[s].is_synth == is_synth &&
            g_icon_slots[s].icon_crc32 == icon_crc) {
            return (int)s;
        }
    }
    return -1;
}

static void af_destroy_active_aux_icons_locked(void);

/* Synchronize merged Subject Detection custom rows [9..24] icons via GRM (UI thread ONLY!). */
static void af_sync_merged_icons_locked(void) {
    if (!g_appfw_base || g_cold_boot_init || !af_is_ui_thread()) return;

    uint32_t count = g_store_count;
    if (count > A7IV_AF_MAX_MODELS) count = A7IV_AF_MAX_MODELS;

    uint8_t  slot_keep[A7IV_AF_MAX_MODELS];
    int      row_slot[A7IV_AF_MAX_MODELS];
    uint8_t  use_stock[A7IV_AF_MAX_MODELS];
    uint32_t want_crcs[A7IV_AF_MAX_MODELS];
    uint8_t  want_synth[A7IV_AF_MAX_MODELS];
    char     want_badges[A7IV_AF_MAX_MODELS][4];

    memset(slot_keep, 0, sizeof(slot_keep));
    for (uint32_t i = 0u; i < count; ++i) {
        row_slot[i] = -1;
        use_stock[i] = 0u;
        want_badges[i][0] = '\0';

        if (g_store[i].has_icon) {
            want_synth[i] = 0u;
            want_crcs[i]  = g_store[i].icon_crc32;
        } else if ((g_store[i].flags & A7IV_AFM_FLAG_PREFER_STOCK_ICON) &&
                   g_store[i].subject_class >= A7IV_AFM_CLASS_CAR_TRAIN &&
                   g_store[i].subject_class <= A7IV_AFM_CLASS_MOTORSPORT) {
            use_stock[i] = 1u;
            continue;
        } else {
            af_derive_badge_label(g_store[i].badge, g_store[i].default_name, want_badges[i]);
            want_synth[i] = 1u;
            want_crcs[i]  = af_crc32_update(0xA704AF60u,
                                            (const uint8_t *)want_badges[i],
                                            strlen(want_badges[i]));
        }

        int s = af_find_live_icon_slot_locked(want_crcs[i], want_synth[i]);
        if (s >= 0) {
            slot_keep[s] = 1u;
            row_slot[i] = s;
        }
    }

    /* Phase 1: Atomically publish matched live icons & stock fallbacks BEFORE destroying any old slot. */
    for (uint32_t i = 0u; i < A7IV_AF_MAX_MODELS; ++i) {
        if (i < count && row_slot[i] >= 0) {
            const af_icon_slot_t *sl = &g_icon_slots[row_slot[i]];
            af_set_merged_row_icons_atomic(i, sl->res_norm, sl->res_sel);
        } else {
            uint32_t fn = A7IV_AF_STOCK_ICON_ANIMAL_NORM;
            uint32_t fs = A7IV_AF_STOCK_ICON_ANIMAL_SEL;
            if (i < count) af_stock_fallback_icons(&g_store[i], &fn, &fs);
            af_set_merged_row_icons_atomic(i, fn, fs);
        }
    }

    /* Phase 2: Destroy obsolete slots (now unreachable by Sony UI). */
    for (uint32_t s = 0u; s < A7IV_AF_MAX_MODELS; ++s) {
        if (!slot_keep[s] && (g_icon_slots[s].has_norm || g_icon_slots[s].has_sel)) {
            af_destroy_icon_slot_locked(&g_icon_slots[s]);
        }
    }
    if (count == 0u || g_active_idx < 0) {
        af_destroy_active_aux_icons_locked();
    }

    /* Phase 3: Materialize missing icons (AFMI file chunk or synthesized 70x60 box badge). */
    for (uint32_t i = 0u; i < count; ++i) {
        if (use_stock[i] || row_slot[i] >= 0) continue;

        /* Shared dedup across identical badges/icons */
        int dup = af_find_live_icon_slot_locked(want_crcs[i], want_synth[i]);
        if (dup >= 0) {
            af_set_merged_row_icons_atomic(i, g_icon_slots[dup].res_norm, g_icon_slots[dup].res_sel);
            continue;
        }

        uint64_t key = af_icon_cache_key(want_crcs[i], want_synth[i]);
        if (af_icon_neg_contains_locked(key)) continue;

        int free_s = -1;
        for (uint32_t s = 0u; s < A7IV_AF_MAX_MODELS; ++s) {
            if (!g_icon_slots[s].has_norm && !g_icon_slots[s].has_sel) {
                free_s = (int)s;
                break;
            }
        }
        if (free_s < 0) break;

        a7iv_afm_icon_v1_t chunk;
        int chunk_ok = 0;
        if (!want_synth[i]) {
            uint8_t raw_ic[A7IV_AF_ICON_CHUNK_SIZE];
            if (af_read_file_range(g_store[i].full_path, g_store[i].icon_offset,
                                   raw_ic, sizeof(raw_ic)) == 0 &&
                af_crc32(raw_ic, sizeof(raw_ic)) == g_store[i].icon_crc32 &&
                af_validate_icon_chunk(raw_ic, sizeof(raw_ic), &chunk) == 0) {
                chunk_ok = 1;
            }
        } else {
            af_synth_badge_icon_locked(want_badges[i], &chunk);
            chunk_ok = 1;
        }

        if (!chunk_ok) {
            af_icon_neg_add_locked(key);
            continue;
        }

        uint16_t pal_norm[16], pal_sel[16];
        memcpy(pal_norm, chunk.pal_norm, sizeof(pal_norm));
        memcpy(pal_sel, chunk.pal_sel, sizeof(pal_sel));

        af_icon_slot_t *sl = &g_icon_slots[free_s];
        memset(sl, 0, sizeof(*sl));
        uint32_t rn = 0u, rs = 0u;
        if (af_create_icon_from_pal_locked(sl->img_norm, &chunk, pal_norm, &rn) == 0) {
            sl->has_norm = 1u;
            sl->res_norm = rn;
            if (af_create_icon_from_pal_locked(sl->img_sel, &chunk, pal_sel, &rs) == 0) {
                sl->has_sel = 1u;
                sl->res_sel = rs;
                sl->icon_crc32 = want_crcs[i];
                sl->is_synth = want_synth[i];
                af_set_merged_row_icons_atomic(i, rn, rs);
            } else {
                af_destroy_icon_slot_locked(sl);
                af_icon_neg_add_locked(key);
            }
        } else {
            af_icon_neg_add_locked(key);
        }
    }

    g_icons_dirty = 0;
}

static uint32_t af_count_live_icon_slots_locked(void) {
    uint32_t n = 0u;
    for (uint32_t s = 0u; s < A7IV_AF_MAX_MODELS; ++s) {
        if (g_icon_slots[s].has_norm && g_icon_slots[s].has_sel) ++n;
    }
    return n;
}

static void af_destroy_aux_entry_locked(af_active_aux_icons_t *aux) {
    if (!aux) return;
    if (g_appfw_base) {
        typedef void (*imgdata_dtor_fn)(void *);
        imgdata_dtor_fn img_dtor = (imgdata_dtor_fn)(g_appfw_base + A7IV_AF_IMGDATA_DTOR_VA);
        if (aux->has_lcd_off) img_dtor(aux->img_lcd_off);
        if (aux->has_evf_on)  img_dtor(aux->img_evf_on);
        if (aux->has_evf_off) img_dtor(aux->img_evf_off);
    }
    memset(aux, 0, sizeof(*aux));
}

static void af_destroy_active_aux_icons_locked(void) {
    af_destroy_aux_entry_locked(&g_active_aux_pool[0]);
    af_destroy_aux_entry_locked(&g_active_aux_pool[1]);
    g_active_aux_cur = 0u;
    g_aux_attempt_crc = 0u;
    g_aux_attempt_synth = 0u;
    g_aux_attempted = 0u;
}

/* Create a 58x50 EVF RGBA4444 icon (stride=64, xoff=3) downsampled from a 70x60 AFMI/synth chunk. */
static int af_create_evf_icon_from_pal_locked(void *img_buf,
                                              const a7iv_afm_icon_v1_t *chunk,
                                              const uint16_t pal16[16],
                                              uint32_t *out_res_id) {
    if (!g_appfw_base || !img_buf || !chunk || !pal16 || !out_res_id) return -1;
    uintptr_t base = g_appfw_base;

    typedef void     (*img_ctor_fn)(void *);
    typedef void     (*img_dtor_fn)(void *);
    typedef void     (*param_ctor_fn)(void *, uint32_t, uint32_t, uint32_t);
    typedef uint32_t (*resmgr_create_fn)(const void *, void *);
    typedef void    *(*sys_get_fn)(void *);
    typedef void    *(*gfx_int_fn)(void *);
    typedef int      (*bmp_lock_fn)(void *, int, void **);
    typedef void     (*bmp_unlock_fn)(void *);
    typedef uint32_t (*get_resid_fn)(const void *);

    img_ctor_fn      img_ctor      = (img_ctor_fn)(base + A7IV_AF_IMGDATA_CTOR_VA);
    img_dtor_fn      img_dtor      = (img_dtor_fn)(base + A7IV_AF_IMGDATA_DTOR_VA);
    param_ctor_fn    param_ctor    = (param_ctor_fn)(base + A7IV_AF_CREATE_IMG_PARAM_VA);
    resmgr_create_fn resmgr_create = (resmgr_create_fn)(base + A7IV_AF_RESMGR_CREATE_IMG_VA);
    sys_get_fn       sys_get       = (sys_get_fn)(base + A7IV_AF_IMGDATA_SYS_GET_VA);
    gfx_int_fn       gfx_int       = (gfx_int_fn)(base + A7IV_AF_GFXIMG_GET_INT_VA);
    bmp_lock_fn      bmp_lock      = (bmp_lock_fn)(base + A7IV_AF_BMP_WRITE_LOCK_VA);
    bmp_unlock_fn    bmp_unlock    = (bmp_unlock_fn)(base + A7IV_AF_BMP_WRITE_UNLOCK_VA);
    get_resid_fn     get_resid     = (get_resid_fn)(base + A7IV_AF_IMGDATA_GET_RESID_VA);

    img_ctor(img_buf);

    uint64_t param[8];
    memset(param, 0, sizeof(param));
    param_ctor(param, A7IV_AF_EVF_ICON_STRIDE, A7IV_AF_EVF_ICON_H, 7u /* RGBA4444 */);

    void *bmp = NULL;
    int locked = 0;

    if ((resmgr_create(param, img_buf) & 0xFFu) == 0u) goto fail;
    void *gfx = sys_get(img_buf);
    if (!gfx) goto fail;
    bmp = gfx_int(gfx);
    if (!bmp) goto fail;

    void *pixels = NULL;
    if (bmp_lock(bmp, -1, &pixels) == 0) locked = 1;
    if (!locked || !pixels) goto fail;

    uint16_t *dst = (uint16_t *)pixels;
    memset(dst, 0, (size_t)A7IV_AF_EVF_ICON_STRIDE * A7IV_AF_EVF_ICON_H * sizeof(uint16_t));

    const uint8_t *src = chunk->pixels;
    for (uint32_t y = 0u; y < A7IV_AF_EVF_ICON_H; ++y) {
        uint32_t sy = (y * A7IV_AF_ICON_H + (A7IV_AF_EVF_ICON_H / 2u)) / A7IV_AF_EVF_ICON_H;
        if (sy >= A7IV_AF_ICON_H) sy = A7IV_AF_ICON_H - 1u;
        uint16_t *row_dst = dst + y * A7IV_AF_EVF_ICON_STRIDE + A7IV_AF_EVF_ICON_XOFF;
        for (uint32_t x = 0u; x < A7IV_AF_EVF_ICON_W; ++x) {
            uint32_t sx = (x * A7IV_AF_ICON_W + (A7IV_AF_EVF_ICON_W / 2u)) / A7IV_AF_EVF_ICON_W;
            if (sx >= A7IV_AF_ICON_W) sx = A7IV_AF_ICON_W - 1u;
            uint8_t byte_v = src[(sy * A7IV_AF_ICON_W + sx) >> 1];
            uint8_t idx = (sx & 1u) ? (byte_v & 0x0Fu) : ((byte_v >> 4) & 0x0Fu);
            row_dst[x] = pal16[idx];
        }
    }

    bmp_unlock(bmp);
    locked = 0;

    uint32_t rid = get_resid(img_buf);
    if (rid == 0u || rid == 0xFFFFFFFFu) goto fail;

    *out_res_id = rid;
    return 0;

fail:
    if (locked && bmp) bmp_unlock(bmp);
    img_dtor(img_buf);
    *out_res_id = 0u;
    return -1;
}

static void af_ensure_active_aux_icons_locked(uint32_t store_idx) {
    if (!g_appfw_base || g_cold_boot_init || !af_is_ui_thread()) return;
    if (store_idx >= g_store_count) return;
    const af_model_entry_t *e = &g_store[store_idx];

    uint32_t want_crc = 0u;
    uint8_t want_synth = 0u;
    char badge[4];
    badge[0] = '\0';

    if (e->has_icon) {
        want_synth = 0u;
        want_crc = e->icon_crc32;
    } else {
        af_derive_badge_label(e->badge, e->default_name, badge);
        want_synth = 1u;
        want_crc = af_crc32_update(0xA704AF60u, (const uint8_t *)badge, strlen(badge));
    }

    /* [M8] Preserve live active aux GRM ResIDs when icon CRC & synth flag already match. */
    const af_active_aux_icons_t *cur_aux = &g_active_aux_pool[g_active_aux_cur];
    if ((cur_aux->has_lcd_off || cur_aux->has_evf_on || cur_aux->has_evf_off) &&
        cur_aux->icon_crc32 == want_crc &&
        cur_aux->is_synth == want_synth) {
        g_aux_attempted = 1u;
        g_aux_attempt_crc = want_crc;
        g_aux_attempt_synth = want_synth;
        return;
    }

    if (g_aux_attempted &&
        g_aux_attempt_crc == want_crc &&
        g_aux_attempt_synth == want_synth) {
        return;
    }
    g_aux_attempted = 1u;
    g_aux_attempt_crc = want_crc;
    g_aux_attempt_synth = want_synth;

    a7iv_afm_icon_v1_t chunk;
    int chunk_ok = 0;
    if (!want_synth) {
        uint8_t raw_ic[A7IV_AF_ICON_CHUNK_SIZE];
        if (af_read_file_range(e->full_path, e->icon_offset, raw_ic, sizeof(raw_ic)) == 0 &&
            af_crc32(raw_ic, sizeof(raw_ic)) == e->icon_crc32 &&
            af_validate_icon_chunk(raw_ic, sizeof(raw_ic), &chunk) == 0) {
            chunk_ok = 1;
        }
    } else {
        af_synth_badge_icon_locked(badge, &chunk);
        chunk_ok = 1;
    }
    if (!chunk_ok) {
        af_destroy_aux_entry_locked(&g_active_aux_pool[g_active_aux_cur]);
        return;
    }

    /* Double-buffered publish-before-destroy (never memcpy live libra::ImageData objects). */
    uint8_t old_idx = g_active_aux_cur;
    uint8_t new_idx = (uint8_t)(old_idx ^ 1u);
    af_active_aux_icons_t *dst = &g_active_aux_pool[new_idx];
    af_destroy_aux_entry_locked(dst);

    uint16_t pal_norm[16];
    memcpy(pal_norm, chunk.pal_norm, sizeof(pal_norm));
    uint32_t rid = 0u;
    if (af_create_icon_from_pal_locked(dst->img_lcd_off, &chunk, k_sony_pal_off, &rid) == 0) {
        dst->has_lcd_off = 1u;
        dst->res_lcd_off = rid;
    }
    if (af_create_evf_icon_from_pal_locked(dst->img_evf_on, &chunk, pal_norm, &rid) == 0) {
        dst->has_evf_on = 1u;
        dst->res_evf_on = rid;
    }
    if (af_create_evf_icon_from_pal_locked(dst->img_evf_off, &chunk, k_sony_pal_off, &rid) == 0) {
        dst->has_evf_off = 1u;
        dst->res_evf_off = rid;
    }
    dst->icon_crc32 = want_crc;
    dst->is_synth = want_synth;
    g_active_aux_cur = new_idx;
    af_destroy_aux_entry_locked(&g_active_aux_pool[old_idx]);
}

static uint32_t af_stock_class_fn_icon(const af_model_entry_t *e, int is_evf) {
    if (e && (e->flags & A7IV_AFM_FLAG_PREFER_STOCK_ICON)) {
        switch (e->subject_class) {
        case A7IV_AFM_CLASS_CAR_TRAIN:
        case A7IV_AFM_CLASS_VEHICLE:
        case A7IV_AFM_CLASS_MOTORSPORT:
            return is_evf ? A7IV_AF_EVF_FN_CAR : A7IV_AF_STOCK_ICON_CAR_NORM;
        case A7IV_AFM_CLASS_AIRPLANE:
            return is_evf ? A7IV_AF_EVF_FN_PLANE : A7IV_AF_STOCK_ICON_PLANE_NORM;
        case A7IV_AFM_CLASS_INSECT:
            return is_evf ? A7IV_AF_EVF_FN_INSECT : A7IV_AF_STOCK_ICON_INSECT_NORM;
        case A7IV_AFM_CLASS_ANIMAL:
            return is_evf ? A7IV_AF_EVF_FN_ANIMAL : A7IV_AF_STOCK_ICON_ANIMAL_NORM;
        case A7IV_AFM_CLASS_BIRD:
            return is_evf ? A7IV_AF_EVF_FN_BIRD : A7IV_AF_STOCK_ICON_BIRD_NORM;
        case A7IV_AFM_CLASS_HUMAN:
            return is_evf ? A7IV_AF_EVF_FN_HUMAN : A7IV_AF_STOCK_ICON_HUMAN_NORM;
        default:
            break;
        }
    }
    return 0u;
}

static uint32_t af_stock_class_osd_icon(const af_model_entry_t *e, int is_evf, int is_off) {
    if (e && (e->flags & A7IV_AFM_FLAG_PREFER_STOCK_ICON)) {
        switch (e->subject_class) {
        case A7IV_AFM_CLASS_CAR_TRAIN:
        case A7IV_AFM_CLASS_VEHICLE:
        case A7IV_AFM_CLASS_MOTORSPORT:
            return is_evf ? (is_off ? A7IV_AF_OSD_EVF_OFF_CAR : A7IV_AF_OSD_EVF_ON_CAR)
                          : (is_off ? A7IV_AF_OSD_LCD_OFF_CAR : A7IV_AF_OSD_LCD_ON_CAR);
        case A7IV_AFM_CLASS_AIRPLANE:
            return is_evf ? (is_off ? A7IV_AF_OSD_EVF_OFF_PLANE : A7IV_AF_OSD_EVF_ON_PLANE)
                          : (is_off ? A7IV_AF_OSD_LCD_OFF_PLANE : A7IV_AF_OSD_LCD_ON_PLANE);
        case A7IV_AFM_CLASS_INSECT:
            return is_evf ? (is_off ? A7IV_AF_OSD_EVF_OFF_INSECT : A7IV_AF_OSD_EVF_ON_INSECT)
                          : (is_off ? A7IV_AF_OSD_LCD_OFF_INSECT : A7IV_AF_OSD_LCD_ON_INSECT);
        case A7IV_AFM_CLASS_ANIMAL:
            return is_evf ? (is_off ? A7IV_AF_OSD_EVF_OFF_ANIMAL : A7IV_AF_OSD_EVF_ON_ANIMAL)
                          : (is_off ? A7IV_AF_OSD_LCD_OFF_ANIMAL : A7IV_AF_OSD_LCD_ON_ANIMAL);
        case A7IV_AFM_CLASS_BIRD:
            return is_evf ? (is_off ? A7IV_AF_OSD_EVF_OFF_BIRD : A7IV_AF_OSD_EVF_ON_BIRD)
                          : (is_off ? A7IV_AF_OSD_LCD_OFF_BIRD : A7IV_AF_OSD_LCD_ON_BIRD);
        case A7IV_AFM_CLASS_HUMAN:
            return is_evf ? (is_off ? A7IV_AF_OSD_EVF_OFF_HUMAN : A7IV_AF_OSD_EVF_ON_HUMAN)
                          : (is_off ? A7IV_AF_OSD_LCD_OFF_HUMAN : A7IV_AF_OSD_LCD_ON_HUMAN);
        default:
            break;
        }
    }
    return 0u;
}

/* ---------- Status Reporting & Menu Sync ---------- */
static void af_write_status_locked(const char *op) {
    if (op && op[0]) {
        snprintf(g_last_op, sizeof(g_last_op), "%.31s", op);
    }
    char buf[512];
    int n = snprintf(
        buf, sizeof(buf),
        "state=%s op=%s version=%u gen=%u store_count=%u active=%d slot=%u "
        "active_crc=0x%08X active_name=%s reloads=%u binds=%u err=%d got=%d "
        "s1=%u:%d:%c:%u:%u:%d s2=%u:%d:%c:%u:%u:%d fmask=0x%x merged=%d sw=%d relro=%d icons=%u\n",
        (g_last_err == 0) ? "OK" : "ERR",
        g_last_op,
        AF_PLUGIN_VERSION,
        g_worker_gen,
        g_store_count,
        (g_active_idx >= 0) ? 1 : 0,
        (unsigned)g_active_slot,
        g_active_hdr_crc,
        (g_active_idx >= 0 && g_active_name[0]) ? g_active_name : "Stock",
        g_reload_count,
        g_bind_count,
        g_last_err,
        g_got_hooked,
        g_slot_scan[0].count, g_slot_scan[0].mounted,
        (g_slot_scan[0].drive >= 'A' && g_slot_scan[0].drive <= 'Z') ? g_slot_scan[0].drive : '-',
        g_slot_scan[0].media_type, g_slot_scan[0].rej_count, g_slot_scan[0].last_rej_rc,
        g_slot_scan[1].count, g_slot_scan[1].mounted,
        (g_slot_scan[1].drive >= 'A' && g_slot_scan[1].drive <= 'Z') ? g_slot_scan[1].drive : '-',
        g_slot_scan[1].media_type, g_slot_scan[1].rej_count, g_slot_scan[1].last_rej_rc,
        g_last_fsys_mask,
        g_merged_hooked,
        g_sw_merged_hooked,
        g_relro_hooked,
        af_count_live_icon_slots_locked());
    if (n <= 0) return;
    if ((size_t)n >= sizeof(buf)) n = (int)(sizeof(buf) - 1u);

    int fd = open(g_status_tmp, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0) return;
    (void)write(fd, buf, (size_t)n);
    close(fd);
    (void)rename(g_status_tmp, g_status_path);
}

static uint32_t af_sw_custom_count_locked(void) {
    return (g_store_count > A7IV_AF_SW_MAX_CUSTOM) ? A7IV_AF_SW_MAX_CUSTOM : g_store_count;
}

static void af_sync_menu_row_counts_locked(void) {
    /* Merged Subject Detection page: stock 9 rows + g_store_count custom rows */
    ((uint32_t *)g_merged_subj_page)[21] = A7IV_AF_STOCK_SUBJ_ROWS + g_store_count;

    /* Merged Switch Subject Detection Setting (538/526): stock 8 rows + <= 9 custom rows (scr7181_0002 cap=12) */
    ((uint32_t *)g_merged_sw_page)[21] = A7IV_AF_STOCK_SW_ROWS + af_sw_custom_count_locked();

    /* Slot 1 & Slot 2 import pages: row[0]=hidden status, row[1..count]=card .afm files */
    ((uint32_t *)g_import_s1_page_obj)[21] = 1u + g_slot_scan[0].count;
    ((uint32_t *)g_import_s2_page_obj)[21] = 1u + g_slot_scan[1].count;

    /* Delete page: row[0]=hidden status, row[1]=Delete All, row[2..1+store_count]=models */
    ((uint32_t *)g_delete_page_obj)[21] = (g_store_count > 0u) ? (2u + g_store_count) : 1u;
}

static void af_kick_ui(void) {
    if (!g_appfw_base || !g_bridge) return;
    void *upd = __atomic_load_n(&g_bridge->ui_updater, __ATOMIC_ACQUIRE);
    if (!upd) return;
    typedef void (*ui_notify_fn)(void *, uint32_t);
    ui_notify_fn notify = (ui_notify_fn)(g_appfw_base + AF_UI_NOTIFY_VA);
    notify(upd, 0u);
}

/* ---------- /cert/af/ Persistent Store & active.state ---------- */
static int af_entry_cmp(const void *a, const void *b) {
    const af_model_entry_t *ea = (const af_model_entry_t *)a;
    const af_model_entry_t *eb = (const af_model_entry_t *)b;
    return strcmp(ea->filename, eb->filename);
}

static int af_streq_ci(const char *a, const char *b);

static int af_find_store_by_filename_locked(const char *fname) {
    /* /cert/af lives on case-insensitive FAT12; use ASCII case-insensitive match so
     * FAT32 uppercase SFN ("CAR.AFM") matches exFAT ("car.afm") on cross-card updates. */
    for (uint32_t i = 0u; i < g_store_count; ++i) {
        if (af_streq_ci(g_store[i].filename, fname)) return (int)i;
    }
    return -1;
}

static void af_populate_entry_from_hdr(af_model_entry_t *e, const char *fname, const char *full,
                                       const a7iv_afm_header_v1_t *h, uint8_t via_fsys) {
    memset(e, 0, sizeof(*e));
    snprintf(e->filename, sizeof(e->filename), "%.63s", fname);
    memcpy(e->default_name, h->default_name, sizeof(e->default_name));
    memcpy(e->default_desc, h->default_desc, sizeof(e->default_desc));
    memcpy(e->disp_name, h->default_name, sizeof(e->disp_name));
    memcpy(e->disp_desc, h->default_desc, sizeof(e->disp_desc));
    memcpy(e->badge, h->badge, sizeof(e->badge));
    snprintf(e->full_path, sizeof(e->full_path), "%.255s", full);
    e->total_size    = h->total_size;
    e->header_crc32  = h->header_crc32;
    e->icon_offset   = h->icon_offset;
    e->icon_crc32    = h->icon_crc32;
    e->i18n_offset   = h->i18n_offset;
    e->i18n_size     = h->i18n_size;
    e->flags         = h->flags;
    e->host_slot     = h->host_slot;
    e->section_count = h->section_count;
    e->subject_class = h->subject_class;
    e->has_icon      = (h->flags & A7IV_AFM_FLAG_HAS_ICON) ? 1u : 0u;
    e->has_i18n      = (h->flags & A7IV_AFM_FLAG_HAS_I18N) ? 1u : 0u;
    e->via_fsys      = via_fsys;
    e->switch_enabled = 1u;
}

static int af_load_switch_state_from_disk(a7iv_af_switch_disk_t *out_sw) {
    char sw_path[256];
    snprintf(sw_path, sizeof(sw_path), "%.159s/switch.state", g_store_dir);
    size_t got = 0u;
    if (af_read_file_exact(sw_path, (uint8_t *)out_sw, sizeof(*out_sw), &got) != 0 ||
        got != sizeof(*out_sw)) {
        return -1;
    }
    if (out_sw->magic != A7IV_AF_SWITCH_MAGIC || out_sw->version != A7IV_AF_SWITCH_VERSION) return -2;
    if (out_sw->count > A7IV_AF_MAX_MODELS) return -3;
    uint32_t calc = af_crc32(out_sw, offsetof(a7iv_af_switch_disk_t, state_crc32));
    if (calc != out_sw->state_crc32) return -4;
    for (uint32_t i = 0u; i < out_sw->count; ++i) {
        if (out_sw->entries[i].filename[sizeof(out_sw->entries[i].filename) - 1u] != '\0') return -5;
    }
    return 0;
}

static int af_save_switch_state_to_disk(const a7iv_af_switch_disk_t *sw) {
    a7iv_af_switch_disk_t copy = *sw;
    copy.magic = A7IV_AF_SWITCH_MAGIC;
    copy.version = A7IV_AF_SWITCH_VERSION;
    copy.reserved = 0u;
    copy.state_crc32 = af_crc32(&copy, offsetof(a7iv_af_switch_disk_t, state_crc32));
    char sw_path[256];
    snprintf(sw_path, sizeof(sw_path), "%.159s/switch.state", g_store_dir);
    return af_write_atomic(g_store_dir, ".switch.tmp", sw_path, &copy, sizeof(copy), 1);
}

static void af_snapshot_switch_state_locked(a7iv_af_switch_disk_t *out_sw) {
    memset(out_sw, 0, sizeof(*out_sw));
    out_sw->magic = A7IV_AF_SWITCH_MAGIC;
    out_sw->version = A7IV_AF_SWITCH_VERSION;
    out_sw->count = g_store_count;
    for (uint32_t i = 0u; i < g_store_count && i < A7IV_AF_MAX_MODELS; ++i) {
        snprintf(out_sw->entries[i].filename, sizeof(out_sw->entries[i].filename), "%.63s", g_store[i].filename);
        out_sw->entries[i].enabled = g_store[i].switch_enabled ? 1u : 0u;
    }
}

static void af_apply_switch_state_locked(void) {
    a7iv_af_switch_disk_t sw;
    if (af_load_switch_state_from_disk(&sw) != 0) return;
    for (uint32_t i = 0u; i < g_store_count; ++i) {
        for (uint32_t j = 0u; j < sw.count; ++j) {
            if (af_streq_ci(g_store[i].filename, sw.entries[j].filename)) {
                g_store[i].switch_enabled = sw.entries[j].enabled ? 1u : 0u;
                break;
            }
        }
    }
}

static void af_reload_store_locked(void) {
    g_store_count = 0u;
    g_icons_dirty = 1;
    g_icon_neg_count = 0u;
    /* [M8] Keep g_aux_attempted intact when active aux pool already holds live GRM ResIDs
     * so importing/deleting unrelated .afm models never invalidates active EVF/LCD sprites. */
    const af_active_aux_icons_t *cur_aux = &g_active_aux_pool[g_active_aux_cur];
    if (!cur_aux->has_lcd_off && !cur_aux->has_evf_on && !cur_aux->has_evf_off) {
        g_aux_attempted = 0u;
    }

    DIR *dp = opendir(g_store_dir);
    if (!dp) {
        g_active_idx = -1;
        af_sync_menu_row_counts_locked();
        return;
    }
    struct dirent *de;
    uint8_t hdr_buf[A7IV_AFM_HEADER_SIZE];
    while ((de = readdir(dp)) != NULL && g_store_count < A7IV_AF_MAX_MODELS) {
        if (!af_is_valid_ascii_afm_name(de->d_name)) continue;
        char full[256];
        snprintf(full, sizeof(full), "%.159s/%.63s", g_store_dir, de->d_name);
        int fd = open(full, O_RDONLY);
        if (fd < 0) continue;
        off_t sz = af_fd_size(fd);
        if (sz < (off_t)A7IV_AFM_HEADER_SIZE || (uint64_t)sz > (uint64_t)A7IV_AFM_MAX_FILE_SIZE) {
            close(fd);
            continue;
        }
        ssize_t r = read(fd, hdr_buf, sizeof(hdr_buf));
        close(fd);
        if (r != (ssize_t)sizeof(hdr_buf)) continue;

        a7iv_afm_header_v1_t h;
        if (af_validate_header_256(hdr_buf, (uint64_t)sz, &h) != 0) continue;

        af_model_entry_t *e = &g_store[g_store_count++];
        af_populate_entry_from_hdr(e, de->d_name, full, &h, 0u);
    }
    closedir(dp);

    if (g_store_count > 1u) {
        qsort(g_store, g_store_count, sizeof(af_model_entry_t), af_entry_cmp);
    }

    uint32_t cur_lang = af_get_cur_lang();
    g_cached_lang = cur_lang;
    for (uint32_t i = 0u; i < g_store_count; ++i) {
        af_resolve_entry_i18n_locked(&g_store[i], cur_lang);
    }
    af_apply_switch_state_locked();

    if (g_active_filename[0]) {
        g_active_idx = af_find_store_by_filename_locked(g_active_filename);
        if (g_active_idx < 0) {
            g_active_slot = A7IV_AFM_SLOT_NONE;
            g_active_hdr_crc = 0u;
            g_active_filename[0] = '\0';
            g_active_name[0] = '\0';
        }
    } else {
        g_active_idx = -1;
    }
    __atomic_store_n(&g_active_custom_atomic, (g_active_idx >= 0) ? 1 : 0, __ATOMIC_RELEASE);
    af_sync_menu_row_counts_locked();
}

static int af_save_state_to_disk(int active, uint8_t host_slot, uint32_t hdr_crc, const char *filename) {
    a7iv_af_state_disk_t st;
    memset(&st, 0, sizeof(st));
    st.magic = A7IV_AF_STATE_MAGIC;
    st.version = A7IV_AF_STATE_VERSION;
    st.active = active ? 1u : 0u;
    st.host_slot = active ? (uint32_t)host_slot : 0u;
    st.header_crc32 = active ? hdr_crc : 0u;
    if (active && filename && filename[0]) {
        snprintf(st.filename, sizeof(st.filename), "%.63s", filename);
    }
    st.state_crc32 = af_crc32(&st, offsetof(a7iv_af_state_disk_t, state_crc32));

    char state_path[256];
    snprintf(state_path, sizeof(state_path), "%.159s/active.state", g_store_dir);
    return af_write_atomic(g_store_dir, ".state.tmp", state_path, &st, sizeof(st), 1);
}

static int af_load_state_from_disk(a7iv_af_state_disk_t *out_st) {
    char state_path[256];
    snprintf(state_path, sizeof(state_path), "%.159s/active.state", g_store_dir);
    size_t got = 0u;
    if (af_read_file_exact(state_path, (uint8_t *)out_st, sizeof(*out_st), &got) != 0 ||
        got != sizeof(*out_st)) {
        return -1;
    }
    if (out_st->magic != A7IV_AF_STATE_MAGIC || out_st->version != A7IV_AF_STATE_VERSION) return -2;
    if (out_st->filename[sizeof(out_st->filename) - 1u] != '\0') return -3;
    uint32_t calc = af_crc32(out_st, offsetof(a7iv_af_state_disk_t, state_crc32));
    if (calc != out_st->state_crc32) return -4;
    return 0;
}

/* ---------- Runtime Sony libInfraFsys.so (PrFILE2) Resolution (Zero DT_NEEDED) ---------- */
static void af_fsys_resolve_locked(void) {
    if (g_fsys.fsys_ok) return;
    if (!g_fsys.dl_fsys) {
        g_fsys.dl_fsys = dlopen("/usr/lib/libInfraFsys.so", RTLD_LAZY | RTLD_NOLOAD);
    }
    void *fh = g_fsys.dl_fsys ? g_fsys.dl_fsys : RTLD_DEFAULT;
    g_fsys.get_drives = (fsys_get_mount_drives_fn)dlsym(fh, "Fsys_GetMountDrives");
    g_fsys.find_first = (fsys_find_first_fn)dlsym(fh, "Fsys_FindFirst");
    g_fsys.find_next  = (fsys_find_next_fn)dlsym(fh, "Fsys_FindNext");
    g_fsys.open_fn    = (fsys_open_fn)dlsym(fh, "Fsys_Open");
    g_fsys.seek_fn    = (fsys_seek_fn)dlsym(fh, "Fsys_Seek");
    g_fsys.read_fn    = (fsys_read_fn)dlsym(fh, "Fsys_Read");
    g_fsys.close_fn   = (fsys_close_fn)dlsym(fh, "Fsys_Close");
    if (g_fsys.get_drives && g_fsys.find_first && g_fsys.find_next &&
        g_fsys.open_fn && g_fsys.read_fn && g_fsys.close_fn) {
        g_fsys.fsys_ok = 1;
    }
    if (!g_fsys.mpr_msidconv) {
        if (!g_fsys.dl_mpr) {
            g_fsys.dl_mpr = dlopen("/usr/lib/libmpr.so", RTLD_LAZY | RTLD_NOLOAD);
        }
        void *mh = g_fsys.dl_mpr ? g_fsys.dl_mpr : RTLD_DEFAULT;
        g_fsys.mpr_msidconv = dlsym(mh, "_ZN3mpr10g_msidconvE");
    }
}

static char af_norm_drive_letter(unsigned char c) {
    if (c >= 'a' && c <= 'z') c = (unsigned char)(c - 'a' + 'A');
    return (c >= 'A' && c <= 'Z') ? (char)c : 0;
}

static int af_streq_ci(const char *a, const char *b) {
    if (!a || !b) return 0;
    while (*a && *b) {
        if (af_ascii_upper(*a) != af_ascii_upper(*b)) return 0;
        ++a;
        ++b;
    }
    return (*a == '\0' && *b == '\0') ? 1 : 0;
}

static int af_has_afm_ext_ci(const char *name) {
    if (!name) return 0;
    size_t len = strlen(name);
    if (len < 5u) return 0;
    return name[len - 4u] == '.' &&
           af_ascii_upper(name[len - 3u]) == 'A' &&
           af_ascii_upper(name[len - 2u]) == 'F' &&
           af_ascii_upper(name[len - 1u]) == 'M';
}

/* Resolve physical slot (0=Slot 1, 1=Slot 2) to PrFILE2 drive letter & media_type.
 * Verified in official 6.02 appFw.so (sub_3139794 Custom LUT, sub_27DF584 Gridline,
 * sub_2F1F1C8 CAMSET/SCENE, sub_31594AC media status):
 *   0x07FDB188 + 0x70 * phys_slot:
 *     +0x00 (+0):  uint32_t media_id
 *     +0x19 (+25): uint8_t  drive_letter ('A'..'Z', authoritative for BOTH SD & CFa!)
 *     +0x1C (+28): uint32_t media_type   (3=SD, 9=CFexpress Type A)
 *     +0x28 (+40): uint32_t ready        (!= 0 when mounted/usable)
 * Falls back to libmpr.so _ZN3mpr10g_msidconvE only if +25 is 0. */
static char af_fsys_resolve_slot_drive_locked(uint32_t phys_slot, uint32_t mask, uint32_t *out_mtype) {
    if (out_mtype) *out_mtype = 0u;
    if (phys_slot > 1u) return 0;
    if (g_appfw_base) {
        uintptr_t slot_va = g_appfw_base + AF_MEDIA_ID_BASE_VA + (phys_slot ? 0x70u : 0u);
        uint32_t media_id = *(const volatile uint32_t *)(slot_va + 0u);
        char     direct_d = af_norm_drive_letter(*(const volatile unsigned char *)(slot_va + 25u));
        uint32_t mtype    = *(const volatile uint32_t *)(slot_va + 28u);
        uint32_t ready    = *(const volatile uint32_t *)(slot_va + 40u);
        if (out_mtype) *out_mtype = mtype;

        if (direct_d != 0) {
            if ((mask & (1u << (direct_d - 'A'))) != 0u || (mask == 0u && ready != 0u)) {
                return direct_d;
            }
        }
        if (mask != 0u && g_fsys.mpr_msidconv && media_id != 0u && media_id != 0xFFFFFFFFu) {
            const unsigned char *tbl = (const unsigned char *)g_fsys.mpr_msidconv;
            for (uint32_t i = 0u; i < 4u; ++i) {
                uint32_t mid = *(const volatile uint32_t *)(tbl + i * 128u + 124u);
                char drv = af_norm_drive_letter(tbl[i * 128u]);
                if (mid == media_id && drv != 0) {
                    if (mask & (1u << (drv - 'A'))) return drv;
                }
            }
        }
        return 0;
    }
    if (mask & (1u << phys_slot)) return (char)('A' + phys_slot);
    return 0;
}

static int af_fsys_read_range(const char *fsys_path, uint32_t offset, uint8_t *buf, uint32_t want_len) {
    if (!g_fsys.fsys_ok || !fsys_path || !fsys_path[0]) return -1;
    if (offset > 0u && !g_fsys.seek_fn) return -3;
    uint64_t handle = 0u;
    if (g_fsys.open_fn(fsys_path, &handle, 1 /* O_RDONLY */) != 0 || handle == 0u) {
        return -1;
    }
    if (offset > 0u) {
        if (g_fsys.seek_fn(handle, (int64_t)offset, 0 /* SEEK_SET */, NULL) != 0) {
            (void)g_fsys.close_fn(handle);
            return -4;
        }
    }
    uint32_t got = 0u;
    while (got < want_len) {
        int32_t r = g_fsys.read_fn(handle, buf + got, want_len - got);
        if (r <= 0) break;
        got += (uint32_t)r;
    }
    (void)g_fsys.close_fn(handle);
    return (got == want_len) ? 0 : -2;
}

static int af_fsys_read_bytes(const char *fsys_path, uint8_t *buf, uint32_t want_len) {
    return af_fsys_read_range(fsys_path, 0u, buf, want_len);
}

static void af_slot_append_unique_locked(af_slot_scan_t *sc, const af_model_entry_t *ent) {
    if (!sc || !ent) return;
    for (uint32_t j = 0u; j < sc->count; ++j) {
        if (af_streq_ci(sc->files[j].filename, ent->filename)) return;
    }
    if (sc->count >= A7IV_AF_MAX_CARD_FILES) return;
    sc->files[sc->count++] = *ent;
}

static int af_is_safe_card_afm_name(const char *name) {
    if (!name || !name[0] || name[0] == '.') return 0;
    size_t len = strlen(name);
    if (len < 5u || len > 127u) return 0;
    if (strstr(name, "..") != NULL) return 0;
    for (size_t i = 0u; i < len; ++i) {
        unsigned char c = (unsigned char)name[i];
        if (c < 0x20u || c == 0x7Fu || c == '/' || c == '\\') return 0;
    }
    return af_has_afm_ext_ci(name);
}

/* Convert any valid card filename (may contain spaces, (), UTF-8/Chinese, leading '_', etc.)
 * into a guaranteed-safe pure-ASCII /cert/af/ store filename passing af_is_valid_ascii_afm_name(). */
static void af_sanitize_store_filename(const char *raw_name, uint32_t hdr_crc, char out[64]) {
    if (raw_name && af_is_valid_ascii_afm_name(raw_name)) {
        snprintf(out, 64u, "%.63s", raw_name);
        return;
    }
    size_t rlen = raw_name ? strlen(raw_name) : 0u;
    size_t stem_len = (rlen >= 4u && af_has_afm_ext_ci(raw_name)) ? (rlen - 4u) : rlen;
    char stem[48];
    size_t j = 0u;
    int prev_us = 1;
    int had_alnum = 0;
    for (size_t i = 0u; i < stem_len && j < 42u; ++i) {
        unsigned char c = (unsigned char)raw_name[i];
        if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9')) {
            stem[j++] = (char)c;
            prev_us = 0;
            had_alnum = 1;
        } else if (c == '-' || c == '_') {
            if (!prev_us && j > 0u) {
                stem[j++] = (char)c;
                prev_us = 1;
            }
        } else {
            if (!prev_us && j > 0u) {
                stem[j++] = '_';
                prev_us = 1;
            }
        }
    }
    while (j > 0u && (stem[j - 1u] == '_' || stem[j - 1u] == '-')) --j;
    stem[j] = '\0';

    if (!had_alnum || j == 0u) {
        snprintf(out, 64u, "afm_%08x.afm", hdr_crc);
    } else {
        snprintf(out, 64u, "%s_%04x.afm", stem, (unsigned)(hdr_crc & 0xFFFFu));
    }
}

static void af_scan_fsys_folder_locked(af_slot_scan_t *sc, char drive, const char *rel_dir) {
    char pattern[160];
    snprintf(pattern, sizeof(pattern), "%c:/%s/*.*", drive, rel_dir);
    uint8_t *find_buf = (uint8_t *)calloc(1u, 0x1000u);
    if (!find_buf) return;

    int rc = g_fsys.find_first(pattern, 0x80u, find_buf);
    uint8_t hdr_buf[A7IV_AFM_HEADER_SIZE];
    uint32_t guard = 0u;
    while (rc == 0 && sc->count < A7IV_AF_MAX_CARD_FILES && guard++ < 512u) {
        const char *fname = *(const char *const *)(find_buf + 0x00u);
        uint64_t fsize    = *(const uint64_t *)(find_buf + 0x08u);
        uint8_t  fattr    = find_buf[0x26u];
        if ((fattr & 0x10u) == 0u && fname && fname[0] != '.' && af_has_afm_ext_ci(fname)) {
            if (!af_is_safe_card_afm_name(fname)) {
                ++sc->rej_count;
                sc->last_rej_rc = -90;
            } else if (fsize < A7IV_AFM_HEADER_SIZE || fsize > A7IV_AFM_MAX_FILE_SIZE) {
                ++sc->rej_count;
                sc->last_rej_rc = -91;
            } else {
                char full[256];
                snprintf(full, sizeof(full), "%c:/%s/%.127s", drive, rel_dir, fname);
                int rrc = af_fsys_read_bytes(full, hdr_buf, A7IV_AFM_HEADER_SIZE);
                if (rrc != 0) {
                    ++sc->rej_count;
                    sc->last_rej_rc = -92;
                } else {
                    a7iv_afm_header_v1_t h;
                    int vrc = af_validate_header_256(hdr_buf, fsize, &h);
                    if (vrc == 0) {
                        char safe_name[64];
                        af_sanitize_store_filename(fname, h.header_crc32, safe_name);
                        af_model_entry_t ent;
                        af_populate_entry_from_hdr(&ent, safe_name, full, &h, 1u);
                        af_resolve_entry_i18n_locked(&ent, af_get_cur_lang());
                        af_slot_append_unique_locked(sc, &ent);
                    } else {
                        ++sc->rej_count;
                        sc->last_rej_rc = vrc;
                    }
                }
            }
        }
        rc = g_fsys.find_next(find_buf);
    }
    free(find_buf);
}

static void af_scan_posix_folder_locked(af_slot_scan_t *sc, const char *dir_path) {
    DIR *dp = opendir(dir_path);
    if (!dp) return;
    struct dirent *de;
    uint8_t hdr_buf[A7IV_AFM_HEADER_SIZE];
    while ((de = readdir(dp)) != NULL && sc->count < A7IV_AF_MAX_CARD_FILES) {
        if (de->d_name[0] == '.' || !af_has_afm_ext_ci(de->d_name)) continue;
        if (!af_is_safe_card_afm_name(de->d_name)) {
            ++sc->rej_count;
            sc->last_rej_rc = -90;
            continue;
        }
        char full[256];
        snprintf(full, sizeof(full), "%.127s/%.127s", dir_path, de->d_name);
        int fd = open(full, O_RDONLY);
        if (fd < 0) continue;
        off_t sz = af_fd_size(fd);
        if (sz < (off_t)A7IV_AFM_HEADER_SIZE ||
            (uint64_t)sz > (uint64_t)A7IV_AFM_MAX_FILE_SIZE) {
            close(fd);
            ++sc->rej_count;
            sc->last_rej_rc = -91;
            continue;
        }
        ssize_t r = read(fd, hdr_buf, sizeof(hdr_buf));
        close(fd);
        if (r != (ssize_t)sizeof(hdr_buf)) {
            ++sc->rej_count;
            sc->last_rej_rc = -92;
            continue;
        }

        a7iv_afm_header_v1_t h;
        int vrc = af_validate_header_256(hdr_buf, (uint64_t)sz, &h);
        if (vrc != 0) {
            ++sc->rej_count;
            sc->last_rej_rc = vrc;
            continue;
        }

        char safe_name[64];
        af_sanitize_store_filename(de->d_name, h.header_crc32, safe_name);
        af_model_entry_t ent;
        af_populate_entry_from_hdr(&ent, safe_name, full, &h, 0u);
        af_resolve_entry_i18n_locked(&ent, af_get_cur_lang());
        af_slot_append_unique_locked(sc, &ent);
    }
    closedir(dp);
}

static void af_scan_slot_locked(uint32_t slot, int preserve_feedback) {
    slot &= 1u;
    af_slot_scan_t *sc = &g_slot_scan[slot];
    char prev_status[48];
    snprintf(prev_status, sizeof(prev_status), "%s", sc->status);

    /* Unified root /AFM folder for BOTH CFexpress Type A (media_type=9) and SD (media_type=3)
     * across Slot 1 & Slot 2:
     *   - PrFILE2 FAT32/exFAT is case-insensitive, so a single "<drv>:/AFM" wildcard scan handles
     *     AFM/afm/Afm identically on CFA and SD cards with 1 FindFirst call.
     *   - POSIX test overrides check 3 case variants for case-sensitive host/Linux filesystems. */
    static const char *const k_dirs_posix[3] = {
        A7IV_AF_CARD_REL_DIR,
        "afm",
        "Afm",
    };

    sc->count = 0u;
    sc->mounted = 0;
    sc->drive = 0;
    sc->media_type = 0u;
    sc->rej_count = 0u;
    sc->last_rej_rc = 0;

    if (g_slot_override[slot][0] != '\0') {
        if (af_is_dir(g_slot_override[slot])) {
            sc->mounted = 1;
            sc->drive = (char)('A' + slot);
            for (uint32_t i = 0u; i < 3u; ++i) {
                char dir_p[256];
                snprintf(dir_p, sizeof(dir_p), "%.127s/%s", g_slot_override[slot], k_dirs_posix[i]);
                af_scan_posix_folder_locked(sc, dir_p);
            }
        }
    } else {
        af_fsys_resolve_locked();
        if (g_fsys.fsys_ok) {
            uint32_t mask = g_fsys.get_drives();
            g_last_fsys_mask = mask;
            uint32_t mtype = 0u;
            char drv = af_fsys_resolve_slot_drive_locked(slot, mask, &mtype);
            sc->media_type = mtype;
            if (drv >= 'A' && drv <= 'Z') {
                sc->mounted = 1;
                sc->drive = drv;
                af_scan_fsys_folder_locked(sc, drv, A7IV_AF_CARD_REL_DIR);
            }
        }
    }

    if (sc->count > 1u) {
        qsort(sc->files, sc->count, sizeof(af_model_entry_t), af_entry_cmp);
    }

    if (!sc->mounted) {
        snprintf(sc->status, sizeof(sc->status), "%s", af_tr("No Card", "未插卡", "未插卡"));
    } else if (sc->count == 0u) {
        snprintf(sc->status, sizeof(sc->status), "%s", af_tr("No .afm", "无模型", "無模型"));
    } else if (!preserve_feedback || prev_status[0] == '\0') {
        snprintf(sc->status, sizeof(sc->status), "%u .afm", sc->count);
    } else {
        snprintf(sc->status, sizeof(sc->status), "%s", prev_status);
    }
    af_sync_menu_row_counts_locked();
}

/* ---------- Unpack, Bind-Mount, Unmount & Unlocked Dual-Host CP Reload ---------- */
static void af_umount_all_layers(const char *dst_path) {
    for (int tries = 0; tries < 8; ++tries) {
        if (g_umount_fn(dst_path) != 0) break;
    }
}

static void af_umount_all_targets(void) {
    for (uint32_t tid = 0u; tid < A7IV_AFM_TARGET_COUNT; ++tid) {
        const char *fn = a7iv_afm_target_filename(tid);
        if (!fn) continue;
        char dst[256];
        snprintf(dst, sizeof(dst), "%.159s/%.63s", g_sabin_dir, fn);
        af_umount_all_layers(dst);
    }
}

static void af_unlink_tmp_targets(void) {
    for (uint32_t tid = 0u; tid < A7IV_AFM_TARGET_COUNT; ++tid) {
        const char *fn = a7iv_afm_target_filename(tid);
        if (!fn) continue;
        char p[256];
        snprintf(p, sizeof(p), "%.159s/%.63s", g_tmp_dir, fn);
        (void)unlink(p);
    }
}

static int af_stage_sections_to_tmp(const uint8_t *afm_buf, const a7iv_afm_header_v1_t *hdr) {
    if (af_ensure_dir(g_tmp_dir) != 0) return -1;
    for (uint32_t i = 0u; i < hdr->section_count; ++i) {
        const a7iv_afm_section_t *s = &hdr->sections[i];
        const char *fn = a7iv_afm_target_filename(s->target_id);
        if (!fn) return -2;
        char tmp_name[80];
        char dst_path[256];
        snprintf(tmp_name, sizeof(tmp_name), "%.63s.tmp", fn);
        snprintf(dst_path, sizeof(dst_path), "%.159s/%.63s", g_tmp_dir, fn);
        if (af_write_atomic(g_tmp_dir, tmp_name, dst_path, afm_buf + s->offset, s->size, 0) != 0) {
            return -3;
        }
    }
    return 0;
}

static int af_bind_staged_sections(const a7iv_afm_header_v1_t *hdr) {
    af_umount_all_targets();
    for (uint32_t i = 0u; i < hdr->section_count; ++i) {
        const char *fn = a7iv_afm_target_filename(hdr->sections[i].target_id);
        if (!fn) return -1;
        char src[256], dst[256];
        snprintf(src, sizeof(src), "%.159s/%.63s", g_tmp_dir, fn);
        snprintf(dst, sizeof(dst), "%.159s/%.63s", g_sabin_dir, fn);
        if (g_mount_bind_fn(src, dst) != 0) {
            af_umount_all_targets();
            return -2;
        }
    }
    return 0;
}

/* Check whether it is safe to toggle Subject Detection to target_hw (Still/Movie/Playback +
 * no HAITA block). MUST be called WITHOUT holding ap_ModelLock.
 * [H10] Playback (sys_mode == 4) has no live AF; Sony's own stock confirm (0x01CDB338) calls
 * SetSubjectDetection() directly in sys_mode == 4 to keep PRM 1713 & NVRAM in sync. */
static int af_can_hot_reload_target_unlocked(uint32_t target_hw) {
    if (!g_appfw_base) return 0;
    uint32_t sys_mode = *(const volatile uint32_t *)(g_appfw_base + A7IV_AF_SYSTEM_MODE_VA);
    if (sys_mode != 2u && sys_mode != 3u && sys_mode != 4u) return 0; /* Still(2), Movie(3), Playback(4) */

    typedef uint32_t (*restr_fn)(void);
    restr_fn page_r  = (restr_fn)(g_appfw_base + A7IV_AF_STOCK_SUBJ_RESTR_VA);
    if (page_r() != 0u) return 0;

    if (sys_mode != 4u) {
        /* Still/Movie two-step hot-reload bounces through HUMAN (0) to unload CP SRAM. */
        restr_fn human_r = (restr_fn)(g_appfw_base + A7IV_AF_STOCK_SUBJ_HUMAN_R_VA);
        if (human_r() != 0u) return 0;
    } else if (target_hw == A7IV_AF_SUBJ_VAL_HUMAN) {
        restr_fn human_r = (restr_fn)(g_appfw_base + A7IV_AF_STOCK_SUBJ_HUMAN_R_VA);
        if (human_r() != 0u) return 0;
    }

    if (target_hw == A7IV_AF_SUBJ_VAL_ANIMAL) {
        restr_fn animal_r = (restr_fn)(g_appfw_base + A7IV_AF_STOCK_SUBJ_ANIMAL_R_VA);
        if (animal_r() != 0u) return 0;
    } else if (target_hw == A7IV_AF_SUBJ_VAL_BIRD) {
        restr_fn bird_r = (restr_fn)(g_appfw_base + A7IV_AF_STOCK_SUBJ_BIRD_R_VA);
        if (bird_r() != 0u) return 0;
    }
    return 1;
}

static void af_call_set_subject_detection_unlocked(uint32_t val) {
    if (!g_appfw_base || val > A7IV_AF_SUBJ_VAL_BIRD) return;
    typedef void (*ctor_fn)(void *);
    typedef void (*set_fn)(void *, uint32_t);
    typedef void (*dtor_fn)(void *);
    ctor_fn ctor = (ctor_fn)(g_appfw_base + A7IV_AF_MODEL_API_CTOR_VA);
    set_fn  setv = (set_fn)(g_appfw_base + A7IV_AF_MODEL_API_SET_SUBJ_VA);
    dtor_fn dtor = (dtor_fn)(g_appfw_base + A7IV_AF_MODEL_API_DTOR_VA);
    uint64_t ctx[2] = { 0u, 0u };
    __atomic_fetch_add(&g_self_writing, 1, __ATOMIC_SEQ_CST);
    ctor(ctx);
    setv(ctx, val);
    dtor(ctx);
    __atomic_fetch_sub(&g_self_writing, 1, __ATOMIC_SEQ_CST);
}

/* mode: 0=restore_stock (umount+reload target), 1=activate custom, 2=unmount_only (external exit) */
static void af_worker_apply_model_unlocked(int mode, const char *filename, uint32_t restore_target_hw) {
    int activate = (mode == 1) ? 1 : 0;
    int unmount_only = (mode == 2) ? 1 : 0;
    uint8_t *buf = NULL;
    a7iv_afm_header_v1_t hdr;
    memset(&hdr, 0, sizeof(hdr));
    int err = 0;

    pthread_mutex_lock(&g_mu);
    uint8_t prev_slot = g_mounted_slot;
    pthread_mutex_unlock(&g_mu);

    if (activate) {
        if (!filename || !af_is_valid_ascii_afm_name(filename)) {
            err = -100;
            goto finish;
        }
        buf = (uint8_t *)malloc(A7IV_AFM_MAX_FILE_SIZE);
        if (!buf) {
            err = -101;
            goto finish;
        }
        char full[256];
        snprintf(full, sizeof(full), "%.159s/%.63s", g_store_dir, filename);
        size_t flen = 0u;
        if (af_read_file_exact(full, buf, A7IV_AFM_MAX_FILE_SIZE, &flen) != 0) {
            err = -102;
            goto finish;
        }
        if (af_validate_full_buf(buf, flen, &hdr) != 0) {
            err = -103;
            goto finish;
        }
    }

    uint32_t cur_subj = g_appfw_base
                            ? *(const volatile uint32_t *)(g_appfw_base + A7IV_AF_SUBJ_GLOBAL_VA)
                            : A7IV_AF_SUBJ_VAL_HUMAN;
    uint32_t prev_host_hw = a7iv_afm_slot_to_hw_target(prev_slot);
    uint32_t new_host_hw  = activate ? a7iv_afm_slot_to_hw_target(hdr.host_slot) : restore_target_hw;

    /* [H10] Reject activation cleanly BEFORE touching /usr/sabin or /cert/af/active.state if
     * HW Subject Detection cannot be updated (e.g. HAITA-restricted mode or unsupported sys_mode),
     * preventing UI / bind-mount / active.state desync. */
    if (activate && g_appfw_base != 0u && !af_can_hot_reload_target_unlocked(new_host_hw)) {
        err = -107;
        goto finish;
    }

    /* Decide whether we must unload the currently loaded CP driver before touching /usr/sabin mounts.
     * Note: if an external PRMID 1713 recall (MR1/2/3, Still/Movie switch) lands on the SAME host target
     * as our mounted custom model (e.g. Animal while AED2 custom is mounted), CP still holds our custom
     * weights in SA07 SRAM, so we must unload -> unmount -> reload stock dictionaries for that host. */
    uint32_t unloaded_hw = 0xFFu;
    int same_host_reload = (unmount_only &&
                            prev_host_hw <= A7IV_AF_SUBJ_VAL_BIRD &&
                            cur_subj == prev_host_hw &&
                            (cur_subj == A7IV_AF_SUBJ_VAL_ANIMAL || cur_subj == A7IV_AF_SUBJ_VAL_BIRD))
                               ? 1 : 0;
    int need_unload = 0;
    if (same_host_reload) {
        need_unload = 1;
    } else if (!unmount_only && (cur_subj == A7IV_AF_SUBJ_VAL_ANIMAL || cur_subj == A7IV_AF_SUBJ_VAL_BIRD)) {
        if (activate && (cur_subj == new_host_hw || cur_subj == prev_host_hw)) {
            need_unload = 1;
        } else if (!activate && (cur_subj == prev_host_hw || prev_host_hw == 0xFFu)) {
            need_unload = 1;
        }
    }

    if (need_unload &&
        af_can_hot_reload_target_unlocked(cur_subj) &&
        af_can_hot_reload_target_unlocked(A7IV_AF_SUBJ_VAL_HUMAN)) {
        af_call_set_subject_detection_unlocked(A7IV_AF_SUBJ_VAL_HUMAN);
        g_usleep_fn(AF_CP_UNLOAD_WAIT_US);
        unloaded_hw = cur_subj;
    }

    if (activate) {
        af_umount_all_targets();
        af_unlink_tmp_targets();
        if (af_stage_sections_to_tmp(buf, &hdr) != 0) {
            err = -104;
            if (unloaded_hw <= A7IV_AF_SUBJ_VAL_BIRD) {
                af_call_set_subject_detection_unlocked(unloaded_hw);
            }
            goto finish;
        }
        if (af_bind_staged_sections(&hdr) != 0) {
            err = -105;
            if (unloaded_hw <= A7IV_AF_SUBJ_VAL_BIRD) {
                af_call_set_subject_detection_unlocked(unloaded_hw);
            }
            goto finish;
        }
    } else {
        af_umount_all_targets();
        af_unlink_tmp_targets();
    }

    int did_reload = 0;
    if (activate) {
        if ((new_host_hw == A7IV_AF_SUBJ_VAL_ANIMAL || new_host_hw == A7IV_AF_SUBJ_VAL_BIRD) &&
            af_can_hot_reload_target_unlocked(new_host_hw)) {
            af_call_set_subject_detection_unlocked(new_host_hw);
            did_reload = 1;
        }
    } else if (same_host_reload) {
        if (unloaded_hw <= A7IV_AF_SUBJ_VAL_BIRD && af_can_hot_reload_target_unlocked(unloaded_hw)) {
            af_call_set_subject_detection_unlocked(unloaded_hw);
            did_reload = 1;
        }
    } else if (!unmount_only) {
        uint32_t final_hw = (restore_target_hw <= A7IV_AF_SUBJ_VAL_BIRD) ? restore_target_hw : unloaded_hw;
        if (final_hw <= A7IV_AF_SUBJ_VAL_BIRD && af_can_hot_reload_target_unlocked(final_hw)) {
            if (final_hw != A7IV_AF_SUBJ_VAL_HUMAN || cur_subj != A7IV_AF_SUBJ_VAL_HUMAN) {
                af_call_set_subject_detection_unlocked(final_hw);
                did_reload = 1;
            }
        }
    }

    if (af_save_state_to_disk(activate, hdr.host_slot, hdr.header_crc32, filename) != 0) {
        err = -106;
    }

finish:
    free(buf);
    pthread_mutex_lock(&g_mu);
    ++g_worker_gen;
    g_last_err = err;
    if (!g_has_pending_job) {
        g_pending_hw_override = 0xFFu;
    }
    if (err == 0 || err == -106) {
        ++g_bind_count;
        if (activate) {
            g_mounted_slot = hdr.host_slot;
            g_mounted_hdr_crc = hdr.header_crc32;
            snprintf(g_mounted_filename, sizeof(g_mounted_filename), "%.63s", filename);
            snprintf(g_mounted_name, sizeof(g_mounted_name), "%s", hdr.default_name);
        } else {
            g_mounted_slot = A7IV_AFM_SLOT_NONE;
            g_mounted_hdr_crc = 0u;
            g_mounted_filename[0] = '\0';
            g_mounted_name[0] = '\0';
        }
        if (!g_has_pending_job) {
            if (activate) {
                g_active_slot = hdr.host_slot;
                g_active_hdr_crc = hdr.header_crc32;
                snprintf(g_active_filename, sizeof(g_active_filename), "%.63s", filename);
                snprintf(g_active_name, sizeof(g_active_name), "%s", hdr.default_name);
                g_active_idx = af_find_store_by_filename_locked(g_active_filename);
            } else {
                g_active_idx = -1;
                g_active_slot = A7IV_AFM_SLOT_NONE;
                g_active_hdr_crc = 0u;
                g_active_filename[0] = '\0';
                g_active_name[0] = '\0';
            }
            __atomic_store_n(&g_active_custom_atomic, (g_active_idx >= 0) ? 1 : 0, __ATOMIC_RELEASE);
        }
        if (did_reload) ++g_reload_count;
        af_write_status_locked(activate ? "activate" : (unmount_only ? "exit_external" : "restore_stock"));
    } else {
        if (err == -104 || err == -105) {
            g_mounted_slot = A7IV_AFM_SLOT_NONE;
            g_mounted_hdr_crc = 0u;
            g_mounted_filename[0] = '\0';
            g_mounted_name[0] = '\0';
        }
        if (!g_has_pending_job) {
            if (g_mounted_slot != A7IV_AFM_SLOT_NONE && g_mounted_filename[0] != '\0') {
                /* Pre-umount failure (-100..-103): keep UI synced with the still-mounted model! */
                g_active_slot = g_mounted_slot;
                g_active_hdr_crc = g_mounted_hdr_crc;
                snprintf(g_active_filename, sizeof(g_active_filename), "%.63s", g_mounted_filename);
                snprintf(g_active_name, sizeof(g_active_name), "%s", g_mounted_name);
                g_active_idx = af_find_store_by_filename_locked(g_mounted_filename);
                __atomic_store_n(&g_active_custom_atomic, (g_active_idx >= 0) ? 1 : 0, __ATOMIC_RELEASE);
            } else {
                g_active_idx = -1;
                g_active_slot = A7IV_AFM_SLOT_NONE;
                g_active_hdr_crc = 0u;
                g_active_filename[0] = '\0';
                g_active_name[0] = '\0';
                __atomic_store_n(&g_active_custom_atomic, 0, __ATOMIC_RELEASE);
            }
        }
        af_write_status_locked(activate ? "activate_err" : "restore_err");
    }
    pthread_mutex_unlock(&g_mu);
    af_kick_ui();
}

static int af_check_cert_free_space(uint32_t file_bytes) {
    if (af_ensure_dir(g_store_dir) != 0) return -1;
    struct statvfs sv;
    if (statvfs(g_store_dir, &sv) != 0) return -2;
    uint64_t bsize = (sv.f_bsize > 0u) ? (uint64_t)sv.f_bsize : 16384ULL;
    uint64_t avail = (uint64_t)sv.f_bavail * (uint64_t)(sv.f_frsize ? sv.f_frsize : bsize);
    uint64_t need_clusters = ((uint64_t)file_bytes + bsize - 1ULL) / bsize;
    uint64_t need_bytes = need_clusters * bsize;
    /* [M7] Do NOT add old_bytes on overwrite: af_write_atomic() writes .import.tmp BEFORE
     * rename() frees existing FAT12 clusters, so full need_bytes must be free up front! */
    if (avail < need_bytes + g_min_free_override) return -3;
    return 0;
}

static void af_activate_custom_optimistic_locked(uint32_t idx);

static void af_worker_import_one_unlocked(const af_job_t *job) {
    int err = 0;
    char feedback[48];
    feedback[0] = '\0';
    uint8_t *buf = NULL;

    if (!af_is_valid_ascii_afm_name(job->filename) ||
        job->expected_size < A7IV_AFM_HEADER_SIZE ||
        job->expected_size > A7IV_AFM_MAX_FILE_SIZE) {
        err = -200;
        snprintf(feedback, sizeof(feedback), "%s", af_tr("Bad File", "文件无效", "檔案無效"));
        goto done;
    }

    pthread_mutex_lock(&g_mu);
    int existing = af_find_store_by_filename_locked(job->filename);
    uint32_t cur_cnt = g_store_count;
    pthread_mutex_unlock(&g_mu);
    if (existing < 0 && cur_cnt >= A7IV_AF_MAX_MODELS) {
        err = -201;
        snprintf(feedback, sizeof(feedback), "%s", af_tr("Store Full", "机身已满", "機身已滿"));
        goto done;
    }

    char dst_path[256];
    snprintf(dst_path, sizeof(dst_path), "%.159s/%.63s", g_store_dir, job->filename);
    if (af_check_cert_free_space(job->expected_size) != 0) {
        err = -202;
        snprintf(feedback, sizeof(feedback), "%s", af_tr("Low Space", "空间不足", "空間不足"));
        goto done;
    }

    buf = (uint8_t *)malloc(job->expected_size);
    if (!buf) {
        err = -203;
        snprintf(feedback, sizeof(feedback), "%s", af_tr("No Mem", "内存不足", "記憶體不足"));
        goto done;
    }

    int read_rc;
    if (job->via_fsys) {
        read_rc = af_fsys_read_bytes(job->full_path, buf, job->expected_size);
    } else {
        size_t got = 0u;
        read_rc = af_read_file_exact(job->full_path, buf, job->expected_size, &got);
        if (read_rc == 0 && got != job->expected_size) read_rc = -1;
    }
    if (read_rc != 0) {
        err = -204;
        snprintf(feedback, sizeof(feedback), "%s", af_tr("Read Err", "读取失败", "讀取失敗"));
        goto done;
    }

    a7iv_afm_header_v1_t hdr;
    if (af_validate_full_buf(buf, job->expected_size, &hdr) != 0) {
        err = -205;
        snprintf(feedback, sizeof(feedback), "%s", af_tr("CRC Err", "校验失败", "校驗失敗"));
        goto done;
    }

    if (af_write_atomic(g_store_dir, ".import.tmp", dst_path, buf, job->expected_size, 1) != 0) {
        err = -206;
        snprintf(feedback, sizeof(feedback), "%s", af_tr("Write Err", "写入失败", "寫入失敗"));
        goto done;
    }

    snprintf(feedback, sizeof(feedback), "%s",
             (existing >= 0) ? af_tr("Updated", "已更新", "已更新")
                             : af_tr("Imported", "已导入", "已匯入"));

done:
    free(buf);
    pthread_mutex_lock(&g_mu);
    ++g_worker_gen;
    g_last_err = err;
    if (err == 0) {
        int overwriting_active = (g_active_filename[0] != '\0' &&
                                  af_streq_ci(g_active_filename, job->filename));
        af_reload_store_locked();
        if (overwriting_active) {
            int nidx = af_find_store_by_filename_locked(job->filename);
            if (nidx >= 0) {
                af_activate_custom_optimistic_locked((uint32_t)nidx);
            }
        }
    }
    if (job->slot < 2u && feedback[0]) {
        snprintf(g_slot_scan[job->slot].status, sizeof(g_slot_scan[job->slot].status), "%s", feedback);
    }
    af_write_status_locked(err == 0 ? "import_ok" : "import_err");
    pthread_mutex_unlock(&g_mu);
    af_kick_ui();
}

static void af_handle_external_exit_if_needed_locked(void);

static void *af_worker_main(void *arg) {
    (void)arg;
    pthread_mutex_lock(&g_mu);
    for (;;) {
        af_handle_external_exit_if_needed_locked();
        while (((!g_has_pending_job && !g_switch_save_pending &&
                 !__atomic_load_n(&g_ext_subj_write_pending, __ATOMIC_ACQUIRE)) ||
                g_import_in_flight) &&
               !g_worker_stop) {
            pthread_cond_wait(&g_cv, &g_mu);
        }
        if (g_worker_stop) break;
        af_handle_external_exit_if_needed_locked();
        if (g_import_in_flight) continue;
        if (g_has_pending_job) {
            af_job_t job = g_pending_job;
            g_has_pending_job = 0;
            g_job_in_flight = 1;
            pthread_mutex_unlock(&g_mu);

            if (job.kind == AF_JOB_RESTORE_STOCK) {
                af_worker_apply_model_unlocked(0, NULL, job.restore_target_hw);
            } else if (job.kind == AF_JOB_ACTIVATE) {
                af_worker_apply_model_unlocked(1, job.filename, 0xFFu);
            } else if (job.kind == AF_JOB_IMPORT_ONE) {
                af_worker_import_one_unlocked(&job);
            } else if (job.kind == AF_JOB_UNMOUNT_ONLY) {
                af_worker_apply_model_unlocked(2, NULL, 0xFFu);
            } else if (job.kind == AF_JOB_SAVE_SWITCH) {
                a7iv_af_switch_disk_t snap;
                pthread_mutex_lock(&g_mu);
                af_snapshot_switch_state_locked(&snap);
                pthread_mutex_unlock(&g_mu);
                (void)af_save_switch_state_to_disk(&snap);
                pthread_mutex_lock(&g_mu);
                ++g_worker_gen;
                af_write_status_locked("save_switch");
                pthread_mutex_unlock(&g_mu);
            }

            pthread_mutex_lock(&g_mu);
            g_job_in_flight = 0;
            pthread_cond_broadcast(&g_cv);
        } else if (g_switch_save_pending) {
            a7iv_af_switch_disk_t snap;
            g_switch_save_pending = 0;
            g_job_in_flight = 1;
            af_snapshot_switch_state_locked(&snap);
            pthread_mutex_unlock(&g_mu);

            (void)af_save_switch_state_to_disk(&snap);

            pthread_mutex_lock(&g_mu);
            ++g_worker_gen;
            af_write_status_locked("save_switch");
            g_job_in_flight = 0;
            pthread_cond_broadcast(&g_cv);
        }
    }
    pthread_mutex_unlock(&g_mu);
    return NULL;
}

static int af_ensure_worker_locked(void) {
    if (!g_worker_started) {
        g_worker_stop = 0;
        if (pthread_create(&g_worker_tid, NULL, af_worker_main, NULL) != 0) {
            return -1;
        }
        g_worker_started = 1;
    }
    return 0;
}

static int af_submit_job_locked(const af_job_t *job) {
    if (af_ensure_worker_locked() != 0) return -1;
    g_pending_job = *job;
    g_has_pending_job = 1;
    pthread_cond_broadcast(&g_cv);
    return 0;
}

static void af_request_switch_save_locked(void) {
    if (af_ensure_worker_locked() != 0) return;
    g_switch_save_pending = 1;
    pthread_cond_broadcast(&g_cv);
}

/* ---------- Cold-Boot Recovery (runs in .init_array before CP reads /usr/sabin) ---------- */
static void af_cold_boot_restore_locked(void) {
    g_cold_boot_init = 1;
    /* [M7] Clean up any orphaned /cert/af/.import.tmp leaked by a mid-import battery pull */
    char stale_tmp[256];
    snprintf(stale_tmp, sizeof(stale_tmp), "%.159s/.import.tmp", g_store_dir);
    (void)unlink(stale_tmp);
    af_reload_store_locked();

    a7iv_af_state_disk_t st;
    if (af_load_state_from_disk(&st) != 0 || !st.active) {
        af_write_status_locked("boot_stock");
        g_cold_boot_init = 0;
        return;
    }
    if (!af_is_valid_ascii_afm_name(st.filename)) {
        af_write_status_locked("boot_bad_state");
        g_cold_boot_init = 0;
        return;
    }
    int idx = af_find_store_by_filename_locked(st.filename);
    if (idx < 0 || g_store[idx].header_crc32 != st.header_crc32) {
        af_write_status_locked("boot_missing_model");
        g_cold_boot_init = 0;
        return;
    }

    uint8_t *buf = (uint8_t *)malloc(A7IV_AFM_MAX_FILE_SIZE);
    if (!buf) {
        af_write_status_locked("boot_oom");
        g_cold_boot_init = 0;
        return;
    }
    size_t flen = 0u;
    a7iv_afm_header_v1_t hdr;
    int ok = 0;
    if (af_read_file_exact(g_store[idx].full_path, buf, A7IV_AFM_MAX_FILE_SIZE, &flen) == 0 &&
        af_validate_full_buf(buf, flen, &hdr) == 0 &&
        hdr.header_crc32 == st.header_crc32 &&
        af_stage_sections_to_tmp(buf, &hdr) == 0 &&
        af_bind_staged_sections(&hdr) == 0) {
        ok = 1;
    }
    free(buf);

    if (ok) {
        g_active_idx = idx;
        g_active_slot = hdr.host_slot;
        g_mounted_slot = hdr.host_slot;
        g_mounted_hdr_crc = hdr.header_crc32;
        snprintf(g_mounted_filename, sizeof(g_mounted_filename), "%.63s", g_store[idx].filename);
        snprintf(g_mounted_name, sizeof(g_mounted_name), "%s", hdr.default_name);
        g_active_hdr_crc = hdr.header_crc32;
        snprintf(g_active_filename, sizeof(g_active_filename), "%.63s", g_store[idx].filename);
        snprintf(g_active_name, sizeof(g_active_name), "%s", hdr.default_name);
        __atomic_store_n(&g_active_custom_atomic, 1, __ATOMIC_RELEASE);
        ++g_bind_count;
        af_write_status_locked("boot_restored");
    } else {
        af_umount_all_targets();
        af_unlink_tmp_targets();
        g_active_idx = -1;
        g_active_slot = A7IV_AFM_SLOT_NONE;
        g_mounted_slot = A7IV_AFM_SLOT_NONE;
        g_mounted_hdr_crc = 0u;
        g_mounted_filename[0] = '\0';
        g_mounted_name[0] = '\0';
        g_active_hdr_crc = 0u;
        g_active_filename[0] = '\0';
        g_active_name[0] = '\0';
        __atomic_store_n(&g_active_custom_atomic, 0, __ATOMIC_RELEASE);
        af_write_status_locked("boot_fallback_stock");
    }
    g_cold_boot_init = 0;
}

/* ---------- Zero-appFw-Edit GOT String Hook [0x0200FE00..0x0200FE7F] ---------- */
static void af_on_set_str_id(void *sprite, uint32_t str_id) {
    if (str_id < A7IV_AF_STR_BASE || str_id >= A7IV_AF_STR_BASE + A7IV_AF_STR_COUNT) {
        if (g_orig_set_str_id) g_orig_set_str_id(sprite, str_id);
        return;
    }
    if (!g_appfw_base) return;
    af_mark_ui_thread();
    af_set_str_text_fn set_text = (af_set_str_text_fn)(g_appfw_base + A7IV_AF_SET_STR_TEXT_PLT_VA);

    char dyn[96];
    const char *text = NULL;
    pthread_mutex_lock(&g_mu);
    af_refresh_store_i18n_if_needed_locked();
    if (g_icons_dirty) {
        af_sync_merged_icons_locked();
    }

    if (str_id == A7IV_AF_STR_TITLE_MANAGE) {
        text = af_tr("\xEE\x99\xA2" "Manage AF Models", "\xEE\x99\xA2" "管理识别模型", "\xEE\x99\xA2" "管理識別模型");
    } else if (str_id == A7IV_AF_STR_TITLE_MEDIA) {
        text = af_tr("Select Media", "选择存储卡", "選擇記憶卡");
    } else if (str_id == A7IV_AF_STR_TITLE_IMPORT) {
        text = af_tr("Import AF Model", "导入识别模型", "匯入識別模型");
    } else if (str_id == A7IV_AF_STR_TITLE_DELETE) {
        text = af_tr("Delete AF Model", "删除识别模型", "刪除識別模型");
    } else if (str_id == A7IV_AF_STR_SLOT1) {
        text = af_tr("Slot 1", "插槽 1", "插槽 1");
    } else if (str_id == A7IV_AF_STR_SLOT2) {
        text = af_tr("Slot 2", "插槽 2", "插槽 2");
    } else if (str_id == A7IV_AF_STR_IMPORT_S1_ST) {
        snprintf(dyn, sizeof(dyn), "%s", g_slot_scan[0].status[0] ? g_slot_scan[0].status : "--");
        text = dyn;
    } else if (str_id == A7IV_AF_STR_IMPORT_S2_ST) {
        snprintf(dyn, sizeof(dyn), "%s", g_slot_scan[1].status[0] ? g_slot_scan[1].status : "--");
        text = dyn;
    } else if (str_id == A7IV_AF_STR_DELETE_STATUS) {
        snprintf(dyn, sizeof(dyn), "%u/%u", g_store_count, A7IV_AF_MAX_MODELS);
        text = dyn;
    } else if (str_id == A7IV_AF_STR_DELETE_ALL) {
        text = af_tr("Delete All", "全部删除", "全部刪除");
    } else if (str_id >= A7IV_AF_STR_MODEL_BASE &&
               str_id < A7IV_AF_STR_MODEL_BASE + A7IV_AF_MAX_MODELS) {
        uint32_t idx = str_id - A7IV_AF_STR_MODEL_BASE;
        if (idx < g_store_count) {
            /* Clean stock-style name (no [BED]/[AED2] prefix in merged Subject Detection!) */
            snprintf(dyn, sizeof(dyn), "%s", g_store[idx].disp_name);
            text = dyn;
        } else {
            text = "--";
        }
    } else if (str_id >= A7IV_AF_STR_DESC_BASE &&
               str_id < A7IV_AF_STR_DESC_BASE + A7IV_AF_MAX_MODELS) {
        uint32_t idx = str_id - A7IV_AF_STR_DESC_BASE;
        if (idx < g_store_count && g_store[idx].disp_desc[0] != '\0') {
            snprintf(dyn, sizeof(dyn), "%s", g_store[idx].disp_desc);
            text = dyn;
        } else {
            text = af_tr("Custom subject recognition model.", "自定义主体识别模型。", "自訂主體識別模型。");
        }
    } else if (str_id >= A7IV_AF_STR_CARD_FILE_BASE &&
               str_id < A7IV_AF_STR_CARD_FILE_BASE + A7IV_AF_MAX_CARD_FILES) {
        uint32_t idx = str_id - A7IV_AF_STR_CARD_FILE_BASE;
        af_slot_scan_t *sc = &g_slot_scan[g_active_import_slot & 1u];
        if (idx < sc->count) {
            const char *tag = (sc->files[idx].host_slot == A7IV_AFM_SLOT_AED2) ? "AED2"
                            : (sc->files[idx].host_slot == A7IV_AFM_SLOT_BED)  ? "BED"
                                                                               : "EYE";
            snprintf(dyn, sizeof(dyn), "[%s] %s", tag, sc->files[idx].disp_name);
            text = dyn;
        } else {
            text = "--";
        }
    } else {
        text = "--";
    }
    pthread_mutex_unlock(&g_mu);

    set_text(sprite, text);
}

static int af_install_got_string_hook(uintptr_t base, af_set_str_id_fn override_orig) {
    if (!base) return -1;
    af_set_str_id_fn real_fn = override_orig;
    if (!real_fn) {
        void *sym = dlsym(RTLD_DEFAULT, A7IV_AF_SET_STR_ID_SYM);
        if (!sym) {
            void *h_obj = dlopen("/usr/lib/libObj.so", RTLD_LAZY | RTLD_NOLOAD);
            if (!h_obj) h_obj = dlopen("libObj.so", RTLD_LAZY | RTLD_NOLOAD);
            if (h_obj) {
                sym = dlsym(h_obj, A7IV_AF_SET_STR_ID_SYM);
                dlclose(h_obj);
            }
        }
        memcpy(&real_fn, &sym, sizeof(real_fn));
    }
    if (!real_fn) return -1;

    g_orig_set_str_id = real_fn;
    __atomic_thread_fence(__ATOMIC_RELEASE);
    volatile uint64_t *got_slot = (volatile uint64_t *)(base + A7IV_AF_SET_STR_ID_GOT_VA);
    __atomic_store_n(got_slot, (uint64_t)(uintptr_t)af_on_set_str_id, __ATOMIC_RELEASE);
    g_got_hooked = 1;
    return 0;
}

/* ---------- Chained Layout Injection (insert ONLY Manage AF Models 1581 right after 525) ---------- */
static void af_on_layout(uint32_t *d) {
    if (g_prev_on_layout_clk) {
        g_prev_on_layout_clk(d);
    }
    af_mark_ui_thread();
    pthread_mutex_lock(&g_mu);
    af_refresh_store_i18n_if_needed_locked();
    if (g_icons_dirty) {
        af_sync_merged_icons_locked();
    }
    pthread_mutex_unlock(&g_mu);

    if (!d || d[1] > 8u) return;

    uint32_t *target = NULL;
    uint32_t at = 0u;
    for (uint32_t t = 0u; t < d[1]; ++t) {
        uint32_t *tab = d + 2u + 1009u * t;
        if (tab[0] > 16u) return;
        uint32_t tab_type = d[8074u + t];
        for (uint32_t g = 0u; g < tab[0]; ++g) {
            uint32_t *group = tab + 1u + 63u * g;
            if (group[2] > 30u) return;
            if (tab_type == 4u && group[1] == A7IV_AF_STOCK_SUBJ_GRP_ID) {
                for (uint32_t i = 0u; i < group[2]; ++i) {
                    uint32_t id = group[3u + 2u * i];
                    if (id == A7IV_AF_UI_MANAGE) return;
                    if (id == A7IV_AF_STOCK_SUBJ_UI_ID) {
                        if (target) return;
                        target = group;
                        at = i + 1u;
                    }
                }
            }
        }
    }
    if (!target || target[2] + 1u > 30u) return;

    for (uint32_t i = target[2]; i > at; --i) {
        target[3u + 2u * i] = target[3u + 2u * (i - 1u)];
        target[4u + 2u * i] = target[4u + 2u * (i - 1u)];
    }
    target[3u + 2u * at] = A7IV_AF_UI_MANAGE;
    target[2] += 1u;

    uint32_t page = 0u;
    for (uint32_t t = 0u; t < d[1]; ++t) {
        uint32_t *tab = d + 2u + 1009u * t;
        for (uint32_t g = 0u; g < tab[0]; ++g) {
            uint32_t *group = tab + 1u + 63u * g;
            for (uint32_t i = 0u; i < group[2]; ++i) {
                if (i % 7u == 0u) ++page;
                group[4u + 2u * i] = page;
            }
        }
    }
    d[0] = page;
}

/* ---------- External PRMID 1713 Change Drain & Merged Subject Detection (537/525) ---------- */
static void af_handle_external_exit_if_needed_locked(void) {
    if (__atomic_exchange_n(&g_ext_subj_write_pending, 0, __ATOMIC_ACQ_REL) == 0) return;
    if (g_active_idx >= 0 || g_active_slot != A7IV_AFM_SLOT_NONE ||
        g_mounted_slot != A7IV_AFM_SLOT_NONE || g_active_filename[0] != '\0') {
        g_active_idx = -1;
        g_active_slot = A7IV_AFM_SLOT_NONE;
        g_active_hdr_crc = 0u;
        g_active_filename[0] = '\0';
        g_active_name[0] = '\0';
        g_pending_hw_override = 0xFFu;
        __atomic_store_n(&g_active_custom_atomic, 0, __ATOMIC_RELEASE);
        af_job_t job;
        memset(&job, 0, sizeof(job));
        job.kind = AF_JOB_UNMOUNT_ONLY;
        job.restore_target_hw = 0xFFu;
        (void)af_submit_job_locked(&job);
    }
}

static uint32_t af_subj_avail(void) {
    af_mark_ui_thread();
    pthread_mutex_lock(&g_mu);
    af_handle_external_exit_if_needed_locked();
    af_sync_menu_row_counts_locked();
    af_refresh_store_i18n_if_needed_locked();
    if (g_icons_dirty && af_is_ui_thread()) {
        af_sync_merged_icons_locked();
    }
    pthread_mutex_unlock(&g_mu);
    return g_stock_subj_orig_avail ? g_stock_subj_orig_avail() : 1u;
}

static uint32_t af_subj_get(void) {
    uint32_t hw = g_stock_subj_orig_get ? g_stock_subj_orig_get() : A7IV_AF_SUBJ_VAL_HUMAN;
    uint32_t ret = hw;
    pthread_mutex_lock(&g_mu);
    af_handle_external_exit_if_needed_locked();
    if (g_icons_dirty && af_is_ui_thread()) {
        af_sync_merged_icons_locked();
    }
    if (g_active_idx >= 0 && (uint32_t)g_active_idx < g_store_count) {
        uint32_t exp_hw = a7iv_afm_slot_to_hw_target(g_active_slot);
        if (g_pending_hw_override != 0xFFu || hw == exp_hw) {
            ret = A7IV_AF_CUSTOM_VAL_BASE + (uint32_t)g_active_idx;
        }
    } else if (g_pending_hw_override <= A7IV_AF_SUBJ_VAL_BIRD) {
        ret = g_pending_hw_override;
    }
    pthread_mutex_unlock(&g_mu);
    return ret;
}

static void af_subj_stage(uint32_t val) {
    /* CRITICAL: NEVER write custom 0x20..0x2F into stock g_setting_subject_detection / NVRAM!
     * Also suppress stock stage while a custom model is active, and guard stock->stock preview
     * with g_self_writing because stock sub_1CB0298 invokes PRMID 1713 HasExclusion (0x054C8510). */
    if (val >= A7IV_AF_CUSTOM_VAL_BASE) return;
    if (__atomic_load_n(&g_active_custom_atomic, __ATOMIC_ACQUIRE) != 0) return;
    if (g_stock_subj_orig_stage) {
        __atomic_fetch_add(&g_self_writing, 1, __ATOMIC_SEQ_CST);
        g_stock_subj_orig_stage(val);
        __atomic_fetch_sub(&g_self_writing, 1, __ATOMIC_SEQ_CST);
    }
}

static uint32_t af_stock_item_to_hw_target(uint32_t item) {
    switch (item) {
    case A7IV_AF_STOCK_ITEM_HUMAN:      return A7IV_AF_SUBJ_VAL_HUMAN;
    case A7IV_AF_STOCK_ITEM_ANIMAL:
    case A7IV_AF_STOCK_ITEM_ANIMAL_ALT: return A7IV_AF_SUBJ_VAL_ANIMAL;
    case A7IV_AF_STOCK_ITEM_BIRD:       return A7IV_AF_SUBJ_VAL_BIRD;
    default:                            return 0xFFu;
    }
}

static void af_activate_custom_optimistic_locked(uint32_t idx) {
    if (idx >= g_store_count) return;
    g_active_idx = (int)idx;
    g_active_slot = g_store[idx].host_slot;
    g_active_hdr_crc = g_store[idx].header_crc32;
    snprintf(g_active_filename, sizeof(g_active_filename), "%.63s", g_store[idx].filename);
    snprintf(g_active_name, sizeof(g_active_name), "%s", g_store[idx].default_name);
    g_pending_hw_override = a7iv_afm_slot_to_hw_target(g_store[idx].host_slot);
    __atomic_store_n(&g_active_custom_atomic, 1, __ATOMIC_RELEASE);

    af_job_t job;
    memset(&job, 0, sizeof(job));
    job.kind = AF_JOB_ACTIVATE;
    job.restore_target_hw = 0xFFu;
    snprintf(job.filename, sizeof(job.filename), "%.63s", g_store[idx].filename);
    (void)af_submit_job_locked(&job);
}

static void af_restore_stock_optimistic_locked(uint32_t target_hw) {
    g_active_idx = -1;
    g_active_slot = A7IV_AFM_SLOT_NONE;
    g_active_hdr_crc = 0u;
    g_active_filename[0] = '\0';
    g_active_name[0] = '\0';
    g_pending_hw_override = (target_hw <= A7IV_AF_SUBJ_VAL_BIRD) ? target_hw : 0xFFu;
    __atomic_store_n(&g_active_custom_atomic, 0, __ATOMIC_RELEASE);

    af_job_t job;
    memset(&job, 0, sizeof(job));
    job.kind = AF_JOB_RESTORE_STOCK;
    job.restore_target_hw = target_hw;
    (void)af_submit_job_locked(&job);
}

static void af_subj_confirm(uint32_t item) {
    /* Branch A: Custom model row (5900..5915) selected from Main Menu / Fn / Custom Key */
    if (item >= A7IV_AF_ITEM_MERGED_BASE &&
        item < A7IV_AF_ITEM_MERGED_BASE + A7IV_AF_MAX_MODELS) {
        uint32_t idx = item - A7IV_AF_ITEM_MERGED_BASE;
        pthread_mutex_lock(&g_mu);
        af_handle_external_exit_if_needed_locked();
        if (idx < g_store_count) {
            af_activate_custom_optimistic_locked(idx);
        }
        pthread_mutex_unlock(&g_mu);
        return;
    }

    /* Branch B: Stock Human / Animal / Bird row */
    int was_custom = 0;
    pthread_mutex_lock(&g_mu);
    af_handle_external_exit_if_needed_locked();
    if (g_active_idx >= 0 || g_mounted_slot != A7IV_AFM_SLOT_NONE) {
        af_restore_stock_optimistic_locked(af_stock_item_to_hw_target(item));
        was_custom = 1;
    }
    pthread_mutex_unlock(&g_mu);

    if (!was_custom && g_stock_subj_orig_confirm) {
        g_stock_subj_orig_confirm(item);
    }
}

/* ---------- Bridge Icon Hooks (Fn 12-tile 0x242F2D4 & LiveView/EVF OSD 0x242F454) ---------- */
static void af_on_af_fn_icon(void *a1, void *a2, void *a3, void *a4,
                             void (*orig)(void *, void *, void *, void *)) {
    if (orig) orig(a1, a2, a3, a4);
    if (!__atomic_load_n(&g_active_custom_atomic, __ATOMIC_ACQUIRE)) {
        if (__atomic_load_n(&g_ext_subj_write_pending, __ATOMIC_ACQUIRE)) {
            pthread_mutex_lock(&g_mu);
            af_handle_external_exit_if_needed_locked();
            pthread_mutex_unlock(&g_mu);
        }
        return;
    }
    if (!a2 || !a4) return;
    af_mark_ui_thread();

    int is_evf = (*(const uint32_t *)a4 == 1u) ? 1 : 0;
    uint32_t hw_subj = ((const uint32_t *)a4)[10];
    uint32_t res_id = 0u;

    pthread_mutex_lock(&g_mu);
    af_handle_external_exit_if_needed_locked();
    if (g_active_idx >= 0 && (uint32_t)g_active_idx < g_store_count) {
        uint32_t exp_hw = a7iv_afm_slot_to_hw_target(g_active_slot);
        if (g_pending_hw_override != 0xFFu || hw_subj == exp_hw) {
            const af_model_entry_t *e = &g_store[g_active_idx];
            res_id = af_stock_class_fn_icon(e, is_evf);
            if (res_id == 0u) {
                if (g_icons_dirty) af_sync_merged_icons_locked();
                if (!is_evf) {
                    uint64_t pair = __atomic_load_n(
                        &g_merged_subj_rows[A7IV_AF_STOCK_SUBJ_ROWS + (uint32_t)g_active_idx][4],
                        __ATOMIC_ACQUIRE);
                    res_id = (uint32_t)(pair & 0xFFFFFFFFu);
                } else {
                    af_ensure_active_aux_icons_locked((uint32_t)g_active_idx);
                    const af_active_aux_icons_t *aux = &g_active_aux_pool[g_active_aux_cur];
                    if (aux->has_evf_on) {
                        res_id = aux->res_evf_on;
                    }
                }
            }
        }
    }
    pthread_mutex_unlock(&g_mu);

    if (res_id != 0u && res_id != 0xFFFFFFFFu) {
        *(uint32_t *)((uint8_t *)a2 + 60) = res_id;
    }
}

static void af_on_af_osd_icon(void *a1, void *a2, void *a3, void *a4,
                              void (*orig)(void *, void *, void *, void *)) {
    if (orig) orig(a1, a2, a3, a4);
    if (!__atomic_load_n(&g_active_custom_atomic, __ATOMIC_ACQUIRE)) {
        if (__atomic_load_n(&g_ext_subj_write_pending, __ATOMIC_ACQUIRE)) {
            pthread_mutex_lock(&g_mu);
            af_handle_external_exit_if_needed_locked();
            pthread_mutex_unlock(&g_mu);
        }
        return;
    }
    if (!a2 || !a4) return;
    uint32_t on_state = ((const uint32_t *)a4)[10];
    if (on_state != 0u && on_state != 1u) return; /* Preserve Playback/special a4[10]==2 */

    af_mark_ui_thread();
    int is_off = (on_state == 0u) ? 1 : 0;
    int is_evf = (*(const uint32_t *)a4 == 1u) ? 1 : 0;
    uint32_t hw_subj = ((const uint32_t *)a4)[18];
    uint32_t res_id = 0u;

    pthread_mutex_lock(&g_mu);
    af_handle_external_exit_if_needed_locked();
    if (g_active_idx >= 0 && (uint32_t)g_active_idx < g_store_count) {
        uint32_t exp_hw = a7iv_afm_slot_to_hw_target(g_active_slot);
        if (g_pending_hw_override != 0xFFu || hw_subj == exp_hw) {
            const af_model_entry_t *e = &g_store[g_active_idx];
            res_id = af_stock_class_osd_icon(e, is_evf, is_off);
            if (res_id == 0u) {
                if (!is_evf && !is_off) {
                    if (g_icons_dirty) af_sync_merged_icons_locked();
                    uint64_t pair = __atomic_load_n(
                        &g_merged_subj_rows[A7IV_AF_STOCK_SUBJ_ROWS + (uint32_t)g_active_idx][4],
                        __ATOMIC_ACQUIRE);
                    res_id = (uint32_t)(pair & 0xFFFFFFFFu);
                } else {
                    af_ensure_active_aux_icons_locked((uint32_t)g_active_idx);
                    const af_active_aux_icons_t *aux = &g_active_aux_pool[g_active_aux_cur];
                    if (!is_evf && is_off && aux->has_lcd_off) {
                        res_id = aux->res_lcd_off;
                    } else if (is_evf && !is_off && aux->has_evf_on) {
                        res_id = aux->res_evf_on;
                    } else if (is_evf && is_off && aux->has_evf_off) {
                        res_id = aux->res_evf_off;
                    }
                }
            }
        }
    }
    pthread_mutex_unlock(&g_mu);

    if (res_id != 0u && res_id != 0xFFFFFFFFu) {
        *(uint32_t *)((uint8_t *)a2 + 60) = res_id;
    }
}

/* ---------- Bridge Switch Setting 526 Hooks (sub_2E2F0F8 & sub_2E35EE8) ---------- */
static uint32_t af_on_af_sw_get(int idx, uint32_t (*orig)(int)) {
    (void)orig;
    if (!g_appfw_base) return 0u;
    if (idx == 0) {
        return (*(const volatile uint32_t *)(g_appfw_base + A7IV_AF_SW_HUMAN_VA) == 0u) ? 1u : 0u;
    }
    if (idx == 1) {
        return (*(const volatile uint32_t *)(g_appfw_base + A7IV_AF_SW_ANIMAL_VA) == 0u) ? 1u : 0u;
    }
    if (idx == 2) {
        return (*(const volatile uint32_t *)(g_appfw_base + A7IV_AF_SW_BIRD_VA) == 0u) ? 1u : 0u;
    }
    if (idx >= 3) {
        uint32_t cidx = (uint32_t)(idx - 3);
        uint32_t en = 0u;
        pthread_mutex_lock(&g_mu);
        if (cidx < af_sw_custom_count_locked()) {
            en = g_store[cidx].switch_enabled ? 1u : 0u;
        }
        pthread_mutex_unlock(&g_mu);
        return en;
    }
    return 0u;
}

static void af_on_af_sw_set(int idx, uint8_t checked, void (*orig)(int, uint8_t)) {
    (void)orig;
    if (!g_appfw_base) return;
    if (idx >= 0 && idx <= 2) {
        uint32_t h = 0u, a = 0u, b = 0u;
        int do_commit = 0;
        pthread_mutex_lock(&g_mu);
        if (idx == 0) {
            g_sw_batch_mask = 1u;
            g_sw_batch_stock[0] = checked ? 0u : 1u;
        } else if (idx == 1) {
            g_sw_batch_mask |= 2u;
            g_sw_batch_stock[1] = checked ? 0u : 1u;
        } else {
            g_sw_batch_mask |= 4u;
            g_sw_batch_stock[2] = checked ? 0u : 1u;
            if (g_sw_batch_mask == 7u) {
                h = g_sw_batch_stock[0];
                a = g_sw_batch_stock[1];
                b = g_sw_batch_stock[2];
                do_commit = 1;
            }
            g_sw_batch_mask = 0u;
        }
        pthread_mutex_unlock(&g_mu);

        if (do_commit) {
            typedef void (*ctor_fn)(void *);
            typedef void (*set_sw_fn)(void *, uint32_t, uint32_t, uint32_t);
            typedef void (*dtor_fn)(void *);
            ctor_fn   ctor   = (ctor_fn)(g_appfw_base + A7IV_AF_MODEL_API_CTOR_VA);
            set_sw_fn set_sw = (set_sw_fn)(g_appfw_base + A7IV_AF_MODEL_API_SET_SW_VA);
            dtor_fn   dtor   = (dtor_fn)(g_appfw_base + A7IV_AF_MODEL_API_DTOR_VA);
            uint64_t ctx[2] = { 0u, 0u };
            ctor(ctx);
            set_sw(ctx, h, a, b);
            dtor(ctx);
        }
        return;
    }
    if (idx >= 3) {
        uint32_t cidx = (uint32_t)(idx - 3);
        pthread_mutex_lock(&g_mu);
        uint32_t sw_cnt = af_sw_custom_count_locked();
        if (cidx < sw_cnt) {
            g_store[cidx].switch_enabled = checked ? 1u : 0u;
            af_request_switch_save_locked();
        }
        pthread_mutex_unlock(&g_mu);
    }
}

static void af_sw_confirm(uint32_t item) {
    /* Guard custom 526 items (6010..6018) so stock sub_1CDC454 never aborts on unknown IDs. */
    if (item >= A7IV_AF_ITEM_SW_BASE &&
        item < A7IV_AF_ITEM_SW_BASE + A7IV_AF_SW_MAX_CUSTOM) {
        uint32_t cidx = item - A7IV_AF_ITEM_SW_BASE;
        pthread_mutex_lock(&g_mu);
        if (cidx < af_sw_custom_count_locked()) {
            g_store[cidx].switch_enabled ^= 1u;
            af_request_switch_save_locked();
        }
        pthread_mutex_unlock(&g_mu);
        return;
    }
    if (g_stock_sw_orig_confirm) g_stock_sw_orig_confirm(item);
}

static uint32_t af_sw_avail(void) {
    af_mark_ui_thread();
    pthread_mutex_lock(&g_mu);
    af_sync_menu_row_counts_locked();
    af_refresh_store_i18n_if_needed_locked();
    pthread_mutex_unlock(&g_mu);
    return 1u;
}

static uint32_t af_sw_screen(void) {
    pthread_mutex_lock(&g_mu);
    af_sync_menu_row_counts_locked();
    uint32_t cnt = g_store_count;
    pthread_mutex_unlock(&g_mu);
    if (cnt > 0u) return A7IV_AF_SW_SCREEN_DYNAMIC; /* 184 = scr7181_0002 dynamic checkbox list */
    return g_stock_sw_orig_screen ? g_stock_sw_orig_screen() : 183u;
}

/* ---------- Touch OSD 1373 & Custom Key 1373 Single-Tap Sequential Cycle ---------- */
static void af_set_prop946_unlocked(uint32_t val) {
    if (!g_appfw_base) return;
    typedef uint32_t  *(*u32_ptr_fn)(void);
    typedef uint32_t **(*u32_ptr2_fn)(void);
    typedef void       (*tx_fn)(af_model_tx_t *);
    typedef void      *(*prop_set_ptr_fn)(af_prop_handle_t *, const uint32_t *);
    typedef void       (*prop_commit_fn)(af_prop_handle_t *);

    u32_ptr_fn      get_p946_val    = (u32_ptr_fn)(g_appfw_base + AF_PROP946_VAL_VA);
    u32_ptr2_fn     get_p946_shadow = (u32_ptr2_fn)(g_appfw_base + AF_PROP946_SHADOW_VA);
    tx_fn           tx_begin        = (tx_fn)(g_appfw_base + AF_TX_BEGIN_VA);
    prop_set_ptr_fn p946_set        = (prop_set_ptr_fn)(g_appfw_base + AF_PROP946_SET_PTR_VA);
    prop_commit_fn  p946_commit     = (prop_commit_fn)(g_appfw_base + AF_PROP946_COMMIT_VA);
    tx_fn           tx_end          = (tx_fn)(g_appfw_base + AF_TX_END_VA);

    af_model_tx_t tx = { 0u, NULL };
    tx_begin(&tx);
    uint32_t *p946 = get_p946_val();
    if (p946) {
        uint32_t new_val = val;
        af_prop_handle_t h946 = {
            .val_p = p946, .shadow_pp = get_p946_shadow(), .prop_id = 946u,
            .dirty = 0u, .shadow_synced = 0u, .pad = { 0u, 0u }, .tx_ctx = tx.tx_ctx,
        };
        (void)p946_set(&h946, &new_val);
        p946_commit(&h946);
    }
    tx_end(&tx);
}

/* Read stock 526 enable flags & per-subject HAITA blocks under ap_ModelLock (NEVER holding g_mu). */
static void af_read_stock_switch_and_haita_unlocked(uint8_t stock_en[3], uint8_t haita_blk[3],
                                                    uint32_t *out_hw_subj) {
    stock_en[0] = stock_en[1] = stock_en[2] = 1u;
    haita_blk[0] = haita_blk[1] = haita_blk[2] = 0u;
    *out_hw_subj = A7IV_AF_SUBJ_VAL_HUMAN;
    if (!g_appfw_base) return;

    typedef void    (*lock_fn)(void);
    typedef uint8_t *(*haita_fn)(void);
    lock_fn  do_lock   = (lock_fn)(g_appfw_base + AF_MODEL_LOCK_VA);
    lock_fn  do_unlock = (lock_fn)(g_appfw_base + AF_MODEL_UNLOCK_VA);
    haita_fn get_haita = (haita_fn)(g_appfw_base + 0x028F7BB8u);

    do_lock();
    stock_en[0] = (*(const volatile uint32_t *)(g_appfw_base + A7IV_AF_SW_HUMAN_VA) == 0u) ? 1u : 0u;
    stock_en[1] = (*(const volatile uint32_t *)(g_appfw_base + A7IV_AF_SW_ANIMAL_VA) == 0u) ? 1u : 0u;
    stock_en[2] = (*(const volatile uint32_t *)(g_appfw_base + A7IV_AF_SW_BIRD_VA) == 0u) ? 1u : 0u;
    uint8_t *hb = get_haita();
    if (hb) {
        haita_blk[0] = hb[21]; /* Human HAITA */
        haita_blk[1] = hb[22]; /* Animal HAITA */
        haita_blk[2] = hb[23]; /* Bird HAITA */
    }
    *out_hw_subj = *(const volatile uint32_t *)(g_appfw_base + A7IV_AF_SUBJ_GLOBAL_VA);
    do_unlock();
}

static void af_cycle_subject_unlocked(void) {
    uint8_t stock_en[3], haita_blk[3];
    uint32_t hw_subj = A7IV_AF_SUBJ_VAL_HUMAN;
    af_read_stock_switch_and_haita_unlocked(stock_en, haita_blk, &hw_subj);

    int do_sync_stock_hw = -1;

    pthread_mutex_lock(&g_mu);
    af_handle_external_exit_if_needed_locked();
    af_refresh_store_i18n_if_needed_locked();

    /* Align 1373 cycle range with 526 Switch Setting cap (3 stock + up to 9 custom models). */
    uint32_t sw_custom = af_sw_custom_count_locked();
    uint32_t total = 3u + sw_custom;
    uint32_t cur_pos = 0u;
    int was_custom = 0;
    if (g_active_idx >= 0 && (uint32_t)g_active_idx < g_store_count) {
        cur_pos = ((uint32_t)g_active_idx < sw_custom) ? (3u + (uint32_t)g_active_idx) : (total - 1u);
        was_custom = 1;
    } else {
        uint32_t eff_hw = (g_pending_hw_override <= A7IV_AF_SUBJ_VAL_BIRD) ? g_pending_hw_override : hw_subj;
        if (eff_hw > A7IV_AF_SUBJ_VAL_BIRD) eff_hw = A7IV_AF_SUBJ_VAL_HUMAN;
        cur_pos = eff_hw;
    }

    int next_pos = -1;
    for (uint32_t step = 1u; step < total; ++step) {
        uint32_t cand = (cur_pos + step) % total;
        if (cand < 3u) {
            if (stock_en[cand] && haita_blk[cand] == 0u) {
                next_pos = (int)cand;
                break;
            }
        } else {
            uint32_t cidx = cand - 3u;
            if (cidx < sw_custom && g_store[cidx].switch_enabled) {
                uint32_t host_hw = a7iv_afm_slot_to_hw_target(g_store[cidx].host_slot);
                if (host_hw <= A7IV_AF_SUBJ_VAL_BIRD && haita_blk[host_hw] == 0u) {
                    next_pos = (int)cand;
                    break;
                }
            }
        }
    }

    if (next_pos >= 0) {
        if (next_pos < 3) {
            if (was_custom) {
                af_restore_stock_optimistic_locked((uint32_t)next_pos);
            } else {
                g_pending_hw_override = 0xFFu;
                do_sync_stock_hw = next_pos;
            }
        } else {
            af_activate_custom_optimistic_locked((uint32_t)(next_pos - 3));
        }
    }
    pthread_mutex_unlock(&g_mu);

    if (do_sync_stock_hw >= 0) {
        af_call_set_subject_detection_unlocked((uint32_t)do_sync_stock_hw);
    }
}

static uint64_t af_on_touch_1373(void *ctrl) {
    typedef uint64_t (*orig_fn_t)(void *);
    orig_fn_t orig = (orig_fn_t)(uintptr_t)g_touch_1373_orig;
    if (!g_appfw_base) return orig ? orig(ctrl) : 1u;

    af_mark_ui_thread();
    pthread_mutex_lock(&g_mu);
    af_handle_external_exit_if_needed_locked();
    uint32_t cnt = g_store_count;
    int active = (g_active_idx >= 0) ? 1 : 0;
    pthread_mutex_unlock(&g_mu);
    if (cnt == 0u && !active) {
        return orig ? orig(ctrl) : 1u;
    }

    typedef void      (*lock_fn)(void);
    typedef uint32_t *(*u32_ptr_fn)(void);
    typedef uint8_t  *(*u8_ptr_fn)(void);
    typedef void      (*open_scr_fn)(void *, const uint32_t *, const uint32_t *, const uint32_t *);
    lock_fn    do_lock   = (lock_fn)(g_appfw_base + AF_MODEL_LOCK_VA);
    lock_fn    do_unlock = (lock_fn)(g_appfw_base + AF_MODEL_UNLOCK_VA);
    u32_ptr_fn get_busy  = (u32_ptr_fn)(g_appfw_base + AF_TOUCH_BUSY_PTR_VA);
    u8_ptr_fn  get_haita = (u8_ptr_fn)(g_appfw_base + 0x028F7BB8u);

    do_lock();
    uint32_t busy = get_busy ? *get_busy() : 0u;
    uint8_t haita_1713 = get_haita ? get_haita()[20] : 0u;
    do_unlock();

    if (busy == 1u) return 1u;
    if (haita_1713 != 0u) {
        /* Let stock show native HAITA caution popup for PRMID 1713 */
        return orig ? orig(ctrl) : 1u;
    }

    af_cycle_subject_unlocked();
    af_set_prop946_unlocked(AF_UI_SWITCH_SUBJ);

    open_scr_fn open_scr = (open_scr_fn)(g_appfw_base + AF_TOUCH_OPEN_SCR_VA);
    uint32_t sid = AF_SCR_TOGGLE_FEEDBACK;
    uint32_t n1  = AF_SCR_NONE;
    uint32_t n2  = AF_SCR_NONE;
    open_scr(ctrl, &sid, &n1, &n2);
    return 1u;
}

static uint64_t af_on_ckey_1373(void *ctrl, void *ev) {
    typedef uint64_t (*orig_fn_t)(void *, void *);
    orig_fn_t orig = (orig_fn_t)(uintptr_t)g_ckey_1373_orig;
    if (!g_appfw_base) return orig ? orig(ctrl, ev) : 1u;

    af_mark_ui_thread();
    pthread_mutex_lock(&g_mu);
    af_handle_external_exit_if_needed_locked();
    uint32_t cnt = g_store_count;
    int active = (g_active_idx >= 0) ? 1 : 0;
    pthread_mutex_unlock(&g_mu);
    if (cnt == 0u && !active) {
        return orig ? orig(ctrl, ev) : 1u;
    }

    typedef void      (*lock_fn)(void);
    typedef uint32_t *(*u32_ptr_fn)(void);
    typedef uint8_t  *(*u8_ptr_fn)(void);
    typedef uint8_t   (*guard_fn)(void *);
    typedef void      (*pre_toast_fn)(void *);
    typedef void      (*open_scr_fn)(void *, const uint32_t *, const uint32_t *, const uint32_t *);

    lock_fn      do_lock   = (lock_fn)(g_appfw_base + AF_MODEL_LOCK_VA);
    lock_fn      do_unlock = (lock_fn)(g_appfw_base + AF_MODEL_UNLOCK_VA);
    u32_ptr_fn   get_busy1 = (u32_ptr_fn)(g_appfw_base + AF_CKEY_BUSY1_PTR_VA);
    u32_ptr_fn   get_busy2 = (u32_ptr_fn)(g_appfw_base + AF_CKEY_BUSY2_PTR_VA);
    u8_ptr_fn    get_haita = (u8_ptr_fn)(g_appfw_base + 0x028F7BB8u);
    guard_fn     chk_guard = (guard_fn)(g_appfw_base + AF_CKEY_GUARD_VA);

    do_lock();
    uint32_t busy1 = get_busy1 ? *get_busy1() : 0u;
    do_unlock();
    if (busy1 == 1u) return 1u;

    if (ctrl && chk_guard((uint8_t *)ctrl + 24) != 0u) {
        return orig ? orig(ctrl, ev) : 1u;
    }

    do_lock();
    uint32_t busy2 = get_busy2 ? *get_busy2() : 0u;
    uint8_t haita_1713 = get_haita ? get_haita()[20] : 0u;
    do_unlock();
    if (busy2 == 1u) return 1u;
    if (haita_1713 != 0u) {
        return orig ? orig(ctrl, ev) : 1u;
    }

    af_cycle_subject_unlocked();

    pre_toast_fn pre_toast = (pre_toast_fn)(g_appfw_base + AF_CKEY_PRE_TOAST_VA);
    pre_toast(ctrl);
    af_set_prop946_unlocked(AF_UI_SWITCH_SUBJ);

    open_scr_fn open_scr = (open_scr_fn)(g_appfw_base + AF_CKEY_OPEN_SCR_VA);
    uint32_t sid = AF_SCR_TOGGLE_FEEDBACK;
    uint32_t n1  = AF_SCR_NONE;
    uint32_t n2  = AF_SCR_NONE;
    open_scr(ctrl, &sid, &n1, &n2);
    return 1u;
}

/* ---------- PRMID 1713 External Change Auto-Exit (MR1/2/3 Recall, Reset, PTP) ---------- */
static uint64_t af_on_prmid1713_commit(void) {
    typedef uint64_t (*orig_fn_t)(void);
    orig_fn_t orig = (orig_fn_t)(uintptr_t)g_prmid1713_orig;
    uint64_t ret = orig ? orig() : 1u;

    if (__atomic_load_n(&g_self_writing, __ATOMIC_ACQUIRE) != 0) {
        return ret;
    }
    if (g_appfw_base && *(const volatile uint8_t *)(g_appfw_base + A7IV_AF_PRMID873_WAIT_PON_VA) != 0u) {
        /* Warm resume / power-on completion: preserve active custom model */
        return ret;
    }
    if (__atomic_load_n(&g_active_custom_atomic, __ATOMIC_ACQUIRE) != 0) {
        __atomic_store_n(&g_active_custom_atomic, 0, __ATOMIC_RELEASE);
        __atomic_store_n(&g_ext_subj_write_pending, 1, __ATOMIC_RELEASE);
        /* [H11] Immediately wake worker without blocking PRMID 1713 commit (non-blocking trylock):
         * ensures Factory Reset ("Initialize") and hidden-DISP MR recall unmount /usr/sabin and
         * clear /cert/af/active.state right away instead of waiting for a UI repaint! */
        if (pthread_mutex_trylock(&g_mu) == 0) {
            af_handle_external_exit_if_needed_locked();
            pthread_mutex_unlock(&g_mu);
        } else {
            pthread_cond_broadcast(&g_cv);
        }
    }
    return ret;
}

/* [M6] Bounded Warm-Suspend / Power-Off quiesce (invoked via g_sa07_af_bridge.on_power_off).
 * Drains any pending external exit and waits up to 2000 ms for in-flight mount/reload/import
 * jobs to finish before sequence_power_off::run tears down the camera. */
static void af_on_power_off(void) {
    pthread_mutex_lock(&g_mu);
    af_handle_external_exit_if_needed_locked();
    if (g_has_pending_job || g_switch_save_pending || g_job_in_flight || g_import_in_flight) {
        struct timespec dl;
        if (clock_gettime(CLOCK_REALTIME, &dl) == 0) {
            dl.tv_sec += 2;
            while (g_has_pending_job || g_switch_save_pending || g_job_in_flight || g_import_in_flight) {
                if (pthread_cond_timedwait(&g_cv, &g_mu, &dl) == ETIMEDOUT) {
                    break;
                }
            }
        }
    }
    pthread_mutex_unlock(&g_mu);
}

/* ---------- First-Frame Icon Materialization Hooks (Scr212, Fn12, FnBelt, FnPort) ---------- */
static void af_prepare_ui_icons_on_enter(void) {
    af_mark_ui_thread();
    pthread_mutex_lock(&g_mu);
    af_handle_external_exit_if_needed_locked();
    af_refresh_store_i18n_if_needed_locked();
    if (g_icons_dirty) {
        af_sync_merged_icons_locked();
    }
    pthread_mutex_unlock(&g_mu);
}

static uint64_t af_on_scr212_enter(void *ctrl, void *arg) {
    af_prepare_ui_icons_on_enter();
    typedef uint64_t (*orig_fn_t)(void *, void *);
    orig_fn_t orig = (orig_fn_t)(uintptr_t)g_scr212_enter_orig;
    return orig ? orig(ctrl, arg) : 0u;
}

static uint64_t af_on_fn12_enter(void *ctrl, void *arg) {
    af_prepare_ui_icons_on_enter();
    typedef uint64_t (*orig_fn_t)(void *, void *);
    orig_fn_t orig = (orig_fn_t)(uintptr_t)g_fn12_enter_orig;
    return orig ? orig(ctrl, arg) : 0u;
}

static uint64_t af_on_fn_belt_enter(void *ctrl, void *arg) {
    af_prepare_ui_icons_on_enter();
    typedef uint64_t (*orig_fn_t)(void *, void *);
    orig_fn_t orig = (orig_fn_t)(uintptr_t)g_fn_belt_enter_orig;
    return orig ? orig(ctrl, arg) : 0u;
}

static uint64_t af_on_fn_port_enter(void *ctrl, void *arg) {
    af_prepare_ui_icons_on_enter();
    typedef uint64_t (*orig_fn_t)(void *, void *);
    orig_fn_t orig = (orig_fn_t)(uintptr_t)g_fn_port_enter_orig;
    return orig ? orig(ctrl, arg) : 0u;
}

static uint64_t af_on_fn0001_enter(void *ctrl, void *arg) {
    af_prepare_ui_icons_on_enter();
    typedef uint64_t (*orig_fn_t)(void *, void *);
    orig_fn_t orig = (orig_fn_t)(uintptr_t)g_fn0001_enter_orig;
    return orig ? orig(ctrl, arg) : 0u;
}

static uint64_t af_on_fn0104_enter(void *ctrl, void *arg) {
    af_prepare_ui_icons_on_enter();
    typedef uint64_t (*orig_fn_t)(void *, void *);
    orig_fn_t orig = (orig_fn_t)(uintptr_t)g_fn0104_enter_orig;
    return orig ? orig(ctrl, arg) : 0u;
}

static uint64_t af_on_fn7273_enter(void *ctrl, void *arg) {
    af_prepare_ui_icons_on_enter();
    typedef uint64_t (*orig_fn_t)(void *, void *);
    orig_fn_t orig = (orig_fn_t)(uintptr_t)g_fn7273_enter_orig;
    return orig ? orig(ctrl, arg) : 0u;
}

static int af_patch_u64_relro(uintptr_t addr, uint64_t new_val, int restore_ro) {
    long ps = sysconf(_SC_PAGESIZE);
    if (ps <= 0) ps = 4096;
    uintptr_t page = addr & ~((uintptr_t)ps - 1u);
    if (mprotect((void *)page, (size_t)ps, PROT_READ | PROT_WRITE) != 0) {
        return -1;
    }
    __atomic_store_n((volatile uint64_t *)addr, new_val, __ATOMIC_RELEASE);
    if (restore_ro) {
        (void)mprotect((void *)page, (size_t)ps, PROT_READ);
    }
    return 0;
}

/* Install RELRO hooks (strict stock preimage on AF-owned slots; chainable on all 6 Fn screens
 * so libaf.so coexists cleanly with libclk.so regardless of load order). */
static void af_install_relro_hooks_locked(uintptr_t base) {
    g_relro_hooked = 0;
    if (!base) return;
#ifdef AF_PLUGIN_TEST
    const int restore_ro = 0;
#else
    const int restore_ro = 1;
#endif
    typedef struct {
        uint32_t  slot_off;
        uint32_t  expected_off; /* 0 = chain any non-NULL pointer (shared with libclk.so) */
        void     *hook_fn;
        uint64_t *orig_out;
    } af_relro_desc_t;

    const af_relro_desc_t descs[10] = {
        { A7IV_AF_TOUCH_1373_SLOT_VA,    A7IV_AF_TOUCH_1373_ORIG_VA,   (void *)af_on_touch_1373,       &g_touch_1373_orig    },
        { A7IV_AF_CKEY_1373_SLOT_VA,     A7IV_AF_CKEY_1373_ORIG_VA,    (void *)af_on_ckey_1373,        &g_ckey_1373_orig     },
        { A7IV_AF_PRMID1713_SLOT_VA,     A7IV_AF_PRMID1713_ORIG_VA,    (void *)af_on_prmid1713_commit, &g_prmid1713_orig     },
        { A7IV_AF_SCR212_ENTER_SLOT_VA,  A7IV_AF_SCR212_ENTER_ORIG_VA, (void *)af_on_scr212_enter,     &g_scr212_enter_orig  },
        { A7IV_AF_FN12_ENTER_SLOT_VA,    0u,                           (void *)af_on_fn12_enter,       &g_fn12_enter_orig    },
        { A7IV_AF_FN_BELT_ENTER_SLOT_VA, 0u,                           (void *)af_on_fn_belt_enter,    &g_fn_belt_enter_orig },
        { A7IV_AF_FN_PORT_ENTER_SLOT_VA, 0u,                           (void *)af_on_fn_port_enter,    &g_fn_port_enter_orig },
        { A7IV_AF_FN0001_ENTER_SLOT_VA,  0u,                           (void *)af_on_fn0001_enter,     &g_fn0001_enter_orig  },
        { A7IV_AF_FN0104_ENTER_SLOT_VA,  0u,                           (void *)af_on_fn0104_enter,     &g_fn0104_enter_orig  },
        { A7IV_AF_FN7273_ENTER_SLOT_VA,  0u,                           (void *)af_on_fn7273_enter,     &g_fn7273_enter_orig  },
    };

    int ok_count = 0;
    for (int i = 0; i < 10; ++i) {
        uintptr_t slot_va = base + descs[i].slot_off;
        uint64_t cur = *(const volatile uint64_t *)slot_va;
        uint64_t want = (uint64_t)(uintptr_t)descs[i].hook_fn;
        if (cur == want) {
            ++ok_count;
            continue;
        }
        int match = (descs[i].expected_off != 0u)
                        ? (cur == (uint64_t)(base + descs[i].expected_off))
                        : (cur != 0u);
        if (!match) continue;
        *descs[i].orig_out = cur;
        __atomic_thread_fence(__ATOMIC_RELEASE);
        if (af_patch_u64_relro(slot_va, want, restore_ro) == 0) {
            ++ok_count;
        } else {
            *descs[i].orig_out = 0u;
        }
    }
    g_relro_hooked = (ok_count == 10) ? 1 : 0;
}

/* ---------- Management Menu Callbacks (Import / Delete) ---------- */
static uint32_t af_always_avail(void) { return 1u; }
static void     af_noop_stage(uint32_t v) { (void)v; }
static uint32_t af_screen_749(void) { return 749u; }
static uint32_t af_restr_none(void) { return 0u; }

static int af_switch_727_submenu_target(uint32_t target_ui_id) {
    if (!g_appfw_base) return 0;
    typedef uint32_t  *(*u32_ptr_fn)(void);
    typedef uint32_t **(*u32_ptr2_fn)(void);
    typedef void       (*tx_fn)(af_model_tx_t *);
    typedef void      *(*prop_set_ptr_fn)(af_prop_handle_t *, const uint32_t *);
    typedef void       (*prop_commit_fn)(af_prop_handle_t *);

    u32_ptr_fn      get_p946_val    = (u32_ptr_fn)(g_appfw_base + AF_PROP946_VAL_VA);
    u32_ptr2_fn     get_p946_shadow = (u32_ptr2_fn)(g_appfw_base + AF_PROP946_SHADOW_VA);
    u32_ptr_fn      get_p939_val    = (u32_ptr_fn)(g_appfw_base + AF_PROP939_VAL_VA);
    u32_ptr2_fn     get_p939_shadow = (u32_ptr2_fn)(g_appfw_base + AF_PROP939_SHADOW_VA);
    tx_fn           tx_begin        = (tx_fn)(g_appfw_base + AF_TX_BEGIN_VA);
    prop_set_ptr_fn p946_set        = (prop_set_ptr_fn)(g_appfw_base + AF_PROP946_SET_PTR_VA);
    prop_commit_fn  p946_commit     = (prop_commit_fn)(g_appfw_base + AF_PROP946_COMMIT_VA);
    prop_set_ptr_fn p939_set        = (prop_set_ptr_fn)(g_appfw_base + AF_PROP939_SET_PTR_VA);
    prop_commit_fn  p939_commit     = (prop_commit_fn)(g_appfw_base + AF_PROP939_COMMIT_VA);
    tx_fn           tx_end          = (tx_fn)(g_appfw_base + AF_TX_END_VA);

    int switched = 0;
    af_model_tx_t tx = { 0u, NULL };
    tx_begin(&tx);
    uint32_t *p946 = get_p946_val();
    uint32_t *p939 = get_p939_val();
    if (p946 && *p946 == A7IV_AF_UI_IMPORT_ENTRY) {
        uint32_t new_val = target_ui_id;
        af_prop_handle_t h946 = {
            .val_p = p946, .shadow_pp = get_p946_shadow(), .prop_id = 946u,
            .dirty = 0u, .shadow_synced = 0u, .pad = { 0u, 0u }, .tx_ctx = tx.tx_ctx,
        };
        (void)p946_set(&h946, &new_val);
        p946_commit(&h946);
        if (p939) {
            af_prop_handle_t h939 = {
                .val_p = p939, .shadow_pp = get_p939_shadow(), .prop_id = 939u,
                .dirty = 0u, .shadow_synced = 0u, .pad = { 0u, 0u }, .tx_ctx = tx.tx_ctx,
            };
            (void)p939_set(&h939, &new_val);
            p939_commit(&h939);
        }
        switched = 1;
    }
    tx_end(&tx);
    return switched;
}

static uint32_t af_import_entry_screen(void) {
    if (af_switch_727_submenu_target(A7IV_AF_UI_MEDIA_SUB)) {
        pthread_mutex_lock(&g_mu);
        af_scan_slot_locked(0u, 0);
        af_scan_slot_locked(1u, 0);
        af_write_status_locked("enter_select_media");
        pthread_mutex_unlock(&g_mu);
    }
    return 727u;
}

static uint32_t af_import_slot_get(uint32_t slot) { (void)slot; return 0u; }

static uint32_t af_import_slot_screen(uint32_t slot) {
    slot &= 1u;
    pthread_mutex_lock(&g_mu);
    g_active_import_slot = slot;
    af_scan_slot_locked(slot, 0);
    af_write_status_locked(slot == 0u ? "open_slot1" : "open_slot2");
    pthread_mutex_unlock(&g_mu);
    return 749u;
}

static void af_import_slot_confirm(uint32_t slot, uint32_t item) {
    slot &= 1u;
    uint32_t base = (slot == 0u) ? A7IV_AF_ITEM_IMPORT_S1_BASE : A7IV_AF_ITEM_IMPORT_S2_BASE;
    if (item <= base || item > base + A7IV_AF_MAX_CARD_FILES) return;
    uint32_t idx = item - (base + 1u);

    af_job_t job;
    int has_job = 0;
    pthread_mutex_lock(&g_mu);
    g_active_import_slot = slot;
    af_slot_scan_t *sc = &g_slot_scan[slot];
    if (idx < sc->count) {
        memset(&job, 0, sizeof(job));
        job.kind = AF_JOB_IMPORT_ONE;
        job.slot = slot;
        job.expected_size = sc->files[idx].total_size;
        job.via_fsys = sc->files[idx].via_fsys;
        snprintf(job.filename, sizeof(job.filename), "%.63s", sc->files[idx].filename);
        snprintf(job.full_path, sizeof(job.full_path), "%.255s", sc->files[idx].full_path);
        has_job = 1;
    }
    pthread_mutex_unlock(&g_mu);

    /* [M10] Wait for any in-flight worker job under g_mu before synchronous UI-thread import
     * so /cert/af, g_worker_gen, and g_last_err are never accessed concurrently. */
    if (has_job) {
        pthread_mutex_lock(&g_mu);
        while (g_job_in_flight || g_import_in_flight) {
            pthread_cond_wait(&g_cv, &g_mu);
        }
        g_import_in_flight = 1;
        pthread_mutex_unlock(&g_mu);

        af_worker_import_one_unlocked(&job);

        pthread_mutex_lock(&g_mu);
        g_import_in_flight = 0;
        pthread_cond_broadcast(&g_cv);
        pthread_mutex_unlock(&g_mu);
    }
}

static uint32_t af_import_slot_restr(uint32_t slot) {
    slot &= 1u;
    pthread_mutex_lock(&g_mu);
    uint32_t blocked = (!g_slot_scan[slot].mounted || g_slot_scan[slot].count == 0u) ? 1u : 0u;
    pthread_mutex_unlock(&g_mu);
    return blocked;
}

static uint32_t af_import_s1_get(void)            { return af_import_slot_get(0u); }
static uint32_t af_import_s1_screen(void)         { return af_import_slot_screen(0u); }
static void     af_import_s1_confirm(uint32_t it) { af_import_slot_confirm(0u, it); }
static uint32_t af_import_s1_restr(void)          { return af_import_slot_restr(0u); }

static uint32_t af_import_s2_get(void)            { return af_import_slot_get(1u); }
static uint32_t af_import_s2_screen(void)         { return af_import_slot_screen(1u); }
static void     af_import_s2_confirm(uint32_t it) { af_import_slot_confirm(1u, it); }
static uint32_t af_import_s2_restr(void)          { return af_import_slot_restr(1u); }

static uint32_t af_delete_avail(void) {
    pthread_mutex_lock(&g_mu);
    af_sync_menu_row_counts_locked();
    pthread_mutex_unlock(&g_mu);
    return 1u;
}

static uint32_t af_delete_get(void) { return 0u; }

static void af_delete_confirm(uint32_t item) {
    pthread_mutex_lock(&g_mu);
    int need_restore = 0;

    if (item == A7IV_AF_ITEM_DELETE_BASE + 1u) {
        int was_active = (g_active_idx >= 0 || g_mounted_slot != A7IV_AFM_SLOT_NONE);
        for (uint32_t i = 0u; i < g_store_count; ++i) {
            unlink(g_store[i].full_path);
        }
        char sw_path[256];
        snprintf(sw_path, sizeof(sw_path), "%.159s/switch.state", g_store_dir);
        (void)unlink(sw_path);
        af_reload_store_locked();
        if (was_active) need_restore = 1;
        af_write_status_locked("delete_all");
    } else if (item >= A7IV_AF_ITEM_DELETE_BASE + 2u &&
               item < A7IV_AF_ITEM_DELETE_BASE + 2u + A7IV_AF_MAX_MODELS) {
        uint32_t idx = item - (A7IV_AF_ITEM_DELETE_BASE + 2u);
        if (idx < g_store_count) {
            int deleting_active = ((int)idx == g_active_idx ||
                                   (g_mounted_filename[0] != '\0' &&
                                    af_streq_ci(g_store[idx].filename, g_mounted_filename)));
            if (unlink(g_store[idx].full_path) == 0) {
                af_reload_store_locked();
                if (deleting_active) need_restore = 1;
                af_write_status_locked("delete_one");
            }
        }
    }

    if (need_restore) {
        af_restore_stock_optimistic_locked(0xFFu);
    }
    pthread_mutex_unlock(&g_mu);
    af_kick_ui();
}

static uint32_t af_delete_restr(void) {
    pthread_mutex_lock(&g_mu);
    uint32_t empty = (g_store_count == 0u) ? 1u : 0u;
    pthread_mutex_unlock(&g_mu);
    return empty;
}

/* ---------- Sony 7-Map + cat/grp Registration & Stock 537/525 Page Wrap ---------- */
static void af_init_leaf_base(uint64_t dst[24], const uint64_t *page_tpl,
                              const uint32_t *subj_tpl, uint32_t title_str_id,
                              uint64_t (*rows_ptr)[16], uint32_t row_count,
                              uint64_t avail_fn, uint64_t get_fn,
                              uint64_t confirm_fn, uint64_t screen_fn,
                              uint64_t restr_fn) {
    for (uint32_t i = 0u; i < 24u; ++i) dst[i] = page_tpl[i];
    uint32_t *p = (uint32_t *)dst;
    for (uint32_t i = 10u; i <= 20u; ++i) p[i] = subj_tpl[i];
    p[0]  = title_str_id;
    p[3]  = 0xFFFFFFFFu;
    p[6]  = 0x02FF0004u;
    p[7]  = 0x02FF0005u;
    p[8]  = 0x000004CFu;
    p[21] = row_count;
    p[24] = 0xFFFFFFFFu;
    p[25] = 0x3B98u;
    p[26] = 0x4E21u;
    p[46] = 0x00004E21u;
    p[47] = 0x00000CA4u;
    dst[11] = (uint64_t)(uintptr_t)rows_ptr;
    dst[14] = avail_fn;
    dst[15] = get_fn;
    dst[16] = rows_ptr ? (uint64_t)(uintptr_t)af_noop_stage : 0ULL;
    dst[17] = confirm_fn;
    ((unsigned char *)p)[144] = 0u;
    dst[19] = screen_fn;
    dst[20] = 0ULL;
    dst[21] = restr_fn;
    dst[22] = 0ULL;
}

static void af_init_sub727(uint64_t dst[32], const uint64_t *sub_tpl, uint32_t title_str_id,
                           uint32_t child0_rp, uint64_t *child0_obj,
                           uint32_t child1_rp, uint64_t *child1_obj) {
    for (uint32_t i = 0u; i < 32u; ++i) dst[i] = sub_tpl[i];
    uint32_t *s32 = (uint32_t *)dst;
    s32[0] = title_str_id;
    s32[1] = title_str_id;
    s32[2] = 0xFFFFFFFFu;
    s32[3] = 727u;
    dst[4] = (uint64_t)(uintptr_t)af_always_avail;
    for (uint32_t off = 0x38u; off < 0x62u; off += 2u) {
        *(uint16_t *)((unsigned char *)dst + off) = 1u;
    }
    *(uint32_t *)((unsigned char *)dst + 0x64u) = 2u;
    dst[14] = (uint64_t)child0_rp;
    dst[15] = (uint64_t)(uintptr_t)child0_obj;
    dst[16] = (uint64_t)child1_rp;
    dst[17] = (uint64_t)(uintptr_t)child1_obj;
    dst[18] = 0ULL;
    dst[19] = 0ULL;
}

static void af_init_import_rows(uint64_t rows[AF_IMPORT_ROWS_MAX][16],
                                const uint64_t *row_tpl,
                                uint32_t item_base, uint32_t status_str_id) {
    a7iv_menu_init_row_clean(rows[0], row_tpl, item_base + 0u, status_str_id,
                             0u, 0u, AF_RESTR_ENABLED, A7IV_ROW_CLEAR_ICONS_PRMID);
    for (uint32_t k = 0u; k < A7IV_AF_MAX_CARD_FILES; ++k) {
        a7iv_menu_init_row_clean(rows[1u + k], row_tpl,
                                 item_base + 1u + k,
                                 A7IV_AF_STR_CARD_FILE_BASE + k,
                                 1u + k, 1u, AF_RESTR_ENABLED,
                                 A7IV_ROW_CLEAR_ICONS_PRMID);
    }
}

static void af_wrap_stock_subject_detection(uintptr_t base) {
    const uint64_t *stock_subj = (const uint64_t *)(base + A7IV_AF_STOCK_SUBJ_PAGE_VA);
    const uint64_t (*stock_rows)[16] = (const uint64_t (*)[16])(base + A7IV_AF_STOCK_SUBJ_ROWS_VA);
    for (uint32_t i = 0u; i < 24u; ++i) g_merged_subj_page[i] = stock_subj[i];

    /* Preserve all 9 stock rows (2314..2322) verbatim */
    for (uint32_t r = 0u; r < A7IV_AF_STOCK_SUBJ_ROWS; ++r) {
        memcpy(g_merged_subj_rows[r], stock_rows[r], sizeof(g_merged_subj_rows[r]));
    }

    /* Append 16 custom model rows derived from stock Human row[1] (all shooting modes visible, PRMID=1713) */
    for (uint32_t k = 0u; k < A7IV_AF_MAX_MODELS; ++k) {
        uint64_t *row = g_merged_subj_rows[A7IV_AF_STOCK_SUBJ_ROWS + k];
        a7iv_menu_init_row_clean(row, stock_rows[1],
                                 A7IV_AF_ITEM_MERGED_BASE + k,
                                 A7IV_AF_STR_MODEL_BASE + k,
                                 A7IV_AF_CUSTOM_VAL_BASE + k,
                                 1u, AF_RESTR_ENABLED, 0u);
        uint32_t *r32 = (uint32_t *)row;
        r32[4] = A7IV_AF_STR_DESC_BASE + k; /* Help description line in menu footer */
        r32[8] = A7IV_AF_STOCK_ICON_ANIMAL_NORM;
        r32[9] = A7IV_AF_STOCK_ICON_ANIMAL_SEL;
    }

    /* Re-point stock items 2314..2322 in MAP_ITEMS to our resident copy */
    unsigned char *items_map = (unsigned char *)(base + A7IV_SONY_MAP_ITEMS_VA);
    for (uint32_t r = 0u; r < A7IV_AF_STOCK_SUBJ_ROWS; ++r) {
        uint32_t item_id = 0u;
        memcpy(&item_id, g_merged_subj_rows[r], sizeof(item_id));
        (void)a7iv_rb_map_replace_ptr(items_map, item_id, (void *)g_merged_subj_rows[r]);
    }

    /* Register custom rows 5900..5915 under stock Subject Detection ui_id=525 */
    a7iv_menu_register_items_4maps(base, A7IV_AF_STOCK_SUBJ_UI_ID,
                                   &g_merged_subj_rows[A7IV_AF_STOCK_SUBJ_ROWS],
                                   A7IV_AF_MAX_MODELS);

    g_stock_subj_orig_avail   = (uint32_t (*)(void))(uintptr_t)stock_subj[14];
    g_stock_subj_orig_get     = (uint32_t (*)(void))(uintptr_t)stock_subj[15];
    g_stock_subj_orig_stage   = (void (*)(uint32_t))(uintptr_t)stock_subj[16];
    g_stock_subj_orig_confirm = (void (*)(uint32_t))(uintptr_t)stock_subj[17];

    ((uint32_t *)g_merged_subj_page)[21] = A7IV_AF_STOCK_SUBJ_ROWS;
    g_merged_subj_page[11] = (uint64_t)(uintptr_t)g_merged_subj_rows;
    g_merged_subj_page[14] = (uint64_t)(uintptr_t)af_subj_avail;
    g_merged_subj_page[15] = (uint64_t)(uintptr_t)af_subj_get;
    g_merged_subj_page[16] = (uint64_t)(uintptr_t)af_subj_stage;
    g_merged_subj_page[17] = (uint64_t)(uintptr_t)af_subj_confirm;

    g_merged_hooked = a7iv_rb_map_replace_ptr((unsigned char *)(base + A7IV_SONY_MAP_PAGES_VA),
                                              A7IV_AF_STOCK_SUBJ_RAW_PAGE,
                                              (void *)g_merged_subj_page);
}

static void af_wrap_stock_switch_page(uintptr_t base) {
    const uint64_t *stock_sw = (const uint64_t *)(base + A7IV_AF_STOCK_SW_PAGE_VA);
    const uint64_t (*stock_rows)[16] = (const uint64_t (*)[16])(base + A7IV_AF_STOCK_SW_ROWS_VA);
    for (uint32_t i = 0u; i < 24u; ++i) g_merged_sw_page[i] = stock_sw[i];

    /* Preserve all 8 stock rows (2323..2330) verbatim */
    for (uint32_t r = 0u; r < A7IV_AF_STOCK_SW_ROWS; ++r) {
        memcpy(g_merged_sw_rows[r], stock_rows[r], sizeof(g_merged_sw_rows[r]));
    }

    /* Append up to 9 custom checkbox rows derived from stock row[1] (Human, visible in all A7 IV modes) */
    for (uint32_t k = 0u; k < A7IV_AF_SW_MAX_CUSTOM; ++k) {
        uint64_t *row = g_merged_sw_rows[A7IV_AF_STOCK_SW_ROWS + k];
        memcpy(row, stock_rows[1], sizeof(g_merged_sw_rows[0]));
        uint32_t *r32 = (uint32_t *)row;
        r32[0] = A7IV_AF_ITEM_SW_BASE + k;
        r32[1] = A7IV_AF_ITEM_SW_BASE + k;
        r32[2] = A7IV_AF_STR_MODEL_BASE + k;
        r32[4] = A7IV_AF_STR_DESC_BASE + k;
    }

    unsigned char *items_map = (unsigned char *)(base + A7IV_SONY_MAP_ITEMS_VA);
    for (uint32_t r = 0u; r < A7IV_AF_STOCK_SW_ROWS; ++r) {
        uint32_t item_id = 0u;
        memcpy(&item_id, g_merged_sw_rows[r], sizeof(item_id));
        (void)a7iv_rb_map_replace_ptr(items_map, item_id, (void *)g_merged_sw_rows[r]);
    }

    a7iv_menu_register_items_4maps(base, A7IV_AF_STOCK_SW_UI_ID,
                                   &g_merged_sw_rows[A7IV_AF_STOCK_SW_ROWS],
                                   A7IV_AF_SW_MAX_CUSTOM);

    g_stock_sw_orig_confirm = (void (*)(uint32_t))(uintptr_t)stock_sw[17];
    g_stock_sw_orig_screen  = (uint32_t (*)(void))(uintptr_t)stock_sw[19];

    ((uint32_t *)g_merged_sw_page)[21] = A7IV_AF_STOCK_SW_ROWS;
    g_merged_sw_page[11] = (uint64_t)(uintptr_t)g_merged_sw_rows;
    g_merged_sw_page[14] = (uint64_t)(uintptr_t)af_sw_avail;
    g_merged_sw_page[17] = (uint64_t)(uintptr_t)af_sw_confirm;
    g_merged_sw_page[19] = (uint64_t)(uintptr_t)af_sw_screen;

    g_sw_merged_hooked = a7iv_rb_map_replace_ptr((unsigned char *)(base + A7IV_SONY_MAP_PAGES_VA),
                                                 A7IV_AF_STOCK_SW_RAW_PAGE,
                                                 (void *)g_merged_sw_page);
}

static void af_register_menus(uintptr_t base) {
    const uint64_t *page_tpl = (const uint64_t *)(base + A7IV_SONY_PAGE_TPL_VA);
    const uint64_t *row_tpl  = (const uint64_t *)(base + A7IV_SONY_ROW_TPL_XAVC_VA);
    const uint32_t *subj_tpl = (const uint32_t *)(base + A7IV_AF_STOCK_SUBJ_PAGE_VA);
    const uint64_t *sub_tpl  = (const uint64_t *)(base + AF_SUBMENU_TPL_VA);

    /* 1. Wrap stock Subject Detection (537/525) & Switch Subject Detection Setting (538/526) */
    af_wrap_stock_subject_detection(base);
    af_wrap_stock_switch_page(base);

    /* 2. Manage AF Models leaves (Import / Slot 1 / Slot 2 / Delete) */
    af_init_leaf_base(g_import_entry_obj, page_tpl, subj_tpl, A7IV_AF_STR_TITLE_IMPORT,
                      NULL, 0u,
                      (uint64_t)(uintptr_t)af_always_avail,
                      0ULL, 0ULL,
                      (uint64_t)(uintptr_t)af_import_entry_screen,
                      (uint64_t)(uintptr_t)af_restr_none);
    (void)a7iv_menu_register_leaf_7maps(base, A7IV_AF_PAGE_IMPORT_ENTRY, A7IV_AF_UI_IMPORT_ENTRY,
                                        g_import_entry_obj, NULL, 0u);

    af_init_import_rows(g_import_s1_row_objs, row_tpl,
                        A7IV_AF_ITEM_IMPORT_S1_BASE, A7IV_AF_STR_IMPORT_S1_ST);
    af_init_leaf_base(g_import_s1_page_obj, page_tpl, subj_tpl, A7IV_AF_STR_SLOT1,
                      g_import_s1_row_objs, 1u,
                      (uint64_t)(uintptr_t)af_always_avail,
                      (uint64_t)(uintptr_t)af_import_s1_get,
                      (uint64_t)(uintptr_t)af_import_s1_confirm,
                      (uint64_t)(uintptr_t)af_import_s1_screen,
                      (uint64_t)(uintptr_t)af_import_s1_restr);
    (void)a7iv_menu_register_leaf_7maps(base, A7IV_AF_PAGE_IMPORT_S1, A7IV_AF_UI_IMPORT_S1,
                                        g_import_s1_page_obj, g_import_s1_row_objs, AF_IMPORT_ROWS_MAX);

    af_init_import_rows(g_import_s2_row_objs, row_tpl,
                        A7IV_AF_ITEM_IMPORT_S2_BASE, A7IV_AF_STR_IMPORT_S2_ST);
    af_init_leaf_base(g_import_s2_page_obj, page_tpl, subj_tpl, A7IV_AF_STR_SLOT2,
                      g_import_s2_row_objs, 1u,
                      (uint64_t)(uintptr_t)af_always_avail,
                      (uint64_t)(uintptr_t)af_import_s2_get,
                      (uint64_t)(uintptr_t)af_import_s2_confirm,
                      (uint64_t)(uintptr_t)af_import_s2_screen,
                      (uint64_t)(uintptr_t)af_import_s2_restr);
    (void)a7iv_menu_register_leaf_7maps(base, A7IV_AF_PAGE_IMPORT_S2, A7IV_AF_UI_IMPORT_S2,
                                        g_import_s2_page_obj, g_import_s2_row_objs, AF_IMPORT_ROWS_MAX);

    a7iv_menu_init_row_clean(g_delete_row_objs[0], row_tpl,
                             A7IV_AF_ITEM_DELETE_BASE + 0u, A7IV_AF_STR_DELETE_STATUS,
                             0u, 0u, AF_RESTR_ENABLED, A7IV_ROW_CLEAR_ICONS_PRMID);
    a7iv_menu_init_row_clean(g_delete_row_objs[1], row_tpl,
                             A7IV_AF_ITEM_DELETE_BASE + 1u, A7IV_AF_STR_DELETE_ALL,
                             1u, 1u, AF_RESTR_ENABLED, A7IV_ROW_CLEAR_ICONS_PRMID);
    for (uint32_t k = 0u; k < A7IV_AF_MAX_MODELS; ++k) {
        a7iv_menu_init_row_clean(g_delete_row_objs[2u + k], row_tpl,
                                 A7IV_AF_ITEM_DELETE_BASE + 2u + k,
                                 A7IV_AF_STR_MODEL_BASE + k,
                                 2u + k, 1u, AF_RESTR_ENABLED,
                                 A7IV_ROW_CLEAR_ICONS_PRMID);
    }
    af_init_leaf_base(g_delete_page_obj, page_tpl, subj_tpl, A7IV_AF_STR_TITLE_DELETE,
                      g_delete_row_objs, 1u,
                      (uint64_t)(uintptr_t)af_delete_avail,
                      (uint64_t)(uintptr_t)af_delete_get,
                      (uint64_t)(uintptr_t)af_delete_confirm,
                      (uint64_t)(uintptr_t)af_screen_749,
                      (uint64_t)(uintptr_t)af_delete_restr);
    (void)a7iv_menu_register_leaf_7maps(base, A7IV_AF_PAGE_DELETE, A7IV_AF_UI_DELETE,
                                        g_delete_page_obj, g_delete_row_objs, AF_DELETE_ROWS_MAX);

    /* 3. Two Screen 727 submenus (Manage AF Models & Select Media) */
    af_init_sub727(g_manage_sub_obj, sub_tpl, A7IV_AF_STR_TITLE_MANAGE,
                   A7IV_AF_PAGE_IMPORT_ENTRY, g_import_entry_obj,
                   A7IV_AF_PAGE_DELETE, g_delete_page_obj);
    af_init_sub727(g_media_sub_obj, sub_tpl, A7IV_AF_STR_TITLE_MEDIA,
                   A7IV_AF_PAGE_IMPORT_S1, g_import_s1_page_obj,
                   A7IV_AF_PAGE_IMPORT_S2, g_import_s2_page_obj);

    a7iv_sony_insert_fn insert_submenu = (a7iv_sony_insert_fn)(base + AF_INSERT_SUBMENU_VA);
    a7iv_sony_insert_fn insert_cat     = (a7iv_sony_insert_fn)(base + AF_INSERT_CAT_VA);
    a7iv_sony_insert_fn insert_grp     = (a7iv_sony_insert_fn)(base + AF_INSERT_GRP_VA);
    a7iv_sony_insert_fn insert_raw_ui  = (a7iv_sony_insert_fn)(base + A7IV_SONY_INSERT_RAW_UI_VA);
    a7iv_sony_insert_fn insert_ui_raw  = (a7iv_sony_insert_fn)(base + A7IV_SONY_INSERT_UI_RAW_VA);

    uint64_t sub_pairs[4] = {
        A7IV_AF_PAGE_MANAGE,    (uint64_t)(uintptr_t)g_manage_sub_obj,
        A7IV_AF_PAGE_MEDIA_SUB, (uint64_t)(uintptr_t)g_media_sub_obj,
    };
    uint32_t sub_fwd[4] = {
        A7IV_AF_PAGE_MANAGE,    A7IV_AF_UI_MANAGE,
        A7IV_AF_PAGE_MEDIA_SUB, A7IV_AF_UI_MEDIA_SUB,
    };
    uint32_t sub_rev[4] = {
        A7IV_AF_UI_MANAGE,    A7IV_AF_PAGE_MANAGE,
        A7IV_AF_UI_MEDIA_SUB, A7IV_AF_PAGE_MEDIA_SUB,
    };
    insert_submenu((void *)(base + AF_MAP_SUBMENU_VA), sub_pairs, sub_pairs + 4);
    insert_raw_ui((void *)(base + A7IV_SONY_MAP_RAW_UI_VA), sub_fwd, sub_fwd + 4);
    insert_ui_raw((void *)(base + A7IV_SONY_MAP_UI_RAW_VA), sub_rev, sub_rev + 4);

    uint32_t cat_pairs[12] = {
        A7IV_AF_PAGE_MANAGE,       A7IV_AF_STOCK_SUBJ_CAT_ID,
        A7IV_AF_PAGE_IMPORT_ENTRY, A7IV_AF_STOCK_SUBJ_CAT_ID,
        A7IV_AF_PAGE_IMPORT_S1,    A7IV_AF_STOCK_SUBJ_CAT_ID,
        A7IV_AF_PAGE_IMPORT_S2,    A7IV_AF_STOCK_SUBJ_CAT_ID,
        A7IV_AF_PAGE_MEDIA_SUB,    A7IV_AF_STOCK_SUBJ_CAT_ID,
        A7IV_AF_PAGE_DELETE,       A7IV_AF_STOCK_SUBJ_CAT_ID,
    };
    uint32_t grp_pairs[12] = {
        A7IV_AF_PAGE_MANAGE,       A7IV_AF_STOCK_SUBJ_GRP_ID,
        A7IV_AF_PAGE_IMPORT_ENTRY, A7IV_AF_STOCK_SUBJ_GRP_ID,
        A7IV_AF_PAGE_IMPORT_S1,    A7IV_AF_STOCK_SUBJ_GRP_ID,
        A7IV_AF_PAGE_IMPORT_S2,    A7IV_AF_STOCK_SUBJ_GRP_ID,
        A7IV_AF_PAGE_MEDIA_SUB,    A7IV_AF_STOCK_SUBJ_GRP_ID,
        A7IV_AF_PAGE_DELETE,       A7IV_AF_STOCK_SUBJ_GRP_ID,
    };
    insert_cat((void *)(base + A7IV_AF_MAP_CAT_VA), cat_pairs, cat_pairs + 12);
    insert_grp((void *)(base + A7IV_AF_MAP_GRP_VA), grp_pairs, grp_pairs + 12);
}

#pragma GCC visibility pop

__attribute__((visibility("default")))
int a7iv_plugin_init(uintptr_t appfw_base, void *bridge_ptr) {
    if (g_plugin_started) return 0;
    if (!appfw_base || !bridge_ptr) return -1;
    /* Ported for Stage 1C PH[28] integration: validate bridge->magic instead of xcsilent ext_state. */
    if (((const a7iv_raw_plugin_bridge_t *)bridge_ptr)->magic != A7IV_AP_RAW_BRIDGE_MAGIC) return -1;
    g_plugin_started = 1;

    g_appfw_base = appfw_base;
    g_bridge = (a7iv_raw_plugin_bridge_t *)bridge_ptr;

    af_register_menus(appfw_base);
    (void)af_install_got_string_hook(appfw_base, NULL);

    pthread_mutex_lock(&g_mu);
    af_install_relro_hooks_locked(appfw_base);
    af_cold_boot_restore_locked();
    pthread_mutex_unlock(&g_mu);

    /* Publish AF icon, 526 switch & power-off quiesce bridge callbacks and chain bridge->on_layout_clk. */
    g_prev_on_layout_clk = g_bridge->on_layout_clk;
    __atomic_thread_fence(__ATOMIC_RELEASE);
    g_bridge->on_power_off   = af_on_power_off;
    g_bridge->on_af_fn_icon  = af_on_af_fn_icon;
    g_bridge->on_af_osd_icon = af_on_af_osd_icon;
    g_bridge->on_af_sw_get   = af_on_af_sw_get;
    g_bridge->on_af_sw_set   = af_on_af_sw_set;
    g_bridge->on_layout_clk  = af_on_layout;
    __sync_synchronize();
    return 0;
}

#ifdef AF_PLUGIN_TEST
/* Test-only harness helpers (NEVER compiled into production build/tools/af_plugin/libaf.so) */
__attribute__((visibility("default")))
void af_test_configure(const char *store_dir, const char *tmp_dir, const char *sabin_dir,
                       const char *status_path, const char *slot1_dir, const char *slot2_dir,
                       uint64_t min_free_bytes,
                       af_mount_bind_fn mount_fn, af_umount_fn umount_fn, af_usleep_fn usleep_fn) {
    pthread_mutex_lock(&g_mu);
    g_plugin_started = 0;
    g_got_hooked = 0;
    g_merged_hooked = 0;
    g_sw_merged_hooked = 0;
    g_relro_hooked = 0;
    g_orig_set_str_id = NULL;
    g_prev_on_layout_clk = NULL;
    g_stock_subj_orig_avail = NULL;
    g_stock_subj_orig_get = NULL;
    g_stock_subj_orig_stage = NULL;
    g_stock_subj_orig_confirm = NULL;
    g_stock_sw_orig_confirm = NULL;
    g_stock_sw_orig_screen = NULL;
    g_touch_1373_orig = 0u;
    g_ckey_1373_orig = 0u;
    g_prmid1713_orig = 0u;
    g_scr212_enter_orig = 0u;
    g_fn12_enter_orig = 0u;
    g_fn_belt_enter_orig = 0u;
    g_fn_port_enter_orig = 0u;
    g_fn0001_enter_orig = 0u;
    g_fn0104_enter_orig = 0u;
    g_fn7273_enter_orig = 0u;
    g_self_writing = 0;
    g_ext_subj_write_pending = 0;
    g_active_custom_atomic = 0;
    g_pending_hw_override = 0xFFu;
    g_sw_batch_mask = 0u;
    g_switch_save_pending = 0;
    g_job_in_flight = 0;
    g_import_in_flight = 0;
    g_store_count = 0u;
    g_active_idx = -1;
    g_active_slot = A7IV_AFM_SLOT_NONE;
    g_mounted_slot = A7IV_AFM_SLOT_NONE;
    g_mounted_hdr_crc = 0u;
    g_mounted_filename[0] = '\0';
    g_mounted_name[0] = '\0';
    g_active_hdr_crc = 0u;
    g_active_filename[0] = '\0';
    g_active_name[0] = '\0';
    g_cached_lang = 0xFFFFFFFFu;
    g_reload_count = 0u;
    g_bind_count = 0u;
    g_worker_gen = 0u;
    g_last_err = 0;
    g_ui_tid_valid = 0;
    g_icons_dirty = 1;
    g_icon_neg_count = 0u;
    memset(g_icon_slots, 0, sizeof(g_icon_slots));
    memset(g_active_aux_pool, 0, sizeof(g_active_aux_pool));
    g_active_aux_cur = 0u;
    g_aux_attempt_crc = 0u;
    g_aux_attempt_synth = 0u;
    g_aux_attempted = 0u;
    memset(g_slot_scan, 0, sizeof(g_slot_scan));
    g_last_fsys_mask = 0u;
    if (store_dir)   snprintf(g_store_dir, sizeof(g_store_dir), "%s", store_dir);
    if (tmp_dir)     snprintf(g_tmp_dir, sizeof(g_tmp_dir), "%s", tmp_dir);
    if (sabin_dir)   snprintf(g_sabin_dir, sizeof(g_sabin_dir), "%s", sabin_dir);
    if (status_path) {
        snprintf(g_status_path, sizeof(g_status_path), "%s", status_path);
        snprintf(g_status_tmp, sizeof(g_status_tmp), "%.150s.tmp", status_path);
    }
    snprintf(g_slot_override[0], sizeof(g_slot_override[0]), "%s", slot1_dir ? slot1_dir : "");
    snprintf(g_slot_override[1], sizeof(g_slot_override[1]), "%s", slot2_dir ? slot2_dir : "");
    g_min_free_override = min_free_bytes;
    if (mount_fn)  g_mount_bind_fn = mount_fn;
    if (umount_fn) g_umount_fn = umount_fn;
    if (usleep_fn) g_usleep_fn = usleep_fn;
    pthread_mutex_unlock(&g_mu);
}

__attribute__((visibility("default")))
void af_test_wait_idle(void) {
    pthread_mutex_lock(&g_mu);
    while (g_has_pending_job || g_switch_save_pending || g_job_in_flight || g_import_in_flight) {
        pthread_cond_wait(&g_cv, &g_mu);
    }
    pthread_mutex_unlock(&g_mu);
}

__attribute__((visibility("default")))
void af_test_get_pages(uint64_t **merged_subj, uint64_t **import_entry, uint64_t **s1, uint64_t **s2,
                       uint64_t **del_p, uint64_t **mgr_sub, uint64_t **med_sub) {
    if (merged_subj)  *merged_subj  = g_merged_subj_page;
    if (import_entry) *import_entry = g_import_entry_obj;
    if (s1)           *s1           = g_import_s1_page_obj;
    if (s2)           *s2           = g_import_s2_page_obj;
    if (del_p)        *del_p        = g_delete_page_obj;
    if (mgr_sub)      *mgr_sub      = g_manage_sub_obj;
    if (med_sub)      *med_sub      = g_media_sub_obj;
}

__attribute__((visibility("default")))
uint64_t *af_test_get_merged_rows(void) {
    return &g_merged_subj_rows[0][0];
}

__attribute__((visibility("default")))
uint64_t *af_test_get_sw_page(void) {
    return g_merged_sw_page;
}

__attribute__((visibility("default")))
uint64_t *af_test_get_sw_rows(void) {
    return &g_merged_sw_rows[0][0];
}

__attribute__((visibility("default")))
void af_test_shutdown(void) {
    pthread_mutex_lock(&g_mu);
    int running = g_worker_started;
    g_worker_stop = 1;
    pthread_cond_broadcast(&g_cv);
    pthread_mutex_unlock(&g_mu);
    if (running) {
        pthread_join(g_worker_tid, NULL);
        g_worker_started = 0;
    }
}
#endif /* AF_PLUGIN_TEST */
