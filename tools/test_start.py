"""Mac test for the flashed image's boot scripts: image/appfs/start.sh, sequence.sh and health.sh.

    test_start.py

They run against a made-up /system/e30, state folder, card, uptime and programs. Each
program they would start is a script that records its arguments; pidof, impdbg, netstat
and ip are fakes. busybox on the camera is the real shell (tools/test_start_camera.sh);
this checks the logic. Nothing here touches a camera.
"""
import hashlib, os, shutil, subprocess, sys, tempfile, time
from pathlib import Path

REPO = Path(__file__).resolve().parent.parent
REAL = ['start.sh', 'sequence.sh', 'health.sh']
FAKES = {'bin/e30_flight': 'flight', 'bin/e30_jflush': 'jflush', 'start-rtsp.sh': 'rtsp', 'start-events.sh': 'events',
         'audiopipe/load.sh': 'audio'}


def script(path, body):
    path.parent.mkdir(parents=True, exist_ok=True); path.write_text('#!/bin/sh\n' + body); path.chmod(0o755)


def setup(uptime='8.25', settings=None, data=True, card=True, credentials=True):
    """A temp tree: sys (the image's folder), data (/data/e30), card (the SD card's root), ram (/tmp), bin (fakes)."""
    t = Path(tempfile.mkdtemp(prefix='e30s-', dir='/tmp')); calls = t / 'calls'; s = t / 'sys'; s.mkdir()
    for n in REAL: shutil.copy(Path(os.environ.get('E30_TEST_SRC', REPO / 'image/appfs')) / n, s / n)      # E30_TEST_SRC: a deliberately broken copy
    for rel, name in FAKES.items():     # restart-after-NAME makes that fake change the app's process ID, as a restart would
        script(s / rel, f'echo "{name} $*" >> {calls}\n[ -f {t}/restart-after-{name} ] && echo 777 > {t}/pid\ntrue\n')
    script(s / 'audiopipe/load.sh', f'echo "audio $*" >> {calls}\n[ -f {t}/restart-after-audio ] && echo 777 > {t}/pid\n'      # as the real loader does
           f'if [ -f {t}/live-view ]; then echo "waiting for the HomeKit live view to close"; while [ -f {t}/live-view ]; do sleep 0.1; done; '
           f'echo "the live view closed"; fi\nwhile [ -f {t}/audio-hang ]; do sleep 0.1; done\n[ ! -f {t}/audio-fail ]\n')
    script(s / 'patch/patch.sh', f'echo "patch $*" >> {calls}\n'
           f'case "$*" in *--verify*) [ ! -f {t}/verify-fail ] ;; *updater*) true ;; *recstop*) true ;; *) [ ! -f {t}/patch-fail ] ;; esac\n')
    script(s / 'uhd/uhd.sh', f'echo "uhd $*" >> {calls}\n[ ! -f {t}/uhd-fail ]\n')
    script(s / 'start-rec.sh', f'echo "rec $*" >> {calls}\necho "e30_rec: {t}/clip.mp4  H.265 3840x2160 + AAC-LC"\n'
           f'(i=0; while [ $i -lt 40 ] && [ ! -f {t}/clip-stall ]; do echo data >> {t}/clip.mp4; sleep 0.1; i=$((i + 1)); done) &\n')
    (s / 'recstop').mkdir(); (s / 'updater').mkdir()
    files = sorted(p for p in s.rglob('*') if p.is_file())
    (s / 'manifest.md5').write_text(''.join(f'{hashlib.md5(p.read_bytes()).hexdigest()}  {p.relative_to(s)}\n' for p in files))
    state = t / 'data' if data else t / 'card/e30'
    if data: (t / 'data').mkdir()
    (t / 'card').mkdir()
    if card and not data: (t / 'card/e30').mkdir()
    if settings is not None and state.exists(): (state / 'settings').write_text(settings)
    if credentials and state.exists(): (state / 'rtsp-credentials').write_text('e30:password\n')
    (t / 'mounts').write_text('/dev/mmcblk0p1 /media/mmcblk0p1 ext4 rw 0 0\n' if card else 'rootfs / rootfs rw 0 0\n')
    (t / 'uptime').write_text(uptime + ' 3.00\n'); (t / 'boot_id').write_text('11111111-2222\n')
    (t / 'ram').mkdir(); (t / 'pid').write_text('554\n')
    (t / 'enc').write_text('\tCHANNEL 0    3840x 2160     START H265 tf:9 df:3 encdur:6,Fps:20.00,Bitrate:509.87\n'
                           '\tCHANNEL 1    1920x 1080     START H264 tf:9 df:0 encdur:6,Fps:20.00,Bitrate:226.43\n')
    b = t / 'bin'
    script(b / 'pidof', f'case $1 in baize_eufy) cat {t}/pid ;; e30_rtspd) [ ! -f {t}/rtsp-down ] && echo 900 ;; '
                        f'e30_motion) [ ! -f {t}/motion-down ] && echo 901 ;; *) exit 1 ;; esac\n')
    script(b / 'impdbg', f'cat {t}/enc\n')
    script(b / 'netstat', f'[ -f {t}/rtsp-down ] || echo "tcp 0 0 192.0.2.7:8554 0.0.0.0:* LISTEN"\n')
    script(b / 'ip', f'[ -f {t}/wifi-down ] || echo "    inet 192.0.2.7/24 scope global wlan0"\n')
    env = dict(os.environ, E30_PATH=f'{b}:/usr/bin:/bin:/sbin:/usr/sbin', E30_SYS=str(s), E30_DATA=str(t / 'data'), E30_CARDROOT=str(t / 'card'),
               E30_MOUNTS=str(t / 'mounts'), E30_UPTIME=str(t / 'uptime'), E30_RAM=str(t / 'ram'), E30_BOOT_ID=str(t / 'boot_id'),
               E30_SEQUENCE_AT='0', E30_STEP_GAP='0', E30_SETTLE_S='0', E30_CONFIRM_AT='0', E30_GROW_S='1', E30_AUDIO_POLLS='10', E30_AUDIO_GRACE='1')
    return t, env, state


def start(t, env): return subprocess.Popen(['sh', str(t / 'sys/start.sh')], env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)


def finish(p, t):
    out, _ = p.communicate(timeout=60); time.sleep(0.2)
    calls = (t / 'calls').read_text().splitlines() if (t / 'calls').exists() else []
    status = (t / 'ram/e30/status').read_text().strip() if (t / 'ram/e30/status').exists() else ''
    return out, calls, status


def run(**kw):
    pre = kw.pop('pre', None); t, env, state = setup(**kw)
    if pre: pre(t, state)
    return (t, state) + finish(start(t, env), t)


def main():
    ok = True
    def check(name, cond):
        nonlocal ok
        ok &= bool(cond); print(('PASS ' if cond else 'FAIL ') + name)

    t, state, out, c, st = run()
    s = t / 'sys'
    check('defaults: patches, RTSP with the saved credentials, then uhd, audio, recstop and both recorders, in order',
          c[:2] == [f'patch {s}/patch', f'rtsp {s}/bin {state}/rtsp-credentials']
          and c[2:7] == [f'uhd {t}/ram/e30-seq/uhd 20', f'audio {t}/ram/e30-seq/audiopipe', f'patch {s}/recstop record_eufy',
                         f'rec {s}/bin {state}/settings', f'events {s}/bin {state}/settings'])
    check('the flight recorder and flusher are off unless asked for', not any(x.startswith(('flight', 'jflush')) for x in c)
          and 'started: patch rtsp; sequence: uhd audio rec events' in out)
    check('both health checks pass: confirmed, and the pending marker is gone', st == 'confirmed' and not (state / 'boot-pending').exists()
          and c.count(f'patch --verify {s}/patch') == 2)

    t, state, out, c, st = run(settings='flight=on\njflush=on\nfps=15\nuhd=on\n')
    check('flight recorder and flusher on request, logging to the card; the saved rate reaches the 4K step',
          f'flight --out {t}/card/e30/flight' in c and 'jflush --every-s 300' in c and (t / 'card/e30/flight').is_dir()
          and f'uhd {t}/ram/e30-seq/uhd 15' in c and 'channel 0 runs at 20 fps, not 15' in st)

    t, state, out, c, st = run(settings='rtsp=off\nuhd=off\nrec=off\nevents=off\nupdater=blocked\n',
                               pre=lambda t, s: (t / 'sys/updater/patches.txt').write_text('x 0x4 00\n'))
    check('what is switched off stays off; the updater block is applied and verified',
          not any(x.startswith(('rtsp', 'uhd', 'rec', 'events')) for x in c) and f'patch {t}/sys/updater' in c
          and f'patch --verify {t}/sys/updater' in c and st == 'confirmed')
    check('a patch set changed after the manifest was made is refused',
          run(pre=lambda t, s: (t / 'sys/patch/patch.sh').write_text('#!/bin/sh\n'))[3:] == ([], 'refused: /system/e30 does not match its manifest'))

    t, env, state = setup(uptime='6.50')
    p = start(t, env); time.sleep(1.5)
    early = not (t / 'calls').exists() and not (state / 'boot-pending').exists()
    (t / 'uptime').write_text('8.10 3.00\n')
    out, c, st = finish(p, t)
    check('waits until 8 s after power-on, touching nothing, then starts', early and st == 'confirmed' and len(c) >= 7)

    t, state, out, c, st = run(uptime='31.00')
    check('started too late for the RAM patches: no patch, no 4K, the rest runs, and the status says so',
          not any(x.startswith(('patch ' + str(t / 'sys/patch'), 'uhd')) for x in c) and any(x.startswith('rec ') for x in c)
          and st == 'confirmed; no RAM patches or 4K this boot')
    t, state, out, c, st = run(pre=lambda t, s: (t / 'patch-fail').touch())
    check('a patch that fails: no 4K, the rest runs', not any(x.startswith('uhd') for x in c) and any(x.startswith('audio') for x in c)
          and 'patch failed' in out and st.startswith('confirmed; no RAM patches'))

    t, state, out, c, st = run(pre=lambda t, s: (s / 'boot-pending').write_text('old-boot\n'))
    check('a boot left unconfirmed is retried and counted', 'retry 1 of 2' in out and st == 'confirmed' and not (state / 'boot-retries').exists())
    t, state, out, c, st = run(pre=lambda t, s: ((s / 'boot-pending').write_text('old\n'), (s / 'boot-retries').write_text('2\n'),
                                                 (s / 'last-verdict').write_text('channel 0 runs at 9 fps, not 20\n')))
    check('after two retries nothing starts and the refusal names the last verdict',
          c == [] and st.startswith('refused: three boots in a row') and 'channel 0 runs at 9 fps' in (state / 'boot-failed').read_text()
          and not (state / 'boot-pending').exists())
    t, state, out, c, st = run(pre=lambda t, s: (s / 'boot-failed').write_text('three boots in a row were not confirmed\n'))
    check('a latched refusal holds on later boots', c == [] and st.startswith('refused: three boots') and (state / 'boot-failed').exists())

    def low(t, s): (t / 'enc').write_text('\tCHANNEL 0    1920x 1080     START H264 tf:9,Fps:24.00,Bitrate:1.0\n')
    t, state, out, c, st = run(pre=low)
    check('the encoder not at 4K HEVC: unhealthy, verdict saved, marker kept for the next boot to count',
          st == 'unhealthy: channel 0 is 1920x1080 H264 24, not 3840x2160 H265' and 'channel 0 is 1920x1080' in (state / 'last-verdict').read_text()
          and (state / 'boot-pending').read_text() == '11111111-2222\n')
    t, state, out, c, st = run(pre=lambda t, s: (t / 'uhd-fail').touch())
    check('a step that fails stops the sequence and is the verdict', st.startswith('unhealthy: a start step failed') and 'uhd failed' in st
          and not any(x.startswith(('audio', 'rec')) for x in c) and (state / 'boot-pending').exists())
    for flag, want in (('verify-fail', 'the RAM patches are not in place'), ('rtsp-down', 'RTSP is not listening on port 8554'),
                       ('motion-down', 'the motion listener is not running'), ('clip-stall', 'the clip being recorded is not growing')):
        t, state, out, c, st = run(pre=lambda t, s, flag=flag: (t / flag).touch())
        check(f'unhealthy when {want}', st == 'unhealthy: ' + want)
    t, state, out, c, st = run(pre=lambda t, s: ((t / 'rtsp-down').touch(), (t / 'wifi-down').touch()))
    check('with Wi-Fi down RTSP cannot be judged, so it does not count against the boot', st == 'confirmed; Wi-Fi has no address, RTSP not checked')

    t, state, out, c, st = run(pre=lambda t, s: (t / 'restart-after-audio').touch())
    check('the app restarting between steps stops the sequence', st.startswith('unhealthy: a start step failed') and 'the app restarted, stopping' in st
          and not any(x.startswith(('rec', 'events')) for x in c))
    t, state, out, c, st = run(pre=lambda t, s: (t / 'restart-after-events').touch())
    check('the app restarting after the sequence is caught by the health check', st == 'unhealthy: the app restarted' and (state / 'boot-pending').exists())

    t, env, state = setup(); (t / 'live-view').touch()
    out, c, st = finish(start(t, env), t); seq = t / 'ram/e30-sequence.log'
    held = (st == 'confirmed; audio waits for the HomeKit live view to close' and not (state / 'boot-pending').exists()
            and any(x.startswith('rec ') for x in c) and any(x.startswith('events ') for x in c) and 'audio done' not in seq.read_text())
    (t / 'live-view').unlink(); time.sleep(1)
    check('a HomeKit live view at boot: the audio load waits, the other steps run, the boot is confirmed, and the load finishes when the view closes',
          held and 'audio done' in seq.read_text() and (t / 'ram/e30-seq/audio.exit').read_text().strip() == '0')
    t, state, out, c, st = run(pre=lambda t, s: (t / 'audio-fail').touch())
    check('an audio load that fails stops the sequence and is the verdict', st.startswith('unhealthy: a start step failed') and 'audio failed' in st
          and not any(x.startswith('rec ') for x in c))
    t, env, state = setup(); (t / 'audio-hang').touch()
    out, c, st = finish(start(t, env), t); (t / 'audio-hang').unlink()
    check('an audio load that hangs with no live view open fails the health check', st == 'unhealthy: the audio step did not finish' and (state / 'boot-pending').exists())

    t, state, out, c, st = run(data=False, settings='rtsp=off\n')
    check('no /data/e30 yet: settings, credentials and markers come from e30/ on the card',
          'saved state: ' + str(t / 'card/e30') in out and not any(x.startswith('rtsp') for x in c) and st == 'confirmed'
          and f'rec {t}/sys/bin {t}/card/e30/settings' in c)
    t, state, out, c, st = run(data=False, card=False)
    check('no saved state at all: the defaults run without markers, RTSP waits for credentials, recorders wait for the card',
          'saved state: none' in out and 'no RTSP credentials' in out and f'rec {t}/sys/bin ' in c and st == 'confirmed; card not mounted, recorder not checked'
          and not list((t / 'card').iterdir()))

    # cloud.sh: the hosts file it would mount, and only when the setting asks for it
    t = Path(tempfile.mkdtemp(prefix='e30c-', dir='/tmp')); (t / 'hosts').write_text('127.0.0.1\tlocalhost\n'); (t / 'mounts').write_text('rootfs / rootfs rw 0 0\n')
    script(t / 'mount', f'echo "$*" > {t}/mount-call\n')
    def cloud(settings):
        (t / 'settings').write_text(settings); (t / 'e30-hosts').unlink(missing_ok=True)
        env = dict(os.environ, E30_SETTINGS=str(t / 'settings'), E30_NAMES=str(REPO / 'image/appfs/cloud-hosts'), E30_HOSTS=str(t / 'hosts'), E30_RAM=str(t),
                   E30_MOUNTS=str(t / 'mounts'), E30_MOUNT=str(t / 'mount'))
        r = subprocess.run(['sh', str(REPO / 'image/appfs/cloud.sh')], env=env, capture_output=True, text=True)
        return r, (t / 'e30-hosts').read_text() if (t / 'e30-hosts').exists() else ''
    r, made = cloud('rtsp=on\ncloud=allowed\n')
    check('cloud block: nothing is mounted unless the setting says blocked', made == '' and not (t / 'mount-call').exists())
    r, made = cloud('rtsp=on\ncloud=blocked\n')
    names = (REPO / 'image/appfs/cloud-hosts').read_text().split()
    check('cloud block: the vendor hosts line stays and every cloud name goes to 127.0.0.1',
          made.startswith('127.0.0.1\tlocalhost\n') and all(f'127.0.0.1 {n}\n' in made for n in names) and len(made.splitlines()) == 1 + len(names)
          and (t / 'mount-call').read_text().split() == ['-o', 'bind', str(t / 'e30-hosts'), str(t / 'hosts')])
    check('cloud block: the clock servers are not on the list', not any(x in ' '.join(names) for x in ('ntp', 'time.', 'nist', 'google', 'apple', 'windows')))
    (t / 'mounts').write_text(f'tmpfs {t}/hosts tmpfs rw 0 0\n'); (t / 'mount-call').unlink()
    r, made = cloud('cloud=blocked\n')
    check('cloud block: not mounted twice', not (t / 'mount-call').exists())

    r = [subprocess.run(['sh', '-n', str(REPO / f)], capture_output=True).returncode for f in
         ('image/appfs/start.sh', 'image/appfs/sequence.sh', 'image/appfs/health.sh', 'image/appfs/cloud.sh', 'sdcard/tcpdump', 'image/patch/patch.sh',
          'image/uhd/uhd.sh')]
    check('the scripts parse', r == [0] * 7)
    print('ALL PASS' if ok else 'SOME FAILED')
    return 0 if ok else 1


if __name__ == '__main__':
    sys.exit(main())
