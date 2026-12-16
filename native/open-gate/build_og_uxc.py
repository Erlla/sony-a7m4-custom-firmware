"""Extend 34 common string_*.uxc language banks with OpenGate, 3.5K/5.8K, caution & LCD Calibration strings (0x0204E890..0x0204E8A4).

Works on locally supplied common UXC banks (both Sony indexed uxc\\x07 banks and legacy synthetic
UXC\\0 banks that already contain the 50 LUT UI language entries ending at 0x0204E88F, i.e. 2192
entries). Preserves all existing records byte-identically and uses Sony libObj.so's exact header
encoding (((n + 1) // 2) << 13) | n so both even and odd entry counts compute the exact data_base.
"""
from __future__ import annotations

import argparse
import hashlib
import json
from pathlib import Path
import struct

TRANSLATIONS = [
    ("片门全开", "片門全開", "Open Gate"),
    ("模式", "模式", "Mode"),
    ("4K 3:2", "4K 3:2", "4K 3:2"),
    ("5.7K 3:2", "5.7K 3:2", "5.7K 3:2"),
    ("XAVC S 4K 3:2 24/25P", "XAVC S 4K 3:2 24/25P", "XAVC S 4K 3:2 24/25P"),
    ("XAVC S 5.7K 3:2 24/25P", "XAVC S 5.7K 3:2 24/25P", "XAVC S 5.7K 3:2 24/25P"),
    ("XAVC HS 3.5K OG", "XAVC HS 3.5K OG", "XAVC HS 3.5K OG"),
    ("XAVC S 3.5K OG", "XAVC S 3.5K OG", "XAVC S 3.5K OG"),
    ("XAVC S 3.5K HD", "XAVC S 3.5K HD", "XAVC S 3.5K HD"),
    ("XAVC HS 3.5K HD", "XAVC HS 3.5K HD", "XAVC HS 3.5K HD"),
    ("已开启图片配置文件，自定义创意外观不会生效", "已開啟相片設定檔，自訂風格外觀不會生效", "Picture Profile On: Look inactive"),
    ("代理录制开启后无法使用片门全开功能", "代理錄製開啟後無法使用片門全開功能", "Cannot use Open Gate when\nProxy Recording is On."),
    ("XAVC HS 5.8K->4K", "XAVC HS 5.8K->4K", "XAVC HS 5.8K->4K"),
    ("XAVC S-I 5.8K->HD", "XAVC S-I 5.8K->HD", "XAVC S-I 5.8K->HD"),
    ("当前为NTSC制式，请切换至PAL制式以使用5.8K超采功能", "當前為NTSC制式，請切換至PAL制式以使用5.8K超採功能", "5.8K oversampling requires PAL.\nSwitch NTSC/PAL Selector to PAL."),
    ("屏幕校色", "螢幕校色", "LCD Calibration"),
    ("调节显示屏白平衡、伽马与饱和度。", "調節螢幕白平衡、伽瑪與飽和度。", "Adjust LCD color balance, gamma, and saturation."),
    ("开始调色", "開始調色", "Start Calibration"),
    ("关闭菜单并在当前画面底部打开调色栏。", "關閉選單並在目前畫面底部開啟調色欄。", "Close menu and open LCD calibration bar."),
    ("恢复出厂色彩", "恢復原廠色彩", "Reset to Stock"),
    ("清除已保存的屏幕校色并恢复原厂色彩。", "清除已儲存的螢幕校色並恢復原廠色彩。", "Clear saved calibration and restore stock LCD colors."),
]
EXPECTED_START_RID = 0x0204E890


def encode_uxc_h3(count: int) -> int:
    """Exact Sony libObj.so (0x1228c0 / 0x141548..0x14164c) 16-bit-index header u32(+12) encoding.

    libObj.so decodes:
      count     = h3 & 0x1fff
      data_base = 16 + ((h3 >> 11) & 0x7ffc) == 16 + ((h3 >> 13) * 4)
    Naive count * 0x1001 fails for odd counts (shifting data_base -4 bytes).
    """
    return (((count + 1) // 2) << 13) | count


def uxc_layout(raw: bytes) -> tuple[int, int, int]:
    if len(raw) < 16 or raw[:4] not in (b"uxc\x07", b"UXC\x00"):
        raise ValueError("Expected common uxc\\x07 or UXC\\0 bank")
    h3 = struct.unpack_from("<I", raw, 12)[0]
    count = h3 & 0x1FFF
    base = 16 + ((h3 >> 11) & 0x7FFC)
    expected_base = (16 + 2 * count + 3) & ~3
    if base != expected_base or not (0 < count <= 0x2000) or base > len(raw):
        raise ValueError(f"Unexpected UXC count/base header: h3={h3:#x} count={count:#x} base={base:#x}")
    first_stored = None
    for i in range(count):
        rel = struct.unpack_from("<H", raw, 16 + 2 * i)[0]
        if rel != 0xFFFF:
            first_stored = struct.unpack_from("<I", raw, base + rel * 4)[0] - i
            break
    if first_stored is None:
        raise ValueError("Empty UXC bank")
    return count, base, first_stored


def parse_uxc(raw: bytes) -> dict[int, str]:
    count, base, _ = uxc_layout(raw)
    out: dict[int, str] = {}
    for i in range(count):
        rel = struct.unpack_from("<H", raw, 16 + 2 * i)[0]
        if rel == 0xFFFF:
            continue
        pos = base + rel * 4
        sid = struct.unpack_from("<I", raw, pos)[0] - 0x1C000000
        end = raw.index(b"\x00", pos + 4)
        out[sid] = raw[pos + 4:end].decode("utf-8")
    return out


def extend_shared_uxc(raw: bytes, filename: str, *, allow_any_start: bool = False) -> tuple[int, bytes]:
    before = parse_uxc(raw)
    count, base, stored_first = uxc_layout(raw)
    rid = stored_first - 0x1C000000 + count
    if not allow_any_start and rid != EXPECTED_START_RID:
        raise ValueError(
            f"{filename}: next string ID is {rid:#x}, expected {EXPECTED_START_RID:#x} "
            "(apply LUT UI language resources 0x0204E85E..0x0204E88F first or pass --allow-any-start)"
        )
    n = count + len(TRANSLATIONS)
    new_base = (16 + 2 * n + 3) & ~3
    out = bytearray(raw[:16 + 2 * count]) + b"\xff\xff" * len(TRANSLATIONS)
    out.extend(bytes(new_base - len(out)))
    out.extend(raw[base:])
    struct.pack_into("<I", out, 12, encode_uxc_h3(n))
    lang = 0 if "simplifiedchinese" in filename else 1 if "traditionalchinese" in filename else 2
    for i, row in enumerate(TRANSLATIONS):
        out.extend(bytes(-len(out) % 4))
        rel = (len(out) - new_base) // 4
        if rel >= 0xFFFF:
            raise OverflowError(f"{filename}: UXC 16-bit record offset overflow ({rel})")
        struct.pack_into("<H", out, 16 + 2 * (count + i), rel)
        out.extend(struct.pack("<I", stored_first + count + i) + row[lang].encode("utf-8") + b"\x00")
    out.extend(bytes(-len(out) % 4))
    result = bytes(out)
    after = parse_uxc(result)
    if any(after.get(k) != v for k, v in before.items()):
        raise ValueError(f"{filename}: existing UXC strings altered")
    expected_tail = {
        4: "XAVC S 4K 3:2 24/25P",
        5: "XAVC S 5.7K 3:2 24/25P",
        6: "XAVC HS 3.5K OG",
        7: "XAVC S 3.5K OG",
        8: "XAVC S 3.5K HD",
        9: "XAVC HS 3.5K HD",
        10: TRANSLATIONS[10][lang],
        11: TRANSLATIONS[11][lang],
        12: "XAVC HS 5.8K->4K",
        13: "XAVC S-I 5.8K->HD",
        14: TRANSLATIONS[14][lang],
        15: TRANSLATIONS[15][lang],
        16: TRANSLATIONS[16][lang],
        17: TRANSLATIONS[17][lang],
        18: TRANSLATIONS[18][lang],
        19: TRANSLATIONS[19][lang],
        20: TRANSLATIONS[20][lang],
    }
    for off, label in expected_tail.items():
        if after.get(rid + off) != label:
            raise ValueError(f"{filename}: appended OpenGate/3.5K/caution string mismatch at +{off}")
    return rid, result


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(
        description="Append OpenGate, 3.5K/5.8K, caution & LCD Calibration strings (0x0204E890..0x0204E8A4) to 34 common UXC banks."
    )
    parser.add_argument("--input-dir", required=True, type=Path, help="Directory with common string_<lang>.uxc banks")
    parser.add_argument("--output-dir", required=True, type=Path, help="Output directory")
    parser.add_argument("--allow-any-start", action="store_true", help="Allow starting ID other than 0x0204E890")
    parser.add_argument("--report", type=Path, help="Optional JSON report path")
    args = parser.parse_args(argv)

    args.output_dir.mkdir(parents=True, exist_ok=True)
    rows = []
    for p in sorted(args.input_dir.glob("string_*.uxc")):
        if p.name.endswith(("_horizontal.uxc", "_vertical.uxc", "_f.uxc")):
            continue
        raw = p.read_bytes()
        rid, out = extend_shared_uxc(raw, p.name, allow_any_start=args.allow_any_start)
        (args.output_dir / p.name).write_bytes(out)
        rows.append({
            "file": p.name,
            "start_rid": hex(rid),
            "input_sha256": hashlib.sha256(raw).hexdigest(),
            "output_sha256": hashlib.sha256(out).hexdigest(),
            "bytes": len(out),
        })
    if args.report:
        args.report.write_text(json.dumps({"count": len(rows), "files": rows}, ensure_ascii=False, indent=2) + "\n", "utf-8")
    print(f"Extended {len(rows)} common UXC bank(s) with OpenGate + 3.5K + caution labels into {args.output_dir}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
