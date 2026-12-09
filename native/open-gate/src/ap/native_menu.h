/* GPL-3.0. Unified 21-row MID 34 adapter (13 stock + 2 FF S/HS + 2 OG 4K/5.7K + 4 0x5002 3.5K OG/HD). */
#ifndef OG_NATIVE_MENU_H
#define OG_NATIVE_MENU_H
#include "movie_format.h"

#define OG_NATIVE_EXTRA_ROWS       6u
#define OG_NATIVE_ALIAS_FF_S4K     5638u
#define OG_NATIVE_ALIAS_FF_HS4K    5639u
#define OG_NATIVE_ALIAS_4K         5641u
#define OG_NATIVE_ALIAS_57K        5642u
#define OG_NATIVE_ALIAS_35K_HS_OG  5643u
#define OG_NATIVE_ALIAS_35K_S_OG   5644u
#define OG_NATIVE_ALIAS_35K_S_HD   5645u
#define OG_NATIVE_ALIAS_35K_HS_HD  5646u
#define OG_NATIVE_ALIAS_LAST       OG_NATIVE_ALIAS_35K_HS_HD

#define OG_NATIVE_RAW_4K           0x80000001u
#define OG_NATIVE_RAW_57K          0x80000002u
#define OG_NATIVE_RAW_35K_HS_OG    0x80000003u
#define OG_NATIVE_RAW_35K_S_OG     0x80000004u
#define OG_NATIVE_RAW_35K_S_HD     0x80000005u
#define OG_NATIVE_RAW_35K_HS_HD    0x80000006u

#define OG_NATIVE_DISABLE_INDEX       0xfffeu
#define OG_NATIVE_DISABLE_INDEX_HD    0xfffdu
#define OG_NATIVE_DISABLE_INDEX_FF_S  0xfffcu
#define OG_NATIVE_DISABLE_INDEX_FF_HS 0xfffbu

typedef int (*og_native_observe)(og_movie_observation *);
typedef int (*og_native_resolve)(uint32_t, og_movie_config *);

void og_native_menu_bind(og_movie_switch *, og_native_observe, og_native_resolve);
int og_native_menu_install(const void *leaf, void *leaf_map, void *option_map,
                           void *parent_map, void *secondary_map, void *canonical_map,
                           const uint32_t titles[OG_NATIVE_EXTRA_ROWS]);
int og_native_menu_stock_commit(uint32_t alias);
void og_native_menu_cancel(void);
uint32_t og_native_menu_get(void);
void og_native_menu_set(uint32_t);
int og_native_menu_commit(uint32_t);
typedef int (*og_native_predicate)(void);
int og_native_menu_disabled(void);
int og_native_menu_disabled_hd(void);
int og_native_menu_disabled_ff_s4k(void);
int og_native_menu_disabled_ff_hs4k(void);
og_native_predicate og_native_option_predicate(uint32_t);
og_native_predicate og_native_option_vis_predicate(uint32_t);
uint32_t port_option_disabled(void *, uint32_t);
uint32_t port_cached_option_disabled(void *, uint32_t);
extern uint8_t og_native_option_cache[(OG_NATIVE_ALIAS_LAST + 1) * 24];
#endif
