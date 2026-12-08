/* GPL-3.0. Extend the relocated MID 34 File Format menu (13 stock or 15 R358 rows -> +2 OpenGate rows = 17 rows).
 * Preserves R358 S-FF (0x1606) / HS-FF (0x1607) + stock rows AND enables OpenGate 4K/5.7K in BOTH NTSC 24p & PAL 25p. */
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
extern int og_fps_lock_hs4k_active(void);
extern int og_fps_lock_s4k_kind(void);

static _Alignas(8) uint8_t leaf_image[0xc0], rows[17][0x80];
_Alignas(8) uint8_t og_native_option_cache[(OG_NATIVE_ALIAS_57K + 1) * 24];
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
    og_movie_observation current;
    if (!engine || !observe || !resolve) return 1;
    if (observe(&current)) return 1;
    if (engine->phase != OG_SWITCH_IDLE) return 1;
    if (stock_disabled && stock_disabled()) return 1;
    /* Enabled in BOTH NTSC (24p) and PAL (25p) movie modes when full-frame / forced-crop and Proxy is Off. */
    return !current.ready || !current.movie || current.proxy ||
           current.recording || current.writer_busy ||
           (current.readout != OG_READOUT_FULL && current.readout != OG_READOUT_FORCED_CROP);
}

/* Rec Frame Rate option visibility (0x1c9f0c4) & disabled (0x1c9f054) wrappers across NTSC & PAL:
 * - H.265 FF (0x52f): hide & disable all options except 60p/50p.
 * - H.264 FF (0x530, kind==1): hide & disable all options except 60p/50p.
 * - 4K OG / 5.7K OG (0x530, kind==2): hide & disable all options except 24p/25p.
 * Stock modes delegate 100% to native stock predicates. */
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

#define DEF_VIS_HSFF(x)      static int vis_hsff_##x(void) { return eval_vis_lock_hs_ff(x##u); }
#define DEF_DIS_HSFF(x)      static int dis_hsff_##x(void) { return eval_dis_lock_hs_ff(x##u); }
#define DEF_VIS_S4K(x, m)    static int vis_s4k_##x(void) { return eval_vis_lock_s4k(x##u, m); }
#define DEF_DIS_S4K(x, m)    static int dis_s4k_##x(void) { return eval_dis_lock_s4k(x##u, m); }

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
    if (index == 0x230u) return pic_pred(port_proxy_opt_on_disabled); /* PRM 0x5a7 Proxy Recording ON (value 0) */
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

static uint32_t config_raw(const og_movie_config *cfg)
{
    if (cfg->mode == OG_4K_32) return OG_NATIVE_RAW_4K;
    if (cfg->mode == OG_57K_32) return OG_NATIVE_RAW_57K;
    return cfg->format;
}

uint32_t og_native_menu_get(void)
{
    if (staged) return candidate;
    if (engine) {
        if (engine->phase == OG_SWITCH_WAITING || engine->phase == OG_SWITCH_APPLIED)
            return config_raw(&engine->target);
        if (engine->active.mode == OG_4K_32) return OG_NATIVE_RAW_4K;
        if (engine->active.mode == OG_57K_32) return OG_NATIVE_RAW_57K;
    }
    return stock_get();
}

void og_native_menu_set(uint32_t value)
{
    staged = 0;
    uint32_t total = base_rows + 2u;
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
    uint32_t total = base_rows + 2u;
    for (unsigned i = 0; i < total; i++) if (word(rows[i], 0) == alias) {
        if (i < base_rows && stock_path()) return stock_commit(alias);
        if (!engine || !observe || !resolve || observe(&current)) return OG_SWITCH_NOT_READY;
        og_mode mode = (i == base_rows) ? OG_4K_32 : (i == base_rows + 1u) ? OG_57K_32 : OG_OFF;
        if (mode == OG_OFF && resolve(raw(i), &ordinary)) return OG_SWITCH_UNSUPPORTED;
        og_switch_result result = og_movie_target_for(&engine->native, mode, current.ntsc, &ordinary, &target);
        return result == OG_SWITCH_OK ? og_movie_request(engine, &target, &current) : result;
    }
    return OG_SWITCH_INVALID;
}

int og_native_menu_install(const void *source, void *leaf_map, void *option_map,
                           void *parent_map, void *secondary_map, void *canonical_map,
                           uint32_t title_4k, uint32_t title_57k)
{
    uint32_t n = word(source, 0x54);
    if (n != 13u && n != 15u) return 0;
    uint8_t *node = *(uint8_t **)((uint8_t *)leaf_map + 16);
    while (node && word(node, 32) != 34)
        node = *(uint8_t **)(node + (34 < word(node, 32) ? 16 : 24));
    if (!node) return 0;
    memcpy(leaf_image, source, sizeof leaf_image);
    memcpy(rows, *(const void *const *)((const uint8_t *)source + 0x58), n * 0x80u);
    /* Locate stock XAVC S 4K row (alias 137 / 0x89) dynamically so both 13-row and 15-row R358 layouts work. */
    unsigned s4k_idx = n;
    for (unsigned i = 0; i < n; i++) {
        if (word(rows[i], 0) == 137u) { s4k_idx = i; break; }
    }
    if (s4k_idx >= n) return 0;
    base_rows = n;
    stock_get = *(uint32_t (*const *)(void))((const uint8_t *)source + 0x78);
    stock_set = *(void (*const *)(uint32_t))((const uint8_t *)source + 0x80);
    stock_commit = *(int (*const *)(uint32_t))((const uint8_t *)source + 0x88);
    stock_disabled = native_option_predicate(word(rows[s4k_idx], 0x74) & 0xffffu);
    put(leaf_image, 0x54, n + 2u);
    ptr(leaf_image, 0x58, rows);
    ptr(leaf_image, 0x78, og_native_menu_get);
    ptr(leaf_image, 0x80, og_native_menu_set);
    ptr(leaf_image, 0x88, og_native_menu_commit);
    struct pair { uint32_t key, pad; const void *value; } options[2];
    struct alias { uint32_t key, value; } parents[2], canonical[2];
    for (unsigned i = 0; i < 2; i++) {
        uint32_t alias = OG_NATIVE_ALIAS_4K + i, title = i ? title_57k : title_4k;
        memcpy(rows[n + i], rows[s4k_idx], 0x80);
        put(rows[n + i], 0, alias); put(rows[n + i], 4, alias);
        put(rows[n + i], 8, title); put(rows[n + i], 0x10, title);
        put(rows[n + i], 0x34, OG_NATIVE_RAW_4K + i);
        put(rows[n + i], 0x74, (word(rows[n + i], 0x74) & 0xffff0000u) | OG_NATIVE_DISABLE_INDEX);
        options[i] = (struct pair){ alias, 0, rows[n + i] };
        parents[i] = (struct alias){ alias, 34 };
        canonical[i] = (struct alias){ alias, alias };
    }
    register_option(option_map, options, options + 2);
    register_parent(parent_map, parents, parents + 2);
    register_secondary(secondary_map, canonical, canonical + 2);
    register_canonical(canonical_map, canonical, canonical + 2);
    ptr(node, 40, leaf_image);
    return 1;
}
