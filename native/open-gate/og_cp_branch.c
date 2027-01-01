/*
 * Pure firmware-branch runtime for Sony A7M4 CP (CPAPP-B.BIN, Cortex-A9 Thumb-2).
 *
 * Layered cleanly on top of CP.R356.bin with ZERO touches to ARM reset stack (0x108000..0x10a000)
 * and ZERO touches to CP .data (0x00f32000..0x01046000):
 *   - Code + sensor/lcdfill/stored tables + compact 3-delta SGC tables placed in boot-mapped,
 *     CRC32-verified RX cave 0x0010a000..0x0010d000 (extended r320_boot_check 0x10a000, 0x6000 B).
 *   - Cold-boot permanent-RX gates + compact u16 dispatch table placed in 0x00ba33e0..0x00ba35f0
 *     (true .rodata AP=7 XN=0 dead zero padding).
 *   - Writable state & shadow buffers:
 *       * 0x01566840..0x01567fb8: 2 x 3000 B materialized SGC L/R shadow buffers in native
 *         boot-zeroed CP BSS (cleared by 0x00574CE4 -> 0x01568000; 100% disjoint from R356
 *         N1WO 3-slot pool 0x00114008..0x00116a08 & early L1 @ 0x01568000!).
 *       * 0x00117020..0x00117eff: og_cp_state + shadow CP_DRIVE_RECORD / S4 / LCDFILL buffers
 *         (100% outside R356 N1WO 0x00114008..0x00116fe0 and boot-ready 0x00117f00..0x00117f14!).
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
#define OG_CP_OP_SET_PROXY 3u
#define OG_CP_OP_GET_PROXY 4u
#define OG_CP_STATUS_OK    0xf000u
#define OG_CP_STATUS_ERR   0xf001u

#define OG_MODE_OFF        0u
#define OG_MODE_4K_32      1u
#define OG_MODE_57K_32     2u
#define OG_MODE_35K_HS_OG  3u
#define OG_MODE_35K_S_OG   4u
#define OG_MODE_35K_S_HD   5u
#define OG_MODE_35K_HS_HD  6u
#define OG_MODE_MAX        OG_MODE_35K_HS_HD

#define SENSOR_MODE_5002   0x5002u

#define R356_FF_FLAG_ADDR  0x00116ae0u
#define K60_FULL_FORMAT_DESIRED_ADDR 0x01566004u /* hs58k_pipeline.c .bss.bound[1] */
#define CP_SNAP_B_BASE     0x011cf8b8u
#define CP_SQ_MODE_ADDR    (CP_SNAP_B_BASE + 0x380u)  /* uc_SlowAndQuickMode: 0=Normal, 1=S&Q, >=2=Timelapse */
#define CP_SHOOT_MODE_ADDR (CP_SNAP_B_BASE + 0x11a4u) /* Snapshot B size_class: 3=4K, 5=HD */
#define CP_SQ_CRANK_ADDR   (CP_SNAP_B_BASE + 0x11d8u) /* CMD 0x409d crank enum: 6=25/30fps, 7=50/60fps */
#define CP_LIVE_MODE_ADDR  (CP_SNAP_B_BASE + 0x19f4u) /* 0x00d3458c mode desc w0: bits[10:8] 0=Movie, 1=StillLV, 2/3=StillCap, 7=Standby/PB */
#define CP_SHOOT_MOVIE     3u
#define CP_SHOOT_HD        5u
#define CP_NEW_BANK_ADDR   0x011d09e8u /* 0x011cf8b8 + 0x1130 (real NEW sensor bank in 0x42feb4 r6) */
#define CP_ACTIVE_DRV_ADDR 0x011d0d28u /* [fp + 0x1470] = active/OLD sensor bank */
#define CP_CLK_MODE_ADDR   0x0143f690u /* ClockControl current mode (0=sleep, 1=normal, 3=4K) */
#define CP_CLK_CUR_ADDR    0x0143f694u /* ClockControl committed clock level */
#define CP_CLK_FLAG_ADDR   0x014f7220u /* ClockControl active flag */
#define CP_CLK_OWNER_ADDR  0x014f7222u /* ClockControl HW owner acquired flag (0x5e5cfa/0x5e5d38) */

/* Legacy 4K/5.7K OG SGC shadows placed strictly inside native MMU-mapped, cold-boot-zeroed CP BSS
 * (0x01046000..0x01568000, cleared to 0x01568000 by 0x00574CE4):
 * 100% disjoint from R356 N1WO 3-slot pool (0x00114008..0x00116a08), mainline RW (0x00117020..0x00117f14),
 * ext BSS structs (0x01564a84..0x01566838), and early L1 page table (0x01568000+). */
#define OG_SGC_SHADOW_L     0x01566840u /* 3000 B -> 0x015673f8 (8 B guard after VEF_MLUT_BYPASS_L1D @ 0x01566838) */
#define OG_SGC_SHADOW_R     0x01567400u /* 3000 B -> 0x01567fb8 (8 B gap after L; 72 B guard before L1 @ 0x01568000) */

/* Permanent RW state & shadows in unused boot-zeroed 0x00117020..0x00117eff:
 * 100% outside R356 N1WO 3-slot pool (0x00114008..0x00116a08) & R356 globals (0x00116a08..0x00116fe0),
 * and strictly clear of R356 0x117000..0x11701c (hdr->bss_size=0x1c) & 0x117f00..0x117f14 (boot ready). */
#define OG_STATE_ADDR       0x00117100u /*   32 B -> 0x117120 */
#define OG_LUT_CACHE_ADDR   0x00117120u /*   32 B -> 0x117140 (2-slot 3D-grid SRAM upload dedup) */
/* 0x00117140..0x0011717c: OG_DDX_RT_ADDR (60 B in og_cp_ddx.c) */
#define OG_DREC_CACHE_ADDR  0x00117180u /*   12 B -> 0x11718c (3-slot materialize-once cache) */
#define OG_DREC_LOCK_ADDR   0x0011718cu /*    4 B -> 0x117190 (IRQ-save spinlock for drec cache) */
#define OG_PENDING_24P_ADDR 0x00117190u /*    4 B -> 0x117194 (0=none, 1=pending non-24p, 2=pending 24p) */
#define OG_PROXY_MODE_ADDR  0x00117194u /*    4 B -> 0x117198 (0=OFF, 1=1080p SRC2, 2=720p SRC2) */
#define OG_PROXY_DIRTY_ADDR 0x00117198u /*    4 B -> 0x11719c (1=SyncTask 0x44b7c0 must refresh 4-slot + tcalc_isp) */
#define OG_PROXY_FRAME_ADDR 0x0011719cu /*    4 B -> 0x1171a0 (IMYCO1: zero unknown, otherwise mode + 1) */
#define OG_S4_SHADOW_ADDR   0x001171a0u /*  384 B -> 0x117320 (materialized S4 table) */
#define OG_SHADOW_5002_24P  0x00117320u /*  348 B -> 0x11747c (dedicated 0x5002 24p shadow) */
#define OG_LCDFILL_SHADOW   0x00117480u /*  360 B -> 0x1175e8 (3 x 120 B materialized AF/LCD tables) */
#define OG_SHADOW_NTSC_ADR  0x00117600u /*  348 B -> 0x11775c */
#define OG_SHADOW_PAL_ADR   0x00117760u /*  348 B -> 0x1178bc */

#define SGC_BLOB_BYTES     3000u
#define DRIVE_MODE_PAL     0x0880u
#define DRIVE_MODE_NTSC    0x08c0u
#define DRIVE_RECORD_BYTES 348u
#define STORED_DELTA_LEN   26u

/* st->flags layout:
 *   bits[1:0]: deferred outgoing legacy OG retirement (0=none, 1=4K OG, 2=5.7K OG)
 *   bits[3:2]: hardware-committed legacy OG mode on IMX710 (0=stock/non-legacy, 1=4K OG, 2=5.7K OG) */
#define OG_FLAG_EXIT_MASK    0x03u
#define OG_FLAG_HW_SHIFT     2u
#define OG_FLAG_HW_MASK      0x0cu

typedef struct {
    uint32_t magic;
    uint32_t mode;
    uint32_t family;
    uint32_t seq;
    uint32_t set_count;
    uint32_t get_count;
    uint32_t flags;
    uint32_t is_24p;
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

extern const uint8_t og_s2_rows[20];
extern const uint8_t og_s5_rows[38];
extern const uint8_t og_s10_rows[38];
extern const uint8_t og_s7_rows[14];
extern const uint8_t og_s9_rows[18];

extern const uint16_t og_stored_offsets[STORED_DELTA_LEN];
extern const uint8_t  og_stored_ntsc_new[STORED_DELTA_LEN];
extern const uint8_t  og_stored_pal_new[STORED_DELTA_LEN];
extern const uint8_t  og_5002_24p_b0_time[24];
extern const uint8_t  og_5002_24p_delta[];

static inline volatile og_cp_state_t *og_state(void)
{
    return (volatile og_cp_state_t *)OG_STATE_ADDR;
}

static inline uint32_t rd32_addr(uint32_t addr)
{
    return *(const volatile uint32_t *)addr;
}

__attribute__((noinline))
static uint32_t rd32_le_unaligned(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static inline uint32_t og_is_legacy_og(uint32_t m)
{
    return ((m - OG_MODE_4K_32) < 2u) ? 1u : 0u;
}

static inline uint32_t og_is_35k(uint32_t m)
{
    return ((m - OG_MODE_35K_HS_OG) < 4u) ? 1u : 0u;
}

static inline uint32_t og_is_35k_og(uint32_t m)
{
    return ((m - OG_MODE_35K_HS_OG) < 2u) ? 1u : 0u;
}

static inline uint32_t og_is_og_32(uint32_t m)
{
    return ((m - OG_MODE_4K_32) < 4u) ? 1u : 0u;
}

/* Forward declaration for 3D-LUT cache clear on mode/sensor transitions. */
__attribute__((noinline))
static void og_lut_cache_clear(void);

__attribute__((noinline))
static uint32_t og_cp_is_still_or_pb(void)
{
    /* Sony 0x00d3458c w0 bits[10:8] (checked @ 0x448cae: and r0, #0x700):
     * 0=all 28 Movie modes (and boot-zeroed RAM), 1=StillLV, 2/3=StillCap, 7=Standby/Sleep/PB. */
    return ((rd32_addr(CP_LIVE_MODE_ADDR) & 0x700u) != 0u) ? 1u : 0u;
}

__attribute__((noinline))
static uint32_t og_cp_active_is_legacy_drv(void)
{
    /* 0x0880 (PAL) and 0x08c0 (NTSC) differ solely in bit 6 (0x40) */
    return ((rd32_addr(CP_ACTIVE_DRV_ADDR) & ~0x40u) == DRIVE_MODE_PAL) ? 1u : 0u;
}

/* While exiting Legacy OG (mode 1=4K OG / 2=5.7K OG) directly via MR switch, keep live
 * 0x880/0x8c0 sensor hooks serving the outgoing Legacy OG mode and hold 4K High Clock (level 3) until
 * UpdateModeState (0xa229b2 + 0x9ffcde) switches the sensor bank away from 0x880/0x8c0.
 * Read [0x011d0d28] ([fp + 0x1470], SyncTask's true active/OLD sensor mode logged by
 * 0xa229d2 -> RBUF[13] 0x2038 and passed to 0x9ffcde) directly! Prior 7.21-7.23 gated on [0x011d0dfc]
 * ([fp + 0x1544], written 1/2 by 0xa1e6ac and ALWAYS non-zero in Movie mode), which misread stale
 * [0x011d06a0] ([fp + 0xde8] = 0x0b20) and caused og_cp_live_legacy_exit() to return 0 on live hardware! */
__attribute__((noinline))
static uint32_t og_cp_live_legacy_exit(void)
{
    volatile og_cp_state_t *st = og_state();
    if (st->magic != OG_CP_MAGIC || rd32_addr(R356_FF_FLAG_ADDR) != 0u)
        return OG_MODE_OFF;
    uint32_t live = st->flags & 3u;
    if (!og_is_legacy_og(live) || ((rd32_addr(CP_SHOOT_MODE_ADDR) - CP_SHOOT_MOVIE) & ~2u) != 0u)
        return OG_MODE_OFF;
    return og_cp_active_is_legacy_drv() ? live : OG_MODE_OFF;
}

/* Base gate: OG/3.5K active and R356 FF NOT active. */
__attribute__((noinline))
uint32_t og_cp_base_mode(void)
{
    volatile og_cp_state_t *st = og_state();
    if (st->magic != OG_CP_MAGIC)
        return OG_MODE_OFF;
    uint32_t m = st->mode;
    if (m == OG_MODE_OFF || m > OG_MODE_MAX)
        return OG_MODE_OFF;
    if (rd32_addr(R356_FF_FLAG_ADDR) != 0u)
        return OG_MODE_OFF;
    return m;
}

__attribute__((noinline))
static uint32_t og_cp_legacy_live_mode(void)
{
    uint32_t m = og_cp_base_mode();
    if (og_is_legacy_og(m))
        return m;
    return og_is_35k(m) ? og_cp_live_legacy_exit() : OG_MODE_OFF;
}

/* Movie-only gate (#9 refinement + 3.5K HD size_class=5 fix + S&Q 3.5K gate):
 * [0x011d0a5c] holds Snapshot B size_class (3=4K, 5=HD).
 * [0x011cfc38] (+0x380) holds uc_SlowAndQuickMode (0=Normal, 1=S&Q, >=2=Timelapse).
 * [0x011d0a90] (+0x11d8) holds CMD 0x409d crank enum (6=25/30fps, 7=50/60fps).
 * In True S&Q (sq==1), allow ONLY 3.5K modes (3..6) with crank in {6, 7}; fall back to stock
 * on crank in {1..5, 8} (1..15fps / 100..120fps) and strictly reject Timelapse (sq>=2)! */
__attribute__((noinline))
uint32_t og_cp_movie_mode(void)
{
    uint32_t m = og_cp_base_mode();
    if (m == OG_MODE_OFF || og_cp_is_still_or_pb())
        return OG_MODE_OFF;
    const volatile uint32_t *p = (const volatile uint32_t *)CP_SQ_MODE_ADDR;
    uint32_t sq = p[0];
    if (sq != 0u && (sq != 1u || !og_is_35k(m) || (p[0xe58u / 4u] - 6u) > 1u))
        return OG_MODE_OFF;
    uint32_t sc = p[0xe24u / 4u];
    if (sc != CP_SHOOT_MOVIE && !(m >= OG_MODE_35K_S_HD && sc == CP_SHOOT_HD))
        return OG_MODE_OFF;
    return m;
}

/* Cortex-A9 IRQ-save spinlock (matching R356 0x10d142..0x10d17e) guarding shadow drec cache updates. */
__attribute__((noinline))
static uint32_t og_drec_lock_irqsave(void)
{
    uint32_t cpsr, old, st;
    volatile uint32_t *lk = (volatile uint32_t *)OG_DREC_LOCK_ADDR;
    __asm__ volatile(
        "mrs %0, cpsr\n\t"
        "cpsid i\n\t"
        "1:\n\t"
        "ldrex %1, [%3]\n\t"
        "cmp %1, #0\n\t"
        "bne 1b\n\t"
        "strex %2, %4, [%3]\n\t"
        "cmp %2, #0\n\t"
        "bne 1b\n\t"
        "dmb ish\n\t"
        : "=&r"(cpsr), "=&r"(old), "=&r"(st)
        : "r"(lk), "r"(1u)
        : "cc", "memory");
    return cpsr;
}

__attribute__((noinline))
static void og_drec_unlock_irqrestore(uint32_t cpsr)
{
    volatile uint32_t *lk = (volatile uint32_t *)OG_DREC_LOCK_ADDR;
    __asm__ volatile(
        "dmb ish\n\t"
        "str %1, [%0]\n\t"
        :
        : "r"(lk), "r"(0u)
        : "memory");
    if ((cpsr & 0x80u) == 0u)
        __asm__ volatile("cpsie i" ::: "memory");
}

/* op: 0 = clear range [a..b), 1 = set dc[a]=b, 2 = clear any dc[i]==b (caller passes a=0) */
__attribute__((noinline))
static void og_drec_cache_ctrl(uint32_t op, uint32_t a, uint32_t b)
{
    uint32_t irq = og_drec_lock_irqsave();
    volatile uint32_t *dc = (volatile uint32_t *)OG_DREC_CACHE_ADDR;
    if (op == 1u) {
        dc[a] = b;
    } else {
        uint32_t hi = op ? 3u : b;
        for (uint32_t i = a; i < hi; i++)
            if (!op || dc[i] == b)
                dc[i] = 0u;
    }
    og_drec_unlock_irqrestore(irq);
}

static inline void og_drec_cache_clear_range(uint32_t lo, uint32_t hi)
{
    og_drec_cache_ctrl(0u, lo, hi);
}

static inline uint32_t og_cp_active_bank_mode(void)
{
    uint32_t active_bank = rd32_addr(0x011d0dfcu) ? 0x011d06a0u : CP_ACTIVE_DRV_ADDR;
    return rd32_addr(active_bank);
}

/* True when a draining 0x5002 Movie bank is active with R356_FF_FLAG == 0
 * (e.g. after OGCP mode=0 during 3.5K -> non-3.5K MR switch), so R356 0x110180 / 0x113b48
 * must be bypassed rather than half-hijacking live 0x5002 into 4KFF 3840x2160. */
__attribute__((noinline))
static uint32_t og_cp_draining_5002_no_ff(void)
{
    return (rd32_addr(R356_FF_FLAG_ADDR) == 0u &&
            !og_cp_is_still_or_pb() &&
            og_cp_active_bank_mode() == SENSOR_MODE_5002) ? 1u : 0u;
}

/* 3:2 OpenGate Movie gate (modes 1..4: 4K OG, 5.7K OG, 3.5K HS OG, 3.5K S OG + S35 4K 3:2 0x0822,
 * plus draining 3.5K OG 0x5002 -> S35 4K 3:2 token 7 with R356_FF_FLAG==0 for 0 VDF flicker). */
__attribute__((noinline))
uint32_t og_cp_movie_is_og_32(void)
{
    if (og_is_og_32(og_cp_movie_mode()))
        return 1u;
    if (og_cp_is_still_or_pb())
        return 0u;
    uint32_t active_drv = og_cp_active_bank_mode();
    if (active_drv == 0x0822u)
        return 1u;
    return (active_drv == SENSOR_MODE_5002 &&
            rd32_addr(R356_FF_FLAG_ADDR) == 0u &&
            (rd32_addr(K60_FULL_FORMAT_DESIRED_ADDR) & 15u) == 7u) ? 1u : 0u;
}

__attribute__((noinline))
uint32_t og_cp_movie_is_35k(void)
{
    return og_is_35k(og_cp_movie_mode());
}

/* Compensate 16:9 (640x360) -> 3:2 (640x427) tracking reticle aspect stretch (32/27)
 * in Touch/Subject Tracking (0x5b08b2 -> 0x5afba8) across ALL 3:2 OG modes (1..4) on LCD/EVF/HDMI,
 * preserving exact vertical center cy = y + h/2 across the entire 0..100% 3:2 frame. */
uint32_t og_cp_fix_track_box(uint32_t ret, uint32_t *box)
{
    if (ret == 1u && box && og_cp_movie_is_og_32()) {
        uint32_t h = box[3];
        if (h > 1u) {
            uint32_t h_new = (h * 27u + 16u) >> 5;
            if (h_new == 0u)
                h_new = 1u;
            box[1] = box[1] + ((h - h_new) >> 1);
            box[3] = h_new;
        }
    }
    return ret;
}

/* Helper for R356 is_ff_movie_cp (0x10eb28):
 *   0 -> neither FF nor active 3.5K Movie (return 0)
 *   1 -> R356 FF active (continue stock 0x10eb34 check: is_movie_bank || size_class==3)
 *   2 -> 3.5K Movie active (modes 3..4 w/ size_class==3 OR modes 5..6 w/ size_class==5 -> return 1) */
uint32_t og_cp_ff_or_35k_enabled(void)
{
    if (rd32_addr(R356_FF_FLAG_ADDR) != 0u)
        return 1u;
    return og_cp_movie_is_35k() ? 2u : 0u;
}

/* True when bank belongs to an R356-authenticated 4KFF 0x5002 pipeline:
 *   1) Committed 4KFF active (R356_FF_FLAG != 0 && COMMIT_LIN [0x00116a48] != 0), OR
 *   2) Pre-commit 4KFF staged by R356 0x0011328c for CP_NEW_BANK_ADDR (STAGED_LIN [0x00116a30] != 0
 *      && [0x00116a30 + 0x10] == CP_NEW_BANK_ADDR) — covering first-boot / first-entry 0x4455a4
 *      BEFORE 0x44ea14 commits and sets R356_FF_FLAG = 1!
 * Relies directly on R356's own 25-gate 0x00110bfc lineage rather than duplicating partial Snapshot B
 * checks, keeping Still Photo, APS-C, 30/25/24p, HD, S&Q, Legacy OG, and stock modes 100% isolated. */
static uint32_t og_cp_is_ff_5002_bank(uint32_t bank)
{
    const volatile uint32_t *r = (const volatile uint32_t *)0x00116a30u; /* +0=STAGED, +0x18=COMMIT, +0xb0=FF_FLAG */
    if (r[44] != 0u && r[6] != 0u)
        return 1u;
    if (bank == CP_NEW_BANK_ADDR && r[0] != 0u && r[4] == CP_NEW_BANK_ADDR)
        return 1u;
    return 0u;
}

/* CMD 0x4000-aware idle predicate & R356 handoff hooks.
 * 0x304558 (SendSyncReplyPending) is shared by 13 IPC commands; ONLY 0x304516 (complete_cb == 0x0030461d)
 * is CMD 0x4000. Non-CMD 0x4000 commands (0x409d, 0x414d, etc.) must NOT wipe R356_FF_FLAG or block idle(). */
#define CP_CMD4000_COMPLETE_CB 0x0030461du
#define CP_IPC_QUEUED_CB_ADDR  (0x010ff2f8u + 0xcu)
#define CP_IPC_ACTIVE_CB_ADDR  (0x010ff2e8u + 0xcu)

__attribute__((noinline))
static uint32_t og_cp_r356_cmd4000_idle(void)
{
    const volatile uint32_t *ipc = (const volatile uint32_t *)CP_IPC_ACTIVE_CB_ADDR;
    return (rd32_addr(R356_FF_FLAG_ADDR) != 0u &&
            ipc[0] != CP_CMD4000_COMPLETE_CB &&
            ipc[4] != CP_CMD4000_COMPLETE_CB) ? 1u : 0u;
}

__attribute__((noinline))
static uint32_t og_cp_pipe_in(uint32_t pipe, uint32_t n)
{
    static const uint32_t pipes[6] = {
        0x0043fc41u, 0x00a1f09bu, 0x00a1f3a9u,
        0x004331c5u, 0x00437575u, 0x004394a9u,
    };
    for (uint32_t i = 0u; i < n; i++)
        if (pipes[i] == pipe)
            return 1u;
    return 0u;
}

static inline uint32_t og_cp_is_ff_movie_pipe(uint32_t pipe)
{
    return og_cp_pipe_in(pipe, 6u);
}

/* Allow valid 0x5002 Movie pipe transitions (LV <-> REC / AF) in post-0xa229b2 fallback commit. */
uint32_t og_cp_r356_post_commit_match(uint32_t bank, uint32_t staged)
{
    typedef uint32_t (*r356_a7ac_fn)(uint32_t, uint32_t);
    if (((r356_a7ac_fn)0x0011a7adu)(bank, staged) != 0u)
        return 1u;
    const volatile uint32_t *c = (const volatile uint32_t *)0x00116a48u; /* +0x98 (c[38]) = R356_FF_FLAG_ADDR */
    if (!bank || !staged || c[38] == 0u)
        return 0u;
    const volatile uint32_t *s = (const volatile uint32_t *)(uintptr_t)staged;
    const volatile uint32_t *b = (const volatile uint32_t *)(uintptr_t)bank;
    if (c[0] == 0u || c[0] != s[0] || c[2] != s[2] || c[3] != s[3] || c[4] != bank)
        return 0u;
    if (b[0] != SENSOR_MODE_5002 || b[7] != 0u || c[5] != SENSOR_MODE_5002 || c[12] != 0u)
        return 0u;
    return og_cp_is_ff_movie_pipe(b[11]);
}

/* Tail for 0x113ed0 (yc_mode_identity @ 0x113efc) using CMD 0x4000-only idle(). */
uint32_t og_cp_r356_yc_mode_id_tail(uint32_t out_identity)
{
    typedef uint32_t (*fn2_t)(uint32_t, uint32_t);
    if (!og_cp_r356_cmd4000_idle())
        return 0u;
    if (((fn2_t)0x0011346fu)(0x011d0d28u, out_identity) == 0u)
        return 0u;
    return og_cp_r356_cmd4000_idle();
}

/* Replacement for 0x11ae50 (yc_capture_hold @ 0x113320) using CMD 0x4000-only idle(). */
uint32_t og_cp_r356_yc_capture_hold(uint32_t frame, uint32_t aggregate, uint32_t out)
{
    typedef uint32_t (*fn3_t)(uint32_t, uint32_t, uint32_t);
    typedef uint32_t (*fn2_t)(uint32_t, uint32_t);
    typedef uint32_t (*fn1_t)(uint32_t);
    typedef void (*vfn1_t)(uint32_t);
    if (((fn3_t)0x00112c6bu)(frame, aggregate, out) != 0u)
        return 1u;
    if (out != 0x00116a30u || rd32_addr(out) != 0u || !og_cp_r356_cmd4000_idle())
        return 0u;
    uint32_t scope = ((fn1_t)0x00112a8fu)(frame);
    if (!scope || ((fn2_t)0x0011a81fu)(0x011d0d28u, out) == 0u)
        return 0u;
    *(volatile uint32_t *)(out + 4u) = scope;
    if (og_cp_r356_cmd4000_idle())
        return 1u;
    uint32_t owner = rd32_addr(out);
    *(volatile uint32_t *)out = 0u;
    ((vfn1_t)0x00112333u)(owner);
    return 0u;
}

/* Replacement for 0x11aeec (yc_commit_live @ 0x1133ba) combining CMD 0x4000-only idle()
 * and 0x5002 Movie pipe transition acceptance (og_cp_r356_post_commit_match).
 * Lives in .og_cp_rx (only invoked when R356 runtime_ready==1), keeping .og_cp_gates3 headroom free. */
uint32_t og_cp_r356_yc_commit_live(uint32_t held, uint32_t frame, uint32_t aggregate)
{
    typedef uint32_t (*fn3_t)(uint32_t, uint32_t, uint32_t);
    typedef uint32_t (*fn2_t)(uint32_t, uint32_t);
    typedef uint32_t (*fn1_t)(uint32_t);
    if (((fn3_t)0x00112cdfu)(held, frame, aggregate) != 0u)
        return 1u;
    if (held != 0x00116a30u || !og_cp_r356_cmd4000_idle())
        return 0u;
    uint32_t scope = ((fn1_t)0x00112799u)(frame);
    if (!scope || rd32_addr(held + 4u) != scope)
        return 0u;
    if (og_cp_r356_post_commit_match(0x011d0d28u, held) == 0u)
        return 0u;
    uint8_t identity[104];
    if (((fn2_t)0x00112be1u)(held, (uint32_t)(uintptr_t)identity) == 0u)
        return 0u;
    return og_cp_r356_cmd4000_idle();
}

/* Wrapper for 0x113330 (@ 0x11a78c inside 0x11a788).
 * Root cause of REC STOP (0x3000) & AF END (0x2024) dropping 0x5002 -> 0x0b20:
 *   After 0x44ea14 commits 0x5002 and clears STAGED_LIN [0x116a30]=0, it sets [0x011cf8b8+0x17bb]=1.
 *   On CMD 0x3001 (REC START) / CMD 0x2023 (AF START), SyncTask hits 0x449a6e/0x449a9e and invokes
 *   0xa229b2 a second time WITHOUT re-running 0x42feb4, so STAGED_LIN==0 caused 0x113330 to wipe
 *   COMMIT_LIN [0x116a48]=0 & R356_FF_FLAG=0 even though BANK1==BANK0==COMMIT_LIN+0x14 (same 0x5002)!
 * Preserve COMMIT_LIN strictly when STAGED_LIN==0, CMD 0x4000 is idle, 0x11346e validates live BANK1
 * against COMMIT_LIN (N1WO magic/ref/unclosed/gen64 + 0x5002 + is_same_mode), and BANK1==BANK0! */
void og_cp_r356_on_commit(uint32_t frame)
{
    typedef void (*vfn1_t)(uint32_t);
    typedef uint32_t (*fn2_t)(uint32_t, uint32_t);
    uint8_t identity[104];
    const volatile uint32_t *b0 = (const volatile uint32_t *)0x011d09e8u;
    const volatile uint32_t *b1 = b0 + (0x340u / 4u);
    if (rd32_addr(0x00116a30u) == 0u &&
        og_cp_r356_cmd4000_idle() &&
        b1[7] == 0u &&
        b0[0] == SENSOR_MODE_5002 && b0[7] == 0u &&
        og_cp_is_ff_movie_pipe(b1[11]) &&
        ((fn2_t)0x0011346fu)((uint32_t)(uintptr_t)b1, (uint32_t)(uintptr_t)identity) != 0u &&
        ((fn2_t)0x00a1e49bu)((uint32_t)(uintptr_t)b1, (uint32_t)(uintptr_t)b0) != 0u) {
        return;
    }
    ((vfn1_t)0x00113331u)(frame);
}

/* Recognize the 3 additional Movie 0x5002 pipelines used by 3.5K modes (3..6) and 4KFF LV:
 *   - 0x0043fc41 (case 28 Movie Live View @ 0x43029c)
 *   - 0x00a1f09b (case 21 Movie path A @ 0x430164/0x4302f8/0x430568)
 *   - 0x00a1f3a9 (case 23 Movie path B @ 0x4301b6/0x430314/0x4305da)
 * Strictly gated on 3.5K Movie OR R356-authenticated 4KFF (pre-commit staged or committed, bank->mode==0x5002,
 * bank->cb==0), keeping Still Photo 0x5002, Legacy OG 1..2, APS-C, S&Q, and stock modes 100% isolated. */
__attribute__((noinline))
static uint32_t og_cp_is_35k_extra_pipe(uint32_t bank)
{
    if (!bank || (!og_cp_movie_is_35k() && !og_cp_is_ff_5002_bank(bank)) ||
        rd32_addr(bank) != SENSOR_MODE_5002 || rd32_addr(bank + 0x1cu) != 0u)
        return 0u;
    return og_cp_pipe_in(rd32_addr(bank + 0x2cu), 3u);
}

/* Helper for 0x44b8e0 hot slot (og_hot_wrap_446d7c):
 * ALL 3.5K modes (3.5K OG 3..4 & 3.5K HD 5..6, FF==0) AND any draining
 * 0x5002 Movie bank with R356_FF_FLAG==0 bypass R356 0x110180 (which forces 2-stripe 3840x2160
 * without checking R356_FF_FLAG) straight to stock 0x446d7c!
 * For active 3.5K OG, also defensively ensure [0x011d0680 + 0xb2c] carries 3456x2304 if still 3840x2160.
 * Returns:
 *   0 -> run stock R356 0x110180 untouched (FF / Legacy OG / Still / stock)
 *   1 -> bypass R356 0x110180 directly to stock 0x446d7c */
uint32_t og_cp_446d7c_policy(void)
{
    uint32_t m = og_cp_movie_mode();
    if (og_is_35k(m)) {
        if (og_is_35k_og(m) && rd32_addr(0x011d0680u + 0xb2cu) == 0x08700f00u)
            *(volatile uint32_t *)(uintptr_t)(0x011d0680u + 0xb2cu) = 0x09000d80u;
        return 1u;
    }
    return og_cp_draining_5002_no_ff();
}

/* Helper for 0xba5ba8 hot slot (og_hot_wrap_464ce8):
 * Bypass R356 0x113b48 -> stock 0x464ce8 for active 3.5K Movie (modes 3..6) OR
 * draining 0x5002 Movie bank with R356_FF_FLAG==0; real 4KFF (FF!=0) always enters R356 0x113b48. */
uint32_t og_cp_bypass_r356_464ce8(void)
{
    return (og_cp_movie_is_35k() || og_cp_draining_5002_no_ff()) ? 1u : 0u;
}

/* Recognize the 3 additional Movie 0x5002 pipelines (defined above). */

__attribute__((noinline))
static uint32_t og_cp_bank_is_35k_extra(uint32_t active_is_b0)
{
    const volatile uint32_t *r = (const volatile uint32_t *)0x00116a30u;
    uint32_t off = active_is_b0 ? 0u : 0x688u;
    uint32_t active = 0x011d06a0u + off;
    uint32_t other  = 0x011d0d28u - off;
    uint32_t act_not_5002 = (rd32_addr(active) != SENSOR_MODE_5002);
    return (og_cp_is_35k_extra_pipe(active) ||
            ((r[0] != 0u || act_not_5002) && og_cp_is_35k_extra_pipe(CP_NEW_BANK_ADDR)) ||
            (r[44] != 0u && r[6] != 0u && og_cp_is_35k_extra_pipe(r[10])) ||
            (act_not_5002 && og_cp_is_35k_extra_pipe(other))) ? 1u : 0u;
}

/* Wrapper for R356 r353_mode_5002 (0xa305b0 hot slot -> 0x10e895). */
uint32_t og_cp_r353_mode_5002(uint32_t kind)
{
    uint32_t sel = *(const volatile uint8_t *)(uintptr_t)(0x011d0680u + 0xae5u);
    if (og_cp_bank_is_35k_extra(sel == 0u ? 1u : 0u))
        return (kind == 1u) ? 0u : 1u;
    typedef uint32_t (*r353_mode_fn)(uint32_t);
    return ((r353_mode_fn)0x0010e895u)(kind);
}

/* Wrapper for R356 r349_sgc_5002 (0x10febc inside r349_sgc_5002_hot -> 0x10e9f3). */
uint32_t og_cp_r349_sgc_5002(uint32_t caller_lr)
{
    if (caller_lr != 0x001110a1u && og_cp_bank_is_35k_extra(rd32_addr(0x011d0dfcu) != 0u ? 1u : 0u))
        return 0x001113b4u;
    typedef uint32_t (*r349_sgc_fn)(uint32_t);
    return ((r349_sgc_fn)0x0010e9f3u)(caller_lr);
}

/* Wrapper for R356 r348_post_4455a4 (0x10feac inside r348_post_4455a4_hot -> 0x10ec6f). */
void og_cp_r348_post_4455a4(uint32_t bank, uint32_t sl, uint32_t rc)
{
    if (bank && sl && og_cp_is_35k_extra_pipe(bank)) {
        typedef void (*sgc_copy_fn)(uint32_t, uint32_t);
        uint32_t sgc = 0x001113b4u;
        ((sgc_copy_fn)0x006c6023u)(sl + 0x14u, sgc + 0xa8u);
        ((sgc_copy_fn)0x006c613fu)(sl + 0x28u, sgc + 0x128u);
        volatile uint32_t *slw = (volatile uint32_t *)(uintptr_t)sl;
        slw[15] = rd32_addr(sgc + 0x1a4u);
        slw[16] = 0u;
        slw[17] = 0u;
        return;
    }
    typedef void (*r348_post_fn)(uint32_t, uint32_t, uint32_t);
    ((r348_post_fn)0x0010ec6fu)(bank, sl, rc);
}

/* Check whether a CMD 0x4000 request carries the private 'OGCP' sentinel. */
uint32_t og_cp_is_ogcp_req(const uint8_t *req)
{
    return (req &&
            (rd32_le_unaligned(req + 8) & 0x00ffffffu) == 0x00474ffeu &&
            rd32_le_unaligned(req + 16) == OG_CP_MAGIC) ? 1u : 0u;
}

/* SET_PROXY acknowledges receipt only. GET_PROXY reports a checked IMYCO1 frame. */
uint32_t og_cp_handle_cmd4000(const uint8_t *req)
{
    volatile og_cp_state_t *st = og_state();
    volatile uint32_t *st_w = (volatile uint32_t *)st; /* +36=PENDING_24P, +37=PROXY_MODE, +38=PROXY_DIRTY, +39=PROXY_FRAME */
    uint8_t op = req[11];
    uint8_t req_mode = req[12];
    uint8_t req_family = req[13];
    uint32_t req_flags = *(const uint16_t *)(req + 14);
    uint32_t status = OG_CP_STATUS_ERR;
    uint32_t active = (st->magic == OG_CP_MAGIC && st->mode <= OG_MODE_MAX) ? st->mode : OG_MODE_OFF;

    if (op == OG_CP_OP_SET_MODE) {
        if (req_mode <= OG_MODE_MAX && req_family <= 1u) {
            st->magic = OG_CP_MAGIC;
            st->mode = req_mode;
            st->family = req_family;
            if (!og_is_35k(req_mode)) {
                st->is_24p = 0u;
                st_w[36] = 0u;
            }
            /* Keep hardware-committed bits[3:2]; defer legacy retirement in bits[1:0] until 0x9ffcde. */
            uint32_t chg = (req_mode != active);
            uint32_t cur_flags = st->flags;
            uint32_t hw_bits = cur_flags & OG_FLAG_HW_MASK;
            uint32_t clr_lo = 3u;
            if (chg && og_is_legacy_og(active)) {
                /* Defer legacy 0x880/0x8c0 retirement until 0x9ffcde commits the new sensor bank! */
                st->flags = hw_bits | active;
                clr_lo = og_is_35k(req_mode) ? 2u : 0u;
            } else if (!(req_mode == OG_MODE_OFF && og_is_legacy_og(cur_flags & OG_FLAG_EXIT_MASK))) {
                st->flags = hw_bits | (req_flags & ~(OG_FLAG_EXIT_MASK | OG_FLAG_HW_MASK));
                clr_lo = 0u;
            }
            if (clr_lo < 3u)
                og_drec_cache_clear_range(clr_lo, 3u);
            og_lut_cache_clear();
            st->seq = st->seq + 1u;
            st->set_count = st->set_count + 1u;
            active = req_mode;
            status = OG_CP_STATUS_OK;
        }
    } else if (op == OG_CP_OP_GET_STATE) {
        st->get_count = st->get_count + 1u;
        status = OG_CP_STATUS_OK;
    } else if (op == OG_CP_OP_GET_PROXY) {
        active = st_w[38] ? 0u : st_w[39];
        st_w[39] = 0u; /* next poll requires a fresh frame */
        status = OG_CP_STATUS_OK;
    } else if (op == OG_CP_OP_SET_PROXY) {
        if (req_mode <= 2u) {
            st_w[37] = req_mode;
            __asm__ volatile("dmb ish" ::: "memory");
            st_w[38] = 1u;
            st->seq++;
            active = req_mode;
            status = OG_CP_STATUS_OK;
        }
    }

    uint32_t rep_word = status | (active << 16) | (st->seq << 24);

    uint32_t rep_w[3];
    rep_w[0] = (rd32_le_unaligned(req) & 0xffff0000u) | 1u;
    rep_w[1] = rd32_le_unaligned(req + 4);
    rep_w[2] = rep_word;

    cp_ipc_chan_fn get_chan = (cp_ipc_chan_fn)0x00acc4d9u;
    cp_ipc_reply_fn send_rep = (cp_ipc_reply_fn)0x007d4da3u;
    send_rep(rep_w, 12u, get_chan(req));
    return 0u;
}

__attribute__((noinline))
static void og_copy32(uint32_t dst_addr, uint32_t src_addr, uint32_t words)
{
    uint32_t *dst32 = (uint32_t *)(uintptr_t)dst_addr;
    const uint32_t *src32 = (const uint32_t *)(uintptr_t)src_addr;
    for (uint32_t i = 0u; i < words; i++)
        dst32[i] = src32[i];
}

/* Compact run-length delta decoder: (u16 off, u8 len, u8 data[len])..., terminator 0xffff.
 * Shared by 3-tier layered SGC deltas (4K -> 5.7K L -> 5.7K R) and 0x5002 24p drive record delta. */
__attribute__((noinline))
static void og_apply_rle_delta(uint8_t *dst, const uint8_t *p, uint32_t max_bytes)
{
    for (;;) {
        uint32_t off = (uint32_t)p[0] | ((uint32_t)p[1] << 8);
        if (off == 0xffffu)
            break;
        uint32_t len = (uint32_t)p[2];
        p += 3;
        for (uint32_t i = 0u; i < len; i++) {
            if (off + i < max_bytes)
                dst[off + i] = p[i];
        }
        p += len;
    }
}

/* SGC table selector: slot 0=880L, 1=880R, 2=8c0L, 3=8c0R.
 * Materializes the 3000 B OG SGC blob into boot-zeroed CP BSS shadow buffers
 * (L @ 0x01566840, R @ 0x01567400) via 3-tier layered RLE deltas:
 *   4K OG  : stock + d4k
 *   5.7K L : stock + d4k + d57l
 *   5.7K R : stock + d4k + d57l + d57r
 */
uint32_t og_cp_select_sgc(uint32_t slot)
{
    uint32_t stock_ptr = 0x00bf5ec8u + slot * SGC_BLOB_BYTES;
    uint32_t m = og_cp_legacy_live_mode();
    if (m == OG_MODE_OFF)
        return stock_ptr;

    uint32_t dst_addr = (slot & 1u) ? OG_SGC_SHADOW_R : OG_SGC_SHADOW_L;
    og_copy32(dst_addr, stock_ptr, SGC_BLOB_BYTES >> 2);

    uint8_t *dst = (uint8_t *)(uintptr_t)dst_addr;
    og_apply_rle_delta(dst, og_sgc_delta_4k, SGC_BLOB_BYTES);
    if (m != OG_MODE_4K_32) {
        og_apply_rle_delta(dst, og_sgc_delta_57k_l, SGC_BLOB_BYTES);
        if (slot & 1u)
            og_apply_rle_delta(dst, og_sgc_delta_57k_r, SGC_BLOB_BYTES);
    }
    return dst_addr;
}

/* S0 regmat lookup (0xfb401c + idx*4): idx 9 (PAL 0x880) or 10 (NTSC 0x8c0) -> 5 when legacy 4K/5.7K OG active.
 * Note: Invalidates IMX710 [sens+0x534]=0 inline in og_hot_s0_a right AFTER 0x0089aa9e..0x0089aab4
 * writes the NEW S0 SPI staging buffer when OG_FLAG_FORCE_COMMIT (0x20) is set! */
uint32_t og_cp_s0_lookup(uint32_t idx)
{
    if (og_cp_legacy_live_mode() != OG_MODE_OFF && (idx == 9u || idx == 10u))
        return 5u;
    return rd32_addr(0x00fb401cu + (idx << 2));
}

/* S4 table selector (0xc3dc4c -> boot-zeroed RW shadow 0x001171a0 with +0x3a/+0x46 zeroed when legacy 4K/5.7K OG active). */
uint32_t og_cp_select_s4(uint32_t stock_ptr)
{
    if (stock_ptr == 0x00c3dc4cu && og_cp_legacy_live_mode() != OG_MODE_OFF) {
        volatile uint16_t *s4 = (volatile uint16_t *)OG_S4_SHADOW_ADDR;
        og_copy32(OG_S4_SHADOW_ADDR, stock_ptr, 96u);
        s4[0x1du] = 0u;
        s4[0x23u] = 0u;
        return OG_S4_SHADOW_ADDR;
    }
    return stock_ptr;
}

/* AF/Tracking LCD rect table selector (gated on Movie mode + FF==0 + 3:2 OG active: modes 1..4).
 * Materialized dynamically into boot-zeroed RW 0x00117480..0x001175e8 (3 x 120 B, matching S4
 * shadow pattern) to keep 360 B free inside CRC-verified .og_cp_rx while staying 100% STR-safe! */
uint32_t og_cp_select_lcdfill(uint32_t which)
{
    uint32_t stock_ptr = 0x00d7b560u + which * 120u;
    if (which >= 3u || !og_cp_movie_is_og_32())
        return stock_ptr;
    uint32_t dst_addr = OG_LCDFILL_SHADOW + which * 120u;
    og_copy32(dst_addr, stock_ptr, 30u);
    uint32_t *dst32 = (uint32_t *)(uintptr_t)dst_addr;
    /* Patch the 3 16:9 panel rows to exact 3:2 counterparts:
     * +0x18 (EVF mode 0): (0, 0, 640, 428)
     * +0x40 (Rear LCD):   (0, 0, 640, 480)
     * +0x68 (EVF mode 2): (0, 26, 640, 428) */
    uint32_t evf_wh = 0x01ac0280u;
    dst32[6]  = 0u;
    dst32[7]  = evf_wh;
    dst32[16] = 0u;
    dst32[17] = evf_wh + 0x00340000u; /* 0x01e00280 */
    dst32[26] = 0x001a0000u;
    dst32[27] = evf_wh;
    return dst_addr;
}

/* Size-class 2/3 split rule override (0x430da2):
 * - 5.7K OG (mode 2): return 3 -> 4-stripe (tbl[2]=4 -> 0x430d5c returns 4)
 * - 3.5K OG (modes 3..4): keep stock 2-stripe (0x430d5c returns 1 -> num_engine=2)!
 *   Real 0x464ce8 TZ Calc proved 1-stripe TDL hardware max width is 2464 (0x9a0), so 3456x2304
 *   MUST use 2-stripe (1728+1728 -> rc=0, zero errors across TDL/DST/MBL/SPC/VFX/SRC/STP)!
 * - All other modes (incl. 3.5K HD size_class=5 -> 1-stripe): return stock [0x0143c9b8]. */
uint32_t og_cp_split_override(uint32_t size_class)
{
    if ((size_class == 2u || size_class == 3u) && og_cp_movie_mode() == OG_MODE_57K_32)
        return 3u;
    return *(const volatile uint8_t *)0x0143c9b8u;
}

/* Dynamically register 3.5K OG (3456x2304, 2-stripe),
 * 4K OG (3840x2560, 2-stripe), and 5.7K OG (5760x3840, 4-stripe) in empty slot [15] of
 * Sony's STP progressive picture table (0x0100c454 + sl * 0x300, sl = 0..6) so STP stitching
 * (0x4b0cfc & 0xa8d834) accepts all three cleanly without -14 (unregistered) or
 * PBL_STP_ERR_HW_BUSY_ERR / BUFFER FULL, while keeping CP .data 0 bytes modified on disk!
 * Stock slot [6] (4K) and slot [8] (8K 4-stripe) share identical w6 & per-sl w9..w11; only
 * w4 (0x05 vs 0x25) and w8_lo (4 vs 8) differ between 2-stripe (<=4096) and 4-stripe (>4096). */
__attribute__((noinline))
static void og_cp_ensure_stp_slot15(uint32_t wh)
{
    uint32_t dst_addr = 0x0100c454u + 15u * 48u;
    if (rd32_addr(dst_addr) == wh && rd32_addr(dst_addr + 8u) == 0x00010001u)
        return;
    uint32_t is_4s = (wh == 0x0f001680u);
    uint32_t w4 = 5u + (is_4s << 5);
    uint32_t w5 = (wh >> 4) & 0x0fff0fffu;
    uint32_t h = wh >> 16;
    uint32_t w7 = ((h & 0xff00u) << 8) | ((h & 0x3fc0u) << 2) | ((wh >> 6) & 0xffu);
    uint32_t w8 = (w5 & 0xffff0000u) - 0x0000fffcu + (is_4s << 2);
    for (uint32_t sl = 0u; sl < 7u; sl++, dst_addr += 0x300u) {
        og_copy32(dst_addr, dst_addr - 9u * 48u, 12u);
        volatile uint32_t *dst = (volatile uint32_t *)(uintptr_t)dst_addr;
        dst[0] = wh;
        dst[1] = wh;
        dst[2] = 0x00010001u;
        dst[3] = 0x00010000u;
        dst[4] = w4;
        dst[5] = w5;
        dst[7] = w7;
        dst[8] = w8;
    }
    __asm__ volatile("dsb sy" ::: "memory");
}

/* Size-class 3 output memid (0x431888): 0x43f for 5.7K OG in Movie mode, else stock [r0 + 0x8c]. */
uint32_t og_cp_memid_sc3(uint32_t base_ptr)
{
    if (og_cp_movie_mode() == OG_MODE_57K_32)
        return 0x043fu;
    return rd32_addr(base_ptr + 0x8cu);
}

/* Size-class 3 rec/pin WH (0x431890 -> [sl+0x45c/0x45e]):
 * 3456x2304 (exact 3:2, 128-px aligned for yccomp=2 unit=32 tcalc_isp) for 3.5K OG (modes 3..4) in Movie mode,
 * else return 0 so og_hot_memid chains cleanly to 0x00431890 (k60_profile_prep_wh_bridge -> 5.8K->HD 1920x1080 or stock [r0+0x80]). */
uint32_t og_cp_recwh_sc3(uint32_t base_ptr)
{
    (void)base_ptr;
    if (og_is_35k_og(og_cp_movie_mode()))
        return 0x09000d80u; /* 3456 x 2304 (3:2, % 32 == 0 for yccomp=2!) */
    return 0u;
}

/* Size-class 3 output WH (0x4456b4, 4K all FPS): 3840x2560 (4K OG), 5760x3840 (5.7K OG), 3456x2304 (3.5K OG), else stock [r0 + 0x88]. */
uint32_t og_cp_outwh_sc3(uint32_t base_ptr)
{
    uint32_t m = og_cp_movie_mode();
    uint32_t wh = (m == OG_MODE_57K_32) ? 0x0f001680u
                : (m == OG_MODE_4K_32)  ? 0x0a000f00u
                : (og_is_35k_og(m)      ? 0x09000d80u : 0u);
    if (wh) {
        og_cp_ensure_stp_slot15(wh);
        return wh;
    }
    return rd32_addr(base_ptr + 0x88u);
}

/* Native 3:2 aspect override for 3.5K OG (modes 3..4) at 0x4458f2 / 0x445de6 / 0x445e72.
 * 0x5002 outputs native 3:2 (3504x2336) pixels; stock Movie [bank+0x7c] == 0 (16:9) crops TDL/Fullscreen
 * to 3504x1971 (y=182.5) and vertically upscales/stretches 1.17x-1.20x into 3456x2304. Returning enum 2
 * (3:2) strictly inside these three aspect-read sites yields full-height 3:2 (3504x2336 -> 3456x2304, y=0)
 * WITHOUT mutating RAM [bank+0x7c] (so 0x445154 aspect consistency check always passes), while leaving
 * 3.5K HD (modes 5..6, which need 16:9 crop), 4K/5.7K OG, FF, Still, and OFF 100% untouched! */
uint32_t og_cp_aspect_35k_og(uint32_t bank_ptr)
{
    if (og_is_35k_og(og_cp_movie_mode()) || rd32_addr(bank_ptr) == 0x0822u)
        return 2u; /* 3:2 */
    return rd32_addr(bank_ptr + 0x7cu);
}

/* Deferred pending_24p tracking + compatibility break + commit on NEW->OLD copy.
 * Planning hooks (0x43029c LV, 0x430a30/0x430b64/0xa1c7d0 Rec) record desired cadence in
 * OG_PENDING_24P_ADDR ONLY when out_bank == CP_NEW_BANK_ADDR (ignoring 0x449da6's stack preview
 * query), leaving active st->is_24p untouched until 0x9ffcde commits the sensor switch. */
__attribute__((noinline))
static void og_cp_stage_pending_24p(uint32_t out_bank, uint32_t is_24p)
{
    if (out_bank == CP_NEW_BANK_ADDR)
        *(volatile uint32_t *)OG_PENDING_24P_ADDR = is_24p ? 2u : 1u;
}

/* Live View sensor mode override (0x43029c, before bl 0x44b8d8):
 * In 3.5K modes (3..6) Movie mode, replace 0xb20/0xbc0/0xb21/0xbc1 with 0x5002 and stage 24p state.
 * For 4KFF (FF==1, OG==OFF), pass stock 0xb20/0xbc0 UNTOUCHED into R356 0x44b8d8 -> 0x110bfc -> 0x1102f6
 * so R356 approves 0x5002 AND maintains STAGED_LIN [0x116a30] / COMMIT_LIN [0x116a48] / R356_FF_FLAG! */
uint32_t og_cp_lv_sensor_mode(uint32_t stock_mode, uint32_t out_bank)
{
    uint32_t b = stock_mode & ~1u;
    if (og_cp_movie_is_35k() && (b == 0x0b20u || b == 0x0bc0u)) {
        og_cp_stage_pending_24p(out_bank, b == 0x0bc0u);
        return SENSOR_MODE_5002;
    }
    return stock_mode;
}

/* Recording sensor mode override (0x430a30=24p, 0x430b64=30/25p, 0xa1c7d0=60/50p):
 * Returns 0x5002 when 3.5K Movie mode active and r2 != 1 && r2 != 2 (excludes 120p/100p HFR/S&Q), else 0 (run stock). */
uint32_t og_cp_rec_sensor_mode(uint32_t r2_kind, uint32_t is_24p_site, uint32_t out_bank)
{
    if (r2_kind == 1u || r2_kind == 2u)
        return 0u;
    if (!og_cp_movie_is_35k())
        return 0u;
    og_cp_stage_pending_24p(out_bank, is_24p_site ? 1u : 0u);
    return SENSOR_MODE_5002;
}

/* Force full Sensor/TG/STP restart (0x44ad10 -> 0x44e980) whenever:
 *  1) Exiting Legacy OG (4K/5.7K OG) directly to ANY target mode; OR
 *  2) Active drive is 0x880/0x8c0 and desired Legacy OG mode differs from hardware-committed Legacy OG
 *     mode (covers BOTH cold boot / STR wake into 4K OG AND PAL AUTO 0x880 <-> MR3 4K OG 0x880!); OR
 *  3) 3.5K Movie transitions between 24p (47.952 Hz) and 30p/60p (59.94 Hz). */
uint32_t og_cp_24p_differs(void)
{
    volatile og_cp_state_t *st = og_state();
    if (og_cp_live_legacy_exit() != OG_MODE_OFF)
        return 1u;
    uint32_t bm = og_cp_base_mode();
    if (og_cp_active_is_legacy_drv() &&
        (bm <= OG_MODE_57K_32 ? bm : 0u) != ((st->flags >> OG_FLAG_HW_SHIFT) & 3u))
        return 1u;
    uint32_t p = ((volatile uint32_t *)st)[36];
    return (p != 0u && og_cp_movie_is_35k() && (p - 1u) != st->is_24p) ? 1u : 0u;
}

void og_cp_commit_pending_24p(uint32_t committed_mode)
{
    volatile og_cp_state_t *st = og_state();
    if (st->magic == OG_CP_MAGIC) {
        uint32_t bm = og_cp_base_mode();
        uint32_t new_hw = ((committed_mode & ~0x40u) == DRIVE_MODE_PAL && bm <= OG_MODE_57K_32) ? bm : 0u;
        uint32_t f = st->flags;
        if ((f & OG_FLAG_EXIT_MASK) != 0u || new_hw != ((f >> OG_FLAG_HW_SHIFT) & 3u))
            og_drec_cache_clear_range(0u, 2u);
        st->flags = (f & ~(OG_FLAG_EXIT_MASK | OG_FLAG_HW_MASK)) | (new_hw << OG_FLAG_HW_SHIFT);
    }
    og_lut_cache_clear();

    volatile uint32_t *pend = ((volatile uint32_t *)st) + 36;
    uint32_t p = *pend;
    *pend = 0u;
    uint32_t new_24p = (committed_mode == SENSOR_MODE_5002 && og_cp_movie_is_35k())
                           ? (p == 2u ? 1u : (p == 1u ? 0u : st->is_24p))
                           : 0u;
    if (st->is_24p != new_24p) {
        st->is_24p = new_24p;
        og_drec_cache_clear_range(2u, 3u);
    }
}

/* Sensor timing table getter override (0x89b03a):
 * For idx==5 (0x5002), flag==0, NTSC bank ([q+0xc]==0), 3.5K Movie mode + is_24p==1:
 * return og_5002_24p_b0_time (H=375, V=4004 < 4096, dither=0 -> exact 47.952048 fps / N=2 = 23.976024 fps,
 * eliminating the IMX710 2x2-binned 12-bit V>=4096 SHR rollover dark band at shutters >= 1/100 s!).
 * Returns 0 to let caller run stock 0x89b03a. */
uint32_t og_cp_time_override(const cp_drive_q_t *q, uint32_t idx, uint32_t flag)
{
    if (flag != 0u || idx != 5u || !q || idx >= q->count ||
        *(const volatile uint8_t *)((uintptr_t)q + 0xcu) != 0u)
        return 0u;
    if (!og_cp_movie_is_35k() || og_state()->is_24p == 0u)
        return 0u;
    return (uint32_t)(uintptr_t)og_5002_24p_b0_time;
}

/* Shadow CP_DRIVE_RECORD getter (0x89b002 & 0x89b01a): NEVER mutates stock q->records!
 * Materialize-once into 3 dedicated shadow buffers (0=legacy NTSC, 1=legacy PAL,
 * 2=0x5002 24p @ 0x115c00) tracked by OG_DREC_CACHE_ADDR (0x115be0). Subsequent calls return
 * dst immediately with ZERO overwrites, eliminating concurrent task/VD-ISR torn 60p/24p reads
 * and preserving caller-written dynamic fields (e.g. [r6+0x10c] written by 0x89b5bc)! */
uint32_t og_cp_drec_get(const cp_drive_q_t *q, uint32_t idx, uint32_t flag, uint32_t fallback)
{
    if (flag != 0u || !q || idx >= q->count)
        return fallback;
    uint32_t stock_rec_addr = q->records + idx * DRIVE_RECORD_BYTES;
    uint32_t m = og_cp_base_mode();
    const uint32_t *modes = (const uint32_t *)(uintptr_t)q->mode_list;
    if (m == OG_MODE_OFF || !modes)
        return stock_rec_addr;
    uint32_t dmode = modes[idx];

    uint32_t slot = 0u;
    uint8_t *dst = 0;
    const uint8_t *delta = 0;

    if (og_is_35k(m) && dmode == SENSOR_MODE_5002) {
        if (og_state()->is_24p == 0u || !og_cp_movie_is_35k() ||
            *(const volatile uint8_t *)((uintptr_t)q + 0xcu) != 0u)
            return stock_rec_addr;
        slot = 2u;
        dst = (uint8_t *)OG_SHADOW_5002_24P;
        delta = og_5002_24p_delta;
    } else if ((dmode & ~0x40u) == DRIVE_MODE_PAL && og_cp_legacy_live_mode() != OG_MODE_OFF) {
        if (dmode == DRIVE_MODE_NTSC) {
            slot = 0u;
            dst = (uint8_t *)OG_SHADOW_NTSC_ADR;
            delta = og_stored_ntsc_new;
        } else {
            slot = 1u;
            dst = (uint8_t *)OG_SHADOW_PAL_ADR;
            delta = og_stored_pal_new;
        }
    } else {
        return stock_rec_addr;
    }

    volatile uint32_t *dc = (volatile uint32_t *)OG_DREC_CACHE_ADDR;
    if (dc[slot] == stock_rec_addr) {
        __asm__ volatile("dmb ish" ::: "memory");
        return (uint32_t)(uintptr_t)dst;
    }
    uint32_t irq = og_drec_lock_irqsave();
    if (dc[slot] != stock_rec_addr) {
        og_copy32((uint32_t)(uintptr_t)dst, stock_rec_addr, DRIVE_RECORD_BYTES >> 2);
        if (slot == 2u) {
            og_apply_rle_delta(dst, delta, DRIVE_RECORD_BYTES);
        } else {
            for (uint32_t i = 0u; i < STORED_DELTA_LEN; i++)
                dst[og_stored_offsets[i]] = delta[i];
        }
        __asm__ volatile("dmb ish" ::: "memory");
        dc[slot] = stock_rec_addr;
    }
    og_drec_unlock_irqrestore(irq);
    return (uint32_t)(uintptr_t)dst;
}

/* Runtime CP_DRIVE_RECORD builder hook (0x348ea4): uses stack q_copy with OG ROM pointers,
 * or 47.952 fps time table (0x00c98cf0) for 0x5002 in 3.5K NTSC 24p!
 * Hardened:
 *  - Never clears dc[0..2] before build or for temporary buffers (e.g. 0x89b626 sb).
 *  - Preserves anti-flicker / variable-shutter writes (0x89b4fe -> 0x89c0de -> out_rec == shadow)
 *    by marking dc[slot] = stock_rec_addr AFTER build completes.
 *  - Syncs stock q->records[idx] on PAL<->NTSC bank rebuilds (0x89bace -> 0x89c0de) so stock RAM
 *    never stays stuck on stale PAL 50p data!
 *  - Drops erroneous a1==0 check (real CP callers pass a1 = r4 + 0x548 != 0). */
void og_cp_drec_build(const cp_drive_q_t *q, uint32_t a1, uint32_t a2, uint32_t idx,
                      uint8_t *out_rec, uint32_t a5)
{
    uint32_t stock_rec_addr = (q && idx < q->count) ? (q->records + idx * DRIVE_RECORD_BYTES) : 0u;
    uint32_t out_addr = (uint32_t)(uintptr_t)out_rec;
    uint32_t m = og_cp_base_mode();
    const cp_drive_q_t *q_use = q;
    cp_drive_q_t q_copy;
    uint32_t a2_use = a2;
    uint32_t shad_slot = 0xffffffffu;
    uint32_t is_legacy_out = 0u;
    uint32_t sync_stock = 0u;

    if (q && idx < q->count && q->mode_list && m != OG_MODE_OFF) {
        uint32_t dmode = ((const uint32_t *)(uintptr_t)q->mode_list)[idx];
        if (og_is_35k(m) && dmode == SENSOR_MODE_5002) {
            if (a2 == 0x00c98b28u && og_state()->is_24p != 0u && og_cp_movie_is_35k())
                a2_use = (uint32_t)(uintptr_t)og_5002_24p_b0_time;
            if (out_addr == OG_SHADOW_5002_24P && stock_rec_addr != 0u) {
                sync_stock = 1u; /* Always keep stock q->records[5] synced when redirected to 24p shadow */
                shad_slot = 2u;
            }
        } else if ((dmode & ~0x40u) == DRIVE_MODE_PAL && og_cp_legacy_live_mode() != OG_MODE_OFF) {
            uint32_t is_ntsc = (dmode == DRIVE_MODE_NTSC);
            if (out_addr == (is_ntsc ? OG_SHADOW_NTSC_ADR : OG_SHADOW_PAL_ADR) && stock_rec_addr != 0u) {
                sync_stock = 1u;
                shad_slot = is_ntsc ? 0u : 1u;
            }
            og_copy32((uint32_t)(uintptr_t)&q_copy, (uint32_t)(uintptr_t)q, sizeof(cp_drive_q_t) >> 2);
            static const struct __attribute__((packed)) { const uint8_t *rows; uint8_t stride; uint8_t widx; } tbl_map[5] = {
                { og_s2_rows,  20u,  5u },
                { og_s7_rows,  14u,  8u },
                { og_s5_rows,  38u, 13u },
                { og_s10_rows, 38u, 14u },
                { og_s9_rows,  18u, 17u },
            };
            uint32_t *qw = (uint32_t *)&q_copy;
            for (uint32_t i = 0u; i < 5u; i++) {
                uint32_t wi = tbl_map[i].widx;
                /* Override even after k58_catalog_attach() relocates q->view[5/8/13/14/17] */
                if (qw[wi] != 0u) {
                    uint32_t st = tbl_map[i].stride;
                    uint32_t row_va = (uint32_t)(uintptr_t)tbl_map[i].rows;
                    qw[wi] = row_va - idx * st;
                }
            }
            q_use = &q_copy;
            is_legacy_out = 1u;
        }
    }

    if (sync_stock)
        og_stock_348ea4(q, a1, a2, idx, (uint8_t *)(uintptr_t)stock_rec_addr, a5);
    og_stock_348ea4(q_use, a1, a2_use, idx, out_rec, a5);
    if (is_legacy_out && out_rec)
        *(uint16_t *)(out_rec + 6) = 0x201bu;
    if (shad_slot < 3u)
        og_drec_cache_ctrl(1u, shad_slot, stock_rec_addr);
    else if (out_addr && out_addr == stock_rec_addr)
        og_drec_cache_ctrl(2u, 0u, stock_rec_addr);
}

/* =========================================================================
 * ISP 405-point 3D-Grid SRAM upload deduplication
 * Placed inside proven boot-mapped RX cave .og_cp_rx (0x0010a000..0x0010d000, AP=7 XN=0,
 * CRC32-verified by r320_boot_check) and gated via permanent-RX .og_cp_gates (0x00ba33e0..0x00ba35f0)
 * so cold boot runs stock 0x6db656 / 0x6db6ea with ZERO touches to 0x10a000..0x10d000 or 0x115f20.
 *
 * Root cause of 4K 60P white line: custom LUT grid_bind.c unconditionally sets param[0x24]=1 on
 * every frame, causing 0x3d20ec -> 0x6db6ea to assert [mmio+0xad40]=1 (CPU SRAM lockout) at 60 Hz
 * during active scanout (~y=1745..1800 in 4K 60p), producing a 2-3px full-width bright line.
 * Fix: record pre-overwrite [mmio+0xad00]&1 at 0x3d20b0 (before 0x6db656) and skip 0x6db6ea
 * at 0x3d20ec whenever the 2-slot per-MMIO 64-bit hash of the 405 u32 grid words is unchanged
 * and hardware grid enable was already 1. Any LUT change, strength step, OFF->ON, mode switch,
 * or ISP reset (hw_en==0) immediately uploads fresh grid data via stock 0x6db6ea.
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

__attribute__((noinline))
static void og_lut_cache_clear(void)
{
    volatile og_lut_grid_cache_t *c = (volatile og_lut_grid_cache_t *)OG_LUT_CACHE_ADDR;
    c->slot[0].mmio = 0u;
    c->slot[1].mmio = 0u;
}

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
    volatile og_lut_slot_t *upd = 0;
    uint32_t mmio = 0u, h1 = 0u, h2 = 0u;
    if (r0_ctx != 0u && r1_desc != 0u) {
        mmio = rd32_addr(r0_ctx + 4u);
        const uint32_t *packed = (const uint32_t *)(uintptr_t)rd32_addr(r1_desc + 4u);
        if (mmio != 0u && packed != 0) {
            h1 = 0x811c9dc5u;
            h2 = 0x9e3779b9u;
            for (uint32_t i = 0u; i < 405u; i++) {
                uint32_t w = packed[i];
                h1 = (h1 ^ w) * 0x01000193u;
                h2 = ((h2 << 5) | (h2 >> 27)) ^ (w * 0x85ebca6bu);
            }
            volatile og_lut_grid_cache_t *c = (volatile og_lut_grid_cache_t *)OG_LUT_CACHE_ADDR;
            uint32_t idx = (c->slot[1].mmio == mmio ||
                            (c->slot[0].mmio != mmio && c->slot[0].mmio != 0u && c->slot[1].mmio == 0u)) ? 1u : 0u;
            upd = &c->slot[idx];
            if (c->pre_hw_en == 1u && c->pre_mmio == mmio &&
                upd->mmio == mmio && upd->h1 == h1 && upd->h2 == h2) {
                return;
            }
        }
    }
    ((void (*)(uint32_t, uint32_t))0x006db6ebu)(r0_ctx, r1_desc);
    if (upd) {
        upd->mmio = mmio;
        upd->h1 = h1;
        upd->h2 = h2;
    }
}

/* Dual-point 4K High Clock (level 3/4, 533.9 MHz) guard across BOTH 0x449274
 * (SyncTask clock encode, is_ctl=0) AND 0x44e392 (sole ClockControl 0x42f000 caller, is_ctl=1).
 * Guard for NTSC 4K OG 24p -> Photo 20% band & post-sleep 5.7K OG ClockControl 0xe9 livelock:
 *   1) NEVER intercept in Still Photo / Still Capture / Playback (og_cp_is_still_or_pb()) or
 *      sleep/standby (is_ctl && a0 == 0), so NTSC 0x08c0 -> 0x5020 drops 3->0 cleanly before 0x5020!
 *   2) ONLY hold clock 3/4 while active/OLD sensor [0x011d0d28] is ACTUALLY 0x08c0/0x0880 AND
 *      ClockControl genuinely owns mode 3 ([0x0143f690]==3 && [0x014f7222]!=0) — guaranteeing
 *      post-sleep wake ALWAYS runs 0x5e5cfa(3) (2013) to re-acquire HW clock owner 3!
 *   3) Also covers 4K OG -> 5.7K OG HD park (size_class=5 while st->mode==1 & drv==0x08c0/0x0880). */
uint32_t og_cp_clk_dispatch(uint32_t a0, uint32_t a1, uint32_t a2, uint32_t is_ctl)
{
    uint32_t target_clk = is_ctl ? a1 : a0;
    uint32_t fp_base = is_ctl ? 0x011cf8b8u : a2;
    const volatile uint32_t *clk_p = (const volatile uint32_t *)CP_CLK_MODE_ADDR;
    const volatile uint8_t *flg_p = (const volatile uint8_t *)CP_CLK_FLAG_ADDR;
    if (!og_cp_is_still_or_pb() &&
        (!is_ctl || a0 != 0u) &&
        rd32_addr(fp_base + 0x11a0u) != 0u &&
        og_cp_active_is_legacy_drv() &&
        clk_p[0] == 3u && flg_p[2] != 0u &&
        (og_is_legacy_og(og_cp_base_mode()) || og_cp_live_legacy_exit() != OG_MODE_OFF)) {
        uint32_t cur_clk = clk_p[1];
        if ((cur_clk == 3u || cur_clk == 4u) && target_clk < cur_clk) {
            uint32_t cur_flag = flg_p[0];
            *(volatile uint32_t *)(uintptr_t)(fp_base + 0x11a0u) = 3u;
            *(volatile uint32_t *)(uintptr_t)(fp_base + 0x1198u) = cur_clk;
            *(volatile uint8_t *)(uintptr_t)(fp_base + 0x1196u) = (uint8_t)cur_flag;
            if (is_ctl) {
                a0 = 3u;
                a1 = cur_clk;
                a2 = cur_flag;
            } else {
                a0 = cur_clk;
                a1 = cur_flag;
            }
        }
    }
    if (is_ctl)
        return ((uint32_t (*)(uint32_t, uint32_t, uint32_t))0x0042f001u)(a0, a1, a2);
    return ((uint32_t (*)(uint32_t, uint32_t))0x00a1b8d9u)(a0, a1);
}

/* Matches Sony 0x0063BAE4 (width) + 0x0063BAFC (height) full-frame coordinate bounds. */
__attribute__((noinline))
static uint32_t og_vdf_full_wh(uint32_t c)
{
    if (c == 1u)
        return 0x04380780u;
    if (c == 2u)
        return 0x04380800u;
    return 0x01e00280u;
}

/* Exact match to Sony ROM sub_628004 (0x0062809e..0x00628106): returns 1 if
 * lmode==1 metadata via vt[+0x5f0] carries active tag 0x17 shift/shrink so
 * og_cp_vdf_sync_aspect skips aspect recalc and avoids 0xf0442001 livelock. */
__attribute__((noinline))
static uint32_t og_vdf_has_tag17_shift(uint32_t vdf_ctx, uint32_t vt)
{
    uint32_t fn5f0 = rd32_addr(vt + 0x5f0u);
    if (!fn5f0)
        return 0u;
    typedef uint64_t (*vdf_meta_fn)(uint32_t);
    uint64_t meta_pa = ((vdf_meta_fn)(uintptr_t)fn5f0)(vdf_ctx);
    if (meta_pa == 0u)
        return 0u;

    uint32_t parser[2] = { 0u, 0u };
    typedef void (*vdf_parse_fn)(uint32_t *, uint32_t, uint32_t, uint32_t);
    ((vdf_parse_fn)0x001e4d05u)(parser, 0u, (uint32_t)meta_pa, (uint32_t)(meta_pa >> 32));
    uint32_t hdr = parser[1];
    if (!hdr)
        return 0u;

    uint32_t count = rd32_addr(hdr + 0x0cu);
    if (count == 0u || count > 64u)
        return 0u;

    uint32_t off_ptr = hdr + 0x10u;
    for (uint32_t i = 0u; i < count; i++) {
        uint32_t ent = hdr + rd32_addr(off_ptr);
        if (rd32_addr(ent + 4u) == 0x17u) {
            uint32_t pay = hdr + rd32_addr(ent + 0x0cu);
            if (!pay)
                return 0u;
            const volatile uint8_t *p = (const volatile uint8_t *)(uintptr_t)pay;
            if (p[0] == 0u || p[5] != 2u)
                return 0u;
            int32_t s1 = (int8_t)p[1];
            uint32_t a1 = (s1 < 0) ? (uint32_t)(-s1) : (uint32_t)s1;
            return (a1 == (uint32_t)p[3]) ? 1u : 0u;
        }
        off_ptr = ent + 0x14u;
    }
    return 0u;
}

/* Pure-CP VDF display aspect self-healing at 0x001E59A8 (sub_1E5864 bl 0x629a9a).
 * Ensures cached state_obj[+0xcc] rect converges in 1 frame across LCD (panel=1), EVF (panel=0),
 * HDMI HD/UHD (panel=2), and HDMI DCI 4K 17:9 (panel=5) on any 16:9 <-> 3:2 transition (incl.
 * S35 4K 3:2 0x0822 <-> 3.2K 100p 0x5220 / Stock / OG) without AP 0x014b IPC or 0x0150AB78 writes.
 * Hardened against 0xf0442001 async IPC livelock via:
 *   - non-zero dim guard (rw > 0 && rh > 0) + Sony 0x00627F9E(0, dev, vdf_ctx) == 1 readiness gate,
 *   - aspect-tightened predicates (ignoring anamorphic HDMI SD 720x480/576 and non-3:2 shifts),
 *   - exact sub_628004 lmode==1 metadata tag 0x17 shift/shrink skip guard,
 *   - strict Still/Playback/PiP/sub-rect isolation and defensive vt[+0x400] null check. */
void og_cp_vdf_sync_aspect(uint32_t dev, uint16_t *v18, uint32_t r2, uint32_t r3, uint32_t vdf_ctx)
{
    typedef void (*vdf_629a9a_fn)(uint32_t, uint16_t *, uint32_t, uint32_t, uint32_t);
    ((vdf_629a9a_fn)0x00629a9bu)(dev, v18, r2, r3, vdf_ctx);

    if ((dev != 1u && dev != 2u && dev != 4u) || !v18 || !vdf_ctx)
        return;
    if (og_cp_is_still_or_pb() || (rd32_addr(0x00f580f8u) - 1u) >= 2u)
        return;

    uint32_t vt = rd32_addr(vdf_ctx);
    uint32_t so = rd32_addr(vdf_ctx + 8u);
    if (!vt || !so || rd32_addr(so + 0xb0u) != 2u || *(const volatile uint8_t *)(uintptr_t)(so + 0xf5u) != 1u)
        return;

    uint32_t lmode = rd32_addr(so + 0xc4u);
    if (lmode != 1u) {
        if (lmode != 0u || *(const volatile uint8_t *)(uintptr_t)(so + 0xf4u) != 0u)
            return;
        uint32_t d4 = rd32_addr(so + 0xd4u);
        if (d4 != 1u && (d4 - 3u) >= 3u)
            return;
        if ((rd32_addr(so + 0xdcu) | rd32_addr(so + 0xe0u)) != 0u) {
            uint32_t c1 = *(const volatile uint8_t *)(uintptr_t)(so + 0xf0u);
            uint32_t c2 = *(const volatile uint8_t *)(uintptr_t)(so + 0xe4u);
            if (rd32_addr(so + 0xecu) != og_vdf_full_wh(c1) ||
                rd32_addr(so + 0xe0u) != og_vdf_full_wh(c2))
                return;
        }
    }

    uint32_t rx = v18[54];
    uint32_t ry = v18[55];
    uint32_t rw = v18[56];
    uint32_t rh = v18[57];
    if (rw == 0u || rh == 0u)
        return;

    uint32_t want_32 = og_cp_movie_is_og_32();
    uint32_t panel = ((uint32_t (*)(uint32_t, uint32_t))0x006279c1u)(dev, vdf_ctx);
    uint32_t mismatch = 0u;

    if (panel == 1u) {
        mismatch = (rx == 0u) &&
                   ((want_32 && ry > 0u) || (!want_32 && ry == 0u && (rw * 9u < rh * 16u)));
    } else if (panel == 0u || panel == 5u) {
        uint32_t pos_ok = (panel == 0u) ? (rx == 0u && ry > 0u) : (ry == 0u && rx > 0u);
        mismatch = pos_ok &&
                   ((want_32 && (rh * 5u < rw * 3u)) || (!want_32 && (rh * 5u > rw * 3u)));
    } else if (panel == 2u) {
        mismatch = (ry == 0u) &&
                   ((want_32 && rx == 0u && (rw * 2u > rh * 3u)) ||
                    (!want_32 && rx > 0u && (rh * 5u > rw * 3u)));
    }

    if (!mismatch)
        return;
    if (lmode == 1u && og_vdf_has_tag17_shift(vdf_ctx, vt))
        return;
    if (((uint32_t (*)(uint32_t, uint32_t, uint32_t))0x00627f9fu)(0u, dev, vdf_ctx) != 1u)
        return;

    uint32_t tmp = 0u;
    ((void (*)(uint32_t *, uint32_t, uint32_t))0x0062827fu)(&tmp, dev, vdf_ctx);
    vt = rd32_addr(vdf_ctx);
    if (vt) {
        uint32_t fn400 = rd32_addr(vt + 0x400u);
        if (fn400) {
            typedef const uint16_t *(*vdf_rect_fn)(uint32_t);
            const uint16_t *nr = ((vdf_rect_fn)(uintptr_t)fn400)(vdf_ctx);
            if (nr) {
                v18[54] = nr[0];
                v18[55] = nr[1];
                v18[56] = nr[2];
                v18[57] = nr[3];
            }
        }
    }
}
