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
extern int og_sq_mode_active(void);
extern const volatile uint32_t *native_frame_get(void);
extern const volatile uint32_t *native_shd_frame_get(void);

static _Alignas(8) uint8_t leaf_image[0xc0], rows[15u + OG_NATIVE_EXTRA_ROWS][0x80];
_Alignas(8) uint8_t og_native_option_cache[(OG_NATIVE_ALIAS_LAST + 1) * 24];
extern uint8_t port_option_cache[sizeof og_native_option_cache]
    __attribute__((alias("og_native_option_cache")));
static og_movie_switch *engine;
static og_native_observe observe;
static og_native_resolve resolve;
static uint32_t candidate, staged, base_rows;
static uint32_t (*stock_get)(void);
static void (*stock_set)(uint32_t);
static int (*stock_commit)(uint32_t);
static og_native_predicate stock_disabled;
static og_native_predicate stock_disabled_hs4k;
static og_native_predicate stock_disabled_hd;

static int stock_path(void)
{
    return !engine || (engine->active.mode == OG_OFF && engine->phase == OG_SWITCH_IDLE);
}

static uint32_t word(const void *p, size_t n) { return *(const uint32_t *)((const uint8_t *)p + n); }
static void put(void *p, size_t n, uint32_t v) { *(uint32_t *)((uint8_t *)p + n) = v; }
static void ptr(void *p, size_t n, const void *v) { *(const void **)((uint8_t *)p + n) = v; }
static uint32_t raw(unsigned i) { return word(rows[i], 0x34); }

int og_native_menu_stock_commit(uint32_t alias)
{
    return stock_commit ? stock_commit(alias) : native_format_commit(alias);
}

int og_native_menu_disabled(void)
{
    if (og_sq_mode_active()) return 1;
    og_movie_observation current;
    if (!engine || !observe || !resolve) return 1;
    if (observe(&current)) return 1;
    if (engine->phase != OG_SWITCH_IDLE) return 1;
    if (stock_disabled && stock_disabled()) return 1;
    /* Enabled in BOTH NTSC and PAL movie modes when full-frame / forced-crop and Proxy is Off. */
    return !current.ready || !current.movie || current.proxy ||
           current.recording || current.writer_busy ||
           (current.readout != OG_READOUT_FULL && current.readout != OG_READOUT_FORCED_CROP);
}

int og_native_menu_disabled_hd(void)
{
    if (og_sq_mode_active()) return 1;
    og_movie_observation current;
    if (!engine || !observe || !resolve) return 1;
    if (observe(&current)) return 1;
    if (engine->phase != OG_SWITCH_IDLE) return 1;
    if (stock_disabled_hd && stock_disabled_hd()) return 1;
    /* 0x5002 3.5K HD allows Proxy Recording ON and works in BOTH NTSC & PAL full-frame movie mode. */
    return !current.ready || !current.movie ||
           current.recording || current.writer_busy ||
           (current.readout != OG_READOUT_FULL && current.readout != OG_READOUT_FORCED_CROP);
}

int og_native_menu_disabled_ff_s4k(void)
{
    if (og_sq_mode_active()) return 1;
    if (og_manual_apsc_crop_active()) return 1;
    return stock_disabled ? stock_disabled() : 0;
}

int og_native_menu_disabled_ff_hs4k(void)
{
    if (og_sq_mode_active()) return 1;
    if (og_manual_apsc_crop_active()) return 1;
    return stock_disabled_hs4k ? stock_disabled_hs4k() : 0;
}

/* Main 7.08 Items #3 & #4: Rec Frame Rate option visibility (0x1c9f0c4) & disabled (0x1c9f054) wrappers.
 * - 3.5K S/HS HD (modes 5 & 6): hide & disable 120p (vis 0x37/0x3c, dis 0x86) and 100p (vis 0x38, dis 0x87).
 * - H.265 FF (0x52f): hide & disable all options except 60p/50p.
 * - H.264 FF (0x530, kind==1): hide & disable all options except 60p/50p.
 * - 4K OG / 5.7K OG (0x530, kind==2): hide & disable all options except 24p/25p.
 * Stock modes & 3.5K S/HS OG (modes 3 & 4) delegate 100% to native stock predicates. */
static int eval_vis_hide_35k_hd(uint32_t idx)
{
    if (og_35k_hd_active()) return 0;
    og_native_predicate fn = native_option_vis_predicate(idx);
    return fn ? fn() : 1;
}
static int eval_dis_lock_35k_hd(uint32_t idx)
{
    if (og_35k_hd_active()) return 1;
    og_native_predicate fn = native_option_predicate(idx);
    return fn ? fn() : 0;
}
static int eval_vis_lock_hs_ff(uint32_t idx)
{
    if (og_fps_lock_hs4k_active()) return 0;
    og_native_predicate fn = native_option_vis_predicate(idx);
    return fn ? fn() : 1;
}
static int eval_dis_lock_hs_ff(uint32_t idx)
{
    if (og_fps_lock_hs4k_active()) return 1;
    og_native_predicate fn = native_option_predicate(idx);
    return fn ? fn() : 0;
}
/* mask bit 0 (1): block in H.264 FF; mask bit 1 (2): block in 4K/5.7K OG */
static int eval_vis_lock_s4k(uint32_t idx, int block_mask)
{
    int k = og_fps_lock_s4k_kind();
    if (k && (block_mask & (1 << (k - 1)))) return 0;
    og_native_predicate fn = native_option_vis_predicate(idx);
    return fn ? fn() : 1;
}
static int eval_dis_lock_s4k(uint32_t idx, int block_mask)
{
    int k = og_fps_lock_s4k_kind();
    if (k && (block_mask & (1 << (k - 1)))) return 1;
    og_native_predicate fn = native_option_predicate(idx);
    return fn ? fn() : 0;
}

#define DEF_VIS_35K(x)       static int vis_35k_##x(void) { return eval_vis_hide_35k_hd(x##u); }
#define DEF_DIS_35K(x)       static int dis_35k_##x(void) { return eval_dis_lock_35k_hd(x##u); }
#define DEF_VIS_HSFF(x)      static int vis_hsff_##x(void) { return eval_vis_lock_hs_ff(x##u); }
#define DEF_DIS_HSFF(x)      static int dis_hsff_##x(void) { return eval_dis_lock_hs_ff(x##u); }
#define DEF_VIS_S4K(x, m)    static int vis_s4k_##x(void) { return eval_vis_lock_s4k(x##u, m); }
#define DEF_DIS_S4K(x, m)    static int dis_s4k_##x(void) { return eval_dis_lock_s4k(x##u, m); }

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
    if (index == OG_NATIVE_DISABLE_INDEX_HD) return pic_pred(og_native_menu_disabled_hd);
    if (index == OG_NATIVE_DISABLE_INDEX_FF_S) return pic_pred(og_native_menu_disabled_ff_s4k);
    if (index == OG_NATIVE_DISABLE_INDEX_FF_HS) return pic_pred(og_native_menu_disabled_ff_hs4k);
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
    return native_option_predicate(index);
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
    if (og_sq_mode_active()) return stock_get();
    if (staged) return candidate;
    if (engine) {
        if (engine->phase == OG_SWITCH_WAITING || engine->phase == OG_SWITCH_APPLIED)
            return config_raw(&engine->target);
        uint32_t r = mode_to_raw(engine->active.mode);
        if (r) return r;
    }
    return stock_get();
}

void og_native_menu_set(uint32_t value)
{
    staged = 0;
    uint32_t total = base_rows + OG_NATIVE_EXTRA_ROWS;
    for (unsigned i = 0; i < total; i++) if (raw(i) == value) {
        if (i < base_rows && stock_path()) { stock_set(value); return; }
        candidate = value; staged = 1; return;
    }
}

void og_native_menu_cancel(void) { staged = 0; }

int og_native_menu_commit(uint32_t alias)
{
    og_movie_config target, ordinary;
    og_movie_observation current;
    staged = 0;
    if (og_sq_mode_active() &&
        (alias == OG_NATIVE_ALIAS_FF_S4K || alias == OG_NATIVE_ALIAS_FF_HS4K ||
         (alias >= OG_NATIVE_ALIAS_4K && alias <= OG_NATIVE_ALIAS_LAST)))
        return OG_SWITCH_UNSUPPORTED;
    uint32_t total = base_rows + OG_NATIVE_EXTRA_ROWS;
    for (unsigned i = 0; i < total; i++) if (word(rows[i], 0) == alias) {
        if (i < base_rows && stock_path()) return stock_commit(alias);
        if (!engine || !observe || !resolve || observe(&current)) return OG_SWITCH_NOT_READY;
        og_mode mode = (i >= base_rows) ? (og_mode)(1u + (i - base_rows)) : OG_OFF;
        const og_movie_config *hint = 0;
        if (mode == OG_OFF) {
            if (resolve(raw(i), &ordinary)) return OG_SWITCH_UNSUPPORTED;
            hint = &ordinary;
        } else if (og_mode_is_35k_og(mode)) {
            const volatile uint32_t *fp = native_frame_get();
            ordinary = current.config;
            ordinary.mode = OG_OFF;
            ordinary.format = engine->native.xavc_s_4k;
            ordinary.frame_rate = fp ? *fp : (current.ntsc ? 0u : 1u);
            ordinary.quality = 0u;
            hint = &ordinary;
        } else if (og_mode_is_35k_hd(mode)) {
            const volatile uint32_t *fp = native_shd_frame_get();
            ordinary = current.config;
            ordinary.mode = OG_OFF;
            ordinary.format = 8u;
            ordinary.frame_rate = fp ? *fp : (current.ntsc ? 0u : 1u);
            ordinary.quality = 0u;
            hint = &ordinary;
        }
        og_switch_result result = og_movie_target_for(&engine->native, mode, current.ntsc, hint, &target);
        return result == OG_SWITCH_OK ? og_movie_request(engine, &target, &current) : result;
    }
    return OG_SWITCH_INVALID;
}

int og_native_menu_install(const void *source, void *leaf_map, void *option_map,
                           void *parent_map, void *secondary_map, void *canonical_map,
                           const uint32_t titles[OG_NATIVE_EXTRA_ROWS])
{
    uint32_t n = word(source, 0x54);
    if ((n != 13u && n != 15u) || !titles) return 0;
    uint8_t *node = *(uint8_t **)((uint8_t *)leaf_map + 16);
    while (node && word(node, 32) != 34)
        node = *(uint8_t **)(node + (34 < word(node, 32) ? 16 : 24));
    if (!node) return 0;
    memcpy(leaf_image, source, sizeof leaf_image);
    memcpy(rows, *(const void *const *)((const uint8_t *)source + 0x58), n * 0x80u);
    /* Locate stock XAVC HS 4K (136), XAVC S 4K (137), XAVC S HD (138) and R358 FF (5638/5639) rows. */
    unsigned hs4k_idx = n, s4k_idx = n, shd_idx = n;
    for (unsigned i = 0; i < n; i++) {
        uint32_t a = word(rows[i], 0);
        if (a == 136u) hs4k_idx = i;
        else if (a == 137u) s4k_idx = i;
        else if (a == 138u) shd_idx = i;
    }
    if (s4k_idx >= n || shd_idx >= n) return 0;
    base_rows = n;
    stock_get = *(uint32_t (*const *)(void))((const uint8_t *)source + 0x78);
    stock_set = *(void (*const *)(uint32_t))((const uint8_t *)source + 0x80);
    stock_commit = *(int (*const *)(uint32_t))((const uint8_t *)source + 0x88);
    stock_disabled = native_option_predicate(word(rows[s4k_idx], 0x74) & 0xffffu);
    stock_disabled_hs4k = (hs4k_idx < n) ? native_option_predicate(word(rows[hs4k_idx], 0x74) & 0xffffu)
                                         : stock_disabled;
    stock_disabled_hd = native_option_predicate(word(rows[shd_idx], 0x74) & 0xffffu);
    /* Main 7.27: Route R358 custom FF rows (5638/5639) through S&Q-aware disable predicates. */
    for (unsigned i = 0; i < n; i++) {
        uint32_t a = word(rows[i], 0);
        if (a == OG_NATIVE_ALIAS_FF_S4K)
            put(rows[i], 0x74, (word(rows[i], 0x74) & 0xffff0000u) | OG_NATIVE_DISABLE_INDEX_FF_S);
        else if (a == OG_NATIVE_ALIAS_FF_HS4K)
            put(rows[i], 0x74, (word(rows[i], 0x74) & 0xffff0000u) | OG_NATIVE_DISABLE_INDEX_FF_HS);
    }
    put(leaf_image, 0x54, n + OG_NATIVE_EXTRA_ROWS);
    ptr(leaf_image, 0x58, rows);
    ptr(leaf_image, 0x78, og_native_menu_get);
    ptr(leaf_image, 0x80, og_native_menu_set);
    ptr(leaf_image, 0x88, og_native_menu_commit);
    struct pair { uint32_t key, pad; const void *value; } options[OG_NATIVE_EXTRA_ROWS];
    struct alias { uint32_t key, value; } parents[OG_NATIVE_EXTRA_ROWS], canonical[OG_NATIVE_EXTRA_ROWS];
    for (unsigned i = 0; i < OG_NATIVE_EXTRA_ROWS; i++) {
        uint32_t alias = OG_NATIVE_ALIAS_4K + i;
        uint32_t title = titles[i];
        int is_hd = (i >= 4u); /* i=4 -> 5645 (S 3.5K HD), i=5 -> 5646 (HS 3.5K HD) */
        unsigned tmpl = is_hd ? shd_idx : s4k_idx;
        uint32_t dis_idx = is_hd ? OG_NATIVE_DISABLE_INDEX_HD : OG_NATIVE_DISABLE_INDEX;
        memcpy(rows[n + i], rows[tmpl], 0x80);
        put(rows[n + i], 0, alias); put(rows[n + i], 4, alias);
        put(rows[n + i], 8, title); put(rows[n + i], 0x10, title);
        put(rows[n + i], 0x34, OG_NATIVE_RAW_4K + i);
        put(rows[n + i], 0x74, (word(rows[n + i], 0x74) & 0xffff0000u) | dis_idx);
        options[i] = (struct pair){ alias, 0, rows[n + i] };
        parents[i] = (struct alias){ alias, 34 };
        canonical[i] = (struct alias){ alias, alias };
    }
    register_option(option_map, options, options + OG_NATIVE_EXTRA_ROWS);
    register_parent(parent_map, parents, parents + OG_NATIVE_EXTRA_ROWS);
    register_secondary(secondary_map, canonical, canonical + OG_NATIVE_EXTRA_ROWS);
    register_canonical(canonical_map, canonical, canonical + OG_NATIVE_EXTRA_ROWS);
    ptr(node, 40, leaf_image);
    return 1;
}
