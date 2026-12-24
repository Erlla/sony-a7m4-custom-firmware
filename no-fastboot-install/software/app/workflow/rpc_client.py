"""Host-side streaming RPC client for the precompiled AArch64 M4 camera worker.

Patches the single 128-byte M4BT0001 BootConfig slot inside libJit_template.so
in memory (zero runtime compiler) and multiplexes all operations over one
persistent worker instance within a single Senser/Jiritsu session.
"""
from __future__ import annotations

import hashlib
import io
import os
import secrets
import struct
import time
from pathlib import Path

from diagnostics import describe, secondary
from local_json import atomic
from product_integrity import pinned
from version_bcd import decode_bcd, encode_bcd, to_hex

ROOT = Path(__file__).resolve().parents[2]
TEMPLATE_REL = "app/rpc_worker/libJit_template.so"
TEMPLATE_PATH = ROOT / TEMPLATE_REL

BOOT_CFG_MAGIC = b"M4BT0001"
LAUNCH_MAGIC = b"M4LN0001"
READY_MAGIC = b"M4RD0001"
REQ_MAGIC = b"M4RQ0001"
REQ_END_MAGIC = b"M4END001"
RESP_MAGIC = b"M4RS0001"
PROG_MAGIC = b"M4PR0001"

LIB_PATH = "/tmp/jiritsu/libJit.so"
MISSING_STATUS = 0x10000006
MAX_JIRITSU_UPLOAD = 65520
READ_CHUNK = 256 * 1024

OP_PING = 1
OP_LIST_PARTITIONS = 2
OP_READ_BLOCK = 3
OP_HASH_BLOCK = 4
OP_WRITE_DAT4 = 6
OP_P1_COMMIT = 7
OP_DUMP_TO_SD = 8
OP_EXIT = 99

BOOT_CFG_STRUCT = struct.Struct("<8s16s56s36s12s")
LAUNCH_STRUCT = struct.Struct("<8s16s10q")
READY_STRUCT = struct.Struct("<8s16s7q2sBB4sQ")
REQ_STRUCT = struct.Struct("<8s16sIIQQ64s32s32s32sQ32s8s")
RESP_STRUCT = struct.Struct("<8s16sIIqQQqqqQ32s32s40s")
PROG_STRUCT = struct.Struct("<8sIIQQqQ")
ROW_STRUCT = struct.Struct("<QQ32s32s")

assert BOOT_CFG_STRUCT.size == 128
assert LAUNCH_STRUCT.size == 104
assert READY_STRUCT.size == 96
assert REQ_STRUCT.size == 256
assert RESP_STRUCT.size == 192
assert PROG_STRUCT.size == 48
assert ROW_STRUCT.size == 80


class RpcProtocolError(RuntimeError):
    pass


def _find_single_magic(haystack: bytes, needle: bytes) -> int:
    first = haystack.find(needle)
    if first < 0:
        raise ValueError(f"模板 libJit_template.so 缺少 {needle!r} 配置槽位")
    if haystack.find(needle, first + 1) >= 0:
        raise ValueError(f"模板 libJit_template.so 存在多个 {needle!r} 配置槽位")
    return first


def patch_bootstrap_template(
    template_bytes: bytes,
    nonce: bytes,
    job_dir: str,
    idle_timeout_sec: int = 600,
) -> bytes:
    if len(nonce) != 16 or not any(nonce):
        raise ValueError("无效的 16 字节随机 nonce")
    if not job_dir.startswith("/tmp_wbshd/") or len(job_dir.encode("ascii")) >= 56:
        raise ValueError("无效的 job_dir 路径: " + repr(job_dir))
    if not (1 <= int(idle_timeout_sec) <= 3600):
        raise ValueError("空闲超时需在 1..3600 秒之间")
    nonce_hex = nonce.hex()
    timeout_str = str(int(idle_timeout_sec))
    slot_offset = _find_single_magic(template_bytes, BOOT_CFG_MAGIC)
    slot = BOOT_CFG_STRUCT.pack(
        BOOT_CFG_MAGIC,
        nonce,
        job_dir.encode("ascii").ljust(56, b"\x00"),
        nonce_hex.encode("ascii").ljust(36, b"\x00"),
        timeout_str.encode("ascii").ljust(12, b"\x00"),
    )
    out = bytearray(template_bytes)
    out[slot_offset:slot_offset + 128] = slot
    return bytes(out)


def is_own_stale_library(raw: bytes) -> bool:
    if not isinstance(raw, (bytes, bytearray)):
        return False
    if len(raw) < 128 or len(raw) > MAX_JIRITSU_UPLOAD:
        return False
    if raw[:4] != b"\x7fELF":
        return False
    try:
        return _find_single_magic(bytes(raw), BOOT_CFG_MAGIC) >= 0
    except ValueError:
        return False


def encode_rpc_req(
    nonce: bytes,
    seq: int,
    op: int,
    offset: int = 0,
    length: int = 0,
    target: str = "",
    sha_a: bytes = b"",
    sha_b: bytes = b"",
    sha_c: bytes = b"",
    flags: int = 0,
) -> bytes:
    if len(nonce) != 16:
        raise ValueError("nonce 长度必须为 16 字节")
    tgt_b = target.encode("ascii")
    if len(tgt_b) >= 64:
        raise ValueError("RPC target 过长: " + target)
    return REQ_STRUCT.pack(
        REQ_MAGIC,
        nonce,
        seq,
        op,
        offset,
        length,
        tgt_b.ljust(64, b"\x00"),
        sha_a[:32].ljust(32, b"\x00"),
        sha_b[:32].ljust(32, b"\x00"),
        sha_c[:32].ljust(32, b"\x00"),
        flags,
        b"\x00" * 32,
        REQ_END_MAGIC,
    )


def decode_rpc_resp(raw: bytes, expected_nonce: bytes) -> dict | None:
    if len(raw) != RESP_STRUCT.size:
        return None
    magic, nonce, seq, op, error, data_len, total_size, extra1, extra2, rollback, flags, sha_a, sha_b, _ = RESP_STRUCT.unpack(raw)
    if magic != RESP_MAGIC or nonce != expected_nonce:
        return None
    return dict(
        seq=seq,
        op=op,
        error=error,
        data_len=data_len,
        total_size=total_size,
        extra1=extra1,
        extra2=extra2,
        rollback=rollback,
        flags=flags,
        sha_a=sha_a,
        sha_b=sha_b,
    )


def describe_partition(name: str, mount_point: str | None) -> str:
    known = {
        "cnflasha1": "p1 更新器引导分区 (initrd / 校验器)",
        "nflasha1": "p1 更新器引导分区 (initrd / 校验器)",
        "nflasha2": "p2 机身设置与版本号 (/setting/updater/dat4)",
        "nflasha3": "p3 AP 内核与系统镜像 (/system)",
        "nflasha7": "p7 初始根文件系统",
        "nflasha8": "p8 CP 协处理器固件 (/cp)",
        "nflasha10": "p10 临时/配置区 (/tmp, /etc, /var)",
        "nflasha11": "p11 运行日志分区 (/log)",
        "nflasha12": "p12 证书与 LUT 分区 (/cert)",
        "nflasha15": "p15 主根文件系统 (/usr, appFw.so)",
        "nflasha18": "p18 镜头数据分区 (/lens)",
        "nflashaB0": "eMMC 硬件引导分区 Boot0",
        "nflashaB1": "eMMC 硬件引导分区 Boot1",
        "nflasha": "整片 eMMC 用户区（约 1.82 GiB）",
    }
    label = known.get(name) or known.get(name.removeprefix("c"))  # a running camera lists nflashaN as cnflashaN
    return label or (f"挂载点 {mount_point}" if mount_point else "eMMC 分区")


def parse_partition_manifest(text: str) -> list[dict]:
    parts = text.split("===MOUNTINFO===")
    part_lines = parts[0].splitlines() if parts else []
    mount_lines = parts[1].splitlines() if len(parts) > 1 else []

    mount_map: dict[str, tuple[str, bool]] = {}
    for line in mount_lines:
        cols = line.strip().split()
        if len(cols) >= 6:
            dev_no = cols[2]
            mp = cols[4]
            rw = "rw" in cols[5].split(",")
            mount_map[dev_no] = (mp, rw)

    result = []
    for line in part_lines:
        cols = line.strip().split()
        if len(cols) == 4 and cols[0].isdigit() and cols[1].isdigit() and cols[2].isdigit():
            major, minor, blocks_kb, name = int(cols[0]), int(cols[1]), int(cols[2]), cols[3]
            if name.startswith(("nflasha", "cnflasha")):
                mp, rw = mount_map.get(f"{major}:{minor}", (None, False))
                result.append(
                    dict(
                        name=name,
                        major=major,
                        minor=minor,
                        size_bytes=blocks_kb * 1024,
                        mount_point=mp,
                        mount_rw=rw,
                        description=describe_partition(name, mp),
                    )
                )
    return result


def resolve_partitions(names: list[str], listed: list[dict]) -> list[str]:
    """Names as the running camera lists them.

    Sony's start script makes /dev/nflashaN a link to /dev/cnflashaN, and the worker refuses links (-40).
    The reverse is refused, because a listed nflashaN would be a device this tool has not been checked with.
    """
    present = {row["name"] for row in listed}
    found = [name if name in present or f"c{name}" not in present else f"c{name}" for name in names]
    missing = [name for name in found if name not in present]
    if missing:
        raise ValueError(f"相机的分区列表中没有 {', '.join(missing)}，尚未开始备份；请刷新分区列表后按实际名称选择")
    return found


class WorkerClient:
    """Single-session persistent RPC client over an open ResearchSession."""

    def __init__(self, session, nonce: bytes, job_dir: str, initial_status: dict, *, sleep=time.sleep, clock=time.monotonic):
        self.session = session
        self.nonce = nonce
        self.job_dir = job_dir
        self.initial_status = initial_status
        self._sleep = sleep
        self._clock = clock
        self._seq = 1
        self._closed = False

    @staticmethod
    def _to_jiritsu_path(abs_path: str) -> str:
        if abs_path.startswith("/tmp/jiritsu/"):
            return abs_path
        return "/tmp/jiritsu/../.." + abs_path

    @classmethod
    def _read_file(cls, session, abs_path: str, max_bytes: int, *, missing_ok: bool = True) -> bytes | None:
        session._select(cls._to_jiritsu_path(abs_path))
        try:
            data = session._read_selected(max_bytes)
            if len(data) > max_bytes:
                raise RpcProtocolError(f"相机返回超长数据: {abs_path} ({len(data)} > {max_bytes})")
            return data
        except Exception as error:
            if missing_ok and getattr(error, "status", None) == MISSING_STATUS:
                return None
            raise

    @classmethod
    def _write_file(cls, session, abs_path: str, data: bytes) -> None:
        if not (0 < len(data) <= MAX_JIRITSU_UPLOAD):
            raise ValueError(f"Jiritsu 单次写入超出上限: {len(data)}")
        session._select(cls._to_jiritsu_path(abs_path))
        ack = session._jiritsu(16, b"\x00\xff\x00" + data)
        if ack != b"":
            raise RpcProtocolError("Jiritsu 写入应答异常")

    @classmethod
    def _delete_file(cls, session, abs_path: str) -> None:
        session._select(cls._to_jiritsu_path(abs_path))
        session._jiritsu(18, b"\x00\xff")

    @classmethod
    def _poll_file(cls, session, abs_path: str, expected_size: int, timeout_s: float, *, sleep, clock) -> bytes:
        deadline = clock() + timeout_s
        while clock() < deadline:
            data = cls._read_file(session, abs_path, expected_size + 64, missing_ok=True)
            if data is not None:
                if len(data) != expected_size:
                    raise RpcProtocolError(f"相机状态文件长度不符: {abs_path} ({len(data)} != {expected_size})")
                return data
            sleep(0.06)
        raise TimeoutError(f"等待相机状态文件超时: {abs_path}")

    @classmethod
    def load_verified_template(cls, template_path: Path | None = None) -> bytes:
        path = Path(template_path) if template_path is not None else TEMPLATE_PATH
        raw = path.read_bytes()
        if template_path is None:
            expected = pinned(TEMPLATE_REL)
            actual = hashlib.sha256(raw).hexdigest()
            if actual != expected:
                raise ValueError("预编译相机工作器模板校验失败: " + TEMPLATE_REL)
        return raw

    @classmethod
    def bootstrap(
        cls,
        session,
        template_bytes: bytes | None = None,
        *,
        on_log=None,
        idle_timeout_sec: int = 600,
        sleep=time.sleep,
        clock=time.monotonic,
    ) -> "WorkerClient":
        log = on_log or (lambda msg: print(msg, flush=True))
        if template_bytes is None:
            template_bytes = cls.load_verified_template()

        if cls._read_file(session, "/tmp/jbusy", 64, missing_ok=True) is not None:
            raise RuntimeError("检测到 /tmp/jbusy 存在，相机当前繁忙，拒绝加载工作器")

        existing = cls._read_file(session, LIB_PATH, MAX_JIRITSU_UPLOAD, missing_ok=True)
        if existing is not None:
            if is_own_stale_library(existing):
                log(f"检测到上次残留的本工具 libJit.so（{len(existing)} B），正在安全清理…")
                cls._delete_file(session, LIB_PATH)
                if cls._read_file(session, LIB_PATH, 64, missing_ok=True) is not None:
                    raise RuntimeError("清理残留 /tmp/jiritsu/libJit.so 失败，请重启相机后重试")
            else:
                raise RuntimeError("检测到非本工具的残留 /tmp/jiritsu/libJit.so，拒绝覆盖，请重启相机后重试")

        nonce = secrets.token_bytes(16)
        job_dir = "/tmp_wbshd/m4rpc_" + nonce.hex()
        patched = patch_bootstrap_template(template_bytes, nonce, job_dir, idle_timeout_sec)

        log(f"正在上传预编译相机工作器（{len(patched)} B，免编译直启）…")
        cls._write_file(session, LIB_PATH, patched)

        launch_raw = cls._poll_file(session, f"{job_dir}/launch", LAUNCH_STRUCT.size, 20.0, sleep=sleep, clock=clock)
        l_magic, l_nonce, l_ver, l_phase, l_err, l_euid, l_loader_pid, l_cleanup, l_child, l_waited, l_wstat, l_fs = LAUNCH_STRUCT.unpack(launch_raw)
        if l_magic != LAUNCH_MAGIC or l_nonce != nonce:
            raise RpcProtocolError("launch 记录身份不匹配")
        if not (l_ver == 1 and l_phase == 3 and l_err == 0 and l_euid == 0 and l_cleanup == 0):
            raise RpcProtocolError(f"相机工作器引导失败 (phase={l_phase}, err={l_err}, euid={l_euid}, cleanup={l_cleanup})")

        ready_raw = cls._poll_file(session, f"{job_dir}/ready", READY_STRUCT.size, 20.0, sleep=sleep, clock=clock)
        r_magic, r_nonce, r_ver, r_err, r_euid, r_pid, r_ppid, r_loader_pid, r_fs, r_dat4, r_dat4_ok, r_p1_mnt, _, r_p1_bytes = READY_STRUCT.unpack(ready_raw)
        if r_magic != READY_MAGIC or r_nonce != nonce:
            raise RpcProtocolError("ready 记录身份不匹配")
        if not (r_ver == 1 and r_err == 0 and r_euid == 0 and r_ppid == 1 and r_loader_pid == l_loader_pid):
            raise RpcProtocolError(f"相机工作器就绪校验失败 (err={r_err}, euid={r_euid}, ppid={r_ppid})")

        dat4_ver = decode_bcd(r_dat4) if r_dat4_ok else None
        status = dict(
            euid=r_euid,
            worker_pid=r_pid,
            loader_pid=r_loader_pid,
            tmpfs_avail_bytes=r_fs,
            dat4_version=dat4_ver,
            dat4_hex=to_hex(r_dat4) if r_dat4_ok else None,
            p1_mounted=bool(r_p1_mnt),
            p1_bytes=r_p1_bytes,
            job_dir=job_dir,
            nonce=nonce.hex(),
        )
        log(f"相机工作器就绪（PID={r_pid}，当前报告版本={dat4_ver or '未知'}，tmpfs 可用 {r_fs // (1024 * 1024)} MiB）。")
        return cls(session, nonce, job_dir, status, sleep=sleep, clock=clock)

    def _call(
        self,
        op: int,
        *,
        offset: int = 0,
        length: int = 0,
        target: str = "",
        sha_a: bytes = b"",
        sha_b: bytes = b"",
        sha_c: bytes = b"",
        flags: int = 0,
        timeout_s: float = 60.0,
        on_progress_poll=None,
    ) -> dict:
        if self._closed:
            raise RuntimeError("WorkerClient 已关闭")
        seq = self._seq
        self._seq += 1
        req_buf = encode_rpc_req(self.nonce, seq, op, offset, length, target, sha_a, sha_b, sha_c, flags)
        self._write_file(self.session, f"{self.job_dir}/req", req_buf)

        deadline = self._clock() + timeout_s
        while self._clock() < deadline:
            raw = self._read_file(self.session, f"{self.job_dir}/resp", RESP_STRUCT.size + 16, missing_ok=True)
            if raw is not None:
                resp = decode_rpc_resp(raw, self.nonce)
                if resp is not None:
                    if resp["seq"] == seq:
                        return resp
                    if resp["seq"] == 0:
                        raise RpcProtocolError(f"相机工作器拒绝了不完整的 RPC 请求 (op={op}, seq={seq}, errno={resp['error']})")
            if on_progress_poll is not None:
                try:
                    pr_raw = self._read_file(self.session, f"{self.job_dir}/progress", PROG_STRUCT.size + 16, missing_ok=True)
                except Exception:
                    pr_raw = None
                if pr_raw is not None and len(pr_raw) == PROG_STRUCT.size:
                    pm, p_seq, p_stage, p_done, p_total, p_err, _ = PROG_STRUCT.unpack(pr_raw)
                    if pm == PROG_MAGIC and p_seq == seq:
                        on_progress_poll(p_done, p_total, p_stage, p_err)
                self._sleep(0.25)
            else:
                self._sleep(0.03)
        raise TimeoutError(f"RPC 命令超时 (op={op}, seq={seq})")

    def ping(self) -> dict:
        r = self._call(OP_PING)
        if r["error"] != 0:
            raise RpcProtocolError(f"OP_PING 失败 (errno={r['error']})")
        dat4_ok = bool(r["flags"] & 1)
        d4 = r["sha_a"][:2]
        return dict(
            euid=r["extra2"],
            worker_pid=self.initial_status["worker_pid"],
            tmpfs_avail_bytes=r["extra1"],
            dat4_version=decode_bcd(d4) if dat4_ok else None,
            dat4_hex=to_hex(d4) if dat4_ok else None,
            p1_mounted=(r["flags"] & 2) == 0,
            p1_bytes=r["total_size"],
        )

    def list_partitions(self) -> list[dict]:
        r = self._call(OP_LIST_PARTITIONS)
        if r["error"] != 0:
            raise RpcProtocolError(f"读取分区列表失败 (errno={r['error']})")
        data = self._read_file(self.session, f"{self.job_dir}/out.bin", r["data_len"] + 64, missing_ok=False)
        if hashlib.sha256(data).digest() != r["sha_a"]:
            raise RpcProtocolError("分区列表输出 SHA-256 校验失败")
        return parse_partition_manifest(data.decode("utf-8", errors="replace"))

    def read_partition_to_stream(self, partition_name: str, stream, *, on_progress=None) -> dict:
        digest = hashlib.sha256()
        offset = 0
        total = -1
        chunks = 0
        while total < 0 or offset < total:
            r = self._call(OP_READ_BLOCK, offset=offset, length=READ_CHUNK, target=partition_name)
            if r["error"] != 0:
                raise RpcProtocolError(f"流式读取分区 {partition_name} @ {offset} 失败 (errno={r['error']})")
            if total < 0:
                total = r["total_size"]
            chunk = self._read_file(self.session, f"{self.job_dir}/out.bin", r["data_len"] + 64, missing_ok=False)
            if len(chunk) != r["data_len"]:
                raise RpcProtocolError(f"数据块长度不符 ({len(chunk)} != {r['data_len']})")
            if hashlib.sha256(chunk).digest() != r["sha_a"]:
                raise RpcProtocolError(f"数据块 SHA-256 校验失败 @ {offset}")
            stream.write(chunk)
            digest.update(chunk)
            offset += len(chunk)
            chunks += 1
            if on_progress is not None:
                on_progress(offset, total, chunks)
        stream.flush()
        host_sha = digest.digest()
        hr = self._call(OP_HASH_BLOCK, target=partition_name, timeout_s=120.0)
        if hr["error"] != 0:
            raise RpcProtocolError(f"相机端整分区 SHA-256 校验失败 (errno={hr['error']})")
        if host_sha != hr["sha_a"]:
            raise RpcProtocolError("主机读回 SHA-256 与相机实时整分区哈希不一致，已拒绝该镜像")
        return dict(
            partition=partition_name,
            bytes=total,
            chunks=chunks,
            sha256=host_sha.hex(),
            camera_hash_matched=True,
        )

    def read_partition_bytes(self, partition_name: str, *, on_progress=None) -> tuple[bytes, dict]:
        buf = io.BytesIO()
        receipt = self.read_partition_to_stream(partition_name, buf, on_progress=on_progress)
        return buf.getvalue(), receipt

    def write_dat4(self, expected_current: str, target_version: str) -> dict:
        old_b = encode_bcd(expected_current)
        new_b = encode_bcd(target_version)
        r = self._call(OP_WRITE_DAT4, sha_a=old_b + new_b)
        if r["error"] == -84:
            actual_hex = to_hex(r["sha_a"][:2])
            raise RuntimeError(f"相机当前 dat4 版本与预期（{expected_current}）不符（实测字节 {actual_hex}），已拒绝写入")
        if r["error"] == -19:
            raise RuntimeError("相机没有在 /setting 挂载设置分区（/dev/nflasha2），版本号没有修改")
        if r["error"] != 0:
            raise RpcProtocolError(f"修改 /setting/updater/dat4 失败 (errno={r['error']})")
        rb_version = decode_bcd(r["sha_a"][2:4])
        if rb_version != target_version:
            raise RpcProtocolError(f"dat4 写后回读版本（{rb_version}）与目标（{target_version}）不符")
        return dict(
            old_version=expected_current,
            new_version=rb_version,
            no_change=(r["flags"] == 1),
            verified=(r["flags"] in (1, 2)),
        )

    def commit_p1_windows(
        self,
        original_p1: bytes,
        candidate_p1: bytes,
        windows: list[dict],
        *,
        evidence_dir: Path | None = None,
        on_progress=None,
    ) -> dict:
        if not windows:
            raise ValueError("无差异窗口需要提交")
        table_buf = bytearray()
        stage_bytes = 0
        total_w = len(windows)

        # Camera-side OP_P1_COMMIT verifies table SHA-256 and every window's
        # before_sha & after_sha BEFORE opening /dev/cnflasha1, eliminating
        # redundant per-window USB readback round-trips without losing safety.
        for idx, w in enumerate(windows):
            bef = w["before_bytes"]
            aft = w["after_bytes"]
            b_sha = w["before_sha256"]
            a_sha = w["after_sha256"]
            table_buf.extend(ROW_STRUCT.pack(w["offset"], w["length"], b_sha, a_sha))
            pkt = bef + aft
            stage_bytes += len(pkt)
            self._write_file(self.session, f"{self.job_dir}/w{idx:04d}", pkt)
            if on_progress is not None:
                on_progress("staging", idx + 1, total_w)

        table_bytes = bytes(table_buf)
        self._write_file(self.session, f"{self.job_dir}/p1_table", table_bytes)

        table_sha = hashlib.sha256(table_bytes).digest()
        before_sha = hashlib.sha256(original_p1).digest()
        after_sha = hashlib.sha256(candidate_p1).digest()

        if evidence_dir is not None:
            atomic(
                Path(evidence_dir) / "commit_intent.json",
                dict(
                    schema="m4-rpc-p1-commit-intent/1",
                    nonce=self.nonce.hex(),
                    job_dir=self.job_dir,
                    windows=total_w,
                    stage_bytes=stage_bytes,
                    table_sha256=table_sha.hex(),
                    before_sha256=before_sha.hex(),
                    after_sha256=after_sha.hex(),
                    automatic_retry=False,
                ),
            )

        if on_progress is not None:
            on_progress("committing", total_w, total_w)

        r = self._call(
            OP_P1_COMMIT,
            offset=total_w,
            length=stage_bytes,
            sha_a=table_sha,
            sha_b=before_sha,
            sha_c=after_sha,
            timeout_s=180.0,
        )
        if r["error"] != 0:
            rb_msg = {
                1: "已自动逆序回滚并核对回原分区哈希",
                2: "警告：自动回滚未完全确认，请勿断电并立即核查日志",
            }.get(r["rollback"], "尚未执行物理写入")
            raise RpcProtocolError(f"p1 事务提交失败 (errno={r['error']}，{rb_msg})")
        if r["rollback"] != 0 or not (r["flags"] & 8) or r["sha_b"] != after_sha:
            raise RpcProtocolError("相机写后整分区哈希或提交状态未通过核对")
        return dict(
            before_sha256=r["sha_a"].hex(),
            after_sha256=r["sha_b"].hex(),
            write_calls=r["extra1"],
            write_bytes=r["extra2"],
            rollback=r["rollback"],
            flags=r["flags"],
        )

    def dump_partition_to_sd(self, partition_name: str, *, on_progress=None) -> dict:
        r = self._call(
            OP_DUMP_TO_SD,
            target=partition_name,
            timeout_s=900.0,
            on_progress_poll=on_progress,
        )
        if r["error"] != 0:
            diag = ""
            if 1 <= r["data_len"] <= 2048:
                try:
                    raw = self._read_file(self.session, f"{self.job_dir}/out.bin", r["data_len"] + 32, missing_ok=True)
                    if raw:
                        diag = f" [探测详情: {raw.decode('utf-8', errors='replace').strip()}]"
                except Exception:
                    pass
            if r["flags"] & 0x10:
                raise RuntimeError("检测到 exFAT 存储卡，相机 Linux 内核仅原生支持挂载 FAT32（vfat）；请换 FAT32 卡或改用「经 USB 备份到电脑」" + diag)
            if r["error"] == -19:
                raise RuntimeError("未检测到可写 SD/CFexpress 卡（请确认已插卡且未锁定写保护）" + diag)
            if r["error"] == -28:
                raise RuntimeError(f"相机存储卡剩余空间不足，无法备份 {partition_name}" + diag)
            if r["error"] == -30:
                raise RuntimeError("相机存储卡处于只读状态，请检查写保护开关" + diag)
            raise RpcProtocolError(f"SD 卡直写备份 {partition_name} 失败 (errno={r['error']})" + diag)

        sd_path = f"SD:/A7IV_BACKUP/{partition_name}.bin"
        if 1 <= r["data_len"] <= 512:
            raw = self._read_file(self.session, f"{self.job_dir}/out.bin", r["data_len"] + 32, missing_ok=True)
            if raw:
                sd_path = raw.decode("utf-8", errors="replace").strip()
        return dict(
            partition=partition_name,
            sd_path=sd_path,
            bytes=r["total_size"],
            sha256=r["sha_a"].hex(),
            mounted_temporarily=(r["flags"] == 2),
        )

    def close(self) -> None:
        if self._closed:
            return
        try:
            if getattr(self.session, "wire", None) is None or self.session.wire.healthy:
                self._call(OP_EXIT, timeout_s=5.0)
        except Exception:
            pass
        finally:
            self._closed = True

    def __enter__(self):
        return self

    def __exit__(self, exc_type, exc, tb):
        self.close()
        return False
