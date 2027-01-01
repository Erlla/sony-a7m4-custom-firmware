"""macOS-native ILCE-7M4 p1 (/dev/cnflasha1) inspector, 4-site bypass planner, and restorer.

Fixes the critical Mac 1.04 omission by verifying and invoking the bundled Apple Silicon
``assets/squashfs/sqfs2tar`` and ``assets/squashfs/tar2sqfs`` binaries instead of looking
for Windows ``.exe`` executables.

Enforces every Erlla 1.04 safety invariant:
  * Exact 25,100,288 B full partition (never a partial FAT volume).
  * Exact ELF hashes, AArch64 symbol VAs, caller instructions, and vtable relocation target.
  * Preserves all non-target files, SquashFS metadata/symlinks, FAT chain allocation
    (refuses any initrd growth beyond allocated FAT clusters), and the partition tail.
  * Zero writes if any check fails.
"""
from __future__ import annotations

import copy
import hashlib
import io
import json
import os
from pathlib import Path, PurePosixPath
import shutil
import struct
import subprocess
import tarfile

from .constants import (
    ASSETS_DIR,
    FAT_BYTES,
    MAX_STAGE_BYTES,
    MAX_WINDOW_BYTES,
    MAX_WINDOWS,
    MODEL_ID_LE_INT,
    P1_BYTES,
    PINNED_ASSETS,
    resolve_asset,
)

ZERO_STUB = bytes.fromhex("00008052c0035fd6")  # mov w0, #0 ; ret
ONE_STUB = bytes.fromhex("20008052c0035fd6")   # mov w0, #1 ; ret
VERIFY_KEY_SYM = "_ZN7Updater21SignatureVerification9verifyKeyEPKc"

SD_LIB = "usr/lib/libsdfileinputupdaterapi.so"
CC_LIB = "usr/lib/libupdatercorecommon.so"

STOCK_SD_ORIG_SHA = "257164d1cdf88757b8c0e2ba08ac47b06c46007410af308b7a8571b442b00cd2"
STOCK_SD_GOOD_SHA = "f6c68faca339cadff1c1bda5aca9971fb4fcf3af5ac5150ccb6e59f489b65c75"

USER_SD_ORIG_SHA = "0624862064e43495d6291637d2e193d4656145d069550c58a4ce184bb9f5e354"
USER_SD_SIG_ONLY_SHA = "4e14e4c46d8b27505ad89593173575bc697d9bf5049d16f88bf3c0d838789d03"
USER_SD_BAD_SHA = "cd6fe3329f05e62e654b96d075e69f9ece12f1f84c49d28953fd9c4ea2d224df"
USER_SD_GOOD_SHA = "48846e295f4d46705252f9901777aac383b02c41d14c0512c45388139dea3ccb"

CC_ORIG_SHA = "b2b066b963a42d96556f811a773579eb16a0358de1b3a9206a1845c0df99bb74"
CC_GOOD_SHA = "cfe23b709f1a4feba16642729f39c9bb5f4516caa188fa67a6d31d3c1d833425"

TRUST_LABELS = {
    "stock_key_gate": "Official Sony 6.02 updater (unpatched)",
    "stock_key_version_true": "Official public key + 4-site bypass active (ready)",
    "user_key_gate": "Custom public key (4-site bypass not yet applied)",
    "sd_signature_bypass": "Custom public key + signature-only bypass (needs version gates)",
    "user_key_legacy_version_false": "Legacy version-false gate (needs upgrade to bool=1)",
    "user_key_version_true": "Custom public key + 4-site bypass active (ready)",
}


def _sha256(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def _require(ok: bool, message: str) -> None:
    if not ok:
        raise ValueError(message)


def load_profile() -> dict:
    return json.loads(resolve_asset("profile.json").read_text(encoding="utf-8"))


def verify_squashfs_tools() -> tuple[Path, Path]:
    """Locate & verify Apple Silicon sqfs2tar/tar2sqfs (bundled pinned binaries or Homebrew PATH)."""
    sqfs2tar = ASSETS_DIR / "squashfs/sqfs2tar"
    tar2sqfs = ASSETS_DIR / "squashfs/tar2sqfs"
    if sqfs2tar.is_file() and tar2sqfs.is_file():
        for rel, path in (("squashfs/sqfs2tar", sqfs2tar), ("squashfs/tar2sqfs", tar2sqfs)):
            actual = _sha256(path.read_bytes())
            expected = PINNED_ASSETS[rel]
            if actual != expected:
                raise ValueError(f"SquashFS tool SHA-256 mismatch for {rel}: {actual} != {expected}")
        return sqfs2tar, tar2sqfs

    override = os.environ.get("A7M4_MAC_SQUASHFS_DIR")
    search_dirs = [Path(override)] if override else []
    search_dirs.extend([Path("/opt/homebrew/bin"), Path("/usr/local/bin")])
    found_s = shutil.which("sqfs2tar")
    found_t = shutil.which("tar2sqfs")
    s_path = Path(found_s) if found_s else next((d / "sqfs2tar" for d in search_dirs if (d / "sqfs2tar").is_file()), None)
    t_path = Path(found_t) if found_t else next((d / "tar2sqfs" for d in search_dirs if (d / "tar2sqfs").is_file()), None)
    if s_path is None or t_path is None:
        raise FileNotFoundError(
            "Missing macOS sqfs2tar / tar2sqfs tools. Install via 'brew install squashfs-tools-ng' "
            "or place arm64 binaries in assets/squashfs/."
        )
    return s_path, t_path


def rebuild_squashfs_initrd(initrd: bytes, replacements: dict[str, bytes], work_dir: Path) -> bytes:
    """Unpack SquashFS initrd, replace target regular files in-place, and repack with arm64 tools."""
    sqfs2tar, tar2sqfs = verify_squashfs_tools()
    work_dir = Path(work_dir)
    work_dir.mkdir(parents=True, exist_ok=True)
    source_img = work_dir / "source.img"
    source_tar = work_dir / "source.tar"
    modified_tar = work_dir / "modified.tar"
    candidate_img = work_dir / "candidate.img"

    source_img.write_bytes(initrd)
    with source_tar.open("wb") as out:
        proc = subprocess.run(
            [str(sqfs2tar), "--no-skip", "--root-becomes", ".", str(source_img)],
            cwd=work_dir,
            stdout=out,
            stderr=subprocess.PIPE,
            check=False,
            timeout=120,
        )
        if proc.returncode != 0:
            raise RuntimeError(f"sqfs2tar failed (rc={proc.returncode}): {proc.stderr.decode('utf-8', 'replace')}")

    changed: set[str] = set()
    with tarfile.open(source_tar, "r:") as src, tarfile.open(modified_tar, "w", format=tarfile.PAX_FORMAT) as dst:
        for member in src:
            norm = member.name.removeprefix("./").rstrip("/")
            _require(
                not PurePosixPath(norm).is_absolute() and ".." not in PurePosixPath(norm).parts,
                f"Unsafe tar path in initrd: {member.name!r}",
            )
            cloned = copy.copy(member)
            if norm in replacements:
                _require(norm not in changed and member.isfile(), f"Patch target must be one regular file: {norm}")
                payload = replacements[norm]
                cloned.size = len(payload)
                dst.addfile(cloned, io.BytesIO(payload))
                changed.add(norm)
            else:
                dst.addfile(cloned, src.extractfile(member) if member.isfile() else None)
    _require(changed == set(replacements.keys()), f"Missing replacement targets in initrd: {set(replacements) - changed}")

    with modified_tar.open("rb") as src_stream:
        proc = subprocess.run(
            [str(tar2sqfs), "--no-skip", "--quiet", "-j", "1", "-c", "gzip", "-b", "131072", "--exportable", str(candidate_img)],
            cwd=work_dir,
            stdin=src_stream,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            check=False,
            timeout=120,
        )
        if proc.returncode != 0:
            raise RuntimeError(f"tar2sqfs failed (rc={proc.returncode}): {proc.stderr.decode('utf-8', 'replace')}")
    return candidate_img.read_bytes()


def _symbol_offset(elf, symbol: str, va: int, size: int | None = None) -> int:
    rows = [
        s
        for s in elf.get_section_by_name(".dynsym").iter_symbols()
        if s.name == symbol and s["st_shndx"] != "SHN_UNDEF"
    ]
    _require(len(rows) == 1 and rows[0]["st_value"] == va and (size is None or rows[0]["st_size"] == size),
             f"ELF symbol mapping mismatch for {symbol}")
    count = size if size is not None else 8
    segs = [
        seg
        for seg in elf.iter_segments()
        if seg["p_type"] == "PT_LOAD"
        and seg["p_vaddr"] <= va
        and (va + count <= seg["p_vaddr"] + seg["p_filesz"])
    ]
    _require(len(segs) == 1 and bool(segs[0]["p_flags"] & 1), f"Executable segment mapping mismatch for {symbol}")
    return segs[0]["p_offset"] + va - segs[0]["p_vaddr"]


def _check_vtable(elf, vtable_slot: int, expected_target: int) -> None:
    targets: list[int] = []
    for section in elf.iter_sections():
        if section["sh_type"] != "SHT_RELA":
            continue
        symbols = elf.get_section(section["sh_link"])
        for reloc in section.iter_relocations():
            if reloc["r_offset"] != vtable_slot:
                continue
            sym = symbols.get_symbol(reloc["r_info_sym"])
            if reloc["r_info_type"] == 1027:  # R_AARCH64_RELATIVE
                val = reloc["r_addend"]
            else:
                _require(sym["st_shndx"] != "SHN_UNDEF", "Undefined vtable predicate target")
                val = sym["st_value"] + reloc["r_addend"]
            targets.append(val)
    _require(targets == [expected_target], f"Version vtable target mismatch: {targets}")


def _squash_inventory(raw_initrd: bytes) -> tuple[dict, dict[str, bytes], list[list[str]]]:
    """Walk SquashFS using the exact dissect.squashfs API (fs.root, mode/uid/gid/mtime/rdev/hardlinks)."""
    from dissect.squashfs import SquashFS

    fs = SquashFS(io.BytesIO(raw_initrd))
    _require(fs.sb.xattr_id_table_start in (-1, 0xFFFFFFFFFFFFFFFF), "Unreviewed SquashFS xattrs present")
    inv: dict[str, dict] = {}
    contents: dict[str, bytes] = {}
    hardlinks: dict[int, list[str]] = {}

    def visit(node, name: str):
        row: dict[str, object] = {
            "mode": node.mode,
            "uid": node.uid,
            "gid": node.gid,
            "mtime": int(node.mtime.timestamp()),
        }
        if node.is_dir():
            row["kind"] = "dir"
        elif node.is_file():
            data = node.open().read()
            contents[name] = data
            row.update(kind="file", bytes=len(data), sha256=_sha256(data))
            hardlinks.setdefault(node.inode_number, []).append(name)
        elif node.is_symlink():
            row.update(kind="symlink", link=node.link)
        elif node.is_device():
            row.update(kind="device", rdev=node.header.rdev)
        elif node.is_ipc():
            row["kind"] = "ipc"
        else:
            raise ValueError(f"Unreviewed SquashFS special inode at {name!r}")
        _require(name not in inv, f"Duplicate SquashFS path: {name!r}")
        inv[name] = row
        if node.is_dir():
            for child in node.iterdir():
                _require(child.name not in (".", "..") and "/" not in child.name, f"Invalid SquashFS name: {child.name!r}")
                child_path = f"{name}/{child.name}".lstrip("/")
                visit(child, child_path)

    visit(fs.root, "")
    link_groups = sorted(sorted(v) for v in hardlinks.values() if len(v) > 1)
    return inv, contents, link_groups


def _map_fat_range(fat, stream, offset: int, length: int) -> list[tuple[int, int, int]]:
    base = fat.first_data_sector * fat.sector_size
    block = stream.block_size
    logical = total = 0
    spans: list[tuple[int, int, int]] = []
    for disk, count in stream._runlist:
        _require(disk is not None, "Sparse FAT run is unsupported")
        a = max(offset, logical)
        b = min(offset + length, logical + count * block)
        if b > a:
            spans.append((base + disk * block + a - logical, a - offset, b - a))
            total += b - a
        logical += count * block
    _require(total == length, "FAT write range exceeds existing allocation")
    return spans


def _allowed_fat_regions(fat) -> list[tuple[int, int, str]]:
    regions: list[tuple[int, int, str]] = []
    stream = fat.get("boot/initrd.img").open()
    alloc = sum(n * stream.block_size for _, n in stream._runlist)
    for disk, _, count in _map_fat_range(fat, stream, 0, alloc):
        regions.append((disk, count, "initrd existing allocation"))
    boot = fat.get("boot").open()
    directory = boot.read()
    hits = [i for i in range(0, len(directory) - 31, 32) if directory[i : i + 11] == b"INITRD  IMG"]
    _require(len(hits) == 1, "Ambiguous INITRD.IMG entry in /boot")
    for disk, _, count in _map_fat_range(fat, boot, hits[0] + 28, 4):
        regions.append((disk, count, "initrd directory size"))
    sums = fat.get("p1chksum").open()
    sums_len = len(sums.read())
    for disk, _, count in _map_fat_range(fat, sums, 0, sums_len):
        regions.append((disk, count, "p1chksum"))
    regions.sort(key=lambda r: r[0])
    cursor = 0
    for start, length, _ in regions:
        _require(cursor <= start < start + length <= FAT_BYTES, "Invalid or overlapping FAT allocation spans")
        cursor = start + length
    return regions


def _build_windows(original: bytes, candidate: bytes, spans: list[dict]) -> list[dict]:
    windows: list[dict] = []
    stage_bytes = 0
    for item in spans:
        start, length = item["offset"], item["length"]
        for off in range(start, start + length, MAX_WINDOW_BYTES):
            n = min(MAX_WINDOW_BYTES, start + length - off)
            a = original[off : off + n]
            b = candidate[off : off + n]
            if a == b:
                continue
            stage_bytes += 2 * n
            if len(windows) >= MAX_WINDOWS or stage_bytes > MAX_STAGE_BYTES:
                raise ValueError(
                    f"Diff windows exceed camera writer safety bounds (windows={len(windows) + 1}, stage={stage_bytes})"
                )
            windows.append(
                {
                    "offset": off,
                    "length": n,
                    "before_bytes": a,
                    "after_bytes": b,
                    "before_sha256": hashlib.sha256(a).digest(),
                    "after_sha256": hashlib.sha256(b).digest(),
                }
            )
    return windows


def _inspect_raw_p1_detailed(raw: bytes) -> tuple[dict, object, bytes, dict, dict[str, bytes], dict[str, str]]:
    from dissect.fat import FATFS
    from elftools.elf.elffile import ELFFile

    _require(
        isinstance(raw, (bytes, bytearray)) and len(raw) == P1_BYTES,
        f"Full {P1_BYTES}-byte /dev/cnflasha1 image required, got {len(raw) if isinstance(raw, (bytes, bytearray)) else 0}",
    )
    raw = bytes(raw)
    profile = load_profile()
    fat = FATFS(io.BytesIO(raw[:FAT_BYTES]))
    _require(fat.sector_size * fat.total_sectors == FAT_BYTES, "Unexpected p1 FAT geometry")

    files: dict[str, str] = {}

    def walk_fat(node, prefix: str = ""):
        for child in node.iterdir():
            if child.name in (".", ".."):
                continue
            name = prefix + child.name
            if child.is_directory():
                walk_fat(child, name + "/")
            else:
                _require(name not in files, f"Duplicate FAT path: {name}")
                files[name] = _sha256(child.open().read())

    walk_fat(fat.get("/"))
    if "dat2" in files:
        _require(fat.get("dat2").open().read() == struct.pack("<I", MODEL_ID_LE_INT), "p1 dat2 model ID is not ILCE-7M4")

    initrd = fat.get("boot/initrd.img").open().read()
    p1chksum = fat.get("p1chksum").open().read()
    initrd_md5 = hashlib.md5(initrd).hexdigest().encode("ascii")
    if "boot/vmlinux.bin" in files:
        kernel = fat.get("boot/vmlinux.bin").open().read()
        expected_sum = (
            hashlib.md5(kernel).hexdigest() + "  ./boot/vmlinux.bin\n"
            + hashlib.md5(initrd).hexdigest() + "  ./boot/initrd.img\n"
        ).encode("ascii")
        _require(p1chksum == expected_sum, "p1chksum does not match boot/vmlinux.bin + boot/initrd.img MD5")
    else:
        _require(p1chksum.count(initrd_md5) == 1, "p1chksum does not match boot/initrd.img MD5")

    inv, contents, links = _squash_inventory(initrd)
    key_bytes = contents.get("etc/VerificationKey.pem")
    _require(key_bytes is not None, "initrd missing etc/VerificationKey.pem")
    key_sha = _sha256(key_bytes)

    if key_sha == profile["stock_public_key_sha256"]:
        lineage = "stock"
        sd_states = {
            STOCK_SD_ORIG_SHA: ("stock_key_gate", False, None, CC_ORIG_SHA),
            STOCK_SD_GOOD_SHA: ("stock_key_version_true", True, 1, CC_GOOD_SHA),
        }
        good_state = "stock_key_version_true"
    elif key_sha == profile["user_public_key_sha256"]:
        lineage = "user"
        sd_states = {
            USER_SD_ORIG_SHA: ("user_key_gate", False, None, CC_ORIG_SHA),
            USER_SD_SIG_ONLY_SHA: ("sd_signature_bypass", True, None, CC_ORIG_SHA),
            USER_SD_BAD_SHA: ("user_key_legacy_version_false", True, 0, CC_GOOD_SHA),
            USER_SD_GOOD_SHA: ("user_key_version_true", True, 1, CC_GOOD_SHA),
        }
        good_state = "user_key_version_true"
    else:
        raise ValueError(f"Unrecognized updater public key SHA-256: {key_sha}")

    # Verify all 4 verifyKey libraries + SD signature/version gates + chkFirmInfo_before
    sig_gate = profile["sd_signature_gate"]
    ver_gate = profile["sd_version_gate"]
    chk_gate = profile["chkfirm_version_gate"]

    sd_bytes = contents.get(SD_LIB)
    cc_bytes = contents.get(CC_LIB)
    _require(sd_bytes is not None and cc_bytes is not None, "initrd missing reviewed updater libraries")

    sd_sha = _sha256(sd_bytes)
    _require(sd_sha in sd_states, f"Unreviewed libsdfileinputupdaterapi.so SHA-256: {sd_sha}")
    trust_state, sig_bypass, ver_bool, expected_cc_sha = sd_states[sd_sha]
    _require(_sha256(cc_bytes) == expected_cc_sha, "Mixed or unreviewed libupdatercorecommon.so state")

    for lib_name, entry in profile["libraries"].items():
        lib_bytes = contents.get("usr/lib/" + lib_name)
        _require(lib_bytes is not None, f"Missing library usr/lib/{lib_name}")
        if lib_name != sig_gate["library"]:
            want_sha = entry["original_sha256"] if lineage == "stock" else entry["patched_sha256"]
            _require(_sha256(lib_bytes) == want_sha, f"Unreviewed {lib_name} SHA-256")
        elf = ELFFile(io.BytesIO(lib_bytes))
        _require(elf.elfclass == 64 and elf.little_endian and elf["e_machine"] == "EM_AARCH64",
                 f"{lib_name} is not AArch64 little-endian ELF")
        vk_off = _symbol_offset(elf, VERIFY_KEY_SYM, entry["va"])
        want_vk = bytes.fromhex(entry["original_hex"]) if lineage == "stock" else ZERO_STUB
        _require(vk_off == entry["offset"] and lib_bytes[vk_off : vk_off + 8] == want_vk,
                 f"{lib_name} verifyKey mapping changed")
        if lib_name == sig_gate["library"]:
            sig_off = _symbol_offset(elf, sig_gate["symbol"], sig_gate["va"], sig_gate["size"])
            ver_off = _symbol_offset(elf, ver_gate["symbol"], ver_gate["va"], ver_gate["size"])
            _require(sig_off == sig_gate["offset"] and ver_off == ver_gate["offset"], "SD gate offsets differ")
            want_sig = ZERO_STUB if sig_bypass else bytes.fromhex(sig_gate["original_hex"])
            want_ver = bytes.fromhex(ver_gate["original_hex"]) if ver_bool is None else (ONE_STUB if ver_bool == 1 else ZERO_STUB)
            _require(lib_bytes[sig_off : sig_off + 8] == want_sig, "Signature gate bytes differ")
            _require(lib_bytes[ver_off : ver_off + 8] == want_ver, "Version gate bytes differ")
            caller = sig_gate["caller"]
            _require(
                lib_bytes[caller["va"] : caller["va"] + 4].hex() == caller["call_hex"]
                and lib_bytes[caller["result_va"] : caller["result_va"] + 4].hex() == caller["result_hex"],
                "Signature caller bytes differ",
            )
            ver_caller = bytes.fromhex(ver_gate["caller_hex"])
            _require(
                lib_bytes[ver_gate["caller_va"] : ver_gate["caller_va"] + len(ver_caller)] == ver_caller,
                "Version caller bytes differ",
            )
            _check_vtable(elf, ver_gate["vtable_slot"], ver_gate["va"])

    cc_elf = ELFFile(io.BytesIO(cc_bytes))
    _require(cc_elf.elfclass == 64 and cc_elf.little_endian and cc_elf["e_machine"] == "EM_AARCH64",
             "libupdatercorecommon.so is not AArch64 ELF")
    _symbol_offset(cc_elf, chk_gate["symbol"], chk_gate["va"], chk_gate["size"])
    cc_is_patched = expected_cc_sha == CC_GOOD_SHA
    for site in chk_gate["sites"]:
        want = bytes.fromhex(site["patched_hex"] if cc_is_patched else site["original_hex"])
        _require(cc_bytes[site["offset"] : site["offset"] + site["length"]] == want, "chkFirmInfo site bytes differ")

    info = {
        "lineage": lineage,
        "trust_state": trust_state,
        "trust_label": TRUST_LABELS.get(trust_state, f"{lineage}:{trust_state}"),
        "bypass_ready": trust_state == good_state,
        "p1_sha256": _sha256(raw),
        "bytes": len(raw),
        "key_sha256": key_sha,
        "initrd_sha256": _sha256(initrd),
        "p1chksum_valid": True,
        "files": files,
    }
    return info, fat, initrd, inv, contents, links


def inspect_p1(raw: bytes) -> dict:
    """Inspect a full 25,100,288 B p1 image and classify its trust/bypass state."""
    info, _, _, _, _, _ = _inspect_raw_p1_detailed(raw)
    return info


def _apply_initrd_into_p1(current_p1: bytes, fat, old_initrd: bytes, new_initrd: bytes) -> bytes:
    result = bytearray(current_p1)

    def put(stream, offset: int, value: bytes) -> None:
        for disk, start, count in _map_fat_range(fat, stream, offset, len(value)):
            _require(0 <= disk < disk + count <= FAT_BYTES, "FAT in-place write out of bounds")
            result[disk : disk + count] = value[start : start + count]

    stream = fat.get("boot/initrd.img").open()
    allocated = sum(n * stream.block_size for _, n in stream._runlist)
    _require(
        len(new_initrd) <= allocated,
        f"New initrd.img ({len(new_initrd)} B) exceeds existing FAT allocation ({allocated} B); refusing reallocation",
    )
    put(stream, 0, new_initrd + bytes(allocated - len(new_initrd)))

    boot = fat.get("boot").open()
    directory = boot.read()
    hits = [i for i in range(0, len(directory) - 31, 32) if directory[i : i + 11] == b"INITRD  IMG"]
    _require(len(hits) == 1, "Ambiguous INITRD.IMG directory entry")
    sizeoff = hits[0] + 28
    _require(struct.unpack_from("<I", directory, sizeoff)[0] == len(old_initrd), "Current initrd size mismatch")
    put(boot, sizeoff, struct.pack("<I", len(new_initrd)))

    sums = fat.get("p1chksum").open()
    old_sum = sums.read()
    old_md5 = hashlib.md5(old_initrd).hexdigest().encode("ascii")
    new_md5 = hashlib.md5(new_initrd).hexdigest().encode("ascii")
    _require(old_sum.count(old_md5) == 1, "Old initrd MD5 not unique in p1chksum")
    new_sum = old_sum.replace(old_md5, new_md5)
    _require(len(new_sum) == len(old_sum), "p1chksum length changed after MD5 update")
    put(sums, 0, new_sum)
    return bytes(result)


def plan_bypass(original_p1: bytes, work_dir: Path) -> dict:
    """Plan the 4-site bypass on a full 25,100,288 B p1 image (pure local computation)."""
    before, fat, initrd, inv, contents, links = _inspect_raw_p1_detailed(original_p1)
    if before["bypass_ready"]:
        return {
            "mode": "bypass",
            "lineage": before["lineage"],
            "before": before,
            "after": before,
            "original_p1": bytes(original_p1),
            "candidate_p1": bytes(original_p1),
            "windows": [],
            "changed_bytes": 0,
            "no_change": True,
        }

    profile = load_profile()
    sd = bytearray(contents[SD_LIB])
    sd[44016:44024] = ZERO_STUB
    sd[40916:40924] = ONE_STUB
    expected_sd = STOCK_SD_GOOD_SHA if before["lineage"] == "stock" else USER_SD_GOOD_SHA
    _require(_sha256(bytes(sd)) == expected_sd, "Patched libsdfileinputupdaterapi.so SHA-256 mismatch")

    cc = bytearray(contents[CC_LIB])
    for site in profile["chkfirm_version_gate"]["sites"]:
        cc[site["offset"] : site["offset"] + site["length"]] = bytes.fromhex(site["patched_hex"])
    _require(_sha256(bytes(cc)) == CC_GOOD_SHA, "Patched libupdatercorecommon.so SHA-256 mismatch")

    replacements = {SD_LIB: bytes(sd), CC_LIB: bytes(cc)}
    rebuilt_initrd = rebuild_squashfs_initrd(initrd, replacements, Path(work_dir) / "squash_work")

    new_inv, new_contents, new_links = _squash_inventory(rebuilt_initrd)
    expected_inv = copy.deepcopy(inv)
    for name, val in replacements.items():
        expected_inv[name].update(bytes=len(val), sha256=_sha256(val))
    _require(new_inv == expected_inv and new_links == links, "Unexpected SquashFS metadata or symlink delta")
    _require(new_contents == {**contents, **replacements}, "Unexpected SquashFS file contents delta")

    candidate = _apply_initrd_into_p1(original_p1, fat, initrd, rebuilt_initrd)
    after = inspect_p1(candidate)
    _require(after["bypass_ready"], "Candidate p1 failed post-plan bypass verification")
    _require(original_p1[FAT_BYTES:] == candidate[FAT_BYTES:], "Partition tail changed unexpectedly")

    keep = lambda f: {k: v for k, v in f.items() if k not in ("boot/initrd.img", "p1chksum")}
    _require(keep(before["files"]) == keep(after["files"]), "Unexpected non-initrd FAT file changed")

    spans: list[dict] = []
    cursor = 0
    for start, length, purpose in _allowed_fat_regions(fat):
        _require(original_p1[cursor:start] == candidate[cursor:start], "Unexpected delta outside allowed FAT regions")
        spans.append({"offset": start, "length": length, "purpose": purpose})
        cursor = start + length
    _require(original_p1[cursor:] == candidate[cursor:], "Unexpected delta after final FAT region")

    windows = _build_windows(original_p1, candidate, spans)
    changed_bytes = sum(1 for a, b in zip(original_p1, candidate) if a != b)
    return {
        "mode": "bypass",
        "lineage": before["lineage"],
        "before": before,
        "after": after,
        "original_p1": bytes(original_p1),
        "candidate_p1": candidate,
        "windows": windows,
        "changed_bytes": changed_bytes,
        "no_change": len(windows) == 0,
    }


def plan_restore(current_p1: bytes, backup_bytes: bytes) -> dict:
    """Plan an in-place FAT restore of boot/initrd.img + p1chksum from a local p1 backup."""
    before, fat, old_initrd, _, _, _ = _inspect_raw_p1_detailed(current_p1)
    if len(backup_bytes) == P1_BYTES:
        b_info, _, backup_initrd, _, _, _ = _inspect_raw_p1_detailed(backup_bytes)
        source_desc = f"Full p1 backup ({b_info['trust_label']})"
    elif len(backup_bytes) == FAT_BYTES:
        padded = bytes(backup_bytes) + current_p1[FAT_BYTES:]
        b_info, _, backup_initrd, _, _, _ = _inspect_raw_p1_detailed(padded)
        source_desc = f"FAT volume backup ({b_info['trust_label']})"
    elif len(backup_bytes) >= 96 and backup_bytes[:4] == b"hsqs":
        backup_initrd = bytes(backup_bytes)
        source_desc = "Standalone SquashFS initrd.img backup"
    else:
        raise ValueError("Unrecognized backup file (expected 25,100,288 B p1.bin, 19,377,152 B FAT volume, or SquashFS initrd.img)")

    if old_initrd == backup_initrd:
        return {
            "mode": "restore",
            "source_desc": source_desc,
            "lineage": before["lineage"],
            "before": before,
            "after": before,
            "original_p1": bytes(current_p1),
            "candidate_p1": bytes(current_p1),
            "windows": [],
            "changed_bytes": 0,
            "no_change": True,
        }

    candidate = _apply_initrd_into_p1(current_p1, fat, old_initrd, backup_initrd)
    after = inspect_p1(candidate)
    _require(current_p1[FAT_BYTES:] == candidate[FAT_BYTES:], "Partition tail changed during restore planning")

    spans: list[dict] = []
    cursor = 0
    for start, length, purpose in _allowed_fat_regions(fat):
        _require(current_p1[cursor:start] == candidate[cursor:start], "Unexpected delta outside allowed FAT regions")
        spans.append({"offset": start, "length": length, "purpose": purpose})
        cursor = start + length
    _require(current_p1[cursor:] == candidate[cursor:], "Unexpected delta after final FAT region")

    windows = _build_windows(current_p1, candidate, spans)
    changed_bytes = sum(1 for a, b in zip(current_p1, candidate) if a != b)
    return {
        "mode": "restore",
        "source_desc": source_desc,
        "lineage": after["lineage"],
        "before": before,
        "after": after,
        "original_p1": bytes(current_p1),
        "candidate_p1": candidate,
        "windows": windows,
        "changed_bytes": changed_bytes,
        "no_change": len(windows) == 0,
    }
