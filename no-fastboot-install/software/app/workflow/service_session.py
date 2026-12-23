"""Persistent Service Mode session manager and JSON-lines host for M4 Camera Tool 1.04.

Architecture (4 decoupled modules):
  1. enter_service  — Independent action (always available unless Windows driver error).
                      Brings camera into PID 0336 service mode & boots the precompiled
                      persistent AArch64 RPC worker (idle timeout 1800s), keeping the
                      session open so subsequent backup/flash operations run instantly
                      without repeated driver switching or USB re-enumeration.
  2. backup_pc      — USB 256 KiB streaming partition backup to PC (+ full SHA-256).
                      Reuses the active service session.
  3. flash actions  — Step 1: set_version (/setting/updater/dat4, default 6.00).
                      Step 2: patch_p1 (4-site bypass + independent full readback).
                      Plus optional inspect_p1 / restore_p1.
                      All reuse the active service session.
  4. recover_usb    — Independent action (always available unless Windows driver error).
                      Cleanly exits camera worker & PID 0336 service mode (even if left
                      over from an earlier run), then restores standard Windows USBSTOR.
"""
from __future__ import annotations

from datetime import datetime, timezone
import json
from pathlib import Path
import sys
import time
import uuid

from diagnostics import describe
from local_json import atomic
from operation_session import operation_path
from p1_patch_core import P1_BYTES, inspect_p1, plan_bypass, plan_restore
from product_integrity import state_path, verify_release
from product_version import VERSION
from rpc_client import WorkerClient
import toolbox_engine as engine
from version_bcd import encode_bcd

ROOT = Path(__file__).resolve().parents[2]
DEFAULT_IDLE_TIMEOUT = 1800  # 30 minutes; resets automatically on every RPC call


def _utc() -> str:
    return datetime.now(timezone.utc).isoformat()


def _load_usb_session_mod():
    usb_dir = str(ROOT / "app/usb")
    if usb_dir not in sys.path:
        sys.path.insert(0, usb_dir)
    import usb_session
    return usb_session


class ServiceManager:
    """Holds one live Service Mode (PID 0336) + persistent RPC WorkerClient across operations."""

    def __init__(
        self,
        *,
        on_line=None,
        on_progress=None,
        provider_factory=None,
        template_bytes: bytes | None = None,
        usb_session_mod=None,
        standalone_restore=None,
        driver_mod=None,
        idle_timeout: int = DEFAULT_IDLE_TIMEOUT,
    ):
        self.on_line = on_line or (lambda msg: None)
        self.on_progress = on_progress or (lambda done, total, label: None)
        self.provider_factory = provider_factory
        self.template_bytes = template_bytes
        self._usb_mod = usb_session_mod
        self._standalone_restore = standalone_restore
        self._driver_mod = driver_mod
        self.idle_timeout = idle_timeout

        self.provider = None
        self._session_ctx = None
        self.session = None
        self.client: WorkerClient | None = None
        self.body_tag: str = "default"
        self.session_folder: Path | None = None
        self.last_status: dict = {}
        self.last_partitions: list[dict] = []

    @property
    def active(self) -> bool:
        return self.client is not None and not self.client._closed and self.session is not None

    def _emit_line(self, text: str) -> None:
        self.on_line(str(text))

    def _emit_progress(self, done: int, total: int, label: str = "") -> None:
        self.on_progress(int(done), max(1, int(total)), str(label))

    def _usb(self):
        if self._usb_mod is None:
            self._usb_mod = _load_usb_session_mod()
        return self._usb_mod

    def _close_active(self, *, stop_camera_service: bool = True) -> None:
        """Close the active RPC worker and (optionally) send SenserAuth.stop()."""
        if self.client is not None:
            try:
                self.client.close()
            except Exception as err:
                self._emit_line(f"退出相机工作器提示：{err}")
            finally:
                self.client = None
        if self._session_ctx is not None:
            try:
                if not stop_camera_service and self.session is not None and getattr(self.session, "wire", None) is not None:
                    # Keep camera in PID 0336 without sending SenserAuth.stop()
                    self.session.wire.healthy = False
                self._session_ctx.__exit__(None, None, None)
            except Exception as err:
                self._emit_line(f"关闭服务会话提示：{err}")
            finally:
                self._session_ctx = None
                self.session = None
        self.provider = None

    def _require_active(self) -> WorkerClient:
        if not self.active:
            raise RuntimeError("当前未进入服务模式，请先点击顶部「进入服务模式」。")
        try:
            st = self.client.ping()
            self.last_status = st
            return self.client
        except Exception as err:
            self._close_active(stop_camera_service=False)
            raise RuntimeError(f"服务模式连接已断开（{err}），请重新点击顶部「进入服务模式」。") from err

    def _new_folder(self, kind: str) -> Path:
        folder = operation_path("service_host") / f"{engine.file_stamp()}_{kind}_{uuid.uuid4().hex[:8]}"
        folder.mkdir(parents=True, exist_ok=False)
        return folder

    def status(self) -> dict:
        return dict(
            schema="m4-service-status/1",
            active=self.active,
            body_tag=self.body_tag,
            worker_status=self.last_status,
            partitions=self.last_partitions,
            version=VERSION,
        )

    def _driver(self):
        if self._driver_mod is None:
            import win_usb_driver
            self._driver_mod = win_usb_driver
        return self._driver_mod

    def _open_direct_session(self, folder: Path, usb_mod, *, attach_only: bool):
        """Open ResearchSession directly via libusb (with brief cooldown retry on normal->0336)."""
        attempts = 1 if attach_only else 3
        last_error = None
        for attempt in range(1, attempts + 1):
            ev_dir = folder / (f"session_try_{attempt}" if attempts > 1 else "service_attach")
            ctx = usb_mod.ResearchSession(ev_dir, expected=None, attach_service_only=attach_only)
            try:
                session = ctx.__enter__()
                return ctx, session
            except Exception as err:
                last_error = err
                if attempt < attempts and "0336" in str(err):
                    self._emit_line(f"第 {attempt}/{attempts} 次进入服务模式未检测到 0336，等待 8 秒冷却后重试…")
                    time.sleep(8.0)
                    continue
                raise
        raise last_error

    def enter_service(self) -> dict:
        """Independent action: enter persistent Service Mode & start RPC worker.

        Uses direct SetupAPI + on-demand UAC pnputil driver binding (zero Task Scheduler,
        zero ProgramData locks, zero NEEDS_REVIEW lockouts).
        """
        if self.active:
            try:
                st = self.client.ping()
                parts = self.client.list_partitions()
                self.last_status = st
                self.last_partitions = parts
                self._emit_line(
                    f"服务模式已在线（机身 {self.body_tag}，当前版本 {st.get('dat4_version') or '?'}，"
                    f"检测到 {len(parts)} 个分区）。"
                )
                return dict(
                    action="service-enter",
                    passed=True,
                    reused=True,
                    active=True,
                    body_tag=self.body_tag,
                    worker_status=st,
                    partitions=parts,
                    folder=str(self.session_folder) if self.session_folder else "",
                )
            except Exception:
                self._emit_line("原服务连接已失效，正在重新建立服务模式…")
                self._close_active(stop_camera_service=False)

        folder = self._new_folder("enter")
        self.session_folder = folder
        usb_mod = self._usb()

        if self.provider_factory is not None:
            # Injected mock provider path (offline unit tests)
            provider = self.provider_factory()
            self.provider = provider
            self._emit_line("正在检查连接并切换至服务模式…")
            provider.preflight(folder)
            provider.bind(folder)
            self.body_tag = engine._provider_body_tag(provider)
            ctx = provider.session(folder)
            session = ctx.__enter__()
            self._session_ctx = ctx
            self.session = session
        else:
            drv = self._driver()
            self._emit_line("正在通过 Windows SetupAPI 检测相机与 WinUSB 驱动…")
            drv_res = drv.ensure_winusb_for_service(folder, on_line=self._emit_line)
            self.body_tag = drv_res.get("body_tag") or "default"
            attach_only = drv_res.get("mode") == "service"
            if attach_only:
                self._emit_line("相机已处于服务模式（PID 0336），正在直接接入常驻工作器…")
            else:
                self._emit_line("WinUSB 驱动就绪，正在认证并切换至服务模式（PID 0DA5 -> PID 0336）…")
            ctx, session = self._open_direct_session(folder, usb_mod, attach_only=attach_only)
            self._session_ctx = ctx
            self.session = session

        try:
            self.client = WorkerClient.bootstrap(
                session,
                template_bytes=self.template_bytes,
                idle_timeout_sec=self.idle_timeout,
                on_log=self._emit_line,
            )
            st = self.client.ping()
            parts = self.client.list_partitions()
            self.last_status = st
            self.last_partitions = parts
        except BaseException:
            self._close_active(stop_camera_service=False)
            raise

        self._emit_line(
            f"已进入服务模式并保持在线（机身 {self.body_tag}，当前版本 {st.get('dat4_version') or '?'}，"
            f"共 {len(parts)} 个分区）。接下来可直接执行备份或刷写，无需重复切换驱动。"
        )
        res = dict(
            schema="m4-service-result/1",
            action="service-enter",
            passed=True,
            reused=False,
            active=True,
            body_tag=self.body_tag,
            worker_status=st,
            partitions=parts,
            folder=str(folder),
        )
        atomic(folder / "result.json", res)
        return res

    def refresh_info(self, *, read_p1: bool = False) -> dict:
        client = self._require_active()
        st = client.ping()
        parts = client.list_partitions()
        self.last_status = st
        self.last_partitions = parts
        p1_info = None
        p1_backup = None
        if read_p1:
            self._emit_line("正在经 USB 流式读取完整 p1 分区以检测更新器状态…")
            raw, receipt = self._stream_read_p1(client, "检测 p1")
            p1_backup = str(engine._save_p1_backup(raw, receipt["sha256"], prefix="p1_inspect", body_tag=self.body_tag))
            p1_info = inspect_p1(raw)
            p1_info.pop("report", None)
            self._emit_line(f"p1 状态：{p1_info['trust_label']}（SHA-256: {receipt['sha256'][:12]}…）")
        return dict(
            schema="m4-service-result/1",
            action="service-refresh",
            passed=True,
            active=True,
            body_tag=self.body_tag,
            worker_status=st,
            partitions=parts,
            p1=p1_info,
            p1_backup=p1_backup,
        )

    def _stream_read_p1(self, client: WorkerClient, label: str) -> tuple[bytes, dict]:
        total_chunks_est = (P1_BYTES + 262144 - 1) // 262144

        def on_prog(done_b, total_b, chunks):
            tot = max(1, (total_b + 262144 - 1) // 262144) if total_b > 0 else total_chunks_est
            self._emit_progress(chunks, tot, f"{label} ({done_b / 1048576:.1f}/{total_b / 1048576:.1f} MiB)")

        return client.read_partition_bytes("cnflasha1", on_progress=on_prog)

    def backup_pc(self, partitions: list[str], output_dir: str | None = None) -> dict:
        """USB-only streaming backup of selected partitions to PC (reuses active service mode)."""
        if not partitions:
            raise ValueError("请至少选择一个要备份的分区")
        client = self._require_active()
        folder = self._new_folder("backup_usb")
        dest_dir = Path(output_dir).resolve() if output_dir else engine._body_backup_dir(self.body_tag)
        dest_dir.mkdir(parents=True, exist_ok=True)
        results = []
        for idx, name in enumerate(partitions, 1):
            out_file = dest_dir / f"{name}_{engine.file_stamp()}.bin"
            self._emit_line(f"[{idx}/{len(partitions)}] USB 流式备份 /dev/{name} -> {out_file.name}…")

            def on_prog(done_b, total_b, chunks, part_name=name):
                tot = max(1, (total_b + 262144 - 1) // 262144) if total_b > 0 else chunks
                self._emit_progress(chunks, tot, f"USB 备份 {part_name} ({done_b / 1048576:.1f}/{total_b / 1048576:.1f} MiB)")

            with out_file.open("xb") as stream:
                rec = client.read_partition_to_stream(name, stream, on_progress=on_prog)
            sha_file = out_file.with_suffix(".bin.sha256")
            sha_file.write_text(f"{rec['sha256']}  {out_file.name}\n", encoding="utf-8", newline="\n")
            rec["local_path"] = str(out_file)
            self._emit_line(f"备份完成：{out_file.name}（SHA-256: {rec['sha256'][:12]}…，整盘校验匹配）")
            results.append(rec)

        res = dict(
            schema="m4-service-result/1",
            action="service-backup-pc",
            passed=True,
            active=True,
            body_tag=self.body_tag,
            backups=results,
            output_dir=str(dest_dir),
            folder=str(folder),
        )
        atomic(folder / "result.json", res)
        return res

    def set_version(self, target_version: str = "6.00") -> dict:
        """Flash Step 1: backup & atomically modify /setting/updater/dat4 (reuses active service mode)."""
        encode_bcd(target_version)
        client = self._require_active()
        folder = self._new_folder("set_version")
        st = client.ping()
        cur_ver = st.get("dat4_version")
        if not cur_ver:
            raise RuntimeError("未能读取当前相机 /setting/updater/dat4 版本号")
        backup = engine._save_dat4_backup(cur_ver, body_tag=self.body_tag)
        self._emit_line(f"已保存原始版本号备份：{backup.name}（机身 {self.body_tag}，原版本 {cur_ver}）")
        dat4_res = client.write_dat4(cur_ver, target_version)
        after = client.ping()
        self.last_status = after
        if dat4_res.get("no_change"):
            self._emit_line(f"相机当前版本号已是 {target_version}，无需修改。")
        else:
            self._emit_line(f"第一步完成：版本号已修改并回读校验通过（{dat4_res['old_version']} -> {dat4_res['new_version']}）。")
        res = dict(
            schema="m4-service-result/1",
            action="service-set-version",
            passed=True,
            active=True,
            body_tag=self.body_tag,
            dat4=dat4_res,
            dat4_backup=str(backup),
            worker_status=after,
            folder=str(folder),
        )
        atomic(folder / "result.json", res)
        return res

    def patch_p1(self) -> dict:
        """Flash Step 2: backup p1, check compatibility, apply 4-site bypass + independent full readback."""
        client = self._require_active()
        folder = self._new_folder("patch_p1")
        self._emit_line("正在流式读取并备份完整 p1 分区（25,100,288 B）…")
        p1_raw, receipt = self._stream_read_p1(client, "备份 p1")
        backup = engine._save_p1_backup(p1_raw, receipt["sha256"], prefix="p1_orig", body_tag=self.body_tag)
        self._emit_line(f"已保存原始 p1 备份：{backup.name}（机身 {self.body_tag}，SHA-256: {receipt['sha256'][:12]}…）")

        plan = plan_bypass(p1_raw, folder / "plan")
        if plan["no_change"]:
            self._emit_line("第二步完成：当前 p1 已处于四点免签跨版本放行状态，无需重复写入。")
            final = plan["after"]
            final.pop("report", None)
            commit_res = None
            no_change = True
        else:
            self._emit_line(f"兼容性检查通过，正在提交 {len(plan['windows'])} 个差异窗口（变更 {plan['changed_bytes']} B），请勿断电或拔线…")
            commit_res = client.commit_p1_windows(
                plan["original_p1"],
                plan["candidate_p1"],
                plan["windows"],
                evidence_dir=folder,
                on_progress=lambda step, d, t: self._emit_progress(d, t, "暂存差异窗口" if step == "staging" else "原子提交并校验 p1"),
            )
            self._emit_line(f"p1 写入完成（{commit_res['write_bytes']} B），正在执行独立完整回读校验…")
            rb_raw, rb_receipt = self._stream_read_p1(client, "独立回读校验")
            if rb_receipt["sha256"] != commit_res["after_sha256"]:
                raise RuntimeError(f"独立回读哈希 ({rb_receipt['sha256']}) 与目标 ({commit_res['after_sha256']}) 不符")
            final = inspect_p1(rb_raw)
            if not final["bypass_ready"]:
                raise RuntimeError("回读后的 p1 未满足四点免签放行条件")
            final.pop("report", None)
            no_change = False
            self._emit_line(f"第二步完成：{final['trust_label']}（独立完整回读校验通过）。")

        res = dict(
            schema="m4-service-result/1",
            action="service-patch-p1",
            passed=True,
            active=True,
            body_tag=self.body_tag,
            no_change=no_change,
            p1_backup=str(backup),
            p1=final,
            commit=commit_res,
            folder=str(folder),
        )
        atomic(folder / "result.json", res)
        return res

    def restore_p1(self, backup_path: str) -> dict:
        """Restore /dev/cnflasha1 from a local p1.bin / initrd.img backup (reuses active service mode)."""
        path = Path(backup_path).resolve(strict=True)
        backup_bytes = path.read_bytes()
        client = self._require_active()
        folder = self._new_folder("restore_p1")
        if path.parent.name.startswith("body_") and self.body_tag != "default" and path.parent.name != self.body_tag:
            self._emit_line(
                f"提示：所选备份来自机身 {path.parent.name}，当前在线机身为 {self.body_tag}（同版本原厂 p1 通常一致，继续按备份校验还原）。"
            )
        self._emit_line("还原前先备份当前相机 p1 分区…")
        p1_raw, receipt = self._stream_read_p1(client, "备份当前 p1")
        cur_backup = engine._save_p1_backup(p1_raw, receipt["sha256"], prefix="p1_before_restore", body_tag=self.body_tag)
        plan = plan_restore(p1_raw, backup_bytes, folder / "restore_plan")
        if plan["no_change"]:
            self._emit_line("当前相机 p1 与所选备份完全一致，无需写入。")
            final = plan["after"]
            final.pop("report", None)
            commit_res = None
            no_change = True
        else:
            self._emit_line(f"正在还原 p1（{plan['source_desc']}，{len(plan['windows'])} 个差异窗口）…")
            commit_res = client.commit_p1_windows(
                plan["original_p1"],
                plan["candidate_p1"],
                plan["windows"],
                evidence_dir=folder,
                on_progress=lambda step, d, t: self._emit_progress(d, t, "暂存还原窗口" if step == "staging" else "原子还原 p1"),
            )
            rb_raw, rb_receipt = self._stream_read_p1(client, "独立回读校验")
            if rb_receipt["sha256"] != commit_res["after_sha256"]:
                raise RuntimeError("还原后独立回读哈希与备份不符")
            final = inspect_p1(rb_raw)
            final.pop("report", None)
            no_change = False
            self._emit_line(f"p1 还原完成并回读验证通过：{final['trust_label']}。")

        res = dict(
            schema="m4-service-result/1",
            action="service-restore-p1",
            passed=True,
            active=True,
            body_tag=self.body_tag,
            no_change=no_change,
            source_desc=plan["source_desc"],
            p1_backup=str(cur_backup),
            p1=final,
            commit=commit_res,
            folder=str(folder),
        )
        atomic(folder / "result.json", res)
        return res

    def recover_usb(self) -> dict:
        """Independent action: exit Service Mode if active, then restore standard Windows USBSTOR."""
        folder = self._new_folder("recover_usb")
        exited_service = False
        if self.active:
            self._emit_line("正在退出相机工作器与服务模式（PID 0336 -> PID 0DA5）…")
            self._close_active(stop_camera_service=True)
            exited_service = True
        else:
            try:
                usb_mod = self._usb()
                if usb_mod.service_device_count() == 1:
                    self._emit_line("检测到相机仍在服务模式（PID 0336），正在发送退出指令…")
                    exited_service = bool(usb_mod.stop_existing_service(folder / "stop_service"))
            except Exception as err:
                self._emit_line(f"探测服务模式提示：{err}")

        if exited_service:
            # Poll SetupAPI briefly (up to 8s) for camera to re-enumerate as PID 0DA5
            self._emit_line("等待相机退回普通 USB 身份（PID 0DA5）…")
            if self._standalone_restore is not None:
                time.sleep(0.1)
            else:
                drv = self._driver()
                deadline = time.monotonic() + 8.0
                while time.monotonic() < deadline:
                    try:
                        snap = drv.inspect_camera_usb()
                        if snap["normal"] and not snap["service"]:
                            break
                    except Exception:
                        pass
                    time.sleep(0.5)

        self._emit_line("正在恢复 Windows 普通 USB 存储驱动（USBSTOR）…")
        if self._standalone_restore is not None:
            restore_res = self._standalone_restore()
        else:
            drv = self._driver()
            restore_res = drv.restore_normal_usb(folder, on_line=self._emit_line)

        self.last_status = {}
        self.last_partitions = []
        res = dict(
            schema="m4-service-result/1",
            action="service-recover-usb",
            passed=restore_res.get("phase") == "USB_RESTORE_COMPLETE",
            active=False,
            exited_service=exited_service,
            phase=restore_res.get("phase"),
            message=restore_res.get("message") or "普通 USB 恢复完成。",
            restore=restore_res,
            folder=str(folder),
        )
        atomic(folder / "result.json", res)
        return res

    def shutdown(self) -> None:
        """Graceful host shutdown when user closes the GUI window."""
        if self.active:
            self._close_active(stop_camera_service=True)


def run_service_host() -> int:
    """Persistent JSON-lines subprocess host driven by the desktop GUI."""
    verify_release()
    provider_dir = ROOT / "app/provider"
    if str(provider_dir) not in sys.path:
        sys.path.insert(0, str(provider_dir))
    from engine import single_instance

    def emit(payload: dict) -> None:
        print(json.dumps(payload, ensure_ascii=False), flush=True)

    with single_instance(state_path(provider_dir)):
        manager = ServiceManager(
            on_line=lambda text: emit({"event": "line", "text": text}),
            on_progress=lambda done, total, label: emit(
                {"event": "progress", "done": done, "total": total, "label": label}
            ),
        )
        emit({"event": "ready", "version": VERSION})
        try:
            for raw_line in sys.stdin:
                line = raw_line.strip()
                if not line:
                    continue
                req_id = None
                cmd = ""
                try:
                    req = json.loads(line)
                    req_id = req.get("id")
                    cmd = str(req.get("cmd") or "")
                    args = req.get("args") or {}
                    if cmd == "shutdown":
                        manager.shutdown()
                        emit({"event": "done", "id": req_id, "cmd": cmd, "ok": True, "result": {"active": False}})
                        return 0
                    if cmd == "status":
                        res = manager.status()
                    elif cmd == "enter_service":
                        res = manager.enter_service()
                    elif cmd == "refresh_info":
                        res = manager.refresh_info(read_p1=bool(args.get("read_p1", False)))
                    elif cmd == "backup_pc":
                        res = manager.backup_pc(list(args.get("partitions") or []), output_dir=args.get("output_dir"))
                    elif cmd == "set_version":
                        res = manager.set_version(str(args.get("target_version") or "6.00"))
                    elif cmd == "patch_p1":
                        res = manager.patch_p1()
                    elif cmd == "restore_p1":
                        res = manager.restore_p1(str(args.get("backup_path") or ""))
                    elif cmd == "recover_usb":
                        res = manager.recover_usb()
                    else:
                        raise ValueError(f"不支持的服务指令: {cmd}")
                    emit({"event": "done", "id": req_id, "cmd": cmd, "ok": True, "result": res})
                except Exception as error:
                    diag = describe(error)
                    emit(
                        {
                            "event": "done",
                            "id": req_id,
                            "cmd": cmd,
                            "ok": False,
                            "error": str(error),
                            "diagnostic": diag,
                            "active": manager.active,
                        }
                    )
        finally:
            manager.shutdown()
    return 0


if __name__ == "__main__":
    raise SystemExit(run_service_host())
