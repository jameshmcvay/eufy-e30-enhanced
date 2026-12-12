# eufy-e30-enhanced v1.2.1

One change, for network recorders. Everything else is as it was in v1.2.

## What changed

The ONVIF service now reports motion under two standard topics:

- `tns1:VideoSource/MotionAlarm`, with the source `Source` and the data
  `State`
- `tns1:RuleEngine/CellMotionDetector/Motion`, with the data `IsMotion`, as
  before

v1.2 offered only the second, and a recorder that listens only for
`MotionAlarm` saw no events from the camera. A subscription without a
filter gets both topics for each change. A filter may name either one, or
both joined by `|` in the ConcreteSet dialect. `MessageLimit` counts
messages, so the two topics of one change can arrive in separate pulls.

ONVIF stays off until you switch it on (step 10 of the
[install guide](INSTALL.md)), and it still answers only what motion events
need.

## How it was tested

- 51 offline checks of the service, seven of them new
- flashed on one camera on 12 December 2026, read back from flash, and the
  boot confirmed by the health check
- on that camera, with this project's own client: both topics in the event
  properties, a subscription filtered to `MotionAlarm` with its first state
  and each change after it, both topics without a filter, and a filter for
  a topic that is not offered refused
- with one network recorder that listens only for `MotionAlarm`: it had
  kept everything on v1.2, and now records on the camera's motion events
- this tree alone rebuilds the flashed image byte for byte

No other recorder has been tried, and the image has hours behind it, not
days.

## A problem found in v1.2 and not fixed here

On 12 December the continuous SD recorder stopped writing on one boot. The
card was full, so the recorder was deleting old clips before each new one,
and the camera was busy after a power cycle. Held up for several seconds,
the recorder fell a whole lap behind in the camera's stream buffer, which
it cannot detect, and from then on nearly every frame it copied was
refused. `./e30ctl status e30` showed the boot as unhealthy ("the clip
being recorded is not growing"). Event clips, RTSP and Apple Home carried
on, and a restart cleared it. The fix is planned for v1.3.

## Upgrading from v1.2

Build as in step 5 of the install guide, then:

```sh
./e30ctl update e30            # dry run
./e30ctl update e30 --apply
```

Your settings, RTSP password and HomeKit pairing are kept, and the camera
comes back in the HomeKit mode it was in.
