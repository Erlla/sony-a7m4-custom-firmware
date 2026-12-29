/*
 * CinemaDNG Synchronous 48 kHz 16-bit Stereo BWF WAV Audio Tap (AP-only).
 *
 * Subscribes to ZQ av-cam.bin ADT (0x827F0741) flow[5] FMTCNV splitter (Sony's UAC path),
 * which already receives live 48 kHz LPCM from CP AUDIO_OUT(0) in Movie STBY & CinemaDNG REC
 * independently of MCODEC_0 (isolated DMM unit share refcounts, +0 B CP / +0 B AV-CAM).
 *
 * Strictly compiled with -mcpu=generic-neon-fp_armv8 -mgeneral-regs-only -fpie:
 * - ZERO NEON/FP, ZERO LSE atomics, ZERO .data, ZERO dynamic relocations.
 * - All PrFILE2 file I/O executes strictly on cdng_writer_thread (single-writer safety!).
 */
#ifndef CDNG_AUDIO_H
#define CDNG_AUDIO_H

#include "cdng_prfile_io.h"
#include <stddef.h>
#include <stdint.h>

#define CDNG_WAV_HEADER_BYTES      4096u
#define CDNG_WAV_SAMPLE_RATE       48000u
#define CDNG_WAV_CHANNELS          2u
#define CDNG_WAV_BITS_PER_SAMPLE   16u
#define CDNG_WAV_BLOCK_ALIGN       4u
#define CDNG_WAV_BYTE_RATE         192000u
#define CDNG_WAV_MAX_DATA_BYTES    0xFFFFE000u /* 32-bit RIFF cap: 4088 + 0xFFFFE000 < 4 GiB */

#define CDNG_AUDIO_RING_BYTES      (4u * 1024u * 1024u) /* 4 MiB total mmap (+0 B RAM): [0..2M) SPSC + [2M..4M) 4K-aligned RU stage */
#define CDNG_AUDIO_SPSC_BYTES      (2u * 1024u * 1024u) /* 2 MiB SPSC PCM ring (~10.92 s @ 192 KB/s) */
#define CDNG_AUDIO_RU_CHUNK        (2u * 1024u * 1024u) /* exact 2,097,152 B (4-cluster PrFILE2 RU) single-call write */
#define CDNG_AUDIO_STAGE_BATCH     262144u              /* 256 KiB (~1.36 s) incremental RAM staging step in RU mode */
#define CDNG_AUDIO_DRAIN_BATCH     196608u              /* 192 KiB (~1.02 s) periodic flush (non-USB/SD mode) */

#define CDNG_AUDIO_STATUS_OFF      0u
#define CDNG_AUDIO_STATUS_ACTIVE   1u
#define CDNG_AUDIO_STATUS_FALLBACK 2u

/* Writer-thread-local BWF WAV state (lives on cdng_writer_thread stack; zero cross-thread aliasing) */
typedef struct {
    void    *handle;
    uint32_t data_bytes;
    uint32_t pending_trim;     /* remaining pre-roll bytes to trim across drain calls */
    uint32_t stage_used;       /* bytes currently staged in 2 MiB 4K-aligned RU slab [2M..4M) */
    uint8_t  sync_done;
    uint8_t  disabled;
    uint8_t  opened;
    uint8_t  ru_align_2m;      /* 1 = USB-SSD exact 2 MiB 4K-aligned single-write mode */
    uint8_t  stage_hdr_placed; /* 1 = 4096 B BWF header placed at stage[0..4095] */
    uint8_t  pad[3];
    char     wav_path[64];
    char     clip_name[32];    /* fits CDNG0001 and 16-hex SRAW clip_uid + NUL */
} cdng_audio_writer_t;

/* 4 MiB anonymous SPSC RAM ring lifecycle (allocated on REC start, freed AFTER all joins!) */
int  cdng_audio_ring_alloc(void);
void cdng_audio_ring_free(void);

/* Session control (called by cdng_rec_worker_thread & ap_cdng_on_power_on) */
void cdng_audio_reset_session(void);
void cdng_audio_request_stop(void);
void cdng_audio_mark_video_start(uint64_t t_vid0_us);
void cdng_audio_set_orig_datetime(const char *orig_date, const char *orig_time);
void cdng_audio_set_timecode(uint64_t tc_samples, uint32_t fps_num, uint32_t fps_den, uint8_t df_active);

/* Dedicated ADT flow[5] tap thread (NO PrFILE2 calls, strictly -mgeneral-regs-only) */
__attribute__((visibility("hidden")))
void *cdng_audio_thread(void *arg);

/* Sector-aligned 4096 B BWF RIFF WAVE header builder (RIFF + WAVE + bext + fmt + JUNK + data) */
size_t cdng_build_bwf_wav_header(uint8_t *buf, size_t cap, uint32_t data_bytes, const char *clip_name);

/* Single-writer PrFILE2 WAV flusher (called strictly from cdng_writer_thread!) */
void cdng_audio_writer_init(cdng_audio_writer_t *w, const char *wav_path, const char *clip_name);
void cdng_audio_writer_set_ru_mode(cdng_audio_writer_t *w, uint8_t enable_2m_ru);
void cdng_audio_writer_drain(cdng_audio_writer_t *w, const cdng_prfile_ctx_t *pctx,
                             int final_flush, int abort_fast);

/* Telemetry snapshot for /tmp_wbshd/cdng_state.bin */
void cdng_audio_get_telemetry(uint32_t *out_bytes, uint32_t *out_pkts,
                              uint32_t *out_drops, uint32_t *out_discont,
                              uint32_t *out_status);

#endif /* CDNG_AUDIO_H */
