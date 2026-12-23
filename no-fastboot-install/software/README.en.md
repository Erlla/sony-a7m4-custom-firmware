# M4 desktop and AI Agent 1.04

This is the canonical shared source for both the Windows x64 desktop toolbox and `--agent` CLI entry. Both share the same precompiled AArch64 RPC worker, `dat4` version management, 4-site `p1` updater patch core, and USB recovery backend. [中文](README.md) · [Agent prompt](../agent/PROMPT.zh-CN.md) · [Build guide](RELEASING.md).

1.04 replaces the legacy 600-second RAM menu window and runtime Zig compilation with:
- A precompiled single-template persistent AArch64 RPC worker (`app/rpc_worker/libJit_template.so`, ~18 KiB, LZSS-packed static worker + 128-byte `M4BT0001` config slot). The shipped package drops ~200 MiB `tools/zig`, shrinking total portable size from ~255 MiB to ~60 MiB.
- 256 KiB streaming block reads (`< 1 MiB` camera tmpfs) with on-camera full-partition SHA-256 verification (`OP_HASH_BLOCK`).
- A single-session preparation flow: full `p1` backup and compatibility inspection first (zero writes on incompatible firmware), atomic `/setting/updater/dat4` update to `6.00`, 4-site `/dev/cnflasha1` signature/version bypass (`libsdfileinputupdaterapi.so` + `libupdatercorecommon.so`), same-session independent full readback, and automatic normal-USB restore attempt.
- A 4-tab desktop toolbox (`One-click Prepare`, `Version (dat4)`, `Updater & Restore (p1)`, `Partition Backup` to camera SD or PC).
- Sequential multi-body ILCE-7M4 support (`body_scope = any_single_ilce_7m4`): one-time per-user driver setup works across multiple M4 bodies connected one at a time, with a strict per-session body lock (mid-operation swaps and simultaneous multi-camera connections remain blocked) and per-body backup directories (`backups/body_<8hex>/`).

Version: `1.04`. Agent build: `1.04-agent-20261223-r1`. Architecture draws inspiration from [xcsilent/a7iv-video-extensions](https://github.com/xcsilent/a7iv-video-extensions) (GPLv3), [YuuLuo/a7c2-camera-tools](https://github.com/YuuLuo/a7c2-camera-tools), and [QAQLeonard/a7c2-tools](https://github.com/QAQLeonard/a7c2-tools).

See `README.md` and `RELEASING.md` for asset acquisition, building and offline verification. Runtime assets are locked separately; no private state, firmware or camera libraries are published. Offline tests do not establish clean-PC or physical-camera acceptance.
