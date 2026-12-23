/*
 * Minimal freestanding AArch64 libJit_template.so bootstrap for Sony ILCE-7M4.
 *
 * Host patches the single 128-byte `g_boot_cfg` slot ("M4BT0001") before upload.
 * On dlopen, _init():
 *   1. Unlinks /tmp/jiritsu/libJit.so and verifies EUID==0 + /tmp_wbshd tmpfs
 *   2. Decompresses embedded LZSS static worker.elf and verifies FNV-1a checksum
 *   3. Double-forks, closes inherited FDs (0..1023), and execs detached worker (ppid=1)
 *   4. Writes <job_dir>/launch and returns immediately to Jiritsu loader
 */
#include "a64_sys.h"
#include "lzss_tiny.h"
#include "rpc_proto.h"
#include "worker_blob.h"

__attribute__((used, aligned(8), section(".rodata.bootcfg")))
const struct boot_config g_boot_cfg = {
    .magic = { 'M','4','B','T','0','0','0','1' },
    .nonce = { 0 },
    .job_dir = "/tmp_wbshd/m4rpc_00000000000000000000000000000000",
    .nonce_hex = "00000000000000000000000000000000",
    .timeout_str = "600"
};

static struct launch_record g_launch;
static struct a64_statfs g_fs;
static u8 g_worker_raw[32768];
_Static_assert(WORKER_RAW_LEN <= sizeof(g_worker_raw), "worker_raw buf");

__attribute__((used, visibility("default"), section(".init")))
void _init(void) {
    const volatile struct boot_config *cfg = &g_boot_cfg;
    mem_zero(&g_launch, sizeof(g_launch));
    mem_copy(g_launch.magic, LAUNCH_MAGIC, 8);
    for (u32 i = 0; i < 16; i++) g_launch.nonce[i] = cfg->nonce[i];
    g_launch.version = 1;
    g_launch.phase = 1;
    g_launch.euid = sys_geteuid();
    g_launch.loader_pid = sys_getpid();
    g_launch.cleanup = sys_unlink("/tmp/jiritsu/libJit.so");
    if (g_launch.euid != 0 || g_launch.cleanup != 0) { g_launch.error = -13; return; }

    char job_dir[56], nonce_hex[36], timeout_str[12];
    for (u32 i = 0; i < sizeof(job_dir); i++) job_dir[i] = cfg->job_dir[i];
    for (u32 i = 0; i < sizeof(nonce_hex); i++) nonce_hex[i] = cfg->nonce_hex[i];
    for (u32 i = 0; i < sizeof(timeout_str); i++) timeout_str[i] = cfg->timeout_str[i];
    job_dir[sizeof(job_dir) - 1] = 0;
    nonce_hex[sizeof(nonce_hex) - 1] = 0;
    timeout_str[sizeof(timeout_str) - 1] = 0;
    if (!str_starts_with(job_dir, "/tmp_wbshd/")) { g_launch.error = -22; return; }

    g_launch.error = sys_statfs("/tmp_wbshd", &g_fs);
    if (g_launch.error || g_fs.f_type != 0x1021994L) {
        if (!g_launch.error) g_launch.error = -22;
        return;
    }
    g_launch.fs_avail = (i64)((u64)g_fs.f_bsize * (u64)g_fs.f_bavail);
    if ((u64)g_launch.fs_avail < 8UL * 1024UL * 1024UL) { g_launch.error = -28; return; }
    if ((g_launch.error = sys_mkdirat(job_dir, 0700)) != 0) return;

    char worker_path[80], launch_path[80], exec_err_path[80];
    if (join_path(worker_path, sizeof(worker_path), job_dir, "worker") ||
        join_path(launch_path, sizeof(launch_path), job_dir, "launch") ||
        join_path(exec_err_path, sizeof(exec_err_path), job_dir, "exec_failure")) {
        g_launch.error = -36;
        return;
    }

    g_launch.phase = 2;
    i64 dec_n = lzss_decompress(worker_blob, sizeof(worker_blob), g_worker_raw, WORKER_RAW_LEN);
    if (dec_n != (i64)WORKER_RAW_LEN) { g_launch.error = dec_n < 0 ? dec_n : -84; goto publish; }
    u32 fnv = 0x811c9dc5U;
    for (u32 i = 0; i < WORKER_RAW_LEN; i++) fnv = (fnv ^ g_worker_raw[i]) * 0x01000193U;
    if (fnv != WORKER_RAW_FNV) { g_launch.error = -84; goto publish; }
    if ((g_launch.error = save_new_file(worker_path, g_worker_raw, WORKER_RAW_LEN, 0700)) != 0) goto publish;

    char pid_str[24];
    fmt_u64_dec(pid_str, (u64)g_launch.loader_pid);
    char *argv[6] = { worker_path, pid_str, job_dir, nonce_hex, timeout_str, 0 };
    char *envp[1] = { 0 };

    i64 child = sys_fork();
    if (child == 0) {
        if (sys_setsid() < 0) sys_exit(1);
        i64 gc = sys_fork();
        if (gc < 0) sys_exit(1);
        if (gc > 0) sys_exit(0);
        for (i64 fd = 0; fd < 1024; fd++) sys_close(fd);
        i64 er = sys_execve(argv[0], argv, envp);
        save_new_file(exec_err_path, &er, sizeof(er), 0600);
        sys_exit(1);
    }

    g_launch.child = child;
    if (child < 0) { g_launch.error = child; goto publish; }

    u32 status = 0;
    i64 waited = 0;
    for (u32 tries = 0; tries < 8; tries++) {
        waited = sys_wait4(child, &status);
        if (waited != -4) break;
    }
    g_launch.waited = waited;
    g_launch.wait_status = (i64)status;
    if (waited != child || status != 0) { g_launch.error = waited < 0 ? waited : -10; goto publish; }
    g_launch.phase = 3;

publish:
    save_new_file(launch_path, &g_launch, sizeof(g_launch), 0600);
}
