/*
 * raw_thumb_ap.c — Freestanding AArch64 Post-REC RAW Video Thumbnail Generator (Stage 1C)
 *
 * Lives in Stage 1C `PH[28]` RX (`0x09400000`) / `PH[29]` RW (`0x09440000`).
 * Zero `.data`, zero GOT, zero ABS64, zero LSE, zero RCPC, zero FP/SIMD,
 * strict `x29` frame-pointer chain (`COMPILE_FLAGS_NOINL_OUT`).
 *
 * Flow:
 *   1. Hooks Mainline `PH[26]` `cdng_on_clip_finished_hook(state, exif, final_err)`.
 *      Fast-filters invalid/0-frame/ENODEV/quiescing clips, snapshots 512 B
 *      `cdng_ap_state_t` + optional 208 B `cdng_exif_meta_t` into a compact pending
 *      job, lazily spawns (once) and wakes a 0 Hz futex background worker (`nice +10`,
 *      CPUs 0..2, NEVER blocks `cdng_rec_worker_thread` or touches RT CPU 3).
 *   2. Background worker checks `!quiescing` & `!ap_cdng_is_recording()` &
 *      `cdng_rec_state_val <= 1u` (skipping cleanly on rapid re-REC!), sets USB-SSD
 *      `recording_busy` when active on Slot 1 / USB-SSD, stride-reads up to 427
 *      evenly-spaced 2-row Bayer strips of Frame 0 from `.SRAW` (RDC6) or `.DNG`
 *      (12-bit/16-bit) via PrFILE2 into `/tmp_wbshd/raw_thumb_in.bin` (`256 B` `MRT1`
 *      header + strips).
 *   3. Sends `800 B` `MED1` opcode `ME_DBL_OP_RAW_THUMB (4)` RPC over
 *      `/tmp_wbshd/me_dbl.sock` to `me_dbl_daemon` -> `/tmp_wbshd/raw_thumb_out.jpg`.
 *   4. Atomically writes JPEG to `X:/DCIM/<xxxMSDCF>/DSC0xxxx.JPG` (creating
 *      `X:/DCIM/100MSDCF` + calling `DcfNamer::UpdateFolderTable` on empty cards),
 *      registers a `0x620 B` STILL `sidb::recordInfo` (`IssueUniqueId -> Update ->
 *      Flush -> Select`), updates `DcfNamer` bitmap under `normalLock`, and
 *      unconditionally cleans up `/tmp_wbshd/raw_thumb_in.bin`,
 *      `/tmp_wbshd/raw_thumb_out.jpg`, `recording_busy`, and `worker_busy`.
 */
#if defined(__clang__) && defined(__aarch64__)
#pragma clang attribute push (__attribute__((target("no-neon,no-fp-armv8,no-sha2,no-aes,no-lse"))), apply_to = function)
#endif

#include "me_dbl_proto.h"
#include "stage1c_util.h"
#include "usb_ssd_proto.h"
#include <stddef.h>
#include <stdint.h>

/* =========================================================================
 * 1. External Bindings (resolved via build_stage1c.py linker script; zero GOT)
 * ========================================================================= */
#pragma GCC visibility push(hidden)

extern void    *me_plt_dlsym(void *handle, const char *symbol);                      /* 0x017166a0 */
extern int32_t  me_plt_fsys_open(const char *path, void **out_handle, uint32_t mode);/* 0x01716260 */
extern int32_t  me_plt_fsys_read(void *handle, void *buf, uint32_t len);             /* 0x01715ae0 */
extern int32_t  me_plt_fsys_write(void *handle, const void *buf, uint32_t len);      /* 0x01715930 */
extern int32_t  me_plt_fsys_seek(void *handle, int64_t off, int32_t whence, uint64_t *pos); /* 0x017162d0 */
extern int32_t  me_plt_fsys_close(void *handle);                                     /* 0x01717a60 */
extern int32_t  me_plt_fsys_remove(const char *path);                                /* 0x01715810 */
extern int32_t  me_plt_fsys_rename(const char *old_path, const char *new_name_only); /* 0x017178b0 */
extern int32_t  me_plt_fsys_find_first(const char *pattern, uint8_t attr_mask, void *find_info); /* 0x01715400 */
extern int32_t  me_plt_fsys_find_next(void *find_info);                              /* 0x01717530 */
extern int32_t  me_plt_fsys_rmdir(const char *path);                                 /* 0x017168b0 */
extern int      me_plt_sidb_select(uint32_t media_id, uint32_t uid, void *rec, int flag); /* 0x01716bf0 */
extern int      me_plt_sidb_get_media_id(uint32_t uid, uint32_t *out_media_id);      /* 0x01717560 */
extern int32_t  me_plt_mpr_delete(uint32_t a0, uint32_t a1, const void *clist,
                                  uint8_t *cancel_flag, uint32_t delete_target);     /* 0x01715210 */
extern uint64_t rt_stock_delete_wait(void *wait_obj);                                /* 0x035e9bd4 */

extern int              ap_cdng_is_recording(void);      /* Mainline PH[26] */
extern volatile uint32_t cdng_rec_active;                /* Mainline PH[27] BSS (1 strictly during live REC loop) */
extern volatile uint32_t cdng_rec_state_val;             /* Mainline PH[27] BSS (0=IDLE,1=ARMED,2=REC,3=STOP,4=ERR) */
extern volatile uint32_t cdng_rec_thread_alive;          /* Mainline PH[27] BSS (1 from cdng_rec_start_thread through clip finish) */
extern int              usb_ap_is_stock_movie_recording(void); /* Stage 1C usb_ssd_ap.c (g_rec_busy_local != 0) */

#pragma GCC visibility pop

/* =========================================================================
 * 2. Constants, Syscalls, Verified Offsets & Pure-C Helpers
 * ========================================================================= */
#define RT_NR_OPENAT             56L
#define RT_NR_CLOSE              57L
#define RT_NR_READ               63L
#define RT_NR_WRITE              64L
#define RT_NR_FSTAT              80L
#define RT_NR_FUTEX              98L
#define RT_NR_SCHED_SETAFFINITY 122L
#define RT_NR_SETPRIORITY       140L
#define RT_NR_SOCKET            198L
#define RT_NR_CONNECT           203L
#define RT_NR_SETSOCKOPT        208L
#define RT_NR_MUNMAP            215L
#define RT_NR_MMAP              222L

#define RT_AT_FDCWD            (-100L)
#define RT_O_RDONLY              0L
#define RT_O_WRONLY              1L
#define RT_O_RDWR                2L
#define RT_O_CREAT               0100L
#define RT_O_TRUNC               01000L
#define RT_O_CLOEXEC             02000000L

#define RT_PROT_RW               3L
#define RT_MAP_SHARED            0x01L
#define RT_MAP_PRIV_ANON         0x22L

#define RT_FUTEX_WAIT_PRIVATE    128L
#define RT_FUTEX_WAKE_PRIVATE    129L

#define RT_AF_UNIX               1L
#define RT_SOCK_STREAM           1L
#define RT_SOCK_CLOEXEC          02000000L
#define RT_SOL_SOCKET            1L
#define RT_SO_RCVTIMEO           20L
#define RT_SO_SNDTIMEO           21L

#define RT_FSYS_O_RDONLY         0x01u
#define RT_FSYS_O_WCREAT         0x0Eu /* WRONLY | CREAT | TRUNC */
#define RT_FSYS_SEEK_SET         0

#define RT_MEDIA_SLOT1           0x1000u
#define RT_MEDIA_SLOT2           0x1010u

#define RT_CDNG_STATE_MAGIC      0x54534443u /* "CDST" */
#define RT_CDNG_ENODEV           (-19)
#define RT_SRAW_HDR_BYTES        4096u
#define RT_SRAW_FRM3_BYTES       64u
#define RT_SRAW_FRM3_MAGIC       0x334D5246u /* "FRM3" */
#define RT_SRAW_ACRP_MAGIC       0x50524341u /* "ACRP" */
#define RT_DNG_HDR_BYTES         4096u
#define RT_MAX_SAMPLED_ROWS      427u
#define RT_MAX_STRIP_BYTES       131072u
#define RT_MIN_JPG_BYTES         512u
#define RT_IO_STATIC_BYTES       4096u
#define RT_IO_MMAP_BYTES         65536u
#define RT_SIDB_REC_BYTES        0x620u

/* Verified PrFILE2 Fsys_FindFirst/FindNext contract (libInfraFsys.so 0x371d4..0x37510) */
#define RT_FSYS_FIND_INFO_BYTES  0xc28u
#define RT_FSYS_FIND_ATTR_ALL    0x80u
#define RT_FSYS_ATTR_DIR         0x10u
#define RT_JPG_HDR_SCAN_BYTES    2048u
#define RT_DEL_STASH_MAX         512u
#define RT_DEL_Q_MMAP_CAP        512u
#define RT_DEL_Q_STATIC_CAP      8u
#define RT_DEL_ABORT_CHECK_MASK  15u
#define RT_DEL_MAX_RETRIES       3u
#define RT_RESUME_WAIT_TICKS     40u /* 40 * 250 ms = 10 s bounded post-resume USB-SSD mount wait */

/* Verified libmpr.so offsets (matching me_dbl_ap.c & disassembly) */
#define RT_LIBMPR_SWF_OFF        0x0037b430ULL
#define RT_LIBMPR_SETFN_OFF      0x001247b8ULL
#define RT_LIBMPR_SETFN_PROLOGUE 0xa9be7bfdu /* stp x29, x30, [sp, #-0x20]! */
#define RT_LIBMPR_DCF_TBL_OFF    0x00398520ULL
#define RT_LIBMPR_DCF_LOCK_OFF   0x003adb10ULL
#define RT_DCF_SLOT_STRIDE       0x5570u
#define RT_DCF_FOLDER_STRIDE     0x04e6u
#define RT_DCF_FINFO_OFF         0x00f0u
#define RT_DCF_FINFO_STRIDE      0x0018u

/* Internal status / error codes (for diagnostics & Unicorn verification) */
#define RT_OK                    0
#define RT_ERR_SKIP_REREC       (-100)
#define RT_ERR_QUIESCING        (-101)
#define RT_ERR_SRC_OPEN         (-102)
#define RT_ERR_SRAW_HDR         (-103)
#define RT_ERR_DNG_HDR          (-104)
#define RT_ERR_STAGE_IN         (-105)
#define RT_ERR_RPC              (-106)
#define RT_ERR_DCF_ALLOC        (-107)
#define RT_ERR_FSYS_WRITE       (-108)
#define RT_ERR_SIDB             (-109)
#define RT_ERR_DEL_IDENTITY     (-110)
#define RT_ERR_DEL_SUBDIR       (-111)
#define RT_ERR_DEL_FSYS         (-112)
#define RT_ERR_DEL_ABORTED      (-113)

/* Compiler-verified `cdng_ap_state_t` (512 B) field offsets (#1245) */
#define RT_ST_OFF_MAGIC          0x000u
#define RT_ST_OFF_BIT_SHIFT      0x012u
#define RT_ST_OFF_TARGET_SLOT    0x013u
#define RT_ST_OFF_OUT_W          0x014u
#define RT_ST_OFF_OUT_H          0x016u
#define RT_ST_OFF_FPS_NUM        0x018u
#define RT_ST_OFF_FPS_DEN        0x01cu
#define RT_ST_OFF_CLIP_INDEX     0x020u
#define RT_ST_OFF_FRAMES_WRITTEN 0x024u
#define RT_ST_OFF_FRAMES_DROPPED 0x028u
#define RT_ST_OFF_CLIP_DIR       0x05cu
#define RT_ST_OFF_LAST_CANVAS_W  0x0fcu
#define RT_ST_OFF_LAST_CANVAS_H  0x0feu
#define RT_ST_OFF_REC_ELAPSED_MS 0x108u
#define RT_ST_OFF_SESSION_COMP   0x150u
#define RT_ST_OFF_SESSION_RES_ID 0x151u

/* Compiler-verified `cdng_exif_meta_t` (208 B) field offsets (#1245) */
#define RT_EX_OFF_RTC_YEAR       0x008u
#define RT_EX_OFF_RTC_MONTH      0x00au
#define RT_EX_OFF_RTC_DAY        0x00bu
#define RT_EX_OFF_RTC_HOUR       0x00cu
#define RT_EX_OFF_RTC_MINUTE     0x00du
#define RT_EX_OFF_RTC_SECOND     0x00eu
#define RT_EX_OFF_RTC_VALID      0x00fu
#define RT_EX_OFF_RTC_TZ_MIN     0x010u
#define RT_EX_OFF_FNO_X100       0x012u
#define RT_EX_OFF_FL_35MM        0x016u
#define RT_EX_OFF_EXP_NUM        0x018u
#define RT_EX_OFF_EXP_DEN        0x01cu
#define RT_EX_OFF_ISO            0x020u
#define RT_EX_OFF_EV_BIAS_X10    0x024u
#define RT_EX_OFF_EV_VALID       0x026u
#define RT_EX_OFF_EXP_PROGRAM    0x027u
#define RT_EX_OFF_WB_MODE        0x02cu
#define RT_EX_OFF_WB_VALID       0x02du
#define RT_EX_OFF_LENS_ATTACHED  0x02eu
#define RT_EX_OFF_WB_KELVIN      0x030u
#define RT_EX_OFF_FL_NUM         0x034u
#define RT_EX_OFF_FL_DEN         0x038u
#define RT_EX_OFF_LENS_MODEL     0x074u
#define RT_EX_OFF_WB_AB          0x0ccu
#define RT_EX_OFF_WB_GM          0x0cdu

static inline long rt_sys1(long nr, long a0) {
    register long x8 __asm__("x8") = nr;
    register long x0 __asm__("x0") = a0;
    __asm__ volatile("svc #0" : "+r"(x0) : "r"(x8) : "memory");
    return x0;
}

static inline long rt_sys3(long nr, long a0, long a1, long a2) {
    register long x8 __asm__("x8") = nr;
    register long x0 __asm__("x0") = a0;
    register long x1 __asm__("x1") = a1;
    register long x2 __asm__("x2") = a2;
    __asm__ volatile("svc #0" : "+r"(x0) : "r"(x8), "r"(x1), "r"(x2) : "memory");
    return x0;
}

static inline long rt_sys4(long nr, long a0, long a1, long a2, long a3) {
    register long x8 __asm__("x8") = nr;
    register long x0 __asm__("x0") = a0;
    register long x1 __asm__("x1") = a1;
    register long x2 __asm__("x2") = a2;
    register long x3 __asm__("x3") = a3;
    __asm__ volatile("svc #0" : "+r"(x0) : "r"(x8), "r"(x1), "r"(x2), "r"(x3) : "memory");
    return x0;
}

static inline long rt_sys5(long nr, long a0, long a1, long a2, long a3, long a4) {
    register long x8 __asm__("x8") = nr;
    register long x0 __asm__("x0") = a0;
    register long x1 __asm__("x1") = a1;
    register long x2 __asm__("x2") = a2;
    register long x3 __asm__("x3") = a3;
    register long x4 __asm__("x4") = a4;
    __asm__ volatile("svc #0" : "+r"(x0) : "r"(x8), "r"(x1), "r"(x2), "r"(x3), "r"(x4) : "memory");
    return x0;
}

static inline long rt_sys6(long nr, long a0, long a1, long a2, long a3, long a4, long a5) {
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

/* Strict-align safe little-endian helpers */
static uint16_t rt_rd16(const uint8_t *p) {
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t rt_rd32(const uint8_t *p) {
    return (uint32_t)p[0]
         | ((uint32_t)p[1] << 8)
         | ((uint32_t)p[2] << 16)
         | ((uint32_t)p[3] << 24);
}

static uint64_t rt_rd64(const uint8_t *p) {
    return (uint64_t)rt_rd32(p) | ((uint64_t)rt_rd32(p + 4u) << 32);
}

typedef char rt_assert_hdr_clip_uid_off[offsetof(me_dbl_raw_thumb_hdr_t, clip_uid) == 0xb8u ? 1 : -1];
typedef char rt_assert_hdr_raw_dir_off[offsetof(me_dbl_raw_thumb_hdr_t, raw_dir_rel) == 0xc0u ? 1 : -1];
typedef char rt_assert_hdr_dng_sig_off[offsetof(me_dbl_raw_thumb_hdr_t, dng_sig) == 0xe0u ? 1 : -1];
typedef char rt_assert_hdr_reserved_off[offsetof(me_dbl_raw_thumb_hdr_t, reserved) == 0xf8u ? 1 : -1];

static void rt_wr16(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
}

static void rt_wr32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static size_t rt_strlen(const char *s) {
    size_t n = 0u;
    if (!s) return 0u;
    while (s[n] != '\0') n++;
    return n;
}

static void rt_strlcpy(char *dst, const char *src, size_t cap) {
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

static void rt_put_dec_pad(char *dst, uint32_t v, size_t width) {
    for (size_t i = width; i > 0u; i--) {
        dst[i - 1u] = (char)('0' + (int)(v % 10u));
        v /= 10u;
    }
}

static size_t rt_put_u32_dec(char *dst, size_t cap, uint32_t v) {
    char tmp[12];
    size_t n = 0u;
    do {
        tmp[n++] = (char)('0' + (int)(v % 10u));
        v /= 10u;
    } while (v != 0u);
    size_t out = 0u;
    while (n > 0u && out + 1u < cap) {
        dst[out++] = tmp[--n];
    }
    if (cap > 0u) dst[out] = '\0';
    return out;
}

static int rt_is_digit(char c) {
    return (c >= '0' && c <= '9') ? 1 : 0;
}

static int rt_streq_ci(const char *a, const char *b) {
    if (!a || !b) return 0;
    while (*a != '\0' && *b != '\0') {
        char ca = *a++;
        char cb = *b++;
        if (ca >= 'a' && ca <= 'z') ca = (char)(ca - ('a' - 'A'));
        if (cb >= 'a' && cb <= 'z') cb = (char)(cb - ('a' - 'A'));
        if (ca != cb) return 0;
    }
    return (*a == '\0' && *b == '\0') ? 1 : 0;
}

/* Strict canonical check: exact 17-char "SONY_RAW/CDNG[0-9]{4}" with non-zero clip number. */
static int rt_is_valid_raw_dir_rel(const char *s, size_t len) {
    static const char k_pfx[13] = { 'S','O','N','Y','_','R','A','W','/','C','D','N','G' };
    if (!s || len != 17u) return 0;
    if (!s1c_memeq(s, k_pfx, 13u)) return 0;
    uint32_t num = 0u;
    for (size_t i = 13u; i < 17u; i++) {
        if (!rt_is_digit(s[i])) return 0;
        num = num * 10u + (uint32_t)(s[i] - '0');
    }
    return (num >= 1u && num <= 9999u) ? 1 : 0;
}

static int rt_extract_raw_dir_rel(const char *clip_dir, char out[32]) {
    s1c_memzero(out, 32u);
    if (!clip_dir || clip_dir[0] == '\0' || clip_dir[1] != ':' || clip_dir[2] != '/')
        return 0;
    const char *p = clip_dir + 3u;
    size_t len = rt_strlen(p);
    while (len > 0u && p[len - 1u] == '/') len--;
    if (!rt_is_valid_raw_dir_rel(p, len)) return 0;
    s1c_memcpy(out, p, 17u);
    out[17] = '\0';
    return 1;
}

static int rt_check_dt14_ranges(const char d[14]) {
    for (size_t i = 0u; i < 14u; i++) {
        if (!rt_is_digit(d[i])) return 0;
    }
    uint32_t yr = (uint32_t)(d[0] - '0') * 1000u + (uint32_t)(d[1] - '0') * 100u
                + (uint32_t)(d[2] - '0') * 10u   + (uint32_t)(d[3] - '0');
    uint32_t mo = (uint32_t)(d[4] - '0') * 10u   + (uint32_t)(d[5] - '0');
    uint32_t dy = (uint32_t)(d[6] - '0') * 10u   + (uint32_t)(d[7] - '0');
    uint32_t hr = (uint32_t)(d[8] - '0') * 10u   + (uint32_t)(d[9] - '0');
    uint32_t mi = (uint32_t)(d[10] - '0') * 10u  + (uint32_t)(d[11] - '0');
    uint32_t sc = (uint32_t)(d[12] - '0') * 10u  + (uint32_t)(d[13] - '0');
    if (yr < 2000u || yr > 2099u) return 0;
    if (mo < 1u || mo > 12u) return 0;
    if (dy < 1u || dy > 31u) return 0;
    if (hr > 23u || mi > 59u || sc > 59u) return 0;
    return 1;
}

/* Parse TIFF/EXIF "YYYY:MM:DD HH:MM:SS" (19 chars) into compact "YYYYMMDDHHMMSS". */
static int rt_parse_dng_datetime_14(const char *dt19, char out14[16]) {
    if (!dt19) return 0;
    if (dt19[4] != ':' || dt19[7] != ':' || dt19[10] != ' ' ||
        dt19[13] != ':' || dt19[16] != ':') {
        return 0;
    }
    char d[14];
    d[0] = dt19[0];  d[1] = dt19[1];  d[2] = dt19[2];  d[3] = dt19[3];
    d[4] = dt19[5];  d[5] = dt19[6];  d[6] = dt19[8];  d[7] = dt19[9];
    d[8] = dt19[11]; d[9] = dt19[12]; d[10] = dt19[14]; d[11] = dt19[15];
    d[12] = dt19[17]; d[13] = dt19[18];
    if (!rt_check_dt14_ranges(d)) return 0;
    s1c_memcpy(out14, d, 14u);
    out14[14] = '\0';
    return 1;
}

static int rt_parse_hex64_lower(const char *hex, size_t len, uint64_t *out_uid) {
    if (!hex || len != 16u || !out_uid) return 0;
    uint64_t v = 0ULL;
    for (size_t i = 0u; i < 16u; i++) {
        char c = hex[i];
        uint32_t d;
        if (c >= '0' && c <= '9')      d = (uint32_t)(c - '0');
        else if (c >= 'a' && c <= 'f') d = 10u + (uint32_t)(c - 'a');
        else return 0;
        v = (v << 4) | (uint64_t)d;
    }
    if (v == 0ULL) return 0;
    *out_uid = v;
    return 1;
}

static int rt_parse_dng_sig(const char *sig, size_t len, char out_sig[28]) {
    if (!sig || len < 16u || len > 23u || !out_sig) return 0;
    if (!rt_check_dt14_ranges(sig)) return 0;
    if (sig[14] != '_') return 0;
    uint32_t frames = 0u;
    for (size_t i = 15u; i < len; i++) {
        if (!rt_is_digit(sig[i])) return 0;
        if (frames <= 100000000u) {
            frames = frames * 10u + (uint32_t)(sig[i] - '0');
        }
    }
    if (frames == 0u) return 0;
    s1c_memcpy(out_sig, sig, len);
    out_sig[len] = '\0';
    return 1;
}

static void rt_join_path(const char *dir, const char *base, char *out, size_t cap) {
    size_t dl = rt_strlen(dir);
    size_t bl = rt_strlen(base);
    if (dl + bl + 1u > cap) {
        if (cap > 0u) out[0] = '\0';
        return;
    }
    s1c_memcpy(out, dir, dl);
    s1c_memcpy(out + dl, base, bl + 1u);
}

static int rt_write_all_fd(long fd, const uint8_t *buf, size_t len) {
    size_t off = 0u;
    while (off < len) {
        long w = rt_sys3(RT_NR_WRITE, fd, (long)(buf + off), (long)(len - off));
        if (w == -4L) continue; /* EINTR */
        if (w <= 0L) return 0;
        off += (size_t)w;
    }
    return 1;
}

static int rt_fsys_read_exact(void *fh, uint8_t *buf, uint32_t len) {
    uint32_t off = 0u;
    while (off < len) {
        int32_t r = me_plt_fsys_read(fh, buf + off, len - off);
        if (r <= 0) return 0;
        off += (uint32_t)r;
    }
    return 1;
}

static int rt_fsys_exists(const char *path) {
    void *h = NULL;
    if (me_plt_fsys_open(path, &h, RT_FSYS_O_RDONLY) == 0 && h) {
        (void)me_plt_fsys_close(h);
        return 1;
    }
    return 0;
}

/* =========================================================================
 * 3. Dynamic libmpr / libc APIs & Static State (PH[29] .bss only)
 * ========================================================================= */
/* Exact 12-byte DefStruct::LocalTime matching libmpr::time::GetLTM @ 0x2cb774
 * and sidb::recordInfo + 0x00c */
typedef struct __attribute__((packed, aligned(2))) {
    int16_t  tz_min;   /* +0x00 */
    uint16_t year;     /* +0x02 */
    uint8_t  month;    /* +0x04 */
    uint8_t  day;      /* +0x05 */
    uint8_t  hour;     /* +0x06 */
    uint8_t  minute;   /* +0x07 */
    uint8_t  second;   /* +0x08 */
    uint8_t  pad;      /* +0x09 */
    uint16_t msec;     /* +0x0a */
} rt_local_time_t;

typedef char rt_assert_ltm_size[sizeof(rt_local_time_t) == 12u ? 1 : -1];

/* Minimal ABI-exact libstdc++ __cxx11::basic_string<char> SSO object for
 * DcfNamer::UpdateFolderTable @ 0x124370 (which loads `const char *p = *(const char **)x2`
 * and copies 8 bytes into the folder table entry). */
typedef struct {
    const char *ptr;
    uint64_t    len;
    char        buf[16];
} rt_cxx11_sso_str_t;

typedef char rt_assert_sso_size[sizeof(rt_cxx11_sso_str_t) == 32u ? 1 : -1];

typedef int  (*rt_pthread_create_fn)(uint64_t *tid, const void *attr, void *(*fn)(void *), void *arg);
typedef int  (*rt_pthread_detach_fn)(uint64_t tid);
typedef void (*rt_sidb_rec_clear_fn)(void *rec);
typedef int  (*rt_sidb_issue_uid_fn)(uint32_t media_id, uint32_t *out_uid, int flag);
typedef int  (*rt_sidb_update_fn)(uint32_t target_uid, const void *rec, int flag2, int flag3);
typedef int  (*rt_sidb_flush_fn)(uint32_t media_id);
typedef int32_t (*rt_fsys_flush_fn)(void *handle);
typedef int32_t (*rt_fsys_mkdir_fn)(const char *path);
typedef int  (*rt_get_ltm_fn)(rt_local_time_t *out_ltm);
typedef void (*rt_mpr_lock_fn)(void *lock_obj);
typedef uint32_t (*rt_msidconv_get_slot_fn)(void *msidconv_obj, uint32_t media_id);
typedef void (*rt_dcf_update_folder_fn)(uint32_t slot_idx, uint16_t folder_no,
                                        const rt_cxx11_sso_str_t *dir_name,
                                        uint32_t sel_inh, uint32_t create_inh);
typedef int      (*rt_clist_size_fn)(const void *clist, uint32_t *out_size);
typedef int      (*rt_clist_get_fn)(const void *clist, uint32_t idx, void **out_set, uint32_t *out_item_idx);
typedef uint32_t (*rt_sidb_set_size_fn)(const void *set_ptr);
typedef uint32_t (*rt_sidb_set_at_fn)(const void *set_ptr, uint32_t idx);
typedef int32_t  (*rt_fsys_find_close_fn)(void *find_info);

/* Confirmed linked-delete work item (64 bytes, worker queue element) */
typedef struct {
    char     drv;            /* 'B' or 'C' (strictly from deleted jpg_path[0]) */
    uint8_t  slot;           /* 0 or 1 (resolved via s1c_slot_drive) */
    uint8_t  kind;           /* 'S' (.SRAW) or 'D' (.DNG) */
    uint8_t  usb_was_online; /* [H1] 1 if USB-SSD was online for slot at pre-delete */
    uint8_t  retries;        /* [H9] bounded retry count on RT_ERR_DEL_ABORTED */
    uint8_t  pad1[3];
    uint64_t clip_uid;       /* kind == 'S': 64-bit SRAW header +364 clip_uid */
    char     rel_dir[20];    /* "SONY_RAW/CDNGxxxx\0" */
    char     dng_sig[28];    /* "YYYYMMDDHHMMSS_frames\0" */
} rt_del_item_t;

typedef char rt_assert_del_item_size[sizeof(rt_del_item_t) == 64u ? 1 : -1];

/* Transient pre-delete stash entry (256 bytes, lives in MAP_PRIVATE|MAP_ANONYMOUS mmap) */
typedef struct {
    char          jpg_path[192];
    rt_del_item_t item;
} rt_del_stash_ent_t;

typedef char rt_assert_del_stash_ent_size[sizeof(rt_del_stash_ent_t) == 256u ? 1 : -1];

typedef struct {
    uint8_t  bit_shift;
    uint8_t  target_slot;
    uint8_t  session_compress;
    uint8_t  session_res_id;
    uint16_t out_w;
    uint16_t out_h;
    uint16_t last_canvas_w;
    uint16_t last_canvas_h;
    uint32_t fps_num;
    uint32_t fps_den;
    uint32_t clip_index;
    uint32_t frames_written;
    uint32_t frames_dropped;
    uint32_t rec_elapsed_ms;
    char     clip_dir[96];

    /* Optional EXIF snapshot from cdng_exif_meta_t (208 B) */
    uint8_t  has_exif;
    uint8_t  rtc_valid;
    uint8_t  rtc_month;
    uint8_t  rtc_day;
    uint8_t  rtc_hour;
    uint8_t  rtc_minute;
    uint8_t  rtc_second;
    uint8_t  ev_bias_valid;
    uint16_t rtc_year;
    int16_t  rtc_tz_total_min;
    uint16_t fno_x100;
    uint16_t fl_35mm;
    int16_t  ev_bias_x10;
    uint8_t  exp_program;
    uint8_t  wb_mode;
    uint8_t  wb_valid;
    uint8_t  lens_attached;
    int8_t   wb_ab;
    int8_t   wb_gm;
    uint32_t exp_time_num;
    uint32_t exp_time_den;
    uint32_t iso;
    uint32_t wb_kelvin;
    uint32_t fl_num;
    uint32_t fl_den;
    char     lens_model[64];
} raw_thumb_job_t;

typedef struct {
    volatile uint32_t quiescing;
    volatile uint32_t worker_busy;
    volatile uint32_t worker_started;
    volatile uint32_t wake_seq;
    volatile uint32_t job_lock;
    volatile uint32_t has_pending;
    volatile uint32_t pending_seq;
    volatile uint32_t rpc_seq;

    raw_thumb_job_t   pending;
    raw_thumb_job_t   active_job;

    /* Resolved dynamic symbols */
    volatile uint32_t       apis_resolved;
    rt_sidb_rec_clear_fn    fn_sidb_rec_clear;
    rt_sidb_issue_uid_fn    fn_sidb_issue_uid;
    rt_sidb_update_fn       fn_sidb_update;
    rt_sidb_flush_fn        fn_sidb_flush;
    rt_fsys_flush_fn        fn_fsys_flush;
    rt_fsys_mkdir_fn        fn_fsys_mkdir;
    rt_get_ltm_fn           fn_get_ltm;
    rt_mpr_lock_fn          fn_mpr_lock;
    rt_mpr_lock_fn          fn_mpr_unlock;
    rt_msidconv_get_slot_fn fn_get_slot_id;
    rt_dcf_update_folder_fn fn_dcf_update_folder;
    rt_clist_size_fn        fn_clist_size;
    rt_clist_get_fn         fn_clist_get;
    rt_sidb_set_size_fn     fn_sidb_set_size;
    rt_sidb_set_at_fn       fn_sidb_set_at;
    rt_fsys_find_close_fn   fn_fsys_find_close;
    void                   *obj_msidconv;
    uintptr_t               libmpr_base;

    /* USB-SSD shared state mmap for recording_busy (+0xbc) */
    volatile uint8_t *usb_busy_map;
    volatile uint32_t usb_busy_held;
    volatile uint32_t post_resume_wait;      /* [M6] 1 after Warm Suspend until USB-SSD mounts or timeout */
    volatile uint32_t resume_deadline_ticks; /* [M6] bounded 250 ms retry budget */

    /* Transient pre-delete stash (UI delete thread only: 0x03626020 -> 0x03626030) */
    rt_del_stash_ent_t *del_stash_buf;
    uint32_t            del_stash_cap;
    uint32_t            del_stash_cnt;
    uint32_t            del_stash_is_mmap;

    /* Confirmed linked-delete worker FIFO (protected by job_lock) */
    rt_del_item_t      *del_q_buf;
    uint32_t            del_q_cap;
    uint32_t            del_q_head;
    uint32_t            del_q_tail;
    volatile uint32_t   del_q_count;
    uint32_t            del_q_is_mmap;
    rt_del_item_t       del_q_static[RT_DEL_Q_STATIC_CAP];
    rt_del_item_t       del_active;

    /* Diagnostics (for Unicorn verification & telemetry) */
    volatile int32_t  last_error;
    volatile uint32_t hook_calls;
    volatile uint32_t filtered_count;
    volatile uint32_t skip_rerec_count;
    volatile uint32_t success_count;
    volatile uint32_t last_uid;
    volatile uint32_t last_folder_no;
    volatile uint32_t last_file_num;
    volatile uint32_t dcf_update_count;
    volatile uint32_t empty_card_init_count;
    volatile uint32_t usb_busy_set_count;
    volatile uint32_t usb_busy_clear_count;
    volatile uint32_t del_pre_calls;
    volatile uint32_t del_stashed_total;
    volatile uint32_t del_confirmed_total;
    volatile uint32_t del_skipped_still_exists;
    volatile uint32_t del_folders_removed;
    volatile uint32_t del_files_removed;
    volatile uint32_t del_identity_rejects;
    volatile uint32_t del_aborted_count;
    volatile uint32_t del_subdir_rejects;

    /* Worker-only scratch buffers (~6.8 KiB total in PH[29] .bss) */
    me_dbl_raw_thumb_hdr_t rt_hdr;
    me_dbl_req_t           rpc_req;
    me_dbl_resp_t          rpc_resp;
    uint8_t                rec_out[RT_SIDB_REC_BYTES];
    uint8_t                rec_verify[RT_SIDB_REC_BYTES];
    uint8_t                io_buf[RT_IO_STATIC_BYTES];
} raw_thumb_state_t;

static raw_thumb_state_t g_rt;

static void rt_resolve_dyn_apis(void) {
    if (__atomic_load_n(&g_rt.apis_resolved, __ATOMIC_ACQUIRE))
        return;
    g_rt.fn_sidb_rec_clear    = (rt_sidb_rec_clear_fn)me_plt_dlsym(0, "_ZN4sidb10recordInfo5clearEv");
    g_rt.fn_sidb_issue_uid    = (rt_sidb_issue_uid_fn)me_plt_dlsym(0, "_ZN4sidb13IssueUniqueIdEjPjb");
    g_rt.fn_sidb_update       = (rt_sidb_update_fn)me_plt_dlsym(0, "_ZN4sidb6UpdateEjRKNS_10recordInfoEbb");
    g_rt.fn_sidb_flush        = (rt_sidb_flush_fn)me_plt_dlsym(0, "_ZN4sidb5FlushEj");
    g_rt.fn_fsys_flush        = (rt_fsys_flush_fn)me_plt_dlsym(0, "Fsys_Flush");
    g_rt.fn_fsys_mkdir        = (rt_fsys_mkdir_fn)me_plt_dlsym(0, "Fsys_Mkdir");
    g_rt.fn_get_ltm           = (rt_get_ltm_fn)me_plt_dlsym(0, "_ZN3mpr4time6GetLTMEPN9DefStruct9LocalTimeE");
    g_rt.fn_mpr_lock          = (rt_mpr_lock_fn)me_plt_dlsym(0, "_ZN3mpr6thread10normalLock4lockEv");
    g_rt.fn_mpr_unlock        = (rt_mpr_lock_fn)me_plt_dlsym(0, "_ZN3mpr6thread10normalLock6unlockEv");
    g_rt.fn_get_slot_id       = (rt_msidconv_get_slot_fn)me_plt_dlsym(0, "_ZN3mpr8msidconv9GetSlotIDEj");
    g_rt.obj_msidconv         = me_plt_dlsym(0, "_ZN3mpr10g_msidconvE");
    g_rt.fn_dcf_update_folder = (rt_dcf_update_folder_fn)me_plt_dlsym(
        0, "_ZN8DcfNamer17UpdateFolderTableEjtNSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEEEN3mpr15DcfDirSelectInhENS6_15DcfDirCreateInhE");
    g_rt.fn_clist_size        = (rt_clist_size_fn)me_plt_dlsym(0, "_ZNK3mpr12ContentsList4SizeEPj");
    g_rt.fn_clist_get         = (rt_clist_get_fn)me_plt_dlsym(0, "_ZNK3mpr12ContentsList3GetEjPPN4sidb3setEPj");
    g_rt.fn_sidb_set_size     = (rt_sidb_set_size_fn)me_plt_dlsym(0, "_ZNK4sidb3set4sizeEv");
    g_rt.fn_sidb_set_at       = (rt_sidb_set_at_fn)me_plt_dlsym(0, "_ZNK4sidb3set2atEj");
    g_rt.fn_fsys_find_close   = (rt_fsys_find_close_fn)me_plt_dlsym(0, "Fsys_FindClose");
    void *swf_sym = me_plt_dlsym(0, "_ZN3mpr28gp_evtStillWriteFinishedFuncE");
    if (swf_sym && (uintptr_t)swf_sym > RT_LIBMPR_SWF_OFF) {
        g_rt.libmpr_base = (uintptr_t)swf_sym - RT_LIBMPR_SWF_OFF;
    }
    __atomic_store_n(&g_rt.apis_resolved, 1u, __ATOMIC_RELEASE);
}

/* =========================================================================
 * 4. USB-SSD Slot Detection & recording_busy (+0xbc) Guard
 * ========================================================================= */
static int rt_usb_ssd_active_for_slot(uint8_t slot) {
    uint8_t hdr[24];
    int got = s1c_read_vfs_bounded(USB_SSD_STATE_PATH, hdr, sizeof(hdr) - 1u);
    if (got < (int)sizeof(hdr)) return 0;
    if (rt_rd32(hdr + 0u) != USB_SSD_STATE_MAGIC ||
        rt_rd32(hdr + 4u) != USB_SSD_STATE_VERSION) {
        return 0;
    }
    return (hdr[0x10u] != 0u && hdr[0x11u] == slot && hdr[0x14u] != 0u) ? 1 : 0;
}

/* [M6] Returns 1 iff slot is assigned to enabled USB-SSD that is NOT yet mounted post-resume. */
static int rt_usb_ssd_slot_waiting_mount(uint8_t slot, char expected_drv) {
    uint8_t hdr[24];
    int got = s1c_read_vfs_bounded(USB_SSD_STATE_PATH, hdr, sizeof(hdr) - 1u);
    if (got < (int)sizeof(hdr)) return 0;
    if (rt_rd32(hdr + 0u) != USB_SSD_STATE_MAGIC ||
        rt_rd32(hdr + 4u) != USB_SSD_STATE_VERSION) {
        return 0;
    }
    if (hdr[0x10u] == 0u || hdr[0x11u] != (slot & 1u)) {
        return 0; /* Not an enabled USB-SSD slot */
    }
    if (hdr[0x14u] == 0u) {
        return 1; /* USB-SSD enabled for this slot, media_online == 0 (still resuming/linking) */
    }
    char cur_drv = s1c_slot_drive(slot & 1u);
    if (expected_drv >= 'a' && expected_drv <= 'z') {
        expected_drv = (char)(expected_drv - ('a' - 'A'));
    }
    if (expected_drv >= 'A' && expected_drv <= 'Z') {
        return (cur_drv != expected_drv) ? 1 : 0;
    }
    return (cur_drv == '\0') ? 1 : 0;
}

__attribute__((visibility("default")))
int raw_thumb_is_usb_busy(void) {
    return (__atomic_load_n(&g_rt.usb_busy_held, __ATOMIC_ACQUIRE) != 0u) ? 1 : 0;
}

static void rt_usb_ssd_set_rec_busy(int busy) {
    if (busy) {
        if (__atomic_load_n(&g_rt.usb_busy_held, __ATOMIC_ACQUIRE)) return;
        if (!g_rt.usb_busy_map) {
            long sfd = rt_sys4(RT_NR_OPENAT, RT_AT_FDCWD, (long)USB_SSD_STATE_PATH,
                               RT_O_RDWR | RT_O_CLOEXEC, 0L);
            if (sfd < 0L) return;
            /* [H2] Guard against 0-byte tmpfs file before mmap() to prevent SIGBUS */
            uint8_t stbuf[128];
            if (rt_sys4(RT_NR_FSTAT, sfd, (long)stbuf, 0L, 0L) != 0L) {
                (void)rt_sys1(RT_NR_CLOSE, sfd);
                return;
            }
            int64_t fsz = 0;
            s1c_memcpy(&fsz, stbuf + 48u, sizeof(fsz));
            if (fsz < (int64_t)sizeof(usb_ssd_state_t)) {
                (void)rt_sys1(RT_NR_CLOSE, sfd);
                return;
            }
            long sva = rt_sys6(RT_NR_MMAP, 0L, 4096L, RT_PROT_RW, RT_MAP_SHARED, sfd, 0L);
            (void)rt_sys1(RT_NR_CLOSE, sfd);
            if ((uint64_t)sva >= (uint64_t)(-4095LL) || sva == 0L) return;
            const uint8_t *p = (const uint8_t *)(uintptr_t)sva;
            if (rt_rd32(p + 0u) != USB_SSD_STATE_MAGIC ||
                rt_rd32(p + 4u) != USB_SSD_STATE_VERSION) {
                (void)rt_sys3(RT_NR_MUNMAP, sva, 4096L, 0L);
                return;
            }
            g_rt.usb_busy_map = (volatile uint8_t *)(uintptr_t)sva;
        }
        /* [M5] Dekker store: publish usb_busy_held BEFORE setting recording_busy = 1 */
        __atomic_store_n(&g_rt.usb_busy_held, 1u, __ATOMIC_RELEASE);
        __asm__ volatile("dmb ish" ::: "memory");
        __atomic_store_n((volatile uint32_t *)(volatile void *)(g_rt.usb_busy_map + 0xbcu),
                         1u, __ATOMIC_RELEASE);
        __atomic_add_fetch(&g_rt.usb_busy_set_count, 1u, __ATOMIC_RELAXED);
    } else {
        if (g_rt.usb_busy_map) {
            if (__atomic_load_n(&g_rt.usb_busy_held, __ATOMIC_ACQUIRE)) {
                /* [M5] Dekker store: clear usb_busy_held BEFORE testing stock movie REC */
                __atomic_store_n(&g_rt.usb_busy_held, 0u, __ATOMIC_RELEASE);
                __asm__ volatile("dmb ish" ::: "memory");
                if (!ap_cdng_is_recording() &&
                    __atomic_load_n(&cdng_rec_active, __ATOMIC_ACQUIRE) == 0u &&
                    __atomic_load_n(&cdng_rec_thread_alive, __ATOMIC_ACQUIRE) == 0u &&
                    __atomic_load_n(&cdng_rec_state_val, __ATOMIC_ACQUIRE) <= 1u &&
                    !usb_ap_is_stock_movie_recording()) {
                    __atomic_store_n((volatile uint32_t *)(volatile void *)(g_rt.usb_busy_map + 0xbcu),
                                     0u, __ATOMIC_RELEASE);
                }
                __atomic_add_fetch(&g_rt.usb_busy_clear_count, 1u, __ATOMIC_RELAXED);
            }
            (void)rt_sys3(RT_NR_MUNMAP, (long)(uintptr_t)g_rt.usb_busy_map, 4096L, 0L);
            g_rt.usb_busy_map = NULL;
        } else {
            __atomic_store_n(&g_rt.usb_busy_held, 0u, __ATOMIC_RELEASE);
        }
    }
}

/* =========================================================================
 * 5. Transient 64 KiB Anon mmap I/O Buffer (0 B Permanent PH[29] Growth)
 * ========================================================================= */
static uint8_t *rt_io_buf_acquire(uint32_t *out_sz) {
    long p = rt_sys6(RT_NR_MMAP, 0L, (long)RT_IO_MMAP_BYTES,
                     RT_PROT_RW, RT_MAP_PRIV_ANON, -1L, 0L);
    if (p != 0L && (uint64_t)p < (uint64_t)(-4095LL)) {
        *out_sz = RT_IO_MMAP_BYTES;
        return (uint8_t *)(uintptr_t)p;
    }
    *out_sz = RT_IO_STATIC_BYTES;
    return g_rt.io_buf;
}

static void rt_io_buf_release(uint8_t *buf, uint32_t sz) {
    if (buf && buf != g_rt.io_buf) {
        (void)rt_sys3(RT_NR_MUNMAP, (long)(uintptr_t)buf, (long)sz, 0L);
    }
}

/* =========================================================================
 * 6. Minimal TIFF/IFD0 & .SRAW v3 Header Parsers + Stride-Read Stage Writer
 * ========================================================================= */
static int rt_should_abort_io(void) {
    if (__atomic_load_n(&g_rt.quiescing, __ATOMIC_ACQUIRE) != 0u) return 1;
    if (ap_cdng_is_recording() != 0) return 1;
    if (__atomic_load_n(&cdng_rec_active, __ATOMIC_ACQUIRE) != 0u) return 1;
    if (__atomic_load_n(&cdng_rec_thread_alive, __ATOMIC_ACQUIRE) != 0u) return 1;
    if (__atomic_load_n(&cdng_rec_state_val, __ATOMIC_ACQUIRE) > 1u) return 1;
    return 0;
}

static uint32_t rt_tiff_inline_u32(uint16_t type, const uint8_t *val4) {
    if (type == 3u) return (uint32_t)rt_rd16(val4); /* TIFF_SHORT */
    if (type == 4u) return rt_rd32(val4);           /* TIFF_LONG */
    return 0u;
}

typedef struct {
    uint16_t raw_fmt;
    uint16_t canvas_w;
    uint16_t canvas_h;
    uint16_t active_w;
    uint16_t active_h;
    uint16_t crop_x;
    uint16_t crop_y;
    uint16_t bit_shift;
    uint32_t tile_row_stride_bytes;
    uint64_t payload_off;
    uint16_t wb_kelvin;
    int8_t   wb_ab;
    int8_t   wb_gm;
    uint8_t  has_sraw_wb;
    uint64_t sraw_clip_uid;
    char     dng_dt14[16];
} rt_src_geom_t;

static int rt_parse_sraw_headers(void *fh, rt_src_geom_t *out) {
    s1c_memzero(out, sizeof(*out));
    uint8_t *hb = g_rt.io_buf;
    if (!rt_fsys_read_exact(fh, hb, RT_SRAW_HDR_BYTES))
        return 0;
    /* Validate "A7M4SRAW" */
    static const char k_magic[8] = { 'A','7','M','4','S','R','A','W' };
    if (!s1c_memeq(hb, k_magic, 8u)) return 0;
    uint32_t ver     = rt_rd32(hb + 8u);
    uint32_t raw_fmt = rt_rd32(hb + 48u);
    if (ver < 3u || raw_fmt != ME_DBL_RAW_FMT_RDC6) return 0;

    uint32_t cw = rt_rd32(hb + 16u);
    uint32_t ch = rt_rd32(hb + 20u);
    uint32_t aw = rt_rd32(hb + 24u);
    uint32_t ah = rt_rd32(hb + 28u);
    uint32_t hdr_bytes  = rt_rd32(hb + 64u);
    uint32_t frm3_bytes = rt_rd32(hb + 68u);
    if (hdr_bytes < RT_SRAW_HDR_BYTES) hdr_bytes = RT_SRAW_HDR_BYTES;
    if (frm3_bytes < RT_SRAW_FRM3_BYTES) frm3_bytes = RT_SRAW_FRM3_BYTES;

    if (aw == 0u) aw = cw;
    if (ah == 0u) ah = ch;
    if (cw < 64u || (cw % 64u) != 0u || ch < 2u || cw > 16384u || ch > 16384u) return 0;
    if (aw < 2u || ah < 2u || (aw & 1u) != 0u || (ah & 1u) != 0u) return 0;
    if (aw > cw || ah > ch) return 0;

    uint32_t cx = 0u, cy = 0u;
    if (rt_rd32(hb + 416u) == RT_SRAW_ACRP_MAGIC) {
        cx = (uint32_t)rt_rd16(hb + 420u) & ~1u;
        cy = (uint32_t)rt_rd16(hb + 422u) & ~1u;
        if (cx + aw > cw) cx = 0u;
        if (cy + ah > ch) cy = 0u;
    }

    uint32_t stride = cw * 2u;
    if (stride == 0u || stride > RT_MAX_STRIP_BYTES) return 0;

    uint32_t wbk = rt_rd32(hb + 124u);
    out->wb_kelvin     = (wbk >= 2000u && wbk <= 15000u) ? (uint16_t)wbk : 0u;
    out->wb_ab         = (int8_t)hb[360u];
    out->wb_gm         = (int8_t)hb[361u];
    out->has_sraw_wb   = 1u;
    out->sraw_clip_uid = rt_rd64(hb + 364u);

    /* Read & validate 64 B FRM3 header immediately after hdr_bytes */
    if (hdr_bytes != RT_SRAW_HDR_BYTES) {
        uint64_t pos = 0ULL;
        if (me_plt_fsys_seek(fh, (int64_t)hdr_bytes, RT_FSYS_SEEK_SET, &pos) != 0)
            return 0;
    }
    uint8_t frm3[RT_SRAW_FRM3_BYTES];
    if (!rt_fsys_read_exact(fh, frm3, RT_SRAW_FRM3_BYTES))
        return 0;
    if (rt_rd32(frm3 + 0u) != RT_SRAW_FRM3_MAGIC)
        return 0;
    uint32_t frm_wbk = (uint32_t)rt_rd16(frm3 + 50u);
    if (out->wb_kelvin == 0u && frm_wbk >= 2000u && frm_wbk <= 15000u) {
        out->wb_kelvin = (uint16_t)frm_wbk;
    }
    if (out->wb_ab == 0 && (int8_t)frm3[52u] != 0) out->wb_ab = (int8_t)frm3[52u];
    if (out->wb_gm == 0 && (int8_t)frm3[53u] != 0) out->wb_gm = (int8_t)frm3[53u];

    out->raw_fmt               = (uint16_t)ME_DBL_RAW_FMT_RDC6;
    out->canvas_w              = (uint16_t)cw;
    out->canvas_h              = (uint16_t)ch;
    out->active_w              = (uint16_t)aw;
    out->active_h              = (uint16_t)ah;
    out->crop_x                = (uint16_t)cx;
    out->crop_y                = (uint16_t)cy;
    out->bit_shift             = 0u;
    out->tile_row_stride_bytes = stride;
    out->payload_off           = (uint64_t)hdr_bytes + (uint64_t)frm3_bytes;
    return 1;
}

static int rt_parse_dng_header(void *fh, const raw_thumb_job_t *job, rt_src_geom_t *out) {
    s1c_memzero(out, sizeof(*out));
    uint8_t *hb = g_rt.io_buf;
    if (!rt_fsys_read_exact(fh, hb, RT_DNG_HDR_BYTES))
        return 0;
    /* Little-endian TIFF header ("II", 42, ifd0_off) */
    if (hb[0] != 'I' || hb[1] != 'I' || rt_rd16(hb + 2u) != 42u)
        return 0;
    uint32_t ifd_off = rt_rd32(hb + 4u);
    if (ifd_off < 8u || ifd_off > RT_DNG_HDR_BYTES - 2u)
        return 0;
    uint32_t nent = (uint32_t)rt_rd16(hb + ifd_off);
    if (nent == 0u || nent > (RT_DNG_HDR_BYTES - 2u - ifd_off) / 12u)
        return 0;

    uint32_t dng_w = 0u, dng_h = 0u, bps = 0u, strip_off = 0u, comp = 1u;
    for (uint32_t i = 0u; i < nent; i++) {
        const uint8_t *e = hb + ifd_off + 2u + i * 12u;
        uint16_t tag   = rt_rd16(e + 0u);
        uint16_t type  = rt_rd16(e + 2u);
        uint32_t count = rt_rd32(e + 4u);
        if (tag == 0x0100u && count >= 1u) {
            dng_w = rt_tiff_inline_u32(type, e + 8u);
        } else if (tag == 0x0101u && count >= 1u) {
            dng_h = rt_tiff_inline_u32(type, e + 8u);
        } else if (tag == 0x0102u && count >= 1u) {
            bps = rt_tiff_inline_u32(type, e + 8u);
        } else if (tag == 0x0103u && count >= 1u) {
            comp = rt_tiff_inline_u32(type, e + 8u);
        } else if (tag == 0x0111u && count >= 1u) {
            if (count == 1u) {
                strip_off = rt_tiff_inline_u32(type, e + 8u);
            } else {
                uint32_t arr_off = rt_rd32(e + 8u);
                if (arr_off <= RT_DNG_HDR_BYTES - 4u) {
                    strip_off = (type == 3u) ? (uint32_t)rt_rd16(hb + arr_off) : rt_rd32(hb + arr_off);
                }
            }
        } else if (tag == 0x0132u && type == 2u && count >= 19u) {
            uint32_t dt_off = rt_rd32(e + 8u);
            if (dt_off <= RT_DNG_HDR_BYTES - 19u) {
                (void)rt_parse_dng_datetime_14((const char *)(hb + dt_off), out->dng_dt14);
            }
        }
    }
    if (comp != 1u) return 0; /* Only uncompressed DNG supported */
    if (strip_off == 0u) strip_off = RT_DNG_HDR_BYTES;
    if (dng_w == 0u) dng_w = job->out_w;
    if (dng_h == 0u) dng_h = job->out_h;
    if (bps == 0u)   bps   = 12u;

    if (dng_w < 2u || dng_h < 2u || (dng_w & 1u) != 0u || (dng_h & 1u) != 0u ||
        dng_w > 16384u || dng_h > 16384u) {
        return 0;
    }

    uint16_t raw_fmt, bit_shift;
    uint32_t row_stride;
    if (bps == 12u) {
        raw_fmt    = (uint16_t)ME_DBL_RAW_FMT_DNG12;
        bit_shift  = (job->bit_shift >= 1u && job->bit_shift <= 4u) ? (uint16_t)job->bit_shift : 2u;
        row_stride = (dng_w * 3u) / 2u;
    } else if (bps == 16u) {
        raw_fmt    = (uint16_t)ME_DBL_RAW_FMT_DNG16;
        bit_shift  = 0u;
        row_stride = dng_w * 2u;
    } else {
        return 0;
    }

    uint32_t tile_stride = row_stride * 2u;
    if (tile_stride == 0u || tile_stride > RT_MAX_STRIP_BYTES)
        return 0;

    out->raw_fmt               = raw_fmt;
    out->canvas_w              = (uint16_t)dng_w;
    out->canvas_h              = (uint16_t)dng_h;
    out->active_w              = (uint16_t)dng_w;
    out->active_h              = (uint16_t)dng_h;
    out->crop_x                = 0u;
    out->crop_y                = 0u;
    out->bit_shift             = bit_shift;
    out->tile_row_stride_bytes = tile_stride;
    out->payload_off           = (uint64_t)strip_off;
    return 1;
}

static void rt_populate_ltm_and_hdr(const raw_thumb_job_t *job, const rt_src_geom_t *geom,
                                    uint32_t cnum, uint8_t slot_flags,
                                    uint16_t sampled_rows, const char *clip_label,
                                    rt_local_time_t *out_ltm) {
    s1c_memzero(out_ltm, sizeof(*out_ltm));
    if (job->has_exif && job->rtc_valid && job->rtc_year >= 2000u && job->rtc_year <= 2099u) {
        out_ltm->tz_min = job->rtc_tz_total_min;
        out_ltm->year   = job->rtc_year;
        out_ltm->month  = job->rtc_month;
        out_ltm->day    = job->rtc_day;
        out_ltm->hour   = job->rtc_hour;
        out_ltm->minute = job->rtc_minute;
        out_ltm->second = job->rtc_second;
        out_ltm->pad    = 0u;
        out_ltm->msec   = 0u;
    } else if (g_rt.fn_get_ltm) {
        (void)g_rt.fn_get_ltm(out_ltm);
    }

    me_dbl_raw_thumb_hdr_t *h = &g_rt.rt_hdr;
    s1c_memzero(h, sizeof(*h));
    h->magic                 = ME_DBL_RAW_THUMB_MAGIC;
    h->version               = ME_DBL_RAW_THUMB_VERSION;
    h->raw_fmt               = geom->raw_fmt;
    h->canvas_w              = geom->canvas_w;
    h->canvas_h              = geom->canvas_h;
    h->active_w              = geom->active_w;
    h->active_h              = geom->active_h;
    h->crop_x                = geom->crop_x;
    h->crop_y                = geom->crop_y;
    h->sampled_tile_rows     = sampled_rows;
    h->bit_shift             = geom->bit_shift;
    h->tile_row_stride_bytes = geom->tile_row_stride_bytes;
    h->fps_num               = job->fps_num;
    h->fps_den               = job->fps_den;
    h->frames_written        = job->frames_written;
    h->frames_dropped        = job->frames_dropped;
    h->rec_elapsed_ms        = job->rec_elapsed_ms;
    h->res_id                = job->session_res_id;
    h->slot_flags            = slot_flags;
    h->black_level_override  = 0u;
    h->clip_index            = cnum;
    rt_strlcpy(h->clip_label, clip_label, sizeof(h->clip_label));

    h->year   = out_ltm->year;
    h->month  = out_ltm->month;
    h->day    = out_ltm->day;
    h->hour   = out_ltm->hour;
    h->minute = out_ltm->minute;
    h->second = out_ltm->second;

    uint16_t wbk = 0u;
    int8_t   wab = 0, wgm = 0;
    if (job->has_exif) {
        if (job->wb_kelvin >= 2000u && job->wb_kelvin <= 15000u)
            wbk = (uint16_t)job->wb_kelvin;
        wab = job->wb_ab;
        wgm = job->wb_gm;
        h->wb_mode     = job->wb_mode;
        h->iso         = job->iso;
        h->shutter_num = job->exp_time_num;
        h->shutter_den = job->exp_time_den;
        if (job->fno_x100 > 0u) {
            h->fnum_num = (uint32_t)job->fno_x100;
            h->fnum_den = 100u;
        }
        if (job->fl_num > 0u && job->fl_den > 0u) {
            uint64_t flx10 = ((uint64_t)job->fl_num * 10ULL + ((uint64_t)job->fl_den >> 1))
                           / (uint64_t)job->fl_den;
            h->focal_mm_x10 = (flx10 > 65535ULL) ? 65535u : (uint16_t)flx10;
        }
        h->focal_35mm  = job->fl_35mm;
        h->ev_bias_x10 = job->ev_bias_x10;
        h->exp_program = job->exp_program;
        uint8_t eflags = 0u;
        if (job->ev_bias_valid) eflags |= ME_DBL_RTEXIF_EV_VALID;
        if (job->wb_valid)      eflags |= ME_DBL_RTEXIF_WB_VALID;
        h->exif_flags = eflags;
        if (job->lens_attached && job->lens_model[0] != '\0') {
            rt_strlcpy(h->lens_name, job->lens_model, sizeof(h->lens_name));
        }
    }
    if (geom->has_sraw_wb) {
        if (geom->wb_kelvin > 0u) wbk = geom->wb_kelvin;
        if (geom->wb_ab != 0 || !job->has_exif) wab = geom->wb_ab;
        if (geom->wb_gm != 0 || !job->has_exif) wgm = geom->wb_gm;
    }
    h->wb_kelvin = wbk;
    h->wb_ab     = wab;
    h->wb_gm     = wgm;

    /* Populate forward-compatible OGRAWV1 EXIF link fields (+0xb8..+0xf7) */
    h->clip_uid = geom->sraw_clip_uid;
    (void)rt_extract_raw_dir_rel(job->clip_dir, h->raw_dir_rel);
    if (geom->raw_fmt != ME_DBL_RAW_FMT_RDC6 &&
        geom->raw_fmt != ME_DBL_RAW_FMT_RAW16_B2R &&
        geom->dng_dt14[0] != '\0' &&
        job->frames_written > 0u) {
        s1c_memcpy(h->dng_sig, geom->dng_dt14, 14u);
        h->dng_sig[14] = '_';
        (void)rt_put_u32_dec(h->dng_sig + 15u, sizeof(h->dng_sig) - 15u, job->frames_written);
    }
}

static int rt_stage_frame0_input(const raw_thumb_job_t *job, uint8_t slot_flags,
                                 rt_local_time_t *out_ltm) {
    uint32_t cnum = job->clip_index ? (((job->clip_index - 1u) % 9999u) + 1u) : 1u;
    int is_sraw = (job->session_compress == 2u) ? 1 : 0;

    char src_path[128];
    char clip_label[24];
    size_t dlen = rt_strlen(job->clip_dir);
    if (dlen == 0u || dlen + 20u >= sizeof(src_path))
        return RT_ERR_SRC_OPEN;
    s1c_memcpy(src_path, job->clip_dir, dlen);
    if (src_path[dlen - 1u] != '/') {
        src_path[dlen++] = '/';
    }

    if (is_sraw) {
        /* <clip_dir>/C%04u.SRAW */
        clip_label[0] = 'C';
        rt_put_dec_pad(clip_label + 1u, cnum, 4u);
        s1c_memcpy(clip_label + 5u, ".SRAW", 6u); /* includes NUL */
        s1c_memcpy(src_path + dlen, clip_label, 11u);
    } else {
        /* <clip_dir>/F0000001.DNG, label "CDNG%04u" */
        s1c_memcpy(clip_label, "CDNG", 4u);
        rt_put_dec_pad(clip_label + 4u, cnum, 4u);
        clip_label[8] = '\0';
        s1c_memcpy(src_path + dlen, "F0000001.DNG", 13u);
    }

    void *fh = NULL;
    if (me_plt_fsys_open(src_path, &fh, RT_FSYS_O_RDONLY) != 0 || !fh)
        return RT_ERR_SRC_OPEN;

    rt_src_geom_t geom;
    int parsed = is_sraw ? rt_parse_sraw_headers(fh, &geom)
                         : rt_parse_dng_header(fh, job, &geom);
    if (!parsed) {
        (void)me_plt_fsys_close(fh);
        return is_sraw ? RT_ERR_SRAW_HDR : RT_ERR_DNG_HDR;
    }

    uint32_t total_tile_rows = (uint32_t)geom.active_h >> 1;
    if (total_tile_rows == 0u) {
        (void)me_plt_fsys_close(fh);
        return is_sraw ? RT_ERR_SRAW_HDR : RT_ERR_DNG_HDR;
    }
    uint32_t sampled = (total_tile_rows > RT_MAX_SAMPLED_ROWS)
                     ? RT_MAX_SAMPLED_ROWS : total_tile_rows;

    rt_populate_ltm_and_hdr(job, &geom, cnum, slot_flags, (uint16_t)sampled,
                            clip_label, out_ltm);

    long vfd = rt_sys4(RT_NR_OPENAT, RT_AT_FDCWD, (long)ME_DBL_RAW_THUMB_IN,
                       RT_O_WRONLY | RT_O_CREAT | RT_O_TRUNC | RT_O_CLOEXEC, 0600L);
    if (vfd < 0L) {
        (void)me_plt_fsys_close(fh);
        return RT_ERR_STAGE_IN;
    }

    int rc = RT_OK;
    if (!rt_write_all_fd(vfd, (const uint8_t *)&g_rt.rt_hdr, sizeof(g_rt.rt_hdr))) {
        rc = RT_ERR_STAGE_IN;
    } else {
        uint32_t buf_cap = RT_IO_STATIC_BYTES;
        uint8_t *io_buf = rt_io_buf_acquire(&buf_cap);
        uint32_t base_tr = (uint32_t)geom.crop_y >> 1;
        uint32_t stride  = geom.tile_row_stride_bytes;

        for (uint32_t i = 0u; i < sampled; i++) {
            if ((i & 15u) == 0u && rt_should_abort_io()) {
                rc = __atomic_load_n(&g_rt.quiescing, __ATOMIC_ACQUIRE)
                   ? RT_ERR_QUIESCING : RT_ERR_SKIP_REREC;
                break;
            }
            uint32_t rel_tr = (sampled > 1u)
                ? (uint32_t)(((uint64_t)i * (uint64_t)(total_tile_rows - 1u)) / (uint64_t)(sampled - 1u))
                : 0u;
            uint64_t file_off = geom.payload_off + (uint64_t)(base_tr + rel_tr) * (uint64_t)stride;
            uint64_t cur_pos = 0ULL;
            if (me_plt_fsys_seek(fh, (int64_t)file_off, RT_FSYS_SEEK_SET, &cur_pos) != 0) {
                rc = RT_ERR_STAGE_IN;
                break;
            }
            uint32_t rem = stride;
            while (rem > 0u) {
                uint32_t chunk = (rem > buf_cap) ? buf_cap : rem;
                if (!rt_fsys_read_exact(fh, io_buf, chunk) ||
                    !rt_write_all_fd(vfd, io_buf, chunk)) {
                    rc = RT_ERR_STAGE_IN;
                    break;
                }
                rem -= chunk;
            }
            if (rc != RT_OK) break;
        }
        rt_io_buf_release(io_buf, buf_cap);
    }

    (void)me_plt_fsys_close(fh);
    if (rt_sys1(RT_NR_CLOSE, vfd) != 0L && rc == RT_OK) {
        rc = RT_ERR_STAGE_IN;
    }
    return rc;
}

/* =========================================================================
 * 7. UNIX Domain Socket RPC Client (`/tmp_wbshd/me_dbl.sock`)
 * ========================================================================= */
static int rt_rpc_raw_thumb(void) {
    s1c_memzero(&g_rt.rpc_req, sizeof(g_rt.rpc_req));
    s1c_memzero(&g_rt.rpc_resp, sizeof(g_rt.rpc_resp));

    g_rt.rpc_req.magic   = ME_DBL_RPC_MAGIC;
    g_rt.rpc_req.version = ME_DBL_RPC_VERSION;
    g_rt.rpc_req.opcode  = (uint16_t)ME_DBL_OP_RAW_THUMB;
    g_rt.rpc_req.seq     = __atomic_add_fetch(&g_rt.rpc_seq, 1u, __ATOMIC_RELAXED);
    g_rt.rpc_req.quality = (uint8_t)ME_DBL_RAW_THUMB_DEFAULT_QUALITY;
    g_rt.rpc_req.flags   = ME_DBL_RTFLAG_NONE;
    rt_strlcpy(g_rt.rpc_req.path1, ME_DBL_RAW_THUMB_IN, sizeof(g_rt.rpc_req.path1));
    rt_strlcpy(g_rt.rpc_req.out_path, ME_DBL_RAW_THUMB_OUT, sizeof(g_rt.rpc_req.out_path));

    long fd = rt_sys3(RT_NR_SOCKET, RT_AF_UNIX, RT_SOCK_STREAM | RT_SOCK_CLOEXEC, 0L);
    if (fd < 0L) return RT_ERR_RPC;

    struct {
        int64_t tv_sec;
        int64_t tv_usec;
    } tv;
    tv.tv_sec = 5;  tv.tv_usec = 0;
    (void)rt_sys5(RT_NR_SETSOCKOPT, fd, RT_SOL_SOCKET, RT_SO_SNDTIMEO, (long)&tv, (long)sizeof(tv));
    tv.tv_sec = 15; tv.tv_usec = 0;
    (void)rt_sys5(RT_NR_SETSOCKOPT, fd, RT_SOL_SOCKET, RT_SO_RCVTIMEO, (long)&tv, (long)sizeof(tv));

    struct {
        uint16_t sun_family;
        char     sun_path[108];
    } addr;
    s1c_memzero(&addr, sizeof(addr));
    addr.sun_family = (uint16_t)RT_AF_UNIX;
    rt_strlcpy(addr.sun_path, ME_DBL_SOCK_PATH, sizeof(addr.sun_path));
    long addr_len = (long)(2u + rt_strlen(addr.sun_path) + 1u);

    if (rt_sys3(RT_NR_CONNECT, fd, (long)&addr, addr_len) < 0L) {
        (void)rt_sys1(RT_NR_CLOSE, fd);
        return RT_ERR_RPC;
    }

    if (!rt_write_all_fd(fd, (const uint8_t *)&g_rt.rpc_req, sizeof(g_rt.rpc_req))) {
        (void)rt_sys1(RT_NR_CLOSE, fd);
        return RT_ERR_RPC;
    }

    uint8_t *rptr = (uint8_t *)&g_rt.rpc_resp;
    size_t rdone = 0u;
    while (rdone < sizeof(g_rt.rpc_resp)) {
        long r = rt_sys3(RT_NR_READ, fd, (long)(rptr + rdone), (long)(sizeof(g_rt.rpc_resp) - rdone));
        if (r == -4L) continue; /* EINTR */
        if (r <= 0L) {
            (void)rt_sys1(RT_NR_CLOSE, fd);
            return RT_ERR_RPC;
        }
        rdone += (size_t)r;
    }
    (void)rt_sys1(RT_NR_CLOSE, fd);

    if (g_rt.rpc_resp.magic != ME_DBL_RPC_MAGIC ||
        g_rt.rpc_resp.version != ME_DBL_RPC_VERSION ||
        g_rt.rpc_resp.seq != g_rt.rpc_req.seq ||
        g_rt.rpc_resp.status != (int32_t)ME_DBL_OK ||
        g_rt.rpc_resp.out_bytes < RT_MIN_JPG_BYTES ||
        g_rt.rpc_resp.out_width == 0u ||
        g_rt.rpc_resp.out_height == 0u) {
        return RT_ERR_RPC;
    }
    return RT_OK;
}

/* =========================================================================
 * 8. DCF Folder/File Allocation, Atomic PrFILE2 Write & SIDB / DcfNamer
 * ========================================================================= */
static int rt_dcf_libmpr_valid(uint32_t media_id, uint32_t *out_slot_idx) {
    if (g_rt.libmpr_base == 0u || !g_rt.fn_mpr_lock || !g_rt.fn_mpr_unlock ||
        !g_rt.fn_get_slot_id || !g_rt.obj_msidconv) {
        return 0;
    }
    const uint32_t *pro = (const uint32_t *)(g_rt.libmpr_base + RT_LIBMPR_SETFN_OFF);
    if (*pro != RT_LIBMPR_SETFN_PROLOGUE) return 0;
    uint32_t slot_idx = g_rt.fn_get_slot_id(g_rt.obj_msidconv, media_id);
    if (slot_idx > 3u) return 0;
    *out_slot_idx = slot_idx;
    return 1;
}

static int rt_is_dcf_dir_char(char c) {
    return ((c >= '0' && c <= '9') ||
            (c >= 'A' && c <= 'Z') ||
            (c >= 'a' && c <= 'z') ||
            c == '_') ? 1 : 0;
}

static void rt_format_msdcf_name(uint32_t fno, char out8[9]) {
    rt_put_dec_pad(out8, fno, 3u);
    s1c_memcpy(out8 + 3u, "MSDCF", 6u);
}

static void rt_format_dsc_name(uint32_t file_num, const char *ext, char out[16]) {
    s1c_memcpy(out, "DSC0", 4u);
    rt_put_dec_pad(out + 4u, file_num, 4u);
    s1c_memcpy(out + 8u, ext, 5u); /* ".JPG\0" */
}

static void rt_call_dcf_update_folder_locked(uint32_t slot_idx, uint32_t folder_no,
                                             const char folder_name[9]) {
    if (!g_rt.fn_dcf_update_folder || slot_idx > 3u ||
        folder_no < 100u || folder_no > 999u) {
        return;
    }
    rt_cxx11_sso_str_t sso;
    s1c_memzero(&sso, sizeof(sso));
    s1c_memcpy(sso.buf, folder_name, 8u);
    sso.buf[8] = '\0';
    sso.ptr = sso.buf;
    sso.len = 8u;
    g_rt.fn_dcf_update_folder(slot_idx, (uint16_t)folder_no, &sso, 0u, 0u);
}

static int rt_dcf_bitmap_has_num(uint32_t media_id, uint32_t folder_no, uint32_t cand) {
    uint32_t slot_idx = 0u;
    if (!rt_dcf_libmpr_valid(media_id, &slot_idx) ||
        folder_no < 100u || folder_no > 999u || cand < 1u || cand > 9999u) {
        return 0;
    }
    void *dcf_lock = (void *)(g_rt.libmpr_base + RT_LIBMPR_DCF_LOCK_OFF);
    g_rt.fn_mpr_lock(dcf_lock);
    int used = 0;
    uint8_t *slot_ptr = (uint8_t *)(g_rt.libmpr_base + RT_LIBMPR_DCF_TBL_OFF)
                      + (size_t)slot_idx * RT_DCF_SLOT_STRIDE;
    if (slot_ptr[0] != 0u) {
        uint8_t *fn_tbl = *(uint8_t **)(slot_ptr + 0xb8u);
        if (fn_tbl) {
            uint8_t *ent = fn_tbl + (size_t)(folder_no - 100u) * RT_DCF_FOLDER_STRIDE;
            uint32_t byte_idx = cand >> 3;
            uint8_t  bit_mask = (uint8_t)(1u << (cand & 7u));
            if ((ent[byte_idx] & bit_mask) != 0u) used = 1;
        }
    }
    g_rt.fn_mpr_unlock(dcf_lock);
    return used;
}

static int rt_probe_free_num_in_dir(uint32_t media_id, const char *dir_prefix,
                                    uint32_t folder_no, uint32_t start_num,
                                    uint32_t *out_num, char out_base[16],
                                    char out_full[ME_DBL_PATH_MAX]) {
    char pbase[16];
    char pfull[ME_DBL_PATH_MAX];
    for (uint32_t cand = start_num; cand <= 9999u; cand++) {
        if (rt_dcf_bitmap_has_num(media_id, folder_no, cand))
            continue;
        rt_format_dsc_name(cand, ".JPG", out_base);
        rt_join_path(dir_prefix, out_base, out_full, ME_DBL_PATH_MAX);
        if (rt_fsys_exists(out_full)) continue;

        rt_format_dsc_name(cand, ".ARW", pbase);
        rt_join_path(dir_prefix, pbase, pfull, sizeof(pfull));
        if (rt_fsys_exists(pfull)) continue;

        rt_format_dsc_name(cand, ".HIF", pbase);
        rt_join_path(dir_prefix, pbase, pfull, sizeof(pfull));
        if (rt_fsys_exists(pfull)) continue;

        *out_num = cand;
        return 1;
    }
    return 0;
}

static int rt_alloc_dcf_target(char drv, uint32_t media_id,
                               uint32_t *out_folder_no, uint32_t *out_file_num,
                               char out_dir_prefix[48], char out_base[16],
                               char out_full[ME_DBL_PATH_MAX]) {
    uint32_t slot_idx = 0u;
    int has_dcf = rt_dcf_libmpr_valid(media_id, &slot_idx);
    uint32_t folder_no = 0u;
    uint32_t start_num = 1u;
    char folder_name[9];
    s1c_memzero(folder_name, sizeof(folder_name));

    if (has_dcf) {
        void *dcf_lock = (void *)(g_rt.libmpr_base + RT_LIBMPR_DCF_LOCK_OFF);
        g_rt.fn_mpr_lock(dcf_lock);
        uint8_t *slot_ptr = (uint8_t *)(g_rt.libmpr_base + RT_LIBMPR_DCF_TBL_OFF)
                          + (size_t)slot_idx * RT_DCF_SLOT_STRIDE;
        if (slot_ptr[0] != 0u) {
            uint16_t fhi = rt_rd16(slot_ptr + 0xc0u);
            if (fhi >= 100u && fhi <= 999u) {
                folder_no = (uint32_t)fhi;
                const char *fstr = (const char *)(slot_ptr + RT_DCF_FINFO_OFF
                                 + (size_t)(folder_no - 100u) * RT_DCF_FINFO_STRIDE + 4u);
                int name_ok = 1;
                for (size_t i = 0u; i < 8u; i++) {
                    if (!rt_is_dcf_dir_char(fstr[i])) { name_ok = 0; break; }
                }
                if (name_ok) {
                    s1c_memcpy(folder_name, fstr, 8u);
                    folder_name[8] = '\0';
                } else {
                    rt_format_msdcf_name(folder_no, folder_name);
                }
                uint8_t *fn_tbl = *(uint8_t **)(slot_ptr + 0xb8u);
                if (fn_tbl) {
                    uint8_t *ent = fn_tbl + (size_t)(folder_no - 100u) * RT_DCF_FOLDER_STRIDE;
                    uint16_t fnum_hi = rt_rd16(ent + 0x4e2u);
                    start_num = (fnum_hi < 9999u) ? ((uint32_t)fnum_hi + 1u) : 10000u;
                }
            }
        }
        g_rt.fn_mpr_unlock(dcf_lock);
    }

    char dcim_dir[16];
    dcim_dir[0] = drv;
    s1c_memcpy(dcim_dir + 1u, ":/DCIM", 7u);

    if (folder_no < 100u || folder_no > 999u) {
        /* Empty card (or uninitialized DcfNamer folder table): create X:/DCIM + X:/DCIM/100MSDCF
         * and register 100MSDCF with DcfNamer::UpdateFolderTable! */
        folder_no = 100u;
        start_num = 1u;
        rt_format_msdcf_name(folder_no, folder_name);
        if (g_rt.fn_fsys_mkdir) {
            (void)g_rt.fn_fsys_mkdir(dcim_dir);
        }
        char mk_dir[32];
        mk_dir[0] = drv;
        s1c_memcpy(mk_dir + 1u, ":/DCIM/", 7u);
        s1c_memcpy(mk_dir + 8u, folder_name, 9u);
        if (g_rt.fn_fsys_mkdir) {
            (void)g_rt.fn_fsys_mkdir(mk_dir);
        }
        if (has_dcf) {
            void *dcf_lock = (void *)(g_rt.libmpr_base + RT_LIBMPR_DCF_LOCK_OFF);
            g_rt.fn_mpr_lock(dcf_lock);
            uint8_t *slot_ptr = (uint8_t *)(g_rt.libmpr_base + RT_LIBMPR_DCF_TBL_OFF)
                              + (size_t)slot_idx * RT_DCF_SLOT_STRIDE;
            if (slot_ptr[0] != 0u) {
                rt_call_dcf_update_folder_locked(slot_idx, folder_no, folder_name);
            }
            g_rt.fn_mpr_unlock(dcf_lock);
        }
        __atomic_add_fetch(&g_rt.empty_card_init_count, 1u, __ATOMIC_RELAXED);
    } else if (g_rt.fn_fsys_mkdir) {
        /* Defensive: ensure X:/DCIM and X:/DCIM/<folder_name> exist on disk even if
         * DcfNamer cached a folder number whose directory was externally removed. */
        char mk_dir[32];
        mk_dir[0] = drv;
        s1c_memcpy(mk_dir + 1u, ":/DCIM/", 7u);
        s1c_memcpy(mk_dir + 8u, folder_name, 9u);
        (void)g_rt.fn_fsys_mkdir(dcim_dir);
        (void)g_rt.fn_fsys_mkdir(mk_dir);
    }

    out_dir_prefix[0] = drv;
    s1c_memcpy(out_dir_prefix + 1u, ":/DCIM/", 7u);
    s1c_memcpy(out_dir_prefix + 8u, folder_name, 8u);
    out_dir_prefix[16] = '/';
    out_dir_prefix[17] = '\0';

    uint32_t chosen = 0u;
    if (start_num <= 9999u &&
        rt_probe_free_num_in_dir(media_id, out_dir_prefix, folder_no, start_num,
                                 &chosen, out_base, out_full)) {
        *out_folder_no = folder_no;
        *out_file_num  = chosen;
        return 1;
    }

    /* Folder full -> roll over to next DCF folder (folder_no + 1 .. 999) */
    for (uint32_t next_fno = folder_no + 1u; next_fno <= 999u; next_fno++) {
        rt_format_msdcf_name(next_fno, folder_name);
        char mk_dir[32];
        mk_dir[0] = drv;
        s1c_memcpy(mk_dir + 1u, ":/DCIM/", 7u);
        s1c_memcpy(mk_dir + 8u, folder_name, 9u);
        if (g_rt.fn_fsys_mkdir) {
            (void)g_rt.fn_fsys_mkdir(dcim_dir);
            (void)g_rt.fn_fsys_mkdir(mk_dir);
        }
        if (has_dcf) {
            void *dcf_lock = (void *)(g_rt.libmpr_base + RT_LIBMPR_DCF_LOCK_OFF);
            g_rt.fn_mpr_lock(dcf_lock);
            uint8_t *slot_ptr = (uint8_t *)(g_rt.libmpr_base + RT_LIBMPR_DCF_TBL_OFF)
                              + (size_t)slot_idx * RT_DCF_SLOT_STRIDE;
            if (slot_ptr[0] != 0u) {
                rt_call_dcf_update_folder_locked(slot_idx, next_fno, folder_name);
            }
            g_rt.fn_mpr_unlock(dcf_lock);
        }
        s1c_memcpy(out_dir_prefix + 8u, folder_name, 8u);
        out_dir_prefix[16] = '/';
        out_dir_prefix[17] = '\0';
        if (rt_probe_free_num_in_dir(media_id, out_dir_prefix, next_fno, 1u,
                                     &chosen, out_base, out_full)) {
            *out_folder_no = next_fno;
            *out_file_num  = chosen;
            return 1;
        }
    }
    return 0;
}

/* Atomic PrFILE2 write: staging temp file -> Fsys_Flush -> Fsys_Close -> abort check -> Fsys_Rename(full, basename_only) */
static int rt_copy_vfs_to_fsys_atomic(const char *vfs_path, const char *dir_prefix,
                                      const char *final_base, uint32_t *out_bytes) {
    if (out_bytes) *out_bytes = 0u;
    if (rt_should_abort_io()) {
        return __atomic_load_n(&g_rt.quiescing, __ATOMIC_ACQUIRE)
             ? RT_ERR_QUIESCING : RT_ERR_SKIP_REREC;
    }
    long fd = rt_sys4(RT_NR_OPENAT, RT_AT_FDCWD, (long)vfs_path,
                      RT_O_RDONLY | RT_O_CLOEXEC, 0L);
    if (fd < 0L) return RT_ERR_FSYS_WRITE;

    char stage_path[ME_DBL_PATH_MAX];
    rt_join_path(dir_prefix, "RTHTMP01.JPG", stage_path, sizeof(stage_path));
    (void)me_plt_fsys_remove(stage_path);

    void *h = NULL;
    if (me_plt_fsys_open(stage_path, &h, RT_FSYS_O_WCREAT) != 0 || !h) {
        (void)rt_sys1(RT_NR_CLOSE, fd);
        return RT_ERR_FSYS_WRITE;
    }

    uint32_t buf_cap = RT_IO_STATIC_BYTES;
    uint8_t *io_buf = rt_io_buf_acquire(&buf_cap);
    uint32_t total = 0u;
    int ok = 1;
    int aborted = 0;
    for (;;) {
        if (rt_should_abort_io()) { ok = 0; aborted = 1; break; }
        long n = rt_sys3(RT_NR_READ, fd, (long)io_buf, (long)buf_cap);
        if (n == -4L) continue;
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
    rt_io_buf_release(io_buf, buf_cap);
    (void)rt_sys1(RT_NR_CLOSE, fd);

    if (ok && g_rt.fn_fsys_flush) {
        if (g_rt.fn_fsys_flush(h) != 0) ok = 0;
    }
    if (me_plt_fsys_close(h) != 0) ok = 0;

    /* Re-check abort IMMEDIATELY BEFORE Fsys_Rename so a newly started REC or
     * power-off quiesce during the JPEG write never commits a DCF file or runs sidb! */
    if (!aborted && rt_should_abort_io()) {
        ok = 0;
        aborted = 1;
    }
    if (!ok || total < RT_MIN_JPG_BYTES) {
        (void)me_plt_fsys_remove(stage_path);
        if (aborted) {
            return __atomic_load_n(&g_rt.quiescing, __ATOMIC_ACQUIRE)
                 ? RT_ERR_QUIESCING : RT_ERR_SKIP_REREC;
        }
        return RT_ERR_FSYS_WRITE;
    }
    /* Sony PrFILE2 Fsys_Rename takes (old_full_path, new_basename_ONLY)! */
    if (me_plt_fsys_rename(stage_path, final_base) != 0) {
        (void)me_plt_fsys_remove(stage_path);
        return RT_ERR_FSYS_WRITE;
    }
    if (out_bytes) *out_bytes = total;
    return RT_OK;
}

static int rt_register_sidb_and_dcf(uint32_t media_id, const rt_local_time_t *ltm,
                                    uint32_t folder_no, uint32_t file_num,
                                    const char *final_path, uint32_t out_bytes,
                                    uint16_t out_w, uint16_t out_h, uint8_t orient,
                                    uint32_t *out_uid) {
    if (out_uid) *out_uid = 0u;
    if (!g_rt.fn_sidb_issue_uid || !g_rt.fn_sidb_update || !g_rt.fn_sidb_flush)
        return RT_ERR_SIDB;

    uint32_t new_uid = 0u;
    if (g_rt.fn_sidb_issue_uid(media_id, &new_uid, 0) != 0 || new_uid == 0u)
        return RT_ERR_SIDB;

    uint8_t *rec = g_rt.rec_out;
    s1c_memzero(rec, RT_SIDB_REC_BYTES);
    if (g_rt.fn_sidb_rec_clear) g_rt.fn_sidb_rec_clear(rec);

    /* Exact 0x620 B sidb::recordInfo layout matching libmpr::RegisterDcfRecordInfoOnSidb (0xb95b0)
     * & stillplay::getRecordInfo (0xc5c2c) */
    rt_wr32(rec + 0x000u, 1u);       /* STILL contentType */
    rt_wr32(rec + 0x004u, new_uid);
    rt_wr32(rec + 0x008u, 0u);
    s1c_memcpy(rec + 0x00cu, ltm, sizeof(*ltm)); /* 12 B LocalTime timestamp */
    rec[0x01cu] = 1u;
    rt_wr32(rec + 0x020u, 0u);
    rec[0x024u] = 1u;
    rec[0x0c0u] = 1u;                /* has_jpg */
    rt_strlcpy((char *)(rec + 0x0c1u), final_path, 0x106u);
    rt_wr16(rec + 0x4dcu, out_w);    /* JPEG width  (stillplay::getRecordInfo @ 0xc5f98) */
    rt_wr16(rec + 0x4deu, out_h);    /* JPEG height (stillplay::getRecordInfo @ 0xc5fa0) */
    rt_wr32(rec + 0x4e8u, out_bytes);/* JPEG file size */
    rt_wr16(rec + 0x4ecu, (uint16_t)(orient ? orient : 1u));
    rec[0x619u] = 0u;
    rec[0x61au] = 1u;
    rec[0x61cu] = 1u;

    if (g_rt.fn_sidb_update(0xffffffffu, rec, 0, 0) != 0)
        return RT_ERR_SIDB;
    if (g_rt.fn_sidb_flush(media_id) != 0)
        return RT_ERR_SIDB;

    s1c_memzero(g_rt.rec_verify, RT_SIDB_REC_BYTES);
    if (me_plt_sidb_select(media_id, new_uid, g_rt.rec_verify, 0) != 0)
        return RT_ERR_SIDB;

    /* Update DcfNamer bitmap under normalLock (libmpr + 0x3adb10) */
    uint32_t slot_idx = 0u;
    if (rt_dcf_libmpr_valid(media_id, &slot_idx) &&
        folder_no >= 100u && folder_no <= 999u &&
        file_num >= 1u && file_num <= 9999u) {
        void *dcf_lock = (void *)(g_rt.libmpr_base + RT_LIBMPR_DCF_LOCK_OFF);
        g_rt.fn_mpr_lock(dcf_lock);
        uint8_t *slot_ptr = (uint8_t *)(g_rt.libmpr_base + RT_LIBMPR_DCF_TBL_OFF)
                          + (size_t)slot_idx * RT_DCF_SLOT_STRIDE;
        /* [M9] Re-verify JPEG still exists on disk under dcf_lock so an immediate Playback
         * delete between sidb::Flush and dcf_lock cannot recreate a phantom DCF bitmap slot! */
        if (slot_ptr[0] != 0u && rt_fsys_exists(final_path)) {
            uint8_t *fn_tbl = *(uint8_t **)(slot_ptr + 0xb8u);
            if (fn_tbl) {
                uint8_t *ent = fn_tbl + (size_t)(folder_no - 100u) * RT_DCF_FOLDER_STRIDE;
                uint32_t byte_idx = file_num >> 3;
                uint8_t  bit_mask = (uint8_t)(1u << (file_num & 7u));
                if ((ent[byte_idx] & bit_mask) == 0u) {
                    ent[byte_idx] |= bit_mask;
                    uint16_t cnt = rt_rd16(ent + 0x4e4u);
                    rt_wr16(ent + 0x4e4u, (uint16_t)(cnt + 1u));
                }
                uint16_t hi = rt_rd16(ent + 0x4e2u);
                if (file_num > (uint32_t)hi) {
                    rt_wr16(ent + 0x4e2u, (uint16_t)file_num);
                }
                uint16_t fhi = rt_rd16(slot_ptr + 0xc0u);
                if (folder_no > (uint32_t)fhi) {
                    rt_wr16(slot_ptr + 0xc0u, (uint16_t)folder_no);
                }
                __atomic_add_fetch(&g_rt.dcf_update_count, 1u, __ATOMIC_RELAXED);
            }
        }
        g_rt.fn_mpr_unlock(dcf_lock);
    }

    if (out_uid) *out_uid = new_uid;
    return RT_OK;
}

/* =========================================================================
 * 8b. Linked RAW Folder Deletion (Pre-Delete Scan, Post-Wait Commit, Worker)
 * ========================================================================= */
static int rt_resolve_delete_drive(const char *jpg_path, char *out_drv, uint8_t *out_slot) {
    if (!jpg_path || jpg_path[0] == '\0' || jpg_path[1] != ':' || jpg_path[2] != '/')
        return 0;
    char drv = jpg_path[0];
    if (drv >= 'a' && drv <= 'z') drv = (char)(drv - ('a' - 'A'));
    if (drv != 'B' && drv != 'C') return 0;
    *out_drv = drv;
    char d0 = s1c_slot_drive(0u);
    char d1 = s1c_slot_drive(1u);
    if (d0 == drv)      *out_slot = 0u;
    else if (d1 == drv) *out_slot = 1u;
    else                *out_slot = (drv == 'B') ? 0u : 1u;
    return 1;
}

static int rt_parse_ograw_tag_str(const char *tag, uint32_t tlen, rt_del_item_t *out) {
    static const char k_hdr[8] = { 'O','G','R','A','W','V','1','|' };
    while (tlen > 0u && tag[tlen - 1u] == '\0') tlen--;
    if (tlen < 29u || !s1c_memeq(tag, k_hdr, 8u)) return 0;
    if (tag[25] != '|' || tag[27] != '|') return 0;
    if (!rt_is_valid_raw_dir_rel(tag + 8u, 17u)) return 0;

    char kind = tag[26];
    s1c_memzero(out, sizeof(*out));
    s1c_memcpy(out->rel_dir, tag + 8u, 17u);
    out->rel_dir[17] = '\0';

    if (kind == 'S') {
        if (!rt_parse_hex64_lower(tag + 28u, (size_t)(tlen - 28u), &out->clip_uid))
            return 0;
        out->kind = (uint8_t)'S';
        return 1;
    }
    if (kind == 'D') {
        if (!rt_parse_dng_sig(tag + 28u, (size_t)(tlen - 28u), out->dng_sig))
            return 0;
        out->kind = (uint8_t)'D';
        return 1;
    }
    return 0;
}

/* Strictly parse EXIF ExifIFD 0x9286 UserComment ("ASCII\0\0\0OGRAWV1|...") within first 2048 B. */
static int rt_parse_jpg_ograw_tag(const uint8_t *buf, uint32_t len, rt_del_item_t *out) {
    static const char k_exif[6]  = { 'E','x','i','f','\0','\0' };
    static const char k_ascii[8] = { 'A','S','C','I','I','\0','\0','\0' };
    if (!buf || len < 32u || buf[0] != 0xFFu || buf[1] != 0xD8u)
        return 0;

    uint32_t pos = 2u;
    while (pos + 2u <= len) {
        if (buf[pos] != 0xFFu) break;
        while (pos < len && buf[pos] == 0xFFu) pos++;
        if (pos >= len) break;
        uint8_t marker = buf[pos++];
        if (marker == 0xDAu || marker == 0xD9u) break; /* SOS / EOI */
        if (marker == 0x01u || (marker >= 0xD0u && marker <= 0xD8u)) continue;
        if (pos + 2u > len) break;
        uint32_t seg_len = ((uint32_t)buf[pos] << 8) | (uint32_t)buf[pos + 1u];
        if (seg_len < 2u) break;
        uint32_t payload_pos = pos + 2u;
        uint32_t payload_avail = (payload_pos <= len) ? (len - payload_pos) : 0u;
        uint32_t seg_payload = seg_len - 2u;
        if (seg_payload < payload_avail) payload_avail = seg_payload;

        if (marker == 0xE1u && payload_avail >= 14u &&
            s1c_memeq(buf + payload_pos, k_exif, 6u)) {
            const uint8_t *tiff = buf + payload_pos + 6u;
            uint32_t tlen = payload_avail - 6u;
            if (tlen >= 16u && tiff[0] == 'I' && tiff[1] == 'I' && rt_rd16(tiff + 2u) == 42u) {
                uint32_t ifd0_off = rt_rd32(tiff + 4u);
                if (ifd0_off >= 8u && ifd0_off <= tlen - 2u) {
                    uint32_t n0 = (uint32_t)rt_rd16(tiff + ifd0_off);
                    uint32_t max0 = (tlen - 2u - ifd0_off) / 12u;
                    if (n0 > max0) n0 = max0;
                    uint32_t exif_off = 0u;
                    for (uint32_t i = 0u; i < n0; i++) {
                        const uint8_t *e = tiff + ifd0_off + 2u + i * 12u;
                        if (rt_rd16(e) == 0x8769u && rt_rd16(e + 2u) == 4u && rt_rd32(e + 4u) == 1u) {
                            exif_off = rt_rd32(e + 8u);
                            break;
                        }
                    }
                    if (exif_off >= 8u && exif_off <= tlen - 2u) {
                        uint32_t ne = (uint32_t)rt_rd16(tiff + exif_off);
                        uint32_t maxe = (tlen - 2u - exif_off) / 12u;
                        if (ne > maxe) ne = maxe;
                        for (uint32_t i = 0u; i < ne; i++) {
                            const uint8_t *e = tiff + exif_off + 2u + i * 12u;
                            if (rt_rd16(e) == 0x9286u && rt_rd16(e + 2u) == 7u) {
                                uint32_t cnt = rt_rd32(e + 4u);
                                uint32_t uoff = rt_rd32(e + 8u);
                                if (cnt >= 37u && cnt <= 128u &&
                                    uoff <= tlen && cnt <= tlen - uoff &&
                                    s1c_memeq(tiff + uoff, k_ascii, 8u)) {
                                    return rt_parse_ograw_tag_str(
                                        (const char *)(tiff + uoff + 8u), cnt - 8u, out);
                                }
                            }
                        }
                    }
                }
            }
        }
        if (seg_len > len - pos) break;
        pos += seg_len;
    }
    return 0;
}

static void rt_del_stash_release(void) {
    if (g_rt.del_stash_buf && g_rt.del_stash_is_mmap) {
        size_t bytes = (size_t)g_rt.del_stash_cap * sizeof(rt_del_stash_ent_t);
        (void)rt_sys3(RT_NR_MUNMAP, (long)(uintptr_t)g_rt.del_stash_buf, (long)bytes, 0L);
    }
    g_rt.del_stash_buf     = NULL;
    g_rt.del_stash_cap     = 0u;
    g_rt.del_stash_cnt     = 0u;
    g_rt.del_stash_is_mmap = 0u;
}

static void rt_del_stash_append(const char *jpg_path, const rt_del_item_t *item) {
    if (!jpg_path || !item) return;
    /* Deduplicate by (drv, rel_dir) so repeated references never enqueue twice */
    for (uint32_t i = 0u; i < g_rt.del_stash_cnt; i++) {
        const rt_del_item_t *ex = &g_rt.del_stash_buf[i].item;
        if (ex->drv == item->drv && s1c_memeq(ex->rel_dir, item->rel_dir, 18u))
            return;
    }
    if (!g_rt.del_stash_buf) {
        size_t bytes = (size_t)RT_DEL_STASH_MAX * sizeof(rt_del_stash_ent_t);
        long p = rt_sys6(RT_NR_MMAP, 0L, (long)bytes, RT_PROT_RW, RT_MAP_PRIV_ANON, -1L, 0L);
        if (p == 0L || (uint64_t)p >= (uint64_t)(-4095LL)) return;
        g_rt.del_stash_buf     = (rt_del_stash_ent_t *)(uintptr_t)p;
        g_rt.del_stash_cap     = RT_DEL_STASH_MAX;
        g_rt.del_stash_cnt     = 0u;
        g_rt.del_stash_is_mmap = 1u;
    }
    if (g_rt.del_stash_cnt >= g_rt.del_stash_cap) return;
    rt_del_stash_ent_t *ent = &g_rt.del_stash_buf[g_rt.del_stash_cnt++];
    s1c_memzero(ent, sizeof(*ent));
    rt_strlcpy(ent->jpg_path, jpg_path, sizeof(ent->jpg_path));
    s1c_memcpy(&ent->item, item, sizeof(ent->item));
    __atomic_add_fetch(&g_rt.del_stashed_total, 1u, __ATOMIC_RELAXED);
}

static void rt_scan_delete_candidates(const void *clist) {
    rt_resolve_dyn_apis();
    if (!clist || !g_rt.fn_clist_size || !g_rt.fn_clist_get ||
        !g_rt.fn_sidb_set_size || !g_rt.fn_sidb_set_at) {
        return;
    }

    uint32_t clist_sz = 0u;
    if (g_rt.fn_clist_size(clist, &clist_sz) != 0 || clist_sz == 0u)
        return;
    if (clist_sz > 4096u) clist_sz = 4096u;

    /* Transient 4096 B anon mmap holds rec[0x620] (+0x000) & hdr_buf[2048] (+0x800):
     * 0 B permanent PH[29] growth, tiny stack frame, zero race with background worker! */
    long page = rt_sys6(RT_NR_MMAP, 0L, 4096L, RT_PROT_RW, RT_MAP_PRIV_ANON, -1L, 0L);
    if (page == 0L || (uint64_t)page >= (uint64_t)(-4095LL))
        return;
    uint8_t *rec     = (uint8_t *)(uintptr_t)page;
    uint8_t *hdr_buf = rec + 0x800u;

    for (uint32_t ci = 0u; ci < clist_sz; ci++) {
        void    *set_ptr  = NULL;
        uint32_t item_idx = 0u;
        if (g_rt.fn_clist_get(clist, ci, &set_ptr, &item_idx) != 0 || !set_ptr)
            continue;

        uint32_t start = 0u;
        uint32_t count = 1u;
        if (item_idx == 0xFFFFFFFFu) {
            count = g_rt.fn_sidb_set_size(set_ptr);
            if (count > 65536u) count = 65536u;
        } else {
            start = item_idx;
        }

        for (uint32_t k = 0u; k < count; k++) {
            uint32_t uid = g_rt.fn_sidb_set_at(set_ptr, start + k);
            if (uid == 0u || uid == 0xFFFFFFFFu) continue;

            uint32_t media_id = 0xFFFFFFFFu;
            if (me_plt_sidb_get_media_id(uid, &media_id) != 0 || media_id == 0xFFFFFFFFu)
                continue;
            s1c_memzero(rec, RT_SIDB_REC_BYTES);
            if (me_plt_sidb_select(media_id, uid, rec, 0) != 0) continue;

            /* O(1) zero-I/O pre-filter: skips 99.99% of normal photos without touching Fsys! */
            if (rt_rd32(rec + 0x000u) != 1u) continue; /* contentType == STILL */
            if (rec[0x0c0u] != 1u)           continue; /* has_jpg == 1 */
            if (rec[0x1c7u] != 0u)           continue; /* has_raw == 0 */
            if (rec[0x2ceu] != 0u)           continue; /* has_hif == 0 */
            uint16_t rw = rt_rd16(rec + 0x4dcu);
            uint16_t rh = rt_rd16(rec + 0x4deu);
            if (!((rw == 1296u && rh == 864u) || (rw == 1280u && rh == 720u)))
                continue;

            const char *jpath = (const char *)(rec + 0x0c1u);
            char drv = '\0';
            uint8_t slot = 0u;
            if (!rt_resolve_delete_drive(jpath, &drv, &slot)) continue;
            if (rt_strlen(jpath) >= 191u) continue;

            void *fh = NULL;
            if (me_plt_fsys_open(jpath, &fh, RT_FSYS_O_RDONLY) != 0 || !fh)
                continue;
            int32_t got = me_plt_fsys_read(fh, hdr_buf, RT_JPG_HDR_SCAN_BYTES);
            (void)me_plt_fsys_close(fh);
            if (got < 64) continue;
            if ((uint32_t)got > RT_JPG_HDR_SCAN_BYTES) got = (int32_t)RT_JPG_HDR_SCAN_BYTES;

            rt_del_item_t cand;
            if (rt_parse_jpg_ograw_tag(hdr_buf, (uint32_t)got, &cand)) {
                cand.drv            = drv;
                cand.slot           = slot;
                cand.usb_was_online = (uint8_t)rt_usb_ssd_active_for_slot(slot);
                cand.retries        = 0u;
                rt_del_stash_append(jpath, &cand);
            }
        }
    }

    (void)rt_sys3(RT_NR_MUNMAP, page, 4096L, 0L);
}

static int rt_del_queue_push(const rt_del_item_t *item) {
    /* Try to allocate 512-entry mmap queue outside spinlock if queue looks empty */
    rt_del_item_t *new_map    = NULL;
    uint32_t       new_cap    = 0u;
    int            tried_mmap = 0;
    if (__atomic_load_n(&g_rt.del_q_count, __ATOMIC_ACQUIRE) == 0u) {
        tried_mmap = 1;
        size_t bytes = (size_t)RT_DEL_Q_MMAP_CAP * sizeof(rt_del_item_t);
        long p = rt_sys6(RT_NR_MMAP, 0L, (long)bytes, RT_PROT_RW, RT_MAP_PRIV_ANON, -1L, 0L);
        if (p != 0L && (uint64_t)p < (uint64_t)(-4095LL)) {
            new_map = (rt_del_item_t *)(uintptr_t)p;
            new_cap = RT_DEL_Q_MMAP_CAP;
        }
    }

    int pushed = 0;
    for (;;) {
        while (__atomic_exchange_n(&g_rt.job_lock, 1u, __ATOMIC_ACQUIRE) != 0u) {
            /* spin */
        }
        if (!g_rt.del_q_buf && !new_map && !tried_mmap) {
            /* Worker drained queue to 0 between pre-check and lock acquisition:
             * unlock, perform one mmap attempt outside spinlock, and re-acquire. */
            __atomic_store_n(&g_rt.job_lock, 0u, __ATOMIC_RELEASE);
            tried_mmap = 1;
            size_t bytes = (size_t)RT_DEL_Q_MMAP_CAP * sizeof(rt_del_item_t);
            long p = rt_sys6(RT_NR_MMAP, 0L, (long)bytes, RT_PROT_RW, RT_MAP_PRIV_ANON, -1L, 0L);
            if (p != 0L && (uint64_t)p < (uint64_t)(-4095LL)) {
                new_map = (rt_del_item_t *)(uintptr_t)p;
                new_cap = RT_DEL_Q_MMAP_CAP;
            }
            continue;
        }
        if (!g_rt.del_q_buf) {
            if (new_map) {
                g_rt.del_q_buf     = new_map;
                g_rt.del_q_cap     = new_cap;
                g_rt.del_q_is_mmap = 1u;
                g_rt.del_q_head    = 0u;
                g_rt.del_q_tail    = 0u;
                new_map            = NULL;
            } else {
                g_rt.del_q_buf     = g_rt.del_q_static;
                g_rt.del_q_cap     = RT_DEL_Q_STATIC_CAP;
                g_rt.del_q_is_mmap = 0u;
                g_rt.del_q_head    = 0u;
                g_rt.del_q_tail    = 0u;
            }
        }
        if (g_rt.del_q_count < g_rt.del_q_cap) {
            s1c_memcpy(&g_rt.del_q_buf[g_rt.del_q_tail], item, sizeof(*item));
            g_rt.del_q_tail = (g_rt.del_q_tail + 1u) % g_rt.del_q_cap;
            g_rt.del_q_count++;
            pushed = 1;
        }
        __atomic_store_n(&g_rt.job_lock, 0u, __ATOMIC_RELEASE);
        break;
    }

    if (new_map) {
        size_t bytes = (size_t)new_cap * sizeof(rt_del_item_t);
        (void)rt_sys3(RT_NR_MUNMAP, (long)(uintptr_t)new_map, (long)bytes, 0L);
    }
    return pushed;
}

static int rt_verify_sraw_identity(const char *target_dir, const rt_del_item_t *it) {
    /* <drv>:/SONY_RAW/CDNGxxxx/Cxxxx.SRAW */
    char sraw_path[64];
    s1c_memcpy(sraw_path, target_dir, 20u);
    sraw_path[20] = '/';
    sraw_path[21] = 'C';
    s1c_memcpy(sraw_path + 22u, it->rel_dir + 13u, 4u);
    s1c_memcpy(sraw_path + 26u, ".SRAW", 6u);

    void *fh = NULL;
    if (me_plt_fsys_open(sraw_path, &fh, RT_FSYS_O_RDONLY) != 0 || !fh)
        return 0;
    int rd_ok = rt_fsys_read_exact(fh, g_rt.io_buf, 512u);
    (void)me_plt_fsys_close(fh);
    if (!rd_ok) return 0;

    static const char k_magic[8] = { 'A','7','M','4','S','R','A','W' };
    if (!s1c_memeq(g_rt.io_buf, k_magic, 8u)) return 0;
    uint64_t disk_uid = rt_rd64(g_rt.io_buf + 364u);
    return (disk_uid != 0ULL && disk_uid == it->clip_uid) ? 1 : 0;
}

static int rt_verify_dng_identity(const char *target_dir, const rt_del_item_t *it) {
    /* <drv>:/SONY_RAW/CDNGxxxx/F0000001.DNG */
    char dng_path[64];
    s1c_memcpy(dng_path, target_dir, 20u);
    s1c_memcpy(dng_path + 20u, "/F0000001.DNG", 14u);

    void *fh = NULL;
    if (me_plt_fsys_open(dng_path, &fh, RT_FSYS_O_RDONLY) != 0 || !fh)
        return 0;
    int rd_ok = rt_fsys_read_exact(fh, g_rt.io_buf, RT_DNG_HDR_BYTES);
    (void)me_plt_fsys_close(fh);
    if (!rd_ok) return 0;

    const uint8_t *hb = g_rt.io_buf;
    if (hb[0] != 'I' || hb[1] != 'I' || rt_rd16(hb + 2u) != 42u)
        return 0;
    uint32_t ifd_off = rt_rd32(hb + 4u);
    if (ifd_off < 8u || ifd_off > RT_DNG_HDR_BYTES - 2u)
        return 0;
    uint32_t nent = (uint32_t)rt_rd16(hb + ifd_off);
    if (nent == 0u || nent > (RT_DNG_HDR_BYTES - 2u - ifd_off) / 12u)
        return 0;

    static const char k_sw[13] = { 'I','L','C','E','-','7','M','4',' ','C','D','N','G' };
    int sw_ok = 0;
    int dt_ok = 0;
    for (uint32_t i = 0u; i < nent; i++) {
        const uint8_t *e = hb + ifd_off + 2u + i * 12u;
        uint16_t tag   = rt_rd16(e + 0u);
        uint16_t type  = rt_rd16(e + 2u);
        uint32_t count = rt_rd32(e + 4u);
        if (tag == 0x0131u && type == 2u && count >= 13u && count <= 64u) {
            uint32_t off = rt_rd32(e + 8u);
            if (off <= RT_DNG_HDR_BYTES - 13u && s1c_memeq(hb + off, k_sw, 13u)) {
                if (count == 13u || (off + 13u < RT_DNG_HDR_BYTES && hb[off + 13u] == '\0')) {
                    sw_ok = 1;
                }
            }
        } else if (tag == 0x0132u && type == 2u && count >= 19u && count <= 32u) {
            uint32_t off = rt_rd32(e + 8u);
            if (off <= RT_DNG_HDR_BYTES - 19u) {
                char dt14[16];
                if (rt_parse_dng_datetime_14((const char *)(hb + off), dt14) &&
                    s1c_memeq(dt14, it->dng_sig, 14u)) {
                    dt_ok = 1;
                }
            }
        }
    }
    return (sw_ok && dt_ok) ? 1 : 0;
}

static int rt_is_safe_child_name(const char *name) {
    if (!name || name[0] == '\0') return 0;
    size_t n = 0u;
    while (name[n] != '\0') {
        char c = name[n];
        if (c == '/' || c == '\\' || c == ':') return 0;
        if (n >= 127u) return 0;
        n++;
    }
    return 1;
}

static int rt_should_abort_delete(void) {
    if (rt_should_abort_io()) return 1;
    if (usb_ap_is_stock_movie_recording() != 0) return 1;
    return 0;
}

static int rt_process_delete_one(const rt_del_item_t *it) {
    if (!it) return RT_ERR_DEL_IDENTITY;
    if ((it->drv != 'B' && it->drv != 'C') ||
        !rt_is_valid_raw_dir_rel(it->rel_dir, rt_strlen(it->rel_dir)) ||
        (it->kind != (uint8_t)'S' && it->kind != (uint8_t)'D')) {
        __atomic_add_fetch(&g_rt.del_identity_rejects, 1u, __ATOMIC_RELAXED);
        return RT_ERR_DEL_IDENTITY;
    }

    if (rt_should_abort_delete()) {
        __atomic_add_fetch(&g_rt.del_aborted_count, 1u, __ATOMIC_RELAXED);
        return RT_ERR_DEL_ABORTED;
    }

    rt_resolve_dyn_apis();

    int hold_usb_busy = rt_usb_ssd_active_for_slot(it->slot & 1u);
    if (hold_usb_busy) {
        rt_usb_ssd_set_rec_busy(1);
    }

    char target_dir[24];
    target_dir[0] = it->drv;
    target_dir[1] = ':';
    target_dir[2] = '/';
    s1c_memcpy(target_dir + 3u, it->rel_dir, 17u);
    target_dir[20] = '\0';

    int id_ok = (it->kind == (uint8_t)'S')
              ? rt_verify_sraw_identity(target_dir, it)
              : rt_verify_dng_identity(target_dir, it);
    if (!id_ok) {
        __atomic_add_fetch(&g_rt.del_identity_rejects, 1u, __ATOMIC_RELAXED);
        if (hold_usb_busy) rt_usb_ssd_set_rec_busy(0);
        return RT_ERR_DEL_IDENTITY;
    }

    if (rt_should_abort_delete()) {
        __atomic_add_fetch(&g_rt.del_aborted_count, 1u, __ATOMIC_RELAXED);
        if (hold_usb_busy) rt_usb_ssd_set_rec_busy(0);
        return RT_ERR_DEL_ABORTED;
    }

    char pattern[28];
    s1c_memcpy(pattern, target_dir, 20u);
    pattern[20] = '/';
    pattern[21] = '*';
    pattern[22] = '\0';

    /* [H9] Identity anchor basename (unlinked STRICTLY LAST so an aborted delete stays retryable) */
    char anchor_name[16];
    if (it->kind == (uint8_t)'S') {
        anchor_name[0] = 'C';
        s1c_memcpy(anchor_name + 1u, it->rel_dir + 13u, 4u);
        s1c_memcpy(anchor_name + 5u, ".SRAW", 6u);
    } else {
        s1c_memcpy(anchor_name, "F0000001.DNG", 13u);
    }

    uint32_t buf_cap = RT_IO_STATIC_BYTES;
    uint8_t *find_buf = rt_io_buf_acquire(&buf_cap);
    int aborted    = 0;
    int had_subdir = 0;
    int remove_err = 0;
    int find_err   = 0;

    /* [H9] Pass 1: Pre-scan directory to verify ZERO unexpected subdirectories BEFORE unlinking ANY file! */
    int32_t frc = me_plt_fsys_find_first(pattern, RT_FSYS_FIND_ATTR_ALL, find_buf);
    if (frc != 0) {
        find_err = 1;
    } else {
        uint32_t scanned = 0u;
        while (frc == 0) {
            if ((scanned & RT_DEL_ABORT_CHECK_MASK) == 0u && rt_should_abort_delete()) {
                aborted = 1;
                break;
            }
            const char *ename = *(const char * const *)find_buf;
            uint8_t     attr  = find_buf[0x26u];
            if (ename && ename[0] != '\0') {
                int is_dot    = (ename[0] == '.' && ename[1] == '\0');
                int is_dotdot = (ename[0] == '.' && ename[1] == '.' && ename[2] == '\0');
                if (!is_dot && !is_dotdot) {
                    if ((attr & RT_FSYS_ATTR_DIR) != 0u || !rt_is_safe_child_name(ename)) {
                        had_subdir = 1;
                        __atomic_add_fetch(&g_rt.del_subdir_rejects, 1u, __ATOMIC_RELAXED);
                        break;
                    }
                    scanned++;
                }
            }
            frc = me_plt_fsys_find_next(find_buf);
        }
        if (g_rt.fn_fsys_find_close) {
            (void)g_rt.fn_fsys_find_close(find_buf);
        }
    }

    /* [H9] Pass 2: Unlink all non-anchor files first, then unlink identity anchor LAST! */
    if (!aborted && !had_subdir && !find_err) {
        int saw_anchor = 0;
        char anchor_path[160];
        anchor_path[0] = '\0';

        frc = me_plt_fsys_find_first(pattern, RT_FSYS_FIND_ATTR_ALL, find_buf);
        if (frc != 0) {
            find_err = 1;
        } else {
            uint32_t seen_files = 0u;
            char dir_slash[24];
            s1c_memcpy(dir_slash, target_dir, 20u);
            dir_slash[20] = '/';
            dir_slash[21] = '\0';

            while (frc == 0) {
                if ((seen_files & RT_DEL_ABORT_CHECK_MASK) == 0u && rt_should_abort_delete()) {
                    aborted = 1;
                    break;
                }
                const char *ename = *(const char * const *)find_buf;
                uint8_t     attr  = find_buf[0x26u];
                if (ename && ename[0] != '\0') {
                    int is_dot    = (ename[0] == '.' && ename[1] == '\0');
                    int is_dotdot = (ename[0] == '.' && ename[1] == '.' && ename[2] == '\0');
                    if (!is_dot && !is_dotdot) {
                        if ((attr & RT_FSYS_ATTR_DIR) != 0u || !rt_is_safe_child_name(ename)) {
                            had_subdir = 1;
                            __atomic_add_fetch(&g_rt.del_subdir_rejects, 1u, __ATOMIC_RELAXED);
                            break;
                        }
                        if (rt_streq_ci(ename, anchor_name)) {
                            rt_join_path(dir_slash, ename, anchor_path, sizeof(anchor_path));
                            saw_anchor = 1;
                        } else {
                            char fpath[160];
                            rt_join_path(dir_slash, ename, fpath, sizeof(fpath));
                            if (fpath[0] != '\0' && me_plt_fsys_remove(fpath) == 0) {
                                __atomic_add_fetch(&g_rt.del_files_removed, 1u, __ATOMIC_RELAXED);
                            } else {
                                remove_err = 1;
                            }
                            seen_files++;
                        }
                    }
                }
                frc = me_plt_fsys_find_next(find_buf);
            }
            /* Always close search handle if backend provides Fsys_FindClose (stock PrFILE2 stores
             * PF_DSTAT inline in the 0xc28 B buffer and has no Fsys_FindClose export). */
            if (g_rt.fn_fsys_find_close) {
                (void)g_rt.fn_fsys_find_close(find_buf);
            }
        }

        if (!aborted && !had_subdir && !find_err && !remove_err && saw_anchor) {
            if (rt_should_abort_delete()) {
                aborted = 1;
            } else if (anchor_path[0] != '\0' && me_plt_fsys_remove(anchor_path) == 0) {
                __atomic_add_fetch(&g_rt.del_files_removed, 1u, __ATOMIC_RELAXED);
            } else {
                remove_err = 1;
            }
        }
    }
    rt_io_buf_release(find_buf, buf_cap);

    int rc;
    if (aborted) {
        __atomic_add_fetch(&g_rt.del_aborted_count, 1u, __ATOMIC_RELAXED);
        rc = RT_ERR_DEL_ABORTED;
    } else if (had_subdir) {
        rc = RT_ERR_DEL_SUBDIR;
    } else if (find_err || remove_err) {
        rc = RT_ERR_DEL_FSYS;
    } else if (me_plt_fsys_rmdir(target_dir) == 0) {
        __atomic_add_fetch(&g_rt.del_folders_removed, 1u, __ATOMIC_RELAXED);
        rc = RT_OK;
    } else {
        rc = RT_ERR_DEL_FSYS;
    }

    if (hold_usb_busy) {
        rt_usb_ssd_set_rec_busy(0);
    }
    return rc;
}

/* =========================================================================
 * 9. Worker Execution, Lazy Spawn, Hook Entries & Power-Off Quiesce
 * ========================================================================= */
static void rt_wake_worker(void) {
    __atomic_add_fetch(&g_rt.wake_seq, 1u, __ATOMIC_ACQ_REL);
    (void)rt_sys6(RT_NR_FUTEX, (long)&g_rt.wake_seq, RT_FUTEX_WAKE_PRIVATE, 1L, 0L, 0L, 0L);
}

__attribute__((visibility("default")))
int raw_thumb_worker_process_one(void) {
    /* Dekker SEQ_CST handshake with raw_thumb_quiesce_for_power_off() */
    if (__atomic_load_n(&g_rt.quiescing, __ATOMIC_SEQ_CST) != 0u)
        return 0;
    __atomic_store_n(&g_rt.worker_busy, 1u, __ATOMIC_SEQ_CST);
    if (__atomic_load_n(&g_rt.quiescing, __ATOMIC_SEQ_CST) != 0u) {
        __atomic_store_n(&g_rt.worker_busy, 0u, __ATOMIC_SEQ_CST);
        return 0;
    }

    /* [M6] Post-resume USB-SSD mount deferral: if we just resumed from Warm Suspend and
     * the next queued item targets an enabled USB-SSD slot that is not mounted yet, defer
     * cleanly (without popping or failing it) until USB_SSD_CMD_RESUME remounts the drive! */
    if (__atomic_load_n(&g_rt.post_resume_wait, __ATOMIC_ACQUIRE) != 0u) {
        int     peek_any  = 0;
        uint8_t peek_slot = 0u;
        char    peek_drv  = '\0';
        while (__atomic_exchange_n(&g_rt.job_lock, 1u, __ATOMIC_ACQUIRE) != 0u) {
            /* spin */
        }
        if (g_rt.has_pending != 0u) {
            peek_any  = 1;
            peek_slot = g_rt.pending.target_slot & 1u;
            peek_drv  = g_rt.pending.clip_dir[0];
        } else if (g_rt.del_q_count != 0u && g_rt.del_q_buf) {
            peek_any  = 1;
            peek_slot = g_rt.del_q_buf[g_rt.del_q_head].slot & 1u;
            peek_drv  = g_rt.del_q_buf[g_rt.del_q_head].drv;
        }
        __atomic_store_n(&g_rt.job_lock, 0u, __ATOMIC_RELEASE);

        if (!peek_any) {
            __atomic_store_n(&g_rt.post_resume_wait, 0u, __ATOMIC_RELEASE);
            __atomic_store_n(&g_rt.resume_deadline_ticks, 0u, __ATOMIC_RELEASE);
            __atomic_store_n(&g_rt.worker_busy, 0u, __ATOMIC_SEQ_CST);
            return 0;
        }
        if (rt_usb_ssd_slot_waiting_mount(peek_slot, peek_drv)) {
            uint32_t rem = __atomic_load_n(&g_rt.resume_deadline_ticks, __ATOMIC_ACQUIRE);
            if (rem > 0u) {
                __atomic_store_n(&g_rt.resume_deadline_ticks, rem - 1u, __ATOMIC_RELEASE);
                __atomic_store_n(&g_rt.worker_busy, 0u, __ATOMIC_SEQ_CST);
                return 0;
            }
            __atomic_store_n(&g_rt.post_resume_wait, 0u, __ATOMIC_RELEASE);
        } else {
            __atomic_store_n(&g_rt.post_resume_wait, 0u, __ATOMIC_RELEASE);
            __atomic_store_n(&g_rt.resume_deadline_ticks, 0u, __ATOMIC_RELEASE);
        }
    }

    /* Pop pending thumbnail job (priority 1) OR pending linked-delete item (priority 2) */
    int            have_thumb = 0;
    int            have_del   = 0;
    rt_del_item_t *free_q_ptr = NULL;
    size_t         free_q_len = 0u;

    while (__atomic_exchange_n(&g_rt.job_lock, 1u, __ATOMIC_ACQUIRE) != 0u) {
        /* spin */
    }
    if (g_rt.has_pending != 0u) {
        s1c_memcpy(&g_rt.active_job, &g_rt.pending, sizeof(g_rt.active_job));
        g_rt.has_pending = 0u;
        have_thumb = 1;
    } else if (g_rt.del_q_count != 0u && g_rt.del_q_buf && !rt_should_abort_delete()) {
        s1c_memcpy(&g_rt.del_active, &g_rt.del_q_buf[g_rt.del_q_head], sizeof(g_rt.del_active));
        g_rt.del_q_head = (g_rt.del_q_head + 1u) % g_rt.del_q_cap;
        g_rt.del_q_count--;
        have_del = 1;
        if (g_rt.del_q_count == 0u) {
            if (g_rt.del_q_is_mmap) {
                free_q_ptr = g_rt.del_q_buf;
                free_q_len = (size_t)g_rt.del_q_cap * sizeof(rt_del_item_t);
            }
            g_rt.del_q_buf     = NULL;
            g_rt.del_q_cap     = 0u;
            g_rt.del_q_head    = 0u;
            g_rt.del_q_tail    = 0u;
            g_rt.del_q_is_mmap = 0u;
        }
    }
    __atomic_store_n(&g_rt.job_lock, 0u, __ATOMIC_RELEASE);

    if (free_q_ptr) {
        (void)rt_sys3(RT_NR_MUNMAP, (long)(uintptr_t)free_q_ptr, (long)free_q_len, 0L);
    }

    if (!have_thumb && !have_del) {
        __atomic_store_n(&g_rt.worker_busy, 0u, __ATOMIC_SEQ_CST);
        return 0;
    }

    if (have_del) {
        int drc = rt_process_delete_one(&g_rt.del_active);
        /* [H9] Re-enqueue aborted folder deletes (with anchor intact!) up to RT_DEL_MAX_RETRIES */
        if (drc == RT_ERR_DEL_ABORTED && g_rt.del_active.retries < RT_DEL_MAX_RETRIES) {
            g_rt.del_active.retries++;
            (void)rt_del_queue_push(&g_rt.del_active);
        }
        __atomic_store_n(&g_rt.last_error, (int32_t)drc, __ATOMIC_RELEASE);
        __atomic_store_n(&g_rt.worker_busy, 0u, __ATOMIC_SEQ_CST);
        return 1;
    }

    /* [H8 handoff] Mainline clears cdng_rec_thread_alive = 0 AFTER cdng_on_clip_finished_hook()
     * returns. If the worker wakes inside that <1 ms return window (thread_alive != 0 while
     * cdng_rec_active == 0 and state <= 1), briefly wait up to ~100 ms before aborting! */
    if (__atomic_load_n(&cdng_rec_thread_alive, __ATOMIC_ACQUIRE) != 0u &&
        __atomic_load_n(&cdng_rec_active, __ATOMIC_ACQUIRE) == 0u &&
        __atomic_load_n(&cdng_rec_state_val, __ATOMIC_ACQUIRE) <= 1u &&
        __atomic_load_n(&g_rt.quiescing, __ATOMIC_ACQUIRE) == 0u) {
        for (uint32_t w = 0u; w < 100u; w++) {
            if (__atomic_load_n(&cdng_rec_thread_alive, __ATOMIC_ACQUIRE) == 0u ||
                __atomic_load_n(&cdng_rec_active, __ATOMIC_ACQUIRE) != 0u ||
                __atomic_load_n(&cdng_rec_state_val, __ATOMIC_ACQUIRE) > 1u ||
                __atomic_load_n(&g_rt.quiescing, __ATOMIC_ACQUIRE) != 0u) {
                break;
            }
            s1c_sleep_us(1000u);
        }
    }

    /* Rapid re-REC guard: NEVER starve a newly started high-bitrate RAW recording! */
    if (rt_should_abort_io()) {
        int32_t aerr = __atomic_load_n(&g_rt.quiescing, __ATOMIC_ACQUIRE)
                     ? RT_ERR_QUIESCING : RT_ERR_SKIP_REREC;
        if (aerr == RT_ERR_SKIP_REREC) {
            __atomic_add_fetch(&g_rt.skip_rerec_count, 1u, __ATOMIC_RELAXED);
        }
        __atomic_store_n(&g_rt.last_error, aerr, __ATOMIC_RELEASE);
        __atomic_store_n(&g_rt.worker_busy, 0u, __ATOMIC_SEQ_CST);
        return 1;
    }

    rt_resolve_dyn_apis();

    const raw_thumb_job_t *job = &g_rt.active_job;
    uint8_t slot = job->target_slot & 1u;
    int is_usb = rt_usb_ssd_active_for_slot(slot);
    uint8_t slot_flags = (uint8_t)((slot == 0u ? ME_DBL_RTSLOT_SLOT1 : ME_DBL_RTSLOT_SLOT2)
                                   | (is_usb ? ME_DBL_RTSLOT_USB_SSD : 0u));

    int hold_usb_busy = is_usb;
    if (hold_usb_busy) {
        rt_usb_ssd_set_rec_busy(1);
    }

    rt_local_time_t ltm;
    s1c_memzero(&ltm, sizeof(ltm));
    int rc = rt_stage_frame0_input(job, slot_flags, &ltm);
    if (rc == RT_OK) {
        rc = rt_rpc_raw_thumb();
    }
    /* Always remove staged RAW input immediately after RPC */
    s1c_unlink_vfs(ME_DBL_RAW_THUMB_IN);

    if (rc == RT_OK && rt_should_abort_io()) {
        rc = __atomic_load_n(&g_rt.quiescing, __ATOMIC_ACQUIRE)
           ? RT_ERR_QUIESCING : RT_ERR_SKIP_REREC;
    }

    if (rc == RT_OK) {
        char drv = job->clip_dir[0];
        if (drv >= 'a' && drv <= 'z') drv = (char)(drv - ('a' - 'A'));
        if (drv < 'A' || drv > 'Z') drv = s1c_slot_drive(slot);
        uint32_t media_id = (slot == 0u) ? RT_MEDIA_SLOT1 : RT_MEDIA_SLOT2;

        uint32_t folder_no = 0u, file_num = 0u;
        char dir_prefix[48];
        char final_base[16];
        char final_path[ME_DBL_PATH_MAX];
        if (drv < 'A' || drv > 'Z' ||
            !rt_alloc_dcf_target(drv, media_id, &folder_no, &file_num,
                                 dir_prefix, final_base, final_path)) {
            rc = RT_ERR_DCF_ALLOC;
        } else {
            uint32_t written_bytes = 0u;
            rc = rt_copy_vfs_to_fsys_atomic(ME_DBL_RAW_THUMB_OUT, dir_prefix,
                                            final_base, &written_bytes);
            if (rc == RT_OK) {
                uint32_t new_uid = 0u;
                rc = rt_register_sidb_and_dcf(media_id, &ltm, folder_no, file_num,
                                              final_path, written_bytes,
                                              g_rt.rpc_resp.out_width,
                                              g_rt.rpc_resp.out_height,
                                              g_rt.rpc_resp.exif_orient,
                                              &new_uid);
                if (rc == RT_OK) {
                    __atomic_store_n(&g_rt.last_uid,       new_uid,   __ATOMIC_RELEASE);
                    __atomic_store_n(&g_rt.last_folder_no, folder_no, __ATOMIC_RELEASE);
                    __atomic_store_n(&g_rt.last_file_num,  file_num,  __ATOMIC_RELEASE);
                    __atomic_add_fetch(&g_rt.success_count, 1u, __ATOMIC_RELAXED);
                }
            }
        }
    }
    if (rc == RT_ERR_SKIP_REREC) {
        __atomic_add_fetch(&g_rt.skip_rerec_count, 1u, __ATOMIC_RELAXED);
    }

    /* Guaranteed cleanup on EVERY exit path */
    s1c_unlink_vfs(ME_DBL_RAW_THUMB_IN);
    s1c_unlink_vfs(ME_DBL_RAW_THUMB_OUT);
    if (hold_usb_busy) {
        rt_usb_ssd_set_rec_busy(0);
    }
    __atomic_store_n(&g_rt.last_error, (int32_t)rc, __ATOMIC_RELEASE);
    __atomic_store_n(&g_rt.worker_busy, 0u, __ATOMIC_SEQ_CST);
    return 1;
}

static void *raw_thumb_worker_fn(void *arg) {
    (void)arg;
    /* Pin to CPUs 0..2 (never touch RT CPU 3!) and nice +10 */
    uint64_t cpu_mask = 0x7ULL;
    (void)rt_sys3(RT_NR_SCHED_SETAFFINITY, 0L, (long)sizeof(cpu_mask), (long)&cpu_mask);
    (void)rt_sys3(RT_NR_SETPRIORITY, 0L, 0L, 10L);

    for (;;) {
        uint32_t seen = __atomic_load_n(&g_rt.wake_seq, __ATOMIC_ACQUIRE);
        if (raw_thumb_worker_process_one())
            continue;
        /* Bounded 250 ms retry sleep ONLY when queued work is actively deferred (REC or
         * post-resume USB-SSD mount wait); strictly 0 Hz infinite FUTEX_WAIT when idle/quiescing! */
        int need_retry_sleep = (__atomic_load_n(&g_rt.quiescing, __ATOMIC_ACQUIRE) == 0u &&
                                (__atomic_load_n(&g_rt.del_q_count, __ATOMIC_ACQUIRE) != 0u ||
                                 (__atomic_load_n(&g_rt.has_pending, __ATOMIC_ACQUIRE) != 0u &&
                                  __atomic_load_n(&g_rt.post_resume_wait, __ATOMIC_ACQUIRE) != 0u)))
                             ? 1 : 0;
        if (need_retry_sleep) {
            struct {
                int64_t tv_sec;
                int64_t tv_nsec;
            } fts;
            fts.tv_sec  = 0;
            fts.tv_nsec = 250000000LL; /* 250 ms */
            (void)rt_sys6(RT_NR_FUTEX, (long)&g_rt.wake_seq, RT_FUTEX_WAIT_PRIVATE,
                          (long)seen, (long)&fts, 0L, 0L);
        } else {
            /* 0 Hz idle sleep until next clip finishes */
            (void)rt_sys6(RT_NR_FUTEX, (long)&g_rt.wake_seq, RT_FUTEX_WAIT_PRIVATE,
                          (long)seen, 0L, 0L, 0L);
        }
    }
    return NULL;
}

static void rt_ensure_worker_started(void) {
    if (__atomic_load_n(&g_rt.worker_started, __ATOMIC_ACQUIRE))
        return;
    uint32_t expected = 0u;
    if (!__atomic_compare_exchange_n(&g_rt.worker_started, &expected, 1u,
                                     0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
        return;
    }
    rt_pthread_create_fn pcreate = (rt_pthread_create_fn)me_plt_dlsym(0, "pthread_create");
    rt_pthread_detach_fn pdetach = (rt_pthread_detach_fn)me_plt_dlsym(0, "pthread_detach");
    if (!pcreate) {
        __atomic_store_n(&g_rt.worker_started, 0u, __ATOMIC_RELEASE);
        return;
    }
    uint64_t tid = 0ULL;
    if (pcreate(&tid, NULL, raw_thumb_worker_fn, NULL) == 0) {
        if (pdetach) pdetach(tid);
    } else {
        __atomic_store_n(&g_rt.worker_started, 0u, __ATOMIC_RELEASE);
    }
}

/* Mainline PH[26] `cdng_on_clip_finished_hook` (`0x93be5cc`) replacement target.
 * Non-blocking: snapshots state+exif under lock, lazily spawns worker, wakes futex. */
__attribute__((visibility("default")))
void raw_thumb_on_clip_finished_hook(const void *state_p, const void *exif_p, int final_err) {
    __atomic_add_fetch(&g_rt.hook_calls, 1u, __ATOMIC_RELAXED);
    if (!state_p || final_err == RT_CDNG_ENODEV ||
        __atomic_load_n(&g_rt.quiescing, __ATOMIC_ACQUIRE) != 0u) {
        __atomic_add_fetch(&g_rt.filtered_count, 1u, __ATOMIC_RELAXED);
        return;
    }

    const uint8_t *st = (const uint8_t *)state_p;
    uint32_t magic          = rt_rd32(st + RT_ST_OFF_MAGIC);
    uint16_t out_w          = rt_rd16(st + RT_ST_OFF_OUT_W);
    uint16_t out_h          = rt_rd16(st + RT_ST_OFF_OUT_H);
    uint32_t frames_written = rt_rd32(st + RT_ST_OFF_FRAMES_WRITTEN);
    char     dir0           = (char)st[RT_ST_OFF_CLIP_DIR];
    if (magic != RT_CDNG_STATE_MAGIC || frames_written == 0u ||
        out_w == 0u || out_h == 0u || dir0 == '\0') {
        __atomic_add_fetch(&g_rt.filtered_count, 1u, __ATOMIC_RELAXED);
        return;
    }

    while (__atomic_exchange_n(&g_rt.job_lock, 1u, __ATOMIC_ACQUIRE) != 0u) {
        /* tiny snapshot critical section */
    }
    raw_thumb_job_t *j = &g_rt.pending;
    s1c_memzero(j, sizeof(*j));
    j->bit_shift        = st[RT_ST_OFF_BIT_SHIFT];
    j->target_slot      = st[RT_ST_OFF_TARGET_SLOT];
    j->session_compress = st[RT_ST_OFF_SESSION_COMP];
    j->session_res_id   = st[RT_ST_OFF_SESSION_RES_ID];
    j->out_w            = out_w;
    j->out_h            = out_h;
    j->last_canvas_w    = rt_rd16(st + RT_ST_OFF_LAST_CANVAS_W);
    j->last_canvas_h    = rt_rd16(st + RT_ST_OFF_LAST_CANVAS_H);
    j->fps_num          = rt_rd32(st + RT_ST_OFF_FPS_NUM);
    j->fps_den          = rt_rd32(st + RT_ST_OFF_FPS_DEN);
    j->clip_index       = rt_rd32(st + RT_ST_OFF_CLIP_INDEX);
    j->frames_written   = frames_written;
    j->frames_dropped   = rt_rd32(st + RT_ST_OFF_FRAMES_DROPPED);
    j->rec_elapsed_ms   = rt_rd32(st + RT_ST_OFF_REC_ELAPSED_MS);
    rt_strlcpy(j->clip_dir, (const char *)(st + RT_ST_OFF_CLIP_DIR), sizeof(j->clip_dir));

    if (exif_p) {
        const uint8_t *ex = (const uint8_t *)exif_p;
        j->has_exif         = 1u;
        j->rtc_year         = rt_rd16(ex + RT_EX_OFF_RTC_YEAR);
        j->rtc_month        = ex[RT_EX_OFF_RTC_MONTH];
        j->rtc_day          = ex[RT_EX_OFF_RTC_DAY];
        j->rtc_hour         = ex[RT_EX_OFF_RTC_HOUR];
        j->rtc_minute       = ex[RT_EX_OFF_RTC_MINUTE];
        j->rtc_second       = ex[RT_EX_OFF_RTC_SECOND];
        j->rtc_valid        = ex[RT_EX_OFF_RTC_VALID];
        j->rtc_tz_total_min = (int16_t)rt_rd16(ex + RT_EX_OFF_RTC_TZ_MIN);
        j->fno_x100         = rt_rd16(ex + RT_EX_OFF_FNO_X100);
        j->fl_35mm          = rt_rd16(ex + RT_EX_OFF_FL_35MM);
        j->exp_time_num     = rt_rd32(ex + RT_EX_OFF_EXP_NUM);
        j->exp_time_den     = rt_rd32(ex + RT_EX_OFF_EXP_DEN);
        j->iso              = rt_rd32(ex + RT_EX_OFF_ISO);
        j->ev_bias_x10      = (int16_t)rt_rd16(ex + RT_EX_OFF_EV_BIAS_X10);
        j->ev_bias_valid    = ex[RT_EX_OFF_EV_VALID];
        j->exp_program      = ex[RT_EX_OFF_EXP_PROGRAM];
        j->wb_mode          = ex[RT_EX_OFF_WB_MODE];
        j->wb_valid         = ex[RT_EX_OFF_WB_VALID];
        j->lens_attached    = ex[RT_EX_OFF_LENS_ATTACHED];
        j->wb_kelvin        = rt_rd32(ex + RT_EX_OFF_WB_KELVIN);
        j->fl_num           = rt_rd32(ex + RT_EX_OFF_FL_NUM);
        j->fl_den           = rt_rd32(ex + RT_EX_OFF_FL_DEN);
        j->wb_ab            = (int8_t)ex[RT_EX_OFF_WB_AB];
        j->wb_gm            = (int8_t)ex[RT_EX_OFF_WB_GM];
        rt_strlcpy(j->lens_model, (const char *)(ex + RT_EX_OFF_LENS_MODEL), sizeof(j->lens_model));
    }

    g_rt.has_pending = 1u;
    __atomic_add_fetch(&g_rt.pending_seq, 1u, __ATOMIC_RELEASE);
    __atomic_store_n(&g_rt.job_lock, 0u, __ATOMIC_RELEASE);

    rt_ensure_worker_started();
    rt_wake_worker();
}

/* appFw.so:0x03626020 BL hook (`bl mpr::Delete`).
 * Fast-exits on DeleteTarget != 0; otherwise pre-scans ContentsList for OGRAWV1 RAW thumbs
 * and chains verbatim to stock mpr::Delete. */
__attribute__((visibility("default")))
int32_t raw_thumb_pre_delete_hook(uint32_t a0, uint32_t a1, const void *clist,
                                  uint8_t *cancel_flag, uint32_t delete_target) {
    __atomic_add_fetch(&g_rt.del_pre_calls, 1u, __ATOMIC_RELAXED);
    rt_del_stash_release();
    if (delete_target == 0u && clist != NULL &&
        __atomic_load_n(&g_rt.quiescing, __ATOMIC_ACQUIRE) == 0u) {
        rt_scan_delete_candidates(clist);
    }
    return me_plt_mpr_delete(a0, a1, clist, cancel_flag, delete_target);
}

/* [H1] Verify slot's drive is still mounted & <drv>:/DCIM is readable before confirming
 * !rt_fsys_exists(jpg_path), preventing false-positive RAW deletes on USB-SSD unplug / card eject. */
static int rt_is_delete_drive_mounted(char drv, uint8_t slot, uint8_t usb_was_online, void *find_buf) {
    if (drv != 'B' && drv != 'C') return 0;
    if (s1c_slot_drive(slot & 1u) != drv) return 0;
    if (usb_was_online && !rt_usb_ssd_active_for_slot(slot & 1u)) return 0;
    if (!find_buf) return 0;

    char pat[12];
    pat[0] = drv;
    pat[1] = ':';
    pat[2] = '/';
    pat[3] = 'D';
    pat[4] = 'C';
    pat[5] = 'I';
    pat[6] = 'M';
    pat[7] = '/';
    pat[8] = '*';
    pat[9] = '\0';

    int32_t frc = me_plt_fsys_find_first(pat, RT_FSYS_FIND_ATTR_ALL, find_buf);
    if (frc != 0) return 0;
    if (g_rt.fn_fsys_find_close) {
        (void)g_rt.fn_fsys_find_close(find_buf);
    }
    return 1;
}

/* appFw.so:0x03626030 BL hook (`bl 0x035e9bd4`, wait for delete completion event 0x1023).
 * Runs AFTER Sony's mpr::Delete finishes: verifies media remained mounted ([H1]), checks
 * `!rt_fsys_exists(jpg_path)` on every stashed candidate (honoring Protect, Cancel, Read-Only),
 * enqueues confirmed RAW folders to the 0 Hz futex background worker, and unmaps the stash. */
__attribute__((visibility("default")))
uint64_t raw_thumb_post_delete_wait_hook(void *wait_obj) {
    uint64_t ret = rt_stock_delete_wait(wait_obj);
    uint32_t cnt = g_rt.del_stash_cnt;
    if (cnt > 0u && g_rt.del_stash_buf) {
        uint32_t enqueued = 0u;
        if (__atomic_load_n(&g_rt.quiescing, __ATOMIC_ACQUIRE) == 0u) {
            rt_resolve_dyn_apis();
            long probe_page = rt_sys6(RT_NR_MMAP, 0L, 4096L, RT_PROT_RW, RT_MAP_PRIV_ANON, -1L, 0L);
            void *probe_buf = (probe_page != 0L && (uint64_t)probe_page < (uint64_t)(-4095LL))
                            ? (void *)(uintptr_t)probe_page : NULL;
            if (probe_buf) {
                int media_ok = 1;
                uint8_t slot_seen[2] = { 0u, 0u };
                char    slot_drv[2]  = { '\0', '\0' };
                uint8_t slot_usb[2]  = { 0u, 0u };
                for (uint32_t i = 0u; i < cnt; i++) {
                    const rt_del_item_t *it = &g_rt.del_stash_buf[i].item;
                    uint8_t s = it->slot & 1u;
                    if (!slot_seen[s]) {
                        slot_seen[s] = 1u;
                        slot_drv[s]  = it->drv;
                        slot_usb[s]  = it->usb_was_online;
                        if (!rt_is_delete_drive_mounted(it->drv, s, it->usb_was_online, probe_buf)) {
                            media_ok = 0;
                            break;
                        }
                    } else if (slot_drv[s] != it->drv) {
                        if (!rt_is_delete_drive_mounted(it->drv, s, it->usb_was_online, probe_buf)) {
                            media_ok = 0;
                            break;
                        }
                    }
                }
                if (media_ok) {
                    uint32_t confirmed_cnt = 0u;
                    for (uint32_t i = 0u; i < cnt; i++) {
                        rt_del_stash_ent_t *ent = &g_rt.del_stash_buf[i];
                        if (rt_fsys_exists(ent->jpg_path)) {
                            __atomic_add_fetch(&g_rt.del_skipped_still_exists, 1u, __ATOMIC_RELAXED);
                            continue;
                        }
                        ent->jpg_path[0] = '\0';
                        confirmed_cnt++;
                    }
                    if (confirmed_cnt > 0u) {
                        for (uint8_t s = 0u; s < 2u; s++) {
                            if (slot_seen[s] &&
                                !rt_is_delete_drive_mounted(slot_drv[s], s, slot_usb[s], probe_buf)) {
                                media_ok = 0;
                                break;
                            }
                        }
                    }
                    if (media_ok && confirmed_cnt > 0u) {
                        for (uint32_t i = 0u; i < cnt; i++) {
                            const rt_del_stash_ent_t *ent = &g_rt.del_stash_buf[i];
                            if (ent->jpg_path[0] != '\0') continue;
                            if (rt_del_queue_push(&ent->item)) {
                                __atomic_add_fetch(&g_rt.del_confirmed_total, 1u, __ATOMIC_RELAXED);
                                enqueued++;
                            }
                        }
                    }
                }
                (void)rt_sys3(RT_NR_MUNMAP, probe_page, 4096L, 0L);
            }
        }
        rt_del_stash_release();
        if (enqueued > 0u) {
            rt_ensure_worker_started();
            rt_wake_worker();
        }
    } else {
        rt_del_stash_release();
    }
    return ret;
}

/* Bounded Warm-Suspend / Power-Off quiesce (up to 4000 ms), wired into me_dbl_quiesce_for_power_off(). */
__attribute__((visibility("default")))
void raw_thumb_quiesce_for_power_off(void) {
    __atomic_store_n(&g_rt.quiescing, 1u, __ATOMIC_SEQ_CST);
    __atomic_store_n(&g_rt.post_resume_wait, 1u, __ATOMIC_RELEASE);
    for (uint32_t waited = 0u; waited < 400u; waited++) {
        if (__atomic_load_n(&g_rt.worker_busy, __ATOMIC_SEQ_CST) == 0u)
            break;
        s1c_sleep_us(10000u);
    }
}

__attribute__((visibility("default")))
void raw_thumb_resume_from_power_off(void) {
    __atomic_store_n(&g_rt.resume_deadline_ticks, RT_RESUME_WAIT_TICKS, __ATOMIC_RELEASE);
    __atomic_store_n(&g_rt.quiescing, 0u, __ATOMIC_SEQ_CST);
    if (__atomic_load_n(&g_rt.has_pending, __ATOMIC_ACQUIRE) != 0u ||
        __atomic_load_n(&g_rt.del_q_count, __ATOMIC_ACQUIRE) != 0u) {
        rt_wake_worker();
    }
}

__attribute__((visibility("default")))
void raw_thumb_kick_after_usb_resume(void) {
    if (__atomic_load_n(&g_rt.quiescing, __ATOMIC_ACQUIRE) == 0u &&
        (__atomic_load_n(&g_rt.has_pending, __ATOMIC_ACQUIRE) != 0u ||
         __atomic_load_n(&g_rt.del_q_count, __ATOMIC_ACQUIRE) != 0u)) {
        rt_wake_worker();
    }
}

/* =========================================================================
 * 10. Diagnostic Getters (2xASLR Unicorn Verification)
 * ========================================================================= */
__attribute__((visibility("default")))
int32_t raw_thumb_diag_get_last_error(void) {
    return __atomic_load_n(&g_rt.last_error, __ATOMIC_ACQUIRE);
}

__attribute__((visibility("default")))
uint32_t raw_thumb_diag_get_counts(uint32_t which) {
    switch (which) {
    case 0u: return __atomic_load_n(&g_rt.hook_calls, __ATOMIC_ACQUIRE);
    case 1u: return __atomic_load_n(&g_rt.filtered_count, __ATOMIC_ACQUIRE);
    case 2u: return __atomic_load_n(&g_rt.skip_rerec_count, __ATOMIC_ACQUIRE);
    case 3u: return __atomic_load_n(&g_rt.success_count, __ATOMIC_ACQUIRE);
    case 4u: return __atomic_load_n(&g_rt.last_uid, __ATOMIC_ACQUIRE);
    case 5u: return __atomic_load_n(&g_rt.last_folder_no, __ATOMIC_ACQUIRE);
    case 6u: return __atomic_load_n(&g_rt.last_file_num, __ATOMIC_ACQUIRE);
    case 7u: return __atomic_load_n(&g_rt.dcf_update_count, __ATOMIC_ACQUIRE);
    case 8u: return __atomic_load_n(&g_rt.empty_card_init_count, __ATOMIC_ACQUIRE);
    case 9u: return __atomic_load_n(&g_rt.usb_busy_set_count, __ATOMIC_ACQUIRE);
    case 10u: return __atomic_load_n(&g_rt.usb_busy_clear_count, __ATOMIC_ACQUIRE);
    case 11u: return __atomic_load_n(&g_rt.quiescing, __ATOMIC_ACQUIRE);
    case 12u: return __atomic_load_n(&g_rt.worker_busy, __ATOMIC_ACQUIRE);
    case 13u: return __atomic_load_n(&g_rt.has_pending, __ATOMIC_ACQUIRE);
    case 14u: return __atomic_load_n(&g_rt.del_pre_calls, __ATOMIC_ACQUIRE);
    case 15u: return __atomic_load_n(&g_rt.del_stashed_total, __ATOMIC_ACQUIRE);
    case 16u: return __atomic_load_n(&g_rt.del_confirmed_total, __ATOMIC_ACQUIRE);
    case 17u: return __atomic_load_n(&g_rt.del_skipped_still_exists, __ATOMIC_ACQUIRE);
    case 18u: return __atomic_load_n(&g_rt.del_folders_removed, __ATOMIC_ACQUIRE);
    case 19u: return __atomic_load_n(&g_rt.del_files_removed, __ATOMIC_ACQUIRE);
    case 20u: return __atomic_load_n(&g_rt.del_identity_rejects, __ATOMIC_ACQUIRE);
    case 21u: return __atomic_load_n(&g_rt.del_aborted_count, __ATOMIC_ACQUIRE);
    case 22u: return __atomic_load_n(&g_rt.del_q_count, __ATOMIC_ACQUIRE);
    case 23u: return __atomic_load_n(&g_rt.del_subdir_rejects, __ATOMIC_ACQUIRE);
    default: return 0u;
    }
}

#if defined(__clang__) && defined(__aarch64__)
#pragma clang attribute pop
#endif
