#!/bin/sh
# Put the boot hook and the SSH files on the camera's SD card from macOS. Run with sudo.
#   sd_update.sh /dev/diskNs1 [--factory]    --factory also adds .enter_factory_test
set -eu
dev=$1; factory=${2:-}
bin=/opt/homebrew/opt/e2fsprogs/sbin
repo=$(cd "$(dirname "$0")/.." && pwd)
home=$(eval echo "~${SUDO_USER:-$USER}")
dropbear=$home/.local/state/eufy-e30/build/dropbearmulti
want=c1c17ff2e07e59ba431a21bf07d679691f67aab1050a3c867fdc582c920d63bf

case $dev in /dev/disk*s1) ;; *) echo "use the buffered /dev/diskNs1 node"; exit 1 ;; esac
[ "$(shasum -a 256 "$dropbear" | cut -d' ' -f1)" = "$want" ] || { echo "unexpected dropbearmulti"; exit 1; }
mount | grep -q "^$dev " && { echo "$dev is mounted; eject it in Ext4 Explorer first"; exit 1; }

"$bin/e2fsck" -fy "$dev" || [ $? -le 2 ]      # 1 and 2 mean errors were corrected

cmds=$(mktemp); empty=$(mktemp)
ssh=$home/.local/state/eufy-e30/ssh
for f in "$ssh/id_ed25519.pub" "$ssh/ssh_host_ed25519_key"; do [ -f "$f" ] || { echo "missing $f; run tools/make_keys.py"; exit 1; }; done
cat > "$cmds" <<EOF
mkdir /e30
rm /tcpdump
rm /e30/dropbearmulti
rm /e30/start-ssh.sh
rm /e30/authorized_keys
rm /e30/ssh_host_ed25519_key
write $repo/sdcard/tcpdump /tcpdump
write $dropbear /e30/dropbearmulti
write $repo/image/ssh/start-ssh.sh /e30/start-ssh.sh
write $ssh/id_ed25519.pub /e30/authorized_keys
write $ssh/ssh_host_ed25519_key /e30/ssh_host_ed25519_key
sif /tcpdump mode 0100755
sif /e30/dropbearmulti mode 0100755
sif /e30/start-ssh.sh mode 0100755
sif /e30/authorized_keys mode 0100644
sif /e30/ssh_host_ed25519_key mode 0100600
EOF
if [ "$factory" = --factory ]; then echo "write $empty /.enter_factory_test" >> "$cmds"; fi
"$bin/debugfs" -w -f "$cmds" "$dev"
rm -f "$cmds" "$empty"

echo; echo "== card now =="
export DEBUGFS_PAGER=cat PAGER=cat
"$bin/debugfs" -R "ls -l /" "$dev" 2>/dev/null
"$bin/debugfs" -R "ls -l /e30" "$dev" 2>/dev/null
"$bin/debugfs" -R "dump /e30/dropbearmulti /dev/stdout" "$dev" 2>/dev/null | shasum -a 256
sync
