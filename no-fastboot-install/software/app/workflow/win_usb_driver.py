"""Clean Windows SetupAPI + direct UAC pnputil/NewDev driver manager for Sony ILCE-7M4.

Design goals:
- Zero PowerShell Get-PnpDevice calls (native ctypes SetupAPI + CfgMgr32 only).
- Zero Windows Task Scheduler registrations, zero ProgramData broker locks,
  zero single-body permanent lockout, zero NEEDS_REVIEW permanent deadlocks.
- Strictly scoped to Sony VID 054C, PIDs 0DA5 (ILCE-7M4 MSC) and 0336 (Service).
- Reuses already-working WinUSB/libusbK/libusb0 bindings with zero UAC prompts.
- Uninstalls ONLY OEM INF packages whose resolved hardware IDs belong exclusively
  to 054C:0DA5 and/or 054C:0336, exporting backups before pnputil removal.
"""
from __future__ import annotations

import codecs
import ctypes
from ctypes import wintypes
import hashlib
import json
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile
import time
import uuid

from local_json import atomic

ROOT = Path(__file__).resolve().parents[2]
DRIVER_DIR = ROOT / "tools/driver"

SONY_VID = "054c"
M4_NORMAL_PID = "0da5"
M4_SERVICE_PID = "0336"
M4_PIDS = frozenset((M4_NORMAL_PID, M4_SERVICE_PID))
USABLE_LIBUSB_SERVICES = frozenset(("winusb", "libusbk", "libusb0"))

PINNED_DRIVER_FILES = {
    "ilce-7m4.inf": "501b7c682e1ef7f378353350f51e66e033962b91357e9136f9e4a9b42a8da487",
    "ILCE-7M4.cat": "d923980763e6caa1151f8854905565878cac1367dbe24307cc103c8b88fae933",
    "ilce-7m4-svc.inf": "9455d90c562916277590bb9a8bc333379b86913e680d1e9176face6b44923e25",
    "ILCE-7M4-SVC.cat": "fa1b38929210c1423104f1c71b488fc3e3ba6456a3478be03659df4e6456c886",
    "amd64/WdfCoInstaller01011.dll": "f6fb39a8578f19616570d5a3dc7212c84a9da232b30a03376bbf08f4264fedf2",
    "amd64/WinUSBCoInstaller2.dll": "981a17effddbc20377512ddaec9f22c2b7067e17a3e2a8ccf82bb7bb7b2420b6",
}
PINNED_CATALOG_SIGNERS = {
    "ILCE-7M4.cat": "974B181DF467547DD9A51B461F0BD962E74D5D0B",
    "ILCE-7M4-SVC.cat": "7B02E48E8167C8C8844A0C0FDC04C87CB988E2D5",
}


def sha256_file(path: Path) -> str:
    with path.open("rb") as f:
        return hashlib.file_digest(f, "sha256").hexdigest().lower()


def is_admin() -> bool:
    if os.name != "nt":
        return False
    try:
        return bool(ctypes.windll.shell32.IsUserAnAdmin())
    except Exception:
        return False


def body_tag_from_instance(instance_id: str) -> str:
    if not instance_id:
        return "default"
    digest = hashlib.sha256(instance_id.upper().encode("utf-8")).hexdigest()
    return f"body_{digest[:8]}"


def _decode_windows_output(raw: bytes) -> str:
    if not raw:
        return ""
    if raw.startswith((b"\xff\xfe", b"\xfe\xff")):
        return raw.decode("utf-16", errors="replace")
    if b"\x00" in raw[:64]:
        return raw.decode("utf-16-le", errors="replace")
    for enc in ("utf-8-sig", "mbcs", "oem"):
        try:
            return raw.decode(enc)
        except (UnicodeError, LookupError):
            continue
    return raw.decode("utf-8", errors="replace")


# ---------------------------------------------------------------------------
# Native Windows SetupAPI + CfgMgr32 enumeration (zero PowerShell)
# ---------------------------------------------------------------------------

def enumerate_sony_usb() -> list[dict]:
    """Enumerate all currently present Sony (VID_054C) USB devices via SetupAPI."""
    if os.name != "nt":
        return []
    setupapi = ctypes.WinDLL("setupapi", use_last_error=True)
    cfgmgr32 = ctypes.WinDLL("cfgmgr32", use_last_error=True)

    class SP_DEVINFO_DATA(ctypes.Structure):
        _fields_ = [
            ("cbSize", wintypes.DWORD),
            ("ClassGuid", wintypes.BYTE * 16),
            ("DevInst", wintypes.DWORD),
            ("Reserved", ctypes.c_size_t),
        ]

    setupapi.SetupDiGetClassDevsW.argtypes = [ctypes.c_void_p, wintypes.LPCWSTR, ctypes.c_void_p, wintypes.DWORD]
    setupapi.SetupDiGetClassDevsW.restype = ctypes.c_void_p
    setupapi.SetupDiEnumDeviceInfo.argtypes = [ctypes.c_void_p, wintypes.DWORD, ctypes.POINTER(SP_DEVINFO_DATA)]
    setupapi.SetupDiEnumDeviceInfo.restype = wintypes.BOOL
    setupapi.SetupDiGetDeviceInstanceIdW.argtypes = [
        ctypes.c_void_p, ctypes.POINTER(SP_DEVINFO_DATA), wintypes.LPWSTR, wintypes.DWORD, ctypes.POINTER(wintypes.DWORD),
    ]
    setupapi.SetupDiGetDeviceInstanceIdW.restype = wintypes.BOOL
    setupapi.SetupDiGetDeviceRegistryPropertyW.argtypes = [
        ctypes.c_void_p, ctypes.POINTER(SP_DEVINFO_DATA), wintypes.DWORD,
        ctypes.POINTER(wintypes.DWORD), ctypes.c_void_p, wintypes.DWORD, ctypes.POINTER(wintypes.DWORD),
    ]
    setupapi.SetupDiGetDeviceRegistryPropertyW.restype = wintypes.BOOL
    setupapi.SetupDiDestroyDeviceInfoList.argtypes = [ctypes.c_void_p]
    setupapi.SetupDiDestroyDeviceInfoList.restype = wintypes.BOOL

    cfgmgr32.CM_Get_DevNode_Status.argtypes = [
        ctypes.POINTER(wintypes.ULONG), ctypes.POINTER(wintypes.ULONG), wintypes.DWORD, wintypes.ULONG,
    ]
    cfgmgr32.CM_Get_DevNode_Status.restype = wintypes.ULONG
    cfgmgr32.CM_Get_Parent.argtypes = [ctypes.POINTER(wintypes.DWORD), wintypes.DWORD, wintypes.ULONG]
    cfgmgr32.CM_Get_Parent.restype = wintypes.ULONG
    cfgmgr32.CM_Get_Device_IDW.argtypes = [wintypes.DWORD, wintypes.LPWSTR, wintypes.ULONG, wintypes.ULONG]
    cfgmgr32.CM_Get_Device_IDW.restype = wintypes.ULONG

    DIGCF_PRESENT = 0x02
    DIGCF_ALLCLASSES = 0x04
    handle = setupapi.SetupDiGetClassDevsW(None, "USB", None, DIGCF_PRESENT | DIGCF_ALLCLASSES)
    if not handle or handle == ctypes.c_void_p(-1).value:
        raise ctypes.WinError(ctypes.get_last_error())

    rows: list[dict] = []
    try:
        idx = 0
        while True:
            info = SP_DEVINFO_DATA()
            info.cbSize = ctypes.sizeof(info)
            if not setupapi.SetupDiEnumDeviceInfo(handle, idx, ctypes.byref(info)):
                err = ctypes.get_last_error()
                if err == 259:  # ERROR_NO_MORE_ITEMS
                    break
                raise ctypes.WinError(err)
            idx += 1

            id_buf = ctypes.create_unicode_buffer(512)
            req_len = wintypes.DWORD()
            if not setupapi.SetupDiGetDeviceInstanceIdW(handle, ctypes.byref(info), id_buf, len(id_buf), ctypes.byref(req_len)):
                continue
            inst_id = id_buf.value
            m = re.match(r"^USB\\VID_([0-9A-F]{4})&PID_([0-9A-F]{4})(?:[\\&]|$)", inst_id, re.I)
            if not m or m.group(1).lower() != SONY_VID:
                continue
            pid = m.group(2).lower()

            def read_reg_str(prop_code: int) -> str:
                buf = ctypes.create_string_buffer(4096)
                reg_type = wintypes.DWORD()
                size = wintypes.DWORD()
                if not setupapi.SetupDiGetDeviceRegistryPropertyW(
                    handle, ctypes.byref(info), prop_code, ctypes.byref(reg_type), buf, len(buf), ctypes.byref(size)
                ):
                    return ""
                nbytes = min(size.value, len(buf)) & ~1
                return buf.raw[:nbytes].decode("utf-16-le", errors="replace").split("\x00", 1)[0].strip()

            desc = read_reg_str(0)       # SPDRP_DEVICEDESC
            service = read_reg_str(4)    # SPDRP_SERVICE
            friendly = read_reg_str(12)  # SPDRP_FRIENDLYNAME

            port_num = 0
            port_buf = wintypes.DWORD(0)
            reg_t = wintypes.DWORD()
            sz = wintypes.DWORD()
            if setupapi.SetupDiGetDeviceRegistryPropertyW(
                handle, ctypes.byref(info), 28, ctypes.byref(reg_t),
                ctypes.byref(port_buf), ctypes.sizeof(port_buf), ctypes.byref(sz),
            ):
                port_num = int(port_buf.value)

            parent_id = ""
            parent_inst = wintypes.DWORD(0)
            if cfgmgr32.CM_Get_Parent(ctypes.byref(parent_inst), info.DevInst, 0) == 0:
                pbuf = ctypes.create_unicode_buffer(512)
                if cfgmgr32.CM_Get_Device_IDW(parent_inst.value, pbuf, len(pbuf), 0) == 0:
                    parent_id = pbuf.value

            dev_flags = wintypes.ULONG()
            dev_problem = wintypes.ULONG()
            cm_rc = cfgmgr32.CM_Get_DevNode_Status(ctypes.byref(dev_flags), ctypes.byref(dev_problem), info.DevInst, 0)
            status = "OK" if (cm_rc == 0 and dev_problem.value == 0) else ("Error" if cm_rc == 0 else "Unknown")
            rows.append(
                dict(
                    instance_id=inst_id,
                    vid=SONY_VID,
                    pid=pid,
                    service=service,
                    name=friendly or desc or f"Sony 054C:{pid.upper()}",
                    status=status,
                    problem=int(dev_problem.value),
                    parent=parent_id,
                    port=port_num,
                )
            )
    finally:
        setupapi.SetupDiDestroyDeviceInfoList(handle)
    return rows


def inspect_camera_usb(devices: list[dict] | None = None) -> dict:
    """Classify present Sony USB devices and enforce single-active-M4 safety."""
    rows = enumerate_sony_usb() if devices is None else list(devices)
    normal = [r for r in rows if r["pid"] == M4_NORMAL_PID]
    service = [r for r in rows if r["pid"] == M4_SERVICE_PID]
    other = [r for r in rows if r["pid"] not in M4_PIDS]
    if len(normal) > 1 or len(service) > 1 or (len(normal) >= 1 and len(service) >= 1):
        raise ValueError("检测到多台 Sony A7M4 同时连接或状态冲突，请一次仅连接 1 台相机。")
    active_row = service[0] if service else (normal[0] if normal else None)
    return dict(
        normal=normal,
        service=service,
        other_sony=other,
        body_tag=body_tag_from_instance(active_row["instance_id"]) if active_row else "default",
    )


# ---------------------------------------------------------------------------
# Strict INF Hardware-ID parser (never touch non-M4 OEM driver packages)
# ---------------------------------------------------------------------------

def parse_inf_usb_ids(text: str) -> list[tuple[str, str]]:
    """Expand [Strings] tokens in a Windows INF and return all (vid, pid) pairs."""
    section = ""
    strings: dict[str, str] = {}
    body_lines: list[str] = []
    for raw_line in text.lstrip("\ufeff").splitlines():
        # Strip comments outside double-quoted strings
        line = re.split(r';(?=(?:[^"]*"[^"]*")*[^"]*$)', raw_line, maxsplit=1)[0].strip()
        if not line:
            continue
        if line.startswith("[") and line.endswith("]"):
            section = line[1:-1].strip().casefold()
        elif section == "strings" and "=" in line:
            k, v = line.split("=", 1)
            strings[k.strip().casefold()] = v.strip().strip('"').replace('""', '"')
        else:
            body_lines.append(line)

    def expand_tokens(s: str, seen: frozenset[str] = frozenset()) -> str:
        def repl(m):
            key = m.group(1).casefold()
            if key not in strings or key in seen:
                return m.group(0)
            return expand_tokens(strings[key], seen | {key})
        return re.sub(r"%([^%]+)%", repl, s)

    expanded = expand_tokens("\n".join(body_lines))
    # Reject any non-standard wildcard USB token in this INF
    usb_tokens = re.findall(r"USB\\[^,\s\"]+", expanded, re.I)
    if not usb_tokens:
        return []
    pairs: list[tuple[str, str]] = []
    for tok in usb_tokens:
        m = re.fullmatch(
            r"USB\\VID_([0-9A-F]{4})&PID_([0-9A-F]{4})(?:&(?:MI_[0-9A-F]{2}|REV_[0-9A-F]{4}))*",
            tok,
            re.I,
        )
        if not m:
            # INF targets a class/generic or unknown USB token -> do not treat as M4-only
            return []
        pairs.append((m.group(1).lower(), m.group(2).lower()))
    return pairs


def _read_inf_text(path: Path) -> str:
    raw = path.read_bytes()
    if raw.startswith((b"\xff\xfe", b"\xfe\xff")):
        return raw.decode("utf-16", errors="replace")
    if b"\x00" in raw[:64]:
        return raw.decode("utf-16-le", errors="replace")
    return raw.decode("utf-8", errors="replace")


def find_m4_oem_infs(inf_dir: Path | None = None, *, pids: frozenset[str] = M4_PIDS) -> list[dict]:
    """Return all C:\\Windows\\INF\\oem*.inf packages strictly targeting M4 PIDs only."""
    folder = Path(inf_dir) if inf_dir is not None else (Path(os.environ.get("SystemRoot", "C:/Windows")) / "INF")
    if not folder.is_dir():
        return []
    matches: list[dict] = []
    for p in sorted(folder.glob("oem*.inf")):
        if not re.fullmatch(r"oem\d+\.inf", p.name, re.I):
            continue
        try:
            text = _read_inf_text(p)
        except OSError:
            continue
        pairs = parse_inf_usb_ids(text)
        if pairs and all(vid == SONY_VID and pid in pids for vid, pid in pairs):
            matches.append(
                dict(
                    name=p.name.lower(),
                    path=str(p),
                    pids=sorted({pid for _, pid in pairs}),
                )
            )
    return matches


def is_service_inf_staged(inf_dir: Path | None = None) -> bool:
    """True if a WinUSB/libusb INF for Sony 054C:0336 is already in Windows INF store."""
    folder = Path(inf_dir) if inf_dir is not None else (Path(os.environ.get("SystemRoot", "C:/Windows")) / "INF")
    if not folder.is_dir():
        return False
    svc_hash = PINNED_DRIVER_FILES["ilce-7m4-svc.inf"]
    for p in folder.glob("oem*.inf"):
        if not re.fullmatch(r"oem\d+\.inf", p.name, re.I):
            continue
        try:
            if sha256_file(p) == svc_hash:
                return True
            pairs = parse_inf_usb_ids(_read_inf_text(p))
            if any(vid == SONY_VID and pid == M4_SERVICE_PID for vid, pid in pairs):
                return True
        except OSError:
            continue
    return False


def is_ready_for_service(snap: dict, *, inf_dir: Path | None = None) -> tuple[bool, str]:
    """Check if the connected M4 can enter/use Service Mode with ZERO UAC / driver install."""
    if snap["service"]:
        row = snap["service"][0]
        if row["service"].lower() in USABLE_LIBUSB_SERVICES and row["status"] == "OK":
            return True, "service_already_ready"
        return False, "service_needs_driver"
    if snap["normal"]:
        row = snap["normal"][0]
        if row["service"].lower() in USABLE_LIBUSB_SERVICES and row["status"] == "OK" and is_service_inf_staged(inf_dir):
            return True, "normal_and_service_ready"
        return False, "normal_needs_driver"
    return False, "no_camera"


# ---------------------------------------------------------------------------
# Direct UAC Elevation (ShellExecuteExW runas) + Live Log Forwarding
# ---------------------------------------------------------------------------

def _run_elevated_entry(action: str, evidence_dir: Path, on_line=None) -> dict:
    """Launch elevated `entry.py <action>` via ShellExecuteExW(runas) and stream its log."""
    evidence_dir = Path(evidence_dir).resolve()
    evidence_dir.mkdir(parents=True, exist_ok=True)
    token = uuid.uuid4().hex[:8]
    # Use user TEMP for IPC files so explicit user-SID ACLs apply even when
    # the workspace drive uses OWNER RIGHTS-only ACLs across UAC elevation.
    ipc_dir = Path(tempfile.mkdtemp(prefix=f"m4-uac-{action}-"))
    result_path = ipc_dir / f"{action}_{token}_result.json"
    log_path = ipc_dir / f"{action}_{token}.log"
    log_path.write_bytes(b"")
    result_path.write_bytes(b"")

    python_exe = Path(sys.executable).with_name("python.exe")
    if not python_exe.is_file():
        python_exe = Path(sys.executable)
    entry_py = ROOT / "app/entry.py"
    params = subprocess.list2cmdline([
        "-I", "-B", "-u", "-X", "utf8", str(entry_py),
        action, "--result", str(result_path), "--log", str(log_path),
    ])

    class SHELLEXECUTEINFOW(ctypes.Structure):
        _fields_ = [
            ("cbSize", wintypes.DWORD),
            ("fMask", ctypes.c_ulong),
            ("hwnd", wintypes.HWND),
            ("lpVerb", wintypes.LPCWSTR),
            ("lpFile", wintypes.LPCWSTR),
            ("lpParameters", wintypes.LPCWSTR),
            ("lpDirectory", wintypes.LPCWSTR),
            ("nShow", ctypes.c_int),
            ("hInstApp", wintypes.HINSTANCE),
            ("lpIDList", ctypes.c_void_p),
            ("lpClass", wintypes.LPCWSTR),
            ("hkeyClass", wintypes.HKEY),
            ("dwHotKey", wintypes.DWORD),
            ("hIcon", wintypes.HANDLE),
            ("hProcess", wintypes.HANDLE),
        ]

    SEE_MASK_NOCLOSEPROCESS = 0x00000040
    SW_HIDE = 0
    info = SHELLEXECUTEINFOW()
    info.cbSize = ctypes.sizeof(info)
    info.fMask = SEE_MASK_NOCLOSEPROCESS
    info.lpVerb = "runas"
    info.lpFile = str(python_exe)
    info.lpParameters = params
    info.lpDirectory = str(ROOT)
    info.nShow = SW_HIDE

    shell32 = ctypes.WinDLL("shell32", use_last_error=True)
    shell32.ShellExecuteExW.argtypes = [ctypes.POINTER(SHELLEXECUTEINFOW)]
    shell32.ShellExecuteExW.restype = wintypes.BOOL

    emit = on_line or (lambda msg: print(msg, flush=True))
    emit("正在请求 Windows 管理员授权以操作相机 USB 驱动…")
    if not shell32.ShellExecuteExW(ctypes.byref(info)):
        err = ctypes.get_last_error()
        if err == 1223:  # ERROR_CANCELLED
            raise RuntimeError("用户取消了 Windows 管理员授权，未修改驱动。")
        raise ctypes.WinError(err)

    kernel32 = ctypes.WinDLL("kernel32", use_last_error=True)
    kernel32.WaitForSingleObject.argtypes = [wintypes.HANDLE, wintypes.DWORD]
    kernel32.WaitForSingleObject.restype = wintypes.DWORD
    kernel32.GetExitCodeProcess.argtypes = [wintypes.HANDLE, ctypes.POINTER(wintypes.DWORD)]
    kernel32.GetExitCodeProcess.restype = wintypes.BOOL
    kernel32.CloseHandle.argtypes = [wintypes.HANDLE]
    kernel32.CloseHandle.restype = wintypes.BOOL

    offset = 0
    decoder = codecs.getincrementaldecoder("utf-8")(errors="replace")
    buf = ""

    def pump_log(final: bool = False):
        nonlocal offset, buf
        raw = b""
        if log_path.exists():
            try:
                with log_path.open("rb") as f:
                    f.seek(offset)
                    raw = f.read()
                    offset = f.tell()
            except OSError:
                return
        text = decoder.decode(raw, final=final)
        if text:
            buf += text
            while "\n" in buf:
                line, buf = buf.split("\n", 1)
                if line.strip():
                    emit(line.rstrip("\r"))
        if final and buf.strip():
            emit(buf.strip())
            buf = ""

    try:
        while True:
            rc = kernel32.WaitForSingleObject(info.hProcess, 250)
            pump_log(False)
            if rc == 258:  # WAIT_TIMEOUT
                continue
            if rc != 0:
                raise ctypes.WinError(ctypes.get_last_error())
            break
        exit_code = wintypes.DWORD()
        kernel32.GetExitCodeProcess(info.hProcess, ctypes.byref(exit_code))
    finally:
        kernel32.CloseHandle(info.hProcess)
    pump_log(True)

    try:
        if log_path.exists():
            try:
                (evidence_dir / log_path.name).write_bytes(log_path.read_bytes())
            except OSError:
                pass
        raw_res = result_path.read_text("utf-8").strip() if result_path.exists() else ""
        if raw_res:
            data = json.loads(raw_res)
            try:
                atomic(evidence_dir / result_path.name, data)
            except OSError:
                pass
            if data.get("passed") or data.get("phase"):
                if not data.get("passed") and data.get("error"):
                    raise RuntimeError(str(data["error"]))
                return data
            raise RuntimeError(str(data.get("error") or f"驱动操作未完成（退出码 {exit_code.value}）"))
        raise RuntimeError(f"管理员驱动进程未返回结果（退出码 {exit_code.value}），请查看日志。")
    finally:
        for p in (log_path, result_path):
            try:
                p.unlink(missing_ok=True)
            except OSError:
                pass
        try:
            ipc_dir.rmdir()
        except OSError:
            pass


# ---------------------------------------------------------------------------
# Elevated Driver Actions (Bind WinUSB / Restore USBSTOR)
# ---------------------------------------------------------------------------

def _run_tool(cmd: list[str], log_fn, *, timeout: int = 180) -> tuple[int, str, str]:
    flags = subprocess.CREATE_NO_WINDOW if os.name == "nt" else 0
    done = subprocess.run(cmd, capture_output=True, timeout=timeout, creationflags=flags)
    out = _decode_windows_output(done.stdout).strip()
    err = _decode_windows_output(done.stderr).strip()
    if out:
        for ln in out.splitlines():
            if ln.strip():
                log_fn(ln)
    if err:
        for ln in err.splitlines():
            if ln.strip():
                log_fn(ln)
    return done.returncode, out, err


def _ensure_catalog_signers_trusted(log_fn) -> list[str]:
    """Ensure the two pinned public certs from bundled .cat files are in Root & TrustedPublisher."""
    from cryptography.hazmat.primitives import hashes
    from cryptography.hazmat.primitives.serialization import Encoding, pkcs7

    certutil = str(Path(os.environ.get("SystemRoot", "C:/Windows")) / "System32/certutil.exe")
    added: list[str] = []
    for cat_name, expected_tp in PINNED_CATALOG_SIGNERS.items():
        cat_path = DRIVER_DIR / cat_name
        certs = pkcs7.load_der_pkcs7_certificates(cat_path.read_bytes())
        match = [c for c in certs if c.fingerprint(hashes.SHA1()).hex().upper() == expected_tp]
        if len(match) != 1:
            raise RuntimeError(f"驱动目录签名证书指纹不匹配：{cat_name}")
        cert_der = match[0].public_bytes(Encoding.DER)
        for store in ("Root", "TrustedPublisher"):
            rc, _, _ = _run_tool([certutil, "-verifystore", store, expected_tp], lambda _m: None, timeout=30)
            if rc == 0:
                continue
            with tempfile.NamedTemporaryFile(prefix="m4cert_", suffix=".cer", delete=False) as tf:
                tf.write(cert_der)
                cer_path = Path(tf.name)
            try:
                log_fn(f"正在添加驱动签名证书到 Windows {store} 存储（{expected_tp[:12]}…）")
                add_rc, _, _ = _run_tool([certutil, "-addstore", "-f", store, str(cer_path)], log_fn, timeout=30)
                if add_rc != 0:
                    raise RuntimeError(f"添加证书到 {store} 失败（退出码 {add_rc}）")
                added.append(f"{store}:{expected_tp}")
            finally:
                cer_path.unlink(missing_ok=True)
    return added


def _verify_bundled_driver_files() -> None:
    for rel, expected in PINNED_DRIVER_FILES.items():
        path = DRIVER_DIR / rel
        if not path.is_file():
            raise FileNotFoundError(f"缺少内置驱动文件：{rel}")
        if sha256_file(path) != expected:
            raise RuntimeError(f"内置驱动文件哈希校验失败：{rel}")


def _update_pnp_driver(hardware_id: str, inf_path: Path) -> bool:
    """Call Windows newdev.dll UpdateDriverForPlugAndPlayDevicesW; returns reboot_required."""
    newdev = ctypes.WinDLL("newdev", use_last_error=True)
    newdev.UpdateDriverForPlugAndPlayDevicesW.argtypes = [
        wintypes.HWND, wintypes.LPCWSTR, wintypes.LPCWSTR, wintypes.DWORD, ctypes.POINTER(wintypes.BOOL),
    ]
    newdev.UpdateDriverForPlugAndPlayDevicesW.restype = wintypes.BOOL
    INSTALLFLAG_FORCE = 1
    reboot = wintypes.BOOL(False)
    ok = newdev.UpdateDriverForPlugAndPlayDevicesW(None, hardware_id, str(inf_path.resolve()), INSTALLFLAG_FORCE, ctypes.byref(reboot))
    if not ok:
        raise ctypes.WinError(ctypes.get_last_error())
    return bool(reboot.value)


def _write_result_preserving_owner(path: Path, payload: dict) -> None:
    """Write result JSON in-place when pre-created so non-elevated caller keeps read ACL."""
    text = json.dumps(payload, ensure_ascii=False, indent=2) + "\n"
    if path.exists():
        with path.open("w", encoding="utf-8", newline="\n") as f:
            f.write(text)
            f.flush()
            os.fsync(f.fileno())
    else:
        atomic(path, payload)


def run_driver_bind_elevated(result_path: Path, log_path: Path) -> int:
    """Executed inside the elevated child process to install/bind M4 WinUSB drivers."""
    log_path = Path(log_path)
    result_path = Path(result_path)
    log_path.parent.mkdir(parents=True, exist_ok=True)
    result_path.parent.mkdir(parents=True, exist_ok=True)

    def log(msg: str) -> None:
        with log_path.open("a", encoding="utf-8", newline="\n") as f:
            f.write(msg + "\n")
            f.flush()

    try:
        if not is_admin():
            raise PermissionError("需要 Windows 管理员权限才能安装驱动。")
        _verify_bundled_driver_files()
        snap = inspect_camera_usb()
        if not snap["normal"] and not snap["service"]:
            raise RuntimeError("未检测到 Sony A7M4（054C:0DA5 或 054C:0336），请确认相机开机并连接。")

        _ensure_catalog_signers_trusted(log)

        pnputil = str(Path(os.environ.get("SystemRoot", "C:/Windows")) / "System32/pnputil.exe")
        normal_inf = (DRIVER_DIR / "ilce-7m4.inf").resolve()
        svc_inf = (DRIVER_DIR / "ilce-7m4-svc.inf").resolve()

        reboot = False
        log("正在向 Windows 驱动存储注册 M4 普通模式与服务模式 WinUSB 驱动包…")
        for inf in (normal_inf, svc_inf):
            rc, _, _ = _run_tool([pnputil, "/add-driver", str(inf)], log)
            if rc not in (0, 3010, 259):
                raise RuntimeError(f"pnputil 注册 {inf.name} 失败（退出码 {rc}）")
            if rc == 3010:
                reboot = True

        if snap["normal"] and snap["normal"][0]["service"].lower() not in USABLE_LIBUSB_SERVICES:
            log("正在将当前相机（054C:0DA5）切换为 WinUSB 驱动…")
            reboot |= _update_pnp_driver(r"USB\VID_054C&PID_0DA5", normal_inf)
        if snap["service"] and snap["service"][0]["service"].lower() not in USABLE_LIBUSB_SERVICES:
            log("正在将当前服务模式相机（054C:0336）绑定为 WinUSB 驱动…")
            reboot |= _update_pnp_driver(r"USB\VID_054C&PID_0336", svc_inf)

        # Wait briefly for SetupAPI to reflect the updated WinUSB service
        deadline = time.monotonic() + 8.0
        after = inspect_camera_usb()
        while time.monotonic() < deadline:
            ready, _ = is_ready_for_service(after)
            if ready:
                break
            time.sleep(0.4)
            after = inspect_camera_usb()

        ready, reason = is_ready_for_service(after)
        if not ready and not reboot:
            raise RuntimeError(f"驱动绑定后状态未就绪（{reason}），请拔插 USB 后重试。")

        res = dict(
            passed=True,
            driver_changed=True,
            reboot_required=reboot,
            ready=ready,
            body_tag=after["body_tag"],
            phase="WINDOWS_RESTART_REQUIRED" if (reboot and not ready) else "WINUSB_READY",
        )
        _write_result_preserving_owner(result_path, res)
        log("M4 WinUSB 驱动已就绪。")
        return 0
    except BaseException as err:
        log(f"驱动绑定失败：{err}")
        _write_result_preserving_owner(result_path, dict(passed=False, error=str(err)))
        return 1


def _cycle_camera_usb_port(parent_id: str, port_num: int, log_fn) -> bool:
    """Safely cycle ONLY the verified Sony 054C:0DA5 USB hub port to unblock pnputil/USBSTOR."""
    if os.name != "nt" or not parent_id or not parent_id.upper().startswith("USB\\") or not (1 <= port_num <= 255):
        return False
    import struct
    class GUID(ctypes.Structure):
        _fields_ = [("Data1", wintypes.DWORD), ("Data2", wintypes.WORD), ("Data3", wintypes.WORD), ("Data4", wintypes.BYTE * 8)]
    # GUID_DEVINTERFACE_USB_HUB = {f18a0e88-c30c-11d0-8815-00a0c906bed8}
    hub_guid = GUID(0xF18A0E88, 0xC30C, 0x11D0, (wintypes.BYTE * 8)(0x88, 0x15, 0x00, 0xA0, 0xC9, 0x06, 0xBE, 0xD8))
    cfgmgr32 = ctypes.WinDLL("cfgmgr32", use_last_error=True)
    cfgmgr32.CM_Get_Device_Interface_List_SizeW.argtypes = [ctypes.POINTER(wintypes.ULONG), ctypes.POINTER(GUID), wintypes.LPCWSTR, wintypes.ULONG]
    cfgmgr32.CM_Get_Device_Interface_List_SizeW.restype = wintypes.ULONG
    cfgmgr32.CM_Get_Device_Interface_ListW.argtypes = [ctypes.POINTER(GUID), wintypes.LPCWSTR, wintypes.LPWSTR, wintypes.ULONG, wintypes.ULONG]
    cfgmgr32.CM_Get_Device_Interface_ListW.restype = wintypes.ULONG

    length = wintypes.ULONG(0)
    if cfgmgr32.CM_Get_Device_Interface_List_SizeW(ctypes.byref(length), ctypes.byref(hub_guid), parent_id, 0) != 0 or length.value < 2:
        return False
    buf = ctypes.create_unicode_buffer(length.value)
    if cfgmgr32.CM_Get_Device_Interface_ListW(ctypes.byref(hub_guid), parent_id, buf, length.value, 0) != 0:
        return False
    hub_paths = [p for p in buf[:length.value].split("\x00") if p]
    if len(hub_paths) != 1:
        return False

    kernel32 = ctypes.WinDLL("kernel32", use_last_error=True)
    kernel32.CreateFileW.argtypes = [wintypes.LPCWSTR, wintypes.DWORD, wintypes.DWORD, ctypes.c_void_p, wintypes.DWORD, wintypes.DWORD, ctypes.c_void_p]
    kernel32.CreateFileW.restype = wintypes.HANDLE
    kernel32.DeviceIoControl.argtypes = [wintypes.HANDLE, wintypes.DWORD, ctypes.c_void_p, wintypes.DWORD, ctypes.c_void_p, wintypes.DWORD, ctypes.POINTER(wintypes.DWORD), ctypes.c_void_p]
    kernel32.DeviceIoControl.restype = wintypes.BOOL
    kernel32.CloseHandle.argtypes = [wintypes.HANDLE]
    kernel32.CloseHandle.restype = wintypes.BOOL

    INVALID_HANDLE_VALUE = ctypes.c_void_p(-1).value
    handle = kernel32.CreateFileW(hub_paths[0], 0x40000000, 3, None, 3, 0, None)
    if not handle or handle == INVALID_HANDLE_VALUE:
        return False
    try:
        info = ctypes.create_string_buffer(256)
        struct.pack_into("<I", info, 0, port_num)
        returned = wintypes.DWORD(0)
        if not kernel32.DeviceIoControl(handle, 0x00220448, info, 256, info, 256, ctypes.byref(returned), None):
            return False
        raw = info.raw[:returned.value]
        if len(raw) < 35:
            return False
        vendor, product = struct.unpack_from("<HH", raw, 12)
        is_hub = raw[24]
        conn_status = struct.unpack_from("<I", raw, 31)[0]
        if vendor != 0x054C or product != 0x0DA5 or is_hub != 0 or conn_status != 1:
            return False
        log_fn(f"正在对相机所在 USB 端口（端口 {port_num}）执行一次软重枚举以加速恢复…")
        cycle_buf = ctypes.create_string_buffer(8)
        struct.pack_into("<I", cycle_buf, 0, port_num)
        ret2 = wintypes.DWORD(0)
        return bool(kernel32.DeviceIoControl(handle, 0x00220444, cycle_buf, 8, cycle_buf, 8, ctypes.byref(ret2), None))
    finally:
        kernel32.CloseHandle(handle)


def _run_pnputil_uninstall_with_port_nudge(pnputil: str, name: str, log_fn, *, force: bool = False) -> int:
    """Run pnputil /delete-driver and pulse the camera's USB port once if Windows waits >8s after switching to USBSTOR."""
    cmd = [pnputil, "/delete-driver", name, "/uninstall"]
    if force:
        cmd.append("/force")
    flags = subprocess.CREATE_NO_WINDOW if os.name == "nt" else 0
    proc = subprocess.Popen(cmd, stdout=subprocess.PIPE, stderr=subprocess.PIPE, creationflags=flags)
    started = time.monotonic()
    nudged = False
    while proc.poll() is None:
        if not nudged and (time.monotonic() - started) >= 8.0:
            try:
                snap = inspect_camera_usb()
                if snap["normal"] and snap["normal"][0]["service"].lower() == "usbstor":
                    row = snap["normal"][0]
                    if _cycle_camera_usb_port(row.get("parent", ""), int(row.get("port", 0)), log_fn):
                        nudged = True
            except Exception:
                pass
        if (time.monotonic() - started) >= 180.0:
            proc.kill()
            raise RuntimeError(f"卸载驱动包 {name} 超时（180 秒），请拔插 USB 后重试。")
        time.sleep(0.5)
    out_b, err_b = proc.communicate(timeout=10)
    for raw in (out_b, err_b):
        txt = _decode_windows_output(raw).strip()
        if txt:
            for ln in txt.splitlines():
                if ln.strip():
                    log_fn(ln)
    return int(proc.returncode)


def run_driver_restore_elevated(result_path: Path, log_path: Path) -> int:
    """Executed inside the elevated child process to remove M4-only OEM WinUSB packages."""
    log_path = Path(log_path)
    result_path = Path(result_path)
    log_path.parent.mkdir(parents=True, exist_ok=True)
    result_path.parent.mkdir(parents=True, exist_ok=True)

    def log(msg: str) -> None:
        with log_path.open("a", encoding="utf-8", newline="\n") as f:
            f.write(msg + "\n")
            f.flush()

    try:
        if not is_admin():
            raise PermissionError("需要 Windows 管理员权限才能卸载 WinUSB 驱动。")
        pnputil = str(Path(os.environ.get("SystemRoot", "C:/Windows")) / "System32/pnputil.exe")
        packages = find_m4_oem_infs()
        removed: list[str] = []
        reboot = False
        export_root = result_path.parent / "exported_drivers"

        for pkg in packages:
            name = pkg["name"]
            exp_dir = export_root / name.removesuffix(".inf")
            exp_dir.mkdir(parents=True, exist_ok=True)
            log(f"正在备份驱动包 {name}（目标 PID: {', '.join(pkg['pids'])}）…")
            _run_tool([pnputil, "/export-driver", name, str(exp_dir)], log)
            log(f"正在卸载驱动包 {name}…")
            rc = _run_pnputil_uninstall_with_port_nudge(pnputil, name, log, force=False)
            if rc not in (0, 3010):
                log(f"常规卸载 {name} 返回 {rc}，尝试强制卸载该 M4 专属驱动包…")
                rc = _run_pnputil_uninstall_with_port_nudge(pnputil, name, log, force=True)
            if rc not in (0, 3010):
                raise RuntimeError(f"卸载驱动包 {name} 失败（退出码 {rc}）")
            removed.append(name)
            if rc == 3010:
                reboot = True

        if removed:
            log("正在触发 Windows 重新扫描 USB 设备…")
            rc, _, _ = _run_tool([pnputil, "/scan-devices"], log)
            if rc == 3010:
                reboot = True

        # Wait briefly (up to 6s) for SetupAPI to see USBSTOR if camera is plugged in;
        # never fail just because an SD card drive letter hasn't mounted yet.
        deadline = time.monotonic() + 6.0
        usbstor_seen = False
        while time.monotonic() < deadline:
            try:
                snap = inspect_camera_usb()
                if not snap["normal"]:
                    break
                if snap["normal"][0]["service"].lower() == "usbstor":
                    usbstor_seen = True
                    break
            except Exception:
                break
            time.sleep(0.5)

        phase = "USB_RESTORE_WINDOWS_RESTART" if reboot else "USB_RESTORE_COMPLETE"
        if reboot:
            msg = "已卸载 M4 WinUSB 驱动包，但 Windows 要求重启电脑后生效，请保存工作并重启电脑。"
        elif removed:
            msg = f"普通 USB 连接已恢复（已卸载 {', '.join(removed)}）。如暂未看到盘符，重新插拔 USB 线即可。"
        else:
            msg = "普通 USB 已处于正常状态，无需卸载驱动。"

        res = dict(
            passed=not reboot,
            phase=phase,
            message=msg,
            removed_packages=removed,
            reboot_required=reboot,
            usbstor_seen=usbstor_seen,
        )
        _write_result_preserving_owner(result_path, res)
        log(msg)
        return 0
    except BaseException as err:
        log(f"恢复普通 USB 失败：{err}")
        _write_result_preserving_owner(result_path, dict(passed=False, error=str(err)))
        return 1


# ---------------------------------------------------------------------------
# High-Level Public Entry Points (used by ServiceManager)
# ---------------------------------------------------------------------------

def ensure_winusb_for_service(evidence_dir: Path, *, on_line=None) -> dict:
    """Check current M4 USB driver via SetupAPI; elevate only when WinUSB isn't ready yet."""
    emit = on_line or (lambda msg: print(msg, flush=True))
    snap = inspect_camera_usb()
    if not snap["normal"] and not snap["service"]:
        others = ", ".join(f"054C:{d['pid'].upper()} ({d['name']})" for d in snap["other_sony"])
        hint = f"（当前检测到其他 Sony 设备：{others}）" if others else ""
        raise RuntimeError(f"未检测到 Sony A7M4（054C:0DA5 或 054C:0336），请开机并将 USB 连接模式设为「大容量存储 (MSC)」后重试。{hint}")

    ready, reason = is_ready_for_service(snap)
    if ready:
        mode = "service" if snap["service"] else "normal"
        svc_name = (snap["service"][0] if snap["service"] else snap["normal"][0])["service"]
        emit(f"检测到相机驱动已就绪（{svc_name}，机身 {snap['body_tag']}），跳过驱动切换与管理员授权。")
        return dict(
            passed=True,
            driver_changed=False,
            mode=mode,
            reason=reason,
            body_tag=snap["body_tag"],
            reboot_required=False,
        )

    if is_admin():
        token = uuid.uuid4().hex[:8]
        res_p = Path(evidence_dir) / f"driver_bind_{token}_result.json"
        log_p = Path(evidence_dir) / f"driver_bind_{token}.log"
        rc = run_driver_bind_elevated(res_p, log_p)
        if log_p.exists():
            for ln in log_p.read_text("utf-8", errors="replace").splitlines():
                if ln.strip():
                    emit(ln)
        data = json.loads(res_p.read_text("utf-8"))
        if rc != 0 or not data.get("passed"):
            raise RuntimeError(str(data.get("error") or "驱动安装失败"))
    else:
        data = _run_elevated_entry("driver-bind", Path(evidence_dir), on_line=emit)

    if data.get("reboot_required") and not data.get("ready"):
        raise RuntimeError("Windows 驱动变更需要重启电脑才能生效，请保存工作并重启电脑。")

    after = inspect_camera_usb()
    return dict(
        passed=True,
        driver_changed=True,
        mode="service" if after["service"] else "normal",
        body_tag=after["body_tag"],
        reboot_required=bool(data.get("reboot_required")),
    )


def restore_normal_usb(evidence_dir: Path, *, on_line=None) -> dict:
    """Remove M4-only WinUSB OEM packages and restore standard Windows USBSTOR."""
    emit = on_line or (lambda msg: print(msg, flush=True))
    packages = find_m4_oem_infs()
    snap = inspect_camera_usb() if os.name == "nt" else {"normal": [], "service": [], "other_sony": [], "body_tag": "default"}

    if not packages:
        if snap["normal"] and snap["normal"][0]["service"].lower() in USABLE_LIBUSB_SERVICES:
            emit("未在 Windows INF 目录找到专属 M4 OEM 包，但相机当前仍绑定非 USBSTOR 驱动，请检查 Zadig 或设备管理器。")
        else:
            msg = "普通 USB 已处于正常状态，无需修改驱动。"
            emit(msg)
            return dict(passed=True, phase="USB_RESTORE_COMPLETE", message=msg, removed_packages=[], reboot_required=False)

    if is_admin():
        token = uuid.uuid4().hex[:8]
        res_p = Path(evidence_dir) / f"driver_restore_{token}_result.json"
        log_p = Path(evidence_dir) / f"driver_restore_{token}.log"
        rc = run_driver_restore_elevated(res_p, log_p)
        if log_p.exists():
            for ln in log_p.read_text("utf-8", errors="replace").splitlines():
                if ln.strip():
                    emit(ln)
        data = json.loads(res_p.read_text("utf-8"))
        if rc != 0 and not data.get("phase"):
            raise RuntimeError(str(data.get("error") or "恢复普通 USB 失败"))
        return data

    return _run_elevated_entry("driver-restore", Path(evidence_dir), on_line=emit)
