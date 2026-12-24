/* Shared Stage 0 + Stage 1/2 Display Color Calibration wire & file format.
 * Used by both CP (ARM Thumb-2 freestanding) and AP (AArch64 freestanding).
 */
#ifndef DCAL_COMMON_H
#define DCAL_COMMON_H

#include <stdint.h>

#define DCAL_CP_MAGIC          0x4C414344u /* 'DCAL' */
#define DCAL_FILE_MAGIC        0x324C4344u /* 'DCL2' */
#define DCAL_FILE_VERSION      1u
#define DCAL_FILE_SIZE         712u

#define DCAL_REQ_MAGIC         0x31514344u /* 'DCQ1' */
#define DCAL_RSP_MAGIC         0x31524344u /* 'DCR1' */
#define DCAL_MAX_OPS           64u

#define DCAL_STATUS_OK         0xDC00F000u
#define DCAL_STATUS_ERR        0xDC00E001u
#define DCAL_STATUS_DENY       0xDC00E002u

/* Stage 0 CP opcodes (1..6, 100% preserved) */
#define DCAL_OP_PEEK32            1u
#define DCAL_OP_SET_ADDR          2u
#define DCAL_OP_POKE32            3u
#define DCAL_OP_REAPPLY_VPH       4u
#define DCAL_OP_GET_INFO          5u
#define DCAL_OP_WRITE_GAMMA_SCALE 6u

/* Stage 1/2 CP opcodes (10..16) */
#define DCAL_OP_SET_FLAGS         10u /* arg = (disp<<24) | (flags & 0xFFFF) */
#define DCAL_OP_SET_GAIN          11u /* arg = (disp<<24) | (ch<<16) | (gain_q8 & 0xFFFF) */
#define DCAL_OP_SET_MTX2          12u /* arg = (disp<<24) | (idx<<16) | ((u16)s11 & 0xFFFF) */
#define DCAL_OP_SET_GAMMA_PAIR    13u /* arg = (slot<<30) | (ch<<28) | (idx<<22) | (v0<<11) | v1 */
#define DCAL_OP_COMMIT            14u /* arg = disp (0=LCD, 2=EVF, 3=both/active) */
#define DCAL_OP_GET_STATUS        15u /* arg = 0: flags/disp, 1: hook_hits, 2: live_applies */
#define DCAL_OP_RESET_PROFILE     16u /* arg = disp (0=LCD, 2=EVF, 3=both) */

/* AP-local bridge meta opcodes (>= 0x100, handled inside ap_dcal_bridge.c) */
#define DCAL_AP_RELOAD_SETTING    0x100u /* Reload /setting/dcal.bin & push to CP */
#define DCAL_AP_SAVE_TMP_SETTING  0x101u /* Validate /tmp_wbshd/dcal_save.bin -> /setting/dcal.bin & push */
#define DCAL_AP_DELETE_SETTING    0x102u /* Delete /setting/dcal.bin & reset CP profiles */
#define DCAL_AP_GET_STATE         0x103u /* Return AP sync/import counters & loaded state */
#define DCAL_AP_SET_BYPASS        0x104u /* arg: 0=normal, 1=bypass both displays (for measurement) */

/* Per-display calibration flags (Stage 0 hardware-verified P1 semantics) */
#define DCAL_F_ENABLE          (1u << 0) /* Master enable for this display */
#define DCAL_F_MTX2            (1u << 1) /* Apply 3x3 RGB Q9 matrix (512 = 1.0) */
#define DCAL_F_GAMMA_DIRECT    (1u << 2) /* Apply calibrated 49x3 11-bit Gamma directly (RGB) */
#define DCAL_F_GAMMA_SCALE     (1u << 3) /* Scale Sony's brightness-dependent Gamma by cal/1024 */
#define DCAL_F_GAIN            (1u << 4) /* Multiply Sony's factory (R,G,B) gain by gain_q8/256 */
#define DCAL_F_BYPASS          (1u << 5) /* Temporary raw bypass (measure / A-B compare) */

/* In-camera visual LCD calibration UI metadata stored in dcal_file_t.reserved[0..2] */
#define DCAL_UI_MAGIC             0x5549u   /* 'UI' in reserved[0][31:16] */
#define DCAL_UI_FLAG_BASE_PROFILE (1u << 0) /* reserved[2][0]: UI deltas composed on top of SD profile base */
#define DCAL_UI_FLAG_PROFILE_MOD  (1u << 1) /* reserved[2][1]: modified away from imported SD profile */
#define DCAL_UI_FLAG_PROFILE_OFF  (1u << 2) /* reserved[2][2]: SD profile explicitly toggled OFF by user */
#define DCAL_UI_FLAG_ABS_DISPLAY  (1u << 3) /* reserved[2][3]: reserved sliders store absolute displayed val[0..7] */
#define DCAL_DIRTY_GAIN           (1u << 0)
#define DCAL_DIRTY_MTX2        (1u << 1)
#define DCAL_DIRTY_GAMMA       (1u << 2)
#define DCAL_DIRTY_FLAGS       (1u << 3)
#define DCAL_DIRTY_ALL         0x0Fu

typedef struct {
    uint32_t flags;
    uint16_t gain_q8[3];    /* R, G, B in Q8 (256 = 1.0x) */
    int16_t  mtx2[9];       /* 3x3 RGB row-major in Q9 (512 = 1.0x) */
    uint16_t gamma[3][49];  /* R, G, B x 49 pts (0..2047 direct or Q10 1024=1.0 scale) */
    uint16_t pad0;
    char     name[16];
} dcal_profile_t;

typedef struct {
    uint32_t       magic;         /* DCAL_FILE_MAGIC ('DCL2') */
    uint32_t       version;       /* DCAL_FILE_VERSION (1) */
    uint32_t       size;          /* DCAL_FILE_SIZE (712) */
    uint32_t       crc32;         /* IEEE CRC32 over bytes [16..712) */
    uint32_t       master_enable; /* 0 = disabled, 1 = active */
    uint32_t       reserved[3];
    dcal_profile_t lcd;           /* Logical display 0 (LCD) */
    dcal_profile_t evf;           /* Logical display 2 (EVF OLED) */
} dcal_file_t;

_Static_assert(sizeof(dcal_profile_t) == 340u, "dcal_profile_t size mismatch");
_Static_assert(sizeof(dcal_file_t) == DCAL_FILE_SIZE, "dcal_file_t size mismatch");

#endif /* DCAL_COMMON_H */
