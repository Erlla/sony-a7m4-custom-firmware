"""Unified single-session RPC workflow & toolbox engine for M4 Camera Tool 1.04.

Replaces the legacy 2-session + runtime Zig + 600s RAM menu window flow with:
  1. Zero-compile precompiled AArch64 RPC worker (libJit_template.so)
  2. Single Senser/Jiritsu session with 256 KiB streaming reads (< 1 MiB tmpfs)
  3. Persistent atomic /setting/updater/dat4 version set (default 6.00)
  4. Verified 4-site p1 signature+version bypass (and safe p1 backup restore)
  5. Automatic post-operation Windows USBSTOR recovery attempt
"""
from __future__ import annotations

import hashlib
import json
import os
import re
import time
import uuid
from datetime import datetime, timezone
from pathlib import Path

from data_paths import data_root
from diagnostics import describe, save_failure
from local_json import atomic
from operation_session import operation_path
from p1_patch_core import P1_BYTES, inspect_p1, plan_bypass, plan_restore
from product_version import VERSION
from rpc_client import WorkerClient, resolve_partitions
from state_io import replace_state
from user_provider import Provider, binding_path, enroll
from version_bcd import encode_bcd, to_hex, version_tuple
import wizard as flow_state

ROOT = Path(__file__).resolve().parents[2]


def utc() -> str:
    return datetime.now(timezone.utc).isoformat()


def file_stamp() -> str:
    return datetime.now().strftime("%Y%m%d_%H%M%S")


def backups_root() -> Path:
    path = data_root(ROOT) / "backups"
    path.mkdir(parents=True, exist_ok=True)
    return path


def emit_progress(done: int, total: int, label: str = "") -> None:
    payload = dict(progress_chunks=int(done), total_chunks=int(total))
    if label:
        payload["progress_label"] = label
    print(json.dumps(payload, ensure_ascii=False), flush=True)


def _provider_body_tag(provider) -> str:
    getter = getattr(provider, "current_body_tag", None)
    if callable(getter):
        raw = str(getter() or "").strip().lower()
        if re.fullmatch(r"[0-9a-f]{8}", raw):
            return f"body_{raw}"
    return "default"


def _body_backup_dir(body_tag: str | None) -> Path:
    root = backups_root()
    if body_tag and body_tag != "default" and re.fullmatch(r"body_[0-9a-f]{8}", body_tag):
        target = root / body_tag
        target.mkdir(parents=True, exist_ok=True)
        return target
    return root


def list_local_backups(body_tag: str | None = None) -> dict:
    root = backups_root()
    p1_files = []
    dat4_files = []
    other_files = []
    candidates: list[tuple[str, Path]] = []
    for p in root.iterdir():
        if p.is_file():
            candidates.append(("默认", p))
        elif p.is_dir() and re.fullmatch(r"body_[0-9a-f]{8}", p.name):
            for child in p.iterdir():
                if child.is_file():
                    candidates.append((p.name, child))
    for body_label, p in sorted(candidates, key=lambda pair: pair[1].stat().st_mtime, reverse=True):
        if p.suffix.lower() == ".sha256":
            continue
        item = dict(
            name=p.name,
            body=body_label,
            path=str(p),
            bytes=p.stat().st_size,
            mtime=datetime.fromtimestamp(p.stat().st_mtime).strftime("%Y-%m-%d %H:%M:%S"),
        )
        if p.name.startswith("dat4_") and p.name.endswith(".orig"):
            try:
                from version_bcd import decode_bcd
                raw = p.read_bytes()
                if len(raw) == 2:
                    item["version"] = decode_bcd(raw)
            except Exception:
                pass
            dat4_files.append(item)
        elif p.suffix.lower() in (".bin", ".img") and ("p1" in p.name.lower() or "cnflasha1" in p.name.lower() or "initrd" in p.name.lower()):
            p1_files.append(item)
        else:
            other_files.append(item)
    # Only an original from the folder of the connected camera; that folder also depends on the USB mode and port.
    default = next((i for i, item in enumerate(p1_files) if item["name"].startswith("p1_orig_") and item["body"] == body_tag), None)
    return dict(root=str(root), p1=p1_files, p1_default=default, dat4=dat4_files, other=other_files)


def _publish_backup(out_file: Path, write) -> dict:
    """Let write(stream) fill .bin.partial. Only a complete file that is on the disk gets the name out_file."""
    partial = out_file.with_suffix(".bin.partial")
    with partial.open("xb") as stream:
        record = write(stream)
        stream.flush()
        os.fsync(stream.fileno())
    replace_state(partial, out_file)
    out_file.with_suffix(".bin.sha256").write_text(f"{record['sha256']}  {out_file.name}\n", encoding="utf-8", newline="\n")
    return record


def _save_p1_backup(raw: bytes, sha_hex: str, prefix: str = "p1_cnflasha1", body_tag: str | None = None) -> Path:
    dest = _body_backup_dir(body_tag) / f"{prefix}_{file_stamp()}_{sha_hex[:8]}.bin"

    def write(stream):
        stream.write(raw)
        return dict(sha256=sha_hex)

    if not dest.exists():
        _publish_backup(dest, write)
    return dest


def save_partition(client: WorkerClient, name: str, folder: Path, on_progress) -> dict:
    """Copy one partition to the PC. The client compares the whole-partition hash before it returns."""
    out_file = folder / f"{name}_{file_stamp()}.bin"
    if out_file.exists():
        raise FileExistsError(f"备份文件已存在，没有覆盖：{out_file}")
    record = _publish_backup(out_file, lambda stream: client.read_partition_to_stream(name, stream, on_progress=on_progress))
    return dict(record, local_path=str(out_file))


def _save_p1_before_patch(raw: bytes, sha_hex: str, body_tag: str | None = None) -> Path:
    """Name the backup after what it holds: only a recognised p1 without any known bypass is called original."""
    try:
        state = inspect_p1(raw)["trust_state"]
        prefix = "p1_orig" if state in ("stock_key_gate", "user_key_gate") else "p1_patched"
    except Exception:
        prefix = "p1_unrecognized"  # kept all the same; the caller inspects again and refuses to write
    return _save_p1_backup(raw, sha_hex, prefix=prefix, body_tag=body_tag)


def _save_dat4_backup(version_str: str, body_tag: str | None = None) -> Path:
    raw = encode_bcd(version_str)
    dest = _body_backup_dir(body_tag) / f"dat4_{version_str}_{file_stamp()}.orig"
    dest.write_bytes(raw)
    return dest


def _ensure_enrolled_and_provider() -> Provider:
    if not binding_path().exists():
        print("首次使用：请确认 Windows 管理员授权窗口。", flush=True)
        enroll()
    provider = Provider()
    provider.check()
    return provider


def _try_auto_restore_usb(provider: Provider, folder: Path) -> dict:
    """Best-effort normal USB restoration after a completed camera session."""
    print("正在自动尝试恢复普通 USB 连接…", flush=True)
    restore_dir = folder / "usb_restore"
    restore_dir.mkdir(parents=True, exist_ok=True)
    try:
        outcome = provider.restore(restore_dir, confirmation=False)
        if outcome == "VERIFIED":
            print("普通 USB 连接已自动恢复。", flush=True)
            return dict(
                normal_usb_restored=True,
                usb_recovery="VERIFIED",
                usb_recovery_message="普通 USB 连接已自动恢复。",
            )
        if outcome == "WINDOWS_RESTART_REQUIRED":
            return dict(
                normal_usb_restored=False,
                usb_recovery="WINDOWS_RESTART_REQUIRED",
                usb_recovery_message="相机补丁已完成；Windows 驱动恢复需要重启电脑后生效，可稍后重启电脑。",
            )
        return dict(
            normal_usb_restored=False,
            usb_recovery=outcome,
            usb_recovery_message="相机操作已完成；如需连接电脑传图，可拔插 USB 后点击“恢复普通 USB”。",
        )
    except Exception as error:
        print("自动恢复普通 USB 未完成（不影响已完成的相机操作）：" + str(error), flush=True)
        return dict(
            normal_usb_restored=False,
            usb_recovery="MANUAL_REQUIRED",
            usb_recovery_message="相机操作已完成；普通 USB 未自动恢复，需要传图时请点击“恢复普通 USB”。",
            usb_recovery_error=str(error),
        )


def _open_rpc_session(provider: Provider, folder: Path, callback, *, template_bytes: bytes | None = None):
    provider.preflight(folder)
    provider.bind(folder)
    with provider.session(folder) as session:
        with WorkerClient.bootstrap(session, template_bytes=template_bytes) as client:
            return callback(client, folder)


def _create_run_folder(kind: str) -> Path:
    folder = operation_path("toolbox") / f"{file_stamp()}_{kind}_{uuid.uuid4().hex[:8]}"
    folder.mkdir(parents=True, exist_ok=False)
    return folder


def _stream_read_p1(client: WorkerClient, label: str = "读取 p1") -> tuple[bytes, dict]:
    total_chunks_est = (P1_BYTES + 262144 - 1) // 262144

    def on_prog(done_b, total_b, chunks):
        tot = max(1, (total_b + 262144 - 1) // 262144) if total_b > 0 else total_chunks_est
        emit_progress(chunks, tot, f"{label} ({done_b / 1048576:.1f}/{total_b / 1048576:.1f} MiB)")

    return client.read_partition_bytes("cnflasha1", on_progress=on_prog)


def run_oneclick(
    ready: bool = True,
    *,
    target_version: str = "6.00",
    auto_restore_usb: bool = True,
    provider_factory=None,
    template_bytes: bytes | None = None,
) -> dict:
    """Single-session one-click preparation:
    Connect -> Read & backup p1 + verify compatibility -> Set dat4 to 6.00 ->
    Apply 4-site p1 bypass -> Independent full readback -> Auto-restore USB.
    """
    from standalone_usb_restore import require_clear
    require_clear()
    if ready is not True:
        raise ValueError("请先确认相机已开机、USB 已连接和电量充足")
    encode_bcd(target_version)

    value = dict(
        schema="m4-user-flow/1",
        flow=uuid.uuid4().hex,
        route="rpc_oneclick",
        phase="PREPARING",
        created_utc=utc(),
        device_started=False,
        target_version=target_version,
        firmware_written=False,
        firmware_write_attempted=False,
        dat4_written=False,
        p1_operation_complete=False,
        ready_for_camera_install=False,
        normal_usb_restored=False,
        automatic_retry=False,
        ui_version=VERSION,
    )
    folder = flow_state.folder(value)
    folder.mkdir(parents=True, exist_ok=False)
    flow_state.save(value, "PREPARING")
    atomic(flow_state.POINTER, dict(flow=value["flow"]))

    try:
        provider = provider_factory() if provider_factory else _ensure_enrolled_and_provider()
        flow_state.save(value, "PATCH_RUNNING", device_started=True)

        def work(client: WorkerClient, run_dir: Path) -> dict:
            body_tag = _provider_body_tag(provider)
            # 1. Read full p1 & check compatibility BEFORE mutating a single byte on camera
            print("步骤 1/4：流式读取并备份完整 p1 分区（25,100,288 B）…", flush=True)
            flow_state.save(value, "READ_STARTING", camera_body_tag=body_tag)
            p1_raw, read_receipt = _stream_read_p1(client, "备份 p1")
            p1_backup = _save_p1_before_patch(p1_raw, read_receipt["sha256"], body_tag)
            print(f"已保存写入前的 p1 备份：{p1_backup.name}（机身 {body_tag}，SHA-256: {read_receipt['sha256'][:12]}…）", flush=True)

            before_info = inspect_p1(p1_raw)
            print(f"更新器兼容性检查通过：{before_info['trust_label']}", flush=True)
            flow_state.save(
                value,
                "PATCH_PREPARING",
                updater_lineage=before_info["lineage"],
                p1_before_state=before_info["trust_state"],
                p1_before_sha256=read_receipt["sha256"],
                p1_backup_path=str(p1_backup),
            )

            # 2. Backup & update /setting/updater/dat4 to 6.00 (if current > target_version)
            print(f"步骤 2/4：核对并修改相机版本号至 {target_version}（/setting/updater/dat4）…", flush=True)
            status = client.ping()
            cur_ver = status.get("dat4_version")
            if not cur_ver:
                raise RuntimeError("未能读取相机当前 /setting/updater/dat4 版本号，已安全中止")
            dat4_backup = _save_dat4_backup(cur_ver, body_tag=body_tag)
            print(f"已保存原始版本号备份：{dat4_backup.name}（机身 {body_tag}，当前版本 {cur_ver}）", flush=True)

            if version_tuple(cur_ver) <= version_tuple(target_version):
                dat4_res = dict(old_version=cur_ver, new_version=cur_ver, no_change=True, verified=True)
                print(f"相机当前版本 {cur_ver} 已不高于 {target_version}，无需修改版本号。", flush=True)
            else:
                dat4_res = client.write_dat4(cur_ver, target_version)
                print(f"版本号修改并回读校验通过：{dat4_res['old_version']} -> {dat4_res['new_version']}。", flush=True)

            flow_state.save(
                value,
                "DAT4_VERIFIED",
                dat4_before=dat4_res["old_version"],
                dat4_after=dat4_res["new_version"],
                dat4_written=not dat4_res["no_change"],
                dat4_backup_path=str(dat4_backup),
            )

            # 3. Build 4-site bypass plan & commit to /dev/cnflasha1 if needed
            print("步骤 3/4：检查并写入 p1 四点免签跨版本放行补丁…", flush=True)
            plan = plan_bypass(p1_raw, run_dir / "p1_plan")
            if plan["no_change"]:
                print("p1 已处于四点免签放行状态，跳过重复写入。", flush=True)
                commit_res = None
                final_sha = read_receipt["sha256"]
                final_info = before_info
                firmware_written = False
            else:
                flow_state.save(
                    value,
                    "WRITE_STARTING",
                    firmware_write_attempted=True,
                    target_sha256=plan["after"]["p1_sha256"],
                    window_count=len(plan["windows"]),
                    changed_bytes=plan["changed_bytes"],
                )
                print(f"正在提交 {len(plan['windows'])} 个差异窗口（变更 {plan['changed_bytes']} B），请勿断电或拔线…", flush=True)

                def on_commit_prog(step, done, total):
                    lbl = "暂存差异窗口" if step == "staging" else "原子提交并全盘校验 p1"
                    emit_progress(done, total, f"{lbl} ({done}/{total})")

                commit_res = client.commit_p1_windows(
                    plan["original_p1"],
                    plan["candidate_p1"],
                    plan["windows"],
                    evidence_dir=run_dir,
                    on_progress=on_commit_prog,
                )
                print(f"p1 事务写入成功（写入 {commit_res['write_bytes']} B，整盘哈希匹配）。", flush=True)

                # 4. Same-session independent full readback verification
                print("步骤 4/4：正在执行同会话独立完整回读校验…", flush=True)
                flow_state.save(value, "READBACK_STARTING", firmware_written=True)
                rb_raw, rb_receipt = _stream_read_p1(client, "独立回读校验")
                if rb_receipt["sha256"] != commit_res["after_sha256"]:
                    raise RuntimeError(
                        f"独立完整回读哈希 ({rb_receipt['sha256']}) 与提交目标 ({commit_res['after_sha256']}) 不符"
                    )
                final_info = inspect_p1(rb_raw)
                if not final_info["bypass_ready"]:
                    raise RuntimeError("独立回读后的 p1 未满足四点免签放行语义")
                final_sha = rb_receipt["sha256"]
                firmware_written = True
                print(f"独立完整回读验证通过：{final_info['trust_label']}。", flush=True)

            return dict(
                camera_body_tag=body_tag,
                dat4=dat4_res,
                dat4_backup=str(dat4_backup),
                p1_backup=str(p1_backup),
                p1_before_state=before_info["trust_state"],
                p1_after_state=final_info["trust_state"],
                p1_after_label=final_info["trust_label"],
                p1_sha256=final_sha,
                firmware_written=firmware_written,
                p1_no_change=plan["no_change"],
                commit=commit_res,
            )

        summary = _open_rpc_session(provider, folder, work, template_bytes=template_bytes)
        usb_state = _try_auto_restore_usb(provider, folder) if auto_restore_usb else dict(
            normal_usb_restored=False, usb_recovery="NOT_REQUESTED", usb_recovery_message="普通 USB 可按需单独恢复。"
        )
        return flow_state.save(
            value,
            "COMPLETE",
            passed=True,
            camera_body_tag=summary["camera_body_tag"],
            p1_operation_complete=True,
            ready_for_camera_install=True,
            firmware_written=summary["firmware_written"],
            p1_no_change=summary["p1_no_change"],
            p1_after_state=summary["p1_after_state"],
            p1_after_label=summary["p1_after_label"],
            p1_sha256=summary["p1_sha256"],
            dat4_version=summary["dat4"]["new_version"],
            dat4_before=summary["dat4"]["old_version"],
            dat4_written=not summary["dat4"]["no_change"],
            p1_backup_path=summary["p1_backup"],
            dat4_backup_path=summary["dat4_backup"],
            **usb_state,
        )
    except BaseException as error:
        from connection_stop import ConnectionStop
        from user_provider import CommunicationNotReady
        if isinstance(error, (ConnectionStop, CommunicationNotReady)) and not value.get("firmware_write_attempted") and not value.get("dat4_written"):
            phase = "WINDOWS_RESTART_REQUIRED" if getattr(error, "reason", None) == "WINDOWS_RESTART_REQUIRED" else "CONNECTION_STOPPED"
        elif not value.get("device_started"):
            phase = "CANCELLED_BEFORE_DEVICE"
        elif value["phase"] in ("PATCH_RUNNING", "READ_STARTING"):
            # Stopped while connecting or reading p1: p1 and dat4 are unchanged, so only the USB connection needs restoring.
            phase = "READ_REJECTED_COMPLETE"
        else:
            phase = "REVIEW_REQUIRED"
        save_failure(lambda p, **f: flow_state.save(value, p, **f), error, phase, failed_stage=value.get("phase", "PREPARING"))
        raise


def run_inspect(
    *,
    read_p1: bool = True,
    auto_restore_usb: bool = True,
    provider_factory=None,
    template_bytes: bytes | None = None,
) -> dict:
    folder = _create_run_folder("inspect")
    provider = provider_factory() if provider_factory else _ensure_enrolled_and_provider()

    def work(client: WorkerClient, _dir: Path) -> dict:
        body_tag = _provider_body_tag(provider)
        status = client.ping()
        parts = client.list_partitions()
        p1_info = None
        p1_backup = None
        if read_p1:
            print("正在流式读取完整 p1 分区以检测更新器状态…", flush=True)
            p1_raw, receipt = _stream_read_p1(client, "读取 p1")
            p1_backup = str(_save_p1_backup(p1_raw, receipt["sha256"], prefix="p1_inspect", body_tag=body_tag))
            p1_info = inspect_p1(p1_raw)
            p1_info.pop("report", None)
        return dict(camera_body_tag=body_tag, worker_status=status, partitions=parts, p1=p1_info, p1_backup=p1_backup)

    data = _open_rpc_session(provider, folder, work, template_bytes=template_bytes)
    usb_state = _try_auto_restore_usb(provider, folder) if auto_restore_usb else {}
    result = dict(schema="m4-toolbox-result/1", action="toolbox-inspect", passed=True, phase="COMPLETE", folder=str(folder), **data, **usb_state)
    atomic(folder / "result.json", result)
    return result


def run_set_version(
    target_version: str,
    *,
    auto_restore_usb: bool = True,
    provider_factory=None,
    template_bytes: bytes | None = None,
) -> dict:
    encode_bcd(target_version)
    folder = _create_run_folder("set_version")
    provider = provider_factory() if provider_factory else _ensure_enrolled_and_provider()

    def work(client: WorkerClient, _dir: Path) -> dict:
        body_tag = _provider_body_tag(provider)
        status = client.ping()
        cur_ver = status.get("dat4_version")
        if not cur_ver:
            raise RuntimeError("未能读取当前 /setting/updater/dat4 版本号")
        backup = _save_dat4_backup(cur_ver, body_tag=body_tag)
        print(f"已保存原始 dat4 备份：{backup.name}（机身 {body_tag}，原版本 {cur_ver}）", flush=True)
        res = client.write_dat4(cur_ver, target_version)
        after = client.ping()
        print(f"版本号更新完成：{res['old_version']} -> {res['new_version']}（请重启相机使显示刷新）。", flush=True)
        return dict(camera_body_tag=body_tag, dat4=res, dat4_backup=str(backup), worker_status=after)

    data = _open_rpc_session(provider, folder, work, template_bytes=template_bytes)
    usb_state = _try_auto_restore_usb(provider, folder) if auto_restore_usb else {}
    result = dict(schema="m4-toolbox-result/1", action="toolbox-set-version", passed=True, phase="COMPLETE", folder=str(folder), **data, **usb_state)
    atomic(folder / "result.json", result)
    return result


def run_patch_p1(
    *,
    auto_restore_usb: bool = True,
    provider_factory=None,
    template_bytes: bytes | None = None,
) -> dict:
    folder = _create_run_folder("patch_p1")
    provider = provider_factory() if provider_factory else _ensure_enrolled_and_provider()

    def work(client: WorkerClient, run_dir: Path) -> dict:
        body_tag = _provider_body_tag(provider)
        p1_raw, receipt = _stream_read_p1(client, "备份 p1")
        backup = _save_p1_before_patch(p1_raw, receipt["sha256"], body_tag)
        plan = plan_bypass(p1_raw, run_dir / "plan")
        if plan["no_change"]:
            print("p1 已处于四点免签放行状态，无需重复写入。", flush=True)
            final = plan["after"]
            final.pop("report", None)
            return dict(camera_body_tag=body_tag, no_change=True, p1_backup=str(backup), p1=final, commit=None)
        commit_res = client.commit_p1_windows(
            plan["original_p1"],
            plan["candidate_p1"],
            plan["windows"],
            evidence_dir=run_dir,
            on_progress=lambda step, d, t: emit_progress(d, t, "暂存窗口" if step == "staging" else "原子提交 p1"),
        )
        rb_raw, rb_receipt = _stream_read_p1(client, "独立回读校验")
        if rb_receipt["sha256"] != commit_res["after_sha256"]:
            raise RuntimeError("独立回读哈希与目标不符")
        final = inspect_p1(rb_raw)
        if not final["bypass_ready"]:
            raise RuntimeError("回读后未达到四点放行状态")
        final.pop("report", None)
        return dict(camera_body_tag=body_tag, no_change=False, p1_backup=str(backup), p1=final, commit=commit_res)

    data = _open_rpc_session(provider, folder, work, template_bytes=template_bytes)
    usb_state = _try_auto_restore_usb(provider, folder) if auto_restore_usb else {}
    result = dict(schema="m4-toolbox-result/1", action="toolbox-patch-p1", passed=True, phase="COMPLETE", folder=str(folder), **data, **usb_state)
    atomic(folder / "result.json", result)
    return result


def run_restore_p1(
    backup_path: Path,
    *,
    auto_restore_usb: bool = True,
    provider_factory=None,
    template_bytes: bytes | None = None,
) -> dict:
    backup_path = Path(backup_path).resolve(strict=True)
    backup_bytes = backup_path.read_bytes()
    folder = _create_run_folder("restore_p1")
    provider = provider_factory() if provider_factory else _ensure_enrolled_and_provider()

    def work(client: WorkerClient, run_dir: Path) -> dict:
        body_tag = _provider_body_tag(provider)
        if backup_path.parent.name.startswith("body_") and body_tag != "default" and backup_path.parent.name != body_tag:
            print(f"提示：所选 p1 备份来自机身 {backup_path.parent.name}，当前连接机身为 {body_tag}（同型号同版本原厂 p1 镜像通常一致，继续按备份校验还原）。", flush=True)
        p1_raw, receipt = _stream_read_p1(client, "备份当前 p1")
        cur_backup = _save_p1_backup(p1_raw, receipt["sha256"], prefix="p1_before_restore", body_tag=body_tag)
        plan = plan_restore(p1_raw, backup_bytes, run_dir / "restore_plan")
        if plan["no_change"]:
            print("当前相机 p1 与所选备份完全一致，无需写入。", flush=True)
            final = plan["after"]
            final.pop("report", None)
            return dict(camera_body_tag=body_tag, no_change=True, source_desc=plan["source_desc"], p1_backup=str(cur_backup), p1=final, commit=None)
        print(f"正在还原 p1（{plan['source_desc']}，{len(plan['windows'])} 个差异窗口）…", flush=True)
        commit_res = client.commit_p1_windows(
            plan["original_p1"],
            plan["candidate_p1"],
            plan["windows"],
            evidence_dir=run_dir,
            on_progress=lambda step, d, t: emit_progress(d, t, "暂存还原窗口" if step == "staging" else "原子还原 p1"),
        )
        rb_raw, rb_receipt = _stream_read_p1(client, "独立回读校验")
        if rb_receipt["sha256"] != commit_res["after_sha256"]:
            raise RuntimeError("还原后独立回读哈希不符")
        final = inspect_p1(rb_raw)
        final.pop("report", None)
        return dict(camera_body_tag=body_tag, no_change=False, source_desc=plan["source_desc"], p1_backup=str(cur_backup), p1=final, commit=commit_res)

    data = _open_rpc_session(provider, folder, work, template_bytes=template_bytes)
    usb_state = _try_auto_restore_usb(provider, folder) if auto_restore_usb else {}
    result = dict(schema="m4-toolbox-result/1", action="toolbox-restore-p1", passed=True, phase="COMPLETE", folder=str(folder), **data, **usb_state)
    atomic(folder / "result.json", result)
    return result


def run_backup_sd(
    partitions: list[str],
    *,
    auto_restore_usb: bool = True,
    provider_factory=None,
    template_bytes: bytes | None = None,
) -> dict:
    if not partitions:
        raise ValueError("请至少指定一个分区名称")
    folder = _create_run_folder("backup_sd")
    provider = provider_factory() if provider_factory else _ensure_enrolled_and_provider()

    def work(client: WorkerClient, _dir: Path) -> dict:
        results = []
        for idx, name in enumerate(resolve_partitions(partitions, client.list_partitions()), 1):
            print(f"[{idx}/{len(partitions)}] 正在板端直拷 /dev/{name} -> 相机 SD 卡…", flush=True)

            def on_sd_prog(done, total, stage, err):
                if total > 0:
                    emit_progress(int(done // 65536), max(1, int(total // 65536)), f"SD 备份 {name} ({done / 1048576:.1f}/{total / 1048576:.1f} MiB)")

            res = client.dump_partition_to_sd(name, on_progress=on_sd_prog)
            print(f"完成 {name} -> {res['sd_path']}（SHA-256: {res['sha256'][:12]}…）", flush=True)
            results.append(res)
        return dict(backups=results)

    data = _open_rpc_session(provider, folder, work, template_bytes=template_bytes)
    usb_state = _try_auto_restore_usb(provider, folder) if auto_restore_usb else {}
    result = dict(schema="m4-toolbox-result/1", action="toolbox-backup-sd", passed=True, phase="COMPLETE", folder=str(folder), **data, **usb_state)
    atomic(folder / "result.json", result)
    return result


def run_backup_pc(
    partitions: list[str],
    output_dir: Path | None = None,
    *,
    auto_restore_usb: bool = True,
    provider_factory=None,
    template_bytes: bytes | None = None,
) -> dict:
    if not partitions:
        raise ValueError("请至少指定一个分区名称")
    dest_dir = Path(output_dir).resolve() if output_dir else backups_root()
    dest_dir.mkdir(parents=True, exist_ok=True)
    folder = _create_run_folder("backup_pc")
    provider = provider_factory() if provider_factory else _ensure_enrolled_and_provider()

    def work(client: WorkerClient, _dir: Path) -> dict:
        body_tag = _provider_body_tag(provider)
        target_dir = Path(output_dir).resolve() if output_dir else _body_backup_dir(body_tag)
        target_dir.mkdir(parents=True, exist_ok=True)
        results = []
        for idx, name in enumerate(resolve_partitions(partitions, client.list_partitions()), 1):
            print(f"[{idx}/{len(partitions)}] 正在经 USB 流式读回 /dev/{name}…", flush=True)

            def on_prog(done_b, total_b, chunks):
                tot = max(1, (total_b + 262144 - 1) // 262144) if total_b > 0 else chunks
                emit_progress(chunks, tot, f"USB 备份 {name} ({done_b / 1048576:.1f}/{total_b / 1048576:.1f} MiB)")

            res = save_partition(client, name, target_dir, on_prog)
            print(f"完成 {name} -> {Path(res['local_path']).name}（SHA-256: {res['sha256'][:12]}…）", flush=True)
            results.append(res)
        return dict(camera_body_tag=body_tag, backups=results, output_dir=str(target_dir))

    data = _open_rpc_session(provider, folder, work, template_bytes=template_bytes)
    usb_state = _try_auto_restore_usb(provider, folder) if auto_restore_usb else {}
    result = dict(schema="m4-toolbox-result/1", action="toolbox-backup-pc", passed=True, phase="COMPLETE", folder=str(folder), **data, **usb_state)
    atomic(folder / "result.json", result)
    return result
