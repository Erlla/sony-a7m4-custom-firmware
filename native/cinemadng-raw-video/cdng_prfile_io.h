/*
 * Sony ILCE-7M4 PrFILE2 (libInfraFsys.so) Storage Backend & appFw.so Trigger Contract.
 *
 * Binary provenance (disassembly-verified on A7M4 6.02 nflasha15:/lib/libInfraFsys.so,
 * sha256=1986525ba65519a00ee5f41fbf40d2651bfcccb518bbb1e7e8e7fc0a58db7c5b):
 *   A7M4 Linux does NOT kernel-mount SD/CFexpress/proxied USB-SSD at /mnt/sd0 or /mnt/sd1.
 *   All removable media slots (Slot 1 = /nondev/rm3, Slot 2 = /nondev/rm2, and USB-C SSD
 *   proxied via libInfraMediaCommon.so) are exclusively owned in userspace by Sony's PrFILE2
 *   filesystem driver inside appFw.so (libInfraFsys.so).
 *
 *   Disassembly-verified exported signatures in nflasha15_root/lib/libInfraFsys.so:
 *     - Fsys_GetDriveLetter @ 0x35d80: int32_t (*)(const char *path)
 *         fmt: " Fsys_GetDriveLetter - %s"; returns drive letter in w0 or negative error
 *     - Fsys_Open           @ 0x35e90: int32_t (*)(const char *path, void **out_handle, uint32_t mode)
 *         fmt: " Fsys_Open - %s, %p, 0x%08x"; returns 0 on OK (writes *out_handle), negative 0x8000xxxx on error
 *         mode flags verified at 0x30824/0x308a0/0x308d4/0x30a68/0x35fa0:
 *           0x01=RDONLY, 0x02=WRONLY, 0x04=CREAT, 0x08=TRUNC, 0x10=APPEND (0x180 rejected -> 0x80000033)
 *     - Fsys_Close          @ 0x36004: int32_t (*)(void *handle)
 *         fmt: " Fsys_Close - %p"; returns 0 on OK or negative 0x8000xxxx on error
 *     - Fsys_Write          @ 0x3630c: int32_t (*)(void *handle, const void *buf, uint32_t len)
 *         returns int32_t bytes written (>= 0) or negative 0x8000xxxx on error
 *     - Fsys_Flush          @ 0x37098: int32_t (*)(void *handle)
 *         fmt: " Fsys_Flush - %p"; returns 0 on OK or negative 0x8000xxxx on error
 *     - Fsys_Mkdir          @ 0x37c60: int32_t (*)(const char *path)
 *         fmt: " Fsys_Mkdir - %s"; returns 0 on OK or negative 0x8000xxxx on error
 *
 * Why this header exists:
 *   - For standalone VFS-mounted USB-C SSD (non-PrFILE2) or /tmp_wbshd diagnostics,
 *     ap/cdng_daemon.c uses its POSIX VFS backend directly.
 *   - For production internal recording to CFexpress Type A (Slot 1), SD (Slot 2), or
 *     PrFILE2-proxied USB-C SSD (v6.42 media_common_hook.c), CinemaDNG writes MUST execute
 *     inside an appFw.so worker thread using these exact PrFILE2 Fsys_* bindings (plus in-process
 *     dlsym(RTLD_DEFAULT, "_Z9dmm_allocjPj") for AP DMM unit 0x0192) to avoid dual-writer
 *     FAT/exFAT corruption.
 */
#ifndef CDNG_PRFILE_IO_H
#define CDNG_PRFILE_IO_H

#include <stddef.h>
#include <stdint.h>

/* Disassembly-verified PrFILE2 open mode bits (libInfraFsys.so 0x30824..0x30a68 & 0x35fa0):
 *   0x200 clears vol+0xf8d0 (dup_check_enable) atomically under fsysDep_LockDevice, jumping
 *   straight to PFVOL_GetLastAllocateEntryInfo (0x8587c) on BOTH exFAT (0x914d4) & FAT32
 *   (0x71b3c). MUST ONLY be used for unique monotonic new filenames in a freshly created empty dir! */
#define CDNG_FSYS_O_RDONLY     0x00000001u
#define CDNG_FSYS_O_WRONLY     0x00000002u
#define CDNG_FSYS_O_CREAT      0x00000004u
#define CDNG_FSYS_O_TRUNC      0x00000008u
#define CDNG_FSYS_O_FAST_CREAT 0x00000200u

/* Exact AArch64 ABI typedefs matching nflasha15:/lib/libInfraFsys.so */
typedef int32_t (*cdng_fsys_get_drive_fn)(const char *path);
typedef int32_t (*cdng_fsys_mkdir_fn)(const char *path);
typedef int32_t (*cdng_fsys_open_fn)(const char *path, void **out_handle, uint32_t mode);
typedef int32_t (*cdng_fsys_write_fn)(void *handle, const void *buf, uint32_t len);
typedef int32_t (*cdng_fsys_seek_fn)(void *handle, int64_t offset, int32_t whence, uint64_t *out_pos);
typedef int32_t (*cdng_fsys_flush_fn)(void *handle);
typedef int32_t (*cdng_fsys_close_fn)(void *handle);

typedef struct {
    cdng_fsys_get_drive_fn get_drive; /* libInfraFsys.so +0x35d80 */
    cdng_fsys_mkdir_fn     mkdir_fn;  /* libInfraFsys.so +0x37c60 */
    cdng_fsys_open_fn      open_fn;   /* libInfraFsys.so +0x35e90 */
    cdng_fsys_write_fn     write_fn;  /* libInfraFsys.so +0x3630c */
    cdng_fsys_seek_fn      seek_fn;   /* libInfraFsys.so +0x36c58 (appFw.so PLT 0x017162d0) */
    cdng_fsys_flush_fn     flush_fn;  /* libInfraFsys.so +0x37098 */
    cdng_fsys_close_fn     close_fn;  /* libInfraFsys.so +0x36004 */
    volatile uint32_t     *media_mounted_flag; /* cleared on slot eject / suspend */
    int                    active_slot;        /* 0=Slot1(CFe/SD/USB-SSD), 1=Slot2(SD) */
    uint8_t                fast_creat;         /* 1=pass 0x206 O(1) tail-cursor create (ONLY fresh empty clip dir!) */
} cdng_prfile_ctx_t;

static inline int cdng_prfile_mkdir(void *vctx, const char *path) {
    cdng_prfile_ctx_t *p = (cdng_prfile_ctx_t *)vctx;
    if (!p || !p->mkdir_fn || !path) return -1;
    (void)p->mkdir_fn(path); /* PrFILE2 returns error if dir already exists; open() validates path */
    return 0;
}

static inline int cdng_prfile_write_dng(void *vctx, const char *path,
                                        const uint8_t *hdr, size_t hdr_len,
                                        const uint8_t *payload, size_t payload_len) {
    cdng_prfile_ctx_t *p = (cdng_prfile_ctx_t *)vctx;
    if (!p || !p->open_fn || !p->write_fn || !p->close_fn || !path) return -1;

    void *handle = NULL;
    uint32_t mode = CDNG_FSYS_O_WRONLY | CDNG_FSYS_O_CREAT | CDNG_FSYS_O_TRUNC; /* 0x0E */
    int32_t orc = p->open_fn(path, &handle, mode);
    if (orc < 0 || handle == NULL) {
        return (orc < 0) ? (int)orc : -5;
    }

    int rc = 0;
    size_t hdr_off = 0u;
    while (hdr_off < hdr_len) {
        uint32_t chunk = (uint32_t)(hdr_len - hdr_off);
        int32_t nw = p->write_fn(handle, hdr + hdr_off, chunk);
        if (nw <= 0) {
            rc = (nw < 0) ? (int)nw : -5;
            break;
        }
        hdr_off += (size_t)nw;
    }

    if (rc == 0) {
        size_t off = 0u;
        while (off < payload_len) {
            uint32_t chunk = (uint32_t)((payload_len - off > 0x100000u) ? 0x100000u : (payload_len - off));
            int32_t nw = p->write_fn(handle, payload + off, chunk);
            if (nw <= 0) {
                rc = (nw < 0) ? (int)nw : -5;
                break;
            }
            off += (size_t)nw;
        }
    }

    if (rc == 0 && p->flush_fn) {
        int32_t frc = p->flush_fn(handle);
        if (frc < 0) rc = (int)frc;
    }
    int32_t crc = p->close_fn(handle);
    if (rc == 0 && crc < 0) rc = (int)crc;
    return rc;
}

/* High-throughput single-contiguous-buffer DNG write from L1/L2-cached RAM (libInfraFsys.so
 * Fsys_Write @ 0x3630c accepts any positive int32_t length without 1 MiB chunking overhead). */
static inline int cdng_prfile_write_buf(void *vctx, const char *path,
                                        const uint8_t *buf, size_t total_len) {
    cdng_prfile_ctx_t *p = (cdng_prfile_ctx_t *)vctx;
    if (!p || !p->open_fn || !p->write_fn || !p->close_fn || !path || !buf || total_len == 0u)
        return -1;

    void *handle = NULL;
    uint32_t mode = p->fast_creat
                        ? (CDNG_FSYS_O_WRONLY | CDNG_FSYS_O_CREAT | CDNG_FSYS_O_FAST_CREAT) /* 0x206 */
                        : (CDNG_FSYS_O_WRONLY | CDNG_FSYS_O_CREAT | CDNG_FSYS_O_TRUNC);     /* 0x0E */
    int32_t orc = p->open_fn(path, &handle, mode);
    if (orc < 0 || handle == NULL) {
        return (orc < 0) ? (int)orc : -5;
    }

    int rc = 0;
    size_t off = 0u;
    while (off < total_len) {
        uint32_t chunk = (uint32_t)(total_len - off);
        int32_t nw = p->write_fn(handle, buf + off, chunk);
        if (nw <= 0) {
            rc = (nw < 0) ? (int)nw : -5;
            break;
        }
        off += (size_t)nw;
    }

    if (rc == 0 && p->flush_fn) {
        int32_t frc = p->flush_fn(handle);
        if (frc < 0) rc = (int)frc;
    }
    int32_t crc = p->close_fn(handle);
    if (rc == 0 && crc < 0) rc = (int)crc;
    return rc;
}

static inline int cdng_prfile_media_online(void *vctx) {
    cdng_prfile_ctx_t *p = (cdng_prfile_ctx_t *)vctx;
    if (!p) return 0;
    if (p->media_mounted_flag && (*p->media_mounted_flag == 0u)) return 0;
    return 1;
}

#endif /* CDNG_PRFILE_IO_H */
