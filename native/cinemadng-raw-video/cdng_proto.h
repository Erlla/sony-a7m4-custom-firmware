/*
 * Shared CP <-> AP ABI for Internal CinemaDNG 12-bit RAW Video Recording (A7M4 v6.43).
 *
 * Pure fixed-width little-endian integers, zero pointers, safe across:
 *   - CP ARMv7 Thumb-2 freestanding (cpapp-b.bin .cp_ext_stream @ 0x02AFE000)
 *   - AP AArch64 Linux userspace (cdng_daemon & appFw.so menu/Fsys bridge)
 *   - Host Python/C offline verification tools
 *
 * CP BSS Ring Placement (zero overlap with v6.41/v6.42 mainline):
 *   - DCAL state:        0x01566040 .. 0x0156656C (1,324 B)
 *   - CDNG ring:         0x01566580 .. 0x015667C0 (  576 B = 64 B hdr + 8 x 64 B slots)
 *   - CDNG Hook 3 diag:  0x015667C0 .. 0x015667E0 (   32 B = 8 x u32 Hook 3 telemetry)
 *   - K60_COPY1_SAVE_VA: 0x015667E0 .. 0x015667FF (   32 B)
 *   All inside native boot-zeroed CP BSS tail (0x01566000 .. 0x01566800, cleared by 0x00574CE4).
 */
#ifndef CDNG_PROTO_H
#define CDNG_PROTO_H

#include <stdint.h>

/* CP shared ring buffer location & dimensions */
#define CDNG_CP_RING_VA         0x01566580u
#define CDNG_CP_RING_CAP        8u
#define CDNG_CP_RING_HDR_BYTES  64u
#define CDNG_CP_DESC_BYTES      64u
#define CDNG_CP_RING_BYTES      (CDNG_CP_RING_HDR_BYTES + CDNG_CP_RING_CAP * CDNG_CP_DESC_BYTES)
#define CDNG_CP_DIAG_VA         0x015667C0u
#define CDNG_CP_DIAG_BYTES      32u
#define CDNG_CP_RING_TOTAL_BYTES (CDNG_CP_RING_BYTES + CDNG_CP_DIAG_BYTES) /* 608 B = 19 x 32 B cache lines */

#define CDNG_RING_MAGIC         0x474E4443u /* "CDNG" */
#define CDNG_RING_VERSION       1u

/* CMD 0x4000 'CDNG' IPC protocol (matches exact Sony/mainline OGCP & DCAL 20B req / 12B rep wire layout):
 *   20B request: +0x00=0x40000005, +0x04=seq(0x8000xxxx), +0x08..0x0a={0xFE,'C','D'},
 *                +0x0b=op, +0x0c=u32 arg, +0x10=u32 CDNG_IPC_MAGIC ('CDNG')
 *   12B reply:   rep[0]=(rd32(req)&0xFFFF0000u)|1u (0x40000001), rep[1]=seq, rep[2]=val
 */
#define CDNG_IPC_MAGIC          0x474E4443u /* "CDNG" at req+0x10 */
#define CDNG_IPC_TAG24          0x004443FEu /* {0xFE, 'C', 'D'} at req+0x08..0x0a */
#define CDNG_IPC_REQ_BYTES      20u
#define CDNG_IPC_REP_BYTES      12u
#define CDNG_IPC_OP_GET_STATE   0u          /* arg=sub: 0=packed, 1=head_seq, 2=memid_out, 3=drops, 4=ipc_cnt, 5=sel_ov, 6=dmm_prom, 7=memid_in, 8=live_sc, 9..16=hook3 diag */
#define CDNG_IPC_OP_SET_CONFIG  1u          /* arg=mode[7:0] | (memid_override[15:0] << 8) | (CDNG_CFG_ARG_HIGH_FR if 50p/60p) */
#define CDNG_IPC_OP_GET_RING    2u          /* arg=0->CDNG_CP_RING_VA, arg=1->bytes|(cap<<16)|(ver<<24) */
#define CDNG_IPC_OP_RESET_STATS 3u          /* resets ring/counters when mode==OFF */

#define CDNG_CFG_ARG_HIGH_FR    0x01000000u /* SET_CONFIG arg bit24: unlock 50p/60p Movie STBY (FORCER #2 @ 0x00a1e628) */

#define CDNG_IPC_OK             0u
#define CDNG_IPC_ERR_BAD_OP     0xFFFFF001u
#define CDNG_IPC_ERR_BAD_ARG    0xFFFFF002u
#define CDNG_IPC_ERR_NOT_READY  0xFFFFF003u

/* CP ring header flags (r->hdr.flags @ 0x015665b0) */
#define CDNG_FLAG_CP_READY      0x01u /* CP ring initialized & boot-ready */
#define CDNG_FLAG_ARMED         0x02u /* mode != CDNG_MODE_OFF */
#define CDNG_FLAG_FORCED_SEL    0x04u /* Hook 1/2 forced Image+0x15f8=2 (tracks hot-disarm) */
#define CDNG_FLAG_CACHE_CLEAN   0x08u /* CP L1+PL310 L2 cache clean (0x00579A28) executed */
#define CDNG_FLAG_HIGH_FR       0x10u /* bit4: 50p/60p Movie STBY FORCER #2 bypass armed */

/* CP capture operating modes */
typedef enum {
    CDNG_MODE_OFF         = 0u, /* Completely inert: stock 0x431cfc/0xa1ffe0/0x43b54c passthrough */
    CDNG_MODE_PASSIVE_TAP = 1u, /* Publish stock RAW ring descriptors without altering ENC_TYPE/DMM */
    CDNG_MODE_ARM_RAW15   = 2u  /* Select Image+0x15f8=2 (ENC_TYPE=15 uncompressed) + safe DMM pool */
} cdng_mode_e;

/* Hook 3 rejection reason codes (packed into hdr.hook3_diag & diag.hook3_rej_mask) */
#define CDNG_H3_REJ_NONE        0u
#define CDNG_H3_REJ_NOT_MOVIE   1u /* bit0 (0x01): cp_is_movie_mode() == 0 */
#define CDNG_H3_REJ_HW_ERR      2u /* bit1 (0x02): [Image+0x11f6] != 0 */
#define CDNG_H3_REJ_BAD_GEOM    3u /* bit2 (0x04): canvas_w < 64 || canvas_h < 64 */
#define CDNG_H3_REJ_BAD_SIZE    4u /* bit3 (0x08): buf_size == 0 || buf_size > 0x10000000 */
#define CDNG_H3_REJ_BAD_ALIGN   5u /* bit4 (0x10): (phys_lo & 7) != 0 */
#define CDNG_H3_REJ_BAD_PHYS    6u /* bit5 (0x20): phys outside Bank2(5)/Bank1(8)/LowRAM(0) */

/* Verified CP RAW ENC_TYPE values (CalcMemSize @ 0x247b74, TransCam2TdlEnctype @ 0x249324, RdcL2 @ 0x6d0870) */
#define CDNG_ENC_TYPE_RDC6      6u  /* Stock Sony RDC compressed (compressed_flag=1, B2R=ON) */
#define CDNG_ENC_TYPE_RAW15     15u /* Stock uncompressed 2 B/px (tdl_val=0, B2R=OFF -> breaks L2 preview!) */
#define CDNG_ENC_TYPE_RAW16     16u /* Stock uncompressed 2 B/px L1->L2 direct (tdl_val=1, B2R=ON -> clean preview!) */

/* Verified CP DMM pool unit types (DmmCfg.bin) */
#define CDNG_DMM_UNIT_HD_COMP_A 0x0295u /* 3,317,760 B (3.16 MiB, 1x) - stock compressed HD */
#define CDNG_DMM_UNIT_HD_COMP_B 0x04C3u /* 3,317,760 B (3.16 MiB, 12x) - stock compressed HD */
#define CDNG_DMM_UNIT_HD_COMP_C 0x0296u /* 2,793,472 B (2.66 MiB, 6x) - stock compressed HD (too small!) */
#define CDNG_DMM_UNIT_RAW_12M_A 0x02D9u /* 13,271,040 B (12.66 MiB, 9x) - fits 2368x1322x2 (6.26 MB) */
#define CDNG_DMM_UNIT_RAW_12M_B 0x04C4u /* 13,271,040 B (12.66 MiB, 5x) - fits 2368x1322x2 (6.26 MB) */
#define CDNG_DMM_UNIT_RAW_26M_A 0x043Eu /* 33,003,520 B (31.47 MiB, 2x Pool 0x8a) - Movie-safe pool for 3.5K OG & S35 4.6K! */
#define CDNG_DMM_UNIT_RAW_28M   0x043Fu /* 30,277,632 B (28.88 MiB, 8x Pool 0xaa) - Still-only (rejected in Movie mode!) */
#define CDNG_DMM_UNIT_RAW_26M   0x0608u /* 27,864,320 B (26.57 MiB, 18x)          - Still-only (rejected in Movie mode!) */

/* Verified CP 2000 Hz Gyroscope/IMU Mlog ring in identity-mapped CP DRAM (VA == PA) */
#define CDNG_CP_MLOG_WR_IDX_VA        0x0140D5A8u /* u32 write index 0..9 mod 10 */
#define CDNG_CP_MLOG_WR_IDX_CLEAN_VA  0x0140D580u /* 64B-aligned cache clean base covering wr_idx */
#define CDNG_CP_MLOG_WR_IDX_CLEAN_LEN 64u
#define CDNG_CP_MLOG_SLOTS_VA         0x01A6167Cu /* slot i = CDNG_CP_MLOG_SLOTS_VA + i * 0x824u */
#define CDNG_CP_MLOG_SLOT_BYTES       0x824u
#define CDNG_CP_MLOG_SLOT_COUNT       10u
#define CDNG_CP_MLOG_RING_CLEAN_VA    0x01A61640u /* 64B-aligned cache clean base */
#define CDNG_CP_MLOG_RING_CLEAN_LEN   20928u      /* 0x51C0 B -> ..0x01A66800 (covers full 10-slot ring) */

/* Verified AP DMM unit types (nflasha2:/DMMCFG.BIN & OSAL UIPC 0x0061003c; silicon-verified v6.54) */
#define CDNG_AP_DMM_UNIT_20M    0x0192u /*  20,971,520 B (20.00 MiB) in 0x400000000..0x500000000 */
#define CDNG_AP_DMM_UNIT_40M    0x0684u /*  41,943,040 B (40.00 MiB) */
#define CDNG_AP_DMM_UNIT_96M    0x81123u /* 100,663,296 B (96.00 MiB) - 2-slot pipelined DMA || Pack! */
#define CDNG_AP_DMM_PHYS_MIN    0x400000000ULL
#define CDNG_AP_DMM_PHYS_END    0x500000000ULL

/* Verified kernel /dev/pcidma ioctl (VMLINUX.BIN +0x2a3870..+0x2a395c & libsencore.so @ 0x13f3c) */
#define CDNG_PCIDMA_DEV_PATH    "/dev/pcidma"
#define CDNG_PCIDMA_IOCTL_XFER  0x40185001UL /* _IOW('P', 1, struct cdng_pcidma_req) */
#define CDNG_PCIDMA_DIR_CP2AP   0u

typedef struct {
    uint8_t  ch;       /* 0..4 (VMLINUX cmp w1, #4; b.hi -EINVAL) */
    uint8_t  mode;     /* 0..7 (VMLINUX cmp w2, #7; b.hi -EINVAL; libsencore uses 5) */
    uint8_t  dir;      /* 0=CP->AP read, 1=AP->CP write */
    uint8_t  pad;
    uint32_t size;     /* 32-bit transfer byte count */
    uint64_t src_addr; /* 64-bit CP physical address (e.g. 0x00108000.. or 0x8xxxxxxxx) */
    uint64_t dst_addr; /* 64-bit AP physical address (e.g. 0x4xxxxxxxx from AP DMM) */
} cdng_pcidma_req_t;

/* Per-frame descriptor written by CP Hook 3 at 0x43b54c (Step 2 StartL2, post-L1 completion) */
typedef struct {
    uint32_t commit_lo;   /* +0x00: 0 while writing; equals seq once complete (torn-read guard) */
    uint32_t seq;         /* +0x04: monotonic frame sequence (1..0xffffffff) */
    uint32_t phys_lo;     /* +0x08: low 32 bits of CP DMM phys addr ([Image+0x3e0] + [Image+0x420]) */
    uint32_t phys_hi;     /* +0x0c: high 32 bits of CP DMM phys addr (0x5 Bank 2 or 0x8 Bank 1) */
    uint32_t buf_size;    /* +0x10: valid DMM extent bytes ([Image+0x3e8] - [Image+0x420]) */
    uint32_t line_bytes;  /* +0x14: computed line stride in bytes (canvas_w * 2 for ENC_TYPE=15/16) */
    uint16_t canvas_w;    /* +0x18: Image+0x13fc[0] (2368 for 0x0b20, 3520 for 0x5002) */
    uint16_t canvas_h;    /* +0x1a: Image+0x13fe[1] (1322 for 0x0b20, 2344 for 0x5002) */
    uint16_t valid_x;     /* +0x1c: Image+0x1400[2] (0) */
    uint16_t valid_y;     /* +0x1e: Image+0x1402[3] (0) */
    uint16_t valid_w;     /* +0x20: Image+0x1404[4] (2338 for 0x0b20, 3516 for 0x5002) */
    uint16_t valid_h;     /* +0x22: Image+0x1406[5] (1322 for 0x0b20, 2344 for 0x5002) */
    uint16_t active_x;    /* +0x24: Image+0x1408[6] (2 for 0x0b20, 6 for 0x5002) */
    uint16_t active_y;    /* +0x26: Image+0x140a[7] (4 for 0x0b20 and 0x5002) */
    uint16_t active_w;    /* +0x28: Image+0x140c[8] (2334 for 0x0b20, 3504 for 0x5002) */
    uint16_t active_h;    /* +0x2a: Image+0x140e[9] (1314 for 0x0b20, 2336 for 0x5002) */
    uint8_t  enc_type;    /* +0x2c: Image+0x1470 (6=RDC, 15=RAW15, 16=RAW16 B2R=ON) */
    uint8_t  raw_sel;     /* +0x2d: Image+0x15f8 (0=off, 1=RDC6, 2=RAW15) */
    uint8_t  bit_depth;   /* +0x2e: Image+0x4ce (10/12/14/16) */
    uint8_t  engine;      /* +0x2f: Image+0x438 */
    uint32_t frame_id;    /* +0x30: Image+0x15dc */
    uint32_t frame_meta;  /* +0x34: Image+0x15e0 */
    uint32_t dmm_stride;  /* +0x38: Image+0x42c */
    uint32_t commit_hi;   /* +0x3c: equals seq once complete (must match commit_lo) */
} cdng_frame_desc_t;

/* 64-byte CP shared ring header at 0x01566580 */
typedef struct {
    uint32_t magic;            /* +0x00: CDNG_RING_MAGIC ("CDNG") */
    uint32_t version;          /* +0x04: CDNG_RING_VERSION (1) */
    uint32_t mode;             /* +0x08: cdng_mode_e (0=OFF, 1=PASSIVE, 2=ARM_RAW15) */
    uint32_t memid_override;   /* +0x0c: 0=auto (0x295/0x4c3->0x4c4), else explicit DMM unit */
    uint32_t head_seq;         /* +0x10: latest committed frame sequence */
    uint32_t drop_count;       /* +0x14: rejected frames (bad addr/size/busy) */
    uint32_t sel_override_cnt; /* +0x18: times 0x431cfc forced Image+0x15f8=2 */
    uint32_t dmm_promote_cnt;  /* +0x1c: times 0xa1ffe0 promoted DMM pool */
    uint32_t last_memid_in;    /* +0x20: last stock memid seen at 0xa1ffe0 */
    uint32_t last_memid_out;   /* +0x24: last memid passed to 0x42c724 */
    uint32_t last_enc_type;    /* +0x28: last enc_type published at 0x43b54c */
    uint32_t ipc_req_count;    /* +0x2c: CMD 0x4000 'CDNG' IPC request counter */
    uint32_t flags;            /* +0x30: bit0=cp_ready, bit1=recording_armed */
    uint32_t capacity;         /* +0x34: CDNG_CP_RING_CAP (8) */
    uint32_t ring_va;          /* +0x38: CDNG_CP_RING_VA (0x01566580) */
    uint32_t hook3_diag;       /* +0x3c: rej_mask[7:0] | last_rej[15:8] | hw_err[23:16] | last_enc[31:24] */
} cdng_ring_hdr_t;

typedef struct {
    cdng_ring_hdr_t   hdr;
    cdng_frame_desc_t slots[CDNG_CP_RING_CAP];
} cdng_cp_ring_t;

/* 32-byte Hook 3 diagnostic telemetry at 0x015667C0 (immediately after ring, before 0x015667E0) */
typedef struct {
    uint32_t hook3_calls;      /* +0x00: total cdng_cp_publish_frame() active entries */
    uint32_t hook3_rej_mask;   /* +0x04: cumulative bitmask of CDNG_H3_REJ_* reasons */
    uint32_t last_wh;          /* +0x08: last observed canvas_w | (canvas_h << 16) */
    uint32_t last_phys_lo;     /* +0x0c: last observed phys_lo */
    uint32_t last_phys_hi;     /* +0x10: last observed phys_hi */
    uint32_t last_buf_sz;      /* +0x14: last observed buf_size */
    uint32_t last_enc_seen;    /* +0x18: last observed Image+0x1470 enc_type (before checks) */
    uint32_t hook3_pub_ok;     /* +0x1c: total frames successfully published by Hook 3 */
} cdng_cp_diag_t;

/* AP persistent config (/setting/cdng_cfg.bin, 32 B, CRC32) & tmpfs SSH RPC (/tmp_wbshd/cdng.req->.rsp) */
#define CDNG_AP_STATE_PATH     "/tmp_wbshd/cdng_state.bin"
#define CDNG_AP_CFG_PATH       "/setting/cdng_cfg.bin"
#define CDNG_AP_CFG_TMP_PATH   "/setting/cdng_cfg.tmp"
#define CDNG_AP_REQ_PATH       "/tmp_wbshd/cdng.req"
#define CDNG_AP_RSP_PATH       "/tmp_wbshd/cdng.rsp"
#define CDNG_AP_RSP_TMP_PATH   "/tmp_wbshd/cdng.rsp.tmp"
#define CDNG_AP_STATE_MAGIC    0x54534443u /* "CDST" */
#define CDNG_AP_STATE_VERSION  1u
#define CDNG_CFG_MAGIC         0x46434443u /* "CDCF" */
#define CDNG_CFG_VERSION       1u
#define CDNG_TMP_REQ_MAGIC     0x51524443u /* "CDRQ" */
#define CDNG_TMP_RSP_MAGIC     0x53524443u /* "CDRS" */

/* AP-side meta ops for /tmp_wbshd/cdng.req (CP ops 0..3 forwarded via CMD 0x4000 'CDNG') */
#define CDNG_AP_OP_ALLOC_DMM   0x10u /* Allocate AP DMM unit 0x0192 via libsencore.so */
#define CDNG_AP_OP_FREE_DMM    0x11u /* Free AP DMM unit 0x0192 handle */
#define CDNG_AP_OP_REC_START   0x12u /* arg: slot[7:0] | (shift[7:0]<<8) | (passive_bit<<16) */
#define CDNG_AP_OP_REC_STOP    0x13u /* Stop capture, disarm CP, release AP DMM */
#define CDNG_AP_OP_CAPTURE_ONE 0x14u /* Poll CP ring + DMA 1 frame + write 1 DNG via PrFILE2 */
#define CDNG_AP_OP_GET_AP_STAT 0x15u /* Return packed AP status word */

/* Native menu modes (MID 0x09a, dynamic TV-system filtered via stock vis 0x2de PAL / 0x2e2 NTSC):
 *   PAL  (native_ntsc_get() == 1): 0=关, 1=2.3K 25p, 3=2.3K 50p, 2=3.5K OG 25p
 *   NTSC (native_ntsc_get() == 0): 0=关, 4=2.3K 24p, 5=2.3K 30p, 6=2.3K 60p, 7=3.5K OG 24p, 8=3.5K OG 30p
 * Values 0/1/2 retain 100% backward compatibility with v6.51/v6.52 cdng_cfg.bin & aliases 0x241..0x243! */
#define CDNG_MENU_MODE_23K_25P  1u /* PAL  2.3K 25.000p (0x0b20, 2334x1314) */
#define CDNG_MENU_MODE_35K_25P  2u /* PAL  3.5K OG 25.000p (0x5002, 3504x2336) */
#define CDNG_MENU_MODE_23K_50P  3u /* PAL  2.3K 50.000p (0x0b20, 2334x1314) */
#define CDNG_MENU_MODE_23K_24P  4u /* NTSC 2.3K 23.976p (0x0bc0, 2334x1314) */
#define CDNG_MENU_MODE_23K_30P  5u /* NTSC 2.3K 29.970p (0x0b20, 2334x1314) */
#define CDNG_MENU_MODE_23K_60P  6u /* NTSC 2.3K 59.940p (0x0b20, 2334x1314) */
#define CDNG_MENU_MODE_35K_24P  7u /* NTSC 3.5K OG 23.976p (0x5002, 3504x2336) */
#define CDNG_MENU_MODE_35K_30P  8u /* NTSC 3.5K OG 29.970p (0x5002, 3504x2336) */
#define CDNG_MENU_MODE_MAX      8u

/* Backward-compatible v6.51/v6.52 aliases */
#define CDNG_MENU_MODE_23K      CDNG_MENU_MODE_23K_25P
#define CDNG_MENU_MODE_35K_OG   CDNG_MENU_MODE_35K_25P

/* v6.64 4-Row Independent RAW Menu IDs (stored in cdng_cfg_file_t +0x1c..+0x1f; 0 = v6.53 compat!
 * HW LLC (legacy value 1u) removed in v6.64: persisted 1u auto-migrates to CDNG_COMPRESS_NONE (0u)
 * while preserving CDNG_COMPRESS_RDC6 == 2u for 100% cdng_cfg.bin & MenuDB alias 0x129 compatibility!) */
#define CDNG_COMPRESS_NONE      0u /* 1:1 uncompressed 12-bit packed (Comp=1, BPS=12, DNG) */
#define CDNG_COMPRESS_RDC6      2u /* Native CP Sony RDC6 compressed (.SRAW v3 container, all 6 resolutions) */
#define CDNG_COMPRESS_MAX       2u

#define CDNG_RES_23K            0u /* 2.3K 16:9     (0x0b20/0x0bc0, active 2334x1314, canvas 2368x1322) */
#define CDNG_RES_35K_OG         1u /* 3.5K OG 3:2   (0x5002,        active 3504x2336, canvas 3520x2344) */
#define CDNG_RES_S35_46K        2u /* S35 4.6K 16:9 (0x0821/0x0b21/0x0bc1, active 4672x2628, RDC6 ONLY) */
#define CDNG_RES_58K_12X        3u /* 5.8K 1.2x     (0x0882,        active 5760x3240, PAL 50p RDC6 ONLY) */
#define CDNG_RES_7K_FF          4u /* 7K FF 16:9    (0x0820/0x0880/0x08c0, active 7008x3942, 24/25/30p RDC6 ONLY) */
#define CDNG_RES_7K_OG          5u /* 7K 3:2 OG     (legacy 0x0880/0x08c0, active 7008x4672, 24/25p RDC6 ONLY) */
#define CDNG_RES_MAX            5u

#define CDNG_FPS_AUTO           0u /* Backward-compat default: decode from v6.53 menu_mode */
#define CDNG_FPS_24P            1u /* 23.976p (NTSC) */
#define CDNG_FPS_25P            2u /* 25.000p (PAL) */
#define CDNG_FPS_30P            3u /* 29.970p (NTSC) */
#define CDNG_FPS_50P            4u /* 50.000p (PAL, arms CDNG_CFG_ARG_HIGH_FR) */
#define CDNG_FPS_60P            5u /* 59.940p (NTSC, arms CDNG_CFG_ARG_HIGH_FR) */
#define CDNG_FPS_MAX            5u

/* cdng_cfg_file_t.flags bits (32 B v1 backward-compatible layout) */
#define CDNG_CFG_FLAG_MENU_ON   0x01u /* bit0: legacy menu enabled (v6.48..v6.50 -> migrates to 2.3K) */
#define CDNG_CFG_FLAG_MODE_SHF  1u    /* bits[2:1]: legacy menu_mode (0=off, 1=2.3K, 2=3.5K OG) */
#define CDNG_CFG_FLAG_MODE_MSK  0x06u
#define CDNG_CFG_FLAG_V2_SHIFT  0x08u /* bit3: v6.51+ explicit bit_shift=2 & native resolution saved */
#define CDNG_CFG_FLAG_V4_SHF    4u    /* bits[7:4]: v6.53 full 4-bit menu_mode (0..8) */
#define CDNG_CFG_FLAG_V4_MSK    0xF0u

/* Verified active output dimensions (even x even, zero crop OB margin, RGGB phase preserved) */
#define CDNG_OUT_W_23K          2334u /* 0x0b20/0x0bc0 3x3 line-skip active (canvas 2368x1322 @ (2,4)) */
#define CDNG_OUT_H_23K          1314u
#define CDNG_OUT_W_35K          3504u /* 0x5002 2x2 Open Gate active (canvas 3520x2344 @ (6,4)) */
#define CDNG_OUT_H_35K          2336u
#define CDNG_OUT_W_S35_46K      4672u /* 0x0821/0x0b21/0x0bc1 S35 16:9 active (RDC6 4672x2628) */
#define CDNG_OUT_H_S35_46K      2628u
#define CDNG_OUT_W_58K_12X      5760u /* 0x0882 1.2x PAL 50p active (RDC6 5760x3240) */
#define CDNG_OUT_H_58K_12X      3240u
#define CDNG_OUT_W_7K_FF        7008u /* 0x0820/0x0880/0x08c0 7K FF 16:9 active (RDC6 canvas 7040x3958 @ (12,8)) */
#define CDNG_OUT_H_7K_FF        3942u
#define CDNG_OUT_W_7K_OG        7008u /* Legacy 0x0880/0x08c0 7K 3:2 OG active (RDC6 canvas 7040x4688 @ (12,8)) */
#define CDNG_OUT_H_7K_OG        4672u
#define CDNG_MAX_OUT_W          7040u
#define CDNG_MAX_OUT_H          4688u

typedef struct {
    uint32_t magic;          /* +0x00: CDNG_CFG_MAGIC ("CDCF") */
    uint32_t version;        /* +0x04: CDNG_CFG_VERSION (1) */
    uint32_t size;           /* +0x08: 32 */
    uint32_t crc32;          /* +0x0c: IEEE CRC32 of bytes [16..31] */
    uint8_t  mode;           /* +0x10: cdng_mode_e (0=OFF, 1=PASSIVE, 2=ARM_RAW15; STBY keeps CP mode=0) */
    uint8_t  bit_shift;      /* +0x11: 2=14b->12b default (512..16383 -> 128..4095); 0..4 valid */
    uint8_t  target_slot;    /* +0x12: 0=Slot1 (A:/), 1=Slot2 (B:/) */
    uint8_t  flags;          /* +0x13: CDNG_CFG_FLAG_* (menu_mode + V2_SHIFT) */
    uint16_t memid_override; /* +0x14: 0=auto, else explicit CP DMM unit */
    uint16_t out_width;      /* +0x16: 2334 (2.3K), 3504 (3.5K OG), or 4672 (S35 4.6K) */
    uint16_t out_height;     /* +0x18: 1314 (2.3K), 2336 (3.5K OG), or 2628 (S35 4.6K) */
    uint16_t fps_code;       /* +0x1a: 0=23.976p, 1=24p, 2=29.97p, 3=30p, 4=25p, 5=59.94p, 6=50p */
    uint8_t  compress_mode;  /* +0x1c: CDNG_COMPRESS_* (0=1:1 12-bit DNG, 2=RDC6 .SRAW; legacy 1->0) */
    uint8_t  res_id;         /* +0x1d: CDNG_RES_* (0=2.3K, 1=3.5K OG, 2=S35 4.6K 16:9) */
    uint8_t  fps_id;         /* +0x1e: CDNG_FPS_* (0=auto/v6.53 compat, 1=24p, 2=25p, 3=30p, 4=50p, 5=60p) */
    uint8_t  pad;            /* +0x1f: reserved (0) */
} cdng_cfg_file_t;

typedef struct {
    uint32_t magic;  /* CDNG_TMP_REQ_MAGIC */
    uint32_t seq;
    uint32_t op;
    uint32_t arg;
} cdng_tmp_req_t;

typedef struct {
    uint32_t magic;  /* CDNG_TMP_RSP_MAGIC */
    uint32_t seq;
    uint32_t status;
    uint32_t value;
} cdng_tmp_rsp_t;

typedef enum {
    CDNG_REC_IDLE     = 0u,
    CDNG_REC_ARMED    = 1u,
    CDNG_REC_ACTIVE   = 2u,
    CDNG_REC_STOPPING = 3u,
    CDNG_REC_ERROR    = 4u
} cdng_rec_state_e;

typedef struct {
    uint32_t magic;
    uint32_t version;
    uint32_t state_seq;
    uint32_t daemon_pid;
    uint8_t  enabled;          /* 0=OFF, 1=ON */
    uint8_t  rec_state;        /* cdng_rec_state_e */
    uint8_t  bit_shift;        /* 0=12b LSB, 2=14b->12b, 4=16b->12b */
    uint8_t  target_slot;      /* 0=Slot1, 1=Slot2, 2=VFS path */
    uint16_t out_width;        /* default 1920 */
    uint16_t out_height;       /* default 1080 */
    uint32_t fps_num;          /* default 24000 */
    uint32_t fps_den;          /* default 1001 */
    uint32_t clip_index;       /* CDNG_0001..9999 */
    uint32_t frames_written;
    uint32_t frames_dropped;
    uint32_t dma_errors;
    uint32_t io_errors;
    uint32_t last_cp_seq;
    uint32_t avg_dma_us;
    uint32_t avg_pack_us;
    uint32_t avg_write_us;
    int32_t  last_errno;
    /* UI -> Daemon mailbox */
    uint32_t cmd_seq;
    uint32_t cmd_op;           /* 1=START, 2=STOP, 3=SUSPEND, 4=SET_FMT */
    uint32_t cmd_arg;
    uint32_t cmd_ack_seq;
    int32_t  cmd_result;
    char     clip_dir[96];
    uint32_t ap_dmm_phys_lo;   /* AP DMM unit 0x0192 phys low 32b (shared with /usr/ssh/cdng_daemon) */
    uint32_t ap_dmm_phys_hi;   /* AP DMM unit 0x0192 phys high 32b (typically 0x00000004) */
    uint32_t ap_dmm_cap_bytes; /* Allocated AP DMM bytes (up to 20 MiB) */
    /* v6.49 Live CP Ring & DMA Diagnostics (reclaimed from reserved[312]; prefix offsets unchanged!) */
    uint32_t cp_ring_magic;       /* +0x0c8: last hdr.magic read via /dev/pcidma (expect 'CDNG') */
    uint32_t cp_mode;             /* +0x0cc: last r->hdr.mode observed */
    uint32_t cp_head_seq;         /* +0x0d0: last r->hdr.head_seq observed */
    uint32_t cp_drop_count;       /* +0x0d4: last r->hdr.drop_count observed */
    uint32_t cp_sel_override_cnt; /* +0x0d8: last r->hdr.sel_override_cnt observed */
    uint32_t cp_dmm_promote_cnt;  /* +0x0dc: last r->hdr.dmm_promote_cnt observed */
    uint32_t cp_last_memid_in;    /* +0x0e0: last r->hdr.last_memid_in observed */
    uint32_t cp_last_memid_out;   /* +0x0e4: last r->hdr.last_memid_out observed */
    uint32_t cp_last_enc_type;    /* +0x0e8: last r->hdr.last_enc_type observed */
    uint32_t cp_flags;            /* +0x0ec: last r->hdr.flags observed (bit3=cache_clean) */
    uint32_t last_phys_lo;        /* +0x0f0: last picked frame phys_lo */
    uint32_t last_phys_hi;        /* +0x0f4: last picked frame phys_hi */
    uint32_t last_buf_size;       /* +0x0f8: last picked frame buf_size */
    uint16_t last_canvas_w;       /* +0x0fc: last picked frame canvas_w */
    uint16_t last_canvas_h;       /* +0x0fe: last picked frame canvas_h */
    uint32_t dma_ring_reads;      /* +0x100: total CP ring DMA snapshots performed */
    uint32_t ring_magic_miss;     /* +0x104: snapshots where hdr.magic != 'CDNG' */
    uint32_t rec_elapsed_ms;      /* +0x108: elapsed ms since REC start */
    uint32_t warmup_skips;        /* +0x10c: non-RAW15 frames skipped during post-arm warmup */
    /* v6.50 Live CP Hook 3 Telemetry (reclaimed from reserved[240]; +0x000..+0x10f unchanged!) */
    uint32_t cp_hook3_calls;      /* +0x110: cdng_cp_diag_t.hook3_calls */
    uint32_t cp_hook3_rej_mask;   /* +0x114: cdng_cp_diag_t.hook3_rej_mask */
    uint32_t cp_hook3_diag;       /* +0x118: cdng_ring_hdr_t.hook3_diag */
    uint32_t cp_hook3_last_wh;    /* +0x11c: cdng_cp_diag_t.last_wh (w | h<<16) */
    uint32_t cp_hook3_phys_lo;    /* +0x120: cdng_cp_diag_t.last_phys_lo */
    uint32_t cp_hook3_phys_hi;    /* +0x124: cdng_cp_diag_t.last_phys_hi */
    uint32_t cp_hook3_buf_sz;     /* +0x128: cdng_cp_diag_t.last_buf_sz */
    uint32_t cp_hook3_pub_ok;     /* +0x12c: cdng_cp_diag_t.hook3_pub_ok */
    /* v6.52 Synced 48 kHz Stereo BWF WAV Audio Telemetry (reclaimed from reserved[208]; +0x000..+0x12f unchanged!) */
    uint32_t audio_bytes_written; /* +0x130: total PCM data bytes written to CDNG_xxxx.wav */
    uint32_t audio_packets;       /* +0x134: valid ADT 0x200C/0x3000 PCM packets received */
    uint32_t audio_drops;         /* +0x138: SPSC audio ring overrun drops */
    uint32_t audio_discont;       /* +0x13c: ADT err_flag < 0 discontinuities */
    uint32_t audio_status;        /* +0x140: 0=off, 1=active, 2=fallback, 3=error */
    /* v6.58/v6.64 Pipeline Telemetry (reclaimed from reserved[188]; +0x000..+0x143 unchanged!) */
    uint32_t avg_llc_prep_us;     /* +0x144: reserved (0 since v6.64 HW LLC removal; ABI offset kept) */
    uint32_t avg_llc_hw_us;       /* +0x148: reserved (0 since v6.64 HW LLC removal; ABI offset kept) */
    uint32_t avg_llc_copy_us;     /* +0x14c: avg 3-core NEON RDC6 -> wring copy us */
    uint8_t  session_compress;    /* +0x150: effective clip compress_mode (0=Uncomp DNG, 2=RDC6 SRAW) */
    uint8_t  session_res_id;      /* +0x151: effective clip res_id (0..5) */
    uint8_t  sraw_part_idx;       /* +0x152: active .SRAW FAT32 split part index (0=base, 1=_01, ...) */
    uint8_t  pg_mode_active;      /* +0x153: 1 if Fsys_PGEnter active during clip */
    /* v6.64 Stage A/B Telemetry (reclaimed from reserved[172]; +0x000..+0x153 unchanged!) */
    uint32_t fence_discards;      /* +0x154: post-DMA overwrite fence / pre-DMA age guard discards */
    uint8_t  dng_pin_used;        /* +0x158: 1 if UPIN pinned-wring async DNG active during clip */
    uint8_t  wring_slots;         /* +0x159: active wring slot count allocated for clip */
    uint8_t  reserved[166];       /* 172 - 6 = 166 B -> exact 512 B total! */
} cdng_ap_state_t;

_Static_assert(sizeof(cdng_pcidma_req_t) == 24u, "cdng_pcidma_req_t must be 24 bytes");
_Static_assert(sizeof(cdng_frame_desc_t) == 64u, "cdng_frame_desc_t must be 64 bytes");
_Static_assert(sizeof(cdng_ring_hdr_t) == 64u, "cdng_ring_hdr_t must be 64 bytes");
_Static_assert(sizeof(cdng_cp_ring_t) == 576u, "cdng_cp_ring_t must be 576 bytes");
_Static_assert(sizeof(cdng_cp_diag_t) == 32u, "cdng_cp_diag_t must be 32 bytes");
_Static_assert(CDNG_CP_DIAG_VA == CDNG_CP_RING_VA + sizeof(cdng_cp_ring_t),
               "CDNG diag must immediately follow CDNG ring");
_Static_assert(CDNG_CP_DIAG_VA + sizeof(cdng_cp_diag_t) <= 0x015667E0u,
               "CDNG ring+diag must not overlap K60_COPY1_SAVE_VA @ 0x015667E0");
_Static_assert(sizeof(cdng_cfg_file_t) == 32u, "cdng_cfg_file_t must be 32 bytes");
_Static_assert(__builtin_offsetof(cdng_ring_hdr_t, flags) == 0x30u,
               "r->hdr.flags must be at CDNG_CP_RING_VA + 0x30 (0x015665b0)");
_Static_assert(__builtin_offsetof(cdng_cfg_file_t, compress_mode) == 0x1cu,
               "cdng_cfg_file_t.compress_mode must be at +0x1c");
_Static_assert(__builtin_offsetof(cdng_cfg_file_t, res_id) == 0x1du,
               "cdng_cfg_file_t.res_id must be at +0x1d");
_Static_assert(__builtin_offsetof(cdng_cfg_file_t, fps_id) == 0x1eu,
               "cdng_cfg_file_t.fps_id must be at +0x1e");
_Static_assert(__builtin_offsetof(cdng_cfg_file_t, pad) == 0x1fu,
               "cdng_cfg_file_t.pad must be at +0x1f");
_Static_assert(sizeof(cdng_tmp_req_t) == 16u, "cdng_tmp_req_t must be 16 bytes");
_Static_assert(sizeof(cdng_tmp_rsp_t) == 16u, "cdng_tmp_rsp_t must be 16 bytes");
_Static_assert(sizeof(cdng_ap_state_t) == 512u, "cdng_ap_state_t must be 512 bytes");
_Static_assert(__builtin_offsetof(cdng_ap_state_t, avg_llc_prep_us) == 0x144u,
               "cdng_ap_state_t.avg_llc_prep_us must be at +0x144");
_Static_assert(__builtin_offsetof(cdng_ap_state_t, avg_llc_hw_us) == 0x148u,
               "cdng_ap_state_t.avg_llc_hw_us must be at +0x148");
_Static_assert(__builtin_offsetof(cdng_ap_state_t, avg_llc_copy_us) == 0x14cu,
               "cdng_ap_state_t.avg_llc_copy_us must be at +0x14c");
_Static_assert(__builtin_offsetof(cdng_ap_state_t, fence_discards) == 0x154u,
               "cdng_ap_state_t.fence_discards must be at +0x154");
_Static_assert(__builtin_offsetof(cdng_ap_state_t, dng_pin_used) == 0x158u,
               "cdng_ap_state_t.dng_pin_used must be at +0x158");
_Static_assert(__builtin_offsetof(cdng_ap_state_t, wring_slots) == 0x159u,
               "cdng_ap_state_t.wring_slots must be at +0x159");

#endif /* CDNG_PROTO_H */
