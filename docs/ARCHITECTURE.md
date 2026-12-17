# Architecture

The E30 runs Eufy's own app (`baize_eufy` 1.2.2.2) unchanged from flash. Our
appfs image adds files under `/system/e30/` and `/system/ssh/` and makes five
edits to `init/app_init.sh`; everything else happens in RAM after the app has
started. A reboot with `/data/e30-off` present starts the camera as shipped,
apart from SSH.

## Where things live

| Place | What is there |
| --- | --- |
| appfs (mtd3, 18,415,616 bytes) | Our image, squashfs xz: the vendor tree, `/system/e30/` with `manifest.md5`, and `/system/ssh/` (key-only Dropbear on port 2222). 28,672 bytes spare. |
| `/data/e30/` (jffs2) | `settings` (`key=value`), `rtsp-credentials` (mode 600) and the boot markers. Written by `e30ctl`, read at boot. In 4K HomeKit mode also `hk3-switches` and `hk3-motion-enabled`, which `hk3.so` writes when Home changes HomeKit Camera Active, Streaming Enabled or Motion Enabled. |
| `/data/enable_tcpdump` | An empty file the stock app reads at boot (see "Ways back"). |
| SD card | Clips in `Camera00/continue/` and `Camera00/event/`, the flight log in `e30/flight/`, the app's own log in `log/`. |
| `/tmp/e30/status` | The health verdict for this boot. Logs of our programs are in `/tmp/e30-*.log`. |
| The Mac, `~/.local/state/eufy-e30/` | SSH keys, the full flash backup taken before the first change, builds, update journals and the RTSP credentials. Never in this repository. |

## The five edits to `app_init.sh`

`tools/build_appfs.py` makes each edit only if the vendor text occurs exactly
once, and refuses an unexpected file.

1. Before anything else: `e30_kpatch` changes one byte of the running kernel
   (0x800ae049) so that the 64 MB high-atomic page reserve is released when an
   allocation fails. Without it the kernel's out-of-memory killer took
   `baize_eufy` with 40 to 70 MB free and guard reset the camera every few
   hours. SSH starts next.
2. `ai_eufy` (Eufy's person and cry detection) is replaced by a stand-in that
   sleeps under the same name, so guard is satisfied. Available memory rose
   by about 12 MiB with it.
   HomeKit's own detection is done by the home hub and needs only the app's
   motion event.
3. `cloud.sh` runs before `baize_eufy` (see "Eufy's updater and cloud").
4. Before guard, `hk3/prepare.sh` runs. With `homekit=4k` (and the files
   matching the manifest, the expected `homekit`, and no `boot-failed`) it
   copies `hk3.so`, `hk3tx` and `hk3fdk` to `/run/e30-hk3`, starts `hk3tx` and
   prints the library, and guard starts with it in `LD_PRELOAD`, so a `homekit`
   that guard restarts keeps it; otherwise it prints nothing and guard starts
   as shipped. `hk3tx` is told which of the app's shared buffers to read, the
   one `record_eufy` has attached for video and the later of `homekit`'s two
   for sound, because the app hands their keys out in the order they are
   asked for and that order differs from boot to boot.
   `start.sh` starts in the background right after guard.
5. `homekit` starts with the same `LD_PRELOAD` in 4K mode, and exactly as the
   vendor's line otherwise. `hk3.so` acts only inside `/system/bin/homekit`.
   Two things in 4K mode reach outside it, both in RAM and gone with a
   reboot:
   - `hk3.so` changes one instruction in the running `baize_eufy` through
     `/proc/PID/mem`, after checking the function around it, so the app's
     1080p snapshots are made on the 1080p encoder group and stop holding the
     4K stream at each motion start. `/tmp/hk3-snap-stock` puts it back.
   - `hk3tx` keeps the code that `baize_eufy` and `homekit` come back to
     locked in memory, up to 8 MB. Without it the camera drops code within
     minutes, and the first key frame, snapshot or motion start after a quiet
     spell waits on flash.

   Two more go through the vendor's own code, which saves them as it would
   for the Eufy app:
   - Home's Status Light switch. `hk3.so` reads and writes it with the
     platform calls that the vendor's HomeKit uses for the same switch.
   - `e30ctl motion`. The Mac leaves a request in a folder under `/tmp/hk3`
     that only this `homekit` owns. `hk3.so` removes the request, publishes
     the app's own motion on-off message once, and writes what it did
     beside it. The Mac then reads the app's value to confirm it, and
     nothing is sent a second time.

   Home's Motion Enabled, which the hub turns off with the camera, is
   `hk3.so`'s own. While it is off the motion messages still reach the SD
   event recorder and ONVIF, and none is passed on to Home.

## A boot

| Time after power-on | Step |
| --- | --- |
| about 8 s | `start.sh` checks every file in `/system/e30/` against `manifest.md5` and refuses to run anything if one differs. It waits until 8 s, reads the boot markers (below) and writes `boot-pending`. |
| 8 to 9 s | The RAM patch set is applied to `baize_eufy`. It must land before the app creates the HomeKit buffers, so it is skipped after 15 s, and the 4K step with it. Then RTSP starts, and the flight recorder and flusher if they are on. |
| 45 to 95 s | `sequence.sh` runs four steps in order: `uhd`, `audio`, `rec`, `events`. The first two share one call stub inside the app and never overlap. |
| about 120 s | `health.sh`, first check. |
| 600 s | Second check. If both pass, `boot-pending` goes and the status reads `confirmed`. |

The patch set (`image/patch/`) moves HomeKit onto the second encoder channel
so the first can be 4K:

| Patch | Effect |
| --- | --- |
| `hksv-stream2` | HomeKit Secure Video records from stream 2, as live view does |
| `pair-skip-ch0` | HomeKit pairing no longer reconfigures channel 0 |
| `res-index3`, `res-nocheck`, `res-1296-rate` | Channel 1 keeps its size when Home asks for a smaller one |

`image/patch/patch.sh` reads every site first and applies the whole set only if
each holds the bytes it expects; `--verify` checks that the patched bytes are
in place.

The sequence steps:

- `uhd` calls the app's own functions (sensor rate, encoder rate, keyframe
  interval, encoder type) to put channel 0 back to 3840x2160 H.265 at the
  saved rate, 20 fps with a keyframe every 2 s. The step files are 32-byte
  records of a function address and its arguments.
- `audio` loads the audio pipe: the app encodes AAC-LC for RTSP and the
  recorders, and the pipe pushes AAC-ELD frames to HomeKit's two buffers. The
  load ends with the app's own codec switch, which restarts its audio SDK. The
  app crashes if that happens during a HomeKit live view, so the loader waits
  while `homekit` holds UDP sockets, which it does only during one: once
  before it changes anything and again right before the switch. `rec` and
  `events` do not wait for it. Until the view closes, HomeKit and RTSP carry
  the stock AAC-ELD and the clips have video only; the first clip after the
  switch has AAC-LC again.
- `rec` patches `record_eufy` so the stock recorder stops starting clips, then
  starts `e30_rec` for continuous clips. `record_eufy` keeps running, because
  without it the app stops filling the 4K buffer.
- `events` starts `e30_motion`, which listens on the app's event socket, and a
  second `e30_rec` that writes a clip around each motion event.
- With `onvif=on` and a saved RTSP credential, `e30_motion` also keeps a short
  history of motion starts and ends in RAM, and the same program starts a
  second time as `e30_onvif`: an ONVIF event service on port 8081 of the
  Wi-Fi interface's private address, at a lower priority than the streams. It
  asks for the RTSP username and password as a WS-Security digest on every
  call and serves PullPoint subscriptions with one motion topic. If
  `events=off`, the listener runs without the event recorder.

## Video and audio paths

| Source | Goes to |
| --- | --- |
| Channel 0: 3840x2160 H.265, 20 fps | The app's shared buffer that `record_eufy` has attached (`0x5555888d` when stock HomeKit starts at boot, `0x5555888f` in 4K mode; each start script looks it up), read by `e30_rtspd` (RTSP on port 8554, path `/live`, with a username and password) and by both `e30_rec` (plain MP4, 30 s continuous clips, event clips) |
| Channel 1: 1920x1080 H.264, 20 fps | HomeKit live view and Secure Video, through the app's `homekit` process and the home hub |
| Microphone, 16 kHz | AAC-LC into RTSP and the MP4 clips; AAC-ELD into HomeKit |

In 4K HomeKit mode `hk3tx` sends channel 0 itself, by two routes. A phone on
the home network gets RTP straight from the camera, with the app's AAC-ELD as
its sound. Through the home hub (away from home, and sometimes at home) it is
WebRTC, where only Opus is taken: `hk3tx` decodes the AAC-ELD and encodes
Opus while such a viewer is connected. Talk comes back as AAC-ELD on the
first route and as Opus on the second; `hk3tx` turns either into what the
app's talk decoder takes and `hk3.so` hands it to the app's speaker path,
telling the app when talking starts and stops. The AAC work is FDK-AAC's.
A build with FDK-AAC linked in is too big for the image, so the build meant
for flashing (`hk3tx-lean`) hands it to `hk3fdk`, a small program beside it
that uses the `libfdk-aac.so` the camera already has. Talk plays through
the speaker unless `talk=off` is saved.

For a Secure Video clip `hk3tx` writes 4 s fragments to `/tmp/hk3rec` and
`hk3.so` hands them to the hub as it asks. The fragments are RAM, about
1.6 MB each by day, so they are cleared as soon as the clip is over:
when the hub has been sent the end of the stream, `hk3.so` tells `hk3tx` at
once. A hub that stops asking without that ends the clip after 20 s.

The recorders keep at least 1.5 GiB free on the card by deleting the oldest
MP4 clips. The app deletes every MP4 in `Camera00` when free space drops to
about 470 MiB, so the floor sits well above that.

## Health and refusal

`health.sh` checks results, not processes. Each check needs the app on the
process ID it had when the sequence ran, the patched bytes in place (and the
updater block if it was applied), channel 0 at 3840x2160 H.265 within 2 fps of
the saved rate, the audio pipe loaded, RTSP listening on 8554 when Wi-Fi has
an address, the motion listener running, and the current clip growing when
the card is mounted. With `homekit=4k`, `hk3tx` running with the recorder's
buffer attached and `homekit` started with `hk3.so`. ONVIF not listening is
noted in the status and does not fail the boot, and nor does a card with too
little free space for the recorder, which the status names. A camera not paired with HomeKit keeps channel 0 as the
app runs it, H.265 below 4K (1080p here, 2304x1296 on another camera); that
boot counts as healthy and says so, and 4K follows on a paired boot. An audio load that is waiting for a HomeKit live view to
close counts as healthy, and the status says so.

A failure writes the reason to `/tmp/e30/status` and `/data/e30/last-verdict`
and leaves `boot-pending` for the next boot to count in `boot-retries`. When
three boots in a row have gone unconfirmed, the next one writes `boot-failed`
and starts none of our extras, then or on any later boot; the stock app,
HomeKit and SSH still run. `./e30ctl profile e30
retry --apply` clears it. `e30ctl reboot` removes `boot-pending` first on a
healthy boot, so an owner's restart is not counted.

## Settings

`/data/e30/settings`, one `key=value` per line; a missing key takes its default.

| Key | Values | Default | Set with |
| --- | --- | --- | --- |
| `patch`, `uhd`, `audio`, `rec`, `events`, `rtsp` | `on`, `off` | `on` | `e30ctl recording`, `e30ctl rtsp` (the others by editing the file) |
| `flight`, `jflush` | `on`, `off` | `off` | editing the file (the author's camera has both `on`) |
| `fps` | `15`, `20` | `20` | `e30ctl profile` |
| `clips` | `both`, `continuous`, `events` | `both` | `e30ctl recording plain --clips` |
| `retention` | `oldest`, `off` | `oldest` | `e30ctl recording plain --retention` |
| `updater`, `cloud` | `blocked`, `allowed` | `allowed` | `e30ctl updater`, `e30ctl cloud` |
| `homekit` | `stock`, `4k` | `stock` | `e30ctl homekit` |
| `talk` | `on`, `off` | `on` | `e30ctl talk` (4K HomeKit only: Talk through the speaker) |
| `onvif` | `off`, `on` | `off` | `e30ctl onvif` (ONVIF motion events on port 8081) |

While `/data/e30` does not exist, `start.sh` reads the same files from `e30/`
on the card; with neither, it runs the defaults without markers.

## Eufy's updater and cloud

- **Updater block** (`image/updater/`, `updater=blocked`): two guarded
  patches. `silent-check` makes the nightly check always take the app's own
  "latest version no need upgrade" path, and `no-flash` makes the
  download-success handler always leave before it launches `baize_upgrade`,
  the only launch of the flasher in the app.
- **Cloud-name block** (`cloud.sh`, `cloud=blocked`): before the app starts,
  a copy of `/etc/hosts` with 31 Eufy API, CDN and relay names pointing at
  127.0.0.1 is bind-mounted over it. The app's HTTPS requests then fail at
  once. The P2P login and WebRTC signalling do not use those names.
- **The router** blocks the camera's internet traffic and allows NTP. That is
  your setting, outside this repository.

## Ways back

| Route | What it does | Needs |
| --- | --- | --- |
| `/data/e30-off` | The next boot starts the camera as shipped, apart from SSH | SSH and a `/data` write |
| `./e30ctl update e30 --stock --apply` | Flashes the stock appfs from the backup and checks the new boot | A deliberate decision: it rewrites flash |
| `/data/enable_tcpdump` with our card | On stock firmware the app runs `tcpdump` from the card as root at boot; our card's copy starts SSH from the files in the card's `e30/`. Kept on purpose as the way back in if stock firmware returns. The cost: anyone with physical access and a card prepared for it gets root. | A card set up by `tools/sd_update.sh`: `tcpdump` in its root and the SSH files in `e30/`. Without them the hook starts nothing |
| Factory mode over USB | `.enter_factory_test` on the card, then `tools/e30_usb_shell.py` | A USB cable to the Mac |
| Recovery mode | U-Boot boots the recovery partition when `rec_data` (mtd8) is armed, as it is during a flash; it runs `telnetd` and downloads stock firmware from Eufy | The router block lifted; never tried |

The full flash backup holds every partition, so any of them can
be written back over SSH.

## Diagnostics left on

The flight recorder (`e30_flight`, `flight=on`) writes memory, load, blocked
tasks, process IDs, guard's counters and new kernel lines to the card every
2 s, at about 1.6% of a core. guard can reset the camera without leaving a
line anywhere else, so this log is the only record of the seconds before an
unclean reset. The flusher (`e30_jflush`, `jflush=on`) commits the card's ext4
journal every 5 minutes with a freeze of about 120 ms, so a mount after an
unclean reset does not wait on a long journal replay. Both are cheap enough
to keep, and both are off by default on a fresh `/data/e30`.

## Building and testing

- `tools/build_camera.py` builds the programs with Zig for
  `mipsel-linux-musleabi`, MIPS32r2 soft float, statically linked, with
  `-Wall -Wextra -Werror` and unused code dropped.
- `tools/build_appfs.py` builds the image from the vendor appfs, checks it
  against the camera's backup, and refuses unexpected input. The same source
  gives the same bytes.
- `tools/run_tests.sh` runs every Mac test script; `--camera` adds the
  busybox checks on the camera, which run in `/tmp` and touch nothing else.
- `tools/flash_appfs.sh` is what `e30ctl update` calls. It is a dry run unless
  given `--write`.
