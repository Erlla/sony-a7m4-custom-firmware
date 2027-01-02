/* Shared Sony ILCE-7M4 (Official 6.02) native menu 7-map registration,
 * row-template sanitization (S6 fix), and std::map<int32_t, const void*>
 * pointer replacement helpers.
 */
#ifndef A7IV_SONY_MENU_H
#define A7IV_SONY_MENU_H

#include <stdint.h>
#include <string.h>

/* Official 6.02 appFw.so template & map VAs */
#define A7IV_SONY_ROW_TPL_XAVC_VA      0x04007870U
#define A7IV_SONY_ROW_TPL_CL_ST_VA     0x03FDE270U
#define A7IV_SONY_PAGE_TPL_VA          0x0594DF48U
#define A7IV_SONY_UNRESOLVED_PAGE_ID   1590U /* sub_1C10F20 unresolved UI sentinel; never register */

#define A7IV_SONY_MAP_ITEMS_VA         0x07614148U
#define A7IV_SONY_MAP_PARENTS_VA       0x07614208U
#define A7IV_SONY_MAP_PAGES_VA         0x07614238U
#define A7IV_SONY_MAP_INDICES_VA       0x076142F8U
#define A7IV_SONY_MAP_INVERSE_VA       0x07614328U
#define A7IV_SONY_MAP_RAW_UI_VA        0x07614358U
#define A7IV_SONY_MAP_UI_RAW_VA        0x07614388U

#define A7IV_SONY_INSERT_PAGE_VA       0x01CD0D90U
#define A7IV_SONY_INSERT_ITEM_VA       0x01CD0FE4U
#define A7IV_SONY_INSERT_PARENT_VA     0x01CD1934U
#define A7IV_SONY_INSERT_RAW_UI_VA     0x01CD253CU
#define A7IV_SONY_INSERT_UI_RAW_VA     0x01CD2730U
#define A7IV_SONY_INSERT_INDEX_VA      0x01CD29F8U
#define A7IV_SONY_INSERT_INVERSE_VA    0x01CD2BECU

/* Enable on rows derived from 0x04007870 (XAVC File Format template) to clear
 * leaked XAVC icons (r[8..9]=0x02003A78/79) and reset PRMID 1324 (r[14]=0x52C)
 * to Sony's official no-PRMID sentinel 0x3B98 (verified across 1,376/5,591 stock rows).
 * Do NOT set on rows derived from 0x03FDE270 (CL ST) where ST fallback icons
 * and PRMID 1680 are intentionally preserved. */
#define A7IV_ROW_CLEAR_ICONS_PRMID     (1u << 0)

/* Safe default for r[28] (+0x70): clears +0x72=0x000B (dlg_etc051 abort bomb
 * leaked from 0x04007870) and matches stock CL ST (0x03FDE270) value 0x00550029U. */
#define A7IV_SONY_ROW_SAFE_R28         0x00550029U

typedef void (*a7iv_sony_insert_fn)(void *, const void *, const void *);

static inline void a7iv_menu_init_row_clean(uint64_t dst[16], const uint64_t *row_tpl,
                                            uint32_t item_id, uint32_t str_id, uint32_t val,
                                            uint16_t visible_flag, uint16_t restr_id,
                                            uint32_t flags) {
    for (uint32_t i = 0u; i < 16u; ++i) dst[i] = row_tpl[i];
    uint32_t *r = (uint32_t *)dst;
    r[0]  = item_id;
    r[1]  = item_id;
    r[2]  = str_id;
    r[3]  = 0xFFFFFFFFu;
    r[4]  = 0xFFFFFFFFu;
    r[5]  = 0xFFFFFFFFu;
    if (flags & A7IV_ROW_CLEAR_ICONS_PRMID) {
        r[8]  = 0xFFFFFFFFu;
        r[9]  = 0xFFFFFFFFu;
        r[14] = 0x3B98u;
    }
    r[13] = val;
    r[16] = 0x3B98u;
    for (uint32_t off = 68u; off < 108u; off += 2u) {
        *(uint16_t *)((unsigned char *)r + off) = visible_flag;
    }
    r[28] = A7IV_SONY_ROW_SAFE_R28;
    *(uint16_t *)((unsigned char *)r + 116u) = restr_id;
}

/* 16-row batched stack insertion into Sony's 4 item maps (fixed 512 B stack, no hard cap). */
static inline void a7iv_menu_register_items_4maps(uintptr_t base, uint32_t parent_ui_id,
                                                  uint64_t (*row_objs)[16], uint32_t row_count) {
    if (!row_objs || row_count == 0u) return;
    a7iv_sony_insert_fn insert_item    = (a7iv_sony_insert_fn)(base + A7IV_SONY_INSERT_ITEM_VA);
    a7iv_sony_insert_fn insert_parent  = (a7iv_sony_insert_fn)(base + A7IV_SONY_INSERT_PARENT_VA);
    a7iv_sony_insert_fn insert_index   = (a7iv_sony_insert_fn)(base + A7IV_SONY_INSERT_INDEX_VA);
    a7iv_sony_insert_fn insert_inverse = (a7iv_sony_insert_fn)(base + A7IV_SONY_INSERT_INVERSE_VA);

    uint64_t rows[32];
    uint32_t parents[32];
    uint32_t indices[32];

    for (uint32_t start = 0u; start < row_count; start += 16u) {
        uint32_t batch = row_count - start;
        if (batch > 16u) batch = 16u;
        for (uint32_t n = 0u; n < batch; ++n) {
            uint32_t item_id = 0u;
            memcpy(&item_id, row_objs[start + n], sizeof(item_id));
            rows[2u * n]         = (uint64_t)item_id;
            rows[2u * n + 1u]    = (uint64_t)(uintptr_t)row_objs[start + n];
            parents[2u * n]      = item_id;
            parents[2u * n + 1u] = parent_ui_id;
            indices[2u * n]      = item_id;
            indices[2u * n + 1u] = item_id;
        }
        insert_item((void *)(base + A7IV_SONY_MAP_ITEMS_VA), rows, rows + 2u * batch);
        insert_parent((void *)(base + A7IV_SONY_MAP_PARENTS_VA), parents, parents + 2u * batch);
        insert_index((void *)(base + A7IV_SONY_MAP_INDICES_VA), indices, indices + 2u * batch);
        insert_inverse((void *)(base + A7IV_SONY_MAP_INVERSE_VA), indices, indices + 2u * batch);
    }
}

/* Register a leaf page + its rows across all 7 Sony menu std::maps.
 * Rejects raw_page == 1590U (sub_1C10F20 unresolved sentinel) without aborting. */
static inline int a7iv_menu_register_leaf_7maps(uintptr_t base, uint32_t raw_page, uint32_t ui_id,
                                                uint64_t page_obj[24], uint64_t (*row_objs)[16],
                                                uint32_t row_count) {
    if (raw_page == A7IV_SONY_UNRESOLVED_PAGE_ID || !page_obj) return -1;
    a7iv_sony_insert_fn insert_page   = (a7iv_sony_insert_fn)(base + A7IV_SONY_INSERT_PAGE_VA);
    a7iv_sony_insert_fn insert_raw_ui = (a7iv_sony_insert_fn)(base + A7IV_SONY_INSERT_RAW_UI_VA);
    a7iv_sony_insert_fn insert_ui_raw = (a7iv_sony_insert_fn)(base + A7IV_SONY_INSERT_UI_RAW_VA);

    uint64_t page_pair[2] = { raw_page, (uint64_t)(uintptr_t)page_obj };
    uint32_t fwd[2] = { raw_page, ui_id };
    uint32_t rev[2] = { ui_id, raw_page };
    insert_page((void *)(base + A7IV_SONY_MAP_PAGES_VA), page_pair, page_pair + 2);
    insert_raw_ui((void *)(base + A7IV_SONY_MAP_RAW_UI_VA), fwd, fwd + 2);
    insert_ui_raw((void *)(base + A7IV_SONY_MAP_UI_RAW_VA), rev, rev + 2);

    a7iv_menu_register_items_4maps(base, ui_id, row_objs, row_count);
    return 0;
}

/* Sony ext_pages / ext_items are std::map<int32_t, const void*>: key at +0x20 is 32-bit
 * (high 32 bits +0x24..+0x27 are uninitialized struct padding). Compare strictly as uint32_t. */
static inline int a7iv_rb_map_replace_ptr(unsigned char *map_hdr, uint32_t target_key, void *new_ptr) {
    unsigned char *node = *(unsigned char **)(map_hdr + 0x10U);
    uint32_t guard = 0u;
    while (node && guard++ < 128u) {
        uint32_t key = *(const uint32_t *)(node + 0x20U);
        if (key == target_key) {
            *(void **)(node + 0x28U) = new_ptr;
            return 1;
        }
        node = (target_key < key)
                   ? *(unsigned char **)(node + 0x10U)
                   : *(unsigned char **)(node + 0x18U);
    }
    return 0;
}

#endif /* A7IV_SONY_MENU_H */
