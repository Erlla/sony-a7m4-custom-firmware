/* Variable Gamma endpoint validation for CP (ARM32/Thumb-2 cpapp-b.bin).
 *
 * Replaces the 3 existing gamma validation functions IN-PLACE inside the
 * CRC-verified RX region 0x00120000..0x00128000 (extended CRC @ 0xba5a14):
 *   1) live_valid.part.0  @ 0x00126070..0x0012610c (156 B)
 *   2) p6n_validate_pair  @ 0x001262a8..0x001264ec (580 B)
 *   3) gamma_valid        @ 0x00126710..0x00126818 (264 B)
 *
 * Matches native/custom-lut/gamma-endpoints/source-changes.patch verbatim:
 *   - Photo and Live Gamma accept any nonzero 18-bit endpoint (1..262143)
 *   - Record endpoint word at offset 0x220 must equal Y[128]
 *   - Derived strength envelopes (p6n_validate_pair) check the reachable
 *     blended endpoint range [mixed(st, 1, s), mixed(st, 262143, s)]
 *   - Non-endpoint hardware control bytes and segment intervals remain strict.
 */
#include <stdint.h>

#define PC_OK       0
#define PC_ARGUMENT 1
#define PC_SIZE     2
#define PC_RANGE    3
#define PC_PROFILE  5

/* Existing helpers and rodata already present in cpapp-b.bin (0x126000..0x126b1c): */
extern uint32_t cp_rd32(const uint8_t *p);                                             /* 0x00126001 */
extern int pc_coeff_decode(const uint8_t *s, uint32_t n, uint8_t *d, uint32_t cap);   /* 0x00126819 */
extern int pc_matrix_domain(const uint8_t *s, uint32_t n, uint8_t *d, uint32_t cap);  /* 0x001268af */
extern const uint16_t cp_widths[12];                                                   /* 0x0012624c */
extern const uint8_t cp_live_metadata[44];                                             /* 0x00126264 */
extern const uint8_t cp_pc_profiles[4][44];                                            /* 0x00126a6c */
extern const int8_t cp_low[8];                                                         /* 0x0012650c */
extern const int8_t cp_hi[8];                                                          /* 0x00126504 */

static inline int16_t rd_s16(const uint8_t *p) {
    return (int16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static inline uint32_t mixed(uint32_t a, uint32_t b, uint32_t s) {
    return (a * (10u - s) + b * s + 5u) / 10u;
}

__attribute__((noinline, section(".cp_gamma_live_helpers")))
static int cp_check_intervals(const uint8_t *s) {
    uint32_t intervals = 0;
    for (unsigned i = 0; i < 12; i++) {
        uint32_t e = s[516 + i];
        if (e > 15 || !(cp_widths[i] >> e))
            return PC_RANGE;
        intervals += 1u << e;
    }
    return intervals == 128 ? PC_OK : PC_RANGE;
}

__attribute__((noinline, section(".cp_gamma_photo_helpers")))
static int cp_check_curve_and_endpoint(const uint8_t *s) {
    uint32_t previous = 0;
    for (unsigned i = 0; i < 129; i++) {
        uint32_t v = cp_rd32(s + i * 4);
        if (v > 262143u || v < previous)
            return PC_RANGE;
        previous = v;
    }
    if (cp_rd32(s) != 0 || !previous || cp_rd32(s + 0x220) != previous)
        return PC_PROFILE;
    return PC_OK;
}

__attribute__((section(".cp_gamma_live_entry")))
int cp_live_valid_part0(const uint8_t *s) {
    int rc = cp_check_intervals(s);
    if (rc)
        return rc;
    for (unsigned i = 0; i < 44; i++) {
        if (i == 16)
            i = 20;
        if (s[528 + i] != cp_live_metadata[i])
            return PC_PROFILE;
    }
    return cp_check_curve_and_endpoint(s);
}

__attribute__((section(".cp_gamma_photo_entry")))
int cp_gamma_valid(const uint8_t *s, uint32_t n, uint32_t ctx) {
    if (!s)
        return PC_ARGUMENT;
    if (n != 572 && n != 576)
        return PC_SIZE;
    if (ctx > 6)
        return PC_RANGE;
    if (n == 576) {
        for (unsigned i = 572; i < 576; i++) {
            if (s[i])
                return PC_PROFILE;
        }
    }
    int rc = cp_check_intervals(s);
    if (rc)
        return rc;
    int profile_matches = 0;
    for (unsigned p = 0; p < 4; p++) {
        int equal = ((ctx == 6) == ((p & 1u) == 1u));
        for (unsigned i = 0; i < 44; i++) {
            if (i == 16)
                i = 20;
            if (s[528 + i] != cp_pc_profiles[p][i])
                equal = 0;
        }
        if (equal)
            profile_matches = 1;
    }
    if (!profile_matches)
        return PC_PROFILE;
    return cp_check_curve_and_endpoint(s);
}

static int p6_gamma_check(const uint8_t *p, unsigned branch, unsigned context, unsigned strength) {
    uint32_t st = branch ? 122368u : (context == 6 ? 130946u : 131001u);
    uint32_t endpoint = cp_rd32(p + 512);
    if (cp_rd32(p) != 0 || cp_rd32(p + 0x220) != endpoint)
        return PC_PROFILE;
    if (endpoint < mixed(st, 1u, strength) || endpoint > mixed(st, 262143u, strength))
        return PC_RANGE;
    unsigned profile_matches = 0;
    for (unsigned tmpl = 0; tmpl < (branch ? 1u : 2u); tmpl++) {
        unsigned profile = tmpl * 2u + (context == 6);
        unsigned ok = 1;
        for (unsigned i = 0; i < 44; i++) {
            if (i == 16)
                i = 20;
            uint8_t want = branch ? cp_pc_profiles[1][i] : cp_pc_profiles[profile][i];
            if (branch && i == 11)
                want = 50;
            if (p[528 + i] != want)
                ok = 0;
        }
        if (ok)
            profile_matches = 1;
    }
    if (!profile_matches)
        return PC_PROFILE;
    int rc = cp_check_intervals(p);
    if (rc)
        return rc;
    return cp_check_curve_and_endpoint(p);
}

__attribute__((section(".cp_gamma_p6_entry")))
int cp_p6n_validate_pair(const uint8_t *p, const uint8_t *l, uint32_t strength, uint8_t domains[24]) {
    if (!p || !l || !domains || strength < 1 || strength > 10)
        return PC_ARGUMENT;
    uint8_t absolute[48];
    for (unsigned b = 0; b < 2; b++) {
        const uint8_t *s = b ? l : p;
        int rc = pc_coeff_decode(s, 48, absolute, 48);
        if (rc)
            return rc;
        rc = pc_matrix_domain(s + 48, 576, domains + b * 12, 12);
        if (rc)
            return rc;
        for (unsigned k = 0; k < (b ? 1u : 7u); k++) {
            rc = p6_gamma_check(s + 624 + 572 * k, b, b ? 6 : k, strength);
            if (rc)
                return rc;
        }
    }
    for (unsigned k = 0; k < 8; k++) {
        int x = rd_s16(p + 4628 + 2 * k);
        if (x < cp_low[k] || x > cp_hi[k])
            return PC_RANGE;
    }
    return PC_OK;
}
