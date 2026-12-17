# eufy-e30-enhanced

**4K in Apple Home on the Eufy Indoor Cam E30: live view and HomeKit Secure
Video clips in 3840x2160 H.265, with sound and Talk, all from the camera with
no bridge box. 4K RTSP and plain MP4 recording run beside it, and Eufy's cloud
and updater are locked out.**

Out of the box the E30 (T8417) makes you choose. Pair it with HomeKit and both
of its video streams drop to 1080p H.264, so the 4K camera you bought no longer
records 4K, and the Eufy app hides its RTSP switch. Its SD card recordings are
in Eufy's own partly encrypted format. This project replaces the camera's app
partition so you get all of it together, on your own network, and Apple Home
gets the 4K picture too:

| | Stock E30 | eufy-e30-enhanced |
| --- | --- | --- |
| 4K in Apple Home | No | Configurable: live view and Secure Video clips in 3840x2160 H.265, with sound and Talk, for iOS 27 and a home hub on tvOS 27. Defaults to the existing 1080p HomeKit |
| 4K stream | 3840x2160 H.265 at 15 fps, until HomeKit is paired; then none | 3840x2160 H.265 at 20 fps, with HomeKit paired |
| HomeKit live view in the default 1080p mode | Drops to 1280x720 while you watch | Stays at 1920x1080 |
| HomeKit Secure Video | Yes | Yes, and in 4K in that mode |
| RTSP | H.264 only, hidden once HomeKit is paired | 4K H.265 with AAC-LC audio, password protected, alongside HomeKit |
| SD card recording | Eufy's partly encrypted format | Plain MP4 that any player opens: 30-second continuous clips and a clip around every motion event |
| Firmware updates | Installed by Eufy | Refused on the camera |
| Eufy cloud | Always connected | API and updater blocked on the camera. Block it at your router as well ([step 8](docs/INSTALL.md#8-your-router)) and it keeps running on your LAN |

It is controlled from your Mac with `./e30ctl`: status, the RTSP address,
recording settings, downloading clips, measuring the stream and updates, each
change previewed before you apply it. A recorder on your network can also
take the camera's motion events over ONVIF.

## 4K in Apple Home

Eufy's own HomeKit on the E30 stops at 1080p. This image adds the HomeKit
Secure Video that Apple brought in with iOS 27 and tvOS 27, and through it
the camera sends Apple Home its full 4K picture. Apple gives it no name of
its own. It is set out in Apple's HomeKit Secure Video Open Source
Compatibility Guide of June 2026, and some projects call it HKSV 3. The
guided install offers it at the end. To switch it on later, run
`./e30ctl homekit e30 4k --apply`, then `./e30ctl reboot e30 --apply`.
In this mode the camera does:

- **Live view in 3840x2160 H.265** at 20 fps, straight from the camera on your
  network and through your home hub when you are away.
- **Secure Video clips in 4K**, starting a few seconds before the motion.
- **Sound and Talk** on both routes. Talk plays through the camera's speaker,
  as it does with Eufy's own HomeKit. To silence it, run
  `./e30ctl talk e30 off --apply`, then `./e30ctl reboot e30 --apply`.
- **Pairing with the code on the camera's label**, without the Eufy app.
- **Home's switches.** Turning the camera off in Home stops its live view,
  clips, snapshots and motion events there, and the Status Light switch
  turns the camera's light off and on.

`./e30ctl motion e30 off --apply` and `on` change Eufy's own motion switch
in this mode, without the Eufy app or a restart. The camera acts on it
within about ten seconds.

RTSP and the SD card recordings carry on unchanged. To restore 1080p HomeKit,
run `./e30ctl homekit e30 stock --apply`, then `./e30ctl reboot e30 --apply`. The first switch
needs the camera removed from Home and added again. Step 9 of the install
guide has the details.

It is built for that version of HomeKit and has been tested only there: on
one camera, with an iPhone on iOS 27 and a home hub on tvOS 27. A saved clip opened at 3840x2160 in Photos. That is one
clip, not proof that Apple stores every clip at that size.

## How it's built and tested

- **Nothing from Eufy in here.** The build reads the stock app from your own
  camera's flash backup and refuses anything but firmware 1.2.2.2.
- **Reproducible.** This repository rebuilds the flashed image byte for byte.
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
- Once the cloud names are blocked, the Eufy app reaches the camera only
  from the same network. Add it to Apple Home before you start.
- 4K needs the camera paired with Apple Home, for RTSP too. Unpaired, the
  camera's app runs its main stream below 4K (1080p or 2304x1296 on the
  cameras seen so far).
- Recovery mode has never been booted. Factory mode over USB is the tested way
  back.
- It needs an Apple Silicon Mac: the build uses a pinned zig toolchain for
  that platform.

## Install

```sh
./e30ctl doctor
./e30ctl install
```

The guided install goes from a stock camera to the installed image: card
setup, factory mode, the backup, the build, the flash and the first settings,
with 4K in Apple Home asked at the end. It checks each step, asks before it
writes the card or flashes, and carries on where it stopped if it is run
again. [docs/INSTALL.md](docs/INSTALL.md) has the same steps by hand.

## Daily use

```sh
./e30ctl status e30
./e30ctl setup e30
./e30ctl rtsp e30 --reveal --url-only
./e30ctl footage e30 list --since 14:00
./e30ctl check e30
```

Every change is previewed until you add `--apply`. The full list is in
[docs/E30CTL-REFERENCE.md](docs/E30CTL-REFERENCE.md), and how the image works
is in [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md).

## ONVIF motion events

A recorder on your network can take the camera's motion events over ONVIF
while it records the RTSP stream. It is off by default:

```sh
./e30ctl onvif e30 on --apply
./e30ctl reboot e30 --apply
```

The service is at `http://CAMERA:8081/onvif/device_service` and asks for the
RTSP username and password. It answers only what motion events need
(capabilities, event properties and PullPoint subscriptions). Motion is
reported under two standard topics, `tns1:VideoSource/MotionAlarm` and
`tns1:RuleEngine/CellMotionDetector/Motion`, and a recorder can subscribe to
either or both. It has been tried with this project's own client and with
one network recorder, which records on its events. A recorder
that insists on device information, media or time calls will not accept
it.

## Known limits

- HomeKit's own channel stays at 1920x1080 H.264. 4K in Apple Home is a
  separate mode (above).
- 4K in Apple Home is new, and needs iOS 27 and a home hub on tvOS 27. It has
  run on one camera for days, not months: its longest boot so far ran
  36 hours, to the camera's own nightly restart, with no other reset and
  none of its 97 clips cut short.
- Memory is tight in 4K mode: 22 to 26 MB free between clips, and 13 MB at
  the lowest during one, over about 80 clips in two days of testing.
- In 4K mode the camera restarted itself once in about 150 hours of
  testing. The kernel's out-of-memory killer stopped Eufy's app while
  memory was free, a fault in the camera's kernel that this image works
  around but has not closed. The camera came back in 4K mode by itself,
  with a gap of about two minutes in the SD card's recording.
- With Home recording clips back to back while you watch live view, the
  camera's encoder drops one frame in 40 to 50, each a single 100 ms gap.
  With Home not recording it dropped one frame in an hour of testing.
- Live view through the home hub is paced at 8 Mbit/s, so a key frame takes
  at least a third of a second on that route. On the home network it takes
  about a sixth.
- Turning the camera off in Home stops live view, clips and snapshots in
  Home only, by design. The SD card keeps recording and RTSP keeps
  streaming.
- 4K in Apple Home needs a strong Wi-Fi link. On a weak one (about -65 dBm)
  nearly every clip stops after about 30 seconds. The camera joins whichever
  access point it meets first and stays there, so in a home with several,
  pin it to the nearest one on your router.
- In 4K mode, motion in the first 90 seconds after power-on gets no clip, and
  the first clip after a restart can be cut short.
- Eufy's person and cry detection is replaced by a stand-in to save memory.
  Apple Home still detects people from the motion events.
- A power cut loses the clip being written.
- The SD recorders keep 1.5 GiB free on the card and delete only their own
  clips to make room. Eufy's own recordings from before the install stay
  until you delete them, and on a small card they can leave too little room
  to record. `./e30ctl status e30` says so; step 7 of the install guide has
  the fix.
- 4K mode has not been tested without an SD card in the camera.
- If Home's live view is open while the camera boots, AAC-LC audio on RTSP and
  in the clips starts when the view closes. Clips recorded until then have
  video only.
- P2P and WebRTC to Eufy are stopped only by blocking the camera at your
  router. With that block on, the camera's free memory settles lower (about
  34 MiB against 45 MiB), which it has run with for days. In 4K mode the
  block has to let the camera reach Apple's relay, or live view away from
  home does not connect (step 8 of the install guide).

## Licence

GPL-3.0, in [LICENSE](LICENSE), with an additional permission for combining it
with Eufy's firmware ([LICENSE-EXCEPTION.md](LICENSE-EXCEPTION.md)). Third-party parts and what the build downloads
are listed in [docs/THIRD-PARTY.md](docs/THIRD-PARTY.md). Security reports go
through [SECURITY.md](SECURITY.md).

Not affiliated with or endorsed by Eufy or Anker. Eufy, Indoor Cam and HomeKit
are trademarks of their owners.
