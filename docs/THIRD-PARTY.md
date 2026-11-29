# Third-party parts

## In this repository

- `third_party/eufy2k-recording/`: the fragmented MP4 writer and its helpers,
  copied unmodified from the same author's Indoor Cam 2K project and licensed
  here under GPL-3.0 with the rest of the repository.

## Downloaded by the build

`tools/fetch.py` downloads these and checks each against its pinned size and
SHA-256. Neither is stored in this repository.

| Download | Licence | Used for |
| --- | --- | --- |
| zig 0.14.1 for Apple Silicon macOS (`ziglang.org`) | MIT; it bundles musl (MIT) | cross-compiling every program that runs on the camera. musl is linked statically into each of them |
| Dropbear 2026.94 (`dropbear.nl`) | MIT-style (Dropbear's `LICENSE`) | the key-only SSH server in the image, built with password login and forwarding compiled out |

If you share a built image or camera program, include the musl and Dropbear
licence texts with it.

## Eufy's firmware

The image is your camera's own stock app partition with files added and four
lines of its start script changed. None of Eufy's files are in this
repository: the build reads them from your flash backup and checks them
against the pinned hash of firmware 1.2.2.2. The patches in `image/` change a
few instructions and values in Eufy's running app; `patches.txt` in each
folder lists every address and the bytes written there. Eufy's software
remains under Eufy's terms.

## FDK AAC

Eufy's app contains its own copy of the Fraunhofer FDK AAC library. The audio
pipe (`inapp/`, loaded into the running app) calls that copy's encoder
functions, so the image's AAC-LC and AAC-ELD audio come from Eufy's binary.
No FDK AAC code is in this repository or among the files the image adds.
[LICENSE-EXCEPTION.md](../LICENSE-EXCEPTION.md) gives the permission this
combination needs under GPL-3.0.

`rtsp/e30_rtspd.c` and `rtsp/e30_rec.c` also have optional code, compiled
only with `-DWITH_FDK`, that links FDK AAC itself. The image does not use it.
FDK AAC's licence is not compatible with GPL-3.0, so a program built that way
must not be distributed.
