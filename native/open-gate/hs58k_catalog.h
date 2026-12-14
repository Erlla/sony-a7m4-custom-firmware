#ifndef HS58K_CATALOG_H
#define HS58K_CATALOG_H
#include <stdint.h>

enum {
    K58_MODE = 0x882,
    K58_INDEX = 30,
    K58_COUNT = 31,
    K58_REQUEST_BYTES = 348,
    K58_TABLE_BYTES = 31 * 272
};

struct k58_catalog {
    uint32_t view[18];
    uint32_t keys[K58_COUNT];
    uint8_t requests[K58_COUNT][K58_REQUEST_BYTES];
    uint8_t tables[K58_TABLE_BYTES];
    uint32_t zaf_sgc_valid;
    uint32_t zaf_sgc_key[3];
    uint32_t zaf_sgc_table[156];
};

uint32_t k58_catalog_build(struct k58_catalog *, const uint32_t *, uint32_t left);
uint32_t k58_stage_bytes(void *self, uint32_t index);
uint32_t k58_catalog_attach(struct k58_catalog *);
uint32_t k58_catalog_refresh(struct k58_catalog *);
#endif
