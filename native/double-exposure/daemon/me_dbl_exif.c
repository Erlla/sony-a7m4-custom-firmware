/*
 * me_dbl_exif.c — Sony-Safe EXIF / MPF / ICC Parser & Clean EXIF APP1 Builder
 */
#if !defined(_WIN32) && !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L
#endif
#include "me_dbl_exif.h"
#include "../me_dbl_proto.h"

#include <stdlib.h>
#include <string.h>

/* =========================================================================
 * Portable 64-bit file seek helper
 * ========================================================================= */
static int seek64(FILE *fp, uint64_t off) {
#if defined(_WIN32)
    return _fseeki64(fp, (long long)off, SEEK_SET);
#else
    return fseeko(fp, (off_t)off, SEEK_SET);
#endif
}

static uint64_t file_size64(FILE *fp) {
#if defined(_WIN32)
    if (_fseeki64(fp, 0, SEEK_END) != 0) return 0;
    long long sz = _ftelli64(fp);
    _fseeki64(fp, 0, SEEK_SET);
    return sz > 0 ? (uint64_t)sz : 0;
#else
    if (fseeko(fp, 0, SEEK_END) != 0) return 0;
    off_t sz = ftello(fp);
    fseeko(fp, 0, SEEK_SET);
    return sz > 0 ? (uint64_t)sz : 0;
#endif
}

/* =========================================================================
 * Endian helpers
 * ========================================================================= */
static uint16_t rd16_be(const uint8_t *p) {
    return (uint16_t)(((uint16_t)p[0] << 8) | (uint16_t)p[1]);
}

static uint16_t rd16_tiff(const uint8_t *p, int le) {
    if (le) return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
    return (uint16_t)(((uint16_t)p[0] << 8) | (uint16_t)p[1]);
}

static uint32_t rd32_tiff(const uint8_t *p, int le) {
    if (le) {
        return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
               ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
    }
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static void wr16_le(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
}

static void wr32_le(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static void wr16_be(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)((v >> 8) & 0xFFu);
    p[1] = (uint8_t)(v & 0xFFu);
}

/* =========================================================================
 * Init / Free
 * ========================================================================= */
void me_dbl_exif_init(me_dbl_exif_info_t *info) {
    memset(info, 0, sizeof(*info));
    info->orientation = 1u;
}

void me_dbl_exif_free(me_dbl_exif_info_t *info) {
    if (!info) return;
    for (uint32_t i = 0; i < info->icc_count; ++i) {
        free(info->icc_chunks[i].data);
        info->icc_chunks[i].data = NULL;
        info->icc_chunks[i].len = 0;
    }
    info->icc_count = 0;
    info->icc_total_bytes = 0;
}

/* =========================================================================
 * TIFF / EXIF IFD Parsing
 * ========================================================================= */
static void copy_tiff_ascii(const uint8_t *tiff, size_t tiff_len, int le,
                            uint32_t count, const uint8_t *val_field,
                            char *dst, size_t dst_cap) {
    if (count == 0 || dst_cap == 0) return;
    const uint8_t *src = NULL;
    if (count <= 4u) {
        src = val_field;
    } else {
        uint32_t off = rd32_tiff(val_field, le);
        if ((size_t)off >= tiff_len || (size_t)count > tiff_len - (size_t)off) return;
        src = tiff + off;
    }
    size_t n = (size_t)count;
    if (n >= dst_cap) n = dst_cap - 1u;
    memcpy(dst, src, n);
    dst[n] = '\0';
    /* Trim trailing whitespace/NUL safely */
    while (n > 0 && (dst[n - 1] == '\0' || dst[n - 1] == ' ')) {
        dst[--n] = '\0';
    }
}

static int read_tiff_short(const uint8_t *val_field, int le, uint16_t typ, uint16_t *out) {
    if (typ == 3u) { /* SHORT */
        *out = rd16_tiff(val_field, le);
        return 1;
    }
    if (typ == 4u) { /* LONG */
        uint32_t v = rd32_tiff(val_field, le);
        if (v <= 0xFFFFu) {
            *out = (uint16_t)v;
            return 1;
        }
    }
    return 0;
}

static int read_tiff_rat_u(const uint8_t *tiff, size_t tiff_len, int le,
                           uint16_t typ, uint32_t count, const uint8_t *val_field,
                           me_dbl_rat_u_t *out) {
    if (typ != 5u || count < 1u) return 0;
    uint32_t off = rd32_tiff(val_field, le);
    if ((size_t)off + 8u > tiff_len) return 0;
    out->num = rd32_tiff(tiff + off, le);
    out->den = rd32_tiff(tiff + off + 4u, le);
    if (out->den == 0u) out->den = 1u;
    out->present = 1u;
    return 1;
}

static int read_tiff_rat_s(const uint8_t *tiff, size_t tiff_len, int le,
                           uint16_t typ, uint32_t count, const uint8_t *val_field,
                           me_dbl_rat_s_t *out) {
    if (typ != 10u || count < 1u) return 0;
    uint32_t off = rd32_tiff(val_field, le);
    if ((size_t)off + 8u > tiff_len) return 0;
    out->num = (int32_t)rd32_tiff(tiff + off, le);
    out->den = (int32_t)rd32_tiff(tiff + off + 4u, le);
    if (out->den == 0) out->den = 1;
    out->present = 1u;
    return 1;
}

static void parse_exif_subifd(const uint8_t *tiff, size_t tiff_len, int le,
                              uint32_t ifd_off, me_dbl_exif_info_t *info) {
    if ((size_t)ifd_off + 2u > tiff_len) return;
    uint16_t cnt = rd16_tiff(tiff + ifd_off, le);
    if (cnt > 256u) cnt = 256u;
    size_t pos = (size_t)ifd_off + 2u;
    for (uint16_t i = 0; i < cnt; ++i, pos += 12u) {
        if (pos + 12u > tiff_len) break;
        const uint8_t *e = tiff + pos;
        uint16_t tag = rd16_tiff(e, le);
        uint16_t typ = rd16_tiff(e + 2u, le);
        uint32_t num = rd32_tiff(e + 4u, le);
        const uint8_t *vf = e + 8u;
        uint16_t sv = 0;
        switch (tag) {
            case 0x829Au:
                read_tiff_rat_u(tiff, tiff_len, le, typ, num, vf, &info->exposure_time);
                break;
            case 0x829Du:
                read_tiff_rat_u(tiff, tiff_len, le, typ, num, vf, &info->fnumber);
                break;
            case 0x8822u:
                if (read_tiff_short(vf, le, typ, &sv)) {
                    info->exposure_prog = sv;
                    info->has_exposure_prog = 1u;
                }
                break;
            case 0x8827u:
                if (read_tiff_short(vf, le, typ, &sv)) {
                    info->iso = sv;
                    info->has_iso = 1u;
                }
                break;
            case 0x9003u:
                if (typ == 2u) copy_tiff_ascii(tiff, tiff_len, le, num, vf, info->dt_original, sizeof(info->dt_original));
                break;
            case 0x9004u:
                if (typ == 2u) copy_tiff_ascii(tiff, tiff_len, le, num, vf, info->dt_digitized, sizeof(info->dt_digitized));
                break;
            case 0x9204u:
                read_tiff_rat_s(tiff, tiff_len, le, typ, num, vf, &info->exp_bias);
                break;
            case 0x9207u:
                if (read_tiff_short(vf, le, typ, &sv)) {
                    info->metering_mode = sv;
                    info->has_metering_mode = 1u;
                }
                break;
            case 0x920Au:
                read_tiff_rat_u(tiff, tiff_len, le, typ, num, vf, &info->focal_length);
                break;
            case 0xA001u:
                if (read_tiff_short(vf, le, typ, &sv)) {
                    info->color_space = sv;
                    info->has_color_space = 1u;
                }
                break;
            case 0xA403u:
                if (read_tiff_short(vf, le, typ, &sv)) {
                    info->white_balance = sv;
                    info->has_white_balance = 1u;
                }
                break;
            case 0xA405u:
                if (read_tiff_short(vf, le, typ, &sv)) {
                    info->focal_35mm = sv;
                    info->has_focal_35mm = 1u;
                }
                break;
            case 0xA434u:
                if (typ == 2u) copy_tiff_ascii(tiff, tiff_len, le, num, vf, info->lens_model, sizeof(info->lens_model));
                break;
            default:
                break;
        }
    }
}

static void parse_exif_app1(const uint8_t *seg, size_t seg_len, me_dbl_exif_info_t *info) {
    if (seg_len < 14u || memcmp(seg, "Exif\0\0", 6u) != 0) return;
    const uint8_t *tiff = seg + 6u;
    size_t tiff_len = seg_len - 6u;
    int le = 0;
    if (tiff[0] == 'I' && tiff[1] == 'I') le = 1;
    else if (tiff[0] == 'M' && tiff[1] == 'M') le = 0;
    else return;
    if (rd16_tiff(tiff + 2u, le) != 42u) return;

    uint32_t ifd0 = rd32_tiff(tiff + 4u, le);
    if ((size_t)ifd0 + 2u > tiff_len) return;
    info->has_exif = 1u;

    uint16_t cnt = rd16_tiff(tiff + ifd0, le);
    if (cnt > 256u) cnt = 256u;
    size_t pos = (size_t)ifd0 + 2u;
    uint32_t exif_ifd_off = 0u;

    for (uint16_t i = 0; i < cnt; ++i, pos += 12u) {
        if (pos + 12u > tiff_len) break;
        const uint8_t *e = tiff + pos;
        uint16_t tag = rd16_tiff(e, le);
        uint16_t typ = rd16_tiff(e + 2u, le);
        uint32_t num = rd32_tiff(e + 4u, le);
        const uint8_t *vf = e + 8u;
        uint16_t sv = 0;
        switch (tag) {
            case 0x010Fu:
                if (typ == 2u) copy_tiff_ascii(tiff, tiff_len, le, num, vf, info->make, sizeof(info->make));
                break;
            case 0x0110u:
                if (typ == 2u) copy_tiff_ascii(tiff, tiff_len, le, num, vf, info->model, sizeof(info->model));
                break;
            case 0x0112u:
                if (read_tiff_short(vf, le, typ, &sv) && sv >= 1u && sv <= 8u) {
                    info->orientation = (uint8_t)sv;
                    info->has_orientation = 1u;
                }
                break;
            case 0x011Au:
                read_tiff_rat_u(tiff, tiff_len, le, typ, num, vf, &info->x_res);
                break;
            case 0x011Bu:
                read_tiff_rat_u(tiff, tiff_len, le, typ, num, vf, &info->y_res);
                break;
            case 0x0128u:
                if (read_tiff_short(vf, le, typ, &sv)) {
                    info->res_unit = sv;
                    info->has_res_unit = 1u;
                }
                break;
            case 0x0131u:
                if (typ == 2u) copy_tiff_ascii(tiff, tiff_len, le, num, vf, info->software, sizeof(info->software));
                break;
            case 0x0132u:
                if (typ == 2u) copy_tiff_ascii(tiff, tiff_len, le, num, vf, info->datetime, sizeof(info->datetime));
                break;
            case 0x013Bu:
                if (typ == 2u) copy_tiff_ascii(tiff, tiff_len, le, num, vf, info->artist, sizeof(info->artist));
                break;
            case 0x0213u:
                if (read_tiff_short(vf, le, typ, &sv)) {
                    info->ycbcr_pos = sv;
                    info->has_ycbcr_pos = 1u;
                }
                break;
            case 0x8298u:
                if (typ == 2u) copy_tiff_ascii(tiff, tiff_len, le, num, vf, info->copyright, sizeof(info->copyright));
                break;
            case 0x8769u:
                if (typ == 4u && num >= 1u) {
                    exif_ifd_off = rd32_tiff(vf, le);
                }
                break;
            default:
                break;
        }
    }

    if (exif_ifd_off > 0u && (size_t)exif_ifd_off < tiff_len) {
        parse_exif_subifd(tiff, tiff_len, le, exif_ifd_off, info);
    }
}

/* Parse APP2 MPF header (tag 0xB002 MPEntry array) */
static void parse_mpf_app2(const uint8_t *seg, size_t seg_len,
                           uint64_t seg_file_off, uint64_t file_size,
                           me_dbl_exif_info_t *info) {
    if (seg_len < 12u || memcmp(seg, "MPF\0", 4u) != 0) return;
    info->has_mpf = 1u;

    const uint8_t *tiff = seg + 4u;
    size_t tiff_len = seg_len - 4u;
    uint64_t tiff_file_base = seg_file_off + 4u;

    int le = 0;
    if (tiff[0] == 'I' && tiff[1] == 'I') le = 1;
    else if (tiff[0] == 'M' && tiff[1] == 'M') le = 0;
    else return;
    if (rd16_tiff(tiff + 2u, le) != 42u) return;

    uint32_t ifd0 = rd32_tiff(tiff + 4u, le);
    if ((size_t)ifd0 + 2u > tiff_len) return;

    uint16_t cnt = rd16_tiff(tiff + ifd0, le);
    if (cnt > 64u) cnt = 64u;
    size_t pos = (size_t)ifd0 + 2u;

    for (uint16_t i = 0; i < cnt; ++i, pos += 12u) {
        if (pos + 12u > tiff_len) break;
        const uint8_t *e = tiff + pos;
        uint16_t tag = rd16_tiff(e, le);
        uint32_t num = rd32_tiff(e + 4u, le);
        uint32_t val = rd32_tiff(e + 8u, le);
        if (tag == 0xB002u && num >= 32u) {
            uint32_t nimg = num / 16u;
            if (nimg > 16u) nimg = 16u;
            if ((size_t)val + (size_t)nimg * 16u > tiff_len) break;
            /* Prefer largest valid non-primary preview entry (attr type 0x010002 = Large Thumbnail Class 2) */
            uint64_t best_off = 0;
            uint32_t best_sz = 0;
            for (uint32_t k = 0; k < nimg; ++k) {
                const uint8_t *me = tiff + val + k * 16u;
                uint32_t attr = rd32_tiff(me, le);
                uint32_t img_sz = rd32_tiff(me + 4u, le);
                uint32_t img_off = rd32_tiff(me + 8u, le);
                (void)attr;
                if (img_off == 0u || img_sz < 1024u) continue;
                uint64_t abs_off = tiff_file_base + (uint64_t)img_off;
                if (abs_off < file_size && (uint64_t)img_sz <= file_size - abs_off) {
                    if (img_sz > best_sz) {
                        best_sz = img_sz;
                        best_off = abs_off;
                    }
                }
            }
            if (best_sz > 0u) {
                info->mpf_preview_off = best_off;
                info->mpf_preview_size = best_sz;
            }
        }
    }
}

/* =========================================================================
 * Public: Scan JPEG headers (SOI .. SOS)
 * ========================================================================= */
int me_dbl_exif_scan_file(const char *path, me_dbl_exif_info_t *out) {
    me_dbl_exif_init(out);
    if (!path || !out) return ME_DBL_ERR_BAD_REQ;

    FILE *fp = fopen(path, "rb");
    if (!fp) return ME_DBL_ERR_IO;

    uint64_t fsz = file_size64(fp);
    if (fsz < 4u) {
        fclose(fp);
        return ME_DBL_ERR_JPEG_PARSE;
    }

    uint8_t soi[2];
    if (fread(soi, 1u, 2u, fp) != 2u || soi[0] != 0xFFu || soi[1] != 0xD8u) {
        fclose(fp);
        return ME_DBL_ERR_JPEG_PARSE;
    }

    uint64_t pos = 2u;
    uint8_t *seg_buf = NULL;
    size_t seg_cap = 0;

    while (pos + 2u <= fsz) {
        int c = fgetc(fp);
        if (c == EOF) break;
        pos++;
        if (c != 0xFF) continue;

        /* Skip fill 0xFF bytes */
        int m;
        do {
            m = fgetc(fp);
            if (m == EOF) goto done;
            pos++;
        } while (m == 0xFF);

        if (m == 0x00 || (m >= 0xD0 && m <= 0xD7) || m == 0x01) {
            continue;
        }
        if (m == 0xD9 || m == 0xDA) {
            /* EOI or SOS: metadata headers finished */
            break;
        }

        uint8_t len_b[2];
        if (fread(len_b, 1u, 2u, fp) != 2u) break;
        pos += 2u;
        uint16_t seg_len = rd16_be(len_b);
        if (seg_len < 2u) break;
        size_t payload_len = (size_t)(seg_len - 2u);
        if (pos + payload_len > fsz) break;

        if ((m == 0xE1 || m == 0xE2) && payload_len >= 6u) {
            if (payload_len > seg_cap) {
                uint8_t *nb = (uint8_t *)realloc(seg_buf, payload_len);
                if (!nb) {
                    /* Non-fatal: skip segment if OOM */
                    if (seek64(fp, pos + payload_len) != 0) break;
                    pos += payload_len;
                    continue;
                }
                seg_buf = nb;
                seg_cap = payload_len;
            }
            if (fread(seg_buf, 1u, payload_len, fp) != payload_len) break;
            if (m == 0xE1 && !out->has_exif && memcmp(seg_buf, "Exif\0\0", 6u) == 0) {
                parse_exif_app1(seg_buf, payload_len, out);
            } else if (m == 0xE2 && payload_len >= 12u && memcmp(seg_buf, "MPF\0", 4u) == 0) {
                parse_mpf_app2(seg_buf, payload_len, pos, fsz, out);
            } else if (m == 0xE2 && payload_len >= 14u && memcmp(seg_buf, "ICC_PROFILE\0", 12u) == 0) {
                if (out->icc_count < ME_DBL_EXIF_MAX_ICC_CHUNKS &&
                    out->icc_total_bytes + payload_len <= ME_DBL_EXIF_MAX_ICC_TOTAL) {
                    uint8_t *copy = (uint8_t *)malloc(payload_len);
                    if (copy) {
                        memcpy(copy, seg_buf, payload_len);
                        out->icc_chunks[out->icc_count].data = copy;
                        out->icc_chunks[out->icc_count].len = (uint16_t)payload_len;
                        out->icc_count++;
                        out->icc_total_bytes += payload_len;
                    }
                }
            }
            pos += payload_len;
        } else {
            pos += payload_len;
            if (seek64(fp, pos) != 0) break;
        }
    }

done:
    free(seg_buf);
    fclose(fp);
    return ME_DBL_OK;
}

/* =========================================================================
 * Helper: validate an embedded JPEG candidate at buffer offset
 * ========================================================================= */
static int probe_embedded_jpeg_mem(const uint8_t *buf, size_t len,
                                   uint16_t *out_w, uint16_t *out_h,
                                   uint8_t *out_orient) {
    if (len < 32u || buf[0] != 0xFFu || buf[1] != 0xD8u) return 0;
    size_t i = 2u;
    uint16_t w = 0, h = 0;
    uint8_t orient = 0u;
    int got_sof = 0;

    while (i + 2u <= len) {
        if (buf[i] != 0xFFu) return 0;
        while (i < len && buf[i] == 0xFFu) i++;
        if (i >= len) return 0;
        uint8_t m = buf[i++];
        if (m == 0xD9u) break;
        if (m == 0xDAu) {
            if (!got_sof) return 0;
            if (out_w) *out_w = w;
            if (out_h) *out_h = h;
            if (out_orient) *out_orient = orient;
            return 1;
        }
        if (m == 0x00u || m == 0x01u || (m >= 0xD0u && m <= 0xD7u)) continue;
        if (i + 2u > len) return 0;
        uint16_t sl = rd16_be(buf + i);
        if (sl < 2u || i + sl > len) return 0;
        if ((m == 0xC0u || m == 0xC1u) && sl >= 8u) {
            uint8_t prec = buf[i + 2u];
            h = rd16_be(buf + i + 3u);
            w = rd16_be(buf + i + 5u);
            uint8_t nc = buf[i + 7u];
            if (prec == 8u && (nc == 1u || nc == 3u) && w >= 320u && h >= 200u) {
                got_sof = 1;
            } else {
                return 0;
            }
        } else if (m == 0xE1u && sl >= 16u && memcmp(buf + i + 2u, "Exif\0\0", 6u) == 0) {
            me_dbl_exif_info_t tmp;
            me_dbl_exif_init(&tmp);
            parse_exif_app1(buf + i + 2u, (size_t)(sl - 2u), &tmp);
            if (tmp.has_orientation) orient = tmp.orientation;
        }
        i += sl;
    }
    return 0;
}

int me_dbl_exif_find_preview(FILE *fp, uint64_t file_size,
                             const me_dbl_exif_info_t *info,
                             uint64_t *out_off, uint32_t *out_size,
                             uint16_t *out_w, uint16_t *out_h,
                             uint8_t *out_prev_orient) {
    if (!fp || file_size < 4096u || !out_off || !out_size) return -1;

    /* Path 1: O(1) APP2 MPF entry offset */
    if (info && info->mpf_preview_off > 0u && info->mpf_preview_size >= 1024u &&
        info->mpf_preview_off + info->mpf_preview_size <= file_size) {
        uint8_t hdr[2048];
        size_t probe_len = info->mpf_preview_size < sizeof(hdr) ? info->mpf_preview_size : sizeof(hdr);
        if (seek64(fp, info->mpf_preview_off) == 0 &&
            fread(hdr, 1u, probe_len, fp) == probe_len) {
            uint16_t pw = 0, ph = 0;
            uint8_t po = 0;
            if (probe_embedded_jpeg_mem(hdr, probe_len, &pw, &ph, &po)) {
                *out_off = info->mpf_preview_off;
                *out_size = info->mpf_preview_size;
                if (out_w) *out_w = pw;
                if (out_h) *out_h = ph;
                if (out_prev_orient) *out_prev_orient = po;
                return 0;
            }
        }
    }

    /* Path 2: Fallback tail scan (last 512 KiB) for embedded preview JPEG */
    uint64_t scan_window = 524288u;
    uint64_t start_off = (file_size > scan_window + 2u) ? (file_size - scan_window) : 2u;
    size_t tail_len = (size_t)(file_size - start_off);
    uint8_t *tail = (uint8_t *)malloc(tail_len);
    if (!tail) return -1;

    if (seek64(fp, start_off) != 0 || fread(tail, 1u, tail_len, fp) != tail_len) {
        free(tail);
        return -1;
    }

    int found = -1;
    for (size_t i = 0; i + 64u < tail_len; ++i) {
        if (tail[i] == 0xFFu && tail[i + 1u] == 0xD8u && tail[i + 2u] == 0xFFu) {
            uint16_t pw = 0, ph = 0;
            uint8_t po = 0;
            size_t avail = tail_len - i;
            if (probe_embedded_jpeg_mem(tail + i, avail < 4096u ? avail : 4096u, &pw, &ph, &po)) {
                /* Verify trailing FF D9 exists after SOS */
                size_t eoi_end = 0;
                for (size_t j = tail_len; j >= i + 32u; --j) {
                    if (tail[j - 2u] == 0xFFu && tail[j - 1u] == 0xD9u) {
                        eoi_end = j;
                        break;
                    }
                }
                if (eoi_end > i + 1024u) {
                    *out_off = start_off + (uint64_t)i;
                    *out_size = (uint32_t)(eoi_end - i);
                    if (out_w) *out_w = pw;
                    if (out_h) *out_h = ph;
                    if (out_prev_orient) *out_prev_orient = po;
                    found = 0;
                    break;
                }
            }
        }
    }

    free(tail);
    return found;
}

/* =========================================================================
 * Clean EXIF APP1 Builder (IFD0 + ExifIFD + IFD1 + Reserved Thumbnail Slot)
 * ========================================================================= */
typedef struct tiff_tag_item {
    uint16_t tag;
    uint16_t typ;
    uint32_t count;
    uint8_t  inline_val[4];
    const uint8_t *ext_ptr;
    size_t   ext_len;
    int      is_offset_patch; /* 1 = ExifIFD, 2 = ThumbOff, 3 = ThumbLen */
} tiff_tag_item_t;

typedef struct tiff_ifd_list {
    tiff_tag_item_t items[24];
    uint32_t count;
} tiff_ifd_list_t;

static void ifd_add_short(tiff_ifd_list_t *l, uint16_t tag, uint16_t v) {
    if (l->count >= 24u) return;
    tiff_tag_item_t *it = &l->items[l->count++];
    memset(it, 0, sizeof(*it));
    it->tag = tag;
    it->typ = 3u;
    it->count = 1u;
    wr16_le(it->inline_val, v);
}

static void ifd_add_long(tiff_ifd_list_t *l, uint16_t tag, uint32_t v, int patch_kind) {
    if (l->count >= 24u) return;
    tiff_tag_item_t *it = &l->items[l->count++];
    memset(it, 0, sizeof(*it));
    it->tag = tag;
    it->typ = 4u;
    it->count = 1u;
    wr32_le(it->inline_val, v);
    it->is_offset_patch = patch_kind;
}

static void ifd_add_undef4(tiff_ifd_list_t *l, uint16_t tag, const char s[4]) {
    if (l->count >= 24u) return;
    tiff_tag_item_t *it = &l->items[l->count++];
    memset(it, 0, sizeof(*it));
    it->tag = tag;
    it->typ = 7u;
    it->count = 4u;
    memcpy(it->inline_val, s, 4u);
}

static void ifd_add_ascii(tiff_ifd_list_t *l, uint16_t tag, const char *s) {
    if (!s || !s[0] || l->count >= 24u) return;
    size_t n = strlen(s) + 1u; /* include NUL */
    tiff_tag_item_t *it = &l->items[l->count++];
    memset(it, 0, sizeof(*it));
    it->tag = tag;
    it->typ = 2u;
    it->count = (uint32_t)n;
    if (n <= 4u) {
        memcpy(it->inline_val, s, n);
    } else {
        it->ext_ptr = (const uint8_t *)s;
        it->ext_len = n;
    }
}

static void ifd_add_rat_buf(tiff_ifd_list_t *l, uint16_t tag, uint16_t typ, const uint8_t buf8[8]) {
    if (l->count >= 24u) return;
    tiff_tag_item_t *it = &l->items[l->count++];
    memset(it, 0, sizeof(*it));
    it->tag = tag;
    it->typ = typ;
    it->count = 1u;
    it->ext_ptr = buf8;
    it->ext_len = 8u;
}

static void ifd_add_undef_buf(tiff_ifd_list_t *l, uint16_t tag, const uint8_t *ptr, size_t len) {
    if (!ptr || len == 0u || l->count >= 24u) return;
    tiff_tag_item_t *it = &l->items[l->count++];
    memset(it, 0, sizeof(*it));
    it->tag = tag;
    it->typ = 7u;
    it->count = (uint32_t)len;
    if (len <= 4u) {
        memcpy(it->inline_val, ptr, len);
    } else {
        it->ext_ptr = ptr;
        it->ext_len = len;
    }
}

static int serialize_ifd(const tiff_ifd_list_t *l, uint8_t *tiff, size_t tiff_cap,
                         size_t *cursor, uint32_t next_ifd_off,
                         size_t *out_next_ifd_field_pos,
                         size_t *out_exif_ptr_pos,
                         size_t *out_thumb_off_pos,
                         size_t *out_thumb_len_pos) {
    /* Align to 2-byte boundary */
    if (*cursor & 1u) {
        if (*cursor >= tiff_cap) return -1;
        tiff[(*cursor)++] = 0u;
    }
    size_t hdr_bytes = 2u + (size_t)l->count * 12u + 4u;
    if (*cursor + hdr_bytes > tiff_cap) return -1;

    wr16_le(tiff + *cursor, (uint16_t)l->count);
    size_t entry_pos = *cursor + 2u;
    size_t next_pos = entry_pos + (size_t)l->count * 12u;
    wr32_le(tiff + next_pos, next_ifd_off);
    if (out_next_ifd_field_pos) *out_next_ifd_field_pos = next_pos;

    size_t data_pos = next_pos + 4u;

    for (uint32_t i = 0; i < l->count; ++i) {
        const tiff_tag_item_t *it = &l->items[i];
        uint8_t *e = tiff + entry_pos + (size_t)i * 12u;
        wr16_le(e, it->tag);
        wr16_le(e + 2u, it->typ);
        wr32_le(e + 4u, it->count);
        if (it->ext_ptr) {
            if (data_pos & 1u) {
                if (data_pos >= tiff_cap) return -1;
                tiff[data_pos++] = 0u;
            }
            if (data_pos + it->ext_len > tiff_cap) return -1;
            wr32_le(e + 8u, (uint32_t)data_pos);
            memcpy(tiff + data_pos, it->ext_ptr, it->ext_len);
            data_pos += it->ext_len;
        } else {
            memcpy(e + 8u, it->inline_val, 4u);
            if (it->is_offset_patch == 1 && out_exif_ptr_pos) {
                *out_exif_ptr_pos = entry_pos + (size_t)i * 12u + 8u;
            } else if (it->is_offset_patch == 2 && out_thumb_off_pos) {
                *out_thumb_off_pos = entry_pos + (size_t)i * 12u + 8u;
            } else if (it->is_offset_patch == 3 && out_thumb_len_pos) {
                *out_thumb_len_pos = entry_pos + (size_t)i * 12u + 8u;
            }
        }
    }

    *cursor = data_pos;
    return 0;
}

int me_dbl_exif_build_app1(const me_dbl_exif_info_t *src,
                           uint16_t out_w, uint16_t out_h,
                           uint8_t *buf, size_t buf_cap,
                           size_t *out_app1_len,
                           size_t *out_thumb_len_field_off,
                           size_t *out_thumb_data_off,
                           size_t *out_thumb_max_bytes) {
    if (!buf || buf_cap < ME_DBL_EXIF_THUMB_RESERVE + 2048u) return ME_DBL_ERR_NOMEM;

    me_dbl_exif_info_t fallback;
    if (!src) {
        me_dbl_exif_init(&fallback);
        src = &fallback;
    }

    /* Fixed 8-byte rational storage buffers */
    uint8_t r_xres[8], r_yres[8], r_exp[8], r_fnum[8], r_bias[8], r_fl[8];
    uint8_t r_t72[8];
    wr32_le(r_xres, src->x_res.present ? src->x_res.num : 350u);
    wr32_le(r_xres + 4u, src->x_res.present ? src->x_res.den : 1u);
    wr32_le(r_yres, src->y_res.present ? src->y_res.num : 350u);
    wr32_le(r_yres + 4u, src->y_res.present ? src->y_res.den : 1u);
    wr32_le(r_exp, src->exposure_time.num);
    wr32_le(r_exp + 4u, src->exposure_time.den ? src->exposure_time.den : 1u);
    wr32_le(r_fnum, src->fnumber.num);
    wr32_le(r_fnum + 4u, src->fnumber.den ? src->fnumber.den : 1u);
    wr32_le(r_bias, (uint32_t)src->exp_bias.num);
    wr32_le(r_bias + 4u, (uint32_t)(src->exp_bias.den ? src->exp_bias.den : 1));
    wr32_le(r_fl, src->focal_length.num);
    wr32_le(r_fl + 4u, src->focal_length.den ? src->focal_length.den : 1u);
    wr32_le(r_t72, 72u);
    wr32_le(r_t72 + 4u, 1u);

    uint8_t orient = (src->orientation >= 1u && src->orientation <= 8u) ? src->orientation : 1u;

    /* Build IFD0 in strictly ascending tag order */
    tiff_ifd_list_t ifd0;
    memset(&ifd0, 0, sizeof(ifd0));
    if (src->image_description[0]) ifd_add_ascii(&ifd0, 0x010Eu, src->image_description);
    if (src->make[0])     ifd_add_ascii(&ifd0, 0x010Fu, src->make);
    if (src->model[0])    ifd_add_ascii(&ifd0, 0x0110u, src->model);
    ifd_add_short(&ifd0, 0x0112u, orient);
    ifd_add_rat_buf(&ifd0, 0x011Au, 5u, r_xres);
    ifd_add_rat_buf(&ifd0, 0x011Bu, 5u, r_yres);
    ifd_add_short(&ifd0, 0x0128u, src->has_res_unit ? src->res_unit : 2u);
    ifd_add_ascii(&ifd0, 0x0131u, src->software[0] ? src->software : "ILCE-7M4 ME-DBL");
    if (src->datetime[0]) ifd_add_ascii(&ifd0, 0x0132u, src->datetime);
    if (src->artist[0])   ifd_add_ascii(&ifd0, 0x013Bu, src->artist);
    ifd_add_short(&ifd0, 0x0213u, src->has_ycbcr_pos ? src->ycbcr_pos : 2u);
    if (src->copyright[0]) ifd_add_ascii(&ifd0, 0x8298u, src->copyright);
    ifd_add_long(&ifd0, 0x8769u, 0u, 1); /* patched to ExifIFD offset */

    /* UserComment (0x9286): 8-byte "ASCII\0\0\0" encoding header + ASCII payload */
    uint8_t ucomment_buf[8u + sizeof(src->user_comment)];
    size_t ucomment_len = 0u;
    if (src->user_comment[0]) {
        memcpy(ucomment_buf, "ASCII\0\0\0", 8u);
        size_t slen = strlen(src->user_comment);
        if (slen >= sizeof(src->user_comment)) slen = sizeof(src->user_comment) - 1u;
        memcpy(ucomment_buf + 8u, src->user_comment, slen);
        ucomment_len = 8u + slen;
    }

    /* Build ExifIFD in strictly ascending tag order */
    tiff_ifd_list_t exif_ifd;
    memset(&exif_ifd, 0, sizeof(exif_ifd));
    if (src->exposure_time.present) ifd_add_rat_buf(&exif_ifd, 0x829Au, 5u, r_exp);
    if (src->fnumber.present)       ifd_add_rat_buf(&exif_ifd, 0x829Du, 5u, r_fnum);
    if (src->has_exposure_prog)     ifd_add_short(&exif_ifd, 0x8822u, src->exposure_prog);
    if (src->has_iso)               ifd_add_short(&exif_ifd, 0x8827u, src->iso);
    ifd_add_undef4(&exif_ifd, 0x9000u, "0232");
    if (src->dt_original[0])        ifd_add_ascii(&exif_ifd, 0x9003u, src->dt_original);
    if (src->dt_digitized[0])       ifd_add_ascii(&exif_ifd, 0x9004u, src->dt_digitized);
    if (src->exp_bias.present)      ifd_add_rat_buf(&exif_ifd, 0x9204u, 10u, r_bias);
    if (src->has_metering_mode)     ifd_add_short(&exif_ifd, 0x9207u, src->metering_mode);
    if (src->focal_length.present)  ifd_add_rat_buf(&exif_ifd, 0x920Au, 5u, r_fl);
    if (ucomment_len > 0u)          ifd_add_undef_buf(&exif_ifd, 0x9286u, ucomment_buf, ucomment_len);
    ifd_add_short(&exif_ifd, 0xA001u, src->has_color_space ? src->color_space : 1u);
    ifd_add_long(&exif_ifd, 0xA002u, (uint32_t)out_w, 0);
    ifd_add_long(&exif_ifd, 0xA003u, (uint32_t)out_h, 0);
    if (src->has_white_balance)     ifd_add_short(&exif_ifd, 0xA403u, src->white_balance);
    if (src->has_focal_35mm)        ifd_add_short(&exif_ifd, 0xA405u, src->focal_35mm);
    if (src->lens_model[0])         ifd_add_ascii(&exif_ifd, 0xA434u, src->lens_model);

    /* Build IFD1 (Thumbnail) in strictly ascending tag order */
    tiff_ifd_list_t ifd1;
    memset(&ifd1, 0, sizeof(ifd1));
    ifd_add_short(&ifd1, 0x0103u, 6u);      /* Compression = JPEG */
    ifd_add_short(&ifd1, 0x0112u, orient);  /* Orientation matches main */
    ifd_add_rat_buf(&ifd1, 0x011Au, 5u, r_t72);
    ifd_add_rat_buf(&ifd1, 0x011Bu, 5u, r_t72);
    ifd_add_short(&ifd1, 0x0128u, 2u);      /* Inches */
    ifd_add_long(&ifd1, 0x0201u, 0u, 2);    /* JPEGInterchangeFormat -> thumb_tiff_off */
    ifd_add_long(&ifd1, 0x0202u, 0u, 3);    /* JPEGInterchangeFormatLength -> patched post-blend */

    /* APP1 prefix: FF E1 <len_be16> "Exif\0\0" (10 bytes before TIFF base) */
    const size_t tiff_prefix = 10u;
    uint8_t *tiff = buf + tiff_prefix;
    size_t tiff_cap = buf_cap - tiff_prefix;
    if (tiff_cap > 65525u) tiff_cap = 65525u;

    /* TIFF Header: II*\0 + offset 8 */
    tiff[0] = 'I'; tiff[1] = 'I';
    wr16_le(tiff + 2u, 42u);
    wr32_le(tiff + 4u, 8u);

    size_t cursor = 8u;
    size_t ifd0_next_pos = 0, exif_ptr_pos = 0;
    size_t thumb_off_pos = 0, thumb_len_pos = 0;

    if (serialize_ifd(&ifd0, tiff, tiff_cap, &cursor, 0u,
                      &ifd0_next_pos, &exif_ptr_pos, NULL, NULL) != 0) {
        return ME_DBL_ERR_NOMEM;
    }

    /* ExifIFD */
    if (cursor & 1u) tiff[cursor++] = 0u;
    wr32_le(tiff + exif_ptr_pos, (uint32_t)cursor);
    if (serialize_ifd(&exif_ifd, tiff, tiff_cap, &cursor, 0u,
                      NULL, NULL, NULL, NULL) != 0) {
        return ME_DBL_ERR_NOMEM;
    }

    /* IFD1 */
    if (cursor & 1u) tiff[cursor++] = 0u;
    wr32_le(tiff + ifd0_next_pos, (uint32_t)cursor);
    if (serialize_ifd(&ifd1, tiff, tiff_cap, &cursor, 0u,
                      NULL, NULL, &thumb_off_pos, &thumb_len_pos) != 0) {
        return ME_DBL_ERR_NOMEM;
    }

    /* Reserved thumbnail slot (aligned to 4 bytes) */
    while (cursor & 3u) tiff[cursor++] = 0u;
    if (cursor + ME_DBL_EXIF_THUMB_RESERVE > tiff_cap) return ME_DBL_ERR_NOMEM;

    size_t thumb_tiff_off = cursor;
    wr32_le(tiff + thumb_off_pos, (uint32_t)thumb_tiff_off);
    memset(tiff + thumb_tiff_off, 0, ME_DBL_EXIF_THUMB_RESERVE);
    cursor += ME_DBL_EXIF_THUMB_RESERVE;

    /* Fill APP1 marker header */
    size_t seg_payload_len = 6u + cursor; /* "Exif\0\0" + tiff */
    size_t marker_len_val = 2u + seg_payload_len;
    if (marker_len_val > 0xFFFFu) return ME_DBL_ERR_NOMEM;

    buf[0] = 0xFFu;
    buf[1] = 0xE1u;
    wr16_be(buf + 2u, (uint16_t)marker_len_val);
    memcpy(buf + 4u, "Exif\0\0", 6u);

    if (out_app1_len) *out_app1_len = 4u + seg_payload_len;
    if (out_thumb_len_field_off) *out_thumb_len_field_off = tiff_prefix + thumb_len_pos;
    if (out_thumb_data_off) *out_thumb_data_off = tiff_prefix + thumb_tiff_off;
    if (out_thumb_max_bytes) *out_thumb_max_bytes = ME_DBL_EXIF_THUMB_RESERVE;
    return ME_DBL_OK;
}
