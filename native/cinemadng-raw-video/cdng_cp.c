/*
 * CP-side CinemaDNG RAW DMA Tap & Ring Descriptor Publisher (ARMv7 Thumb-2 freestanding).
 *
 * Designed for mainline .cp_ext_stream (RX @ 0x02AFE000..0x02B00000) with shared ring in
 * boot-zeroed CP BSS (0x01566580..0x015667C0, cleared by stock 0x00574CE4).
 *
 * Constraints respected (identical to mainline dcal_cp.c / wfm2_cp.c):
 *   - Zero .data, zero .bss symbols, zero libgcc helpers, zero OS/MMIO calls.
 *   - Boot-ready double gate: [0x00117F10]==1 && [0x01565EF0]==1.
 *   - Strict isolation when mode == CDNG_MODE_OFF (0) or shoot_mode != 3 (Still Photo).
 *   - Zero modification to stock ROM tables or mainline OpenGate/4KFF/LUT/WFM2/DCAL state.
 *
 * Verified CP stock anchor addresses (A7M4 6.02 & mainline v6.48/v6.50 cpapp-b.bin):
 *   - 0x00431CFC: ldr.w r6, [fp, #0xe4]  (Image+0x15f8 raw_enc_sel loader in 0x431158 mode setup)
 *   - 0x00A1FFE0: bl    0x0042C724       (per-frame RAW DMM allocator via 0x4399E8 -> 0xA1FEFA; r4 = Image*)
 *   - 0x0043B54C: bl    0x00452A68       (Step 2 StartL2 inside 0x43B148, strictly post-L1 IRQ, r0 = Image*)
 *   - 0x011D12AC: live_mode (0x011CF8B8 + 0x19F4; bits[10:8]==0 Movie, 1 StillLV, 2/3 StillCap, 7 PB/Standby)
 *   - 0x011D0A5C: size_class (0x011CF8B8 + 0x11A4; 3 == 4K Movie, 5 == HD Movie 0x0b20)
 *   - 0x00579A28 / 0x0147A1F0: stock ARM Cortex-A9 L1 DCCMVAC + PL310 L2 cache range clean
 *   - 0x00ACC4D9 / 0x007D4DA3: CMD 0x4000 IPC channel & reply functions
 */
#include "cdng_proto.h"

typedef uint32_t u32;
typedef uint16_t u16;
typedef uint8_t  u8;

#define CP_READY_A_VA      0x00117F10u
#define CP_READY_B_VA      0x01565EF0u
#define CP_SIZE_CLASS_VA   (0x011CF8B8u + 0x11A4u) /* Snapshot B size_class: 3=4K, 5=HD (0x0b20) */
#define CP_LIVE_MODE_VA    (0x011CF8B8u + 0x19F4u) /* bits[10:8]: 0=Movie, 1=StillLV, 2/3=StillCap, 7=PB */
#define CP_LIVE_CANVAS_W_VA 0x0143C8B2u            /* u16: stock CP 0x453c6c/0x456368/0xa2344a live canvas_w */
#define CP_CACHE_CTX_VA    0x0147A1F0u             /* L1/PL310 cache ctx (line_sz @ +0x28, init @ 0x5788D8) */
#define CP_DCACHE_CLEAN_FN 0x00579A28u             /* ARM interworking entry: void(u32 va, u32 len) */
#define CP_IPC_CHAN_FN     0x00ACC4D9u
#define CP_IPC_REPLY_FN    0x007D4DA3u

/* v6.18 1-VD deferred publish pending descriptor in boot-zeroed unused CP RW RAM
 * (0x00117080..0x001170BF = 64 B; strictly disjoint from LensWB 0x117020..0x11703F,
 * BulbTimer 0x117040..0x11705F, LTC 0x117060..0x11707F, OG_STATE 0x117100+, and CP BSS tail).
 * pending->commit_lo serves as pending_valid (0 = empty, 1 = stashed Image_{K-1}). */
#define CDNG_CP_PENDING_VA 0x00117080u
_Static_assert(CDNG_CP_PENDING_VA + sizeof(cdng_frame_desc_t) <= 0x00117100u,
               "cdng pending descriptor must fit strictly inside 0x00117080..0x001170FF");

/* Hardware TDL[2] line-buffer SRAM ceiling (v6.57 Bug A): 17,408 B = max 4,352 px @ 4 B/px.
 * Rejecting RAW16 whenever canvas_w > 4352 or active_w > 4096 prevents TDL[2] error[0x105] +
 * 11x S-Ele Refresh! permanent camera lockup on S35 4.6K (4736), 5.8K (5888), and 7K (7040). */
#define CDNG_TDL2_MAX_CANVAS_W 4352u
#define CDNG_TDL2_MAX_ACTIVE_W 4096u

/* Return flag on cdng_cp_promote_memid(): tells cdng_wrap_dmm_alloc to force r2 = 0 (sb = 2). */
#define CDNG_PROMOTE_FORCE_SB2 0x80000000u

/* Valid CP physical/DRAM ranges verified from cpapp-b.bin 0x00B9B5B0/0x00B9B730 & DmmCfg.bin:
 *   - Bank 2 (hi == 5, 0x5_0000_0000..0x5_7DFF_FFFF): 0x043E / 0x04C3 / 0x04C4 / 0x0608
 *   - Bank 1 (hi == 8, 0x8_0000_0000..0x8_7FFF_FFFF): 0x0295 / 0x0296 / 0x02D9
 *   - Low RAM (hi == 0, 0x00108000..0xC8000000): offline tests / low-RAM buffers */
#define CP_DMM_BANK2_HI   0x00000005u
#define CP_DMM_BANK2_SIZE 0x7E000000u
#define CP_DMM_BANK1_HI   0x00000008u
#define CP_DMM_BANK1_SIZE 0x80000000u
#define CP_LOW_RAM_MIN    0x00108000u
#define CP_LOW_RAM_MAX    0xC8000000u

typedef u32  (*cp_ipc_chan_fn)(const void *req);
typedef void (*cp_ipc_reply_fn)(const void *rep, u32 len, u32 chan);
typedef void (*cp_dcache_clean_fn)(u32 va, u32 len);

static inline void cp_dmb(void) {
    __asm__ volatile("dmb sy" ::: "memory");
}

static inline cdng_cp_ring_t *cdng_ring(void) {
    return (cdng_cp_ring_t *)(uintptr_t)CDNG_CP_RING_VA;
}

static inline cdng_frame_desc_t *cdng_pending(void) {
    return (cdng_frame_desc_t *)(uintptr_t)CDNG_CP_PENDING_VA;
}

static __attribute__((noinline)) void cdng_clear_pending(void) {
    volatile cdng_frame_desc_t *p = cdng_pending();
    p->commit_hi++;
    cp_dmb();
    p->commit_lo = 0u;
}

static inline u32 cdng_epoch_live(const cdng_cp_ring_t *r, const cdng_frame_desc_t *p, u32 ep) {
    return (*(const volatile u32 *)&p->commit_hi == ep &&
            *(const volatile u32 *)&r->hdr.mode != CDNG_MODE_OFF);
}

static __attribute__((noinline)) cp_dcache_clean_fn cp_cache_clean_fn(void) {
    u32 line_sz = *(const volatile u32 *)(uintptr_t)(CP_CACHE_CTX_VA + 0x28u);
    return ((line_sz - 16u) <= 112u && (line_sz & (line_sz - 1u)) == 0u)
               ? (cp_dcache_clean_fn)(uintptr_t)CP_DCACHE_CLEAN_FN
               : (cp_dcache_clean_fn)0;
}

static __attribute__((noinline)) void cp_update_flags(cdng_cp_ring_t *r, u32 clr_mask, u32 set_mask) {
    volatile u32 *fp = (volatile u32 *)&r->hdr.flags;
    u32 old_v, new_v, st;
    do {
        __asm__ volatile("ldrex %0, [%1]" : "=&r"(old_v) : "r"(fp) : "memory");
        new_v = (old_v & ~clr_mask) | set_mask;
        if (new_v == old_v) {
            __asm__ volatile("clrex" ::: "memory");
            return;
        }
        __asm__ volatile("strex %0, %1, [%2]" : "=&r"(st) : "r"(new_v), "r"(fp) : "memory");
    } while (st != 0u);
    cp_dmb();
}

static inline void cp_set_flags(cdng_cp_ring_t *r, u32 mask) {
    cp_update_flags(r, 0u, mask);
}

/* Flush CP L1 + PL310 L2 dirty lines to DDR (608 B = 576 B ring + 32 B diag) so AP PCIe eDMA
 * (/dev/pcidma) reads coherent ring + Hook 3 telemetry. Clean slots[0..7]+diag (544 B @ +64) +
 * dsb sy BEFORE hdr (64 B @ +0) so AP fast_hdr never observes new head_seq before its slot! */
static __attribute__((noinline)) void cp_dcache_clean_ring(cdng_cp_ring_t *r) {
    cp_dmb();
    cp_dcache_clean_fn clean = cp_cache_clean_fn();
    if (clean != (cp_dcache_clean_fn)0) {
        cp_set_flags(r, CDNG_FLAG_CACHE_CLEAN);
        clean((u32)(uintptr_t)((u8 *)r + sizeof(cdng_ring_hdr_t)),
              CDNG_CP_RING_TOTAL_BYTES - sizeof(cdng_ring_hdr_t));
        __asm__ volatile("dsb sy" ::: "memory");
        clean((u32)(uintptr_t)r, sizeof(cdng_ring_hdr_t));
    }
}

/* Flush CP 2000 Hz Gyroscope/IMU Mlog ring (0x01A61640, 20,928 B) + wr_idx (0x0140D580, 64 B)
 * to DDR before publishing head_seq so AP /dev/pcidma never reads stale Cortex-A9 L1/PL310 lines
 * in Movie STBY (where stock TC_COLLO_notifyLMB skips 0x56df08 cache clean because mode != 0x509). */
static __attribute__((noinline)) void cp_dcache_clean_mlog(void) {
    cp_dcache_clean_fn clean = cp_cache_clean_fn();
    if (clean != (cp_dcache_clean_fn)0) {
        clean(CDNG_CP_MLOG_RING_CLEAN_VA, CDNG_CP_MLOG_RING_CLEAN_LEN);
        clean(CDNG_CP_MLOG_WR_IDX_CLEAN_VA, CDNG_CP_MLOG_WR_IDX_CLEAN_LEN);
    }
}

static __attribute__((noinline)) cdng_cp_ring_t *cp_boot_ring(void) {
    return (*(const volatile u32 *)(uintptr_t)CP_READY_A_VA == 1u &&
            *(const volatile u32 *)(uintptr_t)CP_READY_B_VA == 1u)
               ? cdng_ring() : (cdng_cp_ring_t *)0;
}

static __attribute__((noinline)) cdng_cp_ring_t *cp_active_ring(void) {
    cdng_cp_ring_t *r = cp_boot_ring();
    return (r != (cdng_cp_ring_t *)0 && r->hdr.magic == CDNG_RING_MAGIC) ? r : (cdng_cp_ring_t *)0;
}

static __attribute__((noinline)) u32 cp_is_movie_mode(void) {
    u32 live_mode = (*(const volatile u32 *)(uintptr_t)CP_LIVE_MODE_VA) & 0x700u;
    u32 sc        = *(const volatile u32 *)(uintptr_t)CP_SIZE_CLASS_VA;
    return (live_mode == 0u && (sc == 3u || sc == 5u)) ? 1u : 0u;
}

static inline u32 rd32_le(const u8 *p) {
    return (u32)p[0] | ((u32)p[1] << 8) | ((u32)p[2] << 16) | ((u32)p[3] << 24);
}

static inline void wr32_le(u8 *p, u32 v) {
    p[0] = (u8)(v & 0xFFu);
    p[1] = (u8)((v >> 8) & 0xFFu);
    p[2] = (u8)((v >> 16) & 0xFFu);
    p[3] = (u8)((v >> 24) & 0xFFu);
}

static inline u16 rd16_le(const u8 *p) {
    return (u16)((u32)p[0] | ((u32)p[1] << 8));
}

/* Known >4352 px Movie sensor modes on ILCE-7M4 (populated at [Image+0x4b8] during 0x431276
 * mode init BEFORE Frame 1): S35 4.6K (0x0821/0x0b21/0x0bc1 = 4736 px), 5.8K OG (0x0882 = 5888 px),
 * and 7K FF (0x0800/0x0820/0x0880/0x08a0/0x0bc2 = 7040 px). Safe modes: 2.3K (0x0b20/0x0bc0 = 2368),
 * 3.5K OG (0x5002 = 3520). Kept noinline to stay well inside .cp_ext_stream 32 KiB budget! */
static __attribute__((noinline)) u32 cp_exceeds_tdl2_sram(const u8 *img) {
    u16 global_cw = *(const volatile u16 *)(uintptr_t)CP_LIVE_CANVAS_W_VA;
    if (global_cw > CDNG_TDL2_MAX_CANVAS_W) {
        return 1u;
    }
    if (img != (const u8 *)0) {
        if (rd16_le(img + 0x13fcu) > CDNG_TDL2_MAX_CANVAS_W ||
            rd16_le(img + 0x140cu) > CDNG_TDL2_MAX_ACTIVE_W) {
            return 1u;
        }
        u32 sm = rd16_le(img + 0x4b8u);
        static const u16 k_over[11] = {
            0x0821u, 0x08c1u, 0x0b21u, 0x0bc1u,
            0x0882u,
            0x0800u, 0x0820u, 0x0880u, 0x08a0u, 0x08c0u, 0x0bc2u
        };
        for (u32 i = 0u; i < 11u; i++) {
            if (sm == k_over[i]) {
                return 1u;
            }
        }
    }
    return 0u;
}

static inline void cp_clear_flags(cdng_cp_ring_t *r, u32 mask) {
    cp_update_flags(r, mask, 0u);
}

static __attribute__((noinline)) void cp_maybe_clean_ring(cdng_cp_ring_t *r, u32 cnt) {
    if (cnt <= 4u || (cnt & 15u) == 0u) {
        cp_dcache_clean_ring(r);
    }
}

static __attribute__((noinline)) void cdng_clear_diag(cdng_cp_ring_t *r) {
    /* Zero contiguous hook3_diag (word 15) + slots[0..7] (words 16..143) + diag (words 144..151). */
    volatile u32 *p = (volatile u32 *)(void *)r;
    for (u32 i = 15u; i < (CDNG_CP_RING_TOTAL_BYTES >> 2); i++) {
        p[i] = 0u;
    }
    cdng_clear_pending();
}

static inline void cdng_ensure_init(cdng_cp_ring_t *r) {
    if (r->hdr.magic == CDNG_RING_MAGIC) {
        return;
    }
    r->hdr.version  = CDNG_RING_VERSION;
    r->hdr.capacity = CDNG_CP_RING_CAP;
    r->hdr.ring_va  = CDNG_CP_RING_VA;
    r->hdr.flags    = CDNG_FLAG_CP_READY;
    cdng_clear_diag(r);
    cp_dmb();
    r->hdr.magic    = CDNG_RING_MAGIC;
    cp_dcache_clean_ring(r);
}

static u32 check_cp_raw_phys(u32 phys_lo, u32 phys_hi, u32 buf_size) {
    if (buf_size == 0u || buf_size > 0x10000000u) {
        return CDNG_H3_REJ_BAD_SIZE;
    }
    if ((phys_lo & 7u) != 0u) {
        return CDNG_H3_REJ_BAD_ALIGN;
    }
    /* CP DMM Bank 2 (0x043E / 0x04C3 / 0x04C4 / 0x0608): 0x5_0000_0000 .. 0x5_7DFF_FFFF */
    if (phys_hi == CP_DMM_BANK2_HI && phys_lo <= CP_DMM_BANK2_SIZE - buf_size) {
        return CDNG_H3_REJ_NONE;
    }
    /* CP DMM Bank 1 (0x0295 / 0x0296 / 0x02D9): 0x8_0000_0000 .. 0x8_7FFF_FFFF */
    if (phys_hi == CP_DMM_BANK1_HI && phys_lo <= CP_DMM_BANK1_SIZE - buf_size) {
        return CDNG_H3_REJ_NONE;
    }
    /* Optional 32-bit CP RAM domain (used by offline tests / low-RAM buffers) */
    if (phys_hi == 0u && phys_lo >= CP_LOW_RAM_MIN && phys_lo <= CP_LOW_RAM_MAX - buf_size) {
        return CDNG_H3_REJ_NONE;
    }
    return CDNG_H3_REJ_BAD_PHYS;
}

static inline void cdng_pack_h3_diag(cdng_cp_ring_t *r, cdng_cp_diag_t *d,
                                     u32 reason, u32 hw_err, u32 enc) {
    if (reason != CDNG_H3_REJ_NONE && reason <= 8u) {
        d->hook3_rej_mask |= (1u << (reason - 1u));
    }
    r->hdr.hook3_diag = (d->hook3_rej_mask & 0xFFu) |
                        ((reason & 0xFFu) << 8) |
                        ((hw_err & 0xFFu) << 16) |
                        ((enc & 0xFFu) << 24);
}

/*
 * Hook 1 helper (called from 0x431cfc trampoline inside per-VD ImageParam_Sync::Create 0x4311f0):
 * Selects raw_enc_sel stored into Image+0x15f8 for Frame N+1 (1 VD ahead of Stage 1 Hook 2/4!).
 * Returns 2 (triggers stock 0x43af44 -> ENC_TYPE=15 uncompressed) ONLY when:
 *   - boot_ready == 1
 *   - mode == CDNG_MODE_ARM_RAW15 (2)
 *   - Movie mode (live_mode bits[10:8]==0 && size_class in {3, 5})
 *   - canvas_w <= TDL[2] 4352 px ceiling
 * Otherwise returns stock_val untouched WITHOUT clearing CDNG_FLAG_FORCED_SEL (v6.58 #375 fix:
 * Frame N+1 runs Hook 1 before Frame N drains Stage 1; clearing FORCED_SEL here caused the 50p
 * REC-stop purple stripe race!).
 */
u32 cdng_cp_select_raw_enc(u32 stock_val) {
    cdng_cp_ring_t *r = cp_active_ring();
    if (r == (cdng_cp_ring_t *)0) {
        return stock_val;
    }
    if (r->hdr.mode != CDNG_MODE_ARM_RAW15 || !cp_is_movie_mode() ||
        cp_exceeds_tdl2_sram((const u8 *)0)) {
        return stock_val;
    }
    cp_set_flags(r, CDNG_FLAG_FORCED_SEL);
    cp_maybe_clean_ring(r, ++r->hdr.sel_override_cnt);
    return 2u;
}

/*
 * Hook 4 helper (called from 0x43af50 trampoline right before `str.w r1, [fp, r0]` -> [Image+0x1470]):
 * v6.58 #375 3-layer purple-stripe fix: stock Movie mode NEVER uses ENC_TYPE=15 (B2R=OFF -> 2x
 * stretched purple/magenta-green L2 preview). Whenever stock_enc == 15 in Movie mode, ALWAYS
 * return 6 (RDC6) if canvas_w exceeds TDL[2] SRAM, else unconditionally return 16 (RAW16, B2R=ON)
 * without gating on mode/CDNG_FLAG_FORCED_SEL (airtight even if SET_CONFIG(0) lands between
 * Hook 2 and Hook 4). Still mode (!cp_is_movie_mode()) remains 100% untouched.
 */
u32 cdng_cp_override_enc_type(u32 stock_enc) {
    if (stock_enc != CDNG_ENC_TYPE_RAW15) {
        return stock_enc;
    }
    cdng_cp_ring_t *r = cp_active_ring();
    if (r == (cdng_cp_ring_t *)0 || !cp_is_movie_mode()) {
        return stock_enc;
    }
    if (cp_exceeds_tdl2_sram((const u8 *)0)) {
        cp_clear_flags(r, CDNG_FLAG_FORCED_SEL);
        return CDNG_ENC_TYPE_RDC6;
    }
    return CDNG_ENC_TYPE_RAW16;
}

static __attribute__((noinline)) void cp_disarm_img_raw15(u8 *img) {
    wr32_le(img + 0x15f8u, 0u);
    wr32_le(img + 0x42cu, 0u);
    img[0x430u] = 0u;
}

/*
 * Hook 2 helper (called per-frame from 0xa1ffe0 trampoline via 0x4399e8 -> 0xa1fefa before 0x42c724):
 *   1) Cold-boot / hot-toggle dynamic arming: sets Image+0x15f8 = 2 right on the live per-frame
 *      Image* (BEFORE 0x43af3a selects ENC_TYPE=15 -> Hook 4 rewrites to ENC_TYPE=16!), so arming
 *      takes effect on Frame 1 even when 0x431158 (Hook 1) already ran before REC start!
 *   2) Hot-disarm natural drain (v6.59 #3b fix): when mode != ARM_RAW15 in Movie mode, if the 1
 *      already-created Image_{K+1} enters with Image+0x15f8 == 2:
 *      - If cp_exceeds_tdl2_sram(img): keep emergency TDL[2] guard (cp_disarm_img_raw15 + FORCE_SB2)
 *        so >4352 px modes can NEVER reach RAW16 even during disarm.
 *      - Otherwise: DO NOT call cp_disarm_img_raw15(img)! Let Image_{K+1} drain naturally as valid
 *        RAW16 (Hook 4 @ 0x43af50 unconditionally rewrites 15 -> 16) while STILL promoting its DMM
 *        pool (0x043E for sc==3, 0x04C4 for HD compressed pools) + returning CDNG_PROMOTE_FORCE_SB2
 *        so its uncompressed RAW16 write never overflows a small compressed DMM pool!
 *      - Once Image_{K+2} enters with Image+0x15f8 != 2 (Hook 1 already stopped setting sel=2),
 *        clear CDNG_FLAG_FORCED_SEL and return stock_memid cleanly!
 *   3) DMM pool sizing & slot-depth safety (2.3K 0x0b20/0x0bc0 & 3.5K OG 0x5002):
 *      - size_class == 3 (3.5K OG 3520x2344x2 = 16.50 MB): promotes any < 26 MiB pool
 *        (0x0295/0x0296/0x04C3/0x04C4/0x02D9) -> 0x043E (31.47 MiB Bank 2); preserves 0x043E/0x043F/0x0608.
 *      - size_class == 5 (2.3K 2368x1322x2 = 6.26 MB): promotes small HD pools
 *        (0x0295/0x0296/0x04C3) -> 0x04C4 (12.66 MiB, 5x); preserves 0x043E/0x0608/0x04C4.
 *      - Always returns CDNG_PROMOTE_FORCE_SB2 (bit31) when active so r2 = 0 (sb = 2).
 */
u32 cdng_cp_promote_memid(u32 stock_memid, u8 *img) {
    cdng_cp_ring_t *r = cp_active_ring();
    if (r == (cdng_cp_ring_t *)0) {
        return stock_memid;
    }
    u32 mode = *(const volatile u32 *)&r->hdr.mode;
    if (!cp_is_movie_mode()) {
        cp_clear_flags(r, CDNG_FLAG_HIGH_FR | ((mode == CDNG_MODE_OFF) ? CDNG_FLAG_FORCED_SEL : 0u));
        return stock_memid;
    }
    u32 armed = (mode == CDNG_MODE_ARM_RAW15) ? 1u : 0u;
    if (!armed) {
        if (mode == CDNG_MODE_OFF && (r->hdr.flags & CDNG_FLAG_ARMED) == 0u) {
            cp_clear_flags(r, CDNG_FLAG_HIGH_FR);
        }
        if (img == (u8 *)0) {
            return stock_memid;
        }
        if (rd32_le(img + 0x15f8u) != 2u) {
            cp_clear_flags(r, CDNG_FLAG_FORCED_SEL);
            return stock_memid;
        }
        /* In-flight Image_{K+1} with sel == 2: fall through to TDL[2] guard & DMM promotion
         * WITHOUT calling cp_disarm_img_raw15(img) when <=4352 px. */
    }

    /* Hard TDL[2] SRAM ceiling guard (v6.57 Bug A): NEVER promote or force Image+0x15f8=2 when
     * canvas_w > 4352 or active_w > 4096 (S35 4.6K / 5.8K / 7K), and disarm stale sel==2! */
    if (cp_exceeds_tdl2_sram(img)) {
        cp_clear_flags(r, CDNG_FLAG_FORCED_SEL);
        if (img != (u8 *)0 && rd32_le(img + 0x15f8u) == 2u) {
            cp_disarm_img_raw15(img);
            return stock_memid | CDNG_PROMOTE_FORCE_SB2;
        }
        return stock_memid;
    }

    /* Per-frame dynamic arming (only when actively armed; draining Image_{K+1} already has sel==2):
     * set CDNG_FLAG_FORCED_SEL BEFORE writing Image+0x15f8 = 2. */
    if (armed && img != (u8 *)0) {
        cp_set_flags(r, CDNG_FLAG_FORCED_SEL);
        if (rd32_le(img + 0x15f8u) != 2u) {
            wr32_le(img + 0x15f8u, 2u);
            r->hdr.sel_override_cnt++;
        }
    }

    r->hdr.last_memid_in = stock_memid;
    u32 out = stock_memid;
    u32 sc  = *(const volatile u32 *)(uintptr_t)CP_SIZE_CLASS_VA;
    u32 is_hd_comp = (stock_memid == CDNG_DMM_UNIT_HD_COMP_A ||
                      stock_memid == CDNG_DMM_UNIT_HD_COMP_B ||
                      stock_memid == CDNG_DMM_UNIT_HD_COMP_C);
    u32 bumped = 1u;
    if (armed && r->hdr.memid_override != 0u) {
        /* Guard Movie mode against Still-only pools (0x043F / 0x0608); redirect safely to 0x043E */
        out = r->hdr.memid_override;
        if (out == CDNG_DMM_UNIT_RAW_28M || out == CDNG_DMM_UNIT_RAW_26M) {
            out = CDNG_DMM_UNIT_RAW_26M_A;
        }
    } else if (sc == 3u && (is_hd_comp ||
                            stock_memid == CDNG_DMM_UNIT_RAW_12M_A ||
                            stock_memid == CDNG_DMM_UNIT_RAW_12M_B)) {
        out = CDNG_DMM_UNIT_RAW_26M_A; /* 0x043E = 31.47 MiB Bank 2 (Movie-safe 2x Pool 0x8a) */
    } else if (sc != 3u && is_hd_comp) {
        out = CDNG_DMM_UNIT_RAW_12M_B; /* 0x04C4 = 12.66 MiB (5x in DmmCfg.bin) */
    } else {
        bumped = 0u;
    }
    if (bumped) {
        r->hdr.dmm_promote_cnt++;
    }
    r->hdr.last_memid_out = out;
    cp_maybe_clean_ring(r, r->hdr.dmm_promote_cnt);
    return (out & 0x7FFFFFFFu) | CDNG_PROMOTE_FORCE_SB2;
}

/*
 * Hook 3 helper (called from 0x43b54c trampoline AFTER stock 0x452a68 StartL2 inside 0x43b148):
 * Runs unconditionally on every SeqVD_CAM_2FrameFlow Step 2 frame on retail cameras at VD start
 * (t = 0 ms, right as HW L1 begins writing Image_K into phys[K % 2]).
 *
 * v6.18 1-VD Deferred Publish (Option B — zero new CP hooks, zero ISR risk):
 *   - Stashes newly validated Image_K into cdng_pending() (0x00117080, commit_lo = pending_valid).
 *   - Publishes the previously stashed Image_{K-1} (whose L1 write completed 1 VD ago and whose
 *     phys[(K-1)%2] buffer will not be overwritten until VD K+2 -> full 1.0*T_frame tear-free DDR
 *     window across all 6 resolutions & all frame rates, eliminating both horizontal tearing and
 *     Frame #1 RAW16 half-written corruption!).
 *   - Safety guards:
 *       * VD 0 (pending_valid == 0): stashes Image_0 without publishing.
 *       * Format change (canvas_w / canvas_h / enc_type changed): discards stale pending without
 *         publishing and stashes Image_K (prevents STBY RDC6 -> RAW16 or resolution-switch leaks).
 *       * Same-phys guard (new_phys == pending.phys): refuses to publish buffer being overwritten,
 *         increments drop_count, and replaces pending with Image_K.
 *       * Disarm / SET_CONFIG / RESET_STATS / boot init / rejection: clears pending_valid = 0.
 */
void cdng_cp_publish_frame(const u8 *img) {
    if (img == (const u8 *)0) {
        return;
    }
    cdng_cp_ring_t *r = cp_active_ring();
    if (r == (cdng_cp_ring_t *)0) {
        return;
    }
    cdng_frame_desc_t *pend = cdng_pending();
    u32 ep = *(const volatile u32 *)&pend->commit_hi;
    cp_dmb();
    if (*(const volatile u32 *)&r->hdr.mode == CDNG_MODE_OFF) {
        return;
    }

    cdng_cp_diag_t *d = (cdng_cp_diag_t *)(r + 1);
    d->hook3_calls++;

    u32 hw_err   = (u32)img[0x11f6u];
    u32 wh       = rd32_le(img + 0x13fcu);
    u16 canvas_w = (u16)(wh & 0xFFFFu);
    u16 canvas_h = (u16)(wh >> 16);
    u32 enc_type = rd32_le(img + 0x1470u);

    /* Compute 64-bit physical address = [img+0x3e0..0x3e4] + [img+0x420..0x424]
     * (exact arithmetic verified at 0x43af0c..0x43af36 and 0x4538ec..0x453908). */
    u32 base_lo = rd32_le(img + 0x3e0u);
    u32 base_hi = rd32_le(img + 0x3e4u);
    u32 off_lo  = rd32_le(img + 0x420u);
    u32 off_hi  = rd32_le(img + 0x424u);
    u32 phys_lo = base_lo + off_lo;
    u32 carry   = (phys_lo < base_lo) ? 1u : 0u;
    u32 phys_hi = base_hi + off_hi + carry;
    u32 tot_sz  = rd32_le(img + 0x3e8u);
    u32 buf_sz  = (tot_sz >= off_lo) ? (tot_sz - off_lo) : 0u;

    d->last_wh       = wh;
    d->last_phys_lo  = phys_lo;
    d->last_phys_hi  = phys_hi;
    d->last_buf_sz   = buf_sz;
    d->last_enc_seen = enc_type;

    u32 line_bytes = (enc_type >= 13u && enc_type <= 16u) ? ((u32)canvas_w << 1) : (u32)canvas_w;
    u32 rej = CDNG_H3_REJ_NONE;
    if (!cp_is_movie_mode()) {
        cp_clear_flags(r, CDNG_FLAG_HIGH_FR);
        rej = CDNG_H3_REJ_NOT_MOVIE;
    } else if (hw_err != 0u) {
        /* Stock 0x452a68 updated [Image+0x11f6]: non-zero means HW error / aborted frame. */
        rej = CDNG_H3_REJ_HW_ERR;
    } else if (canvas_w < 64u || canvas_h < 64u ||
               (enc_type == CDNG_ENC_TYPE_RDC6 &&
                ((canvas_w & 63u) != 0u || (canvas_h & 1u) != 0u))) {
        rej = CDNG_H3_REJ_BAD_GEOM;
    } else {
        if (enc_type == CDNG_ENC_TYPE_RDC6) {
            u32 rdc_sz = line_bytes * (u32)canvas_h;
            if (rdc_sz > buf_sz) {
                rej = CDNG_H3_REJ_BAD_SIZE;
            } else {
                buf_sz = rdc_sz;
            }
        }
        if (rej == CDNG_H3_REJ_NONE) {
            rej = check_cp_raw_phys(phys_lo, phys_hi, buf_sz);
        }
    }

    if (rej != CDNG_H3_REJ_NONE) {
        cdng_clear_pending();
        if (rej != CDNG_H3_REJ_NOT_MOVIE) {
            r->hdr.drop_count++;
        }
        cdng_pack_h3_diag(r, d, rej, hw_err, enc_type);
        goto done_clean;
    }

    cdng_pack_h3_diag(r, d, CDNG_H3_REJ_NONE, 0u, enc_type);

    /* 1-VD Deferred Publish: emit previously stashed Image_{K-1} iff valid, epoch-matched,
     * format-matched, and residing in a different physical buffer from incoming Image_K. */
    if (*(const volatile u32 *)&pend->commit_lo != 0u &&
        pend->seq == ep &&
        *(const u32 *)(const void *)&pend->canvas_w == wh &&
        pend->enc_type == (u8)enc_type) {
        if (pend->phys_lo == phys_lo && pend->phys_hi == phys_hi) {
            /* Degenerate single-buffer overwrite guard: never publish buffer actively written by L1. */
            r->hdr.drop_count++;
        } else {
            u32 seq = r->hdr.head_seq + 1u;
            if (seq == 0u) {
                seq = 1u;
            }
            cdng_frame_desc_t *slot = &r->slots[(seq - 1u) & (CDNG_CP_RING_CAP - 1u)];

            /* Clean 2000 Hz Gyro Mlog ring + wr_idx and verify epoch BEFORE writing slot/head_seq
             * so a concurrent SET_CONFIG(0)+RESET_STATS can never leave an orphan committed slot! */
            cp_dcache_clean_mlog();
            if (!cdng_epoch_live(r, pend, ep)) {
                return;
            }

            /* Torn-read protocol: clear commit_lo, barrier, copy payload words [2..14],
             * commit_hi, barrier, commit_lo (scrub commit_lo/commit_hi on late epoch abort). */
            slot->commit_lo = 0u;
            cp_dmb();
            const u32 *src_w = &pend->phys_lo;
            u32 *dst_w       = &slot->phys_lo;
            for (u32 i = 0u; i < 13u; i++) {
                dst_w[i] = src_w[i];
            }
            slot->seq       = seq;
            slot->commit_hi = seq;
            cp_dmb();
            slot->commit_lo = seq;
            cp_dmb();
            if (!cdng_epoch_live(r, pend, ep)) {
                slot->commit_lo = 0u;
                slot->commit_hi = 0u;
                cp_dmb();
                return;
            }
            d->hook3_pub_ok++;
            r->hdr.last_enc_type = enc_type;
            r->hdr.head_seq      = seq;
        }
    }

    /* Stash incoming Image_K into pending descriptor for publication on VD K+1. */
    u32 raw_sel    = rd32_le(img + 0x15f8u);
    u32 dmm_stride = rd32_le(img + 0x42cu);
    /* v6.58 PASSIVE_TAP (RDC6): publish live sensor_mode ([Image+0x4b8]) in upper 16 bits of
     * dmm_stride while keeping lower 16 bits intact; line_bytes carries exact CamRdc DRAM
     * row stride (width % 64 == 0) and buf_size == line_bytes * height (height % 2 == 0). */
    if (enc_type == CDNG_ENC_TYPE_RDC6 && raw_sel == 0u) {
        dmm_stride = (dmm_stride & 0xFFFFu) | ((u32)(*(const u16 *)(const void *)(img + 0x4b8u)) << 16);
    }

    pend->phys_lo    = phys_lo;
    pend->phys_hi    = phys_hi;
    pend->buf_size   = buf_sz;
    pend->line_bytes = line_bytes;
    u32 *dst_geom32  = (u32 *)(void *)&pend->canvas_w;
    for (u32 i = 0u; i < 5u; i++) {
        dst_geom32[i] = rd32_le(img + 0x13fcu + (i << 2));
    }
    pend->enc_type   = (u8)enc_type;
    pend->raw_sel    = (u8)raw_sel;
    pend->bit_depth  = img[0x4ceu];
    pend->engine     = img[0x438u];
    pend->frame_id   = rd32_le(img + 0x15dcu);
    pend->frame_meta = rd32_le(img + 0x15e0u);
    pend->dmm_stride = dmm_stride;
    pend->seq        = ep;
    cp_dmb();
    if (!cdng_epoch_live(r, pend, ep)) {
        return;
    }
    *(volatile u32 *)&pend->commit_lo = 1u;

done_clean:
    cp_dcache_clean_ring(r);
}

/*
 * Pre-check counterpart for 0x30c414 (matches mainline og_cp_is_ogcp_req / dcal):
 * Accepts 20B CMD 0x4000 'CDNG' packets ({0xFE,'C','D'} @ +0x08..+0x0a, 'CDNG' @ +0x10).
 * Returns 1 if packet is 'CDNG' (caller returns 0 = valid), 0 for passthrough to stock/OGCP/DCAL.
 */
__attribute__((noinline)) u32 cdng_cp_ipc_precheck(const u8 *req) {
    if (req == (const u8 *)0) {
        return 0u;
    }
    if ((rd32_le(req + 8u) & 0x00FFFFFFu) == CDNG_IPC_TAG24 &&
        rd32_le(req + 16u) == CDNG_IPC_MAGIC) {
        return 1u;
    }
    return 0u;
}

/*
 * CMD 0x4000 'CDNG' IPC handler (chained into 0x3042e8 alongside OGCP / DCAL).
 * Exact Sony/mainline 20-byte request & 12-byte reply wire format (compatible with AP 0x35ed6e0):
 *   Request (20 B):
 *     req+0x00: u32 hdr   (0x40000005)
 *     req+0x04: u32 seq   (0x8000xxxx)
 *     req+0x08..0x0a: { 0xFE, 'C', 'D' } (CDNG_IPC_TAG24)
 *     req+0x0b: u8  op    (0=GET_STATE, 1=SET_CONFIG, 2=GET_RING, 3=RESET_STATS)
 *     req+0x0c: u32 arg   (SET_CONFIG: mode[7:0] | (memid_override[15:0] << 8))
 *     req+0x10: u32 magic ('CDNG')
 *   Reply (12 B):
 *     rep[0] = (rd32(req) & 0xFFFF0000u) | 1u  (0x40000001)
 *     rep[1] = rd32(req + 4u)                  (echoed seq)
 *     rep[2] = val
 *
 * Returns 1 if packet was 'CDNG' (handled + 12B replied), 0 if not 'CDNG' (passthrough).
 */
u32 cdng_cp_ipc_handle(const u8 *req) {
    if (!cdng_cp_ipc_precheck(req)) {
        return 0u;
    }

    u32 val = CDNG_IPC_ERR_BAD_OP;

    cdng_cp_ring_t *r = cp_boot_ring();
    if (r == (cdng_cp_ring_t *)0) {
        val = CDNG_IPC_ERR_NOT_READY;
    } else {
        cdng_ensure_init(r);
        r->hdr.ipc_req_count++;

        u8  op  = req[11];
        u32 arg = rd32_le(req + 12u);
        if (op <= CDNG_IPC_OP_RESET_STATS) {
            val = CDNG_IPC_ERR_BAD_ARG;
        }

        if (op == CDNG_IPC_OP_GET_STATE) {
            /* Word offsets into contiguous [ring (576 B) + diag (32 B)] @ CDNG_CP_RING_VA */
            #define CDNG_HDR_W(f)  ((u8)(__builtin_offsetof(cdng_ring_hdr_t, f) >> 2))
            #define CDNG_DIAG_W(f) ((u8)((sizeof(cdng_cp_ring_t) + __builtin_offsetof(cdng_cp_diag_t, f)) >> 2))
            static const u8 k_state_w[17] = {
                0u,
                CDNG_HDR_W(head_seq),         /* 1 */
                CDNG_HDR_W(last_memid_out),   /* 2 */
                CDNG_HDR_W(drop_count),       /* 3 */
                CDNG_HDR_W(ipc_req_count),    /* 4 */
                CDNG_HDR_W(sel_override_cnt), /* 5 */
                CDNG_HDR_W(dmm_promote_cnt),  /* 6 */
                CDNG_HDR_W(last_memid_in),    /* 7 */
                0u,                           /* 8: live_mode | size_class */
                CDNG_DIAG_W(hook3_calls),     /* 9 */
                CDNG_HDR_W(hook3_diag),       /* 10 */
                CDNG_DIAG_W(last_wh),         /* 11 */
                CDNG_DIAG_W(last_phys_lo),    /* 12 */
                CDNG_DIAG_W(last_phys_hi),    /* 13 */
                CDNG_DIAG_W(last_buf_sz),     /* 14 */
                CDNG_DIAG_W(hook3_pub_ok),    /* 15 */
                CDNG_DIAG_W(hook3_rej_mask),  /* 16 */
            };
            #undef CDNG_HDR_W
            #undef CDNG_DIAG_W
            if (arg == 0u) {
                val = (r->hdr.flags & 0xFFu) |
                      ((r->hdr.mode & 0xFFu) << 8) |
                      ((r->hdr.last_enc_type & 0xFFu) << 16) |
                      ((r->hdr.drop_count & 0xFFu) << 24);
            } else if (arg == 8u) {
                u32 lm = *(const volatile u32 *)(uintptr_t)CP_LIVE_MODE_VA;
                u32 sc = *(const volatile u32 *)(uintptr_t)CP_SIZE_CLASS_VA;
                val = ((lm & 0xFFFFu) << 16) | (sc & 0xFFFFu);
            } else if (arg <= 16u) {
                val = ((const volatile u32 *)(const void *)r)[k_state_w[arg]];
            }
        } else if (op == CDNG_IPC_OP_SET_CONFIG) {
            u32 mode = arg & 0xFFu;
            if (mode <= CDNG_MODE_ARM_RAW15) {
                u32 high_fr = (mode != CDNG_MODE_OFF &&
                               (arg & CDNG_CFG_ARG_HIGH_FR) != 0u &&
                               cp_is_movie_mode()) ? CDNG_FLAG_HIGH_FR : 0u;
                r->hdr.mode = CDNG_MODE_OFF;
                cp_dmb();
                cdng_clear_pending();
                r->hdr.memid_override = (arg >> 8) & 0xFFFFu;
                cp_update_flags(r,
                                ~(CDNG_FLAG_FORCED_SEL | CDNG_FLAG_CACHE_CLEAN),
                                CDNG_FLAG_CP_READY |
                                ((mode != CDNG_MODE_OFF) ? CDNG_FLAG_ARMED : 0u) |
                                high_fr);
                r->hdr.mode = mode;
                cp_dcache_clean_ring(r);
                val = CDNG_IPC_OK;
            }
        } else if (op == CDNG_IPC_OP_GET_RING) {
            if (arg == 0u) {
                val = CDNG_CP_RING_VA;
            } else if (arg == 1u) {
                val = (CDNG_CP_RING_BYTES & 0xFFFFu) |
                      ((CDNG_CP_RING_CAP & 0xFFu) << 16) |
                      ((CDNG_RING_VERSION & 0xFFu) << 24);
            }
        } else if (op == CDNG_IPC_OP_RESET_STATS && r->hdr.mode == CDNG_MODE_OFF) {
            /* Zero hdr words [4..10]: head_seq..last_enc_type */
            for (u32 i = 4u; i <= 10u; i++) {
                ((volatile u32 *)(void *)r)[i] = 0u;
            }
            cp_clear_flags(r, CDNG_FLAG_FORCED_SEL | CDNG_FLAG_HIGH_FR);
            cdng_clear_diag(r);
            cp_dcache_clean_ring(r);
            val = CDNG_IPC_OK;
        }
    }

    u32 rep[3];
    rep[0] = (rd32_le(req) & 0xFFFF0000u) | 1u;
    rep[1] = rd32_le(req + 4u);
    rep[2] = val;
    u32 chan = ((cp_ipc_chan_fn)CP_IPC_CHAN_FN)(req);
    ((cp_ipc_reply_fn)CP_IPC_REPLY_FN)(rep, sizeof(rep), chan);
    return 1u;
}
