"""Deep regression tests: real FAT + SquashFS, cross-restart latches, instance locks, disk checks, retries."""
from __future__ import annotations

from collections import namedtuple
import hashlib
import io
from pathlib import Path
import plistlib
import struct
import subprocess
import tarfile
import tempfile
import unittest

from a7m4_mac.admin_ipc import ServiceHostStartupError, launch_service_host_over_socket
from a7m4_mac.bodydata_verify import find_mounted_camera_sd_cards
from a7m4_mac.cli import main as cli_main
from a7m4_mac.constants import FAT_BYTES, NORMAL_PID, P1_BYTES
from a7m4_mac.p1_patcher import (
    _allowed_fat_regions,
    _apply_initrd_into_p1,
    _build_windows,
    _squash_inventory,
    rebuild_squashfs_initrd,
    verify_squashfs_tools,
)
from a7m4_mac.rpc_client import CommitOutcomeUnknownError, OP_P1_COMMIT
from a7m4_mac.senser_transport import MacCameraSession
from a7m4_mac.service_manager import (
    DiskSpaceError,
    InstanceLockError,
    OutcomeUnknownLatchError,
    ServiceManager,
)
from a7m4_mac.sleep_guard import SleepGuard

from tests.mock_usb import FakeCameraSession, MockUsbDevice, MockUsbUtil, make_ioreg_plist
from tests.test_rpc_and_faults import _fake_inspect_factory, _fake_plan_factory

_DiskUsage = namedtuple("_DiskUsage", ["total", "used", "free"])


def _build_minimal_fat16_image(files_root: dict[str, bytes], boot_files: dict[str, bytes]) -> bytes:
    """Create a valid 19,377,152-byte FAT16 image in pure Python (no root/mount required).

    Geometry matches Sony p1 FAT volume size (FAT_BYTES = 19,377,152 B = 37,846 sectors * 512 B).
    Uses 4096 B clusters (8 sectors/cluster), 1 reserved sector, 2 FATs of 20 sectors each,
    512 root directory entries (32 sectors).
    """
    sector_size = 512
    spc = 8
    cluster_size = sector_size * spc  # 4096
    total_sectors = FAT_BYTES // sector_size  # 37846
    reserved_sectors = 1
    num_fats = 2
    root_entries = 512
    root_dir_sectors = (root_entries * 32) // sector_size  # 32
    fat_sectors = 20

    img = bytearray(FAT_BYTES)

    # Boot sector (BPB)
    img[0:3] = b"\xeb\x3c\x90"
    img[3:11] = b"MSDOS5.0"
    struct.pack_into("<H", img, 11, sector_size)
    img[13] = spc
    struct.pack_into("<H", img, 14, reserved_sectors)
    img[16] = num_fats
    struct.pack_into("<H", img, 17, root_entries)
    struct.pack_into("<H", img, 19, total_sectors)
    img[21] = 0xF8
    struct.pack_into("<H", img, 22, fat_sectors)
    struct.pack_into("<H", img, 24, 63)
    struct.pack_into("<H", img, 26, 255)
    img[38] = 0x29
    img[43:54] = b"A7M4_TEST  "
    img[54:62] = b"FAT16   "
    img[510:512] = b"\x55\xaa"

    fat_offset = reserved_sectors * sector_size
    root_offset = fat_offset + num_fats * fat_sectors * sector_size
    data_offset = root_offset + root_dir_sectors * sector_size

    fat_table = [0] * (fat_sectors * sector_size // 2)
    fat_table[0] = 0xFFF8
    fat_table[1] = 0xFFFF
    next_cluster = 2

    def alloc_chain(payload: bytes) -> int:
        nonlocal next_cluster
        n_clusters = max(1, (len(payload) + cluster_size - 1) // cluster_size)
        first = next_cluster
        for i in range(n_clusters):
            c = next_cluster
            next_cluster += 1
            fat_table[c] = (c + 1) if (i + 1 < n_clusters) else 0xFFFF
            chunk = payload[i * cluster_size : (i + 1) * cluster_size]
            disk = data_offset + (c - 2) * cluster_size
            img[disk : disk + len(chunk)] = chunk
        return first

    def short_name(name: str) -> bytes:
        upper = name.upper()
        if "." in upper:
            stem, ext = upper.split(".", 1)
        else:
            stem, ext = upper, ""
        return stem.ljust(8)[:8].encode("ascii") + ext.ljust(3)[:3].encode("ascii")

    def make_dirent(name83: bytes, attr: int, first_cluster: int, size: int) -> bytes:
        entry = bytearray(32)
        entry[0:11] = name83
        entry[11] = attr
        struct.pack_into("<H", entry, 26, first_cluster)
        struct.pack_into("<I", entry, 28, size)
        return bytes(entry)

    # Build /boot directory cluster
    boot_dir_buf = bytearray()
    boot_cluster = next_cluster
    next_cluster += 1
    fat_table[boot_cluster] = 0xFFFF
    boot_dir_buf.extend(make_dirent(b".          ", 0x10, boot_cluster, 0))
    boot_dir_buf.extend(make_dirent(b"..         ", 0x10, 0, 0))
    for fname, data in boot_files.items():
        c = alloc_chain(data)
        boot_dir_buf.extend(make_dirent(short_name(fname), 0x20, c, len(data)))
    boot_disk = data_offset + (boot_cluster - 2) * cluster_size
    img[boot_disk : boot_disk + len(boot_dir_buf)] = boot_dir_buf

    # Build root directory
    root_buf = bytearray()
    root_buf.extend(make_dirent(short_name("BOOT"), 0x10, boot_cluster, 0))
    for fname, data in files_root.items():
        c = alloc_chain(data)
        root_buf.extend(make_dirent(short_name(fname), 0x20, c, len(data)))
    img[root_offset : root_offset + len(root_buf)] = root_buf

    # Write both FAT copies
    fat_bytes = struct.pack(f"<{len(fat_table)}H", *fat_table)
    for copy_i in range(num_fats):
        off = fat_offset + copy_i * fat_sectors * sector_size
        img[off : off + len(fat_bytes)] = fat_bytes

    return bytes(img)


class DeepStabilityRegressionTests(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory(prefix="a7m4-deep-test-")
        self.addCleanup(self.tmp.cleanup)
        self.root = Path(self.tmp.name)

    def _make_real_squashfs(self, files: dict[str, bytes], symlinks: dict[str, str] | None = None) -> bytes:
        _, tar2sqfs = verify_squashfs_tools()
        buf = io.BytesIO()
        with tarfile.open(fileobj=buf, mode="w", format=tarfile.PAX_FORMAT) as tf:
            for rel, content in files.items():
                ti = tarfile.TarInfo(rel)
                ti.size = len(content)
                ti.mode = 0o644
                ti.mtime = 1700000000
                tf.addfile(ti, io.BytesIO(content))
            for rel, target in (symlinks or {}).items():
                sl = tarfile.TarInfo(rel)
                sl.type = tarfile.SYMTYPE
                sl.linkname = target
                sl.mtime = 1700000000
                tf.addfile(sl)
        out = self.root / f"sqfs_{hashlib.sha256(buf.getvalue()).hexdigest()[:8]}.img"
        subprocess.run(
            [str(tar2sqfs), "--no-skip", "--quiet", "-j", "1", "-c", "gzip", "-b", "131072", "--exportable", str(out)],
            input=buf.getvalue(),
            capture_output=True,
            check=True,
        )
        return out.read_bytes()

    def test_real_squashfs_inventory_and_in_place_fat_patch_roundtrip(self):
        """Exercises real dissect.squashfs + dissect.fat + arm64 tar2sqfs/sqfs2tar + FAT window diff."""
        from dissect.fat import FATFS

        orig_initrd = self._make_real_squashfs(
            {"usr/lib/sample.so": b"OLD_DATA_" + b"X" * 2048, "etc/keep.txt": b"UNCHANGED"},
            {"usr/lib/alias.so": "sample.so"},
        )
        # Verify _squash_inventory works against real dissect.squashfs API (regression test!)
        inv, contents, links = _squash_inventory(orig_initrd)
        self.assertEqual(contents["usr/lib/sample.so"], b"OLD_DATA_" + b"X" * 2048)
        self.assertEqual(contents["etc/keep.txt"], b"UNCHANGED")
        self.assertEqual(inv["usr/lib/alias.so"]["kind"], "symlink")
        self.assertEqual(inv["usr/lib/alias.so"]["link"], "sample.so")
        self.assertEqual(links, [])

        kernel = b"FAKE_KERNEL_IMAGE" * 64
        p1chksum = (
            hashlib.md5(kernel).hexdigest()
            + "  ./boot/vmlinux.bin\n"
            + hashlib.md5(orig_initrd).hexdigest()
            + "  ./boot/initrd.img\n"
        ).encode("ascii")

        fat_img = _build_minimal_fat16_image(
            {"p1chksum": p1chksum, "dat2": struct.pack("<I", 0x01030081)},
            {"vmlinux.bin": kernel, "initrd.img": orig_initrd},
        )
        tail = b"\xAA" * (P1_BYTES - FAT_BYTES)
        p1_orig = fat_img + tail

        # Rebuild SquashFS with replacement file (stays within same 4096B cluster allocation)
        new_initrd = rebuild_squashfs_initrd(
            orig_initrd,
            {"usr/lib/sample.so": b"NEW_DATA_" + b"X" * 2048},
            self.root / "sq_work",
        )
        fat = FATFS(io.BytesIO(p1_orig[:FAT_BYTES]))
        p1_cand = _apply_initrd_into_p1(p1_orig, fat, orig_initrd, new_initrd)

        # Verify partition tail and kernel are completely untouched
        self.assertEqual(p1_orig[FAT_BYTES:], p1_cand[FAT_BYTES:])
        fat_after = FATFS(io.BytesIO(p1_cand[:FAT_BYTES]))
        self.assertEqual(fat_after.get("boot/vmlinux.bin").open().read(), kernel)
        self.assertEqual(fat_after.get("boot/initrd.img").open().read(), new_initrd)
        expected_new_sum = (
            hashlib.md5(kernel).hexdigest()
            + "  ./boot/vmlinux.bin\n"
            + hashlib.md5(new_initrd).hexdigest()
            + "  ./boot/initrd.img\n"
        ).encode("ascii")
        self.assertEqual(fat_after.get("p1chksum").open().read(), expected_new_sum)

        # Verify every modified byte falls strictly inside _allowed_fat_regions
        regions = _allowed_fat_regions(fat)
        cursor = 0
        spans = []
        for start, length, purpose in regions:
            self.assertEqual(p1_orig[cursor:start], p1_cand[cursor:start])
            spans.append({"offset": start, "length": length, "purpose": purpose})
            cursor = start + length
        self.assertEqual(p1_orig[cursor:], p1_cand[cursor:])

        windows = _build_windows(p1_orig, p1_cand, spans)
        self.assertGreater(len(windows), 0)
        # Replaying windows onto p1_orig must reproduce p1_cand identically!
        replayed = bytearray(p1_orig)
        for w in windows:
            self.assertEqual(replayed[w["offset"] : w["offset"] + w["length"]], w["before_bytes"])
            replayed[w["offset"] : w["offset"] + w["length"]] = w["after_bytes"]
        self.assertEqual(bytes(replayed), p1_cand)

        # Oversized initrd exceeding FAT cluster allocation must be refused!
        with self.assertRaisesRegex(ValueError, "exceeds existing FAT allocation"):
            _apply_initrd_into_p1(p1_orig, fat, orig_initrd, orig_initrd + b"\x00" * 65536)

    def test_instance_lock_prevents_two_concurrent_sessions(self):
        p1 = b"\x11" * (64 * 1024)
        data_root = self.root / "shared_data"
        m1 = ServiceManager(
            data_root=data_root,
            read_only=True,
            session_factory=lambda: FakeCameraSession(p1),
            sleep_guard=SleepGuard(enabled=False),
            sleep=lambda _: None,
        )
        m2 = ServiceManager(
            data_root=data_root,
            read_only=True,
            session_factory=lambda: FakeCameraSession(p1),
            sleep_guard=SleepGuard(enabled=False),
            sleep=lambda _: None,
        )
        m1.enter_service()
        try:
            with self.assertRaises(InstanceLockError):
                m2.enter_service()
        finally:
            m1.shutdown()

        # Once m1 releases the lock, m2 can enter cleanly.
        m2.enter_service()
        m2.shutdown()

    def test_outcome_unknown_latch_persists_across_new_process_and_cli_skips_recover_usb(self):
        p1_orig = b"\x11" * (300 * 1024)
        p1_cand = b"\x11" * 1024 + b"\x22" * 64 + b"\x11" * (300 * 1024 - 1088)
        inspect_fn = _fake_inspect_factory(p1_orig, p1_cand)
        plan_fn = _fake_plan_factory(p1_orig, p1_cand, inspect_fn)
        data_root = self.root / "persist_latch"

        recover_called = {"count": 0}

        class SpyManager(ServiceManager):
            def recover_usb(self, **kw):
                recover_called["count"] += 1
                return super().recover_usb(**kw)

        # Process 1 hits USB disconnect during OP_P1_COMMIT via CLI
        def make_proc1(*, read_only=False, dry_run=False):
            return SpyManager(
                data_root=data_root,
                read_only=read_only,
                dry_run=dry_run,
                session_factory=lambda: FakeCameraSession(p1_orig, disconnect_on_op=OP_P1_COMMIT),
                inspect_p1_fn=inspect_fn,
                plan_bypass_fn=plan_fn,
                sleep_guard=SleepGuard(enabled=False),
                sleep=lambda _: None,
            )

        with self.assertRaises(CommitOutcomeUnknownError):
            cli_main(["patch-p1"], manager_factory=make_proc1)

        # CRITICAL: CLI must NOT send recover_usb / SenserAuth.stop when outcome_unknown is latched!
        self.assertEqual(recover_called["count"], 0)
        self.assertTrue((data_root / "outcome_unknown.lock.json").is_file())

        # Process 2 (fresh ServiceManager) must still refuse writes until read-only inspect runs!
        m2 = ServiceManager(
            data_root=data_root,
            session_factory=lambda: FakeCameraSession(p1_orig),
            inspect_p1_fn=inspect_fn,
            plan_bypass_fn=plan_fn,
            sleep_guard=SleepGuard(enabled=False),
            sleep=lambda _: None,
        )
        self.assertIsNotNone(m2.outcome_unknown)
        m2.enter_service()
        with self.assertRaises(OutcomeUnknownLatchError):
            m2.patch_p1()
        with self.assertRaises(OutcomeUnknownLatchError):
            m2.set_version("6.00")

        # Read-only inspect resolves and clears the persistent latch on disk.
        m2.inspect_camera(read_p1=True)
        self.assertIsNone(m2.outcome_unknown)
        self.assertFalse((data_root / "outcome_unknown.lock.json").exists())
        m2.shutdown()

    def test_low_disk_space_blocks_backup_and_patch_before_writing(self):
        p1 = b"\x11" * (64 * 1024)
        tiny_disk = lambda _path: _DiskUsage(total=100 * 1024 * 1024, used=95 * 1024 * 1024, free=5 * 1024 * 1024)
        mgr = ServiceManager(
            data_root=self.root / "low_disk",
            session_factory=lambda: FakeCameraSession(p1),
            disk_usage_fn=tiny_disk,
            sleep_guard=SleepGuard(enabled=False),
            sleep=lambda _: None,
        )
        mgr.enter_service()
        with self.assertRaises(DiskSpaceError):
            mgr.backup_partitions(["cnflasha1"])
        with self.assertRaises(DiskSpaceError):
            mgr.patch_p1()
        mgr.shutdown()

    def test_read_normal_identity_retries_transient_empty_langids(self):
        now = {"t": 0.0}
        calls = {"n": 0}
        dev = MockUsbDevice(pid=NORMAL_PID, product="ILCE-7M4", serial="US_BODY_123")

        class FlakyUtil(MockUsbUtil):
            def get_langids(self, d):
                calls["n"] += 1
                return () if calls["n"] < 3 else (0x0409,)

        def fake_sleep(dt):
            now["t"] += dt

        sess = MacCameraSession(
            usb_util_mod=FlakyUtil(),
            usb_core_mod=object(),
            backend=object(),
            sleep=fake_sleep,
            clock=lambda: now["t"],
        )
        identity = sess._read_normal_identity(dev, timeout_s=4.0)
        self.assertEqual(identity["model"], "ILCE-7M4")
        self.assertEqual(calls["n"], 3)

    def test_ipc_cleans_up_socket_file_and_precreates_err_log_on_failure(self):
        run_dir = self.root / "ipc_cleanup"
        seen_sock = {}

        def spawn_fail(sock_path, err_log):
            seen_sock["path"] = sock_path
            self.assertTrue(err_log.exists())
            err_log.write_text("boom\n", encoding="utf-8")

        with self.assertRaises(ServiceHostStartupError):
            launch_service_host_over_socket(run_dir, spawn_fn=spawn_fail, connect_timeout=0.2)
        self.assertFalse(seen_sock["path"].exists())

    def test_find_mounted_camera_sd_cards_auto_discovery_skips_pmhome(self):
        ioreg = make_ioreg_plist([{"pid": NORMAL_PID, "bsd_disks": ["disk5", "disk6"]}])
        plists = {
            "/dev/disk5": plistlib.dumps(
                {
                    "AllDisksAndPartitions": [
                        {
                            "DeviceIdentifier": "disk5",
                            "Partitions": [{"DeviceIdentifier": "disk5s1", "MountPoint": "/Volumes/Blue 256"}],
                        }
                    ]
                }
            ),
            "/dev/disk6": plistlib.dumps(
                {
                    "AllDisksAndPartitions": [
                        {
                            "DeviceIdentifier": "disk6",
                            "Partitions": [{"DeviceIdentifier": "disk6s1", "MountPoint": "/Volumes/PMHOME"}],
                        }
                    ]
                }
            ),
        }

        def fake_diskutil(cmd, **_kw):
            class _Done:
                returncode = 0
                stdout = plists[cmd[-1]]

            return _Done()

        cards = find_mounted_camera_sd_cards(fetcher=lambda: ioreg, run_cmd=fake_diskutil)
        self.assertEqual(cards, [Path("/Volumes/Blue 256")])

    def test_find_mounted_camera_sd_cards_auto_mounts_unmounted_sd_readonly(self):
        ioreg = make_ioreg_plist([{"pid": NORMAL_PID, "bsd_disks": ["disk5", "disk6"]}])
        state = {"mounted": False, "mount_cmds": []}

        def fake_diskutil(cmd, **_kw):
            class _Done:
                returncode = 0
                stdout = b""

            if "mount" in cmd and "readOnly" in cmd:
                state["mount_cmds"].append(cmd)
                state["mounted"] = True
                return _Done()
            if cmd[-1] == "/dev/disk5":
                part = {"DeviceIdentifier": "disk5s1", "VolumeName": "Blue 256"}
                if state["mounted"]:
                    part["MountPoint"] = "/Volumes/Blue 256"
                _Done.stdout = plistlib.dumps({"AllDisksAndPartitions": [{"DeviceIdentifier": "disk5", "Partitions": [part]}]})
                return _Done()
            _Done.stdout = plistlib.dumps(
                {"AllDisksAndPartitions": [{"DeviceIdentifier": "disk6", "Partitions": [{"DeviceIdentifier": "disk6s1", "VolumeName": "PMHOME"}]}]}
            )
            return _Done()

        cards = find_mounted_camera_sd_cards(fetcher=lambda: ioreg, run_cmd=fake_diskutil)
        self.assertEqual(cards, [Path("/Volumes/Blue 256")])
        self.assertEqual(len(state["mount_cmds"]), 1)
        self.assertIn("readOnly", state["mount_cmds"][0])


if __name__ == "__main__":
    unittest.main(verbosity=2)
