/* GPL-3.0. Guard mpr::PbStart against >4096-wide MP4 clips (e.g. 5.7K OG
 * 5760x3840) whose decoded YUV frame exceeds stock DmmCfg unit 0x498
 * (30.82 MiB) and whose unknown width makes libmpr emit streamProperty=0,
 * deadlocking stock av-cam SFD_TEX_SM[DEC_WAIT_VALID_PI_INFO] + SeqQueueCommon.
 */
#include "event_runtime.h"
#include <stddef.h>
#include <stdint.h>

extern void *dlsym(void *, const char *);
extern int previous_mpr_pb_start(const void *param);
extern int native_sidb_select(uint32_t media_id, uint32_t unique_id, void *rec, int flag);

typedef int (*fsys_open_fn)(const char *path, uint64_t *out_handle, uint32_t flags);
typedef int32_t (*fsys_read_fn)(uint64_t handle, void *buf, uint32_t size);
typedef int (*fsys_seek_fn)(uint64_t handle, int64_t offset, uint32_t whence, uint64_t *out_pos);
typedef int (*fsys_close_fn)(uint64_t handle);
typedef uint32_t (*sidb_set_at_fn)(const void *set_ptr, uint32_t index);
typedef void (*sidb_rec_clear_fn)(void *rec);

enum {
    OG_PB_MAX_SAFE_WIDTH = 4096u,
    OG_PB_ERR_UNSUPPORTED = 2,
    OG_FSYS_O_RDONLY = 1u,
    OG_FSYS_SEEK_SET = 0u,
    OG_FOURCC_FTYP = 0x66747970u,
    OG_FOURCC_MOOV = 0x6d6f6f76u,
    OG_FOURCC_TRAK = 0x7472616bu,
    OG_FOURCC_TKHD = 0x746b6864u,
    OG_SIDB_REC_BYTES = 0x640u,
    OG_SIDB_HAS_MAIN_OFF = 0xc0u,
    OG_SIDB_MAIN_PATH_OFF = 0xc1u,
    OG_SIDB_MAIN_PATH_MAX = 0x106u,
};

static fsys_open_fn g_fsys_open;
static fsys_read_fn g_fsys_read;
static fsys_seek_fn g_fsys_seek;
static fsys_close_fn g_fsys_close;
static sidb_set_at_fn g_sidb_set_at;
static sidb_rec_clear_fn g_sidb_rec_clear;
static uint32_t g_pb_api_state; /* 0=uninit, 1=ready */

static uint32_t be32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static uint64_t be64(const uint8_t *p)
{
    return ((uint64_t)be32(p) << 32) | (uint64_t)be32(p + 4);
}

static int pb_resolve_apis(void)
{
    if (__atomic_load_n(&g_pb_api_state, __ATOMIC_ACQUIRE))
        return g_fsys_open && g_fsys_read && g_fsys_seek && g_fsys_close;
    fsys_open_fn fo = (fsys_open_fn)dlsym(0, "Fsys_Open");
    fsys_read_fn fr = (fsys_read_fn)dlsym(0, "Fsys_Read");
    fsys_seek_fn fs = (fsys_seek_fn)dlsym(0, "Fsys_Seek");
    fsys_close_fn fc = (fsys_close_fn)dlsym(0, "Fsys_Close");
    sidb_set_at_fn sa = (sidb_set_at_fn)dlsym(0, "_ZNK4sidb3set2atEj");
    sidb_rec_clear_fn rc = (sidb_rec_clear_fn)dlsym(0, "_ZN4sidb10recordInfo5clearEv");
    if (fo && fr && fs && fc) {
        g_fsys_open = fo;
        g_fsys_read = fr;
        g_fsys_seek = fs;
        g_fsys_close = fc;
        g_sidb_set_at = sa;
        g_sidb_rec_clear = rc;
        __atomic_store_n(&g_pb_api_state, 1u, __ATOMIC_RELEASE);
        return 1;
    }
    return 0;
}

static int fsys_pread_exact(uint64_t h, uint64_t off, uint8_t *buf, uint32_t len)
{
    if (off > 0x7fffffffffffffffULL) return 0;
    uint64_t cur = 0;
    if (g_fsys_seek(h, (int64_t)off, OG_FSYS_SEEK_SET, &cur) != 0) return 0;
    uint32_t got = 0;
    while (got < len) {
        int32_t n = g_fsys_read(h, buf + got, len - got);
        if (n <= 0) return 0;
        got += (uint32_t)n;
    }
    return 1;
}

static int read_box_hdr(uint64_t h, uint64_t off, uint64_t limit,
                        uint32_t *out_type, uint64_t *out_size, uint32_t *out_hdr_len)
{
    if (limit && off + 8u > limit) return 0;
    uint8_t hdr[16];
    uint32_t want = (!limit || off + 16u <= limit) ? 16u : 8u;
    if (!fsys_pread_exact(h, off, hdr, want)) return 0;
    uint32_t sz32 = be32(hdr);
    uint32_t typ = be32(hdr + 4);
    uint64_t bsz;
    uint32_t hlen;
    if (sz32 == 1u) {
        if (want < 16u) return 0;
        bsz = be64(hdr + 8);
        hlen = 16u;
    } else if (sz32 >= 8u) {
        bsz = (uint64_t)sz32;
        hlen = 8u;
    } else {
        return 0;
    }
    if (bsz < hlen || off + bsz < off) return 0;
    if (limit && off + bsz > limit) return 0;
    *out_type = typ;
    *out_size = bsz;
    *out_hdr_len = hlen;
    return 1;
}

static void scan_trak_tkhd(uint64_t h, uint64_t start, uint64_t end,
                           uint32_t *max_w, uint32_t *max_h)
{
    uint64_t pos = start;
    for (unsigned i = 0; i < 32u && pos + 8u <= end; i++) {
        uint32_t typ = 0, hlen = 0;
        uint64_t bsz = 0;
        if (!read_box_hdr(h, pos, end, &typ, &bsz, &hlen)) break;
        if (typ == OG_FOURCC_TKHD && bsz >= (uint64_t)hlen + 84u) {
            uint8_t tkhd[96];
            uint32_t to_read = (bsz - hlen >= 96u) ? 96u : (uint32_t)(bsz - hlen);
            if (fsys_pread_exact(h, pos + hlen, tkhd, to_read)) {
                uint8_t ver = tkhd[0];
                uint32_t w_off = (ver == 1u) ? 88u : 76u;
                if (to_read >= w_off + 8u) {
                    uint32_t w = be32(tkhd + w_off) >> 16;
                    uint32_t ht = be32(tkhd + w_off + 4u) >> 16;
                    if (w > *max_w) {
                        *max_w = w;
                        *max_h = ht;
                    }
                }
            }
            return;
        }
        pos += bsz;
    }
}

static int probe_mp4_dimensions(const char *path, uint32_t *out_w, uint32_t *out_h)
{
    *out_w = 0;
    *out_h = 0;
    uint64_t h = 0;
    if (g_fsys_open(path, &h, OG_FSYS_O_RDONLY) != 0) return 0;

    uint64_t pos = 0;
    uint32_t max_w = 0, max_h = 0;
    for (unsigned i = 0; i < 64u; i++) {
        uint32_t typ = 0, hlen = 0;
        uint64_t bsz = 0;
        if (!read_box_hdr(h, pos, 0, &typ, &bsz, &hlen)) break;
        if (i == 0 && typ != OG_FOURCC_FTYP) break;
        if (typ == OG_FOURCC_MOOV) {
            uint64_t mpos = pos + hlen;
            uint64_t mend = pos + bsz;
            for (unsigned j = 0; j < 64u && mpos + 8u <= mend; j++) {
                uint32_t ctyp = 0, chlen = 0;
                uint64_t cbsz = 0;
                if (!read_box_hdr(h, mpos, mend, &ctyp, &cbsz, &chlen)) break;
                if (ctyp == OG_FOURCC_TRAK)
                    scan_trak_tkhd(h, mpos + chlen, mpos + cbsz, &max_w, &max_h);
                mpos += cbsz;
            }
            break;
        }
        pos += bsz;
    }
    g_fsys_close(h);
    *out_w = max_w;
    *out_h = max_h;
    return max_w > 0u;
}

int port_mpr_pb_start(const void *param)
{
    if (!param || !pb_resolve_apis())
        return previous_mpr_pb_start(param);

    const uint8_t *p = (const uint8_t *)param;
    const void *set_ptr = *(const void *const *)(p + 0x10);
    uint32_t unique_id = 0;
    if (set_ptr) {
        if (!g_sidb_set_at) return previous_mpr_pb_start(param);
        uint32_t idx = *(const uint32_t *)(p + 0x18);
        unique_id = g_sidb_set_at(set_ptr, idx);
    } else {
        unique_id = *(const uint32_t *)(p + 0x1c);
    }

    if (unique_id != 0u && unique_id != 0xffffffffu) {
        _Alignas(8) uint8_t rec[OG_SIDB_REC_BYTES];
        for (unsigned i = 0; i < sizeof(rec); i++) rec[i] = 0;
        if (g_sidb_rec_clear) g_sidb_rec_clear(rec);
        if (native_sidb_select(0xffffffffu, unique_id, rec, 1) == 0 &&
            rec[OG_SIDB_HAS_MAIN_OFF] != 0u) {
            rec[OG_SIDB_MAIN_PATH_OFF + OG_SIDB_MAIN_PATH_MAX - 1u] = 0;
            const char *path = (const char *)(rec + OG_SIDB_MAIN_PATH_OFF);
            uint32_t w = 0, h = 0;
            if (path[0] && probe_mp4_dimensions(path, &w, &h) && w > OG_PB_MAX_SAFE_WIDTH) {
                og_event ev = {
                    .source = OG_SOURCE_AP,
                    .event = OG_EVENT_PB_GUARD,
                    .result = OG_PB_ERR_UNSUPPORTED,
                    .arg0 = unique_id,
                    .arg1 = ((w & 0xffffu) << 16) | (h & 0xffffu),
                    .flags = OG_EVENT_UNCORRELATED,
                };
                og_event_runtime_emit(&ev);
                return OG_PB_ERR_UNSUPPORTED;
            }
        }
    }
    return previous_mpr_pb_start(param);
}
