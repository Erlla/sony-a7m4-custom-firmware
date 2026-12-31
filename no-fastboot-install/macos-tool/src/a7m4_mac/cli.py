"""Plain-English CLI for the stabilized Apple Silicon macOS A7 IV host tool.

Commands (all read-only unless explicitly running a write command without --read-only/--dry-run):
  doctor              Check macOS arm64 capability, assets, and passive IOKit USB status
  usb-probe           Read-only unmount -> detach -> claim -> release probe (0 camera commands)
  verify-dat          Read-only SHA-256 + header + SD-root check of BODYDATA.DAT
  inspect             Enter Service Mode (read-only), read dat4 + partitions + p1 state
  backup              Stream selected partitions to Mac with full SHA-256 verification
  dry-run-plan        Read p1 + run full local 4-site SquashFS rebuild/diff with 0 camera writes
  set-version         Backup & update /setting/updater/dat4 (supports --dry-run)
  patch-p1            Backup p1, apply 4-site bypass, and independent readback (supports --dry-run)
  restore-p1          Restore p1 from a local backup (supports --dry-run)
  recover-usb         Exit Service Mode and hand camera back to macOS
  service-host        Internal JSON-lines Unix-socket server used by GUI / elevated runs
  export-diagnostics  Create a sanitized ZIP of session logs (no raw serials or binaries)
"""
from __future__ import annotations

import argparse
import hashlib
import json
from pathlib import Path
import sys

from . import __version__
from .admin_ipc import connect_service_host_socket
from .bodydata_verify import find_mounted_camera_sd_cards, verify_bodydata
from .constants import NORMAL_PID, PINNED_ASSETS, resolve_asset
from .iokit import describe_environment
from .logging_utils import export_diagnostic_bundle
from .p1_patcher import verify_squashfs_tools
from .service_manager import ServiceManager
from .usb_capture import claim_probe


def _verify_all_assets() -> dict:
    results: dict[str, dict] = {}
    all_ok = True
    for rel, expected in PINNED_ASSETS.items():
        path = resolve_asset(rel)
        if not path.is_file():
            # Optional when squashfs tools come from Homebrew PATH instead of bundled assets/
            if rel.startswith("squashfs/"):
                results[rel] = {"ok": True, "source": "system_or_homebrew_path"}
                continue
            results[rel] = {"ok": False, "error": "missing"}
            all_ok = False
            continue
        actual = hashlib.sha256(path.read_bytes()).hexdigest()
        ok = actual == expected
        if not ok:
            all_ok = False
        results[rel] = {"ok": ok, "sha256": actual, "expected": expected}
    return {"ok": all_ok, "assets": results}


def run_service_host_socket(
    sock_path: Path,
    *,
    read_only: bool = False,
    dry_run: bool = False,
    manager_factory=None,
) -> int:
    """JSON-lines service host over AF_UNIX. Exits automatically when peer closes socket."""
    conn, rfile, wfile = connect_service_host_socket(sock_path)

    def emit(payload: dict) -> None:
        wfile.write(json.dumps(payload, ensure_ascii=False) + "\n")
        wfile.flush()

    manager: ServiceManager = (
        manager_factory(
            read_only=read_only,
            dry_run=dry_run,
            on_line=lambda text: emit({"event": "line", "text": text}),
            on_progress=lambda d, t, lbl: emit({"event": "progress", "done": d, "total": t, "label": lbl}),
        )
        if manager_factory is not None
        else ServiceManager(
            read_only=read_only,
            dry_run=dry_run,
            on_line=lambda text: emit({"event": "line", "text": text}),
            on_progress=lambda d, t, lbl: emit({"event": "progress", "done": d, "total": t, "label": lbl}),
        )
    )

    try:
        emit({"event": "ready", "version": __version__, "read_only": manager.read_only, "dry_run": manager.dry_run})
        for raw_line in rfile:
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
                manager.logger.set_request_id(str(req_id))
                if cmd == "shutdown":
                    manager.shutdown()
                    emit({"event": "done", "id": req_id, "cmd": cmd, "ok": True, "result": {"active": False}})
                    return 0
                if cmd == "status":
                    res = manager.status()
                elif cmd == "enter_service":
                    res = manager.enter_service()
                elif cmd == "inspect":
                    res = manager.inspect_camera(read_p1=bool(args.get("read_p1", True)))
                elif cmd == "backup":
                    out_dir = Path(args["output_dir"]) if args.get("output_dir") else None
                    res = manager.backup_partitions(list(args.get("partitions") or []), output_dir=out_dir)
                elif cmd == "stability_test":
                    res = manager.stability_test(
                        duration_sec=float(args.get("duration_sec", 60.0)),
                        ping_interval_sec=float(args.get("ping_interval_sec", 3.0)),
                    )
                elif cmd == "verify_dat":
                    res = manager.verify_firmware_file(
                        Path(args["path"]),
                        expected_sha256=args.get("expected_sha256"),
                        allow_small_fixture=bool(args.get("allow_small_fixture", False)),
                    )
                elif cmd == "set_version":
                    res = manager.set_version(str(args.get("target_version") or "6.00"))
                elif cmd == "patch_p1":
                    res = manager.patch_p1()
                elif cmd == "restore_p1":
                    res = manager.restore_p1(Path(args["backup_path"]))
                elif cmd == "recover_usb":
                    res = manager.recover_usb()
                else:
                    raise ValueError(f"Unsupported command: {cmd}")
                emit({"event": "done", "id": req_id, "cmd": cmd, "ok": True, "result": res})
            except Exception as err:
                emit(
                    {
                        "event": "done",
                        "id": req_id,
                        "cmd": cmd,
                        "ok": False,
                        "error": str(err),
                        "error_type": type(err).__name__,
                        "active": manager.active,
                        "outcome_unknown": manager.outcome_unknown,
                    }
                )
        # Peer closed the socket (e.g., GUI exited/crashed) -> auto-shutdown cleanly!
        return 0
    finally:
        try:
            manager.shutdown()
        finally:
            for handle in (wfile, rfile, conn):
                try:
                    handle.close()
                except OSError:
                    pass


def build_parser() -> argparse.ArgumentParser:
    p = argparse.ArgumentParser(
        prog="a7m4-mac",
        description="Stabilized Apple Silicon macOS host tool for Sony ILCE-7M4 (A7 IV).",
    )
    p.add_argument("--version", action="version", version=f"%(prog)s {__version__}")
    sub = p.add_subparsers(dest="command", required=True)

    sub.add_parser("doctor", help="Read-only environment, pinned asset, and passive USB check.")

    sp_probe = sub.add_parser("usb-probe", help="Read-only macOS USB capture check (sends 0 camera commands).")
    sp_probe.add_argument("--pid", default="0da5", help="Target Sony PID in hex (0da5 or 0336).")

    sp_dat = sub.add_parser("verify-dat", help="Verify BODYDATA.DAT SHA-256, header, and SD card placement (read-only).")
    sp_dat.add_argument("path", nargs="?", type=Path, default=None, help="Path to BODYDATA.DAT or mounted SD card root directory.")
    sp_dat.add_argument("--auto", action="store_true", help="Auto-detect mounted Sony A7 IV SD card volume.")
    sp_dat.add_argument("--expected-sha256", default=None, help="Expected 64-char SHA-256 from release notes.")
    sp_dat.add_argument("--allow-small-fixture", action="store_true", help=argparse.SUPPRESS)

    sp_insp = sub.add_parser("inspect", help="Read-only Service Mode inspection (dat4, partitions, p1 state).")
    sp_insp.add_argument("--skip-p1", action="store_true", help="Only ping and list partitions without reading 25 MB p1.")

    sp_bkp = sub.add_parser("backup", help="Read-only USB streaming backup of partitions with full SHA-256 check.")
    sp_bkp.add_argument("partitions", nargs="+", help="Partition names (e.g. cnflasha1 nflasha2 nflasha8).")
    sp_bkp.add_argument("--output-dir", type=Path, default=None, help="Directory to save backups.")

    sp_dry = sub.add_parser("dry-run-plan", help="Read p1 and simulate full 4-site bypass + dat4 plan (0 writes).")
    sp_dry.add_argument("--target-version", default="6.00", help="Target dat4 version to simulate (default: 6.00).")

    sp_stab = sub.add_parser("stability-test", help="Read-only USB stability soak test in Service Mode (0 writes).")
    sp_stab.add_argument("--seconds", type=float, default=60.0, help="Soak duration in seconds (default: 60).")

    sp_ver = sub.add_parser("set-version", help="Backup and update /setting/updater/dat4.")
    sp_ver.add_argument("target_version", nargs="?", default="6.00", help="Target BCD version (default: 6.00).")
    sp_ver.add_argument("--dry-run", action="store_true", help="Simulate without writing to the camera.")
    sp_ver.add_argument("--read-only", action="store_true", help="Enforce hard read-only guard.")

    sp_p1 = sub.add_parser("patch-p1", help="Backup p1, apply 4-site bypass, and run full readback verification.")
    sp_p1.add_argument("--dry-run", action="store_true", help="Run full SquashFS rebuild & diff without writing.")
    sp_p1.add_argument("--read-only", action="store_true", help="Enforce hard read-only guard.")

    sp_rst = sub.add_parser("restore-p1", help="Restore p1 from a local p1.bin / initrd.img backup.")
    sp_rst.add_argument("backup_path", type=Path, help="Path to local backup file.")
    sp_rst.add_argument("--dry-run", action="store_true", help="Simulate restore plan without writing.")

    sub.add_parser("recover-usb", help="Exit Service Mode and hand USB back to macOS.")

    sp_host = sub.add_parser("service-host", help="Internal JSON-lines service host over AF_UNIX.")
    sp_host.add_argument("--socket", type=Path, required=True)
    sp_host.add_argument("--read-only", action="store_true")
    sp_host.add_argument("--dry-run", action="store_true")

    sp_exp = sub.add_parser("export-diagnostics", help="Export sanitized session logs as a ZIP.")
    sp_exp.add_argument("session_dir", type=Path)
    sp_exp.add_argument("output_zip", type=Path)

    sub.add_parser("gui", help="Launch the plain-English macOS desktop window.")

    return p


def main(argv: list[str] | None = None, *, manager_factory=None) -> int:
    parser = build_parser()
    args = parser.parse_args(argv)

    if args.command == "doctor":
        env = describe_environment()
        assets = _verify_all_assets()
        squash_ok = True
        squash_err = None
        try:
            verify_squashfs_tools()
        except Exception as err:
            squash_ok = False
            squash_err = str(err)
        payload = {
            "version": __version__,
            "environment": env,
            "assets": assets,
            "squashfs_tools_ok": squash_ok,
            "squashfs_tools_error": squash_err,
            "ok": bool(env["capability"]["supported"] and assets["ok"] and squash_ok),
        }
        print(json.dumps(payload, ensure_ascii=False, indent=2))
        return 0 if payload["ok"] else 1

    if args.command == "usb-probe":
        pid = int(args.pid, 16)
        res = claim_probe(pid)
        print(json.dumps(res, ensure_ascii=False, indent=2))
        return 0 if res.get("ok") else 1

    if args.command == "verify-dat":
        target = args.path
        if args.auto or target is None:
            cards = find_mounted_camera_sd_cards()
            if len(cards) != 1:
                payload = {
                    "ok": False,
                    "status": "SD_CARD_NOT_UNIQUE",
                    "mounted_camera_volumes": [str(c) for c in cards],
                    "errors": [
                        f"Expected 1 mounted Sony A7 IV SD card volume for --auto, found {len(cards)}. "
                        "Pass an explicit path to BODYDATA.DAT or /Volumes/<card>."
                    ],
                }
                print(json.dumps(payload, ensure_ascii=False, indent=2))
                return 1
            target = cards[0]
        res = verify_bodydata(
            target,
            expected_sha256=args.expected_sha256,
            allow_small_fixture=args.allow_small_fixture,
        )
        print(json.dumps(res, ensure_ascii=False, indent=2))
        return 0 if res.get("ok") else 1

    if args.command == "export-diagnostics":
        out = export_diagnostic_bundle(args.session_dir, args.output_zip)
        print(json.dumps({"ok": True, "bundle": str(out)}, ensure_ascii=False, indent=2))
        return 0

    if args.command == "gui":
        from .gui import main as gui_main
        return gui_main()

    if args.command == "service-host":
        return run_service_host_socket(
            args.socket,
            read_only=args.read_only,
            dry_run=args.dry_run,
            manager_factory=manager_factory,
        )

    def _make_mgr(*, read_only: bool = False, dry_run: bool = False) -> ServiceManager:
        if manager_factory is not None:
            return manager_factory(read_only=read_only, dry_run=dry_run)
        return ServiceManager(read_only=read_only, dry_run=dry_run, on_line=lambda ln: print(ln, file=sys.stderr, flush=True))

    if args.command == "inspect":
        mgr = _make_mgr(read_only=True)
        entered = False
        try:
            mgr.enter_service()
            entered = True
            res = mgr.inspect_camera(read_p1=not args.skip_p1)
            print(json.dumps(res, ensure_ascii=False, indent=2))
            return 0
        finally:
            if entered:
                mgr.recover_usb()

    if args.command == "backup":
        mgr = _make_mgr(read_only=True)
        entered = False
        try:
            mgr.enter_service()
            entered = True
            res = mgr.backup_partitions(args.partitions, output_dir=args.output_dir)
            print(json.dumps(res, ensure_ascii=False, indent=2))
            return 0
        finally:
            if entered:
                mgr.recover_usb()

    if args.command == "dry-run-plan":
        mgr = _make_mgr(read_only=True, dry_run=True)
        entered = False
        try:
            mgr.enter_service()
            entered = True
            ver_plan = mgr.set_version(args.target_version)
            p1_plan = mgr.patch_p1()
            print(json.dumps({"ok": True, "dry_run": True, "dat4_plan": ver_plan, "p1_plan": p1_plan}, ensure_ascii=False, indent=2))
            return 0
        finally:
            if entered:
                mgr.recover_usb()

    if args.command == "stability-test":
        mgr = _make_mgr(read_only=True)
        entered = False
        try:
            mgr.enter_service()
            entered = True
            res = mgr.stability_test(duration_sec=args.seconds)
            print(json.dumps(res, ensure_ascii=False, indent=2))
            return 0
        finally:
            if entered:
                mgr.recover_usb()

    if args.command == "set-version":
        mgr = _make_mgr(read_only=args.read_only, dry_run=args.dry_run)
        entered = False
        try:
            mgr.enter_service()
            entered = True
            res = mgr.set_version(args.target_version)
            print(json.dumps(res, ensure_ascii=False, indent=2))
            return 0
        finally:
            if entered and mgr.outcome_unknown is None:
                mgr.recover_usb()

    if args.command == "patch-p1":
        mgr = _make_mgr(read_only=args.read_only, dry_run=args.dry_run)
        entered = False
        try:
            mgr.enter_service()
            entered = True
            res = mgr.patch_p1()
            print(json.dumps(res, ensure_ascii=False, indent=2))
            return 0
        finally:
            if entered and mgr.outcome_unknown is None:
                mgr.recover_usb()

    if args.command == "restore-p1":
        mgr = _make_mgr(read_only=args.dry_run, dry_run=args.dry_run)
        entered = False
        try:
            mgr.enter_service()
            entered = True
            res = mgr.restore_p1(args.backup_path)
            print(json.dumps(res, ensure_ascii=False, indent=2))
            return 0
        finally:
            if entered and mgr.outcome_unknown is None:
                mgr.recover_usb()

    if args.command == "recover-usb":
        mgr = _make_mgr(read_only=True)
        res = mgr.recover_usb()
        print(json.dumps(res, ensure_ascii=False, indent=2))
        return 0 if res.get("ok") else 1

    return 2


if __name__ == "__main__":
    raise SystemExit(main())
