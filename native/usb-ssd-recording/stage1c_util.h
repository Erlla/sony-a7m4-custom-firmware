/*
 * stage1c_util.h — Shared in-PH[28] freestanding AArch64 utilities for Stage 1C AP TUs.
 *
 * Strictly in-PH[28] (ZERO PH[26] cross-calls so isolated Unicorn harnesses like
 * LensWBSim / BlbtSim / verify_ltc_unicorn that map only PH[28]/PH[29] work 100%).
 * Pure svc #0, 0 ARMv8.1 LSE, 0 FP/SIMD, 0 .data, 0 relocs, hidden visibility.
 */
#ifndef STAGE1C_UTIL_H
#define STAGE1C_UTIL_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#pragma GCC visibility push(hidden)

/* Freestanding scalar memory helpers (0 compiler_rt / 0 NEON) */
void     s1c_memzero(void *dst, size_t n);
void     s1c_memcpy(void *dst, const void *src, size_t n);
int      s1c_memeq(const void *a, const void *b, size_t n);

/* Shared checksums */
uint32_t s1c_crc32(const uint8_t *data, size_t len);
uint32_t s1c_fnv1a32_skip12(const uint8_t *buf, size_t len);

/* Pure Linux AArch64 VFS helpers (with EINTR retry) */
void     s1c_unlink_vfs(const char *path);
void     s1c_sync_dir(const char *dir_path);
int      s1c_write_atomic_vfs(const char *tmp_path, const char *dst_path,
                              const char *sync_dir, const void *buf,
                              size_t len, long mode);
int      s1c_read_vfs_bounded(const char *path, void *buf, size_t max_len);
int      s1c_read_vfs_exact(const char *path, void *buf, size_t exact_len);

/* Shared monotonic clock & sleep helpers */
int      s1c_monotonic_us(uint64_t *out_us);
void     s1c_sleep_us(uint32_t us);

/* Shared Stage 1C camera/menu helpers (all external bindings in stock appFw.so / PH[28]) */
int      s1c_trigger_inhibit_caution(volatile uint32_t *slot, uint32_t value);
char     s1c_slot_drive(unsigned slot);
void     s1c_set_menu_var0_text(void *out_var_container, const char *utf8_str);
void     s1c_clear_menu_vars(void *out_var_container);
void     s1c_scr1003_force_repaint_inplace(void);

#pragma GCC visibility pop

#ifdef __cplusplus
}
#endif

#endif /* STAGE1C_UTIL_H */
