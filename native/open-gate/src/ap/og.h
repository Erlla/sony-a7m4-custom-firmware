/* GPL-3.0. Local unified OpenGate + 0x5002 3.5K mode enum (overrides vendor og.h via -I src).
 * Mode codes MUST stay synchronized across AP (appFw.so), MPR (libmpr.so), and CP (cpapp-b.bin):
 *   0 = OG_OFF         (Stock / R359 FF)
 *   1 = OG_4K_32       (3840x2560 3:2 OpenGate 24p/25p)
 *   2 = OG_57K_32      (5760x3840 3:2 OpenGate 24p/25p)
 *   3 = OG_35K_HS_OG   (0x5002 3504x2336 3:2 OpenGate H.265, 60/50/30/25/24p)
 *   4 = OG_35K_S_OG    (0x5002 3504x2336 3:2 OpenGate H.264, 60/50/30/25/24p)
 *   5 = OG_35K_S_HD    (0x5002 3.5K -> 1920x1080 H.264, 60/50/30/25/24p)
 *   6 = OG_35K_HS_HD   (0x5002 3.5K -> 1920x1080 H.265, 60/50/30/25/24p)
 */
#ifndef OG_H
#define OG_H

typedef enum {
    OG_OFF = 0,
    OG_4K_32 = 1,
    OG_57K_32 = 2,
    OG_35K_HS_OG = 3,
    OG_35K_S_OG = 4,
    OG_35K_S_HD = 5,
    OG_35K_HS_HD = 6,
    OG_MODE_COUNT = 7
} og_mode;

typedef enum {
    OG_OK = 0,
    OG_BUSY,
    OG_NOT_READY,
    OG_WRONG_DIAL,
    OG_FOREIGN,
    OG_IO,
    OG_UNDO_FAILED,
    OG_NOT_SAVED
} og_status;

void og_power_on(void);
og_status og_select(og_mode mode);
og_mode og_selected(void);

#endif
