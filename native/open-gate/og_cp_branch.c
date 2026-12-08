/*
 * Pure firmware-branch runtime for Sony A7M4 CP (CPAPP-B.BIN, Cortex-A9 Thumb-2), v6.97.
 *
 * Layered cleanly on top of CP.R356.bin with ZERO touches to ARM reset stack (0x108000..0x10a000)
 * and ZERO touches to CP .data (0x00f32000..0x01046000):
 *   - Code + sensor/lcdfill/stored tables + compact 3-delta SGC tables placed in boot-mapped,
 *     CRC32-verified RX cave 0x0010a000..0x0010d000 (extended r320_boot_check 0x10a000, 0x6000 B).
 *   - Cold-boot permanent-RX gates + compact u16 dispatch table placed in 0x00ba33e0..0x00ba35f0
 *     (true .rodata AP=7 XN=0 dead zero padding).
 *   - Writable state & shadow buffers placed strictly inside R356's boot-zeroed RW pool:
 *       * 0x00114200..0x00115978: 2 x 3000 B materialized SGC L/R shadow buffers
 *       * 0x00115f00..0x00116200: og_cp_state + 2 x 348 B shadow CP_DRIVE_RECORD buffers
 *     (leaving 0x00114000..0x001141ff and 0x00116200..0x00116fe0 untouched for R356!).
 *   - ZERO mutations to stock ROM tables or stock RAM q->records.
 *   - Strict isolation:
 *       * R356 FF active (*(u32*)0x00116ae0 != 0) forces og_cp_base_mode() == 0.
 *       * Non-Movie shoot mode (*(u32*)(0x011cf8b8 + 0x11a4) != 3) forces og_cp_movie_mode() == 0.
 *       * Split-rule 0x430da2 override is restricted to 4K size classes (r5 == 2 || r5 == 3)
 *         so HD park (size=5) is never touched.
 */
#include <stdint.h>

#define OG_CP_MAGIC        0x5043474fu /* 'OGCP' little-endian */
#define OG_CP_OP_SET_MODE  1u
#define OG_CP_OP_GET_STATE 2u
#define OG_CP_STATUS_OK    0xf000u
#define OG_CP_STATUS_ERR   0xf001u

#define OG_MODE_OFF        0u
#define OG_MODE_4K_32      1u
#define OG_MODE_57K_32     2u

#define R356_FF_FLAG_ADDR  0x00116ae0u
#define CP_SHOOT_MODE_ADDR (0x011cf8b8u + 0x11a4u)
#define CP_SHOOT_MOVIE     3u

/* RW allocations inside boot-zeroed 0x00114000..0x00116fe0 (zero R356 overlap) */
#define OG_SGC_SHADOW_L    0x00114200u /* 3000 B -> 0x114db8 */
#define OG_SGC_SHADOW_R    0x00114dc0u /* 3000 B -> 0x115978 */
#define OG_S4_SHADOW_ADDR  0x00115980u /*  384 B -> 0x115b00 (materialized S4 table) */
#define OG_DREC_CACHE_ADDR 0x00115be0u /*    8 B -> 0x115be8 (2-slot materialize-once cache) */
#define OG_STATE_ADDR      0x00115f00u /*   32 B -> 0x115f20 */
#define OG_LUT_CACHE_ADDR  0x00115f20u /*   32 B -> 0x115f40 (2-slot 3D-grid SRAM upload dedup) */
#define OG_SHADOW_NTSC_ADR 0x00115f40u /*  348 B -> 0x11609c */
#define OG_SHADOW_PAL_ADR  0x001160a0u /*  348 B -> 0x1161fc */

#define SGC_BLOB_BYTES     3000u
#define DRIVE_MODE_PAL     0x0880u
#define DRIVE_MODE_NTSC    0x08c0u
#define DRIVE_RECORD_BYTES 348u
#define STORED_DELTA_LEN   26u

typedef struct {
    uint32_t magic;
    uint32_t mode;
    uint32_t family;
    uint32_t seq;
    uint32_t set_count;
    uint32_t get_count;
    uint32_t flags;
    uint32_t reserved;
} og_cp_state_t;

typedef struct {
    uint32_t vtable;       /* +0x00 */
    uint32_t count;        /* +0x04 */
    uint32_t mode_list;    /* +0x08 */
    uint32_t field_0c;     /* +0x0c */
    uint32_t records;      /* +0x10 */
    uint32_t s2_tbl;       /* +0x14 (stock 0xc983a8) */
    uint32_t field_18;     /* +0x18 */
    uint32_t field_1c;     /* +0x1c */
    uint32_t s7_tbl;       /* +0x20 (stock 0xd96394) */
    uint32_t field_24;     /* +0x24 */
    uint32_t field_28;     /* +0x28 */
    uint32_t field_2c;     /* +0x2c */
    uint32_t field_30;     /* +0x30 */
    uint32_t s5_tbl;       /* +0x34 (stock 0xd95aac) */
    uint32_t s10_tbl;      /* +0x38 (stock 0xd95f20) */
    uint32_t field_3c;     /* +0x3c */
    uint32_t field_40;     /* +0x40 */
    uint32_t s9_tbl;       /* +0x44 (stock 0xd96538) */
} cp_drive_q_t;

/* Stock CP ROM addresses & IPC helpers */
typedef uint32_t (*cp_ipc_chan_fn)(const void *req);
typedef void (*cp_ipc_reply_fn)(const void *rep, uint32_t len, uint32_t chan);
extern void og_stock_348ea4(const void *q, uint32_t a1, uint32_t a2, uint32_t idx, void *out_rec, uint32_t a5);

/* Generated compact tables placed in CRC-verified RX 0x0010a000..0x0010d000 */
extern const uint8_t og_sgc_delta_4k[];
extern const uint8_t og_sgc_delta_57k_l[];
extern const uint8_t og_sgc_delta_57k_r[];

extern const uint8_t og_s2_tbl[];
extern const uint8_t og_s5_tbl[];
extern const uint8_t og_s10_tbl[];
extern const uint8_t og_s7_tbl[];
extern const uint8_t og_s9_tbl[];
extern const uint8_t og_lcdfill_tbl0[];
extern const uint8_t og_lcdfill_tbl1[];
extern const uint8_t og_lcdfill_tbl2[];

extern const uint16_t og_stored_offsets[STORED_DELTA_LEN];
extern const uint8_t  og_stored_ntsc_new[STORED_DELTA_LEN];
extern const uint8_t  og_stored_pal_new[STORED_DELTA_LEN];

static inline volatile og_cp_state_t *og_state(void)
{
    return (volatile og_cp_state_t *)OG_STATE_ADDR;
}

static inline uint32_t rd32_addr(uint32_t addr)
{
    return *(const volatile uint32_t *)addr;
}

static inline uint32_t rd32_le_unaligned(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static inline void wr32_le_unaligned(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xffu);
    p[1] = (uint8_t)((v >> 8) & 0xffu);
    p[2] = (uint8_t)((v >> 16) & 0xffu);
    p[3] = (uint8_t)((v >> 24) & 0xffu);
}

/* Base gate: OG active and R356 FF NOT active. */
uint32_t og_cp_base_mode(void)
{
    volatile og_cp_state_t *st = og_state();
    if (st->magic != OG_CP_MAGIC)
        return OG_MODE_OFF;
    uint32_t m = st->mode;
    if (m == OG_MODE_OFF || m > OG_MODE_57K_32)
        return OG_MODE_OFF;
    if (rd32_addr(R356_FF_FLAG_ADDR) != 0u)
        return OG_MODE_OFF;
    return m;
}

/* Movie-only gate (#9 refinement): additionally requires CP Movie shoot mode (== 3). */
uint32_t og_cp_movie_mode(void)
{
    uint32_t m = og_cp_base_mode();
    if (m == OG_MODE_OFF)
        return OG_MODE_OFF;
    if (rd32_addr(CP_SHOOT_MODE_ADDR) != CP_SHOOT_MOVIE)
        return OG_MODE_OFF;
    return m;
}

/* Check whether a CMD 0x4000 request carries the private 'OGCP' sentinel. */
uint32_t og_cp_is_ogcp_req(const uint8_t *req)
{
    if (!req)
        return 0u;
    if (req[8] != 0xfeu || req[9] != 0x4fu || req[10] != 0x47u)
        return 0u;
    if (rd32_le_unaligned(req + 16) != OG_CP_MAGIC)
        return 0u;
    return 1u;
}

/* Handle private CMD 0x4000 'OGCP' RPC (op=1 SET_MODE, op=2 GET_STATE). */
uint32_t og_cp_handle_cmd4000(const uint8_t *req)
{
    volatile og_cp_state_t *st = og_state();
    uint8_t op = req[11];
    uint8_t req_mode = req[12];
    uint8_t req_family = req[13];
    uint16_t req_flags = (uint16_t)req[14] | ((uint16_t)req[15] << 8);
    uint32_t status = OG_CP_STATUS_ERR;

    if (op == OG_CP_OP_SET_MODE) {
        if (req_mode <= OG_MODE_57K_32 && req_family <= 1u) {
            st->magic = OG_CP_MAGIC;
            st->mode = req_mode;
            st->family = req_family;
            st->flags = req_flags;
            volatile uint32_t *dc = (volatile uint32_t *)OG_DREC_CACHE_ADDR;
            dc[0] = 0u;
            dc[1] = 0u;
            st->seq = st->seq + 1u;
            st->set_count = st->set_count + 1u;
            status = OG_CP_STATUS_OK;
        }
    } else if (op == OG_CP_OP_GET_STATE) {
        st->get_count = st->get_count + 1u;
        status = OG_CP_STATUS_OK;
    }

    uint32_t active = (st->magic == OG_CP_MAGIC && st->mode <= OG_MODE_57K_32) ? st->mode : OG_MODE_OFF;
    uint32_t seq_lo = st->seq & 0xffu;
    uint32_t rep_word = (status & 0xffffu) | ((active & 0xffu) << 16) | (seq_lo << 24);

    uint8_t rep[12];
    rep[0] = 1u;
    rep[1] = 0u;
    rep[2] = req[2];
    rep[3] = req[3];
    rep[4] = req[4];
    rep[5] = req[5];
    rep[6] = req[6];
    rep[7] = req[7];
    wr32_le_unaligned(rep + 8, rep_word);

    cp_ipc_chan_fn get_chan = (cp_ipc_chan_fn)0x00acc4d9u;
    cp_ipc_reply_fn send_rep = (cp_ipc_reply_fn)0x007d4da3u;
    uint32_t chan = get_chan(req);
    send_rep(rep, 12u, chan);
    return 0u;
}

/* SGC table selector: slot 0=880L, 1=880R, 2=8c0L, 3=8c0R.
 * Materializes the 3000 B OG SGC blob into boot-zeroed RW shadow buffer (L @ 0x114200, R @ 0x114dc0)
 * by copying stock ROM SGC and applying the compact run-length delta stream (100% STR-safe).
 */
uint32_t og_cp_select_sgc(uint32_t slot, uint32_t stock_ptr)
{
    uint32_t m = og_cp_base_mode();
    if (m == OG_MODE_OFF)
        return stock_ptr;

    const uint8_t *delta = 0;
    if (m == OG_MODE_4K_32) {
        delta = og_sgc_delta_4k;
    } else if (m == OG_MODE_57K_32) {
        delta = (slot & 1u) ? og_sgc_delta_57k_r : og_sgc_delta_57k_l;
    } else {
        return stock_ptr;
    }

    uint32_t dst_addr = (slot & 1u) ? OG_SGC_SHADOW_R : OG_SGC_SHADOW_L;
    uint32_t *dst32 = (uint32_t *)(uintptr_t)dst_addr;
    const uint32_t *src32 = (const uint32_t *)(uintptr_t)stock_ptr;
    for (uint32_t i = 0u; i < (SGC_BLOB_BYTES >> 2); i++)
        dst32[i] = src32[i];

    uint8_t *dst = (uint8_t *)(uintptr_t)dst_addr;
    const uint8_t *p = delta;
    for (;;) {
        uint32_t off = (uint32_t)p[0] | ((uint32_t)p[1] << 8);
        if (off == 0xffffu)
            break;
        uint32_t len = (uint32_t)p[2];
        p += 3;
        for (uint32_t i = 0u; i < len; i++) {
            if (off + i < SGC_BLOB_BYTES)
                dst[off + i] = p[i];
        }
        p += len;
    }
    return dst_addr;
}

/* S0 regmat lookup (0xfb401c + idx*4): idx 9 (PAL 0x880) or 10 (NTSC 0x8c0) -> 5 when OG active. */
uint32_t og_cp_s0_lookup(uint32_t idx)
{
    if (og_cp_base_mode() != OG_MODE_OFF && (idx == 9u || idx == 10u))
        return 5u;
    return rd32_addr(0x00fb401cu + (idx << 2));
}

/* S4 table selector (0xc3dc4c -> boot-zeroed RW shadow 0x115980 with +0x3a/+0x46 zeroed when OG active). */
uint32_t og_cp_select_s4(uint32_t stock_ptr)
{
    if (stock_ptr == 0x00c3dc4cu && og_cp_base_mode() != OG_MODE_OFF) {
        uint32_t *dst32 = (uint32_t *)OG_S4_SHADOW_ADDR;
        const uint32_t *src32 = (const uint32_t *)0x00c3dc4cu;
        for (uint32_t i = 0u; i < 96u; i++)
            dst32[i] = src32[i];
        *(volatile uint16_t *)(OG_S4_SHADOW_ADDR + 0x3au) = 0u;
        *(volatile uint16_t *)(OG_S4_SHADOW_ADDR + 0x46u) = 0u;
        return OG_S4_SHADOW_ADDR;
    }
    return stock_ptr;
}

/* AF/Tracking LCD rect table selector (gated on Movie mode + FF==0 + OG active). */
uint32_t og_cp_select_lcdfill(uint32_t which, uint32_t stock_ptr)
{
    if (og_cp_movie_mode() == OG_MODE_OFF)
        return stock_ptr;
    if (which == 0u) return (uint32_t)(uintptr_t)og_lcdfill_tbl0;
    if (which == 1u) return (uint32_t)(uintptr_t)og_lcdfill_tbl1;
    if (which == 2u) return (uint32_t)(uintptr_t)og_lcdfill_tbl2;
    return stock_ptr;
}

/* Size-class 3 split rule override (0x430da2): ONLY for 5.7K OG in Movie mode on 4K size classes (2, 3). */
uint32_t og_cp_split_override(uint32_t size_class)
{
    if (og_cp_movie_mode() == OG_MODE_57K_32 && (size_class == 2u || size_class == 3u))
        return 3u;
    return *(const volatile uint8_t *)0x0143c9b8u;
}

/* Size-class 3 output memid (0x431888): 0x43f for 5.7K OG in Movie mode, else stock [r0 + 0x8c]. */
uint32_t og_cp_memid_sc3(uint32_t base_ptr)
{
    if (og_cp_movie_mode() == OG_MODE_57K_32)
        return 0x043fu;
    return rd32_addr(base_ptr + 0x8cu);
}

/* Size-class 3 output WH (0x4456b4): 3840x2560 (4K OG), 5760x3840 (5.7K OG), else stock [r0 + 0x88]. */
uint32_t og_cp_outwh_sc3(uint32_t base_ptr)
{
    uint32_t m = og_cp_movie_mode();
    if (m == OG_MODE_4K_32)
        return 0x0a000f00u;
    if (m == OG_MODE_57K_32)
        return 0x0f001680u;
    return rd32_addr(base_ptr + 0x88u);
}

/* Shadow CP_DRIVE_RECORD getter (0x89b002 & 0x89b01a): NEVER mutates stock q->records!
 * Materialize-once into dedicated NTSC/PAL shadow buffers tracked by OG_DREC_CACHE_ADDR (0x115be0):
 * subsequent calls return dst directly with ZERO overwrites, preventing concurrent task/VD-ISR
 * torn reads and preserving caller-written dynamic fields (e.g. [r6+0x10c] written by 0x89b5bc). */
uint32_t og_cp_drec_get(const cp_drive_q_t *q, uint32_t idx, uint32_t flag, uint32_t fallback)
{
    if (flag != 0u || !q || idx >= q->count)
        return fallback;
    uint32_t stock_rec_addr = q->records + idx * DRIVE_RECORD_BYTES;
    if (og_cp_base_mode() == OG_MODE_OFF)
        return stock_rec_addr;

    const uint32_t *modes = (const uint32_t *)(uintptr_t)q->mode_list;
    if (!modes)
        return stock_rec_addr;
    uint32_t dmode = modes[idx];
    uint32_t slot = 0u;
    uint8_t *dst = 0;
    const uint8_t *delta = 0;
    if (dmode == DRIVE_MODE_NTSC) {
        slot = 0u;
        dst = (uint8_t *)OG_SHADOW_NTSC_ADR;
        delta = og_stored_ntsc_new;
    } else if (dmode == DRIVE_MODE_PAL) {
        slot = 1u;
        dst = (uint8_t *)OG_SHADOW_PAL_ADR;
        delta = og_stored_pal_new;
    } else {
        return stock_rec_addr;
    }

    volatile uint32_t *dc = (volatile uint32_t *)OG_DREC_CACHE_ADDR;
    if (dc[slot] != stock_rec_addr) {
        const uint8_t *src = (const uint8_t *)(uintptr_t)stock_rec_addr;
        for (uint32_t i = 0u; i < DRIVE_RECORD_BYTES; i++)
            dst[i] = src[i];
        for (uint32_t i = 0u; i < STORED_DELTA_LEN; i++)
            dst[og_stored_offsets[i]] = delta[i];
        dc[slot] = stock_rec_addr;
    }
    return (uint32_t)(uintptr_t)dst;
}

/* Runtime CP_DRIVE_RECORD builder hook (0x348ea4): uses stack q_copy with OG ROM pointers! */
void og_cp_drec_build(const cp_drive_q_t *q, uint32_t a1, uint32_t a2, uint32_t idx,
                      uint8_t *out_rec, uint32_t a5)
{
    volatile uint32_t *dc = (volatile uint32_t *)OG_DREC_CACHE_ADDR;
    dc[0] = 0u;
    dc[1] = 0u;
    if (!q || og_cp_base_mode() == OG_MODE_OFF || idx >= q->count || !q->mode_list) {
        og_stock_348ea4(q, a1, a2, idx, out_rec, a5);
        return;
    }
    const uint32_t *modes = (const uint32_t *)(uintptr_t)q->mode_list;
    uint32_t dmode = modes[idx];
    if (dmode != DRIVE_MODE_NTSC && dmode != DRIVE_MODE_PAL) {
        og_stock_348ea4(q, a1, a2, idx, out_rec, a5);
        return;
    }

    cp_drive_q_t q_copy = *q;
    if (q_copy.s2_tbl == 0x00c983a8u)  q_copy.s2_tbl  = (uint32_t)(uintptr_t)og_s2_tbl;
    if (q_copy.s7_tbl == 0x00d96394u)  q_copy.s7_tbl  = (uint32_t)(uintptr_t)og_s7_tbl;
    if (q_copy.s5_tbl == 0x00d95aacu)  q_copy.s5_tbl  = (uint32_t)(uintptr_t)og_s5_tbl;
    if (q_copy.s10_tbl == 0x00d95f20u) q_copy.s10_tbl = (uint32_t)(uintptr_t)og_s10_tbl;
    if (q_copy.s9_tbl == 0x00d96538u)  q_copy.s9_tbl  = (uint32_t)(uintptr_t)og_s9_tbl;

    og_stock_348ea4(&q_copy, a1, a2, idx, out_rec, a5);

    /* Ensure vertical-ratio bytes [6..7] (0x1b, 0x20) match stored_record.json. */
    if (out_rec) {
        out_rec[6] = 0x1bu;
        out_rec[7] = 0x20u;
    }
}

/* =========================================================================
 * ISP 405-point 3D-Grid SRAM upload deduplication (fixes 4K 60P Custom LUT white line).
 * Placed inside boot-mapped RX cave .og_cp_rx (0x0010a000..0x0010d000, AP=7 XN=0, CRC32-verified)
 * and gated via permanent-RX .og_cp_gates (0x00ba33e0..0x00ba35f0) so cold boot runs stock
 * 0x6db656 / 0x6db6ea with ZERO touches to 0x10a000..0x10d000 or 0x115f20, and ZERO touches
 * to 0x0011c000..0x0011e000 (which is remapped RW XN=1 at boot!).
 * ========================================================================= */
typedef struct {
    uint32_t mmio;
    uint32_t h1;
    uint32_t h2;
} og_lut_slot_t;

typedef struct {
    uint32_t pre_hw_en;
    uint32_t pre_mmio;
    og_lut_slot_t slot[2];
} og_lut_grid_cache_t;

void og_lut_grid_pre_6db656(uint32_t r0_ctx, uint32_t r1_param)
{
    if (r0_ctx != 0u) {
        uint32_t mmio = rd32_addr(r0_ctx + 4u);
        if (mmio != 0u) {
            volatile og_lut_grid_cache_t *c = (volatile og_lut_grid_cache_t *)OG_LUT_CACHE_ADDR;
            c->pre_hw_en = rd32_addr(mmio + 0xad00u) & 1u;
            c->pre_mmio = mmio;
            if (r1_param != 0u && *(const volatile uint8_t *)(uintptr_t)r1_param == 0u) {
                if (c->slot[0].mmio == mmio) c->slot[0].mmio = 0u;
                if (c->slot[1].mmio == mmio) c->slot[1].mmio = 0u;
            }
        }
    }
    ((void (*)(uint32_t, uint32_t))0x006db657u)(r0_ctx, r1_param);
}

void og_lut_grid_dedup_6db6ea(uint32_t r0_ctx, uint32_t r1_desc)
{
    if (r0_ctx != 0u && r1_desc != 0u) {
        uint32_t mmio = rd32_addr(r0_ctx + 4u);
        const uint32_t *packed = (const uint32_t *)(uintptr_t)rd32_addr(r1_desc + 4u);
        if (mmio != 0u && packed != 0) {
            uint32_t h1 = 0x811c9dc5u;
            uint32_t h2 = 0x9e3779b9u;
            for (uint32_t i = 0u; i < 405u; i++) {
                uint32_t w = packed[i];
                h1 = (h1 ^ w) * 0x01000193u;
                h2 = ((h2 << 5) | (h2 >> 27)) ^ (w * 0x85ebca6bu);
            }
            volatile og_lut_grid_cache_t *c = (volatile og_lut_grid_cache_t *)OG_LUT_CACHE_ADDR;
            uint32_t idx = (c->slot[0].mmio == mmio) ? 0u :
                           (c->slot[1].mmio == mmio) ? 1u :
                           (c->slot[0].mmio == 0u)   ? 0u :
                           (c->slot[1].mmio == 0u)   ? 1u : 0u;
            if (c->pre_hw_en == 1u && c->pre_mmio == mmio &&
                c->slot[idx].mmio == mmio &&
                c->slot[idx].h1 == h1 && c->slot[idx].h2 == h2) {
                return;
            }
            ((void (*)(uint32_t, uint32_t))0x006db6ebu)(r0_ctx, r1_desc);
            c->slot[idx].mmio = mmio;
            c->slot[idx].h1 = h1;
            c->slot[idx].h2 = h2;
            return;
        }
    }
    ((void (*)(uint32_t, uint32_t))0x006db6ebu)(r0_ctx, r1_desc);
}
