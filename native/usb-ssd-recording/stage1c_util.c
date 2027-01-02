/*
 * stage1c_util.c — Shared in-PH[28] freestanding AArch64 utilities for Stage 1C AP TUs.
 *
 * Compiled with -mcpu=cortex_a53-neon-fp_armv8 -Xclang -target-feature -Xclang -neon
 * -Xclang -target-feature -Xclang -fp-armv8 -mgeneral-regs-only -mno-outline-atomics
 * -mstrict-align -fpie -Oz -fno-inline-functions -mllvm -enable-machine-outliner=always
 * -ffunction-sections -fdata-sections -fvisibility=hidden.
 *
 * Guarantees: 0 .data, 0 relocs, 0 ARMv8.1 LSE, 0 FP/SIMD, 0 PH[26] cross-calls.
 */
#if defined(__clang__) && defined(__aarch64__)
#pragma clang attribute push (__attribute__((target("no-neon,no-fp-armv8,no-sha2,no-aes"))), apply_to = function)
#endif

#include "stage1c_util.h"

#pragma GCC visibility push(hidden)

/* Stock appFw.so & PH[28] external bindings (ZERO PH[26] 0x093a.... references!) */
extern int32_t  me_plt_fsys_get_drive_letter(const char *dev_path);           /* 0x01715450 */
extern void     native_inhibit_caution_set(void *mgr, const uint16_t *cid);   /* 0x019225e4 */
extern void    *native_caution_mgr_ptr;                                       /* 0x075aabb8 */
extern void     cdng_inhibit_caution_clear_hook(void *mgr, uint32_t id);      /* PH[28] chain head */
extern void     ltc_stock_prm_lock(void *guard);                              /* 0x02ee71e8 */
extern void     ltc_stock_prm_unlock(void *guard);                            /* 0x02ee6ec4 */
extern void     ltc_stock_prm_notify(uint32_t prm_id);                        /* 0x0256d4ec */
extern volatile uint32_t *ltc_prm_scr1003_refresh_ptr(void);                  /* 0x02916fa8 */
extern void    *ltc_prm_scr1003_refresh_meta(void);                           /* 0x02916fbc */
extern uint32_t s1c_stock_dmm62a_open(void);                                  /* 0x0313a1b8 */
extern uint32_t s1c_stock_dmm62a_close(void);                                 /* 0x0313a27c */
extern volatile uint32_t s1c_dmm62a_h0;                                       /* 0x08a8b0fc */
extern volatile uint32_t s1c_dmm62a_h1;                                       /* 0x08a8b114 */

#define S1C_NR_UNLINKAT       35L
#define S1C_NR_RENAMEAT       38L
#define S1C_NR_OPENAT         56L
#define S1C_NR_CLOSE          57L
#define S1C_NR_READ           63L
#define S1C_NR_WRITE          64L
#define S1C_NR_FSYNC          82L
#define S1C_NR_NANOSLEEP      101L
#define S1C_NR_CLOCK_GETTIME  113L

#define S1C_AT_FDCWD          (-100L)
#define S1C_O_RDONLY          0L
#define S1C_O_WRONLY          1L
#define S1C_O_CREAT           0100L
#define S1C_O_TRUNC           01000L
#define S1C_O_CLOEXEC         02000000L
#define S1C_CLOCK_MONOTONIC   1L

#define S1C_INHIBIT_CAUTION_ID      0x0395u
#define S1C_PRM_ID_SCR1003_REFRESH  0x1B83u

static inline long s1c_sys1(long nr, long a0) {
    register long x8 __asm__("x8") = nr;
    register long x0 __asm__("x0") = a0;
    __asm__ volatile("svc #0" : "+r"(x0) : "r"(x8) : "memory");
    return x0;
}

static inline long s1c_sys2(long nr, long a0, long a1) {
    register long x8 __asm__("x8") = nr;
    register long x0 __asm__("x0") = a0;
    register long x1 __asm__("x1") = a1;
    __asm__ volatile("svc #0" : "+r"(x0) : "r"(x8), "r"(x1) : "memory");
    return x0;
}

static inline long s1c_sys3(long nr, long a0, long a1, long a2) {
    register long x8 __asm__("x8") = nr;
    register long x0 __asm__("x0") = a0;
    register long x1 __asm__("x1") = a1;
    register long x2 __asm__("x2") = a2;
    __asm__ volatile("svc #0" : "+r"(x0) : "r"(x8), "r"(x1), "r"(x2) : "memory");
    return x0;
}

static inline long s1c_sys4(long nr, long a0, long a1, long a2, long a3) {
    register long x8 __asm__("x8") = nr;
    register long x0 __asm__("x0") = a0;
    register long x1 __asm__("x1") = a1;
    register long x2 __asm__("x2") = a2;
    register long x3 __asm__("x3") = a3;
    __asm__ volatile("svc #0" : "+r"(x0) : "r"(x8), "r"(x1), "r"(x2), "r"(x3) : "memory");
    return x0;
}

void s1c_memzero(void *dst, size_t n) {
    uint8_t *p = (uint8_t *)dst;
    for (size_t i = 0u; i < n; i++) {
        p[i] = 0u;
    }
}

void s1c_memcpy(void *dst, const void *src, size_t n) {
    uint8_t *d = (uint8_t *)dst;
    const uint8_t *s = (const uint8_t *)src;
    for (size_t i = 0u; i < n; i++) {
        d[i] = s[i];
    }
}

int s1c_memeq(const void *a, const void *b, size_t n) {
    const uint8_t *pa = (const uint8_t *)a;
    const uint8_t *pb = (const uint8_t *)b;
    for (size_t i = 0u; i < n; i++) {
        if (pa[i] != pb[i]) {
            return 0;
        }
    }
    return 1;
}

uint32_t s1c_crc32(const uint8_t *data, size_t len) {
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = 0u; i < len; i++) {
        crc ^= (uint32_t)data[i];
        for (unsigned b = 0u; b < 8u; b++) {
            crc = (crc >> 1u) ^ (0xEDB88320u & (0u - (crc & 1u)));
        }
    }
    return ~crc;
}

/* FNV-1a-32 over [0..len) with bytes [12..15] treated as 0 (matches len==12 plain FNV-1a-32 too). */
uint32_t s1c_fnv1a32_skip12(const uint8_t *buf, size_t len) {
    uint32_t h = 0x811C9DC5u;
    for (size_t i = 0u; i < len; i++) {
        uint8_t b = (i >= 12u && i < 16u) ? 0u : buf[i];
        h ^= (uint32_t)b;
        h *= 0x01000193u;
    }
    return h;
}

void s1c_unlink_vfs(const char *path) {
    (void)s1c_sys3(S1C_NR_UNLINKAT, S1C_AT_FDCWD, (long)path, 0L);
}

void s1c_sync_dir(const char *dir_path) {
    if (!dir_path) {
        return;
    }
    long dfd = s1c_sys4(S1C_NR_OPENAT, S1C_AT_FDCWD, (long)dir_path,
                        S1C_O_RDONLY | S1C_O_CLOEXEC, 0L);
    if (dfd >= 0L) {
        (void)s1c_sys1(S1C_NR_FSYNC, dfd);
        (void)s1c_sys1(S1C_NR_CLOSE, dfd);
    }
}

int s1c_write_atomic_vfs(const char *tmp_path, const char *dst_path,
                         const char *sync_dir, const void *buf,
                         size_t len, long mode) {
    long fd = s1c_sys4(S1C_NR_OPENAT, S1C_AT_FDCWD, (long)tmp_path,
                       S1C_O_WRONLY | S1C_O_CREAT | S1C_O_TRUNC | S1C_O_CLOEXEC, mode);
    if (fd < 0L) {
        return 0;
    }
    const uint8_t *src = (const uint8_t *)buf;
    size_t sent = 0u;
    while (sent < len) {
        long w = s1c_sys3(S1C_NR_WRITE, fd, (long)(src + sent), (long)(len - sent));
        if (w == -4L) {
            continue; /* [L7] EINTR retry */
        }
        if (w <= 0L) {
            (void)s1c_sys1(S1C_NR_CLOSE, fd);
            s1c_unlink_vfs(tmp_path);
            return 0;
        }
        sent += (size_t)w;
    }
    long sy = s1c_sys1(S1C_NR_FSYNC, fd);
    long cl = s1c_sys1(S1C_NR_CLOSE, fd);
    if (sy != 0L || cl != 0L ||
        s1c_sys4(S1C_NR_RENAMEAT, S1C_AT_FDCWD, (long)tmp_path,
                 S1C_AT_FDCWD, (long)dst_path) < 0L) {
        s1c_unlink_vfs(tmp_path);
        return 0;
    }
    if (sync_dir) {
        s1c_sync_dir(sync_dir);
    }
    return 1;
}

static long s1c_read_loop(long fd, uint8_t *dst, size_t cap) {
    size_t got = 0u;
    while (got < cap) {
        long r = s1c_sys3(S1C_NR_READ, fd, (long)(dst + got), (long)(cap - got));
        if (r == -4L) {
            continue; /* [L7] EINTR retry */
        }
        if (r < 0L) {
            return -1L;
        }
        if (r == 0L) {
            break;
        }
        got += (size_t)r;
    }
    return (long)got;
}

int s1c_read_vfs_bounded(const char *path, void *buf, size_t max_len) {
    long fd = s1c_sys4(S1C_NR_OPENAT, S1C_AT_FDCWD, (long)path,
                       S1C_O_RDONLY | S1C_O_CLOEXEC, 0L);
    if (fd < 0L) {
        return -1;
    }
    long got = s1c_read_loop(fd, (uint8_t *)buf, max_len + 1u);
    long cl = s1c_sys1(S1C_NR_CLOSE, fd);
    if (got < 0L || cl != 0L) {
        return -1;
    }
    return (int)got;
}

int s1c_read_vfs_exact(const char *path, void *buf, size_t exact_len) {
    long fd = s1c_sys4(S1C_NR_OPENAT, S1C_AT_FDCWD, (long)path,
                       S1C_O_RDONLY | S1C_O_CLOEXEC, 0L);
    if (fd < 0L) {
        return 0;
    }
    long got = s1c_read_loop(fd, (uint8_t *)buf, exact_len);
    uint8_t extra = 0u;
    long more = (got == (long)exact_len) ? s1c_read_loop(fd, &extra, 1u) : -1L;
    long cl = s1c_sys1(S1C_NR_CLOSE, fd);
    return (got == (long)exact_len && more == 0L && cl == 0L) ? 1 : 0;
}

int s1c_monotonic_us(uint64_t *out_us) {
    struct {
        int64_t tv_sec;
        int64_t tv_nsec;
    } ts;
    ts.tv_sec = 0;
    ts.tv_nsec = 0;
    if (s1c_sys2(S1C_NR_CLOCK_GETTIME, S1C_CLOCK_MONOTONIC, (long)&ts) != 0L ||
        ts.tv_sec < 0 || ts.tv_nsec < 0) {
        return 0;
    }
    if (out_us) {
        *out_us = (uint64_t)ts.tv_sec * 1000000ULL + (uint64_t)(ts.tv_nsec / 1000L);
    }
    return 1;
}

void s1c_sleep_us(uint32_t us) {
    if (us == 0u) {
        return;
    }
    struct {
        int64_t tv_sec;
        int64_t tv_nsec;
    } req;
    req.tv_sec  = (int64_t)(us / 1000000u);
    req.tv_nsec = (int64_t)(us % 1000000u) * 1000L;
    (void)s1c_sys2(S1C_NR_NANOSLEEP, (long)&req, 0L);
}

/* [L5] Always clear ALL upstream + downstream shared 0x0395 owners via direct BL to chain head
 * (cdng_inhibit_caution_clear_hook), then arm *slot = value and latch native_inhibit_caution_set. */
int s1c_trigger_inhibit_caution(volatile uint32_t *slot, uint32_t value) {
    void *mgr = native_caution_mgr_ptr;
    if (!mgr || !slot) {
        return 0;
    }
    uint16_t cid = (uint16_t)S1C_INHIBIT_CAUTION_ID;
    cdng_inhibit_caution_clear_hook(mgr, (uint32_t)cid);
    __atomic_store_n(slot, value, __ATOMIC_RELEASE);
    native_inhibit_caution_set(mgr, &cid);
    return 1;
}

char s1c_slot_drive(unsigned slot) {
    int32_t ch = me_plt_fsys_get_drive_letter(slot == 0u ? "/nondev/rm3" : "/nondev/rm2");
    if (ch >= 'a' && ch <= 'z') {
        ch -= ('a' - 'A');
    }
    return (ch >= 'A' && ch <= 'Z') ? (char)ch : '\0';
}

void s1c_set_menu_var0_text(void *out_var_container, const char *utf8_str) {
    if (!out_var_container) {
        return;
    }
    uint8_t *vc = (uint8_t *)out_var_container;
    *(uint32_t *)(vc + 0x2e4u) = 1u;
    *(uint32_t *)(vc + 0x00u)  = 1u;
    *(uint8_t  *)(vc + 0x90u)  = 1u;
    char *dst = (char *)(vc + 0x04u);
    s1c_memzero(dst, 0x81u);
    uint32_t len = 0u;
    if (utf8_str) {
        while (utf8_str[len] != '\0' && len < 0x80u) {
            dst[len] = utf8_str[len];
            len++;
        }
    }
    dst[len] = '\0';
    *(uint32_t *)(vc + 0x88u) = len;
    *(uint32_t *)(vc + 0x8cu) = 0u;
}

void s1c_clear_menu_vars(void *out_var_container) {
    if (!out_var_container) {
        return;
    }
    *(uint32_t *)((uint8_t *)out_var_container + 0x2e4u) = 0u;
}

void s1c_scr1003_force_repaint_inplace(void) {
    uint64_t guard = 0u;
    ltc_stock_prm_lock(&guard);
    volatile uint32_t *val_ptr = ltc_prm_scr1003_refresh_ptr();
    void *meta_ptr = ltc_prm_scr1003_refresh_meta();
    if (val_ptr) {
        uint32_t next = *val_ptr + 1u;
        *val_ptr = next;
        if (meta_ptr) {
            volatile uint32_t *sh = *(volatile uint32_t * const *)((const uint8_t *)meta_ptr + 8u);
            if (sh) {
                *sh = next;
            }
        }
        ltc_stock_prm_notify(S1C_PRM_ID_SCR1003_REFRESH);
    }
    ltc_stock_prm_unlock(&guard);
}

/* v6.25 (+0 B PH[26]): Serialize & make idempotent ALL DMM 0x62A open/close callers
 * (sequence_lut_memory_alloc @ 0x321c5cc, sequence_lut_memory_free @ 0x321c6c0,
 * and PH[26] ap_util_ensure_dmm62a) so T04 never double-allocates the 2-unit 0x62A pool
 * and half-allocated (h0 != 0) ^ (h1 != 0) states always clean up before reopen. */
static volatile uint32_t g_s1c_dmm62a_lock;

static __attribute__((noinline)) uint32_t s1c_dmm62a_exec(uint32_t is_close) {
    while (__atomic_exchange_n(&g_s1c_dmm62a_lock, 1u, __ATOMIC_ACQUIRE) != 0u) {
        __asm__ volatile("yield" ::: "memory");
    }
    uint32_t ok;
    if (is_close) {
        ok = s1c_stock_dmm62a_close();
    } else {
        uint32_t h0 = s1c_dmm62a_h0;
        uint32_t h1 = s1c_dmm62a_h1;
        if (h0 != 0u && h1 != 0u) {
            ok = 1u;
        } else {
            if (h0 != 0u || h1 != 0u) {
                (void)s1c_stock_dmm62a_close();
            }
            ok = s1c_stock_dmm62a_open();
            if (!ok && (s1c_dmm62a_h0 != 0u || s1c_dmm62a_h1 != 0u)) {
                (void)s1c_stock_dmm62a_close();
            }
        }
    }
    __atomic_store_n(&g_s1c_dmm62a_lock, 0u, __ATOMIC_RELEASE);
    return ok;
}

__attribute__((visibility("default")))
uint32_t s1c_dmm62a_open_safe(void) {
    return s1c_dmm62a_exec(0u);
}

__attribute__((visibility("default")))
uint32_t s1c_dmm62a_close_safe(void) {
    return s1c_dmm62a_exec(1u);
}

#pragma GCC visibility pop

#if defined(__clang__) && defined(__aarch64__)
#pragma clang attribute pop
#endif
