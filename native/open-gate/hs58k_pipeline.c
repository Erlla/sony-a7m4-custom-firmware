/*
 * Lean 5.8K oversampled PAL 50p (mode 0x0882, CMD 0x4000 tags 0xA9/0xAA)
 * SplitEE CP pipeline + 1:1 SplitEE DDX for unified ILCE-7M4 6.02 main CP.
 *
 * Ported from xcsilent/a7iv-video-extensions (Apache-2.0, commit 32c744a) and
 * strictly isolated to mode 0x0882 so R356 0x5002 (4K FF / 3.5K OG / 3.5K HD)
 * and Legacy OG (0x0880/0x08C0) remain 100% untouched.
 */
#include "hs58k_splitee.h"
#include "hs58k_catalog.h"
#include <stddef.h>

typedef uint32_t u32;
typedef uint16_t u16;
typedef uint8_t  u8;

#define HS58K_DIAG_MAGIC    0x4B383548u /* 'H58K' */
#define FULL_FORMAT_SIZE    3u
#define FULL_FORMAT_YUV     0u
#define DDX_END             0x3ffeffe0u
#define DDX_MAX_TABLE_BYTES 0x30000u
#define DDX_MAX_POINTS      16384u
#define DDX_DMA_LO          0x01000000u
#define DDX_DMA_HI          0x80000000u

struct hs58k_diag {
    u32 magic;
    u32 abi;
    u32 build;
    u32 selected;
    u32 first_error;
    u32 mode_epoch;
    u32 q_epoch;
    u32 channel_epoch;
    u32 main_seen;
    u32 main_eligible;
    u32 main_submitted;
    u32 main_write_rc;
    u32 preview_pins;
    u32 subout2_iso;
    u32 state_bytes;
    u32 reserved;
};
_Static_assert(sizeof(struct hs58k_diag) == 64u, "hs58k_diag must be 64 bytes");

struct hs58k_slot {
    u32 ready, work, bound, finished, first;
    struct k60_split5002_scope scope;
    u32 format_token;
};

struct hs58k_state {
    struct hs58k_diag diag;
    u32 build_lock, preflight_lock;
    u32 source;
    struct k60_split5002_family family;
    _Alignas(8) u32 stack[4096];
    u32 mode_plan[113];
    u32 mode_geometry[52];
    struct hs58k_slot slots[12];
    u32 active_token;
    u32 format_token, format_plan;
    u32 k58_error;
    struct k58_catalog k58_catalog;
    _Alignas(8) struct k58_ddx_runtime ddx_58k;
};

/* Exactly 4 words (16 B) in native zero-initialized BSS reservation 0x01566000..0x01566010. */
__attribute__((section(".bss.bound")))
struct hs58k_state *k60_stream_bound;
u32 k60_stream_init_taken;
u32 k60_full_format_desired;
u32 k60_full_format_snapshot;

static inline void *k60_native_alloc(u32 sz) {
    return ((void *(*)(u32))0x00580498u)(sz);
}
static inline int k60_native_free(void *p) {
    return ((int (*)(void *))0x00580538u)(p);
}
extern u32   k60_stage2_family_on_stack(void *, const void *, void *);
extern void  k60_preview_master_timing(const u32 *);

static u32 load(u32 a) { return *(volatile const u32 *)(uintptr_t)a; }
static u32 word(const void *p) { return load((u32)(uintptr_t)p); }
static struct hs58k_state *state(void) {
    return __atomic_load_n(&k60_stream_bound, __ATOMIC_ACQUIRE);
}
static u32 claim(u32 *p) {
    u32 empty = 0;
    return __atomic_compare_exchange_n(p, &empty, 1u, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
}
static u32 mode_epoch(struct hs58k_state *s) {
    return __atomic_load_n(&s->diag.mode_epoch, __ATOMIC_ACQUIRE);
}
static void preflight_unlock(struct hs58k_state *s) {
    __atomic_store_n(&s->preflight_lock, 0u, __ATOMIC_RELEASE);
}
static void fail(struct hs58k_state *s, u32 error) {
    __atomic_store_n(&s->diag.first_error, error, __ATOMIC_RELEASE);
}
static int any_slot_ready(const struct hs58k_state *s) {
    for (u32 i = 0; i < 12u; ++i)
        if (__atomic_load_n(&s->slots[i].ready, __ATOMIC_ACQUIRE)) return 1;
    return 0;
}

u32   k60_stream_execute(u8 *);
void *k60_stream_prepare(void *, u32);
u32   k60_stream_clear(void *);

/* Token 5 (0xA9): 5.8K -> 4K (3840x2160); Token 6 (0xAA): 5.8K -> HD (1920x1080). */
static u32 profile_wh(u32 token) {
    u32 code = token & 7u;
    if (code == 5u) return 0x08700f00u;
    if (code == 6u) return 0x04380780u;
    return 0u;
}

u32 k60_profile_plan_wh(const void *plan) {
    struct hs58k_state *s = state();
    u32 p = (u32)(uintptr_t)plan;
    if (!s || !s->format_plan ||
        (p != s->format_plan && p != 0x11d06a0u && p != 0x11d0d28u &&
         p != (u32)(uintptr_t)s->mode_plan) ||
        !k60_stream_mode(word(plan)) ||
        load(p + 0x2cu) != (u32)(uintptr_t)k60_stream_execute ||
        load(p + 0x44u) != (u32)(uintptr_t)k60_stream_prepare)
        return 0;
    return profile_wh(s->format_token);
}

u32 k60_profile_output_wh(const void *plan, u32 offset, const u8 *table) {
    u32 wh = k60_profile_plan_wh(plan);
    return wh ? wh : word(table + offset);
}

static int slot_index(u32 o) {
    for (u32 i = 0; i < 12u; ++i)
        if (o == 0x143f724u + i * 0x1608u) return (int)i;
    return -1;
}

int k60_s2_private_span(const void *p, u32 n) {
    uintptr_t base = (uintptr_t)state(), a = (uintptr_t)p, offset = a - base;
    return base && !(a & 3u) && offset <= sizeof(struct hs58k_state) &&
           n <= sizeof(struct hs58k_state) - offset;
}

static struct hs58k_state *initialize(void) {
    struct hs58k_state *s = state();
    if (s) return s;
    u32 empty = 0;
    if (!__atomic_compare_exchange_n(&k60_stream_init_taken, &empty, 1u, 0,
                                     __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE))
        return 0;
    s = k60_native_alloc(sizeof(*s));
    if (!s || ((uintptr_t)s & 7u)) {
        if (s) k60_native_free(s);
        __atomic_store_n(&k60_stream_init_taken, 0u, __ATOMIC_RELEASE);
        return 0;
    }
    k58_zero(s, sizeof(*s));
    s->diag.magic = HS58K_DIAG_MAGIC;
    s->diag.abi = 138u;
    s->diag.build = 0x4b3236ebu;
    s->diag.state_bytes = sizeof(*s);
    s->k58_error = k58_catalog_attach(&s->k58_catalog);
    __atomic_store_n(&k60_stream_bound, s, __ATOMIC_RELEASE);
    return s;
}

/* ---------------------------------------------------------------------------
 * 1. Format selection (0xA9 = 5.8K->4K, 0xAA = 5.8K->HD, PAL 50p only)
 * --------------------------------------------------------------------------- */
void k60_full_format_commit(const u8 *message) {
    u32 pending = __atomic_load_n(&k60_full_format_desired, __ATOMIC_RELAXED);
    u32 tagged = message[0] == 5u && message[2] == 0u && message[3] == 0x40u &&
                 message[8] == FULL_FORMAT_SIZE && message[9] == 1u && !message[10] &&
                 !message[12] && !message[13] && !message[14] && !message[15] &&
                 !message[16] && !message[17] && message[18] == FULL_FORMAT_YUV &&
                 (message[19] == 0xa9u || message[19] == 0xaau);
    __atomic_store_n(&k60_full_format_desired,
                     (pending & ~7u) | (tagged ? message[19] - 0xa4u : 0u), __ATOMIC_RELEASE);
}

static u32 full_format_selected(void) {
    u32 snapshot = __atomic_load_n(&k60_full_format_snapshot, __ATOMIC_ACQUIRE);
    return profile_wh(snapshot) &&
           snapshot == __atomic_load_n(&k60_full_format_desired, __ATOMIC_ACQUIRE) ? snapshot : 0u;
}

static u32 qualified(void *c, void *out, u32 f5, u32 f6, u32 variant) {
    const u32 b = 0x11cf8b8u;
    u32 token = full_format_selected();
    if (!token) return 0;
    if ((uintptr_t)c != 0x11de450u || (uintptr_t)out != b + 0x1130u ||
        f5 || f6 || variant)
        return 0;
    if (word(c) != b || load((u32)(uintptr_t)c + 12) != b + 0xdc8u ||
        load((u32)(uintptr_t)c + 16) != b + 0x2520u ||
        load((u32)(uintptr_t)c + 92) != b + 0x4c70u)
        return 0;
    u32 kind = (load(b + 0x19f4u) >> 18) & 31u;
    return (kind == 7 || kind == 8) && !load(b + 0x254u) && !load(b + 0x1198u) &&
           load(b + 0x11a4u) == FULL_FORMAT_SIZE && !load(b + 0x1214u) &&
           *(volatile u8 *)0x143c8abu != 1 && load(b + 0x2554u) != 2 &&
           !*(volatile u8 *)(b + 0x4cb1u) && !*(volatile u16 *)0x143ca32u
           ? token : 0u;
}

u32 k60_full_output_selector(const u8 *source) {
    const u32 selector = word(source + 0x74u);
    if (k60_stream_mode(word(source)) &&
        word(source + 0x2cu) == (u32)(uintptr_t)k60_stream_execute &&
        word(source + 0x44u) == (u32)(uintptr_t)k60_stream_prepare)
        return 3u;
    return selector;
}

/*
 * Invoked via Thumb-2 trampoline k60_stream_select (src/hs58k_pipeline_hooks.S):
 * frame[0..5] = {r0(c), r1(a1), r2(a2), r3(f5), r12, lr}
 * frame[6..12] = {f6, variant, policy, a7, auxiliary, option, out}
 * Returns 1 if handled (result stored in frame[0]), or 0 to unconditionally
 * tail-call stock 0x0042feb5 with original SP, r7, lr=0x00a1e493, r0..r3, and
 * stack args intact (required by R356 Gate 8 provenance check at 0x00112a8e).
 */
int k60_stream_select_try(u32 *frame) {
    void *c = (void *)(uintptr_t)frame[0];
    u32 f5 = frame[3];
    u32 f6 = frame[6];
    u32 variant = frame[7];
    void *out = (void *)(uintptr_t)frame[12];
    struct hs58k_state *s = state();
    u32 epoch = 0;

    if ((uintptr_t)c != 0x11de450u || (uintptr_t)out != 0x11d09e8u)
        return 0;
    u32 token = qualified(c, out, f5, f6, variant);
    if (!s && token) s = initialize();
    if (token && s) {
        if (!claim(&s->preflight_lock)) {
            frame[0] = 0x8000880au;
            return 1;
        }
        if (s->k58_error) {
            fail(s, 0x88580000u | s->k58_error);
            preflight_unlock(s);
            frame[0] = 0x8000880au;
            return 1;
        }
        if (!any_slot_ready(s)) {
            u32 krc = k58_catalog_refresh(&s->k58_catalog);
            if (krc) {
                fail(s, 0x88580100u | krc);
                preflight_unlock(s);
                frame[0] = 0x8000880au;
                return 1;
            }
        }
        u32 rc = ((u32 (*)(u32, u32, u32, u32, u32, u32, u32, void *))0xa1c917u)(
            K58_MODE, f5, f6, 0x4394a9u, variant, 3, 1, out);
        if (word(out) == K58_MODE) {
            int reuse_same = any_slot_ready(s) && (mode_epoch(s) & 1u) &&
                             (s->format_token & 7u) == (token & 7u) &&
                             (s->active_token & 7u) == (token & 7u);
            s->format_plan = (u32)(uintptr_t)out;
            s->format_token = token;
            if (!reuse_same)
                s->diag.q_epoch = s->diag.channel_epoch = 0;
            __atomic_fetch_add(&s->diag.selected, 1u, __ATOMIC_RELAXED);
            *(u32 *)((u8 *)out + 0x44) = (u32)(uintptr_t)k60_stream_prepare;
            *(u32 *)((u8 *)out + 0x58) = (u32)(uintptr_t)k60_stream_clear;
            *(u32 *)((u8 *)out + 0x2c) = (u32)(uintptr_t)k60_stream_execute;
            if (!reuse_same) {
                epoch = (mode_epoch(s) & ~1u) + 2u;
                __atomic_store_n(&s->diag.mode_epoch, (epoch ? epoch : 2u) | 1u, __ATOMIC_RELEASE);
            }
        }
        preflight_unlock(s);
        frame[0] = rc;
        return 1;
    }

    if (s && ((mode_epoch(s) & 1u) || s->active_token || s->format_plan || s->format_token)) {
        if (!claim(&s->preflight_lock)) {
            frame[0] = 0x8000880au;
            return 1;
        }
        if (mode_epoch(s) & 1u) {
            epoch = (mode_epoch(s) & ~1u) + 2u;
            __atomic_store_n(&s->diag.mode_epoch, epoch, __ATOMIC_RELEASE);
        }
        if (!any_slot_ready(s))
            s->active_token = s->format_plan = s->format_token = 0;
        preflight_unlock(s);
    }
    return 0;
}

/* ---------------------------------------------------------------------------
 * 2. Family recipe build & RC Q/channels preflight
 * --------------------------------------------------------------------------- */
static struct k60_split5002_family *recipe(struct hs58k_state *s, const u8 *r) {
    if (k60_family_matches(&s->family, r) &&
        s->family.aspect[0] == load(0x123dcf4u) &&
        s->family.aspect[1] == load(0x123dcf8u))
        return &s->family;
    if (!claim(&s->build_lock))
        return 0;
    struct k60_split5002_family *f = 0;
    if (k60_family_matches(&s->family, r) &&
        s->family.aspect[0] == load(0x123dcf4u) &&
        s->family.aspect[1] == load(0x123dcf8u)) {
        f = &s->family;
    } else if (!s->family.publication || !any_slot_ready(s)) {
        f = &s->family;
        __atomic_store_n(&f->publication, 0u, __ATOMIC_RELEASE);
        k58_zero(f, sizeof(*f));
        f->publication = 1;
        for (u32 j = 0; j < 4096u; ++j) s->stack[j] = 0x5354414bu;
        u32 rc = k60_stage2_family_on_stack(f, r, s->stack + 4096);
        u32 j = 0;
        while (j < 4096u && s->stack[j] == 0x5354414bu) ++j;
        if (rc || j < 16u) {
            f->publication = 0;
            f = 0;
            fail(s, rc ? rc : 0x80008801u);
        }
    }
    __atomic_store_n(&s->build_lock, 0u, __ATOMIC_RELEASE);
    return f;
}

u32 k60_rc_prepare_target(const void *bundle) {
    if ((uintptr_t)bundle != 0x11de450u) return 0;
    u32 c = load((u32)(uintptr_t)bundle + 12);
    if (c != 0x11cf8b8u + 0xdc8u) return 0;
    u32 src = c + (load(c + 0x77cu) ? 0x20u : 0x6a8u);
    return k60_stream_mode(load(src)) && load(src + 0xcu) == 3u &&
           load(src + 0x14u) == 2u && load(src + 0x18u) == 2u && !load(src + 0x1cu) &&
           load(src + 0x2cu) == (u32)(uintptr_t)k60_stream_execute &&
           load(src + 0x44u) == (u32)(uintptr_t)k60_stream_prepare;
}

u32 k60_rc_prepare_bound(const void *bundle, void *q) {
    struct hs58k_state *s = state();
    if (!s) return 0x80008802u;
    u32 c = load((u32)(uintptr_t)bundle + 12);
    u32 src = c + (load(c + 0x77cu) ? 0x20u : 0x6a8u);
    u32 epoch = mode_epoch(s);
    if (!(epoch & 1u) || !claim(&s->preflight_lock)) return 0x80008802u;
    s->diag.q_epoch = 0;
    s->diag.channel_epoch = 0;
    u32 rc = 0x80008802u;
    if ((uintptr_t)q == c + 0xae4u) {
        struct k60_split5002_family *f = recipe(s, (const u8 *)(uintptr_t)(src + 0xf0));
        if (f) {
            rc = k60_split5002_prepare_rc_reuse(
                &f->pair, (const u8 *)(uintptr_t)(src + 0xf0),
                (const u8 *)(uintptr_t)src, bundle, q);
            if (!rc) {
                if (mode_epoch(s) != epoch) {
                    preflight_unlock(s);
                    return 0x80008802u;
                }
                s->source = src;
                k58_copy(s->mode_plan, (const void *)(uintptr_t)src, 104);
                k58_copy(s->mode_plan + 26, (const void *)(uintptr_t)(src + 0xf0u), 348);
                __atomic_store_n(&s->diag.first_error, 0u, __ATOMIC_RELEASE);
                s->diag.q_epoch = epoch;
                preflight_unlock(s);
                return 0;
            }
        }
    }
    preflight_unlock(s);
    fail(s, rc);
    return rc;
}

/* Chained with main's 0x44B8D0 (og_hot_wrap_446d7c): non-0x0882 delegates directly to 0x44B8D1! */
u32 k60_preflight_channels(void *bundle, void *channels) {
    struct hs58k_state *s = state();
    if (!s || !k60_rc_prepare_target(bundle))
        return ((u32 (*)(void *, void *))0x0044b8d1u)(bundle, channels);
    u32 epoch = mode_epoch(s);
    int locked = (epoch & 1u) && claim(&s->preflight_lock);
    u32 rc = ((u32 (*)(void *, void *))0x00446d7du)(bundle, channels);
    if (!locked) return rc;
    u32 c = load((u32)(uintptr_t)bundle + 12);
    u32 src = c + (load(c + 0x77cu) ? 0x20u : 0x6a8u);
    if (mode_epoch(s) == epoch && s->diag.q_epoch == epoch && s->source == src &&
        (uintptr_t)channels == c + 0xb34u && *(const u8 *)channels) {
        k58_copy(s->mode_geometry, (const void *)(uintptr_t)(c + 0xae4u), 80);
        k58_copy(s->mode_geometry + 20, channels, 128);
        s->diag.channel_epoch = epoch;
        s->active_token = s->format_token;
    }
    preflight_unlock(s);
    return rc;
}

/* ---------------------------------------------------------------------------
 * 3. Request prepare, active SplitEE binding, execute & clear
 * --------------------------------------------------------------------------- */
void *k60_stream_prepare(void *owner, u32 arg) {
    struct hs58k_state *s = state();
    u32 o = (u32)(uintptr_t)owner;
    int index = slot_index(o);
    if (s && index >= 0 && s->slots[index].ready) {
        fail(s, 0x8000880au);
        return (void *)(uintptr_t)(o + 0x460u);
    }
    if (s && !claim(&s->preflight_lock)) return (void *)(uintptr_t)(o + 0x460u);
    void *r = ((void *(*)(void *, u32))0x4311f1u)(owner, arg);
    if (!s || !k60_s2_live_slot(owner) || !k60_stream_mode(load(o + 0x4b8u))) {
        if (s) preflight_unlock(s);
        return r;
    }
    u32 epoch = mode_epoch(s);
    if (index < 0 || !(epoch & 1u) || s->diag.q_epoch != epoch || s->diag.channel_epoch != epoch) {
        preflight_unlock(s);
        return r;
    }
    struct hs58k_slot *slot = s->slots + index;
    k58_zero(slot, sizeof(*slot));
    u32 policy = load(o + 0x8f4u);
    u32 guard = (load(o + 0x11a0u) != 3u ? 2u : 0u) |
                (load(o + 0x1204u) != 2u || load(o + 0x1208u) != 2u ? 4u : 0u) |
                (*(const u8 *)(uintptr_t)(o + 0x618u) || *(const u8 *)(uintptr_t)(o + 0x619u) ? 8u : 0u) |
                (policy < 1u || policy > 3u ? 16u : 0u) |
                (*(const u8 *)(uintptr_t)(o + 0x11f6u) ? 32u : 0u) |
                (*(const u8 *)(uintptr_t)(o + 0x1226u) ? 64u : 0u);
    u32 c = 0x11cf8b8u + 0xdc8u;
    u32 src = c + (load(c + 0x77cu) ? 0x20u : 0x6a8u);
    u32 want_wh = k60_profile_plan_wh((const void *)(uintptr_t)src);
    if (s->source != src) guard |= 256u;
    if (!k58_equal(s->mode_plan, (const void *)(uintptr_t)src, 104)) guard |= 512u;
    if (!k58_equal(s->mode_plan + 26, (const void *)(uintptr_t)(o + 0x4bc), 348)) guard |= 1024u;
    if (!k58_equal(s->mode_plan + 26, (const void *)(uintptr_t)(src + 0xf0), 348)) guard |= 2048u;
    if (!k58_equal(s->mode_geometry, (const void *)(uintptr_t)(c + 0xae4), 80)) guard |= 4096u;
    if (!k58_equal(s->mode_geometry + 20, (const void *)(uintptr_t)(c + 0xb34), 128)) guard |= 8192u;
    if (!k60_family_matches(&s->family, (const u8 *)owner + 0x4bc)) guard |= 16384u;
    if (load(o + 376u) != 729u || load(c + 0xb3cu) != want_wh ||
        load(c + 0xb48u) != 2u || load(0x143c7c0u) != 729u)
        guard |= 32768u;
    if (mode_epoch(s) != epoch) {
        preflight_unlock(s);
        return r;
    }
    if (guard) {
        preflight_unlock(s);
        fail(s, 0x88040000u | guard);
        return r;
    }
    (void)((u32 (*)(u32, u32, u32))0xa1fae1u)(0x11de450u, 1u, o);
    slot->format_token = s->format_token;
    slot->first = epoch;
    __atomic_store_n(&slot->ready, 1u, __ATOMIC_RELEASE);
    preflight_unlock(s);
    return r;
}

u32 k60_terminal_active(u32 o) {
    struct hs58k_state *s = state();
    int index = slot_index(o);
    if (!s || index < 0 || !s->slots[index].ready) return 0;
    struct hs58k_slot *slot = s->slots + index;
    u32 cpsr, error;
    __asm__ volatile("mrs %0,cpsr" : "=r"(cpsr));
    if ((cpsr & 31u) != 31u || ++slot->bound != 1 ||
        !k60_family_matches(&s->family, (const u8 *)(uintptr_t)(o + 0x4bc))) {
        error = 0x80008806u;
    } else {
        u32 parent = ((u32 (*)(u32, u32))0x6c4d6bu)(0x12341d8, load(o + 0x8ec));
        u32 core = load(o + 0x8e8);
        if (!k60_s2_native_span((void *)(uintptr_t)parent, 0x11ccu) ||
            load(o + 0x8e0) != parent ||
            !k60_s2_native_span((void *)(uintptr_t)core, 0x398u)) {
            error = 0x80008807u;
        } else if (!*(const u8 *)(uintptr_t)(core + 0x394u)) {
            error = 0x80008808u;
        } else {
            error = k60_split5002_bind(&slot->scope, &s->family.pair,
                                       (void *)(uintptr_t)parent,
                                       (const u8 *)(uintptr_t)(o + 0x4bc));
        }
    }
    if (error) fail(s, error);
    return error;
}

static const struct k60_split5002_family *family(const u8 *r) {
    struct hs58k_state *s = state();
    u32 o = (u32)(uintptr_t)r - 0x4bc;
    int index = slot_index(o);
    return s && index >= 0 && s->slots[index].ready &&
           k60_s2_live_slot((void *)(uintptr_t)o) &&
           k60_stream_mode(load(o + 0x4b8)) &&
           k60_family_matches(&s->family, r) ? &s->family : 0;
}

u32 k60_stream_clear(void *owner) {
    struct hs58k_state *s = state();
    u32 o = (u32)(uintptr_t)owner;
    int i = slot_index(o);
    if (s && i >= 0 && s->slots[i].ready) {
        if (!claim(&s->preflight_lock)) return 0x80009201u;
        if (load(o + 4)) {
            fail(s, 0x80009201u);
            preflight_unlock(s);
            return 0x80009201u;
        }
        u32 r = ((u32 (*)(void *))0x431159u)(owner);
        k58_zero(s->slots + i, sizeof(s->slots[i]));
        if (!any_slot_ready(s) && !(mode_epoch(s) & 1u))
            s->active_token = s->format_plan = s->format_token = 0;
        preflight_unlock(s);
        return r;
    }
    return ((u32 (*)(void *))0x431159u)(owner);
}

u32 k60_stream_execute(u8 *w) {
    struct hs58k_state *s = state();
    u32 o = word(w), stage = w[39];
    int i = slot_index(o);
    if (!s || i < 0 || !k60_s2_live_slot((void *)(uintptr_t)o) || !k60_stream_mode(load(o + 0x4b8)))
        return 3;
    struct hs58k_slot *slot = s->slots + i;
    if (!slot->ready) {
        if (!stage) return 4;
        fail(s, 0x80009202u);
        return 3;
    }
    if (!slot->work) {
        if (stage) { fail(s, 0x80009202u); return 3; }
        if (slot->first != mode_epoch(s)) { slot->finished = 1; return 4; }
        slot->work = (u32)(uintptr_t)w;
    } else if (slot->work != (u32)(uintptr_t)w) {
        fail(s, 0x80009203u);
        return 3;
    }
    if (stage > 4 || slot->finished) { fail(s, 0x80009204u); return 3; }
    u32 r = ((u32 (*)(void *))0x4394a9u)(w);
    if (r == 4 || r == 5) slot->finished = 1;
    return r;
}

/* ---------------------------------------------------------------------------
 * 4. SplitEE controller query, cache keys, geometry & SubOut2/FOPD gate
 * --------------------------------------------------------------------------- */
int k60_stream_query(void *ctl, const u8 *r, u32 mode) {
    if (!r || !k60_stream_mode(word(r + 0x20)))
        return ((int (*)(void *, const void *, u32))0x6c9145u)(ctl, r, mode);
    const struct k60_split5002_family *f = family(r);
    u32 c = (u32)(uintptr_t)ctl;
    if (!f || (mode != 14u && mode != 26u) ||
        !k60_s2_native_span(ctl, 0x11ccu) ||
        load(c) != (mode == 14u ? 0xbf2784u : 0xbf2838u) ||
        load(c + 0x144u) != c + 0x6a8u)
        return 0;
    if (mode == 14u) {
        u32 child = load(c + 0x2ccu);
        if (!k60_s2_native_span((void *)(uintptr_t)child, 0x11ccu) || child == c ||
            load(child) != 0xbf2838u || load(child + 0x144u) != child + 0x6a8u)
            return 0;
    }
    k58_copy((u8 *)ctl + 0x6a8, f->pair.config[mode == 26u], K60_SPLIT_INLINE_SIZE);
    return 1;
}

u32 k60_preview_cache_key(const u8 *r, void *ctl) {
    const struct k60_split5002_family *f = family(r);
    u32 c = (u32)(uintptr_t)ctl;
    if (f && k60_s2_native_span(ctl, 0x11ccu) &&
        (load(c) == 0xbf2784u || load(c) == 0xbf2838u) &&
        load(c + 0x144u) == c + 0x6a8u)
        return (u32)(uintptr_t)f;
    return word(r + 0x20);
}

const void *k60_preview_ipl0_source(const u8 *c, const u8 *r) {
    const struct k60_split5002_family *f = family(r);
    if (f && k60_s2_native_span(c, K60_SPLIT_INLINE_SIZE)) {
        u32 kind = word(c);
        if (kind == 1u || kind == 2u) {
            for (u32 i = 0; i < 2u; ++i)
                if (k58_equal(c + 4u, f->pair.config[i] + 4u, 0x5dcu))
                    return f->pair.config[i] + 0x314u;
        }
    }
    return 0;
}

u32 k60_stream_prepare_geometry(const u8 *r, u32 split, u32 f0, u32 f1, u32 extra,
                                u16 *out, u16 *l, u16 *right, u32 *timing) {
    const struct k60_split5002_family *f = family(r);
    if (!f || f0 || f1)
        return ((u32 (*)(const void *, u32, u32, u32, u32, void *, void *, void *, void *))0x6c6227u)(
            r, split, f0, f1, extra, out, l, right, timing);
    u16 local[10];
    if (!out) out = local;
    k60_family_geometry(f, 0x48, out, l, right);
    *timing = ((u32 (*)(u32, u32, u32, u32, u32))0x6c9a81u)(
        out[4] >> 2, word(r + 0x30), load(0x123dcf0u), extra, 1);
    return 0;
}

u32 k60_preview_nrv_geometry(u32 mode, u32 split, u32 f0, u32 f1, u16 *out, const u8 *o) {
    const struct k60_split5002_family *f = family(o + 0x4bc);
    if (!f || !k60_stream_mode(mode) || f0 || f1)
        return ((u32 (*)(u32, u32, u32, u32, void *))0x6c618du)(mode, split, f0, f1, out);
    k60_family_geometry(f, 0x128, out, 0, 0);
    return 0;
}

u32 k60_stream_subout2(u32 o) {
    u32 yes = family((const u8 *)(uintptr_t)(o + 0x4bc)) != 0;
    struct hs58k_state *s = state();
    if (yes && s) {
        u32 isolate = load(o + 0x15ccu) != 2u || load(o + 0x15d0u) != 3u;
        if (isolate)
            __atomic_fetch_add(&s->diag.subout2_iso, 1u, __ATOMIC_RELAXED);
        return isolate;
    }
    return yes;
}

/* ---------------------------------------------------------------------------
 * 5. Multi-output YC metadata filter & writers (0x0882 only)
 * --------------------------------------------------------------------------- */
static int k60_yc_unit_allowed(u32 unit) {
    return unit == 661u || unit == 662u || unit == 729u ||
           unit == 1086u || unit == 1087u ||
           unit == 1219u || unit == 1220u || unit == 1274u;
}

static u32 k60_yc_required_bytes(u32 pw, u32 ph, u32 comp, u32 bitdepth) {
    u32 aw = (pw + 63u) & ~63u;
    u32 px = aw * ph;
    if (comp == 1u) return px;
    if (comp == 2u) return px + (px >> 2);
    if (comp == 3u) return px + (px >> 1);
    if (comp == 4u) return px << 1;
    return bitdepth ? (px + ((px * 3u) >> 1)) : (px << 1);
}

static int k60_pin_published(u32 pin) {
    u32 metadata = 0x11de7d0u + 72u * pin;
    return load(0x1451710u + 4u * pin) == 2u &&
           load(metadata) != 0u &&
           load(metadata + 4u) != 0xffffffffu &&
           *(const volatile u8 *)(uintptr_t)(metadata + 28u) == 1u;
}

u32 k60_metadata_filter(u32 o, u32 caller, u32 kind, const u32 *args) {
    struct hs58k_state *s = state();
    if ((caller != 0x43a735u && caller != 0x44414fu) || !s || kind > 2u ||
        !k60_s2_native_span((void *)(uintptr_t)o, 0x1608) ||
        !k60_stream_mode(load(o + 0x4b8)) || load(o + 0x11a0) != 3 ||
        load(o + 0x1204) != 2 || load(o + 0x1208) != 2 ||
        !k60_family_matches(&s->family, (const u8 *)(uintptr_t)(o + 0x4bc)))
        return 0;

    int slot_id = slot_index(o);
    if (slot_id < 0 || !__atomic_load_n(&s->slots[slot_id].ready, __ATOMIC_ACQUIRE))
        return 0;

    u32 sp = (u32)(uintptr_t)args + 56u;
    u32 index = kind == 2u ? 4u : args[0];
    u32 config = kind == 2u ? args[0] : args[2];
    if (kind == 0u) *(u8 *)(uintptr_t)(sp + 39u) = 0;
    if (config != sp + 40u || (kind == 0u && args[3] != sp + 39u))
        return 1;

    u32 desc = load(config + 20u);
    u32 mapped = index < 4u ? load(o + 0x320u + 4u * index) : 4u;
    if ((kind != 2u && (index >= 4u || mapped >= 4u || desc != o + 0x180u + 112u * mapped)) ||
        (kind == 2u && desc != o + 0x3d0u))
        return 1;

    u32 want_wh = profile_wh(s->slots[slot_id].format_token);
    if (kind != 2u && index == 0u && !(sp & 7u) &&
        sp >= 0x2c00000u && sp <= 0x2d00000u - 0x150u) {
        __atomic_fetch_add(&s->diag.main_seen, 1u, __ATOMIC_RELAXED);
        if (mapped == 0u && args[1] == 0x11de450u &&
            load(desc) != 0xffffffffu && (load(desc + 4u) & 0xffffu) == 1u &&
            load(desc + 8u) == 729u && load(desc + 24u) == 13271040u &&
            (load(desc + 16u) || load(desc + 20u)) && !(load(desc + 16u) & 7u) &&
            load(config + 0x44u) == want_wh && load(config + 0x4cu) == want_wh &&
            load(config + 0x54u) == 2u && load(config + 0x58u) == 1u && load(config + 0x84u)) {
            __atomic_fetch_add(&s->diag.main_eligible, 1u, __ATOMIC_RELAXED);
            return 2;
        }
    }

    if (kind == 1u && index >= 1u && index <= 3u &&
        args[1] == 0x11de450u && !(sp & 7u) &&
        sp >= 0x2c00000u && sp <= 0x2d00000u - 0x150u &&
        load(desc) != 0xffffffffu && (load(desc + 4u) & 0xffffu) == 1u &&
        k60_yc_unit_allowed(load(desc + 8u)) &&
        (load(desc + 16u) || load(desc + 20u)) && !(load(desc + 16u) & 7u) &&
        load(config + 0x84u)) {
        u32 comp = load(config + 0x54u);
        u32 bitdepth = load(config + 0x58u);
        u32 pwh = load(config + 0x44u);
        u32 pw = pwh & 0xffffu, ph = pwh >> 16;
        u32 cap = load(desc + 24u);
        if (comp <= 4u && bitdepth <= 1u &&
            pwh == load(config + 0x4cu) &&
            pw > 0u && pw <= 3840u && ph > 0u && ph <= 2560u &&
            cap <= 33554432u &&
            cap >= k60_yc_required_bytes(pw, ph, comp, bitdepth))
            return 2;
    }
    return 1;
}

static u32 native_main_yc_writer(u32 context, u32 *config) {
    const u32 descriptor = config[5];
    if (!load(0x1451710u)) return 0;
    struct hs58k_state *s = state();
    if (s) __atomic_store_n(&s->diag.main_write_rc, 1u, __ATOMIC_RELAXED);

    const u8 *source = (const u8 *)(uintptr_t)config[47];
    if (!k60_s2_native_span(source, 234u)) return 0;
    if (source[5] && source[7]) {
        const u32 timing = load(context + 0x40u);
        if (!k60_s2_native_span((const void *)(uintptr_t)load(context + 12u), 0xa4eu))
            return 0;
        if (timing != 0xfb4104u && timing != 0xfb431cu)
            return 0;
    }
    if (s) __atomic_store_n(&s->diag.main_write_rc, 2u, __ATOMIC_RELAXED);

    u32 reference[20];
    k58_zero(reference, sizeof(reference));
    reference[0] = 0xffffffffu;
    if (((u32 (*)(void *, u32, u32, u32))0xa328c9u)(reference, descriptor, 1u, 5u))
        return 0;

    u8 transferred = 0;
    u32 result = 0;
    if (reference[0] != 0xffffffffu &&
        reference[1] == load(descriptor + 4u) &&
        reference[2] == load(descriptor + 8u) &&
        k58_equal(reference + 4u, (const void *)(uintptr_t)(descriptor + 16u), 12u)) {
        const u32 auxiliary = config[35];
        config[5] = (u32)(uintptr_t)reference;
        config[35] = 0;
        transferred = 1;
        result = ((u32 (*)(u32, u32, const u32 *, u8 *))0x13ca79u)(0u, context, config, &transferred);
        config[35] = auxiliary;
        config[5] = descriptor;
    }
    if (!transferred)
        ((u32 (*)(void *, u32))0xa329a3u)(reference, 5u);
    if (s) {
        __atomic_store_n(&s->diag.main_write_rc, transferred ? 4u : 3u, __ATOMIC_RELAXED);
        if (transferred)
            __atomic_fetch_add(&s->diag.main_submitted, 1u, __ATOMIC_RELAXED);
    }
    return result;
}

u32 k60_native_preview_yc_writer(u32 pin, u32 context, u32 *config) {
    if (pin == 0u)
        return native_main_yc_writer(context, config);
    if (pin >= 4u || !load(0x1451710u + 4u * pin))
        return 0;
    struct hs58k_state *s = state();
    if (s) __atomic_fetch_add(&s->diag.preview_pins, 1u, __ATOMIC_RELAXED);

    u8 copy_flag = 0;
    u32 rc = ((u32 (*)(u32, u32, const u32 *, u8 *))0x13ca79u)(pin, context, config, &copy_flag);
    for (u32 earlier = 0u; earlier < pin; ++earlier)
        if (k60_pin_published(earlier)) return rc;
    if (k60_pin_published(pin))
        k60_preview_master_timing(config);
    return rc;
}

/* 0x449902: force full mode rebuild when switching between 5.8K->4K and 5.8K->HD. */
u32 k60_mode_plans_equivalent_impl(const u8 *active, const u8 *working) {
    u32 eq = ((u32 (*)(const u8 *, const u8 *))0xa1e49bu)(active, working);
    if (eq && k60_stream_mode(word(active)) && word(working) == word(active)) {
        struct hs58k_state *s = state();
        if (s && s->format_token && (s->format_token & 7u) != (s->active_token & 7u))
            return 0u;
    }
    return eq;
}

const void *k58_zaf_sgc_table_ptr(void) {
    struct hs58k_state *s = state();
    if (!s || s->k58_error || !__atomic_load_n(&s->k58_catalog.zaf_sgc_valid, __ATOMIC_ACQUIRE))
        return 0;
    return s->k58_catalog.zaf_sgc_table;
}

/* ---------------------------------------------------------------------------
 * 6. 0x0882 1:1 SplitEE DDX (private indices 27/28, attr=0, rm=1, zero scratch)
 * + shared DDX helpers reused by og_cp_ddx.c in cp_ext_res.elf
 * --------------------------------------------------------------------------- */
__attribute__((noinline))
u32 cp_ddx_dma_upper(u32 points) {
    u32 logical = ((points + 1u) * 4u + 7u) & ~7u;
    return (logical + 15u) & ~15u;
}
__attribute__((noinline))
int cp_ddx_object_ready(u32 a) {
    const volatile u32 *o = (const volatile u32 *)(uintptr_t)a;
    return (o[0x20e8u / 4u] == 0u && o[4] > 0u && o[4] <= 25u && o[5] > 0u && o[5] <= 300u) ? 1 : 0;
}
__attribute__((noinline))
int cp_ddx_span_in_dma(u32 addr, u32 len) {
    return (len <= 2u * DDX_MAX_TABLE_BYTES && addr >= DDX_DMA_LO && addr <= DDX_DMA_HI - len) ? 1 : 0;
}
__attribute__((noinline))
int cp_ddx_read_idx0(u32 obj_addr, int allow_empty, u32 *out_ptr, u32 *out_len) {
    const volatile u32 *o = (const volatile u32 *)(uintptr_t)obj_addr;
    u32 ptr = o[2], off = o[2424u / 4u], len = o[2428u / 4u];
    if (off != 0u || (len & 7u) || len > DDX_MAX_TABLE_BYTES) return 0;
    if (len == 0u) {
        if (!allow_empty) return 0;
        *out_ptr = 0u; *out_len = 0u;
        return 1;
    }
    if ((ptr & 3u) || !cp_ddx_span_in_dma(ptr, len)) return 0;
    *out_ptr = ptr; *out_len = len;
    return 1;
}
static int ddx_read_sources(u32 ptr[2], u32 len[2]) {
    if (!cp_ddx_object_ready(K58_DDX_FACTORY_OBJ) || !cp_ddx_object_ready(K58_DDX_USER_OBJ)) return 1;
    if (!cp_ddx_read_idx0(K58_DDX_FACTORY_OBJ, 0, &ptr[0], &len[0]) ||
        !cp_ddx_read_idx0(K58_DDX_USER_OBJ, 1, &ptr[1], &len[1]))
        return 2;
    return 0;
}

static int k58_ddx_scan_or_emit(const u32 *src, u32 bytes, const struct k58_ddx_window *w,
                                u32 *dst, u32 capacity, struct k58_ddx_table *meta, u32 *out_words) {
    if ((bytes & 7u) || bytes > DDX_MAX_TABLE_BYTES || (bytes && (!src || ((uintptr_t)src & 3u))))
        return -1;
    if (dst && (((uintptr_t)dst & 15u) || !meta)) return -1;
    u32 x0 = (u32)w->x, y0 = (u32)w->y, x1 = x0 + w->w, y1 = y0 + w->h;
    u32 bx0 = x0 >> 2, bx_end = (x1 + 3u) >> 2;
    u32 tail_mask = (x1 & 3u) ? ((1u << (x1 & 3u)) - 1u) : 15u;
    u32 n = 0, previous = 0, have = 0, ended = (bytes == 0u);
    for (u32 i = 0; i < bytes / 4u; i++) {
        u32 v = src[i], block = v & 0xfffffff0u;
        if (v == DDX_END) { ended = 1u; continue; }
        if (ended || !(v & 15u) || (v & 0xc0000000u) || (have && block <= previous)) return -2;
        previous = block; have = 1u;
        u32 y = (v >> 16) & 0x3fffu, bx = (v >> 4) & 0xfffu;
        if (y >= 4688u || bx * 4u >= 7032u) return -2;
        if (y < y0 || y >= y1 || bx < bx0 || bx >= bx_end) continue;
        u32 mask = v & 15u;
        if (bx + 1u == bx_end) mask &= tail_mask;
        if (!mask) continue;
        if (n >= DDX_MAX_POINTS) return -3;
        if (dst) {
            if ((n + 1u) * 4u > capacity) return -4;
            dst[n] = ((y - y0) << 16) | ((bx - bx0) << 4) | mask;
        }
        n++;
    }
    if (!ended) return -2;
    if (out_words) *out_words = n;
    if (dst) {
        u32 logical = ((n + 1u) * 4u + 7u) & ~7u;
        u32 dma = (logical + 15u) & ~15u;
        if (dma > capacity || dma > DDX_MAX_TABLE_BYTES) return -4;
        for (u32 i = n; i < dma / 4u; i++) dst[i] = DDX_END;
        meta->ptr = (u32)(uintptr_t)dst;
        meta->logical = logical;
        meta->dma = dma;
    }
    return 0;
}

static void k58_ddx_build_side_once(struct k58_ddx_runtime *rt, u32 side_idx,
                                    const struct k58_ddx_window *w) {
    struct k58_ddx_side *s = &rt->side[side_idx];
    u32 expected = K58_DDX_STATE_UNINIT;
    if (!__atomic_compare_exchange_n(&s->build_state, &expected,
                                     K58_DDX_STATE_BUILDING, 0,
                                     __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE))
        return;
    u32 epoch0 = __atomic_load_n(&rt->inval_epoch, __ATOMIC_ACQUIRE);
    u32 err = 0;
    void *out_mem = 0;
    u32 ptr[2] = { 0, 0 }, len[2] = { 0, 0 }, cap[2] = { 0, 0 };
    err = (u32)ddx_read_sources(ptr, len);
    if (err) goto fail;
    for (u32 k = 0; k < 2u; k++) {
        u32 n = 0;
        if (k58_ddx_scan_or_emit((const u32 *)(uintptr_t)ptr[k], len[k], w, 0, 0, 0, &n) != 0) {
            err = 3u; goto fail;
        }
        cap[k] = cp_ddx_dma_upper(n);
    }
    u32 total_cap = cap[0] + cap[1];
    if (total_cap > DDX_MAX_TABLE_BYTES) { err = 4u; goto fail; }
    out_mem = k60_native_alloc(total_cap + 16u);
    if (!out_mem) { err = 5u; goto fail; }
    u32 out_base = ((u32)(uintptr_t)out_mem + 15u) & ~15u;
    if (!cp_ddx_span_in_dma(out_base, total_cap) ||
        (len[0] && !(out_base + total_cap <= ptr[0] || ptr[0] + len[0] <= out_base)) ||
        (len[1] && !(out_base + total_cap <= ptr[1] || ptr[1] + len[1] <= out_base))) {
        err = 6u; goto fail;
    }
    struct k58_ddx_table tmp[2];
    u32 dst_cur = out_base;
    for (u32 k = 0; k < 2u; k++) {
        int rc = k58_ddx_scan_or_emit((const u32 *)(uintptr_t)ptr[k], len[k], w,
                                      (u32 *)(uintptr_t)dst_cur, cap[k], &tmp[k], 0);
        if (rc != 0) { err = 0x10u | (u32)(-rc); goto fail; }
        dst_cur += tmp[k].dma;
    }
    u32 total_dma = tmp[0].dma + tmp[1].dma;
    u32 ptr2[2] = { 0, 0 }, len2[2] = { 0, 0 };
    if (__atomic_load_n(&rt->inval_epoch, __ATOMIC_ACQUIRE) != epoch0 ||
        ddx_read_sources(ptr2, len2) != 0 ||
        ptr2[0] != ptr[0] || len2[0] != len[0] || ptr2[1] != ptr[1] || len2[1] != len[1]) {
        err = 7u; goto fail;
    }
    ((void (*)(u32, u32))0x56ded8u)(out_base, total_dma);
    s->raw_alloc = (u32)(uintptr_t)out_mem;
    s->dma_bytes = total_dma;
    s->win = *w;
    s->table[0] = tmp[0];
    s->table[1] = tmp[1];
    __asm__ volatile("dmb sy" ::: "memory");
    u32 building = K58_DDX_STATE_BUILDING;
    if (!__atomic_compare_exchange_n(&s->build_state, &building,
                                     K58_DDX_STATE_READY, 0,
                                     __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
        err = 7u; s->raw_alloc = 0; s->dma_bytes = 0; goto fail;
    }
    return;
fail:
    if (out_mem) k60_native_free(out_mem);
    rt->last_err = err;
    __atomic_store_n(&s->build_state, K58_DDX_STATE_DISABLED, __ATOMIC_RELEASE);
}

void k58_ddx_try_select(struct k58_ddx_desc *d, const u8 *info, const struct k58_ddx_window *w) {
    if (!d || !info || !w) return;
    if (info[0] != 0x82u || info[1] != 0x08u || info[2] || info[3]) return;
    u32 side = info[4];
    if (side != 1u && side != 2u) return;
    if (((d->key >> 8) & 0xfffu) != 300u || (d->key >> 20) != 300u || d->len[0] || d->len[1]) return;
    if (w->x < 0 || w->y < 0 || !w->w || !w->h || (w->x & 3) ||
        (u32)w->x + w->w > 7032u || (u32)w->y + w->h > 4688u)
        return;
    if (!cp_ddx_object_ready(K58_DDX_FACTORY_OBJ) || !cp_ddx_object_ready(K58_DDX_USER_OBJ)) return;
    struct hs58k_state *st_all = state();
    if (!st_all) return;
    struct k58_ddx_runtime *rt = &st_all->ddx_58k;
    struct k58_ddx_side *s = &rt->side[side - 1u];
    u32 st = __atomic_load_n(&s->build_state, __ATOMIC_ACQUIRE);
    if (st == K58_DDX_STATE_UNINIT) {
        k58_ddx_build_side_once(rt, side - 1u, w);
        st = __atomic_load_n(&s->build_state, __ATOMIC_ACQUIRE);
    }
    if (st != K58_DDX_STATE_READY) return;
    if (s->win.x != w->x || s->win.y != w->y || s->win.w != w->w || s->win.h != w->h) return;
    u32 idx = 26u + side; /* private key indices 27/28 */
    d->key = (idx << 20) | (idx << 8) | (d->key & 255u);
    d->ptr[0] = s->table[0].ptr; d->len[0] = s->table[0].logical;
    d->ptr[1] = s->table[1].ptr; d->len[1] = s->table[1].logical;
    d->attr = 0u;
    d->x = (u16)w->x; d->y = (u16)w->y; d->w = w->w; d->h = w->h;
    d->rm = 1u;
    __atomic_fetch_add(&rt->select_hits, 1u, __ATOMIC_RELAXED);
}

void k58_ddx_invalidate_obj(u32 obj) {
    if (obj != K58_DDX_FACTORY_OBJ && obj != K58_DDX_USER_OBJ) return;
    struct hs58k_state *st_all = state();
    if (!st_all) return;
    struct k58_ddx_runtime *rt = &st_all->ddx_58k;
    __atomic_fetch_add(&rt->inval_epoch, 1u, __ATOMIC_SEQ_CST);
    for (u32 i = 0; i < 2u; i++) {
        u32 st = __atomic_load_n(&rt->side[i].build_state, __ATOMIC_ACQUIRE);
        if (st == K58_DDX_STATE_READY || st == K58_DDX_STATE_BUILDING)
            __atomic_store_n(&rt->side[i].build_state, K58_DDX_STATE_DISABLED, __ATOMIC_RELEASE);
    }
    __asm__ volatile("dmb sy" ::: "memory");
}
