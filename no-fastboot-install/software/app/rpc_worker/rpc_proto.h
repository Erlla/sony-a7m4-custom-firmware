/* Shared binary ABI between Windows M4 Camera Tool 1.04 (Python) and AArch64 worker (C). */
#ifndef M4_RPC_PROTO_H
#define M4_RPC_PROTO_H

#include "a64_sys.h"

#define BOOT_CFG_MAGIC "M4BT0001"
#define LAUNCH_MAGIC   "M4LN0001"
#define READY_MAGIC    "M4RD0001"
#define REQ_MAGIC      "M4RQ0001"
#define REQ_END_MAGIC  "M4END001"
#define RESP_MAGIC     "M4RS0001"
#define PROG_MAGIC     "M4PR0001"

/* Patchable 128-byte config slot inside precompiled libJit_template.so. */
struct boot_config {
    u8   magic[8];          /* "M4BT0001" */
    u8   nonce[16];         /* Random per-session 16-byte nonce */
    char job_dir[56];       /* e.g. "/tmp_wbshd/m4rpc_<32hex>" */
    char nonce_hex[36];     /* 32 lowercase hex chars + NUL */
    char timeout_str[12];   /* ASCII decimal seconds, e.g. "600" */
};
_Static_assert(sizeof(struct boot_config) == 128, "boot_config ABI");

/* Written by bootstrap.c -> <job_dir>/launch */
struct launch_record {
    u8  magic[8];          /* "M4LN0001" */
    u8  nonce[16];
    i64 version;
    i64 phase;
    i64 error;
    i64 euid;
    i64 loader_pid;
    i64 cleanup;
    i64 child;
    i64 waited;
    i64 wait_status;
    i64 fs_avail;
};
_Static_assert(sizeof(struct launch_record) == 104, "launch_record ABI");

/* Written by worker.c on startup -> <job_dir>/ready */
struct ready_record {
    u8  magic[8];          /* "M4RD0001" */
    u8  nonce[16];
    i64 version;
    i64 error;
    i64 euid;
    i64 pid;
    i64 ppid;
    i64 loader_pid;
    i64 fs_avail;
    u8  dat4[2];
    u8  dat4_ok;
    u8  p1_mounted;
    u8  reserved[4];
    u64 p1_bytes;
};
_Static_assert(sizeof(struct ready_record) == 96, "ready_record ABI");

enum rpc_op {
    OP_PING            = 1,
    OP_LIST_PARTITIONS = 2,
    OP_READ_BLOCK      = 3,
    OP_HASH_BLOCK      = 4,
    OP_WRITE_DAT4      = 6,
    OP_P1_COMMIT       = 7,
    OP_DUMP_TO_SD      = 8,
    OP_EXIT            = 99
};

/* Live progress file <job_dir>/progress written during OP_DUMP_TO_SD (48 bytes) */
struct dump_progress {
    u8  magic[8];          /* "M4PR0001" */
    u32 seq;
    u32 stage;             /* 1=mounted, 2=copying, 3=syncing, 4=done, 90=error */
    u64 bytes_done;
    u64 total_bytes;
    i64 error;
    u64 reserved;
};
_Static_assert(sizeof(struct dump_progress) == 48, "dump_progress ABI");

/* Host -> Worker: <job_dir>/req (256 bytes fixed) */
struct rpc_req {
    u8  magic[8];          /* "M4RQ0001" */
    u8  nonce[16];
    u32 seq;
    u32 op;
    u64 offset;            /* OP_READ_BLOCK: byte offset; OP_P1_COMMIT: nrows */
    u64 length;            /* OP_READ_BLOCK: byte len (<= 262144); OP_P1_COMMIT: stage_bytes */
    char target[64];       /* Block device name (e.g. "cnflasha1") */
    u8  sha_a[32];         /* OP_P1_COMMIT: expected_table_sha256; OP_WRITE_DAT4: [0..1]=old, [2..3]=new */
    u8  sha_b[32];         /* OP_P1_COMMIT: expected_before_sha256 */
    u8  sha_c[32];         /* OP_P1_COMMIT: expected_after_sha256 */
    u64 flags;
    u8  pad[32];
    u8  end_magic[8];      /* "M4END001" trailer confirming complete write */
};
_Static_assert(sizeof(struct rpc_req) == 256, "rpc_req ABI");

/* Worker -> Host: <job_dir>/resp (192 bytes fixed) */
struct rpc_resp {
    u8  magic[8];          /* "M4RS0001" */
    u8  nonce[16];
    u32 seq;
    u32 op;
    i64 error;             /* 0 = OK, negative Linux errno */
    u64 data_len;          /* Bytes written to <job_dir>/out.bin */
    u64 total_size;        /* Device/file total size in bytes */
    i64 extra1;            /* OP_P1_COMMIT: write_calls; OP_WRITE_DAT4: readback bytes; OP_PING: fs_avail */
    i64 extra2;            /* OP_P1_COMMIT: write_bytes; OP_PING: euid */
    i64 rollback;          /* OP_P1_COMMIT: 0=none, 1=rolled back ok, 2=rollback failed */
    u64 flags;             /* Status bitmask */
    u8  sha_a[32];         /* Chunk/output SHA-256 or p1 before SHA-256 */
    u8  sha_b[32];         /* p1 after SHA-256 */
    u8  pad[40];
};
_Static_assert(sizeof(struct rpc_resp) == 192, "rpc_resp ABI");

struct p1_window_row {
    u64 offset;
    u64 length;
    u8  before_sha[32];
    u8  after_sha[32];
};
_Static_assert(sizeof(struct p1_window_row) == 80, "p1_window_row ABI");

#define P1_PARTITION_BYTES  25100288UL
#define P1_MAX_WINDOWS      768U
#define P1_MAX_WINDOW_BYTES 16384U
#define P1_MAX_STAGE_BYTES  (24UL * 1024UL * 1024UL)
#define READ_CHUNK_MAX      (256UL * 1024UL)

#endif
