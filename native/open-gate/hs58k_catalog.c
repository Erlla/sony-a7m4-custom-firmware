/* Private catalog extension for 5760x3240 PAL 50p (mode 0x0882).
 * Ported from xcsilent/a7iv-video-extensions (Apache-2.0, commit 32c744a).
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

static __attribute__((noinline)) void k58_build_zaf_sgc(uint32_t *w, uint32_t z, uint32_t e, uint32_t h) {
    k58_copy(w, (const void *)0xc12a40u, 624u);
    w[0x004u / 4u] = 0x0dc8u | ((z + 4u) << 16);
    w[0x00cu / 4u] = 0x0dc0u | (z << 16);
    w[0x014u / 4u] = 0x0dbcu | (z << 16);
    w[0x034u / 4u] = e | (0x0dc0u << 16);
    w[0x038u / 4u] = z | (2u << 16);
    w[0x03cu / 4u] = e | (0x0dbcu << 16);
    w[0x040u / 4u] = z;
    w[0x0a4u / 4u] = z + 25u;
    w[0x0b4u / 4u] = 3240u + z + 102u;
    w[0x0c8u / 4u] = 24u | ((z + 85u) << 16);
    w[0x088u / 4u] = 640u;
    w[0x08cu / 4u] = 635u | (635u << 16);
    w[0x128u / 4u] = 23u | (635u << 16);
    w[0x114u / 4u] = (z + 24u) | (644u << 16);
    w[0x120u / 4u] = (z + 23u) | (635u << 16);
    w[0x130u / 4u] = (z + 23u) | (635u << 16);
    w[0x13cu / 4u] = (h * 11u) / 2u;
    w[0x140u / 4u] = 1u | ((z + 23u) << 16);
    w[0x168u / 4u] = z + 23u;
    w[0x170u / 4u] = (z + 3u) | (452u << 16);
    w[0x180u / 4u] = (z + 3u) | (440u << 16);
    w[0x188u / 4u] = (z + 3u) | (440u << 16);
    w[0x18cu / 4u] = (z + 3u) | (442u << 16);
    w[0x1c0u / 4u] = 4u | ((z + 3u) << 16);
    w[0x1ccu / 4u] = 4u | ((z + 3u) << 16);
    w[0x1dcu / 4u] = (z + 5u) | (447u << 16);
    w[0x1e4u / 4u] = (z + 3u) | (440u << 16);
}

static __attribute__((noinline))
uint32_t k58_init_zaf_sgc(struct k58_catalog *out, uint32_t h, uint32_t z,
                          uint32_t e, uint32_t enabled) {
    if (__atomic_load_n(&out->zaf_sgc_valid, __ATOMIC_ACQUIRE))
        return !enabled || out->zaf_sgc_key[0] != h || out->zaf_sgc_key[1] != z || out->zaf_sgc_key[2] != e ? 9u : 0u;
    if (!enabled) return 0u;
    k58_build_zaf_sgc(out->zaf_sgc_table, z, e, h);
    out->zaf_sgc_key[0] = h;
    out->zaf_sgc_key[1] = z;
    out->zaf_sgc_key[2] = e;
    __atomic_store_n(&out->zaf_sgc_valid, 1u, __ATOMIC_RELEASE);
    return 0u;
}

static uint32_t k58_apply_row30(struct k58_catalog *out, uint32_t left) {
    const volatile uint32_t *tune = k58_tune;
    uint32_t timing[6];
    timing[0] = timing[3] = tune[0];
    timing[1] = timing[4] = tune[1];
    timing[2] = timing[5] = tune[2];
    uint32_t flags = tune[4];
    if (left > 1248u || (left & 3u) ||
        timing[0] < 300u || timing[0] > 2000u ||
        timing[1] < 2000u || timing[1] > 12000u)
        return 1;
    uint32_t r10 = k58_zaf_r10(tune[7]);
    uint32_t e = (tune[7] >> 16) & 0xffu;
    if (!e) e = 49u - r10;
    if (k58_init_zaf_sgc(out, timing[0], 2u * r10 - 1u, e, !(flags & 8u))) return 9u;
    for (uint32_t i = 0; i < sizeof(k58_fields); ++i) {
        uint8_t *table = (uint8_t *)(uintptr_t)out->view[k58_fields[i]];
        uint32_t stride = k58_strides[i];
        k58_copy(table + K58_INDEX * stride, table + 9 * stride, stride);
    }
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
    k58_copy((void *)(uintptr_t)(out->view[12] + K58_INDEX * 24), timing, sizeof(timing));
    k58_copy((void *)(uintptr_t)(out->view[11] + K58_INDEX * 24), timing, sizeof(timing));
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
    const volatile uint32_t *tune = k58_tune;
    uint32_t h = tune[0], v = tune[1];
    if (!out || !stock || ((uintptr_t)out & 3u) || left > 1248 || (left & 3u) ||
        h < 300u || h > 2000u || v < 2000u || v > 12000u)
        return 1;
    for (uint32_t i = 0; i < 18; ++i)
        if (i == 3 ? stock[i] > 1 : stock[i] != expected[i]) return 2;
    const uint32_t *keys = (const uint32_t *)(uintptr_t)stock[2];
    if (keys[9] != 0x880) return 3;
    for (uint32_t i = 0; i < 30; ++i)
        if (keys[i] == K58_MODE) return 3;
    k58_zero(out, sizeof(*out));
    k58_copy(out->view, stock, sizeof(out->view));
    k58_copy(out->keys, keys, 30 * sizeof(*keys));
    out->keys[K58_INDEX] = K58_MODE;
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
    out->view[2] = (uint32_t)(uintptr_t)out->keys;
    out->view[4] = (uint32_t)(uintptr_t)out->requests;
    out->view[1] = K58_COUNT;
    return 0;
}

static uint32_t k58_rebuild_request(struct k58_catalog *out, uint8_t *controller) {
    uint8_t auxiliary[K58_REQUEST_BYTES] __attribute__((aligned(4)));
    k58_zero(auxiliary, sizeof(auxiliary));
    typedef uint32_t (*build)(void *, const void *, const void *, uint32_t, void *, void *);
    ((build)0x348ea5u)(out->view, controller + 0x548,
        (const void *)(uintptr_t)(out->view[12] + K58_INDEX * 24), K58_INDEX,
        out->requests[K58_INDEX], auxiliary);
    const uint8_t *request = out->requests[K58_INDEX];
    if (*(const uint32_t *)(request + 0x20) != K58_MODE ||
        *(const uint16_t *)(request + 0x50) != 5760 ||
        *(const uint16_t *)(request + 0x62) != 3240)
        return 7;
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
    if (index != K58_INDEX) return 1;
    const volatile uint32_t *tune = k58_tune;
    uint32_t flags = tune[4];
    uint32_t col = (flags & 4u) ? 6u : 14u;
    uint32_t r06_07 = tune[5] ? tune[5] : 0x030fu;
    uint32_t r08_09 = tune[6] ? tune[6] : 0x065eu;
    uint32_t packed = tune[7];
    uint32_t r01 = (packed & 0xffu) ? (packed & 0xffu) : 0x03u;
    uint32_t zaf_r10 = k58_zaf_r10(packed);
    uint32_t zaf_r0e = (packed >> 16) & 0xffu;
    if (!zaf_r0e) zaf_r0e = (zaf_r10 < 49u) ? (49u - zaf_r10) : 8u;
    static const uint16_t addresses[10] = {1, 4, 5, 6, 7, 8, 9, 14, 16, 25};
    uint8_t values[10];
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
