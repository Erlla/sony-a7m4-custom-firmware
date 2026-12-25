/* Variable Gamma endpoint validation for AP (AArch64 appFw.so).
 *
 * Replaces stock fixed-endpoint checks in live_valid (0x903bab8) and
 * gamma_valid (0x903d158), matching native/custom-lut/gamma-endpoints:
 *   - Photo and Live Gamma records accept any nonzero 18-bit endpoint (1..262143)
 *   - Curve must start at 0, be nondecreasing, stay within 0..262143
 *   - Record endpoint control word at offset 0x220 (bytes 544..547) must match Y[128]
 *   - Sampling segment exponents (sum == 128) and all non-endpoint control bytes
 *     (offsets 528..543 and 548..571) remain strictly validated against M4 templates.
 *
 * Pure freestanding C, zero writable globals, zero dynamic relocations (ASLR-safe).
 */
#include <stdint.h>

#define PC_OK       0
#define PC_ARGUMENT 1
#define PC_SIZE     2
#define PC_RANGE    3
#define PC_PROFILE  5

static const uint16_t lut_gamma_widths[12] = {
    32, 32, 64, 128, 256, 512, 1024, 2048, 4096, 8192, 16384, 32768
};

static const uint8_t lut_live_metadata[44] = {
    0, 0, 0, 0, 0, 0, 0, 0, 16, 0, 1, 50, 6, 0, 0, 0,
    220, 223, 1, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0
};

static const uint8_t lut_pc_profiles[4][44] = {
    {0, 0, 0, 0, 0, 0, 0, 0, 16, 0, 1, 48, 3, 0, 0, 0, 128, 255, 1, 0,
     0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
    {0, 0, 0, 0, 0, 0, 0, 0, 16, 0, 1, 48, 6, 0, 0, 0, 128, 255, 1, 0,
     0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
    {0, 0, 0, 0, 0, 0, 0, 0, 16, 0, 1, 49, 3, 0, 0, 0, 129, 255, 1, 0,
     0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
    {0, 0, 0, 0, 0, 0, 0, 0, 16, 0, 1, 49, 6, 0, 0, 0, 129, 255, 1, 0,
     0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0}
};

static inline uint32_t lut_rd32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static int lut_check_intervals(const uint8_t *s) {
    uint32_t intervals = 0;
    for (unsigned i = 0; i < 12; i++) {
        uint32_t e = s[516 + i];
        if (e > 15 || !(lut_gamma_widths[i] >> e))
            return PC_RANGE;
        intervals += 1u << e;
    }
    return intervals == 128 ? PC_OK : PC_RANGE;
}

static int lut_check_curve_and_endpoint(const uint8_t *s) {
    uint32_t previous = 0;
    for (unsigned i = 0; i < 129; i++) {
        uint32_t v = lut_rd32(s + i * 4);
        if (v > 262143u || (i && v < previous))
            return PC_RANGE;
        previous = v;
    }
    if (lut_rd32(s) != 0 || !previous || lut_rd32(s + 0x220) != previous)
        return PC_PROFILE;
    return PC_OK;
}

int lut_live_valid(const uint8_t *s, uint32_t n, uint32_t context) {
    if (!s)
        return PC_ARGUMENT;
    if (n != 572 && n != 576)
        return PC_SIZE;
    if (context != 6)
        return PC_PROFILE;
    if (n == 576) {
        for (unsigned i = 572; i < 576; i++) {
            if (s[i])
                return PC_PROFILE;
        }
    }
    int rc = lut_check_intervals(s);
    if (rc)
        return rc;
    /* Preserve all live controls except the 4-byte endpoint word at 0x220. */
    for (unsigned i = 0; i < 44; i++) {
        if ((i < 16 || i >= 20) && s[528 + i] != lut_live_metadata[i])
            return PC_PROFILE;
    }
    return lut_check_curve_and_endpoint(s);
}

int lut_gamma_valid(const uint8_t *s, uint32_t n, uint32_t ctx) {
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
    int rc = lut_check_intervals(s);
    if (rc)
        return rc;
    int profile_matches = 0;
    for (unsigned p = 0; p < 4; p++) {
        int equal = ((ctx == 6) == ((p & 1u) == 1u));
        /* The endpoint word at 0x220 follows Y[128]. All other bytes are fixed. */
        for (unsigned i = 0; i < 44; i++) {
            if ((i < 16 || i >= 20) && s[528 + i] != lut_pc_profiles[p][i])
                equal = 0;
        }
        if (equal)
            profile_matches = 1;
    }
    if (!profile_matches)
        return PC_PROFILE;
    return lut_check_curve_and_endpoint(s);
}

/* Main 6.17 R3: Picture Profile ON + Custom Creative Look hang fix.
 * When Picture Profile is ON (0x1c6345c() != 0 -> n6_control.domain_ok == 0), n6_step (0x9006460)
 * now delivers OG_LUT_ERR_PP_ON (-0x582) via p4c_report instead of withholding the receipt forever.
 * - og_lut_write_pp_status(): writes the Chinese status literal into p4_gui_context->status (+0x22d4, 96B).
 * - og_lut_ui_bind_pp_label(): intercepts lut_ui_bind_label (0x904ed00) and binds UXC resource
 *   0x0204e89a ("已开启图片配置文件，自定义创意外观不会生效" / "已開啟相片設定檔，自訂風格外觀不會生效" /
 *   "Picture Profile On: Look inactive") across all 34 languages, preserving 100% of old LUT prompts! */
extern void *volatile lut_gui_context_ptr;

static const char lut_pp_off_zh[] = "已开启图片配置文件，自定义创意外观不会生效";
_Static_assert(sizeof(lut_pp_off_zh) == 64u && sizeof(lut_pp_off_zh) <= 96u, "PP-ON status must fit p4_gui_context->status[96]");

void og_lut_write_pp_status(void) {
    uint8_t *q = (uint8_t *)lut_gui_context_ptr;
    if (!q)
        return;
    char *dst = (char *)(q + 0x22d4u);
    for (unsigned i = 0; i < sizeof(lut_pp_off_zh); i++)
        dst[i] = lut_pp_off_zh[i];
}

int32_t og_lut_ui_bind_pp_label(void *param, uint32_t param_bytes, const char *text, uint32_t text_bytes) {
    if (!param || ((uintptr_t)param & 7u) || param_bytes < 0x658u ||
        !text || text_bytes != sizeof(lut_pp_off_zh))
        return -1;
    for (unsigned i = 0; i < sizeof(lut_pp_off_zh); i++) {
        if (text[i] != lut_pp_off_zh[i])
            return -1;
    }
    uint8_t *p = (uint8_t *)param;
    *(uint32_t *)(void *)(p + 0x30u) = 0x0204e89au;
    for (unsigned j = 0; j < 0x2e8u; j++)
        p[0x58u + j] = 0u;
    p[0x2cu] = 1u;
    return 0;
}
