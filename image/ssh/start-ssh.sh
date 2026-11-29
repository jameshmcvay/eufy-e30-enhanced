#!/bin/sh
# Key-only SSH on wlan0, port 2222. A failure here must never stop the stock
# services starting. $1 is the directory holding dropbearmulti and the keys.
PATH=/system/bin:/bin:/sbin:/usr/bin:/usr/sbin
export PATH
src=${1:-/system/ssh}
state=/run/e30-ssh      # root's home in our Dropbear build; must not sit under /tmp

# Everything runs from RAM: Dropbear refuses keys it does not own, and the
# source may be an SD card that is later removed. Nothing is written to /data.
# /run is a root-owned tmpfs. Dropbear checks every directory from the key file
# up to root's home, and /tmp (world-writable) and / (uid 1000) both fail.
umask 077
mkdir "$state" 2>/dev/null || exit 0        # already started this boot
cp "$src/dropbearmulti" "$src/authorized_keys" "$src/ssh_host_ed25519_key" "$state/" || exit 0
chown -R 0:0 "$state"
chmod 700 "$state" "$state/dropbearmulti"
chmod 600 "$state/authorized_keys" "$state/ssh_host_ed25519_key"

while :; do
    address=$(ip -4 addr show dev wlan0 2>/dev/null | awk '
        $1 == "inet" { split($2,a,"/"); split(a[1],b,".");
          if (b[1] == 10 || (b[1] == 192 && b[2] == 168) ||
              (b[1] == 172 && b[2] >= 16 && b[2] <= 31)) { print a[1]; exit } }')
    if [ -n "$address" ]; then
        # Foreground: returns when the listener dies, then the address is read again.
        "$state/dropbearmulti" dropbear -F -E -e -p "$address:2222" -D "$state" \
            -r "$state/ssh_host_ed25519_key" -I 1800 -T 3
    fi
    sleep 5
done
