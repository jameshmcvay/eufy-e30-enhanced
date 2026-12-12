# Security

Report a vulnerability privately through GitHub: on this repository's
**Security** tab, choose **Report a vulnerability**. Please do not open a
public issue for it.

## What the image exposes

- Root SSH on port 2222 of the camera's network address, by key only. The
  server is built without password login or forwarding.
- RTSP on port 8554, behind a username and a random password.
- ONVIF motion events on port 8081, only if you switch them on with
  `./e30ctl onvif`. It is plain HTTP for your own network: every call needs
  the RTSP username and password as a WS-Security digest, and the service
  listens only on a private network address. It reports motion and takes
  no commands that change the camera.
- HomeKit, as the stock app provides it.

## Known and accepted

- Anyone with physical access can get root: factory mode is part of the
  camera's own firmware, and `/data/enable_tcpdump`, if you keep it, runs a
  program from the SD card as root on stock firmware. The install guide shows
  how to remove the second.
- The camera's P2P and WebRTC clients still try to reach Eufy. Block the
  camera at your router to stop them.

Your SSH keys, RTSP password and flash backup stay on your Mac in
`~/.local/state/eufy-e30/`. The backup holds your camera's identity and
HomeKit pairing.
