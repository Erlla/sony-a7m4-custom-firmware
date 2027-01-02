/*
 * CinemaDNG 12-bit RAW Video & Native RDC6 .SRAW v3 Freestanding AArch64 AP Control,
 * 2-Mode Compression / 6-Resolution Menu, PCIe Gen3 Auto-Boost,
 * 2000 Hz Gyro .gcsv/Inline LMB, Route B Zero-Copy O_DIRECT Linux AIO, Pinned-wring Async DNG & Safe PrFILE2 Bridge (v6.64).
 *
 * SPDX-License-Identifier: Apache-2.0
 * .SRAW v3 container binary format compatibility (A7M4SRAW 4096 B header, FRM3 64 B frame records,
 * A7M4INDX EOF index, and RDC6 tile framing) adapted from xcsilent/a7iv-video-extensions
 * (Copyright 2026 A7 IV Video Extensions Contributors, Apache License 2.0), with modifications for
 * Sony PrFILE2 safe sequential writes (0 exFAT corruption risk), 3-core NEON non-temporal copies,
 * PCIe Gen3 x4 DMA, 95 MiB 0x81123 ping-pong DMM, and FAT32 3.8 GiB self-contained clip splitting.
 *
 * Matches mainline appFw.so freestanding conventions (ap_dcal_bridge.c / hsb_ap.c):
 *   - Compiles with: -target aarch64-freestanding-none -Oz -ffreestanding -fno-builtin
 *     -fno-stack-protector -mno-outline-atomics -mgeneral-regs-only -fpie -Wall -Wextra -Werror
 *   - ZERO .data, ZERO static pointers, ZERO dynamic relocations, ZERO malloc, ZERO FP/SIMD,
 *     ZERO LSE atomics, ZERO EL1-only DC IVAC, compact .bss (< 12 KiB).
 */
#include "cdng_proto.h"
#include "cdng_format.h"
#include "cdng_prfile_io.h"
#include "cdng_audio.h"
#include "cdng_gyro.h"
#include "ap_common_util.h"

#include <stddef.h>
#include <stdint.h>

/* Disassembly-verified A7M4 appFw.so PLT / runtime bindings */
extern uintptr_t previous_cp_movie_format(uintptr_t destination, const void *input, uintptr_t input_bytes,
                                          uintptr_t command, void *output, uintptr_t output_bytes);
extern int32_t fsys_get_drive_letter_plt(const char *dev_path);                                  /* 0x01715450 */
extern int32_t fsys_open_plt(const char *path, void **out_handle, uint32_t mode);                /* 0x01716260 */
extern int32_t fsys_write_plt(void *handle, const void *buf, uint32_t len);                      /* 0x01715930 */
extern int32_t fsys_seek_plt(void *handle, int64_t offset, int32_t whence, uint64_t *out_pos);   /* 0x017162d0 */
extern int32_t fsys_close_plt(void *handle);                                                     /* 0x01717a60 */
extern int32_t fsys_remove_plt(const char *path);                                                /* 0x01715810 */
extern int32_t fsys_mkdir_plt(const char *path);                                                 /* 0x01715ed0 */
extern void   *dlopen_plt(const char *filename, int flags);                                      /* 0x01716310 */
extern void   *dlsym_plt(void *handle, const char *symbol);                                      /* 0x017166a0 */
extern int     dlclose_plt(void *handle);                                                        /* 0x01717730 */

/* OSAL UIPC PLT bindings (AP DMM 0x0061003c) */
extern int32_t osal_dynamic_id(uint32_t cmd, uint32_t pool_id, void *out_qid);                   /* 0x017164f0 */
extern int32_t osal_valloc_msg_wait(uint32_t qid, void **msg, uint32_t sz, uint32_t wait);       /* 0x01718130 */
extern int32_t osal_set_msg_src(void *msg, uint32_t src_qid);                                    /* 0x017153f0 */
extern int32_t osal_snd_msg(uint32_t qid, void *msg);                                            /* 0x017169c0 */
extern int32_t osal_rcv_msg_tmo(uint32_t qid, void **out_msg, uint32_t tmo_ms);                  /* 0x01716820 */
extern int32_t osal_free_msg(uint32_t qid, void *msg);                                           /* 0x01718450 */

/* Existing PH[26] mainline symbols & Sony model globals (hidden -> direct PC-rel ADRP, 0 GOT relocs!) */
__attribute__((visibility("hidden"))) extern const volatile uint32_t g_still_movie_switch; /* 0x8002328: 0=Still dial, 1=Movie/S&Q dial */
__attribute__((visibility("hidden"))) extern const volatile uint32_t g_direct_rec;         /* 0x7fe28d8: 0=Photo Direct REC ON, 1=OFF */
__attribute__((visibility("hidden"))) extern const volatile uint32_t g_rec_starting_10ff;  /* 0x8003408: prop 0x10ff (!=0 while stock REC start in flight) */
extern int og_movie_dial_active(void);
extern int og_live_movie_active(void);
extern int og_sq_mode_active(void);
extern uint32_t og_movie_adapter_active_mode(void);
extern int og_movie_adapter_busy(void);
extern int og_mr_transition_busy(void);
extern int og_r358_ff_active(void);
extern int og_native_menu_commit(uint32_t alias);
extern const volatile uint32_t *native_mr_slot_get(void);
extern const volatile uint32_t *native_mr_sub_get(void);
extern const volatile uint32_t *native_movie_rec_media_get(void);
extern const volatile uint32_t *native_format_get(void);
extern const volatile uint32_t *native_frame_get(void);
extern void native_s4k_frame_set(uint32_t val);
extern const volatile uint32_t *native_shd_frame_get(void);
extern void native_shd_frame_set(uint32_t val);
extern const volatile uint32_t *native_ntsc_get(void);
extern const volatile uint32_t *native_proxy_get(void);
extern const volatile uint32_t *native_apsc_get(void);
extern void stock_proxy_commit(uint32_t alias);                                     /* 0x01cd75d0 */
extern void stock_apsc_commit(uint32_t alias);                                      /* 0x01cd2fd8 */
extern void stock_shd_frame_commit(uint32_t alias);                                 /* 0x01cd7190 (shared MID 38 & 39!) */
extern void native_prop_ui_notify(uint32_t prop_id);                                /* 0x0256d4ec */
extern void native_model_enter(void *guard);                                        /* 0x02ee71e8 */
extern void native_model_leave(void *guard);                                        /* 0x02ee6ec4 */
extern const volatile uint32_t *native_silent_mode_get(void);                       /* 0x028f60a0 */
extern const volatile uint32_t *native_tc_df_get(void);                             /* 0x028f6500: PRM 0x620 TC DF (0=DF, !=0=NDF) */
extern const volatile uint32_t *native_audio_signals_get(void);                     /* 0x028faf5c */
extern const volatile uint32_t *native_audio_signals_vol_get(void);                 /* 0x028fafac */
extern int  native_feature_is_supported(uint32_t feat_id);                          /* 0x02ee59b8 */
extern void native_sysnd_play_beep(const void *req12, uint32_t *res_out);           /* 0x0359b41c */
extern void stock_movie_rec_time_resume(void *x0, void *x1, void *x2, const void *x3); /* event_bridge.S -> 0x0241ccb0 */

/* Camera RTC (0x03797330 — MUST call STRICTLY OUTSIDE native_model_enter/leave!) & EXIF getters */
typedef struct {
    uint16_t year;
    uint8_t  month;
    uint8_t  day;
    uint8_t  hour;
    uint8_t  minute;
    uint8_t  second;
    uint8_t  pad7;
    uint16_t raw_sub;
    uint16_t pad10;
    int32_t  status;
} cdng_rtc_dt_t;

typedef struct {
    int16_t tz_min;
    int16_t dst_min;
} cdng_rtc_tz_t;

typedef struct {
    uint32_t num;
    uint32_t den;
} cdng_shutter_speed_t;

extern int32_t native_rtc_get_datetime(cdng_rtc_dt_t *dt, cdng_rtc_tz_t *tz);       /* 0x03797330 */
extern const volatile uint32_t *native_serial_number_get(void);                     /* 0x0290a650 */
extern uint32_t                 native_lens_info_q5_get(void);                      /* 0x027e1e7c (scalar!) */
extern const volatile char     *native_cur_lens_name_get(void);                     /* 0x02928ce4 */
extern const volatile char     *native_pro_lens_name_get(void);                     /* 0x029256b4 */
extern const volatile char     *native_pro_lens_maker_get(void);                    /* 0x0292568c */
extern const volatile char     *native_cur_lens_serial_get(void);                   /* 0x02925114 */
extern const volatile char     *native_pro_lens_serial_get(void);                   /* 0x029256dc */
extern const volatile uint32_t *native_zoom_fl_num_get(void);                       /* 0x0292522c */
extern const volatile uint32_t *native_zoom_fl_den_get(void);                       /* 0x02925204 */
extern const volatile uint32_t *native_zoom_fl_cur_get(void);                       /* 0x0290fe40 */
extern const volatile uint32_t *native_zoom_fl_35mm_get(void);                      /* 0x0290fe68 */
extern const volatile uint32_t *native_zoom_fl_min_get(void);                       /* 0x0290fe90 */
extern const volatile uint32_t *native_zoom_fl_max_get(void);                       /* 0x0290feb8 */
extern const volatile uint16_t *native_pro_fl_wide_get(void);                       /* 0x02925754 */
extern const volatile uint16_t *native_pro_fl_tele_get(void);                       /* 0x0292572c */
extern const volatile uint16_t *native_interch_fl_get(void);                        /* 0x02925844 */
extern const volatile uint8_t  *native_interch_fl_en_get(void);                     /* 0x0292586c */
extern const volatile uint16_t *native_fno_min_get(void);                           /* 0x028f21ac */
extern const volatile uint16_t *native_fno_get(void);                               /* 0x028f2184 */
extern const volatile cdng_shutter_speed_t *native_shutter_speed_get(void);         /* 0x028f1508 */
extern const volatile uint32_t *native_act_iso_get(void);                           /* 0x0290e9cc */
extern const volatile uint32_t *native_set_iso_get(void);                           /* 0x028f6f00 */
extern const volatile uint32_t *native_exp_comp_get(void);                          /* 0x028f7158 */
extern const volatile uint32_t *native_exposure_mode(void);                         /* 0x02909cc8 */
extern const volatile uint32_t *native_metering_get(void);                          /* 0x028f72c0 */
extern const volatile uint32_t *native_wb_mode_get(void);                           /* 0x028f7590 */
extern const volatile uint32_t *native_act_wb_k_get(void);                          /* 0x028f31c4 */

typedef uint64_t (*cdng_dmm_alloc_fn)(uint32_t size, uint32_t *handle_out);
typedef void     (*cdng_dmm_free_fn)(uint32_t handle);
typedef int      (*cdng_pthread_create_fn)(unsigned long *tid, const void *attr,
                                           void *(*start)(void *), void *arg);
typedef int      (*cdng_pthread_join_fn)(unsigned long tid, void **retval);
typedef int32_t  (*cdng_fsys_drv_op_fn)(uint8_t drive_letter);
typedef int32_t  (*cdng_fsys_ftruncate_fn)(void *handle, uint64_t new_size);

/* Disassembly-verified libInfraFsys.so Fsys_GetFreeSpace (0x3891c -> 0x30560) 52 B info struct */
typedef struct {
    uint32_t total_cluster;
    uint32_t free_cluster;
    uint32_t free_block_cluster;
    uint32_t free_au_cluster;
    uint32_t free_cluster_cur_au;
    uint32_t state_free_cur_au;
    uint32_t bytes_per_sector;
    uint32_t sectors_per_cluster;
    uint32_t pad[8]; /* >= 0x34 (52 B) exact memcpy size at 0x305c0 */
} cdng_fsys_free_info_t;

typedef int32_t  (*cdng_fsys_get_free_fn)(uint8_t drive_letter, cdng_fsys_free_info_t *out_info);

/* v6.63 libInfraMediaCommon.so .text.upin_abi @ VA 0x80200 (0 .dynsym mutation, ELF e_phoff==0x70000 guard) */
typedef int32_t  (*cdng_upin_pin_ctl_fn)(uint32_t rm_idx, const void *base, size_t size);
typedef int32_t  (*cdng_upin_buf_fn)(uint32_t rm_idx, const void *ptr, size_t len);
typedef uint32_t (*cdng_upin_magic_fn)(void);

/* Linux AArch64 native AIO ABI structs (kernel 4.9) */
typedef struct {
    uint64_t aio_data;
    uint32_t aio_key;
    uint32_t aio_rw_flags;
    uint16_t aio_lio_opcode;
    int16_t  aio_reqprio;
    uint32_t aio_fildes;
    uint64_t aio_buf;
    uint64_t aio_nbytes;
    int64_t  aio_offset;
    uint64_t aio_reserved2;
    uint32_t aio_flags;
    uint32_t aio_resfd;
} cdng_iocb_t;

typedef struct {
    uint64_t data;
    uint64_t obj;
    int64_t  res;
    int64_t  res2;
} cdng_io_event_t;

typedef struct {
    uint64_t iov_base;
    uint64_t iov_len;
} cdng_iovec_t;

_Static_assert(sizeof(cdng_iocb_t) == 64u, "cdng_iocb_t must be 64 bytes");
_Static_assert(sizeof(cdng_io_event_t) == 32u, "cdng_io_event_t must be 32 bytes");
_Static_assert(sizeof(cdng_iovec_t) == 16u, "cdng_iovec_t must be 16 bytes");

typedef struct {
    int32_t sched_priority;
} cdng_sched_param_t;

typedef struct {
    int64_t tv_sec;
    int64_t tv_nsec;
} cdng_timespec_t;

/* Exact A7M4 IPC & Linux AArch64 syscall constants */
#define CDNG_CP_IPC_DEST          0x90030001u
#define CDNG_CP_IPC_CMD           0x4000u
#define CDNG_LTC_IPC_TAG          0xE9u
#define CDNG_LTC_IPC_VER          1u
#define CDNG_LTC_OP_GET_TC_REQ    1u
#define CDNG_LTC_OP_GET_TC_REP    2u
#define CDNG_LTC_IPC_MAGIC        0x5443544Cu /* "LTCT" little-endian */
#define CDNG_LTC_REQ_LEN          16u
#define CDNG_LTC_REP_LEN          32u
#define CDNG_TC_MAX_DELTA_US      2000000ULL

/* Live camera SMPTE timecode snapshot returned by CP 0xE9 "LTCT" GET_TC IPC */
typedef struct {
    uint8_t  valid;      /* 1 = valid live TC from CP */
    uint8_t  hh;         /* 0..23 */
    uint8_t  mm;         /* 0..59 */
    uint8_t  ss;         /* 0..59 */
    uint8_t  ff;         /* 0..29 (half-rate pair for 50p/60p) */
    uint8_t  half_step;  /* 0..1 (field-phase for 50p/60p) */
    uint8_t  s_tc_mode;  /* 1=RecRun, 2=FreeRun, 3=DF-forced */
    uint8_t  sq_flag;
    uint8_t  fps_idx;    /* 0=60p, 1=50p, 2=30p, 3=25p, 4=24p */
    uint8_t  prm_df_raw; /* PRM 0x620 (0x028f6500): 0=DF, !=0=NDF */
    uint8_t  pad[2];
    uint64_t sample_us;  /* cdng_monotonic_us() midpoint of GET_TC IPC */
} cdng_cp_tc_t;
#define CDNG_DMM_UIPC_QID         0x0061003Cu
#define CDNG_DMM_CMD_ALLOC_UNIT   0x0020u
#define CDNG_DMM_CMD_FREE_UNIT    0x0023u
#define CDNG_OSAL_DYN_ALLOC_CMD   0x2Au
#define CDNG_OSAL_DYN_MSGQ_POOL   0x2D9u
/* Disassembly-verified UPM Auto Power Save OSAL UIPC protocols (upm.ko 0x0070/0x2180/0x11768 & appFw.so):
 *   1) UPM_TSK_MSS async proxy QID 0x80920865 -> sync QID 0x80924220: owns Auto Power Off (OFF_BY_APO1 0x092/0x10008).
 *   2) k_psave_api QID 0x80920572: owns Display Dim/Off & Imager sleep (psave_id 0=IMAGER, 1=DISPLAY, 3=APS, 4=APS_ILC). */
#define CDNG_UPM_MSS_PROXY_QID    0x80920865u
#define CDNG_UPM_MSS_CMD_START    0x00920202u /* mss_start (k_mss_del_stopper; reloads full APO1 countdown when empty!) */
#define CDNG_UPM_MSS_CMD_STOP     0x00920203u /* mss_stop  (k_mss_stop_timer_nr + k_mss_add_stopper) */
#define CDNG_UPM_PSAVE_QID        0x80920572u
#define CDNG_UPM_PSAVE_CMD_NG     0x00920114u /* power_save_ng (ps_add) */
#define CDNG_UPM_PSAVE_CMD_OK     0x00920117u /* power_save_ok (ps_del; upm.ko:0x100ec reloads full countdown on 1->2!) */
#define CDNG_UPM_PSAVE_CLIENT_ID  0x802A0CD9u /* dedicated client_id (0 collision with stock callers) */
#define CDNG_RTLD_LAZY            1

#define CDNG_AT_FDCWD             (-100L)
#define CDNG_O_RDONLY             0
#define CDNG_O_WRONLY             1
#define CDNG_O_RDWR               2
#define CDNG_O_CREAT              0100
#define CDNG_O_TRUNC              01000
#define CDNG_O_DIRECTORY          040000    /* AArch64 Linux asm-generic O_DIRECTORY (0x4000) */
#define CDNG_O_DIRECT             0200000   /* AArch64 Linux O_DIRECT (0x10000) */
#define CDNG_O_CLOEXEC            02000000
#define CDNG_O_SYNC               04010000
#define CDNG_PROT_RW              3L
#define CDNG_MAP_SHARED           1L
#define CDNG_MAP_PRIVATE          2L
#define CDNG_MAP_ANONYMOUS        0x20L
#define CDNG_MAP_POPULATE         0x8000L

#define CDNG_NR_IO_SETUP          0L
#define CDNG_NR_IO_DESTROY        1L
#define CDNG_NR_IO_SUBMIT         2L
#define CDNG_NR_IO_GETEVENTS      4L
#define CDNG_NR_IOCTL             29L
#define CDNG_NR_UNLINKAT          35L
#define CDNG_NR_RENAMEAT          38L
#define CDNG_NR_OPENAT            56L
#define CDNG_NR_CLOSE             57L
#define CDNG_NR_GETDENTS64        61L
#define CDNG_NR_READ              63L
#define CDNG_NR_WRITE             64L
#define CDNG_NR_PREAD64           67L
#define CDNG_NR_PWRITE64          68L
#define CDNG_NR_FSYNC             82L
#define CDNG_NR_FUTEX             98L
#define CDNG_NR_NANOSLEEP         101L
#define CDNG_NR_CLOCK_GETTIME     113L
#define CDNG_NR_SCHED_SETSCHED    119L
#define CDNG_NR_SCHED_GETSCHED    120L
#define CDNG_NR_SCHED_GETPARAM    121L
#define CDNG_NR_SCHED_SETAFFINITY 122L
#define CDNG_NR_SCHED_GETAFFINITY 123L
#define CDNG_NR_MUNMAP            215L
#define CDNG_NR_MMAP              222L

#define CDNG_BLKSSZGET            0x1268UL
#define CDNG_BLKGETSIZE64         0x80081272UL
#define CDNG_IOCB_CMD_PWRITE      1u
#define CDNG_IOCB_CMD_PWRITEV     8u

#define CDNG_SCHED_RR             2L
#define CDNG_FUTEX_WAIT_PRIVATE   128L
#define CDNG_FUTEX_WAKE_PRIVATE   129L
#define CDNG_CLOCK_MONOTONIC      1L

/* Linux errno values recorded into cdng_ap_state_t.last_errno (negative) */
#define CDNG_ENOENT               (-2)
#define CDNG_EINTR                (-4)
#define CDNG_EIO                  (-5)
#define CDNG_EAGAIN               (-11)
#define CDNG_ENOMEM               (-12)
#define CDNG_ENODEV               (-19)
#define CDNG_EINVAL               (-22)
#define CDNG_ENOSPC               (-28)
#define CDNG_EPROTO               (-71)
#define CDNG_ETIMEDOUT            (-110)

/* 4-Row Independent RAW Menu & Carrier Aliases (verified against A7M4 6.02 MenuDB;
 * v6.56 real-hardware bisect fix: use clean in_MenuDB_ctor=False slots MID 32 & MID 30!) */
#define CDNG_MENU_ALIAS_OFF       0x241u /* MID 154 opt[0] raw=0 (关) */
#define CDNG_MENU_ALIAS_ON        0x242u /* MID 154 opt[1] raw=1 (开) */
#define CDNG_RES_ALIAS_23K        0x07au /* MID 32  opt[0] raw=0 (2.3K 16:9) */
#define CDNG_RES_ALIAS_35K_OG     0x07bu /* MID 32  opt[1] raw=1 (3.5K OG 3:2) */
#define CDNG_RES_ALIAS_S35_46K    0x07cu /* MID 32  opt[2] raw=2 (S35 4.6K 16:9, RDC6 ONLY) */
#define CDNG_RES_ALIAS_58K_12X    0x07du /* MID 32  opt[3] raw=3 (5.8K 1.2x, PAL 50p RDC6 ONLY) */
#define CDNG_RES_ALIAS_7K_FF      5652u  /* MID 32  opt[4] raw=4 (7K FF 16:9, 24/25/30p RDC6 ONLY) */
#define CDNG_RES_ALIAS_7K_OG      5653u  /* MID 32  opt[5] raw=5 (7K 3:2 OG, 24/25p RDC6 ONLY) */
#define CDNG_FPS_ALIAS_24P        0x071u /* MID 30  opt[0] raw=1 (24p, vis 0x2e2 NTSC) */
#define CDNG_FPS_ALIAS_25P        0x072u /* MID 30  opt[1] raw=2 (25p, vis 0x2de PAL) */
#define CDNG_FPS_ALIAS_30P        0x073u /* MID 30  opt[2] raw=3 (30p, vis 0x2e2 NTSC) */
#define CDNG_FPS_ALIAS_50P        0x074u /* MID 30  opt[3] raw=4 (50p, vis 0x2de PAL) */
#define CDNG_FPS_ALIAS_60P        0x075u /* MID 30  opt[4] raw=5 (60p, vis 0x2e2 NTSC) */
#define CDNG_COMP_ALIAS_NONE      0x127u /* MID 72  opt[0] raw=0 (无压缩 DNG) */
/* MID 72 opt[1] (alias 0x128, raw=1 HW LLC) removed in v6.64; hidden via stock col19=0 */
#define CDNG_COMP_ALIAS_RDC6      0x129u /* MID 72  opt[2] raw=2 (RDC6压缩 SRAW) */

#define CDNG_ALIAS_PROXY_OFF      0x26fu
#define CDNG_ALIAS_APSC_ON        0x279u /* MID 175 opt[0] raw=0 (APS-C ON) */
#define CDNG_ALIAS_APSC_OFF       0x27bu /* MID 175 opt[2] raw=2 (APS-C OFF) */
#define CDNG_ALIAS_S4K_60P        0x09eu /* MID 38  opt[0] raw=0 (59.94p NTSC) */
#define CDNG_ALIAS_S4K_50P        0x09fu /* MID 38  opt[1] raw=1 (50.00p PAL) */
#define CDNG_ALIAS_S4K_30P        0x0a0u /* MID 38  opt[2] raw=2 (29.97p NTSC) */
#define CDNG_ALIAS_S4K_25P        0x0a1u /* MID 38  opt[3] raw=3 (25.00p PAL) */
#define CDNG_ALIAS_S4K_24P        0x0a2u /* MID 38  opt[4] raw=4 (23.976p NTSC) */
#define CDNG_ALIAS_SHD_60P        0x0aau /* MID 39  opt[0] raw=0 (59.94p NTSC) */
#define CDNG_ALIAS_SHD_50P        0x0abu /* MID 39  opt[1] raw=1 (50.00p PAL) */
#define CDNG_ALIAS_SHD_30P        0x0acu /* MID 39  opt[2] raw=2 (29.97p NTSC) */
#define CDNG_ALIAS_SHD_25P        0x0adu /* MID 39  opt[3] raw=3 (25.00p PAL) */
#define CDNG_ALIAS_SHD_24P        0x0aeu /* MID 39  opt[4] raw=4 (23.976p NTSC) */
#define CDNG_RAW_XAVC_S_4K        7u
#define CDNG_RAW_XAVC_S_HD        8u
#define CDNG_ALIAS_XAVC_S_4K      137u
#define CDNG_ALIAS_XAVC_S_HD      138u
#define CDNG_ALIAS_4K_32          5641u  /* OG_NATIVE_ALIAS_4K (7K 3:2 OG 24/25p) */
#define CDNG_OG_MODE_4K_32        1u     /* OG_4K_32 */
#define CDNG_ALIAS_35K_S_OG       5644u  /* OG_NATIVE_ALIAS_35K_S_OG (0x5002 3504x2336) */
#define CDNG_OG_MODE_35K_S_OG     4u     /* OG_35K_S_OG */
#define CDNG_ALIAS_58K_HS_4K      5650u  /* OG_NATIVE_ALIAS_58K_4K (0x0882 5.8K PAL 50p) */
#define CDNG_OG_MODE_58K_HS_4K    7u     /* OG_58K_HS_4K */

/* Safety guard bounds for in-process CinemaDNG/.SRAW capture & async PrFILE2 writer threads */
#define CDNG_REC_DEBOUNCE_MS         300u
#define CDNG_REC_POLL_FINE_NS        200000L    /* 0.2 ms fine CP ring poll inside final 1.5 ms pre-VSYNC */
#define CDNG_REC_POLL_IDLE_NS        2000000L   /* 2.0 ms idle CP ring poll (>= 20 ms without frame) */
#define CDNG_WRITER_FUTEX_TMO_NS     5000000L   /* 5.0 ms max futex wait (wakes instantly on head/eos) */
#define CDNG_REC_ERR_BACKOFF_NS      5000000L   /* 5 ms backoff on transient error */
#define CDNG_REC_RING_TIMEOUT_MS     3000u      /* 3.0 s max wait for committed CP RAW frame */
#define CDNG_REC_MAX_CONSEC_ERR      8u         /* halt cleanly after 8 consecutive errors */
#define CDNG_REC_STOP_WAIT_MS        500u       /* bounded teardown wait on mode exit / RPC stop */
#define CDNG_REC_POWEROFF_WAIT_MS    4500u      /* H6 fix: bounded teardown wait on power-off suspend (covers Route B AIO + flush before USB_SSD_CMD_SUSPEND) */
#define CDNG_REC_WARMUP_MS           500u       /* tolerate stale-enc in-flight frames right after arm */
#define CDNG_CARRIER_MAX_STEPS       16u        /* bounded carrier-enforce retries */

/* Sony Movie Live View UI notification property IDs */
#define CDNG_PROP_MOVIE_FILE_FORMAT  0x052cu
#define CDNG_PROP_EXT_REC_EMPHASIS   0x14dcu
#define CDNG_PROP_MOVIE_REC_TIME     0x1104u
#define CDNG_PROP_MOVIE_REC_TIME_HMS 0x363bu

#define CDNG_BEEP_ID_REC_START       5u
#define CDNG_BEEP_ID_REC_STOP        6u
#define CDNG_FEAT_AUDIO_SIG_VOL      0x445u
#define CDNG_MAX_ELAPSED_SEC         359999u

typedef struct {
    uint32_t kind;
    uint32_t loop;
    uint8_t  flag8;
    uint8_t  sync;
    uint8_t  pad[2];
} cdng_sysnd_req_t;

#define CDNG_USB_SSD_STATE_MAGIC     0x54535355u /* "USST" */
#define CDNG_USB_SSD_STATE_VER       1u
#define CDNG_USB_SSD_STATE_EJECTING  4u
#define CDNG_USB_SSD_STATE_EJECTED   5u
#define CDNG_USB_SSD_STATE_ERROR     6u
#define CDNG_USB_SSD_FLAG_HW_DISCONN 0x01u

/* Hardware TDL[2] 17,408 B SRAM ceiling limits RAW16 (Uncomp) resolutions to 0..1
 * (2.3K 2368 px & 3.5K OG 3520 px). RDC6 (PASSIVE_TAP) unlocks all 6 resolutions (0..5)! */
#define CDNG_RES_SAFE_MAX            CDNG_RES_35K_OG

/* AP DMM layout inside 0x81123 (96 MiB -> mapped 95 MiB!), 0x0684 (40 MiB, 36 MiB+64K), or 0x0192 (20 MiB, 18 MiB) */
#define CDNG_AP_DMA_MAP_96M          (95u * 1024u * 1024u)                  /* 95 MiB <= 96 MiB (0x49f300000) */
#define CDNG_AP_DMA_MAP_40M          (36u * 1024u * 1024u + 65536u)         /* 36 MiB + 64 KiB <= 40 MiB */
#define CDNG_AP_DMA_MAP_20M          (18u * 1024u * 1024u)                  /* 18 MiB <= 20 MiB */
#define CDNG_DMA_CTRL_BYTES          65536u                                 /* 64 KiB disjoint CP ring + Gyro scratch */

/* .SRAW v3 container geometry & anonymous mmap staging constants */
#define CDNG_SRAW_HDR_BYTES          4096u
#define CDNG_SRAW_FRM3_BYTES         64u
#define CDNG_SRAW_INDX_HDR_BYTES     32u
#define CDNG_SRAW_INDX_ENT_BYTES     16u
#define CDNG_SRAW_GYRO_HEADROOM      16384u                 /* 32 x 508 B = 16,256 B (640 ms @ 20 ms/slot, 0 inline drop!) */
#define CDNG_SRAW_PAGE_ALIGN_PAD     4096u                  /* 1-page wring phase pad -> 4 KiB-aligned Route B O_DIRECT AIO! */
#define CDNG_SRAW_STAGE_DEFAULT      (8u * 1024u * 1024u)   /* v6.60/v6.62: 2 x 8 MiB async ping-pong strictly for PrFILE2 fallback */
#define CDNG_SRAW_STAGE_FLUSH_MIN    (4u * 1024u * 1024u)   /* 1 x 4 MiB tight-RAM PrFILE2 sync fallback */
#define CDNG_SRAW_MAX_IDX_ENTRIES    65536u                 /* 65536 * 16 B = 1 MiB index array */
#define CDNG_SRAW_IDX_BYTES          (CDNG_SRAW_MAX_IDX_ENTRIES * CDNG_SRAW_INDX_ENT_BYTES)
#define CDNG_SRAW_ROLL_LIMIT_DEFAULT 0xED800000ULL          /* 3,800 MiB (3.71 GiB < 4 GiB FAT32 / PrFILE2 safe!) */
#define CDNG_SRAW_ROLL_LIMIT_EXFAT   0x1000000000ULL        /* 64 GiB Route B exFAT roll limit (0 hiccups @ 825 MB/s) */
#define CDNG_SRAW_SCALE_GYRO_F32     0x42830000u            /* IEEE-754 f32 65.5f (0 FP insns!) */
#define CDNG_SRAW_SCALE_ACCEL_F32    0x46000000u            /* IEEE-754 f32 8192.0f (0 FP insns!) */
#define CDNG_SRAW_DLY_GYRO_US        1056
#define CDNG_SRAW_ACRP_MAGIC         0x50524341u            /* "ACRP" @ hdr+416 optical-black active_x/y ext */

/* Route B Direct /dev/sda O_DIRECT Linux AIO constants (v6.62 / v6.65 QD=28) */
#define CDNG_RB_EXTENT_MAX           512u
#define CDNG_RB_AIO_QD               28u                    /* v6.65: match 30-stream UASP & UPIN QD=28 */
#define CDNG_RB_AIO_SUBWAVE          4u                     /* Smooth 4 MiB sub-wave refill (0 UASP bubbles!) */
#define CDNG_RB_AIO_CHUNK            (1024u * 1024u)        /* 1 MiB UASP-optimal chunk (1:1 max_sectors_kb=1024) */
#define CDNG_RB_SEAM_SLOTS           32u                    /* 32 x 4 KiB = 128 KiB pre-faulted seam ring */
#define CDNG_RB_FAT_WIN_BYTES        65536u                 /* 64 KiB O_DIRECT VBR/Dir/FAT scratch window */
#define CDNG_RB_BM_WIN_BYTES         4096u                  /* 4 KiB dedicated 0x81 Allocation Bitmap window */
#define CDNG_RB_CTX_BYTES            20480u                 /* 20 KiB mmap slot for cdng_route_b_ctx_t (QD=28, 0 .bss!) */
#define CDNG_RB_IDX_PREFIX_BYTES     8192u                  /* 8 KiB prefix before A7M4INDX entries for 4K aligned footer */
#define CDNG_RB_IDX_TAIL_BYTES       (CDNG_SRAW_GYRO_HEADROOM + 4096u)
#define CDNG_RB_FREE_RESERVE_BYTES   (64ULL * 1024ULL * 1024ULL)
#define CDNG_RB_MIN_PREALLOC_BYTES   (64ULL * 1024ULL * 1024ULL)
#define CDNG_RB_PREALLOC_STEP_4G     (4ULL * 1024ULL * 1024ULL * 1024ULL)
#define CDNG_RB_PREALLOC_STEP_8G     (8ULL * 1024ULL * 1024ULL * 1024ULL)
#define CDNG_RB_REAP_TMO_NS          50000000L              /* 50 ms bounded SYS_io_getevents timeout (NEVER NULL!) */
#define CDNG_RB_UNPLUG_REAP_MAX_MS   1500u                  /* <= 1.5 s hot-unplug drain (< 4 s daemon quiesce) */
#define CDNG_RB_WAV_DEFER_US         15000000ULL            /* v6.66: ~2.88 MiB in 4 MiB audio ring (~15 s @ 192 KB/s, staggered off 16 s .gcsv!) */
#define CDNG_RB_WAV_DEFER_PKTS       500u                   /* ~3.0 MiB packet cap if mock clock runs fast */
#define CDNG_RB_GCSV_DEFER_SAMPLES   32000u                 /* v6.66: ~500 KiB typ / <= 992 KiB worst-case (~16.0 s @ 2000 Hz) in 1 MiB gyro ring */

/* Disassembly-verified CP Movie RAW DMM physical ring depth (cpapp-b.bin @ 0x0042C74C: sb = 2
 * across ALL Movie PASSIVE_TAP RDC6 & ARM_RAW15 FORCE_SB2 Uncomp modes) */
#define CDNG_CP_DMM_RING_SLOTS       2u

/* Job kinds & work-stealing tile sizes for CPU0..2 cdng_pack_helper_thread workers */
#define CDNG_JOB_MEMCPY_NT           1u
#define CDNG_PACK_TILE_SY            16u                /* v6.65: 16 super-rows (~220 KiB L2-resident, 73 tiles @ 3.5K OG, 4x lower tail/IRQ jitter!) */
#define CDNG_MEMCPY_TILE_BYTES       (256u * 1024u)     /* v6.65: 256 KiB 64B-aligned tile (132 tiles @ 7K OG, 73 @ 5.8K, automatic CPU2 IRQ load-shedding!) */
#define CDNG_GYRO_DRAIN_MIN_US       15000ULL           /* >= 15 ms gyro poll rate-limit (200 ms CP Mlog ring!) */

/* High-rate Uncompressed DNG 2 MiB RU padding (3.5K OG Uncomp >= 8 MiB -> 12 MiB) */
#define CDNG_DNG_RU_ALIGN_BYTES      (2u * 1024u * 1024u)   /* 0x200000: PrFILE2 2 MiB RU boundary */
#define CDNG_DNG_RU_PAD_THRESH       (8u * 1024u * 1024u)   /* Apply 2 MiB RU pad to >= 8 MiB Uncomp DNG */

/* v6.63 Pinned-wring cross-file async DNG ABI in patched libInfraMediaCommon.so (VA 0x80200) */
#define CDNG_UPIN_RM_OPEN_VA         0x3ba78u
#define CDNG_UPIN_E_PHOFF            0x70000ULL
#define CDNG_UPIN_E_PHNUM_MIN        8u
#define CDNG_UPIN_ABI_VA             0x80200u
#define CDNG_UPIN_MAGIC              0x4e495055u            /* "UPIN" */
#define CDNG_UPIN_INSN_MOVZ          0x528a0aa0u            /* movz w0, #0x5055 */
#define CDNG_UPIN_INSN_MOVK          0x72a9c920u            /* movk w0, #0x4e49, lsl #16 */
#define CDNG_UPIN_INSN_RET           0xd65f03c0u            /* ret */

#define CDNG_SCRATCH_BYTES           16384u     /* 16 KiB L1 scratch for scalar CAPTURE_ONE */
#define CDNG_WRING_MAX_SLOTS         28u
#define CDNG_MEM_RESERVE_BYTES         ((60u + 4u) * 1024u * 1024u)         /* 60 MiB appFw/bcmdhd GFP_ATOMIC + 4 MiB audio */
#define CDNG_MEM_RESERVE_ROUTE_B_BYTES ((40u + 4u) * 1024u * 1024u)         /* v6.65: Route B O_DIRECT (0 page-cache dirtying -> unlocks 3x 7K OG / 5x 5.8K slots!) */
#define CDNG_MEM_RESERVE_USB_DNG_BYTES ((44u + 4u) * 1024u * 1024u)         /* v6.65: USB-SSD UPIN O_DIRECT DNG (unlocks 7-8x 3.5K OG 50p slots!) */
#define CDNG_MEM_FALLBACK_BYTES        (120u * 1024u * 1024u)
/* v6.54 Fix #5: Raise start beep preroll 260 ms -> 360 ms for zero tail bleed (0 ms in Silent Mode!) */
#define CDNG_BEEP_PREROLL_US         360000u
/* Up to 3 NEON pack/copy helper pthreads (CPU0..2, NEVER CPU3!) enabling true DMA || 3-Core NEON! */
#define CDNG_PACK_MAX_HELPERS        3u

#ifdef AP_MAINLINE_SHARED_UTIL
#define CDNG_UTIL_DEF __attribute__((visibility("hidden")))
#define CDNG_SYS_DEF  __attribute__((visibility("hidden")))
#else
#define CDNG_UTIL_DEF static
#define CDNG_SYS_DEF  static inline
#endif

CDNG_SYS_DEF long cdng_sys2(long nr, long a0, long a1) {
    register long x0 __asm__("x0") = a0;
    register long x1 __asm__("x1") = a1;
    register long x8 __asm__("x8") = nr;
    __asm__ volatile ("svc #0" : "+r"(x0) : "r"(x1), "r"(x8) : "memory");
    return x0;
}

CDNG_SYS_DEF long cdng_sys3(long nr, long a0, long a1, long a2) {
    register long x0 __asm__("x0") = a0;
    register long x1 __asm__("x1") = a1;
    register long x2 __asm__("x2") = a2;
    register long x8 __asm__("x8") = nr;
    __asm__ volatile ("svc #0" : "+r"(x0) : "r"(x1), "r"(x2), "r"(x8) : "memory");
    return x0;
}

CDNG_SYS_DEF long cdng_sys4(long nr, long a0, long a1, long a2, long a3) {
    register long x0 __asm__("x0") = a0;
    register long x1 __asm__("x1") = a1;
    register long x2 __asm__("x2") = a2;
    register long x3 __asm__("x3") = a3;
    register long x8 __asm__("x8") = nr;
    __asm__ volatile ("svc #0" : "+r"(x0) : "r"(x1), "r"(x2), "r"(x3), "r"(x8) : "memory");
    return x0;
}

static inline long cdng_sys5(long nr, long a0, long a1, long a2, long a3, long a4) {
    register long x0 __asm__("x0") = a0;
    register long x1 __asm__("x1") = a1;
    register long x2 __asm__("x2") = a2;
    register long x3 __asm__("x3") = a3;
    register long x4 __asm__("x4") = a4;
    register long x8 __asm__("x8") = nr;
    __asm__ volatile ("svc #0" : "+r"(x0) : "r"(x1), "r"(x2), "r"(x3), "r"(x4), "r"(x8) : "memory");
    return x0;
}

CDNG_SYS_DEF long cdng_sys6(long nr, long a0, long a1, long a2, long a3, long a4, long a5) {
    register long x0 __asm__("x0") = a0;
    register long x1 __asm__("x1") = a1;
    register long x2 __asm__("x2") = a2;
    register long x3 __asm__("x3") = a3;
    register long x4 __asm__("x4") = a4;
    register long x5 __asm__("x5") = a5;
    register long x8 __asm__("x8") = nr;
    __asm__ volatile ("svc #0" : "+r"(x0) : "r"(x1), "r"(x2), "r"(x3), "r"(x4), "r"(x5), "r"(x8) : "memory");
    return x0;
}

__attribute__((noinline))
CDNG_UTIL_DEF void cdng_wr64(uint8_t *p, uint64_t v) {
    cdng_wr32(p, (uint32_t)(v & 0xFFFFFFFFu));
    cdng_wr32(p + 4u, (uint32_t)(v >> 32));
}

static uint64_t cdng_fnv1a64_update(uint64_t h, const uint8_t *data, size_t len) {
    for (size_t i = 0u; i < len; i++) {
        h ^= (uint64_t)data[i];
        h *= 0x100000001B3ULL;
    }
    return h;
}

static uint64_t cdng_fnv1a64(const uint8_t *data, size_t len) {
    return cdng_fnv1a64_update(0xCBF29CE484222325ULL, data, len);
}

__attribute__((noinline))
CDNG_UTIL_DEF uint64_t cdng_rd64(const uint8_t *p) {
    return (uint64_t)cdng_rd32(p) | ((uint64_t)cdng_rd32(p + 4u) << 32);
}

#ifndef AP_MAINLINE_SHARED_UTIL
/* Standalone fallback: in unified mainline AP build, cdng_fast_bzero aliases 64-bit cdng_bzero. */
static void cdng_fast_bzero(void *dst, size_t n) {
    cdng_bzero(dst, n);
}
#endif

/* Fast unaligned-safe 64-bit GPR bulk copy (strict-align safe, ZERO 1B bulk fallback, ZERO memcpy!) */
CDNG_UTIL_DEF void cdng_fast_copy(void *dst_v, const void *src_v, size_t n) {
    if (!dst_v || !src_v || n == 0u || dst_v == src_v) return;
    uint8_t *dst = (uint8_t *)dst_v;
    const uint8_t *src = (const uint8_t *)src_v;
    if (n >= 16u) {
        while (((uintptr_t)dst & 7u) != 0u) {
            *dst++ = *src++;
            n--;
        }
        size_t n64 = n >> 3;
        uint64_t *d64 = (uint64_t *)(void *)dst;
        uintptr_t rem_s = (uintptr_t)src & 7u;
        if (rem_s == 0u) {
            const uint64_t *s64 = (const uint64_t *)(const void *)src;
            size_t k = 0u;
            for (; k + 4u <= n64; k += 4u) {
                uint64_t a0 = s64[k + 0u];
                uint64_t a1 = s64[k + 1u];
                uint64_t a2 = s64[k + 2u];
                uint64_t a3 = s64[k + 3u];
                d64[k + 0u] = a0;
                d64[k + 1u] = a1;
                d64[k + 2u] = a2;
                d64[k + 3u] = a3;
            }
            for (; k < n64; k++) d64[k] = s64[k];
        } else if (n64 > 0u) {
            const uint64_t *s64 = (const uint64_t *)(const void *)((uintptr_t)src & ~(uintptr_t)7u);
            uint32_t sh  = (uint32_t)(rem_s * 8u);
            uint32_t rsh = 64u - sh;
            uint64_t w0  = s64[0];
            for (size_t k = 0u; k < n64; k++) {
                uint64_t w1 = s64[k + 1u];
                d64[k] = (w0 >> sh) | (w1 << rsh);
                w0 = w1;
            }
        }
        size_t done = n64 << 3;
        dst += done;
        src += done;
        n   -= done;
    }
    while (n > 0u) {
        *dst++ = *src++;
        n--;
    }
}

#define cdng_crc32 ap_util_crc32

CDNG_UTIL_DEF uint64_t cdng_monotonic_us(void) {
    cdng_timespec_t ts;
    ts.tv_sec = 0;
    ts.tv_nsec = 0;
    if (cdng_sys2(CDNG_NR_CLOCK_GETTIME, CDNG_CLOCK_MONOTONIC, (long)&ts) < 0)
        return 0u;
    return (uint64_t)ts.tv_sec * 1000000u + (uint64_t)(ts.tv_nsec / 1000L);
}

static uint64_t cdng_monotonic_ms(void) {
    return cdng_monotonic_us() / 1000u;
}

static void cdng_sleep_ns(long ns) {
    cdng_timespec_t ts;
    ts.tv_sec = 0;
    ts.tv_nsec = ns;
    (void)cdng_sys2(CDNG_NR_NANOSLEEP, (long)&ts, 0L);
}

/* EL0 ARMv8 D-cache maintenance (SCTLR_EL1.UCI==1; NEVER use EL1-only DC IVAC!):
 *   - 4x-unrolled DC CIVAC (clean+invalidate): invalidate before reading PCIe eDMA buffers & on DMM release. */
static __attribute__((noinline)) void cdng_dcache_civac_range(const void *va, size_t len) {
    if (!va || len == 0u) return;
    uintptr_t p   = ((uintptr_t)va) & ~(uintptr_t)63u;
    uintptr_t end = (uintptr_t)va + len;
    while (p + 256u <= end) {
        __asm__ volatile(
            "dc civac, %0\n\t"
            "dc civac, %1\n\t"
            "dc civac, %2\n\t"
            "dc civac, %3"
            :: "r"(p), "r"(p + 64u), "r"(p + 128u), "r"(p + 192u) : "memory");
        p += 256u;
    }
    for (; p < end; p += 64u) {
        __asm__ volatile("dc civac, %0" :: "r"(p) : "memory");
    }
    __asm__ volatile("dsb sy" ::: "memory");
}

static inline void cdng_futex_wait_eq(volatile uint32_t *uaddr, uint32_t expected) {
    (void)cdng_sys4(CDNG_NR_FUTEX, (long)uaddr, CDNG_FUTEX_WAIT_PRIVATE, (long)expected, 0L);
}

static inline void cdng_futex_wait_timed(volatile uint32_t *uaddr, uint32_t expected, long tmo_ns) {
    cdng_timespec_t ts;
    ts.tv_sec  = 0;
    ts.tv_nsec = tmo_ns;
    (void)cdng_sys4(CDNG_NR_FUTEX, (long)uaddr, CDNG_FUTEX_WAIT_PRIVATE, (long)expected, (long)&ts);
}

static inline void cdng_futex_wake_one(volatile uint32_t *uaddr) {
    (void)cdng_sys4(CDNG_NR_FUTEX, (long)uaddr, CDNG_FUTEX_WAKE_PRIVATE, 1L, 0L);
}

/* Strictly pin worker threads to CPU0..2 (0x7UL); NEVER touch Sony's shielded CPU3! */
static void cdng_pin_cpu0_2(void) {
    unsigned long mask = 0x7UL;
    (void)cdng_sys3(CDNG_NR_SCHED_SETAFFINITY, 0L, (long)sizeof(mask), (long)&mask);
}

/* Pin NEON pack/copy helper[h] to dedicated CPU h (0/1/2) -> 0 migration jitter, NEVER CPU3! */
static void cdng_pin_single_cpu(uint32_t cpu_idx) {
    unsigned long mask = (cpu_idx < 3u) ? (1UL << cpu_idx) : 0x7UL;
    (void)cdng_sys3(CDNG_NR_SCHED_SETAFFINITY, 0L, (long)sizeof(mask), (long)&mask);
}

/* Pin USB-SSD writer / PrFILE2 fallback threads to CPU 0..1 (0x3UL) — strictly OFF CPU 2
 * (which owns IRQ 216 xHCI UASP interrupts + rq_affinity=1 softirqs) AND OFF Sony's CPU 3! */
static void cdng_pin_off_cpu2(void) {
    unsigned long mask = 0x3UL;
    (void)cdng_sys3(CDNG_NR_SCHED_SETAFFINITY, 0L, (long)sizeof(mask), (long)&mask);
}

static void cdng_fps_from_code(uint16_t fps_code, uint32_t *num, uint32_t *den) {
    if (fps_code == 1u)      { *num = 24000u; *den = 1000u; }
    else if (fps_code == 2u) { *num = 30000u; *den = 1001u; }
    else if (fps_code == 3u) { *num = 30000u; *den = 1000u; }
    else if (fps_code == 4u) { *num = 25000u; *den = 1000u; }
    else if (fps_code == 5u) { *num = 60000u; *den = 1001u; }
    else if (fps_code == 6u) { *num = 50000u; *den = 1000u; }
    else                     { *num = 24000u; *den = 1001u; }
}

static int cdng_is_ntsc_live(void) {
    const volatile uint32_t *ntsc_p = native_ntsc_get();
    return (!ntsc_p || *ntsc_p == 0u) ? 1 : 0;
}

/* v6.54 Bug A + v6.82 C1 fix: STRICTLY require Normal Movie LiveView (exclude Photo Direct REC
 * AND exclude S&Q/Timelapse so RAW Video never hijacks S&Q REC, menus, carrier, or Pre-RAW restore)! */
static int cdng_normal_movie_live(void) {
    if (g_still_movie_switch == 0u || g_direct_rec == 0u || og_sq_mode_active())
        return 0;
    return og_live_movie_active() ? 1 : 0;
}

static uint32_t cdng_remap_fps_for_tv(uint32_t fps_id, int is_ntsc) {
    if (is_ntsc) {
        if (fps_id == CDNG_FPS_24P || fps_id == CDNG_FPS_30P || fps_id == CDNG_FPS_60P)
            return fps_id;
        if (fps_id == CDNG_FPS_50P)
            return CDNG_FPS_60P;
        return CDNG_FPS_24P;
    }
    /* PAL */
    if (fps_id == CDNG_FPS_25P || fps_id == CDNG_FPS_50P)
        return fps_id;
    if (fps_id == CDNG_FPS_60P)
        return CDNG_FPS_50P;
    return CDNG_FPS_25P;
}

static uint16_t cdng_fps_id_to_code(uint32_t fps_id) {
    if (fps_id == CDNG_FPS_24P) return 0u; /* 23.976p */
    if (fps_id == CDNG_FPS_30P) return 2u; /* 29.970p */
    if (fps_id == CDNG_FPS_25P) return 4u; /* 25.000p */
    if (fps_id == CDNG_FPS_60P) return 5u; /* 59.940p */
    if (fps_id == CDNG_FPS_50P) return 6u; /* 50.000p */
    return 4u;
}

static void cdng_res_dimensions(uint32_t res_id, uint32_t *out_w, uint32_t *out_h) {
    if (res_id == CDNG_RES_7K_OG) {
        *out_w = CDNG_OUT_W_7K_OG;    *out_h = CDNG_OUT_H_7K_OG;
    } else if (res_id == CDNG_RES_7K_FF) {
        *out_w = CDNG_OUT_W_7K_FF;    *out_h = CDNG_OUT_H_7K_FF;
    } else if (res_id == CDNG_RES_58K_12X) {
        *out_w = CDNG_OUT_W_58K_12X;  *out_h = CDNG_OUT_H_58K_12X;
    } else if (res_id == CDNG_RES_S35_46K) {
        *out_w = CDNG_OUT_W_S35_46K;  *out_h = CDNG_OUT_H_S35_46K;
    } else if (res_id == CDNG_RES_35K_OG) {
        *out_w = CDNG_OUT_W_35K;      *out_h = CDNG_OUT_H_35K;
    } else {
        *out_w = CDNG_OUT_W_23K;      *out_h = CDNG_OUT_H_23K;
    }
}

static uint32_t cdng_clamp_res_for_comp_and_tv(uint32_t res_id, uint32_t comp_mode, int is_ntsc) {
    if (res_id > CDNG_RES_MAX) res_id = CDNG_RES_35K_OG;
    if (comp_mode != CDNG_COMPRESS_RDC6 && res_id > CDNG_RES_SAFE_MAX)
        res_id = CDNG_RES_35K_OG;
    if (res_id == CDNG_RES_58K_12X && is_ntsc)
        res_id = CDNG_RES_35K_OG;
    return res_id;
}

static uint32_t cdng_clamp_fps_for_res_comp_tv(uint32_t fps_id, uint32_t res_id,
                                               uint32_t comp_mode, int is_ntsc) {
    fps_id = cdng_remap_fps_for_tv(fps_id, is_ntsc);
    if (res_id == CDNG_RES_35K_OG && comp_mode != CDNG_COMPRESS_RDC6) {
        /* v6.70: 3.5K OG Uncompressed (DNG) removes NTSC 60p (PAL 50p still allowed;
         * RDC6 SRAW retains full 24/25/30/50/60p). */
        if (fps_id == CDNG_FPS_60P) return CDNG_FPS_30P;
        return fps_id;
    }
    if (res_id == CDNG_RES_58K_12X) {
        return is_ntsc ? CDNG_FPS_30P : CDNG_FPS_50P;
    }
    if (res_id == CDNG_RES_7K_FF) {
        if (fps_id == CDNG_FPS_50P) return CDNG_FPS_25P;
        if (fps_id == CDNG_FPS_60P) return CDNG_FPS_30P;
        return fps_id;
    }
    if (res_id == CDNG_RES_7K_OG) {
        return is_ntsc ? CDNG_FPS_24P : CDNG_FPS_25P;
    }
    return fps_id;
}

static int cdng_mode_is_raw_og(uint32_t og_mode) {
    return (og_mode == CDNG_OG_MODE_35K_S_OG ||
            og_mode == CDNG_OG_MODE_58K_HS_4K ||
            og_mode == CDNG_OG_MODE_4K_32) ? 1 : 0;
}

static int cdng_fps_is_high_fr(uint32_t fps_id, uint16_t fps_code) {
    return (fps_id == CDNG_FPS_50P || fps_id == CDNG_FPS_60P ||
            fps_code == 5u || fps_code == 6u) ? 1 : 0;
}

/* Constant paths in .rodata (no pointer tables -> 0 dynamic relocations under -fpie!) */
static const char cdng_setting_dir[]     = "/setting";
static const char cdng_cfg_path[]        = CDNG_AP_CFG_PATH;
static const char cdng_cfg_tmp[]         = CDNG_AP_CFG_TMP_PATH;
static const char cdng_req_path[]        = CDNG_AP_REQ_PATH;
static const char cdng_rsp_path[]        = CDNG_AP_RSP_PATH;
static const char cdng_rsp_tmp[]         = CDNG_AP_RSP_TMP_PATH;
static const char cdng_state_path[]      = CDNG_AP_STATE_PATH;
static const char cdng_state_tmp[]       = "/tmp_wbshd/cdng_state.tmp";
static const char cdng_usb_state_path[]  = "/tmp_wbshd/usb_ssd_state.bin";
static const char cdng_proc_meminfo[]    = "/proc/meminfo";
static const char cdng_proc_dir[]        = "/proc";
static const char cdng_irq216_aff_path[] = "/proc/irq/216/smp_affinity";
static const char cdng_pcie_speed_path[] = "/proc/driver/pcie/0/link_speed";
static const char cdng_pcidma_dev[]      = CDNG_PCIDMA_DEV_PATH;
__attribute__((section(".rodata.cdng_bridge"), used))
const char cdng_dev_mem[]                = "/dev/mem";
static const char cdng_sencore_lib[]     = "libsencore.so";
__attribute__((section(".rodata.cdng_bridge"), used))
static const char cdng_sym_dmm_alloc[]   = "_Z9dmm_allocjPj";
static const char cdng_sym_dmm_free[]    = "_Z8dmm_freej";
static const char cdng_sym_pt_create[]   = "pthread_create";
static const char cdng_sym_pt_join[]     = "pthread_join";
static const char cdng_sym_enter_mrec[]  = "Fsys_EnterMovieRec";
static const char cdng_sym_exit_mrec[]   = "Fsys_ExitMovieRec";
static const char cdng_sym_pg_enter[]    = "Fsys_PGEnter";
static const char cdng_sym_pg_exit[]     = "Fsys_PGExit";
static const char cdng_sym_ftruncate[]   = "Fsys_FTruncate";
static const char cdng_sym_flush_vol[]   = "Fsys_FlushVolume";
static const char cdng_sym_get_free[]    = "Fsys_GetFreeSpace";
static const char cdng_sym_upd_free[]    = "Fsys_UpdateAndGetFreeSpace";
static const char cdng_sym_rm_open[]     = "mcmn_drv_rm_open";

/* Zero-initialized .bss state (0 .data, 0 static pointers -> 0 relocs!) */
static uint32_t        cdng_ap_enabled;
static uint32_t        cdng_ap_busy;
static uint32_t        cdng_ap_seq;
static uint32_t        cdng_cp_ready;
static uint32_t        cdng_suspended;
static uint32_t        cdng_reapply_pending;
static uint32_t        cdng_reapply_delay;
static uint32_t        cdng_boot_synced;
static uint32_t        cdng_last_cp_val;
static uint32_t        cdng_state_seq;
static cdng_cfg_file_t cdng_cfg;
static cdng_ap_state_t cdng_state_buf;
static cdng_cp_ring_t  cdng_ring_snap_b;
static cdng_cp_diag_t  cdng_diag_snap_b;

/* v6.54 4-Row Independent RAW Menu & Carrier Enforcement state */
static uint32_t        cdng_menu_enabled;         /* MID 154: 0=关, 1=开 */
static uint32_t        cdng_menu_res;             /* MID 28:  0=2.3K, 1=3.5K OG, 2=S35 4.6K */
static uint32_t        cdng_menu_fps;             /* MID 29:  1=24p, 2=25p, 3=30p, 4=50p, 5=60p */
static uint32_t        cdng_menu_comp;            /* MID 72:  0=无压缩 (DNG), 2=RDC6压缩 (SRAW) */
static uint32_t        cdng_menu_user_touched;
static uint32_t        cdng_carrier_sync_pending;
static uint32_t        cdng_carrier_synced_sig;   /* 0=unsynced, else (1<<16)|(res<<8)|fps */
static uint32_t        cdng_carrier_wait_ticks;
static uint32_t        cdng_carrier_step_cnt;
static uint32_t        cdng_disarm_pending;
static uint32_t        cdng_exit_og_pending;
static uint32_t        cdng_exit_og_steps;
static uint32_t        cdng_cp_armed_live;
static uint32_t        cdng_cp_armed_mode;    /* v6.59 Fix #3a: last armed CP mode (0/1/2) */
static uint32_t        cdng_cp_armed_memid;   /* v6.59 Fix #3a: last armed CP memid_override */
static uint32_t        cdng_cp_armed_high_fr; /* v6.59 Fix #3a: 1 if CDNG_CFG_ARG_HIGH_FR armed */
static uint32_t        cdng_last_live_movie;
static uint32_t        cdng_state_lock;
static uint32_t        cdng_psave_inhibited; /* 1 iff UPM power_save_ng (0x00920114) currently held */
static uint32_t        cdng_psave_lock;      /* serializes NG/OK transitions across worker & power-off threads */

/* Runtime DMM / PCIe Gen3 / RDC6 .SRAW v3 / Cached Async Ring / PrFILE2 / Thread state */
typedef struct {
    char     path[64];
    uint32_t total_bytes;      /* DNG: 4 KiB-padded bytes; SRAW: 64 + payload_len + gyro_bytes */
    uint32_t sraw_payload_len; /* RDC6 raw payload bytes */
    uint32_t sraw_seq;         /* 0-based clip frame seq */
    uint16_t sraw_gyro_bytes;  /* inline LMB gyro bytes after payload */
    uint16_t sraw_page_off;    /* v6.61: 0..4095 wring phase offset so 2 MiB RU boundary is 4 KiB-aligned */
    uint8_t  sraw_gyro_slots;
    uint8_t  sraw_flags;
    uint16_t sraw_pad;
} cdng_wring_meta_t;

/* Shared dynamic work-stealing tile descriptor (P0-2: 12b pack & SRAW 3c-copy) */
typedef struct {
    uint8_t        *dst;
    const uint8_t  *src;
    uint32_t        src_stride_px;
    uint32_t        super_stride_b;
    uint32_t        crop_x;
    uint32_t        out_w;
    uint32_t        total_units;  /* PACK_12B: total_sy; MEMCPY_NT: total_bytes */
    uint32_t        tile_units;   /* PACK_12B: 64u;      MEMCPY_NT: <= 1 MiB (64B-aligned) */
    uint8_t         bit_shift;
    uint8_t         do_civac;     /* 1 -> per-tile 4x-unrolled DC CIVAC before pack/copy */
    uint8_t         job_kind;     /* 0=12b pack, CDNG_JOB_MEMCPY_NT(1)=SRAW NT memcpy */
    uint8_t         pad;
} cdng_tile_work_t;

static int             cdng_pcidma_fd;   /* stored as (fd + 1), 0 == closed */
static void           *cdng_sencore_dl;
static uint32_t        cdng_dmm_reply_qid; /* Boot-once UIPC reply QID for 0x0061003c, NEVER freed */
static uint32_t        cdng_tc_qid;        /* Boot-once LTCT GET_TC reply QID, NEVER freed */
static uint32_t        cdng_tc_ipc_seq;    /* Monotonic sequence counter for 0xE9 "LTCT" */
static cdng_cp_tc_t    cdng_session_tc_raw;/* Live CP TC snapshot sampled once at REC start */
static uint32_t        cdng_session_tc_start_f; /* Resolved Frame #0 start_tc_frames */
static uint8_t         cdng_session_tc_df;      /* Resolved Frame #0 DF flag (0/1) */
static uint8_t         cdng_session_tc_resolved;
static uint32_t        cdng_dmm_via_uipc;  /* 1 -> free via UIPC 0x0023; 0 -> libsencore */
static uint32_t        cdng_dmm_unit_id;
static uint32_t        cdng_dmm_handle;
static uint64_t        cdng_ap_phys;
static uint32_t        cdng_ap_cap_bytes;
static void           *cdng_mmap_base;
static size_t          cdng_mmap_len;
static uint8_t        *cdng_dma_va;
static uint32_t        cdng_dma_map_bytes;
static uint32_t        cdng_dma_ctrl_off;
static uint32_t        cdng_dma_is_cached;
static uint32_t        cdng_dma_slot_stride;
static uint32_t        cdng_dma_double_buf;  /* 1 -> 2-slot pipelined DMA (1:1 Uncomp / RDC6) */
static uint32_t        cdng_dma_next_slot;   /* 0 or 1 */

/* Async pipelined 3-core pack/copy inflight state (1:1 & RDC6 modes with 2 DMA slots & 3 helpers) */
static uint32_t        cdng_inflight_valid;
static uint32_t        cdng_inflight_is_rdc6;
static uint32_t        cdng_inflight_dma_slot;
static uint32_t        cdng_inflight_wring_head;
static uint32_t        cdng_inflight_wring_slot;
static uint32_t        cdng_inflight_frame_idx;
static uint32_t        cdng_inflight_n_helpers;
static uint32_t        cdng_inflight_jseq[CDNG_PACK_MAX_HELPERS];
static size_t          cdng_inflight_expect_packed;
static uint64_t        cdng_inflight_t_start_us;
static uint64_t        cdng_inflight_rdc_t_dma1;
static uint32_t        cdng_inflight_rdc_pay_len;
static uint32_t        cdng_inflight_rdc_lmb_seq;
static uint16_t        cdng_inflight_rdc_g_bytes;
static uint16_t        cdng_inflight_rdc_page_off;
static uint8_t         cdng_inflight_rdc_g_slots;
static uint8_t         cdng_inflight_rdc_has_exif;
static cdng_exif_meta_t cdng_inflight_rdc_exif;

/* PCIe Gen3 boost, PrFILE2 PG/MovieRec & USB-SSD IRQ216 pinning state */
static uint8_t         cdng_pcie_saved_char;
static uint8_t         cdng_pcie_boosted;
static uint8_t         cdng_session_compress; /* effective compress mode for active clip (0=NONE / 2=RDC6) */
static uint8_t         cdng_session_res_id;   /* effective resolution id for active clip (0..5) */
static uint8_t         cdng_fsys_mrec_drv;    /* drive letter if Fsys_EnterMovieRec succeeded */
static uint8_t         cdng_fsys_pg_drv;      /* drive letter if Fsys_PGEnter succeeded */
static uint8_t         cdng_diag_pg_used;     /* v6.59 Fix #6b: latched 1 if PG mode active during clip */
static uint8_t         cdng_usb_ssd_session;  /* 1 if active clip writes to live USB SSD */
static uint8_t         cdng_clip_dir_is_fresh;/* v6.68: 1 ONLY when cdng_ensure_clip_dirs() got mkdir == 0 */
static uint8_t         cdng_irq216_saved_ok;
static char            cdng_irq216_saved_val[16];
static int32_t         cdng_usb_kthread_pid;
static uint8_t         cdng_usb_kthread_aff_ok;
static uint8_t         cdng_usb_kthread_sched_ok;
static unsigned long   cdng_usb_kthread_saved_aff;
static int32_t         cdng_usb_kthread_saved_pol;
static cdng_sched_param_t cdng_usb_kthread_saved_param;

/* .SRAW v3 anonymous mmap staging (2 x 8 MiB async ping-pong or 1x sync fallback) + EOF index + metadata (0 large arrays in .bss!) */
static uint8_t        *cdng_sraw_buf_base;
static size_t          cdng_sraw_buf_len;
static size_t          cdng_sraw_stage_cap;
static uint32_t        cdng_sraw_pingpong;    /* 1 -> 2 x 8 MiB ping-pong allocated; 0 -> 1x sync fallback */
static unsigned long   cdng_sraw_io_tid;
static uint32_t        cdng_sraw_io_created;
static uint32_t        cdng_sraw_io_active;
static uint32_t        cdng_sraw_io_stop;
static uint32_t        cdng_sraw_io_req_seq;
static uint32_t        cdng_sraw_io_done_seq;
static int32_t         cdng_sraw_io_err;
static void           *cdng_sraw_io_h;
static const uint8_t  *cdng_sraw_io_buf;
static size_t          cdng_sraw_io_len;
static uint8_t        *cdng_sraw_idx_va;      /* CDNG_SRAW_MAX_IDX_ENTRIES x 16 B */
static uint8_t        *cdng_sraw_hdr_va;      /* 4096 B A7M4SRAW header scratch */
static uint8_t        *cdng_sraw_gyr_stage_va;/* 4096 B per-frame inline LMB gyro scratch */
static uint32_t        cdng_sraw_gyr_stage_bytes;
static uint32_t        cdng_sraw_gyr_stage_slots;
static uint32_t        cdng_sraw_gyr_total_slots;
static uint32_t        cdng_sraw_gyr_total_samples;
static uint32_t        cdng_sraw_has_lmb_seq;
static uint32_t        cdng_sraw_first_lmb_seq;
static uint32_t        cdng_sraw_last_lmb_seq;
static uint32_t        cdng_sraw_mode_key;
static uint32_t        cdng_sraw_width;
static uint32_t        cdng_sraw_height;
static uint32_t        cdng_sraw_active_w;
static uint32_t        cdng_sraw_active_h;
static uint32_t        cdng_sraw_active_x;
static uint32_t        cdng_sraw_active_y;
static uint32_t        cdng_sraw_fps_num;
static uint32_t        cdng_sraw_fps_den;
static uint32_t        cdng_sraw_part_idx;
static uint64_t        cdng_sraw_pred_file_pos;
static uint32_t        cdng_sraw_pred_part_frames;
static uint64_t        cdng_sraw_clip_uid;
static char            cdng_sraw_clip_uid_hex[20];
static volatile uint64_t cdng_sraw_roll_limit_override; /* 0 -> 3.8 GiB (PrFILE2) / 64 GiB (Route B); test hook */
static volatile uint64_t cdng_rb_prealloc_override;     /* 0 -> 4 GiB prod default; small step hook for loopback test */
static cdng_exif_meta_t cdng_sraw_clip_exif;
static uint8_t         cdng_sraw_clip_exif_valid;

/* Route B Direct /dev/sda O_DIRECT Linux AIO types (allocated inside Route B mmap -> 0 .bss bloat!) */
typedef struct {
    uint64_t file_off;
    uint64_t disk_off;
    uint64_t len;
} cdng_extent_t;

typedef struct {
    uint64_t      part_start_bytes;
    uint64_t      fat_start_bytes;
    uint64_t      heap_start_bytes;
    uint64_t      heap_end_bytes;
    uint64_t      bitmap_bytes;
    uint64_t      bpc;
    uint32_t      bps;
    uint32_t      cluster_count;
    uint32_t      bitmap_first_clus;
    uint32_t      first_cluster;
    uint32_t      last_cluster;
    uint32_t      count;
    uint32_t      cur_idx;
    uint64_t      dir_ent_disk_off;
    uint64_t      total_bytes;
    uint8_t       no_fat_chain;
    uint8_t       active_fat;
    uint8_t       pad[6];
    cdng_extent_t ext[CDNG_RB_EXTENT_MAX];
} cdng_extent_map_t;

typedef struct {
    uint64_t part_start_bytes;
    uint64_t fat_start_bytes;
    uint64_t heap_start_bytes;
    uint64_t heap_end_bytes;
    uint64_t bpc;
    uint32_t bps;
    uint32_t cluster_count;
    uint32_t root_clus;
    uint8_t  active_fat;
    uint8_t  pad[3];
} cdng_rb_cand_t;

typedef struct {
    cdng_iocb_t  iocb;
    cdng_iovec_t iov[2];
    uint64_t     expected_bytes;
    uint64_t     disk_off;
    uint8_t      in_use;     /* 0=free, 1=staged, 2=in_flight */
    uint8_t      sidx;       /* wring slot 0..27 or 0xFF */
    uint8_t      seam_idx;   /* seam page 0..31 or 0xFF */
    uint8_t      is_pwritev;
    uint8_t      pad[4];
} cdng_rb_req_t;

/* Sequential coalesced .SRAW v3 PrFILE2 / Route B part writer state (also embedded in Route B ctx for pre-open!) */
typedef struct {
    void    *h;
    uint64_t file_pos;
    size_t   stage_used;
    uint32_t part_idx;
    uint32_t part_frames;
    uint32_t part_start_frame;
    uint8_t  opened;
    uint8_t  io_failed;
    uint8_t  stage_cur;        /* active fill buffer index (0 or 1 when cdng_sraw_pingpong != 0) */
    uint8_t  pad;
} cdng_sraw_writer_t;

typedef struct {
    cdng_extent_map_t       map;
    cdng_rb_req_t           reqs[CDNG_RB_AIO_QD];
    cdng_rb_cand_t          cands[8];
    cdng_sraw_writer_t      preopen_sw;  /* v6.63 Fix A: Part-0 pre-opened BEFORE CP arm! */
    uint64_t                slot_submit_us[CDNG_WRING_MAX_SLOTS];
    uint16_t                slot_inflight_cnt[CDNG_WRING_MAX_SLOTS];
    uint8_t                 slot_submitted_all[CDNG_WRING_MAX_SLOTS];
    uint8_t                 staged_order[CDNG_RB_AIO_QD]; /* v6.65: strict FIFO order for staged AIO waves */
    uint64_t                aio_ctx;
    uint64_t                disk_bytes;
    uint64_t                fat_win_off;
    uint64_t                bm_win_off;
    uint64_t                prev_done_us;
    uint8_t                *seam_base;   /* 32 x 4 KiB */
    uint8_t                *fat_win;     /* 64 KiB O_DIRECT scratch */
    uint8_t                *bm_win;      /* 4 KiB 0x81 bitmap window */
    uint8_t                *footer_va;   /* 4K-aligned footer assembly base (idx_va - 8 KiB) */
    volatile uint8_t       *usb_st;      /* MAP_SHARED 4 KiB /tmp_wbshd/usb_ssd_state.bin */
    cdng_fsys_ftruncate_fn  ftrunc_fn;
    cdng_fsys_drv_op_fn     flush_vol_fn;
    cdng_fsys_get_free_fn   get_free_fn;
    cdng_fsys_get_free_fn   upd_free_fn;
    uint32_t                logical_bps;
    uint32_t                cand_count;
    uint32_t                seam_mask;
    uint32_t                cur_seam;
    uint32_t                seam_used;
    uint32_t                aio_inflight;
    uint32_t                staged_cnt;
    uint32_t                bm_cache_idx;
    uint32_t                bm_cache_clus;
    uint32_t                diag_pwritev_cnt;
    uint32_t                diag_pwrite_cnt;
    uint32_t                diag_max_qd;
    uint32_t                diag_extends;
    int                     sda_fd;      /* stored as fd + 1, 0 == closed */
    uint8_t                 drv_letter;
    uint8_t                 open_cnt_held;
    uint8_t                 aio_ready;
    uint8_t                 no_pwritev;
    uint8_t                 io_failed;
    uint8_t                 hw_disconn;
    uint8_t                 enospc_stop;
    uint8_t                 fat_win_valid;
    uint8_t                 bm_win_valid;
    uint8_t                 pad_end[3];
} cdng_route_b_ctx_t;

_Static_assert(sizeof(cdng_route_b_ctx_t) <= CDNG_RB_CTX_BYTES,
               "cdng_route_b_ctx_t must fit inside 20 KiB mmap header");

static cdng_route_b_ctx_t *cdng_rb_ctx;
static uint32_t            cdng_route_b_armed;
static uint32_t            cdng_route_b_active;
static uint32_t            cdng_diag_rb_used;
static uint8_t             cdng_diag_dng_pin_used;
static uint8_t             cdng_diag_wring_slots;
static uint32_t            cdng_seen_head_seq;
static uint64_t            cdng_seen_head_us;
static uint32_t            cdng_prev_poll_seq;
static uint64_t            cdng_prev_poll_us;
static uint32_t            cdng_phase_seq;
static uint64_t            cdng_phase_us;
static uint64_t            cdng_last_gyro_drain_us;

static uint32_t            cdng_pack_helpers_active;
static uint32_t            cdng_pack_helper_created[CDNG_PACK_MAX_HELPERS];
static unsigned long       cdng_pack_tid[CDNG_PACK_MAX_HELPERS];
static uint32_t            cdng_pack_job_seq[CDNG_PACK_MAX_HELPERS];
static uint32_t            cdng_pack_done_seq[CDNG_PACK_MAX_HELPERS];
static uint32_t            cdng_pack_stop;
static cdng_tile_work_t    cdng_tile_work;
static uint32_t            cdng_tile_cursor;
static size_t              cdng_pack_helper_out[CDNG_PACK_MAX_HELPERS];
static uint64_t            cdng_pack_helper_done_us[CDNG_PACK_MAX_HELPERS];

static uint8_t            *cdng_wring_base;
static size_t              cdng_wring_len;
static size_t              cdng_wring_slot_stride;
static uint32_t            cdng_wring_slots;
static uint32_t            cdng_wring_zero_from[CDNG_WRING_MAX_SLOTS];
static uint32_t            cdng_wring_zero_to[CDNG_WRING_MAX_SLOTS];
static uint32_t        cdng_wring_head;
static uint32_t        cdng_wring_tail;
static uint32_t        cdng_wring_eos;
static uint32_t        cdng_wring_abort;
static uint32_t        cdng_wring_fatal;
static uint32_t        cdng_wring_consec_err;
static uint32_t        cdng_writer_active;
static uint32_t        cdng_writer_created;
static unsigned long   cdng_writer_tid;
static uint32_t        cdng_audio_thread_created;
static unsigned long   cdng_audio_tid;
static cdng_wring_meta_t cdng_wring_meta[CDNG_WRING_MAX_SLOTS];

static uint32_t        cdng_rec_active;
static uint32_t        cdng_rec_state_val;
static int32_t         cdng_last_errno;
static uint32_t        cdng_clip_idx;
static uint32_t        cdng_last_finished_clip_idx; /* Fix #6: reported after stop/Playback/Menu */
static uint32_t        cdng_has_finished_clip;
static uint8_t         cdng_active_slot;            /* v6.57 Bug B1: session-local slot (NEVER mutates cdng_cfg.target_slot!) */
static uint8_t         cdng_last_finished_slot;     /* slot used by cdng_last_finished_clip_idx */
static uint32_t        cdng_last_frame_seq;
static uint32_t        cdng_wring_stall_head_seq;
static uint32_t        cdng_capture_retry_now;
static uint32_t        cdng_diag_fence_discards;
static uint32_t        cdng_enqueued_frames;
static uint32_t        cdng_frames_written;
static uint32_t        cdng_frames_dropped;
static uint32_t        cdng_dma_errors;
static uint32_t        cdng_io_errors;
static uint64_t        cdng_dma_us_sum;
static uint32_t        cdng_dma_us_cnt;
static uint64_t        cdng_pack_us_sum;
static uint32_t        cdng_pack_us_cnt;
static uint64_t        cdng_write_us_sum;
static uint32_t        cdng_write_us_cnt;
static uint64_t        cdng_llc_copy_us_sum;  /* RDC6 3-core DMM->wring copy telemetry (avg_llc_copy_us) */
static uint32_t        cdng_llc_copy_us_cnt;

/* Dedicated in-process CinemaDNG writer thread state */
static unsigned long   cdng_rec_tid;
static uint32_t        cdng_rec_thread_created;
__attribute__((visibility("hidden")))
uint32_t               cdng_rec_thread_alive;
static uint32_t        cdng_rec_stop_req;
static uint32_t        cdng_rec_disarm_on_exit;
static uint32_t        cdng_cp_ready_deferred; /* H6 fix: Power-Off-Cancel arrived while REC worker still unwinding */
static uint32_t        cdng_last_mr_key;       /* H4 fix: tracked (mr_slot | mr_sub<<16) for MR recall carrier resync */
static uint32_t        cdng_last_mr_valid;
static volatile uint8_t *cdng_usb_busy_map;    /* H7 fix: MAP_SHARED 4K /tmp_wbshd/usb_ssd_state.bin for recording_busy (+0xbc) */
static uint32_t        cdng_usb_busy_held;
static uint64_t        cdng_last_rec_trig_ms;
static uint64_t        cdng_rec_start_ms;
static uint32_t        cdng_ui_notify_pending;
static uint32_t        cdng_last_ui_sec_plus1;
static uint32_t        cdng_stop_beep_sent;
static uint32_t        cdng_beep_pending;
static uint64_t        cdng_beep_gate_us;

/* Lock-free .bss-only EXIF/Lens/Body/Exposure/RTC Seqlock (written ONLY on UI thread!) */
typedef struct {
    uint32_t         seq;
    uint32_t         pad;
    cdng_exif_meta_t data;
} cdng_meta_seqlock_t;

static cdng_meta_seqlock_t cdng_meta_seqlock;
static cdng_exif_meta_t    cdng_meta_ui_shadow;
static cdng_exif_meta_t    cdng_meta_worker_cache;
static uint32_t            cdng_meta_poll_div;

/* Live CP ring & DMA diagnostics exported in cdng_ap_state_t */
static uint32_t        cdng_diag_cp_ring_magic;
static uint32_t        cdng_diag_cp_mode;
static uint32_t        cdng_diag_cp_head_seq;
static uint32_t        cdng_diag_cp_drop_count;
static uint32_t        cdng_diag_cp_sel_ov_cnt;
static uint32_t        cdng_diag_cp_dmm_prom_cnt;
static uint32_t        cdng_diag_cp_memid_in;
static uint32_t        cdng_diag_cp_memid_out;
static uint32_t        cdng_diag_cp_enc_type;
static uint32_t        cdng_diag_cp_flags;
static uint32_t        cdng_diag_last_phys_lo;
static uint32_t        cdng_diag_last_phys_hi;
static uint32_t        cdng_diag_last_buf_size;
static uint16_t        cdng_diag_last_canvas_w;
static uint16_t        cdng_diag_last_canvas_h;
static uint32_t        cdng_diag_dma_ring_reads;
static uint32_t        cdng_diag_ring_magic_miss;
static uint32_t        cdng_diag_rec_elapsed_ms;
static uint32_t        cdng_diag_warmup_skips;
static uint32_t        cdng_diag_cp_hook3_calls;
static uint32_t        cdng_diag_cp_hook3_rej_mask;
static uint32_t        cdng_diag_cp_hook3_diag;
static uint32_t        cdng_diag_cp_hook3_last_wh;
static uint32_t        cdng_diag_cp_hook3_phys_lo;
static uint32_t        cdng_diag_cp_hook3_phys_hi;
static uint32_t        cdng_diag_cp_hook3_buf_sz;
static uint32_t        cdng_diag_cp_hook3_pub_ok;

static uint32_t cdng_default_fps_for_tv(int is_ntsc) {
    return is_ntsc ? CDNG_FPS_24P : CDNG_FPS_25P;
}

static uint32_t cdng_active_comp_id(void) {
    uint32_t c = __atomic_load_n(&cdng_menu_comp, __ATOMIC_ACQUIRE);
    return (c == CDNG_COMPRESS_RDC6) ? CDNG_COMPRESS_RDC6 : CDNG_COMPRESS_NONE;
}

static uint32_t cdng_active_res_id(void) {
    uint32_t r = __atomic_load_n(&cdng_menu_res, __ATOMIC_ACQUIRE);
    uint32_t c = cdng_active_comp_id();
    return cdng_clamp_res_for_comp_and_tv(r, c, cdng_is_ntsc_live());
}

static uint32_t cdng_active_fps_id(void) {
    uint32_t f = __atomic_load_n(&cdng_menu_fps, __ATOMIC_ACQUIRE);
    int is_ntsc = cdng_is_ntsc_live();
    if (f < CDNG_FPS_24P || f > CDNG_FPS_MAX)
        f = cdng_default_fps_for_tv(is_ntsc);
    return cdng_clamp_fps_for_res_comp_tv(f, cdng_active_res_id(), cdng_active_comp_id(), is_ntsc);
}

static void cdng_cfg_decode_4row(const cdng_cfg_file_t *c,
                                 uint32_t *out_en, uint32_t *out_res,
                                 uint32_t *out_fps, uint32_t *out_comp) {
    int is_ntsc   = cdng_is_ntsc_live();
    uint32_t en   = ((c->flags & CDNG_CFG_FLAG_MENU_ON) != 0u) ? 1u : 0u;
    /* v6.64: Hardware LLC (1) removed -> auto-migrate any legacy compress_mode==1 to NONE (0) */
    uint32_t comp = (c->compress_mode == CDNG_COMPRESS_RDC6)
                        ? CDNG_COMPRESS_RDC6 : CDNG_COMPRESS_NONE;
    /* Defensively enforce TDL[2] 17,408 B ceiling (res >= 2 ONLY allowed when comp == RDC6!) & PAL 5.8K */
    uint32_t res  = cdng_clamp_res_for_comp_and_tv((uint32_t)c->res_id, comp, is_ntsc);
    uint32_t fps  = (c->fps_id >= CDNG_FPS_24P && c->fps_id <= CDNG_FPS_MAX)
                        ? (uint32_t)c->fps_id : CDNG_FPS_AUTO;

    if (fps == CDNG_FPS_AUTO) {
        /* Backward-compatible decode of v6.51..v6.53 cdng_cfg.bin (where +0x1c..+0x1e == 0) */
        uint32_t v4 = ((uint32_t)(c->flags & CDNG_CFG_FLAG_V4_MSK)) >> CDNG_CFG_FLAG_V4_SHF;
        if (v4 >= 1u && v4 <= CDNG_MENU_MODE_MAX) {
            en = 1u;
            res = (v4 == CDNG_MENU_MODE_35K_25P || v4 == CDNG_MENU_MODE_35K_24P || v4 == CDNG_MENU_MODE_35K_30P)
                      ? CDNG_RES_35K_OG : CDNG_RES_23K;
            if (v4 == CDNG_MENU_MODE_23K_25P || v4 == CDNG_MENU_MODE_35K_25P)      fps = CDNG_FPS_25P;
            else if (v4 == CDNG_MENU_MODE_23K_50P)                                 fps = CDNG_FPS_50P;
            else if (v4 == CDNG_MENU_MODE_23K_24P || v4 == CDNG_MENU_MODE_35K_24P) fps = CDNG_FPS_24P;
            else if (v4 == CDNG_MENU_MODE_23K_30P || v4 == CDNG_MENU_MODE_35K_30P) fps = CDNG_FPS_30P;
            else if (v4 == CDNG_MENU_MODE_23K_60P)                                 fps = CDNG_FPS_60P;
        } else {
            uint32_t lm = ((uint32_t)(c->flags & CDNG_CFG_FLAG_MODE_MSK)) >> CDNG_CFG_FLAG_MODE_SHF;
            if (lm == CDNG_MENU_MODE_35K_OG) { en = 1u; res = CDNG_RES_35K_OG; }
            else if (lm == CDNG_MENU_MODE_23K) { en = 1u; res = CDNG_RES_23K; }
            fps = cdng_default_fps_for_tv(is_ntsc);
        }
    }
    fps = cdng_clamp_fps_for_res_comp_tv(fps, res, comp, is_ntsc);
    *out_en   = en;
    *out_res  = res;
    *out_fps  = fps;
    *out_comp = comp;
}

static void cdng_cfg_apply_4row(cdng_cfg_file_t *c,
                                uint32_t en, uint32_t res_id, uint32_t fps_id, uint32_t comp_mode) {
    int is_ntsc = cdng_is_ntsc_live();
    comp_mode = (comp_mode == CDNG_COMPRESS_RDC6) ? CDNG_COMPRESS_RDC6 : CDNG_COMPRESS_NONE;
    res_id = cdng_clamp_res_for_comp_and_tv(res_id, comp_mode, is_ntsc);
    if (fps_id < CDNG_FPS_24P || fps_id > CDNG_FPS_MAX) fps_id = cdng_default_fps_for_tv(is_ntsc);
    fps_id = cdng_clamp_fps_for_res_comp_tv(fps_id, res_id, comp_mode, is_ntsc);

    uint32_t w = CDNG_OUT_W_23K, h = CDNG_OUT_H_23K;
    cdng_res_dimensions(res_id, &w, &h);

    c->flags = (uint8_t)((c->flags & ~(CDNG_CFG_FLAG_MENU_ON | CDNG_CFG_FLAG_MODE_MSK | CDNG_CFG_FLAG_V4_MSK)) |
                         CDNG_CFG_FLAG_V2_SHIFT);
    if (en != 0u) {
        uint32_t legacy_m = (res_id >= CDNG_RES_35K_OG) ? CDNG_MENU_MODE_35K_OG : CDNG_MENU_MODE_23K;
        c->flags |= (uint8_t)(CDNG_CFG_FLAG_MENU_ON | (legacy_m << CDNG_CFG_FLAG_MODE_SHF));
    }
    c->out_width     = (uint16_t)w;
    c->out_height    = (uint16_t)h;
    c->fps_code      = cdng_fps_id_to_code(fps_id);
    c->compress_mode = (uint8_t)comp_mode;
    c->res_id        = (uint8_t)res_id;
    c->fps_id        = (uint8_t)fps_id;
    c->pad           = 0u;
    /* STBY always keeps CP disarmed (CDNG_MODE_OFF); REC worker arms RAW16 or PASSIVE_TAP dynamically! */
    c->mode          = CDNG_MODE_OFF;
}

static void cdng_cfg_defaults(cdng_cfg_file_t *c) {
    cdng_bzero(c, sizeof(*c));
    c->magic         = CDNG_CFG_MAGIC;
    c->version       = CDNG_CFG_VERSION;
    c->size          = sizeof(*c);
    c->mode          = CDNG_MODE_OFF;
    c->bit_shift     = 2u; /* 14-bit A7M4 linear RAW -> 12-bit (128..4095) */
    c->flags         = CDNG_CFG_FLAG_V2_SHIFT;
    c->out_width     = CDNG_OUT_W_23K;
    c->out_height    = CDNG_OUT_H_23K;
    c->fps_code      = 4u; /* 25.000p default */
    c->compress_mode = CDNG_COMPRESS_NONE;
    c->res_id        = CDNG_RES_23K;
    c->fps_id        = CDNG_FPS_25P;
    c->crc32         = cdng_crc32((const uint8_t *)c + 16u, sizeof(*c) - 16u);
}

static int cdng_validate_cfg(const cdng_cfg_file_t *c) {
    if (c->magic != CDNG_CFG_MAGIC || c->version != CDNG_CFG_VERSION || c->size != sizeof(*c))
        return 0;
    if (c->mode > CDNG_MODE_ARM_RAW15 || c->bit_shift > 4u || c->target_slot > 1u)
        return 0;
    if (c->out_width == 0u || c->out_height == 0u || (c->out_width & 1u) || (c->out_height & 1u))
        return 0;
    if (c->out_width > CDNG_MAX_OUT_W || c->out_height > CDNG_MAX_OUT_H)
        return 0;
    if (c->compress_mode > CDNG_COMPRESS_MAX || c->res_id > CDNG_RES_MAX || c->fps_id > CDNG_FPS_MAX)
        return 0;
    return (cdng_crc32((const uint8_t *)c + 16u, sizeof(*c) - 16u) == c->crc32) ? 1 : 0;
}

#define cdng_read_exact ap_util_read_exact_file

static int cdng_read_prefix(const char *path, void *buf, size_t len) {
    long fd = cdng_sys4(CDNG_NR_OPENAT, CDNG_AT_FDCWD, (long)path, CDNG_O_RDONLY | CDNG_O_CLOEXEC, 0);
    if (fd < 0) return 0;
    size_t got = 0u;
    uint8_t *dst = (uint8_t *)buf;
    while (got < len) {
        long r = cdng_sys3(CDNG_NR_READ, fd, (long)(dst + got), (long)(len - got));
        if (r <= 0) break;
        got += (size_t)r;
    }
    (void)cdng_sys3(CDNG_NR_CLOSE, fd, 0, 0);
    return (got == len) ? 1 : 0;
}

static int cdng_write_atomic(const char *tmp_path, const char *dst_path, const char *sync_dir,
                             const void *buf, size_t len) {
    return ap_util_write_atomic_file(tmp_path, dst_path, sync_dir, buf, len, 0600, 1);
}

/* ============================================================================
 * 0. PCIe Gen3 x4 Auto-Boost (/proc/driver/pcie/0/link_speed, #281)
 * ============================================================================ */
static void cdng_pcie_boost_gen3(void) {
    cdng_pcie_boosted    = 0u;
    cdng_pcie_saved_char = '1';
    long fd = cdng_sys4(CDNG_NR_OPENAT, CDNG_AT_FDCWD, (long)cdng_pcie_speed_path,
                        CDNG_O_RDONLY | CDNG_O_CLOEXEC, 0);
    if (fd < 0) return;
    char buf[32];
    long r = cdng_sys3(CDNG_NR_READ, fd, (long)buf, (long)(sizeof(buf) - 1u));
    (void)cdng_sys3(CDNG_NR_CLOSE, fd, 0, 0);
    if (r <= 0) return;

    char cur = 0;
    for (long i = 0; i < r; i++) {
        if (buf[i] >= '1' && buf[i] <= '3') {
            cur = buf[i];
            break;
        }
    }
    if (cur != '1' && cur != '2')
        return; /* already Gen3 or unknown */

    long wfd = cdng_sys4(CDNG_NR_OPENAT, CDNG_AT_FDCWD, (long)cdng_pcie_speed_path,
                         CDNG_O_WRONLY | CDNG_O_CLOEXEC, 0);
    if (wfd < 0) return;
    static const char gen3_cmd[2] = { '3', '\n' };
    long w = cdng_sys3(CDNG_NR_WRITE, wfd, (long)gen3_cmd, 2L);
    (void)cdng_sys3(CDNG_NR_CLOSE, wfd, 0, 0);
    if (w > 0) {
        cdng_pcie_saved_char = (uint8_t)cur;
        cdng_pcie_boosted    = 1u;
    }
}

static void cdng_pcie_restore_speed(void) {
    if (!cdng_pcie_boosted) return;
    char cmd[2];
    cmd[0] = (cdng_pcie_saved_char >= '1' && cdng_pcie_saved_char <= '3')
                 ? (char)cdng_pcie_saved_char : '1';
    cmd[1] = '\n';
    long wfd = cdng_sys4(CDNG_NR_OPENAT, CDNG_AT_FDCWD, (long)cdng_pcie_speed_path,
                         CDNG_O_WRONLY | CDNG_O_CLOEXEC, 0);
    if (wfd >= 0) {
        (void)cdng_sys3(CDNG_NR_WRITE, wfd, (long)cmd, 2L);
        (void)cdng_sys3(CDNG_NR_CLOSE, wfd, 0, 0);
    }
    cdng_pcie_boosted = 0u;
}

static char cdng_slot_drive(uint8_t slot) {
    static const char dev_rm3[] = "/nondev/rm3";
    static const char dev_rm2[] = "/nondev/rm2";
    int32_t ch = fsys_get_drive_letter_plt(slot == 1u ? dev_rm2 : dev_rm3);
    if (ch >= 'a' && ch <= 'z')
        ch -= ('a' - 'A');
    return (ch >= 'A' && ch <= 'Z') ? (char)ch : '\0';
}

static int cdng_usb_ssd_active_for_slot(uint8_t slot) {
    uint8_t hdr[24];
    if (!cdng_read_prefix(cdng_usb_state_path, hdr, sizeof(hdr)))
        return 0;
    if (cdng_rd32(hdr + 0u) != CDNG_USB_SSD_STATE_MAGIC ||
        cdng_rd32(hdr + 4u) != CDNG_USB_SSD_STATE_VER)
        return 0;
    return (hdr[0x10u] != 0u && hdr[0x11u] == slot && hdr[0x14u] != 0u) ? 1 : 0;
}

/* H7 fix: Publish CinemaDNG active-recording state into /tmp_wbshd/usb_ssd_state.bin +0xbc
 * (usb_ssd_state_t.recording_busy) so usb_ssd_daemon never auto-unmounts/ejects/suspends mid-REC! */
static void cdng_usb_ssd_set_rec_busy(int busy) {
    if (busy) {
        if (cdng_usb_busy_held)
            return;
        if (!cdng_usb_busy_map) {
            long sfd = cdng_sys4(CDNG_NR_OPENAT, CDNG_AT_FDCWD, (long)cdng_usb_state_path,
                                 CDNG_O_RDWR | CDNG_O_CLOEXEC, 0);
            if (sfd < 0)
                return;
            long sva = cdng_sys6(CDNG_NR_MMAP, 0L, 4096L, CDNG_PROT_RW, CDNG_MAP_SHARED, sfd, 0L);
            (void)cdng_sys3(CDNG_NR_CLOSE, sfd, 0L, 0L);
            if (sva < 0 && sva >= -4095L)
                return;
            const uint8_t *p = (const uint8_t *)(uintptr_t)sva;
            if (cdng_rd32(p) != CDNG_USB_SSD_STATE_MAGIC ||
                cdng_rd32(p + 4u) != CDNG_USB_SSD_STATE_VER) {
                (void)cdng_sys3(CDNG_NR_MUNMAP, sva, 4096L, 0L);
                return;
            }
            cdng_usb_busy_map = (volatile uint8_t *)(uintptr_t)sva;
        }
        __atomic_store_n((volatile uint32_t *)(volatile void *)(cdng_usb_busy_map + 0xbcu),
                         1u, __ATOMIC_RELEASE);
        cdng_usb_busy_held = 1u;
    } else {
        if (cdng_usb_busy_map) {
            if (cdng_usb_busy_held) {
                __atomic_store_n((volatile uint32_t *)(volatile void *)(cdng_usb_busy_map + 0xbcu),
                                 0u, __ATOMIC_RELEASE);
                cdng_usb_busy_held = 0u;
            }
            (void)cdng_sys3(CDNG_NR_MUNMAP, (long)cdng_usb_busy_map, 4096L, 0L);
            cdng_usb_busy_map = 0;
        } else {
            cdng_usb_busy_held = 0u;
        }
    }
}

/* H8 fix: Respect explicit cdng_cfg.target_slot (1), Sony Movie Recording Media (PRM 0x05b8 @ 0x28f54c0:
 * 0=Slot 1, 1=Slot 2, 2=Simult.), and online USB-SSD target_slot before falling back to alt slot. */
static uint8_t cdng_preferred_slot(void) {
    if ((cdng_cfg.target_slot & 1u) != 0u)
        return 1u;
    const volatile uint32_t *rm_p = native_movie_rec_media_get();
    uint32_t rm = rm_p ? *rm_p : 0u;
    if (rm == 1u)
        return 1u;
    if (rm == 2u) {
        uint8_t hdr[24];
        if (cdng_read_prefix(cdng_usb_state_path, hdr, sizeof(hdr)) &&
            cdng_rd32(hdr + 0u) == CDNG_USB_SSD_STATE_MAGIC &&
            cdng_rd32(hdr + 4u) == CDNG_USB_SSD_STATE_VER &&
            hdr[0x10u] != 0u && hdr[0x14u] != 0u && hdr[0x11u] <= 1u) {
            return hdr[0x11u];
        }
    }
    return 0u;
}

static uint32_t cdng_current_mr_key(void) {
    const volatile uint32_t *mp = native_mr_slot_get();
    const volatile uint32_t *sp = native_mr_sub_get();
    uint32_t m = mp ? *mp : 0u;
    uint32_t s = sp ? *sp : 0u;
    return (m & 0xFFFFu) | ((s & 0xFFFFu) << 16);
}

/* PrFILE2 Safe Fast Path (0 exFAT corruption risk): EnterMovieRec + PGEnter via dlsym_plt(0, ...).
 * When PG mode is active, Fsys_Close -> PrFILE_fsync skips per-file pf2_sync barrier and batches
 * FAT/Bitmap/Dir updates in PrFILE2 RAM cache until PGExit + ExitMovieRec in cleanup:! */
static void cdng_fsys_fast_enter(char drv) {
    cdng_fsys_mrec_drv = 0u;
    cdng_fsys_pg_drv   = 0u;
    if (!drv) return;
    cdng_fsys_drv_op_fn enter_mrec = (cdng_fsys_drv_op_fn)dlsym_plt(0, cdng_sym_enter_mrec);
    if (enter_mrec && enter_mrec((uint8_t)drv) == 0) {
        cdng_fsys_mrec_drv = (uint8_t)drv;
    }
    cdng_fsys_drv_op_fn pg_enter = (cdng_fsys_drv_op_fn)dlsym_plt(0, cdng_sym_pg_enter);
    if (pg_enter && pg_enter((uint8_t)drv) == 0) {
        cdng_fsys_pg_drv = (uint8_t)drv;
    }
}

static void cdng_fsys_fast_exit(void) {
    if (cdng_fsys_pg_drv != 0u) {
        cdng_fsys_drv_op_fn pg_exit = (cdng_fsys_drv_op_fn)dlsym_plt(0, cdng_sym_pg_exit);
        if (pg_exit) (void)pg_exit(cdng_fsys_pg_drv);
        cdng_fsys_pg_drv = 0u;
    }
    if (cdng_fsys_mrec_drv != 0u) {
        cdng_fsys_drv_op_fn exit_mrec = (cdng_fsys_drv_op_fn)dlsym_plt(0, cdng_sym_exit_mrec);
        if (exit_mrec) (void)exit_mrec(cdng_fsys_mrec_drv);
        cdng_fsys_mrec_drv = 0u;
    }
}

/* USB SSD recording CPU2 affinity + SCHED_RR 4 boost for uas / usb-storage kthread & IRQ 216 (xHCI).
 * Strictly non-fatal if /proc files or permissions are absent (e.g. offline Unicorn mock). */
static int32_t cdng_find_usb_storage_pid(void) {
    long dfd = cdng_sys4(CDNG_NR_OPENAT, CDNG_AT_FDCWD, (long)cdng_proc_dir,
                         CDNG_O_RDONLY | CDNG_O_DIRECTORY | CDNG_O_CLOEXEC, 0);
    if (dfd < 0) return 0;

    uint8_t dbuf[1024];
    int32_t found_pid    = 0;
    int32_t fallback_pid = 0;
    for (uint32_t round = 0u; round < 64u && found_pid == 0; round++) {
        long nread = cdng_sys3(CDNG_NR_GETDENTS64, dfd, (long)dbuf, (long)sizeof(dbuf));
        if (nread <= 0) break;
        long pos = 0;
        while (pos + 19 < nread) {
            uint16_t reclen = cdng_rd16(dbuf + (size_t)pos + 16u);
            if (reclen < 19u || pos + (long)reclen > nread) break;
            const char *name = (const char *)(dbuf + (size_t)pos + 19u);
            if (name[0] >= '1' && name[0] <= '9') {
                int32_t pid = 0;
                uint32_t j = 0u;
                int all_dig = 1;
                while (name[j] != '\0' && j < 10u) {
                    if (name[j] < '0' || name[j] > '9') { all_dig = 0; break; }
                    pid = pid * 10 + (int32_t)(name[j] - '0');
                    j++;
                }
                if (all_dig && pid > 1) {
                    char cpath[32];
                    uint32_t p = 0u;
                    cpath[p++] = '/'; cpath[p++] = 'p'; cpath[p++] = 'r';
                    cpath[p++] = 'o'; cpath[p++] = 'c'; cpath[p++] = '/';
                    for (uint32_t k = 0u; k < j && p + 6u < sizeof(cpath); k++) cpath[p++] = name[k];
                    cpath[p++] = '/'; cpath[p++] = 'c'; cpath[p++] = 'o';
                    cpath[p++] = 'm'; cpath[p++] = 'm'; cpath[p] = '\0';
                    long cfd = cdng_sys4(CDNG_NR_OPENAT, CDNG_AT_FDCWD, (long)cpath,
                                         CDNG_O_RDONLY | CDNG_O_CLOEXEC, 0);
                    if (cfd >= 0) {
                        char cbuf[20];
                        long cr = cdng_sys3(CDNG_NR_READ, cfd, (long)cbuf, (long)(sizeof(cbuf) - 1u));
                        (void)cdng_sys3(CDNG_NR_CLOSE, cfd, 0, 0);
                        if (cr >= 3 && cbuf[0] == 'u' && cbuf[1] == 'a' && cbuf[2] == 's' &&
                            (cr == 3 || cbuf[3] == '\n' || cbuf[3] == '\0')) {
                            found_pid = pid;
                            break;
                        }
                        if (fallback_pid == 0 && cr >= 11) {
                            static const char k_usbs[11] = "usb-storage";
                            int eq = 1;
                            for (uint32_t k = 0u; k < 11u; k++) {
                                if (cbuf[k] != k_usbs[k]) { eq = 0; break; }
                            }
                            if (eq && (cr == 11 || cbuf[11] == '\n' || cbuf[11] == '\0')) {
                                fallback_pid = pid;
                            }
                        }
                    }
                }
            }
            pos += (long)reclen;
        }
    }
    (void)cdng_sys3(CDNG_NR_CLOSE, dfd, 0, 0);
    return (found_pid > 1) ? found_pid : fallback_pid;
}

static void cdng_usb_ssd_perf_enter(void) {
    cdng_irq216_saved_ok       = 0u;
    cdng_usb_kthread_pid       = 0;
    cdng_usb_kthread_aff_ok    = 0u;
    cdng_usb_kthread_sched_ok  = 0u;
    cdng_bzero(cdng_irq216_saved_val, sizeof(cdng_irq216_saved_val));

    /* 1. Save & pin /proc/irq/216/smp_affinity -> "4\n" (CPU 2) */
    long rfd = cdng_sys4(CDNG_NR_OPENAT, CDNG_AT_FDCWD, (long)cdng_irq216_aff_path,
                         CDNG_O_RDONLY | CDNG_O_CLOEXEC, 0);
    if (rfd >= 0) {
        long nr = cdng_sys3(CDNG_NR_READ, rfd, (long)cdng_irq216_saved_val,
                            (long)(sizeof(cdng_irq216_saved_val) - 1u));
        (void)cdng_sys3(CDNG_NR_CLOSE, rfd, 0, 0);
        if (nr > 0) {
            cdng_irq216_saved_val[nr] = '\0';
            long wfd = cdng_sys4(CDNG_NR_OPENAT, CDNG_AT_FDCWD, (long)cdng_irq216_aff_path,
                                 CDNG_O_WRONLY | CDNG_O_CLOEXEC, 0);
            if (wfd >= 0) {
                static const char k_cpu2[2] = { '4', '\n' };
                long nw = cdng_sys3(CDNG_NR_WRITE, wfd, (long)k_cpu2, 2L);
                (void)cdng_sys3(CDNG_NR_CLOSE, wfd, 0, 0);
                if (nw > 0) cdng_irq216_saved_ok = 1u;
            }
        }
    }

    /* 2. Locate usb-storage kthread -> save & pin CPU 2 + SCHED_RR prio 4 */
    int32_t pid = cdng_find_usb_storage_pid();
    if (pid > 1) {
        cdng_usb_kthread_pid = pid;
        unsigned long old_mask = 0UL;
        if (cdng_sys3(CDNG_NR_SCHED_GETAFFINITY, (long)pid, (long)sizeof(old_mask), (long)&old_mask) >= 0) {
            unsigned long cpu2 = 0x4UL;
            if (cdng_sys3(CDNG_NR_SCHED_SETAFFINITY, (long)pid, (long)sizeof(cpu2), (long)&cpu2) == 0) {
                cdng_usb_kthread_saved_aff = old_mask;
                cdng_usb_kthread_aff_ok    = 1u;
            }
        }
        long old_pol = cdng_sys2(CDNG_NR_SCHED_GETSCHED, (long)pid, 0L);
        cdng_sched_param_t old_p;
        old_p.sched_priority = 0;
        if (old_pol >= 0 && cdng_sys2(CDNG_NR_SCHED_GETPARAM, (long)pid, (long)&old_p) == 0) {
            cdng_sched_param_t rr4;
            rr4.sched_priority = 4;
            if (cdng_sys3(CDNG_NR_SCHED_SETSCHED, (long)pid, CDNG_SCHED_RR, (long)&rr4) == 0) {
                cdng_usb_kthread_saved_pol   = (int32_t)old_pol;
                cdng_usb_kthread_saved_param = old_p;
                cdng_usb_kthread_sched_ok    = 1u;
            }
        }
    }
}

static void cdng_usb_ssd_perf_restore(void) {
    if (cdng_irq216_saved_ok) {
        size_t slen = 0u;
        while (slen + 1u < sizeof(cdng_irq216_saved_val) && cdng_irq216_saved_val[slen] != '\0') slen++;
        if (slen > 0u) {
            long wfd = cdng_sys4(CDNG_NR_OPENAT, CDNG_AT_FDCWD, (long)cdng_irq216_aff_path,
                                 CDNG_O_WRONLY | CDNG_O_CLOEXEC, 0);
            if (wfd >= 0) {
                (void)cdng_sys3(CDNG_NR_WRITE, wfd, (long)cdng_irq216_saved_val, (long)slen);
                (void)cdng_sys3(CDNG_NR_CLOSE, wfd, 0, 0);
            }
        }
        cdng_irq216_saved_ok = 0u;
    }
    if (cdng_usb_kthread_pid > 1) {
        if (cdng_usb_kthread_sched_ok) {
            (void)cdng_sys3(CDNG_NR_SCHED_SETSCHED, (long)cdng_usb_kthread_pid,
                            (long)cdng_usb_kthread_saved_pol, (long)&cdng_usb_kthread_saved_param);
            cdng_usb_kthread_sched_ok = 0u;
        }
        if (cdng_usb_kthread_aff_ok) {
            (void)cdng_sys3(CDNG_NR_SCHED_SETAFFINITY, (long)cdng_usb_kthread_pid,
                            (long)sizeof(cdng_usb_kthread_saved_aff), (long)&cdng_usb_kthread_saved_aff);
            cdng_usb_kthread_aff_ok = 0u;
        }
        cdng_usb_kthread_pid = 0;
    }
}

static int cdng_usb_ssd_ejected_for_slot(uint8_t slot) {
    uint8_t hdr[24];
    if (!cdng_read_prefix(cdng_usb_state_path, hdr, sizeof(hdr)))
        return 0;
    if (cdng_rd32(hdr + 0u) != CDNG_USB_SSD_STATE_MAGIC ||
        cdng_rd32(hdr + 4u) != CDNG_USB_SSD_STATE_VER)
        return 0;
    uint8_t usb_en    = hdr[0x10u];
    uint8_t usb_slot  = hdr[0x11u];
    uint8_t usb_state = hdr[0x13u];
    uint8_t online    = hdr[0x14u];
    uint8_t usb_flags = hdr[0x17u];
    if (usb_en != 0u && usb_slot == slot && online == 0u) {
        /* v6.57 Bug B2: Do NOT treat usb_en=1 && online=0 as ejected while usb_state is
         * OFF(0)/WAITING(1)/LINKING(2)/SUSPENDED(7) with internal card mounted. Only treat
         * as ejected on explicit EJECTING(4)/EJECTED(5), physical HW_DISCONNECTED (bit0),
         * or active disconnect ERROR(6) during live recording! */
        if (usb_state == CDNG_USB_SSD_STATE_EJECTING ||
            usb_state == CDNG_USB_SSD_STATE_EJECTED ||
            (usb_flags & CDNG_USB_SSD_FLAG_HW_DISCONN) != 0u)
            return 1;
        if (usb_state == CDNG_USB_SSD_STATE_ERROR &&
            __atomic_load_n(&cdng_rec_active, __ATOMIC_ACQUIRE) != 0u)
            return 1;
    }
    return 0;
}

/* Compact decimal & 8.3 clip path builders (zero duplicate udiv chains -> saves ~1 KiB RX!) */
__attribute__((noinline))
static uint32_t cdng_fmt_dec(char *out, uint32_t v, uint32_t digits) {
    for (uint32_t i = digits; i > 0u; i--) {
        out[i - 1u] = (char)('0' + (v % 10u));
        v /= 10u;
    }
    return digits;
}

static uint32_t cdng_fmt_str(char *dst, const char *src, uint32_t max_len) {
    uint32_t i = 0u;
    while (src[i] != '\0' && i < max_len) {
        dst[i] = src[i];
        i++;
    }
    return i;
}

/* v6.57 Bug B3: Strict FAT32 8.3-safe clip folder name ("CDNG0001".."CDNG9999", 8 chars) */
static void cdng_format_clip_name(char out[12], uint32_t idx) {
    uint32_t n = (idx % 9999u) + 1u;
    out[0] = 'C'; out[1] = 'D'; out[2] = 'N'; out[3] = 'G';
    (void)cdng_fmt_dec(out + 4u, n, 4u);
    out[8] = '\0';
}

__attribute__((noinline))
static uint32_t cdng_fmt_clip_dir(char *out, uint8_t slot, uint32_t clip_idx) {
    char drv = cdng_slot_drive(slot);
    if (!drv) return 0u;
    out[0] = drv;
    uint32_t p = 1u + cdng_fmt_str(out + 1u, ":/SONY_RAW/", 12u);
    cdng_format_clip_name(out + p, clip_idx);
    p += 8u;
    out[p] = '\0';
    return p;
}

/* v6.57 Bug B3: Strict FAT32 8.3-safe DNG frame path ("X:/SONY_RAW/CDNG0001/F0000001.DNG") */
static int cdng_format_frame_path(char out[64], uint8_t slot, uint32_t clip_idx, uint32_t frame_1based) {
    uint32_t p = cdng_fmt_clip_dir(out, slot, clip_idx);
    if (p == 0u) return 0;
    out[p++] = '/';
    out[p++] = 'F';
    p += cdng_fmt_dec(out + p, frame_1based % 10000000u, 7u);
    p += cdng_fmt_str(out + p, ".DNG", 5u);
    out[p] = '\0';
    return 1;
}

/* 8.3-safe .SRAW v3 basename & path formatters:
 *   part 0 -> "X:/SONY_RAW/CDNG0001/C0001.SRAW"
 *   part k -> "X:/SONY_RAW/CDNG0001/C0001_01.SRAW", "C0001_02.SRAW", ...
 *   companion WAV / gcsv -> "X:/SONY_RAW/CDNG0001/C0001.WAV", "C0001.gcsv" (or .GCV on FAT32) */
static void cdng_format_sraw_stem(char out[12], uint32_t clip_idx) {
    uint32_t n = (clip_idx % 9999u) + 1u;
    out[0] = 'C';
    (void)cdng_fmt_dec(out + 1u, n, 4u);
    out[5] = '\0';
}

static int cdng_format_sraw_path(char out[64], uint8_t slot, uint32_t clip_idx, uint32_t part_idx) {
    uint32_t p = cdng_fmt_clip_dir(out, slot, clip_idx);
    if (p == 0u) return 0;
    out[p++] = '/';
    cdng_format_sraw_stem(out + p, clip_idx);
    p += 5u;
    if (part_idx > 0u) {
        out[p++] = '_';
        p += cdng_fmt_dec(out + p, part_idx % 100u, 2u);
    }
    p += cdng_fmt_str(out + p, ".SRAW", 6u);
    out[p] = '\0';
    return 1;
}

static int cdng_format_sraw_sidecar_path(char out[64], uint8_t slot, uint32_t clip_idx, const char *ext) {
    if (!ext) return 0;
    uint32_t p = cdng_fmt_clip_dir(out, slot, clip_idx);
    if (p == 0u) return 0;
    out[p++] = '/';
    cdng_format_sraw_stem(out + p, clip_idx);
    p += 5u;
    p += cdng_fmt_str(out + p, ext, 63u - p);
    out[p] = '\0';
    return 1;
}

static int cdng_format_sidecar_path(char out[64], uint8_t slot, uint32_t clip_idx, const char *ext) {
    if (!ext) return 0;
    uint32_t p = cdng_fmt_clip_dir(out, slot, clip_idx);
    if (p == 0u) return 0;
    out[p++] = '/';
    cdng_format_clip_name(out + p, clip_idx);
    p += 8u;
    p += cdng_fmt_str(out + p, ext, 63u - p);
    out[p] = '\0';
    return 1;
}

static int cdng_publish_state_copy(cdng_ap_state_t *out_copy, int force_idle) {
    int locked = 0;
    for (uint32_t spin = 0u; spin < 2000u; spin++) {
        if (__atomic_exchange_n(&cdng_state_lock, 1u, __ATOMIC_ACQUIRE) == 0u) {
            locked = 1;
            break;
        }
    }
    if (!locked) return 0;

    cdng_ap_state_t *st = &cdng_state_buf;
    cdng_bzero(st, sizeof(*st));
    st->magic     = CDNG_AP_STATE_MAGIC;
    st->version   = CDNG_AP_STATE_VERSION;
    st->state_seq = ++cdng_state_seq;
    uint32_t m_en = __atomic_load_n(&cdng_menu_enabled, __ATOMIC_ACQUIRE);
    st->enabled   = (uint8_t)((m_en != 0u) ? 1u : (cdng_cfg.mode != CDNG_MODE_OFF ? 1u : 0u));

    uint32_t rec_live = (!force_idle &&
                         (__atomic_load_n(&cdng_rec_active, __ATOMIC_ACQUIRE) ||
                          __atomic_load_n(&cdng_rec_thread_alive, __ATOMIC_ACQUIRE))) ? 1u : 0u;
    uint32_t rstate = __atomic_load_n(&cdng_rec_state_val, __ATOMIC_ACQUIRE);
    if (rstate == CDNG_REC_ERROR || (!force_idle && rstate == CDNG_REC_STOPPING)) {
        st->rec_state = (uint8_t)rstate;
    } else if (!force_idle && __atomic_load_n(&cdng_rec_active, __ATOMIC_ACQUIRE)) {
        st->rec_state = CDNG_REC_ACTIVE;
    } else if (st->enabled) {
        st->rec_state = CDNG_REC_ARMED;
    } else {
        st->rec_state = CDNG_REC_IDLE;
    }
    uint8_t rep_slot = rec_live ? (cdng_active_slot & 1u)
                                : (cdng_has_finished_clip ? (cdng_last_finished_slot & 1u)
                                                          : (cdng_cfg.target_slot & 1u));
    st->bit_shift        = cdng_cfg.bit_shift;
    st->target_slot      = rep_slot;
    st->out_width        = cdng_cfg.out_width ? cdng_cfg.out_width : CDNG_OUT_W_23K;
    st->out_height       = cdng_cfg.out_height ? cdng_cfg.out_height : CDNG_OUT_H_23K;
    uint32_t fnum = 25000u, fden = 1000u;
    cdng_fps_from_code(cdng_cfg.fps_code, &fnum, &fden);
    st->fps_num          = fnum;
    st->fps_den          = fden;
    /* Fix #6: When idle (Playback/Menu/post-stop), report cdng_last_finished_clip_idx so clip_dir
     * never jumps ahead to the next unused clip folder! */
    uint32_t rep_clip_idx = (!rec_live && cdng_has_finished_clip)
                                ? cdng_last_finished_clip_idx : cdng_clip_idx;
    st->clip_index       = rep_clip_idx + 1u;
    st->frames_written   = __atomic_load_n(&cdng_frames_written, __ATOMIC_ACQUIRE);
    st->frames_dropped   = __atomic_load_n(&cdng_frames_dropped, __ATOMIC_ACQUIRE);
    st->dma_errors       = __atomic_load_n(&cdng_dma_errors, __ATOMIC_ACQUIRE);
    st->io_errors        = __atomic_load_n(&cdng_io_errors, __ATOMIC_ACQUIRE);
    st->last_cp_seq      = cdng_last_frame_seq;
    st->avg_dma_us       = cdng_dma_us_cnt ? (uint32_t)(cdng_dma_us_sum / cdng_dma_us_cnt) : 0u;
    st->avg_pack_us      = cdng_pack_us_cnt ? (uint32_t)(cdng_pack_us_sum / cdng_pack_us_cnt) : 0u;
    st->avg_write_us     = cdng_write_us_cnt ? (uint32_t)(cdng_write_us_sum / cdng_write_us_cnt) : 0u;
    st->last_errno       = __atomic_load_n(&cdng_last_errno, __ATOMIC_ACQUIRE);
    st->ap_dmm_phys_lo   = (uint32_t)(cdng_ap_phys & 0xFFFFFFFFu);
    st->ap_dmm_phys_hi   = (uint32_t)(cdng_ap_phys >> 32);
    st->ap_dmm_cap_bytes = cdng_ap_phys ? cdng_ap_cap_bytes : 0u;

    st->cp_ring_magic       = cdng_diag_cp_ring_magic;
    st->cp_mode             = cdng_diag_cp_mode;
    st->cp_head_seq         = cdng_diag_cp_head_seq;
    st->cp_drop_count       = cdng_diag_cp_drop_count;
    st->cp_sel_override_cnt = cdng_diag_cp_sel_ov_cnt;
    st->cp_dmm_promote_cnt  = cdng_diag_cp_dmm_prom_cnt;
    st->cp_last_memid_in    = cdng_diag_cp_memid_in;
    st->cp_last_memid_out   = cdng_diag_cp_memid_out;
    st->cp_last_enc_type    = cdng_diag_cp_enc_type;
    st->cp_flags            = cdng_diag_cp_flags;
    st->last_phys_lo        = cdng_diag_last_phys_lo;
    st->last_phys_hi        = cdng_diag_last_phys_hi;
    st->last_buf_size       = cdng_diag_last_buf_size;
    st->last_canvas_w       = cdng_diag_last_canvas_w;
    st->last_canvas_h       = cdng_diag_last_canvas_h;
    st->dma_ring_reads      = cdng_diag_dma_ring_reads;
    st->ring_magic_miss     = cdng_diag_ring_magic_miss;
    uint64_t start_ms = __atomic_load_n(&cdng_rec_start_ms, __ATOMIC_ACQUIRE);
    if (__atomic_load_n(&cdng_rec_active, __ATOMIC_ACQUIRE) && start_ms != 0u) {
        uint64_t now = cdng_monotonic_ms();
        if (now >= start_ms) {
            cdng_diag_rec_elapsed_ms = (uint32_t)(now - start_ms);
        }
    }
    st->rec_elapsed_ms      = cdng_diag_rec_elapsed_ms;
    st->warmup_skips        = cdng_diag_warmup_skips;
    st->cp_hook3_calls      = cdng_diag_cp_hook3_calls;
    st->cp_hook3_rej_mask   = cdng_diag_cp_hook3_rej_mask;
    st->cp_hook3_diag       = cdng_diag_cp_hook3_diag;
    st->cp_hook3_last_wh    = cdng_diag_cp_hook3_last_wh;
    st->cp_hook3_phys_lo    = cdng_diag_cp_hook3_phys_lo;
    st->cp_hook3_phys_hi    = cdng_diag_cp_hook3_phys_hi;
    st->cp_hook3_buf_sz     = cdng_diag_cp_hook3_buf_sz;
    st->cp_hook3_pub_ok     = cdng_diag_cp_hook3_pub_ok;
    cdng_audio_get_telemetry(&st->audio_bytes_written, &st->audio_packets,
                             &st->audio_drops, &st->audio_discont, &st->audio_status);
    st->avg_llc_prep_us  = 0u;
    st->avg_llc_hw_us    = 0u;
    st->avg_llc_copy_us  = cdng_llc_copy_us_cnt ? (uint32_t)(cdng_llc_copy_us_sum / cdng_llc_copy_us_cnt) : 0u;
    st->session_compress = cdng_session_compress;
    st->session_res_id   = cdng_session_res_id;
    st->sraw_part_idx    = (uint8_t)__atomic_load_n(&cdng_sraw_part_idx, __ATOMIC_ACQUIRE);
    st->pg_mode_active   = (cdng_fsys_pg_drv != 0u || cdng_diag_pg_used != 0u) ? 1u : 0u;
    st->fence_discards   = cdng_diag_fence_discards;
    st->dng_pin_used     = cdng_diag_dng_pin_used;
    st->wring_slots      = cdng_diag_wring_slots;

    char clip[12];
    cdng_format_clip_name(clip, rep_clip_idx);
    char drv = cdng_slot_drive(rep_slot);
    if (!drv) drv = (rep_slot == 1u) ? 'B' : 'A';
    st->clip_dir[0] = drv;
    uint32_t cp = 1u + cdng_fmt_str(st->clip_dir + 1u, ":/SONY_RAW/", 12u);
    for (uint32_t i = 0u; clip[i] && cp + i < sizeof(st->clip_dir) - 1u; i++) {
        st->clip_dir[cp + i] = clip[i];
    }
    (void)cdng_write_atomic(cdng_state_tmp, cdng_state_path, 0, st, sizeof(*st));
    if (out_copy) {
        cdng_bcopy(out_copy, st, sizeof(*st));
    }
    __atomic_store_n(&cdng_state_lock, 0u, __ATOMIC_RELEASE);
    return 1;
}

static void cdng_publish_state(void) {
    (void)cdng_publish_state_copy(0, 0);
}

/* ============================================================================
 * 1. Exact CMD 0x4000 'CDNG' 20B/12B CP IPC (v6.54 True 50p/60p Arming!)
 * ============================================================================ */
static int cdng_cp_rpc(uint8_t op, uint32_t arg, uint32_t *out_val) {
    if (!__atomic_load_n(&cdng_cp_ready, __ATOMIC_ACQUIRE))
        return 0;

    uint32_t val = 0u;
    if (!ap_util_cp_rpc(&cdng_ap_seq, CDNG_IPC_TAG24, op, arg, CDNG_IPC_MAGIC, 1, &val))
        return 0;
    if (out_val) *out_val = val;
    cdng_last_cp_val = val;
    return 1;
}

static int cdng_push_cfg_to_cp(const cdng_cfg_file_t *c) {
    uint32_t val = 0u;
    uint32_t hfr = (c->mode != CDNG_MODE_OFF && cdng_fps_is_high_fr(c->fps_id, c->fps_code)) ? 1u : 0u;
    uint32_t arg = (uint32_t)c->mode | ((uint32_t)c->memid_override << 8);
    /* v6.54 Fix #3: Arm CP FORCER #2 (0x00a1e628) whenever target FPS is 50p or 60p
     * across ALL resolutions, and NEVER for 24p/25p/30p or OFF! */
    if (hfr != 0u) {
        arg |= CDNG_CFG_ARG_HIGH_FR;
    }
    if (cdng_cp_rpc(CDNG_IPC_OP_SET_CONFIG, arg, &val) && val == CDNG_IPC_OK) {
        __atomic_store_n(&cdng_cp_armed_mode,    (uint32_t)c->mode,           __ATOMIC_RELEASE);
        __atomic_store_n(&cdng_cp_armed_memid,   (uint32_t)c->memid_override, __ATOMIC_RELEASE);
        __atomic_store_n(&cdng_cp_armed_high_fr, hfr,                         __ATOMIC_RELEASE);
        __atomic_store_n(&cdng_cp_armed_live,    (c->mode != CDNG_MODE_OFF) ? 1u : 0u, __ATOMIC_RELEASE);
        return 1;
    }
    return 0;
}

static int cdng_disarm_cp_only(void) {
    uint32_t val   = 0u;
    uint32_t mode  = __atomic_load_n(&cdng_cp_armed_mode,    __ATOMIC_ACQUIRE);
    uint32_t memid = __atomic_load_n(&cdng_cp_armed_memid,   __ATOMIC_ACQUIRE);
    uint32_t hfr   = __atomic_load_n(&cdng_cp_armed_high_fr, __ATOMIC_ACQUIRE);
    /* v6.59 Fix #3a: Two-step disarm for 50p/60p DNG/LLC (ARM_RAW15 + HIGH_FR):
     *   1) Step CP down 50p/60p -> 25p/30p while keeping ARM_RAW15 (RAW16).
     *   2) Sleep 80 ms (8 x 10 ms slices, breaking early on STR suspend) for in-flight drain.
     *   3) Send SET_CONFIG(OFF) to transition cleanly back to stock RDC6.
     * 24/25/30p and PASSIVE_TAP (RDC6) keep single-step SET_CONFIG(OFF) with zero delay! */
    if (mode == CDNG_MODE_ARM_RAW15 && hfr != 0u &&
        !__atomic_load_n(&cdng_suspended, __ATOMIC_ACQUIRE)) {
        uint32_t step1_arg = (uint32_t)CDNG_MODE_ARM_RAW15 | ((memid & 0xFFFFu) << 8);
        if (cdng_cp_rpc(CDNG_IPC_OP_SET_CONFIG, step1_arg, &val) && val == CDNG_IPC_OK) {
            __atomic_store_n(&cdng_cp_armed_high_fr, 0u, __ATOMIC_RELEASE);
            for (uint32_t sl = 0u; sl < 8u; sl++) {
                if (__atomic_load_n(&cdng_suspended, __ATOMIC_ACQUIRE))
                    break;
                cdng_sleep_ns(10000000L);
            }
        }
    }
    if (cdng_cp_rpc(CDNG_IPC_OP_SET_CONFIG, (uint32_t)CDNG_MODE_OFF, &val) && val == CDNG_IPC_OK) {
        __atomic_store_n(&cdng_cp_armed_mode,    0u, __ATOMIC_RELEASE);
        __atomic_store_n(&cdng_cp_armed_memid,   0u, __ATOMIC_RELEASE);
        __atomic_store_n(&cdng_cp_armed_high_fr, 0u, __ATOMIC_RELEASE);
        __atomic_store_n(&cdng_cp_armed_live,    0u, __ATOMIC_RELEASE);
        return 1;
    }
    return 0;
}

/* ============================================================================
 * 1b. Lock-Free EXIF/Lens/Body/Exposure/RTC Seqlock (UI-Thread Writer, 3 EXIF Fixes!)
 * ============================================================================ */
static void cdng_copy_vol_str(char *dst, size_t dst_cap, const volatile char *src, size_t max_src) {
    if (!dst || dst_cap == 0u) return;
    dst[0] = '\0';
    if (!src) return;
    size_t lim = (dst_cap - 1u < max_src) ? (dst_cap - 1u) : max_src;
    size_t n = 0u;
    while (n < lim) {
        char c = src[n];
        if (c == '\0') break;
        dst[n++] = c;
    }
    while (n > 0u && (dst[n - 1u] == ' ' || dst[n - 1u] == '\t' ||
                      dst[n - 1u] == '\r' || dst[n - 1u] == '\n')) {
        n--;
    }
    dst[n] = '\0';
}

/* v6.54 EXIF Fix #3: Exact Sony 0x02e2e5f8 formatter (bswap32(v) & 0x0FFFFFFF -> 7-char uppercase hex/BCD) */
static void cdng_fmt_u32_serial(char out[16], uint32_t v) {
    uint32_t sw = __builtin_bswap32(v) & 0x0FFFFFFFu;
    if (sw == 0u) {
        out[0] = '\0';
        return;
    }
    static const char k_hex[16] = "0123456789ABCDEF";
    for (uint32_t i = 0u; i < 7u; i++) {
        uint32_t shift = (6u - i) * 4u;
        out[i] = k_hex[(sw >> shift) & 0x0Fu];
    }
    out[7] = '\0';
}

static const uint32_t k_cdng_iso_table[41] = {
    40u, 50u, 64u, 80u, 100u, 125u, 160u, 200u, 250u, 320u,
    400u, 500u, 640u, 800u, 1000u, 1250u, 1600u, 2000u, 2500u, 3200u,
    4000u, 5000u, 6400u, 8000u, 10000u, 12800u, 16000u, 20000u, 25600u, 32000u,
    40000u, 51200u, 64000u, 80000u, 102400u, 128000u, 160000u, 204800u, 256000u, 320000u,
    409600u
};

static const int8_t k_cdng_ev10[41] = {
    -50, -47, -45, -43, -40, -37, -35, -33, -30, -27,
    -25, -23, -20, -17, -15, -13, -10,  -7,  -5,  -3,
      0,   3,   5,   7,  10,  13,  15,  17,  20,  23,
     25,  27,  30,  33,  35,  37,  40,  43,  45,  47,
     50
};

static uint16_t cdng_compute_fl_35mm(uint32_t fl_num, uint32_t fl_den, uint32_t res_id) {
    if (fl_num == 0u || fl_den == 0u) return 0u;
    /* Exact 35mm-equivalent from live fl_num/fl_den:
     *   - S35 4.6K 16:9 (Super 35mm): 1.5x (num*3 / (den*2))
     *   - 5.8K 1.2x     (1.2x crop):  1.2x (num*6 / (den*5))
     *   - 2.3K / 3.5K OG / 7K FF / 7K OG (Full Frame): 1.0x */
    uint64_t num = (uint64_t)fl_num;
    uint64_t den = (uint64_t)fl_den;
    if (res_id == CDNG_RES_S35_46K)      { num *= 3ULL; den *= 2ULL; }
    else if (res_id == CDNG_RES_58K_12X) { num *= 6ULL; den *= 5ULL; }
    uint64_t rnd = (num + (den >> 1)) / den;
    return (rnd > 0u && rnd <= 65535u) ? (uint16_t)rnd : 0u;
}

static void cdng_meta_capture_ui(int full_static) {
    cdng_exif_meta_t m;
    if (full_static) {
        cdng_bzero(&m, sizeof(m));
        /* Call RTC 0x03797330 STRICTLY OUTSIDE native_model_enter/leave! */
        if (__atomic_load_n(&cdng_cp_ready, __ATOMIC_ACQUIRE) &&
            !__atomic_load_n(&cdng_suspended, __ATOMIC_ACQUIRE)) {
            cdng_rtc_dt_t dt;
            cdng_rtc_tz_t tz;
            cdng_bzero(&dt, sizeof(dt));
            cdng_bzero(&tz, sizeof(tz));
            if (native_rtc_get_datetime(&dt, &tz) == 0 &&
                dt.year >= 2000u && dt.year <= 2099u &&
                dt.month >= 1u && dt.month <= 12u &&
                dt.day >= 1u && dt.day <= 31u &&
                dt.hour <= 23u && dt.minute <= 59u && dt.second <= 59u) {
                m.mono_anchor_us   = cdng_monotonic_us();
                m.rtc_year         = dt.year;
                m.rtc_month        = dt.month;
                m.rtc_day          = dt.day;
                m.rtc_hour         = dt.hour;
                m.rtc_minute       = dt.minute;
                m.rtc_second       = dt.second;
                int32_t tot_min    = (int32_t)tz.tz_min + (int32_t)tz.dst_min;
                if (tot_min < -720) tot_min = -720;
                if (tot_min > 840)  tot_min = 840;
                m.rtc_tz_total_min = (int16_t)tot_min;
                m.rtc_valid        = 1u;
            }
        }
    } else {
        cdng_bcopy(&m, &cdng_meta_ui_shadow, sizeof(m));
    }

    uint32_t cur_res = cdng_active_res_id();

    uint64_t guard[2];
    guard[0] = 0u;
    guard[1] = 0u;
    native_model_enter(guard);

    if (full_static) {
        const volatile uint32_t *sn_p = native_serial_number_get();
        uint32_t sn = sn_p ? *sn_p : 0u;
        m.body_serial_u32 = sn;
        cdng_fmt_u32_serial(m.body_serial, sn);
    }

    uint32_t linfo = native_lens_info_q5_get();
    const volatile uint8_t  *ien_p = native_interch_fl_en_get();
    const volatile uint16_t *ifl_p = native_interch_fl_get();
    uint8_t  ien = ien_p ? *ien_p : 0u;
    uint16_t ifl = ifl_p ? *ifl_p : 0u;

    if (linfo == 0u) {
        m.lens_attached   = 0u;
        m.lens_model[0]   = '\0';
        m.lens_make[0]    = '\0';
        m.lens_serial[0]  = '\0';
        m.fno_x100        = 0u;
        m.fno_min_x100    = 0u;
        m.lens_spec_valid = 0u;
        m.fl_min_num      = 0u; m.fl_min_den = 0u;
        m.fl_max_num      = 0u; m.fl_max_den = 0u;
        m.fl_num          = 0u; m.fl_den     = 0u;
        m.fl_35mm         = 0u;
        if (ien != 0u && ifl > 0u && ifl <= 2000u) {
            m.fl_num  = (uint32_t)ifl;
            m.fl_den  = 1u;
            m.fl_35mm = cdng_compute_fl_35mm(m.fl_num, m.fl_den, cur_res);
        }
    } else {
        m.lens_attached = 1u;
        if (full_static || m.lens_model[0] == '\0') {
            cdng_copy_vol_str(m.lens_model, sizeof(m.lens_model), native_cur_lens_name_get(), 64u);
            if (m.lens_model[0] == '\0') {
                cdng_copy_vol_str(m.lens_model, sizeof(m.lens_model), native_pro_lens_name_get(), 65u);
            }
            cdng_copy_vol_str(m.lens_make, sizeof(m.lens_make), native_pro_lens_maker_get(), 15u);
            if (m.lens_make[0] == '\0' && m.lens_model[0] != '\0') {
                const char *lm = m.lens_model;
                if ((lm[0] == 'F' && lm[1] == 'E' && lm[2] == ' ') ||
                    (lm[0] == 'E' && lm[1] == ' ') ||
                    (lm[0] == 'D' && lm[1] == 'T' && lm[2] == ' ') ||
                    (lm[0] == 'S' && lm[1] == 'E' && lm[2] == 'L')) {
                    m.lens_make[0] = 'S'; m.lens_make[1] = 'o';
                    m.lens_make[2] = 'n'; m.lens_make[3] = 'y'; m.lens_make[4] = '\0';
                }
            }
            cdng_copy_vol_str(m.lens_serial, sizeof(m.lens_serial), native_cur_lens_serial_get(), 14u);
            if (m.lens_serial[0] == '\0') {
                cdng_copy_vol_str(m.lens_serial, sizeof(m.lens_serial), native_pro_lens_serial_get(), 15u);
            }
            const volatile uint16_t *fmin_p = native_fno_min_get();
            uint16_t fmin = fmin_p ? *fmin_p : 0u;
            m.fno_min_x100 = (fmin >= 50u && fmin <= 6400u) ? fmin : 0u;
        }

        const volatile uint32_t *znum_p = native_zoom_fl_num_get();
        const volatile uint32_t *zden_p = native_zoom_fl_den_get();
        const volatile uint32_t *zcur_p = native_zoom_fl_cur_get();
        uint32_t znum = znum_p ? *znum_p : 0u;
        uint32_t zden = zden_p ? *zden_p : 0u;
        uint32_t zcur = zcur_p ? *zcur_p : 0u;
        if (znum > 0u && zden > 0u) {
            m.fl_num = znum;
            m.fl_den = zden;
        } else if (zcur > 0u && zcur <= 2000u) {
            m.fl_num = zcur;
            m.fl_den = 1u;
        } else if (ien != 0u && ifl > 0u && ifl <= 2000u) {
            m.fl_num = (uint32_t)ifl;
            m.fl_den = 1u;
        } else {
            m.fl_num = 0u;
            m.fl_den = 0u;
        }

        /* v6.54 EXIF Fix #2: Always compute FocalLengthIn35mmFilm directly from fl_num/fl_den * crop! */
        m.fl_35mm = cdng_compute_fl_35mm(m.fl_num, m.fl_den, cur_res);

        /* v6.54 EXIF Fix #1: LensSpecification / LensInfo uses zden (10u) for 0.1mm zoom_fl_min/max! */
        if (full_static || !m.lens_spec_valid) {
            const volatile uint32_t *zmin_p = native_zoom_fl_min_get();
            const volatile uint32_t *zmax_p = native_zoom_fl_max_get();
            uint32_t zmin = zmin_p ? *zmin_p : 0u;
            uint32_t zmax = zmax_p ? *zmax_p : 0u;
            uint32_t spec_den = (zden > 0u) ? zden : 10u;
            if (zmin == 0u || zmax == 0u) {
                const volatile uint16_t *pw_p = native_pro_fl_wide_get();
                const volatile uint16_t *pt_p = native_pro_fl_tele_get();
                uint16_t pw = pw_p ? *pw_p : 0u;
                uint16_t pt = pt_p ? *pt_p : 0u;
                if (pw > 0u && pt > 0u) {
                    zmin = pw;
                    zmax = pt;
                    spec_den = 1u; /* pro_fl_wide/tele are whole mm uint16 */
                }
            }
            if (zmin > 0u && zmax > 0u) {
                if (zmin > zmax) { uint32_t tmp = zmin; zmin = zmax; zmax = tmp; }
                m.fl_min_num = zmin; m.fl_min_den = spec_den;
                m.fl_max_num = zmax; m.fl_max_den = spec_den;
                m.lens_spec_valid = 1u;
            } else if (m.fl_num > 0u && m.fl_den > 0u) {
                m.fl_min_num = m.fl_num; m.fl_min_den = m.fl_den;
                m.fl_max_num = m.fl_num; m.fl_max_den = m.fl_den;
                m.lens_spec_valid = 1u;
            } else {
                m.lens_spec_valid = 0u;
            }
        }

        const volatile uint16_t *fno_p = native_fno_get();
        uint16_t fno = fno_p ? *fno_p : 0u;
        m.fno_x100 = (fno >= 50u && fno <= 9900u) ? fno : 0u;
    }

    const volatile cdng_shutter_speed_t *ss_p = native_shutter_speed_get();
    if (ss_p && ss_p->num > 0u && ss_p->den > 0u && ss_p->num != 65535u) {
        m.exp_time_num = ss_p->num;
        m.exp_time_den = ss_p->den;
    } else {
        m.exp_time_num = 0u;
        m.exp_time_den = 0u;
    }

    const volatile uint32_t *aiso_p = native_act_iso_get();
    const volatile uint32_t *siso_p = native_set_iso_get();
    uint32_t iso_idx = aiso_p ? *aiso_p : 0u;
    if (iso_idx < 1u || iso_idx > 41u) {
        iso_idx = siso_p ? *siso_p : 0u;
    }
    m.iso = (iso_idx >= 1u && iso_idx <= 41u) ? k_cdng_iso_table[iso_idx - 1u] : 0u;

    const volatile uint32_t *ev_p = native_exp_comp_get();
    uint32_t ev_idx = ev_p ? *ev_p : 0xFFFFFFFFu;
    if (ev_idx <= 40u) {
        m.ev_bias_x10   = (int16_t)k_cdng_ev10[ev_idx];
        m.ev_bias_valid = 1u;
    } else {
        m.ev_bias_x10   = 0;
        m.ev_bias_valid = 0u;
    }

    const volatile uint32_t *em_p = native_exposure_mode();
    uint32_t em = em_p ? *em_p : 0xFFFFFFFFu;
    if (em == 0u || em == 1u || em == 5u || em == 6u || em == 10u || em == 11u || em == 15u) {
        m.exp_program = 2u; m.exp_mode = 0u; m.exp_mode_valid = 1u;
    } else if (em == 2u || em == 7u || em == 12u) {
        m.exp_program = 3u; m.exp_mode = 0u; m.exp_mode_valid = 1u;
    } else if (em == 3u || em == 8u || em == 13u) {
        m.exp_program = 4u; m.exp_mode = 0u; m.exp_mode_valid = 1u;
    } else if (em == 4u || em == 9u || em == 14u) {
        m.exp_program = 1u; m.exp_mode = 1u; m.exp_mode_valid = 1u;
    } else {
        m.exp_program = 0u; m.exp_mode = 0u; m.exp_mode_valid = 0u;
    }

    const volatile uint32_t *met_p = native_metering_get();
    uint32_t met = met_p ? *met_p : 0xFFFFFFFFu;
    if (met == 0u)      { m.metering_mode = 5u;   m.metering_valid = 1u; }
    else if (met == 1u) { m.metering_mode = 2u;   m.metering_valid = 1u; }
    else if (met == 2u) { m.metering_mode = 3u;   m.metering_valid = 1u; }
    else if (met == 3u) { m.metering_mode = 1u;   m.metering_valid = 1u; }
    else if (met == 4u) { m.metering_mode = 255u; m.metering_valid = 1u; }
    else                { m.metering_mode = 0u;   m.metering_valid = 0u; }

    const volatile uint32_t *wb_p = native_wb_mode_get();
    uint32_t wb = wb_p ? *wb_p : 0xFFFFFFFFu;
    if (wb <= 15u) {
        m.wb_mode  = (wb == 0u || wb == 10u) ? 0u : 1u;
        m.wb_valid = 1u;
    } else {
        m.wb_mode  = 0u;
        m.wb_valid = 0u;
    }
    const volatile uint32_t *wbk_p = native_act_wb_k_get();
    uint32_t wbk = wbk_p ? *wbk_p : 0u;
    m.wb_kelvin = (wbk >= 2000u && wbk <= 15000u) ? wbk : 0u;

    native_model_leave(guard);

    cdng_bcopy(&cdng_meta_ui_shadow, &m, sizeof(m));
    uint32_t s = __atomic_load_n(&cdng_meta_seqlock.seq, __ATOMIC_RELAXED);
    __atomic_store_n(&cdng_meta_seqlock.seq, s + 1u, __ATOMIC_RELEASE);
    __atomic_thread_fence(__ATOMIC_RELEASE);
    cdng_bcopy(&cdng_meta_seqlock.data, &m, sizeof(m));
    __atomic_store_n(&cdng_meta_seqlock.seq, s + 2u, __ATOMIC_RELEASE);
}

static int cdng_meta_read_seqlock(cdng_exif_meta_t *out) {
    cdng_exif_meta_t tmp;
    for (uint32_t tries = 0u; tries < 8u; tries++) {
        uint32_t s1 = __atomic_load_n(&cdng_meta_seqlock.seq, __ATOMIC_ACQUIRE);
        if ((s1 & 1u) != 0u) continue;
        if (s1 == 0u) return 0;
        cdng_bcopy(&tmp, &cdng_meta_seqlock.data, sizeof(tmp));
        __atomic_thread_fence(__ATOMIC_ACQUIRE);
        uint32_t s2 = __atomic_load_n(&cdng_meta_seqlock.seq, __ATOMIC_ACQUIRE);
        if (s1 == s2) {
            cdng_bcopy(out, &tmp, sizeof(*out));
            return 1;
        }
    }
    return 0;
}

/* ============================================================================
 * 2. AP DMM (OSAL UIPC 0x81123 96 MiB -> 0x0684 40 MiB -> 0x0192 20 MiB -> libsencore)
 *    + /dev/pcidma + MemAvailable-Capped Write Ring
 * ============================================================================ */
static uint64_t cdng_read_mem_available_bytes(void) {
    long fd = cdng_sys4(CDNG_NR_OPENAT, CDNG_AT_FDCWD, (long)cdng_proc_meminfo,
                        CDNG_O_RDONLY | CDNG_O_CLOEXEC, 0);
    if (fd < 0)
        return (uint64_t)CDNG_MEM_FALLBACK_BYTES;
    char buf[1024];
    size_t got = 0u;
    while (got + 1u < sizeof(buf)) {
        long r = cdng_sys3(CDNG_NR_READ, fd, (long)(buf + got), (long)(sizeof(buf) - 1u - got));
        if (r <= 0) break;
        got += (size_t)r;
    }
    (void)cdng_sys3(CDNG_NR_CLOSE, fd, 0, 0);
    buf[got] = '\0';

    static const char key[] = "MemAvailable:";
    const size_t key_len = sizeof(key) - 1u;
    for (size_t i = 0u; i + key_len < got; i++) {
        if (i != 0u && buf[i - 1u] != '\n')
            continue;
        size_t j = 0u;
        while (j < key_len && buf[i + j] == key[j]) j++;
        if (j != key_len)
            continue;
        size_t p = i + key_len;
        while (p < got && (buf[p] == ' ' || buf[p] == '\t')) p++;
        uint64_t kb = 0u;
        int any = 0;
        while (p < got && buf[p] >= '0' && buf[p] <= '9') {
            if (kb < 0x10000000ULL) {
                kb = kb * 10u + (uint64_t)(buf[p] - '0');
            }
            any = 1;
            p++;
        }
        if (any && kb > 0u)
            return kb * 1024u;
        break;
    }
    return (uint64_t)CDNG_MEM_FALLBACK_BYTES;
}

static void cdng_wring_free(void) {
    if (cdng_wring_base && cdng_wring_len > 0u) {
        (void)cdng_sys3(CDNG_NR_MUNMAP, (long)cdng_wring_base, (long)cdng_wring_len, 0);
    }
    cdng_wring_base        = 0;
    cdng_wring_len         = 0u;
    cdng_wring_slot_stride = 0u;
    cdng_wring_slots       = 0u;
    for (uint32_t i = 0u; i < CDNG_WRING_MAX_SLOTS; i++) {
        cdng_wring_zero_from[i] = 0u;
        cdng_wring_zero_to[i]   = 0u;
    }
    __atomic_store_n(&cdng_wring_head, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&cdng_wring_tail, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&cdng_wring_eos, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&cdng_wring_abort, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&cdng_wring_fatal, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&cdng_wring_consec_err, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&cdng_writer_active, 0u, __ATOMIC_RELEASE);
}

static size_t cdng_wring_slot_bytes_for(uint32_t out_w, uint32_t out_h, uint8_t comp_mode) {
    if (comp_mode == CDNG_COMPRESS_RDC6) {
        /* Exact RDC6 1.0 B/px canvas per A7M4 resolution (maximizes wring slot depth:
         * 2.3K 3.01M->27, 3.5K OG 7.89M->10, 4.6K 11.96M->6, 5.8K 18.30M->4, 7K FF 26.61M->3, 7K OG 31.50M->2!) */
        size_t rw = 0u, rh = 0u;
        if (out_w == CDNG_OUT_W_23K && out_h == CDNG_OUT_H_23K)           { rw = 2368u; rh = 1322u; }
        else if (out_w == CDNG_OUT_W_35K && out_h == CDNG_OUT_H_35K)      { rw = 3520u; rh = 2344u; }
        else if (out_w == CDNG_OUT_W_S35_46K && out_h == CDNG_OUT_H_S35_46K) { rw = 4736u; rh = 2644u; }
        else if (out_w == CDNG_OUT_W_58K_12X && out_h == CDNG_OUT_H_58K_12X) { rw = 5888u; rh = 3256u; }
        else if (out_w == CDNG_OUT_W_7K_FF && out_h == CDNG_OUT_H_7K_FF)  { rw = 7040u; rh = 3960u; }
        else if (out_w == CDNG_OUT_W_7K_OG && out_h == CDNG_OUT_H_7K_OG)  { rw = 7040u; rh = 4688u; }
        else {
            rw = ((size_t)out_w + 191u) & ~(size_t)63u;
            rh = ((size_t)out_h + 32u + 1u) & ~(size_t)1u;
        }
        size_t est = rw * rh;
        if (est > (34u * 1024u * 1024u)) est = (34u * 1024u * 1024u);
        return (size_t)CDNG_SRAW_FRM3_BYTES + est +
               (size_t)CDNG_SRAW_GYRO_HEADROOM + (size_t)CDNG_SRAW_PAGE_ALIGN_PAD;
    }
    size_t uncomp_tot = cdng_total_file_bytes(out_w, out_h);
    if (uncomp_tot >= (size_t)CDNG_DNG_RU_PAD_THRESH) {
        uncomp_tot = (uncomp_tot + (size_t)(CDNG_DNG_RU_ALIGN_BYTES - 1u)) &
                     ~(size_t)(CDNG_DNG_RU_ALIGN_BYTES - 1u);
    }
    return uncomp_tot;
}

static int cdng_wring_alloc(uint32_t out_w, uint32_t out_h, uint8_t comp_mode, uint32_t want_slots) {
    if (want_slots == 0u) want_slots = 1u;
    if (want_slots > CDNG_WRING_MAX_SLOTS) want_slots = CDNG_WRING_MAX_SLOTS;

    size_t frame_bytes = cdng_wring_slot_bytes_for(out_w, out_h, comp_mode);
    size_t slot_stride = (frame_bytes + 4095u) & ~(size_t)4095u;

    /* Option B1: Cap slots dynamically to (MemAvailable - reserve):
     *   - Default (SD/CFexpress/PrFILE2): 64 MiB reserve (60 MiB appFw/bcmdhd + 4 MiB audio).
     *   - Route B O_DIRECT .SRAW (0 Linux page cache growth): 44 MiB reserve (unlocks 3x 7K OG & 5x 5.8K @ 143 MiB!).
     *   - USB-SSD UPIN O_DIRECT Uncomp DNG: 48 MiB reserve (unlocks 7-8x 3.5K OG 50p slots @ 143 MiB!). */
    if (want_slots > 1u && slot_stride > 0u) {
        uint64_t mem_avail = cdng_read_mem_available_bytes();
        uint64_t base_res  = (uint64_t)CDNG_MEM_RESERVE_BYTES;
        if (comp_mode == CDNG_COMPRESS_RDC6 &&
            __atomic_load_n(&cdng_route_b_armed, __ATOMIC_ACQUIRE) != 0u) {
            base_res = (uint64_t)CDNG_MEM_RESERVE_ROUTE_B_BYTES;
        } else if (comp_mode == CDNG_COMPRESS_NONE && cdng_usb_ssd_session != 0u) {
            base_res = (uint64_t)CDNG_MEM_RESERVE_USB_DNG_BYTES;
        }
        uint64_t reserve   = base_res + (uint64_t)CDNG_SCRATCH_BYTES;
        if (comp_mode == CDNG_COMPRESS_RDC6) {
            reserve += (uint64_t)cdng_sraw_buf_len;
        }
        uint64_t budget   = (mem_avail > reserve) ? (mem_avail - reserve) : 0u;
        uint32_t max_safe = (uint32_t)(budget / (uint64_t)slot_stride);
        if (max_safe < 1u) max_safe = 1u;
        if (want_slots > max_safe) want_slots = max_safe;
    }

    if (cdng_wring_base && cdng_wring_slot_stride >= slot_stride && cdng_wring_slots >= want_slots) {
        for (uint32_t i = 0u; i < CDNG_WRING_MAX_SLOTS; i++) {
            /* Clip reuse: previous clip may have dirtied any byte -> invalidate known-zero spans */
            cdng_wring_zero_from[i] = 0u;
            cdng_wring_zero_to[i]   = 0u;
        }
        __atomic_store_n(&cdng_wring_head, 0u, __ATOMIC_RELEASE);
        __atomic_store_n(&cdng_wring_tail, 0u, __ATOMIC_RELEASE);
        __atomic_store_n(&cdng_wring_eos, 0u, __ATOMIC_RELEASE);
        __atomic_store_n(&cdng_wring_abort, 0u, __ATOMIC_RELEASE);
        __atomic_store_n(&cdng_wring_fatal, 0u, __ATOMIC_RELEASE);
        __atomic_store_n(&cdng_wring_consec_err, 0u, __ATOMIC_RELEASE);
        return 1;
    }
    cdng_wring_free();

    uint32_t try_n = want_slots;
    while (try_n >= 1u) {
        size_t map_len = (size_t)CDNG_SCRATCH_BYTES + (size_t)try_n * slot_stride;
        long va = cdng_sys6(CDNG_NR_MMAP, 0L, (long)map_len, CDNG_PROT_RW,
                            CDNG_MAP_PRIVATE | CDNG_MAP_ANONYMOUS | CDNG_MAP_POPULATE, -1L, 0L);
        if (va < 0 && va >= -4095L) {
            va = cdng_sys6(CDNG_NR_MMAP, 0L, (long)map_len, CDNG_PROT_RW,
                           CDNG_MAP_PRIVATE | CDNG_MAP_ANONYMOUS, -1L, 0L);
        }
        if (!(va < 0 && va >= -4095L)) {
            volatile uint8_t *p = (volatile uint8_t *)va;
            for (size_t off = 0u; off < map_len; off += 4096u) {
                p[off] = 0u;
            }
            cdng_wring_base        = (uint8_t *)va;
            cdng_wring_len         = map_len;
            cdng_wring_slot_stride = slot_stride;
            cdng_wring_slots       = try_n;
            for (uint32_t i = 0u; i < CDNG_WRING_MAX_SLOTS; i++) {
                /* Fresh anonymous mmap is kernel-zeroed across [0 .. slot_stride) */
                cdng_wring_zero_from[i] = 0u;
                cdng_wring_zero_to[i]   = (i < try_n) ? (uint32_t)slot_stride : 0u;
            }
            return 1;
        }
        if (try_n == 1u) {
            __atomic_store_n(&cdng_last_errno, (int32_t)va, __ATOMIC_RELEASE);
            return 0;
        }
        try_n = try_n - 1u;
    }
    return 0;
}

static void cdng_uipc_dmm_free_handle(uint32_t handle);

/* Direct OSAL UIPC 0x0061003c AP DMM Alloc/Free (verified libsencore _Z9dmm_allocjPj @ 0xeda0) */
static int cdng_uipc_dmm_alloc_unit(uint32_t unit_id, uint64_t *out_pa, uint32_t *out_sz, uint32_t *out_handle) {
    if (cdng_dmm_reply_qid == 0u) {
        uint32_t q = 0u;
        if (osal_dynamic_id(CDNG_OSAL_DYN_ALLOC_CMD, CDNG_OSAL_DYN_MSGQ_POOL, &q) != 0 || q == 0u)
            return 0;
        cdng_dmm_reply_qid = q;
    } else {
        /* Drain any stale late replies from prior timeouts before sending a new ALLOC_UNIT */
        for (uint32_t d = 0u; d < 8u; d++) {
            void *stale = 0;
            if (osal_rcv_msg_tmo(cdng_dmm_reply_qid, &stale, 0u) != 0 || !stale)
                break;
            (void)osal_free_msg(cdng_dmm_reply_qid, stale);
        }
    }
    void *msg = 0;
    if (osal_valloc_msg_wait(CDNG_DMM_UIPC_QID, &msg, 40u, 1u) != 0 || !msg)
        return 0;
    uint8_t *m = (uint8_t *)msg;
    cdng_bzero(m, 40u);
    cdng_wr16(m + 0x00u, CDNG_DMM_CMD_ALLOC_UNIT);
    cdng_wr32(m + 0x04u, unit_id);
    cdng_wr32(m + 0x0cu, 500u);    /* 500 ms timeout */
    cdng_wr16(m + 0x14u, 0x1000u);
    cdng_wr16(m + 0x16u, 1u);
    (void)osal_set_msg_src(msg, cdng_dmm_reply_qid);
    if (osal_snd_msg(CDNG_DMM_UIPC_QID, msg) != 0) {
        (void)osal_free_msg(CDNG_DMM_UIPC_QID, msg);
        return 0;
    }
    void *rep = 0;
    if (osal_rcv_msg_tmo(cdng_dmm_reply_qid, &rep, 600u) != 0 || !rep)
        return 0;
    const uint8_t *r = (const uint8_t *)rep;
    int16_t  st     = (int16_t)cdng_rd16(r + 0x02u);
    uint32_t handle = cdng_rd32(r + 0x0cu);
    uint64_t pa     = cdng_rd64(r + 0x18u);
    uint32_t sz     = cdng_rd32(r + 0x20u);
    (void)osal_free_msg(cdng_dmm_reply_qid, rep);

    if (st != 0 || handle == 0u || pa < CDNG_AP_DMM_PHYS_MIN ||
        sz < CDNG_AP_DMA_MAP_20M || pa + (uint64_t)sz > CDNG_AP_DMM_PHYS_END ||
        (pa & 63u) != 0u) {
        if (st == 0 && handle != 0u) {
            cdng_uipc_dmm_free_handle(handle);
        }
        return 0;
    }
    *out_pa     = pa;
    *out_sz     = sz;
    *out_handle = handle;
    return 1;
}

CDNG_UTIL_DEF void cdng_uipc_dmm_free_ex(uint32_t reply_qid, uint32_t handle, uint16_t flag16) {
    if (reply_qid == 0u) return;
    void *msg = 0;
    if (osal_valloc_msg_wait(CDNG_DMM_UIPC_QID, &msg, 40u, 1u) != 0 || !msg)
        return;
    uint8_t *m = (uint8_t *)msg;
    cdng_bzero(m, 40u);
    cdng_wr16(m + 0x00u, CDNG_DMM_CMD_FREE_UNIT);
    cdng_wr32(m + 0x08u, handle);
    if (flag16 != 0u)
        cdng_wr16(m + 0x16u, flag16); /* verified libsencore _Z8dmm_freej @ 0xf05c */
    (void)osal_set_msg_src(msg, reply_qid);
    if (osal_snd_msg(CDNG_DMM_UIPC_QID, msg) != 0) {
        (void)osal_free_msg(CDNG_DMM_UIPC_QID, msg);
        return;
    }
    void *rep = 0;
    if (osal_rcv_msg_tmo(reply_qid, &rep, 500u) == 0 && rep) {
        (void)osal_free_msg(reply_qid, rep);
    }
}

static void cdng_uipc_dmm_free_handle(uint32_t handle) {
    if (handle == 0u) return;
    cdng_uipc_dmm_free_ex(cdng_dmm_reply_qid, handle, 2u);
}

/* FNV-1a-32 over bytes[0..n) with bytes[12..15] treated as 0 (matches CP cp_wire_fnv1a32). */
static uint32_t cdng_ltc_fnv1a32(const uint8_t *p, uint32_t n) {
    uint32_t h = 2166136261u;
    for (uint32_t i = 0u; i < n; i++) {
        uint8_t b = (i >= 12u && i < 16u) ? 0u : p[i];
        h ^= (uint32_t)b;
        h *= 16777619u;
    }
    return h;
}

/* Query live camera SMPTE timecode via hardened CP 0xE9 "LTCT" GET_TC IPC (called ONCE at REC start). */
__attribute__((visibility("hidden")))
int cdng_cp_get_live_tc(cdng_cp_tc_t *out) {
    if (!out) return 0;
    cdng_bzero(out, sizeof(*out));
    if (!__atomic_load_n(&cdng_cp_ready, __ATOMIC_ACQUIRE) ||
        __atomic_load_n(&cdng_suspended, __ATOMIC_ACQUIRE)) {
        return 0;
    }
    if (cdng_tc_qid == 0u) {
        uint32_t q = 0u;
        if (osal_dynamic_id(CDNG_OSAL_DYN_ALLOC_CMD, CDNG_OSAL_DYN_MSGQ_POOL, &q) != 0 || q == 0u)
            return 0;
        cdng_tc_qid = q;
    } else {
        for (uint32_t d = 0u; d < 8u; d++) {
            void *stale = 0;
            if (osal_rcv_msg_tmo(cdng_tc_qid, &stale, 0u) != 0 || !stale)
                break;
            (void)osal_free_msg(cdng_tc_qid, stale);
        }
    }

    void *msg = 0;
    if (osal_valloc_msg_wait(CDNG_CP_IPC_DEST, &msg, CDNG_LTC_REQ_LEN, 1u) != 0 || !msg)
        return 0;
    uint32_t seq = ++cdng_tc_ipc_seq;
    if (seq == 0u) seq = ++cdng_tc_ipc_seq;

    uint8_t *m = (uint8_t *)msg;
    cdng_bzero(m, CDNG_LTC_REQ_LEN);
    m[0] = CDNG_LTC_IPC_TAG;
    m[1] = CDNG_LTC_IPC_VER;
    m[2] = CDNG_LTC_OP_GET_TC_REQ;
    m[3] = 0u;
    cdng_wr32(m + 4u, CDNG_LTC_IPC_MAGIC);
    cdng_wr32(m + 8u, seq);
    cdng_wr32(m + 12u, cdng_ltc_fnv1a32(m, CDNG_LTC_REQ_LEN));
    (void)osal_set_msg_src(msg, cdng_tc_qid);

    uint64_t t0 = cdng_monotonic_us();
    if (osal_snd_msg(CDNG_CP_IPC_DEST, msg) != 0) {
        (void)osal_free_msg(CDNG_CP_IPC_DEST, msg);
        return 0;
    }

    int got = 0;
    for (uint32_t tries = 0u; tries < 4u; tries++) {
        void *rep = 0;
        if (osal_rcv_msg_tmo(cdng_tc_qid, &rep, 80u) != 0 || !rep)
            break;
        const uint8_t *r = (const uint8_t *)rep;
        int hdr_ok = (r[0] == CDNG_LTC_IPC_TAG &&
                      r[1] == CDNG_LTC_IPC_VER &&
                      r[2] == CDNG_LTC_OP_GET_TC_REP &&
                      cdng_rd32(r + 4u) == CDNG_LTC_IPC_MAGIC &&
                      cdng_rd32(r + 12u) == cdng_ltc_fnv1a32(r, CDNG_LTC_REP_LEN));
        if (hdr_ok && cdng_rd32(r + 8u) == seq) {
            uint64_t t1 = cdng_monotonic_us();
            out->valid     = (r[3] != 0u) ? 1u : 0u;
            out->hh        = r[16];
            out->mm        = r[17];
            out->ss        = r[18];
            out->ff        = r[19];
            out->half_step = r[20] & 1u;
            out->s_tc_mode = r[21];
            out->sq_flag   = r[22];
            out->fps_idx   = r[23];
            out->sample_us = (t0 != 0u && t1 >= t0) ? (t0 + ((t1 - t0) >> 1)) : (t1 ? t1 : t0);
            const volatile uint32_t *df_p = native_tc_df_get();
            out->prm_df_raw = (df_p && *df_p == 0u) ? 0u : 1u;
            got = 1;
        }
        (void)osal_free_msg(cdng_tc_qid, rep);
        if (got) break;
    }

    if (!got || out->valid == 0u) {
        out->valid = 0u;
        return 0;
    }
    uint32_t max_ff = 0u;
    if (out->fps_idx == 0u || out->fps_idx == 2u) max_ff = 30u;
    else if (out->fps_idx == 1u || out->fps_idx == 3u) max_ff = 25u;
    else if (out->fps_idx == 4u) max_ff = 24u;
    if (max_ff == 0u || out->hh >= 24u || out->mm >= 60u || out->ss >= 60u || out->ff >= max_ff) {
        out->valid = 0u;
        return 0;
    }
    return 1;
}

/* Convert CP live TC snapshot + Frame #0 VSYNC timestamp into exact clip Frame #0 TC & 48 kHz BWF samples. */
__attribute__((visibility("hidden")))
int cdng_tc_resolve_frame0(const cdng_cp_tc_t *tc, uint64_t t_vid0_us,
                           uint32_t fps_num, uint32_t fps_den,
                           uint32_t *out_start_frames, uint8_t *out_df_active,
                           uint64_t *out_tc_samples) {
    if (!tc || !tc->valid || fps_num == 0u || fps_den == 0u) return 0;
    if (tc->hh >= 24u || tc->mm >= 60u || tc->ss >= 60u) return 0;

    uint32_t cp_fps_int = 0u;
    uint32_t cp_f = 0u;
    if (tc->fps_idx == 0u)      { cp_fps_int = 60u; cp_f = (uint32_t)tc->ff * 2u + (uint32_t)(tc->half_step & 1u); }
    else if (tc->fps_idx == 1u) { cp_fps_int = 50u; cp_f = (uint32_t)tc->ff * 2u + (uint32_t)(tc->half_step & 1u); }
    else if (tc->fps_idx == 2u) { cp_fps_int = 30u; cp_f = (uint32_t)tc->ff; }
    else if (tc->fps_idx == 3u) { cp_fps_int = 25u; cp_f = (uint32_t)tc->ff; }
    else if (tc->fps_idx == 4u) { cp_fps_int = 24u; cp_f = (uint32_t)tc->ff; }
    else return 0;
    if (cp_f >= cp_fps_int) return 0;

    uint32_t fps_int = (fps_num + (fps_den >> 1)) / fps_den;
    if (fps_int == 0u) fps_int = 24u;

    uint32_t clip_f = (cp_fps_int == fps_int) ? cp_f : ((cp_f * fps_int) / cp_fps_int);
    if (clip_f >= fps_int) clip_f = fps_int - 1u;

    uint8_t df_active = (((fps_num == 30000u && fps_den == 1001u) ||
                          (fps_num == 60000u && fps_den == 1001u)) &&
                         (tc->s_tc_mode == 3u || tc->prm_df_raw == 0u)) ? 1u : 0u;

    uint32_t day_frames = 0u;
    uint32_t start_f    = 0u;
    if (df_active) {
        uint32_t is_60 = (fps_int == 60u) ? 1u : 0u;
        uint32_t f30   = is_60 ? (clip_f >> 1) : clip_f;
        uint32_t hs    = is_60 ? (clip_f & 1u) : 0u;
        if ((tc->mm % 10u) != 0u && tc->ss == 0u && f30 < 2u) {
            f30 = 2u;
            hs  = 0u;
        }
        uint32_t total_min = (uint32_t)tc->hh * 60u + (uint32_t)tc->mm;
        uint32_t dropped   = 2u * (total_min - (total_min / 10u));
        uint32_t f30_day   = ((uint32_t)tc->hh * 3600u + (uint32_t)tc->mm * 60u + (uint32_t)tc->ss) * 30u
                             + f30 - dropped;
        day_frames = is_60 ? (24u * 215784u) : (24u * 107892u);
        start_f    = is_60 ? ((f30_day << 1) | hs) : f30_day;
        start_f   %= day_frames;
    } else {
        day_frames = 86400u * fps_int;
        start_f    = (((uint32_t)tc->hh * 3600u + (uint32_t)tc->mm * 60u + (uint32_t)tc->ss) * fps_int + clip_f)
                     % day_frames;
    }

    /* Free Run (2) / DF-forced (3): advance or rewind by signed (t_vid0_us - tc->sample_us)
     * to Frame #0 exposure VSYNC (handles 00:00:00:00 wraparound safely); Rec Run (1): preserve exact! */
    if ((tc->s_tc_mode == 2u || tc->s_tc_mode == 3u) &&
        t_vid0_us != 0u && tc->sample_us != 0u) {
        int neg = (t_vid0_us < tc->sample_us) ? 1 : 0;
        uint64_t delta_us = neg ? (tc->sample_us - t_vid0_us) : (t_vid0_us - tc->sample_us);
        if (delta_us > CDNG_TC_MAX_DELTA_US) delta_us = CDNG_TC_MAX_DELTA_US;
        uint64_t denom = (uint64_t)fps_den * 1000000ULL;
        uint64_t delta_f = (delta_us * (uint64_t)fps_num + (denom >> 1)) / denom;
        if (neg) {
            uint32_t sub_f = (uint32_t)(delta_f % (uint64_t)day_frames);
            start_f = (start_f >= sub_f) ? (start_f - sub_f) : (start_f + day_frames - sub_f);
        } else {
            start_f = (uint32_t)(((uint64_t)start_f + delta_f) % (uint64_t)day_frames);
        }
    }

    uint64_t tc_samples = ((uint64_t)start_f * 48000ULL * (uint64_t)fps_den + (uint64_t)(fps_num >> 1))
                          / (uint64_t)fps_num;

    if (out_start_frames) *out_start_frames = start_f;
    if (out_df_active)    *out_df_active    = df_active;
    if (out_tc_samples)   *out_tc_samples   = tc_samples;
    return 1;
}

static void cdng_apply_frame0_tc(uint64_t t_vid0_us, uint32_t fps_num, uint32_t fps_den) {
    uint32_t start_f = 0u;
    uint8_t  df_act  = 0u;
    uint64_t tc_samp = 0u;
    if (cdng_tc_resolve_frame0(&cdng_session_tc_raw, t_vid0_us, fps_num, fps_den,
                               &start_f, &df_act, &tc_samp)) {
        cdng_session_tc_start_f  = start_f;
        cdng_session_tc_df       = df_act;
        cdng_session_tc_resolved = 1u;
        cdng_audio_set_timecode(tc_samp, fps_num, fps_den, df_act);
    } else {
        cdng_session_tc_start_f  = 0u;
        cdng_session_tc_df       = 0u;
        cdng_session_tc_resolved = 0u;
    }
}

/* Unconditionally clear previous clip's TC & audio state, then query CP live TC ONCE for the new clip
 * BEFORE Route B pre-open (so crash-recoverable offset-0 .SRAW header never inherits stale TC!). */
__attribute__((visibility("hidden")))
void cdng_tc_begin_session(void) {
    cdng_audio_reset_session();
    cdng_bzero(&cdng_session_tc_raw, sizeof(cdng_session_tc_raw));
    cdng_session_tc_start_f  = 0u;
    cdng_session_tc_df       = 0u;
    cdng_session_tc_resolved = 0u;
    if (cdng_cp_get_live_tc(&cdng_session_tc_raw)) {
        uint32_t init_fnum = 25000u, init_fden = 1000u;
        cdng_fps_from_code(cdng_cfg.fps_code, &init_fnum, &init_fden);
        cdng_apply_frame0_tc(0u, init_fnum, init_fden);
    }
}

/* Direct OSAL UIPC UPM Auto Power Save inhibit/release covering BOTH UPM engines:
 *   1) UPM_TSK_MSS via async proxy QID 0x80920865 (upm.ko:0x0070 -> osal_snd_sync_msg 0x80924220):
 *      - Inhibit: {0x00920203 (MSS_CMD_STOP),  0x802A0CD9, 0, 0} -> stops OFF_BY_APO1 (0x092/0x10008).
 *      - Release: {0x00920202 (MSS_CMD_START), 0x802A0CD9, 0, 0} -> del_stopper; auto-reloads full APO1 countdown when empty!
 *   2) k_psave_api via QID 0x80920572 (upm.ko:0x11768, appFw.so:0x0364435c/44c0):
 *      - Inhibit: {0x00920114 (NG), id, 0x802A0CD9, 0} for id in {0=IMAGER, 1=DISPLAY, 3=APS, 4=APS_ILC}.
 *      - Release: {0x00920117 (OK), id, 0x802A0CD9, 0} (upm.ko:0x11798 remaps 2->3 on ILC; 0x100e8 reloads on 1->2;
 *        0x00920204 omitted to avoid async ps_c3p:0x110b8 ps_del race on quick REC restart). */
static int cdng_upm_send_msg16(uint32_t qid, uint32_t w0, uint32_t w1, uint32_t w2) {
    void *msg = 0;
    if (osal_valloc_msg_wait(qid, &msg, 16u, 1u) != 0 || !msg)
        return 0;
    uint8_t *m = (uint8_t *)msg;
    cdng_wr32(m + 0x00u, w0);
    cdng_wr32(m + 0x04u, w1);
    cdng_wr32(m + 0x08u, w2);
    cdng_wr32(m + 0x0cu, 0u);
    if (osal_snd_msg(qid, msg) != 0) {
        (void)osal_free_msg(qid, msg);
        return 0;
    }
    return 1;
}

__attribute__((noinline))
static void cdng_psave_set(int inhibit) {
    static const uint8_t psave_ids[4] = { 0u, 1u, 3u, 4u };
    int locked = 0;
    for (uint32_t tries = 0u; tries < 200u; tries++) {
        if (__atomic_exchange_n(&cdng_psave_lock, 1u, __ATOMIC_ACQUIRE) == 0u) {
            locked = 1;
            break;
        }
        cdng_sleep_ns(1000000L);
    }

    if (inhibit) {
        if (!locked || __atomic_load_n(&cdng_suspended, __ATOMIC_ACQUIRE)) {
            if (locked) __atomic_store_n(&cdng_psave_lock, 0u, __ATOMIC_RELEASE);
            return;
        }
        if (__atomic_exchange_n(&cdng_psave_inhibited, 1u, __ATOMIC_ACQ_REL) == 0u) {
            uint32_t sent_ok = 0u;
            if (cdng_upm_send_msg16(CDNG_UPM_MSS_PROXY_QID, CDNG_UPM_MSS_CMD_STOP,
                                    CDNG_UPM_PSAVE_CLIENT_ID, 0u)) {
                sent_ok++;
            }
            for (uint32_t i = 0u; i < 4u; i++) {
                if (cdng_upm_send_msg16(CDNG_UPM_PSAVE_QID, CDNG_UPM_PSAVE_CMD_NG,
                                        (uint32_t)psave_ids[i], CDNG_UPM_PSAVE_CLIENT_ID)) {
                    sent_ok++;
                }
            }
            if (sent_ok == 0u) {
                __atomic_store_n(&cdng_psave_inhibited, 0u, __ATOMIC_RELEASE);
            } else if (__atomic_load_n(&cdng_suspended, __ATOMIC_ACQUIRE)) {
                __atomic_store_n(&cdng_psave_inhibited, 0u, __ATOMIC_RELEASE);
                for (uint32_t i = 0u; i < 4u; i++) {
                    (void)cdng_upm_send_msg16(CDNG_UPM_PSAVE_QID, CDNG_UPM_PSAVE_CMD_OK,
                                              (uint32_t)psave_ids[i], CDNG_UPM_PSAVE_CLIENT_ID);
                }
                (void)cdng_upm_send_msg16(CDNG_UPM_MSS_PROXY_QID, CDNG_UPM_MSS_CMD_START,
                                          CDNG_UPM_PSAVE_CLIENT_ID, 0u);
            }
        }
    } else {
        if (__atomic_exchange_n(&cdng_psave_inhibited, 0u, __ATOMIC_ACQ_REL) != 0u) {
            for (uint32_t i = 0u; i < 4u; i++) {
                (void)cdng_upm_send_msg16(CDNG_UPM_PSAVE_QID, CDNG_UPM_PSAVE_CMD_OK,
                                          (uint32_t)psave_ids[i], CDNG_UPM_PSAVE_CLIENT_ID);
            }
            (void)cdng_upm_send_msg16(CDNG_UPM_MSS_PROXY_QID, CDNG_UPM_MSS_CMD_START,
                                      CDNG_UPM_PSAVE_CLIENT_ID, 0u);
        }
    }

    if (locked) {
        __atomic_store_n(&cdng_psave_lock, 0u, __ATOMIC_RELEASE);
    }
}

static void cdng_dma_release(void) {
    if (cdng_dma_va && cdng_dma_is_cached && cdng_dma_map_bytes > 0u) {
        cdng_dcache_civac_range(cdng_dma_va, (size_t)cdng_dma_map_bytes);
    }
    cdng_dma_is_cached   = 0u;
    cdng_dma_map_bytes   = 0u;
    cdng_dma_ctrl_off    = 0u;
    cdng_dma_slot_stride = 0u;
    cdng_dma_double_buf  = 0u;
    cdng_dma_next_slot   = 0u;

    if (cdng_mmap_base && cdng_mmap_len > 0u) {
        (void)cdng_sys3(CDNG_NR_MUNMAP, (long)cdng_mmap_base, (long)cdng_mmap_len, 0);
    }
    cdng_mmap_base = 0;
    cdng_mmap_len  = 0u;
    cdng_dma_va    = 0;

    if (cdng_dmm_handle) {
        if (cdng_dmm_via_uipc) {
            cdng_uipc_dmm_free_handle(cdng_dmm_handle);
        } else if (cdng_sencore_dl) {
            cdng_dmm_free_fn free_fn = (cdng_dmm_free_fn)dlsym_plt(cdng_sencore_dl, cdng_sym_dmm_free);
            if (free_fn) free_fn(cdng_dmm_handle);
        }
    }
    cdng_dmm_handle   = 0u;
    cdng_dmm_via_uipc = 0u;
    cdng_dmm_unit_id  = 0u;
    cdng_ap_phys      = 0u;
    cdng_ap_cap_bytes = 0u;

    if (cdng_sencore_dl) {
        (void)dlclose_plt(cdng_sencore_dl);
        cdng_sencore_dl = 0;
    }
    if (cdng_pcidma_fd > 0) {
        (void)cdng_sys3(CDNG_NR_CLOSE, (long)(cdng_pcidma_fd - 1), 0, 0);
        cdng_pcidma_fd = 0;
    }
}

static int cdng_dma_acquire(void) {
    if (cdng_dma_va && cdng_ap_phys && cdng_pcidma_fd > 0)
        return 1;

    long pfd = cdng_sys4(CDNG_NR_OPENAT, CDNG_AT_FDCWD, (long)cdng_pcidma_dev,
                         CDNG_O_RDWR | CDNG_O_CLOEXEC, 0);
    if (pfd < 0) {
        __atomic_store_n(&cdng_last_errno, (int32_t)pfd, __ATOMIC_RELEASE);
        cdng_dma_errors++;
        return 0;
    }
    cdng_pcidma_fd = (int)pfd + 1;

    /* 1. Primary (v6.54): Direct OSAL UIPC 0x0061003c AP DMM preferring 96 MiB -> 40 MiB -> 20 MiB */
    uint64_t phys   = 0u;
    uint32_t sz     = 0u;
    uint32_t handle = 0u;
    uint32_t unit   = 0u;
    uint32_t via_u  = 0u;

    static const uint32_t k_pref_units[3] = {
        CDNG_AP_DMM_UNIT_96M, /* 0x81123: 96 MiB (HW LLC + 2-slot 4.6K!) */
        CDNG_AP_DMM_UNIT_40M, /* 0x00684: 40 MiB */
        CDNG_AP_DMM_UNIT_20M  /* 0x00192: 20 MiB */
    };
    for (uint32_t i = 0u; i < 3u; i++) {
        if (cdng_uipc_dmm_alloc_unit(k_pref_units[i], &phys, &sz, &handle)) {
            unit  = k_pref_units[i];
            via_u = 1u;
            break;
        }
    }

    /* 2. Fallback: libsencore.so _Z9dmm_allocjPj (20 MiB unit 0x0192, preserves legacy mocks) */
    if (!via_u) {
        int32_t serr = CDNG_ENOENT;
        void *dl = dlopen_plt(cdng_sencore_lib, CDNG_RTLD_LAZY);
        if (dl) {
            cdng_sencore_dl = dl;
            cdng_dmm_alloc_fn alloc_fn = (cdng_dmm_alloc_fn)dlsym_plt(dl, cdng_sym_dmm_alloc);
            if (alloc_fn) {
                phys = alloc_fn(0x1000u, &handle);
                sz   = 20u * 1024u * 1024u;
                unit = CDNG_AP_DMM_UNIT_20M;
                if (phys >= CDNG_AP_DMM_PHYS_MIN &&
                    phys + CDNG_AP_DMA_MAP_20M <= CDNG_AP_DMM_PHYS_END &&
                    (phys & 63u) == 0u) {
                    serr = 0;
                } else {
                    if (handle) {
                        cdng_dmm_free_fn free_fn = (cdng_dmm_free_fn)dlsym_plt(dl, cdng_sym_dmm_free);
                        if (free_fn) free_fn(handle);
                    }
                    serr = CDNG_ENOMEM;
                }
            }
        }
        if (serr != 0) {
            __atomic_store_n(&cdng_last_errno, serr, __ATOMIC_RELEASE);
            cdng_dma_release();
            cdng_dma_errors++;
            return 0;
        }
    }

    cdng_dmm_handle   = handle;
    cdng_dmm_via_uipc = via_u;
    cdng_dmm_unit_id  = unit;
    cdng_ap_phys      = phys;
    cdng_ap_cap_bytes = sz;

    uint32_t map_bytes = CDNG_AP_DMA_MAP_20M;
    if (sz >= CDNG_AP_DMA_MAP_96M)        map_bytes = CDNG_AP_DMA_MAP_96M;
    else if (sz >= (38u * 1024u * 1024u)) map_bytes = CDNG_AP_DMA_MAP_40M;

    uint64_t pg_base = phys & ~(uint64_t)4095u;
    size_t   pg_off  = (size_t)(phys - pg_base);
    size_t   map_len = (pg_off + (size_t)map_bytes + 4095u) & ~(size_t)4095u;

    /* Primary: cached /dev/mem (no O_SYNC -> MT_NORMAL WB/WA) + EL0 DC CVAC/CIVAC; O_SYNC fallback */
    long va = -1L;
    uint32_t is_cached = 0u;
    long mfd = cdng_sys4(CDNG_NR_OPENAT, CDNG_AT_FDCWD, (long)cdng_dev_mem,
                         CDNG_O_RDWR | CDNG_O_CLOEXEC, 0);
    if (mfd >= 0) {
        va = cdng_sys6(CDNG_NR_MMAP, 0L, (long)map_len, CDNG_PROT_RW, CDNG_MAP_SHARED, mfd, (long)pg_base);
        (void)cdng_sys3(CDNG_NR_CLOSE, mfd, 0, 0);
        if (!(va < 0 && va >= -4095L)) {
            is_cached = 1u;
        }
    }
    if (!is_cached) {
        long sfd = cdng_sys4(CDNG_NR_OPENAT, CDNG_AT_FDCWD, (long)cdng_dev_mem,
                             CDNG_O_RDWR | CDNG_O_SYNC | CDNG_O_CLOEXEC, 0);
        if (sfd < 0) {
            __atomic_store_n(&cdng_last_errno, (int32_t)sfd, __ATOMIC_RELEASE);
            cdng_dma_release();
            cdng_dma_errors++;
            return 0;
        }
        va = cdng_sys6(CDNG_NR_MMAP, 0L, (long)map_len, CDNG_PROT_RW, CDNG_MAP_SHARED, sfd, (long)pg_base);
        (void)cdng_sys3(CDNG_NR_CLOSE, sfd, 0, 0);
        if (va < 0 && va >= -4095L) {
            __atomic_store_n(&cdng_last_errno, (int32_t)va, __ATOMIC_RELEASE);
            cdng_dma_release();
            cdng_dma_errors++;
            return 0;
        }
    }
    cdng_mmap_base     = (void *)va;
    cdng_mmap_len      = map_len;
    cdng_dma_va        = (uint8_t *)cdng_mmap_base + pg_off;
    cdng_dma_map_bytes = map_bytes;
    cdng_dma_ctrl_off  = map_bytes - CDNG_DMA_CTRL_BYTES; /* Disjoint 64 KiB CP ring + Gyro scratch! */
    cdng_dma_is_cached = is_cached;
    if (is_cached) {
        cdng_dcache_civac_range(cdng_dma_va, (size_t)map_bytes);
    }
    return 1;
}

static int cdng_pcidma_read_at(uint64_t cp_phys, uint32_t ap_off, uint32_t bytes, int do_inv) {
    if (cdng_pcidma_fd <= 0 || !cdng_ap_phys || bytes == 0u ||
        (uint64_t)ap_off + (uint64_t)bytes > (uint64_t)cdng_dma_map_bytes) {
        __atomic_store_n(&cdng_last_errno, CDNG_EINVAL, __ATOMIC_RELEASE);
        return 0;
    }
    cdng_pcidma_req_t req;
    req.ch       = 0u;
    req.mode     = 5u;
    req.dir      = CDNG_PCIDMA_DIR_CP2AP;
    req.pad      = 0u;
    req.size     = bytes;
    req.src_addr = cp_phys;
    req.dst_addr = cdng_ap_phys + (uint64_t)ap_off;
    long rc = cdng_sys3(CDNG_NR_IOCTL, (long)(cdng_pcidma_fd - 1),
                        (long)CDNG_PCIDMA_IOCTL_XFER, (long)&req);
    if (rc < 0) {
        __atomic_store_n(&cdng_last_errno, (int32_t)rc, __ATOMIC_RELEASE);
        cdng_dma_errors++;
        return 0;
    }
    __sync_synchronize();
    if (do_inv && cdng_dma_is_cached) {
        cdng_dcache_civac_range(cdng_dma_va + ap_off, (size_t)bytes);
    }
    return 1;
}

/* Disjoint control-scratch DMA reader (never aliases active frame dma_slot[0/1]!) */
static int cdng_pcidma_read_ctrl(uint64_t cp_phys, uint32_t bytes) {
    if (bytes > CDNG_DMA_CTRL_BYTES) return 0;
    return cdng_pcidma_read_at(cp_phys, cdng_dma_ctrl_off, bytes, 1);
}

/* PIE/ASLR-safe local wrappers calling external appFw.so PLT via PC-relative BL */
static int32_t cdng_plt_mkdir(const char *path) { return fsys_mkdir_plt(path); }
static int32_t cdng_plt_open(const char *path, void **out_h, uint32_t mode) { return fsys_open_plt(path, out_h, mode); }
static int32_t cdng_plt_write(void *h, const void *buf, uint32_t len) { return fsys_write_plt(h, buf, len); }
static int32_t cdng_plt_seek(void *h, int64_t off, int32_t whence, uint64_t *out_pos) { return fsys_seek_plt(h, off, whence, out_pos); }
static int32_t cdng_plt_close(void *h) { return fsys_close_plt(h); }

/* Shared FAT32 8.3 fallback opener (tries 4-char ext first; on 0x80000041 retries 3-char ext!) */
__attribute__((noinline))
static int32_t cdng_plt_open_ext83(const char *path, void **out_h, uint32_t mode,
                                   const char *ext4, const char *ext3) {
    int32_t rc = fsys_open_plt(path, out_h, mode);
    if (rc != (int32_t)0x80000041u || !path)
        return rc;
    char alt[64];
    uint32_t len = cdng_fmt_str(alt, path, 63u);
    alt[len] = '\0';
    if (len >= 5u && alt[len - 5u] == '.') {
        int match = 1;
        for (uint32_t i = 0u; i < 4u; i++) {
            if (((uint8_t)alt[len - 4u + i] | 0x20u) != ((uint8_t)ext4[i] | 0x20u)) {
                match = 0;
                break;
            }
        }
        if (match) {
            alt[len - 4u] = ext3[0];
            alt[len - 3u] = ext3[1];
            alt[len - 2u] = ext3[2];
            alt[len - 1u] = '\0';
            return fsys_open_plt(alt, out_h, mode);
        }
    }
    return rc;
}

static int32_t cdng_plt_open_gyro_83(const char *path, void **out_h, uint32_t mode) {
    return cdng_plt_open_ext83(path, out_h, mode, "gcsv", "GCV");
}

static int32_t cdng_plt_open_sraw_83(const char *path, void **out_h, uint32_t mode) {
    return cdng_plt_open_ext83(path, out_h, mode, "sraw", "SRW");
}

static int cdng_mkdir_rc_is_eexist(int32_t rc) {
    uint32_t u = (uint32_t)rc;
    /* Disassembly-verified A7M4 libInfraFsys.so PrFILE_mkdir @ 0x442a0 (table @ 0x9d7a8):
     *   PFENT_findEntry hit -> inerr=8 -> pf_error_to_api_error[8]=17 (0x11) -> 0x80000022!
     * Also accept 0x80000042..0x80000045 for backward compatibility with older mocks. */
    return (u == 0x80000022u || (u >= 0x80000042u && u <= 0x80000045u)) ? 1 : 0;
}

static int cdng_mkdir_rc_is_fatal(int32_t rc) {
    if (rc == 0 || cdng_mkdir_rc_is_eexist(rc))
        return 0;
    return 1;
}

/* v6.59 Fix #5 / v6.64: Ensure X:/SONY_RAW exists (tolerating EEXIST), then advance *io_clip_idx past
 * any ALREADY-EXISTING X:/SONY_RAW/CDNGxxxx folder (EEXIST = 0x80000022 / 0x80000042..0x80000045)
 * so reboot on an unformatted card NEVER mixes frames into an existing clip folder! */
static int cdng_ensure_clip_dirs(uint8_t slot, uint32_t *io_clip_idx) {
    __atomic_store_n(&cdng_clip_dir_is_fresh, 0u, __ATOMIC_RELEASE);
    if (!io_clip_idx) return 0;
    char cdir[32];
    uint32_t idx = (*io_clip_idx) % 9999u;
    if (cdng_fmt_clip_dir(cdir, slot, idx) == 0u) return 0;
    cdir[11] = '\0'; /* "X:/SONY_RAW" */
    if (cdng_mkdir_rc_is_fatal(fsys_mkdir_plt(cdir)))
        return 0;

    for (uint32_t tries = 0u; tries < 9999u; tries++) {
        (void)cdng_fmt_clip_dir(cdir, slot, idx);
        int32_t rc = fsys_mkdir_plt(cdir);
        if (rc == 0) {
            __atomic_store_n(&cdng_clip_dir_is_fresh, 1u, __ATOMIC_RELEASE);
            *io_clip_idx = idx;
            return 1;
        }
        if (!cdng_mkdir_rc_is_eexist(rc))
            return 0;
        idx = (idx + 1u) % 9999u;
    }
    return 0;
}

static uint32_t cdng_read_cp_head_seq(void) {
    if (!cdng_pcidma_read_ctrl((uint64_t)CDNG_CP_RING_VA, 64u)) {
        __atomic_store_n(&cdng_last_errno, 0, __ATOMIC_RELEASE);
        return 0u;
    }
    cdng_ring_hdr_t hdr;
    cdng_fast_copy((uint8_t *)&hdr, cdng_dma_va + cdng_dma_ctrl_off, sizeof(hdr));
    if (hdr.magic == CDNG_RING_MAGIC && hdr.version == CDNG_RING_VERSION)
        return hdr.head_seq;
    return 0u;
}

static uint32_t cdng_memcpy_tile_bytes(size_t nbytes) {
    if (nbytes >= (size_t)(3u * CDNG_MEMCPY_TILE_BYTES))
        return CDNG_MEMCPY_TILE_BYTES;
    size_t t = ((nbytes / 6u) + 63u) & ~(size_t)63u;
    if (t < 4096u) t = 4096u;
    return (uint32_t)t;
}

/* Dynamic work-stealing tile worker (P0-2: ARMv8.0 ldxr/stxr cursor, 0 LSE, per-tile 4x DC CIVAC) */
__attribute__((noinline))
static size_t cdng_run_tile_worker(void) {
    const cdng_tile_work_t *w = &cdng_tile_work;
    size_t   done_bytes = 0u;
    uint32_t total      = w->total_units;
    uint32_t step       = w->tile_units;
    if (step == 0u) return 0u;

    for (;;) {
        uint32_t start = __atomic_fetch_add(&cdng_tile_cursor, step, __ATOMIC_RELAXED);
        if (start >= total)
            break;
        uint32_t cnt = total - start;
        if (cnt > step) cnt = step;

        if (w->job_kind == CDNG_JOB_MEMCPY_NT) {
            const uint8_t *tsrc = w->src + (size_t)start;
            uint8_t       *tdst = w->dst + (size_t)start;
            if (w->do_civac) {
                cdng_dcache_civac_range(tsrc, (size_t)cnt);
            }
            cdng_memcpy_nt_neon(tdst, tsrc, cnt);
            done_bytes += (size_t)cnt;
        } else {
            size_t src_off   = (size_t)start * (size_t)w->super_stride_b;
            size_t src_bytes = (size_t)cnt   * (size_t)w->super_stride_b;
            size_t dst_off   = cdng_packed12_bytes(w->out_w, start << 1);
            const uint8_t *tsrc = w->src + src_off;
            if (w->do_civac) {
                cdng_dcache_civac_range(tsrc, src_bytes);
            }
            done_bytes += cdng_pack_b2r_u16_crop_to_12bit_neon(
                w->dst + dst_off,
                (const uint64_t *)(const void *)tsrc,
                w->src_stride_px, w->crop_x, 0u,
                w->out_w, cnt << 1, w->bit_shift);
        }
    }
    return done_bytes;
}

static void cdng_dispatch_tile_helpers(uint32_t n_helpers, uint32_t *out_jseq) {
    __atomic_store_n(&cdng_tile_cursor, 0u, __ATOMIC_RELAXED);
    for (uint32_t h = 0u; h < n_helpers; h++) {
        cdng_pack_helper_out[h]     = 0u;
        cdng_pack_helper_done_us[h] = 0u;
        uint32_t jseq = __atomic_load_n(&cdng_pack_job_seq[h], __ATOMIC_RELAXED) + 1u;
        out_jseq[h] = jseq;
        __atomic_store_n(&cdng_pack_job_seq[h], jseq, __ATOMIC_RELEASE);
        cdng_futex_wake_one(&cdng_pack_job_seq[h]);
    }
}

static void cdng_wait_helpers(uint32_t n_helpers, const uint32_t *expect_seq,
                              size_t *out_sum, uint64_t *out_done_max_us) {
    size_t   sum      = 0u;
    uint64_t done_max = 0u;
    for (uint32_t h = 0u; h < n_helpers; h++) {
        uint32_t tgt = expect_seq[h];
        for (uint32_t sp = 0u; sp < 64u; sp++) {
            if (__atomic_load_n(&cdng_pack_done_seq[h], __ATOMIC_ACQUIRE) == tgt)
                break;
            __asm__ volatile("yield" ::: "memory");
        }
        while (__atomic_load_n(&cdng_pack_done_seq[h], __ATOMIC_ACQUIRE) != tgt) {
            uint32_t cur = __atomic_load_n(&cdng_pack_done_seq[h], __ATOMIC_ACQUIRE);
            if (cur == tgt) break;
            cdng_futex_wait_eq(&cdng_pack_done_seq[h], cur);
        }
        sum += cdng_pack_helper_out[h];
        if (cdng_pack_helper_done_us[h] > done_max)
            done_max = cdng_pack_helper_done_us[h];
    }
    if (out_sum)         *out_sum         = sum;
    if (out_done_max_us) *out_done_max_us = done_max;
}

/* DNG write-size alignment padding (P0-3: skips redundant 300.8 KiB tail zeroing on steady frames!):
 *   - High-rate Uncompressed DNG (>= 8 MiB, e.g. 3.5K OG 11.713 -> 12.0 MiB): pad to PrFILE2
 *     2 MiB RU boundary for zero-copy PFDRV_lwrite + Pinned-wring async DNG! Automatic 4 KiB fallback if > slot_stride.
 *   - Smaller DNG (2.3K Uncomp 4.39 MiB): 4 KiB O_DIRECT alignment. */
__attribute__((noinline))
static size_t cdng_pad_dng_io(uint8_t *slot_buf, size_t raw_total, uint32_t slot_idx) {
    int    ru_2m  = (raw_total >= (size_t)CDNG_DNG_RU_PAD_THRESH) ? 1 : 0;
    size_t align  = ru_2m ? (size_t)CDNG_DNG_RU_ALIGN_BYTES : 4096u;
    size_t padded = (raw_total + (align - 1u)) & ~(align - 1u);
    if (padded > cdng_wring_slot_stride) {
        padded = (raw_total + 4095u) & ~(size_t)4095u;
        if (padded > cdng_wring_slot_stride) {
            padded = raw_total;
        }
    }
    if (padded > raw_total) {
        if (slot_idx < CDNG_WRING_MAX_SLOTS) {
            size_t z_lo = (size_t)cdng_wring_zero_from[slot_idx];
            size_t z_hi = (size_t)cdng_wring_zero_to[slot_idx];
            size_t k_lo = (z_lo > raw_total) ? z_lo : raw_total;
            if (k_lo <= raw_total && z_hi >= padded) {
                cdng_wring_zero_from[slot_idx] = (uint32_t)raw_total;
            } else {
                cdng_fast_bzero(slot_buf + raw_total, padded - raw_total);
                cdng_wring_zero_from[slot_idx] = (uint32_t)raw_total;
                cdng_wring_zero_to[slot_idx]   = (uint32_t)((k_lo <= padded && z_hi > padded) ? z_hi : padded);
            }
        } else {
            cdng_fast_bzero(slot_buf + raw_total, padded - raw_total);
        }
    }
    return padded;
}

/* 3-Core NEON non-temporal copy + work-stealing per-tile EL0 DC CIVAC from cached AP DMM -> Linux anon wring.
 * ONLY pass use_neon=1 from normal userspace worker pthread (NEVER from -mgeneral-regs-only hook!). */
static void cdng_copy_from_dmm_3core(uint8_t *dst, const uint8_t *src_dmm,
                                     size_t nbytes, int do_civac, int use_neon) {
    if (!dst || !src_dmm || nbytes == 0u) return;
    if (!use_neon) {
        if (do_civac) cdng_dcache_civac_range(src_dmm, nbytes);
        cdng_fast_copy(dst, src_dmm, nbytes);
        return;
    }
    uint32_t avail_h = __atomic_load_n(&cdng_pack_helpers_active, __ATOMIC_ACQUIRE);
    if (avail_h > 2u) avail_h = 2u;
    if (avail_h >= 1u && nbytes >= 65536u) {
        int split_civac = (do_civac && (((uintptr_t)src_dmm & 63u) == 0u)) ? 1 : 0;
        if (do_civac && !split_civac) {
            cdng_dcache_civac_range(src_dmm, nbytes);
        }
        cdng_bzero(&cdng_tile_work, sizeof(cdng_tile_work));
        cdng_tile_work.dst         = dst;
        cdng_tile_work.src         = src_dmm;
        cdng_tile_work.total_units = (uint32_t)nbytes;
        cdng_tile_work.tile_units  = cdng_memcpy_tile_bytes(nbytes);
        cdng_tile_work.do_civac    = split_civac ? 1u : 0u;
        cdng_tile_work.job_kind    = CDNG_JOB_MEMCPY_NT;

        uint32_t next_jseq[CDNG_PACK_MAX_HELPERS];
        cdng_dispatch_tile_helpers(avail_h, next_jseq);
        (void)cdng_run_tile_worker();
        cdng_wait_helpers(avail_h, next_jseq, 0, 0);
        return;
    }
    if (do_civac) {
        cdng_dcache_civac_range(src_dmm, nbytes);
    }
    cdng_memcpy_nt_neon(dst, src_dmm, (uint32_t)nbytes);
}

/* ============================================================================
 * 2b. .SRAW v3 Container Builders & Anonymous-mmap Coalesced Staging (Apache-2.0)
 *     Compatible with xcsilent/a7iv-video-extensions SRAW Studio / srawfs & sraw_to_cdng.py
 * ============================================================================ */
static void cdng_sraw_buf_free(void) {
    if (cdng_sraw_buf_base && cdng_sraw_buf_len > 0u) {
        (void)cdng_sys3(CDNG_NR_MUNMAP, (long)cdng_sraw_buf_base, (long)cdng_sraw_buf_len, 0L);
    }
    cdng_sraw_buf_base      = 0;
    cdng_sraw_buf_len       = 0u;
    cdng_sraw_stage_cap     = 0u;
    cdng_sraw_pingpong      = 0u;
    cdng_sraw_idx_va        = 0;
    cdng_sraw_hdr_va        = 0;
    cdng_sraw_gyr_stage_va  = 0;
    cdng_rb_ctx             = 0;
}

__attribute__((noinline))
static int cdng_sraw_buf_alloc_route_b(void) {
    cdng_sraw_buf_free();
    /* Compact 1.28 MiB pre-faulted Route B aux mmap (leaves 82+ MiB for wring!):
     *   [0..16K)   cdng_route_b_ctx_t | [16K..144K) 32x4K seam_ring
     *   [144K..208K) 64K fat_win      | [208K..212K) 4K bm_win
     *   [212K..216K) 4K hdr_va        | [216K..232K) 16K gyr_stage_va
     *   [232K..232K+8K+1M+20K) footer_va (+8K = cdng_sraw_idx_va) */
    size_t off_seam   = CDNG_RB_CTX_BYTES;
    size_t off_fat    = off_seam + (size_t)CDNG_RB_SEAM_SLOTS * 4096u;
    size_t off_bm     = off_fat  + (size_t)CDNG_RB_FAT_WIN_BYTES;
    size_t off_hdr    = off_bm   + (size_t)CDNG_RB_BM_WIN_BYTES;
    size_t off_gyr    = off_hdr  + (size_t)CDNG_SRAW_HDR_BYTES;
    size_t off_footer = off_gyr  + (size_t)CDNG_SRAW_GYRO_HEADROOM;
    size_t total      = off_footer + (size_t)CDNG_RB_IDX_PREFIX_BYTES +
                        (size_t)CDNG_SRAW_IDX_BYTES + (size_t)CDNG_RB_IDX_TAIL_BYTES;
    total = (total + 4095u) & ~(size_t)4095u;

    long va = cdng_sys6(CDNG_NR_MMAP, 0L, (long)total, CDNG_PROT_RW,
                        CDNG_MAP_PRIVATE | CDNG_MAP_ANONYMOUS | CDNG_MAP_POPULATE, -1L, 0L);
    if (va < 0 && va >= -4095L) {
        va = cdng_sys6(CDNG_NR_MMAP, 0L, (long)total, CDNG_PROT_RW,
                       CDNG_MAP_PRIVATE | CDNG_MAP_ANONYMOUS, -1L, 0L);
    }
    if (va < 0 && va >= -4095L) return 0;

    /* Pre-fault every 4 KiB page once before REC capture loop begins (0 mid-clip page faults!) */
    volatile uint8_t *p = (volatile uint8_t *)va;
    for (size_t off = 0u; off < total; off += 4096u) {
        p[off] = 0u;
    }

    uint8_t *base          = (uint8_t *)va;
    cdng_sraw_buf_base     = base;
    cdng_sraw_buf_len      = total;
    cdng_sraw_stage_cap    = 0u;
    cdng_sraw_pingpong     = 0u;
    cdng_rb_ctx            = (cdng_route_b_ctx_t *)(void *)base;
    cdng_bzero(cdng_rb_ctx, sizeof(*cdng_rb_ctx));
    cdng_rb_ctx->seam_base = base + off_seam;
    cdng_rb_ctx->fat_win   = base + off_fat;
    cdng_rb_ctx->bm_win    = base + off_bm;
    cdng_rb_ctx->footer_va = base + off_footer;
    cdng_sraw_hdr_va       = base + off_hdr;
    cdng_sraw_gyr_stage_va = base + off_gyr;
    cdng_sraw_idx_va       = base + off_footer + (size_t)CDNG_RB_IDX_PREFIX_BYTES;
    return 1;
}

__attribute__((noinline))
static int cdng_sraw_buf_alloc(void) {
    cdng_sraw_buf_free();
    uint64_t mem_avail = cdng_read_mem_available_bytes();
    /* v6.60/v6.62 PrFILE2 fallback (SD/CFexpress/FAT32): restore 2 x 8 MiB async ping-pong! */
    int allow_pp = (mem_avail >= (uint64_t)CDNG_MEM_RESERVE_BYTES +
                                 (uint64_t)(2u * CDNG_SRAW_STAGE_DEFAULT) +
                                 (uint64_t)CDNG_SRAW_IDX_BYTES +
                                 (16u * 1024u * 1024u)) ? 1 : 0;
    static const struct {
        size_t   stage_cap;
        uint32_t pingpong;
    } k_stage_tries[4] = {
        { CDNG_SRAW_STAGE_DEFAULT,   1u }, /* 2 x 8 MiB async ping-pong (16 MiB) */
        { CDNG_SRAW_STAGE_DEFAULT,   0u }, /* 1 x 8 MiB sync fallback */
        { CDNG_SRAW_STAGE_FLUSH_MIN, 0u }, /* 1 x 4 MiB sync fallback */
        { 0u,                        0u }  /* index + header + 32-slot inline gyro only */
    };
    for (uint32_t i = 0u; i < 4u; i++) {
        if (k_stage_tries[i].pingpong != 0u && !allow_pp)
            continue;
        size_t sc = k_stage_tries[i].stage_cap;
        size_t stage_bytes = k_stage_tries[i].pingpong ? (sc * 2u) : sc;
        size_t total = stage_bytes + (size_t)CDNG_SRAW_IDX_BYTES +
                       (size_t)CDNG_SRAW_HDR_BYTES + (size_t)CDNG_SRAW_GYRO_HEADROOM;
        long va = cdng_sys6(CDNG_NR_MMAP, 0L, (long)total, CDNG_PROT_RW,
                            CDNG_MAP_PRIVATE | CDNG_MAP_ANONYMOUS, -1L, 0L);
        if (!(va < 0 && va >= -4095L)) {
            cdng_sraw_buf_base     = (uint8_t *)va;
            cdng_sraw_buf_len      = total;
            cdng_sraw_stage_cap    = sc;
            cdng_sraw_pingpong     = k_stage_tries[i].pingpong;
            cdng_sraw_idx_va       = cdng_sraw_buf_base + stage_bytes;
            cdng_sraw_hdr_va       = cdng_sraw_idx_va + CDNG_SRAW_IDX_BYTES;
            cdng_sraw_gyr_stage_va = cdng_sraw_hdr_va + CDNG_SRAW_HDR_BYTES;
            return 1;
        }
    }
    return 0;
}

static void cdng_sraw_init_clip_uid(uint32_t clip_idx, uint64_t mono_us, const cdng_exif_meta_t *ex) {
    uint8_t seed[24];
    cdng_wr64(seed + 0u, mono_us);
    cdng_wr32(seed + 8u, clip_idx + 1u);
    cdng_wr32(seed + 12u, ex ? ex->body_serial_u32 : 0xA7040658u);
    cdng_wr16(seed + 16u, ex ? ex->rtc_year : 2026u);
    seed[18] = ex ? ex->rtc_month : 12u;
    seed[19] = ex ? ex->rtc_day : 23u;
    seed[20] = ex ? ex->rtc_hour : 0u;
    seed[21] = ex ? ex->rtc_minute : 0u;
    seed[22] = ex ? ex->rtc_second : 0u;
    seed[23] = (uint8_t)(cdng_state_seq & 0xFFu);
    uint64_t uid = cdng_fnv1a64(seed, sizeof(seed));
    if (uid == 0ULL) uid = 0xA704524157000001ULL;
    cdng_sraw_clip_uid = uid;
    static const char k_hex[16] = "0123456789ABCDEF";
    for (uint32_t i = 0u; i < 16u; i++) {
        cdng_sraw_clip_uid_hex[i] = k_hex[(uid >> ((15u - i) * 4u)) & 0x0Fu];
    }
    cdng_sraw_clip_uid_hex[16] = '\0';
}

static uint32_t cdng_sraw_default_mode_key(uint32_t res_id, uint32_t fps_id) {
    if (res_id == CDNG_RES_23K)     return (fps_id == CDNG_FPS_24P) ? 0x0BC0u : 0x0B20u;
    if (res_id == CDNG_RES_35K_OG)  return 0x5002u;
    if (res_id == CDNG_RES_S35_46K) return 0x0821u;
    if (res_id == CDNG_RES_58K_12X) return 0x0882u;
    if (res_id == CDNG_RES_7K_FF)   return (fps_id == CDNG_FPS_24P) ? 0x08C0u : 0x0880u;
    return (fps_id == CDNG_FPS_24P) ? 0x08C0u : 0x0880u;
}

static void cdng_sraw_default_geom(uint32_t res_id, uint32_t *out_w, uint32_t *out_h) {
    if (res_id == CDNG_RES_23K)          { *out_w = 2368u; *out_h = 1322u; }
    else if (res_id == CDNG_RES_35K_OG)  { *out_w = 3520u; *out_h = 2344u; }
    else if (res_id == CDNG_RES_S35_46K) { *out_w = 4736u; *out_h = 2644u; }
    else if (res_id == CDNG_RES_58K_12X) { *out_w = 5888u; *out_h = 3256u; }
    else if (res_id == CDNG_RES_7K_FF)   { *out_w = 7040u; *out_h = 3958u; }
    else                                 { *out_w = 7040u; *out_h = 4688u; }
}

static void cdng_sraw_default_active_offset(uint32_t res_id, uint32_t *out_ax, uint32_t *out_ay) {
    if (res_id == CDNG_RES_23K)         { *out_ax = 2u;  *out_ay = 4u; }
    else if (res_id == CDNG_RES_35K_OG) { *out_ax = 6u;  *out_ay = 4u; }
    else                                { *out_ax = 12u; *out_ay = 8u; }
}

static uint32_t cdng_sraw_p1_flags(const cdng_exif_meta_t *ex) {
    if (!ex) return 0u;
    uint32_t f = 0u;
    if (ex->iso > 0u)                                     f |= (1u << 1); /* P1_FLAG_ISO_VALID */
    if (ex->exp_time_num > 0u && ex->exp_time_den > 0u)   f |= (1u << 2); /* P1_FLAG_SHUTTER_VALID */
    if (ex->fno_x100 > 0u)                                f |= (1u << 3); /* P1_FLAG_FNUM_VALID */
    if (ex->fl_num > 0u && ex->fl_den > 0u)               f |= (1u << 4); /* P1_FLAG_FOCAL_VALID */
    if (ex->ev_bias_valid)                                f |= (1u << 5); /* P1_FLAG_EV_VALID */
    if (ex->wb_valid || ex->wb_kelvin > 0u)               f |= (1u << 6); /* P1_FLAG_WB_VALID */
    if (ex->lens_attached && ex->lens_model[0] != '\0')   f |= (1u << 7); /* P1_FLAG_LENS_VALID */
    if (f != 0u)                                          f |= (1u << 0); /* P1_FLAG_PRESENT */
    return f;
}

static uint16_t cdng_sraw_focal_x10(const cdng_exif_meta_t *ex) {
    if (!ex || ex->fl_num == 0u || ex->fl_den == 0u) return 0u;
    uint64_t v = ((uint64_t)ex->fl_num * 10ULL + ((uint64_t)ex->fl_den >> 1)) / (uint64_t)ex->fl_den;
    return (v <= 65535ULL) ? (uint16_t)v : 65535u;
}

static void cdng_sraw_copy_str(uint8_t *dst, size_t cap, const char *src) {
    if (!dst || !src || cap == 0u) return;
    for (size_t i = 0u; i + 1u < cap && src[i] != '\0'; i++) {
        dst[i] = (uint8_t)src[i];
    }
}

/* Stage one finalized 832 B CP Mlog slot into per-frame inline LMB gyro records.
 * min_vidx skips any earlier VSYNC inside the anchor slot (e.g. 60p 2-VSYNC slot -> VD K-1). */
static void cdng_sraw_gyro_stage_slot(const uint8_t *s, uint32_t min_vidx) {
    if (!s || cdng_sraw_gyr_stage_va == 0)
        return;
    uint16_t srate = cdng_rd16(s + 0x16u);
    if (srate < 1000u || srate > 4000u || s[0x34u] != 0u)
        return;
    /* v6.59 Fix #4a: CP Mlog +0x00 stores 24-bit monotonic slot counter in bits [31:8]! */
    uint32_t lseq = cdng_rd32(s + 0x00u) >> 8;
    /* Deduplicate repeated CP LMB gyro slots */
    if (cdng_sraw_has_lmb_seq && lseq == cdng_sraw_last_lmb_seq)
        return;
    int16_t bx = (int16_t)cdng_rd16(s + 0x4au);
    int16_t by = (int16_t)cdng_rd16(s + 0x4cu);
    int16_t bz = (int16_t)cdng_rd16(s + 0x4eu);
    uint32_t scnt = 0u;
    for (uint32_t b = 0u; b < 4u; b++) {
        const uint8_t *blk = s + 0x64u + b * 0xB4u;
        uint32_t cnt = ((uint32_t)blk[2] >> 4) & 0x0Fu;
        if (cnt > 11u) cnt = 11u;
        scnt += cnt;
    }
    if (scnt > 44u) scnt = 44u;
    uint32_t rec_sz = 28u + scnt * 12u;
    if (scnt > 0u &&
        cdng_sraw_gyr_stage_bytes + rec_sz <= CDNG_SRAW_GYRO_HEADROOM &&
        cdng_sraw_gyr_stage_slots < 255u) {
        uint8_t *out = cdng_sraw_gyr_stage_va + cdng_sraw_gyr_stage_bytes;
        cdng_bzero(out, rec_sz);
        /* 28 B LMB header <IIIhhhHBBBBI: lseq, rsv, fms_x1000, gbx, gby, gbz, vsub, scnt, vidx, f0, f1, pad */
        cdng_wr32(out + 0u,  lseq);
        cdng_wr32(out + 4u,  0u);
        cdng_wr32(out + 8u,  scnt * 500u);
        cdng_wr16(out + 12u, (uint16_t)bx);
        cdng_wr16(out + 14u, (uint16_t)by);
        cdng_wr16(out + 16u, (uint16_t)bz);
        out[20u] = (uint8_t)scnt;
        out[22u] = 0u;
        out[23u] = 0u;
        cdng_wr32(out + 24u, 0u);
        uint8_t  vidx = 0xFFu;
        uint16_t vsub = 0u;
        uint8_t *sp = out + 28u;
        uint32_t written = 0u;
        for (uint32_t b = 0u; b < 4u && written < scnt; b++) {
            const uint8_t *blk = s + 0x64u + b * 0xB4u;
            uint32_t cnt = ((uint32_t)blk[2] >> 4) & 0x0Fu;
            if (cnt > 11u) cnt = 11u;
            for (uint32_t k = 0u; k < cnt && written < scnt; k++) {
                const uint8_t *smp = blk + 3u + k * 16u;
                if (vidx == 0xFFu && written >= min_vidx && (smp[0] & 0x0Cu) == 0x0Cu) {
                    uint16_t sync_us = cdng_rd16(smp + 14u);
                    if (sync_us == 0xFFFFu) sync_us = 0u;
                    else if (sync_us > 500u) sync_us = 500u;
                    vidx = (uint8_t)written;
                    vsub = sync_us;
                }
                /* Store raw un-biased gx/gy/gz (SRAW Studio & sraw_to_cdng subtract gbx/gby/gbz!) */
                cdng_wr16(sp + 0u, cdng_rd16(smp + 7u));
                cdng_wr16(sp + 2u, cdng_rd16(smp + 9u));
                cdng_wr16(sp + 4u, cdng_rd16(smp + 11u));
                /* ax, ay, az = 0 (already zeroed) */
                sp += 12u;
                written++;
            }
        }
        cdng_wr16(out + 18u, vsub);
        out[21u] = vidx;
        cdng_sraw_gyr_stage_bytes += rec_sz;
        cdng_sraw_gyr_stage_slots += 1u;
        if (!cdng_sraw_has_lmb_seq) {
            __atomic_store_n(&cdng_sraw_first_lmb_seq, lseq, __ATOMIC_RELEASE);
            cdng_sraw_has_lmb_seq = 1u;
        }
        cdng_sraw_last_lmb_seq = lseq;
        uint32_t tot_sl = __atomic_load_n(&cdng_sraw_gyr_total_slots, __ATOMIC_RELAXED) + 1u;
        uint32_t tot_sm = __atomic_load_n(&cdng_sraw_gyr_total_samples, __ATOMIC_RELAXED) + scnt;
        __atomic_store_n(&cdng_sraw_gyr_total_slots, tot_sl, __ATOMIC_RELEASE);
        __atomic_store_n(&cdng_sraw_gyr_total_samples, tot_sm, __ATOMIC_RELEASE);
    }
}

/* Capture finalized 832 B CP Mlog slots into per-frame inline LMB gyro records while
 * simultaneously feeding cdng_gyro_drain_cp() for the companion .gcsv/.GCV sidecar! */
static int cdng_sraw_gyro_read_cb(uint64_t cp_phys, uint32_t bytes) {
    if (!cdng_pcidma_read_ctrl(cp_phys, bytes))
        return 0;
    if (cdng_gyr_in_backfill == 0u &&
        cp_phys >= (uint64_t)CDNG_CP_MLOG_SLOTS_VA &&
        bytes >= CDNG_GYRO_SLOT_READ_BYTES &&
        cdng_sraw_gyr_stage_va != 0) {
        cdng_sraw_gyro_stage_slot(cdng_dma_va + cdng_dma_ctrl_off, 0u);
    }
    return 1;
}

static void cdng_on_frame0_audio_tc(const cdng_exif_meta_t *exif_ptr, uint64_t t_vid_us,
                                    uint32_t fps_num, uint32_t fps_den, uint32_t do_audio) {
    cdng_apply_frame0_tc(t_vid_us, fps_num, fps_den);
    if (do_audio && t_vid_us != 0u) {
        if (exif_ptr && exif_ptr->rtc_valid) {
            char bwf_date[11];
            char bwf_time[9];
            cdng_format_bwf_datetime(exif_ptr, t_vid_us, bwf_date, bwf_time);
            cdng_audio_set_orig_datetime(bwf_date, bwf_time);
        }
        cdng_audio_mark_video_start(t_vid_us);
    }
}

static void cdng_ap_drain_gyro(int use_rdc6, const uint8_t *ctrl_va) {
    cdng_gyr_slot_sink = use_rdc6 ? cdng_sraw_gyro_stage_slot : 0;
    (void)cdng_gyro_drain_cp(use_rdc6 ? cdng_sraw_gyro_read_cb : cdng_pcidma_read_ctrl,
                             ctrl_va, CDNG_DMA_CTRL_BYTES);
}

/* Build exact 4096 B A7M4SRAW v3 File Header (offsets 0..415 populated, 416..4095 zero-padded) */
__attribute__((visibility("hidden")))
void cdng_sraw_build_file_header(uint8_t *hdr, uint64_t num_frames, uint64_t index_off,
                                 uint32_t part_start_frame, uint8_t slot) {
    cdng_bzero(hdr, CDNG_SRAW_HDR_BYTES);
    /* Core (0..63) */
    cdng_bcopy(hdr, "A7M4SRAW", 8u);
    cdng_wr32(hdr + 8u,  3u); /* ver = 3 */
    cdng_wr32(hdr + 12u, cdng_sraw_mode_key);
    cdng_wr32(hdr + 16u, cdng_sraw_width);
    cdng_wr32(hdr + 20u, cdng_sraw_height);
    cdng_wr32(hdr + 24u, cdng_sraw_active_w);
    cdng_wr32(hdr + 28u, cdng_sraw_active_h);
    cdng_wr64(hdr + 32u, (uint64_t)cdng_sraw_width * (uint64_t)cdng_sraw_height);
    cdng_wr64(hdr + 40u, num_frames);
    cdng_wr32(hdr + 48u, CDNG_ENC_TYPE_RDC6); /* raw_fmt = 6 */
    uint32_t fn = cdng_sraw_fps_num ? cdng_sraw_fps_num : 25000u;
    uint32_t fd = cdng_sraw_fps_den ? cdng_sraw_fps_den : 1000u;
    uint32_t vfc_us = (uint32_t)(((uint64_t)fd * 1000000ULL + ((uint64_t)fn >> 1)) / (uint64_t)fn);
    cdng_wr32(hdr + 52u, fn);
    cdng_wr32(hdr + 56u, fd);
    cdng_wr32(hdr + 60u, vfc_us);

    /* P0 (64..271) — hdr is already zero-initialized by cdng_bzero above */
    cdng_wr32(hdr + 64u, CDNG_SRAW_HDR_BYTES);
    cdng_wr32(hdr + 68u, CDNG_SRAW_FRM3_BYTES);
    cdng_wr32(hdr + 76u, 512u);   /* black = 512 */
    cdng_wr32(hdr + 80u, 65535u); /* white = 65535 */
    cdng_wr32(hdr + 84u, 12u);    /* bit_depth = 12 */
    cdng_wr32(hdr + 88u, 0x03u);  /* color_flags */
    cdng_wr32(hdr + 96u, (uint32_t)cdng_gyro_get_sync_adjust_frames()); /* v6.24 H7: 0 when anchored to VD K-1 */
    cdng_wr32(hdr + 100u, cdng_pack_smpte_bcd_u32(cdng_session_tc_start_f, part_start_frame,
                                                  fn, fd, cdng_session_tc_df));
    uint64_t part_bext_ref = 0ULL;
    if (cdng_session_tc_resolved != 0u) {
        uint32_t fps_int = (fn + (fd >> 1)) / fd;
        if (fps_int == 0u) fps_int = 25u;
        uint32_t day_f = (cdng_session_tc_df != 0u && (fps_int == 30u || fps_int == 60u))
                             ? ((fps_int == 60u) ? (24u * 215784u) : (24u * 107892u))
                             : (86400u * fps_int);
        uint32_t part_f = (uint32_t)(((uint64_t)cdng_session_tc_start_f + (uint64_t)part_start_frame) % (uint64_t)day_f);
        part_bext_ref = ((uint64_t)part_f * 48000ULL * (uint64_t)fd + (uint64_t)(fn >> 1)) / (uint64_t)fn;
    }
    cdng_wr64(hdr + 104u, part_bext_ref);  /* bext_time_ref matching .WAV! */
    cdng_wr32(hdr + 112u, CDNG_WAV_SAMPLE_RATE);
    cdng_wr16(hdr + 116u, CDNG_WAV_CHANNELS);
    cdng_wr16(hdr + 118u, CDNG_WAV_BITS_PER_SAMPLE);
    uint32_t media = cdng_usb_ssd_session ? 2u : 1u;
    cdng_wr32(hdr + 120u, ((uint32_t)(slot & 1u)) | (media << 8));

    const cdng_exif_meta_t *ex = cdng_sraw_clip_exif_valid ? &cdng_sraw_clip_exif : 0;
    cdng_wr32(hdr + 124u, (ex && ex->wb_kelvin > 0u) ? ex->wb_kelvin : 5600u);
    static const char k_sony[]  = "SONY";
    static const char k_model[] = "ILCE-7M4";
    cdng_sraw_copy_str(hdr + 128u, 16u, k_sony);
    cdng_sraw_copy_str(hdr + 144u, 32u, k_model);
    cdng_format_clip_name((char *)(hdr + 176u), cdng_clip_idx);
    cdng_format_sraw_stem((char *)(hdr + 208u), cdng_clip_idx);
    uint32_t wp = 0u;
    while (wp < 24u && hdr[208u + wp] != 0u) wp++;
    cdng_bcopy(hdr + 208u + wp, ".WAV", 4u);
    if (ex && ex->rtc_valid) {
        cdng_format_bwf_datetime(ex, ex->mono_anchor_us, (char *)(hdr + 240u), (char *)(hdr + 251u));
        hdr[250u] = ' ';
    }
    cdng_wr64(hdr + 264u, index_off);

    /* P1 (272..363) */
    if (ex) {
        cdng_sraw_copy_str(hdr + 272u, 64u, ex->lens_model);
        cdng_wr32(hdr + 336u, cdng_sraw_p1_flags(ex));
        cdng_wr32(hdr + 340u, ex->iso);
        cdng_wr32(hdr + 344u, ex->exp_time_num);
        cdng_wr32(hdr + 348u, ex->exp_time_den);
        cdng_wr16(hdr + 352u, ex->fno_x100);
        cdng_wr16(hdr + 354u, cdng_sraw_focal_x10(ex));
        int16_t ev100 = (int16_t)(ex->ev_bias_x10 * 10);
        cdng_wr16(hdr + 356u, (uint16_t)ev100);
        hdr[358u] = ex->wb_mode;
        hdr[359u] = ex->exp_mode;
        hdr[363u] = ex->lens_attached;
    }

    /* P2 (364..415) */
    cdng_wr64(hdr + 364u, cdng_sraw_clip_uid);
    cdng_wr32(hdr + 372u, 2000u);
    cdng_wr32(hdr + 376u, CDNG_SRAW_SCALE_GYRO_F32);
    cdng_wr32(hdr + 380u, CDNG_SRAW_SCALE_ACCEL_F32);
    cdng_wr16(hdr + 396u, (uint16_t)CDNG_SRAW_DLY_GYRO_US);
    cdng_wr16(hdr + 398u, 1u); /* ts_res_us = 1 */
    cdng_wr32(hdr + 400u, __atomic_load_n(&cdng_sraw_gyr_total_slots, __ATOMIC_ACQUIRE));
    cdng_wr32(hdr + 404u, __atomic_load_n(&cdng_sraw_gyr_total_samples, __ATOMIC_ACQUIRE));
    cdng_wr32(hdr + 408u, __atomic_load_n(&cdng_sraw_first_lmb_seq, __ATOMIC_ACQUIRE));
    uint32_t g_s = 0u, g_b = 0u, g_d = 0u;
    uint16_t g_o = 0u;
    cdng_gyro_get_telemetry(&g_s, &g_b, &g_d, &g_o);
    cdng_wr32(hdr + 412u, g_d);

    /* Optional A7M4SRAW active-crop origin extension (+416..+423; 100% ignored by SRAW Studio) */
    uint32_t acrp_x = cdng_sraw_active_x & ~1u;
    uint32_t acrp_y = cdng_sraw_active_y & ~1u;
    if (acrp_x + cdng_sraw_active_w > cdng_sraw_width || acrp_x > 65534u) acrp_x = 0u;
    if (acrp_y + cdng_sraw_active_h > cdng_sraw_height || acrp_y > 65534u) acrp_y = 0u;
    cdng_wr32(hdr + 416u, CDNG_SRAW_ACRP_MAGIC); /* "ACRP" */
    cdng_wr16(hdr + 420u, (uint16_t)acrp_x);
    cdng_wr16(hdr + 422u, (uint16_t)acrp_y);
}

/* Build exact 64 B FRM3 per-frame header */
static void cdng_sraw_build_frm3(uint8_t *frm, uint32_t seq, uint32_t payload_len,
                                 const uint8_t *payload_ptr, uint16_t gyro_bytes,
                                 uint8_t gyro_slots, uint64_t ts_us,
                                 const cdng_exif_meta_t *ex, uint32_t lmb_seq) {
    cdng_bzero(frm, CDNG_SRAW_FRM3_BYTES);
    cdng_wr32(frm + 0u,  0x334D5246u); /* "FRM3" */
    cdng_wr32(frm + 4u,  seq);
    cdng_wr32(frm + 8u,  payload_len);
    cdng_wr16(frm + 12u, gyro_bytes);
    frm[14u] = gyro_slots;
    frm[15u] = 0u;
    cdng_wr64(frm + 16u, ts_us * 1000ULL);
    size_t hlen = (payload_len < 4096u) ? (size_t)payload_len : 4096u;
    cdng_wr64(frm + 24u, cdng_fnv1a64(payload_ptr, hlen));
    if (ex) {
        cdng_wr32(frm + 32u, ex->iso);
        cdng_wr32(frm + 36u, ex->exp_time_num);
        cdng_wr32(frm + 40u, ex->exp_time_den);
        cdng_wr16(frm + 44u, ex->fno_x100);
        cdng_wr16(frm + 46u, cdng_sraw_focal_x10(ex));
        int16_t ev100 = (int16_t)(ex->ev_bias_x10 * 10);
        cdng_wr16(frm + 48u, (uint16_t)ev100);
        cdng_wr16(frm + 50u, (uint16_t)((ex->wb_kelvin <= 65535u) ? ex->wb_kelvin : 65535u));
        frm[52u] = 0u; /* ab */
        frm[53u] = 0u; /* gm */
        frm[54u] = ex->wb_mode;
        frm[55u] = ex->exp_mode;
        cdng_wr32(frm + 56u, cdng_sraw_p1_flags(ex));
    }
    cdng_wr32(frm + 60u, lmb_seq);
}

/* Stamp exact 16-hex clip_uid into C0001.WAV BWF bext+288 without splitting 2 MiB RU writes */
static int32_t cdng_plt_write_wav_uid(void *h, const void *buf, uint32_t len) {
    if (len >= CDNG_WAV_HEADER_BYTES && cdng_sraw_clip_uid_hex[0] != '\0') {
        const uint8_t *b = (const uint8_t *)buf;
        if (b[0] == 'R' && b[1] == 'I' && b[2] == 'F' && b[3] == 'F' &&
            b[12] == 'b' && b[13] == 'e' && b[14] == 'x' && b[15] == 't') {
            int already = 1;
            for (uint32_t i = 0u; i < 16u; i++) {
                if (b[20u + 288u + i] != (uint8_t)cdng_sraw_clip_uid_hex[i]) {
                    already = 0;
                    break;
                }
            }
            if (!already) {
                if (len == CDNG_WAV_HEADER_BYTES) {
                    uint8_t patched[CDNG_WAV_HEADER_BYTES];
                    cdng_bcopy(patched, b, CDNG_WAV_HEADER_BYTES);
                    cdng_bzero(patched + 20u + 288u, 32u);
                    cdng_bcopy(patched + 20u + 288u, cdng_sraw_clip_uid_hex, 16u);
                    return fsys_write_plt(h, patched, len);
                }
                /* Initial 2 MiB RU staging flush (writable RAM): stamp in-place to keep single 2 MiB Fsys_Write! */
                uint8_t *wb = (uint8_t *)(uintptr_t)buf;
                cdng_bzero(wb + 20u + 288u, 32u);
                cdng_bcopy(wb + 20u + 288u, cdng_sraw_clip_uid_hex, 16u);
            }
        }
    }
    return fsys_write_plt(h, buf, len);
}

/* ============================================================================
 * 2c. 3-Core Async NEON Copy Dispatcher & Inflight Pack/Copy Completion
 * ============================================================================ */
/* Shared 3-core async NEON non-temporal DMM -> wring copy dispatcher (RDC6 kind=1 so
 * 3c-Copy(N-1) overlaps 100% with DMA(N+1)!) */
static void cdng_pack_wait_inflight(void);

__attribute__((noinline))
static void cdng_dispatch_3c_memcpy_nt_async(uint8_t *dst, const uint8_t *src_dmm, size_t nbytes,
                                             uint32_t kind, uint32_t dma_slot,
                                             uint32_t wr_head, uint32_t slot_idx,
                                             uint32_t frame_idx) {
    int cached      = (cdng_dma_is_cached != 0u);
    int split_civac = (cached && (((uintptr_t)src_dmm & 63u) == 0u)) ? 1 : 0;
    if (cached && !split_civac) {
        cdng_dcache_civac_range(src_dmm, nbytes);
    }
    cdng_bzero(&cdng_tile_work, sizeof(cdng_tile_work));
    cdng_tile_work.dst         = dst;
    cdng_tile_work.src         = src_dmm;
    cdng_tile_work.total_units = (uint32_t)nbytes;
    cdng_tile_work.tile_units  = cdng_memcpy_tile_bytes(nbytes);
    cdng_tile_work.do_civac    = split_civac ? 1u : 0u;
    cdng_tile_work.job_kind    = CDNG_JOB_MEMCPY_NT;

    uint64_t t_disp = cdng_monotonic_us();
    cdng_dispatch_tile_helpers(3u, cdng_inflight_jseq);
    cdng_inflight_valid         = 1u;
    cdng_inflight_is_rdc6       = kind;
    cdng_inflight_dma_slot      = dma_slot;
    cdng_inflight_wring_head    = wr_head;
    cdng_inflight_wring_slot    = slot_idx;
    cdng_inflight_frame_idx     = frame_idx;
    cdng_inflight_n_helpers     = 3u;
    cdng_inflight_expect_packed = nbytes;
    cdng_inflight_t_start_us    = t_disp;
}

/* Complete any async 3-core NEON frame packing (kind=0) OR RDC6 copy (kind=1) */
static void cdng_pack_wait_inflight(void) {
    if (!cdng_inflight_valid) return;
    size_t   packed     = 0u;
    uint64_t t_done_max = 0u;
    cdng_wait_helpers(cdng_inflight_n_helpers, cdng_inflight_jseq, &packed, &t_done_max);
    if (t_done_max < cdng_inflight_t_start_us) {
        t_done_max = cdng_monotonic_us();
    }
    uint64_t dur_us = (t_done_max >= cdng_inflight_t_start_us) ? (t_done_max - cdng_inflight_t_start_us) : 0u;
    cdng_pack_us_sum += dur_us;
    cdng_pack_us_cnt++;
    uint32_t kind = cdng_inflight_is_rdc6;
    cdng_inflight_valid   = 0u;
    cdng_inflight_is_rdc6 = 0u;

    if (packed != cdng_inflight_expect_packed) {
        __atomic_store_n(&cdng_last_errno, CDNG_EINVAL, __ATOMIC_RELEASE);
        __atomic_add_fetch(&cdng_io_errors, 1u, __ATOMIC_RELAXED);
        __atomic_add_fetch(&cdng_frames_dropped, 1u, __ATOMIC_RELAXED);
        return;
    }

    uint8_t *slot_buf = cdng_wring_base + CDNG_SCRATCH_BYTES +
                        (size_t)cdng_inflight_wring_slot * cdng_wring_slot_stride;
    cdng_wring_meta_t *m = &cdng_wring_meta[cdng_inflight_wring_slot];

    if (kind == 1u) {
        cdng_llc_copy_us_sum += dur_us;
        cdng_llc_copy_us_cnt++;
        uint8_t *frame_buf = slot_buf + (size_t)cdng_inflight_rdc_page_off;
        uint8_t *pay_dst   = frame_buf + CDNG_SRAW_FRM3_BYTES;
        /* v6.59 Fix #2: Hash pay_dst & build FRM3 strictly AFTER 3-core copy completes! */
        cdng_sraw_build_frm3(frame_buf, cdng_inflight_frame_idx, cdng_inflight_rdc_pay_len,
                             pay_dst, cdng_inflight_rdc_g_bytes, cdng_inflight_rdc_g_slots,
                             cdng_inflight_rdc_t_dma1,
                             cdng_inflight_rdc_has_exif ? &cdng_inflight_rdc_exif : 0,
                             cdng_inflight_rdc_lmb_seq);
        m->total_bytes      = CDNG_SRAW_FRM3_BYTES + cdng_inflight_rdc_pay_len +
                              (uint32_t)cdng_inflight_rdc_g_bytes;
        m->sraw_payload_len = cdng_inflight_rdc_pay_len;
        m->sraw_seq         = cdng_inflight_frame_idx;
        m->sraw_gyro_bytes  = cdng_inflight_rdc_g_bytes;
        m->sraw_page_off    = cdng_inflight_rdc_page_off;
        m->sraw_gyro_slots  = cdng_inflight_rdc_g_slots;
        m->sraw_flags       = 0u;
        cdng_enqueued_frames = cdng_inflight_frame_idx + 1u;
        __atomic_store_n(&cdng_wring_head, cdng_inflight_wring_head + 1u, __ATOMIC_RELEASE);
        cdng_futex_wake_one(&cdng_wring_head);
        return;
    }

    if (!cdng_format_frame_path(m->path, cdng_active_slot, cdng_clip_idx, cdng_inflight_frame_idx + 1u)) {
        __atomic_store_n(&cdng_last_errno, CDNG_ENODEV, __ATOMIC_RELEASE);
        __atomic_add_fetch(&cdng_io_errors, 1u, __ATOMIC_RELAXED);
        __atomic_add_fetch(&cdng_frames_dropped, 1u, __ATOMIC_RELAXED);
        return;
    }
    m->total_bytes = (uint32_t)cdng_pad_dng_io(slot_buf, (size_t)CDNG_HEADER_BYTES + packed,
                                               cdng_inflight_wring_slot);
    cdng_enqueued_frames = cdng_inflight_frame_idx + 1u;
    __atomic_store_n(&cdng_wring_head, cdng_inflight_wring_head + 1u, __ATOMIC_RELEASE);
    cdng_futex_wake_one(&cdng_wring_head);
}

/* Non-blocking commit of any completed async 3-core NEON frame (avoids 1-frame writer latency!) */
static void cdng_pack_try_commit_inflight(void) {
    if (!cdng_inflight_valid) return;
    for (uint32_t h = 0u; h < cdng_inflight_n_helpers; h++) {
        if (__atomic_load_n(&cdng_pack_done_seq[h], __ATOMIC_ACQUIRE) != cdng_inflight_jseq[h])
            return;
    }
    cdng_pack_wait_inflight();
}

/* Wrap-safe unsigned 32-bit sequence ordering: returns 1 iff a is strictly newer than b */
static inline int cdng_seq_after(uint32_t a, uint32_t b) {
    return (a != b && (uint32_t)(a - b) < 0x80000000u) ? 1 : 0;
}

/* Predict exact 4 KiB page phase (foff & 4095) of Frame N inside .SRAW part (accounting for
 * Route B 64 GiB exFAT vs PrFILE2 3.8 GiB roll) so frame body in wring aligns 1:1 with 4 KiB
 * /dev/sda O_DIRECT boundaries with zero mid-frame copies! */
static uint64_t cdng_sraw_active_roll_limit(void) {
    if (cdng_sraw_roll_limit_override != 0ULL)
        return cdng_sraw_roll_limit_override;
    return (__atomic_load_n(&cdng_route_b_armed, __ATOMIC_ACQUIRE) != 0u)
               ? CDNG_SRAW_ROLL_LIMIT_EXFAT : CDNG_SRAW_ROLL_LIMIT_DEFAULT;
}

static uint16_t cdng_sraw_next_page_off(uint32_t total_bytes) {
    uint64_t roll_lim = cdng_sraw_active_roll_limit();
    uint64_t proj_idx = (uint64_t)CDNG_SRAW_INDX_HDR_BYTES +
                        ((uint64_t)cdng_sraw_pred_part_frames + 1ULL) * (uint64_t)CDNG_SRAW_INDX_ENT_BYTES +
                        (uint64_t)CDNG_SRAW_GYRO_HEADROOM + 8192ULL;
    if (cdng_sraw_pred_part_frames > 0u &&
        (cdng_sraw_pred_part_frames >= CDNG_SRAW_MAX_IDX_ENTRIES ||
         cdng_sraw_pred_file_pos + (uint64_t)total_bytes + proj_idx > roll_lim)) {
        cdng_sraw_pred_file_pos    = (uint64_t)CDNG_SRAW_HDR_BYTES;
        cdng_sraw_pred_part_frames = 0u;
    }
    uint16_t page_off = (uint16_t)(cdng_sraw_pred_file_pos & 4095ULL);
    cdng_sraw_pred_file_pos += (uint64_t)total_bytes;
    cdng_sraw_pred_part_frames++;
    return page_off;
}

/* Exact A7M4 IMX710 frame period (rounded us) & 1-VD exposure timestamp alignment. */
static uint32_t cdng_cp_frame_period_us(uint16_t fps_code) {
    uint32_t fn = 25000u, fd = 1000u;
    cdng_fps_from_code(fps_code, &fn, &fd);
    return (uint32_t)(((uint64_t)fd * 1000000ULL + ((uint64_t)fn >> 1)) / (uint64_t)fn);
}

static uint64_t cdng_frame_ts_1vd(uint64_t t_dma1) {
    if (t_dma1 == 0ULL) return 0ULL;
    uint64_t vfc_us = (uint64_t)cdng_cp_frame_period_us(cdng_cfg.fps_code);
    return (t_dma1 > vfc_us) ? (t_dma1 - vfc_us) : 1ULL;
}

/* v6.18 Strict delta==0 Post-Capture Overwrite Fence (paired with CP 1-VD deferred publish):
 *   CP publishes Image_{K-1} (phys[(K-1)%2]) at VD K, giving a guaranteed tear-free 1.0*T_frame
 *   window until VD K+1 when Image_{K+1} begins overwriting phys[(K-1)%2] AND head_seq advances
 *   to pick_seq + 1. Require head_after == pick_seq (delta == 0) with no torn or newer slot! */
__attribute__((visibility("hidden"), noinline))
int cdng_cp_post_dma_fence_ok(uint32_t pick_seq, uint32_t pick_phys_lo, uint32_t pick_phys_hi,
                              uint64_t t_dma1) {
    (void)pick_phys_lo;
    (void)pick_phys_hi;
    __asm__ volatile("dmb ish" ::: "memory");
    if (!cdng_pcidma_read_ctrl((uint64_t)CDNG_CP_RING_VA, (uint32_t)sizeof(cdng_cp_ring_t)))
        return 0;
    __asm__ volatile("dmb ish" ::: "memory");

    const uint8_t *ctrl_va = cdng_dma_va + cdng_dma_ctrl_off;
    cdng_cp_ring_t ring_after;
    cdng_fast_copy((uint8_t *)&ring_after, ctrl_va, sizeof(ring_after));
    cdng_diag_dma_ring_reads++;

    if (ring_after.hdr.magic != CDNG_RING_MAGIC ||
        ring_after.hdr.version != CDNG_RING_VERSION) {
        cdng_diag_ring_magic_miss++;
        return 0;
    }

    uint32_t head_after = ring_after.hdr.head_seq;
    cdng_diag_cp_head_seq = head_after;
    if (head_after != pick_seq) {
        return 0;
    }
    for (uint32_t i = 0u; i < CDNG_CP_RING_CAP; i++) {
        const cdng_frame_desc_t *d = &ring_after.slots[i];
        if (d->commit_lo != d->commit_hi) {
            return 0;
        }
        if (d->commit_lo != 0u && d->commit_lo == d->seq &&
            cdng_seq_after(d->seq, pick_seq)) {
            return 0;
        }
    }
    if (t_dma1 != 0ULL) {
        cdng_prev_poll_seq = head_after;
        cdng_prev_poll_us  = t_dma1;
    }
    return 1;
}

int ap_cdng_capture_step(void) {
    cdng_capture_retry_now = 0u;
    /* Always commit completed inflight 1:1 / RDC6 frames immediately so writer_thread never stalls! */
    cdng_pack_try_commit_inflight();

    if (!__atomic_load_n(&cdng_rec_active, __ATOMIC_ACQUIRE) || !cdng_dma_va || cdng_pcidma_fd <= 0)
        return 0;
    if (!__atomic_load_n(&cdng_cp_ready, __ATOMIC_ACQUIRE))
        return 0;

    uint8_t *ctrl_va = cdng_dma_va + cdng_dma_ctrl_off;
    uint64_t t_poll_pre = cdng_monotonic_us();

    /* 1a. Fast 64 B CP ring header poll (P1-1: single PCIDMA ioctl on idle polls!) */
    if (!cdng_pcidma_read_ctrl((uint64_t)CDNG_CP_RING_VA, (uint32_t)sizeof(cdng_ring_hdr_t)))
        return -1;
    cdng_ring_hdr_t fast_hdr;
    cdng_fast_copy((uint8_t *)&fast_hdr, ctrl_va, sizeof(fast_hdr));
    cdng_diag_dma_ring_reads++;

    cdng_diag_cp_ring_magic   = fast_hdr.magic;
    cdng_diag_cp_mode         = fast_hdr.mode;
    cdng_diag_cp_head_seq     = fast_hdr.head_seq;
    cdng_diag_cp_drop_count   = fast_hdr.drop_count;
    cdng_diag_cp_sel_ov_cnt   = fast_hdr.sel_override_cnt;
    cdng_diag_cp_dmm_prom_cnt = fast_hdr.dmm_promote_cnt;
    cdng_diag_cp_memid_in     = fast_hdr.last_memid_in;
    cdng_diag_cp_memid_out    = fast_hdr.last_memid_out;
    cdng_diag_cp_enc_type     = fast_hdr.last_enc_type;
    cdng_diag_cp_flags        = fast_hdr.flags;
    cdng_diag_cp_hook3_diag   = fast_hdr.hook3_diag;

    if (fast_hdr.magic != CDNG_RING_MAGIC || fast_hdr.version != CDNG_RING_VERSION) {
        cdng_diag_ring_magic_miss++;
        return 0;
    }

    uint32_t async_on     = __atomic_load_n(&cdng_writer_active, __ATOMIC_ACQUIRE);
    int      use_rdc6     = (async_on != 0u && cdng_session_compress == CDNG_COMPRESS_RDC6) ? 1 : 0;
    int      clip_started = (cdng_enqueued_frames > 0u || cdng_inflight_valid != 0u) ? 1 : 0;
    int      gyro_drained = 0;

    /* 2. Rate-limited 2000 Hz CP Gyroscope Mlog drain (>= 15 ms, BEFORE idle/wring-full returns
     *    so >200 ms write stalls NEVER lose gyro while cutting idle gyro ioctls by ~97%!;
     *    bypass rate-limit while H7 Frame-0 active_slot flip is pending for <1 ms flip accuracy!) */
    if (async_on && clip_started &&
        (cdng_gyr_wait_active != 0u ||
         cdng_last_gyro_drain_us == 0ULL || t_poll_pre == 0ULL ||
         t_poll_pre < cdng_last_gyro_drain_us ||
         (t_poll_pre - cdng_last_gyro_drain_us) >= CDNG_GYRO_DRAIN_MIN_US)) {
        cdng_ap_drain_gyro(use_rdc6, ctrl_va);
        cdng_last_gyro_drain_us = t_poll_pre;
        gyro_drained = 1;
    }

    /* Fast idle exit when head_seq has not advanced (avoid 2x 608 B PCIDMA ioctls!) */
    if (fast_hdr.head_seq == 0u ||
        (cdng_last_frame_seq != 0u && !cdng_seq_after(fast_hdr.head_seq, cdng_last_frame_seq))) {
        if (fast_hdr.head_seq == 0u && fast_hdr.hook3_diag != 0u) {
            if (cdng_pcidma_read_ctrl((uint64_t)CDNG_CP_DIAG_VA, (uint32_t)sizeof(cdng_cp_diag_t))) {
                cdng_fast_copy((uint8_t *)&cdng_diag_snap_b, ctrl_va, sizeof(cdng_cp_diag_t));
                cdng_diag_cp_hook3_calls    = cdng_diag_snap_b.hook3_calls;
                cdng_diag_cp_hook3_rej_mask = cdng_diag_snap_b.hook3_rej_mask;
                cdng_diag_cp_hook3_last_wh  = cdng_diag_snap_b.last_wh;
                cdng_diag_cp_hook3_phys_lo  = cdng_diag_snap_b.last_phys_lo;
                cdng_diag_cp_hook3_phys_hi  = cdng_diag_snap_b.last_phys_hi;
                cdng_diag_cp_hook3_buf_sz   = cdng_diag_snap_b.last_buf_sz;
                cdng_diag_cp_hook3_pub_ok   = cdng_diag_snap_b.hook3_pub_ok;
            }
        }
        if (t_poll_pre != 0ULL) {
            cdng_prev_poll_seq = fast_hdr.head_seq;
            cdng_prev_poll_us  = t_poll_pre;
        }
        return 0;
    }

    /* 1b. head_seq advanced -> fetch full 608 B CP ring + Hook 3 diag (retry ONLY on torn slot!) */
    const cdng_frame_desc_t *newest = 0;
    for (int attempt = 0; attempt < 3; attempt++) {
        if (!cdng_pcidma_read_ctrl((uint64_t)CDNG_CP_RING_VA, CDNG_CP_RING_TOTAL_BYTES))
            return -1;
        cdng_fast_copy((uint8_t *)&cdng_ring_snap_b, ctrl_va, sizeof(cdng_cp_ring_t));
        cdng_fast_copy((uint8_t *)&cdng_diag_snap_b, ctrl_va + sizeof(cdng_cp_ring_t), sizeof(cdng_cp_diag_t));

        cdng_diag_cp_ring_magic     = cdng_ring_snap_b.hdr.magic;
        cdng_diag_cp_mode           = cdng_ring_snap_b.hdr.mode;
        cdng_diag_cp_head_seq       = cdng_ring_snap_b.hdr.head_seq;
        cdng_diag_cp_drop_count     = cdng_ring_snap_b.hdr.drop_count;
        cdng_diag_cp_sel_ov_cnt     = cdng_ring_snap_b.hdr.sel_override_cnt;
        cdng_diag_cp_dmm_prom_cnt   = cdng_ring_snap_b.hdr.dmm_promote_cnt;
        cdng_diag_cp_memid_in       = cdng_ring_snap_b.hdr.last_memid_in;
        cdng_diag_cp_memid_out      = cdng_ring_snap_b.hdr.last_memid_out;
        cdng_diag_cp_enc_type       = cdng_ring_snap_b.hdr.last_enc_type;
        cdng_diag_cp_flags          = cdng_ring_snap_b.hdr.flags;
        cdng_diag_cp_hook3_diag     = cdng_ring_snap_b.hdr.hook3_diag;
        cdng_diag_cp_hook3_calls    = cdng_diag_snap_b.hook3_calls;
        cdng_diag_cp_hook3_rej_mask = cdng_diag_snap_b.hook3_rej_mask;
        cdng_diag_cp_hook3_last_wh  = cdng_diag_snap_b.last_wh;
        cdng_diag_cp_hook3_phys_lo  = cdng_diag_snap_b.last_phys_lo;
        cdng_diag_cp_hook3_phys_hi  = cdng_diag_snap_b.last_phys_hi;
        cdng_diag_cp_hook3_buf_sz   = cdng_diag_snap_b.last_buf_sz;
        cdng_diag_cp_hook3_pub_ok   = cdng_diag_snap_b.hook3_pub_ok;

        if (cdng_ring_snap_b.hdr.magic != CDNG_RING_MAGIC ||
            cdng_ring_snap_b.hdr.version != CDNG_RING_VERSION) {
            cdng_diag_ring_magic_miss++;
            return 0;
        }

        newest = 0;
        int saw_torn = 0;
        for (uint32_t i = 0u; i < CDNG_CP_RING_CAP; i++) {
            const cdng_frame_desc_t *d = &cdng_ring_snap_b.slots[i];
            if (d->commit_lo != d->commit_hi || (d->commit_lo != 0u && d->commit_lo != d->seq)) {
                saw_torn = 1;
            } else if (d->commit_lo != 0u &&
                       (cdng_last_frame_seq == 0u || cdng_seq_after(d->seq, cdng_last_frame_seq))) {
                if (!newest || cdng_seq_after(d->seq, newest->seq)) {
                    newest = d;
                }
            }
        }
        if (newest && !saw_torn) {
            break;
        }
    }

    /* 3. v6.61 Stage 1 — Pre-Capture Freshness Skip (Zero Stale Lag-1/Lag-2 Catch-Up Drain!):
     *    CP uses a 2-slot physical DMM ping-pong ring (phys[0], phys[1]). Whenever AP falls behind,
     *    any queued descriptor older than head_seq (or sharing phys_addr with a newer slot) is ALREADY
     *    subject to CP reuse for Frame (head_seq + 1). Never drain stale backlog at 9-10 ms catch-up
     *    cadence; always skip straight to the freshest committed frame! */
    __asm__ volatile("dmb ish" ::: "memory");
    uint32_t head_seq = cdng_ring_snap_b.hdr.head_seq;
    uint64_t t_snap_before = cdng_monotonic_us();
    if (cdng_prev_poll_seq != 0u && cdng_prev_poll_us != 0ULL &&
        head_seq == cdng_prev_poll_seq + 1u && t_snap_before >= cdng_prev_poll_us &&
        (t_snap_before - cdng_prev_poll_us) <= 1000ULL) {
        cdng_phase_seq = head_seq;
        cdng_phase_us  = cdng_prev_poll_us;
    }
    if (t_poll_pre != 0ULL) {
        cdng_prev_poll_seq = head_seq;
        cdng_prev_poll_us  = t_poll_pre;
    }
    if (head_seq != cdng_seen_head_seq) {
        cdng_seen_head_seq = head_seq;
        cdng_seen_head_us  = t_snap_before;
    }
    if (!newest) {
        return 0;
    }

    /* Verify newest has not already been superseded by head_seq or another slot sharing phys_addr */
    int newest_stale = ((uint32_t)(head_seq - newest->seq) >= (CDNG_CP_DMM_RING_SLOTS - 1u)) ? 1 : 0;
    if (!newest_stale) {
        for (uint32_t i = 0u; i < CDNG_CP_RING_CAP; i++) {
            const cdng_frame_desc_t *o = &cdng_ring_snap_b.slots[i];
            if (o != newest && o->commit_lo != 0u && o->commit_lo == o->commit_hi &&
                o->commit_lo == o->seq && cdng_seq_after(o->seq, newest->seq) &&
                o->phys_lo == newest->phys_lo && o->phys_hi == newest->phys_hi) {
                newest_stale = 1;
                break;
            }
        }
    }
    if (newest_stale) {
        uint32_t adv_to = cdng_seq_after(head_seq, newest->seq) ? head_seq : newest->seq;
        if (cdng_last_frame_seq != 0u && cdng_seq_after(adv_to, cdng_last_frame_seq)) {
            __atomic_add_fetch(&cdng_frames_dropped, adv_to - cdng_last_frame_seq, __ATOMIC_RELAXED);
        }
        cdng_last_frame_seq       = adv_to;
        cdng_wring_stall_head_seq = 0u;
        return 0;
    }
    const cdng_frame_desc_t *pick = newest;

    /* Start beep preroll gate (360 ms when Audio Signals ON; 0 ms in Silent Mode) */
    if (async_on) {
        uint64_t gate_us = __atomic_load_n(&cdng_beep_gate_us, __ATOMIC_ACQUIRE);
        if (gate_us != 0u) {
            uint64_t now_us = cdng_monotonic_us();
            if (now_us != 0u && now_us < gate_us) {
                cdng_last_frame_seq       = pick->seq;
                cdng_wring_stall_head_seq = 0u;
                return 0;
            }
            __atomic_store_n(&cdng_beep_gate_us, 0u, __ATOMIC_RELEASE);
        }

        /* Check async wring free capacity BEFORE consuming cdng_last_frame_seq:
         * if a slot frees within a few ms while pick->seq is still fresh, we capture it cleanly;
         * if CP moves on while wring stays full, Pre-Capture Freshness Skip counts the exact
         * skipped delta when wring frees (or cleanup: flushes cdng_wring_stall_head_seq on stop)! */
        uint32_t pre_pending = cdng_inflight_valid ? 1u : 0u;
        uint32_t pre_head = __atomic_load_n(&cdng_wring_head, __ATOMIC_RELAXED) + pre_pending;
        uint32_t pre_tail = __atomic_load_n(&cdng_wring_tail, __ATOMIC_ACQUIRE);
        if (!cdng_wring_base || cdng_wring_slots == 0u || (pre_head - pre_tail) >= cdng_wring_slots) {
            cdng_wring_stall_head_seq = pick->seq;
            return 0;
        }
    }

    /* Pre-DMA Age Guard (v6.62, tuned v6.19 -> 1.5 ms): skip already-doomed frames (e.g.
     * 3.5K OG ~2.65 ms / 4.6K ~2.8 ms / 5.8K / 7K where est_dma >= 1.5 ms) that sat in the CP
     * ring while wring was full, before wasting PCIe DMA on a frame the strict delta==0 fence
     * would discard! When wring is healthy, age_us == 0 and est_dma <= 15 ms < 16.68 ms (59.94p),
     * so this guard NEVER false-drops healthy frames. */
    if (async_on && clip_started && cdng_dma_us_cnt > 0u &&
        pick->seq == cdng_seen_head_seq && cdng_seen_head_us != 0u &&
        t_snap_before >= cdng_seen_head_us) {
        uint64_t est_dma = cdng_dma_us_sum / (uint64_t)cdng_dma_us_cnt;
        if (est_dma >= 1500ULL) {
            if (est_dma > 15000ULL) est_dma = 15000ULL;
            uint64_t age_us   = t_snap_before - cdng_seen_head_us;
            uint64_t deadline = (uint64_t)cdng_cp_frame_period_us(cdng_cfg.fps_code);
            if (age_us + est_dma > deadline) {
                cdng_wring_stall_head_seq = 0u;
                if (cdng_last_frame_seq != 0u && cdng_seq_after(pick->seq, cdng_last_frame_seq)) {
                    __atomic_add_fetch(&cdng_frames_dropped, pick->seq - cdng_last_frame_seq, __ATOMIC_RELAXED);
                } else {
                    __atomic_add_fetch(&cdng_frames_dropped, 1u, __ATOMIC_RELAXED);
                }
                cdng_last_frame_seq = pick->seq;
                cdng_diag_fence_discards++;
                return 0;
            }
        }
    }

    cdng_wring_stall_head_seq = 0u;
    if (cdng_last_frame_seq != 0u && cdng_seq_after(pick->seq, cdng_last_frame_seq + 1u)) {
        __atomic_add_fetch(&cdng_frames_dropped, pick->seq - cdng_last_frame_seq - 1u, __ATOMIC_RELAXED);
    }
    cdng_last_frame_seq = pick->seq;

    cdng_diag_last_phys_lo  = pick->phys_lo;
    cdng_diag_last_phys_hi  = pick->phys_hi;
    cdng_diag_last_buf_size = pick->buf_size;
    cdng_diag_last_canvas_w = pick->canvas_w;
    cdng_diag_last_canvas_h = pick->canvas_h;

    uint32_t out_w = cdng_cfg.out_width ? cdng_cfg.out_width : CDNG_OUT_W_23K;
    uint32_t out_h = cdng_cfg.out_height ? cdng_cfg.out_height : CDNG_OUT_H_23K;

    const cdng_exif_meta_t *exif_ptr = 0;
    if (cdng_meta_read_seqlock(&cdng_meta_worker_cache)) {
        exif_ptr = &cdng_meta_worker_cache;
    } else if (__atomic_load_n(&cdng_meta_seqlock.seq, __ATOMIC_ACQUIRE) != 0u) {
        exif_ptr = &cdng_meta_worker_cache;
    }

    /* ========================================================================
     * PATH R: Native CP RDC6 -> .SRAW v3 Sequential Capture (ALL 6 Resolutions!)
     *         ZERO RAW16 override, ZERO NEON pack, ZERO AV-CAM LLC!
     * ======================================================================== */
    if (use_rdc6) {
        if (pick->enc_type != CDNG_ENC_TYPE_RDC6) {
            uint64_t now = cdng_monotonic_ms();
            uint64_t start_ms = __atomic_load_n(&cdng_rec_start_ms, __ATOMIC_ACQUIRE);
            if (__atomic_load_n(&cdng_frames_written, __ATOMIC_ACQUIRE) == 0u &&
                cdng_enqueued_frames == 0u && start_ms != 0u &&
                now >= start_ms && (now - start_ms) < CDNG_REC_WARMUP_MS) {
                cdng_diag_warmup_skips++;
                return 0;
            }
            __atomic_store_n(&cdng_last_errno, CDNG_EPROTO, __ATOMIC_RELEASE);
            __atomic_add_fetch(&cdng_frames_dropped, 1u, __ATOMIC_RELAXED);
            return -1;
        }

        /* Mandatory live stride rule (#381): read CamRdc DRAM row stride from slot->line_bytes
         * & height = buf_size / line_bytes (must satisfy width % 64 == 0 && height % 2 == 0). */
        uint32_t rdc_w = pick->line_bytes;
        uint32_t rdc_h = (rdc_w > 0u) ? (pick->buf_size / rdc_w) : 0u;
        if (rdc_w < 64u || (rdc_w & 63u) != 0u || rdc_h < 2u || (rdc_h & 1u) != 0u) {
            if (pick->canvas_w >= 64u && (pick->canvas_w & 63u) == 0u &&
                pick->canvas_h >= 2u && (pick->canvas_h & 1u) == 0u &&
                (uint64_t)pick->canvas_w * (uint64_t)pick->canvas_h <= (uint64_t)pick->buf_size) {
                rdc_w = pick->canvas_w;
                rdc_h = pick->canvas_h;
            } else {
                cdng_sraw_default_geom((uint32_t)cdng_session_res_id, &rdc_w, &rdc_h);
            }
        }
        uint64_t pay64 = (uint64_t)rdc_w * (uint64_t)rdc_h;
        uint32_t dma_cap = cdng_dma_double_buf ? cdng_dma_slot_stride : cdng_dma_ctrl_off;
        if (pay64 == 0u || pay64 > (uint64_t)pick->buf_size || pay64 > (uint64_t)dma_cap ||
            (size_t)CDNG_SRAW_FRM3_BYTES + (size_t)pay64 +
            (size_t)CDNG_SRAW_GYRO_HEADROOM + (size_t)CDNG_SRAW_PAGE_ALIGN_PAD > cdng_wring_slot_stride) {
            __atomic_store_n(&cdng_last_errno, CDNG_EINVAL, __ATOMIC_RELEASE);
            __atomic_add_fetch(&cdng_frames_dropped, 1u, __ATOMIC_RELAXED);
            return -1;
        }
        uint32_t payload_len = (uint32_t)pay64;

        uint32_t pending = cdng_inflight_valid ? 1u : 0u;
        uint32_t wr_head = __atomic_load_n(&cdng_wring_head, __ATOMIC_RELAXED) + pending;
        uint32_t wr_tail = __atomic_load_n(&cdng_wring_tail, __ATOMIC_ACQUIRE);
        if (!cdng_wring_base || cdng_wring_slots == 0u || (wr_head - wr_tail) >= cdng_wring_slots) {
            __atomic_add_fetch(&cdng_frames_dropped, 1u, __ATOMIC_RELAXED);
            return 0;
        }
        if (clip_started && (rdc_w != cdng_sraw_width || rdc_h != cdng_sraw_height)) {
            __atomic_store_n(&cdng_last_errno, CDNG_EPROTO, __ATOMIC_RELEASE);
            __atomic_add_fetch(&cdng_frames_dropped, 1u, __ATOMIC_RELAXED);
            return -1;
        }

        uint32_t dma_slot = cdng_dma_double_buf ? (cdng_dma_next_slot & 1u) : 0u;
        if (cdng_inflight_valid && cdng_inflight_dma_slot == dma_slot) {
            cdng_pack_wait_inflight();
        }
        uint32_t dma_ap_off = dma_slot * cdng_dma_slot_stride;
        uint8_t *dma_src_va = cdng_dma_va + dma_ap_off;
        uint64_t cp_phys = ((uint64_t)pick->phys_hi << 32) | (uint64_t)pick->phys_lo;

        /* v6.59 Fix #2: PCIe eDMA Frame N into dma_slot IN PARALLEL with 3-core Copy(N-1) on dma_slot ^ 1! */
        uint64_t t_dma0 = cdng_monotonic_us();
        if (!cdng_pcidma_read_at(cp_phys, dma_ap_off, payload_len, 0)) {
            __atomic_add_fetch(&cdng_frames_dropped, 1u, __ATOMIC_RELAXED);
            return -1;
        }
        uint64_t t_dma1 = cdng_monotonic_us();
        if (t_dma1 >= t_dma0) {
            cdng_dma_us_sum += (t_dma1 - t_dma0);
            cdng_dma_us_cnt++;
        }

        /* v6.18 Strict delta==0 Post-Capture Overwrite Fence (paired with CP 1-VD deferred publish) */
        if (!cdng_cp_post_dma_fence_ok(pick->seq, pick->phys_lo, pick->phys_hi, t_dma1)) {
            cdng_diag_fence_discards++;
            __atomic_add_fetch(&cdng_frames_dropped, 1u, __ATOMIC_RELAXED);
            cdng_capture_retry_now = 1u;
            return 0;
        }
        uint64_t t_vid_us = cdng_frame_ts_1vd(t_dma1);

        /* Frame 0 just passed beep preroll + RDC6 check + Post-DMA Overwrite Fence: lock geometry + drain initial gyro! */
        if (!clip_started) {
            uint32_t sm = (pick->dmm_stride >> 16) & 0xFFFFu;
            cdng_sraw_mode_key = (sm != 0u) ? sm : cdng_sraw_default_mode_key((uint32_t)cdng_session_res_id, (uint32_t)cdng_cfg.fps_id);
            cdng_sraw_width    = rdc_w;
            cdng_sraw_height   = rdc_h;
            uint32_t aw = (pick->active_w >= 2u && (uint32_t)pick->active_w <= rdc_w)
                              ? (uint32_t)pick->active_w
                              : ((out_w <= rdc_w) ? out_w : rdc_w);
            uint32_t ah = (pick->active_h >= 2u && (uint32_t)pick->active_h <= rdc_h)
                              ? (uint32_t)pick->active_h
                              : ((out_h <= rdc_h) ? out_h : rdc_h);
            aw &= ~1u;
            ah &= ~1u;
            uint32_t def_ax = 0u, def_ay = 0u;
            cdng_sraw_default_active_offset((uint32_t)cdng_session_res_id, &def_ax, &def_ay);
            uint32_t ax = 0u, ay = 0u;
            if (pick->active_x != 0u || pick->active_y != 0u) {
                ax = (uint32_t)pick->active_x & ~1u;
                ay = (uint32_t)pick->active_y & ~1u;
                if (ax + aw > rdc_w) ax = (def_ax + aw <= rdc_w) ? def_ax : 0u;
                if (ay + ah > rdc_h) ay = (def_ay + ah <= rdc_h) ? def_ay : 0u;
            } else {
                if (aw < rdc_w && def_ax + aw <= rdc_w) ax = def_ax;
                if (ah < rdc_h && def_ay + ah <= rdc_h) ay = def_ay;
            }
            cdng_sraw_active_w = aw;
            cdng_sraw_active_h = ah;
            cdng_sraw_active_x = ax;
            cdng_sraw_active_y = ay;
            cdng_fps_from_code(cdng_cfg.fps_code, &cdng_sraw_fps_num, &cdng_sraw_fps_den);
            if (exif_ptr) {
                cdng_bcopy(&cdng_sraw_clip_exif, exif_ptr, sizeof(cdng_sraw_clip_exif));
                cdng_sraw_clip_exif_valid = 1u;
            }
        }
        /* Ensure at least 1 gyro drain per captured frame; arm H7 Frame-0 exposure timestamp using pre-DMA t_dma0 */
        if (!clip_started && cdng_gyr_f0_t_vid_us == 0ULL) {
            cdng_gyr_f0_t_vid_us = cdng_frame_ts_1vd(t_dma0);
        }
        if (!gyro_drained) {
            cdng_ap_drain_gyro(1, ctrl_va);
            cdng_last_gyro_drain_us = t_dma1;
            gyro_drained = 1;
        }

        /* Complete prior inflight RDC6 frame (N-1) so wring slot order & helpers stay strictly serialized! */
        if (cdng_inflight_valid) {
            cdng_pack_wait_inflight();
        }
        wr_head = __atomic_load_n(&cdng_wring_head, __ATOMIC_RELAXED);
        uint32_t slot_idx  = wr_head % cdng_wring_slots;
        uint32_t frame_idx = cdng_enqueued_frames;

        if (frame_idx == 0u) {
            cdng_on_frame0_audio_tc(exif_ptr, t_vid_us, cdng_sraw_fps_num, cdng_sraw_fps_den, 1u);
        }

        uint8_t *slot_buf = cdng_wring_base + CDNG_SCRATCH_BYTES + (size_t)slot_idx * cdng_wring_slot_stride;
        uint16_t g_bytes  = 0u;
        uint8_t  g_slots  = 0u;
        if (cdng_sraw_gyr_stage_va && cdng_sraw_gyr_stage_bytes > 0u &&
            cdng_sraw_gyr_stage_bytes <= CDNG_SRAW_GYRO_HEADROOM) {
            g_bytes = (uint16_t)cdng_sraw_gyr_stage_bytes;
            g_slots = (uint8_t)cdng_sraw_gyr_stage_slots;
        }
        uint32_t total_frame_bytes = CDNG_SRAW_FRM3_BYTES + payload_len + (uint32_t)g_bytes;
        uint16_t page_off  = cdng_sraw_next_page_off(total_frame_bytes);
        uint8_t *frame_buf = slot_buf + (size_t)page_off;
        uint8_t *pay_dst   = frame_buf + CDNG_SRAW_FRM3_BYTES;

        /* Snapshot Frame N's inline gyro into pay_dst + payload_len BEFORE helper dispatch */
        if (g_bytes > 0u) {
            cdng_bcopy(pay_dst + payload_len, cdng_sraw_gyr_stage_va, (size_t)g_bytes);
            cdng_sraw_gyr_stage_bytes = 0u;
            cdng_sraw_gyr_stage_slots = 0u;
        }
        uint32_t snap_lmb_seq = cdng_sraw_last_lmb_seq;

        uint32_t avail_h = __atomic_load_n(&cdng_pack_helpers_active, __ATOMIC_ACQUIRE);
        if (avail_h > CDNG_PACK_MAX_HELPERS) avail_h = CDNG_PACK_MAX_HELPERS;
        int do_async_rdc_3c = (cdng_dma_double_buf && cdng_wring_slots >= 2u &&
                               avail_h >= 3u && payload_len >= 192u) ? 1 : 0;

        if (do_async_rdc_3c) {
            cdng_dispatch_3c_memcpy_nt_async(pay_dst, dma_src_va, (size_t)payload_len,
                                             1u, dma_slot, wr_head, slot_idx, frame_idx);
            cdng_inflight_rdc_t_dma1    = t_vid_us;
            cdng_inflight_rdc_pay_len   = payload_len;
            cdng_inflight_rdc_g_bytes   = g_bytes;
            cdng_inflight_rdc_page_off  = page_off;
            cdng_inflight_rdc_g_slots   = g_slots;
            cdng_inflight_rdc_lmb_seq   = snap_lmb_seq;
            if (exif_ptr) {
                cdng_bcopy(&cdng_inflight_rdc_exif, exif_ptr, sizeof(cdng_inflight_rdc_exif));
                cdng_inflight_rdc_has_exif = 1u;
            } else {
                cdng_inflight_rdc_has_exif = 0u;
            }
            cdng_dma_next_slot          = dma_slot ^ 1u;
            return 1;
        }

        if (cdng_dma_double_buf) cdng_dma_next_slot = dma_slot ^ 1u;

        uint64_t tc0 = cdng_monotonic_us();
        cdng_copy_from_dmm_3core(pay_dst, dma_src_va, (size_t)payload_len,
                                 (cdng_dma_is_cached != 0u), 1);
        uint64_t tc1 = cdng_monotonic_us();
        uint64_t copy_us = (tc1 >= tc0) ? (tc1 - tc0) : 0u;
        cdng_llc_copy_us_sum += copy_us;
        cdng_llc_copy_us_cnt++;
        cdng_pack_us_sum     += copy_us;
        cdng_pack_us_cnt++;

        cdng_sraw_build_frm3(frame_buf, frame_idx, payload_len, pay_dst,
                             g_bytes, g_slots, t_vid_us, exif_ptr, snap_lmb_seq);

        cdng_wring_meta_t *m = &cdng_wring_meta[slot_idx];
        m->total_bytes      = total_frame_bytes;
        m->sraw_payload_len = payload_len;
        m->sraw_seq         = frame_idx;
        m->sraw_gyro_bytes  = g_bytes;
        m->sraw_page_off    = page_off;
        m->sraw_gyro_slots  = g_slots;
        m->sraw_flags       = 0u;
        cdng_enqueued_frames = frame_idx + 1u;
        __atomic_store_n(&cdng_wring_head, wr_head + 1u, __ATOMIC_RELEASE);
        cdng_futex_wake_one(&cdng_wring_head);
        return 1;
    }

    if (pick->enc_type != CDNG_ENC_TYPE_RAW16 && pick->enc_type != CDNG_ENC_TYPE_RAW15) {
        uint64_t now = cdng_monotonic_ms();
        uint64_t start_ms = __atomic_load_n(&cdng_rec_start_ms, __ATOMIC_ACQUIRE);
        if (__atomic_load_n(&cdng_frames_written, __ATOMIC_ACQUIRE) == 0u &&
            cdng_enqueued_frames == 0u && start_ms != 0u &&
            now >= start_ms && (now - start_ms) < CDNG_REC_WARMUP_MS) {
            cdng_diag_warmup_skips++;
            return 0;
        }
        __atomic_store_n(&cdng_last_errno, CDNG_EPROTO, __ATOMIC_RELEASE);
        __atomic_add_fetch(&cdng_frames_dropped, 1u, __ATOMIC_RELAXED);
        return -1;
    }
    if (pick->canvas_w < out_w || pick->canvas_h < out_h ||
        (pick->canvas_w & 1u) != 0u || (pick->canvas_h & 1u) != 0u) {
        __atomic_store_n(&cdng_last_errno, CDNG_EPROTO, __ATOMIC_RELEASE);
        __atomic_add_fetch(&cdng_frames_dropped, 1u, __ATOMIC_RELAXED);
        return -1;
    }

    /* Check async writer ring capacity BEFORE triggering PCIe DMA (account for inflight frame!) */
    uint32_t wr_head = 0u;
    uint32_t slot_idx = 0u;
    if (async_on) {
        uint32_t pending = cdng_inflight_valid ? 1u : 0u;
        wr_head = __atomic_load_n(&cdng_wring_head, __ATOMIC_RELAXED) + pending;
        uint32_t wr_tail = __atomic_load_n(&cdng_wring_tail, __ATOMIC_ACQUIRE);
        if (!cdng_wring_base || cdng_wring_slots == 0u || (wr_head - wr_tail) >= cdng_wring_slots) {
            __atomic_add_fetch(&cdng_frames_dropped, 1u, __ATOMIC_RELAXED);
            return 0;
        }
        slot_idx = wr_head % cdng_wring_slots;
    } else {
        if (!cdng_wring_alloc(out_w, out_h, CDNG_COMPRESS_NONE, 1u)) {
            __atomic_add_fetch(&cdng_frames_dropped, 1u, __ATOMIC_RELAXED);
            return -1;
        }
        slot_idx = 0u;
    }

    /* Exact active sensor crop (handles 2.3K (2,4), 3.5K OG (6,4)) */
    uint32_t crop_x, crop_y;
    if (pick->active_w == out_w && pick->active_h == out_h &&
        (pick->active_x & 1u) == 0u && (pick->active_y & 1u) == 0u &&
        (uint32_t)pick->active_x + out_w <= (uint32_t)pick->canvas_w &&
        (uint32_t)pick->active_y + out_h <= (uint32_t)pick->canvas_h) {
        crop_x = pick->active_x;
        crop_y = pick->active_y;
    } else {
        crop_x = ((uint32_t)(pick->canvas_w - out_w) >> 1) & ~1u;
        crop_y = ((uint32_t)(pick->canvas_h - out_h) >> 1) & ~1u;
    }

    uint32_t stride_px = pick->canvas_w;
    if (pick->line_bytes >= (uint32_t)pick->canvas_w * 2u && (pick->line_bytes & 3u) == 0u) {
        stride_px = pick->line_bytes >> 1;
    }
    uint64_t super_stride_b = (uint64_t)stride_px * 4u;
    uint64_t band_off       = (uint64_t)(crop_y >> 1) * super_stride_b;
    uint64_t band_bytes     = (uint64_t)(out_h >> 1) * super_stride_b;
    uint32_t dma_cap        = cdng_dma_double_buf ? cdng_dma_slot_stride : cdng_dma_ctrl_off;
    if (band_bytes == 0u || band_off + band_bytes > (uint64_t)pick->buf_size ||
        band_bytes > (uint64_t)dma_cap) {
        __atomic_store_n(&cdng_last_errno, CDNG_EINVAL, __ATOMIC_RELEASE);
        __atomic_add_fetch(&cdng_frames_dropped, 1u, __ATOMIC_RELAXED);
        return -1;
    }

    uint32_t dma_slot = cdng_dma_double_buf ? (cdng_dma_next_slot & 1u) : 0u;
    if (cdng_inflight_valid && cdng_inflight_dma_slot == dma_slot) {
        cdng_pack_wait_inflight();
    }
    uint32_t dma_ap_off = dma_slot * cdng_dma_slot_stride;
    uint8_t *dma_src_va = cdng_dma_va + dma_ap_off;

    uint64_t cp_phys   = ((uint64_t)pick->phys_hi << 32) | (uint64_t)pick->phys_lo;
    uint32_t total_sy  = out_h >> 1;
    uint32_t avail_h   = (async_on != 0u)
                             ? __atomic_load_n(&cdng_pack_helpers_active, __ATOMIC_ACQUIRE)
                             : 0u;
    if (avail_h > CDNG_PACK_MAX_HELPERS) avail_h = CDNG_PACK_MAX_HELPERS;

    int do_async_3c = (cdng_dma_double_buf && cdng_wring_slots >= 2u && avail_h >= 3u && total_sy >= 3u) ? 1 : 0;
    int do_sync_mp  = (!do_async_3c && async_on != 0u && avail_h >= 1u && total_sy >= 2u) ? 1 : 0;

    /* 4. PCIe eDMA read of cropped vertical band (overlaps with 3c-NEON!) */
    uint64_t t_dma0 = cdng_monotonic_us();
    if (!cdng_pcidma_read_at(cp_phys + band_off, dma_ap_off, (uint32_t)band_bytes,
                             (do_async_3c || do_sync_mp) ? 0 : 1)) {
        __atomic_add_fetch(&cdng_frames_dropped, 1u, __ATOMIC_RELAXED);
        return -1;
    }
    uint64_t t_dma1 = cdng_monotonic_us();
    if (t_dma1 >= t_dma0) {
        cdng_dma_us_sum += (t_dma1 - t_dma0);
        cdng_dma_us_cnt++;
    }

    /* v6.18 Strict delta==0 Post-Capture Overwrite Fence (paired with CP 1-VD deferred publish) */
    if (!cdng_cp_post_dma_fence_ok(pick->seq, pick->phys_lo, pick->phys_hi, t_dma1)) {
        cdng_diag_fence_discards++;
        __atomic_add_fetch(&cdng_frames_dropped, 1u, __ATOMIC_RELAXED);
        cdng_capture_retry_now = 1u;
        return 0;
    }
    uint64_t t_vid_us = cdng_frame_ts_1vd(t_dma1);

    /* Ensure at least 1 gyro drain per captured frame; arm H7 Frame-0 exposure timestamp using pre-DMA t_dma0 */
    if (async_on && !clip_started && cdng_gyr_f0_t_vid_us == 0ULL) {
        cdng_gyr_f0_t_vid_us = cdng_frame_ts_1vd(t_dma0);
    }
    if (async_on && !gyro_drained) {
        cdng_ap_drain_gyro(0, ctrl_va);
        cdng_last_gyro_drain_us = t_dma1;
    }

    /* Before starting next 1:1 pack, finish any prior inflight 1:1 frame so wring order stays strict */
    if (cdng_inflight_valid) {
        cdng_pack_wait_inflight();
        wr_head  = __atomic_load_n(&cdng_wring_head, __ATOMIC_RELAXED);
        slot_idx = wr_head % cdng_wring_slots;
    }

    uint32_t fps_num = 25000u, fps_den = 1000u;
    cdng_fps_from_code(cdng_cfg.fps_code, &fps_num, &fps_den);
    char clip[12];
    cdng_format_clip_name(clip, cdng_clip_idx);

    uint32_t frame_idx = async_on
                             ? (cdng_enqueued_frames + (cdng_inflight_valid ? 1u : 0u))
                             : __atomic_load_n(&cdng_frames_written, __ATOMIC_ACQUIRE);
    if (frame_idx == 0u) {
        cdng_on_frame0_audio_tc(exif_ptr, t_vid_us, fps_num, fps_den, async_on);
    }

    uint64_t *scratch_u64 = (uint64_t *)(void *)cdng_wring_base;
    uint8_t  *slot_buf    = cdng_wring_base + CDNG_SCRATCH_BYTES + (size_t)slot_idx * cdng_wring_slot_stride;
    uint8_t  *hdr_buf     = slot_buf;
    uint8_t  *pack_buf    = slot_buf + CDNG_HEADER_BYTES;

    /* H5 fix: Explicit buffer bounds guard before writing Uncomp 12-bit DNG header + packed pixels! */
    size_t expect_packed = cdng_packed12_bytes(out_w, out_h);
    if ((size_t)CDNG_HEADER_BYTES + expect_packed > cdng_wring_slot_stride) {
        __atomic_store_n(&cdng_last_errno, CDNG_EINVAL, __ATOMIC_RELEASE);
        __atomic_add_fetch(&cdng_frames_dropped, 1u, __ATOMIC_RELAXED);
        return -1;
    }

    cdng_frame_params_t fp;
    cdng_params_init_a7m4_12bit(&fp, out_w, out_h, fps_num, fps_den, frame_idx, clip);
    fp.frame_mono_us   = t_vid_us;
    fp.exif            = exif_ptr;
    fp.tc_start_frames = cdng_session_tc_start_f;
    fp.tc_drop_frame   = cdng_session_tc_df;

    /* ========================================================================
     * PATH B: 1:1 Uncompressed 12-bit CinemaDNG (with 2-Slot Pipelined DMA || 3-Core NEON!)
     * ======================================================================== */
    if (cdng_build_dng_header(hdr_buf, CDNG_HEADER_BYTES, &fp) != 0) {
        __atomic_store_n(&cdng_last_errno, CDNG_EINVAL, __ATOMIC_RELEASE);
        __atomic_add_fetch(&cdng_io_errors, 1u, __ATOMIC_RELAXED);
        __atomic_add_fetch(&cdng_frames_dropped, 1u, __ATOMIC_RELAXED);
        return -1;
    }

    if (do_async_3c) {
        /* P0-2: Dispatch dynamic work-stealing 64-super-row tiles across CPU0..2 helpers so
         * this worker immediately returns to poll CP ring + DMA Frame N+1 into dma_slot^1! */
        int cached      = (cdng_dma_is_cached != 0u);
        int split_civac = (cached && (((uintptr_t)dma_src_va & 63u) == 0u) &&
                           ((((size_t)CDNG_PACK_TILE_SY * (size_t)super_stride_b) & 63u) == 0u)) ? 1 : 0;
        if (cached && !split_civac) {
            cdng_dcache_civac_range(dma_src_va, (size_t)band_bytes);
        }
        cdng_bzero(&cdng_tile_work, sizeof(cdng_tile_work));
        cdng_tile_work.dst            = pack_buf;
        cdng_tile_work.src            = dma_src_va;
        cdng_tile_work.src_stride_px  = stride_px;
        cdng_tile_work.super_stride_b = (uint32_t)super_stride_b;
        cdng_tile_work.crop_x         = crop_x;
        cdng_tile_work.out_w          = out_w;
        cdng_tile_work.total_units    = total_sy;
        cdng_tile_work.tile_units     = CDNG_PACK_TILE_SY;
        cdng_tile_work.bit_shift      = cdng_cfg.bit_shift;
        cdng_tile_work.do_civac       = split_civac ? 1u : 0u;
        cdng_tile_work.job_kind       = 0u;

        uint64_t t_disp = cdng_monotonic_us();
        cdng_dispatch_tile_helpers(3u, cdng_inflight_jseq);
        cdng_inflight_valid         = 1u;
        cdng_inflight_is_rdc6       = 0u;
        cdng_inflight_dma_slot      = dma_slot;
        cdng_inflight_wring_head    = wr_head;
        cdng_inflight_wring_slot    = slot_idx;
        cdng_inflight_frame_idx     = frame_idx;
        cdng_inflight_n_helpers     = 3u;
        cdng_inflight_expect_packed = cdng_packed12_bytes(out_w, out_h);
        cdng_inflight_t_start_us    = t_disp;
        cdng_dma_next_slot          = dma_slot ^ 1u;
        return 1;
    }

    size_t   packed   = 0u;
    uint64_t t_pack0  = cdng_monotonic_us();
    if (do_sync_mp) {
        uint32_t n_helpers = (avail_h >= 2u) ? 2u : 1u;
        int cached      = (cdng_dma_is_cached != 0u);
        int split_civac = (cached && (((uintptr_t)dma_src_va & 63u) == 0u) &&
                           ((((size_t)CDNG_PACK_TILE_SY * (size_t)super_stride_b) & 63u) == 0u)) ? 1 : 0;
        if (cached && !split_civac) {
            cdng_dcache_civac_range(dma_src_va, (size_t)band_bytes);
        }
        cdng_bzero(&cdng_tile_work, sizeof(cdng_tile_work));
        cdng_tile_work.dst            = pack_buf;
        cdng_tile_work.src            = dma_src_va;
        cdng_tile_work.src_stride_px  = stride_px;
        cdng_tile_work.super_stride_b = (uint32_t)super_stride_b;
        cdng_tile_work.crop_x         = crop_x;
        cdng_tile_work.out_w          = out_w;
        cdng_tile_work.total_units    = total_sy;
        cdng_tile_work.tile_units     = CDNG_PACK_TILE_SY;
        cdng_tile_work.bit_shift      = cdng_cfg.bit_shift;
        cdng_tile_work.do_civac       = split_civac ? 1u : 0u;
        cdng_tile_work.job_kind       = 0u;

        uint32_t next_jseq[CDNG_PACK_MAX_HELPERS];
        cdng_dispatch_tile_helpers(n_helpers, next_jseq);
        packed = cdng_run_tile_worker();

        size_t h_sum = 0u;
        cdng_wait_helpers(n_helpers, next_jseq, &h_sum, 0);
        packed += h_sum;
    } else if (async_on) {
        packed = cdng_pack_b2r_u16_crop_to_12bit_neon(
            pack_buf, (const uint64_t *)(const void *)dma_src_va,
            stride_px, crop_x, 0u, out_w, out_h, cdng_cfg.bit_shift);
    } else {
        /* Synchronous SSH CAPTURE_ONE called from ap_cdng_poll(): stay strictly -mgeneral-regs-only! */
        packed = cdng_pack_b2r_u16_crop_to_12bit(
            pack_buf, (const uint64_t *)(const void *)dma_src_va,
            stride_px, crop_x, 0u, out_w, out_h, cdng_cfg.bit_shift, scratch_u64);
    }
    uint64_t t_pack1 = cdng_monotonic_us();
    if (t_pack1 >= t_pack0) {
        cdng_pack_us_sum += (t_pack1 - t_pack0);
        cdng_pack_us_cnt++;
    }
    if (packed != cdng_packed12_bytes(out_w, out_h)) {
        __atomic_store_n(&cdng_last_errno, CDNG_EINVAL, __ATOMIC_RELEASE);
        __atomic_add_fetch(&cdng_io_errors, 1u, __ATOMIC_RELAXED);
        __atomic_add_fetch(&cdng_frames_dropped, 1u, __ATOMIC_RELAXED);
        return -1;
    }

    if (async_on) {
        cdng_wring_meta_t *m = &cdng_wring_meta[slot_idx];
        if (!cdng_format_frame_path(m->path, cdng_active_slot, cdng_clip_idx, frame_idx + 1u)) {
            __atomic_store_n(&cdng_last_errno, CDNG_ENODEV, __ATOMIC_RELEASE);
            __atomic_add_fetch(&cdng_io_errors, 1u, __ATOMIC_RELAXED);
            __atomic_add_fetch(&cdng_frames_dropped, 1u, __ATOMIC_RELAXED);
            return -1;
        }
        m->total_bytes = (uint32_t)cdng_pad_dng_io(slot_buf, (size_t)CDNG_HEADER_BYTES + packed, slot_idx);
        cdng_enqueued_frames = frame_idx + 1u;
        __atomic_store_n(&cdng_wring_head, wr_head + 1u, __ATOMIC_RELEASE);
        cdng_futex_wake_one(&cdng_wring_head);
        return 1;
    }

    /* Synchronous fallback (SSH CDNG_AP_OP_CAPTURE_ONE) */
    cdng_prfile_ctx_t pctx;
    cdng_bzero(&pctx, sizeof(pctx));
    pctx.mkdir_fn    = cdng_plt_mkdir;
    pctx.open_fn     = cdng_plt_open;
    pctx.write_fn    = cdng_plt_write;
    pctx.close_fn    = cdng_plt_close;
    pctx.active_slot = (int)cdng_active_slot;

    char fpath[64];
    if (!cdng_format_frame_path(fpath, cdng_active_slot, cdng_clip_idx, frame_idx + 1u)) {
        __atomic_store_n(&cdng_last_errno, CDNG_ENODEV, __ATOMIC_RELEASE);
        __atomic_add_fetch(&cdng_io_errors, 1u, __ATOMIC_RELAXED);
        __atomic_add_fetch(&cdng_frames_dropped, 1u, __ATOMIC_RELAXED);
        return -1;
    }
    uint64_t t_wr0 = cdng_monotonic_us();
    int wrc = cdng_prfile_write_buf(&pctx, fpath, slot_buf, CDNG_HEADER_BYTES + packed);
    uint64_t t_wr1 = cdng_monotonic_us();
    if (t_wr1 >= t_wr0) {
        cdng_write_us_sum += (t_wr1 - t_wr0);
        cdng_write_us_cnt++;
    }
    if (wrc != 0) {
        __atomic_store_n(&cdng_last_errno, (wrc < 0) ? wrc : CDNG_EIO, __ATOMIC_RELEASE);
        __atomic_add_fetch(&cdng_io_errors, 1u, __ATOMIC_RELAXED);
        __atomic_add_fetch(&cdng_frames_dropped, 1u, __ATOMIC_RELAXED);
        return -1;
    }

    __atomic_add_fetch(&cdng_frames_written, 1u, __ATOMIC_ACQ_REL);
    cdng_publish_state();
    return 1;
}

/* ============================================================================
 * 3. Dedicated Async PrFILE2 Writer (DNG + .SRAW v3 + WAV + .gcsv), Pack Helpers & Recorder
 * ============================================================================ */
static void *cdng_pack_helper_thread(void *arg) {
    uint32_t idx = (uint32_t)(uintptr_t)arg;
    if (idx >= CDNG_PACK_MAX_HELPERS)
        return 0;
    cdng_pin_single_cpu(idx); /* P0-2: helper[0]->CPU 0, helper[1]->CPU 1, helper[2]->CPU 2 */
    uint32_t last_seq = 0u;
    for (;;) {
        if (__atomic_load_n(&cdng_pack_stop, __ATOMIC_ACQUIRE))
            break;
        uint32_t cur = __atomic_load_n(&cdng_pack_job_seq[idx], __ATOMIC_ACQUIRE);
        if (cur == last_seq) {
            cdng_futex_wait_eq(&cdng_pack_job_seq[idx], cur);
            continue;
        }
        if (__atomic_load_n(&cdng_pack_stop, __ATOMIC_ACQUIRE))
            break;
        last_seq = cur;
        cdng_pack_helper_out[idx]     = cdng_run_tile_worker();
        cdng_pack_helper_done_us[idx] = cdng_monotonic_us();
        __atomic_store_n(&cdng_pack_done_seq[idx], cur, __ATOMIC_RELEASE);
        cdng_futex_wake_one(&cdng_pack_done_seq[idx]);
    }
    return 0;
}

/* Sequential coalesced .SRAW v3 PrFILE2 writer (0 exFAT corruption risk, FAT32 3.8 GiB roll,
 * v6.60 2 x 8 MiB async ping-pong flush thread overlapping NEON copy with Fsys_Write!) */
static inline uint8_t *cdng_sraw_stage_ptr(const cdng_sraw_writer_t *sw) {
    size_t idx = (cdng_sraw_pingpong != 0u && sw) ? (size_t)(sw->stage_cur & 1u) : 0u;
    return cdng_sraw_buf_base + idx * cdng_sraw_stage_cap;
}

static int cdng_sraw_write_handle_raw(void *h, const uint8_t *buf, size_t len) {
    if (!h) return CDNG_EIO;
    size_t off = 0u;
    while (off < len) {
        size_t rem = len - off;
        uint32_t chunk = (rem > CDNG_SRAW_STAGE_DEFAULT) ? CDNG_SRAW_STAGE_DEFAULT : (uint32_t)rem;
        int32_t wr = fsys_write_plt(h, buf + off, chunk);
        if (wr <= 0) {
            return CDNG_EIO;
        }
        off += (size_t)wr;
    }
    return 0;
}

static int cdng_sraw_write_raw(cdng_sraw_writer_t *sw, const uint8_t *buf, size_t len) {
    if (!sw || !sw->h || sw->io_failed) return CDNG_EIO;
    int rc = cdng_sraw_write_handle_raw(sw->h, buf, len);
    if (rc != 0) {
        sw->io_failed = 1u;
    }
    return rc;
}

static void *cdng_sraw_io_thread(void *arg) {
    (void)arg;
    if (cdng_usb_ssd_session) {
        cdng_pin_off_cpu2();
    } else {
        cdng_pin_cpu0_2();
    }
    uint32_t last_seq = 0u;
    for (;;) {
        if (__atomic_load_n(&cdng_sraw_io_stop, __ATOMIC_ACQUIRE))
            break;
        uint32_t cur = __atomic_load_n(&cdng_sraw_io_req_seq, __ATOMIC_ACQUIRE);
        if (cur == last_seq) {
            cdng_futex_wait_eq(&cdng_sraw_io_req_seq, cur);
            continue;
        }
        if (__atomic_load_n(&cdng_sraw_io_stop, __ATOMIC_ACQUIRE))
            break;
        last_seq = cur;
        void          *h   = cdng_sraw_io_h;
        const uint8_t *buf = cdng_sraw_io_buf;
        size_t         len = cdng_sraw_io_len;
        int rc = (h && buf && len > 0u) ? cdng_sraw_write_handle_raw(h, buf, len) : CDNG_EIO;
        __atomic_store_n(&cdng_sraw_io_err, (int32_t)rc, __ATOMIC_RELEASE);
        __atomic_store_n(&cdng_sraw_io_done_seq, cur, __ATOMIC_RELEASE);
        cdng_futex_wake_one(&cdng_sraw_io_done_seq);
    }
    return 0;
}

/* Wait for any in-flight async stage write on cdng_sraw_io_thread and propagate its error to sw->io_failed.
 * MUST be called before flushing partial tail, writing A7M4INDX, seeking(0), header update, or closing sw->h! */
static int cdng_sraw_io_wait_idle(cdng_sraw_writer_t *sw) {
    if (!__atomic_load_n(&cdng_sraw_io_active, __ATOMIC_ACQUIRE))
        return (sw && sw->io_failed) ? CDNG_EIO : 0;
    uint32_t tgt = __atomic_load_n(&cdng_sraw_io_req_seq, __ATOMIC_RELAXED);
    for (uint32_t sp = 0u; sp < 64u; sp++) {
        if (__atomic_load_n(&cdng_sraw_io_done_seq, __ATOMIC_ACQUIRE) == tgt)
            break;
        __asm__ volatile("yield" ::: "memory");
    }
    while (__atomic_load_n(&cdng_sraw_io_done_seq, __ATOMIC_ACQUIRE) != tgt) {
        uint32_t cur = __atomic_load_n(&cdng_sraw_io_done_seq, __ATOMIC_ACQUIRE);
        if (cur == tgt) break;
        cdng_futex_wait_eq(&cdng_sraw_io_done_seq, cur);
    }
    int32_t err = __atomic_load_n(&cdng_sraw_io_err, __ATOMIC_ACQUIRE);
    if (err != 0) {
        __atomic_store_n(&cdng_sraw_io_err, 0, __ATOMIC_RELEASE);
        if (sw) sw->io_failed = 1u;
        return (int)err;
    }
    return (sw && sw->io_failed) ? CDNG_EIO : 0;
}

static int cdng_sraw_flush_stage_all(cdng_sraw_writer_t *sw) {
    if (!sw) return 0;
    int prev_rc = cdng_sraw_io_wait_idle(sw);
    if (prev_rc != 0) {
        sw->stage_used = 0u;
        return prev_rc;
    }
    if (sw->stage_used == 0u) return 0;
    int rc = cdng_sraw_write_raw(sw, cdng_sraw_stage_ptr(sw), sw->stage_used);
    sw->stage_used = 0u;
    return rc;
}

static int cdng_sraw_flush_stage_async(cdng_sraw_writer_t *sw) {
    if (!sw || sw->stage_used == 0u) return 0;
    if (cdng_sraw_pingpong != 0u &&
        __atomic_load_n(&cdng_sraw_io_active, __ATOMIC_ACQUIRE) != 0u) {
        int prev_rc = cdng_sraw_io_wait_idle(sw);
        if (prev_rc != 0) {
            sw->stage_used = 0u;
            return prev_rc;
        }
        cdng_sraw_io_h   = sw->h;
        cdng_sraw_io_buf = cdng_sraw_stage_ptr(sw);
        cdng_sraw_io_len = sw->stage_used;
        __atomic_store_n(&cdng_sraw_io_err, 0, __ATOMIC_RELEASE);
        uint32_t next_seq = __atomic_load_n(&cdng_sraw_io_req_seq, __ATOMIC_RELAXED) + 1u;
        __atomic_store_n(&cdng_sraw_io_req_seq, next_seq, __ATOMIC_RELEASE);
        cdng_futex_wake_one(&cdng_sraw_io_req_seq);
        sw->stage_cur ^= 1u;
        sw->stage_used = 0u;
        return 0;
    }
    return cdng_sraw_flush_stage_all(sw);
}

/* v6.60/v6.62 PrFILE2 Fallback .SRAW Append (SD/CFexpress/FAT32):
 *   True 2 x 8 MiB async ping-pong via cdng_sraw_io_thread — NEVER calls synchronous
 *   cdng_sraw_io_wait_idle() mid-frame! */
static int cdng_sraw_append(cdng_sraw_writer_t *sw, const uint8_t *data, size_t len) {
    if (!sw || !sw->h || sw->io_failed) return CDNG_EIO;
    if (len == 0u) return 0;
    if (cdng_sraw_stage_cap < 4096u || !cdng_sraw_buf_base) {
        int rc = cdng_sraw_write_raw(sw, data, len);
        if (rc == 0) sw->file_pos += (uint64_t)len;
        return rc;
    }
    int io_async = (cdng_sraw_pingpong != 0u &&
                    __atomic_load_n(&cdng_sraw_io_active, __ATOMIC_ACQUIRE) != 0u) ? 1 : 0;
    const uint8_t *p = data;
    size_t rem = len;
    while (rem > 0u) {
        if (!io_async && sw->stage_used == 0u &&
            (((uintptr_t)p) & 4095u) == 0u && rem >= cdng_sraw_stage_cap) {
            size_t chunk = cdng_sraw_stage_cap;
            int rc = cdng_sraw_write_raw(sw, p, chunk);
            if (rc != 0) return rc;
            p += chunk;
            rem -= chunk;
            continue;
        }
        uint8_t *cur_buf = cdng_sraw_stage_ptr(sw);
        size_t space = cdng_sraw_stage_cap - sw->stage_used;
        size_t take  = (rem < space) ? rem : space;
        cdng_memcpy_nt_neon(cur_buf + sw->stage_used, p, (uint32_t)take);
        sw->stage_used += take;
        p += take;
        rem -= take;
        if (sw->stage_used == cdng_sraw_stage_cap) {
            int rc = cdng_sraw_flush_stage_async(sw);
            if (rc != 0) return rc;
        }
    }
    sw->file_pos += (uint64_t)len;
    return 0;
}

static int cdng_sraw_part_open(cdng_sraw_writer_t *sw, uint8_t slot, uint32_t start_frame) {
    char spath[64];
    if (!cdng_format_sraw_path(spath, slot, cdng_clip_idx, sw->part_idx))
        return CDNG_ENODEV;
    void *h = 0;
    int32_t orc = cdng_plt_open_sraw_83(spath, &h, CDNG_FSYS_O_WRONLY | CDNG_FSYS_O_CREAT | CDNG_FSYS_O_TRUNC);
    if (orc != 0 || !h)
        return CDNG_EIO;
    sw->h                = h;
    sw->file_pos         = 0ULL;
    sw->stage_used       = 0u;
    sw->stage_cur        = 0u;
    sw->part_frames      = 0u;
    sw->part_start_frame = start_frame;
    sw->opened           = 1u;
    sw->io_failed        = 0u;
    __atomic_store_n(&cdng_sraw_part_idx, sw->part_idx, __ATOMIC_RELEASE);

    /* Write initial 4096 B A7M4SRAW v3 header (index_off=0 -> crash-safe FRM3 recovery!) */
    cdng_sraw_build_file_header(cdng_sraw_hdr_va, 0ULL, 0ULL, start_frame, slot);
    return cdng_sraw_append(sw, cdng_sraw_hdr_va, CDNG_SRAW_HDR_BYTES);
}

static void cdng_sraw_part_finish(cdng_sraw_writer_t *sw, uint8_t slot, int include_tail_gyro) {
    if (!sw || !sw->opened || !sw->h) return;
    /* STRICT INVARIANT: ALWAYS drain in-flight cdng_sraw_io_thread BEFORE tail flush,
     * A7M4INDX, seek(0), header update, or fsys_close_plt(sw->h) (even on abort / io_failed)! */
    uint8_t was_failed = sw->io_failed;
    int iorc = cdng_sraw_io_wait_idle(sw);
    if (iorc != 0 && !was_failed) {
        __atomic_store_n(&cdng_last_errno, (iorc < 0) ? iorc : CDNG_EIO, __ATOMIC_RELEASE);
        __atomic_add_fetch(&cdng_io_errors, 1u, __ATOMIC_RELAXED);
        __atomic_store_n(&cdng_wring_fatal, 1u, __ATOMIC_RELEASE);
    }
    if (!sw->io_failed && sw->part_frames > 0u && cdng_sraw_idx_va && cdng_sraw_hdr_va) {
        if (cdng_sraw_flush_stage_all(sw) == 0) {
            uint64_t index_off = sw->file_pos;
            size_t ent_bytes   = (size_t)sw->part_frames * (size_t)CDNG_SRAW_INDX_ENT_BYTES;
            uint32_t tail_g    = 0u;
            if (include_tail_gyro && cdng_sraw_gyr_stage_va &&
                cdng_sraw_gyr_stage_bytes > 0u &&
                cdng_sraw_gyr_stage_bytes <= CDNG_SRAW_GYRO_HEADROOM) {
                tail_g = cdng_sraw_gyr_stage_bytes;
            }
            uint64_t crc = cdng_fnv1a64_update(0xCBF29CE484222325ULL, cdng_sraw_idx_va, ent_bytes);
            if (tail_g > 0u) {
                crc = cdng_fnv1a64_update(crc, cdng_sraw_gyr_stage_va, (size_t)tail_g);
            }
            uint8_t ihdr[CDNG_SRAW_INDX_HDR_BYTES];
            ihdr[0] = 'A'; ihdr[1] = '7'; ihdr[2] = 'M'; ihdr[3] = '4';
            ihdr[4] = 'I'; ihdr[5] = 'N'; ihdr[6] = 'D'; ihdr[7] = 'X';
            cdng_wr32(ihdr + 8u,  1u); /* ver = 1 */
            cdng_wr32(ihdr + 12u, sw->part_frames);
            cdng_wr32(ihdr + 16u, CDNG_SRAW_INDX_ENT_BYTES);
            cdng_wr32(ihdr + 20u, tail_g);
            cdng_wr64(ihdr + 24u, crc);

            int ok = (cdng_sraw_write_raw(sw, ihdr, sizeof(ihdr)) == 0 &&
                      cdng_sraw_write_raw(sw, cdng_sraw_idx_va, ent_bytes) == 0 &&
                      (tail_g == 0u || cdng_sraw_write_raw(sw, cdng_sraw_gyr_stage_va, (size_t)tail_g) == 0));
            if (ok) {
                uint64_t out_pos = 0ULL;
                if (fsys_seek_plt(sw->h, 0LL, 0, &out_pos) == 0) {
                    cdng_sraw_build_file_header(cdng_sraw_hdr_va, (uint64_t)sw->part_frames,
                                                index_off, sw->part_start_frame, slot);
                    (void)cdng_sraw_write_raw(sw, cdng_sraw_hdr_va, CDNG_SRAW_HDR_BYTES);
                }
            }
        }
    }
    if (sw->io_failed && !was_failed && iorc == 0) {
        __atomic_store_n(&cdng_last_errno, CDNG_EIO, __ATOMIC_RELEASE);
        __atomic_add_fetch(&cdng_io_errors, 1u, __ATOMIC_RELAXED);
        __atomic_store_n(&cdng_wring_fatal, 1u, __ATOMIC_RELEASE);
    }
    (void)fsys_close_plt(sw->h);
    sw->h          = 0;
    sw->opened     = 0u;
    sw->stage_used = 0u;
    sw->stage_cur  = 0u;
}

static int cdng_sraw_write_frame(cdng_sraw_writer_t *sw, uint8_t slot,
                                 const cdng_wring_meta_t *m, const uint8_t *buf) {
    uint64_t roll_lim = cdng_sraw_active_roll_limit();
    uint64_t proj_idx = (uint64_t)CDNG_SRAW_INDX_HDR_BYTES +
                        ((uint64_t)sw->part_frames + 1ULL) * (uint64_t)CDNG_SRAW_INDX_ENT_BYTES;
    if (sw->opened && sw->part_frames > 0u &&
        (sw->part_frames >= CDNG_SRAW_MAX_IDX_ENTRIES ||
         sw->file_pos + (uint64_t)m->total_bytes + proj_idx > roll_lim)) {
        cdng_sraw_part_finish(sw, slot, 0);
        if (sw->io_failed) return CDNG_EIO;
        sw->part_idx++;
    }
    if (!sw->opened) {
        int orc = cdng_sraw_part_open(sw, slot, m->sraw_seq);
        if (orc != 0) return orc;
    }
    uint64_t foff = sw->file_pos;
    int wrc = cdng_sraw_append(sw, buf, (size_t)m->total_bytes);
    if (wrc != 0) return wrc;
    if (cdng_sraw_idx_va && sw->part_frames < CDNG_SRAW_MAX_IDX_ENTRIES) {
        uint8_t *ent = cdng_sraw_idx_va + (size_t)sw->part_frames * (size_t)CDNG_SRAW_INDX_ENT_BYTES;
        cdng_wr64(ent + 0u,  foff);
        cdng_wr32(ent + 8u,  m->sraw_payload_len);
        cdng_wr16(ent + 12u, m->sraw_gyro_bytes);
        ent[14u] = m->sraw_gyro_slots;
        ent[15u] = m->sraw_flags;
        sw->part_frames++;
    }
    return 0;
}

/* ============================================================================
 * 3b. Route B: Zero-Copy Direct /dev/sda O_DIRECT Linux AIO Engine (v6.62)
 *     - PrFILE2 owns 100% of exFAT metadata (Fsys_FTruncate + Fsys_FlushVolume, PG OFF!)
 *     - Route B owns 100% of .SRAW data clusters (0 Fsys_Write on h -> 0 PFCACHE overlap!)
 *     - Pure on-disk Superfloppy/GPT/MBR + 12-sector VBR + 0x85/0xC0/0xC1 + FAT + 0x81 Bitmap
 *     - Cross-frame QD=12..16 1 MiB AIO (IOCB_CMD_PWRITEV + -EINVAL fallback) directly from wring
 * ============================================================================ */
__attribute__((noinline))
static int cdng_rb_hw_disconnected(const cdng_route_b_ctx_t *rb) {
    if (!rb || !rb->usb_st) return 0;
    const volatile uint8_t *s = rb->usb_st;
    uint8_t flags = __atomic_load_n(s + 0x17u, __ATOMIC_ACQUIRE);
    if ((flags & CDNG_USB_SSD_FLAG_HW_DISCONN) != 0u) return 1;
    uint8_t online = __atomic_load_n(s + 0x14u, __ATOMIC_ACQUIRE);
    uint8_t cc     = __atomic_load_n(s + 0x15u, __ATOMIC_ACQUIRE);
    if (online == 0u && cc == 0u) return 1;
    int32_t lerr = (int32_t)__atomic_load_n((const volatile uint32_t *)(const volatile void *)(s + 0x2cu), __ATOMIC_ACQUIRE);
    return (lerr == 19 || lerr == -19) ? 1 : 0;
}

/* ARMv8.0 ldaxr/stlxr clamped atomic decrement (0 LSE!) */
static void cdng_rb_dec_open_count(cdng_route_b_ctx_t *rb) {
    if (!rb || !rb->open_cnt_held || !rb->usb_st) return;
    volatile uint32_t *cnt_p = (volatile uint32_t *)(volatile void *)(rb->usb_st + 0xb8u);
    uint32_t cur = __atomic_load_n(cnt_p, __ATOMIC_ACQUIRE);
    while (cur > 0u) {
        if (__atomic_compare_exchange_n(cnt_p, &cur, cur - 1u, 1, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE))
            break;
    }
    rb->open_cnt_held = 0u;
}

__attribute__((noinline))
static void cdng_rb_close_dev(cdng_route_b_ctx_t *rb) {
    if (!rb) return;
    if (rb->aio_ready) {
        (void)cdng_sys2(CDNG_NR_IO_DESTROY, (long)rb->aio_ctx, 0L);
        rb->aio_ctx   = 0ULL;
        rb->aio_ready = 0u;
    }
    if (rb->sda_fd > 0) {
        (void)cdng_sys3(CDNG_NR_CLOSE, (long)(rb->sda_fd - 1), 0L, 0L);
        rb->sda_fd = 0;
    }
    /* STRICT INVARIANT: decrement active_open_count strictly AFTER io_destroy + close(sda_fd)! */
    cdng_rb_dec_open_count(rb);
    if (rb->usb_st) {
        (void)cdng_sys3(CDNG_NR_MUNMAP, (long)rb->usb_st, 4096L, 0L);
        rb->usb_st = 0;
    }
}

__attribute__((noinline))
static int cdng_rb_open_dev(cdng_route_b_ctx_t *rb) {
    if (!rb) return 0;
    if (rb->sda_fd > 0 && rb->usb_st) return 1;
    cdng_rb_close_dev(rb);

    long sfd = cdng_sys4(CDNG_NR_OPENAT, CDNG_AT_FDCWD, (long)cdng_usb_state_path,
                         CDNG_O_RDWR | CDNG_O_CLOEXEC, 0);
    if (sfd < 0) return 0;
    long sva = cdng_sys6(CDNG_NR_MMAP, 0L, 4096L, CDNG_PROT_RW, CDNG_MAP_SHARED, sfd, 0L);
    (void)cdng_sys3(CDNG_NR_CLOSE, sfd, 0L, 0L);
    if (sva < 0 && sva >= -4095L) return 0;

    rb->usb_st = (volatile uint8_t *)(uintptr_t)sva;
    uint32_t smagic = cdng_rd32((const uint8_t *)(uintptr_t)sva);
    uint32_t sver   = cdng_rd32((const uint8_t *)(uintptr_t)(sva + 4u));
    if (smagic != CDNG_USB_SSD_STATE_MAGIC || sver != CDNG_USB_SSD_STATE_VER ||
        rb->usb_st[0x10u] == 0u || rb->usb_st[0x14u] == 0u || cdng_rb_hw_disconnected(rb)) {
        cdng_rb_close_dev(rb);
        return 0;
    }

    char dpath[32];
    int nul_ok = 0;
    for (uint32_t i = 0u; i < 32u; i++) {
        dpath[i] = (char)rb->usb_st[0x38u + i];
        if (dpath[i] == '\0') { nul_ok = 1; break; }
    }
    if (!nul_ok || dpath[0] != '/' || dpath[1] != 'd' || dpath[2] != 'e' ||
        dpath[3] != 'v' || dpath[4] != '/' || dpath[5] != 's' || dpath[6] != 'd' || dpath[7] == '\0') {
        cdng_rb_close_dev(rb);
        return 0;
    }

    long fd = cdng_sys4(CDNG_NR_OPENAT, CDNG_AT_FDCWD, (long)dpath,
                        CDNG_O_RDWR | CDNG_O_DIRECT | CDNG_O_CLOEXEC, 0);
    if (fd < 0) {
        cdng_rb_close_dev(rb);
        return 0;
    }
    volatile uint32_t *cnt_p = (volatile uint32_t *)(volatile void *)(rb->usb_st + 0xb8u);
    (void)__atomic_add_fetch(cnt_p, 1u, __ATOMIC_ACQ_REL);
    rb->open_cnt_held = 1u;
    rb->sda_fd        = (int)fd + 1;

    int ssz = 0;
    uint64_t dsz = 0ULL;
    if (cdng_sys3(CDNG_NR_IOCTL, fd, (long)CDNG_BLKSSZGET, (long)&ssz) < 0 ||
        cdng_sys3(CDNG_NR_IOCTL, fd, (long)CDNG_BLKGETSIZE64, (long)&dsz) < 0 ||
        ssz < 512 || ssz > 4096 || (ssz & (ssz - 1)) != 0 ||
        dsz < (uint64_t)(uint32_t)ssz * 64ULL) {
        cdng_rb_close_dev(rb);
        return 0;
    }
    rb->logical_bps = (uint32_t)ssz;
    rb->disk_bytes  = dsz;
    return 1;
}

__attribute__((noinline))
static int cdng_rb_pread_aligned(cdng_route_b_ctx_t *rb, uint64_t disk_off, size_t len,
                                 uint8_t *dst_buf, size_t dst_cap, const uint8_t **out_ptr) {
    if (!rb || rb->sda_fd <= 0 || !dst_buf || len == 0u || disk_off > rb->disk_bytes ||
        len > (size_t)(rb->disk_bytes - disk_off))
        return 0;
    uint64_t a_off = disk_off & ~4095ULL;
    size_t lead    = (size_t)(disk_off - a_off);
    size_t a_len   = (lead + len + 4095u) & ~(size_t)4095u;
    if (a_off + (uint64_t)a_len > rb->disk_bytes) {
        uint32_t bps = rb->logical_bps ? rb->logical_bps : 512u;
        a_len = (lead + len + (size_t)bps - 1u) & ~(size_t)(bps - 1u);
        if (a_off + (uint64_t)a_len > rb->disk_bytes) return 0;
    }
    if (a_len > dst_cap) return 0;

    size_t got = 0u;
    while (got < a_len) {
        long r = cdng_sys4(CDNG_NR_PREAD64, (long)(rb->sda_fd - 1),
                           (long)(dst_buf + got), (long)(a_len - got), (long)(a_off + (uint64_t)got));
        if (r == CDNG_EINTR) {
            if (cdng_rb_hw_disconnected(rb)) { rb->hw_disconn = 1u; return 0; }
            continue;
        }
        if (r <= 0) return 0;
        got += (size_t)r;
    }
    if (out_ptr) *out_ptr = dst_buf + lead;
    return 1;
}

__attribute__((noinline))
static int cdng_rb_validate_vbr(cdng_route_b_ctx_t *rb, uint64_t part_lba, uint64_t part_secs,
                                cdng_rb_cand_t *out) {
    uint32_t lbps = rb->logical_bps;
    uint64_t disk_secs = rb->disk_bytes / (uint64_t)lbps;
    if (part_lba >= disk_secs || part_secs < 64ULL || part_secs > disk_secs - part_lba)
        return 0;
    uint64_t part_bytes = part_lba * (uint64_t)lbps;
    if ((part_bytes & 4095ULL) != 0ULL) return 0;

    size_t vbr_bytes = (size_t)lbps * 12u;
    const uint8_t *vbr = 0;
    if (!cdng_rb_pread_aligned(rb, part_bytes, vbr_bytes, rb->fat_win, CDNG_RB_FAT_WIN_BYTES, &vbr))
        return 0;
    rb->fat_win_valid = 0u;

    /* 12-sector exFAT VBR validation (b2_exfat_safety_spec.md Section 1.3) */
    if (vbr[0] != 0xEBu || vbr[1] != 0x76u || vbr[2] != 0x90u) return 0;
    static const uint8_t k_oem[8] = { 'E','X','F','A','T',' ',' ',' ' };
    for (uint32_t i = 0u; i < 8u; i++) {
        if (vbr[3u + i] != k_oem[i]) return 0;
    }
    for (uint32_t i = 11u; i < 64u; i++) {
        if (vbr[i] != 0u) return 0;
    }
    if (cdng_rd16(vbr + 510u) != 0xAA55u) return 0;
    if (cdng_rd16(vbr + 104u) != 0x0100u) return 0;

    uint32_t bps_sh = vbr[108u];
    uint32_t spc_sh = vbr[109u];
    if (bps_sh < 9u || bps_sh > 12u || (1u << bps_sh) != lbps) return 0;
    if (bps_sh + spc_sh > 25u) return 0;
    uint64_t bpc = (uint64_t)lbps << spc_sh;
    if (bpc < 4096ULL) return 0;

    uint16_t vflags = cdng_rd16(vbr + 106u);
    if ((vflags & 0x04u) != 0u) return 0; /* MediaFailure */
    uint8_t nfats = vbr[110u];
    uint8_t afat  = (uint8_t)(vflags & 1u);
    if (nfats != 1u && nfats != 2u) return 0;
    if (nfats == 1u && afat != 0u) return 0;

    /* Exact 11-sector exFAT BootChecksum (excluding offsets 106, 107, 112) */
    uint32_t cs = 0u;
    uint32_t n11 = 11u * lbps;
    for (uint32_t i = 0u; i < n11; i++) {
        if (i == 106u || i == 107u || i == 112u) continue;
        cs = ((cs & 1u) ? 0x80000000u : 0u) + (cs >> 1) + (uint32_t)vbr[i];
    }
    const uint8_t *sec11 = vbr + n11;
    for (uint32_t i = 0u; i < lbps; i += 4u) {
        if (cdng_rd32(sec11 + i) != cs) return 0;
    }

    uint64_t vbr_poff = cdng_rd64(vbr + 64u);
    if (vbr_poff != 0ULL && vbr_poff != part_lba) return 0;

    uint64_t vol_len   = cdng_rd64(vbr + 72u);
    uint32_t fat_off   = cdng_rd32(vbr + 80u);
    uint32_t fat_len   = cdng_rd32(vbr + 84u);
    uint32_t heap_off  = cdng_rd32(vbr + 88u);
    uint32_t clus_cnt  = cdng_rd32(vbr + 92u);
    uint32_t root_clus = cdng_rd32(vbr + 96u);
    uint64_t spc       = 1ULL << spc_sh;

    if (clus_cnt < 16u || clus_cnt > 0xFFFFFFF5u) return 0;
    if (fat_off < 24u) return 0;
    uint64_t min_fat = ((((uint64_t)clus_cnt + 2ULL) * 4ULL) + (uint64_t)lbps - 1ULL) / (uint64_t)lbps;
    if ((uint64_t)fat_len < min_fat) return 0;
    if ((uint64_t)heap_off < (uint64_t)fat_off + (uint64_t)nfats * (uint64_t)fat_len) return 0;
    if ((((uint64_t)heap_off * (uint64_t)lbps) & 4095ULL) != 0ULL) return 0;
    if (vol_len <= (uint64_t)heap_off || ((vol_len - (uint64_t)heap_off) / spc) < (uint64_t)clus_cnt) return 0;
    if (vol_len > disk_secs - part_lba) return 0;
    if (root_clus < 2u || root_clus >= clus_cnt + 2u) return 0;

    out->part_start_bytes = part_bytes;
    out->fat_start_bytes  = part_bytes + ((uint64_t)fat_off + (uint64_t)afat * (uint64_t)fat_len) * (uint64_t)lbps;
    out->heap_start_bytes = part_bytes + (uint64_t)heap_off * (uint64_t)lbps;
    out->heap_end_bytes   = out->heap_start_bytes + (uint64_t)clus_cnt * bpc;
    out->bpc              = bpc;
    out->bps              = lbps;
    out->cluster_count    = clus_cnt;
    out->root_clus        = root_clus;
    out->active_fat       = afat;
    return 1;
}

static void cdng_rb_add_cand(cdng_route_b_ctx_t *rb, uint64_t lba, uint64_t secs) {
    if (rb->cand_count >= 8u) return;
    cdng_rb_cand_t c;
    if (cdng_rb_validate_vbr(rb, lba, secs, &c)) {
        for (uint32_t i = 0u; i < rb->cand_count; i++) {
            if (rb->cands[i].part_start_bytes == c.part_start_bytes) return;
        }
        rb->cands[rb->cand_count++] = c;
    }
}

__attribute__((noinline))
static int cdng_rb_discover_partitions(cdng_route_b_ctx_t *rb) {
    rb->cand_count = 0u;
    uint32_t lbps = rb->logical_bps;
    uint64_t dsecs = rb->disk_bytes / (uint64_t)lbps;
    uint8_t lba0[512];
    const uint8_t *p0 = 0;
    if (!cdng_rb_pread_aligned(rb, 0ULL, 512u, rb->fat_win, CDNG_RB_FAT_WIN_BYTES, &p0))
        return 0;
    cdng_bcopy(lba0, p0, 512u);
    rb->fat_win_valid = 0u;

    if (cdng_rd16(lba0 + 510u) != 0xAA55u) return 0;

    /* 1. Superfloppy (exFAT VBR directly at LBA 0) */
    if (lba0[3] == 'E' && lba0[4] == 'X' && lba0[5] == 'F' && lba0[6] == 'A' &&
        lba0[7] == 'T' && lba0[8] == ' ' && lba0[9] == ' ' && lba0[10] == ' ') {
        cdng_rb_add_cand(rb, 0ULL, dsecs);
        return (rb->cand_count > 0u) ? 1 : 0;
    }

    /* 2. Check Protective MBR (type 0xEE -> GPT) */
    int has_gpt = 0;
    for (uint32_t i = 0u; i < 4u; i++) {
        if (lba0[446u + i * 16u + 4u] == 0xEEu) { has_gpt = 1; break; }
    }
    if (has_gpt) {
        const uint8_t *gh = 0;
        if (cdng_rb_pread_aligned(rb, (uint64_t)lbps, lbps, rb->fat_win, CDNG_RB_FAT_WIN_BYTES, &gh)) {
            uint8_t gh_cp[512];
            uint32_t hsz = cdng_rd32(gh + 12u);
            if (gh[0]=='E' && gh[1]=='F' && gh[2]=='I' && gh[3]==' ' &&
                gh[4]=='P' && gh[5]=='A' && gh[6]=='R' && gh[7]=='T' &&
                hsz >= 92u && hsz <= lbps && hsz <= sizeof(gh_cp)) {
                cdng_bcopy(gh_cp, gh, hsz);
                uint32_t want_crc = cdng_rd32(gh_cp + 16u);
                cdng_wr32(gh_cp + 16u, 0u);
                if (cdng_crc32(gh_cp, hsz) == want_crc) {
                    uint64_t pe_lba = cdng_rd64(gh_cp + 72u);
                    uint32_t n_ents = cdng_rd32(gh_cp + 80u);
                    uint32_t ent_sz = cdng_rd32(gh_cp + 84u);
                    if (pe_lba >= 2ULL && ent_sz >= 128u && ent_sz <= 512u && n_ents <= 128u) {
                        uint64_t g_lba[8];
                        uint64_t g_sec[8];
                        uint32_t g_cnt = 0u;
                        static const uint8_t k_basic_guid[16] = {
                            0xa2u,0xa0u,0xd0u,0xebu, 0xe5u,0xb9u, 0x33u,0x44u,
                            0x87u,0xc0u, 0x68u,0xb6u,0xb7u,0x26u,0x99u,0xc7u
                        };
                        size_t arr_b = (size_t)n_ents * (size_t)ent_sz;
                        if (arr_b <= CDNG_RB_FAT_WIN_BYTES) {
                            const uint8_t *pe = 0;
                            if (cdng_rb_pread_aligned(rb, pe_lba * (uint64_t)lbps, arr_b,
                                                      rb->fat_win, CDNG_RB_FAT_WIN_BYTES, &pe)) {
                                for (uint32_t e = 0u; e < n_ents && g_cnt < 8u; e++) {
                                    const uint8_t *ent = pe + (size_t)e * (size_t)ent_sz;
                                    int eq = 1;
                                    for (uint32_t b = 0u; b < 16u; b++) {
                                        if (ent[b] != k_basic_guid[b]) { eq = 0; break; }
                                    }
                                    if (!eq) continue;
                                    uint64_t sl = cdng_rd64(ent + 32u);
                                    uint64_t el = cdng_rd64(ent + 40u);
                                    if (sl > 0ULL && el >= sl && el < dsecs) {
                                        g_lba[g_cnt] = sl;
                                        g_sec[g_cnt] = el - sl + 1ULL;
                                        g_cnt++;
                                    }
                                }
                            }
                        }
                        for (uint32_t k = 0u; k < g_cnt; k++) {
                            cdng_rb_add_cand(rb, g_lba[k], g_sec[k]);
                        }
                    }
                }
            }
        }
        return (rb->cand_count > 0u) ? 1 : 0;
    }

    /* 3. MBR partitions (prioritize type 0x07, also probe other non-zero entries) */
    for (uint32_t pass = 0u; pass < 2u; pass++) {
        for (uint32_t i = 0u; i < 4u; i++) {
            const uint8_t *ent = lba0 + 446u + i * 16u;
            uint8_t ptype = ent[4u];
            if (ptype == 0u) continue;
            if ((pass == 0u && ptype != 0x07u) || (pass == 1u && ptype == 0x07u)) continue;
            uint64_t sl = (uint64_t)cdng_rd32(ent + 8u);
            uint64_t ns = (uint64_t)cdng_rd32(ent + 12u);
            if (sl > 0ULL && ns > 0ULL && sl < dsecs && ns <= dsecs - sl) {
                cdng_rb_add_cand(rb, sl, ns);
            }
        }
    }
    return (rb->cand_count > 0u) ? 1 : 0;
}

__attribute__((noinline))
static int cdng_rb_session_probe(char drv) {
    if (!drv) return 0;
    cdng_fsys_ftruncate_fn ftrunc_fn = (cdng_fsys_ftruncate_fn)dlsym_plt(0, cdng_sym_ftruncate);
    cdng_fsys_drv_op_fn    flush_fn  = (cdng_fsys_drv_op_fn)dlsym_plt(0, cdng_sym_flush_vol);
    cdng_fsys_get_free_fn  gfree_fn  = (cdng_fsys_get_free_fn)dlsym_plt(0, cdng_sym_get_free);
    cdng_fsys_get_free_fn  ufree_fn  = (cdng_fsys_get_free_fn)dlsym_plt(0, cdng_sym_upd_free);
    if (!ftrunc_fn || !flush_fn || (!gfree_fn && !ufree_fn))
        return 0;

    if (!cdng_sraw_buf_alloc_route_b())
        return 0;
    cdng_route_b_ctx_t *rb = cdng_rb_ctx;
    rb->ftrunc_fn    = ftrunc_fn;
    rb->flush_vol_fn = flush_fn;
    rb->get_free_fn  = gfree_fn;
    rb->upd_free_fn  = ufree_fn;
    rb->drv_letter   = (uint8_t)drv;

    if (!cdng_rb_open_dev(rb) || !cdng_rb_discover_partitions(rb)) {
        cdng_rb_close_dev(rb);
        cdng_sraw_buf_free();
        return 0;
    }
    return 1;
}

static uint64_t cdng_rb_query_free_bytes(cdng_route_b_ctx_t *rb) {
    if (!rb) return 0ULL;
    cdng_fsys_free_info_t fi;
    cdng_bzero(&fi, sizeof(fi));
    int ok = 0;
    if (rb->get_free_fn && rb->get_free_fn(rb->drv_letter, &fi) == 0 &&
        fi.bytes_per_sector >= 512u && fi.sectors_per_cluster >= 1u && fi.free_cluster > 0u) {
        ok = 1;
    } else if (rb->upd_free_fn) {
        cdng_bzero(&fi, sizeof(fi));
        if (rb->upd_free_fn(rb->drv_letter, &fi) == 0 &&
            fi.bytes_per_sector >= 512u && fi.sectors_per_cluster >= 1u && fi.free_cluster > 0u) {
            ok = 1;
        }
    }
    if (!ok) return 0ULL;
    uint64_t bpc = (uint64_t)fi.bytes_per_sector * (uint64_t)fi.sectors_per_cluster;
    return (uint64_t)fi.free_cluster * bpc;
}

static inline uint64_t cdng_rb_clus_to_disk(const cdng_extent_map_t *m, uint32_t clus) {
    return m->heap_start_bytes + (uint64_t)(clus - 2u) * m->bpc;
}

__attribute__((noinline))
static int cdng_rb_fat_read_u32(cdng_route_b_ctx_t *rb, uint64_t fat_start, uint32_t clus, uint32_t *out) {
    uint64_t byte_off = fat_start + (uint64_t)clus * 4ULL;
    uint64_t win_off  = byte_off & ~(uint64_t)(CDNG_RB_FAT_WIN_BYTES - 1u);
    if (!rb->fat_win_valid || rb->fat_win_off != win_off) {
        size_t rlen = CDNG_RB_FAT_WIN_BYTES;
        if (win_off >= rb->disk_bytes) return 0;
        if ((uint64_t)rlen > rb->disk_bytes - win_off) {
            rlen = (size_t)((rb->disk_bytes - win_off) & ~4095ULL);
        }
        if (rlen < 4096u) return 0;
        const uint8_t *p = 0;
        if (!cdng_rb_pread_aligned(rb, win_off, rlen, rb->fat_win, CDNG_RB_FAT_WIN_BYTES, &p))
            return 0;
        rb->fat_win_off   = win_off;
        rb->fat_win_valid = 1u;
    }
    size_t in_win = (size_t)(byte_off - win_off);
    if (in_win + 4u > CDNG_RB_FAT_WIN_BYTES) return 0;
    *out = cdng_rd32(rb->fat_win + in_win);
    return 1;
}

/* 0x81 Allocation Bitmap Firewall: verifies bit (clus - 2) == 1 on /dev/sda (handles multi-cluster bitmaps!) */
static int cdng_rb_bitmap_bit_is_one(cdng_route_b_ctx_t *rb, uint32_t clus) {
    const cdng_extent_map_t *m = &rb->map;
    if (clus < 2u || clus >= m->cluster_count + 2u) return 0;
    uint64_t bit_idx  = (uint64_t)(clus - 2u);
    uint64_t byte_idx = bit_idx >> 3;
    if (byte_idx >= m->bitmap_bytes) return 0;

    uint32_t c_idx = (uint32_t)(byte_idx / m->bpc);
    uint64_t in_c  = byte_idx % m->bpc;
    uint32_t bclus = m->bitmap_first_clus;
    if (c_idx > 0u) {
        if (rb->bm_cache_clus >= 2u && rb->bm_cache_idx <= c_idx) {
            bclus = rb->bm_cache_clus;
            for (uint32_t step = rb->bm_cache_idx; step < c_idx; step++) {
                uint32_t nxt = 0u;
                if (!cdng_rb_fat_read_u32(rb, m->fat_start_bytes, bclus, &nxt)) return 0;
                if (nxt < 2u || nxt >= m->cluster_count + 2u) return 0;
                bclus = nxt;
            }
        } else {
            for (uint32_t step = 0u; step < c_idx; step++) {
                uint32_t nxt = 0u;
                if (!cdng_rb_fat_read_u32(rb, m->fat_start_bytes, bclus, &nxt)) return 0;
                if (nxt < 2u || nxt >= m->cluster_count + 2u) return 0;
                bclus = nxt;
            }
        }
        rb->bm_cache_idx  = c_idx;
        rb->bm_cache_clus = bclus;
    }

    uint64_t disk_b = cdng_rb_clus_to_disk(m, bclus) + in_c;
    uint64_t w_off  = disk_b & ~4095ULL;
    if (!rb->bm_win_valid || rb->bm_win_off != w_off) {
        const uint8_t *p = 0;
        if (!cdng_rb_pread_aligned(rb, w_off, CDNG_RB_BM_WIN_BYTES, rb->bm_win, CDNG_RB_BM_WIN_BYTES, &p))
            return 0;
        rb->bm_win_off   = w_off;
        rb->bm_win_valid = 1u;
    }
    uint8_t byte_val = rb->bm_win[(size_t)(disk_b - w_off)];
    return ((byte_val >> (uint32_t)(bit_idx & 7u)) & 1u) ? 1 : 0;
}

__attribute__((noinline))
static int cdng_rb_verify_bitmap_run(cdng_route_b_ctx_t *rb, uint32_t c_start, uint32_t n_clus) {
    if (n_clus == 0u) return 0;
    if (n_clus <= 64u) {
        for (uint32_t i = 0u; i < n_clus; i++) {
            if (!cdng_rb_bitmap_bit_is_one(rb, c_start + i)) return 0;
        }
        return 1;
    }
    /* Verify endpoints + 16 evenly spaced interior clusters */
    uint32_t step = n_clus >> 4;
    if (step == 0u) step = 1u;
    for (uint32_t i = 0u; i < n_clus; i += step) {
        if (!cdng_rb_bitmap_bit_is_one(rb, c_start + i)) return 0;
    }
    return cdng_rb_bitmap_bit_is_one(rb, c_start + n_clus - 1u);
}

static char cdng_rb_upcase(char c) {
    return (c >= 'a' && c <= 'z') ? (char)(c - ('a' - 'A')) : c;
}

typedef struct {
    uint32_t first_clus;
    uint64_t data_len;
    uint64_t valid_data_len;
    uint64_t c0_disk_off;
    uint8_t  sflags;
    uint8_t  found;
    uint8_t  bm_found;
    uint8_t  pad;
    uint32_t bm_clus;
    uint64_t bm_len;
} cdng_rb_dent_res_t;

__attribute__((noinline))
static int cdng_rb_dir_find(cdng_route_b_ctx_t *rb, const cdng_rb_cand_t *cand,
                            uint32_t dir_clus, uint8_t dir_no_fat, uint64_t dir_len,
                            const char *target_name, int want_dir, int scan_bitmap,
                            cdng_rb_dent_res_t *out) {
    cdng_bzero(out, sizeof(*out));
    uint32_t tlen = 0u;
    while (target_name[tlen] != '\0' && tlen < 31u) tlen++;
    if (tlen == 0u) return 0;

    uint32_t max_clus = (dir_len > 0ULL) ? (uint32_t)((dir_len + cand->bpc - 1ULL) / cand->bpc) : 64u;
    if (max_clus == 0u) max_clus = 1u;
    if (max_clus > 256u) max_clus = 256u;

    /* Streaming 0x85/0xC0/0xC1 state carried across 64 KiB chunks & cluster boundaries */
    int      in_set = 0;
    uint32_t sec_rem = 0u;
    uint16_t calc_cs = 0u;
    uint16_t want_cs = 0u;
    uint16_t f_attr  = 0u;
    uint8_t  sflags  = 0u;
    uint8_t  nlen    = 0u;
    uint32_t fclus   = 0u;
    uint64_t dlen    = 0ULL;
    uint64_t vdl     = 0ULL;
    uint64_t c0_off  = 0ULL;
    uint32_t npos    = 0u;
    int      nmatch  = 1;
    int      saw_c0  = 0;

    uint32_t cur = dir_clus;
    int eod = 0;
    for (uint32_t ci = 0u; ci < max_clus && !eod; ci++) {
        if (cur < 2u || cur >= cand->cluster_count + 2u) break;
        uint64_t clus_disk = cand->heap_start_bytes + (uint64_t)(cur - 2u) * cand->bpc;
        uint64_t rem_c = cand->bpc;
        uint64_t off_c = 0ULL;
        while (rem_c > 0ULL && !eod) {
            size_t chunk = (rem_c > (uint64_t)CDNG_RB_FAT_WIN_BYTES) ? CDNG_RB_FAT_WIN_BYTES : (size_t)rem_c;
            const uint8_t *buf = 0;
            if (!cdng_rb_pread_aligned(rb, clus_disk + off_c, chunk, rb->fat_win, CDNG_RB_FAT_WIN_BYTES, &buf))
                return 0;
            rb->fat_win_valid = 0u;

            for (size_t pos = 0u; pos + 32u <= chunk; pos += 32u) {
                const uint8_t *e = buf + pos;
                uint8_t et = e[0];
                if (et == 0x00u) { eod = 1; break; }

                if (scan_bitmap && et == 0x81u && (e[1] & 1u) == cand->active_fat) {
                    out->bm_found = 1u;
                    out->bm_clus  = cdng_rd32(e + 20u);
                    out->bm_len   = cdng_rd64(e + 24u);
                }

                if (in_set) {
                    if (et < 0xC0u) {
                        in_set = 0; /* broken secondary run */
                    } else {
                        for (uint32_t b = 0u; b < 32u; b++) {
                            calc_cs = (uint16_t)(((calc_cs & 1u) ? 0x8000u : 0u) + (calc_cs >> 1) + (uint32_t)e[b]);
                        }
                        if (et == 0xC0u && !saw_c0) {
                            saw_c0 = 1;
                            sflags = e[1];
                            nlen   = e[3];
                            vdl    = cdng_rd64(e + 8u);
                            fclus  = cdng_rd32(e + 20u);
                            dlen   = cdng_rd64(e + 24u);
                            c0_off = clus_disk + off_c + (uint64_t)pos;
                            if (nlen != tlen) nmatch = 0;
                        } else if (et == 0xC1u && saw_c0) {
                            for (uint32_t k = 0u; k < 15u && npos < nlen; k++, npos++) {
                                uint16_t ch = cdng_rd16(e + 2u + k * 2u);
                                if (ch > 0x7Fu || npos >= tlen ||
                                    cdng_rb_upcase((char)ch) != cdng_rb_upcase(target_name[npos])) {
                                    nmatch = 0;
                                }
                            }
                        }
                        if (--sec_rem == 0u) {
                            in_set = 0;
                            int is_dir = ((f_attr & 0x10u) != 0u) ? 1 : 0;
                            if (saw_c0 && nmatch && npos == tlen && calc_cs == want_cs && is_dir == want_dir) {
                                out->found          = 1u;
                                out->first_clus     = fclus;
                                out->data_len       = dlen;
                                out->valid_data_len = vdl;
                                out->c0_disk_off    = c0_off;
                                out->sflags         = sflags;
                                if (!scan_bitmap || out->bm_found) { eod = 1; break; }
                            }
                        }
                        continue;
                    }
                }

                if (et == 0x85u) {
                    uint8_t sc = e[1];
                    if (sc >= 2u && sc <= 18u) {
                        in_set  = 1;
                        sec_rem = sc;
                        want_cs = cdng_rd16(e + 2u);
                        f_attr  = cdng_rd16(e + 4u);
                        calc_cs = 0u;
                        for (uint32_t b = 0u; b < 32u; b++) {
                            if (b == 2u || b == 3u) continue;
                            calc_cs = (uint16_t)(((calc_cs & 1u) ? 0x8000u : 0u) + (calc_cs >> 1) + (uint32_t)e[b]);
                        }
                        saw_c0 = 0; npos = 0u; nmatch = 1;
                        sflags = 0u; nlen = 0u; fclus = 0u; dlen = 0ULL; vdl = 0ULL; c0_off = 0ULL;
                    }
                }
            }
            off_c += (uint64_t)chunk;
            rem_c -= (uint64_t)chunk;
        }
        if (eod) break;
        if (dir_no_fat) {
            cur++;
        } else {
            uint32_t nxt = 0u;
            if (!cdng_rb_fat_read_u32(rb, cand->fat_start_bytes, cur, &nxt)) break;
            if (nxt >= 0xFFFFFFF8u) break;
            cur = nxt;
        }
    }
    return out->found ? 1 : 0;
}

__attribute__((noinline))
static int cdng_rb_push_run(cdng_route_b_ctx_t *rb, uint32_t run_start, uint32_t run_len, uint64_t *io_foff) {
    cdng_extent_map_t *m = &rb->map;
    if (!cdng_rb_verify_bitmap_run(rb, run_start, run_len)) return 0;
    uint64_t d_off = cdng_rb_clus_to_disk(m, run_start);
    uint64_t r_b   = (uint64_t)run_len * m->bpc;
    if (m->count > 0u && m->ext[m->count - 1u].disk_off + m->ext[m->count - 1u].len == d_off) {
        m->ext[m->count - 1u].len += r_b;
    } else {
        if (m->count >= CDNG_RB_EXTENT_MAX) return -2;
        cdng_extent_t *ne = &m->ext[m->count++];
        ne->file_off = *io_foff;
        ne->disk_off = d_off;
        ne->len      = r_b;
    }
    *io_foff += r_b;
    return 1;
}

/* Walk FAT or NoFatChain range, coalesce contiguous runs into map->ext[512], and enforce 0x81 Bitmap!
 * Returns: 1 = OK, 0 = fail/corrupt, -2 = exceeded 512 extents (trigger clean part roll / fallback). */
__attribute__((noinline))
static int cdng_rb_walk_clusters(cdng_route_b_ctx_t *rb, uint32_t start_clus,
                                 uint32_t need_clus, int is_extend) {
    cdng_extent_map_t *m = &rb->map;
    if (need_clus == 0u) return 0;
    uint64_t cur_foff = is_extend ? m->total_bytes : 0ULL;
    if (!is_extend) {
        m->count       = 0u;
        m->total_bytes = 0ULL;
    }

    if (m->no_fat_chain) {
        if (start_clus < 2u || (uint64_t)start_clus + (uint64_t)need_clus > (uint64_t)m->cluster_count + 2ULL)
            return 0;
        int prc = cdng_rb_push_run(rb, start_clus, need_clus, &cur_foff);
        if (prc != 1) return prc;
        m->last_cluster = start_clus + need_clus - 1u;
        m->total_bytes  = cur_foff;
        return 1;
    }

    /* Fragmented FAT chain walk with cycle/bounds/bad-cluster/EOC/512-cap/0x81-bitmap firewall */
    uint32_t cur = start_clus;
    uint32_t visited = 0u;
    uint32_t run_start = 0u;
    uint32_t run_len   = 0u;

    while (visited < need_clus) {
        if (cur < 2u || cur >= m->cluster_count + 2u) return 0;
        if (run_len == 0u) {
            run_start = cur;
            run_len   = 1u;
        } else if (cur == run_start + run_len) {
            run_len++;
        } else {
            int prc = cdng_rb_push_run(rb, run_start, run_len, &cur_foff);
            if (prc != 1) return prc;
            run_start = cur;
            run_len   = 1u;
        }
        visited++;

        uint32_t nxt = 0u;
        if (!cdng_rb_fat_read_u32(rb, m->fat_start_bytes, cur, &nxt)) return 0;
        if (visited == need_clus) {
            if (nxt < 0xFFFFFFF8u) return 0; /* MUST end at exact EOC! */
            break;
        }
        if (nxt == 0u || nxt == 0xFFFFFFF7u || nxt >= 0xFFFFFFF8u) return 0;
        cur = nxt;
    }

    if (run_len > 0u) {
        int prc = cdng_rb_push_run(rb, run_start, run_len, &cur_foff);
        if (prc != 1) return prc;
    }
    m->last_cluster = cur;
    m->total_bytes  = cur_foff;
    return 1;
}

static void cdng_rb_format_sraw_basename(char out[16], uint32_t clip_idx, uint32_t part_idx) {
    char stem[12];
    cdng_format_sraw_stem(stem, clip_idx);
    uint32_t p = 0u;
    for (uint32_t i = 0u; stem[i]; i++) out[p++] = stem[i];
    if (part_idx > 0u) {
        uint32_t pt = part_idx % 100u;
        out[p++] = '_';
        out[p++] = (char)('0' + (pt / 10u) % 10u);
        out[p++] = (char)('0' + (pt % 10u));
    }
    out[p++] = '.'; out[p++] = 'S'; out[p++] = 'R'; out[p++] = 'A'; out[p++] = 'W';
    out[p] = '\0';
}

__attribute__((noinline))
static int cdng_rb_map_file(cdng_route_b_ctx_t *rb, uint32_t clip_idx, uint32_t part_idx, uint64_t prealloc) {
    char clip_dir[12];
    char sraw_base[16];
    cdng_format_clip_name(clip_dir, clip_idx);
    cdng_rb_format_sraw_basename(sraw_base, clip_idx, part_idx);

    uint32_t match_cnt = 0u;
    uint32_t match_ci  = 0u;
    cdng_rb_dent_res_t win_root;
    cdng_rb_dent_res_t win_file;
    cdng_bzero(&win_root, sizeof(win_root));
    cdng_bzero(&win_file, sizeof(win_file));

    for (uint32_t ci = 0u; ci < rb->cand_count; ci++) {
        const cdng_rb_cand_t *c = &rb->cands[ci];
        cdng_rb_dent_res_t r_raw, r_clip, r_file;
        if (!cdng_rb_dir_find(rb, c, c->root_clus, 0u, 0ULL, "SONY_RAW", 1, 1, &r_raw))
            continue;
        if (!r_raw.bm_found || r_raw.bm_clus < 2u || r_raw.bm_clus >= c->cluster_count + 2u ||
            r_raw.bm_len < (((uint64_t)c->cluster_count + 7ULL) >> 3))
            continue;
        if (!cdng_rb_dir_find(rb, c, r_raw.first_clus, (r_raw.sflags & 2u) ? 1u : 0u,
                              r_raw.data_len, clip_dir, 1, 0, &r_clip))
            continue;
        if (!cdng_rb_dir_find(rb, c, r_clip.first_clus, (r_clip.sflags & 2u) ? 1u : 0u,
                              r_clip.data_len, sraw_base, 0, 0, &r_file))
            continue;
        if ((r_file.sflags & 1u) == 0u ||
            r_file.data_len != prealloc || r_file.valid_data_len != prealloc ||
            r_file.first_clus < 2u || r_file.first_clus >= c->cluster_count + 2u)
            continue;
        match_cnt++;
        match_ci = ci;
        win_root = r_raw;
        win_file = r_file;
    }
    /* Strict multi-partition disambiguation gate: require EXACTLY 1 matching partition! */
    if (match_cnt != 1u) return 0;

    const cdng_rb_cand_t *c = &rb->cands[match_ci];
    cdng_extent_map_t *m = &rb->map;
    cdng_bzero(m, sizeof(*m));
    m->part_start_bytes  = c->part_start_bytes;
    m->fat_start_bytes   = c->fat_start_bytes;
    m->heap_start_bytes  = c->heap_start_bytes;
    m->heap_end_bytes    = c->heap_end_bytes;
    m->bitmap_bytes      = win_root.bm_len;
    m->bitmap_first_clus = win_root.bm_clus;
    m->bpc               = c->bpc;
    m->bps               = c->bps;
    m->cluster_count     = c->cluster_count;
    m->active_fat        = c->active_fat;
    m->first_cluster     = win_file.first_clus;
    m->dir_ent_disk_off  = win_file.c0_disk_off;
    m->no_fat_chain      = (win_file.sflags & 2u) ? 1u : 0u;
    rb->bm_win_valid     = 0u;
    rb->bm_cache_idx     = 0u;
    rb->bm_cache_clus    = 0u;

    uint32_t need_clus = (uint32_t)((prealloc + m->bpc - 1ULL) / m->bpc);
    return (cdng_rb_walk_clusters(rb, m->first_cluster, need_clus, 0) == 1) ? 1 : 0;
}

__attribute__((noinline))
static int cdng_rb_ext_lookup(cdng_extent_map_t *m, uint64_t file_off,
                              uint64_t *out_disk_off, uint64_t *out_rem) {
    if (!m || m->count == 0u || file_off >= m->total_bytes) return 0;
    uint32_t idx = m->cur_idx;
    if (idx < m->count) {
        const cdng_extent_t *e = &m->ext[idx];
        if (file_off >= e->file_off && file_off < e->file_off + e->len) {
            uint64_t d = file_off - e->file_off;
            *out_disk_off = e->disk_off + d;
            *out_rem      = e->len - d;
            return 1;
        }
        if (idx + 1u < m->count) {
            const cdng_extent_t *n = &m->ext[idx + 1u];
            if (file_off >= n->file_off && file_off < n->file_off + n->len) {
                m->cur_idx = idx + 1u;
                uint64_t d = file_off - n->file_off;
                *out_disk_off = n->disk_off + d;
                *out_rem      = n->len - d;
                return 1;
            }
        }
    }
    uint32_t lo = 0u, hi = m->count;
    while (lo < hi) {
        uint32_t mid = lo + ((hi - lo) >> 1);
        const cdng_extent_t *e = &m->ext[mid];
        if (file_off < e->file_off) {
            hi = mid;
        } else if (file_off >= e->file_off + e->len) {
            lo = mid + 1u;
        } else {
            m->cur_idx = mid;
            uint64_t d = file_off - e->file_off;
            *out_disk_off = e->disk_off + d;
            *out_rem      = e->len - d;
            return 1;
        }
    }
    return 0;
}

__attribute__((noinline))
static int cdng_rb_pwrite_direct_range(cdng_route_b_ctx_t *rb, uint64_t file_off,
                                       const uint8_t *buf, size_t len) {
    if (!rb || rb->sda_fd <= 0 || !buf || (len & 4095u) != 0u ||
        (file_off & 4095ULL) != 0ULL || (((uintptr_t)buf) & 4095u) != 0u)
        return 0;
    size_t done = 0u;
    while (done < len) {
        if (cdng_rb_hw_disconnected(rb)) {
            rb->hw_disconn = 1u;
            return 0;
        }
        uint64_t disk_off = 0ULL, ext_rem = 0ULL;
        if (!cdng_rb_ext_lookup(&rb->map, file_off + (uint64_t)done, &disk_off, &ext_rem))
            return 0;
        size_t chunk = len - done;
        if ((uint64_t)chunk > ext_rem) chunk = (size_t)ext_rem;
        if (chunk > CDNG_RB_AIO_CHUNK) chunk = CDNG_RB_AIO_CHUNK;
        if ((disk_off & 4095ULL) != 0ULL || (chunk & 4095u) != 0u ||
            disk_off < rb->map.heap_start_bytes ||
            disk_off + (uint64_t)chunk > rb->map.heap_end_bytes)
            return 0;
        size_t sent = 0u;
        while (sent < chunk) {
            long w = cdng_sys4(CDNG_NR_PWRITE64, (long)(rb->sda_fd - 1),
                               (long)(buf + done + sent), (long)(chunk - sent),
                               (long)(disk_off + (uint64_t)sent));
            if (w == CDNG_EINTR) {
                if (cdng_rb_hw_disconnected(rb)) { rb->hw_disconn = 1u; return 0; }
                continue;
            }
            if (w <= 0) return 0;
            sent += (size_t)w;
        }
        done += chunk;
    }
    return 1;
}

static void cdng_rb_release_fifo(cdng_route_b_ctx_t *rb, uint32_t submit_tail) {
    uint32_t tail = __atomic_load_n(&cdng_wring_tail, __ATOMIC_RELAXED);
    while (tail < submit_tail) {
        uint32_t ts = tail % cdng_wring_slots;
        if (!rb->slot_submitted_all[ts] || rb->slot_inflight_cnt[ts] != 0u)
            break;
        rb->slot_submitted_all[ts] = 0u;
        uint64_t t_done = cdng_monotonic_us();
        uint64_t t_base = (rb->prev_done_us > rb->slot_submit_us[ts]) ? rb->prev_done_us : rb->slot_submit_us[ts];
        if (t_done >= t_base && t_base != 0ULL) {
            cdng_write_us_sum += (t_done - t_base);
            cdng_write_us_cnt++;
        }
        rb->prev_done_us = t_done;
        tail++;
        __atomic_store_n(&cdng_wring_tail, tail, __ATOMIC_RELEASE);
        __atomic_store_n(&cdng_wring_consec_err, 0u, __ATOMIC_RELEASE);
        (void)__atomic_add_fetch(&cdng_frames_written, 1u, __ATOMIC_ACQ_REL);
    }
}

/* Reap completed Linux AIO events with mandatory 50 ms bounded timeout (NEVER timeout=NULL!) */
__attribute__((noinline))
static int cdng_rb_reap_and_release(cdng_route_b_ctx_t *rb, long min_nr, uint32_t submit_tail) {
    if (!rb || !rb->aio_ready || rb->aio_inflight == 0u) {
        cdng_rb_release_fifo(rb, submit_tail);
        return 0;
    }
    if (min_nr > (long)rb->aio_inflight) min_nr = (long)rb->aio_inflight;
    cdng_io_event_t evs[CDNG_RB_AIO_QD];
    cdng_timespec_t ts;
    ts.tv_sec  = 0;
    ts.tv_nsec = CDNG_RB_REAP_TMO_NS;

    long nr = cdng_sys5(CDNG_NR_IO_GETEVENTS, (long)rb->aio_ctx, min_nr,
                        (long)CDNG_RB_AIO_QD, (long)evs, (long)&ts);
    if (cdng_rb_hw_disconnected(rb)) {
        rb->hw_disconn = 1u;
        rb->io_failed  = 1u;
        __atomic_store_n(&cdng_last_errno, CDNG_ENODEV, __ATOMIC_RELEASE);
    }
    if (nr < 0) {
        if (nr == CDNG_EINTR) return 0;
        rb->io_failed = 1u;
        __atomic_store_n(&cdng_last_errno, (int32_t)nr, __ATOMIC_RELEASE);
        return -1;
    }
    for (long i = 0; i < nr; i++) {
        uint32_t ridx = (uint32_t)evs[i].data;
        if (ridx >= CDNG_RB_AIO_QD || rb->reqs[ridx].in_use != 2u) continue;
        cdng_rb_req_t *rq = &rb->reqs[ridx];
        if (evs[i].res != (int64_t)rq->expected_bytes) {
            rb->io_failed = 1u;
            int32_t e = (evs[i].res < 0) ? (int32_t)evs[i].res : CDNG_EIO;
            __atomic_store_n(&cdng_last_errno, e, __ATOMIC_RELEASE);
            __atomic_add_fetch(&cdng_io_errors, 1u, __ATOMIC_RELAXED);
        }
        if (rq->seam_idx < CDNG_RB_SEAM_SLOTS) {
            rb->seam_mask &= ~(1u << rq->seam_idx);
        }
        if (rq->sidx < CDNG_WRING_MAX_SLOTS && rb->slot_inflight_cnt[rq->sidx] > 0u) {
            rb->slot_inflight_cnt[rq->sidx]--;
        }
        rq->in_use = 0u;
        if (rb->aio_inflight > 0u) rb->aio_inflight--;
    }
    cdng_rb_release_fifo(rb, submit_tail);
    return (int)nr;
}

static int cdng_rb_alloc_req(cdng_route_b_ctx_t *rb, uint32_t submit_tail, uint32_t *out_idx) {
    for (;;) {
        for (uint32_t i = 0u; i < CDNG_RB_AIO_QD; i++) {
            if (rb->reqs[i].in_use == 0u) { *out_idx = i; return 1; }
        }
        if (rb->io_failed || cdng_rb_hw_disconnected(rb)) {
            if (cdng_rb_hw_disconnected(rb)) rb->hw_disconn = 1u;
            rb->io_failed = 1u;
            return 0;
        }
        if (cdng_rb_reap_and_release(rb, 1L, submit_tail) < 0) return 0;
    }
}

static int cdng_rb_alloc_seam(cdng_route_b_ctx_t *rb, uint32_t submit_tail, uint32_t *out_seam) {
    for (;;) {
        uint32_t avail = ~rb->seam_mask;
        if (avail != 0u) {
            for (uint32_t i = 0u; i < CDNG_RB_SEAM_SLOTS; i++) {
                if ((avail & (1u << i)) != 0u) {
                    rb->seam_mask |= (1u << i);
                    *out_seam = i;
                    return 1;
                }
            }
        }
        if (rb->io_failed || cdng_rb_hw_disconnected(rb)) {
            if (cdng_rb_hw_disconnected(rb)) rb->hw_disconn = 1u;
            rb->io_failed = 1u;
            return 0;
        }
        if (cdng_rb_reap_and_release(rb, 1L, submit_tail) < 0) return 0;
    }
}

static long cdng_rb_submit_one_retry(cdng_route_b_ctx_t *rb, cdng_iocb_t *cb, uint32_t submit_tail) {
    for (;;) {
        if (cdng_rb_hw_disconnected(rb)) {
            rb->hw_disconn = 1u;
            return CDNG_ENODEV;
        }
        cdng_iocb_t *one = cb;
        long r = cdng_sys3(CDNG_NR_IO_SUBMIT, (long)rb->aio_ctx, 1L, (long)&one);
        if (r == CDNG_EINTR) continue;
        if (r == CDNG_EAGAIN) {
            if (cdng_rb_reap_and_release(rb, 1L, submit_tail) < 0) return CDNG_EIO;
            continue;
        }
        return r;
    }
}

__attribute__((noinline))
static int cdng_rb_flush_staged(cdng_route_b_ctx_t *rb, uint32_t submit_tail) {
    if (!rb || rb->staged_cnt == 0u) return 0;
    cdng_iocb_t *ptrs[CDNG_RB_AIO_QD];
    uint32_t ridxs[CDNG_RB_AIO_QD];
    uint32_t n = 0u;
    for (uint32_t k = 0u; k < rb->staged_cnt && k < CDNG_RB_AIO_QD; k++) {
        uint32_t i = (uint32_t)rb->staged_order[k];
        if (i < CDNG_RB_AIO_QD && rb->reqs[i].in_use == 1u) {
            ptrs[n]  = &rb->reqs[i].iocb;
            ridxs[n] = i;
            n++;
        }
    }
    uint32_t pos = 0u;
    while (pos < n) {
        if (cdng_rb_hw_disconnected(rb)) {
            rb->hw_disconn = 1u;
            rb->io_failed  = 1u;
            __atomic_store_n(&cdng_last_errno, CDNG_ENODEV, __ATOMIC_RELEASE);
            break;
        }
        long rc = cdng_sys3(CDNG_NR_IO_SUBMIT, (long)rb->aio_ctx,
                            (long)(n - pos), (long)&ptrs[pos]);
        if (rc == CDNG_EINTR) continue;
        if (rc > 0) {
            for (long k = 0; k < rc; k++) {
                cdng_rb_req_t *rq = &rb->reqs[ridxs[pos + (uint32_t)k]];
                rq->in_use = 2u;
                rb->aio_inflight++;
                if (rb->aio_inflight > rb->diag_max_qd) rb->diag_max_qd = rb->aio_inflight;
                if (rq->is_pwritev) rb->diag_pwritev_cnt++;
                else                rb->diag_pwrite_cnt++;
            }
            pos += (uint32_t)rc;
            continue;
        }
        if (rc == CDNG_EINVAL && rb->reqs[ridxs[pos]].is_pwritev) {
            /* Automatic fallback when kernel lacks IOCB_CMD_PWRITEV -> split into 2 IOCB_CMD_PWRITE! */
            rb->no_pwritev = 1u;
            cdng_rb_req_t *rq = &rb->reqs[ridxs[pos]];
            uint64_t base0 = rq->iov[0].iov_base;
            uint64_t len0  = rq->iov[0].iov_len;
            uint64_t base1 = rq->iov[1].iov_base;
            uint64_t len1  = rq->iov[1].iov_len;
            uint64_t off0  = rq->disk_off;
            uint8_t  sidx  = rq->sidx;
            /* Convert rq in-place to 4 KiB seam PWRITE (keeps seam_idx, releases sidx ref!) */
            rq->is_pwritev            = 0u;
            rq->sidx                  = 0xFFu;
            rq->expected_bytes        = len0;
            rq->iocb.aio_lio_opcode   = CDNG_IOCB_CMD_PWRITE;
            rq->iocb.aio_buf          = base0;
            rq->iocb.aio_nbytes       = len0;
            rq->iocb.aio_offset       = (int64_t)off0;
            /* Submit the 4 KiB seam PWRITE now (with EINTR/EAGAIN/disconnect handling) */
            long r0 = cdng_rb_submit_one_retry(rb, &rq->iocb, submit_tail);
            if (r0 != 1L) {
                if (sidx < CDNG_WRING_MAX_SLOTS && rb->slot_inflight_cnt[sidx] > 0u)
                    rb->slot_inflight_cnt[sidx]--;
                rb->io_failed = 1u;
                __atomic_store_n(&cdng_last_errno, (r0 < 0) ? (int32_t)r0 : CDNG_EIO, __ATOMIC_RELEASE);
                break;
            }
            rq->in_use = 2u;
            rb->aio_inflight++;
            rb->diag_pwrite_cnt++;
            pos++;
            /* Now stage & submit part2 (keeping sidx ref!) */
            uint32_t r2i = 0u;
            if (!cdng_rb_alloc_req(rb, submit_tail, &r2i)) {
                if (sidx < CDNG_WRING_MAX_SLOTS && rb->slot_inflight_cnt[sidx] > 0u)
                    rb->slot_inflight_cnt[sidx]--;
                break;
            }
            cdng_rb_req_t *r2 = &rb->reqs[r2i];
            cdng_bzero(r2, sizeof(*r2));
            r2->in_use              = 1u;
            r2->sidx                = sidx;
            r2->seam_idx            = 0xFFu;
            r2->expected_bytes      = len1;
            r2->disk_off            = off0 + len0;
            r2->iocb.aio_data       = (uint64_t)r2i;
            r2->iocb.aio_lio_opcode = CDNG_IOCB_CMD_PWRITE;
            r2->iocb.aio_fildes     = (uint32_t)(rb->sda_fd - 1);
            r2->iocb.aio_buf        = base1;
            r2->iocb.aio_nbytes     = len1;
            r2->iocb.aio_offset     = (int64_t)(off0 + len0);
            long r1 = cdng_rb_submit_one_retry(rb, &r2->iocb, submit_tail);
            if (r1 != 1L) {
                r2->in_use = 0u;
                if (sidx < CDNG_WRING_MAX_SLOTS && rb->slot_inflight_cnt[sidx] > 0u)
                    rb->slot_inflight_cnt[sidx]--;
                rb->io_failed = 1u;
                __atomic_store_n(&cdng_last_errno, (r1 < 0) ? (int32_t)r1 : CDNG_EIO, __ATOMIC_RELEASE);
                break;
            }
            r2->in_use = 2u;
            rb->aio_inflight++;
            if (rb->aio_inflight > rb->diag_max_qd) rb->diag_max_qd = rb->aio_inflight;
            rb->diag_pwrite_cnt++;
            continue;
        }
        if (rc == CDNG_EAGAIN) {
            if (cdng_rb_reap_and_release(rb, 1L, submit_tail) < 0) break;
            continue;
        }
        rb->io_failed = 1u;
        __atomic_store_n(&cdng_last_errno, (rc < 0) ? (int32_t)rc : CDNG_EIO, __ATOMIC_RELEASE);
        break;
    }

    /* Clean up any unsubmitted staged requests on error */
    if (pos < n) {
        for (uint32_t k = pos; k < n; k++) {
            cdng_rb_req_t *rq = &rb->reqs[ridxs[k]];
            if (rq->in_use == 1u) {
                if (rq->seam_idx < CDNG_RB_SEAM_SLOTS) rb->seam_mask &= ~(1u << rq->seam_idx);
                if (rq->sidx < CDNG_WRING_MAX_SLOTS && rb->slot_inflight_cnt[rq->sidx] > 0u)
                    rb->slot_inflight_cnt[rq->sidx]--;
                rq->in_use = 0u;
            }
        }
    }
    rb->staged_cnt = 0u;
    return rb->io_failed ? -1 : 0;
}

/* Unified AIO request stager: when buf1 == NULL emits IOCB_CMD_PWRITE(buf0, len0);
 * when buf1 != NULL emits 2-iovec IOCB_CMD_PWRITEV({buf0, len0}, {buf1, len1})! */
__attribute__((noinline))
static int cdng_rb_stage_io(cdng_route_b_ctx_t *rb, uint64_t disk_off,
                            const uint8_t *buf0, size_t len0,
                            const uint8_t *buf1, size_t len1,
                            uint8_t sidx, uint8_t seam_idx, uint32_t submit_tail) {
    size_t tot = len0 + (buf1 ? len1 : 0u);
    if ((disk_off & 4095ULL) != 0ULL || (len0 & 4095u) != 0u || (((uintptr_t)buf0) & 4095u) != 0u ||
        (buf1 && ((len1 & 4095u) != 0u || (((uintptr_t)buf1) & 4095u) != 0u)) ||
        disk_off < rb->map.heap_start_bytes || disk_off + (uint64_t)tot > rb->map.heap_end_bytes) {
        rb->io_failed = 1u;
        return 0;
    }
    if (rb->aio_inflight + rb->staged_cnt >= CDNG_RB_AIO_QD) {
        if (cdng_rb_flush_staged(rb, submit_tail) != 0) return 0;
    }
    uint32_t ridx = 0u;
    if (!cdng_rb_alloc_req(rb, submit_tail, &ridx)) return 0;
    cdng_rb_req_t *rq = &rb->reqs[ridx];
    cdng_bzero(rq, sizeof(*rq));
    rq->in_use          = 1u;
    rq->sidx            = sidx;
    rq->seam_idx        = seam_idx;
    rq->expected_bytes  = (uint64_t)tot;
    rq->disk_off        = disk_off;
    rq->iocb.aio_data   = (uint64_t)ridx;
    rq->iocb.aio_fildes = (uint32_t)(rb->sda_fd - 1);
    rq->iocb.aio_offset = (int64_t)disk_off;
    if (buf1) {
        rq->is_pwritev          = 1u;
        rq->iov[0].iov_base     = (uint64_t)(uintptr_t)buf0;
        rq->iov[0].iov_len      = (uint64_t)len0;
        rq->iov[1].iov_base     = (uint64_t)(uintptr_t)buf1;
        rq->iov[1].iov_len      = (uint64_t)len1;
        rq->iocb.aio_lio_opcode = CDNG_IOCB_CMD_PWRITEV;
        rq->iocb.aio_buf        = (uint64_t)(uintptr_t)&rq->iov[0];
        rq->iocb.aio_nbytes     = 2ULL;
    } else {
        rq->iocb.aio_lio_opcode = CDNG_IOCB_CMD_PWRITE;
        rq->iocb.aio_buf        = (uint64_t)(uintptr_t)buf0;
        rq->iocb.aio_nbytes     = (uint64_t)len0;
    }
    if (sidx < CDNG_WRING_MAX_SLOTS) rb->slot_inflight_cnt[sidx]++;
    if (rb->staged_cnt < CDNG_RB_AIO_QD) {
        rb->staged_order[rb->staged_cnt++] = (uint8_t)ridx;
    }
    if (rb->staged_cnt >= CDNG_RB_AIO_SUBWAVE ||
        rb->aio_inflight + rb->staged_cnt >= CDNG_RB_AIO_QD) {
        return (cdng_rb_flush_staged(rb, submit_tail) == 0) ? 1 : 0;
    }
    return 1;
}

static void cdng_rb_drain_all_aio(cdng_route_b_ctx_t *rb, uint32_t submit_tail) {
    if (!rb || !rb->aio_ready) return;
    if (rb->staged_cnt > 0u && !rb->io_failed && !cdng_rb_hw_disconnected(rb)) {
        (void)cdng_rb_flush_staged(rb, submit_tail);
    }
    uint64_t t0 = cdng_monotonic_ms();
    uint32_t guard = 0u;
    while (rb->aio_inflight > 0u && guard < 60u) {
        guard++;
        if (cdng_rb_reap_and_release(rb, 1L, submit_tail) < 0) break;
        if (rb->hw_disconn || cdng_rb_hw_disconnected(rb)) {
            rb->hw_disconn = 1u;
            uint64_t now = cdng_monotonic_ms();
            if (now >= t0 && (now - t0) >= CDNG_RB_UNPLUG_REAP_MAX_MS) break;
            if (guard >= 30u) break; /* <= 1500 ms wall-clock budget (30 x 50 ms) */
        }
    }
}

/* Mid-clip cluster-aligned extension (+4 GiB, or +8 GiB once >= 8 GiB), handling NoFatChain 1->0!
 * Returns: 1 = extended OK, -2 = hit 512-extent cap (roll cleanly!), 0 = ENOSPC / fail. */
__attribute__((noinline))
static int cdng_rb_extend(cdng_route_b_ctx_t *rb, cdng_sraw_writer_t *sw,
                          uint64_t min_need, uint32_t submit_tail) {
    cdng_rb_drain_all_aio(rb, submit_tail);
    if (rb->io_failed || rb->hw_disconn || cdng_rb_hw_disconnected(rb) || !sw->h) return 0;

    cdng_extent_map_t *m = &rb->map;
    uint64_t bpc = m->bpc;
    uint64_t ovr = cdng_rb_prealloc_override;
    uint64_t reserve = (ovr != 0ULL) ? (4ULL * 1024ULL * 1024ULL) : CDNG_RB_FREE_RESERVE_BYTES;
    uint64_t free_b  = cdng_rb_query_free_bytes(rb);
    if (free_b <= reserve) return 0;

    uint64_t avail = ((free_b - reserve) / bpc) * bpc;
    uint64_t need_align = ((min_need + bpc - 1ULL) / bpc) * bpc;
    if (avail < need_align) return 0;

    uint64_t step = (ovr != 0ULL)
                        ? (((ovr + bpc - 1ULL) / bpc) * bpc)
                        : ((m->total_bytes >= CDNG_RB_PREALLOC_STEP_8G)
                               ? CDNG_RB_PREALLOC_STEP_8G : CDNG_RB_PREALLOC_STEP_4G);
    if (step < need_align) step = need_align;
    if (step > avail)      step = avail;
    uint64_t roll_lim = cdng_sraw_active_roll_limit();
    if (m->total_bytes + step > roll_lim) {
        uint64_t room = ((roll_lim > m->total_bytes) ? ((roll_lim - m->total_bytes) / bpc) * bpc : 0ULL);
        if (room < need_align) return -2;
        step = room;
    }

    uint64_t new_total = m->total_bytes + step;
    if (rb->ftrunc_fn(sw->h, new_total) != 0) return 0;
    if (rb->flush_vol_fn(rb->drv_letter) != 0) return 0;

    /* Re-read 0xC0 Stream Extension at map->dir_ent_disk_off (detects NoFatChain 1 -> 0 transition!) */
    const uint8_t *c0 = 0;
    if (!cdng_rb_pread_aligned(rb, m->dir_ent_disk_off, 32u, rb->fat_win, CDNG_RB_FAT_WIN_BYTES, &c0))
        return 0;
    rb->fat_win_valid = 0u;
    if (c0[0] != 0xC0u || cdng_rd64(c0 + 8u) != new_total || cdng_rd64(c0 + 24u) != new_total)
        return 0;

    uint8_t new_nfc = (c0[1] & 2u) ? 1u : 0u;
    uint32_t add_clus = (uint32_t)(step / bpc);
    rb->bm_win_valid = 0u;
    uint32_t next_start = 0u;
    if (new_nfc != 0u) {
        m->no_fat_chain = 1u;
        next_start = m->last_cluster + 1u;
    } else {
        /* Handles BOTH NoFatChain 1->0 transition AND already-0 fragmented extension! */
        m->no_fat_chain = 0u;
        if (!cdng_rb_fat_read_u32(rb, m->fat_start_bytes, m->last_cluster, &next_start))
            return 0;
        if (next_start < 2u || next_start >= m->cluster_count + 2u)
            return 0;
    }
    int wrc = cdng_rb_walk_clusters(rb, next_start, add_clus, 1);
    if (wrc == 1) rb->diag_extends++;
    return wrc;
}

__attribute__((noinline))
static int cdng_rb_part_open(cdng_route_b_ctx_t *rb, cdng_sraw_writer_t *sw,
                             uint8_t slot, uint32_t start_frame) {
    char spath[64];
    if (!cdng_format_sraw_path(spath, slot, cdng_clip_idx, sw->part_idx))
        return 0;
    if (!cdng_rb_open_dev(rb))
        return 0;
    if (rb->cand_count == 0u && !cdng_rb_discover_partitions(rb)) {
        cdng_rb_close_dev(rb);
        return 0;
    }

    void *h = 0;
    int trunc_zero = 0;
    if (fsys_open_plt(spath, &h, CDNG_FSYS_O_WRONLY | CDNG_FSYS_O_CREAT | CDNG_FSYS_O_TRUNC) != 0 || !h)
        goto fail;

    uint64_t bpc_ref = rb->cands[0].bpc;
    for (uint32_t i = 1u; i < rb->cand_count; i++) {
        if (rb->cands[i].bpc > bpc_ref) bpc_ref = rb->cands[i].bpc;
    }
    uint64_t ovr     = cdng_rb_prealloc_override;
    uint64_t reserve = (ovr != 0ULL) ? (4ULL * 1024ULL * 1024ULL) : CDNG_RB_FREE_RESERVE_BYTES;
    uint64_t min_pre = (ovr != 0ULL) ? bpc_ref : CDNG_RB_MIN_PREALLOC_BYTES;
    uint64_t cap_pre = (ovr != 0ULL) ? ovr : CDNG_RB_PREALLOC_STEP_4G;
    uint64_t free_b  = cdng_rb_query_free_bytes(rb);
    if (free_b <= reserve) goto fail;
    uint64_t prealloc = ((free_b - reserve) / bpc_ref) * bpc_ref;
    if (prealloc > cap_pre) prealloc = (cap_pre / bpc_ref) * bpc_ref;
    if (prealloc < min_pre || prealloc == 0ULL) goto fail;

    if (rb->ftrunc_fn(h, prealloc) != 0) goto fail;
    trunc_zero = 1;
    if (rb->flush_vol_fn(rb->drv_letter) != 0) goto fail;
    if (!cdng_rb_map_file(rb, cdng_clip_idx, sw->part_idx, prealloc)) goto fail;

    rb->aio_ctx = 0ULL;
    if (cdng_sys2(CDNG_NR_IO_SETUP, 32L, (long)&rb->aio_ctx) != 0) goto fail;
    rb->aio_ready = 1u;

    /* Write initial 4096 B A7M4SRAW header directly to extents[0].disk_off via O_DIRECT
     * (NEVER call Fsys_Write on h -> 0 PFCACHE data aliasing!) */
    cdng_sraw_build_file_header(cdng_sraw_hdr_va, 0ULL, 0ULL, start_frame, slot);
    if (!cdng_rb_pwrite_direct_range(rb, 0ULL, cdng_sraw_hdr_va, CDNG_SRAW_HDR_BYTES)) goto fail;

    sw->h                = h;
    sw->file_pos         = (uint64_t)CDNG_SRAW_HDR_BYTES;
    sw->stage_used       = 0u;
    sw->stage_cur        = 0u;
    sw->part_frames      = 0u;
    sw->part_start_frame = start_frame;
    sw->opened           = 1u;
    sw->io_failed        = 0u;
    rb->seam_mask        = 1u; /* seam[0] active */
    rb->cur_seam         = 0u;
    rb->seam_used        = 0u;
    rb->aio_inflight     = 0u;
    rb->staged_cnt       = 0u;
    rb->io_failed        = 0u;
    rb->enospc_stop      = 0u;
    __atomic_store_n(&cdng_sraw_part_idx, sw->part_idx, __ATOMIC_RELEASE);
    return 1;

fail:
    cdng_rb_close_dev(rb);
    if (h) {
        if (trunc_zero) {
            (void)rb->ftrunc_fn(h, 0ULL);
            (void)rb->flush_vol_fn(rb->drv_letter);
        }
        (void)fsys_close_plt(h);
    }
    return 0;
}

__attribute__((noinline))
static void cdng_rb_part_finish(cdng_route_b_ctx_t *rb, cdng_sraw_writer_t *sw,
                                uint8_t slot, int include_tail_gyro, uint32_t submit_tail) {
    if (!rb || !sw || !sw->opened || !sw->h) return;

    cdng_rb_drain_all_aio(rb, submit_tail);
    int disconn = (rb->hw_disconn || cdng_rb_hw_disconnected(rb)) ? 1 : 0;
    if (disconn) rb->hw_disconn = 1u;

    uint64_t exact_bytes = sw->file_pos;
    if (!disconn && (!rb->io_failed || rb->enospc_stop) && sw->part_frames > 0u &&
        rb->footer_va && cdng_sraw_idx_va && cdng_sraw_hdr_va) {
        uint64_t index_off = sw->file_pos;
        size_t ent_bytes   = (size_t)sw->part_frames * (size_t)CDNG_SRAW_INDX_ENT_BYTES;
        uint32_t tail_g    = 0u;
        if (include_tail_gyro && cdng_sraw_gyr_stage_va &&
            cdng_sraw_gyr_stage_bytes > 0u &&
            cdng_sraw_gyr_stage_bytes <= CDNG_SRAW_GYRO_HEADROOM) {
            tail_g = cdng_sraw_gyr_stage_bytes;
        }
        uint64_t crc = cdng_fnv1a64_update(0xCBF29CE484222325ULL, cdng_sraw_idx_va, ent_bytes);
        if (tail_g > 0u) {
            crc = cdng_fnv1a64_update(crc, cdng_sraw_gyr_stage_va, (size_t)tail_g);
        }

        /* Assemble contiguous 4 KiB-aligned [seam_rem + A7M4INDX + entries + tail_gyro + zero-pad]
         * inside rb->footer_va (idx_va sits 8 KiB ahead -> dst < src so forward copy is overlap-safe!) */
        uint32_t su = rb->seam_used;
        uint8_t *fp = rb->footer_va;
        if (su > 0u) {
            cdng_bcopy(fp, rb->seam_base + (size_t)rb->cur_seam * 4096u, (size_t)su);
        }
        uint8_t *ih = fp + su;
        ih[0] = 'A'; ih[1] = '7'; ih[2] = 'M'; ih[3] = '4';
        ih[4] = 'I'; ih[5] = 'N'; ih[6] = 'D'; ih[7] = 'X';
        cdng_wr32(ih + 8u,  1u);
        cdng_wr32(ih + 12u, sw->part_frames);
        cdng_wr32(ih + 16u, CDNG_SRAW_INDX_ENT_BYTES);
        cdng_wr32(ih + 20u, tail_g);
        cdng_wr64(ih + 24u, crc);

        cdng_fast_copy(ih + CDNG_SRAW_INDX_HDR_BYTES, cdng_sraw_idx_va, ent_bytes);
        size_t raw_foot = (size_t)su + (size_t)CDNG_SRAW_INDX_HDR_BYTES + ent_bytes;
        if (tail_g > 0u) {
            cdng_bcopy(fp + raw_foot, cdng_sraw_gyr_stage_va, (size_t)tail_g);
            raw_foot += (size_t)tail_g;
        }
        size_t aligned_foot = (raw_foot + 4095u) & ~(size_t)4095u;
        if (aligned_foot > raw_foot) {
            cdng_fast_bzero(fp + raw_foot, aligned_foot - raw_foot);
        }

        uint64_t foot_foff = sw->file_pos - (uint64_t)su;
        int space_ok = 1;
        if (foot_foff + (uint64_t)aligned_foot > rb->map.total_bytes) {
            space_ok = (cdng_rb_extend(rb, sw, (foot_foff + (uint64_t)aligned_foot) - rb->map.total_bytes, submit_tail) == 1) ? 1 : 0;
        }
        if (space_ok && cdng_rb_pwrite_direct_range(rb, foot_foff, fp, aligned_foot)) {
            exact_bytes = index_off + (uint64_t)CDNG_SRAW_INDX_HDR_BYTES + (uint64_t)ent_bytes + (uint64_t)tail_g;
            cdng_sraw_build_file_header(cdng_sraw_hdr_va, (uint64_t)sw->part_frames,
                                        index_off, sw->part_start_frame, slot);
            (void)cdng_rb_pwrite_direct_range(rb, 0ULL, cdng_sraw_hdr_va, CDNG_SRAW_HDR_BYTES);
        }
    }

    /* fsync(sda_fd) strictly when NOT disconnected and >= 1 frame was written! */
    if (!disconn && !cdng_rb_hw_disconnected(rb) && rb->sda_fd > 0) {
        if (sw->part_frames > 0u) {
            (void)cdng_sys3(CDNG_NR_FSYNC, (long)(rb->sda_fd - 1), 0L, 0L);
        }
    } else {
        disconn = 1;
    }

    /* Tear down AIO + close(sda_fd) + dec active_open_count BEFORE PrFILE2 truncate/flush/close! */
    cdng_rb_close_dev(rb);

    if (!disconn) {
        if (sw->part_frames == 0u) {
            /* v6.63 Fix A: Clean 0-frame orphan removal when pre-opened Part 0 stops with 0 frames! */
            char spath[64];
            (void)rb->ftrunc_fn(sw->h, 0ULL);
            (void)fsys_close_plt(sw->h);
            if (cdng_format_sraw_path(spath, slot, cdng_clip_idx, sw->part_idx)) {
                (void)fsys_remove_plt(spath);
            }
            (void)rb->flush_vol_fn(rb->drv_letter);
        } else {
            (void)rb->ftrunc_fn(sw->h, exact_bytes);
            (void)rb->flush_vol_fn(rb->drv_letter);
            (void)fsys_close_plt(sw->h);
            (void)rb->flush_vol_fn(rb->drv_letter);
        }
    } else {
        /* Hot-unplug: SKIP Fsys_FTruncate, Fsys_Remove, and Fsys_FlushVolume; release handle cleanly! */
        (void)fsys_close_plt(sw->h);
    }
    sw->h       = 0;
    sw->opened  = 0u;
    rb->seam_used = 0u;
    rb->seam_mask = 0u;
}

static void cdng_rb_memmove_slot(uint8_t *dst, const uint8_t *src, size_t n) {
    if (dst == src || n == 0u) return;
    if (dst < src) {
        cdng_fast_copy(dst, src, n);
    } else {
        for (size_t i = n; i > 0u; i--) dst[i - 1u] = src[i - 1u];
    }
}

/* Stage one wring frame onto Route B O_DIRECT AIO (cross-frame QD=12..16, zero-copy body!).
 * Returns: 0 = staged OK, 2 = Part-0 fail-closed fallback to PrFILE2, < 0 = fatal I/O / ENOSPC. */
__attribute__((noinline))
static int cdng_rb_enqueue_frame(cdng_route_b_ctx_t *rb, cdng_sraw_writer_t *sw,
                                 uint8_t slot, uint32_t cur_sub, uint32_t *io_submit_tail) {
    uint32_t sidx = cur_sub % cdng_wring_slots;
    const cdng_wring_meta_t *m = &cdng_wring_meta[sidx];
    uint8_t *slot_base = cdng_wring_base + CDNG_SCRATCH_BYTES + (size_t)sidx * cdng_wring_slot_stride;
    uint8_t *frame_ptr = slot_base + (size_t)m->sraw_page_off;
    size_t   frame_len = (size_t)m->total_bytes;

    uint64_t roll_lim = cdng_sraw_active_roll_limit();
    uint64_t proj_idx = (uint64_t)CDNG_SRAW_INDX_HDR_BYTES +
                        ((uint64_t)sw->part_frames + 1ULL) * (uint64_t)CDNG_SRAW_INDX_ENT_BYTES +
                        (uint64_t)CDNG_SRAW_GYRO_HEADROOM + 8192ULL;

    if (sw->opened && sw->part_frames > 0u &&
        (sw->part_frames >= CDNG_SRAW_MAX_IDX_ENTRIES ||
         sw->file_pos + (uint64_t)frame_len + proj_idx > roll_lim)) {
        cdng_rb_part_finish(rb, sw, slot, 0, *io_submit_tail);
        if (rb->io_failed || rb->hw_disconn) return CDNG_EIO;
        sw->part_idx++;
    }

    if (!sw->opened) {
        if (!cdng_rb_part_open(rb, sw, slot, m->sraw_seq)) {
            if (sw->part_idx == 0u && sw->part_frames == 0u) {
                /* Part-0 fail-closed fallback -> close sda_fd, clear cdng_route_b_armed (reverts
                 * roll limit from 64 GiB exFAT back to 3.8 GiB FAT32/PrFILE2!), enter Fsys_PGEnter! */
                cdng_rb_close_dev(rb);
                cdng_fsys_fast_enter((char)rb->drv_letter);
                cdng_diag_pg_used = (cdng_fsys_pg_drv != 0u) ? 1u : 0u;
                __atomic_store_n(&cdng_route_b_armed, 0u, __ATOMIC_RELEASE);
                __atomic_store_n(&cdng_route_b_active, 0u, __ATOMIC_RELEASE);
                return 2;
            }
            __atomic_store_n(&cdng_last_errno, CDNG_ENOSPC, __ATOMIC_RELEASE);
            return CDNG_ENOSPC;
        }
        cdng_diag_rb_used = 1u;
    }

    /* Check preallocated span; extend mid-clip if needed (handling NoFatChain 1->0 & 512-ext roll!) */
    uint64_t need_end = sw->file_pos + (uint64_t)frame_len + proj_idx;
    if (need_end > rb->map.total_bytes) {
        int erc = cdng_rb_extend(rb, sw, need_end - rb->map.total_bytes, *io_submit_tail);
        if (erc == -2) {
            /* Hit 512-extent ceiling: cleanly commit current part and roll to _01.SRAW! */
            cdng_rb_part_finish(rb, sw, slot, 0, *io_submit_tail);
            if (rb->io_failed || rb->hw_disconn) return CDNG_EIO;
            sw->part_idx++;
            if (!cdng_rb_part_open(rb, sw, slot, m->sraw_seq)) {
                __atomic_store_n(&cdng_last_errno, CDNG_ENOSPC, __ATOMIC_RELEASE);
                return CDNG_ENOSPC;
            }
        } else if (erc != 1) {
            rb->enospc_stop = 1u;
            __atomic_store_n(&cdng_last_errno, CDNG_ENOSPC, __ATOMIC_RELEASE);
            return CDNG_ENOSPC;
        }
    }

    /* Defensive phase-alignment guard: guarantee (frame_ptr & 4095) == (sw->file_pos & 4095) */
    uint32_t want_poff = (uint32_t)(sw->file_pos & 4095ULL);
    if ((uint32_t)m->sraw_page_off != want_poff &&
        (size_t)want_poff + frame_len <= cdng_wring_slot_stride) {
        uint8_t *new_ptr = slot_base + (size_t)want_poff;
        cdng_rb_memmove_slot(new_ptr, frame_ptr, frame_len);
        frame_ptr = new_ptr;
    }

    uint64_t foff = sw->file_pos;
    rb->slot_submit_us[sidx] = cdng_monotonic_us();

    const uint8_t *p = frame_ptr;
    size_t rem       = frame_len;
    uint64_t cur_f   = foff;
    int seam_only    = 0;

    if (rb->seam_used + rem < 4096u) {
        cdng_bcopy(rb->seam_base + (size_t)rb->cur_seam * 4096u + rb->seam_used, p, rem);
        rb->seam_used += (uint32_t)rem;
        seam_only = 1;
        goto commit_frame;
    }

    /* Complete leading seam page (if seam_used > 0) and coalesce into first 1 MiB PWRITEV! */
    if (rb->seam_used > 0u) {
        uint32_t lead = 4096u - rb->seam_used;
        uint8_t *sva  = rb->seam_base + (size_t)rb->cur_seam * 4096u;
        cdng_bcopy(sva + rb->seam_used, p, (size_t)lead);
        uint64_t seam_foff = cur_f - (uint64_t)rb->seam_used;
        p     += lead;
        rem   -= lead;
        cur_f += (uint64_t)lead;

        uint32_t old_seam = rb->cur_seam;
        uint32_t new_seam = 0u;
        if (!cdng_rb_alloc_seam(rb, *io_submit_tail, &new_seam)) return CDNG_EIO;
        rb->cur_seam  = new_seam;
        rb->seam_used = 0u;

        uint64_t disk_off = 0ULL, ext_rem = 0ULL;
        if (!cdng_rb_ext_lookup(&rb->map, seam_foff, &disk_off, &ext_rem)) {
            rb->seam_mask &= ~(1u << old_seam);
            return CDNG_EIO;
        }
        size_t mid_avail = rem & ~(size_t)4095u;
        if (!rb->no_pwritev && mid_avail >= 4096u && ext_rem >= 8192ULL &&
            (((uintptr_t)p) & 4095u) == 0u) {
            size_t part2 = mid_avail;
            if (part2 > CDNG_RB_AIO_CHUNK - 4096u) part2 = CDNG_RB_AIO_CHUNK - 4096u;
            if ((uint64_t)part2 > ext_rem - 4096ULL) part2 = (size_t)(ext_rem - 4096ULL);
            if (!cdng_rb_stage_io(rb, disk_off, sva, 4096u, p, part2,
                                  (uint8_t)sidx, (uint8_t)old_seam, *io_submit_tail)) {
                return CDNG_EIO;
            }
            p     += part2;
            rem   -= part2;
            cur_f += (uint64_t)part2;
        } else {
            if (!cdng_rb_stage_io(rb, disk_off, sva, 4096u, 0, 0u,
                                  0xFFu, (uint8_t)old_seam, *io_submit_tail)) {
                return CDNG_EIO;
            }
        }
    }

    /* Middle payload: 99.9% zero-copy 1 MiB IOCB_CMD_PWRITE directly from wring[sidx]! */
    while (rem >= 4096u) {
        uint64_t disk_off = 0ULL, ext_rem = 0ULL;
        if (!cdng_rb_ext_lookup(&rb->map, cur_f, &disk_off, &ext_rem)) return CDNG_EIO;
        size_t chunk = rem & ~(size_t)4095u;
        if (chunk > CDNG_RB_AIO_CHUNK) chunk = CDNG_RB_AIO_CHUNK;
        if ((uint64_t)chunk > ext_rem) chunk = (size_t)ext_rem;
        if (!cdng_rb_stage_io(rb, disk_off, p, chunk, 0, 0u, (uint8_t)sidx, 0xFFu, *io_submit_tail))
            return CDNG_EIO;
        p     += chunk;
        rem   -= chunk;
        cur_f += (uint64_t)chunk;
    }

    /* Tail seam (0..4095 B): copy into cur_seam, immediately detaching wring[sidx] from Frame k+1! */
    if (rem > 0u) {
        cdng_bcopy(rb->seam_base + (size_t)rb->cur_seam * 4096u, p, rem);
        rb->seam_used = (uint32_t)rem;
    }

commit_frame:
    /* v6.24 [H4]: Commit index entry, part_frames, and file_pos strictly AFTER all staging succeeds! */
    if (cdng_sraw_idx_va && sw->part_frames < CDNG_SRAW_MAX_IDX_ENTRIES) {
        uint8_t *ent = cdng_sraw_idx_va + (size_t)sw->part_frames * (size_t)CDNG_SRAW_INDX_ENT_BYTES;
        cdng_wr64(ent + 0u,  foff);
        cdng_wr32(ent + 8u,  m->sraw_payload_len);
        cdng_wr16(ent + 12u, m->sraw_gyro_bytes);
        ent[14u] = m->sraw_gyro_slots;
        ent[15u] = m->sraw_flags;
        sw->part_frames++;
    }
    sw->file_pos += (uint64_t)frame_len;
    rb->slot_submitted_all[sidx] = 1u;
    *io_submit_tail = cur_sub + 1u;
    if (seam_only) {
        cdng_rb_release_fifo(rb, *io_submit_tail);
    }
    return 0;
}

__attribute__((noinline))
static void cdng_rb_maybe_drain_sidecars(cdng_audio_writer_t *aw, const cdng_prfile_ctx_t *actx,
                                         cdng_gyro_writer_t *gw, const cdng_prfile_ctx_t *gctx,
                                         uint64_t *last_wav_us, uint32_t *last_wav_pkts,
                                         uint32_t *last_gcsv_samp) {
    /* v6.67: In USB-SSD 2 MiB RU-aligned mode (ru_align_2m == 1), invoke the O(1) drains
     * directly: WAV stages SPSC [0..2M) -> 4K-aligned slab [2M..4M) in RAM and writes ONLY
     * exact 2,097,152 B (~10.92 s); GCSV writes ONLY exact 2,097,152 B half-rings (~66 s)! */
    if (aw && aw->ru_align_2m) {
        cdng_audio_writer_drain(aw, actx, 0, 0);
    } else if (aw) {
        uint64_t now = cdng_monotonic_us();
        uint32_t ab = 0u, ap = 0u, ad = 0u, adc = 0u, ast = 0u;
        cdng_audio_get_telemetry(&ab, &ap, &ad, &adc, &ast);
        if ((now >= *last_wav_us && (now - *last_wav_us) >= CDNG_RB_WAV_DEFER_US) ||
            (ap - *last_wav_pkts) >= CDNG_RB_WAV_DEFER_PKTS) {
            cdng_audio_writer_drain(aw, actx, 0, 0);
            *last_wav_us   = now;
            *last_wav_pkts = ap;
        }
    }
    if (gw && gw->ru_align_2m) {
        cdng_gyro_writer_drain(gw, gctx, 0, 0);
    } else if (gw) {
        uint32_t gs = 0u, gb = 0u, gd = 0u;
        uint16_t go = 0u;
        cdng_gyro_get_telemetry(&gs, &gb, &gd, &go);
        if ((gs - *last_gcsv_samp) >= CDNG_RB_GCSV_DEFER_SAMPLES) {
            cdng_gyro_writer_drain(gw, gctx, 0, 0);
            *last_gcsv_samp = gs;
        }
    }
}

/* v6.63 Pinned-wring cross-file async DNG client (.text.upin_abi @ libInfraMediaCommon.so + 0x80200):
 * Crash-proof on unpatched stock .so (checks ELF magic + e_phoff==0x70000 + e_phnum>=8 + exact
 * movz/movk/ret words + live "UPIN" call before binding function pointers!). */
__attribute__((noinline))
static int cdng_dng_pin_resolve(cdng_upin_pin_ctl_fn *out_ctl,
                                cdng_upin_buf_fn *out_wait,
                                cdng_upin_buf_fn *out_poll) {
    uintptr_t sym = (uintptr_t)dlsym_plt(0, cdng_sym_rm_open);
    if (sym <= (uintptr_t)CDNG_UPIN_RM_OPEN_VA ||
        ((sym & 0xfffu) != (CDNG_UPIN_RM_OPEN_VA & 0xfffu))) {
        return 0;
    }
    uintptr_t base = sym - (uintptr_t)CDNG_UPIN_RM_OPEN_VA;
    if (*(const uint32_t *)(const void *)base != 0x464c457fu ||
        *(const uint64_t *)(const void *)(base + 32u) != CDNG_UPIN_E_PHOFF ||
        *(const uint16_t *)(const void *)(base + 56u) < CDNG_UPIN_E_PHNUM_MIN) {
        return 0;
    }
    const uint32_t *w = (const uint32_t *)(const void *)(base + (uintptr_t)CDNG_UPIN_ABI_VA);
    if ((w[0] & 0xfc000000u) != 0x14000000u ||
        (w[1] & 0xfc000000u) != 0x14000000u ||
        (w[2] & 0xfc000000u) != 0x14000000u ||
        w[3] != CDNG_UPIN_INSN_MOVZ ||
        w[4] != CDNG_UPIN_INSN_MOVK ||
        w[5] != CDNG_UPIN_INSN_RET) {
        return 0;
    }
    if (((cdng_upin_magic_fn)(const void *)(w + 3))() != CDNG_UPIN_MAGIC) {
        return 0;
    }
    *out_ctl  = (cdng_upin_pin_ctl_fn)(const void *)(w + 0);
    *out_wait = (cdng_upin_buf_fn)(const void *)(w + 1);
    *out_poll = (cdng_upin_buf_fn)(const void *)(w + 2);
    return 1;
}

__attribute__((noinline))
static void cdng_writer_drain_sidecars(cdng_audio_writer_t *aw, const cdng_prfile_ctx_t *actx,
                                       cdng_gyro_writer_t *gw, const cdng_prfile_ctx_t *gctx,
                                       uint64_t *last_wav_us, uint32_t *last_wav_pkts,
                                       uint32_t *last_gcsv_s) {
    uint32_t fw = __atomic_load_n(&cdng_frames_written, __ATOMIC_ACQUIRE);
    if (cdng_usb_ssd_session) {
        if (fw > 0u) {
            cdng_rb_maybe_drain_sidecars(aw, actx, gw, gctx, last_wav_us, last_wav_pkts, last_gcsv_s);
        }
    } else {
        cdng_audio_writer_drain(aw, actx, 0, 0);
        if (fw > 0u) {
            cdng_gyro_writer_drain(gw, gctx, 0, 0);
        }
    }
}

static void cdng_dng_pin_fail(int32_t rc, uint8_t slot) {
    int32_t err = (!cdng_slot_drive(slot) || cdng_usb_ssd_ejected_for_slot(slot))
                      ? CDNG_ENODEV : ((rc < 0) ? rc : CDNG_EIO);
    __atomic_store_n(&cdng_last_errno, err, __ATOMIC_RELEASE);
    __atomic_add_fetch(&cdng_io_errors, 1u, __ATOMIC_RELAXED);
    __atomic_store_n(&cdng_wring_fatal, 1u, __ATOMIC_RELEASE);
    __atomic_store_n(&cdng_wring_abort, 1u, __ATOMIC_RELEASE);
}

__attribute__((noinline))
static int cdng_dng_pin_release_fifo(cdng_upin_buf_fn poll_fn, uint32_t rm_idx,
                                     uint32_t submit_tail, uint8_t slot) {
    uint32_t tail = __atomic_load_n(&cdng_wring_tail, __ATOMIC_RELAXED);
    while (tail < submit_tail) {
        uint32_t sidx = tail % cdng_wring_slots;
        const uint8_t *slot_buf = cdng_wring_base + CDNG_SCRATCH_BYTES +
                                  (size_t)sidx * cdng_wring_slot_stride;
        int32_t prc = poll_fn(rm_idx, slot_buf, cdng_wring_slot_stride);
        if (prc == 1) break;
        if (prc < 0) {
            cdng_dng_pin_fail(prc, slot);
            return -1;
        }
        tail++;
        __atomic_store_n(&cdng_wring_tail, tail, __ATOMIC_RELEASE);
        __atomic_store_n(&cdng_wring_consec_err, 0u, __ATOMIC_RELEASE);
        (void)__atomic_add_fetch(&cdng_frames_written, 1u, __ATOMIC_ACQ_REL);
    }
    return 0;
}

static void *cdng_writer_thread(void *arg) {
    (void)arg;
    if (cdng_usb_ssd_session) {
        cdng_pin_off_cpu2();
    } else {
        cdng_pin_cpu0_2();
    }
    uint8_t slot = cdng_active_slot & 1u;
    int sraw_mode = (cdng_session_compress == CDNG_COMPRESS_RDC6) ? 1 : 0;

    cdng_prfile_ctx_t pctx;
    cdng_bzero(&pctx, sizeof(pctx));
    pctx.mkdir_fn    = cdng_plt_mkdir;
    pctx.open_fn     = cdng_plt_open;
    pctx.write_fn    = cdng_plt_write;
    pctx.seek_fn     = cdng_plt_seek;
    pctx.close_fn    = cdng_plt_close;
    pctx.active_slot = (int)slot;

    cdng_prfile_ctx_t actx;
    cdng_bcopy(&actx, &pctx, sizeof(actx));
    if (sraw_mode) {
        actx.write_fn = cdng_plt_write_wav_uid;
    }
    cdng_prfile_ctx_t gctx;
    cdng_bcopy(&gctx, &pctx, sizeof(gctx));
    gctx.open_fn = cdng_plt_open_gyro_83;

    /* v6.68: Arm native stock libInfraFsys.so O(1) tail-cursor create (mode 0x206) STRICTLY on
     * async monotonic F0000001..F9999999.DNG writes inside a freshly created empty clip dir!
     * actx (.WAV), gctx (.gcsv), .SRAW, and sync CAPTURE_ONE stay strictly 0x0E! */
    pctx.fast_creat = (!sraw_mode && __atomic_load_n(&cdng_clip_dir_is_fresh, __ATOMIC_ACQUIRE) != 0u) ? 1u : 0u;

    char wav_path[64];
    char gcsv_path[64];
    char clip_name[12];
    cdng_bzero(wav_path, sizeof(wav_path));
    cdng_bzero(gcsv_path, sizeof(gcsv_path));
    cdng_format_clip_name(clip_name, cdng_clip_idx);
    if (sraw_mode) {
        (void)cdng_format_sraw_sidecar_path(wav_path, slot, cdng_clip_idx, ".WAV");
        (void)cdng_format_sraw_sidecar_path(gcsv_path, slot, cdng_clip_idx, ".gcsv");
    } else {
        (void)cdng_format_sidecar_path(wav_path, slot, cdng_clip_idx, ".WAV");
        (void)cdng_format_sidecar_path(gcsv_path, slot, cdng_clip_idx, ".gcsv");
    }
    {
        cdng_exif_meta_t wmeta;
        if (cdng_meta_read_seqlock(&wmeta) && wmeta.rtc_valid) {
            char bwf_date[11];
            char bwf_time[9];
            cdng_format_bwf_datetime(&wmeta, cdng_monotonic_us(), bwf_date, bwf_time);
            cdng_audio_set_orig_datetime(bwf_date, bwf_time);
        }
    }
    cdng_audio_writer_t aw;
    cdng_audio_writer_init(&aw, wav_path,
                           (sraw_mode && cdng_sraw_clip_uid_hex[0] != '\0')
                               ? cdng_sraw_clip_uid_hex : clip_name);
    cdng_audio_writer_set_ru_mode(&aw, cdng_usb_ssd_session ? 1u : 0u);
    cdng_gyro_writer_t gw;
    cdng_gyro_writer_init(&gw, gcsv_path, (uint32_t)cdng_session_res_id);
    cdng_gyro_writer_set_ru_mode(&gw, cdng_usb_ssd_session ? 1u : 0u);

    cdng_sraw_writer_t sw;
    cdng_bzero(&sw, sizeof(sw));

    int rb_active = (sraw_mode && cdng_route_b_armed != 0u && cdng_rb_ctx != 0) ? 1 : 0;
    uint32_t rb_submit_tail = 0u;
    if (rb_active) {
        __atomic_store_n(&cdng_route_b_active, 1u, __ATOMIC_RELEASE);
        cdng_route_b_ctx_t *rb = cdng_rb_ctx;
        if (rb->preopen_sw.opened) {
            /* v6.63 Fix A: Take ownership of Part 0 pre-opened before CP arm! */
            cdng_bcopy(&sw, &rb->preopen_sw, sizeof(sw));
            rb->preopen_sw.opened = 0u;
            rb->preopen_sw.h      = 0;
            cdng_diag_rb_used     = 1u;
        }
        uint64_t last_wav_us   = cdng_monotonic_us();
        uint32_t last_wav_pkts = 0u;
        uint32_t last_gcsv_s   = 0u;

        for (;;) {
            if (__atomic_load_n(&cdng_wring_abort, __ATOMIC_ACQUIRE) || rb->io_failed ||
                rb->enospc_stop || cdng_rb_hw_disconnected(rb)) {
                if (cdng_rb_hw_disconnected(rb)) {
                    rb->hw_disconn = 1u;
                    rb->io_failed  = 1u;
                    __atomic_store_n(&cdng_last_errno, CDNG_ENODEV, __ATOMIC_RELEASE);
                }
                break;
            }
            uint32_t head = __atomic_load_n(&cdng_wring_head, __ATOMIC_ACQUIRE);
            while (rb_submit_tail < head && !rb->io_failed && !rb->enospc_stop && !cdng_rb_hw_disconnected(rb)) {
                int frc = cdng_rb_enqueue_frame(rb, &sw, slot, rb_submit_tail, &rb_submit_tail);
                if (frc == 2) {
                    rb_active = 0; /* Seamless Part-0 fallback to PrFILE2 loop below! */
                    break;
                }
                if (frc < 0) {
                    if (!rb->enospc_stop) rb->io_failed = 1u;
                    __atomic_store_n(&cdng_wring_fatal, 1u, __ATOMIC_RELEASE);
                    __atomic_store_n(&cdng_wring_abort, 1u, __ATOMIC_RELEASE);
                    break;
                }
                (void)cdng_rb_reap_and_release(rb, 0L, rb_submit_tail);
                head = __atomic_load_n(&cdng_wring_head, __ATOMIC_ACQUIRE);
            }
            if (!rb_active || rb->io_failed || rb->enospc_stop) break;

            if (rb->staged_cnt > 0u) {
                if (cdng_rb_flush_staged(rb, rb_submit_tail) != 0) {
                    __atomic_store_n(&cdng_wring_fatal, 1u, __ATOMIC_RELEASE);
                    __atomic_store_n(&cdng_wring_abort, 1u, __ATOMIC_RELEASE);
                    break;
                }
            }
            if (__atomic_load_n(&cdng_frames_written, __ATOMIC_ACQUIRE) > 0u) {
                cdng_rb_maybe_drain_sidecars(&aw, &actx, &gw, &gctx,
                                             &last_wav_us, &last_wav_pkts, &last_gcsv_s);
            }

            head = __atomic_load_n(&cdng_wring_head, __ATOMIC_ACQUIRE);
            if (rb_submit_tail < head) continue;

            if (rb->aio_inflight > 0u) {
                if (cdng_rb_reap_and_release(rb, 1L, rb_submit_tail) < 0) {
                    __atomic_store_n(&cdng_wring_fatal, 1u, __ATOMIC_RELEASE);
                    __atomic_store_n(&cdng_wring_abort, 1u, __ATOMIC_RELEASE);
                    break;
                }
                continue;
            }
            if (__atomic_load_n(&cdng_wring_eos, __ATOMIC_ACQUIRE) ||
                __atomic_load_n(&cdng_wring_abort, __ATOMIC_ACQUIRE)) {
                break;
            }
            cdng_futex_wait_timed(&cdng_wring_head, head, CDNG_WRITER_FUTEX_TMO_NS);
        }
        if (rb_active && (rb->io_failed || rb->hw_disconn || rb->enospc_stop)) {
            __atomic_store_n(&cdng_wring_fatal, 1u, __ATOMIC_RELEASE);
            __atomic_store_n(&cdng_wring_abort, 1u, __ATOMIC_RELEASE);
            if (rb->io_failed && !rb->enospc_stop) {
                __atomic_add_fetch(&cdng_io_errors, 1u, __ATOMIC_RELAXED);
            }
        }
    }

    if (!rb_active) {
        int                  dng_pin_on = 0;
        uint32_t             dng_pin_rm = (slot == 0u) ? 2u : 1u; /* Slot1=/nondev/rm3->2, Slot2=/nondev/rm2->1 */
        cdng_upin_pin_ctl_fn upin_ctl   = 0;
        cdng_upin_buf_fn     upin_wait  = 0;
        cdng_upin_buf_fn     upin_poll  = 0;
        if (!sraw_mode && cdng_usb_ssd_session && cdng_diag_pg_used != 0u &&
            cdng_wring_base != 0 && cdng_wring_len > (size_t)CDNG_SCRATCH_BYTES) {
            if (cdng_dng_pin_resolve(&upin_ctl, &upin_wait, &upin_poll) &&
                upin_ctl(dng_pin_rm, cdng_wring_base + CDNG_SCRATCH_BYTES,
                         cdng_wring_len - (size_t)CDNG_SCRATCH_BYTES) == 0) {
                dng_pin_on             = 1;
                cdng_diag_dng_pin_used = 1u;
            }
        }

        uint64_t last_wav_us     = cdng_monotonic_us();
        uint32_t last_wav_pkts   = 0u;
        uint32_t last_gcsv_s     = 0u;
        uint32_t dng_submit_tail = 0u;
        for (;;) {
            if (__atomic_load_n(&cdng_wring_abort, __ATOMIC_ACQUIRE)) {
                if (!dng_pin_on) {
                    uint32_t h_ab = __atomic_load_n(&cdng_wring_head, __ATOMIC_ACQUIRE);
                    __atomic_store_n(&cdng_wring_tail, h_ab, __ATOMIC_RELEASE);
                }
                break;
            }
            uint32_t head    = __atomic_load_n(&cdng_wring_head, __ATOMIC_ACQUIRE);
            uint32_t cur_sub = dng_pin_on
                                   ? dng_submit_tail
                                   : __atomic_load_n(&cdng_wring_tail, __ATOMIC_RELAXED);
            if (cur_sub == head) {
                if (dng_pin_on) {
                    if (cdng_dng_pin_release_fifo(upin_poll, dng_pin_rm, dng_submit_tail, slot) < 0) {
                        break;
                    }
                    if (__atomic_load_n(&cdng_wring_eos, __ATOMIC_ACQUIRE) ||
                        __atomic_load_n(&cdng_wring_abort, __ATOMIC_ACQUIRE)) {
                        break;
                    }
                    uint32_t tail_now  = __atomic_load_n(&cdng_wring_tail, __ATOMIC_RELAXED);
                    uint32_t tight_lim = (cdng_wring_slots > 2u) ? (cdng_wring_slots - 2u) : 1u;
                    if (tail_now < dng_submit_tail && (dng_submit_tail - tail_now) >= tight_lim) {
                        uint32_t osidx = tail_now % cdng_wring_slots;
                        const uint8_t *obuf = cdng_wring_base + CDNG_SCRATCH_BYTES +
                                              (size_t)osidx * cdng_wring_slot_stride;
                        int32_t wrc_p = upin_wait(dng_pin_rm, obuf, cdng_wring_slot_stride);
                        if (wrc_p < 0) {
                            cdng_dng_pin_fail(wrc_p, slot);
                            break;
                        }
                        __atomic_store_n(&cdng_wring_tail, tail_now + 1u, __ATOMIC_RELEASE);
                        __atomic_store_n(&cdng_wring_consec_err, 0u, __ATOMIC_RELEASE);
                        (void)__atomic_add_fetch(&cdng_frames_written, 1u, __ATOMIC_ACQ_REL);
                        continue;
                    }
                } else if (__atomic_load_n(&cdng_wring_eos, __ATOMIC_ACQUIRE) ||
                           __atomic_load_n(&cdng_wring_abort, __ATOMIC_ACQUIRE)) {
                    break;
                }
                cdng_writer_drain_sidecars(&aw, &actx, &gw, &gctx,
                                           &last_wav_us, &last_wav_pkts, &last_gcsv_s);
                cdng_futex_wait_timed(&cdng_wring_head, head, CDNG_WRITER_FUTEX_TMO_NS);
                continue;
            }

            uint32_t sidx = cur_sub % cdng_wring_slots;
            const cdng_wring_meta_t *m = &cdng_wring_meta[sidx];
            const uint8_t *slot_base = cdng_wring_base + CDNG_SCRATCH_BYTES + (size_t)sidx * cdng_wring_slot_stride;
            const uint8_t *buf = sraw_mode ? (slot_base + (size_t)m->sraw_page_off) : slot_base;

            uint64_t tw0 = cdng_monotonic_us();
            int wrc = sraw_mode
                          ? cdng_sraw_write_frame(&sw, slot, m, buf)
                          : cdng_prfile_write_buf(&pctx, m->path, buf, m->total_bytes);
            uint64_t tw1 = cdng_monotonic_us();
            if (tw1 >= tw0) {
                cdng_write_us_sum += (tw1 - tw0);
                cdng_write_us_cnt++;
            }

            if (wrc == 0) {
                if (dng_pin_on) {
                    dng_submit_tail = cur_sub + 1u;
                    if (cdng_dng_pin_release_fifo(upin_poll, dng_pin_rm, dng_submit_tail, slot) < 0) {
                        break;
                    }
                } else {
                    __atomic_store_n(&cdng_wring_tail, cur_sub + 1u, __ATOMIC_RELEASE);
                    __atomic_store_n(&cdng_wring_consec_err, 0u, __ATOMIC_RELEASE);
                    (void)__atomic_add_fetch(&cdng_frames_written, 1u, __ATOMIC_ACQ_REL);
                }
                cdng_writer_drain_sidecars(&aw, &actx, &gw, &gctx,
                                           &last_wav_us, &last_wav_pkts, &last_gcsv_s);
            } else {
                if (dng_pin_on) {
                    uint32_t t_err = __atomic_load_n(&cdng_wring_tail, __ATOMIC_RELAXED);
                    while (t_err < dng_submit_tail) {
                        uint32_t ts = t_err % cdng_wring_slots;
                        const uint8_t *tb = cdng_wring_base + CDNG_SCRATCH_BYTES +
                                            (size_t)ts * cdng_wring_slot_stride;
                        int32_t wr = upin_wait(dng_pin_rm, tb, cdng_wring_slot_stride);
                        t_err++;
                        __atomic_store_n(&cdng_wring_tail, t_err, __ATOMIC_RELEASE);
                        if (wr == 0) {
                            (void)__atomic_add_fetch(&cdng_frames_written, 1u, __ATOMIC_ACQ_REL);
                        } else {
                            __atomic_add_fetch(&cdng_frames_dropped, 1u, __ATOMIC_RELAXED);
                        }
                    }
                    (void)upin_wait(dng_pin_rm, buf, cdng_wring_slot_stride);
                    dng_submit_tail = cur_sub + 1u;
                    __atomic_store_n(&cdng_wring_tail, dng_submit_tail, __ATOMIC_RELEASE);
                } else {
                    __atomic_store_n(&cdng_wring_tail, cur_sub + 1u, __ATOMIC_RELEASE);
                }
                int32_t err = (wrc < 0) ? wrc : CDNG_EIO;
                if (!cdng_slot_drive(slot) || cdng_usb_ssd_ejected_for_slot(slot)) {
                    err = CDNG_ENODEV;
                }
                __atomic_store_n(&cdng_last_errno, err, __ATOMIC_RELEASE);
                __atomic_add_fetch(&cdng_io_errors, 1u, __ATOMIC_RELAXED);
                __atomic_add_fetch(&cdng_frames_dropped, 1u, __ATOMIC_RELAXED);
                uint32_t ce = __atomic_add_fetch(&cdng_wring_consec_err, 1u, __ATOMIC_ACQ_REL);
                if (err == CDNG_ENODEV || (sraw_mode && sw.io_failed) || ce >= CDNG_REC_MAX_CONSEC_ERR) {
                    __atomic_store_n(&cdng_wring_fatal, 1u, __ATOMIC_RELEASE);
                    __atomic_store_n(&cdng_wring_abort, 1u, __ATOMIC_RELEASE);
                    break;
                }
            }
        }

        /* STRICT TEARDOWN ORDER: Drain 100% of in-flight pinned DNG AIO + clear pin_base/end
         * BEFORE final .WAV/.gcsv sidecar flush, Fsys_PGExit, and munmap(wring)! */
        if (dng_pin_on) {
            int32_t urc = upin_ctl(dng_pin_rm, 0, 0u);
            uint32_t rem_tail = __atomic_load_n(&cdng_wring_tail, __ATOMIC_RELAXED);
            if (urc == 0) {
                if (dng_submit_tail > rem_tail) {
                    (void)__atomic_add_fetch(&cdng_frames_written,
                                             dng_submit_tail - rem_tail, __ATOMIC_ACQ_REL);
                }
            } else {
                cdng_dng_pin_fail(urc, slot);
                if (dng_submit_tail > rem_tail) {
                    __atomic_add_fetch(&cdng_frames_dropped,
                                       dng_submit_tail - rem_tail, __ATOMIC_RELAXED);
                }
            }
            __atomic_store_n(&cdng_wring_tail, dng_submit_tail, __ATOMIC_RELEASE);
        }
    }

    int aborted = (__atomic_load_n(&cdng_wring_abort, __ATOMIC_ACQUIRE) != 0u) ? 1 : 0;
    if (sraw_mode) {
        if (rb_active && cdng_rb_ctx) {
            int rb_disconn = (cdng_rb_ctx->hw_disconn || cdng_rb_hw_disconnected(cdng_rb_ctx)) ? 1 : 0;
            int tail_g_ok  = (!rb_disconn && (!aborted || cdng_rb_ctx->enospc_stop)) ? 1 : 0;
            /* M14 fix: On Route B ENOSPC, synchronize with cdng_rec_worker_thread (cdng_wring_eos==1
             * after final pack/gyro drain) BEFORE cdng_rb_part_finish reads cdng_sraw_gyr_stage_va/bytes! */
            if (tail_g_ok && cdng_rb_ctx->enospc_stop) {
                for (uint32_t w = 0u; w < 300u; w++) {
                    if (__atomic_load_n(&cdng_wring_eos, __ATOMIC_ACQUIRE) != 0u ||
                        !__atomic_load_n(&cdng_rec_thread_alive, __ATOMIC_ACQUIRE)) {
                        break;
                    }
                    if (cdng_rb_ctx->hw_disconn || cdng_rb_hw_disconnected(cdng_rb_ctx)) {
                        cdng_rb_ctx->hw_disconn = 1u;
                        rb_disconn = 1;
                        tail_g_ok  = 0;
                        break;
                    }
                    cdng_futex_wait_timed(&cdng_wring_eos, 0u, CDNG_WRITER_FUTEX_TMO_NS);
                }
                if (tail_g_ok &&
                    __atomic_load_n(&cdng_wring_eos, __ATOMIC_ACQUIRE) == 0u &&
                    __atomic_load_n(&cdng_rec_thread_alive, __ATOMIC_ACQUIRE) != 0u) {
                    tail_g_ok = 0; /* defensive fallback if producer didn't settle in time */
                }
            }
            cdng_rb_part_finish(cdng_rb_ctx, &sw, slot, tail_g_ok, rb_submit_tail);
            cdng_rb_close_dev(cdng_rb_ctx);
            if (rb_disconn) aborted = 1;
            else if (cdng_rb_ctx->enospc_stop) aborted = 0; /* finalize WAV/gcsv cleanly on ENOSPC! */
            __atomic_store_n(&cdng_route_b_active, 0u, __ATOMIC_RELEASE);
        } else {
            cdng_sraw_part_finish(&sw, slot, aborted ? 0 : 1);
        }
    }
    int gyro_abort = (aborted || __atomic_load_n(&cdng_frames_written, __ATOMIC_ACQUIRE) == 0u) ? 1 : 0;
    cdng_audio_writer_drain(&aw, &actx, 1, aborted);
    cdng_gyro_writer_drain(&gw, &gctx, 1, gyro_abort);
    return 0;
}

static void cdng_reap_exited_thread(void) {
    if (!__atomic_load_n(&cdng_rec_thread_created, __ATOMIC_ACQUIRE))
        return;
    if (__atomic_load_n(&cdng_rec_thread_alive, __ATOMIC_ACQUIRE))
        return;
    cdng_pthread_join_fn join_fn = (cdng_pthread_join_fn)dlsym_plt(0, cdng_sym_pt_join);
    if (join_fn) {
        (void)join_fn(cdng_rec_tid, 0);
    }
    __atomic_store_n(&cdng_rec_thread_created, 0u, __ATOMIC_RELEASE);
}

static void cdng_stop_worker_bounded(int disarm_cp, uint32_t wait_ms) {
    if (disarm_cp) {
        __atomic_store_n(&cdng_rec_disarm_on_exit, 1u, __ATOMIC_RELEASE);
    }
    __atomic_store_n(&cdng_rec_stop_req, 1u, __ATOMIC_RELEASE);
    if (__atomic_load_n(&cdng_rec_active, __ATOMIC_ACQUIRE)) {
        __atomic_store_n(&cdng_rec_state_val, CDNG_REC_STOPPING, __ATOMIC_RELEASE);
    }

    if (wait_ms > 0u && __atomic_load_n(&cdng_rec_thread_alive, __ATOMIC_ACQUIRE)) {
        uint32_t steps = (wait_ms + 9u) / 10u;
        for (uint32_t i = 0u; i < steps; i++) {
            if (!__atomic_load_n(&cdng_rec_thread_alive, __ATOMIC_ACQUIRE))
                break;
            cdng_sleep_ns(10000000L);
        }
    }
    cdng_reap_exited_thread();
}

/* v6.18 Ultra-thin post-REC clip-finished hook point (4-byte `ret` in PH[26]).
 * Stage 1C PH[28] hooks either this symbol (`B`) or its unique `BL` call site inside
 * cdng_rec_worker_thread() right after final file close / flush / cdng_fsys_fast_exit()
 * and cdng_publish_state().
 * AAPCS64 ABI:
 *   x0 = const cdng_ap_state_t  *state     (&cdng_state_buf, 512 B)
 *   x1 = const cdng_exif_meta_t *exif      (&cdng_sraw_clip_exif or &cdng_meta_worker_cache, 208 B, or NULL)
 *   w2 = int                     final_err (0 on clean stop, negative errno e.g. -19 CDNG_ENODEV on error) */
__attribute__((noinline, visibility("default")))
void cdng_on_clip_finished_hook(const void *state, const void *exif, int final_err) {
    __asm__ volatile("" :: "r"(state), "r"(exif), "r"(final_err) : "memory");
}

static void *cdng_rec_worker_thread(void *arg) {
    (void)arg;
    cdng_pin_cpu0_2();
    uint32_t final_state  = CDNG_REC_IDLE;
    int32_t  final_err    = 0;
    cdng_inflight_valid   = 0u;
    cdng_inflight_is_rdc6 = 0u;
    cdng_dma_next_slot    = 0u;
    cdng_dma_double_buf   = 0u;
    cdng_usb_ssd_session  = 0u;
    __atomic_store_n(&cdng_clip_dir_is_fresh, 0u, __ATOMIC_RELEASE);
    cdng_diag_pg_used     = 0u;
    cdng_route_b_armed    = 0u;
    cdng_route_b_active   = 0u;
    cdng_diag_rb_used      = 0u;
    cdng_diag_dng_pin_used = 0u;
    cdng_diag_wring_slots  = 0u;
    cdng_seen_head_seq     = 0u;
    cdng_seen_head_us      = 0u;
    cdng_prev_poll_seq     = 0u;
    cdng_prev_poll_us      = 0u;
    cdng_phase_seq         = 0u;
    cdng_phase_us          = 0u;
    cdng_last_gyro_drain_us = 0u;
    cdng_sraw_clip_exif_valid = 0u;
    cdng_session_compress = CDNG_COMPRESS_NONE;
    cdng_session_res_id   = CDNG_RES_23K;

    /* 1. Resolve live mounted PrFILE2 slot & allocate brand-new unused 8.3 clip dir
     *    (v6.57 Bug B1/B3: session-local cdng_active_slot ONLY; v6.90 H8: respect Sony Rec Media / USB-SSD!) */
    uint8_t slot = cdng_preferred_slot();
    int dir_ok = 0;
    int had_usable_drv = 0;
    uint32_t chosen_clip_idx = cdng_clip_idx;
    char drv = cdng_slot_drive(slot);
    if (drv && !cdng_usb_ssd_ejected_for_slot(slot)) {
        had_usable_drv = 1;
        dir_ok = cdng_ensure_clip_dirs(slot, &chosen_clip_idx);
    }
    if (!dir_ok) {
        uint8_t alt = (uint8_t)(slot ^ 1u);
        char alt_drv = cdng_slot_drive(alt);
        if (alt_drv && !cdng_usb_ssd_ejected_for_slot(alt)) {
            had_usable_drv = 1;
            chosen_clip_idx = cdng_clip_idx;
            if (cdng_ensure_clip_dirs(alt, &chosen_clip_idx)) {
                slot = alt;
                drv  = alt_drv;
                dir_ok = 1;
            }
        }
    }
    if (!dir_ok) {
        final_state = CDNG_REC_ERROR;
        final_err   = had_usable_drv ? CDNG_EIO : CDNG_ENOENT;
        goto cleanup;
    }
    cdng_clip_idx        = chosen_clip_idx;
    cdng_active_slot     = slot;
    cdng_usb_ssd_session = cdng_usb_ssd_active_for_slot(slot) ? 1u : 0u;
    cdng_usb_ssd_set_rec_busy(1);

    /* 1a. Inhibit UPM Auto Power Save (IMAGER/DISPLAY/APS/APS_ILC) strictly BEFORE Route B pre-open,
     *     DMM acquire & CP arm; unconditionally released in cleanup: (and ap_cdng_rec_stop/on_power_on)! */
    cdng_psave_set(1);

    /* 1b. Resolve 3-mode compression + 6-resolution state BEFORE PrFILE2 PG / Route B gate:
     *     On USB SSD .SRAW (RDC6), probe Route B FIRST with PG mode strictly OFF (so Fsys_FTruncate
     *     extend succeeds without 0x80000033 and Fsys_FlushVolume runs real fsync!). If Route B probe
     *     fails (FAT32 / <4K cluster / misaligned / non-exFAT), enter Fsys_PGEnter & PrFILE2 fallback! */
    int is_ntsc       = cdng_is_ntsc_live();
    uint32_t comp_req = cdng_active_comp_id();
    uint32_t res_id   = cdng_clamp_res_for_comp_and_tv(__atomic_load_n(&cdng_menu_res, __ATOMIC_ACQUIRE),
                                                       comp_req, is_ntsc);
    uint32_t fps_id   = cdng_clamp_fps_for_res_comp_tv(cdng_active_fps_id(), res_id, comp_req, is_ntsc);
    uint32_t out_w = CDNG_OUT_W_23K, out_h = CDNG_OUT_H_23K;
    cdng_res_dimensions(res_id, &out_w, &out_h);
    cdng_session_res_id    = (uint8_t)res_id;
    cdng_cfg.out_width     = (uint16_t)out_w;
    cdng_cfg.out_height    = (uint16_t)out_h;
    cdng_cfg.res_id        = (uint8_t)res_id;
    cdng_cfg.fps_id        = (uint8_t)fps_id;
    cdng_cfg.fps_code      = cdng_fps_id_to_code(fps_id);
    cdng_cfg.compress_mode = (uint8_t)comp_req;

    if (cdng_usb_ssd_session && comp_req == CDNG_COMPRESS_RDC6) {
        if (cdng_rb_session_probe(drv)) {
            cdng_route_b_armed = 1u;
        }
    }
    if (!cdng_route_b_armed) {
        cdng_fsys_fast_enter(drv);
        cdng_diag_pg_used = (cdng_fsys_pg_drv != 0u) ? 1u : 0u;
    }
    if (cdng_usb_ssd_session) {
        cdng_usb_ssd_perf_enter();
        /* v6.62: Keep SCHED_OTHER + CPU 0..2 on capture/copy/LLC (reverted v6.61 SCHED_RR 2 starvation!). */
    }

    /* 2. Boost PCIe link Gen1 -> Gen3 x4 (3,115 MB/s; unconditionally restored in cleanup:!) */
    cdng_pcie_boost_gen3();

    /* 3. Acquire AP DMM (prefer 0x81123 96 MiB [95 MiB map] -> 0x0684 40 MiB -> 0x0192 20 MiB) + /dev/pcidma */
    if (!cdng_dma_acquire()) {
        final_state = CDNG_REC_ERROR;
        final_err   = __atomic_load_n(&cdng_last_errno, __ATOMIC_ACQUIRE);
        if (final_err == 0) final_err = CDNG_ENOMEM;
        goto cleanup;
    }

    /* 3b. Reset audio & previous clip TC + query live CP TC ONCE strictly BEFORE Route B pre-open
     *     (prevents crash-recoverable offset-0 .SRAW header from inheriting Clip #(N-1)'s stale TC!). */
    cdng_tc_begin_session();

    /* 4. Configure active compression pipeline buffers */
    if (comp_req == CDNG_COMPRESS_RDC6) {
        cdng_session_compress = CDNG_COMPRESS_RDC6;
        cdng_sraw_gyr_stage_bytes   = 0u;
        cdng_sraw_gyr_stage_slots   = 0u;
        cdng_sraw_has_lmb_seq       = 0u;
        cdng_sraw_last_lmb_seq      = 0u;
        __atomic_store_n(&cdng_sraw_gyr_total_slots, 0u, __ATOMIC_RELEASE);
        __atomic_store_n(&cdng_sraw_gyr_total_samples, 0u, __ATOMIC_RELEASE);
        __atomic_store_n(&cdng_sraw_first_lmb_seq, 0u, __ATOMIC_RELEASE);
        cdng_sraw_mode_key          = cdng_sraw_default_mode_key(res_id, fps_id);
        cdng_sraw_default_geom(res_id, &cdng_sraw_width, &cdng_sraw_height);
        cdng_sraw_active_w          = ((out_w <= cdng_sraw_width) ? out_w : cdng_sraw_width) & ~1u;
        cdng_sraw_active_h          = ((out_h <= cdng_sraw_height) ? out_h : cdng_sraw_height) & ~1u;
        {
            uint32_t def_ax = 0u, def_ay = 0u;
            cdng_sraw_default_active_offset(res_id, &def_ax, &def_ay);
            cdng_sraw_active_x = (cdng_sraw_active_w < cdng_sraw_width &&
                                  def_ax + cdng_sraw_active_w <= cdng_sraw_width) ? def_ax : 0u;
            cdng_sraw_active_y = (cdng_sraw_active_h < cdng_sraw_height &&
                                  def_ay + cdng_sraw_active_h <= cdng_sraw_height) ? def_ay : 0u;
        }
        cdng_fps_from_code(cdng_cfg.fps_code, &cdng_sraw_fps_num, &cdng_sraw_fps_den);
        cdng_sraw_part_idx          = 0u;
        cdng_sraw_pred_file_pos     = (uint64_t)CDNG_SRAW_HDR_BYTES;
        cdng_sraw_pred_part_frames  = 0u;
        cdng_sraw_clip_exif_valid   = 0u;
        {
            cdng_exif_meta_t smeta;
            int has_m = cdng_meta_read_seqlock(&smeta);
            if (has_m) {
                cdng_bcopy(&cdng_sraw_clip_exif, &smeta, sizeof(cdng_sraw_clip_exif));
                cdng_sraw_clip_exif_valid = 1u;
            }
            cdng_sraw_init_clip_uid(cdng_clip_idx, cdng_monotonic_us(), has_m ? &smeta : 0);
        }
        /* v6.63 Fix A: Pre-open Route B Part 0 (Open + 4 GiB FTruncate + FlushVolume + extent map +
         * io_setup + initial 4K header) strictly BEFORE arming CP! Eliminates Frame-0 F2->3/F3->4 drop! */
        if (cdng_route_b_armed && cdng_rb_ctx) {
            cdng_bzero(&cdng_rb_ctx->preopen_sw, sizeof(cdng_rb_ctx->preopen_sw));
            if (!cdng_rb_part_open(cdng_rb_ctx, &cdng_rb_ctx->preopen_sw, slot, 0u)) {
                cdng_rb_close_dev(cdng_rb_ctx);
                cdng_route_b_armed = 0u;
                cdng_fsys_fast_enter(drv);
                cdng_diag_pg_used = (cdng_fsys_pg_drv != 0u) ? 1u : 0u;
            }
        }
        if (!cdng_route_b_armed) {
            if (!cdng_sraw_buf_alloc()) {
                final_state = CDNG_REC_ERROR;
                final_err   = CDNG_ENOMEM;
                goto cleanup;
            }
        }
        /* 2-slot DMA ring for RDC6 inside 0x81123 (2x 34 MiB = 68 MiB <= 94.9 MiB fits ALL 6 res!) */
        uint32_t usable = cdng_dma_ctrl_off;
        uint32_t stride = 0u;
        if (usable >= (68u * 1024u * 1024u)) {
            stride = 34u * 1024u * 1024u;
        } else if (usable >= (36u * 1024u * 1024u) && res_id <= CDNG_RES_S35_46K) {
            stride = 18u * 1024u * 1024u;
        } else if (usable >= (17u * 1024u * 1024u) && res_id <= CDNG_RES_35K_OG) {
            stride = 8704u * 1024u; /* 8.5 MiB */
        }
        cdng_dma_slot_stride = stride;
        cdng_dma_double_buf  = (stride > 0u) ? 1u : 0u;
    } else {
        cdng_session_compress = CDNG_COMPRESS_NONE;
    }

    /* Partition 2-slot DMA ring for 1:1 uncompressed mode when DMM fits 2 full bands + 64 KiB ctrl */
    if (cdng_session_compress == CDNG_COMPRESS_NONE) {
        uint32_t usable = cdng_dma_ctrl_off;
        uint32_t stride = 0u;
        if (usable >= (64u * 1024u * 1024u)) {
            stride = 32u * 1024u * 1024u; /* 96 MiB 0x81123 -> 2x 32 MiB */
        } else if (usable >= (36u * 1024u * 1024u)) {
            stride = 18u * 1024u * 1024u; /* 40 MiB 0x0684 -> 2x 18 MiB fits 2.3K & 3.5K OG */
        } else if (usable >= (16u * 1024u * 1024u) && res_id == CDNG_RES_23K) {
            stride = 8u * 1024u * 1024u;  /* 20 MiB 0x0192 -> 2x 8 MiB fits 2.3K */
        }
        cdng_dma_slot_stride = stride;
        cdng_dma_double_buf  = (stride > 0u) ? 1u : 0u;
    }

    /* 5. Allocate MemAvailable-capped async writer ring (Route B unlocks 27/10/6/4/3/2 slots!) */
    uint32_t want_slots = 16u;
    if (cdng_session_compress == CDNG_COMPRESS_RDC6) {
        if (res_id == CDNG_RES_23K)          want_slots = 28u;
        else if (res_id == CDNG_RES_35K_OG)  want_slots = 12u;
        else if (res_id == CDNG_RES_S35_46K) want_slots = 10u;
        else if (res_id == CDNG_RES_58K_12X) want_slots = 7u;
        else if (res_id == CDNG_RES_7K_FF)   want_slots = 5u;
        else if (res_id == CDNG_RES_7K_OG)   want_slots = 4u;
    } else if (res_id == CDNG_RES_35K_OG) {
        want_slots = 8u;
    }
    if (!cdng_wring_alloc(out_w, out_h, cdng_session_compress, want_slots)) {
        final_state = CDNG_REC_ERROR;
        final_err   = __atomic_load_n(&cdng_last_errno, __ATOMIC_ACQUIRE);
        if (final_err == 0) final_err = CDNG_ENOMEM;
        goto cleanup;
    }
    cdng_diag_wring_slots = (uint8_t)(cdng_wring_slots & 0xFFu);

    /* 6. Reset per-clip telemetry BEFORE spawning async threads */
    __atomic_store_n(&cdng_frames_written, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&cdng_frames_dropped, 0u, __ATOMIC_RELEASE);
    cdng_enqueued_frames      = 0u;
    cdng_wring_stall_head_seq = 0u;
    cdng_capture_retry_now    = 0u;
    cdng_diag_fence_discards  = 0u;
    cdng_last_frame_seq       = cdng_read_cp_head_seq();
    __atomic_store_n(&cdng_dma_errors, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&cdng_io_errors, 0u, __ATOMIC_RELEASE);
    cdng_dma_us_sum      = 0u; cdng_dma_us_cnt      = 0u;
    cdng_pack_us_sum     = 0u; cdng_pack_us_cnt     = 0u;
    cdng_write_us_sum    = 0u; cdng_write_us_cnt    = 0u;
    cdng_llc_copy_us_sum = 0u; cdng_llc_copy_us_cnt = 0u;
    cdng_diag_dma_ring_reads   = 0u;
    cdng_diag_ring_magic_miss  = 0u;
    cdng_diag_rec_elapsed_ms   = 0u;
    cdng_diag_warmup_skips     = 0u;
    cdng_diag_cp_hook3_calls   = 0u;
    cdng_diag_cp_hook3_rej_mask = 0u;
    cdng_diag_cp_hook3_diag    = 0u;
    cdng_diag_cp_hook3_last_wh = 0u;
    cdng_diag_cp_hook3_phys_lo = 0u;
    cdng_diag_cp_hook3_phys_hi = 0u;
    cdng_diag_cp_hook3_buf_sz  = 0u;
    cdng_diag_cp_hook3_pub_ok  = 0u;
    __atomic_store_n(&cdng_last_errno, 0, __ATOMIC_RELEASE);

    /* 7. Spawn async writer + pack/copy helpers + audio */
    __atomic_store_n(&cdng_pack_stop, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&cdng_pack_helpers_active, 0u, __ATOMIC_RELEASE);
    for (uint32_t h = 0u; h < CDNG_PACK_MAX_HELPERS; h++) {
        __atomic_store_n(&cdng_pack_job_seq[h], 0u, __ATOMIC_RELEASE);
        __atomic_store_n(&cdng_pack_done_seq[h], 0u, __ATOMIC_RELEASE);
        __atomic_store_n(&cdng_pack_helper_created[h], 0u, __ATOMIC_RELEASE);
    }
    __atomic_store_n(&cdng_sraw_io_stop, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&cdng_sraw_io_req_seq, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&cdng_sraw_io_done_seq, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&cdng_sraw_io_err, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&cdng_sraw_io_created, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&cdng_sraw_io_active, 0u, __ATOMIC_RELEASE);
    cdng_sraw_io_h   = 0;
    cdng_sraw_io_buf = 0;
    cdng_sraw_io_len = 0u;
    __atomic_store_n(&cdng_audio_thread_created, 0u, __ATOMIC_RELEASE);
    int audio_ring_ok = cdng_audio_ring_alloc();
    cdng_gyro_reset_session(res_id);
    (void)cdng_gyro_ring_alloc();

    cdng_pthread_create_fn create_fn = (cdng_pthread_create_fn)dlsym_plt(0, cdng_sym_pt_create);
    if (create_fn) {
        /* Spawn .SRAW 2x8 MiB ping-pong flush thread BEFORE writer_thread (graceful sync fallback if EAGAIN) */
        if (cdng_session_compress == CDNG_COMPRESS_RDC6 && cdng_sraw_pingpong != 0u) {
            void *(*sio_entry)(void *) = cdng_sraw_io_thread;
            __asm__ volatile("" : "+r"(sio_entry));
            if (create_fn(&cdng_sraw_io_tid, 0, sio_entry, 0) == 0) {
                __atomic_store_n(&cdng_sraw_io_created, 1u, __ATOMIC_RELEASE);
                __atomic_store_n(&cdng_sraw_io_active, 1u, __ATOMIC_RELEASE);
            }
        }
        void *(*w_entry)(void *) = cdng_writer_thread;
        __asm__ volatile("" : "+r"(w_entry));
        if (create_fn(&cdng_writer_tid, 0, w_entry, 0) == 0) {
            __atomic_store_n(&cdng_writer_created, 1u, __ATOMIC_RELEASE);
            __atomic_store_n(&cdng_writer_active, 1u, __ATOMIC_RELEASE);
            uint32_t want_helpers = (cdng_dma_double_buf &&
                                     (cdng_session_compress == CDNG_COMPRESS_NONE ||
                                      cdng_session_compress == CDNG_COMPRESS_RDC6))
                                        ? 3u : 2u;
            uint32_t n_helpers = 0u;
            for (uint32_t h = 0u; h < want_helpers; h++) {
                void *(*p_entry)(void *) = cdng_pack_helper_thread;
                __asm__ volatile("" : "+r"(p_entry));
                if (create_fn(&cdng_pack_tid[h], 0, p_entry, (void *)(uintptr_t)h) == 0) {
                    __atomic_store_n(&cdng_pack_helper_created[h], 1u, __ATOMIC_RELEASE);
                    n_helpers = h + 1u;
                } else {
                    break;
                }
            }
            __atomic_store_n(&cdng_pack_helpers_active, n_helpers, __ATOMIC_RELEASE);
            if (audio_ring_ok) {
                void *(*a_entry)(void *) = cdng_audio_thread;
                __asm__ volatile("" : "+r"(a_entry));
                if (create_fn(&cdng_audio_tid, 0, a_entry, 0) == 0) {
                    __atomic_store_n(&cdng_audio_thread_created, 1u, __ATOMIC_RELEASE);
                }
            }
        }
    }

    /* 8. Arm CP strictly at REC start:
     *    - Uncomp / HW LLC: CDNG_MODE_ARM_RAW15 (+ HIGH_FR for 50p/60p)
     *    - RDC6 (.SRAW v3): CDNG_MODE_PASSIVE_TAP (+ HIGH_FR for 50p/60p; ZERO RAW16 override!) */
    if (!__atomic_load_n(&cdng_cp_ready, __ATOMIC_ACQUIRE) ||
        __atomic_load_n(&cdng_suspended, __ATOMIC_ACQUIRE)) {
        final_state = CDNG_REC_ERROR;
        final_err   = CDNG_EAGAIN;
        goto cleanup;
    }
    cdng_cfg_file_t arm_cfg;
    cdng_bcopy(&arm_cfg, &cdng_cfg, sizeof(arm_cfg));
    arm_cfg.mode = (cdng_session_compress == CDNG_COMPRESS_RDC6)
                       ? CDNG_MODE_PASSIVE_TAP : CDNG_MODE_ARM_RAW15;
    if (!cdng_push_cfg_to_cp(&arm_cfg)) {
        final_state = CDNG_REC_ERROR;
        final_err   = CDNG_EAGAIN;
        goto cleanup;
    }

    uint64_t rec_start_ms = cdng_monotonic_ms();
    __atomic_store_n(&cdng_rec_start_ms, rec_start_ms, __ATOMIC_RELEASE);
    __atomic_store_n(&cdng_rec_active, 1u, __ATOMIC_RELEASE);
    __atomic_store_n(&cdng_rec_state_val, CDNG_REC_ACTIVE, __ATOMIC_RELEASE);
    __atomic_store_n(&cdng_ui_notify_pending, 1u, __ATOMIC_RELEASE);
    cdng_publish_state();

    uint32_t idle_polls = 0u;
    uint32_t idle_ms_fallback = 0u;
    uint64_t last_frame_ms = rec_start_ms;
    uint32_t consec_err = 0u;
    uint32_t media_chk = 0u;
    uint32_t diag_tick = 0u;

    while (!__atomic_load_n(&cdng_rec_stop_req, __ATOMIC_ACQUIRE)) {
        if (!__atomic_load_n(&cdng_cp_ready, __ATOMIC_ACQUIRE) ||
            __atomic_load_n(&cdng_suspended, __ATOMIC_ACQUIRE)) {
            final_state = CDNG_REC_IDLE;
            break;
        }
        if (!cdng_normal_movie_live()) {
            final_state = CDNG_REC_IDLE;
            break;
        }
        if (__atomic_load_n(&cdng_wring_fatal, __ATOMIC_ACQUIRE)) {
            final_state = CDNG_REC_ERROR;
            final_err   = __atomic_load_n(&cdng_last_errno, __ATOMIC_ACQUIRE);
            if (final_err == 0) final_err = CDNG_EIO;
            break;
        }
        if ((media_chk++ % 30u) == 0u) {
            if (!cdng_slot_drive(slot) || cdng_usb_ssd_ejected_for_slot(slot)) {
                final_state = CDNG_REC_ERROR;
                final_err   = CDNG_ENODEV;
                break;
            }
        }

        int rc = ap_cdng_capture_step();
        if (rc > 0) {
            idle_polls       = 0u;
            idle_ms_fallback = 0u;
            last_frame_ms    = cdng_monotonic_ms();
            consec_err       = 0u;
            diag_tick        = 0u;
        } else if (rc == 0) {
            /* Immediate retry (0 sleep!) when Post-DMA Overwrite Fence discarded a late-phase frame
             * so worker immediately locks onto the newly published fresh head_seq! */
            if (cdng_capture_retry_now != 0u) {
                cdng_capture_retry_now = 0u;
                continue;
            }
            /* P1-2: Immediate pack-commit wake while inflight, else phase-predictive sleep to
             * (t_next - 1.5 ms) clamped <= 8 ms followed by 200 us fine poll right before VSYNC! */
            long sleep_ns = (idle_polls < 40u) ? CDNG_REC_POLL_FINE_NS : CDNG_REC_POLL_IDLE_NS;
            if (cdng_inflight_valid != 0u) {
                uint32_t wait_h = cdng_inflight_n_helpers;
                for (uint32_t h = 0u; h < cdng_inflight_n_helpers; h++) {
                    if (__atomic_load_n(&cdng_pack_done_seq[h], __ATOMIC_ACQUIRE) != cdng_inflight_jseq[h]) {
                        wait_h = h;
                        break;
                    }
                }
                if (wait_h < cdng_inflight_n_helpers) {
                    uint32_t cur_d = __atomic_load_n(&cdng_pack_done_seq[wait_h], __ATOMIC_ACQUIRE);
                    if (cur_d != cdng_inflight_jseq[wait_h]) {
                        long tmo_ns = 1500000L;
                        uint64_t now_u = cdng_monotonic_us();
                        if (now_u != 0ULL && cdng_phase_seq != 0u && cdng_phase_us != 0ULL &&
                            cdng_last_frame_seq != 0u &&
                            cdng_seq_after(cdng_last_frame_seq + 1u, cdng_phase_seq)) {
                            uint32_t dseq = (cdng_last_frame_seq + 1u) - cdng_phase_seq;
                            if (dseq <= 2500u) {
                                uint64_t t_next = cdng_phase_us +
                                                  (uint64_t)dseq * (uint64_t)cdng_cp_frame_period_us(cdng_cfg.fps_code);
                                if (t_next <= now_u + 200ULL) {
                                    tmo_ns = CDNG_REC_POLL_FINE_NS;
                                } else if (t_next - now_u < 1500ULL) {
                                    tmo_ns = (long)((t_next - now_u) * 1000ULL);
                                }
                            }
                        }
                        cdng_futex_wait_timed(&cdng_pack_done_seq[wait_h], cur_d, tmo_ns);
                    }
                }
                cdng_pack_try_commit_inflight();
                idle_polls++;
                idle_ms_fallback += 1u;
            } else {
                uint64_t now_u = cdng_monotonic_us();
                if (idle_polls < 40u && cdng_wring_stall_head_seq == 0u && now_u != 0ULL &&
                    cdng_phase_seq != 0u && cdng_phase_us != 0ULL &&
                    cdng_last_frame_seq != 0u &&
                    cdng_seq_after(cdng_last_frame_seq + 1u, cdng_phase_seq)) {
                    uint32_t dseq = (cdng_last_frame_seq + 1u) - cdng_phase_seq;
                    if (dseq <= 2500u) {
                        uint64_t t_next = cdng_phase_us +
                                          (uint64_t)dseq * (uint64_t)cdng_cp_frame_period_us(cdng_cfg.fps_code);
                        if (t_next > now_u + 1500ULL) {
                            uint64_t lead_us = (t_next - now_u) - 1500ULL;
                            if (lead_us > 8000ULL) lead_us = 8000ULL;
                            sleep_ns = (long)(lead_us * 1000ULL);
                        }
                    }
                }
                cdng_sleep_ns(sleep_ns);
                idle_polls++;
                uint32_t step_ms = (uint32_t)((sleep_ns + 999999L) / 1000000L);
                idle_ms_fallback += (step_ms > 0u) ? step_ms : 1u;
            }
            if (++diag_tick >= 500u) {
                diag_tick = 0u;
                cdng_publish_state();
            }
            uint64_t now_ms = cdng_monotonic_ms();
            uint32_t elapsed_idle = (now_ms > last_frame_ms && last_frame_ms != 0u)
                                        ? (uint32_t)(now_ms - last_frame_ms)
                                        : idle_ms_fallback;
            if (elapsed_idle >= CDNG_REC_RING_TIMEOUT_MS) {
                final_state = CDNG_REC_ERROR;
                final_err   = CDNG_ETIMEDOUT;
                break;
            }
        } else {
            consec_err++;
            if (!cdng_slot_drive(slot) || cdng_usb_ssd_ejected_for_slot(slot)) {
                final_state = CDNG_REC_ERROR;
                final_err   = CDNG_ENODEV;
                break;
            }
            if (consec_err >= CDNG_REC_MAX_CONSEC_ERR) {
                final_state = CDNG_REC_ERROR;
                final_err   = __atomic_load_n(&cdng_last_errno, __ATOMIC_ACQUIRE);
                if (final_err == 0) final_err = CDNG_EIO;
                break;
            }
            cdng_sleep_ns(CDNG_REC_ERR_BACKOFF_NS);
        }
    }

cleanup:
    if (cdng_last_frame_seq != 0u && cdng_wring_stall_head_seq != 0u &&
        cdng_seq_after(cdng_wring_stall_head_seq, cdng_last_frame_seq)) {
        __atomic_add_fetch(&cdng_frames_dropped,
                           cdng_wring_stall_head_seq - cdng_last_frame_seq, __ATOMIC_RELAXED);
    }
    cdng_wring_stall_head_seq = 0u;
    /* Drain final inflight 1:1 / RDC6 frame BEFORE stopping helpers! */
    cdng_pack_wait_inflight();

    /* Final 2000 Hz Gyro Mlog drain ONLY if at least 1 frame was enqueued/written (avoid 0-frame orphan .gcsv!) */
    if ((cdng_enqueued_frames > 0u || __atomic_load_n(&cdng_frames_written, __ATOMIC_ACQUIRE) > 0u) &&
        cdng_dma_va && cdng_pcidma_fd > 0 && __atomic_load_n(&cdng_cp_ready, __ATOMIC_ACQUIRE) &&
        !__atomic_load_n(&cdng_suspended, __ATOMIC_ACQUIRE)) {
        int use_rdc6 = (cdng_session_compress == CDNG_COMPRESS_RDC6) ? 1 : 0;
        const uint8_t *ctrl_va = cdng_dma_va + cdng_dma_ctrl_off;
        for (uint32_t w = 0u; w < 11u && cdng_gyr_wait_active != 0u; w++) {
            cdng_sleep_ns(2000000LL);
            cdng_ap_drain_gyro(use_rdc6, ctrl_va);
        }
        if (cdng_gyr_wait_active != 0u) {
            cdng_gyr_f0_t_vid_us = 0ULL;
            cdng_gyr_wait_active = 0u;
        }
        cdng_ap_drain_gyro(use_rdc6, ctrl_va);
    }

    {
        uint64_t start_ms = __atomic_exchange_n(&cdng_rec_start_ms, 0u, __ATOMIC_ACQ_REL);
        if (start_ms != 0u) {
            uint64_t end_ms = cdng_monotonic_ms();
            if (end_ms >= start_ms) {
                cdng_diag_rec_elapsed_ms = (uint32_t)(end_ms - start_ms);
            }
        }
    }
    __atomic_store_n(&cdng_beep_gate_us, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&cdng_rec_active, 0u, __ATOMIC_RELEASE);

    /* 1. ALWAYS stop & pthread_join ALL NEON pack/copy helpers BEFORE touching wring/DMA! */
    __atomic_store_n(&cdng_pack_helpers_active, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&cdng_pack_stop, 1u, __ATOMIC_RELEASE);
    for (uint32_t h = 0u; h < CDNG_PACK_MAX_HELPERS; h++) {
        if (__atomic_load_n(&cdng_pack_helper_created[h], __ATOMIC_ACQUIRE)) {
            (void)__atomic_add_fetch(&cdng_pack_job_seq[h], 1u, __ATOMIC_ACQ_REL);
            cdng_futex_wake_one(&cdng_pack_job_seq[h]);
        }
    }
    {
        cdng_pthread_join_fn pjoin_fn = (cdng_pthread_join_fn)dlsym_plt(0, cdng_sym_pt_join);
        for (uint32_t h = 0u; h < CDNG_PACK_MAX_HELPERS; h++) {
            if (__atomic_load_n(&cdng_pack_helper_created[h], __ATOMIC_ACQUIRE)) {
                if (pjoin_fn) {
                    (void)pjoin_fn(cdng_pack_tid[h], 0);
                }
                __atomic_store_n(&cdng_pack_helper_created[h], 0u, __ATOMIC_RELEASE);
            }
        }
    }
    __atomic_store_n(&cdng_pack_stop, 0u, __ATOMIC_RELEASE);

    /* 2. ALWAYS stop & pthread_join ADT audio tap BEFORE queuing stop beep! */
    if (__atomic_load_n(&cdng_audio_thread_created, __ATOMIC_ACQUIRE)) {
        cdng_audio_request_stop();
        cdng_pthread_join_fn ajoin_fn = (cdng_pthread_join_fn)dlsym_plt(0, cdng_sym_pt_join);
        if (ajoin_fn) {
            (void)ajoin_fn(cdng_audio_tid, 0);
        }
        __atomic_store_n(&cdng_audio_thread_created, 0u, __ATOMIC_RELEASE);
    }

    if (!__atomic_load_n(&cdng_suspended, __ATOMIC_ACQUIRE) &&
        __atomic_load_n(&cdng_cp_ready, __ATOMIC_ACQUIRE) &&
        __atomic_exchange_n(&cdng_stop_beep_sent, 1u, __ATOMIC_ACQ_REL) == 0u) {
        __atomic_store_n(&cdng_beep_pending, CDNG_BEEP_ID_REC_STOP, __ATOMIC_RELEASE);
    }

    /* 5. ALWAYS disarm CP back to stock CDNG_MODE_OFF (RDC6) on REC stop! */
    __atomic_store_n(&cdng_rec_disarm_on_exit, 0u, __ATOMIC_RELEASE);
    if (__atomic_load_n(&cdng_cp_armed_live, __ATOMIC_ACQUIRE)) {
        (void)cdng_disarm_cp_only();
    }

    /* 6. Join & drain async PrFILE2 writer (DNG/.SRAW + WAV + .gcsv) BEFORE stopping sraw_io, PGExit & freeing rings! */
    if (__atomic_load_n(&cdng_writer_created, __ATOMIC_ACQUIRE)) {
        if (__atomic_load_n(&cdng_suspended, __ATOMIC_ACQUIRE) ||
            final_err == CDNG_ENODEV ||
            __atomic_load_n(&cdng_wring_fatal, __ATOMIC_ACQUIRE)) {
            __atomic_store_n(&cdng_wring_abort, 1u, __ATOMIC_RELEASE);
        }
        __atomic_store_n(&cdng_wring_eos, 1u, __ATOMIC_RELEASE);
        cdng_futex_wake_one(&cdng_wring_head);
        cdng_futex_wake_one(&cdng_wring_eos);
        cdng_pthread_join_fn join_fn = (cdng_pthread_join_fn)dlsym_plt(0, cdng_sym_pt_join);
        if (join_fn) {
            (void)join_fn(cdng_writer_tid, 0);
        }
        __atomic_store_n(&cdng_writer_created, 0u, __ATOMIC_RELEASE);
        __atomic_store_n(&cdng_writer_active, 0u, __ATOMIC_RELEASE);
    }

    /* 6b. Stop & pthread_join cdng_sraw_io_thread STRICTLY AFTER cdng_writer_thread join
     *     and BEFORE cdng_fsys_fast_exit() & cdng_sraw_buf_free()! */
    __atomic_store_n(&cdng_sraw_io_active, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&cdng_sraw_io_stop, 1u, __ATOMIC_RELEASE);
    if (__atomic_load_n(&cdng_sraw_io_created, __ATOMIC_ACQUIRE)) {
        (void)__atomic_add_fetch(&cdng_sraw_io_req_seq, 1u, __ATOMIC_ACQ_REL);
        cdng_futex_wake_one(&cdng_sraw_io_req_seq);
        cdng_pthread_join_fn sio_join_fn = (cdng_pthread_join_fn)dlsym_plt(0, cdng_sym_pt_join);
        if (sio_join_fn) {
            (void)sio_join_fn(cdng_sraw_io_tid, 0);
        }
        __atomic_store_n(&cdng_sraw_io_created, 0u, __ATOMIC_RELEASE);
    }
    __atomic_store_n(&cdng_sraw_io_stop, 0u, __ATOMIC_RELEASE);

    if (final_state != CDNG_REC_ERROR &&
        __atomic_load_n(&cdng_wring_fatal, __ATOMIC_ACQUIRE)) {
        final_state = CDNG_REC_ERROR;
        final_err   = __atomic_load_n(&cdng_last_errno, __ATOMIC_ACQUIRE);
        if (final_err == 0) final_err = CDNG_EIO;
    }

    /* 7. UNCONDITIONALLY close/unlink any unconsumed pre-opened Route B Part 0 (0-frame exit safety!),
     *    close Route B dev, exit PrFILE2 PG/MovieRec & restore USB/IRQ216! */
    if (cdng_rb_ctx) {
        if (cdng_rb_ctx->preopen_sw.opened) {
            cdng_rb_part_finish(cdng_rb_ctx, &cdng_rb_ctx->preopen_sw, slot, 0, 0u);
        }
        cdng_rb_close_dev(cdng_rb_ctx);
    }
    cdng_route_b_armed   = 0u;
    cdng_route_b_active  = 0u;
    cdng_fsys_fast_exit();
    cdng_usb_ssd_perf_restore();
    cdng_usb_ssd_set_rec_busy(0);
    cdng_usb_ssd_session = 0u;
    __atomic_store_n(&cdng_clip_dir_is_fresh, 0u, __ATOMIC_RELEASE);

    cdng_wring_free();
    cdng_sraw_buf_free();
    cdng_audio_ring_free();
    cdng_gyro_ring_free();
    cdng_dma_release();
    /* 8. UNCONDITIONALLY restore PCIe link_speed (Gen3 -> saved Gen1) & release UPM Auto Power Save */
    cdng_pcie_restore_speed();
    cdng_psave_set(0);

    if (final_state == CDNG_REC_ERROR) {
        __atomic_store_n(&cdng_last_errno, final_err, __ATOMIC_RELEASE);
        __atomic_store_n(&cdng_rec_state_val, CDNG_REC_ERROR, __ATOMIC_RELEASE);
    } else {
        __atomic_store_n(&cdng_rec_state_val,
                         __atomic_load_n(&cdng_menu_enabled, __ATOMIC_ACQUIRE) ? CDNG_REC_ARMED : CDNG_REC_IDLE,
                         __ATOMIC_RELEASE);
    }
    /* Fix #6: Record finished clip BEFORE bumping cdng_clip_idx so Playback/Menu keeps reporting it! */
    if (__atomic_load_n(&cdng_frames_written, __ATOMIC_ACQUIRE) > 0u) {
        cdng_last_finished_clip_idx = cdng_clip_idx;
        cdng_last_finished_slot     = cdng_active_slot;
        cdng_has_finished_clip      = 1u;
        cdng_clip_idx++;
    }
    cdng_ap_state_t fin_state;
    if (cdng_publish_state_copy(&fin_state, 1) &&
        fin_state.frames_written > 0u &&
        !__atomic_load_n(&cdng_suspended, __ATOMIC_ACQUIRE)) {
        const cdng_exif_meta_t *fin_exif =
            cdng_sraw_clip_exif_valid ? &cdng_sraw_clip_exif
            : (__atomic_load_n(&cdng_meta_seqlock.seq, __ATOMIC_ACQUIRE) != 0u
                   ? &cdng_meta_worker_cache : 0);
        cdng_on_clip_finished_hook(&fin_state, fin_exif, (int)final_err);
    }
    __atomic_store_n(&cdng_rec_thread_alive, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&cdng_ui_notify_pending, 1u, __ATOMIC_RELEASE);
    return 0;
}

static int cdng_rec_start_thread(void) {
    cdng_reap_exited_thread();
    if (__atomic_load_n(&cdng_rec_thread_alive, __ATOMIC_ACQUIRE) ||
        __atomic_load_n(&cdng_rec_active, __ATOMIC_ACQUIRE)) {
        return 0;
    }
    if (!__atomic_load_n(&cdng_cp_ready, __ATOMIC_ACQUIRE) ||
        __atomic_load_n(&cdng_suspended, __ATOMIC_ACQUIRE)) {
        __atomic_store_n(&cdng_last_errno, CDNG_EAGAIN, __ATOMIC_RELEASE);
        __atomic_store_n(&cdng_rec_state_val, CDNG_REC_ERROR, __ATOMIC_RELEASE);
        cdng_publish_state();
        return 0;
    }
    if (__atomic_load_n(&cdng_carrier_sync_pending, __ATOMIC_ACQUIRE) ||
        og_movie_adapter_busy() || og_mr_transition_busy()) {
        __atomic_store_n(&cdng_last_errno, CDNG_EAGAIN, __ATOMIC_RELEASE);
        cdng_publish_state();
        return 0;
    }

    cdng_pthread_create_fn create_fn = (cdng_pthread_create_fn)dlsym_plt(0, cdng_sym_pt_create);
    if (!create_fn) {
        __atomic_store_n(&cdng_last_errno, CDNG_ENOENT, __ATOMIC_RELEASE);
        __atomic_store_n(&cdng_rec_state_val, CDNG_REC_ERROR, __ATOMIC_RELEASE);
        cdng_publish_state();
        return 0;
    }

    if (cdng_cfg.magic != CDNG_CFG_MAGIC)
        cdng_cfg_defaults(&cdng_cfg);

    __atomic_store_n(&cdng_rec_stop_req, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&cdng_rec_disarm_on_exit, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&cdng_rec_thread_alive, 1u, __ATOMIC_RELEASE);

    void *(*entry)(void *) = cdng_rec_worker_thread;
    __asm__ volatile("" : "+r"(entry));

    if (create_fn(&cdng_rec_tid, 0, entry, 0) != 0) {
        __atomic_store_n(&cdng_rec_thread_alive, 0u, __ATOMIC_RELEASE);
        __atomic_store_n(&cdng_last_errno, CDNG_EAGAIN, __ATOMIC_RELEASE);
        __atomic_store_n(&cdng_rec_state_val, CDNG_REC_ERROR, __ATOMIC_RELEASE);
        cdng_publish_state();
        return 0;
    }
    __atomic_store_n(&cdng_rec_thread_created, 1u, __ATOMIC_RELEASE);
    return 1;
}

/* ============================================================================
 * 4. 4-Row Independent RAW Menu API, REC Beep, 1 Hz Timer & REC Hooks
 * ============================================================================ */
static int cdng_audio_signals_allowed(void) {
    uint64_t guard[2];
    guard[0] = 0u;
    guard[1] = 0u;
    native_model_enter(guard);
    const volatile uint32_t *sil_p = native_silent_mode_get();
    const volatile uint32_t *sig_p = native_audio_signals_get();
    const volatile uint32_t *vol_p = native_audio_signals_vol_get();
    uint32_t sil = sil_p ? *sil_p : 1u;
    uint32_t sig = sig_p ? *sig_p : 0u;
    uint32_t vol = vol_p ? *vol_p : 0u;
    native_model_leave(guard);

    if (sil != 1u) return 0;
    if (sig != 0u && sig != 3u) return 0;
    if (native_feature_is_supported(CDNG_FEAT_AUDIO_SIG_VOL) != 0 && vol == 5u) return 0;
    return 1;
}

static void cdng_play_beep(uint32_t kind) {
    if (kind != CDNG_BEEP_ID_REC_START && kind != CDNG_BEEP_ID_REC_STOP)
        return;
    if (!__atomic_load_n(&cdng_cp_ready, __ATOMIC_ACQUIRE) ||
        __atomic_load_n(&cdng_suspended, __ATOMIC_ACQUIRE))
        return;
    if (!cdng_audio_signals_allowed())
        return;
    cdng_sysnd_req_t req;
    req.kind   = kind;
    req.loop   = 1u;
    req.flag8  = 1u;
    req.sync   = 0u;
    req.pad[0] = 0u;
    req.pad[1] = 0u;
    uint32_t res = 0u;
    native_sysnd_play_beep(&req, &res);
}

uint32_t ap_cdng_get_elapsed_sec(void) {
    uint64_t start = __atomic_load_n(&cdng_rec_start_ms, __ATOMIC_ACQUIRE);
    if (start == 0u) return 0u;
    uint64_t now = cdng_monotonic_ms();
    if (now < start) return 0u;
    uint64_t sec = (now - start) / 1000u;
    if (sec > CDNG_MAX_ELAPSED_SEC) sec = CDNG_MAX_ELAPSED_SEC;
    return (uint32_t)sec;
}

int ap_cdng_is_recording(void);

void port_cdng_movie_rec_time(void *x0, void *x1, void *x2, const void *x3) {
    if (!ap_cdng_is_recording() || !x3) {
        stock_movie_rec_time_resume(x0, x1, x2, x3);
        return;
    }
    uint8_t tmp[0x98];
    cdng_bcopy(tmp, x3, sizeof(tmp));
    uint32_t sec = ap_cdng_get_elapsed_sec();
    cdng_wr32(tmp + 0x60u, sec);
    tmp[0x80u] = (uint8_t)(sec / 3600u);
    tmp[0x81u] = (uint8_t)((sec % 3600u) / 60u);
    tmp[0x82u] = (uint8_t)(sec % 60u);
    tmp[0x83u] = 0u;
    tmp[0x84u] = 1u;
    stock_movie_rec_time_resume(x0, x1, x2, tmp);
    __asm__ volatile("" ::: "memory");
}

static uint32_t cdng_carrier_sig(uint32_t res_id, uint32_t fps_id) {
    return (1u << 16) | ((res_id & 0xFFu) << 8) | (fps_id & 0xFFu);
}

/* Hookable PH[26] -> PH[28] pre-RAW snapshot/restore seam (#115 Sec 2).
 * Standalone mainline builds retain the legacy OG-only 137 exit fallback;
 * Stage 1C patches the single BL site of each function to PH[28] full snapshot/restore. */
__attribute__((noinline))
void cdng_prev_on_toggle(uint32_t prev_en, uint32_t en, uint32_t prev_res) {
    __asm__ volatile("" ::: "memory");
    if (en != 0u) {
        __atomic_store_n(&cdng_exit_og_pending, 0u, __ATOMIC_RELEASE);
    } else if (prev_en != 0u &&
               (prev_res == CDNG_RES_35K_OG || prev_res == CDNG_RES_58K_12X ||
                prev_res == CDNG_RES_7K_OG || cdng_mode_is_raw_og(og_movie_adapter_active_mode()))) {
        __atomic_store_n(&cdng_exit_og_steps, 0u, __ATOMIC_RELEASE);
        __atomic_store_n(&cdng_exit_og_pending, 1u, __ATOMIC_RELEASE);
    }
}

__attribute__((noinline))
int cdng_prev_poll_step(int live_movie) {
    __asm__ volatile("" ::: "memory");
    if (!__atomic_load_n(&cdng_exit_og_pending, __ATOMIC_ACQUIRE) || og_sq_mode_active())
        return 0;
    if (!__atomic_load_n(&cdng_rec_thread_alive, __ATOMIC_ACQUIRE) && !og_movie_adapter_busy()) {
        if (!cdng_mode_is_raw_og(og_movie_adapter_active_mode()) ||
            ++cdng_exit_og_steps > 6u) {
            __atomic_store_n(&cdng_exit_og_pending, 0u, __ATOMIC_RELEASE);
        } else if (live_movie || og_movie_dial_active()) {
            (void)og_native_menu_commit(CDNG_ALIAS_XAVC_S_4K);
        }
    }
    return 1;
}

__attribute__((noinline))
int cdng_prev_is_pending(void) {
    __asm__ volatile("" ::: "memory");
    return (__atomic_load_n(&cdng_exit_og_pending, __ATOMIC_ACQUIRE) != 0u &&
            !og_sq_mode_active()) ? 1 : 0;
}

static void cdng_menu_persist_and_sync(uint32_t prev_en, uint32_t prev_res) {
    uint32_t en   = __atomic_load_n(&cdng_menu_enabled, __ATOMIC_ACQUIRE);
    uint32_t comp = cdng_active_comp_id();
    uint32_t res  = cdng_active_res_id();
    uint32_t fps  = cdng_active_fps_id();
    __atomic_store_n(&cdng_menu_res, res, __ATOMIC_RELEASE);
    __atomic_store_n(&cdng_menu_fps, fps, __ATOMIC_RELEASE);

    if (cdng_cfg.magic != CDNG_CFG_MAGIC)
        cdng_cfg_defaults(&cdng_cfg);
    cdng_cfg_apply_4row(&cdng_cfg, en, res, fps, comp);
    cdng_cfg.crc32 = cdng_crc32((const uint8_t *)&cdng_cfg + 16u, sizeof(cdng_cfg) - 16u);

    __atomic_store_n(&cdng_disarm_pending, (en == 0u) ? 1u : 0u, __ATOMIC_RELEASE);
    cdng_prev_on_toggle(prev_en, en, prev_res);
    if (en != 0u) {
        __atomic_store_n(&cdng_carrier_synced_sig, 0u, __ATOMIC_RELEASE);
        __atomic_store_n(&cdng_carrier_step_cnt, 0u, __ATOMIC_RELEASE);
        __atomic_store_n(&cdng_carrier_wait_ticks, 0u, __ATOMIC_RELEASE);
        __atomic_store_n(&cdng_carrier_sync_pending, 1u, __ATOMIC_RELEASE);
        __atomic_store_n(&cdng_rec_state_val, CDNG_REC_ARMED, __ATOMIC_RELEASE);
        __atomic_store_n(&cdng_last_errno, 0, __ATOMIC_RELEASE);
    } else {
        __atomic_store_n(&cdng_carrier_sync_pending, 0u, __ATOMIC_RELEASE);
        __atomic_store_n(&cdng_carrier_synced_sig, 0u, __ATOMIC_RELEASE);
        __atomic_store_n(&cdng_rec_disarm_on_exit, 1u, __ATOMIC_RELEASE);
        __atomic_store_n(&cdng_rec_stop_req, 1u, __ATOMIC_RELEASE);
        __atomic_store_n(&cdng_rec_state_val, CDNG_REC_IDLE, __ATOMIC_RELEASE);
        __atomic_store_n(&cdng_last_errno, 0, __ATOMIC_RELEASE);
    }
    (void)cdng_write_atomic(cdng_cfg_tmp, cdng_cfg_path, cdng_setting_dir, &cdng_cfg, sizeof(cdng_cfg));
    cdng_publish_state();
}

/* Dynamic per-option disable & caution reason helper (shared with native_menu.c/movie_port.c/movie_adapter.c):
 *   0 = enabled
 *   1 = RDC6 required (MID 32 0x7c/0x7d/5652/5653 when comp != RDC6)               -> SID 0x0204e8fb
 *   2 = 5.8K PAL 50p only (MID 32 0x7d in NTSC, or MID 30 non-50p when res==5.8K)  -> SID 0x0204e8fc
 *   3 = FPS unsupported for res (7K FF: 50/60p; 7K OG: 30/50/60p)                  -> SID 0x0204e8fd
 *   4 = 3.5K OG DNG 60p unsupported (PAL 50p or RDC6 SRAW 60p required)            -> SID 0x0204e8fe */
uint32_t ap_cdng_option_disabled_reason(uint32_t alias) {
    uint32_t comp = cdng_active_comp_id();
    int is_ntsc   = cdng_is_ntsc_live();

    /* MID 32: RAW视频分辨率 */
    if (alias == CDNG_RES_ALIAS_23K || alias == CDNG_RES_ALIAS_35K_OG) {
        return 0u;
    }
    if (alias == CDNG_RES_ALIAS_S35_46K || alias == CDNG_RES_ALIAS_7K_FF ||
        alias == CDNG_RES_ALIAS_7K_OG) {
        return (comp != CDNG_COMPRESS_RDC6) ? 1u : 0u;
    }
    if (alias == CDNG_RES_ALIAS_58K_12X) {
        if (comp != CDNG_COMPRESS_RDC6) return 1u;
        if (is_ntsc)                    return 2u;
        return 0u;
    }

    /* MID 30: RAW视频帧率 */
    if (alias == CDNG_FPS_ALIAS_24P || alias == CDNG_FPS_ALIAS_25P ||
        alias == CDNG_FPS_ALIAS_30P || alias == CDNG_FPS_ALIAS_50P ||
        alias == CDNG_FPS_ALIAS_60P) {
        uint32_t res = cdng_active_res_id();
        if (res == CDNG_RES_35K_OG && comp != CDNG_COMPRESS_RDC6) {
            if (alias == CDNG_FPS_ALIAS_60P) return 4u;
            return 0u;
        }
        if (res == CDNG_RES_58K_12X) {
            return (alias == CDNG_FPS_ALIAS_50P) ? 0u : 2u;
        }
        if (res == CDNG_RES_7K_FF) {
            if (alias == CDNG_FPS_ALIAS_50P || alias == CDNG_FPS_ALIAS_60P) return 3u;
            return 0u;
        }
        if (res == CDNG_RES_7K_OG) {
            if (alias == CDNG_FPS_ALIAS_30P || alias == CDNG_FPS_ALIAS_50P ||
                alias == CDNG_FPS_ALIAS_60P) return 3u;
            return 0u;
        }
        return 0u;
    }
    return 0u;
}

uint32_t ap_cdng_dis_idx_disabled(uint32_t dis_idx) {
    uint32_t low = dis_idx & 0xFFFFu;
    if (low == 0xFFF8u) return (ap_cdng_option_disabled_reason(CDNG_RES_ALIAS_S35_46K) != 0u) ? 1u : 0u;
    if (low == 0xFFF7u) return (ap_cdng_option_disabled_reason(CDNG_RES_ALIAS_58K_12X) != 0u) ? 1u : 0u;
    if (low == 0xFFF6u) return (ap_cdng_option_disabled_reason(CDNG_RES_ALIAS_7K_FF)   != 0u) ? 1u : 0u;
    if (low == 0xFFF5u) return (ap_cdng_option_disabled_reason(CDNG_RES_ALIAS_7K_OG)   != 0u) ? 1u : 0u;
    if (low == 0xFFF4u) return (ap_cdng_option_disabled_reason(CDNG_FPS_ALIAS_25P)     != 0u) ? 1u : 0u;
    if (low == 0xFFF3u) return (ap_cdng_option_disabled_reason(CDNG_FPS_ALIAS_30P)     != 0u) ? 1u : 0u;
    if (low == 0xFFF2u) return (ap_cdng_option_disabled_reason(CDNG_FPS_ALIAS_50P)     != 0u) ? 1u : 0u;
    if (low == 0xFFF1u) return (ap_cdng_option_disabled_reason(CDNG_FPS_ALIAS_60P)     != 0u) ? 1u : 0u;
    return 0u;
}

/* L6 fix: If a user/menu edits any CinemaDNG setting during the cold-boot window before
 * cdng_boot_synced, hydrate /setting/cdng_cfg.bin FIRST so other saved fields are never clobbered! */
static void cdng_ensure_cfg_loaded_for_edit(void) {
    if (__atomic_load_n(&cdng_boot_synced, __ATOMIC_ACQUIRE) ||
        __atomic_load_n(&cdng_menu_user_touched, __ATOMIC_ACQUIRE))
        return;
    cdng_cfg_file_t disk;
    if (cdng_read_exact(cdng_cfg_path, &disk, sizeof(disk)) && cdng_validate_cfg(&disk)) {
        uint32_t d_en = 0u, d_res = 0u, d_fps = 0u, d_comp = 0u;
        cdng_cfg_decode_4row(&disk, &d_en, &d_res, &d_fps, &d_comp);
        uint32_t rf = cdng_clamp_fps_for_res_comp_tv(d_fps, d_res, d_comp, cdng_is_ntsc_live());
        __atomic_store_n(&cdng_menu_enabled, d_en, __ATOMIC_RELEASE);
        __atomic_store_n(&cdng_menu_res, d_res, __ATOMIC_RELEASE);
        __atomic_store_n(&cdng_menu_fps, rf, __ATOMIC_RELEASE);
        __atomic_store_n(&cdng_menu_comp, d_comp, __ATOMIC_RELEASE);
        cdng_bcopy(&cdng_cfg, &disk, sizeof(cdng_cfg));
        __atomic_store_n(&cdng_boot_synced, 1u, __ATOMIC_RELEASE);
    }
}

/* Row 1: MID 154 (0x09a) RAW视频 (0=关, 1=开) */
uint32_t ap_cdng_menu_get_mode(void) {
    return __atomic_load_n(&cdng_menu_enabled, __ATOMIC_ACQUIRE) ? 1u : 0u;
}

void ap_cdng_menu_set_mode(uint32_t raw) {
    if (ap_cdng_is_recording())
        return;
    cdng_ensure_cfg_loaded_for_edit();
    uint32_t want_en  = (raw != 0u) ? 1u : 0u;
    uint32_t prev_en  = __atomic_load_n(&cdng_menu_enabled, __ATOMIC_ACQUIRE);
    uint32_t prev_res = __atomic_load_n(&cdng_menu_res, __ATOMIC_ACQUIRE);
    uint32_t was_touched = __atomic_exchange_n(&cdng_menu_user_touched, 1u, __ATOMIC_ACQ_REL);
    /* Backward compat: if a caller passes legacy v6.53 mode 2..8, also set matching res/fps */
    if (raw >= 2u && raw <= CDNG_MENU_MODE_MAX) {
        uint32_t lr = (raw == CDNG_MENU_MODE_35K_25P || raw == CDNG_MENU_MODE_35K_24P || raw == CDNG_MENU_MODE_35K_30P)
                          ? CDNG_RES_35K_OG : CDNG_RES_23K;
        uint32_t lf = CDNG_FPS_25P;
        if (raw == CDNG_MENU_MODE_23K_50P)                                       lf = CDNG_FPS_50P;
        else if (raw == CDNG_MENU_MODE_23K_24P || raw == CDNG_MENU_MODE_35K_24P) lf = CDNG_FPS_24P;
        else if (raw == CDNG_MENU_MODE_23K_30P || raw == CDNG_MENU_MODE_35K_30P) lf = CDNG_FPS_30P;
        else if (raw == CDNG_MENU_MODE_23K_60P)                                  lf = CDNG_FPS_60P;
        __atomic_store_n(&cdng_menu_res, lr, __ATOMIC_RELEASE);
        __atomic_store_n(&cdng_menu_fps,
                         cdng_clamp_fps_for_res_comp_tv(lf, lr, cdng_active_comp_id(), cdng_is_ntsc_live()),
                         __ATOMIC_RELEASE);
    } else if (was_touched && prev_en == want_en) {
        return;
    }
    __atomic_store_n(&cdng_menu_enabled, want_en, __ATOMIC_RELEASE);
    cdng_menu_persist_and_sync(prev_en, prev_res);
}

void ap_cdng_menu_commit(uint32_t alias) {
    if (alias == CDNG_MENU_ALIAS_OFF)     ap_cdng_menu_set_mode(0u);
    else if (alias == CDNG_MENU_ALIAS_ON) ap_cdng_menu_set_mode(1u);
}

/* Row 2: MID 32 (0x020) RAW视频分辨率 (0=2.3K, 1=3.5K OG, 2..5 RDC6 ONLY!) */
uint32_t ap_cdng_res_get(void) {
    return cdng_active_res_id();
}

void ap_cdng_res_set(uint32_t raw) {
    if (ap_cdng_is_recording())
        return;
    cdng_ensure_cfg_loaded_for_edit();
    uint32_t comp = cdng_active_comp_id();
    int is_ntsc   = cdng_is_ntsc_live();
    uint32_t want = cdng_clamp_res_for_comp_and_tv(raw, comp, is_ntsc);
    uint32_t prev_res = __atomic_load_n(&cdng_menu_res, __ATOMIC_ACQUIRE);
    uint32_t prev_fps = __atomic_load_n(&cdng_menu_fps, __ATOMIC_ACQUIRE);
    uint32_t base_fps = (prev_fps >= CDNG_FPS_24P && prev_fps <= CDNG_FPS_MAX)
                            ? prev_fps : cdng_default_fps_for_tv(is_ntsc);
    uint32_t want_fps = cdng_clamp_fps_for_res_comp_tv(base_fps, want, comp, is_ntsc);
    uint32_t was_touched = __atomic_exchange_n(&cdng_menu_user_touched, 1u, __ATOMIC_ACQ_REL);
    if (was_touched && prev_res == want && prev_fps == want_fps)
        return;
    __atomic_store_n(&cdng_menu_res, want, __ATOMIC_RELEASE);
    __atomic_store_n(&cdng_menu_fps, want_fps, __ATOMIC_RELEASE);
    cdng_menu_persist_and_sync(__atomic_load_n(&cdng_menu_enabled, __ATOMIC_ACQUIRE), prev_res);
}

void ap_cdng_res_commit(uint32_t alias) {
    if (ap_cdng_option_disabled_reason(alias) != 0u)
        return;
    if (alias == CDNG_RES_ALIAS_23K)          ap_cdng_res_set(CDNG_RES_23K);
    else if (alias == CDNG_RES_ALIAS_35K_OG)  ap_cdng_res_set(CDNG_RES_35K_OG);
    else if (alias == CDNG_RES_ALIAS_S35_46K) ap_cdng_res_set(CDNG_RES_S35_46K);
    else if (alias == CDNG_RES_ALIAS_58K_12X) ap_cdng_res_set(CDNG_RES_58K_12X);
    else if (alias == CDNG_RES_ALIAS_7K_FF)   ap_cdng_res_set(CDNG_RES_7K_FF);
    else if (alias == CDNG_RES_ALIAS_7K_OG)   ap_cdng_res_set(CDNG_RES_7K_OG);
}

/* Row 3: MID 30 (0x01e) RAW视频帧率 (1=24p, 2=25p, 3=30p, 4=50p, 5=60p; clamped per resolution!) */
uint32_t ap_cdng_fps_get(void) {
    return cdng_active_fps_id();
}

void ap_cdng_fps_set(uint32_t raw) {
    if (ap_cdng_is_recording())
        return;
    cdng_ensure_cfg_loaded_for_edit();
    int is_ntsc   = cdng_is_ntsc_live();
    uint32_t comp = cdng_active_comp_id();
    uint32_t res  = cdng_active_res_id();
    uint32_t base = (raw >= CDNG_FPS_24P && raw <= CDNG_FPS_MAX)
                        ? raw : cdng_default_fps_for_tv(is_ntsc);
    uint32_t want = cdng_clamp_fps_for_res_comp_tv(base, res, comp, is_ntsc);
    uint32_t prev_fps = __atomic_load_n(&cdng_menu_fps, __ATOMIC_ACQUIRE);
    uint32_t was_touched = __atomic_exchange_n(&cdng_menu_user_touched, 1u, __ATOMIC_ACQ_REL);
    if (was_touched && prev_fps == want)
        return;
    __atomic_store_n(&cdng_menu_fps, want, __ATOMIC_RELEASE);
    cdng_menu_persist_and_sync(__atomic_load_n(&cdng_menu_enabled, __ATOMIC_ACQUIRE), res);
}

void ap_cdng_fps_commit(uint32_t alias) {
    if (ap_cdng_option_disabled_reason(alias) != 0u)
        return;
    if (alias == CDNG_FPS_ALIAS_24P)      ap_cdng_fps_set(CDNG_FPS_24P);
    else if (alias == CDNG_FPS_ALIAS_25P) ap_cdng_fps_set(CDNG_FPS_25P);
    else if (alias == CDNG_FPS_ALIAS_30P) ap_cdng_fps_set(CDNG_FPS_30P);
    else if (alias == CDNG_FPS_ALIAS_50P) ap_cdng_fps_set(CDNG_FPS_50P);
    else if (alias == CDNG_FPS_ALIAS_60P) ap_cdng_fps_set(CDNG_FPS_60P);
}

/* Row 4: MID 72 (0x048) RAW压缩比 (0=无压缩 DNG, 2=RDC6压缩 SRAW; legacy 1 HW LLC removed in v6.64)
 * Auto-clamp rules (#382 / v6.70):
 *   - Switching RDC6 -> Uncomp while res >= 2 immediately clamps res -> CDNG_RES_35K_OG (1);
 *   - Switching RDC6 -> Uncomp while effective res == 3.5K OG and fps == 60p immediately clamps
 *     fps -> 30p (CDNG_FPS_30P), persists cdng_cfg.bin, and triggers carrier sync! */
uint32_t ap_cdng_comp_get(void) {
    return cdng_active_comp_id();
}

void ap_cdng_comp_set(uint32_t raw) {
    if (ap_cdng_is_recording())
        return;
    cdng_ensure_cfg_loaded_for_edit();
    uint32_t want     = (raw == CDNG_COMPRESS_RDC6) ? CDNG_COMPRESS_RDC6 : CDNG_COMPRESS_NONE;
    uint32_t prev     = __atomic_load_n(&cdng_menu_comp, __ATOMIC_ACQUIRE);
    uint32_t prev_res = __atomic_load_n(&cdng_menu_res, __ATOMIC_ACQUIRE);
    uint32_t prev_fps = __atomic_load_n(&cdng_menu_fps, __ATOMIC_ACQUIRE);
    int is_ntsc       = cdng_is_ntsc_live();
    uint32_t next_res = cdng_clamp_res_for_comp_and_tv(prev_res, want, is_ntsc);
    uint32_t base_fps = (prev_fps >= CDNG_FPS_24P && prev_fps <= CDNG_FPS_MAX)
                            ? prev_fps : cdng_default_fps_for_tv(is_ntsc);
    uint32_t next_fps = cdng_clamp_fps_for_res_comp_tv(base_fps, next_res, want, is_ntsc);
    uint32_t was_touched = __atomic_exchange_n(&cdng_menu_user_touched, 1u, __ATOMIC_ACQ_REL);
    if (was_touched && prev == want && next_res == prev_res && next_fps == prev_fps)
        return;
    __atomic_store_n(&cdng_menu_comp, want, __ATOMIC_RELEASE);
    uint32_t en = __atomic_load_n(&cdng_menu_enabled, __ATOMIC_ACQUIRE);
    if (next_res != prev_res || next_fps != prev_fps) {
        __atomic_store_n(&cdng_menu_res, next_res, __ATOMIC_RELEASE);
        __atomic_store_n(&cdng_menu_fps, next_fps, __ATOMIC_RELEASE);
        cdng_menu_persist_and_sync(en, prev_res);
        return;
    }
    if (cdng_cfg.magic != CDNG_CFG_MAGIC)
        cdng_cfg_defaults(&cdng_cfg);
    cdng_cfg_apply_4row(&cdng_cfg, en, next_res, next_fps, want);
    cdng_cfg.crc32 = cdng_crc32((const uint8_t *)&cdng_cfg + 16u, sizeof(cdng_cfg) - 16u);
    (void)cdng_write_atomic(cdng_cfg_tmp, cdng_cfg_path, cdng_setting_dir, &cdng_cfg, sizeof(cdng_cfg));
    cdng_publish_state();
}

void ap_cdng_comp_commit(uint32_t alias) {
    if (alias == CDNG_COMP_ALIAS_NONE)      ap_cdng_comp_set(CDNG_COMPRESS_NONE);
    else if (alias == CDNG_COMP_ALIAS_RDC6) ap_cdng_comp_set(CDNG_COMPRESS_RDC6);
}

int ap_cdng_menu_is_disabled(void) {
    if (og_sq_mode_active() || ap_cdng_is_recording()) return 1;
    return 0;
}

int ap_cdng_sub_menu_is_disabled(void) {
    if (og_sq_mode_active() || ap_cdng_is_recording()) return 1;
    if (__atomic_load_n(&cdng_menu_enabled, __ATOMIC_ACQUIRE) == 0u) return 1;
    return 0;
}

uint32_t ap_cdng_want_apsc_val(void) {
    return (ap_cdng_res_get() == CDNG_RES_S35_46K) ? 0u : 2u;
}

int ap_cdng_interlock_active(void) {
    if (__atomic_load_n(&cdng_menu_enabled, __ATOMIC_ACQUIRE) == 0u)
        return 0;
    /* #273 Layer 1 Item 4 + v6.82 C1: strictly gate on physical Normal Movie dial (!direct_rec && !S&Q)
     * so True S&Q menus/APS-C/REC are never interlocked when RAW Video == On! */
    if (g_still_movie_switch == 0u || g_direct_rec == 0u || og_sq_mode_active())
        return 0;
    return og_movie_dial_active() ? 1 : 0;
}

/* Bug A fix: STRICTLY require normal Movie dial (!Photo Direct REC!) */
int ap_cdng_should_block_stock_rec(void) {
    if (__atomic_load_n(&cdng_menu_enabled, __ATOMIC_ACQUIRE) == 0u)
        return 0;
    return cdng_normal_movie_live();
}

/* Bug A Layer 2 modal-lock immunity: NEVER drop MPR cmd 0x43/44/45 once prop 0x10ff is non-zero! */
int ap_cdng_should_block_mpr_rec_cmd(void) {
    if (g_rec_starting_10ff != 0u)
        return 0;
    return ap_cdng_should_block_stock_rec();
}

int ap_cdng_is_recording(void) {
    return (__atomic_load_n(&cdng_rec_active, __ATOMIC_ACQUIRE) ||
            __atomic_load_n(&cdng_rec_thread_alive, __ATOMIC_ACQUIRE)) ? 1 : 0;
}

int ap_cdng_on_rec_trigger(void) {
    if (!ap_cdng_should_block_stock_rec())
        return 0;

    uint64_t now = cdng_monotonic_ms();
    uint64_t prev = __atomic_load_n(&cdng_last_rec_trig_ms, __ATOMIC_ACQUIRE);
    if (now != 0u && prev != 0u && now >= prev && (now - prev) < CDNG_REC_DEBOUNCE_MS) {
        return 1;
    }
    if (now != 0u) {
        __atomic_store_n(&cdng_last_rec_trig_ms, now, __ATOMIC_RELEASE);
    }

    if (ap_cdng_is_recording()) {
        __atomic_store_n(&cdng_rec_stop_req, 1u, __ATOMIC_RELEASE);
        __atomic_store_n(&cdng_rec_state_val, CDNG_REC_STOPPING, __ATOMIC_RELEASE);
        __atomic_store_n(&cdng_ui_notify_pending, 1u, __ATOMIC_RELEASE);
        cdng_publish_state();
    } else {
        cdng_reap_exited_thread();
        if (__atomic_load_n(&cdng_rec_thread_alive, __ATOMIC_ACQUIRE) ||
            __atomic_load_n(&cdng_rec_active, __ATOMIC_ACQUIRE)) {
            return 1;
        }
        if (!__atomic_load_n(&cdng_cp_ready, __ATOMIC_ACQUIRE) ||
            __atomic_load_n(&cdng_suspended, __ATOMIC_ACQUIRE)) {
            __atomic_store_n(&cdng_last_errno, CDNG_EAGAIN, __ATOMIC_RELEASE);
            __atomic_store_n(&cdng_rec_state_val, CDNG_REC_ERROR, __ATOMIC_RELEASE);
            cdng_publish_state();
            return 1;
        }
        if (__atomic_load_n(&cdng_carrier_sync_pending, __ATOMIC_ACQUIRE) ||
            og_movie_adapter_busy() || og_mr_transition_busy()) {
            __atomic_store_n(&cdng_last_errno, CDNG_EAGAIN, __ATOMIC_RELEASE);
            cdng_publish_state();
            return 1;
        }
        if (!dlsym_plt(0, cdng_sym_pt_create)) {
            __atomic_store_n(&cdng_last_errno, CDNG_ENOENT, __ATOMIC_RELEASE);
            __atomic_store_n(&cdng_rec_state_val, CDNG_REC_ERROR, __ATOMIC_RELEASE);
            cdng_publish_state();
            return 1;
        }

        cdng_meta_capture_ui(1);

        __atomic_store_n(&cdng_stop_beep_sent, 0u, __ATOMIC_RELEASE);
        __atomic_store_n(&cdng_beep_pending, 0u, __ATOMIC_RELEASE);
        if (cdng_audio_signals_allowed()) {
            cdng_play_beep(CDNG_BEEP_ID_REC_START);
            uint64_t now_us = cdng_monotonic_us();
            __atomic_store_n(&cdng_beep_gate_us,
                             (now_us != 0u) ? (now_us + (uint64_t)CDNG_BEEP_PREROLL_US) : 0u,
                             __ATOMIC_RELEASE);
        } else {
            __atomic_store_n(&cdng_beep_gate_us, 0u, __ATOMIC_RELEASE);
        }

        if (cdng_rec_start_thread()) {
            __atomic_store_n(&cdng_ui_notify_pending, 1u, __ATOMIC_RELEASE);
        } else {
            __atomic_store_n(&cdng_beep_gate_us, 0u, __ATOMIC_RELEASE);
        }
    }
    return 1;
}

static void cdng_mid38_fps_target(uint32_t fps_id, uint32_t *out_raw, uint32_t *out_alias) {
    if (fps_id == CDNG_FPS_60P)      { *out_raw = 0u; *out_alias = CDNG_ALIAS_S4K_60P; }
    else if (fps_id == CDNG_FPS_50P) { *out_raw = 1u; *out_alias = CDNG_ALIAS_S4K_50P; }
    else if (fps_id == CDNG_FPS_30P) { *out_raw = 2u; *out_alias = CDNG_ALIAS_S4K_30P; }
    else if (fps_id == CDNG_FPS_24P) { *out_raw = 4u; *out_alias = CDNG_ALIAS_S4K_24P; }
    else                             { *out_raw = 3u; *out_alias = CDNG_ALIAS_S4K_25P; }
}

static void cdng_mid39_fps_target(uint32_t fps_id, uint32_t *out_raw, uint32_t *out_alias) {
    if (fps_id == CDNG_FPS_60P)      { *out_raw = 0u; *out_alias = CDNG_ALIAS_SHD_60P; }
    else if (fps_id == CDNG_FPS_50P) { *out_raw = 1u; *out_alias = CDNG_ALIAS_SHD_50P; }
    else if (fps_id == CDNG_FPS_30P) { *out_raw = 2u; *out_alias = CDNG_ALIAS_SHD_30P; }
    else if (fps_id == CDNG_FPS_24P) { *out_raw = 4u; *out_alias = CDNG_ALIAS_SHD_24P; }
    else                             { *out_raw = 3u; *out_alias = CDNG_ALIAS_SHD_25P; }
}

/* Non-blocking carrier enforcer for ALL 6 resolutions & per-resolution FPS guards (#382):
 *   - 0: 2.3K 16:9     : Proxy OFF -> XAVC S HD (138u) -> APS-C OFF (0x27b) -> MID 39 (60/50/30/25/24p)
 *   - 1: 3.5K OG 3:2   : Proxy OFF -> (if !OG_35K_S_OG: break HAITA -> APS-C OFF -> 5644u) -> MID 38
 *   - 2: S35 4.6K 16:9 : Proxy OFF -> XAVC S 4K (137u) -> APS-C ON (0x279) -> MID 38 (60/50/30/25/24p)
 *   - 3: 5.8K 1.2x     : Proxy OFF -> (if !OG_58K_HS_4K: break HAITA -> APS-C OFF -> 5650u, PAL 50p)
 *   - 4: 7K FF 16:9    : Proxy OFF -> XAVC S 4K (137u) -> MID 38 (24/25/30p) -> APS-C OFF (0x27b)
 *   - 5: 7K 3:2 OG     : Proxy OFF -> (if !OG_4K_32: break HAITA -> APS-C OFF -> 5641u) -> MID 38 (24/25p) */
static int cdng_break_haita_before_og(int is_ntsc) {
    const volatile uint32_t *fmt_p  = native_format_get();
    const volatile uint32_t *fps_p  = native_frame_get();
    const volatile uint32_t *apsc_p = native_apsc_get();
    if (fmt_p && *fmt_p == CDNG_RAW_XAVC_S_4K && fps_p && *fps_p <= 1u) {
        native_s4k_frame_set(is_ntsc ? 2u : 3u);
        stock_shd_frame_commit(is_ntsc ? CDNG_ALIAS_S4K_30P : CDNG_ALIAS_S4K_25P);
        cdng_carrier_wait_ticks = 5u;
        return 1;
    }
    if (apsc_p && *apsc_p != 2u && fmt_p && *fmt_p != CDNG_RAW_XAVC_S_HD && *fmt_p != CDNG_RAW_XAVC_S_4K) {
        (void)og_native_menu_commit(CDNG_ALIAS_XAVC_S_HD);
        cdng_carrier_wait_ticks = 15u;
        return 1;
    }
    if (apsc_p && *apsc_p != 2u) {
        stock_apsc_commit(CDNG_ALIAS_APSC_OFF);
        cdng_carrier_wait_ticks = 5u;
        return 1;
    }
    return 0;
}

extern void ap_lut_replay_after_switch(void);

static void cdng_carrier_enforce_step(void) {
    if (!__atomic_load_n(&cdng_carrier_sync_pending, __ATOMIC_ACQUIRE))
        return;
    if (__atomic_load_n(&cdng_menu_enabled, __ATOMIC_ACQUIRE) == 0u || !cdng_normal_movie_live()) {
        __atomic_store_n(&cdng_carrier_sync_pending, 0u, __ATOMIC_RELEASE);
        return;
    }
    int is_ntsc     = cdng_is_ntsc_live();
    uint32_t comp   = cdng_active_comp_id();
    uint32_t res_id = cdng_clamp_res_for_comp_and_tv(__atomic_load_n(&cdng_menu_res, __ATOMIC_ACQUIRE),
                                                     comp, is_ntsc);
    __atomic_store_n(&cdng_menu_res, res_id, __ATOMIC_RELEASE);
    uint32_t fps_id = cdng_active_fps_id();
    __atomic_store_n(&cdng_menu_fps, fps_id, __ATOMIC_RELEASE);

    if (cdng_carrier_wait_ticks > 0u) {
        cdng_carrier_wait_ticks--;
        return;
    }
    if (og_movie_adapter_busy() || og_mr_transition_busy()) {
        cdng_carrier_wait_ticks = 5u;
        return;
    }

    uint32_t steps = ++cdng_carrier_step_cnt;
    if (steps <= CDNG_CARRIER_MAX_STEPS) {
        /* 1. Force Proxy OFF if currently ON (*native_proxy_get() == 0) */
        const volatile uint32_t *pr = native_proxy_get();
        if (pr && *pr == 0u) {
            stock_proxy_commit(CDNG_ALIAS_PROXY_OFF);
            cdng_carrier_wait_ticks = 5u;
            return;
        }

        if (res_id == CDNG_RES_35K_OG) {
            if (og_movie_adapter_active_mode() != CDNG_OG_MODE_35K_S_OG ||
                og_r358_ff_active() != 0) {
                if (cdng_break_haita_before_og(is_ntsc)) return;
                (void)og_native_menu_commit(CDNG_ALIAS_35K_S_OG);
                cdng_carrier_wait_ticks = 15u;
                return;
            }
            const volatile uint32_t *fps_p = native_frame_get();
            uint32_t want_fps = 3u, want_al = CDNG_ALIAS_S4K_25P;
            cdng_mid38_fps_target(fps_id, &want_fps, &want_al);
            uint32_t cur_fps = fps_p ? *fps_p : want_fps;
            if (cur_fps != want_fps) {
                native_s4k_frame_set(want_fps);
                stock_shd_frame_commit(want_al);
                cdng_carrier_wait_ticks = 5u;
                return;
            }
        } else if (res_id == CDNG_RES_S35_46K) {
            const volatile uint32_t *fmt_p = native_format_get();
            if (!fmt_p || *fmt_p != CDNG_RAW_XAVC_S_4K ||
                og_movie_adapter_active_mode() != 0u || og_r358_ff_active() != 0) {
                (void)og_native_menu_commit(CDNG_ALIAS_XAVC_S_4K);
                cdng_carrier_wait_ticks = 15u;
                return;
            }
            const volatile uint32_t *apsc_p = native_apsc_get();
            if (apsc_p && *apsc_p != 0u) {
                stock_apsc_commit(CDNG_ALIAS_APSC_ON);
                cdng_carrier_wait_ticks = 5u;
                return;
            }
            const volatile uint32_t *fps_p = native_frame_get();
            uint32_t want_fps = 3u, want_al = CDNG_ALIAS_S4K_25P;
            cdng_mid38_fps_target(fps_id, &want_fps, &want_al);
            uint32_t cur_fps = fps_p ? *fps_p : want_fps;
            if (cur_fps != want_fps) {
                native_s4k_frame_set(want_fps);
                stock_shd_frame_commit(want_al);
                cdng_carrier_wait_ticks = 5u;
                return;
            }
        } else if (res_id == CDNG_RES_58K_12X) {
            if (og_movie_adapter_active_mode() != CDNG_OG_MODE_58K_HS_4K ||
                og_r358_ff_active() != 0) {
                if (cdng_break_haita_before_og(is_ntsc)) return;
                (void)og_native_menu_commit(CDNG_ALIAS_58K_HS_4K);
                cdng_carrier_wait_ticks = 15u;
                return;
            }
        } else if (res_id == CDNG_RES_7K_FF) {
            const volatile uint32_t *fmt_p = native_format_get();
            if (!fmt_p || *fmt_p != CDNG_RAW_XAVC_S_4K ||
                og_movie_adapter_active_mode() != 0u || og_r358_ff_active() != 0) {
                (void)og_native_menu_commit(CDNG_ALIAS_XAVC_S_4K);
                cdng_carrier_wait_ticks = 15u;
                return;
            }
            /* Set MID 38 (24/25/30p) BEFORE APS-C OFF so HAITA never rejects OFF from 4K 50/60p! */
            const volatile uint32_t *fps_p = native_frame_get();
            uint32_t want_fps = 3u, want_al = CDNG_ALIAS_S4K_25P;
            cdng_mid38_fps_target(fps_id, &want_fps, &want_al);
            uint32_t cur_fps = fps_p ? *fps_p : want_fps;
            if (cur_fps != want_fps) {
                native_s4k_frame_set(want_fps);
                stock_shd_frame_commit(want_al);
                cdng_carrier_wait_ticks = 5u;
                return;
            }
            const volatile uint32_t *apsc_p = native_apsc_get();
            if (apsc_p && *apsc_p != 2u) {
                stock_apsc_commit(CDNG_ALIAS_APSC_OFF);
                cdng_carrier_wait_ticks = 5u;
                return;
            }
        } else if (res_id == CDNG_RES_7K_OG) {
            if (og_movie_adapter_active_mode() != CDNG_OG_MODE_4K_32 ||
                og_r358_ff_active() != 0) {
                if (cdng_break_haita_before_og(is_ntsc)) return;
                (void)og_native_menu_commit(CDNG_ALIAS_4K_32);
                cdng_carrier_wait_ticks = 15u;
                return;
            }
            const volatile uint32_t *fps_p = native_frame_get();
            uint32_t want_fps = 3u, want_al = CDNG_ALIAS_S4K_25P;
            cdng_mid38_fps_target(fps_id, &want_fps, &want_al);
            uint32_t cur_fps = fps_p ? *fps_p : want_fps;
            if (cur_fps != want_fps) {
                native_s4k_frame_set(want_fps);
                stock_shd_frame_commit(want_al);
                cdng_carrier_wait_ticks = 5u;
                return;
            }
        } else {
            /* 2.3K 16:9 (0x0b20/0x0bc0): XAVC S HD (138u) -> APS-C OFF (0x27b) -> MID 39 */
            const volatile uint32_t *fmt_p = native_format_get();
            if (!fmt_p || *fmt_p != CDNG_RAW_XAVC_S_HD ||
                og_movie_adapter_active_mode() != 0u || og_r358_ff_active() != 0) {
                (void)og_native_menu_commit(CDNG_ALIAS_XAVC_S_HD);
                cdng_carrier_wait_ticks = 15u;
                return;
            }
            const volatile uint32_t *apsc_p = native_apsc_get();
            if (apsc_p && *apsc_p != 2u) {
                stock_apsc_commit(CDNG_ALIAS_APSC_OFF);
                cdng_carrier_wait_ticks = 5u;
                return;
            }
            const volatile uint32_t *fps_p = native_shd_frame_get();
            uint32_t want_fps = 3u, want_al = CDNG_ALIAS_SHD_25P;
            cdng_mid39_fps_target(fps_id, &want_fps, &want_al);
            uint32_t cur_fps = fps_p ? *fps_p : want_fps;
            if (cur_fps != want_fps) {
                native_shd_frame_set(want_fps);
                stock_shd_frame_commit(want_al);
                cdng_carrier_wait_ticks = 5u;
                return;
            }
        }
    }

    if (__atomic_load_n(&cdng_cp_armed_live, __ATOMIC_ACQUIRE) && !ap_cdng_is_recording()) {
        if (!cdng_disarm_cp_only()) {
            cdng_carrier_wait_ticks = 25u;
            return;
        }
    }
    cdng_cfg_apply_4row(&cdng_cfg, 1u, res_id, fps_id, comp);
    cdng_cfg.crc32 = cdng_crc32((const uint8_t *)&cdng_cfg + 16u, sizeof(cdng_cfg) - 16u);
    __atomic_store_n(&cdng_carrier_synced_sig, cdng_carrier_sig(res_id, fps_id), __ATOMIC_RELEASE);
    __atomic_store_n(&cdng_carrier_sync_pending, 0u, __ATOMIC_RELEASE);
    (void)cdng_write_atomic(cdng_cfg_tmp, cdng_cfg_path, cdng_setting_dir, &cdng_cfg, sizeof(cdng_cfg));
    cdng_publish_state();
    ap_lut_replay_after_switch();
}

/* ============================================================================
 * 5. Public Lifecycle & Control API (wired into mainline tick & STR hooks)
 * ============================================================================ */
void ap_cdng_enable(void) {
    if (cdng_cfg.magic != CDNG_CFG_MAGIC)
        cdng_cfg_defaults(&cdng_cfg);
    __atomic_store_n(&cdng_ap_enabled, 1u, __ATOMIC_RELEASE);
}

void ap_cdng_on_power_on(void) {
    __atomic_store_n(&cdng_cp_ready_deferred, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&cdng_suspended, 1u, __ATOMIC_RELEASE);
    __atomic_store_n(&cdng_cp_ready, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&cdng_cp_armed_live, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&cdng_cp_armed_mode, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&cdng_cp_armed_memid, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&cdng_cp_armed_high_fr, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&cdng_carrier_synced_sig, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&cdng_carrier_sync_pending, 0u, __ATOMIC_RELEASE);
    cdng_carrier_wait_ticks = 0u;
    __atomic_store_n(&cdng_reapply_delay, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&cdng_reapply_pending, 1u, __ATOMIC_RELEASE);
    __atomic_store_n(&cdng_wring_abort, 1u, __ATOMIC_RELEASE);
    if (__atomic_load_n(&cdng_writer_created, __ATOMIC_ACQUIRE)) {
        cdng_futex_wake_one(&cdng_wring_head);
    }
    __atomic_store_n(&cdng_stop_beep_sent, 1u, __ATOMIC_RELEASE);
    __atomic_store_n(&cdng_beep_pending, 0u, __ATOMIC_RELEASE);
    cdng_audio_request_stop();
    if (__atomic_load_n(&cdng_rec_thread_alive, __ATOMIC_ACQUIRE) ||
        __atomic_load_n(&cdng_rec_active, __ATOMIC_ACQUIRE) ||
        cdng_ap_phys || cdng_wring_base || cdng_sraw_buf_base ||
        cdng_pcie_boosted || cdng_fsys_pg_drv || cdng_fsys_mrec_drv ||
        cdng_irq216_saved_ok || cdng_usb_kthread_pid) {
        cdng_stop_worker_bounded(0, CDNG_REC_POWEROFF_WAIT_MS);
        __atomic_store_n(&cdng_rec_active, 0u, __ATOMIC_RELEASE);
        if (!__atomic_load_n(&cdng_rec_thread_alive, __ATOMIC_ACQUIRE)) {
            cdng_fsys_fast_exit();
            cdng_usb_ssd_perf_restore();
            cdng_usb_ssd_set_rec_busy(0);
            cdng_usb_ssd_session = 0u;
            __atomic_store_n(&cdng_clip_dir_is_fresh, 0u, __ATOMIC_RELEASE);
            cdng_wring_free();
            cdng_sraw_buf_free();
            cdng_audio_ring_free();
            cdng_gyro_ring_free();
            cdng_dma_release();
            cdng_pcie_restore_speed();
        }
    }
    cdng_psave_set(0);
}

void ap_cdng_on_cp_ready(void) {
    /* H6 fix: If Power-Off-Cancel arrives while previous REC worker is still tearing down,
     * defer cp_ready/unsuspend until ap_cdng_poll() reaps the exited worker thread! */
    if (__atomic_load_n(&cdng_rec_thread_alive, __ATOMIC_ACQUIRE) != 0u) {
        __atomic_store_n(&cdng_cp_ready_deferred, 1u, __ATOMIC_RELEASE);
        return;
    }
    __atomic_store_n(&cdng_cp_ready_deferred, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&cdng_suspended, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&cdng_cp_ready, 1u, __ATOMIC_RELEASE);
    __atomic_store_n(&cdng_reapply_pending, 1u, __ATOMIC_RELEASE);
    __atomic_store_n(&cdng_reapply_delay, 10u, __ATOMIC_RELEASE);
}

void ap_cdng_on_cp_alive(void) {
    if (!__atomic_load_n(&cdng_cp_ready, __ATOMIC_ACQUIRE) &&
        !__atomic_load_n(&cdng_suspended, __ATOMIC_ACQUIRE)) {
        ap_cdng_on_cp_ready();
    }
}

extern int  ap_tmpfs_req_should_probe(void);
extern void ap_tmpfs_req_mark_handled(void);

#define CDNG_PRE_MR_DEBOUNCE_TICKS 11u /* >= 200 ms @ 50 Hz (10 full ticks past Sony's 130-160 ms pre-MR window) */

int ap_cdng_carrier_sync_pending(void) {
    return __atomic_load_n(&cdng_carrier_sync_pending, __ATOMIC_ACQUIRE) ? 1 : 0;
}

int ap_cdng_is_enabled(void) {
    return (__atomic_load_n(&cdng_ap_enabled, __ATOMIC_ACQUIRE) != 0u) ? 1 : 0;
}

int ap_cdng_is_idle(void) {
    if (!__atomic_load_n(&cdng_ap_enabled, __ATOMIC_ACQUIRE))
        return 1;
    if (__atomic_load_n(&cdng_cp_ready_deferred, __ATOMIC_ACQUIRE) != 0u)
        return 0;
    if (__atomic_load_n(&cdng_suspended, __ATOMIC_ACQUIRE))
        return 1;
    if (ap_cdng_is_recording())
        return 0;
    if (!__atomic_load_n(&cdng_cp_ready, __ATOMIC_ACQUIRE))
        return 0;
    if (!cdng_boot_synced ||
        __atomic_load_n(&cdng_reapply_pending, __ATOMIC_ACQUIRE) != 0u ||
        __atomic_load_n(&cdng_reapply_delay, __ATOMIC_ACQUIRE) != 0u ||
        __atomic_load_n(&cdng_ui_notify_pending, __ATOMIC_ACQUIRE) != 0u ||
        __atomic_load_n(&cdng_beep_pending, __ATOMIC_ACQUIRE) != 0u ||
        __atomic_load_n(&cdng_disarm_pending, __ATOMIC_ACQUIRE) != 0u ||
        cdng_prev_is_pending() ||
        __atomic_load_n(&cdng_carrier_sync_pending, __ATOMIC_ACQUIRE) != 0u)
        return 0;
    return 1;
}

int ap_cdng_set_mode(uint32_t mode, uint32_t memid_override) {
    if (mode > CDNG_MODE_ARM_RAW15 || memid_override > 0xFFFFu)
        return 0;
    if (cdng_cfg.magic != CDNG_CFG_MAGIC)
        cdng_cfg_defaults(&cdng_cfg);
    cdng_cfg_file_t next;
    cdng_bcopy(&next, &cdng_cfg, sizeof(next));
    next.mode           = (uint8_t)mode;
    next.memid_override = (uint16_t)memid_override;
    if (mode == CDNG_MODE_OFF) {
        next.flags &= (uint8_t)(~(CDNG_CFG_FLAG_MENU_ON | CDNG_CFG_FLAG_MODE_MSK | CDNG_CFG_FLAG_V4_MSK));
        __atomic_store_n(&cdng_menu_enabled, 0u, __ATOMIC_RELEASE);
    }
    next.crc32 = cdng_crc32((const uint8_t *)&next + 16u, sizeof(next) - 16u);
    if (!cdng_validate_cfg(&next)) return 0;
    if ((mode == CDNG_MODE_OFF) ? !cdng_disarm_cp_only() : !cdng_push_cfg_to_cp(&next)) return 0;
    cdng_bcopy(&cdng_cfg, &next, sizeof(cdng_cfg));
    (void)cdng_write_atomic(cdng_cfg_tmp, cdng_cfg_path, cdng_setting_dir, &cdng_cfg, sizeof(cdng_cfg));
    cdng_publish_state();
    return 1;
}

int ap_cdng_rec_start(uint32_t slot, uint32_t bit_shift, uint32_t passive_only) {
    if (slot > 1u || bit_shift > 4u) return 0;
    if (cdng_cfg.magic != CDNG_CFG_MAGIC)
        cdng_cfg_defaults(&cdng_cfg);
    if (!cdng_dma_acquire()) return 0;
    uint32_t ow = cdng_cfg.out_width ? cdng_cfg.out_width : CDNG_OUT_W_23K;
    uint32_t oh = cdng_cfg.out_height ? cdng_cfg.out_height : CDNG_OUT_H_23K;
    if (!cdng_wring_alloc(ow, oh, CDNG_COMPRESS_NONE, 1u)) {
        cdng_dma_release();
        return 0;
    }
    cdng_diag_wring_slots   = (uint8_t)(cdng_wring_slots & 0xFFu);
    cdng_diag_dng_pin_used  = 0u;
    cdng_last_gyro_drain_us = 0u;

    cdng_active_slot     = (uint8_t)slot;
    cdng_cfg.bit_shift   = (uint8_t)bit_shift;
    cdng_cfg.flags      |= CDNG_CFG_FLAG_V2_SHIFT;
    cdng_session_compress = CDNG_COMPRESS_NONE;
    cdng_psave_set(1);
    cdng_usb_ssd_set_rec_busy(1);
    uint32_t want_mode   = passive_only ? CDNG_MODE_PASSIVE_TAP : CDNG_MODE_ARM_RAW15;
    if (!ap_cdng_set_mode(want_mode, cdng_cfg.memid_override)) {
        cdng_usb_ssd_set_rec_busy(0);
        cdng_psave_set(0);
        cdng_wring_free();
        cdng_dma_release();
        return 0;
    }

    __atomic_store_n(&cdng_frames_written, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&cdng_frames_dropped, 0u, __ATOMIC_RELEASE);
    cdng_enqueued_frames      = 0u;
    cdng_wring_stall_head_seq = 0u;
    cdng_capture_retry_now    = 0u;
    cdng_diag_fence_discards  = 0u;
    cdng_last_frame_seq       = cdng_read_cp_head_seq();
    __atomic_store_n(&cdng_dma_errors, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&cdng_io_errors, 0u, __ATOMIC_RELEASE);
    cdng_dma_us_sum      = 0u; cdng_dma_us_cnt   = 0u;
    cdng_pack_us_sum     = 0u; cdng_pack_us_cnt  = 0u;
    cdng_write_us_sum    = 0u; cdng_write_us_cnt = 0u;
    __atomic_store_n(&cdng_last_errno, 0, __ATOMIC_RELEASE);
    cdng_diag_pg_used    = 0u;
    cdng_meta_capture_ui(1);
    cdng_tc_begin_session();
    (void)cdng_ensure_clip_dirs(cdng_active_slot, &cdng_clip_idx);
    __atomic_store_n(&cdng_rec_active, 1u, __ATOMIC_RELEASE);
    __atomic_store_n(&cdng_rec_state_val, CDNG_REC_ACTIVE, __ATOMIC_RELEASE);
    cdng_publish_state();
    return 1;
}

int ap_cdng_rec_stop(void) {
    int had_worker = (__atomic_load_n(&cdng_rec_thread_alive, __ATOMIC_ACQUIRE) ||
                      __atomic_load_n(&cdng_rec_thread_created, __ATOMIC_ACQUIRE)) ? 1 : 0;
    if (had_worker) {
        cdng_stop_worker_bounded(1, CDNG_REC_STOP_WAIT_MS);
    }
    uint32_t fw = __atomic_load_n(&cdng_frames_written, __ATOMIC_ACQUIRE);
    __atomic_store_n(&cdng_rec_active, 0u, __ATOMIC_RELEASE);
    (void)ap_cdng_set_mode(CDNG_MODE_OFF, 0u);
    if (!__atomic_load_n(&cdng_rec_thread_alive, __ATOMIC_ACQUIRE)) {
        cdng_fsys_fast_exit();
        cdng_usb_ssd_perf_restore();
        cdng_usb_ssd_set_rec_busy(0);
        cdng_usb_ssd_session = 0u;
        __atomic_store_n(&cdng_clip_dir_is_fresh, 0u, __ATOMIC_RELEASE);
        cdng_wring_free();
        cdng_sraw_buf_free();
        cdng_gyro_ring_free();
        cdng_dma_release();
        cdng_pcie_restore_speed();
    }
    cdng_psave_set(0);
    __atomic_store_n(&cdng_rec_state_val, CDNG_REC_IDLE, __ATOMIC_RELEASE);
    if (!had_worker && fw > 0u) {
        cdng_last_finished_clip_idx = cdng_clip_idx;
        cdng_last_finished_slot     = cdng_active_slot;
        cdng_has_finished_clip      = 1u;
        cdng_clip_idx++;
    }
    cdng_publish_state();
    return 1;
}

void ap_cdng_poll(void) {
    if (!__atomic_load_n(&cdng_ap_enabled, __ATOMIC_ACQUIRE))
        return;
    if (__atomic_exchange_n(&cdng_ap_busy, 1u, __ATOMIC_ACQ_REL) != 0u)
        return;

    cdng_reap_exited_thread();

    /* H6 fix: Complete deferred Power-Off-Cancel cp_ready strictly AFTER worker exit & reap! */
    if (__atomic_load_n(&cdng_cp_ready_deferred, __ATOMIC_ACQUIRE) != 0u &&
        !__atomic_load_n(&cdng_rec_thread_alive, __ATOMIC_ACQUIRE)) {
        __atomic_store_n(&cdng_cp_ready_deferred, 0u, __ATOMIC_RELEASE);
        __atomic_store_n(&cdng_suspended, 0u, __ATOMIC_RELEASE);
        __atomic_store_n(&cdng_cp_ready, 1u, __ATOMIC_RELEASE);
        __atomic_store_n(&cdng_reapply_pending, 1u, __ATOMIC_RELEASE);
        __atomic_store_n(&cdng_reapply_delay, 10u, __ATOMIC_RELEASE);
    }

    if (__atomic_exchange_n(&cdng_ui_notify_pending, 0u, __ATOMIC_ACQ_REL)) {
        native_prop_ui_notify(CDNG_PROP_EXT_REC_EMPHASIS);
        native_prop_ui_notify(CDNG_PROP_MOVIE_FILE_FORMAT);
        native_prop_ui_notify(CDNG_PROP_MOVIE_REC_TIME);
        native_prop_ui_notify(CDNG_PROP_MOVIE_REC_TIME_HMS);
    }
    if (ap_cdng_is_recording()) {
        uint32_t sec_p1 = ap_cdng_get_elapsed_sec() + 1u;
        if (sec_p1 != cdng_last_ui_sec_plus1) {
            cdng_last_ui_sec_plus1 = sec_p1;
            native_prop_ui_notify(CDNG_PROP_MOVIE_REC_TIME);
            native_prop_ui_notify(CDNG_PROP_MOVIE_REC_TIME_HMS);
            cdng_publish_state();
        }
        if ((++cdng_meta_poll_div & 1u) == 0u) {
            cdng_meta_capture_ui(0);
        }
    } else {
        cdng_meta_poll_div = 0u;
        if (cdng_last_ui_sec_plus1 != 0u) {
            cdng_last_ui_sec_plus1 = 0u;
            native_prop_ui_notify(CDNG_PROP_MOVIE_REC_TIME);
            native_prop_ui_notify(CDNG_PROP_MOVIE_REC_TIME_HMS);
        }
    }

    if (!__atomic_load_n(&cdng_cp_ready, __ATOMIC_ACQUIRE)) {
        __atomic_store_n(&cdng_ap_busy, 0u, __ATOMIC_RELEASE);
        return;
    }
    {
        uint32_t bp = __atomic_exchange_n(&cdng_beep_pending, 0u, __ATOMIC_ACQ_REL);
        if (bp != 0u) {
            cdng_play_beep(bp);
        }
    }
    uint32_t delay = __atomic_load_n(&cdng_reapply_delay, __ATOMIC_ACQUIRE);
    if (delay > 0u) {
        __atomic_store_n(&cdng_reapply_delay, delay - 1u, __ATOMIC_RELEASE);
        __atomic_store_n(&cdng_ap_busy, 0u, __ATOMIC_RELEASE);
        return;
    }

    int live_movie = cdng_normal_movie_live();

    /* 1. One-time boot sync OR STR-wake reapply (migrates v6.50..v6.53 cfg & remaps NTSC<->PAL) */
    if (!cdng_boot_synced) {
        if (__atomic_load_n(&cdng_menu_user_touched, __ATOMIC_ACQUIRE)) {
            cdng_boot_synced = 1u;
            __atomic_store_n(&cdng_reapply_pending, 0u, __ATOMIC_RELEASE);
        } else {
            cdng_cfg_file_t disk;
            if (cdng_read_exact(cdng_cfg_path, &disk, sizeof(disk)) && cdng_validate_cfg(&disk)) {
                int need_persist = 0;
                if ((disk.flags & CDNG_CFG_FLAG_V2_SHIFT) == 0u) {
                    disk.bit_shift = 2u;
                    disk.flags    |= CDNG_CFG_FLAG_V2_SHIFT;
                    if (disk.out_width == 1920u && disk.out_height == 1080u) {
                        disk.out_width  = CDNG_OUT_W_23K;
                        disk.out_height = CDNG_OUT_H_23K;
                    }
                    need_persist = 1;
                }
                /* v6.58 boot migration/auto-heal:
                 *   - Persisted res_id >= 2 with comp != RDC6 (e.g. v6.56 S35 4.6K) -> clamp to 3.5K OG (1)
                 *   - Persisted 5.8K in NTSC -> clamp to 3.5K OG (1); clamp FPS for res+TV
                 *   - H8 fix: preserve explicit target_slot (no longer hard-forced back to 0)! */
                uint32_t d_en = 0u, d_res = 0u, d_fps = 0u, d_comp = 0u;
                cdng_cfg_decode_4row(&disk, &d_en, &d_res, &d_fps, &d_comp);
                uint32_t remapped_fps = cdng_clamp_fps_for_res_comp_tv(d_fps, d_res, d_comp, cdng_is_ntsc_live());
                if (d_res != (uint32_t)disk.res_id || remapped_fps != (uint32_t)disk.fps_id ||
                    d_comp != (uint32_t)disk.compress_mode) {
                    need_persist = 1;
                }
                __atomic_store_n(&cdng_menu_enabled, d_en, __ATOMIC_RELEASE);
                __atomic_store_n(&cdng_menu_res, d_res, __ATOMIC_RELEASE);
                __atomic_store_n(&cdng_menu_fps, remapped_fps, __ATOMIC_RELEASE);
                __atomic_store_n(&cdng_menu_comp, d_comp, __ATOMIC_RELEASE);
                if (d_en != 0u) {
                    cdng_cfg_apply_4row(&disk, d_en, d_res, remapped_fps, d_comp);
                    disk.crc32 = cdng_crc32((const uint8_t *)&disk + 16u, sizeof(disk) - 16u);
                    cdng_bcopy(&cdng_cfg, &disk, sizeof(cdng_cfg));
                    if (need_persist) {
                        (void)cdng_write_atomic(cdng_cfg_tmp, cdng_cfg_path, cdng_setting_dir, &cdng_cfg, sizeof(cdng_cfg));
                    }
                    cdng_boot_synced = 1u;
                    __atomic_store_n(&cdng_reapply_pending, 0u, __ATOMIC_RELEASE);
                    if (live_movie) {
                        __atomic_store_n(&cdng_carrier_synced_sig, 0u, __ATOMIC_RELEASE);
                        __atomic_store_n(&cdng_carrier_step_cnt, 0u, __ATOMIC_RELEASE);
                        __atomic_store_n(&cdng_carrier_sync_pending, 1u, __ATOMIC_RELEASE);
                    }
                } else if (disk.mode == CDNG_MODE_OFF || cdng_push_cfg_to_cp(&disk)) {
                    if (need_persist) {
                        uint8_t saved_mode = disk.mode;
                        cdng_cfg_apply_4row(&disk, 0u, d_res, remapped_fps, d_comp);
                        disk.mode = saved_mode;
                        disk.crc32 = cdng_crc32((const uint8_t *)&disk + 16u, sizeof(disk) - 16u);
                        (void)cdng_write_atomic(cdng_cfg_tmp, cdng_cfg_path, cdng_setting_dir, &disk, sizeof(disk));
                    }
                    cdng_bcopy(&cdng_cfg, &disk, sizeof(cdng_cfg));
                    cdng_boot_synced = 1u;
                    __atomic_store_n(&cdng_reapply_pending, 0u, __ATOMIC_RELEASE);
                } else {
                    __atomic_store_n(&cdng_reapply_delay, 25u, __ATOMIC_RELEASE);
                }
            } else {
                cdng_cfg_defaults(&cdng_cfg);
                uint32_t def_fps = cdng_default_fps_for_tv(cdng_is_ntsc_live());
                __atomic_store_n(&cdng_menu_fps, def_fps, __ATOMIC_RELEASE);
                cdng_cfg.fps_id   = (uint8_t)def_fps;
                cdng_cfg.fps_code = cdng_fps_id_to_code(def_fps);
                cdng_boot_synced = 1u;
                __atomic_store_n(&cdng_reapply_pending, 0u, __ATOMIC_RELEASE);
            }
        }
    } else if (__atomic_exchange_n(&cdng_reapply_pending, 0u, __ATOMIC_ACQ_REL)) {
        if (__atomic_load_n(&cdng_menu_enabled, __ATOMIC_ACQUIRE) != 0u) {
            if (live_movie) {
                __atomic_store_n(&cdng_carrier_synced_sig, 0u, __ATOMIC_RELEASE);
                __atomic_store_n(&cdng_carrier_step_cnt, 0u, __ATOMIC_RELEASE);
                __atomic_store_n(&cdng_carrier_sync_pending, 1u, __ATOMIC_RELEASE);
            }
        } else if (cdng_cfg.magic == CDNG_CFG_MAGIC && cdng_cfg.mode != CDNG_MODE_OFF) {
            if (!cdng_push_cfg_to_cp(&cdng_cfg)) {
                __atomic_store_n(&cdng_reapply_pending, 1u, __ATOMIC_RELEASE);
                __atomic_store_n(&cdng_reapply_delay, 25u, __ATOMIC_RELEASE);
            }
        }
    }

    /* 1b. Handle RAW视频 -> 关 disarm + clean 3.5K OG exit & Movie entry/exit */
    uint32_t cur_en = __atomic_load_n(&cdng_menu_enabled, __ATOMIC_ACQUIRE);
    if (__atomic_load_n(&cdng_disarm_pending, __ATOMIC_ACQUIRE)) {
        if (!__atomic_load_n(&cdng_rec_thread_alive, __ATOMIC_ACQUIRE)) {
            if (!__atomic_load_n(&cdng_cp_armed_live, __ATOMIC_ACQUIRE) || cdng_disarm_cp_only()) {
                __atomic_store_n(&cdng_disarm_pending, 0u, __ATOMIC_RELEASE);
                cdng_publish_state();
            }
        }
    } else {
        if (!ap_cdng_is_recording())
            (void)cdng_prev_poll_step(live_movie);
        if (cur_en != 0u) {
            if (!live_movie) {
                if (__atomic_load_n(&cdng_rec_thread_alive, __ATOMIC_ACQUIRE) ||
                    __atomic_load_n(&cdng_rec_active, __ATOMIC_ACQUIRE)) {
                    cdng_stop_worker_bounded(1, CDNG_REC_STOP_WAIT_MS);
                } else if (__atomic_load_n(&cdng_cp_armed_live, __ATOMIC_ACQUIRE)) {
                    (void)cdng_disarm_cp_only();
                }
                __atomic_store_n(&cdng_carrier_synced_sig, 0u, __ATOMIC_RELEASE);
                __atomic_store_n(&cdng_carrier_sync_pending, 0u, __ATOMIC_RELEASE);
                cdng_carrier_wait_ticks = 0u;
            } else if (!ap_cdng_is_recording()) {
                /* H4 + v6.15 (#1148/#1150) fix: Track MR slot changes, pause carrier enforcement
                 * during MR recall, and debounce !live_movie -> live_movie / mr_changed by >= 200 ms
                 * so carrier enforcement never collides with Sony's 130-160 ms pre-MR window! */
                uint32_t mr_key = cdng_current_mr_key();
                int mr_changed = (!cdng_last_mr_valid || mr_key != cdng_last_mr_key) ? 1 : 0;
                if (mr_changed) {
                    cdng_last_mr_key = mr_key;
                    cdng_last_mr_valid = 1u;
                    __atomic_store_n(&cdng_carrier_synced_sig, 0u, __ATOMIC_RELEASE);
                }
                int edge = (!cdng_last_live_movie || mr_changed) ? 1 : 0;
                if (edge && cdng_carrier_wait_ticks < CDNG_PRE_MR_DEBOUNCE_TICKS)
                    cdng_carrier_wait_ticks = CDNG_PRE_MR_DEBOUNCE_TICKS;
                if (!og_mr_transition_busy()) {
                    uint32_t cur_sig = cdng_carrier_sig(cdng_active_res_id(),
                                                        cdng_active_fps_id());
                    if (edge ||
                        __atomic_load_n(&cdng_carrier_synced_sig, __ATOMIC_ACQUIRE) != cur_sig) {
                        if (!__atomic_load_n(&cdng_carrier_sync_pending, __ATOMIC_ACQUIRE)) {
                            cdng_carrier_step_cnt = 0u;
                            __atomic_store_n(&cdng_carrier_sync_pending, 1u, __ATOMIC_RELEASE);
                        }
                    }
                    cdng_carrier_enforce_step();
                }
            }
        }
    }
    cdng_last_live_movie = live_movie ? 1u : 0u;

    /* 2. Live SSH tmpfs RPC (/tmp_wbshd/cdng.req -> /tmp_wbshd/cdng.rsp) */
    cdng_tmp_req_t req;
    if (ap_tmpfs_req_should_probe() &&
        cdng_read_exact(cdng_req_path, &req, sizeof(req)) && req.magic == CDNG_TMP_REQ_MAGIC) {
        ap_tmpfs_req_mark_handled();
        (void)cdng_sys3(CDNG_NR_UNLINKAT, CDNG_AT_FDCWD, (long)cdng_req_path, 0);
        cdng_tmp_rsp_t rsp;
        rsp.magic  = CDNG_TMP_RSP_MAGIC;
        rsp.seq    = req.seq;
        rsp.status = CDNG_IPC_ERR_BAD_OP;
        rsp.value  = 0u;

        if (req.op <= CDNG_IPC_OP_RESET_STATS) {
            if (req.op == CDNG_IPC_OP_SET_CONFIG) {
                int ok = ap_cdng_set_mode(req.arg & 0xFFu, (req.arg >> 8) & 0xFFFFu);
                rsp.status = ok ? CDNG_IPC_OK : CDNG_IPC_ERR_BAD_ARG;
                rsp.value  = cdng_last_cp_val;
            } else {
                uint32_t v = 0u;
                int ok = cdng_cp_rpc((uint8_t)req.op, req.arg, &v);
                rsp.status = ok ? CDNG_IPC_OK : CDNG_IPC_ERR_NOT_READY;
                rsp.value  = v;
            }
        } else if (req.op == CDNG_AP_OP_ALLOC_DMM) {
            int ok = cdng_dma_acquire();
            if (ok) cdng_publish_state();
            rsp.status = ok ? CDNG_IPC_OK : CDNG_IPC_ERR_NOT_READY;
            rsp.value  = (uint32_t)(cdng_ap_phys & 0xFFFFFFFFu);
        } else if (req.op == CDNG_AP_OP_FREE_DMM) {
            __atomic_store_n(&cdng_rec_active, 0u, __ATOMIC_RELEASE);
            if (!__atomic_load_n(&cdng_rec_thread_alive, __ATOMIC_ACQUIRE)) {
                cdng_wring_free();
                cdng_gyro_ring_free();
                cdng_dma_release();
                cdng_psave_set(0);
            }
            cdng_publish_state();
            rsp.status = CDNG_IPC_OK;
            rsp.value  = 0u;
        } else if (req.op == CDNG_AP_OP_REC_START) {
            int ok = ap_cdng_rec_start(req.arg & 0xFFu, (req.arg >> 8) & 0xFFu, (req.arg >> 16) & 1u);
            rsp.status = ok ? CDNG_IPC_OK : CDNG_IPC_ERR_BAD_ARG;
            rsp.value  = cdng_clip_idx + 1u;
        } else if (req.op == CDNG_AP_OP_REC_STOP) {
            (void)ap_cdng_rec_stop();
            rsp.status = CDNG_IPC_OK;
            rsp.value  = __atomic_load_n(&cdng_frames_written, __ATOMIC_ACQUIRE);
        } else if (req.op == CDNG_AP_OP_CAPTURE_ONE) {
            int r = ap_cdng_capture_step();
            rsp.status = (r >= 0) ? CDNG_IPC_OK : CDNG_IPC_ERR_BAD_ARG;
            rsp.value  = (uint32_t)(r > 0 ? __atomic_load_n(&cdng_frames_written, __ATOMIC_ACQUIRE) : 0u);
        } else if (req.op == CDNG_AP_OP_GET_AP_STAT) {
            rsp.status = CDNG_IPC_OK;
            rsp.value  = (cdng_rec_active & 0xFFu) |
                         ((uint32_t)cdng_cfg.mode << 8) |
                         ((__atomic_load_n(&cdng_frames_written, __ATOMIC_ACQUIRE) & 0xFFFFu) << 16);
        }
        (void)cdng_write_atomic(cdng_rsp_tmp, cdng_rsp_path, 0, &rsp, sizeof(rsp));
    }

    __atomic_store_n(&cdng_ap_busy, 0u, __ATOMIC_RELEASE);
}
