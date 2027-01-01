/*
 * SplitEE 0x0882 dual-EE pair builder, controller binder, 3840x2160 intermediate
 * family recipe, and RC geometry projection for ILCE-7M4 6.02 unified main CP.
 * Ported from xcsilent/a7iv-video-extensions (Apache-2.0, commit 32c744a) and
 * strictly isolated to mode 0x0882.
 */
#include "hs58k_splitee.h"

typedef uint32_t u32;
typedef uint8_t  u8;
typedef u32 (*builder_fn)(void *, const void *, const void *, u32, u32,
                          const void *, const void *, const void *,
                          const void *, const void *, void *);

_Static_assert(sizeof(void *) == 4, "CP32 ABI");
_Static_assert(sizeof(struct k60_split5002_inputs) == 592, "inputs ABI");
_Static_assert(sizeof(struct k60_split5002_pair) == 6352, "pair ABI");
_Static_assert(sizeof(struct k60_split5002_scope) == 20, "scope ABI");

static u32 word(const void *p) { return *(volatile const u32 *)p; }
static unsigned half(const void *p) { return *(const volatile uint16_t *)p; }
static u32 at(u32 a) { return *(volatile const u32 *)(uintptr_t)a; }

__attribute__((noinline)) void k58_copy(void *d, const void *s, u32 n) {
    u8 *dst = (u8 *)d;
    const u8 *src = (const u8 *)s;
    for (u32 i = 0; i < n; ++i) dst[i] = src[i];
}
__attribute__((noinline)) void k58_zero(void *d, u32 n) {
    u8 *dst = (u8 *)d;
    for (u32 i = 0; i < n; ++i) dst[i] = 0;
}
__attribute__((noinline)) int k58_equal(const void *a, const void *b, u32 n) {
    const u8 *x = (const u8 *)a, *y = (const u8 *)b;
    for (u32 i = 0; i < n; ++i)
        if (x[i] != y[i]) return 0;
    return 1;
}

static int span_any(const void *p, u32 n) {
    uintptr_t a = (uintptr_t)p;
    return a && !(a & 3u) && a <= UINT32_MAX - n;
}
static int separate(const void *a, u32 na, const void *b, u32 nb) {
    return (uintptr_t)a + na <= (uintptr_t)b || (uintptr_t)b + nb <= (uintptr_t)a;
}
static int request0882(const u8 *r) {
    return k60_stream_mode(word(r + 0x20u)) && !r[0xa4u] && !r[0xa8u] && !r[0xa9u];
}
static int positive_float(const u8 *p) {
    u32 n = word(p);
    return !(n & 0x80000000u) && (n & 0x7fffffffu) && (n & 0x7f800000u) != 0x7f800000u;
}

uint32_t k60_split5002_build(struct k60_split5002_pair *p,
                             const struct k60_split5002_inputs *in) {
    if (!k60_s2_private_span(p, sizeof(*p)))
        return K60_SPLIT_INVALID;
    p->ready = 0;
    if (!k60_s2_private_span(in, sizeof(*in)) ||
        !separate(p, sizeof(*p), in, sizeof(*in)) ||
        !request0882(in->request))
        return K60_SPLIT_INVALID;
    if (!k58_equal(in->source80, in->request + 0x48u, 38u) ||
        !k58_equal(in->signal80, in->request + 0x6eu, 38u) ||
        in->source80[41] != 1u ||
        word(in->signal80 + 68u) != 2u || word(in->signal80 + 72u) ||
        half(in->signal80 + 80u) != 1u || half(in->signal80 + 90u) != 1u ||
        word(in->signal80 + 82u) || word(in->signal80 + 86u) ||
        !half(in->source80 + 52u) ||
        !positive_float(in->source80 + 56u) || !positive_float(in->source80 + 60u) ||
        !half(in->parameters12 + 8u) || !half(in->parameters12 + 10u) ||
        !in->target[0] || !in->target[1])
        return K60_SPLIT_INVALID;

    static const u32 aux[2] = { 1u, 0u };
    k58_zero(&p->config[0][0], 2u * K60_SPLIT_CONFIG_SIZE);
    u32 rc = ((builder_fn)(uintptr_t)0x6ccdbfu)(
        p->config[0], in->source80, in->signal80, 0u, 0u,
        in->control36, in->parameters12, aux,
        in->coefficients20, in->target, p->config[1]);
    if (rc)
        return rc;
    if (word(p->config[0]) != 1u || word(p->config[1]) != 1u)
        return K60_SPLIT_INVALID;
    u32 desc_base = (word(in->request + 0x20u) == 0x822u) ? 0xbf4758u : 0xbf5ec8u;
    for (u32 i = 0; i < 2u; ++i) {
        if (!word(p->config[i] + 0xcu + 45u * 4u) ||
            word(p->config[i] + 0xcu + 130u * 4u) == UINT32_MAX)
            return K60_SPLIT_INVALID;
        u32 desc = desc_base + i * K60_SPLIT_CONFIG_SIZE;
        k58_copy(p->config[i] + 4u, &desc, 4u);
    }
    k58_copy(p->request, in->request, K60_SPLIT_REQUEST_SIZE);
    __asm__ volatile("dmb ish" ::: "memory");
    p->ready = K60_SPLIT_PAIR_READY;
    return 0;
}

uint32_t k60_split5002_bind(struct k60_split5002_scope *s,
                            const struct k60_split5002_pair *p,
                            void *parent, const u8 *request) {
    if (!k60_s2_private_span(s, sizeof(*s)) ||
        !k60_s2_private_span(p, sizeof(*p)) ||
        !k60_s2_native_span(parent, 0x11ccu) ||
        !k60_s2_native_span(request, K60_SPLIT_REQUEST_SIZE) ||
        !separate(s, sizeof(*s), p, sizeof(*p)) ||
        !separate(s, sizeof(*s), parent, 0x11ccu) ||
        !separate(p, sizeof(*p), parent, 0x11ccu) ||
        !separate(request, K60_SPLIT_REQUEST_SIZE, s, sizeof(*s)) ||
        !separate(request, K60_SPLIT_REQUEST_SIZE, p, sizeof(*p)) ||
        !separate(request, K60_SPLIT_REQUEST_SIZE, parent, 0x11ccu))
        return K60_SPLIT_INVALID;
    for (u32 i = 0; i < sizeof(*s) / 4u; ++i)
        if (word((const u8 *)s + 4u * i))
            return K60_SPLIT_INVALID;
    if (p->ready != K60_SPLIT_PAIR_READY || !request0882(request))
        return K60_SPLIT_INVALID;
    __asm__ volatile("dmb ish" ::: "memory");
    if (!k58_equal(request, p->request, K60_SPLIT_REQUEST_SIZE) ||
        word(parent) != 0xbf2784u || word(p->config[0]) != 1u ||
        word(p->config[1]) != 1u)
        return K60_SPLIT_INVALID;

    void *child = (void *)(uintptr_t)word((const u8 *)parent + 0x2ccu);
    if (!k60_s2_native_span(child, 0x11ccu) ||
        !separate(parent, 0x11ccu, child, 0x11ccu) ||
        !separate(s, sizeof(*s), child, 0x11ccu) ||
        !separate(p, sizeof(*p), child, 0x11ccu) ||
        !separate(request, K60_SPLIT_REQUEST_SIZE, child, 0x11ccu) ||
        word(child) != 0xbf2838u ||
        word((const u8 *)parent + 0x144u) != (u32)(uintptr_t)parent + 0x6a8u ||
        word((const u8 *)child + 0x144u) != (u32)(uintptr_t)child + 0x6a8u)
        return K60_SPLIT_INVALID;

    s->controller[0] = parent;
    s->controller[1] = child;
    s->configuration[0] = (u8 *)parent + 0x6a8u;
    s->configuration[1] = (u8 *)child + 0x6a8u;
    __asm__ volatile("dmb ish" ::: "memory");
    s->pair = p;
    return 0;
}

uint32_t k60_family_build(struct k60_split5002_family *f, const u8 *r) {
    typedef void (*defaults)(u32, void *, void *, void *, void *);
    struct k60_split5002_inputs *in = &f->input;
    u32 mode = word(r + 0x20u);
    if (__atomic_load_n(&f->publication, __ATOMIC_ACQUIRE) != 1u ||
        !k60_stream_mode(mode))
        return K60_SPLIT_INVALID;
    u32 tw, th, split;
    if (mode == 0x882u) {
        if (half(r + 0x50) != 5760 || half(r + 0x62) != 3240 ||
            word(r + 0x24) < 300u || word(r + 0x24) > 2000u ||
            word(r + 0x28) < 2000u || word(r + 0x28) > 12000u)
            return K60_SPLIT_INVALID;
        tw = 3840u; th = 2160u; split = 1920u;
    } else if (mode == 0x822u) {
        /* 0x0822: S35 4K 3:2 PAL 50p (5024x3350 -> SplitEE 4336x2890, L=2176 / R=2160) */
        if (half(r + 0x50) != 5024 || half(r + 0x62) != 3350)
            return K60_SPLIT_INVALID;
        tw = 4336u; th = 2890u; split = 2176u;
    } else {
        /* 0x5220: 3.2K 100p (3200x1792 2x2 -> SplitEE 1600+1600 x 1792) */
        if (half(r + 0x50) != 3200 || half(r + 0x62) != 1792)
            return K60_SPLIT_INVALID;
        tw = 3200u; th = 1792u; split = 1600u;
    }
    k58_copy(in->request, r, 348);
    k58_copy(in->source80, r + 0x48, 38);
    *(uint16_t *)(in->source80 + 52) = *(const uint16_t *)(r + 0x30);
    *(u32 *)(in->source80 + 56) = 0x42900000u;
    *(u32 *)(in->source80 + 60) = 0x43c60000u;
    in->source80[41] = 1;
    k58_copy(in->signal80, r + 0x6e, 38);
    *(u32 *)(in->signal80 + 68) = 2;
    *(uint16_t *)(in->signal80 + 80) = 1;
    *(uint16_t *)(in->signal80 + 90) = 1;
    u32 aux[2] = { 0, 0 };
    ((defaults)0x6d89fbu)(0, in->control36, in->parameters12, aux, in->coefficients20);
    k58_copy(in->control36, (const void *)0xbf6118u, 36);
    if (mode == 0x822u)
        *(u32 *)(in->coefficients20 + 4u) = 0x00040004u;
    f->aspect[0] = at(0x123dcf4u);
    f->aspect[1] = at(0x123dcf8u);
    in->target[0] = (uint16_t)tw;
    in->target[1] = (uint16_t)th;

    u32 rc = k60_split5002_build(&f->pair, in);
    if (!rc && (f->aspect[0] != at(0x123dcf4u) || f->aspect[1] != at(0x123dcf8u)))
        rc = K60_SPLIT_INVALID;
    for (u32 side = 0; !rc && side < 2u; ++side) {
        const uint16_t *g = (const uint16_t *)(f->pair.config[side] + 0xa24);
        if (g[0] != (side ? split : 0u) || g[1] ||
            g[2] != (side ? tw - split : split) || g[3] != th)
            rc = K60_SPLIT_INVALID;
    }
    if (rc) {
        f->pair.ready = 0;
        return rc;
    }
    __atomic_store_n(&f->publication, K60_FAMILY_READY, __ATOMIC_RELEASE);
    return 0;
}

int k60_family_matches(const struct k60_split5002_family *f, const u8 *r) {
    return f &&
           __atomic_load_n(&f->publication, __ATOMIC_ACQUIRE) == K60_FAMILY_READY &&
           k58_equal(f->pair.request, r, K60_SPLIT_REQUEST_SIZE);
}

void k60_family_geometry(const struct k60_split5002_family *f, u32 offset,
                         uint16_t *out, uint16_t *left, uint16_t *right) {
    typedef void (*project)(void *, const void *);
    typedef void (*merge)(void *, const void *, const void *, u32);
    uint16_t l[10], r[10];
    const u8 *a = f->pair.config[0] + 0x894 + offset;
    const u8 *b = f->pair.config[1] + 0x894 + offset;
    project p = (project)(offset == 0x128u ? 0x6c613fu : 0x6c6023u);
    p(l, a);
    p(r, b);
    if (left) k58_copy(left, l, 20);
    if (right) k58_copy(right, r, 20);
    ((merge)0x6c5f09u)(out, l, r, *(const uint16_t *)b);
}

int k60_split5002_same_recipe(const u8 *a, const u8 *b) {
    if (!span_any(a, K60_SPLIT_REQUEST_SIZE) || !span_any(b, K60_SPLIT_REQUEST_SIZE))
        return 0;
    return k58_equal(a, b, K60_SPLIT_REQUEST_SIZE);
}

static void projected(const u8 *a, const u8 *b, u32 off, uintptr_t leaf, uint16_t *out) {
    typedef void (*project)(void *, const void *);
    typedef void (*merge)(void *, const void *, const void *, u32);
    uint16_t l[10], r[10];
    ((project)leaf)(l, a + off);
    ((project)leaf)(r, b + off);
    ((merge)0x6c5f09u)(out, l, r, *(const uint16_t *)(b + off));
}

static u32 rc_geometry_reuse(const struct k60_split5002_pair *p, const u8 *request,
                             const u8 *source, u8 *q) {
    if (!span_any(p, sizeof(*p)) || !span_any(source, 832) || !span_any(q, 80) ||
        !separate(p, sizeof(*p), source, 832) ||
        !separate(p, sizeof(*p), q, 80) ||
        !separate(source, 832, q, 80))
        return K60_SPLIT_INVALID;
    if (p->ready != K60_SPLIT_PAIR_READY || !k60_stream_mode(word(source)) ||
        source[5] || source[6] || word(source + 0x14) != 2 || word(source + 0x18) != 2 ||
        word(source + 0x1c) || word(source + 0x110) != word(source) ||
        !span_any(request, K60_SPLIT_REQUEST_SIZE) ||
        !k58_equal(request, source + 0xf0, K60_SPLIT_REQUEST_SIZE) ||
        !k60_split5002_same_recipe(p->request, request) ||
        word(p->config[0]) != 1 || word(p->config[1]) != 1)
        return K60_SPLIT_INVALID;

    const u8 *a = p->config[0] + 0x894, *b = p->config[1] + 0x894;
    uint16_t values[26];
    projected(a, b, 0xa8, 0x6c6023u, values);
    projected(a, b, 0x128, 0x6c613fu, values + 10);
    values[20] = *(const uint16_t *)(b + 0x190) + *(const uint16_t *)(b + 0x1a4)
               - *(const uint16_t *)(a + 0x1a0);
    values[21] = *(const uint16_t *)(b + 0x1a6);
    values[22] = *(const uint16_t *)(a + 0x1a4);
    values[23] = *(const uint16_t *)(a + 0x1a6);
    values[24] = *(const uint16_t *)(b + 0x1a4);
    values[25] = *(const uint16_t *)(b + 0x1a6);
    if (!values[20] || !values[21] || !values[22] ||
        !values[23] || !values[24] || !values[25])
        return K60_SPLIT_INVALID;
    k58_copy(q + 0x14, values, sizeof(values));
    return 0;
}

uint32_t k60_split5002_prepare_rc_reuse(const struct k60_split5002_pair *p,
                                        const u8 *request, const u8 *source,
                                        const void *bundle, u8 *q) {
    typedef u32 (*native_q)(const void *, void *);
    if (!span_any(request, K60_SPLIT_REQUEST_SIZE) || !span_any(q, 80) ||
        !separate(request, K60_SPLIT_REQUEST_SIZE, q, 80) ||
        !span_any(bundle, 0x60) || !span_any(source, 832) || !span_any(p, sizeof(*p)) ||
        !separate(bundle, 0x60, q, 80) || !separate(source, 832, q, 80) ||
        !separate(p, sizeof(*p), q, 80))
        return K60_SPLIT_INVALID;

    const u8 *context = (const u8 *)(uintptr_t)word((const u8 *)bundle + 12);
    if (!span_any(context, 0xae8))
        return K60_SPLIT_INVALID;
    const u8 *selected = context + (word(context + 0x77c) ? 0x20 : 0x6a8);
    if (source != selected)
        return K60_SPLIT_INVALID;

    u8 geometry_q[80] __attribute__((aligned(4)));
    u32 rc = rc_geometry_reuse(p, request, source, geometry_q);
    if (rc)
        return rc;

    u8 next[80] __attribute__((aligned(4)));
    k58_copy(next, q, sizeof(next));
    rc = ((native_q)0x4455a5u)(bundle, next);
    if (rc)
        return rc;
    k58_copy(next + 0x14, geometry_q + 0x14, 52);

    const uint16_t *target = (const uint16_t *)(next + 72);
    const uint16_t *combined = (const uint16_t *)(next + 60);
    u32 want_wh = k60_profile_plan_wh(source);
    if (next[0] != 1u || !want_wh || word(next + 72) != want_wh ||
        combined[0] < target[0] || combined[1] < target[1])
        return K60_SPLIT_INVALID;
    k58_copy(q, next, sizeof(next));
    return 0;
}
