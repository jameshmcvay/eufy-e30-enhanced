# eufy-e30-enhanced v1.0

The first release, for the Eufy Indoor Cam E30 (T8417) on firmware 1.2.2.2.

## What it does

- 4K kept with HomeKit paired: stock firmware drops both streams to 1080p
  H.264 once it is paired.
- HomeKit live view held at 1920x1080, where stock drops to 1280x720 while
  you watch. Secure Video works as before.
- RTSP in 3840x2160 H.265 at 20 fps with AAC-LC audio, behind a username and
  a random password (`rtsp://USER:PASSWORD@CAMERA:8554/live`).
- Plain MP4 on the SD card: 30-second continuous clips and a clip around each
  motion event, oldest deleted first to keep 1.5 GiB free.
- Eufy's firmware updater and cloud API names blocked on the camera.
- Everything starts from flash at boot, with a health check at ten minutes and
  a fallback to the stock start after three unconfirmed boots.
- `./e30ctl` on the Mac for status, settings, footage, stream checks and
  updates, with a preview before every change.

## How it was tested

On one camera, over several days on this image:

- no unplanned reset in 35 hours on one boot, with no gap in 4,187
  continuous clips
- every motion event of a busy morning inside an event clip
- RTSP measured at 20.0 fps, largest frame gap 51 ms, no decode errors
- Eufy's nightly update check ran against the block and changed nothing
- day and night switching both ways, with colour by day
- a power cut: the card recovered, the clock was right and the boot was
  confirmed; only the clip being written was lost
- this tree alone rebuilds the tested image byte for byte
- the install guide followed exactly, from a fresh clone, an empty Mac and a
  camera flashed back to stock. That run caught one first-install bug (every
  feature saved as off), fixed in this release
- a reboot with Home's live view open. Eufy's app crashes if its audio codec
  is switched during a live view, which reset the camera twice in testing; the
  audio step now waits for the view to close, and that boot was confirmed

The long runs above are from the image before that last fix, which changed
five boot scripts.

## Before you install

The install guide was followed exactly on 29 November 2026, from a fresh
clone, an empty Mac and a camera flashed back to stock. Read each step's
output as you go, and make the full flash backup the guide describes before
anything else. Recovery mode
has never been booted; factory mode over USB is the tested way back. Blocking
the camera at your router stops the P2P and WebRTC traffic the camera's own
blocks cannot, and lowers its free memory to about 34 MiB, which it has run
with for days.

Needs an Apple Silicon Mac. See [INSTALL.md](INSTALL.md).
