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

/* Token 5 (0xA9): 5.8K -> 4K (3840x2160); Token 6 (0xAA): 5.8K -> HD (1920x1080);
 * Token 7 (0xAB): S35 4K 3:2 (3840x2560, 0x0822, PAL 50p);
 * Token 9 (0xAC): 3.2K 100p (3200x1792, 0x5220, PAL 100p). */
static u32 profile_wh(u32 token) {
    u32 code = token & 15u;
    if (code == 5u) return 0x08700f00u;
    if (code == 6u) return 0x04380780u;
    if (code == 7u) return 0x0a000f00u;
    if (code == 9u) return 0x07000c80u;
    return 0u;
}

/* Dynamically register 3.2K 100p (3200x1792) or S35 4K 3:2 (3840x2560) in RW RAM STP
 * picture table slot [15] (0x0100C454 + r10*0x300 + 15*0x30, r10=0..6) with (1,1,0,1)
 * superset flags, preserving stock [0..12], R356 [13..14], and zero ROM CP_DATA edits.
 * Fixes the v6.99 OG -> 3.2K 100p slot [15] clobber bug simultaneously. */
static __attribute__((noinline)) void k60_ensure_stp_slot15(u32 wh) {
    if (wh != 0x07000c80u && wh != 0x0a000f00u)
        return;
    u32 dst_addr = 0x0100c454u + 15u * 48u;
    if (load(dst_addr) == wh && load(dst_addr + 8u) == 0x00010001u)
        return;
    u32 w5 = (wh >> 4) & 0x0fff0fffu;
    u32 h = wh >> 16;
    u32 w7 = ((h & 0xff00u) << 8) | ((h & 0x3fc0u) << 2) | ((wh >> 6) & 0xffu);
    u32 w8 = (w5 & 0xffff0000u) - 0x0000fffcu;
    for (u32 r10 = 0u; r10 < 7u; ++r10, dst_addr += 0x300u) {
        k58_copy((void *)(uintptr_t)dst_addr,
                 (const void *)(uintptr_t)(dst_addr - 9u * 48u), 48u);
        volatile u32 *dst = (volatile u32 *)(uintptr_t)dst_addr;
        dst[0] = wh;
        dst[1] = wh;
        dst[2] = 0x00010001u; /* allow_1ip=1, allow_2ip=1 */
        dst[3] = 0x00010000u; /* allow_3ip=0, allow_4ip=1 */
        dst[4] = 5u;          /* 2-stripe */
        dst[5] = w5;
        dst[7] = w7;
        dst[8] = w8;
    }
    __asm__ volatile("dsb sy" ::: "memory");
}

u32 k60_profile_plan_wh(const void *plan) {
    struct hs58k_state *s = state();
    u32 p = (u32)(uintptr_t)plan;
    if (!s || !s->format_plan ||
        (p != s->format_plan && p != 0x11d06a0u && p != 0x11d0d28u &&
         p != (u32)(uintptr_t)s->mode_plan))
        return 0;
    u32 mode = word(plan);
    if (!k60_stream_mode(mode) ||
        load(p + 0x2cu) != (u32)(uintptr_t)k60_stream_execute ||
        load(p + 0x44u) != (u32)(uintptr_t)k60_stream_prepare)
        return 0;
    if (mode == K822_MODE)  return 0x0a000f00u;
    if (mode == K5220_MODE) return 0x07000c80u;
    u32 tok = (p == s->format_plan)
                  ? __atomic_load_n(&s->format_token, __ATOMIC_ACQUIRE)
                  : (__atomic_load_n(&s->active_token, __ATOMIC_ACQUIRE)
                         ? __atomic_load_n(&s->active_token, __ATOMIC_ACQUIRE)
                         : __atomic_load_n(&s->format_token, __ATOMIC_ACQUIRE));
    return profile_wh(tok);
}

u32 k60_profile_rc_plan_wh(const void *plan) {
    u32 wh = k60_profile_plan_wh(plan);
    if (wh)
        k60_ensure_stp_slot15(wh);
    return wh;
}

u32 k60_profile_output_wh(const void *plan, u32 offset, const u8 *table) {
    u32 wh = k60_profile_plan_wh(plan);
    if (wh) {
        k60_ensure_stp_slot15(wh);
        return wh;
    }
    return word(table + offset);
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
 * 1. Format selection (0xA9=5.8K->4K, 0xAA=5.8K->HD, 0xAB=S35 4K 3:2, 0xAC=3.2K 100p)
 * --------------------------------------------------------------------------- */
void k60_full_format_commit(const u8 *message) {
    u32 pending = __atomic_load_n(&k60_full_format_desired, __ATOMIC_RELAXED);
    u32 z = message[2] | message[10];
    for (u32 i = 12u; i < 18u; ++i) z |= message[i];
    u32 tag = message[19];
    u32 base_ok = message[0] == 5u && message[3] == 0x40u &&
                  message[8] == FULL_FORMAT_SIZE && !z &&
                  message[18] == FULL_FORMAT_YUV;
    u32 code = 0u;
    if (base_ok) {
        if (message[9] == 1u && tag >= 0xa9u && tag <= 0xabu)
            code = tag - 0xa4u;
        else if (message[9] == 6u && tag == 0xacu)
            code = 9u;
    }
    __atomic_store_n(&k60_full_format_desired,
                     (pending & ~15u) | code, __ATOMIC_RELEASE);
}

static u32 full_format_selected(void) {
    u32 snapshot = __atomic_load_n(&k60_full_format_snapshot, __ATOMIC_ACQUIRE);
    return profile_wh(snapshot) &&
           snapshot == __atomic_load_n(&k60_full_format_desired, __ATOMIC_ACQUIRE) ? snapshot : 0u;
}

static __attribute__((noinline)) u32 qualified_ctx(void *c, u32 f5, u32 f6, u32 variant) {
    const u32 b = 0x11cf8b8u;
    if ((uintptr_t)c != 0x11de450u || f5 || f6)
        return 0;
    const volatile u32 *cp = (const volatile u32 *)c;
    const volatile u32 *bp = (const volatile u32 *)(uintptr_t)b;
    if (cp[0] != b || cp[3] != b + 0xdc8u || cp[4] != b + 0x2520u || cp[23] != b + 0x4c70u)
        return 0;
    u32 kind = (bp[0x19f4u / 4u] >> 18) & 31u;
    if ((kind != 7u && kind != 8u) || bp[0x11a4u / 4u] != FULL_FORMAT_SIZE ||
        bp[0x1214u / 4u] || *(volatile u8 *)0x143c8abu == 1u ||
        *(volatile u8 *)(b + 0x4cb1u) || *(volatile u16 *)0x143ca32u)
        return 0;
    u32 token = full_format_selected();
    if (!token && bp[0x1198u / 4u] == 5u) {
        /* WBI warm resume: CP restores (size=3, rate=5) before AP sends 0x4000 (0xAC). */
        token = 9u;
    }
    if (!token)
        return 0;
    if ((token & 15u) == 9u) {
        return (bp[0x1198u / 4u] == 5u && variant <= 1u) ? token : 0u;
    }
    /* Main 6.17 (#1209): Mirror token 9 (variant <= 1u) for S35 4K 3:2 (token 7, 0xAB),
     * because 0x00a1e37c passes variant = (bp[+0x254] != 0) ? 1 : 0, which previously made
     * !variant short-circuit and defeat the 6.13 !bp[+0x254] exemption on stale 4K 50p crop
     * (e.g. XAVC S-I 4K 50p -> HS S35 4K 3:2). Keep !variant && !bp[+0x254] strictly
     * enforced for 5.8K FF (K58_MODE, token 5/6). */
    if ((token & 15u) == 7u) {
        return (variant <= 1u && bp[0x1198u / 4u] == 0u && bp[0x2554u / 4u] != 2u) ? token : 0u;
    }
    return !variant && !bp[0x254u / 4u] && bp[0x1198u / 4u] == 0u && bp[0x2554u / 4u] != 2u ? token : 0u;
}

static __attribute__((noinline)) u32 build_plan(u32 code, u32 f5, u32 f6, u32 variant, void *out) {
    u32 selected_mode = (code == 9u) ? K5220_MODE : (code == 7u ? K822_MODE : K58_MODE);
    u32 exec = (selected_mode == K5220_MODE) ? 0x4331c5u : 0x4394a9u;
    u32 meta = (selected_mode == K5220_MODE) ? 4u : 3u;
    if (selected_mode != K58_MODE) variant = 0u;
    return ((u32 (*)(u32, u32, u32, u32, u32, u32, u32, void *))0xa1c917u)(
        selected_mode, f5, f6, exec, variant, meta, 1, out);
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
 *   frame[0..5] = {r0(c), r1(a1), r2(a2), r3(f5), r12, lr}
 *   frame[6..12] = {f6, variant, policy, a7, auxiliary, option, out}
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

    if ((uintptr_t)c != 0x11de450u || (uintptr_t)out != 0x11d09e8u) {
        /* Stack-output mode-plan probe (e.g. 20ms streaming loop SP+0xF8): build a
         * read-only plan via 0xa1c917 without mutating state or vtable hooks. */
        if ((uintptr_t)c == 0x11de450u && out && s && !s->k58_error) {
            u32 token = qualified_ctx(c, f5, f6, variant);
            if (token) {
                frame[0] = build_plan(token & 15u, f5, f6, variant, out);
                return 1;
            }
        }
        return 0;
    }
    u32 token = qualified_ctx(c, f5, f6, variant);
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
        u32 code = token & 15u;
        u32 rc = build_plan(code, f5, f6, variant, out);
        if (k60_stream_mode(word(out))) {
            int reuse_same = any_slot_ready(s) && (mode_epoch(s) & 1u) &&
                             (s->format_token & 15u) == code &&
                             (s->active_token & 15u) == code;
            s->format_plan = (u32)(uintptr_t)out;
            __atomic_store_n(&s->format_token, token, __ATOMIC_RELEASE);
            if (!any_slot_ready(s))
                __atomic_store_n(&s->active_token, token, __ATOMIC_RELEASE);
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
        if (!any_slot_ready(s)) {
            __atomic_store_n(&s->active_token, 0u, __ATOMIC_RELEASE);
            s->format_plan = 0u;
            __atomic_store_n(&s->format_token, 0u, __ATOMIC_RELEASE);
        }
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
    u32 want_meta = (load(src) == K5220_MODE) ? 4u : 3u;
    return k60_stream_mode(load(src)) && load(src + 0xcu) == want_meta &&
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
            u32 old_active = __atomic_load_n(&s->active_token, __ATOMIC_ACQUIRE);
            __atomic_store_n(&s->active_token,
                             __atomic_load_n(&s->format_token, __ATOMIC_ACQUIRE),
                             __ATOMIC_RELEASE);
            rc = k60_split5002_prepare_rc_reuse(
                &f->pair, (const u8 *)(uintptr_t)(src + 0xf0),
                (const u8 *)(uintptr_t)src, bundle, q);
            if (!rc) {
                if (mode_epoch(s) != epoch) {
                    __atomic_store_n(&s->active_token, old_active, __ATOMIC_RELEASE);
                    preflight_unlock(s);
                    return 0x80008802u;
                }
                s->source = src;
                k58_copy(s->mode_plan, (const void *)(uintptr_t)src, 104);
                k58_copy(s->mode_plan + 26, (const void *)(uintptr_t)(src + 0xf0u), 348);
                if (load(src) == K5220_MODE)
                    k58_copy((void *)0x011cf578u, q, 80u);
                __atomic_store_n(&s->diag.first_error, 0u, __ATOMIC_RELEASE);
                s->diag.q_epoch = epoch;
                preflight_unlock(s);
                return 0;
            }
            __atomic_store_n(&s->active_token, old_active, __ATOMIC_RELEASE);
        }
    }
    preflight_unlock(s);
    fail(s, rc);
    return rc;
}

/* Chained with main's 0x44B8D0 (og_hot_wrap_446d7c): non-SplitEE delegates directly to 0x44B8D1! */
u32 k60_preflight_channels(void *bundle, void *channels) {
    struct hs58k_state *s = state();
    if (!s || !k60_rc_prepare_target(bundle))
        return ((u32 (*)(void *, void *))0x0044b8d1u)(bundle, channels);
    u32 epoch = mode_epoch(s);
    int locked = (epoch & 1u) && claim(&s->preflight_lock);
    u32 k32_p3_saved[3] = { 0u, 0u, 0u };
    u32 k32_p3_ov = 0u;
    u32 c_pre = 0u;
    if (locked && profile_wh(s->format_token) == 0x07000c80u) {
        c_pre = load((u32)(uintptr_t)bundle + 12);
        if ((uintptr_t)channels == c_pre + 0xb34u && s->diag.q_epoch == epoch &&
            load(c_pre + 0xb2cu) == 0x07000c80u) {
            /* 3.2K 100p (0x5220): deduplicate inactive Pin 3 to 1920x1080 so it never steals
             * 7.00 MiB unit 1274 buffers from Main Pin 0. */
            volatile u32 *p3 = (volatile u32 *)(uintptr_t)(c_pre + 0xc10u);
            if (p3[0] == 0u && load(0x1451710u + 12u) == 0u) {
                k32_p3_saved[0] = p3[0];
                k32_p3_saved[1] = p3[1];
                k32_p3_saved[2] = p3[2];
                p3[0] = 1u;
                p3[1] = 1920u;
                p3[2] = 1080u;
                k32_p3_ov = 1u;
            }
        }
    }
    u32 rc = ((u32 (*)(void *, void *))0x00446d7du)(bundle, channels);
    if (k32_p3_ov) {
        volatile u32 *p3 = (volatile u32 *)(uintptr_t)(c_pre + 0xc10u);
        p3[0] = k32_p3_saved[0];
        p3[1] = k32_p3_saved[1];
        p3[2] = k32_p3_saved[2];
    }
    if (!locked) return rc;
    u32 c = load((u32)(uintptr_t)bundle + 12);
    u32 src = c + (load(c + 0x77cu) ? 0x20u : 0x6a8u);
    if (mode_epoch(s) == epoch && s->diag.q_epoch == epoch && s->source == src &&
        (uintptr_t)channels == c + 0xb34u && *(const u8 *)channels) {
        k58_copy(s->mode_geometry, (const void *)(uintptr_t)(c + 0xae4u), 80);
        k58_copy(s->mode_geometry + 20, channels, 128);
        if (load(src) == K5220_MODE)
            k58_copy((void *)0x011cf838u, channels, 128u);
        s->diag.channel_epoch = epoch;
        __atomic_store_n(&s->active_token, s->format_token, __ATOMIC_RELEASE);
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
    u32 mode = load(o + 0x4b8u);
    if (!s || !k60_s2_live_slot(owner) || !k60_stream_mode(mode)) {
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
    u32 auxiliary = *(const u8 *)(uintptr_t)(o + 0x1226u);
    u32 want_meta = (mode == K5220_MODE) ? 4u : 3u;
    u32 want_isp  = (mode == K5220_MODE) ? 4u : 2u;
    u32 guard = (load(o + 0x11a0u) != want_meta ? 2u : 0u) |
                (load(o + 0x1204u) != 2u || load(o + 0x1208u) != want_isp ? 4u : 0u) |
                (*(const u8 *)(uintptr_t)(o + 0x618u) || *(const u8 *)(uintptr_t)(o + 0x619u) ? 8u : 0u) |
                (policy < 1u || policy > 3u ? 16u : 0u) |
                (*(const u8 *)(uintptr_t)(o + 0x11f6u) ? 32u : 0u) |
                (auxiliary > (mode == K5220_MODE ? 1u : 0u) ? 64u : 0u);
    u32 bundle = auxiliary ? 0x11de518u : 0x11de450u;
    if (!load(bundle + 12u)) guard |= 128u;
    u32 c = 0x11cf8b8u + 0xdc8u;
    u32 src = c + (load(c + 0x77cu) ? 0x20u : 0x6a8u);
    u32 want_wh = k60_profile_plan_wh((const void *)(uintptr_t)src);
    u32 active_tok = __atomic_load_n(&s->active_token, __ATOMIC_ACQUIRE);
    if (!active_tok) active_tok = __atomic_load_n(&s->format_token, __ATOMIC_ACQUIRE);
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
    (void)((u32 (*)(u32, u32, u32))0xa1fae1u)(bundle, 1u, o);
    if (mode == K5220_MODE) {
        /* Route ALL 729 pins to unit 1274 (Group 0x2e, 7.00 MiB, up to 28 slots across 2 slabs). */
        for (u32 k = 0; k < 4u; ++k) {
            u32 p = o + 112u * k;
            if (load(p + 376u) == 729u && load(p + 368u) <= 2u)
                *(u32 *)(uintptr_t)(p + 376u) = 1274u;
        }
    }
    slot->format_token = active_tok;
    __atomic_store_n(&s->active_token, active_tok, __ATOMIC_RELEASE);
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
        if (!any_slot_ready(s)) {
            if (!(mode_epoch(s) & 1u)) {
                __atomic_store_n(&s->active_token, 0u, __ATOMIC_RELEASE);
                s->format_plan = 0u;
                __atomic_store_n(&s->format_token, 0u, __ATOMIC_RELEASE);
            } else if ((__atomic_load_n(&s->active_token, __ATOMIC_ACQUIRE) & 15u) !=
                       (__atomic_load_n(&s->format_token, __ATOMIC_ACQUIRE) & 15u)) {
                __atomic_store_n(&s->active_token, 0u, __ATOMIC_RELEASE);
            }
        }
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
    u32 r = (load(o + 0x4b8u) == K5220_MODE)
                ? ((u32 (*)(void *))0x4331c5u)(w)
                : ((u32 (*)(void *))0x4394a9u)(w);
    if (r == 4 || r == 5) slot->finished = 1;
    return r;
}

/* ---------------------------------------------------------------------------
 * 4. SplitEE controller query, cache keys, geometry, PFR/ESRAM guards & SubOut2
 * --------------------------------------------------------------------------- */
static __attribute__((noinline)) int k60_s2_ctrl_ok(u32 c, u32 vt_expected) {
    if (!k60_s2_native_span((const void *)(uintptr_t)c, 0x11ccu) ||
        load(c + 0x144u) != c + 0x6a8u)
        return 0;
    u32 vt = load(c);
    return vt_expected ? (vt == vt_expected) : (vt == 0xbf2784u || vt == 0xbf2838u);
}

int k60_stream_query(void *ctl, const u8 *r, u32 mode) {
    if (!r || !k60_stream_mode(word(r + 0x20)))
        return ((int (*)(void *, const void *, u32))0x6c9145u)(ctl, r, mode);
    const struct k60_split5002_family *f = family(r);
    u32 c = (u32)(uintptr_t)ctl;
    if (!f || (mode != 14u && mode != 26u) ||
        !k60_s2_ctrl_ok(c, mode == 14u ? 0xbf2784u : 0xbf2838u))
        return 0;
    if (mode == 14u) {
        u32 child = load(c + 0x2ccu);
        if (child == c || !k60_s2_ctrl_ok(child, 0xbf2838u))
            return 0;
    }
    k58_copy((u8 *)ctl + 0x6a8, f->pair.config[mode == 26u], K60_SPLIT_INLINE_SIZE);
    return 1;
}

u32 k60_preview_cache_key(const u8 *r, void *ctl) {
    const struct k60_split5002_family *f = family(r);
    if (f && k60_s2_ctrl_ok((u32)(uintptr_t)ctl, 0u))
        return (u32)(uintptr_t)f ^ word(r + 0x20);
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

static u32 pfr_fnv_word(u32 h, u32 v) {
    return (h ^ v) * 0x01000193u;
}

/* SplitEE Layer 2 (0x6CE020 normal / 0x246CC6 rect): invalidate stale PFR slots
 * across SplitEE mode transitions with distinct PFR dimensions. */
void *k60_splitee_pfr_guard(void *parent, u32 cfg_state) {
    void *ret = ((void *(*)(void *, u32))0x6c943bu)(parent, cfg_state);
    u32 p = (u32)(uintptr_t)parent;
    if (!k60_s2_ctrl_ok(p, 0xbf2784u))
        return ret;
    u32 child = load(p + 0x2ccu);
    if (child == p || !k60_s2_ctrl_ok(child, 0xbf2838u))
        return ret;
    u32 cfg0 = p + 0x6a8u, cfg1 = child + 0x6a8u;
    u32 g0 = load(cfg0) ? (cfg0 + 0x894u) : load(cfg0 + 4u);
    u32 g1 = load(cfg1) ? (cfg1 + 0x894u) : load(cfg1 + 4u);
    if (g0 < 0x108000u || (g0 & 3u) || g0 > 0x10000000u ||
        g1 < 0x108000u || (g1 & 3u) || g1 > 0x10000000u)
        return ret;
    struct hs58k_state *s = state();
    u32 sig = pfr_fnv_word(0x811c9dc5u, s ? mode_epoch(s) : 0u);
    for (u32 i = 0u; i < 6u; ++i) {
        sig = pfr_fnv_word(sig, load(g0 + 424u + 4u * i));
        sig = pfr_fnv_word(sig, load(g1 + 424u + 4u * i));
    }
    if (sig == 0xffffffffu) sig = 0xfffffffeu;
    if (load(p + 0x2a4u) != sig) {
        *(volatile u32 *)(uintptr_t)(p + 0x2a4u) = sig;
        *(volatile u8  *)(uintptr_t)(p + 0x205u) = 0u;
        *(volatile u8  *)(uintptr_t)(p + 0x29du) = 0u;
        *(volatile u32 *)(uintptr_t)(p + 0x2acu) = 0u;
        *(volatile u32 *)(uintptr_t)(p + 0x2b0u) = 0u;
    }
    return ret;
}

/* Pre-release stale-core DST/MBL ESRAM (rid 57/58) before acquiring child GRP03/MBL
 * (0xA24C02 / 0xA249E0) on rapid ISP stream/core_pref transitions (e.g. 50p -> 3.2K 100p). */
u32 k60_acquire_esram_guard(u32 stream_id, u32 sync_id, u32 frame, u32 subframe,
                            u32 rel_begin, u32 begin_sub, u32 rel_end, u32 end_sub,
                            u8 *bitmap, u32 *handle_out, const u32 *port_in) {
    if ((stream_id == 1u || stream_id == 5u || stream_id == 7u) &&
        (sync_id == 7u || sync_id == 9u)) {
        u32 rid = (sync_id == 7u) ? 57u : 58u;
        u32 want_core = load(0x00b94a20u + 4u * (stream_id - 1u));
        u32 entry = 0x0143cfecu + (rid << 6);
        u32 cur_core = load(entry + 56u);
        if (*(const volatile u8 *)(uintptr_t)(entry + 5u) != 0u &&
            cur_core != 0xffffffffu && cur_core != want_core) {
            u32 v12 = subframe | (frame << 8);
            u32 v14 = v12 + (rel_begin << 8) + begin_sub - 252u;
            do {
                v14 += 252u;
            } while ((v14 & 0xfcu) > 3u);
            if (((u32 (*)(u32, u32, u32))0xa1ab21u)(rid, v12, v14) != 0u ||
                ((u32 (*)(u32, u32, u32))0xa1abdbu)(rid, frame, subframe) != 0u)
                return 0u;
            ((void (*)(u32, u32))0x42dbe5u)(rid, 0u);
        }
    }
    return ((u32 (*)(u32, u32, u32, u32, u32, u32, u32, u32, u8 *, u32 *, const u32 *))0x3eb7f5u)(
        stream_id, sync_id, frame, subframe, rel_begin, begin_sub,
        rel_end, end_sub, bitmap, handle_out, port_in);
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
    u32 mode = load(o + 0x4b8u);
    u32 want_meta = (mode == K5220_MODE) ? 4u : 3u;
    u32 want_isp  = (mode == K5220_MODE) ? 4u : 2u;
    if ((caller != 0x43a735u && caller != 0x4341adu && caller != 0x44414fu) || !s || kind > 2u ||
        !k60_s2_native_span((void *)(uintptr_t)o, 0x1608) ||
        !k60_stream_mode(mode) || load(o + 0x11a0) != want_meta ||
        load(o + 0x1204) != 2 || load(o + 0x1208) != want_isp ||
        !k60_family_matches(&s->family, (const u8 *)(uintptr_t)(o + 0x4bc)))
        return 0;

    int slot_id = slot_index(o);
    if (slot_id < 0 || !__atomic_load_n(&s->slots[slot_id].ready, __ATOMIC_ACQUIRE))
        return 0;
    if (kind == 2u)
        return 1;

    u32 sp = (u32)(uintptr_t)args + 56u;
    u32 index = args[0];
    u32 config = args[2];
    if (kind == 0u) *(u8 *)(uintptr_t)(sp + 39u) = 0;
    if (config != sp + 40u || (kind == 0u && args[3] != sp + 39u))
        return 1;

    u32 desc = load(config + 20u);
    u32 mapped = index < 4u ? load(o + 0x320u + 4u * index) : 4u;
    if (index >= 4u || mapped >= 4u || desc != o + 0x180u + 112u * mapped ||
        (sp & 7u) || sp < 0x2c00000u || sp > 0x2d00000u - 0x150u)
        return 1;
    if (index == 0u)
        __atomic_fetch_add(&s->diag.main_seen, 1u, __ATOMIC_RELAXED);
    else if (kind != 1u)
        return 1;

    u32 d0 = load(desc), d16 = load(desc + 16u), pwh = load(config + 0x44u);
    u32 bundle_ok = (args[1] == 0x11de450u) ||
                    (mode == K5220_MODE && args[1] == 0x11de518u);
    if (!bundle_ok || d0 == 0xffffffffu ||
        (load(desc + 4u) & 0xffffu) != 1u || (!d16 && !load(desc + 20u)) ||
        (d16 & 7u) || !load(config + 0x84u) || pwh != load(config + 0x4cu))
        return 1;

    u32 unit = load(desc + 8u), cap = load(desc + 24u);
    u32 comp = load(config + 0x54u), bitdepth = load(config + 0x58u);
    if (index == 0u) {
        u32 want_wh   = profile_wh(s->slots[slot_id].format_token);
        u32 want_unit = (mode == K5220_MODE) ? 1274u : 729u;
        u32 want_cap  = (mode == K5220_MODE) ? 0x700000u : 13271040u;
        if (mapped == 0u && unit == want_unit && cap == want_cap &&
            pwh == want_wh && comp == 2u && bitdepth == 1u) {
            __atomic_fetch_add(&s->diag.main_eligible, 1u, __ATOMIC_RELAXED);
            return 2;
        }
    } else if (k60_yc_unit_allowed(unit)) {
        u32 pw = pwh & 0xffffu, ph = pwh >> 16;
        if (comp <= 4u && bitdepth <= 1u &&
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

/* 0x449902: force full mode rebuild when switching between SplitEE profiles. */
u32 k60_mode_plans_equivalent_impl(const u8 *active, const u8 *working) {
    u32 eq = ((u32 (*)(const u8 *, const u8 *))0xa1e49bu)(active, working);
    if (eq && k60_stream_mode(word(active)) && word(working) == word(active)) {
        struct hs58k_state *s = state();
        if (s && s->format_token && (s->format_token & 15u) != (s->active_token & 15u))
            return 0u;
    }
    return eq;
}

static __attribute__((noinline))
const struct k82x_aux *k58_s35_aux(struct hs58k_state *s, u32 mode) {
    if (!s || s->k58_error) return 0;
    if (mode == K5220_MODE) return &s->k58_catalog.s35[2];
    if (mode == K822_MODE)  return &s->k58_catalog.s35[0];
    return 0;
}

const void *k822_ipl0_2_ptr(u32 mode) {
    const struct k82x_aux *a = k58_s35_aux(state(), mode);
    return a ? (const void *)a->ipl0_2
             : (const void *)(uintptr_t)(mode == K822_MODE ? 0xbf50b4u : 0xc023a4u);
}

const void *k58_zaf_sgc_table_ptr(u32 mode) {
    struct hs58k_state *s = state();
    const struct k82x_aux *a = k58_s35_aux(s, mode);
    if (a) return a->zaf_sgc;
    if (!s || s->k58_error || !__atomic_load_n(&s->k58_catalog.zaf_sgc_valid, __ATOMIC_ACQUIRE))
        return 0;
    return s->k58_catalog.zaf_sgc_table;
}

/* ---------------------------------------------------------------------------
 * 5b. S35 4K 3:2 (0x0822, token code 7) ZPD Movie S35 31-row (65x31 @ y0=16)
 *     and IDT / AF-window / AF-aspect hooks (non-colliding with og_cp_branch.c)
 * --------------------------------------------------------------------------- */
static __attribute__((noinline)) int k60_is_s35_og_active(void) {
    struct hs58k_state *s = state();
    if (!s || !(mode_epoch(s) & 1u)) return 0;
    u32 tok = __atomic_load_n(&s->active_token, __ATOMIC_ACQUIRE);
    if (!tok) tok = __atomic_load_n(&s->format_token, __ATOMIC_ACQUIRE);
    return (tok & 15u) == 7u;
}

/* Native Movie S35 Table 3 e[1] (id48=0, 65 cols, dx=17, dy=2) expanded vertically
 * from 27 rows @ y0=20 to 31 rows @ y0=16 (matching Still S35 3:2 Table 2). */
static const u32 k60_zpd_t3_e1_og[19] = {
    0u, 5u, 2u, 98u, 49u, (31u << 16) | 65u,
    336u, 16u, 17u, 2u,
    0u, 0u, 0u, 0u, 485u, 2376u, 16777811u, 65609u, 0u,
};
static const u32 k60_zpd_t3_a0_og[9] = {
    31232u, 21124u, 101376u, 67320u, (31u << 16) | 65u, 2015u, 1584u, 2244u, 0u,
};

u32 k60_zpd_hw_table_impl(u32 dst, u32 cap, const u32 *p_tidx) {
    if (cap < 0x900u) return 0u;
    u32 tidx = *p_tidx;
    u32 src = 0x00d40b68u + ((tidx <= 3u) ? tidx : 0u) * 0x900u;
    u32 rc = ((u32 (*)(u32, u32))0x00a3c9b5u)(dst, src);
    if (rc != 0u && tidx == 3u && k60_is_s35_og_active()) {
        *(volatile u16 *)(uintptr_t)(dst + 0x52u) = 31u;
        *(volatile u16 *)(uintptr_t)(dst + 0x54u) = 0x1000u;
    }
    return rc;
}

u32 k60_zpd_grid_desc_impl(u32 tidx, u32 entry) {
    return (entry == 1u && tidx == 3u && k60_is_s35_og_active())
           ? (u32)(uintptr_t)k60_zpd_t3_e1_og : 0u;
}

u32 k60_zpd_area_desc_impl(u32 tidx, u32 id48) {
    return (id48 == 0u && tidx == 3u && k60_is_s35_og_active())
           ? (u32)(uintptr_t)k60_zpd_t3_a0_og : 0u;
}

u32 k60_idt_aspect_impl(u32 o) {
    u32 asp = load(o + 0x458u);
    if (asp == 0u) {
        struct hs58k_state *s = state();
        if (s) {
            int idx = slot_index(o);
            if (idx >= 0 && __atomic_load_n(&s->slots[idx].ready, __ATOMIC_ACQUIRE))
                return ((s->slots[idx].format_token & 15u) == 7u) ? 2u : asp;
            if ((mode_epoch(s) & 1u) && ((s->format_token & 15u) == 7u) &&
                load(o + 0x4b8u) == K822_MODE)
                return 2u;
        }
    }
    return asp;
}

u32 k60_afwin_aspect_impl(u32 o) {
    u32 asp = k60_idt_aspect_impl(o);
    u32 new_a2 = (asp == 2u) ? 1u : (asp == 0u ? 2u : 0u);
    u32 old_a2 = load(0x0126be0cu);
    if ((old_a2 == 1u && new_a2 == 2u) || (old_a2 == 2u && new_a2 == 1u))
        *(volatile u8 *)0x014b6cb0u = 1u;
    return asp;
}

u32 k60_af_aspect_impl(void) {
    u32 base = load(0x01100df4u);
    u32 asp = load(base + 0x724u);
    if (asp == 0u && k60_is_s35_og_active())
        return 2u;
    return asp;
}

/* ---------------------------------------------------------------------------
 * 6. SplitEE DDX:
 *      - 0x0882 1:1 crop (slots 0..1, private keys 27..28, attr=0, rm=1)
 *      - 0x5220 2x2 dynamic-window (slots 6..7, private keys 33..34, attr=0x10, rm=54)
 *    + shared DDX helpers reused by og_cp_ddx.c in cp_ext_res.elf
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

static u32 k58_ddx_phase(u32 p) { return ((p >> 2) << 1) + (p & 1u); }

static void k58_ddx_sift_down(u32 *a, u32 root, u32 n) {
    while (root < (n >> 1)) {
        u32 child = (root << 1) + 1u;
        if (child + 1u < n && a[child] < a[child + 1u]) ++child;
        if (a[root] >= a[child]) break;
        u32 t = a[root]; a[root] = a[child]; a[child] = t;
        root = child;
    }
}

static void k58_ddx_heapsort(u32 *a, u32 n) {
    for (u32 i = n >> 1; i != 0u; --i)
        k58_ddx_sift_down(a, i - 1u, n);
    for (u32 i = n; i > 1u; --i) {
        u32 t = a[0]; a[0] = a[i - 1u]; a[i - 1u] = t;
        k58_ddx_sift_down(a, 0u, i - 1u);
    }
}

static __attribute__((noinline))
int k58_ddx_finalize(const u32 *src_words, u32 *dst, u32 n, u32 cap, struct k58_ddx_table *meta) {
    u32 logical = ((n + 1u) * 4u + 7u) & ~7u;
    u32 dma = (logical + 15u) & ~15u;
    if (dma > cap || dma > DDX_MAX_TABLE_BYTES) return -4;
    if (src_words) {
        for (u32 i = 0; i < n; ++i) dst[i] = src_words[i];
    }
    for (u32 i = n; i < (dma >> 2); ++i) dst[i] = DDX_END;
    meta->ptr = (u32)(uintptr_t)dst;
    meta->logical = logical;
    meta->dma = dma;
    return 0;
}

static __attribute__((noinline))
int k58_ddx_scan_table(const u32 *src, u32 bytes, u32 is_2x2,
                       const struct k58_ddx_window *w, u32 *buf, u32 cap) {
    if ((bytes & 7u) || bytes > DDX_MAX_TABLE_BYTES || (bytes && (!src || ((uintptr_t)src & 3u))))
        return -1;
    u32 x0 = (u32)w->x, y0 = (u32)w->y, x1 = x0 + w->w, y1 = y0 + w->h;
    u32 bx0 = x0 >> 2, bx_end = (x1 + 3u) >> 2;
    u32 tail_mask = (x1 & 3u) ? ((1u << (x1 & 3u)) - 1u) : 15u;
    u32 n = 0, previous = 0, have = 0, ended = (bytes == 0u);
    for (u32 i = 0; i < (bytes >> 2); i++) {
        u32 v = src[i], block = v & 0xfffffff0u;
        if (v == DDX_END) { ended = 1u; continue; }
        if (ended || !(v & 15u) || (v & 0xc0000000u) || (have && block <= previous)) return -2;
        previous = block; have = 1u;
        u32 y = (v >> 16) & 0x3fffu, bx = (v >> 4) & 0xfffu;
        if (y >= 4688u || (bx << 2) >= 7032u) return -2;
        if (!is_2x2) {
            if (y < y0 || y >= y1 || bx < bx0 || bx >= bx_end) continue;
            u32 mask = v & 15u;
            if (bx + 1u == bx_end) mask &= tail_mask;
            if (!mask) continue;
            if (n >= DDX_MAX_POINTS) return -3;
            if (buf) {
                if ((n + 1u) * 4u > cap) return -4;
                buf[n] = ((y - y0) << 16) | ((bx - bx0) << 4) | mask;
            }
            n++;
        } else {
            u32 py = k58_ddx_phase(y);
            if (py < y0 || py >= y1) continue;
            for (u32 b = 0; b < 4u; b++) {
                if (!(v & (1u << b))) continue;
                u32 x = k58_ddx_phase((bx << 2) + b);
                if (x < x0 || x >= x1) continue;
                if (!buf) {
                    if (++n > DDX_MAX_POINTS) return -3;
                } else {
                    if (n >= cap) return -3;
                    u32 lx = x - x0, ly = py - y0;
                    buf[n++] = (ly << 16) | ((lx >> 2) << 4) | (1u << (lx & 3u));
                }
            }
        }
    }
    if (!ended) return -2;
    return (int)n;
}

static __attribute__((noinline))
void k58_ddx_build_side(struct k58_ddx_runtime *rt, u32 slot_idx,
                        const struct k58_ddx_window *w, int already_building) {
    struct k58_ddx_side *s = &rt->side[slot_idx];
    if (!already_building) {
        u32 expected = K58_DDX_STATE_UNINIT;
        if (!__atomic_compare_exchange_n(&s->build_state, &expected,
                                         K58_DDX_STATE_BUILDING, 0,
                                         __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE))
            return;
    }
    u32 prev_raw_alloc = s->raw_alloc;
    u32 prev_dma_bytes = s->dma_bytes;
    u32 epoch0 = __atomic_load_n(&rt->inval_epoch, __ATOMIC_ACQUIRE);
    u32 err = 0u;
    void *scratch_mem = 0, *out_mem = 0;
    u32 ptr[2] = { 0, 0 }, len[2] = { 0, 0 }, cnt[2] = { 0, 0 }, cap[2] = { 0, 0 };
    u32 is_2x2 = (slot_idx >= 6u) ? 1u : 0u;
    err = (u32)ddx_read_sources(ptr, len);
    if (err) goto fail;
    u32 max_pts = 0u;
    for (u32 k = 0; k < 2u; k++) {
        int rc = k58_ddx_scan_table((const u32 *)(uintptr_t)ptr[k], len[k], is_2x2, w, 0, 0u);
        if (rc < 0) { err = 3u; goto fail; }
        cnt[k] = (u32)rc;
        cap[k] = cp_ddx_dma_upper(cnt[k]);
        if (cnt[k] > max_pts) max_pts = cnt[k];
    }
    u32 total_cap = cap[0] + cap[1];
    if (total_cap > DDX_MAX_TABLE_BYTES) { err = 4u; goto fail; }
    u32 scratch_words = max_pts ? max_pts : 1u;
    if (is_2x2) {
        scratch_mem = k60_native_alloc(scratch_words * 4u);
        if (!scratch_mem) { err = 5u; goto fail; }
    }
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
        int rc;
        if (is_2x2) {
            rc = k58_ddx_scan_table((const u32 *)(uintptr_t)ptr[k], len[k], 1u, w,
                                    (u32 *)scratch_mem, scratch_words);
            if (rc >= 0) {
                u32 count = (u32)rc;
                u32 *sc = (u32 *)scratch_mem;
                k58_ddx_heapsort(sc, count);
                u32 n = 0u;
                for (u32 i = 0; i < count; ++i) {
                    if (n && (sc[n - 1u] & ~15u) == (sc[i] & ~15u))
                        sc[n - 1u] |= sc[i] & 15u;
                    else
                        sc[n++] = sc[i];
                }
                rc = k58_ddx_finalize(sc, (u32 *)(uintptr_t)dst_cur, n, cap[k], &tmp[k]);
            }
        } else {
            rc = k58_ddx_scan_table((const u32 *)(uintptr_t)ptr[k], len[k], 0u, w,
                                    (u32 *)(uintptr_t)dst_cur, cap[k]);
            if (rc >= 0)
                rc = k58_ddx_finalize(0, (u32 *)(uintptr_t)dst_cur, (u32)rc, cap[k], &tmp[k]);
        }
        if (rc != 0) { err = 0x10u | (u32)(-rc); goto fail; }
        dst_cur += tmp[k].dma;
    }
    u32 total_dma = tmp[0].dma + tmp[1].dma;
    if (scratch_mem) { k60_native_free(scratch_mem); scratch_mem = 0; }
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
        err = 7u;
        s->raw_alloc = prev_raw_alloc;
        s->dma_bytes = prev_dma_bytes;
        goto fail;
    }
    return;
fail:
    if (scratch_mem) k60_native_free(scratch_mem);
    if (out_mem) k60_native_free(out_mem);
    rt->last_err = err;
    __atomic_store_n(&s->build_state,
                     (already_building && prev_raw_alloc && err != 7u)
                         ? K58_DDX_STATE_READY
                         : ((err == 1u || err == 7u) ? K58_DDX_STATE_UNINIT : K58_DDX_STATE_DISABLED),
                     __ATOMIC_RELEASE);
}

u32 k58_ddx_try_select(struct k58_ddx_desc *d, const u8 *info, const struct k58_ddx_window *w) {
    if (!d || !info || !w) return 0u;
    if (info[2] || info[3]) return 0u;
    u32 side = info[4];
    if (side != 1u && side != 2u) return 0u;
    if (((d->key >> 8) & 0xfffu) != 300u || (d->key >> 20) != 300u || d->len[0] || d->len[1]) return 0u;
    u32 mode = ((u32)info[1] << 8) | info[0];
    u32 slot_base;
    if (mode == 0x0882u)      slot_base = 0u;
    else if (mode == 0x0822u) slot_base = 2u;
    else if (mode == 0x5220u) slot_base = 6u;
    else                      return 0u;
    u32 max_w = (slot_base == 6u) ? 3516u : 7032u;
    u32 max_h = (slot_base == 6u) ? 2344u : 4688u;
    if (w->x < 0 || w->y < 0 || !w->w || !w->h || (w->x & 3) ||
        (u32)w->x + w->w > max_w || (u32)w->y + w->h > max_h)
        return 0u;
    if (!cp_ddx_object_ready(K58_DDX_FACTORY_OBJ) || !cp_ddx_object_ready(K58_DDX_USER_OBJ)) return 0u;
    struct hs58k_state *st_all = state();
    if (!st_all) return 0u;
    struct k58_ddx_runtime *rt = &st_all->ddx_58k;
    u32 slot_idx = slot_base + (side - 1u);
    struct k58_ddx_side *s = &rt->side[slot_idx];
    u32 st = __atomic_load_n(&s->build_state, __ATOMIC_ACQUIRE);
    u32 old_alloc = 0u;
    if (st == K58_DDX_STATE_UNINIT) {
        k58_ddx_build_side(rt, slot_idx, w, 0);
        st = __atomic_load_n(&s->build_state, __ATOMIC_ACQUIRE);
    } else if (st == K58_DDX_STATE_READY && !k58_equal(&s->win, w, sizeof(*w))) {
        u32 exp = K58_DDX_STATE_READY;
        if (__atomic_compare_exchange_n(&s->build_state, &exp, K58_DDX_STATE_BUILDING, 0,
                                        __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
            u32 prev_alloc = s->raw_alloc;
            k58_ddx_build_side(rt, slot_idx, w, 1);
            st = __atomic_load_n(&s->build_state, __ATOMIC_ACQUIRE);
            if (st == K58_DDX_STATE_READY && s->raw_alloc != prev_alloc)
                old_alloc = prev_alloc;
        } else {
            st = __atomic_load_n(&s->build_state, __ATOMIC_ACQUIRE);
        }
    }
    if (st != K58_DDX_STATE_READY || !k58_equal(&s->win, w, sizeof(*w))) return old_alloc;
    u32 idx = 27u + slot_idx; /* keys 27..28 (0x0882), 33..34 (0x5220) */
    d->key = (idx << 20) | (idx << 8) | (d->key & 255u);
    d->ptr[0] = s->table[0].ptr; d->len[0] = s->table[0].logical;
    d->ptr[1] = s->table[1].ptr; d->len[1] = s->table[1].logical;
    d->attr = (slot_idx >= 6u) ? 0x10u : 0u;
    d->x = (u16)w->x; d->y = (u16)w->y; d->w = w->w; d->h = w->h;
    d->rm = (slot_idx >= 6u) ? 54u : 1u;
    __atomic_fetch_add(&rt->select_hits, 1u, __ATOMIC_RELAXED);
    return old_alloc;
}

void k58_ddx_retire_alloc(u32 old_alloc) {
    struct hs58k_state *st_all = state();
    if (!st_all) return;
    u32 to_free = __atomic_exchange_n(&st_all->ddx_58k.retired_alloc, old_alloc, __ATOMIC_ACQ_REL);
    if (to_free)
        k60_native_free((void *)(uintptr_t)to_free);
}

void k58_ddx_invalidate_obj(u32 obj) {
    if (obj != K58_DDX_FACTORY_OBJ && obj != K58_DDX_USER_OBJ) return;
    struct hs58k_state *st_all = state();
    if (!st_all) return;
    struct k58_ddx_runtime *rt = &st_all->ddx_58k;
    __atomic_fetch_add(&rt->inval_epoch, 1u, __ATOMIC_SEQ_CST);
    for (u32 i = 0; i < 8u; i++) {
        u32 st = __atomic_load_n(&rt->side[i].build_state, __ATOMIC_ACQUIRE);
        if (st == K58_DDX_STATE_READY || st == K58_DDX_STATE_BUILDING)
            __atomic_store_n(&rt->side[i].build_state, K58_DDX_STATE_DISABLED, __ATOMIC_RELEASE);
    }
    __asm__ volatile("dmb sy" ::: "memory");
}
