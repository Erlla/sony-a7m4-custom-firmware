# BODYDATA `verifyKey` Patch & Deep-Verify Tool

Standalone Python CLI and Tkinter GUI tool for patching the embedded updater (`0400_updater/dev/nflasha1`) inside an ILCE-7M4 (CXD90057) `BODYDATA.DAT` package, re-encrypting modified FDAT frames, re-signing with RSA-2048, and running 12-point integrity checks (C1–C14).

See [methods/01-custom-signing/README.md](../../methods/01-custom-signing/README.md) ([English](../../methods/01-custom-signing/README.en.md)) for the trust model, signing rules and security boundaries.

## What it does

1. Decodes the UFU / FDAT container (`KEY_AES` ECB header + `KEY_K8` CBC frames) to locate `0400_updater/dev/nflasha1` and `0401_updater_sum/updater.sum` in the firmware TAR.
2. Extracts `boot/initrd.img` (SquashFS) from `nflasha1` (FAT12) via `squashfs-tools-ng` (`sqfs2tar` / `tar2sqfs`).
3. Patches `Updater::SignatureVerification::verifyKey(char const*)` to `mov w0,#0 ; ret` (`00008052c0035fd6`) in all four updater libraries (`libsdfileinputupdaterapi.so`, `libupdaterapi.so`, `libseninputupdaterapi.so`, `libuudfileinputupdaterapi.so`), resolving `.dynsym` first and validating entry prologues against known offsets.
4. Replaces `etc/VerificationKey.pem` with the public key matching the signing private key.
5. Rebuilds `initrd.img`, updates `p1chksum` (MD5) inside `nflasha1`, updates `updater.sum` (CRC32 of `nflasha1`), re-encrypts from the first changed 1024 B FDAT frame onward, signs `[0x7C, end-12-256)` with RSA-2048 PKCS#1 v1.5 SHA-256, and updates the `DEND` CRC32.
6. Verifies the resulting DAT independently across checks C1–C14 (UFU layout, DEND CRC, all frame checksums, UDTRFIRM header CRC, embedded & external public-key RSA verification, 4/4 `verifyKey` stubs, `p1chksum` MD5, `updater.sum` CRC32, frame-level diff against source, initrd-level diff against source, and private/public key-pair consistency).

## Prerequisites

- Python 3.11+ with `cryptography` and `numpy` (`pip install -e ".[firmware]"`).
- `squashfs-tools-ng` (`sqfs2tar` and `tar2sqfs`), resolved automatically from `--tools-dir`, `A7M4_SQUASHFS_DIR`, `vendor/local/bin` (standard `docs/setup.md` layout), or `PATH`. External binaries are not bundled in Git.
- A matching RSA-2048 key pair. Defaults point to the maintainer's intentionally public test pair in `keys/published/` (see warnings in [keys/published/README.md](../../keys/published/README.md)); pass `--key` and `--pub` to use your own offline key pair.

## Usage

```powershell
# Build a patched & re-signed DAT (replace --key / --pub with your own keys for private trust)
python -X utf8 tools/bodydata_verifykey/cli.py build `
  --src local/BODYDATA.DAT `
  --out output/BODYDATA_mod.DAT `
  --key keys/published/A7M4_updater_private.pem `
  --pub keys/published/A7M4_updater_public.pem

# Deep-verify the output DAT against the source DAT
python -X utf8 tools/bodydata_verifykey/cli.py verify `
  --dat output/BODYDATA_mod.DAT `
  --source local/BODYDATA.DAT `
  --pub keys/published/A7M4_updater_public.pem `
  --key keys/published/A7M4_updater_private.pem

# Optional Tkinter GUI
python -X utf8 tools/bodydata_verifykey/gui.py
```

## Boundaries

- **Does not bypass RSA signature verification on an unmodified camera.** The camera's already-installed updater must trust the same public key (with `verifyKey` patched) before it will accept a re-signed DAT.
- Generated `.DAT` outputs are local build artifacts and must not be committed to Git.
