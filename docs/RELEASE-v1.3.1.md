# eufy-e30-enhanced v1.3.1

Two fixes to the boot's health check, from the first reports on other
cameras, and clearer docs. Live view, recording and RTSP are as they were in
v1.3.

## What changed

- **A card short of space no longer fails the boot.** The SD recorders keep
  1.5 GiB free and delete only their own clips to make room, so a card still
  holding Eufy's own recordings from before the install could leave them
  nothing to do. The health check then reported "the recorder has not opened
  a clip" on every boot, and after three the camera went back to running as
  shipped. Now the boot is confirmed and `./e30ctl status e30` says the card
  has too little free space. Step 7 of the install guide shows how to delete
  Eufy's old recordings.
- **A boot that starts unpaired counts as healthy at any size.** Out of Apple
  Home, the camera's app runs its main stream as H.265 below 4K, and the
  switch to 4K waits for a paired boot. The check knew only the 1080p
  version of that; a camera whose app ran it at 2304x1296 failed the boot
  instead, for example after being removed from Home and restarted before it
  was added back.
- **Docs.** The router step now names the one rule 4K live view away from
  home needs: UDP 3478 to 3497 out to Apple's relay at 17.0.0.0/8. The
  README says what the camera blocks itself and what needs the router, that
  4K needs the camera paired with Apple Home (for RTSP too), and that 4K mode
  has not been tested without an SD card. Step 9 adds a restart after
  re-adding the camera to Home.

## How it was tested

- the boot scripts' offline checks, five of them new: a full card, a
  recorder that opens nothing for another reason (still a failure), and the
  4K step run against the app's settings for 1080p and 2304x1296 unpaired
  and for an unknown paired state
- flashed on one camera on 17 December 2026, read back from flash, and the
  boot confirmed by the health check, with channel 0 back at 3840x2160 at
  20 fps
- a 30-minute soak on that boot: health confirmed throughout, a
  continuous clip every 30 seconds and the event clips written, no reader
  falling behind, RTSP up with a recorder connected
- this tree alone rebuilds the image byte for byte

That camera's card has room and it boots paired, so the two fixed cases
were checked offline only.

## Upgrading from v1.3

Build as in step 5 of the install guide, then:

```sh
./e30ctl update e30            # dry run
./e30ctl update e30 --apply
```

Your settings, RTSP password and HomeKit pairing are kept, and the camera
comes back in the HomeKit mode it was in.
