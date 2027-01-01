#!/usr/bin/env python3
"""Build a self-contained, USB-entitled Apple Silicon macOS .app bundle for A7M4 Mac Tool.

Outputs inside ``dist/``:
  * ``A7M4 Mac Tool.app``     — Double-clickable desktop app (runs unprivileged GUI; elevates
                                 on demand via launchctl asuser + AF_UNIX socket).
  * ``A7M4 Mac Tool.command`` — Double-clickable / Terminal CLI launcher using the same
                                 bundled Python + signed USB entitlements.
  * ``build-report.json``     — Build metadata, signature & entitlement verification receipt.
"""
from __future__ import annotations

import argparse
from datetime import datetime, timezone
import hashlib
import json
from pathlib import Path
import plistlib
import shutil
import struct
import subprocess
import sys
import tempfile
import zlib

HERE = Path(__file__).resolve().parent
APP_NAME = "A7M4 Mac Tool"
BUNDLE_ID = "local.a7m4.mactool"

PYTHON_USB_ENTITLEMENTS = {
    # Required on macOS 15.3+ so libusb_detach_kernel_driver / IOUSBHostInterface
    # triggers a normal TCC check instead of silent System Policy denial (-99).
    "com.apple.security.device.usb": True,
    # Required under hardened runtime to load bundled libusb-1.0.dylib and PYTHONPATH.
    "com.apple.security.cs.disable-library-validation": True,
    "com.apple.security.cs.allow-dyld-environment-variables": True,
}

STDLIB_SKIP = {
    "site-packages",
    "__pycache__",
    "test",
    "tests",
    "idlelib",
    "ensurepip",
    "turtledemo",
    "tkinter/demo",
}


def sha256_file(path: Path) -> str:
    return hashlib.sha256(path.read_bytes()).hexdigest()


def _make_icon(resources: Path) -> Path | None:
    """Generate a clean dark-slate + amber camera .icns icon using macOS iconutil."""
    iconset = resources / "AppIcon.iconset"
    if iconset.exists():
        shutil.rmtree(iconset)
    iconset.mkdir(parents=True)

    def render_png(size: int) -> bytes:
        w = h = size
        s = size / 512.0
        rows: list[bytes] = []
        for y in range(h):
            row = bytearray([0])
            ny = y / s
            for x in range(w):
                nx = x / s
                cx = max(48 - nx, 0, nx - 464)
                cy = max(48 - ny, 0, ny - 464)
                inside = (48 < nx < 464 and 48 < ny < 464) or (cx * cx + cy * cy <= 48 * 48)
                if not inside:
                    row.extend((0, 0, 0, 0))
                    continue
                r, g, b = 40, 101, 79  # Erlla 1.04 forest green (#28654f)
                # Crisp white camera silhouette
                if (106 <= nx <= 406 and 172 <= ny <= 362) or (162 <= nx <= 258 and 140 <= ny <= 172):
                    r, g, b = 248, 250, 247
                    d = ((nx - 266) ** 2 + (ny - 267) ** 2) ** 0.5
                    if d <= 74:
                        r, g, b = 32, 59, 45
                    if d <= 52:
                        r, g, b = 229, 240, 235  # soft mint lens ring
                    if d <= 36:
                        r, g, b = 40, 101, 79
                    if (nx - 144) ** 2 + (ny - 210) ** 2 <= 13**2:
                        r, g, b = 40, 101, 79
                row.extend((r, g, b, 255))
            rows.append(bytes(row))

        def chunk(tag: bytes, data: bytes) -> bytes:
            return struct.pack(">I", len(data)) + tag + data + struct.pack(">I", zlib.crc32(tag + data))

        raw = b"".join(rows)
        return (
            b"\x89PNG\r\n\x1a\n"
            + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 6, 0, 0, 0))
            + chunk(b"IDAT", zlib.compress(raw, 9))
            + chunk(b"IEND", b"")
        )

    for sz in (16, 32, 128, 256, 512):
        (iconset / f"icon_{sz}x{sz}.png").write_bytes(render_png(sz))
        (iconset / f"icon_{sz}x{sz}@2x.png").write_bytes(render_png(sz * 2))

    out_icns = resources / "AppIcon.icns"
    proc = subprocess.run(["iconutil", "-c", "icns", str(iconset), "-o", str(out_icns)], capture_output=True, text=True)
    shutil.rmtree(iconset, ignore_errors=True)
    return out_icns if proc.returncode == 0 and out_icns.is_file() else None


def _bundle_python(resources: Path) -> Path:
    prefix = Path(sys.base_prefix).resolve()
    ver = f"{sys.version_info.major}.{sys.version_info.minor}"
    rt = resources / "Python"
    if rt.exists():
        shutil.rmtree(rt)
    (rt / "bin").mkdir(parents=True)
    (rt / "lib").mkdir(parents=True)

    src_bin = prefix / "bin" / f"python{ver}"
    if not src_bin.is_file():
        src_bin = Path(sys.executable).resolve()
    dest_bin = rt / "bin/python3"
    shutil.copy2(src_bin, dest_bin)
    dest_bin.chmod(0o755)

    for name in (
        f"libpython{ver}.dylib",
        "libtcl9.0.dylib",
        "libtcl9tk9.0.dylib",
        "tcl9.0",
        "tcl9",
        "tk9.0",
        "itcl4.3.5",
        "thread3.0.4",
    ):
        src = prefix / "lib" / name
        if src.exists():
            dst = rt / "lib" / name
            if src.is_dir():
                shutil.copytree(src, dst, ignore=shutil.ignore_patterns("__pycache__", "*.pyc"))
            else:
                shutil.copy2(src, dst)

    stdlib_src = prefix / "lib" / f"python{ver}"
    shutil.copytree(
        stdlib_src,
        rt / "lib" / stdlib_src.name,
        ignore=shutil.ignore_patterns(*STDLIB_SKIP),
        symlinks=True,
    )
    return dest_bin


def _copy_site_packages(venv_site: Path, vendor_dest: Path) -> None:
    vendor_dest.mkdir(parents=True, exist_ok=True)
    skip_prefixes = ("a7m4_mac", "__editable__", "_virtualenv", "pip", "setuptools", "wheel")
    for item in sorted(venv_site.iterdir()):
        if item.name == "__pycache__" or item.suffix in (".pyc", ".pth"):
            continue
        if any(item.name.startswith(p) for p in skip_prefixes):
            continue
        dst = vendor_dest / item.name
        if item.is_dir():
            shutil.copytree(item, dst, ignore=shutil.ignore_patterns("__pycache__", "*.pyc"))
        else:
            shutil.copy2(item, dst)


def _sign_python_with_usb_entitlements(python_bin: Path) -> None:
    with tempfile.TemporaryDirectory(prefix="a7m4-ent-") as tmp:
        plist_path = Path(tmp) / "usb.entitlements"
        with plist_path.open("wb") as fh:
            plistlib.dump(PYTHON_USB_ENTITLEMENTS, fh)
        proc = subprocess.run(
            [
                "codesign",
                "--force",
                "--sign",
                "-",
                "--entitlements",
                str(plist_path),
                "--options",
                "runtime",
                str(python_bin),
            ],
            capture_output=True,
            text=True,
        )
        if proc.returncode != 0:
            raise RuntimeError(f"Failed to sign embedded Python with USB entitlements: {proc.stderr.strip()}")


def build_app(*, output_dir: Path | None = None, clean: bool = True) -> dict:
    if sys.platform != "darwin":
        raise RuntimeError("build_app.py must be run on macOS")
    out = Path(output_dir).resolve() if output_dir else (HERE / "dist")
    if clean and out.exists():
        shutil.rmtree(out)
    out.mkdir(parents=True, exist_ok=True)

    app_bundle = out / f"{APP_NAME}.app"
    contents = app_bundle / "Contents"
    macos_dir = contents / "MacOS"
    resources = contents / "Resources"
    app_dir = resources / "App"
    macos_dir.mkdir(parents=True)
    app_dir.mkdir(parents=True)

    print("[1/6] Copying source code, pinned assets, and dependencies…", flush=True)
    shutil.copytree(
        HERE / "src/a7m4_mac",
        app_dir / "src/a7m4_mac",
        ignore=shutil.ignore_patterns("__pycache__", "*.pyc"),
    )
    shutil.copytree(
        HERE / "assets",
        app_dir / "assets",
        ignore=shutil.ignore_patterns("__pycache__", "*.pyc"),
    )
    # Reuse upstream single-source-of-truth assets when building from inside the repo
    upstream_app = HERE.parent / "software/app"
    for dst_rel, src_rel in (
        ("libJit_template.so", "rpc_worker/libJit_template.so"),
        ("profile.json", "profiles/profile.json"),
        ("m4_profile.json", "container/m4_profile.json"),
    ):
        dst_file = app_dir / "assets" / dst_rel
        src_file = upstream_app / src_rel
        if not dst_file.is_file() and src_file.is_file():
            dst_file.parent.mkdir(parents=True, exist_ok=True)
            shutil.copy2(src_file, dst_file)

    # Copy arm64 squashfs tools from local assets/squashfs/ or Homebrew PATH if available
    (app_dir / "assets/squashfs").mkdir(parents=True, exist_ok=True)
    for tool_name in ("sqfs2tar", "tar2sqfs"):
        dst_tool = app_dir / "assets/squashfs" / tool_name
        if not dst_tool.is_file():
            found = shutil.which(tool_name) or (
                str(Path("/opt/homebrew/bin") / tool_name)
                if (Path("/opt/homebrew/bin") / tool_name).is_file()
                else None
            )
            if found:
                shutil.copy2(found, dst_tool)
        if dst_tool.is_file():
            dst_tool.chmod(0o755)

    ver = f"{sys.version_info.major}.{sys.version_info.minor}"
    venv_site = HERE / f".venv/lib/python{ver}/site-packages"
    if not venv_site.is_dir():
        raise FileNotFoundError(f"Expected venv site-packages at {venv_site}; run pip install -e . first.")
    _copy_site_packages(venv_site, app_dir / "vendor")

    print("[2/6] Bundling relocatable Apple Silicon Python + Tcl/Tk…", flush=True)
    bundled_python = _bundle_python(resources)

    print("[3/6] Signing embedded Python with macOS 15.3+ USB entitlements…", flush=True)
    _sign_python_with_usb_entitlements(bundled_python)

    print("[4/6] Writing Info.plist, icon, and launchers…", flush=True)
    icon_path = _make_icon(resources)
    info = {
        "CFBundleName": APP_NAME,
        "CFBundleDisplayName": APP_NAME,
        "CFBundleIdentifier": BUNDLE_ID,
        "CFBundleVersion": "0.1.0",
        "CFBundleShortVersionString": "0.1.0",
        "CFBundleExecutable": "launch",
        "CFBundlePackageType": "APPL",
        "CFBundleSignature": "????",
        "LSMinimumSystemVersion": "12.0",
        "NSHighResolutionCapable": True,
        "NSRemovableVolumesUsageDescription": (
            "A7M4 Mac Tool needs access to camera SD volumes to verify BODYDATA.DAT "
            "and unmount the volume cleanly before Service Mode."
        ),
    }
    if icon_path is not None:
        info["CFBundleIconFile"] = icon_path.name
    with (contents / "Info.plist").open("wb") as fh:
        plistlib.dump(info, fh)

    launch_script = '''#!/bin/sh
set -e
RES="$(cd "$(dirname "$0")/../Resources" && pwd)"
export PYTHONUTF8=1
export PYTHONUNBUFFERED=1
export PYTHONPATH="$RES/App/src:$RES/App/vendor"
export A7M4_MAC_ASSETS_DIR="$RES/App/assets"
PY="$RES/Python/bin/python3"
if [ "$#" -eq 0 ]; then
    exec "$PY" -B -u -m a7m4_mac.gui
else
    exec "$PY" -B -u -m a7m4_mac.cli "$@"
fi
'''
    launch_path = macos_dir / "launch"
    launch_path.write_text(launch_script, encoding="utf-8")
    launch_path.chmod(0o755)

    cmd_script = f'''#!/bin/sh
set -e
DIR="$(cd "$(dirname "$0")" && pwd)"
exec "$DIR/{APP_NAME}.app/Contents/MacOS/launch" "$@"
'''
    cmd_path = out / f"{APP_NAME}.command"
    cmd_path.write_text(cmd_script, encoding="utf-8")
    cmd_path.chmod(0o755)

    print("[5/6] Generating SHA-256 manifest and signing outer .app (without --deep)…", flush=True)
    manifest_files = {
        p.relative_to(app_dir).as_posix(): sha256_file(p)
        for p in sorted(app_dir.rglob("*"))
        if p.is_file() and "__pycache__" not in p.parts
    }
    manifest = {
        "schema": "a7m4-mac-bundle/1",
        "built_utc": datetime.now(timezone.utc).isoformat(),
        "file_count": len(manifest_files),
        "files": manifest_files,
    }
    (app_dir / "manifest.json").write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8")

    # CRITICAL: Do NOT pass --deep! Re-signing nested binaries strips Python's USB entitlements.
    sign_outer = subprocess.run(["codesign", "--force", "--sign", "-", str(app_bundle)], capture_output=True, text=True)
    if sign_outer.returncode != 0:
        raise RuntimeError(f"Outer .app codesign failed: {sign_outer.stderr.strip()}")

    print("[6/6] Verifying signature, entitlements, tkinter, and bundled doctor…", flush=True)
    v_app = subprocess.run(["codesign", "--verify", "--strict", str(app_bundle)], capture_output=True, text=True)
    if v_app.returncode != 0:
        raise RuntimeError(f"codesign --verify failed on .app: {v_app.stderr.strip()}")

    ent = subprocess.run(["codesign", "-d", "--entitlements", "-", str(bundled_python)], capture_output=True, text=True)
    ent_blob = ent.stdout + ent.stderr
    for key in PYTHON_USB_ENTITLEMENTS:
        if key not in ent_blob:
            raise RuntimeError(f"Bundled Python lost entitlement {key!r} after signing .app!")

    tk_check = subprocess.run(
        [str(bundled_python), "-I", "-B", "-c", "import tkinter; print(tkinter.TkVersion)"],
        capture_output=True,
        text=True,
    )
    if tk_check.returncode != 0:
        raise RuntimeError(f"Bundled Python tkinter check failed: {tk_check.stderr.strip()}")

    doc = subprocess.run([str(launch_path), "doctor"], capture_output=True, text=True)
    if doc.returncode != 0:
        raise RuntimeError(f"Bundled doctor failed: {doc.stdout}\n{doc.stderr}")
    doc_json = json.loads(doc.stdout)
    if not doc_json.get("ok"):
        raise RuntimeError(f"Bundled doctor returned ok=False: {doc_json}")

    report = {
        "ok": True,
        "app_bundle": str(app_bundle),
        "command_launcher": str(cmd_path),
        "bundled_python": str(bundled_python),
        "tk_version": tk_check.stdout.strip(),
        "entitlements": sorted(PYTHON_USB_ENTITLEMENTS.keys()),
        "manifest_files": len(manifest_files),
        "doctor": doc_json,
    }
    (out / "build-report.json").write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
    print(json.dumps({"ok": True, "app": str(app_bundle), "tk": report["tk_version"], "files": len(manifest_files)}, indent=2))
    return report


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", type=Path, default=None)
    args = parser.parse_args()
    build_app(output_dir=args.output)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
