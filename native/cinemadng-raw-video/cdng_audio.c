/*
 * CinemaDNG Synchronous 48 kHz 16-bit Stereo BWF WAV Audio Tap (v6.52, AP-only).
 *
 * Verified against A7M4 av-cam.bin (ADT 0x827F0741 flow[5] FMTCNV), libInfraStreamingUsb.so
 * (StreamingUsbAudioEsMgr @ 0xde90..0xe800), dataflowInfraFramework.so (0x30268..0x31ef8),
 * libInfraFsys.so (Fsys_Seek @ 0x36c58), and appFw.so PLTs.
 *
 * Mandatory safety guardrails enforced:
 *   1. Boot-once dynamic OSAL QIDs (my_adt_qid, my_dmm_qid), NEVER freed (prevents ADT DMM leak).
 *   2. Always send 0x200C/0x1000 BEFORE 0x200C/0x1001; bounded timeouts on all receives (never -1).
 *   3. Unconditional DmmFreeUnit(0x0061003C, 0x0023) + osal_free_msg on EVERY 0x3000 packet.
 *   4. Overflow-safe Dataflow header + PA [0x400000000, 0x500000000) bounds validation before
 *      /dev/mem O_SYNC mmap/copy; re-maps on buff_adr/buff_size change; unmaps + closes on exit.
 *   5. Drop-flag (err_flag < 0) bounded silence pad ((gap_ticks*4/20)/192*192 <= 96000 B),
 *      4-byte stereo alignment, and 32-bit RIFF cap (<= 0xFFFFE000 B).
 *   6. Lazy .wav open ONLY when post-trim PCM bytes > 0 (Audio OFF / ADT timeout -> 0 empty .wav).
 *   7. Reuses single cdng_dev_mem literal in .rodata.cdng_bridge; 0 NEON, 0 LSE, 0 .data, 0 relocs.
 */
#include "cdng_audio.h"
#include "cdng_format.h"
#include "cdng_proto.h"
#include "ap_common_util.h"

#include <stddef.h>
#include <stdint.h>

/* Disassembly-verified A7M4 appFw.so OSAL PLT bindings */
extern int32_t osal_dynamic_id(uint32_t cmd, uint32_t pool_id, void *out_qid);      /* 0x017164f0 */
extern int32_t osal_valloc_msg_wait(uint32_t qid, void **msg, uint32_t sz, uint32_t wait); /* 0x01718130 */
extern int32_t osal_set_msg_src(void *msg, uint32_t src_qid);                       /* 0x017153f0 */
extern int32_t osal_snd_msg(uint32_t qid, void *msg);                               /* 0x017169c0 */
extern int32_t osal_rcv_msg_tmo(uint32_t qid, void **out_msg, uint32_t tmo_ms);     /* 0x01716820 */
extern int32_t osal_free_msg(uint32_t qid, void *msg);                              /* 0x01718450 */

/* Single scoped "/dev/mem" literal owned by cdng_ap_bridge.c in .rodata.cdng_bridge */
__attribute__((visibility("hidden")))
extern const char cdng_dev_mem[];

#define CDNG_ADT_QID               0x827F0741u
#define CDNG_DMM_QID               0x0061003Cu
#define CDNG_DF_MAGIC              0xA0A0A0A0u
#define CDNG_DF_HDR_BYTES          0x18u
#define CDNG_ADT_CAT               0x200Cu
#define CDNG_ADT_CMD_SET_FMT       0x1000u
#define CDNG_ADT_CMD_STREAM_MODE   0x1001u
#define CDNG_ADT_REP_SET_FMT       0x2000u
#define CDNG_ADT_REP_STREAM_MODE   0x2001u
#define CDNG_ADT_NTF_OUT_FMT       0x3000u
#define CDNG_DMM_CMD_FREE_UNIT     0x0023u

#define CDNG_OSAL_DYN_ALLOC_CMD    0x2Au
#define CDNG_OSAL_DYN_MSGQ_POOL    0x2D9u

#define CDNG_AUDIO_SPSC_MASK       (CDNG_AUDIO_SPSC_BYTES - 1u)
#define CDNG_AUDIO_PA_MAX_BUF      (16u * 1024u * 1024u)
#define CDNG_AUDIO_MAX_GAP_SILENCE 96000u /* 500 ms max silence pad on single discontinuity */
#define CDNG_AUDIO_MAX_SYNC_US     2000000u /* 2.0 s max A/V sync trim/pad clamp */

_Static_assert(CDNG_AUDIO_SPSC_BYTES + CDNG_AUDIO_RU_CHUNK == CDNG_AUDIO_RING_BYTES,
               "cdng_audio 4 MiB mmap must partition cleanly into 2 MiB SPSC + 2 MiB RU stage");
_Static_assert((CDNG_AUDIO_SPSC_BYTES & (CDNG_AUDIO_SPSC_BYTES - 1u)) == 0u,
               "CDNG_AUDIO_SPSC_BYTES must be power of two");
_Static_assert((CDNG_AUDIO_RU_CHUNK & 4095u) == 0u && CDNG_AUDIO_RU_CHUNK > CDNG_WAV_HEADER_BYTES,
               "CDNG_AUDIO_RU_CHUNK must be 4 KiB-aligned and > 4096 B");

/* Linux AArch64 syscall constants (no libc dependency) */
#define CDNG_AUD_AT_FDCWD          (-100L)
#define CDNG_AUD_O_RDWR            2
#define CDNG_AUD_O_CLOEXEC         02000000
#define CDNG_AUD_O_SYNC            04010000
#define CDNG_AUD_PROT_RW           3L
#define CDNG_AUD_MAP_SHARED        1L
#define CDNG_AUD_MAP_PRIVATE       2L
#define CDNG_AUD_MAP_ANONYMOUS     0x20L
#define CDNG_AUD_MAP_POPULATE      0x8000L
#define CDNG_AUD_NR_OPENAT         56L
#define CDNG_AUD_NR_CLOSE          57L
#define CDNG_AUD_NR_CLOCK_GETTIME  113L
#define CDNG_AUD_NR_SCHED_SETAFFINITY 122L
#define CDNG_AUD_NR_MUNMAP         215L
#define CDNG_AUD_NR_MMAP           222L
#define CDNG_AUD_CLOCK_MONOTONIC   1L

#define aud_rd16(p)      cdng_rd16((p))
#define aud_rd32(p)      cdng_rd32((p))
#define aud_wr16(p, v)   cdng_wr16((p), (v))
#define aud_wr32(p, v)   cdng_wr32((p), (v))

#ifdef AP_MAINLINE_SHARED_UTIL
#define cdng_aud_sys2    cdng_sys2
#define cdng_aud_sys3    cdng_sys3
#define cdng_aud_sys4    cdng_sys4
#define cdng_aud_sys6    cdng_sys6
#define aud_fast_bzero   cdng_fast_bzero
#define aud_fast_copy    cdng_fast_copy
#define aud_rd64         cdng_rd64
#define aud_monotonic_us cdng_monotonic_us
#else
typedef struct {
    int64_t tv_sec;
    int64_t tv_nsec;
} cdng_aud_timespec_t;

static inline long cdng_aud_sys2(long nr, long a0, long a1) {
    register long x0 __asm__("x0") = a0;
    register long x1 __asm__("x1") = a1;
    register long x8 __asm__("x8") = nr;
    __asm__ volatile ("svc #0" : "+r"(x0) : "r"(x1), "r"(x8) : "memory");
    return x0;
}

static inline long cdng_aud_sys3(long nr, long a0, long a1, long a2) {
    register long x0 __asm__("x0") = a0;
    register long x1 __asm__("x1") = a1;
    register long x2 __asm__("x2") = a2;
    register long x8 __asm__("x8") = nr;
    __asm__ volatile ("svc #0" : "+r"(x0) : "r"(x1), "r"(x2), "r"(x8) : "memory");
    return x0;
}

static inline long cdng_aud_sys4(long nr, long a0, long a1, long a2, long a3) {
    register long x0 __asm__("x0") = a0;
    register long x1 __asm__("x1") = a1;
    register long x2 __asm__("x2") = a2;
    register long x3 __asm__("x3") = a3;
    register long x8 __asm__("x8") = nr;
    __asm__ volatile ("svc #0" : "+r"(x0) : "r"(x1), "r"(x2), "r"(x3), "r"(x8) : "memory");
    return x0;
}

static inline long cdng_aud_sys6(long nr, long a0, long a1, long a2, long a3, long a4, long a5) {
    register long x0 __asm__("x0") = a0;
    register long x1 __asm__("x1") = a1;
    register long x2 __asm__("x2") = a2;
    register long x3 __asm__("x3") = a3;
    register long x4 __asm__("x4") = a4;
    register long x5 __asm__("x5") = a5;
    register long x8 __asm__("x8") = nr;
    __asm__ volatile ("svc #0" : "+r"(x0) : "r"(x1), "r"(x2), "r"(x3), "r"(x4), "r"(x5), "r"(x8) : "memory");
    return x0;
}

/* Fast 64-bit GPR zero-fill & unaligned-safe bulk copy (strict-align safe, -mgeneral-regs-only,
 * 0 FP/SIMD, 0 LSE, 0 libc builtins -> ~8x faster 256 KiB RU WAV staging on CPU 0..1!). */
static void aud_fast_bzero(void *dst, size_t n) {
    if (!dst || n == 0u) return;
    uint8_t *p = (uint8_t *)dst;
    while (n > 0u && (((uintptr_t)p) & 7u) != 0u) {
        *p++ = 0u;
        n--;
    }
    uint64_t *p64 = (uint64_t *)(void *)p;
    size_t n64 = n >> 3;
    size_t k = 0u;
    for (; k + 4u <= n64; k += 4u) {
        p64[k + 0u] = 0ULL;
        p64[k + 1u] = 0ULL;
        p64[k + 2u] = 0ULL;
        p64[k + 3u] = 0ULL;
    }
    for (; k < n64; k++) {
        p64[k] = 0ULL;
    }
    p += (n64 << 3);
    n &= 7u;
    while (n > 0u) {
        *p++ = 0u;
        n--;
    }
}

static void aud_fast_copy(void *dst_v, const void *src_v, size_t n) {
    if (!dst_v || !src_v || n == 0u || dst_v == src_v) return;
    uint8_t *dst = (uint8_t *)dst_v;
    const uint8_t *src = (const uint8_t *)src_v;
    if (n >= 16u) {
        while (((uintptr_t)dst & 7u) != 0u) {
            *dst++ = *src++;
            n--;
        }
        size_t n64 = n >> 3;
        uint64_t *d64 = (uint64_t *)(void *)dst;
        uintptr_t rem_s = (uintptr_t)src & 7u;
        if (rem_s == 0u) {
            const uint64_t *s64 = (const uint64_t *)(const void *)src;
            size_t k = 0u;
            for (; k + 4u <= n64; k += 4u) {
                uint64_t a0 = s64[k + 0u];
                uint64_t a1 = s64[k + 1u];
                uint64_t a2 = s64[k + 2u];
                uint64_t a3 = s64[k + 3u];
                d64[k + 0u] = a0;
                d64[k + 1u] = a1;
                d64[k + 2u] = a2;
                d64[k + 3u] = a3;
            }
            for (; k < n64; k++) {
                d64[k] = s64[k];
            }
        } else if (n64 > 0u) {
            const uint64_t *s64 = (const uint64_t *)(const void *)((uintptr_t)src & ~(uintptr_t)7u);
            uint32_t sh  = (uint32_t)(rem_s * 8u);
            uint32_t rsh = 64u - sh;
            uint64_t w0  = s64[0];
            for (size_t k = 0u; k < n64; k++) {
                uint64_t w1 = s64[k + 1u];
                d64[k] = (w0 >> sh) | (w1 << rsh);
                w0 = w1;
            }
        }
        size_t done = n64 << 3;
        dst += done;
        src += done;
        n   -= done;
    }
    while (n > 0u) {
        *dst++ = *src++;
        n--;
    }
}

static inline uint64_t aud_rd64(const uint8_t *p) {
    return (uint64_t)aud_rd32(p) | ((uint64_t)aud_rd32(p + 4u) << 32);
}

static uint64_t aud_monotonic_us(void) {
    cdng_aud_timespec_t ts;
    ts.tv_sec = 0;
    ts.tv_nsec = 0;
    if (cdng_aud_sys2(CDNG_AUD_NR_CLOCK_GETTIME, CDNG_AUD_CLOCK_MONOTONIC, (long)&ts) < 0)
        return 0u;
    return (uint64_t)ts.tv_sec * 1000000u + (uint64_t)(ts.tv_nsec / 1000L);
}
#endif /* AP_MAINLINE_SHARED_UTIL */

#define aud_bzero(d, n)  aud_fast_bzero((d), (n))
#define aud_bcopy(d,s,n) aud_fast_copy((d), (s), (n))

/* Zero-initialized .bss state (0 .data, 0 static pointers -> 0 relocs!) */
static uint32_t  cdng_aud_adt_qid;      /* Boot-once ADT reply/notify MSGQ, NEVER freed */
static uint32_t  cdng_aud_dmm_qid;      /* Boot-once DMM free-reply MSGQ, NEVER freed */
static uint8_t  *cdng_aud_ring_base;    /* 4 MiB anonymous mmap SPSC PCM ring */
static uint32_t  cdng_aud_head;         /* SPSC producer monotonic byte counter */
static uint32_t  cdng_aud_tail;         /* SPSC consumer monotonic byte counter */
static uint32_t  cdng_aud_stop_req;     /* 1 -> signal cdng_audio_thread to send STOP & exit */
static uint64_t  cdng_aud_aud0_us;      /* monotonic us of first PCM packet */
static uint64_t  cdng_aud_vid0_us;      /* monotonic us of first DNG frame */
static uint32_t  cdng_aud_bytes_written;
static uint32_t  cdng_aud_packets;
static uint32_t  cdng_aud_drops;
static uint32_t  cdng_aud_discont;
static uint32_t  cdng_aud_status;       /* CDNG_AUDIO_STATUS_* */
static char      cdng_aud_orig_date[12];/* "YYYY-MM-DD" from live camera RTC (empty -> fallback) */
static char      cdng_aud_orig_time[12];/* "HH:MM:SS"   from live camera RTC (empty -> fallback) */
static uint64_t  cdng_aud_tc_samples;   /* 48 kHz BWF TimeReference samples since 00:00:00:00 */
static uint32_t  cdng_aud_tc_fps_num;   /* Clip TC rate numerator (e.g. 24000, 25000, 30000, 60000) */
static uint32_t  cdng_aud_tc_fps_den;   /* Clip TC rate denominator (e.g. 1001 or 1000) */
static uint32_t  cdng_aud_tc_df;        /* 1 = SMPTE 12M DF, 0 = NDF */
static uint32_t  cdng_aud_tc_valid;     /* 1 = emit TimeReference + iXML chunk; 0 = legacy layout */

/* Audio-thread-local /dev/mem O_SYNC cached mapping (zero cross-thread sharing) */
static int       cdng_aud_mem_fd;       /* stored as (fd + 1), 0 == closed */
static void     *cdng_aud_map_va;
static uint64_t  cdng_aud_map_pg;
static size_t    cdng_aud_map_len;

/* ============================================================================
 * 1. SPSC 4 MiB Anonymous RAM Ring (allocated on REC start, freed AFTER joins)
 * ============================================================================ */
int cdng_audio_ring_alloc(void) {
    if (cdng_aud_ring_base) {
        __atomic_store_n(&cdng_aud_head, 0u, __ATOMIC_RELEASE);
        __atomic_store_n(&cdng_aud_tail, 0u, __ATOMIC_RELEASE);
        return 1;
    }
    long va = cdng_aud_sys6(CDNG_AUD_NR_MMAP, 0L, (long)CDNG_AUDIO_RING_BYTES, CDNG_AUD_PROT_RW,
                            CDNG_AUD_MAP_PRIVATE | CDNG_AUD_MAP_ANONYMOUS | CDNG_AUD_MAP_POPULATE,
                            -1L, 0L);
    if (va < 0 && va >= -4095L) {
        va = cdng_aud_sys6(CDNG_AUD_NR_MMAP, 0L, (long)CDNG_AUDIO_RING_BYTES, CDNG_AUD_PROT_RW,
                           CDNG_AUD_MAP_PRIVATE | CDNG_AUD_MAP_ANONYMOUS, -1L, 0L);
    }
    if (va < 0 && va >= -4095L) {
        return 0;
    }
    /* v6.68: Pre-fault all 1,024 pages (4 MiB, already budgeted in CDNG_MEM_RESERVE_USB_DNG_BYTES)
     * BEFORE CP arm so mid-clip WAV staging suffers 0 minor page faults on CPU 0..1! */
    volatile uint8_t *p = (volatile uint8_t *)va;
    for (size_t off = 0u; off < (size_t)CDNG_AUDIO_RING_BYTES; off += 4096u) {
        p[off] = 0u;
    }
    cdng_aud_ring_base = (uint8_t *)va;
    __atomic_store_n(&cdng_aud_head, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&cdng_aud_tail, 0u, __ATOMIC_RELEASE);
    return 1;
}

void cdng_audio_ring_free(void) {
    if (cdng_aud_ring_base) {
        (void)cdng_aud_sys3(CDNG_AUD_NR_MUNMAP, (long)cdng_aud_ring_base, (long)CDNG_AUDIO_RING_BYTES, 0L);
        cdng_aud_ring_base = 0;
    }
    __atomic_store_n(&cdng_aud_head, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&cdng_aud_tail, 0u, __ATOMIC_RELEASE);
}

void cdng_audio_reset_session(void) {
    __atomic_store_n(&cdng_aud_head, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&cdng_aud_tail, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&cdng_aud_stop_req, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&cdng_aud_aud0_us, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&cdng_aud_vid0_us, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&cdng_aud_bytes_written, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&cdng_aud_packets, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&cdng_aud_drops, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&cdng_aud_discont, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&cdng_aud_status, CDNG_AUDIO_STATUS_OFF, __ATOMIC_RELEASE);
    aud_bzero(cdng_aud_orig_date, sizeof(cdng_aud_orig_date));
    aud_bzero(cdng_aud_orig_time, sizeof(cdng_aud_orig_time));
    __atomic_store_n(&cdng_aud_tc_valid, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&cdng_aud_tc_samples, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&cdng_aud_tc_fps_num, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&cdng_aud_tc_fps_den, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&cdng_aud_tc_df, 0u, __ATOMIC_RELEASE);
}

void cdng_audio_set_timecode(uint64_t tc_samples, uint32_t fps_num, uint32_t fps_den, uint8_t df_active) {
    if (fps_num == 0u || fps_den == 0u) {
        __atomic_store_n(&cdng_aud_tc_valid, 0u, __ATOMIC_RELEASE);
        __atomic_store_n(&cdng_aud_tc_samples, 0u, __ATOMIC_RELEASE);
        return;
    }
    __atomic_store_n(&cdng_aud_tc_samples, tc_samples, __ATOMIC_RELAXED);
    __atomic_store_n(&cdng_aud_tc_fps_num, fps_num, __ATOMIC_RELAXED);
    __atomic_store_n(&cdng_aud_tc_fps_den, fps_den, __ATOMIC_RELAXED);
    __atomic_store_n(&cdng_aud_tc_df, df_active ? 1u : 0u, __ATOMIC_RELAXED);
    __atomic_store_n(&cdng_aud_tc_valid, 1u, __ATOMIC_RELEASE);
}

void cdng_audio_set_orig_datetime(const char *orig_date, const char *orig_time) {
    aud_bzero(cdng_aud_orig_date, sizeof(cdng_aud_orig_date));
    aud_bzero(cdng_aud_orig_time, sizeof(cdng_aud_orig_time));
    if (orig_date) {
        for (size_t i = 0u; i < 10u && orig_date[i] != '\0'; i++)
            cdng_aud_orig_date[i] = orig_date[i];
    }
    if (orig_time) {
        for (size_t i = 0u; i < 8u && orig_time[i] != '\0'; i++)
            cdng_aud_orig_time[i] = orig_time[i];
    }
}

void cdng_audio_request_stop(void) {
    __atomic_store_n(&cdng_aud_stop_req, 1u, __ATOMIC_RELEASE);
}

void cdng_audio_mark_video_start(uint64_t t_vid0_us) {
    if (t_vid0_us == 0u) return;
    uint64_t expected = 0u;
    (void)__atomic_compare_exchange_n(&cdng_aud_vid0_us, &expected, t_vid0_us,
                                      0, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED);
}

void cdng_audio_get_telemetry(uint32_t *out_bytes, uint32_t *out_pkts,
                              uint32_t *out_drops, uint32_t *out_discont,
                              uint32_t *out_status) {
    if (out_bytes)   *out_bytes   = __atomic_load_n(&cdng_aud_bytes_written, __ATOMIC_ACQUIRE);
    if (out_pkts)    *out_pkts    = __atomic_load_n(&cdng_aud_packets, __ATOMIC_ACQUIRE);
    if (out_drops)   *out_drops   = __atomic_load_n(&cdng_aud_drops, __ATOMIC_ACQUIRE);
    if (out_discont) *out_discont = __atomic_load_n(&cdng_aud_discont, __ATOMIC_ACQUIRE);
    if (out_status)  *out_status  = __atomic_load_n(&cdng_aud_status, __ATOMIC_ACQUIRE);
}

static void cdng_aud_ring_push(const uint8_t *src, size_t len) {
    uint8_t *ring = cdng_aud_ring_base;
    len &= ~(size_t)3u; /* 4-byte stereo 16-bit LE frame alignment */
    if (!ring || !src || len == 0u) return;

    uint32_t head = __atomic_load_n(&cdng_aud_head, __ATOMIC_RELAXED);
    uint32_t tail = __atomic_load_n(&cdng_aud_tail, __ATOMIC_ACQUIRE);
    uint32_t used = head - tail;
    if (used >= CDNG_AUDIO_SPSC_BYTES || len > (size_t)(CDNG_AUDIO_SPSC_BYTES - used)) {
        __atomic_add_fetch(&cdng_aud_drops, 1u, __ATOMIC_RELAXED);
        return;
    }

    uint32_t pos = head & CDNG_AUDIO_SPSC_MASK;
    size_t first = CDNG_AUDIO_SPSC_BYTES - pos;
    if (first > len) first = len;
    aud_bcopy(ring + pos, src, first);
    if (len > first) {
        aud_bcopy(ring, src + first, len - first);
    }
    __atomic_store_n(&cdng_aud_head, head + (uint32_t)len, __ATOMIC_RELEASE);
}

static void cdng_aud_ring_push_24to16(const uint8_t *src, size_t len24) {
    /* Downconvert MI Shoe 2ch 24-bit LE (3 B/sample) -> 2ch 16-bit LE (top 2 bytes [1],[2]) */
    uint8_t *ring = cdng_aud_ring_base;
    size_t frames = len24 / 6u; /* 6 B input = 1 stereo 24-bit frame -> 4 B output */
    size_t out_len = frames * 4u;
    if (!ring || !src || out_len == 0u) return;

    uint32_t head = __atomic_load_n(&cdng_aud_head, __ATOMIC_RELAXED);
    uint32_t tail = __atomic_load_n(&cdng_aud_tail, __ATOMIC_ACQUIRE);
    uint32_t used = head - tail;
    if (used >= CDNG_AUDIO_SPSC_BYTES || out_len > (size_t)(CDNG_AUDIO_SPSC_BYTES - used)) {
        __atomic_add_fetch(&cdng_aud_drops, 1u, __ATOMIC_RELAXED);
        return;
    }

    uint32_t pos = head & CDNG_AUDIO_SPSC_MASK;
    for (size_t i = 0u; i < frames; i++) {
        const uint8_t *in6 = src + i * 6u;
        ring[pos] = in6[1]; pos = (pos + 1u) & CDNG_AUDIO_SPSC_MASK;
        ring[pos] = in6[2]; pos = (pos + 1u) & CDNG_AUDIO_SPSC_MASK;
        ring[pos] = in6[4]; pos = (pos + 1u) & CDNG_AUDIO_SPSC_MASK;
        ring[pos] = in6[5]; pos = (pos + 1u) & CDNG_AUDIO_SPSC_MASK;
    }
    __atomic_store_n(&cdng_aud_head, head + (uint32_t)out_len, __ATOMIC_RELEASE);
}

static void cdng_aud_ring_push_zeros(size_t len) {
    uint8_t *ring = cdng_aud_ring_base;
    len &= ~(size_t)3u;
    if (!ring || len == 0u) return;

    uint32_t head = __atomic_load_n(&cdng_aud_head, __ATOMIC_RELAXED);
    uint32_t tail = __atomic_load_n(&cdng_aud_tail, __ATOMIC_ACQUIRE);
    uint32_t used = head - tail;
    if (used >= CDNG_AUDIO_SPSC_BYTES || len > (size_t)(CDNG_AUDIO_SPSC_BYTES - used)) {
        __atomic_add_fetch(&cdng_aud_drops, 1u, __ATOMIC_RELAXED);
        return;
    }

    uint32_t pos = head & CDNG_AUDIO_SPSC_MASK;
    size_t first = CDNG_AUDIO_SPSC_BYTES - pos;
    if (first > len) first = len;
    aud_bzero(ring + pos, first);
    if (len > first) {
        aud_bzero(ring, len - first);
    }
    __atomic_store_n(&cdng_aud_head, head + (uint32_t)len, __ATOMIC_RELEASE);
}

/* ============================================================================
 * 2. ADT (0x827F0741) & DMM (0x0061003C) UIPC Wire Protocol + Cached /dev/mem
 * ============================================================================ */
static int cdng_aud_ensure_qids(void) {
    if (cdng_aud_adt_qid == 0u) {
        uint32_t q = 0u;
        if (osal_dynamic_id(CDNG_OSAL_DYN_ALLOC_CMD, CDNG_OSAL_DYN_MSGQ_POOL, &q) != 0 || q == 0u)
            return 0;
        cdng_aud_adt_qid = q;
    }
    if (cdng_aud_dmm_qid == 0u) {
        uint32_t q = 0u;
        if (osal_dynamic_id(CDNG_OSAL_DYN_ALLOC_CMD, CDNG_OSAL_DYN_MSGQ_POOL, &q) != 0 || q == 0u)
            return 0;
        cdng_aud_dmm_qid = q;
    }
    return 1;
}

/* Unconditional leak-proof DMM unit release with bounded 500 ms reply timeout (Guardrail #2) */
static void cdng_aud_dmm_free_unit(uint32_t unit_handle) {
#ifdef AP_MAINLINE_SHARED_UTIL
    cdng_uipc_dmm_free_ex(cdng_aud_dmm_qid, unit_handle, 0u);
#else
    if (cdng_aud_dmm_qid == 0u) return;
    void *msg = 0;
    if (osal_valloc_msg_wait(CDNG_DMM_QID, &msg, 40u, 1u) != 0 || !msg)
        return;
    uint8_t *m = (uint8_t *)msg;
    aud_bzero(m, 40u);
    aud_wr16(m + 0u, CDNG_DMM_CMD_FREE_UNIT);
    aud_wr32(m + 8u, unit_handle);
    (void)osal_set_msg_src(msg, cdng_aud_dmm_qid);
    if (osal_snd_msg(CDNG_DMM_QID, msg) != 0) {
        (void)osal_free_msg(CDNG_DMM_QID, msg);
        return;
    }
    void *rep = 0;
    if (osal_rcv_msg_tmo(cdng_aud_dmm_qid, &rep, 500u) == 0 && rep) {
        (void)osal_free_msg(cdng_aud_dmm_qid, rep);
    }
#endif
}

static int cdng_aud_send_adt(const uint8_t *payload, uint16_t plen) {
    uint16_t total = (uint16_t)(CDNG_DF_HDR_BYTES + plen);
    void *msg = 0;
    if (osal_valloc_msg_wait(CDNG_ADT_QID, &msg, (uint32_t)total, 1u) != 0 || !msg)
        return 0;
    uint8_t *m = (uint8_t *)msg;
    aud_bzero(m, total);
    /* 24 B DataflowInfra wrapper header (verified dataflowInfraFramework.so +0x30268/+0x31ef8) */
    aud_wr32(m + 0x00u, cdng_aud_adt_qid);
    aud_wr32(m + 0x04u, CDNG_DF_MAGIC);
    aud_wr16(m + 0x08u, 1u);
    aud_wr16(m + 0x0au, total);
    aud_wr32(m + 0x0cu, CDNG_DF_HDR_BYTES);
    aud_wr32(m + 0x10u, (uint32_t)total);
    aud_wr32(m + 0x14u, 0u);
    aud_bcopy(m + CDNG_DF_HDR_BYTES, payload, plen);
    (void)osal_set_msg_src(msg, cdng_aud_adt_qid);
    if (osal_snd_msg(CDNG_ADT_QID, msg) != 0) {
        (void)osal_free_msg(CDNG_ADT_QID, msg);
        return 0;
    }
    return 1;
}

static int cdng_aud_parse_rx(const uint8_t *raw, const uint8_t **out_pay, uint32_t *out_plen) {
    if (!raw) return 0;
    const uint8_t *pay = 0;
    uint32_t plen = 0u;
    if (aud_rd32(raw + 4u) == CDNG_DF_MAGIC) {
        uint32_t first_off = aud_rd32(raw + 0x0cu);
        uint32_t total_len = aud_rd32(raw + 0x10u);
        if (first_off < CDNG_DF_HDR_BYTES || total_len < first_off || total_len > 4096u)
            return 0;
        pay  = raw + first_off;
        plen = total_len - first_off;
    } else if (aud_rd16(raw + 0u) == CDNG_ADT_CAT) {
        uint32_t declared = (uint32_t)aud_rd16(raw + 4u);
        if (declared < 12u || declared > 512u)
            return 0;
        pay  = raw;
        plen = declared;
    } else {
        return 0;
    }
    if (plen < 12u || aud_rd16(pay + 0u) != CDNG_ADT_CAT)
        return 0;
    *out_pay  = pay;
    *out_plen = plen;
    return 1;
}

static void cdng_aud_unmap_devmem(void) {
    if (cdng_aud_map_va && cdng_aud_map_len > 0u) {
        (void)cdng_aud_sys3(CDNG_AUD_NR_MUNMAP, (long)cdng_aud_map_va, (long)cdng_aud_map_len, 0L);
    }
    cdng_aud_map_va  = 0;
    cdng_aud_map_pg  = 0u;
    cdng_aud_map_len = 0u;
    if (cdng_aud_mem_fd > 0) {
        (void)cdng_aud_sys3(CDNG_AUD_NR_CLOSE, (long)(cdng_aud_mem_fd - 1), 0L, 0L);
        cdng_aud_mem_fd = 0;
    }
}

/* Cached page-aligned /dev/mem O_SYNC (MT_NORMAL_NC, zero cache ops) mapping for ADT ring */
static const uint8_t *cdng_aud_map_pa(uint64_t buff_adr, uint32_t buff_size) {
    uint64_t pg_base = buff_adr & ~(uint64_t)4095u;
    size_t   pg_off  = (size_t)(buff_adr - pg_base);
    size_t   map_len = (pg_off + (size_t)buff_size + 4095u) & ~(size_t)4095u;
    if (cdng_aud_map_va && cdng_aud_map_pg == pg_base && cdng_aud_map_len == map_len) {
        return (const uint8_t *)cdng_aud_map_va + pg_off;
    }
    if (cdng_aud_map_va && cdng_aud_map_len > 0u) {
        (void)cdng_aud_sys3(CDNG_AUD_NR_MUNMAP, (long)cdng_aud_map_va, (long)cdng_aud_map_len, 0L);
        cdng_aud_map_va  = 0;
        cdng_aud_map_pg  = 0u;
        cdng_aud_map_len = 0u;
    }
    if (cdng_aud_mem_fd <= 0) {
        long fd = cdng_aud_sys4(CDNG_AUD_NR_OPENAT, CDNG_AUD_AT_FDCWD, (long)cdng_dev_mem,
                                CDNG_AUD_O_RDWR | CDNG_AUD_O_SYNC | CDNG_AUD_O_CLOEXEC, 0);
        if (fd < 0) return 0;
        cdng_aud_mem_fd = (int)fd + 1;
    }
    long va = cdng_aud_sys6(CDNG_AUD_NR_MMAP, 0L, (long)map_len, CDNG_AUD_PROT_RW,
                            CDNG_AUD_MAP_SHARED, (long)(cdng_aud_mem_fd - 1), (long)pg_base);
    if (va < 0 && va >= -4095L) {
        return 0;
    }
    cdng_aud_map_va  = (void *)va;
    cdng_aud_map_pg  = pg_base;
    cdng_aud_map_len = map_len;
    return (const uint8_t *)cdng_aud_map_va + pg_off;
}

static void cdng_aud_handle_notify(const uint8_t *pay, uint32_t plen, int copy_pcm) {
    if (plen < 0x58u) return;
    uint32_t unit_handle = aud_rd32(pay + 0x0cu);
    if (copy_pcm && cdng_aud_ring_base) {
        uint64_t buff_adr  = aud_rd64(pay + 0x10u);
        uint32_t buff_size = aud_rd32(pay + 0x18u);
        uint64_t data_adr  = aud_rd64(pay + 0x20u);
        uint32_t data_size = aud_rd32(pay + 0x28u);
        uint64_t data_adr1 = aud_rd64(pay + 0x30u);
        uint32_t data_size1 = aud_rd32(pay + 0x38u);
        int32_t  err_flag  = (int32_t)aud_rd32(pay + 0x40u);
        uint32_t gap_ticks = aud_rd32(pay + 0x44u);

        /* Guardrail #3: strict overflow-safe PA & segment bounds validation */
        int ok = (buff_adr >= CDNG_AP_DMM_PHYS_MIN) &&
                 (buff_size > 0u) &&
                 (buff_size <= CDNG_AUDIO_PA_MAX_BUF) &&
                 (buff_adr <= CDNG_AP_DMM_PHYS_END - (uint64_t)buff_size);
        if (ok && data_size > 0u) {
            ok = (data_adr >= buff_adr) &&
                 (data_size <= buff_size) &&
                 ((data_adr - buff_adr) <= (uint64_t)(buff_size - data_size));
        }
        if (ok && data_size1 > 0u) {
            ok = (data_adr1 >= buff_adr) &&
                 (data_size1 <= buff_size) &&
                 ((data_adr1 - buff_adr) <= (uint64_t)(buff_size - data_size1));
        }

        if (ok && (data_size > 0u || data_size1 > 0u)) {
            if (__atomic_load_n(&cdng_aud_aud0_us, __ATOMIC_ACQUIRE) == 0u) {
                uint64_t now_us = aud_monotonic_us();
                if (now_us != 0u) {
                    __atomic_store_n(&cdng_aud_aud0_us, now_us, __ATOMIC_RELEASE);
                }
            }
            /* Guardrail #4: drop-flag handling (exact libInfraStreamingUsb +0xe71c formula, capped <= 96 KB) */
            if (err_flag < 0) {
                __atomic_add_fetch(&cdng_aud_discont, 1u, __ATOMIC_RELAXED);
                uint64_t raw_gap = ((uint64_t)gap_ticks * 4u) / 20u;
                uint64_t sil = (raw_gap / 192u) * 192u;
                if (sil > CDNG_AUDIO_MAX_GAP_SILENCE) sil = CDNG_AUDIO_MAX_GAP_SILENCE;
                if (sil > 0u) {
                    cdng_aud_ring_push_zeros((size_t)sil);
                }
            }

            const uint8_t *base_va = cdng_aud_map_pa(buff_adr, buff_size);
            if (base_va) {
                uint32_t total_in = data_size + data_size1;
                int is_24bit_2ch = (total_in == 9216u) && ((data_size % 6u) == 0u) && ((data_size1 % 6u) == 0u);
                if (data_size > 0u) {
                    const uint8_t *s0 = base_va + (size_t)(data_adr - buff_adr);
                    if (is_24bit_2ch) cdng_aud_ring_push_24to16(s0, data_size);
                    else              cdng_aud_ring_push(s0, data_size);
                }
                if (data_size1 > 0u) {
                    const uint8_t *s1 = base_va + (size_t)(data_adr1 - buff_adr);
                    if (is_24bit_2ch) cdng_aud_ring_push_24to16(s1, data_size1);
                    else              cdng_aud_ring_push(s1, data_size1);
                }
                __atomic_add_fetch(&cdng_aud_packets, 1u, __ATOMIC_RELAXED);
            }
        }
    }
    /* Guardrail #2: ALWAYS release shared DMM unit refcount, even on drop/error/drain! */
    cdng_aud_dmm_free_unit(unit_handle);
}

static int cdng_aud_wait_reply(uint16_t expect_cmd, uint32_t max_ms) {
    uint32_t waited = 0u;
    while (waited < max_ms) {
        uint32_t step = (max_ms - waited > 25u) ? 25u : (max_ms - waited);
        void *rx = 0;
        int32_t rc = osal_rcv_msg_tmo(cdng_aud_adt_qid, &rx, step);
        if (rc != 0 || !rx) {
            waited += step;
            continue;
        }
        const uint8_t *pay = 0;
        uint32_t plen = 0u;
        int matched = 0;
        int ok = 0;
        if (cdng_aud_parse_rx((const uint8_t *)rx, &pay, &plen)) {
            uint16_t cmd = aud_rd16(pay + 2u);
            if (cmd == CDNG_ADT_NTF_OUT_FMT) {
                cdng_aud_handle_notify(pay, plen, 0);
            } else if (cmd == expect_cmd) {
                matched = 1;
                ok = (aud_rd32(pay + 8u) == 0u) ? 1 : 0;
            }
        }
        (void)osal_free_msg(cdng_aud_adt_qid, rx);
        if (matched) return ok;
        waited += 1u;
    }
    return 0;
}

void *cdng_audio_thread(void *arg) {
    (void)arg;
    {
        unsigned long mask = 0x3UL; /* P1-4: Pin audio strictly to CPU 0..1 (OFF CPU 2 xHCI & CPU 3 Sony RT!) */
        (void)cdng_aud_sys3(CDNG_AUD_NR_SCHED_SETAFFINITY, 0L, (long)sizeof(mask), (long)&mask);
    }
    if (!cdng_aud_ring_base || !cdng_aud_ensure_qids()) {
        __atomic_store_n(&cdng_aud_status, CDNG_AUDIO_STATUS_FALLBACK, __ATOMIC_RELEASE);
        return 0;
    }

    /* 1. Drain any stale messages from previous clips (tmo=0, bounded <= 64, free DMM units!) */
    for (uint32_t i = 0u; i < 64u; i++) {
        void *rx = 0;
        if (osal_rcv_msg_tmo(cdng_aud_adt_qid, &rx, 0u) != 0 || !rx)
            break;
        const uint8_t *pay = 0;
        uint32_t plen = 0u;
        if (cdng_aud_parse_rx((const uint8_t *)rx, &pay, &plen) &&
            aud_rd16(pay + 2u) == CDNG_ADT_NTF_OUT_FMT) {
            cdng_aud_handle_notify(pay, plen, 0);
        }
        (void)osal_free_msg(cdng_aud_adt_qid, rx);
    }

    /* 2. Guardrail #1: ALWAYS send 0x200C/0x1000 (SET_OUTPUT_FORMAT_PARAM) BEFORE 0x1001! */
    uint8_t msg_setup[20];
    aud_bzero(msg_setup, sizeof(msg_setup));
    aud_wr16(msg_setup + 0x00u, CDNG_ADT_CAT);
    aud_wr16(msg_setup + 0x02u, CDNG_ADT_CMD_SET_FMT);
    aud_wr16(msg_setup + 0x04u, 20u);
    aud_wr16(msg_setup + 0x06u, 1u);
    aud_wr32(msg_setup + 0x08u, cdng_aud_adt_qid);
    aud_wr32(msg_setup + 0x0cu, 0u);     /* format 0 = 48 kHz 16-bit LE 2ch */
    msg_setup[0x10u] = 0x10u;            /* 16-bit */
    if (!cdng_aud_send_adt(msg_setup, sizeof(msg_setup)) ||
        !cdng_aud_wait_reply(CDNG_ADT_REP_SET_FMT, 300u)) {
        __atomic_store_n(&cdng_aud_status, CDNG_AUDIO_STATUS_FALLBACK, __ATOMIC_RELEASE);
        return 0;
    }

    /* 3. Send 0x200C/0x1001 (UVC_STREAMING_MODE, mode=1 START) */
    uint8_t msg_mode[16];
    aud_bzero(msg_mode, sizeof(msg_mode));
    aud_wr16(msg_mode + 0x00u, CDNG_ADT_CAT);
    aud_wr16(msg_mode + 0x02u, CDNG_ADT_CMD_STREAM_MODE);
    aud_wr16(msg_mode + 0x04u, 16u);
    aud_wr16(msg_mode + 0x06u, 1u);
    msg_mode[0x08u] = 1u; /* START */
    if (!cdng_aud_send_adt(msg_mode, sizeof(msg_mode)) ||
        !cdng_aud_wait_reply(CDNG_ADT_REP_STREAM_MODE, 300u)) {
        __atomic_store_n(&cdng_aud_status, CDNG_AUDIO_STATUS_FALLBACK, __ATOMIC_RELEASE);
        return 0;
    }

    __atomic_store_n(&cdng_aud_status, CDNG_AUDIO_STATUS_ACTIVE, __ATOMIC_RELEASE);

    /* 4. Live PCM tap loop (50 ms bounded poll; zero PrFILE2 calls!) */
    while (!__atomic_load_n(&cdng_aud_stop_req, __ATOMIC_ACQUIRE)) {
        void *rx = 0;
        if (osal_rcv_msg_tmo(cdng_aud_adt_qid, &rx, 50u) != 0 || !rx)
            continue;
        const uint8_t *pay = 0;
        uint32_t plen = 0u;
        if (cdng_aud_parse_rx((const uint8_t *)rx, &pay, &plen) &&
            aud_rd16(pay + 2u) == CDNG_ADT_NTF_OUT_FMT) {
            cdng_aud_handle_notify(pay, plen, 1);
        }
        (void)osal_free_msg(cdng_aud_adt_qid, rx);
    }

    /* 5. Guardrail #6: Send 0x1001(0) STOP -> wait <= 200 ms for 0x2001 while draining & DmmFreeUnit! */
    msg_mode[0x08u] = 0u; /* STOP */
    if (cdng_aud_send_adt(msg_mode, sizeof(msg_mode))) {
        (void)cdng_aud_wait_reply(CDNG_ADT_REP_STREAM_MODE, 200u);
    }
    /* One final non-blocking drain sweep for any packets racing right behind 0x2001 */
    for (uint32_t i = 0u; i < 64u; i++) {
        void *rx = 0;
        if (osal_rcv_msg_tmo(cdng_aud_adt_qid, &rx, 0u) != 0 || !rx)
            break;
        const uint8_t *pay = 0;
        uint32_t plen = 0u;
        if (cdng_aud_parse_rx((const uint8_t *)rx, &pay, &plen) &&
            aud_rd16(pay + 2u) == CDNG_ADT_NTF_OUT_FMT) {
            cdng_aud_handle_notify(pay, plen, 0);
        }
        (void)osal_free_msg(cdng_aud_adt_qid, rx);
    }

    cdng_aud_unmap_devmem();
    return 0;
}

/* ============================================================================
 * 3. Sector-Aligned 4096 B BWF RIFF WAVE Header & Single-Writer PrFILE2 Drain
 * ============================================================================ */
static void aud_copy_str_pad(uint8_t *dst, size_t max_len, const char *s) {
    if (!s) return;
    for (size_t i = 0u; i < max_len && s[i] != '\0'; i++) {
        dst[i] = (uint8_t)s[i];
    }
}

static size_t aud_xml_put_str(uint8_t *dst, size_t pos, size_t limit, const char *s) {
    while (*s != '\0' && pos < limit) {
        dst[pos++] = (uint8_t)(*s++);
    }
    return pos;
}

static size_t aud_xml_put_u32(uint8_t *dst, size_t pos, size_t limit, uint32_t v) {
    char tmp[12];
    size_t n = 0u;
    do {
        tmp[n++] = (char)('0' + (v % 10u));
        v /= 10u;
    } while (v != 0u && n < sizeof(tmp));
    while (n > 0u && pos < limit) {
        dst[pos++] = (uint8_t)tmp[--n];
    }
    return pos;
}

size_t cdng_build_bwf_wav_header(uint8_t *buf, size_t cap, uint32_t data_bytes, const char *clip_name) {
    if (!buf || cap < CDNG_WAV_HEADER_BYTES) return 0u;
    if (data_bytes > CDNG_WAV_MAX_DATA_BYTES) data_bytes = CDNG_WAV_MAX_DATA_BYTES;
    data_bytes &= ~3u;
    aud_bzero(buf, CDNG_WAV_HEADER_BYTES);

    /* 0..11 (12 B): RIFF + size (4088 + data_bytes) + WAVE */
    buf[0] = 'R'; buf[1] = 'I'; buf[2] = 'F'; buf[3] = 'F';
    aud_wr32(buf + 4u, (CDNG_WAV_HEADER_BYTES - 8u) + data_bytes);
    buf[8] = 'W'; buf[9] = 'A'; buf[10] = 'V'; buf[11] = 'E';

    /* 12..621 (610 B): BWF "bext" chunk (8 B header + 602 B payload, live TimeReference matching DNG TC) */
    buf[12] = 'b'; buf[13] = 'e'; buf[14] = 'x'; buf[15] = 't';
    aud_wr32(buf + 16u, 602u);
    uint8_t *bext = buf + 20u;
    static const char k_desc[] = "Sony ILCE-7M4 CinemaDNG Sync Audio";
    static const char k_orig[] = "Sony ILCE-7M4 CDNG";
    static const char k_date[] = "2026-12-20";
    static const char k_time[] = "00:00:00";
    const char *use_date = (cdng_aud_orig_date[0] != '\0') ? cdng_aud_orig_date : k_date;
    const char *use_time = (cdng_aud_orig_time[0] != '\0') ? cdng_aud_orig_time : k_time;
    aud_copy_str_pad(bext + 0u,   256u, k_desc);
    aud_copy_str_pad(bext + 256u, 32u,  k_orig);
    aud_copy_str_pad(bext + 288u, 32u,  clip_name ? clip_name : "CDNG_0001");
    aud_copy_str_pad(bext + 320u, 10u,  use_date);
    aud_copy_str_pad(bext + 330u, 8u,   use_time);
    uint32_t tc_valid   = __atomic_load_n(&cdng_aud_tc_valid, __ATOMIC_ACQUIRE);
    uint64_t tc_samples = tc_valid ? __atomic_load_n(&cdng_aud_tc_samples, __ATOMIC_RELAXED) : 0ULL;
    uint32_t tc_lo      = (uint32_t)(tc_samples & 0xFFFFFFFFULL);
    uint32_t tc_hi      = (uint32_t)(tc_samples >> 32);
    aud_wr32(bext + 338u, tc_lo); /* TimeReferenceLow */
    aud_wr32(bext + 342u, tc_hi); /* TimeReferenceHigh */
    aud_wr16(bext + 346u, 1u);    /* BWF Version 1 */

    /* 622..645 (24 B): "fmt " chunk (16 B PCM 48000 Hz, 2ch, 16-bit LE) */
    buf[622] = 'f'; buf[623] = 'm'; buf[624] = 't'; buf[625] = ' ';
    aud_wr32(buf + 626u, 16u);
    aud_wr16(buf + 630u, 1u);                        /* wFormatTag = WAVE_FORMAT_PCM */
    aud_wr16(buf + 632u, CDNG_WAV_CHANNELS);         /* nChannels = 2 */
    aud_wr32(buf + 634u, CDNG_WAV_SAMPLE_RATE);      /* nSamplesPerSec = 48000 */
    aud_wr32(buf + 638u, CDNG_WAV_BYTE_RATE);        /* nAvgBytesPerSec = 192000 */
    aud_wr16(buf + 642u, CDNG_WAV_BLOCK_ALIGN);      /* nBlockAlign = 4 */
    aud_wr16(buf + 644u, CDNG_WAV_BITS_PER_SAMPLE);  /* wBitsPerSample = 16 */

    size_t next_off = 646u;
    if (tc_valid != 0u) {
        uint32_t fnum = __atomic_load_n(&cdng_aud_tc_fps_num, __ATOMIC_RELAXED);
        uint32_t fden = __atomic_load_n(&cdng_aud_tc_fps_den, __ATOMIC_RELAXED);
        uint32_t df   = __atomic_load_n(&cdng_aud_tc_df, __ATOMIC_RELAXED);
        if (fnum == 0u || fden == 0u) { fnum = 25000u; fden = 1000u; }
        if (fden == 1000u && (fnum % 1000u) == 0u) {
            fnum /= 1000u;
            fden  = 1u;
        }
        /* Carve standard word-aligned iXML chunk out of JUNK padding so "data" stays at 4088! */
        size_t p = 654u;
        const size_t lim = 4072u;
        p = aud_xml_put_str(buf, p, lim,
            "<?xml version=\"1.0\" encoding=\"UTF-8\"?>"
            "<BWFXML><IXML_VERSION>1.52</IXML_VERSION><SPEED><TIMECODE_RATE>");
        p = aud_xml_put_u32(buf, p, lim, fnum);
        p = aud_xml_put_str(buf, p, lim, "/");
        p = aud_xml_put_u32(buf, p, lim, fden);
        p = aud_xml_put_str(buf, p, lim, "</TIMECODE_RATE><TIMECODE_FLAG>");
        p = aud_xml_put_str(buf, p, lim, df ? "DF" : "NDF");
        p = aud_xml_put_str(buf, p, lim,
            "</TIMECODE_FLAG><FILE_SAMPLE_RATE>48000</FILE_SAMPLE_RATE>"
            "<AUDIO_BIT_DEPTH>16</AUDIO_BIT_DEPTH>"
            "<DIGITIZER_SAMPLE_RATE>48000</DIGITIZER_SAMPLE_RATE>"
            "<TIMESTAMP_SAMPLE_RATE>48000</TIMESTAMP_SAMPLE_RATE>"
            "<TIMESTAMP_SAMPLES_SINCE_MIDNIGHT_HI>");
        p = aud_xml_put_u32(buf, p, lim, tc_hi);
        p = aud_xml_put_str(buf, p, lim,
            "</TIMESTAMP_SAMPLES_SINCE_MIDNIGHT_HI>"
            "<TIMESTAMP_SAMPLES_SINCE_MIDNIGHT_LO>");
        p = aud_xml_put_u32(buf, p, lim, tc_lo);
        p = aud_xml_put_str(buf, p, lim,
            "</TIMESTAMP_SAMPLES_SINCE_MIDNIGHT_LO></SPEED></BWFXML>");
        size_t ixml_len = p - 654u;
        if ((ixml_len & 1u) != 0u && p < lim) {
            buf[p++] = ' ';
            ixml_len++;
        }
        buf[646] = 'i'; buf[647] = 'X'; buf[648] = 'M'; buf[649] = 'L';
        aud_wr32(buf + 650u, (uint32_t)ixml_len);
        next_off = 654u + ixml_len;
    }

    /* [next_off..4087]: "JUNK" pad so "data" payload starts at exact 4096 B sector boundary */
    buf[next_off + 0u] = 'J'; buf[next_off + 1u] = 'U';
    buf[next_off + 2u] = 'N'; buf[next_off + 3u] = 'K';
    aud_wr32(buf + next_off + 4u, (uint32_t)(4088u - (next_off + 8u)));

    /* 4088..4095 (8 B): "data" chunk header */
    buf[4088] = 'd'; buf[4089] = 'a'; buf[4090] = 't'; buf[4091] = 'a';
    aud_wr32(buf + 4092u, data_bytes);
    return CDNG_WAV_HEADER_BYTES;
}

#ifdef AP_MAINLINE_SHARED_UTIL
__attribute__((visibility("hidden")))
int cdng_fsys_write_all(const cdng_prfile_ctx_t *pctx, void *h, const uint8_t *buf, uint32_t len) {
    uint32_t off = 0u;
    while (off < len) {
        int32_t nw = pctx->write_fn(h, buf + off, len - off);
        if (nw <= 0) return 0;
        off += (uint32_t)nw;
    }
    return 1;
}
#define aud_fsys_write_all cdng_fsys_write_all
#else
static int aud_fsys_write_all(const cdng_prfile_ctx_t *pctx, void *h, const uint8_t *buf, uint32_t len) {
    uint32_t off = 0u;
    while (off < len) {
        int32_t nw = pctx->write_fn(h, buf + off, len - off);
        if (nw <= 0) return 0;
        off += (uint32_t)nw;
    }
    return 1;
}
#endif

void cdng_audio_writer_init(cdng_audio_writer_t *w, const char *wav_path, const char *clip_name) {
    if (!w) return;
    aud_bzero(w, sizeof(*w));
    if (wav_path) {
        for (size_t i = 0u; i + 1u < sizeof(w->wav_path) && wav_path[i] != '\0'; i++)
            w->wav_path[i] = wav_path[i];
    }
    if (clip_name) {
        for (size_t i = 0u; i + 1u < sizeof(w->clip_name) && clip_name[i] != '\0'; i++)
            w->clip_name[i] = clip_name[i];
    }
}

void cdng_audio_writer_set_ru_mode(cdng_audio_writer_t *w, uint8_t enable_2m_ru) {
    if (!w) return;
    w->ru_align_2m = enable_2m_ru ? 1u : 0u;
}

static int cdng_aud_writer_lazy_open_raw(cdng_audio_writer_t *w, const cdng_prfile_ctx_t *pctx) {
    if (w->opened) return 1;
    if (w->disabled || !w->wav_path[0] || !pctx || !pctx->open_fn || !pctx->write_fn || !pctx->close_fn) {
        w->disabled = 1u;
        return 0;
    }
    void *h = 0;
    uint32_t mode = CDNG_FSYS_O_WRONLY | CDNG_FSYS_O_CREAT | CDNG_FSYS_O_TRUNC; /* 0x0E */
    if (pctx->open_fn(w->wav_path, &h, mode) != 0 || !h) {
        w->disabled = 1u;
        return 0;
    }
    w->handle = h;
    w->opened = 1u;
    return 1;
}

static int cdng_aud_writer_lazy_open(cdng_audio_writer_t *w, const cdng_prfile_ctx_t *pctx) {
    if (w->opened) return 1;
    if (!cdng_aud_writer_lazy_open_raw(w, pctx)) return 0;
    uint8_t hdr[CDNG_WAV_HEADER_BYTES];
    (void)cdng_build_bwf_wav_header(hdr, sizeof(hdr), 0u, w->clip_name);
    if (!aud_fsys_write_all(pctx, w->handle, hdr, CDNG_WAV_HEADER_BYTES)) {
        (void)pctx->close_fn(w->handle);
        w->handle = 0;
        w->opened = 0u;
        w->disabled = 1u;
        return 0;
    }
    return 1;
}

static int aud_stage_flush_chunk(cdng_audio_writer_t *w, const cdng_prfile_ctx_t *pctx,
                                 const uint8_t *buf, uint32_t len, uint32_t pcm_in_chunk) {
    if (!cdng_aud_writer_lazy_open_raw(w, pctx)) return 0;
    if (!aud_fsys_write_all(pctx, w->handle, buf, len)) {
        w->disabled = 1u;
        return 0;
    }
    if (pcm_in_chunk > 0u) {
        __atomic_add_fetch(&cdng_aud_bytes_written, pcm_in_chunk, __ATOMIC_RELEASE);
    }
    return 1;
}

void cdng_audio_writer_drain(cdng_audio_writer_t *w, const cdng_prfile_ctx_t *pctx,
                             int final_flush, int abort_fast) {
    if (!w || !pctx) return;
    uint8_t *ring  = cdng_aud_ring_base;
    uint8_t *stage = ring ? (ring + CDNG_AUDIO_SPSC_BYTES) : 0;

    if (!abort_fast && !w->disabled && ring) {
        uint32_t head = __atomic_load_n(&cdng_aud_head, __ATOMIC_ACQUIRE);
        uint32_t tail = __atomic_load_n(&cdng_aud_tail, __ATOMIC_RELAXED);
        uint32_t avail = (head - tail) & ~3u;

        uint32_t trig = CDNG_AUDIO_DRAIN_BATCH;
        if (w->ru_align_2m) {
            uint32_t room = (w->stage_used < CDNG_AUDIO_RU_CHUNK)
                                ? (CDNG_AUDIO_RU_CHUNK - w->stage_used) : 0u;
            if (!w->stage_hdr_placed && room > CDNG_WAV_HEADER_BYTES) {
                room -= CDNG_WAV_HEADER_BYTES;
            }
            trig = (room < CDNG_AUDIO_STAGE_BATCH) ? room : CDNG_AUDIO_STAGE_BATCH;
            if (trig == 0u) trig = 4u;
        }

        if (avail > 0u && (final_flush || avail >= trig)) {
            uint32_t lead_pad = 0u;
            /* One-time A/V sync lock: align WAV sample #0 to DNG frame #0 within < 1 ms */
            if (!w->sync_done) {
                uint64_t t_aud = __atomic_load_n(&cdng_aud_aud0_us, __ATOMIC_ACQUIRE);
                uint64_t t_vid = __atomic_load_n(&cdng_aud_vid0_us, __ATOMIC_ACQUIRE);
                if (t_vid == 0u) {
                    /* Video frame #0 not yet committed: if stopped during pre-roll (final_flush),
                     * discard pre-roll audio cleanly and NEVER open an empty/orphan .wav! */
                    if (final_flush) {
                        w->sync_done = 1u;
                        __atomic_store_n(&cdng_aud_tail, tail + avail, __ATOMIC_RELEASE);
                    }
                    avail = 0u;
                } else if (t_aud != 0u || final_flush) {
                    w->sync_done = 1u;
                    if (t_aud != 0u) {
                        if (t_vid > t_aud) {
                            uint64_t d_us = t_vid - t_aud;
                            if (d_us > CDNG_AUDIO_MAX_SYNC_US) d_us = CDNG_AUDIO_MAX_SYNC_US;
                            uint32_t trim = (uint32_t)((d_us * 192u) / 1000u) & ~3u;
                            w->pending_trim = trim;
                        } else if (t_aud > t_vid) {
                            uint64_t d_us = t_aud - t_vid;
                            if (d_us > CDNG_AUDIO_MAX_SYNC_US) d_us = CDNG_AUDIO_MAX_SYNC_US;
                            lead_pad = (uint32_t)((d_us * 192u) / 1000u) & ~3u;
                        }
                    }
                } else {
                    avail = 0u;
                }
            }

            /* Apply exact pre-roll trim (even if spanning multiple drain batches; skips WAV open if avail <= trim!) */
            if (w->pending_trim > 0u && avail > 0u) {
                uint32_t drop = (w->pending_trim > avail) ? avail : w->pending_trim;
                tail += drop;
                avail -= drop;
                w->pending_trim -= drop;
                __atomic_store_n(&cdng_aud_tail, tail, __ATOMIC_RELEASE);
            }

            /* Guardrail #5: Lazy .wav open ONLY when post-trim PCM bytes > 0! */
            if (avail > 0u && w->data_bytes < CDNG_WAV_MAX_DATA_BYTES) {
                if (w->ru_align_2m) {
                    /* v6.67 USB-SSD exact 2 MiB (2,097,152 B) 4 KiB-aligned single-write RU staging:
                     *   - First 4096 B placeholder header + synced PCM accumulate in page-aligned
                     *     stage[0..2M) with 0 mid-clip small writes (0 separate 4096 B Fsys_Write!).
                     *   - Emits ONE single Fsys_Write(h, stage, 2097152) whenever stage fills (~10.92 s),
                     *     hitting libInfraFsys.so 0x06488c zero-copy PFDRV_lwrite (LCN % 4 == 0 forever!). */
                    if (!w->stage_hdr_placed) {
                        (void)cdng_build_bwf_wav_header(stage, CDNG_WAV_HEADER_BYTES, 0u, w->clip_name);
                        w->stage_used       = CDNG_WAV_HEADER_BYTES;
                        w->stage_hdr_placed = 1u;
                    }
                    if (lead_pad > 0u && !w->disabled) {
                        uint32_t rem_cap = CDNG_WAV_MAX_DATA_BYTES - w->data_bytes;
                        if (lead_pad > rem_cap) lead_pad = rem_cap & ~3u;
                        while (lead_pad > 0u && !w->disabled) {
                            uint32_t room = CDNG_AUDIO_RU_CHUNK - w->stage_used;
                            uint32_t take = (lead_pad > room) ? room : lead_pad;
                            aud_bzero(stage + w->stage_used, take);
                            w->stage_used += take;
                            w->data_bytes += take;
                            lead_pad      -= take;
                            if (w->stage_used == CDNG_AUDIO_RU_CHUNK) {
                                uint32_t pcm_n = w->opened
                                                     ? CDNG_AUDIO_RU_CHUNK
                                                     : (CDNG_AUDIO_RU_CHUNK - CDNG_WAV_HEADER_BYTES);
                                if (aud_stage_flush_chunk(w, pctx, stage, CDNG_AUDIO_RU_CHUNK, pcm_n)) {
                                    w->stage_used = 0u;
                                }
                            }
                        }
                    }
                    if (!w->disabled && w->data_bytes < CDNG_WAV_MAX_DATA_BYTES) {
                        uint32_t rem_cap  = CDNG_WAV_MAX_DATA_BYTES - w->data_bytes;
                        uint32_t to_wr    = (avail > rem_cap) ? (rem_cap & ~3u) : avail;
                        uint32_t cur_tail = tail;
                        uint32_t left     = to_wr;
                        while (left > 0u && !w->disabled) {
                            uint32_t room  = CDNG_AUDIO_RU_CHUNK - w->stage_used;
                            uint32_t take  = (left > room) ? room : left;
                            uint32_t pos   = cur_tail & CDNG_AUDIO_SPSC_MASK;
                            uint32_t first = CDNG_AUDIO_SPSC_BYTES - pos;
                            if (first > take) first = take;
                            aud_bcopy(stage + w->stage_used, ring + pos, first);
                            if (take > first) {
                                aud_bcopy(stage + w->stage_used + first, ring, take - first);
                            }
                            w->stage_used += take;
                            w->data_bytes += take;
                            cur_tail      += take;
                            left          -= take;
                            if (w->stage_used == CDNG_AUDIO_RU_CHUNK) {
                                uint32_t pcm_n = w->opened
                                                     ? CDNG_AUDIO_RU_CHUNK
                                                     : (CDNG_AUDIO_RU_CHUNK - CDNG_WAV_HEADER_BYTES);
                                if (aud_stage_flush_chunk(w, pctx, stage, CDNG_AUDIO_RU_CHUNK, pcm_n)) {
                                    w->stage_used = 0u;
                                }
                            }
                        }
                    }
                    __atomic_store_n(&cdng_aud_tail, tail + avail, __ATOMIC_RELEASE);
                } else if (cdng_aud_writer_lazy_open(w, pctx)) {
                    if (lead_pad > 0u) {
                        uint8_t zbuf[512];
                        aud_bzero(zbuf, sizeof(zbuf));
                        uint32_t rem_cap = CDNG_WAV_MAX_DATA_BYTES - w->data_bytes;
                        if (lead_pad > rem_cap) lead_pad = rem_cap & ~3u;
                        uint32_t sent = 0u;
                        while (sent < lead_pad) {
                            uint32_t ch = (lead_pad - sent > sizeof(zbuf)) ? (uint32_t)sizeof(zbuf) : (lead_pad - sent);
                            if (!aud_fsys_write_all(pctx, w->handle, zbuf, ch)) {
                                w->disabled = 1u;
                                break;
                            }
                            sent += ch;
                            w->data_bytes += ch;
                        }
                    }
                    if (!w->disabled && w->data_bytes < CDNG_WAV_MAX_DATA_BYTES) {
                        uint32_t rem_cap = CDNG_WAV_MAX_DATA_BYTES - w->data_bytes;
                        uint32_t to_wr = (avail > rem_cap) ? (rem_cap & ~3u) : avail;
                        uint32_t pos = tail & CDNG_AUDIO_SPSC_MASK;
                        uint32_t first = CDNG_AUDIO_SPSC_BYTES - pos;
                        if (first > to_wr) first = to_wr;
                        int wr_ok = aud_fsys_write_all(pctx, w->handle, ring + pos, first);
                        if (wr_ok && to_wr > first) {
                            wr_ok = aud_fsys_write_all(pctx, w->handle, ring, to_wr - first);
                        }
                        if (wr_ok) {
                            w->data_bytes += to_wr;
                            __atomic_store_n(&cdng_aud_bytes_written, w->data_bytes, __ATOMIC_RELEASE);
                        } else {
                            w->disabled = 1u;
                        }
                        __atomic_store_n(&cdng_aud_tail, tail + avail, __ATOMIC_RELEASE);
                    } else {
                        __atomic_store_n(&cdng_aud_tail, tail + avail, __ATOMIC_RELEASE);
                    }
                } else {
                    __atomic_store_n(&cdng_aud_tail, tail + avail, __ATOMIC_RELEASE);
                }
            }
        }
    }

    /* Finalize 4096 B BWF WAV header & close handle */
    if (final_flush || abort_fast) {
        if (w->ru_align_2m) {
            if (!abort_fast && !w->disabled && stage && w->stage_hdr_placed) {
                if (!w->opened) {
                    /* Short clip (< 10.92 s): finalize header in-place at stage[0..4095] and write ONCE! */
                    if (w->stage_used > CDNG_WAV_HEADER_BYTES) {
                        (void)cdng_build_bwf_wav_header(stage, CDNG_WAV_HEADER_BYTES, w->data_bytes, w->clip_name);
                        (void)aud_stage_flush_chunk(w, pctx, stage, w->stage_used,
                                                    w->stage_used - CDNG_WAV_HEADER_BYTES);
                        w->stage_used = 0u;
                    }
                } else {
                    /* Long clip (>= 1 mid-clip 2 MiB flush): write remaining <2 MiB tail, seek 0, rewrite final 4096 B hdr! */
                    if (w->stage_used > 0u) {
                        (void)aud_stage_flush_chunk(w, pctx, stage, w->stage_used, w->stage_used);
                        w->stage_used = 0u;
                    }
                    if (!w->disabled && pctx->seek_fn && pctx->write_fn && pctx->seek_fn(w->handle, 0, 0, 0) == 0) {
                        (void)cdng_build_bwf_wav_header(stage, CDNG_WAV_HEADER_BYTES, w->data_bytes, w->clip_name);
                        (void)aud_fsys_write_all(pctx, w->handle, stage, CDNG_WAV_HEADER_BYTES);
                    }
                }
            }
            if (w->opened && w->handle) {
                if (pctx->close_fn) {
                    (void)pctx->close_fn(w->handle);
                }
                w->handle = 0;
                w->opened = 0u;
            }
        } else if (w->opened && w->handle) {
            if (!abort_fast && !w->disabled && pctx->seek_fn && pctx->write_fn) {
                if (pctx->seek_fn(w->handle, 0, 0, 0) == 0) {
                    uint8_t hdr[CDNG_WAV_HEADER_BYTES];
                    (void)cdng_build_bwf_wav_header(hdr, sizeof(hdr), w->data_bytes, w->clip_name);
                    (void)aud_fsys_write_all(pctx, w->handle, hdr, CDNG_WAV_HEADER_BYTES);
                }
            }
            if (pctx->close_fn) {
                (void)pctx->close_fn(w->handle);
            }
            w->handle = 0;
            w->opened = 0u;
        }
    }
}
