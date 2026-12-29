/*
 * sq_custom_ap.c — Stage 1C PH[28] S&Q & Cross-Dial Movie Format Policy:
 *   - S&Q Mode Policy (4KFF, 3.5K OG, and 3.5K->HD at 60p/50p)
 *   - Per-Format Cross-Dial Slot Isolation: BOTH Normal Movie Carrier Slots (s4k[0..5], shd[0..2]
 *     -> /setting/og_carrier_slots.dat on MR0, volatile g_sq_nm_mr_slots on MR!=0) AND S&Q 9-Slots
 *     (0x0556..0x0558, 0x0560..0x056a -> /setting/og_sq_slots.dat on MR0, volatile g_sq_mr_slots
 *     on MR!=0) across Normal Movie, True S&Q, Still, AND Playback (+0 B PH[26])
 *   - 100% Cross-Dial 3.5K->HD (5645 & 5646) 120p/100p & 120/100fps Removal across Normal Movie,
 *     True S&Q, Still, & Playback (Stock 138 & Timelapse 100% untouched; +0 B PH[26])
 *
 * Wired into all 5 PH[26] sq_seam_sites exported by the mainline AP build:
 *   1. sq_is_true_sq_hook              (bl @ sq_is_true_sq_stub)
 *   2. sq_mode_allowed_hook            (bl @ sq_mode_allowed_stub)
 *   3. sq_ff_crop_override_hook        (bl @ sq_ff_crop_override_stub)
 *   4. sq_on_enter_policy_hook         (bl @ sq_on_enter_policy_stub)
 *   5. sq_cap_fps_option_disabled_hook (bl @ sq_cap_fps_option_disabled_stub)
 *
 * And 4 PH[26] carrier-slot call-site groups (14 sites, +0 B PH[26] delta):
 *   6. sq_slots_save_carrier_hook      (7 BLs -> save_current_carrier_state_if_applicable)
 *   7. sq_slots_apply_target_hook      (3 BLs -> apply_target_carrier_params)
 *   8. sq_slots_restore_stock_hook     (2 sites -> og_movie_adapter_restore_stock_alias)
 *   9. sq_slots_set_ff_hook            (2 BLs -> set_ff_carrier_fps)
 *
 * And 8 PH[26] 3.5K->HD 120p/100p removal hook groups (16 sites, +0 B PH[26] delta):
 *  10. sq_og_35k_hd_active_hook        (B @ og_35k_hd_active entry; covers vis 0x37/38/3c, dis 0x86/87)
 *  11. sq_option_vis_predicate_tail_hook (B @ og_native_option_vis_predicate fallback -> 0x1c9f0c4;
 *                                         hides MID 81 vis 0x8a/0x8b & MID 86 vis 0xa1/0xa2 for 5645 & 5646)
 *  12. sq_custom_option_disabled_hook  (2 BLs -> custom_option_disabled; live vtB bypass for all 7 aliases:
 *                                         0x00af/0x00b0/0x00b4, 0x0143/0x0144, 0x015b/0x015c)
 *  13. sq_cap_fps_val_ok_hook          (6 BLs -> sq_cap_fps_val_ok; blocks cf 2/3 on BOTH 5645 & 5646)
 *  14. sq_mr_cp_pre_entry_hook + sq_carrier_ok_clamp_shd_mr_hook
 *  15. sq_before_cp_format_entry_hook + sq_carrier_ok_clamp_shd_cpfmt_hook
 *  16. sq_carrier_ok_clamp_shd_reconcile_hook
 *  17. sq_carrier_slots_load_hook      (1 BL -> og_carrier_slots_load in ensure_carrier_slots_loaded)
 *
 * And 3 PH[26] Normal Movie hint/resolve lookup hooks (5 BLs in og_build_ordinary_hint &
 * adapter_resolve, +0 B PH[26] delta):
 *  18. sq_nm_restore_s4k_fps_hook      (2 BLs -> restore_s4k_fps_for)
 *  19. sq_nm_restore_s4k_quality_hook  (2 BLs -> restore_s4k_quality_for)
 *  20. sq_nm_restore_shd_fps_hook      (1 BL  -> restore_shd_fps_for, 3-arg DAE ABI)
 *
 * Strict constraints:
 *   - Compiled freestanding PIC into Stage 1C PH[28] RX / PH[29] RW.
 *   - 0 .data, 0 relocs, 0 ARMv8.1 LSE atomics, 0 FP/SIMD, 0 libc dependencies.
 *   - Timelapse (g_exposure_mode in {24..29}) remains 100% stock: suspends live
 *     4KFF via og_sq_suspend_ff() preserving uc4k60.intent & og_mr_slots.dat[0].
 *   - Stock XAVC S HD (138) remains 100% untouched across Normal Movie, True S&Q, Still, & Playback
 *     (including full preservation of 120p/100p fps=5/6 + PRM 0x0541 q120={18,22}).
 */
#if defined(__clang__) && defined(__aarch64__)
#pragma clang attribute push (__attribute__((target("no-neon,no-fp-armv8,no-sha2,no-aes"))), apply_to = function)
#endif

#include <stddef.h>
#include <stdint.h>

typedef int (*sq_native_predicate)(void);

/* Exact ABI mirror of src/movie_format.h og_movie_config (24 bytes). */
typedef struct {
    uint32_t mode;
    uint32_t format;
    uint32_t frame_rate;
    uint32_t quality;
    uint32_t width;
    uint32_t height;
} sq_og_movie_config_t;

_Static_assert(sizeof(sq_og_movie_config_t) == 24u, "sq_og_movie_config_t must be 24 bytes");

/* Exact ABI mirror of src/movie_format.h og_movie_observation (64 bytes on AArch64). */
typedef struct {
    sq_og_movie_config_t config; /* +0x00 (24 B) */
    uint64_t context_id;         /* +0x18 (8 B) */
    int32_t movie;               /* +0x20 */
    int32_t ntsc;                /* +0x24 */
    int32_t proxy;               /* +0x28 */
    int32_t recording;           /* +0x2c */
    int32_t writer_busy;         /* +0x30 */
    int32_t ready;               /* +0x34 */
    uint32_t readout;            /* +0x38 */
    uint32_t pad;                /* +0x3c */
} sq_og_movie_observation_t;

_Static_assert(sizeof(sq_og_movie_observation_t) == 64u, "sq_og_movie_observation_t must be 64 bytes");
_Static_assert(offsetof(sq_og_movie_observation_t, movie) == 0x20u, "obs.movie offset");
_Static_assert(offsetof(sq_og_movie_observation_t, ntsc) == 0x24u, "obs.ntsc offset");
_Static_assert(offsetof(sq_og_movie_observation_t, recording) == 0x2cu, "obs.recording offset");
_Static_assert(offsetof(sq_og_movie_observation_t, writer_busy) == 0x30u, "obs.writer_busy offset");

/* Exact ABI mirror of src/og_fw_sync.h og_carrier_slots (72 bytes) & og_carrier_file (84 bytes).
 * On Stock 138 (shd[0] ONLY), shd[0].q_valid bit 3 (0x08) & shd[0].rsv store PRM 0x0541
 * (SHD_Q120 in {18, 22}) and shd[0].fps allows 5 (120p NTSC) / 6 (100p PAL).
 * shd[1] (5645) and shd[2] (5646) strictly enforce fps <= 4, q_valid &= 0x07, rsv = 0. */
typedef struct {
    uint8_t fps_valid;
    uint8_t fps;
    uint8_t fps_ntsc;
    uint8_t q_valid;
    uint8_t q60;
    uint8_t q25;
    uint8_t q24;
    uint8_t rsv;
} sq_og_carrier_slot_t;

typedef struct {
    sq_og_carrier_slot_t s4k[6];
    sq_og_carrier_slot_t shd[3];
} sq_og_carrier_slots_t;

typedef struct {
    uint32_t magic;                  /* 0x3153434fu ("OCS1") */
    uint32_t schema;                 /* 1u */
    sq_og_carrier_slots_t slots;     /* 72 B */
    uint32_t check;                  /* og_carrier_checksum(&slots) */
} sq_og_carrier_file_t;              /* 84 B */

_Static_assert(sizeof(sq_og_carrier_slot_t) == 8u, "sq_og_carrier_slot_t must be 8 bytes");
_Static_assert(sizeof(sq_og_carrier_slots_t) == 72u, "sq_og_carrier_slots_t must be 72 bytes");
_Static_assert(sizeof(sq_og_carrier_file_t) == 84u, "sq_og_carrier_file_t must be 84 bytes");

/* Exact ABI mirror of src/og_fw_sync.h og_mr_table (32 bytes). */
typedef struct {
    uint8_t og_mode;
    uint8_t ff_mode; /* 0=none, 1=S4K FF (5638), 2=HS4K FF (5639) */
    uint8_t valid;
    uint8_t rsv;
} sq_og_mr_entry_t;

typedef struct {
    sq_og_mr_entry_t slot[8];
} sq_og_mr_table_t;

_Static_assert(sizeof(sq_og_mr_entry_t) == 4u, "sq_og_mr_entry_t must be 4 bytes");
_Static_assert(sizeof(sq_og_mr_table_t) == 32u, "sq_og_mr_table_t must be 32 bytes");

/* =========================================================================
 * 1. External Bindings (PC-Relative via Stage 1C Linker Script; 0 GOT)
 * ========================================================================= */
#pragma GCC visibility push(hidden)

extern const volatile uint32_t *sq_native_mode_get(void);          /* 0x028ecdf8 (system_mode) */
extern const volatile uint32_t *sq_native_exposure_mode_get(void); /* 0x02909cc8 (exposure_mode) */
extern const volatile uint32_t *sq_native_cap_fps_get(void);       /* 0x028f4660 (PRM 0x055c) */
extern const volatile uint32_t *native_ntsc_get(void);             /* 0x0290a420 (0=NTSC, 1=PAL) */
extern const volatile uint32_t *native_format_get(void);           /* 0x028f3ee0 (PRM 0x052c) */
extern const volatile uint32_t *native_proxy_get(void);            /* 0x028f5218 (PRM 0x05a7: 0=ON, 1=OFF) */
extern const volatile uint32_t *native_mr_slot_get(void);          /* 0x028ea800 */
extern const volatile uint32_t *native_mr_sub_get(void);           /* 0x028ea878 */

/* Verified Stock Normal Movie Carrier FPS & Quality PRMs (.act, .meta, set_fn) */
extern const volatile uint32_t *native_hs_frame_get(void);         /* 0x028f3f58 (PRM 0x052f .act) */
extern const volatile uint32_t *native_hs_frame_meta_get(void);    /* 0x028f3f6c (PRM 0x052f .meta) */
extern void                     native_hs_frame_set(uint32_t);     /* 0x01ccb6bc (MID 37 set) */

extern const volatile uint32_t *native_frame_get(void);            /* 0x028f3f80 (PRM 0x0530 .act) */
extern const volatile uint32_t *native_frame_meta_get(void);       /* 0x028f3f94 (PRM 0x0530 .meta) */
extern void                     native_s4k_frame_set(uint32_t);    /* 0x01ccb638 (MID 38 set) */

extern const volatile uint32_t *native_shd_frame_get(void);        /* 0x028f3fa8 (PRM 0x0531 .act) */
extern const volatile uint32_t *native_shd_frame_meta_get(void);   /* 0x028f3fbc (PRM 0x0531 .meta) */
extern void                     native_shd_frame_set(uint32_t);    /* 0x01ccb5b4 (MID 39 set) */

extern const volatile uint32_t *native_sihd_frame_get(void);       /* 0x028f3ff8 (PRM 0x0533 .act) */
extern const volatile uint32_t *native_sihd_frame_meta_get(void);  /* 0x028f400c (PRM 0x0533 .meta) */
extern void                     native_sihd_frame_set(uint32_t);   /* 0x01ccb4ac (MID 41 set) */

extern const volatile uint32_t *native_s4k60_quality_get(void);       /* 0x028f4110 (PRM 0x053a .act) */
extern const volatile uint32_t *native_s4k60_quality_meta_get(void);  /* 0x028f4124 (PRM 0x053a .meta) */
extern void                     native_s4k60_quality_set(uint32_t);   /* 0x01ccc424 (MID 48 set) */

extern const volatile uint32_t *native_s4k25_quality_get(void);       /* 0x028f4138 (PRM 0x053b .act) */
extern const volatile uint32_t *native_s4k25_quality_meta_get(void);  /* 0x028f414c (PRM 0x053b .meta) */
extern void                     native_s4k25_quality_set(uint32_t);   /* 0x01ccc3a0 (MID 49 set) */

extern const volatile uint32_t *native_quality_get(void);             /* 0x028f4160 (PRM 0x053c .act) */
extern const volatile uint32_t *native_quality_meta_get(void);        /* 0x028f4174 (PRM 0x053c .meta) */
extern void                     native_s4k24_quality_set(uint32_t);   /* 0x01ccc31c (MID 50 set) */

extern const volatile uint32_t *native_shd60_quality_get(void);       /* 0x028f41b0 (PRM 0x053e .act) */
extern const volatile uint32_t *native_shd60_quality_meta_get(void);  /* 0x028f41c4 (PRM 0x053e .meta) */
extern void                     native_shd60_quality_set(uint32_t);   /* 0x01ccc214 (MID 52 set) */

extern const volatile uint32_t *native_shd25_quality_get(void);       /* 0x028f41d8 (PRM 0x053f .act) */
extern const volatile uint32_t *native_shd25_quality_meta_get(void);  /* 0x028f41ec (PRM 0x053f .meta) */
extern void                     native_shd25_quality_set(uint32_t);   /* 0x01ccc190 (MID 53 set) */

extern const volatile uint32_t *native_shd24_quality_get(void);       /* 0x028f4200 (PRM 0x0540 .act) */
extern const volatile uint32_t *native_shd24_quality_meta_get(void);  /* 0x028f4214 (PRM 0x0540 .meta) */
extern void                     native_shd24_quality_set(uint32_t);   /* 0x01ccc10c (MID 54 set) */

extern const volatile uint32_t *native_shd120_quality_get(void);      /* 0x028f4228 (PRM 0x0541 .act) */
extern const volatile uint32_t *native_shd120_quality_meta_get(void); /* 0x028f423c (PRM 0x0541 .meta) */
extern void                     native_shd120_quality_set(uint32_t);  /* 0x01ccc088 (MID 55 set, Stock 138 only) */

extern void                     sq_stock_cap_fps_set(uint32_t raw);     /* 0x01ca1328 (MID 86 set) */
extern void                     sq_stock_cap_fps_commit(uint32_t alias);/* 0x01cd7290 (MID 86 commit) */
extern sq_native_predicate      sq_stock_option_predicate(uint32_t idx);/* 0x01c9f054 (stock HAITA dis) */
extern sq_native_predicate      sq_stock_option_vis_predicate(uint32_t idx); /* 0x01c9f0c4 (stock vis) */
/* Stock HAITA solver flush wrapper @ 0x0252fc78 (locks 0x2ee71e8 -> calls 0x0252fb04 -> unlocks 0x2ee6ec4;
 * NEVER triggers 0x02575944 Normal<->S&Q sync). */
extern void                     sq_stock_haita_flush(void);        /* 0x0252fc78 */

/* Stock S&Q Rec-FPS PRMs (Carriers 6/7/8: 0x0556, 0x0557, 0x0558) */
extern const volatile uint32_t *sq_stock_c6_rec_fps_get(void);     /* 0x028f4570 (PRM 0x0556 .act) */
extern const volatile uint32_t *sq_stock_c6_rec_fps_meta_get(void);/* 0x028f4584 (PRM 0x0556 .set) */
extern void                     sq_stock_c6_rec_fps_set(uint32_t); /* 0x01ccca54 (MID 79 set) */
extern const volatile uint32_t *sq_stock_c7_rec_fps_get(void);     /* 0x028f4598 (PRM 0x0557 .act) */
extern const volatile uint32_t *sq_stock_c7_rec_fps_meta_get(void);/* 0x028f45ac (PRM 0x0557 .set) */
extern void                     sq_stock_c7_rec_fps_set(uint32_t); /* 0x01ccc9d0 (MID 80 set) */
extern const volatile uint32_t *sq_stock_c8_rec_fps_get(void);     /* 0x028f45c0 (PRM 0x0558 .act) */
extern const volatile uint32_t *sq_stock_c8_rec_fps_meta_get(void);/* 0x028f45d4 (PRM 0x0558 .set) */
extern void                     sq_stock_c8_rec_fps_set(uint32_t); /* 0x01ccc94c (MID 81 set) */

/* Stock S&Q Record-Setting (Quality/Bitrate) PRMs (skip dormant col19=0 0x0562/0x0566). */
extern const volatile uint32_t *sq_stock_c6_q60_get(void);         /* 0x028f4700 (PRM 0x0560 .act) */
extern const volatile uint32_t *sq_stock_c6_q60_meta_get(void);    /* 0x028f4714 (PRM 0x0560 .set) */
extern void                     sq_stock_c6_q60_set(uint32_t);     /* 0x01ccd948 (MID 90 set) */
extern const volatile uint32_t *sq_stock_c6_q24_get(void);         /* 0x028f4728 (PRM 0x0561 .act) */
extern const volatile uint32_t *sq_stock_c6_q24_meta_get(void);    /* 0x028f473c (PRM 0x0561 .set) */
extern void                     sq_stock_c6_q24_set(uint32_t);     /* 0x01ccd8c4 (MID 91 set) */
extern const volatile uint32_t *sq_stock_c7_q60_get(void);         /* 0x028f4778 (PRM 0x0563 .act) */
extern const volatile uint32_t *sq_stock_c7_q60_meta_get(void);    /* 0x028f478c (PRM 0x0563 .set) */
extern void                     sq_stock_c7_q60_set(uint32_t);     /* 0x01ccd7bc (MID 93 set) */
extern const volatile uint32_t *sq_stock_c7_q25_get(void);         /* 0x028f47a0 (PRM 0x0564 .act) */
extern const volatile uint32_t *sq_stock_c7_q25_meta_get(void);    /* 0x028f47b4 (PRM 0x0564 .set) */
extern void                     sq_stock_c7_q25_set(uint32_t);     /* 0x01ccd738 (MID 94 set) */
extern const volatile uint32_t *sq_stock_c7_q24_get(void);         /* 0x028f47c8 (PRM 0x0565 .act) */
extern const volatile uint32_t *sq_stock_c7_q24_meta_get(void);    /* 0x028f47dc (PRM 0x0565 .set) */
extern void                     sq_stock_c7_q24_set(uint32_t);     /* 0x01ccd6b4 (MID 95 set) */
extern const volatile uint32_t *sq_stock_c8_q60_get(void);         /* 0x028f4818 (PRM 0x0567 .act) */
extern const volatile uint32_t *sq_stock_c8_q60_meta_get(void);    /* 0x028f482c (PRM 0x0567 .set) */
extern void                     sq_stock_c8_q60_set(uint32_t);     /* 0x01ccd5ac (MID 97 set) */
extern const volatile uint32_t *sq_stock_c8_q25_get(void);         /* 0x028f4840 (PRM 0x0568 .act) */
extern const volatile uint32_t *sq_stock_c8_q25_meta_get(void);    /* 0x028f4854 (PRM 0x0568 .set) */
extern void                     sq_stock_c8_q25_set(uint32_t);     /* 0x01ccd528 (MID 98 set) */
extern const volatile uint32_t *sq_stock_c8_q24_get(void);         /* 0x028f4868 (PRM 0x0569 .act) */
extern const volatile uint32_t *sq_stock_c8_q24_meta_get(void);    /* 0x028f487c (PRM 0x0569 .set) */
extern void                     sq_stock_c8_q24_set(uint32_t);     /* 0x01ccd4a4 (MID 99 set) */
extern const volatile uint32_t *sq_stock_c8_q120_get(void);        /* 0x028f4890 (PRM 0x056a .act) */
extern const volatile uint32_t *sq_stock_c8_q120_meta_get(void);   /* 0x028f48a4 (PRM 0x056a .set) */
extern void                     sq_stock_c8_q120_set(uint32_t);    /* 0x01ccd420 (MID 100 set) */

/* Mainline PH[26] movie adapter & PH[27] state bindings */
extern void     og_sq_suspend_ff(void);               /* non-destructive 4KFF suspend */
extern int      og_sq_ff_parked(void);                /* 1 = True S&Q & 4KFF parked (1..30fps) */
extern int      og_sq_mode_active(void);              /* 1 = S&Q or Timelapse exposure_mode */
extern int      og_movie_dial_active(void);           /* 1 = Normal Movie or True S&Q (0 in Still/TL) */
extern int      og_live_movie_active(void);           /* 1 = system_mode==3 && og_movie_dial_active */
extern int      og_movie_or_still_menu_allowed(void); /* 1 = Normal Movie, True S&Q, Still, or Playback; 0 = Timelapse */
extern uint32_t og_movie_adapter_active_mode(void);   /* 0..8 */
extern int      og_movie_adapter_busy(void);          /* 0 = AD_IDLE */
extern int      og_r358_ff_active(void);              /* 1 = live 164B-FF active */
extern uint32_t og_deferred_custom_raw(void);         /* 0x80000001..0x80000008, 4KFF raw, or 0 */
extern sq_native_predicate main_native_option_predicate(uint32_t idx);     /* PH[26] og_native_option_predicate */
extern sq_native_predicate main_native_option_vis_predicate(uint32_t idx); /* PH[26] og_native_option_vis_predicate */
extern uint32_t            stock_cached_option_visible(void *self, uint32_t alias); /* 0x01c1fa78 (vt2+0xb00) */

extern const volatile uint32_t ad_phase;                     /* PH[27] 0 = AD_IDLE */
extern const volatile uint32_t ad_applied_mode;              /* PH[27] live applied mode (0..8) */
extern const volatile uint32_t ad_rec_active;                /* PH[27] 1 = Movie/S&Q recording active */
extern const volatile uint32_t ad_writer_busy;               /* PH[27] 1 = MPR writer draining */
extern const volatile uint32_t ad_mr_loading;                /* PH[27] adapter MR load in progress */
extern const volatile uint32_t ad_mr_recall_pending;         /* PH[27] adapter MR recall pending */
extern volatile uint32_t       ad_need_cp_verify;            /* PH[27] CP/AP mode verify pending */
extern const volatile uint32_t ad_mpr_standby;               /* PH[27] 1 = MPR 0x1030 LV standby active */
extern const volatile uint32_t ad_saved_mode;                /* PH[27] persisted OG/3.5K mode (0..8) */
extern const volatile uint32_t ad_saved_loaded;              /* PH[27] 1 = ad_saved_mode loaded */
extern const volatile uint32_t ad_deferred_ff_only;          /* PH[27] 1 = parked/deferred 4KFF recall */
extern const volatile uint32_t ad_mr_desired_ff;             /* PH[27] 0=none, 1=S4K FF, 2=HS4K FF */
extern sq_og_carrier_slots_t   ad_carrier_slots;             /* PH[27] MR0 shared carrier slots (72 B) */
extern volatile uint32_t       ad_carrier_slots_loaded;      /* PH[27] 1 = ad_carrier_slots loaded */
extern volatile uint32_t       ad_carrier_slots_lock;        /* PH[27] spinlock for ad_carrier_slots */
extern const sq_og_mr_table_t  ad_mr_table;                  /* PH[27] 8-slot MR custom format table (32 B) */
extern const volatile uint32_t ad_mr_loaded;                 /* PH[27] 1 = ad_mr_table loaded */
extern const volatile uint32_t r358_frontend_state[8];       /* 0x093133a8: [0]=phase, [1]=applied */
extern const volatile uint32_t r334_restore_state_sym[12];   /* 0x09314b90: [0]=loaded, [1]=wanted, [2]=pending, [3]=restoring */

/* Original PH[26] helper functions dynamically resolved from module.elf (+0 B PH[26] delta). */
extern void     orig_save_current_carrier_state_if_applicable(void);
extern void     orig_apply_target_carrier_params(const sq_og_movie_config_t *cfg, int ntsc,
                                                 int include_ordinary_non_hd, uint32_t alias,
                                                 int restore_quality);
extern void     orig_og_movie_adapter_restore_stock_alias(uint32_t alias);
extern void     orig_set_ff_carrier_fps(uint32_t alias, int ntsc);
extern int      orig_any_active_mode_in_mask(uint32_t mask);
extern uint32_t orig_ensure_saved_mode(void);
extern int      orig_carrier_ok_for(const sq_og_movie_observation_t *obs, uint32_t mode);
extern int      orig_og_carrier_slots_load(sq_og_carrier_slots_t *out);
extern int      orig_og_carrier_slots_save(const sq_og_carrier_slots_t *in);
extern void     orig_ensure_carrier_slots_loaded(void);
extern int      orig_custom_option_disabled(uint32_t alias, uint32_t *out);
extern void     orig_clear_stale_fw_if_needed(void);
extern int      sq_before_cp_format_orig_cont(uint8_t size, uint8_t sysfr);
extern void     sq_mr_cp_pre_orig_cont(uint8_t *ctx);

/* Stage 1C PH[28] cdng_menu_hooks.c & PH[26]/PH[27] CinemaDNG RAW-shadow guards */
extern uint32_t ap_cdng_menu_get_mode(void);
extern int      cdng_prev_is_pending_hook(void);
extern int      cdng_sq_restore_is_pending(void);
extern uint32_t cdng_raw_prev_restore_pending_get(void);
extern uint32_t cdng_raw_prev_boot_checked_get(void);
extern void     cdng_raw_boot_probe_invalidate(void);
extern void     cdng_raw_on_nonlive_user_format_commit(void);
extern int      cdng_raw_shadow_or_restore_active(void);
extern const volatile uint8_t  cdng_boot_synced;
extern const volatile uint32_t cdng_carrier_sync_pending;

/* PH[27] OCS1 Flash I/O spinlock & adapter_submit state */
extern volatile uint32_t            og_carrier_io_lock;
extern const sq_og_movie_config_t   ad_target_cfg;
extern const volatile uint32_t      ad_target_alias;
extern const volatile uint32_t      ad_target_ntsc;
extern const volatile uint64_t      ad_req_id;
extern void                         orig_og_native_menu_tick_cleanup(void);
extern int                          orig_og_native_menu_stock_commit(uint32_t alias);

#pragma GCC visibility pop

/* =========================================================================
 * 2. Constants & Persistence Structs (Verified vs appFw.so & native_menu.h)
 * ========================================================================= */
#define SQ_MODE_4K_OG              1u  /* 5641: XAVC S 4K OG (24/25p) */
#define SQ_MODE_57K_OG             2u  /* 5642: XAVC S 5.7K OG (24/25p) */
#define SQ_MODE_35K_HS_OG          3u  /* 5643: XAVC HS 3.5K OG */
#define SQ_MODE_35K_S_OG           4u  /* 5644: XAVC S 3.5K OG  */
#define SQ_MODE_35K_S_HD           5u  /* 5645: XAVC S 3.5K->HD */
#define SQ_MODE_35K_HS_HD          6u  /* 5646: XAVC HS 3.5K->HD */
#define SQ_MODE_58K_HS_4K          7u  /* 5650: XAVC HS 5.8K->4K (PAL 50p) */
#define SQ_MODE_58K_SI_HD          8u  /* 5651: XAVC S-I 5.8K->HD (PAL 50p) */

#define SQ_MASK_35K_HD             ((1u << SQ_MODE_35K_S_HD) | (1u << SQ_MODE_35K_HS_HD)) /* 0x60u */
#define SQ_MASK_ALL_CUSTOM         0x000001FEu /* modes 1..8 */

#define SQ_NATIVE_RAW_BASE         0x80000000u
#define SQ_NATIVE_RAW_MIN          0x80000001u
#define SQ_NATIVE_RAW_MAX          0x80000008u
#define SQ_NATIVE_RAW_35K_S_HD     0x80000005u
#define SQ_NATIVE_RAW_35K_HS_HD    0x80000006u

/* Movie format aliases & raw PRM 0x052c codes */
#define SQ_ALIAS_XAVC_HS_4K        136u
#define SQ_ALIAS_XAVC_S_4K         137u
#define SQ_ALIAS_XAVC_S_HD         138u
#define SQ_ALIAS_XAVC_SI_4K        139u
#define SQ_ALIAS_XAVC_SI_HD        140u
#define SQ_ALIAS_FF_S4K            0x1606u
#define SQ_ALIAS_FF_HS4K           0x1607u

#define SQ_RAW_XAVC_HS_4K          6u
#define SQ_RAW_XAVC_S_4K           7u
#define SQ_RAW_XAVC_S_HD           8u
#define SQ_RAW_XAVC_SI_4K          9u
#define SQ_RAW_XAVC_SI_HD          10u
#define SQ_RAW_FF_S4K              0x70003504u
#define SQ_RAW_FF_HS4K             0x60003504u

/* PRM 0x055c (MID 86) raw values & menu aliases (verified from 0x040332f0) */
#define SQ_CAP_RAW_120FPS          2u
#define SQ_CAP_RAW_100FPS          3u
#define SQ_CAP_RAW_60FPS           4u
#define SQ_CAP_RAW_50FPS           5u
#define SQ_CAP_RAW_30FPS           6u
#define SQ_CAP_RAW_25FPS           7u
#define SQ_CAP_RAW_15FPS           8u
#define SQ_CAP_RAW_1FPS            15u

#define SQ_CAP_ALIAS_60FPS         0x015Du
#define SQ_CAP_ALIAS_50FPS         0x015Eu
#define SQ_CAP_ALIAS_30FPS         0x015Fu
#define SQ_CAP_ALIAS_25FPS         0x0160u

#define SQ_CLAMP_COOLDOWN_TICKS    10u

/* 9-slot S&Q Rec-FPS & Record-Setting persistence */
#define SQ_SLOT_COUNT              9u
#define SQ_SLOT_HS4K_STOCK         0u  /* C6: 136 */
#define SQ_SLOT_HS4K_FF            1u  /* C6: 5639 */
#define SQ_SLOT_S4K_STOCK          2u  /* C7: 137 */
#define SQ_SLOT_S4K_FF             3u  /* C7: 5638 */
#define SQ_SLOT_35K_HS_OG          4u  /* C7: 5643 */
#define SQ_SLOT_35K_S_OG           5u  /* C7: 5644 */
#define SQ_SLOT_SHD_STOCK          6u  /* C8: 138 */
#define SQ_SLOT_35K_S_HD           7u  /* C8: 5645 */
#define SQ_SLOT_35K_HS_HD          8u  /* C8: 5646 */

#define SQ_SLOTS_MAGIC             0x31535153u /* "SQS1" LE */
#define SQ_SLOTS_VERSION           1u

/* Normal Movie carrier-slot file format (/setting/og_carrier_slots.dat, 84 B) */
#define SQ_CARRIER_MAGIC           0x3153434fu /* "OCS1" LE */
#define SQ_CARRIER_SCHEMA          1u
#define SQ_NM_S4K_SLOTS            6u
#define SQ_NM_SHD_SLOTS            3u

#define SQ_FPS_VALID_NTSC          0x01u
#define SQ_FPS_VALID_PAL           0x02u

#define SQ_Q_VALID_60              0x01u
#define SQ_Q_VALID_25              0x02u
#define SQ_Q_VALID_24              0x04u
#define SQ_Q_VALID_120             0x08u

/* Linux AArch64 syscalls (same as cdng_menu_hooks.c) */
#define SQ_SYS_RENAMEAT            38L
#define SQ_SYS_OPENAT              56L
#define SQ_SYS_CLOSE               57L
#define SQ_SYS_READ                63L
#define SQ_SYS_WRITE               64L
#define SQ_SYS_FSYNC               82L
#define SQ_AT_FDCWD                (-100L)
#define SQ_O_RDONLY                0x00000L
#define SQ_O_WRONLY                0x00001L
#define SQ_O_CREAT                 0x00040L
#define SQ_O_TRUNC                 0x00200L
#define SQ_O_CLOEXEC               0x80000L

typedef struct {
    uint8_t fps_ntsc;   /* valid 0,2,4(,5 on C8 stock slot 6 only); 0xFF = unset */
    uint8_t fps_pal;    /* valid 1,3(,6 on C8 stock slot 6 only);   0xFF = unset */
    uint8_t q60;        /* 0x0560 / 0x0563 / 0x0567; 0 = unset */
    uint8_t q25;        /* 0x0564 / 0x0568 (C7/C8);  0 = unset */
    uint8_t q24;        /* 0x0561 / 0x0565 / 0x0569; 0 = unset */
    uint8_t q120;       /* 0x056a (C8 stock slot 6 only); 0 = unset */
    uint8_t fps_valid;  /* bit0=NTSC, bit1=PAL */
    uint8_t q_valid;    /* bit0=q60, bit1=q25, bit2=q24, bit3=q120 */
} sq_slot_t; /* 8 B */

typedef struct {
    uint32_t magic;                  /* 0x31535153u ("SQS1") */
    uint32_t version;                /* 1u */
    uint32_t size;                   /* 92u */
    uint32_t crc32;                  /* CRC32 over bytes [16..92) */
    sq_slot_t slot[SQ_SLOT_COUNT];   /* 72 B */
    uint32_t reserved;               /* 4 B */
} sq_slots_file_t;                   /* 92 B total */

_Static_assert(sizeof(sq_slot_t) == 8u, "sq_slot_t must be 8 bytes");
_Static_assert(sizeof(sq_slots_file_t) == 92u, "sq_slots_file_t must be 92 bytes");
_Static_assert(offsetof(sq_slots_file_t, slot) == 16u, "slot offset must be 16");

static const char sq_slots_file_path[]    = "/setting/og_sq_slots.dat";
static const char sq_slots_tmp_path[]     = "/setting/og_sq_slots.tmp";
static const char sq_nm_slots_file_path[] = "/setting/og_carrier_slots.dat";
static const char sq_nm_slots_tmp_path[]  = "/setting/og_carrier_slots.tmp";
static const char sq_slots_dir_path[]     = "/setting";

/* =========================================================================
 * 3. Zero-Initialized .bss State (PH[29] RW, 0 .data)
 * ========================================================================= */
static uint32_t g_sq_clamp_cooldown;
static uint32_t g_sq_clamping;
static uint32_t g_sq_diag_enter_calls;
static uint32_t g_sq_diag_timelapse_suspends;
static uint32_t g_sq_diag_clamps;
static uint32_t g_sq_diag_last_clamp_alias;
static uint32_t g_sq_diag_rec_fps_clamps;
static uint32_t g_sq_diag_haita_flushes;
static uint32_t g_sq_diag_shd_clamps;

/* MR0 persistent S&Q 9-slot table (/setting/og_sq_slots.dat) */
static sq_slots_file_t g_sq_slots;
static uint32_t g_sq_slots_loaded;
static uint32_t g_sq_slots_lock;
static uint32_t g_sq_slots_restoring;
static uint32_t g_sq_slots_write_busy;
static uint32_t g_sq_slots_dirty_gen;
static uint32_t g_sq_slots_flushed_gen;
static uint32_t g_sq_diag_slot_saves;
static uint32_t g_sq_diag_slot_restores;
static uint32_t g_sq_diag_slot_writes;

/* Volatile S&Q 9-slot RAM table for MR1..MR3 / M1..M4 / S&Q MR (0 Flash I/O, 0 MR0 mutation) */
static sq_slots_file_t g_sq_mr_slots;
static uint32_t g_sq_mr_slot_tag;
static uint32_t g_sq_mr_loaded;

/* Normal Movie carrier-slot engine state (MR0 shares PH[27] ad_carrier_slots;
 * MR!=0 uses volatile g_sq_nm_mr_slots in PH[29] with 0 Flash I/O & 0 MR0 mutation!) */
static sq_og_carrier_slots_t g_sq_nm_mr_slots;
static uint32_t g_sq_nm_mr_slot_tag;
static uint32_t g_sq_nm_mr_loaded;
static uint32_t g_sq_nm_mr_last_tv;
static uint32_t g_sq_nm_mr0_seeded;
static uint32_t g_sq_nm_mr0_last_tv;
static uint32_t g_sq_nm_slots_restoring;
static uint32_t g_sq_nm_slots_write_busy;
static uint32_t g_sq_nm_slots_dirty_gen;
static uint32_t g_sq_nm_slots_flushed_gen;
static uint32_t g_sq_diag_nm_slot_saves;
static uint32_t g_sq_diag_nm_slot_restores;
static uint32_t g_sq_diag_nm_slot_writes;

/* In-flight stale 120p/100p pre-apply refusal depth trackers (0 .data) */
static uint32_t g_sq_mr_pre_bad_shd;
static uint32_t g_sq_cp_fmt_bad_shd;

/* Pure ARMv8.0 entry-hook continuations replaying exact displaced first instructions:
 *   - og_movie_adapter_before_cp_format (+0 = 0x093aa598): sub sp, sp, #0x90 (ff4302d1)
 *   - port_og_mr_cp_pre                 (+0 = 0x093a6cc4): sub sp, sp, #0xb0 (ffc302d1) */
__asm__(
    ".section .text.sq_before_cp_format_orig_cont,\"ax\",@progbits\n"
    ".balign 4\n"
    ".hidden sq_before_cp_format_orig_cont\n"
    ".type sq_before_cp_format_orig_cont, %function\n"
    "sq_before_cp_format_orig_cont:\n"
    "  sub sp, sp, #0x90\n"
    "  b orig_before_cp_format_plus4\n"
    ".size sq_before_cp_format_orig_cont, . - sq_before_cp_format_orig_cont\n"
    ".section .text.sq_mr_cp_pre_orig_cont,\"ax\",@progbits\n"
    ".balign 4\n"
    ".hidden sq_mr_cp_pre_orig_cont\n"
    ".type sq_mr_cp_pre_orig_cont, %function\n"
    "sq_mr_cp_pre_orig_cont:\n"
    "  sub sp, sp, #0xb0\n"
    "  b orig_port_og_mr_cp_pre_plus4\n"
    ".size sq_mr_cp_pre_orig_cont, . - sq_mr_cp_pre_orig_cont\n"
);

/* =========================================================================
 * 4. Core Cross-Dial Mode & 3.5K->HD Policy Helpers (Lock-Free, 0 FP/SIMD, 0 LSE)
 * ========================================================================= */
static inline int sq_exp_mode_is_true_sq(uint32_t em) {
    return ((em >= 10u && em <= 14u) || em == 16u) ? 1 : 0;
}

static inline int sq_mode_is_legacy_og(uint32_t m) {
    return (m == SQ_MODE_4K_OG || m == SQ_MODE_57K_OG) ? 1 : 0;
}

static inline int sq_mode_is_35k_og(uint32_t m) {
    return (m == SQ_MODE_35K_HS_OG || m == SQ_MODE_35K_S_OG) ? 1 : 0;
}

static inline int sq_mode_is_35k_hd(uint32_t m) {
    return (m == SQ_MODE_35K_S_HD || m == SQ_MODE_35K_HS_HD) ? 1 : 0;
}

static inline int sq_mode_is_35k_any(uint32_t m) {
    return (m >= SQ_MODE_35K_HS_OG && m <= SQ_MODE_35K_HS_HD) ? 1 : 0;
}

static inline int sq_slot_is_35k_hd(int slot) {
    return (slot == (int)SQ_SLOT_35K_S_HD || slot == (int)SQ_SLOT_35K_HS_HD) ? 1 : 0;
}

static inline int sq_is_ff_alias(uint32_t alias) {
    return (alias == SQ_ALIAS_FF_S4K || alias == SQ_ALIAS_FF_HS4K) ? 1 : 0;
}

/* Force PC-relative adrp+add materialization (prevents Clang switch pointer
 * table emission with ABS64 relocs in .rodata under -fpie). */
static inline sq_native_predicate sq_pic_pred(sq_native_predicate fn) {
    __asm__ volatile("" : "+r"(fn));
    return fn;
}

__attribute__((visibility("default")))
uint32_t sq_is_true_sq_hook(void);

__attribute__((visibility("default")))
uint32_t sq_mode_allowed_hook(uint32_t mode);

/* Returns 1 when 4KFF (5638/5639) is active, restoring, or armed for deferred recall. */
static int sq_is_ff_wanted_any(void) {
    if (og_r358_ff_active() != 0) {
        return 1;
    }
    if (__atomic_load_n(&r334_restore_state_sym[0], __ATOMIC_ACQUIRE) != 0u &&
        (__atomic_load_n(&r334_restore_state_sym[1], __ATOMIC_ACQUIRE) != 0u ||
         __atomic_load_n(&r334_restore_state_sym[2], __ATOMIC_ACQUIRE) != 0u ||
         __atomic_load_n(&r334_restore_state_sym[3], __ATOMIC_ACQUIRE) != 0u)) {
        return 1;
    }
    if (__atomic_load_n(&ad_mr_recall_pending, __ATOMIC_ACQUIRE) != 0u &&
        __atomic_load_n(&ad_mr_desired_ff, __ATOMIC_ACQUIRE) != 0u) {
        return 1;
    }
    return 0;
}

/* Cross-dial effective custom mode detector for menu predicates & idle clamps
 * across Normal Movie, True S&Q, Still, & Playback:
 *   - Live Movie / Live True S&Q (og_live_movie_active() != 0): uses live applied/in-flight adapter state,
 *     falling back to pre-reconcile saved mode ONLY when no custom mode is currently active/in-flight.
 *   - Non-live Still / Playback (og_live_movie_active() == 0): ignores stale Live-Movie ad_applied_mode /
 *     adapter_engine.active.mode leftovers and resolves strictly from deferred/saved state + *fmt_p! */
static uint32_t sq_effective_custom_mode(void) {
    if (og_r358_ff_active() != 0) {
        return 0u;
    }
    if (og_live_movie_active() != 0) {
        uint32_t m = og_movie_adapter_active_mode();
        if (m != 0u) {
            return m;
        }
        if (orig_any_active_mode_in_mask(SQ_MASK_ALL_CUSTOM) != 0) {
            return 0u;
        }
        if (sq_is_ff_wanted_any()) {
            return 0u;
        }
    } else {
        if (sq_is_ff_wanted_any()) {
            return 0u;
        }
        uint32_t def_raw = og_deferred_custom_raw();
        if (def_raw >= SQ_NATIVE_RAW_MIN && def_raw <= SQ_NATIVE_RAW_MAX) {
            return def_raw - SQ_NATIVE_RAW_BASE;
        }
    }
    uint32_t saved = orig_ensure_saved_mode();
    if (sq_is_ff_wanted_any()) {
        return 0u;
    }
    const volatile uint32_t *fmt_p = native_format_get();
    if (!fmt_p) {
        return 0u;
    }
    if (sq_mode_is_35k_og(saved) && *fmt_p == SQ_RAW_XAVC_S_4K) {
        const volatile uint32_t *proxy_p = native_proxy_get();
        if (!proxy_p || *proxy_p != 0u) {
            return saved;
        }
    }
    if (sq_mode_is_35k_hd(saved) && *fmt_p == SQ_RAW_XAVC_S_HD) {
        return saved;
    }
    return 0u;
}

/* Shared helper for 3.5K->HD (5645 & 5646) active/deferred/saved detection across ALL non-Timelapse dials.
 * Never consults stale Live-Movie adapter_engine.active.mode when og_live_movie_active() == 0 (Still/Playback),
 * so Stock 138 in Still/Playback NEVER inherits 120p hiding from a prior Live Movie 5645/5646 session! */
static int sq_35k_hd_selected_common(int check_nonlive_deferred) {
    if (!check_nonlive_deferred) {
        if (orig_any_active_mode_in_mask(SQ_MASK_35K_HD) != 0) {
            return 1;
        }
        if (orig_any_active_mode_in_mask(SQ_MASK_ALL_CUSTOM) != 0) {
            return 0;
        }
    }
    if (sq_is_ff_wanted_any()) {
        return 0;
    }
    if (check_nonlive_deferred) {
        uint32_t def_raw = og_deferred_custom_raw();
        if (def_raw == SQ_NATIVE_RAW_35K_S_HD || def_raw == SQ_NATIVE_RAW_35K_HS_HD) {
            return 1;
        }
    }
    uint32_t saved = orig_ensure_saved_mode();
    if (!sq_is_ff_wanted_any() && sq_mode_is_35k_hd(saved)) {
        const volatile uint32_t *fmt_p = native_format_get();
        if (fmt_p && *fmt_p == SQ_RAW_XAVC_S_HD) {
            return 1;
        }
    }
    return 0;
}

/* 100% Cross-Dial Normal Movie MID 39 (vis 0x37/0x38/0x3c, dis 0x86/0x87)
 * 3.5K->HD predicate across Normal Movie, True S&Q, Still, AND Playback (Stock 138 & Timelapse untouched). */
__attribute__((visibility("default")))
int sq_og_35k_hd_active_hook(void) {
    if (og_r358_ff_active() != 0 || og_movie_or_still_menu_allowed() == 0) {
        return 0;
    }
    return sq_35k_hd_selected_common(og_live_movie_active() == 0 ? 1 : 0);
}

/* Symmetric 100% Cross-Dial S&Q MID 81 (vis 0x8a/0x8b, dis 0x10d/0x10e) &
 * MID 86 (vis 0xa1/0xa2, dis 0x125/0x126) 3.5K->HD predicate across True S&Q, Normal Movie,
 * Still, AND Playback (Stock 138 & Timelapse untouched). */
__attribute__((visibility("default")))
int sq_35k_hd_sq_active(void) {
    if (og_r358_ff_active() != 0 || og_movie_or_still_menu_allowed() == 0) {
        return 0;
    }
    return sq_35k_hd_selected_common(og_live_movie_active() == 0 ? 1 : 0);
}

/* =========================================================================
 * 4b. Freestanding I/O, Checksums, MR Tag & Cross-Dial Format Identification
 * ========================================================================= */
static inline long sq_svc4(long nr, long a0, long a1, long a2, long a3) {
    register long x8 __asm__("x8") = nr;
    register long x0 __asm__("x0") = a0;
    register long x1 __asm__("x1") = a1;
    register long x2 __asm__("x2") = a2;
    register long x3 __asm__("x3") = a3;
    __asm__ volatile("svc #0"
                     : "+r"(x0)
                     : "r"(x8), "r"(x1), "r"(x2), "r"(x3)
                     : "memory", "cc");
    return x0;
}

static void sq_bzero(void *dst, size_t n) {
    uint8_t *d = (uint8_t *)dst;
    for (size_t i = 0u; i < n; ++i) {
        d[i] = 0u;
    }
}

static void sq_bcopy(void *dst, const void *src, size_t n) {
    uint8_t *d = (uint8_t *)dst;
    const uint8_t *s = (const uint8_t *)src;
    for (size_t i = 0u; i < n; ++i) {
        d[i] = s[i];
    }
}

static int sq_bcmp(const void *a, const void *b, size_t n) {
    const uint8_t *pa = (const uint8_t *)a;
    const uint8_t *pb = (const uint8_t *)b;
    for (size_t i = 0u; i < n; ++i) {
        if (pa[i] != pb[i]) {
            return 1;
        }
    }
    return 0;
}

static uint32_t sq_crc32(const uint8_t *data, size_t len) {
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = 0u; i < len; ++i) {
        crc ^= (uint32_t)data[i];
        for (unsigned b = 0u; b < 8u; ++b) {
            crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
        }
    }
    return ~crc;
}

/* Exact checksum mirror of src/og_fw_sync.c og_carrier_checksum() over all 72 bytes. */
static uint32_t sq_carrier_checksum(const sq_og_carrier_slots_t *s) {
    const uint8_t *p = (const uint8_t *)s;
    uint32_t h = SQ_CARRIER_MAGIC ^ 0x9e3779b9u;
    for (uint32_t i = 0u; i < (uint32_t)sizeof(*s); ++i) {
        h = (h * 33u) ^ ((uint32_t)p[i] + (i << 16));
    }
    return ~h;
}

static void sq_do_haita_flush(void) {
    sq_stock_haita_flush();
    __atomic_add_fetch(&g_sq_diag_haita_flushes, 1u, __ATOMIC_RELAXED);
}

static void sq_slots_sync_dir(void) {
    long dfd = sq_svc4(SQ_SYS_OPENAT, SQ_AT_FDCWD, (long)sq_slots_dir_path,
                       SQ_O_RDONLY | SQ_O_CLOEXEC, 0L);
    if (dfd >= 0) {
        (void)sq_svc4(SQ_SYS_FSYNC, dfd, 0L, 0L, 0L);
        (void)sq_svc4(SQ_SYS_CLOSE, dfd, 0L, 0L, 0L);
    }
}

/* Returns a unique tag for the current (mr, sub) pair and outputs mr_idx (0=MR0, 1..7=MR1..3/M1..4, -1=S&Q MR). */
static uint32_t sq_current_mr_tag(int *out_mr_idx) {
    const volatile uint32_t *mr_p = native_mr_slot_get();
    const volatile uint32_t *sub_p = native_mr_sub_get();
    if (!mr_p || !sub_p) {
        *out_mr_idx = -1;
        return 0xFFFFFFFFu;
    }
    uint32_t mr = *mr_p;
    uint32_t sub = *sub_p;
    int idx = -1;
    if (sub >= 5u && sub <= 8u) {
        idx = (int)(sub - 1u);
    } else if (sub == 0u) {
        if (mr == 0u) {
            idx = 0;
        } else if (mr >= 4u && mr <= 6u) {
            idx = (int)(mr - 3u);
        }
    }
    *out_mr_idx = idx;
    return ((sub & 0xFFFFu) << 16) | (mr & 0xFFFFu);
}

/* Cross-Dial: Exempt deferred 4KFF recall (ad_deferred_ff_only != 0)
 * in BOTH parked S&Q (1..30fps) AND non-live Still/Playback (og_live_movie_active() == 0) from
 * blocking saves so 5638/5639 edits in Still, Playback, and parked S&Q are never dropped! */
static int sq_recall_pending_blocks_save(void) {
    if (__atomic_load_n(&ad_mr_recall_pending, __ATOMIC_ACQUIRE) == 0u) {
        return 0;
    }
    if (__atomic_load_n(&ad_deferred_ff_only, __ATOMIC_ACQUIRE) != 0u &&
        __atomic_load_n(&ad_mr_desired_ff, __ATOMIC_ACQUIRE) != 0u &&
        (og_sq_ff_parked() != 0 || og_live_movie_active() == 0)) {
        return 0;
    }
    return 1;
}

/* Pure lock-free, zero-side-effect check covering active RAW=ON,
 * shadow carrier enforcement, pre-RAW Normal Movie / S&Q restores across ALL dials, AND the 10-tick
 * cold-boot pre-cdng_boot_synced / pre-g_cdng_prev_boot_checked window (0 cdng_prev_poll_step_hook calls!). */
static int sq_cdng_shadow_or_restore_active(void) {
    return cdng_raw_shadow_or_restore_active();
}

/* In settled Live True S&Q, RAW=ON is Normal-Movie-only (MID 34 & S&Q设置 unlocked,
 * cdng_carrier_enforce_step never touches S&Q PRMs 0x0556..0x056a). Allow S&Q 9-slot saves on MR0 &
 * MR1..3/M1..4 once S&Q shadow restore & 10-tick cold-boot sync settle, while keeping NM carrier
 * slots and non-live S&Q saves strictly blocked whenever sq_cdng_shadow_or_restore_active() != 0! */
static int sq_cdng_blocks_sq_9slot_save(void) {
    if (sq_is_true_sq_hook() != 0u && og_live_movie_active() != 0) {
        if (cdng_sq_restore_is_pending() != 0 ||
            cdng_raw_prev_restore_pending_get() != 0u) {
            return 1;
        }
        if (__atomic_load_n(&cdng_boot_synced, __ATOMIC_ACQUIRE) == 0u &&
            sq_cdng_shadow_or_restore_active() != 0) {
            return 1;
        }
        return 0;
    }
    return sq_cdng_shadow_or_restore_active();
}

/* Shared pre-save safety gate across BOTH Normal Movie carrier slots (is_sq_9slot == 0)
 * AND S&Q 9-slots (is_sq_9slot != 0) across Normal Movie, True S&Q, Still, AND Playback. */
static int sq_can_save_any_slots_now(int is_ntsc, int is_sq_9slot) {
    if (__atomic_load_n(&ad_mr_loading, __ATOMIC_ACQUIRE) != 0u) {
        __atomic_store_n(&g_sq_mr_loaded, 0u, __ATOMIC_RELEASE);
        __atomic_store_n(&g_sq_nm_mr_loaded, 0u, __ATOMIC_RELEASE);
        return 0;
    }
    if (og_movie_or_still_menu_allowed() == 0) {
        return 0;
    }
    if (is_sq_9slot ? (sq_cdng_blocks_sq_9slot_save() != 0)
                    : (sq_cdng_shadow_or_restore_active() != 0)) {
        return 0;
    }
    if (og_movie_adapter_busy() != 0 ||
        __atomic_load_n(&ad_phase, __ATOMIC_ACQUIRE) != 0u) {
        return 0;
    }
    if (__atomic_load_n(&r358_frontend_state[0], __ATOMIC_ACQUIRE) != 0u ||
        sq_recall_pending_blocks_save() != 0 ||
        __atomic_load_n(&g_sq_slots_restoring, __ATOMIC_ACQUIRE) != 0u ||
        __atomic_load_n(&g_sq_nm_slots_restoring, __ATOMIC_ACQUIRE) != 0u ||
        __atomic_load_n(&g_sq_clamping, __ATOMIC_ACQUIRE) != 0u) {
        return 0;
    }
    if (og_live_movie_active() != 0) {
        if (og_movie_adapter_active_mode() == 0u) {
            if (__atomic_load_n(&ad_mpr_standby, __ATOMIC_ACQUIRE) == 0u) {
                return 0;
            }
            uint32_t saved_m = orig_ensure_saved_mode();
            if (og_sq_mode_active() != 0) {
                if (sq_mode_allowed_hook(saved_m) != 0u) {
                    return 0;
                }
            } else if (saved_m >= 1u &&
                       (saved_m <= 6u || (!is_ntsc && saved_m <= 8u))) {
                return 0;
            }
        }
    }
    return 1;
}

/* Unified current format identification across Live Movie, Live True S&Q, Still, & Playback.
 * Outputs:
 *   *out_mode    : 0 (Stock or 4KFF) or 1..8 (custom OG / 3.5K / 5.8K)
 *   *out_fmt     : raw PRM 0x052c backing carrier (6, 7, 8, 9, 10, ...)
 *   *out_ff_kind : 0 = non-FF, 1 = 5638 (FF_S4K), 2 = 5639 (FF_HS4K)
 * Always validates backing carrier *native_format_get() against the identified mode
 * and rejects uninitialized ColdBoot 4KFF ambiguity. */
static int sq_identify_current_format(uint32_t *out_mode, uint32_t *out_fmt, int *out_ff_kind) {
    if (og_movie_or_still_menu_allowed() == 0) {
        return 0;
    }
    if (__atomic_load_n(&r358_frontend_state[0], __ATOMIC_ACQUIRE) != 0u) {
        return 0;
    }
    const volatile uint32_t *fmt_p = native_format_get();
    if (!fmt_p) {
        return 0;
    }
    uint32_t fmt = *fmt_p;
    int live = og_live_movie_active();

    uint32_t fs_applied = __atomic_load_n(&r358_frontend_state[1], __ATOMIC_ACQUIRE);
    uint32_t rs_loaded  = __atomic_load_n(&r334_restore_state_sym[0], __ATOMIC_ACQUIRE);
    uint32_t rs_any     = (__atomic_load_n(&r334_restore_state_sym[1], __ATOMIC_ACQUIRE) != 0u ||
                           __atomic_load_n(&r334_restore_state_sym[2], __ATOMIC_ACQUIRE) != 0u ||
                           __atomic_load_n(&r334_restore_state_sym[3], __ATOMIC_ACQUIRE) != 0u) ? 1u : 0u;

    uint32_t mode = 0u;
    if (live) {
        mode = og_movie_adapter_active_mode();
    } else {
        uint32_t def_raw = og_deferred_custom_raw();
        if (def_raw >= SQ_NATIVE_RAW_MIN && def_raw <= SQ_NATIVE_RAW_MAX) {
            mode = def_raw - SQ_NATIVE_RAW_BASE;
        } else if (def_raw == SQ_RAW_FF_HS4K) {
            if (fmt != SQ_RAW_XAVC_HS_4K) return 0;
            *out_mode = 0u; *out_fmt = fmt; *out_ff_kind = 2;
            return 1;
        } else if (def_raw == SQ_RAW_FF_S4K) {
            if (fmt != SQ_RAW_XAVC_S_4K) return 0;
            *out_mode = 0u; *out_fmt = fmt; *out_ff_kind = 1;
            return 1;
        } else {
            /* Non-live Still / Playback fallback when og_deferred_custom_raw() returned 0
             * (e.g. cold boot in Still before R334 loaded, or stale PRM 0x0531 == 5 on saved 5645/5646). */
            uint32_t saved = orig_ensure_saved_mode();
            if (saved >= 1u && saved <= 8u && !sq_is_ff_wanted_any()) {
                const volatile uint32_t *proxy_p = native_proxy_get();
                int proxy_ok = (!proxy_p || *proxy_p != 0u) ? 1 : 0;
                if ((sq_mode_is_legacy_og(saved) || sq_mode_is_35k_og(saved)) &&
                    fmt == SQ_RAW_XAVC_S_4K && proxy_ok) {
                    mode = saved;
                } else if (sq_mode_is_35k_hd(saved) && fmt == SQ_RAW_XAVC_S_HD) {
                    mode = saved;
                } else if (saved == SQ_MODE_58K_HS_4K && fmt == SQ_RAW_XAVC_HS_4K) {
                    mode = saved;
                } else if (saved == SQ_MODE_58K_SI_HD && fmt == SQ_RAW_XAVC_SI_HD) {
                    mode = saved;
                }
            }
        }
    }

    if (mode != 0u) {
        if ((sq_mode_is_legacy_og(mode) || sq_mode_is_35k_og(mode)) && fmt != SQ_RAW_XAVC_S_4K) return 0;
        if (sq_mode_is_35k_hd(mode) && fmt != SQ_RAW_XAVC_S_HD) return 0;
        if (mode == SQ_MODE_58K_HS_4K && fmt != SQ_RAW_XAVC_HS_4K) return 0;
        if (mode == SQ_MODE_58K_SI_HD && fmt != SQ_RAW_XAVC_SI_HD) return 0;
        *out_mode = mode;
        *out_fmt = fmt;
        *out_ff_kind = 0;
        return 1;
    }

    if (__atomic_load_n(&ad_mr_recall_pending, __ATOMIC_ACQUIRE) != 0u &&
        __atomic_load_n(&ad_deferred_ff_only, __ATOMIC_ACQUIRE) != 0u) {
        uint32_t want_ff = __atomic_load_n(&ad_mr_desired_ff, __ATOMIC_ACQUIRE);
        if (want_ff == 1u) {
            if (fmt != SQ_RAW_XAVC_S_4K) return 0;
            *out_mode = 0u; *out_fmt = fmt; *out_ff_kind = 1;
            return 1;
        }
        if (want_ff == 2u) {
            if (fmt != SQ_RAW_XAVC_HS_4K) return 0;
            *out_mode = 0u; *out_fmt = fmt; *out_ff_kind = 2;
            return 1;
        }
        return 0;
    }

    int ff_active = 0;
    if (fmt == SQ_RAW_XAVC_HS_4K || fmt == SQ_RAW_XAVC_S_4K) {
        if (fs_applied == 1u || (rs_loaded != 0u && rs_any != 0u)) {
            ff_active = 1;
        } else if (rs_loaded == 0u && fs_applied == 0u) {
            /* ColdBoot before R334 loads: in non-live Still/Playback we can consult ad_mr_table if valid;
             * in Live View (or when ad_mr_table entry is not yet valid) refuse so Stock vs 4KFF never cross-pollutes! */
            if (!live && __atomic_load_n(&ad_mr_loaded, __ATOMIC_ACQUIRE) != 0u) {
                int mr_idx = -1;
                (void)sq_current_mr_tag(&mr_idx);
                if (mr_idx >= 0 && mr_idx < 8 && ad_mr_table.slot[mr_idx].valid != 0u) {
                    uint8_t tbl_ff = ad_mr_table.slot[mr_idx].ff_mode;
                    if ((tbl_ff == 1u && fmt == SQ_RAW_XAVC_S_4K) ||
                        (tbl_ff == 2u && fmt == SQ_RAW_XAVC_HS_4K)) {
                        ff_active = 1;
                    }
                } else {
                    return 0;
                }
            } else {
                return 0;
            }
        }
    }

    *out_mode = 0u;
    *out_fmt = fmt;
    if (ff_active && fmt == SQ_RAW_XAVC_S_4K) {
        *out_ff_kind = 1;
    } else if (ff_active && fmt == SQ_RAW_XAVC_HS_4K) {
        *out_ff_kind = 2;
    } else {
        *out_ff_kind = 0;
    }
    return 1;
}

/* =========================================================================
 * 4c. S&Q 9-Slot Engine (Cross-Dial: True S&Q, Normal Movie, Still, & Playback)
 * ========================================================================= */
static void sq_slots_init_empty(sq_slots_file_t *f) {
    sq_bzero(f, sizeof(*f));
    f->magic = SQ_SLOTS_MAGIC;
    f->version = SQ_SLOTS_VERSION;
    f->size = (uint32_t)sizeof(*f);
    for (uint32_t i = 0u; i < SQ_SLOT_COUNT; ++i) {
        f->slot[i].fps_ntsc = 0xFFu;
        f->slot[i].fps_pal = 0xFFu;
    }
}

static int sq_slot_carrier(int slot) {
    if (slot == (int)SQ_SLOT_HS4K_STOCK || slot == (int)SQ_SLOT_HS4K_FF) {
        return 6;
    }
    if (slot >= (int)SQ_SLOT_S4K_STOCK && slot <= (int)SQ_SLOT_35K_S_OG) {
        return 7;
    }
    if (slot >= (int)SQ_SLOT_SHD_STOCK && slot <= (int)SQ_SLOT_35K_HS_HD) {
        return 8;
    }
    return -1;
}

static int sq_rec_fps_allowed(int slot, uint32_t fps, int is_ntsc) {
    int carrier = sq_slot_carrier(slot);
    if (carrier == 6) {
        return is_ntsc ? (fps == 0u || fps == 4u) : (fps == 1u);
    }
    if (carrier == 7) {
        return is_ntsc ? (fps == 0u || fps == 2u || fps == 4u) : (fps == 1u || fps == 3u);
    }
    if (carrier == 8) {
        if (sq_slot_is_35k_hd(slot)) {
            return is_ntsc ? (fps == 0u || fps == 2u || fps == 4u) : (fps == 1u || fps == 3u);
        }
        return is_ntsc ? (fps == 0u || fps == 2u || fps == 4u || fps == 5u)
                       : (fps == 1u || fps == 3u || fps == 6u);
    }
    return 0;
}

/* Bucket mapping: 0=q60 (0/1), 1=q25 (2/3), 2=q24 (4), 3=q120 (5/6). */
static int sq_bucket_for_rec_fps(int carrier, uint32_t fps) {
    if (fps == 0u || fps == 1u) {
        return 0;
    }
    if (fps == 2u || fps == 3u) {
        return (carrier == 7 || carrier == 8) ? 1 : -1;
    }
    if (fps == 4u) {
        return 2;
    }
    if (fps == 5u || fps == 6u) {
        return (carrier == 8) ? 3 : -1;
    }
    return -1;
}

/* Exhaustively verified against ALL 9 S&Q quality MenuDB leaves in appFw.so:
 *   0x0560: {8, 12, 16, 21, 26}
 *   0x0561: {16, 17, 23, 24, 27}
 *   0x0563: {8, 13, 14, 23, 25} (expanded by 0x093a1854 / 0x024d1688)
 *   0x0564: {14, 18, 22}
 *   0x0565: {16, 18, 22}
 *   0x0567: {23, 25, 28}
 *   0x0568: {23, 25, 28, 29}
 *   0x0569: {23, 25, 31, 32, 33}
 *   0x056a: {18, 22} (Stock 138 only) */
static int sq_quality_allowed(int carrier, int bucket, uint32_t q) {
    if (carrier == 6) {
        if (bucket == 0) {
            return (q == 8u || q == 12u || q == 16u || q == 21u || q == 26u) ? 1 : 0;
        }
        if (bucket == 2) {
            return (q == 16u || q == 17u || q == 23u || q == 24u || q == 27u) ? 1 : 0;
        }
        return 0;
    }
    if (carrier == 7) {
        if (bucket == 0) {
            return (q == 8u || q == 13u || q == 14u || q == 23u || q == 25u) ? 1 : 0;
        }
        if (bucket == 1) {
            return (q == 14u || q == 18u || q == 22u) ? 1 : 0;
        }
        if (bucket == 2) {
            return (q == 16u || q == 18u || q == 22u) ? 1 : 0;
        }
        return 0;
    }
    if (carrier == 8) {
        if (bucket == 0) {
            return (q == 23u || q == 25u || q == 28u) ? 1 : 0;
        }
        if (bucket == 1) {
            return (q == 23u || q == 25u || q == 28u || q == 29u) ? 1 : 0;
        }
        if (bucket == 2) {
            return (q == 23u || q == 25u || q == 31u || q == 32u || q == 33u) ? 1 : 0;
        }
        if (bucket == 3) {
            return (q == 18u || q == 22u) ? 1 : 0;
        }
        return 0;
    }
    return 0;
}

static uint8_t sq_default_quality(int carrier, int bucket) {
    if (carrier == 6) {
        if (bucket == 0) return 8u;
        if (bucket == 2) return 16u;
    } else if (carrier == 7) {
        if (bucket == 0) return 8u;
        if (bucket == 1) return 14u;
        if (bucket == 2) return 16u;
    } else if (carrier == 8) {
        if (bucket == 0) return 23u;
        if (bucket == 1) return 23u;
        if (bucket == 2) return 23u;
        if (bucket == 3) return 18u;
    }
    return 0u;
}

static int sq_read_raw_rec_fps(int carrier, uint32_t *out_act, uint32_t *out_meta, int *out_has_meta) {
    const volatile uint32_t *p = (const volatile uint32_t *)0;
    const volatile uint32_t *mp = (const volatile uint32_t *)0;
    if (carrier == 6) {
        p = sq_stock_c6_rec_fps_get();
        mp = sq_stock_c6_rec_fps_meta_get();
    } else if (carrier == 7) {
        p = sq_stock_c7_rec_fps_get();
        mp = sq_stock_c7_rec_fps_meta_get();
    } else if (carrier == 8) {
        p = sq_stock_c8_rec_fps_get();
        mp = sq_stock_c8_rec_fps_meta_get();
    } else {
        return 0;
    }
    if (!p) {
        return 0;
    }
    *out_act = *p;
    if (mp) {
        *out_meta = *mp;
        *out_has_meta = 1;
    } else {
        *out_meta = 7u;
        *out_has_meta = 0;
    }
    return 1;
}

static int sq_read_live_rec_fps(int carrier, uint32_t *out_fps) {
    uint32_t act = 7u, meta = 7u;
    int has_meta = 0;
    if (!sq_read_raw_rec_fps(carrier, &act, &meta, &has_meta)) {
        return 0;
    }
    if (act != 7u && act <= 6u) {
        *out_fps = act;
        return 1;
    }
    if (has_meta && meta != 7u && meta <= 6u) {
        *out_fps = meta;
        return 1;
    }
    return 0;
}

static void sq_call_rec_fps_set(int carrier, uint32_t raw) {
    if (carrier == 6) {
        sq_stock_c6_rec_fps_set(raw);
    } else if (carrier == 7) {
        sq_stock_c7_rec_fps_set(raw);
    } else if (carrier == 8) {
        sq_stock_c8_rec_fps_set(raw);
    }
}

static int sq_read_raw_quality(int carrier, int bucket, uint32_t *out_act,
                               uint32_t *out_meta, int *out_has_meta) {
    const volatile uint32_t *p = (const volatile uint32_t *)0;
    const volatile uint32_t *mp = (const volatile uint32_t *)0;
    if (carrier == 6) {
        if (bucket == 0)      { p = sq_stock_c6_q60_get();  mp = sq_stock_c6_q60_meta_get(); }
        else if (bucket == 2) { p = sq_stock_c6_q24_get();  mp = sq_stock_c6_q24_meta_get(); }
    } else if (carrier == 7) {
        if (bucket == 0)      { p = sq_stock_c7_q60_get();  mp = sq_stock_c7_q60_meta_get(); }
        else if (bucket == 1) { p = sq_stock_c7_q25_get();  mp = sq_stock_c7_q25_meta_get(); }
        else if (bucket == 2) { p = sq_stock_c7_q24_get();  mp = sq_stock_c7_q24_meta_get(); }
    } else if (carrier == 8) {
        if (bucket == 0)      { p = sq_stock_c8_q60_get();  mp = sq_stock_c8_q60_meta_get(); }
        else if (bucket == 1) { p = sq_stock_c8_q25_get();  mp = sq_stock_c8_q25_meta_get(); }
        else if (bucket == 2) { p = sq_stock_c8_q24_get();  mp = sq_stock_c8_q24_meta_get(); }
        else if (bucket == 3) { p = sq_stock_c8_q120_get(); mp = sq_stock_c8_q120_meta_get(); }
    }
    if (!p) {
        return 0;
    }
    *out_act = *p;
    if (mp) {
        *out_meta = *mp;
        *out_has_meta = 1;
    } else {
        *out_meta = 30u;
        *out_has_meta = 0;
    }
    return 1;
}

static int sq_read_live_quality(int carrier, int bucket, uint32_t *out_q) {
    uint32_t act = 30u, meta = 30u;
    int has_meta = 0;
    if (!sq_read_raw_quality(carrier, bucket, &act, &meta, &has_meta)) {
        return 0;
    }
    if (act != 30u && sq_quality_allowed(carrier, bucket, act)) {
        *out_q = act;
        return 1;
    }
    if (has_meta && meta != 30u && sq_quality_allowed(carrier, bucket, meta)) {
        *out_q = meta;
        return 1;
    }
    return 0;
}

static void sq_call_quality_set(int carrier, int bucket, uint32_t raw) {
    if (carrier == 6) {
        if (bucket == 0) sq_stock_c6_q60_set(raw);
        else if (bucket == 2) sq_stock_c6_q24_set(raw);
    } else if (carrier == 7) {
        if (bucket == 0) sq_stock_c7_q60_set(raw);
        else if (bucket == 1) sq_stock_c7_q25_set(raw);
        else if (bucket == 2) sq_stock_c7_q24_set(raw);
    } else if (carrier == 8) {
        if (bucket == 0) sq_stock_c8_q60_set(raw);
        else if (bucket == 1) sq_stock_c8_q25_set(raw);
        else if (bucket == 2) sq_stock_c8_q24_set(raw);
        else if (bucket == 3) sq_stock_c8_q120_set(raw);
    }
}

static void sq_sanitize_loaded_slots(sq_slots_file_t *f) {
    for (int s = 0; s < (int)SQ_SLOT_COUNT; ++s) {
        int carrier = sq_slot_carrier(s);
        sq_slot_t *sl = &f->slot[s];
        if ((sl->fps_valid & SQ_FPS_VALID_NTSC) && !sq_rec_fps_allowed(s, sl->fps_ntsc, 1)) {
            sl->fps_ntsc = 0xFFu;
            sl->fps_valid = (uint8_t)(sl->fps_valid & ~SQ_FPS_VALID_NTSC);
        }
        if ((sl->fps_valid & SQ_FPS_VALID_PAL) && !sq_rec_fps_allowed(s, sl->fps_pal, 0)) {
            sl->fps_pal = 0xFFu;
            sl->fps_valid = (uint8_t)(sl->fps_valid & ~SQ_FPS_VALID_PAL);
        }
        if ((sl->q_valid & SQ_Q_VALID_60) && !sq_quality_allowed(carrier, 0, sl->q60)) {
            sl->q60 = 0u;
            sl->q_valid = (uint8_t)(sl->q_valid & ~SQ_Q_VALID_60);
        }
        if ((sl->q_valid & SQ_Q_VALID_25) && !sq_quality_allowed(carrier, 1, sl->q25)) {
            sl->q25 = 0u;
            sl->q_valid = (uint8_t)(sl->q_valid & ~SQ_Q_VALID_25);
        }
        if ((sl->q_valid & SQ_Q_VALID_24) && !sq_quality_allowed(carrier, 2, sl->q24)) {
            sl->q24 = 0u;
            sl->q_valid = (uint8_t)(sl->q_valid & ~SQ_Q_VALID_24);
        }
        if ((sl->q_valid & SQ_Q_VALID_120) &&
            (sq_slot_is_35k_hd(s) || !sq_quality_allowed(carrier, 3, sl->q120))) {
            sl->q120 = 0u;
            sl->q_valid = (uint8_t)(sl->q_valid & ~SQ_Q_VALID_120);
        }
    }
}

static void sq_seed_from_live(sq_slots_file_t *f) {
    for (int s = 0; s < (int)SQ_SLOT_COUNT; ++s) {
        int carrier = sq_slot_carrier(s);
        sq_slot_t *sl = &f->slot[s];
        uint32_t fps = 0u;
        if (sq_read_live_rec_fps(carrier, &fps)) {
            if (!(sl->fps_valid & SQ_FPS_VALID_NTSC) && sq_rec_fps_allowed(s, fps, 1)) {
                sl->fps_ntsc = (uint8_t)fps;
                sl->fps_valid = (uint8_t)(sl->fps_valid | SQ_FPS_VALID_NTSC);
            }
            if (!(sl->fps_valid & SQ_FPS_VALID_PAL) && sq_rec_fps_allowed(s, fps, 0)) {
                sl->fps_pal = (uint8_t)fps;
                sl->fps_valid = (uint8_t)(sl->fps_valid | SQ_FPS_VALID_PAL);
            }
        }
        if (!(sl->fps_valid & SQ_FPS_VALID_NTSC)) {
            sl->fps_ntsc = 0u;
            sl->fps_valid = (uint8_t)(sl->fps_valid | SQ_FPS_VALID_NTSC);
        }
        if (!(sl->fps_valid & SQ_FPS_VALID_PAL)) {
            sl->fps_pal = 1u;
            sl->fps_valid = (uint8_t)(sl->fps_valid | SQ_FPS_VALID_PAL);
        }

        uint32_t q = 0u;
        if (!(sl->q_valid & SQ_Q_VALID_60)) {
            sl->q60 = sq_read_live_quality(carrier, 0, &q) ? (uint8_t)q : sq_default_quality(carrier, 0);
            sl->q_valid = (uint8_t)(sl->q_valid | SQ_Q_VALID_60);
        }
        if ((carrier == 7 || carrier == 8) && !(sl->q_valid & SQ_Q_VALID_25)) {
            sl->q25 = sq_read_live_quality(carrier, 1, &q) ? (uint8_t)q : sq_default_quality(carrier, 1);
            sl->q_valid = (uint8_t)(sl->q_valid | SQ_Q_VALID_25);
        }
        if (!(sl->q_valid & SQ_Q_VALID_24)) {
            sl->q24 = sq_read_live_quality(carrier, 2, &q) ? (uint8_t)q : sq_default_quality(carrier, 2);
            sl->q_valid = (uint8_t)(sl->q_valid | SQ_Q_VALID_24);
        }
        if (carrier == 8 && !sq_slot_is_35k_hd(s) && !(sl->q_valid & SQ_Q_VALID_120)) {
            sl->q120 = sq_read_live_quality(carrier, 3, &q) ? (uint8_t)q : sq_default_quality(carrier, 3);
            sl->q_valid = (uint8_t)(sl->q_valid | SQ_Q_VALID_120);
        }
    }
}

static int sq_slots_read_file(sq_slots_file_t *out) {
    uint8_t extra = 0u;
    long fd = sq_svc4(SQ_SYS_OPENAT, SQ_AT_FDCWD, (long)sq_slots_file_path,
                      SQ_O_RDONLY | SQ_O_CLOEXEC, 0L);
    if (fd < 0) {
        return 0;
    }
    long n = sq_svc4(SQ_SYS_READ, fd, (long)out, (long)sizeof(*out), 0L);
    long more = sq_svc4(SQ_SYS_READ, fd, (long)&extra, 1L, 0L);
    long closed = sq_svc4(SQ_SYS_CLOSE, fd, 0L, 0L, 0L);
    if (n != (long)sizeof(*out) || more != 0L || closed != 0L) {
        return 0;
    }
    if (out->magic != SQ_SLOTS_MAGIC || out->version != SQ_SLOTS_VERSION ||
        out->size != (uint32_t)sizeof(*out)) {
        return 0;
    }
    uint32_t crc = sq_crc32((const uint8_t *)out + 16u, sizeof(*out) - 16u);
    if (out->crc32 != crc) {
        return 0;
    }
    return 1;
}

static int sq_slots_write_file(const sq_slots_file_t *f) {
    long fd = sq_svc4(SQ_SYS_OPENAT, SQ_AT_FDCWD, (long)sq_slots_tmp_path,
                      SQ_O_WRONLY | SQ_O_CREAT | SQ_O_TRUNC | SQ_O_CLOEXEC, 0600L);
    if (fd < 0) {
        return 0;
    }
    long n = sq_svc4(SQ_SYS_WRITE, fd, (long)f, (long)sizeof(*f), 0L);
    long synced = sq_svc4(SQ_SYS_FSYNC, fd, 0L, 0L, 0L);
    long closed = sq_svc4(SQ_SYS_CLOSE, fd, 0L, 0L, 0L);
    if (n != (long)sizeof(*f) || synced != 0L || closed != 0L) {
        return 0;
    }
    if (sq_svc4(SQ_SYS_RENAMEAT, SQ_AT_FDCWD, (long)sq_slots_tmp_path,
                SQ_AT_FDCWD, (long)sq_slots_file_path) != 0L) {
        return 0;
    }
    sq_slots_sync_dir();
    return 1;
}

/* Single-writer serialized Flash persistence on /setting/og_sq_slots.tmp (never holds lock across syscalls).
 * Only advance g_sq_slots_flushed_gen when sq_slots_write_file() succeeds; on failure break cleanly
 * out of both loops (no tight retry storm) so a later format switch can retry persisting RAM state. */
static void sq_slots_flush_serialized(void) {
    for (uint32_t pass = 0u; pass < 2u; ++pass) {
        if (__atomic_exchange_n(&g_sq_slots_write_busy, 1u, __ATOMIC_ACQ_REL) != 0u) {
            return;
        }
        int write_failed = 0;
        for (uint32_t iter = 0u; iter < 8u; ++iter) {
            sq_slots_file_t snap;
            uint32_t target_gen = 0u;
            uint32_t done_gen = 0u;
            while (__atomic_exchange_n(&g_sq_slots_lock, 1u, __ATOMIC_ACQUIRE) != 0u) {}
            target_gen = __atomic_load_n(&g_sq_slots_dirty_gen, __ATOMIC_RELAXED);
            done_gen = __atomic_load_n(&g_sq_slots_flushed_gen, __ATOMIC_RELAXED);
            if (target_gen == done_gen) {
                __atomic_store_n(&g_sq_slots_lock, 0u, __ATOMIC_RELEASE);
                break;
            }
            sq_bcopy(&snap, &g_sq_slots, sizeof(snap));
            __atomic_store_n(&g_sq_slots_lock, 0u, __ATOMIC_RELEASE);

            if (!sq_slots_write_file(&snap)) {
                write_failed = 1;
                break;
            }
            __atomic_add_fetch(&g_sq_diag_slot_writes, 1u, __ATOMIC_RELAXED);
            while (__atomic_exchange_n(&g_sq_slots_lock, 1u, __ATOMIC_ACQUIRE) != 0u) {}
            __atomic_store_n(&g_sq_slots_flushed_gen, target_gen, __ATOMIC_RELEASE);
            uint32_t latest_gen = __atomic_load_n(&g_sq_slots_dirty_gen, __ATOMIC_RELAXED);
            __atomic_store_n(&g_sq_slots_lock, 0u, __ATOMIC_RELEASE);
            if (latest_gen == target_gen) {
                break;
            }
        }
        __atomic_store_n(&g_sq_slots_write_busy, 0u, __ATOMIC_RELEASE);
        __atomic_thread_fence(__ATOMIC_SEQ_CST);
        if (write_failed ||
            __atomic_load_n(&g_sq_slots_dirty_gen, __ATOMIC_ACQUIRE) ==
            __atomic_load_n(&g_sq_slots_flushed_gen, __ATOMIC_ACQUIRE)) {
            break;
        }
    }
}

static void sq_slots_ensure_loaded(int persist_if_new) {
    if (__atomic_load_n(&g_sq_slots_loaded, __ATOMIC_ACQUIRE) != 0u) {
        return;
    }
    sq_slots_file_t tmp;
    sq_slots_file_t orig_disk;
    int file_ok = sq_slots_read_file(&tmp);
    if (file_ok) {
        sq_bcopy(&orig_disk, &tmp, sizeof(tmp));
        sq_sanitize_loaded_slots(&tmp);
    } else {
        sq_slots_init_empty(&tmp);
    }
    sq_seed_from_live(&tmp);
    tmp.magic = SQ_SLOTS_MAGIC;
    tmp.version = SQ_SLOTS_VERSION;
    tmp.size = (uint32_t)sizeof(tmp);
    tmp.reserved = 0u;
    tmp.crc32 = sq_crc32((const uint8_t *)&tmp + 16u, sizeof(tmp) - 16u);

    int migrated = (file_ok && sq_bcmp(&orig_disk, &tmp, sizeof(tmp)) != 0) ? 1 : 0;
    int mr_idx = 0;
    (void)sq_current_mr_tag(&mr_idx);
    int can_persist = ((!file_ok || migrated) && persist_if_new &&
                       mr_idx == 0 &&
                       __atomic_load_n(&ad_mr_loading, __ATOMIC_ACQUIRE) == 0u &&
                       sq_cdng_blocks_sq_9slot_save() == 0) ? 1 : 0;

    int do_flush = 0;
    while (__atomic_exchange_n(&g_sq_slots_lock, 1u, __ATOMIC_ACQUIRE) != 0u) {}
    if (__atomic_load_n(&g_sq_slots_loaded, __ATOMIC_ACQUIRE) == 0u) {
        sq_bcopy(&g_sq_slots, &tmp, sizeof(tmp));
        __atomic_store_n(&g_sq_slots_loaded, 1u, __ATOMIC_RELEASE);
        if (can_persist) {
            __atomic_add_fetch(&g_sq_slots_dirty_gen, 1u, __ATOMIC_RELEASE);
            do_flush = 1;
        }
    }
    __atomic_store_n(&g_sq_slots_lock, 0u, __ATOMIC_RELEASE);

    if (do_flush) {
        sq_slots_flush_serialized();
    }
}

static void sq_mr_slots_ensure_loaded(uint32_t mr_tag) {
    if (__atomic_load_n(&g_sq_mr_loaded, __ATOMIC_ACQUIRE) != 0u &&
        __atomic_load_n(&g_sq_mr_slot_tag, __ATOMIC_ACQUIRE) == mr_tag) {
        return;
    }
    sq_slots_file_t tmp;
    sq_slots_init_empty(&tmp);
    sq_seed_from_live(&tmp);

    while (__atomic_exchange_n(&g_sq_slots_lock, 1u, __ATOMIC_ACQUIRE) != 0u) {}
    if (__atomic_load_n(&g_sq_mr_loaded, __ATOMIC_ACQUIRE) == 0u ||
        __atomic_load_n(&g_sq_mr_slot_tag, __ATOMIC_ACQUIRE) != mr_tag) {
        sq_bcopy(&g_sq_mr_slots, &tmp, sizeof(tmp));
        __atomic_store_n(&g_sq_mr_slot_tag, mr_tag, __ATOMIC_RELEASE);
        __atomic_store_n(&g_sq_mr_loaded, 1u, __ATOMIC_RELEASE);
    }
    __atomic_store_n(&g_sq_slots_lock, 0u, __ATOMIC_RELEASE);
}

static void sq_slots_ensure_active_ready(int mr_idx, uint32_t mr_tag, int persist_if_new) {
    if (mr_idx == 0) {
        __atomic_store_n(&g_sq_mr_loaded, 0u, __ATOMIC_RELEASE);
        sq_slots_ensure_loaded(persist_if_new);
    } else {
        sq_mr_slots_ensure_loaded(mr_tag);
    }
}

static uint32_t sq_fmt_for_alias(uint32_t alias) {
    if (alias == SQ_ALIAS_XAVC_HS_4K) return SQ_RAW_XAVC_HS_4K;
    if (alias == SQ_ALIAS_FF_HS4K)    return SQ_RAW_FF_HS4K;
    if (alias == SQ_ALIAS_XAVC_S_4K)  return SQ_RAW_XAVC_S_4K;
    if (alias == SQ_ALIAS_FF_S4K)     return SQ_RAW_FF_S4K;
    if (alias == SQ_ALIAS_XAVC_S_HD)  return SQ_RAW_XAVC_S_HD;
    return 0u;
}

static int sq_slot_for_target(uint32_t mode, uint32_t fmt, uint32_t alias) {
    if (mode == SQ_MODE_35K_HS_OG) return (int)SQ_SLOT_35K_HS_OG;
    if (mode == SQ_MODE_35K_S_OG)  return (int)SQ_SLOT_35K_S_OG;
    if (mode == SQ_MODE_35K_S_HD)  return (int)SQ_SLOT_35K_S_HD;
    if (mode == SQ_MODE_35K_HS_HD) return (int)SQ_SLOT_35K_HS_HD;
    if (mode != 0u) {
        return -1;
    }
    if (alias == SQ_ALIAS_FF_HS4K || fmt == SQ_RAW_FF_HS4K)       return (int)SQ_SLOT_HS4K_FF;
    if (alias == SQ_ALIAS_FF_S4K || fmt == SQ_RAW_FF_S4K)         return (int)SQ_SLOT_S4K_FF;
    if (alias == SQ_ALIAS_XAVC_HS_4K || fmt == SQ_RAW_XAVC_HS_4K) return (int)SQ_SLOT_HS4K_STOCK;
    if (alias == SQ_ALIAS_XAVC_S_4K || fmt == SQ_RAW_XAVC_S_4K)   return (int)SQ_SLOT_S4K_STOCK;
    if (alias == SQ_ALIAS_XAVC_S_HD || fmt == SQ_RAW_XAVC_S_HD)   return (int)SQ_SLOT_SHD_STOCK;
    return -1;
}

static int sq_identify_current_slot(void) {
    uint32_t mode = 0u, fmt = 0u;
    int ff_kind = 0;
    if (!sq_identify_current_format(&mode, &fmt, &ff_kind)) {
        return -1;
    }
    if (mode != 0u) {
        return sq_slot_for_target(mode, fmt, 0u);
    }
    if (ff_kind == 1) return (int)SQ_SLOT_S4K_FF;
    if (ff_kind == 2) return (int)SQ_SLOT_HS4K_FF;
    return sq_slot_for_target(0u, fmt, 0u);
}

static int sq_slot_bucket_supported(int slot, int carrier, int bucket) {
    if (bucket == 0 || bucket == 2) {
        return (carrier >= 6 && carrier <= 8) ? 1 : 0;
    }
    if (bucket == 1) {
        return (carrier == 7 || carrier == 8) ? 1 : 0;
    }
    if (bucket == 3) {
        return (carrier == 8 && !sq_slot_is_35k_hd(slot)) ? 1 : 0;
    }
    return 0;
}

static void sq_slots_save_current(void) {
    const volatile uint32_t *ntsc_p = native_ntsc_get();
    int is_ntsc = (!ntsc_p || *ntsc_p == 0u) ? 1 : 0;
    if (!sq_can_save_any_slots_now(is_ntsc, 1)) {
        return;
    }
    int slot = sq_identify_current_slot();
    if (slot < 0) {
        return;
    }
    int carrier = sq_slot_carrier(slot);
    uint32_t fps = 0u;
    if (!sq_read_live_rec_fps(carrier, &fps)) {
        return;
    }
    if (!sq_rec_fps_allowed(slot, fps, is_ntsc)) {
        return;
    }
    uint32_t q_vals[4] = { 0u, 0u, 0u, 0u };
    int q_has[4] = { 0, 0, 0, 0 };
    for (int b = 0; b < 4; ++b) {
        if (sq_slot_bucket_supported(slot, carrier, b) &&
            sq_read_live_quality(carrier, b, &q_vals[b]) &&
            sq_quality_allowed(carrier, b, q_vals[b])) {
            q_has[b] = 1;
        }
    }

    int mr_idx = 0;
    uint32_t mr_tag = sq_current_mr_tag(&mr_idx);
    /* Only auto-create /setting/og_sq_slots.dat on load when in True S&Q or when an actual S&Q PRM
     * change is detected below (avoids spurious cold-boot og_sq_slots.dat writes in Normal Movie tests). */
    sq_slots_ensure_active_ready(mr_idx, mr_tag, sq_is_true_sq_hook() ? 1 : 0);

    int changed = 0;
    while (__atomic_exchange_n(&g_sq_slots_lock, 1u, __ATOMIC_ACQUIRE) != 0u) {}
    sq_slots_file_t *tbl = (mr_idx == 0) ? &g_sq_slots : &g_sq_mr_slots;
    sq_slot_t *sl = &tbl->slot[slot];
    if (is_ntsc) {
        if (!(sl->fps_valid & SQ_FPS_VALID_NTSC) || sl->fps_ntsc != (uint8_t)fps) {
            sl->fps_ntsc = (uint8_t)fps;
            sl->fps_valid = (uint8_t)(sl->fps_valid | SQ_FPS_VALID_NTSC);
            changed = 1;
        }
    } else {
        if (!(sl->fps_valid & SQ_FPS_VALID_PAL) || sl->fps_pal != (uint8_t)fps) {
            sl->fps_pal = (uint8_t)fps;
            sl->fps_valid = (uint8_t)(sl->fps_valid | SQ_FPS_VALID_PAL);
            changed = 1;
        }
    }
    if (q_has[0] && (!(sl->q_valid & SQ_Q_VALID_60) || sl->q60 != (uint8_t)q_vals[0])) {
        sl->q60 = (uint8_t)q_vals[0];
        sl->q_valid = (uint8_t)(sl->q_valid | SQ_Q_VALID_60);
        changed = 1;
    }
    if (q_has[1] && (!(sl->q_valid & SQ_Q_VALID_25) || sl->q25 != (uint8_t)q_vals[1])) {
        sl->q25 = (uint8_t)q_vals[1];
        sl->q_valid = (uint8_t)(sl->q_valid | SQ_Q_VALID_25);
        changed = 1;
    }
    if (q_has[2] && (!(sl->q_valid & SQ_Q_VALID_24) || sl->q24 != (uint8_t)q_vals[2])) {
        sl->q24 = (uint8_t)q_vals[2];
        sl->q_valid = (uint8_t)(sl->q_valid | SQ_Q_VALID_24);
        changed = 1;
    }
    if (q_has[3] && (!(sl->q_valid & SQ_Q_VALID_120) || sl->q120 != (uint8_t)q_vals[3])) {
        sl->q120 = (uint8_t)q_vals[3];
        sl->q_valid = (uint8_t)(sl->q_valid | SQ_Q_VALID_120);
        changed = 1;
    }
    if (changed && mr_idx == 0) {
        tbl->magic = SQ_SLOTS_MAGIC;
        tbl->version = SQ_SLOTS_VERSION;
        tbl->size = (uint32_t)sizeof(*tbl);
        tbl->reserved = 0u;
        tbl->crc32 = sq_crc32((const uint8_t *)tbl + 16u, sizeof(*tbl) - 16u);
        __atomic_add_fetch(&g_sq_slots_dirty_gen, 1u, __ATOMIC_RELEASE);
    }
    __atomic_store_n(&g_sq_slots_lock, 0u, __ATOMIC_RELEASE);

    if (changed) {
        __atomic_add_fetch(&g_sq_diag_slot_saves, 1u, __ATOMIC_RELAXED);
        if (mr_idx == 0) {
            sq_slots_flush_serialized();
        }
    }
}

static int sq_apply_slot_bucket_if_needed(int slot, int carrier, const sq_slot_t *st,
                                          int bucket, int is_active) {
    if (!sq_slot_bucket_supported(slot, carrier, bucket)) {
        return 0;
    }
    uint32_t want_q = 0u;
    int has_want_q = 0;
    if (bucket == 0 && (st->q_valid & SQ_Q_VALID_60)) {
        want_q = (uint32_t)st->q60;
        has_want_q = 1;
    } else if (bucket == 1 && (st->q_valid & SQ_Q_VALID_25)) {
        want_q = (uint32_t)st->q25;
        has_want_q = 1;
    } else if (bucket == 2 && (st->q_valid & SQ_Q_VALID_24)) {
        want_q = (uint32_t)st->q24;
        has_want_q = 1;
    } else if (bucket == 3 && (st->q_valid & SQ_Q_VALID_120)) {
        want_q = (uint32_t)st->q120;
        has_want_q = 1;
    }
    if (!has_want_q || !sq_quality_allowed(carrier, bucket, want_q)) {
        return 0;
    }
    uint32_t raw_q_act = 30u, raw_q_meta = 30u;
    int has_q_meta = 0;
    int has_raw_q = sq_read_raw_quality(carrier, bucket, &raw_q_act, &raw_q_meta, &has_q_meta);
    int q_mismatch = 0;
    if (is_active) {
        q_mismatch = (!has_raw_q || raw_q_act != want_q ||
                      (has_q_meta && raw_q_meta != want_q)) ? 1 : 0;
    } else {
        q_mismatch = (!has_raw_q ||
                      (has_q_meta ? (raw_q_meta != want_q ||
                                     (raw_q_act != 30u && raw_q_act != want_q))
                                  : (raw_q_act != want_q))) ? 1 : 0;
    }
    if (q_mismatch) {
        sq_call_quality_set(carrier, bucket, want_q);
        return 1;
    }
    return 0;
}

/* Pre-commit S&Q 9-slot restore: applies Rec-FPS FIRST, ALL supported Record-Setting buckets SECOND
 * (inactive buckets first, active FPS bucket last) so inactive buckets never bleed across formats!
 * Returns 1 if any S&Q PRM was updated (caller flushes HAITA 0x0252fc78 once at end of hook). */
static int sq_slots_restore_for_noflush(uint32_t mode, uint32_t fmt, uint32_t alias, int ntsc) {
    uint32_t mr_loading = __atomic_load_n(&ad_mr_loading, __ATOMIC_ACQUIRE);
    if (mr_loading != 0u) {
        __atomic_store_n(&g_sq_mr_loaded, 0u, __ATOMIC_RELEASE);
    }
    if (__atomic_exchange_n(&g_sq_slots_restoring, 1u, __ATOMIC_ACQ_REL) != 0u) {
        return 0;
    }
    int slot = sq_slot_for_target(mode, fmt, alias);
    if (slot < 0) {
        __atomic_store_n(&g_sq_slots_restoring, 0u, __ATOMIC_RELEASE);
        return 0;
    }
    int carrier = sq_slot_carrier(slot);
    int is_ntsc = (ntsc != 0) ? 1 : 0;

    int mr_idx = 0;
    uint32_t mr_tag = sq_current_mr_tag(&mr_idx);
    sq_slots_ensure_active_ready(mr_idx, mr_tag, 0);
    if (mr_loading != 0u) {
        __atomic_store_n(&g_sq_mr_loaded, 0u, __ATOMIC_RELEASE);
    }

    sq_slot_t st;
    while (__atomic_exchange_n(&g_sq_slots_lock, 1u, __ATOMIC_ACQUIRE) != 0u) {}
    sq_bcopy(&st, (mr_idx == 0) ? &g_sq_slots.slot[slot] : &g_sq_mr_slots.slot[slot], sizeof(st));
    __atomic_store_n(&g_sq_slots_lock, 0u, __ATOMIC_RELEASE);

    uint32_t raw_fps_act = 7u, raw_fps_meta = 7u;
    int has_fps_meta = 0;
    int has_raw_fps = sq_read_raw_rec_fps(carrier, &raw_fps_act, &raw_fps_meta, &has_fps_meta);
    uint32_t cur_fps = 0u;
    int has_cur_fps = sq_read_live_rec_fps(carrier, &cur_fps);
    uint32_t want_fps = 0u;
    int has_want_fps = 0;

    if (is_ntsc && (st.fps_valid & SQ_FPS_VALID_NTSC) && sq_rec_fps_allowed(slot, st.fps_ntsc, 1)) {
        want_fps = (uint32_t)st.fps_ntsc;
        has_want_fps = 1;
    } else if (!is_ntsc && (st.fps_valid & SQ_FPS_VALID_PAL) && sq_rec_fps_allowed(slot, st.fps_pal, 0)) {
        want_fps = (uint32_t)st.fps_pal;
        has_want_fps = 1;
    } else if (sq_slot_is_35k_hd(slot) &&
               (!has_cur_fps || cur_fps == 5u || cur_fps == 6u)) {
        want_fps = is_ntsc ? 0u : 1u;
        has_want_fps = 1;
    } else if (!has_cur_fps) {
        want_fps = is_ntsc ? 0u : 1u;
        has_want_fps = 1;
    }

    int was_c8_120_100 = (sq_slot_is_35k_hd(slot) && has_raw_fps &&
                          (raw_fps_act == 5u || raw_fps_act == 6u ||
                           (has_fps_meta && (raw_fps_meta == 5u || raw_fps_meta == 6u)))) ? 1 : 0;

    int did_apply = 0;
    if (has_want_fps) {
        int fps_mismatch = (!has_raw_fps || raw_fps_act != want_fps ||
                            (has_fps_meta && raw_fps_meta != want_fps)) ? 1 : 0;
        if (fps_mismatch) {
            sq_call_rec_fps_set(carrier, want_fps);
            did_apply = 1;
            if (was_c8_120_100) {
                __atomic_add_fetch(&g_sq_diag_rec_fps_clamps, 1u, __ATOMIC_RELAXED);
                was_c8_120_100 = 0;
            }
        }
    }

    uint32_t eff_fps = has_want_fps ? want_fps : cur_fps;
    int has_eff_fps = (has_want_fps || has_cur_fps) ? 1 : 0;
    if (has_eff_fps && sq_slot_is_35k_hd(slot) && (eff_fps == 5u || eff_fps == 6u)) {
        eff_fps = is_ntsc ? 0u : 1u;
        sq_call_rec_fps_set(carrier, eff_fps);
        did_apply = 1;
        if (was_c8_120_100) {
            __atomic_add_fetch(&g_sq_diag_rec_fps_clamps, 1u, __ATOMIC_RELAXED);
        }
    }

    int active_bucket = has_eff_fps ? sq_bucket_for_rec_fps(carrier, eff_fps) : -1;
    for (int b = 0; b < 4; ++b) {
        if (b != active_bucket) {
            did_apply |= sq_apply_slot_bucket_if_needed(slot, carrier, &st, b, 0);
        }
    }
    if (active_bucket >= 0) {
        did_apply |= sq_apply_slot_bucket_if_needed(slot, carrier, &st, active_bucket, 1);
    }

    if (did_apply) {
        __atomic_add_fetch(&g_sq_diag_slot_restores, 1u, __ATOMIC_RELAXED);
    }
    __atomic_store_n(&g_sq_slots_restoring, 0u, __ATOMIC_RELEASE);
    return did_apply;
}

/* =========================================================================
 * 4d. Normal Movie Carrier-Slot Engine (Cross-Dial: Normal Movie, True S&Q, Still, & Playback)
 *     - MR0 shares PH[27] ad_carrier_slots (/setting/og_carrier_slots.dat)
 *     - MR!=0 uses volatile PH[29] g_sq_nm_mr_slots (0 Flash I/O, 0 MR0 mutation)
 *     - Verified MenuDB allowlists for 0x0530/0x0531/0x053a..0x0541 (including Stock 138 shd[0] 120p/100p + q120)
 * ========================================================================= */
static int sq_nm_s4k_slot_for(uint32_t mode, uint32_t fmt, uint32_t alias) {
    if (mode == SQ_MODE_4K_OG)     return 1;
    if (mode == SQ_MODE_57K_OG)    return 2;
    if (mode == SQ_MODE_35K_HS_OG) return 3;
    if (mode == SQ_MODE_35K_S_OG)  return 4;
    if (mode == 0u && (alias == SQ_ALIAS_FF_S4K || fmt == SQ_RAW_FF_S4K)) return 5;
    if (mode == 0u && fmt == SQ_RAW_XAVC_S_4K && !sq_is_ff_alias(alias))  return 0;
    return -1;
}

static int sq_nm_shd_slot_for(uint32_t mode, uint32_t fmt) {
    if (mode == SQ_MODE_35K_S_HD)  return 1;
    if (mode == SQ_MODE_35K_HS_HD) return 2;
    if (mode == 0u && fmt == SQ_RAW_XAVC_S_HD) return 0;
    return -1;
}

static int sq_nm_s4k_fps_allowed(int slot, uint32_t fps, int is_ntsc) {
    if (slot == 0 || slot == 3 || slot == 4) {
        return is_ntsc ? (fps == 0u || fps == 2u || fps == 4u) : (fps == 1u || fps == 3u);
    }
    if (slot == 1 || slot == 2) {
        return is_ntsc ? (fps == 4u) : (fps == 3u);
    }
    if (slot == 5) {
        return is_ntsc ? (fps == 0u) : (fps == 1u);
    }
    return 0;
}

static int sq_nm_shd_fps_allowed(int slot, uint32_t fps, int is_ntsc) {
    if (slot == 0) {
        /* Stock 138 (shd[0]) preserves 120p (5) in NTSC and 100p (6) in PAL. */
        return is_ntsc ? (fps == 0u || fps == 2u || fps == 4u || fps == 5u)
                       : (fps == 1u || fps == 3u || fps == 6u);
    }
    if (slot == 1 || slot == 2) {
        /* 5645 (shd[1]) & 5646 (shd[2]) strictly forbid 120p/100p (fps >= 5). */
        return is_ntsc ? (fps == 0u || fps == 2u || fps == 4u)
                       : (fps == 1u || fps == 3u);
    }
    return 0;
}

/* Exhaustively verified against ALL Normal Movie quality MenuDB leaves in appFw.so:
 *   0x053a (S4K_Q60, MID 48, 0x093ce548): {8, 13, 14, 23, 25} (default 8)
 *   0x053b (S4K_Q25, MID 49, 0x0406c570): {14, 18, 22}        (default 14)
 *   0x053c (S4K_Q24, MID 50, 0x040646f0): {16, 18, 22}        (default 16)
 *   0x053e (SHD_Q60, MID 52, 0x0406caf0): {23, 25, 28}        (default 23)
 *   0x053f (SHD_Q25, MID 53, 0x0406c8f0): {23, 25, 29}        (default 23)
 *   0x0540 (SHD_Q24, MID 54, 0x040648f0): {23, 25}            (default 23)
 *   0x0541 (SHD_Q120,MID 55, 0x0406fef0): {18, 22}            (default 18, shd[0] Stock 138 only) */
static int sq_nm_s4k_quality_allowed(int slot, int bucket, uint32_t q) {
    if (slot < 0 || slot >= (int)SQ_NM_S4K_SLOTS) {
        return 0;
    }
    if (bucket == 0) {
        if (slot == 1 || slot == 2) return 0;
        return (q == 8u || q == 13u || q == 14u || q == 23u || q == 25u) ? 1 : 0;
    }
    if (bucket == 1) {
        if (slot == 5) return 0;
        return (q == 14u || q == 18u || q == 22u) ? 1 : 0;
    }
    if (bucket == 2) {
        if (slot == 5) return 0;
        return (q == 16u || q == 18u || q == 22u) ? 1 : 0;
    }
    return 0;
}

static int sq_nm_shd_quality_allowed(int slot, int bucket, uint32_t q) {
    if (slot < 0 || slot >= (int)SQ_NM_SHD_SLOTS) {
        return 0;
    }
    if (bucket == 0) {
        return (q == 23u || q == 25u || q == 28u) ? 1 : 0;
    }
    if (bucket == 1) {
        return (q == 23u || q == 25u || q == 29u) ? 1 : 0;
    }
    if (bucket == 2) {
        return (q == 23u || q == 25u) ? 1 : 0;
    }
    if (bucket == 3) {
        return (slot == 0 && (q == 18u || q == 22u)) ? 1 : 0;
    }
    return 0;
}

static int sq_nm_bucket_for_fps(int is_shd, uint32_t fps) {
    if (fps == 0u || fps == 1u) return 0;
    if (fps == 2u || fps == 3u) return 1;
    if (fps == 4u)              return 2;
    if ((fps == 5u || fps == 6u) && is_shd) return 3;
    return -1;
}

static int sq_nm_read_raw_pair(const volatile uint32_t *act_p, const volatile uint32_t *meta_p,
                               uint32_t sentinel, uint32_t *out_act, uint32_t *out_meta,
                               int *out_has_meta) {
    if (!act_p) {
        return 0;
    }
    *out_act = *act_p;
    if (meta_p) {
        *out_meta = *meta_p;
        *out_has_meta = 1;
    } else {
        *out_meta = sentinel;
        *out_has_meta = 0;
    }
    return 1;
}

static int sq_nm_read_live_s4k_fps(uint32_t *out_fps) {
    uint32_t act = 7u, meta = 7u;
    int has_meta = 0;
    if (!sq_nm_read_raw_pair(native_frame_get(), native_frame_meta_get(), 7u, &act, &meta, &has_meta)) {
        return 0;
    }
    if (act != 7u && act <= 4u) {
        *out_fps = act;
        return 1;
    }
    if (has_meta && meta != 7u && meta <= 4u) {
        *out_fps = meta;
        return 1;
    }
    return 0;
}

static int sq_nm_read_live_shd_fps(uint32_t *out_fps) {
    uint32_t act = 7u, meta = 7u;
    int has_meta = 0;
    if (!sq_nm_read_raw_pair(native_shd_frame_get(), native_shd_frame_meta_get(), 7u, &act, &meta, &has_meta)) {
        return 0;
    }
    if (act != 7u && act <= 6u) {
        *out_fps = act;
        return 1;
    }
    if (has_meta && meta != 7u && meta <= 6u) {
        *out_fps = meta;
        return 1;
    }
    return 0;
}

static int sq_nm_read_raw_s4k_q(int bucket, uint32_t *out_act, uint32_t *out_meta, int *out_has_meta) {
    if (bucket == 0) {
        return sq_nm_read_raw_pair(native_s4k60_quality_get(), native_s4k60_quality_meta_get(),
                                   30u, out_act, out_meta, out_has_meta);
    }
    if (bucket == 1) {
        return sq_nm_read_raw_pair(native_s4k25_quality_get(), native_s4k25_quality_meta_get(),
                                   30u, out_act, out_meta, out_has_meta);
    }
    if (bucket == 2) {
        return sq_nm_read_raw_pair(native_quality_get(), native_quality_meta_get(),
                                   30u, out_act, out_meta, out_has_meta);
    }
    return 0;
}

static int sq_nm_read_live_s4k_q(int slot, int bucket, uint32_t *out_q) {
    uint32_t act = 30u, meta = 30u;
    int has_meta = 0;
    if (!sq_nm_read_raw_s4k_q(bucket, &act, &meta, &has_meta)) {
        return 0;
    }
    if (act != 30u && sq_nm_s4k_quality_allowed(slot, bucket, act)) {
        *out_q = act;
        return 1;
    }
    if (has_meta && meta != 30u && sq_nm_s4k_quality_allowed(slot, bucket, meta)) {
        *out_q = meta;
        return 1;
    }
    return 0;
}

static int sq_nm_read_raw_shd_q(int bucket, uint32_t *out_act, uint32_t *out_meta, int *out_has_meta) {
    if (bucket == 0) {
        return sq_nm_read_raw_pair(native_shd60_quality_get(), native_shd60_quality_meta_get(),
                                   30u, out_act, out_meta, out_has_meta);
    }
    if (bucket == 1) {
        return sq_nm_read_raw_pair(native_shd25_quality_get(), native_shd25_quality_meta_get(),
                                   30u, out_act, out_meta, out_has_meta);
    }
    if (bucket == 2) {
        return sq_nm_read_raw_pair(native_shd24_quality_get(), native_shd24_quality_meta_get(),
                                   30u, out_act, out_meta, out_has_meta);
    }
    if (bucket == 3) {
        return sq_nm_read_raw_pair(native_shd120_quality_get(), native_shd120_quality_meta_get(),
                                   30u, out_act, out_meta, out_has_meta);
    }
    return 0;
}

static int sq_nm_read_live_shd_q(int slot, int bucket, uint32_t *out_q) {
    uint32_t act = 30u, meta = 30u;
    int has_meta = 0;
    if (!sq_nm_read_raw_shd_q(bucket, &act, &meta, &has_meta)) {
        return 0;
    }
    if (act != 30u && sq_nm_shd_quality_allowed(slot, bucket, act)) {
        *out_q = act;
        return 1;
    }
    if (has_meta && meta != 30u && sq_nm_shd_quality_allowed(slot, bucket, meta)) {
        *out_q = meta;
        return 1;
    }
    return 0;
}

static int sq_nm_apply_fps_if_mismatch(const volatile uint32_t *act_p,
                                       const volatile uint32_t *meta_p,
                                       void (*set_fn)(uint32_t),
                                       uint32_t want_fps) {
    uint32_t act = 7u, meta = 7u;
    int has_meta = 0;
    int ok = sq_nm_read_raw_pair(act_p, meta_p, 7u, &act, &meta, &has_meta);
    if (!ok || act != want_fps || (has_meta && meta != want_fps)) {
        set_fn(want_fps);
        return 1;
    }
    return 0;
}

static int sq_nm_s4k_bucket_supported(int slot, int bucket) {
    if (slot < 0 || slot >= (int)SQ_NM_S4K_SLOTS) return 0;
    if (bucket == 0) return (slot != 1 && slot != 2) ? 1 : 0;
    if (bucket == 1 || bucket == 2) return (slot != 5) ? 1 : 0;
    return 0;
}

static int sq_nm_shd_bucket_supported(int slot, int bucket) {
    if (slot < 0 || slot >= (int)SQ_NM_SHD_SLOTS) return 0;
    if (bucket >= 0 && bucket <= 2) return 1;
    if (bucket == 3) return (slot == 0) ? 1 : 0;
    return 0;
}

static int sq_nm_apply_s4k_bucket_if_mismatch(int slot, int bucket, uint32_t want_q, int is_active) {
    if (!sq_nm_s4k_bucket_supported(slot, bucket) ||
        !sq_nm_s4k_quality_allowed(slot, bucket, want_q)) {
        return 0;
    }
    uint32_t act = 30u, meta = 30u;
    int has_meta = 0;
    int ok = sq_nm_read_raw_s4k_q(bucket, &act, &meta, &has_meta);
    int mismatch = is_active
                       ? ((!ok || act != want_q || (has_meta && meta != want_q)) ? 1 : 0)
                       : ((!ok || (has_meta ? (meta != want_q || (act != 30u && act != want_q))
                                            : (act != want_q))) ? 1 : 0);
    if (mismatch) {
        if (bucket == 0)      native_s4k60_quality_set(want_q);
        else if (bucket == 1) native_s4k25_quality_set(want_q);
        else if (bucket == 2) native_s4k24_quality_set(want_q);
        return 1;
    }
    return 0;
}

static int sq_nm_apply_shd_bucket_if_mismatch(int slot, int bucket, uint32_t want_q, int is_active) {
    if (!sq_nm_shd_bucket_supported(slot, bucket) ||
        !sq_nm_shd_quality_allowed(slot, bucket, want_q)) {
        return 0;
    }
    uint32_t act = 30u, meta = 30u;
    int has_meta = 0;
    int ok = sq_nm_read_raw_shd_q(bucket, &act, &meta, &has_meta);
    int mismatch = is_active
                       ? ((!ok || act != want_q || (has_meta && meta != want_q)) ? 1 : 0)
                       : ((!ok || (has_meta ? (meta != want_q || (act != 30u && act != want_q))
                                            : (act != want_q))) ? 1 : 0);
    if (mismatch) {
        if (bucket == 0)      native_shd60_quality_set(want_q);
        else if (bucket == 1) native_shd25_quality_set(want_q);
        else if (bucket == 2) native_shd24_quality_set(want_q);
        else if (bucket == 3) native_shd120_quality_set(want_q);
        return 1;
    }
    return 0;
}

static int sq_nm_apply_s4k_q_if_mismatch(int slot, uint32_t fps, uint32_t want_q) {
    int bucket = sq_nm_bucket_for_fps(0, fps);
    if (bucket < 0) return 0;
    return sq_nm_apply_s4k_bucket_if_mismatch(slot, bucket, want_q, 1);
}

static void sq_nm_sanitize_slots(sq_og_carrier_slots_t *s) {
    for (int i = 0; i < (int)SQ_NM_S4K_SLOTS; ++i) {
        sq_og_carrier_slot_t *c = &s->s4k[i];
        c->fps_valid = (c->fps_valid != 0u) ? 1u : 0u;
        c->fps_ntsc = (c->fps_ntsc != 0u) ? 1u : 0u;
        if (c->fps_valid && !sq_nm_s4k_fps_allowed(i, c->fps, (int)c->fps_ntsc)) {
            c->fps_valid = 0u;
            c->fps = 0u;
            c->fps_ntsc = 0u;
        }
        c->q_valid = (uint8_t)(c->q_valid & 0x07u);
        if ((c->q_valid & SQ_Q_VALID_60) && !sq_nm_s4k_quality_allowed(i, 0, c->q60)) {
            c->q60 = 0u;
            c->q_valid = (uint8_t)(c->q_valid & ~SQ_Q_VALID_60);
        }
        if ((c->q_valid & SQ_Q_VALID_25) && !sq_nm_s4k_quality_allowed(i, 1, c->q25)) {
            c->q25 = 0u;
            c->q_valid = (uint8_t)(c->q_valid & ~SQ_Q_VALID_25);
        }
        if ((c->q_valid & SQ_Q_VALID_24) && !sq_nm_s4k_quality_allowed(i, 2, c->q24)) {
            c->q24 = 0u;
            c->q_valid = (uint8_t)(c->q_valid & ~SQ_Q_VALID_24);
        }
        c->rsv = 0u;
    }
    for (int i = 0; i < (int)SQ_NM_SHD_SLOTS; ++i) {
        sq_og_carrier_slot_t *c = &s->shd[i];
        c->fps_valid = (c->fps_valid != 0u) ? 1u : 0u;
        c->fps_ntsc = (c->fps_ntsc != 0u) ? 1u : 0u;
        if (c->fps_valid && !sq_nm_shd_fps_allowed(i, c->fps, (int)c->fps_ntsc)) {
            c->fps_valid = 0u;
            c->fps = 0u;
            c->fps_ntsc = 0u;
        }
        c->q_valid = (uint8_t)(c->q_valid & ((i == 0) ? 0x0Fu : 0x07u));
        if ((c->q_valid & SQ_Q_VALID_60) && !sq_nm_shd_quality_allowed(i, 0, c->q60)) {
            c->q60 = 0u;
            c->q_valid = (uint8_t)(c->q_valid & ~SQ_Q_VALID_60);
        }
        if ((c->q_valid & SQ_Q_VALID_25) && !sq_nm_shd_quality_allowed(i, 1, c->q25)) {
            c->q25 = 0u;
            c->q_valid = (uint8_t)(c->q_valid & ~SQ_Q_VALID_25);
        }
        if ((c->q_valid & SQ_Q_VALID_24) && !sq_nm_shd_quality_allowed(i, 2, c->q24)) {
            c->q24 = 0u;
            c->q_valid = (uint8_t)(c->q_valid & ~SQ_Q_VALID_24);
        }
        if (i == 0) {
            if ((c->q_valid & SQ_Q_VALID_120) && !sq_nm_shd_quality_allowed(0, 3, c->rsv)) {
                c->rsv = 0u;
                c->q_valid = (uint8_t)(c->q_valid & ~SQ_Q_VALID_120);
            }
            if (!(c->q_valid & SQ_Q_VALID_120)) {
                c->rsv = 0u;
            }
        } else {
            c->rsv = 0u;
        }
    }
}

/* Seeds unset or wrong-TV-system Normal Movie carrier slots for current is_ntsc.
 *   - Brand-new unset slots (!c->fps_valid): inherit boot live FPS ONLY on eager init/tick
 *     (allow_live_fps != 0, before any user menu edit), otherwise deterministic TV default.
 *   - Wrong-TV-system slots (c->fps_valid && c->fps_ntsc != is_ntsc, e.g. PAL slots on disk in NTSC
 *     or after live NTSC<->PAL toggle): ALWAYS migrate to deterministic TV default (4/3 for Legacy OG,
 *     0/1 for S4K/SHD) so an already-edited current format's live FPS NEVER bleeds into sibling slots! */
static int sq_nm_seed_from_live(sq_og_carrier_slots_t *s, int is_ntsc, int allow_live_fps) {
    uint32_t s4k_fps = 0u, shd_fps = 0u;
    int have_s4k = allow_live_fps ? sq_nm_read_live_s4k_fps(&s4k_fps) : 0;
    int have_shd = allow_live_fps ? sq_nm_read_live_shd_fps(&shd_fps) : 0;
    int changed = 0;

    uint32_t q = 0u;
    uint32_t b60 = sq_nm_read_live_s4k_q(0, 0, &q) ? q : 8u;
    uint32_t b25 = sq_nm_read_live_s4k_q(0, 1, &q) ? q : 14u;
    uint32_t b24 = sq_nm_read_live_s4k_q(0, 2, &q) ? q : 16u;
    for (int i = 0; i < (int)SQ_NM_S4K_SLOTS; ++i) {
        sq_og_carrier_slot_t *c = &s->s4k[i];
        int is_leg = (i == 1 || i == 2) ? 1 : 0;
        if (!c->fps_valid || (int)c->fps_ntsc != is_ntsc) {
            uint32_t seed_fps;
            if (is_leg) {
                seed_fps = is_ntsc ? 4u : 3u;
            } else if (i == 5) {
                seed_fps = is_ntsc ? 0u : 1u;
            } else if (!c->fps_valid && have_s4k && sq_nm_s4k_fps_allowed(i, s4k_fps, is_ntsc)) {
                seed_fps = s4k_fps;
            } else {
                seed_fps = is_ntsc ? 0u : 1u;
            }
            c->fps = (uint8_t)seed_fps;
            c->fps_ntsc = (uint8_t)is_ntsc;
            c->fps_valid = 1u;
            changed = 1;
        }
        if (!(c->q_valid & SQ_Q_VALID_60) && !is_leg) {
            c->q60 = (uint8_t)b60;
            c->q_valid = (uint8_t)(c->q_valid | SQ_Q_VALID_60);
            changed = 1;
        }
        if (!(c->q_valid & SQ_Q_VALID_25) && i != 5) {
            c->q25 = (uint8_t)(sq_nm_s4k_quality_allowed(i, 1, b25) ? b25 : 14u);
            c->q_valid = (uint8_t)(c->q_valid | SQ_Q_VALID_25);
            changed = 1;
        }
        if (!(c->q_valid & SQ_Q_VALID_24) && i != 5) {
            c->q24 = (uint8_t)(sq_nm_s4k_quality_allowed(i, 2, b24) ? b24 : 16u);
            c->q_valid = (uint8_t)(c->q_valid | SQ_Q_VALID_24);
            changed = 1;
        }
    }
    uint32_t h60  = sq_nm_read_live_shd_q(0, 0, &q) ? q : 23u;
    uint32_t h25  = sq_nm_read_live_shd_q(0, 1, &q) ? q : 23u;
    uint32_t h24  = sq_nm_read_live_shd_q(0, 2, &q) ? q : 23u;
    uint32_t h120 = sq_nm_read_live_shd_q(0, 3, &q) ? q : 18u;
    for (int i = 0; i < (int)SQ_NM_SHD_SLOTS; ++i) {
        sq_og_carrier_slot_t *c = &s->shd[i];
        if (!c->fps_valid || (int)c->fps_ntsc != is_ntsc) {
            uint32_t seed_fps = (!c->fps_valid && have_shd && sq_nm_shd_fps_allowed(i, shd_fps, is_ntsc))
                                    ? shd_fps : (is_ntsc ? 0u : 1u);
            c->fps = (uint8_t)seed_fps;
            c->fps_ntsc = (uint8_t)is_ntsc;
            c->fps_valid = 1u;
            changed = 1;
        }
        if (!(c->q_valid & SQ_Q_VALID_60)) {
            c->q60 = (uint8_t)h60;
            c->q_valid = (uint8_t)(c->q_valid | SQ_Q_VALID_60);
            changed = 1;
        }
        if (!(c->q_valid & SQ_Q_VALID_25)) {
            c->q25 = (uint8_t)h25;
            c->q_valid = (uint8_t)(c->q_valid | SQ_Q_VALID_25);
            changed = 1;
        }
        if (!(c->q_valid & SQ_Q_VALID_24)) {
            c->q24 = (uint8_t)h24;
            c->q_valid = (uint8_t)(c->q_valid | SQ_Q_VALID_24);
            changed = 1;
        }
        if (i == 0 && !(c->q_valid & SQ_Q_VALID_120)) {
            c->rsv = (uint8_t)h120;
            c->q_valid = (uint8_t)(c->q_valid | SQ_Q_VALID_120);
            changed = 1;
        }
    }
    return changed;
}

static int sq_nm_slots_read_file(sq_og_carrier_slots_t *out) {
    sq_og_carrier_file_t f;
    uint8_t extra = 0u;
    long fd = sq_svc4(SQ_SYS_OPENAT, SQ_AT_FDCWD, (long)sq_nm_slots_file_path,
                      SQ_O_RDONLY | SQ_O_CLOEXEC, 0L);
    if (fd < 0) {
        return 0;
    }
    long n = sq_svc4(SQ_SYS_READ, fd, (long)&f, (long)sizeof(f), 0L);
    long more = sq_svc4(SQ_SYS_READ, fd, (long)&extra, 1L, 0L);
    long closed = sq_svc4(SQ_SYS_CLOSE, fd, 0L, 0L, 0L);
    if (n != (long)sizeof(f) || more != 0L || closed != 0L) {
        return 0;
    }
    if (f.magic != SQ_CARRIER_MAGIC || f.schema != SQ_CARRIER_SCHEMA ||
        f.check != sq_carrier_checksum(&f.slots)) {
        return 0;
    }
    sq_bcopy(out, &f.slots, sizeof(*out));
    return 1;
}

static int sq_nm_slots_write_file(const sq_og_carrier_slots_t *s) {
    sq_og_carrier_file_t f;
    f.magic = SQ_CARRIER_MAGIC;
    f.schema = SQ_CARRIER_SCHEMA;
    sq_bcopy(&f.slots, s, sizeof(f.slots));
    f.check = sq_carrier_checksum(&f.slots);

    long fd = sq_svc4(SQ_SYS_OPENAT, SQ_AT_FDCWD, (long)sq_nm_slots_tmp_path,
                      SQ_O_WRONLY | SQ_O_CREAT | SQ_O_TRUNC | SQ_O_CLOEXEC, 0600L);
    if (fd < 0) {
        return 0;
    }
    long n = sq_svc4(SQ_SYS_WRITE, fd, (long)&f, (long)sizeof(f), 0L);
    long synced = sq_svc4(SQ_SYS_FSYNC, fd, 0L, 0L, 0L);
    long closed = sq_svc4(SQ_SYS_CLOSE, fd, 0L, 0L, 0L);
    if (n != (long)sizeof(f) || synced != 0L || closed != 0L) {
        return 0;
    }
    if (sq_svc4(SQ_SYS_RENAMEAT, SQ_AT_FDCWD, (long)sq_nm_slots_tmp_path,
                SQ_AT_FDCWD, (long)sq_nm_slots_file_path) != 0L) {
        return 0;
    }
    sq_slots_sync_dir();
    return 1;
}

/* Single-writer, single-pass atomic Flash persistence for MR0 /setting/og_carrier_slots.dat.
 * NEVER holds ad_carrier_slots_lock across og_carrier_io_lock or Flash I/O! Only advances flushed_gen on ok != 0. */
static void sq_nm_slots_flush_serialized(void) {
    for (uint32_t pass = 0u; pass < 2u; ++pass) {
        if (__atomic_exchange_n(&g_sq_nm_slots_write_busy, 1u, __ATOMIC_ACQ_REL) != 0u) {
            return;
        }
        int write_failed = 0;
        for (uint32_t iter = 0u; iter < 8u; ++iter) {
            sq_og_carrier_slots_t snap;
            uint32_t target_gen = 0u;
            uint32_t done_gen = 0u;
            while (__atomic_exchange_n(&ad_carrier_slots_lock, 1u, __ATOMIC_ACQUIRE) != 0u) {}
            target_gen = __atomic_load_n(&g_sq_nm_slots_dirty_gen, __ATOMIC_RELAXED);
            done_gen = __atomic_load_n(&g_sq_nm_slots_flushed_gen, __ATOMIC_RELAXED);
            if (target_gen == done_gen) {
                __atomic_store_n(&ad_carrier_slots_lock, 0u, __ATOMIC_RELEASE);
                break;
            }
            sq_bcopy(&snap, &ad_carrier_slots, sizeof(snap));
            __atomic_store_n(&ad_carrier_slots_lock, 0u, __ATOMIC_RELEASE);

            while (__atomic_exchange_n(&og_carrier_io_lock, 1u, __ATOMIC_ACQUIRE) != 0u) {}
            int ok = sq_nm_slots_write_file(&snap);
            __atomic_store_n(&og_carrier_io_lock, 0u, __ATOMIC_RELEASE);
            if (!ok) {
                write_failed = 1;
                break;
            }
            __atomic_add_fetch(&g_sq_diag_nm_slot_writes, 1u, __ATOMIC_RELAXED);

            while (__atomic_exchange_n(&ad_carrier_slots_lock, 1u, __ATOMIC_ACQUIRE) != 0u) {}
            __atomic_store_n(&g_sq_nm_slots_flushed_gen, target_gen, __ATOMIC_RELEASE);
            uint32_t latest_gen = __atomic_load_n(&g_sq_nm_slots_dirty_gen, __ATOMIC_RELAXED);
            __atomic_store_n(&ad_carrier_slots_lock, 0u, __ATOMIC_RELEASE);
            if (latest_gen == target_gen) {
                break;
            }
        }
        __atomic_store_n(&g_sq_nm_slots_write_busy, 0u, __ATOMIC_RELEASE);
        __atomic_thread_fence(__ATOMIC_SEQ_CST);
        if (write_failed ||
            __atomic_load_n(&g_sq_nm_slots_dirty_gen, __ATOMIC_ACQUIRE) ==
            __atomic_load_n(&g_sq_nm_slots_flushed_gen, __ATOMIC_ACQUIRE)) {
            break;
        }
    }
}

/* Hooked at PH[26] ensure_carrier_slots_loaded -> og_carrier_slots_load:
 *   - Calls orig_og_carrier_slots_load(out) (compatible with both real eMMC and UnifiedHarness),
 *   - On real eMMC (where orig_og_carrier_slots_load's og_carrier_sanitize wiped shd[0].fps >= 5
 *     & shd[0].rsv), recovers shd[0] directly from the verified 84-byte OCS1 file when s4k[0..5] match,
 *   - Sanitizes all slots with exact MenuDB allowlists (strictly wiping shd[1..2] fps >= 5 while
 *     keeping Stock 138 shd[0] fps 0..6 & q120 intact!). */
__attribute__((visibility("default")))
int sq_carrier_slots_load_hook(sq_og_carrier_slots_t *out) {
    __atomic_store_n(&g_sq_nm_mr0_seeded, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&g_sq_nm_mr0_last_tv, 0u, __ATOMIC_RELEASE);
    cdng_raw_boot_probe_invalidate();
    int rc = orig_og_carrier_slots_load(out);
    if (out) {
        if (rc != 0 && out->shd[0].rsv == 0u) {
            sq_og_carrier_slots_t raw_disk;
            if (sq_nm_slots_read_file(&raw_disk) &&
                sq_bcmp(out->s4k, raw_disk.s4k, sizeof(out->s4k)) == 0) {
                sq_bcopy(&out->shd[0], &raw_disk.shd[0], sizeof(out->shd[0]));
            }
        }
        sq_nm_sanitize_slots(out);
    }
    return rc;
}

static void sq_nm_ensure_mr0_loaded(int from_eager_init, int persist_if_migrated) {
    const volatile uint32_t *ntsc_p = native_ntsc_get();
    int is_ntsc = (!ntsc_p || *ntsc_p == 0u) ? 1 : 0;
    uint32_t cur_tv = is_ntsc ? 1u : 2u;

    if (__atomic_load_n(&ad_carrier_slots_loaded, __ATOMIC_ACQUIRE) == 0u) {
        sq_og_carrier_slots_t tmp;
        sq_og_carrier_slots_t orig_disk;
        sq_bzero(&tmp, sizeof(tmp));
        int file_ok = sq_carrier_slots_load_hook(&tmp);
        if (file_ok) {
            sq_bcopy(&orig_disk, &tmp, sizeof(orig_disk));
        }
        int allow_live_init = (from_eager_init && sq_cdng_shadow_or_restore_active() == 0) ? 1 : 0;
        (void)sq_nm_seed_from_live(&tmp, is_ntsc, allow_live_init);
        int fps_migrated = 0;
        if (file_ok) {
            for (int i = 0; i < (int)SQ_NM_S4K_SLOTS; ++i) {
                if (orig_disk.s4k[i].fps_valid != tmp.s4k[i].fps_valid ||
                    orig_disk.s4k[i].fps != tmp.s4k[i].fps ||
                    orig_disk.s4k[i].fps_ntsc != tmp.s4k[i].fps_ntsc) {
                    fps_migrated = 1;
                }
            }
            for (int i = 0; i < (int)SQ_NM_SHD_SLOTS; ++i) {
                if (orig_disk.shd[i].fps_valid != tmp.shd[i].fps_valid ||
                    orig_disk.shd[i].fps != tmp.shd[i].fps ||
                    orig_disk.shd[i].fps_ntsc != tmp.shd[i].fps_ntsc) {
                    fps_migrated = 1;
                }
            }
        }
        int mr_idx = 0;
        (void)sq_current_mr_tag(&mr_idx);
        int can_persist = (file_ok && fps_migrated && persist_if_migrated &&
                           mr_idx == 0 &&
                           __atomic_load_n(&ad_mr_loading, __ATOMIC_ACQUIRE) == 0u &&
                           sq_cdng_shadow_or_restore_active() == 0) ? 1 : 0;
        int do_flush = 0;
        while (__atomic_exchange_n(&ad_carrier_slots_lock, 1u, __ATOMIC_ACQUIRE) != 0u) {}
        if (__atomic_load_n(&ad_carrier_slots_loaded, __ATOMIC_ACQUIRE) == 0u) {
            sq_bcopy(&ad_carrier_slots, &tmp, sizeof(tmp));
            __atomic_store_n(&g_sq_nm_mr0_last_tv, cur_tv, __ATOMIC_RELEASE);
            __atomic_store_n(&g_sq_nm_mr0_seeded, 1u, __ATOMIC_RELEASE);
            __atomic_store_n(&ad_carrier_slots_loaded, 1u, __ATOMIC_RELEASE);
            if (can_persist) {
                __atomic_add_fetch(&g_sq_nm_slots_dirty_gen, 1u, __ATOMIC_RELEASE);
                do_flush = 1;
            }
        }
        __atomic_store_n(&ad_carrier_slots_lock, 0u, __ATOMIC_RELEASE);
        if (do_flush) {
            sq_nm_slots_flush_serialized();
        }
        return;
    }

    /* Seed ONCE if PH[26] ensure_carrier_slots_loaded() ran first (g_sq_nm_mr0_seeded == 0) OR when
     * live NTSC<->PAL TV system actually toggled (cur_tv != g_sq_nm_mr0_last_tv) — NEVER re-seeding
     * lazily from edited live PRMs while already active in the current TV system! */
    if (__atomic_load_n(&g_sq_nm_mr0_seeded, __ATOMIC_ACQUIRE) != 0u &&
        __atomic_load_n(&g_sq_nm_mr0_last_tv, __ATOMIC_ACQUIRE) == cur_tv) {
        return;
    }
    int mr_idx = 0;
    (void)sq_current_mr_tag(&mr_idx);
    int allow_persist = (persist_if_migrated && mr_idx == 0 &&
                         __atomic_load_n(&ad_mr_loading, __ATOMIC_ACQUIRE) == 0u &&
                         sq_cdng_shadow_or_restore_active() == 0) ? 1 : 0;
    int do_flush = 0;
    while (__atomic_exchange_n(&ad_carrier_slots_lock, 1u, __ATOMIC_ACQUIRE) != 0u) {}
    uint32_t was_seeded = __atomic_load_n(&g_sq_nm_mr0_seeded, __ATOMIC_RELAXED);
    uint32_t prev_tv = __atomic_load_n(&g_sq_nm_mr0_last_tv, __ATOMIC_RELAXED);
    if (was_seeded == 0u || prev_tv != cur_tv) {
        int allow_live = (was_seeded == 0u && from_eager_init &&
                          sq_cdng_shadow_or_restore_active() == 0) ? 1 : 0;
        sq_og_carrier_slots_t before_snap;
        sq_bcopy(&before_snap, &ad_carrier_slots, sizeof(before_snap));
        (void)sq_nm_seed_from_live(&ad_carrier_slots, is_ntsc, allow_live);
        __atomic_store_n(&g_sq_nm_mr0_last_tv, cur_tv, __ATOMIC_RELEASE);
        __atomic_store_n(&g_sq_nm_mr0_seeded, 1u, __ATOMIC_RELEASE);
        if (allow_persist && was_seeded != 0u && prev_tv != 0u && prev_tv != cur_tv &&
            sq_bcmp(&before_snap, &ad_carrier_slots, sizeof(before_snap)) != 0) {
            __atomic_add_fetch(&g_sq_nm_slots_dirty_gen, 1u, __ATOMIC_RELEASE);
            do_flush = 1;
        }
    }
    __atomic_store_n(&ad_carrier_slots_lock, 0u, __ATOMIC_RELEASE);
    if (do_flush) {
        sq_nm_slots_flush_serialized();
    }
}

static void sq_nm_mr_slots_ensure_loaded(uint32_t mr_tag, int from_eager_init) {
    const volatile uint32_t *ntsc_p = native_ntsc_get();
    int is_ntsc = (!ntsc_p || *ntsc_p == 0u) ? 1 : 0;
    uint32_t cur_tv = is_ntsc ? 1u : 2u;

    if (__atomic_load_n(&g_sq_nm_mr_loaded, __ATOMIC_ACQUIRE) != 0u &&
        __atomic_load_n(&g_sq_nm_mr_slot_tag, __ATOMIC_ACQUIRE) == mr_tag) {
        if (__atomic_load_n(&g_sq_nm_mr_last_tv, __ATOMIC_ACQUIRE) == cur_tv) {
            return;
        }
        while (__atomic_exchange_n(&ad_carrier_slots_lock, 1u, __ATOMIC_ACQUIRE) != 0u) {}
        if (__atomic_load_n(&g_sq_nm_mr_loaded, __ATOMIC_ACQUIRE) != 0u &&
            __atomic_load_n(&g_sq_nm_mr_slot_tag, __ATOMIC_ACQUIRE) == mr_tag &&
            __atomic_load_n(&g_sq_nm_mr_last_tv, __ATOMIC_RELAXED) != cur_tv) {
            (void)sq_nm_seed_from_live(&g_sq_nm_mr_slots, is_ntsc, 0);
            __atomic_store_n(&g_sq_nm_mr_last_tv, cur_tv, __ATOMIC_RELEASE);
        }
        __atomic_store_n(&ad_carrier_slots_lock, 0u, __ATOMIC_RELEASE);
        return;
    }
    sq_og_carrier_slots_t tmp;
    sq_bzero(&tmp, sizeof(tmp));
    int allow_live_mr = (from_eager_init && sq_cdng_shadow_or_restore_active() == 0) ? 1 : 0;
    (void)sq_nm_seed_from_live(&tmp, is_ntsc, allow_live_mr);

    while (__atomic_exchange_n(&ad_carrier_slots_lock, 1u, __ATOMIC_ACQUIRE) != 0u) {}
    if (__atomic_load_n(&g_sq_nm_mr_loaded, __ATOMIC_ACQUIRE) == 0u ||
        __atomic_load_n(&g_sq_nm_mr_slot_tag, __ATOMIC_ACQUIRE) != mr_tag) {
        sq_bcopy(&g_sq_nm_mr_slots, &tmp, sizeof(tmp));
        __atomic_store_n(&g_sq_nm_mr_slot_tag, mr_tag, __ATOMIC_RELEASE);
        __atomic_store_n(&g_sq_nm_mr_last_tv, cur_tv, __ATOMIC_RELEASE);
        __atomic_store_n(&g_sq_nm_mr_loaded, 1u, __ATOMIC_RELEASE);
    }
    __atomic_store_n(&ad_carrier_slots_lock, 0u, __ATOMIC_RELEASE);
}

static void sq_nm_slots_ensure_active_ready(int mr_idx, uint32_t mr_tag,
                                            int from_eager_init, int persist_if_migrated) {
    if (mr_idx == 0) {
        __atomic_store_n(&g_sq_nm_mr_loaded, 0u, __ATOMIC_RELEASE);
        __atomic_store_n(&g_sq_nm_mr_last_tv, 0u, __ATOMIC_RELEASE);
        sq_nm_ensure_mr0_loaded(from_eager_init, persist_if_migrated);
    } else {
        sq_nm_mr_slots_ensure_loaded(mr_tag, from_eager_init);
    }
}

static void sq_nm_get_active_s4k_slot(int slot, sq_og_carrier_slot_t *out_c,
                                      sq_og_carrier_slot_t *out_c0) {
    uint32_t mr_loading = __atomic_load_n(&ad_mr_loading, __ATOMIC_ACQUIRE);
    if (mr_loading != 0u) {
        __atomic_store_n(&g_sq_nm_mr_loaded, 0u, __ATOMIC_RELEASE);
    }
    int mr_idx = 0;
    uint32_t mr_tag = sq_current_mr_tag(&mr_idx);
    sq_nm_slots_ensure_active_ready(mr_idx, mr_tag, 0, 0);
    if (mr_loading != 0u) {
        __atomic_store_n(&g_sq_nm_mr_loaded, 0u, __ATOMIC_RELEASE);
    }

    while (__atomic_exchange_n(&ad_carrier_slots_lock, 1u, __ATOMIC_ACQUIRE) != 0u) {}
    const sq_og_carrier_slots_t *tbl = (mr_idx == 0) ? &ad_carrier_slots : &g_sq_nm_mr_slots;
    sq_bcopy(out_c, &tbl->s4k[slot], sizeof(*out_c));
    if (out_c0) {
        sq_bcopy(out_c0, &tbl->s4k[0], sizeof(*out_c0));
    }
    __atomic_store_n(&ad_carrier_slots_lock, 0u, __ATOMIC_RELEASE);
}

static void sq_nm_get_active_shd_slot(int slot, sq_og_carrier_slot_t *out_c) {
    uint32_t mr_loading = __atomic_load_n(&ad_mr_loading, __ATOMIC_ACQUIRE);
    if (mr_loading != 0u) {
        __atomic_store_n(&g_sq_nm_mr_loaded, 0u, __ATOMIC_RELEASE);
    }
    int mr_idx = 0;
    uint32_t mr_tag = sq_current_mr_tag(&mr_idx);
    sq_nm_slots_ensure_active_ready(mr_idx, mr_tag, 0, 0);
    if (mr_loading != 0u) {
        __atomic_store_n(&g_sq_nm_mr_loaded, 0u, __ATOMIC_RELEASE);
    }

    while (__atomic_exchange_n(&ad_carrier_slots_lock, 1u, __ATOMIC_ACQUIRE) != 0u) {}
    const sq_og_carrier_slots_t *tbl = (mr_idx == 0) ? &ad_carrier_slots : &g_sq_nm_mr_slots;
    sq_bcopy(out_c, &tbl->shd[slot], sizeof(*out_c));
    __atomic_store_n(&ad_carrier_slots_lock, 0u, __ATOMIC_RELEASE);
}

/* Hooked at the 2 BLs to restore_s4k_fps_for in og_build_ordinary_hint & adapter_resolve
 * AND shared directly by sq_nm_apply_target / sq_nm_restore_stock_alias!
 * NEVER falls back to fallback_fps or live_fps when !c.fps_valid or c.fps_ntsc != is_ntsc! */
__attribute__((visibility("default")))
uint32_t sq_nm_restore_s4k_fps_hook(uint32_t mode, uint32_t fmt, uint32_t alias,
                                    int ntsc, uint32_t fallback_fps) {
    int slot = sq_nm_s4k_slot_for(mode, fmt, alias);
    int is_ntsc = (ntsc != 0) ? 1 : 0;
    if (slot == 1 || slot == 2) {
        return is_ntsc ? 4u : 3u;
    }
    if (slot == 5) {
        return is_ntsc ? 0u : 1u;
    }
    if (slot != 0 && slot != 3 && slot != 4) {
        return fallback_fps;
    }
    sq_og_carrier_slot_t c, c0;
    sq_nm_get_active_s4k_slot(slot, &c, &c0);
    if (c.fps_valid && (int)c.fps_ntsc == is_ntsc && sq_nm_s4k_fps_allowed(slot, c.fps, is_ntsc)) {
        return (uint32_t)c.fps;
    }
    uint32_t applied = __atomic_load_n(&ad_applied_mode, __ATOMIC_ACQUIRE);
    if (slot > 0 && sq_mode_is_legacy_og(applied) &&
        c0.fps_valid && (int)c0.fps_ntsc == is_ntsc && sq_nm_s4k_fps_allowed(slot, c0.fps, is_ntsc)) {
        return (uint32_t)c0.fps;
    }
    return is_ntsc ? 0u : 1u;
}

static uint32_t sq_nm_resolve_s4k_bucket_q(int slot, const sq_og_carrier_slot_t *c,
                                           int bucket, uint32_t fallback_q) {
    if (bucket == 0 && (c->q_valid & SQ_Q_VALID_60) && sq_nm_s4k_quality_allowed(slot, 0, c->q60)) {
        return (uint32_t)c->q60;
    }
    if (bucket == 1 && (c->q_valid & SQ_Q_VALID_25) && sq_nm_s4k_quality_allowed(slot, 1, c->q25)) {
        return (uint32_t)c->q25;
    }
    if (bucket == 2 && (c->q_valid & SQ_Q_VALID_24) && sq_nm_s4k_quality_allowed(slot, 2, c->q24)) {
        return (uint32_t)c->q24;
    }
    if (sq_nm_s4k_quality_allowed(slot, bucket, fallback_q)) {
        return fallback_q;
    }
    uint32_t live_q = 0u;
    if (sq_nm_read_live_s4k_q(slot, bucket, &live_q)) {
        return live_q;
    }
    return (bucket == 0) ? 8u : ((bucket == 1) ? 14u : 16u);
}

static uint32_t sq_nm_resolve_shd_bucket_q(int slot, const sq_og_carrier_slot_t *c,
                                           int bucket, uint32_t fallback_q) {
    if (bucket == 0 && (c->q_valid & SQ_Q_VALID_60) && sq_nm_shd_quality_allowed(slot, 0, c->q60)) {
        return (uint32_t)c->q60;
    }
    if (bucket == 1 && (c->q_valid & SQ_Q_VALID_25) && sq_nm_shd_quality_allowed(slot, 1, c->q25)) {
        return (uint32_t)c->q25;
    }
    if (bucket == 2 && (c->q_valid & SQ_Q_VALID_24) && sq_nm_shd_quality_allowed(slot, 2, c->q24)) {
        return (uint32_t)c->q24;
    }
    if (bucket == 3 && slot == 0 && (c->q_valid & SQ_Q_VALID_120) &&
        sq_nm_shd_quality_allowed(0, 3, c->rsv)) {
        return (uint32_t)c->rsv;
    }
    if (sq_nm_shd_quality_allowed(slot, bucket, fallback_q)) {
        return fallback_q;
    }
    uint32_t live_q = 0u;
    if (sq_nm_read_live_shd_q(slot, bucket, &live_q)) {
        return live_q;
    }
    return (bucket == 3) ? 18u : 23u;
}

/* Restores ALL quality buckets supported by target S4K/SHD slot (inactive buckets first, active
 * FPS bucket last) so inactive quality PRMs never bleed across formats! */
static int sq_nm_restore_all_s4k_buckets(int slot, uint32_t active_fps, uint32_t active_fallback_q) {
    if (slot < 0 || slot >= (int)SQ_NM_S4K_SLOTS) {
        return 0;
    }
    sq_og_carrier_slot_t c;
    sq_nm_get_active_s4k_slot(slot, &c, (sq_og_carrier_slot_t *)0);
    int active_b = sq_nm_bucket_for_fps(0, active_fps);
    int did_apply = 0;
    for (int b = 0; b < 3; ++b) {
        if (b != active_b && sq_nm_s4k_bucket_supported(slot, b)) {
            uint32_t wq = sq_nm_resolve_s4k_bucket_q(slot, &c, b, 0u);
            did_apply |= sq_nm_apply_s4k_bucket_if_mismatch(slot, b, wq, 0);
        }
    }
    if (active_b >= 0 && sq_nm_s4k_bucket_supported(slot, active_b)) {
        uint32_t wq = sq_nm_resolve_s4k_bucket_q(slot, &c, active_b, active_fallback_q);
        did_apply |= sq_nm_apply_s4k_bucket_if_mismatch(slot, active_b, wq, 1);
    }
    return did_apply;
}

static int sq_nm_restore_all_shd_buckets(int slot, uint32_t active_fps, uint32_t active_fallback_q) {
    if (slot < 0 || slot >= (int)SQ_NM_SHD_SLOTS) {
        return 0;
    }
    sq_og_carrier_slot_t c;
    sq_nm_get_active_shd_slot(slot, &c);
    int active_b = sq_nm_bucket_for_fps(1, active_fps);
    int did_apply = 0;
    for (int b = 0; b < 4; ++b) {
        if (b != active_b && sq_nm_shd_bucket_supported(slot, b)) {
            uint32_t wq = sq_nm_resolve_shd_bucket_q(slot, &c, b, 0u);
            did_apply |= sq_nm_apply_shd_bucket_if_mismatch(slot, b, wq, 0);
        }
    }
    if (active_b >= 0 && sq_nm_shd_bucket_supported(slot, active_b)) {
        uint32_t wq = sq_nm_resolve_shd_bucket_q(slot, &c, active_b, active_fallback_q);
        did_apply |= sq_nm_apply_shd_bucket_if_mismatch(slot, active_b, wq, 1);
    }
    return did_apply;
}

/* Hooked at the 2 BLs to restore_s4k_quality_for in og_build_ordinary_hint & adapter_resolve! */
__attribute__((visibility("default")))
uint32_t sq_nm_restore_s4k_quality_hook(uint32_t mode, uint32_t fmt, uint32_t alias,
                                        uint32_t fps, uint32_t fallback_q) {
    int slot = sq_nm_s4k_slot_for(mode, fmt, alias);
    if (slot < 0) {
        return fallback_q;
    }
    int bucket = sq_nm_bucket_for_fps(0, fps);
    if (bucket < 0) {
        return fallback_q;
    }
    sq_og_carrier_slot_t c;
    sq_nm_get_active_s4k_slot(slot, &c, (sq_og_carrier_slot_t *)0);
    return sq_nm_resolve_s4k_bucket_q(slot, &c, bucket, fallback_q);
}

/* Hooked at the 1 BL to restore_shd_fps_for in og_build_ordinary_hint (3-arg DAE ABI in module.elf:
 * (uint32_t mode, int ntsc, uint32_t fallback_fps) with implicit fmt = SQ_RAW_XAVC_S_HD = 8!).
 * NEVER falls back to fallback_fps or live_fps when !c.fps_valid or c.fps_ntsc != is_ntsc! */
__attribute__((visibility("default")))
uint32_t sq_nm_restore_shd_fps_hook(uint32_t mode, int ntsc, uint32_t fallback_fps) {
    int slot = sq_nm_shd_slot_for(mode, SQ_RAW_XAVC_S_HD);
    if (slot < 0) {
        return fallback_fps;
    }
    int is_ntsc = (ntsc != 0) ? 1 : 0;
    sq_og_carrier_slot_t c;
    sq_nm_get_active_shd_slot(slot, &c);
    if (c.fps_valid && (int)c.fps_ntsc == is_ntsc && sq_nm_shd_fps_allowed(slot, c.fps, is_ntsc)) {
        return (uint32_t)c.fps;
    }
    return is_ntsc ? 0u : 1u;
}

static void sq_nm_slots_save_current(void) {
    const volatile uint32_t *ntsc_p = native_ntsc_get();
    int is_ntsc = (!ntsc_p || *ntsc_p == 0u) ? 1 : 0;
    if (!sq_can_save_any_slots_now(is_ntsc, 0)) {
        return;
    }
    uint32_t cur_mode = 0u, fmt = 0u;
    int ff_kind = 0;
    if (!sq_identify_current_format(&cur_mode, &fmt, &ff_kind)) {
        return;
    }
    if (fmt != SQ_RAW_XAVC_S_4K && fmt != SQ_RAW_XAVC_S_HD) {
        return;
    }

    int is_s4k = (fmt == SQ_RAW_XAVC_S_4K) ? 1 : 0;
    int slot = -1;
    uint32_t fps = 0u;
    uint32_t q_vals[4] = { 0u, 0u, 0u, 0u };
    int q_has[4] = { 0, 0, 0, 0 };

    if (is_s4k) {
        if (ff_kind == 2) return;
        slot = (ff_kind == 1) ? 5 : sq_nm_s4k_slot_for(cur_mode, fmt, 0u);
        if (slot < 0) return;
        if (!sq_nm_read_live_s4k_fps(&fps)) return;
        if (!sq_nm_s4k_fps_allowed(slot, fps, is_ntsc)) return;
        for (int b = 0; b < 3; ++b) {
            if (sq_nm_s4k_bucket_supported(slot, b) &&
                sq_nm_read_live_s4k_q(slot, b, &q_vals[b])) {
                q_has[b] = 1;
            }
        }
    } else {
        if (ff_kind != 0) return;
        slot = sq_nm_shd_slot_for(cur_mode, fmt);
        if (slot < 0) return;
        if (!sq_nm_read_live_shd_fps(&fps)) return;
        if (!sq_nm_shd_fps_allowed(slot, fps, is_ntsc)) return;
        for (int b = 0; b < 4; ++b) {
            if (sq_nm_shd_bucket_supported(slot, b) &&
                sq_nm_read_live_shd_q(slot, b, &q_vals[b])) {
                q_has[b] = 1;
            }
        }
    }

    int mr_idx = 0;
    uint32_t mr_tag = sq_current_mr_tag(&mr_idx);
    sq_nm_slots_ensure_active_ready(mr_idx, mr_tag, 0, 1);

    uint8_t ntsc_b = (uint8_t)is_ntsc;
    int changed = 0;
    while (__atomic_exchange_n(&ad_carrier_slots_lock, 1u, __ATOMIC_ACQUIRE) != 0u) {}
    sq_og_carrier_slots_t *tbl = (mr_idx == 0) ? &ad_carrier_slots : &g_sq_nm_mr_slots;
    if (is_s4k) {
        sq_og_carrier_slot_t *c = &tbl->s4k[slot];
        if (slot == 0 || slot == 3 || slot == 4) {
            if (!c->fps_valid || c->fps != (uint8_t)fps || c->fps_ntsc != ntsc_b) {
                c->fps = (uint8_t)fps;
                c->fps_ntsc = ntsc_b;
                c->fps_valid = 1u;
                changed = 1;
            }
        }
        if (q_has[0] && (!(c->q_valid & SQ_Q_VALID_60) || c->q60 != (uint8_t)q_vals[0])) {
            c->q60 = (uint8_t)q_vals[0];
            c->q_valid = (uint8_t)(c->q_valid | SQ_Q_VALID_60);
            changed = 1;
        }
        if (q_has[1] && (!(c->q_valid & SQ_Q_VALID_25) || c->q25 != (uint8_t)q_vals[1])) {
            c->q25 = (uint8_t)q_vals[1];
            c->q_valid = (uint8_t)(c->q_valid | SQ_Q_VALID_25);
            changed = 1;
        }
        if (q_has[2] && (!(c->q_valid & SQ_Q_VALID_24) || c->q24 != (uint8_t)q_vals[2])) {
            c->q24 = (uint8_t)q_vals[2];
            c->q_valid = (uint8_t)(c->q_valid | SQ_Q_VALID_24);
            changed = 1;
        }
    } else {
        sq_og_carrier_slot_t *c = &tbl->shd[slot];
        if (!c->fps_valid || c->fps != (uint8_t)fps || c->fps_ntsc != ntsc_b) {
            c->fps = (uint8_t)fps;
            c->fps_ntsc = ntsc_b;
            c->fps_valid = 1u;
            changed = 1;
        }
        if (q_has[0] && (!(c->q_valid & SQ_Q_VALID_60) || c->q60 != (uint8_t)q_vals[0])) {
            c->q60 = (uint8_t)q_vals[0];
            c->q_valid = (uint8_t)(c->q_valid | SQ_Q_VALID_60);
            changed = 1;
        }
        if (q_has[1] && (!(c->q_valid & SQ_Q_VALID_25) || c->q25 != (uint8_t)q_vals[1])) {
            c->q25 = (uint8_t)q_vals[1];
            c->q_valid = (uint8_t)(c->q_valid | SQ_Q_VALID_25);
            changed = 1;
        }
        if (q_has[2] && (!(c->q_valid & SQ_Q_VALID_24) || c->q24 != (uint8_t)q_vals[2])) {
            c->q24 = (uint8_t)q_vals[2];
            c->q_valid = (uint8_t)(c->q_valid | SQ_Q_VALID_24);
            changed = 1;
        }
        if (q_has[3] && slot == 0 &&
            (!(c->q_valid & SQ_Q_VALID_120) || c->rsv != (uint8_t)q_vals[3])) {
            c->rsv = (uint8_t)q_vals[3];
            c->q_valid = (uint8_t)(c->q_valid | SQ_Q_VALID_120);
            changed = 1;
        }
    }
    if (changed && mr_idx == 0) {
        __atomic_add_fetch(&g_sq_nm_slots_dirty_gen, 1u, __ATOMIC_RELEASE);
    }
    __atomic_store_n(&ad_carrier_slots_lock, 0u, __ATOMIC_RELEASE);

    if (changed) {
        __atomic_add_fetch(&g_sq_diag_nm_slot_saves, 1u, __ATOMIC_RELAXED);
        if (mr_idx == 0) {
            sq_nm_slots_flush_serialized();
        }
    }
}

/* Restores Normal Movie carrier PRMs for target cfg across Normal Movie, True S&Q, Still, & Playback
 * (restoring ALL supported quality buckets of target slot when restore_quality != 0).
 * Returns 1 if any PRM was modified (caller flushes HAITA once at end of hook). */
static int sq_nm_apply_target_noflush(const sq_og_movie_config_t *cfg, int ntsc,
                                      int include_ordinary_non_hd, uint32_t alias,
                                      int restore_quality) {
    uint32_t mr_loading = __atomic_load_n(&ad_mr_loading, __ATOMIC_ACQUIRE);
    if (mr_loading != 0u) {
        __atomic_store_n(&g_sq_nm_mr_loaded, 0u, __ATOMIC_RELEASE);
    }
    if (!cfg || __atomic_exchange_n(&g_sq_nm_slots_restoring, 1u, __ATOMIC_ACQ_REL) != 0u) {
        return 0;
    }
    int is_ntsc = (ntsc != 0) ? 1 : 0;
    int in_sq = og_sq_mode_active();
    int did_apply = 0;

    if (sq_mode_is_legacy_og(cfg->mode)) {
        int slot = (cfg->mode == SQ_MODE_4K_OG) ? 1 : 2;
        uint32_t want_fps = is_ntsc ? 4u : 3u;
        did_apply |= sq_nm_apply_fps_if_mismatch(native_frame_get(), native_frame_meta_get(),
                                                 native_s4k_frame_set, want_fps);
        if (restore_quality) {
            did_apply |= sq_nm_restore_all_s4k_buckets(slot, want_fps, cfg->quality);
        } else {
            did_apply |= sq_nm_apply_s4k_q_if_mismatch(slot, want_fps, cfg->quality);
        }
    } else if (sq_mode_is_35k_og(cfg->mode)) {
        int slot = (cfg->mode == SQ_MODE_35K_HS_OG) ? 3 : 4;
        if (!in_sq) {
            uint32_t want_fps = sq_nm_s4k_fps_allowed(slot, cfg->frame_rate, is_ntsc)
                                    ? cfg->frame_rate : (is_ntsc ? 0u : 1u);
            did_apply |= sq_nm_apply_fps_if_mismatch(native_frame_get(), native_frame_meta_get(),
                                                     native_s4k_frame_set, want_fps);
            if (restore_quality) {
                did_apply |= sq_nm_restore_all_s4k_buckets(slot, want_fps, 0u);
            }
        } else if (restore_quality) {
            /* True S&Q: NEVER trust cfg->frame_rate (hardcoded 0/1 by og_build_ordinary_hint);
             * restore directly from active slot table with deterministic TV fallback! */
            uint32_t def_fps = is_ntsc ? 0u : 1u;
            uint32_t want_fps = sq_nm_restore_s4k_fps_hook(cfg->mode, SQ_RAW_XAVC_S_4K, 0u, is_ntsc, def_fps);
            did_apply |= sq_nm_apply_fps_if_mismatch(native_frame_get(), native_frame_meta_get(),
                                                     native_s4k_frame_set, want_fps);
            did_apply |= sq_nm_restore_all_s4k_buckets(slot, want_fps, 0u);
        }
    } else if (sq_mode_is_35k_hd(cfg->mode)) {
        int slot = (cfg->mode == SQ_MODE_35K_S_HD) ? 1 : 2;
        uint32_t raw_act = 7u, raw_meta = 7u;
        int has_meta = 0;
        int has_raw = sq_nm_read_raw_pair(native_shd_frame_get(), native_shd_frame_meta_get(),
                                          7u, &raw_act, &raw_meta, &has_meta);
        int was_120_100 = ((has_raw && (raw_act == 5u || raw_act == 6u ||
                                        (has_meta && (raw_meta == 5u || raw_meta == 6u)))) ||
                           (!in_sq && cfg->frame_rate >= 5u)) ? 1 : 0;
        if (!in_sq) {
            uint32_t want_fps = (cfg->frame_rate >= 5u || !sq_nm_shd_fps_allowed(slot, cfg->frame_rate, is_ntsc))
                                    ? (is_ntsc ? 0u : 1u) : cfg->frame_rate;
            if (sq_nm_apply_fps_if_mismatch(native_shd_frame_get(), native_shd_frame_meta_get(),
                                            native_shd_frame_set, want_fps)) {
                did_apply = 1;
                if (was_120_100) {
                    __atomic_add_fetch(&g_sq_diag_shd_clamps, 1u, __ATOMIC_RELAXED);
                }
            }
            if (restore_quality) {
                did_apply |= sq_nm_restore_all_shd_buckets(slot, want_fps, 0u);
            }
        } else if (restore_quality) {
            uint32_t def_fps = is_ntsc ? 0u : 1u;
            uint32_t want_fps = sq_nm_restore_shd_fps_hook(cfg->mode, is_ntsc, def_fps);
            if (sq_nm_apply_fps_if_mismatch(native_shd_frame_get(), native_shd_frame_meta_get(),
                                            native_shd_frame_set, want_fps)) {
                did_apply = 1;
                if (was_120_100) {
                    __atomic_add_fetch(&g_sq_diag_shd_clamps, 1u, __ATOMIC_RELAXED);
                }
            }
            did_apply |= sq_nm_restore_all_shd_buckets(slot, want_fps, 0u);
        } else if (was_120_100) {
            uint32_t want_fps = is_ntsc ? 0u : 1u;
            if (sq_nm_apply_fps_if_mismatch(native_shd_frame_get(), native_shd_frame_meta_get(),
                                            native_shd_frame_set, want_fps)) {
                did_apply = 1;
                __atomic_add_fetch(&g_sq_diag_shd_clamps, 1u, __ATOMIC_RELAXED);
            }
        }
    } else if (cfg->mode == SQ_MODE_58K_HS_4K) {
        did_apply |= sq_nm_apply_fps_if_mismatch(native_hs_frame_get(), native_hs_frame_meta_get(),
                                                 native_hs_frame_set, 1u);
    } else if (cfg->mode == SQ_MODE_58K_SI_HD) {
        did_apply |= sq_nm_apply_fps_if_mismatch(native_sihd_frame_get(), native_sihd_frame_meta_get(),
                                                 native_sihd_frame_set, 1u);
    } else if (cfg->mode == 0u && (alias == SQ_ALIAS_FF_S4K || cfg->format == SQ_RAW_FF_S4K)) {
        uint32_t ff_fps = is_ntsc ? 0u : 1u;
        if (in_sq || og_live_movie_active() == 0) {
            did_apply |= sq_nm_apply_fps_if_mismatch(native_frame_get(), native_frame_meta_get(),
                                                     native_s4k_frame_set, ff_fps);
        }
        if (restore_quality) {
            did_apply |= sq_nm_restore_all_s4k_buckets(5, ff_fps, 0u);
        }
    } else if (cfg->mode == 0u && (alias == SQ_ALIAS_FF_HS4K || cfg->format == SQ_RAW_FF_HS4K)) {
        if (in_sq || og_live_movie_active() == 0) {
            uint32_t ff_fps = is_ntsc ? 0u : 1u;
            did_apply |= sq_nm_apply_fps_if_mismatch(native_hs_frame_get(), native_hs_frame_meta_get(),
                                                     native_hs_frame_set, ff_fps);
        }
    } else if (include_ordinary_non_hd && cfg->mode == 0u &&
               !sq_is_ff_alias(alias) && cfg->format == SQ_RAW_XAVC_S_4K) {
        if (!in_sq) {
            uint32_t want_fps = sq_nm_s4k_fps_allowed(0, cfg->frame_rate, is_ntsc)
                                    ? cfg->frame_rate : (is_ntsc ? 0u : 1u);
            did_apply |= sq_nm_apply_fps_if_mismatch(native_frame_get(), native_frame_meta_get(),
                                                     native_s4k_frame_set, want_fps);
            if (restore_quality) {
                did_apply |= sq_nm_restore_all_s4k_buckets(0, want_fps, cfg->quality);
            } else if ((is_ntsc && want_fps == 4u) || (!is_ntsc && want_fps == 3u)) {
                did_apply |= sq_nm_apply_s4k_q_if_mismatch(0, want_fps, cfg->quality);
            }
        } else if (restore_quality) {
            uint32_t def_fps = is_ntsc ? 0u : 1u;
            uint32_t want_fps = sq_nm_restore_s4k_fps_hook(0u, SQ_RAW_XAVC_S_4K, alias, is_ntsc, def_fps);
            did_apply |= sq_nm_apply_fps_if_mismatch(native_frame_get(), native_frame_meta_get(),
                                                     native_s4k_frame_set, want_fps);
            did_apply |= sq_nm_restore_all_s4k_buckets(0, want_fps, 0u);
        }
    } else if (cfg->mode == 0u &&
               !sq_is_ff_alias(alias) && cfg->format == SQ_RAW_XAVC_S_HD) {
        if (restore_quality) {
            uint32_t def_fps = is_ntsc ? 0u : 1u;
            uint32_t want_fps = sq_nm_restore_shd_fps_hook(0u, is_ntsc, def_fps);
            did_apply |= sq_nm_apply_fps_if_mismatch(native_shd_frame_get(), native_shd_frame_meta_get(),
                                                     native_shd_frame_set, want_fps);
            did_apply |= sq_nm_restore_all_shd_buckets(0, want_fps, 0u);
        }
    } else if (include_ordinary_non_hd && !in_sq && cfg->mode == 0u &&
               !sq_is_ff_alias(alias) && cfg->format != SQ_RAW_XAVC_S_HD) {
        if (cfg->frame_rate <= 4u) {
            did_apply |= sq_nm_apply_fps_if_mismatch(native_frame_get(), native_frame_meta_get(),
                                                     native_s4k_frame_set, cfg->frame_rate);
        }
        did_apply |= sq_nm_apply_s4k_q_if_mismatch(0, is_ntsc ? 4u : 3u, cfg->quality);
    }

    if (did_apply) {
        __atomic_add_fetch(&g_sq_diag_nm_slot_restores, 1u, __ATOMIC_RELAXED);
    }
    __atomic_store_n(&g_sq_nm_slots_restoring, 0u, __ATOMIC_RELEASE);
    return did_apply;
}

static int sq_nm_restore_stock_alias_noflush(uint32_t alias, int is_ntsc) {
    uint32_t mr_loading = __atomic_load_n(&ad_mr_loading, __ATOMIC_ACQUIRE);
    if (mr_loading != 0u) {
        __atomic_store_n(&g_sq_nm_mr_loaded, 0u, __ATOMIC_RELEASE);
    }
    if (__atomic_exchange_n(&g_sq_nm_slots_restoring, 1u, __ATOMIC_ACQ_REL) != 0u) {
        return 0;
    }
    int did_apply = 0;
    if (alias == SQ_ALIAS_FF_S4K) {
        uint32_t ff_fps = is_ntsc ? 0u : 1u;
        if (og_sq_ff_parked() != 0 || og_live_movie_active() == 0) {
            did_apply |= sq_nm_apply_fps_if_mismatch(native_frame_get(), native_frame_meta_get(),
                                                     native_s4k_frame_set, ff_fps);
        }
        did_apply |= sq_nm_restore_all_s4k_buckets(5, ff_fps, 0u);
    } else if (alias == SQ_ALIAS_FF_HS4K) {
        if (og_sq_ff_parked() != 0 || og_live_movie_active() == 0) {
            uint32_t ff_fps = is_ntsc ? 0u : 1u;
            did_apply |= sq_nm_apply_fps_if_mismatch(native_hs_frame_get(), native_hs_frame_meta_get(),
                                                     native_hs_frame_set, ff_fps);
        }
    } else if (alias == SQ_ALIAS_XAVC_S_4K) {
        uint32_t def_fps = is_ntsc ? 0u : 1u;
        uint32_t want_fps = sq_nm_restore_s4k_fps_hook(0u, SQ_RAW_XAVC_S_4K, 0u, is_ntsc, def_fps);
        did_apply |= sq_nm_apply_fps_if_mismatch(native_frame_get(), native_frame_meta_get(),
                                                 native_s4k_frame_set, want_fps);
        did_apply |= sq_nm_restore_all_s4k_buckets(0, want_fps, 0u);
    } else if (alias == SQ_ALIAS_XAVC_S_HD) {
        uint32_t def_fps = is_ntsc ? 0u : 1u;
        uint32_t want_fps = sq_nm_restore_shd_fps_hook(0u, is_ntsc, def_fps);
        did_apply |= sq_nm_apply_fps_if_mismatch(native_shd_frame_get(), native_shd_frame_meta_get(),
                                                 native_shd_frame_set, want_fps);
        did_apply |= sq_nm_restore_all_shd_buckets(0, want_fps, 0u);
    }

    if (did_apply) {
        __atomic_add_fetch(&g_sq_diag_nm_slot_restores, 1u, __ATOMIC_RELAXED);
    }
    __atomic_store_n(&g_sq_nm_slots_restoring, 0u, __ATOMIC_RELEASE);
    return did_apply;
}

static int sq_nm_set_ff_carrier_noflush(uint32_t alias, int is_ntsc) {
    uint32_t mr_loading = __atomic_load_n(&ad_mr_loading, __ATOMIC_ACQUIRE);
    if (mr_loading != 0u) {
        __atomic_store_n(&g_sq_nm_mr_loaded, 0u, __ATOMIC_RELEASE);
    }
    if (__atomic_exchange_n(&g_sq_nm_slots_restoring, 1u, __ATOMIC_ACQ_REL) != 0u) {
        return 0;
    }
    uint32_t want_ff_fps = is_ntsc ? 0u : 1u;
    int did_apply = 0;
    if (alias == SQ_ALIAS_FF_HS4K) {
        did_apply |= sq_nm_apply_fps_if_mismatch(native_hs_frame_get(), native_hs_frame_meta_get(),
                                                 native_hs_frame_set, want_ff_fps);
    } else {
        did_apply |= sq_nm_apply_fps_if_mismatch(native_frame_get(), native_frame_meta_get(),
                                                 native_s4k_frame_set, want_ff_fps);
        did_apply |= sq_nm_restore_all_s4k_buckets(5, want_ff_fps, 0u);
    }
    if (did_apply) {
        __atomic_add_fetch(&g_sq_diag_nm_slot_restores, 1u, __ATOMIC_RELAXED);
    }
    __atomic_store_n(&g_sq_nm_slots_restoring, 0u, __ATOMIC_RELEASE);
    return did_apply;
}

/* =========================================================================
 * 4e. Cross-Dial Stale 120p/100p Clamping Helpers (0x0531 & 0x0558)
 * ========================================================================= */
static int sq_clamp_shd_120_100_noflush(int ntsc) {
    const volatile uint32_t *act_p = native_shd_frame_get();
    const volatile uint32_t *meta_p = native_shd_frame_meta_get();
    int act_bad = (act_p && (*act_p == 5u || *act_p == 6u)) ? 1 : 0;
    int meta_bad = (meta_p && (*meta_p == 5u || *meta_p == 6u)) ? 1 : 0;
    if (!act_bad && !meta_bad) {
        return 0;
    }
    native_shd_frame_set(ntsc ? 0u : 1u);
    __atomic_add_fetch(&g_sq_diag_shd_clamps, 1u, __ATOMIC_RELAXED);
    return 1;
}

static int sq_clamp_c8_rec_120_100_noflush(int ntsc) {
    uint32_t rec_act = 7u, rec_meta = 7u;
    int has_rec_meta = 0;
    if (!sq_read_raw_rec_fps(8, &rec_act, &rec_meta, &has_rec_meta)) {
        return 0;
    }
    int rec_bad = (rec_act == 5u || rec_act == 6u ||
                   (has_rec_meta && (rec_meta == 5u || rec_meta == 6u))) ? 1 : 0;
    if (!rec_bad) {
        return 0;
    }
    sq_stock_c8_rec_fps_set(ntsc ? 0u : 1u);
    __atomic_add_fetch(&g_sq_diag_rec_fps_clamps, 1u, __ATOMIC_RELAXED);
    return 1;
}

/* Shared helper computing target clamped PRM 0x055c raw value & MID 86 commit alias for
 * 3.5K HD (5645/5646: blocks 120/100fps -> 60/50fps) and 3.5K OG (5643/5644: blocks 1..15fps -> 30/25fps
 * and 120/100fps -> 60/50fps). Returns target_raw (or 0 if current cf is already valid). */
static uint32_t sq_compute_cap_fps_clamp(uint32_t mode, int ntsc, uint32_t *out_alias) {
    if (out_alias) {
        *out_alias = 0u;
    }
    const volatile uint32_t *cf_p = sq_native_cap_fps_get();
    if (!cf_p) {
        return 0u;
    }
    uint32_t cf = *cf_p;
    int is_ntsc = (ntsc != 0) ? 1 : 0;
    uint32_t target_raw = 0u;
    uint32_t target_alias = 0u;
    if (sq_mode_is_35k_hd(mode)) {
        if (cf == SQ_CAP_RAW_120FPS || cf == SQ_CAP_RAW_100FPS) {
            target_raw   = is_ntsc ? SQ_CAP_RAW_60FPS   : SQ_CAP_RAW_50FPS;
            target_alias = is_ntsc ? SQ_CAP_ALIAS_60FPS : SQ_CAP_ALIAS_50FPS;
        }
    } else if (sq_mode_is_35k_og(mode)) {
        if (cf >= SQ_CAP_RAW_15FPS && cf <= SQ_CAP_RAW_1FPS) {
            target_raw   = is_ntsc ? SQ_CAP_RAW_30FPS   : SQ_CAP_RAW_25FPS;
            target_alias = is_ntsc ? SQ_CAP_ALIAS_30FPS : SQ_CAP_ALIAS_25FPS;
        } else if (cf == SQ_CAP_RAW_120FPS || cf == SQ_CAP_RAW_100FPS) {
            target_raw   = is_ntsc ? SQ_CAP_RAW_60FPS   : SQ_CAP_RAW_50FPS;
            target_alias = is_ntsc ? SQ_CAP_ALIAS_60FPS : SQ_CAP_ALIAS_50FPS;
        }
    }
    if (out_alias) {
        *out_alias = target_alias;
    }
    return target_raw;
}

/* Clamps stale PRM 0x055c (MID 86 S&Q Frame Rate) in AP RAM (.act + .meta + NVRAM + UI)
 * outside live True S&Q (Normal Movie, Still, & Playback) via sq_stock_cap_fps_set + HAITA flush
 * (never dispatching live CP/MPR S&Q commit 0x01cd7290 outside live True S&Q, and strictly suppressed
 * during RAW=ON / RAW-restore shadow carrier transitions!). */
static int sq_clamp_cap_fps_nonlive_sq_noflush(uint32_t mode, int ntsc) {
    if ((sq_is_true_sq_hook() != 0u && og_live_movie_active() != 0) ||
        sq_cdng_shadow_or_restore_active() != 0) {
        return 0;
    }
    uint32_t target_raw = sq_compute_cap_fps_clamp(mode, ntsc, (uint32_t *)0);
    if (target_raw == 0u) {
        return 0;
    }
    sq_stock_cap_fps_set(target_raw);
    __atomic_add_fetch(&g_sq_diag_clamps, 1u, __ATOMIC_RELAXED);
    return 1;
}

/* Clamps incompatible PRM 0x055c synchronously in LIVE True S&Q BEFORE AD_APPLYING commits
 * 137/138 (so before_cp_format never sees pre_bad==1 and never reverts CP+MPR to Stock!).
 * Gated ONLY on !cdng_sq_restore_is_pending() (matching sq_on_enter_policy_hook; NOT blocked
 * by Normal Movie RAW=ON when True S&Q is independently active!). */
static int sq_clamp_cap_fps_live_sq_noflush(uint32_t mode, int ntsc, uint32_t *out_alias) {
    if (out_alias) {
        *out_alias = 0u;
    }
    if (sq_is_true_sq_hook() == 0u || og_live_movie_active() == 0 ||
        cdng_sq_restore_is_pending() != 0) {
        return 0;
    }
    uint32_t target_alias = 0u;
    uint32_t target_raw = sq_compute_cap_fps_clamp(mode, ntsc, &target_alias);
    if (target_raw == 0u || target_alias == 0u) {
        return 0;
    }
    sq_stock_cap_fps_set(target_raw);
    __atomic_add_fetch(&g_sq_diag_clamps, 1u, __ATOMIC_RELAXED);
    if (out_alias) {
        *out_alias = target_alias;
    }
    return 1;
}

/* Clamps BOTH Normal Movie PRM 0x0531 == 5/6 AND S&Q PRM 0x0558 == 5/6 -> 0/1 when on 5645/5646,
 * guarded against re-entry via g_sq_clamping, issuing a single HAITA flush. */
static int sq_clamp_both_35k_hd_120_100(int ntsc, int *out_shd_clamped) {
    int shd_c = 0;
    int rec_c = 0;
    if (__atomic_exchange_n(&g_sq_clamping, 1u, __ATOMIC_ACQ_REL) == 0u) {
        shd_c = sq_clamp_shd_120_100_noflush(ntsc);
        rec_c = sq_clamp_c8_rec_120_100_noflush(ntsc);
        if (shd_c || rec_c) {
            sq_do_haita_flush();
        }
        __atomic_store_n(&g_sq_clamping, 0u, __ATOMIC_RELEASE);
    }
    if (out_shd_clamped) {
        *out_shd_clamped = shd_c;
    }
    return (shd_c || rec_c) ? 1 : 0;
}

/* =========================================================================
 * 5. Seam 1..4 Implementations (Wired over PH[26] sq_seam_sites)
 * ========================================================================= */

/* Seam 1 (bl @ sq_is_true_sq_stub): 1 iff True S&Q {10..14, 16}; 0 in Timelapse {24..29}. */
__attribute__((visibility("default")))
uint32_t sq_is_true_sq_hook(void) {
    const volatile uint32_t *ep = sq_native_exposure_mode_get();
    if (!ep) {
        return 0u;
    }
    return (uint32_t)sq_exp_mode_is_true_sq(*ep);
}

/* Seam 2 (bl @ sq_mode_allowed_stub): 1 iff True S&Q & mode in {3, 4, 5, 6}; 0 for 1,2,7,8 & Timelapse. */
__attribute__((visibility("default")))
uint32_t sq_mode_allowed_hook(uint32_t mode) {
    if (!sq_is_true_sq_hook()) {
        return 0u;
    }
    return sq_mode_is_35k_any(mode) ? 1u : 0u;
}

/* Seam 3 (bl @ sq_ff_crop_override_stub):
 *   mode == 0 -> True S&Q & *PRM_055c in {4 (60fps), 5 (50fps)}
 *   mode != 0 -> True S&Q & mode in {3, 4} (3.5K OG) & *PRM_055c in {4, 5} */
__attribute__((visibility("default")))
uint32_t sq_ff_crop_override_hook(uint32_t mode) {
    if (!sq_is_true_sq_hook()) {
        return 0u;
    }
    const volatile uint32_t *cf_p = sq_native_cap_fps_get();
    if (!cf_p) {
        return 0u;
    }
    uint32_t cf = *cf_p;
    if (cf != SQ_CAP_RAW_60FPS && cf != SQ_CAP_RAW_50FPS) {
        return 0u;
    }
    if (mode == 0u || sq_mode_is_35k_og(mode)) {
        return 1u;
    }
    return 0u;
}

/* Seam 4 (bl @ sq_on_enter_policy_stub):
 *   site: 0 = port_og_mr_cp_pre, 1 = before_cp_format, 2 = maybe_auto_reconcile_idle.
 *   pending_mode: target custom mode (0..8) when known pre-apply (site 0/1), or 0 (inspect active). */
__attribute__((visibility("default")))
void sq_on_enter_policy_hook(uint32_t site, uint32_t pending_mode) {
    __atomic_add_fetch(&g_sq_diag_enter_calls, 1u, __ATOMIC_RELAXED);

    if (__atomic_load_n(&ad_mr_loading, __ATOMIC_ACQUIRE) != 0u) {
        __atomic_store_n(&g_sq_mr_loaded, 0u, __ATOMIC_RELEASE);
        __atomic_store_n(&g_sq_nm_mr_loaded, 0u, __ATOMIC_RELEASE);
    }

    if (!sq_is_true_sq_hook()) {
        __atomic_store_n(&g_sq_clamp_cooldown, 0u, __ATOMIC_RELEASE);
        __atomic_add_fetch(&g_sq_diag_timelapse_suspends, 1u, __ATOMIC_RELAXED);
        og_sq_suspend_ff();
        return;
    }

    if (cdng_sq_restore_is_pending()) {
        return;
    }

    if (site > 2u || og_movie_or_still_menu_allowed() == 0) {
        return;
    }

    /* Eagerly initialize BOTH S&Q 9-slot and Normal Movie carrier-slot active tables on sites 1/2
     * (site 0 runs with ad_mr_loading==1 and stays strictly I/O-free) BEFORE any user menu edit. */
    if (site != 0u &&
        og_movie_adapter_busy() == 0 &&
        __atomic_load_n(&ad_mr_loading, __ATOMIC_ACQUIRE) == 0u &&
        __atomic_load_n(&g_sq_slots_restoring, __ATOMIC_ACQUIRE) == 0u &&
        __atomic_load_n(&g_sq_nm_slots_restoring, __ATOMIC_ACQUIRE) == 0u &&
        __atomic_load_n(&g_sq_clamping, __ATOMIC_ACQUIRE) == 0u) {
        int mr_idx = 0;
        uint32_t mr_tag = sq_current_mr_tag(&mr_idx);
        sq_slots_ensure_active_ready(mr_idx, mr_tag, 1);
        sq_nm_slots_ensure_active_ready(mr_idx, mr_tag, 1, 1);
    }
    /* Periodic S&Q idle tick (site == 2) saves BOTH S&Q 9-slots AND Normal Movie carrier slots! */
    if (site == 2u && og_movie_adapter_busy() == 0) {
        sq_nm_slots_save_current();
        sq_slots_save_current();
    }
    if (og_live_movie_active() == 0) {
        return;
    }
    if (site == 2u && (og_movie_adapter_busy() != 0 || og_r358_ff_active() != 0)) {
        return;
    }

    uint32_t mode = (pending_mode != 0u) ? pending_mode : og_movie_adapter_active_mode();
    const volatile uint32_t *ntsc_p = native_ntsc_get();
    uint32_t is_ntsc = (!ntsc_p || *ntsc_p == 0u) ? 1u : 0u;

    /* In True S&Q on 5645/5646, auto-clamp BOTH stale PRM 0x0558 == 5/6 AND stale
     * PRM 0x0531 == 5/6 -> 0/1 via set_fn + HAITA flush (0x0252fc78), guarded against re-entry! */
    if (sq_mode_is_35k_hd(mode)) {
        (void)sq_clamp_both_35k_hd_120_100((int)is_ntsc, (int *)0);
    }

    const volatile uint32_t *cf_p = sq_native_cap_fps_get();
    if (!cf_p) {
        return;
    }
    uint32_t cf = *cf_p;

    uint32_t target_raw = 0u;
    uint32_t target_alias = 0u;
    if (sq_mode_is_35k_og(mode)) {
        if (cf >= SQ_CAP_RAW_15FPS && cf <= SQ_CAP_RAW_1FPS) {
            target_raw   = is_ntsc ? SQ_CAP_RAW_30FPS   : SQ_CAP_RAW_25FPS;
            target_alias = is_ntsc ? SQ_CAP_ALIAS_30FPS : SQ_CAP_ALIAS_25FPS;
        } else if (cf == SQ_CAP_RAW_120FPS || cf == SQ_CAP_RAW_100FPS) {
            target_raw   = is_ntsc ? SQ_CAP_RAW_60FPS   : SQ_CAP_RAW_50FPS;
            target_alias = is_ntsc ? SQ_CAP_ALIAS_60FPS : SQ_CAP_ALIAS_50FPS;
        }
    } else if (sq_mode_is_35k_hd(mode) && (cf == SQ_CAP_RAW_120FPS || cf == SQ_CAP_RAW_100FPS)) {
        target_raw   = is_ntsc ? SQ_CAP_RAW_60FPS   : SQ_CAP_RAW_50FPS;
        target_alias = is_ntsc ? SQ_CAP_ALIAS_60FPS : SQ_CAP_ALIAS_50FPS;
    }

    if (target_alias != 0u) {
        if (site == 2u) {
            uint32_t cd = __atomic_load_n(&g_sq_clamp_cooldown, __ATOMIC_ACQUIRE);
            if (cd != 0u) {
                __atomic_store_n(&g_sq_clamp_cooldown, cd - 1u, __ATOMIC_RELEASE);
                return;
            }
        }
        if (__atomic_exchange_n(&g_sq_clamping, 1u, __ATOMIC_ACQ_REL) != 0u) {
            return;
        }
        __atomic_store_n(&g_sq_clamp_cooldown, SQ_CLAMP_COOLDOWN_TICKS, __ATOMIC_RELEASE);
        sq_stock_cap_fps_set(target_raw);
        sq_stock_cap_fps_commit(target_alias);
        __atomic_add_fetch(&g_sq_diag_clamps, 1u, __ATOMIC_RELAXED);
        __atomic_store_n(&g_sq_diag_last_clamp_alias, target_alias, __ATOMIC_RELEASE);
        __atomic_store_n(&g_sq_clamping, 0u, __ATOMIC_RELEASE);
    } else {
        __atomic_store_n(&g_sq_clamp_cooldown, 0u, __ATOMIC_RELEASE);
    }
}

/* =========================================================================
 * 5b. PH[28] Cross-Dial Wrappers over PH[26] Carrier-Slot & Clamp Sites
 * ========================================================================= */
__attribute__((visibility("default")))
void sq_slots_save_carrier_hook(void) {
    if (og_movie_or_still_menu_allowed() == 0) {
        return;
    }
    sq_nm_slots_save_current();
    sq_slots_save_current();
    /* Retry any pending MR0 Flash write that failed transiently on a prior switch. */
    int mr_idx = 0;
    (void)sq_current_mr_tag(&mr_idx);
    if (mr_idx == 0 &&
        __atomic_load_n(&ad_mr_loading, __ATOMIC_ACQUIRE) == 0u &&
        sq_cdng_shadow_or_restore_active() == 0) {
        if (__atomic_load_n(&g_sq_nm_slots_dirty_gen, __ATOMIC_ACQUIRE) !=
            __atomic_load_n(&g_sq_nm_slots_flushed_gen, __ATOMIC_ACQUIRE)) {
            sq_nm_slots_flush_serialized();
        }
        if (__atomic_load_n(&g_sq_slots_dirty_gen, __ATOMIC_ACQUIRE) !=
            __atomic_load_n(&g_sq_slots_flushed_gen, __ATOMIC_ACQUIRE)) {
            sq_slots_flush_serialized();
        }
    }
}

__attribute__((visibility("default")))
void sq_slots_apply_target_hook(const sq_og_movie_config_t *cfg, int ntsc,
                                int include_ordinary_non_hd, uint32_t alias,
                                int restore_quality) {
    if (!cfg || og_movie_or_still_menu_allowed() == 0) {
        return;
    }
    if (restore_quality != 0) {
        cdng_raw_on_nonlive_user_format_commit();
    }
    int did_apply = sq_nm_apply_target_noflush(cfg, ntsc, include_ordinary_non_hd, alias, restore_quality);
    if (restore_quality != 0) {
        did_apply |= sq_slots_restore_for_noflush(cfg->mode, cfg->format, alias, ntsc);
    } else if (sq_mode_is_35k_hd(cfg->mode)) {
        if (__atomic_exchange_n(&g_sq_clamping, 1u, __ATOMIC_ACQ_REL) == 0u) {
            did_apply |= sq_clamp_c8_rec_120_100_noflush(ntsc);
            __atomic_store_n(&g_sq_clamping, 0u, __ATOMIC_RELEASE);
        }
    }
    uint32_t live_cap_commit_alias = 0u;
    if (sq_mode_is_35k_hd(cfg->mode) || sq_mode_is_35k_og(cfg->mode)) {
        if (__atomic_exchange_n(&g_sq_clamping, 1u, __ATOMIC_ACQ_REL) == 0u) {
            if (sq_is_true_sq_hook() != 0u && og_live_movie_active() != 0) {
                did_apply |= sq_clamp_cap_fps_live_sq_noflush(cfg->mode, ntsc, &live_cap_commit_alias);
            } else {
                did_apply |= sq_clamp_cap_fps_nonlive_sq_noflush(cfg->mode, ntsc);
            }
            __atomic_store_n(&g_sq_clamping, 0u, __ATOMIC_RELEASE);
        }
    }
    if (did_apply) {
        sq_do_haita_flush();
    }
    if (live_cap_commit_alias != 0u) {
        if (__atomic_exchange_n(&g_sq_clamping, 1u, __ATOMIC_ACQ_REL) == 0u) {
            __atomic_store_n(&g_sq_clamp_cooldown, SQ_CLAMP_COOLDOWN_TICKS, __ATOMIC_RELEASE);
            sq_stock_cap_fps_commit(live_cap_commit_alias);
            __atomic_store_n(&g_sq_diag_last_clamp_alias, live_cap_commit_alias, __ATOMIC_RELEASE);
            __atomic_store_n(&g_sq_clamping, 0u, __ATOMIC_RELEASE);
        }
    }
}

/* Hooked at adapter_submit's live park commit BL og_native_menu_stock_commit(park_alias).
 * When exiting ANY 4K-backed custom mode (5641/5642/5643/5644/5638/5639/5650) directly to Stock 138
 * (park_alias == 138, ad_target_cfg.mode == 0, ad_target_cfg.format == 8), AD_WAIT_HD_SETTLE finishes
 * immediately after AD_APPLYING's sq_slots_apply_target_hook without a second 8->8 stock commit.
 * Unconditionally matching AD_APPLYING here (including RAW=OFF -> Stock 138 @ 120p & RAW=ON -> 2.3K)
 * keeps AP *PRM_0531 and CP/MPR 100% synchronized! */
__attribute__((visibility("default")))
int sq_adapter_submit_park_commit_hook(uint32_t park_alias) {
    if (park_alias == SQ_ALIAS_XAVC_S_HD &&
        __atomic_load_n(&ad_phase, __ATOMIC_ACQUIRE) == 1u &&
        ad_target_cfg.mode == 0u &&
        ad_target_cfg.format == SQ_RAW_XAVC_S_HD &&
        __atomic_load_n(&ad_req_id, __ATOMIC_ACQUIRE) != 0u &&
        __atomic_load_n(&ad_mr_recall_pending, __ATOMIC_ACQUIRE) == 0u &&
        og_movie_or_still_menu_allowed() != 0) {
        sq_slots_apply_target_hook(&ad_target_cfg, (int)ad_target_ntsc, 1, ad_target_alias, 1);
    }
    return orig_og_native_menu_stock_commit(park_alias);
}

/* Hooked at og_movie_adapter_tick's AD_IDLE BL og_native_menu_tick_cleanup.
 * Runs across Normal Movie, True S&Q, Still, AND Playback (strictly skipped in Timelapse, MR load,
 * active recording/writer drain, active switch phases, and RAW=ON / RAW-restore / 10-tick cold-boot RAW windows):
 *   1. Eagerly loads/migrates active slot tables (including live NTSC<->PAL toggle detection),
 *   2. Auto-clamps stale 0x0531 == 5/6, 0x0558 == 5/6, and 0x055c == 2/3 (or 8..15 on 5643/5644)
 *      outside live True S&Q (Normal Movie, Still, & Playback) with 0 idle Flash writes! */
__attribute__((visibility("default")))
void sq_idle_tick_cleanup_hook(void) {
    orig_og_native_menu_tick_cleanup();
    if (__atomic_load_n(&ad_mr_loading, __ATOMIC_ACQUIRE) != 0u) {
        __atomic_store_n(&g_sq_mr_loaded, 0u, __ATOMIC_RELEASE);
        __atomic_store_n(&g_sq_nm_mr_loaded, 0u, __ATOMIC_RELEASE);
        return;
    }
    if (og_movie_or_still_menu_allowed() == 0 ||
        og_movie_adapter_busy() != 0 ||
        __atomic_load_n(&ad_phase, __ATOMIC_ACQUIRE) != 0u ||
        __atomic_load_n(&ad_rec_active, __ATOMIC_ACQUIRE) != 0u ||
        __atomic_load_n(&ad_writer_busy, __ATOMIC_ACQUIRE) != 0u ||
        __atomic_load_n(&r358_frontend_state[0], __ATOMIC_ACQUIRE) != 0u ||
        __atomic_load_n(&g_sq_slots_restoring, __ATOMIC_ACQUIRE) != 0u ||
        __atomic_load_n(&g_sq_nm_slots_restoring, __ATOMIC_ACQUIRE) != 0u ||
        __atomic_load_n(&g_sq_clamping, __ATOMIC_ACQUIRE) != 0u ||
        sq_cdng_shadow_or_restore_active() != 0) {
        return;
    }

    int mr_idx = 0;
    uint32_t mr_tag = sq_current_mr_tag(&mr_idx);
    sq_slots_ensure_active_ready(mr_idx, mr_tag, sq_is_true_sq_hook() ? 1 : 0);
    sq_nm_slots_ensure_active_ready(mr_idx, mr_tag, 1, 1);

    if (sq_is_true_sq_hook() != 0u && og_live_movie_active() != 0) {
        /* Live True S&Q clamping is handled by sq_on_enter_policy_hook (set + commit). */
        return;
    }

    const volatile uint32_t *ntsc_p = native_ntsc_get();
    int is_ntsc = (!ntsc_p || *ntsc_p == 0u) ? 1 : 0;
    uint32_t eff_mode = (og_live_movie_active() != 0)
                            ? og_movie_adapter_active_mode()
                            : sq_effective_custom_mode();
    if (sq_mode_is_35k_hd(eff_mode)) {
        (void)sq_clamp_both_35k_hd_120_100(is_ntsc, (int *)0);
    }
    if (sq_mode_is_35k_hd(eff_mode) || sq_mode_is_35k_og(eff_mode)) {
        if (__atomic_exchange_n(&g_sq_clamping, 1u, __ATOMIC_ACQ_REL) == 0u) {
            if (sq_clamp_cap_fps_nonlive_sq_noflush(eff_mode, is_ntsc)) {
                sq_do_haita_flush();
            }
            __atomic_store_n(&g_sq_clamping, 0u, __ATOMIC_RELEASE);
        }
    }
}

/* Hooked at og_deferred_custom_raw's BL carrier_ok_for (Still Photo & Playback).
 * Clamps stale 0x0531 == 5/6 (+ 0x0558 == 5/6) on saved 5645/5646 and updates obs->config.frame_rate
 * in-place so og_deferred_custom_raw() returns 0x80000005/0x80000006 (never misreporting Stock 138
 * in MID 34 while hiding 120p/100p!). PRM 0x055c is clamped on sq_slots_apply_target_hook &
 * sq_idle_tick_cleanup_hook rather than inside this MenuDB getter. */
__attribute__((visibility("default")))
int sq_carrier_ok_clamp_shd_deferred_hook(sq_og_movie_observation_t *obs, uint32_t mode) {
    if (obs && og_movie_or_still_menu_allowed() != 0 && sq_cdng_shadow_or_restore_active() == 0) {
        if (sq_mode_is_35k_hd(mode) && obs->config.format == SQ_RAW_XAVC_S_HD) {
            int obs_bad = (obs->config.frame_rate == 5u || obs->config.frame_rate == 6u) ? 1 : 0;
            int shd_clamped = 0;
            (void)sq_clamp_both_35k_hd_120_100(obs->ntsc, &shd_clamped);
            if (obs_bad || shd_clamped) {
                uint32_t target = obs->ntsc ? 0u : 1u;
                if (!shd_clamped && __atomic_exchange_n(&g_sq_clamping, 1u, __ATOMIC_ACQ_REL) == 0u) {
                    native_shd_frame_set(target);
                    sq_do_haita_flush();
                    __atomic_add_fetch(&g_sq_diag_shd_clamps, 1u, __ATOMIC_RELAXED);
                    __atomic_store_n(&g_sq_clamping, 0u, __ATOMIC_RELEASE);
                }
                obs->config.frame_rate = target;
            }
        }
    }
    return orig_carrier_ok_for(obs, mode);
}

__attribute__((visibility("default")))
void sq_slots_restore_stock_hook(uint32_t alias) {
    cdng_raw_on_nonlive_user_format_commit();
    if (og_movie_or_still_menu_allowed() == 0) {
        return;
    }
    const volatile uint32_t *ntsc_p = native_ntsc_get();
    int is_ntsc = (!ntsc_p || *ntsc_p == 0u) ? 1 : 0;
    int did_apply = sq_nm_restore_stock_alias_noflush(alias, is_ntsc);
    uint32_t fmt = sq_fmt_for_alias(alias);
    if (fmt != 0u) {
        did_apply |= sq_slots_restore_for_noflush(0u, fmt, alias, is_ntsc);
    }
    if (did_apply) {
        sq_do_haita_flush();
    }
}

__attribute__((visibility("default")))
void sq_slots_set_ff_hook(uint32_t alias, int ntsc) {
    if (og_movie_or_still_menu_allowed() == 0) {
        return;
    }
    cdng_raw_on_nonlive_user_format_commit();
    int is_ntsc = (ntsc != 0) ? 1 : 0;
    int did_apply = sq_nm_set_ff_carrier_noflush(alias, is_ntsc);
    uint32_t fmt = sq_fmt_for_alias(alias);
    if (fmt != 0u) {
        did_apply |= sq_slots_restore_for_noflush(0u, fmt, alias, is_ntsc);
    }
    if (did_apply) {
        sq_do_haita_flush();
    }
}

/* Restores the active format's saved Normal Movie carrier PRMs & S&Q 9-slot PRMs
 * when an explicit live user MID 34 commit exits RAW shadow/pending state via og_movie_request's
 * same_config fast-path (rc == OG_SWITCH_OK && ad_req_id == req0, where AD_APPLYING does not run). */
__attribute__((visibility("default")))
void sq_slots_restore_same_config_hook(uint32_t alias) {
    if (og_movie_or_still_menu_allowed() == 0) {
        return;
    }
    const volatile uint32_t *ntsc_p = native_ntsc_get();
    int is_ntsc = (!ntsc_p || *ntsc_p == 0u) ? 1 : 0;
    if (alias >= SQ_ALIAS_XAVC_HS_4K && alias <= SQ_ALIAS_XAVC_SI_HD) {
        sq_slots_restore_stock_hook(alias);
        return;
    }
    if (alias == SQ_ALIAS_FF_S4K || alias == SQ_ALIAS_FF_HS4K) {
        sq_slots_set_ff_hook(alias, is_ntsc);
        return;
    }
    uint32_t mode = 0u;
    uint32_t fmt = 0u;
    if (alias >= 5641u && alias <= 5644u) {
        mode = alias - 5640u;
        fmt = SQ_RAW_XAVC_S_4K;
    } else if (alias == 5645u || alias == 5646u) {
        mode = alias - 5640u;
        fmt = SQ_RAW_XAVC_S_HD;
    } else if (alias == 5650u) {
        mode = SQ_MODE_58K_HS_4K;
        fmt = SQ_RAW_XAVC_HS_4K;
    } else if (alias == 5651u) {
        mode = SQ_MODE_58K_SI_HD;
        fmt = SQ_RAW_XAVC_SI_HD;
    } else {
        return;
    }

    uint32_t def_fps = is_ntsc ? 0u : 1u;
    uint32_t fps = def_fps;
    uint32_t qual = 0u;
    if (sq_mode_is_legacy_og(mode)) {
        fps = is_ntsc ? 4u : 3u;
        qual = sq_nm_restore_s4k_quality_hook(mode, fmt, alias, fps, is_ntsc ? 16u : 14u);
    } else if (sq_mode_is_35k_og(mode)) {
        fps = sq_nm_restore_s4k_fps_hook(mode, fmt, 0u, is_ntsc, def_fps);
        qual = sq_nm_restore_s4k_quality_hook(mode, fmt, 0u, fps, 0u);
    } else if (sq_mode_is_35k_hd(mode)) {
        fps = sq_nm_restore_shd_fps_hook(mode, is_ntsc, def_fps);
    } else {
        fps = 1u;
    }

    sq_og_movie_config_t cfg;
    cfg.mode = mode;
    cfg.format = fmt;
    cfg.frame_rate = fps;
    cfg.quality = qual;
    cfg.width = 0u;
    cfg.height = 0u;
    sq_slots_apply_target_hook(&cfg, is_ntsc, 1, alias, 1);
}

__attribute__((visibility("default")))
void sq_mr_cp_pre_entry_hook(uint8_t *ctx) {
    int bad = 0;
    if (ctx && !og_sq_mode_active()) {
        uint32_t in_fmt = *(const volatile uint32_t *)(ctx + 0xfa64u);
        if (in_fmt == SQ_RAW_XAVC_S_HD) {
            uint32_t in_shd_fps = *(const volatile uint32_t *)(ctx + 0xfa7cu);
            if (in_shd_fps == 5u || in_shd_fps == 6u) {
                bad = 1;
            }
        }
    }
    if (bad) {
        __atomic_add_fetch(&g_sq_mr_pre_bad_shd, 1u, __ATOMIC_ACQ_REL);
    }
    sq_mr_cp_pre_orig_cont(ctx);
    if (bad) {
        __atomic_sub_fetch(&g_sq_mr_pre_bad_shd, 1u, __ATOMIC_ACQ_REL);
    }
}

__attribute__((visibility("default")))
int sq_before_cp_format_entry_hook(uint8_t size, uint8_t sysfr) {
    int bad = (size == 5u && (sysfr == 6u || sysfr == 7u)) ? 1 : 0;
    if (bad) {
        __atomic_add_fetch(&g_sq_cp_fmt_bad_shd, 1u, __ATOMIC_ACQ_REL);
    }
    int rc = sq_before_cp_format_orig_cont(size, sysfr);
    if (bad) {
        __atomic_sub_fetch(&g_sq_cp_fmt_bad_shd, 1u, __ATOMIC_ACQ_REL);
    }
    return rc;
}

__attribute__((visibility("default")))
int sq_carrier_ok_clamp_shd_reconcile_hook(sq_og_movie_observation_t *obs, uint32_t mode) {
    if (obs && !og_sq_mode_active() && sq_mode_is_35k_hd(mode) &&
        obs->config.format == SQ_RAW_XAVC_S_HD) {
        int obs_bad = (obs->config.frame_rate == 5u || obs->config.frame_rate == 6u) ? 1 : 0;
        int shd_clamped = 0;
        (void)sq_clamp_both_35k_hd_120_100(obs->ntsc, &shd_clamped);
        if (obs_bad || shd_clamped) {
            uint32_t target = obs->ntsc ? 0u : 1u;
            if (!shd_clamped && __atomic_exchange_n(&g_sq_clamping, 1u, __ATOMIC_ACQ_REL) == 0u) {
                native_shd_frame_set(target);
                sq_do_haita_flush();
                __atomic_add_fetch(&g_sq_diag_shd_clamps, 1u, __ATOMIC_RELAXED);
                __atomic_store_n(&g_sq_clamping, 0u, __ATOMIC_RELEASE);
            }
            obs->config.frame_rate = target;
        }
    }
    return orig_carrier_ok_for(obs, mode);
}

static int sq_carrier_ok_clamp_shd_preapply_common(sq_og_movie_observation_t *obs, uint32_t mode,
                                                   int in_flight_bad, int clear_stale_on_refuse) {
    if (obs && sq_mode_is_35k_hd(mode) && obs->config.format == SQ_RAW_XAVC_S_HD) {
        if (!og_sq_mode_active()) {
            int obs_bad = (obs->config.frame_rate == 5u || obs->config.frame_rate == 6u) ? 1 : 0;
            int shd_clamped = 0;
            (void)sq_clamp_both_35k_hd_120_100(obs->ntsc, &shd_clamped);
            if (obs_bad && !shd_clamped &&
                __atomic_exchange_n(&g_sq_clamping, 1u, __ATOMIC_ACQ_REL) == 0u) {
                native_shd_frame_set(obs->ntsc ? 0u : 1u);
                sq_do_haita_flush();
                __atomic_add_fetch(&g_sq_diag_shd_clamps, 1u, __ATOMIC_RELAXED);
                __atomic_store_n(&g_sq_clamping, 0u, __ATOMIC_RELEASE);
                shd_clamped = 1;
            }
            if (in_flight_bad || obs_bad || shd_clamped) {
                if (clear_stale_on_refuse) {
                    orig_clear_stale_fw_if_needed();
                    __atomic_store_n(&ad_need_cp_verify, 1u, __ATOMIC_RELEASE);
                }
                return 0;
            }
        } else {
            if (sq_is_true_sq_hook()) {
                (void)sq_clamp_both_35k_hd_120_100(obs->ntsc, (int *)0);
            }
            if (in_flight_bad) {
                if (clear_stale_on_refuse) {
                    orig_clear_stale_fw_if_needed();
                    __atomic_store_n(&ad_need_cp_verify, 1u, __ATOMIC_RELEASE);
                }
                return 0;
            }
        }
    }
    return orig_carrier_ok_for(obs, mode);
}

__attribute__((visibility("default")))
int sq_carrier_ok_clamp_shd_mr_hook(sq_og_movie_observation_t *obs, uint32_t mode) {
    int in_flight_bad = (!og_sq_mode_active() &&
                         __atomic_load_n(&g_sq_mr_pre_bad_shd, __ATOMIC_ACQUIRE) != 0u) ? 1 : 0;
    return sq_carrier_ok_clamp_shd_preapply_common(obs, mode, in_flight_bad, 0);
}

__attribute__((visibility("default")))
int sq_carrier_ok_clamp_shd_cpfmt_hook(sq_og_movie_observation_t *obs, uint32_t mode) {
    int in_flight_bad = (__atomic_load_n(&g_sq_cp_fmt_bad_shd, __ATOMIC_ACQUIRE) != 0u) ? 1 : 0;
    return sq_carrier_ok_clamp_shd_preapply_common(obs, mode, in_flight_bad, 1);
}

/* Generalize sq_cap_fps_val_ok() to block cf == 2/3 (120/100fps) on BOTH 5645 & 5646! */
__attribute__((visibility("default")))
int sq_cap_fps_val_ok_hook(uint32_t cf, uint32_t mode) {
    if (sq_mode_is_35k_og(mode)) {
        return (cf >= 4u && cf <= 7u) ? 1 : 0;
    }
    if (sq_mode_is_35k_hd(mode)) {
        return (cf != SQ_CAP_RAW_120FPS && cf != SQ_CAP_RAW_100FPS) ? 1 : 0;
    }
    return 1;
}

/* Bypass stale vtB disable cache ([0x5a53150]) for ALL 7 120p/100p & 120/100fps aliases:
 *   - MID 39 (PRM 0x0531): 0x00af -> 0x86, 0x00b0 -> 0x87, 0x00b4 -> 0x86
 *   - MID 81 (PRM 0x0558): 0x0143 -> 0x10d, 0x0144 -> 0x10e
 *   - MID 86 (PRM 0x055c): 0x015b -> 0x125, 0x015c -> 0x126 */
__attribute__((visibility("default")))
int sq_custom_option_disabled_hook(uint32_t alias, uint32_t *out) {
    uint32_t dis_idx = 0u;
    if (alias == 0x00afu || alias == 0x00b4u)      dis_idx = 0x86u;
    else if (alias == 0x00b0u)                     dis_idx = 0x87u;
    else if (alias == 0x0143u)                     dis_idx = 0x10du;
    else if (alias == 0x0144u)                     dis_idx = 0x10eu;
    else if (alias == 0x015bu)                     dis_idx = 0x125u;
    else if (alias == 0x015cu)                     dis_idx = 0x126u;

    if (dis_idx != 0u) {
        sq_native_predicate fn = main_native_option_predicate(dis_idx);
        *out = (fn && fn()) ? 1u : 0u;
        return 1;
    }
    return orig_custom_option_disabled(alias, out);
}

/* Hooked at RELA 0x058f9118 (vt2+0xb00, replacing 0x01c1fa78):
 * Mirrors port_cached_option_disabled (RELA 0x058f9130) for MenuDB's vtB byte[2] visibility cache
 * ([0x5a53150]) on all 7 120p/100p & 120/100fps aliases so same-carrier in-menu switches
 * (5645/5646 <-> Stock 138) NEVER hide 120p/100p on 138 or leave stale grayed 120p/100p visible on 5645/5646! */
__attribute__((visibility("default")))
uint32_t sq_cached_option_visible_hook(void *self, uint32_t alias) {
    uint32_t vis_idx = 0u;
    if (alias == 0x00afu)      vis_idx = 0x37u;
    else if (alias == 0x00b0u) vis_idx = 0x38u;
    else if (alias == 0x00b4u) vis_idx = 0x3cu;
    else if (alias == 0x0143u) vis_idx = 0x8au;
    else if (alias == 0x0144u) vis_idx = 0x8bu;
    else if (alias == 0x015bu) vis_idx = 0xa1u;
    else if (alias == 0x015cu) vis_idx = 0xa2u;

    if (vis_idx != 0u) {
        sq_native_predicate fn = main_native_option_vis_predicate(vis_idx);
        return (!fn || fn()) ? 1u : 0u;
    }
    return stock_cached_option_visible(self, alias);
}

/* =========================================================================
 * 6. Seam 5 & Vis Tail: PRM 0x0558 (MID 81) & PRM 0x055c (MID 86) Dynamic Cross-Dial Predicates
 *    - vis 0x8a/0x8b (MID 81 120p/100p) & vis 0xa1/0xa2 (MID 86 120/100fps):
 *        HIDDEN (0) for BOTH 5645 & 5646 across True S&Q, Normal Movie, Still, & Playback;
 *        100% stock on Stock 138 & Timelapse.
 *    - dis 0x10d/0x10e (MID 81 120p/100p) & dis 0x125/0x126 (MID 86 120/100fps):
 *        DISABLED (1) for BOTH 5645 & 5646 across True S&Q, Normal Movie, Still, & Playback;
 *        100% stock on Stock 138 & Timelapse.
 *    - dis 0x127..0x12a (60/50/30/25fps): NULL -> stock HAITA directly.
 *    - dis 0x12b..0x132 (15..1fps): DISABLED (1) on 5643/5644 (3.5K OG) across non-Timelapse dials;
 *        4KFF (5638/5639), 3.5K HD (5645/5646), Stock 137/138, & Timelapse stay enabled.
 * ========================================================================= */
static int sq_eval_vis_35k_sq(uint32_t vis_idx) {
    if (sq_35k_hd_sq_active()) {
        return 0;
    }
    sq_native_predicate stock_fn = sq_stock_option_vis_predicate(vis_idx);
    return stock_fn ? stock_fn() : 1;
}

static int sq_vis_35k_0x8a(void) { return sq_eval_vis_35k_sq(0x8au); }
static int sq_vis_35k_0x8b(void) { return sq_eval_vis_35k_sq(0x8bu); }
static int sq_vis_35k_0xa1(void) { return sq_eval_vis_35k_sq(0xa1u); }
static int sq_vis_35k_0xa2(void) { return sq_eval_vis_35k_sq(0xa2u); }

__attribute__((visibility("default")))
sq_native_predicate sq_option_vis_predicate_tail_hook(uint32_t index) {
    if (index == 0x8au) return sq_pic_pred(sq_vis_35k_0x8a);
    if (index == 0x8bu) return sq_pic_pred(sq_vis_35k_0x8b);
    if (index == 0xa1u) return sq_pic_pred(sq_vis_35k_0xa1);
    if (index == 0xa2u) return sq_pic_pred(sq_vis_35k_0xa2);
    return sq_stock_option_vis_predicate(index);
}

static int sq_eval_cap_fps_disabled(uint32_t dis_idx, int block_now) {
    if (block_now && og_movie_or_still_menu_allowed() != 0) {
        return 1;
    }
    sq_native_predicate stock_fn = sq_stock_option_predicate(dis_idx);
    return stock_fn ? stock_fn() : 0;
}

static int sq_block_35khd_100_120(void) {
    return sq_35k_hd_sq_active();
}

static int sq_block_35kog_slow(void) {
    if (og_movie_or_still_menu_allowed() == 0) {
        return 0;
    }
    return sq_mode_is_35k_og(sq_effective_custom_mode());
}

static int sq_dis_rec_0x10d(void) { return sq_eval_cap_fps_disabled(0x10du, sq_block_35khd_100_120()); }
static int sq_dis_rec_0x10e(void) { return sq_eval_cap_fps_disabled(0x10eu, sq_block_35khd_100_120()); }
static int sq_dis_cap_0x125(void) { return sq_eval_cap_fps_disabled(0x125u, sq_block_35khd_100_120()); }
static int sq_dis_cap_0x126(void) { return sq_eval_cap_fps_disabled(0x126u, sq_block_35khd_100_120()); }
static int sq_dis_cap_0x12b(void) { return sq_eval_cap_fps_disabled(0x12bu, sq_block_35kog_slow()); }
static int sq_dis_cap_0x12c(void) { return sq_eval_cap_fps_disabled(0x12cu, sq_block_35kog_slow()); }
static int sq_dis_cap_0x12d(void) { return sq_eval_cap_fps_disabled(0x12du, sq_block_35kog_slow()); }
static int sq_dis_cap_0x12e(void) { return sq_eval_cap_fps_disabled(0x12eu, sq_block_35kog_slow()); }
static int sq_dis_cap_0x12f(void) { return sq_eval_cap_fps_disabled(0x12fu, sq_block_35kog_slow()); }
static int sq_dis_cap_0x130(void) { return sq_eval_cap_fps_disabled(0x130u, sq_block_35kog_slow()); }
static int sq_dis_cap_0x131(void) { return sq_eval_cap_fps_disabled(0x131u, sq_block_35kog_slow()); }
static int sq_dis_cap_0x132(void) { return sq_eval_cap_fps_disabled(0x132u, sq_block_35kog_slow()); }

__attribute__((visibility("default")))
sq_native_predicate sq_cap_fps_option_disabled_hook(uint32_t dis_idx) {
    if (dis_idx == 0x10du) return sq_pic_pred(sq_dis_rec_0x10d);
    if (dis_idx == 0x10eu) return sq_pic_pred(sq_dis_rec_0x10e);
    if (dis_idx == 0x125u) return sq_pic_pred(sq_dis_cap_0x125);
    if (dis_idx == 0x126u) return sq_pic_pred(sq_dis_cap_0x126);
    if (dis_idx == 0x12bu) return sq_pic_pred(sq_dis_cap_0x12b);
    if (dis_idx == 0x12cu) return sq_pic_pred(sq_dis_cap_0x12c);
    if (dis_idx == 0x12du) return sq_pic_pred(sq_dis_cap_0x12d);
    if (dis_idx == 0x12eu) return sq_pic_pred(sq_dis_cap_0x12e);
    if (dis_idx == 0x12fu) return sq_pic_pred(sq_dis_cap_0x12f);
    if (dis_idx == 0x130u) return sq_pic_pred(sq_dis_cap_0x130);
    if (dis_idx == 0x131u) return sq_pic_pred(sq_dis_cap_0x131);
    if (dis_idx == 0x132u) return sq_pic_pred(sq_dis_cap_0x132);
    return (sq_native_predicate)0;
}

/* =========================================================================
 * 7. Diagnostic Getters (Offline Unicorn & Runtime Inspection)
 * ========================================================================= */
__attribute__((visibility("default")))
uint32_t sq_diag_get_enter_calls(void) {
    return __atomic_load_n(&g_sq_diag_enter_calls, __ATOMIC_ACQUIRE);
}

__attribute__((visibility("default")))
uint32_t sq_diag_get_timelapse_suspends(void) {
    return __atomic_load_n(&g_sq_diag_timelapse_suspends, __ATOMIC_ACQUIRE);
}

__attribute__((visibility("default")))
uint32_t sq_diag_get_clamps(void) {
    return __atomic_load_n(&g_sq_diag_clamps, __ATOMIC_ACQUIRE);
}

__attribute__((visibility("default")))
uint32_t sq_diag_get_last_clamp_alias(void) {
    return __atomic_load_n(&g_sq_diag_last_clamp_alias, __ATOMIC_ACQUIRE);
}

__attribute__((visibility("default")))
uint32_t sq_diag_get_rec_fps_clamps(void) {
    return __atomic_load_n(&g_sq_diag_rec_fps_clamps, __ATOMIC_ACQUIRE);
}

__attribute__((visibility("default")))
uint32_t sq_diag_get_haita_flushes(void) {
    return __atomic_load_n(&g_sq_diag_haita_flushes, __ATOMIC_ACQUIRE);
}

__attribute__((visibility("default")))
uint32_t sq_diag_get_shd_clamps(void) {
    return __atomic_load_n(&g_sq_diag_shd_clamps, __ATOMIC_ACQUIRE);
}

__attribute__((visibility("default")))
uint32_t sq_diag_get_slot_saves(void) {
    return __atomic_load_n(&g_sq_diag_slot_saves, __ATOMIC_ACQUIRE);
}

__attribute__((visibility("default")))
uint32_t sq_diag_get_slot_restores(void) {
    return __atomic_load_n(&g_sq_diag_slot_restores, __ATOMIC_ACQUIRE);
}

__attribute__((visibility("default")))
uint32_t sq_diag_get_slot_writes(void) {
    return __atomic_load_n(&g_sq_diag_slot_writes, __ATOMIC_ACQUIRE);
}

__attribute__((visibility("default")))
uint32_t sq_diag_get_slot_loaded(void) {
    return __atomic_load_n(&g_sq_slots_loaded, __ATOMIC_ACQUIRE);
}

__attribute__((visibility("default")))
uint32_t sq_diag_get_mr_slot_loaded(void) {
    return __atomic_load_n(&g_sq_mr_loaded, __ATOMIC_ACQUIRE);
}

__attribute__((visibility("default")))
uint32_t sq_diag_get_mr_slot_tag(void) {
    return __atomic_load_n(&g_sq_mr_slot_tag, __ATOMIC_ACQUIRE);
}

__attribute__((visibility("default")))
uint32_t sq_diag_get_nm_slot_saves(void) {
    return __atomic_load_n(&g_sq_diag_nm_slot_saves, __ATOMIC_ACQUIRE);
}

__attribute__((visibility("default")))
uint32_t sq_diag_get_nm_slot_restores(void) {
    return __atomic_load_n(&g_sq_diag_nm_slot_restores, __ATOMIC_ACQUIRE);
}

__attribute__((visibility("default")))
uint32_t sq_diag_get_nm_slot_writes(void) {
    return __atomic_load_n(&g_sq_diag_nm_slot_writes, __ATOMIC_ACQUIRE);
}

__attribute__((visibility("default")))
uint32_t sq_diag_get_nm_mr_slot_loaded(void) {
    return __atomic_load_n(&g_sq_nm_mr_loaded, __ATOMIC_ACQUIRE);
}

__attribute__((visibility("default")))
uint32_t sq_diag_get_nm_mr_slot_tag(void) {
    return __atomic_load_n(&g_sq_nm_mr_slot_tag, __ATOMIC_ACQUIRE);
}

#if defined(__clang__) && defined(__aarch64__)
#pragma clang attribute pop
#endif
