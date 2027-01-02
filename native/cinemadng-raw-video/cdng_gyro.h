/*
 * CinemaDNG 2000 Hz Hardware Gyroscope Logger -> Gyroflow .gcsv v1.3 (v6.54, AP-only).
 *
 * Reads Sony A7M4 CP DRAM 10-slot Mlog ring (0x01A6167C + slot * 0x824, wr_idx @ 0x0140D5A8)
 * via /dev/pcidma (using caller's disjoint dma_ctrl scratch), subtracts live gyro_bias[3],
 * locks timestamps to Frame 0 hardware VSYNC ((flags & 0x0C) == 0x0C, t = sync_delta_us - 800 us,
 * exact 500 us step @ 2000 Hz), and streams CDNG_xxxx.gcsv via PrFILE2 on cdng_writer_thread.
 *
 * Strictly compiled with -mcpu=generic-neon-fp_armv8 -mgeneral-regs-only -fpie:
 *   - ZERO FP/SIMD instructions, ZERO LSE atomics, ZERO .data, ZERO dynamic relocations.
 *   - All PrFILE2 file I/O executes strictly on cdng_writer_thread (single-writer safety!).
 */
#ifndef CDNG_GYRO_H
#define CDNG_GYRO_H

#include "cdng_prfile_io.h"
#include <stddef.h>
#include <stdint.h>

#define CDNG_GYRO_RING_BYTES      (4u * 1024u * 1024u) /* v6.67: 4 MiB lazy-faulted double-half ring (2 x 2 MiB, +0 B RSS <= 32 s!) */
#define CDNG_GYRO_RU_CHUNK        (2u * 1024u * 1024u) /* v6.67: exact 2,097,152 B (4-cluster PrFILE2 RU) single-call write */
#define CDNG_GYRO_DRAIN_BATCH     16384u               /* 16 KiB periodic PrFILE2 flush (non-USB/SD mode) */
#define CDNG_GYRO_SLOT_READ_BYTES 832u                 /* 0x340 B (64B-aligned, covers +0x00..+0x333) */

typedef int (*cdng_gyro_pcidma_fn)(uint64_t cp_phys, uint32_t bytes);
typedef void (*cdng_gyro_slot_sink_fn)(const uint8_t *slot_buf, uint32_t min_vidx);

/* Writer-thread-local .gcsv PrFILE2 state (lives on cdng_writer_thread stack) */
typedef struct {
    void    *handle;
    uint32_t bytes_written;
    uint8_t  opened;
    uint8_t  disabled;
    uint8_t  res_id;
    uint8_t  ru_align_2m;   /* 1 = USB-SSD exact 2 MiB 4K-aligned single-write mode */
    char     gcsv_path[64];
} cdng_gyro_writer_t;

/* 4 MiB lazy-faulted anonymous mmap SPSC double-half ring (allocated AFTER wring_alloc, freed AFTER joins) */
int  cdng_gyro_ring_alloc(void);
void cdng_gyro_ring_free(void);

/* Reset per-clip gyro state (res_id = CDNG_RES_23K / CDNG_RES_35K_OG / CDNG_RES_S35_46K) */
void cdng_gyro_reset_session(uint32_t res_id);

/* Decode one finalized 832 B CP Mlog slot into the SPSC ASCII ring (also callable in unit tests).
 * Returns number of gyro samples pushed (>= 0). */
uint32_t cdng_gyro_process_slot(const uint8_t *slot_buf, size_t slot_len);

/* Poll CP Mlog wr_idx (0x0140D580, 64 B) and drain up to 8 newly finalized slots via pcidma
 * into caller's disjoint dma_ctrl scratch (ctrl_cap >= 832 B). Returns total samples pushed. */
uint32_t cdng_gyro_drain_cp(cdng_gyro_pcidma_fn read_fn, const uint8_t *ctrl_va, size_t ctrl_cap);

/* Build Gyroflow .gcsv v1.3 ASCII header (pure static ASCII, 0 FP/SIMD). Returns bytes written. */
size_t cdng_gyro_build_gcsv_header(char *out, size_t cap, uint32_t res_id, uint16_t orient_code);

/* Single-writer PrFILE2 .gcsv flusher (called strictly from cdng_writer_thread!) */
void cdng_gyro_writer_init(cdng_gyro_writer_t *w, const char *gcsv_path, uint32_t res_id);
void cdng_gyro_writer_set_ru_mode(cdng_gyro_writer_t *w, uint8_t enable_2m_ru);
void cdng_gyro_writer_drain(cdng_gyro_writer_t *w, const cdng_prfile_ctx_t *pctx,
                            int final_flush, int abort_fast);

/* Telemetry snapshot & v6.24 H7 deferred timestamp-anchored 4-slot backfill state */
extern __attribute__((visibility("hidden"))) cdng_gyro_slot_sink_fn cdng_gyr_slot_sink;
extern __attribute__((visibility("hidden"))) uint32_t               cdng_gyr_in_backfill;
extern __attribute__((visibility("hidden"))) uint64_t               cdng_gyr_f0_t_vid_us;
extern __attribute__((visibility("hidden"))) uint8_t                cdng_gyr_wait_active;
int32_t cdng_gyro_get_sync_adjust_frames(void);
void cdng_gyro_get_telemetry(uint32_t *out_samples, uint32_t *out_bytes,
                             uint32_t *out_drops, uint16_t *out_orient);

#endif /* CDNG_GYRO_H */
