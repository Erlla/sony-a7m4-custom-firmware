/* GPL-3.0. Pure firmware-branch OpenGate synchronization (AP -> libmpr.so & AP -> CPAPP-B.BIN).
 * ZERO runtime memory injection (no /dev/mem, no /proc/self/mem, no dmm_alloc, no sen_dma_transfer).
 */
#ifndef OG_FW_SYNC_H
#define OG_FW_SYNC_H

#include <stdint.h>
#include "og.h"

enum {
    OG_MPR_OP_SET_MODE  = 0x4f01u,
    OG_MPR_OP_GET_STATE = 0x4f02u,
    OG_CP_IPC_DEST      = 0x90030001u,
    OG_CP_IPC_CMD       = 0x4000u,
    OG_CP_OP_SET_MODE   = 1u,
    OG_CP_OP_GET_STATE  = 2u,
    OG_CP_OP_SET_PROXY  = 3u,
    OG_CP_OP_GET_PROXY  = 4u,
    OG_PROXY_OFF        = 0u,
    OG_PROXY_1080P      = 1u,
    OG_PROXY_720P       = 2u,
    OG_CP_MAGIC         = 0x5043474fu, /* 'OGCP' little-endian */
    OG_CP_STATUS_OK     = 0xf000u,
    OG_MR_SLOTS         = 4u,          /* [0]=Normal(mr=0), [1]=MR1(4), [2]=MR2(5), [3]=MR3(6) */
    OG_MR_FF_NONE       = 0u,
    OG_MR_FF_S4K        = 1u,
    OG_MR_FF_HS4K       = 2u,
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

og_mode og_record_load(void);
og_status og_record_save(og_mode mode);
void og_mr_table_load(og_mr_table *out);
og_status og_mr_table_save(const og_mr_table *table);

og_status og_fw_mpr_set_mode(og_mode mode, int ntsc);
int og_fw_mpr_get_mode(uint32_t *out_mode);
og_status og_fw_cp_set_mode(og_mode mode, int ntsc);
int og_fw_cp_get_mode(uint32_t *out_mode);
og_status og_fw_cp_set_proxy(uint32_t proxy_mode);
int og_fw_cp_get_proxy(void); /* -1 until a matching IMYCO1 frame is observed */
og_status og_fw_cp_hd_park(int ntsc);
og_status og_fw_apply(og_mode mode, og_mode prev_mode, int ntsc);

#endif
