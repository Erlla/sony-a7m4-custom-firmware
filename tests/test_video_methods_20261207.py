"""Offline unit tests for OpenGate & Uncropped Full-Frame 4K 60P/50P builders and manifests."""
from __future__ import annotations

import importlib.util
import json
from pathlib import Path
import py_compile
import struct
import sys

import pytest

ROOT = Path(__file__).resolve().parents[1]
OG_DIR = ROOT / "native" / "open-gate"
FF_DIR = ROOT / "native" / "uncropped-4k60-ff"


def _load_module(name: str, path: Path):
    spec = importlib.util.spec_from_file_location(name, path)
    assert spec is not None and spec.loader is not None
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


def _make_synthetic_common_uxc(count: int, first_rid: int) -> bytes:
    """Build a valid synthetic UXC\\0 common language bank."""
    stored_first = first_rid + 0x1C000000
    base = (16 + 2 * count + 3) & ~3
    header = bytearray(b"UXC\x00" + b"\x00\x00\x00\x00" + b"\x00\x00\x00\x00")
    header.extend(struct.pack("<I", count * 0x1001))
    offsets = bytearray(b"\xff\xff" * count)
    payload = bytearray()
    for i in range(count):
        if i == 0 or i == count - 1:
            rel = len(payload) // 4
            struct.pack_into("<H", offsets, 2 * i, rel)
            rec = struct.pack("<I", stored_first + i) + f"entry_{i}".encode("utf-8") + b"\x00"
            rec += bytes((-len(rec)) % 4)
            payload.extend(rec)
    pad = bytes(base - (16 + 2 * count))
    return bytes(header + offsets + pad + payload)


def _make_synthetic_uxc7(flags: int, count: int, threshold: int | None = None) -> bytes:
    """Build a valid synthetic uxc\\x07 string_*_f.uxc bank (flags=8 or flags=15)."""
    id_base = 0x1E1C6000
    block_shift = (id_base - 0x1E000000) >> 13
    if flags == 8:
        packed = count * 0x1001
        header = bytearray(b"uxc\x07" + b"\x00\x00\x00\x00")
        header.extend(struct.pack("<HHI", flags, block_shift, packed))
        table = bytearray(b"\xff\xff" * count)
        base = (16 + 2 * count + 3) & ~3
        pad = bytes(base - (16 + 2 * count))
        payload = bytearray()
        # Populate slot 0 and slot 1 as existing entries
        for idx, text in ((0, "Stock 0"), (1, "Stock 1")):
            word = len(payload) // 4
            struct.pack_into("<H", table, 2 * idx, word)
            rec = struct.pack("<I", id_base + idx) + text.encode("utf-8") + b"\x00"
            rec += bytes((-len(rec)) % 4)
            payload.extend(rec)
        return bytes(header + table + pad + payload)

    assert flags == 15 and threshold is not None
    words = threshold + 2 * (count - threshold)
    packed = (words << 12) | (count & 4095)
    header = bytearray(b"uxc\x07" + b"\x00\x00\x00\x00")
    header.extend(struct.pack("<HHII", flags, block_shift, packed, threshold))
    table = bytearray(b"\xff\xff" * threshold)
    for _ in range(count - threshold):
        table.extend(struct.pack("<I", 0xFFFF))
    base = (20 + 2 * words + 3) & ~3
    pad = bytes(base - (20 + 2 * words))
    payload = bytearray()
    for idx, text in ((0, "Stock 0"), (threshold, "Stock High")):
        word = len(payload) // 4
        if idx < threshold:
            struct.pack_into("<H", table, 2 * idx, word)
        else:
            encoded = 0x8000 | (word >> 16) | ((word & 0xFFFF) << 16)
            struct.pack_into("<I", table, 2 * threshold + 4 * (idx - threshold), encoded)
        rec = struct.pack("<I", id_base + idx) + text.encode("utf-8") + b"\x00"
        rec += bytes((-len(rec)) % 4)
        payload.extend(rec)
    return bytes(header + table + pad + payload)


def test_og_uxc_extends_all_languages_and_preserves_existing(tmp_path: Path):
    mod = _load_module("build_og_uxc", OG_DIR / "build_og_uxc.py")
    # 10 entries ending at 0x0204E88F -> next RID is 0x0204E890
    raw = _make_synthetic_common_uxc(count=10, first_rid=0x0204E886)

    for fname, expected_title in (
        ("string_simplifiedchinese.uxc", "片门全开"),
        ("string_traditionalchinese.uxc", "片門全開"),
        ("string_english.uxc", "Open Gate"),
    ):
        rid, patched = mod.extend_shared_uxc(raw, fname)
        assert rid == 0x0204E890
        parsed = mod.parse_uxc(patched)
        assert parsed[0x0204E886] == "entry_0"
        assert parsed[0x0204E88F] == "entry_9"
        assert parsed[0x0204E890] == expected_title
        assert parsed[0x0204E894] == "XAVC S 4K 3:2 24/25P"
        assert parsed[0x0204E895] == "XAVC S 5.7K 3:2 24/25P"

    # Rejects unexpected start ID unless allow_any_start=True
    wrong = _make_synthetic_common_uxc(count=4, first_rid=0x0204E800)
    with pytest.raises(ValueError, match="expected 0x204e890"):
        mod.extend_shared_uxc(wrong, "string_english.uxc")
    rid_any, _ = mod.extend_shared_uxc(wrong, "string_english.uxc", allow_any_start=True)
    assert rid_any == 0x0204E804

    # CLI end-to-end smoke test
    in_dir = tmp_path / "in"
    out_dir = tmp_path / "out"
    in_dir.mkdir()
    (in_dir / "string_english.uxc").write_bytes(raw)
    (in_dir / "string_english_f.uxc").write_bytes(b"ignored")
    report = tmp_path / "report.json"
    rc = mod.main(["--input-dir", str(in_dir), "--output-dir", str(out_dir), "--report", str(report)])
    assert rc == 0
    assert (out_dir / "string_english.uxc").exists()
    assert not (out_dir / "string_english_f.uxc").exists()
    rep = json.loads(report.read_text("utf-8"))
    assert rep["count"] == 1
    assert rep["files"][0]["start_rid"] == "0x204e890"


@pytest.mark.parametrize(
    "flags,count,threshold",
    [
        (8, 0xE10, None),
        (15, 0xE10, 0xDF0),
    ],
)
def test_ff_menu_uxc_roundtrip_and_idempotency(flags: int, count: int, threshold: int | None, tmp_path: Path):
    mod = _load_module("build_ff_menu_uxc", FF_DIR / "build_ff_menu_uxc.py")
    raw = _make_synthetic_uxc7(flags=flags, count=count, threshold=threshold)

    patched = mod.patch_ff_bank(raw)
    _, rows = mod.parse_uxc7(patched)
    assert rows[0x1E1C6000] == "Stock 0"
    assert rows[0x1E1C6E00] == "XAVC S 4K 60/50P FF"
    assert rows[0x1E1C6E01] == "XAVC HS 4K 60/50P FF"

    # Idempotent second pass
    assert mod.patch_ff_bank(patched) == patched

    # CLI end-to-end smoke test
    in_dir = tmp_path / f"in_{flags}"
    out_dir = tmp_path / f"out_{flags}"
    in_dir.mkdir()
    (in_dir / "string_english_f.uxc").write_bytes(raw)
    report = tmp_path / f"report_{flags}.json"
    rc = mod.main(["--input-dir", str(in_dir), "--output-dir", str(out_dir), "--report", str(report)])
    assert rc == 0
    rep = json.loads(report.read_text("utf-8"))
    assert rep["count"] == 1


def test_open_gate_manifest_designs_and_builders():
    manifest = json.loads((OG_DIR / "reference-layout.json").read_text("utf-8"))
    assert manifest["pure_firmware_branch"] is True
    assert manifest["runtime_injection_eliminated"] is True
    assert manifest["ap"]["menu"]["alias_4k_32"] == 5641
    assert manifest["ap"]["menu"]["alias_57k_32"] == 5642
    assert manifest["cp"]["hooks_count"] == 20
    assert manifest["mpr"]["hooks_count"] == 12
    assert manifest["avcam"]["og_hooks_count"] == 6
    assert manifest["avcam"]["ff_proxy_src0_hooks_count"] == 4

    for rel in (
        manifest["mpr"]["builder"],
        manifest["cp"]["builder"],
        manifest["dmmcfg"]["dmmwb4688_v1_design"],
        manifest["avcam"]["builder"],
    ):
        assert (ROOT / rel).exists(), f"Missing referenced file: {rel}"

    design_files = sorted((OG_DIR / "designs").glob("*.json"))
    assert len(design_files) == 9
    for p in design_files:
        data = json.loads(p.read_text("utf-8"))
        assert isinstance(data, dict)

    for script in ("build_og_cp_avcam.py", "build_og_mpr.py", "build_og_uxc.py"):
        py_compile.compile(str(OG_DIR / script), doraise=True)


def test_ff_4k60_manifest_sources_and_builders():
    manifest = json.loads((FF_DIR / "reference-layout.json").read_text("utf-8"))
    assert len(manifest["mpr"]["supported_profiles"]) == 7
    assert manifest["menu_uxc"]["banks"] == 34

    for key in ("ap", "infra", "mpr", "cp", "avcam"):
        for rel in manifest[key]["sources"]:
            assert (ROOT / rel).exists(), f"Missing referenced source: {rel}"

    for rel in (manifest["menu_uxc"]["builder"], manifest["mpr"]["builder"]):
        assert (ROOT / rel).exists(), f"Missing referenced builder: {rel}"
        py_compile.compile(str(ROOT / rel), doraise=True)
