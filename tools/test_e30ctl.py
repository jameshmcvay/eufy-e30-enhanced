"""Mac test for e30ctl against a made-up card, and for the recorders' reading of e30/settings.

    test_e30ctl.py

E30CTL_LOCAL runs e30ctl's camera scripts with this Mac's sh, and E30CTL_CARD points
them at a temporary card folder. Nothing here talks to the camera.
"""
import fcntl, hashlib, importlib.util, json, os, shutil, stat, subprocess, sys, tempfile
from datetime import datetime
from pathlib import Path

REPO = Path(__file__).resolve().parent.parent
spec = importlib.util.spec_from_file_location('e30ctl', REPO / 'tools/e30ctl.py')
e30ctl = importlib.util.module_from_spec(spec); spec.loader.exec_module(e30ctl)


def card():
    t = Path(tempfile.mkdtemp(prefix='e30ctl-')); c = t / 'e30'
    shutil.copytree(REPO / 'image/uhd', c / 'uhd')
    for n in e30ctl.SWITCHES: (c / f'{n}-keep').touch(); (c / f'{n}-once').touch()
    (c / 'rtsp-credentials').write_text('e30:oldpassword123\n')
    (t / 'nv').write_bytes(b'\x00\x01sn\x00T8417TEST00000001\x00\xff'); (t / 'app').write_bytes(b'a known app'); (t / 'uptime').write_text('5000.00 1.00\n')
    return t, c


def run(t, c, *args, stdin=''):
    env = dict(os.environ, E30CTL_LOCAL='1', E30CTL_CARD=str(c), E30CTL_NV=str(t / 'nv'), E30CTL_APP=str(t / 'app'),
               E30CTL_UPTIME=str(t / 'uptime'), E30CTL_TEST_APPS=hashlib.md5(b'a known app').hexdigest(),
               E30CTL_SYS=str(t / 'sys'), E30CTL_DATA=str(t / 'data'), E30CTL_RUN=str(t / 'run'), E30CTL_FLASH=str(t / 'flash.sh'),
               E30CTL_IMAGE=str(t / 'image.bin'), E30CTL_MTD3=str(t / 'mtd3'), E30CTL_BOOT_ID=str(t / 'boot_id'), E30CTL_UPDATES=str(t / 'updates'),
               E30CTL_POLL_S='0.05')
    return subprocess.run([sys.executable, os.environ.get('E30CTL_TEST_CLI', str(REPO / 'tools/e30ctl.py')), '--config-dir', str(t / 'config'), *args],      # E30CTL_TEST_CLI: a deliberately broken copy
                          input=stdin, capture_output=True, text=True, env=env)


def image_layout(t):
    """Makes the made-up camera look like one whose image carries its own programs."""
    (t / 'sys').mkdir(exist_ok=True); (t / 'sys/manifest.md5').touch(); (t / 'run').mkdir(exist_ok=True); (t / 'run/status').write_text('confirmed\n')


def flashing(t, c):
    """A stand-in for tools/flash_appfs.sh: --write puts the image on the made-up partition and 'restarts' the camera."""
    (t / 'image.bin').write_bytes(b'new image ' * 800 + bytes(192)); (t / 'mtd3').write_bytes(b'old image ' * 800 + bytes(192)); (t / 'boot_id').write_text('boot-1\n')
    (t / 'flash.sh').write_text(f'''#!/bin/sh
echo "$*" >> {t}/flash-calls
case "$*" in *--write*) ;; *) echo "dry run: all checks passed, nothing written"; exit 0 ;; esac
[ -f {t}/flash-fails ] && exit 1
cp {c}/settings {t}/settings-at-flash 2>/dev/null
[ -f {t}/flash-lies ] || cp {t}/image.bin {t}/mtd3
echo boot-2 > {t}/boot_id
mkdir -p {t}/sys {t}/run; : > {t}/sys/manifest.md5; cat {t}/next-status > {t}/run/status
''')
    (t / 'flash.sh').chmod(0o755); (t / 'next-status').write_text('confirmed\n')


def rd(path): return path.read_text() if path.exists() else ''


def flash_calls(t): return (t / 'flash-calls').read_text().splitlines() if (t / 'flash-calls').exists() else []


def journals(t): return [json.loads(f.read_text()) for f in sorted((t / 'updates').glob('*.json'))]


def armed(c): return sorted(n for n in e30ctl.SWITCHES if (c / f'{n}-keep').exists() and (c / f'{n}-once').exists())


def unarmed(c): return sorted(n for n in e30ctl.SWITCHES if not (c / f'{n}-keep').exists() and not (c / f'{n}-once').exists())


def settings_lines(script, src, extra):
    """The settings part of a recorder start script, run on its own with src set."""
    text = (REPO / script).read_text().splitlines()
    start = next(i for i, l in enumerate(text) if l.startswith('settings='))
    end = next(i for i, l in enumerate(text) if l.startswith('umask 077'))
    body = '\n'.join([f'src={src}'] + text[start:end] + [extra])
    return subprocess.run(['sh', '-c', body], capture_output=True, text=True).stdout.strip()


def main():
    ok = True
    def check(name, cond):
        nonlocal ok
        ok &= bool(cond); print(('PASS ' if cond else 'FAIL ') + name)

    t, c = card(); orig = {i: (REPO / f'image/uhd/steps/{i}.bin').read_bytes() for i in range(1, 8)}
    r = run(t, c, 'profile', 'e30', 'steady20')
    check('profile preview changes nothing', 'Add --apply' in r.stdout and all((c / f'uhd/steps/{i}.bin').read_bytes() == orig[i] for i in orig))
    run(t, c, 'profile', 'e30', 'steady20', '--apply')
    words = {i: [int.from_bytes((c / f'uhd/steps/{i}.bin').read_bytes()[k:k + 4], 'little') for k in range(0, 12, 4)] for i in range(1, 6)}
    check('steady20 writes 20 fps and a 40-frame keyframe interval, steps 6 and 7 untouched',
          words[1][:2] == [0x455524, 20] and words[2] == [0x454BAC, 0, 20] and words[3] == [0x454BAC, 1, 20]
          and words[4] == [0x453510, 0, 40] and words[5] == [0x453510, 1, 40]
          and all((c / f'uhd/steps/{i}.bin').read_bytes() == orig[i] for i in (6, 7)))
    check('profile status reads the saved rate back', 'steady20' in run(t, c, 'profile', 'e30').stdout)
    run(t, c, 'profile', 'e30', 'off', '--apply')
    check('profile off restores the original step files byte for byte', all((c / f'uhd/steps/{i}.bin').read_bytes() == orig[i] for i in orig))

    r = run(t, c, 'recording', 'e30', 'plain', '--clips', 'events', '--retention', 'off')
    check('recording preview changes nothing', not (c / 'settings').exists() and 'Add --apply' in r.stdout)
    run(t, c, 'recording', 'e30', 'plain', '--clips', 'events', '--retention', 'off', '--apply')
    check('plain, events only, no retention: rec (stops the stock recorder) and events armed, settings saved',
          {'rec', 'events'} <= set(armed(c)) and (c / 'settings').read_text() == 'clips=events\nretention=off\n')
    run(t, c, 'recording', 'e30', 'plain', '--clips', 'continuous', '--apply')
    check('continuous: events disarmed, retention kept from before',
          'rec' in armed(c) and 'events' in unarmed(c) and (c / 'settings').read_text() == 'clips=continuous\nretention=off\n')
    run(t, c, 'recording', 'e30', 'native', '--apply')
    check('native: both recorder switches off, nothing else touched', {'rec', 'events'} <= set(unarmed(c)) and 'rtsp' in armed(c))

    run(t, c, 'rtsp', 'e30', 'disable', '--apply')
    check('rtsp disable removes its switches', 'rtsp' in unarmed(c))
    run(t, c, 'rtsp', 'e30', 'enable', '--apply')
    check('rtsp enable puts them back, and a second enable says so', 'rtsp' in armed(c)
          and 'already enabled' in run(t, c, 'rtsp', 'e30', 'enable').stdout)
    r = run(t, c, 'rtsp', 'e30', 'rotate', '--password-stdin', '--apply', stdin='short\n')
    check('a short password is refused and nothing changes', r.returncode == 1 and (c / 'rtsp-credentials').read_text() == 'e30:oldpassword123\n')
    run(t, c, 'rtsp', 'e30', 'rotate', '--password-stdin', '--apply', stdin='new-password_123\n')
    cred = c / 'rtsp-credentials'
    check('rotate writes user:password, readable by root only', cred.read_text() == 'e30:new-password_123\n'
          and stat.S_IMODE(cred.stat().st_mode) == 0o600)
    r = run(t, c, 'rtsp', 'e30', '--url-only')
    check('the URL hides the password unless --reveal', '********' in r.stdout and 'new-password' not in r.stdout
          and 'new-password_123' in run(t, c, 'rtsp', 'e30', '--url-only', '--reveal').stdout)

    ident = t / 'config/identity.json'
    check('the first change records the camera, readable by the owner only', list(json.loads(ident.read_text())) == ['e30']
          and stat.S_IMODE(ident.stat().st_mode) == 0o600)
    (t / 'nv').write_bytes(b'T8417OTHER0000002\x00')
    r = run(t, c, 'rtsp', 'e30', 'disable', '--apply')
    check('another E30 under the same name is refused and nothing changes', r.returncode == 1 and 'first seen' in r.stderr and 'rtsp' in armed(c))
    (t / 'nv').write_bytes(b'T8410PXXXX0000003\x00')
    check('a camera that is not an E30 is refused', 'Unsupported camera' in run(t, c, 'rtsp', 'e30', 'disable', '--apply').stderr and 'rtsp' in armed(c))
    (t / 'nv').write_bytes(b'\x00T8417TEST00000001\x00'); (t / 'app').write_bytes(b'some other app')
    check('an unknown app build is refused', 'not a known E30 build' in run(t, c, 'rtsp', 'e30', 'disable', '--apply').stderr and 'rtsp' in armed(c))
    (t / 'app').write_bytes(b'a known app')
    with open(t / 'config/lock', 'w') as held:
        fcntl.flock(held, fcntl.LOCK_EX)
        r = run(t, c, 'rtsp', 'e30', 'disable', '--apply')
    check('a second change while one is running is refused', r.returncode == 1 and 'Another e30ctl' in r.stderr and 'rtsp' in armed(c))

    run(t, c, 'recording', 'e30', 'plain', '--clips', 'both', '--apply')
    (c / 'uhd-once').unlink(); (c / 'rtsp-once').unlink()
    r = run(t, c, 'profile', 'e30', 'retry')
    check('extras left off by an unhealthy boot are named', 'rtsp uhd' in r.stdout and not (c / 'uhd-once').exists())
    (t / 'uptime').write_text('100.00 1.00\n')
    check('soon after boot a missing once file is normal', 'Re-arm rtsp' not in run(t, c, 'profile', 'e30', 'retry').stdout
          and 'Nothing to retry' in run(t, c, 'profile', 'e30', 'retry').stdout)
    (t / 'uptime').write_text('5000.00 1.00\n')
    run(t, c, 'profile', 'e30', 'retry', '--apply')
    check('retry re-arms them', (c / 'uhd-once').exists() and (c / 'rtsp-once').exists()
          and 'Nothing to retry' in run(t, c, 'profile', 'e30', 'retry').stdout)

    # An image with its own programs: settings in /data/e30, the card's switch files left alone.
    t, c = card(); image_layout(t); d = t / 'data'; before = sorted(p.name for p in c.iterdir())
    r = run(t, c, 'recording', 'e30', 'plain', '--clips', 'events')
    check('new layout: a preview does not create /data/e30', not d.exists() and 'Add --apply' in r.stdout)
    run(t, c, 'recording', 'e30', 'plain', '--clips', 'events', '--apply')
    text = (d / 'settings').read_text() if d.exists() else ''
    check('new layout: the first save makes /data/e30 (owner only) with every setting and the card\'s credentials',
          stat.S_IMODE(d.stat().st_mode) == 0o700 and 'clips=events\n' in text and 'rec=on\n' in text and 'fps=20\n' in text and 'updater=allowed\n' in text
          and (d / 'rtsp-credentials').read_text() == 'e30:oldpassword123\n' and stat.S_IMODE((d / 'rtsp-credentials').stat().st_mode) == 0o600)
    check('new layout: nothing on the card changes', sorted(p.name for p in c.iterdir()) == before)
    run(t, c, 'rtsp', 'e30', 'disable', '--apply'); run(t, c, 'profile', 'e30', 'off', '--apply')
    text = (d / 'settings').read_text()
    check('new layout: later saves change their own keys and keep the rest', 'rtsp=off\n' in text and 'fps=15\n' in text and 'clips=events\n' in text
          and 'off (15 fps' in run(t, c, 'profile', 'e30').stdout)
    run(t, c, 'rtsp', 'e30', 'rotate', '--password-stdin', '--apply', stdin='data-password_9\n')
    check('new layout: a new password goes to /data/e30, not the card', (d / 'rtsp-credentials').read_text() == 'e30:data-password_9\n'
          and (c / 'rtsp-credentials').read_text() == 'e30:oldpassword123\n')
    t2, c2 = card(); image_layout(t2); (c2 / 'settings').write_text('fps=15\nrtsp=on\n')
    run(t2, c2, 'rtsp', 'e30', 'rotate', '--password-stdin', '--apply', stdin='first-write_77\n')
    check('new layout: when a password is the first thing saved, the card\'s settings come along',
          rd(t2 / 'data/settings') == 'fps=15\nrtsp=on\n' and rd(t2 / 'data/rtsp-credentials') == 'e30:first-write_77\n')
    check('new layout: nothing to retry while the boot is confirmed', 'Nothing to do' in run(t, c, 'profile', 'e30', 'retry').stdout)
    (d / 'boot-failed').write_text('three boots in a row were not confirmed\n'); (d / 'boot-retries').write_text('2\n'); (t / 'run/status').write_text('refused: three boots\n')
    run(t, c, 'profile', 'e30', 'retry', '--apply')
    check('new layout: retry clears the refusal and its counters', not (d / 'boot-failed').exists() and not (d / 'boot-retries').exists())

    r = run(t, c, 'updater', 'e30', 'disable')
    check('updater: a preview saves nothing', 'Add --apply' in r.stdout and 'updater=allowed' in rd(d / 'settings'))
    run(t, c, 'updater', 'e30', 'disable', '--apply'); run(t, c, 'cloud', 'e30', 'disable', '--apply')
    check('updater and cloud blocks are saved, and the other settings kept', 'updater=blocked\n' in rd(d / 'settings') and 'cloud=blocked\n' in rd(d / 'settings')
          and 'clips=events\n' in rd(d / 'settings') and 'saved for the next boot: blocked' in run(t, c, 'updater', 'e30').stdout
          and 'already saved as blocked' in run(t, c, 'cloud', 'e30', 'disable', '--apply').stdout)
    run(t, c, 'cloud', 'e30', 'enable', '--apply')
    check('cloud enable puts it back', 'cloud=allowed\n' in rd(d / 'settings') and 'updater=blocked\n' in rd(d / 'settings'))
    t3, c3 = card(); r = run(t3, c3, 'updater', 'e30', 'disable', '--apply')
    check('updater: refused on an image without its own programs', r.returncode == 1 and 'e30ctl update' in r.stderr and not (t3 / 'data').exists())

    # update: the journal, the checks on the new boot, and never replaying a flash whose outcome is unknown
    t, c = card(); flashing(t, c)
    r = run(t, c, 'update', 'e30')
    check('update preview is the flash script\'s dry run; no journal', 'dry run: all checks passed' in r.stdout and 'Add --apply' in r.stdout
          and flash_calls(t) == [''] and journals(t) == [])
    r = run(t, c, 'update', 'e30', '--apply')
    j = journals(t)
    check('update: flashes once, reads the image back on a new boot, and closes the journal as verified',
          r.returncode == 0 and flash_calls(t)[-1] == '--write' and len(j) == 1 and j[0]['phase'] == 'verified' and j[0]['boot_before'] == 'boot-1'
          and j[0]['boot_after'] == 'boot-2' and j[0]['health'] == 'confirmed')
    at_flash = (t / 'settings-at-flash').read_text() if (t / 'settings-at-flash').exists() else ''
    check('update: before the flash the card holds every setting for the new image\'s first boot, from the old switches',
          'rtsp=on\n' in at_flash and 'fps=15\n' in at_flash and 'flight=on\n' in at_flash and 'clips=both\n' in at_flash)
    check('update: afterwards the settings and credentials are in /data/e30', 'fps=15\n' in rd(t / 'data/settings')
          and rd(t / 'data/rtsp-credentials') == 'e30:oldpassword123\n')
    n = len(flash_calls(t)); r = run(t, c, 'update', 'e30', '--apply')
    check('update: a second run finds the image in place and does nothing', 'already runs this image' in r.stdout and len(flash_calls(t)) == n)

    t, c = card(); flashing(t, c); (t / 'flash-fails').touch()
    r = run(t, c, 'update', 'e30', '--apply')
    check('update: a flash script that stops leaves the journal open', r.returncode == 1 and journals(t)[0]['phase'] == 'dispatching')
    n = len(flash_calls(t)); r = run(t, c, 'update', 'e30', '--apply')
    check('update: the next run reads the camera first, closes that journal as failed and writes nothing',
          'closed as failed' in r.stdout and journals(t)[0]['phase'] == 'failed' and len(flash_calls(t)) == n)
    (t / 'flash-fails').unlink(); r = run(t, c, 'update', 'e30', '--apply')
    check('update: after that a fresh update goes through', r.returncode == 0 and journals(t)[-1]['phase'] == 'verified' and len(journals(t)) == 2)

    t, c = card(); flashing(t, c); image_layout(t); (t / 'mtd3').write_bytes((t / 'image.bin').read_bytes()); (t / 'boot_id').write_text('boot-2\n')
    (t / 'updates').mkdir(); (t / 'updates/20261127T080000-e30.json').write_text(json.dumps({'camera': 'e30', 'image': 'image.bin', 'image_bytes': 8192,
        'image_md5': hashlib.md5((t / 'image.bin').read_bytes()).hexdigest(), 'stock': False, 'boot_before': 'boot-1', 'phase': 'dispatching', 'reached': 'dispatching'}))
    r = run(t, c, 'update', 'e30', '--apply')
    check('update: interrupted after the write landed, it verifies what is there without flashing again',
          r.returncode == 0 and journals(t)[0]['phase'] == 'verified' and flash_calls(t) == [])

    t, c = card(); flashing(t, c); (t / 'flash-lies').touch()
    r = run(t, c, 'update', 'e30', '--apply')
    check('update: a flash that reports success without the image on the partition is caught by the read-back',
          r.returncode == 1 and 'does not hold the image' in r.stderr and journals(t)[0]['phase'] == 'failed' and not (t / 'data').exists())

    t, c = card(); flashing(t, c); (t / 'next-status').write_text('unhealthy: channel 0 runs at 9 fps, not 20\n')
    r = run(t, c, 'update', 'e30', '--apply')
    check('update: an image whose boot is not confirmed is reported and its journal closed as failed',
          r.returncode == 1 and 'channel 0 runs at 9 fps' in r.stderr and journals(t)[0]['phase'] == 'failed')

    s = Path(tempfile.mkdtemp(prefix='e30set-'))
    def rec(text):
        if text is None: (s / 'settings').unlink(missing_ok=True)
        else: (s / 'settings').write_text(text)
        return (settings_lines('image/rec/start-rec.sh', s, 'echo "keep=[$keep]"'),
                settings_lines('image/rec/start-events.sh', s, 'echo "space=[$space]"'))
    check('no settings file: recorders start exactly as before', rec(None) == ('keep=[--retention oldest]', 'space=[--reserve-mb 1280]'))
    check('retention off: the continuous recorder stops deleting', rec('clips=both\nretention=off\n') == ('keep=[]', 'space=[--reserve-mb 1280]'))
    check('events only: no continuous recorder, the event recorder frees space',
          rec('clips=events\nretention=oldest\n') == ('clips=events: no continuous recorder', 'space=[--retention oldest --reserve-mb 1536]'))
    check('events only without retention', rec('clips=events\nretention=off\n')[1] == 'space=[--reserve-mb 1536]')
    check('a malformed line is ignored', rec('clips=events; rm -rf /\nretention=off\n') == ('keep=[]', 'space=[--reserve-mb 1280]'))

    lines = ['2100000 /media/mmcblk0p1/Camera00/continue/202611/20261126/20261126210015.mp4',
             '4900000 /media/mmcblk0p1/Camera00/event/202611/20261126/20261126203416.mp4',
             '2100000 /media/mmcblk0p1/Camera00/continue/202611/20261125/20261125235945.mp4', 'junk line']
    w = lambda h, m: datetime(2026, 11, 26, h, m)
    got = e30ctl.clips_between(lines, w(20, 0), w(21, 30), None, set())
    check('footage: the window, both folders, oldest first', [x['name'] for x in got] == ['20261126203416.mp4', '20261126210015.mp4'])
    check('footage: folder and name filters', [x['name'] for x in e30ctl.clips_between(lines, w(20, 0), w(21, 30), 'events', set())] == ['20261126203416.mp4']
          and [x['name'] for x in e30ctl.clips_between(lines, w(0, 0), w(0, 1), None, {'20261125235945.mp4'})] == ['20261125235945.mp4'])

    kv = {'camera': 'e30', 'appfs': 'e30', 'uptime': '90061.2', 'started': '8.97 started: flight; sequence: uhd',
          'kpatch': 'patched', 'pid_e30_rtspd': '1', 'switch_rtsp': 'keep+once', 'switch_uhd': 'keep+once', 'switch_rec': 'keep+once',
          'rtsp_user': 'e30', 'enc0': '3840x2160 H265 20.00 500', 'enc1': '1920x1080 H264 20.00 200', 'fps_saved': '20',
          'card': '/dev/mmcblk0p1 60943316 18000000 42943316 30% /media/mmcblk0p1', 'rec_rec': '5', 'rec_events': '6',
          'settings': 'clips=both retention=oldest', 'sequence': 'uhd done,audio done,', 'homekit_sessions': '1', 'switch_audio': 'keep',
          'ai_eufy': '/system/e30/stub/ai_eufy', 'clock_offset_s': 0, 'mem_kb': '45000', 'load': '3.1'}
    leak = subprocess.run([sys.executable, '-c', 'import importlib.util,sys; s=importlib.util.spec_from_file_location("c",sys.argv[1]); '
                           'c=importlib.util.module_from_spec(s); s.loader.exec_module(c); print(repr(c.remote({}, "cat")))', str(REPO / 'tools/e30ctl.py')],
                          input=b'piped-password\n', capture_output=True, env={**os.environ, 'E30CTL_LOCAL': '1'})
    check('commands on the camera never read our stdin, which --password-stdin needs', leak.stdout.strip() == b"''")
    check('status says when the audio load is waiting for a HomeKit live view to close',
          'Audio: stock until the HomeKit live view closes' in e30ctl.render_status({**kv, 'sequence': 'uhd done,waiting for the HomeKit live view to close,rec done,'})
          and 'Audio: AAC-LC' in e30ctl.render_status({**kv, 'sequence': 'uhd done,waiting for the HomeKit live view to close,rec done,audio done,'}))
    fresh = {'appfs': 'stock', 'settings': '', **{'switch_' + n: '' for n in e30ctl.SWITCHES}}
    check('a fresh stock camera carries the defaults into its first update, not everything off',
          e30ctl.saved(fresh) == e30ctl.DEFAULTS and e30ctl.saved({**fresh, 'switch_rec': 'keep'})['patch'] == 'off')
    text = e30ctl.render_status(kv)
    v2 = e30ctl.render_status({**kv, 'layout': 'v2', 'in_data': 'yes', 'health': 'refused: three boots in a row were not confirmed',
                               'settings': 'fps=20 rec=on clips=both retention=oldest updater=blocked'})
    check('status text, new layout', all(x in v2 for x in ('Boot health: refused: three boots', 'profile e30 retry --apply', 'settings in /data/e30',
                                                          'updater blocked from the next reboot', '(steady20)')))
    blk = lambda **x: e30ctl.render_status({**kv, 'layout': 'v2', 'settings': x.pop('settings', ''), **x})
    check('status reads the blocks in RAM as well as the saved ones',
          'updater blocked now but not saved, so a restart lets it run' in blk(updater_now='blocked')
          and 'Eufy updater and cloud: updater blocked; cloud names blocked\n' in blk(updater_now='blocked', cloud_now='blocked',
                                                                                    settings='updater=blocked cloud=blocked')
          and 'not blocked on the camera' in blk(updater_now='allowed', cloud_now='allowed'))
    check('status text', all(x in text for x in ('Up: 25:01:01', 'at 8.97 s', '20.0 fps', '(steady20)', 'stand-in', 'same second',
                                                  'plain MP4, continuous and events', '41.0 GiB free',
                                                  'disarmed after an unhealthy boot: audio')))
    print('ALL PASS' if ok else 'SOME FAILED')
    return 0 if ok else 1


if __name__ == '__main__':
    sys.exit(main())
