/*
 * trim_aspect_ap.c — Stage 1C PH[28] Custom Aspect Playback Trimming Fix (v6.17, GitHub Issue #144).
 *
 * Fixes stock Sony A7M4 playback trimming bugs on custom aspect ratios (5:4, 7:3, 47:20, 7:6, 17:6, 65:24):
 *   1. Hook 0x02384a64 (compute_trim_base_size(this, uint32_t *out_w, uint32_t *out_h)):
 *      - Stock 0x02384a64 returns WITHOUT writing *out_w / *out_h whenever content_info+0x1c > 3
 *        (5:4 -> 4, 7:3 / 47:20 -> 6), leaving caller 0x02384f10 with uninitialized stack garbage
 *        (high 32 bits of an AArch64 userland pointer = 0x7f -> 5840x128 horizontal strip!).
 *      - For 7:6 / 17:6 / 65:24 (mapped to src_aspect == 0 by libmpr aspect_jpeg_layout), stock
 *        0x023844d0 assumes src_w/src_h == 3:2 and crops to the wrong aspect ratio.
 *      - Fix: for custom aspects (src_aspect > 3u OR (src_aspect == 0u && |2*src_w - 3*src_h| > 32)),
 *        compute the exact maximum inscribed rectangle of target ratio (tn:td) inside (src_w, src_h)
 *        using 64-bit integer arithmetic. Genuine native 3:2 / 4:3 / 16:9 / 1:1 fall through 100%
 *        untouched to stock 0x02384a64.
 *   2. Hook 0x02384358 (init_trim_aspect(this)):
 *      - When content_info+0x1c > 3u, explicitly set trim_aspect = 0 (3:2) via stock 0x0258271c /
 *        0x026d1a64 / 0x0258272c so trimming does not inherit a stale aspect from a prior session.
 *   3. Hook 0x0238441c (get_min_zoom(this)):
 *      - When src_aspect == 0u && trim_aspect == 0u && |2*src_w - 3*src_h| > 32, return 0u instead
 *        of stock 1u, allowing full-width/height zoom=0 when cropping 7:6 / 17:6 / 65:24 to 3:2.
 *   4. Hook 0x02384fe0 (init_crop_box(this)):
 *      - On initial Playback -> Trimming open (0x02385658) with Aspect Marker OFF ([this+0x32d]==0),
 *        stock 0x02384fe0 initializes the crop box to disp/1.1 in the source photo's aspect and
 *        returns without calling 0x02384f10. For custom-aspect photos (where 0x02384358 selects
 *        trim_aspect = 0 / 3:2), set zoom ([this+0x314]) = 0 and call 0x02384f10(this) so initial
 *        open immediately shows & commits the exact 3:2 inscribed crop box. Genuine native sizes
 *        remain 100% stock (zoom=1, disp/1.1).
 *
 * Strict Stage 1C constraints:
 *   - Pure PC-relative PIC: 0 GOT, 0 ABS64, 0 .data, 0 .bss, 0 LSE, 0 RCPC, 0 FP/SIMD, strict x29 FP.
 */
#if defined(__clang__) && defined(__aarch64__)
#pragma clang attribute push (__attribute__((target("no-neon,no-fp-armv8,no-sha2,no-aes"))), apply_to = function)
#endif

#include <stdint.h>

typedef uint32_t u32;
typedef uint64_t u64;
typedef int64_t  s64;

#pragma GCC visibility push(hidden)
/* Stock A7M4 6.02 model lock & trimming helpers */
extern void               trim_model_lock(u64 guard[2]);                         /* 0x02ee71e8 */
extern void               trim_model_unlock(u64 guard[2]);                       /* 0x02ee6ec4 */
extern const uint8_t     *trim_get_content_info(void);                           /* 0x02383ff4 */
extern const volatile u32 *trim_get_trim_aspect(void);                           /* 0x0238400c */
extern const volatile u32 *trim_get_aspect_marker(void);                         /* 0x029254ac */
extern void               trim_setter_holder_init(u64 *holder);                  /* 0x0258271c */
extern void               trim_set_trim_aspect(u64 *holder, u32 trim_aspect);    /* 0x026d1a64 */
extern void               trim_setter_holder_fini(u64 *holder);                  /* 0x0258272c */
extern void               trim_update_crop_box(void *self);                      /* 0x02384f10 */

/* Displaced-prologue orig trampolines */
extern void trim_compute_base_size_orig(void *self, u32 *out_w, u32 *out_h);
extern void trim_init_trim_aspect_orig(void *self);
extern u32  trim_get_min_zoom_orig(void *self);
extern void trim_init_crop_box_orig(void *self);
#pragma GCC visibility pop

typedef struct {
    uint16_t num;
    uint16_t den;
} trim_ratio_t;

/* Pure .rodata lookup tables (0 relocs, PC-relative ADRP+ADD) */
static const trim_ratio_t k_trim_ratios[7] = {
    {  3u,  2u }, /* 0: 3:2  */
    {  4u,  3u }, /* 1: 4:3  */
    { 16u,  9u }, /* 2: 16:9 */
    {  1u,  1u }, /* 3: 1:1  */
    {  2u,  3u }, /* 4: 2:3  */
    {  3u,  4u }, /* 5: 3:4  */
    {  9u, 16u }, /* 6: 9:16 */
};

static const trim_ratio_t k_marker_ratios[6] = {
    {   1u,   1u }, /* 0: 1:1    */
    {   4u,   3u }, /* 1: 4:3    */
    {   5u,   4u }, /* 2: 5:4    */
    {  16u,   9u }, /* 3: 16:9   */
    { 191u, 100u }, /* 4: 1.91:1 */
    { 235u, 100u }, /* 5: 2.35:1 */
};

static u32 trim_is_non_3to2(u32 w, u32 h) {
    s64 diff = (s64)w * 2 - (s64)h * 3;
    if (diff < 0)
        diff = -diff;
    return (diff > 32) ? 1u : 0u;
}

static u32 trim_is_custom_aspect(u32 src_w, u32 src_h, u32 src_aspect) {
    if (src_aspect > 3u)
        return 1u;
    if (src_aspect == 0u && trim_is_non_3to2(src_w, src_h))
        return 1u;
    return 0u;
}

__attribute__((visibility("default")))
void trim_compute_base_size_hook(void *self, u32 *out_w, u32 *out_h) {
    if (out_w && out_h) {
        u64 guard[2] = { 0u, 0u };
        trim_model_lock(guard);
        const uint8_t *ci = trim_get_content_info();
        u32 src_w = 0u, src_h = 0u, src_aspect = 0u;
        if (ci) {
            src_w      = *(const volatile u32 *)(ci + 0x0cu);
            src_h      = *(const volatile u32 *)(ci + 0x10u);
            src_aspect = *(const volatile u32 *)(ci + 0x1cu);
        }
        u32 trim_aspect = 0u;
        u32 aspect_marker = 0u;
        const volatile u32 *ta_p = trim_get_trim_aspect();
        if (ta_p)
            trim_aspect = *ta_p;
        if (trim_aspect == 7u) {
            const volatile u32 *am_p = trim_get_aspect_marker();
            if (am_p)
                aspect_marker = *am_p;
        }
        trim_model_unlock(guard);

        if (src_w != 0u && src_h != 0u && trim_is_custom_aspect(src_w, src_h, src_aspect)) {
            u32 tn = 3u;
            u32 td = 2u;
            if (trim_aspect <= 6u) {
                tn = k_trim_ratios[trim_aspect].num;
                td = k_trim_ratios[trim_aspect].den;
            } else if (trim_aspect == 7u && aspect_marker <= 5u) {
                tn = k_marker_ratios[aspect_marker].num;
                td = k_marker_ratios[aspect_marker].den;
            }

            u64 lhs = (u64)src_w * (u64)td;
            u64 rhs = (u64)src_h * (u64)tn;
            u32 w, h;
            if (lhs >= rhs) {
                h = src_h;
                w = (u32)(rhs / (u64)td);
            } else {
                w = src_w;
                h = (u32)(lhs / (u64)tn);
            }
            if (w == 0u)
                w = 1u;
            if (h == 0u)
                h = 1u;
            *out_w = w;
            *out_h = h;
            return;
        }
    }
    trim_compute_base_size_orig(self, out_w, out_h);
}

__attribute__((visibility("default")))
void trim_init_trim_aspect_hook(void *self) {
    u64 guard[2] = { 0u, 0u };
    trim_model_lock(guard);
    const uint8_t *ci = trim_get_content_info();
    u32 src_aspect = ci ? *(const volatile u32 *)(ci + 0x1cu) : 0u;
    trim_model_unlock(guard);

    if (src_aspect > 3u) {
        u64 holder = 0u;
        trim_setter_holder_init(&holder);
        trim_set_trim_aspect(&holder, 0u);
        trim_setter_holder_fini(&holder);
        return;
    }
    trim_init_trim_aspect_orig(self);
}

__attribute__((visibility("default")))
u32 trim_get_min_zoom_hook(void *self) {
    u64 guard[2] = { 0u, 0u };
    trim_model_lock(guard);
    const uint8_t *ci = trim_get_content_info();
    const volatile u32 *ta_p = trim_get_trim_aspect();
    u32 src_w = 0u, src_h = 0u, src_aspect = 0u;
    if (ci) {
        src_w      = *(const volatile u32 *)(ci + 0x0cu);
        src_h      = *(const volatile u32 *)(ci + 0x10u);
        src_aspect = *(const volatile u32 *)(ci + 0x1cu);
    }
    u32 trim_aspect = ta_p ? *ta_p : 0xFFFFFFFFu;
    trim_model_unlock(guard);

    if (src_w != 0u && src_h != 0u && src_aspect == 0u && trim_aspect == 0u &&
        trim_is_non_3to2(src_w, src_h)) {
        return 0u;
    }
    return trim_get_min_zoom_orig(self);
}

__attribute__((visibility("default")))
void trim_init_crop_box_hook(void *self) {
    if (!self)
        return;
    trim_init_crop_box_orig(self);
    if (*(const volatile uint8_t *)((const uint8_t *)self + 0x32du) != 0u)
        return;

    u64 guard[2] = { 0u, 0u };
    trim_model_lock(guard);
    const uint8_t *ci = trim_get_content_info();
    u32 src_w = 0u, src_h = 0u, src_aspect = 0u;
    if (ci) {
        src_w      = *(const volatile u32 *)(ci + 0x0cu);
        src_h      = *(const volatile u32 *)(ci + 0x10u);
        src_aspect = *(const volatile u32 *)(ci + 0x1cu);
    }
    trim_model_unlock(guard);

    if (src_w != 0u && src_h != 0u && trim_is_custom_aspect(src_w, src_h, src_aspect)) {
        *(volatile u32 *)((uint8_t *)self + 0x314u) = 0u;
        trim_update_crop_box(self);
    }
}

/* Pure-PIC displaced-prologue trampolines (0 LSE, 0 RCPC, 0 FP/SIMD, 0 x29 writes). */
__asm__(
    ".section .text.trim_orig_tramps,\"ax\",%progbits\n"
    ".balign 4\n"

    ".global trim_compute_base_size_orig\n"
    ".type trim_compute_base_size_orig, %function\n"
    "trim_compute_base_size_orig:\n"
    "  stp  x29, x30, [sp, #-0x50]!\n"
    "  b    trim_orig_compute_base_size_plus4\n"
    ".size trim_compute_base_size_orig, .-trim_compute_base_size_orig\n"

    ".global trim_init_trim_aspect_orig\n"
    ".type trim_init_trim_aspect_orig, %function\n"
    "trim_init_trim_aspect_orig:\n"
    "  stp  x29, x30, [sp, #-0x40]!\n"
    "  b    trim_orig_init_trim_aspect_plus4\n"
    ".size trim_init_trim_aspect_orig, .-trim_init_trim_aspect_orig\n"

    ".global trim_get_min_zoom_orig\n"
    ".type trim_get_min_zoom_orig, %function\n"
    "trim_get_min_zoom_orig:\n"
    "  stp  x29, x30, [sp, #-0x30]!\n"
    "  b    trim_orig_get_min_zoom_plus4\n"
    ".size trim_get_min_zoom_orig, .-trim_get_min_zoom_orig\n"

    ".global trim_init_crop_box_orig\n"
    ".type trim_init_crop_box_orig, %function\n"
    "trim_init_crop_box_orig:\n"
    "  ldr  w4, [x0, #0x324]\n"
    "  b    trim_orig_init_crop_box_plus4\n"
    ".size trim_init_crop_box_orig, .-trim_init_crop_box_orig\n"
);

#if defined(__clang__) && defined(__aarch64__)
#pragma clang attribute pop
#endif
