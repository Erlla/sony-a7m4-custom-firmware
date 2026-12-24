/*
 * Main 6.15: In-Camera Visual LCD Color Calibration Workbench (ZVE10-Plugin B1 Transparent Style).
 *
 * Features:
 *   - Native Setup Menu entry (Setup -> Finder/Monitor, MID 0x42c):
 *       * "Start Calibration" / "开始调色" -> closes Main Menu & launches transparent B1 workbench
 *         over the current Playback photo or Live View (ZERO physical buttons occupied).
 *       * "Reset to Stock" / "恢复出厂色彩" -> deletes /setting/dcal.bin & resets LCD to stock.
 *   - Transparent B1 Workbench Geometry (640x480 virtual OSD, >70% photo unobstructed; >90% during Drag-to-Peek):
 *       * Top Bar (y=0..56, black alpha=68, 5 slots):
 *           < 校色  |  ■ 开/关  |  预设 ▼  |  ■ 配置文件  |  按住对比原色
 *       * Drop-down Preset Drawer (y=56..108, black alpha=119):
 *           6 presets (自定义 / D65标准 / 苹果风 / 冷白 / 高对比 / 低饱和), tap photo to dismiss.
 *       * Horizontal Physical-Wheel Ruler Bar (y=390..430, black alpha=119, always visible):
 *           Left [Param +Val] (tap to zero) | Center rolling tick ruler (9px/step, drag=wheel + Drag-to-Peek,
 *           tap L/R=-1/+1) | Right [重置] button.
 *       * Bottom 8-Parameter Dock (y=430..480, black alpha=119, 8 x 80px cells):
 *           色温 / 色调 / 饱和 / 对比 / 伽马 / 红 / 绿 / 蓝 (all -50..+50, non-zero amber dot).
 *   - Dual Input (Touch + All 4 Hardware Dials + D-Pad / OK / Delete / MENU / PLAY).
 *   - Lock-free atomic rendering via libObj.so PRE_TRAMP (0x0f3d8c) + handshake-safe PUSH_TRAMP (0x242790)
 *     with 1-shot skip_next_pre_present and zero-ghosting transparent band clearing.
 *   - Pure integer fixed-point math (-mgeneral-regs-only, ZERO heap, ZERO AArch64 pointer relocations).
 *   - Auto-saves atomically to /setting/dcal.bin (712 B 'DCL2' + CRC32 + backward-compatible UI metadata).
 */
#include "dcal_common.h"
#include "dcal_cjk_font.h"
#include <stddef.h>
#include <stdint.h>

/* Sony appFw.so PLT & stock bindings (resolved in build_unified_ap.py linker script) */
extern const volatile uint32_t *native_mode(void);
extern const volatile uint32_t *native_language_get(void);
extern void    *dcal_ui_gfxeng_plt(void);
extern int32_t  dcal_ui_draw_fb_plt(void *gfxeng);
extern int32_t  dcal_ui_bmp_get_rect_plt(void *bmp, const int16_t **out_rect);
extern int32_t  dcal_ui_bmp_get_fmt_plt(void *bmp, uint32_t *out_fmt);
extern int32_t  dcal_ui_bmp_get_size_plt(void *bmp, uint64_t *out_size);
extern int32_t  dcal_ui_bmp_wlock_plt(void *bmp, int32_t timeout, void **out_bits);
extern int32_t  dcal_ui_bmp_wunlock_plt(void *bmp);
extern int32_t  dcal_ui_bmp_rlock_plt(void *bmp, int32_t timeout, void **out_bits);
extern int32_t  dcal_ui_bmp_runlock_plt(void *bmp);
extern void     dcal_ui_post_mouse_move_plt(void *ws, uint32_t id, int32_t x, int32_t y, const void *msec);
extern void     dcal_ui_post_mouse_press_plt(void *ws, uint32_t id, uint32_t btn, const void *msec);
extern void     dcal_ui_post_mouse_rel_plt(void *ws, uint32_t id, uint32_t btn, const void *msec);
extern int32_t  dcal_ui_reg_draw_comp_plt(int32_t (*cb)(void *, void *), uint64_t magic);
extern volatile uint32_t dcal_ui_draw_state_var; /* appFw.so + 0x05a5d7f8: 0=immediate draw, 3=idle */
extern uint32_t dcal_ui_dispatch_event_orig(void *screen_mgr, void *ev, uint32_t w2, uint32_t w3);
extern void     dcal_ui_post_touch_orig(void *screen_mgr, void *arg1);

#define DCAL_PRE_PRESENT_MAGIC UINT64_C(0x4443414C50524531) /* "DCALPRE1" */
#define DCAL_FAST_PUSH_MAGIC   UINT64_C(0x4443414C50555348) /* "DCALPUSH" */

/* Bridge mailbox API in src/ap_dcal_bridge.c */
extern void     ap_dcal_stage0_enable(void);
extern int      ap_dcal_bridge_get_loaded(dcal_file_t *out);
extern uint32_t ap_dcal_bridge_sd_probe_seq(void);
extern int      ap_dcal_bridge_get_sd_profile(dcal_file_t *out, uint32_t *out_probe_seq, uint32_t *out_import_gen);
extern void     ap_dcal_bridge_request_sd_probe(void);
extern uint32_t ap_dcal_bridge_post_live(const dcal_file_t *f, uint32_t dirty_mask);
extern uint32_t ap_dcal_bridge_post_save(const dcal_file_t *f);
extern uint32_t ap_dcal_bridge_post_reset(void);

/* Canonical Sony A7M4 EVENT_INPUT_* IDs */
#define EV_UP_ON           0x02010000u
#define EV_UP_OFF          0x02010001u
#define EV_UP_REP          0x02010002u
#define EV_DOWN_ON         0x02010003u
#define EV_DOWN_OFF        0x02010004u
#define EV_DOWN_REP        0x02010005u
#define EV_LEFT_ON         0x02010006u
#define EV_LEFT_OFF        0x02010007u
#define EV_LEFT_REP        0x02010008u
#define EV_RIGHT_ON        0x02010009u
#define EV_RIGHT_OFF       0x0201000au
#define EV_RIGHT_REP       0x0201000bu
#define EV_ENTER_ON        0x0201000cu
#define EV_ENTER_OFF       0x0201000du
#define EV_ENTER_REP       0x0201000eu
#define EV_MENU_ON         0x0201000fu
#define EV_MENU_OFF        0x02010010u
#define EV_MULTI_UP_ON     0x02010011u
#define EV_MULTI_UP_OFF    0x02010012u
#define EV_MULTI_UP_REP    0x02010013u
#define EV_MULTI_DOWN_ON   0x02010014u
#define EV_MULTI_DOWN_OFF  0x02010015u
#define EV_MULTI_DOWN_REP  0x02010016u
#define EV_MULTI_LEFT_ON   0x02010017u
#define EV_MULTI_LEFT_OFF  0x02010018u
#define EV_MULTI_LEFT_REP  0x02010019u
#define EV_MULTI_RIGHT_ON  0x0201001au
#define EV_MULTI_RIGHT_OFF 0x0201001bu
#define EV_MULTI_RIGHT_REP 0x0201001cu
#define EV_MULTI_ENTER_ON  0x0201001du
#define EV_MULTI_ENTER_OFF 0x0201001eu
#define EV_MULTI_ENTER_REP 0x0201001fu
#define EV_FN_ON           0x02020000u
#define EV_PLAY_ON         0x02020003u
#define EV_PLAY_OFF        0x02020004u
#define EV_DELETE_ON       0x02030000u
#define EV_DELETE_OFF      0x02030001u
#define EV_DELETE_REP      0x02030002u
#define EV_WHEEL_R         0x02050000u
#define EV_WHEEL_L         0x02050001u
#define EV_WHEEL2_R        0x02050002u
#define EV_WHEEL2_L        0x02050003u
#define EV_WHEEL3_R        0x02050004u
#define EV_WHEEL3_L        0x02050005u
#define EV_WHEEL2_SUB_R    0x02050006u
#define EV_WHEEL2_SUB_L    0x02050007u
#define EV_STILL_SHOOT_ON  0x02060002u
#define EV_KEY_SHUTTER_ON  0x02060004u
#define EV_CUSTOM_MOVIE_ON 0x02060006u
#define EV_CAP_ON          0x02070000u /* Physical Half-Shutter S1 press */
#define EV_POWER_ON        0x020f0004u
#define EV_POWER_OFF       0x020f0005u
#define EV_S1_S2_ON        0x020f00fcu
#define EV_STARTSTOP_ON    0x02150012u /* Physical Movie REC button */
#define EV_AFON_ON         0x0215001au /* Physical AF-ON button */
#define EV_CUSTOM_AFON_ON  0x02170010u
#define EV_MODE_DIAL       0x02240000u
#define EV_EXP_MODE_ON     0x02240001u

/* Language IDs from A7M4 PRM 0x75b (native_language_get @ 0x28f9634) */
#define LANG_EN            0u
#define LANG_SC            1u  /* raw == 25: 简体中文 */
#define LANG_TC            2u  /* raw == 24: 繁體中文 */

/* 8 ZVE10-Plugin B1 calibration parameters (all -50..+50) */
#define UI_P_TEMP          0
#define UI_P_TINT          1
#define UI_P_SAT           2
#define UI_P_CONTRAST      3
#define UI_P_GAMMA         4
#define UI_P_R             5
#define UI_P_G             6
#define UI_P_B             7
#define UI_PARAMS          8
#define UI_PARAM_MIN     (-50)
#define UI_PARAM_MAX       50

/* 6 ZVE10-Plugin built-in presets */
#define UI_PRESET_CUSTOM   0u
#define UI_PRESETS         6u

/* Focus zones for hardware button navigation */
#define FOCUS_DOCK         0u  /* Bottom 8 params (0..7) + Reset (8) */
#define FOCUS_TOP          1u  /* Top 5 slots: 0=Back, 1=On/Off, 2=Preset, 3=Profile, 4=Compare */
#define FOCUS_DRAWER       2u  /* Preset Drawer 6 cells (0..5) */

#define TOP_BACK           0u
#define TOP_TOGGLE         1u
#define TOP_PRESET         2u
#define TOP_PROFILE        3u
#define TOP_COMPARE        4u
#define TOP_SLOTS          5u

/* Touch interaction modes */
#define TOUCH_NONE         0u
#define TOUCH_RULER        1u
#define TOUCH_COMPARE      2u

/* Virtual 640x480 B1 Workbench Geometry */
#define UI_VW              640
#define UI_VH              480
#define TOP_Y0             0
#define TOP_Y1             56
#define TOP_X_BACK_END     104
#define TOP_X_TOGGLE_END   184
#define TOP_X_PRESET_END   316
#define TOP_X_PROFILE_END  464
#define DRAWER_Y0          56
#define DRAWER_Y1          108
#define RULER_Y0           390
#define RULER_Y1           430
#define RULER_VAL_X1       164
#define RULER_X0           166
#define RULER_X1           502
#define RULER_CX           334
#define RULER_STEP_PX      9
#define RULER_PEEK_DX      6
#define RULER_RST_X0       504
#define DOCK_Y0            430
#define DOCK_Y1            480
#define DOCK_CELL_W        80

typedef struct {
    uint32_t open;
    uint32_t pre_present_registered;
    uint32_t skip_next_pre_present;   /* Main 6.15: 1-shot skip for PRE_TRAMP invoked inside 0x0f3d10 */
    uint32_t lang;                    /* Cached UI language (LANG_EN/SC/TC) */
    uint32_t pending_open;            /* 1 = menu requested open, >=2 = waiting for Menu close */
    uint32_t need_menu_close_retry;   /* Retry flag dispatched ONLY outside draw_fb */
    uint32_t in_synthetic_dispatch;   /* Re-entrancy guard for synthetic 376-byte key dispatch */
    uint32_t menu_reset_just_clicked; /* Prevents follow-up commit(0xca3) from opening after Reset */
    uint32_t open_mode;               /* *native_mode() at workbench open */
    uint32_t swallow_key_off;         /* Swallow matching MENU_OFF / PLAY_OFF after closing */
    uint32_t focus_zone;              /* FOCUS_DOCK / FOCUS_TOP / FOCUS_DRAWER */
    int32_t  param_sel;               /* Active calibration parameter 0..7 */
    uint32_t dock_on_reset;           /* 1 when FOCUS_DOCK highlight is on Ruler [重置] */
    uint32_t top_sel;                 /* Focused top slot 0..4 when FOCUS_TOP */
    uint32_t drawer_open;             /* 1 when Preset Drawer (y=56..108) is visible */
    uint32_t drawer_sel;              /* Focused preset cell 0..5 when FOCUS_DRAWER */
    uint32_t preset_idx;              /* Active preset 0..5 (0 = Custom) */
    int32_t  val[UI_PARAMS];          /* Displayed Temp, Tint, Sat, Contrast, Gamma, R, G, B (-50..+50) */
    uint32_t bypass;                  /* 0 = calibration ON (开), 1 = calibration OFF (关) */
    uint32_t hold_bypass;             /* Temporary raw comparison (按住对比原色 / Delete toggle) */
    uint32_t peeking;                 /* Drag-to-Peek: hides Top Bar, Drawer, Bottom Dock */
    uint32_t unsaved;                 /* 1 when modified since last load/save/reset */
    /* SD Calibration Profile status & loss-free base composition */
    uint32_t       has_sd_profile;        /* 1 if valid SD calibration profile is available */
    uint32_t       profile_modified;      /* 0 = matches SD profile (GREEN), 1 = OFF/modified/absent (RED) */
    uint32_t       profile_off;           /* 1 = user explicitly toggled SD profile OFF via 配置文件 */
    uint32_t       user_modified;         /* 1 = user edited sliders / preset / turned OFF away from SD profile */
    uint32_t       use_base_profile;      /* 1 = compose (val[i] - base_val[i]) deltas on top of base_lcd */
    uint32_t       pending_profile_apply; /* 1 = re-probe triggered by clicking 配置文件 while RED */
    uint32_t       sd_seen_probe_seq;     /* Last observed bridge SD probe sequence */
    uint32_t       sd_seen_import_gen;    /* Last observed bridge fresh SD import generation */
    int32_t        base_val[UI_PARAMS];   /* Decomposed slider baseline matching unmodified base_lcd */
    dcal_profile_t base_lcd;              /* Exact baseline LCD profile for loss-free manual tweaks */
    dcal_file_t    sd_profile;            /* Cached pristine SD calibration profile */
    void          *gfxeng;                /* Cached GraphicsEngine* for worker-safe UI wakeup */
    void          *screen_mgr;            /* Cached ScreenManager* for Menu-open check & closing */
    /* Touch state */
    uint32_t touch_down;
    uint32_t touch_id;
    uint32_t touch_mode;              /* TOUCH_NONE / TOUCH_RULER / TOUCH_COMPARE */
    int32_t  touch_x;
    int32_t  touch_y;
    int32_t  drag_start_x;
    int32_t  drag_last_x;
    int32_t  drag_accum_px;
    uint32_t drag_moved;
    uint32_t swallow_rel;
    uint32_t swallow_id;
    /* Double-buffer middle-region sync cache for < 2 ms DCALPUSH Off<->On swaps */
    uint32_t mid_sync_valid;
    void    *mid_sync_a;
    void    *mid_sync_b;
    /* Reusable file builder & 376-byte ScreenManager event buffer (BSS, zero stack bloat) */
    dcal_file_t work_file;
    uint32_t synthetic_ev[94];
} dcal_ui_state_t;

static dcal_ui_state_t g_ui;

/* Exact ZVE10-Plugin preset parameter values: {TEMP, TINT, SAT, CONTRAST, GAMMA, R, G, B} */
static const int8_t ui_preset_vals[UI_PRESETS][UI_PARAMS] = {
    {   0,  0,   0,  0, 0, 0, 0, 0 }, /* 0: Custom */
    {   6,  2,   0,  2, 0, 0, 0, 0 }, /* 1: D65 Std */
    {  10,  3,   5,  4, 4, 0, 0, 0 }, /* 2: Apple P3 */
    {  -8,  0,   4,  6, 2, 0, 0, 0 }, /* 3: Cool */
    {   2,  0,   6, 12, 5, 0, 0, 0 }, /* 4: Hi-Con */
    {   0,  0, -14,  2, 0, 0, 0, 0 }, /* 5: Low-Sat */
};

/* 2D char arrays -> ZERO AArch64 pointer relocations! */
static const char ui_param_lbl_en[UI_PARAMS][5] = {
    "TEMP", "TINT", "SAT", "CON", "GAM", "R", "G", "B"
};
static const char ui_param_lbl_sc[UI_PARAMS][8] = {
    "\xe8\x89\xb2\xe6\xb8\xa9", "\xe8\x89\xb2\xe8\xb0\x83",
    "\xe9\xa5\xb1\xe5\x92\x8c", "\xe5\xaf\xb9\xe6\xaf\x94",
    "\xe4\xbc\xbd\xe9\xa9\xac", "\xe7\xba\xa2", "\xe7\xbb\xbf", "\xe8\x93\x9d"
};
static const char ui_param_lbl_tc[UI_PARAMS][8] = {
    "\xe8\x89\xb2\xe6\xba\xab", "\xe8\x89\xb2\xe8\xaa\xbf",
    "\xe9\xa3\xbd\xe5\x92\x8c", "\xe5\xb0\x8d\xe6\xaf\x94",
    "\xe4\xbc\xbd\xe7\x91\xaa", "\xe7\xb4\x85", "\xe7\xb6\xa0", "\xe8\x97\x8d"
};

static const char ui_preset_lbl_en[UI_PRESETS][8] = {
    "CUSTOM", "D65", "APPLE", "COOL", "HI-CON", "LO-SAT"
};
static const char ui_preset_lbl_sc[UI_PRESETS][12] = {
    "\xe8\x87\xaa\xe5\xae\x9a\xe4\xb9\x89",
    "D65\xe6\xa0\x87\xe5\x87\x86",
    "\xe8\x8b\xb9\xe6\x9e\x9c\xe9\xa3\x8e",
    "\xe5\x86\xb7\xe7\x99\xbd",
    "\xe9\xab\x98\xe5\xaf\xb9\xe6\xaf\x94",
    "\xe4\xbd\x8e\xe9\xa5\xb1\xe5\x92\x8c"
};
static const char ui_preset_lbl_tc[UI_PRESETS][12] = {
    "\xe8\x87\xaa\xe8\xa8\x82",
    "D65\xe6\xa8\x99\xe6\xba\x96",
    "\xe8\x98\x8b\xe6\x9e\x9c\xe9\xa2\xa8",
    "\xe5\x86\xb7\xe7\x99\xbd",
    "\xe9\xab\x98\xe5\xb0\x8d\xe6\xaf\x94",
    "\xe4\xbd\x8e\xe9\xa3\xbd\xe5\x92\x8c"
};

/* Compact 5x7 uppercase + digit + symbol bitmap font (5 columns, bit0=top..bit6=bottom) */
static const uint8_t font5x7_az[26][5] = {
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
static const uint8_t font5x7_09[10][5] = {
    {0x3E,0x51,0x49,0x45,0x3E}, /* 0 */
    {0x00,0x42,0x7F,0x40,0x00}, /* 1 */
    {0x42,0x61,0x51,0x49,0x46}, /* 2 */
    {0x21,0x41,0x45,0x4B,0x31}, /* 3 */
    {0x18,0x14,0x12,0x7F,0x10}, /* 4 */
    {0x27,0x45,0x45,0x45,0x39}, /* 5 */
    {0x3C,0x4A,0x49,0x49,0x30}, /* 6 */
    {0x01,0x71,0x09,0x05,0x03}, /* 7 */
    {0x36,0x49,0x49,0x49,0x36}, /* 8 */
    {0x06,0x49,0x49,0x29,0x1E}, /* 9 */
};

static void font_glyph(char ch, uint8_t out[5]) {
    if (ch >= 'a' && ch <= 'z') ch = (char)(ch - 'a' + 'A');
    if (ch >= 'A' && ch <= 'Z') {
        const uint8_t *g = font5x7_az[(unsigned)(ch - 'A')];
        for (int i = 0; i < 5; i++) out[i] = g[i];
        return;
    }
    if (ch >= '0' && ch <= '9') {
        const uint8_t *g = font5x7_09[(unsigned)(ch - '0')];
        for (int i = 0; i < 5; i++) out[i] = g[i];
        return;
    }
    for (int i = 0; i < 5; i++) out[i] = 0u;
    switch (ch) {
    case '+': out[0]=0x08; out[1]=0x08; out[2]=0x3E; out[3]=0x08; out[4]=0x08; break;
    case '-': out[0]=0x08; out[1]=0x08; out[2]=0x08; out[3]=0x08; out[4]=0x08; break;
    case ':': out[2]=0x36; break;
    case '<': out[0]=0x08; out[1]=0x14; out[2]=0x22; out[3]=0x41; break;
    default: break;
    }
}

/* ============================================================================
 * Pure Integer Fixed-Point Calibration Math (8 Params, LCD-Only, -mgeneral-regs-only)
 * ============================================================================ */

static int32_t clamp_i32(int32_t v, int32_t lo, int32_t hi) {
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

static int32_t div_round_i64(int64_t num, int64_t den) {
    if (den <= 0) return 0;
    if (num >= 0) return (int32_t)((num + (den >> 1)) / den);
    return (int32_t)(-(((-num) + (den >> 1)) / den));
}

/* Exact pure-integer inverse decomposition of an arbitrary LCD calibration profile (gain + 3x3 MTX2 +
 * 49x3 DIRECT or SCALE gamma LUT) into the 8 UI workbench sliders [-50..+50], inverting our own
 * forward math in ui_build_file_from_state() with ZERO floating-point instructions (-mgeneral-regs-only).
 * Used ONLY to populate displayed base_val[0..7]; unmodified profiles still push 100% bit-exact base_lcd. */
static void ui_decompose_lcd_to_vals(const dcal_profile_t *p, int32_t out_val[UI_PARAMS]) {
    for (int i = 0; i < UI_PARAMS; i++)
        out_val[i] = 0;
    if (!p)
        return;

    /* 1. Gain Q8 (256=1.0x) -> orthogonal (TEMP, TINT) chromaticity + per-channel (R, G, B) residual:
     *    dr =  2*temp +   tint + 2*rg
     *    dg =         - 2*tint + 2*gg
     *    db = -2*temp +   tint + 2*bg */
    if (p->flags & DCAL_F_GAIN) {
        int32_t g[3];
        for (int c = 0; c < 3; c++) {
            int32_t v = (int32_t)p->gain_q8[c];
            g[c] = (v >= 1 && v <= 512) ? v : 256;
        }
        int32_t dr = g[0] - 256;
        int32_t dg = g[1] - 256;
        int32_t db = g[2] - 256;
        int32_t temp = clamp_i32(div_round_i64((int64_t)(dr - db), 4), UI_PARAM_MIN, UI_PARAM_MAX);
        int32_t tint = clamp_i32(div_round_i64((int64_t)((dr + db) - 2 * dg), 6), UI_PARAM_MIN, UI_PARAM_MAX);
        int32_t rg   = clamp_i32(div_round_i64((int64_t)(dr - (temp * 2 + tint)), 2), UI_PARAM_MIN, UI_PARAM_MAX);
        int32_t gg   = clamp_i32(div_round_i64((int64_t)(dg - (-tint * 2)), 2), UI_PARAM_MIN, UI_PARAM_MAX);
        int32_t bg   = clamp_i32(div_round_i64((int64_t)(db - (-temp * 2 + tint)), 2), UI_PARAM_MIN, UI_PARAM_MAX);
        out_val[UI_P_TEMP] = temp;
        out_val[UI_P_TINT] = tint;
        out_val[UI_P_R]    = rg;
        out_val[UI_P_G]    = gg;
        out_val[UI_P_B]    = bg;
    }

    /* 2. 3x3 MTX2 Q9 (512=1.0x) -> Saturation via row-sum-normalized chromatic trace:
     *    For M = k*(s*I + (1-s)*1*w^T), trace(M) = k*(1 + 2*s) and rsum = sum(M) = 3*k,
     *    so (s_q9 - 512) / 10 = (trace - rsum) * 384 / (5 * rsum) (exact (trace - 1536)/20 when rsum=1536). */
    if (p->flags & DCAL_F_MTX2) {
        int64_t rsum = 0;
        for (int i = 0; i < 9; i++)
            rsum += (int64_t)p->mtx2[i];
        if (rsum >= 192) {
            int64_t trace = (int64_t)p->mtx2[0] + (int64_t)p->mtx2[4] + (int64_t)p->mtx2[8];
            out_val[UI_P_SAT] = clamp_i32(div_round_i64((trace - rsum) * 384, 5 * rsum),
                                          UI_PARAM_MIN, UI_PARAM_MAX);
        }
    }

    /* 3. 49x3 Gamma LUT (DIRECT 11-bit or Q10 SCALE) -> orthogonal least-squares projection onto:
     *    gam_delta(i) = (3/100) * gam * w(i)          [even on i=1..39, sum(w^2) = 3,413,332]
     *    con_delta(i) = (1/800) * con * (i-20) * w(i) [odd  on i=1..39, sum(u^2) = 195,046,020] */
    if (p->flags & (DCAL_F_GAMMA_DIRECT | DCAL_F_GAMMA_SCALE)) {
        int is_dir = (p->flags & DCAL_F_GAMMA_DIRECT) ? 1 : 0;
        int64_t ref_w3 = (int64_t)(p->gamma[0][40] & 0x7FFu) +
                         (int64_t)(p->gamma[1][40] & 0x7FFu) +
                         (int64_t)(p->gamma[2][40] & 0x7FFu);
        if (!is_dir || ref_w3 >= 192) {
            int64_t num_g = 0;
            int64_t num_c = 0;
            for (int i = 1; i < 40; i++) {
                int64_t sum3 = (int64_t)(p->gamma[0][i] & 0x7FFu) +
                               (int64_t)(p->gamma[1][i] & 0x7FFu) +
                               (int64_t)(p->gamma[2][i] & 0x7FFu);
                int64_t d3;
                if (is_dir) {
                    int32_t sc_eq = clamp_i32(div_round_i64(sum3 * 40960, (int64_t)i * ref_w3), 512, 1600);
                    d3 = (int64_t)(sc_eq - 1024) * 3;
                } else {
                    d3 = sum3 - 3072;
                }
                int64_t w = (int64_t)(i * (40 - i));
                int64_t u = (int64_t)(i - 20) * w;
                num_g += d3 * w;
                num_c += d3 * u;
            }
            out_val[UI_P_GAMMA]    = clamp_i32(div_round_i64(num_g * 100, 9 * INT64_C(3413332)),
                                               UI_PARAM_MIN, UI_PARAM_MAX);
            out_val[UI_P_CONTRAST] = clamp_i32(div_round_i64(num_c * 800, 3 * INT64_C(195046020)),
                                               UI_PARAM_MIN, UI_PARAM_MAX);
        }
    }
}

static int ui_file_is_pure_ui(const dcal_file_t *f) {
    return ((f->reserved[0] >> 16) == DCAL_UI_MAGIC &&
            (f->reserved[2] & DCAL_UI_FLAG_BASE_PROFILE) == 0u) ? 1 : 0;
}

static void ui_unpack_sliders(const dcal_file_t *f) {
    g_ui.val[UI_P_TEMP]     = clamp_i32((int8_t)((f->reserved[0] >> 8) & 0xFFu),  UI_PARAM_MIN, UI_PARAM_MAX);
    g_ui.val[UI_P_TINT]     = clamp_i32((int8_t)(f->reserved[0] & 0xFFu),         UI_PARAM_MIN, UI_PARAM_MAX);
    g_ui.val[UI_P_R]        = clamp_i32((int8_t)((f->reserved[1] >> 24) & 0xFFu), UI_PARAM_MIN, UI_PARAM_MAX);
    g_ui.val[UI_P_G]        = clamp_i32((int8_t)((f->reserved[1] >> 16) & 0xFFu), UI_PARAM_MIN, UI_PARAM_MAX);
    g_ui.val[UI_P_B]        = clamp_i32((int8_t)((f->reserved[1] >> 8) & 0xFFu),  UI_PARAM_MIN, UI_PARAM_MAX);
    g_ui.val[UI_P_GAMMA]    = clamp_i32((int8_t)(f->reserved[1] & 0xFFu),         UI_PARAM_MIN, UI_PARAM_MAX);
    g_ui.val[UI_P_SAT]      = clamp_i32((int8_t)((f->reserved[2] >> 24) & 0xFFu), UI_PARAM_MIN, UI_PARAM_MAX);
    g_ui.val[UI_P_CONTRAST] = clamp_i32((int8_t)((f->reserved[2] >> 8) & 0xFFu),  UI_PARAM_MIN, UI_PARAM_MAX);
    uint32_t meta = (f->reserved[2] >> 16) & 0xFFu;
    g_ui.bypass = meta & 1u;
    uint32_t p_idx = (meta >> 1) & 0x0Fu;
    g_ui.preset_idx = (p_idx < UI_PRESETS) ? p_idx : UI_PRESET_CUSTOM;
}

static int ui_files_match_lcd(const dcal_file_t *a, const dcal_file_t *b) {
    if (a->master_enable != b->master_enable) return 0;
    if (ui_file_is_pure_ui(a) && ui_file_is_pure_ui(b)) {
        if ((a->reserved[0] & 0xFFFFu) != (b->reserved[0] & 0xFFFFu)) return 0;
        if (a->reserved[1] != b->reserved[1]) return 0;
        if ((a->reserved[2] & 0xFF00FF00u) != (b->reserved[2] & 0xFF00FF00u)) return 0;
    }
    uint32_t fa = a->lcd.flags & ~(uint32_t)DCAL_F_BYPASS;
    uint32_t fb = b->lcd.flags & ~(uint32_t)DCAL_F_BYPASS;
    if (fa != fb) return 0;
    if (fa & DCAL_F_GAIN) {
        for (int c = 0; c < 3; c++)
            if (a->lcd.gain_q8[c] != b->lcd.gain_q8[c]) return 0;
    }
    if (fa & DCAL_F_MTX2) {
        for (int i = 0; i < 9; i++)
            if (a->lcd.mtx2[i] != b->lcd.mtx2[i]) return 0;
    }
    if (fa & (DCAL_F_GAMMA_DIRECT | DCAL_F_GAMMA_SCALE)) {
        for (int c = 0; c < 3; c++)
            for (int i = 0; i < 49; i++)
                if ((a->lcd.gamma[c][i] & 0x7FFu) != (b->lcd.gamma[c][i] & 0x7FFu)) return 0;
    }
    return 1;
}

static void ui_apply_sd_profile_to_state(void) {
    for (int i = 0; i < UI_PARAMS; i++) {
        g_ui.val[i] = 0;
        g_ui.base_val[i] = 0;
    }
    g_ui.preset_idx = UI_PRESET_CUSTOM;
    g_ui.bypass = 0u;
    g_ui.hold_bypass = 0u;
    if (ui_file_is_pure_ui(&g_ui.sd_profile)) {
        g_ui.use_base_profile = 0u;
        ui_unpack_sliders(&g_ui.sd_profile);
        g_ui.bypass = 0u;
    } else {
        g_ui.use_base_profile = 1u;
        g_ui.base_lcd = g_ui.sd_profile.lcd;
        ui_decompose_lcd_to_vals(&g_ui.base_lcd, g_ui.base_val);
        for (int i = 0; i < UI_PARAMS; i++)
            g_ui.val[i] = g_ui.base_val[i];
    }
    g_ui.profile_modified = 0u;
    g_ui.profile_off = 0u;
    g_ui.user_modified = 0u;
    g_ui.unsaved = 0u;
}

static void ui_build_file_from_state(dcal_file_t *f) {
    uint8_t *raw = (uint8_t *)f;
    for (size_t i = 0u; i < sizeof(*f); i++) raw[i] = 0u;

    int32_t disp[UI_PARAMS];
    int32_t d[UI_PARAMS];
    for (int i = 0; i < UI_PARAMS; i++) {
        disp[i] = clamp_i32(g_ui.val[i], UI_PARAM_MIN, UI_PARAM_MAX);
        d[i] = g_ui.use_base_profile ? (disp[i] - g_ui.base_val[i]) : disp[i];
    }
    int32_t temp = d[UI_P_TEMP];
    int32_t tint = d[UI_P_TINT];
    int32_t sat  = d[UI_P_SAT];
    int32_t con  = d[UI_P_CONTRAST];
    int32_t gam  = d[UI_P_GAMMA];
    int32_t rg   = d[UI_P_R];
    int32_t gg   = d[UI_P_G];
    int32_t bg   = d[UI_P_B];
    uint32_t p_idx = (g_ui.preset_idx < UI_PRESETS) ? g_ui.preset_idx : 0u;
    uint32_t ui_flags = DCAL_UI_FLAG_ABS_DISPLAY;
    if (g_ui.use_base_profile) ui_flags |= DCAL_UI_FLAG_BASE_PROFILE;
    if (g_ui.user_modified)    ui_flags |= DCAL_UI_FLAG_PROFILE_MOD;
    if (g_ui.profile_off)      ui_flags |= DCAL_UI_FLAG_PROFILE_OFF;

    /* Backward-compatible packing inside dcal_file_t.reserved[0..2] (12 bytes):
     *   reserved[0]: [31:16]=DCAL_UI_MAGIC, [15:8]=disp_temp, [7:0]=disp_tint
     *   reserved[1]: [31:24]=disp_rg, [23:16]=disp_gg, [15:8]=disp_bg, [7:0]=disp_gam
     *   reserved[2]: [31:24]=disp_sat, [23:16]=(preset_idx<<1)|(bypass&1), [15:8]=disp_con, [7:0]=ui_flags */
    f->magic = DCAL_FILE_MAGIC;
    f->version = DCAL_FILE_VERSION;
    f->size = DCAL_FILE_SIZE;
    f->reserved[0] = ((uint32_t)DCAL_UI_MAGIC << 16) |
                     (((uint32_t)(uint8_t)(int8_t)disp[UI_P_TEMP]) << 8) |
                     ((uint32_t)(uint8_t)(int8_t)disp[UI_P_TINT]);
    f->reserved[1] = (((uint32_t)(uint8_t)(int8_t)disp[UI_P_R]) << 24) |
                     (((uint32_t)(uint8_t)(int8_t)disp[UI_P_G]) << 16) |
                     (((uint32_t)(uint8_t)(int8_t)disp[UI_P_B]) << 8) |
                     ((uint32_t)(uint8_t)(int8_t)disp[UI_P_GAMMA]);
    f->reserved[2] = (((uint32_t)(uint8_t)(int8_t)disp[UI_P_SAT]) << 24) |
                     (((p_idx << 1) | (g_ui.bypass ? 1u : 0u)) << 16) |
                     (((uint32_t)(uint8_t)(int8_t)disp[UI_P_CONTRAST]) << 8) |
                     (ui_flags & 0xFFu);

    /* 1. RGB Gain Q8 (256 = 1.0x): compose UI delta on top of imported base_lcd if active */
    int32_t ug[3];
    ug[0] = clamp_i32(256 + temp * 2 + tint + rg * 2, 128, 384);
    ug[1] = clamp_i32(256 - tint * 2 + gg * 2,        128, 384);
    ug[2] = clamp_i32(256 - temp * 2 + tint + bg * 2, 128, 384);
    uint32_t base_has_gain = (g_ui.use_base_profile && (g_ui.base_lcd.flags & DCAL_F_GAIN)) ? 1u : 0u;
    uint32_t any_gain = (base_has_gain || ug[0] != 256 || ug[1] != 256 || ug[2] != 256) ? 1u : 0u;
    for (int c = 0; c < 3; c++) {
        int32_t eg = ug[c];
        if (base_has_gain) {
            int32_t bg_c = (int32_t)g_ui.base_lcd.gain_q8[c];
            if (bg_c < 1 || bg_c > 512) bg_c = 256;
            eg = (ug[c] == 256) ? bg_c : clamp_i32((bg_c * ug[c] + 128) >> 8, 1, 512);
        }
        f->lcd.gain_q8[c] = (uint16_t)eg;
    }

    /* 2. Saturation 3x3 MTX2 Q9 (512 = 1.0x), composed as M_base * M_sat when base_lcd has MTX2 */
    int32_t m_sat[9];
    int32_t s_q9 = clamp_i32(512 + sat * 10, 0, 1024); /* -50 -> 12 (0.02x), 0 -> 512 (1.0x), +50 -> 1012 (1.98x) */
    int32_t inv_s = 512 - s_q9;
    static const int32_t luma_w[3] = { 109, 366, 37 };
    for (int r = 0; r < 3; r++) {
        for (int c = 0; c < 3; c++) {
            int32_t m = (inv_s * luma_w[c] + (inv_s >= 0 ? 256 : -256)) / 512;
            if (r == c) m += s_q9;
            m_sat[r * 3 + c] = clamp_i32(m, -1024, 1023);
        }
    }
    uint32_t base_has_mtx = (g_ui.use_base_profile && (g_ui.base_lcd.flags & DCAL_F_MTX2)) ? 1u : 0u;
    uint32_t any_mtx = (base_has_mtx || sat != 0) ? 1u : 0u;
    if (!base_has_mtx) {
        for (int i = 0; i < 9; i++)
            f->lcd.mtx2[i] = (int16_t)m_sat[i];
    } else if (sat == 0) {
        for (int i = 0; i < 9; i++)
            f->lcd.mtx2[i] = g_ui.base_lcd.mtx2[i];
    } else {
        for (int r = 0; r < 3; r++) {
            for (int c = 0; c < 3; c++) {
                int32_t acc = 0;
                for (int k = 0; k < 3; k++)
                    acc += (int32_t)g_ui.base_lcd.mtx2[r * 3 + k] * m_sat[k * 3 + c];
                int32_t m = (acc + (acc >= 0 ? 256 : -256)) / 512;
                f->lcd.mtx2[r * 3 + c] = (int16_t)clamp_i32(m, -1024, 1023);
            }
        }
    }

    /* 3. Combined Gamma (parabolic lift) + Contrast (cubic S-curve) 49-pt Q10 scale curve,
     *    composed multiplicatively on top of imported base_lcd DIRECT or SCALE gamma LUT */
    uint32_t base_gam_dir = (g_ui.use_base_profile && (g_ui.base_lcd.flags & DCAL_F_GAMMA_DIRECT)) ? 1u : 0u;
    uint32_t base_gam_scl = (g_ui.use_base_profile && !base_gam_dir &&
                             (g_ui.base_lcd.flags & DCAL_F_GAMMA_SCALE)) ? 1u : 0u;
    for (int i = 0; i < 49; i++) {
        int32_t sc = 1024;
        if ((gam != 0 || con != 0) && i > 0 && i < 40) {
            int32_t w = i * (40 - i); /* parabolic envelope, peak 400 at i=20 */
            int32_t gam_delta = (gam * 12 * w) / 400;
            int32_t con_delta = (con * 10 * (i - 20) * w) / 8000;
            sc = clamp_i32(1024 + gam_delta + con_delta, 512, 1600);
        }
        if (base_gam_dir || base_gam_scl) {
            int32_t lo_clamp = base_gam_dir ? 0 : 64;
            for (int c = 0; c < 3; c++) {
                int32_t bv = (int32_t)(g_ui.base_lcd.gamma[c][i] & 0x7FFu);
                int32_t ev = (sc == 1024) ? bv : clamp_i32((bv * sc + 512) >> 10, lo_clamp, 2047);
                f->lcd.gamma[c][i] = (uint16_t)ev;
            }
        } else {
            f->lcd.gamma[0][i] = (uint16_t)sc;
            f->lcd.gamma[1][i] = (uint16_t)sc;
            f->lcd.gamma[2][i] = (uint16_t)sc;
        }
    }

    uint32_t any_gam_dir = base_gam_dir;
    uint32_t any_gam_scl = (!base_gam_dir && (base_gam_scl || gam != 0 || con != 0)) ? 1u : 0u;
    uint32_t flags = 0u;
    if ((g_ui.use_base_profile && (g_ui.base_lcd.flags & DCAL_F_ENABLE)) ||
        any_gain || any_mtx || any_gam_dir || any_gam_scl) {
        flags |= DCAL_F_ENABLE;
        if (any_gain)        flags |= DCAL_F_GAIN;
        if (any_mtx)         flags |= DCAL_F_MTX2;
        if (any_gam_dir)     flags |= DCAL_F_GAMMA_DIRECT;
        else if (any_gam_scl) flags |= DCAL_F_GAMMA_SCALE;
    }
    if (g_ui.bypass || g_ui.hold_bypass)
        flags |= DCAL_F_BYPASS;

    f->lcd.flags = flags;
    f->master_enable = (flags & DCAL_F_ENABLE) ? 1u : 0u;
    if (g_ui.use_base_profile && g_ui.base_lcd.name[0] != '\0') {
        for (int i = 0; i < 16; i++) f->lcd.name[i] = g_ui.base_lcd.name[i];
        f->lcd.name[15] = '\0';
    } else {
        f->lcd.name[0]='L'; f->lcd.name[1]='C'; f->lcd.name[2]='D'; f->lcd.name[3]='_';
        f->lcd.name[4]='B'; f->lcd.name[5]='1'; f->lcd.name[6]='\0';
    }

    /* EVF stays 100% factory passthrough (flags=0, identity) */
    f->evf.flags = 0u;
    f->evf.gain_q8[0] = 256u; f->evf.gain_q8[1] = 256u; f->evf.gain_q8[2] = 256u;
    f->evf.mtx2[0] = 512; f->evf.mtx2[4] = 512; f->evf.mtx2[8] = 512;
}

static void ui_load_state_from_bridge(void) {
    for (int i = 0; i < UI_PARAMS; i++) {
        g_ui.val[i] = 0;
        g_ui.base_val[i] = 0;
    }
    g_ui.preset_idx = UI_PRESET_CUSTOM;
    g_ui.bypass = 0u;
    g_ui.hold_bypass = 0u;
    g_ui.unsaved = 0u;
    g_ui.use_base_profile = 0u;
    g_ui.pending_profile_apply = 0u;
    g_ui.profile_off = 0u;
    g_ui.user_modified = 0u;

    uint32_t pseq = 0u, igen = 0u;
    g_ui.has_sd_profile = ap_dcal_bridge_get_sd_profile(&g_ui.sd_profile, &pseq, &igen) ? 1u : 0u;
    g_ui.sd_seen_probe_seq = pseq;
    g_ui.sd_seen_import_gen = igen;
    g_ui.profile_modified = 1u;

    int has_loaded = ap_dcal_bridge_get_loaded(&g_ui.work_file);
    if (!has_loaded)
        return;

    uint32_t has_ui_magic = ((g_ui.work_file.reserved[0] >> 16) == DCAL_UI_MAGIC) ? 1u : 0u;
    uint32_t ui_flags     = has_ui_magic ? (g_ui.work_file.reserved[2] & 0xFFu) : 0u;
    uint32_t is_prof_off  = (has_ui_magic && (ui_flags & DCAL_UI_FLAG_PROFILE_OFF)) ? 1u : 0u;
    uint32_t is_abs_disp  = (has_ui_magic && (ui_flags & DCAL_UI_FLAG_ABS_DISPLAY)) ? 1u : 0u;
    uint32_t is_v2_mod    = (is_abs_disp && (ui_flags & DCAL_UI_FLAG_PROFILE_MOD)) ? 1u : 0u;

    /* Case 1: Explicitly toggled OFF by user -> stay OFF (RED, val=0, neutral) across reopen! */
    if (is_prof_off) {
        ui_unpack_sliders(&g_ui.work_file);
        for (int i = 0; i < UI_PARAMS; i++) {
            g_ui.val[i] = 0;
            g_ui.base_val[i] = 0;
        }
        g_ui.use_base_profile = 0u;
        g_ui.profile_off = 1u;
        g_ui.user_modified = 1u;
        g_ui.profile_modified = 1u;
        return;
    }

    /* Case 2: Valid SD profile matches active calibration cleanly (and not v6.48 user-modified) -> GREEN! */
    if (g_ui.has_sd_profile && !is_v2_mod && ui_files_match_lcd(&g_ui.work_file, &g_ui.sd_profile)) {
        uint32_t cur_bypass = (g_ui.work_file.lcd.flags & DCAL_F_BYPASS) ? 1u : 0u;
        ui_apply_sd_profile_to_state();
        g_ui.bypass = cur_bypass;
        g_ui.profile_modified = 0u;
        return;
    }

    /* Case 3: Pure-UI file (no BASE_PROFILE) — manual custom sliders or preset */
    if (ui_file_is_pure_ui(&g_ui.work_file)) {
        ui_unpack_sliders(&g_ui.work_file);
        g_ui.user_modified = (ui_flags & DCAL_UI_FLAG_PROFILE_MOD) ? 1u : 0u;
        g_ui.profile_modified = 1u;
        return;
    }

    /* Case 4: Non-pure-UI file (raw DisplayCAL profile OR BASE_PROFILE modified file) */
    g_ui.use_base_profile = 1u;
    g_ui.base_lcd = g_ui.work_file.lcd;
    if (has_ui_magic && (ui_flags & DCAL_UI_FLAG_BASE_PROFILE)) {
        ui_unpack_sliders(&g_ui.work_file);
        if (is_abs_disp) {
            /* v6.48+: work_file.lcd already embeds all deltas and reserved holds displayed val[0..7];
             * pin base_val = val so initial delta = 0 (ZERO double-apply even if SD removed/swapped!). */
            for (int i = 0; i < UI_PARAMS; i++)
                g_ui.base_val[i] = g_ui.val[i];
        } else {
            /* Legacy v6.47 file: decompose work_file.lcd so displayed values match actual HW state */
            ui_decompose_lcd_to_vals(&g_ui.base_lcd, g_ui.base_val);
            for (int i = 0; i < UI_PARAMS; i++)
                g_ui.val[i] = g_ui.base_val[i];
        }
        g_ui.user_modified = (ui_flags & DCAL_UI_FLAG_PROFILE_MOD) ? 1u : 0u;
    } else {
        /* Raw DisplayCAL / external dcal.bin loaded before SD probe completed */
        g_ui.bypass = (g_ui.work_file.lcd.flags & DCAL_F_BYPASS) ? 1u : 0u;
        ui_decompose_lcd_to_vals(&g_ui.base_lcd, g_ui.base_val);
        for (int i = 0; i < UI_PARAMS; i++)
            g_ui.val[i] = g_ui.base_val[i];
        g_ui.user_modified = 0u;
    }
    g_ui.profile_modified = 1u;
}

static void ui_trigger_osd_repaint(void);

static void ui_request_redraw(void) {
    if (!g_ui.open)
        return;
    /* Main 6.15: Fast < 2 ms handshake-safe double-buffer Swap + Display Engine LCD push via libObj.so
     * DCALPUSH (0x0f2e18 idle check -> ap_dcal_ui_pre_present -> 0x0f3bac -> 0x0f3d10).
     * Falls back cleanly to draw_state=0 full OSD repaint if display_proxy/Fbrm is busy. */
    if (g_ui.pre_present_registered) {
        if (dcal_ui_reg_draw_comp_plt(0, DCAL_FAST_PUSH_MAGIC) == 0)
            return;
        g_ui.skip_next_pre_present = 0u;
    }
    ui_trigger_osd_repaint();
}

static void ui_push_live(uint32_t dirty_mask) {
    ui_build_file_from_state(&g_ui.work_file);
    (void)ap_dcal_bridge_post_live(&g_ui.work_file, dirty_mask | DCAL_DIRTY_FLAGS);
}

static void ui_save_now(void) {
    uint32_t saved_hold = g_ui.hold_bypass;
    g_ui.hold_bypass = 0u;
    ui_build_file_from_state(&g_ui.work_file);
    (void)ap_dcal_bridge_post_save(&g_ui.work_file);
    g_ui.hold_bypass = saved_hold;
    g_ui.unsaved = 0u;
}

static void ui_trigger_reset(void) {
    for (int i = 0; i < UI_PARAMS; i++) {
        g_ui.val[i] = 0;
        g_ui.base_val[i] = 0;
    }
    g_ui.preset_idx = UI_PRESET_CUSTOM;
    g_ui.bypass = 0u;
    g_ui.hold_bypass = 0u;
    g_ui.unsaved = 0u;
    g_ui.use_base_profile = 0u;
    g_ui.profile_modified = 1u;
    g_ui.profile_off = 1u;
    g_ui.user_modified = 1u;
    g_ui.pending_profile_apply = 0u;
    g_ui.drawer_open = 0u;
    (void)ap_dcal_bridge_post_reset();
    ui_request_redraw();
}

static void ui_disable_profile(void) {
    /* Turn OFF active SD profile (GREEN -> RED): revert sliders to neutral 0, push uncalibrated neutral HW,
     * persist PROFILE_OFF cleanly across reopen, and keep master ■ 开/关 (g_ui.bypass) independent! */
    g_ui.drawer_open = 0u;
    g_ui.pending_profile_apply = 0u;
    g_ui.use_base_profile = 0u;
    g_ui.profile_modified = 1u;
    g_ui.profile_off = 1u;
    g_ui.user_modified = 1u;
    g_ui.preset_idx = UI_PRESET_CUSTOM;
    g_ui.hold_bypass = 0u;
    for (int i = 0; i < UI_PARAMS; i++) {
        g_ui.val[i] = 0;
        g_ui.base_val[i] = 0;
    }
    ui_save_now();
    ui_request_redraw();
}

static void ui_restore_sd_profile(int allow_redraw) {
    if (!g_ui.has_sd_profile)
        return;
    uint32_t cur_bypass = g_ui.bypass;
    g_ui.drawer_open = 0u;
    ui_apply_sd_profile_to_state();
    g_ui.bypass = cur_bypass;
    g_ui.work_file = g_ui.sd_profile;
    if (cur_bypass)
        g_ui.work_file.lcd.flags |= (uint32_t)DCAL_F_BYPASS;
    else
        g_ui.work_file.lcd.flags &= ~(uint32_t)DCAL_F_BYPASS;
    if (ui_file_is_pure_ui(&g_ui.work_file)) {
        if (cur_bypass)
            g_ui.work_file.reserved[2] |= (uint32_t)(1u << 16);
        else
            g_ui.work_file.reserved[2] &= ~(uint32_t)(1u << 16);
    }
    (void)ap_dcal_bridge_post_save(&g_ui.work_file);
    g_ui.unsaved = 0u;
    if (allow_redraw)
        ui_request_redraw();
}

static void ui_click_profile(void) {
    g_ui.drawer_open = 0u;
    if (g_ui.has_sd_profile && !g_ui.profile_modified) {
        /* Currently GREEN (profile active & unmodified) -> toggle OFF immediately (RED, neutral HW) */
        ui_disable_profile();
        return;
    }
    /* Currently RED (turned OFF, modified, or absent) -> re-probe SD cleanly & restore if valid */
    g_ui.pending_profile_apply = 1u;
    ap_dcal_bridge_request_sd_probe();
    ui_request_redraw();
}

static void ui_sync_sd_profile(int allow_fast_redraw) {
    if (!g_ui.open)
        return;
    if (ap_dcal_bridge_sd_probe_seq() == g_ui.sd_seen_probe_seq)
        return;
    uint32_t pseq = 0u, igen = 0u;
    uint32_t old_valid = g_ui.has_sd_profile;
    uint32_t old_mod   = g_ui.profile_modified;
    uint32_t old_igen  = g_ui.sd_seen_import_gen;
    g_ui.has_sd_profile = ap_dcal_bridge_get_sd_profile(&g_ui.sd_profile, &pseq, &igen) ? 1u : 0u;
    g_ui.sd_seen_probe_seq = pseq;
    g_ui.sd_seen_import_gen = igen;

    if (g_ui.has_sd_profile && igen != old_igen) {
        /* Brand-new dcal.bin auto-imported from SD card -> immediately reflect GREEN state & values */
        g_ui.pending_profile_apply = 0u;
        g_ui.drawer_open = 0u;
        ui_apply_sd_profile_to_state();
        if (allow_fast_redraw)
            ui_request_redraw();
        return;
    }
    if (g_ui.pending_profile_apply) {
        g_ui.pending_profile_apply = 0u;
        if (g_ui.has_sd_profile) {
            ui_restore_sd_profile(allow_fast_redraw);
            return;
        }
        g_ui.profile_modified = 1u;
        if (allow_fast_redraw && (g_ui.has_sd_profile != old_valid || g_ui.profile_modified != old_mod))
            ui_request_redraw();
        return;
    }
    if (!g_ui.has_sd_profile) {
        g_ui.profile_modified = 1u;
    } else if (!g_ui.profile_off && !g_ui.user_modified) {
        /* Re-verify active calibration against fresh SD profile so swapped .applied cards cannot stay falsely GREEN */
        ui_build_file_from_state(&g_ui.work_file);
        int matches = ui_files_match_lcd(&g_ui.work_file, &g_ui.sd_profile);
        if (matches) {
            if (g_ui.profile_modified || !old_valid) {
                uint32_t cur_bypass = g_ui.bypass;
                ui_apply_sd_profile_to_state();
                g_ui.bypass = cur_bypass;
                g_ui.profile_modified = 0u;
            }
        } else {
            g_ui.profile_modified = 1u;
        }
    } else {
        g_ui.profile_modified = 1u;
    }
    if (allow_fast_redraw && (g_ui.has_sd_profile != old_valid || g_ui.profile_modified != old_mod))
        ui_request_redraw();
}

static void ui_apply_preset(uint32_t idx) {
    if (idx >= UI_PRESETS) return;
    g_ui.preset_idx = idx;
    g_ui.drawer_open = 0u;
    g_ui.focus_zone = FOCUS_DOCK;
    g_ui.dock_on_reset = 0u;
    g_ui.pending_profile_apply = 0u;
    if (idx > UI_PRESET_CUSTOM) {
        g_ui.use_base_profile = 0u;
        for (int i = 0; i < UI_PARAMS; i++) {
            g_ui.val[i] = ui_preset_vals[idx][i];
            g_ui.base_val[i] = 0;
        }
        g_ui.bypass = 0u;
        g_ui.hold_bypass = 0u;
        g_ui.profile_modified = 1u;
        g_ui.profile_off = 0u;
        g_ui.user_modified = 1u;
        ui_push_live(DCAL_DIRTY_ALL);
        ui_save_now();
    } else if (g_ui.unsaved) {
        ui_save_now();
    }
    ui_request_redraw();
}

static void ui_adjust_param(int32_t idx, int32_t new_val) {
    if (idx < 0 || idx >= UI_PARAMS) return;
    int32_t clamped = clamp_i32(new_val, UI_PARAM_MIN, UI_PARAM_MAX);
    if (clamped == g_ui.val[idx]) return;
    g_ui.val[idx] = clamped;
    g_ui.preset_idx = UI_PRESET_CUSTOM;
    g_ui.bypass = 0u;
    g_ui.unsaved = 1u;
    g_ui.profile_modified = 1u;
    g_ui.profile_off = 0u;
    g_ui.user_modified = 1u;
    g_ui.pending_profile_apply = 0u;
    uint32_t dirty = DCAL_DIRTY_GAIN;
    if (idx == UI_P_SAT) dirty = DCAL_DIRTY_MTX2;
    else if (idx == UI_P_GAMMA || idx == UI_P_CONTRAST) dirty = DCAL_DIRTY_GAMMA;
    ui_push_live(dirty);
    ui_request_redraw();
}

static void ui_toggle_enable(void) {
    g_ui.bypass ^= 1u;
    g_ui.hold_bypass = 0u;
    g_ui.unsaved = 1u;
    ui_push_live(DCAL_DIRTY_FLAGS);
    ui_request_redraw();
}

static void ui_toggle_compare(void) {
    g_ui.hold_bypass ^= 1u;
    ui_push_live(DCAL_DIRTY_FLAGS);
    ui_request_redraw();
}

/* ============================================================================
 * Direct OSD Bitmap Renderer (GRM Format 2 RGBA8888 + Format 1 RGBA4444)
 * ============================================================================ */

typedef struct {
    uint8_t *bits;
    int32_t  w;
    int32_t  h;
    int32_t  stride;
    uint32_t fmt; /* 1 = RGBA4444 (LE), 2 = [A,B,G,R] LE (= (R<<24)|(G<<16)|(B<<8)|A) */
} fb_ctx_t;

static inline uint32_t pack_rgba8888_grm2(uint8_t r, uint8_t g, uint8_t b, uint8_t a) {
    return ((uint32_t)r << 24) | ((uint32_t)g << 16) | ((uint32_t)b << 8) | (uint32_t)a;
}

static inline uint16_t pack_rgba4444_grm1(uint8_t r, uint8_t g, uint8_t b, uint8_t a) {
    return (uint16_t)((((uint32_t)r & 0xF0u) << 8) |
                      (((uint32_t)g & 0xF0u) << 4) |
                      ((uint32_t)b & 0xF0u) |
                      ((uint32_t)a >> 4));
}

static void fb_fill_rect(const fb_ctx_t *fb, int32_t x0, int32_t y0, int32_t x1, int32_t y1,
                         uint8_t r, uint8_t g, uint8_t b, uint8_t a) {
    int32_t sx0 = (fb->w == UI_VW) ? x0 : (x0 * fb->w) / UI_VW;
    int32_t sx1 = (fb->w == UI_VW) ? x1 : (x1 * fb->w) / UI_VW;
    int32_t sy0 = (fb->h == UI_VH) ? y0 : (y0 * fb->h) / UI_VH;
    int32_t sy1 = (fb->h == UI_VH) ? y1 : (y1 * fb->h) / UI_VH;
    if (sx0 < 0) sx0 = 0;
    if (sy0 < 0) sy0 = 0;
    if (sx1 > fb->w) sx1 = fb->w;
    if (sy1 > fb->h) sy1 = fb->h;
    if (sx0 >= sx1 || sy0 >= sy1) return;

    if (fb->fmt == 2u) {
        uint32_t px = pack_rgba8888_grm2(r, g, b, a);
        for (int32_t y = sy0; y < sy1; y++) {
            uint32_t *row = (uint32_t *)(fb->bits + (size_t)y * (size_t)fb->stride);
            for (int32_t x = sx0; x < sx1; x++)
                row[x] = px;
        }
    } else if (fb->fmt == 1u) {
        uint16_t px = pack_rgba4444_grm1(r, g, b, a);
        for (int32_t y = sy0; y < sy1; y++) {
            uint16_t *row = (uint16_t *)(fb->bits + (size_t)y * (size_t)fb->stride);
            for (int32_t x = sx0; x < sx1; x++)
                row[x] = px;
        }
    }
}

static void fb_stroke_rect(const fb_ctx_t *fb, int32_t x0, int32_t y0, int32_t x1, int32_t y1,
                           int32_t thick, uint8_t r, uint8_t g, uint8_t b, uint8_t a) {
    fb_fill_rect(fb, x0, y0, x1, y0 + thick, r, g, b, a);
    fb_fill_rect(fb, x0, y1 - thick, x1, y1, r, g, b, a);
    fb_fill_rect(fb, x0, y0, x0 + thick, y1, r, g, b, a);
    fb_fill_rect(fb, x1 - thick, y0, x1, y1, r, g, b, a);
}

static void fb_draw_focus_ring(const fb_ctx_t *fb, int32_t x0, int32_t y0, int32_t x1, int32_t y1) {
    /* ZVE10 B1 signature: 1px pure black outer outline + 3px crisp amber focus border */
    fb_stroke_rect(fb, x0, y0, x1, y1, 1, 0, 0, 0, 255);
    fb_stroke_rect(fb, x0 + 1, y0 + 1, x1 - 1, y1 - 1, 2, 255, 165, 0, 255);
}

static void fb_draw_tri_v(const fb_ctx_t *fb, int32_t cx, int32_t cy, int up,
                          uint8_t r, uint8_t g, uint8_t b, uint8_t a) {
    for (int row = 0; row < 5; row++) {
        int half = up ? row : (4 - row);
        fb_fill_rect(fb, cx - half, cy + row, cx + half + 1, cy + row + 1, r, g, b, a);
    }
}

static void fb_draw_char(const fb_ctx_t *fb, int32_t x, int32_t y, char ch, int32_t scale,
                         uint8_t r, uint8_t g, uint8_t b, uint8_t a) {
    uint8_t cols[5];
    font_glyph(ch, cols);
    for (int c = 0; c < 5; c++) {
        uint8_t bits = cols[c];
        if (!bits) continue;
        for (int row = 0; row < 7; row++) {
            if (bits & (1u << row)) {
                fb_fill_rect(fb, x + c * scale, y + row * scale,
                             x + (c + 1) * scale, y + (row + 1) * scale, r, g, b, a);
            }
        }
    }
}

static uint32_t ui_cur_lang(void) {
    const volatile uint32_t *lp = native_language_get();
    if (!lp) return LANG_EN;
    uint32_t raw = *lp;
    if (raw == 25u) return LANG_SC;
    if (raw == 24u) return LANG_TC;
    return LANG_EN;
}

static const uint16_t *cjk_find_glyph(uint16_t cp) {
    uint32_t lo = 0u, hi = DCAL_CJK_COUNT;
    while (lo < hi) {
        uint32_t mid = lo + ((hi - lo) >> 1);
        uint16_t cur = dcal_cjk_font[mid].cp;
        if (cur == cp) return dcal_cjk_font[mid].rows;
        if (cur < cp) lo = mid + 1u;
        else hi = mid;
    }
    return 0;
}

static void fb_draw_cjk_cp(const fb_ctx_t *fb, int32_t x, int32_t y, uint16_t cp,
                           uint8_t r, uint8_t g, uint8_t b, uint8_t a) {
    const uint16_t *rows = cjk_find_glyph(cp);
    if (!rows) return;
    for (int row = 0; row < 16; row++) {
        uint16_t bits = rows[row];
        if (!bits) continue;
        for (int col = 0; col < 16; col++) {
            if (bits & (uint16_t)(1u << (15 - col))) {
                fb_fill_rect(fb, x + col, y + row, x + col + 1, y + row + 1, r, g, b, a);
            }
        }
    }
}

static int32_t fb_measure_utf8(const char *s) {
    int32_t w = 0;
    const uint8_t *p = (const uint8_t *)s;
    while (*p) {
        if (*p < 0x80u) {
            w += (*p == ' ') ? 8 : 12;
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

static void fb_draw_utf8(const fb_ctx_t *fb, int32_t x, int32_t y, const char *s,
                         uint8_t r, uint8_t g, uint8_t b, uint8_t a) {
    int32_t cx = x;
    const uint8_t *p = (const uint8_t *)s;
    while (*p) {
        if (*p < 0x80u) {
            if (*p == ' ') {
                cx += 8;
            } else {
                fb_draw_char(fb, cx, y + 1, (char)*p, 2, r, g, b, a);
                cx += 12;
            }
            p += 1;
        } else if ((*p & 0xF0u) == 0xE0u && p[1] && p[2]) {
            uint16_t cp = (uint16_t)((((uint32_t)(p[0] & 0x0Fu)) << 12) |
                                     (((uint32_t)(p[1] & 0x3Fu)) << 6) |
                                     ((uint32_t)(p[2] & 0x3Fu)));
            fb_draw_cjk_cp(fb, cx, y, cp, r, g, b, a);
            cx += 17;
            p += 3;
        } else {
            p += 1;
        }
    }
}

static void fmt_signed(int32_t v, char out[8]) {
    int p = 0;
    if (v > 0) {
        out[p++] = '+';
    } else if (v < 0) {
        out[p++] = '-';
        v = -v;
    }
    if (v >= 10) {
        out[p++] = (char)('0' + (v / 10));
        out[p++] = (char)('0' + (v % 10));
    } else {
        out[p++] = (char)('0' + v);
    }
    out[p] = '\0';
}

static const char *ui_param_name(uint32_t lang, int32_t idx) {
    if (idx < 0 || idx >= UI_PARAMS) idx = 0;
    if (lang == LANG_SC) return ui_param_lbl_sc[idx];
    if (lang == LANG_TC) return ui_param_lbl_tc[idx];
    return ui_param_lbl_en[idx];
}

static const char *ui_preset_name(uint32_t lang, uint32_t idx) {
    if (idx >= UI_PRESETS) idx = 0u;
    if (lang == LANG_SC) return ui_preset_lbl_sc[idx];
    if (lang == LANG_TC) return ui_preset_lbl_tc[idx];
    return ui_preset_lbl_en[idx];
}

static void ui_draw_overlay_on_fb(const fb_ctx_t *fb) {
    uint32_t lang = g_ui.lang;
    int32_t  psel = clamp_i32(g_ui.param_sel, 0, UI_PARAMS - 1);
    uint32_t cal_on = (g_ui.bypass == 0u) ? 1u : 0u;

    /* ====================================================================
     * 1. Top Bar (y=0..56, black alpha=68) — hidden during Drag-to-Peek
     *    5 Slots: < 校色 | ■ 开/关 | 预设 ▼ | ■ 配置文件 | 按住对比原色
     * ==================================================================== */
    if (!g_ui.peeking) {
        fb_fill_rect(fb, 0, TOP_Y0, UI_VW, TOP_Y1, 0, 0, 0, 68);
        fb_fill_rect(fb, 0, TOP_Y1 - 1, UI_VW, TOP_Y1, 112, 112, 112, 128);
        /* Vertical dividers between the 5 top-bar slots */
        fb_fill_rect(fb, TOP_X_BACK_END,    14, TOP_X_BACK_END + 1,    42, 112, 112, 112, 136);
        fb_fill_rect(fb, TOP_X_TOGGLE_END,  14, TOP_X_TOGGLE_END + 1,  42, 112, 112, 112, 136);
        fb_fill_rect(fb, TOP_X_PRESET_END,  14, TOP_X_PRESET_END + 1,  42, 112, 112, 112, 136);
        fb_fill_rect(fb, TOP_X_PROFILE_END, 14, TOP_X_PROFILE_END + 1, 42, 112, 112, 112, 136);

        /* Slot 0: < 校色 / < CAL */
        const char *back_txt = (lang == LANG_EN) ? "< CAL" : "< \xe6\xa0\xa1\xe8\x89\xb2";
        int32_t bw = fb_measure_utf8(back_txt);
        fb_draw_utf8(fb, (TOP_X_BACK_END - bw) / 2, 20, back_txt, 255, 255, 255, 255);
        if (g_ui.focus_zone == FOCUS_TOP && g_ui.top_sel == TOP_BACK)
            fb_draw_focus_ring(fb, 2, 2, TOP_X_BACK_END - 2, TOP_Y1 - 2);

        /* Slot 1: 开 / 关 (green status dot + bright text when ON, muted gray when OFF) */
        const char *tog_txt;
        if (lang == LANG_SC)      tog_txt = cal_on ? "\xe5\xbc\x80" : "\xe5\x85\xb3";
        else if (lang == LANG_TC) tog_txt = cal_on ? "\xe9\x96\x8b" : "\xe9\x97\x9c";
        else                      tog_txt = cal_on ? "ON" : "OFF";
        int32_t tw = fb_measure_utf8(tog_txt);
        int32_t tx = TOP_X_BACK_END + ((TOP_X_TOGGLE_END - TOP_X_BACK_END) - (tw + 14)) / 2;
        if (cal_on) {
            fb_fill_rect(fb, tx, 24, tx + 8, 32, 64, 218, 124, 255);
            fb_draw_utf8(fb, tx + 14, 20, tog_txt, 92, 236, 148, 255);
        } else {
            fb_fill_rect(fb, tx, 24, tx + 8, 32, 128, 134, 144, 255);
            fb_draw_utf8(fb, tx + 14, 20, tog_txt, 176, 182, 194, 255);
        }
        if (g_ui.focus_zone == FOCUS_TOP && g_ui.top_sel == TOP_TOGGLE)
            fb_draw_focus_ring(fb, TOP_X_BACK_END + 2, 2, TOP_X_TOGGLE_END - 2, TOP_Y1 - 2);

        /* Slot 2: 预设 ▼ (or active preset name + ▼/▲) */
        const char *pre_txt;
        if (g_ui.preset_idx == UI_PRESET_CUSTOM) {
            pre_txt = (lang == LANG_SC) ? "\xe9\xa2\x84\xe8\xae\xbe"
                    : (lang == LANG_TC) ? "\xe9\xa0\x90\xe8\xa8\xad"
                                        : "PRESET";
        } else {
            pre_txt = ui_preset_name(lang, g_ui.preset_idx);
        }
        if (g_ui.drawer_open)
            fb_fill_rect(fb, TOP_X_TOGGLE_END + 1, TOP_Y0, TOP_X_PRESET_END, TOP_Y1 - 1, 96, 62, 0, 149);
        int32_t pw = fb_measure_utf8(pre_txt);
        int32_t px = TOP_X_TOGGLE_END + ((TOP_X_PRESET_END - TOP_X_TOGGLE_END) - (pw + 16)) / 2;
        uint8_t pr = (g_ui.preset_idx != UI_PRESET_CUSTOM || g_ui.drawer_open) ? 255 : 236;
        uint8_t pg = (g_ui.preset_idx != UI_PRESET_CUSTOM || g_ui.drawer_open) ? 186 : 240;
        uint8_t pb = (g_ui.preset_idx != UI_PRESET_CUSTOM || g_ui.drawer_open) ? 64  : 248;
        fb_draw_utf8(fb, px, 20, pre_txt, pr, pg, pb, 255);
        fb_draw_tri_v(fb, px + pw + 10, 25, g_ui.drawer_open ? 1 : 0, pr, pg, pb, 255);
        if (g_ui.focus_zone == FOCUS_TOP && g_ui.top_sel == TOP_PRESET)
            fb_draw_focus_ring(fb, TOP_X_TOGGLE_END + 2, 2, TOP_X_PRESET_END - 2, TOP_Y1 - 2);

        /* Slot 3: ■ 配置文件 / ■ PROFILE (matching Slot 1's 8x8 indicator square style) */
        const char *prof_txt = (lang == LANG_EN) ? "PROFILE"
                                                 : "\xe9\x85\x8d\xe7\xbd\xae\xe6\x96\x87\xe4\xbb\xb6";
        uint32_t prof_green = (g_ui.has_sd_profile && !g_ui.profile_modified) ? 1u : 0u;
        int32_t prw = fb_measure_utf8(prof_txt);
        int32_t prx = TOP_X_PRESET_END + ((TOP_X_PROFILE_END - TOP_X_PRESET_END) - (prw + 14)) / 2;
        if (prof_green) {
            fb_fill_rect(fb, prx, 24, prx + 8, 32, 64, 218, 124, 255);
            fb_draw_utf8(fb, prx + 14, 20, prof_txt, 92, 236, 148, 255);
        } else {
            fb_fill_rect(fb, prx, 24, prx + 8, 32, 236, 64, 64, 255);
            uint8_t tr = g_ui.has_sd_profile ? 236u : 188u;
            uint8_t tg = g_ui.has_sd_profile ? 240u : 194u;
            uint8_t tb = g_ui.has_sd_profile ? 248u : 204u;
            fb_draw_utf8(fb, prx + 14, 20, prof_txt, tr, tg, tb, 255);
        }
        if (g_ui.focus_zone == FOCUS_TOP && g_ui.top_sel == TOP_PROFILE)
            fb_draw_focus_ring(fb, TOP_X_PRESET_END + 2, 2, TOP_X_PROFILE_END - 2, TOP_Y1 - 2);

        /* Slot 4: 按住对比原色 / 对比原色中 */
        const char *cmp_txt;
        if (g_ui.hold_bypass) {
            fb_fill_rect(fb, TOP_X_PROFILE_END + 1, TOP_Y0, UI_VW, TOP_Y1 - 1, 152, 98, 0, 186);
            cmp_txt = (lang == LANG_SC) ? "\xe5\xaf\xb9\xe6\xaf\x94\xe5\x8e\x9f\xe8\x89\xb2\xe4\xb8\xad"
                    : (lang == LANG_TC) ? "\xe5\xb0\x8d\xe6\xaf\x94\xe5\x8e\x9f\xe8\x89\xb2\xe4\xb8\xad"
                                        : "RAW PREVIEW";
        } else {
            cmp_txt = (lang == LANG_SC) ? "\xe6\x8c\x89\xe4\xbd\x8f\xe5\xaf\xb9\xe6\xaf\x94\xe5\x8e\x9f\xe8\x89\xb2"
                    : (lang == LANG_TC) ? "\xe6\x8c\x89\xe4\xbd\x8f\xe5\xb0\x8d\xe6\xaf\x94\xe5\x8e\x9f\xe8\x89\xb2"
                                        : "HOLD RAW";
        }
        int32_t cw = fb_measure_utf8(cmp_txt);
        int32_t cx = TOP_X_PROFILE_END + ((UI_VW - TOP_X_PROFILE_END) - cw) / 2;
        fb_draw_utf8(fb, cx, 20, cmp_txt,
                     255, g_ui.hold_bypass ? 244 : 232, g_ui.hold_bypass ? 210 : 240, 255);
        if (g_ui.focus_zone == FOCUS_TOP && g_ui.top_sel == TOP_COMPARE)
            fb_draw_focus_ring(fb, TOP_X_PROFILE_END + 2, 2, UI_VW - 2, TOP_Y1 - 2);

        /* ================================================================
         * 2. Drop-down Preset Drawer (y=56..108, black alpha=119)
         * ================================================================ */
        if (g_ui.drawer_open) {
            fb_fill_rect(fb, 0, DRAWER_Y0, UI_VW, DRAWER_Y1, 0, 0, 0, 119);
            fb_fill_rect(fb, 0, DRAWER_Y1 - 1, UI_VW, DRAWER_Y1, 112, 112, 112, 155);
            for (uint32_t i = 0u; i < UI_PRESETS; i++) {
                int32_t x0 = (int32_t)((i * (uint32_t)UI_VW) / UI_PRESETS);
                int32_t x1 = (int32_t)(((i + 1u) * (uint32_t)UI_VW) / UI_PRESETS);
                if (i > 0u)
                    fb_fill_rect(fb, x0, DRAWER_Y0 + 10, x0 + 1, DRAWER_Y1 - 10, 112, 112, 112, 145);
                int is_act = (i == g_ui.preset_idx);
                if (is_act) {
                    fb_fill_rect(fb, x0 + 1, DRAWER_Y0, x1, DRAWER_Y1 - 2, 96, 62, 0, 149);
                    fb_fill_rect(fb, x0 + 1, DRAWER_Y1 - 3, x1, DRAWER_Y1 - 1, 255, 165, 0, 255);
                }
                const char *pl = ui_preset_name(lang, i);
                int32_t plw = fb_measure_utf8(pl);
                fb_draw_utf8(fb, x0 + ((x1 - x0) - plw) / 2, DRAWER_Y0 + 18, pl,
                             is_act ? 255 : 224, is_act ? 196 : 228, is_act ? 88 : 236, 255);
                if (g_ui.focus_zone == FOCUS_DRAWER && g_ui.drawer_sel == i)
                    fb_draw_focus_ring(fb, x0 + 2, DRAWER_Y0 + 2, x1 - 2, DRAWER_Y1 - 2);
            }
        }
    }

    /* ====================================================================
     * 3. Horizontal Physical-Wheel Ruler Bar (y=390..430, ALWAYS visible)
     * ==================================================================== */
    fb_fill_rect(fb, 0, RULER_Y0, UI_VW, RULER_Y1, 0, 0, 0, 119);
    fb_fill_rect(fb, 0, RULER_Y0, UI_VW, RULER_Y0 + 1, 112, 112, 112, 155);
    fb_fill_rect(fb, 0, RULER_Y1 - 1, UI_VW, RULER_Y1, 112, 112, 112, 155);
    fb_fill_rect(fb, RULER_VAL_X1, RULER_Y0 + 6, RULER_VAL_X1 + 1, RULER_Y1 - 6, 112, 112, 112, 155);
    fb_fill_rect(fb, RULER_RST_X0 - 2, RULER_Y0 + 6, RULER_RST_X0 - 1, RULER_Y1 - 6, 112, 112, 112, 155);

    /* Left: Active parameter name + signed amber value (tap = zero active param) */
    const char *aname = ui_param_name(lang, psel);
    fb_draw_utf8(fb, 14, RULER_Y0 + 12, aname, 240, 244, 250, 255);
    char vbuf[8];
    fmt_signed(g_ui.val[psel], vbuf);
    int32_t vw = fb_measure_utf8(vbuf);
    uint8_t vr = (g_ui.val[psel] != 0) ? 255 : 196;
    uint8_t vg = (g_ui.val[psel] != 0) ? 176 : 202;
    uint8_t vb = (g_ui.val[psel] != 0) ? 32  : 214;
    fb_draw_utf8(fb, RULER_VAL_X1 - 12 - vw, RULER_Y0 + 12, vbuf, vr, vg, vb, 255);

    /* Center: Rolling physical-wheel tick ruler (9px/step, amber 0-tick + dot, fixed white center pointer) */
    int32_t cur_v = g_ui.val[psel];
    for (int32_t off = -18; off <= 18; off++) {
        int32_t tv = cur_v + off;
        if (tv < UI_PARAM_MIN || tv > UI_PARAM_MAX) continue;
        int32_t tx = RULER_CX + off * RULER_STEP_PX;
        if (tx < RULER_X0 + 8 || tx > RULER_X1 - 8) continue;

        if (tv == 0) {
            fb_fill_rect(fb, tx - 1, RULER_Y0 + 9, tx + 1, RULER_Y0 + 31, 255, 165, 0, 255);
            fb_fill_rect(fb, tx - 2, RULER_Y1 - 6, tx + 2, RULER_Y1 - 2, 255, 165, 0, 255);
        } else if ((tv % 5) == 0) {
            fb_fill_rect(fb, tx - 1, RULER_Y0 + 12, tx + 1, RULER_Y0 + 28, 228, 228, 228, 228);
        } else {
            fb_fill_rect(fb, tx, RULER_Y0 + 15, tx + 1, RULER_Y0 + 25, 133, 133, 133, 182);
        }
    }
    /* Fixed crisp white center pointer */
    fb_fill_rect(fb, RULER_CX - 1, RULER_Y0 + 4, RULER_CX + 2, RULER_Y1 - 4, 255, 255, 255, 255);

    /* Right: [重置] button */
    const char *rst_txt = (lang == LANG_SC) ? "\xe9\x87\x8d\xe7\xbd\xae"
                        : (lang == LANG_TC) ? "\xe9\x87\x8d\xe8\xa8\xad"
                                            : "RESET";
    int32_t rw = fb_measure_utf8(rst_txt);
    int32_t rx = RULER_RST_X0 + ((UI_VW - RULER_RST_X0) - rw) / 2;
    fb_draw_utf8(fb, rx, RULER_Y0 + 12, rst_txt, 224, 228, 236, 255);
    if (g_ui.focus_zone == FOCUS_DOCK && g_ui.dock_on_reset)
        fb_draw_focus_ring(fb, RULER_RST_X0 + 2, RULER_Y0 + 2, UI_VW - 2, RULER_Y1 - 2);

    /* ====================================================================
     * 4. Bottom 8-Parameter Dock (y=430..480, black alpha=119) — hidden during Drag-to-Peek
     * ==================================================================== */
    if (!g_ui.peeking) {
        fb_fill_rect(fb, 0, DOCK_Y0, UI_VW, DOCK_Y1, 0, 0, 0, 119);
        for (int i = 0; i < UI_PARAMS; i++) {
            int32_t x0 = i * DOCK_CELL_W;
            int32_t x1 = x0 + DOCK_CELL_W;
            if (i > 0)
                fb_fill_rect(fb, x0, DOCK_Y0 + 10, x0 + 1, DOCK_Y1 - 10, 112, 112, 112, 136);

            int is_active = (i == psel);
            if (is_active) {
                fb_fill_rect(fb, x0 + 1, DOCK_Y0, x1, DOCK_Y1 - 2, 96, 62, 0, 149);
                fb_fill_rect(fb, x0 + 1, DOCK_Y1 - 3, x1, DOCK_Y1, 255, 165, 0, 255);
            }
            /* Non-zero amber indicator dot in top-right corner */
            if (g_ui.val[i] != 0)
                fb_fill_rect(fb, x1 - 10, DOCK_Y0 + 6, x1 - 6, DOCK_Y0 + 10, 255, 165, 0, 255);

            const char *pl = ui_param_name(lang, i);
            int32_t lw = fb_measure_utf8(pl);
            fb_draw_utf8(fb, x0 + (DOCK_CELL_W - lw) / 2, DOCK_Y0 + 17, pl,
                         is_active ? 255 : 212, is_active ? 248 : 218, is_active ? 232 : 228, 255);

            if (g_ui.focus_zone == FOCUS_DOCK && !g_ui.dock_on_reset && is_active)
                fb_draw_focus_ring(fb, x0 + 2, DOCK_Y0 + 2, x1 - 2, DOCK_Y1 - 2);
        }
    }
}

static void fb_flush_cache_rows(uint8_t *bits, int32_t stride, int32_t y0, int32_t y1) {
    if (y0 < 0) y0 = 0;
    if (y1 <= y0 || stride <= 0) return;
    uintptr_t start = ((uintptr_t)bits + (uintptr_t)y0 * (uintptr_t)stride) & ~(uintptr_t)63u;
    uintptr_t end   = (uintptr_t)bits + (uintptr_t)y1 * (uintptr_t)stride;
    for (uintptr_t p = start; p < end; p += 64u) {
        __asm__ volatile ("dc cvac, %0" :: "r"(p) : "memory");
    }
    __asm__ volatile ("dsb sy" ::: "memory");
}

static void fb_zero_rows(uint8_t *bits, int32_t stride, int32_t y0, int32_t y1) {
    if (y0 < 0) y0 = 0;
    if (y1 <= y0 || stride <= 0) return;
    uint8_t *dst = bits + (size_t)y0 * (size_t)stride;
    size_t bytes = (size_t)(y1 - y0) * (size_t)stride;
    uint64_t *d64 = (uint64_t *)dst;
    size_t n64 = bytes >> 3;
    for (size_t i = 0u; i < n64; i++)
        d64[i] = 0u;
    uint8_t *d8 = (uint8_t *)(d64 + n64);
    for (size_t i = 0u; i < (bytes & 7u); i++)
        d8[i] = 0u;
}

/* Main 6.15: Atomic B1 workbench compositor invoked by BOTH:
 *   1) libObj.so PRE_TRAMP @ 0x0f3d8c on MPGRM_GPE0 (copy_src_bmp == NULL):
 *      - If triggered by our own DCALPUSH -> 0x0f3d10 handshake (skip_next_pre_present==1), consume
 *        the 1-shot flag and return 0 immediately (preserving mid_sync_valid & avoiding double-paint!).
 *      - Otherwise (genuine Sony MPGRM_GPE0 frame): invalidate mid_sync_valid, clear top/bottom B1
 *        bands to transparent (0,0,0,0), paint active B1 bars, flush top & bottom bands.
 *   2) libObj.so PUSH_TRAMP @ 0x242790 on Main UI thread (copy_src_bmp == on_bmp, dst_bmp == off_bmp):
 *      - Copy middle photo/HUD band [DRAWER_Y1..RULER_Y0) from on_bmp -> off_bmp ONCE via non-blocking
 *        GRM_bitmapReadLockBits(timeout=0), then 0 bytes copied on subsequent edits!
 *      - Clear top [0..DRAWER_Y1) & bottom [RULER_Y0..h) to transparent (zero ghosting on Drawer close
 *        and Drag-to-Peek!), paint active B1 bars, flush dirty bands, set skip_next_pre_present=1,
 *        and return 0 so PUSH_TRAMP presents cleanly via 0x0f3bac + 0x0f3d10! */
int32_t ap_dcal_ui_pre_present(void *dst_bmp, void *copy_src_bmp) {
    if (!g_ui.open || !dst_bmp)
        return -1;
    __asm__ volatile ("dmb ish" ::: "memory");
    if (copy_src_bmp == 0) {
        if (g_ui.skip_next_pre_present != 0u) {
            g_ui.skip_next_pre_present = 0u;
            return 0;
        }
        g_ui.mid_sync_valid = 0u;
    } else if (copy_src_bmp == dst_bmp) {
        return -1;
    }
    const int16_t *rect = 0;
    uint32_t fmt = 0u;
    uint64_t bsz = 0u;
    void *bits = 0;
    if (dcal_ui_bmp_get_rect_plt(dst_bmp, &rect) != 0 || rect == 0)
        return -1;
    if (dcal_ui_bmp_get_fmt_plt(dst_bmp, &fmt) != 0 || (fmt != 1u && fmt != 2u))
        return -1;
    if (dcal_ui_bmp_get_size_plt(dst_bmp, &bsz) != 0)
        return -1;
    int32_t w = (int32_t)rect[2];
    int32_t h = (int32_t)rect[3];
    uint32_t bpp = (fmt == 2u) ? 4u : 2u;
    if (w < 320 || w > 1920 || h < 240 || h > 1080 ||
        bsz < (uint64_t)w * (uint64_t)h * (uint64_t)bpp)
        return -1;
    int32_t stride = (int32_t)(bsz / (uint64_t)h);
    if (stride < (int32_t)((uint32_t)w * bpp))
        return -1;
    if (dcal_ui_bmp_wlock_plt(dst_bmp, 0, &bits) != 0 || bits == 0)
        return -1;

    int32_t h_drawer = (h == UI_VH) ? DRAWER_Y1 : (DRAWER_Y1 * h) / UI_VH;
    int32_t h_ruler  = (h == UI_VH) ? RULER_Y0  : (RULER_Y0 * h) / UI_VH;
    int flush_full = 0;

    if (copy_src_bmp != 0) {
        int synced = (g_ui.mid_sync_valid != 0u &&
                      ((g_ui.mid_sync_a == dst_bmp && g_ui.mid_sync_b == copy_src_bmp) ||
                       (g_ui.mid_sync_a == copy_src_bmp && g_ui.mid_sync_b == dst_bmp)));
        if (!synced) {
            const int16_t *srect = 0;
            uint32_t sfmt = 0u;
            uint64_t sbsz = 0u;
            void *sbits = 0;
            if (dcal_ui_bmp_get_rect_plt(copy_src_bmp, &srect) != 0 || srect == 0 ||
                (int32_t)srect[2] != w || (int32_t)srect[3] != h ||
                dcal_ui_bmp_get_fmt_plt(copy_src_bmp, &sfmt) != 0 || sfmt != fmt ||
                dcal_ui_bmp_get_size_plt(copy_src_bmp, &sbsz) != 0 || sbsz != bsz ||
                dcal_ui_bmp_rlock_plt(copy_src_bmp, 0, &sbits) != 0 || sbits == 0) {
                (void)dcal_ui_bmp_wunlock_plt(dst_bmp);
                return -1;
            }
            size_t mid_off   = (size_t)h_drawer * (size_t)stride;
            size_t mid_bytes = (size_t)(h_ruler - h_drawer) * (size_t)stride;
            uint64_t *d64 = (uint64_t *)((uint8_t *)bits + mid_off);
            const uint64_t *s64 = (const uint64_t *)((const uint8_t *)sbits + mid_off);
            size_t n64 = mid_bytes >> 3;
            for (size_t i = 0u; i < n64; i++)
                d64[i] = s64[i];
            uint8_t *d8 = (uint8_t *)(d64 + n64);
            const uint8_t *s8 = (const uint8_t *)(s64 + n64);
            for (size_t i = 0u; i < (mid_bytes & 7u); i++)
                d8[i] = s8[i];
            (void)dcal_ui_bmp_runlock_plt(copy_src_bmp);
            g_ui.mid_sync_a = dst_bmp;
            g_ui.mid_sync_b = copy_src_bmp;
            g_ui.mid_sync_valid = 1u;
            flush_full = 1;
        }
    }

    /* Clear top [0..h_drawer) and bottom [h_ruler..h) bands to transparent before drawing active B1 UI */
    fb_zero_rows((uint8_t *)bits, stride, 0, h_drawer);
    fb_zero_rows((uint8_t *)bits, stride, h_ruler, h);

    fb_ctx_t ctx = { (uint8_t *)bits, w, h, stride, fmt };
    ui_draw_overlay_on_fb(&ctx);

    if (flush_full) {
        fb_flush_cache_rows((uint8_t *)bits, stride, 0, h);
    } else {
        fb_flush_cache_rows((uint8_t *)bits, stride, 0, h_drawer);
        fb_flush_cache_rows((uint8_t *)bits, stride, h_ruler, h);
    }
    (void)dcal_ui_bmp_wunlock_plt(dst_bmp);
    if (copy_src_bmp != 0) {
        g_ui.skip_next_pre_present = 1u;
        __asm__ volatile ("dmb ish" ::: "memory");
    }
    return 0;
}

static void ui_trigger_osd_repaint(void) {
    void *ge = dcal_ui_gfxeng_plt();
    if (ge) {
        __atomic_store_n(&g_ui.gfxeng, ge, __ATOMIC_RELEASE);
        ((volatile uint8_t *)ge)[0x310] = 0u;
        ((volatile uint8_t *)ge)[0x32a] = 0u;
    }
    __asm__ volatile ("dmb ish" ::: "memory");
    dcal_ui_draw_state_var = 0u;
}

/* Worker-thread safe UI wakeup called from ap_dcal_bridge.c after async SD probe/import completes.
 * ZERO Sony PLT calls; simply clears dirty flags & draw_state=0 so Sony's static-Playback UI loop
 * runs port_dcal_ui_draw_fb() -> ui_sync_sd_profile(0) -> ap_dcal_ui_pre_present() automatically. */
void ap_dcal_ui_on_sd_probe_done(void) {
    if (!__atomic_load_n(&g_ui.open, __ATOMIC_ACQUIRE))
        return;
    void *ge = __atomic_load_n(&g_ui.gfxeng, __ATOMIC_ACQUIRE);
    if (ge) {
        ((volatile uint8_t *)ge)[0x310] = 0u;
        ((volatile uint8_t *)ge)[0x32a] = 0u;
    }
    __asm__ volatile ("dmb ish" ::: "memory");
    dcal_ui_draw_state_var = 0u;
}

static void ui_open_overlay(void) {
    ap_dcal_stage0_enable();
    if (!g_ui.pre_present_registered) {
        (void)dcal_ui_reg_draw_comp_plt(ap_dcal_ui_pre_present, DCAL_PRE_PRESENT_MAGIC);
        g_ui.pre_present_registered = 1u;
    }
    ui_load_state_from_bridge();
    ap_dcal_bridge_request_sd_probe();
    g_ui.lang = ui_cur_lang();
    const volatile uint32_t *m = native_mode();
    g_ui.open_mode = m ? *m : 0u;
    g_ui.pending_open = 0u;
    g_ui.need_menu_close_retry = 0u;
    g_ui.skip_next_pre_present = 0u;
    g_ui.mid_sync_valid = 0u;
    g_ui.mid_sync_a = 0;
    g_ui.mid_sync_b = 0;
    g_ui.focus_zone = FOCUS_DOCK;
    g_ui.param_sel = UI_P_TEMP;
    g_ui.dock_on_reset = 0u;
    g_ui.top_sel = TOP_BACK;
    g_ui.drawer_open = 0u;
    g_ui.drawer_sel = g_ui.preset_idx;
    g_ui.peeking = 0u;
    g_ui.touch_down = 0u;
    g_ui.touch_id = 0u;
    g_ui.touch_mode = TOUCH_NONE;
    __asm__ volatile ("dmb ish" ::: "memory");
    g_ui.open = 1u;
    __asm__ volatile ("dmb ish" ::: "memory");
    ui_trigger_osd_repaint();
}

static void ui_close_overlay(void) {
    if (!g_ui.open) return;
    if (g_ui.hold_bypass) {
        g_ui.hold_bypass = 0u;
        ui_push_live(DCAL_DIRTY_FLAGS);
    }
    /* Auto-save modifications cleanly to /setting/dcal.bin on exit */
    if (g_ui.unsaved)
        ui_save_now();
    g_ui.open = 0u;
    __asm__ volatile ("dmb ish" ::: "memory");
    g_ui.pending_open = 0u;
    g_ui.pending_profile_apply = 0u;
    g_ui.need_menu_close_retry = 0u;
    g_ui.skip_next_pre_present = 0u;
    g_ui.drawer_open = 0u;
    g_ui.peeking = 0u;
    g_ui.touch_down = 0u;
    g_ui.touch_mode = TOUCH_NONE;
    g_ui.swallow_rel = 0u;
    g_ui.mid_sync_valid = 0u;
    g_ui.mid_sync_a = 0;
    g_ui.mid_sync_b = 0;
    ui_trigger_osd_repaint();
}

/* Authoritative ScreenManager Menu check matching Sony ScreenManager::getTopScreenId (0x01ed69f8) */
static int is_menu_screen_id(uint32_t sid) {
    return ((sid >= 0x2d4u && sid <= 0x2d7u) ||
            (sid >= 0x2edu && sid <= 0x2efu) ||
            sid == 0x2f1u || sid == 0x2f2u);
}

static int screen_mgr_has_menu_open(void *screen_mgr) {
    if (!screen_mgr) return 0;
    const uintptr_t *slots = (const uintptr_t *)((const uint8_t *)screen_mgr + 0x398u);
    const uint32_t  *ids   = (const uint32_t  *)((const uint8_t *)screen_mgr + 0x3b8u);
    for (int i = 0; i < 4; i++) {
        if (slots[i] != 0u && is_menu_screen_id(ids[i]))
            return 1;
    }
    return 0;
}

static void ui_send_synthetic_key(void *screen_mgr, uint32_t ev_id) {
    if (!screen_mgr || g_ui.in_synthetic_dispatch) return;
    g_ui.in_synthetic_dispatch = 1u;
    for (uint32_t i = 0u; i < 94u; i++)
        g_ui.synthetic_ev[i] = 0u;
    g_ui.synthetic_ev[2] = ev_id;
    (void)dcal_ui_dispatch_event_orig(screen_mgr, g_ui.synthetic_ev, 0u, 0u);
    g_ui.in_synthetic_dispatch = 0u;
}

static void ui_try_close_main_menu(void *screen_mgr) {
    if (!screen_mgr || g_ui.in_synthetic_dispatch) return;
    if (g_ui.pending_open == 1u)
        g_ui.pending_open = 2u;
    g_ui.need_menu_close_retry = 0u;
    if (!screen_mgr_has_menu_open(screen_mgr))
        return;
    const volatile uint32_t *m = native_mode();
    uint32_t cur_m = m ? *m : 0u;
    if (cur_m == 4u) {
        ui_send_synthetic_key(screen_mgr, EV_PLAY_ON);
        ui_send_synthetic_key(screen_mgr, EV_PLAY_OFF);
    } else {
        for (int tries = 0; tries < 2 && screen_mgr_has_menu_open(screen_mgr); tries++) {
            ui_send_synthetic_key(screen_mgr, EV_MENU_ON);
            ui_send_synthetic_key(screen_mgr, EV_MENU_OFF);
        }
    }
}

/* ============================================================================
 * Native Setup -> Finder/Monitor Menu Entry Callbacks (MID 0x42c @ 0x5933850)
 * ============================================================================ */

uint32_t port_dcal_menu_is_disabled(void) {
    return 0u;
}

uint32_t port_dcal_menu_get_val(void) {
    return 0u;
}

static void ui_menu_reset_all(uint32_t mark_clicked) {
    g_ui.menu_reset_just_clicked = mark_clicked;
    g_ui.pending_open = 0u;
    g_ui.need_menu_close_retry = 0u;
    ap_dcal_stage0_enable();
    for (int i = 0; i < UI_PARAMS; i++) {
        g_ui.val[i] = 0;
        g_ui.base_val[i] = 0;
    }
    g_ui.preset_idx = UI_PRESET_CUSTOM;
    g_ui.bypass = 0u;
    g_ui.hold_bypass = 0u;
    g_ui.unsaved = 0u;
    g_ui.use_base_profile = 0u;
    g_ui.profile_modified = 1u;
    g_ui.profile_off = 1u;
    g_ui.user_modified = 1u;
    (void)ap_dcal_bridge_post_reset();
}

void port_dcal_menu_set_val(uint32_t raw) {
    if (raw == 0u) {
        g_ui.menu_reset_just_clicked = 0u;
        ap_dcal_stage0_enable();
        ap_dcal_bridge_request_sd_probe();
        if (!g_ui.open)
            g_ui.pending_open = 1u;
    } else if (raw == 1u) {
        ui_menu_reset_all(1u);
    }
}

void port_dcal_menu_commit(uint32_t alias) {
    if (alias == 0xca3u) {
        if (g_ui.menu_reset_just_clicked) {
            g_ui.menu_reset_just_clicked = 0u;
            return;
        }
        ap_dcal_stage0_enable();
        ap_dcal_bridge_request_sd_probe();
        if (!g_ui.open && g_ui.pending_open == 0u)
            g_ui.pending_open = 1u;
    } else if (alias == 0xca4u) {
        ui_menu_reset_all(0u);
    }
}

/* ============================================================================
 * Hook 1: GraphicsEngine::drawFramebuffer() @ 0x01840094
 * ============================================================================ */

int32_t port_dcal_ui_draw_fb(void *gfxeng) {
    if (gfxeng)
        __atomic_store_n(&g_ui.gfxeng, gfxeng, __ATOMIC_RELEASE);
    if (!g_ui.open && g_ui.pending_open != 0u) {
        if (!g_ui.screen_mgr || !screen_mgr_has_menu_open(g_ui.screen_mgr)) {
            ui_open_overlay();
            if (gfxeng) {
                ((volatile uint8_t *)gfxeng)[0x310] = 0u;
                ((volatile uint8_t *)gfxeng)[0x32a] = 0u;
            }
            return dcal_ui_draw_fb_plt(gfxeng);
        } else {
            if (g_ui.pending_open == 1u) {
                g_ui.need_menu_close_retry = 1u;
                g_ui.pending_open = 2u;
            } else {
                g_ui.pending_open++;
                if (g_ui.pending_open == 12u) {
                    g_ui.need_menu_close_retry = 1u;
                } else if (g_ui.pending_open >= 90u) {
                    g_ui.pending_open = 0u;
                    g_ui.need_menu_close_retry = 0u;
                }
            }
        }
    }
    if (g_ui.open) {
        ui_sync_sd_profile(0);
        const volatile uint32_t *m = native_mode();
        uint32_t cur_m = m ? *m : 0u;
        if (cur_m != g_ui.open_mode || (g_ui.screen_mgr && screen_mgr_has_menu_open(g_ui.screen_mgr))) {
            ui_close_overlay();
            if (gfxeng) {
                ((volatile uint8_t *)gfxeng)[0x310] = 0u;
                ((volatile uint8_t *)gfxeng)[0x32a] = 0u;
            }
        }
    }
    return dcal_ui_draw_fb_plt(gfxeng);
}

/* ============================================================================
 * Hook 2: Canonical Hardware Button & Dial Dispatcher @ 0x01f069b4
 *   Whitelist-only consumption! System/model/timer/shutter events pass untouched.
 * ============================================================================ */

static void ui_nav_horiz(int32_t dir) {
    if (g_ui.focus_zone == FOCUS_TOP) {
        g_ui.top_sel = (g_ui.top_sel + TOP_SLOTS + (uint32_t)(dir > 0 ? 1 : -1)) % TOP_SLOTS;
    } else if (g_ui.focus_zone == FOCUS_DRAWER && g_ui.drawer_open) {
        g_ui.drawer_sel = (g_ui.drawer_sel + UI_PRESETS + (uint32_t)(dir > 0 ? 1 : -1)) % UI_PRESETS;
    } else {
        /* FOCUS_DOCK: cycle 0..7 (8 params) <-> 8 ([重置]) */
        int32_t idx = g_ui.dock_on_reset ? UI_PARAMS : g_ui.param_sel;
        idx = (idx + (UI_PARAMS + 1) + (dir > 0 ? 1 : -1)) % (UI_PARAMS + 1);
        if (idx == UI_PARAMS) {
            g_ui.dock_on_reset = 1u;
        } else {
            g_ui.dock_on_reset = 0u;
            g_ui.param_sel = idx;
        }
    }
    ui_request_redraw();
}

static void ui_nav_vert(int32_t dir) {
    /* dir < 0 = UP, dir > 0 = DOWN */
    if (dir < 0) {
        if (g_ui.focus_zone == FOCUS_DOCK) {
            g_ui.focus_zone = g_ui.drawer_open ? FOCUS_DRAWER : FOCUS_TOP;
        } else if (g_ui.focus_zone == FOCUS_DRAWER) {
            g_ui.focus_zone = FOCUS_TOP;
        } else {
            g_ui.focus_zone = FOCUS_DOCK;
        }
    } else {
        if (g_ui.focus_zone == FOCUS_TOP) {
            g_ui.focus_zone = g_ui.drawer_open ? FOCUS_DRAWER : FOCUS_DOCK;
        } else if (g_ui.focus_zone == FOCUS_DRAWER) {
            g_ui.focus_zone = FOCUS_DOCK;
        } else {
            g_ui.focus_zone = FOCUS_TOP;
        }
    }
    ui_request_redraw();
}

static void ui_handle_enter(void) {
    if (g_ui.focus_zone == FOCUS_TOP) {
        if (g_ui.top_sel == TOP_BACK) {
            ui_close_overlay();
        } else if (g_ui.top_sel == TOP_TOGGLE) {
            ui_toggle_enable();
        } else if (g_ui.top_sel == TOP_PRESET) {
            g_ui.drawer_open ^= 1u;
            if (g_ui.drawer_open) {
                g_ui.drawer_sel = g_ui.preset_idx;
                g_ui.focus_zone = FOCUS_DRAWER;
            }
            ui_request_redraw();
        } else if (g_ui.top_sel == TOP_PROFILE) {
            ui_click_profile();
        } else if (g_ui.top_sel == TOP_COMPARE) {
            ui_toggle_compare();
        }
    } else if (g_ui.focus_zone == FOCUS_DRAWER && g_ui.drawer_open) {
        ui_apply_preset(g_ui.drawer_sel);
    } else {
        if (g_ui.dock_on_reset)
            ui_trigger_reset();
        else
            ui_adjust_param(g_ui.param_sel, 0);
    }
}

uint32_t port_dcal_ui_dispatch_event(void *screen_mgr, void *ev, uint32_t w2, uint32_t w3) {
    if (screen_mgr)
        g_ui.screen_mgr = screen_mgr;
    if (!ev)
        return dcal_ui_dispatch_event_orig(screen_mgr, ev, w2, w3);

    uint32_t ev_type = *(const uint32_t *)((const uint8_t *)ev + 0u);
    uint32_t ev_id   = *(const uint32_t *)((const uint8_t *)ev + 8u);

    if (!g_ui.open) {
        if (ev_type == 0u && g_ui.swallow_key_off != 0u) {
            uint32_t expected_off = g_ui.swallow_key_off;
            if (ev_id == expected_off) {
                g_ui.swallow_key_off = 0u;
                return w2;
            }
            if ((ev_id & 0xFFFF0000u) == 0x02010000u || (ev_id & 0xFFFF0000u) == 0x02020000u)
                g_ui.swallow_key_off = 0u;
        }
        uint32_t r = dcal_ui_dispatch_event_orig(screen_mgr, ev, w2, w3);
        if (!g_ui.open && (g_ui.pending_open == 1u || g_ui.need_menu_close_retry))
            ui_try_close_main_menu(screen_mgr);
        return r;
    }

    const volatile uint32_t *m = native_mode();
    uint32_t cur_m = m ? *m : 0u;
    if (cur_m != g_ui.open_mode || (screen_mgr && screen_mgr_has_menu_open(screen_mgr))) {
        ui_close_overlay();
        return dcal_ui_dispatch_event_orig(screen_mgr, ev, w2, w3);
    }
    ui_sync_sd_profile(1);
    if (ev_type != 0u)
        return dcal_ui_dispatch_event_orig(screen_mgr, ev, w2, w3);

    switch (ev_id) {
    case EV_MENU_ON:
        if (g_ui.drawer_open) {
            g_ui.drawer_open = 0u;
            g_ui.focus_zone = FOCUS_DOCK;
            ui_request_redraw();
            return w2;
        }
        ui_close_overlay();
        g_ui.swallow_key_off = EV_MENU_OFF;
        return w2;
    case EV_MENU_OFF:
    case EV_PLAY_OFF:
        return w2;

    case EV_PLAY_ON: {
        uint32_t was_pb = (g_ui.open_mode == 4u) ? 1u : 0u;
        ui_close_overlay();
        if (was_pb) {
            g_ui.swallow_key_off = EV_PLAY_OFF;
            return w2;
        }
        return dcal_ui_dispatch_event_orig(screen_mgr, ev, w2, w3);
    }

    case EV_CAP_ON:
    case EV_STILL_SHOOT_ON:
    case EV_KEY_SHUTTER_ON:
    case EV_CUSTOM_MOVIE_ON:
    case EV_S1_S2_ON:
    case EV_STARTSTOP_ON:
    case EV_AFON_ON:
    case EV_CUSTOM_AFON_ON:
    case EV_FN_ON:
    case EV_POWER_ON:
    case EV_POWER_OFF:
    case EV_MODE_DIAL:
    case EV_EXP_MODE_ON:
        ui_close_overlay();
        return dcal_ui_dispatch_event_orig(screen_mgr, ev, w2, w3);

    /* All 4 Hardware Rotary Dials -> immediately adjust active parameter (+1 / -1) */
    case EV_WHEEL_R:
    case EV_WHEEL2_R:
    case EV_WHEEL3_R:
    case EV_WHEEL2_SUB_R:
        g_ui.drawer_open = 0u;
        g_ui.focus_zone = FOCUS_DOCK;
        g_ui.dock_on_reset = 0u;
        ui_adjust_param(g_ui.param_sel, g_ui.val[g_ui.param_sel] + 1);
        return w2;

    case EV_WHEEL_L:
    case EV_WHEEL2_L:
    case EV_WHEEL3_L:
    case EV_WHEEL2_SUB_L:
        g_ui.drawer_open = 0u;
        g_ui.focus_zone = FOCUS_DOCK;
        g_ui.dock_on_reset = 0u;
        ui_adjust_param(g_ui.param_sel, g_ui.val[g_ui.param_sel] - 1);
        return w2;

    /* Up / Down -> navigate cleanly between Top Bar, Preset Drawer, and Bottom Dock */
    case EV_UP_ON:
    case EV_UP_REP:
    case EV_MULTI_UP_ON:
    case EV_MULTI_UP_REP:
        ui_nav_vert(-1);
        return w2;

    case EV_DOWN_ON:
    case EV_DOWN_REP:
    case EV_MULTI_DOWN_ON:
    case EV_MULTI_DOWN_REP:
        ui_nav_vert(+1);
        return w2;

    /* Left / Right -> navigate items within active zone */
    case EV_LEFT_ON:
    case EV_LEFT_REP:
    case EV_MULTI_LEFT_ON:
    case EV_MULTI_LEFT_REP:
        ui_nav_horiz(-1);
        return w2;

    case EV_RIGHT_ON:
    case EV_RIGHT_REP:
    case EV_MULTI_RIGHT_ON:
    case EV_MULTI_RIGHT_REP:
        ui_nav_horiz(+1);
        return w2;

    case EV_ENTER_ON:
    case EV_MULTI_ENTER_ON:
        ui_handle_enter();
        return w2;

    case EV_DELETE_ON:
        ui_toggle_compare();
        return w2;

    case EV_UP_OFF:
    case EV_DOWN_OFF:
    case EV_LEFT_OFF:
    case EV_RIGHT_OFF:
    case EV_ENTER_OFF:
    case EV_ENTER_REP:
    case EV_MULTI_UP_OFF:
    case EV_MULTI_DOWN_OFF:
    case EV_MULTI_LEFT_OFF:
    case EV_MULTI_RIGHT_OFF:
    case EV_MULTI_ENTER_OFF:
    case EV_MULTI_ENTER_REP:
    case EV_DELETE_OFF:
    case EV_DELETE_REP:
        return w2;

    default:
        return dcal_ui_dispatch_event_orig(screen_mgr, ev, w2, w3);
    }
}

uint32_t port_dcal_ui_dispatch_event_sys(void *screen_mgr, void *ev, uint32_t w2, uint32_t w3) {
    if (screen_mgr)
        g_ui.screen_mgr = screen_mgr;
    if (g_ui.open)
        ui_sync_sd_profile(1);
    uint32_t r = dcal_ui_dispatch_event_orig(screen_mgr, ev, w2, w3);
    if (!g_ui.open && (g_ui.pending_open == 1u || g_ui.need_menu_close_retry))
        ui_try_close_main_menu(screen_mgr);
    return r;
}

void port_dcal_ui_post_touch_process(void *screen_mgr, void *arg1) {
    if (screen_mgr)
        g_ui.screen_mgr = screen_mgr;
    dcal_ui_post_touch_orig(screen_mgr, arg1);
    if (!g_ui.open && (g_ui.pending_open == 1u || g_ui.need_menu_close_retry))
        ui_try_close_main_menu(screen_mgr);
}

/* ============================================================================
 * Hook 3: Touchscreen Intercept (B1 Top Bar, Preset Drawer, Physical-Wheel Ruler, 8-Param Dock)
 * ============================================================================ */

static void ui_handle_touch_press(int32_t x, int32_t y) {
    g_ui.touch_down = 1u;
    g_ui.touch_mode = TOUCH_NONE;

    /* 1. Top Bar (y = 0..56): 5 slots */
    if (y < TOP_Y1) {
        if (x < TOP_X_BACK_END) {
            uint32_t tid = g_ui.touch_id;
            ui_close_overlay();
            g_ui.swallow_rel = 1u;
            g_ui.swallow_id = tid;
            return;
        }
        if (x < TOP_X_TOGGLE_END) {
            g_ui.drawer_open = 0u;
            g_ui.focus_zone = FOCUS_TOP;
            g_ui.top_sel = TOP_TOGGLE;
            ui_toggle_enable();
            return;
        }
        if (x < TOP_X_PRESET_END) {
            g_ui.focus_zone = FOCUS_TOP;
            g_ui.top_sel = TOP_PRESET;
            g_ui.drawer_open ^= 1u;
            if (g_ui.drawer_open) {
                g_ui.drawer_sel = g_ui.preset_idx;
                g_ui.focus_zone = FOCUS_DRAWER;
            }
            ui_request_redraw();
            return;
        }
        if (x < TOP_X_PROFILE_END) {
            g_ui.drawer_open = 0u;
            g_ui.focus_zone = FOCUS_TOP;
            g_ui.top_sel = TOP_PROFILE;
            ui_click_profile();
            return;
        }
        /* Slot 4: 按住对比原色 (hold to compare raw) */
        g_ui.drawer_open = 0u;
        g_ui.focus_zone = FOCUS_TOP;
        g_ui.top_sel = TOP_COMPARE;
        g_ui.touch_mode = TOUCH_COMPARE;
        if (!g_ui.hold_bypass) {
            g_ui.hold_bypass = 1u;
            ui_push_live(DCAL_DIRTY_FLAGS);
            ui_request_redraw();
        }
        return;
    }

    /* 2. Preset Drawer (y = 56..108 when open) */
    if (g_ui.drawer_open && y < DRAWER_Y1) {
        uint32_t idx = (uint32_t)clamp_i32((x * (int32_t)UI_PRESETS) / UI_VW, 0, (int32_t)UI_PRESETS - 1);
        ui_apply_preset(idx);
        return;
    }

    /* 3. Photo Canvas Backdrop (y = 56..390): dismiss drawer if open, else press-hold raw compare */
    if (y < RULER_Y0) {
        if (g_ui.drawer_open) {
            g_ui.drawer_open = 0u;
            g_ui.focus_zone = FOCUS_DOCK;
            ui_request_redraw();
            return;
        }
        g_ui.touch_mode = TOUCH_COMPARE;
        if (!g_ui.hold_bypass) {
            g_ui.hold_bypass = 1u;
            ui_push_live(DCAL_DIRTY_FLAGS);
            ui_request_redraw();
        }
        return;
    }

    /* 4. Ruler Bar (y = 390..430) */
    if (y < DOCK_Y0) {
        uint32_t had_drawer = g_ui.drawer_open;
        g_ui.drawer_open = 0u;
        if (x <= RULER_VAL_X1) {
            /* Tap active parameter label -> zero active parameter */
            g_ui.focus_zone = FOCUS_DOCK;
            g_ui.dock_on_reset = 0u;
            int32_t before = g_ui.val[g_ui.param_sel];
            ui_adjust_param(g_ui.param_sel, 0);
            if (had_drawer && g_ui.val[g_ui.param_sel] == before)
                ui_request_redraw();
            return;
        }
        if (x >= RULER_RST_X0) {
            /* Tap [重置] -> reset all 8 parameters & delete /setting/dcal.bin */
            g_ui.focus_zone = FOCUS_DOCK;
            g_ui.dock_on_reset = 1u;
            ui_trigger_reset();
            return;
        }
        /* Center Physical-Wheel Ruler: drag left (+1/9px) / right (-1/9px) + Drag-to-Peek; tap L/R = -1/+1 */
        g_ui.focus_zone = FOCUS_DOCK;
        g_ui.dock_on_reset = 0u;
        g_ui.touch_mode = TOUCH_RULER;
        g_ui.drag_start_x = x;
        g_ui.drag_last_x = x;
        g_ui.drag_accum_px = 0;
        g_ui.drag_moved = 0u;
        if (had_drawer)
            ui_request_redraw();
        return;
    }

    /* 5. Bottom 8-Parameter Dock (y = 430..480) */
    g_ui.drawer_open = 0u;
    g_ui.focus_zone = FOCUS_DOCK;
    g_ui.dock_on_reset = 0u;
    g_ui.param_sel = clamp_i32(x / DOCK_CELL_W, 0, UI_PARAMS - 1);
    ui_request_redraw();
}

static void ui_handle_ruler_drag(int32_t x) {
    int32_t total_dx = x - g_ui.drag_start_x;
    int32_t abs_dx = (total_dx < 0) ? -total_dx : total_dx;
    int peek_changed = 0;
    if (!g_ui.drag_moved && abs_dx >= RULER_PEEK_DX) {
        g_ui.drag_moved = 1u;
        g_ui.peeking = 1u;
        peek_changed = 1;
    }
    if (g_ui.drag_moved) {
        int32_t delta = x - g_ui.drag_last_x;
        g_ui.drag_last_x = x;
        g_ui.drag_accum_px += delta;
        /* Physical-wheel semantics (matching ZVE10-Plugin): drag left (dx<0) -> +1, drag right (dx>0) -> -1 */
        int32_t steps = 0;
        while (g_ui.drag_accum_px <= -RULER_STEP_PX) {
            g_ui.drag_accum_px += RULER_STEP_PX;
            steps++;
        }
        while (g_ui.drag_accum_px >= RULER_STEP_PX) {
            g_ui.drag_accum_px -= RULER_STEP_PX;
            steps--;
        }
        if (steps != 0) {
            int32_t before = g_ui.val[g_ui.param_sel];
            ui_adjust_param(g_ui.param_sel, before + steps);
            if (g_ui.val[g_ui.param_sel] == before && peek_changed)
                ui_request_redraw();
        } else if (peek_changed) {
            ui_request_redraw();
        }
    }
}

void port_dcal_ui_post_mouse_move(void *ws, uint32_t id, int32_t x, int32_t y, const void *msec) {
    if (g_ui.swallow_rel && id == g_ui.swallow_id)
        return;
    if (!g_ui.open) {
        dcal_ui_post_mouse_move_plt(ws, id, x, y, msec);
        return;
    }
    if (!g_ui.touch_down || id == g_ui.touch_id) {
        g_ui.touch_x = x;
        g_ui.touch_y = y;
        if (g_ui.touch_down && g_ui.touch_mode == TOUCH_RULER)
            ui_handle_ruler_drag(x);
    }
}

void port_dcal_ui_post_mouse_press(void *ws, uint32_t id, uint32_t btn, const void *msec) {
    if (g_ui.swallow_rel && id == g_ui.swallow_id)
        g_ui.swallow_rel = 0u;
    if (!g_ui.open) {
        dcal_ui_post_mouse_press_plt(ws, id, btn, msec);
        return;
    }
    if (!g_ui.touch_down) {
        ui_sync_sd_profile(1);
        g_ui.touch_id = id;
        ui_handle_touch_press(g_ui.touch_x, g_ui.touch_y);
    }
}

void port_dcal_ui_post_mouse_rel(void *ws, uint32_t id, uint32_t btn, const void *msec) {
    if (g_ui.swallow_rel && id == g_ui.swallow_id) {
        g_ui.swallow_rel = 0u;
        return;
    }
    if (!g_ui.open) {
        dcal_ui_post_mouse_rel_plt(ws, id, btn, msec);
        return;
    }
    if (g_ui.touch_down && id == g_ui.touch_id) {
        uint32_t mode = g_ui.touch_mode;
        uint32_t was_drag = g_ui.drag_moved;
        int32_t  rel_x = g_ui.touch_x;
        g_ui.touch_down = 0u;
        g_ui.touch_mode = TOUCH_NONE;
        if (mode == TOUCH_RULER) {
            int was_peek = (g_ui.peeking != 0u);
            g_ui.peeking = 0u;
            if (!was_drag) {
                int32_t step = (rel_x < RULER_CX) ? -1 : +1;
                ui_adjust_param(g_ui.param_sel, g_ui.val[g_ui.param_sel] + step);
            } else if (was_peek) {
                ui_request_redraw();
            }
        } else if (mode == TOUCH_COMPARE && g_ui.hold_bypass) {
            g_ui.hold_bypass = 0u;
            ui_push_live(DCAL_DIRTY_FLAGS);
            ui_request_redraw();
        }
    }
}

/* Test / telemetry helper */
uint32_t ap_dcal_ui_is_open(void) {
    return g_ui.open;
}
