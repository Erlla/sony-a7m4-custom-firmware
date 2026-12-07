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
    OG_CP_MAGIC         = 0x5043474fu, /* 'OGCP' little-endian */
    OG_CP_STATUS_OK     = 0xf000u,
};

og_mode og_record_load(void);
og_status og_record_save(og_mode mode);

og_status og_fw_mpr_set_mode(og_mode mode, int ntsc);
int og_fw_mpr_get_mode(uint32_t *out_mode);
og_status og_fw_cp_set_mode(og_mode mode, int ntsc);
int og_fw_cp_get_mode(uint32_t *out_mode);
og_status og_fw_apply(og_mode mode, og_mode prev_mode, int ntsc);

#endif
