"""Dataset catalog & local directory bootstrapper for A7 IV AF retraining.

Creates clean folder structure under build/af_trainer/data/ and tracks
recommended benchmark datasets and conversion formats for each of the 4 AF engines.
"""
from __future__ import annotations

import argparse
import sys
from pathlib import Path

TOOL_ROOT = Path(__file__).resolve().parents[1]
if str(TOOL_ROOT) not in sys.path:
    sys.path.insert(0, str(TOOL_ROOT))

from paths import DATA_DIR as DATA_ROOT  # noqa: E402

CATALOG = {
    "pdn": {
        "target_file": "pdn_dic.bin (72,988 B)",
        "task": "Human Eye / Pupil Detection (22x22 Y, 13-layer CNN)",
        "datasets": [
            ("LaPa", "22,168 张含 106 点（含精确瞳孔坐标）人脸关键点集"),
            ("COCO val2017 + WIDER FACE", "自然场景多姿态人脸/眼部与无人脸背景集"),
        ],
    },
    "fdn": {
        "target_file": "fdn_front_dict.bin / fdn_side_dict.bin (103,316 B x2)",
        "task": "Human Face + Eye Keypoint Detection",
        "datasets": [
            ("WIDER FACE", "小目标/暗光/遮挡/侧脸人脸检测基准"),
            ("WFLW", "98点关键点（含瞳孔/大姿态/表情/遮挡/模糊）"),
            ("300W-LP / AFLW2000", "大角度侧脸与眼部关键点，专补 fdn_side_dict"),
        ],
    },
    "aed2": {
        "target_file": "aed2_dic1.bin (460 KB) + aed2_dic2.bin (568 KB)",
        "task": "Animal Head + Eye Keypoint Detection",
        "datasets": [
            ("AP-10K", "54种哺乳动物关键点（含左右眼、鼻尖）"),
            ("AnimalPose", "猫/狗/马/羊/牛五类常见宠物与牲畜眼部标注"),
            ("iNaturalist Mammals", "自然场景野生动物长尾数据（配合自动眼部预标注清洗）"),
        ],
    },
    "bed": {
        "target_file": "bed_dic1.bin (460 KB) + bed_dic2.bin (79 KB)",
        "task": "Bird Head + Eye Keypoint Detection",
        "datasets": [
            ("CUB-200-2011", "200种鸟类含精确左右眼/喙部关键点"),
            ("NABirds", "48,000+ 张鸟类高分辨图与关键点"),
            ("iNaturalist Aves", "飞版/复杂背景鸟类长尾数据"),
        ],
    },
}


def init_dirs() -> None:
    for key in CATALOG:
        for sub in ("raw", "processed", "eval_camera_clips"):
            (DATA_ROOT / key / sub).mkdir(parents=True, exist_ok=True)
    print(f"Initialized dataset workspace under: {DATA_ROOT}")


def list_catalog() -> None:
    for key, info in CATALOG.items():
        print(f"\n[{key.upper()}] {info['target_file']} — {info['task']}")
        for name, note in info["datasets"]:
            print(f"  - {name}: {note}")


if __name__ == "__main__":
    p = argparse.ArgumentParser(description="A7 IV AF retraining dataset manager")
    p.add_argument("--init", action="store_true", help="Create local dataset folder hierarchy")
    p.add_argument("--list", action="store_true", help="List recommended datasets for all 4 AF targets")
    args = p.parse_args()
    if args.init:
        init_dirs()
    if args.list or not args.init:
        list_catalog()
