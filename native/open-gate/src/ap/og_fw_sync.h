/* GPL-3.0. Pure firmware-branch OpenGate synchronization (AP -> libmpr.so & AP -> CPAPP-B.BIN).
 * ZERO runtime memory injection (no /dev/mem, no /proc/self/mem, no dmm_alloc, no sen_dma_transfer).
 */
#ifndef OG_FW_SYNC_H
#define OG_FW_SYNC_H

#include <stdint.h>
#include "og.h"

enum {
    OG_MPR_OP_SET_MODE        = 0x4f01u,
    OG_MPR_OP_GET_STATE       = 0x4f02u,
    OG_MPR_OP_SET_LOG_PROFILE = 0x4f03u,
    OG_MPR_OP_GET_LOG_PROFILE = 0x4f04u,
    OG_CP_IPC_DEST      = 0x90030001u,
    OG_CP_IPC_CMD       = 0x4000u,
    OG_CP_OP_SET_MODE        = 1u,
    OG_CP_OP_GET_STATE       = 2u,
    OG_CP_OP_SET_PROXY       = 3u,
    OG_CP_OP_GET_PROXY       = 4u,
    OG_CP_OP_SET_LOG_PROFILE = 5u,
    OG_PROXY_OFF        = 0u,
    OG_PROXY_1080P      = 1u,
    OG_PROXY_720P       = 2u,
    OG_CP_MAGIC         = 0x5043474fu, /* 'OGCP' little-endian */
    OG_CP_STATUS_OK     = 0xf000u,
    OG_MR_SLOTS         = 8u,          /* [0]=Normal(mr=0), [1..3]=Body MR1..3(4..6), [4..7]=Card M1..M4(sub=5..8) */
    OG_MR_SQ_SLOTS      = 7u,          /* [0..2]=S&Q Body MR1..3(mr=7..9), [3..6]=S&Q Card M1..M4(sub=9..12) */
    OG_MR_TOTAL_SLOTS   = 15u,         /* Movie [0..7] + S&Q [8..14]; keeps sizeof(og_mr_table)==32 for Stage 1C ABI! */
    OG_MR_FF_NONE       = 0u,
    OG_MR_FF_S4K        = 1u,
    OG_MR_FF_HS4K       = 2u,
    OG_S4K_CARRIER_SLOTS = 6u,         /* [0]=Stock S4K, [1]=4K OG, [2]=5.7K OG, [3]=3.5K HS OG, [4]=3.5K S OG, [5]=4K FF S4K */
    OG_SHD_CARRIER_SLOTS = 3u,         /* [0]=Stock SHD, [1]=3.5K S HD, [2]=3.5K HS HD */
};

typedef struct {
    uint8_t og_mode;
    uint8_t ff_mode;
    uint8_t valid;
    uint8_t rsv;
} og_mr_entry;

typedef struct {
    og_mr_entry slot[OG_MR_SLOTS];
} og_mr_table;

typedef struct {
    og_mr_entry slot[OG_MR_SQ_SLOTS];
} og_mr_sq_table;

typedef struct {
    uint8_t fps_valid;
    uint8_t fps;
    uint8_t fps_ntsc;
    uint8_t q_valid; /* bit0=60/50p, bit1=30/25p, bit2=24p */
    uint8_t q60;     /* S4K: PRM 0x53a, SHD: PRM 0x53e */
    uint8_t q25;     /* S4K: PRM 0x53b, SHD: PRM 0x53f */
    uint8_t q24;     /* S4K: PRM 0x53c, SHD: PRM 0x540 */
    uint8_t rsv;
} og_carrier_slot;

typedef struct {
    og_carrier_slot s4k[OG_S4K_CARRIER_SLOTS];
    og_carrier_slot shd[OG_SHD_CARRIER_SLOTS];
} og_carrier_slots;

og_mode og_record_load(void);
og_status og_record_save(og_mode mode);
void og_mr_table_load(og_mr_table *out);
og_status og_mr_table_save(const og_mr_table *table);
void og_mr_table_load_all(og_mr_table *movie_out, og_mr_sq_table *sq_out);
og_status og_mr_table_save_all(const og_mr_table *movie_tbl, const og_mr_sq_table *sq_tbl);
int og_carrier_slots_load(og_carrier_slots *out);
og_status og_carrier_slots_save(const og_carrier_slots *slots);

og_status og_fw_mpr_set_mode(og_mode mode, int ntsc);
int og_fw_mpr_get_mode(uint32_t *out_mode);
og_status og_fw_mpr_set_log_profile(uint32_t mode);
og_status og_fw_cp_set_mode(og_mode mode, int ntsc);
int og_fw_cp_get_mode(uint32_t *out_mode);
og_status og_fw_cp_set_proxy(uint32_t proxy_mode);
int og_fw_cp_get_proxy(void); /* -1 until a matching IMYCO1 frame is observed */
og_status og_fw_cp_set_log_profile(uint32_t mode);
og_status og_fw_cp_hd_park(int ntsc);
og_status og_fw_apply(og_mode mode, og_mode prev_mode, int ntsc);

#endif
