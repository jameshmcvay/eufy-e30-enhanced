# Installing on an Indoor Cam E30

On 29 November 2026 these steps were followed exactly as written, from a
fresh clone of this repository, an empty Mac and a camera flashed back to
stock, and gave a working install. The whole run takes about an hour, most of
it waiting. Read each step's output before going on.

Nothing is written to flash until step 6. Up to then the only change on the
camera is one empty file in `/data`.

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
block counts and `debugfs` reporting files not found are both normal. The
listing at the end should show `tcpdump`, `.enter_factory_test` and the four
files in `e30/`. Eject the card before taking it out.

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
B=~/.local/state/eufy-e30/backup; mkdir -p $B; chmod 700 $B
for p in 0-boot 1-kernel 2-root 3-appfs 4-recovery 5-data 6-nv_user 7-nv_factory 8-rec_data; do
    local/venv/bin/python tools/e30_usb_shell.py --fetch /dev/mtdblock${p%%-*} $B/mtd$p.bin || break
done
```

The backup holds your camera's identity and its HomeKit pairing. Keep it, and
never share it.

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
python3 tools/build_appfs.py
```

`build_appfs.py` takes the stock appfs from `backup/mtd3-appfs.bin` and stops
if it is not 1.2.2.2. It prints the image's hash, every file it adds and the
four lines it changes in `init/app_init.sh`.

## 6. Flash

```sh
./e30ctl update e30            # dry run: copies and checks everything, writes nothing
./e30ctl update e30 --apply    # flashes, restarts the camera and checks the new boot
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

## 8. Your router

The camera's own blocks stop Eufy's updater and cloud API. Its P2P and WebRTC
connections use fixed server addresses, so only your router can stop those.
Block the camera's internet traffic there and allow NTP (UDP port 123), or the
clock drifts.

## The SSH hook afterwards

The image starts SSH itself, and the card's hook does nothing while the image
is installed. `/data/enable_tcpdump` stays useful as the way back in if stock
firmware ever returns. The cost is that anyone with physical access and a card
prepared for it gets root. To remove it:

```sh
tools/ssh.sh 'rm /data/enable_tcpdump'
```

## Ways back

- `tools/ssh.sh 'touch /data/e30-off'` and a reboot: the camera starts as
  shipped, apart from SSH. Delete the file to undo it.
- `./e30ctl update e30 --stock --apply`: the stock appfs from your backup.
- Factory mode (step 3) gives a root shell over USB whatever the app
  partition holds, as long as the boot and kernel partitions are intact.
