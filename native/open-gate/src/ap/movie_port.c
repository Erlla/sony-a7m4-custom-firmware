/* GPL-3.0. Install only after all five original maps have been populated.
 * Startup is serialized by the native menu registry constructor.
 */
#include "movie_port.h"
#include "native_menu.h"
#include "movie_adapter.h"
#include "og_config.h"
extern const unsigned char native_file_format_leaf[];
extern uint32_t previous_option_disabled(void *, uint32_t);
extern uint32_t previous_cached_option_disabled(void *, uint32_t);
static void *maps[OG_REG_COUNT];
static unsigned collected;
static int installed;

int og_movie_menu_installed(void) { return installed; }

uint32_t port_option_disabled(void *mgr, uint32_t alias)
{
    if (alias==OG_NATIVE_ALIAS_4K || alias==OG_NATIVE_ALIAS_57K)
        return (uint32_t)og_native_menu_disabled();
    return previous_option_disabled(mgr, alias);
}

uint32_t port_cached_option_disabled(void *mgr, uint32_t alias)
{
    if (alias==OG_NATIVE_ALIAS_4K || alias==OG_NATIVE_ALIAS_57K)
        return (uint32_t)og_native_menu_disabled();
    return previous_cached_option_disabled(mgr, alias);
}

void og_movie_register(enum og_menu_registry kind, void *map)
{
    if (installed) return;
    maps[kind]=map;
    collected|=1u<<kind;
    const unsigned required=(1u<<OG_REG_leaf)|(1u<<OG_REG_option)|
        (1u<<OG_REG_parent)|(1u<<OG_REG_secondary)|(1u<<OG_REG_canonical);
    if ((collected&required)!=required) return;
    installed=og_native_menu_install(native_file_format_leaf,maps[OG_REG_leaf],
        maps[OG_REG_option],maps[OG_REG_parent],maps[OG_REG_secondary],
        maps[OG_REG_canonical],OG_TITLE_NATIVE_4K,OG_TITLE_NATIVE_57K);
    if (installed) og_movie_adapter_bind();
}
