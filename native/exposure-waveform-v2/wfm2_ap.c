/*
 * AP view_histogram V2 exposure waveform renderer & runtime ON/OFF hot-toggle engine
 * for Sony ILCE-7M4 (6.02).
 *
 * Ported and adapted from Hearts-Ace/sony-a7r5-custom-firmware (waveform V2):
 *   - Consumes 748 B "WFM3" Stars-and-Bars OPD metering frames piggybacked into LiveView
 *     histogram notify packet tail (+0x10a..+0x409) via triple-buffered lock-free snapshot.
 *   - Supports all 10 A7M4 aspect ratios (native 3:2/4:3/16:9/1:1 + 6 custom ratios 4..9:
 *     17:6, 65:24, 5:4, 7:6, 7:3, 47:20) and OpenGate 3:2 Movie framing.
 *   - Synchronizes UI screen orientation (Landscape / Portrait CW90 / CCW90, accounting for
 *     flip-screen mirror mapping == 4) to CP queue 0x90030001 via 12 B "WFMO" IPC packet.
 *   - Playback Y/R/G/B histograms (geom_idx 5..8) bypass directly to stock setup/update.
 *   - Menu strings for MID 0x0443 (波形图显示) and MID 0x0446 (直方图水平线) are provided
 *     natively via A7M4's 34 shared UXC string banks (0x0204e8c0..0x0204e8c7), requiring
 *     zero TextSprite::setString hook.
 *   - Layout presets (Setup > Display Option > Waveform Position / Waveform Size) move the
 *     LiveView waveform to any screen corner and draw it at 1x / 1.5x / 2x: geometry, ticks and
 *     digits scale while 1-px lines stay 1 px. Waveform Smoothing draws each OPD column as
 *     sub-columns blended toward its neighbours. The choices persist in /setting/wfm2_layout.dat.
 */
#include <stddef.h>
#include <stdint.h>
#include "wfm2_protocol.h"
#if defined(__has_include) && !__has_include("stage1c_util.h")
#include "../usb-ssd-recording/stage1c_util.h"
#else
#include "stage1c_util.h"
#endif

#define WFM2_AP_READY_BIT       0x80000000u
/* Tight non-truncating Sprite slot upper bound for WFM3 (48 cols x 89 bins, <= 30 samples/col):
 *   - Static bezel/graticule/ticks/labels max: 58 rects (geom_idx 0..1; 2..3 = 33; 4 = 10)
 *   - Per column max distinct spans: <= 30 real points + <= 29 single-px bridges = 59 -> 48 * 59 = 2832 rects
 *   - Top clip + bottom crush 1px alert runs (alternating every other column): 2 * 24 = 48 rects
 */
#define WFM2_MAX_STATIC_RECTS   58u
#define WFM2_MAX_COL_SPANS      (2u * WFM2_MAX_ROWS - 1u)
#define WFM2_MAX_WAVE_RECTS     (WFM2_COLS * WFM2_MAX_COL_SPANS)
#define WFM2_MAX_ALERT_RECTS    (2u * ((WFM2_COLS + 1u) / 2u))
#define WFM2_TOTAL_RECTS        (WFM2_MAX_STATIC_RECTS + WFM2_MAX_WAVE_RECTS + WFM2_MAX_ALERT_RECTS)
#define WFM2_SPRITE_STAMP       (((uint32_t)WFM2_TOTAL_RECTS << 16u) | (uint32_t)WFM2_TOTAL_RECTS)
#define WFM2_STOCK_SPRITE_STAMP 0x00400040u
#define WFM2_WIDGET_SLOTS       4u
#define WFM2_LV_CONTAINER_W     217
#define WFM2_LV_CONTAINER_H     101
#define WFM2_LV_PAD_L           20
#define WFM2_LV_PAD_R           5
#define WFM2_LV_PAD_T           6
#define WFM2_LV_PAD_B           6

/* AP UI logical screen space shared by the rear LCD and EVF layouts. */
#define WFM2_SCREEN_W           640
#define WFM2_SCREEN_H           480
#define WFM2_CORNER_MARGIN      10

/* Waveform Position presets (menu raw values). Bit 0 = left edge, bit 1 = top edge. */
#define WFM2_POS_BOTTOM_RIGHT   0u
#define WFM2_POS_BOTTOM_LEFT    1u
#define WFM2_POS_TOP_RIGHT      2u
#define WFM2_POS_TOP_LEFT       3u
#define WFM2_POS_COUNT          4u
#define WFM2_POS_LEFT_BIT       1u
#define WFM2_POS_TOP_BIT        2u

/* Waveform Size presets (menu raw values): Small 1x, Medium 1.5x, Large 2x. */
#define WFM2_SIZE_SMALL         0u
#define WFM2_SIZE_COUNT         3u

/* Waveform Smoothing: up to this many blended sub-columns per OPD column. */
#define WFM2_SMOOTH_MAX_SLICES  4u

/* Option aliases of the reused MenuDB option arrays (passed to the commit callbacks). */
#define WFM2_MENU_POS_ALIAS0    0x0cceu /* MID 0x043f options 0..3 */
#define WFM2_MENU_SIZE_ALIAS0   0x0cc9u /* MID 0x043d options 0..2 */
#define WFM2_MENU_SMOOTH_ALIAS0 0x0cdcu /* MID 0x0442 options 0 = On, 1 = Off (stock titles) */

/* Box placement inside the LiveView container (wfm2_ap_widget_cache.place). */
#define WFM2_PLACE_CENTERED     0x01u
#define WFM2_PLACE_LEFT         0x02u
#define WFM2_PLACE_TOP          0x04u

#define WFM2_LAYOUT_MAGIC       0x4c4d4657u /* "WFML" little-endian */

_Static_assert(WFM2_TOTAL_RECTS == 2938u, "WFM2_TOTAL_RECTS must equal exact non-truncating bound 58+2832+48");
_Static_assert(WFM2_SPRITE_STAMP == 0x0b7a0b7au, "WFM2_SPRITE_STAMP must equal 0x0b7a0b7a");
_Static_assert(WFM2_TOTAL_RECTS <= 0xffffu, "WFM2_TOTAL_RECTS must fit uint16_t Sprite capacity");
_Static_assert(WFM2_SPRITE_STAMP != WFM2_STOCK_SPRITE_STAMP, "V2 Sprite stamp must differ from stock 64-bar stamp");

struct ux_vec2 {
    float x;
    float y;
};

struct stella_ccolor {
    uint64_t opaque;
};

/* Native A7M4 PLT imports resolved by linker script */
extern void *ap_plt_memcpy(void *dst, const void *src, size_t len);
extern void ap_plt_init_sprite(void *widget, void *sprite, uint16_t rect_count);
extern void ap_plt_vec2_init(struct ux_vec2 *out, float x, float y);
extern void ap_plt_set_rect_pos(void *sprite, uint16_t idx, const struct ux_vec2 *pos);
extern void ap_plt_set_rect_size(void *sprite, uint16_t idx, float w, float h);
extern void ap_plt_ccolor_init(struct stella_ccolor *out, uint8_t r, uint8_t g, uint8_t b, uint8_t a);
extern void ap_plt_set_rect_color(void *sprite, uint16_t idx, const struct stella_ccolor *color);
extern int ap_plt_osal_alloc(uint32_t qid, void **out, uint32_t size, uint32_t flags);
extern int ap_plt_osal_send(uint32_t qid, void *msg);
extern int ap_plt_osal_free(uint32_t qid, void *msg);
extern void ap_plt_osal_set_src(void *msg, uint32_t src);

/* Native A7M4 BSS symbols bound via linker script (PC-relative hidden visibility) */
extern const volatile uint32_t wfm2_native_081b_val __attribute__((visibility("hidden")));
extern const volatile uint32_t wfm2_native_direction_val __attribute__((visibility("hidden")));
extern const volatile uint32_t wfm2_native_mapping_val __attribute__((visibility("hidden")));

/* Stock trampolines defined in wfm2_ap_hooks.S */
extern void wfm2_native_setup_trampoline(uint8_t *this_data) __attribute__((visibility("hidden")));
extern void wfm2_native_update_trampoline(uint8_t *this_data) __attribute__((visibility("hidden")));

/* Exact RGBA4444 palette indices (all channels calibrated to n * 0x11) */
enum wfm2_color_id {
    WFM2_COL_NONE = 0,
    /* Exposure-zoned phosphor ramps: indices 1..22 */
    WFM2_COL_CRUSH_0 = 1,
    WFM2_COL_CRUSH_1,
    WFM2_COL_CRUSH_2,
    WFM2_COL_CRUSH_3,
    WFM2_COL_SHADOW_0,
    WFM2_COL_SHADOW_1,
    WFM2_COL_SHADOW_2,
    WFM2_COL_SHADOW_3,
    WFM2_COL_MID_0,
    WFM2_COL_MID_1,
    WFM2_COL_MID_2,
    WFM2_COL_MID_3,
    WFM2_COL_MID_4,
    WFM2_COL_MID_5,
    WFM2_COL_WARM_0,
    WFM2_COL_WARM_1,
    WFM2_COL_WARM_2,
    WFM2_COL_WARM_3,
    WFM2_COL_CLIP_0,
    WFM2_COL_CLIP_1,
    WFM2_COL_CLIP_2,
    WFM2_COL_CLIP_3,
    /* Static chrome, graticule, labels, and laser alerts */
    WFM2_COL_GLASS_BG,
    WFM2_COL_OUTER_FRAME,
    WFM2_COL_INNER_SHEEN,
    WFM2_COL_CORNER_L,
    WFM2_COL_AXIS_V,
    WFM2_COL_TICK_MAJOR,
    WFM2_COL_TICK_MINOR,
    WFM2_COL_THIRD_MARK,
    WFM2_COL_GUIDE_100,
    WFM2_COL_GUIDE_QTR,
    WFM2_COL_GUIDE_50,
    WFM2_COL_GUIDE_0,
    WFM2_COL_LABEL_100,
    WFM2_COL_LABEL_50,
    WFM2_COL_LABEL_0,
    WFM2_COL_CLIP_BAR,
    WFM2_COL_CRUSH_BAR,
    WFM2_COLOR_COUNT
};

static const uint16_t k_palette_rgba4444[WFM2_COLOR_COUNT] = {
    [WFM2_COL_NONE]        = 0x0000u,
    /* Shadow crush (b_eq=0..2, 4 tiers) */
    [WFM2_COL_CRUSH_0]     = 0x2AE5u,
    [WFM2_COL_CRUSH_1]     = 0x3CF8u,
    [WFM2_COL_CRUSH_2]     = 0x5DFCu,
    [WFM2_COL_CRUSH_3]     = 0x9FFFu,
    /* Shadows (b_eq=3..21, 4 tiers) */
    [WFM2_COL_SHADOW_0]    = 0x6AC4u,
    [WFM2_COL_SHADOW_1]    = 0x8CD7u,
    [WFM2_COL_SHADOW_2]    = 0xBDEBu,
    [WFM2_COL_SHADOW_3]    = 0xEFFFu,
    /* Midtones (b_eq=22..72, 6 tiers) */
    [WFM2_COL_MID_0]       = 0xABD4u,
    [WFM2_COL_MID_1]       = 0xBCE7u,
    [WFM2_COL_MID_2]       = 0xCDF9u,
    [WFM2_COL_MID_3]       = 0xDEFBu,
    [WFM2_COL_MID_4]       = 0xEFFDu,
    [WFM2_COL_MID_5]       = 0xFFFFu,
    /* Near-highlight champagne gold (b_eq=73..83, 4 tiers) */
    [WFM2_COL_WARM_0]      = 0xEC84u,
    [WFM2_COL_WARM_1]      = 0xFD88u,
    [WFM2_COL_WARM_2]      = 0xFD9Cu,
    [WFM2_COL_WARM_3]      = 0xFFBFu,
    /* Highlight clip coral red (b_eq=84..88, 4 tiers) */
    [WFM2_COL_CLIP_0]      = 0xF656u,
    [WFM2_COL_CLIP_1]      = 0xF54Au,
    [WFM2_COL_CLIP_2]      = 0xF53Eu,
    [WFM2_COL_CLIP_3]      = 0xF85Fu,
    /* Frame, scale, graticule, labels, alerts */
    [WFM2_COL_GLASS_BG]    = 0x001Cu,
    [WFM2_COL_OUTER_FRAME] = 0x345Eu,
    [WFM2_COL_INNER_SHEEN] = 0x6784u,
    [WFM2_COL_CORNER_L]    = 0xCCDFu,
    [WFM2_COL_AXIS_V]      = 0x4566u,
    [WFM2_COL_TICK_MAJOR]  = 0x9ABCu,
    [WFM2_COL_TICK_MINOR]  = 0x6789u,
    [WFM2_COL_THIRD_MARK]  = 0x7899u,
    [WFM2_COL_GUIDE_100]   = 0xA545u,
    [WFM2_COL_GUIDE_QTR]   = 0x5674u,
    [WFM2_COL_GUIDE_50]    = 0x89A7u,
    [WFM2_COL_GUIDE_0]     = 0x38A5u,
    [WFM2_COL_LABEL_100]   = 0xEDBEu,
    [WFM2_COL_LABEL_50]    = 0xDDEFu,
    [WFM2_COL_LABEL_0]     = 0x9DEFu,
    [WFM2_COL_CLIP_BAR]    = 0xF43Fu,
    [WFM2_COL_CRUSH_BAR]   = 0x4DFFu,
};

/* Aspect-matched inner plot dimensions for geom_idx 0..1 inside 217x101 container.
 * All 10 A7M4 ratios fit strictly inside plot_w <= 192, plot_h <= 89 within < 0.37% error.
 */
static const uint8_t k_aspect_plot_w[WFM2_ASPECT_COUNT] = {
    [WFM2_ASPECT_3_2]   = 134u, /* 134x89 -> 1.5056 (+0.37%), sub-box 159x101 */
    [WFM2_ASPECT_4_3]   = 119u, /* 119x89 -> 1.3371 (+0.28%), sub-box 144x101 */
    [WFM2_ASPECT_16_9]  = 158u, /* 158x89 -> 1.7753 (-0.14%), sub-box 183x101 */
    [WFM2_ASPECT_1_1]   =  89u, /*  89x89 -> 1.0000 ( 0.00%), sub-box 114x101 */
    [WFM2_ASPECT_17_6]  = 192u, /* 192x68 -> 2.8235 (-0.35%), sub-box 217x80  */
    [WFM2_ASPECT_65_24] = 192u, /* 192x71 -> 2.7042 (-0.15%), sub-box 217x83  */
    [WFM2_ASPECT_5_4]   = 111u, /* 111x89 -> 1.2472 (-0.22%), sub-box 136x101 */
    [WFM2_ASPECT_7_6]   = 104u, /* 104x89 -> 1.1685 (+0.16%), sub-box 129x101 */
    [WFM2_ASPECT_7_3]   = 191u, /* 191x82 -> 2.3293 (-0.17%), sub-box 216x94  */
    [WFM2_ASPECT_47_20] = 190u, /* 190x81 -> 2.3457 (-0.18%), sub-box 215x93  */
};

static const uint8_t k_aspect_plot_h[WFM2_ASPECT_COUNT] = {
    [WFM2_ASPECT_3_2]   = 89u,
    [WFM2_ASPECT_4_3]   = 89u,
    [WFM2_ASPECT_16_9]  = 89u,
    [WFM2_ASPECT_1_1]   = 89u,
    [WFM2_ASPECT_17_6]  = 68u,
    [WFM2_ASPECT_65_24] = 71u,
    [WFM2_ASPECT_5_4]   = 89u,
    [WFM2_ASPECT_7_6]   = 89u,
    [WFM2_ASPECT_7_3]   = 82u,
    [WFM2_ASPECT_47_20] = 81u,
};

struct wfm2_ap_widget_cache {
    uintptr_t widget;
    uintptr_t records;
    uint32_t geom_idx;
    int32_t raw_w;
    int32_t raw_h;
    uint16_t static_end;
    uint16_t prev_rect_end;
    uint16_t drawn_seq;
    uint8_t drawn_flags;
    uint8_t draw_state;   /* 0 = dirty, 1 = empty graticule drawn, 2 = waveform drawn */
    uint8_t aspect_id;    /* Last rendered aspect_id (0..9) */
    uint8_t place;        /* WFM2_PLACE_* box placement inside the container */
    uint8_t drawn_orient; /* Last rendered WFM2_ORIENT_* (0..2) */
    uint8_t scale2;       /* Drawn scale in halves: 2 = 1x, 3 = 1.5x, 4 = 2x */
    uint8_t smooth;       /* Waveform Smoothing state of the drawn frame */
};

struct wfm2_ap_shared {
    volatile uint32_t active;
    volatile uint32_t reader;
    struct wfm2_wire_frame slots[3];
    uint32_t next_evict;
    uint32_t palette_ready;
    uint8_t last_sent_orient_plus1; /* 0 = unsent, 1..3 = sent orient + 1 */
    uint8_t orient_mismatch_cnt;
    uint8_t last_sent_enable_plus1; /* 0 = unsent (CP default computes), 1 = OFF sent, 2 = ON sent */
    uint8_t enable_resync_cnt;      /* OFF: WFM3 tails seen; ON: invalid snapshots seen */
    struct stella_ccolor palette[WFM2_COLOR_COUNT];
    struct wfm2_ap_widget_cache widgets[WFM2_WIDGET_SLOTS];
};

_Static_assert(__builtin_offsetof(struct wfm2_ap_shared, slots) == 8u, "AP triple-slot offset contract");
_Static_assert(__builtin_offsetof(struct wfm2_ap_shared, palette) == 2264u, "AP palette offset unchanged (no BSS growth)");

/* Enable-gate self-heal thresholds (lost IPC, CP-only reset after STR, AP restart):
 *   - OFF: CP still packing WFM3 tails after N notifies -> resend OFF.
 *   - ON:  N consecutive invalid snapshots in LiveView -> resend ON (CP may hold a stale OFF). */
#define WFM2_ENABLE_RESYNC_BUSY    16u
#define WFM2_ENABLE_RESYNC_INVALID 30u

__attribute__((section(".bss.wfm2_ap_state")))
struct wfm2_ap_shared g_wfm2_ap_state;

struct wfm2_layout_file {
    uint32_t magic;
    uint8_t pos;
    uint8_t size;
    uint8_t check; /* (pos ^ size ^ smooth ^ 0xa5) */
    uint8_t smooth; /* 0 in files written before Waveform Smoothing existed */
};

struct wfm2_layout_state {
    uint8_t loaded;
    uint8_t pos;         /* WFM2_POS_* */
    uint8_t size;        /* WFM2_SIZE_* */
    uint8_t smooth;      /* Waveform Smoothing: 0 = Off, 1 = On */
};

__attribute__((section(".bss.wfm2_layout")))
struct wfm2_layout_state g_wfm2_layout;

static const char k_wfm2_layout_dir[]  = "/setting";
static const char k_wfm2_layout_path[] = "/setting/wfm2_layout.dat";
static const char k_wfm2_layout_tmp[]  = "/setting/wfm2_layout.tmp";

struct wfm2_plot_geom {
    int32_t box_x0;
    int32_t box_y0;
    int32_t box_w;
    int32_t box_h;
    int32_t plot_x0;
    int32_t plot_w;
    int32_t plot_y0;
    int32_t plot_h;
    int32_t clip_bar_y;
    int32_t crush_bar_y;
    uint8_t scale2; /* Display scale in halves (2 = 1x) applied to every LiveView metric */
    uint8_t valid;
};

struct wfm2_rle_span {
    uint16_t x0;
    uint16_t x1;
    uint8_t b_start;
    uint8_t b_end;
    uint8_t cidx;
    uint8_t pad;
};

static inline uint16_t wfm2_rd16_le(const uint8_t *p) {
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8u));
}

static inline void wfm2_wr32_le(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8u);
    p[2] = (uint8_t)(v >> 16u);
    p[3] = (uint8_t)(v >> 24u);
}

static inline uint32_t wfm2_is_enabled(void) {
    return __atomic_load_n(&wfm2_native_081b_val, __ATOMIC_RELAXED) == 0u;
}

static void wfm2_layout_load(void) {
    if (g_wfm2_layout.loaded != 0u) {
        return;
    }
    g_wfm2_layout.loaded = 1u;
    g_wfm2_layout.pos = (uint8_t)WFM2_POS_BOTTOM_RIGHT;
    g_wfm2_layout.size = (uint8_t)WFM2_SIZE_SMALL;
    g_wfm2_layout.smooth = 0u;
    struct wfm2_layout_file f;
    if (s1c_read_vfs_exact(k_wfm2_layout_path, &f, sizeof(f))
        && f.magic == WFM2_LAYOUT_MAGIC
        && f.pos < WFM2_POS_COUNT
        && f.size < WFM2_SIZE_COUNT
        && f.smooth <= 1u
        && f.check == (uint8_t)(f.pos ^ f.size ^ f.smooth ^ 0xa5u)) {
        g_wfm2_layout.pos = f.pos;
        g_wfm2_layout.size = f.size;
        g_wfm2_layout.smooth = f.smooth;
    }
}

/* Applies Waveform Position / Size / Smoothing and persists them when they change. */
static void wfm2_layout_store(uint32_t pos, uint32_t size, uint32_t smooth) {
    if (pos >= WFM2_POS_COUNT || size >= WFM2_SIZE_COUNT || smooth > 1u
        || (pos == g_wfm2_layout.pos && size == g_wfm2_layout.size
            && smooth == g_wfm2_layout.smooth)) {
        return;
    }
    g_wfm2_layout.pos = (uint8_t)pos;
    g_wfm2_layout.size = (uint8_t)size;
    g_wfm2_layout.smooth = (uint8_t)smooth;
    struct wfm2_layout_file f;
    f.magic = WFM2_LAYOUT_MAGIC;
    f.pos = (uint8_t)pos;
    f.size = (uint8_t)size;
    f.check = (uint8_t)(pos ^ size ^ smooth ^ 0xa5u);
    f.smooth = (uint8_t)smooth;
    (void)s1c_write_atomic_vfs(k_wfm2_layout_tmp, k_wfm2_layout_path, k_wfm2_layout_dir,
                               &f, sizeof(f), 0600L);
}

/* Resolves the LiveView layout for geom_idx 0..1: box placement inside the container and
 * scale in halves. Bottom Right keeps the stock anchor (including the centered layout). */
static void wfm2_lv_layout(uint32_t geom_idx, int32_t orig_x, uint8_t *place, uint8_t *scale2) {
    if (geom_idx > 1u) {
        *place = 0u;
        *scale2 = 2u;
        return;
    }
    wfm2_layout_load();
    uint32_t pos = g_wfm2_layout.pos;
    if (pos == WFM2_POS_BOTTOM_RIGHT) {
        *place = (orig_x < 240) ? (uint8_t)WFM2_PLACE_CENTERED : 0u;
    } else {
        *place = (uint8_t)((((pos & WFM2_POS_LEFT_BIT) != 0u) ? WFM2_PLACE_LEFT : 0u)
                         | (((pos & WFM2_POS_TOP_BIT) != 0u) ? WFM2_PLACE_TOP : 0u));
    }
    *scale2 = (uint8_t)(2u + g_wfm2_layout.size);
}

static inline int32_t wfm2_scale_len(int32_t v, uint8_t scale2) {
    return (v * (int32_t)scale2) / 2;
}

static inline uint32_t wfm2_wire_valid(const struct wfm2_wire_frame *wf) {
    return wf->magic == WFM2_MAGIC
        && wf->cols == WFM2_COLS
        && wf->bins == WFM2_BINS
        && (wf->flags & WFM2_FLAG_VALID) != 0u
        && wf->col_start < wf->col_end
        && wf->col_end <= WFM2_COLS
        && wf->active_rows >= 1u
        && wf->active_rows <= WFM2_MAX_ROWS
        && wf->aspect_id < WFM2_ASPECT_COUNT
        && wf->orient < WFM2_ORIENT_COUNT;
}

static inline uint8_t wfm2_current_screen_orient(void) {
    uint32_t dir = __atomic_load_n(&wfm2_native_direction_val, __ATOMIC_RELAXED);
    if (dir == 0u || dir > 2u) {
        return (uint8_t)WFM2_ORIENT_LANDSCAPE;
    }
    uint32_t map = __atomic_load_n(&wfm2_native_mapping_val, __ATOMIC_RELAXED);
    return ((dir == 1u) != (map == 4u))
        ? (uint8_t)WFM2_ORIENT_PORTRAIT_CW90
        : (uint8_t)WFM2_ORIENT_PORTRAIT_CCW90;
}

static void wfm2_send_ctl_to_cp(uint8_t ver, uint8_t value, uint8_t chk, uint32_t token) {
    uint8_t *msg = NULL;
    if (ap_plt_osal_alloc(WFM2_IPC_CP_QUEUE, (void **)&msg, WFM2_IPC_ORIENT_LEN, 0u) != 0 || msg == NULL) {
        return;
    }
    ap_plt_osal_set_src(msg, WFM2_IPC_AP_SRC);
    msg[0] = (uint8_t)WFM2_IPC_ORIENT_TAG;
    msg[1] = ver;
    msg[2] = value;
    msg[3] = chk;
    wfm2_wr32_le(msg + 4u, WFM2_IPC_ORIENT_MAGIC);
    wfm2_wr32_le(msg + 8u, token);
    if (ap_plt_osal_send(WFM2_IPC_CP_QUEUE, msg) != 0) {
        (void)ap_plt_osal_free(WFM2_IPC_CP_QUEUE, msg);
    }
}

static void wfm2_send_orient_to_cp(uint8_t orient) {
    wfm2_send_ctl_to_cp((uint8_t)WFM2_IPC_ORIENT_VER, orient,
                        (uint8_t)(orient ^ WFM2_IPC_ORIENT_XOR),
                        WFM2_IPC_ORIENT_MAGIC ^ (uint32_t)orient);
}

/* v6.71: gate CP 48x30 OPD waveform computation on 波形图显示 (apid 0x081b).
 * CP boot default (gate unknown) already computes, so an initial ON needs no packet. */
static void wfm2_sync_enable_if_needed(uint8_t on, uint32_t force) {
    uint8_t tag = (uint8_t)(on + 1u);
    uint8_t prev = g_wfm2_ap_state.last_sent_enable_plus1;
    if (force == 0u && prev == 0u && on != 0u) {
        g_wfm2_ap_state.last_sent_enable_plus1 = tag;
        return;
    }
    if (force != 0u || prev != tag) {
        wfm2_send_ctl_to_cp((uint8_t)WFM2_IPC_ENABLE_VER, on,
                            (uint8_t)(on ^ WFM2_IPC_ENABLE_XOR),
                            WFM2_IPC_ORIENT_MAGIC ^ WFM2_IPC_ENABLE_SALT ^ (uint32_t)on);
        g_wfm2_ap_state.last_sent_enable_plus1 = tag;
        g_wfm2_ap_state.enable_resync_cnt = 0u;
    }
}

static inline void wfm2_bump_enable_resync(void) {
    uint8_t cnt = g_wfm2_ap_state.enable_resync_cnt;
    if (cnt != 0xffu) {
        g_wfm2_ap_state.enable_resync_cnt = (uint8_t)(cnt + 1u);
    }
}

static void wfm2_sync_orient_if_needed(uint8_t orient, uint32_t force) {
    uint8_t tag = (uint8_t)(orient + 1u);
    uint8_t prev = g_wfm2_ap_state.last_sent_orient_plus1;
    if (force == 0u && prev == 0u && orient == WFM2_ORIENT_LANDSCAPE) {
        g_wfm2_ap_state.last_sent_orient_plus1 = tag;
        return;
    }
    if (force != 0u || prev != tag) {
        wfm2_send_orient_to_cp(orient);
        g_wfm2_ap_state.last_sent_orient_plus1 = tag;
    }
}

static inline uint32_t wfm2_mask_bit(const uint8_t mask[WFM2_MASK_BYTES], uint32_t c) {
    return ((uint32_t)mask[c >> 3u] >> (c & 7u)) & 1u;
}

void *wfm2_ap_on_notify(void *dst, const uint8_t *src_hist, size_t len) {
    void *ret = ap_plt_memcpy(dst, src_hist, len);
    const uint8_t *pkt = src_hist - 0x0au;
    uint16_t pkt_len = wfm2_rd16_le(pkt + 4u);
    uint16_t mode = wfm2_rd16_le(pkt + 8u);
    if (!wfm2_is_enabled()) {
        if (__atomic_load_n(&g_wfm2_ap_state.active, __ATOMIC_RELAXED) != 0u) {
            __atomic_store_n(&g_wfm2_ap_state.active, 0u, __ATOMIC_SEQ_CST);
        }
        /* CP still packing WFM3 while OFF -> gate packet lost / CP reset: count for resync. */
        if (pkt_len == 0x040au && mode == 0u
            && wfm2_rd16_le(pkt + 0x10au) == (uint16_t)WFM2_MAGIC
            && wfm2_rd16_le(pkt + 0x10cu) == (uint16_t)(WFM2_MAGIC >> 16u)) {
            wfm2_bump_enable_resync();
        }
        return ret;
    }

    if (pkt_len == 0x040au && mode == 0u) {
        const struct wfm2_wire_frame *wf = (const struct wfm2_wire_frame *)(pkt + 0x10au);
        if (wfm2_wire_valid(wf)) {
            uint32_t cur = __atomic_load_n(&g_wfm2_ap_state.active, __ATOMIC_SEQ_CST);
            uint32_t reader = __atomic_load_n(&g_wfm2_ap_state.reader, __ATOMIC_SEQ_CST);
            uint32_t next_slot = 0u;
            while (next_slot == (cur & 3u) || next_slot == reader) {
                ++next_slot;
            }
            ap_plt_memcpy(&g_wfm2_ap_state.slots[next_slot], wf, sizeof(*wf));
            uint32_t next_active = WFM2_AP_READY_BIT | ((uint32_t)wf->aspect_id << 4u) | next_slot;
            __atomic_store_n(&g_wfm2_ap_state.active, next_active, __ATOMIC_SEQ_CST);
        } else {
            __atomic_store_n(&g_wfm2_ap_state.active, 0u, __ATOMIC_SEQ_CST);
        }
    }
    return ret;
}

enum wfm2_snapshot_status {
    WFM2_SNAP_INVALID = 0u,
    WFM2_SNAP_UNCHANGED = 1u,
    WFM2_SNAP_NEW = 2u,
    WFM2_SNAP_CONTENDED = 3u,
};

static enum wfm2_snapshot_status fetch_snapshot(struct wfm2_wire_frame *out,
                                                uint32_t has_drawn,
                                                uint16_t drawn_seq,
                                                uint8_t drawn_flags,
                                                uint8_t drawn_aspect,
                                                uint8_t drawn_orient) {
    uint32_t last_active = 0u;
    for (uint32_t attempt = 0u; attempt < 2u; ++attempt) {
        uint32_t active = __atomic_load_n(&g_wfm2_ap_state.active, __ATOMIC_SEQ_CST);
        if ((active & WFM2_AP_READY_BIT) == 0u) {
            return WFM2_SNAP_INVALID;
        }
        uint32_t slot = active & 3u;
        if (slot >= 3u) {
            return WFM2_SNAP_INVALID;
        }
        __atomic_store_n(&g_wfm2_ap_state.reader, slot, __ATOMIC_SEQ_CST);
        uint32_t current = __atomic_load_n(&g_wfm2_ap_state.active, __ATOMIC_SEQ_CST);
        if (current != active) {
            __atomic_store_n(&g_wfm2_ap_state.reader, 3u, __ATOMIC_SEQ_CST);
            last_active = current;
            continue;
        }
        const struct wfm2_wire_frame *src = &g_wfm2_ap_state.slots[slot];
        if (has_drawn
            && src->seq == drawn_seq
            && src->flags == drawn_flags
            && src->aspect_id == drawn_aspect
            && src->orient == drawn_orient) {
            __atomic_store_n(&g_wfm2_ap_state.reader, 3u, __ATOMIC_SEQ_CST);
            return WFM2_SNAP_UNCHANGED;
        }
        ap_plt_memcpy(out, src, sizeof(*out));
        __atomic_store_n(&g_wfm2_ap_state.reader, 3u, __ATOMIC_SEQ_CST);
        return WFM2_SNAP_NEW;
    }
    if ((last_active & WFM2_AP_READY_BIT) == 0u || (last_active & 3u) >= 3u) {
        return WFM2_SNAP_INVALID;
    }
    return WFM2_SNAP_CONTENDED;
}

static inline uint8_t wfm2_default_aspect(uint32_t geom_idx) {
    return (geom_idx == 1u) ? (uint8_t)WFM2_ASPECT_16_9 : (uint8_t)WFM2_ASPECT_3_2;
}

static uint8_t wfm2_peek_initial_aspect(uint32_t geom_idx) {
    uint32_t active = __atomic_load_n(&g_wfm2_ap_state.active, __ATOMIC_ACQUIRE);
    if ((active & WFM2_AP_READY_BIT) != 0u) {
        uint32_t aspect = (active >> 4u) & 0x0fu;
        if (aspect < WFM2_ASPECT_COUNT) {
            return (uint8_t)aspect;
        }
    }
    return wfm2_default_aspect(geom_idx);
}

static void wfm2_ensure_palette(void) {
    if (g_wfm2_ap_state.palette_ready != 0u) {
        return;
    }
    for (uint32_t i = 1u; i < WFM2_COLOR_COUNT; ++i) {
        uint16_t c4 = k_palette_rgba4444[i];
        uint8_t r = (uint8_t)(((c4 >> 12u) & 0x0fu) * 0x11u);
        uint8_t g = (uint8_t)(((c4 >> 8u) & 0x0fu) * 0x11u);
        uint8_t b = (uint8_t)(((c4 >> 4u) & 0x0fu) * 0x11u);
        uint8_t a = (uint8_t)((c4 & 0x0fu) * 0x11u);
        ap_plt_ccolor_init(&g_wfm2_ap_state.palette[i], r, g, b, a);
    }
    g_wfm2_ap_state.palette_ready = 1u;
}

static void wfm2_decode_col_stream(const uint8_t stream[WFM2_COL_BYTES],
                                   uint8_t active_rows,
                                   uint8_t out_cnt[WFM2_BINS]) {
    for (uint32_t b = 0u; b < WFM2_BINS; ++b) {
        out_cnt[b] = 0u;
    }
    uint32_t b = 0u;
    uint32_t ones = 0u;
    uint32_t total_bits = (uint32_t)active_rows + (WFM2_BINS - 1u);
    for (uint32_t bit = 0u; bit < total_bits; ++bit) {
        if (((stream[bit >> 3u] >> (bit & 7u)) & 1u) != 0u) {
            if (ones < active_rows) {
                out_cnt[b]++;
                ++ones;
            }
        } else {
            if (b + 1u < WFM2_BINS) {
                ++b;
            } else {
                break;
            }
        }
    }
}

static inline uint8_t wfm2_row_to_cidx(uint32_t b_eq, uint8_t cnt, uint32_t is_bridge,
                                       uint32_t active_rows) {
    if (cnt == 0u && is_bridge == 0u) {
        return WFM2_COL_NONE;
    }
    if (b_eq >= 22u && b_eq <= 72u) {
        if (cnt == 0u) {
            return WFM2_COL_MID_0;
        }
        uint32_t pct100 = (uint32_t)cnt * 100u;
        uint32_t tier;
        if (pct100 < 7u * active_rows) {
            tier = 1u;
        } else if (pct100 < 14u * active_rows) {
            tier = 2u;
        } else if (pct100 < 25u * active_rows) {
            tier = 3u;
        } else if (pct100 < 40u * active_rows) {
            tier = 4u;
        } else {
            tier = 5u;
        }
        return (uint8_t)(WFM2_COL_MID_0 + tier);
    }
    uint32_t base;
    if (b_eq <= 2u) {
        base = WFM2_COL_CRUSH_0;
    } else if (b_eq <= 21u) {
        base = WFM2_COL_SHADOW_0;
    } else if (b_eq <= 83u) {
        base = WFM2_COL_WARM_0;
    } else {
        base = WFM2_COL_CLIP_0;
    }
    if (cnt == 0u) {
        return (uint8_t)base;
    }
    uint32_t pct100 = (uint32_t)cnt * 100u;
    uint32_t tier;
    if (pct100 < 12u * active_rows) {
        tier = 1u;
    } else if (pct100 < 30u * active_rows) {
        tier = 2u;
    } else {
        tier = 3u;
    }
    return (uint8_t)(base + tier);
}

static uintptr_t sprite_records_if_ready(const uint8_t *sprite) {
    uintptr_t records = *(const uintptr_t *)(sprite + 0xd0u);
    uint32_t cap_cnt = *(const uint32_t *)(sprite + 0xd8u);
    return (records != 0u && cap_cnt == WFM2_SPRITE_STAMP) ? records : 0u;
}

static struct wfm2_ap_widget_cache *find_widget_slot(uintptr_t widget) {
    for (uint32_t i = 0u; i < WFM2_WIDGET_SLOTS; ++i) {
        if (g_wfm2_ap_state.widgets[i].widget == widget) {
            return &g_wfm2_ap_state.widgets[i];
        }
    }
    return NULL;
}

static struct wfm2_ap_widget_cache *claim_widget_slot(uintptr_t widget) {
    struct wfm2_ap_widget_cache *hit = find_widget_slot(widget);
    if (hit != NULL) {
        return hit;
    }
    for (uint32_t i = 0u; i < WFM2_WIDGET_SLOTS; ++i) {
        if (g_wfm2_ap_state.widgets[i].widget == 0u) {
            return &g_wfm2_ap_state.widgets[i];
        }
    }
    uint32_t idx = g_wfm2_ap_state.next_evict & (WFM2_WIDGET_SLOTS - 1u);
    g_wfm2_ap_state.next_evict = (idx + 1u) & (WFM2_WIDGET_SLOTS - 1u);
    return &g_wfm2_ap_state.widgets[idx];
}

/* Display container size: the 217x101 LiveView container at the chosen scale, else the stock size. */
static void wfm2_liveview_dims(uint32_t geom_idx, int32_t raw_w, int32_t raw_h, uint8_t scale2,
                               int32_t *out_w, int32_t *out_h) {
    if (geom_idx <= 1u) {
        *out_w = wfm2_scale_len(WFM2_LV_CONTAINER_W, scale2);
        *out_h = wfm2_scale_len(WFM2_LV_CONTAINER_H, scale2);
    } else {
        *out_w = raw_w;
        *out_h = raw_h;
    }
}

static void wfm2_compute_plot_geom(uint32_t geom_idx, int32_t size_w, int32_t size_h,
                                   uint8_t aspect_id, uint8_t place, uint8_t scale2,
                                   struct wfm2_plot_geom *g) {
    g->valid = 0u;
    g->scale2 = scale2;
    if (geom_idx <= 1u) {
        if (size_w < 40 || size_h < 24) {
            return;
        }
        uint32_t aid = (aspect_id < WFM2_ASPECT_COUNT) ? aspect_id : WFM2_ASPECT_3_2;
        int32_t plot_w = wfm2_scale_len((int32_t)k_aspect_plot_w[aid], scale2);
        int32_t plot_h = wfm2_scale_len((int32_t)k_aspect_plot_h[aid], scale2);
        int32_t box_w = wfm2_scale_len((int32_t)k_aspect_plot_w[aid] + WFM2_LV_PAD_L + WFM2_LV_PAD_R, scale2);
        int32_t box_h = wfm2_scale_len((int32_t)k_aspect_plot_h[aid] + WFM2_LV_PAD_T + WFM2_LV_PAD_B, scale2);
        if (box_w > size_w || box_h > size_h) {
            return;
        }
        int32_t box_x0 = size_w - box_w;
        if ((place & WFM2_PLACE_LEFT) != 0u) {
            box_x0 = 0;
        } else if ((place & WFM2_PLACE_CENTERED) != 0u) {
            box_x0 = (size_w - box_w) / 2;
        }
        int32_t box_y0 = ((place & WFM2_PLACE_TOP) != 0u) ? 0 : (size_h - box_h);
        g->box_x0 = box_x0;
        g->box_y0 = box_y0;
        g->box_w = box_w;
        g->box_h = box_h;
        g->plot_x0 = box_x0 + wfm2_scale_len(WFM2_LV_PAD_L, scale2);
        g->plot_w = plot_w;
        g->plot_y0 = box_y0 + wfm2_scale_len(WFM2_LV_PAD_T, scale2);
        g->plot_h = plot_h;
        g->clip_bar_y = box_y0 + wfm2_scale_len(3, scale2);
        g->crush_bar_y = box_y0 + box_h - wfm2_scale_len(4, scale2);
        g->valid = 1u;
        return;
    }
    if (size_w < 24 || size_h < 20) {
        return;
    }
    g->box_x0 = 0;
    g->box_y0 = 0;
    g->box_w = size_w;
    g->box_h = size_h;
    g->plot_y0 = 5;
    g->plot_h = size_h - 10;
    if (size_w >= 260) {
        g->plot_x0 = 19;
        g->plot_w = size_w - 22;
    } else {
        g->plot_x0 = 5;
        g->plot_w = size_w - 8;
    }
    g->clip_bar_y = 2;
    g->crush_bar_y = size_h - 3;
    g->valid = (g->plot_w > 0 && g->plot_h > 0) ? 1u : 0u;
}

/* Sets rect *rect_idx and advances it; with sprite == NULL it only counts (wfm2_draw_wave dry run). */
__attribute__((noinline))
static void wfm2_emit_rect(void *sprite, uint16_t *rect_idx, uint16_t limit,
                           int32_t x, int32_t y, int32_t w, int32_t h, uint8_t cidx) {
    if (*rect_idx >= limit || w <= 0 || h <= 0) {
        return;
    }
    if (sprite != NULL) {
        struct ux_vec2 pos;
        ap_plt_vec2_init(&pos, (float)x, (float)y);
        ap_plt_set_rect_pos(sprite, *rect_idx, &pos);
        ap_plt_set_rect_size(sprite, *rect_idx, (float)w, (float)h);
        ap_plt_set_rect_color(sprite, *rect_idx, &g_wfm2_ap_state.palette[cidx]);
    }
    ++(*rect_idx);
}

/* Emits the logical cell (dx, dy, dw, dh) of a glyph anchored at (x, y), scaling both edges so
 * strokes stay seamless at 1.5x. */
static void wfm2_emit_cell(void *sprite, uint16_t *rect_idx, uint16_t limit, uint8_t scale2,
                           int32_t x, int32_t y, int32_t dx, int32_t dy, int32_t dw, int32_t dh,
                           uint8_t cidx) {
    int32_t sx = wfm2_scale_len(dx, scale2);
    int32_t sy = wfm2_scale_len(dy, scale2);
    wfm2_emit_rect(sprite, rect_idx, limit, x + sx, y + sy,
                   wfm2_scale_len(dx + dw, scale2) - sx, wfm2_scale_len(dy + dh, scale2) - sy, cidx);
}

static void wfm2_draw_digit_3x5(void *sprite, uint16_t *rect_idx, uint16_t limit, uint8_t scale2,
                                uint8_t ch, int32_t x, int32_t y, uint8_t cidx) {
    if (ch == '1') {
        wfm2_emit_cell(sprite, rect_idx, limit, scale2, x, y, 0, 0, 1, 5, cidx);
    } else if (ch == '0') {
        wfm2_emit_cell(sprite, rect_idx, limit, scale2, x, y, 0, 0, 3, 1, cidx);
        wfm2_emit_cell(sprite, rect_idx, limit, scale2, x, y, 0, 4, 3, 1, cidx);
        wfm2_emit_cell(sprite, rect_idx, limit, scale2, x, y, 0, 1, 1, 3, cidx);
        wfm2_emit_cell(sprite, rect_idx, limit, scale2, x, y, 2, 1, 1, 3, cidx);
    } else if (ch == '5') {
        wfm2_emit_cell(sprite, rect_idx, limit, scale2, x, y, 0, 0, 3, 1, cidx);
        wfm2_emit_cell(sprite, rect_idx, limit, scale2, x, y, 0, 1, 1, 1, cidx);
        wfm2_emit_cell(sprite, rect_idx, limit, scale2, x, y, 0, 2, 3, 1, cidx);
        wfm2_emit_cell(sprite, rect_idx, limit, scale2, x, y, 2, 3, 1, 1, cidx);
        wfm2_emit_cell(sprite, rect_idx, limit, scale2, x, y, 0, 4, 3, 1, cidx);
    }
}

static void wfm2_draw_ire_labels(void *sprite, uint16_t *rect_idx, uint16_t limit, uint8_t scale2,
                                 int32_t right_x, int32_t y100_c, int32_t y50_c, int32_t y0_c) {
    int32_t d8 = wfm2_scale_len(8, scale2);
    int32_t d6 = wfm2_scale_len(6, scale2);
    int32_t d2 = wfm2_scale_len(2, scale2);
    int32_t y = y100_c - d2;
    wfm2_draw_digit_3x5(sprite, rect_idx, limit, scale2, '1', right_x - d8, y, WFM2_COL_LABEL_100);
    wfm2_draw_digit_3x5(sprite, rect_idx, limit, scale2, '0', right_x - d6, y, WFM2_COL_LABEL_100);
    wfm2_draw_digit_3x5(sprite, rect_idx, limit, scale2, '0', right_x - d2, y, WFM2_COL_LABEL_100);

    y = y50_c - d2;
    wfm2_draw_digit_3x5(sprite, rect_idx, limit, scale2, '5', right_x - d6, y, WFM2_COL_LABEL_50);
    wfm2_draw_digit_3x5(sprite, rect_idx, limit, scale2, '0', right_x - d2, y, WFM2_COL_LABEL_50);

    y = y0_c - d2;
    wfm2_draw_digit_3x5(sprite, rect_idx, limit, scale2, '0', right_x - d2, y, WFM2_COL_LABEL_0);
}

static uint16_t wfm2_configure_static(void *sprite, uint32_t geom_idx,
                                      int32_t size_w, int32_t size_h,
                                      uint8_t aspect_id, uint8_t place, uint8_t scale2) {
    struct wfm2_plot_geom g;
    wfm2_compute_plot_geom(geom_idx, size_w, size_h, aspect_id, place, scale2, &g);
    if (!g.valid) {
        return 0u;
    }

    uint16_t idx = 0u;
    const uint16_t limit = WFM2_TOTAL_RECTS;
    int32_t span = g.plot_h - 1;
    int32_t ire_y[5] = {
        g.plot_y0,
        g.plot_y0 + span - (3 * span + 2) / 4,
        g.plot_y0 + span - (2 * span + 2) / 4,
        g.plot_y0 + span - (1 * span + 2) / 4,
        g.plot_y0 + span,
    };
    static const uint8_t k_guide_cols[5] = {
        WFM2_COL_GUIDE_100,
        WFM2_COL_GUIDE_QTR,
        WFM2_COL_GUIDE_50,
        WFM2_COL_GUIDE_QTR,
        WFM2_COL_GUIDE_0,
    };

    if (geom_idx <= 1u) {
        /* Lengths scale with the box; 1-px lines (frame, sheen, axis, guides, ticks) stay 1 px. */
        int32_t bx = g.box_x0;
        int32_t by = g.box_y0;
        int32_t bw = g.box_w;
        int32_t bh = g.box_h;
        int32_t s1 = wfm2_scale_len(1, scale2);
        int32_t s2 = wfm2_scale_len(2, scale2);
        int32_t s3 = wfm2_scale_len(3, scale2);
        int32_t s5 = wfm2_scale_len(5, scale2);
        int32_t axis_x = bx + wfm2_scale_len(18, scale2);
        wfm2_emit_rect(sprite, &idx, limit, bx + 1, by + 1, bw - 2, bh - 2, WFM2_COL_GLASS_BG);
        wfm2_emit_rect(sprite, &idx, limit, bx, by, bw, 1, WFM2_COL_OUTER_FRAME);
        wfm2_emit_rect(sprite, &idx, limit, bx, by + bh - 1, bw, 1, WFM2_COL_OUTER_FRAME);
        wfm2_emit_rect(sprite, &idx, limit, bx, by + 1, 1, bh - 2, WFM2_COL_OUTER_FRAME);
        wfm2_emit_rect(sprite, &idx, limit, bx + bw - 1, by + 1, 1, bh - 2, WFM2_COL_OUTER_FRAME);
        wfm2_emit_rect(sprite, &idx, limit, bx + 1, by + 1, bw - 2, 1, WFM2_COL_INNER_SHEEN);

        wfm2_emit_rect(sprite, &idx, limit, bx, by, s5, 1, WFM2_COL_CORNER_L);
        wfm2_emit_rect(sprite, &idx, limit, bx, by + 1, 1, s3, WFM2_COL_CORNER_L);
        wfm2_emit_rect(sprite, &idx, limit, bx + bw - s5, by, s5, 1, WFM2_COL_CORNER_L);
        wfm2_emit_rect(sprite, &idx, limit, bx + bw - 1, by + 1, 1, s3, WFM2_COL_CORNER_L);
        wfm2_emit_rect(sprite, &idx, limit, bx, by + bh - 1, s5, 1, WFM2_COL_CORNER_L);
        wfm2_emit_rect(sprite, &idx, limit, bx, by + bh - 1 - s3, 1, s3, WFM2_COL_CORNER_L);
        wfm2_emit_rect(sprite, &idx, limit, bx + bw - s5, by + bh - 1, s5, 1, WFM2_COL_CORNER_L);
        wfm2_emit_rect(sprite, &idx, limit, bx + bw - 1, by + bh - 1 - s3, 1, s3, WFM2_COL_CORNER_L);

        wfm2_emit_rect(sprite, &idx, limit, axis_x, g.plot_y0, 1, g.plot_h, WFM2_COL_AXIS_V);
        for (uint32_t k = 0u; k < 5u; ++k) {
            wfm2_emit_rect(sprite, &idx, limit, g.plot_x0, ire_y[k], g.plot_w, 1, k_guide_cols[k]);
        }
        int32_t rx_tick = bx + bw - wfm2_scale_len(4, scale2);
        for (uint32_t k = 0u; k < 5u; ++k) {
            if ((k & 1u) == 0u) {
                wfm2_emit_rect(sprite, &idx, limit, axis_x - s3, ire_y[k], s3, 1, WFM2_COL_TICK_MAJOR);
                wfm2_emit_rect(sprite, &idx, limit, rx_tick, ire_y[k], s1, 1, WFM2_COL_TICK_MINOR);
            } else {
                wfm2_emit_rect(sprite, &idx, limit, axis_x - s2, ire_y[k], s2, 1, WFM2_COL_TICK_MINOR);
                wfm2_emit_rect(sprite, &idx, limit, rx_tick, ire_y[k], s2, 1, WFM2_COL_TICK_MINOR);
            }
        }
        int32_t third_x[2] = { g.plot_x0 + g.plot_w / 3, g.plot_x0 + (g.plot_w * 2) / 3 };
        for (uint32_t t = 0u; t < 2u; ++t) {
            wfm2_emit_rect(sprite, &idx, limit, third_x[t], by + 1, 1, 1, WFM2_COL_THIRD_MARK);
            wfm2_emit_rect(sprite, &idx, limit, third_x[t], by + bh - 2, 1, 1, WFM2_COL_THIRD_MARK);
            wfm2_emit_rect(sprite, &idx, limit, third_x[t], ire_y[2] - s1, 1, 2 * s1 + 1, WFM2_COL_GUIDE_50);
        }
        wfm2_draw_ire_labels(sprite, &idx, limit, scale2, bx + wfm2_scale_len(13, scale2),
                             ire_y[0], ire_y[2], ire_y[4]);
        return idx;
    }

    if (size_w >= 260) {
        wfm2_emit_rect(sprite, &idx, limit, 17, g.plot_y0, 1, g.plot_h, WFM2_COL_AXIS_V);
        wfm2_draw_ire_labels(sprite, &idx, limit, 2u, 12, ire_y[0] + 1, ire_y[2], ire_y[4] - 1);
        for (uint32_t k = 0u; k < 5u; ++k) {
            if ((k & 1u) == 0u) {
                wfm2_emit_rect(sprite, &idx, limit, 14, ire_y[k], 3, 1, WFM2_COL_TICK_MAJOR);
            } else {
                wfm2_emit_rect(sprite, &idx, limit, 15, ire_y[k], 2, 1, WFM2_COL_TICK_MINOR);
            }
        }
    } else {
        for (uint32_t k = 0u; k < 5u; ++k) {
            uint8_t tc = (k == 2u) ? WFM2_COL_TICK_MAJOR : WFM2_COL_TICK_MINOR;
            wfm2_emit_rect(sprite, &idx, limit, 2, ire_y[k], 2, 1, tc);
        }
    }
    for (uint32_t k = 0u; k < 5u; ++k) {
        wfm2_emit_rect(sprite, &idx, limit, g.plot_x0, ire_y[k], g.plot_w, 1, k_guide_cols[k]);
    }
    return idx;
}

static void wfm2_emit_span(void *sprite, uint16_t *rect_idx, uint16_t limit,
                           const struct wfm2_plot_geom *g, uint32_t row_count,
                           const struct wfm2_rle_span *sp) {
    int32_t y_bot = g->plot_y0 + g->plot_h - ((int32_t)sp->b_start * g->plot_h) / (int32_t)row_count;
    int32_t y_top = g->plot_y0 + g->plot_h - ((int32_t)(sp->b_end + 1u) * g->plot_h) / (int32_t)row_count;
    int32_t rh = y_bot - y_top;
    if (rh < 1) {
        rh = 1;
        if (y_top + rh > g->plot_y0 + g->plot_h) {
            y_top = g->plot_y0 + g->plot_h - 1;
        }
    }
    wfm2_emit_rect(sprite, rect_idx, limit,
                   (int32_t)sp->x0, y_top, (int32_t)sp->x1 - (int32_t)sp->x0, rh, sp->cidx);
}

/* Writes a column's samples (one per OPD row) as ascending brightness bins; returns the count. */
__attribute__((noinline))
static uint32_t wfm2_sorted_samples(const uint8_t cnt[WFM2_BINS], uint8_t out[WFM2_MAX_ROWS]) {
    uint32_t n = 0u;
    for (uint32_t b = 0u; b < WFM2_BINS; ++b) {
        for (uint32_t k = 0u; k < cnt[b] && n < WFM2_MAX_ROWS; ++k) {
            out[n++] = (uint8_t)b;
        }
    }
    return n;
}

/* Bin counts of slice j (of `slices`) of column c. A slice centred on the column is the column
 * itself. Off-centre slices move each sample toward the neighbouring column's sample of the same
 * rank, in proportion to the slice's distance from the column centre (under half a column), so
 * the trace slides between columns instead of stepping. */
__attribute__((noinline))
static const uint8_t *wfm2_slice_counts(const struct wfm2_wire_frame *wf, uint32_t c, uint32_t j,
                                        uint32_t slices, const uint8_t col_cnt[WFM2_BINS],
                                        uint8_t out[WFM2_BINS]) {
    uint32_t centre2 = 2u * j + 1u; /* Slice centre in 1 / (2 * slices) column units */
    uint32_t t = (centre2 > slices) ? centre2 - slices : slices - centre2;
    uint32_t nb = (centre2 > slices) ? c + 1u : c - 1u; /* c - 1 wraps past col_end at c == 0 */
    if (t == 0u || nb < wf->col_start || nb >= wf->col_end) {
        return col_cnt;
    }
    uint8_t nb_cnt[WFM2_BINS];
    wfm2_decode_col_stream(wf->col_stream[nb], wf->active_rows, nb_cnt);
    uint8_t own[WFM2_MAX_ROWS];
    uint8_t other[WFM2_MAX_ROWS];
    uint32_t n = wfm2_sorted_samples(col_cnt, own);
    if (wfm2_sorted_samples(nb_cnt, other) != n) {
        return col_cnt;
    }
    uint32_t den = 2u * slices;
#pragma clang loop vectorize(disable)
    for (uint32_t b = 0u; b < WFM2_BINS; ++b) {
        out[b] = 0u;
    }
    for (uint32_t i = 0u; i < n; ++i) {
        uint32_t v = ((uint32_t)own[i] * (den - t) + (uint32_t)other[i] * t + slices) / den;
        out[v]++;
    }
    return out;
}

/* Draws the waveform layer from rect index `rect_idx` and returns the next free index. Each
 * column is drawn as `slices` sub-columns (1 = unsmoothed). With sprite == NULL nothing is drawn
 * and the return value counts the rects the frame needs. */
static uint16_t wfm2_draw_wave(void *sprite, uint16_t rect_idx, uint16_t limit,
                               const struct wfm2_plot_geom *g, const struct wfm2_wire_frame *wf,
                               uint32_t slices) {
    uint32_t row_count = (g->plot_h <= (int32_t)WFM2_BINS) ? (uint32_t)g->plot_h : WFM2_BINS;
    uint32_t active_rows = wf->active_rows;

    struct wfm2_rle_span active_buf[2][WFM2_BINS];
    struct wfm2_rle_span cur_spans[WFM2_BINS];
    uint32_t buf_idx = 0u;
    uint32_t prev_cnt = 0u;

    for (uint32_t c = wf->col_start; c < wf->col_end; ++c) {
        int32_t cx0 = g->plot_x0 + ((int32_t)c * g->plot_w) / (int32_t)WFM2_COLS;
        int32_t cx1 = g->plot_x0 + ((int32_t)(c + 1u) * g->plot_w) / (int32_t)WFM2_COLS;
        uint8_t col_cnt[WFM2_BINS];
        wfm2_decode_col_stream(wf->col_stream[c], wf->active_rows, col_cnt);
        for (uint32_t j = 0u; j < slices; ++j) {
            uint16_t x0 = (uint16_t)(cx0 + ((int32_t)j * (cx1 - cx0)) / (int32_t)slices);
            uint16_t x1 = (uint16_t)(cx0 + ((int32_t)(j + 1u) * (cx1 - cx0)) / (int32_t)slices);
            if (x1 <= x0) {
                continue;
            }
            uint8_t blend_cnt[WFM2_BINS];
            const uint8_t *raw_cnt = wfm2_slice_counts(wf, c, j, slices, col_cnt, blend_cnt);

            const uint8_t *row_cnt = raw_cnt;
            uint8_t remap_cnt[WFM2_BINS];
            if (row_count != WFM2_BINS) {
                for (uint32_t r = 0u; r < row_count; ++r) {
                    remap_cnt[r] = 0u;
                }
                for (uint32_t b = 0u; b < WFM2_BINS; ++b) {
                    if (raw_cnt[b] != 0u) {
                        uint32_t dst_r = (b * (row_count - 1u) + ((WFM2_BINS - 1u) >> 1u))
                            / (WFM2_BINS - 1u);
                        remap_cnt[dst_r] = (uint8_t)(remap_cnt[dst_r] + raw_cnt[b]);
                    }
                }
                row_cnt = remap_cnt;
            }

            uint8_t cidxs[WFM2_BINS];
            for (uint32_t r = 0u; r < row_count; ++r) {
                uint8_t cnt = row_cnt[r];
                uint32_t is_bridge = (cnt == 0u && r > 0u && r + 1u < row_count
                                      && row_cnt[r - 1u] != 0u && row_cnt[r + 1u] != 0u) ? 1u : 0u;
                uint32_t b_eq = (row_count == WFM2_BINS)
                    ? r
                    : ((r * (WFM2_BINS - 1u) + ((row_count - 1u) >> 1u)) / (row_count - 1u));
                cidxs[r] = wfm2_row_to_cidx(b_eq, cnt, is_bridge, active_rows);
            }

            uint32_t cur_cnt = 0u;
            uint32_t r = 0u;
            while (r < row_count) {
                uint8_t cidx = cidxs[r];
                if (cidx == WFM2_COL_NONE) {
                    ++r;
                    continue;
                }
                uint32_t r_end = r;
                while (r_end + 1u < row_count && cidxs[r_end + 1u] == cidx) {
                    ++r_end;
                }
                cur_spans[cur_cnt].x0 = x0;
                cur_spans[cur_cnt].x1 = x1;
                cur_spans[cur_cnt].b_start = (uint8_t)r;
                cur_spans[cur_cnt].b_end = (uint8_t)r_end;
                cur_spans[cur_cnt].cidx = cidx;
                cur_spans[cur_cnt].pad = 0u;
                ++cur_cnt;
                r = r_end + 1u;
            }

            struct wfm2_rle_span *prev = active_buf[buf_idx];
            struct wfm2_rle_span *next = active_buf[buf_idx ^ 1u];
            uint32_t next_cnt = 0u;
            uint32_t pi = 0u;
            uint32_t qi = 0u;

            while (pi < prev_cnt && qi < cur_cnt) {
                if (prev[pi].b_start == cur_spans[qi].b_start) {
                    if (prev[pi].b_end == cur_spans[qi].b_end
                        && prev[pi].cidx == cur_spans[qi].cidx
                        && prev[pi].x1 == x0) {
                        next[next_cnt] = prev[pi];
                        next[next_cnt].x1 = x1;
                        ++next_cnt;
                    } else {
                        wfm2_emit_span(sprite, &rect_idx, limit, g, row_count, &prev[pi]);
                        next[next_cnt++] = cur_spans[qi];
                    }
                    ++pi;
                    ++qi;
                } else if (prev[pi].b_start < cur_spans[qi].b_start) {
                    wfm2_emit_span(sprite, &rect_idx, limit, g, row_count, &prev[pi]);
                    ++pi;
                } else {
                    next[next_cnt++] = cur_spans[qi];
                    ++qi;
                }
            }
            while (pi < prev_cnt) {
                wfm2_emit_span(sprite, &rect_idx, limit, g, row_count, &prev[pi]);
                ++pi;
            }
            while (qi < cur_cnt) {
                next[next_cnt++] = cur_spans[qi];
                ++qi;
            }

            buf_idx ^= 1u;
            prev_cnt = next_cnt;
        }
    }

    struct wfm2_rle_span *tail = active_buf[buf_idx];
    for (uint32_t pi = 0u; pi < prev_cnt; ++pi) {
        wfm2_emit_span(sprite, &rect_idx, limit, g, row_count, &tail[pi]);
    }

    return rect_idx;
}

static uint16_t wfm2_count_alert_runs(const struct wfm2_wire_frame *wf) {
    uint16_t runs = 0u;
    for (uint32_t is_crush = 0u; is_crush < 2u; ++is_crush) {
        const uint8_t *mask = (is_crush == 0u) ? wf->clip_mask : wf->crush_mask;
        uint32_t c = wf->col_start;
        while (c < wf->col_end) {
            if (wfm2_mask_bit(mask, c) == 0u) {
                ++c;
                continue;
            }
            ++runs;
            do {
                ++c;
            } while (c < wf->col_end && wfm2_mask_bit(mask, c) != 0u);
        }
    }
    return runs;
}

static uint32_t wfm2_restore_stock_if_needed(uint8_t *this_data) {
    uint8_t *sprite = this_data + 0x218u;
    uint32_t cap_cnt = *(const uint32_t *)(sprite + 0xd8u);
    struct wfm2_ap_widget_cache *entry = find_widget_slot((uintptr_t)this_data);
    if ((cap_cnt == 0u || cap_cnt == WFM2_STOCK_SPRITE_STAMP) && entry == NULL) {
        return 0u;
    }

    uint8_t *vh = this_data - 0x670u;
    uint8_t *vh_icon = this_data - 0x360u;
    uint32_t geom_idx = *(const uint32_t *)(vh + 0x208u);
    int32_t raw_w = *(const int32_t *)(this_data + 0x1f8u);
    int32_t raw_h = *(const int32_t *)(this_data + 0x1fcu);
    int32_t orig_x = *(const int32_t *)(vh + 0x1f0u);
    int32_t orig_y = *(const int32_t *)(vh + 0x1f4u);

    uintptr_t vh_vtable = *(const uintptr_t *)vh;
    struct ux_vec2 vh_pos;
    ap_plt_vec2_init(&vh_pos, (float)orig_x, (float)orig_y);
    void (*vh_set_pos)(void *, const struct ux_vec2 *) =
        (void (*)(void *, const struct ux_vec2 *))(*(const uintptr_t *)(vh_vtable + 0x40u));
    vh_set_pos(vh, &vh_pos);

    void (*vh_set_size)(void *, float, float) =
        (void (*)(void *, float, float))(*(const uintptr_t *)(vh_vtable + 0x58u));
    vh_set_size(vh, (float)raw_w, (float)raw_h);

    if (geom_idx <= 1u
        && *(const uint8_t *)(vh_icon + 0x204u) != 0u
        && *(const int32_t *)(vh_icon + 0x214u) != -1) {
        uintptr_t icon_vtable = *(const uintptr_t *)vh_icon;
        void (*icon_set_mode)(void *, uint32_t) =
            (void (*)(void *, uint32_t))(*(const uintptr_t *)(icon_vtable + 0x30u));
        icon_set_mode(vh_icon, 2u);
    }

    if (entry != NULL) {
        entry->widget = 0u;
        entry->records = 0u;
        entry->static_end = 0u;
        entry->prev_rect_end = 0u;
        entry->draw_state = 0u;
        entry->aspect_id = 0u;
        entry->place = 0u;
        entry->scale2 = 0u;
        entry->smooth = 0u;
    }

    wfm2_native_setup_trampoline(this_data);
    return 1u;
}

static void wfm2_ap_setup_liveview(uint8_t *this_data) {
    wfm2_ensure_palette();
    wfm2_sync_orient_if_needed(wfm2_current_screen_orient(), 0u);

    uint8_t *vh = this_data - 0x670u;
    uint8_t *vh_icon = this_data - 0x360u;
    uint32_t geom_idx = *(const uint32_t *)(vh + 0x208u);
    int32_t raw_w = *(const int32_t *)(this_data + 0x1f8u);
    int32_t raw_h = *(const int32_t *)(this_data + 0x1fcu);
    int32_t orig_x = *(const int32_t *)(vh + 0x1f0u);
    int32_t orig_y = *(const int32_t *)(vh + 0x1f4u);
    uint8_t place = 0u;
    uint8_t scale2 = 2u;
    wfm2_lv_layout(geom_idx, orig_x, &place, &scale2);
    int32_t disp_w = 0;
    int32_t disp_h = 0;
    wfm2_liveview_dims(geom_idx, raw_w, raw_h, scale2, &disp_w, &disp_h);

    uint8_t *sprite = this_data + 0x218u;
    uintptr_t records = sprite_records_if_ready(sprite);
    struct wfm2_ap_widget_cache *entry = find_widget_slot((uintptr_t)this_data);
    uint32_t need_static_rects = 1u;
    uint16_t clear_tail_end = 0u;

    if (records == 0u) {
        ap_plt_init_sprite(this_data, sprite, WFM2_TOTAL_RECTS);
        for (uint16_t i = 0u; i < WFM2_TOTAL_RECTS; ++i) {
            ap_plt_set_rect_size(sprite, i, 0.0f, 0.0f);
        }
        records = sprite_records_if_ready(sprite);
        if (records != 0u) {
            entry = claim_widget_slot((uintptr_t)this_data);
            entry->widget = (uintptr_t)this_data;
            entry->records = records;
            entry->static_end = 0u;
            entry->prev_rect_end = 0u;
            entry->draw_state = 0u;
            entry->aspect_id = 0u;
            entry->place = 0u;
            entry->scale2 = 0u;
            entry->smooth = 0u;
        } else if (entry != NULL) {
            entry->widget = 0u;
            entry->records = 0u;
            entry->draw_state = 0u;
            entry->aspect_id = 0u;
            entry->place = 0u;
            entry->scale2 = 0u;
            entry->smooth = 0u;
            entry = NULL;
        }
    } else if (entry != NULL && entry->records == records) {
        if (entry->geom_idx == geom_idx && entry->raw_w == raw_w
            && entry->raw_h == raw_h && entry->place == place && entry->scale2 == scale2) {
            need_static_rects = 0u;
        } else {
            clear_tail_end = (entry->prev_rect_end >= entry->static_end)
                ? entry->prev_rect_end : WFM2_TOTAL_RECTS;
            entry->draw_state = 0u;
        }
    } else {
        entry = claim_widget_slot((uintptr_t)this_data);
        entry->widget = (uintptr_t)this_data;
        entry->records = records;
        entry->static_end = 0u;
        entry->prev_rect_end = WFM2_TOTAL_RECTS;
        entry->draw_state = 0u;
        entry->aspect_id = 0u;
        entry->place = 0u;
        entry->scale2 = 0u;
        entry->smooth = 0u;
        clear_tail_end = WFM2_TOTAL_RECTS;
    }

    if (need_static_rects != 0u && records != 0u) {
        uint8_t init_aspect = (geom_idx <= 1u) ? wfm2_peek_initial_aspect(geom_idx) : 0u;
        uint16_t static_end = wfm2_configure_static(sprite, geom_idx, disp_w, disp_h,
                                                    init_aspect, place, scale2);
        for (uint16_t r = static_end; r < clear_tail_end; ++r) {
            ap_plt_set_rect_size(sprite, r, 0.0f, 0.0f);
        }
        if (entry != NULL) {
            entry->geom_idx = geom_idx;
            entry->raw_w = raw_w;
            entry->raw_h = raw_h;
            entry->static_end = static_end;
            entry->prev_rect_end = static_end;
            entry->draw_state = 0u;
            entry->aspect_id = init_aspect;
            entry->place = place;
            entry->scale2 = scale2;
        }
    }

    int32_t vh_x = orig_x;
    int32_t vh_y = orig_y;
    if (geom_idx <= 1u) {
        if (g_wfm2_layout.pos == WFM2_POS_BOTTOM_RIGHT) {
            int32_t dw = disp_w - raw_w;
            int32_t dh = disp_h - raw_h;
            vh_x = (vh_x >= 240) ? (vh_x - dw) : (vh_x - dw / 2);
            vh_y -= dh;
        } else {
            /* Mirror the stock right/bottom margins onto the chosen corner. */
            int32_t right = orig_x + raw_w;
            int32_t bottom = orig_y + raw_h;
            int32_t margin_x = (orig_x < 240 || right > WFM2_SCREEN_W)
                ? WFM2_CORNER_MARGIN : (WFM2_SCREEN_W - right);
            int32_t margin_y = (bottom > WFM2_SCREEN_H) ? 0 : (WFM2_SCREEN_H - bottom);
            vh_x = ((place & WFM2_PLACE_LEFT) != 0u) ? margin_x : (WFM2_SCREEN_W - margin_x - disp_w);
            vh_y = ((place & WFM2_PLACE_TOP) != 0u) ? margin_y : (bottom - disp_h);
            if (vh_x > WFM2_SCREEN_W - disp_w) {
                vh_x = WFM2_SCREEN_W - disp_w;
            }
            if (vh_y > WFM2_SCREEN_H - disp_h) {
                vh_y = WFM2_SCREEN_H - disp_h;
            }
        }
        if (vh_x < 0) {
            vh_x = 0;
        }
        if (vh_y < 0) {
            vh_y = 0;
        }

        uintptr_t icon_vtable = *(const uintptr_t *)vh_icon;
        void (*icon_set_mode)(void *, uint32_t) =
            (void (*)(void *, uint32_t))(*(const uintptr_t *)(icon_vtable + 0x30u));
        icon_set_mode(vh_icon, 3u);
    }

    uintptr_t vh_vtable = *(const uintptr_t *)vh;
    struct ux_vec2 vh_pos;
    ap_plt_vec2_init(&vh_pos, (float)vh_x, (float)vh_y);
    void (*vh_set_pos)(void *, const struct ux_vec2 *) =
        (void (*)(void *, const struct ux_vec2 *))(*(const uintptr_t *)(vh_vtable + 0x40u));
    vh_set_pos(vh, &vh_pos);

    void (*vh_set_size)(void *, float, float) =
        (void (*)(void *, float, float))(*(const uintptr_t *)(vh_vtable + 0x58u));
    vh_set_size(vh, (float)disp_w, (float)disp_h);

    uintptr_t vtable = *(const uintptr_t *)this_data;
    int32_t pos_x = *(const int32_t *)(this_data + 0x1f0u);
    int32_t pos_y = *(const int32_t *)(this_data + 0x1f4u);
    struct ux_vec2 pos;
    ap_plt_vec2_init(&pos, (float)pos_x, (float)pos_y);
    void (*set_pos_fn)(void *, const struct ux_vec2 *) =
        (void (*)(void *, const struct ux_vec2 *))(*(const uintptr_t *)(vtable + 0x40u));
    set_pos_fn(this_data, &pos);

    void (*set_size_fn)(void *, float, float) =
        (void (*)(void *, float, float))(*(const uintptr_t *)(vtable + 0x58u));
    set_size_fn(this_data, (float)disp_w, (float)disp_h);
}

static void wfm2_ap_update_liveview(uint8_t *this_data) {
    const void *hist_ptr = *(const void * const *)(this_data + 0x210u);
    if (hist_ptr == NULL) {
        return;
    }

    uint8_t *vh = this_data - 0x670u;
    uint32_t geom_idx = *(const uint32_t *)(vh + 0x208u);
    int32_t raw_w = *(const int32_t *)(this_data + 0x1f8u);
    int32_t raw_h = *(const int32_t *)(this_data + 0x1fcu);
    int32_t orig_x = *(const int32_t *)(vh + 0x1f0u);
    uint8_t place = 0u;
    uint8_t scale2 = 2u;
    wfm2_lv_layout(geom_idx, orig_x, &place, &scale2);
    uint8_t smooth = (geom_idx <= 1u) ? g_wfm2_layout.smooth : 0u;

    uint8_t *sprite = this_data + 0x218u;
    uintptr_t records = sprite_records_if_ready(sprite);
    struct wfm2_ap_widget_cache *entry = find_widget_slot((uintptr_t)this_data);
    if (records == 0u || entry == NULL || entry->records != records
        || entry->geom_idx != geom_idx || entry->raw_w != raw_w
        || entry->raw_h != raw_h || entry->place != place || entry->scale2 != scale2) {
        wfm2_ap_setup_liveview(this_data);
        records = sprite_records_if_ready(sprite);
        entry = find_widget_slot((uintptr_t)this_data);
        if (records == 0u || entry == NULL) {
            return;
        }
    }

    int32_t size_w = 0;
    int32_t size_h = 0;
    wfm2_liveview_dims(geom_idx, raw_w, raw_h, scale2, &size_w, &size_h);

    wfm2_ensure_palette();
    uint8_t cur_orient = wfm2_current_screen_orient();
    wfm2_sync_orient_if_needed(cur_orient, 0u);

    if (entry->smooth != smooth) {
        entry->smooth = smooth;
        entry->draw_state = 0u; /* Redraw the current frame with the new Smoothing state */
    }

    struct wfm2_wire_frame wf;
    enum wfm2_snapshot_status snap = fetch_snapshot(&wf,
                                                    entry->draw_state == 2u,
                                                    entry->drawn_seq,
                                                    entry->drawn_flags,
                                                    entry->aspect_id,
                                                    entry->drawn_orient);
    if (snap == WFM2_SNAP_UNCHANGED || snap == WFM2_SNAP_CONTENDED) {
        return;
    }

    uint16_t static_end = entry->static_end;
    if (snap == WFM2_SNAP_INVALID || !wfm2_wire_valid(&wf)) {
        wfm2_bump_enable_resync();
        if (g_wfm2_ap_state.enable_resync_cnt >= WFM2_ENABLE_RESYNC_INVALID) {
            wfm2_sync_enable_if_needed(1u, 1u);
        }
        if (entry->draw_state == 1u) {
            return;
        }
        uint16_t clear_end = entry->prev_rect_end;
        for (uint16_t r = static_end; r < clear_end; ++r) {
            ap_plt_set_rect_size(sprite, r, 0.0f, 0.0f);
        }
        entry->prev_rect_end = static_end;
        entry->draw_state = 1u;
        return;
    }
    g_wfm2_ap_state.enable_resync_cnt = 0u;

    if (wf.orient != cur_orient) {
        if (++g_wfm2_ap_state.orient_mismatch_cnt >= 4u) {
            g_wfm2_ap_state.orient_mismatch_cnt = 0u;
            wfm2_sync_orient_if_needed(cur_orient, 1u);
        }
    } else {
        g_wfm2_ap_state.orient_mismatch_cnt = 0u;
    }

    if (geom_idx <= 1u && wf.aspect_id != entry->aspect_id) {
        static_end = wfm2_configure_static(sprite, geom_idx, size_w, size_h,
                                           wf.aspect_id, place, scale2);
        entry->static_end = static_end;
    }

    struct wfm2_plot_geom g;
    wfm2_compute_plot_geom(geom_idx, size_w, size_h, wf.aspect_id, place, scale2, &g);
    if (!g.valid) {
        return;
    }

    /* Layer 2: O(89)-stack 1-px pixel-exact 2D-RLE phosphor waveform renderer */
    uint16_t alert_runs = wfm2_count_alert_runs(&wf);
    uint16_t wave_limit = (alert_runs < WFM2_TOTAL_RECTS)
        ? (uint16_t)(WFM2_TOTAL_RECTS - alert_runs) : 0u;
    uint32_t slices = 1u;
    if (smooth != 0u) {
        /* Up to one slice per ~2 px of column width, reduced until the frame fits the Sprite. */
        int32_t col_w = g.plot_w / (int32_t)WFM2_COLS;
        slices = (col_w >= 3) ? (uint32_t)((col_w + 1) / 2) : 1u;
        if (slices > WFM2_SMOOTH_MAX_SLICES) {
            slices = WFM2_SMOOTH_MAX_SLICES;
        }
        while (slices > 1u
               && wfm2_draw_wave(NULL, static_end, 0xffffu, &g, &wf, slices) > wave_limit) {
            --slices;
        }
    }
    uint16_t rect_idx = wfm2_draw_wave(sprite, static_end, wave_limit, &g, &wf, slices);

    /* Layer 3: Horizontally-merged 1px top clip (red) and bottom crush (cyan) alerts */
    for (uint32_t is_crush = 0u; is_crush < 2u; ++is_crush) {
        const uint8_t *mask = (is_crush == 0u) ? wf.clip_mask : wf.crush_mask;
        int32_t bar_y = (is_crush == 0u) ? g.clip_bar_y : g.crush_bar_y;
        uint8_t col_id = (is_crush == 0u) ? WFM2_COL_CLIP_BAR : WFM2_COL_CRUSH_BAR;
        uint32_t c = wf.col_start;
        while (c < wf.col_end) {
            if (wfm2_mask_bit(mask, c) == 0u) {
                ++c;
                continue;
            }
            uint32_t c_end = c;
            while (c_end + 1u < wf.col_end && wfm2_mask_bit(mask, c_end + 1u) != 0u) {
                ++c_end;
            }
            int32_t x0 = g.plot_x0 + ((int32_t)c * g.plot_w) / (int32_t)WFM2_COLS;
            int32_t x1 = g.plot_x0 + ((int32_t)(c_end + 1u) * g.plot_w) / (int32_t)WFM2_COLS;
            int32_t bw = x1 - x0;
            wfm2_emit_rect(sprite, &rect_idx, WFM2_TOTAL_RECTS,
                           x0, bar_y, (bw > 0) ? bw : 1, wfm2_scale_len(1, g.scale2), col_id);
            c = c_end + 1u;
        }
    }

    uint16_t clear_end = entry->prev_rect_end;
    for (uint16_t r = rect_idx; r < clear_end; ++r) {
        ap_plt_set_rect_size(sprite, r, 0.0f, 0.0f);
    }
    entry->prev_rect_end = rect_idx;
    entry->drawn_seq = wf.seq;
    entry->drawn_flags = wf.flags;
    entry->aspect_id = wf.aspect_id;
    entry->drawn_orient = wf.orient;
    entry->draw_state = 2u;
}

__attribute__((visibility("hidden")))
void wfm2_ap_setup_dispatch(uint8_t *this_data) {
    if (!wfm2_is_enabled()) {
        wfm2_sync_enable_if_needed(0u,
            g_wfm2_ap_state.enable_resync_cnt >= WFM2_ENABLE_RESYNC_BUSY);
        if (!wfm2_restore_stock_if_needed(this_data)) {
            wfm2_native_setup_trampoline(this_data);
        }
        return;
    }
    wfm2_sync_enable_if_needed(1u, 0u);
    wfm2_ap_setup_liveview(this_data);
}

__attribute__((visibility("hidden")))
void wfm2_ap_update_dispatch(uint8_t *this_data) {
    if (!wfm2_is_enabled()) {
        wfm2_sync_enable_if_needed(0u,
            g_wfm2_ap_state.enable_resync_cnt >= WFM2_ENABLE_RESYNC_BUSY);
        (void)wfm2_restore_stock_if_needed(this_data);
        wfm2_native_update_trampoline(this_data);
        return;
    }
    wfm2_sync_enable_if_needed(1u, 0u);
    wfm2_ap_update_liveview(this_data);
}

/* Setup > Display Option > Waveform Position (MID 0x043f), Waveform Size (MID 0x043d) and
 * Waveform Smoothing (MID 0x0442).
 * The builder points each MenuDB leaf's get/set/commit/disabled at these callbacks and skips
 * Sony's PRM commit for these leaves (wfm2_menu_commit_bypass), so no NV parameter is written. */
__attribute__((visibility("default")))
uint32_t wfm2_menu_pos_get(void) {
    wfm2_layout_load();
    return g_wfm2_layout.pos;
}

__attribute__((visibility("default")))
void wfm2_menu_pos_set(uint32_t raw) {
    wfm2_layout_load();
    wfm2_layout_store(raw, g_wfm2_layout.size, g_wfm2_layout.smooth);
}

__attribute__((visibility("default")))
void wfm2_menu_pos_commit(uint32_t alias) {
    wfm2_menu_pos_set(alias - WFM2_MENU_POS_ALIAS0);
}

__attribute__((visibility("default")))
int wfm2_menu_pos_disabled(void) {
    return 0;
}

__attribute__((visibility("default")))
uint32_t wfm2_menu_size_get(void) {
    wfm2_layout_load();
    return g_wfm2_layout.size;
}

__attribute__((visibility("default")))
void wfm2_menu_size_set(uint32_t raw) {
    wfm2_layout_load();
    wfm2_layout_store(g_wfm2_layout.pos, raw, g_wfm2_layout.smooth);
}

__attribute__((visibility("default")))
void wfm2_menu_size_commit(uint32_t alias) {
    wfm2_menu_size_set(alias - WFM2_MENU_SIZE_ALIAS0);
}

__attribute__((visibility("default")))
int wfm2_menu_size_disabled(void) {
    return 0;
}

/* Waveform Smoothing (MID 0x0442) keeps the stock option order: raw 0 = On, raw 1 = Off. */
__attribute__((visibility("default")))
uint32_t wfm2_menu_smooth_get(void) {
    wfm2_layout_load();
    return (g_wfm2_layout.smooth != 0u) ? 0u : 1u;
}

__attribute__((visibility("default")))
void wfm2_menu_smooth_set(uint32_t raw) {
    wfm2_layout_load();
    if (raw <= 1u) {
        wfm2_layout_store(g_wfm2_layout.pos, g_wfm2_layout.size, (raw == 0u) ? 1u : 0u);
    }
}

__attribute__((visibility("default")))
void wfm2_menu_smooth_commit(uint32_t alias) {
    wfm2_menu_smooth_set(alias - WFM2_MENU_SMOOTH_ALIAS0);
}

__attribute__((visibility("default")))
int wfm2_menu_smooth_disabled(void) {
    return 0;
}
