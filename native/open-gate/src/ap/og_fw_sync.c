/* GPL-3.0. Pure firmware-branch OpenGate synchronization + persistent /setting/open_gate.dat record.
 * Replaces legacy og_mem.c + og_reconcile.c + og_sites.S completely:
 * - libmpr.so: in-process call to codex_mpr_3504_record_v1_1416 via rp_record_api_slot (0x9310008)
 *   with dlsym fallback: OG_MPR_OP_SET_MODE (0x4f01) & OG_MPR_OP_GET_STATE (0x4f02) (~20 ns).
 * - CPAPP-B.BIN: synchronous CMD 0x4000 'OGCP' sentinel RPC via previous_cp_movie_format (0x35ed6e0):
 *   op=1 SET_MODE & op=2 GET_STATE (<1 ms).
 * - av-cam.bin: 100% stateless (width, height) dispatch from libmpr.so — zero AP->AV IPC!
 */
#include "og_fw_sync.h"
#include "ap_common_util.h"
#include "og_config.h"
#include <stddef.h>

#ifndef OG_SETTING_DIR
#define OG_SETTING_DIR "/setting"
#endif

#define OG_RECORD_MAGIC  0x3154474fu /* 'OGT1' little-endian */
#define OG_RECORD_SCHEMA 1u
#define OG_MR_MAGIC      0x31524d4fu /* 'OMR1' little-endian */
#define OG_MR_SCHEMA_V1  1u
#define OG_MR_SCHEMA     2u
#define OG_MR_SCHEMA_V3  3u
#define OG_MR_SLOTS_V1   4u
#define OG_CARRIER_MAGIC 0x3153434fu /* 'OCS1' little-endian */
#define OG_CARRIER_SCHEMA 1u

typedef struct {
    uint32_t magic;
    uint32_t schema;
    uint32_t mode;
    uint32_t check;
} og_record_file;

typedef struct {
    uint32_t magic;
    uint32_t schema;
    og_mr_entry slot[OG_MR_SLOTS_V1];
    uint32_t check;
} og_mr_file_v1;

typedef struct {
    uint32_t magic;
    uint32_t schema;
    og_mr_entry slot[OG_MR_SLOTS];
    uint32_t check;
} og_mr_file;

typedef struct {
    uint32_t magic;
    uint32_t schema;
    og_mr_entry slot[OG_MR_TOTAL_SLOTS];
    uint32_t check;
} og_mr_file_v3;

typedef struct {
    uint32_t magic;
    uint32_t schema;
    og_carrier_slots slots;
    uint32_t check;
} og_carrier_file;

typedef int32_t (*og_mpr_api_fn)(uint32_t op, uintptr_t a1, uintptr_t a2, uintptr_t a3);

extern const volatile uintptr_t rp_record_api_slot;
extern void *dlsym(void *handle, const char *symbol);
extern uintptr_t previous_cp_movie_format(uintptr_t destination, const void *input, uintptr_t input_bytes,
                                          uintptr_t command, void *output, uintptr_t output_bytes);

static const char record_path[] = OG_SETTING_DIR "/open_gate.dat";
static const char temporary_path[] = OG_SETTING_DIR "/open_gate.tmp";
static const char mr_slots_path[] = OG_SETTING_DIR "/og_mr_slots.dat";
static const char mr_slots_tmp_path[] = OG_SETTING_DIR "/og_mr_slots.tmp";
static const char carrier_slots_path[] = OG_SETTING_DIR "/og_carrier_slots.dat";
static const char carrier_slots_tmp_path[] = OG_SETTING_DIR "/og_carrier_slots.tmp";
static const char directory_path[] = OG_SETTING_DIR;

static og_mpr_api_fn cached_mpr_api;
static uint32_t og_mpr_seq;
static uint32_t og_cp_seq;
static uint32_t og_mr_io_lock;
static uint32_t og_carrier_io_lock;

static uint32_t og_mr_checksum_n(const og_mr_entry *slots, unsigned count)
{
    uint32_t h = OG_MR_MAGIC ^ 0x9e3779b9u;
    for (unsigned i = 0u; i < count; i++) {
        uint32_t w = (uint32_t)slots[i].og_mode |
                     ((uint32_t)slots[i].ff_mode << 8) |
                     ((uint32_t)slots[i].valid << 16) |
                     ((uint32_t)slots[i].rsv << 24);
        h = (h * 33u) ^ (w + (i << 24));
    }
    return ~h;
}

static uint32_t og_carrier_checksum(const og_carrier_slots *slots)
{
    uint32_t h = OG_CARRIER_MAGIC ^ 0x9e3779b9u;
    const uint8_t *p = (const uint8_t *)slots;
    for (unsigned i = 0u; i < sizeof(*slots); i++)
        h = (h * 33u) ^ ((uint32_t)p[i] + (i << 16));
    return ~h;
}

static void og_carrier_sanitize_slot(og_carrier_slot *s, int is_legacy_og)
{
    if (s->fps > 4u || s->fps_ntsc > 1u) {
        s->fps_valid = 0u;
        s->fps = 0u;
        s->fps_ntsc = 0u;
    } else if (s->fps_valid) {
        s->fps_valid = 1u;
    }
    s->q_valid &= 7u;
    if (s->q60 == 0u || s->q60 >= 30u) {
        s->q60 = 0u;
        s->q_valid &= ~1u;
    }
    if (s->q25 == 0u || s->q25 >= 30u ||
        (is_legacy_og && s->q25 != 14u && s->q25 != 18u && s->q25 != 22u)) {
        s->q25 = 0u;
        s->q_valid &= ~2u;
    }
    if (s->q24 == 0u || s->q24 >= 30u ||
        (is_legacy_og && s->q24 != 16u && s->q24 != 18u && s->q24 != 22u)) {
        s->q24 = 0u;
        s->q_valid &= ~4u;
    }
    s->rsv = 0u;
}

static void og_carrier_sanitize(og_carrier_slots *slots)
{
    for (unsigned i = 0u; i < OG_S4K_CARRIER_SLOTS; i++)
        og_carrier_sanitize_slot(&slots->s4k[i], (i == 1u || i == 2u) ? 1 : 0);
    for (unsigned i = 0u; i < OG_SHD_CARRIER_SLOTS; i++)
        og_carrier_sanitize_slot(&slots->shd[i], 0);
}

static void og_mr_sanitize_n(og_mr_entry *slots, unsigned count)
{
    for (unsigned i = 0u; i < count; i++) {
        if (slots[i].og_mode >= OG_MODE_COUNT || slots[i].ff_mode > OG_MR_FF_HS4K ||
            (slots[i].og_mode != (uint8_t)OG_OFF && slots[i].ff_mode != OG_MR_FF_NONE)) {
            slots[i].og_mode = (uint8_t)OG_OFF;
            slots[i].ff_mode = OG_MR_FF_NONE;
            slots[i].valid = 0u;
        }
        slots[i].rsv = 0u;
    }
}

static void og_mr_sanitize(og_mr_table *t)
{
    og_mr_sanitize_n(t->slot, OG_MR_SLOTS);
}

static int read_exact_file(const char *path, void *buf, size_t len)
{
    return ap_util_read_exact_file(path, buf, len);
}

static og_status atomic_write_setting_file(const char *tmp_path, const char *dst_path,
                                           const void *buf, size_t len)
{
    return ap_util_write_atomic_file(tmp_path, dst_path, directory_path, buf, len, 0600, 1)
               ? OG_OK : OG_NOT_SAVED;
}

og_mode og_record_load(void)
{
    og_record_file r;
    if (read_exact_file(record_path, &r, sizeof r) &&
        r.magic == OG_RECORD_MAGIC && r.schema == OG_RECORD_SCHEMA &&
        r.mode < OG_MODE_COUNT && r.check == ~r.mode)
        return (og_mode)r.mode;
    return OG_OFF;
}

static volatile uint32_t og_record_io_lock;

og_status og_record_save(og_mode mode)
{
    og_record_file r = { OG_RECORD_MAGIC, OG_RECORD_SCHEMA, (uint32_t)mode, ~(uint32_t)mode };
    while (__atomic_exchange_n(&og_record_io_lock, 1u, __ATOMIC_ACQUIRE)) {}
    og_status s = atomic_write_setting_file(temporary_path, record_path, &r, sizeof r);
    __atomic_store_n(&og_record_io_lock, 0u, __ATOMIC_RELEASE);
    return s;
}

void og_mr_table_load_all(og_mr_table *movie_out, og_mr_sq_table *sq_out)
{
    if (movie_out) {
        for (unsigned i = 0u; i < OG_MR_SLOTS; i++) {
            movie_out->slot[i].og_mode = (uint8_t)OG_OFF;
            movie_out->slot[i].ff_mode = OG_MR_FF_NONE;
            movie_out->slot[i].valid = 0u;
            movie_out->slot[i].rsv = 0u;
        }
    }
    if (sq_out) {
        for (unsigned i = 0u; i < OG_MR_SQ_SLOTS; i++) {
            sq_out->slot[i].og_mode = (uint8_t)OG_OFF;
            sq_out->slot[i].ff_mode = OG_MR_FF_NONE;
            sq_out->slot[i].valid = 0u;
            sq_out->slot[i].rsv = 0u;
        }
    }
    /* v3 (72 B, 15 slots: Movie [0..7] + S&Q Body MR1..3 [8..10] + S&Q Card M1..M4 [11..14]) */
    og_mr_file_v3 f3;
    if (read_exact_file(mr_slots_path, &f3, sizeof f3) &&
        f3.magic == OG_MR_MAGIC && f3.schema == OG_MR_SCHEMA_V3 &&
        f3.check == og_mr_checksum_n(f3.slot, OG_MR_TOTAL_SLOTS)) {
        if (movie_out) {
            for (unsigned i = 0u; i < OG_MR_SLOTS; i++)
                movie_out->slot[i] = f3.slot[i];
            og_mr_sanitize(movie_out);
        }
        if (sq_out) {
            for (unsigned i = 0u; i < OG_MR_SQ_SLOTS; i++)
                sq_out->slot[i] = f3.slot[OG_MR_SLOTS + i];
            og_mr_sanitize_n(sq_out->slot, OG_MR_SQ_SLOTS);
        }
        return;
    }
    /* Backward-compatible v2 (44 B, 8-slot Movie Body 1-3 + Card M1-M4). */
    og_mr_file f;
    if (read_exact_file(mr_slots_path, &f, sizeof f) &&
        f.magic == OG_MR_MAGIC && f.schema == OG_MR_SCHEMA &&
        f.check == og_mr_checksum_n(f.slot, OG_MR_SLOTS)) {
        if (movie_out) {
            for (unsigned i = 0u; i < OG_MR_SLOTS; i++)
                movie_out->slot[i] = f.slot[i];
            og_mr_sanitize(movie_out);
        }
        return;
    }
    /* Backward-compatible v1 (28 B, 4-slot Body 1-3) migration -> v2/v3. */
    og_mr_file_v1 f1;
    if (read_exact_file(mr_slots_path, &f1, sizeof f1) &&
        f1.magic == OG_MR_MAGIC && f1.schema == OG_MR_SCHEMA_V1 &&
        f1.check == og_mr_checksum_n(f1.slot, OG_MR_SLOTS_V1)) {
        if (movie_out) {
            for (unsigned i = 0u; i < OG_MR_SLOTS_V1; i++)
                movie_out->slot[i] = f1.slot[i];
            og_mr_sanitize(movie_out);
        }
        return;
    }
    /* First-boot migration from legacy single-slot /setting/open_gate.dat into slot[0] (Normal Movie M).
     * Leave valid=0 so an existing 7.17 4K60 FF uc4k60.intent is preserved until first explicit save/sync. */
    if (movie_out) {
        movie_out->slot[0].og_mode = (uint8_t)og_record_load();
        og_mr_sanitize(movie_out);
    }
}

void og_mr_table_load(og_mr_table *out)
{
    if (!out) return;
    og_mr_table_load_all(out, 0);
}

og_status og_mr_table_save_all(const og_mr_table *movie_tbl, const og_mr_sq_table *sq_tbl)
{
    if (!movie_tbl) return OG_NOT_SAVED;
    og_mr_file_v3 f3;
    f3.magic = OG_MR_MAGIC;
    f3.schema = OG_MR_SCHEMA_V3;
    for (unsigned i = 0u; i < OG_MR_SLOTS; i++)
        f3.slot[i] = movie_tbl->slot[i];
    for (unsigned i = 0u; i < OG_MR_SQ_SLOTS; i++) {
        if (sq_tbl) {
            f3.slot[OG_MR_SLOTS + i] = sq_tbl->slot[i];
        } else {
            f3.slot[OG_MR_SLOTS + i] = (og_mr_entry){ (uint8_t)OG_OFF, OG_MR_FF_NONE, 0u, 0u };
        }
    }
    og_mr_sanitize_n(f3.slot, OG_MR_TOTAL_SLOTS);
    f3.check = og_mr_checksum_n(f3.slot, OG_MR_TOTAL_SLOTS);

    while (__atomic_exchange_n(&og_mr_io_lock, 1u, __ATOMIC_ACQUIRE)) {}
    og_status res = atomic_write_setting_file(mr_slots_tmp_path, mr_slots_path, &f3, sizeof f3);
    __atomic_store_n(&og_mr_io_lock, 0u, __ATOMIC_RELEASE);
    return res;
}

og_status og_mr_table_save(const og_mr_table *table)
{
    if (!table) return OG_NOT_SAVED;
    og_mr_table clean = *table;
    og_mr_sanitize(&clean);
    og_mr_file f;
    f.magic = OG_MR_MAGIC;
    f.schema = OG_MR_SCHEMA;
    for (unsigned i = 0u; i < OG_MR_SLOTS; i++)
        f.slot[i] = clean.slot[i];
    f.check = og_mr_checksum_n(f.slot, OG_MR_SLOTS);

    while (__atomic_exchange_n(&og_mr_io_lock, 1u, __ATOMIC_ACQUIRE)) {}
    og_status res = atomic_write_setting_file(mr_slots_tmp_path, mr_slots_path, &f, sizeof f);
    __atomic_store_n(&og_mr_io_lock, 0u, __ATOMIC_RELEASE);
    return res;
}

int og_carrier_slots_load(og_carrier_slots *out)
{
    if (!out) return 0;
    uint8_t *p = (uint8_t *)out;
    for (unsigned i = 0u; i < sizeof(*out); i++) p[i] = 0u;
    og_carrier_file f;
    if (read_exact_file(carrier_slots_path, &f, sizeof f) &&
        f.magic == OG_CARRIER_MAGIC && f.schema == OG_CARRIER_SCHEMA &&
        f.check == og_carrier_checksum(&f.slots)) {
        *out = f.slots;
        og_carrier_sanitize(out);
        return 1;
    }
    return 0;
}

og_status og_carrier_slots_save(const og_carrier_slots *slots)
{
    if (!slots) return OG_NOT_SAVED;
    og_carrier_file f;
    f.magic = OG_CARRIER_MAGIC;
    f.schema = OG_CARRIER_SCHEMA;
    f.slots = *slots;
    og_carrier_sanitize(&f.slots);
    f.check = og_carrier_checksum(&f.slots);

    while (__atomic_exchange_n(&og_carrier_io_lock, 1u, __ATOMIC_ACQUIRE)) {}
    og_status res = atomic_write_setting_file(carrier_slots_tmp_path, carrier_slots_path, &f, sizeof f);
    __atomic_store_n(&og_carrier_io_lock, 0u, __ATOMIC_RELEASE);
    return res;
}

static og_mpr_api_fn resolve_mpr_api(void)
{
    uintptr_t p = __atomic_load_n(&rp_record_api_slot, __ATOMIC_ACQUIRE);
    if (p) return (og_mpr_api_fn)p;
    og_mpr_api_fn fn = __atomic_load_n(&cached_mpr_api, __ATOMIC_ACQUIRE);
    if (fn) return fn;
    fn = (og_mpr_api_fn)dlsym(0, "codex_mpr_3504_record_v1_1416");
    if (fn) __atomic_store_n(&cached_mpr_api, fn, __ATOMIC_RELEASE);
    return fn;
}

#define wr16_le ap_util_wr16_le
#define wr32_le ap_util_wr32_le
#define rd32_le ap_util_rd32_le

static inline og_mode og_fw_wire_mode(og_mode mode)
{
    /* 0x0882 5.8K PAL 50p modes (7..8) drive CP via CMD 0x4000 wire tags 0xA9/0xAA
     * while keeping CP 'OGCP' & libmpr.so in stock mode 0. */
    return (mode >= OG_58K_HS_4K) ? OG_OFF : mode;
}

og_status og_fw_mpr_set_mode(og_mode mode, int ntsc)
{
    if ((unsigned)mode >= OG_MODE_COUNT) return OG_FOREIGN;
    og_mpr_api_fn api = resolve_mpr_api();
    if (!api) return OG_NOT_READY;
    uint32_t seq = __atomic_add_fetch(&og_mpr_seq, 1u, __ATOMIC_ACQ_REL);
    int32_t rc = api(OG_MPR_OP_SET_MODE, (uintptr_t)og_fw_wire_mode(mode), (uintptr_t)(ntsc ? 0u : 1u), (uintptr_t)seq);
    return (rc == 1) ? OG_OK : OG_IO;
}

int og_fw_mpr_get_mode(uint32_t *out_mode)
{
    if (!out_mode) return -1;
    og_mpr_api_fn api = resolve_mpr_api();
    if (!api) return -1;
    int32_t rc = api(OG_MPR_OP_GET_STATE, 0u, 0u, 0u);
    if (rc < 0 || (uint32_t)rc >= OG_MODE_COUNT) return -1;
    *out_mode = (uint32_t)rc;
    return 0;
}

og_status og_fw_mpr_set_log_profile(uint32_t mode)
{
    if (mode > 2u) return OG_FOREIGN;
    og_mpr_api_fn api = resolve_mpr_api();
    if (!api) return OG_NOT_READY;
    uint32_t seq = __atomic_add_fetch(&og_mpr_seq, 1u, __ATOMIC_ACQ_REL);
    int32_t rc = api(OG_MPR_OP_SET_LOG_PROFILE, (uintptr_t)mode, 0u, (uintptr_t)seq);
    return (rc == 0) ? OG_OK : OG_IO;
}

static int cp_ogcp_rpc(uint8_t op, uint8_t mode, uint8_t family, uint32_t *out_word)
{
    uint8_t req[20];
    uint8_t rep[12];
    for (unsigned i = 0u; i < 20u; i++) req[i] = 0u;
    for (unsigned i = 0u; i < 12u; i++) rep[i] = 0u;
    uint32_t seq = __atomic_add_fetch(&og_cp_seq, 1u, __ATOMIC_ACQ_REL);
    /* Match stock appFw.so 0x35f8bb8..0x35f8bd4 wire header:
     *   req[0]=5 (AP->CP request), req[1]=0, req[2..3]=0x4000, req[4..7]=0x8000xxxx.
     * CP replies with rep[0]=1, rep[1]=0, rep[2..3]=0x4000, rep[4..7]=req[4..7], rep[8..11]=word. */
    req[0] = 5u;
    req[1] = 0u;
    wr16_le(req + 2, (uint16_t)OG_CP_IPC_CMD);
    wr32_le(req + 4, 0x80000000u | (seq & 0x7fffffffu));
    req[8] = 0xfeu;
    req[9] = 0x4fu;  /* 'O' */
    req[10] = 0x47u; /* 'G' */
    req[11] = op;
    req[12] = mode;
    req[13] = family;
    req[14] = 0u;
    req[15] = 0u;
    wr32_le(req + 16, OG_CP_MAGIC);

    (void)previous_cp_movie_format(OG_CP_IPC_DEST, req, sizeof(req), OG_CP_IPC_CMD, rep, sizeof(rep));
    if (op >= OG_CP_OP_SET_PROXY && (rd32_le(rep) != 0x40000001u || rd32_le(rep + 4) != rd32_le(req + 4)))
        return -1;
    uint32_t w = rd32_le(rep + 8);
    if (out_word) *out_word = w;
    return ((w & 0xffffu) == OG_CP_STATUS_OK) ? 0 : -1;
}

og_status og_fw_cp_set_mode(og_mode mode, int ntsc)
{
    if ((unsigned)mode >= OG_MODE_COUNT) return OG_FOREIGN;
    og_mode wire = og_fw_wire_mode(mode);
    uint32_t rep_w = 0u;
    if (cp_ogcp_rpc(OG_CP_OP_SET_MODE, (uint8_t)wire, (uint8_t)(ntsc ? 0u : 1u), &rep_w) != 0)
        return OG_IO;
    uint32_t active = (rep_w >> 16) & 0xffu;
    return (active == (uint32_t)wire) ? OG_OK : OG_IO;
}

int og_fw_cp_get_mode(uint32_t *out_mode)
{
    if (!out_mode) return -1;
    uint32_t rep_w = 0u;
    if (cp_ogcp_rpc(OG_CP_OP_GET_STATE, 0u, 0u, &rep_w) != 0)
        return -1;
    uint32_t active = (rep_w >> 16) & 0xffu;
    if (active >= OG_MODE_COUNT) return -1;
    *out_mode = active;
    return 0;
}

static og_status cp_ogcp_set_u8(uint8_t op, uint32_t val)
{
    if (val > 2u) return OG_FOREIGN;
    uint32_t rep_w = 0u;
    if (cp_ogcp_rpc(op, (uint8_t)val, 0u, &rep_w) != 0)
        return OG_IO;
    uint32_t accepted = (rep_w >> 16) & 0xffu;
    return (accepted == val) ? OG_OK : OG_IO;
}

og_status og_fw_cp_set_proxy(uint32_t proxy_mode)
{
    return cp_ogcp_set_u8(OG_CP_OP_SET_PROXY, proxy_mode);
}

og_status og_fw_cp_set_log_profile(uint32_t mode)
{
    return cp_ogcp_set_u8(OG_CP_OP_SET_LOG_PROFILE, mode);
}

int og_fw_cp_get_proxy(void)
{
    uint32_t word;
    if (cp_ogcp_rpc(OG_CP_OP_GET_PROXY, 0u, 0u, &word) != 0)
        return -1;
    int frame = (word >> 16) & 0xffu;
    return frame >= 1 && frame <= 3 ? frame - 1 : -1;
}

/* Send one synchronous CP-level HD park CMD 0x4000 (size=5, sysfr=0 NTSC / 1 PAL)
 * via previous_cp_movie_format (0x035ed6e0) without touching AP Backup.bin or MR slots.
 * Matches the menu switch's proven 90-93 ms HD park (events seq 223/264) byte-for-byte so
 * subsequent same-carrier 4K CMD 0x4000 (e.g. PAL MR3 4K OG 25p <-> AUTO XAVC S 4K 25p)
 * executes a full ~106 ms native cross-mode HD -> 4K IMX710 + FE/ISP hardware rebuild. */
og_status og_fw_cp_hd_park(int ntsc)
{
    uint8_t req[20];
    uint8_t rep[12];
    for (unsigned i = 0u; i < 20u; i++) req[i] = 0u;
    for (unsigned i = 0u; i < 12u; i++) rep[i] = 0u;
    uint32_t seq = __atomic_add_fetch(&og_cp_seq, 1u, __ATOMIC_ACQ_REL);
    req[0] = 5u;
    req[1] = 0u;
    wr16_le(req + 2, (uint16_t)OG_CP_IPC_CMD);
    wr32_le(req + 4, 0x80f00000u | (seq & 0x000fffffu));
    req[8] = 5u;              /* CP_SIZE_HD (1080p) */
    req[9] = ntsc ? 0u : 1u;  /* 0=NTSC 60p, 1=PAL 50p */
    (void)previous_cp_movie_format(OG_CP_IPC_DEST, req, sizeof(req), OG_CP_IPC_CMD, rep, sizeof(rep));
    uint32_t rep_w = rd32_le(rep + 8);
    int ok = (rd32_le(rep) == 0x40000001u &&
              rd32_le(rep + 4) == rd32_le(req + 4) &&
              (rep_w & 0xffffu) == OG_CP_STATUS_OK) ? 1 : 0;
    return ok ? OG_OK : OG_IO;
}

og_status og_fw_apply(og_mode mode, og_mode prev_mode, int ntsc)
{
    og_status s = og_fw_mpr_set_mode(mode, ntsc);
    if (s == OG_OK) {
        s = og_fw_cp_set_mode(mode, ntsc);
        if (s != OG_OK) {
            /* Roll libmpr.so back to previous mode so AP/MPR/CP stay strictly consistent. */
            if (og_fw_mpr_set_mode(prev_mode, ntsc) != OG_OK)
                s = OG_UNDO_FAILED;
        }
    }
    return s;
}
