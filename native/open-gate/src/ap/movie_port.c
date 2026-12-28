/* GPL-3.0. Install unified 21-row MID 34 Movie File Format menu once all five registries populate.
 * Routes OG 3:2 rows (5641..5644) to og_native_menu_disabled() (Proxy OFF required)
 * and 3.5K HD rows (5645..5646) to og_native_menu_disabled_hd() (Proxy allowed).
 */
#include "movie_port.h"
#include "native_menu.h"
#include "movie_adapter.h"
#include "og_config.h"

extern const unsigned char native_file_format_leaf[];
extern uint32_t previous_option_disabled(void *, uint32_t);
extern uint32_t previous_cached_option_disabled(void *, uint32_t);
extern int og_movie_or_still_menu_allowed(void);
extern int og_manual_apsc_crop_active(void);
extern uint32_t ap_cdng_option_disabled_reason(uint32_t alias);
extern uint32_t ap_lut_effective_log_profile(void);

static void *maps[OG_REG_COUNT];
static unsigned collected;
static int installed;

static int custom_option_disabled(uint32_t alias, uint32_t *out)
{
    if (alias == OG_NATIVE_ALIAS_4K || alias == OG_NATIVE_ALIAS_57K) {
        *out = (uint32_t)og_native_menu_disabled();
        return 1;
    }
    if (alias == OG_NATIVE_ALIAS_35K_HS_OG || alias == OG_NATIVE_ALIAS_35K_S_OG) {
        *out = (uint32_t)og_native_menu_disabled_35k_og();
        return 1;
    }
    if (alias == OG_NATIVE_ALIAS_35K_S_HD || alias == OG_NATIVE_ALIAS_35K_HS_HD) {
        *out = (uint32_t)og_native_menu_disabled_hd();
        return 1;
    }
    if (alias == OG_NATIVE_ALIAS_58K_4K) {
        *out = (uint32_t)og_native_menu_disabled_58k_4k();
        return 1;
    }
    if (alias == OG_NATIVE_ALIAS_58K_HD) {
        *out = (uint32_t)og_native_menu_disabled_58k_hd();
        return 1;
    }
    if (alias == OG_NATIVE_ALIAS_FF_S4K || alias == OG_NATIVE_ALIAS_FF_HS4K) {
        if (!og_movie_or_still_menu_allowed() || og_manual_apsc_crop_active()) {
            *out = 1u;
            return 1;
        }
        if (installed) {
            *out = (uint32_t)(alias == OG_NATIVE_ALIAS_FF_S4K
                                  ? og_native_menu_disabled_ff_s4k()
                                  : og_native_menu_disabled_ff_hs4k());
            return 1;
        }
    }
    /* v6.58 Live RAW Video Resolution (MID 32: 0x7a..0x7d, 5652, 5653) & Frame Rate (MID 30: 0x71..0x75)
     * gray-out: bypasses vtB cache[alias].byte[3] so switching MID 72 compression or MID 32 resolution
     * immediately updates disabled state without exiting Menu! */
    if ((alias >= 0x0071u && alias <= 0x0075u) ||
        (alias >= 0x007au && alias <= 0x007du) ||
        alias == 5652u || alias == 5653u) {
        *out = ap_cdng_option_disabled_reason(alias) ? 1u : 0u;
        return 1;
    }
    /* Path C: Live-disable Sony built-in Select LUT presets s709 (0x878) & 709(800%) (0x879)
     * whenever ARRI LogC3 or RED Log3G10 is active (bypasses stale vtB menu cache too). */
    if ((alias == 0x0878u || alias == 0x0879u) && ap_lut_effective_log_profile() != 0u) {
        *out = 1u;
        return 1;
    }
    /* Bypass stale vtB cache ([0x5a53150]) for PRM 0x055c
     * S&Q Frame Rate (0x015b/0x015c=120/100fps, 0x0161..0x0168=15..1fps) & PRM 0x0558 S&Q Rec FPS
     * (0x0143/0x0144=120p/100p) -> evaluate og_native_option_predicate(alias - 0x36) live! */
    if (alias == 0x0143u || alias == 0x0144u ||
        alias == 0x015bu || alias == 0x015cu ||
        (alias >= 0x0161u && alias <= 0x0168u)) {
        og_native_predicate fn = og_native_option_predicate(alias - 0x36u);
        *out = (fn && fn()) ? 1u : 0u;
        return 1;
    }
    return 0;
}

uint32_t port_option_disabled(void *mgr, uint32_t alias)
{
    uint32_t res;
    if (custom_option_disabled(alias, &res))
        return res;
    return previous_option_disabled(mgr, alias);
}

uint32_t port_cached_option_disabled(void *mgr, uint32_t alias)
{
    uint32_t res;
    if (custom_option_disabled(alias, &res))
        return res;
    return previous_cached_option_disabled(mgr, alias);
}

void og_movie_register(enum og_menu_registry kind, void *map)
{
    if (installed) return;
    maps[kind] = map;
    collected |= 1u << kind;
    const unsigned required = (1u << OG_REG_leaf) | (1u << OG_REG_option) |
        (1u << OG_REG_parent) | (1u << OG_REG_secondary) | (1u << OG_REG_canonical);
    if ((collected & required) != required) return;
    static const uint32_t titles[OG_NATIVE_EXTRA_ROWS] = {
        OG_TITLE_NATIVE_4K,
        OG_TITLE_NATIVE_57K,
        OG_TITLE_NATIVE_35K_HS_OG,
        OG_TITLE_NATIVE_35K_S_OG,
        OG_TITLE_NATIVE_35K_S_HD,
        OG_TITLE_NATIVE_35K_HS_HD,
        OG_TITLE_NATIVE_58K_4K,
        OG_TITLE_NATIVE_58K_HD,
    };
    installed = og_native_menu_install(native_file_format_leaf, maps[OG_REG_leaf],
        maps[OG_REG_option], maps[OG_REG_parent], maps[OG_REG_secondary],
        maps[OG_REG_canonical], titles);
    if (installed) og_movie_adapter_bind();
}
