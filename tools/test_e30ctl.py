"""Mac test for e30ctl against a made-up card, and for the recorders' reading of e30/settings.

    test_e30ctl.py

E30CTL_LOCAL runs e30ctl's camera scripts with this Mac's sh, and E30CTL_CARD points
them at a temporary card folder. Nothing here talks to the camera.
"""
import struct, fcntl, hashlib, importlib.util, json, os, shutil, stat, subprocess, sys, tempfile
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


# The camera's busybox has no cut, head, uniq, tee or expr: its scripts here fail if they use one.
_missing_tools = tempfile.TemporaryDirectory()
NOT_ON_CAMERA = Path(_missing_tools.name)
for _n in ('cut', 'head', 'uniq', 'tee', 'expr'):
    (NOT_ON_CAMERA / _n).write_text(f'#!/bin/sh\necho "{_n}: not on the camera" >&2; exit 127\n'); (NOT_ON_CAMERA / _n).chmod(0o755)


def run(t, c, *args, stdin='', overrides=None):
    env = dict(os.environ, PATH=f"{NOT_ON_CAMERA}:{os.environ['PATH']}", E30CTL_LOCAL='1', E30CTL_CARD=str(c), E30CTL_NV=str(t / 'nv'), E30CTL_APP=str(t / 'app'),
               E30CTL_UPTIME=str(t / 'uptime'), E30CTL_TEST_APPS=hashlib.md5(b'a known app').hexdigest(),
               E30CTL_SYS=str(t / 'sys'), E30CTL_DATA=str(t / 'data'), E30CTL_RUN=str(t / 'run'), E30CTL_FLASH=str(t / 'flash.sh'),
               E30CTL_IMAGE=str(t / 'image.bin'), E30CTL_MTD3=str(t / 'mtd3'), E30CTL_BOOT_ID=str(t / 'boot_id'), E30CTL_UPDATES=str(t / 'updates'),
               E30CTL_TMP=str(t), E30_BACKUP=str(t / 'backup'), E30CTL_POLL_S='0.05')
    return subprocess.run([sys.executable, os.environ.get('E30CTL_TEST_CLI', str(t / 'tools/e30ctl.py' if (t / 'tools').exists() else REPO / 'tools/e30ctl.py')), '--config-dir', str(t / 'config'), *args],      # E30CTL_TEST_CLI: a deliberately broken copy
                          input=stdin, capture_output=True, text=True, env={**env, **(overrides or {})})


def image_layout(t):
    """Makes the made-up camera look like one whose image carries its own programs."""
    (t / 'sys').mkdir(exist_ok=True); (t / 'sys/manifest.md5').touch(); (t / 'run').mkdir(exist_ok=True); (t / 'run/status').write_text('confirmed\n')


def flashing(t, c):
    """A stand-in for tools/flash_appfs.sh: --write puts the image on the made-up partition and 'restarts' the camera."""
    (t / 'image.bin').write_bytes(b'new image ' * 800 + bytes(192)); (t / 'mtd3').write_bytes(b'old image ' * 800 + bytes(192)); (t / 'boot_id').write_text('boot-1\n')
    # Give the copied CLI a synthetic pinned vendor image.
    backup = t / 'backup'; backup.mkdir(); scripts = t / 'tools'; scripts.mkdir()
    squash = b'hsqs' + bytes(36) + struct.pack('<Q', 3000) + bytes(4048)
    (backup / 'mtd3-appfs.bin').write_bytes(squash + bytes(18415616 - len(squash)))
    (backup / 'mtd8-rec_data.bin').write_bytes(bytes.fromhex('ababababcdcdcdcd') + bytes(65528))
    import build_appfs
    (scripts / 'build_appfs.py').write_text((REPO / 'tools/build_appfs.py').read_text().replace(build_appfs.VENDOR_SHA256, hashlib.sha256(squash).hexdigest()))
    shutil.copyfile(REPO / 'tools/e30ctl.py', scripts / 'e30ctl.py')
    (t / 'flash.sh').write_text(f'''#!/bin/sh
echo "$1" >> "{t}/flash-calls"
if [ "$1" = check ]; then
    [ -f "{t}/preflight-fails" ] && {{ echo "bad card" >&2; exit 1; }}
    echo "dry run: all checks passed"; exit 0
fi
[ -f "{t}/flash-fails" ] && {{ echo "stopped before writing" > "flash-$7.log"; exit 1; }}
cp "{c}/settings" "{t}/settings-at-flash" 2>/dev/null
[ -f "{t}/flash-lies" ] || cp image.bin "{t}/mtd3"
mkdir -p "{t}/sys" "{t}/run"; : > "{t}/sys/manifest.md5"; cat "{t}/next-status" > "{t}/run/status"
rm "{t}/e30-flash.lock/owner"; rmdir "{t}/e30-flash.lock"
echo boot-2 > "{t}/boot_id"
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


def sd_checks(check):
    # Exercise the privileged script on a virtual disk. Every device command is replaced.
    with tempfile.TemporaryDirectory(prefix='card with spaces ') as folder:
        root = Path(folder); (root / 'tools').mkdir()
        for d in ('image/ssh', 'sdcard', 'state/ssh', 'state/build', 'bin'): (root / d).mkdir(parents=True)
        for f in ('sdcard/tcpdump', 'image/ssh/start-ssh.sh', 'state/ssh/id_ed25519.pub', 'state/ssh/ssh_host_ed25519_key',
                  'state/build/dropbearmulti'): (root / f).write_text(f)
        def stub(name, script):
            path = root / 'bin' / name; path.write_text(script); path.chmod(0o755)
        stub('diskutil', f'#!{sys.executable}\n' + """
import os, plistlib, sys
bad = os.environ.get('FAULT')
if sys.argv[1] == 'list':
    x = {'AllDisksAndPartitions': [] if bad == 'virtual' else [{'DeviceIdentifier': 'disk7', 'Size': 123,
         'Partitions': [{'DeviceIdentifier': 'disk7s1', 'Content': 'EFI' if bad == 'layout' else 'Linux'}]}]}
elif sys.argv[-1] == 'disk7':
    x = {'DeviceIdentifier': 'disk7', 'Internal': bad == 'internal'}
else: x = {'DeviceIdentifier': 'disk7s1', 'ParentWholeDisk': 'disk7'}
sys.stdout.buffer.write(plistlib.dumps(x))
""")
        stub('ioreg', f'#!{sys.executable}\n' + """
import os, plistlib, sys
from pathlib import Path
n = Path(os.environ['COUNT']); second = n.exists(); n.touch()
sys.stdout.buffer.write(plistlib.dumps([{'BSD Name': name, 'IORegistryEntryID': i + int(second and os.environ['FAULT'] == 'swap')}
                                        for i, name in enumerate(('disk7', 'disk7s1'), 1)]))
""")
        stub('e2fsck', '#!/bin/sh\ntouch "$FSCK"\n')
        stub('sync', '#!/bin/sh\nexit 0\n')
        stub('debugfs', f'#!{sys.executable}\n' + """
import os, shlex, sys
from pathlib import Path
fault = os.environ['FAULT']
if sys.argv[1] == '-w':
    for line in Path('cmds').read_text().splitlines():
        cmd, *args = shlex.split(line)
        if cmd == 'write':
            src, dst = args
            if fault == 'marker' and src == 'empty': continue
            Path('card-' + Path(dst).name).write_bytes(b'wrong' if fault == 'bytes' and src == 'tcpdump' else Path(src).read_bytes())
        if cmd == 'sif': Path('mode-' + Path(args[0]).name).write_text(args[-1][-4:])
else:
    cmd, dst, *args = sys.argv[2].split(); name = Path(dst).name; data = Path('card-' + name)
    if cmd == 'stat' and data.exists():
        mode = '0777' if fault == 'mode' else Path('mode-' + name).read_text()
        print('Type: regular    Mode:  ' + mode + '   Flags: 0x0')
    if cmd == 'dump' and data.exists(): Path(args[0]).write_bytes(data.read_bytes())
""")
        script = (REPO / 'tools/sd_update.sh').read_text()
        script = script.replace('/opt/homebrew/opt/e2fsprogs/sbin', '"$BIN"').replace('state=$home/.local/state/eufy-e30', 'state="$STATE"')
        script = script.replace('>/dev/tty', '>&2').replace('</dev/tty', '').replace(
            'c1c17ff2e07e59ba431a21bf07d679691f67aab1050a3c867fdc582c920d63bf', hashlib.sha256(b'state/build/dropbearmulti').hexdigest())
        copy = root / 'tools/sd_update.sh'; copy.write_text(script)
        for fault in ('internal', 'virtual', 'layout', 'swap', 'bytes', 'mode', 'marker', 'ok'):
            fsck = root / 'fsck'; count = root / 'count'; fsck.unlink(missing_ok=True); count.unlink(missing_ok=True)
            env = dict(os.environ, PATH=str(root / 'bin') + ':' + os.environ['PATH'], BIN=str(root / 'bin'), STATE=str(root / 'state'),
                       FSCK=str(fsck), COUNT=str(count), FAULT=fault)
            r = subprocess.run(['sh', copy, '/dev/disk7s1', '--factory'], input='/dev/disk7s1\n', text=True, capture_output=True, env=env)
            check('SD writer ' + fault, (r.returncode == 0) == (fault == 'ok') and fsck.exists() == (fault in ('bytes', 'mode', 'marker', 'ok')))


def setup_trial():
    """Print a stand-alone BusyBox trial using the CLI's settings replacement."""
    old = 'extension=keep\nhomekit=stock\n'
    new = e30ctl.setup_replacement(old, {'homekit': '4k'})
    return f'''#!/bin/sh
set -eu
umask 077
cd /tmp
w=$(mktemp -d ./e30-setup.XXXXXX)
trap 'rm -rf "$w"' EXIT
C=$w/card; D=$w/data; S=$w/image
mkdir "$C" "$S"; : > "$S/manifest.md5"
printf '%s' '{old}' > "$C/settings"
printf '%s' '{new}' > "$w/expected"
echo 'fixture:dummy' > "$C/rtsp-credentials"
sync() {{ :; }}
( {e30ctl.setup_write_script(old)} ) < "$w/expected"
cmp "$D/settings" "$w/expected"
cmp "$C/rtsp-credentials" "$D/rtsp-credentials"
if ( {e30ctl.setup_write_script(old)} ) < /dev/null; then exit 1; fi
cmp "$D/settings" "$w/expected"
echo 'PASS RAM settings replacement and stale snapshot refusal'
'''


def setup_checks(check):
    from unittest.mock import patch
    t, c = card()
    try:
        def cli(*args, **kwargs):
            return run(t, c, 'setup', 'e30', *args, **kwargs)
        image_layout(t)
        sysdir = t / 'sys'
        for file in ('start-rec.sh', 'start-events.sh', 'start-rtsp.sh', 'updater/patches.txt', 'uhd/uhd.sh', 'cloud.sh'):
            path = sysdir / file
            path.parent.mkdir(exist_ok=True)
            path.touch()
        (sysdir / 'bin').mkdir(exist_ok=True); (sysdir / 'bin/e30_onvif').touch(); (sysdir / 'bin/e30_onvif').chmod(0o755)   # ONVIF offered too
        data = t / 'data'
        settings = data / 'settings'
        r = cli('homekit=4k', '--apply')
        check('setup hides and refuses features missing on an older image',
              r.returncode and 'unsupported' in r.stderr and 'homekit' not in r.stdout and not data.exists())

        (sysdir / 'hk3').mkdir()
        for file in ('hk3.so', 'hk3tx', 'prepare.sh'): (sysdir / 'hk3' / file).touch()
        check('setup detects older HomeKit without a Talk setting', 'talk' not in cli('--non-interactive').stdout)
        shutil.copyfile(REPO / 'image/hk3/prepare.sh', sysdir / 'hk3/prepare.sh')
        r = cli('--non-interactive')
        check('setup shows defaults with stock HomeKit, Talk on and unknown observations',
              r.returncode == 0 and all(x in r.stdout.split() for x in ('stock', 'on', 'unknown', 'plain', 'both', 'oldest', 'allowed')))
        proc = t / 'proc'; proc.mkdir()
        (proc / 'mounts').write_text('tmpfs /etc/hosts tmpfs rw 0 0\n')
        (proc / '11').mkdir(); (proc / '11/maps').write_text('/run/e30-hk3/hk3.so\n')
        (proc / '12').mkdir(); (proc / '12/exe').symlink_to('/run/e30-events/e30_rec')
        (proc / '12/cmdline').write_bytes(b'e30_rec\0--retention\0oldest\0--reserve-mb\0' + b'1536\0')
        (t / 'hk3-talk-play').touch()
        binpath = t / 'probes'; binpath.mkdir()
        for cmd, body in [('pidof', 'case "$1" in homekit) echo 11;; e30_rec) echo 12;; e30_rtspd|baize_eufy) echo 13;; *) exit 1;; esac'),
                          ('impdbg', 'echo "CHANNEL 0 START H265 Fps:19.97,Bitrate:500"')]:
            (binpath / cmd).write_text('#!/bin/sh\n' + body + '\n'); (binpath / cmd).chmod(0o755)
        (sysdir / 'patch').mkdir()
        (sysdir / 'patch/patch.sh').write_text('[ "$1" = --verify ]\n')
        env = {'E30CTL_PROC': str(proc), 'PATH': str(binpath) + ':' + os.environ['PATH']}
        def visible():
            output = cli('--non-interactive', overrides=env)
            return {line.split()[0]: line.split()[-1] for line in output.stdout.splitlines() if line}
        now = visible()
        check('setup separates running 4K, Talk, RTSP, recorders, retention, measured fps and active blocks from defaults',
              all(now.get(k) == v for k, v in dict(homekit='4k', talk='on', rtsp='on', recording='plain',
                  clips='events', retention='oldest', fps='19.97', updater='blocked', cloud='blocked').items()))
        (proc / '11/maps').write_text('/system/bin/homekit\n')
        check('setup recognizes the running stock HomeKit and inactive 4K Talk', visible()['talk'] == 'inactive')
        (sysdir / 'patch/patch.sh').write_text('exit 1\n')
        check('an updater that is simply allowed shows as allowed', visible()['updater'] == 'allowed')
        (c / 'settings').write_text('updater=blocked\n')
        check('...and a saved block that does not verify shows as unverified', visible()['updater'] == 'unverified')
        (sysdir / 'patch/patch.sh').write_text('[ "$1" = --verify ]\n')
        old = '# preserve\nfuture_setting=a value\nflight=on\n'
        (c / 'settings').write_text(old)
        args = ('homekit=4k', 'talk=off', 'rtsp=off', 'clips=continuous', 'retention=off', 'fps=15', 'updater=blocked', 'cloud=blocked')
        r = cli(*args)
        check('setup previews every changed key including the event switch and warns before 4K',
              r.returncode == 0 and all(x in r.stdout for x in ('events: on -> off', 'clip history', 'Add --apply',
                  *(x.split('=')[0] + ':' for x in args))) and not data.exists())
        for choices in [('recording=native', 'clips=events'), ('fps=15', 'fps=20'), ('talk=yes',), ('password=secret-example',)]:
            r = cli(*choices, '--apply')
            check('invalid setup choices leave settings alone', r.returncode and not data.exists() and 'secret-example' not in r.stdout + r.stderr)
        def offered():            # the choices this fixture's image supports, in the order setup asks them
            return list(dict.fromkeys(l.split()[0] for l in cli(stdin='').stdout.splitlines() if l.split() and l.split()[0] in e30ctl.SETUP_FEATURES))
        answers = [''] * len(offered())
        answers[offered().index('homekit')] = '4k'
        for answer in ('', '\n'.join(answers) + '\n', '\n'.join(answers + ['no']) + '\n'):
            r = cli('--apply', stdin=answer)
            check('interactive setup cancellation leaves settings alone', 'cancelled' in r.stdout + r.stderr and not data.exists())

        # A failed first copy must keep the original settings and credential active.
        (binpath / 'cp').write_text('#!/bin/sh\nexit 1\n'); (binpath / 'cp').chmod(0o755)
        r = cli(*args, '--apply', overrides=env)
        check('failed seed never publishes incomplete state', r.returncode and not data.exists()
              and not list(t.glob('data.init.*')) and (c / 'settings').read_text() == old)
        (binpath / 'cp').unlink()
        r = cli(*args, '--apply')
        check('setup saves selected keys together, seeds credentials, and offers one separate reboot',
              r.returncode == 0 and r.stdout.count('./e30ctl reboot e30 --apply') == 1 and
              settings.read_text() == old + ''.join(x + '\n' for x in args) + 'events=off\n' and
              (data / 'rtsp-credentials').read_bytes() == (c / 'rtsp-credentials').read_bytes())
        stamp = settings.stat().st_ino
        r = cli(*args, '--apply')
        check('setup reads saved 4K, repeat apply does not replace settings or offer reboot',
              r.returncode == 0 and 'No changes' in r.stdout and 'reboot' not in r.stdout and settings.stat().st_ino == stamp)
        check('setup selects native with both recorder switches off', cli('recording=native', '--apply').returncode == 0
              and all(x in settings.read_text() for x in ('rec=off', 'events=off')))
        r = cli('onvif=on')
        check('setup previews ONVIF without saving it', r.returncode == 0 and 'onvif: off -> on' in r.stdout and 'onvif=on' not in settings.read_text())
        kept = (data / 'rtsp-credentials').read_bytes(); (data / 'rtsp-credentials').write_bytes(b'')
        r = cli('onvif=on', '--apply')
        check('setup refuses ONVIF with no RTSP credential saved', r.returncode and 'Set RTSP credentials' in r.stderr and 'onvif=on' not in settings.read_text())
        r = cli('onvif=on', 'password=rotate', '--apply')
        check('setup takes ONVIF with a password made in the same run', r.returncode == 0 and 'onvif=on\n' in settings.read_text()
              and (data / 'rtsp-credentials').stat().st_size > 0)
        check('...and off again, for the next case', cli('onvif=off', '--apply').returncode == 0 and 'onvif=off\n' in settings.read_text())
        (data / 'rtsp-credentials').write_bytes(kept)
        r = cli('onvif=on', '--apply')
        check('setup saves ONVIF on with a credential', r.returncode == 0 and 'onvif=on\n' in settings.read_text())
        check('...and off again', cli('onvif=off', '--apply').returncode == 0 and 'onvif=off\n' in settings.read_text())
        r = cli('recording=plain', 'clips=events', 'password=rotate', '--apply')
        cred = (data / 'rtsp-credentials').read_text().strip()
        check('setup plain events and explicit password rotation preserve unrelated settings and redact credentials',
              r.returncode == 0 and 'events=on' in settings.read_text() and cred != 'e30:oldpassword123'
              and cred.split(':')[1] not in r.stdout + r.stderr and 'oldpassword123' not in r.stdout + r.stderr)
        # A failed sync after mv models a lost acknowledgement. The retry must only inspect.
        bindir = t / 'bin'; bindir.mkdir()
        (bindir / 'sync').write_text('#!/bin/sh\nexit 1\n'); (bindir / 'sync').chmod(0o755)
        r = cli('talk=on', '--apply', overrides={'PATH': str(bindir) + ':' + os.environ['PATH']})
        check('uncertain save prompts readback, repeat is a no-op',
              r.returncode and 'confirm the save' in r.stderr and 'No changes' in cli('talk=on', '--apply').stdout)
        answers = [''] * len(offered())
        answers[offered().index('fps')] = '20'
        r = cli('--apply', stdin='\n'.join(answers + ['yes']) + '\n')
        check('interactive setup saves only after yes', r.returncode == 0 and 'fps=20' in settings.read_text())
        before = settings.read_bytes()
        r = cli('password=rotate')
        check('rotation preview preserves both files and hides credentials', r.returncode == 0
              and 'rotate now' in r.stdout and cred.split(':')[1] not in r.stdout + r.stderr
              and before == settings.read_bytes() and (data / 'rtsp-credentials').read_text().strip() == cred)
        (data / 'rtsp-credentials.new').mkdir()
        r = cli('talk=off', 'password=rotate', '--apply')
        check('failed rotation after settings reports the completed save and preserves credentials',
              r.returncode and 'Boot settings were saved' in r.stderr and 'talk=off' in settings.read_text()
              and (data / 'rtsp-credentials').read_text().strip() == cred)
        before = settings.read_bytes()
        with open(t / 'config/lock', 'w') as held:
            fcntl.flock(held, fcntl.LOCK_EX)
            check('setup apply shares the host lock', 'Another e30ctl' in cli('talk=off', '--apply').stderr)
        (t / 'nv').write_bytes(b'T8417OTHER0000002\x00')
        check('setup preview and save refuse a different camera',
              all('first seen' in cli('talk=off', *flags).stderr for flags in ([], ['--apply'])) and settings.read_bytes() == before)

        # Exercise the exact RAM trial shell on this Mac, inside the test directory.
        trial = setup_trial().replace('cd /tmp\n', 'cd "' + str(t) + '"\n')
        r = subprocess.run(['sh'], input=trial, text=True, capture_output=True)
        check('RAM trial preserves fixture credentials and refuses a stale snapshot', r.returncode == 0 and 'PASS' in r.stdout)
        with patch.object(e30ctl, 'remote', side_effect=['old-id', '', 'boot=new-id\nup=31\nstarted=yes']), \
             patch.object(e30ctl.time, 'sleep'), patch.object(e30ctl, 'clock_offset', return_value=0):
            check('separately approved reboot reports the observed new boot', 'new boot new-id' in
                  e30ctl.reboot({}, e30ctl.argparse.Namespace(apply=True, camera='fixture')))
    finally:
        shutil.rmtree(t)


def main():
    ok = True
    def check(name, cond):
        nonlocal ok
        ok &= bool(cond); print(('PASS ' if cond else 'FAIL ') + name)

    setup_checks(check)
    if sys.argv[1:] == ['--setup-only']: return 0 if ok else 1
    sd_checks(check)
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
    (c / 'rtsp-credentials.new').mkdir()
    r = run(t, c, 'rtsp', 'e30', 'rotate', '--apply')
    check('a persistence failure stops rotation', r.returncode != 0 and cred.read_text() == 'e30:new-password_123\n')
    (c / 'rtsp-credentials.new').rmdir()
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

    r = run(t, c, 'homekit', 'e30')
    check('homekit: stock is the default, saved and running', 'stock now (hk3tx stopped); saved for the next boot: stock' in r.stdout)
    r = run(t, c, 'homekit', 'e30', '4k')
    check('homekit: a preview explains the first re-add and saves nothing', 'added again' in r.stdout and 'Add --apply' in r.stdout
          and 'homekit=stock' in rd(d / 'settings'))
    run(t, c, 'homekit', 'e30', '4k', '--apply')
    check('homekit: 4k is saved and the other settings kept', 'homekit=4k\n' in rd(d / 'settings') and 'updater=blocked\n' in rd(d / 'settings')
          and 'saved for the next boot: 4k' in run(t, c, 'homekit', 'e30').stdout
          and 'already saved as 4k' in run(t, c, 'homekit', 'e30', '4k', '--apply').stdout)
    run(t, c, 'homekit', 'e30', 'stock', '--apply')
    check('homekit: stock puts it back', 'homekit=stock\n' in rd(d / 'settings'))
    check('talk: on is the default', 'saved for the next boot: on' in run(t, c, 'talk', 'e30').stdout)
    r = run(t, c, 'talk', 'e30', 'off')
    check('talk: a preview saves nothing', 'Add --apply' in r.stdout and 'talk=off' not in rd(d / 'settings'))
    run(t, c, 'talk', 'e30', 'off', '--apply')
    check('talk: off is saved and the other settings kept', 'talk=off\n' in rd(d / 'settings') and 'updater=blocked\n' in rd(d / 'settings')
          and 'already saved as off' in run(t, c, 'talk', 'e30', 'off', '--apply').stdout)
    run(t, c, 'talk', 'e30', 'on', '--apply')
    check('talk: on puts it back', 'talk=on\n' in rd(d / 'settings'))
    r = run(t3, c3, 'homekit', 'e30', '4k', '--apply')
    check('homekit: refused on an image without its own programs', r.returncode == 1 and 'e30ctl update' in r.stderr and not (t3 / 'data').exists())

    # Use the normal SSH argument builder with two enrollments and an inherited stale host.
    t, c = card(); flashing(t, c); (t / 'config').mkdir()
    selected = {'host': 'selected.example', 'port': 2424, 'key': str(t / 'key with spaces'), 'known_hosts': str(t / 'hosts')}
    (t / 'config/cameras.json').write_text(json.dumps({'kitchen': selected, 'e30': dict(selected, host='other.example')}))
    ssh = t / 'ssh'; ssh.write_text(f'#!{sys.executable}\n' + """
import json, os, sys
from pathlib import Path
with Path(os.environ['SSH_CALLS']).open('a') as f: print(json.dumps(sys.argv[1:-1]), file=f)
os.execl('/bin/sh', 'sh', '-c', sys.argv[-1].split('; ', 1)[1])
"""); ssh.chmod(0o755)
    cli = t / 'tools/e30ctl.py'; cli.write_text(cli.read_text().replace(next(iter(e30ctl.APPS)), hashlib.md5(b'a known app').hexdigest()))
    env = dict(PATH=str(t) + ':' + os.environ['PATH'], E30CTL_LOCAL='', E30_HOST='stale.example', SSH_CALLS=str(t / 'calls'), HOME=str(t))
    # Swap the image on disk during preflight. The dispatch must keep the approved bytes.
    helper = t / 'flash.sh'; helper.write_text(helper.read_text().replace('echo "dry run:', 'echo replaced > "$E30CTL_IMAGE"; echo "dry run:'))
    approved = (t / 'image.bin').read_bytes()
    r = run(t, c, 'update', 'kitchen', '--apply', '--expect-md5', hashlib.md5(approved).hexdigest(), overrides=env)
    calls = [json.loads(line) for line in (t / 'calls').read_text().splitlines()]
    check('staging, dispatch and read-back use the selected SSH enrollment', r.returncode == 0 and all(
          call[-1] == 'root@' + selected['host'] and call[call.index('-p')+1] == '2424' and call[call.index('-i')+1] == selected['key']
          and 'UserKnownHostsFile=' + selected['known_hosts'] in call for call in calls))
    check('a rebuild during preflight cannot change the approved bytes', (t / 'mtd3').read_bytes() == approved and (t / 'image.bin').read_bytes() != approved)
    cache = t / '.local/state/eufy-e30/rtsp-credentials'; cache.parent.mkdir(parents=True); cache.write_text('old credential')
    (t / 'data/rtsp-credentials.new').mkdir()
    r = run(t, c, 'rtsp', 'kitchen', 'rotate', '--apply', overrides=env)
    check('failed rotation preserves the Mac credential', r.returncode != 0 and cache.read_text() == 'old credential')
    for name in ('sdcard/tcpdump', 'image/ssh/start-ssh.sh', 'key with spaces.pub',
                 '.local/state/eufy-e30/build/dropbearmulti', '.local/state/eufy-e30/ssh/ssh_host_ed25519_key'):
        src = t / name; src.parent.mkdir(parents=True, exist_ok=True); src.write_text(name)
    for name, src in [('start-ssh.sh', 'image/ssh/start-ssh.sh'), ('dropbearmulti', '.local/state/eufy-e30/build/dropbearmulti'),
                      ('authorized_keys', 'key with spaces.pub'), ('ssh_host_ed25519_key', '.local/state/eufy-e30/ssh/ssh_host_ed25519_key'),
                      ('../tcpdump', 'sdcard/tcpdump')]:
        shutil.copyfile(t / src, c / name); (c / name).chmod(0o755)
    with (t / 'mtd3').open('ab') as f: f.truncate(18415616)
    (t / 'enable_tcpdump').touch()
    r = run(t, c, 'update', 'kitchen', '--stock', overrides=env)
    check('stock preflight accepts the verified card hook and keys', r.returncode == 0)
    (c / 'authorized_keys').write_text('wrong key')
    r = run(t, c, 'update', 'kitchen', '--stock', '--apply', overrides=env)
    check('stock restore refuses an unusable SSH key on the card, and says why',
          r.returncode != 0 and flash_calls(t).count('write') == 1 and 'no way back in' in r.stderr)
    (t / 'data').rename(t / 'previous-data'); (t / 'mtd3').write_bytes(bytes(len(approved))); (t / 'image.bin').write_bytes(approved)
    helper.write_text(helper.read_text().replace('echo replaced', 'echo T8417OTHER0000002 > "$E30CTL_NV"; echo replaced'))
    r = run(t, c, 'update', 'kitchen', '--apply', overrides=env)
    check('identity changing after preflight stops dispatch', r.returncode != 0 and flash_calls(t).count('write') == 1)

    # update: the journal, the checks on the new boot, and never replaying a flash whose outcome is unknown
    t, c = card(); flashing(t, c)
    r = run(t, c, 'update', 'e30', '--apply', '--expect-md5', '0' * 32)
    check('unapproved bytes never stage or change settings', r.returncode != 0 and not (c / 'flash').exists() and not (c / 'settings').exists())
    stock = t / 'backup/mtd3-appfs.bin'; good = stock.read_bytes()
    for bad in (good[:-1], good[:512] + b'x' + good[513:]):
        stock.write_bytes(bad); r = run(t, c, 'update', 'e30', '--stock')
        check('invalid rollback refused before staging', r.returncode != 0 and not (c / 'flash').exists())
    stock.write_bytes(good); (t / 'preflight-fails').touch()
    r = run(t, c, 'update', 'e30')
    check('failed preflight propagates stderr and exit status', r.returncode != 0 and 'bad card' in r.stderr and not journals(t))
    (t / 'preflight-fails').unlink(); (t / 'flash-calls').unlink()
    r = run(t, c, 'update', 'e30')
    check('update preview is the flash script\'s dry run; no journal', 'dry run: all checks passed' in r.stdout and 'Add --apply' in r.stdout
          and flash_calls(t) == ['check'] and journals(t) == [])
    r = run(t, c, 'update', 'e30', '--apply')
    j = journals(t)
    check('update: flashes once, reads the image back on a new boot, and closes the journal as verified',
          r.returncode == 0 and flash_calls(t)[-1] == 'write' and len(j) == 1 and j[0]['phase'] == 'verified' and j[0]['boot_before'] == 'boot-1'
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
    n = len(flash_calls(t)); before = journals(t)
    for flags in ([], ['--apply']):
        r = run(t, c, 'update', 'e30', *flags)
        check('active writer blocks update ' + str(flags), r.returncode != 0 and 'still running on the camera' in r.stderr
              and journals(t) == before and len(flash_calls(t)) == n)
    (t / 'e30-flash.lock/owner').unlink(); (t / 'e30-flash.lock').rmdir()
    op_log = c / f'flash/flash-{before[0]["operation"]}.log'; op_log.write_text('waiting for reboot')
    r = run(t, c, 'update', 'e30', '--apply')
    check('the original boot cannot verify a dispatched image', r.returncode != 0 and journals(t) == before)
    # Reusing a name in another config directory must not reconcile this camera's journal.
    old_nv = (t / 'nv').read_bytes(); (t / 'config').rename(t / 'old-config')
    (t / 'nv').write_text('T8417OTHER0000002'); (t / 'boot_id').write_text('other-boot')
    r = run(t, c, 'update', 'e30', '--apply')
    check('a different enrollment cannot close this journal', r.returncode != 0 and 'another camera' in r.stderr and journals(t) == before)
    (t / 'nv').write_bytes(old_nv); (t / 'config').rename(t / 'other-config'); (t / 'old-config').rename(t / 'config')
    (t / 'boot_id').write_text('boot-2'); (t / 'mtd3').write_bytes(b'short')
    r = run(t, c, 'update', 'e30')
    check('a partial partition keeps the journal open', r.returncode != 0 and journals(t) == before)

    (t / 'boot_id').write_text('boot-1'); op_log.write_text('stopped before writing')
    r = run(t, c, 'update', 'e30')
    check('a definite pre-write failure is closed using its own log', r.returncode != 0 and journals(t)[0]['phase'] == 'failed')

    t, c = card(); flashing(t, c); image_layout(t); (t / 'mtd3').write_bytes((t / 'image.bin').read_bytes()); (t / 'boot_id').write_text('boot-2\n')
    (t / 'updates').mkdir(); (t / 'updates/20261127T080000-e30.json').write_text(json.dumps({'camera': 'e30', 'image': 'image.bin', 'image_bytes': 8192,
        'image_md5': hashlib.md5((t / 'image.bin').read_bytes()).hexdigest(), 'stock': False, 'boot_before': 'boot-1', 'phase': 'dispatching', 'reached': 'dispatching'}))
    (t / 'image.bin').unlink()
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
    left = 'patch=off uhd=off audio=off rtsp=off rec=off events=off flight=off jflush=off fps=15 clips=both retention=oldest updater=allowed cloud=allowed'
    check('so does one back on stock whose card still has an earlier install\'s settings file, with no switch files',
          e30ctl.saved({**fresh, 'settings': left}) == e30ctl.DEFAULTS
          and e30ctl.saved({**fresh, 'settings': 'clips=events retention=off', 'switch_rec': 'keep'})['clips'] == 'events')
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

    # reboot --apply against a stand-in camera whose boot ID changes (its message broke in the review of 7 December)
    from unittest import mock
    import argparse
    replies = iter(['old-boot-0000\n', '', 'boot=new-boot-1234\nup=41.5\nstarted=19:29:40\n'])
    with mock.patch.object(e30ctl, 'remote', lambda cam, cmd, **k: next(replies)), \
         mock.patch.object(e30ctl, 'clock_offset', lambda cam: 0), mock.patch.object(e30ctl.time, 'sleep', lambda s: None):
        try: said = e30ctl.reboot({}, argparse.Namespace(camera='e30', apply=True, json=False))
        except Exception as x: said = repr(x)
    check('reboot --apply reports the new boot, its uptime and the clock',
          'e30 rebooted: new boot new-boot, up 42 s.' in said and 'Streaming startup: 19:29:40' in said and 'same second' in said)
    print('ALL PASS' if ok else 'SOME FAILED')
    return 0 if ok else 1


if __name__ == '__main__':
    if sys.argv[1:] == ['--print-setup-trial']:
        print(setup_trial(), end=''); sys.exit(0)
    with tempfile.TemporaryDirectory(prefix='e30-tests-') as work:
        tempfile.tempdir = work
        sys.exit(main())
