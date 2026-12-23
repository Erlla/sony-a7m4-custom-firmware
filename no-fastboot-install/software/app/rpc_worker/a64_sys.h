/* Freestanding AArch64 Linux syscall and low-level I/O helpers (zero libc). */
#ifndef M4_RPC_A64_SYS_H
#define M4_RPC_A64_SYS_H

typedef unsigned long u64;
typedef long i64;
typedef unsigned int u32;
typedef int i32;
typedef unsigned short u16;
typedef unsigned char u8;

enum {
    A64_O_RDONLY    = 0,
    A64_O_WRONLY    = 1,
    A64_O_RDWR      = 2,
    A64_O_CREAT     = 0100,
    A64_O_EXCL      = 0200,
    A64_O_TRUNC     = 01000,
    A64_O_DIRECTORY = 040000,
    A64_O_NOFOLLOW  = 0100000,
    A64_O_CLOEXEC   = 02000000,
    A64_OPEN_RO     = A64_O_CLOEXEC | A64_O_NOFOLLOW | A64_O_RDONLY,
    A64_OPEN_DIR    = A64_OPEN_RO | A64_O_DIRECTORY,
    A64_OPEN_CREATE = A64_O_CLOEXEC | A64_O_NOFOLLOW | A64_O_WRONLY | A64_O_CREAT | A64_O_EXCL,
    A64_OPEN_TRUNC  = A64_O_CLOEXEC | A64_O_NOFOLLOW | A64_O_WRONLY | A64_O_CREAT | A64_O_TRUNC
};

#define AT_FDCWD     (-100)
#define BLKRRPART    0x125FUL
#define BLKGETSIZE64 0x80081272UL

struct a64_statfs {
    i64 f_type, f_bsize, f_blocks, f_bfree, f_bavail, f_files, f_ffree;
    u64 f_fsid;
    i64 f_namelen, f_frsize, f_flags;
    i64 f_spare[4];
};
_Static_assert(sizeof(struct a64_statfs) == 120, "statfs ABI");

struct a64_stat {
    u64 st_dev;
    u64 st_ino;
    u32 st_mode;
    u32 st_nlink;
    u32 st_uid;
    u32 st_gid;
    u64 st_rdev;
    u64 __pad1;
    i64 st_size;
    i32 st_blksize;
    i32 __pad2;
    i64 st_blocks;
    i64 st_atime_sec, st_atime_nsec;
    i64 st_mtime_sec, st_mtime_nsec;
    i64 st_ctime_sec, st_ctime_nsec;
    u32 __unused[2];
};
_Static_assert(sizeof(struct a64_stat) == 128, "stat ABI");

static inline i64 sys6(i64 nr, i64 a, i64 b, i64 c, i64 d, i64 e, i64 f) {
    register i64 x0 __asm__("x0") = a;
    register i64 x1 __asm__("x1") = b;
    register i64 x2 __asm__("x2") = c;
    register i64 x3 __asm__("x3") = d;
    register i64 x4 __asm__("x4") = e;
    register i64 x5 __asm__("x5") = f;
    register i64 x8 __asm__("x8") = nr;
    __asm__ volatile("svc 0"
                     : "+r"(x0)
                     : "r"(x1), "r"(x2), "r"(x3), "r"(x4), "r"(x5), "r"(x8)
                     : "memory", "cc");
    return x0;
}

static inline i64 sys_ioctl(i64 fd, u64 req, u64 arg) { return sys6(29, fd, (i64)req, (i64)arg, 0, 0, 0); }
static inline i64 sys_mkdirat(const char *p, i64 mode) { return sys6(34, AT_FDCWD, (i64)p, mode, 0, 0, 0); }
static inline i64 sys_unlink(const char *p) { return sys6(35, AT_FDCWD, (i64)p, 0, 0, 0, 0); }
static inline i64 sys_rmdir(const char *p) { return sys6(35, AT_FDCWD, (i64)p, 0x200, 0, 0, 0); }
static inline i64 sys_rename(const char *o, const char *n) { return sys6(38, AT_FDCWD, (i64)o, AT_FDCWD, (i64)n, 0, 0); }
static inline i64 sys_umount2(const char *target, i64 flags) { return sys6(39, (i64)target, flags, 0, 0, 0, 0); }
static inline i64 sys_mount(const char *src, const char *tgt, const char *fstype, u64 flags, const void *data) {
    return sys6(40, (i64)src, (i64)tgt, (i64)fstype, (i64)flags, (i64)data, 0);
}
static inline i64 sys_statfs(const char *p, struct a64_statfs *st) { return sys6(43, (i64)p, (i64)st, 0, 0, 0, 0); }
static inline i64 sys_open(const char *p, i64 flags, i64 mode) { return sys6(56, AT_FDCWD, (i64)p, flags, mode, 0, 0); }
static inline i64 sys_close(i64 fd) { return sys6(57, fd, 0, 0, 0, 0, 0); }
static inline i64 sys_getdents64(i64 fd, void *buf, u64 n) { return sys6(61, fd, (i64)buf, (i64)n, 0, 0, 0); }
static inline i64 sys_read(i64 fd, void *buf, u64 n) { return sys6(63, fd, (i64)buf, (i64)n, 0, 0, 0); }
static inline i64 sys_write(i64 fd, const void *buf, u64 n) { return sys6(64, fd, (i64)buf, (i64)n, 0, 0, 0); }
static inline i64 sys_pread(i64 fd, void *buf, u64 n, u64 off) { return sys6(67, fd, (i64)buf, (i64)n, (i64)off, 0, 0); }
static inline i64 sys_pwrite(i64 fd, const void *buf, u64 n, u64 off) { return sys6(68, fd, (i64)buf, (i64)n, (i64)off, 0, 0); }
static inline i64 sys_fstat(i64 fd, struct a64_stat *st) { return sys6(80, fd, (i64)st, 0, 0, 0, 0); }
static inline i64 sys_sync(void) { return sys6(81, 0, 0, 0, 0, 0, 0); }
static inline i64 sys_fsync(i64 fd) { return sys6(82, fd, 0, 0, 0, 0, 0); }
static inline i64 sys_nanosleep(i64 sec, i64 nsec) {
    i64 ts[2] = {sec, nsec};
    return sys6(101, (i64)ts, 0, 0, 0, 0, 0);
}
static inline i64 sys_clock_mono_sec(void) {
    i64 ts[2] = {0, 0};
    i64 r = sys6(113, 1, (i64)ts, 0, 0, 0, 0);
    return r ? r : ts[0];
}
static inline i64 sys_setsid(void) { return sys6(157, 0, 0, 0, 0, 0, 0); }
static inline i64 sys_getpid(void) { return sys6(172, 0, 0, 0, 0, 0, 0); }
static inline i64 sys_getppid(void) { return sys6(173, 0, 0, 0, 0, 0, 0); }
static inline i64 sys_geteuid(void) { return sys6(175, 0, 0, 0, 0, 0, 0); }
static inline i64 sys_fork(void) { return sys6(220, 17, 0, 0, 0, 0, 0); }
static inline i64 sys_execve(const char *path, char *const argv[], char *const envp[]) {
    return sys6(221, (i64)path, (i64)argv, (i64)envp, 0, 0, 0);
}
static inline i64 sys_wait4(i64 pid, u32 *status) { return sys6(260, pid, (i64)status, 0, 0, 0, 0); }
static inline void sys_exit(i64 code) {
    sys6(94, code, 0, 0, 0, 0, 0);
    for (;;) {}
}

#define A64_HELPER   static __attribute__((unused))
#define A64_NOINLINE static __attribute__((unused, noinline))

A64_NOINLINE void mem_zero(void *dst, u64 n) {
    u8 *p = (u8 *)dst;
    for (u64 i = 0; i < n; i++) p[i] = 0;
}
A64_NOINLINE void mem_copy(void *dst, const void *src, u64 n) {
    u8 *d = (u8 *)dst;
    const u8 *s = (const u8 *)src;
    for (u64 i = 0; i < n; i++) d[i] = s[i];
}
A64_NOINLINE int mem_eq(const void *a, const void *b, u64 n) {
    const u8 *x = (const u8 *)a, *y = (const u8 *)b;
    for (u64 i = 0; i < n; i++) if (x[i] != y[i]) return 0;
    return 1;
}
A64_NOINLINE u64 str_len(const char *s) {
    u64 n = 0;
    while (s[n]) n++;
    return n;
}
A64_NOINLINE int str_eq(const char *a, const char *b) {
    u64 la = str_len(a), lb = str_len(b);
    return la == lb && mem_eq(a, b, la);
}
A64_NOINLINE int str_starts_with(const char *s, const char *prefix) {
    u64 lp = str_len(prefix);
    for (u64 i = 0; i < lp; i++) if (s[i] != prefix[i]) return 0;
    return 1;
}
A64_NOINLINE u32 fmt_u64_dec(char *out, u64 v) {
    char tmp[24];
    u32 n = 0;
    do { tmp[n++] = (char)('0' + (v % 10)); v /= 10; } while (v && n < sizeof(tmp));
    for (u32 i = 0; i < n; i++) out[i] = tmp[n - 1 - i];
    out[n] = 0;
    return n;
}
A64_HELPER int parse_u64_dec(const char *s, u64 *out) {
    if (!s || !s[0]) return -22;
    u64 v = 0;
    u32 n = 0;
    while (s[n]) {
        if (s[n] < '0' || s[n] > '9' || n >= 19) return -22;
        v = v * 10 + (u64)(s[n] - '0');
        n++;
    }
    *out = v;
    return 0;
}
A64_HELPER void fmt_hex(char *out, const u8 *src, u64 n) {
    static const char hx[] = "0123456789abcdef";
    for (u64 i = 0; i < n; i++) {
        out[i * 2] = hx[src[i] >> 4];
        out[i * 2 + 1] = hx[src[i] & 0x0f];
    }
    out[n * 2] = 0;
}
A64_HELPER int parse_hex(const char *s, u8 *out, u64 n) {
    for (u64 i = 0; i < n; i++) {
        u8 b = 0;
        for (int k = 0; k < 2; k++) {
            char c = s[i * 2 + (u64)k];
            u8 v;
            if (c >= '0' && c <= '9') v = (u8)(c - '0');
            else if (c >= 'a' && c <= 'f') v = (u8)(c - 'a' + 10);
            else if (c >= 'A' && c <= 'F') v = (u8)(c - 'A' + 10);
            else return -22;
            b = (u8)((b << 4) | v);
        }
        out[i] = b;
    }
    return s[n * 2] == 0 ? 0 : -22;
}

A64_NOINLINE i64 write_all_fd(i64 fd, const void *data, u64 n) {
    u64 done = 0;
    u32 calls = 0;
    while (done < n && ++calls <= 4096) {
        i64 r = sys_write(fd, (const u8 *)data + done, n - done);
        if (r == -4) continue;
        if (r <= 0 || (u64)r > n - done) return r < 0 ? r : -5;
        done += (u64)r;
    }
    return done == n ? 0 : -11;
}
A64_HELPER i64 save_new_file(const char *path, const void *data, u64 n, i64 mode) {
    i64 fd = sys_open(path, A64_OPEN_CREATE, mode);
    if (fd < 0) return fd;
    i64 r = write_all_fd(fd, data, n);
    i64 c = sys_close(fd);
    return r ? r : c;
}
A64_NOINLINE i64 pread_exact(i64 fd, void *buf, u64 n, u64 off) {
    u64 done = 0;
    u32 calls = 0;
    while (done < n && ++calls <= 4096) {
        i64 r = sys_pread(fd, (u8 *)buf + done, n - done, off + done);
        if (r == -4) continue;
        if (r <= 0 || (u64)r > n - done) return r < 0 ? r : -5;
        done += (u64)r;
    }
    return done == n ? 0 : -11;
}
A64_HELPER i64 pwrite_exact(i64 fd, const void *buf, u64 n, u64 off, i64 *calls_out, i64 *bytes_out) {
    u64 done = 0;
    u32 calls = 0;
    while (done < n && ++calls <= 4096) {
        if (calls_out) (*calls_out)++;
        i64 r = sys_pwrite(fd, (const u8 *)buf + done, n - done, off + done);
        if (r == -4) continue;
        if (r <= 0 || (u64)r > n - done) return r < 0 ? r : -5;
        done += (u64)r;
        if (bytes_out) (*bytes_out) += r;
    }
    return done == n ? 0 : -11;
}
A64_NOINLINE i64 read_file_all(const char *path, u8 *out, u64 cap) {
    i64 fd = sys_open(path, A64_OPEN_RO, 0);
    if (fd < 0) return fd;
    u64 done = 0;
    u32 calls = 0;
    i64 res = -75;
    while (done < cap && ++calls <= 4096) {
        i64 r = sys_read(fd, out + done, cap - done);
        if (r == -4) continue;
        if (r < 0) { res = r; break; }
        if (r == 0) { res = (i64)done; break; }
        if ((u64)r > cap - done) { res = -5; break; }
        done += (u64)r;
    }
    if (done == cap && res == -75) {
        u8 extra = 0;
        i64 r;
        do { r = sys_read(fd, &extra, 1); } while (r == -4);
        if (r == 0) res = (i64)done;
        else if (r < 0) res = r;
    }
    i64 c = sys_close(fd);
    return c ? c : res;
}
A64_NOINLINE i64 write_file_atomic(const char *tmp_path, const char *dst_path, const void *data, u64 n, i64 mode, int do_fsync) {
    sys_unlink(tmp_path);
    i64 fd = sys_open(tmp_path, A64_OPEN_TRUNC, mode);
    if (fd < 0) return fd;
    i64 r = write_all_fd(fd, data, n);
    if (!r && do_fsync) r = sys_fsync(fd);
    i64 c = sys_close(fd);
    if (r) { sys_unlink(tmp_path); return r; }
    if (c) { sys_unlink(tmp_path); return c; }
    r = sys_rename(tmp_path, dst_path);
    if (r) sys_unlink(tmp_path);
    return r;
}
A64_NOINLINE int join_path(char *out, u64 cap, const char *dir, const char *name) {
    u64 ld = str_len(dir), ln = str_len(name);
    if (ld + 1 + ln + 1 > cap) return -36;
    mem_copy(out, dir, ld);
    out[ld] = '/';
    mem_copy(out + ld + 1, name, ln);
    out[ld + 1 + ln] = 0;
    return 0;
}

#endif
