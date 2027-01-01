#ifndef HS58K_CATALOG_H
#define HS58K_CATALOG_H
#include <stdint.h>

enum {
    K58_MODE = 0x882,
    K58_INDEX = 30,
    K822_MODE = 0x822,
    K822_INDEX = 31,
    K823_MODE = 0x823,
    K823_INDEX = 32,
    K5220_MODE = 0x5220,
    K5220_INDEX = 33,
    K58_COUNT = 34,
    K58_REQUEST_BYTES = 348,
    K58_TABLE_BYTES = 34 * 272
};

struct k82x_aux {
    uint32_t zaf_sgc[156];
    uint32_t ipl0_2[28];
};

struct k58_catalog {
    uint32_t view[18];
    uint32_t keys[K58_COUNT];
    uint8_t requests[K58_COUNT][K58_REQUEST_BYTES];
    uint8_t tables[K58_TABLE_BYTES];
    uint32_t zaf_sgc_valid;
    uint32_t zaf_sgc_key[3];
    uint32_t zaf_sgc_table[156];
    struct k82x_aux s35[3]; /* [0]=0x0822, [1]=0x0823, [2]=0x5220 (3200x1792 100p) */
};

struct k82x_spec {
    uint16_t mode, w, h, y_orig, drv8;
    uint8_t  e, is_2x2;
};
extern const struct k82x_spec k82x_specs[4];

uint32_t k58_catalog_build(struct k58_catalog *, const uint32_t *, uint32_t left);
uint32_t k58_stage_bytes(void *self, uint32_t index);
uint32_t k58_catalog_attach(struct k58_catalog *);
uint32_t k58_catalog_refresh(struct k58_catalog *);
#endif
