/*
 * me_dbl_ghost.c — Freestanding AArch64 Full-Screen Ghost Overlay for Sony ILCE-7M4 (6.02)
 *
 * Implements Option A:
 *   - Independent UXEngine layer `"ZGH"` re-ordered BEFORE `"AAA"` via `libObj.so`
 *     `Window::insertLayerBefore` (`0x0010eedc`, resolved via `dlsym` with 64-bit
 *     prologue verification), so hardware GPE composites 100% of Sony's LiveView HUD,
 *     AF frames, WFM2, and electronic level crisp ON TOP of the ghost overlay at ~0% CPU.
 *   - Automatic graceful fallback: if the `libObj.so` prologue check ever fails, zeroes
 *     alpha (`A=0`) over A7M4's verified HUD bands during RGBA4444 texture upload.
 *   - Single `view_icon` (`0x360` B, embedded `Sprite @ +0x248`) placed in `.bss` (zero
 *     heap fragmentation), lazy-creating up to 3 RGBA4444 (`CreateImageParam(..., 7)`)
 *     `ImageData` textures on demand (`640x480` Land, `480x640` CW, `480x640` CCW).
 *   - Strict 2-thread split:
 *       * Worker thread (`me_dbl_ghost_load_from_file`): validates `/setting/ghost8.off`,
 *         parses `me_dbl_ghost_hdr_t`, `mmap`s `/tmp_wbshd/me_dbl_ghost.bin` into a
 *         2-slot lock-free ring (zero `.bss` pixel bloat), bumps `ghost_ready_gen`,
 *         and wakes Sony's OSD loop.
 *       * UI thread (`me_dbl_draw_fb_hook` chained at `0x01840094`): zero file I/O;
 *         enforces 3-layer isolation (`ScreenManager` base LiveView screen ID + no active
 *         overlay slot `slots[1..3]`, `*native_mode()==2` `REC_STILL`,
 *         `system_mode == 2` (`0x07FDB4B8`, `REC_STILL`), `!ap_dcal_ui_is_open()`, `!pb_active`, `!suspended`,
 *         `!kill_switch`), lazily initializes `ZGH`, uploads dirty plane via
 *         `BMP_WriteLockBits` + `dc cvac` + `BMP_WriteUnlockBits`, scales EVF (`640x480->640x428`)
 *         vs Rear LCD (`640x480`) in hardware via 6-arg `Sprite::setRectSize`, and toggles
 *         `Widget::setMode(2/3)`.
 *
 * Freestanding / ASLR / Cortex-A53 invariants:
 *   - Zero `.data`, zero relocations, zero static pointer arrays in `.rodata`,
 *     zero LSE atomics, zero jump tables, zero undefined libc symbols.
 */
#include "me_dbl_ghost.h"
#include <stddef.h>

/* =========================================================================
 * Linux AArch64 Syscalls (100% freestanding, zero libc TLS/errno dependency)
 * ========================================================================= */
#define ME_SYS_faccessat      48L
#define ME_SYS_openat         56L
#define ME_SYS_close          57L
#define ME_SYS_lseek          62L
#define ME_SYS_read           63L
#define ME_SYS_nanosleep     101L
#define ME_SYS_munmap        215L
#define ME_SYS_mmap          222L

#define ME_AT_FDCWD          (-100L)
#define ME_O_RDONLY          0L
#define ME_O_CLOEXEC         0x80000L
#define ME_F_OK              0L
#define ME_SEEK_END          2L
#define ME_PROT_READ         1L
#define ME_MAP_PRIVATE       2L

#define ME_RTLD_DEFAULT      ((void *)0)

/* Verified libObj.so offsets (A7M4 6.02) */
#define ME_LIBOBJ_REG_DRAW_COMP_OFF   0x000f470cu
#define ME_LIBOBJ_WIN_INSERT_BEF_OFF  0x0010eedcu
#define ME_LIBOBJ_INSERT_PROLOGUE_W0  0xa9bd7bfdu /* stp x29, x30, [sp, #-0x30]! */
#define ME_LIBOBJ_INSERT_PROLOGUE_W1  0x910003fdu /* mov x29, sp */
#define ME_GFXENG_WINDOW_OFF          0x00b0u
#define ME_WGTSYS_LAYER_GFX_OFF       0x0068u
#define ME_GFXLAYER_NODE_OFF          0x00d8u

/* Verified view_icon / Widget / Sprite constants */
#define ME_VIEW_ICON_SIZE             0x0360u
#define ME_VIEW_ICON_SPRITE_OFF       0x0248u
#define ME_WIDGET_MODE_SHOW           2u
#define ME_WIDGET_MODE_HIDE           3u
#define ME_IMAGE_FMT_RGBA4444         7
#define ME_SET_IMAGE_FLAG             0x80u

/* Verified A7M4 HUD fallback cutout bands (only used if libObj z-reorder unavailable) */
#define ME_HUD_LAND_TOP_Y             78u
#define ME_HUD_LAND_BOT_Y             367u
#define ME_HUD_LAND_LEFT_X            78u
#define ME_HUD_LAND_RIGHT_X           566u
#define ME_HUD_PORT_TOP_Y             76u
#define ME_HUD_PORT_BOT_Y             541u
#define ME_HUD_PORT_LEFT_X            79u
#define ME_HUD_PORT_RIGHT_X           403u

/* =========================================================================
 * External Sony / Stage 2 Linker Script Bindings (hidden -> PC-relative, 0 GOT)
 * ========================================================================= */
struct me_ux_vec2 {
    float x;
    float y;
};

struct me_stella_ccolor {
    uint64_t opaque;
};

#pragma GCC visibility push(hidden)
extern void     *me_plt_ux_wgtsys(void);
extern void     *me_plt_ux_gfxeng(void);
extern uint32_t  me_plt_id_gen(const char *name);
extern void     *me_plt_ws_create_layer(void *ws, const uint32_t *id);
extern void      me_plt_ws_notify_draw(void *ws);
extern void      me_plt_wgt_init_sprite(void *widget, void *sprite, uint16_t rect_count);
extern void      me_plt_wgt_set_local_pos(void *widget, const struct me_ux_vec2 *pos);
extern void      me_plt_wgt_set_size(void *widget, float w, float h);
extern void      me_plt_wgt_set_mode(void *widget, uint32_t mode);
extern void      me_plt_vec2_init(struct me_ux_vec2 *out, float x, float y);
extern void      me_plt_spr_set_rect_pos(void *sprite, uint16_t idx, const struct me_ux_vec2 *pos);
extern void      me_plt_spr_set_rect_size(void *sprite, uint16_t idx, float w, float h);
extern void      me_plt_sprite_set_rect_size6(void *sprite, uint16_t idx,
                                              float dst_w, float dst_h,
                                              float src_w, float src_h, uint8_t flag);
extern void      me_plt_spr_set_rect_color(void *sprite, uint16_t idx, const struct me_stella_ccolor *c);
extern void      me_plt_ccolor_init(struct me_stella_ccolor *out, uint8_t r, uint8_t g, uint8_t b, uint8_t a);
extern void      me_plt_img_set_image(void *sprite, uint32_t res_id, uint8_t flag);
extern void      me_plt_imgdata_ctor(void *img_data);
extern uint32_t  me_plt_imgdata_get_res_id(const void *img_data);
extern void     *me_plt_imgdata_sys_get(void *img_data);
extern void      me_plt_create_img_param_ctor(void *param, uint16_t w, uint16_t h, int32_t fmt);
extern uint8_t   me_plt_resmgr_create_image(const void *param, void *img_data);
extern void     *me_plt_gfximg_get_internal(void *gfx_img);
extern int32_t   me_plt_bmp_wlock(void *bmp, int32_t timeout, void **out_bits);
extern int32_t   me_plt_bmp_wunlock(void *bmp);
extern void      me_plt_set_screen_rotate(void *gfxeng, uint32_t rotate);
extern void     *me_plt_dlsym(void *handle, const char *symbol);
extern void     *me_plt_memcpy(void *dst, const void *src, size_t n);
extern void     *me_plt_memset(void *dst, int c, size_t n);

extern void      me_stock_view_icon_ctor(void *this_ptr);
extern const volatile uint32_t *me_stock_native_mode(void);
extern const volatile uint32_t  me_stock_system_mode_val;
extern volatile uint32_t        me_stock_draw_state_var;
extern const volatile uint32_t  me_stock_direction_val;
extern const volatile uint32_t  me_stock_mapping_val;
extern const volatile uint32_t  me_stock_layer_aaa_id;

extern int32_t   main_dcal_ui_draw_fb(void *gfxeng);
extern uint32_t  main_dcal_ui_is_open(void);
extern int       me_dbl_is_cont_burst_mode(void);
extern int       me_dbl_is_still_format_jpeg_capable(void);
#pragma GCC visibility pop

typedef void *(*me_ws_get_layer_fn)(void *ws, const uint32_t *id);
typedef void  (*me_wgt_set_layer_id_fn)(void *widget, const uint32_t *id);
typedef void  (*me_layer_set_bool_fn)(void *layer, uint8_t val);
typedef void *(*me_win_insert_before_fn)(void *window, void *node, void *ref_node);

/* =========================================================================
 * Raw AArch64 Syscall Wrappers
 * ========================================================================= */
static inline int64_t me_syscall3(int64_t nr, int64_t a0, int64_t a1, int64_t a2) {
    register int64_t x0 __asm__("x0") = a0;
    register int64_t x1 __asm__("x1") = a1;
    register int64_t x2 __asm__("x2") = a2;
    register int64_t x8 __asm__("x8") = nr;
    __asm__ volatile("svc #0" : "+r"(x0) : "r"(x1), "r"(x2), "r"(x8) : "memory");
    return x0;
}

static inline int64_t me_syscall4(int64_t nr, int64_t a0, int64_t a1, int64_t a2, int64_t a3) {
    register int64_t x0 __asm__("x0") = a0;
    register int64_t x1 __asm__("x1") = a1;
    register int64_t x2 __asm__("x2") = a2;
    register int64_t x3 __asm__("x3") = a3;
    register int64_t x8 __asm__("x8") = nr;
    __asm__ volatile("svc #0" : "+r"(x0) : "r"(x1), "r"(x2), "r"(x3), "r"(x8) : "memory");
    return x0;
}

static inline int64_t me_syscall6(int64_t nr, int64_t a0, int64_t a1, int64_t a2,
                                  int64_t a3, int64_t a4, int64_t a5) {
    register int64_t x0 __asm__("x0") = a0;
    register int64_t x1 __asm__("x1") = a1;
    register int64_t x2 __asm__("x2") = a2;
    register int64_t x3 __asm__("x3") = a3;
    register int64_t x4 __asm__("x4") = a4;
    register int64_t x5 __asm__("x5") = a5;
    register int64_t x8 __asm__("x8") = nr;
    __asm__ volatile("svc #0"
                     : "+r"(x0)
                     : "r"(x1), "r"(x2), "r"(x3), "r"(x4), "r"(x5), "r"(x8)
                     : "memory");
    return x0;
}

static void me_sleep_1ms(void) {
    int64_t req[2];
    req[0] = 0;
    req[1] = 1000000;
    (void)me_syscall3(ME_SYS_nanosleep, (int64_t)(uintptr_t)req, 0, 0);
}

static int32_t me_file_exists(const char *path) {
    return me_syscall4(ME_SYS_faccessat, ME_AT_FDCWD, (int64_t)(uintptr_t)path, ME_F_OK, 0) == 0 ? 1 : 0;
}

static void me_flush_dcache(const void *ptr, size_t bytes) {
    uintptr_t p = (uintptr_t)ptr & ~(uintptr_t)63u;
    uintptr_t end = (uintptr_t)ptr + bytes;
    for (; p < end; p += 64u) {
        __asm__ volatile("dc cvac, %0" :: "r"(p) : "memory");
    }
    __asm__ volatile("dsb sy" ::: "memory");
}

/* =========================================================================
 * Ghost Overlay Runtime State (100% zero-initialized .bss, < 1.5 KiB!)
 * ========================================================================= */
struct me_ghost_slot {
    const void *base;          /* Accessed with SEQ_CST atomics (Dekker protocol) */
    uint32_t    len;           /* Mapping size in bytes (ME_DBL_GHOST_TOTAL_BYTES) */
    uint32_t    gen;           /* Accessed with SEQ_CST atomics */
    uint32_t    is_mmap;       /* 1 if owned via SYS_mmap, 0 if borrowed memory */
    uint32_t    hdr_flags;     /* Copied me_dbl_ghost_hdr_t.flags */
    const void *retired_base;  /* Deferred munmap if slot was still pinned on timeout */
    uint32_t    retired_len;
    uint32_t    retired_pad;
};

typedef struct {
    /* Static storage for view_icon (0x360 B, Sprite @ +0x248) & 3 ImageData handles */
    uint8_t icon_obj[ME_VIEW_ICON_SIZE] __attribute__((aligned(16)));
    uint8_t img_data[ME_DBL_PLANE_COUNT][0x18] __attribute__((aligned(8)));

    /* Cached Sony engine pointers (written via atomics for cross-thread OSD wakeup) */
    void *gfxeng;
    void *screen_mgr;
    void *zgh_layer;
    uint32_t zgh_layer_id;

    /* Per-orientation GPE texture state */
    uint32_t res_id[ME_DBL_PLANE_COUNT];
    uint32_t tex_created[ME_DBL_PLANE_COUNT];
    uint32_t tex_gen[ME_DBL_PLANE_COUNT];

    /* 2-slot lock-free worker -> UI pixel handoff */
    struct me_ghost_slot slots[2];
    volatile uint32_t pub_slot;        /* Active slot index (0 or 1) */
    volatile uint32_t ui_pin;          /* 0=idle, 1=UI reading slot 0, 2=UI reading slot 1 */
    volatile uint32_t ghost_ready_gen; /* 0=no pixels, >0=monotonic loaded generation */
    uint32_t next_gen;                 /* Worker-only monotonic counter */

    /* Cross-thread control latches */
    volatile uint32_t armed;
    volatile uint32_t hide_req;
    volatile uint32_t kill_switch;
    volatile uint32_t pb_active;
    volatile uint32_t suspended;
    volatile uint32_t rot_hooked;
    volatile uint32_t rot_cached;      /* Latest setScreenRotate(0/1/3) when hook active */

    /* UI-thread rendering state */
    uint32_t init_done;
    uint32_t init_failed;
    uint32_t z_reordered;
    uint32_t hud_fallback;
    uint32_t visible;
    uint32_t bound_plane;              /* 0..2 or 0xff = unbound */
    uint32_t bound_gen;
    uint32_t bound_evf;                /* 0=LCD, 1=EVF, 0xff=unset */
    uint32_t upload_count;
    uint32_t last_top_sid;
    uint32_t last_is_evf;
    uint32_t last_burst_blocked;
    uint32_t live_frame_seq;
} me_ghost_state_t;

__attribute__((section(".bss.me_dbl_ghost_state")))
static me_ghost_state_t g_ghost;

/* =========================================================================
 * Helper: Worker-Safe OSD Wakeup (zero Sony PLT calls, proven in ap_dcal_ui.c)
 * ========================================================================= */
static void me_ghost_wake_osd(void) {
    void *ge = __atomic_load_n(&g_ghost.gfxeng, __ATOMIC_ACQUIRE);
    if (ge != NULL) {
        ((volatile uint8_t *)ge)[0x310] = 0u;
        ((volatile uint8_t *)ge)[0x32a] = 0u;
    }
    __asm__ volatile("dmb ish" ::: "memory");
    __atomic_store_n(&me_stock_draw_state_var, 0u, __ATOMIC_RELEASE);
}

/* =========================================================================
 * Helper: Orientation & Screen Classification (Authoritative A7M4 Logic)
 * ========================================================================= */
static uint32_t me_ghost_current_rot(void) {
    if (__atomic_load_n(&g_ghost.rot_hooked, __ATOMIC_ACQUIRE) != 0u) {
        uint32_t r = __atomic_load_n(&g_ghost.rot_cached, __ATOMIC_RELAXED);
        if (r == (uint32_t)ME_DBL_ROT_CW || r == (uint32_t)ME_DBL_ROT_CCW)
            return r;
        return (uint32_t)ME_DBL_ROT_LAND;
    }
    /* Lock-free formula verified on real A7M4 hardware in src/wfm2_ap.c:290-298 */
    uint32_t dir = __atomic_load_n(&me_stock_direction_val, __ATOMIC_RELAXED);
    if (dir == 0u || dir > 2u)
        return (uint32_t)ME_DBL_ROT_LAND;
    uint32_t map = __atomic_load_n(&me_stock_mapping_val, __ATOMIC_RELAXED);
    return ((dir == 1u) != (map == 4u))
        ? (uint32_t)ME_DBL_ROT_CW
        : (uint32_t)ME_DBL_ROT_CCW;
}

static int32_t me_is_menu_sid(uint32_t sid) {
    return ((sid >= 0x2d4u && sid <= 0x2d7u) ||
            (sid >= 0x2edu && sid <= 0x2efu) ||
            sid == 0x2f1u || sid == 0x2f2u) ? 1 : 0;
}

/*
 * Still LiveView LCD vs EVF screen ID allowlists verified from Sony A7M4
 * Screen Descriptor Table (appFw 0x05118520, stride 0x60), Name Table (0x058424a8),
 * and LiveView predicate (0x018375a8):
 *   - LCD (w24==0, w30==1, w38==0): 0x000, 0x002, 0x003, 0x005, 0x007, 0x009, 0x00b,
 *     0x00c, 0x00e, 0x00f, 0x010, 0x011, 0x017
 *   - EVF (w24==1, w30==2, w38==0): 0x001, 0x004, 0x008, 0x00a, 0x00d, 0x012, 0x013,
 *     0x014, 0x018
 *   - Explicitly excluded: 0x006 (scr7286_0001 "For Viewfinder" info-only, w30==0),
 *     0x015/0x016 (scr0075_0014/0013 overlays, w38==2).
 */
static int32_t me_is_liveview_lcd_sid(uint32_t sid) {
    const uint32_t lcd_mask =
        (1u << 0x00u) | (1u << 0x02u) | (1u << 0x03u) | (1u << 0x05u) |
        (1u << 0x07u) | (1u << 0x09u) | (1u << 0x0bu) | (1u << 0x0cu) |
        (1u << 0x0eu) | (1u << 0x0fu) | (1u << 0x10u) | (1u << 0x11u) |
        (1u << 0x17u);
    return (sid <= 0x18u && ((lcd_mask >> sid) & 1u) != 0u) ? 1 : 0;
}

static int32_t me_is_liveview_evf_sid(uint32_t sid) {
    const uint32_t evf_mask =
        (1u << 0x01u) | (1u << 0x04u) | (1u << 0x08u) | (1u << 0x0au) |
        (1u << 0x0du) | (1u << 0x12u) | (1u << 0x13u) | (1u << 0x14u) |
        (1u << 0x18u);
    return (sid <= 0x18u && ((evf_mask >> sid) & 1u) != 0u) ? 1 : 0;
}

/*
 * Matches Sony `ScreenManager` layout (`0x01ed69f8`):
 *   slots[0] (+0x398) holds base screens (LiveView 0x000.., Menu 0x2d4.., PB 0x0f5..);
 *   slots[1..3] hold overlay dialogs/cautions/Fn popups (0x34f, 0x328, dlt*, etc.).
 *   Inactive slots may retain a stale `ids[i]` while `slots[i] == 0` (NULL ptr), so
 *   only `slots[i] != 0` marks an active slot.
 * Sets `*out_any_menu = 1` if ANY active slot holds a menu screen, and
 * `*out_overlay_active = 1` if ANY overlay slot `slots[1..3]` has `ptr != NULL`.
 */
static uint32_t me_screen_mgr_top_sid(const void *screen_mgr,
                                      uint32_t *out_any_menu,
                                      uint32_t *out_overlay_active) {
    *out_any_menu = 0u;
    *out_overlay_active = 0u;
    if (screen_mgr == NULL)
        return 0x4cfu;
    const uintptr_t *slots = (const uintptr_t *)((const uint8_t *)screen_mgr + 0x398u);
    const uint32_t  *ids   = (const uint32_t  *)((const uint8_t *)screen_mgr + 0x3b8u);
    uint32_t top = 0x4cfu;
    uint32_t found = 0u;
    for (uint32_t i = 0u; i < 4u; i++) {
        if (slots[i] != 0u) {
            uint32_t sid = ids[i];
            if (!found) {
                top = sid;
                found = 1u;
            }
            if (i >= 1u)
                *out_overlay_active = 1u;
            if (me_is_menu_sid(sid))
                *out_any_menu = 1u;
        }
    }
    return top;
}

/* =========================================================================
 * Helper: Header Validation & Double-Buffered Worker Handoff
 * ========================================================================= */
static int32_t me_validate_ghost_hdr(const me_dbl_ghost_hdr_t *hdr, uint32_t total_len) {
    if (hdr == NULL || total_len < ME_DBL_GHOST_TOTAL_BYTES)
        return ME_DBL_ERR_TRUNCATED;
    if (hdr->magic != ME_DBL_GHOST_MAGIC)
        return ME_DBL_ERR_BAD_MAGIC;
    if (hdr->version != ME_DBL_GHOST_VERSION)
        return ME_DBL_ERR_BAD_REQ;
    if (hdr->width != ME_DBL_GHOST_W || hdr->height != ME_DBL_GHOST_H ||
        hdr->port_width != ME_DBL_GHOST_H || hdr->port_height != ME_DBL_GHOST_W ||
        hdr->plane_count != ME_DBL_PLANE_COUNT ||
        hdr->plane_bytes != ME_DBL_GHOST_PLANE_BYTES)
        return ME_DBL_ERR_BAD_REQ;
    if (hdr->plane_off[0] != ME_DBL_GHOST_PLANE_OFF(0) ||
        hdr->plane_off[1] != ME_DBL_GHOST_PLANE_OFF(1) ||
        hdr->plane_off[2] != ME_DBL_GHOST_PLANE_OFF(2))
        return ME_DBL_ERR_BAD_REQ;
    return ME_DBL_OK;
}

/*
 * Dekker SEQ_CST wait for UI thread to finish pinning `slot_idx`.
 * Returns 1 if unpinned, 0 if still pinned after timeout (caller MUST NOT munmap!).
 */
static int32_t me_wait_slot_unpinned(uint32_t slot_idx) {
    uint32_t pin_val = slot_idx + 1u;
    for (uint32_t tries = 0u; tries < 200u; tries++) {
        if (__atomic_load_n(&g_ghost.ui_pin, __ATOMIC_SEQ_CST) != pin_val)
            return 1;
        me_sleep_1ms();
    }
    return 0;
}

/*
 * Race-free slot teardown using Dekker SEQ_CST pair:
 *   Worker: store(s->base = NULL, SEQ_CST) -> load(ui_pin, SEQ_CST)
 *   UI:     store(ui_pin = slot+1, SEQ_CST) -> load(s->base, SEQ_CST)
 * Never calls SYS_munmap while slot_idx is still pinned; defers munmap safely
 * into `s->retired_base` until UI unpins. Returns 1 if slot is clean & reusable.
 */
static int32_t me_unmap_slot_locked(uint32_t slot_idx) {
    struct me_ghost_slot *s = &g_ghost.slots[slot_idx];

    /* Drain any previously deferred unmap first */
    if (s->retired_base != NULL) {
        if (!me_wait_slot_unpinned(slot_idx))
            return 0;
        (void)me_syscall3(ME_SYS_munmap, (int64_t)(uintptr_t)s->retired_base,
                          (int64_t)s->retired_len, 0);
        s->retired_base = NULL;
        s->retired_len = 0u;
    }

    const void *old_base = __atomic_load_n(&s->base, __ATOMIC_RELAXED);
    if (old_base == NULL)
        return 1;

    uint32_t old_len  = s->len;
    uint32_t old_mmap = s->is_mmap;

    /* Detach pointer & gen with SEQ_CST BEFORE checking ui_pin */
    __atomic_store_n(&s->gen, 0u, __ATOMIC_SEQ_CST);
    __atomic_store_n(&s->base, (const void *)0, __ATOMIC_SEQ_CST);

    if (!me_wait_slot_unpinned(slot_idx)) {
        /* UI still holds BMP_WriteLockBits on old_base: defer munmap, never SIGSEGV */
        if (old_mmap != 0u && old_len != 0u) {
            s->retired_base = old_base;
            s->retired_len = old_len;
        }
        s->len = 0u;
        s->is_mmap = 0u;
        s->hdr_flags = 0u;
        return 0;
    }

    s->len = 0u;
    s->is_mmap = 0u;
    s->hdr_flags = 0u;
    if (old_mmap != 0u && old_len != 0u) {
        (void)me_syscall3(ME_SYS_munmap, (int64_t)(uintptr_t)old_base, (int64_t)old_len, 0);
    }
    return 1;
}

static int32_t me_publish_slot(const void *base, uint32_t len, uint32_t is_mmap, uint32_t hdr_flags) {
    uint32_t cur = __atomic_load_n(&g_ghost.pub_slot, __ATOMIC_SEQ_CST) & 1u;
    uint32_t nxt = cur ^ 1u;

    if (!me_unmap_slot_locked(nxt)) {
        /* Target slot still pinned by UI thread -> release caller's new mapping cleanly */
        if (is_mmap != 0u && base != NULL && len != 0u) {
            (void)me_syscall3(ME_SYS_munmap, (int64_t)(uintptr_t)base, (int64_t)len, 0);
        }
        return ME_DBL_ERR_IO;
    }

    uint32_t gen = g_ghost.next_gen + 1u;
    if (gen == 0u)
        gen = 1u;
    g_ghost.next_gen = gen;

    g_ghost.slots[nxt].len = len;
    g_ghost.slots[nxt].is_mmap = is_mmap;
    g_ghost.slots[nxt].hdr_flags = hdr_flags;
    __atomic_store_n(&g_ghost.slots[nxt].gen, gen, __ATOMIC_SEQ_CST);
    __atomic_store_n(&g_ghost.slots[nxt].base, base, __ATOMIC_SEQ_CST);

    __atomic_store_n(&g_ghost.pub_slot, nxt, __ATOMIC_SEQ_CST);
    __atomic_store_n(&g_ghost.hide_req, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&g_ghost.ghost_ready_gen, gen, __ATOMIC_RELEASE);
    me_ghost_wake_osd();
    return ME_DBL_OK;
}

/* =========================================================================
 * UI-Thread Lazy Init: ZGH Layer + Re-order BEFORE "AAA" + view_icon
 * ========================================================================= */
static void me_try_reorder_zgh_before_aaa(void *ws, void *gfxeng, void *zgh_layer) {
    g_ghost.z_reordered = 0u;
    g_ghost.hud_fallback = 1u;

    void *reg_cb = me_plt_dlsym(ME_RTLD_DEFAULT, "GRM_fbrmRegisterDrawCompletionCb");
    me_ws_get_layer_fn ws_get_layer =
        (me_ws_get_layer_fn)me_plt_dlsym(ME_RTLD_DEFAULT, "_ZNK2ux6wgtsys12WidgetSystem8getLayerERKNS_4core2IDE");
    if (reg_cb == NULL || ws_get_layer == NULL)
        return;

    uintptr_t reg_addr = (uintptr_t)reg_cb;
    if (reg_addr <= ME_LIBOBJ_REG_DRAW_COMP_OFF)
        return;
    uintptr_t libobj_base = reg_addr - ME_LIBOBJ_REG_DRAW_COMP_OFF;
    uintptr_t ins_addr = libobj_base + ME_LIBOBJ_WIN_INSERT_BEF_OFF;

    /* 64-bit prologue verification before jumping to internal libObj helper */
    const uint32_t *ins_words = (const uint32_t *)ins_addr;
    if (ins_words[0] != ME_LIBOBJ_INSERT_PROLOGUE_W0 ||
        ins_words[1] != ME_LIBOBJ_INSERT_PROLOGUE_W1)
        return;

    uint32_t aaa_id = __atomic_load_n(&me_stock_layer_aaa_id, __ATOMIC_RELAXED);
    if (aaa_id == 0u)
        aaa_id = me_plt_id_gen("AAA");
    void *aaa_layer = ws_get_layer(ws, &aaa_id);
    if (aaa_layer == NULL || aaa_layer == zgh_layer)
        return;

    void *zgh_gfx = *(void *const *)((const uint8_t *)zgh_layer + ME_WGTSYS_LAYER_GFX_OFF);
    void *aaa_gfx = *(void *const *)((const uint8_t *)aaa_layer + ME_WGTSYS_LAYER_GFX_OFF);
    if (zgh_gfx == NULL || aaa_gfx == NULL || zgh_gfx == aaa_gfx)
        return;

    me_win_insert_before_fn insert_before = (me_win_insert_before_fn)ins_addr;
    void *win = (uint8_t *)gfxeng + ME_GFXENG_WINDOW_OFF;
    void *zgh_node = (uint8_t *)zgh_gfx + ME_GFXLAYER_NODE_OFF;
    void *aaa_node = (uint8_t *)aaa_gfx + ME_GFXLAYER_NODE_OFF;
    void *res = insert_before(win, zgh_node, aaa_node);
    if (res != NULL) {
        g_ghost.z_reordered = 1u;
        g_ghost.hud_fallback = 0u;
    }
}

static int32_t me_ghost_lazy_init_ui(void *gfxeng) {
    if (g_ghost.init_done != 0u)
        return 1;
    if (g_ghost.init_failed != 0u || gfxeng == NULL)
        return 0;

    void *ws = me_plt_ux_wgtsys();
    if (ws == NULL)
        return 0;

    uint32_t zgh_id = me_plt_id_gen("ZGH");
    void *zgh_layer = me_plt_ws_create_layer(ws, &zgh_id);
    if (zgh_layer == NULL) {
        me_ws_get_layer_fn ws_get_layer =
            (me_ws_get_layer_fn)me_plt_dlsym(ME_RTLD_DEFAULT, "_ZNK2ux6wgtsys12WidgetSystem8getLayerERKNS_4core2IDE");
        if (ws_get_layer != NULL)
            zgh_layer = ws_get_layer(ws, &zgh_id);
    }
    if (zgh_layer == NULL) {
        g_ghost.init_failed = 1u;
        return 0;
    }

    /* Layer::setActive(true) @ vt[+0x08], Layer::setClear(false) @ vt[+0x18] */
    void *const *lvt = *(void *const *const *)zgh_layer;
    if (lvt != NULL) {
        me_layer_set_bool_fn set_active = (me_layer_set_bool_fn)lvt[1];
        me_layer_set_bool_fn set_clear  = (me_layer_set_bool_fn)lvt[3];
        if (set_active != NULL) set_active(zgh_layer, 1u);
        if (set_clear  != NULL) set_clear(zgh_layer, 0u);
    }

    /* Move ZGH to bottom of GPE Window stack (BEFORE "AAA") for 100% crisp HUD */
    me_try_reorder_zgh_before_aaa(ws, gfxeng, zgh_layer);

    /* Construct static view_icon (0x360 B, embedded Sprite @ +0x248) */
    me_plt_memset(g_ghost.icon_obj, 0, sizeof(g_ghost.icon_obj));
    me_stock_view_icon_ctor(g_ghost.icon_obj);

    void *sprite = g_ghost.icon_obj + ME_VIEW_ICON_SPRITE_OFF;
    me_plt_wgt_init_sprite(g_ghost.icon_obj, sprite, 1u);

    /* Attach widget to ZGH layer: prefer dlsym Widget::setLayerID, fallback to vt[+0x18] */
    me_wgt_set_layer_id_fn set_layer_id =
        (me_wgt_set_layer_id_fn)me_plt_dlsym(ME_RTLD_DEFAULT, "_ZN2ux6wgtsys6Widget10setLayerIDERKNS_4core2IDE");
    if (set_layer_id == NULL) {
        void *const *wvt = *(void *const *const *)g_ghost.icon_obj;
        if (wvt != NULL)
            set_layer_id = (me_wgt_set_layer_id_fn)wvt[3];
    }
    if (set_layer_id == NULL) {
        g_ghost.init_failed = 1u;
        return 0;
    }
    set_layer_id(g_ghost.icon_obj, &zgh_id);

    struct me_ux_vec2 pos0;
    struct me_stella_ccolor white;
    me_plt_vec2_init(&pos0, 0.0f, 0.0f);
    me_plt_ccolor_init(&white, 255u, 255u, 255u, 255u);

    me_plt_wgt_set_local_pos(g_ghost.icon_obj, &pos0);
    me_plt_wgt_set_size(g_ghost.icon_obj, 640.0f, 480.0f);
    me_plt_spr_set_rect_pos(sprite, 0u, &pos0);
    me_plt_spr_set_rect_size(sprite, 0u, 640.0f, 480.0f);
    me_plt_spr_set_rect_color(sprite, 0u, &white);
    me_plt_wgt_set_mode(g_ghost.icon_obj, ME_WIDGET_MODE_HIDE);

    g_ghost.zgh_layer = zgh_layer;
    g_ghost.zgh_layer_id = zgh_id;
    g_ghost.bound_plane = 0xffu;
    g_ghost.bound_gen = 0u;
    g_ghost.bound_evf = 0xffu;
    g_ghost.visible = 0u;
    g_ghost.init_done = 1u;
    return 1;
}

/* =========================================================================
 * UI-Thread Lazy ImageData Creation & RGBA4444 Texture Upload
 * ========================================================================= */
static int32_t me_ghost_ensure_tex_ui(uint32_t plane) {
    if (plane >= ME_DBL_PLANE_COUNT)
        return 0;
    if (g_ghost.tex_created[plane] != 0u)
        return 1;

    uint16_t tw = (plane == (uint32_t)ME_DBL_PLANE_LAND) ? (uint16_t)ME_DBL_GHOST_W : (uint16_t)ME_DBL_GHOST_H;
    uint16_t th = (plane == (uint32_t)ME_DBL_PLANE_LAND) ? (uint16_t)ME_DBL_GHOST_H : (uint16_t)ME_DBL_GHOST_W;

    me_plt_memset(g_ghost.img_data[plane], 0, sizeof(g_ghost.img_data[plane]));
    me_plt_imgdata_ctor(g_ghost.img_data[plane]);

    uint8_t param[0x30] __attribute__((aligned(8)));
    me_plt_memset(param, 0, sizeof(param));
    me_plt_create_img_param_ctor(param, tw, th, ME_IMAGE_FMT_RGBA4444);

    if (me_plt_resmgr_create_image(param, g_ghost.img_data[plane]) == 0u)
        return 0;

    uint32_t rid = me_plt_imgdata_get_res_id(g_ghost.img_data[plane]);
    if (rid == 0u || rid == 0xffffffffu)
        return 0;
    if (me_plt_imgdata_sys_get(g_ghost.img_data[plane]) == NULL)
        return 0;

    g_ghost.res_id[plane] = rid;
    g_ghost.tex_created[plane] = 1u;
    g_ghost.tex_gen[plane] = 0u;
    return 1;
}

/* Fallback HUD alpha cutout (only runs when libObj Window::insertLayerBefore failed) */
static void me_apply_hud_alpha_cutout(uint16_t *px, uint32_t plane) {
    uint32_t w, h, top_y, bot_y, left_x, right_x;
    if (plane == (uint32_t)ME_DBL_PLANE_LAND) {
        w = ME_DBL_GHOST_W;
        h = ME_DBL_GHOST_H;
        top_y = ME_HUD_LAND_TOP_Y;
        bot_y = ME_HUD_LAND_BOT_Y;
        left_x = ME_HUD_LAND_LEFT_X;
        right_x = ME_HUD_LAND_RIGHT_X;
    } else {
        w = ME_DBL_GHOST_H;
        h = ME_DBL_GHOST_W;
        top_y = ME_HUD_PORT_TOP_Y;
        bot_y = ME_HUD_PORT_BOT_Y;
        left_x = ME_HUD_PORT_LEFT_X;
        right_x = ME_HUD_PORT_RIGHT_X;
    }

    for (uint32_t y = 0u; y < h; y++) {
        uint16_t *row = px + (size_t)y * (size_t)w;
        if (y < top_y || y >= bot_y) {
            me_plt_memset(row, 0, (size_t)w * 2u);
        } else {
            for (uint32_t x = 0u; x < left_x; x++)
                row[x] = 0u;
            for (uint32_t x = right_x; x < w; x++)
                row[x] = 0u;
        }
    }
}

static int32_t me_ghost_upload_plane_ui(uint32_t plane, uint32_t want_gen) {
    if (!me_ghost_ensure_tex_ui(plane))
        return 0;
    if (g_ghost.tex_gen[plane] == want_gen)
        return 1;

    /* Dekker SEQ_CST partner: pin first, then re-verify pub_slot, base, and gen */
    uint32_t slot_idx = __atomic_load_n(&g_ghost.pub_slot, __ATOMIC_SEQ_CST) & 1u;
    __atomic_store_n(&g_ghost.ui_pin, slot_idx + 1u, __ATOMIC_SEQ_CST);

    uint32_t slot_chk = __atomic_load_n(&g_ghost.pub_slot, __ATOMIC_SEQ_CST) & 1u;
    const struct me_ghost_slot *s = &g_ghost.slots[slot_idx];
    const void *base = __atomic_load_n(&s->base, __ATOMIC_SEQ_CST);
    uint32_t s_gen   = __atomic_load_n(&s->gen, __ATOMIC_SEQ_CST);
    uint32_t s_len   = s->len;
    uint32_t s_flags = s->hdr_flags;

    if (slot_chk != slot_idx || base == NULL || s_gen != want_gen || s_len < ME_DBL_GHOST_TOTAL_BYTES) {
        __atomic_store_n(&g_ghost.ui_pin, 0u, __ATOMIC_SEQ_CST);
        return 0;
    }

    void *gfx_img = me_plt_imgdata_sys_get(g_ghost.img_data[plane]);
    void *bmp = (gfx_img != NULL) ? me_plt_gfximg_get_internal(gfx_img) : NULL;
    void *dst_bits = NULL;
    int32_t ok = 0;

    if (bmp != NULL && me_plt_bmp_wlock(bmp, -1, &dst_bits) == 0 && dst_bits != NULL) {
        const uint8_t *src = (const uint8_t *)base + ME_DBL_GHOST_PLANE_OFF(plane);
        me_plt_memcpy(dst_bits, src, ME_DBL_GHOST_PLANE_BYTES);
        if (g_ghost.hud_fallback != 0u && (s_flags & ME_DBL_GHDR_FLAG_HUD_CUTOUT) == 0u) {
            me_apply_hud_alpha_cutout((uint16_t *)dst_bits, plane);
        }
        me_flush_dcache(dst_bits, ME_DBL_GHOST_PLANE_BYTES);
        (void)me_plt_bmp_wunlock(bmp);
        g_ghost.tex_gen[plane] = want_gen;
        g_ghost.upload_count++;
        ok = 1;
    }

    __atomic_store_n(&g_ghost.ui_pin, 0u, __ATOMIC_SEQ_CST);
    return ok;
}

/* =========================================================================
 * UI-Thread Main Hook: `me_dbl_draw_fb_hook` (chained at `0x01840094`)
 * ========================================================================= */
int32_t me_dbl_draw_fb_hook(void *gfxeng) {
    if (gfxeng != NULL)
        __atomic_store_n(&g_ghost.gfxeng, gfxeng, __ATOMIC_RELEASE);

    /* Fast path (~2 ns, zero GPE heap): nothing armed and ghost already hidden */
    uint32_t armed = __atomic_load_n(&g_ghost.armed, __ATOMIC_ACQUIRE);
    uint32_t ready_gen = __atomic_load_n(&g_ghost.ghost_ready_gen, __ATOMIC_ACQUIRE);
    if (armed == 0u && g_ghost.visible == 0u) {
        return main_dcal_ui_draw_fb(gfxeng);
    }

    /* Authoritative 3-layer isolation check */
    uint32_t hide_req = __atomic_load_n(&g_ghost.hide_req, __ATOMIC_ACQUIRE);
    uint32_t killed   = __atomic_load_n(&g_ghost.kill_switch, __ATOMIC_ACQUIRE);
    uint32_t pb       = __atomic_load_n(&g_ghost.pb_active, __ATOMIC_ACQUIRE);
    uint32_t susp     = __atomic_load_n(&g_ghost.suspended, __ATOMIC_ACQUIRE);

    const volatile uint32_t *mode_ptr = me_stock_native_mode();
    uint32_t cur_mode = (mode_ptr != NULL) ? *mode_ptr : 0u;
    uint32_t sys_mode = __atomic_load_n(&me_stock_system_mode_val, __ATOMIC_RELAXED);
    uint32_t dcal_open = main_dcal_ui_is_open();

    void *smgr = __atomic_load_n(&g_ghost.screen_mgr, __ATOMIC_ACQUIRE);
    uint32_t any_menu = 0u;
    uint32_t overlay_active = 0u;
    uint32_t top_sid = me_screen_mgr_top_sid(smgr, &any_menu, &overlay_active);
    g_ghost.last_top_sid = top_sid;

    int32_t is_lcd = me_is_liveview_lcd_sid(top_sid);
    int32_t is_evf = me_is_liveview_evf_sid(top_sid);
    int32_t screen_lv = ((is_lcd || is_evf) && any_menu == 0u && overlay_active == 0u) ? 1 : 0;
    g_ghost.last_is_evf = is_evf ? 1u : 0u;

    /* Sony model 0x188 (0x028ecdf8 -> 0x07FDB4B8): 0=INIT, 1=BOOT, 2=REC_STILL, 3=REC_MOVIE, 4=PLAY_STILL, 5=PLAY_MOVIE, 6=THUMB */
    int32_t burst_blocked = me_dbl_is_cont_burst_mode();
    int32_t fmt_ok        = me_dbl_is_still_format_jpeg_capable();
    g_ghost.last_burst_blocked = burst_blocked ? 1u : 0u;
    int32_t mode_lv = (cur_mode == 2u && sys_mode == 2u &&
                       dcal_open == 0u && pb == 0u && susp == 0u &&
                       burst_blocked == 0 && fmt_ok != 0) ? 1 : 0;

    if (screen_lv && mode_lv) {
        g_ghost.live_frame_seq++;
    }

    int32_t want_show = (armed != 0u &&
                         ready_gen != 0u &&
                         hide_req == 0u &&
                         killed == 0u &&
                         screen_lv != 0 &&
                         mode_lv != 0) ? 1 : 0;

    uint32_t mutated = 0u;

    if (want_show) {
        if (me_ghost_lazy_init_ui(gfxeng)) {
            uint32_t rot = me_ghost_current_rot();
            uint32_t plane = me_dbl_rot_to_plane(rot);
            if (me_ghost_upload_plane_ui(plane, ready_gen)) {
                uint32_t evf_flag = (is_evf && plane == (uint32_t)ME_DBL_PLANE_LAND) ? 1u : 0u;
                if (g_ghost.bound_plane != plane ||
                    g_ghost.bound_gen != ready_gen ||
                    g_ghost.bound_evf != evf_flag) {
                    void *sprite = g_ghost.icon_obj + ME_VIEW_ICON_SPRITE_OFF;
                    float rw, rh, sw, sh;
                    if (plane == (uint32_t)ME_DBL_PLANE_LAND) {
                        rw = 640.0f;
                        sw = 640.0f;
                        sh = 480.0f;
                        /* Rear LCD 3:2 = 640x480; EVF 4:3 OLED 3:2 liveview = 640x428 */
                        rh = (evf_flag != 0u) ? 428.0f : 480.0f;
                    } else {
                        rw = 480.0f;
                        rh = 640.0f;
                        sw = 480.0f;
                        sh = 640.0f;
                    }
                    struct me_ux_vec2 pos0;
                    struct me_stella_ccolor white;
                    me_plt_vec2_init(&pos0, 0.0f, 0.0f);
                    me_plt_ccolor_init(&white, 255u, 255u, 255u, 255u);

                    me_plt_img_set_image(sprite, g_ghost.res_id[plane], ME_SET_IMAGE_FLAG);
                    me_plt_wgt_set_size(g_ghost.icon_obj, rw, rh);
                    me_plt_spr_set_rect_pos(sprite, 0u, &pos0);
                    /* 6-arg setRectSize(flag=0) enables GPE hardware scale (640x480->640x428 on EVF) */
                    me_plt_sprite_set_rect_size6(sprite, 0u, rw, rh, sw, sh, 0u);
                    me_plt_spr_set_rect_color(sprite, 0u, &white);

                    g_ghost.bound_plane = plane;
                    g_ghost.bound_gen = ready_gen;
                    g_ghost.bound_evf = evf_flag;
                    mutated = 1u;
                }
                if (g_ghost.visible == 0u) {
                    me_plt_wgt_set_mode(g_ghost.icon_obj, ME_WIDGET_MODE_SHOW);
                    g_ghost.visible = 1u;
                    mutated = 1u;
                }
            } else if (g_ghost.visible != 0u) {
                me_plt_wgt_set_mode(g_ghost.icon_obj, ME_WIDGET_MODE_HIDE);
                g_ghost.visible = 0u;
                mutated = 1u;
            }
        }
    } else if (g_ghost.init_done != 0u && g_ghost.visible != 0u) {
        me_plt_wgt_set_mode(g_ghost.icon_obj, ME_WIDGET_MODE_HIDE);
        g_ghost.visible = 0u;
        mutated = 1u;
    }

    if (mutated != 0u) {
        void *ws = me_plt_ux_wgtsys();
        if (ws != NULL)
            me_plt_ws_notify_draw(ws);
        if (gfxeng != NULL) {
            ((volatile uint8_t *)gfxeng)[0x310] = 0u;
            ((volatile uint8_t *)gfxeng)[0x32a] = 0u;
        }
    }

    return main_dcal_ui_draw_fb(gfxeng);
}

void me_dbl_set_screen_rotate_hook(void *gfxeng, uint32_t rotate) {
    __atomic_store_n(&g_ghost.rot_cached, rotate, __ATOMIC_RELAXED);
    __atomic_store_n(&g_ghost.rot_hooked, 1u, __ATOMIC_RELEASE);
    me_plt_set_screen_rotate(gfxeng, rotate);
}

/* =========================================================================
 * Cross-Module Control API (Thread-Safe / Callback-Safe)
 * ========================================================================= */
void me_dbl_ghost_set_screen_mgr(void *screen_mgr) {
    if (screen_mgr != NULL)
        __atomic_store_n(&g_ghost.screen_mgr, screen_mgr, __ATOMIC_RELEASE);
}

int32_t me_dbl_ghost_load_from_file(const char *ghost_bin_path) {
    if (ghost_bin_path == NULL || ghost_bin_path[0] == '\0')
        return ME_DBL_ERR_BAD_REQ;

    if (me_file_exists(ME_DBL_GHOST_OFF_PATH)) {
        __atomic_store_n(&g_ghost.kill_switch, 1u, __ATOMIC_RELEASE);
        me_dbl_ghost_request_hide();
        return ME_DBL_ERR_BAD_MODE;
    }
    __atomic_store_n(&g_ghost.kill_switch, 0u, __ATOMIC_RELEASE);

    int64_t fd = me_syscall4(ME_SYS_openat, ME_AT_FDCWD, (int64_t)(uintptr_t)ghost_bin_path,
                             ME_O_RDONLY | ME_O_CLOEXEC, 0);
    if (fd < 0)
        return ME_DBL_ERR_IO;

    me_dbl_ghost_hdr_t hdr;
    me_plt_memset(&hdr, 0, sizeof(hdr));
    int64_t n = me_syscall3(ME_SYS_read, fd, (int64_t)(uintptr_t)&hdr, (int64_t)sizeof(hdr));
    if (n != (int64_t)sizeof(hdr)) {
        (void)me_syscall3(ME_SYS_close, fd, 0, 0);
        return ME_DBL_ERR_TRUNCATED;
    }

    /* Verify actual on-disk/tmpfs file size BEFORE mmap to prevent SIGBUS on truncated file */
    int64_t fsz = me_syscall3(ME_SYS_lseek, fd, 0, ME_SEEK_END);
    if (fsz < (int64_t)ME_DBL_GHOST_TOTAL_BYTES) {
        (void)me_syscall3(ME_SYS_close, fd, 0, 0);
        return ME_DBL_ERR_TRUNCATED;
    }
    uint32_t actual_len = (fsz > (int64_t)0xffffffffu) ? 0xffffffffu : (uint32_t)fsz;

    int32_t vr = me_validate_ghost_hdr(&hdr, actual_len);
    if (vr != ME_DBL_OK) {
        (void)me_syscall3(ME_SYS_close, fd, 0, 0);
        return vr;
    }

    int64_t map = me_syscall6(ME_SYS_mmap, 0, (int64_t)ME_DBL_GHOST_TOTAL_BYTES,
                              ME_PROT_READ, ME_MAP_PRIVATE, fd, 0);
    (void)me_syscall3(ME_SYS_close, fd, 0, 0);
    if ((uint64_t)map > (uint64_t)-4096LL)
        return ME_DBL_ERR_NOMEM;

    return me_publish_slot((const void *)(uintptr_t)map, ME_DBL_GHOST_TOTAL_BYTES, 1u, hdr.flags);
}

int32_t me_dbl_ghost_load_from_mem(const void *buf, uint32_t len) {
    if (buf == NULL)
        return ME_DBL_ERR_BAD_REQ;
    if (__atomic_load_n(&g_ghost.kill_switch, __ATOMIC_ACQUIRE) != 0u)
        return ME_DBL_ERR_BAD_MODE;
    int32_t vr = me_validate_ghost_hdr((const me_dbl_ghost_hdr_t *)buf, len);
    if (vr != ME_DBL_OK)
        return vr;
    const me_dbl_ghost_hdr_t *hdr = (const me_dbl_ghost_hdr_t *)buf;
    return me_publish_slot(buf, len, 0u, hdr->flags);
}

void me_dbl_ghost_release_buffers(void) {
    __atomic_store_n(&g_ghost.hide_req, 1u, __ATOMIC_RELEASE);
    __atomic_store_n(&g_ghost.ghost_ready_gen, 0u, __ATOMIC_RELEASE);
    me_ghost_wake_osd();
    (void)me_unmap_slot_locked(0u);
    (void)me_unmap_slot_locked(1u);
}

void me_dbl_ghost_request_hide(void) {
    __atomic_store_n(&g_ghost.hide_req, 1u, __ATOMIC_RELEASE);
    me_ghost_wake_osd();
}

void me_dbl_ghost_set_armed(uint32_t armed) {
    uint32_t a = (armed != 0u) ? 1u : 0u;
    __atomic_store_n(&g_ghost.armed, a, __ATOMIC_RELEASE);
    if (a == 0u) {
        __atomic_store_n(&g_ghost.hide_req, 1u, __ATOMIC_RELEASE);
    }
    me_ghost_wake_osd();
}

void me_dbl_ghost_set_kill_switch(uint32_t killed) {
    uint32_t k = (killed != 0u) ? 1u : 0u;
    __atomic_store_n(&g_ghost.kill_switch, k, __ATOMIC_RELEASE);
    me_ghost_wake_osd();
}

void me_dbl_ghost_on_pb_start(void) {
    __atomic_store_n(&g_ghost.pb_active, 1u, __ATOMIC_RELEASE);
    me_ghost_wake_osd();
}

void me_dbl_ghost_on_pb_stop(void) {
    __atomic_store_n(&g_ghost.pb_active, 0u, __ATOMIC_RELEASE);
    if (__atomic_load_n(&g_ghost.armed, __ATOMIC_ACQUIRE) != 0u &&
        __atomic_load_n(&g_ghost.ghost_ready_gen, __ATOMIC_ACQUIRE) != 0u) {
        me_ghost_wake_osd();
    }
}

void me_dbl_ghost_on_suspend(void) {
    __atomic_store_n(&g_ghost.suspended, 1u, __ATOMIC_RELEASE);
    me_ghost_wake_osd();
}

void me_dbl_ghost_on_resume(void) {
    __atomic_store_n(&g_ghost.suspended, 0u, __ATOMIC_RELEASE);
    if (__atomic_load_n(&g_ghost.armed, __ATOMIC_ACQUIRE) != 0u &&
        __atomic_load_n(&g_ghost.ghost_ready_gen, __ATOMIC_ACQUIRE) != 0u) {
        me_ghost_wake_osd();
    }
}

/* =========================================================================
 * Diagnostic / Unicorn Verification Getters
 * ========================================================================= */
uint32_t me_dbl_ghost_is_visible(void) {
    return __atomic_load_n(&g_ghost.visible, __ATOMIC_ACQUIRE);
}

uint32_t me_dbl_ghost_get_state_flags(void) {
    uint32_t f = 0u;
    if (g_ghost.init_done)                                              f |= ME_DBL_GSTATE_INITIALIZED;
    if (g_ghost.z_reordered)                                            f |= ME_DBL_GSTATE_Z_REORDERED;
    if (g_ghost.hud_fallback)                                           f |= ME_DBL_GSTATE_HUD_FALLBACK;
    if (g_ghost.visible)                                                f |= ME_DBL_GSTATE_VISIBLE;
    if (__atomic_load_n(&g_ghost.armed, __ATOMIC_RELAXED))              f |= ME_DBL_GSTATE_ARMED;
    if (__atomic_load_n(&g_ghost.ghost_ready_gen, __ATOMIC_RELAXED))    f |= ME_DBL_GSTATE_PIXELS_READY;
    if (__atomic_load_n(&g_ghost.hide_req, __ATOMIC_RELAXED))           f |= ME_DBL_GSTATE_HIDE_REQ;
    if (__atomic_load_n(&g_ghost.kill_switch, __ATOMIC_RELAXED))        f |= ME_DBL_GSTATE_KILL_SWITCH;
    if (__atomic_load_n(&g_ghost.pb_active, __ATOMIC_RELAXED))          f |= ME_DBL_GSTATE_PB_ACTIVE;
    if (__atomic_load_n(&g_ghost.suspended, __ATOMIC_RELAXED))          f |= ME_DBL_GSTATE_SUSPENDED;
    if (g_ghost.last_is_evf)                                            f |= ME_DBL_GSTATE_IS_EVF;
    if (__atomic_load_n(&g_ghost.rot_hooked, __ATOMIC_RELAXED))         f |= ME_DBL_GSTATE_ROT_HOOKED;
    if (g_ghost.last_burst_blocked || me_dbl_is_cont_burst_mode())      f |= ME_DBL_GSTATE_BURST_BLOCKED;
    return f;
}

uint32_t me_dbl_ghost_get_last_plane(void) {
    return g_ghost.bound_plane;
}

uint32_t me_dbl_ghost_get_upload_count(void) {
    return g_ghost.upload_count;
}

uint32_t me_dbl_ghost_get_last_top_sid(void) {
    return g_ghost.last_top_sid;
}
