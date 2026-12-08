/* GPL-3.0. Unified 17-row MID 34 adapter (13 stock + 2 FF S/HS + 2 OpenGate 4K/5.7K). */
#ifndef OG_NATIVE_MENU_H
#define OG_NATIVE_MENU_H
#include "movie_format.h"

#define OG_NATIVE_ALIAS_4K 5641u
#define OG_NATIVE_ALIAS_57K 5642u
#define OG_NATIVE_RAW_4K 0x80000001u
#define OG_NATIVE_RAW_57K 0x80000002u
#define OG_NATIVE_DISABLE_INDEX 0xfffeu

typedef int (*og_native_observe)(og_movie_observation *);
typedef int (*og_native_resolve)(uint32_t, og_movie_config *);

void og_native_menu_bind(og_movie_switch *, og_native_observe, og_native_resolve);
int og_native_menu_install(const void *leaf, void *leaf_map, void *option_map,
                           void *parent_map, void *secondary_map, void *canonical_map,
                           uint32_t title_4k, uint32_t title_57k);
int og_native_menu_stock_commit(uint32_t alias);
void og_native_menu_cancel(void);
uint32_t og_native_menu_get(void);
void og_native_menu_set(uint32_t);
int og_native_menu_commit(uint32_t);
typedef int (*og_native_predicate)(void);
int og_native_menu_disabled(void);
og_native_predicate og_native_option_predicate(uint32_t);
og_native_predicate og_native_option_vis_predicate(uint32_t);
uint32_t port_option_disabled(void *, uint32_t);
uint32_t port_cached_option_disabled(void *, uint32_t);
extern uint8_t og_native_option_cache[(OG_NATIVE_ALIAS_57K + 1) * 24];
#endif
