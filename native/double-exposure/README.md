# In-Camera 4-Mode Double Exposure & Full-Screen Ghost Overlay Source

Self-contained authored C / ARM64 sources, standalone static daemon builder, and exact A7M4 layout manifest for **Method 26: In-Camera 4-Mode Double Exposure & Full-Screen Ghost Overlay** on Sony ILCE-7M4 (A7 IV).

See:
- [Method 26: In-Camera Double Exposure](../../methods/26-double-exposure/README.md) ([English](../../methods/26-double-exposure/README.en.md))
- [Reference Layout Manifest](reference-layout.json)

## Upstream Inspiration & Attribution

The full-screen OSD ghost overlay concept (`libObj.so` pre-present framebuffer blend & orientation handling) is inspired by [`Uncle-pika/A7C2-Full-Screen-Multi-Exposure-Ghost-Overlay`](https://github.com/Uncle-pika/A7C2-Full-Screen-Multi-Exposure-Ghost-Overlay), re-implemented from scratch for Sony ILCE-7M4's freestanding Stage 1C `PH[28]` AP pipeline and paired with a dedicated NEON-accelerated AArch64 JPEG synthesis daemon.

## Contents

- `me_dbl_proto.h`: Shared ABI between the freestanding `appFw.so` AP controller and static Linux daemon (`UNIX` socket `/tmp_wbshd/me_dbl.sock`, staging `/tmp_wbshd/me_{in1,in2,out}.jpg` & `me_dbl_ghost.bin`, 4 blend modes `Average`/`Brighten`/`Darken`/`Additive`, 3 pre-rotated ghost planes, `/setting/me_dbl.dat` persistence).
- `ap/` (compiled into `appFw.so` `PH[28..29]` by [`native/usb-ssd-recording/build_usb_ssd_ap_uxc.py`](../usb-ssd-recording/build_usb_ssd_ap_uxc.py)):
  - `me_dbl_ap.c` / `me_dbl_ap.h`: Native `Shooting -> Drive Mode` menu entry (`MID 499 / 0x1f3`, `pub_id 0x01e7`) and Still Fn Menu customization (`me_dbl_fn_belt_gate_hook` / `me_dbl_fn_tile_icon_hook` in `native/cine-ei/cine_ei_ap.c`) with JPEG/RAW+JPEG & Single-Shooting-only (`ME_DBL_CONT_BURST_MASK = 0x0007FFFEu`) interlocks (`0x0204E909`, `0x0204E910`), Off-toggle & concurrency hardening (`cfg_flushed_gen`, `session_gen`, power-off flush), event-driven dual-slot capture via `libmpr.so` `_ZN3mpr28gp_evtStillWriteFinishedFuncE`, lazy futex-parked background synthesis worker (0 Hz idle), Playback long-press Trash manual 2-shot blend, DCF + `sidb` atomic registration, and Warm Suspend/Resume quiesce.
  - `me_dbl_ghost.c` / `me_dbl_ghost.h`: LiveView full-screen RGBA4444 ghost overlay renderer hooked into the `libObj.so` pre-present pipeline, automatically adapting to Landscape / Portrait CW / Portrait CCW screen rotation.
  - `me_dbl_banner.c` / `me_dbl_banner.h`: Minimal OSD status banner indicating active shot state and synthesis progress.
- `daemon/`:
  - `me_dbl_daemon.c`, `me_dbl_jpeg.c/.h`, `me_dbl_exif.c/.h`, `me_dbl_ghost_render.c/.h`: Self-contained C99 static AArch64 Cortex-A53 daemon (`/usr/ssh/me_dbl_daemon`) with ARMv8.0 NEON row blending (`urhadd`/`umax`/`umin`/`uqadd`), lossless 33 MP JPEG acceleration (4B SWAR bitstream writer, 4:2:2 YCbCr NEON Average fast path, 4×4 half-IDCT ghost renderer, 512 KiB transient `mmap` I/O, reciprocal `sqdmulh`/`sshl` quantization with zero hot `udiv`, branchless `clz`, NEON `vld3`/`raddhn` RGB->YCbCr, division-free DDA thumbnail accumulation), custom non-float formatters (zero musl `printf_core`/quad-float/strerror bloat, zero ARMv8.1 LSE, zero ARMv8.3 RCPC), EXIF/ICC preservation with rebuilt 160×120 thumbnail, 3-plane Bayer-dithered ghost rendering, and release `--no-log` (`-DME_DBL_NO_LOG`) mode fitting comfortably within the 268 KiB `nflasha15` ext2 single-indirect ceiling.
  - `build_me_dbl_daemon.py`: Standalone CLI builder cross-compiling `me_dbl_daemon` via Zig (`aarch64-linux-musl`) and verifying ELF64 AArch64 static/stripped layout (`.comment` stripped), ext2 size budget, NEON blend & JPEG acceleration ops, zero `printf_core`, zero LSE, and zero RCPC instructions.

## Building `me_dbl_daemon`

```powershell
python native/double-exposure/daemon/build_me_dbl_daemon.py `
  --output output/double-exposure/me_dbl_daemon `
  --zig    zig
```

No Sony firmware binaries are bundled in this repository.
