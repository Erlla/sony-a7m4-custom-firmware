# Runtime components and acknowledgements

New original project code and changes published from the license transition use GNU GPLv3 (GPL-3.0-only). Historical MIT material retains its existing grants. Portable builds include both texts in `licenses/`. [Project license](https://github.com/Erlla/sony-a7m4-custom-firmware/blob/main/LICENSE) · [Historical MIT notice](https://github.com/Erlla/sony-a7m4-custom-firmware/blob/main/LICENSE-MIT-LEGACY)

The five camera-side helper sources at commit `d849c6074a0da9433e24288eee2ef64e3b7561bd` have an explicit MIT scope clarification, including the upstream helper attribution found during source review. Portable builds carry the complete notices in `licenses/HISTORICAL-LICENSE.md`. [Historical helper notice](https://github.com/Erlla/sony-a7m4-custom-firmware/blob/main/no-fastboot-install/software/HISTORICAL-LICENSE.md)

The no-Fastboot installation approach references [YuuLuo/a7c2-camera-tools](https://github.com/YuuLuo/a7c2-camera-tools). The 1.04 precompiled persistent RPC worker, streaming block transport, `/setting/updater/dat4` version bypass, and 4-site `p1` updater bypass architecture reference [xcsilent/a7iv-video-extensions](https://github.com/xcsilent/a7iv-video-extensions) (GPLv3). USB protocol research also relies on the public work listed in the repository [REFERENCES.md](../../REFERENCES.md).

Runtime components are **not vendored here**. The build consumes separately supplied, hash-locked files and retains their accompanying licenses. A project source license does not relicense manufacturer drivers or third-party binaries.

| Component | Purpose and primary source |
|---|---|
| CPython / Tcl / Tk | Isolated Python and UI runtime; [CPython](https://github.com/python/cpython) and its bundled license files |
| PyUSB / libusb-package / importlib_resources | USB access; [PyUSB](https://github.com/pyusb/pyusb), [libusb-package](https://github.com/pyocd/libusb-package) |
| Sony-PMCA-RE | Authentication constants and compatible SHA-1 helper; [Sony-PMCA-RE](https://github.com/ma1co/Sony-PMCA-RE) |
| Dissect FAT / SquashFS / cstruct / util | Filesystem parsing; [Dissect](https://github.com/fox-it/dissect) |
| pyelftools | ELF validation; [pyelftools](https://github.com/eliben/pyelftools) |
| cryptography / cffi / pycparser | Existing RSA public-key format handling; [cryptography](https://github.com/pyca/cryptography), [cffi](https://github.com/python-cffi/cffi), [pycparser](https://github.com/eliben/pycparser) |
| squashfs-tools-ng | Filesystem rebuilding; [squashfs-tools-ng](https://github.com/AgentD/squashfs-tools-ng) (original GPL/LGPL terms as applicable) |
| Zig / Clang / LLVM | Build-time only (since 1.04) AArch64 compilation of `libJit_template.so` (not shipped in user packages); [Zig](https://github.com/ziglang/zig) and included component notices |
| Reviewed WinUSB binding package | libwdi-generated self-signed binding catalogs, in-box WinUSB, and catalog-matched WDF/WinUSB coinstallers; original component terms apply |

Exact runtime versions and component digests are in [dependencies.json](dependencies.json). This is a dependency lock, not a list of camera backups or a firmware package. A runtime asset ZIP can be supplied locally even when no binary release is hosted on GitHub.

[assets-files.json](assets-files.json) lists every pinned asset (3257 files across nine locked groups), byte count and SHA-256. [assets-sources.json](assets-sources.json) records available package metadata and twelve retained license files. Metadata project URLs are identification aids, not verified exact archive recipes. [prepare_assets.py](prepare_assets.py) exports only these exact files from an existing trusted portable ZIP, with no line-ending conversion and with dist-info retained. App, state, firmware and all unlisted inputs are excluded. The author USB archive URL and whole-archive digest are now public in assets-sources.json; prepare_assets.py --download verifies that digest before exact export. Official-archive reconstruction and a complete per-file upstream-license mapping remain follow-up work; the driver group includes all six required files; other group locks are unchanged.
