# `e30ctl` reference

`./e30ctl` controls the camera from the Mac over its key-only SSH. It needs
Python 3 and, for `check`, `ffmpeg`. The camera called `e30` is built in; others
can be added with `enroll`.

## How every command behaves

- **Preview first.** A command that would change something prints what it
  would do and changes nothing until it is run again with `--apply`.
- **Identity.** `status` and every `--apply` read the camera's serial from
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
  restarts with it within 5 s, and the Mac's copy is updated.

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

### `update CAMERA [--stock] --apply`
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
