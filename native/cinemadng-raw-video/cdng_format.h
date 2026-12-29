/*
 * CinemaDNG 1.4 / TIFF-EP 12-bit Packed Bayer Encoder for Sony ILCE-7M4 .
 *
 * Calibrated directly against real A7M4 binaries, ARW captures, & live BIONZ XR L1
 * ENC_TYPE=16 DNG frames (which are ALREADY white-balanced by BIONZ XR L1 digital AWB!):
 * - Bayer CFA Pattern: RGGB {0, 1, 1, 2}
 * - 12-bit BlackLevel: {128, 128, 128, 128} (512 >> 2 from 14-bit A7M4 black pedestal)
 * - 12-bit WhiteLevel: 4095 (16383 >> 2)
 * - AsShotNeutral (pre-WB L1 RAW): [1.0000, 1.0000, 1.0000]
 * - ColorMatrix1 (StdA, CalibIllum1=17) & ColorMatrix2 (D65, CalibIllum2=21)
 * - ForwardMatrix1 (StdA -> D50) & ForwardMatrix2 (D65 -> D50)
 *
 * Produces CinemaDNG 1.4 files with 4096-byte 4 KiB-aligned header (IFD0 [8..640) +
 * ExifIFD [640..1024) + shared data pool [1024..4096)), strict ascending TIFF tag order,
 * SMPTE 12M / ST 12-2 (50p/60p half-rate) TimeCodes, FrameRate, ReelName, per-frame
 * EXIF/Lens/Body/Exposure metadata, Comp=1, BPS=12, StripOffsets=4096, MSB-first 12-bit packed.
 */
#ifndef CDNG_FORMAT_H
#define CDNG_FORMAT_H

#include <stddef.h>
#include <stdint.h>

#define CDNG_HEADER_BYTES      4096u /* 4 KiB page- and 512B-sector-aligned DNG header */

/* Per-frame EXIF / Lens / Body / Exposure / RTC metadata snapshot (pure integer POD, 0 FP/NEON) */
typedef struct {
    /* Live camera RTC anchor + monotonic reference (captured OUTSIDE model lock at REC start) */
    uint64_t mono_anchor_us;    /* CLOCK_MONOTONIC us when RTC was sampled */
    uint16_t rtc_year;          /* e.g. 2026 (2000..2099) */
    uint8_t  rtc_month;         /* 1..12 */
    uint8_t  rtc_day;           /* 1..31 */
    uint8_t  rtc_hour;          /* 0..23 */
    uint8_t  rtc_minute;        /* 0..59 */
    uint8_t  rtc_second;        /* 0..59 */
    uint8_t  rtc_valid;         /* 1 -> emit DateTime*, SubSecTime*, OffsetTime* */
    int16_t  rtc_tz_total_min;  /* tz_min + dst_min (e.g. +480 for "+08:00") */
    uint16_t fno_x100;          /* live FNumber * 100 (e.g. 140 = f/1.4; 0 = omit) */
    uint16_t fno_min_x100;      /* lens max aperture F * 100 (e.g. 140 = f/1.4; 0 = omit) */
    uint16_t fl_35mm;           /* FocalLengthIn35mmFilm (0 = omit) */
    /* Live exposure (updated at 25 Hz on UI thread under native_model_enter/leave) */
    uint32_t exp_time_num;      /* ExposureTime rational num (e.g. 1) */
    uint32_t exp_time_den;      /* ExposureTime rational den (e.g. 50; 0 or num==65535 = omit) */
    uint32_t iso;               /* live ISO sensitivity (40..409600; 0 = omit) */
    int16_t  ev_bias_x10;       /* ExposureBiasValue * 10 (-50..+50 -> SRATIONAL(v, 10)) */
    uint8_t  ev_bias_valid;     /* 1 -> emit 0x9204 ExposureBiasValue */
    uint8_t  exp_program;       /* EXIF 0x8822 (1=M, 2=P, 3=A, 4=S; 0 = omit) */
    uint8_t  exp_mode;          /* EXIF 0xA402 (0=Auto, 1=Manual) */
    uint8_t  exp_mode_valid;    /* 1 -> emit 0xA402 */
    uint8_t  metering_mode;     /* EXIF 0x9207 (1=Avg, 2=Center, 3=Spot, 5=Multi, 255=Highlight) */
    uint8_t  metering_valid;    /* 1 -> emit 0x9207 */
    uint8_t  wb_mode;           /* EXIF 0xA403 (0=Auto, 1=Manual) */
    uint8_t  wb_valid;          /* 1 -> emit 0xA403 */
    uint8_t  lens_attached;     /* lens_information != 0 (0 -> omit CPU lens tags!) */
    uint8_t  lens_spec_valid;   /* 1 -> emit 0xA432 LensSpecification & 0xC630 LensInfo */
    uint32_t wb_kelvin;         /* live act_white_balance_color_temp (2000..15000 K) */
    /* Focal length & LensSpecification (scale-invariant RATIONALs) */
    uint32_t fl_num;            /* FocalLength numerator (0 = omit) */
    uint32_t fl_den;            /* FocalLength denominator (0 = omit) */
    uint32_t fl_min_num;        /* LensSpec min FL num */
    uint32_t fl_min_den;        /* LensSpec min FL den */
    uint32_t fl_max_num;        /* LensSpec max FL num */
    uint32_t fl_max_den;        /* LensSpec max FL den */
    /* Body & Lens ASCII/UTF-8 strings (NUL-terminated; empty -> omit tag) */
    uint32_t body_serial_u32;   /* raw serial_number uint32_t (0 = omit) */
    char     body_serial[16];   /* formatted Sony 7-char uppercase hex/BCD */
    char     lens_make[20];     /* e.g. "Sony" */
    char     lens_model[68];    /* e.g. "FE 50mm F1.4 GM" */
    char     lens_serial[20];   /* NUL-terminated lens serial */
} cdng_exif_meta_t;

typedef struct {
    uint32_t width;            /* Output Bayer active width (must be even; e.g. 2334 / 3504 / 4672) */
    uint32_t height;           /* Output Bayer active height (must be even; e.g. 1314 / 2336 / 2628) */
    uint32_t fps_num;          /* e.g. 24000, 25000, 30000, 50000, 60000 */
    uint32_t fps_den;          /* e.g. 1001 or 1000 */
    uint32_t frame_index;      /* 0-based frame counter for SMPTE 12M / ST 12-2 TimeCodes */
    uint32_t black_level[4];   /* R, Gr, Gb, B black levels (default 128) */
    uint32_t white_level;      /* default 4095 */
    uint32_t as_shot_num[3];   /* R, G, B neutral numerators (pre-WB: 10000, 10000, 10000) */
    uint32_t as_shot_den[3];   /* R, G, B neutral denominators (default 10000) */
    char     reel_name[32];    /* e.g. "CDNG_0001" */
    uint64_t frame_mono_us;    /* CLOCK_MONOTONIC us for this frame (used with exif->mono_anchor_us) */
    const cdng_exif_meta_t *exif; /* Optional per-frame EXIF/Lens/Body/Exposure/RTC snapshot */
    uint32_t tc_start_frames;  /* Frame #0 SMPTE TC offset in frames since 00:00:00:00 (0 = 00:00:00:00) */
    uint8_t  tc_drop_frame;    /* 1 = SMPTE 12M Drop-Frame (29.97/59.94 DF), 0 = Non-Drop-Frame */
    uint8_t  tc_pad[3];
} cdng_frame_params_t;

/* Shared minimal freestanding byte/LE helpers defined once in cdng_format.c (-328 B RX across TUs). */
#if defined(__ELF__)
#define CDNG_SHARED_HIDDEN __attribute__((visibility("hidden"), noinline))
#else
#define CDNG_SHARED_HIDDEN
#endif
CDNG_SHARED_HIDDEN void     cdng_bzero(void *dst, size_t n);
CDNG_SHARED_HIDDEN void     cdng_bcopy(void *dst, const void *src, size_t n);
CDNG_SHARED_HIDDEN uint16_t cdng_rd16(const uint8_t *p);
CDNG_SHARED_HIDDEN uint32_t cdng_rd32(const uint8_t *p);
CDNG_SHARED_HIDDEN void     cdng_wr16(uint8_t *p, uint16_t v);
CDNG_SHARED_HIDDEN void     cdng_wr32(uint8_t *p, uint32_t v);

/* Pure-integer helper: convert fno_x100 (e.g. 140 -> f/1.4) to APEX Q8 (2*log2(F)*256, e.g. 248). */
uint32_t cdng_fno_x100_to_apex_q8(uint32_t fno_x100);

/* Pure-integer Gregorian calendar rollover: anchor RTC + add_sec -> formatted EXIF/BWF strings. */
void cdng_rtc_add_seconds(uint16_t y, uint8_t mo, uint8_t d,
                          uint8_t h, uint8_t mi, uint8_t s,
                          uint64_t add_sec,
                          uint16_t *out_y, uint8_t *out_mo, uint8_t *out_d,
                          uint8_t *out_h, uint8_t *out_mi, uint8_t *out_s);

void cdng_format_bwf_datetime(const cdng_exif_meta_t *exif, uint64_t frame_mono_us,
                              char out_date[11], char out_time[9]);

/* Shared SMPTE 12M / ST 12-2 / ST 12-3 BCD TimeCode packer (used by DNG Tag 51043 & SRAW v3 hdr+100). */
uint32_t cdng_pack_smpte_bcd_u32(uint32_t start_frames, uint32_t frame_index,
                                 uint32_t fps_num, uint32_t fps_den, uint8_t drop_frame);

/* Initialize params with verified A7M4 12-bit defaults. */
void cdng_params_init_a7m4_12bit(cdng_frame_params_t *p,
                                 uint32_t width, uint32_t height,
                                 uint32_t fps_num, uint32_t fps_den,
                                 uint32_t frame_index,
                                 const char *reel_name);

/* Exact packed 12-bit payload byte size: (width * 12 / 8) * height (width must be even). */
static inline size_t cdng_packed12_bytes(uint32_t width, uint32_t height) {
    return ((size_t)width * 3u / 2u) * (size_t)height;
}

/* Total CinemaDNG file size (uncompressed) = CDNG_HEADER_BYTES + cdng_packed12_bytes(width, height). */
static inline size_t cdng_total_file_bytes(uint32_t width, uint32_t height) {
    return (size_t)CDNG_HEADER_BYTES + cdng_packed12_bytes(width, height);
}

/* Build complete 4096-byte 12-bit uncompressed CinemaDNG 1.4 / TIFF-EP header into hdr_out[CDNG_HEADER_BYTES].
 * Returns 0 on success, < 0 on invalid params. */
int cdng_build_dng_header(uint8_t *hdr_out, size_t hdr_cap, const cdng_frame_params_t *p);

/* Crop an even-aligned (crop_x, crop_y) window of size (out_w x out_h) from a 16-bit LE
 * source Bayer frame (stride = src_stride_px pixels) and pack to TIFF/DNG 1.4 12-bit
 * MSB-first big-endian-bit-order stream. Returns packed byte count on success, 0 on error. */
size_t cdng_pack_u16_crop_to_12bit(uint8_t *dst,
                                   const uint16_t *src,
                                   uint32_t src_stride_px,
                                   uint32_t crop_x,
                                   uint32_t crop_y,
                                   uint32_t out_w,
                                   uint32_t out_h,
                                   uint8_t  bit_shift);

/* Unpack Sony BIONZ XR native 2-row-paired 2x2 Bayer quad (B2R) DDR format into raster
 * CinemaDNG 1.4 12-bit MSB-first RGGB payload (strictly -mgeneral-regs-only scalar). */
size_t cdng_pack_b2r_u16_crop_to_12bit(uint8_t *dst,
                                       const uint64_t *src_b2r,
                                       uint32_t src_stride_px,
                                       uint32_t crop_x,
                                       uint32_t crop_y,
                                       uint32_t out_w,
                                       uint32_t out_h,
                                       uint8_t  bit_shift,
                                       uint64_t *line_scratch);

/* ARM64 NEON SIMD B2R 12-bit packer (isolated in cdng_pack_neon.c):
 * - MUST ONLY be called from normal userspace pthread(s) (NEVER from a -mgeneral-regs-only
 * AP hook trampoline that does not preserve q0..q31!).
 * - Produces 100% bit-identical output to cdng_pack_b2r_u16_crop_to_12bit. */
size_t cdng_pack_b2r_u16_crop_to_12bit_neon(uint8_t *dst,
                                            const uint64_t *src_b2r,
                                            uint32_t src_stride_px,
                                            uint32_t crop_x,
                                            uint32_t crop_y,
                                            uint32_t out_w,
                                            uint32_t out_h,
                                            uint8_t  bit_shift);

/* ARM64 NEON non-temporal streaming memcpy (prfm pldl1strm + 64B ldp/stnp q when dst is
 * 16B-aligned, with safe arbitrary unaligned head/tail handling; portable fallback on host).
 * - MUST ONLY be called from normal userspace pthread(s). */
void cdng_memcpy_nt_neon(void *dst, const void *src, uint32_t nbytes);

#endif /* CDNG_FORMAT_H */
