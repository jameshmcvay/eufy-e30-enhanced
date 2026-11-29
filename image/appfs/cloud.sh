#!/bin/sh
# Sends the Eufy cloud's host names to the camera itself, so its requests fail at once.
# app_init.sh runs this before baize_eufy; it acts only when /data/e30/settings says
# cloud=blocked. RAM only: a file in /tmp bind-mounted over /etc/hosts until the next boot.
# The E30_* variables are for tools/test_start.py.
settings=${E30_SETTINGS:-/data/e30/settings}; names=${E30_NAMES:-/system/e30/cloud-hosts}
hosts=${E30_HOSTS:-/etc/hosts}; out=${E30_RAM:-/tmp}/e30-hosts
grep -q '^cloud=blocked$' "$settings" 2>/dev/null || exit 0
grep -q " $hosts " "${E30_MOUNTS:-/proc/mounts}" && exit 0        # already in place
{ cat "$hosts"; sed 's/^/127.0.0.1 /' "$names"; } > "$out" && ${E30_MOUNT:-mount} -o bind "$out" "$hosts" && echo "cloud names blocked: $(wc -l < "$names")"
