/* Method 33: Frame Guides (Aspect Marker with several ratios on the live view at once).
 *
 * Sony's marker widget view_marker_display (update 0x018ad7fc) owns 20 view_fill lines: 0..7 center marker, 8..11
 * aspect marker, 12..15 safety zone, 16..19 guideframe. Every update first redraws all four features, each writing its
 * own lines (hidden when the feature is off), and ends with a tail jump to the guideframe draw at 0x018ad868. The
 * builder points that jump at frame_guides_draw_tail, which runs the guideframe draw and then puts each enabled guide
 * on a free pair of lines: the aspect marker lines, which are always ours since Sony's single-choice Aspect Marker is
 * no longer in the menu, then center marker lines when Center Marker is off, safety zone lines when Safety Zone is off
 * and guideframe lines when Guideframe is off. Up to 10 guides fit; guides that find no free pair are skipped from the
 * end of the list. Aspect marker lines no guide takes are hidden, so a ratio still set in Sony's own Aspect Marker
 * setting never shows. Other lines need no clean-up: the next update's stock draws hide them again.
 *
 * A guide is drawn like Sony's aspect marker (0x018acf24): the ratio is corrected for the panel's pixel aspect
 * (display type at +0x228: 0 = 4:3, 2 = 3:2, else 16:9), compared with the frame rect at +0x208 with Sony's 0.01
 * margin, and drawn as two 4-px lines, 2 px either side of the edge, with line style 0. Unlike Sony's marker, the lines
 * run across the whole panel, not only the frame: the frame is centred on the panel, so the panel spans
 * 0..2x + w by 0..2y + h. In 16:9 recording on the 3:2 LCD the frame is a band across the panel's width, so a guide
 * narrower than 16:9 (9:16, 4:5, 1:1, 4:3) would otherwise stop at the band's top and bottom. The arithmetic is exact
 * integer arithmetic instead of Sony's doubles, rounded the same way (half away from zero); where the exact margin is
 * a whole half, Sony's double can land just below it, so a line may sit 1 px from where Sony would put it.
 *
 * Settings: Shooting > Marker Display > Aspect Marker becomes a page of fifteen On / Off items, one per ratio of Sony's
 * Aspect Marker, in its order and with its strings (dormant Time-lapse Record Setting leaves, patch_frame_guides).
 * Each item is one bit of a mask kept in /setting/frame_guides.dat; the builder skips Sony's PRM commit for these
 * leaves (frame_guides_menu_commit_bypass), so no Sony setting is written. A change announces the Aspect Marker setting
 * (id 0x64a) through Sony's setting-changed notifier, as Sony's own marker setters do, so the marker widget redraws.
 *
 * Bindings (build_usb_ssd_ap_uxc.py FRAME_GUIDES_BINDINGS):
 *   frame_guides_stock_guideframe  0x018ad0f8 guideframe draw (this, rect)
 *   frame_guides_set_line          0x018acbb4 line setter (this, line, visible, rect {x, y, w, h}, style)
 *   frame_guides_notify            0x0256c714 setting-changed notifier (setting id)
 */
#include <stdint.h>
#if defined(__has_include) && !__has_include("stage1c_util.h")
#include "../usb-ssd-recording/stage1c_util.h"
#else
#include "stage1c_util.h"
#endif

#define HIDDEN __attribute__((visibility("hidden")))
#define EXPORT __attribute__((visibility("default")))

extern void frame_guides_stock_guideframe(void *widget, const int32_t *rect) HIDDEN;
extern void frame_guides_set_line(void *widget, uint32_t line, uint32_t visible, const int32_t *rect,
                                  uint32_t style) HIDDEN;
extern void frame_guides_notify(uint32_t setting_id) HIDDEN;

#define GUIDE_COUNT 15u
#define ASPECT_MARKER_SETTING 0x64au
#define MARKER_CENTER_ON 0x218u      /* widget words: nonzero while that feature is drawn */
#define MARKER_SAFETY_ON 0x220u
#define MARKER_GUIDEFRAME_ON 0x224u
#define MARKER_DISPLAY_TYPE 0x228u
#define ASPECT_LINE 8u               /* lines 8..11: Sony's aspect marker */
#define LINE_WIDTH 4
#define FILE_MAGIC 0x32444746u      /* "FGD2"; "FGD1" held the first Frame Guides page's eight guides */

/* Same order as the menu items and the mask bits, which is the order of Sony's Aspect Marker rows 1..15. The values
 * are Sony's (aspect marker draw 0x018acf84): 17:9 is 256:135 (1.8963), the others as written. */
static const uint16_t k_ratio[GUIDE_COUNT][2] = {
    {9, 16}, {4, 5}, {1, 1}, {4, 3}, {13, 9}, {14, 9}, {15, 9}, {16, 9},
    {256, 135}, {166, 100}, {185, 100}, {191, 100}, {2, 1}, {235, 100}, {239, 100},
};

struct frame_guides_file {
    uint32_t magic;
    uint32_t mask;
    uint32_t check;  /* ~mask */
};

static uint32_t g_loaded;
static uint32_t g_mask;

static const char k_dir[] = "/setting";
static const char k_path[] = "/setting/frame_guides.dat";
static const char k_tmp[] = "/setting/frame_guides.tmp";

static uint32_t guides_mask(void)
{
    if (!g_loaded) {
        g_loaded = 1u;
        struct frame_guides_file f;
        if (s1c_read_vfs_exact(k_path, &f, sizeof(f)) && f.magic == FILE_MAGIC && f.check == ~f.mask)
            g_mask = f.mask & ((1u << GUIDE_COUNT) - 1u);
    }
    return g_mask;
}

static void guides_set(uint32_t guide, uint32_t raw)
{
    if (raw > 1u)
        return;
    uint32_t old = guides_mask();
    uint32_t mask = raw ? old | 1u << guide : old & ~(1u << guide);
    if (mask == old)
        return;
    g_mask = mask;
    struct frame_guides_file f = {FILE_MAGIC, mask, ~mask};
    (void)s1c_write_atomic_vfs(k_tmp, k_path, k_dir, &f, sizeof(f), 0600L);
    frame_guides_notify(ASPECT_MARKER_SETTING);
}

/* n / d rounded half away from zero, d > 0. */
static int32_t round_div(int64_t n, int64_t d)
{
    return (int32_t)(n >= 0 ? (2 * n + d) / (2 * d) : -((-2 * n + d) / (2 * d)));
}

static uint32_t word_at(const void *widget, uint32_t off)
{
    return *(const volatile uint32_t *)((const uint8_t *)widget + off);
}

/* Two lines for one guide on lines (line, line + 1), placed as Sony's pillarbox 0x018acd24 / letterbox 0x018ace28
 * place them, each running across the whole panel. */
static void draw_guide(void *widget, const int32_t *rect, uint32_t guide, uint32_t line)
{
    int64_t x = rect[0], y = rect[1], w = rect[2], h = rect[3];
    /* Pixel-aspect factor kn / kd = panel aspect / (4/3): 4:3 panel 1, 3:2 panel 9/8, 16:9 panel 4/3. */
    uint32_t type = word_at(widget, MARKER_DISPLAY_TYPE);
    int64_t kn = 4, kd = 3;
    if (type == 0u) {
        kn = 1;
        kd = 1;
    } else if (type == 2u) {
        kn = 9;
        kd = 8;
    }
    int64_t a = (int64_t)k_ratio[guide][0] * kd, b = (int64_t)k_ratio[guide][1] * kn;  /* corrected ratio a / b */
    int32_t first[4], second[4];
    if (100 * (w * b - h * a) > h * b) {  /* w / h - a / b > 0.01: vertical lines */
        int32_t m = round_div(w * b - h * a, 2 * b);
        first[0] = (int32_t)x + m - 2;
        second[0] = (int32_t)(x + w) - m - 2;
        first[1] = second[1] = 0;
        first[2] = second[2] = LINE_WIDTH;
        first[3] = second[3] = (int32_t)(2 * y + h);
    } else {                               /* horizontal lines */
        int32_t m = round_div(h * a - w * b, 2 * a);
        first[0] = second[0] = 0;
        first[1] = (int32_t)y + m - 2;
        second[1] = (int32_t)(y + h) - m - 2;
        first[2] = second[2] = (int32_t)(2 * x + w);
        first[3] = second[3] = LINE_WIDTH;
    }
    frame_guides_set_line(widget, line, 1u, first, 0u);
    frame_guides_set_line(widget, line + 1u, 1u, second, 0u);
}

/* Draws the enabled guides on the free line pairs. Returns the guides drawn (bits 0..14) and the guides skipped for
 * lack of lines (bits 16..30), for the camera-test trace. */
static uint32_t frame_guides_draw(void *widget, const int32_t *rect)
{
    uint8_t pairs[10] = {ASPECT_LINE, ASPECT_LINE + 2u};
    uint32_t npairs = 2u, used = 0u, drawn = 0u, skipped = 0u;
    if (word_at(widget, MARKER_CENTER_ON) == 0u)
        for (uint32_t line = 0u; line < 8u; line += 2u) pairs[npairs++] = (uint8_t)line;
    if (word_at(widget, MARKER_SAFETY_ON) == 0u)
        for (uint32_t line = 12u; line < 16u; line += 2u) pairs[npairs++] = (uint8_t)line;
    if (word_at(widget, MARKER_GUIDEFRAME_ON) == 0u)
        for (uint32_t line = 16u; line < 20u; line += 2u) pairs[npairs++] = (uint8_t)line;
    uint32_t mask = rect[2] > 0 && rect[3] > 0 ? guides_mask() : 0u;
    for (uint32_t guide = 0u; guide < GUIDE_COUNT; ++guide) {
        if (!(mask & 1u << guide))
            continue;
        if (used == npairs) {
            skipped |= 1u << guide;
            continue;
        }
        draw_guide(widget, rect, guide, pairs[used++]);
        drawn |= 1u << guide;
    }
    /* Hide the aspect marker lines no guide took (they are the first pairs handed out), as Sony's aspect marker draw
     * does when it is Off. */
    static const int32_t k_hidden[4];
    for (uint32_t line = ASPECT_LINE + 2u * used; line < ASPECT_LINE + 4u; ++line)
        frame_guides_set_line(widget, line, 0u, k_hidden, 0u);
    return drawn | skipped << 16;
}

/* Replaces the tail jump `b 0x018ad0f8` at the end of view_marker_display's update (x0 = widget, x1 = widget +
 * 0x208). The update is reached only through its vtable, so a plain AAPCS function may take its place. */
EXPORT uint32_t frame_guides_draw_tail(void *widget, const int32_t *rect)
{
    frame_guides_stock_guideframe(widget, rect);
    return frame_guides_draw(widget, rect);
}

/* Menu callbacks: the leaf's get returns the row value (0 = Off, 1 = On), set takes it, commit takes the row alias
 * (Off's alias + value). */
#define GUIDE_CALLBACKS(i, off_alias)                                                                       \
    EXPORT uint32_t frame_guides_get##i(void) { return guides_mask() >> (i) & 1u; }                         \
    EXPORT void frame_guides_set##i(uint32_t raw) { guides_set((i), raw); }                                 \
    EXPORT void frame_guides_commit##i(uint32_t alias) { guides_set((i), alias - (off_alias)); }

GUIDE_CALLBACKS(0, 0x225u)
GUIDE_CALLBACKS(1, 0x223u)
GUIDE_CALLBACKS(2, 0x221u)
GUIDE_CALLBACKS(3, 0x21fu)
GUIDE_CALLBACKS(4, 0x21du)
GUIDE_CALLBACKS(5, 0x22fu)
GUIDE_CALLBACKS(6, 0x22du)
GUIDE_CALLBACKS(7, 0x22bu)
GUIDE_CALLBACKS(8, 0x229u)
GUIDE_CALLBACKS(9, 0x227u)
GUIDE_CALLBACKS(10, 0x239u)
GUIDE_CALLBACKS(11, 0x237u)
GUIDE_CALLBACKS(12, 0x235u)
GUIDE_CALLBACKS(13, 0x233u)
GUIDE_CALLBACKS(14, 0x231u)

/* The page and its items are never greyed out. */
EXPORT int frame_guides_menu_disabled(void)
{
    return 0;
}
