/*
 * CinemaDNG 2000 Hz Hardware Gyroscope Logger -> Gyroflow .gcsv v1.3 (v6.54, AP-only).
 *
 * Strictly compiled with -mcpu=generic-neon-fp_armv8 -mgeneral-regs-only -fpie:
 *   - ZERO FP/SIMD instructions, ZERO LSE atomics, ZERO .data, ZERO dynamic relocations.
 *   - Verified against real A7M4 live silicon Mlog dump (#277 / #281):
 *       * wr_idx @ 0x0140D5A8 (read 64 B @ 0x0140D580, offset +0x28, value 0..9)
 *       * 10 slots @ 0x01A6167C + slot * 0x824 (read first 832 B = 0x340 B)
 *       * slot+0x00 (u32): vfc | +0x12 (u16): orient_code (0x0420 normal, 0x0431 180-deg flip)
 *       * slot+0x16 (u16): sample_rate (2000 Hz) | +0x34 (u8): gyro_invalid
 *       * slot+0x4a..+0x4f (3x s16): live gyro_bias[3]
 *       * slot+0x64 + b*0xB4 (b=0..3): sub-block count = (blk[2] >> 4) & 0x0F (UNSIGNED, <= 11)
 *       * sample k @ blk + 3 + k*16:
 *           [0]=flags ((flags & 0x0C) == 0x0C -> hardware VSYNC edge; sync_delta_us @ [14..15]!)
 *           [7..12]=int16 gx, gy, gz (LE); ignore [14..15] on non-VSYNC samples (mod-40 index!)
 *       * Timestamp anchor: Frame 0 VSYNC sample gets t = (int64_t)sync_delta_us - 800 us,
 *         subsequent samples step by exact 500 us (2000.0 Hz).
 */
#include "cdng_gyro.h"
#include "cdng_format.h"
#include "cdng_proto.h"
#include "ap_common_util.h"

#include <stddef.h>
#include <stdint.h>

#define CDNG_GYRO_RING_MASK       (CDNG_GYRO_RING_BYTES - 1u)
#define CDNG_GYRO_MAX_DRAIN_SLOTS 8u
#define CDNG_GYRO_DELAY_US        800LL
#define CDNG_GYRO_STEP_US         500LL

/* Linux AArch64 syscall numbers (no libc dependency) */
#define CDNG_GYR_PROT_RW          3L
#define CDNG_GYR_MAP_PRIVATE      2L
#define CDNG_GYR_MAP_ANONYMOUS    0x20L
#define CDNG_GYR_NR_MUNMAP        215L
#define CDNG_GYR_NR_MMAP          222L

#ifdef AP_MAINLINE_SHARED_UTIL
#define cdng_gyr_sys3 cdng_sys3
#define cdng_gyr_sys6 cdng_sys6
#define cdng_gyr_monotonic_us cdng_monotonic_us
__attribute__((visibility("hidden")))
extern int cdng_fsys_write_all(const cdng_prfile_ctx_t *pctx, void *h, const uint8_t *buf, uint32_t len);
#else
static inline long cdng_gyr_sys3(long nr, long a0, long a1, long a2) {
    register long x0 __asm__("x0") = a0;
    register long x1 __asm__("x1") = a1;
    register long x2 __asm__("x2") = a2;
    register long x8 __asm__("x8") = nr;
    __asm__ volatile ("svc #0" : "+r"(x0) : "r"(x1), "r"(x2), "r"(x8) : "memory");
    return x0;
}

static inline long cdng_gyr_sys6(long nr, long a0, long a1, long a2, long a3, long a4, long a5) {
    register long x0 __asm__("x0") = a0;
    register long x1 __asm__("x1") = a1;
    register long x2 __asm__("x2") = a2;
    register long x3 __asm__("x3") = a3;
    register long x4 __asm__("x4") = a4;
    register long x5 __asm__("x5") = a5;
    register long x8 __asm__("x8") = nr;
    __asm__ volatile ("svc #0" : "+r"(x0) : "r"(x1), "r"(x2), "r"(x3), "r"(x4), "r"(x5), "r"(x8) : "memory");
    return x0;
}

static uint64_t cdng_gyr_monotonic_us(void) {
    struct { long sec; long nsec; } ts = { 0L, 0L };
    if (cdng_gyr_sys3(113L, 1L, (long)&ts, 0L) != 0L) return 0ULL;
    return (uint64_t)ts.sec * 1000000ULL + (uint64_t)(ts.nsec / 1000L);
}
#endif

#define gyr_rd16(p)      cdng_rd16((p))
#define gyr_rd32(p)      cdng_rd32((p))
#define gyr_bzero(d, n)  cdng_bzero((d), (n))
#define gyr_bcopy(d,s,n) cdng_bcopy((d), (s), (n))

static inline int16_t gyr_rds16(const uint8_t *p) {
    return (int16_t)gyr_rd16(p);
}

static size_t gyr_append_str(char *dst, size_t pos, size_t cap, const char *s) {
    if (!dst || !s) return pos;
    for (size_t i = 0u; s[i] != '\0' && pos + 1u < cap; i++) {
        dst[pos++] = s[i];
    }
    if (pos < cap) dst[pos] = '\0';
    return pos;
}

static size_t gyr_fmt_i64(char *dst, size_t pos, size_t cap, int64_t v) {
    if (pos >= cap) return pos;
    uint64_t u;
    if (v < 0) {
        if (pos < cap) dst[pos++] = '-';
        u = (uint64_t)(-(v + 1)) + 1ULL;
    } else {
        u = (uint64_t)v;
    }
    char tmp[24];
    uint32_t n = 0u;
    do {
        tmp[n++] = (char)('0' + (u % 10ULL));
        u /= 10ULL;
    } while (u > 0ULL && n < 22u);
    while (n > 0u && pos < cap) {
        dst[pos++] = tmp[--n];
    }
    return pos;
}

/* Zero-initialized .bss state (0 .data, 0 static pointers -> 0 relocs!) */
static uint8_t  *cdng_gyr_ring_base;
static uint32_t  cdng_gyr_head;
static uint32_t  cdng_gyr_tail;
static uint32_t  cdng_gyr_inited;
static uint32_t  cdng_gyr_last_wr_idx;
static uint32_t  cdng_gyr_has_vfc;
static uint32_t  cdng_gyr_last_vfc;
static uint32_t  cdng_gyr_anchored;
static uint32_t  cdng_gyr_hdr_emitted;
static uint32_t  cdng_gyr_pre_vsync_skips;
static int64_t   cdng_gyr_sample_t_us;
static uint32_t  cdng_gyr_res_id;
static uint16_t  cdng_gyr_orient_code;
static uint32_t  cdng_gyr_samples_pushed;
static uint32_t  cdng_gyr_bytes_written;
static uint32_t  cdng_gyr_drops;
__attribute__((visibility("hidden"))) cdng_gyro_slot_sink_fn cdng_gyr_slot_sink;
__attribute__((visibility("hidden"))) uint32_t               cdng_gyr_in_backfill;
__attribute__((visibility("hidden"))) uint64_t               cdng_gyr_f0_t_vid_us;
__attribute__((visibility("hidden"))) uint8_t                cdng_gyr_wait_active;
static uint8_t   cdng_gyr_wait_slot;
static uint64_t  cdng_gyr_wait_t0;
static uint32_t  cdng_gyr_skip_smp;
static int32_t   cdng_gyr_sync_adjust;

int cdng_gyro_ring_alloc(void) {
    if (cdng_gyr_ring_base) {
        __atomic_store_n(&cdng_gyr_head, 0u, __ATOMIC_RELEASE);
        __atomic_store_n(&cdng_gyr_tail, 0u, __ATOMIC_RELEASE);
        return 1;
    }
    long va = cdng_gyr_sys6(CDNG_GYR_NR_MMAP, 0L, (long)CDNG_GYRO_RING_BYTES,
                            CDNG_GYR_PROT_RW,
                            CDNG_GYR_MAP_PRIVATE | CDNG_GYR_MAP_ANONYMOUS, -1L, 0L);
    if (va < 0 && va >= -4095L) {
        return 0;
    }
    cdng_gyr_ring_base = (uint8_t *)va;
    __atomic_store_n(&cdng_gyr_head, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&cdng_gyr_tail, 0u, __ATOMIC_RELEASE);
    return 1;
}

void cdng_gyro_ring_free(void) {
    if (cdng_gyr_ring_base) {
        (void)cdng_gyr_sys3(CDNG_GYR_NR_MUNMAP, (long)cdng_gyr_ring_base,
                            (long)CDNG_GYRO_RING_BYTES, 0L);
        cdng_gyr_ring_base = 0;
    }
    __atomic_store_n(&cdng_gyr_head, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&cdng_gyr_tail, 0u, __ATOMIC_RELEASE);
}

void cdng_gyro_reset_session(uint32_t res_id) {
    __atomic_store_n(&cdng_gyr_head, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&cdng_gyr_tail, 0u, __ATOMIC_RELEASE);
    cdng_gyr_inited          = 0u;
    cdng_gyr_last_wr_idx     = 0u;
    cdng_gyr_has_vfc         = 0u;
    cdng_gyr_last_vfc        = 0u;
    cdng_gyr_anchored        = 0u;
    cdng_gyr_hdr_emitted     = 0u;
    cdng_gyr_pre_vsync_skips = 0u;
    cdng_gyr_sample_t_us     = 0LL;
    cdng_gyr_res_id          = res_id;
    __atomic_store_n(&cdng_gyr_orient_code, 0x0420u, __ATOMIC_RELEASE);
    __atomic_store_n(&cdng_gyr_samples_pushed, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&cdng_gyr_bytes_written, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&cdng_gyr_drops, 0u, __ATOMIC_RELEASE);
    cdng_gyr_slot_sink   = 0;
    cdng_gyr_in_backfill = 0u;
    cdng_gyr_f0_t_vid_us = 0ULL;
    cdng_gyr_wait_active = 0u;
    cdng_gyr_wait_slot   = 0u;
    cdng_gyr_wait_t0     = 0ULL;
    cdng_gyr_skip_smp    = 0u;
    __atomic_store_n(&cdng_gyr_sync_adjust, 0, __ATOMIC_RELEASE);
}

int32_t cdng_gyro_get_sync_adjust_frames(void) {
    return __atomic_load_n(&cdng_gyr_sync_adjust, __ATOMIC_ACQUIRE);
}

static int cdng_gyr_ring_push(const uint8_t *src, size_t len) {
    uint8_t *ring = cdng_gyr_ring_base;
    if (!ring || !src || len == 0u) return 0;

    uint32_t head = __atomic_load_n(&cdng_gyr_head, __ATOMIC_RELAXED);
    uint32_t tail = __atomic_load_n(&cdng_gyr_tail, __ATOMIC_ACQUIRE);
    uint32_t used = head - tail;
    if (used >= CDNG_GYRO_RING_BYTES || len > (size_t)(CDNG_GYRO_RING_BYTES - used)) {
        __atomic_add_fetch(&cdng_gyr_drops, 1u, __ATOMIC_RELAXED);
        return 0;
    }

    uint32_t pos = head & CDNG_GYRO_RING_MASK;
    size_t first = CDNG_GYRO_RING_BYTES - pos;
    if (first > len) first = len;
    gyr_bcopy(ring + pos, src, first);
    if (len > first) {
        gyr_bcopy(ring, src + first, len - first);
    }
    __atomic_store_n(&cdng_gyr_head, head + (uint32_t)len, __ATOMIC_RELEASE);
    return 1;
}

static int gyr_slot_hdr_valid(const uint8_t *slot) {
    uint16_t srate = gyr_rd16(slot + 0x16u);
    return (srate >= 1000u && srate <= 4000u && slot[0x34u] == 0u) ? 1 : 0;
}

uint32_t cdng_gyro_process_slot(const uint8_t *slot, size_t slot_len) {
    uint32_t skip_before_smp = cdng_gyr_skip_smp;
    cdng_gyr_skip_smp = 0u;
    if (!slot || slot_len < CDNG_GYRO_SLOT_READ_BYTES || !cdng_gyr_ring_base)
        return 0u;

    /* Validate sample_rate (+0x16, expect 2000 Hz) and gyro_invalid (+0x34 == 0) */
    if (!gyr_slot_hdr_valid(slot))
        return 0u;

    /* Deduplicate unchanged slot via monotonic vfc (+0x00) */
    uint32_t vfc = gyr_rd32(slot + 0x00u);
    if (cdng_gyr_has_vfc && vfc == cdng_gyr_last_vfc)
        return 0u;
    cdng_gyr_has_vfc  = 1u;
    cdng_gyr_last_vfc = vfc;

    uint16_t oc = gyr_rd16(slot + 0x12u);
    if (oc == 0x0420u || oc == 0x0431u) {
        __atomic_store_n(&cdng_gyr_orient_code, oc, __ATOMIC_RELEASE);
    }

    int32_t bx = (int32_t)gyr_rds16(slot + 0x4au);
    int32_t by = (int32_t)gyr_rds16(slot + 0x4cu);
    int32_t bz = (int32_t)gyr_rds16(slot + 0x4eu);

    uint32_t pushed = 0u;
    uint32_t smp_idx = 0u;
    char line[64];

    /* 4 sub-blocks at +0x64 + b * 0xB4 (each up to 11 samples of 16 B) */
    for (uint32_t b = 0u; b < 4u; b++) {
        const uint8_t *blk = slot + 0x64u + b * 0xB4u;
        /* CRITICAL: decode UNSIGNED ((blk[2] >> 4) & 0x0F), NOT signed >> 12! */
        uint32_t count = ((uint32_t)blk[2] >> 4) & 0x0Fu;
        if (count > 11u) count = 11u;

        for (uint32_t k = 0u; k < count; k++, smp_idx++) {
            if (smp_idx < skip_before_smp)
                continue;
            const uint8_t *smp = blk + 3u + k * 16u;
            uint8_t fl = smp[0];
            int is_vsync = ((fl & 0x0Cu) == 0x0Cu) ? 1 : 0;

            if (!cdng_gyr_anchored) {
                if (is_vsync) {
                    uint16_t sync_us = gyr_rd16(smp + 14u);
                    if (sync_us == 0xFFFFu) sync_us = 0u;
                    else if (sync_us > 500u) sync_us = 500u;
                    cdng_gyr_sample_t_us = (int64_t)sync_us - CDNG_GYRO_DELAY_US;
                    cdng_gyr_anchored = 1u;
                } else {
                    /* Wait for Frame 0 VSYNC edge; fallback after 100 samples (50 ms > 41.7 ms 24p period) */
                    if (++cdng_gyr_pre_vsync_skips < 100u)
                        continue;
                    cdng_gyr_sample_t_us = -CDNG_GYRO_DELAY_US;
                    cdng_gyr_anchored = 1u;
                }
            } else {
                /* Exact 2000 Hz (500 us/sample); ignore non-VSYNC [14..15] mod-40 index bytes! */
                cdng_gyr_sample_t_us += CDNG_GYRO_STEP_US;
            }

            /* Emit Gyroflow v1.3 ASCII header into ring[0..hlen) exactly once right before
             * pushing sample #0 (uses live orient_code & res_id; enables zero-copy 2 MiB RU flushes!). */
            if (!cdng_gyr_hdr_emitted) {
                char hdr[256];
                uint16_t cur_oc = __atomic_load_n(&cdng_gyr_orient_code, __ATOMIC_ACQUIRE);
                size_t hlen = cdng_gyro_build_gcsv_header(hdr, sizeof(hdr), cdng_gyr_res_id, cur_oc);
                if (hlen == 0u || !cdng_gyr_ring_push((const uint8_t *)hdr, hlen)) {
                    break;
                }
                cdng_gyr_hdr_emitted = 1u;
            }

            int64_t cols[4];
            cols[0] = cdng_gyr_sample_t_us;
            cols[1] = (int64_t)((int32_t)gyr_rds16(smp + 7u)  - bx);
            cols[2] = (int64_t)((int32_t)gyr_rds16(smp + 9u)  - by);
            cols[3] = (int64_t)((int32_t)gyr_rds16(smp + 11u) - bz);

            size_t lp = 0u;
            for (uint32_t j = 0u; j < 4u; j++) {
                lp = gyr_fmt_i64(line, lp, sizeof(line), cols[j]);
                if (lp < sizeof(line)) line[lp++] = (j < 3u) ? ',' : '\n';
            }

            if (cdng_gyr_ring_push((const uint8_t *)line, lp)) {
                pushed++;
            }
        }
    }

    if (pushed > 0u) {
        __atomic_add_fetch(&cdng_gyr_samples_pushed, pushed, __ATOMIC_RELAXED);
    }
    return pushed;
}

static int gyr_read_slot(cdng_gyro_pcidma_fn read_fn, uint32_t s) {
    uint64_t slot_pa = (uint64_t)CDNG_CP_MLOG_SLOTS_VA + (uint64_t)s * (uint64_t)CDNG_CP_MLOG_SLOT_BYTES;
    return read_fn(slot_pa, CDNG_GYRO_SLOT_READ_BYTES);
}

uint32_t cdng_gyro_drain_cp(cdng_gyro_pcidma_fn read_fn, const uint8_t *ctrl_va, size_t ctrl_cap) {
    if (!read_fn || !ctrl_va || ctrl_cap < CDNG_GYRO_SLOT_READ_BYTES || !cdng_gyr_ring_base)
        return 0u;

    /* 1. Read 64 B @ 0x0140D580 -> wr_idx @ +0x28 (0x0140D5A8) */
    if (!read_fn((uint64_t)CDNG_CP_MLOG_WR_IDX_CLEAN_VA, CDNG_CP_MLOG_WR_IDX_CLEAN_LEN))
        return 0u;
    uint32_t wr_idx = gyr_rd32(ctrl_va + (CDNG_CP_MLOG_WR_IDX_VA - CDNG_CP_MLOG_WR_IDX_CLEAN_VA));
    if (wr_idx >= CDNG_CP_MLOG_SLOT_COUNT)
        return 0u;

    /* CP Mlog semantics (cpapp-b 0x009b732e/0x009b7386 + #281 silicon):
     *   wr_idx increments immediately at sub_slot==0, so active_slot = (wr_idx - 1) % 10 is
     *   CURRENTLY BEING WRITTEN (half-filled with stale tail sub-blocks!), and (wr_idx - 2) % 10
     *   is the newest FINALIZED slot! Never read active_slot until wr_idx advances past it. */
    uint32_t active_slot = (wr_idx + CDNG_CP_MLOG_SLOT_COUNT - 1u) % CDNG_CP_MLOG_SLOT_COUNT;
    if (!cdng_gyr_inited) {
        /* v6.24 [H7]: When Frame-0 exposure timestamp cdng_gyr_f0_t_vid_us (= t_dma0 - T_frame) is set,
         * defer initial backfill <= 20 ms until live active_slot flips to finalized so VD K / VD K-1
         * inside active_slot are never missed, then backfill 4 finalized slots (80 ms) and anchor to the
         * VSYNC edge minimizing |edge_age_us - (t_fin - f0_t_vid_us)| (0/20,000 error across 24..60p).
         * Direct callers with f0_t_vid_us == 0 keep immediate 3-slot backfill. */
        uint64_t f0_ts = cdng_gyr_f0_t_vid_us;
        uint64_t t_now = (f0_ts != 0ULL) ? cdng_gyr_monotonic_us() : 0ULL;
        if (f0_ts != 0ULL) {
            if (!cdng_gyr_wait_active) {
                cdng_gyr_wait_slot   = (uint8_t)active_slot;
                cdng_gyr_wait_active = 1u;
                cdng_gyr_wait_t0     = t_now;
                return 0u;
            }
            if (active_slot == (uint32_t)cdng_gyr_wait_slot &&
                t_now != 0ULL && t_now >= cdng_gyr_wait_t0 &&
                (t_now - cdng_gyr_wait_t0) < 25000ULL) {
                return 0u;
            }
        }

        uint32_t n_bf = (f0_ts != 0ULL) ? 4u : 3u;
        uint8_t bf[4][CDNG_GYRO_SLOT_READ_BYTES];
        cdng_gyr_in_backfill = 1u;
        for (uint32_t i = 0u; i < n_bf; i++) {
            if (!gyr_read_slot(read_fn, (active_slot + CDNG_CP_MLOG_SLOT_COUNT - n_bf + i) % CDNG_CP_MLOG_SLOT_COUNT)) {
                cdng_gyr_in_backfill = 0u;
                return 0u;
            }
            gyr_bcopy(bf[i], ctrl_va, CDNG_GYRO_SLOT_READ_BYTES);
        }
        cdng_gyr_in_backfill = 0u;
        cdng_gyr_wait_active = 0u;
        cdng_gyr_inited      = 1u;
        cdng_gyr_last_wr_idx = active_slot;

        uint32_t last_i = n_bf - 1u;
        if (!gyr_slot_hdr_valid(bf[last_i]))
            return 0u;

        /* Walk backward from newest finalized slot bf[last_i] keeping strictly contiguous monotonic slots */
        uint32_t first_valid = last_i;
        for (uint32_t i = last_i; i > 0u; i--) {
            if (!gyr_slot_hdr_valid(bf[i - 1u]))
                break;
            uint32_t d = gyr_rd32(bf[i] + 0x00u) - gyr_rd32(bf[i - 1u] + 0x00u);
            if (d < 1u || d > 0x400u)
                break;
            first_valid = i - 1u;
        }

        /* Single backward scan across bf[n_bf-1..first_valid]: computes exact VSYNC age from end of bf[last_i] */
        uint32_t vsync_cnt = 0u, s_after = 0u;
        uint32_t prev_sl = 0u, prev_smp = 0u, last_sl = 0u, last_smp = 0u, best_sl = 0u, best_smp = 0u;
        int64_t  best_err = 0x7FFFFFFFFFFFFFFFLL;
        int64_t  target_age = (f0_ts != 0ULL && t_now > f0_ts) ? (int64_t)(t_now - f0_ts) : 0LL;
        for (uint32_t i = n_bf; i > first_valid; ) {
            i--;
            uint32_t cnts[4], sidx = 0u;
            for (uint32_t b = 0u; b < 4u; b++) {
                uint32_t c = ((uint32_t)bf[i][0x64u + b * 0xB4u + 2u] >> 4) & 0x0Fu;
                if (c > 11u) c = 11u;
                cnts[b] = c;
                sidx += c;
            }
            for (uint32_t b = 4u; b > 0u; ) {
                b--;
                const uint8_t *blk = bf[i] + 0x64u + b * 0xB4u;
                for (uint32_t k = cnts[b]; k > 0u; ) {
                    k--;
                    sidx--;
                    s_after++;
                    const uint8_t *smp = blk + 3u + k * 16u;
                    if ((smp[0] & 0x0Cu) == 0x0Cu) {
                        if (vsync_cnt == 0u)      { last_sl = i; last_smp = sidx; }
                        else if (vsync_cnt == 1u) { prev_sl = i; prev_smp = sidx; }
                        vsync_cnt++;
                        if (f0_ts != 0ULL) {
                            uint16_t sus = gyr_rd16(smp + 14u);
                            if (sus == 0xFFFFu) sus = 0u;
                            else if (sus > 500u) sus = 500u;
                            int64_t err = (int64_t)s_after * CDNG_GYRO_STEP_US + (int64_t)sus - target_age;
                            if (err < 0LL) err = -err;
                            if (err < best_err) { best_err = err; best_sl = i; best_smp = sidx; }
                        }
                    }
                }
            }
        }

        uint32_t start_sl  = first_valid;
        uint32_t start_smp = 0u;
        int32_t  sync_adj  = 0;
        if (f0_ts != 0ULL && vsync_cnt > 0u) {
            start_sl  = best_sl;
            start_smp = best_smp;
        } else if (vsync_cnt >= 2u) {
            start_sl  = prev_sl;
            start_smp = prev_smp;
        } else if (vsync_cnt == 1u) {
            start_sl  = last_sl;
            start_smp = last_smp;
            if (first_valid == 0u && last_sl == last_i) sync_adj = -1;
        } else {
            sync_adj  = -1;
        }
        __atomic_store_n(&cdng_gyr_sync_adjust, sync_adj, __ATOMIC_RELEASE);

        uint32_t pushed = 0u;
        cdng_gyro_slot_sink_fn sink = cdng_gyr_slot_sink;
        for (uint32_t i = start_sl; i < n_bf; i++) {
            uint32_t skip = (i == start_sl) ? start_smp : 0u;
            cdng_gyr_skip_smp = skip;
            pushed += cdng_gyro_process_slot(bf[i], CDNG_GYRO_SLOT_READ_BYTES);
            if (sink) sink(bf[i], skip);
        }
        return pushed;
    }

    if (active_slot == cdng_gyr_last_wr_idx)
        return 0u;
    uint32_t n_drain = (active_slot + CDNG_CP_MLOG_SLOT_COUNT - cdng_gyr_last_wr_idx) % CDNG_CP_MLOG_SLOT_COUNT;
    uint32_t start_slot = cdng_gyr_last_wr_idx;
    if (n_drain > CDNG_GYRO_MAX_DRAIN_SLOTS) {
        /* Ring wrapped > 8 slots: advance cursor & anchored timestamp by skipped 40-sample (20 ms) slots */
        uint32_t skip = n_drain - CDNG_GYRO_MAX_DRAIN_SLOTS;
        start_slot = (cdng_gyr_last_wr_idx + skip) % CDNG_CP_MLOG_SLOT_COUNT;
        cdng_gyr_last_wr_idx = start_slot;
        if (cdng_gyr_anchored) {
            cdng_gyr_sample_t_us += (int64_t)skip * 40LL * CDNG_GYRO_STEP_US;
        }
        __atomic_add_fetch(&cdng_gyr_drops, skip, __ATOMIC_RELAXED);
        n_drain = CDNG_GYRO_MAX_DRAIN_SLOTS;
    }

    uint32_t total_pushed = 0u;
    for (uint32_t i = 0u; i < n_drain; i++) {
        uint32_t s = (start_slot + i) % CDNG_CP_MLOG_SLOT_COUNT;
        if (!gyr_read_slot(read_fn, s))
            break;
        /* Advance cursor strictly per successfully read slot so failed DMA retries cleanly! */
        cdng_gyr_last_wr_idx = (s + 1u) % CDNG_CP_MLOG_SLOT_COUNT;
        total_pushed += cdng_gyro_process_slot(ctrl_va, CDNG_GYRO_SLOT_READ_BYTES);
    }
    return total_pushed;
}

size_t cdng_gyro_build_gcsv_header(char *out, size_t cap, uint32_t res_id, uint16_t orient_code) {
    if (!out || cap < 200u) return 0u;
    out[0] = '\0';
    const char *orient_s = (orient_code == 0x0431u) ? "xyZ" : "XYZ";
    static const char k_readout_tbl[6][8] = {
        "9.29",  /* CDNG_RES_23K (0) */
        "11.85", /* CDNG_RES_35K_OG (1) */
        "13.42", /* CDNG_RES_S35_46K (2) */
        "16.20", /* CDNG_RES_58K_12X (3) */
        "26.80", /* CDNG_RES_7K_FF (4) */
        "31.70"  /* CDNG_RES_7K_OG (5) */
    };
    _Static_assert(CDNG_RES_23K == 0u && CDNG_RES_35K_OG == 1u &&
                   CDNG_RES_S35_46K == 2u && CDNG_RES_58K_12X == 3u &&
                   CDNG_RES_7K_FF == 4u && CDNG_RES_7K_OG == 5u,
                   "cdng_gyro readout table indices must match CDNG_RES_*");
    const char *readout_s = k_readout_tbl[(res_id <= CDNG_RES_7K_OG) ? res_id : 0u];

    size_t p = 0u;
    p = gyr_append_str(out, p, cap,
        "GYROFLOW IMU LOG\nversion,1.3\nid,Sony ILCE-7M4\norientation,");
    p = gyr_append_str(out, p, cap, orient_s);
    p = gyr_append_str(out, p, cap, "\nframe_readout_time,");
    p = gyr_append_str(out, p, cap, readout_s);
    p = gyr_append_str(out, p, cap,
        "\nframe_readout_direction,0\ntscale,0.000001\ngscale,0.00026646248\nt,gx,gy,gz\n");
    return p;
}

#ifdef AP_MAINLINE_SHARED_UTIL
#define gyr_fsys_write_all cdng_fsys_write_all
#else
static int gyr_fsys_write_all(const cdng_prfile_ctx_t *pctx, void *h, const uint8_t *buf, uint32_t len) {
    uint32_t off = 0u;
    while (off < len) {
        int32_t nw = pctx->write_fn(h, buf + off, len - off);
        if (nw <= 0) return 0;
        off += (uint32_t)nw;
    }
    return 1;
}
#endif

void cdng_gyro_writer_init(cdng_gyro_writer_t *w, const char *gcsv_path, uint32_t res_id) {
    if (!w) return;
    gyr_bzero(w, sizeof(*w));
    w->res_id = (uint8_t)res_id;
    if (gcsv_path) {
        for (size_t i = 0u; i + 1u < sizeof(w->gcsv_path) && gcsv_path[i] != '\0'; i++)
            w->gcsv_path[i] = gcsv_path[i];
    }
}

void cdng_gyro_writer_set_ru_mode(cdng_gyro_writer_t *w, uint8_t enable_2m_ru) {
    if (!w) return;
    w->ru_align_2m = enable_2m_ru ? 1u : 0u;
}

static int cdng_gyr_writer_lazy_open(cdng_gyro_writer_t *w, const cdng_prfile_ctx_t *pctx) {
    if (w->opened) return 1;
    if (w->disabled || !w->gcsv_path[0] || !pctx || !pctx->open_fn || !pctx->write_fn || !pctx->close_fn) {
        w->disabled = 1u;
        return 0;
    }
    void *h = 0;
    uint32_t mode = CDNG_FSYS_O_WRONLY | CDNG_FSYS_O_CREAT | CDNG_FSYS_O_TRUNC;
    if (pctx->open_fn(w->gcsv_path, &h, mode) != 0 || !h) {
        w->disabled = 1u;
        return 0;
    }
    w->handle = h;
    w->opened = 1u;
    return 1;
}

void cdng_gyro_writer_drain(cdng_gyro_writer_t *w, const cdng_prfile_ctx_t *pctx,
                            int final_flush, int abort_fast) {
    if (!w || !pctx) return;
    uint8_t *ring = cdng_gyr_ring_base;

    if (!abort_fast && !w->disabled && ring) {
        uint32_t head  = __atomic_load_n(&cdng_gyr_head, __ATOMIC_ACQUIRE);
        uint32_t tail  = __atomic_load_n(&cdng_gyr_tail, __ATOMIC_RELAXED);
        uint32_t avail = head - tail;

        if (w->ru_align_2m) {
            /* v6.67 USB-SSD exact 2 MiB (2,097,152 B) 4 KiB-aligned double-half-ring mode:
             *   - Header is already at ring[0..hlen); tail starts at 0 and advances strictly in
             *     2 MiB steps mid-clip so pos is always 0 or 0x200000 (0 wrap split, 0 header split!).
             *   - Clips <= ~66 s never open/write .gcsv mid-clip; longer clips emit ONE single
             *     2,097,152 B 4 KiB-aligned Fsys_Write per ~66 s (LCN % 4 == 0 forever!). */
            while (avail >= CDNG_GYRO_RU_CHUNK && !w->disabled) {
                uint32_t pos = tail & CDNG_GYRO_RING_MASK;
                if (cdng_gyr_writer_lazy_open(w, pctx)) {
                    uint32_t first = CDNG_GYRO_RING_BYTES - pos;
                    int ok;
                    if (first >= CDNG_GYRO_RU_CHUNK) {
                        ok = gyr_fsys_write_all(pctx, w->handle, ring + pos, CDNG_GYRO_RU_CHUNK);
                    } else {
                        ok = gyr_fsys_write_all(pctx, w->handle, ring + pos, first);
                        if (ok) {
                            ok = gyr_fsys_write_all(pctx, w->handle, ring, CDNG_GYRO_RU_CHUNK - first);
                        }
                    }
                    if (ok) {
                        w->bytes_written += CDNG_GYRO_RU_CHUNK;
                        __atomic_store_n(&cdng_gyr_bytes_written, w->bytes_written, __ATOMIC_RELEASE);
                    } else {
                        w->disabled = 1u;
                    }
                }
                tail  += CDNG_GYRO_RU_CHUNK;
                avail -= CDNG_GYRO_RU_CHUNK;
                __atomic_store_n(&cdng_gyr_tail, tail, __ATOMIC_RELEASE);
            }
            if (final_flush && avail > 0u && !w->disabled) {
                if (cdng_gyr_writer_lazy_open(w, pctx)) {
                    uint32_t pos   = tail & CDNG_GYRO_RING_MASK;
                    uint32_t first = CDNG_GYRO_RING_BYTES - pos;
                    if (first > avail) first = avail;
                    int ok = gyr_fsys_write_all(pctx, w->handle, ring + pos, first);
                    if (ok && avail > first) {
                        ok = gyr_fsys_write_all(pctx, w->handle, ring, avail - first);
                    }
                    if (ok) {
                        w->bytes_written += avail;
                        __atomic_store_n(&cdng_gyr_bytes_written, w->bytes_written, __ATOMIC_RELEASE);
                    } else {
                        w->disabled = 1u;
                    }
                }
                __atomic_store_n(&cdng_gyr_tail, tail + avail, __ATOMIC_RELEASE);
            }
        } else if (avail > 0u && (final_flush || avail >= CDNG_GYRO_DRAIN_BATCH)) {
            if (cdng_gyr_writer_lazy_open(w, pctx)) {
                uint32_t pos = tail & CDNG_GYRO_RING_MASK;
                uint32_t first = CDNG_GYRO_RING_BYTES - pos;
                if (first > avail) first = avail;
                int ok = gyr_fsys_write_all(pctx, w->handle, ring + pos, first);
                if (ok && avail > first) {
                    ok = gyr_fsys_write_all(pctx, w->handle, ring, avail - first);
                }
                if (ok) {
                    w->bytes_written += avail;
                    __atomic_store_n(&cdng_gyr_bytes_written, w->bytes_written, __ATOMIC_RELEASE);
                } else {
                    w->disabled = 1u;
                }
            }
            __atomic_store_n(&cdng_gyr_tail, tail + avail, __ATOMIC_RELEASE);
        }
    }

    if (final_flush && w->opened && w->handle) {
        if (pctx->close_fn) {
            (void)pctx->close_fn(w->handle);
        }
        w->handle = 0;
        w->opened = 0u;
    }
}

void cdng_gyro_get_telemetry(uint32_t *out_samples, uint32_t *out_bytes,
                             uint32_t *out_drops, uint16_t *out_orient) {
    if (out_samples) *out_samples = __atomic_load_n(&cdng_gyr_samples_pushed, __ATOMIC_ACQUIRE);
    if (out_bytes)   *out_bytes   = __atomic_load_n(&cdng_gyr_bytes_written, __ATOMIC_ACQUIRE);
    if (out_drops)   *out_drops   = __atomic_load_n(&cdng_gyr_drops, __ATOMIC_ACQUIRE);
    if (out_orient)  *out_orient  = __atomic_load_n(&cdng_gyr_orient_code, __ATOMIC_ACQUIRE);
}
