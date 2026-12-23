"""Packaged 1.04 verification: no bundled Zig, valid precompiled RPC worker, CLI & toolbox flow."""
from __future__ import annotations

import argparse
from contextlib import contextmanager
import hashlib
import json
from pathlib import Path
import subprocess
import sys
import tempfile
from unittest.mock import patch


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--package", type=Path, required=True)
    root = parser.parse_args().package.resolve(strict=True)

    # 1. Confirm runtime Zig compiler is NOT bundled in the 1.04 shipped package
    assert not (root / "tools/zig").exists(), "1.04 package must not bundle tools/zig"
    manifest = json.loads((root / "app/release.json").read_text("utf-8"))
    assert manifest["version"] == "1.04"
    assert manifest.get("runtime_compiler_bundled") is False

    # 2. Verify packaged precompiled AArch64 worker template matches manifest & ELF audit
    tpl_path = root / "app/rpc_worker/libJit_template.so"
    worker_meta = json.loads((root / "app/rpc_worker/worker_manifest.json").read_text("utf-8"))
    tpl_bytes = tpl_path.read_bytes()
    tpl_sha = hashlib.sha256(tpl_bytes).hexdigest()
    assert tpl_sha == worker_meta["template"]["sha256"]
    assert manifest["files"]["app/rpc_worker/libJit_template.so"] == tpl_sha

    for rel in ("app", "vendor/python", "vendor/squashfs", "vendor/usb",
                "app/rpc_worker", "app/workflow", "app/provider", "app/ui"):
        p = str(root / rel)
        if p not in sys.path:
            sys.path.insert(0, p)

    import build_worker
    import rpc_client
    import toolbox_engine
    import version_bcd
    from product_integrity import verify_release

    verify_release()
    audit = build_worker.audit_template_elf(tpl_bytes)
    assert audit["has_dt_init"] is True
    assert audit["dt_needed"] == 0
    assert audit["reloc_types"] == [1027]
    assert audit["dynsyms"] == ["_init", "g_boot_cfg"]
    assert audit["bytes"] <= rpc_client.MAX_JIRITSU_UPLOAD

    # 3. Exercise real packaged CLI read-only commands
    py_exe = str(root / "runtime/python/python.exe")
    for args, key in (
        (["--check"], "integrity"),
        (["simple-status"], "phase"),
        (["toolbox-backups"], "passed"),
    ):
        proc = subprocess.run(
            [py_exe, "-I", "-B", "-X", "utf8", str(root / "app/entry.py"), *args],
            check=True, capture_output=True, text=True, encoding="utf-8", timeout=60,
        )
        data = json.loads(proc.stdout)
        assert key in data, f"Missing {key} in output of {args}"

    # 4. Run full packaged 1.04 single-session workflow against in-memory mock camera
    here = Path(__file__).resolve().parent
    if str(here) not in sys.path:
        sys.path.insert(0, str(here))
    import test_rpc_worker_unit as unit_mod

    p1_orig = b"\x11" * (300 * 1024)
    p1_cand = b"\x11" * 1024 + b"\x22" * 64 + b"\x11" * (300 * 1024 - 1088)
    sess = unit_mod.FakeCameraSession(p1_orig, dat4_ver="6.02")

    class FakeProvider:
        def check(self): return dict(passed=True)
        def preflight(self, folder): pass
        def bind(self, folder): pass
        @contextmanager
        def session(self, folder):
            yield sess
        def restore(self, folder, confirmation=False):
            return "VERIFIED"

    def fake_inspect(raw):
        patched = raw == p1_cand
        return dict(
            lineage="stock",
            trust_state="stock_key_version_true" if patched else "stock_key_gate",
            trust_label="已四点放行" if patched else "官方原厂",
            bypass_ready=patched,
            p1_sha256=hashlib.sha256(raw).hexdigest(),
            bytes=len(raw),
            key_sha256="0" * 64,
            initrd_sha256="1" * 64,
            p1chksum_valid=True,
        )

    def fake_plan_bypass(raw, work_dir):
        win = dict(
            offset=1024, length=64,
            before_bytes=p1_orig[1024:1088],
            after_bytes=p1_cand[1024:1088],
            before_sha256=hashlib.sha256(p1_orig[1024:1088]).digest(),
            after_sha256=hashlib.sha256(p1_cand[1024:1088]).digest(),
        )
        return dict(
            mode="bypass", lineage="stock",
            before=fake_inspect(p1_orig), after=fake_inspect(p1_cand),
            original_p1=p1_orig, candidate_p1=p1_cand,
            windows=[win], changed_bytes=64, no_change=False,
        )

    with tempfile.TemporaryDirectory(prefix="m4-pkg-rpc-") as td:
        troot = Path(td)
        (troot / "backups").mkdir()
        (troot / "workflow/flows").mkdir(parents=True)
        with patch.object(toolbox_engine, "backups_root", return_value=troot / "backups"), \
             patch.object(toolbox_engine, "inspect_p1", side_effect=fake_inspect), \
             patch.object(toolbox_engine, "plan_bypass", side_effect=fake_plan_bypass), \
             patch.object(toolbox_engine.flow_state, "PRIVATE", troot / "workflow"), \
             patch.object(toolbox_engine.flow_state, "POINTER", troot / "workflow/flow.json"), \
             patch("standalone_usb_restore.require_clear", return_value=None):
            res = toolbox_engine.run_oneclick(
                ready=True, target_version="6.00", auto_restore_usb=True,
                provider_factory=FakeProvider,
            )
            assert res["phase"] == "COMPLETE" and res["ready_for_camera_install"] is True
            assert res["dat4_before"] == "6.02" and res["dat4_version"] == "6.00"
            assert res["normal_usb_restored"] is True
            assert version_bcd.decode_bcd(bytes(sess.dat4)) == "6.00"
            assert bytes(sess.p1) == p1_cand

    receipt = dict(
        passed=True,
        version=manifest["version"],
        runtime_compiler_bundled=False,
        template_sha256=tpl_sha,
        template_bytes=audit["bytes"],
        checks=[
            "no_bundled_zig",
            "precompiled_template_elf_and_manifest_match",
            "packaged_cli_readonly_commands",
            "packaged_single_session_oneclick_end_to_end",
        ],
        device_operations=0,
    )
    out = root / "state/source_tests/rpc_toolbox.json"
    out.parent.mkdir(parents=True, exist_ok=True)
    out.write_text(json.dumps(receipt, indent=2) + "\n", encoding="utf-8")
    print(json.dumps(receipt))


if __name__ == "__main__":
    main()
