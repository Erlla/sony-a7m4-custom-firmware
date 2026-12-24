/*
 * Sony ILCE-7M4 Internal CinemaDNG 12-bit RAW Video Writer Daemon (v6.43).
 *
 * Compiles as:
 *   1. Static AArch64 Linux binary (zig cc -target aarch64-linux-musl -static -O3)
 *      for live camera deployment (/usr/sbin/cdng_daemon)
 *   2. Native host test binary (-DCDNG_HOST_TEST) for offline end-to-end validation
 *      against Unicorn-generated CP ring snapshots + synthetic Bayer DRAM dumps.
 *
 * Verified A7M4 hardware transport (see report.md for exact binary provenance):
 *   - CP shared ring @ 0x01566580 (576 B: 64 B header + 8 x 64 B cdng_frame_desc_t)
 *   - Kernel DesignWare PCIe eDMA: /dev/pcidma ioctl 0x40185001 (VMLINUX.BIN +0x2a3870)
 *     24-byte cdng_pcidma_req_t: full 64-bit src_addr (CP) & dst_addr (AP) + 32-bit size
 *   - AP contiguous DMA buffer: AP DMM unit 0x0192 (20.00 MiB in 0x400000000..0x500000000,
 *     nflasha2:/DMMCFG.BIN & libsencore.so) mapped via /dev/mem (O_RDWR|O_SYNC) or /dev/stream2
 *   - Storage I/O abstraction (cdng_io_ops_t):
 *       * POSIX VFS backend (default for VFS-mounted USB-SSD / /tmp_wbshd / offline tests)
 *       * PrFILE2 Fsys_* backend contract (for in-process appFw.so Slot1 CFe / Slot2 SD /
 *         proxied USB-SSD recording without conflicting with Sony's userspace FAT/exFAT owner)
 *
 * Lifecycle safety:
 *   - Double-snapshot + commit_lo==commit_hi torn-read check on CP ring
 *   - Monotonic sequence tracking & drop-frame counter
 *   - Clean flush & exit on SIGTERM/SIGINT, suspend command, or media-unmount / USB-SSD eject
 */
#ifndef _WIN32
#define _GNU_SOURCE
#endif

#include "cdng_proto.h"
#include "cdng_format.h"
#include "cdng_prfile_io.h"

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>

#ifdef _WIN32
#include <direct.h>
#include <io.h>
#include <windows.h>
#define mkdir_p_one(p) _mkdir(p)
static uint64_t now_us(void) {
    LARGE_INTEGER freq, ctr;
    QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&ctr);
    return (uint64_t)((ctr.QuadPart * 1000000ULL) / (uint64_t)freq.QuadPart);
}
static void sleep_ms(uint32_t ms) { Sleep(ms); }
#else
#include <dlfcn.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>
#define mkdir_p_one(p) mkdir((p), 0755)
static uint64_t now_us(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000ULL + (uint64_t)ts.tv_nsec / 1000ULL;
}
static void sleep_ms(uint32_t ms) {
    struct timespec ts;
    ts.tv_sec = ms / 1000u;
    ts.tv_nsec = (long)(ms % 1000u) * 1000000L;
    nanosleep(&ts, NULL);
}
#endif

static volatile sig_atomic_t g_stop = 0;

static void on_signal(int sig) {
    (void)sig;
    g_stop = 1;
}

static void log_info(const char *fmt, ...) {
    va_list ap;
    fprintf(stderr, "[cdng] ");
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fputc('\n', stderr);
}

/* ============================================================================
 * 1. Storage I/O Abstraction (POSIX VFS + PrFILE2 Fsys_* integration contract)
 * ============================================================================ */
typedef struct {
    int  (*mkdir_fn)(void *ctx, const char *path);
    int  (*write_file_fn)(void *ctx, const char *path,
                          const uint8_t *hdr, size_t hdr_len,
                          const uint8_t *payload, size_t payload_len);
    int  (*media_online_fn)(void *ctx);
    void *ctx;
} cdng_storage_ops_t;

typedef struct {
    int  use_odirect;
    int  do_fsync;
    char usb_state_path[256]; /* Optional /tmp_wbshd/usb_ssd_state.bin monitor */
} posix_storage_ctx_t;

static int posix_mkdir_recursive(void *ctx, const char *path) {
    (void)ctx;
    char tmp[512];
    size_t len = strlen(path);
    if (len == 0 || len >= sizeof(tmp)) return -EINVAL;
    memcpy(tmp, path, len + 1u);
    for (size_t i = 1u; i < len; i++) {
        if (tmp[i] == '/' || tmp[i] == '\\') {
            if (i == 2u && tmp[1] == ':') continue; /* Windows drive letter */
            char saved = tmp[i];
            tmp[i] = '\0';
            (void)mkdir_p_one(tmp);
            tmp[i] = saved;
        }
    }
    if (mkdir_p_one(tmp) != 0 && errno != EEXIST) {
        return -errno;
    }
    return 0;
}

static int posix_write_all_fd(int fd, const uint8_t *buf, size_t len) {
    size_t off = 0u;
    while (off < len) {
#ifdef _WIN32
        int n = _write(fd, buf + off, (unsigned int)(len - off));
#else
        ssize_t n = write(fd, buf + off, len - off);
#endif
        if (n < 0) {
            if (errno == EINTR) continue;
            return -errno;
        }
        if (n == 0) return -EIO;
        off += (size_t)n;
    }
    return 0;
}

static int posix_write_dng_file(void *ctx, const char *path,
                                const uint8_t *hdr, size_t hdr_len,
                                const uint8_t *payload, size_t payload_len) {
    posix_storage_ctx_t *p = (posix_storage_ctx_t *)ctx;
#ifdef _WIN32
    int fd = _open(path, _O_WRONLY | _O_CREAT | _O_TRUNC | _O_BINARY, _S_IREAD | _S_IWRITE);
#else
    int flags = O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC;
    /* Note: O_DIRECT requires both buffer & size 512-byte aligned; 1920x1080 packed12 =
     * 3,110,400 B (exact multiple of 512!) and header = 4096 B (exact multiple of 512!). */
#ifdef O_DIRECT
    if (p && p->use_odirect && (hdr_len % 512u == 0u) && (payload_len % 512u == 0u) &&
        (((uintptr_t)hdr & 511u) == 0u) && (((uintptr_t)payload & 511u) == 0u)) {
        flags |= O_DIRECT;
    }
#endif
    int fd = open(path, flags, 0644);
#endif
    if (fd < 0) return -errno;

    int rc = posix_write_all_fd(fd, hdr, hdr_len);
    if (rc == 0) {
        rc = posix_write_all_fd(fd, payload, payload_len);
    }
#ifndef _WIN32
    if (rc == 0 && p && p->do_fsync) {
        if (fdatasync(fd) != 0) rc = -errno;
    }
    close(fd);
#else
    (void)p;
    _close(fd);
#endif
    return rc;
}

static int posix_media_online(void *ctx) {
    posix_storage_ctx_t *p = (posix_storage_ctx_t *)ctx;
    if (p && p->usb_state_path[0]) {
        FILE *f = fopen(p->usb_state_path, "rb");
        if (f) {
            uint8_t buf[32];
            size_t n = fread(buf, 1u, sizeof(buf), f);
            fclose(f);
            /* usb_ssd_state_t (usb_ssd_proto.h): magic=0x54535355 @ +0x00, ver=1 @ +0x04, media_online @ +0x14 */
            if (n >= 24u) {
                uint32_t magic = (uint32_t)buf[0] | ((uint32_t)buf[1] << 8) |
                                 ((uint32_t)buf[2] << 16) | ((uint32_t)buf[3] << 24);
                uint32_t ver   = (uint32_t)buf[4] | ((uint32_t)buf[5] << 8) |
                                 ((uint32_t)buf[6] << 16) | ((uint32_t)buf[7] << 24);
                if (magic == 0x54535355u && ver == 1u && buf[0x14] == 0u) {
                    return 0; /* USB-SSD ejected or unmounted -> stop cleanly */
                }
            }
        }
    }
    return 1;
}

/* ============================================================================
 * 2. CP->AP Hardware DMA Transport (/dev/pcidma + AP DMM + /dev/mem)
 *    with seamless Mock Backend for offline end-to-end validation
 * ============================================================================ */
typedef struct {
    int  (*read_ring_fn)(void *ctx, cdng_cp_ring_t *out);
    int  (*read_frame_fn)(void *ctx, uint64_t cp_phys, uint32_t bytes, uint16_t **out_ptr);
    void (*close_fn)(void *ctx);
    void *ctx;
} cdng_transport_t;

/* --- 2A. Offline Mock Transport (reads real CP ring file + Bayer DRAM binary) --- */
typedef struct {
    uint8_t  *ring_buf;
    size_t    ring_len;
    uint16_t *dram_buf;
    size_t    dram_bytes;
    uint64_t  dram_base_phys;
    uint32_t  poll_idx;
    uint32_t  synth_stride_frames; /* if >1, cycles or advances synthetic frames */
} mock_transport_ctx_t;

static int mock_read_ring(void *vctx, cdng_cp_ring_t *out) {
    mock_transport_ctx_t *m = (mock_transport_ctx_t *)vctx;
    if (!m || !m->ring_buf || m->ring_len < sizeof(cdng_cp_ring_t)) return -ENOENT;
    memcpy(out, m->ring_buf, sizeof(cdng_cp_ring_t));
    return 0;
}

static int mock_read_frame(void *vctx, uint64_t cp_phys, uint32_t bytes, uint16_t **out_ptr) {
    mock_transport_ctx_t *m = (mock_transport_ctx_t *)vctx;
    if (!m || !m->dram_buf || bytes == 0u) return -EINVAL;
    uint64_t rel = 0u;
    if (m->dram_base_phys != 0u && cp_phys >= m->dram_base_phys) {
        rel = cp_phys - m->dram_base_phys;
    }
    if (rel + bytes > m->dram_bytes) {
        /* Wrap into available mock DRAM buffer for multi-frame ring tests */
        if (bytes > m->dram_bytes) return -ERANGE;
        rel = 0u;
    }
    *out_ptr = (uint16_t *)((uint8_t *)m->dram_buf + rel);
    return 0;
}

static void mock_close(void *vctx) {
    mock_transport_ctx_t *m = (mock_transport_ctx_t *)vctx;
    if (!m) return;
    free(m->ring_buf);
    free(m->dram_buf);
    free(m);
}

#ifndef _WIN32
/* --- 2B. Live A7M4 Hardware Transport (/dev/pcidma + AP DMM 0x0192 + /dev/mem) --- */
typedef uint64_t (*sencore_dmm_alloc_fn)(uint32_t size, uint32_t *handle_out);
typedef void     (*sencore_dmm_free_fn)(uint32_t handle);

typedef struct {
    int      pcidma_fd;
    void    *sencore_dl;
    sencore_dmm_free_fn dmm_free;
    uint32_t dmm_handle;
    uint64_t ap_phys;       /* AP contiguous physical address in 0x400000000..0x500000000 */
    void    *mmap_base;
    size_t   mmap_len;
    volatile uint8_t *dma_va;
    uint32_t dma_cap;       /* usable bytes (up to 20 MiB from unit 0x0192) */
    uint8_t  dma_ch;        /* 0..4 (default 0, verified in VMLINUX +0x2a38d4) */
    uint8_t  dma_mode;      /* 0..7 (default 5, verified in libsencore @ 0x13ef4) */
    uint32_t chunk_bytes;   /* 0 = single-shot, else chunked (e.g. 0x100000 = 1 MiB) */
} hw_transport_ctx_t;

static int hw_pcidma_cp2ap(hw_transport_ctx_t *h, uint64_t cp_phys, uint64_t ap_phys, uint32_t len) {
    uint32_t off = 0u;
    uint32_t step = (h->chunk_bytes > 0u) ? h->chunk_bytes : len;
    while (off < len) {
        uint32_t chunk = len - off;
        if (chunk > step) chunk = step;
        cdng_pcidma_req_t req;
        req.ch       = h->dma_ch;
        req.mode     = h->dma_mode;
        req.dir      = CDNG_PCIDMA_DIR_CP2AP;
        req.pad      = 0u;
        req.size     = chunk;
        req.src_addr = cp_phys + off;
        req.dst_addr = ap_phys + off;
        if (ioctl(h->pcidma_fd, CDNG_PCIDMA_IOCTL_XFER, &req) != 0) {
            return -errno;
        }
        off += chunk;
    }
    return 0;
}

static int hw_read_ring(void *vctx, cdng_cp_ring_t *out) {
    hw_transport_ctx_t *h = (hw_transport_ctx_t *)vctx;
    cdng_cp_ring_t snap_a, snap_b;
    /* Double-snapshot CP ring at 0x01566580 via /dev/pcidma (576 B) */
    for (int attempt = 0; attempt < 3; attempt++) {
        int rc = hw_pcidma_cp2ap(h, (uint64_t)CDNG_CP_RING_VA, h->ap_phys, sizeof(cdng_cp_ring_t));
        if (rc != 0) return rc;
        memcpy(&snap_a, (const void *)h->dma_va, sizeof(cdng_cp_ring_t));

        rc = hw_pcidma_cp2ap(h, (uint64_t)CDNG_CP_RING_VA, h->ap_phys, sizeof(cdng_cp_ring_t));
        if (rc != 0) return rc;
        memcpy(&snap_b, (const void *)h->dma_va, sizeof(cdng_cp_ring_t));

        if (snap_b.hdr.magic != CDNG_RING_MAGIC || snap_b.hdr.version != CDNG_RING_VERSION) {
            return -EAGAIN;
        }
        if (snap_a.hdr.head_seq == snap_b.hdr.head_seq) {
            memcpy(out, &snap_b, sizeof(cdng_cp_ring_t));
            return 0;
        }
    }
    /* Head advanced during all retries; return latest snapshot (per-slot commit_lo==commit_hi guards tearing) */
    memcpy(out, &snap_b, sizeof(cdng_cp_ring_t));
    return 0;
}

static int hw_read_frame(void *vctx, uint64_t cp_phys, uint32_t bytes, uint16_t **out_ptr) {
    hw_transport_ctx_t *h = (hw_transport_ctx_t *)vctx;
    if (bytes > h->dma_cap) return -EMSGSIZE;
    int rc = hw_pcidma_cp2ap(h, cp_phys, h->ap_phys, bytes);
    if (rc != 0) return rc;
    __sync_synchronize();
    *out_ptr = (uint16_t *)(void *)h->dma_va;
    return 0;
}

static void hw_close(void *vctx) {
    hw_transport_ctx_t *h = (hw_transport_ctx_t *)vctx;
    if (!h) return;
    if (h->mmap_base && h->mmap_base != MAP_FAILED) {
        munmap(h->mmap_base, h->mmap_len);
    }
    if (h->dmm_free && h->dmm_handle) {
        h->dmm_free(h->dmm_handle);
    }
    if (h->pcidma_fd >= 0) close(h->pcidma_fd);
    if (h->sencore_dl) dlclose(h->sencore_dl);
    free(h);
}

static int hw_transport_init(cdng_transport_t *t, uint64_t ap_phys_override,
                             uint32_t buf_bytes, uint8_t dma_ch, uint32_t chunk_bytes) {
    hw_transport_ctx_t *h = (hw_transport_ctx_t *)calloc(1u, sizeof(*h));
    if (!h) return -ENOMEM;
    h->pcidma_fd   = -1;
    h->dma_ch      = dma_ch;
    h->dma_mode    = 5u; /* verified in libsencore.so @ 0x13ef4 */
    h->chunk_bytes = chunk_bytes;
    h->dma_cap     = buf_bytes ? buf_bytes : (8u * 1024u * 1024u);

    h->pcidma_fd = open(CDNG_PCIDMA_DEV_PATH, O_RDWR | O_CLOEXEC);
    if (h->pcidma_fd < 0) {
        int err = -errno;
        log_info("open(%s) failed: errno=%d", CDNG_PCIDMA_DEV_PATH, -err);
        hw_close(h);
        return err;
    }

    if (ap_phys_override != 0u) {
        /* Static musl mode: caller / appFw.so passed an allocated AP DMM unit 0x0192 phys addr */
        h->ap_phys = ap_phys_override;
    } else {
        /* Dynamic / in-process mode: allocate AP DMM unit 0x0192 (20.00 MiB) via libsencore.so */
        h->sencore_dl = dlopen("libsencore.so", RTLD_LAZY);
        if (!h->sencore_dl) {
            log_info("dlopen(libsencore.so) unavailable in static musl build; pass --ap-phys <0x4xxxxxxxx> or run via dynamic/appFw.so bridge");
            hw_close(h);
            return -ENOSYS;
        }
        sencore_dmm_alloc_fn alloc_fn = (sencore_dmm_alloc_fn)dlsym(h->sencore_dl, "_Z9dmm_allocjPj");
        h->dmm_free = (sencore_dmm_free_fn)dlsym(h->sencore_dl, "_Z8dmm_freej");
        if (!alloc_fn || !h->dmm_free) {
            hw_close(h);
            return -ENOSYS;
        }
        /* libsencore _Z9dmm_allocjPj writes req_size as u16 at +0x14; unit 0x0192 always yields 20 MiB */
        h->ap_phys = alloc_fn(0x1000u, &h->dmm_handle);
    }

    if (h->ap_phys < CDNG_AP_DMM_PHYS_MIN ||
        h->ap_phys + h->dma_cap > CDNG_AP_DMM_PHYS_END ||
        (h->ap_phys & 63u) != 0u) {
        log_info("AP DMM phys out of expected range [0x400000000..0x500000000): 0x%llx",
                 (unsigned long long)h->ap_phys);
        hw_close(h);
        return -ENOMEM;
    }

    int mem_fd = open("/dev/mem", O_RDWR | O_SYNC | O_CLOEXEC);
    if (mem_fd < 0) {
        int err = -errno;
        log_info("open(/dev/mem) failed: errno=%d", -err);
        hw_close(h);
        return err;
    }
    uint64_t pg_base = h->ap_phys & ~(uint64_t)4095u;
    size_t pg_off = (size_t)(h->ap_phys - pg_base);
    h->mmap_len = (pg_off + h->dma_cap + 4095u) & ~(size_t)4095u;
    h->mmap_base = mmap(NULL, h->mmap_len, PROT_READ | PROT_WRITE, MAP_SHARED, mem_fd, (off_t)pg_base);
    close(mem_fd);
    if (h->mmap_base == MAP_FAILED) {
        int err = -errno;
        log_info("mmap(/dev/mem, 0x%llx, %zu) failed: errno=%d",
                 (unsigned long long)pg_base, h->mmap_len, -err);
        hw_close(h);
        return err;
    }
    h->dma_va = (volatile uint8_t *)h->mmap_base + pg_off;

    t->read_ring_fn  = hw_read_ring;
    t->read_frame_fn = hw_read_frame;
    t->close_fn      = hw_close;
    t->ctx           = h;
    return 0;
}
#endif

/* ============================================================================
 * 3. Core Recording Engine (Ring Consumer -> Center Crop -> 12-bit Pack -> DNG)
 * ============================================================================ */
typedef struct {
    const char *out_root;
    const char *clip_name;
    const char *mock_ring_path;
    const char *mock_dram_path;
    const char *state_path;
    const char *usb_state_path;
    uint64_t    mock_dram_base;
    uint64_t    ap_phys_override;
    uint32_t    ap_cap_bytes;
    uint32_t    out_w;
    uint32_t    out_h;
    uint32_t    fps_num;
    uint32_t    fps_den;
    uint32_t    max_frames;
    uint32_t    bench_iters;
    uint32_t    chunk_bytes;
    uint8_t     bit_shift;
    uint8_t     dma_ch;
    int         use_odirect;
    int         do_fsync;
    int         use_b2r;
} cdng_cli_opts_t;

static void *alloc_aligned_512(size_t size) {
    size_t padded = (size + 511u) & ~(size_t)511u;
#ifdef _WIN32
    return _aligned_malloc(padded, 512u);
#else
    void *p = NULL;
    if (posix_memalign(&p, 512u, padded) != 0) return NULL;
    return p;
#endif
}

static void free_aligned_512(void *p) {
#ifdef _WIN32
    _aligned_free(p);
#else
    free(p);
#endif
}

static uint8_t *load_entire_file(const char *path, size_t *out_len) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return NULL; }
    long sz = ftell(f);
    if (sz <= 0) { fclose(f); return NULL; }
    rewind(f);
    uint8_t *buf = (uint8_t *)malloc((size_t)sz);
    if (!buf) { fclose(f); return NULL; }
    size_t got = fread(buf, 1u, (size_t)sz, f);
    fclose(f);
    if (got != (size_t)sz) { free(buf); return NULL; }
    *out_len = (size_t)sz;
    return buf;
}

static void publish_ap_state(const cdng_cli_opts_t *opt,
                             uint32_t *state_seq,
                             uint8_t rec_state,
                             uint32_t written,
                             uint32_t dropped,
                             uint32_t dma_errs,
                             uint32_t io_errs,
                             uint32_t last_seq,
                             uint32_t avg_dma_us,
                             uint32_t avg_pack_us,
                             uint32_t avg_write_us,
                             int32_t last_errno) {
    if (!opt->state_path || !opt->state_path[0]) return;
    cdng_ap_state_t st;
    memset(&st, 0, sizeof(st));
    st.magic          = CDNG_AP_STATE_MAGIC;
    st.version        = CDNG_AP_STATE_VERSION;
    st.state_seq      = ++(*state_seq);
#ifndef _WIN32
    st.daemon_pid     = (uint32_t)getpid();
#else
    st.daemon_pid     = (uint32_t)GetCurrentProcessId();
#endif
    st.enabled        = 1u;
    st.rec_state      = rec_state;
    st.bit_shift      = opt->bit_shift;
    st.out_width      = (uint16_t)opt->out_w;
    st.out_height     = (uint16_t)opt->out_h;
    st.fps_num        = opt->fps_num;
    st.fps_den        = opt->fps_den;
    st.frames_written = written;
    st.frames_dropped = dropped;
    st.dma_errors     = dma_errs;
    st.io_errors      = io_errs;
    st.last_cp_seq    = last_seq;
    st.avg_dma_us     = avg_dma_us;
    st.avg_pack_us    = avg_pack_us;
    st.avg_write_us   = avg_write_us;
    st.last_errno     = last_errno;
    snprintf(st.clip_dir, sizeof(st.clip_dir), "SONY_RAW/%s", opt->clip_name);

    char tmp_path[540];
    snprintf(tmp_path, sizeof(tmp_path), "%s.tmp", opt->state_path);
    FILE *f = fopen(tmp_path, "wb");
    if (!f) return;
    size_t nw = fwrite(&st, 1u, sizeof(st), f);
    fclose(f);
    if (nw == sizeof(st)) {
#ifdef _WIN32
        (void)remove(opt->state_path);
#endif
        (void)rename(tmp_path, opt->state_path);
    }
}

static int run_recorder(const cdng_cli_opts_t *opt, cdng_transport_t *tr, cdng_storage_ops_t *io) {
    char clip_dir[512];
    snprintf(clip_dir, sizeof(clip_dir), "%s/SONY_RAW/%s", opt->out_root, opt->clip_name);
    int rc = io->mkdir_fn(io->ctx, clip_dir);
    if (rc != 0) {
        log_info("mkdir(%s) failed: %d", clip_dir, rc);
        return rc;
    }

    size_t packed_bytes = cdng_packed12_bytes(opt->out_w, opt->out_h);
    uint8_t *hdr_buf = (uint8_t *)alloc_aligned_512(CDNG_HEADER_BYTES);
    uint8_t *pack_buf = (uint8_t *)alloc_aligned_512(packed_bytes);
    if (!hdr_buf || !pack_buf) {
        free_aligned_512(hdr_buf);
        free_aligned_512(pack_buf);
        return -ENOMEM;
    }

    uint32_t state_seq = 0u;
    int32_t  last_err = 0;
    uint32_t last_seq = 0u;
    uint32_t written  = 0u;
    uint32_t dropped  = 0u;
    uint32_t dma_errs = 0u;
    uint32_t io_errs  = 0u;
    uint64_t sum_dma_us = 0u, sum_pack_us = 0u, sum_write_us = 0u;
    uint64_t t_start = now_us();

    publish_ap_state(opt, &state_seq, CDNG_REC_ACTIVE, 0, 0, 0, 0, 0, 0, 0, 0, 0);

    int is_mock = (opt->mock_ring_path != NULL);
    cdng_cp_ring_t ring;

    while (!g_stop && (opt->max_frames == 0u || written < opt->max_frames)) {
        if (!io->media_online_fn(io->ctx)) {
            log_info("media went offline -> flushing & stopping cleanly");
            break;
        }

        rc = tr->read_ring_fn(tr->ctx, &ring);
        if (rc != 0) {
            if (rc == -EAGAIN) { sleep_ms(2u); continue; }
            dma_errs++;
            if (dma_errs > 32u) break;
            sleep_ms(5u);
            continue;
        }
        if (ring.hdr.magic != CDNG_RING_MAGIC || ring.hdr.head_seq == 0u) {
            if (is_mock) break;
            sleep_ms(2u);
            continue;
        }

        /* Collect valid committed descriptors newer than last_seq (up to 8 slots) */
        cdng_frame_desc_t ready[CDNG_CP_RING_CAP];
        uint32_t n_ready = 0u;
        for (uint32_t i = 0u; i < CDNG_CP_RING_CAP; i++) {
            const cdng_frame_desc_t *d = &ring.slots[i];
            if (d->commit_lo != 0u && d->commit_lo == d->commit_hi &&
                d->commit_lo == d->seq && d->seq > last_seq) {
                ready[n_ready++] = *d;
            }
        }
        if (n_ready == 0u) {
            if (is_mock) {
                /* In mock mode with max_frames > ring capacity, replay latest valid slot */
                const cdng_frame_desc_t *latest = NULL;
                for (uint32_t i = 0u; i < CDNG_CP_RING_CAP; i++) {
                    const cdng_frame_desc_t *d = &ring.slots[i];
                    if (d->commit_lo != 0u && d->commit_lo == d->commit_hi) {
                        if (!latest || d->seq > latest->seq) latest = d;
                    }
                }
                if (!latest || opt->max_frames == 0u) break;
                ready[0] = *latest;
                ready[0].seq = last_seq + 1u;
                n_ready = 1u;
            } else {
                sleep_ms(1u);
                continue;
            }
        }

        /* Sort ascending by seq */
        for (uint32_t i = 1u; i < n_ready; i++) {
            cdng_frame_desc_t key = ready[i];
            uint32_t j = i;
            while (j > 0u && ready[j - 1u].seq > key.seq) {
                ready[j] = ready[j - 1u];
                j--;
            }
            ready[j] = key;
        }

        for (uint32_t i = 0u; i < n_ready && !g_stop; i++) {
            if (opt->max_frames > 0u && written >= opt->max_frames) break;
            const cdng_frame_desc_t *d = &ready[i];
            if (last_seq != 0u && d->seq > last_seq + 1u) {
                dropped += (d->seq - last_seq - 1u);
            }
            last_seq = d->seq;

            if (d->enc_type != CDNG_ENC_TYPE_RAW15 && d->enc_type != CDNG_ENC_TYPE_RAW16) {
                log_info("skipping seq=%u enc_type=%u (requires uncompressed ENC_TYPE=15 or 16)",
                         d->seq, d->enc_type);
                dropped++;
                continue;
            }
            if (d->canvas_w < opt->out_w || d->canvas_h < opt->out_h) {
                log_info("skipping seq=%u geometry %ux%u smaller than output %ux%u",
                         d->seq, d->canvas_w, d->canvas_h, opt->out_w, opt->out_h);
                dropped++;
                continue;
            }

            /* Respect padded line_bytes when >= canvas_w*2 and even; verify buf_size bounds */
            uint32_t src_stride_px = d->canvas_w;
            if (d->line_bytes >= (uint32_t)d->canvas_w * 2u && (d->line_bytes & 1u) == 0u) {
                src_stride_px = d->line_bytes >> 1;
            }
            uint64_t raw_bytes64 = (uint64_t)src_stride_px * (uint64_t)d->canvas_h * 2u;
            if (raw_bytes64 == 0u || raw_bytes64 > (uint64_t)d->buf_size ||
                raw_bytes64 > 0x10000000ULL) {
                log_info("skipping seq=%u undersized CP DMM buf_size=%u < needed=%llu (stride_px=%u, h=%u)",
                         d->seq, d->buf_size, (unsigned long long)raw_bytes64, src_stride_px, d->canvas_h);
                dropped++;
                continue;
            }
            uint32_t raw_bytes = (uint32_t)raw_bytes64;
            uint64_t cp_phys = ((uint64_t)d->phys_hi << 32) | (uint64_t)d->phys_lo;
            uint16_t *raw_ptr = NULL;

            uint64_t t0 = now_us();
            rc = tr->read_frame_fn(tr->ctx, cp_phys, raw_bytes, &raw_ptr);
            uint64_t t1 = now_us();
            if (rc != 0 || !raw_ptr) {
                dma_errs++;
                dropped++;
                continue;
            }
            sum_dma_us += (t1 - t0);

            /* Even-aligned active or center crop preserves RGGB Bayer phase strictly! */
            uint32_t crop_x = ((d->canvas_w - opt->out_w) >> 1) & ~1u;
            uint32_t crop_y = ((d->canvas_h - opt->out_h) >> 1) & ~1u;
            if ((opt->use_b2r || d->enc_type == CDNG_ENC_TYPE_RAW16) &&
                d->active_w == opt->out_w && d->active_h == opt->out_h &&
                (d->active_x & 1u) == 0u && (d->active_y & 1u) == 0u &&
                (uint32_t)d->active_x + opt->out_w <= (uint32_t)d->canvas_w &&
                (uint32_t)d->active_y + opt->out_h <= (uint32_t)d->canvas_h) {
                crop_x = d->active_x;
                crop_y = d->active_y;
            }

            cdng_frame_params_t fp;
            cdng_params_init_a7m4_12bit(&fp, opt->out_w, opt->out_h,
                                        opt->fps_num, opt->fps_den,
                                        written, opt->clip_name);
            if (cdng_build_dng_header(hdr_buf, CDNG_HEADER_BYTES, &fp) != 0) {
                io_errs++;
                dropped++;
                continue;
            }

            size_t n_packed;
            if (opt->use_b2r || d->enc_type == CDNG_ENC_TYPE_RAW16) {
                static uint64_t b2r_scratch[2048];
                n_packed = cdng_pack_b2r_u16_crop_to_12bit(
                    pack_buf, (const uint64_t *)(const void *)raw_ptr,
                    src_stride_px, crop_x, crop_y,
                    opt->out_w, opt->out_h, opt->bit_shift, b2r_scratch);
            } else {
                n_packed = cdng_pack_u16_crop_to_12bit(
                    pack_buf, raw_ptr, src_stride_px, crop_x, crop_y,
                    opt->out_w, opt->out_h, opt->bit_shift);
            }
            uint64_t t2 = now_us();
            if (n_packed != packed_bytes) {
                io_errs++;
                dropped++;
                continue;
            }
            sum_pack_us += (t2 - t1);

            char fpath[576];
            snprintf(fpath, sizeof(fpath), "%s/frame_%06u.dng", clip_dir, written + 1u);
            rc = io->write_file_fn(io->ctx, fpath, hdr_buf, CDNG_HEADER_BYTES, pack_buf, packed_bytes);
            uint64_t t3 = now_us();
            if (rc != 0) {
                log_info("write(%s) failed: %d", fpath, rc);
                last_err = rc;
                io_errs++;
                dropped++;
                continue;
            }
            sum_write_us += (t3 - t2);
            written++;
        }
        if (is_mock && written == 0u && dropped > 0u) {
            break; /* Avoid infinite mock replay when all mock slots were rejected */
        }
    }

    publish_ap_state(opt, &state_seq,
                     (io_errs || dma_errs) ? CDNG_REC_ERROR : CDNG_REC_IDLE,
                     written, dropped, dma_errs, io_errs, last_seq,
                     written ? (uint32_t)(sum_dma_us / written) : 0u,
                     written ? (uint32_t)(sum_pack_us / written) : 0u,
                     written ? (uint32_t)(sum_write_us / written) : 0u,
                     last_err);

    uint64_t elapsed_us = now_us() - t_start;
    double elapsed_s = elapsed_us ? ((double)elapsed_us / 1e6) : 1e-6;
    double total_mb = (double)written * (double)(CDNG_HEADER_BYTES + packed_bytes) / (1024.0 * 1024.0);
    /* JSON-safe ASCII clip name (avoid raw Windows backslashes/ACP bytes in JSON output) */
    printf("{\"status\":\"OK\",\"clip\":\"%s\",\"frames_written\":%u,\"frames_dropped\":%u,"
           "\"dma_errors\":%u,\"io_errors\":%u,\"width\":%u,\"height\":%u,\"bit_depth\":12,"
           "\"bytes_per_frame\":%zu,\"avg_dma_us\":%u,\"avg_pack_us\":%u,\"avg_write_us\":%u,"
           "\"elapsed_ms\":%.2f,\"fps\":%.2f,\"throughput_mbs\":%.2f}\n",
           opt->clip_name, written, dropped, dma_errs, io_errs, opt->out_w, opt->out_h,
           (size_t)(CDNG_HEADER_BYTES + packed_bytes),
           written ? (uint32_t)(sum_dma_us / written) : 0u,
           written ? (uint32_t)(sum_pack_us / written) : 0u,
           written ? (uint32_t)(sum_write_us / written) : 0u,
           (double)elapsed_us / 1000.0,
           (double)written / elapsed_s,
           total_mb / elapsed_s);

    free_aligned_512(hdr_buf);
    free_aligned_512(pack_buf);
    return (io_errs == 0u && dma_errs == 0u) ? 0 : 1;
}

/* Mock PrFILE2 Fsys_* unit test exercising exact libInfraFsys.so 64-bit void* handle ABI */
typedef struct {
    uint8_t  buf[8192];
    size_t   len;
    uint32_t open_mode;
    int      flushed;
    int      closed;
    int      mkdir_called;
} mock_prfile_dev_t;

static mock_prfile_dev_t g_mock_pf;

static int32_t mock_fsys_get_drive(const char *path) {
    return (path && path[0]) ? (int32_t)(unsigned char)path[0] : -1;
}
static int32_t mock_fsys_mkdir(const char *path) {
    if (!path) return (int32_t)0x80000030u;
    g_mock_pf.mkdir_called++;
    return 0;
}
static int32_t mock_fsys_open(const char *path, void **out_handle, uint32_t mode) {
    if (!path || !out_handle) return (int32_t)0x80000030u;
    *out_handle = NULL;
    /* Mirror libInfraFsys.so 0x308d4: tst w22, #0x180 -> reject 0x80000033! */
    if (mode & 0x180u) return (int32_t)0x80000033u;
    if (mode != (CDNG_FSYS_O_WRONLY | CDNG_FSYS_O_CREAT | CDNG_FSYS_O_TRUNC)) {
        return (int32_t)0x80000033u;
    }
    g_mock_pf.open_mode = mode;
    g_mock_pf.len = 0u;
    g_mock_pf.flushed = 0;
    g_mock_pf.closed = 0;
    *out_handle = (void *)&g_mock_pf;
    return 0;
}
static int32_t mock_fsys_write(void *handle, const void *buf, uint32_t len) {
    if (handle != (void *)&g_mock_pf || !buf) return (int32_t)0x80000030u;
    /* Exercise partial writes (max 1024 B per call) to validate chunk loop! */
    uint32_t n = (len > 1024u) ? 1024u : len;
    if (g_mock_pf.len + n > sizeof(g_mock_pf.buf)) return (int32_t)0x80000050u;
    memcpy(g_mock_pf.buf + g_mock_pf.len, buf, n);
    g_mock_pf.len += n;
    return (int32_t)n;
}
static int32_t mock_fsys_flush(void *handle) {
    if (handle != (void *)&g_mock_pf) return (int32_t)0x80000030u;
    g_mock_pf.flushed++;
    return 0;
}
static int32_t mock_fsys_close(void *handle) {
    if (handle != (void *)&g_mock_pf) return (int32_t)0x80000030u;
    g_mock_pf.closed++;
    return 0;
}

static int run_prfile_selftest(void) {
    memset(&g_mock_pf, 0, sizeof(g_mock_pf));
    volatile uint32_t mounted = 1u;
    cdng_prfile_ctx_t ctx = {
        .get_drive          = mock_fsys_get_drive,
        .mkdir_fn           = mock_fsys_mkdir,
        .open_fn            = mock_fsys_open,
        .write_fn           = mock_fsys_write,
        .flush_fn           = mock_fsys_flush,
        .close_fn           = mock_fsys_close,
        .media_mounted_flag = &mounted,
        .active_slot        = 0,
    };
    if (ctx.get_drive("A:/SONY_RAW/CDNG_0001") != 'A') return 1;
    if (cdng_prfile_media_online(&ctx) != 1) return 2;
    if (cdng_prfile_mkdir(&ctx, "A:/SONY_RAW/CDNG_0001") != 0 || g_mock_pf.mkdir_called != 1) return 3;

    uint8_t hdr[CDNG_HEADER_BYTES];
    uint8_t payload[2048];
    for (size_t i = 0; i < sizeof(hdr); i++) hdr[i] = (uint8_t)(i ^ 0xA5u);
    for (size_t i = 0; i < sizeof(payload); i++) payload[i] = (uint8_t)((i * 7u) & 0xFFu);

    int rc = cdng_prfile_write_dng(&ctx, "A:/SONY_RAW/CDNG_0001/frame_000001.dng",
                                   hdr, sizeof(hdr), payload, sizeof(payload));
    if (rc != 0) return 4;
    if (g_mock_pf.open_mode != 0x0Eu || g_mock_pf.flushed != 1 || g_mock_pf.closed != 1) return 5;
    if (g_mock_pf.len != sizeof(hdr) + sizeof(payload)) return 6;
    if (memcmp(g_mock_pf.buf, hdr, sizeof(hdr)) != 0) return 7;
    if (memcmp(g_mock_pf.buf + sizeof(hdr), payload, sizeof(payload)) != 0) return 8;

    mounted = 0u;
    if (cdng_prfile_media_online(&ctx) != 0) return 9;

    printf("{\"prfile_selftest\":\"PASS\",\"open_mode\":\"0x%02x\",\"bytes_written\":%zu,"
           "\"flushed\":%d,\"closed\":%d}\n",
           g_mock_pf.open_mode, g_mock_pf.len, g_mock_pf.flushed, g_mock_pf.closed);
    return 0;
}

static int run_pack_benchmark(const cdng_cli_opts_t *opt) {
    uint32_t src_w = 2334u, src_h = 1314u;
    size_t src_bytes = (size_t)src_w * src_h * 2u;
    size_t dst_bytes = cdng_packed12_bytes(opt->out_w, opt->out_h);
    uint16_t *src = (uint16_t *)alloc_aligned_512(src_bytes);
    uint8_t  *dst = (uint8_t *)alloc_aligned_512(dst_bytes);
    if (!src || !dst) return -ENOMEM;

    for (size_t i = 0u; i < (size_t)src_w * src_h; i++) {
        src[i] = (uint16_t)((128u + (i * 37u)) & 0x0FFFu);
    }
    uint32_t crop_x = ((src_w - opt->out_w) >> 1) & ~1u;
    uint32_t crop_y = ((src_h - opt->out_h) >> 1) & ~1u;

    uint32_t iters = opt->bench_iters ? opt->bench_iters : 100u;
    uint64_t t0 = now_us();
    size_t acc = 0u;
    for (uint32_t i = 0u; i < iters; i++) {
        acc += cdng_pack_u16_crop_to_12bit(dst, src, src_w, crop_x, crop_y,
                                           opt->out_w, opt->out_h, opt->bit_shift);
    }
    uint64_t dt_us = now_us() - t0;
    double dt_s = dt_us ? ((double)dt_us / 1e6) : 1e-6;
    double fps = (double)iters / dt_s;
    double mbs = ((double)acc / (1024.0 * 1024.0)) / dt_s;
    printf("{\"bench\":\"pack_u16_to_12bit\",\"iters\":%u,\"src\":\"%ux%u\",\"out\":\"%ux%u\","
           "\"shift\":%u,\"avg_pack_us\":%.1f,\"pack_fps\":%.1f,\"pack_mbs\":%.1f}\n",
           iters, src_w, src_h, opt->out_w, opt->out_h, opt->bit_shift,
           (double)dt_us / (double)iters, fps, mbs);

    free_aligned_512(src);
    free_aligned_512(dst);
    return 0;
}

int main(int argc, char **argv) {
    signal(SIGINT, on_signal);
    signal(SIGTERM, on_signal);

    cdng_cli_opts_t opt;
    memset(&opt, 0, sizeof(opt));
    opt.out_root   = "/tmp_wbshd/cdng_out";
    opt.clip_name  = "CDNG_0001";
    opt.out_w      = 1920u;
    opt.out_h      = 1080u;
    opt.fps_num    = 24000u;
    opt.fps_den    = 1001u;
    opt.bit_shift  = 0u;
    opt.dma_ch     = 0u;
    opt.use_odirect = 0;

    int do_bench = 0;
    int do_prfile_test = 0;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--out-dir") == 0 && i + 1 < argc) opt.out_root = argv[++i];
        else if (strcmp(argv[i], "--clip") == 0 && i + 1 < argc) opt.clip_name = argv[++i];
        else if (strcmp(argv[i], "--mock-ring") == 0 && i + 1 < argc) opt.mock_ring_path = argv[++i];
        else if (strcmp(argv[i], "--mock-dram") == 0 && i + 1 < argc) opt.mock_dram_path = argv[++i];
        else if (strcmp(argv[i], "--mock-base") == 0 && i + 1 < argc) opt.mock_dram_base = strtoull(argv[++i], NULL, 0);
        else if (strcmp(argv[i], "--ap-phys") == 0 && i + 1 < argc) opt.ap_phys_override = strtoull(argv[++i], NULL, 0);
        else if (strcmp(argv[i], "--ap-cap") == 0 && i + 1 < argc) opt.ap_cap_bytes = (uint32_t)strtoul(argv[++i], NULL, 0);
        else if (strcmp(argv[i], "--state-file") == 0 && i + 1 < argc) opt.state_path = argv[++i];
        else if (strcmp(argv[i], "--usb-state") == 0 && i + 1 < argc) opt.usb_state_path = argv[++i];
        else if (strcmp(argv[i], "--width") == 0 && i + 1 < argc) opt.out_w = (uint32_t)strtoul(argv[++i], NULL, 0);
        else if (strcmp(argv[i], "--height") == 0 && i + 1 < argc) opt.out_h = (uint32_t)strtoul(argv[++i], NULL, 0);
        else if (strcmp(argv[i], "--frames") == 0 && i + 1 < argc) opt.max_frames = (uint32_t)strtoul(argv[++i], NULL, 0);
        else if (strcmp(argv[i], "--shift") == 0 && i + 1 < argc) opt.bit_shift = (uint8_t)strtoul(argv[++i], NULL, 0);
        else if (strcmp(argv[i], "--fps-num") == 0 && i + 1 < argc) opt.fps_num = (uint32_t)strtoul(argv[++i], NULL, 0);
        else if (strcmp(argv[i], "--fps-den") == 0 && i + 1 < argc) opt.fps_den = (uint32_t)strtoul(argv[++i], NULL, 0);
        else if (strcmp(argv[i], "--dma-ch") == 0 && i + 1 < argc) opt.dma_ch = (uint8_t)strtoul(argv[++i], NULL, 0);
        else if (strcmp(argv[i], "--chunk") == 0 && i + 1 < argc) opt.chunk_bytes = (uint32_t)strtoul(argv[++i], NULL, 0);
        else if (strcmp(argv[i], "--odirect") == 0) opt.use_odirect = 1;
        else if (strcmp(argv[i], "--fsync") == 0) opt.do_fsync = 1;
        else if (strcmp(argv[i], "--b2r") == 0) opt.use_b2r = 1;
        else if (strcmp(argv[i], "--bench") == 0) do_bench = 1;
        else if (strcmp(argv[i], "--bench-iters") == 0 && i + 1 < argc) opt.bench_iters = (uint32_t)strtoul(argv[++i], NULL, 0);
        else if (strcmp(argv[i], "--test-prfile") == 0) do_prfile_test = 1;
    }

    if (do_prfile_test) {
        return run_prfile_selftest();
    }
    if (do_bench) {
        return run_pack_benchmark(&opt);
    }

    cdng_transport_t tr;
    memset(&tr, 0, sizeof(tr));
    if (opt.mock_ring_path && opt.mock_dram_path) {
        mock_transport_ctx_t *m = (mock_transport_ctx_t *)calloc(1u, sizeof(*m));
        if (!m) return 2;
        m->ring_buf = load_entire_file(opt.mock_ring_path, &m->ring_len);
        m->dram_buf = (uint16_t *)load_entire_file(opt.mock_dram_path, &m->dram_bytes);
        m->dram_base_phys = opt.mock_dram_base;
        if (!m->ring_buf || !m->dram_buf) {
            log_info("failed to load mock files: ring=%s dram=%s", opt.mock_ring_path, opt.mock_dram_path);
            mock_close(m);
            return 2;
        }
        tr.read_ring_fn  = mock_read_ring;
        tr.read_frame_fn = mock_read_frame;
        tr.close_fn      = mock_close;
        tr.ctx           = m;
    } else {
#ifdef _WIN32
        log_info("live /dev/pcidma mode requires A7M4 Linux; pass --mock-ring & --mock-dram or --bench on Windows");
        return 2;
#else
        int rc = hw_transport_init(&tr, opt.ap_phys_override, opt.ap_cap_bytes,
                                   opt.dma_ch, opt.chunk_bytes);
        if (rc != 0) return 3;
#endif
    }

    posix_storage_ctx_t pctx;
    memset(&pctx, 0, sizeof(pctx));
    pctx.use_odirect = opt.use_odirect;
    pctx.do_fsync    = opt.do_fsync;
    if (opt.usb_state_path) {
        strncpy(pctx.usb_state_path, opt.usb_state_path, sizeof(pctx.usb_state_path) - 1u);
    }

    cdng_storage_ops_t io = {
        .mkdir_fn        = posix_mkdir_recursive,
        .write_file_fn   = posix_write_dng_file,
        .media_online_fn = posix_media_online,
        .ctx             = &pctx,
    };

    int rc = run_recorder(&opt, &tr, &io);
    if (tr.close_fn) tr.close_fn(tr.ctx);
    return rc;
}
