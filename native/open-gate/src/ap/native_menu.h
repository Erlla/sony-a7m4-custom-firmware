/* GPL-3.0. Unified 23-row MID 34 adapter (13 stock + 2 FF S/HS + 2 OG 4K/5.7K + 4 3.5K OG/HD + 2 5.8K PAL 50p). */
#ifndef OG_NATIVE_MENU_H
#define OG_NATIVE_MENU_H
#include "movie_format.h"

#define OG_NATIVE_EXTRA_ROWS       8u
#define OG_NATIVE_ALIAS_FF_S4K     5638u
#define OG_NATIVE_ALIAS_FF_HS4K    5639u
#define OG_NATIVE_ALIAS_4K         5641u
#define OG_NATIVE_ALIAS_57K        5642u
#define OG_NATIVE_ALIAS_35K_HS_OG  5643u
#define OG_NATIVE_ALIAS_35K_S_OG   5644u
#define OG_NATIVE_ALIAS_35K_S_HD   5645u
#define OG_NATIVE_ALIAS_35K_HS_HD  5646u

/* Main 6.06: XAVC S 4K 60p/50p Recording Setting (MID 48, PRM 0x53a) expanded native bitrate rows:
 *   5647 (0x160f): 140M 4:2:2 10bit (raw=14)
 *   5648 (0x1610):  50M 4:2:2 10bit (raw=23)
 *   5649 (0x1611):  50M 4:2:0  8bit (raw=25) */
#define OG_NATIVE_REC60_EXTRA_ROWS     3u
#define OG_NATIVE_ALIAS_S4K60_140M     5647u
#define OG_NATIVE_ALIAS_S4K60_50M_10B  5648u
#define OG_NATIVE_ALIAS_S4K60_50M_8B   5649u

/* Main 6.21: 0x0882 5.8K oversampled PAL 50p rows inside MID 34 (aliases after MID 48 5647..5649):
 *   5650 (0x1612): XAVC HS 5.8K->4K   (mode 7, carrier XAVC HS 4K, PAL 50p, tag 0xA9)
 *   5651 (0x1613): XAVC S-I 5.8K->HD  (mode 8, carrier XAVC S-I HD, PAL 50p, tag 0xAA) */
#define OG_NATIVE_ALIAS_58K_4K         5650u
#define OG_NATIVE_ALIAS_58K_HD         5651u

/* v6.58: MID 32 (RAW Video Resolution, PRM 0x550) expanded 6-row table (og_cdng_res_rows[6][32]):
 *   0x007a..0x007d: 2.3K 16:9, 3.5K OG 3:2, S35 4.6K 16:9, 5.8K 1.2x
 *   5652 (0x1614):  7K FF 16:9 (raw=4, RDC6 only, 24/25/30p)
 *   5653 (0x1615):  7K 3:2 OG  (raw=5, RDC6 only, 24/25p) */
#define OG_NATIVE_CDNG_RES_ROWS        6u
#define OG_NATIVE_CDNG_RES_EXTRA_ROWS  2u
#define OG_NATIVE_ALIAS_CDNG_7K_FF     5652u
#define OG_NATIVE_ALIAS_CDNG_7K_OG     5653u
/* Path C: ColorGamut_0x9d (PRMID 1439) native custom Log options (table in PH[28]):
 *   5654 (0x1616): ARRI LogC3 / AWG3  (raw=3, mode=1)
 *   5655 (0x1617): RED Log3G10 / RWG  (raw=4, mode=2) */
#define OG_NATIVE_ALIAS_LOG_ARRI       5654u
#define OG_NATIVE_ALIAS_LOG_RED        5655u
#define OG_NATIVE_CACHE_MAX_ALIAS      OG_NATIVE_ALIAS_LOG_RED

#define OG_NATIVE_RAW_4K           0x80000001u
#define OG_NATIVE_RAW_58K_HD       0x80000008u

#define OG_NATIVE_DISABLE_INDEX        0xfffeu
#define OG_NATIVE_DISABLE_INDEX_HD     0xfffdu
#define OG_NATIVE_DISABLE_INDEX_FF_S   0xfffcu
#define OG_NATIVE_DISABLE_INDEX_FF_HS  0xfffbu
#define OG_NATIVE_DISABLE_INDEX_58K_4K     0xfffau
#define OG_NATIVE_DISABLE_INDEX_58K_HD     0xfff9u
#define OG_NATIVE_DISABLE_INDEX_CDNG_46K   0xfff8u
#define OG_NATIVE_DISABLE_INDEX_CDNG_58K   0xfff7u
#define OG_NATIVE_DISABLE_INDEX_CDNG_7KFF  0xfff6u
#define OG_NATIVE_DISABLE_INDEX_CDNG_7KOG  0xfff5u
#define OG_NATIVE_DISABLE_INDEX_CDNG_FPS25 0xfff4u
#define OG_NATIVE_DISABLE_INDEX_CDNG_FPS30 0xfff3u
#define OG_NATIVE_DISABLE_INDEX_CDNG_FPS50 0xfff2u
#define OG_NATIVE_DISABLE_INDEX_CDNG_FPS60 0xfff1u
#define OG_NATIVE_DISABLE_INDEX_35K_OG     0xfff0u

static inline og_mode og_alias_to_mode(uint32_t alias)
{
    if (alias >= OG_NATIVE_ALIAS_4K && alias <= OG_NATIVE_ALIAS_35K_HS_HD)
        return (og_mode)(1u + (alias - OG_NATIVE_ALIAS_4K));
    if (alias == OG_NATIVE_ALIAS_58K_4K)
        return OG_58K_HS_4K;
    if (alias == OG_NATIVE_ALIAS_58K_HD)
        return OG_58K_SI_HD;
    return OG_OFF;
}

static inline uint32_t og_mode_to_alias(og_mode mode)
{
    if (mode >= OG_4K_32 && mode <= OG_35K_HS_HD)
        return OG_NATIVE_ALIAS_4K + ((uint32_t)mode - 1u);
    if (mode == OG_58K_HS_4K)
        return OG_NATIVE_ALIAS_58K_4K;
    if (mode == OG_58K_SI_HD)
        return OG_NATIVE_ALIAS_58K_HD;
    return 0u;
}

/* Main 6.17/6.19: Dedicated Proxy-ON OpenGate inhibit-caution override (uses InhibitCautionMgr
 * 0x019225e4/0x019222d0 with fallback ID 0x395 + dedicated shared UXC 0x0204e89b, never touching stock 0x0200a480)
 * and localized Picture Profile ON prompt in Custom Creative Look (0x0204e89a). */
#define OG_INHIBIT_CAUTION_FALLBACK    0x0395u
#define OG_CAUTION_PROXY_ON_SID        0x0204e89bu
#define OG_CAUTION_58K_NTSC_SID        0x0204e89eu
#define OG_CAUTION_CDNG_NEED_RDC6_SID   0x0204e8fbu /* 此分辨率仅支持RDC6压缩模式。 */
#define OG_CAUTION_CDNG_58K_PAL50_SID   0x0204e8fcu /* 5.8K仅支持PAL制式50p。 */
#define OG_CAUTION_CDNG_FPS_UNSUP_SID   0x0204e8fdu /* 当前分辨率不支持此帧率。 */
#define OG_CAUTION_CDNG_35K_DNG_60P_SID 0x0204e8feu /* 无压缩(DNG)下3.5K OG不支持60p，请使用PAL 50p或RDC6压缩。 */
#define OG_CAUTION_EMPTY_SID           0x0200a003u
#define OG_LUT_PP_OFF_SID              0x0204e89au

typedef int (*og_native_observe)(og_movie_observation *);
typedef int (*og_native_resolve)(uint32_t, og_movie_config *);

void og_native_menu_bind(og_movie_switch *, og_native_observe, og_native_resolve);
int og_native_menu_install(const void *leaf, void *leaf_map, void *option_map,
                           void *parent_map, void *secondary_map, void *canonical_map,
                           const uint32_t titles[OG_NATIVE_EXTRA_ROWS]);
int og_native_menu_stock_commit(uint32_t alias);
void og_native_menu_tick_cleanup(void);
uint32_t og_native_menu_get(void);
void og_native_menu_set(uint32_t);
int og_native_menu_commit(uint32_t);
typedef int (*og_native_predicate)(void);
int og_native_menu_disabled(void);
int og_native_menu_disabled_35k_og(void);
int og_native_menu_disabled_hd(void);
int og_native_menu_disabled_ff_s4k(void);
int og_native_menu_disabled_ff_hs4k(void);
int og_native_menu_disabled_58k_4k(void);
int og_native_menu_disabled_58k_hd(void);
og_native_predicate og_native_option_predicate(uint32_t);
og_native_predicate og_native_option_vis_predicate(uint32_t);
uint32_t port_option_disabled(void *, uint32_t);
uint32_t port_cached_option_disabled(void *, uint32_t);
extern const uint32_t og_cdng_res_rows[OG_NATIVE_CDNG_RES_ROWS][32];
extern uint8_t og_native_option_cache[(OG_NATIVE_CACHE_MAX_ALIAS + 1u) * 24];
#endif
