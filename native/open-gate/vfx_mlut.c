/*
 * Native VFX MLUT (17x17x17 3D-LUT + Built-in Look + EI Gain) engine for ILCE-7M4.
 * Ported from xcsilent/a7iv-video-extensions (Apache-2.0, commit 32c744a) onto
 * unified main CP extension space (.stream @ 0x01566010..0x01568000, bridges @ 0x01045720+).
 *
 * Freestanding Thumb-2 C: no .data, no .bss, no libgcc division helpers.
 */
#include <stdint.h>

typedef uint32_t u32;
typedef uint64_t u64;
typedef int32_t  s32;

typedef s32  (*fn_act_tsk_t)(s32 tskid);
typedef s32  (*fn_clr_int_t)(s32 intno);
typedef s32  (*fn_ena_int_t)(u32 intno);
typedef s32  (*fn_dmac_open_t)(u32 ch);
typedef s32  (*fn_vfx_handle_ch_t)(s32 type, u32 handle, u32 *ch);
typedef u32  (*fn_mlut_apply_desc_t)(u32 ch, const u32 *desc);
typedef s32  (*fn_uipc_alloc_t)(u32 qid, void **msg, u32 sz, u32 flg);
typedef void (*fn_uipc_set_src_t)(void *msg, u32 qid);
typedef s32  (*fn_uipc_send_t)(u32 qid, void *msg);
typedef s32  (*fn_uipc_free_t)(u32 qid, void *msg);
typedef s32  (*fn_mtx_t)(s32 mtxid);
typedef u32  (*fn_get_lookname_t)(u32 a1, u32 a2, u32 a3, u32 a4, u32 a5);
typedef s32  (*fn_mlut_exec_cmd_t)(const u32 *msg);
typedef s32  (*fn_os_sleep_t)(u32 ms);

#define CP_ACT_TSK         ((fn_act_tsk_t)0x005567D8u)
#define CP_OS_SLEEP        ((fn_os_sleep_t)0x0055BAF4u) /* ARM-mode OS_Sleep (bit0 MUST be 0!) */
#define CP_CLR_INT         ((fn_clr_int_t)0x00576EFCu)
#define CP_ENA_INT         ((fn_ena_int_t)0x0054C984u)
#define CP_DMAC_OPEN       ((fn_dmac_open_t)0x00AD71FDu)
#define CP_VFX_HANDLE_CH   ((fn_vfx_handle_ch_t)0x004B56A1u)
#define CP_MLUT_APPLY_DESC ((fn_mlut_apply_desc_t)0x00A64A3Bu)
#define CP_UIPC_ALLOC      ((fn_uipc_alloc_t)0x004CC3ADu)
#define CP_UIPC_SET_SRC    ((fn_uipc_set_src_t)0x00ACC4D3u)
#define CP_UIPC_SEND       ((fn_uipc_send_t)0x004CBCE1u)
#define CP_UIPC_FREE       ((fn_uipc_free_t)0x004CC4A9u)
#define CP_LOCK_MTX        ((fn_mtx_t)0x00549D64u) /* loc_mtx (blocking, matches 0x425f1e); 0x549F50 is pol_mtx! */
#define CP_UNLOCK_MTX      ((fn_mtx_t)0x00549908u)
#define CP_GET_LOOKNAME    ((fn_get_lookname_t)0x00458D69u)

#define MLUT_TASK_ID       160
#define MLUT_DMAC_CH       5u
#define MLUT_DMAC_IRQ      0x17Fu
#define MLUT_UIPC_QID      0x02AE085Au
#define MLUT_USER_BYTES    0xBB80u
#define MLUT_USER_WORDS    0x2EE0u
#define MLUT_CONFIG_WORDS  31u
#define MLUT_CONFIG_ENABLE 0x4C334443u
#define A7M4_MLUT_OP_SET_EI_GAIN 5u /* Mainline ABI: op=4 is CUSTOM_LOG_MODE, op=5 is Cine EI gain */
#define MLUT_DMA_CHAIN     0x01FFCC44u
#define CP_DESIRED_STATE_G 0x010FE5D0u
#define CP_DESIRED_MTX_ID  30
#define MLUT_FW_STATE      ((volatile u32 *)0x01451B0Cu)
#define MLUT_FW_LOOK       ((volatile u32 *)0x01451B10u)
#define MLUT_OFF_STAGE     ((volatile u32 *)0x01451B1Cu)
#define MLUT_FW_TAG        ((volatile u32 *)0x01451B20u)
#define MLUT_DMA_PENDING   ((volatile uint8_t *)0x014F727Eu)
/* Zero-initialized CP BSS tail (0x01566000..0x01566040, auto-zeroed by native 0x574CE0). */
#define MLUT_DMA_SENT      ((volatile u32 *)0x01566010u)
#define MLUT_DMA_DONE      ((volatile u32 *)0x01566014u)
#define MLUT_PRE_HANDLE    ((volatile u32 *)0x01566018u)
#define MLUT_DISPLAY_OFF   ((volatile u32 *)0x0156601Cu)
#define MLUT_DIAG          ((volatile u32 *)0x01566020u) /* [0..6] = 0x20..0x3B */
#define MLUT_DMA_ORIG_CB   ((volatile u32 *)0x0156603Cu)
/* Main 6.42: VEF Album Movie Playback 3D-LUT state in free CP BSS tail (0x01566800..0x0156682F,
 * within header bss_sz end 0x01568000 before early L1, explicitly zeroed in k60_mlut_boot_init
 * before any VFX/VEF task runs). Strictly disjoint from Camera Shooting state (0x01566010..0x0156603F),
 * DCAL (0x01566040..0x0156657F), reserved v6.43 slots (0x01566580..0x015667DF), and K60_COPY1_SAVE_VA (0x015667E0). */
#define VEF_MLUT_DMA_CB    0x0064A3F7u /* Sole VEF PathProcessPbResize DMA completion callback */
#define VEF_MLUT_CH_MASK   ((volatile u32 *)0x01566800u) /* bit[ch] = 1 while VEF owns ch 0..3 */
#define VEF_MLUT_HANDLE    ((volatile u32 *)0x01566804u) /* active VEF VFX handle */
#define VEF_MLUT_DMA_SENT  ((volatile u32 *)0x01566808u) /* VEF DMA jobs posted */
#define VEF_MLUT_DMA_DONE  ((volatile u32 *)0x0156680Cu) /* VEF DMA jobs completed (Task 160) */
#define VEF_MLUT_LOOK      ((volatile u32 *)0x01566810u) /* u32[4] active lookname per ch 0..3 */
#define VEF_MLUT_DIAG      ((volatile u32 *)0x01566820u) /* [0]=set [1]=off [2]=frame [3]=last */
/* Native ISP custom Log profile (0=Stock S-Log3, 1=ARRI LogC3/AWG3, 2=RED Log3G10/RWG,
 * 3=Panasonic V-Log/V-Gamut, 4=FUJIFILM F-Log2/F-Gamut, 5=FUJIFILM F-Log2 C/F-Gamut C). */
#define CUSTOM_LOG_MODE     ((volatile u32 *)0x01566830u)
/* VEF Album Playback L1D bypass flag (1 = Custom Log 0x41..0x45 clip only; 0 = Sony S-Log3 0x54/0x55). */
#define VEF_MLUT_BYPASS_L1D ((volatile u32 *)0x01566834u)
/* Cine EI / Cine EI Quick runtime state & saved Display LUT look in free boot-zeroed CP BSS tail
 * (0x01567FC0..0x01567FD3: 8 B past OG_SGC_SHADOW_R end 0x01567FB8, 44 B before early L1 0x01568000). */
typedef struct {
    u32 active;   /* 0 = inactive (unity 1.0x), 1 = Cine EI / Cine EI Quick active */
    u32 ei;       /* target Exposure Index (160..51200) */
    u32 base_iso; /* 800 or 3200 */
    u32 seq;      /* monotonic op=5 update counter */
} cp_ei_state_t;
#define MLUT_EI_STATE      ((volatile cp_ei_state_t *)0x01567FC0u)
#define MLUT_SAVED_LOOK    ((volatile u32 *)0x01567FD0u)
/* v6.15: Task 160 generation tag, bounded per-core drain_hold counter, self-heal telemetry,
 * & Camera VFX owner handle in boot-zeroed CP BSS tail (0x01567FD4..0x01567FE3; 28 B still free before L1 @ 0x01568000). */
#define MLUT_TASK160_GEN   ((volatile u32 *)0x01567FD4u)
#define MLUT_DRAIN_CNT     ((volatile u32 *)0x01567FD8u) /* packed uint8_t[4], one counter per core 0..3 */
#define MLUT_HEAL_CNT      ((volatile u32 *)0x01567FDCu)
#define MLUT_CAM_HANDLE    ((volatile u32 *)0x01567FE0u) /* active Camera VFX handle owning MLUT */
#define MLUT_EXEC_CB_RC    ((volatile s32 *)0x01567FE4u) /* Task 160 capture-cb rc */
/* v6.16: 16B per-core diagnostic latch (Core 0: [0..1] @ 0x01567FE8..EF, Core 1: [2..3] @ 0x01567FF0..F7). */
#define MLUT_CORE_DIAG     ((volatile u32 *)0x01567FE8u)
/* v6.18: SyncTask MLUT_RESET <-> Task 160 drain handshake in final 8 B of boot-zeroed CP BSS tail
 * (0x01567FF8..0x01567FFF, zeroed by k60_mlut_boot_init() & native BSS clear 0x574CE0 < L1 @ 0x01568000). */
#define MLUT_T160_BUSY     ((volatile u32 *)0x01567FF8u)
#define MLUT_CLOSING       ((volatile u32 *)0x01567FFCu)
#define MLUT_OP3_IDEMPOTENT 4u /* bit2 in LUT1 op=3 msg[5]: skip g[0x94]++ if (phys, size) unchanged */
#define MLUT_MSG_HAS_GEN   0x80000000u
#define MLUT_GEN_MASK      0x3FFFFFFFu
#define R356_FF_FLAG_PTR   ((const volatile u32 *)0x00116AE0u)
#define OG_PROXY_DIRTY_PTR ((volatile u32 *)0x00117198u)
#define R356_TCALC_BASE_FN ((void (*)(u32 *))0x00113215u)

#define VFX_BASE_TBL       ((const u32 *)0x00D54FECu)
#define VFX_SH1100_TBL     ((volatile u32 *)0x01464600u)
#define VFX_CH_TBL         ((const volatile u32 *)0x01464640u) /* 4 x {u32 handle, u32 active} (0x4b5250/4b56ec/4b57f0) */
#define VFX_CLK_EN_REG     ((const volatile u32 *)0xF5410828u) /* bit(8+ch) cleared in sub_49F588 before sub_491F40 clock gate */
#define VFX_SH_DUMMY       ((volatile u32 *)0x014645ECu)
#define MLUT_DUMMY_RB      ((volatile u32 *)0x0145C5C8u)
#define MLUT_DBG_OVERRIDE  ((volatile uint8_t *)0x0143C9F5u)
#define MLUT_ON_DESC_TBL   0x0145EDC8u

struct ddr_map_entry {
    u64 cp_base;
    u64 cp_alias;
    u64 ap_base;
    u64 size;
};
#define CP_DDR_MAP_TBL     ((const struct ddr_map_entry *)0x00B9B5B0u)

static inline void dsb_sy(void) {
    __asm__ volatile ("dsb sy" ::: "memory");
}

static __attribute__((noinline)) s32 ch_to_range(u32 ch, u32 *lo, u32 *hi) {
    if (ch <= 3u) { *lo = ch; *hi = ch; return 0; }
    if (ch == 4u) { *lo = 0u; *hi = 3u; return 0; }
    if (ch == 5u) { *lo = 0u; *hi = 1u; return 0; }
    if (ch == 6u) { *lo = 2u; *hi = 3u; return 0; }
    return 1;
}

static __attribute__((noinline)) u32 mlut_core_live(u32 core) {
    return (core < 4u &&
            VFX_CH_TBL[core * 2u + 1u] != 0u &&
            (*VFX_CLK_EN_REG & (1u << (8u + core))) != 0u) ? 1u : 0u;
}

static __attribute__((noinline)) u32 mlut_core_armed(u32 core) {
    return (mlut_core_live(core) && ((VFX_SH1100_TBL[core] >> 21) & 1u) != 0u) ? 1u : 0u;
}

static __attribute__((noinline)) u32 mlut_all_cores_live(u32 ch) {
    u32 lo = 0u, hi = 0u;
    if (ch_to_range(ch, &lo, &hi) != 0)
        return 0u;
    for (u32 i = lo; i <= hi; ++i) {
        if (!mlut_core_live(i))
            return 0u;
    }
    return 1u;
}

static __attribute__((noinline)) u32 mlut_all_cores_armed(u32 ch) {
    u32 lo = 0u, hi = 0u;
    if (ch_to_range(ch, &lo, &hi) != 0)
        return 0u;
    for (u32 i = lo; i <= hi; ++i) {
        if (!mlut_core_armed(i))
            return 0u;
    }
    return 1u;
}

static __attribute__((noinline)) void mlut_bump_gen(void) {
    u32 cpsr;
    __asm__ volatile("mrs %0, cpsr\ncpsid i" : "=r"(cpsr) :: "memory");
    *MLUT_TASK160_GEN = *MLUT_TASK160_GEN + 1u;
    dsb_sy();
    __asm__ volatile("msr cpsr_c, %0" :: "r"(cpsr) : "memory");
}

static inline volatile u32 *mlut_reg(u32 core, u32 off) {
    return (volatile u32 *)(0xF4009000u + (core << 20) + off);
}

/* v6.15: Strictly per-core MLUT MMIO helpers (physical cores 0..3 ONLY — ZERO reads or RMW on
 * write-broadcast alias 0xF4509000 / 0xF4409000 / 0xF4609000!). */
static __attribute__((noinline)) void mlut_wr_core(u32 core, u32 off, u32 val) {
    volatile u32 *p = mlut_reg(core, off);
    *p = val;
    *MLUT_DUMMY_RB = *p;
    dsb_sy();
}

static __attribute__((noinline)) void mlut_or_core(u32 core, u32 off, u32 mask) {
    volatile u32 *p = mlut_reg(core, off);
    *p = *p | mask;
    *MLUT_DUMMY_RB = *p;
    dsb_sy();
}

static __attribute__((noinline)) void mlut_clkrst_init_core(u32 core) {
    static const uint8_t offs[4] = { 0x04u, 0x0Cu, 0x08u, 0x00u };
    for (u32 i = 0u; i < 4u; ++i) {
        volatile u32 *p = mlut_reg(core, offs[i]);
        *p = *p | 1u;
        *p = *p | 0x10000u;
        *MLUT_DUMMY_RB = (*p >> 16) & 1u;
        dsb_sy();
    }
}

static __attribute__((noinline)) void mlut_clkrst_start_core(u32 core) {
    mlut_or_core(core, 0x04u, 1u);
    mlut_or_core(core, 0x0Cu, 1u);
    mlut_or_core(core, 0x08u, 1u);
    mlut_or_core(core, 0x00u, 1u);
}

static __attribute__((noinline)) void mlut_clkrst_stop(u32 ch) {
    u32 lo = 0u, hi = 0u;
    if (ch_to_range(ch, &lo, &hi) != 0)
        return;
    for (u32 i = lo; i <= hi; ++i) {
        if (!mlut_core_live(i))
            continue;
        mlut_or_core(i, 0x04u, 1u);
        mlut_or_core(i, 0x0Cu, 1u);
    }
}

static __attribute__((noinline)) void vfx_set_sh1100_bit(u32 ch, u32 bit, u32 val) {
    u32 lo = 0u, hi = 0u;
    u32 mask = 1u << bit;
    if (ch_to_range(ch, &lo, &hi) != 0)
        return;
    u32 cpsr;
    __asm__ volatile("mrs %0, cpsr\ncpsid i" : "=r"(cpsr) :: "memory");
    for (u32 i = lo; i <= hi; ++i) {
        u32 cur = VFX_SH1100_TBL[i];
        u32 next = val ? (cur | mask) : (cur & ~mask);
        volatile u32 *reg = (volatile u32 *)(VFX_BASE_TBL[i] + 0x1100u);
        *reg = next;
        VFX_SH1100_TBL[i] = next;
        *VFX_SH_DUMMY = *reg;
        dsb_sy();
    }
    __asm__ volatile("msr cpsr_c, %0" :: "r"(cpsr) : "memory");
}

static u32 vfx_all_bit21_set(u32 ch) {
    u32 lo = 0, hi = 0;
    if (ch_to_range(ch, &lo, &hi) != 0)
        return 0u;
    for (u32 i = lo; i <= hi; ++i) {
        if (((VFX_SH1100_TBL[i] >> 21) & 1u) == 0u)
            return 0u;
    }
    return 1u;
}

static __attribute__((noinline)) s32 resolve_handle(const u32 *handle_ptr, u32 *ch_out) {
    if (!handle_ptr)
        return 1;
    u32 handle = *handle_ptr;
    if (CP_VFX_HANDLE_CH(0, handle, ch_out) == 0)
        return 0;
    return CP_VFX_HANDLE_CH(1, handle, ch_out);
}

static void mlut_zero_subblock(u32 ch, u32 desc_id) {
    static const u32 zeros[4] = { 0u, 0u, 0u, 0u };
    u32 lo = 0u, hi = 0u;
    if (ch_to_range(ch, &lo, &hi) != 0)
        return;
    for (u32 idx = 0u; idx < 19u; ++idx) {
        const u32 *slot = (const u32 *)(MLUT_ON_DESC_TBL + idx * 0x90u);
        if (slot[0] == desc_id) {
            u32 desc[3];
            desc[0] = slot[1];
            desc[1] = (u32)(uintptr_t)zeros;
            desc[2] = slot[3];
            if (desc[2] <= 4u) {
                for (u32 i = lo; i <= hi; ++i)
                    CP_MLUT_APPLY_DESC(i, desc);
            }
            return;
        }
    }
}

static s32 mlut_uipc_post_ex(u32 w0, u32 w1, u32 w2, u32 w3, u32 w5, u32 w6, u32 l3d_on, u32 w13) {
    void *buf = 0;
    s32 rc = CP_UIPC_ALLOC(MLUT_UIPC_QID, &buf, 0x38u, 0u);
    MLUT_DIAG[2] = (u32)rc;
    if (rc != 0 || !buf)
        return 1;
    CP_UIPC_SET_SRC(buf, MLUT_UIPC_QID);
    volatile u32 *dst = (volatile u32 *)buf;
    dst[0] = w0;
    dst[1] = w1;
    dst[2] = w2;
    dst[3] = w3;
    dst[4] = MLUT_UIPC_QID;
    dst[5] = w5;
    dst[6] = w6;
    for (u32 i = 7u; i < 13u; ++i)
        dst[i] = l3d_on;
    dst[13] = w13;
    rc = CP_UIPC_SEND(MLUT_UIPC_QID, buf);
    MLUT_DIAG[3] = (u32)rc;
    if (rc != 0) {
        CP_UIPC_FREE(MLUT_UIPC_QID, buf);
        return 1;
    }
    return 0;
}

static s32 mlut_uipc_post(u32 w0, u32 w1, u32 w2, u32 w3, u32 w5, u32 w6, u32 l3d_on) {
    return mlut_uipc_post_ex(w0, w1, w2, w3, w5, w6, l3d_on, 0u);
}

static u32 ap_phys_to_cp(u64 ap_phys) {
    for (u32 i = 0; i < 4u; ++i) {
        u64 ab = CP_DDR_MAP_TBL[i].ap_base;
        u64 sz = CP_DDR_MAP_TBL[i].size;
        if (ap_phys >= ab && (ap_phys - ab) < sz)
            return (u32)((ap_phys - ab) + CP_DDR_MAP_TBL[i].cp_base);
    }
    if (ap_phys >= 0x80000000ULL && ap_phys < 0xFE000000ULL)
        return (u32)ap_phys;
    return 0u;
}

static u32 udiv32(u32 num, u32 den) {
    u32 q = 0u, rem = 0u;
    if (den == 0u)
        return 0u;
    for (s32 i = 31; i >= 0; --i) {
        rem = (rem << 1) | ((num >> i) & 1u);
        if (rem >= den) {
            rem -= den;
            q |= (1u << i);
        }
    }
    return q;
}

static void k60_mlut_dma_done(s32 rc) {
    /* Task 160 is the SOLE writer of MLUT_DMA_DONE (monotonic +1 per completed job);
     * SyncTask is the SOLE writer of MLUT_DMA_SENT -> zero shared-writer race & exact pipelined counting. */
    u32 cb = *MLUT_DMA_ORIG_CB;
    *MLUT_DMA_DONE = *MLUT_DMA_DONE + 1u;
    dsb_sy();
    if (cb)
        ((void (*)(s32))(uintptr_t)cb)(rc);
}

static __attribute__((noinline)) u32 mlut_is_stale_w13(u32 w13) {
    if ((w13 & MLUT_MSG_HAS_GEN) == 0u)
        return 0u;
    return (((w13 >> 1) & MLUT_GEN_MASK) != (*MLUT_TASK160_GEN & MLUT_GEN_MASK)) ? 1u : 0u;
}

static __attribute__((noinline)) void mlut_balance_dropped_cb(u32 orig_cb) {
    /* Balance MLUT_DMA_DONE with MLUT_DMA_SENT for dropped Camera jobs WITHOUT calling
     * *MLUT_DMA_ORIG_CB (0x00458CFC), so a stale ch=0 job cannot clear MLUT_DMA_PENDING
     * for a newly-enqueued ch=5 job! */
    if (orig_cb == ((u32)(uintptr_t)k60_mlut_dma_done | 1u)) {
        *MLUT_DMA_DONE = *MLUT_DMA_DONE + 1u;
        dsb_sy();
    }
}

/* k60_mlut_close_enter / k60_mlut_close_leave / k60_mlut_on_reset live in vfx_mlut_hooks.S
 * (.text.vfx_mlut_bridges) so direct BLs from reset/vfx_close trampolines need 0 veneers. */

static void k60_vef_dma_done(s32 rc) {
    /* Dedicated VEF playback DMA callback wrapper: Task 160 is the SOLE writer of
     * VEF_MLUT_DMA_DONE, keeping VEF playback 100% isolated from Camera Shooting DMA state. */
    *VEF_MLUT_DMA_DONE = *VEF_MLUT_DMA_DONE + 1u;
    dsb_sy();
    ((void (*)(s32))(uintptr_t)VEF_MLUT_DMA_CB)(rc);
}

static void vef_set_owner(u32 ch, u32 handle, u32 lookname) {
    u32 lo = 0u, hi = 0u;
    if (ch_to_range(ch, &lo, &hi) != 0)
        return;
    u32 mask = *VEF_MLUT_CH_MASK;
    for (u32 i = lo; i <= hi; ++i) {
        if (i < 4u) {
            mask |= (1u << i);
            VEF_MLUT_LOOK[i] = lookname;
        }
    }
    *VEF_MLUT_HANDLE = handle;
    *VEF_MLUT_CH_MASK = mask;
    dsb_sy();
}

static void vef_clear_owner(u32 ch, u32 clear_handle) {
    u32 lo = 0u, hi = 0u;
    if (ch_to_range(ch, &lo, &hi) != 0)
        return;
    u32 mask = *VEF_MLUT_CH_MASK;
    for (u32 i = lo; i <= hi; ++i) {
        if (i < 4u) {
            mask &= ~(1u << i);
            VEF_MLUT_LOOK[i] = 0u;
        }
    }
    *VEF_MLUT_CH_MASK = mask;
    if (clear_handle || mask == 0u)
        *VEF_MLUT_HANDLE = 0u;
    dsb_sy();
}

static u32 vef_owns_ch(u32 ch) {
    u32 lo = 0u, hi = 0u;
    if (ch_to_range(ch, &lo, &hi) != 0)
        return 0u;
    u32 mask = *VEF_MLUT_CH_MASK;
    for (u32 i = lo; i <= hi; ++i) {
        if (i < 4u && ((mask >> i) & 1u) != 0u)
            return 1u;
    }
    return 0u;
}

static u32 vef_ch_is_live(u32 ch) {
    if (ch >= 4u)
        return 0u;
    u32 h = *VEF_MLUT_HANDLE;
    if (h == 0u)
        return 0u;
    return (VFX_CH_TBL[ch * 2u + 1u] != 0u && VFX_CH_TBL[ch * 2u] == h) ? 1u : 0u;
}

static void vef_invalidate_cam_cache(void) {
    /* VEF shares MLUT HW SRAM & 0x400 L3D config (typically ch 0) with Camera Shooting.
     * Invalidate Camera's SW cache so 0x00458AD0 cleanly reloads Camera's LUT on return to Shooting. */
    *MLUT_FW_STATE   = 0u;
    *MLUT_FW_LOOK    = 0u;
    *MLUT_FW_TAG     = 0u;
    *MLUT_PRE_HANDLE = 0u;
    *MLUT_CAM_HANDLE = 0u;
    dsb_sy();
}

static __attribute__((noinline)) void mlut_zero_u32(volatile u32 *p, u32 n) {
    for (u32 i = 0u; i < n; ++i)
        p[i] = 0u;
}

static __attribute__((noinline)) void mlut_latch_core_diag(u32 ch, u32 hi16) {
    if (ch < 2u) {
        volatile u32 *d = MLUT_CORE_DIAG + ch * 2u;
        const volatile u32 *fw = MLUT_FW_STATE;
        const volatile u32 *vfx = VFX_SH1100_TBL; /* +0x40 == VFX_CH_TBL */
        d[0] = (hi16 << 16) | ((fw[1] & 0xFFu) << 8) | (fw[0] & 0xFFu);
        d[1] = (vfx[ch] & 0xFFFF0000u) | (vfx[16u + ch * 2u] & 0xFFFFu);
    }
}

extern void lenswb_cp_boot_init(void);
extern void blbt_cp_boot_init(void);
extern void ltc_tc_cp_boot_init(void);

void k60_mlut_boot_init(void) {
    mlut_zero_u32(MLUT_DMA_SENT, 12u);              /* 0x01566010..0x0156603F */
    *MLUT_DBG_OVERRIDE = 0u;
    mlut_zero_u32(VEF_MLUT_CH_MASK, 14u);           /* 0x01566800..0x01566837 */
    mlut_zero_u32((volatile u32 *)0x01567FC0u, 16u);/* 0x01567FC0..0x01567FFF (< L1 @ 0x01568000) */
    lenswb_cp_boot_init();
    blbt_cp_boot_init();
    ltc_tc_cp_boot_init();
    (void)CP_ACT_TSK(MLUT_TASK_ID);
    (void)CP_CLR_INT((s32)MLUT_DMAC_IRQ);
    (void)CP_ENA_INT(MLUT_DMAC_IRQ);
    (void)CP_DMAC_OPEN(MLUT_DMAC_CH);
}

static u32 vfx_all_10fc_bypassed(u32 ch) {
    u32 lo = 0, hi = 0;
    if (ch_to_range(ch, &lo, &hi) != 0)
        return 1u;
    for (u32 i = lo; i <= hi; ++i) {
        u32 mux = *(volatile u32 *)(VFX_BASE_TBL[i] + 0x10FCu);
        if ((mux & 0x3u) == 0u || (mux & 0x10u) == 0u ||
            (mux & 0x100u) == 0u || (mux & 0x1000u) == 0u)
            return 0u;
    }
    return 1u;
}

s32 k60_mlut_pre(u32 *handle_ptr) {
    u32 ch = 8u, lo = 0u, hi = 0u;
    if (resolve_handle(handle_ptr, &ch) != 0 || ch_to_range(ch, &lo, &hi) != 0)
        return 1;
    if (!mlut_all_cores_live(ch))
        return 8;
    if (vef_owns_ch(ch) && *handle_ptr != *VEF_MLUT_HANDLE)
        vef_clear_owner(ch, 0u);
    MLUT_DIAG[0] = MLUT_DIAG[0] + 1u;
    mlut_bump_gen();
    /* v6.16: Factory A7CII phase-grouped multi-core init (0x00BB2D00..2DA4), strictly per-core
     * (ZERO 0xF4509000 broadcast access):
     *   Pass 1: assert bit21 = 1 across lo..hi (IRQ-safe), then run per-core clkrst init/start.
     *   Pass 2: clear bit28 = 0 across lo..hi atomically (IRQ-safe).
     *   Pass 3: zero all 7 subblocks + EI gain (+0x300 = 0) across lo..hi. */
    u32 cold_mask = 0u;
    for (u32 i = lo; i <= hi; ++i) {
        if (((VFX_SH1100_TBL[i] >> 21) & 1u) == 0u)
            cold_mask |= (1u << i);
    }
    if (cold_mask != 0u)
        vfx_set_sh1100_bit(ch, 21u, 1u);
    for (u32 i = lo; i <= hi; ++i) {
        if (((cold_mask >> i) & 1u) != 0u) {
            mlut_clkrst_init_core(i);
        } else if (vfx_all_10fc_bypassed(i)) {
            mlut_or_core(i, 0x08u, 1u);
            mlut_clkrst_start_core(i);
        }
    }
    vfx_set_sh1100_bit(ch, 28u, 0u);
    static const uint8_t ids[7] = { 3u, 4u, 5u, 10u, 11u, 12u, 13u };
    for (u32 k = 0u; k < 7u; ++k)
        mlut_zero_subblock(ch, ids[k]);
    for (u32 i = lo; i <= hi; ++i)
        mlut_wr_core(i, 0x300u, 0u);
    *MLUT_PRE_HANDLE = *handle_ptr;
    return 0;
}

s32 k60_mlut_lookname(u32 lookname, u32 cb, u32 *handle_ptr) {
    u32 ch = 8u;
    if (resolve_handle(handle_ptr, &ch) != 0 || ch >= 7u)
        return 1;
    u32 is_vef = (cb == VEF_MLUT_DMA_CB) ? 1u : 0u;
    s32 rc;
    if (lookname == 0u || lookname >= 30u) {
        rc = 1;
    } else if (!vfx_all_bit21_set(ch) || !mlut_all_cores_live(ch)) {
        rc = 8;
    } else if (is_vef) {
        VEF_MLUT_DIAG[0] = VEF_MLUT_DIAG[0] + 1u;
        u32 prev_sent = *VEF_MLUT_DMA_SENT;
        *VEF_MLUT_DMA_SENT = prev_sent + 1u;
        dsb_sy();
        u32 wrap_cb = (u32)(uintptr_t)k60_vef_dma_done | 1u;
        if (mlut_uipc_post(0u, lookname, ch, wrap_cb, 0u, 0u, 0u) != 0) {
            *VEF_MLUT_DMA_SENT = prev_sent;
            rc = 1;
        } else {
            vfx_set_sh1100_bit(ch, 28u, 1u);
            vef_set_owner(ch, *handle_ptr, lookname);
            vef_invalidate_cam_cache();
            rc = 0;
        }
    } else {
        vef_clear_owner(ch, 0u);
        MLUT_DIAG[1] = MLUT_DIAG[1] + 1u;
        u32 prev_sent = *MLUT_DMA_SENT;
        u32 wrap_cb = 0u;
        if (cb) {
            *MLUT_DMA_ORIG_CB = cb;
            *MLUT_DMA_SENT = prev_sent + 1u;
            dsb_sy();
            wrap_cb = (u32)(uintptr_t)k60_mlut_dma_done | 1u;
        }
        u32 gen_w13 = MLUT_MSG_HAS_GEN | ((*MLUT_TASK160_GEN & MLUT_GEN_MASK) << 1);
        if (mlut_uipc_post_ex(0u, lookname, ch, wrap_cb, 0u, 0u, 0u, gen_w13) != 0) {
            if (cb)
                *MLUT_DMA_SENT = prev_sent;
            rc = 1;
        } else {
            vfx_set_sh1100_bit(ch, 28u, 1u);
            *MLUT_CAM_HANDLE = *handle_ptr;
            *MLUT_PRE_HANDLE = 0u;
            rc = 0;
        }
    }
    if (is_vef)
        VEF_MLUT_DIAG[3] = (lookname << 16) | ((u32)rc & 0xFFu);
    else
        MLUT_DIAG[4] = (lookname << 16) | ((u32)rc & 0xFFu);
    return rc;
}

static __attribute__((noinline)) void mlut_ei_state_read(u32 *out_active, u32 *out_ei, u32 *out_base) {
    u32 cpsr;
    __asm__ volatile("mrs %0, cpsr\ncpsid i" : "=r"(cpsr) :: "memory");
    const volatile cp_ei_state_t *st = MLUT_EI_STATE;
    *out_active = st->active;
    *out_ei     = st->ei;
    *out_base   = st->base_iso;
    __asm__ volatile("msr cpsr_c, %0" :: "r"(cpsr) : "memory");
}

static __attribute__((noinline)) void mlut_ei_state_write(u32 active, u32 ei, u32 base_iso) {
    u32 cpsr;
    __asm__ volatile("mrs %0, cpsr\ncpsid i" : "=r"(cpsr) :: "memory");
    volatile cp_ei_state_t *st = MLUT_EI_STATE;
    st->active   = active;
    st->ei       = ei;
    st->base_iso = base_iso;
    st->seq      = st->seq + 1u;
    dsb_sy();
    __asm__ volatile("msr cpsr_c, %0" :: "r"(cpsr) : "memory");
}

static u32 mlut_is_bake_out0(void) {
    const volatile u32 *g = (const volatile u32 *)CP_DESIRED_STATE_G;
    return (g[0xB98u / 4u] == 0u || (g[0x60u / 4u] & 1u) != 0u) ? 1u : 0u;
}

static __attribute__((noinline)) s32 mlut_ei_gain_ch(u32 ch, u32 ei, u32 base_iso) {
    u32 lo = 0u, hi = 0u;
    if (ch_to_range(ch, &lo, &hi) != 0 || ei == 0u || base_iso == 0u)
        return 1;
    if (!vfx_all_bit21_set(ch))
        return 8;
    /* Issue #134 / ARRI & RED Guard: hard-gate EIGAIN to unity (+0x300 = 0, 1.0x)
     * whenever CUSTOM_LOG_MODE != 0 so custom Log YC2RGB/L1D bypass stays 100% intact. */
    if (*CUSTOM_LOG_MODE != 0u) {
        ei = 800u;
        base_iso = 800u;
    }
    if (ei > 0x400000u)
        ei = 0x400000u;
    if (base_iso > 0x100000u)
        base_iso = 0x100000u;
    u32 g = udiv32((ei << 9) + (base_iso >> 1), base_iso);
    u32 shift = 0u;
    while (g >= 0x2000u && shift < 12u) {
        g >>= 1;
        ++shift;
    }
    if (g >= 0x2000u)
        g = 0x1FFFu;
    u32 s = (shift + 3u) & 0xFu;
    u32 s_pack = s | (s << 8) | (s << 16);
    u32 g13 = g & 0x1FFFu;
    u32 en = (ei != base_iso) ? 1u : 0u;

    /* Stock Sony ROM unity EI-gain table (0x00FC9770, desc @ 0x00FD849C) sets +0x31C = 0x7FFF
     * (15-bit upper clip limit). Keep +0x300 bypassed (0u) for unity 1.0x gain (ei == base_iso). */
    u32 regs[10] = { 0u, s_pack, 0u, 0u, 0u, g13 | (g13 << 16), g13, 0x7FFFu, 0u, 0u };

    /* v6.15: Program EI gain strictly per physical core i = lo..hi (zero 0xF4509000 access!). */
    for (u32 i = lo; i <= hi; ++i) {
        if (!mlut_core_live(i))
            continue;
        u32 cpsr;
        __asm__ volatile("mrs %0, cpsr\ncpsid i" : "=r"(cpsr) :: "memory");
        for (u32 k = 0u; k < 10u; ++k)
            mlut_wr_core(i, 0x300u + k * 4u, regs[k]);
        if (en)
            mlut_wr_core(i, 0x300u, 1u);
        __asm__ volatile("msr cpsr_c, %0" :: "r"(cpsr) : "memory");
    }
    return 0;
}

/* v6.18: 4-core SMP Dekker handshake (Side B, paired with k60_mlut_on_reset Side A):
 * Publish *MLUT_T160_BUSY = 1 + dsb sy BEFORE reading GEN / MLUT_CLOSING / mlut_core_armed,
 * so SyncTask on another core can never observe BUSY==0 while Task 160 observes CLOSING==0.
 * Returns: 0 = entered (*MLUT_T160_BUSY == 1), 1 = stale gen, -13 = closing or core not armed. */
static __attribute__((noinline)) s32 mlut_t160_try_enter(u32 core, u32 orig_w13) {
    s32 rc = 0;
    u32 cpsr;
    __asm__ volatile("mrs %0, cpsr\ncpsid i" : "=r"(cpsr) :: "memory");
    *MLUT_T160_BUSY = 1u;
    dsb_sy();
    if (mlut_is_stale_w13(orig_w13)) {
        rc = 1;
    } else if (*MLUT_CLOSING != 0u || !mlut_core_armed(core)) {
        rc = -13;
    }
    if (rc != 0) {
        *MLUT_T160_BUSY = 0u;
        dsb_sy();
    }
    __asm__ volatile("msr cpsr_c, %0" :: "r"(cpsr) : "memory");
    return rc;
}

static __attribute__((noinline)) void mlut_t160_leave(void) {
    u32 cpsr;
    __asm__ volatile("mrs %0, cpsr\ncpsid i" : "=r"(cpsr) :: "memory");
    *MLUT_T160_BUSY = 0u;
    dsb_sy();
    __asm__ volatile("msr cpsr_c, %0" :: "r"(cpsr) : "memory");
}

static __attribute__((noinline)) void mlut_apply_ei_to_active_chs(u32 ei, u32 base_iso) {
    u32 cam_h = *MLUT_CAM_HANDLE;
    if (cam_h == 0u)
        return;
    if (*CUSTOM_LOG_MODE != 0u) {
        ei = 800u;
        base_iso = 800u;
    }
    const volatile u32 *tbl = VFX_CH_TBL;
    u32 vef = *VEF_MLUT_CH_MASK;
    for (u32 ch = 0u; ch < 4u; ++ch) {
        if (((vef >> ch) & 1u) != 0u || tbl[ch * 2u] != cam_h)
            continue; /* Strictly Camera-owned active VFX core; never touch VEF or CapRsrc_VFX */
        if (mlut_t160_try_enter(ch, 0u) != 0)
            continue;
        if (tbl[ch * 2u] == cam_h)
            (void)mlut_ei_gain_ch(ch, ei, base_iso);
        mlut_t160_leave();
    }
}

static __attribute__((noinline)) void mlut_reapply_ei_for_cmd(u32 ch, u32 cb) {
    if (ch >= 7u)
        return;
    u32 is_vef = (cb == ((u32)(uintptr_t)k60_vef_dma_done | 1u) ||
                  cb == VEF_MLUT_DMA_CB ||
                  vef_owns_ch(ch)) ? 1u : 0u;
    if (is_vef || *CUSTOM_LOG_MODE != 0u) {
        (void)mlut_ei_gain_ch(ch, 800u, 800u);
        return;
    }
    u32 active = 0u, ei = 800u, base = 800u;
    mlut_ei_state_read(&active, &ei, &base);
    if (!active || mlut_is_bake_out0()) {
        ei = 800u;
        base = 800u;
    }
    (void)mlut_ei_gain_ch(ch, ei, base);
}

/* Dedicated Task 160 capture callback: absorbs DMAC ISR / chain_run / cmd=2 rc into
 * MLUT_EXEC_CB_RC so (1) stock sub_A64BA0 (cmd=0) logging cannot mask core-0 errors by
 * clobbering r0, (2) DMAC ISR -6 errors are never masked by chain_run returning 0, and
 * (3) a mid-DMA MLUT_RESET on i==hi cannot invoke orig_cb(0) -> 0x00458CFC(0) from ISR. */
static void mlut_exec_capture_cb(s32 rc) {
    *MLUT_EXEC_CB_RC = rc;
    dsb_sy();
}

/* Task 160 wrapper around original sub_A64B04(msg):
 * v6.18: wraps each physical core's DMA+MMIO body in SMP Dekker mlut_t160_try_enter/leave so
 * SyncTask MLUT_RESET -> ddl_VfxClose drains in-flight DMA/MMIO before clock-gating VFX;
 * orig_cb is NEVER invoked while MLUT_T160_BUSY == 1, and any stale-gen exit balances via
 * mlut_balance_dropped_cb() without calling 0x00458CFC(-13). */
s32 k60_mlut_exec_cmd_hook(u32 *msg) {
    if (!msg)
        return 0;
    u32 orig_w13 = msg[13];
    u32 orig_ch = msg[2];
    u32 orig_cb = msg[3];
    if (mlut_is_stale_w13(orig_w13)) {
        mlut_balance_dropped_cb(orig_cb);
        return 0;
    }
    u32 lo = 0u, hi = 0u;
    if (msg[0] > 2u || ch_to_range(orig_ch, &lo, &hi) != 0)
        return ((fn_mlut_exec_cmd_t)0x00A64B05u)(msg);
    u32 cap_cb = (u32)(uintptr_t)mlut_exec_capture_cb | 1u;
    s32 rc = 0;
    u32 stale = 0u;
    if (!mlut_all_cores_armed(orig_ch)) {
        rc = -13;
    } else {
        for (u32 i = lo; i <= hi; ++i) {
            s32 ent = mlut_t160_try_enter(i, orig_w13);
            if (ent != 0) {
                if (ent > 0)
                    stale = 1u;
                else
                    rc = ent;
                break;
            }
            msg[2] = i;
            msg[3] = cap_cb;
            if (msg[0] == 0u || msg[0] == 2u)
                mlut_reapply_ei_for_cmd(i, orig_cb);
            *MLUT_EXEC_CB_RC = 0;
            dsb_sy();
            (void)((fn_mlut_exec_cmd_t)0x00A64B05u)(msg);
            mlut_t160_leave();
            if (mlut_is_stale_w13(orig_w13)) {
                stale = 1u;
                break;
            }
            rc = *MLUT_EXEC_CB_RC;
            if (rc != 0)
                break;
        }
        msg[2] = orig_ch;
        msg[3] = orig_cb;
    }
    if (stale || mlut_is_stale_w13(orig_w13)) {
        mlut_balance_dropped_cb(orig_cb);
        return 0;
    }
    if (orig_cb)
        ((void (*)(s32))(uintptr_t)orig_cb)(rc);
    return rc;
}

s32 k60_mlut_ei_gain(u32 ei, u32 base_iso, u32 *handle_ptr) {
    u32 ch = 8u;
    if (resolve_handle(handle_ptr, &ch) != 0 || ch >= 7u)
        return 1;
    if (vef_owns_ch(ch) || *CUSTOM_LOG_MODE != 0u)
        return mlut_ei_gain_ch(ch, 800u, 800u);
    u32 active = 0u, st_ei = 800u, st_base = 800u;
    mlut_ei_state_read(&active, &st_ei, &st_base);
    if (active && !mlut_is_bake_out0())
        return mlut_ei_gain_ch(ch, st_ei, st_base);
    return mlut_ei_gain_ch(ch, ei, base_iso);
}

void k60_mlut_config_enable(u32 *msg) {
    if (!msg)
        return;
    u32 orig_w13 = msg[13];
    u32 orig_ch = msg[2];
    u32 orig_cb = msg[3];
    if (mlut_is_stale_w13(orig_w13)) {
        mlut_balance_dropped_cb(orig_cb);
        return;
    }
    u32 bypass_l1d = orig_w13 & 1u;
    msg[13] = 0u;
    u32 lo = 0u, hi = 0u;
    if (orig_cb == ((u32)(uintptr_t)k60_vef_dma_done | 1u)) {
        u32 vef_look = (ch_to_range(orig_ch, &lo, &hi) == 0 && lo < 4u) ? VEF_MLUT_LOOK[lo] : 0u;
        bypass_l1d = ((vef_look == 6u || vef_look == 8u || vef_look == 12u) &&
                      *VEF_MLUT_BYPASS_L1D != 0u) ? 1u : 0u;
    }
    typedef void (*chain_build_t)(u32 *, u32);
    typedef s32 (*chain_run_t)(u32, u32);
    s32 rc = 0;
    u32 stale = 0u;
    if (ch_to_range(orig_ch, &lo, &hi) != 0 ||
        !msg[5] || (msg[5] & 3u) != 0u || msg[6] != MLUT_CONFIG_WORDS ||
        !mlut_all_cores_armed(orig_ch)) {
        rc = -13;
    } else {
        for (u32 i = lo; i <= hi; ++i) {
            s32 ent = mlut_t160_try_enter(i, orig_w13);
            if (ent != 0) {
                if (ent > 0)
                    stale = 1u;
                else
                    rc = ent;
                break;
            }
            u32 descriptor[3] = { msg[5], 0x400u, MLUT_CONFIG_WORDS };
            u32 job[3] = { i, 1u, (u32)(uintptr_t)descriptor };
            ((chain_build_t)0x0049BE95u)(job, MLUT_DMA_CHAIN);
            *MLUT_EXEC_CB_RC = 0;
            dsb_sy();
            rc = ((chain_run_t)0x00A64CA9u)(MLUT_DMA_CHAIN, (u32)(uintptr_t)mlut_exec_capture_cb | 1u);
            if (mlut_is_stale_w13(orig_w13)) {
                stale = 1u;
                mlut_t160_leave();
                break;
            }
            if (!rc)
                rc = *MLUT_EXEC_CB_RC;
            if (rc || *MLUT_CLOSING != 0u || !mlut_core_armed(i)) {
                if (!rc)
                    rc = -13;
                mlut_t160_leave();
                break;
            }
            if (bypass_l1d) {
                /* Issue #134: clear +0x00A0=0 and zero L1D_A/B per physical core i = lo..hi. */
                mlut_wr_core(i, 0x00A0u, 0u);
                mlut_zero_subblock(i, 3u);
                mlut_zero_subblock(i, 4u);
            }
            mlut_reapply_ei_for_cmd(i, orig_cb);
            msg[0] = 2u;
            msg[2] = i;
            msg[3] = 0u; /* NEVER invoke orig_cb while MLUT_T160_BUSY == 1! */
            ((fn_mlut_exec_cmd_t)0x00A64B05u)(msg);
            mlut_t160_leave();
            if (mlut_is_stale_w13(orig_w13)) {
                stale = 1u;
                break;
            }
        }
        msg[2] = orig_ch;
        msg[3] = orig_cb;
    }
    if (stale || mlut_is_stale_w13(orig_w13)) {
        mlut_balance_dropped_cb(orig_cb);
        return;
    }
    if (orig_cb)
        ((void (*)(s32))(uintptr_t)orig_cb)(rc);
}

s32 k60_mlut_user_lut(const u32 *lut_info, u32 lookname, u32 cb, u32 *handle_ptr) {
    u32 ch = 8u;
    if (!lut_info || resolve_handle(handle_ptr, &ch) != 0 || ch >= 7u)
        return 1;
    u32 is_vef = (cb == VEF_MLUT_DMA_CB) ? 1u : 0u;
    u32 bypass_l1d = ((lookname == 6u || lookname == 8u || lookname == 12u) &&
                      (is_vef ? (*VEF_MLUT_BYPASS_L1D != 0u) : (*CUSTOM_LOG_MODE != 0u))) ? 1u : 0u;
    u64 ap_phys = ((u64)lut_info[1] << 32) | (u64)lut_info[0];
    u32 size_bytes = lut_info[2];
    s32 rc = 1;
    if (lookname != 0u && lookname < 30u) {
        if (!vfx_all_bit21_set(ch) || !mlut_all_cores_live(ch)) {
            rc = 8;
        } else {
            if (is_vef)
                VEF_MLUT_DIAG[0] = VEF_MLUT_DIAG[0] + 1u;
            else {
                vef_clear_owner(ch, 0u);
                MLUT_DIAG[1] = MLUT_DIAG[1] + 1u;
            }
            u32 cp_addr = ap_phys_to_cp(ap_phys);
            if (is_vef && size_bytes == MLUT_USER_BYTES && cp_addr && !(cp_addr & 3u))
                vef_invalidate_cam_cache();
            u32 gen_w13 = is_vef ? 0u : (MLUT_MSG_HAS_GEN | ((*MLUT_TASK160_GEN & MLUT_GEN_MASK) << 1));
            if (size_bytes == MLUT_USER_BYTES && cp_addr && !(cp_addr & 3u) &&
                cp_addr <= UINT32_MAX - MLUT_USER_BYTES - 124u &&
                ap_phys_to_cp(ap_phys + MLUT_USER_BYTES + 123u) == cp_addr + MLUT_USER_BYTES + 123u &&
                mlut_uipc_post_ex(1u, 0u, ch, 0u, cp_addr, MLUT_USER_WORDS, 0u, gen_w13) == 0 &&
                mlut_uipc_post_ex(0u, lookname, ch, 0u, 0u, 0u, 0u, gen_w13) == 0) {
                if (is_vef) {
                    u32 prev_sent = *VEF_MLUT_DMA_SENT;
                    *VEF_MLUT_DMA_SENT = prev_sent + 1u;
                    dsb_sy();
                    u32 wrap_cb = (u32)(uintptr_t)k60_vef_dma_done | 1u;
                    if (mlut_uipc_post_ex(MLUT_CONFIG_ENABLE, 0u, ch, wrap_cb, cp_addr + MLUT_USER_BYTES,
                                          MLUT_CONFIG_WORDS, 1u, bypass_l1d) == 0) {
                        vfx_set_sh1100_bit(ch, 28u, 1u);
                        vef_set_owner(ch, *handle_ptr, lookname);
                        vef_invalidate_cam_cache();
                        rc = 0;
                    } else {
                        *VEF_MLUT_DMA_SENT = prev_sent;
                    }
                } else {
                    u32 prev_sent = *MLUT_DMA_SENT;
                    u32 wrap_cb = 0u;
                    if (cb) {
                        *MLUT_DMA_ORIG_CB = cb;
                        *MLUT_DMA_SENT = prev_sent + 1u;
                        dsb_sy();
                        wrap_cb = (u32)(uintptr_t)k60_mlut_dma_done | 1u;
                    }
                    if (mlut_uipc_post_ex(MLUT_CONFIG_ENABLE, 0u, ch, wrap_cb, cp_addr + MLUT_USER_BYTES,
                                          MLUT_CONFIG_WORDS, 1u, gen_w13 | bypass_l1d) == 0) {
                        vfx_set_sh1100_bit(ch, 28u, 1u);
                        *MLUT_CAM_HANDLE = *handle_ptr;
                        *MLUT_PRE_HANDLE = 0u;
                        rc = 0;
                    } else if (cb) {
                        *MLUT_DMA_SENT = prev_sent;
                    }
                }
            }
        }
    }
    if (is_vef)
        VEF_MLUT_DIAG[3] = (lookname << 16) | (10u << 8) | ((u32)rc & 0xFFu);
    else
        MLUT_DIAG[4] = (lookname << 16) | (10u << 8) | ((u32)rc & 0xFFu);
    return rc;
}

static u32 mlut_desired_lookname(u32 *out_eff_look, u32 *out_tag) {
    const volatile u32 *g = (const volatile u32 *)CP_DESIRED_STATE_G;
    u32 g_look  = g[0xB94u / 4u];
    u32 g_apply = g[0xB98u / 4u];
    u32 g_arg3  = g[0xB9Cu / 4u];
    u32 g_arg2  = g[0xBA0u / 4u];
    u32 g_arg5  = g[0xBA4u / 4u];
    u32 g_size  = g[0x70u / 4u];
    u32 eff_look = (g_look == 10u && g_size != MLUT_USER_BYTES) ? 0u : g_look;
    if (out_eff_look) *out_eff_look = eff_look;
    if (out_tag)      *out_tag = g[0x94u / 4u];
    uint8_t dbg_ov = *MLUT_DBG_OVERRIDE;
    if (dbg_ov == 0xFFu)
        return 0u;
    if (dbg_ov != 0u)
        return (u32)dbg_ov;
    /* Support look=9 (THRU) with EIGAIN when Cine EI active & Display LUT OFF (S-Log3 only). */
    u32 ei_thru = (*MLUT_DISPLAY_OFF != 0u && *CUSTOM_LOG_MODE == 0u &&
                   MLUT_EI_STATE->active != 0u && g_apply == 1u && g_look == 9u) ? 1u : 0u;
    if ((*MLUT_DISPLAY_OFF == 0u || ei_thru) && g[0x200u / 4u] != 0u &&
        g_apply <= 1u && (g_look >= 7u && g_look <= 10u))
        return CP_GET_LOOKNAME(g_apply, eff_look, g_arg2, g_arg3, g_arg5);
    return 0u;
}

s32 k60_mlut_off(u32 *handle_ptr) {
    u32 ch = 8u;
    if (resolve_handle(handle_ptr, &ch) != 0 || ch >= 7u)
        return 1;
    u32 h = *handle_ptr;
    u32 is_vef = (h != 0u && h == *VEF_MLUT_HANDLE) ? 1u : 0u;
    if (is_vef) {
        if (!vfx_all_10fc_bypassed(ch))
            return 8;
        mlut_clkrst_stop(ch);
        vfx_set_sh1100_bit(ch, 28u, 1u);
        vef_clear_owner(ch, 1u);
        vef_invalidate_cam_cache();
        VEF_MLUT_DIAG[1] = VEF_MLUT_DIAG[1] + 1u;
        return 0;
    }
    if (vef_owns_ch(ch))
        vef_clear_owner(ch, 0u);
    if (mlut_desired_lookname(0, 0) != 0u)
        return 0;
    if (!vfx_all_10fc_bypassed(ch))
        return 8;
    mlut_clkrst_stop(ch);
    vfx_set_sh1100_bit(ch, 28u, 1u);
    *MLUT_PRE_HANDLE = 0u;
    *MLUT_CAM_HANDLE = 0u;
    *MLUT_FW_LOOK = 0u;
    *MLUT_FW_STATE = 0u;
    *MLUT_DRAIN_CNT = 0u;
    mlut_bump_gen();
    return 0;
}

void k60_mlut_frame_apply(u32 *v13, u32 ch, const u32 *a1) {
    if (ch >= 4u || !v13 || !a1)
        return;
    volatile u32 *diag = &MLUT_DIAG[6];
    u32 all_bypassed = 0u;
    /* Main 6.42: VEF Album Movie Playback path (PathProcessPbResize -> sub_A95144).
     * Cross-check live VFX_CH_TBL[ch] handle + active flag so stale VEF ownership after
     * VEF VFX close never hijacks Camera Shooting's frame_apply on shared ch 0. */
    if (((*VEF_MLUT_CH_MASK >> ch) & 1u) != 0u) {
        if (!vef_ch_is_live(ch)) {
            vef_clear_owner(ch, 0u);
        } else {
            diag = &VEF_MLUT_DIAG[2];
            u32 sh = VFX_SH1100_TBL[ch];
            u32 dma_clear = (*VEF_MLUT_DMA_DONE == *VEF_MLUT_DMA_SENT) ? 1u : 0u;
            u32 hw_ready = (dma_clear &&
                            VEF_MLUT_LOOK[ch] != 0u &&
                            ((sh >> 21) & 1u) != 0u &&
                            ((sh >> 28) & 1u) != 0u) ? 1u : 0u;
            if (!hw_ready)
                goto fail_diag;
            u32 any = 0u;
            for (u32 i = 0u; i < 4u; ++i) {
                u32 base_idx = (0x150u / 4u) + i * (0x70u / 4u);
                if (a1[base_idx] != 0u && a1[base_idx + 27u] != 0u) {
                    v13[i] = 0u;
                    any = 1u;
                }
            }
            if (!any)
                goto fail_diag;
            u32 cur_mux = *(volatile u32 *)(VFX_BASE_TBL[ch] + 0x10FCu);
            all_bypassed = ((cur_mux & 0x3u) != 0u && (cur_mux & 0x10u) != 0u &&
                            (cur_mux & 0x100u) != 0u && (cur_mux & 0x1000u) != 0u) ? 1u : 0u;
            goto apply_hw;
        }
    }
    u32 cam_h = *MLUT_CAM_HANDLE;
    if (cam_h != 0u && (VFX_CH_TBL[ch * 2u] != cam_h || VFX_CH_TBL[ch * 2u + 1u] == 0u))
        goto fail_diag;
    const volatile u32 *g = (const volatile u32 *)CP_DESIRED_STATE_G;
    u32 eff_look = 0u, g_tag = 0u;
    u32 want_lookname = mlut_desired_lookname(&eff_look, &g_tag);
    u32 sh = VFX_SH1100_TBL[ch];
    if (*MLUT_DMA_PENDING != 0u && *MLUT_DMA_SENT != 0u && *MLUT_DMA_DONE == *MLUT_DMA_SENT) {
        *MLUT_DMA_PENDING = 0u;
        dsb_sy();
    }
    u32 dma_clear = (*MLUT_DMA_PENDING == 0u && *MLUT_DMA_DONE == *MLUT_DMA_SENT) ? 1u : 0u;
    u32 sh_ok = (((sh >> 21) & 1u) != 0u && ((sh >> 28) & 1u) != 0u) ? 1u : 0u;
    u32 core_live = mlut_core_live(ch);
    /* Only read 0xF4x09400 when User LUT is active, FW_STATE==2, DMA is idle, and core is live/clocked. */
    u32 l3d_ok = 1u;
    if (eff_look == 10u && *MLUT_FW_STATE == 2u && dma_clear && sh_ok && core_live)
        l3d_ok = (*mlut_reg(ch, 0x400u) != 0u) ? 1u : 0u;
    if (want_lookname != 0u && *MLUT_FW_STATE == 2u && *MLUT_FW_LOOK == want_lookname &&
        dma_clear && cam_h != 0u && VFX_CH_TBL[ch * 2u] == cam_h && core_live && (!sh_ok || !l3d_ok)) {
        /* v6.15 per-core self-heal: strictly scoped to live Camera-owned VFX cores so concurrent
         * non-MLUT VFX clients (focusMag / CapRsrc_VFX / non-LUT VEF) can never trigger reloads. */
        *MLUT_FW_STATE = 0u;
        *MLUT_FW_LOOK = 0u;
        *MLUT_HEAL_CNT = *MLUT_HEAL_CNT + 1u;
        dsb_sy();
        goto fail_diag;
    }
    u32 hw_ready = (*MLUT_FW_STATE == 2u && dma_clear && sh_ok && l3d_ok) ? 1u : 0u;
    if (!hw_ready)
        goto fail_diag;
    u32 cur_mux = *(volatile u32 *)(VFX_BASE_TBL[ch] + 0x10FCu);
    all_bypassed = ((cur_mux & 0x3u) != 0u && (cur_mux & 0x10u) != 0u &&
                    (cur_mux & 0x100u) != 0u && (cur_mux & 0x1000u) != 0u) ? 1u : 0u;
    u32 ready_on = (want_lookname != 0u &&
                    *MLUT_FW_LOOK == want_lookname &&
                    (eff_look != 10u || *MLUT_FW_TAG == g_tag)) ? 1u : 0u;
    /* v6.15: NEVER assert drain_hold when PP OFF (g[0x200]==0) or LUT OFF (g[0xB94]==11),
     * and cap drain_hold to <= 2 frames per core when PP ON so v13[i] reverts to bypass
     * cleanly and k60_mlut_off() always succeeds even if VFX ch=5 stays open. */
    volatile uint8_t *drain_cnt = (volatile uint8_t *)MLUT_DRAIN_CNT;
    u32 drain_hold = 0u;
    if (!ready_on &&
        want_lookname == 0u &&
        *MLUT_FW_LOOK != 0u &&
        !all_bypassed &&
        *MLUT_DBG_OVERRIDE != 0xFFu &&
        g[0x60u / 4u] == 0u &&
        g[0x200u / 4u] != 0u &&
        g[0xB94u / 4u] != 11u &&
        drain_cnt[ch] < 2u) {
        drain_hold = 1u;
        drain_cnt[ch] = (uint8_t)(drain_cnt[ch] + 1u);
    } else if (ready_on || all_bypassed || g[0x200u / 4u] == 0u || g[0xB94u / 4u] == 11u) {
        drain_cnt[ch] = 0u;
    }
    if (!ready_on && !drain_hold) {
        if (want_lookname == 0u && all_bypassed && *MLUT_OFF_STAGE == 2u) {
            *MLUT_OFF_STAGE = 1u;
            dsb_sy();
        }
        goto fail_diag;
    }
    u32 g_apply = g[0xB98u / 4u];
    u32 ei_active = (*CUSTOM_LOG_MODE == 0u && MLUT_EI_STATE->active != 0u) ? 1u : 0u;
    /* Port 3 (i=0) is Main Rec on stock/OG/3.5K/5.8K/3.2K modes. In 4KFF S/HS (0x5002), Port 3 is
     * disabled and Port 4 (i=1, SRC1) carries Main Rec (IMYCO0) while Port 5/6 (i>=2, SRC2/SRC3)
     * carry Monitor/HDMI (IMYCO1/IMYCO2/IMYCO3). Never apply Log Display LUT or Cine EI gain to
     * Main Rec (i=0 when port3_active, or i<=1 when !port3_active)! */
    u32 port3_active = (a1[0x150u / 4u] != 0u) ? 1u : 0u;
    u32 allow_bake = (g_apply == 0u && !ei_active) ? 1u : 0u;
    u32 any = 0u;
    for (u32 i = 0; i < 4u; ++i) {
        u32 base_idx = (0x150u / 4u) + i * (0x70u / 4u);
        if (a1[base_idx] == 0u)
            continue;
        u32 is_main_rec = port3_active ? (i == 0u) : (i <= 1u);
        u32 port_lut = ready_on
            ? (allow_bake || (port3_active ? (i >= 1u) : (i >= 2u && a1[base_idx + 27u] != 0u)))
            : ((!is_main_rec || !ei_active) && a1[base_idx + 27u] != 0u);
        if (port_lut) {
            v13[i] = 0u;
            any = 1u;
        }
    }
    if (!any)
        goto fail_diag;
    mlut_latch_core_diag(ch, (cur_mux & 0x7FFFu) | 0x8000u);

apply_hw:
    /* Preserve exact VFX clock/reset MMIO write sequence + double writes (#713 C8). */
    if (all_bypassed) {
        mlut_or_core(ch, 0x04u, 1u);
        mlut_or_core(ch, 0x0Cu, 1u);
        mlut_or_core(ch, 0x08u, 1u);
        mlut_clkrst_start_core(ch);
    }
    {
        u32 w = a1[0x20u / 4u] & 0x7FFFu;
        u32 h = a1[0x24u / 4u] & 0x7FFFu;
        if (w != 0u && h != 0u) {
            mlut_wr_core(ch, 0x50u, w);
            mlut_wr_core(ch, 0x54u, h);
        }
    }
    *diag = ((*diag + 1u) & 0x7FFFFFFFu) | 0x80000000u;
    return;

fail_diag:
    if (diag == &MLUT_DIAG[6])
        mlut_latch_core_diag(ch, 0u);
    *diag = (*diag + 1u) & 0x7FFFFFFFu;
}

void k60_mlut_preserve_bits(u32 *a1, u32 ch) {
    if (ch < 4u && a1) {
        u32 sh = VFX_SH1100_TBL[ch];
        a1[0x2B8u / 4u] = (sh >> 21) & 1u;
        a1[0x2CCu / 4u] = (sh >> 28) & 1u;
    }
}

void k60_mlut_preserve_bits_sub(u32 *s612, u32 ch) {
    if (ch < 4u && s612) {
        u32 sh = VFX_SH1100_TBL[ch];
        s612[0x54u / 4u] = (sh >> 21) & 1u;
        s612[0x68u / 4u] = (sh >> 28) & 1u;
    }
}

static __attribute__((noinline)) void mlut_reset_ei(void) {
    mlut_apply_ei_to_active_chs(800u, 800u);
    mlut_ei_state_write(0u, 800u, 800u);
}

static __attribute__((noinline)) void mlut_restore_saved_look(volatile u32 *g) {
    u32 saved = *MLUT_SAVED_LOOK;
    if (saved != 0u)
        g[0xB94u / 4u] = saved;
}

static __attribute__((noinline)) void mlut_enter_ei_thru(volatile u32 *g) {
    if (*MLUT_SAVED_LOOK == 0u)
        *MLUT_SAVED_LOOK = g[0xB94u / 4u];
    g[0xB94u / 4u] = 9u;
    g[0x60u / 4u] = 0x01010100u;
}

void k60_mlut_uipc_ctl(const u32 *msg) {
    if (!msg)
        return;
    u32 op = msg[1];
    MLUT_DIAG[5] = (op << 24) | ((MLUT_DIAG[5] + 1u) & 0xFFFFFFu);
    if (op >= 1u && op <= A7M4_MLUT_OP_SET_EI_GAIN) {
        if (CP_LOCK_MTX(CP_DESIRED_MTX_ID) != 0)
            return;
        volatile u32 *g = (volatile u32 *)CP_DESIRED_STATE_G;
        u32 old_mask = g[0x60u / 4u];
        if (op == 1u) {
            u32 sel      = msg[2];
            u32 exist    = msg[3];
            u32 pp       = msg[5];
            u32 log_mode = msg[6];
            u32 log_prof = (msg[7] <= 5u) ? msg[7] : 0u;
            u32 u_gamut  = msg[8];
            u32 r_gamut  = msg[9];
            u32 en       = msg[11];
            u32 is_pp    = msg[12];
            u32 smode    = msg[13];
            u32 old_prof = *CUSTOM_LOG_MODE;
            *CUSTOM_LOG_MODE = log_prof;
            if ((old_prof != 0u) != (log_prof != 0u))
                g[0x94u / 4u] = g[0x94u / 4u] + 1u;
            u32 look;
            if (sel == 0u)      look = 11u;
            else if (sel == 1u) look = 7u;
            else if (sel == 2u) look = 8u;
            else                look = (exist == 1u) ? 10u : 11u;
            if (look == 11u && log_mode >= 2u && en != 0u && log_prof == 0u)
                look = 9u; /* Cine EI THRU lookname 1/9 so EIGAIN runs with S-Log3 / empty User LUT */
            if (en == 0u) {
                look = 11u;
            } else if (log_mode == 0u && (pp - 12u) > 3u) {
                if (is_pp != 0u || (smode - 6u) > 15u)
                    look = 11u;
            }
            /* Safety net: leaving Cine EI (log_mode < 2 or disabled) neutralizes EI gain to unity 1.0x
             * BEFORE updating DesiredState_G / out0 mlut_en (prevents any VSYNC bake window). */
            if ((!en || log_mode < 2u) && MLUT_EI_STATE->active != 0u) {
                mlut_reset_ei();
            } else if (log_prof != 0u && MLUT_EI_STATE->active != 0u) {
                mlut_apply_ei_to_active_chs(800u, 800u);
            }
            *MLUT_SAVED_LOOK = look;
            u32 pplut_active = (en != 0u && log_mode == 0u && (pp - 12u) < 4u) ? 1u : 0u;
            u32 ei_eff = (en != 0u && log_mode >= 2u && log_prof == 0u &&
                          MLUT_EI_STATE->active != 0u) ? 1u : 0u;
            g[0xB9Cu / 4u] = (u_gamut == 1u) ? 1u : 0u;
            g[0xBA0u / 4u] = (pplut_active || r_gamut == 0u) ? 1u : 0u;
            g[0xBA4u / 4u] = 0u;
            if (*MLUT_DISPLAY_OFF != 0u && ei_eff) {
                g[0xB94u / 4u] = 9u;
                g[0x60u / 4u] = 0x01010100u;
            } else {
                g[0xB94u / 4u] = look;
                if (pplut_active && *MLUT_DISPLAY_OFF == 0u)
                    g[0x60u / 4u] = 0x01010101u;
                else if (en != 0u && log_mode != 0u && *MLUT_DISPLAY_OFF == 0u)
                    g[0x60u / 4u] = 0x01010100u;
                else
                    g[0x60u / 4u] = 0x00000000u;
            }
        } else if (op == 2u) {
            u32 mode = msg[2];
            /* Entering PPLUT bake mode (mode==0) MUST restore hardware unity 1.0x & clear active BEFORE
             * exposing out0 (g[0xB98]=0, g[0x60]=0x01010101) so EIGAIN can never bake into Rec out0. */
            if (mode == 0u && MLUT_EI_STATE->active != 0u) {
                mlut_reset_ei();
            }
            /* Keep g[0xB98] strictly binary (0=PPLUT, 1=Log Shooting) so stock CP_GET_LOOKNAME
             * never misclassifies Display LUT OFF (mode==2) as PPLUT. */
            *MLUT_DISPLAY_OFF = (mode == 2u) ? 1u : 0u;
            g[0xB98u / 4u] = (mode == 0u) ? 0u : 1u;
            u32 ei_eff = (*CUSTOM_LOG_MODE == 0u && MLUT_EI_STATE->active != 0u) ? 1u : 0u;
            if (mode == 0u) {
                mlut_restore_saved_look(g);
                g[0x60u / 4u] = 0x01010101u;
            } else if (mode == 1u) {
                mlut_restore_saved_look(g);
                g[0x60u / 4u] = 0x01010100u;
            } else if (ei_eff) {
                /* Cine EI active & Display LUT OFF: drive THRU (look=9) + EIGAIN on Monitor while
                 * keeping g[0x60]=0x01010100 so 4KFF SRC1 Main Rec stays pure un-gained Log. */
                mlut_enter_ei_thru(g);
            } else {
                mlut_restore_saved_look(g);
                g[0x60u / 4u] = 0x00000000u;
            }
        } else if (op == 3u) {
            if ((msg[5] & 2u) != 0u) {
                /* VEF Album Playback L1D bypass flag (bit1=VEF-only, bit0=bypass); leaves Camera g[0x68..0x70] untouched. */
                *VEF_MLUT_BYPASS_L1D = msg[5] & 1u;
            } else {
                /* v6.16: Idempotent LUT1 op=3 when bit2 (MLUT_OP3_IDEMPOTENT) is set and (phys, size)
                 * match g[0x68..0x70] — skips duplicate g[0x94]++ warm-stream MLUT_SM reloads on
                 * ap_lut_replay_after_switch(), while keeping msg[5]==0 (menu SetUserLut in-place DMM 0x62A
                 * overwrite) and any phys/size change 100% reload-triggering. */
                u32 m2 = msg[2], m3 = msg[3], m4 = msg[4];
                if (m2 != g[0x68u / 4u] || m3 != g[0x6Cu / 4u] || m4 != g[0x70u / 4u] ||
                    (msg[5] & MLUT_OP3_IDEMPOTENT) == 0u) {
                    g[0x68u / 4u] = m2;
                    g[0x6Cu / 4u] = m3;
                    g[0x70u / 4u] = m4;
                    g[0x94u / 4u] = g[0x94u / 4u] + 1u;
                }
            }
        } else if (op == 4u) {
            u32 old_prof = *CUSTOM_LOG_MODE;
            u32 log_prof = (msg[2] <= 5u) ? msg[2] : 0u;
            *CUSTOM_LOG_MODE = log_prof;
            if ((old_prof != 0u) != (log_prof != 0u))
                g[0x94u / 4u] = g[0x94u / 4u] + 1u;
            if (log_prof != 0u) {
                /* Hard-gate EIGAIN to unity (+0x300=0) on ARRI/RED and disable THRU split when Display LUT OFF. */
                mlut_apply_ei_to_active_chs(800u, 800u);
                if (*MLUT_DISPLAY_OFF != 0u) {
                    mlut_restore_saved_look(g);
                    g[0x60u / 4u] = 0x00000000u;
                }
            } else if (old_prof != 0u && MLUT_EI_STATE->active != 0u && !mlut_is_bake_out0()) {
                u32 active = 0u, st_ei = 800u, st_base = 800u;
                mlut_ei_state_read(&active, &st_ei, &st_base);
                if (active) {
                    mlut_apply_ei_to_active_chs(st_ei, st_base);
                    if (*MLUT_DISPLAY_OFF != 0u && g[0xB98u / 4u] == 1u) {
                        mlut_enter_ei_thru(g);
                    }
                }
            }
        } else if (op == A7M4_MLUT_OP_SET_EI_GAIN) {
            /* SetEiGain (op=5): msg[2]=active (0/1), msg[3]=ei (160..51200), msg[4]=base_iso (800 or 3200).
             * Never activate non-unity EIGAIN while Rec out0 is in bake mode (g[0xB98]==0 || g[0x60]&1),
             * and hard-gate HW EIGAIN to unity (+0x300=0) whenever CUSTOM_LOG_MODE != 0 (Issue #134). */
            u32 active   = msg[2];
            u32 ei       = msg[3];
            u32 base_iso = msg[4];
            if (active && ei > 0u && (base_iso == 800u || base_iso == 3200u) && !mlut_is_bake_out0()) {
                mlut_ei_state_write(1u, ei, base_iso);
                if (*CUSTOM_LOG_MODE != 0u) {
                    mlut_apply_ei_to_active_chs(800u, 800u);
                } else {
                    mlut_apply_ei_to_active_chs(ei, base_iso);
                    if (g[0xB98u / 4u] == 1u) {
                        if (*MLUT_DISPLAY_OFF != 0u || g[0xB94u / 4u] == 11u) {
                            mlut_enter_ei_thru(g);
                        }
                    }
                }
            } else {
                mlut_reset_ei();
                if (*MLUT_DISPLAY_OFF != 0u ||
                    (g[0xB94u / 4u] == 9u && *MLUT_SAVED_LOOK == 11u)) {
                    mlut_restore_saved_look(g);
                    g[0x60u / 4u] = 0x00000000u;
                }
            }
        }
        dsb_sy();
        u32 new_mask = g[0x60u / 4u];
        if ((op == 1u || op == 2u || op == 4u || op == A7M4_MLUT_OP_SET_EI_GAIN) &&
            new_mask != old_mask) {
            /* v6.15: Set OG_PROXY_DIRTY unconditionally on g[0x60] transition (og_hot_proxy_tcalc
             * gates on R356_FF_FLAG != 0 && mode == 0x5002), closing the 0x446d7c -> 0x44ea14 race! */
            *OG_PROXY_DIRTY_PTR = 1u;
            dsb_sy();
        }
        (void)CP_UNLOCK_MTX(CP_DESIRED_MTX_ID);
    }
}

/*
 * 4KFF S/HS (0x5002) unified 4-slot table updater & tcalc_isp pre-patcher (v6.41):
 *   1) ALWAYS clears unused slot 2 (+0x34) & slot 3 (+0x4c), eliminating the zombie SRC3
 *      (3504x2336, 3504 % 32 == 16 != 0 -> RcResize RC_ERR:0x03 -> 5 Hz RCV overflow & REC freeze)
 *      left behind by stock 0x00446d7c whenever g[0x60] == 0x01010100 (Log Shooting + Display LUT ON).
 *   2) Splits LCD/EVF + HDMI Monitor (IMYCO1/IMYCO2/IMYCO3; live RBUF[49..51] proved VFYCI0/VFYCI1
 *      consume IMYCO1) onto 1920x1080 SRC2 (or SRC3 for IMYCO2/IMYCO3 when 720p Proxy is on SRC2)
 *      with lut_flag=1 while keeping Main Rec (IMYCO0) on 3840x2160 SRC1 with lut_flag=0 (pure S-Log3).
 *      Matched by og_proxy_frame (og_cp_gates.S) so OG_PROXY_OFF (1) confirms cleanly when log_split==1.
 */
void k60_4kff_apply_4slot(uint8_t *tbl, u32 proxy_mode) {
    if (!tbl)
        return;
    volatile u32 *w = (volatile u32 *)tbl;
    u32 g_mask = *(const volatile u32 *)(CP_DESIRED_STATE_G + 0x60u);
    u32 ei_eff = (*CUSTOM_LOG_MODE == 0u && MLUT_EI_STATE->active != 0u) ? 1u : 0u;
    u32 lut0 = (!ei_eff && (g_mask & 0xFFu)) ? 1u : 0u;
    u32 lut1 = (ei_eff || ((g_mask >> 8) & 0xFFu)) ? 1u : 0u;
    u32 lut2 = (ei_eff || ((g_mask >> 16) & 0xFFu)) ? 1u : 0u;
    u32 lut3 = (ei_eff || ((g_mask >> 24) & 0xFFu)) ? 1u : 0u;
    u32 log_split = (lut0 == 0u && (lut1 != 0u || lut2 != 0u || lut3 != 0u)) ? 1u : 0u;
    u32 fmt = w[0x2Cu / 4u]; /* slot1.fmt (2 = 10-bit 4:2:2) */
    if (fmt == 0u)
        fmt = 2u;

    u32 s1_ref, s2_ref = 0u, s3_ref = 0u;
    u32 s2_wh = 0u, s3_wh = 0u;
    u32 s1_lut = lut0, s2_lut = 0u, s3_lut = 0u;
    u32 c1 = 1u, c2 = 1u, c3 = 1u;

    if (!log_split) {
        if (proxy_mode == 1u) {
            s1_ref = 3u;
            s2_ref = 1u;
            s2_wh = 0x04380780u; /* 1920x1080 */
            s2_lut = lut1;
            c1 = 2u;
        } else if (proxy_mode == 2u) {
            s1_ref = 3u;
            s2_ref = 1u;
            s2_wh = 0x02D00500u; /* 1280x720 */
            s2_lut = lut1;
            c1 = 2u;
        } else {
            s1_ref = 4u;
        }
    } else {
        /* Log Shooting + Display LUT ON: Main Rec (ch0) -> SRC1 pure S-Log3 (lut=0);
         * LCD/EVF (ch1) + Monitor/HDMI (ch2/ch3) -> 1920x1080 SRC2 with lut=1 when Proxy is OFF/1080p,
         * or ch1 -> 1280x720 SRC2 (lut1) & ch2/ch3 -> 1920x1080 SRC3 (lut=1) when 720p Proxy is active. */
        s1_lut = 0u;
        if (proxy_mode == 0u || proxy_mode == 1u) {
            s1_ref = 1u; /* ch0 Main Rec only (pure S-Log3) */
            s2_ref = 3u; /* ch1 (LCD/EVF + 1080p Proxy) + ch2 + ch3 */
            s2_wh = 0x04380780u;
            s2_lut = 1u;
            c1 = 2u;
            c2 = 2u;
            c3 = 2u;
        } else {
            s1_ref = 1u; /* ch0 only */
            s2_ref = 1u; /* ch1 (720p Proxy + LCD/EVF) */
            s2_wh = 0x02D00500u;
            s2_lut = lut1;
            s3_ref = 2u; /* ch2 + ch3 (1080p Monitor/HDMI with LUT) */
            s3_wh = 0x04380780u;
            s3_lut = 1u;
            c1 = 2u;
            c2 = 3u;
            c3 = 3u;
        }
    }

    /* Stage geometry & metadata BEFORE publishing active slot refcnts / chan_to_slot. */
    w[0x18u / 4u] = 0u;      /* slot0.lut_flag = 0 */
    w[0x30u / 4u] = s1_lut;  /* slot1.lut_flag */
    if (s2_ref != 0u) {
        w[0x38u / 4u] = s2_wh;
        w[0x3Cu / 4u] = s2_wh;
        w[0x40u / 4u] = 0u;
        w[0x44u / 4u] = fmt;
        w[0x48u / 4u] = s2_lut;
    }
    if (s3_ref != 0u) {
        w[0x50u / 4u] = s3_wh;
        w[0x54u / 4u] = s3_wh;
        w[0x58u / 4u] = 0u;
        w[0x5Cu / 4u] = fmt;
        w[0x60u / 4u] = s3_lut;
    }
    tbl[0x7Cu] = 0u;         /* pool flag = 0 -> DMM 0x295 for 1080p/720p SRC2/SRC3 */
    __asm__ volatile("dmb ish" ::: "memory");

    /* Publish channel map and slot reference counts atomically. */
    w[0x6Cu / 4u] = 1u;      /* chan_to_slot[0] = slot 1 (SRC1) */
    w[0x70u / 4u] = c1;      /* chan_to_slot[1] */
    w[0x74u / 4u] = c2;      /* chan_to_slot[2] */
    w[0x78u / 4u] = c3;      /* chan_to_slot[3] */
    w[0x04u / 4u] = 0u;      /* slot0.refcnt = 0 */
    w[0x1Cu / 4u] = s1_ref;  /* slot1.refcnt */
    w[0x34u / 4u] = s2_ref;  /* slot2.refcnt */
    w[0x4Cu / 4u] = s3_ref;  /* slot3.refcnt */
    __asm__ volatile("dmb ish" ::: "memory");

    /* Scrub inactive slot 2 / slot 3 geometry after refcnt=0 is visible. */
    if (s2_ref == 0u) {
        w[0x38u / 4u] = 0u;
        w[0x3Cu / 4u] = 0u;
        w[0x40u / 4u] = 0u;
        w[0x44u / 4u] = 0u;
        w[0x48u / 4u] = 0u;
    }
    if (s3_ref == 0u) {
        w[0x50u / 4u] = 0u;
        w[0x54u / 4u] = 0u;
        w[0x58u / 4u] = 0u;
        w[0x5Cu / 4u] = 0u;
        w[0x60u / 4u] = 0u;
    }
}

static u32 tcalc_fill_16x9_src(u32 *in, u32 base_off, u32 crop_off, u32 h) {
    u32 bw, bh, cy;
    if (h == 1080u) {
        bw = 1920u; bh = 1280u; cy = 100u;
    } else if (h == 720u) {
        bw = 1280u; bh = 854u; cy = 67u;
    } else {
        return 0u;
    }
    in[base_off / 4u]        = bw;
    in[(base_off + 4u) / 4u] = bh;
    in[crop_off / 4u]        = cy;
    in[(crop_off + 4u) / 4u] = bw;
    in[(crop_off + 8u) / 4u] = h;
    return 1u;
}

void k60_4kff_tcalc_patch(u32 *in) {
    if (!in)
        return;
    u32 orig_nout = in[0x13Cu / 4u];
    u32 orig_h2   = in[0x118u / 4u];
    u32 orig_h3   = in[0x134u / 4u];
    R356_TCALC_BASE_FN(in);
    if (orig_nout >= 3u && tcalc_fill_16x9_src(in, 0x2Cu, 0x110u, orig_h2)) {
        u32 nout = 3u;
        if (orig_nout >= 4u && tcalc_fill_16x9_src(in, 0x34u, 0x12Cu, orig_h3))
            nout = 4u;
        in[0x13Cu / 4u] = nout;
    }
}
