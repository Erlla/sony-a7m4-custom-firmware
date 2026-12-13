/*
 * Unified CP Defect-Pixel Correction (DDX) for Sony A7M4 (ILCE-7M4 6.02):
 *
 * 1) Legacy Open Gate (4K 3:2 OG & 5.7K 3:2 OG, drive modes 0x08c0/0x28c0/0x0880/0x2880):
 *    Ref: ArcaneLantern/a7iv-open-gate-test #18 & PR #20 (ddxbase_a7iv_v1).
 *    Stock Backup DDX entries for 0x08c0/0x0880 store slice-local 16:9 cropped coords
 *    (rect_h=3958, y_off=366, attr&2==0). In Open Gate (rect_h=4688, y_off=0), 0x7d9472
 *    enters its mismatch path and shifts Left up by 366 rows / drops Right.
 *    Redirecting to Sony's own full-sensor BASE list (drive_mode=0x8000, hwid2=(info[4]&0x60)|0x10,
 *    attr&2!=0) via 0x7d9fda fixes both halves across factory + user Pixel Mapping tables.
 *
 * 2) 0x5002 Single-Channel Movie Modes (4K Full, 3.5K OG, 3.5K HD):
 *    Ref: xcsilent/a7iv-video-extensions (hs4k_ddx.c), adapted to R356 single-channel 0x5002
 *    (3516x2344 full-width 2x2-binned readout vs stock Still 0x5002 1758x2344).
 *    Dynamically reads the camera's own idx0 (7032x4688) factory (0x012762a4) & user (0x01278394)
 *    defect tables, projects with 2x2 Bayer phase-preserving mapping phase(p)=(p/4)*2+(p&1)
 *    onto (0, 0, 3516, 2344), O(1)-stack heapsorts & merges 4-pixel masks, allocates permanent
 *    16B-aligned DMA memory via native ARM 0x580498, flushes L1+L2 D-cache via native ARM
 *    0x56ded8, and invalidates on calibration reload / Pixel Mapping clear (0x7dda94 / 0x7da8b2).
 *
 * Pure freestanding Thumb-2 C: zero .bss, zero .data, state stored in boot-zeroed RW 0x00115b00.
 */
#include <stddef.h>
#include <stdint.h>

#define OG_DDX_RT_ADDR       0x00117140u /* 60 B inside boot-zeroed 0x00117140..0x0011717c (zero R356 N1WO overlap) */
#define OG_DDX_MAGIC         0x44525831u /* 'DRX1' */
#define OG_DDX_FACTORY_OBJ   0x012762a4u
#define OG_DDX_USER_OBJ      0x01278394u

#define OG_DDX_STATE_UNINIT   0u
#define OG_DDX_STATE_BUILDING 1u
#define OG_DDX_STATE_READY    2u
#define OG_DDX_STATE_DISABLED 3u

#define OG_DDX_END            0x3ffeffe0u
#define OG_DDX_MAX_BYTES      0x30000u
#define OG_DDX_MAX_POINTS     16384u
#define OG_DDX_DMA_LO         0x01000000u
#define OG_DDX_DMA_HI         0x80000000u
#define OG_DDX_STOCK_RECT_H   3958u
#define OG_DDX_5002_W         3516u
#define OG_DDX_5002_H         2344u
#define OG_DDX_STILL_5002_W   1758u

typedef struct {
    uint32_t ptr;
    uint32_t logical;
    uint32_t dma;
} og_ddx_table_t;

typedef struct {
    uint32_t key;
    uint32_t ptr[2];
    uint32_t len[2];
    uint16_t attr, x, y, w, h, rm;
} og_ddx_desc_t;

typedef struct {
    uint16_t h, w;
    int32_t y, x;
} og_ddx_window_t;

typedef struct {
    uint32_t build_state;
    uint32_t inval_epoch;
    uint32_t select_hits;
    uint32_t base_hits;
    uint32_t last_err;
    uint32_t raw_alloc;
    uint32_t dma_bytes;
    uint32_t ready;
    uint32_t magic;
    og_ddx_table_t tbl[2]; /* [0]=factory, [1]=user */
} og_ddx_runtime_t;

_Static_assert(sizeof(og_ddx_desc_t) == 32u, "native DDX descriptor ABI");
_Static_assert(offsetof(og_ddx_desc_t, x) == 22u, "native DDX attribute ABI");
_Static_assert(sizeof(og_ddx_window_t) == 12u, "native DDX window ABI");
_Static_assert(sizeof(og_ddx_runtime_t) == 60u, "DDX runtime fits inside 0x115b00..0x115be0");

static inline og_ddx_runtime_t *og_ddx_rt(void)
{
    return (og_ddx_runtime_t *)OG_DDX_RT_ADDR;
}

__attribute__((noinline))
static uint32_t ddx_rd32_le(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

/* Native ARM-mode helpers (bit 0 == 0 for BLX Thumb->ARM) */
__attribute__((noinline))
static void *ddx_native_alloc(uint32_t sz)
{
    return ((void *(*)(uint32_t))0x00580498u)(sz);
}

__attribute__((noinline))
static void ddx_native_free(void *p)
{
    ((void (*)(void *))0x00580538u)(p);
}

__attribute__((noinline))
static void ddx_cache_clean(uint32_t addr, uint32_t len)
{
    ((void (*)(uint32_t, uint32_t))0x0056ded8u)(addr, len);
}

/* Native Thumb-2 helpers (bit 0 == 1) */
static uint32_t ddx_native_load(uint32_t cache, uint32_t hw, og_ddx_desc_t *d, og_ddx_window_t *w)
{
    return ((uint32_t (*)(uint32_t, uint32_t, og_ddx_desc_t *, og_ddx_window_t *))0x007d9473u)(
        cache, hw, d, w);
}

static void ddx_native_lookup(og_ddx_desc_t *out_d, const uint8_t *info, uint32_t sb)
{
    ((void (*)(og_ddx_desc_t *, const uint8_t *, uint32_t))0x007d9fdbu)(out_d, info, sb);
}

static uint32_t ddx_phase(uint32_t p)
{
    return ((p >> 2) << 1) + (p & 1u);
}

static void ddx_swap(uint32_t *a, uint32_t *b)
{
    uint32_t t = *a;
    *a = *b;
    *b = t;
}

static void ddx_sift_down(uint32_t *a, uint32_t root, uint32_t n)
{
    while (root < (n >> 1)) {
        uint32_t child = (root << 1) + 1u;
        if (child + 1u < n && a[child] < a[child + 1u])
            child++;
        if (a[root] >= a[child])
            break;
        ddx_swap(a + root, a + child);
        root = child;
    }
}

static void ddx_heapsort(uint32_t *a, uint32_t n)
{
    for (uint32_t i = n >> 1; i != 0u; i--)
        ddx_sift_down(a, i - 1u, n);
    for (uint32_t i = n; i > 1u; i--) {
        ddx_swap(a, a + i - 1u);
        ddx_sift_down(a, 0u, i - 1u);
    }
}

static uint32_t ddx_dma_upper(uint32_t points)
{
    uint32_t logical = ((points + 1u) * 4u + 7u) & ~7u;
    return (logical + 15u) & ~15u;
}

__attribute__((noinline))
static int ddx_span_in_dma(uint32_t addr, uint32_t len)
{
    return (len <= 2u * OG_DDX_MAX_BYTES &&
            addr >= OG_DDX_DMA_LO &&
            addr <= OG_DDX_DMA_HI - len) ? 1 : 0;
}

__attribute__((noinline))
static int ddx_spans_separate(uint32_t a, uint32_t na, uint32_t b, uint32_t nb)
{
    return (!na || !nb || a + na <= b || b + nb <= a) ? 1 : 0;
}

__attribute__((noinline))
static int ddx_object_ready(uint32_t obj_addr)
{
    const volatile uint32_t *o = (const volatile uint32_t *)(uintptr_t)obj_addr;
    return (o[0x20e8u / 4u] == 0u &&
            o[4] > 0u && o[4] <= 25u &&
            o[5] > 0u && o[5] <= 300u) ? 1 : 0;
}

static int ddx_read_idx0(uint32_t obj_addr, int allow_empty, uint32_t *out_ptr, uint32_t *out_len)
{
    const volatile uint32_t *o = (const volatile uint32_t *)(uintptr_t)obj_addr;
    uint32_t ptr = o[2];          /* +0x008: pool base (idx0 offset == 0 per 0x7dd994) */
    uint32_t off = o[2424u / 4u]; /* +0x978: dir[0].offset */
    uint32_t len = o[2428u / 4u]; /* +0x97c: dir[0].length */
    if (off != 0u || (len & 7u) || len > OG_DDX_MAX_BYTES)
        return 0;
    if (len == 0u) {
        if (!allow_empty)
            return 0;
        *out_ptr = 0u;
        *out_len = 0u;
        return 1;
    }
    if ((ptr & 3u) || !ddx_span_in_dma(ptr, len))
        return 0;
    *out_ptr = ptr;
    *out_len = len;
    return 1;
}

static int ddx_count_full(const uint32_t *src, uint32_t bytes, uint32_t *out_cnt)
{
    *out_cnt = 0u;
    if ((bytes & 7u) || bytes > OG_DDX_MAX_BYTES ||
        (bytes && (!src || ((uintptr_t)src & 3u))))
        return -1;
    uint32_t cnt = 0u, prev = 0u, have = 0u, ended = (bytes == 0u);
    for (uint32_t i = 0u; i < (bytes >> 2); i++) {
        uint32_t v = src[i], block = v & 0xfffffff0u;
        if (v == OG_DDX_END) {
            ended = 1u;
            continue;
        }
        if (ended || !(v & 15u) || (v & 0xc0000000u) || (have && block <= prev))
            return -2;
        prev = block;
        have = 1u;
        uint32_t y = (v >> 16) & 0x3fffu;
        uint32_t bx = ((v >> 4) & 0xfffu) << 2;
        if (y >= 4688u)
            return -2;
        for (uint32_t b = 0u; b < 4u; b++) {
            if (!(v & (1u << b)))
                continue;
            if (bx + b >= 7032u)
                return -2;
            if (++cnt > OG_DDX_MAX_POINTS)
                return -3;
        }
    }
    if (!ended)
        return -2;
    *out_cnt = cnt;
    return 0;
}

/* 2x2 Bayer phase-preserving projector: 7032x4688 idx0 -> 3516x2344 single-channel 0x5002. */
__attribute__((noinline, used))
int og_cp_ddx_project(const uint32_t *src, uint32_t bytes,
                      uint32_t *scratch, uint32_t scratch_words,
                      uint32_t *dst, uint32_t capacity,
                      og_ddx_table_t *meta)
{
    meta->ptr = meta->logical = meta->dma = 0u;
    if ((bytes & 7u) || bytes > OG_DDX_MAX_BYTES ||
        (bytes && (!src || ((uintptr_t)src & 3u))) ||
        !scratch || !dst || ((uintptr_t)scratch & 3u) || ((uintptr_t)dst & 15u))
        return -1;
    uint32_t count = 0u, prev = 0u, have = 0u, ended = (bytes == 0u);
    for (uint32_t i = 0u; i < (bytes >> 2); i++) {
        uint32_t v = src[i], block = v & 0xfffffff0u;
        if (v == OG_DDX_END) {
            ended = 1u;
            continue;
        }
        if (ended || !(v & 15u) || (v & 0xc0000000u) || (have && block <= prev))
            return -2;
        prev = block;
        have = 1u;
        uint32_t y = (v >> 16) & 0x3fffu;
        uint32_t bx = ((v >> 4) & 0xfffu) << 2;
        if (y >= 4688u)
            return -2;
        uint32_t py = ddx_phase(y);
        for (uint32_t b = 0u; b < 4u; b++) {
            if (!(v & (1u << b)))
                continue;
            if (bx + b >= 7032u)
                return -2;
            uint32_t px = ddx_phase(bx + b);
            if (px >= OG_DDX_5002_W || py >= OG_DDX_5002_H)
                continue;
            if (count >= scratch_words)
                return -3;
            scratch[count++] = (py << 16) | ((px >> 2) << 4) | (1u << (px & 3u));
        }
    }
    if (!ended)
        return -2;
    ddx_heapsort(scratch, count);
    uint32_t n = 0u;
    for (uint32_t i = 0u; i < count; i++) {
        if (n && (scratch[n - 1u] & ~15u) == (scratch[i] & ~15u))
            scratch[n - 1u] |= scratch[i] & 15u;
        else
            scratch[n++] = scratch[i];
    }
    uint32_t logical = ((n + 1u) * 4u + 7u) & ~7u;
    uint32_t dma = (logical + 15u) & ~15u;
    if (dma > capacity || dma > OG_DDX_MAX_BYTES)
        return -4;
    for (uint32_t i = 0u; i < (dma >> 2); i++)
        dst[i] = (i < n) ? scratch[i] : OG_DDX_END;
    meta->ptr = (uint32_t)(uintptr_t)dst;
    meta->logical = logical;
    meta->dma = dma;
    return 0;
}

static int ddx_matches_5002_movie(const og_ddx_desc_t *d, const uint8_t *info,
                                  const og_ddx_window_t *w)
{
    if (d->key == 0xffffu)
        return 0;
    /* Single-channel (side == 0) and unflipped (flip_v/flip_h == 0). */
    if ((info[4] & 0x63u) != 0u)
        return 0;
    /* Exclude Still 0x5002 (w=1758) while matching full-width R356 Movie 0x5002 (3516x2344 / sub-window). */
    if (w->x < 0 || w->y < 0 || w->w <= OG_DDX_STILL_5002_W ||
        (uint32_t)w->x + (uint32_t)w->w > 3520u ||
        w->h < 2000u || (uint32_t)w->y + (uint32_t)w->h > OG_DDX_5002_H)
        return 0;
    /* Substitute whenever Backup table missed (len==0) OR returned cropped/half-width stock Still entry. */
    if (d->w == OG_DDX_5002_W && d->h == OG_DDX_5002_H && (d->len[0] != 0u || d->len[1] != 0u))
        return 0;
    return 1;
}

static void ddx_build_once(og_ddx_runtime_t *rt)
{
    uint32_t expected = OG_DDX_STATE_UNINIT;
    if (!__atomic_compare_exchange_n(&rt->build_state, &expected,
                                     OG_DDX_STATE_BUILDING, 0,
                                     __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE))
        return;

    uint32_t epoch0 = __atomic_load_n(&rt->inval_epoch, __ATOMIC_ACQUIRE);
    uint32_t err = 0u;
    void *scratch_mem = 0;
    void *out_mem = 0;

    uint32_t fptr = 0u, flen = 0u, uptr = 0u, ulen = 0u;
    if (!ddx_object_ready(OG_DDX_FACTORY_OBJ) || !ddx_object_ready(OG_DDX_USER_OBJ)) {
        err = 1u;
        goto fail;
    }
    if (!ddx_read_idx0(OG_DDX_FACTORY_OBJ, 0, &fptr, &flen) ||
        !ddx_read_idx0(OG_DDX_USER_OBJ, 1, &uptr, &ulen)) {
        err = 2u;
        goto fail;
    }

    uint32_t f_cnt = 0u, u_cnt = 0u;
    if (ddx_count_full((const uint32_t *)(uintptr_t)fptr, flen, &f_cnt) != 0 ||
        ddx_count_full((const uint32_t *)(uintptr_t)uptr, ulen, &u_cnt) != 0) {
        err = 3u;
        goto fail;
    }

    uint32_t cap_f = ddx_dma_upper(f_cnt);
    uint32_t cap_u = ddx_dma_upper(u_cnt);
    uint32_t total_cap = cap_f + cap_u;
    if (total_cap > OG_DDX_MAX_BYTES) {
        err = 4u;
        goto fail;
    }

    uint32_t max_pts = (f_cnt > u_cnt) ? f_cnt : u_cnt;
    uint32_t scratch_words = max_pts ? max_pts : 1u;
    scratch_mem = ddx_native_alloc(scratch_words * 4u);
    out_mem = ddx_native_alloc(total_cap + 16u);
    if (!scratch_mem || !out_mem) {
        err = 5u;
        goto fail;
    }

    uint32_t out_base = ((uint32_t)(uintptr_t)out_mem + 15u) & ~15u;
    if (!ddx_span_in_dma(out_base, total_cap) ||
        !ddx_spans_separate(out_base, total_cap, fptr, flen) ||
        !ddx_spans_separate(out_base, total_cap, uptr, ulen)) {
        err = 6u;
        goto fail;
    }

    og_ddx_table_t tmp[2];
    int rc0 = og_cp_ddx_project((const uint32_t *)(uintptr_t)fptr, flen,
                                (uint32_t *)scratch_mem, scratch_words,
                                (uint32_t *)(uintptr_t)out_base, cap_f, &tmp[0]);
    if (rc0 != 0) {
        err = 0x10u | (uint32_t)(-rc0);
        goto fail;
    }
    int rc1 = og_cp_ddx_project((const uint32_t *)(uintptr_t)uptr, ulen,
                                (uint32_t *)scratch_mem, scratch_words,
                                (uint32_t *)(uintptr_t)(out_base + tmp[0].dma), cap_u, &tmp[1]);
    if (rc1 != 0) {
        err = 0x20u | (uint32_t)(-rc1);
        goto fail;
    }
    uint32_t total_dma = tmp[0].dma + tmp[1].dma;
    ddx_native_free(scratch_mem);
    scratch_mem = 0;

    uint32_t fptr2 = 0u, flen2 = 0u, uptr2 = 0u, ulen2 = 0u;
    if (__atomic_load_n(&rt->inval_epoch, __ATOMIC_ACQUIRE) != epoch0 ||
        !ddx_object_ready(OG_DDX_FACTORY_OBJ) || !ddx_object_ready(OG_DDX_USER_OBJ) ||
        !ddx_read_idx0(OG_DDX_FACTORY_OBJ, 0, &fptr2, &flen2) ||
        !ddx_read_idx0(OG_DDX_USER_OBJ, 1, &uptr2, &ulen2) ||
        fptr2 != fptr || flen2 != flen || uptr2 != uptr || ulen2 != ulen) {
        err = 7u;
        goto fail;
    }

    /* Clean L1+L2 D-cache so DMAC (0x24d4ec) reads freshly projected tables from RAM. */
    ddx_cache_clean(out_base, total_dma);

    rt->raw_alloc = (uint32_t)(uintptr_t)out_mem;
    rt->dma_bytes = total_dma;
    rt->last_err = 0u;
    rt->tbl[0] = tmp[0];
    rt->tbl[1] = tmp[1];
    rt->magic = OG_DDX_MAGIC;
    __asm__ volatile("dmb sy" ::: "memory");
    rt->ready = 1u;
    __asm__ volatile("dmb sy" ::: "memory");

    uint32_t building = OG_DDX_STATE_BUILDING;
    if (!__atomic_compare_exchange_n(&rt->build_state, &building,
                                     OG_DDX_STATE_READY, 0,
                                     __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
        err = 7u;
        rt->raw_alloc = 0u;
        rt->dma_bytes = 0u;
        goto fail;
    }
    return;

fail:
    if (scratch_mem)
        ddx_native_free(scratch_mem);
    if (out_mem)
        ddx_native_free(out_mem);
    rt->ready = 0u;
    rt->last_err = err;
    __atomic_store_n(&rt->build_state, OG_DDX_STATE_DISABLED, __ATOMIC_RELEASE);
}

static int ddx_apply_5002(og_ddx_desc_t *d, const og_ddx_runtime_t *rt)
{
    if (rt->ready != 1u || rt->magic != OG_DDX_MAGIC)
        return 0;
    uint32_t sum = 0u;
    for (uint32_t i = 0u; i < 2u; i++) {
        const og_ddx_table_t *t = &rt->tbl[i];
        if (!t->ptr || (t->ptr & 15u) || !t->logical || (t->logical & 7u) ||
            t->logical > OG_DDX_MAX_BYTES ||
            t->dma != ((t->logical + 15u) & ~15u) ||
            t->ptr < OG_DDX_DMA_LO || t->ptr > OG_DDX_DMA_HI - t->dma)
            return 0;
        sum += t->dma;
    }
    if (sum > OG_DDX_MAX_BYTES)
        return 0;
    /* Private key index 25 (native numIndex <= 25 -> 0..24); preserve low generation byte. */
    d->key = (25u << 20) | (25u << 8) | (d->key & 0xffu);
    d->ptr[0] = rt->tbl[0].ptr;
    d->len[0] = rt->tbl[0].logical;
    d->ptr[1] = rt->tbl[1].ptr;
    d->len[1] = rt->tbl[1].logical;
    d->attr = 0x10u;
    d->x = 0u;
    d->y = 0u;
    d->w = OG_DDX_5002_W;
    d->h = OG_DDX_5002_H;
    d->rm = 54u;
    return 1;
}

/* Unified 0x7d9ea6 (bl 0x7d9472) hook handling BOTH Legacy OG BASE redirect AND 0x5002 2x2 projection. */
__attribute__((used))
uint32_t og_cp_ddx_load_hook(uint32_t cache, uint32_t hw, og_ddx_desc_t *d,
                             og_ddx_window_t *w, const uint8_t *info, uint32_t sb)
{
    if (d && w && info) {
        uint32_t dm = ddx_rd32_le(info);
        uint32_t dm_base = dm & ~0x2000u;

        /* Case 1: Legacy Open Gate (0x08c0/0x28c0/0x0880/0x2880) -> redirect to 0x8000 BASE */
        if ((dm_base == 0x08c0u || dm_base == 0x0880u) &&
            d->key != 0xffffu && ((d->attr & 2u) == 0u) &&
            w->h > OG_DDX_STOCK_RECT_H && w->h != d->h) {
            og_ddx_desc_t base_d;
            uint32_t *bp = (uint32_t *)&base_d;
            for (uint32_t i = 0u; i < 8u; i++)
                bp[i] = 0u;
            uint8_t base_info[8];
            base_info[0] = 0x00u;
            base_info[1] = 0x80u;
            base_info[2] = 0x00u;
            base_info[3] = 0x00u;
            base_info[4] = (uint8_t)((info[4] & 0x60u) | 0x10u);
            ddx_native_lookup(&base_d, base_info, sb);
            if ((base_d.attr & 2u) != 0u) {
                __atomic_fetch_add(&og_ddx_rt()->base_hits, 1u, __ATOMIC_RELAXED);
                return ddx_native_load(cache, hw, &base_d, w);
            }
        }
        /* Case 2: 0x5002 single-channel Movie (4K Full / 3.5K OG / 3.5K HD) -> 2x2 phase-preserving DDX */
        else if (dm == 0x5002u && ddx_matches_5002_movie(d, info, w) &&
                 ddx_object_ready(OG_DDX_FACTORY_OBJ) && ddx_object_ready(OG_DDX_USER_OBJ)) {
            og_ddx_runtime_t *rt = og_ddx_rt();
            uint32_t st = __atomic_load_n(&rt->build_state, __ATOMIC_ACQUIRE);
            if (st == OG_DDX_STATE_UNINIT) {
                ddx_build_once(rt);
                st = __atomic_load_n(&rt->build_state, __ATOMIC_ACQUIRE);
            }
            if (st == OG_DDX_STATE_READY && ddx_apply_5002(d, rt))
                __atomic_fetch_add(&rt->select_hits, 1u, __ATOMIC_RELAXED);
        }
    }
    return ddx_native_load(cache, hw, d, w);
}

/* Calibration update (0x7dda94) / Pixel Mapping user clear (0x7da8b2) invalidator. */
__attribute__((used))
void og_cp_ddx_invalidate_obj(uint32_t obj)
{
    if (obj != OG_DDX_FACTORY_OBJ && obj != OG_DDX_USER_OBJ)
        return;
    og_ddx_runtime_t *rt = og_ddx_rt();
    __atomic_fetch_add(&rt->inval_epoch, 1u, __ATOMIC_SEQ_CST);
    rt->ready = 0u;
    uint32_t st = __atomic_load_n(&rt->build_state, __ATOMIC_ACQUIRE);
    if (st == OG_DDX_STATE_READY || st == OG_DDX_STATE_BUILDING)
        __atomic_store_n(&rt->build_state, OG_DDX_STATE_DISABLED, __ATOMIC_RELEASE);
    __asm__ volatile("dmb sy" ::: "memory");
}
