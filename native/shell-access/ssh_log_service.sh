#!/bin/sh
# Invoked once by the existing bootin SSH hook. Do not block camera startup.
export LD_LIBRARY_PATH=/usr/lib:/lib
export LC_ALL=C

ssh_log_stream() {
    ssh_log_dir=/tmp_wbshd/ssh
    ssh_log_limit=131072
    ssh_log_bytes=0
    umask 077
    /bin/busybox mkdir -p "$ssh_log_dir"
    # Retain one preceding segment, including a previous service start.
    [ ! -f "$ssh_log_dir/sshd5.log" ] || /bin/busybox mv -f "$ssh_log_dir/sshd5.log" "$ssh_log_dir/sshd5.previous.log"
    : > "$ssh_log_dir/sshd5.log"
    while IFS= read -r ssh_log_line || [ -n "$ssh_log_line" ]; do
        [ -d "$ssh_log_dir" ] || /bin/busybox mkdir -p "$ssh_log_dir"
        ssh_log_length=$((${#ssh_log_line}+1))
        if [ "$ssh_log_length" -gt "$ssh_log_limit" ]; then
            ssh_log_line='[oversized SSH log line omitted]'
            ssh_log_length=$((${#ssh_log_line}+1))
        fi
        if [ $((ssh_log_bytes+ssh_log_length)) -gt "$ssh_log_limit" ]; then
            /bin/busybox mv -f "$ssh_log_dir/sshd5.log" "$ssh_log_dir/sshd5.previous.log"
            : > "$ssh_log_dir/sshd5.log"
            ssh_log_bytes=0
        fi
        # Keep draining on storage errors so diagnostics cannot block sshd.
        printf '%s\n' "$ssh_log_line" >> "$ssh_log_dir/sshd5.log" 2>/dev/null
        ssh_log_bytes=$((ssh_log_bytes+ssh_log_length))
    done
}

(
    while ! /bin/busybox grep -q ' /tmp_wbshd .* - tmpfs ' /proc/self/mountinfo; do
        /bin/busybox sleep 1
    done
    /usr/sbin/sshd -D -e -f /usr/ssh/sshd_config 2>&1 | ssh_log_stream
) </dev/null >/dev/null 2>&1 &
