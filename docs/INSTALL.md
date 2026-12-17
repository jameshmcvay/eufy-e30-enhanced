# Installing on an Indoor Cam E30

`./e30ctl install` walks through the install and checks each step before the
next. It ran from start to finish on 9 December 2026, from a fresh copy of
this tree, with nothing of an earlier install on the Mac and the camera
flashed back to stock. The same steps by hand worked that way for v1.0 on
29 November.

Step 3 writes an empty file in `/data`. Step 6 rewrites the app partition.

## What you need

- An Indoor Cam E30 (T8417) on firmware 1.2.2.2, already added to Apple Home.
  The build refuses any other version.
- A microSD card that the camera has formatted.
- An Apple Silicon Mac with [Homebrew](https://brew.sh) and a USB cable for
  the camera.
- Access to your router's client list, to find the camera's address.

```sh
brew install squashfs e2fsprogs libusb ffmpeg
python3 -m venv local/venv && local/venv/bin/pip install pyusb
```

Keys, the backup, builds and update journals live in
`~/.local/state/eufy-e30/`, outside the repository.

## The guided install

```sh
./e30ctl doctor     # what this Mac still needs; installs nothing
./e30ctl install
```

It runs steps 1 to 9 below in order and tells you when it needs you:

1. Power the camera off and put its card in the Mac. The install lists the
   removable disks whose first partition is a Linux one, and you type the
   card's name back. sudo asks for the Mac's password
   to write the card.
2. Put the card back in the camera and power the camera from the Mac's USB
   port. The installer checks the camera and firmware, verifies all nine
   partitions, and stops. Compare the backup before running it again.
3. Approve the hook, marker removal and reboot separately. When prompted, unplug the camera and power it from its charger. Type the camera's address
   from your router.
4. After the build, approve staging on the camera card. Read the dry run
   and check the displayed size and MD5 before approving the flash.
5. After the first settings and a restart, block the camera at your router
   (step 8), then choose whether to turn on 4K in Apple Home (step 9).

If it stops, for any reason, run `./e30ctl install` again: it carries on from
the step that stopped. `./e30ctl install --status` shows how far it has got.
A flash or restart that did not report back is read back from the camera,
never started again. It will not start while `~/.local/state/eufy-e30/backup`
holds a backup it did not take; move that folder somewhere safe first.

## The steps by hand

Read each step's output before going on.

## 1. Dropbear and keys

```sh
python3 tools/fetch.py            # pinned zig and Dropbear source, checked by SHA-256
python3 tools/build_dropbear.py   # key-only SSH server for the camera
python3 tools/make_keys.py        # your login key and the camera's host key
```

## 2. The SD card

Power the camera off and put its card in the Mac. If macOS offers to
initialise a disk it cannot read, choose **Ignore**. Find the card with
`diskutil list`: a disk of the card's size with three Linux partitions. Its
first partition is the one to use:

```sh
sudo tools/sd_update.sh /dev/diskNs1 --factory
```

This writes the boot hook (`tcpdump`), Dropbear and the keys to the card, and
the `.enter_factory_test` file that puts the camera into factory mode. Your
clips are not touched. On a first run, `e2fsck` reporting that it fixed free
block counts and `debugfs` reporting files not found are both normal. Wait
for the helper to verify the contents and permissions and exit successfully
before ejecting the card.

## 3. Factory mode and the backup

Put the card back and power the camera from the Mac's USB port. About 30
seconds later the camera appears as a USB network device, with a root shell
that `tools/e30_usb_shell.py` reaches:

```sh
local/venv/bin/python tools/e30_usb_shell.py 'cat /proc/mtd'
```

Copy all nine flash partitions. Each copy is checked against the camera's own
MD5:

```sh
(
set -eu
umask 077
B="$HOME/.local/state/eufy-e30/backup"
mkdir "$B"   # stops if a backup folder already exists
usb() { local/venv/bin/python tools/e30_usb_shell.py "$@"; }
usb 'cat /proc/mtd' > "$B/partitions"
usb --timeout 300 'md5sum /dev/mtdblock0 /dev/mtdblock1 /dev/mtdblock2 /dev/mtdblock3 /dev/mtdblock4 /dev/mtdblock5 /dev/mtdblock6 /dev/mtdblock7 /dev/mtdblock8' > "$B/partitions.md5"
awk '$2 == "/dev/mtdblock7"' "$B/partitions.md5" > "$B/factory.md5"
for p in 0-boot 1-kernel 2-root 3-appfs 4-recovery 5-data 6-nv_user 7-nv_factory 8-rec_data; do
    n=${p%%-*}
    hex=$(awk -v dev="mtd$n:" -v name="\"${p#*-}\"" '$1 == dev && $4 == name {print $2}' "$B/partitions")
    test -n "$hex"
    usb 'md5sum /dev/mtdblock7' > "$B/current.md5"
    cmp "$B/factory.md5" "$B/current.md5"
    hash=$(awk -v dev="/dev/mtdblock$n" '$2 == dev {print $1}' "$B/partitions.md5")
    test -n "$hash"
    usb --fetch "/dev/mtdblock$n" "$B/mtd$p.bin" --expect-size "$((0x$hex))" --expect-md5 "$hash"
done
test "$(md5 -q "$B/mtd7-nv_factory.bin")" = "$(awk '{print $1}' "$B/factory.md5")"
)
```

The backup holds your camera's identity and its HomeKit pairing. Keep it, and
never share it. Stop on any failure. Preserve a partial directory before
starting again. Compare the verified backup now. Immediately before enabling
the hook, check the USB camera's factory partition MD5 against
`backup/factory.md5`.

Turn on the SSH hook, then leave factory mode:

```sh
local/venv/bin/python tools/e30_usb_shell.py 'touch /data/enable_tcpdump && sync'
local/venv/bin/python tools/e30_usb_shell.py 'mount -t ext4 /dev/mmcblk0p1 /media/mmcblk0p1 && rm /media/mmcblk0p1/.enter_factory_test && sync && reboot'
```

Unplug the camera from the Mac and power it normally.

## 4. SSH on your network

At each normal boot the stock app runs `tcpdump` from the card when
`/data/enable_tcpdump` exists. The card's `tcpdump` starts key-only SSH on
port 2222. Find the camera's address in your router (reserve it there), then:

```sh
python3 tools/make_keys.py --known-host ADDRESS
./e30ctl enroll e30 --host ADDRESS
./e30ctl status e30
```

SSH can take a few minutes after power-on to answer. The status should show
the stock appfs and app 1.2.2.2.

## 5. Build the image

```sh
python3 tools/build_camera.py
python3 tools/build_hk3.py        # the 4K HomeKit programs; downloads Opus and mbedTLS, checked by SHA-256
python3 tools/build_appfs.py
```

`build_hk3.py` links one of its programs against two of the camera's own
libraries. It takes them from `backup/mtd2-root.bin` and
`backup/mtd3-appfs.bin` and stops if they are not 1.2.2.2's.

`build_appfs.py` takes the stock appfs from `backup/mtd3-appfs.bin` and stops
if it is not 1.2.2.2. It prints the image's hash, every file it adds and the
four lines it changes in `init/app_init.sh`.

## 6. Flash

Run the dry run first. It stages files on the card. Continue only if it
succeeds and you approve the image size and MD5 printed in step 5.
Replace `MD5_FROM_STEP_5` with that full digest.

```sh
./e30ctl update e30
./e30ctl update e30 --apply --expect-md5 MD5_FROM_STEP_5
```

The update keeps a journal. If it stops partway, run `./e30ctl status e30`
before anything else and never start the same flash twice: the next
`update` reads what the camera holds first.

## 7. First settings

```sh
./e30ctl updater e30 disable --apply
./e30ctl cloud e30 disable --apply
./e30ctl rtsp e30 rotate --apply      # makes the RTSP password
./e30ctl reboot e30 --apply
```

Ten minutes after the restart `./e30ctl status e30` should show
`Boot health: confirmed`, the clock in step with the Mac, and the RTSP,
recording and HomeKit lines. `./e30ctl rtsp e30 --reveal --url-only` prints the
stream address.

The recorders keep 1.5 GiB free on the card and delete only their own clips
to make room. If the status says the card has too little free, the card is
holding Eufy's own recordings from before the install: the `.zxvideo` files
under `Camera00`. This deletes them for good, and leaves the files at the top
of the card alone:

```sh
tools/ssh.sh 'find /media/mmcblk0p1/Camera00 -name "*.zxvideo" -exec rm {} \;'
./e30ctl reboot e30 --apply
```

## 8. Your router

The camera's own blocks stop Eufy's updater and cloud API. Its P2P and WebRTC
connections use fixed server addresses, so only your router can stop those.
Block the camera's internet traffic there and allow NTP (UDP port 123), or the
clock drifts.

With 4K in Apple Home (step 9), live view away from home reaches your phone
through Apple's relay. Allow the camera UDP ports 3478 to 3497 out to
17.0.0.0/8 as well, or that view does not connect.

## 9. 4K in Apple Home (optional)

The image carries a second HomeKit that stays off until you ask for it:
Apple's newer camera services, with a 4K live view, 4K Secure Video clips,
sound and Talk. RTSP and the SD recordings are the same in either mode.

It is built for the new HomeKit Secure Video of iOS 27 and tvOS 27 (Apple's
HomeKit Secure Video Open Source Compatibility Guide, June 2026). It needs
iOS 27 on the devices you view from and a home hub on tvOS 27, and has been
tested only with those. Removing the camera from Home deletes its Home clips.
Save any clips you want to keep before removing it.

```sh
./e30ctl homekit e30 4k --apply
./e30ctl reboot e30 --apply
./e30ctl homekit e30               # 4k now (hk3tx running)
```

Check the existing pairing first. If Home already shows the new services,
keep it. If you need to re-add the camera, save wanted clips first.
Removing the camera deletes its Home clips. Add it again with the HomeKit
code on its label, then restart it once more with `./e30ctl reboot e30 --apply`:
channel 0 goes to 4K only on a boot that starts paired. If Home shows an
error when you turn recording on, remove the camera and add it again.

- Talk plays through the camera's speaker for anyone in your home who holds
  Talk. `./e30ctl talk e30 off --apply` and a reboot keep the speaker silent.
- 4K needs a strong Wi-Fi link, and the camera stays on whichever access
  point it joined at boot. If your home has several, pin the camera to the
  nearest one on your router. On a weak link nearly every clip is cut
  short.
- `./e30ctl homekit e30 stock --apply` and a reboot bring the 1080p HomeKit
  back.

## 10. ONVIF motion events (optional)

For a recorder on your network that takes motion events over ONVIF. The
guided install does not ask about it. It needs the RTSP password of step 7:

```sh
./e30ctl onvif e30 on --apply
./e30ctl reboot e30 --apply
./e30ctl onvif e30                 # running now, and the saved setting
```

Give the recorder `http://CAMERA:8081/onvif/device_service` with the RTSP
username and password, and the RTSP address for the video. The service
answers only what motion events need, so a recorder that insists on other
ONVIF calls will not accept it.

## The SSH hook afterwards

The image starts SSH itself, and the card's hook does nothing while the image
is installed. `/data/enable_tcpdump` stays useful as the way back in if stock
firmware ever returns. The cost is that anyone with physical access and a card
prepared for it gets root. To remove it:

```sh
tools/ssh.sh 'rm /data/enable_tcpdump'
```

`./e30ctl update e30 --stock` refuses to run without that file and the card's
SSH files, because stock firmware would then have no way back in.

## Ways back

- `tools/ssh.sh 'touch /data/e30-off'` and a reboot: the camera starts as
  shipped, apart from SSH. Delete the file to undo it.
- `./e30ctl homekit e30 stock --apply` and a reboot: the 1080p HomeKit again,
  with everything else as installed.
- `./e30ctl update e30 --stock --apply`: the stock appfs from your backup.
- Factory mode (step 3) gives a root shell over USB whatever the app
  partition holds, as long as the boot and kernel partitions are intact.
