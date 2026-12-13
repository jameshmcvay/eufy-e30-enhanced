# eufy-e30-enhanced v1.3

Smoother 4K live view in Apple Home, and a fix for the SD recorder that
could stop writing on a full card.

## What changed

- **Live view no longer stalls behind each key frame.** Every four seconds
  the camera sends a key frame of about 330 KiB. The program that sends live
  view to Home was starved of processor time while it did, so a key frame
  took 250 to 900 ms to go out (a third of a second on average) and held up
  the frames behind it. It now runs at a higher priority, and its
  encryption is two to three times faster (measured on a Mac). On the test
  camera a key frame now goes out in 84 to 208 ms, and no frame left more
  than 218 ms late in a 13-minute view at home, where they had reached half
  a second.
- **Frames keep their spacing.** Each frame is stamped with the time it was
  captured, as RTSP does, so a key frame that is slow to send no longer
  shows as a gap after it.
- **The continuous recorder no longer falls behind on a full card.** It
  deletes old clips in a separate process, so the part that reads the
  camera's stream is never held up. Every reader of that stream (the SD
  recorders, RTSP and Home) now notices when it has fallen a whole lap
  behind and starts again from the newest frame, where before it could carry
  on copying frames that had already been overwritten. The recorder also
  closes its clip and starts again if nothing has been written for 10
  seconds.
- **The live view log reports what the phone says.** Loss, jitter, the
  bitrate Home asks for and its key frame requests are logged every five
  seconds during a view, with how long each key frame took to send.

## How it was tested

- the encryption checked against the RFC 3711 test vectors, and byte for
  byte against the previous code for every packet length from 1 to 1500
- a Mac test that sends a 4K-shaped stream through the live view sender and
  checks every frame is stamped 50 ms after the one before, including the
  frame after each key frame
- reader tests for an entry that changes while it is copied and for a reader
  a whole lap behind, and ten recorder tests with a full card
- on one camera, each change run from memory before it was flashed: live
  view on the home network for 13 minutes with Home recording 12 clips in
  that time, with nothing lost, no key frame asked for and no reader
  restart; live view through the home hub over mobile data; and the
  recorders and RTSP running the new code for 14 minutes, writing
  continuous and event clips with no reader restart
- flashed on that camera on 13 December 2026, read back from flash, and
  the boot confirmed by the health check; then 30 minutes on that boot with
  health confirmed, a Home clip recorded whole, RTSP up and no reader
  restart
- this tree alone rebuilds the flashed image byte for byte

The flashed image has hours behind it, not days.

## Known limits

- **The camera drops frames when it is very busy.** With Home recording
  clips back to back while you watch live view, the camera's encoder drops
  one frame in 40 to 50, each a single 100 ms gap, at either priority the
  sender was tried at. With Home not recording, the camera dropped one frame
  in an hour of testing. Live view, RTSP and the SD card all see the same
  gaps.
- **Live view through the home hub is paced at 8 Mbit/s,** so a key frame
  takes at least a third of a second on that route.

## A correction

Earlier versions said the Eufy app cannot reach the camera once the cloud
names are blocked. It does, on the same network: a setting changed from the
app on the home network took effect. The cloud block holds, so the app
cannot reach the camera from outside the home.

## Upgrading from v1.2 or v1.2.1

Build as in step 5 of the install guide, then:

```sh
./e30ctl update e30            # dry run
./e30ctl update e30 --apply
```

Your settings, RTSP password and HomeKit pairing are kept, and the camera
comes back in the HomeKit mode it was in.
