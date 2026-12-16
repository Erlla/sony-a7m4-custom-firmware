/* Pure firmware-branch OpenGate + 3.5K/5.8K + Native 3D-LUT + LCD Calibration AP configuration constants
 * (Sony ILCE-7M4 6.02-derived unified layout).
 * Matches native/open-gate/reference-layout.json and build_og_uxc.py (0x0204E890..0x0204E8A4).
 */
#ifndef OG_CONFIG_H
#define OG_CONFIG_H

#include <stdint.h>

#define OG_DIAL_MOVIE              3u
#define OG_DRIVE_MODE_NTSC         0x8c0u
#define OG_DRIVE_MODE_PAL          0x880u

#define OG_PAGE_MID                1600u
#define OG_MENU_MID                1601u
#define OG_MENU_ALIAS_BASE         5641u

#define OG_TITLE_PAGE              0x0204e890u
#define OG_TITLE_MODE              0x0204e891u
#define OG_TITLE_4K                0x0204e892u
#define OG_TITLE_57K               0x0204e893u
#define OG_TITLE_NATIVE_4K         0x0204e894u
#define OG_TITLE_NATIVE_57K        0x0204e895u
#define OG_TITLE_NATIVE_35K_HS_OG  0x0204e896u
#define OG_TITLE_NATIVE_35K_S_OG   0x0204e897u
#define OG_TITLE_NATIVE_35K_S_HD   0x0204e898u
#define OG_TITLE_NATIVE_35K_HS_HD  0x0204e899u
#define OG_TITLE_NATIVE_58K_4K     0x0204e89cu
#define OG_TITLE_NATIVE_58K_HD     0x0204e89du
#define DCAL_MENU_TITLE_SID        0x0204e89fu
#define DCAL_MENU_HELP_SID         0x0204e8a0u
#define DCAL_OPT0_TITLE_SID        0x0204e8a1u
#define DCAL_OPT0_HELP_SID         0x0204e8a2u
#define DCAL_OPT1_TITLE_SID        0x0204e8a3u
#define DCAL_OPT1_HELP_SID         0x0204e8a4u

#ifndef OG_EVENT_BUILD_ID
#define OG_EVENT_BUILD_ID          UINT64_C(0x0000000000072900)
#endif

#ifndef OG_CP_TRACE_BUILD_LO
#define OG_CP_TRACE_BUILD_LO       0x00072900u
#define OG_CP_TRACE_BUILD_HI       0x4f474350u /* 'OGCP' */
#endif

#endif /* OG_CONFIG_H */
