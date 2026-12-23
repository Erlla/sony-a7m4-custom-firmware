"""Unified CLI workflow entrypoint for M4 Camera Tool 1.04 (Desktop & Agent)."""
from __future__ import annotations

import argparse
from contextlib import nullcontext
import json
from pathlib import Path
import sys

from diagnostics import describe, flow_result
from product_integrity import state_path, verify_release
from recovery_registry import request_guard
import toolbox_engine as engine
import wizard as state

ROOT = Path(__file__).resolve().parents[2]


def installed(value: dict, confirmed: bool = False) -> dict:
    if not confirmed:
        raise ValueError("请先确认相机已结束更新并重启进入拍摄界面")
    if value.get("phase") == "NO_FLOW":
        return dict(schema="m4-user-flow/1", phase="COMPLETE", passed=True, normal_usb_restored=False)
    if value.get("phase") == "AWAITING_MENU_OBSERVATION":
        try:
            state.trial(value).record_session_end(state.observed(value))
        except Exception:
            pass
    return state.save(
        value,
        "COMPLETE",
        passed=True,
        normal_usb_restored=bool(value.get("normal_usb_restored", False)),
        installation_result="user_reported_finished_not_read_back",
    )


def _recover_usb(value: dict, confirmed: bool = False) -> dict:
    from standalone_usb_restore import recover as standalone
    result = standalone()
    if value.get("phase") not in (None, "NO_FLOW"):
        if result.get("phase") == "USB_RESTORE_COMPLETE":
            state.save(
                value,
                "COMPLETE" if value.get("ready_for_camera_install") else value["phase"],
                normal_usb_restored=True,
                usb_recovery="VERIFIED",
                usb_recovery_message=result.get("message"),
                recovery_folder=result.get("folder"),
            )
    return result


def act(
    action: str,
    *,
    ready: bool = False,
    confirmed: bool = False,
    target_version: str = "6.00",
    backup_path: str | None = None,
    partitions: str | None = None,
    output_dir: str | None = None,
    no_read_p1: bool = False,
    no_auto_restore: bool = False,
):
    verify_release()
    provider_dir = ROOT / "app/provider"
    if str(provider_dir) not in sys.path:
        sys.path.insert(0, str(provider_dir))
    from engine import single_instance
    from agent_coordination import desktop_guard

    read_only = action in ("status", "toolbox-backups")
    with (
        single_instance(state_path(provider_dir)),
        (nullcontext() if read_only else request_guard()),
        (nullcontext() if read_only else desktop_guard()),
    ):
        if action == "status":
            return state.load()
        if action == "toolbox-backups":
            return dict(schema="m4-toolbox-result/1", action="toolbox-backups", passed=True, phase="COMPLETE", **engine.list_local_backups())
        if action == "start":
            return engine.run_oneclick(
                ready=ready,
                target_version=target_version,
                auto_restore_usb=not no_auto_restore,
            )
        if action == "recover-usb":
            return _recover_usb(state.load(), confirmed=confirmed)
        if action == "installed":
            return installed(state.load(), confirmed=confirmed)
        if action == "failure":
            value = state.load()
            if value.get("phase") in state.TERMINAL | {"NO_FLOW"}:
                raise ValueError("没有活动操作")
            return state.save(value, "REVIEW_REQUIRED", failure_reported_by_user=True)
        if action == "continue":
            value = state.load()
            if value.get("phase") in ("CONNECTION_STOPPED", "CANCELLED_BEFORE_DEVICE"):
                return engine.run_oneclick(ready=True, target_version=target_version, auto_restore_usb=not no_auto_restore)
            return _recover_usb(value, confirmed=confirmed)
        if action == "toolbox-inspect":
            return engine.run_inspect(read_p1=not no_read_p1, auto_restore_usb=not no_auto_restore)
        if action == "toolbox-set-version":
            return engine.run_set_version(target_version, auto_restore_usb=not no_auto_restore)
        if action == "toolbox-patch-p1":
            return engine.run_patch_p1(auto_restore_usb=not no_auto_restore)
        if action == "toolbox-restore-p1":
            if not backup_path:
                raise ValueError("请通过 --backup 指定要还原的 p1.bin 或 initrd.img 文件")
            return engine.run_restore_p1(Path(backup_path), auto_restore_usb=not no_auto_restore)
        if action == "toolbox-backup-sd":
            parts = [p.strip() for p in (partitions or "cnflasha1,nflasha2,nflasha8").split(",") if p.strip()]
            return engine.run_backup_sd(parts, auto_restore_usb=not no_auto_restore)
        if action == "toolbox-backup-pc":
            parts = [p.strip() for p in (partitions or "cnflasha1").split(",") if p.strip()]
            out = Path(output_dir) if output_dir else None
            return engine.run_backup_pc(parts, output_dir=out, auto_restore_usb=not no_auto_restore)
        raise ValueError("不支持的操作: " + action)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "action",
        choices=(
            "start",
            "continue",
            "installed",
            "failure",
            "status",
            "recover-usb",
            "toolbox-inspect",
            "toolbox-set-version",
            "toolbox-patch-p1",
            "toolbox-restore-p1",
            "toolbox-backup-sd",
            "toolbox-backup-pc",
            "toolbox-backups",
        ),
    )
    parser.add_argument("--ready", action="store_true")
    parser.add_argument("--confirmed", action="store_true")
    parser.add_argument("--target-version", default="6.00")
    parser.add_argument("--backup", dest="backup_path", default=None)
    parser.add_argument("--partitions", default=None)
    parser.add_argument("--output-dir", dest="output_dir", default=None)
    parser.add_argument("--no-read-p1", action="store_true")
    parser.add_argument("--no-auto-restore", action="store_true")
    args = parser.parse_args()
    value = act(**vars(args))
    out = flow_result(value) if value.get("schema") == "m4-user-flow/1" else value
    print(json.dumps(out, ensure_ascii=False, indent=2), flush=True)


if __name__ == "__main__":
    try:
        main()
    except Exception as error:
        diagnostic = describe(error)
        try:
            current = state.load()
            if current.get("diagnostic", {}).get("original_error") == str(error):
                diagnostic["stage"] = current["diagnostic"]["stage"]
        except Exception:
            pass
        print("操作已停止：" + str(error), file=sys.stderr, flush=True)
        print(
            json.dumps(
                dict(schema="m4-operation-error/1", phase="REVIEW_REQUIRED", passed=False, diagnostic=diagnostic),
                ensure_ascii=False,
            ),
            flush=True,
        )
        raise SystemExit(1)
