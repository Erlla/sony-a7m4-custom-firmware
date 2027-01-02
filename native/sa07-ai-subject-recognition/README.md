# SA07 Hardware Dictionary AI Subject Recognition (`libaf.so` + Stage 1C AP Bridge)

Native sources and standalone builder for **Method 37** ([中文指南](../../methods/37-sa07-ai-subject-recognition/README.md) · [English Guide](../../methods/37-sa07-ai-subject-recognition/README.en.md) · [Manifest](reference-layout.json)).

> **Upstream License & Attribution (Apache-2.0)**: `src/af_core.c` and `include/*.h` are ported from [`xcsilent/a7iv-video-extensions`](https://github.com/xcsilent/a7iv-video-extensions) (`9afeaf8b`) under the Apache License, Version 2.0. See [LICENSE](LICENSE) and [NOTICE](NOTICE) in this directory for complete terms and modification disclosures.

## Directory Layout

| Path | Role |
|---|---|
| `src/af_core.c` | Core SA07 dictionary manager (`libaf.so`, `a7iv_plugin_init`): `.afm` validation & import from unified card root `/AFM`, `/cert/af/` persistent store (ASCII case-insensitive matching), `/usr/sabin/` bind-mount hot-swap, Manage AF Models menu & Subject Detection integration, Switch Subject Detection 526 checkboxes, Custom Key / Touch OSD 1373 cycling, Fn/OSD dynamic icons, and Warm Suspend `af_on_power_off` drain. |
| `include/{af_abi.h, raw_bridge_abi.h, a7iv_plugin_abi.h, a7iv_sony_menu.h}` | Plugin ABI, bridge contract, `.afm` container definitions, and Sony MenuDB structures. |
| `ap/sa07_af_ap.c` | Stage 1C `PH[28]` AP bridge compiled into `appFw.so` by [`native/usb-ssd-recording/build_usb_ssd_ap_uxc.py`](../usb-ssd-recording/build_usb_ssd_ap_uxc.py): cold-boot `dlopen` (`/log/libaf.so` override or `/usr/lib/libaf.so`), 7-buffer layout injection, `1581..1586` `ui_id_to_raw_page` unblock, Screen 749 cursor fallback, Fn/OSD icon hooks, Switch 526 hooks, and graceful stock fallback. |
| `build_sa07_af.py` | Standalone Zig 0.14+ cross-compiler (`aarch64-linux-gnu.2.17`, `-mcpu=cortex_a35`, `-mno-outline-atomics`) with strict ELF/ABI (`GLIBC <= 2.25`, zero `.init_array`/`.fini_array`, single export `a7iv_plugin_init`, `<= 268 KiB`) and Capstone ISA (0 LSE, 0 RCPC) audits. |
| `LICENSE`, `NOTICE` | Upstream Apache-2.0 license text and Section 4(b) modification notice. |

## Build `libaf.so`

```powershell
python native/sa07-ai-subject-recognition/build_sa07_af.py --output output/sa07-ai-subject-recognition/libaf.so --zig path/to/zig
```

Install the resulting `libaf.so` at `/usr/lib/libaf.so` (`/lib/libaf.so` on `nflasha15`), paired with a Stage 1C `appFw.so` built by [`native/usb-ssd-recording/build_usb_ssd_ap_uxc.py`](../usb-ssd-recording/build_usb_ssd_ap_uxc.py). Zero CP modifications are required; creating `/log/disable_af` or `/log/disable_plugins` disables the plugin cleanly with 100% stock fallback.
