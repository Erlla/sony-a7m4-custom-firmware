#ifndef HS58K_SPLITEE_H
#define HS58K_SPLITEE_H
#include <stddef.h>
#include <stdint.h>

/* Strictly isolated to 0x0882 (5.8K PAL 50p), 0x0822 (S35 4K 3:2 PAL 50p), and 0x5220 (3.2K 100p)
 * so R356 0x5002 & Legacy OG 0x0880/0x08C0 never enter SplitEE. */
static inline int k60_stream_mode(uint32_t mode) {
    return mode == 0x882u || mode == 0x822u || mode == 0x5220u;
}

#define K60_SPLIT_CONFIG_SIZE   0xbb8u
#define K60_SPLIT_INLINE_SIZE   0xaf8u
#define K60_SPLIT_REQUEST_SIZE  348u
#define K60_SPLIT_PAIR_READY    0x53355031u
#define K60_FAMILY_READY        0x46355031u
#define K60_SPLIT_INVALID       0x80000001u
#define K60_SPLIT_SIGNAL_SIZE   92u

struct k60_split5002_inputs {
    uint8_t  source80[80];
    uint8_t  signal80[K60_SPLIT_SIGNAL_SIZE];
    uint8_t  control36[36];
    uint8_t  parameters12[12];
    uint8_t  coefficients20[20];
    uint16_t target[2];
    uint8_t  request[K60_SPLIT_REQUEST_SIZE];
};

struct k60_split5002_pair {
    uint32_t ready;
    uint8_t  request[K60_SPLIT_REQUEST_SIZE];
    uint8_t  config[2][K60_SPLIT_CONFIG_SIZE];
};

struct k60_split5002_scope {
    void *controller[2];
    uint8_t *configuration[2];
    const struct k60_split5002_pair *pair;
};

struct k60_split5002_family {
    uint32_t publication, aspect[2];
    struct k60_split5002_inputs input;
    struct k60_split5002_pair pair;
};

/* Native BSS span on unified main CP (0x01046000..0x01565FF4). */
static inline int k60_s2_native_span(const void *p, uint32_t n) {
    uintptr_t a = (uintptr_t)p;
    return !(a & 3u) && n <= 0x520000u && a >= 0x1046000u && a <= 0x1565ff4u - n;
}

static __attribute__((noinline, unused)) int k60_s2_live_slot(const void *p) {
    for (uint32_t i = 0; i < 12u; ++i) {
        if ((uintptr_t)p == 0x143f724u + i * 0x1608u) {
            return *(volatile const uint32_t *)p == 0xd34cb4u &&
                   *(volatile const uint32_t *)((const uint8_t *)p + 4u) != 0u;
        }
    }
    return 0;
}

void k58_copy(void *d, const void *s, uint32_t n);
void k58_zero(void *d, uint32_t n);
int  k58_equal(const void *a, const void *b, uint32_t n);

uint32_t k60_profile_plan_wh(const void *plan);
int k60_s2_private_span(const void *p, uint32_t n);

uint32_t k60_split5002_build(struct k60_split5002_pair *p,
                             const struct k60_split5002_inputs *in);
uint32_t k60_split5002_bind(struct k60_split5002_scope *s,
                            const struct k60_split5002_pair *p,
                            void *parent, const uint8_t *request);
uint32_t k60_family_build(struct k60_split5002_family *f, const uint8_t *r);
int      k60_family_matches(const struct k60_split5002_family *f, const uint8_t *r);
void     k60_family_geometry(const struct k60_split5002_family *f, uint32_t offset,
                             uint16_t *out, uint16_t *left, uint16_t *right);
int      k60_split5002_same_recipe(const uint8_t *a, const uint8_t *b);
uint32_t k60_split5002_prepare_rc_reuse(const struct k60_split5002_pair *p,
                                        const uint8_t *current_request348,
                                        const uint8_t *selected_source832,
                                        const void *native_bundle,
                                        uint8_t *output_q80);

/* 0x0882 1:1 SplitEE DDX structures */
#define K58_DDX_FACTORY_OBJ  0x012762A4u
#define K58_DDX_USER_OBJ     0x01278394u
#define K58_DDX_STATE_UNINIT   0u
#define K58_DDX_STATE_BUILDING 1u
#define K58_DDX_STATE_READY    2u
#define K58_DDX_STATE_DISABLED 3u

struct k58_ddx_table {
    uint32_t ptr;
    uint32_t logical;
    uint32_t dma;
};

struct k58_ddx_desc {
    uint32_t key;
    uint32_t ptr[2];
    uint32_t len[2];
    uint16_t attr, x, y, w, h, rm;
};

struct k58_ddx_window {
    uint16_t h, w;
    int32_t y, x;
};

struct k58_ddx_side {
    uint32_t build_state;
    uint32_t raw_alloc;
    uint32_t dma_bytes;
    struct k58_ddx_window win;
    struct k58_ddx_table table[2];
};

struct k58_ddx_runtime {
    uint32_t inval_epoch;
    uint32_t select_hits;
    uint32_t last_err;
    uint32_t retired_alloc; /* Previous window DMA alloc deferred until next 0x7D9473 return */
    struct k58_ddx_side side[8]; /* [0..1]=0x0882 (keys 27..28), [2..3]=0x0822 (keys 29..30), [6..7]=0x5220 (keys 33..34) */
};

_Static_assert(sizeof(struct k58_ddx_desc) == 32u, "native DDX desc ABI");
_Static_assert(sizeof(struct k58_ddx_window) == 12u, "native DDX win ABI");
_Static_assert(sizeof(struct k58_ddx_side) == 48u, "5.8K DDX side ABI");
_Static_assert(sizeof(struct k58_ddx_runtime) == 400u, "SplitEE DDX runtime ABI");

uint32_t k58_ddx_try_select(struct k58_ddx_desc *d, const uint8_t *info, const struct k58_ddx_window *w);
void k58_ddx_retire_alloc(uint32_t old_alloc);
void k58_ddx_invalidate_obj(uint32_t obj);

/* Shared DDX helpers (defined in hs58k_pipeline.c, reused by og_cp_ddx.c in cp_ext_res.elf) */
uint32_t cp_ddx_dma_upper(uint32_t points);
int cp_ddx_span_in_dma(uint32_t addr, uint32_t len);
int cp_ddx_object_ready(uint32_t obj_addr);
int cp_ddx_read_idx0(uint32_t obj_addr, int allow_empty, uint32_t *out_ptr, uint32_t *out_len);

#endif
