/* Shared ABI between usb_ssd_daemon, libInfraMediaCommon.so, libInfraMediaDetect.so, and appFw.so.
 * Pure fixed-width integers, zero pointers, safe under -mgeneral-regs-only and AArch64 ASLR.
 */
#ifndef USB_SSD_PROTO_H
#define USB_SSD_PROTO_H

#include <stdint.h>

#define USB_SSD_CFG_PATH       "/setting/usb_ssd.bin"
#define USB_SSD_CFG_TMP_PATH   "/setting/usb_ssd.bin.tmp"
#define USB_SSD_STATE_PATH     "/tmp_wbshd/usb_ssd_state.bin"

#define USB_SSD_CFG_MAGIC      0x44535355u /* "USSD" */
#define USB_SSD_CFG_VERSION    1u
#define USB_SSD_STATE_MAGIC    0x54535355u /* "USST" */
#define USB_SSD_STATE_VERSION  1u

/* Logical camera recording slots (verified in A7M4 6.02 BACKUP.BIN BK4):
 *   SLOT_1 (0x1000) -> /nondev/rm3 -> mcmn_drv_rm_getrmindex() == 2
 *   SLOT_2 (0x1010) -> /nondev/rm2 -> mcmn_drv_rm_getrmindex() == 1
 */
#define USB_SSD_SLOT_1         0u
#define USB_SSD_SLOT_2         1u
#define USB_SSD_RM_INDEX_SLOT1 2u
#define USB_SSD_RM_INDEX_SLOT2 1u

static inline uint8_t usb_ssd_slot_to_rm_index(uint8_t slot)
{
    return (slot == USB_SSD_SLOT_2) ? USB_SSD_RM_INDEX_SLOT2 : USB_SSD_RM_INDEX_SLOT1;
}

typedef enum {
    USB_SSD_STATE_OFF       = 0, /* Feature disabled; stock USB-C Sink/Peripheral active */
    USB_SSD_STATE_WAITING   = 1, /* Host DRP armed; waiting for USB-C SSD plug-in */
    USB_SSD_STATE_LINKING   = 2, /* CC detected; switching MUX/DWC3 & waiting for /dev/sda */
    USB_SSD_STATE_READY     = 3, /* /dev/sda enumerated and actively proxying target_slot */
    USB_SSD_STATE_EJECTING  = 4, /* Unmounting PrFILE2 & waiting for active_open_count==0 */
    USB_SSD_STATE_EJECTED   = 5, /* Safely ejected & VBUS cut; waiting for Reconnect or Off */
    USB_SSD_STATE_ERROR     = 6, /* Link/enumeration/device error (see last_errno) */
    USB_SSD_STATE_SUSPENDED = 7  /* Quiesced to stock Sink/Device for Warm Suspend (enabled=1 kept) */
} usb_ssd_state_e;

typedef enum {
    USB_SSD_CMD_NONE       = 0,
    USB_SSD_CMD_SET_ENABLE = 1, /* cmd_arg: 0=OFF, 1=ON */
    USB_SSD_CMD_SET_SLOT   = 2, /* cmd_arg: 0=SLOT_1, 1=SLOT_2 */
    USB_SSD_CMD_EJECT      = 3, /* Safely unmount & cut VBUS (keeps enabled=1, state=EJECTED) */
    USB_SSD_CMD_RECONNECT  = 4, /* Re-arm Beets DRP from EJECTED/ERROR state */
    USB_SSD_CMD_SUSPEND    = 5, /* Quiesce SSD/xHCI/Beets to stock Sink before Warm Suspend */
    USB_SSD_CMD_RESUME     = 6  /* Re-arm Beets DRP after Warm Resume or power-off cancel */
} usb_ssd_cmd_e;

typedef struct {
    uint32_t magic;       /* USB_SSD_CFG_MAGIC */
    uint32_t version;     /* USB_SSD_CFG_VERSION */
    uint8_t  enabled;     /* 0=OFF, 1=ON */
    uint8_t  target_slot; /* USB_SSD_SLOT_1 or USB_SSD_SLOT_2 */
    uint8_t  reserved[50];
    uint32_t crc32;
} usb_ssd_cfg_t;

/* Non-ABI-breaking state flags in usb_ssd_state_t.flags (+0x017, previously pad0) */
#define USB_SSD_FLAG_HW_DISCONNECTED  (1u << 0) /* physical USB pull / /dev/sda gone; skip blocking fsync */

typedef struct {
    /* Header & atomic publish sequence */
    uint32_t magic;             /* +0x000: USB_SSD_STATE_MAGIC */
    uint32_t version;           /* +0x004: USB_SSD_STATE_VERSION */
    uint32_t state_seq;         /* +0x008: incremented by daemon on every status update */
    uint32_t daemon_pid;        /* +0x00c: running daemon PID */

    /* Active configuration & state (owned by daemon) */
    uint8_t  enabled;           /* +0x010: 0=OFF, 1=ON */
    uint8_t  target_slot;       /* +0x011: 0=SLOT_1, 1=SLOT_2 */
    uint8_t  target_rm_index;   /* +0x012: 2 (/nondev/rm3) or 1 (/nondev/rm2) */
    uint8_t  usb_state;         /* +0x013: usb_ssd_state_e */
    uint8_t  media_online;      /* +0x014: 1 when InfraMediaDetect/Common should expose /dev/sda */
    uint8_t  cc_lane;           /* +0x015: 0=none, 1=CC1, 2=CC2 */
    uint8_t  usb_speed_warn;    /* +0x016: 1 if speed_mbps < 5000 (USB 2.0 fallback warning) */
    uint8_t  flags;             /* +0x017: USB_SSD_FLAG_* bitmask (was pad0, 100% ABI-compatible) */

    uint32_t media_gen;         /* +0x018: bumped on every attach/detach/slot-switch edge */
    uint32_t speed_mbps;        /* +0x01c: 0, 480, 5000, 10000 */
    uint64_t capacity_bytes;    /* +0x020: sectors * 512 */
    uint32_t max_sectors_kb;    /* +0x028: /sys/block/sda/queue/max_sectors_kb */
    int32_t  last_errno;        /* +0x02c: 0 or errno from last failed operation */

    uint16_t usb_vid;           /* +0x030 */
    uint16_t usb_pid;           /* +0x032 */
    uint32_t pad1;              /* +0x034 */

    char     dev_path[32];      /* +0x038: "/dev/sda" */
    char     vendor[16];        /* +0x058: SCSI vendor trimmed */
    char     model[32];         /* +0x068: SCSI model trimmed */
    char     product[48];       /* +0x088: USB bridge product trimmed */

    /* Cross-process coordination counters (atomically updated by appFw / libInfraMediaCommon) */
    uint32_t active_open_count; /* +0x0b8: open /dev/sda handles in libInfraMediaCommon */
    uint32_t recording_busy;    /* +0x0bc: non-zero while appFw movie/burst recording active */

    /* Command mailbox (written by appFw UI / CLI, acknowledged by daemon) */
    uint32_t cmd_seq;           /* +0x0c0: monotonically incremented by sender */
    uint32_t cmd_op;            /* +0x0c4: usb_ssd_cmd_e */
    uint32_t cmd_arg;           /* +0x0c8: command argument */
    uint32_t cmd_ack_seq;       /* +0x0cc: set equal to cmd_seq by daemon once handled */
    int32_t  cmd_result;        /* +0x0d0: 0 on success or -errno */

    uint32_t heartbeat_sec;     /* +0x0d4: CLOCK_MONOTONIC seconds updated by daemon */
    uint8_t  reserved[296];     /* +0x0d8..+0x1ff: pad to 512 bytes */
} usb_ssd_state_t;

_Static_assert(sizeof(usb_ssd_cfg_t) == 64u, "usb_ssd_cfg_t must be 64 bytes");
_Static_assert(sizeof(usb_ssd_state_t) == 512u, "usb_ssd_state_t must be 512 bytes");

static inline uint32_t usb_ssd_crc32(const void *data, uint32_t len)
{
    const uint8_t *p = (const uint8_t *)data;
    uint32_t crc = 0xFFFFFFFFu;
    for (uint32_t i = 0; i < len; i++) {
        crc ^= (uint32_t)p[i];
        for (uint32_t b = 0; b < 8u; b++) {
            uint32_t mask = -(crc & 1u);
            crc = (crc >> 1) ^ (0xEDB88320u & mask);
        }
    }
    return ~crc;
}

static inline int usb_ssd_cfg_valid(const usb_ssd_cfg_t *c)
{
    if (!c) return 0;
    if (c->magic != USB_SSD_CFG_MAGIC || c->version != USB_SSD_CFG_VERSION) return 0;
    if (c->enabled > 1u || c->target_slot > USB_SSD_SLOT_2) return 0;
    uint32_t want = usb_ssd_crc32(c, (uint32_t)(sizeof(*c) - sizeof(c->crc32)));
    return c->crc32 == want;
}

static inline void usb_ssd_cfg_seal(usb_ssd_cfg_t *c)
{
    c->magic = USB_SSD_CFG_MAGIC;
    c->version = USB_SSD_CFG_VERSION;
    c->crc32 = usb_ssd_crc32(c, (uint32_t)(sizeof(*c) - sizeof(c->crc32)));
}

static inline int usb_ssd_owns_rm(const volatile usb_ssd_state_t *st, uint32_t rm_index)
{
    if (!st) return 0;
    if (st->magic != USB_SSD_STATE_MAGIC || st->version != USB_SSD_STATE_VERSION) return 0;
    return st->enabled && st->media_online && (uint32_t)st->target_rm_index == rm_index;
}

#endif /* USB_SSD_PROTO_H */
