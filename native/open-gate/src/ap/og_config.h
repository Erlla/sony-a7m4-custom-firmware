/* Pure firmware-branch OpenGate AP configuration constants (ILCE-7M4 6.02-derived layout).
 * Matches native/open-gate/reference-layout.json and build_og_uxc.py (0x0204E890..0x0204E895).
 */
#ifndef OG_CONFIG_H
#define OG_CONFIG_H

#include <stdint.h>

#define OG_DIAL_MOVIE          3u
#define OG_DRIVE_MODE_NTSC     0x8c0u
#define OG_DRIVE_MODE_PAL      0x880u

#define OG_MENU_MID            34u
#define OG_MENU_ALIAS_BASE     5641u

#define OG_TITLE_PAGE          0x0204e890u
#define OG_TITLE_MODE          0x0204e891u
#define OG_TITLE_4K            0x0204e892u
#define OG_TITLE_57K           0x0204e893u
#define OG_TITLE_NATIVE_4K     0x0204e894u
#define OG_TITLE_NATIVE_57K    0x0204e895u

#ifndef OG_EVENT_BUILD_ID
#define OG_EVENT_BUILD_ID      UINT64_C(0x0000000000070300)
#endif

#ifndef OG_CP_TRACE_BUILD_LO
#define OG_CP_TRACE_BUILD_LO   0x00070300u
#define OG_CP_TRACE_BUILD_HI   0x4f474350u /* 'OGCP' */
#endif

#endif /* OG_CONFIG_H */
