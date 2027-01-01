/* Private catalog extension for 5760x3240 PAL 50p (mode 0x0882, idx 30) and
 * 3200x1792 2x2 PAL 100p (mode 0x5220, idx 33).
 * Ported from xcsilent/a7iv-video-extensions (Apache-2.0).
 * Stock entries 0..29 remain byte-for-byte identical. */
#include "hs58k_catalog.h"
#include "hs58k_splitee.h"
#include <stddef.h>

__attribute__((used)) const uint32_t k58_tune[8] = {
    420u, 3428u, 0u, 448u, 1u, 783u, 1630u, 0x000c2503u
};

static uint32_t k58_zaf_r10(uint32_t packed) {
    uint32_t r10 = (packed >> 8) & 0xffu;
    if (!r10) r10 = 19u;
    if (r10 > 41u) r10 = 41u;
    return r10;
}

static const uint8_t k58_fields[11] = {5, 7, 8, 9, 10, 11, 12, 13, 14, 15, 17};
static const uint8_t k58_strides[11] = {20, 28, 14, 28, 12, 24, 24, 38, 38, 16, 18};

static __attribute__((noinline))
void k58_build_zaf_sgc(uint32_t *w, uint32_t z, uint32_t e, uint32_t h,
                       uint32_t active_h, uint32_t kind) {
    /* Clone 624 B from stock ZafSgcTable:
     *   kind==0: 0x0880 (0xC12A40, 1x1 FF)
     *   kind==1: 0x0821 (0xC127D0, 1x1 S35)
     *   kind==2: 0x5002 (0xC14030, 2x2 FF 100p) */
    static const struct {
        uint16_t src_off, w0, w14, vb, c_n, f38;
        uint8_t  z_off, c8_lo, c8_hi;
    } cfg[3] = {
        {0x0270u, 0x0dc0u, 0x0dbcu, 440u, 635u,   2u, 23u, 24u, 85u},
        {0x0000u, 0x09e0u, 0x09e0u, 316u, 635u, 496u, 23u, 24u, 85u},
        {0x1860u, 0x0dc0u, 0x0dbcu, 440u, 441u,   2u, 25u, 26u, 69u},
    };
    const typeof(cfg[0]) *c = &cfg[kind];
    k58_copy(w, (const void *)(uintptr_t)(0xc127d0u + c->src_off), 624u);
    uint32_t w0 = c->w0, w14 = c->w14, vb = c->vb;
    uint32_t zb = z + c->z_off, c_n = c->c_n, z3 = z + 3u;
    uint32_t vb_z3 = z3 | (vb << 16);
    uint32_t zb_cn = zb | (c_n << 16);
    uint32_t *hi = w + 0x40u;
    w[1]  = (w0 + 8u) | ((z + 4u) << 16);
    w[3]  = w0 | (z << 16);
    w[5]  = w14 | (z << 16);
    w[13] = e | (w0 << 16);
    w[14] = z | ((uint32_t)c->f38 << 16);
    w[15] = e | (w14 << 16);
    w[16] = z;
    w[41] = zb + 2u;
    w[45] = active_h + z + 102u;
    w[50] = c->c8_lo | ((z + c->c8_hi) << 16);
    if (kind == 0u) {
        w[34] = 640u;
        w[35] = 635u | (635u << 16);
        hi[10] = 23u | (635u << 16);
    }
    if (kind != 1u)
        hi[15] = (h * 11u) >> 1;
    hi[5]  = (zb + 1u) | ((c_n + 9u) << 16);
    hi[8]  = hi[12] = zb_cn;
    hi[16] = 1u | (zb << 16);
    hi[26] = zb;
    hi[28] = z3 | ((vb + 12u) << 16);
    hi[32] = hi[34] = hi[57] = vb_z3;
    hi[35] = z3 | ((vb + 2u) << 16);
    hi[48] = hi[51] = 4u | (z3 << 16);
    hi[55] = (z + 5u) | ((vb + 7u) << 16);
}

static __attribute__((noinline))
void k58_clone_row(struct k58_catalog *out, uint32_t dst_idx, uint32_t src_idx) {
    for (uint32_t i = 0; i < sizeof(k58_fields); ++i) {
        uint8_t *table = (uint8_t *)(uintptr_t)out->view[k58_fields[i]];
        uint32_t stride = k58_strides[i];
        k58_copy(table + dst_idx * stride, table + src_idx * stride, stride);
    }
}

static __attribute__((noinline))
void k58_set_timing(struct k58_catalog *out, uint32_t idx, uint32_t h, uint32_t v, uint32_t cnq) {
    uint32_t timing[6];
    timing[0] = timing[3] = h;
    timing[1] = timing[4] = v;
    timing[2] = timing[5] = cnq;
    k58_copy((void *)(uintptr_t)(out->view[11] + idx * 24u), timing, sizeof(timing));
    k58_copy((void *)(uintptr_t)(out->view[12] + idx * 24u), timing, sizeof(timing));
}

const struct k82x_spec k82x_specs[4] = {
    /* [0]=0x0882 (5760x3240), [1]=0x0822 (5024x3350), [2]=0x0823 (4672x3114),
     * [3]=0x5220 (3200x1792, 2x2 100p PAL, Z=75/E=11, x_orig=152, y_orig=268) */
    {K58_MODE,   5760u, 3240u,   0u,    0u,  0u, 0u},
    {K822_MODE,  5024u, 3350u, 660u, 1717u, 14u, 0u},
    {K823_MODE,  4672u, 3114u, 778u, 1599u, 16u, 0u},
    {K5220_MODE, 3200u, 1792u, 268u,  951u, 11u, 1u},
};

static __attribute__((noinline))
void k82x_apply_row(struct k58_catalog *out, uint32_t k, const struct k82x_spec *s) {
    uint32_t idx = K822_INDEX + k;
    uint32_t r10 = 49u - s->e;
    uint32_t z = 2u * r10 - 1u;
    uint32_t is2 = s->is_2x2;
    k58_clone_row(out, idx, is2 ? 5u : 23u);
    *(uint32_t *)(uintptr_t)(out->view[9] + idx * 28u) = is2 ? 0u : 2u;
    uint32_t pad = is2 ? 158u : ((5048u - s->w) >> 1);
    uint32_t x_orig = is2 ? 152u : (980u + pad);
    uint16_t *f5 = (uint16_t *)(uintptr_t)(out->view[5] + idx * 20u);
    f5[2] = (uint16_t)x_orig;
    f5[3] = s->y_orig;
    f5[9] = s->e;
    uint16_t *f8 = (uint16_t *)(uintptr_t)(out->view[8] + idx * 14u);
    f8[3] = (uint16_t)(x_orig << is2);
    f8[4] = (uint16_t)((s->y_orig << is2) + is2);
    f8[6] = (uint16_t)(s->e * 48u + 19u);
    uint16_t *primary = (uint16_t *)(uintptr_t)(out->view[13] + idx * 38u);
    primary[2] = primary[6] = (uint16_t)pad;
    primary[4] = s->w;
    primary[13] = s->h;
    if (is2) {
        ((uint16_t *)(uintptr_t)(out->view[7] + idx * 28u))[5] = 2u; /* VdNum=2 for HFR sub_4331C4 */
        primary[12] = primary[14] = 16u;
        k58_set_timing(out, idx, 360u, 2000u, 0u);
    }
    ((uint16_t *)(uintptr_t)(out->view[14] + idx * 38u))[13] = (uint16_t)z;
    uint16_t *derived = (uint16_t *)(uintptr_t)(out->view[17] + idx * 18u);
    derived[4] = (uint16_t)(r10 + 10u);
    derived[8] = s->drv8;
    struct k82x_aux *aux = &out->s35[k];
    k58_build_zaf_sgc(aux->zaf_sgc, z, s->e, is2 ? 360u : 356u, s->h, 1u + is2);
    k58_copy(aux->ipl0_2, (const void *)(uintptr_t)(is2 ? 0xc023a4u : 0xbf50b4u), sizeof(aux->ipl0_2));
    aux->ipl0_2[0] = ((uint32_t)s->y_orig << 16) | 0x0101u;
}

static __attribute__((noinline))
uint32_t k58_init_zaf_sgc(struct k58_catalog *out, uint32_t h, uint32_t z,
                          uint32_t e, uint32_t enabled) {
    if (__atomic_load_n(&out->zaf_sgc_valid, __ATOMIC_ACQUIRE))
        return !enabled || out->zaf_sgc_key[0] != h || out->zaf_sgc_key[1] != z || out->zaf_sgc_key[2] != e ? 9u : 0u;
    if (!enabled) return 0u;
    k58_build_zaf_sgc(out->zaf_sgc_table, z, e, h, 3240u, 0u);
    out->zaf_sgc_key[0] = h;
    out->zaf_sgc_key[1] = z;
    out->zaf_sgc_key[2] = e;
    __atomic_store_n(&out->zaf_sgc_valid, 1u, __ATOMIC_RELEASE);
    return 0u;
}

static __attribute__((noinline))
int k58_tune_valid(const volatile uint32_t *tune, uint32_t left) {
    uint32_t h = tune[0], v = tune[1];
    return left <= 1248u && !(left & 3u) &&
           h >= 300u && h <= 2000u && v >= 2000u && v <= 12000u;
}

static uint32_t k58_apply_row30(struct k58_catalog *out, uint32_t left) {
    const volatile uint32_t *tune = k58_tune;
    if (!k58_tune_valid(tune, left)) return 1u;
    uint32_t h = tune[0], v = tune[1], cnq = tune[2];
    uint32_t flags = tune[4];
    uint32_t r10 = k58_zaf_r10(tune[7]);
    uint32_t e = (tune[7] >> 16) & 0xffu;
    if (!e) e = 49u - r10;
    if (k58_init_zaf_sgc(out, h, 2u * r10 - 1u, e, !(flags & 8u))) return 9u;
    k58_clone_row(out, K58_INDEX, 9u);
    uint16_t *header = (uint16_t *)(uintptr_t)(out->view[9] + K58_INDEX * 28);
    header[4] = (flags & 2u) ? 2u : 1u;
    uint32_t r06_07 = tune[5] ? tune[5] : 0x030fu;
    uint32_t y_orig = (r06_07 > 81u) ? (r06_07 - 81u) : 0u;
    uint16_t *f5 = (uint16_t *)(uintptr_t)(out->view[5] + K58_INDEX * 20);
    f5[2] = (uint16_t)left;
    f5[3] = (uint16_t)y_orig;
    uint16_t *f8 = (uint16_t *)(uintptr_t)(out->view[8] + K58_INDEX * 14);
    f8[3] = (uint16_t)left;
    f8[4] = (uint16_t)y_orig;
    f8[5] = 1u;
    uint16_t *primary = (uint16_t *)(uintptr_t)(out->view[13] + K58_INDEX * 38);
    primary[2] += left;
    primary[4] = 5760;
    primary[6] += 1248 - left;
    primary[13] = 3240;
    uint16_t *secondary = (uint16_t *)(uintptr_t)(out->view[14] + K58_INDEX * 38);
    uint16_t *derived = (uint16_t *)(uintptr_t)(out->view[17] + K58_INDEX * 18);
    if (flags & 8u) {
        secondary[13] = 0;
        derived[4] = 0;
        f5[9] = 0;
        f8[6] = 0;
    } else {
        secondary[13] = (uint16_t)(2u * r10 - 1u);
        derived[4] = (uint16_t)(r10 + 10u);
        f5[9] = (uint16_t)e;
        f8[6] = (uint16_t)(e * 48u + 19u);
    }
    derived[8] = 1660;
    if (flags & 1u) {
        header[5] = 0x010bu;
        uint8_t *f7 = (uint8_t *)(uintptr_t)(out->view[7] + K58_INDEX * 28);
        *(uint16_t *)(f7 + 4) = 402u;
        *(uint32_t *)(f7 + 12) = 0x41c00000u;
        derived[6] = 2500u;
    }
    k58_set_timing(out, K58_INDEX, h, v, cnq);
    return 0;
}

__attribute__((noinline)) uint32_t k58_catalog_build(struct k58_catalog *out, const uint32_t *stock,
                                                     uint32_t left) {
    static const uint32_t expected[18] = {
        0xc995a4, 30, 0xc98330, 0, 0x1fd1224, 0xc983a8,
        0xd95aa8, 0xc99230, 0xd96394, 0xc98600, 0xc98948,
        0xc98ab0, 0xc98d80, 0xd95aac, 0xd95f20, 0xc99050,
        0xc99578, 0xd96538
    };
    if (!out || !stock || ((uintptr_t)out & 3u) || !k58_tune_valid(k58_tune, left))
        return 1;
    for (uint32_t i = 0; i < 18; ++i)
        if (i == 3 ? stock[i] > 1 : stock[i] != expected[i]) return 2;
    const uint32_t *keys = (const uint32_t *)(uintptr_t)stock[2];
    if (keys[5] != 0x5002 || keys[9] != 0x880 || keys[23] != 0x821) return 3;
    for (uint32_t i = 0; i < 30; ++i)
        for (uint32_t k = 0; k < 4u; ++k)
            if (keys[i] == k82x_specs[k].mode) return 3;
    k58_zero(out, sizeof(*out));
    k58_copy(out->view, stock, sizeof(out->view));
    k58_copy(out->keys, keys, 30 * sizeof(*keys));
    for (uint32_t k = 0; k < 4u; ++k)
        out->keys[K58_INDEX + k] = k82x_specs[k].mode;
    k58_copy(out->requests, (const void *)(uintptr_t)stock[4], 30 * K58_REQUEST_BYTES);
    uint32_t used = 0;
    for (uint32_t i = 0; i < sizeof(k58_fields); ++i) {
        uint32_t field = k58_fields[i], stride = k58_strides[i];
        used = (used + 3u) & ~3u;
        uint8_t *table = out->tables + used;
        if (used + K58_COUNT * stride > sizeof(out->tables)) return 4;
        const uint8_t *source = (const uint8_t *)(uintptr_t)stock[field];
        k58_copy(table, source, 30 * stride);
        out->view[field] = (uint32_t)(uintptr_t)table;
        used += K58_COUNT * stride;
    }
    if (k58_apply_row30(out, left)) return 1;
    for (uint32_t k = 0; k < 3u; ++k)
        k82x_apply_row(out, k, &k82x_specs[k + 1u]);
    out->view[2] = (uint32_t)(uintptr_t)out->keys;
    out->view[4] = (uint32_t)(uintptr_t)out->requests;
    out->view[1] = K58_COUNT;
    return 0;
}

static __attribute__((noinline))
uint32_t k58_rebuild_request(struct k58_catalog *out, uint8_t *controller) {
    uint8_t auxiliary[K58_REQUEST_BYTES] __attribute__((aligned(4)));
    typedef uint32_t (*build)(void *, const void *, const void *, uint32_t, void *, void *);
    for (uint32_t k = 0; k < 4u; ++k) {
        uint32_t idx = K58_INDEX + k;
        uint32_t tslot = (k == 1u || k == 2u) ? (11u + (out->view[3] & 1u)) : 12u;
        k58_zero(auxiliary, sizeof(auxiliary));
        ((build)0x348ea5u)(out->view, controller + 0x548,
            (const void *)(uintptr_t)(out->view[tslot] + idx * 24u), idx,
            out->requests[idx], auxiliary);
        const uint8_t *request = out->requests[idx];
        if (*(const uint32_t *)(request + 0x20) != out->keys[idx] ||
            *(const uint16_t *)(request + 0x50) != k82x_specs[k].w ||
            *(const uint16_t *)(request + 0x62) != k82x_specs[k].h)
            return 7;
    }
    return 0;
}

__attribute__((noinline)) uint32_t k58_catalog_attach(struct k58_catalog *out) {
    uint8_t *controller = (uint8_t *)0x12ba16cu;
    uint32_t **slot = (uint32_t **)(controller + 0x684);
    if (*(uint32_t *)controller != 0xc98220u) return 5;
    uint32_t *stock = __atomic_load_n(slot, __ATOMIC_ACQUIRE);
    if (stock != (uint32_t *)(controller + 0x68c)) return 6;
    uint32_t rc = k58_catalog_build(out, stock, ((const volatile uint32_t *)k58_tune)[3]);
    if (rc) return rc;
    rc = k58_rebuild_request(out, controller);
    if (rc) return rc;
    if (!__atomic_compare_exchange_n(slot, &stock, out->view, 0, __ATOMIC_RELEASE, __ATOMIC_ACQUIRE))
        return 8;
    return 0;
}

__attribute__((noinline)) uint32_t k58_catalog_refresh(struct k58_catalog *out) {
    uint8_t *controller = (uint8_t *)0x12ba16cu;
    uint32_t **slot = (uint32_t **)(controller + 0x684);
    if (*(uint32_t *)controller != 0xc98220u) return 5;
    if (__atomic_load_n(slot, __ATOMIC_ACQUIRE) != out->view) return 6;
    uint32_t rc = k58_apply_row30(out, ((const volatile uint32_t *)k58_tune)[3]);
    if (rc) return rc;
    return k58_rebuild_request(out, controller);
}

uint32_t k58_stage_bytes(void *self, uint32_t index) {
    if (index < K58_INDEX) {
        ((void (*)(void *, uint32_t))0x89aa87u)(self, index);
        return 0;
    }
    if (index >= K58_COUNT) return 1;
    static const uint8_t addresses[10] = {1, 4, 5, 6, 7, 8, 9, 14, 16, 25};
    uint8_t values[10];
    uint32_t col = 14u;
    if (index >= K822_INDEX) {
        /* 0x0822 (col14), 0x0823 (col14), 0x5220 (col2, 3200x1792 2x2 100p Z=75/E=11). */
        static const uint8_t k82x_vals[3][10] = {
            {0x15u, 1u, 5u, 0xe5u, 2u, 0x95u, 6u, 0x0eu, 0x23u, 0x2du},
            {0x15u, 1u, 5u, 0x5bu, 3u, 0x1fu, 6u, 0x10u, 0x21u, 0x2bu},
            {0x08u, 1u, 5u, 0x63u, 2u, 0x93u, 3u, 0x0bu, 0x26u, 0x30u},
        };
        if (index == K5220_INDEX) col = 2u;
        k58_copy(values, k82x_vals[index - K822_INDEX], 10u);
    } else {
        const volatile uint32_t *tune = k58_tune;
        uint32_t flags = tune[4];
        col = (flags & 4u) ? 6u : 14u;
        uint32_t r06_07 = tune[5] ? tune[5] : 0x030fu;
        uint32_t r08_09 = tune[6] ? tune[6] : 0x065eu;
        uint32_t packed = tune[7];
        uint32_t r01 = (packed & 0xffu) ? (packed & 0xffu) : 0x03u;
        uint32_t zaf_r10 = k58_zaf_r10(packed);
        uint32_t zaf_r0e = (packed >> 16) & 0xffu;
        if (!zaf_r0e) zaf_r0e = (zaf_r10 < 49u) ? (49u - zaf_r10) : 8u;
        values[0] = (uint8_t)r01;
        values[1] = (flags & 8u) ? 0x00u : 0x01u;
        values[2] = (flags & 8u) ? 0x01u : 0x05u;
        values[3] = (uint8_t)(r06_07 & 0xffu);
        values[4] = (uint8_t)((r06_07 >> 8) & 0xffu);
        values[5] = (uint8_t)(r08_09 & 0xffu);
        values[6] = (uint8_t)((r08_09 >> 8) & 0xffu);
        values[7] = (flags & 8u) ? 0u : (uint8_t)zaf_r0e;
        values[8] = (flags & 8u) ? 0u : (uint8_t)zaf_r10;
        values[9] = (flags & 8u) ? 0u : (uint8_t)(zaf_r10 + 10u);
    }
    for (uint32_t i = 0; i < 129; ++i) {
        const uint8_t *row = (const uint8_t *)(uintptr_t)(0xfb33ec + 24 * i);
        volatile uint8_t *dst = *(volatile uint8_t * const *)row;
        uint16_t address = *(const uint16_t *)(dst - 2);
        uint8_t value = row[4 + col];
        for (uint32_t j = 0; j < 10; ++j)
            if (address == addresses[j]) value = values[j];
        *dst = value;
    }
    return 0;
}

extern uint32_t k58_arfocus_orig_call(uint32_t a1);

uint32_t k58_arfocus_window_impl(uint32_t a1) {
    if (!a1 || *(const volatile uint32_t *)0x011d09e8u != 0x0882u)
        return k58_arfocus_orig_call(a1);
    uint32_t *obj = (uint32_t *)(uintptr_t)a1;
    uint32_t rx = obj[9], ry = obj[10], rw = obj[11], rh = obj[12];
    uint32_t x0 = obj[15], y0 = obj[16], dx = obj[17], dy = obj[18];
    uint32_t sc = obj[19], sr = obj[20], cc = obj[21], cr = obj[22];
    if (!rw || !rh || !dx || !dy || !cc || !cr)
        return k58_arfocus_orig_call(a1);
    uint32_t mx = (rw * 2458u) >> 16;
    uint32_t my = (rh * 2913u) >> 16;
    uint32_t x_lo = rx + mx, x_hi = rx + rw - mx;
    uint32_t y_lo = ry + my, y_hi = ry + rh - my;
    uint32_t cmax = sc + cc - 1u, rmax = sr + cr - 1u;
    uint32_t c0 = sc, c1 = cmax, r0 = sr, r1 = rmax;
    while (c0 < cmax && x0 + c0 * dx < x_lo) c0++;
    while (c1 > c0 && x0 + c1 * dx > x_hi) c1--;
    while (r0 < rmax && y0 + r0 * dy < y_lo) r0++;
    while (r1 > r0 && y0 + r1 * dy > y_hi) r1--;
    if (c1 <= c0 || r1 <= r0)
        return k58_arfocus_orig_call(a1);
    obj[19] = c0; obj[20] = r0;
    obj[21] = c1 - c0 + 1u; obj[22] = r1 - r0 + 1u;
    uint32_t ret = k58_arfocus_orig_call(a1);
    obj[19] = sc; obj[20] = sr; obj[21] = cc; obj[22] = cr;
    return ret;
}
