/* Single source of truth for Custom AF Subject Model (.afm v1) binary container,
 * official SA07 dictionary byte-size contracts (BED + AED2 + Human),
 * 70x60 dual-palette AFMI icon chunk, 34-language AFML i18n chunk, AFMX TLV chunk,
 * /cert/af & /tmp_wbshd storage paths, and verified AP plugin menu/hook addresses
 * (ILCE-7M4 Official 6.02).
 */
#ifndef A7IV_AF_ABI_H
#define A7IV_AF_ABI_H

#include <stddef.h>
#include <stdint.h>

/* ---------- 256-byte .afm v1 Binary Container Header (matches tools/af_plugin/pack_afm.py) ---------- */
#define A7IV_AFM_MAGIC                  0x314D4641u /* "AFM1" little-endian */
#define A7IV_AFM_VERSION                1u
#define A7IV_AFM_HW_PROFILE_A7IV        0x0704u     /* ILCE-7M4 / A7IV (Official 6.02) */
#define A7IV_AFM_HEADER_SIZE            256u        /* 0x100 */
#define A7IV_AFM_BADGE_BYTES            4u          /* 1..3 ASCII chars + NUL */
#define A7IV_AFM_NAME_BYTES             32u         /* Fallback UTF-8 model name (NUL-padded) */
#define A7IV_AFM_DESC_BYTES             64u         /* Fallback UTF-8 help description (NUL-padded) */
#define A7IV_AFM_AUTHOR_BYTES           16u         /* Optional UTF-8 author/source (NUL-padded) */
#define A7IV_AFM_I18N_NAME_BYTES        28u         /* Per-language UTF-8 model name */
#define A7IV_AFM_I18N_DESC_BYTES        64u         /* Per-language UTF-8 help description */
#define A7IV_AFM_MAX_SECTIONS           4u
#define A7IV_AFM_MAX_FILE_SIZE          1572864u    /* 1.5 MiB cap (AED2 1.03 MB + AFMI + AFML + AFMX) */

/* Header flags */
#define A7IV_AFM_FLAG_NONE              0u
#define A7IV_AFM_FLAG_HAS_ICON          (1u << 0)   /* Trailing AFMI 70x60 icon chunk present */
#define A7IV_AFM_FLAG_HAS_I18N          (1u << 1)   /* Trailing AFML multi-language chunk present */
#define A7IV_AFM_FLAG_HAS_EXT           (1u << 2)   /* Trailing AFMX TLV extension chunk present */
#define A7IV_AFM_FLAG_PREFER_STOCK_ICON (1u << 3)   /* When no AFMI, prefer stock 70x60 icon for subject_class */
#define A7IV_AFM_FLAG_VALID_MASK        0x000Fu

/* Host subject-recognition slot enumeration */
#define A7IV_AFM_SLOT_NONE              0u
#define A7IV_AFM_SLOT_BED               1u          /* Bird Eye AF (bed_dic1 + bed_dic2) -> Target=2 */
#define A7IV_AFM_SLOT_HUMAN_PDN         2u          /* Human Eye PDN only (pdn_dic) -> Target=0 */
#define A7IV_AFM_SLOT_HUMAN_TRIO        3u          /* Human Face+Eye trio (fdn_front + fdn_side + pdn_dic) -> Target=0 */
#define A7IV_AFM_SLOT_AED2              4u          /* Animal Eye AF v2 dual-dict (aed2_dic1/2 + dica/b_s2f) -> Target=1 */

/* Subject class hints (for tooling & optional stock 70x60 icon mapping) */
#define A7IV_AFM_CLASS_CUSTOM           0u
#define A7IV_AFM_CLASS_CAR_TRAIN        1u          /* Stock 70x60 icon: 0x02004215 / 0x02004216 */
#define A7IV_AFM_CLASS_AIRPLANE         2u          /* Stock 70x60 icon: 0x02004213 / 0x02004214 */
#define A7IV_AFM_CLASS_INSECT           3u          /* Stock 70x60 icon: 0x02004210 / 0x02004211 */
#define A7IV_AFM_CLASS_ANIMAL           4u          /* Stock 70x60 icon: 0x020020F6 / 0x020020F7 */
#define A7IV_AFM_CLASS_BIRD             5u          /* Stock 70x60 icon: 0x02002730 / 0x02002731 */
#define A7IV_AFM_CLASS_HUMAN            6u          /* Stock 70x60 icon: 0x020020F8 / 0x020020F9 */
#define A7IV_AFM_CLASS_VEHICLE          7u
#define A7IV_AFM_CLASS_MOTORSPORT       8u
#define A7IV_AFM_CLASS_OTHER            9u

/* Target dictionary IDs inside a7iv_afm_section_t.target_id */
#define A7IV_AFM_TARGET_BED_DIC1        0u          /* /usr/sabin/bed_dic1.bin */
#define A7IV_AFM_TARGET_BED_DIC2        1u          /* /usr/sabin/bed_dic2.bin */
#define A7IV_AFM_TARGET_PDN_DIC         2u          /* /usr/sabin/pdn_dic.bin */
#define A7IV_AFM_TARGET_FDN_FRONT       3u          /* /usr/sabin/fdn_front_dict.bin */
#define A7IV_AFM_TARGET_FDN_SIDE        4u          /* /usr/sabin/fdn_side_dict.bin */
#define A7IV_AFM_TARGET_AED2_DIC1       5u          /* /usr/sabin/aed2_dic1.bin */
#define A7IV_AFM_TARGET_AED2_DIC2       6u          /* /usr/sabin/aed2_dic2.bin */
#define A7IV_AFM_TARGET_AED2_DICA_S2F   7u          /* /usr/sabin/aed2_dica_s2f.bin */
#define A7IV_AFM_TARGET_AED2_DICB_S2F   8u          /* /usr/sabin/aed2_dicb_s2f.bin */
#define A7IV_AFM_TARGET_COUNT           9u

/* Exact official 6.02 read-only SA07 dictionary byte sizes */
#define A7IV_AFM_SIZE_BED_DIC1          460032u     /* 0x70500 */
#define A7IV_AFM_SIZE_BED_DIC2          78828u      /* 0x133EC */
#define A7IV_AFM_SIZE_PDN_DIC           72988u      /* 0x11D1C */
#define A7IV_AFM_SIZE_FDN_FRONT         103316u     /* 0x19394 */
#define A7IV_AFM_SIZE_FDN_SIDE          103316u     /* 0x19394 */
#define A7IV_AFM_SIZE_AED2_DIC1         460032u     /* 0x70500 */
#define A7IV_AFM_SIZE_AED2_DIC2         568000u     /* 0x8AAC0 */
#define A7IV_AFM_SIZE_AED2_DICA_S2F     580u        /* 0x00244 */
#define A7IV_AFM_SIZE_AED2_DICB_S2F     580u        /* 0x00244 */

/* Exact base .afm sizes without trailing optional chunks */
#define A7IV_AFM_TOTAL_BED              (A7IV_AFM_HEADER_SIZE + A7IV_AFM_SIZE_BED_DIC1 + A7IV_AFM_SIZE_BED_DIC2)
#define A7IV_AFM_TOTAL_HUMAN_PDN        (A7IV_AFM_HEADER_SIZE + A7IV_AFM_SIZE_PDN_DIC)
#define A7IV_AFM_TOTAL_HUMAN_TRIO       (A7IV_AFM_HEADER_SIZE + A7IV_AFM_SIZE_FDN_FRONT + A7IV_AFM_SIZE_FDN_SIDE + A7IV_AFM_SIZE_PDN_DIC)
#define A7IV_AFM_TOTAL_AED2             (A7IV_AFM_HEADER_SIZE + A7IV_AFM_SIZE_AED2_DIC1 + A7IV_AFM_SIZE_AED2_DIC2 + A7IV_AFM_SIZE_AED2_DICA_S2F + A7IV_AFM_SIZE_AED2_DICB_S2F)

typedef struct __attribute__((packed)) {
    uint32_t target_id;     /* A7IV_AFM_TARGET_* (0..8) */
    uint32_t offset;        /* Byte offset from start of .afm file (contiguous from 0x100) */
    uint32_t size;          /* MUST strictly equal official dictionary byte size */
    uint32_t crc32;         /* IEEE CRC-32 of payload [offset .. offset + size) */
} a7iv_afm_section_t;       /* 16 B */

typedef struct __attribute__((packed)) {
    uint32_t magic;                                     /* +0x00: "AFM1" (0x314D4641) */
    uint16_t version;                                   /* +0x04: 1 */
    uint16_t hw_profile;                                /* +0x06: 0x0704 */
    uint8_t  host_slot;                                 /* +0x08: A7IV_AFM_SLOT_* */
    uint8_t  section_count;                             /* +0x09: 1..4 */
    uint16_t flags;                                     /* +0x0A: A7IV_AFM_FLAG_* */
    uint32_t total_size;                                /* +0x0C: Exact .afm file size */
    uint32_t header_crc32;                              /* +0x10: IEEE CRC-32 of [0x00..0x10) + [0x14..0x100) */
    uint16_t model_ver;                                 /* +0x14: 0xMMmm (e.g. 0x0100 = v1.0) */
    uint8_t  subject_class;                             /* +0x16: A7IV_AFM_CLASS_* */
    uint8_t  reserved_u8;                               /* +0x17: 0 */
    uint32_t build_time;                                /* +0x18: UTC Unix timestamp */
    char     badge[A7IV_AFM_BADGE_BYTES];               /* +0x1C: ASCII 1..3 chars + NUL (empty => derive) */
    char     default_name[A7IV_AFM_NAME_BYTES];         /* +0x20: Fallback UTF-8 model name (NUL-padded) */
    char     default_desc[A7IV_AFM_DESC_BYTES];         /* +0x40: Fallback UTF-8 help description (NUL-padded) */
    a7iv_afm_section_t sections[A7IV_AFM_MAX_SECTIONS]; /* +0x80..0xBF: 64 B (unused entries zeroed) */
    uint32_t icon_offset;                               /* +0xC0: AFMI chunk offset (0 if absent) */
    uint32_t icon_size;                                 /* +0xC4: AFMI chunk size (2192 if present, else 0) */
    uint32_t icon_crc32;                                /* +0xC8: IEEE CRC-32 of full AFMI chunk */
    uint32_t i18n_offset;                               /* +0xCC: AFML chunk offset (0 if absent) */
    uint32_t i18n_size;                                 /* +0xD0: AFML chunk size (0 if absent) */
    uint32_t i18n_crc32;                                /* +0xD4: IEEE CRC-32 of full AFML chunk */
    char     author[A7IV_AFM_AUTHOR_BYTES];             /* +0xD8: Optional UTF-8 author (NUL-padded) */
    uint32_t ext_offset;                                /* +0xE8: AFMX chunk offset (0 if absent) */
    uint32_t ext_size;                                  /* +0xEC: AFMX chunk size (0 if absent) */
    uint32_t ext_crc32;                                 /* +0xF0: IEEE CRC-32 of full AFMX chunk */
    uint8_t  reserved[12];                              /* +0xF4..0xFF: Zero-filled */
} a7iv_afm_header_v1_t;                                 /* 256 B (0x100) */

_Static_assert(sizeof(a7iv_afm_section_t) == 16u, "a7iv_afm_section_t must be 16 B");
_Static_assert(sizeof(a7iv_afm_header_v1_t) == A7IV_AFM_HEADER_SIZE, "a7iv_afm_header_v1_t must be 256 B");
_Static_assert(offsetof(a7iv_afm_header_v1_t, header_crc32) == 0x10u, "header_crc32 offset");
_Static_assert(offsetof(a7iv_afm_header_v1_t, badge) == 0x1Cu, "badge offset");
_Static_assert(offsetof(a7iv_afm_header_v1_t, default_name) == 0x20u, "default_name offset");
_Static_assert(offsetof(a7iv_afm_header_v1_t, default_desc) == 0x40u, "default_desc offset");
_Static_assert(offsetof(a7iv_afm_header_v1_t, sections) == 0x80u, "sections offset");
_Static_assert(offsetof(a7iv_afm_header_v1_t, icon_offset) == 0xC0u, "icon_offset offset");
_Static_assert(offsetof(a7iv_afm_header_v1_t, i18n_offset) == 0xCCu, "i18n_offset offset");
_Static_assert(offsetof(a7iv_afm_header_v1_t, author) == 0xD8u, "author offset");
_Static_assert(offsetof(a7iv_afm_header_v1_t, ext_offset) == 0xE8u, "ext_offset offset");

/* ---------- Optional Trailing 70x60 Dual-Palette Icon Chunk ("AFMI" v1, 2,192 B) ---------- */
/* Matches official Subject Detection row icons in image_01/02_{32,23}_IPSX.uxc (70x60 RGBA4444). */
#define A7IV_AF_ICON_MAGIC              0x494D4641u /* "AFMI" little-endian */
#define A7IV_AF_ICON_VERSION            1u
#define A7IV_AF_ICON_FMT_IDX4_DUAL      0u          /* 4-bit 16-color dual RGBA4444 palette */
#define A7IV_AF_ICON_W                  70u
#define A7IV_AF_ICON_H                  60u
#define A7IV_AF_ICON_STRIDE             80u         /* 16-px aligned GRM Bitmap width */
#define A7IV_AF_ICON_XOFF               5u          /* Centered: (80 - 70) / 2 */
#define A7IV_AF_ICON_PIXEL_BYTES        ((A7IV_AF_ICON_W * A7IV_AF_ICON_H) / 2u) /* 2,100 B */
#define A7IV_AF_ICON_PAYLOAD_BYTES      2176u       /* 32 + 32 + 2100 + 12 */
#define A7IV_AF_ICON_CHUNK_SIZE         2192u       /* 0x890 (16 B hdr + 2,176 B payload) */

typedef struct __attribute__((packed)) {
    uint32_t magic;                                     /* +0x000: "AFMI" */
    uint8_t  version;                                   /* +0x004: 1 */
    uint8_t  format;                                    /* +0x005: 0 (4-bit dual RGBA4444) */
    uint8_t  width;                                     /* +0x006: 70 */
    uint8_t  height;                                    /* +0x007: 60 */
    uint32_t payload_bytes;                             /* +0x008: 2176 */
    uint32_t crc32;                                     /* +0x00C: IEEE CRC-32 of [0..12) + [16..2192) */
    uint16_t pal_norm[16];                              /* +0x010: Normal RGBA4444 palette (idx 0 = 0x0000) */
    uint16_t pal_sel[16];                               /* +0x030: Selected RGBA4444 palette (idx 0 = 0x0000) */
    uint8_t  pixels[A7IV_AF_ICON_PIXEL_BYTES];          /* +0x050: high nibble=even x, low nibble=odd x */
    uint8_t  pad[12];                                   /* +0x884: zero pad to 16 B alignment */
} a7iv_afm_icon_v1_t;                                   /* 2,192 B */

_Static_assert(sizeof(a7iv_afm_icon_v1_t) == A7IV_AF_ICON_CHUNK_SIZE, "a7iv_afm_icon_v1_t must be 2192 B");

/* ---------- Optional Trailing Multi-Language Chunk ("AFML" v1, 34 Official Camera Languages) ---------- */
/* Strictly aligned with official ILCE-7M4 Language PRMID 1883 (page 0x05902B80, g_lang 0x07FF05A0):
 *  0=en  1=ja  2=fr  3=de  4=it  5=es  6=pt  7=nl  8=sv  9=da 10=no 11=fi
 * 12=ru 13=uk 14=pl 15=cs 16=hu 17=ro 18=bg 19=hr 20=el 21=tr 22=fa 23=ar
 * 24=zh-TW 25=zh-CN 26=id 27=vi 28=ko 29=th 30=ms 31=hi 32=pt-BR 33=fr-CA
 */
#define A7IV_AF_LANG_COUNT              34u
#define A7IV_AF_LANG_EN                 0u
#define A7IV_AF_LANG_JA                 1u
#define A7IV_AF_LANG_FR                 2u
#define A7IV_AF_LANG_PT                 6u
#define A7IV_AF_LANG_ZH_TW              24u
#define A7IV_AF_LANG_ZH_CN              25u
#define A7IV_AF_LANG_PT_BR              32u
#define A7IV_AF_LANG_FR_CA              33u

#define A7IV_AF_I18N_MAGIC              0x4C4D4641u /* "AFML" little-endian */
#define A7IV_AF_I18N_VERSION            1u
#define A7IV_AF_I18N_HDR_SIZE           16u
#define A7IV_AF_I18N_ENTRY_SIZE         96u
#define A7IV_AF_I18N_MAX_SIZE           (A7IV_AF_I18N_HDR_SIZE + A7IV_AF_LANG_COUNT * A7IV_AF_I18N_ENTRY_SIZE)

typedef struct __attribute__((packed)) {
    uint32_t magic;                                     /* +0x00: "AFML" */
    uint16_t version;                                   /* +0x04: 1 */
    uint16_t entry_count;                               /* +0x06: 1..34 (strictly ascending lang_id) */
    uint32_t reserved;                                  /* +0x08: 0 */
    uint32_t crc32;                                     /* +0x0C: IEEE CRC-32 of [0..12) + entries */
} a7iv_afm_i18n_hdr_v1_t;                               /* 16 B */

typedef struct __attribute__((packed)) {
    uint8_t  lang_id;                                   /* +0x00: 0..33 */
    uint8_t  flags;                                     /* +0x01: 0 */
    uint16_t reserved;                                  /* +0x02: 0 */
    char     name[A7IV_AFM_I18N_NAME_BYTES];            /* +0x04: UTF-8 localized name (NUL-padded) */
    char     desc[A7IV_AFM_I18N_DESC_BYTES];            /* +0x20: UTF-8 localized description (NUL-padded) */
} a7iv_afm_i18n_entry_v1_t;                             /* 96 B */

_Static_assert(sizeof(a7iv_afm_i18n_hdr_v1_t) == A7IV_AF_I18N_HDR_SIZE, "a7iv_afm_i18n_hdr_v1_t must be 16 B");
_Static_assert(sizeof(a7iv_afm_i18n_entry_v1_t) == A7IV_AF_I18N_ENTRY_SIZE, "a7iv_afm_i18n_entry_v1_t must be 96 B");

/* ---------- Optional Trailing Extension TLV Chunk ("AFMX" v1) ---------- */
#define A7IV_AF_EXT_MAGIC               0x584D4641u /* "AFMX" little-endian */
#define A7IV_AF_EXT_VERSION             1u
#define A7IV_AF_EXT_HDR_SIZE            16u
#define A7IV_AF_EXT_MAX_PAYLOAD         8192u

#define A7IV_AF_TLV_NOTE                0x0001u     /* UTF-8 training dataset / note */
#define A7IV_AF_TLV_METRICS             0x0002u     /* UTF-8 JSON or KV evaluation summary */
#define A7IV_AF_TLV_CAMERA_HINT         0x0003u     /* UTF-8 recommended camera AF setting hint */
#define A7IV_AF_TLV_MODEL_GUID          0x0004u     /* Binary/UTF-8 model fingerprint */

typedef struct __attribute__((packed)) {
    uint32_t magic;                                     /* +0x00: "AFMX" */
    uint16_t version;                                   /* +0x04: 1 */
    uint16_t tlv_count;                                 /* +0x06: number of TLV items */
    uint32_t payload_bytes;                             /* +0x08: exact bytes following this 16 B header */
    uint32_t crc32;                                     /* +0x0C: IEEE CRC-32 of [0..12) + payload */
} a7iv_afm_ext_hdr_v1_t;                                /* 16 B */

typedef struct __attribute__((packed)) {
    uint16_t type;                                      /* A7IV_AF_TLV_* */
    uint16_t length;                                    /* Exact value bytes (padded to 4 B boundary) */
} a7iv_afm_tlv_hdr_t;                                   /* 4 B */

_Static_assert(sizeof(a7iv_afm_ext_hdr_v1_t) == A7IV_AF_EXT_HDR_SIZE, "a7iv_afm_ext_hdr_v1_t must be 16 B");
_Static_assert(sizeof(a7iv_afm_tlv_hdr_t) == 4u, "a7iv_afm_tlv_hdr_t must be 4 B");

/* ---------- On-Camera Storage & Runtime Staging Paths ---------- */
/* nflasha12 (/cert) is 40 MiB FAT12 with 16 KiB clusters (AED2 1.03 MB = 63 clusters).
 * On-camera import MUST compute cluster-aligned size via statvfs().f_bsize and keep >= 2 MiB free. */
#define A7IV_AF_MAX_MODELS              16u         /* Cap in /cert/af/ */
#define A7IV_AF_MAX_CARD_FILES          32u         /* Cap per SD slot scan list */
#define A7IV_AF_CERT_MIN_FREE_BYTES     (2u * 1024u * 1024u) /* Keep >= 2 MiB free on /cert */

#define A7IV_AF_CARD_REL_DIR            "AFM" /* Root /AFM on BOTH CFexpress Type A & SD (PrFILE2: <drv>:/AFM) */
#define A7IV_AF_STORE_DIR               "/cert/af"
#define A7IV_AF_STATE_PATH              "/cert/af/active.state"
#define A7IV_AF_SWITCH_STATE_PATH       "/cert/af/switch.state"
#define A7IV_AF_TMP_DIR                 "/tmp_wbshd/af_active" /* True tmpfs RAM disk (NOT /tmp VFAT) */
#define A7IV_AF_STATUS_PATH             "/tmp_wbshd/af_status"
#define A7IV_AF_STATUS_TMP              "/tmp_wbshd/af_status.tmp"

#define A7IV_AF_PLUGIN_PATH_LOG         "/log/libaf.so"
#define A7IV_AF_PLUGIN_PATH_USR         "/usr/lib/libaf.so"
#define A7IV_AF_DISABLE_PATH            "/log/disable_af"

#define A7IV_AF_SABIN_DIR               "/usr/sabin"
#define A7IV_AF_STATE_MAGIC             0x53464137u /* "7AFS" */
#define A7IV_AF_STATE_VERSION           1u
#define A7IV_AF_SWITCH_MAGIC            0x57534641u /* "AFSW" */
#define A7IV_AF_SWITCH_VERSION          1u

/* EVF 58x50 icon geometry (verified in image_00/01/02_32_IPSX.uxc for sub_242F2D4 / sub_242F454 *a4==1) */
#define A7IV_AF_EVF_ICON_W              58u
#define A7IV_AF_EVF_ICON_H              50u
#define A7IV_AF_EVF_ICON_STRIDE         64u
#define A7IV_AF_EVF_ICON_XOFF           3u          /* Centered: (64 - 58) / 2 */

typedef struct __attribute__((packed)) {
    char     filename[64];                          /* Basename in /cert/af/ (ASCII, NUL-terminated) */
    uint8_t  enabled;                               /* 1=included in 1373 cycle, 0=excluded */
    uint8_t  pad[3];
} a7iv_af_switch_entry_t;                           /* 68 B */

typedef struct __attribute__((packed)) {
    uint32_t               magic;                   /* +0x00: A7IV_AF_SWITCH_MAGIC */
    uint32_t               version;                 /* +0x04: A7IV_AF_SWITCH_VERSION */
    uint32_t               count;                   /* +0x08: 0..A7IV_AF_MAX_MODELS */
    uint32_t               reserved;                /* +0x0C: 0 */
    a7iv_af_switch_entry_t entries[A7IV_AF_MAX_MODELS];
    uint32_t               state_crc32;             /* IEEE CRC-32 of [0..offsetof(state_crc32)) */
} a7iv_af_switch_disk_t;                            /* 1108 B */

_Static_assert(sizeof(a7iv_af_switch_entry_t) == 68u, "a7iv_af_switch_entry_t must be 68 B");
_Static_assert(sizeof(a7iv_af_switch_disk_t) == 1108u, "a7iv_af_switch_disk_t must be 1108 B");

typedef struct __attribute__((packed)) {
    uint32_t magic;                                 /* +0x00: A7IV_AF_STATE_MAGIC */
    uint32_t version;                               /* +0x04: A7IV_AF_STATE_VERSION */
    uint32_t active;                                /* +0x08: 0=stock, 1=custom .afm active */
    uint32_t host_slot;                             /* +0x0C: A7IV_AFM_SLOT_* */
    uint32_t header_crc32;                          /* +0x10: Expected header_crc32 of active .afm */
    char     filename[64];                          /* +0x14: Basename in /cert/af/ (ASCII, NUL-terminated) */
    uint32_t state_crc32;                           /* +0x54: IEEE CRC-32 of bytes [0x00..0x54) */
} a7iv_af_state_disk_t;                             /* 88 B */

_Static_assert(sizeof(a7iv_af_state_disk_t) == 88u, "a7iv_af_state_disk_t must be 88 B");
_Static_assert(offsetof(a7iv_af_state_disk_t, state_crc32) == 0x54u, "state_crc32 offset");

/* ---------- Verified Official 6.02 AP Addresses (IDA Gate 3 + AED2 Audit) ---------- */
#define A7IV_AF_STOCK_SUBJ_RAW_PAGE     537u        /* 0x219: Subject Detection (Human/Animal/Bird) */
#define A7IV_AF_STOCK_SUBJ_UI_ID        525u        /* Tab 4 (Focus) Grp 2 (12 stock items, max 30) */
#define A7IV_AF_STOCK_SUBJ_CAT_ID       1504u       /* insert_cat (0x7614298) category ID */
#define A7IV_AF_STOCK_SUBJ_GRP_ID       25u         /* insert_grp (0x76141D8) group ID */
#define A7IV_AF_STOCK_SUBJ_PRMID        1713u       /* 0x6B1: PRM_setting_subject_detection */
#define A7IV_AF_STOCK_SUBJ_PAGE_VA      0x0591C7E0u
#define A7IV_AF_STOCK_SUBJ_ROWS_VA      0x03FF5470u
#define A7IV_AF_STOCK_SUBJ_ROWS         9u          /* Official 9-row descriptor array (2314..2322) */
#define A7IV_AF_MERGED_SUBJ_ROWS_MAX    (A7IV_AF_STOCK_SUBJ_ROWS + A7IV_AF_MAX_MODELS) /* 25 */
#define A7IV_AF_CUSTOM_VAL_BASE         0x20u       /* 0x20..0x2F (intercepted in stage; never written to NVRAM) */

#define A7IV_AF_STOCK_ITEM_HUMAN        2315u       /* row[1], val=0 */
#define A7IV_AF_STOCK_ITEM_ANIMAL       2317u       /* row[3], val=1 */
#define A7IV_AF_STOCK_ITEM_ANIMAL_ALT   2318u       /* row[4], val=1 (hidden alt) */
#define A7IV_AF_STOCK_ITEM_BIRD         2319u       /* row[5], val=2 */

/* Stock "Switch Subject Detection Setting" (ui_id=526 / raw_page=538, scr7181_0002 = Screen 184)
 * HARD CAP: scr7181_0002 uses byte_806E6F0[0..11] & shadow byte_806E700[0..11] (12 total slots).
 * Stock A7 IV displays 3 rows (Human, Animal, Bird), leaving at most 9 custom model checkbox slots. */
#define A7IV_AF_STOCK_SW_RAW_PAGE       538u        /* 0x21A */
#define A7IV_AF_STOCK_SW_UI_ID          526u        /* 0x20E */
#define A7IV_AF_STOCK_SW_PAGE_VA        0x05948AB8u
#define A7IV_AF_STOCK_SW_ROWS_VA        0x04013870u
#define A7IV_AF_STOCK_SW_ROWS           8u          /* Official 8-row descriptor array (2323..2330) */
#define A7IV_AF_SW_MAX_CUSTOM           9u          /* 3 stock + 9 custom = 12 <= scr7181_0002 hard cap */
#define A7IV_AF_MERGED_SW_ROWS_MAX      (A7IV_AF_STOCK_SW_ROWS + A7IV_AF_SW_MAX_CUSTOM) /* 17 */
#define A7IV_AF_SW_SCREEN_DYNAMIC       184u        /* scr7181_0002 (dynamic checkbox list, native on A7IV) */
#define A7IV_AF_SW_HUMAN_VA             0x0802CBE0u /* valid_subject_detection_switch_human (0=on, 1=off) */
#define A7IV_AF_SW_ANIMAL_VA            0x0802CC00u /* valid_subject_detection_switch_animal (0=on, 1=off) */
#define A7IV_AF_SW_BIRD_VA              0x0802CC20u /* valid_subject_detection_switch_bird (0=on, 1=off) */
#define A7IV_AF_MODEL_API_SET_SW_VA     0x026052D0u /* sub_26052D0(ctx, h_off, a_off, b_off) */

/* Official 6.02 RELRO slots for Touch OSD 1373, Custom Key 1373, PRMID 1713 & UI enter hooks */
#define A7IV_AF_TOUCH_1373_SLOT_VA      0x058D1378u /* touch_osd_SwitchSubjectDetection_1373 */
#define A7IV_AF_TOUCH_1373_ORIG_VA      0x01BE40D0u
#define A7IV_AF_CKEY_1373_SLOT_VA       0x058E5D48u /* ckey_SwitchSubjectDetection_1373 */
#define A7IV_AF_CKEY_1373_ORIG_VA       0x01BD8B08u
#define A7IV_AF_PRMID1713_SLOT_VA       0x054C8510u /* off_54B43E0[6*1713+0] -> sub_287D2E4 */
#define A7IV_AF_PRMID1713_ORIG_VA       0x0287D2E4u
#define A7IV_AF_PRMID873_WAIT_PON_VA    0x07FE6158u /* is_waiting_power_on_completed (u8) */
#define A7IV_AF_SCR212_ENTER_SLOT_VA    0x059A5478u /* scr7036_0009_controller::on_enter */
#define A7IV_AF_SCR212_ENTER_ORIG_VA    0x02230FC4u
#define A7IV_AF_FN0001_ENTER_SLOT_VA    0x059A1ED8u /* scr0135_0001_controller::on_enter (chainable w/ clk) */
#define A7IV_AF_FN12_ENTER_SLOT_VA      0x059A2010u /* scr0135_0102_controller::on_enter (chainable w/ clk) */
#define A7IV_AF_FN0104_ENTER_SLOT_VA    0x059A2078u /* scr0135_0104_controller::on_enter (chainable w/ clk) */
#define A7IV_AF_FN_BELT_ENTER_SLOT_VA   0x059A1F40u /* scr0135_0002_controller::on_enter (chainable w/ clk) */
#define A7IV_AF_FN7273_ENTER_SLOT_VA    0x059B2BA0u /* scr7273_0001_controller::on_enter (chainable w/ clk) */
#define A7IV_AF_FN_PORT_ENTER_SLOT_VA   0x059B2C08u /* scr7273_0002_controller::on_enter (chainable w/ clk) */

#define A7IV_AF_STOCK_SUBJ_RESTR_VA     0x01C60944u /* menu_SubjectDetection_PageRestr */
#define A7IV_AF_STOCK_SUBJ_HUMAN_R_VA   0x01C60ACCu /* menu_SubjectDetection_HumanRestr */
#define A7IV_AF_STOCK_SUBJ_ANIMAL_R_VA  0x01C60A5Cu /* menu_SubjectDetection_AnimalRestr */
#define A7IV_AF_STOCK_SUBJ_BIRD_R_VA    0x01C60A24u /* menu_SubjectDetection_BirdRestr */
#define A7IV_AF_SYSTEM_MODE_VA          0x07FDB4B8u /* Current system_mode (2=Still, 3=Movie) */
#define A7IV_AF_SUBJ_GLOBAL_VA          0x07FEEF10u /* g_setting_subject_detection: 0=Human, 1=Animal, 2=Bird */
#define A7IV_AF_MODEL_API_CTOR_VA       0x0258271Cu
#define A7IV_AF_MODEL_API_DTOR_VA       0x0258272Cu
#define A7IV_AF_MODEL_API_SET_SUBJ_VA   0x02663B90u /* ap_ModelApi_SetSubjectDetection(ctx, val); call unlocked! */

#define A7IV_AF_SUBJ_VAL_HUMAN          0u
#define A7IV_AF_SUBJ_VAL_ANIMAL         1u
#define A7IV_AF_SUBJ_VAL_BIRD           2u

/* Official 6.02 Subject Detection 70x60 stock icon ResIDs (verified in image_01/02_{32,23}_IPSX.uxc) */
#define A7IV_AF_STOCK_ICON_HUMAN_NORM   0x020020F8u
#define A7IV_AF_STOCK_ICON_HUMAN_SEL    0x020020F9u
#define A7IV_AF_STOCK_ICON_ANIMAL_NORM  0x020020F6u
#define A7IV_AF_STOCK_ICON_ANIMAL_SEL   0x020020F7u
#define A7IV_AF_STOCK_ICON_BIRD_NORM    0x02002730u
#define A7IV_AF_STOCK_ICON_BIRD_SEL     0x02002731u
#define A7IV_AF_STOCK_ICON_INSECT_NORM  0x02004210u
#define A7IV_AF_STOCK_ICON_INSECT_SEL   0x02004211u
#define A7IV_AF_STOCK_ICON_CAR_NORM     0x02004215u
#define A7IV_AF_STOCK_ICON_CAR_SEL      0x02004216u
#define A7IV_AF_STOCK_ICON_PLANE_NORM   0x02004213u
#define A7IV_AF_STOCK_ICON_PLANE_SEL    0x02004214u

/* Official 6.02 EVF 58x50 Fn & LCD/EVF Live View Status Bar Subject Detection ResIDs */
#define A7IV_AF_EVF_FN_HUMAN            0x020018B8u
#define A7IV_AF_EVF_FN_ANIMAL           0x020018B6u
#define A7IV_AF_EVF_FN_BIRD             0x020039B7u
#define A7IV_AF_EVF_FN_INSECT           0x0200420Au
#define A7IV_AF_EVF_FN_CAR              0x0200420Eu
#define A7IV_AF_EVF_FN_PLANE            0x0200420Cu

#define A7IV_AF_OSD_LCD_ON_HUMAN        0x02001AD0u
#define A7IV_AF_OSD_LCD_ON_ANIMAL       0x02001ACCu
#define A7IV_AF_OSD_LCD_ON_BIRD         0x02001ACEu
#define A7IV_AF_OSD_LCD_ON_INSECT       0x0200421Du
#define A7IV_AF_OSD_LCD_ON_CAR          0x02004221u
#define A7IV_AF_OSD_LCD_ON_PLANE        0x0200421Fu
#define A7IV_AF_OSD_LCD_OFF_HUMAN       0x02001ACBu
#define A7IV_AF_OSD_LCD_OFF_ANIMAL      0x02001ACDu
#define A7IV_AF_OSD_LCD_OFF_BIRD        0x02001ACFu
#define A7IV_AF_OSD_LCD_OFF_INSECT      0x0200421Eu
#define A7IV_AF_OSD_LCD_OFF_CAR         0x02004222u
#define A7IV_AF_OSD_LCD_OFF_PLANE       0x02004220u

#define A7IV_AF_OSD_EVF_ON_HUMAN        0x02001AC8u
#define A7IV_AF_OSD_EVF_ON_ANIMAL       0x02001ACAu
#define A7IV_AF_OSD_EVF_ON_BIRD         0x02001AC6u
#define A7IV_AF_OSD_EVF_ON_INSECT       0x02004217u
#define A7IV_AF_OSD_EVF_ON_CAR          0x0200421Bu
#define A7IV_AF_OSD_EVF_ON_PLANE        0x02004219u
#define A7IV_AF_OSD_EVF_OFF_HUMAN       0x02001AC9u
#define A7IV_AF_OSD_EVF_OFF_ANIMAL      0x02001AC5u
#define A7IV_AF_OSD_EVF_OFF_BIRD        0x02001AC7u
#define A7IV_AF_OSD_EVF_OFF_INSECT      0x02004218u
#define A7IV_AF_OSD_EVF_OFF_CAR         0x0200421Cu
#define A7IV_AF_OSD_EVF_OFF_PLANE       0x0200421Au

/* Official 6.02 Sony GRM dynamic icon PLTs (verified identical to libclk.so) */
#define A7IV_AF_IMGDATA_CTOR_VA         0x01715380u /* libra::ImageData::ImageData() */
#define A7IV_AF_IMGDATA_DTOR_VA         0x01715BC0u /* libra::ImageData::~ImageData() */
#define A7IV_AF_CREATE_IMG_PARAM_VA     0x017172B0u /* libra::CreateImageParam::CreateImageParam(u16,u16,int) */
#define A7IV_AF_RESMGR_CREATE_IMG_VA    0x01715FD0u /* ux::resmgr::ResourceManager::createImage(param*, img*) */
#define A7IV_AF_IMGDATA_SYS_GET_VA      0x01714DD0u /* libra::ImageData::sys_getImageData() */
#define A7IV_AF_GFXIMG_GET_INT_VA       0x01715510u /* ux::core::GraphicsImage::sys_getInternalObject(void*) */
#define A7IV_AF_BMP_WRITE_LOCK_VA       0x01717830u /* BMP_WriteLockBits(bmp, -1, &pixels) */
#define A7IV_AF_BMP_WRITE_UNLOCK_VA     0x01716D20u /* BMP_WriteUnlockBits(bmp) */
#define A7IV_AF_IMGDATA_GET_RESID_VA    0x01716900u /* libra::ImageData::getResID() const */

/* Zero-appFw-edit dynamic string interception via TextSprite::setString(uint) GOT.
 * CRITICAL (lazy binding): Official 6.02 appFw.so lacks DT_BIND_NOW, so *(base + 0x05A580B0)
 * initially points to PLT0 (0x01714D60) during a7iv_plugin_init(). MUST resolve the real
 * target via dlsym(RTLD_DEFAULT, A7IV_AF_SET_STR_ID_SYM) before overwriting the GOT slot! */
#define A7IV_AF_SET_STR_ID_GOT_VA       0x05A580B0u /* .got.plt (non-RELRO RW), sole caller PLT 0x01716EE0 */
#define A7IV_AF_SET_STR_ID_SYM          "_ZN2ux6gfxeng10TextSprite9setStringEj"
#define A7IV_AF_SET_STR_TEXT_PLT_VA     0x01714DA0u /* TextSprite::setString(const char*) */

/* Sony menu category/group map VAs for newly registered raw_pages */
#define A7IV_AF_MAP_CAT_VA              0x07614298u
#define A7IV_AF_MAP_GRP_VA              0x076141D8u

/* ---------- Disjoint Menu Page / UI / Item / String IDs (Avoid EXT 1589, RAW 1591..1595, CLK 1596..1602) ---------- */
/* Merged Subject Detection custom rows (registered under stock ui_id=525) */
#define A7IV_AF_ITEM_MERGED_BASE        5900u       /* 5900..5915: 16 custom models in merged 537/525 */

#define A7IV_AF_PAGE_MANAGE             1604u       /* Screen 727: Manage AF Models (Import / Delete) */
#define A7IV_AF_UI_MANAGE               1581u

#define A7IV_AF_PAGE_IMPORT_ENTRY       1605u       /* Leaf -> pushes Select Media (1608/1585) */
#define A7IV_AF_UI_IMPORT_ENTRY         1582u

#define A7IV_AF_PAGE_IMPORT_S1          1606u       /* Screen 749: Slot 1 .afm import list */
#define A7IV_AF_UI_IMPORT_S1            1583u
#define A7IV_AF_ITEM_IMPORT_S1_BASE     5920u       /* 5920=status, 5921..5952=files */

#define A7IV_AF_PAGE_IMPORT_S2          1607u       /* Screen 749: Slot 2 .afm import list */
#define A7IV_AF_UI_IMPORT_S2            1584u
#define A7IV_AF_ITEM_IMPORT_S2_BASE     5955u       /* 5955=status, 5956..5987=files */

#define A7IV_AF_PAGE_MEDIA_SUB          1608u       /* Screen 727: Select Media (Slot 1 / Slot 2) */
#define A7IV_AF_UI_MEDIA_SUB            1585u

#define A7IV_AF_PAGE_DELETE             1609u       /* Screen 749: Delete imported models from /cert/af/ */
#define A7IV_AF_UI_DELETE               1586u
#define A7IV_AF_ITEM_DELETE_BASE        5990u       /* 5990=status, 5991=Delete All, 5992..6007=models */

/* Merged "Switch Subject Detection Setting" (538/526) custom checkbox rows (max 9) */
#define A7IV_AF_ITEM_SW_BASE            6010u       /* 6010..6018: 9 custom models in 538/526 */

/* Private string ID range [0x0200FE00 .. 0x0200FE7F] (128 slots; 0 stock collisions verified in IDA) */
#define A7IV_AF_STR_BASE                0x0200FE00u
#define A7IV_AF_STR_COUNT               128u

#define A7IV_AF_STR_TITLE_MANAGE        (A7IV_AF_STR_BASE + 1u)
#define A7IV_AF_STR_TITLE_MEDIA         (A7IV_AF_STR_BASE + 2u)
#define A7IV_AF_STR_TITLE_IMPORT        (A7IV_AF_STR_BASE + 3u)
#define A7IV_AF_STR_TITLE_DELETE        (A7IV_AF_STR_BASE + 4u)
#define A7IV_AF_STR_SLOT1               (A7IV_AF_STR_BASE + 6u)
#define A7IV_AF_STR_SLOT2               (A7IV_AF_STR_BASE + 7u)
#define A7IV_AF_STR_IMPORT_S1_ST        (A7IV_AF_STR_BASE + 8u)
#define A7IV_AF_STR_IMPORT_S2_ST        (A7IV_AF_STR_BASE + 9u)
#define A7IV_AF_STR_DELETE_STATUS       (A7IV_AF_STR_BASE + 10u)
#define A7IV_AF_STR_DELETE_ALL          (A7IV_AF_STR_BASE + 11u)
#define A7IV_AF_STR_MODEL_BASE          (A7IV_AF_STR_BASE + 16u) /* +16..+31: 16 localized model names */
#define A7IV_AF_STR_DESC_BASE           (A7IV_AF_STR_BASE + 32u) /* +32..+47: 16 localized help descriptions */
#define A7IV_AF_STR_CARD_FILE_BASE      (A7IV_AF_STR_BASE + 48u) /* +48..+79: 32 card .afm entries */

/* ---------- Inline Helpers: Official Dictionary Size, Filename & Host Target Routing ---------- */
static inline uint32_t a7iv_afm_expected_target_size(uint32_t target_id) {
    switch (target_id) {
    case A7IV_AFM_TARGET_BED_DIC1:      return A7IV_AFM_SIZE_BED_DIC1;
    case A7IV_AFM_TARGET_BED_DIC2:      return A7IV_AFM_SIZE_BED_DIC2;
    case A7IV_AFM_TARGET_PDN_DIC:       return A7IV_AFM_SIZE_PDN_DIC;
    case A7IV_AFM_TARGET_FDN_FRONT:     return A7IV_AFM_SIZE_FDN_FRONT;
    case A7IV_AFM_TARGET_FDN_SIDE:      return A7IV_AFM_SIZE_FDN_SIDE;
    case A7IV_AFM_TARGET_AED2_DIC1:     return A7IV_AFM_SIZE_AED2_DIC1;
    case A7IV_AFM_TARGET_AED2_DIC2:     return A7IV_AFM_SIZE_AED2_DIC2;
    case A7IV_AFM_TARGET_AED2_DICA_S2F: return A7IV_AFM_SIZE_AED2_DICA_S2F;
    case A7IV_AFM_TARGET_AED2_DICB_S2F: return A7IV_AFM_SIZE_AED2_DICB_S2F;
    default:                            return 0u;
    }
}

static inline const char *a7iv_afm_target_filename(uint32_t target_id) {
    switch (target_id) {
    case A7IV_AFM_TARGET_BED_DIC1:      return "bed_dic1.bin";
    case A7IV_AFM_TARGET_BED_DIC2:      return "bed_dic2.bin";
    case A7IV_AFM_TARGET_PDN_DIC:       return "pdn_dic.bin";
    case A7IV_AFM_TARGET_FDN_FRONT:     return "fdn_front_dict.bin";
    case A7IV_AFM_TARGET_FDN_SIDE:      return "fdn_side_dict.bin";
    case A7IV_AFM_TARGET_AED2_DIC1:     return "aed2_dic1.bin";
    case A7IV_AFM_TARGET_AED2_DIC2:     return "aed2_dic2.bin";
    case A7IV_AFM_TARGET_AED2_DICA_S2F: return "aed2_dica_s2f.bin";
    case A7IV_AFM_TARGET_AED2_DICB_S2F: return "aed2_dicb_s2f.bin";
    default:                            return NULL;
    }
}

/* Map host_slot -> stock Subject Detection enum (0=Human, 1=Animal, 2=Bird; 0xFF=none) */
static inline uint32_t a7iv_afm_slot_to_hw_target(uint8_t host_slot) {
    switch (host_slot) {
    case A7IV_AFM_SLOT_AED2:       return A7IV_AF_SUBJ_VAL_ANIMAL;
    case A7IV_AFM_SLOT_BED:        return A7IV_AF_SUBJ_VAL_BIRD;
    case A7IV_AFM_SLOT_HUMAN_PDN:
    case A7IV_AFM_SLOT_HUMAN_TRIO: return A7IV_AF_SUBJ_VAL_HUMAN;
    default:                       return 0xFFu;
    }
}

#endif /* A7IV_AF_ABI_H */
