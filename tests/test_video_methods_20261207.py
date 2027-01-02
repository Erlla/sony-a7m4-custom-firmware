"""Offline unit tests for video/stills firmware methods (Methods 06..37), UXC builders & native manifests."""
from __future__ import annotations

import importlib.util
import json
from pathlib import Path
import py_compile
import shutil
import struct
import sys

import pytest

ROOT = Path(__file__).resolve().parents[1]
OG_DIR = ROOT / "native" / "open-gate"
FF_DIR = ROOT / "native" / "uncropped-4k60-ff"
POPUP_DIR = ROOT / "native" / "suppress-ntsc-pal-popup"
SPEED_DIR = ROOT / "native" / "bypass-media-speed-check"


def _load_module(name: str, path: Path):
    spec = importlib.util.spec_from_file_location(name, path)
    assert spec is not None and spec.loader is not None
    mod = importlib.util.module_from_spec(spec)
    sys.modules[name] = mod
    spec.loader.exec_module(mod)
    return mod


def _make_synthetic_common_uxc(count: int, first_rid: int, *, magic: bytes = b"uxc\x07") -> bytes:
    """Build a valid synthetic common UXC bank with exact libObj.so odd/even h3 encoding."""
    stored_first = first_rid + 0x1C000000
    base = (16 + 2 * count + 3) & ~3
    h3 = (((count + 1) // 2) << 13) | count
    header = bytearray(magic + b"\x00\x00\x00\x00" + b"\x00\x00\x00\x00")
    header.extend(struct.pack("<I", h3))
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


def _make_multi_seg_elf(segments: list[tuple[int, int, dict[int, bytes]]]) -> bytes:
    """Build a minimal ELF64 LE binary with multiple PT_LOAD segments populated with test words."""
    phnum = len(segments)
    ehdr = bytearray(64)
    ehdr[0:4] = b"\x7fELF"
    ehdr[4] = 2  # ELFCLASS64
    ehdr[5] = 1  # ELFDATA2LSB
    ehdr[6] = 1  # EV_CURRENT
    struct.pack_into("<HHIQQQIHHHHHH", ehdr, 16, 3, 183, 1, 0, 64, 0, 0, 64, 56, phnum, 64, 0, 0)

    phdrs = bytearray()
    body = bytearray()
    cur_off = 0x1000
    for seg_va, seg_size, writes in segments:
        phdrs.extend(struct.pack("<IIQQQQQQ", 1, 5, cur_off, seg_va, seg_va, seg_size, seg_size, 0x1000))
        seg_buf = bytearray(seg_size)
        for va, data in writes.items():
            rel = va - seg_va
            seg_buf[rel:rel + len(data)] = data
        body.extend(seg_buf)
        cur_off += seg_size

    out = bytearray(0x1000)
    out[0:64] = ehdr
    out[64:64 + len(phdrs)] = phdrs
    out.extend(body)
    return bytes(out)


def test_og_uxc_extends_all_languages_and_preserves_existing(tmp_path: Path):
    mod = _load_module("build_og_uxc", OG_DIR / "build_og_uxc.py")
    raw = _make_synthetic_common_uxc(count=10, first_rid=0x0204E886)

    for fname, expected_title, expected_pp, expected_proxy, expected_58k_ntsc in (
        (
            "string_simplifiedchinese.uxc",
            "片门全开",
            "已开启图片配置文件，自定义创意外观不会生效",
            "代理录制开启后无法使用片门全开功能",
            "当前为NTSC制式，请切换至PAL制式以使用5.8K超采功能",
        ),
        (
            "string_traditionalchinese.uxc",
            "片門全開",
            "已開啟相片設定檔，自訂風格外觀不會生效",
            "代理錄製開啟後無法使用片門全開功能",
            "當前為NTSC制式，請切換至PAL制式以使用5.8K超採功能",
        ),
        (
            "string_english.uxc",
            "Open Gate",
            "Picture Profile On: Look inactive",
            "Cannot use Open Gate when\nProxy Recording is On.",
            "5.8K oversampling requires PAL.\nSwitch NTSC/PAL Selector to PAL.",
        ),
    ):
        rid, patched = mod.extend_shared_uxc(raw, fname)
        assert rid == 0x0204E890
        assert len(patched) % 4 == 0
        parsed = mod.parse_uxc(patched)
        assert parsed[0x0204E886] == "entry_0"
        assert parsed[0x0204E88F] == "entry_9"
        assert parsed[0x0204E890] == expected_title
        assert parsed[0x0204E894] == "XAVC S 4K OG"
        assert parsed[0x0204E895] == "XAVC S 5.7K OG"
        assert parsed[0x0204E896] == "XAVC HS 3.5K OG"
        assert parsed[0x0204E897] == "XAVC S 3.5K OG"
        assert parsed[0x0204E898] == "XAVC S 3.5K->HD"
        assert parsed[0x0204E899] == "XAVC HS 3.5K->HD"
        assert parsed[0x0204E89A] == expected_pp
        assert parsed[0x0204E89B] == expected_proxy
        assert parsed[0x0204E89C] == "XAVC HS 5.8K->4K"
        assert parsed[0x0204E89D] == "XAVC S-I 5.8K->HD"
        assert parsed[0x0204E89E] == expected_58k_ntsc
        assert parsed[0x0204E89F] in ("屏幕校色", "螢幕校色", "LCD Calibration")
        assert parsed[0x0204E8A1] in ("开始调色", "開始調色", "Start Calibration")
        assert parsed[0x0204E8A3] in ("恢复出厂色彩", "恢復原廠色彩", "Reset to Stock")

    # Regression check: odd total count (10 + 21 = 31) and even total count (9 + 21 = 30) both compute exact data_base.
    odd_total_count, odd_total_base, _ = mod.uxc_layout(patched)
    assert odd_total_count == 31
    assert odd_total_base == 80
    raw_odd = _make_synthetic_common_uxc(count=9, first_rid=0x0204E887, magic=b"UXC\x00")
    rid_odd, patched_odd = mod.extend_shared_uxc(raw_odd, "string_english.uxc")
    assert rid_odd == 0x0204E890
    even_total_count, even_total_base, _ = mod.uxc_layout(patched_odd)
    assert even_total_count == 30
    assert even_total_base == 76
    parsed_odd = mod.parse_uxc(patched_odd)
    assert parsed_odd[0x0204E887] == "entry_0"
    assert parsed_odd[0x0204E88F] == "entry_8"
    assert parsed_odd[0x0204E89B] == "Cannot use Open Gate when\nProxy Recording is On."
    assert parsed_odd[0x0204E89E] == "5.8K oversampling requires PAL.\nSwitch NTSC/PAL Selector to PAL."
    assert parsed_odd[0x0204E89F] == "LCD Calibration"
    assert parsed_odd[0x0204E8A4] == "Clear saved calibration and restore stock LCD colors."

    wrong = _make_synthetic_common_uxc(count=4, first_rid=0x0204E800)
    with pytest.raises(ValueError, match="expected 0x204e890"):
        mod.extend_shared_uxc(wrong, "string_english.uxc")
    rid_any, _ = mod.extend_shared_uxc(wrong, "string_english.uxc", allow_any_start=True)
    assert rid_any == 0x0204E804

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


def test_hs_hd_icon_ldec_roundtrip():
    mod = _load_module("build_hs_hd_icon_uxc", OG_DIR / "build_hs_hd_icon_uxc.py")
    # Synthetic 96x32 RGBA4444 image (6144 bytes > 4096 -> spans 2 LDEC blocks)
    px = bytearray(96 * 32 * 2)
    for y in range(32):
        for x in range(96):
            val = 0xFFFF if (10 <= x <= 30 and 8 <= y <= 24) else (0xF84F if (60 <= x <= 84 and 10 <= y <= 22) else 0x0000)
            struct.pack_into("<H", px, (y * 96 + x) * 2, val)
    enc = mod.ldec_encode(bytes(px))
    assert len(enc) < len(px)
    dec, end_p = mod.ldec_decode(enc)
    assert dec == bytes(px) and end_p == len(enc)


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
    assert rows[0x1E1C6E00] == "XAVC S 4K FF"
    assert rows[0x1E1C6E01] == "XAVC HS 4K FF"
    assert mod.patch_ff_bank(patched) == patched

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
    assert manifest["ap"]["menu"]["rows"] == 23
    assert manifest["ap"]["menu"]["alias_4k_32"] == 5641
    assert manifest["ap"]["menu"]["alias_35k_hs_og"] == 5643
    assert manifest["ap"]["menu"]["alias_35k_hs_hd"] == 5646
    assert manifest["ap"]["menu"]["alias_58k_hs_4k"] == 5650
    assert manifest["ap"]["menu"]["alias_58k_si_hd"] == 5651
    assert manifest["ap"]["menu"]["mr_slots_persistence"] == "/setting/og_mr_slots.dat"
    assert "0x5973f28" in manifest["ap"]["fps_lock_rela_hooks"]
    assert "0x596feb8" in manifest["ap"]["fps_lock_rela_hooks"]
    assert "0x5977088" in manifest["ap"]["fps_lock_rela_hooks"]
    assert set(manifest["ap"]["apsc_exclusion_rela_hooks"].keys()) == {
        "0x5916030", "0x510e5e0", "0x510e5e8", "0x510e5f0"
    }
    assert "0x35990c4" in manifest["ap"]["panel_vdf_and_media_hooks"]
    assert "0x2598514" in manifest["ap"]["panel_vdf_and_media_hooks"]
    assert "0x25ca0c0" in manifest["ap"]["panel_vdf_and_media_hooks"]
    assert manifest["ap"]["native_bindings"]["native_exposure_mode"] == "0x2909cc8"
    assert manifest["ap"]["native_bindings"]["previous_toggle_super_35mm"] == "0x2598470"
    assert manifest["ap"]["native_bindings"]["previous_set_super_35mm"] == "0x25c9f90"
    assert manifest["ap"]["menu"]["uxc_pp_lut_inactive_id"] == "0x0204e89a"
    assert manifest["ap"]["menu"]["uxc_proxy_og_caution_id"] == "0x0204e89b"
    assert manifest["ap"]["menu"]["uxc_58k_hs_4k_label_id"] == "0x0204e89c"
    assert manifest["ap"]["menu"]["uxc_58k_si_hd_label_id"] == "0x0204e89d"
    assert manifest["ap"]["menu"]["uxc_58k_ntsc_caution_id"] == "0x0204e89e"
    assert manifest["ap"]["menu"]["photo_mode_selection_enabled"] is True
    assert (ROOT / manifest["ap"]["native_3d_lut_uipc_and_menu"]["source"]).exists()
    assert manifest["ap"]["native_3d_lut_uipc_and_menu"]["storage_path"] == "/log/lut"
    assert manifest["ap"]["native_3d_lut_uipc_and_menu"]["clut_module_migrated_strings_count"] == 12
    assert manifest["ap"]["native_3d_lut_uipc_and_menu"]["delete_cleanup_hook"]["0x3527420"] == "port_user_lut_delete_cleanup"
    assert manifest["ap"]["infra_sync_serialization_hooks"]["target_fn"] == "0x35ed6e0"
    assert manifest["ap"]["infra_sync_serialization_hooks"]["0x35ed798"]["entry"] == "port_infra_sync_enter"
    assert manifest["ap"]["infra_sync_serialization_hooks"]["0x35ed8e4"]["entry"] == "port_infra_sync_exit"
    assert manifest["ap"]["native_bindings"]["stock_mutex_lock_183b6d4"] == "0x183b6d4"
    assert manifest["ap"]["native_bindings"]["stock_unique_lock_dtor_183b730"] == "0x183b730"
    assert manifest["ap"]["native_bindings"]["infra_sync_enter_cont"] == "0x35ed79c"
    assert manifest["ap"]["native_bindings"]["infra_sync_skip_rbtree"] == "0x35ed858"
    vfx_src = (OG_DIR / "vfx_mlut.c").read_text("utf-8")
    assert "0x00549D64u" in vfx_src and "((fn_mtx_t)0x00549F50u)" not in vfx_src
    assert "g[0x200u / 4u] != 0u" in vfx_src
    assert "k60_4kff_apply_4slot" in vfx_src and "k60_4kff_tcalc_patch" in vfx_src
    evb_src = (OG_DIR / "src" / "ap" / "event_bridge.S").read_text("utf-8")
    assert "port_infra_sync_enter:" in evb_src and "port_infra_sync_exit:" in evb_src and "og_infra_sync_mtx:" in evb_src
    assert "og_remote_presenter_is_menu_supported_hook:" in evb_src
    rp_hook = manifest["ap"]["remote_presenter_menu_filter_hook"]
    assert rp_hook["hook_va"] == "0x024506b8"
    assert rp_hook["entry"] == "og_remote_presenter_is_menu_supported_hook"
    assert rp_hook["filtered_pub_ids_count"] == 12
    assert len(rp_hook["filtered_pub_ids"]) == 12
    assert rp_hook["on_camera_verified"] is True
    dual_paths = manifest["ap"]["media_dual_paths"]
    assert dual_paths["on_camera_verified"] is True
    for rel in dual_paths["sources"]:
        assert (ROOT / rel).exists(), f"Missing dual-path source: {rel}"
    assert len(dual_paths["hooks"]) == 6
    for va in ("0x34b84dc", "0x317ac44", "0x34ba614", "0x34ba54c"):
        assert va in manifest["ap"]["str_power_lifecycle_hooks"]
    assert manifest["ap"]["cdng_res_menu_expansion"]["mid32_rows"] == 6
    assert set(manifest["ap"]["album_playback_3d_lut_hooks"].keys()) == {
        "0x35bf0d4", "0x35bf0e4", "0x35bf358", "0x31c4044"
    }
    assert manifest["cp"]["cp_ext_vfx_mlut_and_58k"]["log_split_4kff_routing"]["on_camera_verified"] is True
    ss_gate8 = manifest["cp"]["cp_ext_vfx_mlut_and_58k"]["stream_select_tailcall_gate8"]
    assert ss_gate8["hook_va"] == "0x00a1e48e"
    assert ss_gate8["trampoline"] == "k60_stream_select"
    assert ss_gate8["stock_tail_target"] == "0x0042feb5"
    assert ss_gate8["r356_gate8_va"] == "0x00112a8e"
    assert ss_gate8["on_camera_verified"] is True
    assert manifest["uxc"]["movie_format_names"] == {
        "0x021c6e00": "XAVC S 4K FF",
        "0x021c6e01": "XAVC HS 4K FF",
        "0x0204e894": "XAVC S 4K OG",
        "0x0204e895": "XAVC S 5.7K OG",
        "0x0204e898": "XAVC S 3.5K->HD",
        "0x0204e899": "XAVC HS 3.5K->HD",
    }
    assert manifest["ap"]["native_3d_lut_uipc_and_menu"]["haita_prmid_count"] == 11
    assert manifest["ap"]["native_3d_lut_uipc_and_menu"]["custcl_inhibit_and_caution_hooks"]["0x01c0ec78"] == "port_custcl_disabled_caution"
    assert manifest["ap"]["hs58k_pal50p_wire_hooks"]["ntsc_caution_uxc_id"] == "0x0204e89e"
    assert manifest["ap"]["slim_runtime"]["event_log_writer_removed"] is True
    assert manifest["ap"]["slim_runtime"]["tick_hz"] == 50
    assert (ROOT / manifest["ap"]["slim_runtime"]["tick_worker_source"]).exists()
    assert (ROOT / manifest["ap"]["lineage_reclaim_hooks"]["source"]).exists()
    assert (ROOT / manifest["cp"]["ddx_bad_pixel_correction"]["source"]).exists()
    assert manifest["cp"]["r324_slowshutter_guard"]["hook_va"] == "0x0010e66c"
    assert manifest["cp"]["cp_ext_vfx_mlut_and_58k"]["mlut_hooks_count"] == 15
    for rel in manifest["cp"]["cp_ext_vfx_mlut_and_58k"]["sources"]:
        assert (ROOT / rel).exists(), f"Missing CP ext source: {rel}"
    assert manifest["dmmcfg"]["pool_0xaa"]["buffers"] == 8
    assert manifest["dmmcfg"]["pool_0xaa"]["parent"] == "0x712"
    assert manifest["cp"]["hooks_count"] == 51
    assert manifest["cp"]["xn_protected_range"] == "0x0011c000..0x0011e000"
    assert "0x449274" in manifest["cp"]["clock_control_guard_hooks"]
    assert "0x44e392" in manifest["cp"]["clock_control_guard_hooks"]
    assert manifest["cp"]["rw_shadow_pool"]["sgc_l"] == "0x01566840"
    assert manifest["cp"]["rw_shadow_pool"]["sgc_r"] == "0x01567400"
    assert manifest["cp"]["rw_shadow_pool"]["drec_cache"] == "0x00117180"
    assert manifest["cp"]["rw_shadow_pool"]["drec_lock"] == "0x0011718c"
    assert manifest["ap"]["native_bindings"]["native_movie_rec_media_get"] == "0x28f54c0"
    assert manifest["mpr"]["hooks_count"] == 34
    assert manifest["mpr"]["comb8_mask_patches"] == 8
    assert manifest["avcam"]["synthetic_descriptors"] == 171
    assert manifest["avcam"]["hevc_profiles"] == 88
    assert manifest["avcam"]["avc_profiles"] == 83

    for rel in (
        manifest["mpr"]["builder"],
        manifest["cp"]["builder"],
        manifest["dmmcfg"]["dmmwb4688_v1_design"],
        manifest["avcam"]["builder"],
        manifest["uxc"]["string_builder"],
        manifest["uxc"]["hs_hd_icon_builder"],
    ):
        assert (ROOT / rel).exists(), f"Missing referenced file: {rel}"

    design_files = sorted((OG_DIR / "designs").glob("*.json"))
    assert len(design_files) == 9
    for p in design_files:
        assert isinstance(json.loads(p.read_text("utf-8")), dict)

    for script in ("build_og_cp_avcam.py", "build_og_mpr.py", "build_og_uxc.py", "build_hs_hd_icon_uxc.py"):
        py_compile.compile(str(OG_DIR / script), doraise=True)


def test_ff_4k60_manifest_sources_and_builders():
    manifest = json.loads((FF_DIR / "reference-layout.json").read_text("utf-8"))
    assert len(manifest["mpr"]["supported_profiles"]) == 10
    assert manifest["cp"]["drive_mode_stby"] == "0x5002"
    assert manifest["menu_uxc"]["banks"] == 34
    assert [e["title"] for e in manifest["menu_uxc"]["entries"]] == ["XAVC S 4K FF", "XAVC HS 4K FF"]
    assert manifest["ap"]["key_hooks"]["r357_menu34_array_pinned_va"] == "0x9382de0"
    assert "k60_4kff_apply_4slot" in manifest["cp_pipeline_integration"]["log_split_src2"]
    assert "k60_stream_select" in manifest["cp_pipeline_integration"]["stream_select_gate8_tailcall"]

    for key in ("ap", "infra", "mpr", "cp", "avcam"):
        for rel in manifest[key]["sources"]:
            assert (ROOT / rel).exists(), f"Missing referenced source: {rel}"

    for rel in (manifest["menu_uxc"]["builder"], manifest["mpr"]["builder"]):
        assert (ROOT / rel).exists(), f"Missing referenced builder: {rel}"
        py_compile.compile(str(ROOT / rel), doraise=True)


def test_suppress_popups_patcher_all_modes(tmp_path: Path):
    manifest = json.loads((POPUP_DIR / "reference-layout.json").read_text("utf-8"))
    assert len(manifest["patches"]) == 2
    assert len(manifest["hs10bit_patches"]) == 31
    assert (ROOT / manifest["patcher"]).exists()
    py_compile.compile(str(ROOT / manifest["patcher"]), doraise=True)

    mod = _load_module("patch_ntsc_pal_popup", POPUP_DIR / "patch_ntsc_pal_popup.py")
    stock = _make_multi_seg_elf([
        (0x01B49000, 0x4000, {va: orig for va, orig, _, _ in mod.HS10BIT_SITES if 0x01B49000 <= va < 0x01B4D000}),
        (0x01CDD000, 0x1000, {va: orig for va, orig, _, _ in mod.HS10BIT_SITES if 0x01CDD000 <= va < 0x01CDE000}),
        (0x02108000, 0x2000, {va: orig for va, orig, _, _ in mod.NTSC_PAL_SITES}),
        (0x04066000, 0x14000, {va: orig for va, orig, _, _ in mod.HS10BIT_SITES if 0x04066000 <= va < 0x0407A000}),
    ])

    assert mod.inspect_appfw(stock, mode="all")["status"] == "stock"

    # Mode: ntsc-pal only (2 sites)
    p_np, s_np = mod.patch_appfw_bytes(stock, mode="ntsc-pal")
    assert len(s_np["edits"]) == 2
    assert mod.inspect_appfw(p_np, mode="ntsc-pal")["status"] == "patched"
    assert mod.inspect_appfw(p_np, mode="hs10bit")["status"] == "stock"
    assert mod.inspect_appfw(p_np, mode="all")["status"] == "partial"

    # Mode: hs10bit only (31 sites)
    p_hs, s_hs = mod.patch_appfw_bytes(stock, mode="hs10bit")
    assert len(s_hs["edits"]) == 31
    assert mod.inspect_appfw(p_hs, mode="hs10bit")["status"] == "patched"
    assert mod.inspect_appfw(p_hs, mode="ntsc-pal")["status"] == "stock"

    # Mode: all (33 sites)
    p_all, s_all = mod.patch_appfw_bytes(stock, mode="all")
    assert len(s_all["edits"]) == 33
    assert mod.inspect_appfw(p_all, mode="all")["status"] == "patched"
    with pytest.raises(ValueError, match="Unexpected bytes"):
        mod.patch_appfw_bytes(p_all, mode="all")

    in_path = tmp_path / "appFw.so"
    out_path = tmp_path / "appFw.patched.so"
    report = tmp_path / "report.json"
    in_path.write_bytes(stock)
    assert mod.main(["--input", str(in_path), "--output", str(out_path), "--report", str(report)]) == 0
    assert mod.main(["--input", str(out_path), "--verify-only"]) == 0
    assert mod.main(["--input", str(in_path), "--verify-only"]) == 1


def test_bypass_media_speed_check_patcher_and_manifest(tmp_path: Path):
    manifest = json.loads((SPEED_DIR / "reference-layout.json").read_text("utf-8"))
    assert len(manifest["patches"]) == 1
    assert manifest["patches"][0]["va"] == "0x00105b5c"
    assert (ROOT / manifest["patcher"]).exists()
    py_compile.compile(str(ROOT / manifest["patcher"]), doraise=True)

    mod = _load_module("patch_media_speed_check", SPEED_DIR / "patch_media_speed_check.py")
    stock = _make_multi_seg_elf([
        (0x00105000, 0x1000, {0x00105B5C: bytes.fromhex("bf160071")}),
    ])

    assert mod.inspect_libmpr(stock)["status"] == "stock"
    patched, summary = mod.patch_libmpr_bytes(stock)
    assert len(summary["edits"]) == 1
    assert summary["edits"][0]["new"] == "13000014"
    assert mod.inspect_libmpr(patched)["status"] == "patched"
    with pytest.raises(ValueError, match="Unexpected bytes"):
        mod.patch_libmpr_bytes(patched)

    in_path = tmp_path / "libmpr.so"
    out_path = tmp_path / "libmpr.patched.so"
    report = tmp_path / "speed_report.json"
    in_path.write_bytes(stock)
    assert mod.main(["--input", str(in_path), "--output", str(out_path), "--report", str(report)]) == 0
    assert mod.main(["--input", str(out_path), "--verify-only"]) == 0
    assert mod.main(["--input", str(in_path), "--verify-only"]) == 1


def test_gamma_endpoints_manifest_sources_and_og_integration():
    gamma_dir = ROOT / "native" / "custom-lut" / "gamma-endpoints"
    layout = json.loads((gamma_dir / "reference-layout.json").read_text("utf-8"))
    validation = json.loads((gamma_dir / "validation.json").read_text("utf-8"))
    og_manifest = json.loads((OG_DIR / "reference-layout.json").read_text("utf-8"))

    assert layout["contract"]["endpoint_min"] == 1
    assert layout["contract"]["endpoint_max"] == 262143
    assert layout["contract"]["control_word_offset"] == "0x220"
    assert (ROOT / layout["ap"]["source"]).exists()
    assert (ROOT / layout["cp"]["source"]).exists()
    assert (ROOT / layout["cp"]["linker_script"]).exists()
    assert (ROOT / layout["cp"]["builder"]).exists()
    assert set(layout["ap"]["hooks"].keys()) == {"0x0903bab8", "0x0903d158"}
    assert len(layout["cp"]["slots"]) == 3
    assert [s["entry"] for s in layout["cp"]["slots"]] == [
        "cp_live_valid_part0",
        "cp_p6n_validate_pair",
        "cp_gamma_valid",
    ]
    assert validation["ap_binary_emulation"]["all_passed"] is True
    assert validation["cp_binary_emulation"]["all_passed"] is True
    assert og_manifest["ap"]["lut_gamma_endpoints_hooks"]["0x0903bab8"]["entry"] == "lut_live_valid"
    assert og_manifest["ap"]["lut_gamma_endpoints_hooks"]["0x0903d158"]["entry"] == "lut_gamma_valid"
    assert len(og_manifest["cp"]["lut_gamma_endpoint_slots"]["slots"]) == 3


def test_shutter_burst_async_manifest_sources_and_og_integration():
    async_dir = ROOT / "native" / "custom-sounds" / "burst" / "async"
    layout = json.loads((async_dir / "reference-layout.json").read_text("utf-8"))
    og_manifest = json.loads((OG_DIR / "reference-layout.json").read_text("utf-8"))

    assert (ROOT / layout["ap"]["source"]).exists()
    assert (ROOT / layout["ap"]["linker_script"]).exists()
    assert layout["ap"]["va"] == "0x09048e00"
    assert layout["ap"]["padded_encoded_bytes"] == 11168
    assert layout["ap"]["padded_frames_24khz"] == 10819
    assert layout["ap"]["focus_slot_passthrough"] is True

    for src in layout["cp"]["sources"]:
        assert (ROOT / src).exists(), src
    assert (ROOT / layout["cp"]["linker_script"]).exists()
    assert (ROOT / layout["cp"]["builder"]).exists()
    assert layout["cp"]["audio_poll_hook"]["va"] == "0x00a55a48"
    assert layout["cp"]["audio_poll_hook"]["gate_va"] == "0x00ba52e8"
    assert layout["cp"]["audio_poll_hook"]["gate_bytes"] == 24
    assert layout["cp"]["sound_page_crc"]["va"] == "0x00ba51ec"
    hw_exp = layout["cp"]["hw_exposure_burst_sync"]
    assert hw_exp["exp_ts_addr"] == "0x0143ac88"
    assert hw_exp["exp_absorb_ticks"] == 2
    assert hw_exp["on_camera_verified"] is True
    shutter_src = (async_dir / "cp_shutter_burst_handoff.c").read_text("utf-8")
    assert "EXP_TS_ADDR" in shutter_src and "0x0143ac88u" in shutter_src
    assert layout["verification"]["on_camera_verified"] is True

    assert og_manifest["cp"]["cp_ext_vfx_mlut_and_58k"]["bridges_va"] == "0x010457a0..0x01045b00"
    assert og_manifest["cp"]["shutter_burst_async"]["shutter_ext_va"] == "0x01045b00..0x01046000"
    assert og_manifest["cp"]["shutter_burst_async"]["audio_poll_hook_va"] == "0x00a55a48"
    assert og_manifest["cp"]["shutter_burst_async"]["sound_page_crc_va"] == "0x00ba51ec"
    assert any(c["va"] == "0xba51ec" for c in og_manifest["cp"]["crc_patches"])
    py_compile.compile(str(OG_DIR / "build_og_cp_avcam.py"), doraise=True)


def test_display_color_calibration_method18_and_619_fixes(tmp_path: Path):
    dcal_dir = ROOT / "native" / "display-color-calibration"
    layout = json.loads((dcal_dir / "reference-layout.json").read_text("utf-8"))
    assert layout["verification"]["on_camera_verified"] is True
    assert layout["ui_design_reference"]["project"] == "nolan2628/ZVE10-Plugin"
    assert layout["cp"]["cp_ext_bss_clear_end"] == "0x01568000"
    assert layout["cp"]["lcd_slot_count"] == 1
    assert layout["cp"]["k60_copy1_guard"] == "0x015667E0u - DCAL_STATE_ADDR"
    assert layout["ap"]["profile_ui"]["cjk_glyph_count"] == 55
    assert len(layout["ap"]["profile_ui"]["ui_flags"]) == 4

    for rel in (
        *layout["cp"]["sources"],
        *layout["ap"]["sources"],
        layout["libobj_in_place_patch"]["patcher"],
        layout["host_cli"],
        "methods/18-display-color-calibration/README.md",
        "methods/18-display-color-calibration/README.en.md",
    ):
        assert (ROOT / rel).exists(), f"Missing Method 18 file: {rel}"

    # Verify standalone dcal_calibrate.py offline codec, CRC32 & gamut fit
    cal_mod = _load_module("dcal_calibrate", dcal_dir / "dcal_calibrate.py")
    lcd = cal_mod.default_profile("lcd_test")
    lcd["flags"] = cal_mod.DCAL_F_ENABLE | cal_mod.DCAL_F_GAIN | cal_mod.DCAL_F_MTX2 | cal_mod.DCAL_F_GAMMA_SCALE
    lcd["gain_q8"] = [256, 250, 240]
    mtx_q9, wp_q8 = cal_mod.fit_srgb_d65_mtx2(0.64, 0.33, 0.30, 0.60, 0.15, 0.06, 0.3127, 0.3290)
    assert mtx_q9 == [512, 0, 0, 0, 512, 0, 0, 0, 512]
    assert wp_q8 == [256, 256, 256]
    lcd["mtx2"] = mtx_q9
    lcd["gamma"] = cal_mod.make_gamma_scale_curve(1.05)
    # Verify Sony VPH P1 16/32 hardware knot grid in make_gamma_scale_curve & dcal_cp.c GDA composition
    assert lcd["gamma"][0][16] == round((256 / 1024.0) ** 0.05 * 1024.0)
    assert lcd["gamma"][0][40] == 1024 and lcd["gamma"][0][48] == 1024
    dcal_cp_src = (dcal_dir / "dcal_cp.c").read_text(encoding="utf-8")
    assert "lcd_vph_mode(" in dcal_cp_src and "dcal_eval_vph_lut(" in dcal_cp_src
    raw_dcal = cal_mod.pack_dcal_file(lcd, cal_mod.default_profile("evf_off"), master_enable=1)
    assert len(raw_dcal) == 712
    dec = cal_mod.unpack_dcal_file(raw_dcal)
    assert dec["master_enable"] == 1
    assert dec["lcd"]["gain_q8"] == [256, 250, 240]
    assert dec["lcd"]["name"] == "lcd_test"
    bad_dcal = bytearray(raw_dcal)
    bad_dcal[-1] ^= 0xFF
    with pytest.raises(ValueError, match="CRC32"):
        cal_mod.unpack_dcal_file(bytes(bad_dcal))

    # Verify standalone patch_libobj_dcal.py in-place patcher on synthetic stock libObj.so ELF
    libobj_mod = _load_module("patch_libobj_dcal", dcal_dir / "patch_libobj_dcal.py")
    py_compile.compile(str(dcal_dir / "patch_libobj_dcal.py"), doraise=True)
    py_compile.compile(str(dcal_dir / "dcal_calibrate.py"), doraise=True)
    syn = bytearray(0x242A68 + 0x100)
    syn[0:6] = b"\x7fELF\x02\x01"
    struct.pack_into("<Q", syn, 0x20, 64)
    struct.pack_into("<HH", syn, 0x36, 56, 2)
    struct.pack_into("<IIQQQQQQ", syn, 64, 1, 5, 0x0, 0x0, 0x0, 0x242708, 0x242708, 0x10000)
    struct.pack_into("<IIQQQQQQ", syn, 120, 1, 6, 0x242A68, 0x252A68, 0x252A68, 0x7D2B8, 0x82220, 0x10000)
    syn[libobj_mod.SITE_REG_CB:libobj_mod.SITE_REG_CB + 4] = libobj_mod.ORIG_REG_CB
    syn[libobj_mod.SITE_PRE_PRESENT:libobj_mod.SITE_PRE_PRESENT + 4] = libobj_mod.ORIG_PRE_PRESENT
    assert libobj_mod.inspect_libobj(bytes(syn))["status"] == "stock"
    patched_obj, summary = libobj_mod.patch_libobj_bytes(bytes(syn))
    assert len(patched_obj) == len(syn)
    assert summary["reg_tramp_bytes"] == 72 and summary["pre_tramp_bytes"] == 52 and summary["push_tramp_bytes"] == 216
    assert libobj_mod.inspect_libobj(patched_obj)["status"] == "patched"
    with pytest.raises(ValueError, match="Expected stock"):
        libobj_mod.patch_libobj_bytes(patched_obj)
    in_obj = tmp_path / "libObj.so"
    out_obj = tmp_path / "libObj.patched.so"
    in_obj.write_bytes(syn)
    assert libobj_mod.main(["--input", str(in_obj), "--output", str(out_obj)]) == 0
    assert libobj_mod.main(["--input", str(out_obj), "--verify-only"]) == 0
    assert libobj_mod.main(["--input", str(in_obj), "--verify-only"]) == 1

    # Verify 6.17-6.21 bug fixes and ZVE10-Plugin attribution are synced
    shutter_src = (ROOT / "native/custom-sounds/burst/async/cp_shutter_burst_handoff.c").read_text("utf-8")
    assert "p[0] > 1u" in shutter_src
    assert "RW_IMMED_SPIN_MAX" in shutter_src
    assert "step_in_lease_rewind_hw(" in shutter_src
    shutter_ld = (ROOT / "native/custom-sounds/burst/async/cp_shutter_burst_handoff.ld").read_text("utf-8")
    assert "0x00ba58e4" in shutter_ld and "0x00ba5900" not in shutter_ld
    cp_builder_src = (OG_DIR / "build_og_cp_avcam.py").read_text("utf-8")
    assert '(".resgate", 0x00BA58C0, 0x00BA58E4)' in cp_builder_src
    assert "aspect_prereview_resident" in cp_builder_src
    fw_sync_src = (OG_DIR / "src/ap/og_fw_sync.c").read_text("utf-8")
    assert "og_fw_cp_hd_park(" in fw_sync_src
    adapter_src = (OG_DIR / "src/ap/movie_adapter.c").read_text("utf-8")
    assert "maybe_cp_hd_park_for_legacy_mr(" in adapter_src
    assert "ap_dcal_on_power_on()" in adapter_src and "ap_dcal_on_cp_ready()" in adapter_src
    assert "port_og_save_expand_mr(" in adapter_src
    assert "port_csnd_private_start(" in adapter_src
    assert "event_runtime.h" not in adapter_src
    og_manifest = json.loads((OG_DIR / "reference-layout.json").read_text("utf-8"))
    assert og_manifest["cp"]["shutter_burst_async"]["resgate_va"] == "0x00ba58c0..0x00ba58e4"
    assert og_manifest["cp"]["shutter_burst_async"]["preserved_aspect_prereview_va"] == "0x00ba58e4..0x00ba5900"
    assert "0x26ae568" in og_manifest["ap"]["mr_and_35k_crop_hooks"]
    assert "0x8fb4e28" in og_manifest["ap"]["csnd_lifecycle_and_boot_speedup_hooks"]
    # Verify 6.26/6.28 -> 6.01 lean sync: 3.5K OG Photo-mode playback fix & Still-Photo 4-dial Custom Creative Look
    mpr_src = (OG_DIR / "og_mpr_branch.S").read_text("utf-8")
    assert "IntegPlayGetRecordInfoFromMp4" in mpr_src and "0x0db0" in mpr_src
    uipc_src = (OG_DIR / "src/ap/ap_lut_uipc.c").read_text("utf-8")
    assert "ap_dial_exec_custcl(" in uipc_src and "native_shoot_open_screen(" in uipc_src
    bridge_s = (OG_DIR / "src/ap/event_bridge.S").read_text("utf-8")
    assert "port_dial_lock_custcl:" in bridge_s and "port_dial_exec_custcl:" in bridge_s
    assert "0x01be803c" in og_manifest["ap"]["native_3d_lut_uipc_and_menu"]["custcl_still_4dial_hooks"]
    assert "0x01be81ec" in og_manifest["ap"]["native_3d_lut_uipc_and_menu"]["custcl_still_4dial_hooks"]
    assert og_manifest["mpr"]["cross_mode_35k_playback_hooks"]["H8_prof_avc"] == "0x225728"
    for doc_rel in (
        "README.md",
        "README.en.md",
        "REFERENCES.md",
        "THIRD_PARTY_NOTICES.md",
        "methods/18-display-color-calibration/README.md",
        "methods/18-display-color-calibration/README.en.md",
    ):
        assert "nolan2628/ZVE10-Plugin" in (ROOT / doc_rel).read_text("utf-8"), doc_rel


def test_k60_copy1_zero_sp_delta_fix_and_method19_usb_ssd(tmp_path: Path):
    # 1. Verify CP zero-SP-delta k60_full_format_copy_1 fix (restores 4K FF 0x5002 N1WO binding)
    hooks_s = (OG_DIR / "hs58k_pipeline_hooks.S").read_text("utf-8")
    assert ".equ K60_COPY1_SAVE_VA, 0x015667e0" in hooks_s
    assert "fmt_copy k60_full_format_copy_1" not in hooks_s
    c1_start = hooks_s.index("k60_full_format_copy_1:")
    c1_end = hooks_s.index(".size k60_full_format_copy_1", c1_start)
    c1_body = hooks_s[c1_start:c1_end]
    assert "push" not in c1_body and "pop" not in c1_body
    assert "blx r12" in c1_body and "0x00ba5bff" in c1_body
    assert "k60_stream_select:" in hooks_s and "0x0042feb5" in hooks_s

    dcal_cp_src = (ROOT / "native/display-color-calibration/dcal_cp.c").read_text("utf-8")
    assert "0x015667E0u - DCAL_STATE_ADDR" in dcal_cp_src

    og_manifest = json.loads((OG_DIR / "reference-layout.json").read_text("utf-8"))
    c1_fix = og_manifest["cp"]["cp_ext_vfx_mlut_and_58k"]["k60_copy1_zero_sp_delta_fix"]
    assert c1_fix["hook_va"] == "0x007d50fa"
    assert c1_fix["save_slot_va"] == "0x015667e0"

    # 2. Verify Method 19 (External USB-C SSD Recording) files, UASP builder, UPIN ABI, manifest & 84-string UXC
    usb_dir = ROOT / "native" / "usb-ssd-recording"
    layout = json.loads((usb_dir / "reference-layout.json").read_text("utf-8"))
    assert layout["verification"]["on_camera_verified"] is True
    assert layout["stage1c_ap_menu"]["zero_custom_osd_or_popup"] is True
    uxc_meta = layout["stage1c_ap_menu"]["uxc_strings"]
    assert uxc_meta["count"] == 150
    assert uxc_meta["usb_ssd_count"] == 27
    assert uxc_meta["waveform_level_count"] == 8
    assert uxc_meta["waveform_layout_count"] == 16
    assert uxc_meta["big6_scan_badge_count"] == 3
    assert uxc_meta["big6_scan_badge_range"] == "0x0204e934..0x0204e936"
    assert uxc_meta["k32_s35_count"] == 4
    assert uxc_meta["custom_log_expanded_count"] == 6
    assert uxc_meta["hsb_count"] == 4
    assert uxc_meta["cdng_count"] == 45
    assert uxc_meta["unused_sids"] == [
        "0x0204e8cc", "0x0204e8cd", "0x0204e8ce", "0x0204e8cf",
        "0x0204e8f1", "0x0204e8f2",
    ]
    assert layout["stage1c_ap_menu"]["setup_usb_group"]["preserved_stock_usb_power_supply"]["stock_opts_va"] == "0x03ff9070"

    uas_meta = layout["uas_kmod"]
    assert uas_meta["builder"] == "native/usb-ssd-recording/build_uas_kmod.py"
    assert uas_meta["runtime_path"] == "/usr/kmod/uas.ko"
    assert uas_meta["max_sectors_kb"] == 1024
    assert uas_meta["abi_checks"] == 54
    assert uas_meta["binary_bundled"] is False

    cmn_meta = layout["stage1b_media_proxy"]["libInfraMediaCommon"]
    assert cmn_meta["zero_memcpy_plt"] is True
    assert cmn_meta["max_io_bytes"] == "0x01000000"
    assert "0x000239c0" in cmn_meta["hooks"]
    assert cmn_meta["hooks"]["0x000239c0"]["entry"] == "usb_cmn_updatepginfo_write_hook"
    upin = cmn_meta["upin_abi"]
    assert upin["base_va"] == "0x00080200"
    assert upin["magic_value"] == "0x4e495055"
    assert upin["qd_cap"] == 28
    assert upin["subwave_min"] == 4
    assert upin["sliding_window_qd"] == "24..28"
    assert upin["min_bytes"] == 4096
    cmn_src = (usb_dir / "media_common_hook.c").read_text("utf-8")
    assert "USB_PIN_SUBWAVE_MIN" in cmn_src and "USB_PIN_QD_CAP" in cmn_src
    assert "USB_PIN_AIO_MIN_BYTES" in cmn_src and "usb_cmn_updatepginfo_write_hook" in cmn_src

    required_files = [
        layout["protocol"]["header"],
        uas_meta["builder"],
        layout["stage1a_daemon"]["source"],
        layout["stage1a_daemon"]["builder"],
        layout["stage1b_media_proxy"]["builder"],
        cmn_meta["source"],
        layout["stage1b_media_proxy"]["libInfraMediaDetect"]["source"],
        *layout["stage1c_ap_menu"]["sources"],
        layout["stage1c_ap_menu"]["builder"],
        "native/usb-ssd-recording/README.md",
        "methods/19-usb-ssd-recording/README.md",
        "methods/19-usb-ssd-recording/README.en.md",
        "methods/19-usb-ssd-recording/images/setup-usb-ssd-menu.jpg",
    ]
    for rel in required_files:
        assert (ROOT / rel).exists(), f"Missing Method 19 file: {rel}"

    for builder in ("build_uas_kmod.py", "build_usb_ssd_daemon.py", "build_usb_ssd_media.py", "build_usb_ssd_ap_uxc.py"):
        py_compile.compile(str(usb_dir / builder), doraise=True)

    # Round-trip test of shared UXC extension (Methods 19..36; sparse holes strictly absent)
    og_uxc_mod = _load_module("build_og_uxc_m19", OG_DIR / "build_og_uxc.py")
    usb_ap_mod = _load_module("build_usb_ssd_ap_uxc", usb_dir / "build_usb_ssd_ap_uxc.py")
    assert len(usb_ap_mod.USB_UXC_STRINGS) == 150
    base_common = _make_synthetic_common_uxc(count=10, first_rid=0x0204E886)
    _, after_og = og_uxc_mod.extend_shared_uxc(base_common, "string_simplifiedchinese.uxc")
    after_usb_sc = usb_ap_mod.extend_usb_uxc_bank(after_og, "string_simplifiedchinese.uxc")
    parsed_sc = usb_ap_mod.parse_uxc(after_usb_sc)
    assert parsed_sc[0x0204E8A4] == "清除已保存的屏幕校色并恢复原厂色彩。"
    assert parsed_sc[0x0204E8A5] == "USB硬盘外录"
    assert parsed_sc[0x0204E8AC] == "USB硬盘名称"
    assert parsed_sc[0x0204E8B3] == "USB硬盘接管插槽"
    assert parsed_sc[0x0204E8B9] == "USB连接速率"
    assert parsed_sc[0x0204E8BB] == "${v1}"
    assert parsed_sc[0x0204E8BD] == "10 Gbps"
    assert parsed_sc[0x0204E8BF] == "480 Mbps"
    assert parsed_sc[0x0204E8C8] == "高速连拍"
    assert parsed_sc[0x0204E8D0] == "RAW视频"
    assert parsed_sc[0x0204E8EF] == "无压缩 (DNG)"
    assert parsed_sc[0x0204E8F3] == "RDC6压缩 (SRAW)"
    assert parsed_sc[0x0204E8F9] == "7K 3:2 OG"
    assert 0x0204E8FD in parsed_sc and 0x0204E8FE in parsed_sc
    assert "60p" in parsed_sc[0x0204E8FE]
    for absent_sid in (0x0204E8CC, 0x0204E8CD, 0x0204E8CE, 0x0204E8CF, 0x0204E8F1, 0x0204E8F2):
        assert absent_sid not in parsed_sc

    _, after_og_en = og_uxc_mod.extend_shared_uxc(base_common, "string_english.uxc")
    after_usb_en = usb_ap_mod.extend_usb_uxc_bank(after_og_en, "string_english.uxc")
    parsed_en = usb_ap_mod.parse_uxc(after_usb_en)
    assert parsed_en[0x0204E8A5] == "USB SSD Recording"
    assert parsed_en[0x0204E8B3] == "USB SSD Target Slot"
    assert parsed_en[0x0204E8AC] == "USB SSD Name"
    assert parsed_en[0x0204E8B9] == "USB Link Speed"
    assert parsed_en[0x0204E8C8] == "High-Speed Burst"
    assert parsed_en[0x0204E8D0] == "RAW Video"
    assert parsed_en[0x0204E8EF] == "Uncompressed (DNG)"
    assert parsed_en[0x0204E8F3] == "RDC6 (SRAW)"
    assert parsed_en[0x0204E8F7] == "7K FF 16:9"
    assert 0x0204E8FD in parsed_en and 0x0204E8FE in parsed_en
    assert "60p" in parsed_en[0x0204E8FE]
    for absent_sid in (0x0204E8CC, 0x0204E8CD, 0x0204E8CE, 0x0204E8CF, 0x0204E8F1, 0x0204E8F2):
        assert absent_sid not in parsed_en

    for fname, exp_hsb, exp_raw in (
        ("string_traditionalchinese.uxc", "高速連拍", "RAW影片"),
        ("string_japanese.uxc", "高速連写", "RAW動画"),
    ):
        _, after_og_loc = og_uxc_mod.extend_shared_uxc(base_common, fname)
        after_all_loc = usb_ap_mod.extend_usb_uxc_bank(after_og_loc, fname)
        parsed_loc = usb_ap_mod.parse_uxc(after_all_loc)
        assert parsed_loc[0x0204E8C8] == exp_hsb
        assert parsed_loc[0x0204E8D0] == exp_raw
        assert 0x0204E8FE in parsed_loc
        for absent_sid in (0x0204E8CC, 0x0204E8CD, 0x0204E8CE, 0x0204E8CF, 0x0204E8F1, 0x0204E8F2):
            assert absent_sid not in parsed_loc

    in_uxc = tmp_path / "uxc_in"
    out_uxc = tmp_path / "uxc_out"
    in_uxc.mkdir()
    (in_uxc / "string_english.uxc").write_bytes(after_og_en)
    (in_uxc / "string_simplifiedchinese.uxc").write_bytes(after_og)
    rep_path = tmp_path / "usb_uxc_report.json"
    assert usb_ap_mod.main(["--input-uxc-dir", str(in_uxc), "--output-uxc-dir", str(out_uxc), "--report", str(rep_path)]) == 0
    rep = json.loads(rep_path.read_text("utf-8"))
    assert rep["shared_uxc_count"] == 2


def test_autoreview_cl_fix_method20_waveform_v2_and_sharpness7():
    # 1. Auto Review Custom Creative Look CP fix (6.39)
    og_manifest = json.loads((OG_DIR / "reference-layout.json").read_text("utf-8"))
    ar_fix = og_manifest["cp"]["cp_ext_vfx_mlut_and_58k"]["autoreview_custom_cl_fix"]
    assert set(ar_fix["hooks"].keys()) == {"0x0079d918", "0x0022325c"}
    for rel in ar_fix["sources"]:
        assert (ROOT / rel).exists(), f"Missing AutoReview CL source: {rel}"
    ar_c = (OG_DIR / "autoreview_cl.c").read_text("utf-8")
    ar_s = (OG_DIR / "autoreview_cl_hooks.S").read_text("utf-8")
    assert "0x00119805" in ar_s or "0x00119805" in ar_c
    assert "0x0011c4cd" in ar_c.lower() and "0x00ba55c1" in ar_s.lower()
    assert og_manifest["cp"]["rw_shadow_pool"]["wfm2_state"] == "0x001178c0..0x00117eb4"

    # 2. Method 20: Real-Time Exposure Waveform V2 & Histogram Level Overlay (Hearts-Ace port)
    wfm_dir = ROOT / "native" / "exposure-waveform-v2"
    wfm_layout = json.loads((wfm_dir / "reference-layout.json").read_text("utf-8"))
    assert wfm_layout["verification"]["on_camera_verified"] is True
    assert wfm_layout["upstream_attribution"]["project"] == "Hearts-Ace/sony-a7r5-custom-firmware"
    assert len(wfm_layout["protocol"]["aspect_ratios"]) == 10
    assert wfm_layout["ap"]["playback_histogram_preserved"]["geom_indices"] == [5, 6, 7, 8]
    assert set(wfm_layout["cp"]["hooks"].keys()) == {
        "0x002b402a", "0x00aa8a96", "0x0062bca2", "0x001a8ce6", "0x00425efa"
    }
    assert set(wfm_layout["ap"]["branch_hooks"].keys()) == {
        "0x035c1490", "0x018856fc", "0x018857d4", "0x0218538c", "0x02195fe4"
    }
    for rel in (
        wfm_layout["protocol"]["header"],
        *wfm_layout["cp"]["sources"],
        *wfm_layout["ap"]["sources"],
        "native/exposure-waveform-v2/README.md",
        "methods/20-exposure-waveform-v2/README.md",
        "methods/20-exposure-waveform-v2/README.en.md",
        "methods/20-exposure-waveform-v2/images/waveform-v2-level-overlay.jpg",
    ):
        assert (ROOT / rel).exists(), f"Missing Method 20 file: {rel}"

    # Verify 35-string UXC extension (including Method 20 sc/tc/ja/en strings 0x0204E8C0..0x0204E8C7)
    og_uxc_mod = _load_module("build_og_uxc_m20", OG_DIR / "build_og_uxc.py")
    usb_ap_mod = _load_module("build_usb_ssd_ap_uxc_m20", ROOT / "native/usb-ssd-recording/build_usb_ssd_ap_uxc.py")
    base_common = _make_synthetic_common_uxc(count=10, first_rid=0x0204E886)
    for fname, exp_wfm, exp_lvl in (
        ("string_simplifiedchinese.uxc", "波形图显示", "直方图水平线"),
        ("string_traditionalchinese.uxc", "波形圖顯示", "直方圖水平線"),
        ("string_japanese.uxc", "波形モニター表示", "ヒストグラム水準器"),
        ("string_english.uxc", "Waveform Display", "Level on Histogram"),
    ):
        _, after_og = og_uxc_mod.extend_shared_uxc(base_common, fname)
        after_all = usb_ap_mod.extend_usb_uxc_bank(after_og, fname)
        parsed = usb_ap_mod.parse_uxc(after_all)
        assert parsed[0x0204E8C0] == exp_wfm
        assert parsed[0x0204E8C4] == exp_lvl
        assert 0x0204E8C7 in parsed

    # Verify attribution & docs links
    for doc_rel in (
        "README.md",
        "README.en.md",
        "REFERENCES.md",
        "THIRD_PARTY_NOTICES.md",
        "methods/20-exposure-waveform-v2/README.md",
        "methods/20-exposure-waveform-v2/README.en.md",
    ):
        assert "Hearts-Ace/sony-a7r5-custom-firmware" in (ROOT / doc_rel).read_text("utf-8"), doc_rel

    # 3. Verify 2026-12-19 13-mode sharpness benchmark images replaced old 2026-12-11 set
    img_dir = ROOT / "methods/12-uncropped-4k60-ff/images"
    for expected in (
        "sharpness-mtf-psd.png",
        "sharpness-ranking.png",
        "sharpness-tiny-text.png",
        "sharpness-barcode.png",
        "sharpness-datamatrix.png",
        "sharpness-red-text.png",
    ):
        assert (img_dir / expected).exists(), f"Missing sharpness chart: {expected}"
    for retired in ("sharpness-noise-esf.png", "sharpness-footnote.png"):
        assert not (img_dir / retired).exists(), f"Stale sharpness chart still present: {retired}"


def test_methods_21_22_23_playback_lut_hsb_and_raw_video():
    # 1. Method 21: Album Movie Playback 3D-LUT Monitoring
    pblut_dir = ROOT / "native" / "album-playback-3d-lut"
    pblut = json.loads((pblut_dir / "reference-layout.json").read_text("utf-8"))
    assert pblut["feature"] == "album-movie-playback-3d-lut"
    assert pblut["verification"]["on_camera_verified"] is True
    assert set(pblut["ap"]["active_bb_stub_hooks"].keys()) == {
        "0x035bf0d4", "0x035bf0e4", "0x035bf358"
    }
    assert pblut["ap"]["cold_boot_dmm62a_hook"]["va"] == "0x031c4044"
    assert pblut["cp"]["colorbar_0167_bypass"]["va"] == "0x001a3812"
    assert pblut["cp"]["mlut_ei_gain_clip"]["clip_value"] == "0x7fff"
    assert "7FFF" in (OG_DIR / "vfx_mlut.c").read_text("utf-8")
    for rel in (
        pblut["ap"]["source"],
        pblut["ap"]["shared_helper_header"],
        pblut["cp"]["source"],
        "native/album-playback-3d-lut/README.md",
        "methods/21-album-playback-3d-lut/README.md",
        "methods/21-album-playback-3d-lut/README.en.md",
    ):
        assert (ROOT / rel).exists(), f"Missing Method 21 file: {rel}"

    # 2. Method 22: High-Speed Continuous Burst (20 fps FF / 30 fps APS-C)
    hsb_dir = ROOT / "native" / "high-speed-burst"
    hsb = json.loads((hsb_dir / "reference-layout.json").read_text("utf-8"))
    assert hsb["feature"] == "high-speed-continuous-burst-20-30fps"
    assert hsb["verification"]["on_camera_verified"] is True
    assert hsb["targets"]["full_frame_12bit"]["fps"] == 20.0
    assert hsb["targets"]["apsc_12bit"]["fps"] == 30.0
    assert len(hsb["cp"]["hooks"]) == 20
    assert hsb["cp"]["burst_shutter_hw_exposure_sync"]["hw_exposure_timestamp_va"] == "0x0143ac88"
    assert hsb["ap"]["drive_mode_menu"]["mid"] == "0x0123"
    assert hsb["ap"]["uxc_strings"]["count"] == 4
    for rel in (
        hsb["protocol"]["header"],
        *hsb["cp"]["sources"],
        hsb["ap"]["bridge_source"],
        hsb["ap"]["menu_source"],
        "native/high-speed-burst/README.md",
        "methods/22-high-speed-burst-20-30fps/README.md",
        "methods/22-high-speed-burst-20-30fps/README.en.md",
    ):
        assert (ROOT / rel).exists(), f"Missing Method 22 file: {rel}"

    # 3. Method 23: Internal RAW Video (12-bit CinemaDNG & Native RDC6 .SRAW v3)
    cdng_dir = ROOT / "native" / "cinemadng-raw-video"
    cdng = json.loads((cdng_dir / "reference-layout.json").read_text("utf-8"))
    assert cdng["feature"] == "internal-raw-video-cinemadng-and-sraw-v3"
    assert cdng["verification"]["on_camera_verified"] is True
    assert cdng["upstream_attribution"]["project"] == "xcsilent/a7iv-video-extensions"
    assert cdng["upstream_attribution"]["license"] == "Apache-2.0"
    out_layout = cdng["output_layout"]
    assert out_layout["root_folder"] == "X:/SONY_RAW/CDNGxxxx/"
    assert out_layout["dng_software_tag"] == "ILCE-7M4 CDNG"
    assert out_layout["transcoder_software_tag"] == "ILCE-7M4 SRAW-to-CDNG"
    assert set(out_layout["compression_modes"].keys()) == {"0", "2"}
    assert "1" not in out_layout["compression_modes"]
    assert cdng["ap"]["uxc_strings"]["count"] == 45
    assert cdng["ap"]["uxc_strings"]["sparse_unused_sids"] == ["0x0204e8f1", "0x0204e8f2"]
    for rel in (
        cdng["protocol"]["header"],
        *cdng["cp"]["sources"],
        *cdng["ap"]["sources"],
        cdng["host_tools"]["sraw_to_cdng"],
        "native/cinemadng-raw-video/README.md",
        "methods/23-internal-raw-video-cinemadng-sraw/README.md",
        "methods/23-internal-raw-video-cinemadng-sraw/README.en.md",
    ):
        assert (ROOT / rel).exists(), f"Missing Method 23 file: {rel}"

    assert "stnp" in (cdng_dir / "cdng_pack_neon.c").read_text("utf-8")
    assert "ILCE-7M4 CDNG" in (cdng_dir / "cdng_format.c").read_text("utf-8")
    assert "SONY_RAW" in (cdng_dir / "cdng_ap_bridge.c").read_text("utf-8")

    sraw_py = ROOT / cdng["host_tools"]["sraw_to_cdng"]
    assert "ILCE-7M4 SRAW-to-CDNG" in sraw_py.read_text("utf-8")
    py_compile.compile(str(sraw_py), doraise=True)
    if importlib.util.find_spec("numpy") is not None:
        sraw_mod = _load_module("sraw_to_cdng", sraw_py)
        assert sraw_mod.SRAW_FILE_MAGIC == b"A7M4SRAW"
        assert sraw_mod.SRAW_FRAME_MAGIC == 0x334D5246
        assert sraw_mod.SRAW_INDX_MAGIC == b"A7M4INDX"
        parsed_cli = sraw_mod._build_arg_parser().parse_args(["--bits", "12", "--info", "clip.sraw"])
        assert parsed_cli.bits == 12 and parsed_cli.info is True and parsed_cli.input == "clip.sraw"

    for doc_rel in (
        "README.md",
        "README.en.md",
        "REFERENCES.md",
        "THIRD_PARTY_NOTICES.md",
        "methods/23-internal-raw-video-cinemadng-sraw/README.md",
        "methods/23-internal-raw-video-cinemadng-sraw/README.en.md",
    ):
        assert "xcsilent/a7iv-video-extensions" in (ROOT / doc_rel).read_text("utf-8"), doc_rel


def test_standby_power_opt_method24_and_v665_v674_sync():
    # 1. Method 24 bilingual guides & root README links
    for rel in (
        "methods/24-standby-power-optimization/README.md",
        "methods/24-standby-power-optimization/README.en.md",
    ):
        assert (ROOT / rel).exists(), f"Missing Method 24 doc: {rel}"
    assert "methods/24-standby-power-optimization/README.md" in (ROOT / "README.md").read_text("utf-8")
    assert "methods/24-standby-power-optimization/README.en.md" in (ROOT / "README.en.md").read_text("utf-8")

    # 2. ap_power_opt.c & OpenGate manifest standby_power_opt invariants
    og_manifest = json.loads((OG_DIR / "reference-layout.json").read_text("utf-8"))
    popt_meta = og_manifest["ap"]["standby_power_opt"]
    popt_path = ROOT / popt_meta["source"]
    assert popt_path.exists()
    popt_src = popt_path.read_text("utf-8")
    assert set(popt_meta["binary_patches"].keys()) == {"0x09061ed4", "0x09049238"}
    assert set(popt_meta["hooks"].keys()) == {
        "0x08fb0410", "0x08fb096c", "0x09032abc", "0x09032acc", "0x09007a68", "0x01f06418"
    }
    assert len(popt_meta["remote_app_active_scalars"]["positive_getters"]) == 6
    assert og_manifest["ap"]["cdng_res_menu_expansion"]["caution_uxc_ids"]["dng_35k_og_60p_unsupported"] == "0x0204e8fe"
    for sym in (
        "port_csnd_admit_wake",
        "port_csnd_worker_sleep",
        "port_m4_io_step",
        "port_m4_sleep",
        "port_n6_worker_sleep",
        "port_rp_interval_hook",
        "ap_rp_compute_interval_us",
        "ap_remote_app_active",
        "AP_RP_IDLE_INTERVAL_US",
    ):
        assert sym in popt_src, sym
    # Inverted-polarity ptp_ip_connect_state (0x0292f5cc) must never be declared/called
    assert "rp_ptp_ip_connect_state_sym" not in popt_src

    # 3. Method 22 App-connected HSB auto-suppression
    hsb_manifest = json.loads((ROOT / "native/high-speed-burst/reference-layout.json").read_text("utf-8"))
    assert hsb_manifest["ap"]["app_connected_auto_suppression"]["state_var"] == "hsb_remote_suppressed"
    hsb_ap_src = (ROOT / "native/high-speed-burst/hsb_ap.c").read_text("utf-8")
    assert "hsb_remote_suppressed" in hsb_ap_src and "ap_remote_app_active" in hsb_ap_src

    # 4. Method 20 CP WFM2 ver 2 enable gate
    wfm_manifest = json.loads((ROOT / "native/exposure-waveform-v2/reference-layout.json").read_text("utf-8"))
    assert wfm_manifest["protocol"]["orient_ipc_ver2_enable_gate"]["version"] == 2
    wfm_proto = (ROOT / "native/exposure-waveform-v2/wfm2_protocol.h").read_text("utf-8")
    assert "WFM2_IPC_ENABLE_VER" in wfm_proto and "WFM2_CP_GATE_OFF" in wfm_proto
    wfm_cp = (ROOT / "native/exposure-waveform-v2/wfm2_cp.c").read_text("utf-8")
    assert "WFM2_CP_GATE_OFF" in wfm_cp

    # 5. Method 19 & 23 v6.65-v6.71 hardening & performance primitives
    daemon_src = (ROOT / "native/usb-ssd-recording/usb_ssd_daemon.c").read_text("utf-8")
    assert "wait_sda_queue_ready_cancelable" in daemon_src and "noop" in daemon_src and "FUTEX_WAIT" in daemon_src
    detect_src = (ROOT / "native/usb-ssd-recording/media_detect_hook.c").read_text("utf-8")
    assert "1000" in detect_src and "100" in detect_src
    cdng_io = (ROOT / "native/cinemadng-raw-video/cdng_prfile_io.h").read_text("utf-8")
    assert "CDNG_FSYS_O_FAST_CREAT" in cdng_io
    cdng_src = (ROOT / "native/cinemadng-raw-video/cdng_ap_bridge.c").read_text("utf-8")
    assert "cdng_clamp_fps_for_res_comp_tv" in cdng_src and "0x80920865" in cdng_src.lower()
    usb_ap_builder = (ROOT / "native/usb-ssd-recording/build_usb_ssd_ap_uxc.py").read_text("utf-8")
    assert "'main_cp_power_suspend'" in usb_ap_builder or '"main_cp_power_suspend"' in usb_ap_builder
    media_builder = (ROOT / "native/usb-ssd-recording/build_usb_ssd_media.py").read_text("utf-8")
    assert "usb_cmn_updatepginfo_write_hook" in media_builder and "0x239C0" in media_builder

    # 6. Bonus pre-existing link parity: event_bridge.S PP-ON helpers in lut_gamma_endpoints.c
    lut_ep_src = (ROOT / "native/custom-lut/gamma-endpoints/lut_gamma_endpoints.c").read_text("utf-8")
    assert "og_lut_write_pp_status(" in lut_ep_src and "og_lut_ui_bind_pp_label(" in lut_ep_src


def test_methods_25_to_30_and_sq_direct_rec_updates():
    # 1. Root README feature count (38 with Methods 34..37) and bilingual links for Methods 25..30
    readme_zh = (ROOT / "README.md").read_text("utf-8")
    readme_en = (ROOT / "README.en.md").read_text("utf-8")
    assert "**38 项固件新增功能" in readme_zh
    assert "**38 custom firmware features" in readme_en

    new_method_dirs = [
        "methods/25-arri-red-custom-log",
        "methods/26-double-exposure",
        "methods/27-third-party-lens-wb",
        "methods/28-bulb-timer",
        "methods/29-fast-electronic-shutter",
        "methods/30-ltc-timecode-jam-sync",
    ]
    for mdir in new_method_dirs:
        zh = f"{mdir}/README.md"
        en = f"{mdir}/README.en.md"
        assert (ROOT / zh).exists(), f"Missing {zh}"
        assert (ROOT / en).exists(), f"Missing {en}"
        assert zh in readme_zh, f"Missing link to {zh} in README.md"
        assert en in readme_en, f"Missing link to {en} in README.en.md"

    # 2. Upstream attributions for Uncle-pika (Method 26) & Hearts-Ace (Method 27)
    for doc_rel in (
        "README.md",
        "README.en.md",
        "REFERENCES.md",
        "THIRD_PARTY_NOTICES.md",
        "methods/26-double-exposure/README.md",
        "methods/26-double-exposure/README.en.md",
    ):
        assert "Uncle-pika/A7C2-Full-Screen-Multi-Exposure-Ghost-Overlay" in (ROOT / doc_rel).read_text("utf-8"), doc_rel
    for doc_rel in (
        "methods/27-third-party-lens-wb/README.md",
        "methods/27-third-party-lens-wb/README.en.md",
    ):
        assert "Hearts-Ace/sony-a7r5-custom-firmware" in (ROOT / doc_rel).read_text("utf-8"), doc_rel

    # 3. Method 25: Native ISP ARRI LogC3 / AWG3 & RED Log3G10 / RWG
    log_dir = ROOT / "native" / "arri-red-custom-log"
    for rel in (
        "README.md",
        "reference-layout.json",
        "gen_custom_log_tables.py",
        "custom_log_cp.c",
        "custom_log_cp_hooks.S",
        "custom_log_tables.h",
        "log_profile_ap.c",
    ):
        assert (log_dir / rel).exists(), f"Missing Method 25 file: {rel}"
    assert isinstance(json.loads((log_dir / "reference-layout.json").read_text("utf-8")), dict)
    py_compile.compile(str(log_dir / "gen_custom_log_tables.py"), doraise=True)
    log_cp_src = (log_dir / "custom_log_cp.c").read_text("utf-8")
    for sym in ("custom_log_gamma_select", "custom_log_matrix_try", "custom_log_handle_cmd4000"):
        assert sym in log_cp_src, sym
    log_ap_src = (log_dir / "log_profile_ap.c").read_text("utf-8")
    for sym in ("log_profile_gamut_rows", "log_profile_gamut_get", "log_profile_gamut_set", "/setting/log_profile.bin"):
        assert sym in log_ap_src, sym

    # 4. Method 26: In-Camera Double Exposure & Full-Screen Ghost Overlay
    dbl_dir = ROOT / "native" / "double-exposure"
    for rel in (
        "README.md",
        "reference-layout.json",
        "me_dbl_proto.h",
        "ap/me_dbl_ap.c",
        "ap/me_dbl_ap.h",
        "ap/me_dbl_banner.c",
        "ap/me_dbl_banner.h",
        "ap/me_dbl_ghost.c",
        "ap/me_dbl_ghost.h",
        "daemon/me_dbl_daemon.c",
        "daemon/me_dbl_exif.c",
        "daemon/me_dbl_exif.h",
        "daemon/me_dbl_ghost_render.c",
        "daemon/me_dbl_ghost_render.h",
        "daemon/me_dbl_jpeg.c",
        "daemon/me_dbl_jpeg.h",
        "daemon/build_me_dbl_daemon.py",
    ):
        assert (dbl_dir / rel).exists(), f"Missing Method 26 file: {rel}"
    assert isinstance(json.loads((dbl_dir / "reference-layout.json").read_text("utf-8")), dict)
    py_compile.compile(str(dbl_dir / "daemon" / "build_me_dbl_daemon.py"), doraise=True)
    dbl_proto = (dbl_dir / "me_dbl_proto.h").read_text("utf-8")
    for sym in ("ME_DBL_RPC_MAGIC", "ME_DBL_GHOST_MAGIC", "ME_DBL_MODE_ADDITIVE"):
        assert sym in dbl_proto, sym
    dbl_ap_h = (dbl_dir / "ap" / "me_dbl_ap.h").read_text("utf-8")
    for sym in ("me_dbl_menu_01f3_get", "me_dbl_menu_01f3_set", "me_dbl_is_cont_burst_mode"):
        assert sym in dbl_ap_h, sym

    # 5. Method 27: Third-Party Lens WB Compensation
    lwb_dir = ROOT / "native" / "third-party-lens-wb"
    for rel in (
        "README.md",
        "reference-layout.json",
        "lenswb_proto.h",
        "lenswb_ap.c",
        "lenswb_ap.h",
        "lenswb_cp.c",
        "lenswb_cp_hooks.S",
    ):
        assert (lwb_dir / rel).exists(), f"Missing Method 27 file: {rel}"
    assert isinstance(json.loads((lwb_dir / "reference-layout.json").read_text("utf-8")), dict)
    lwb_proto = (lwb_dir / "lenswb_proto.h").read_text("utf-8")
    for sym in ("LWB_FILE_MAGIC", "LWB_CP_GAIN_MIN", "LWB_CP_GAIN_MAX", "/setting/LENSWB.BIN"):
        assert sym in lwb_proto, sym
    lwb_cp = (lwb_dir / "lenswb_cp.c").read_text("utf-8")
    for sym in ("lenswb_cp_on_lens_wb", "lenswb_cp_handle_rx"):
        assert sym in lwb_cp, sym

    # 6. Method 28: Mechanical / EFCS Bulb Timer (2..900 s)
    blbt_dir = ROOT / "native" / "bulb-timer"
    for rel in (
        "README.md",
        "reference-layout.json",
        "blbt_proto.h",
        "blbt_ap.c",
        "blbt_ap.h",
        "bulb_timer_cp.c",
        "bulb_timer_cp_hooks.S",
    ):
        assert (blbt_dir / rel).exists(), f"Missing Method 28 file: {rel}"
    assert isinstance(json.loads((blbt_dir / "reference-layout.json").read_text("utf-8")), dict)
    blbt_proto = (blbt_dir / "blbt_proto.h").read_text("utf-8")
    for sym in ("BLBT_MAGIC", "BLBT_SEC_MIN", "BLBT_SEC_MAX", "/setting/BULB_TIMER.BIN"):
        assert sym in blbt_proto, sym
    blbt_cp = (blbt_dir / "bulb_timer_cp.c").read_text("utf-8")
    for sym in ("blbt_on_capture_start", "blbt_on_capture_end", "blbt_on_split_setup", "blbt_on_nonsplit_start"):
        assert sym in blbt_cp, sym

    # 7. Method 29: Fast Electronic Shutter (1/10000..1/25600 s)
    es_dir = ROOT / "native" / "fast-electronic-shutter"
    for rel in ("README.md", "reference-layout.json", "es_cp.c", "es_cp_hooks.S"):
        assert (es_dir / rel).exists(), f"Missing Method 29 file: {rel}"
    assert isinstance(json.loads((es_dir / "reference-layout.json").read_text("utf-8")), dict)
    es_cp = (es_dir / "es_cp.c").read_text("utf-8")
    for sym in ("es_is_elec_shutter", "es_is_uncompressed_raw", "es_dynamic_max_tv", "0x1D55u", "0x1EAAu"):
        assert sym in es_cp, sym

    # 8. Method 30: 3.5mm Mic-In LTC Timecode Jam-Sync & PC LTC Generator
    ltc_dir = ROOT / "native" / "ltc-timecode-jam-sync"
    for rel in (
        "README.md",
        "reference-layout.json",
        "ltc_proto.h",
        "ltc_sync_ap.c",
        "ltc_sync_ap.h",
        "ltc_tc_cp.c",
        "pc_ltc_generator.py",
    ):
        assert (ltc_dir / rel).exists(), f"Missing Method 30 file: {rel}"
    assert isinstance(json.loads((ltc_dir / "reference-layout.json").read_text("utf-8")), dict)
    py_compile.compile(str(ltc_dir / "pc_ltc_generator.py"), doraise=True)
    ltc_cp = (ltc_dir / "ltc_tc_cp.c").read_text("utf-8")
    assert "ltc_tc_cp_handle_rx" in ltc_cp and "LTC_CP_IPC_MAGIC" in ltc_cp
    ltc_mod = _load_module("pc_ltc_generator", ltc_dir / "pc_ltc_generator.py")
    bits = ltc_mod.encode_ltc_frame_bits(1, 23, 45, 12, df=False, fps_base=25)
    assert len(bits) == 80
    sync_word = sum(bits[64 + i] << i for i in range(16))
    assert sync_word == 0xBFFC
    assert ltc_mod.step_tc(0, 0, 59, 29, 30, True) == (0, 1, 0, 2)
    assert ltc_mod.step_tc(0, 9, 59, 29, 30, True) == (0, 10, 0, 0)

    # 9. Updated existing modules (S&Q 60p, Direct REC 4KFF, ARRI/RED Playback LUT, CDNG Pre-RAW,
    #    WFM2 RX mux, HSB fast e-shutter 12-bit auto-promotion, and custom-sounds .bss margin)
    sq_src = (OG_DIR / "src" / "ap" / "sq_custom_ap.c").read_text("utf-8")
    for sym in ("sq_is_true_sq_hook", "sq_mode_allowed_hook", "sq_og_35k_hd_active_hook", "SQ_SLOTS_MAGIC"):
        assert sym in sq_src, sym

    drec_src = (FF_DIR / "src" / "ap" / "direct_rec_4kff_ap.c").read_text("utf-8")
    for sym in ("drec_4kff_on_rec_start_43", "drec_ue_check_file7_hook", "drec_es_flush_pre_hook"):
        assert sym in drec_src, sym

    pblut_src = (ROOT / "native" / "album-playback-3d-lut" / "ap_playback_lut.c").read_text("utf-8")
    assert "GAMMA_USER1_LOGC3" in pblut_src and "GAMMA_USER2_LOG3G10" in pblut_src

    cdng_menu_src = (ROOT / "native" / "cinemadng-raw-video" / "cdng_menu_hooks.c").read_text("utf-8")
    assert "CDNG_PREV_MAGIC" in cdng_menu_src and "CDNG_PRM_ID_SCR1003_REFRESH" in cdng_menu_src

    wfm_hooks = (ROOT / "native" / "exposure-waveform-v2" / "wfm2_cp_hooks.S").read_text("utf-8")
    for sym in ("lenswb_cp_handle_rx", "blbt_cp_handle_rx", "ltc_tc_cp_handle_rx"):
        assert sym in wfm_hooks, sym

    hsb_cp_src = (ROOT / "native" / "high-speed-burst" / "hsb_cp.c").read_text("utf-8")
    assert "0x1DAAu" in hsb_cp_src

    shutter_c = (ROOT / "native" / "custom-sounds" / "burst" / "async" / "cp_shutter_burst_handoff.c").read_text("utf-8")
    shutter_ld = (ROOT / "native" / "custom-sounds" / "burst" / "async" / "cp_shutter_burst_handoff.ld").read_text("utf-8")
    assert "#define CAP 16u" in shutter_c and "queue.busy_ticks = 0;" in shutter_c
    assert "0x01564fa0" in shutter_ld

    # 10. Verify extended 150-string shared UXC bank in build_usb_ssd_ap_uxc.py (incl. Japanese USB SSD, HSB help, Method 20 layout, BIG6 badge, 3.2K/S35 & Custom Log 3..5)
    usb_ap_mod = _load_module("build_usb_ssd_ap_uxc_m25_30", ROOT / "native/usb-ssd-recording/build_usb_ssd_ap_uxc.py")
    assert len(usb_ap_mod.USB_UXC_STRINGS) == 150
    assert "-Xclang" in usb_ap_mod.COMPILE_FLAGS and "-neon" in usb_ap_mod.COMPILE_FLAGS and "-fp-armv8" in usb_ap_mod.COMPILE_FLAGS
    og_uxc_mod = _load_module("build_og_uxc_m25_30", OG_DIR / "build_og_uxc.py")
    base_common = _make_synthetic_common_uxc(count=10, first_rid=0x0204E886)
    _, after_og = og_uxc_mod.extend_shared_uxc(base_common, "string_english.uxc")
    after_all = usb_ap_mod.extend_usb_uxc_bank(after_og, "string_english.uxc")
    parsed = usb_ap_mod.parse_uxc(after_all)
    assert parsed[0x0204E8FF] == "ARRI LogC3 / AWG3"
    assert parsed[0x0204E901] == "RED Log3G10 / RWG"
    assert parsed[0x0204E903] == "Double Exposure"
    assert parsed[0x0204E911] == "3rd-Party Lens WB"
    assert parsed[0x0204E918] == "3.5mm LTC Sync"
    assert "Lossless RAW S/M/L / JPEG" in parsed[0x0204E8C9]

    _, after_og_ja = og_uxc_mod.extend_shared_uxc(base_common, "string_japanese.uxc")
    after_all_ja = usb_ap_mod.extend_usb_uxc_bank(after_og_ja, "string_japanese.uxc")
    parsed_ja = usb_ap_mod.parse_uxc(after_all_ja)
    assert parsed_ja[0x0204E8A5] == "USB SSD録画"
    assert parsed_ja[0x0204E8B3] == "USB SSD割当スロット"
    assert parsed_ja[0x0204E8B9] == "USB接続速度"

    # 11. Verify hardened CP/AV/Daemon/AP invariants
    cp_src = (OG_DIR / "og_cp_branch.c").read_text("utf-8")
    assert "0x01566840u" in cp_src and "0x01567400u" in cp_src
    cp_builder = (OG_DIR / "build_og_cp_avcam.py").read_text("utf-8")
    assert "0xE3083000" in cp_builder and "0x420021" in cp_builder and "0x420026" in cp_builder
    fw_sync_h = (OG_DIR / "src" / "ap" / "og_fw_sync.h").read_text("utf-8")
    assert "OG_MR_TOTAL_SLOTS" in fw_sync_h and "og_mr_table_load_all" in fw_sync_h
    assert "DREC_SYS_MODE_REC_STILL" in drec_src
    assert "ap_pblut_invalidate_dmm_cache" in pblut_src
    assert "cdng_wring_eos" in (ROOT / "native" / "cinemadng-raw-video" / "cdng_ap_bridge.c").read_text("utf-8")
    assert "gam_uploading" in (ROOT / "native" / "display-color-calibration" / "dcal_cp.c").read_text("utf-8")
    assert "me_dbl_quiesce_for_power_off" in (ROOT / "native" / "double-exposure" / "ap" / "me_dbl_ap.c").read_text("utf-8")

    usb_daemon_builder = (ROOT / "native" / "usb-ssd-recording" / "build_usb_ssd_daemon.py").read_text("utf-8")
    assert "--no-log" in usb_daemon_builder and "-DUSB_SSD_NO_LOG" in usb_daemon_builder
    assert "printf_core" in usb_daemon_builder and "FORBIDDEN_RCPC_PREFIXES" in usb_daemon_builder
    usb_daemon_src = (ROOT / "native" / "usb-ssd-recording" / "usb_ssd_daemon.c").read_text("utf-8")
    assert "USB_SSD_NO_LOG" in usb_daemon_src and "g_xhci_torn_down_at_ms" in usb_daemon_src
    usb_ap_builder_src = (ROOT / "native" / "usb-ssd-recording" / "build_usb_ssd_ap_uxc.py").read_text("utf-8")
    assert "0x58f9118" in usb_ap_builder_src and "0x592c57c" in usb_ap_builder_src
    assert "-DSTAGE1C_SHARED_UTIL=1" in usb_ap_builder_src and "FORBIDDEN_RCPC_PREFIXES" in usb_ap_builder_src
    assert (ROOT / "native" / "usb-ssd-recording" / "stage1c_util.h").exists()
    assert (ROOT / "native" / "usb-ssd-recording" / "stage1c_util.c").exists()


def test_footprint_optimizations_jpeg_neon_and_live_cdng_timecode():
    # 1. Stage 1B BSS-only RW PT_LOAD (p_filesz=0) & MPR zero-VA-shift compaction
    media_builder = (ROOT / "native" / "usb-ssd-recording" / "build_usb_ssd_media.py").read_text("utf-8")
    assert "ph_struct.pack(1, 6, rx_off, rw_va, rw_va, 0," in media_builder

    mpr_builder = (OG_DIR / "build_og_mpr.py").read_text("utf-8")
    assert "compact_libmpr_dead_ph10" in mpr_builder and "--no-compact" in mpr_builder
    og_manifest = json.loads((OG_DIR / "reference-layout.json").read_text("utf-8"))
    assert og_manifest["mpr"]["zero_va_shift_compaction"]["flash_saved_bytes"] == 393216
    assert og_manifest["ap"]["native_bindings"]["native_tc_df_get"] == "0x28f6500"

    # 2. CP 3-tier layered SGC RLE delta, RLE 0x5002 24p delta & unified DDX in .stream
    cp_builder = (OG_DIR / "build_og_cp_avcam.py").read_text("utf-8")
    assert "og_5002_24p_delta" in cp_builder and "og_gate_lut_pre_hot_slot" in cp_builder
    assert "apply_sgc_delta(" in cp_builder and "hsb_opt_dispatch_bridge" in cp_builder

    # 3. 33MP JPEG NEON/fixed-point accel & printf_core-free me_dbl_daemon builder
    me_jpeg = (ROOT / "native" / "double-exposure" / "daemon" / "me_dbl_jpeg.c").read_text("utf-8")
    assert "vqdmulhq_s16" in me_jpeg and "vld3q_u8" in me_jpeg and "__builtin_clz" in me_jpeg
    me_builder = (ROOT / "native" / "double-exposure" / "daemon" / "build_me_dbl_daemon.py").read_text("utf-8")
    assert "jpeg_accel_audit" in me_builder and "printf_core" in me_builder and "sqdmulh" in me_builder

    # 4. CinemaDNG live camera SMPTE timecode (.WAV BWF+iXML 1.52, .DNG Tag 51043, .SRAW v3)
    cdng_dir = ROOT / "native" / "cinemadng-raw-video"
    cdng_fmt = (cdng_dir / "cdng_format.c").read_text("utf-8")
    cdng_aud = (cdng_dir / "cdng_audio.c").read_text("utf-8")
    cdng_ap = (cdng_dir / "cdng_ap_bridge.c").read_text("utf-8")
    assert "cdng_pack_smpte_bcd_u32" in cdng_fmt
    assert "cdng_audio_set_timecode" in cdng_aud and "iXML" in cdng_aud
    assert "cdng_cp_get_live_tc" in cdng_ap and "cdng_tc_resolve_frame0" in cdng_ap and "cdng_tc_begin_session" in cdng_ap

    # 5. sraw_to_cdng.py exact SMPTE 12M DF minute-skip & 24h midnight rollover (29.97 DF & 59.94 DF)
    sraw_py = cdng_dir / "sraw_to_cdng.py"
    if importlib.util.find_spec("numpy") is not None:
        sraw_mod = _load_module("sraw_to_cdng_tc", sraw_py)
        # 29.97p DF non-10th-minute skip: 01:00:59;29 -> 01:01:00;02 -> 01:01:00;03
        assert list(sraw_mod.encode_smpte_timecode_bytes(0, 30000, 1001, start_tc_packed=0x01005969))[:4] == [0x69, 0x59, 0x00, 0x01]
        assert list(sraw_mod.encode_smpte_timecode_bytes(1, 30000, 1001, start_tc_packed=0x01005969))[:4] == [0x42, 0x00, 0x01, 0x01]
        assert list(sraw_mod.encode_smpte_timecode_bytes(2, 30000, 1001, start_tc_packed=0x01005969))[:4] == [0x43, 0x00, 0x01, 0x01]
        # 29.97p DF 10th-minute (no skip): 01:09:59;29 -> 01:10:00;00 -> 01:10:00;01
        assert list(sraw_mod.encode_smpte_timecode_bytes(1, 30000, 1001, start_tc_packed=0x01095969))[:4] == [0x40, 0x00, 0x10, 0x01]
        assert list(sraw_mod.encode_smpte_timecode_bytes(2, 30000, 1001, start_tc_packed=0x01095969))[:4] == [0x41, 0x00, 0x10, 0x01]
        # 29.97p DF midnight rollover: 23:59:59;29 -> 00:00:00;00
        assert list(sraw_mod.encode_smpte_timecode_bytes(1, 30000, 1001, start_tc_packed=0x23595969))[:4] == [0x40, 0x00, 0x00, 0x00]
        # 59.94p DF non-10th-minute skip (drops 00.0, 00.1, 01.0, 01.1)
        assert list(sraw_mod.encode_smpte_timecode_bytes(0, 60000, 1001, start_tc_packed=0x01005969))[:4] == [0x69, 0x59, 0x00, 0x01]
        assert list(sraw_mod.encode_smpte_timecode_bytes(1, 60000, 1001, start_tc_packed=0x01005969))[:4] == [0x69, 0x59, 0x00, 0x81]
        assert list(sraw_mod.encode_smpte_timecode_bytes(2, 60000, 1001, start_tc_packed=0x01005969))[:4] == [0x42, 0x00, 0x01, 0x01]
        assert list(sraw_mod.encode_smpte_timecode_bytes(3, 60000, 1001, start_tc_packed=0x01005969))[:4] == [0x42, 0x00, 0x01, 0x81]
        # 59.94p DF 10th-minute (no skip) & midnight rollover
        assert list(sraw_mod.encode_smpte_timecode_bytes(1, 60000, 1001, start_tc_packed=0x81095969))[:4] == [0x40, 0x00, 0x10, 0x01]
        assert list(sraw_mod.encode_smpte_timecode_bytes(2, 60000, 1001, start_tc_packed=0x81095969))[:4] == [0x40, 0x00, 0x10, 0x81]
        assert list(sraw_mod.encode_smpte_timecode_bytes(1, 60000, 1001, start_tc_packed=0xA3595969))[:4] == [0x40, 0x00, 0x00, 0x00]


def _load_og_cp_builder():
    spec = importlib.util.spec_from_file_location("og_cp_builder_m31", OG_DIR / "build_og_cp_avcam.py")
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


def test_method31_shutter_angle_docs_and_ap_wiring():
    readme_zh = (ROOT / "README.md").read_text("utf-8")
    readme_en = (ROOT / "README.en.md").read_text("utf-8")
    for doc in ("README.md", "README.en.md"):
        assert (ROOT / "methods/31-shutter-angle" / doc).exists()
    assert "methods/31-shutter-angle/README.md" in readme_zh
    assert "methods/31-shutter-angle/README.en.md" in readme_en

    ap_builder = (ROOT / "native/usb-ssd-recording/build_usb_ssd_ap_uxc.py").read_text("utf-8")
    for name in ("SHUTTER_ANGLE_GATE_HOOK", "SHUTTER_ANGLE_VALUE_CHECK_HOOK", "SHUTTER_ANGLE_STEP_HOOK",
                 "SHUTTER_ANGLE_SHUT_DRIVE_HOOK", "*SHUTTER_ANGLE_HOOKS", "**SHUTTER_ANGLE_RELA",
                 "**SHUTTER_ANGLE_BINDINGS", "*SHUTTER_ANGLE_GC_ROOTS", "patch_shutter_angle_menu(getva, putva)"):
        assert name in ap_builder, name
    assert "'shutter_angle_shut_drive'" in ap_builder and "'shutter_angle_mode_commit'" in ap_builder

    cp = _load_og_cp_builder()
    assert cp.SHUTTER_ANGLE_CP_CAVE == (0x00BA4980, 0x00BA4A00)
    assert [(va, pre) for va, pre, _ in cp.SHUTTER_ANGLE_CP_PATCHES] == [(0x00305100, "4ef2d05c"),
                                                                        (0x002E6752, "fff72db9")]
    assert "--no-shutter-angle" in (OG_DIR / "build_og_cp_avcam.py").read_text("utf-8")


@pytest.mark.skipif(shutil.which("zig") is None, reason="needs Zig 0.14.1 on PATH")
def test_method31_shutter_angle_cp_stage_bytes():
    """The CP stage writes the 44 bytes camera-tested on top of v0.1.7-alpha2 and refuses a non-stock site."""
    cp = _load_og_cp_builder()
    base, (lo, hi) = cp.CP_BASE, cp.SHUTTER_ANGLE_CP_CAVE
    image = bytearray(hi - base + 0x100)
    for va, pre, _ in cp.SHUTTER_ANGLE_CP_PATCHES:
        image[va - base:va - base + 4] = bytes.fromhex(pre)
    result = cp.build_shutter_angle_cp(image, shutil.which("zig"))
    assert result["code_bytes"] == 40
    assert image[lo - base:lo - base + 40].hex() == (
        "4bf6be12c0f24812417aa52906d1817ac37a41ea0321118001207047002111804ef2d05c60f7ae9b")
    assert not any(image[lo - base + 40:hi - base])
    assert image[0x00305100 - base:0x00305104 - base].hex() == "9ff03e9c"  # b.w 0x00ba4980
    assert image[0x002E6752 - base:0x002E6756 - base].hex() == "fff716b9"  # b.w 0x002e5982
    with pytest.raises(AssertionError):
        cp.build_shutter_angle_cp(image, shutil.which("zig"))  # cave no longer zero


def test_method20_waveform_layout_wiring_and_03eb07a0_guard():
    usb_ap_path = ROOT / "native" / "usb-ssd-recording" / "build_usb_ssd_ap_uxc.py"
    usb_ap_src = usb_ap_path.read_text("utf-8")
    usb_ap_mod = _load_module("build_usb_ssd_ap_uxc_wfm2_layout", usb_ap_path)

    # 1. Method 20 layout leaves, callbacks, bindings, GC roots, and Group 0x3a[5..11] slot reorder
    assert usb_ap_mod.WFM2_MENU_POS_LEAF == 0x05928450
    assert usb_ap_mod.WFM2_MENU_SIZE_LEAF == 0x05913FB8
    assert usb_ap_mod.WFM2_MENU_SMOOTH_LEAF == 0x05932710
    assert len(usb_ap_mod.WFM2_LAYOUT_RELA) == 12
    assert len(usb_ap_mod.WFM2_LAYOUT_GROUP_SLOTS) == 7
    assert [row[3] for row in usb_ap_mod.WFM2_LAYOUT_GROUP_SLOTS] == [
        0x043E, 0x0440, 0x0441, 0x0443, 0x043F, 0x043D, 0x0442,
    ]
    assert "wfm2_menu_commit_bypass" in usb_ap_mod.WFM2_LAYOUT_GC_ROOTS
    assert usb_ap_mod.WFM2_LAYOUT_BINDINGS["wfm2_menu_commit_skip_ret"] == 0x01C15604

    # 2. Strict 0x03eb07a0..0x03ebb658 immutability: zero mutations permitted (no WFM2_LAYOUT_PAGE_MOVES)
    assert not hasattr(usb_ap_mod, "WFM2_LAYOUT_PAGE_MOVES")
    assert not hasattr(usb_ap_mod, "WFM2_LAYOUT_PAGE")
    assert "WFM2_LAYOUT_PAGE_MOVES" not in usb_ap_src
    assert "WFM2_LAYOUT_PAGE" not in usb_ap_src
    assert "bytes(out[opt_owner_off:opt_owner_off + 0xaeb8]) == raw[opt_owner_off:opt_owner_off + 0xaeb8]" in usb_ap_src
    assert "getva(0x03eb2988, 8) == struct.pack('<II', 0x043d, 0x013b)" in usb_ap_src
    assert "getva(0x03eb2998, 8) == struct.pack('<II', 0x043f, 0x013e)" in usb_ap_src

    # Execute patch_wfm2_layout_menu against synthetic memory and verify zero writes to 0x03eb07a0..0x03ebb658
    mem: dict[int, int] = {}

    def put_u32(va: int, val: int) -> None:
        for i, b in enumerate(struct.pack("<I", val)):
            mem[va + i] = b

    def put_bytes(va: int, data: bytes) -> None:
        for i, b in enumerate(data):
            mem[va + i] = b

    for leaf, exp_t, exp_h, exp_cnt, opts, opt_va0, alias0, dis0 in (
        (0x05928450, 0x021C63DB, 0x021C63CC, 7, 4, 0x04017F70, 0x0CCE, 0x00120AC4),
        (0x05913FB8, 0x021C6E17, 0x021C6E16, 3, 3, 0x03FEA070, 0x0CC9, 0x00120ABF),
        (0x05932710, 0x021C6534, 0x021C6531, 2, 2, 0x04025170, 0x0CDC, 0x00120AD2),
    ):
        put_u32(leaf, exp_t)
        put_u32(leaf + 0x0C, exp_h)
        put_bytes(leaf + 0x52, b"\x00\x00")
        put_u32(leaf + 0x54, exp_cnt)
        for k in range(opts):
            opt_va = opt_va0 + k * 0x80
            put_u32(opt_va, alias0 + k)
            put_u32(opt_va + 0x34, k)
            put_u32(opt_va + 0x74, dis0 + k)
    put_bytes(0x0510BD10, struct.pack("<Q", 13))
    for slot_va, old_mid, old_leaf, _, _ in usb_ap_mod.WFM2_LAYOUT_GROUP_SLOTS:
        put_bytes(slot_va, struct.pack("<3Q", old_mid, old_leaf, 0))

    writes: list[tuple[int, int]] = []

    def getva(va: int, n: int) -> bytes:
        return bytes(mem[va + i] for i in range(n))

    def putva(va: int, data: bytes) -> None:
        writes.append((va, va + len(data)))
        put_bytes(va, data)

    slot_relas = usb_ap_mod.patch_wfm2_layout_menu(getva, putva)
    assert len(slot_relas) == 7
    for lo, hi in writes:
        assert hi <= 0x03EB07A0 or lo >= 0x03EBB658, f"Unexpected write into 0x03eb07a0 map: {lo:#x}..{hi:#x}"

    # 3. AP C/ASM sources & manifest: stage1c_util.h VFS I/O, /setting/wfm2_layout.dat, commit bypass, smooth reset
    wfm_dir = ROOT / "native" / "exposure-waveform-v2"
    wfm_c = (wfm_dir / "wfm2_ap.c").read_text("utf-8")
    wfm_s = (wfm_dir / "wfm2_ap_hooks.S").read_text("utf-8")
    wfm_layout = json.loads((wfm_dir / "reference-layout.json").read_text("utf-8"))

    assert "stage1c_util.h" in wfm_c
    assert "s1c_read_vfs_exact(" in wfm_c
    assert "s1c_write_atomic_vfs(" in wfm_c
    assert "ap_common_util.h" not in wfm_c
    assert "ap_util_read_exact_file" not in wfm_c
    assert "ap_util_write_atomic_file" not in wfm_c
    assert "/setting/wfm2_layout.dat" in wfm_c
    restore_start = wfm_c.index("wfm2_restore_stock_if_needed(")
    restore_end = wfm_c.index("wfm2_ap_setup_liveview(", restore_start)
    assert "entry->smooth = 0u;" in wfm_c[restore_start:restore_end]
    assert "wfm2_menu_commit_bypass:" in wfm_s

    layout_rows = wfm_layout["ap"]["display_option_menu"]["layout_rows"]
    assert "owner_map_page_moves" not in layout_rows
    assert "0x03eb07a0..0x03ebb658" in layout_rows["opt_owner_03eb07a0_preserved"]
    assert wfm_layout["ap"]["uxc_strings"]["layout_count"] == 16

    # 4. UXC round-trip for the 16 Method 20 layout strings (0x0204E924..0x0204E933)
    og_uxc_mod = _load_module("build_og_uxc_wfm2_layout", OG_DIR / "build_og_uxc.py")
    base_common = _make_synthetic_common_uxc(count=10, first_rid=0x0204E886)
    for fname, exp_pos, exp_size, exp_smooth in (
        ("string_simplifiedchinese.uxc", "波形图位置", "波形图大小", "波形图平滑"),
        ("string_traditionalchinese.uxc", "波形圖位置", "波形圖大小", "波形圖平滑"),
        ("string_japanese.uxc", "波形モニター位置", "波形モニターサイズ", "波形モニタースムージング"),
        ("string_english.uxc", "Waveform Position", "Waveform Size", "Waveform Smoothing"),
    ):
        _, after_og = og_uxc_mod.extend_shared_uxc(base_common, fname)
        after_all = usb_ap_mod.extend_usb_uxc_bank(after_og, fname)
        parsed = usb_ap_mod.parse_uxc(after_all)
        assert parsed[0x0204E924] == exp_pos
        assert parsed[0x0204E92B] == exp_size
        assert parsed[0x0204E931] == exp_smooth
        assert 0x0204E933 in parsed


def test_method32_big6_home_docs_wiring_and_table_patch():
    readme_zh = (ROOT / "README.md").read_text("utf-8")
    readme_en = (ROOT / "README.en.md").read_text("utf-8")
    for doc in ("README.md", "README.en.md"):
        assert (ROOT / "methods/32-big6-home" / doc).exists()
    assert "methods/32-big6-home/README.md" in readme_zh
    assert "methods/32-big6-home/README.en.md" in readme_en

    ap_path = ROOT / "native/usb-ssd-recording/build_usb_ssd_ap_uxc.py"
    ap_src = ap_path.read_text("utf-8")
    for name in ("**BIG6_BINDINGS", "*BIG6_GC_ROOTS", "*BIG6_HOOKS", "**BIG6_RELA", "patch_big6_home(getva, putva)",
                 "'big6_home_ap.S'"):
        assert name in ap_src, name
    big6_s = (ROOT / "native/big6-home/big6_home_ap.S").read_text("utf-8")
    for sym in ("big6_home_state_ret:", "big6_swipe_down_ret:", "big6_scan_badge_ret:",
                "og_movie_adapter_active_mode", "og_r358_ff_active", "#0xe934", "#0xe935", "#0x64e8"):
        assert sym in big6_s, sym
    ap = _load_module("build_usb_ssd_ap_uxc_big6", ap_path)
    assert [(va, old, sym) for va, old, sym, _ in ap.BIG6_HOOKS] == [
        (0x02930D10, "c0035fd6", "big6_home_state_ret"),
        (0x028FA6E8, "c0035fd6", "big6_swipe_down_ret"),
        (0x024033F0, "c0035fd6", "big6_scan_badge_ret"),
    ]
    assert ap.BIG6_GC_ROOTS == ["big6_home_state_ret", "big6_swipe_down_ret", "big6_scan_badge_ret"]
    assert ap.BIG6_BINDINGS == {"big6_system_mode_word": 0x07FDB4B8}
    assert ap.BIG6_SCAN_BADGE_LAYOUT_ENTRIES == (0x04295CBC, 0x042966E4)

    # Stock bytes patch_big6_home checks
    mem: dict[int, int] = {}

    def put(va: int, data: bytes) -> None:
        for i, b in enumerate(data):
            mem[va + i] = b

    put(ap.BIG6_HOME_STATE_GETTER, bytes.fromhex(ap.BIG6_HOME_STATE_GETTER_BODY))
    put(ap.BIG6_SWIPE_DOWN_GETTER, bytes.fromhex(ap.BIG6_SWIPE_DOWN_GETTER_BODY))
    put(ap.BIG6_SCAN_BADGE_TAIL, bytes.fromhex(ap.BIG6_SCAN_BADGE_TAIL_BODY))
    for entry_va, nbr_va in zip(ap.BIG6_SCAN_BADGE_LAYOUT_ENTRIES, ap.BIG6_SCAN_BADGE_NEIGHBOR_ENTRIES):
        put(entry_va, struct.pack("<3I", 2, 0x020064E2, 0x02066025))
        put(entry_va + 0x24, struct.pack("<3I", 0x001F0000, 0x00D50084, 0x00260030))
        put(nbr_va + 0x28, struct.pack("<I", 0x00D500BC))
    put(0x050DC1C0, struct.pack("<QQ", 0x58A, 0x05908E00))
    put(0x03F92E68, struct.pack("<I", 0x58A))
    put(0x03F92E68 + 4 + 19 * 14, bytes(14))
    page, leaf, rows = 0x0593BB90, 0x0593DAB8, 0x04030270
    put(page + 0x60, b"\x00\x00")
    put(page + 0x64, struct.pack("<I", 9))
    put(page + 0x70, struct.pack("<QQ", 0x3FC, 0x059560D0))
    put(page + 0xC0, struct.pack("<QQ", 0x401, leaf))
    put(leaf + 0x52, b"\x00\x00")
    put(leaf + 0x54, struct.pack("<IQ", 2, rows))
    for k in range(2):
        put(rows + k * 0x80 + 0x34, struct.pack("<I", k))
        put(rows + k * 0x80 + 0x6A, b"\x00\x00")
    for va, old, _ in ap.BIG6_NOPS:
        put(va, bytes.fromhex(old))

    def getva(va: int, n: int) -> bytes:
        return bytes(mem[va + i] for i in range(n))

    ap.patch_big6_home(getva, put)
    # HOME gets the movie menu types 6, 7, 11 only; the stills types stay 0
    assert getva(0x03F92E68 + 4 + 19 * 14, 14) == bytes.fromhex("0000000000000101000000010000")
    assert getva(page + 0x60, 2) == b"\x01\x00" and getva(page + 0x64, 4) == struct.pack("<I", 1)
    assert getva(page + 0x70, 8) == struct.pack("<Q", 0x401)
    assert ap.BIG6_RELA == {page + 0x78: (0x059560D0, leaf, True)}
    assert getva(leaf + 0x52, 2) == b"\x01\x00"
    assert [getva(rows + k * 0x80 + 0x6A, 2) for k in range(2)] == [b"\x01\x00"] * 2
    for va, _, _ in ap.BIG6_NOPS:
        assert getva(va, 4) == bytes.fromhex("1f2003d5")
    # Widget 0x1f width widened 48 (0x30) -> 54 (0x36) in both translucent & opaque tables
    assert getva(0x04295CE8, 4) == struct.pack("<I", 0x00260036)
    assert getva(0x04296710, 4) == struct.pack("<I", 0x00260036)
    with pytest.raises(AssertionError):
        ap.patch_big6_home(getva, put)  # refuses an already-patched image

    # UXC round-trip for the 2 BIG6 scan-mode badge strings (0x0204E934 "OG", 0x0204E935 "1.2x")
    og_uxc_mod = _load_module("build_og_uxc_big6_badge", OG_DIR / "build_og_uxc.py")
    base_common = _make_synthetic_common_uxc(count=10, first_rid=0x0204E886)
    for fname in (
        "string_simplifiedchinese.uxc",
        "string_traditionalchinese.uxc",
        "string_japanese.uxc",
        "string_english.uxc",
    ):
        _, after_og = og_uxc_mod.extend_shared_uxc(base_common, fname)
        after_all = ap.extend_usb_uxc_bank(after_og, fname)
        parsed = ap.parse_uxc(after_all)
        assert parsed[0x0204E934] == "OG"
        assert parsed[0x0204E935] == "1.2x"


def test_x29_frame_pointer_preservation_and_r310_single_hop_trampolines():
    # 1. Mainline event_bridge.c / event_bridge.S R310 single-hop caller-x29 trampolines
    evb_c = (OG_DIR / "src" / "ap" / "event_bridge.c").read_text("utf-8")
    evb_s = (OG_DIR / "src" / "ap" / "event_bridge.S").read_text("utf-8")
    assert "port_mpr_set_movie_param_prepare(" in evb_c
    assert "port_mpr_set_movie_param_1(" not in evb_c
    assert "port_mpr_enter_rec(" not in evb_c
    for snippet in (
        ".macro mpr_set_movie_param_hook name,target",
        "bl port_mpr_set_movie_param_prepare",
        "ldr x29,[sp]\n    bl \\target",
        "mpr_set_movie_param_hook port_mpr_set_movie_param_1,previous_mpr_set_movie_param_1",
        "mpr_set_movie_param_hook port_mpr_set_movie_param_2,previous_mpr_set_movie_param_2",
        ".macro mpr_rec_activity_hook name,target",
        "ldp x29,x30,[sp],#0x50\n    b \\target",
        "mpr_rec_activity_hook port_mpr_enter_rec,previous_mpr_enter_rec",
        "mpr_rec_activity_hook port_mpr_exit_rec,previous_mpr_exit_rec",
    ):
        assert snippet in evb_s, snippet

    og_manifest = json.loads((OG_DIR / "reference-layout.json").read_text("utf-8"))
    fp_meta = og_manifest["ap"]["frame_pointer_preservation"]
    assert fp_meta["compiler_flag"] == "-fno-omit-frame-pointer"
    assert len(fp_meta["fp_protected_tus"]) == 5
    for rel in fp_meta["fp_protected_tus"]:
        assert (ROOT / rel).exists(), rel
    assert fp_meta["r310_single_hop_x29_trampolines"]["prepare_helper"] == "port_mpr_set_movie_param_prepare"

    # 2. Displaced -fno-omit-frame-pointer prologues in Stage 1C C stubs & builder
    cdng_c = (ROOT / "native" / "cinemadng-raw-video" / "cdng_menu_hooks.c").read_text("utf-8")
    sq_c = (OG_DIR / "src" / "ap" / "sq_custom_ap.c").read_text("utf-8")
    assert "sub sp, sp, #0xe0" in cdng_c and "sub sp, sp, #0xd0" not in cdng_c
    assert "sub sp, sp, #0xa0" in sq_c and "sub sp, sp, #0xc0" in sq_c

    ap_path = ROOT / "native" / "usb-ssd-recording" / "build_usb_ssd_ap_uxc.py"
    ap_src = ap_path.read_text("utf-8")
    ap = _load_module("build_usb_ssd_ap_uxc_x29", ap_path)
    assert "-fno-omit-frame-pointer" in ap.COMPILE_FLAGS
    assert "-fno-omit-frame-pointer" in ap.WFM2_COMPILE_FLAGS
    for preimage in ("'fd7bbfa9'", "'ff0303d1'", "'ff8302d1'", "'ff8303d1'"):
        assert preimage in ap_src, preimage
    for guard_sym in ("self_test_x29_guardrail", "drec_es_flush_pre_hook", "cdng_og_native_menu_commit_entry_hook"):
        assert guard_sym in ap_src, guard_sym

    # 3. Stage 1C manifest sources & metadata
    usb_manifest = json.loads((ROOT / "native" / "usb-ssd-recording" / "reference-layout.json").read_text("utf-8"))
    s1c_meta = usb_manifest["stage1c_ap_menu"]
    assert s1c_meta["frame_pointer_preserved"] is True
    assert s1c_meta["x29_fp_guardrail"] is True
    assert s1c_meta["big6_scan_badge_hook"] == "0x024033f0"
    assert s1c_meta["big6_scan_badge_widget_width_px"]["new"] == 54
    assert "native/shutter-angle/shutter_angle_ap.S" in s1c_meta["sources"]
    assert "native/big6-home/big6_home_ap.S" in s1c_meta["sources"]

    # 4. Execute the 12-case Capstone x29/w29/fp guardrail self-test directly
    from capstone import CS_ARCH_ARM64, CS_MODE_ARM, Cs

    md = Cs(CS_ARCH_ARM64, CS_MODE_ARM)
    md.detail = True
    ap.self_test_x29_guardrail(md)

def test_method33_frame_guides_docs_wiring_and_table_patch():
    readme_zh = (ROOT / "README.md").read_text("utf-8")
    readme_en = (ROOT / "README.en.md").read_text("utf-8")
    for doc in ("README.md", "README.en.md"):
        assert (ROOT / "methods/33-frame-guides" / doc).exists()
    assert "methods/33-frame-guides/README.md" in readme_zh
    assert "methods/33-frame-guides/README.en.md" in readme_en
    ap_path = ROOT / "native/usb-ssd-recording/build_usb_ssd_ap_uxc.py"
    ap_src = ap_path.read_text("utf-8")
    for name in ("**FRAME_GUIDES_BINDINGS", "*FRAME_GUIDES_GC_ROOTS", "FRAME_GUIDES_HOOK,", "**FRAME_GUIDES_RELA,",
                 "**FRAME_GUIDES_RELA_CONST,", "chain_rela_moves(rela_moves, FRAME_GUIDES_RELA_MOVES)",
                 "patch_frame_guides(getva, putva)", "'frame_guides_ap.c'", "'frame_guides_enabled'"):
        assert name in ap_src, name
    fg_dir = ROOT / "native/frame-guides"
    assert not (fg_dir / "frame_guides_hooks.S").exists()
    fg_c = (fg_dir / "frame_guides_ap.c").read_text("utf-8")
    assert "void frame_guides_draw_tail(void *widget, const int32_t *rect)" in fg_c
    assert "FG_LOAD_LOADING" in fg_c and "FG_LOAD_READY" in fg_c
    ap = _load_module("build_usb_ssd_ap_uxc_guides", ap_path)
    for sym in ap.FRAME_GUIDES_GC_ROOTS:
        assert sym in fg_c or sym.rstrip("0123456789") + "##i" in fg_c, sym
    fg_c_norm = " ".join(fg_c.split())
    for i, leaf in enumerate(ap.FRAME_GUIDES_LEAVES):  # each callback's Off alias matches its leaf's
        assert f"GUIDE_CALLBACKS({i}, {leaf[3]:#x}u)" in fg_c_norm
    assert ap.FRAME_GUIDES_HOOK == (0x018AD868, 0x018AD0F8, "frame_guides_draw_tail", False)
    assert ap.FRAME_GUIDES_BINDINGS == {
        "frame_guides_stock_guideframe": 0x018AD0F8,
        "frame_guides_set_line": 0x018ACBB4,
        "frame_guides_notify": 0x0256C714,
    }

    leaves = ap.FRAME_GUIDES_LEAVES
    assert len(leaves) == 15 and len({leaf[0] for leaf in leaves}) == 15
    for run in (leaves[:10], leaves[10:]):  # two contiguous leaf runs
        assert [leaf[1] for leaf in run] == [run[0][1] + 0xC0 * i for i in range(len(run))]
    page, aspect, aspect_rows = 0x0595C8A0, 0x05902880, 0x04011070
    # Sony's Aspect Marker rows 1..15: title, help (Off row: 0x0200a00f "Off", 0x021c6188)
    ratio_rows = [(0x021C6199, 0x021C6186), (0x021C6197, 0x021C6184), (0x0200A113, 0x021C617C),
                  (0x021C6196, 0x021C6183), *[(0x021C618B + i, 0x021C6177 + i) for i in range(5)],
                  *[(0x021C6190 + i, 0x021C617D + i) for i in range(6)]]
    # Stock bytes patch_frame_guides checks
    mem: dict[int, int] = {}

    def put(va: int, data: bytes) -> None:
        for i, b in enumerate(data):
            mem[va + i] = b

    def getva(va: int, n: int) -> bytes:
        return bytes(mem[va + i] for i in range(n))

    put(0x050FE7F8, struct.pack("<IIQ", 0x0E, 0x02006055, 9))
    put(0x050FBFB8, struct.pack("<IIQ", 0x00, 0x0200606E, 29))
    put(0x050FE898, struct.pack("<3Q", 0x1A5, aspect, 0))
    put(0x050FC160, struct.pack("<3Q", 0x78, 0, page))
    for key, group in [(0x78, 0x00), (0x1A5, 0x0E), *[(leaf[0], 0x00) for leaf in leaves]]:
        for table in (0x08FBA800, 0x03EBB658):
            put(table + 8 * key, struct.pack("<II", key, group))
    put(aspect, struct.pack("<I", 0x021C6170))
    put(aspect + 0x0C, struct.pack("<I", 0x021C6176))
    put(aspect + 0x52, struct.pack("<HIQ", 1, 16, aspect_rows))
    for r, (title, help_) in enumerate([(0x0200A00F, 0x021C6188), *ratio_rows]):
        put(aspect_rows + 0x80 * r + 0x08, struct.pack("<III", title, 0xFFFFFFFF, help_))
    put(page, struct.pack("<II", 0x0200A926, 0x02008B8C))
    put(page + 0x0C, struct.pack("<II", 0x2E3, 0x2E3))
    put(page + 0x18, struct.pack("<I", 0x057C))
    put(page + 0x60, struct.pack("<HHI", 0, 0, 33))
    for i, (key, leaf, rows, alias, value0, rule0, *_) in enumerate(leaves):
        put(page + 0x70 + 16 * i, struct.pack("<Q", 0x79 + i))
        put(leaf, struct.pack("<I", 0x0200A558))
        put(leaf + 0x0C, struct.pack("<I", 0x02008B8A))
        put(leaf + 0x14, struct.pack("<I", 0x78))
        put(leaf + 0x20, struct.pack("<III", 0x2ED, 0xD4, 0x00010100))
        put(leaf + 0x52, struct.pack("<HIQ", 0, 2, rows))
        put(leaf + 0x60, struct.pack("<III", 0x020044D6, key + 0x503, 0x469C))  # icon, Time-lapse PRM, apid
        for k in range(2):
            row = rows + 0x80 * k
            put(row, struct.pack("<II", alias + k, alias + k))
            put(row + 0x30, struct.pack("<II", (0x100 + key - 0x89) if k else 0, 26 if k else value0))
            put(row + 0x38, struct.pack("<III", key + 0x503, 0x4E21, 0x4E21))
            put(row + 0x6A, b"\x00\x00")
            put(row + 0x74, struct.pack("<I", rule0 + k))
    put(0x01C0771C, bytes.fromhex("68feff54"))  # b.hi in the Time-lapse Record Setting key redirect

    ap.patch_frame_guides(getva, put)
    # Marker Display: the page takes Aspect Marker's slot; Sony's leaf takes group 0 [17] and is hidden on the A7 IV
    assert getva(0x050FE898, 24) == struct.pack("<3Q", 0x78, 0, page)
    assert getva(0x050FC160, 24) == struct.pack("<3Q", 0x1A5, aspect, 0)
    assert getva(aspect + 0x52, 2) == b"\x00\x00"
    for key, group in [(0x78, 0x0E), (0x1A5, 0x00), *[(leaf[0], 0x0E) for leaf in leaves]]:
        for table in (0x08FBA800, 0x03EBB658):
            assert getva(table + 8 * key, 8) == struct.pack("<II", key, group)
    assert getva(page, 8) == struct.pack("<II", 0x021C6170, 0x021C6176)  # "Aspect Marker", its help
    assert getva(page + 0x0C, 8) == struct.pack("<II", 0x2D7, 0x4CF)
    assert getva(page + 0x18, 4) == struct.pack("<I", 0x3B98)  # NO_PRM
    assert getva(page + 0x60, 8) == struct.pack("<HHI", 1, 0, 15)
    for i, ((key, leaf, rows, *_), (title, help_)) in enumerate(zip(leaves, ratio_rows)):
        assert getva(page + 0x70 + 16 * i, 8) == struct.pack("<Q", key)
        assert getva(leaf, 4) == struct.pack("<I", title)
        assert getva(leaf + 0x0C, 4) == struct.pack("<I", help_)
        assert getva(leaf + 0x24, 4) == struct.pack("<I", 0x4CF)
        assert getva(leaf + 0x52, 2) == b"\x01\x00" and getva(leaf + 0x60, 4) == b"\xff" * 4
        # No Sony PRM or apid, like Sony's self-managed Monitor / Finder items: nothing for the availability table
        assert getva(leaf + 0x64, 8) == struct.pack("<II", 0x3B98, 0x4E21)
        for k, (row_title, row_help) in enumerate(((0x0200A00F, 0x021C6188), (0x0200A024, help_))):
            row = rows + 0x80 * k
            assert getva(row + 0x08, 4) == struct.pack("<I", row_title)
            assert getva(row + 0x10, 4) == struct.pack("<I", row_help)
            assert getva(row + 0x20, 8) == b"\xff" * 8
            assert getva(row + 0x30, 16) == struct.pack("<IIII", 0, k, 0x3B98, 0x4E21)  # Off = 0, On = 1, no PRM
            assert getva(row + 0x6A, 2) == b"\x01\x00"
            assert getva(row + 0x74, 4) == struct.pack("<I", 0x00121086)
    # Keys 0x81..0x98 resolve to themselves, not to the Time-lapse format's Record Setting leaf (key 0x84)
    assert getva(0x01C0771C, 4) == bytes.fromhex("f3ffff17")
    with pytest.raises(AssertionError):
        ap.patch_frame_guides(getva, put)  # refuses an already-patched image

    # Pointers: the item callbacks, the page's disabled callback, Sony's always-available predicate and the slot moves
    assert ap.FRAME_GUIDES_RELA[page + 0x30] == (0x1C7E384, "frame_guides_menu_disabled", True)
    assert ap.FRAME_GUIDES_RELA[0x0595FB00 + 0x78] == (0x1C38A08, "frame_guides_get0", True)
    assert ap.FRAME_GUIDES_RELA[0x0596AED0 + 0x88] == (0x1CD7410, "frame_guides_commit14", True)
    assert len(ap.FRAME_GUIDES_RELA) == 1 + 4 * 15 and len(ap.FRAME_GUIDES_RELA_CONST) == 2 * 15
    assert ap.FRAME_GUIDES_RELA_CONST[0x0596ABD0 + 0x70] == (0x1C35754, 0x1C9EFBC, True)
    assert ap.FRAME_GUIDES_RELA_CONST[page + 0x78 + 16 * 14] == (0x59653D0, 0x0596AED0, True)
    assert ap.FRAME_GUIDES_RELA_MOVES == {
        0x050FE8A0: (aspect, 0x050FC168, aspect), 0x050FC170: (page, 0x050FE8A8, page)}
    # In the Stage 1C build the page's RELA is still at its pre-permutation slot: the moves compose
    p0 = {0x050FC148: (page, 0x050FC170, page), 0x050FC168: (0x05929CB8, 0x050FC0E8, 0x05929CB8)}
    assert ap.chain_rela_moves(p0, ap.FRAME_GUIDES_RELA_MOVES) == {
        0x050FC148: (page, 0x050FE8A8, page), 0x050FC168: (0x05929CB8, 0x050FC0E8, 0x05929CB8),
        0x050FE8A0: (aspect, 0x050FC168, aspect)}


def test_methods_34_to_36_custom_log5_double_exp_and_yc2rgb_fix():
    readme_zh = (ROOT / "README.md").read_text("utf-8")
    readme_en = (ROOT / "README.en.md").read_text("utf-8")

    # 1. Methods 34..36 bilingual guides & root README links
    for mdir in ("methods/34-cine-ei", "methods/35-32k-100p", "methods/36-s35-4k32"):
        zh, en = f"{mdir}/README.md", f"{mdir}/README.en.md"
        assert (ROOT / zh).exists(), zh
        assert (ROOT / en).exists(), en
        assert zh in readme_zh and en in readme_en

    # 2. VFX MLUT YC2RGB +0x00A0 zeroing fix (both Shooting & VEF Album Playback) + Cine EI LUT1 op=5
    vfx_c = (OG_DIR / "vfx_mlut.c").read_text("utf-8")
    assert "0xA0u" in vfx_c or "0x00A0u" in vfx_c
    assert "k60_mlut_ei_gain" in vfx_c

    # 3. Double Exposure: Still Fn Menu, Single-only mask, Bulb Timer mask split, Off-toggle hardening & lossless speedups
    me_h = (ROOT / "native/double-exposure/ap/me_dbl_ap.h").read_text("utf-8")
    assert "ME_DBL_CONT_BURST_MASK" in me_h and "0x0007FFFEu" in me_h
    assert "BLBT_DRIVE_DISALLOW_MASK" in me_h and "0x0007FFDEu" in me_h
    me_ap_c = (ROOT / "native/double-exposure/ap/me_dbl_ap.c").read_text("utf-8")
    assert "cfg_flushed_gen" in me_ap_c and "session_gen" in me_ap_c
    me_jpeg = (ROOT / "native/double-exposure/daemon/me_dbl_jpeg.c").read_text("utf-8")
    assert "ycbcr_422_fast" in me_jpeg
    me_ghost = (ROOT / "native/double-exposure/daemon/me_dbl_ghost_render.c").read_text("utf-8")
    assert "idct4x4" in me_ghost.lower() or "half" in me_ghost.lower()

    # 4. Stage 1C PH[28] 256 KiB expansion & Cine EI / Double Exposure Fn hooks
    ap_path = ROOT / "native/usb-ssd-recording/build_usb_ssd_ap_uxc.py"
    ap_mod = _load_module("build_usb_ssd_ap_uxc_m34_36", ap_path)
    assert ap_mod.RX_MAX == 0x40000
    assert ap_mod.RW_VA == 0x09440000
    assert ap_mod.RW_OFF == 0x06000000
    usb_manifest = json.loads((ROOT / "native/usb-ssd-recording/reference-layout.json").read_text("utf-8"))
    assert usb_manifest["stage1c_ap_menu"]["ph28_max_bytes"] == 262144

    cine_dir = ROOT / "native/cine-ei"
    for rel in ("README.md", "reference-layout.json", "cine_ei_ap.c"):
        assert (cine_dir / rel).exists(), rel
    cine_layout = json.loads((cine_dir / "reference-layout.json").read_text("utf-8"))
    assert cine_layout["ap"]["base_iso_values"] == [800, 3200]
    assert cine_layout["cp"]["uipc_op_set_ei_gain"] == 5
    cine_c = (cine_dir / "cine_ei_ap.c").read_text("utf-8")
    for sym in ("CINE_EI_MLUT_OP_SET_EI_GAIN", "me_dbl_fn_belt_gate_hook", "me_dbl_fn_tile_icon_hook"):
        assert sym in cine_c, sym

    # 5. Methods 35 & 36: 3.2K 100p (+ 100p Gyro/RTMD) & S35 4K 3:2 (PAL 50p)
    k32_c = (OG_DIR / "src/ap/k32_100p_ap.c").read_text("utf-8")
    for sym in ("k32_manual_apsc_on", "k32_og_rec_start_blocked_reason_hook",
                "k32_og_tick_is_idle_hook", "k32_finish_switch_cycle_hook", "/setting/og_k32_100p.dat"):
        assert sym in k32_c, sym
    gyro_c = (OG_DIR / "libmpr_gyro_100p.c").read_text("utf-8")
    for sym in ("mpr_hook_lmb_fps_gate", "mpr_hook_lmb_sync_vfc", "mpr_hook_fetch_lmb_100p", "mpr_hook_lmb_pop_100p"):
        assert sym in gyro_c, sym
    av_s = (OG_DIR / "og_av_branch.S").read_text("utf-8")
    assert "og_av_readyq_evict_enqueue" in av_s and "og_av_set_delay_vfc_x19" in av_s
    cp_c = (OG_DIR / "og_cp_branch.c").read_text("utf-8")
    assert "og_vdf_sync" in cp_c or "0x001E59A8" in cp_c
    pipe_c = (OG_DIR / "hs58k_pipeline.c").read_text("utf-8")
    assert "k60_ensure_stp_slot15" in pipe_c and "(token & 15u) == 7u" in pipe_c
    shutter_s = (ROOT / "native/shutter-angle/shutter_angle_ap.S").read_text("utf-8")
    assert "OG_32K_100P" in shutter_s
    big6_s = (ROOT / "native/big6-home/big6_home_ap.S").read_text("utf-8")
    assert "#0xe936" in big6_s and "#0x64e2" in big6_s

    # 6. Expanded 5-profile Custom Log (ARRI/RED/V-Log/F-Log2/F-Log2 C) & 150-SID UXC round-trip
    log_dir = ROOT / "native/arri-red-custom-log"
    log_layout = json.loads((log_dir / "reference-layout.json").read_text("utf-8"))
    assert set(log_layout["modes"].keys()) == {"1", "2", "3", "4", "5"}
    assert log_layout["table_generator"]["gamma_table_bytes"] == 16016
    assert log_layout["table_generator"]["matrix_table_bytes"] == 780
    assert log_layout["ap"]["color_gamut_menu_rows"] == 8
    assert log_layout["ap"]["uxc_strings"]["count"] == 10
    log_h = (log_dir / "custom_log_tables.h").read_text("utf-8")
    assert "CUSTOM_LOG_MODE_FUJI_FLOG2C" in log_h and "CUSTOM_LOG_GAMMA_PROFILES" in log_h
    pblut_c = (ROOT / "native/album-playback-3d-lut/ap_playback_lut.c").read_text("utf-8")
    assert "0x45" in pblut_c or "GAMMA_USER5" in pblut_c

    og_uxc_mod = _load_module("build_og_uxc_m34_36", OG_DIR / "build_og_uxc.py")
    base_common = _make_synthetic_common_uxc(count=10, first_rid=0x0204E886)
    _, after_og_en = og_uxc_mod.extend_shared_uxc(base_common, "string_english.uxc")
    after_all_en = ap_mod.extend_usb_uxc_bank(after_og_en, "string_english.uxc")
    parsed_en = ap_mod.parse_uxc(after_all_en)
    assert parsed_en[0x0204E910] == "Unavailable in this Drive Mode"
    assert parsed_en[0x0204E936] == "1.1x"
    assert parsed_en[0x0204E937] == "XAVC HS 3.2K 100p"
    assert parsed_en[0x0204E939] == "XAVC HS S35 4K 3:2"
    assert parsed_en[0x0204E93B] == "V-Log / V-Gamut"
    assert parsed_en[0x0204E93D] == "F-Log2 / F-Gamut"
    assert parsed_en[0x0204E93F] == "F-Log2 C / F-Gamut C"

    _, after_og_sc = og_uxc_mod.extend_shared_uxc(base_common, "string_simplifiedchinese.uxc")
    after_all_sc = ap_mod.extend_usb_uxc_bank(after_og_sc, "string_simplifiedchinese.uxc")
    parsed_sc = ap_mod.parse_uxc(after_all_sc)
    assert parsed_sc[0x0204E910] == "当前拍摄模式下不可用"
    assert parsed_sc[0x0204E936] == "1.1x"
    assert parsed_sc[0x0204E93B] == "V-Log / V-Gamut"
    assert parsed_sc[0x0204E93F] == "F-Log2 C / F-Gamut C"


def test_method37_sa07_raw_thumb_trim_wb_and_dmm62a_fixes():
    readme_zh = (ROOT / "README.md").read_text("utf-8")
    readme_en = (ROOT / "README.en.md").read_text("utf-8")

    # 1. Method 37: SA07 Hardware Dictionary AI Subject Recognition (Apache-2.0 port)
    for rel in (
        "methods/37-sa07-ai-subject-recognition/README.md",
        "methods/37-sa07-ai-subject-recognition/README.en.md",
        "native/sa07-ai-subject-recognition/LICENSE",
        "native/sa07-ai-subject-recognition/NOTICE",
        "native/sa07-ai-subject-recognition/README.md",
        "native/sa07-ai-subject-recognition/reference-layout.json",
        "native/sa07-ai-subject-recognition/build_sa07_af.py",
        "native/sa07-ai-subject-recognition/src/af_core.c",
        "native/sa07-ai-subject-recognition/ap/sa07_af_ap.c",
        "native/sa07-ai-subject-recognition/include/af_abi.h",
        "native/sa07-ai-subject-recognition/include/raw_bridge_abi.h",
        "native/sa07-ai-subject-recognition/include/a7iv_plugin_abi.h",
        "native/sa07-ai-subject-recognition/include/a7iv_sony_menu.h",
    ):
        assert (ROOT / rel).exists(), f"Missing Method 37 file: {rel}"
    assert "methods/37-sa07-ai-subject-recognition/README.md" in readme_zh
    assert "methods/37-sa07-ai-subject-recognition/README.en.md" in readme_en
    sa07_layout = json.loads((ROOT / "native/sa07-ai-subject-recognition/reference-layout.json").read_text("utf-8"))
    assert sa07_layout["upstream_attribution"]["project"] == "xcsilent/a7iv-video-extensions"
    assert sa07_layout["upstream_attribution"]["license"] == "Apache-2.0"
    assert sa07_layout["storage"]["card_import_dir"] == "/AFM"
    assert sa07_layout["storage"]["case_insensitive_store_match"] is True
    assert sa07_layout["ap_bridge"]["zero_cp_changes"] is True
    assert len(sa07_layout["ap_bridge"]["hooks"]) == 9
    py_compile.compile(str(ROOT / "native/sa07-ai-subject-recognition/build_sa07_af.py"), doraise=True)
    af_core = (ROOT / "native/sa07-ai-subject-recognition/src/af_core.c").read_text("utf-8")
    for sym in ("af_streq_ci", "af_on_power_off", "A7IV_AF_CARD_REL_DIR", "tab_type == 4u"):
        assert sym in af_core, sym
    af_abi = (ROOT / "native/sa07-ai-subject-recognition/include/af_abi.h").read_text("utf-8")
    assert '"AFM"' in af_abi
    sa07_ap = (ROOT / "native/sa07-ai-subject-recognition/ap/sa07_af_ap.c").read_text("utf-8")
    for sym in ("sa07_af_boot_init", "sa07_af_display_hook", "sa07_af_ui_to_raw_hook",
                "sa07_af_ctrl_select_hook", "sa07_af_quiesce_for_power_off"):
        assert sym in sa07_ap, sym

    # 2. Method 23: .SRAW v3 WB metadata, Post-REC RAW Thumbnail + Linked RAW Folder Delete & My Menu fix
    for rel in (
        "native/cinemadng-raw-video/cdng_wb_meta.c",
        "native/cinemadng-raw-video/raw_thumb_ap.c",
        "native/double-exposure/daemon/me_dbl_raw_thumb.c",
        "native/double-exposure/daemon/me_dbl_raw_thumb.h",
    ):
        assert (ROOT / rel).exists(), f"Missing RAW WB/Thumb file: {rel}"
    wb_c = (ROOT / "native/cinemadng-raw-video/cdng_wb_meta.c").read_text("utf-8")
    assert "cdng_wb_resolve_kelvin_hook" in wb_c and "cdng_wb_stamp_meta_bcopy_hook" in wb_c
    rt_ap = (ROOT / "native/cinemadng-raw-video/raw_thumb_ap.c").read_text("utf-8")
    for sym in ("raw_thumb_on_clip_finished_hook", "raw_thumb_pre_delete_hook", "raw_thumb_post_delete_wait_hook"):
        assert sym in rt_ap, sym
    rt_daemon = (ROOT / "native/double-exposure/daemon/me_dbl_raw_thumb.c").read_text("utf-8")
    assert "1296" in rt_daemon and "864" in rt_daemon

    # 3. Method 07 Issue #144: Custom Aspect Playback Trimming Fix
    trim_c = (ROOT / "native/aspect-playback/trim_aspect_ap.c").read_text("utf-8")
    for sym in ("trim_compute_base_size_hook", "trim_init_trim_aspect_hook",
                "trim_get_min_zoom_hook", "trim_init_crop_box_hook"):
        assert sym in trim_c, sym

    # 4. Method 19 DMM 0x62A serialization, Method 30 RAW-ON/OFF S&Q->Movie TC catch-up & VFX MLUT SMP drain
    s1c_util = (ROOT / "native/usb-ssd-recording/stage1c_util.c").read_text("utf-8")
    assert "s1c_dmm62a_open_safe" in s1c_util and "s1c_dmm62a_close_safe" in s1c_util
    ap_builder = (ROOT / "native/usb-ssd-recording/build_usb_ssd_ap_uxc.py").read_text("utf-8")
    for sym in ("s1c_dmm62a_open_safe", "raw_mymenu_patches", "sa07_af_ap.c",
                "trim_aspect_ap.c", "raw_thumb_ap.c", "cdng_wb_meta.c", "k32_carrier_busy"):
        assert sym in ap_builder, sym
    py_compile.compile(str(ROOT / "native/usb-ssd-recording/build_usb_ssd_ap_uxc.py"), doraise=True)
    py_compile.compile(str(ROOT / "native/usb-ssd-recording/build_usb_ssd_media.py"), doraise=True)
    py_compile.compile(str(ROOT / "native/double-exposure/daemon/build_me_dbl_daemon.py"), doraise=True)

    ltc_h = (ROOT / "native/ltc-timecode-jam-sync/ltc_proto.h").read_text("utf-8")
    ltc_c = (ROOT / "native/ltc-timecode-jam-sync/ltc_sync_ap.c").read_text("utf-8")
    k32_c = (ROOT / "native/open-gate/src/ap/k32_100p_ap.c").read_text("utf-8")
    assert "1500000ULL" in ltc_h
    assert "k32_carrier_busy" in ltc_c and "k32_carrier_busy" in k32_c
    vfx_c = (ROOT / "native/open-gate/vfx_mlut.c").read_text("utf-8")
    assert "k60_mlut_close_enter" in vfx_c and "k60_mlut_on_reset" in vfx_c
    cp_builder = (ROOT / "native/open-gate/build_og_cp_avcam.py").read_text("utf-8")
    assert "k60_isp_color_mutex_bridge" in cp_builder and "k60_mlut_vfx_close_bridge" in cp_builder
    py_compile.compile(str(ROOT / "native/open-gate/build_og_cp_avcam.py"), doraise=True)
