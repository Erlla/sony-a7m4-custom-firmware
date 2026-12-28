/*
 * me_dbl_banner.c — Non-Blocking Hardware-Proven OSD Status Pill for A7M4 Double Exposure
 *
 * Lives in Stage 1C `PH[28]` RX (`0x09400000`) / `PH[29]` RW (`0x09420000`).
 * Compiled with `COMPILE_FLAGS` (`-mgeneral-regs-only`, `-fpie`, `-Wall -Wextra -Werror`):
 *   - ZERO `.data`, ZERO static pointer arrays in `.rodata`, ZERO dynamic relocations,
 *     ZERO LSE atomics, ZERO FP/SIMD instructions, ZERO heap allocations.
 */
#include "me_dbl_banner.h"
#include "../me_dbl_proto.h"
#include <stddef.h>
#include <stdint.h>

/* =========================================================================
 * 1. External Bindings (resolved via build_stage1c.py linker script; zero GOT)
 * ========================================================================= */
#pragma GCC visibility push(hidden)

extern int32_t me_plt_reg_draw_comp(int32_t (*cb)(void *, void *), uint64_t magic); /* 0x017175d0 */
extern int32_t me_plt_bmp_get_rect(void *bmp, const int16_t **out_rect);            /* 0x01716430 */
extern int32_t me_plt_bmp_get_fmt(void *bmp, uint32_t *out_fmt);                    /* 0x01716bc0 */
extern int32_t me_plt_bmp_get_size(void *bmp, uint64_t *out_size);                  /* 0x01715c60 */
extern int32_t me_plt_bmp_wlock(void *bmp, int32_t timeout, void **out_bits);       /* 0x01717830 */
extern int32_t me_plt_bmp_wunlock(void *bmp);                                       /* 0x01716d20 */

extern const volatile uint32_t *me_stock_native_language_get(void);                 /* 0x028f9634 */
extern volatile uint32_t        me_stock_draw_state_var;                            /* 0x05a5d7f8 */

extern int32_t  main_dcal_ui_pre_present(void *dst_bmp, void *copy_src_bmp);
extern uint32_t main_dcal_ui_is_open(void);

#pragma GCC visibility pop

/* =========================================================================
 * 2. Constants & Language / Font Tables (Pure Integers -> Zero Relocations)
 * ========================================================================= */
#define ME_BANNER_DCALPRE1_MAGIC  UINT64_C(0x4443414C50524531) /* "DCALPRE1" */

#define ME_LANG_EN  0u
#define ME_LANG_SC  1u  /* PRM 0x75b == 25: Simplified Chinese  */
#define ME_LANG_TC  2u  /* PRM 0x75b == 24: Traditional Chinese */

#define ME_PILL_H        36
#define ME_PILL_PAD_X    16
#define ME_PILL_DOT_SZ   10
#define ME_PILL_DOT_GAP  10
#define ME_PILL_MIN_W    164

/* Minimal 15-glyph crisp 16x16 CJK bitmap font (strictly sorted by Unicode codepoint
 * for binary search; covers SC/TC "多重曝光 合成中 / 合成完成 / 合成失败 / 合成失敗 / 尺寸不符"). */
#define ME_BANNER_CJK_COUNT 15u

typedef struct {
    uint16_t cp;
    uint16_t rows[16];
} me_cjk_glyph_t;

static const me_cjk_glyph_t me_banner_cjk_font[ME_BANNER_CJK_COUNT] = {
    { 0x4e0du, { 0x0000,0x7ffc,0x0080,0x0080,0x0100,0x0100,0x0340,0x0520,0x0910,0x1108,0x2104,0x4104,0x8100,0x0100,0x0100,0x0100 } }, /* 不 */
    { 0x4e2du, { 0x0100,0x0100,0x0100,0x0100,0x3ff8,0x2108,0x2108,0x2108,0x2108,0x2108,0x3ff8,0x2108,0x0100,0x0100,0x0100,0x0100 } }, /* 中 */
    { 0x5149u, { 0x0100,0x2108,0x1108,0x0910,0x0920,0x0100,0xfffe,0x0440,0x0440,0x0440,0x0440,0x0842,0x0842,0x1042,0x203e,0xc000 } }, /* 光 */
    { 0x5408u, { 0x0100,0x0100,0x0280,0x0440,0x0820,0x3018,0xcfe6,0x0000,0x0000,0x1ff0,0x1010,0x1010,0x1010,0x1010,0x1ff0,0x1010 } }, /* 合 */
    { 0x591au, { 0x0200,0x0200,0x07f0,0x0820,0x3840,0x0480,0x0340,0x0c80,0x71f8,0x0208,0x0c10,0x3220,0x0140,0x0180,0x0e00,0x7000 } }, /* 多 */
    { 0x5931u, { 0x0100,0x1100,0x1100,0x1100,0x3ff8,0x2100,0x4100,0x0100,0xfffe,0x0280,0x0440,0x0440,0x0820,0x1010,0x2008,0xc006 } }, /* 失 */
    { 0x5b8cu, { 0x0200,0x0100,0x7ffe,0x4002,0x8004,0x1ff0,0x0000,0x0000,0x7ffc,0x0440,0x0440,0x0440,0x0844,0x0844,0x1044,0x603c } }, /* 完 */
    { 0x5bf8u, { 0x0040,0x0040,0x0040,0x0040,0xfffe,0x0040,0x0040,0x0040,0x1040,0x0840,0x0840,0x0040,0x0040,0x0040,0x0140,0x0080 } }, /* 寸 */
    { 0x5c3au, { 0x0000,0x1ff8,0x1008,0x1008,0x1008,0x1008,0x1ff8,0x1080,0x1080,0x1080,0x1040,0x1040,0x2020,0x2010,0x4008,0x8006 } }, /* 尺 */
    { 0x6210u, { 0x0050,0x0048,0x0040,0x3ffe,0x2040,0x2040,0x2044,0x3e44,0x2244,0x2228,0x2228,0x2212,0x2a32,0x444a,0x4086,0x8102 } }, /* 成 */
    { 0x6557u, { 0x0040,0x7c40,0x4480,0x44fe,0x7d08,0x4508,0x4688,0x7c88,0x4488,0x4450,0x7c50,0x0020,0x2850,0x2488,0x4504,0x8202 } }, /* 敗 */
    { 0x66ddu, { 0x03f8,0x0208,0xf3f8,0x9208,0x93f8,0x9110,0x97fc,0xf110,0x9ffe,0x9110,0x9248,0x9554,0xf0e0,0x9150,0x0248,0x00c0 } }, /* 曝 */
    { 0x7b26u, { 0x1040,0x1040,0x3f7e,0x4890,0x8508,0x0810,0x0810,0x13fe,0x3010,0x5110,0x9090,0x1090,0x1010,0x1010,0x1050,0x1020 } }, /* 符 */
    { 0x8d25u, { 0x0040,0x7c40,0x4440,0x5480,0x54fe,0x5508,0x5688,0x5488,0x5488,0x5450,0x5450,0x1020,0x2850,0x2488,0x4504,0x8202 } }, /* 败 */
    { 0x91cdu, { 0x0010,0x00f8,0x3f00,0x0100,0xfffe,0x0100,0x1ff0,0x1110,0x1ff0,0x1110,0x1ff0,0x0100,0x3ff8,0x0100,0xfffe,0x0000 } }, /* 重 */
};

/* Compact 5x7 uppercase ASCII bitmap font (5 columns, bit0=top..bit6=bottom) */
static const uint8_t me_font5x7_az[26][5] = {
    {0x7E,0x11,0x11,0x11,0x7E}, /* A */
    {0x7F,0x49,0x49,0x49,0x36}, /* B */
    {0x3E,0x41,0x41,0x41,0x22}, /* C */
    {0x7F,0x41,0x41,0x22,0x1C}, /* D */
    {0x7F,0x49,0x49,0x49,0x41}, /* E */
    {0x7F,0x09,0x09,0x09,0x01}, /* F */
    {0x3E,0x41,0x49,0x49,0x7A}, /* G */
    {0x7F,0x08,0x08,0x08,0x7F}, /* H */
    {0x00,0x41,0x7F,0x41,0x00}, /* I */
    {0x20,0x40,0x41,0x3F,0x01}, /* J */
    {0x7F,0x08,0x14,0x22,0x41}, /* K */
    {0x7F,0x40,0x40,0x40,0x40}, /* L */
    {0x7F,0x02,0x0C,0x02,0x7F}, /* M */
    {0x7F,0x04,0x08,0x10,0x7F}, /* N */
    {0x3E,0x41,0x41,0x41,0x3E}, /* O */
    {0x7F,0x09,0x09,0x09,0x06}, /* P */
    {0x3E,0x41,0x51,0x21,0x5E}, /* Q */
    {0x7F,0x09,0x19,0x29,0x46}, /* R */
    {0x46,0x49,0x49,0x49,0x31}, /* S */
    {0x01,0x01,0x7F,0x01,0x01}, /* T */
    {0x3F,0x40,0x40,0x40,0x3F}, /* U */
    {0x1F,0x20,0x40,0x20,0x1F}, /* V */
    {0x3F,0x40,0x38,0x40,0x3F}, /* W */
    {0x63,0x14,0x08,0x14,0x63}, /* X */
    {0x07,0x08,0x70,0x08,0x07}, /* Y */
    {0x61,0x51,0x49,0x45,0x43}, /* Z */
};

/* Rounded-corner horizontal inset per row (radius = 6 px) */
static const int32_t me_pill_corner_inset[6] = { 5, 3, 2, 1, 1, 0 };

/* =========================================================================
 * 3. Module State (Zero-Initialized in PH[29] .bss)
 * ========================================================================= */
typedef struct {
    volatile uint32_t state;        /* enum me_dbl_banner_state */
    volatile uint32_t anim_step;    /* 0..2 -> '.' / '..' / '...' */
    volatile int32_t  err_code;     /* ME_DBL_ERR_* when state == ERROR */
    volatile uint32_t lang;         /* ME_LANG_EN / SC / TC */
    volatile uint64_t expire_ms;    /* Monotonic ms deadline for DONE/ERROR */
    void *volatile    gfxeng;       /* Cached GraphicsEngine* for OSD wakeup */
    volatile uint32_t registered;   /* 1 once [libObj+0x2d4f00] holds me_dbl_pre_present_mux */
    volatile uint32_t paint_count;  /* Diagnostic counter of painted frames */
} me_dbl_banner_state_t;

static me_dbl_banner_state_t g_banner;

/* =========================================================================
 * 4. Helpers: Language Query & Hardware-Proven OSD Wakeup
 * ========================================================================= */
static uint32_t banner_query_lang(void) {
    const volatile uint32_t *lp = me_stock_native_language_get();
    if (!lp) return ME_LANG_EN;
    uint32_t raw = *lp;
    if (raw == 25u) return ME_LANG_SC;
    if (raw == 24u) return ME_LANG_TC;
    return ME_LANG_EN;
}

/* Worker-thread safe OSD wakeup (identical to hardware-proven ap_dcal_ui_on_sd_probe_done):
 * clears GraphicsEngine dirty flags [0x310]/[0x32a] and sets appFw draw_state_var = 0
 * so Sony's UI loop redraws & invokes FbrmPresent -> PRE_TRAMP within <= 27 ms. */
static void banner_wake_osd(void) {
    void *ge = __atomic_load_n(&g_banner.gfxeng, __ATOMIC_ACQUIRE);
    if (ge) {
        ((volatile uint8_t *)ge)[0x310] = 0u;
        ((volatile uint8_t *)ge)[0x32a] = 0u;
    }
    __asm__ volatile ("dmb ish" ::: "memory");
    __atomic_store_n(&me_stock_draw_state_var, 0u, __ATOMIC_RELEASE);
}

/* =========================================================================
 * 5. Direct 1:1 OnBitmap Pixel Primitives (fmt=1 RGBA4444 & fmt=2 RGBA8888)
 * ========================================================================= */
typedef struct {
    uint8_t *bits;
    int32_t  w;
    int32_t  h;
    int32_t  stride;
    uint32_t fmt; /* 1 = RGBA4444 LE, 2 = RGBA8888 LE [A,B,G,R] */
} me_fb_t;

static inline uint32_t me_pack_rgba8888(uint8_t r, uint8_t g, uint8_t b, uint8_t a) {
    return ((uint32_t)r << 24) | ((uint32_t)g << 16) | ((uint32_t)b << 8) | (uint32_t)a;
}

static inline uint16_t me_pack_rgba4444(uint8_t r, uint8_t g, uint8_t b, uint8_t a) {
    return (uint16_t)((((uint32_t)r & 0xF0u) << 8) |
                      (((uint32_t)g & 0xF0u) << 4) |
                      ((uint32_t)b & 0xF0u) |
                      ((uint32_t)a >> 4));
}

/* 1:1 native pixel fill (NO 640x480 virtual scaling -> identical aspect on Landscape & Portrait!) */
static void me_fb_fill_rect(const me_fb_t *fb, int32_t x0, int32_t y0, int32_t x1, int32_t y1,
                            uint8_t r, uint8_t g, uint8_t b, uint8_t a) {
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > fb->w) x1 = fb->w;
    if (y1 > fb->h) y1 = fb->h;
    if (x0 >= x1 || y0 >= y1) return;

    if (fb->fmt == 2u) {
        uint32_t px = me_pack_rgba8888(r, g, b, a);
        for (int32_t y = y0; y < y1; y++) {
            uint32_t *row = (uint32_t *)(fb->bits + (size_t)y * (size_t)fb->stride);
            for (int32_t x = x0; x < x1; x++)
                row[x] = px;
        }
    } else if (fb->fmt == 1u) {
        uint16_t px = me_pack_rgba4444(r, g, b, a);
        for (int32_t y = y0; y < y1; y++) {
            uint16_t *row = (uint16_t *)(fb->bits + (size_t)y * (size_t)fb->stride);
            for (int32_t x = x0; x < x1; x++)
                row[x] = px;
        }
    }
}

static void me_fb_draw_rounded_pill(const me_fb_t *fb, int32_t x0, int32_t y0,
                                    int32_t x1, int32_t y1,
                                    uint8_t br, uint8_t bg, uint8_t bb) {
    int32_t ph = y1 - y0;
    if (ph < 12 || (x1 - x0) < 24) return;
    for (int32_t dy = 0; dy < ph; dy++) {
        int32_t dist = dy;
        if (ph - 1 - dy < dist) dist = ph - 1 - dy;
        int32_t inset = (dist < 6) ? me_pill_corner_inset[dist] : 0;
        int32_t rx0 = x0 + inset;
        int32_t rx1 = x1 - inset;
        int32_t y = y0 + dy;

        /* 1px crisp dark outer shadow outline for legibility over bright highlights */
        me_fb_fill_rect(fb, rx0, y, rx1, y + 1, 0u, 0u, 0u, 240u);

        if (dy == 0 || dy == ph - 1) {
            continue;
        }
        if (dy == 1 || dy == 2 || dy == ph - 2 || dy == ph - 3) {
            /* Top/bottom 2px rounded accent border inside outer 1px shadow */
            me_fb_fill_rect(fb, rx0 + 1, y, rx1 - 1, y + 1, br, bg, bb, 255u);
        } else {
            /* 2px left/right accent border + dark translucent glass fill (alpha 224) */
            me_fb_fill_rect(fb, rx0 + 1, y, rx0 + 3, y + 1, br, bg, bb, 255u);
            me_fb_fill_rect(fb, rx1 - 3, y, rx1 - 1, y + 1, br, bg, bb, 255u);
            me_fb_fill_rect(fb, rx0 + 3, y, rx1 - 3, y + 1, 16u, 18u, 22u, 224u);
        }
    }
}

static const uint16_t *me_cjk_find(uint16_t cp) {
    uint32_t lo = 0u, hi = ME_BANNER_CJK_COUNT;
    while (lo < hi) {
        uint32_t mid = lo + ((hi - lo) >> 1);
        uint16_t cur = me_banner_cjk_font[mid].cp;
        if (cur == cp) return me_banner_cjk_font[mid].rows;
        if (cur < cp) lo = mid + 1u;
        else hi = mid;
    }
    return 0;
}

static void me_fb_draw_cjk(const me_fb_t *fb, int32_t x, int32_t y, uint16_t cp,
                           uint8_t r, uint8_t g, uint8_t b, uint8_t a) {
    const uint16_t *rows = me_cjk_find(cp);
    if (!rows) return;
    for (int32_t row = 0; row < 16; row++) {
        uint16_t bits = rows[row];
        if (!bits) continue;
        for (int32_t col = 0; col < 16; col++) {
            if (bits & (uint16_t)(1u << (15 - col))) {
                me_fb_fill_rect(fb, x + col, y + row, x + col + 1, y + row + 1, r, g, b, a);
            }
        }
    }
}

static void me_fb_draw_ascii(const me_fb_t *fb, int32_t x, int32_t y, char ch,
                             uint8_t r, uint8_t g, uint8_t b, uint8_t a) {
    if (ch >= 'a' && ch <= 'z') ch = (char)(ch - 'a' + 'A');
    if (ch < 'A' || ch > 'Z') return;
    const uint8_t *cols = me_font5x7_az[(unsigned)(ch - 'A')];
    for (int32_t c = 0; c < 5; c++) {
        uint8_t bits = cols[c];
        if (!bits) continue;
        for (int32_t row = 0; row < 7; row++) {
            if (bits & (1u << row)) {
                me_fb_fill_rect(fb, x + c * 2, y + row * 2,
                                x + (c + 1) * 2, y + (row + 1) * 2, r, g, b, a);
            }
        }
    }
}

static int32_t me_measure_utf8(const char *s) {
    int32_t w = 0;
    const uint8_t *p = (const uint8_t *)s;
    while (*p) {
        if (*p < 0x80u) {
            if (*p == ' ') w += 8;
            else if (*p == '.') w += 6;
            else w += 12;
            p += 1;
        } else if ((*p & 0xF0u) == 0xE0u && p[1] && p[2]) {
            w += 17;
            p += 3;
        } else {
            p += 1;
        }
    }
    return (w > 1) ? (w - 1) : w;
}

static void me_draw_utf8(const me_fb_t *fb, int32_t x, int32_t y, const char *s,
                         uint8_t r, uint8_t g, uint8_t b, uint8_t a) {
    int32_t cx = x;
    const uint8_t *p = (const uint8_t *)s;
    while (*p) {
        if (*p < 0x80u) {
            if (*p == ' ') {
                cx += 8;
            } else if (*p == '.') {
                /* Crisp 3x3 baseline dot */
                me_fb_fill_rect(fb, cx + 1, y + 12, cx + 4, y + 15, r, g, b, a);
                cx += 6;
            } else {
                me_fb_draw_ascii(fb, cx, y + 1, (char)*p, r, g, b, a);
                cx += 12;
            }
            p += 1;
        } else if ((*p & 0xF0u) == 0xE0u && p[1] && p[2]) {
            uint16_t cp = (uint16_t)((((uint32_t)(p[0] & 0x0Fu)) << 12) |
                                     (((uint32_t)(p[1] & 0x3Fu)) << 6) |
                                     ((uint32_t)(p[2] & 0x3Fu)));
            me_fb_draw_cjk(fb, cx, y, cp, r, g, b, a);
            cx += 17;
            p += 3;
        } else {
            p += 1;
        }
    }
}

static void me_fb_flush_rows(uint8_t *bits, int32_t stride, int32_t y0, int32_t y1) {
    if (y0 < 0) y0 = 0;
    if (y1 <= y0 || stride <= 0) return;
    uintptr_t start = ((uintptr_t)bits + (uintptr_t)y0 * (uintptr_t)stride) & ~(uintptr_t)63u;
    uintptr_t end   = (uintptr_t)bits + (uintptr_t)y1 * (uintptr_t)stride;
    for (uintptr_t p = start; p < end; p += 64u) {
        __asm__ volatile ("dc cvac, %0" :: "r"(p) : "memory");
    }
    __asm__ volatile ("dsb sy" ::: "memory");
}

/* Pure switch returning string literals -> PC-relative ADRP/ADD, ZERO .rela.rodata! */
static const char *banner_text_for(uint32_t state, uint32_t lang, int32_t err_code,
                                   uint32_t anim_step, const char **out_measure_ref) {
    switch (state) {
    case ME_DBL_BANNER_SYNTHESIZING:
        if (lang == ME_LANG_SC || lang == ME_LANG_TC) {
            /* "多重曝光 合成中." / ".." / "..." (fixed pill width measured from "...") */
            *out_measure_ref = "\xe5\xa4\x9a\xe9\x87\x8d\xe6\x9b\x9d\xe5\x85\x89 "
                               "\xe5\x90\x88\xe6\x88\x90\xe4\xb8\xad...";
            if (anim_step == 0u)
                return "\xe5\xa4\x9a\xe9\x87\x8d\xe6\x9b\x9d\xe5\x85\x89 "
                       "\xe5\x90\x88\xe6\x88\x90\xe4\xb8\xad.";
            if (anim_step == 1u)
                return "\xe5\xa4\x9a\xe9\x87\x8d\xe6\x9b\x9d\xe5\x85\x89 "
                       "\xe5\x90\x88\xe6\x88\x90\xe4\xb8\xad..";
            return "\xe5\xa4\x9a\xe9\x87\x8d\xe6\x9b\x9d\xe5\x85\x89 "
                   "\xe5\x90\x88\xe6\x88\x90\xe4\xb8\xad...";
        }
        *out_measure_ref = "DBL EXP BLENDING...";
        if (anim_step == 0u) return "DBL EXP BLENDING.";
        if (anim_step == 1u) return "DBL EXP BLENDING..";
        return "DBL EXP BLENDING...";

    case ME_DBL_BANNER_DONE:
        if (lang == ME_LANG_SC || lang == ME_LANG_TC) {
            /* "多重曝光 合成完成" */
            const char *s = "\xe5\xa4\x9a\xe9\x87\x8d\xe6\x9b\x9d\xe5\x85\x89 "
                            "\xe5\x90\x88\xe6\x88\x90\xe5\xae\x8c\xe6\x88\x90";
            *out_measure_ref = s;
            return s;
        }
        *out_measure_ref = "DBL EXP SAVED";
        return "DBL EXP SAVED";

    case ME_DBL_BANNER_ERROR:
        if (err_code == (int32_t)ME_DBL_ERR_DIM_MISMATCH) {
            if (lang == ME_LANG_SC || lang == ME_LANG_TC) {
                /* "多重曝光 尺寸不符" */
                const char *s = "\xe5\xa4\x9a\xe9\x87\x8d\xe6\x9b\x9d\xe5\x85\x89 "
                                "\xe5\xb0\xba\xe5\xaf\xb8\xe4\xb8\x8d\xe7\xac\xa6";
                *out_measure_ref = s;
                return s;
            }
            *out_measure_ref = "SIZE MISMATCH";
            return "SIZE MISMATCH";
        }
        if (lang == ME_LANG_SC) {
            /* "多重曝光 合成失败" */
            const char *s = "\xe5\xa4\x9a\xe9\x87\x8d\xe6\x9b\x9d\xe5\x85\x89 "
                            "\xe5\x90\x88\xe6\x88\x90\xe5\xa4\xb1\xe8\xb4\xa5";
            *out_measure_ref = s;
            return s;
        }
        if (lang == ME_LANG_TC) {
            /* "多重曝光 合成失敗" */
            const char *s = "\xe5\xa4\x9a\xe9\x87\x8d\xe6\x9b\x9d\xe5\x85\x89 "
                            "\xe5\x90\x88\xe6\x88\x90\xe5\xa4\xb1\xe6\x95\x97";
            *out_measure_ref = s;
            return s;
        }
        *out_measure_ref = "DBL EXP FAILED";
        return "DBL EXP FAILED";

    default:
        *out_measure_ref = "";
        return "";
    }
}

static void banner_paint_on_bitmap(void *dst_bmp, uint32_t state, uint32_t dcal_open) {
    const int16_t *rect = 0;
    uint32_t fmt = 0u;
    uint64_t bsz = 0u;
    void *bits = 0;

    if (me_plt_bmp_get_rect(dst_bmp, &rect) != 0 || !rect) return;
    if (me_plt_bmp_get_fmt(dst_bmp, &fmt) != 0 || (fmt != 1u && fmt != 2u)) return;
    if (me_plt_bmp_get_size(dst_bmp, &bsz) != 0) return;

    int32_t w = (int32_t)rect[2];
    int32_t h = (int32_t)rect[3];
    uint32_t bpp = (fmt == 2u) ? 4u : 2u;
    if (w < 320 || w > 1920 || h < 240 || h > 1080 ||
        bsz < (uint64_t)w * (uint64_t)h * (uint64_t)bpp) {
        return;
    }
    int32_t stride = (int32_t)(bsz / (uint64_t)h);
    if (stride < (int32_t)((uint32_t)w * bpp)) return;

    /* Non-blocking lock (timeout=0): never stalls MPGRM_GPE0 */
    if (me_plt_bmp_wlock(dst_bmp, 0, &bits) != 0 || !bits) return;
    if ((fmt == 2u && (((uintptr_t)bits & 3u) != 0u || ((uint32_t)stride & 3u) != 0u)) ||
        (fmt == 1u && (((uintptr_t)bits & 1u) != 0u || ((uint32_t)stride & 1u) != 0u))) {
        (void)me_plt_bmp_wunlock(dst_bmp);
        return;
    }

    uint32_t lang = __atomic_load_n(&g_banner.lang, __ATOMIC_ACQUIRE);
    uint32_t step = __atomic_load_n(&g_banner.anim_step, __ATOMIC_ACQUIRE) % 3u;
    int32_t  errc = __atomic_load_n(&g_banner.err_code, __ATOMIC_ACQUIRE);
    const char *ref_txt = "";
    const char *txt = banner_text_for(state, lang, errc, step, &ref_txt);
    int32_t ref_w = me_measure_utf8(ref_txt);

    int32_t pill_w = ME_PILL_PAD_X + ME_PILL_DOT_SZ + ME_PILL_DOT_GAP + ref_w + ME_PILL_PAD_X;
    if (pill_w < ME_PILL_MIN_W) pill_w = ME_PILL_MIN_W;
    if (pill_w > w - 24) pill_w = w - 24;

    int32_t x0 = (w - pill_w) / 2;
    int32_t x1 = x0 + pill_w;
    int32_t y0 = dcal_open ? 114 : ((h > w) ? 84 : 78);
    int32_t y1 = y0 + ME_PILL_H;
    if (y1 > h - 8) {
        y1 = h - 8;
        y0 = y1 - ME_PILL_H;
    }

    /* Accent border & indicator dot colors */
    uint8_t br = 245u, bg = 166u, bb = 35u;
    uint8_t dr = 255u, dg = 196u, db = 64u;
    if (state == (uint32_t)ME_DBL_BANNER_SYNTHESIZING) {
        /* 3-phase amber pulse synchronized with 400ms dot tick */
        if (step == 1u) {
            dr = 245u; dg = 156u; db = 32u;
        } else if (step == 2u) {
            dr = 176u; dg = 112u; db = 24u;
        }
    } else if (state == (uint32_t)ME_DBL_BANNER_DONE) {
        br = 64u;  bg = 218u; bb = 124u;
        dr = 92u;  dg = 236u; db = 148u;
    } else if (state == (uint32_t)ME_DBL_BANNER_ERROR) {
        br = 239u; bg = 68u;  bb = 68u;
        dr = 255u; dg = 96u;  db = 96u;
    }

    me_fb_t fb = { (uint8_t *)bits, w, h, stride, fmt };
    me_fb_draw_rounded_pill(&fb, x0, y0, x1, y1, br, bg, bb);

    /* Rounded 10x10 indicator dot (1px clipped corners) */
    int32_t dot_x = x0 + ME_PILL_PAD_X;
    int32_t dot_y = y0 + (ME_PILL_H - ME_PILL_DOT_SZ) / 2;
    me_fb_fill_rect(&fb, dot_x + 1, dot_y,     dot_x + ME_PILL_DOT_SZ - 1, dot_y + ME_PILL_DOT_SZ,     dr, dg, db, 255u);
    me_fb_fill_rect(&fb, dot_x,     dot_y + 1, dot_x + ME_PILL_DOT_SZ,     dot_y + ME_PILL_DOT_SZ - 1, dr, dg, db, 255u);

    /* Crisp white localized text centered inside pill */
    int32_t text_x = dot_x + ME_PILL_DOT_SZ + ME_PILL_DOT_GAP;
    int32_t text_y = y0 + (ME_PILL_H - 16) / 2;
    me_draw_utf8(&fb, text_x, text_y, txt, 255u, 255u, 255u, 255u);

    /* Flush ONLY the 36-row pill band (~46 KiB in RGBA4444) to RAM for Display Engine DMA */
    me_fb_flush_rows((uint8_t *)bits, stride, y0, y1);
    (void)me_plt_bmp_wunlock(dst_bmp);
    __atomic_add_fetch(&g_banner.paint_count, 1u, __ATOMIC_RELAXED);
}

/* =========================================================================
 * 6. Public Hook & Multiplexer Entry Points
 * ========================================================================= */
/* Kept hidden (non-interposable under -fpie, still global in .symtab & gc_roots)
 * so taking &me_dbl_pre_present_mux emits PC-relative ADRP/ADD with ZERO GOT relocs. */
int32_t me_dbl_pre_present_mux(void *dst_bmp, void *copy_src_bmp) {
    /* DCALPUSH (copy_src_bmp != NULL) belongs exclusively to PH[26] DCAL UI */
    if (copy_src_bmp != 0) {
        return main_dcal_ui_pre_present(dst_bmp, copy_src_bmp);
    }

    uint32_t dcal_open = main_dcal_ui_is_open();
    if (dcal_open) {
        (void)main_dcal_ui_pre_present(dst_bmp, 0);
    }

    uint32_t st = __atomic_load_n(&g_banner.state, __ATOMIC_ACQUIRE);
    if (st != (uint32_t)ME_DBL_BANNER_IDLE && dst_bmp != 0) {
        banner_paint_on_bitmap(dst_bmp, st, dcal_open);
    }
    return 0;
}

__attribute__((visibility("default")))
int32_t me_dbl_banner_ensure_registered(void) {
    if (__atomic_load_n(&g_banner.registered, __ATOMIC_ACQUIRE))
        return 0;
    uint32_t expected = 0u;
    if (!__atomic_compare_exchange_n(&g_banner.registered, &expected, 1u,
                                     0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
        return 0;
    }
    int32_t rc = me_plt_reg_draw_comp(me_dbl_pre_present_mux, ME_BANNER_DCALPRE1_MAGIC);
    if (rc != 0) {
        __atomic_store_n(&g_banner.registered, 0u, __ATOMIC_RELEASE);
    }
    return rc;
}

__attribute__((visibility("default")))
int32_t me_dbl_dcal_reg_cb_hook(int32_t (*cb)(void *, void *), uint64_t magic) {
    if (magic == ME_BANNER_DCALPRE1_MAGIC) {
        (void)cb;
        return me_dbl_banner_ensure_registered();
    }
    return me_plt_reg_draw_comp(cb, magic);
}

/* =========================================================================
 * 7. Thread-Safe Banner State Control & Auto-Dismiss Timer
 * ========================================================================= */
__attribute__((visibility("default")))
void me_dbl_banner_set_gfxeng(void *gfxeng) {
    if (gfxeng) {
        __atomic_store_n(&g_banner.gfxeng, gfxeng, __ATOMIC_RELEASE);
    }
}

__attribute__((visibility("default")))
void me_dbl_banner_show_synthesizing(void) {
    (void)me_dbl_banner_ensure_registered();
    __atomic_store_n(&g_banner.lang, banner_query_lang(), __ATOMIC_RELEASE);
    __atomic_store_n(&g_banner.err_code, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&g_banner.expire_ms, 0ULL, __ATOMIC_RELEASE);
    uint32_t prev = __atomic_load_n(&g_banner.state, __ATOMIC_ACQUIRE);
    if (prev != (uint32_t)ME_DBL_BANNER_SYNTHESIZING) {
        __atomic_store_n(&g_banner.anim_step, 0u, __ATOMIC_RELEASE);
        __atomic_store_n(&g_banner.state, (uint32_t)ME_DBL_BANNER_SYNTHESIZING, __ATOMIC_RELEASE);
    }
    banner_wake_osd();
}

__attribute__((visibility("default")))
void me_dbl_banner_tick_anim(void) {
    if (__atomic_load_n(&g_banner.state, __ATOMIC_ACQUIRE) != (uint32_t)ME_DBL_BANNER_SYNTHESIZING)
        return;
    uint32_t next = (__atomic_load_n(&g_banner.anim_step, __ATOMIC_ACQUIRE) + 1u) % 3u;
    __atomic_store_n(&g_banner.anim_step, next, __ATOMIC_RELEASE);
    banner_wake_osd();
}

__attribute__((visibility("default")))
void me_dbl_banner_show_done(uint64_t now_ms) {
    (void)me_dbl_banner_ensure_registered();
    __atomic_store_n(&g_banner.lang, banner_query_lang(), __ATOMIC_RELEASE);
    __atomic_store_n(&g_banner.err_code, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&g_banner.expire_ms, now_ms + (uint64_t)ME_DBL_BANNER_DONE_MS, __ATOMIC_RELEASE);
    __atomic_store_n(&g_banner.state, (uint32_t)ME_DBL_BANNER_DONE, __ATOMIC_RELEASE);
    banner_wake_osd();
}

__attribute__((visibility("default")))
void me_dbl_banner_show_error(int32_t err_code, uint64_t now_ms) {
    (void)me_dbl_banner_ensure_registered();
    __atomic_store_n(&g_banner.lang, banner_query_lang(), __ATOMIC_RELEASE);
    __atomic_store_n(&g_banner.err_code, err_code, __ATOMIC_RELEASE);
    __atomic_store_n(&g_banner.expire_ms, now_ms + (uint64_t)ME_DBL_BANNER_ERROR_MS, __ATOMIC_RELEASE);
    __atomic_store_n(&g_banner.state, (uint32_t)ME_DBL_BANNER_ERROR, __ATOMIC_RELEASE);
    banner_wake_osd();
}

__attribute__((visibility("default")))
void me_dbl_banner_clear(void) {
    uint32_t prev = __atomic_exchange_n(&g_banner.state, (uint32_t)ME_DBL_BANNER_IDLE, __ATOMIC_ACQ_REL);
    __atomic_store_n(&g_banner.expire_ms, 0ULL, __ATOMIC_RELEASE);
    if (prev != (uint32_t)ME_DBL_BANNER_IDLE) {
        banner_wake_osd();
    }
}

__attribute__((visibility("default")))
uint32_t me_dbl_banner_check_timeout_ms(uint64_t now_ms) {
    uint32_t st = __atomic_load_n(&g_banner.state, __ATOMIC_ACQUIRE);
    if (st != (uint32_t)ME_DBL_BANNER_DONE && st != (uint32_t)ME_DBL_BANNER_ERROR)
        return 0u;
    uint64_t exp = __atomic_load_n(&g_banner.expire_ms, __ATOMIC_ACQUIRE);
    if (now_ms >= exp) {
        uint32_t expected = st;
        if (__atomic_compare_exchange_n(&g_banner.state, &expected, (uint32_t)ME_DBL_BANNER_IDLE,
                                        0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
            __atomic_store_n(&g_banner.expire_ms, 0ULL, __ATOMIC_RELEASE);
            banner_wake_osd();
        }
        return 0u;
    }
    uint64_t rem = exp - now_ms;
    return (rem > 5000ULL) ? 5000u : (uint32_t)rem;
}

/* =========================================================================
 * 8. Diagnostic Getters
 * ========================================================================= */
__attribute__((visibility("default")))
uint32_t me_dbl_banner_get_state(void) {
    return __atomic_load_n(&g_banner.state, __ATOMIC_ACQUIRE);
}

__attribute__((visibility("default")))
uint32_t me_dbl_banner_get_anim_step(void) {
    return __atomic_load_n(&g_banner.anim_step, __ATOMIC_ACQUIRE);
}

__attribute__((visibility("default")))
int32_t me_dbl_banner_get_err_code(void) {
    return __atomic_load_n(&g_banner.err_code, __ATOMIC_ACQUIRE);
}

__attribute__((visibility("default")))
uint32_t me_dbl_banner_is_registered(void) {
    return __atomic_load_n(&g_banner.registered, __ATOMIC_ACQUIRE);
}

__attribute__((visibility("default")))
uint32_t me_dbl_banner_get_paint_count(void) {
    return __atomic_load_n(&g_banner.paint_count, __ATOMIC_ACQUIRE);
}
