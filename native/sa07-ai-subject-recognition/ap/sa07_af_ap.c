/*
 * SA07 Hardware Dictionary AI Subject Recognition AP Bridge (Stage 1C PH[28]).
 *
 * Bridges ILCE-7M4 appFw.so (v6.19 Stage 1C) to the Apache-2.0 ported libaf.so
 * plugin (xcsilent/a7iv-video-extensions @ 9afeaf8) with zero CP modifications
 * and graceful stock fallback whenever libaf.so is absent, disabled, or fails.
 *
 * Hooks:
 *   - 0x017379B0 (.init_array[104] B 0x01731F40): cold-boot MenuDB_ctor wrapper;
 *       loads /log/libaf.so (dev override) or /usr/lib/libaf.so via PLT dlopen/dlsym
 *       and calls a7iv_plugin_init(appfw_base, &g_sa07_af_bridge) BEFORE CP reads
 *       /usr/sabin/ dictionaries (restoring /cert/af/active.state bind mounts in time).
 *   - 0x01C15C18 (BL 0x01C07D70): back-screen 7-buffer (scr7001_1001..1004) menu layout hook;
 *       invokes g_sa07_af_bridge.on_layout_clk(out) to insert "Manage AF Models" (1581)
 *       directly after Subject Detection (525) in Focus tab.
 *   - 0x01C17668 (MenuDB::ui_id_to_raw_page, previously B 0x050BBE50): unblocks SA07 AF
 *       ui_ids 1581..1586 (0x62D..0x632) into stock MAP_UI_RAW (0x01C10F20) when active,
 *       while preserving legacy 0x050BBE50 blocking for missing keys 1567..1580, 1587..1588,
 *       1590 and full fallback when inactive.
 *   - 0x0222122C (Screen 749 controller BL 0x01B32E30): cursor-sync fallback to lowest
 *       visible widget_id when hidden status row 0 (item_id 5920/5955/5990) is selected.
 *   - 0x01F02684 (ui_updater::notify): captures ui_updater* into bridge->ui_updater
 *       (+32) for immediate menu refresh after import/delete/switch.
 *   - 0x0242F2D4 (sub_242F2D4): Fn 12-tile Subject Detection icon hook (+128, orig in x4).
 *   - 0x0242F454 (sub_242F454): LiveView LCD/EVF OSD Subject Detection icon (+136, orig in x4).
 *   - 0x02E2F0F8 (sub_2E2F0F8): Switch Subject Detection 526 checkbox read (+144, orig in x1).
 *   - 0x02E35EE8 (sub_2E35EE8): Switch Subject Detection 526 checkbox save (+152, orig in x2).
 *
 * PH[28] ISA invariants:
 *   - ARMv8.0-A general-regs-only (0 LSE, 0 RCPC, 0 FP/SIMD, 0 GOT/ABS64 relocs).
 *   - Strict x29 FP-chain integrity (0 non-FP writes to x29/w29).
 *   - Zero .data / .init_array; all mutable state in PH[29] NOLOAD .bss.
 */

#include <stddef.h>
#include <stdint.h>

#define SA07_BRIDGE_MAGIC 0x5241574252494447ULL /* "RAWBRIDG" (matches raw_bridge_abi.h) */
#define SA07_RTLD_NOW     2                     /* Linux AArch64 glibc RTLD_NOW | RTLD_LOCAL */

typedef struct {
    uint64_t magic;                                                        /* +0:   "RAWBRIDG" */
    uint64_t (*on_key)(int handle, void *ev);                              /* +8 */
    void (*on_layout)(uint32_t *layout_buf);                               /* +16 */
    void (*on_set_str)(void *sprite, uint32_t id);                         /* +24 */
    void *ui_updater;                                                      /* +32:  captured ui_updater* */
    void (*on_rec_state)(void *, void *, void *, void *, void *);          /* +40 */
    void (*on_rec_dot)(void *, void *, void *, void *, void *);            /* +48 */
    void (*on_rec_time)(void *, void *, void *, void *, void *);           /* +56 */
    void (*on_rec_frame_lcd)(void *, void *);                              /* +64 */
    void (*on_rec_frame_evf)(void *, void *);                              /* +72 */
    void (*on_power_off)(void);                                            /* +80 */
    volatile uint32_t usb_ssd_locked;                                      /* +88 */
    uint32_t reserved_u32;                                                 /* +92 */
    uint64_t (*on_leaf_caution)(const void *leaf);                         /* +96 */
    void (*on_layout_clk)(uint32_t *layout_buf);                           /* +104: Manage AF Models layout */
    void (*on_set_str_clk)(void *sprite, uint32_t id);                     /* +112 */
    void (*on_cl_send_ipc)(void *msg, void (*orig)(void *));               /* +120 */
    void (*on_af_fn_icon)(void *a1, void *a2, void *a3, void *a4,
                          void (*orig)(void *, void *, void *, void *));   /* +128: 0x0242F2D4 */
    void (*on_af_osd_icon)(void *a1, void *a2, void *a3, void *a4,
                           void (*orig)(void *, void *, void *, void *));  /* +136: 0x0242F454 */
    uint32_t (*on_af_sw_get)(int idx, uint32_t (*orig)(int));              /* +144: 0x02E2F0F8 */
    void (*on_af_sw_set)(int idx, uint8_t checked,
                         void (*orig)(int, uint8_t));                      /* +152: 0x02E35EE8 */
} sa07_af_bridge_t;

_Static_assert(sizeof(sa07_af_bridge_t) == 160u, "sa07_af_bridge_t ABI size");
_Static_assert(offsetof(sa07_af_bridge_t, ui_updater) == 32u, "ui_updater offset");
_Static_assert(offsetof(sa07_af_bridge_t, on_layout_clk) == 104u, "on_layout_clk offset");
_Static_assert(offsetof(sa07_af_bridge_t, on_af_fn_icon) == 128u, "on_af_fn_icon offset");
_Static_assert(offsetof(sa07_af_bridge_t, on_af_osd_icon) == 136u, "on_af_osd_icon offset");
_Static_assert(offsetof(sa07_af_bridge_t, on_af_sw_get) == 144u, "on_af_sw_get offset");
_Static_assert(offsetof(sa07_af_bridge_t, on_af_sw_set) == 152u, "on_af_sw_set offset");

/* Linker-bound appFw.so VAs (100% PIE PC-relative via ADRP + ADD/B/BL; hidden => 0 GOT) */
#pragma GCC visibility push(hidden)
extern char sa07_appfw_image_base[];       /* 0x00000000 */
extern char sa07_sony_layout0[];           /* 0x07E31EB0: scr7001_1001_controller */
extern char sa07_sony_layout1[];           /* 0x07E39E38: scr7001_1001_presenter */
extern char sa07_sony_layout2[];           /* 0x07E41C80: scr7001_1002_controller */
extern char sa07_sony_layout3[];           /* 0x07E49C08: scr7001_1002_presenter */
extern char sa07_sony_layout4[];           /* 0x07E51A50: scr7001_1003_controller */
extern char sa07_sony_layout5[];           /* 0x07E599D8: scr7001_1003_presenter */
extern char sa07_sony_layout6[];           /* 0x07E61960: scr7001_1004_controller */

extern uint64_t sa07_native_factory_init(void);                            /* 0x01731F40 */
extern uint64_t sa07_native_factory_display(void *util, uint32_t type,
                                            uint32_t *out);                /* 0x01C07D70 */
extern int      sa07_plt_open(const char *path, int flags);                /* 0x01715170 */
extern int      sa07_plt_close(int fd);                                    /* 0x017173F0 */
extern void    *sa07_plt_dlopen(const char *path, int flags);              /* 0x01716310 */
extern void    *sa07_plt_dlsym(void *handle, const char *symbol);          /* 0x017166A0 */
extern int      sa07_plt_dlclose(void *handle);                            /* 0x01717730 */
#pragma GCC visibility pop

/* Mutable state in PH[29] NOLOAD .bss (zero-initialized at load) */
sa07_af_bridge_t g_sa07_af_bridge;
uint32_t g_sa07_af_init_done;
uint32_t g_sa07_af_active;
int32_t  g_sa07_af_last_rc;

static void sa07_bridge_clear_callbacks(sa07_af_bridge_t *br) {
    void *saved_upd = br->ui_updater;
    volatile uint64_t *q = (volatile uint64_t *)br;
    for (uint32_t i = 0u; i < (uint32_t)(sizeof(*br) / sizeof(uint64_t)); ++i) {
        q[i] = 0ULL;
    }
    br->ui_updater = saved_upd;
}

static int sa07_file_exists(const char *path) {
    int fd = sa07_plt_open(path, 0); /* O_RDONLY */
    if (fd >= 0) {
        (void)sa07_plt_close(fd);
        return 1;
    }
    return 0;
}

/*
 * 0x017379B0 (.init_array[104] B 0x01731F40):
 * Runs Sony's factory 7-map menu constructor first, then loads libaf.so and
 * invokes a7iv_plugin_init(appfw_base, &g_sa07_af_bridge) before CP boots SA07.
 */
uint64_t sa07_af_boot_init(void) {
    uint64_t res = sa07_native_factory_init();
    if (g_sa07_af_init_done != 0u) {
        return res;
    }
    g_sa07_af_init_done = 1u;

    /* Respect external read-only kill switches on /log */
    if (sa07_file_exists("/log/disable_plugins") || sa07_file_exists("/log/disable_af")) {
        g_sa07_af_last_rc = -1;
        return res;
    }

    /* Dev override /log/libaf.so takes strict precedence (never silently fall back if present) */
    const char *so_path = "/usr/lib/libaf.so";
    if (sa07_file_exists("/log/libaf.so")) {
        so_path = "/log/libaf.so";
    }

    void *handle = sa07_plt_dlopen(so_path, SA07_RTLD_NOW);
    if (handle == (void *)0) {
        g_sa07_af_last_rc = -2;
        return res;
    }

    void *sym = sa07_plt_dlsym(handle, "a7iv_plugin_init");
    if (sym == (void *)0) {
        (void)sa07_plt_dlclose(handle);
        g_sa07_af_last_rc = -3;
        return res;
    }

    sa07_bridge_clear_callbacks(&g_sa07_af_bridge);
    g_sa07_af_bridge.magic = SA07_BRIDGE_MAGIC;

    uintptr_t appfw_base = (uintptr_t)&sa07_appfw_image_base[0];
    typedef int (*sa07_plugin_init_fn)(uintptr_t, void *);
    sa07_plugin_init_fn init_fn = (sa07_plugin_init_fn)sym;
    int rc = init_fn(appfw_base, (void *)&g_sa07_af_bridge);
    g_sa07_af_last_rc = (int32_t)rc;
    if (rc != 0) {
        /* Graceful stock fallback: clear all callback slots */
        sa07_bridge_clear_callbacks(&g_sa07_af_bridge);
        g_sa07_af_active = 0u;
    } else {
        g_sa07_af_active = 1u;
    }
    return res;
}

/*
 * [M6] Warm-Suspend / Power-Off quiesce hook for SA07 libaf.so.
 * Called from me_dbl_quiesce_for_power_off() / usb_power_off_run_hook() before
 * USB-SSD suspend and stock sequence_power_off::run.
 */
__attribute__((visibility("default")))
void sa07_af_quiesce_for_power_off(void) {
    void (*cb)(void) = __atomic_load_n(&g_sa07_af_bridge.on_power_off, __ATOMIC_ACQUIRE);
    if (cb != (void (*)(void))0) {
        cb();
    }
}

/*
 * 0x01C15C18 (BL 0x01C07D70):
 * After Sony fills one of the 7 back-screen scr7001_1001..1004 layout buffers
 * (type == 0), invoke libaf.so's on_layout_clk callback to insert
 * "Manage AF Models" (ui_id=1581).
 */
uint64_t sa07_af_display_hook(void *util, uint32_t type, uint32_t *out) {
    uint64_t res = sa07_native_factory_display(util, type, out);
    if (type == 0u && out != (uint32_t *)0) {
        void (*on_layout)(uint32_t *) = g_sa07_af_bridge.on_layout_clk;
        if (on_layout != (void (*)(uint32_t *))0 &&
            (out == (uint32_t *)&sa07_sony_layout0[0] ||
             out == (uint32_t *)&sa07_sony_layout1[0] ||
             out == (uint32_t *)&sa07_sony_layout2[0] ||
             out == (uint32_t *)&sa07_sony_layout3[0] ||
             out == (uint32_t *)&sa07_sony_layout4[0] ||
             out == (uint32_t *)&sa07_sony_layout5[0] ||
             out == (uint32_t *)&sa07_sony_layout6[0])) {
            on_layout(out);
        }
    }
    return res;
}

/*
 * Exact register-contract assembly trampolines (0 LSE, 0 RCPC, 0 FP/SIMD, 0 x29 writes).
 * Uses adrp + add :lo12:g_sa07_af_bridge + ldr/str [x16, #off] so any BSS alignment works.
 */
__asm__(
    ".section .text.sa07_af_trampolines,\"ax\",@progbits\n"
    ".balign 4\n"

    /* 0x01F02684 (ui_updater::notify): capture x0 -> bridge->ui_updater (+32), clobbers x16 only. */
    ".global sa07_af_ui_notify_hook\n"
    ".hidden sa07_af_ui_notify_hook\n"
    ".type sa07_af_ui_notify_hook, %function\n"
    "sa07_af_ui_notify_hook:\n"
    "  adrp x16, g_sa07_af_bridge\n"
    "  add  x16, x16, :lo12:g_sa07_af_bridge\n"
    "  str  x0, [x16, #32]\n"
    "  stp  x29, x30, [sp, #-0x30]!\n"
    "  b    sa07_native_ui_notify_cont\n"
    ".size sa07_af_ui_notify_hook, . - sa07_af_ui_notify_hook\n"

    /* 0x0242F2D4 (sub_242F2D4 Fn 12-tile AF icon): tail-call bridge+128 with orig in x4. */
    ".global sa07_af_fn_icon_hook\n"
    ".hidden sa07_af_fn_icon_hook\n"
    ".type sa07_af_fn_icon_hook, %function\n"
    "sa07_af_fn_icon_hook:\n"
    "  adrp x16, g_sa07_af_bridge\n"
    "  add  x16, x16, :lo12:g_sa07_af_bridge\n"
    "  ldr  x16, [x16, #128]\n"
    "  cbz  x16, 1f\n"
    "  adr  x4, 1f\n"
    "  br   x16\n"
    "1:\n"
    "  mov  w0, #-1\n"
    "  b    sa07_native_af_fn_icon_cont\n"
    ".size sa07_af_fn_icon_hook, . - sa07_af_fn_icon_hook\n"

    /* 0x0242F454 (sub_242F454 LiveView LCD/EVF OSD AF icon): tail-call bridge+136 with orig in x4. */
    ".global sa07_af_osd_icon_hook\n"
    ".hidden sa07_af_osd_icon_hook\n"
    ".type sa07_af_osd_icon_hook, %function\n"
    "sa07_af_osd_icon_hook:\n"
    "  adrp x16, g_sa07_af_bridge\n"
    "  add  x16, x16, :lo12:g_sa07_af_bridge\n"
    "  ldr  x16, [x16, #136]\n"
    "  cbz  x16, 1f\n"
    "  adr  x4, 1f\n"
    "  br   x16\n"
    "1:\n"
    "  mov  w0, #-1\n"
    "  b    sa07_native_af_osd_icon_cont\n"
    ".size sa07_af_osd_icon_hook, . - sa07_af_osd_icon_hook\n"

    /* 0x02E2F0F8 (sub_2E2F0F8 Switch 526 checkbox read): tail-call bridge+144 with orig in x1. */
    ".global sa07_af_sw_get_hook\n"
    ".hidden sa07_af_sw_get_hook\n"
    ".type sa07_af_sw_get_hook, %function\n"
    "sa07_af_sw_get_hook:\n"
    "  adrp x16, g_sa07_af_bridge\n"
    "  add  x16, x16, :lo12:g_sa07_af_bridge\n"
    "  ldr  x16, [x16, #144]\n"
    "  cbz  x16, 1f\n"
    "  adr  x1, 1f\n"
    "  br   x16\n"
    "1:\n"
    "  stp  x29, x30, [sp, #-0x30]!\n"
    "  b    sa07_native_af_sw_get_cont\n"
    ".size sa07_af_sw_get_hook, . - sa07_af_sw_get_hook\n"

    /* 0x02E35EE8 (sub_2E35EE8 Switch 526 checkbox save): tail-call bridge+152 with orig in x2. */
    ".global sa07_af_sw_set_hook\n"
    ".hidden sa07_af_sw_set_hook\n"
    ".type sa07_af_sw_set_hook, %function\n"
    "sa07_af_sw_set_hook:\n"
    "  adrp x16, g_sa07_af_bridge\n"
    "  add  x16, x16, :lo12:g_sa07_af_bridge\n"
    "  ldr  x16, [x16, #152]\n"
    "  cbz  x16, 1f\n"
    "  adr  x2, 1f\n"
    "  br   x16\n"
    "1:\n"
    "  stp  x29, x30, [sp, #-0x90]!\n"
    "  b    sa07_native_af_sw_set_cont\n"
    ".size sa07_af_sw_set_hook, . - sa07_af_sw_set_hook\n"

    /* 0x01C17668 (MenuDB::ui_id_to_raw_page, previously B 0x050BBE50):
     * Legacy LUT 0x050BBE50 maps 1567..1588 & 1590 -> 0x636 (UNRESOLVED), which blocked
     * SA07 AF ui_ids 1581..1586 (0x62D..0x632). When g_sa07_af_active != 0 and w0 is in
     * 1581..1586, execute displaced prologue and enter stock MAP_UI_RAW (0x01C1766C);
     * otherwise chain to 0x050BBE50. Clobbers x16 and NZCV only (matching 0x050BBE50). */
    ".global sa07_af_ui_to_raw_hook\n"
    ".hidden sa07_af_ui_to_raw_hook\n"
    ".type sa07_af_ui_to_raw_hook, %function\n"
    "sa07_af_ui_to_raw_hook:\n"
    "  sub  w16, w0, #1581\n"
    "  cmp  w16, #5\n"
    "  b.hi 1f\n"
    "  adrp x16, g_sa07_af_active\n"
    "  ldr  w16, [x16, :lo12:g_sa07_af_active]\n"
    "  cbz  w16, 1f\n"
    "  stp  x29, x30, [sp, #-0x20]!\n"
    "  b    sa07_native_ui_to_raw_cont\n"
    "1:\n"
    "  b    sa07_legacy_ui_to_raw_050bbe50\n"
    ".size sa07_af_ui_to_raw_hook, . - sa07_af_ui_to_raw_hook\n"

    /* 0x0222122C (Screen 749 controller BL 0x01B32E30):
     * SA07 Screen 749 pages (1583/1584/1586) select hidden row 0 (5920/5955/5990).
     * When active and w1 is 5920, 5955, or 5990, match exact or fall back to the
     * lowest widget_id node in [x0+0x80] and tail-call 0x01B32DE4; otherwise chain
     * directly to stock 0x01B32E30. */
    ".global sa07_af_ctrl_select_hook\n"
    ".hidden sa07_af_ctrl_select_hook\n"
    ".type sa07_af_ctrl_select_hook, %function\n"
    "sa07_af_ctrl_select_hook:\n"
    "  adrp x16, g_sa07_af_active\n"
    "  ldr  w16, [x16, :lo12:g_sa07_af_active]\n"
    "  cbz  w16, 4f\n"
    "  mov  w16, #5920\n"
    "  cmp  w1, w16\n"
    "  b.eq 0f\n"
    "  mov  w16, #5955\n"
    "  cmp  w1, w16\n"
    "  b.eq 0f\n"
    "  mov  w16, #5990\n"
    "  cmp  w1, w16\n"
    "  b.ne 4f\n"
    "0:\n"
    "  ldr  x2, [x0, #0x80]\n"
    "  cbz  x2, 3f\n"
    "  mov  x3, x2\n"
    "  ldr  w5, [x2, #8]\n"
    "1:\n"
    "  ldr  w4, [x2, #12]\n"
    "  cmp  w4, w1\n"
    "  b.eq 2f\n"
    "  ldr  w4, [x2, #8]\n"
    "  cmp  w4, w5\n"
    "  b.hs 5f\n"
    "  mov  w5, w4\n"
    "  mov  x3, x2\n"
    "5:\n"
    "  ldr  x2, [x2]\n"
    "  cbnz x2, 1b\n"
    "  mov  x2, x3\n"
    "2:\n"
    "  ldr  w1, [x2, #8]\n"
    "  b    sa07_native_set_cursor\n"
    "3:\n"
    "  ret\n"
    "4:\n"
    "  b    sa07_native_ctrl_select\n"
    ".size sa07_af_ctrl_select_hook, . - sa07_af_ctrl_select_hook\n"

    ".previous\n"
);
