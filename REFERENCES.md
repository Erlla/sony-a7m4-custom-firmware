# Reference register / 参考项目清单

整理日期 / Release review: 2026-10-18. 记录此次公开方法和工具实际用到的研究来源、运行依赖与分析工具。历史搜索结果不自动等于使用过的项目；平台参考源码不称为相机固件反编译。 / This register distinguishes research references, runtime components and offline analysis tools. Search hits alone are not attributed as dependencies, and platform source is not represented as decompiled camera firmware.

## 相机研究 / Camera research

| Project | Use / 用途 | Publication treatment / 分发处理 |
|---|---|---|
| [YuuLuo/a7c2-camera-tools](https://github.com/YuuLuo/a7c2-camera-tools) | No-Fastboot installation approach / 免 Fastboot 安装方案的研究与实现思路参考 | Acknowledged research reference; this documentation change does not vendor upstream code or payloads. / 本次文档更新不复制上游源码或 payload。 |
| [DavidBuchanan314/ILCE-7M4-RE](https://github.com/DavidBuchanan314/ILCE-7M4-RE) | BootROM serial boot, RP2040 bridge, fastboot payload/protocol, eMMC crypto/access, wiring | Reviewed local checkout `2328d18ce640e6c8cd9341efcf0043ce9042a135`; local changes/builds are separate evidence. The named historical payload, UF2 and source material are recorded separately in [fastboot/SOURCES.md](fastboot/SOURCES.md), with upstream licensing status preserved. |
| [DavidBuchanan314/fwtool.py — a7iv](https://github.com/DavidBuchanan314/fwtool.py/tree/a7iv) | A7 IV firmware format / container extraction reference | Fork and branch identified separately from its ancestor; external tool, not vendored. |
| [ma1co/fwtool.py](https://github.com/ma1co/fwtool.py) | Sony UFU/firmware format and extraction foundation | Upstream MIT source; attribution retained by reference, not copied here. |
| [QAQLeonard/a7c2-fl23-research](https://github.com/QAQLeonard/a7c2-fl23-research) | A7C II FL2/FL3 parameters, installation research and historical0.1.0 comparison recipe / 参数、安装研究及历史0.1.0对照 | Upstream newly authored code is MIT. Matching native helpers and required attribution are recorded in the [historical helper notice](no-fastboot-install/software/HISTORICAL-LICENSE.md). A7C II offsets and USB installation are not directly applied to A7M4. Sony firmware/colour data retain their own rights. Current upstream has evolved beyond0.1.0. |
| [ma1co/Sony-PMCA-RE](https://github.com/ma1co/Sony-PMCA-RE) | Sony camera interfaces, protocol/service and firmware research background | MIT upstream; research reference, not a runtime requirement of this host. |
| [ExifTool](https://exiftool.org/) / [Sony LensType2](https://exiftool.org/TagNames/Sony.html) | Lens ID category cross-checks for the third-party lens research | Reference table, not a runtime dependency or physical lens-test evidence. No source/data table is copied here. |
| [q19032/Sony-firmware-unpacker](https://github.com/q19032/Sony-firmware-unpacker) | Public firmware decryption/key derivation research; credits fwtool | Public reference, not a claim of MIT permission for all attached artifacts. No archive copied. |
| [DavidBuchanan314/Sony-ILCE-7M4-Linux](https://github.com/DavidBuchanan314/Sony-ILCE-7M4-Linux) | Linux/platform source, hardware context | Kernel/reference source under its own per-file terms. Not decompiled firmware or an included payload. |
| [Hearts-Ace/sony-a7r5-custom-firmware](https://github.com/Hearts-Ace/sony-a7r5-custom-firmware) | Native colour parameters, grid lifecycle research, R5ColorLab LUT fitting, Real-Time Exposure Waveform V2 & Display Option Histogram Level Overlay (Method 20), and Third-Party Lens WB Compensation `LENSWB.BIN` / `LensWB-Studio.html` (Method 27) / 原生色彩参数、网格生命周期研究、R5ColorLab LUT 拟合思路、实时曝光波形图 V2 与「显示选项」直方图水平线叠加开关（方法 20），以及副厂镜头白平衡矫正 `LENSWB.BIN` / `LensWB-Studio.html`（方法 27） | Ported and adapted for A7M4 layouts (`native/exposure-waveform-v2/` and `native/third-party-lens-wb/`) with upstream attribution retained; camera-specific layouts and colour models remain A7M4-specific. / 针对 A7M4 布局完成移植与适配（`native/exposure-waveform-v2/` 与 `native/third-party-lens-wb/`）并保留上游署名；机型布局与色彩模型均为 A7M4 独立适配。 |
| [Uncle-pika/A7C2-Full-Screen-Multi-Exposure-Ghost-Overlay](https://github.com/Uncle-pika/A7C2-Full-Screen-Multi-Exposure-Ghost-Overlay) | Full-screen live-view ghost overlay and in-camera double-exposure UX concept reference (Method 26) / 机内多重曝光与全屏实时取景重影辅助交互思路参考（方法 26） | Acknowledged design reference; all A7M4 AP menu/ghost/banner and streaming NEON daemon code under `native/double-exposure/` is independently authored for ILCE-7M4 with no upstream source vendored. / 仅作交互与体验思路参考；`native/double-exposure/` 下全部 A7M4 AP 菜单/重影/状态胶囊与流式 NEON 守护进程源码均为独立原生重写，未复制上游源码。 |
| [751K/sony-look-bridge](https://github.com/751K/sony-look-bridge) | Sony Edit RAW operators and Creative Look matrix/Gamma arithmetic for the local M4 model / 本地M4模型的RAW算子与创意外观矩阵/Gamma运算 | Reference snapshot `6302d69d6ecc827503c5f110579a7c579db101c7`; upstream code is MIT. No upstream code, Sony binaries or extracted constants are included in this results publication. / 本次结果发布不含上游源码、Sony二进制或提取常量。 |
| [xcsilent/a7iv-video-extensions](https://github.com/xcsilent/a7iv-video-extensions) | Native 17³ VFX MLUT 3D-LUT, Cine EI / Cine EI Quick Dual Base ISO 800/3200 (Method 34), `0x0882` 5.8K PAL 50p modes, `0x5220` 3.2K 100p + 100p LMB Gyro/RTMD half-slot splitter (Method 35), `0x0822` S35 4K 3:2 PAL 50p (Method 36), SA07 Hardware Dictionary AI Subject Recognition `libaf.so` & offline SA07 codec / `pack_afm.py` training baseline (Method 37 & `sa07-af-training/`, commit `9afeaf8b`), `.SRAW v3` container compatibility & PC RDC6 decoder reference (Method 23, commit `60489de`), and rootless Android USB-C OTG toolbox (`A7IV USB Toolbox`) / 移植原生 17³ VFX MLUT 3D-LUT、Cine EI / Cine EI Quick 双原生基准 ISO 800/3200（方法 34）、`0x0882` 5.8K PAL 50P、`0x5220` 3.2K 100p 含 100p 陀螺仪/RTMD 半槽拆分（方法 35）、`0x0822` S35 4K 3:2 PAL 50p（方法 36）、SA07 硬件字典 AI 主体识别插件 `libaf.so` 及 SA07 编解码器/`pack_afm.py` 训练基线（方法 37 与 `sa07-af-training/`，提交 `9afeaf8b`）、`.SRAW v3` 容器格式兼容与 PC 端 RDC6 解码器参考（方法 23，提交 `60489de`），及免 Root 安卓 USB-C OTG 工具箱（`A7IV USB Toolbox`） | Apache-2.0 upstream adapted for unified A7M4 main firmware (`native/open-gate/`, `native/cine-ei/`, `native/sa07-ai-subject-recognition/`, `sa07-af-training/upstream/` & `native/cinemadng-raw-video/sraw_to_cdng.py`) with upstream attribution, `LICENSE`, and modification notices retained; Android toolbox linked externally (not vendored). / Apache-2.0 上游针对 A7M4 主线完成移植与适配（`native/open-gate/`、`native/cine-ei/`、`native/sa07-ai-subject-recognition/`、`sa07-af-training/upstream/` 与 `native/cinemadng-raw-video/sraw_to_cdng.py`）并保留署名、`LICENSE` 与修改声明；Android 工具箱以外部链接引用，未内嵌二进制。 |
| [Sumu559/sony-a7m4-tool-mac](https://github.com/Sumu559/sony-a7m4-tool-mac) | Native Apple Silicon macOS port of M4 Camera Tool (`libusb`) / M4 相机工具的 Apple Silicon macOS 原生移植版（`libusb`） | Linked as an external community tool; not vendored in this repository. / 以外部社区工具链接引用，不内嵌至本仓库。 |
| [nolan2628/ZVE10-Plugin](https://github.com/nolan2628/ZVE10-Plugin) | On-camera LCD color calibration workbench UI layout and interactive design reference (Method 18) / 机内 LCD 屏幕校色工作台界面布局与交互设计参考（方法 18） | Acknowledged UI design reference; all A7M4 C/ASM/Python calibration and `libObj.so` rendering code is independently authored with no upstream source vendored. / 仅作界面与交互设计参考；A7M4 侧 C/汇编/Python 校色与 `libObj.so` 渲染代码均为独立编写，未复制上游源码。 |

## 主机与桥接构建 / Host and bridge dependencies

| Project | Role / 用途 |
|---|---|
| [AOSP fastboot](https://android.googlesource.com/platform/system/core/+/refs/heads/main/fastboot/) | External USB host executable; source Apache-2.0/component notices; SDK binaries have their own distribution terms. |
| [squashfs-tools-ng 1.3.2](https://github.com/AgentD/squashfs-tools-ng/tree/v1.3.2) | External `sqfs2tar`/`tar2sqfs` processes. Tools GPL-3.0-or-later, libsquashfs LGPL-3.0-or-later. |
| [earlephilhower/arduino-pico](https://github.com/earlephilhower/arduino-pico) | Upstream Arduino RP2040 core, mixed per-component licenses. |
| [raspberrypi/pico-sdk](https://github.com/raspberrypi/pico-sdk) | Upstream bridge/core SDK, BSD-3-Clause plus component notices. |
| [arduino/arduino-cli](https://github.com/arduino/arduino-cli) | External bridge build tool, not required by the Python host once UF2 is built. |
| [GCC](https://gcc.gnu.org/), [GNU Binutils](https://www.gnu.org/software/binutils/) | AArch64/ARM payload compiler, assembler, linker and objcopy. External toolchain with its own GPL/runtime-exception terms. |
| [pySerial](https://github.com/pyserial/pyserial) | 3.5, RP2040 packet transport; BSD-3-Clause. |
| [pyelftools](https://github.com/eliben/pyelftools) | 0.32, ELF symbol/segment parsing; public-domain dedication/license details upstream. |
| [cryptography](https://github.com/pyca/cryptography) | 46.0.3, RSA validation/generation/signatures and AES container codec; Apache-2.0/BSD-3-Clause. |
| [OpenSSL](https://github.com/openssl/openssl), [cffi](https://github.com/python-cffi/cffi), [pycparser](https://github.com/eliben/pycparser) | Cryptography distribution/build dependencies; retain exact installed distribution notices. |
| [NumPy](https://github.com/numpy/numpy) | Optional batch UFU block checks/re-encryption; BSD-3-Clause and bundled notices. |
| [Dissect extfs](https://github.com/fox-it/dissect.extfs), [util](https://github.com/fox-it/dissect.util), [cstruct](https://github.com/fox-it/dissect.cstruct) | Optional ext image parsing, run mapping and supporting structures. Extfs pinned to 3.15 because its internal run mapping is deliberately version-specific. |
| [CPython](https://github.com/python/cpython), [setuptools](https://github.com/pypa/setuptools), [pip](https://github.com/pypa/pip) | Python runtime and source installation/build. |
| [pytest](https://github.com/pytest-dev/pytest) | Test-only dependency, MIT; its resolved dependencies retain their own notices. |

[Google USB Driver](https://developer.android.com/studio/run/win-usb) is an external SDK component **not classified as an open-source project**. It is listed for completeness because the Windows workflow uses its original signed WinUSB binding. It is not bundled here.

## 离线研究工具 / Offline research tools

| Project | Role / 用途 |
|---|---|
| [Dissect FAT](https://github.com/fox-it/dissect.fat), [SquashFS](https://github.com/fox-it/dissect.squashfs) | Historical independent filesystem extraction and audit. The published minimal FAT editor is original code. |
| [PyCryptodome](https://github.com/Legrandin/pycryptodome) | Historical firmware encryption/signing scripts and independent cryptographic checks. The published implementation uses cryptography. |
| [Capstone](https://github.com/capstone-engine/capstone) | ARM/AArch64 disassembly, instruction boundary and patch review. |
| [Unicorn](https://github.com/unicorn-engine/unicorn) | Original getter, selector, consumer and menu instruction replay in bounded synthetic contexts; not full camera emulation. |
| [Keystone](https://github.com/keystone-engine/keystone) | ARM/Thumb/AArch64 patch assembly during research. Final recipes contain the reviewed output bytes and do not require Keystone. |

不复制第三方完整源码、构建环境或大体积二进制。源码许可与工具输出/固件版权分别处理，见 [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md)。 / No full third-party trees or binary bundles are included. Source licenses and rights in firmware/tool outputs are separate; see the notices.

## 实拍报告工具 / Photo-report tools

| Project | Role |
|---|---|
| [Pillow](https://github.com/python-pillow/Pillow), [Matplotlib](https://github.com/matplotlib/matplotlib) | Offline decoding, independent RGB count/error checks, report plots. Respective upstream licenses; no packages or fonts bundled. |
| [Sharma / Wu / Dalal CIEDE2000](https://hajim.rochester.edu/ece/sites/gsharma/ciede2000/) | Reference validation with34 published test pairs. Website/paper/data cited, not relicensed or bundled. |

## 自定义声音构建 / Custom-sound build

- [Zig](https://github.com/ziglang/zig),0.15.2: external AArch64 freestanding compiler using its Clang/LLVM toolchain; used to reproduce the project's native adapters. Compiler/toolchain files are not bundled. Zig and bundled LLVM/Clang components retain their respective upstream licenses.
- ARM GNU GCC16.1.0 / Binutils: external ARMv7-A Thumb soft-float compilation for the project's CP owner and gain adapters. No compiler binaries or Sony native programs are redistributed.
- Sound C/assembly adapters, SHA-bound file recipes and the PCM/Q24/F0 converter are project-authored code. New original material and changes follow the [root GPLv3 license](LICENSE), with previously MIT-published content retaining its [historical MIT grant](LICENSE-MIT-LEGACY). Fixed source addresses, wire layouts and validation results are research facts, not original Sony source. Existing references above remain applicable to firmware extraction and offline ELF/native verification.

## Portable WinUSB installer

[Zadig / pbatard/libwdi](https://github.com/pbatard/libwdi) supplies WinUSB installation in the runtime-inclusive Fastboot archive. The official Zadig 2.9 executable is distributed unchanged with license texts and the v1.5.1 source archive. Device preset format is documented in the [upstream guide](https://github.com/pbatard/libwdi/wiki/Zadig). The preset retains the Fastboot VID/PID and Android device-interface GUID. Other bundled runtime and source inputs are recorded in [portable-inputs.json](fastboot/portable-inputs.json).


## LUT training materials

- [Training source/model/chart entry](training/README.en.md): AI-Agent execution and data identities, with independent source and asset distribution.
- [Hearts-Ace/sony-a7r5-custom-firmware](https://github.com/Hearts-Ace/sony-a7r5-custom-firmware): substantial author support for training methodology, native parameters, grid search and synthetic dense charts; not substituted for M4 hardware calibration.
- [Sony Look Bridge pinned source](training/third_party/source-manifest.json): original implementation attribution, commit and file identities.
