"""Offline unit tests for 2026-12-07 published methods (synthetic data only)."""
import importlib.util
from pathlib import Path
import struct

import pytest

from tools.bodydata_verifykey import config as vk_config
from tools.bodydata_verifykey import elfpatch, fdat, keys as vk_keys, squash as vk_squash

ROOT = Path(__file__).resolve().parents[1]


def _load_rename_uxc():
    spec = importlib.util.spec_from_file_location(
        "rename_uxc", ROOT / "native/custom-lut/fn-menu/rename_uxc.py"
    )
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


def _build_synthetic_uxc(first_sid: int, strings: list[str | None]) -> bytes:
    count = len(strings)
    base = (16 + 2 * count + 3) & ~3
    header = bytearray(b"UXC\x00" + bytes(8) + struct.pack("<I", count * 0x1001))
    header.extend(b"\xff\xff" * count)
    header.extend(bytes(base - len(header)))
    body = bytearray()
    for i, text in enumerate(strings):
        if text is None:
            continue
        assert len(body) % 4 == 0
        rel = len(body) // 4
        struct.pack_into("<H", header, 16 + 2 * i, rel)
        rec = struct.pack("<I", 0x1C000000 + first_sid + i) + text.encode("utf-8") + b"\x00"
        pad = (-len(rec)) % 4
        body.extend(rec + bytes(pad))
    return bytes(header + body)


def test_rename_uxc_preserves_all_other_strings_and_all_34_languages(tmp_path):
    mod = _load_rename_uxc()
    names = mod.load_names()
    assert len(names) == 34
    assert names["simplifiedchinese"] == "自定义创意外观"
    assert names["english"] == "Custom Creative Look"

    # Synthetic common UXC containing 0x0204E85E and adjacent strings
    common_raw = _build_synthetic_uxc(0x0204E85D, ["Before", "Custom LUTs", None, "After"])
    common_out = mod.replace_uxc_string(common_raw, mod.COMMON_TITLE_ID, names["english"])
    assert len(common_out) >= len(common_raw)
    parsed = mod.parse_uxc_strings(common_out)
    assert parsed == {
        0x0204E85D: "Before",
        0x0204E85E: "Custom Creative Look",
        0x0204E860: "After",
    }

    # Directory batch mode on synthetic common + horizontal/vertical banks
    src_dir = tmp_path / "in"
    dst_dir = tmp_path / "out"
    src_dir.mkdir()
    (src_dir / "string_english.uxc").write_bytes(common_raw)
    hv_raw = _build_synthetic_uxc(0x0200AB74, ["Other", "\ue662自定义LUTS", "Tail"])
    (src_dir / "string_simplifiedchinese_horizontal.uxc").write_bytes(hv_raw)
    (src_dir / "string_simplifiedchinese_vertical.uxc").write_bytes(hv_raw)

    rows = mod.rename_directory(src_dir, dst_dir)
    assert len(rows) == 3
    hv_parsed = mod.parse_uxc_strings((dst_dir / "string_simplifiedchinese_horizontal.uxc").read_bytes())
    assert hv_parsed[mod.HV_TITLE_ID] == "\ue662自定义创意外观"
    assert hv_parsed[0x0200AB74] == "Other"
    assert hv_parsed[0x0200AB76] == "Tail"


def test_bodydata_verifykey_defaults_and_pair_check():
    assert Path(vk_config.KEY_DIR).resolve() == (ROOT / "keys/published").resolve()
    pair = vk_keys.check_pair(vk_config.DEFAULT_PRIV_PEM, vk_config.DEFAULT_PUB_PEM)
    assert pair["same"] is True
    assert pair["bits"] == 2048


def test_bodydata_verifykey_fdat_frame_roundtrip_and_elfpatch():
    payload = b"synthetic-payload-" * 80
    final_size = len(payload) - 1020
    packed = fdat.pack_frames(payload, n_frames=2, final_frame_index=1, final_size=final_size, is_final_chunk=True)
    assert len(packed) == 2048
    p0, flags0, len0 = fdat.split_frame(packed[:1024])
    p1, flags1, len1 = fdat.split_frame(packed[1024:])
    assert (p0, flags0 & 0x8000, len0) == (payload[:1020], 0, 1020)
    assert (p1, flags1 & 0x8000, len1) == (payload[1020:], 0x8000, final_size)

    # Synthetic minimal 64-bit LE ELF header (no section table) using known-offset fallback
    off = vk_config.KNOWN_VK_OFFSETS["usr/lib/libseninputupdaterapi.so"]
    blob = bytearray(off + 32)
    blob[:6] = b"\x7fELF\x02\x01"
    blob[off:off + 4] = bytes.fromhex("fd7bb2a9")
    patched, info = elfpatch.patch_verifykey(bytes(blob), known_offset=off)
    assert info["status"] == "patched"
    assert info["locator"] == "known-offset"
    assert patched[off:off + 8] == vk_config.STUB
    patched2, info2 = elfpatch.patch_verifykey(patched, known_offset=off)
    assert info2["status"] == "already"
    assert patched2 == patched

    # Unknown prologue refused without force
    bad = bytearray(off + 32)
    bad[:6] = b"\x7fELF\x02\x01"
    bad[off:off + 4] = b"\xde\xad\xbe\xef"
    with pytest.raises(elfpatch.ElfError):
        elfpatch.patch_verifykey(bytes(bad), known_offset=off)


def test_bodydata_verifykey_tools_dir_env_override(tmp_path, monkeypatch):
    for name in vk_squash.TOOL_FILES:
        (tmp_path / name).write_bytes(b"synthetic")
    monkeypatch.setenv("A7M4_SQUASHFS_DIR", str(tmp_path))
    assert vk_squash.resolve_tools_dir() == str(tmp_path)


def test_shell_access_bounded_ram_log_script_contract():
    script = (ROOT / "native/shell-access/ssh_log_service.sh").read_text("utf-8")
    assert "/tmp_wbshd/ssh" in script
    assert "ssh_log_limit=131072" in script
    assert "sshd5.previous.log" in script
    assert "/proc/self/mountinfo" in script
    assert "/usr/sbin/sshd -D -e -f /usr/ssh/sshd_config" in script
    assert "G:" not in script
