/*
 * M4 Unified Streaming RPC Camera-Side Worker (Freestanding AArch64 ELF).
 *
 * Security & safety invariants:
 * - Zero libc dependencies; direct Linux AArch64 syscalls only.
 * - Per-session 16-byte nonce & monotonic sequence numbers with start/end magic.
 * - Streaming partition readback uses a single 256 KB buffer (< 1 MB tmpfs).
 * - dat4 version updates use VFAT temp file + fsync + readback + atomic rename +
 *   dir fsync + sync + final readback (never raw block writes to mounted nflasha2).
 * - p1 (/dev/cnflasha1) updates verify unmounted state, O_EXCL block open,
 *   full pre-write SHA-256, per-window before/after checks, automatic reverse
 *   rollback on any error, fsync, and full post-write SHA-256 verification.
 * - Board-side SD backup copies Flash -> SD/A7IV_BACKUP/<part>.bin + .sha256.
 */
#include "a64_sys.h"
#include "../writer/sha256.h"
#include "rpc_proto.h"

static char g_job_dir[96];
static u8 g_nonce[16];
static u64 g_loader_pid;
static u64 g_idle_timeout;

/* Large buffers live in .bss (zero bytes in ELF file size). */
static u8 g_chunk_buf[READ_CHUNK_MAX];
static u8 g_io_buf[65536];
static u8 g_text_buf[196608];
static u8 g_mounts_buf[131072];
static struct p1_window_row g_rows[P1_MAX_WINDOWS];
static u32 g_packet_off[P1_MAX_WINDOWS];
static u8 g_stage_buf[P1_MAX_STAGE_BYTES];

#define SD_MAX_MOUNTS 16
#define SD_MAX_CANDS  48

enum sd_fs_hint {
    FS_HINT_MBR   = 0,
    FS_HINT_RAW   = 1,
    FS_HINT_EXFAT = 2,
    FS_HINT_FAT   = 3
};

struct sd_mnt_entry {
    char dev[64];
    char mp[128];
};

struct sd_cand {
    char name[24];
    u64  size_bytes;
    u8   kind;        /* 3=numbered part, 2=Sony letter part, 1=whole disk */
    u8   letter_rank; /* rollover index: a=0, b=1, c=2... */
    u8   fs_hint;
    u8   live;
};

static struct sd_mnt_entry g_sd_mounts[SD_MAX_MOUNTS];
static struct sd_cand g_sd_cands[SD_MAX_CANDS];
static u8 g_dents_buf[4096];
static char g_sd_diag[1024];
static u64 g_sd_diag_len;

static int is_valid_bcd_version(const u8 v[2]) {
    u8 lo0 = v[0] & 0x0f, hi0 = v[0] >> 4;
    u8 lo1 = v[1] & 0x0f, hi1 = v[1] >> 4;
    if (lo0 > 9 || hi0 > 9 || lo1 > 9 || hi1 != 0) return 0;
    return 1;
}

static int is_allowed_block_name(const char *name) {
    if (!name || !name[0]) return 0;
    u64 n = str_len(name);
    if (n > 16) return 0;
    const char *suffix = 0;
    int allow_boot = 0;
    if (str_starts_with(name, "cnflasha")) suffix = name + 8;
    else if (str_starts_with(name, "nflasha")) { suffix = name + 7; allow_boot = 1; }
    else return 0;
    u64 sn = str_len(suffix);
    if (allow_boot && sn == 2 && suffix[0] == 'B' && suffix[1] >= '0' && suffix[1] <= '9') {
        return 1;
    }
    if (sn > 2) return 0;
    for (u64 i = 0; i < sn; i++) {
        if (suffix[i] < '0' || suffix[i] > '9') return 0;
    }
    return 1;
}

static i64 check_p1_unmounted(void) {
    i64 n = read_file_all("/proc/self/mountinfo", g_mounts_buf, sizeof(g_mounts_buf));
    if (n <= 0) return n < 0 ? n : -22;
    if (g_mounts_buf[n - 1] != '\n') return -75;
    u64 at = 0;
    while (at < (u64)n) {
        u64 end = at;
        while (end < (u64)n && g_mounts_buf[end] != '\n') end++;
        u64 a = at;
        for (u32 f = 0; f < 2; f++) {
            while (a < end && g_mounts_buf[a] != ' ') a++;
            if (a == end) return -22;
            a++;
        }
        u64 b = a;
        while (b < end && g_mounts_buf[b] != ' ') b++;
        if (b == end) return -22;
        if ((b - a == 7 && mem_eq(g_mounts_buf + a, "252:129", 7)) ||
            (b - a == 5 && mem_eq(g_mounts_buf + a, "252:1", 5))) {
            return -16; /* EBUSY */
        }
        at = end + 1;
    }
    return 0;
}

static i64 check_setting_mounted_rw(void) {
    i64 n = read_file_all("/proc/self/mounts", g_mounts_buf, sizeof(g_mounts_buf));
    if (n <= 0) return n < 0 ? n : -22;
    u64 at = 0;
    while (at < (u64)n) {
        u64 end = at;
        while (end < (u64)n && g_mounts_buf[end] != '\n') end++;
        u64 p = at, fs[4], fl[4];
        int ok = 1;
        for (int k = 0; k < 4; k++) {
            while (p < end && g_mounts_buf[p] == ' ') p++;
            fs[k] = p;
            while (p < end && g_mounts_buf[p] != ' ') p++;
            fl[k] = p - fs[k];
            if (fl[k] == 0) { ok = 0; break; }
        }
        if (ok && fl[0] == 13 && mem_eq(g_mounts_buf + fs[0], "/dev/nflasha2", 13) &&
            fl[1] == 8 && mem_eq(g_mounts_buf + fs[1], "/setting", 8)) {
            u64 o = fs[3], oe = fs[3] + fl[3];
            while (o < oe) {
                u64 comma = o;
                while (comma < oe && g_mounts_buf[comma] != ',') comma++;
                if (comma - o == 2 && g_mounts_buf[o] == 'r' && g_mounts_buf[o + 1] == 'w') {
                    return 0;
                }
                o = comma + 1;
            }
            return -30; /* EROFS */
        }
        at = end + 1;
    }
    return -19; /* ENODEV */
}

static i64 get_block_size(i64 fd, u64 *size_out, int require_p1_rdev) {
    struct a64_stat st;
    i64 r = sys_fstat(fd, &st);
    if (r) return r;
    if ((st.st_mode & 0170000U) != 0060000U) return -22; /* S_IFBLK */
    if (require_p1_rdev && st.st_rdev != 64641UL) return -22; /* 252:129 */
    u64 bytes = 0;
    r = sys_ioctl(fd, BLKGETSIZE64, (u64)&bytes);
    if (r) return r;
    *size_out = bytes;
    return 0;
}

static i64 sha256_fd(i64 fd, u64 total, u8 out[32]) {
    struct Sha256 ctx;
    sha_init(&ctx);
    for (u64 at = 0; at < total; ) {
        u64 n = total - at;
        if (n > sizeof(g_io_buf)) n = sizeof(g_io_buf);
        i64 r = pread_exact(fd, g_io_buf, n, at);
        if (r) return r;
        sha_update(&ctx, g_io_buf, n);
        at += n;
    }
    sha_final(&ctx, out);
    return 0;
}

static i64 publish_out(const void *data, u64 len, struct rpc_resp *resp) {
    char tmp[160], dst[160];
    if (join_path(tmp, sizeof(tmp), g_job_dir, "out.tmp") ||
        join_path(dst, sizeof(dst), g_job_dir, "out.bin")) return -36;
    i64 r = write_file_atomic(tmp, dst, data, len, 0600, 0);
    if (r) return r;
    resp->data_len = len;
    digest_bytes((const u8 *)data, len, resp->sha_a);
    return 0;
}

static void handle_ping(struct rpc_resp *resp) {
    struct a64_statfs fs;
    if (!sys_statfs("/tmp_wbshd", &fs)) {
        resp->extra1 = (i64)((u64)fs.f_bsize * (u64)fs.f_bavail);
    }
    u8 d4[4];
    i64 dn = read_file_all("/setting/updater/dat4", d4, sizeof(d4));
    if (dn == 2 && is_valid_bcd_version(d4)) {
        resp->sha_a[0] = d4[0];
        resp->sha_a[1] = d4[1];
        resp->flags |= 1;
    }
    if (check_p1_unmounted() == 0) resp->flags |= 2;
    i64 fd = sys_open("/dev/cnflasha1", A64_OPEN_RO, 0);
    if (fd >= 0) {
        u64 sz = 0;
        if (!get_block_size(fd, &sz, 0)) resp->total_size = sz;
        sys_close(fd);
    }
    resp->extra2 = sys_geteuid();
    resp->error = 0;
}

static void handle_list_partitions(struct rpc_resp *resp) {
    u64 used = 0;
    const char h1[] = "===PARTITIONS===\n";
    mem_copy(g_text_buf + used, h1, sizeof(h1) - 1);
    used += sizeof(h1) - 1;

    i64 n1 = read_file_all("/proc/partitions", g_text_buf + used, 65536);
    if (n1 < 0) { resp->error = n1; return; }
    used += (u64)n1;

    const char h2[] = "\n===MOUNTINFO===\n";
    mem_copy(g_text_buf + used, h2, sizeof(h2) - 1);
    used += sizeof(h2) - 1;

    i64 n2 = read_file_all("/proc/self/mountinfo", g_text_buf + used, sizeof(g_text_buf) - used - 1);
    if (n2 < 0) { resp->error = n2; return; }
    used += (u64)n2;

    resp->total_size = used;
    resp->error = publish_out(g_text_buf, used, resp);
}

static void handle_read_block(const struct rpc_req *req, struct rpc_resp *resp) {
    if (!is_allowed_block_name(req->target)) { resp->error = -13; return; }
    char raw_path[96];
    if (join_path(raw_path, sizeof(raw_path), "/dev", req->target)) { resp->error = -36; return; }
    i64 fd = sys_open(raw_path, A64_OPEN_RO, 0);
    if (fd < 0) { resp->error = fd; return; }
    u64 total = 0;
    i64 r = get_block_size(fd, &total, 0);
    if (r) { sys_close(fd); resp->error = r; return; }
    resp->total_size = total;
    if (req->offset >= total) {
        sys_close(fd);
        resp->error = (req->offset == total && req->length == 0) ? 0 : -22;
        return;
    }
    u64 want = req->length;
    if (want == 0 || want > READ_CHUNK_MAX) want = READ_CHUNK_MAX;
    if (want > total - req->offset) want = total - req->offset;
    r = pread_exact(fd, g_chunk_buf, want, req->offset);
    i64 c = sys_close(fd);
    if (r) { resp->error = r; return; }
    if (c) { resp->error = c; return; }
    resp->error = publish_out(g_chunk_buf, want, resp);
}

static void handle_hash_block(const struct rpc_req *req, struct rpc_resp *resp) {
    if (!is_allowed_block_name(req->target)) { resp->error = -13; return; }
    char raw_path[96];
    if (join_path(raw_path, sizeof(raw_path), "/dev", req->target)) { resp->error = -36; return; }
    i64 fd = sys_open(raw_path, A64_OPEN_RO, 0);
    if (fd < 0) { resp->error = fd; return; }
    u64 total = 0;
    i64 r = get_block_size(fd, &total, 0);
    if (!r) {
        resp->total_size = total;
        r = sha256_fd(fd, total, resp->sha_a);
    }
    i64 c = sys_close(fd);
    resp->error = r ? r : c;
}

static void handle_write_dat4(const struct rpc_req *req, struct rpc_resp *resp) {
    const u8 expected_old[2] = { req->sha_a[0], req->sha_a[1] };
    const u8 new_val[2]      = { req->sha_a[2], req->sha_a[3] };
    if (!is_valid_bcd_version(expected_old) || !is_valid_bcd_version(new_val)) {
        resp->error = -22;
        return;
    }
    i64 r = check_setting_mounted_rw();
    if (r) { resp->error = r; return; }

    const char *dat4_path = "/setting/updater/dat4";
    const char *new_path  = "/setting/updater/dat4.new";
    const char *dir_path  = "/setting/updater";

    u8 cur[4];
    i64 cn = read_file_all(dat4_path, cur, sizeof(cur));
    if (cn != 2) { resp->error = cn < 0 ? cn : -84; return; }
    if (!mem_eq(cur, expected_old, 2)) {
        resp->sha_a[0] = cur[0];
        resp->sha_a[1] = cur[1];
        resp->error = -84;
        return;
    }
    if (mem_eq(cur, new_val, 2)) {
        resp->sha_a[0] = cur[0]; resp->sha_a[1] = cur[1];
        resp->sha_a[2] = cur[0]; resp->sha_a[3] = cur[1];
        resp->extra1 = 2;
        resp->flags = 1; /* no_change */
        resp->error = 0;
        return;
    }

    sys_unlink(new_path);
    i64 fd = sys_open(new_path, A64_OPEN_TRUNC, 0644);
    if (fd < 0) { resp->error = fd; return; }
    r = write_all_fd(fd, new_val, 2);
    if (!r) r = sys_fsync(fd);
    i64 c = sys_close(fd);
    if (r || c) { sys_unlink(new_path); resp->error = r ? r : c; return; }

    u8 staged[4];
    i64 sn = read_file_all(new_path, staged, sizeof(staged));
    if (sn != 2 || !mem_eq(staged, new_val, 2)) {
        sys_unlink(new_path);
        resp->error = -84;
        return;
    }

    r = sys_rename(new_path, dat4_path);
    if (r) { sys_unlink(new_path); resp->error = r; return; }

    i64 dfd = sys_open(dir_path, A64_OPEN_DIR, 0);
    if (dfd >= 0) { sys_fsync(dfd); sys_close(dfd); }
    sys_sync();

    u8 rb[4];
    i64 rn = read_file_all(dat4_path, rb, sizeof(rb));
    if (rn != 2 || !mem_eq(rb, new_val, 2)) {
        resp->error = rn < 0 ? rn : -84;
        return;
    }
    resp->sha_a[0] = cur[0]; resp->sha_a[1] = cur[1];
    resp->sha_a[2] = rb[0];  resp->sha_a[3] = rb[1];
    resp->extra1 = 2;
    resp->flags = 2; /* verified */
    resp->error = 0;
}

static void fmt_win_name(char *out, u64 cap, u32 idx) {
    char nm[8];
    nm[0] = 'w';
    nm[1] = (char)('0' + (idx / 1000) % 10);
    nm[2] = (char)('0' + (idx / 100) % 10);
    nm[3] = (char)('0' + (idx / 10) % 10);
    nm[4] = (char)('0' + idx % 10);
    nm[5] = 0;
    join_path(out, cap, g_job_dir, nm);
}

static void cleanup_p1_staged(u32 nrows) {
    char p[160];
    if (!join_path(p, sizeof(p), g_job_dir, "p1_table")) sys_unlink(p);
    for (u32 i = 0; i < nrows && i < P1_MAX_WINDOWS; i++) {
        fmt_win_name(p, sizeof(p), i);
        sys_unlink(p);
    }
}

static i64 read_regular_exact(const char *path, u8 *out, u64 expected) {
    i64 fd = sys_open(path, A64_OPEN_RO, 0);
    if (fd < 0) return fd;
    struct a64_stat st;
    i64 r = sys_fstat(fd, &st);
    if (!r && ((st.st_mode & 0170000U) != 0100000U || (u64)st.st_size != expected)) r = -22;
    if (!r) r = pread_exact(fd, out, expected, 0);
    i64 c = sys_close(fd);
    return r ? r : c;
}

static void handle_p1_commit(const struct rpc_req *req, struct rpc_resp *resp) {
    u64 nrows = req->offset;
    u64 stage_bytes = req->length;
    if (nrows == 0 || nrows > P1_MAX_WINDOWS || stage_bytes == 0 || stage_bytes > P1_MAX_STAGE_BYTES) {
        resp->error = -22;
        return;
    }

    char tpath[160];
    if (join_path(tpath, sizeof(tpath), g_job_dir, "p1_table")) { resp->error = -36; return; }
    i64 r = read_regular_exact(tpath, (u8 *)g_rows, nrows * sizeof(struct p1_window_row));
    if (r) { resp->error = r; return; }

    u8 digest[32];
    digest_bytes((const u8 *)g_rows, nrows * sizeof(struct p1_window_row), digest);
    if (!mem_eq(digest, req->sha_a, 32)) { resp->error = -84; return; }

    u64 cursor = 0, used = 0;
    for (u32 i = 0; i < (u32)nrows; i++) {
        struct p1_window_row *row = &g_rows[i];
        if (row->offset < cursor || row->length == 0 || row->length > P1_MAX_WINDOW_BYTES ||
            row->offset > P1_PARTITION_BYTES - row->length || used + 2 * row->length > stage_bytes) {
            resp->error = -22;
            return;
        }
        cursor = row->offset + row->length;
        g_packet_off[i] = (u32)used;
        char wp[160];
        fmt_win_name(wp, sizeof(wp), i);
        r = read_regular_exact(wp, g_stage_buf + used, 2 * row->length);
        if (r) { resp->error = r; return; }
        digest_bytes(g_stage_buf + used, row->length, digest);
        if (!mem_eq(digest, row->before_sha, 32)) { resp->error = -84; return; }
        digest_bytes(g_stage_buf + used + row->length, row->length, digest);
        if (!mem_eq(digest, row->after_sha, 32)) { resp->error = -84; return; }
        used += 2 * row->length;
    }
    if (used != stage_bytes) { resp->error = -22; return; }
    resp->flags |= 1;

    r = check_p1_unmounted();
    if (r) { resp->error = r; return; }

    i64 dev = sys_open("/dev/cnflasha1", A64_O_CLOEXEC | A64_O_NOFOLLOW | A64_O_RDWR | A64_O_EXCL, 0);
    if (dev < 0) { resp->error = dev; return; }
    resp->flags |= 2;

    u64 total = 0;
    r = get_block_size(dev, &total, 1);
    if (r || total != P1_PARTITION_BYTES) {
        sys_close(dev);
        resp->error = r ? r : -22;
        return;
    }
    resp->total_size = total;

    r = sha256_fd(dev, P1_PARTITION_BYTES, resp->sha_a);
    if (r || !mem_eq(resp->sha_a, req->sha_b, 32)) {
        sys_close(dev);
        resp->error = r ? r : -84;
        return;
    }
    resp->flags |= 4;

    r = check_p1_unmounted();
    if (r) { sys_close(dev); resp->error = r; return; }

    u32 attempted = 0;
    for (u32 i = 0; i < (u32)nrows; i++) {
        struct p1_window_row *row = &g_rows[i];
        const u8 *bef = g_stage_buf + g_packet_off[i];
        const u8 *aft = bef + row->length;
        r = pread_exact(dev, g_io_buf, row->length, row->offset);
        if (r) goto fail_rollback;
        if (!mem_eq(g_io_buf, bef, row->length)) { r = -84; goto fail_rollback; }
        attempted = i + 1;
        r = pwrite_exact(dev, aft, row->length, row->offset, &resp->extra1, &resp->extra2);
        if (r) goto fail_rollback;
        r = pread_exact(dev, g_io_buf, row->length, row->offset);
        if (r) goto fail_rollback;
        if (!mem_eq(g_io_buf, aft, row->length)) { r = -84; goto fail_rollback; }
    }

    r = sys_fsync(dev);
    if (r) goto fail_rollback;
    sys_sync();

    r = sha256_fd(dev, P1_PARTITION_BYTES, resp->sha_b);
    if (r) goto fail_rollback;
    if (!mem_eq(resp->sha_b, req->sha_c, 32)) { r = -84; goto fail_rollback; }
    resp->flags |= 8;

    i64 c = sys_close(dev);
    cleanup_p1_staged((u32)nrows);
    resp->error = c;
    return;

fail_rollback:
    if (attempted) {
        i64 rb_err = 0;
        for (u32 j = attempted; j > 0; j--) {
            u32 idx = j - 1;
            const u8 *bef = g_stage_buf + g_packet_off[idx];
            i64 rr = pwrite_exact(dev, bef, g_rows[idx].length, g_rows[idx].offset, &resp->extra1, &resp->extra2);
            if (rr && !rb_err) rb_err = rr;
        }
        i64 fsr = sys_fsync(dev);
        if (fsr && !rb_err) rb_err = fsr;
        i64 hr = sha256_fd(dev, P1_PARTITION_BYTES, resp->sha_b);
        if (hr && !rb_err) rb_err = hr;
        if (!rb_err && !mem_eq(resp->sha_b, req->sha_b, 32)) rb_err = -84;
        resp->rollback = rb_err ? 2 : 1;
    }
    sys_close(dev);
    cleanup_p1_staged((u32)nrows);
    resp->error = r;
}

static int is_external_card_dev(const char *dev) {
    return str_starts_with(dev, "/dev/mmc") ||
           str_starts_with(dev, "/dev/nvme") ||
           str_starts_with(dev, "/dev/sd");
}

static int is_card_fstype(const char *fs, u64 len) {
    return (len == 4 && mem_eq(fs, "vfat", 4)) ||
           (len == 5 && mem_eq(fs, "exfat", 5)) ||
           (len == 6 && mem_eq(fs, "texfat", 6)) ||
           (len == 5 && mem_eq(fs, "sdfat", 5)) ||
           (len == 5 && mem_eq(fs, "msdos", 5)) ||
           (len == 7 && mem_eq(fs, "fuseblk", 7));
}

A64_NOINLINE void diag_append_str(const char *s) {
    u64 n = str_len(s);
    if (g_sd_diag_len + n >= sizeof(g_sd_diag)) return;
    mem_copy(g_sd_diag + g_sd_diag_len, s, n);
    g_sd_diag_len += n;
    g_sd_diag[g_sd_diag_len] = 0;
}

A64_NOINLINE void diag_append_i64(i64 v) {
    char tmp[28];
    u32 off = 0;
    u64 uv;
    if (v < 0) { tmp[off++] = '-'; uv = (u64)(-v); }
    else uv = (u64)v;
    fmt_u64_dec(tmp + off, uv);
    diag_append_str(tmp);
}

A64_NOINLINE void write_out_raw(const void *data, u64 len, struct rpc_resp *resp) {
    char otmp[160], odst[160];
    if (!join_path(otmp, sizeof(otmp), g_job_dir, "out.tmp") &&
        !join_path(odst, sizeof(odst), g_job_dir, "out.bin")) {
        if (!write_file_atomic(otmp, odst, data, len, 0600, 0)) {
            resp->data_len = len;
        }
    }
}

A64_NOINLINE i64 verify_sd_target(const char *sd_base, u64 need_bytes) {
    struct a64_statfs sfs;
    i64 r = sys_statfs(sd_base, &sfs);
    if (r) return r;
    if (sfs.f_bsize <= 0 || sfs.f_blocks <= 0) return -19;
    if (sfs.f_type == 0x01021994L || sfs.f_type == 0x858458f6L) return -19;
    u64 avail = (u64)sfs.f_bsize * (u64)sfs.f_bavail;
    if (avail < need_bytes) return -28;

    char bdir[256], probe[280];
    if (join_path(bdir, sizeof(bdir), sd_base, "A7IV_BACKUP")) return -36;
    r = sys_mkdirat(bdir, 0755);
    if (r && r != -17) return r;
    if (join_path(probe, sizeof(probe), bdir, ".m4_probe")) return -36;
    i64 fd = sys_open(probe, A64_OPEN_TRUNC, 0644);
    if (fd < 0) return fd;
    i64 c = sys_close(fd);
    sys_unlink(probe);
    return c;
}

static int find_mounted_sd(char *mp_out, u64 mp_cap, char *dev_out, u64 dev_cap,
                           u64 need_bytes, i64 *best_err) {
    i64 n = read_file_all("/proc/self/mounts", g_mounts_buf, sizeof(g_mounts_buf));
    if (n <= 0) return -19;
    u32 count = 0;
    u64 at = 0;
    while (at < (u64)n && count < SD_MAX_MOUNTS) {
        u64 end = at;
        while (end < (u64)n && g_mounts_buf[end] != '\n') end++;
        u64 p = at, fs[4], fl[4];
        int ok = 1;
        for (int k = 0; k < 4; k++) {
            while (p < end && g_mounts_buf[p] == ' ') p++;
            fs[k] = p;
            while (p < end && g_mounts_buf[p] != ' ') p++;
            fl[k] = p - fs[k];
            if (fl[k] == 0) { ok = 0; break; }
        }
        if (ok && fl[0] < sizeof(g_sd_mounts[0].dev) && fl[1] < sizeof(g_sd_mounts[0].mp) &&
            is_card_fstype((const char *)(g_mounts_buf + fs[2]), fl[2])) {
            char dev[64];
            mem_copy(dev, g_mounts_buf + fs[0], fl[0]);
            dev[fl[0]] = 0;
            if (is_external_card_dev(dev)) {
                int is_rw = 0;
                u64 o = fs[3], oe = fs[3] + fl[3];
                while (o < oe) {
                    u64 c = o;
                    while (c < oe && g_mounts_buf[c] != ',') c++;
                    if (c - o == 2 && g_mounts_buf[o] == 'r' && g_mounts_buf[o + 1] == 'w') { is_rw = 1; break; }
                    o = c + 1;
                }
                if (is_rw) {
                    mem_copy(g_sd_mounts[count].dev, dev, fl[0] + 1);
                    mem_copy(g_sd_mounts[count].mp, g_mounts_buf + fs[1], fl[1]);
                    g_sd_mounts[count].mp[fl[1]] = 0;
                    count++;
                }
            }
        }
        at = end + 1;
    }

    for (u32 i = count; i > 0; i--) {
        struct sd_mnt_entry *m = &g_sd_mounts[i - 1];
        i64 vr = verify_sd_target(m->mp, need_bytes);
        if (vr == 0) {
            u64 ml = str_len(m->mp), dl = str_len(m->dev);
            if (ml < mp_cap && dl < dev_cap) {
                mem_copy(mp_out, m->mp, ml + 1);
                mem_copy(dev_out, m->dev, dl + 1);
                return 0;
            }
        } else {
            diag_append_str("mnt:");
            diag_append_str(m->dev);
            diag_append_str("=");
            diag_append_i64(vr);
            diag_append_str(";");
            if (vr == -28 || (vr == -30 && *best_err != -28)) *best_err = vr;
        }
    }
    return -19;
}

static int classify_ext_dev(const char *nm, u8 *kind_out, u8 *rank_out) {
    u64 len = str_len(nm);
    if (len < 3 || len > 20) return 0;
    for (u64 i = 0; i < len; i++) {
        char c = nm[i];
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9'))) return 0;
    }
    if (str_starts_with(nm, "mmcblk")) {
        if (len < 7 || nm[6] < '0' || nm[6] > '9') return 0;
        *rank_out = (u8)(nm[6] - '0');
        int is_part = 0;
        for (u64 i = 7; i + 1 < len; i++) {
            if (nm[i] == 'p' && nm[i + 1] >= '0' && nm[i + 1] <= '9') { is_part = 1; break; }
        }
        *kind_out = is_part ? 3 : 1;
        return 1;
    }
    if (str_starts_with(nm, "mmc")) {
        if (len < 4 || nm[3] < 'a' || nm[3] > 'z') return 0;
        *rank_out = (u8)(nm[3] - 'a');
        if (len == 4) { *kind_out = 1; return 1; }
        if (nm[len - 1] >= '0' && nm[len - 1] <= '9') { *kind_out = 3; return 1; }
        if (len == 5 && nm[4] >= 'a' && nm[4] <= 'd') { *kind_out = 2; return 1; }
        return 0;
    }
    if (str_starts_with(nm, "nvme")) {
        if (len < 5 || nm[4] < '0' || nm[4] > '9') return 0;
        *rank_out = (u8)(nm[4] - '0');
        int is_part = 0;
        for (u64 i = 5; i + 1 < len; i++) {
            if (nm[i] == 'p' && nm[i + 1] >= '0' && nm[i + 1] <= '9') { is_part = 1; break; }
        }
        *kind_out = is_part ? 3 : 1;
        return 1;
    }
    if (str_starts_with(nm, "sd")) {
        if (nm[2] < 'a' || nm[2] > 'z') return 0;
        *rank_out = (u8)(nm[2] - 'a');
        if (len == 3) { *kind_out = 1; return 1; }
        if (nm[len - 1] >= '0' && nm[len - 1] <= '9') { *kind_out = 3; return 1; }
        return 0;
    }
    return 0;
}

static void add_sd_cand(u32 *cnt, const char *nm) {
    u8 kind = 0, rank = 0;
    if (!classify_ext_dev(nm, &kind, &rank)) return;
    for (u32 i = 0; i < *cnt; i++) {
        if (str_eq(g_sd_cands[i].name, nm)) return;
    }
    if (*cnt >= SD_MAX_CANDS) return;
    struct sd_cand *c = &g_sd_cands[(*cnt)++];
    mem_zero(c, sizeof(*c));
    mem_copy(c->name, nm, str_len(nm) + 1);
    c->kind = kind;
    c->letter_rank = rank;
}

static void collect_sd_cands(u32 *cnt) {
    i64 n = read_file_all("/proc/partitions", g_mounts_buf, sizeof(g_mounts_buf));
    if (n > 0) {
        u64 at = 0;
        while (at < (u64)n) {
            u64 end = at;
            while (end < (u64)n && g_mounts_buf[end] != '\n') end++;
            u64 p = at, fs[4], fl[4];
            int ok = 1;
            for (int k = 0; k < 4; k++) {
                while (p < end && (g_mounts_buf[p] == ' ' || g_mounts_buf[p] == '\t' || g_mounts_buf[p] == '\r')) p++;
                fs[k] = p;
                while (p < end && g_mounts_buf[p] != ' ' && g_mounts_buf[p] != '\t' && g_mounts_buf[p] != '\r') p++;
                fl[k] = p - fs[k];
                if (fl[k] == 0) { ok = 0; break; }
            }
            if (ok && g_mounts_buf[fs[0]] >= '0' && g_mounts_buf[fs[0]] <= '9' &&
                fl[2] < 20 && fl[3] < 24) {
                char blk_s[24], nm[24];
                mem_copy(blk_s, g_mounts_buf + fs[2], fl[2]); blk_s[fl[2]] = 0;
                mem_copy(nm, g_mounts_buf + fs[3], fl[3]); nm[fl[3]] = 0;
                u64 blks = 0;
                if (!parse_u64_dec(blk_s, &blks) && blks > 0) {
                    add_sd_cand(cnt, nm);
                }
            }
            at = end + 1;
        }
    }

    i64 dfd = sys_open("/dev", A64_OPEN_DIR, 0);
    if (dfd >= 0) {
        for (;;) {
            i64 dn = sys_getdents64(dfd, g_dents_buf, sizeof(g_dents_buf));
            if (dn <= 0) break;
            u64 pos = 0;
            while (pos + 20 <= (u64)dn) {
                u16 reclen = (u16)g_dents_buf[pos + 16] | ((u16)g_dents_buf[pos + 17] << 8);
                if (reclen < 20 || pos + reclen > (u64)dn) break;
                const char *nm = (const char *)(g_dents_buf + pos + 19);
                u64 max_n = (u64)(reclen - 19);
                u64 nl = 0;
                while (nl < max_n && nm[nl]) nl++;
                if (nl > 0 && nl < max_n && nl < 24) {
                    add_sd_cand(cnt, nm);
                }
                pos += reclen;
            }
        }
        sys_close(dfd);
    }
}

static u8 sniff_fs_hint(const u8 sec[512]) {
    if (mem_eq(sec + 3, "EXFAT   ", 8)) return FS_HINT_EXFAT;
    if (sec[510] == 0x55 && sec[511] == 0xAA) {
        if (mem_eq(sec + 82, "FAT32", 5) || mem_eq(sec + 54, "FAT", 3)) return FS_HINT_FAT;
        for (u32 i = 0; i < 4; i++) {
            const u8 *e = sec + 446 + i * 16;
            if (e[4] != 0 && (e[12] | e[13] | e[14] | e[15])) return FS_HINT_MBR;
        }
        if ((sec[0] == 0xEB || sec[0] == 0xE9) && sec[11] == 0 && sec[12] == 2 && sec[13] != 0) {
            return FS_HINT_FAT;
        }
    }
    return FS_HINT_RAW;
}

static void probe_sd_cands(u32 *cnt, int allow_rrpart) {
    char dev_path[64];
    for (u32 i = 0; i < *cnt; i++) {
        struct sd_cand *c = &g_sd_cands[i];
        if (c->live) continue;
        if (join_path(dev_path, sizeof(dev_path), "/dev", c->name)) continue;
        i64 fd = sys_open(dev_path, A64_OPEN_RO, 0);
        if (fd < 0) continue;
        u64 sz = 0;
        if (get_block_size(fd, &sz, 0) == 0 && sz >= 512) {
            u8 sec[512];
            c->live = 1;
            c->size_bytes = sz;
            c->fs_hint = (pread_exact(fd, sec, 512, 0) == 0) ? sniff_fs_hint(sec) : FS_HINT_RAW;
        }
        sys_close(fd);
    }

    if (!allow_rrpart) return;
    int did_rrpart = 0;
    for (u32 i = 0; i < *cnt; i++) {
        struct sd_cand *d = &g_sd_cands[i];
        if (!d->live || d->kind != 1 || d->fs_hint != FS_HINT_MBR) continue;
        int has_part = 0;
        for (u32 j = 0; j < *cnt; j++) {
            if (j != i && g_sd_cands[j].live && g_sd_cands[j].kind >= 2 &&
                str_starts_with(g_sd_cands[j].name, d->name)) {
                has_part = 1;
                break;
            }
        }
        if (!has_part && !join_path(dev_path, sizeof(dev_path), "/dev", d->name)) {
            i64 fd = sys_open(dev_path, A64_OPEN_RO, 0);
            if (fd >= 0) {
                if (sys_ioctl(fd, BLKRRPART, 0) == 0) did_rrpart = 1;
                sys_close(fd);
            }
        }
    }
    if (did_rrpart) {
        sys_nanosleep(0, 100000000L);
        collect_sd_cands(cnt);
        probe_sd_cands(cnt, 0);
    }
}

static u32 cand_score(const struct sd_cand *c) {
    if (!c->live) return 0;
    return ((u32)c->kind << 16) | ((u32)c->letter_rank << 8) | (u32)c->fs_hint;
}

static const char *fs_hint_tag(u8 h) {
    if (h == FS_HINT_FAT) return "FAT";
    if (h == FS_HINT_EXFAT) return "exFAT";
    if (h == FS_HINT_MBR) return "MBR";
    return "RAW";
}

A64_NOINLINE void diag_append_cand(const struct sd_cand *c, const char *tag, i64 err) {
    diag_append_str(c->name);
    diag_append_str("(");
    diag_append_i64((i64)(c->size_bytes >= 1048576UL ? (c->size_bytes >> 20) : (c->size_bytes >> 10)));
    diag_append_str(c->size_bytes >= 1048576UL ? "M," : "K,");
    diag_append_str(fs_hint_tag(c->fs_hint));
    diag_append_str(tag);
    diag_append_i64(err);
    diag_append_str(");");
}

static i64 mount_best_sd_partition(const char *sd_mnt, char *dev_used, u64 dev_cap,
                                   u64 need_bytes, u64 *flags_out) {
    static const char *const fs_fat_first[]   = { "vfat", "msdos", "exfat", "texfat", "sdfat" };
    static const char *const fs_exfat_first[] = { "exfat", "texfat", "sdfat", "vfat" };

    u32 cnt = 0;
    collect_sd_cands(&cnt);
    probe_sd_cands(&cnt, 1);

    for (u32 i = 0; i < cnt; i++) {
        u32 best = i;
        u32 best_s = cand_score(&g_sd_cands[i]);
        for (u32 j = i + 1; j < cnt; j++) {
            u32 s = cand_score(&g_sd_cands[j]);
            if (s > best_s) { best = j; best_s = s; }
        }
        if (best != i) {
            struct sd_cand tmp = g_sd_cands[i];
            g_sd_cands[i] = g_sd_cands[best];
            g_sd_cands[best] = tmp;
        }
    }

    sys_mkdirat(sd_mnt, 0700);
    int seen_exfat = 0, seen_fat = 0, saw_enospc = 0, saw_erofs = 0;

    for (u32 i = 0; i < cnt; i++) {
        struct sd_cand *c = &g_sd_cands[i];
        if (!c->live) break;
        if (c->fs_hint == FS_HINT_EXFAT) seen_exfat = 1;
        else if (c->fs_hint == FS_HINT_FAT) seen_fat = 1;

        char dev_path[64];
        if (join_path(dev_path, sizeof(dev_path), "/dev", c->name)) continue;

        const char *const *fs_list = (c->fs_hint == FS_HINT_FAT) ? fs_fat_first : fs_exfat_first;
        u32 fs_cnt = (c->fs_hint == FS_HINT_FAT) ? 5U : 4U;
        i64 last_mr = -19;
        int mounted = 0;
        for (u32 f = 0; f < fs_cnt; f++) {
            i64 mr = sys_mount(dev_path, sd_mnt, fs_list[f], 0x0c00UL, 0);
            if (mr == 0) { mounted = 1; break; }
            last_mr = mr;
        }
        if (mounted) {
            i64 vr = verify_sd_target(sd_mnt, need_bytes);
            if (vr == 0) {
                u64 dl = str_len(dev_path);
                if (dl < dev_cap) mem_copy(dev_used, dev_path, dl + 1);
                return 0;
            }
            if (vr == -28) saw_enospc = 1;
            else if (vr == -30) saw_erofs = 1;
            diag_append_cand(c, ",v=", vr);
            sys_umount2(sd_mnt, 0);
        } else {
            diag_append_cand(c, ",m=", last_mr);
        }
    }

    sys_rmdir(sd_mnt);
    if (seen_exfat && !seen_fat && !saw_enospc && !saw_erofs) *flags_out |= 0x10UL;
    if (saw_enospc) return -28;
    if (saw_erofs) return -30;
    return -19;
}

static void publish_progress(u32 seq, u32 stage, u64 done, u64 total, i64 err) {
    struct dump_progress pr;
    mem_zero(&pr, sizeof(pr));
    mem_copy(pr.magic, PROG_MAGIC, 8);
    pr.seq = seq;
    pr.stage = stage;
    pr.bytes_done = done;
    pr.total_bytes = total;
    pr.error = err;
    char tmp[160], dst[160];
    if (!join_path(tmp, sizeof(tmp), g_job_dir, "progress.tmp") &&
        !join_path(dst, sizeof(dst), g_job_dir, "progress")) {
        write_file_atomic(tmp, dst, &pr, sizeof(pr), 0600, 0);
    }
}

static void handle_dump_to_sd(const struct rpc_req *req, struct rpc_resp *resp) {
    if (!is_allowed_block_name(req->target)) { resp->error = -13; return; }
    char raw_dev[96];
    if (join_path(raw_dev, sizeof(raw_dev), "/dev", req->target)) { resp->error = -36; return; }
    i64 src_fd = sys_open(raw_dev, A64_OPEN_RO, 0);
    if (src_fd < 0) { resp->error = src_fd; return; }

    u64 total = 0;
    i64 r = get_block_size(src_fd, &total, 0);
    if (r || total == 0) { sys_close(src_fd); resp->error = r ? r : -22; return; }
    resp->total_size = total;

    char sd_root[160], sd_dev[64];
    sd_root[0] = 0;
    sd_dev[0] = 0;
    int we_mounted = 0;
    u64 need_bytes = total + 4UL * 1024UL * 1024UL;
    g_sd_diag_len = 0;
    g_sd_diag[0] = 0;
    i64 stage1_err = -19;

    if (find_mounted_sd(sd_root, sizeof(sd_root), sd_dev, sizeof(sd_dev), need_bytes, &stage1_err) != 0) {
        if (join_path(sd_root, sizeof(sd_root), g_job_dir, "sd_mnt")) {
            sys_close(src_fd); resp->error = -36; return;
        }
        i64 mr = mount_best_sd_partition(sd_root, sd_dev, sizeof(sd_dev), need_bytes, &resp->flags);
        if (mr != 0) {
            sys_close(src_fd);
            if (mr == -19 && (stage1_err == -28 || stage1_err == -30)) mr = stage1_err;
            if (g_sd_diag_len == 0) diag_append_str("none");
            write_out_raw(g_sd_diag, g_sd_diag_len, resp);
            publish_progress(req->seq, 90, 0, total, mr);
            resp->error = mr;
            return;
        }
        we_mounted = 1;
    }

    publish_progress(req->seq, 1, 0, total, 0);

    char backup_dir[256], dst_tmp[300], dst_final[300], sha_path[300], fname[64], fname_tmp[72], fname_sha[72];
    if (join_path(backup_dir, sizeof(backup_dir), sd_root, "A7IV_BACKUP")) { r = -36; goto cleanup_sd; }

    u64 tl = str_len(req->target);
    mem_copy(fname, req->target, tl); mem_copy(fname + tl, ".bin", 5);
    mem_copy(fname_tmp, req->target, tl); mem_copy(fname_tmp + tl, ".bin.tmp", 9);
    mem_copy(fname_sha, req->target, tl); mem_copy(fname_sha + tl, ".sha256", 8);

    if (join_path(dst_tmp, sizeof(dst_tmp), backup_dir, fname_tmp) ||
        join_path(dst_final, sizeof(dst_final), backup_dir, fname) ||
        join_path(sha_path, sizeof(sha_path), backup_dir, fname_sha)) {
        r = -36;
        goto cleanup_sd;
    }

    sys_unlink(dst_tmp);
    i64 out_fd = sys_open(dst_tmp, A64_OPEN_TRUNC, 0644);
    if (out_fd < 0) { r = out_fd; goto cleanup_sd; }

    struct Sha256 ctx;
    sha_init(&ctx);
    u64 done = 0;
    u64 last_report = 0;
    while (done < total) {
        u64 n = total - done;
        if (n > READ_CHUNK_MAX) n = READ_CHUNK_MAX;
        r = pread_exact(src_fd, g_chunk_buf, n, done);
        if (r) { sys_close(out_fd); sys_unlink(dst_tmp); goto cleanup_sd; }
        r = write_all_fd(out_fd, g_chunk_buf, n);
        if (r) { sys_close(out_fd); sys_unlink(dst_tmp); goto cleanup_sd; }
        sha_update(&ctx, g_chunk_buf, n);
        done += n;
        if (done - last_report >= 1024UL * 1024UL || done == total) {
            publish_progress(req->seq, 2, done, total, 0);
            last_report = done;
        }
    }

    publish_progress(req->seq, 3, done, total, 0);
    r = sys_fsync(out_fd);
    i64 oc = sys_close(out_fd);
    if (r || oc) { sys_unlink(dst_tmp); r = r ? r : oc; goto cleanup_sd; }

    r = sys_rename(dst_tmp, dst_final);
    if (r) { sys_unlink(dst_tmp); goto cleanup_sd; }

    sha_final(&ctx, resp->sha_a);

    char sha_line[128];
    fmt_hex(sha_line, resp->sha_a, 32);
    sha_line[64] = ' '; sha_line[65] = ' ';
    u64 flen = str_len(fname);
    mem_copy(sha_line + 66, fname, flen);
    sha_line[66 + flen] = '\n';
    i64 sfd = sys_open(sha_path, A64_OPEN_TRUNC, 0644);
    if (sfd >= 0) {
        write_all_fd(sfd, sha_line, 67 + flen);
        sys_fsync(sfd);
        sys_close(sfd);
    }
    sys_sync();

    g_sd_diag_len = 0;
    g_sd_diag[0] = 0;
    if (sd_dev[0]) {
        diag_append_str("SD(");
        diag_append_str(sd_dev);
        diag_append_str("):/A7IV_BACKUP/");
    } else {
        diag_append_str("SD:/A7IV_BACKUP/");
    }
    diag_append_str(fname);
    write_out_raw(g_sd_diag, g_sd_diag_len, resp);

    resp->extra1 = (i64)done;
    resp->flags = we_mounted ? 2 : 1;
    publish_progress(req->seq, 4, done, total, 0);
    r = 0;

cleanup_sd:
    sys_close(src_fd);
    if (we_mounted) {
        sys_sync();
        sys_umount2(sd_root, 0);
        sys_rmdir(sd_root);
    }
    if (r) publish_progress(req->seq, 90, 0, total, r);
    resp->error = r;
}

static void cleanup_job_dir(void) {
    static const char *const names[] = {
        "worker", "launch", "ready", "ready.tmp", "exec_failure",
        "req", "resp", "resp.tmp", "out.bin", "out.tmp",
        "progress", "progress.tmp", "p1_table"
    };
    char p[160];
    for (u32 i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
        if (!join_path(p, sizeof(p), g_job_dir, names[i])) sys_unlink(p);
    }
    sys_rmdir(g_job_dir);
}

__attribute__((used))
void worker_main(u64 *sp) {
    u64 argc = sp[0];
    const char **argv = (const char **)(sp + 1);

    for (i64 fd = 0; fd < 4096; fd++) sys_close(fd);

    if (argc < 5) sys_exit(2);
    if (parse_u64_dec(argv[1], &g_loader_pid)) sys_exit(3);
    u64 dir_len = str_len(argv[2]);
    if (dir_len == 0 || dir_len >= sizeof(g_job_dir)) sys_exit(4);
    mem_copy(g_job_dir, argv[2], dir_len + 1);
    if (parse_hex(argv[3], g_nonce, 16)) sys_exit(5);
    if (parse_u64_dec(argv[4], &g_idle_timeout) || g_idle_timeout == 0 || g_idle_timeout > 3600) {
        g_idle_timeout = 600;
    }

    i64 ppid = sys_getppid();
    for (u32 i = 0; ppid != 1 && i < 100; i++) {
        sys_nanosleep(0, 1000000);
        ppid = sys_getppid();
    }

    char wp[160];
    if (!join_path(wp, sizeof(wp), g_job_dir, "worker")) sys_unlink(wp);

    struct ready_record ready;
    mem_zero(&ready, sizeof(ready));
    mem_copy(ready.magic, READY_MAGIC, 8);
    mem_copy(ready.nonce, g_nonce, 16);
    ready.version = 1;
    ready.euid = sys_geteuid();
    ready.pid = sys_getpid();
    ready.ppid = ppid;
    ready.loader_pid = (i64)g_loader_pid;

    struct a64_statfs fs;
    i64 fsr = sys_statfs("/tmp_wbshd", &fs);
    if (!fsr) ready.fs_avail = (i64)((u64)fs.f_bsize * (u64)fs.f_bavail);

    u8 d4[4];
    i64 dn = read_file_all("/setting/updater/dat4", d4, sizeof(d4));
    if (dn == 2 && is_valid_bcd_version(d4)) {
        ready.dat4[0] = d4[0];
        ready.dat4[1] = d4[1];
        ready.dat4_ok = 1;
    }
    ready.p1_mounted = (check_p1_unmounted() == 0) ? 0 : 1;
    i64 p1fd = sys_open("/dev/cnflasha1", A64_OPEN_RO, 0);
    if (p1fd >= 0) {
        get_block_size(p1fd, &ready.p1_bytes, 0);
        sys_close(p1fd);
    }

    if (ready.euid != 0 || ready.ppid != 1) {
        ready.error = -13;
    } else if (fsr || fs.f_type != 0x1021994L) {
        ready.error = fsr ? fsr : -22;
    }

    char rtmp[160], rdst[160];
    join_path(rtmp, sizeof(rtmp), g_job_dir, "ready.tmp");
    join_path(rdst, sizeof(rdst), g_job_dir, "ready");
    write_file_atomic(rtmp, rdst, &ready, sizeof(ready), 0600, 0);
    if (ready.error) sys_exit(1);

    char req_path[160], resp_tmp[160], resp_dst[160];
    join_path(req_path, sizeof(req_path), g_job_dir, "req");
    join_path(resp_tmp, sizeof(resp_tmp), g_job_dir, "resp.tmp");
    join_path(resp_dst, sizeof(resp_dst), g_job_dir, "resp");

    u32 expected_seq = 1;
    u32 partial_tries = 0;
    i64 last_active = sys_clock_mono_sec();
    for (;;) {
        struct rpc_req req;
        i64 rn = read_file_all(req_path, (u8 *)&req, sizeof(req));
        if (rn == -2) {
            partial_tries = 0;
            i64 now = sys_clock_mono_sec();
            if (now >= 0 && last_active >= 0 && (u64)(now - last_active) >= g_idle_timeout) {
                break;
            }
            i64 sleep_ns = (now >= 0 && last_active >= 0 && (now - last_active) <= 2) ? 2000000 : 20000000;
            sys_nanosleep(0, sleep_ns);
            continue;
        }
        if (rn >= 0 && (rn < (i64)sizeof(req) || !mem_eq(req.end_magic, REQ_END_MAGIC, 8))) {
            if (++partial_tries <= 50) {
                sys_nanosleep(0, 2000000);
                continue;
            }
        }
        partial_tries = 0;
        sys_unlink(req_path);
        last_active = sys_clock_mono_sec();

        struct rpc_resp resp;
        mem_zero(&resp, sizeof(resp));
        mem_copy(resp.magic, RESP_MAGIC, 8);
        mem_copy(resp.nonce, g_nonce, 16);

        if (rn != (i64)sizeof(req) ||
            !mem_eq(req.magic, REQ_MAGIC, 8) ||
            !mem_eq(req.end_magic, REQ_END_MAGIC, 8) ||
            !mem_eq(req.nonce, g_nonce, 16) ||
            req.seq != expected_seq) {
            resp.seq = (rn == (i64)sizeof(req)) ? req.seq : 0;
            resp.op  = (rn == (i64)sizeof(req)) ? req.op  : 0;
            resp.error = -84;
            write_file_atomic(resp_tmp, resp_dst, &resp, sizeof(resp), 0600, 0);
            continue;
        }

        resp.seq = req.seq;
        resp.op  = req.op;
        expected_seq++;
        req.target[sizeof(req.target) - 1] = 0;

        int exit_now = 0;
        switch (req.op) {
            case OP_PING:            handle_ping(&resp); break;
            case OP_LIST_PARTITIONS: handle_list_partitions(&resp); break;
            case OP_READ_BLOCK:      handle_read_block(&req, &resp); break;
            case OP_HASH_BLOCK:      handle_hash_block(&req, &resp); break;
            case OP_WRITE_DAT4:      handle_write_dat4(&req, &resp); break;
            case OP_P1_COMMIT:       handle_p1_commit(&req, &resp); break;
            case OP_DUMP_TO_SD:      handle_dump_to_sd(&req, &resp); break;
            case OP_EXIT:            resp.error = 0; exit_now = 1; break;
            default:                 resp.error = -38; break;
        }

        write_file_atomic(resp_tmp, resp_dst, &resp, sizeof(resp), 0600, 0);
        if (exit_now) {
            sys_nanosleep(0, 200000000);
            break;
        }
    }

    cleanup_job_dir();
    sys_exit(0);
}

__asm__(
    ".section .text._start, \"ax\", %progbits\n"
    ".global _start\n"
    ".type _start, %function\n"
    "_start:\n"
    "  mov x0, sp\n"
    "  bl worker_main\n"
    "  mov x0, #127\n"
    "  mov x8, #94\n"
    "  svc #0\n"
    ".size _start, . - _start\n"
);
