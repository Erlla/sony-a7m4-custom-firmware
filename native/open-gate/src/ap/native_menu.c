/* GPL-3.0. Extend the relocated MID 34 File Format menu (15 R358 rows + 6 custom rows = 21 rows):
 *   5641 (0x1609): XAVC S 4K 3:2 24/25P    (mode 1, cloned from S 4K 137, Proxy OFF required)
 *   5642 (0x160a): XAVC S 5.7K 3:2 24/25P  (mode 2, cloned from S 4K 137, Proxy OFF required)
 *   5643 (0x160b): XAVC HS 3.5K OG         (mode 3, cloned from S 4K 137, Proxy OFF required)
 *   5644 (0x160c): XAVC S 3.5K OG          (mode 4, cloned from S 4K 137, Proxy OFF required)
 *   5645 (0x160d): XAVC S 3.5K HD          (mode 5, cloned from S HD 138, Proxy allowed)
 *   5646 (0x160e): XAVC HS 3.5K HD         (mode 6, cloned from S HD 138, Proxy allowed)
 */
#include "native_menu.h"
#include <stddef.h>

extern void *memcpy(void *, const void *, size_t);
extern void register_option(void *, const void *, const void *);
extern void register_parent(void *, const void *, const void *);
extern void register_secondary(void *, const void *, const void *);
extern void register_canonical(void *, const void *, const void *);
extern og_native_predicate native_option_predicate(uint32_t);
extern og_native_predicate native_option_vis_predicate(uint32_t);
extern int native_format_commit(uint32_t);
extern int port_proxy_opt_on_disabled(void);
extern int port_apsc_opt_on_disabled(void);
extern int port_apsc_opt_auto_disabled(void);
extern int port_apsc_opt_off_disabled(void);
extern int og_manual_apsc_crop_active(void);
extern int og_35k_hd_active(void);
extern int og_fps_lock_hs4k_active(void);
extern int og_fps_lock_s4k_kind(void);
extern int og_live_movie_active(void);
extern int og_movie_or_still_menu_allowed(void);
extern int og_sq_mode_active(void);
extern int og_sq_mode_allowed(uint32_t mode);
extern int og_sq_ff_parked(void);
extern og_native_predicate sq_cap_fps_option_disabled_stub(uint32_t dis_idx);
extern uint32_t og_deferred_custom_raw(void);
extern int og_movie_adapter_commit_deferred(uint32_t alias);
extern void og_movie_adapter_clear_for_stock_override(void);
extern void og_movie_adapter_restore_stock_alias(uint32_t alias);
extern void og_movie_adapter_before_stock_commit(uint32_t alias);
extern int og_r358_ff_active(void);
extern uint32_t og_movie_adapter_active_mode(void);
extern void og_build_ordinary_hint(const og_native_values *native, og_mode mode,
                                   const og_movie_observation *obs, og_movie_config *out);
extern uint32_t ap_cdng_option_disabled_reason(uint32_t alias);
extern uint32_t ap_cdng_dis_idx_disabled(uint32_t dis_idx);

static _Alignas(8) uint8_t leaf_image[0xc0], rows[15u + OG_NATIVE_EXTRA_ROWS][0x80];
_Alignas(8) uint8_t og_native_option_cache[(OG_NATIVE_CACHE_MAX_ALIAS + 1u) * 24];

/* Main 6.06: Statically built 6-row table for MID 48 (PRM 0x53a, XAVC S 4K 60p/50p Recording Setting).
 * 100% pure 32-bit integers (ZERO pointers / ZERO relocations), pointed to directly by the canonical
 * MID 48 leaf @ 0x597d8f0 (+0x54=6, +0x58/.rela.dyn -> og_s4k60_rec60_rows) so BOTH leaf_map[48]
 * (0x50d7268) AND the MID 35 "Record Setting" composite menu container (0x5937598) see all 6 rows
 * with authentic Sony titles, help IDs, and shooting-screen / Fn-menu icons (icon0 @ +0x20, icon1 @ +0x24). */
#define S4K60_ROW(alias, title, help, ic0, ic1, vis, raw_val, dis_word) \
    { (alias), (alias), (title), 0xffffffffu, (help), 0xffffffffu, 0x000004cfu, 0x00000101u, \
      (ic0), (ic1), 0xffffffffu, 0xffffffffu, (vis), (raw_val), 0x0000053au, 0x00004e21u, \
      0x00004e21u, 0x00010001u, 0x00010000u, 0x00010001u, 0x00010001u, 0x00010001u, 0x00010001u, 0x00010000u, \
      0x00000001u, 0x00010001u, 0x00010001u, 0x00360036u, 0x00550029u, (dis_word), 0x0000004fu, 0x00000000u }

const uint32_t og_s4k60_rec60_rows[3u + OG_NATIVE_REC60_EXTRA_ROWS][32] = {
    /* [0] Stock 200M 4:2:2 10bit (raw=8, alias=235, dis=0xb5) */
    S4K60_ROW(0x000000ebu, 0x0200a4c9u, 0x020085b8u, 0x02003aaau, 0x02003aabu, 0x00000000u, 0x00000008u, 0x001200b5u),
    /* [1] Stock 150M 4:2:0 8bit (raw=13, alias=236, dis=0xb6) */
    S4K60_ROW(0x000000ecu, 0x0200a4c4u, 0x020085b3u, 0x02003aa0u, 0x02003aa1u, 0x00000000u, 0x0000000du, 0x001200b6u),
    /* [2] NEW 140M 4:2:2 10bit (raw=14, alias=5647, dis=0xb5, authentic icons from 0x53b[0]) */
    S4K60_ROW(OG_NATIVE_ALIAS_S4K60_140M, 0x0200a4c2u, 0x020085b1u, 0x02003a9cu, 0x02003a9du, 0x00000000u, 0x0000000eu, 0x001200b5u),
    /* [3] NEW 50M 4:2:2 10bit (raw=23, alias=5648, dis=0xb5, authentic icons from 0x53e[0]) */
    S4K60_ROW(OG_NATIVE_ALIAS_S4K60_50M_10B, 0x0200a4d8u, 0x020085c6u, 0x02003c30u, 0x02003af5u, 0x00000000u, 0x00000017u, 0x001200b5u),
    /* [4] NEW 50M 4:2:0 8bit (raw=25, alias=5649, dis=0xb6, authentic icons from 0x53e[1]) */
    S4K60_ROW(OG_NATIVE_ALIAS_S4K60_50M_8B, 0x0200a4d7u, 0x020085c5u, 0x02003b9bu, 0x02003bf3u, 0x00000000u, 0x00000019u, 0x001200b6u),
    /* [5] Stock --- (raw=30, alias=237, dis=0xb7) */
    S4K60_ROW(0x000000edu, 0x0200a0d7u, 0x0200a0d7u, 0xffffffffu, 0xffffffffu, 0x0000005eu, 0x0000001eu, 0x001200b7u),
};
#undef S4K60_ROW

/* v6.58: Statically built 6-row table for MID 32 (PRM 0x550, RAW Video Resolution).
 * 100% pure 32-bit integers (768 B, ZERO pointers / ZERO relocations -> ASLR-safe), pointed to
 * directly by MID 32 leaf @ 0x59145b8 (+0x54=6, existing RELA 0x5914610 -> og_cdng_res_rows).
 * Rows [0..3] match patched stock 0x3febe70..0x3fec070 byte-for-byte; rows [4..5] extend
 * MID 32 with aliases 5652 (7K FF 16:9) & 5653 (7K 3:2 OG) without touching active MID 181 @ 0x3fec070. */
#define CDNG_RES_ROW(alias, title, help, raw_val, dis_word) \
    { (alias), (alias), (title), 0xffffffffu, (help), 0xffffffffu, 0x000004cfu, 0x00000100u, \
      0xffffffffu, 0xffffffffu, 0xffffffffu, 0xffffffffu, 0x00000000u, (raw_val), 0x00000550u, 0x00004e21u, \
      0x00004e21u, 0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u, \
      0x00000000u, 0x00000000u, 0x00010000u, 0x00360036u, 0x00550029u, (dis_word), 0x0000004fu, 0x00000000u }

const uint32_t og_cdng_res_rows[OG_NATIVE_CDNG_RES_ROWS][32] = {
    /* [0] 2.3K 16:9     (raw=0, alias=0x007a, dis=0x00121086) */
    CDNG_RES_ROW(0x0000007au, 0x0204e8dbu, 0x0204e8dcu, 0u, 0x00121086u),
    /* [1] 3.5K OG 3:2   (raw=1, alias=0x007b, dis=0x00121086) */
    CDNG_RES_ROW(0x0000007bu, 0x0204e8ddu, 0x0204e8deu, 1u, 0x00121086u),
    /* [2] S35 4.6K 16:9 (raw=2, alias=0x007c, dis=0x0012fff8: RDC6 ONLY) */
    CDNG_RES_ROW(0x0000007cu, 0x0204e8dfu, 0x0204e8e0u, 2u, 0x0012fff8u),
    /* [3] 5.8K 1.2x     (raw=3, alias=0x007d, dis=0x0012fff7: RDC6 + PAL 50p ONLY) */
    CDNG_RES_ROW(0x0000007du, 0x0204e8f5u, 0x0204e8f6u, 3u, 0x0012fff7u),
    /* [4] 7K FF 16:9    (raw=4, alias=5652,   dis=0x0012fff6: RDC6 ONLY, 24/25/30p) */
    CDNG_RES_ROW(OG_NATIVE_ALIAS_CDNG_7K_FF, 0x0204e8f7u, 0x0204e8f8u, 4u, 0x0012fff6u),
    /* [5] 7K 3:2 OG     (raw=5, alias=5653,   dis=0x0012fff5: RDC6 ONLY, 24/25p) */
    CDNG_RES_ROW(OG_NATIVE_ALIAS_CDNG_7K_OG, 0x0204e8f9u, 0x0204e8fau, 5u, 0x0012fff5u),
};
#undef CDNG_RES_ROW
_Static_assert(sizeof(og_cdng_res_rows) == 768u, "og_cdng_res_rows must be 768 bytes");
extern uint8_t port_option_cache[sizeof og_native_option_cache]
    __attribute__((alias("og_native_option_cache")));
static og_movie_switch *engine;
static og_native_observe observe;
static og_native_resolve resolve;
static uint32_t candidate, staged, staged_age, base_rows;
static uint32_t (*stock_get)(void);
static void (*stock_set)(uint32_t);
static int (*stock_commit)(uint32_t);
static og_native_predicate stock_disabled;
static og_native_predicate stock_disabled_hs4k;
static og_native_predicate stock_disabled_hd;
static og_native_predicate stock_disabled_sihd;

static int stock_path(void)
{
    return !engine ||
           (engine->active.mode == OG_OFF &&
            engine->phase == OG_SWITCH_IDLE &&
            og_movie_adapter_active_mode() == (uint32_t)OG_OFF);
}

static uint32_t word(const void *p, size_t n) { return *(const uint32_t *)((const uint8_t *)p + n); }
static void put(void *p, size_t n, uint32_t v) { *(uint32_t *)((uint8_t *)p + n) = v; }
static void ptr(void *p, size_t n, const void *v) { *(const void **)((uint8_t *)p + n) = v; }
static uint32_t raw(unsigned i) { return word(rows[i], 0x34); }

int og_native_menu_stock_commit(uint32_t alias)
{
    return stock_commit ? stock_commit(alias) : native_format_commit(alias);
}

static int menu_disabled_common(og_native_predicate stock_fn, int require_proxy_off, int flags)
{
    if (!og_movie_or_still_menu_allowed()) return 1;
    if (og_sq_mode_active() && !(flags & 2)) return 1;
    og_movie_observation current;
    if (!engine || !observe || !resolve || observe(&current)) return 1;
    if (engine->phase != OG_SWITCH_IDLE) return 1;
    if ((flags & 1) && current.ntsc) return 1;
    if (stock_fn && stock_fn()) return 1;
    return !current.ready || (require_proxy_off && current.proxy) ||
           current.recording || current.writer_busy ||
           (current.readout != OG_READOUT_FULL && current.readout != OG_READOUT_FORCED_CROP);
}

/* Legacy OG (5641..5642) & 5.8K (5650..5651): Normal Movie only;
 * 3.5K OG (5643..5644): Proxy OFF required, enabled in True S&Q;
 * 3.5K HD (5645..5646): Proxy allowed, enabled in True S&Q. */
int og_native_menu_disabled(void) { return menu_disabled_common(stock_disabled, 1, 0); }
int og_native_menu_disabled_35k_og(void) { return menu_disabled_common(stock_disabled, 1, 2); }
int og_native_menu_disabled_hd(void) { return menu_disabled_common(stock_disabled_hd, 0, 2); }
int og_native_menu_disabled_58k_4k(void) { return menu_disabled_common(stock_disabled_hs4k, 0, 1); }
int og_native_menu_disabled_58k_hd(void) { return menu_disabled_common(stock_disabled_sihd, 0, 1); }

static int menu_disabled_ff_common(og_native_predicate stock_fn)
{
    if (!og_movie_or_still_menu_allowed() || og_manual_apsc_crop_active()) return 1;
    return stock_fn ? stock_fn() : 0;
}

int og_native_menu_disabled_ff_s4k(void) { return menu_disabled_ff_common(stock_disabled); }
int og_native_menu_disabled_ff_hs4k(void) { return menu_disabled_ff_common(stock_disabled_hs4k); }

/* Main 7.08 Items #3 & #4: Rec Frame Rate option visibility (0x1c9f0c4) & disabled (0x1c9f054) wrappers.
 * - 3.5K S/HS HD (modes 5 & 6): hide & disable 120p (vis 0x37/0x3c, dis 0x86) and 100p (vis 0x38, dis 0x87).
 * - H.265 FF (0x52f): hide & disable all options except 60p/50p.
 * - H.264 FF (0x530, kind==1): hide & disable all options except 60p/50p.
 * - 4K OG / 5.7K OG (0x530, kind==2): hide & disable all options except 24p/25p.
 * Stock modes & 3.5K S/HS OG (modes 3 & 4) delegate 100% to native stock predicates. */
static int eval_vis_if(uint32_t idx, int hide)
{
    if (hide) return 0;
    og_native_predicate fn = native_option_vis_predicate(idx);
    return fn ? fn() : 1;
}
static int eval_dis_if(uint32_t idx, int lock)
{
    if (lock) return 1;
    og_native_predicate fn = native_option_predicate(idx);
    return fn ? fn() : 0;
}
/* mask bit 0 (1): block in H.264 FF; mask bit 1 (2): block in 4K/5.7K OG */
static int s4k_fps_blocked(int block_mask)
{
    int k = og_fps_lock_s4k_kind();
    return (k && (block_mask & (1 << (k - 1)))) ? 1 : 0;
}

static int eval_vis_35k(uint32_t idx)  { return eval_vis_if(idx, og_35k_hd_active()); }
static int eval_dis_35k(uint32_t idx)  { return eval_dis_if(idx, og_35k_hd_active()); }
static int eval_vis_hsff(uint32_t idx) { return eval_vis_if(idx, og_fps_lock_hs4k_active()); }
static int eval_dis_hsff(uint32_t idx) { return eval_dis_if(idx, og_fps_lock_hs4k_active()); }
static int eval_vis_s4k(uint32_t idx, int m) { return eval_vis_if(idx, s4k_fps_blocked(m)); }
static int eval_dis_s4k(uint32_t idx, int m) { return eval_dis_if(idx, s4k_fps_blocked(m)); }
static int eval_dis_cdng_idx(uint32_t idx)   { return ap_cdng_dis_idx_disabled(idx) ? 1 : 0; }
static int eval_dis_cdng_opt(uint32_t alias) { return ap_cdng_option_disabled_reason(alias) ? 1 : 0; }

#define DEF_VIS_35K(x)       static int vis_35k_##x(void) { return eval_vis_35k(x##u); }
#define DEF_DIS_35K(x)       static int dis_35k_##x(void) { return eval_dis_35k(x##u); }
#define DEF_VIS_HSFF(x)      static int vis_hsff_##x(void) { return eval_vis_hsff(x##u); }
#define DEF_DIS_HSFF(x)      static int dis_hsff_##x(void) { return eval_dis_hsff(x##u); }
#define DEF_VIS_S4K(x, m)    static int vis_s4k_##x(void) { return eval_vis_s4k(x##u, (m)); }
#define DEF_DIS_S4K(x, m)    static int dis_s4k_##x(void) { return eval_dis_s4k(x##u, (m)); }

DEF_VIS_35K(0x37) DEF_VIS_35K(0x38) DEF_VIS_35K(0x3c)
DEF_DIS_35K(0x86) DEF_DIS_35K(0x87)

DEF_VIS_HSFF(0x1f) DEF_VIS_HSFF(0x20) DEF_VIS_HSFF(0x21)
DEF_VIS_HSFF(0x23) DEF_VIS_HSFF(0x24) DEF_VIS_HSFF(0x25)
DEF_DIS_HSFF(0x75) DEF_DIS_HSFF(0x76) DEF_DIS_HSFF(0x77) DEF_DIS_HSFF(0x78)

/* 0x530_s4k_fps: 60p/50p blocked in OG(2); 25p/24p blocked in H.264 FF(1); others blocked in BOTH(3). */
DEF_VIS_S4K(0x26, 2) DEF_VIS_S4K(0x27, 2) DEF_VIS_S4K(0x2d, 2)
DEF_VIS_S4K(0x29, 1) DEF_VIS_S4K(0x2a, 1) DEF_VIS_S4K(0x2f, 1)
DEF_VIS_S4K(0x28, 3) DEF_VIS_S4K(0x2b, 3) DEF_VIS_S4K(0x2c, 3)
DEF_VIS_S4K(0x2e, 3) DEF_VIS_S4K(0x30, 3) DEF_VIS_S4K(0x31, 3)

DEF_DIS_S4K(0x79, 2) DEF_DIS_S4K(0x7a, 2)
DEF_DIS_S4K(0x7c, 1) DEF_DIS_S4K(0x7d, 1)
DEF_DIS_S4K(0x7b, 3) DEF_DIS_S4K(0x7e, 3) DEF_DIS_S4K(0x7f, 3) DEF_DIS_S4K(0x80, 3)

/* v6.58: Live per-option disable predicates for MID 32 (4.6K/5.8K/7K FF/7K OG) & MID 30 (25p/30p/50p/60p). */
static int dis_cdng_46k(void)   { return eval_dis_cdng_idx(0x0012fff8u); }
static int dis_cdng_58k(void)   { return eval_dis_cdng_idx(0x0012fff7u); }
static int dis_cdng_7kff(void)  { return eval_dis_cdng_idx(0x0012fff6u); }
static int dis_cdng_7kog(void)  { return eval_dis_cdng_idx(0x0012fff5u); }
static int dis_cdng_fps25(void) { return eval_dis_cdng_opt(0x0072u); }
static int dis_cdng_fps30(void) { return eval_dis_cdng_opt(0x0073u); }
static int dis_cdng_fps50(void) { return eval_dis_cdng_opt(0x0074u); }
static int dis_cdng_fps60(void) { return eval_dis_cdng_opt(0x0075u); }

static og_native_predicate option_predicate_tail(uint32_t index)
{
    if ((index >= 0x125u && index <= 0x132u) || index == 0x10du || index == 0x10eu) {
        og_native_predicate sq_fn = sq_cap_fps_option_disabled_stub(index);
        if (sq_fn) return sq_fn;
    }
    return native_option_predicate(index);
}

/* Force PC-relative adrp+add materialization (forbids Clang switch-to-pointer-table optimization
 * which would embed non-relocated static VAs in .rodata and break ASLR at runtime!). */
static inline og_native_predicate pic_pred(og_native_predicate fn)
{
    __asm__ volatile("" : "+r"(fn));
    return fn;
}

og_native_predicate og_native_option_vis_predicate(uint32_t index)
{
    /* 0x531_shd_fps: 120p / 100p hidden in 3.5K S/HS HD */
    if (index == 0x37u) return pic_pred(vis_35k_0x37);
    if (index == 0x38u) return pic_pred(vis_35k_0x38);
    if (index == 0x3cu) return pic_pred(vis_35k_0x3c);
    /* 0x52f_hs_fps: non-60/50p hidden in H.265 FF */
    if (index == 0x1fu) return pic_pred(vis_hsff_0x1f);
    if (index == 0x20u) return pic_pred(vis_hsff_0x20);
    if (index == 0x21u) return pic_pred(vis_hsff_0x21);
    if (index == 0x23u) return pic_pred(vis_hsff_0x23);
    if (index == 0x24u) return pic_pred(vis_hsff_0x24);
    if (index == 0x25u) return pic_pred(vis_hsff_0x25);
    /* 0x530_s4k_fps: locked to 60/50p in H.264 FF, 24/25p in 4K/5.7K OG */
    if (index == 0x26u) return pic_pred(vis_s4k_0x26);
    if (index == 0x27u) return pic_pred(vis_s4k_0x27);
    if (index == 0x28u) return pic_pred(vis_s4k_0x28);
    if (index == 0x29u) return pic_pred(vis_s4k_0x29);
    if (index == 0x2au) return pic_pred(vis_s4k_0x2a);
    if (index == 0x2bu) return pic_pred(vis_s4k_0x2b);
    if (index == 0x2cu) return pic_pred(vis_s4k_0x2c);
    if (index == 0x2du) return pic_pred(vis_s4k_0x2d);
    if (index == 0x2eu) return pic_pred(vis_s4k_0x2e);
    if (index == 0x2fu) return pic_pred(vis_s4k_0x2f);
    if (index == 0x30u) return pic_pred(vis_s4k_0x30);
    if (index == 0x31u) return pic_pred(vis_s4k_0x31);
    return native_option_vis_predicate(index);
}

og_native_predicate og_native_option_predicate(uint32_t index)
{
    if (index == OG_NATIVE_DISABLE_INDEX) return pic_pred(og_native_menu_disabled);
    if (index == OG_NATIVE_DISABLE_INDEX_35K_OG) return pic_pred(og_native_menu_disabled_35k_og);
    if (index == OG_NATIVE_DISABLE_INDEX_HD) return pic_pred(og_native_menu_disabled_hd);
    if (index == OG_NATIVE_DISABLE_INDEX_FF_S) return pic_pred(og_native_menu_disabled_ff_s4k);
    if (index == OG_NATIVE_DISABLE_INDEX_FF_HS) return pic_pred(og_native_menu_disabled_ff_hs4k);
    if (index == OG_NATIVE_DISABLE_INDEX_58K_4K) return pic_pred(og_native_menu_disabled_58k_4k);
    if (index == OG_NATIVE_DISABLE_INDEX_58K_HD) return pic_pred(og_native_menu_disabled_58k_hd);
    if (index == OG_NATIVE_DISABLE_INDEX_CDNG_46K) return pic_pred(dis_cdng_46k);
    if (index == OG_NATIVE_DISABLE_INDEX_CDNG_58K) return pic_pred(dis_cdng_58k);
    if (index == OG_NATIVE_DISABLE_INDEX_CDNG_7KFF) return pic_pred(dis_cdng_7kff);
    if (index == OG_NATIVE_DISABLE_INDEX_CDNG_7KOG) return pic_pred(dis_cdng_7kog);
    if (index == OG_NATIVE_DISABLE_INDEX_CDNG_FPS25) return pic_pred(dis_cdng_fps25);
    if (index == OG_NATIVE_DISABLE_INDEX_CDNG_FPS30) return pic_pred(dis_cdng_fps30);
    if (index == OG_NATIVE_DISABLE_INDEX_CDNG_FPS50) return pic_pred(dis_cdng_fps50);
    if (index == OG_NATIVE_DISABLE_INDEX_CDNG_FPS60) return pic_pred(dis_cdng_fps60);
    if (index == 0x230u) return pic_pred(port_proxy_opt_on_disabled); /* PRM 0x5a7 Proxy Recording ON (value 0) */
    if (index == 0x23bu) return pic_pred(port_apsc_opt_on_disabled);  /* PRM 0x5aa APS-C S35 On (value 0) */
    if (index == 0x23cu) return pic_pred(port_apsc_opt_auto_disabled);/* PRM 0x5aa APS-C S35 Auto (value 1) */
    if (index == 0x23du) return pic_pred(port_apsc_opt_off_disabled); /* PRM 0x5aa APS-C S35 Off (value 2) */
    /* 0x531_shd_fps: 120p / 100p disabled in 3.5K S/HS HD */
    if (index == 0x86u) return pic_pred(dis_35k_0x86);
    if (index == 0x87u) return pic_pred(dis_35k_0x87);
    /* 0x52f_hs_fps: non-60/50p disabled in H.265 FF */
    if (index == 0x75u) return pic_pred(dis_hsff_0x75);
    if (index == 0x76u) return pic_pred(dis_hsff_0x76);
    if (index == 0x77u) return pic_pred(dis_hsff_0x77);
    if (index == 0x78u) return pic_pred(dis_hsff_0x78);
    /* 0x530_s4k_fps: locked to 60/50p in H.264 FF, 24/25p in 4K/5.7K OG */
    if (index == 0x79u) return pic_pred(dis_s4k_0x79);
    if (index == 0x7au) return pic_pred(dis_s4k_0x7a);
    if (index == 0x7bu) return pic_pred(dis_s4k_0x7b);
    if (index == 0x7cu) return pic_pred(dis_s4k_0x7c);
    if (index == 0x7du) return pic_pred(dis_s4k_0x7d);
    if (index == 0x7eu) return pic_pred(dis_s4k_0x7e);
    if (index == 0x7fu) return pic_pred(dis_s4k_0x7f);
    if (index == 0x80u) return pic_pred(dis_s4k_0x80);
    return option_predicate_tail(index);
}

void og_native_menu_bind(og_movie_switch *s, og_native_observe o, og_native_resolve r)
{
    engine = s; observe = o; resolve = r; staged = 0;
}

static uint32_t mode_to_raw(og_mode mode)
{
    if (mode >= OG_4K_32 && mode < OG_MODE_COUNT)
        return OG_NATIVE_RAW_4K + ((uint32_t)mode - 1u);
    return 0u;
}

static uint32_t config_raw(const og_movie_config *cfg)
{
    uint32_t r = mode_to_raw(cfg->mode);
    return r ? r : cfg->format;
}

uint32_t og_native_menu_get(void)
{
    if (!og_movie_or_still_menu_allowed()) return stock_get();
    if (staged) return candidate;
    if (og_live_movie_active()) {
        if (engine) {
            if (engine->phase == OG_SWITCH_WAITING || engine->phase == OG_SWITCH_APPLIED)
                return config_raw(&engine->target);
            uint32_t r = mode_to_raw(engine->active.mode);
            if (r) return r;
        }
        uint32_t r = mode_to_raw((og_mode)og_movie_adapter_active_mode());
        if (r) return r;
        return stock_get();
    }
    uint32_t def_custom = og_deferred_custom_raw();
    if (def_custom) return def_custom;
    return stock_get();
}

static int is_ff_alias(uint32_t alias)
{
    return alias == OG_NATIVE_ALIAS_FF_S4K || alias == OG_NATIVE_ALIAS_FF_HS4K;
}

static int is_ff_raw(uint32_t value)
{
    return value == 0x70003504u || value == 0x60003504u;
}

static int is_custom_og_raw(uint32_t value)
{
    return value >= OG_NATIVE_RAW_4K && value <= OG_NATIVE_RAW_58K_HD;
}

static og_mode alias_to_og_mode(uint32_t alias)
{
    return og_alias_to_mode(alias);
}

static uint8_t *find_leaf_node(void *leaf_map, uint32_t mid)
{
    uint8_t *node = *(uint8_t **)((uint8_t *)leaf_map + 16);
    while (node && word(node, 32) != mid)
        node = *(uint8_t **)(node + (mid < word(node, 32) ? 16 : 24));
    return node;
}

void og_native_menu_set(uint32_t value)
{
    staged = 0;
    staged_age = 0;
    uint32_t total = base_rows + OG_NATIVE_EXTRA_ROWS;
    for (unsigned i = 0; i < total; i++) if (raw(i) == value) {
        /* Main 6.08 (Bug #2): NEVER invoke stock_set() for 4KFF (0x70003504/0x60003504) or while
         * 4KFF/OG/3.5K is active! Fn menu (0x1ba5b50/0x1ba5c0c) calls leaf->set then leaf->commit
         * 5 us later; stock_set(ff_raw) grabbed R358 phase=1 with source=1 (bypassing r312_commit),
         * colliding with og_native_menu_commit (error=2 BUSY -> bounce back to stock 4K 100M) and
         * risking phase=1/staged lockups. Pure stock->stock still delegates to stock_set(). */
        if (!is_custom_og_raw(value) && !is_ff_raw(value) &&
            stock_path() && !og_r358_ff_active() && !og_deferred_custom_raw()) {
            stock_set(value);
            return;
        }
        candidate = value; staged = 1; staged_age = 0; return;
    }
}

void og_native_menu_tick_cleanup(void)
{
    if (!staged) return;
    if (++staged_age >= 5u) {
        staged = 0;
        staged_age = 0;
    }
}

int og_native_menu_has_staged(void)
{
    return (staged != 0u) ? 1 : 0;
}

int og_native_menu_commit(uint32_t alias)
{
    og_movie_config target, ordinary;
    og_movie_observation current;
    staged = 0;
    staged_age = 0;
    if (!og_movie_or_still_menu_allowed() &&
        (is_ff_alias(alias) || og_alias_to_mode(alias) != OG_OFF))
        return OG_SWITCH_UNSUPPORTED;
    uint32_t total = base_rows + OG_NATIVE_EXTRA_ROWS;
    for (unsigned i = 0; i < total; i++) if (word(rows[i], 0) == alias) {
        og_mode mode = alias_to_og_mode(alias);
        if (mode != OG_OFF && !og_sq_mode_allowed((uint32_t)mode))
            return OG_SWITCH_UNSUPPORTED;
        int live_movie = og_live_movie_active();
        if (live_movie && is_ff_alias(alias) && og_sq_ff_parked() && stock_path())
            live_movie = 0;
        /* Main 6.09 R5 + Main 6.17 Feature #3: Outside Movie Live View (Still Photo mode,
         * S&Q/Timelapse, or Playback/Post-USB Menu):
         * - Stock movie formats clear stale OG/3.5K & deferred 4KFF intents and call stock_commit().
         * - All 8 custom movie formats (when Still Photo or Normal Movie Playback/USB) route through
         *   og_movie_adapter_commit_deferred() to update the backing carrier + persistent intent
         *   without touching live CP/MPR, jumping directly into that mode upon switching to Movie. */
        if (!live_movie) {
            if (mode == OG_OFF && !is_ff_alias(alias)) {
                og_movie_adapter_clear_for_stock_override();
                og_movie_adapter_restore_stock_alias(alias);
                return stock_commit(alias);
            }
            return og_movie_adapter_commit_deferred(alias);
        }
        int ff_active = og_r358_ff_active();
        if (mode == OG_OFF && stock_path() && (!ff_active || is_ff_alias(alias))) {
            og_movie_adapter_before_stock_commit(alias);
            return stock_commit(alias);
        }
        if (!engine || !observe || !resolve || observe(&current)) return OG_SWITCH_NOT_READY;
        if (mode == OG_OFF) {
            if (resolve(raw(i), &ordinary)) return OG_SWITCH_UNSUPPORTED;
        } else {
            og_build_ordinary_hint(&engine->native, mode, &current, &ordinary);
        }
        og_switch_result result = og_movie_target_for(&engine->native, mode, current.ntsc, &ordinary, &target);
        if (result != OG_SWITCH_OK) return result;
        /* Main 6.06 Bug #1 fix: exiting active 4K FF (H.264/H.265) to ANY stock format bypasses R312's
         * broken single-codec rollback (0x930854c -> PRM 0x556=0 -> WDT reboot) and routes cleanly
         * through adapter_submit() -> r359_prepare_og_exit() -> HD park -> target stock format.
         * Save/restore engine->active if og_movie_request() rejects (e.g. busy/recording) so sentinel
         * ff_raw can never linger in engine->active! */
        og_movie_config saved_active = engine->active;
        int ff_sentinel_set = 0;
        if (mode == OG_OFF && !is_ff_alias(alias) && ff_active &&
            engine->active.mode == OG_OFF && engine->phase == OG_SWITCH_IDLE) {
            uint32_t ff_raw = (current.config.format == 7u) ? 0x70003504u : 0x60003504u;
            current.config.format = ff_raw;
            engine->active = current.config;
            ff_sentinel_set = 1;
        }
        og_switch_result req_rc = og_movie_request(engine, &target, &current);
        if (ff_sentinel_set && req_rc != OG_SWITCH_PENDING && req_rc != OG_SWITCH_OK)
            engine->active = saved_active;
        return req_rc;
    }
    return OG_SWITCH_INVALID;
}

struct menu_opt_pair { uint32_t key, pad; const void *value; };
struct menu_alias_pair { uint32_t key, value; };

static void register_menu_rows(void *option_map, void *parent_map, void *secondary_map,
                               void *canonical_map, const struct menu_opt_pair *opts,
                               const struct menu_alias_pair *parents,
                               const struct menu_alias_pair *canon, unsigned count)
{
    register_option(option_map, opts, opts + count);
    register_parent(parent_map, parents, parents + count);
    register_secondary(secondary_map, canon, canon + count);
    register_canonical(canonical_map, canon, canon + count);
}

static void install_extra_menu_rows(void *option_map, void *parent_map,
                                    void *secondary_map, void *canonical_map,
                                    const uint8_t *first_row, unsigned count, uint32_t parent_mid)
{
    struct menu_opt_pair opts[4];
    struct menu_alias_pair parents[4], canon[4];
    if (!first_row || count == 0u || count > 4u)
        return;
    for (unsigned i = 0; i < count; i++) {
        const uint8_t *r = first_row + i * 0x80u;
        uint32_t a = word(r, 0);
        opts[i] = (struct menu_opt_pair){ a, 0u, r };
        parents[i] = (struct menu_alias_pair){ a, parent_mid };
        canon[i] = (struct menu_alias_pair){ a, a };
    }
    register_menu_rows(option_map, parent_map, secondary_map, canonical_map,
                       opts, parents, canon, count);
}

static void install_log_gamut_menu(void *leaf_map, void *option_map, void *parent_map,
                                   void *secondary_map, void *canonical_map)
{
    /* Stage 1C patches ColorGamut_0x9d (MID 0x9d @ 0x58ff008) opt_cnt 3 -> 5 and relocates
     * opt_ptr (+0x58) to PH[28] log_profile_gamut_rows[5][32]. Look up 0x9d via leaf_map so
     * standalone PH[26] harnesses without MID 0x9d in leaf_map never touch unmapped memory. */
    uint8_t *gnode = find_leaf_node(leaf_map, 0x9du);
    if (!gnode)
        return;
    const uint8_t *gleaf = *(const uint8_t *const *)(gnode + 40);
    if (!gleaf || word(gleaf, 0x54) != 5u)
        return;
    const uint8_t *grows = *(const uint8_t *const *)(gleaf + 0x58);
    if (!grows)
        return;
    install_extra_menu_rows(option_map, parent_map, secondary_map, canonical_map,
                            grows + 2u * 0x80u, 2u, 0x9du);
}

int og_native_menu_install(const void *source, void *leaf_map, void *option_map,
                           void *parent_map, void *secondary_map, void *canonical_map,
                           const uint32_t titles[OG_NATIVE_EXTRA_ROWS])
{
    uint32_t n = word(source, 0x54);
    if ((n != 13u && n != 15u) || !titles) return 0;
    uint8_t *node = find_leaf_node(leaf_map, 34u);
    if (!node) return 0;
    const uint8_t *src_rows = *(const uint8_t *const *)((const uint8_t *)source + 0x58);
    if (!src_rows) return 0;
    memcpy(leaf_image, source, sizeof leaf_image);
    /* Locate stock XAVC HS 4K (136), XAVC S 4K (137), XAVC S HD (138), XAVC S-I HD (140) and R358 FF (5638/5639) rows. */
    unsigned hs4k_idx = n, s4k_idx = n, shd_idx = n, sihd_idx = n, ff_s_idx = n, ff_hs_idx = n;
    for (unsigned i = 0; i < n; i++) {
        uint32_t a = word(src_rows + i * 0x80u, 0);
        if (a == 136u) hs4k_idx = i;
        else if (a == 137u) s4k_idx = i;
        else if (a == 138u) shd_idx = i;
        else if (a == 140u) sihd_idx = i;
        else if (a == OG_NATIVE_ALIAS_FF_S4K) ff_s_idx = i;
        else if (a == OG_NATIVE_ALIAS_FF_HS4K) ff_hs_idx = i;
    }
    if (s4k_idx >= n || shd_idx >= n) return 0;
    base_rows = n;
    stock_get = *(uint32_t (*const *)(void))((const uint8_t *)source + 0x78);
    stock_set = *(void (*const *)(uint32_t))((const uint8_t *)source + 0x80);
    stock_commit = *(int (*const *)(uint32_t))((const uint8_t *)source + 0x88);
    stock_disabled = native_option_predicate(word(src_rows + s4k_idx * 0x80u, 0x74) & 0xffffu);
    stock_disabled_hs4k = (hs4k_idx < n)
                              ? native_option_predicate(word(src_rows + hs4k_idx * 0x80u, 0x74) & 0xffffu)
                              : stock_disabled;
    stock_disabled_hd = native_option_predicate(word(src_rows + shd_idx * 0x80u, 0x74) & 0xffffu);
    stock_disabled_sihd = (sihd_idx < n)
                              ? native_option_predicate(word(src_rows + sihd_idx * 0x80u, 0x74) & 0xffffu)
                              : stock_disabled_hd;

    /* Main 6.21 Menu Order: all 10 custom formats BEFORE stock formats in exact order:
     *   4KFF H264 (5638), 4KFF H265 (5639), 4KOG (5641), 5.7K OG (5642),
     *   3.5KOG H264 (5644), 3.5KOG H265 (5643), 3.5KHD H264 (5645), 3.5KHD H265 (5646),
     *   5.8K->4K H265 (5650), 5.8K->HD S-I (5651),
     * followed by all stock formats in original relative order. */
    unsigned out = 0u;
    if (ff_s_idx < n) {
        memcpy(rows[out], src_rows + ff_s_idx * 0x80u, 0x80u);
        /* Main 6.19: Use stock XAVC S 4K list icon (+0x0c = 0x02002a74) instead of R358's generic XAVC S (0x0200142a). */
        put(rows[out], 0x0cu, word(src_rows + s4k_idx * 0x80u, 0x0cu));
        put(rows[out], 0x74, (word(rows[out], 0x74) & 0xffff0000u) | OG_NATIVE_DISABLE_INDEX_FF_S);
        out++;
    }
    if (ff_hs_idx < n) {
        memcpy(rows[out], src_rows + ff_hs_idx * 0x80u, 0x80u);
        put(rows[out], 0x74, (word(rows[out], 0x74) & 0xffff0000u) | OG_NATIVE_DISABLE_INDEX_FF_HS);
        out++;
    }
    static const uint8_t og_order[OG_NATIVE_EXTRA_ROWS] = { 0u, 1u, 3u, 2u, 4u, 5u, 6u, 7u };
    struct menu_opt_pair options[OG_NATIVE_EXTRA_ROWS];
    struct menu_alias_pair parents[OG_NATIVE_EXTRA_ROWS], canonical[OG_NATIVE_EXTRA_ROWS];
    for (unsigned k = 0; k < OG_NATIVE_EXTRA_ROWS; k++) {
        unsigned i = og_order[k];
        og_mode mode = (og_mode)(1u + i);
        uint32_t alias = og_mode_to_alias(mode);
        uint32_t title = titles[i];
        unsigned tmpl;
        uint32_t dis_idx;
        if (mode == OG_58K_HS_4K) {
            tmpl = (hs4k_idx < n) ? hs4k_idx : s4k_idx;
            dis_idx = OG_NATIVE_DISABLE_INDEX_58K_4K;
        } else if (mode == OG_58K_SI_HD) {
            tmpl = (sihd_idx < n) ? sihd_idx : shd_idx;
            dis_idx = OG_NATIVE_DISABLE_INDEX_58K_HD;
        } else if (og_mode_is_35k_hd(mode)) {
            tmpl = shd_idx;
            dis_idx = OG_NATIVE_DISABLE_INDEX_HD;
        } else {
            tmpl = s4k_idx;
            dis_idx = (mode == OG_35K_HS_OG || mode == OG_35K_S_OG)
                          ? OG_NATIVE_DISABLE_INDEX_35K_OG
                          : OG_NATIVE_DISABLE_INDEX;
        }
        memcpy(rows[out], src_rows + tmpl * 0x80u, 0x80u);
        put(rows[out], 0, alias); put(rows[out], 4, alias);
        put(rows[out], 8, title); put(rows[out], 0x10, title);
        put(rows[out], 0x34, OG_NATIVE_RAW_4K + i);
        put(rows[out], 0x74, (word(rows[out], 0x74) & 0xffff0000u) | dis_idx);
        options[k] = (struct menu_opt_pair){ alias, 0, rows[out] };
        parents[k] = (struct menu_alias_pair){ alias, 34 };
        canonical[k] = (struct menu_alias_pair){ alias, alias };
        out++;
    }
    for (unsigned i = 0; i < n; i++) {
        if (i == ff_s_idx || i == ff_hs_idx) continue;
        memcpy(rows[out++], src_rows + i * 0x80u, 0x80u);
    }
    put(leaf_image, 0x54, out);
    ptr(leaf_image, 0x58, rows);
    ptr(leaf_image, 0x78, og_native_menu_get);
    ptr(leaf_image, 0x80, og_native_menu_set);
    ptr(leaf_image, 0x88, og_native_menu_commit);
    register_menu_rows(option_map, parent_map, secondary_map, canonical_map,
                       options, parents, canonical, OG_NATIVE_EXTRA_ROWS);
    ptr(node, 40, leaf_image);
    install_extra_menu_rows(option_map, parent_map, secondary_map, canonical_map,
                            (const uint8_t *)og_s4k60_rec60_rows[2], OG_NATIVE_REC60_EXTRA_ROWS, 48u);
    install_extra_menu_rows(option_map, parent_map, secondary_map, canonical_map,
                            (const uint8_t *)og_cdng_res_rows[4], OG_NATIVE_CDNG_RES_EXTRA_ROWS, 32u);
    install_log_gamut_menu(leaf_map, option_map, parent_map, secondary_map, canonical_map);
    return 1;
}
