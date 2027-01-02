/*
 * me_dbl_exif.h — Sony-Safe EXIF / MPF / ICC Parser & Clean EXIF APP1 Builder
 *
 * - Parses APP1 EXIF (both II* LE and MM* BE TIFF headers):
 *     Orientation (0x0112, 1..8), Make, Model, Software, DateTime*, Artist,
 *     Copyright, ExposureTime, FNumber, ExposureProgram, ISO, FocalLength*,
 *     LensModel, ColorSpace, MeteringMode, WhiteBalance, ExposureBiasValue.
 * - Parses APP2 MPF (0xB002 MPEntry) to locate Sony's embedded ~1616x1080
 *   preview JPEG in O(1) seek time, with trailing FF D8..FF D9 fallback scan.
 * - Preserves APP2 ICC_PROFILE chunks verbatim while stripping stale MPF.
 * - Rebuilds a pristine TIFF/EXIF APP1 header with an IFD1 slot reserved for
 *   the freshly regenerated 160x120 JPEG thumbnail (patched in-place after
 *   streaming blend completes).
 */
#ifndef ME_DBL_EXIF_H
#define ME_DBL_EXIF_H

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#define ME_DBL_EXIF_STR_MAX        64u
#define ME_DBL_EXIF_MAX_ICC_CHUNKS 16u
#define ME_DBL_EXIF_MAX_ICC_TOTAL  65536u
#define ME_DBL_EXIF_THUMB_RESERVE  12288u

typedef struct me_dbl_rat_u {
    uint32_t num;
    uint32_t den;
    uint8_t  present;
} me_dbl_rat_u_t;

typedef struct me_dbl_rat_s {
    int32_t num;
    int32_t den;
    uint8_t present;
} me_dbl_rat_s_t;

typedef struct me_dbl_icc_chunk {
    uint8_t *data;  /* Payload after FF E2 <len> (starts with "ICC_PROFILE\0") */
    uint16_t len;
} me_dbl_icc_chunk_t;

typedef struct me_dbl_exif_info {
    uint8_t  has_exif;
    uint8_t  has_orientation;
    uint8_t  orientation;          /* 1..8, defaults to 1 */
    uint8_t  has_mpf;

    /* IFD0 strings */
    char     image_description[128];
    char     make[ME_DBL_EXIF_STR_MAX];
    char     model[ME_DBL_EXIF_STR_MAX];
    char     software[ME_DBL_EXIF_STR_MAX];
    char     datetime[ME_DBL_EXIF_STR_MAX];
    char     artist[ME_DBL_EXIF_STR_MAX];
    char     copyright[ME_DBL_EXIF_STR_MAX];

    me_dbl_rat_u_t x_res;
    me_dbl_rat_u_t y_res;
    uint16_t res_unit;
    uint8_t  has_res_unit;
    uint16_t ycbcr_pos;
    uint8_t  has_ycbcr_pos;

    /* ExifIFD metadata */
    me_dbl_rat_u_t exposure_time;
    me_dbl_rat_u_t fnumber;
    me_dbl_rat_s_t exp_bias;
    me_dbl_rat_u_t focal_length;
    uint16_t exposure_prog;
    uint8_t  has_exposure_prog;
    uint16_t iso;
    uint8_t  has_iso;
    uint16_t metering_mode;
    uint8_t  has_metering_mode;
    uint16_t white_balance;
    uint8_t  has_white_balance;
    uint16_t color_space;
    uint8_t  has_color_space;
    uint16_t focal_35mm;
    uint8_t  has_focal_35mm;
    char     dt_original[ME_DBL_EXIF_STR_MAX];
    char     dt_digitized[ME_DBL_EXIF_STR_MAX];
    char     user_comment[128];
    char     lens_model[ME_DBL_EXIF_STR_MAX];

    /* MPF preview pointer (if found in APP2 MPF) */
    uint64_t mpf_preview_off;
    uint32_t mpf_preview_size;

    /* Preserved APP2 ICC_PROFILE segments (owned heap buffers, freed by me_dbl_exif_free) */
    uint32_t           icc_count;
    size_t             icc_total_bytes;
    me_dbl_icc_chunk_t icc_chunks[ME_DBL_EXIF_MAX_ICC_CHUNKS];
} me_dbl_exif_info_t;

void me_dbl_exif_init(me_dbl_exif_info_t *info);
void me_dbl_exif_free(me_dbl_exif_info_t *info);

/* Parse JPEG headers (up to SOS) to extract EXIF, MPF preview pointer, and ICC chunks. */
int me_dbl_exif_scan_file(const char *path, me_dbl_exif_info_t *out);

/*
 * Locate embedded preview JPEG for Tier 1 ghost decode:
 *   1) APP2 MPF entry offset (O(1) seek)
 *   2) Fallback scan of trailing 512 KiB for FF D8 FF ... FF D9 with SOF width >= 320.
 * Returns 0 if found, <0 if not found.
 */
int me_dbl_exif_find_preview(FILE *fp, uint64_t file_size,
                             const me_dbl_exif_info_t *info,
                             uint64_t *out_off, uint32_t *out_size,
                             uint16_t *out_w, uint16_t *out_h,
                             uint8_t *out_prev_orient);

/*
 * Build a clean EXIF APP1 JPEG segment (starting with FF E1 <len_be16>) into `buf`
 * including Shot #2 metadata + IFD1 with reserved ME_DBL_EXIF_THUMB_RESERVE bytes
 * for the freshly generated 160x120 thumbnail.
 *
 * `out_thumb_len_field_off` and `out_thumb_data_off` are byte offsets relative to `buf[0]`.
 */
int me_dbl_exif_build_app1(const me_dbl_exif_info_t *src,
                           uint16_t out_w, uint16_t out_h,
                           uint8_t *buf, size_t buf_cap,
                           size_t *out_app1_len,
                           size_t *out_thumb_len_field_off,
                           size_t *out_thumb_data_off,
                           size_t *out_thumb_max_bytes);

#endif /* ME_DBL_EXIF_H */
