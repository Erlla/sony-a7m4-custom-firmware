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

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if !defined(_WIN32)
#include <errno.h>
#include <poll.h>
#include <sched.h>
#include <signal.h>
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

#define ME_DBL_STAGE_OUT_TMP  ME_DBL_STAGE_OUT ".tmp"
#define ME_DBL_GHOST_BIN_TMP  ME_DBL_GHOST_BIN ".tmp"

extern void me_dbl_jpeg_set_commit_hook(int (*fn)(void *ctx), void *ctx);

static uint64_t monotonic_ms(void) {
#if !defined(_WIN32)
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)ts.tv_nsec / 1000000ULL;
#else
    return (uint64_t)GetTickCount64();
#endif
}

#ifdef ME_DBL_NO_LOG
#define log_msg(...) ((void)0)
#elif !defined(_WIN32)
#define ME_DBL_LOG_MAX_BYTES (128u * 1024u)

static void log_cap_stderr_if_regular(void) {
    int fd = fileno(stderr);
    if (fd >= 0) {
        struct stat sb;
        if (fstat(fd, &sb) == 0 && S_ISREG(sb.st_mode) &&
            sb.st_size >= (off_t)ME_DBL_LOG_MAX_BYTES) {
            fflush(stderr);
            if (ftruncate(fd, 0) == 0) {
                (void)lseek(fd, 0, SEEK_SET);
            }
        }
    }
}

static void log_msg(const char *fmt, ...) {
    if (g_no_log) return;
    log_cap_stderr_if_regular();
    va_list ap;
    fprintf(stderr, "[me_dbl %llu] ", (unsigned long long)(monotonic_ms() / 1000ULL));
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fputc('\n', stderr);
    fflush(stderr);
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

static int run_unix_daemon(const char *sock_path) {
    configure_ap_process_policy();

    int srv = socket(AF_UNIX, SOCK_STREAM, 0);
    if (srv < 0) {
        log_msg("socket() failed (errno=%d)", errno);
        return 1;
    }

    struct sockaddr_un addr;
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    if (strlen(sock_path) >= sizeof(addr.sun_path)) {
        log_msg("socket path too long");
        close(srv);
        return 1;
    }
    strcpy(addr.sun_path, sock_path);

    /* Remove stale socket file and any leftover .tmp staging files on startup */
    (void)unlink(sock_path);
    (void)unlink(ME_DBL_STAGE_OUT_TMP);
    (void)unlink(ME_DBL_GHOST_BIN_TMP);

    if (bind(srv, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
        log_msg("bind(%s) failed (errno=%d)", sock_path, errno);
        close(srv);
        return 1;
    }
    (void)chmod(sock_path, 0666);

    if (listen(srv, 8) != 0) {
        log_msg("listen(%s) failed (errno=%d)", sock_path, errno);
        close(srv);
        (void)unlink(sock_path);
        return 1;
    }
    log_msg("listening on %s", sock_path);

    while (!g_stop_flag) {
        struct pollfd pfd;
        pfd.fd = srv;
        pfd.events = POLLIN;
        pfd.revents = 0;

        /* Blocking poll with infinite timeout = 0 Hz idle CPU */
        int pr = poll(&pfd, 1, -1);
        if (pr < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if ((pfd.revents & POLLIN) == 0) continue;

        int cli = accept(srv, NULL, NULL);
        if (cli < 0) {
            if (errno == EINTR) continue;
            continue;
        }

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
                              req.opcode == ME_DBL_OP_RENDER_GHOST) &&
                             path_is_safe(req.out_path));
            if (track_tmp) {
                set_active_tmp_path(req.out_path);
            }
            if (req.opcode == ME_DBL_OP_BLEND_2SHOT) {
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
            if (wrc != 0 && req.opcode == ME_DBL_OP_BLEND_2SHOT &&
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
    close(srv);
    (void)unlink(sock_path);
    return 0;
}
#endif

/* =========================================================================
 * CLI Runner (shared between host test binary and on-camera diagnostics)
 * ========================================================================= */
static void print_resp_json(const me_dbl_resp_t *r) {
    printf("{\"status\":%d,\"opcode\":%u,\"elapsed_ms\":%u,\"out_bytes\":%u,"
           "\"out_width\":%u,\"out_height\":%u,\"tier_used\":%u,"
           "\"exif_orient\":%u,\"flags\":%u,\"peak_mem_kb\":%u}\n",
           r->status, (unsigned)r->opcode, r->elapsed_ms, r->out_bytes,
           (unsigned)r->out_width, (unsigned)r->out_height,
           (unsigned)r->tier_used, (unsigned)r->exif_orient,
           (unsigned)r->flags, r->peak_mem_kb);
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
    fprintf(stderr, "Usage:\n"
                    "  %s [--no-log] [daemon [--no-log] [--sock PATH]]\n"
                    "  %s [--no-log] ping\n"
                    "  %s [--no-log] ghost <in.jpg> <out.bin> [alpha] [flags]\n"
                    "  %s [--no-log] blend <in1.jpg> <in2.jpg> <out.jpg> <mode:1..4> [quality] [flags]\n",
            prog, prog, prog, prog);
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
        req.alpha = (rem >= 4) ? (uint8_t)strtoul(cargv[3], NULL, 0) : ME_DBL_GHOST_ALPHA_DEFAULT;
        req.flags = (rem >= 5) ? (uint32_t)strtoul(cargv[4], NULL, 0) : 0u;
        handle_rpc_req(&req, &resp);
        print_resp_json(&resp);
        return resp.status == ME_DBL_OK ? 0 : 1;
    }

    if (strcmp(cmd, "blend") == 0 && rem >= 5) {
        req.opcode = ME_DBL_OP_BLEND_2SHOT;
        copy_path(req.path1, cargv[1]);
        copy_path(req.path2, cargv[2]);
        copy_path(req.out_path, cargv[3]);
        req.mode = (uint8_t)strtoul(cargv[4], NULL, 0);
        req.quality = (rem >= 6) ? (uint8_t)strtoul(cargv[5], NULL, 0) : ME_DBL_DEFAULT_QUALITY;
        req.flags = (rem >= 7) ? (uint32_t)strtoul(cargv[6], NULL, 0) : 0u;
        handle_rpc_req(&req, &resp);
        print_resp_json(&resp);
        return resp.status == ME_DBL_OK ? 0 : 1;
    }

    print_usage(argv[0]);
    return 2;
}
