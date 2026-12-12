#!/bin/sh
# Put the boot hook and SSH files on a camera card from macOS.
#   sudo tools/sd_update.sh /dev/diskNs1 [--factory]
set -eu
dev=${1:-}
case "$#:${2:-}" in 1:|2:--factory) ;; *) echo "usage: sd_update.sh /dev/diskNs1 [--factory]" >&2; exit 2 ;; esac
repo=$(cd "$(dirname "$0")/.." && pwd)
bin=/opt/homebrew/opt/e2fsprogs/sbin
home=$(python3 -I -c 'import os,pwd; print(pwd.getpwnam(os.environ.get("SUDO_USER") or pwd.getpwuid(os.getuid()).pw_name).pw_dir)')
state=$home/.local/state/eufy-e30
card() {
    python3 -I - "$dev" <<'PY'
import json, plistlib, re, subprocess, sys
node = sys.argv[1]
if not re.fullmatch(r'/dev/disk[0-9]+s1', node): sys.exit('Use the buffered first partition /dev/diskNs1.')
part = node[5:]; disk = part[:-2]
def query(*args):
    return plistlib.loads(subprocess.check_output(['diskutil', *args]))
physical = query('list', '-plist', 'physical')['AllDisksAndPartitions']
drive = next((d for d in physical if d['DeviceIdentifier'] == disk), {})
parts = drive.get('Partitions', [])
whole = query('info', '-plist', disk); info = query('info', '-plist', part)
linux = {'Linux', 'Linux Filesystem', '0FC63DAF-8483-4772-8E79-3D69D8477DE4'}
if (not parts or parts[0].get('DeviceIdentifier') != part or parts[0].get('Content') not in linux
        or whole.get('DeviceIdentifier') != disk or info.get('DeviceIdentifier') != part
        or info.get('ParentWholeDisk') != disk or info.get('MountPoint') or info.get('Mounted')
        or not (whole.get('Internal') is False or whole.get('RemovableMedia') is True or whole.get('Removable') is True)):
    sys.exit('Expected an unmounted Linux first partition on a removable or external physical disk.')
layout = [(p.get('Content'), p.get('Size')) for p in parts]
for other in physical:
    if other == drive or other.get('Size') != drive.get('Size'): continue
    if [(p.get('Content'), p.get('Size')) for p in other.get('Partitions', [])] != layout: continue
    other_info = query('info', '-plist', other['DeviceIdentifier'])
    if (other_info.get('MediaName') == whole.get('MediaName')
            and (other_info.get('Internal') is False or other_info.get('RemovableMedia') or other_info.get('Removable'))):
        sys.exit('Two matching disks are attached. Disconnect the other disk and try again.')
# A reader may present another card with the same size, layout and disk number.
media = plistlib.loads(subprocess.check_output(['ioreg', '-a', '-r', '-c', 'IOMedia']))
entries = {}
while media:
    entry = media.pop()
    if entry.get('BSD Name') in (disk, part): entries[entry['BSD Name']] = entry.get('IORegistryEntryID')
    media.extend(entry.get('IORegistryEntryChildren', []))
if not entries.get(disk) or not entries.get(part): sys.exit('Cannot identify the inserted card and partition.')
print(json.dumps([disk, whole.get('MediaName'), drive.get('Size'), parts,
                  whole.get('DeviceTreePath'), info.get('DiskUUID'), info.get('VolumeUUID'), entries], sort_keys=True, default=str))
PY
}
before=$(card)
python3 -I -c 'import json,sys; disk,name,size,parts,*ids=json.loads(sys.argv[1])
print(f"{disk}  {name}  {size:,} bytes")
for p in parts: print(p["DeviceIdentifier"], p.get("Content"), p.get("Size"), "bytes")' "$before"
printf 'To write this card, type %s: ' "$dev" >/dev/tty
IFS= read -r answer </dev/tty && [ "$answer" = "$dev" ] || exit 1

work=$(mktemp -d); trap 'rm -rf "$work"' EXIT
cd "$work"
cp "$repo/sdcard/tcpdump" tcpdump
cp "$repo/image/ssh/start-ssh.sh" start-ssh.sh
cp "$state/build/dropbearmulti" dropbearmulti
cp "$state/ssh/id_ed25519.pub" authorized_keys
cp "$state/ssh/ssh_host_ed25519_key" ssh_host_ed25519_key
want=c1c17ff2e07e59ba431a21bf07d679691f67aab1050a3c867fdc582c920d63bf
[ "$(shasum -a 256 dropbearmulti | cut -d' ' -f1)" = "$want" ] || { echo "unexpected dropbearmulti"; exit 1; }
cat > files <<'EOF'
tcpdump /tcpdump 0755
dropbearmulti /e30/dropbearmulti 0755
start-ssh.sh /e30/start-ssh.sh 0755
authorized_keys /e30/authorized_keys 0644
ssh_host_ed25519_key /e30/ssh_host_ed25519_key 0600
EOF
if [ "${2:-}" = --factory ]; then : > empty; echo 'empty /.enter_factory_test 0644' >> files; fi
echo 'mkdir /e30' > cmds
while read -r src dst mode; do
    printf 'rm %s\nwrite "%s" %s\nsif %s mode 010%s\n' "$dst" "$src" "$dst" "$dst" "$mode" >> cmds
done < files
same_card() { [ "$(card)" = "$before" ] || { echo "card changed"; exit 1; }; }
same_card
"$bin/e2fsck" -fy "$dev" || [ $? -le 2 ]
same_card
"$bin/debugfs" -w -f cmds "$dev"
sync
while read -r src dst mode; do
    "$bin/debugfs" -R "stat $dst" "$dev" | grep -Eq "Type: regular[[:space:]]+Mode: +$mode([[:space:]]|$)" || { echo "wrong type or mode: $dst"; exit 1; }
    "$bin/debugfs" -R "dump $dst readback-$src" "$dev"
    cmp "$src" "readback-$src" || exit 1
done < files
