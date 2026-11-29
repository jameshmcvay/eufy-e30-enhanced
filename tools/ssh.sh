#!/bin/sh
# Key-only root SSH to the E30.   ssh.sh [command]     E30_HOST overrides the address saved by `e30ctl enroll e30`.
S=$HOME/.local/state/eufy-e30/ssh
H=${E30_HOST:-$(python3 -I -c 'import json,pathlib; print(json.loads((pathlib.Path.home()/".config/e30ctl/cameras.json").read_text())["e30"]["host"])' 2>/dev/null)}
[ -n "$H" ] || { echo "No address: run ./e30ctl enroll e30 --host ADDRESS, or set E30_HOST" >&2; exit 2; }
exec ssh -F /dev/null -p 2222 -i "$S/id_ed25519" -o IdentitiesOnly=yes -o IdentityAgent=none \
    -o StrictHostKeyChecking=yes -o UserKnownHostsFile="$S/known_hosts" -o GlobalKnownHostsFile=/dev/null \
    -o ConnectTimeout=10 "root@$H" \
    ${1:+"export PATH=/system/bin:/bin:/sbin:/usr/bin:/usr/sbin; $*"}
