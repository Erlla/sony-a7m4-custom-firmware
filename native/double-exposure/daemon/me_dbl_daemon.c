/*
 * me_dbl_daemon.c — Standalone AP Linux Daemon & Host CLI for A7M4 Double Exposure
 *
 * AP Linux Daemon Mode (default on Linux/AArch64):
 *   - Unix domain socket `/tmp_wbshd/me_dbl.sock` (overridable via `--sock <path>`)
 *   - `poll()` + `accept()` => 0 Hz idle CPU
 *   - `nice(+10)` + `sched_setaffinity` pinned to CPUs 0..2 (never touches RT CPU 3!)
 *   - Clean `SIGTERM`/`SIGINT`/`SIGPIPE` handling & stale socket unlink on startup
 *
 * CLI Mode (works on BOTH Linux & Windows host binary for deterministic testing):
 *   me_dbl_daemon ping
 *   me_dbl_daemon ghost <in.jpg> <out.bin> [alpha] [flags]
 *   me_dbl_daemon blend <in1.jpg> <in2.jpg> <out.jpg> <mode:1..4> [quality] [flags]
 */
#if !defined(_WIN32)
#define _GNU_SOURCE
#endif

#include "../me_dbl_proto.h"
#include "me_dbl_ghost_render.h"
#include "me_dbl_jpeg.h"
#include "me_dbl_raw_thumb.h"

#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#if defined(_WIN32)
#include <stdio.h>
#endif

#if !defined(_WIN32)
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <sched.h>
#include <signal.h>
#include <sys/file.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>
#else
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif

static uint32_t g_ghost_gen = 0u;
static int g_no_log = 0;

#define ME_DBL_STAGE_OUT_TMP     ME_DBL_STAGE_OUT ".tmp"
#define ME_DBL_GHOST_BIN_TMP     ME_DBL_GHOST_BIN ".tmp"
#define ME_DBL_RAW_THUMB_OUT_TMP ME_DBL_RAW_THUMB_OUT ".tmp"
#define ME_DBL_LOCK_PATH         "/tmp_wbshd/me_dbl_daemon.lock"

static uint64_t monotonic_ms(void) {
#if !defined(_WIN32)
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)ts.tv_nsec / 1000000ULL;
#else
    return (uint64_t)GetTickCount64();
#endif
}

#if !defined(_WIN32)
static int write_full_fd(int fd, const void *buf, size_t n);
#endif

typedef struct {
    char *p;
    size_t len;
    size_t cap;
} me_buf_t;

static void mb_putc(me_buf_t *b, char c) {
    if (b->len + 1u < b->cap) {
        b->p[b->len++] = c;
    }
}

static void mb_puts(me_buf_t *b, const char *s) {
    if (!s) return;
    while (*s) {
        mb_putc(b, *s++);
    }
}

static void mb_put_u64(me_buf_t *b, uint64_t v) {
    char tmp[24];
    size_t n = 0u;
    do {
        tmp[n++] = (char)('0' + (v % 10ULL));
        v /= 10ULL;
    } while (v != 0ULL);
    while (n > 0u) {
        mb_putc(b, tmp[--n]);
    }
}

static void mb_put_i64(me_buf_t *b, int64_t v) {
    uint64_t mag;
    if (v < 0) {
        mb_putc(b, '-');
        mag = 0ULL - (uint64_t)v;
    } else {
        mag = (uint64_t)v;
    }
    mb_put_u64(b, mag);
}

static void write_stream_all(int is_err, const char *buf, size_t len) {
    if (!buf || len == 0u) return;
#if !defined(_WIN32)
    (void)write_full_fd(is_err ? STDERR_FILENO : STDOUT_FILENO, buf, len);
#else
    FILE *fp = is_err ? stderr : stdout;
    (void)fwrite(buf, 1u, len, fp);
    (void)fflush(fp);
#endif
}

static uint32_t parse_u32(const char *s) {
    if (!s) return 0u;
    while (*s == ' ' || *s == '\t' || *s == '\n' || *s == '\r' || *s == '\f' || *s == '\v') {
        s++;
    }
    int neg = 0;
    if (*s == '+') {
        s++;
    } else if (*s == '-') {
        neg = 1;
        s++;
    }
    uint32_t base = 10u;
    if (s[0] == '0') {
        if (s[1] == 'x' || s[1] == 'X') {
            base = 16u;
            s += 2;
        } else {
            base = 8u;
        }
    }
    uint64_t val = 0ULL;
    int overflow = 0;
    for (; *s != '\0'; s++) {
        unsigned c = (unsigned char)*s;
        uint32_t d;
        if (c >= '0' && c <= '9') d = c - '0';
        else if (c >= 'a' && c <= 'f') d = 10u + (c - 'a');
        else if (c >= 'A' && c <= 'F') d = 10u + (c - 'A');
        else break;
        if (d >= base) break;
        if (!overflow) {
            if (val > (0xFFFFFFFFULL - (uint64_t)d) / (uint64_t)base) {
                overflow = 1;
                val = 0xFFFFFFFFULL;
            } else {
                val = val * (uint64_t)base + (uint64_t)d;
            }
        }
    }
    if (overflow) return 0xFFFFFFFFu;
    return neg ? (uint32_t)(0u - (uint32_t)val) : (uint32_t)val;
}

#ifdef ME_DBL_NO_LOG
#define log_msg(...) ((void)0)
#elif !defined(_WIN32)
#define ME_DBL_LOG_MAX_BYTES (128u * 1024u)

static void mb_vfmt(me_buf_t *b, const char *fmt, va_list ap) {
    for (const char *p = fmt; *p != '\0'; p++) {
        if (*p != '%') {
            mb_putc(b, *p);
            continue;
        }
        p++;
        if (*p == '\0') break;
        int lmod = 0;
        if (*p == 'l') {
            p++;
            lmod = 1;
            if (*p == 'l') {
                p++;
                lmod = 2;
            }
        }
        switch (*p) {
            case '%':
                mb_putc(b, '%');
                break;
            case 's':
                mb_puts(b, va_arg(ap, const char *));
                break;
            case 'd':
                if (lmod == 2) mb_put_i64(b, (int64_t)va_arg(ap, long long));
                else if (lmod == 1) mb_put_i64(b, (int64_t)va_arg(ap, long));
                else mb_put_i64(b, (int64_t)va_arg(ap, int));
                break;
            case 'u':
                if (lmod == 2) mb_put_u64(b, (uint64_t)va_arg(ap, unsigned long long));
                else if (lmod == 1) mb_put_u64(b, (uint64_t)va_arg(ap, unsigned long));
                else mb_put_u64(b, (uint64_t)va_arg(ap, unsigned int));
                break;
            default:
                mb_putc(b, '%');
                mb_putc(b, *p);
                break;
        }
    }
}

static void log_cap_stderr_if_regular(void) {
    int fd = STDERR_FILENO;
    struct stat sb;
    if (fstat(fd, &sb) == 0 && S_ISREG(sb.st_mode) &&
        sb.st_size >= (off_t)ME_DBL_LOG_MAX_BYTES) {
        if (ftruncate(fd, 0) == 0) {
            (void)lseek(fd, 0, SEEK_SET);
        }
    }
}

__attribute__((format(printf, 1, 2)))
static void log_msg(const char *fmt, ...) {
    if (g_no_log) return;
    log_cap_stderr_if_regular();
    char buf[512];
    me_buf_t b = { buf, 0u, sizeof(buf) };
    mb_puts(&b, "[me_dbl ");
    mb_put_u64(&b, (uint64_t)(monotonic_ms() / 1000ULL));
    mb_puts(&b, "] ");
    va_list ap;
    va_start(ap, fmt);
    mb_vfmt(&b, fmt, ap);
    va_end(ap);
    mb_putc(&b, '\n');
    write_stream_all(1, b.p, b.len);
}
#else
#define log_msg(...) ((void)0)
#endif

/* Safe NUL-terminated path check */
static int path_is_safe(const char p[ME_DBL_PATH_MAX]) {
    for (size_t i = 0; i < ME_DBL_PATH_MAX; ++i) {
        if (p[i] == '\0') return i > 0u;
    }
    return 0;
}

/* =========================================================================
 * Core Wire RPC Request Dispatcher (shared by Unix socket server & CLI)
 * ========================================================================= */
static void handle_rpc_req(const me_dbl_req_t *req, me_dbl_resp_t *resp) {
    memset(resp, 0, sizeof(*resp));
    resp->magic = ME_DBL_RPC_MAGIC;
    resp->version = ME_DBL_RPC_VERSION;
    resp->opcode = req->opcode;
    resp->seq = req->seq;

    if (req->magic != ME_DBL_RPC_MAGIC || req->version != ME_DBL_RPC_VERSION) {
        resp->status = ME_DBL_ERR_BAD_MAGIC;
        return;
    }

    uint64_t t0 = monotonic_ms();

    switch (req->opcode) {
        case ME_DBL_OP_PING:
            resp->status = ME_DBL_OK;
            break;

        case ME_DBL_OP_RENDER_GHOST: {
            if (!path_is_safe(req->path1) || !path_is_safe(req->out_path)) {
                resp->status = ME_DBL_ERR_BAD_REQ;
                break;
            }
            me_dbl_ghost_result_t gres;
            uint32_t gen = ++g_ghost_gen;
            int rc = me_dbl_render_ghost_file(req->path1, req->out_path,
                                              req->alpha, req->flags, gen, &gres);
            resp->status = rc;
            if (rc == ME_DBL_OK) {
                resp->out_bytes = gres.out_bytes;
                resp->out_width = ME_DBL_GHOST_W;
                resp->out_height = ME_DBL_GHOST_H;
                resp->tier_used = gres.tier_used;
                resp->exif_orient = gres.exif_orient;
                resp->peak_mem_kb = gres.peak_mem_kb;
            }
            break;
        }

        case ME_DBL_OP_BLEND_2SHOT: {
            if (!path_is_safe(req->path1) || !path_is_safe(req->path2) ||
                !path_is_safe(req->out_path)) {
                resp->status = ME_DBL_ERR_BAD_REQ;
                break;
            }
            me_dbl_blend_result_t bres;
            int rc = me_dbl_blend_2shot_files(req->path1, req->path2, req->out_path,
                                              req->mode, req->quality, req->flags, &bres);
            resp->status = rc;
            if (rc == ME_DBL_OK) {
                resp->out_bytes = bres.out_bytes;
                resp->out_width = bres.width;
                resp->out_height = bres.height;
                resp->exif_orient = bres.exif_orient;
                resp->flags = bres.resp_flags;
                resp->peak_mem_kb = bres.peak_mem_kb;
            }
            break;
        }

        case ME_DBL_OP_RAW_THUMB: {
            if (!path_is_safe(req->path1) || !path_is_safe(req->out_path)) {
                resp->status = ME_DBL_ERR_BAD_REQ;
                break;
            }
            me_dbl_raw_thumb_result_t rtres;
            int rc = me_dbl_render_raw_thumb_file(req->path1, req->out_path,
                                                  req->quality, req->flags, &rtres);
            resp->status = rc;
            if (rc == ME_DBL_OK) {
                resp->out_bytes = rtres.out_bytes;
                resp->out_width = rtres.width;
                resp->out_height = rtres.height;
                resp->exif_orient = 1u;
                resp->flags = rtres.resp_flags;
                resp->peak_mem_kb = rtres.peak_mem_kb;
            }
            break;
        }

        default:
            resp->status = ME_DBL_ERR_BAD_OP;
            break;
    }

    uint64_t dt = monotonic_ms() - t0;
    resp->elapsed_ms = (uint32_t)(dt <= 0xFFFFFFFFULL ? dt : 0xFFFFFFFFULL);
}

#if !defined(_WIN32)
/* =========================================================================
 * AP Linux Unix Socket Server (0 Hz idle CPU, CPUs 0..2, nice +10)
 * ========================================================================= */
static volatile sig_atomic_t g_stop_flag = 0;
static volatile sig_atomic_t g_active_tmp_valid = 0;
static char g_active_tmp_path[ME_DBL_PATH_MAX + 8u];

static void on_stop_signal(int sig) {
    (void)sig;
    g_stop_flag = 1;
    /* unlink() is POSIX async-signal-safe: ensure no stale 15-25 MiB .tmp survives SIGTERM/SIGINT */
    (void)unlink(ME_DBL_STAGE_OUT_TMP);
    if (g_active_tmp_valid) {
        (void)unlink(g_active_tmp_path);
    }
}

static void set_active_tmp_path(const char *out_path) {
    g_active_tmp_valid = 0;
    __atomic_signal_fence(__ATOMIC_SEQ_CST);
    if (!out_path || out_path[0] == '\0') return;
    size_t len = strlen(out_path);
    if (len == 0u || len >= ME_DBL_PATH_MAX) return;
    memcpy(g_active_tmp_path, out_path, len);
    memcpy(g_active_tmp_path + len, ".tmp", 5u);
    __atomic_signal_fence(__ATOMIC_SEQ_CST);
    g_active_tmp_valid = 1;
}

static void clear_active_tmp_path(void) {
    g_active_tmp_valid = 0;
    __atomic_signal_fence(__ATOMIC_SEQ_CST);
}

/* Check whether the RPC client socket is still connected & daemon is not stopping.
 * Used before final rename(me_out.jpg.tmp -> me_out.jpg) so an AP RPC timeout never
 * leaves a 15-25 MiB orphan me_out.jpg on /tmp_wbshd tmpfs. */
static int unix_client_is_alive(void *ctx) {
    if (g_stop_flag) return 0;
    int fd = *(const int *)ctx;
    if (fd < 0) return 0;
    struct pollfd pfd;
    pfd.fd = fd;
    pfd.events = POLLIN | POLLHUP | POLLERR
#ifdef POLLRDHUP
                 | POLLRDHUP
#endif
                 ;
    pfd.revents = 0;
    int pr;
    do {
        pr = poll(&pfd, 1, 0);
    } while (pr < 0 && errno == EINTR);
    if (pr < 0) return 0;
    if (pr > 0) {
        short bad = POLLERR | POLLHUP | POLLNVAL
#ifdef POLLRDHUP
                    | POLLRDHUP
#endif
                    ;
        if ((pfd.revents & bad) != 0) {
            return 0;
        }
        if ((pfd.revents & POLLIN) != 0) {
            char b;
            ssize_t r;
            do {
                r = recv(fd, &b, 1, MSG_PEEK | MSG_DONTWAIT);
            } while (r < 0 && errno == EINTR);
            if (r == 0) return 0;
            if (r < 0 && errno != EAGAIN && errno != EWOULDBLOCK) return 0;
        }
    }
    return 1;
}

static void configure_ap_process_policy(void) {
    /* Lower priority so UI & shutter paths always preempt synthesis */
    (void)nice(10);

    /* Pin to CPUs 0..2; NEVER touch RT-shielded CPU 3 */
    cpu_set_t set;
    CPU_ZERO(&set);
    CPU_SET(0, &set);
    CPU_SET(1, &set);
    CPU_SET(2, &set);
    (void)sched_setaffinity(0, sizeof(set), &set);

    signal(SIGPIPE, SIG_IGN);
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = on_stop_signal;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGINT, &sa, NULL);
}

static int read_full_fd(int fd, void *buf, size_t n) {
    uint8_t *p = (uint8_t *)buf;
    size_t done = 0;
    while (done < n) {
        ssize_t r = read(fd, p + done, n - done);
        if (r < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        if (r == 0) return -1;
        done += (size_t)r;
    }
    return 0;
}

static int write_full_fd(int fd, const void *buf, size_t n) {
    const uint8_t *p = (const uint8_t *)buf;
    size_t done = 0;
    while (done < n) {
        ssize_t w = write(fd, p + done, n - done);
        if (w < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        if (w == 0) return -1;
        done += (size_t)w;
    }
    return 0;
}

static int acquire_daemon_lock(const char *sock_path) {
    char lock_buf[ME_DBL_PATH_MAX + 16u];
    const char *lock_path = ME_DBL_LOCK_PATH;
    if (sock_path && strcmp(sock_path, ME_DBL_SOCK_PATH) != 0) {
        size_t slen = strlen(sock_path);
        if (slen > 0u && slen + 5u < sizeof(lock_buf)) {
            memcpy(lock_buf, sock_path, slen);
            memcpy(lock_buf + slen, ".lock", 6u);
            lock_path = lock_buf;
        }
    }
    int fd = open(lock_path, O_RDWR | O_CREAT | O_CLOEXEC, 0600);
    if (fd < 0) return -errno;
    if (flock(fd, LOCK_EX | LOCK_NB) < 0) {
        int err = -errno;
        close(fd);
        return err;
    }
    return fd;
}

static int run_unix_daemon(const char *sock_path) {
    configure_ap_process_policy();

    int lock_fd = acquire_daemon_lock(sock_path);
    if (lock_fd < 0) {
        log_msg("another me_dbl_daemon instance is already running (lock rc=%d)", lock_fd);
        return 1;
    }

    int srv = socket(AF_UNIX, SOCK_STREAM, 0);
    if (srv < 0) {
        log_msg("socket() failed (errno=%d)", errno);
        close(lock_fd);
        return 1;
    }

    struct sockaddr_un addr;
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    if (strlen(sock_path) >= sizeof(addr.sun_path)) {
        log_msg("socket path too long");
        close(srv);
        close(lock_fd);
        return 1;
    }
    strcpy(addr.sun_path, sock_path);

    /* Remove stale socket file and any leftover .tmp staging files on startup */
    (void)unlink(sock_path);
    (void)unlink(ME_DBL_STAGE_OUT_TMP);
    (void)unlink(ME_DBL_GHOST_BIN_TMP);
    (void)unlink(ME_DBL_RAW_THUMB_OUT_TMP);

    if (bind(srv, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
        log_msg("bind(%s) failed (errno=%d)", sock_path, errno);
        close(srv);
        close(lock_fd);
        return 1;
    }
    (void)chmod(sock_path, 0666);

    if (listen(srv, 8) != 0) {
        log_msg("listen(%s) failed (errno=%d)", sock_path, errno);
        close(srv);
        (void)unlink(sock_path);
        close(lock_fd);
        return 1;
    }
    log_msg("listening on %s", sock_path);

    sigset_t stop_mask, orig_mask;
    sigemptyset(&stop_mask);
    sigaddset(&stop_mask, SIGTERM);
    sigaddset(&stop_mask, SIGINT);

    uint32_t err_streak = 0u;
    int fatal_err = 0;

    while (!g_stop_flag) {
        struct pollfd pfd;
        pfd.fd = srv;
        pfd.events = POLLIN;
        pfd.revents = 0;

        /* Block SIGTERM/SIGINT across g_stop_flag check -> ppoll() so signals can never
         * be lost before sleeping while preserving true 0 Hz idle CPU. */
        (void)sigprocmask(SIG_BLOCK, &stop_mask, &orig_mask);
        if (g_stop_flag) {
            (void)sigprocmask(SIG_SETMASK, &orig_mask, NULL);
            break;
        }
        int pr = ppoll(&pfd, 1, NULL, &orig_mask);
        int saved_errno = errno;
        (void)sigprocmask(SIG_SETMASK, &orig_mask, NULL);

        if (pr < 0) {
            if (saved_errno == EINTR) continue;
            log_msg("ppoll() failed (errno=%d)", saved_errno);
            fatal_err = 1;
            break;
        }
        if ((pfd.revents & (POLLERR | POLLHUP | POLLNVAL)) != 0) {
            log_msg("listen socket error revents=%u", (unsigned)pfd.revents);
            fatal_err = 1;
            break;
        }
        if ((pfd.revents & POLLIN) == 0) continue;

        int cli = accept(srv, NULL, NULL);
        if (cli < 0) {
            int ae = errno;
            if (ae == EINTR || ae == EAGAIN || ae == EWOULDBLOCK || ae == ECONNABORTED) {
                continue;
            }
            err_streak++;
            log_msg("accept() failed (errno=%d, streak=%u)", ae, err_streak);
            if (ae == EBADF || ae == EINVAL || ae == ENOTSOCK || err_streak >= 8u) {
                fatal_err = 1;
                break;
            }
            struct timespec backoff = { 0, 100000000L }; /* 100 ms backoff */
            (void)nanosleep(&backoff, NULL);
            continue;
        }
        err_streak = 0u;

        /* Bound client I/O stalls so broken peers cannot hang the daemon */
        struct timeval tv;
        tv.tv_sec = 5;
        tv.tv_usec = 0;
        (void)setsockopt(cli, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
        (void)setsockopt(cli, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));

        me_dbl_req_t req;
        me_dbl_resp_t resp;
        if (read_full_fd(cli, &req, sizeof(req)) == 0) {
            int track_tmp = ((req.opcode == ME_DBL_OP_BLEND_2SHOT ||
                              req.opcode == ME_DBL_OP_RENDER_GHOST ||
                              req.opcode == ME_DBL_OP_RAW_THUMB) &&
                             path_is_safe(req.out_path));
            if (track_tmp) {
                set_active_tmp_path(req.out_path);
            }
            if (req.opcode == ME_DBL_OP_BLEND_2SHOT ||
                req.opcode == ME_DBL_OP_RENDER_GHOST ||
                req.opcode == ME_DBL_OP_RAW_THUMB) {
                me_dbl_jpeg_set_commit_hook(unix_client_is_alive, &cli);
            }
            handle_rpc_req(&req, &resp);
            me_dbl_jpeg_set_commit_hook(NULL, NULL);
            if (track_tmp && resp.status != ME_DBL_OK) {
                (void)unlink(g_active_tmp_path);
            }
            clear_active_tmp_path();
            log_msg("rpc op=%u seq=%u status=%d ms=%u bytes=%u",
                    (unsigned)resp.opcode, resp.seq, resp.status, resp.elapsed_ms, resp.out_bytes);
            int wrc = write_full_fd(cli, &resp, sizeof(resp));
            if (wrc != 0 &&
                (req.opcode == ME_DBL_OP_BLEND_2SHOT ||
                 req.opcode == ME_DBL_OP_RENDER_GHOST ||
                 req.opcode == ME_DBL_OP_RAW_THUMB) &&
                resp.status == ME_DBL_OK && path_is_safe(req.out_path)) {
                /* Client disconnected between rename() and response write: remove orphan output */
                (void)unlink(req.out_path);
            }
        }
        close(cli);

        /* Restore process affinity to CPUs 0..2 after CPU-2 blend work */
        cpu_set_t set;
        CPU_ZERO(&set);
        CPU_SET(0, &set);
        CPU_SET(1, &set);
        CPU_SET(2, &set);
        (void)sched_setaffinity(0, sizeof(set), &set);
    }

    log_msg("exiting cleanly on signal");
    (void)unlink(ME_DBL_STAGE_OUT_TMP);
    (void)unlink(ME_DBL_GHOST_BIN_TMP);
    (void)unlink(ME_DBL_RAW_THUMB_OUT_TMP);
    close(srv);
    (void)unlink(sock_path);
    close(lock_fd);
    return fatal_err ? 1 : 0;
}
#endif

/* =========================================================================
 * CLI Runner (shared between host test binary and on-camera diagnostics)
 * ========================================================================= */
static void print_resp_json(const me_dbl_resp_t *r) {
    char buf[512];
    me_buf_t b = { buf, 0u, sizeof(buf) };
    mb_puts(&b, "{\"status\":");       mb_put_i64(&b, (int64_t)r->status);
    mb_puts(&b, ",\"opcode\":");        mb_put_u64(&b, (uint64_t)r->opcode);
    mb_puts(&b, ",\"elapsed_ms\":");    mb_put_u64(&b, (uint64_t)r->elapsed_ms);
    mb_puts(&b, ",\"out_bytes\":");     mb_put_u64(&b, (uint64_t)r->out_bytes);
    mb_puts(&b, ",\"out_width\":");     mb_put_u64(&b, (uint64_t)r->out_width);
    mb_puts(&b, ",\"out_height\":");    mb_put_u64(&b, (uint64_t)r->out_height);
    mb_puts(&b, ",\"tier_used\":");     mb_put_u64(&b, (uint64_t)r->tier_used);
    mb_puts(&b, ",\"exif_orient\":");   mb_put_u64(&b, (uint64_t)r->exif_orient);
    mb_puts(&b, ",\"flags\":");         mb_put_u64(&b, (uint64_t)r->flags);
    mb_puts(&b, ",\"peak_mem_kb\":");   mb_put_u64(&b, (uint64_t)r->peak_mem_kb);
    mb_puts(&b, "}\n");
    write_stream_all(0, b.p, b.len);
}

static void copy_path(char dst[ME_DBL_PATH_MAX], const char *src) {
    memset(dst, 0, ME_DBL_PATH_MAX);
    if (!src) return;
    size_t n = strlen(src);
    if (n >= ME_DBL_PATH_MAX) n = ME_DBL_PATH_MAX - 1u;
    memcpy(dst, src, n);
}

static void print_usage(const char *prog) {
#ifdef ME_DBL_NO_LOG
    (void)prog;
#else
    if (g_no_log) return;
    if (!prog) prog = "me_dbl_daemon";
    char buf[1536];
    me_buf_t b = { buf, 0u, sizeof(buf) };
    mb_puts(&b, "Usage:\n  ");
    mb_puts(&b, prog);
    mb_puts(&b, " [--no-log] [daemon [--no-log] [--sock PATH]]\n  ");
    mb_puts(&b, prog);
    mb_puts(&b, " [--no-log] ping\n  ");
    mb_puts(&b, prog);
    mb_puts(&b, " [--no-log] ghost <in.jpg> <out.bin> [alpha] [flags]\n  ");
    mb_puts(&b, prog);
    mb_puts(&b, " [--no-log] blend <in1.jpg> <in2.jpg> <out.jpg> <mode:1..4> [quality] [flags]\n  ");
    mb_puts(&b, prog);
    mb_puts(&b, " [--no-log] rawthumb <in.bin> <out.jpg> [quality] [flags]\n");
    write_stream_all(1, b.p, b.len);
#endif
}

int main(int argc, char **argv) {
#if !defined(_WIN32)
    const char *sock_path = ME_DBL_SOCK_PATH;
#endif
    int argi = 1;
    while (argi < argc && argv[argi][0] == '-') {
        if (strcmp(argv[argi], "--no-log") == 0) {
            g_no_log = 1;
            argi++;
        } else if (strcmp(argv[argi], "--sock") == 0 && argi + 1 < argc) {
#if !defined(_WIN32)
            sock_path = argv[argi + 1];
#endif
            argi += 2;
        } else {
            print_usage(argv[0]);
            return 2;
        }
    }

#if !defined(_WIN32)
    if (argi >= argc) {
        return run_unix_daemon(sock_path);
    }
    if (strcmp(argv[argi], "daemon") == 0) {
        argi++;
        while (argi < argc) {
            if (strcmp(argv[argi], "--no-log") == 0) {
                g_no_log = 1;
                argi++;
            } else if (strcmp(argv[argi], "--sock") == 0 && argi + 1 < argc) {
                sock_path = argv[argi + 1];
                argi += 2;
            } else {
                print_usage(argv[0]);
                return 2;
            }
        }
        return run_unix_daemon(sock_path);
    }
#else
    if (argi >= argc) {
        print_usage(argv[0]);
        return 2;
    }
#endif

    const char *cmd = argv[argi];
    int rem = argc - argi;
    char **cargv = argv + argi;

    me_dbl_req_t req;
    me_dbl_resp_t resp;
    memset(&req, 0, sizeof(req));
    req.magic = ME_DBL_RPC_MAGIC;
    req.version = ME_DBL_RPC_VERSION;
    req.seq = 1u;

    if (strcmp(cmd, "ping") == 0) {
        req.opcode = ME_DBL_OP_PING;
        handle_rpc_req(&req, &resp);
        print_resp_json(&resp);
        return resp.status == ME_DBL_OK ? 0 : 1;
    }

    if (strcmp(cmd, "ghost") == 0 && rem >= 3) {
        req.opcode = ME_DBL_OP_RENDER_GHOST;
        copy_path(req.path1, cargv[1]);
        copy_path(req.out_path, cargv[2]);
        req.alpha = (rem >= 4) ? (uint8_t)parse_u32(cargv[3]) : ME_DBL_GHOST_ALPHA_DEFAULT;
        req.flags = (rem >= 5) ? parse_u32(cargv[4]) : 0u;
        handle_rpc_req(&req, &resp);
        print_resp_json(&resp);
        return resp.status == ME_DBL_OK ? 0 : 1;
    }

    if (strcmp(cmd, "blend") == 0 && rem >= 5) {
        req.opcode = ME_DBL_OP_BLEND_2SHOT;
        copy_path(req.path1, cargv[1]);
        copy_path(req.path2, cargv[2]);
        copy_path(req.out_path, cargv[3]);
        req.mode = (uint8_t)parse_u32(cargv[4]);
        req.quality = (rem >= 6) ? (uint8_t)parse_u32(cargv[5]) : ME_DBL_DEFAULT_QUALITY;
        req.flags = (rem >= 7) ? parse_u32(cargv[6]) : 0u;
        handle_rpc_req(&req, &resp);
        print_resp_json(&resp);
        return resp.status == ME_DBL_OK ? 0 : 1;
    }

    if (strcmp(cmd, "rawthumb") == 0 && rem >= 3) {
        req.opcode = ME_DBL_OP_RAW_THUMB;
        copy_path(req.path1, cargv[1]);
        copy_path(req.out_path, cargv[2]);
        req.quality = (rem >= 4) ? (uint8_t)parse_u32(cargv[3]) : ME_DBL_RAW_THUMB_DEFAULT_QUALITY;
        req.flags = (rem >= 5) ? parse_u32(cargv[4]) : 0u;
        handle_rpc_req(&req, &resp);
        print_resp_json(&resp);
        return resp.status == ME_DBL_OK ? 0 : 1;
    }

    print_usage(argv[0]);
    return 2;
}
