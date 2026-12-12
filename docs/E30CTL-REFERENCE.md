# `e30ctl` reference

`./e30ctl` controls the camera from the Mac over its key-only SSH. It needs
Python 3 and, for `check`, `ffmpeg`. The camera called `e30` is built in; others
can be added with `enroll`.

## How every command behaves

- **Preview first.** A command that would change something prints what it
  would do and changes nothing until it is run again with `--apply`.
- **Identity.** `status`, `setup` and every `--apply` read the camera's serial from
  `nv_factory` and the MD5 of `/system/bin/baize_eufy`. The serial is kept only
  as a hash. A camera whose serial hash differs from the one first seen under
  that name, or whose app is not the known 1.2.2.2 build, is refused with
  "Nothing changed."
- **One at a time.** `--apply` takes a lock on the Mac, so two changes cannot
  overlap.
- **Saved, then applied.** Settings go to `/data/e30/settings` and take effect
  at the next boot: `./e30ctl reboot e30 --apply`.
- **Output.** Plain text by default; `--json` where shown. A failed check
  exits with status 1.
- **Files on the Mac.** `~/.config/e30ctl/` holds `cameras.json`,
  `identity.json` and the lock (`--config-dir` moves it). Keys, the RTSP
  credentials and update journals are in `~/.local/state/eufy-e30/`.

## Commands

### `doctor`
Lists what the install uses on this Mac (Apple Silicon macOS, the Xcode
command-line tools, Homebrew's `squashfs`, `e2fsprogs` and `libusb`, OpenSSH,
and `pyusb` in `local/venv`; `ffmpeg` for `check`) with the command that
provides each missing one. It installs nothing and exits with status 1 when
something needed is missing.

### `install [--status]`
The guided install of `docs/INSTALL.md`: from a stock camera to a confirmed
boot of the image, with 4K HomeKit asked at the end. It runs the guide's steps
in order and checks each one before the next. It says when to move the card or
the cable, and writes a card only after its name has been typed back; the card
must be a removable disk (in a reader built in or not) whose first partition
is a Linux one. It refuses to start beside a backup it did not take, and stops
after the backup if the camera is not an E30 on 1.2.2.2. The flash step shows
the dry run and asks for `yes`. Progress is kept in
`~/.local/state/eufy-e30/install/progress.json`, so running it again carries
on from the step that stopped. A flash or restart that did not report back is
read back from the camera and never started again. `--status` shows how far it
has got.

### `setup CAMERA [key=value ...] [--non-interactive] [--apply]`
One place to see and change an installed camera's settings. It lists each
choice the installed image supports with its saved value (or the boot
default) and what is running now, so a change saved for the next boot shows
as a difference between the two. What it cannot read shows as `unknown`, and
an updater block that does not verify shows as `block unverified`.

Run `./e30ctl setup e30` and answer the questions; Return keeps a choice. It
then prints every settings key that would change. With `--apply` it asks for
`yes` before saving. Ending the input, or any other answer, saves nothing.

| Choice | Values | What it does |
| --- | --- | --- |
| `homekit` | `stock`, `4k` | Eufy's 1080p HomeKit, or the 4K mode. The first switch to `4k` needs the camera removed from Home and added again, which deletes its clips in Home, so save any you want first. |
| `talk` | `on`, `off` | Whether 4K HomeKit plays Talk through the camera's speaker. |
| `motion` | `on`, `off` | Eufy's own camera-wide motion switch, changed without a reboot through `motion CAMERA`. Offered only while 4K HomeKit is running; it is not a boot setting. |
| `rtsp` | `on`, `off` | Whether the RTSP server starts at boot. It starts only with a saved credential. |
| `password` | `keep`, `rotate` | `rotate` makes a new RTSP password at once and keeps the username. Setup never prints it; `rtsp CAMERA --reveal` does. |
| `recording` | `plain`, `native` | Plain MP4, or Eufy's own recorder. `native` switches both MP4 recorders off. |
| `clips` | `both`, `continuous`, `events` | Which plain MP4 clips are recorded. |
| `retention` | `oldest`, `off` | Delete the oldest MP4 clips to keep space free, or stop recording when space is low. |
| `fps` | `15`, `20` | The 4K stream's frame rate from the next boot: 20, or the stock 15. |
| `updater`, `cloud` | `blocked`, `allowed` | The updater block and the cloud-name block, each by itself. Allowing the updater lets Eufy's firmware replace this image. |
| `onvif` | `off`, `on` | Whether the ONVIF motion service starts at boot. It needs a saved RTSP credential. |

Choices can also be given on the command line, which skips the questions:

```sh
./e30ctl setup e30 --non-interactive                                   # the table only
./e30ctl setup e30 recording=plain clips=events retention=oldest       # a preview
./e30ctl setup e30 recording=plain clips=events retention=oldest --apply
./e30ctl setup e30 password=rotate --apply
```

In that form `--apply` saves without asking. Setup keeps the settings it
does not offer, refuses to save if they changed since it read them, and
reads the saved file back. A password rotation chosen with other changes
runs after they are saved. If a rotation cannot be confirmed, check the
credential with `rtsp CAMERA --reveal` before asking for another. Saved
settings take effect at the next boot: `./e30ctl reboot e30 --apply`.

### `list [--json]`
Lists the known cameras. Does not contact any.

### `enroll CAMERA --host ADDRESS [--port 2222] [--key FILE] [--known-hosts FILE]`
Saves a name for a rooted E30.

### `status CAMERA [--json]`
What is running and what is saved: uptime and when our start-up ran, the
kernel fix, the boot's health verdict and where settings come from, RTSP,
both encoder channels, the boot frame rate, SD recording (running and saved)
with free space, audio, HomeKit's controller, the `ai_eufy` stand-in, the
updater and cloud-name blocks (in RAM and saved), the clock against the Mac,
and memory and load. It checks configuration and processes; stream quality is
`check`.

### `rtsp CAMERA [status|enable|disable|rotate]`
- `status` (default): whether the server runs and starts at boot, the user and
  the URL with the password hidden. `--reveal` shows it; `--url-only` prints
  only the URL.
- `enable`, `disable`: start RTSP at boot or not.
- `rotate`: a new random password (or one read with `--password-stdin`, never
  from the command line), and `--username` to change the user. The server
  restarts with it within 5 s. Stdin takes the password alone. The Mac saves
  `username:password` after the camera write and credential read-back succeed.
  A failed rotation exits nonzero and preserves the Mac's saved credential.

The stream is `rtsp://USER:PASSWORD@CAMERA:8554/live`: 3840x2160 HEVC and
AAC-LC at 16 kHz, over TCP or UDP.

### `recording CAMERA [status|native|plain]`
- `status` (default): the saved choice.
- `native`: our recorders off; the stock recorder writes its own files.
- `plain`: plain MP4. `--clips both|continuous|events` (default `both`) and
  `--retention oldest|off` (delete the oldest clips to keep 1.5 GiB free, or
  stop when full).

### `profile CAMERA [status|steady20|off|retry]`
- `status` (default): the saved boot frame rate and the running one.
- `steady20`: 20 fps with a keyframe every 2 s (the default).
- `off`: 15 fps, the rate the stock app uses for 4K.
- `retry`: clears a refused or unhealthy boot so the next boot starts
  everything again.

### `codec CAMERA [status]`
Shows the codec on RTSP and in the clips. It is not selectable: 4K on channel
0 needs HEVC, and HomeKit stays H.264.

### `updater CAMERA [status|disable|enable]`
`status` shows the block in RAM now and the saved setting. `disable` saves the
updater block (`updater=blocked`), `enable` removes it.

### `cloud CAMERA [status|disable|enable]`
The same for the cloud-name block (`cloud=blocked`). It only acts from the
next boot: an app that is already running keeps the addresses it has.

### `homekit CAMERA [status|stock|4k]`
`status` shows which HomeKit runs now (`4k` when `homekit` has `hk3.so` loaded,
and whether `hk3tx` runs) and the saved setting. `stock`, the default, is the
camera's own HomeKit at 1080p. `4k` (`homekit=4k`) starts `homekit` and guard
with `hk3.so` from the next boot: Apple's newer camera services, 4K H.265 live
view, 4K Secure Video recordings, and pairing without the Eufy app. The first
switch to `4k` needs the camera removed from Home and added again, because the
camera's set of services changes; later reboots, and returning to `4k` after
`stock`, have not needed it so far. A boot the image refuses (three unconfirmed)
starts HomeKit stock whatever is saved.

### `talk CAMERA [status|on|off]`
Whether 4K HomeKit plays Talk from the Home app through the camera's speaker.
`on`, the default (`talk=on`), plays it for anyone in the home who holds Talk,
as the camera's own HomeKit does. `off` keeps the speaker silent in 4K mode.
It acts from the next boot, and has no effect on `homekit stock`.

### `motion CAMERA [status|on|off] [--apply] [--json]`
Eufy's own camera-wide motion switch, the one the Eufy app has. `status`
reads it from the running app. `on` and `off` change it with no reboot:
4K HomeKit sends the app the message the Eufy app's switch sends, so they
work only while 4K HomeKit is running. The app's setting changes at once.
Its motion detection follows once the app has tried to report the change to
Eufy's cloud: with the cloud blocked, as this image leaves it, that took
10 s for `off` and no time for `on` when it was tried.

Each request is sent once. It counts as done only when `hk3.so` reports that
it published the request and a fresh read of the app shows the new value. A
request the camera has not taken within 5 s is withdrawn: nothing was sent,
and you can try again. If a request was taken and cannot be confirmed,
nothing is sent again, and further changes are refused until the camera has
restarted. Check `motion CAMERA status` to see which value the app ended up
with.

### `onvif CAMERA [status|on|off] [--apply] [--json]`
ONVIF motion events for a recorder on your network, off by default
(`onvif=off`). `on` starts a small ONVIF service on port 8081 from the next
boot. It listens only on a private network address and asks for the RTSP
username and password on every call, so set those first. It signals the end
of motion six seconds after the last movement.

It answers only what motion events need: GetCapabilities, GetServices,
GetEventProperties, and PullPoint subscriptions (create, pull, renew,
unsubscribe, synchronization point). Motion is reported under two topics:
`tns1:VideoSource/MotionAlarm` (source `Source=Video0`, data `State`) and
`tns1:RuleEngine/CellMotionDetector/Motion` (data `IsMotion`). A subscription
without a filter gets both; a filter may name either, or both joined by `|` in
the ConcreteSet dialect. It has no device information,
time, media or PTZ calls, and a request's timestamp must be within a minute
of the camera's clock. It has been tried with this project's own client and
with one network recorder, which records on its events. A recorder that insists on the calls it lacks will
not accept it. The address is `http://CAMERA:8081/onvif/device_service`, and
video still comes from the RTSP address.

### `reboot CAMERA --apply`
Restarts the camera and waits up to 4 minutes for a new boot and up to 90 s
more for its clock. On a healthy boot it first removes the boot-pending
marker, so the restart is not counted as an unconfirmed boot. The 4K, audio
and recording steps finish about 95 s after power-on, and the boot is
confirmed at ten minutes.

### `check CAMERA [--seconds 90] [--json]`
Reads RTSP with `ffmpeg` for the given time and reports frames, frame rate,
the largest gap, gaps over three frames, audio frames and decode errors.
Nothing is saved and nothing on the camera changes.

### `footage CAMERA [list|get]`
Lists or downloads clips. `--since` and `--until` take `14:30`, `2026-11-25`
or `"2026-11-25 14:30"` in the camera's time (default: today so far),
`--folder events|continuous`, `--name CLIP.mp4` (repeatable). `get` writes to
`--output` (default `~/Downloads/eufy-footage/CAMERA/`).

### `update CAMERA [--stock] [--expect-md5 MD5] [--apply]`

Without `--apply`, a failed preflight exits nonzero. Use `--expect-md5` to
bind approval to the staged image. Stock restore requires a full-size backup
with the pinned vendor squashfs and checks the card’s SSH files before flashing.
An active camera-side flash lock stops both preview and apply. The journal
records the operation ID for `e30/flash/flash-ID.log` on the card.

Flashes the built image (`~/.local/state/eufy-e30/build/appfs-e30.img`), or
with `--stock` the stock appfs from the backup, through
`tools/flash_appfs.sh`. It keeps a journal in
`~/.local/state/eufy-e30/updates/`, reads the partition back on the new boot,
checks the manifest, moves the settings into `/data/e30` and waits for the
health verdict. An unfinished journal is resolved by reading the camera,
never by flashing again. Treat every flash as a deliberate decision.

## Settings without a command

`patch`, `uhd`, `audio`, `flight` and `jflush` are set by editing
`/data/e30/settings` over SSH, one `key=value` per line
([ARCHITECTURE.md](ARCHITECTURE.md), "Settings").
