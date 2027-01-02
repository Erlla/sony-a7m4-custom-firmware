/* Shared freestanding AArch64 AP helpers (0 .data, 0 relocs, -mgeneral-regs-only, 0 LSE).
 * When compiled into unified mainline appFw.so (-DAP_MAINLINE_SHARED_UTIL), single out-of-line
 * definitions live in ap_dcal_bridge.c / ap_lut_uipc.c so -Oz -fno-inline-functions does not
 * emit duplicate copies per translation unit in PT_LOAD[26].
 * Standalone unit/menu builds (e.g. verify_hsb_menu_unicorn.py compiling hsb_ap.c alone) get
 * identical self-contained static inline fallbacks with 0 .data, 0 relocs, and 0 LSE. */
#ifndef AP_COMMON_UTIL_H
#define AP_COMMON_UTIL_H

#include <stddef.h>
#include <stdint.h>

void ap_util_ensure_dmm62a(void);

#ifdef AP_MAINLINE_SHARED_UTIL

void     ap_util_wr16_le(uint8_t *p, uint16_t v);
void     ap_util_wr32_le(uint8_t *p, uint32_t v);
uint32_t ap_util_rd32_le(const uint8_t *p);
uint32_t ap_util_crc32(const uint8_t *data, size_t len);
char     ap_util_slot_drive(unsigned slot);
void     ap_util_build_sd_path(char out[48], char drive, const char *rel);
long     ap_util_unlink(const char *path);
int      ap_util_read_exact_file(const char *path, void *buf, size_t len);
int      ap_util_write_atomic_file(const char *tmp_path, const char *dst_path, const char *sync_dir,
                                   const void *buf, size_t len, long mode, int do_fsync);
int      ap_util_cp_rpc(uint32_t *seq_var, uint32_t tag24, uint8_t op, uint32_t arg,
                        uint32_t magic, int check_hdr, uint32_t *out_val);
__attribute__((visibility("hidden"))) long     cdng_sys2(long nr, long a0, long a1);
__attribute__((visibility("hidden"))) long     cdng_sys3(long nr, long a0, long a1, long a2);
__attribute__((visibility("hidden"))) long     cdng_sys4(long nr, long a0, long a1, long a2, long a3);
__attribute__((visibility("hidden"))) long     cdng_sys6(long nr, long a0, long a1, long a2, long a3, long a4, long a5);
__attribute__((visibility("hidden"))) uint64_t cdng_rd64(const uint8_t *p);
__attribute__((visibility("hidden"))) void     cdng_wr64(uint8_t *p, uint64_t v);
__attribute__((visibility("hidden"))) void     cdng_fast_copy(void *dst_v, const void *src_v, size_t n);
__attribute__((visibility("hidden"))) uint64_t cdng_monotonic_us(void);
__attribute__((visibility("hidden"))) void     cdng_uipc_dmm_free_ex(uint32_t reply_qid, uint32_t handle, uint16_t flag16);
#define cdng_fast_bzero cdng_bzero
void     ap_tick_set_dt_ms(uint32_t dt_ms);
uint32_t ap_tick_dt_ms(void);
void     ap_tmpfs_poll_begin(int any_enabled, int suspended);
int      ap_tmpfs_gate_is_armed(void);
int      ap_tmpfs_req_should_probe(void);
void     ap_tmpfs_req_mark_handled(void);
int      ap_tmpfs_has_followup(void);
int      ap_sd_poll_should_scan(uint32_t *acc_ms, uint32_t *inited,
                                char *last_d0, char *last_d1, int ui_open);
void     ap_csnd_wake_worker(void);
uint32_t ap_remote_app_active(void);

#else

extern int32_t fsys_get_drive_letter_plt(const char *dev_path);
extern uintptr_t previous_cp_movie_format(uintptr_t destination, const void *input, uintptr_t input_bytes,
                                          uintptr_t command, void *output, uintptr_t output_bytes);

static inline long ap_util_sys4(long nr, long a0, long a1, long a2, long a3) {
    register long x8 __asm__("x8") = nr;
    register long x0 __asm__("x0") = a0;
    register long x1 __asm__("x1") = a1;
    register long x2 __asm__("x2") = a2;
    register long x3 __asm__("x3") = a3;
    __asm__ volatile("svc #0"
                     : "+r"(x0)
                     : "r"(x8), "r"(x1), "r"(x2), "r"(x3)
                     : "memory");
    return x0;
}

static inline void ap_util_wr16_le(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
}

static inline void ap_util_wr32_le(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static inline uint32_t ap_util_rd32_le(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static inline uint32_t ap_util_crc32(const uint8_t *data, size_t len) {
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = 0u; i < len; i++) {
        crc ^= (uint32_t)data[i];
        for (unsigned b = 0u; b < 8u; b++)
            crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
    }
    return ~crc;
}

static inline char ap_util_slot_drive(unsigned slot) {
    int32_t ch = fsys_get_drive_letter_plt(slot == 0u ? "/nondev/rm3" : "/nondev/rm2");
    if (ch >= 'a' && ch <= 'z')
        ch -= ('a' - 'A');
    return (ch >= 'A' && ch <= 'Z') ? (char)ch : '\0';
}

static inline void ap_util_build_sd_path(char out[48], char drive, const char *rel) {
    out[0] = drive;
    out[1] = ':';
    out[2] = '/';
    size_t i = 0u;
    while (rel[i] != '\0' && i < 44u) {
        out[3u + i] = rel[i];
        i++;
    }
    out[3u + i] = '\0';
}

static inline long ap_util_unlink(const char *path) {
    return ap_util_sys4(35L, -100L, (long)path, 0L, 0L); /* __NR_unlinkat */
}

static inline int ap_util_read_exact_file(const char *path, void *buf, size_t len) {
    long fd = ap_util_sys4(56L, -100L, (long)path, 0L | 02000000L, 0L); /* O_RDONLY|O_CLOEXEC */
    if (fd < 0L)
        return 0;
    size_t got = 0u;
    uint8_t *dst = (uint8_t *)buf;
    while (got < len) {
        long r = ap_util_sys4(63L, fd, (long)(dst + got), (long)(len - got), 0L); /* __NR_read */
        if (r <= 0L)
            break;
        got += (size_t)r;
    }
    uint8_t extra = 0u;
    long more = (got == len) ? ap_util_sys4(63L, fd, (long)&extra, 1L, 0L) : -1L;
    long cl = ap_util_sys4(57L, fd, 0L, 0L, 0L); /* __NR_close */
    return (got == len && more == 0L && cl == 0L) ? 1 : 0;
}

static inline int ap_util_write_atomic_file(const char *tmp_path, const char *dst_path,
                                            const char *sync_dir, const void *buf, size_t len,
                                            long mode, int do_fsync) {
    long flags = 1L | 0100L | 01000L | 02000000L; /* O_WRONLY|O_CREAT|O_TRUNC|O_CLOEXEC */
    long fd = ap_util_sys4(56L, -100L, (long)tmp_path, flags, mode);
    if (fd < 0L)
        return 0;
    size_t sent = 0u;
    const uint8_t *src = (const uint8_t *)buf;
    while (sent < len) {
        long w = ap_util_sys4(64L, fd, (long)(src + sent), (long)(len - sent), 0L); /* __NR_write */
        if (w <= 0L) {
            (void)ap_util_sys4(57L, fd, 0L, 0L, 0L);
            (void)ap_util_unlink(tmp_path);
            return 0;
        }
        sent += (size_t)w;
    }
    long sy = do_fsync ? ap_util_sys4(82L, fd, 0L, 0L, 0L) : 0L; /* __NR_fsync */
    long cl = ap_util_sys4(57L, fd, 0L, 0L, 0L);
    if (sy != 0L || cl != 0L || ap_util_sys4(38L, -100L, (long)tmp_path, -100L, (long)dst_path) < 0L) {
        (void)ap_util_unlink(tmp_path);
        return 0;
    }
    if (sync_dir) {
        long dfd = ap_util_sys4(56L, -100L, (long)sync_dir, 0L | 02000000L, 0L);
        if (dfd >= 0L) {
            (void)ap_util_sys4(82L, dfd, 0L, 0L, 0L);
            (void)ap_util_sys4(57L, dfd, 0L, 0L, 0L);
        }
    }
    return 1;
}

static inline int ap_util_cp_rpc(uint32_t *seq_var, uint32_t tag24, uint8_t op, uint32_t arg,
                                 uint32_t magic, int check_hdr, uint32_t *out_val) {
    uint8_t req[20];
    uint8_t rep[12];
    for (unsigned i = 0u; i < sizeof(req); i++) req[i] = 0u;
    for (unsigned i = 0u; i < sizeof(rep); i++) rep[i] = 0u;
    uint32_t seq = __atomic_add_fetch(seq_var, 1u, __ATOMIC_ACQ_REL);
    req[0] = 5u;
    ap_util_wr16_le(req + 2u, 0x4000u);
    ap_util_wr32_le(req + 4u, 0x80000000u | (seq & 0x7FFFFFFFu));
    req[8]  = (uint8_t)(tag24 & 0xFFu);
    req[9]  = (uint8_t)((tag24 >> 8) & 0xFFu);
    req[10] = (uint8_t)((tag24 >> 16) & 0xFFu);
    req[11] = op;
    ap_util_wr32_le(req + 12u, arg);
    ap_util_wr32_le(req + 16u, magic);
    (void)previous_cp_movie_format(0x90030001u, req, sizeof(req), 0x4000u, rep, sizeof(rep));
    if (check_hdr &&
        (ap_util_rd32_le(rep) != 0x40000001u || ap_util_rd32_le(rep + 4u) != ap_util_rd32_le(req + 4u)))
        return 0;
    if (out_val)
        *out_val = ap_util_rd32_le(rep + 8u);
    return 1;
}

static inline int ap_tmpfs_gate_is_armed(void) { return 0; }
static inline int ap_tmpfs_req_should_probe(void) { return 1; }
static inline void ap_tmpfs_req_mark_handled(void) {}
static inline int ap_sd_poll_should_scan(uint32_t *acc_ms, uint32_t *inited,
                                         char *last_d0, char *last_d1, int ui_open) {
    (void)acc_ms; (void)inited; (void)last_d0; (void)last_d1; (void)ui_open;
    return 0;
}
static inline uint32_t ap_remote_app_active(void) { return 0u; }

#endif /* AP_MAINLINE_SHARED_UTIL */

#endif /* AP_COMMON_UTIL_H */
