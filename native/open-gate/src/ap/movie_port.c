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
extern int og_sq_mode_active(void);
extern int og_manual_apsc_crop_active(void);

static void *maps[OG_REG_COUNT];
static unsigned collected;
static int installed;

int og_movie_menu_installed(void) { return installed; }

static int is_og32_alias(uint32_t alias)
{
    return alias >= OG_NATIVE_ALIAS_4K && alias <= OG_NATIVE_ALIAS_35K_S_OG;
}

static int is_35k_hd_alias(uint32_t alias)
{
    return alias == OG_NATIVE_ALIAS_35K_S_HD || alias == OG_NATIVE_ALIAS_35K_HS_HD;
}

uint32_t port_option_disabled(void *mgr, uint32_t alias)
{
    if (is_og32_alias(alias))
        return (uint32_t)og_native_menu_disabled();
    if (is_35k_hd_alias(alias))
        return (uint32_t)og_native_menu_disabled_hd();
    if (alias == OG_NATIVE_ALIAS_FF_S4K) {
        if (og_sq_mode_active() || og_manual_apsc_crop_active()) return 1u;
        return installed ? (uint32_t)og_native_menu_disabled_ff_s4k() : previous_option_disabled(mgr, alias);
    }
    if (alias == OG_NATIVE_ALIAS_FF_HS4K) {
        if (og_sq_mode_active() || og_manual_apsc_crop_active()) return 1u;
        return installed ? (uint32_t)og_native_menu_disabled_ff_hs4k() : previous_option_disabled(mgr, alias);
    }
    return previous_option_disabled(mgr, alias);
}

uint32_t port_cached_option_disabled(void *mgr, uint32_t alias)
{
    if (is_og32_alias(alias))
        return (uint32_t)og_native_menu_disabled();
    if (is_35k_hd_alias(alias))
        return (uint32_t)og_native_menu_disabled_hd();
    if (alias == OG_NATIVE_ALIAS_FF_S4K) {
        if (og_sq_mode_active() || og_manual_apsc_crop_active()) return 1u;
        return installed ? (uint32_t)og_native_menu_disabled_ff_s4k() : previous_cached_option_disabled(mgr, alias);
    }
    if (alias == OG_NATIVE_ALIAS_FF_HS4K) {
        if (og_sq_mode_active() || og_manual_apsc_crop_active()) return 1u;
        return installed ? (uint32_t)og_native_menu_disabled_ff_hs4k() : previous_cached_option_disabled(mgr, alias);
    }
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
    };
    installed = og_native_menu_install(native_file_format_leaf, maps[OG_REG_leaf],
        maps[OG_REG_option], maps[OG_REG_parent], maps[OG_REG_secondary],
        maps[OG_REG_canonical], titles);
    if (installed) og_movie_adapter_bind();
}
