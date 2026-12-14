/* GPL-3.0. Local unified OpenGate + 0x5002 3.5K + 0x0882 5.8K mode enum (overrides vendor og.h via -I src).
 * Mode codes 0..6 MUST stay synchronized across AP (appFw.so), MPR (libmpr.so), and CP (cpapp-b.bin):
 *   0 = OG_OFF         (Stock / R359 FF)
 *   1 = OG_4K_32       (3840x2560 3:2 OpenGate 24p/25p)
 *   2 = OG_57K_32      (5760x3840 3:2 OpenGate 24p/25p)
 *   3 = OG_35K_HS_OG   (0x5002 3504x2336 3:2 OpenGate H.265, 60/50/30/25/24p)
 *   4 = OG_35K_S_OG    (0x5002 3504x2336 3:2 OpenGate H.264, 60/50/30/25/24p)
 *   5 = OG_35K_S_HD    (0x5002 3.5K -> 1920x1080 H.264, 60/50/30/25/24p)
 *   6 = OG_35K_HS_HD   (0x5002 3.5K -> 1920x1080 H.265, 60/50/30/25/24p)
 * Mode codes 7..8 drive CP's 0x0882 5.8K PAL 50p SplitEE frontend via CMD 0x4000 wire tags 0xA9/0xAA
 * (while CP 'OGCP' & libmpr.so stay at mode 0 / stock 4K HEVC or stock All-Intra HD):
 *   7 = OG_58K_HS_4K   (0x0882 5760x3240 -> 3840x2160 H.265 PAL 50p, carrier format=6, tag 0xA9)
 *   8 = OG_58K_SI_HD   (0x0882 5760x3240 -> 1920x1080 XAVC S-I HD PAL 50p, carrier format=10, tag 0xAA)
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
    OG_58K_HS_4K = 7,
    OG_58K_SI_HD = 8,
    OG_MODE_COUNT = 9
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
