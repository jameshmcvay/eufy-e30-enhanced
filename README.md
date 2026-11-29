# eufy-e30-enhanced

**HomeKit, 4K RTSP and plain MP4 recording on the Eufy Indoor Cam E30, all at
the same time, with Eufy's cloud and updater locked out.**

Out of the box the E30 (T8417) makes you choose. Pair it with HomeKit and both
of its video streams drop to 1080p H.264, so the 4K camera you bought no longer
records 4K, and the Eufy app hides its RTSP switch. Its SD card recordings are
in Eufy's own partly encrypted format. This project replaces the camera's app
partition so you get all of it together, on your own network:

| | Stock E30 | eufy-e30-enhanced |
| --- | --- | --- |
| 4K | 3840x2160 H.265 at 15 fps, until HomeKit is paired; then none | 3840x2160 H.265 at 20 fps, with HomeKit paired |
| HomeKit live view | Drops to 1280x720 while you watch | Stays at 1920x1080 |
| HomeKit Secure Video | Yes | Yes |
| RTSP | H.264 only, hidden once HomeKit is paired | 4K H.265 with AAC-LC audio, password protected, alongside HomeKit |
| SD card recording | Eufy's partly encrypted format | Plain MP4 that any player opens: 30-second continuous clips and a clip around every motion event |
| Firmware updates | Installed by Eufy | Refused on the camera |
| Eufy cloud | Always connected | API blocked; runs on your LAN with the internet blocked (NTP aside) |

It is controlled from your Mac with `./e30ctl`: status, the RTSP address,
recording settings, downloading clips, measuring the stream and updates, each
change previewed before you apply it.

## Built so you can trust it

- **Nothing from Eufy in here.** The build reads the stock app from your own
  camera's flash backup and refuses anything but firmware 1.2.2.2.
- **Reproducible.** This repository rebuilds the tested image byte for byte.
- **Every boot is judged.** A health check confirms the boot ten minutes after
  power-on. After three unconfirmed boots in a row, the extras stay off and the
  camera runs as shipped, with SSH, until you clear it.
- **Careful flashing.** Updates run from a journal, are read back from flash,
  and are never repeated blindly after an interruption.
- **Tested hard.** 35 hours on one boot with no reset and no gap in 4,187
  continuous clips, every motion event of a busy morning captured, day and
  night switching, and a pulled power plug that the camera recovered from by
  itself.
- **Installed from scratch.** The install guide was followed exactly, from a
  fresh clone, an empty Mac and a camera flashed back to stock. It produced
  the tested image byte for byte, apart from that install's own SSH keys.

## Read this first

- This is unofficial. It changes your camera's flash and can leave it
  unusable. Make the full backup in the install guide before anything else.
- Once the cloud names are blocked, the Eufy app can no longer reach the
  camera. Add it to Apple Home before you start.
- Recovery mode has never been booted. Factory mode over USB is the tested way
  back.
- It needs an Apple Silicon Mac: the build uses a pinned zig toolchain for
  that platform.

## Install

[docs/INSTALL.md](docs/INSTALL.md) goes from a stock camera to the installed
image: card setup, factory mode, the backup, the build, the flash and the
first settings.

## Daily use

```sh
./e30ctl status e30
./e30ctl rtsp e30 --reveal --url-only
./e30ctl footage e30 list --since 14:00
./e30ctl check e30
```

Every change is previewed until you add `--apply`. The full list is in
[docs/E30CTL-REFERENCE.md](docs/E30CTL-REFERENCE.md), and how the image works
is in [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md).

## Known limits

- HomeKit's own channel stays at 1920x1080 H.264.
- Eufy's person and cry detection is replaced by a stand-in to save memory.
  Apple Home still detects people from the motion events.
- A power cut loses the clip being written.
- If Home's live view is open while the camera boots, AAC-LC audio on RTSP and
  in the clips starts when the view closes. Clips recorded until then have
  video only.
- P2P and WebRTC to Eufy are stopped only by blocking the camera at your
  router. With that block on, the camera's free memory settles lower (about
  34 MiB against 45 MiB), which it has run with for days.

## Licence

GPL-3.0, in [LICENSE](LICENSE), with an additional permission for combining it
with Eufy's firmware ([LICENSE-EXCEPTION.md](LICENSE-EXCEPTION.md)). Third-party parts and what the build downloads
are listed in [docs/THIRD-PARTY.md](docs/THIRD-PARTY.md). Security reports go
through [SECURITY.md](SECURITY.md).

Not affiliated with or endorsed by Eufy or Anker. Eufy, Indoor Cam and HomeKit
are trademarks of their owners.
