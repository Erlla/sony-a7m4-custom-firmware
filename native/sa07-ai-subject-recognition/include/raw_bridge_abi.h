/* Single source of truth for AP <-> plugin bridge & CP RAW format override ABI. */
#ifndef A7IV_RAW_BRIDGE_ABI_H
#define A7IV_RAW_BRIDGE_ABI_H

#include <stdint.h>

#define A7IV_AP_EXT_STATE_OFFSET   0x08F60000ULL
#define A7IV_AP_EXT_SELECTED_OFF   0x08F60008ULL
#define A7IV_AP_RAW_BRIDGE_OFFSET  0x08F60F00ULL
#define A7IV_AP_RAW_BRIDGE_MAGIC   0x5241574252494447ULL /* "RAWBRIDG" */

/* CP RAM control block for optional Layer-1 RAW format override (--raw-fmt). */
#define A7IV_CP_RAW_FMT_CTL_VA     0x01567FF0u
#define A7IV_CP_RAW_FMT_CTL_MAGIC  0x52415746u /* "RAWF" */

typedef struct {
    uint64_t magic;                                                        /* +0:  "RAWBRIDG" */
    uint64_t (*on_key)(int handle, void *ev);                              /* +8:  1=swallow, 0=passthrough */
    void (*on_layout)(uint32_t *layout_buf);                               /* +16: back-screen layout injector */
    void (*on_set_str)(void *sprite, uint32_t id);                         /* +24: 0x0200FFD0..0x0200FFEF */
    void *ui_updater;                                                      /* +32: captured ui_updater* */
    void (*on_rec_state)(void *, void *, void *, void *, void *);          /* +40: 0x241CB24 */
    void (*on_rec_dot)(void *, void *, void *, void *, void *);            /* +48: 0x241CC30 */
    void (*on_rec_time)(void *, void *, void *, void *, void *);           /* +56: 0x241CCAC */
    void (*on_rec_frame_lcd)(void *, void *);                              /* +64: 0x218D740 */
    void (*on_rec_frame_evf)(void *, void *);                              /* +72: 0x21981A8 */
    void (*on_power_off)(void);                                            /* +80: 0x35AE7B4 */
    volatile uint32_t usb_ssd_locked;                                      /* +88: !=0 greys out stock USB 1113/1120/1121 */
    uint32_t reserved_u32;                                                 /* +92: alignment padding */
    uint64_t (*on_leaf_caution)(const void *leaf);                         /* +96: 0x1C0EC78; 1=silent swallow */
    void (*on_layout_clk)(uint32_t *layout_buf);                           /* +104: Custom Creative Look layout injector */
    void (*on_set_str_clk)(void *sprite, uint32_t id);                     /* +112: 0x0200FF80..0x0200FFCF */
    void (*on_cl_send_ipc)(void *msg, void (*orig)(void *));               /* +120: 0x0351A738 stock CL IPC notify */
    /* Note: All official 6.02 callers of sub_242F2D4 (Fn 12-tile), sub_242F454 (LiveView/EVF OSD),
     * and sub_2E35EE8 (526 save) read *(a2+60) or ignore w0, so void callbacks match the ABI. */
    void (*on_af_fn_icon)(void *a1, void *a2, void *a3, void *a4,
                          void (*orig)(void *, void *, void *, void *));   /* +128: 0x0242F2D4 Fn 12-tile AF icon */
    void (*on_af_osd_icon)(void *a1, void *a2, void *a3, void *a4,
                           void (*orig)(void *, void *, void *, void *));  /* +136: 0x0242F454 LiveView/EVF OSD AF icon */
    uint32_t (*on_af_sw_get)(int idx, uint32_t (*orig)(int));              /* +144: 0x02E2F0F8 526 checkbox read */
    void (*on_af_sw_set)(int idx, uint8_t checked,
                         void (*orig)(int, uint8_t));                      /* +152: 0x02E35EE8 526 checkbox save */
} a7iv_raw_plugin_bridge_t;

_Static_assert(sizeof(a7iv_raw_plugin_bridge_t) == 160u, "a7iv_raw_plugin_bridge_t ABI size");

/* Legacy A7M4_* aliases kept for unmodified existing business modules */
#define A7M4_AP_EXT_STATE_OFFSET   A7IV_AP_EXT_STATE_OFFSET
#define A7M4_AP_EXT_SELECTED_OFF   A7IV_AP_EXT_SELECTED_OFF
#define A7M4_AP_RAW_BRIDGE_OFFSET  A7IV_AP_RAW_BRIDGE_OFFSET
#define A7M4_AP_RAW_BRIDGE_MAGIC   A7IV_AP_RAW_BRIDGE_MAGIC
#define A7M4_CP_RAW_FMT_CTL_VA     A7IV_CP_RAW_FMT_CTL_VA
#define A7M4_CP_RAW_FMT_CTL_MAGIC  A7IV_CP_RAW_FMT_CTL_MAGIC
typedef a7iv_raw_plugin_bridge_t   a7m4_raw_plugin_bridge_t;

#endif /* A7IV_RAW_BRIDGE_ABI_H */
