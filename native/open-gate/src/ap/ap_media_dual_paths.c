/* GPL-3.0 / Apache-2.0. Freestanding AArch64 dual-path (SD & CFA) scanner/importer
 * for Custom Creative Look (CLOOK), Native 3D-LUT (LUT), and Custom Sound (SOUND).
 *
 * Strict freestanding invariants:
 *   - Compiled with -mgeneral-regs-only -fno-builtin -mno-outline-atomics -mstrict-align
 *   - 0 FP/SIMD, 0 LSE atomics, 0 .data, 0 static pointers in .rodata, 0 relocs (100% ASLR-safe)
 *   - All mutable state in .bss (<= 25 KiB)
 *   - Dynamic drive letter from media_tbl row[+0x19] ('A'..'Z') and media kind from row[+0x1c]
 *     (3 = SD/SDHC/SDXC/Slot2 USB-SSD, 9 = CFexpress Type A / Slot1 USB-SSD).
 *   - PrFILE2 rc == 4 (missing/empty dir or EOF) cleanly advances to next candidate dir;
 *     real I/O errors (rc != 0 && rc != 4, e.g. 0xb card removed) propagate immediately.
 */
#include <stddef.h>
#include <stdint.h>
#include "ap_common_util.h"

extern void *memset(void *, int, size_t);
extern void *memcpy(void *, const void *, size_t);

typedef uint8_t  u8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef uint64_t u64;
typedef int32_t  s32;

/* --------------------------------------------------------------------------
 * External Sony firmware / prebuilt-segment bindings (MOVIE_BINDINGS)
 * -------------------------------------------------------------------------- */
extern s32   mp_fsys_find_first(const char *pat, void *find_info);            /* 0x03724718 */
extern s32   mp_fsys_find_next(void *find_info);                              /* 0x03724748 */
extern s32   mp_fsys_open(const char *path, s32 mode, u64 *out_handle);       /* 0x03724654 */
extern s32   mp_fsys_read(u64 handle, void *buf, u64 len, u64 *out_len);      /* 0x03724688 */
extern s32   mp_fsys_close(u64 handle);                                       /* 0x03724674 */
extern const char *mp_fsys_find_name(const void *find_info);                  /* 0x037247c0 */
extern u64   mp_fsys_find_size(const void *find_info);                        /* 0x037247c8 */
extern u8    mp_fsys_find_attr(const void *find_info);                        /* 0x037247d0 */
extern u64   mp_fsys_find_mtime(const void *find_info);                       /* 0x037247f4 */

extern s32   mp_lut_validate_name(const char *name);                          /* 0x03138f2c */
extern s32   mp_stock_lut_read_file(const u8 *media_tbl, u32 card,
                                    const char *name, void *buf,
                                    u64 max_sz, u64 *out_sz, u8 is_m4root);   /* 0x0313985c */

extern s32   mp_csnd_wav_valid_name(const char *name, u64 len);               /* 0x08f93510 */
extern s32   mp_csnd_ss_valid_name(const char *name, u64 len);                /* 0x08f98564 */
extern s32   mp_csnd_ap_enabled(u32 slot);                                    /* 0x08f92764 */
extern s32   mp_csnd_ap_import_bytes(u32 slot, const char *name, u64 name_len,
                                     const void *buf, u64 len);               /* 0x08f9313c */

extern void *mp_libc_malloc(u64 size);                                        /* 0x017152c0 */
extern void  mp_libc_free(void *ptr);                                         /* 0x01717810 */

/* --------------------------------------------------------------------------
 * Common constants & ABI constants
 * -------------------------------------------------------------------------- */
#define MEDIA_ROW_STRIDE        0x70u
#define MEDIA_OFF_DRIVE         0x19u
#define MEDIA_OFF_KIND          0x1cu
#define MEDIA_KIND_SD           3u
#define MEDIA_KIND_CFA          9u

#define FSYS_RC_OK              0
#define FSYS_RC_INVALID         3
#define FSYS_RC_NOENT_EOF       4

/* Custom Creative Look (p4_library) ABI */
#define P4L_OK                  0
#define P4L_ARGUMENT            (-1401)
#define P4L_BUSY                (-1402)
#define P4L_IO                  (-1403)
#define P4L_CHANGED             (-1405)
#define P4L_LIMIT               (-1406)
#define P4L_CANCELED            (-1410)
#define P4L_NOTFOUND            (-1411)

#define P4L_READ                0u
#define P4L_SCAN                2u
#define P4L_DONE                7u
#define P4L_FAILED              8u

#define CLOOK_MAX_CANDS         256u
#define CLOOK_RAW_DIR_CAP       1024u
#define CLOOK_CAND_STRIDE       0xd8u
#define CLOOK_OFF_BUSY          0x60u
#define CLOOK_OFF_CANCEL        0x64u
#define CLOOK_OFF_STAGE         0x68u
#define CLOOK_OFF_READY         0x6cu
#define CLOOK_OFF_CAND_COUNT    0x70u
#define CLOOK_OFF_SCAN_VALID    0x74u
#define CLOOK_OFF_ERROR         0x78u
#define CLOOK_OFF_CARD_ROW      0x4468u
#define CLOOK_OFF_CANDS         0x44d8u

/* Native 3D-LUT ABI */
#define LUT_MAX_FILES           60u
#define LUT_MAX_BYTES           0x800000ull
#define LUT_RAW_DIR_CAP         4096u

/* Custom Sound ABI */
#define CSND_MAX_ENTRIES        60u
#define CSND_RAW_DIR_CAP        4096u
#define CSND_MAX_WAV_BYTES      0x80000ull
#define CSND_PICKER_BYTES       0x3fe0u
#define CSND_ENTRY_STRIDE       0x110u

#define SS_OK                   0
#define SS_ARG                  1
#define SS_LIMIT                3
#define SS_NOMEM                4
#define SS_DISABLED             6
#define SS_CORRUPT              7
#define SS_IO                   9
#define SS_NOCARD               10

/* --------------------------------------------------------------------------
 * Minimal freestanding memory / ASCII helpers (memset/memcpy from og_util.c)
 * -------------------------------------------------------------------------- */
static int mp_eq(const void *a, const void *b, u32 n) {
    const u8 *p = (const u8 *)a;
    const u8 *q = (const u8 *)b;
    for (u32 i = 0; i < n; i++) {
        if (p[i] != q[i]) return 0;
    }
    return 1;
}

static int mp_is_drive_letter(u8 c) {
    return (c >= (u8)'A' && c <= (u8)'Z');
}

static u8 mp_ascii_lower(u8 c) {
    return (c >= (u8)'A' && c <= (u8)'Z') ? (u8)(c + 0x20u) : c;
}

static int mp_str_eq_ci(const char *a, const char *b, u32 max_n) {
    for (u32 i = 0; i < max_n; i++) {
        u8 ca = (u8)a[i];
        u8 cb = (u8)b[i];
        if (mp_ascii_lower(ca) != mp_ascii_lower(cb)) return 0;
        if (ca == 0u) return 1;
    }
    return 1;
}

static int mp_mem_eq_ci(const char *a, const char *b, u32 n) {
    for (u32 i = 0; i < n; i++) {
        if (mp_ascii_lower((u8)a[i]) != mp_ascii_lower((u8)b[i])) return 0;
    }
    return 1;
}

static s32 mp_strncmp64(const char *a, const char *b) {
    for (u32 i = 0; i < 64u; i++) {
        u8 ca = (u8)a[i];
        u8 cb = (u8)b[i];
        if (ca != cb) return (s32)ca - (s32)cb;
        if (ca == 0u) return 0;
    }
    return 0;
}

static u32 mp_append_cstr(char *dst, u32 pos, u32 cap, const char *src) {
    if (cap == 0u) return 0u;
    while (*src && pos + 1u < cap) {
        dst[pos++] = *src++;
    }
    dst[pos] = '\0';
    return pos;
}

static u32 mp_append_bytes(char *dst, u32 pos, u32 cap, const char *src, u32 n) {
    if (cap == 0u) return 0u;
    for (u32 i = 0; i < n && pos + 1u < cap; i++) {
        dst[pos++] = src[i];
    }
    dst[pos] = '\0';
    return pos;
}

static u8 mp_fname_tag8(const char *s, u32 n) {
    u32 h = 2166136261u;
    for (u32 i = 0; i < n; i++) {
        h ^= (u32)(u8)s[i];
        h *= 16777619u;
    }
    return (u8)((h ^ (h >> 8) ^ (h >> 16) ^ (h >> 24)) & 0xffu);
}

static u32 mp_dir_order(u32 kind, u8 out_dirs[3]) {
    out_dirs[0] = 0u;
    if (kind == MEDIA_KIND_CFA) {
        out_dirs[1] = 2u;
        out_dirs[2] = 1u;
        return 3u;
    }
    out_dirs[1] = 1u;
    return 2u;
}

static void mp_swap_bytes(u8 *a, u8 *b, u32 n) {
    for (u32 i = 0; i < n; i++) {
        u8 t = a[i];
        a[i] = b[i];
        b[i] = t;
    }
}

/* ==========================================================================
 * 1) CUSTOM CREATIVE LOOK (CLOOK)
 * ========================================================================== */

/* Partial ABI view matching p4_library.h (+0x00..+0x5f) */
typedef struct {
    void *opaque;
    s32 (*snapshot)(void *opaque, u8 row[112]);
    s32 (*list)(void *opaque, const char *dir, u32 ordinal, char name[64], u32 *regular);
    s32 (*open)(void *opaque, const char *path, u32 mode, u64 *handle);
    s32 (*read)(void *opaque, u64 handle, void *dst, u32 n, u32 *got);
    s32 (*write)(void *opaque, u64 handle, const void *src, u32 n, u32 *got);
    s32 (*sync)(void *opaque, u64 handle);
    s32 (*close)(void *opaque, u64 handle);
    s32 (*remove_fn)(void *opaque, const char *path);
    s32 (*prepare)(void *opaque);
    s32 (*dirsync)(void *opaque);
    s32 (*canceled)(void *opaque);
} clook_ports_t;

typedef struct {
    char filename[64];
    u8   id[148];
    u32  bytes;
} clook_candidate_t;

_Static_assert(sizeof(clook_ports_t) == 0x60u, "clook_ports_t ABI");
_Static_assert(sizeof(clook_candidate_t) == CLOOK_CAND_STRIDE, "clook_candidate_t ABI");

/* .bss state for CLOOK (~528 B) */
static u8        clook_cand_dir[CLOOK_MAX_CANDS];
static u8        clook_cand_tag[CLOOK_MAX_CANDS];
static uintptr_t clook_scan_ctx;
static u32       clook_scan_count;
static u8        clook_scan_drive;
static u8        clook_scan_valid;

static const char *clook_dir_suffix(u32 dir_id) {
    switch (dir_id) {
        case 0u: return ":/CLOOK/";
        case 2u: return ":/M4ROOT/GENERAL/LUT/";
        default: return ":/PRIVATE/M4ROOT/GENERAL/LUT/";
    }
}

static u32 clook_build_path(u8 drv, u32 dir_id, const char *fname, u32 fn_len,
                            char *buf, u32 buf_cap) {
    if (buf_cap == 0u) return 0u;
    u32 pos = 0u;
    if (pos + 1u < buf_cap) {
        buf[pos++] = (char)drv;
    }
    pos = mp_append_cstr(buf, pos, buf_cap, clook_dir_suffix(dir_id));
    if (fname && fn_len > 0u) {
        pos = mp_append_bytes(buf, pos, buf_cap, fname, fn_len);
    }
    buf[pos] = '\0';
    return pos;
}

static int clook_utf8_valid(const u8 *p, u32 n) {
    u32 at = 0u;
    while (at < n) {
        u32 v = p[at++];
        u32 need = 0u;
        u32 min_cp = 0u;
        if (v < 0x80u) continue;
        if (v >= 0xc2u && v <= 0xdfu) {
            v &= 0x1fu; need = 1u; min_cp = 0x80u;
        } else if (v >= 0xe0u && v <= 0xefu) {
            v &= 0x0fu; need = 2u; min_cp = 0x800u;
        } else if (v >= 0xf0u && v <= 0xf4u) {
            v &= 0x07u; need = 3u; min_cp = 0x10000u;
        } else {
            return 0;
        }
        if (need > n - at) return 0;
        while (need--) {
            u32 x = p[at++];
            if ((x & 0xc0u) != 0x80u) return 0;
            v = (v << 6) | (x & 0x3fu);
        }
        if (v < min_cp || v > 0x10ffffu || (v >= 0xd800u && v <= 0xdfffu)) return 0;
    }
    return 1;
}

static int clook_valid_filename(const char *p, u32 *out_len) {
    u32 n = 0u;
    while (n < 64u && p[n] != '\0') {
        u8 x = (u8)p[n];
        if (x < 32u || x == (u8)'/' || x == (u8)'\\' || x == (u8)':') return 0;
        n++;
    }
    if (n < 6u || n > 63u || p[0] == '.') return 0;
    if (!clook_utf8_valid((const u8 *)p, n)) return 0;
    const u8 *ext = (const u8 *)(p + n - 5u);
    if (ext[0] != (u8)'.' ||
        mp_ascii_lower(ext[1]) != (u8)'j' ||
        mp_ascii_lower(ext[2]) != (u8)'s' ||
        mp_ascii_lower(ext[3]) != (u8)'o' ||
        mp_ascii_lower(ext[4]) != (u8)'n') {
        return 0;
    }
    *out_len = n;
    return 1;
}

static s32 clook_done(u8 *ctx, s32 rc) {
    if (rc < 0) {
        *(u32 *)(ctx + CLOOK_OFF_CAND_COUNT) = 0u;
        *(u32 *)(ctx + CLOOK_OFF_SCAN_VALID) = 0u;
    }
    *(s32 *)(ctx + CLOOK_OFF_ERROR) = rc;
    *(u32 *)(ctx + CLOOK_OFF_STAGE) = (rc < 0) ? P4L_FAILED : P4L_DONE;
    __atomic_store_n((u32 *)(ctx + CLOOK_OFF_BUSY), 0u, __ATOMIC_SEQ_CST);
    return rc;
}

static s32 clook_cardcheck(u8 *ctx) {
    const clook_ports_t *io = (const clook_ports_t *)ctx;
    if (__atomic_load_n((u32 *)(ctx + CLOOK_OFF_CANCEL), __ATOMIC_SEQ_CST)) {
        return P4L_CANCELED;
    }
    if (io->canceled && io->canceled(io->opaque)) {
        return P4L_CANCELED;
    }
    u8 row[112];
    if (!io->snapshot || io->snapshot(io->opaque, row) != 0) {
        return P4L_CHANGED;
    }
    return mp_eq(row, ctx + CLOOK_OFF_CARD_ROW, 112u) ? P4L_OK : P4L_CHANGED;
}

s32 port_clook_library_scan(void *ctx_raw) {
    if (!ctx_raw) return P4L_ARGUMENT;
    u8 *ctx = (u8 *)ctx_raw;
    const clook_ports_t *io = (const clook_ports_t *)ctx;

    u32 expected = 0u;
    if (!__atomic_compare_exchange_n((u32 *)(ctx + CLOOK_OFF_BUSY), &expected, 1u,
                                     0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST)) {
        return P4L_BUSY;
    }

    *(u32 *)(ctx + CLOOK_OFF_CAND_COUNT) = 0u;
    *(u32 *)(ctx + CLOOK_OFF_SCAN_VALID) = 0u;
    *(u32 *)(ctx + CLOOK_OFF_STAGE) = P4L_SCAN;
    clook_scan_valid = 0u;
    clook_scan_count = 0u;

    if (*(u32 *)(ctx + CLOOK_OFF_READY) == 0u) {
        return clook_done(ctx, P4L_ARGUMENT);
    }

    u8 *card_row = ctx + CLOOK_OFF_CARD_ROW;
    if (!io->snapshot || !io->list || io->snapshot(io->opaque, card_row) != 0) {
        return clook_done(ctx, P4L_CHANGED);
    }

    u8 drv = card_row[MEDIA_OFF_DRIVE];
    if (!mp_is_drive_letter(drv)) {
        return clook_done(ctx, P4L_CHANGED);
    }

    s32 rc = clook_cardcheck(ctx);
    if (rc != P4L_OK) {
        return clook_done(ctx, rc);
    }

    u32 kind = ap_util_rd32_le(card_row + MEDIA_OFF_KIND);
    u8 dirs[3];
    u32 ndirs = mp_dir_order(kind, dirs);

    clook_candidate_t *cands = (clook_candidate_t *)(ctx + CLOOK_OFF_CANDS);
    u32 count = 0u;

    for (u32 d = 0u; d < ndirs && count < CLOOK_MAX_CANDS; d++) {
        char dir_path[64];
        (void)clook_build_path(drv, dirs[d], (const char *)0, 0u, dir_path, sizeof(dir_path));

        for (u32 k = 0u; k < CLOOK_RAW_DIR_CAP && count < CLOOK_MAX_CANDS; k++) {
            rc = clook_cardcheck(ctx);
            if (rc != P4L_OK) {
                return clook_done(ctx, rc);
            }

            char name[64];
            u32 regular = 0u;
            memset(name, 0, sizeof(name));

            s32 lrc = io->list(io->opaque, dir_path, k, name, &regular);
            if (lrc == P4L_LIMIT) {
                continue; /* over-length filename: skip entry without aborting entire scan */
            }
            if (lrc < 0) {
                return clook_done(ctx, P4L_IO);
            }
            if (lrc == 0) {
                break; /* missing/empty dir or EOF -> cleanly proceed to next dir */
            }
            name[63] = '\0';

            u32 fn_len = 0u;
            if (!regular || !clook_valid_filename(name, &fn_len)) {
                continue;
            }

            /* Case-insensitive ASCII deduplication (CLOOK/ scanned first -> wins) */
            int dup = 0;
            for (u32 i = 0u; i < count; i++) {
                if (mp_str_eq_ci(cands[i].filename, name, 64u)) {
                    dup = 1;
                    break;
                }
            }
            if (dup) continue;

            clook_candidate_t *e = &cands[count];
            memset(e->filename, 0, 64u);
            memcpy(e->filename, name, fn_len);
            memset(e->id, 0, sizeof(e->id));
            e->bytes = 1u; /* preserve pr35_lut_sd fast-scan ABI */

            clook_cand_dir[count] = dirs[d];
            clook_cand_tag[count] = mp_fname_tag8(name, fn_len);
            count++;
            *(u32 *)(ctx + CLOOK_OFF_CAND_COUNT) = count;
        }
    }

    clook_scan_ctx = (uintptr_t)ctx;
    clook_scan_count = count;
    clook_scan_drive = drv;
    clook_scan_valid = 1u;

    *(u32 *)(ctx + CLOOK_OFF_CAND_COUNT) = count;
    *(u32 *)(ctx + CLOOK_OFF_SCAN_VALID) = 1u;
    return clook_done(ctx, P4L_OK);
}

u32 clook_format_import_path(const void *ctx_raw, u32 idx, char *buf, u32 buf_cap) {
    if (!buf || buf_cap == 0u) return 0u;
    buf[0] = '\0';
    if (!ctx_raw || idx >= CLOOK_MAX_CANDS) return 0u;

    const u8 *ctx = (const u8 *)ctx_raw;
    const clook_ports_t *io = (const clook_ports_t *)ctx;
    const u8 *card_row = ctx + CLOOK_OFF_CARD_ROW;
    u8 drv = card_row[MEDIA_OFF_DRIVE];
    if (!mp_is_drive_letter(drv)) return 0u;

    const clook_candidate_t *cands = (const clook_candidate_t *)(ctx + CLOOK_OFF_CANDS);
    const char *fname = cands[idx].filename;
    u32 fn_len = 0u;
    while (fn_len < 63u && fname[fn_len] != '\0') {
        fn_len++;
    }

    u32 cand_cnt = *(const u32 *)(ctx + CLOOK_OFF_CAND_COUNT);
    if (clook_scan_valid != 0u &&
        clook_scan_ctx == (uintptr_t)ctx &&
        clook_scan_drive == drv &&
        clook_scan_count == cand_cnt &&
        idx < clook_scan_count &&
        clook_cand_dir[idx] <= 2u &&
        clook_cand_tag[idx] == mp_fname_tag8(fname, fn_len)) {
        return clook_build_path(drv, clook_cand_dir[idx], fname, fn_len, buf, buf_cap);
    }

    /* Out-of-sync fallback probe in exact priority order for SD vs CFA */
    u32 kind = ap_util_rd32_le(card_row + MEDIA_OFF_KIND);
    u8 dirs[3];
    u32 ndirs = mp_dir_order(kind, dirs);

    if (io->open) {
        for (u32 d = 0u; d < ndirs; d++) {
            u32 len = clook_build_path(drv, dirs[d], fname, fn_len, buf, buf_cap);
            u64 h = 0u;
            s32 orc = io->open(io->opaque, buf, P4L_READ, &h);
            if (orc == 0) {
                if (io->close) {
                    (void)io->close(io->opaque, h);
                }
                return len;
            }
            if (orc != P4L_NOTFOUND) {
                return len; /* propagate real I/O error through p4_readall */
            }
        }
    }

    return clook_build_path(drv, dirs[0], fname, fn_len, buf, buf_cap);
}

/* ==========================================================================
 * 2) NATIVE 3D-LUT (LUT, Manage User LUTs w6 == 0)
 * ========================================================================== */

typedef struct {
    char name[64];
    u8   dir_id;
} lut_cache_entry_t;

/* .bss state for Native 3D-LUT (~7808 B) */
static lut_cache_entry_t lut_scan_cache[2][LUT_MAX_FILES];
static u8                lut_scan_count[2];
static u8                lut_scan_drive[2];

static const char *lut_dir_suffix(u32 dir_id) {
    switch (dir_id) {
        case 0u: return "/LUT";
        case 2u: return "/Sony/PRO/LUT";
        default: return "/Private/Sony/PRO/LUT";
    }
}

static u32 lut_build_path(u8 drv, u32 dir_id, const char *tail, char *buf, u32 cap) {
    if (cap == 0u) return 0u;
    u32 pos = 0u;
    if (pos + 1u < cap) buf[pos++] = (char)drv;
    if (pos + 1u < cap) buf[pos++] = ':';
    pos = mp_append_cstr(buf, pos, cap, lut_dir_suffix(dir_id));
    if (pos + 1u < cap) buf[pos++] = '/';
    pos = mp_append_cstr(buf, pos, cap, tail);
    buf[pos] = '\0';
    return pos;
}

static void lut_unpack_mtime(u64 ts, u8 out_date[16]) {
    memset(out_date, 0, 16u);
    out_date[0] = (u8)(ts & 0xffu);
    out_date[1] = (u8)((ts >> 8) & 0xffu);
    out_date[2] = (u8)((ts >> 16) & 0xffu);
    out_date[3] = (u8)((ts >> 24) & 0xffu);
    out_date[4] = (u8)((ts >> 32) & 0xffu);
    out_date[5] = (u8)((ts >> 40) & 0xffu);
    out_date[6] = (u8)((ts >> 48) & 0xffu);
}

s32 port_lut_list_files(const u8 *media_tbl, u32 card, u64 *out_cnt,
                        char (*out_names)[64], u8 (*out_dates)[16]) {
    if (!out_cnt) return FSYS_RC_INVALID;
    *out_cnt = 0u;
    if (!media_tbl || card > 1u || !out_names || !out_dates) {
        return FSYS_RC_INVALID;
    }

    lut_scan_count[card] = 0u;
    lut_scan_drive[card] = 0u;

    const u8 *row = media_tbl + (u64)card * MEDIA_ROW_STRIDE;
    u8 drv = row[MEDIA_OFF_DRIVE];
    if (!mp_is_drive_letter(drv)) {
        return FSYS_RC_INVALID;
    }
    u32 kind = ap_util_rd32_le(row + MEDIA_OFF_KIND);
    if (kind != MEDIA_KIND_SD && kind != MEDIA_KIND_CFA) {
        return FSYS_RC_INVALID;
    }
    lut_scan_drive[card] = drv;

    u8 dirs[3];
    u32 ndirs = mp_dir_order(kind, dirs);

    u8 find_info[0x1000];
    u64 cnt = 0u;

    for (u32 d = 0u; d < ndirs && cnt < LUT_MAX_FILES; d++) {
        char pat[128];
        (void)lut_build_path(drv, dirs[d], "*.*", pat, sizeof(pat));

        memset(find_info, 0, sizeof(find_info));
        s32 rc = mp_fsys_find_first(pat, find_info);
        if (rc == FSYS_RC_NOENT_EOF) {
            continue;
        }
        if (rc != FSYS_RC_OK) {
            *out_cnt = 0u;
            lut_scan_count[card] = 0u;
            return rc;
        }

        for (u32 visited = 0u; visited < LUT_RAW_DIR_CAP; visited++) {
            if (cnt >= LUT_MAX_FILES) {
                break;
            }

            u8 attr = mp_fsys_find_attr(find_info);
            const char *fname = mp_fsys_find_name(find_info);

            if ((attr & 0x10u) == 0u && fname && fname[0] != '\0' &&
                mp_lut_validate_name(fname) != 0) {
                int dup = 0;
                for (u64 i = 0u; i < cnt; i++) {
                    if (mp_str_eq_ci(out_names[i], fname, 64u)) {
                        dup = 1;
                        break;
                    }
                }

                if (!dup) {
                    u32 idx = (u32)cnt;
                    memset(out_names[idx], 0, 64u);
                    u32 flen = 0u;
                    while (flen < 63u && fname[flen] != '\0') {
                        out_names[idx][flen] = fname[flen];
                        flen++;
                    }
                    out_names[idx][63] = '\0';

                    lut_unpack_mtime(mp_fsys_find_mtime(find_info), out_dates[idx]);

                    memcpy(lut_scan_cache[card][idx].name, out_names[idx], 64u);
                    lut_scan_cache[card][idx].dir_id = dirs[d];

                    /* Insertion-sort ascending by strncmp(64) keeping names, dates & cache in lockstep */
                    u32 pos = idx;
                    while (pos > 0u && mp_strncmp64(out_names[pos], out_names[pos - 1u]) < 0) {
                        mp_swap_bytes((u8 *)out_names[pos], (u8 *)out_names[pos - 1u], 64u);
                        mp_swap_bytes(out_dates[pos], out_dates[pos - 1u], 16u);
                        mp_swap_bytes((u8 *)lut_scan_cache[card][pos].name,
                                      (u8 *)lut_scan_cache[card][pos - 1u].name, 64u);
                        u8 td = lut_scan_cache[card][pos].dir_id;
                        lut_scan_cache[card][pos].dir_id = lut_scan_cache[card][pos - 1u].dir_id;
                        lut_scan_cache[card][pos - 1u].dir_id = td;
                        pos--;
                    }

                    cnt++;
                    *out_cnt = cnt;
                    lut_scan_count[card] = (u8)cnt;
                    if (cnt >= LUT_MAX_FILES) {
                        break;
                    }
                }
            }

            rc = mp_fsys_find_next(find_info);
            if (rc == FSYS_RC_NOENT_EOF) {
                break;
            }
            if (rc != FSYS_RC_OK) {
                *out_cnt = 0u;
                lut_scan_count[card] = 0u;
                return rc;
            }
        }
    }

    *out_cnt = cnt;
    lut_scan_count[card] = (u8)cnt;
    return FSYS_RC_OK;
}

__attribute__((noinline))
static s32 lut_read_from_dirs(u8 drv, u32 kind, u32 card, const char *name,
                              void *buf, u64 max_sz, u64 *out_sz) {
    u8 try_dirs[4];
    u32 ntry = 0u;

    /* 1) Check scan cache for this card first */
    if (lut_scan_drive[card] == drv) {
        u32 ncache = lut_scan_count[card];
        if (ncache > LUT_MAX_FILES) ncache = LUT_MAX_FILES;
        for (u32 i = 0u; i < ncache; i++) {
            if (mp_str_eq_ci(lut_scan_cache[card][i].name, name, 64u)) {
                u8 cid = lut_scan_cache[card][i].dir_id;
                if (cid <= 2u) {
                    try_dirs[ntry++] = cid;
                }
                break;
            }
        }
    }

    /* 2) Append priority fallback order for SD vs CFA (deduped) */
    u8 prio[3];
    u32 nprio = mp_dir_order(kind, prio);
    for (u32 i = 0u; i < nprio; i++) {
        int seen = 0;
        for (u32 j = 0u; j < ntry; j++) {
            if (try_dirs[j] == prio[i]) {
                seen = 1;
                break;
            }
        }
        if (!seen) {
            try_dirs[ntry++] = prio[i];
        }
    }

    u8 find_info[0x1000];
    for (u32 t = 0u; t < ntry; t++) {
        char path[256];
        (void)lut_build_path(drv, try_dirs[t], name, path, sizeof(path));

        memset(find_info, 0, sizeof(find_info));
        s32 rc = mp_fsys_find_first(path, find_info);
        if (rc == FSYS_RC_NOENT_EOF) {
            continue;
        }
        if (rc != FSYS_RC_OK) {
            return rc; /* propagate real I/O error immediately */
        }

        u64 fsz = mp_fsys_find_size(find_info);
        if (fsz > max_sz || fsz > LUT_MAX_BYTES) {
            return FSYS_RC_NOENT_EOF; /* stock size-limit error code (4) */
        }

        u64 h = 0u;
        rc = mp_fsys_open(path, 1, &h);
        if (rc == FSYS_RC_NOENT_EOF) {
            continue;
        }
        if (rc != FSYS_RC_OK) {
            return rc;
        }

        *out_sz = 0u;
        s32 rrc = mp_fsys_read(h, buf, max_sz, out_sz);
        s32 crc = mp_fsys_close(h);
        if (rrc != FSYS_RC_OK) {
            return rrc;
        }
        return crc;
    }

    return FSYS_RC_NOENT_EOF;
}

s32 port_lut_read_file(const u8 *media_tbl, u32 card, const char *name,
                       void *buf, u64 max_sz, u64 *out_sz, u8 is_m4root) {
    if (is_m4root != 0u) {
        return mp_stock_lut_read_file(media_tbl, card, name, buf, max_sz, out_sz, is_m4root);
    }
    if (!media_tbl || card > 1u || !name || name[0] == '\0' || !buf || !out_sz) {
        return FSYS_RC_INVALID;
    }

    const u8 *row = media_tbl + (u64)card * MEDIA_ROW_STRIDE;
    u8 drv = row[MEDIA_OFF_DRIVE];
    if (!mp_is_drive_letter(drv)) {
        return FSYS_RC_INVALID;
    }
    u32 kind = ap_util_rd32_le(row + MEDIA_OFF_KIND);
    if (kind != MEDIA_KIND_SD && kind != MEDIA_KIND_CFA) {
        return FSYS_RC_INVALID;
    }
    return lut_read_from_dirs(drv, kind, card, name, buf, max_sz, out_sz);
}

/* ==========================================================================
 * 3) CUSTOM SOUND (SOUND)
 * ========================================================================== */

typedef struct {
    u32  kind;        /* +0x00: 1 = default ("默认"), 2 = wav */
    u32  name_bytes;  /* +0x04: 0..255 */
    u64  file_bytes;  /* +0x08: 1..524288 */
    char name[256];   /* +0x10..+0x10f */
} csnd_picker_entry_t;

typedef struct {
    u32 schema;                              /* +0x00: 1 */
    u32 slot;                                /* +0x04: 0=Shutter, 1=Focus */
    u32 card;                                /* +0x08: 0/1 */
    u32 count;                               /* +0x0c: 0..60 */
    s32 status;                              /* +0x10 */
    u32 has_default;                         /* +0x14: 1 for Focus */
    u32 reserved[2];                         /* +0x18..+0x1f */
    csnd_picker_entry_t entries[CSND_MAX_ENTRIES]; /* +0x20..+0x3fdf */
} csnd_picker_list_t;

_Static_assert(sizeof(csnd_picker_entry_t) == CSND_ENTRY_STRIDE, "csnd_picker_entry_t ABI");
_Static_assert(sizeof(csnd_picker_list_t) == CSND_PICKER_BYTES, "csnd_picker_list_t ABI");

typedef struct {
    u8   card;
    u8   slot;
    u8   dir_id;
    u8   pad;
    u16  name_bytes;
    char name[256];
} csnd_cache_entry_t;

/* .bss state for Custom Sound (~15856 B) */
static csnd_cache_entry_t csnd_scan_cache[CSND_MAX_ENTRIES];
static u32                csnd_scan_count;
static u8                 csnd_scan_drive;

static const char *csnd_dir_suffix(u32 dir_id) {
    switch (dir_id) {
        case 0u: return "/SOUND/";
        case 2u: return "/M4ROOT/GENERAL/SOUNDS/";
        default: return "/PRIVATE/M4ROOT/GENERAL/SOUNDS/";
    }
}

static u32 csnd_build_path(u8 drv, u32 dir_id, const char *tail, u32 tail_len,
                           char *buf, u32 cap) {
    if (cap == 0u) return 0u;
    u32 pos = 0u;
    if (pos + 1u < cap) buf[pos++] = (char)drv;
    if (pos + 1u < cap) buf[pos++] = ':';
    pos = mp_append_cstr(buf, pos, cap, csnd_dir_suffix(dir_id));
    if (tail && tail_len > 0u) {
        pos = mp_append_bytes(buf, pos, cap, tail, tail_len);
    }
    buf[pos] = '\0';
    return pos;
}

static int csnd_has_wav_ext(const char *name, u64 len) {
    if (!name || len < 5u) return 0;
    const u8 *ext = (const u8 *)(name + len - 4u);
    return ext[0] == (u8)'.' &&
           mp_ascii_lower(ext[1]) == (u8)'w' &&
           mp_ascii_lower(ext[2]) == (u8)'a' &&
           mp_ascii_lower(ext[3]) == (u8)'v';
}

s32 port_csnd_scan_wavs(const u8 *media_tbl, u32 card, u32 slot, void *out_raw) {
    if (!out_raw) return SS_ARG;

    csnd_picker_list_t *out = (csnd_picker_list_t *)out_raw;
    memset(out, 0, CSND_PICKER_BYTES);
    out->schema = 1u;
    out->slot = slot;
    out->card = card;

    if (slot > 1u || !media_tbl || card > 1u) {
        out->status = SS_ARG;
        return SS_ARG;
    }

    const u8 *row = media_tbl + (u64)card * MEDIA_ROW_STRIDE;
    u32 kind = ap_util_rd32_le(row + MEDIA_OFF_KIND);
    if (kind != MEDIA_KIND_SD && kind != MEDIA_KIND_CFA) {
        out->status = SS_NOCARD;
        return SS_NOCARD;
    }
    u8 drv = row[MEDIA_OFF_DRIVE];
    if (!mp_is_drive_letter(drv)) {
        out->status = SS_NOCARD;
        return SS_NOCARD;
    }

    u8 *find_info = (u8 *)mp_libc_malloc(0x1000u);
    if (!find_info) {
        out->status = SS_NOMEM;
        return SS_NOMEM;
    }

    csnd_scan_count = 0u;
    csnd_scan_drive = drv;

    u32 start_idx = 0u;
    if (slot == 1u) {
        out->has_default = 1u;
        out->count = 1u;
        out->entries[0].kind = 1u; /* Focus default entry ("默认") */
        start_idx = 1u;
    }

    u8 dirs[3];
    u32 ndirs = mp_dir_order(kind, dirs);
    u32 cache_n = 0u;

    for (u32 d = 0u; d < ndirs && out->count < CSND_MAX_ENTRIES; d++) {
        char pat[64];
        (void)csnd_build_path(drv, dirs[d], "*", 1u, pat, sizeof(pat));

        memset(find_info, 0, 0x1000u);
        s32 rc = mp_fsys_find_first(pat, find_info);
        if (rc == FSYS_RC_NOENT_EOF) {
            continue;
        }
        if (rc != FSYS_RC_OK) {
            mp_libc_free(find_info);
            out->count = 0u;
            out->has_default = 0u;
            out->status = rc;
            csnd_scan_count = 0u;
            return rc;
        }

        for (u32 visited = 0u; visited < CSND_RAW_DIR_CAP; visited++) {
            if (out->count >= CSND_MAX_ENTRIES) {
                break; /* clean cap at 60 entries, return SS_OK */
            }

            const char *name_ptr = mp_fsys_find_name(find_info);
            u64 fsz = mp_fsys_find_size(find_info);
            if (!name_ptr) {
                mp_libc_free(find_info);
                out->count = 0u;
                out->has_default = 0u;
                out->status = SS_CORRUPT;
                csnd_scan_count = 0u;
                return SS_CORRUPT;
            }

            /* Bound filename length cleanly (also stay inside find_info if pointer lies inside it) */
            uintptr_t fi_lo = (uintptr_t)find_info;
            uintptr_t fi_hi = fi_lo + 0x1000u;
            uintptr_t np = (uintptr_t)name_ptr;
            u32 max_scan = 256u;
            if (np >= fi_lo && np < fi_hi) {
                u32 rem = (u32)(fi_hi - np);
                if (rem < max_scan) max_scan = rem;
            }
            u32 nlen = 0u;
            int found_nul = 0;
            while (nlen < max_scan) {
                if (name_ptr[nlen] == '\0') {
                    found_nul = 1;
                    break;
                }
                nlen++;
            }

            if (found_nul && nlen > 0u && nlen <= 255u) {
                u8 attr = mp_fsys_find_attr(find_info);
                if ((attr & 0x10u) == 0u &&
                    fsz >= 1u && fsz <= CSND_MAX_WAV_BYTES &&
                    mp_csnd_wav_valid_name(name_ptr, (u64)nlen) != 0) {
                    /* Case-insensitive ASCII deduplication (SOUND/ scanned first -> wins) */
                    int dup = 0;
                    for (u32 i = start_idx; i < out->count; i++) {
                        if (out->entries[i].name_bytes == nlen &&
                            mp_mem_eq_ci(out->entries[i].name, name_ptr, nlen)) {
                            dup = 1;
                            break;
                        }
                    }

                    if (!dup) {
                        u32 idx = out->count;
                        csnd_picker_entry_t *e = &out->entries[idx];
                        e->kind = 2u;
                        e->name_bytes = nlen;
                        e->file_bytes = fsz;
                        memset(e->name, 0, 256u);
                        memcpy(e->name, name_ptr, nlen);
                        out->count = idx + 1u;

                        if (cache_n < CSND_MAX_ENTRIES) {
                            csnd_cache_entry_t *ce = &csnd_scan_cache[cache_n++];
                            ce->card = (u8)card;
                            ce->slot = (u8)slot;
                            ce->dir_id = dirs[d];
                            ce->pad = 0u;
                            ce->name_bytes = (u16)nlen;
                            memset(ce->name, 0, 256u);
                            memcpy(ce->name, name_ptr, nlen);
                        }
                        if (out->count >= CSND_MAX_ENTRIES) {
                            break; /* clean cap at 60 entries, return SS_OK */
                        }
                    }
                }
            }

            rc = mp_fsys_find_next(find_info);
            if (rc == FSYS_RC_NOENT_EOF) {
                break;
            }
            if (rc != FSYS_RC_OK) {
                mp_libc_free(find_info);
                out->count = 0u;
                out->has_default = 0u;
                out->status = rc;
                csnd_scan_count = 0u;
                return rc;
            }
        }
    }

    mp_libc_free(find_info);
    csnd_scan_count = cache_n;
    out->status = SS_OK;
    return SS_OK;
}

s32 port_csnd_import_sd(const u8 *media_tbl, u32 card, u32 slot,
                        const char *name, u64 name_len) {
    if (slot > 1u) return SS_ARG;
    if (!name || name_len < 5u || name_len > 255u) return SS_ARG;
    if (mp_csnd_ss_valid_name(name, name_len) == 0 || !csnd_has_wav_ext(name, name_len)) {
        return SS_ARG;
    }
    if (mp_csnd_ap_enabled(slot) == 0) {
        return SS_DISABLED;
    }
    if (!media_tbl || card > 1u) return SS_ARG;

    const u8 *row = media_tbl + (u64)card * MEDIA_ROW_STRIDE;
    u32 kind = ap_util_rd32_le(row + MEDIA_OFF_KIND);
    if (kind != MEDIA_KIND_SD && kind != MEDIA_KIND_CFA) {
        return SS_NOCARD;
    }
    u8 drv = row[MEDIA_OFF_DRIVE];
    if (!mp_is_drive_letter(drv)) {
        return SS_NOCARD;
    }

    u8 *buf = (u8 *)mp_libc_malloc(CSND_MAX_WAV_BYTES + 1u);
    if (!buf) {
        return SS_NOMEM;
    }

    /* Build lookup order: cached dir_id first, then priority fallback for SD vs CFA */
    u8 try_dirs[4];
    u32 ntry = 0u;

    if (csnd_scan_drive == drv) {
        u32 ncache = csnd_scan_count;
        if (ncache > CSND_MAX_ENTRIES) ncache = CSND_MAX_ENTRIES;
        for (u32 i = 0u; i < ncache; i++) {
            const csnd_cache_entry_t *ce = &csnd_scan_cache[i];
            if (ce->card == (u8)card && ce->slot == (u8)slot &&
                (u64)ce->name_bytes == name_len &&
                mp_mem_eq_ci(ce->name, name, (u32)name_len)) {
                if (ce->dir_id <= 2u) {
                    try_dirs[ntry++] = ce->dir_id;
                }
                break;
            }
        }
    }

    u8 prio[3];
    u32 nprio = mp_dir_order(kind, prio);
    for (u32 i = 0u; i < nprio; i++) {
        int seen = 0;
        for (u32 j = 0u; j < ntry; j++) {
            if (try_dirs[j] == prio[i]) {
                seen = 1;
                break;
            }
        }
        if (!seen) {
            try_dirs[ntry++] = prio[i];
        }
    }

    u64 handle = 0u;
    int opened = 0;
    for (u32 t = 0u; t < ntry; t++) {
        char path[320];
        (void)csnd_build_path(drv, try_dirs[t], name, (u32)name_len, path, sizeof(path));

        handle = 0u;
        s32 orc = mp_fsys_open(path, 0, &handle);
        if (orc == FSYS_RC_OK) {
            opened = 1;
            break;
        }
        if (orc != FSYS_RC_NOENT_EOF) {
            /* Real I/O error (e.g. 0xb card removed): stop probing immediately */
            mp_libc_free(buf);
            return SS_IO;
        }
    }

    if (!opened) {
        mp_libc_free(buf);
        return SS_IO;
    }

    const u64 cap = CSND_MAX_WAV_BYTES + 1u;
    u64 total = 0u;
    s32 read_rc = SS_OK;

    while (total < cap) {
        u64 want = cap - total;
        u64 got = 0u;
        s32 rrc = mp_fsys_read(handle, buf + total, want, &got);
        if (rrc != FSYS_RC_OK || got > want) {
            read_rc = SS_IO;
            break;
        }
        total += got;
        if (got == 0u) {
            break;
        }
    }

    s32 close_rc = mp_fsys_close(handle);
    s32 rc = (close_rc == FSYS_RC_OK) ? read_rc : SS_IO;

    if (rc == SS_OK) {
        if (total > CSND_MAX_WAV_BYTES) {
            rc = SS_LIMIT;
        } else {
            rc = mp_csnd_ap_import_bytes(slot, name, name_len, buf, total);
        }
    }

    mp_libc_free(buf);
    return rc;
}
