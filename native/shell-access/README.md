# Bounded RAM-Log SSH Wrapper (8-File p15 Layout)

`ssh_log_service.sh` is the 8th file (`/ssh/ssh_log_service.sh` in the p15 image, `/usr/ssh/ssh_log_service.sh` at runtime, mode `0755`) for the SSH/SFTP integration documented in [methods/09-shell-access/ssh-sftp.md](../../methods/09-shell-access/ssh-sftp.md).

## Why this wrapper exists

On ILCE-7M4, `/tmp`, `/etc` and `/var` share the persistent 12 MiB FAT12 p10 partition. Writing verbose `sshd` logs directly to `/tmp/sshd.log` can exhaust all free clusters (`ENOSPC`) across reboots.

## Behavior

- Waits in a detached background subshell until `/tmp_wbshd` is mounted as `tmpfs` (never blocks camera boot and never falls back to persistent `/tmp`).
- Launches `/usr/sbin/sshd -D -e -f /usr/ssh/sshd_config` and pipes `stderr` into `ssh_log_stream`.
- Rotates logs in `/tmp_wbshd/ssh/` between `sshd5.log` and `sshd5.previous.log`, capping each segment at **131,072 bytes (128 KiB)** (at most ~256 KiB in RAM).
- Truncates oversized lines and drains errors silently so log I/O never stalls `sshd`.
- Pair with `LogLevel INFO` in `/usr/ssh/sshd_config` and invoke `/bin/busybox sh /usr/ssh/ssh_log_service.sh` from the `bootin.elf` startup hook.
