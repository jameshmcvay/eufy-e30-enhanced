# eufy-e30-enhanced v1.2

4K in Apple Home, as an optional mode, for the Eufy Indoor Cam E30 (T8417) on
firmware 1.2.2.2. Everything in v1.0 stays as it was. Neither v1.0 nor v1.1
was made public, so this is the first public release and holds all of both.

It is built for the new HomeKit Secure Video that Apple brought in with
iOS 27 and tvOS 27 and set out in its HomeKit Secure Video Open Source
Compatibility Guide of June 2026. Some projects call it HKSV 3.

## What it adds

- Run `./e30ctl homekit e30 4k --apply`, then `./e30ctl reboot e30 --apply`,
  to switch from 1080p HomeKit to Apple's newer camera services with live view in 3840x2160 H.265
  at 20 fps, straight from the camera on your network and through your home
  hub when you are away.
- HomeKit Secure Video clips in 4K, starting a few seconds before the motion.
- The camera's sound on both routes, and Talk through its speaker.
  To silence the speaker, run `./e30ctl talk e30 off --apply`, then
  `./e30ctl reboot e30 --apply`.
- Pairing with the code on the camera's label, without the Eufy app.
- Home's switches for the camera stop live view, clips and snapshots, and are
  kept across a restart. Nothing recorded while the camera was off reaches
  Home after it is switched back on, and its motion sensor in Home goes
  quiet with it. They apply to Home only, by design: the SD card keeps
  recording and RTSP keeps streaming while the camera is off in Home.
- Home's Status Light switch turns the camera's light off and on.
- `./e30ctl motion e30 off --apply` and `on` change Eufy's own motion
  switch, the one in the Eufy app, without a restart. The camera acts on
  it within about ten seconds. It works while 4K mode is running.
- To restore 1080p HomeKit, run `./e30ctl homekit e30 stock --apply`, then
  `./e30ctl reboot e30 --apply`. RTSP and the SD card recordings are the same in either mode.
- ONVIF motion events for a recorder on your network, in either HomeKit
  mode and off by default. `./e30ctl onvif e30 on --apply` and a restart
  start a small service on port 8081 that asks for the RTSP username and
  password. It answers only what motion events need and has been tried
  only with this project's own client, so a recorder that insists on other
  ONVIF calls will not accept it.
- `./e30ctl update` works while 4K mode is running.
- `./e30ctl setup e30` shows every setting with its saved value and what is
  running now, asks what to change, and saves the changes together.
- A guided install: `./e30ctl doctor` lists what the Mac still needs, and
  `./e30ctl install` takes a stock camera through the install guide's steps
  to a confirmed boot. It checks each step, asks before each write to the card
  or the camera, and carries on where it stopped when run again.

## How it was tested

On one camera, with an iPhone on iOS 27 and a home hub on tvOS 27:

- live view on the home network and through the hub, the camera's sound on
  both, and Talk on both heard from the camera's speaker
- about 70 Secure Video clips in an hour and a half on a strong Wi-Fi link
- a key frame 41 to 72 ms after a viewer asks for one, and 69 ms after six
  hours without a request
- five boots in 4K mode from flash, each confirmed by the health check
- the guided install on a camera flashed back to stock, from a fresh copy
  of the tree, through to a confirmed boot in 4K mode
- the camera switched off in Home, restarted, and still off afterwards
- from 4K to 1080p HomeKit and back, each restart confirmed by the health
  check
- 36 hours on one boot in 4K mode, ended by the camera's own nightly restart
  at 03:30: no other reset, and 97 Secure Video clips with none cut short.
  The camera was off in Home for 22 of those hours. That was an earlier
  build
- 17 hours on one boot of the build before this one, ended by a planned
  restart: no reset, and 30 Secure Video clips, 29 of them checked and none
  cut short
- 30 hours on one boot with this release's HomeKit library, loaded over the
  build before it. The library clears a clip's fragments the moment the
  clip ends: no reset, and 45 Secure Video clips with none cut short, one
  of them five minutes long. Free memory was 13 MB at its lowest, where the
  build before went down to 9.5 MB. An evening before that gave 33 more
  clips, each ended cleanly
- Home's Status Light switch, and the camera switched off and on in Home:
  while it was off the hub turned its motion sensor off, no clip reached
  Home and the SD card recorded on
- `e30ctl motion` off and on, confirmed from the app's own log and its
  saved settings
- the release image itself, flashed on 12 December, the day of the release:
  read back from flash, two boots confirmed by the health check, and live
  view, clips, Home's switches and the SD card's recording checked on it.
  It has hours behind it, not days
- ONVIF, started at boot by the release image, with this project's own
  client: calls without the password or with a wrong one refused, a
  subscription made, and motion reported each time it started and stopped
- this tree alone rebuilds the flashed image byte for byte

## Upgrading from v1.0

Build as in step 5 of the install guide, which now includes
`tools/build_hk3.py`, then:

```sh
./e30ctl update e30            # dry run
./e30ctl update e30 --apply
```

Your settings, RTSP password and HomeKit pairing are kept. The camera comes
back with the 1080p HomeKit as before; 4K is step 9 of the guide.

## Before you switch on 4K

- It needs iOS 27 and a home hub on tvOS 27, where Apple added 4K cameras to
  Home. Nothing older has been tried.
- It needs a strong Wi-Fi link. On a weak one (about -65 dBm) nearly every
  clip stops after about 30 seconds. The camera joins whichever access
  point it meets first and stays there, so in a home with several, pin it
  to the nearest one on your router.
- The first switch needs the camera removed from Apple Home and added again,
  because its set of services changes. Removing it deletes its clips in Home,
  so save any you want first.
- With Talk on, anyone in your home who holds Talk in the Home app is heard
  from the camera, as with Eufy's own HomeKit.
- Motion in the first 90 seconds after power-on gets no 4K clip, and the
  first clip after a restart can be cut short.
- The camera restarted itself once in about 150 hours of 4K testing,
  when its kernel's out-of-memory killer stopped Eufy's app while memory
  was free. It came back in 4K mode by itself, with a gap of about two
  minutes in the SD card's recording.

Needs an Apple Silicon Mac. See [INSTALL.md](INSTALL.md).
