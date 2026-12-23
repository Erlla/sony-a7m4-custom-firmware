"""Unified ILCE-7M4 p1 (/dev/cnflasha1) inspector, 4-site bypass planner, and backup restorer.

Reuses the existing reviewed receiver_stock & receiver_custom adapters so all
ELF symbol/caller/vtable, SquashFS metadata/link, FAT allocation, p1chksum,
and partition tail invariants remain strictly enforced.
"""
from __future__ import annotations

import hashlib
import importlib.util
import struct
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
P1_BYTES = 25100288
FAT_BYTES = 19377152
MAX_WINDOW_BYTES = 16384
MAX_WINDOWS = 768
MAX_STAGE_BYTES = 24 * 1024 * 1024

_ADAPTER_CACHE = {}


def _load_adapter(lineage: str):
    if lineage in _ADAPTER_CACHE:
        return _ADAPTER_CACHE[lineage]
    folder = ROOT / ("app/receiver_stock" if lineage == "stock" else "app/receiver_custom")
    if str(folder) not in sys.path:
        sys.path.insert(0, str(folder))
    spec = importlib.util.spec_from_file_location(f"_m4_p1_adapter_{lineage}", folder / "receiver.py")
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    _ADAPTER_CACHE[lineage] = module
    return module


def _trust_label(lineage: str, state: str) -> str:
    labels = {
        "stock_key_gate": "官方原厂校验器（尚未放行）",
        "stock_key_version_true": "官方公钥 + 免签/跨版本 4 点全放行（已就绪）",
        "user_key_gate": "项目自定义公钥（尚未写入 4 点免签放行）",
        "sd_signature_bypass": "项目公钥 + 仅签名放行（需补齐版本门控）",
        "user_key_legacy_version_false": "历史旧版版本门控（需修正为 bool=1 全放行）",
        "user_key_version_true": "项目公钥 + 免签/跨版本 4 点全放行（已就绪）",
    }
    return labels.get(state, f"{lineage}:{state}")


def inspect_p1(raw: bytes) -> dict:
    """Inspect a full 25,100,288 B p1 image and classify stock vs user lineage."""
    if not isinstance(raw, (bytes, bytearray)) or len(raw) != P1_BYTES:
        raise ValueError(f"需要完整 {P1_BYTES} 字节 /dev/cnflasha1 分区镜像，实际为 {len(raw) if isinstance(raw, (bytes, bytearray)) else 0}")
    raw = bytes(raw)
    errors = {}
    for lineage in ("stock", "user"):
        adapter = _load_adapter(lineage)
        try:
            report, _, _, _, _, _ = adapter.inspect_bytes(raw)
            state = report["trust_state"]
            return dict(
                lineage=lineage,
                trust_state=state,
                trust_label=_trust_label(lineage, state),
                bypass_ready=(state == adapter.GOOD_STATE),
                p1_sha256=hashlib.sha256(raw).hexdigest(),
                bytes=len(raw),
                key_sha256=report["key_sha256"],
                initrd_sha256=report["initrd_sha256"],
                p1chksum_valid=report["p1chksum_valid"],
                report=report,
            )
        except Exception as error:
            errors[lineage] = str(error)
    raise ValueError(
        "当前相机更新器（p1）不属于已审核的官方或项目 6.02 固件，已安全拒绝修改。"
        f"（stock: {errors.get('stock')}; user: {errors.get('user')}）"
    )


def _build_windows(original: bytes, candidate: bytes, spans: list[dict]) -> list[dict]:
    windows = []
    stage_bytes = 0
    for item in spans:
        start, length = item["offset"], item["length"]
        for off in range(start, start + length, MAX_WINDOW_BYTES):
            n = min(MAX_WINDOW_BYTES, start + length - off)
            a = original[off:off + n]
            b = candidate[off:off + n]
            if a == b:
                continue
            stage_bytes += 2 * n
            if len(windows) >= MAX_WINDOWS or stage_bytes > MAX_STAGE_BYTES:
                raise ValueError(f"差异窗口超出相机写入器安全上限 (windows={len(windows) + 1}, stage={stage_bytes})")
            windows.append(
                dict(
                    offset=off,
                    length=n,
                    before_bytes=a,
                    after_bytes=b,
                    before_sha256=hashlib.sha256(a).digest(),
                    after_sha256=hashlib.sha256(b).digest(),
                )
            )
    return windows


def plan_bypass(original_p1: bytes, work_dir: Path) -> dict:
    """Plan the 4-site signature + version bypass on a full 25,100,288 B p1 image."""
    info = inspect_p1(original_p1)
    lineage = info["lineage"]
    adapter = _load_adapter(lineage)
    work_dir = Path(work_dir)
    work_dir.mkdir(parents=True, exist_ok=True)
    source_path = work_dir / "source_p1.bin"
    source_path.write_bytes(original_p1)
    bundle_dir = work_dir / "bundle"
    manifest = adapter.prepare(source_path, info["p1_sha256"], bundle_dir)
    _, orig, cand = adapter.load_bundle(bundle_dir)
    no_change = (orig == cand)
    windows = [] if no_change else _build_windows(orig, cand, manifest["spans"])
    after_info = inspect_p1(cand)
    if not after_info["bypass_ready"]:
        raise ValueError("生成的候选 p1 未达到 4 点免签放行目标状态")
    return dict(
        mode="bypass",
        lineage=lineage,
        before=info,
        after=after_info,
        original_p1=orig,
        candidate_p1=cand,
        windows=windows,
        changed_bytes=manifest["changed_bytes"],
        no_change=no_change,
        bundle_dir=str(bundle_dir),
    )


def plan_restore(current_p1: bytes, backup_bytes: bytes, work_dir: Path) -> dict:
    """Plan an in-place FAT restore of boot/initrd.img + p1chksum from a p1.bin or initrd.img backup."""
    before = inspect_p1(current_p1)
    adapter = _load_adapter(before["lineage"])
    helper = adapter.helper
    low = adapter.low

    if len(backup_bytes) == P1_BYTES:
        backup_info = inspect_p1(backup_bytes)
        _, b_fat, backup_initrd, _, _, _ = _load_adapter(backup_info["lineage"]).inspect_bytes(backup_bytes)
        source_desc = f"完整 p1 备份（{backup_info['trust_label']}）"
    elif len(backup_bytes) == FAT_BYTES:
        # Wrap FAT volume with current tail to validate initrd safely
        padded = bytes(backup_bytes) + current_p1[FAT_BYTES:]
        backup_info = inspect_p1(padded)
        _, _, backup_initrd, _, _, _ = _load_adapter(backup_info["lineage"]).inspect_bytes(padded)
        source_desc = f"FAT 卷备份（{backup_info['trust_label']}）"
    elif len(backup_bytes) >= 96 and backup_bytes[:4] == b"hsqs":
        backup_initrd = bytes(backup_bytes)
        source_desc = "独立 SquashFS initrd.img 备份"
    else:
        raise ValueError("无法识别所选备份文件（仅支持 25,100,288 B 完整 p1.bin、19,377,152 B FAT 卷或 SquashFS initrd.img）")

    _, fat, old_initrd, _, _, _ = adapter.inspect_bytes(current_p1)
    if old_initrd == backup_initrd:
        return dict(
            mode="restore",
            source_desc=source_desc,
            lineage=before["lineage"],
            before=before,
            after=before,
            original_p1=current_p1,
            candidate_p1=current_p1,
            windows=[],
            changed_bytes=0,
            no_change=True,
        )

    result = bytearray(current_p1)

    def put(stream, offset, value):
        for disk, start, count in helper.map_range(fat, stream, offset, len(value)):
            if not (0 <= disk < disk + count <= FAT_BYTES):
                raise ValueError("FAT 原地写入越界")
            result[disk:disk + count] = value[start:start + count]

    stream = fat.get("boot/initrd.img").open()
    allocated = sum(n * stream.block_size for _, n in stream._runlist)
    if len(backup_initrd) > allocated:
        raise ValueError(f"备份 initrd.img ({len(backup_initrd)} B) 超过现有 FAT 分配空间 ({allocated} B)，拒绝重分配")
    put(stream, 0, backup_initrd + bytes(allocated - len(backup_initrd)))

    boot = fat.get("boot").open()
    directory = boot.read()
    hits = [i for i in range(0, len(directory) - 31, 32) if directory[i:i + 11] == b"INITRD  IMG"]
    if len(hits) != 1:
        raise ValueError("boot 目录中 INITRD.IMG 条目不唯一")
    sizeoff = hits[0] + 28
    if struct.unpack_from("<I", directory, sizeoff)[0] != len(old_initrd):
        raise ValueError("当前 initrd.img 目录项大小不匹配")
    put(boot, sizeoff, struct.pack("<I", len(backup_initrd)))

    sums = fat.get("p1chksum").open()
    old_sum = sums.read()
    old_md5 = hashlib.md5(old_initrd).hexdigest().encode("ascii")
    new_md5 = hashlib.md5(backup_initrd).hexdigest().encode("ascii")
    if old_sum.count(old_md5) != 1:
        raise ValueError("p1chksum 中旧 initrd MD5 出现次数非 1")
    new_sum = old_sum.replace(old_md5, new_md5)
    if len(new_sum) != len(old_sum):
        raise ValueError("p1chksum 替换后长度改变")
    put(sums, 0, new_sum)

    candidate = bytes(result)
    after = inspect_p1(candidate)

    # Verify all non-initrd/p1chksum FAT files & partition tail are strictly identical
    keep = lambda r: {n: h for n, h in r["files"].items() if n not in ("boot/initrd.img", "p1chksum")}
    if keep(before["report"]) != keep(after["report"]):
        raise ValueError("检测到 initrd/p1chksum 之外的 FAT 文件发生变化")
    if current_p1[FAT_BYTES:] != candidate[FAT_BYTES:]:
        raise ValueError("检测到 p1 分区尾部数据发生变化")

    spans = []
    cursor = 0
    for start, length, purpose in low.allowed_regions(fat):
        if current_p1[cursor:start] != candidate[cursor:start]:
            raise ValueError("检测到允许 FAT 区间之外的字节变化")
        spans.append(dict(offset=start, length=length, purpose=purpose))
        cursor = start + length
    if current_p1[cursor:] != candidate[cursor:]:
        raise ValueError("检测到允许 FAT 区间尾部的字节变化")

    windows = _build_windows(current_p1, candidate, spans)
    changed_bytes = sum(1 for a, b in zip(current_p1, candidate) if a != b)
    return dict(
        mode="restore",
        source_desc=source_desc,
        lineage=after["lineage"],
        before=before,
        after=after,
        original_p1=current_p1,
        candidate_p1=candidate,
        windows=windows,
        changed_bytes=changed_bytes,
        no_change=(len(windows) == 0),
    )
