"""Mac test for the guided install (tools/e30_install.py) against a made-up camera, card and Mac.

    test_install.py

E30_INSTALL_FAKE swaps every command the install runs (the builds, sudo and the card,
diskutil, the USB shell, e30ctl) for one stand-in script that keeps the made-up world in
a JSON file and logs each call. Nothing here touches a disk, the camera or sudo.
"""
import hashlib, json, os, struct, subprocess, sys, tempfile
from pathlib import Path
from unittest import mock

REPO = Path(__file__).resolve().parent.parent
SQUASH = b'hsqs' + bytes(36) + struct.pack('<Q', 5000) + b'stock appfs' * 900       # rounds up to 8192 used bytes
STOCK = hashlib.sha256(SQUASH[:8192]).hexdigest()
BACKUP = ['', 'disk4', '']
HOOK = ['yes', 'yes', 'yes', 'yes', '', '10.0.0.23']
SETTINGS = ['yes'] * 4
ANSWERS = BACKUP + HOOK + ['yes', 'yes'] + SETTINGS + ['', 'no']
APPLY = 'e30ctl update e30 --apply --expect-md5 ' + hashlib.md5(b'image ' * 100).hexdigest()

FAKE = r'''
import json, os, plistlib, sys, time, hashlib
from pathlib import Path
here = Path(__file__).parent; name = Path(sys.argv[0]).name; args = sys.argv[1:]
W = json.loads((here / 'world.json').read_text()); S = Path(os.environ['E30_INSTALL_STATE'])
with open(here / 'calls.log', 'a') as f: f.write(' '.join([name] + args) + '\n')
def save(): (here / 'world.json').write_text(json.dumps(W))
def out(x): sys.stdout.write(x if isinstance(x, str) else x.decode()); sys.stdout.flush()
def body(n):
    return {3: bytes.fromhex(W['squash']), 7: W['nv'].encode()}.get(n, b'part %d' % n)
def journals(): return sorted((S / 'updates').glob('*-e30.json'))
def journal(phase):
    (S / 'updates').mkdir(parents=True, exist_ok=True); n = len(journals())
    (S / f'updates/2026{n:04d}-e30.json').write_text(json.dumps({'started': time.strftime('%Y-%m-%d %H:%M:%S'), 'phase': phase, 'image_md5': img()}))
def img():
    p = S / ('backup/mtd3-appfs.bin' if '--stock' in args else 'build/appfs-e30.img')
    return hashlib.md5(p.read_bytes()).hexdigest() if p.exists() else ''
if name in ('fetch', 'build_camera', 'build_hk3'): out(name + ' ok\n')
elif name == 'dropbear': (S / 'build').mkdir(parents=True, exist_ok=True); (S / 'build/dropbearmulti').write_bytes(b'db')
elif name == 'keys':
    (S / 'ssh').mkdir(parents=True, exist_ok=True)
    for k in ('id_ed25519', 'id_ed25519.pub', 'ssh_host_ed25519_key'): (S / 'ssh' / k).write_text('k')
elif name == 'build_appfs': (S / 'build/appfs-e30.img').write_bytes(b'image ' * 100); out('appfs-e30.img built\n')
elif name == 'diskutil':
    if args[0] == 'list': out(plistlib.dumps({'AllDisksAndPartitions': [{'DeviceIdentifier': d['id'], 'Size': d['size'],
                                  'Partitions': [{'DeviceIdentifier': d['id'] + 's' + str(i+1), 'Content': c} for i,c in enumerate(d['parts'])]} for d in W['disks']]}))
    elif args[0] == 'info':
        if args[2].endswith('s1'):
            out(plistlib.dumps({'DiskUUID': '' if W.get('mbr') else 'replacement' if W.get('swap_card') and W.get('info_calls', 0) > 1 else 'original'})); sys.exit(0)
        d = next((d for d in W['disks'] if d['id'] == args[2]), None)
        if d is None: sys.exit(1)
        W['info_calls'] = W.get('info_calls', 0) + 1; save()
        size = d['size']
        out(plistlib.dumps({'Internal': d['internal'], 'RemovableMedia': d.get('removable', not d['internal']), 'Size': size, 'MediaName': d['name']}))
elif name == 'ioreg': out(plistlib.dumps([{'BSD Name': 'disk4s1', 'IORegistryEntryID': 12345}]))
elif name == 'sd':
    disk = next((d for d in W['disks'] if args[0] == '/dev/' + d['id'] + 's1'), None)
    if not disk or disk['internal'] and not disk.get('removable') or not disk['parts'] or disk['parts'][0] not in (
            'Linux', 'Linux Filesystem', '0FC63DAF-8483-4772-8E79-3D69D8477DE4'):
        sys.exit('ineligible disk or partition')
    if W.get('bad_card'): sys.exit('tcpdump .enter_factory_test dropbearmulti start-ssh.sh authorized_keys ssh_host_ed25519_key: verification failed')
elif name == 'usb':
    if W.get('ssh') and W.get('drop', 0) > 0:                                  # the device goes mid-command (9 Dec)
        W['drop'] -= 1; save(); sys.exit('Traceback (most recent call last):\nusb.core.USBError: [Errno 19] No such device (it may have been disconnected)')
    if W.get('ssh') and W.get('linger', 0) > 0: W['linger'] -= 1; save()      # the shell answers a moment after reboot
    elif W.get('ssh'): sys.exit('Camera RNDIS device not found on USB.')
    if W.get('usb_down', 0) > 0: W['usb_down'] -= 1; save(); sys.exit('Camera RNDIS device not found on USB.')
    if args[0] == '--fetch':
        n = int(args[1][-1])
        if n == W.get('fail_fetch'): sys.exit('cable disconnected')
        assert args[3:5] == ['--expect-size', str(len(body(n)))]
        if '--expect-md5' in args and args[6] != hashlib.md5(body(n)).hexdigest(): sys.exit('source changed')
        with Path(args[2]).open('xb') as f: f.write(body(n))
    elif args[2] == 'cat /proc/mtd': out(''.join(f'mtd{i}: {len(body(i)):08x} 00008000 "{p}"\n' for i, p in enumerate(W['mtd'])))
    elif args[2].startswith('md5sum '):
        for dev in args[2].split()[1:]: out(hashlib.md5(body(int(dev[-1]))).hexdigest() + '  ' + dev + '\n')
    elif args[2].startswith('touch '): W['hook'] = True; save(); out('/data/enable_tcpdump\n')
    elif 'rm -f /media/' in args[2]:
        if W.get('mount_fails'): sys.exit('mount failed')
        W['removed'] = True; save()
    elif 'echo present' in args[2]: out('absent' if W.get('removed') else 'present')
    elif args[2] == 'reboot':
        if W.get('factory_pending'): sys.exit('Command did not finish')
        W['ssh'] = True; save()
        if W.get('reboot_drops'): sys.exit('Traceback (most recent call last):\nusb.core.USBError: [Errno 19] No such device (it may have been disconnected)')
elif name == 'e30ctl':
    cmd = args[0]; apply = '--apply' in args
    if cmd != 'enroll' and not W.get('ssh'): sys.exit('The camera did not answer or the command failed: timeout')
    if cmd != 'enroll' and W.get('identity_bad'): sys.exit('Unsupported camera identity. Nothing changed.')
    if cmd == 'status': out(json.dumps({'appfs': W['appfs'], 'boot_id': W['boot'], 'health': W['health'], 'clock_offset_s': 0}))
    elif cmd == 'update' and W.get('writer'): sys.exit('A flash is still running on the camera')
    elif cmd == 'update' and '--stock' in args and (not (S / 'backup/mtd3-appfs.bin').exists()
          or (S / 'backup/mtd3-appfs.bin').stat().st_size != len(body(3))
          or hashlib.sha256((S / 'backup/mtd3-appfs.bin').read_bytes()[:8192]).hexdigest() != os.environ['E30_INSTALL_TEST_STOCK']):
        sys.exit('invalid stock backup')
    elif cmd == 'update' and not apply:
        open_ = [j for j in journals() if json.loads(j.read_text())['phase'] not in ('verified', 'failed')]
        if open_:
            j = json.loads(open_[-1].read_text()); j['phase'] = 'verified' if W['flashed'] == img() else 'failed'; open_[-1].write_text(json.dumps(j))
            out('read back: ' + j['phase'] + '\n')
        elif W['flashed'] == img(): out('e30 already runs this image. Nothing to do.\n')
        elif W.get('dry_rc'): sys.exit('The dry run failed')
        else: out('dry run: all checks passed, nothing written\n')
    elif cmd == 'update':
        if W.get('replace_image'): (S / 'build/appfs-e30.img').write_bytes(b'different')
        if '--expect-md5' in args and args[args.index('--expect-md5') + 1] != img(): sys.exit('image changed')
        mode = W.get('flash_mode', 'ok'); W['flash_mode'] = 'ok'
        if mode == 'before': save(); sys.exit(1)
        if mode != 'not_written': W['flashed'] = img(); W['appfs'] = 'e30'; W['boot'] += 'f'
        journal({'ok': 'verified', 'dies': 'flashed', 'unconfirmed': 'failed'}.get(mode, 'dispatching')); save()
        sys.exit(0 if mode == 'ok' else 1)
    elif cmd == 'rtsp' and '--json' in args: out(json.dumps({'authentication': W.get('rtsp_auth', False)}))
    elif cmd == 'rtsp':
        if W.get('rtsp_error'): sys.exit('camera write failed')
        W['rtsp_auth'] = True; save(); (S / 'rtsp-credentials').write_text('user:rotated\n')
    elif cmd == 'reboot':
        if W.get('reboot_pending'): sys.exit('reboot timed out')
        W['boot'] += 'r'; W['homekit_running'] = W.get('homekit_saved', 'stock'); save()
        if W.pop('reboot_dies', False): save(); sys.exit(1)
    elif cmd == 'homekit' and '--json' in args:
        h = W.get('homekit_running', 'stock'); out(json.dumps({'running': h, 'hk3tx': 'running' if h == '4k' else 'stopped'}))
    elif cmd == 'homekit': W['homekit_saved'] = '4k'; save()
'''


def world(**over):
    w = {'disks': [{'id': 'disk0', 'size': 500 * 10**9, 'parts': ['Apple_APFS'], 'internal': True, 'name': 'APPLE SSD'},
                   {'id': 'disk4', 'size': 31 * 10**9, 'parts': ['Linux', 'Linux', 'Linux'], 'internal': False, 'name': 'SD Card Reader'},
                   {'id': 'disk5', 'size': 64 * 10**9, 'parts': ['DOS_FAT_32'], 'internal': False, 'name': 'USB stick'}],
         'mtd': ['boot', 'kernel', 'root', 'appfs', 'recovery', 'data', 'nv_user', 'nv_factory', 'rec_data'],
         'squash': SQUASH.hex(), 'nv': '\x00sn\x00T8417TEST00000001\x00', 'boot': 'b0', 'appfs': 'stock', 'health': 'confirmed', 'flashed': ''}
    return {**w, **over}


class Mac:
    """A made-up Mac: a state folder, the stand-ins, and a Homebrew and PATH with what the doctor looks for."""
    def __init__(self, **over):
        self.t = Path(tempfile.mkdtemp(prefix='e30-install-')); self.fake = self.t / 'fake'; self.state = self.t / 'state'
        self.fake.mkdir(); standin = self.fake / 'stand-in.py'
        standin.write_text(f'#!{sys.executable} -S\n' + FAKE); standin.chmod(0o755)
        for n in ('fetch', 'dropbear', 'keys', 'build_camera', 'build_hk3', 'build_appfs', 'diskutil', 'ioreg', 'sd', 'usb', 'e30ctl'):
            (self.fake / n).symlink_to(standin)
        self.set(world(**over))
        b = self.t / 'brew'; bin_ = self.t / 'bin'
        for f in ('bin/brew', 'opt/e2fsprogs/sbin/e2fsck', 'opt/e2fsprogs/sbin/debugfs', 'opt/libusb/lib/libusb-1.0.0.dylib'):
            (b / f).parent.mkdir(parents=True, exist_ok=True); (b / f).touch()
        bin_.mkdir()
        for n in ('cc', 'mksquashfs', 'unsquashfs', 'ssh', 'ssh-keygen', 'ffmpeg', 'venv-python'):
            (bin_ / n).write_text('#!/bin/sh\nexit 0\n'); (bin_ / n).chmod(0o755)
        self.env = dict(os.environ, E30_INSTALL_FAKE=str(self.fake), E30_INSTALL_STATE=str(self.state), E30_INSTALL_BREW=str(b),
                        E30_INSTALL_VENV=str(bin_ / 'venv-python'), E30_INSTALL_POLL_S='0.01', E30_INSTALL_TEST_STOCK=STOCK,
                        PATH=f'{bin_}:/usr/bin:/bin')

    def get(self): return json.loads((self.fake / 'world.json').read_text())
    def set(self, w): (self.fake / 'world.json').write_text(json.dumps(w))
    def change(self, **over): self.set({**self.get(), **over})
    def calls(self): return (self.fake / 'calls.log').read_text().splitlines() if (self.fake / 'calls.log').exists() else []
    def progress(self): f = self.state / 'install/progress.json'; return json.loads(f.read_text()) if f.exists() else {'steps': {}}

    def run(self, *answers, args=('install',)):
        if list(answers[:3]) == BACKUP and len(answers) > 3 and 'backup' not in self.progress()['steps']:
            first = self.run(*BACKUP)
            if first.returncode or 'backup' not in self.progress()['steps']: return first
            second = self.run(*answers[3:], args=args)
            second.stdout = first.stdout + second.stdout
            return second
        return subprocess.run([sys.executable, str(REPO / 'tools/e30_install.py'), *args], input=''.join(a + '\n' for a in answers),
                              capture_output=True, text=True, env=self.env, timeout=180)


def test_fetch(check):
    # Exercise the actual file publisher with a USB link that delivers a single chunk.
    with mock.patch.dict(sys.modules, {k: mock.MagicMock() for k in ('usb', 'usb.core', 'usb.util')}):
        import e30_usb_shell as shell
    data = b'partition'; dest = Path(tempfile.mkdtemp()) / 'partition.bin'
    def camera(*_): print(hashlib.md5(data).hexdigest(), '/dev/mtdblock0'); return 0
    def receive():
        tcp.inbuf = chunk; tcp.closed = True
    with mock.patch.object(shell, 'run', camera), mock.patch.object(shell, 'Rndis'), mock.patch.object(shell, 'Tcp') as make:
        tcp = make.return_value; tcp.pump.side_effect = lambda _: receive()
        for chunk, size in [(data[:2], len(data)), (data, len(data) + 1), (data, len(data))]:
            tcp.closed = False
            try: shell.fetch('/dev/mtdblock0', dest, expected_size=size)
            except SystemExit: pass
            if chunk != data or size != len(data):
                check('short or wrong-size USB fetch publishes no file', not list(dest.parent.iterdir()))
        try: shell.fetch('/dev/mtdblock0', dest, expected_size=1)
        except SystemExit: pass
        check('verified USB copy is private and cannot be overwritten', dest.read_bytes() == data and dest.stat().st_mode & 0o777 == 0o600 and make.call_count == 3)
        dest.unlink(); tcp.closed = False
        try: shell.fetch('/dev/mtdblock0', dest, expected_size=len(data), expected_md5='0' * 32)
        except SystemExit: pass
        check('a complete transfer from a different source is never published', not dest.exists())


def test_real_dry_run(check):
    import e30_install as install
    import test_e30ctl as ctl
    t, c = ctl.card(); ctl.flashing(t, c)
    (t / 'flash.sh').write_text('#!/bin/sh\necho preflight-refused\nexit 1\n')
    image = t / 'build/appfs-e30.img'; image.parent.mkdir(); image.write_bytes((t / 'image.bin').read_bytes())
    p = install.Progress(t / 'install/progress.json'); p.mark('build', image_md5=install.md5(image), image_bytes=image.stat().st_size)
    messages = []
    def run(_, *args, **kwargs):
        r = ctl.run(t, c, *args)
        messages.append(r.stdout + r.stderr)
        return r.returncode, messages[-1]
    with mock.patch.object(install, 'STATE', t), mock.patch.object(install, 'run', run), mock.patch.object(install, 'confirm', return_value=True) as prompt:
        try: install.flash(p)
        except install.Stop: pass
        check('the real local e30ctl CLI with a failing flash helper cannot reach approval', 'preflight-refused' in messages[0] and prompt.call_count == 1 and 'Stage' in prompt.call_args.args[0] and not p.done('flash'))


def test_guides(check):
    guide = REPO / 'release/public/INSTALL.md'
    guide = (guide if guide.exists() else REPO / 'docs/INSTALL.md').read_text()
    m = Mac(); base = m.t / '.local/state/eufy-e30'; base.mkdir(parents=True)
    env = dict(m.env, HOME=str(m.t), PATH='/usr/bin:/bin:/usr/sbin:/sbin')
    def script(name, content):
        path = m.t / name; path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text('#!/bin/sh\n' + content); path.chmod(0o755)
    def run(block): return subprocess.run(['sh', '-c', block], env=env, cwd=m.t, capture_output=True)
    manual = guide.split('Copy all nine flash partitions.', 1)[1].split('```sh\n')[1].split('```')[0]
    script('local/venv/bin/python', f'''shift
case "$1" in --fetch|--timeout) exec "{m.fake}/usb" "$@" ;; *) exec "{m.fake}/usb" --timeout 60 "$@" ;; esac
''')
    r = run(manual); backup = base / 'backup'; files = sorted(backup.glob('*.bin'))
    check('manual backup copies nine complete partitions into a fresh private directory',
          r.returncode == 0 and len(files) == 9 and backup.stat().st_mode & 0o777 == 0o700)
    before = m.calls()
    check('repeating the manual backup stops before USB access', run(manual).returncode and m.calls() == before)
    backup.rename(base / 'original'); m.change(fail_fetch=1)
    check('a manual fetch failure propagates and stops the loop', run(manual).returncode and len(list(backup.glob('*.bin'))) == 1)

    run_sheet = REPO / 'docs/FRESH-INSTALL-4K-PLAN.md'
    if not run_sheet.exists(): return     # the attended run sheet stays in the private tree
    plan = run_sheet.read_text()
    block = plan.split('Before step 5,', 1)[1].split('```sh\n')[1].split('```')[0]
    script('tools/ssh.sh', f'''case "$1" in
      "cat /proc/mtd"|md5sum*) exec "{m.fake}/usb" --timeout 60 "$1" ;;
      "cat /dev/mtdblock"*) n=${{1##*block}}; for f in "{base}/original/mtd$n-"*.bin; do cat "$f"; done ;;
      *) exit 1 ;;
    esac
''')
    r = run(block); snapshots = list(base.glob('pre-stock.*'))
    check('the pre-stock SSH snapshot verifies nine partitions in a separate private folder',
          r.returncode == 0 and len(snapshots) == 1 and len(list(snapshots[0].glob('*.md5'))) == 9
          and snapshots[0].stat().st_mode & 0o777 == 0o700)
    (base / 'original/mtd0-boot.bin').write_bytes(b'wrong!')
    check('the run sheet stops on a same-size corruption', run(block).returncode and len(list(base.glob('pre-stock.*'))) == 2)

    old = base.with_name('eufy-e30.before-20261208'); old.mkdir(); (old / 'rtsp-credentials').write_text('viewer:test-value\n')
    restore = plan.split('16. Restore', 1)[1].split('```sh\n')[1].split('```')[0]
    script('e30ctl', 'test "$*" = "rtsp e30 rotate --username viewer --password-stdin --apply" && read -r pw && test "$pw" = test-value')
    check('E16 supplies the camera and username, and only the password on stdin', run(restore).returncode == 0)


def main():
    ok = True
    def check(name, cond):
        nonlocal ok
        ok &= bool(cond); print(('PASS ' if cond else 'FAIL ') + name)

    m = Mac(); r = m.run(*ANSWERS); c = m.calls(); p = m.progress()
    check('a whole install from a stock camera finishes', r.returncode == 0 and 'Installed.' in r.stdout and len(p['steps']) == 10)
    check('only the external Linux card is offered', 'disk4' in r.stdout and '31.0 GB' in r.stdout and 'disk0 ' not in r.stdout and 'disk5' not in r.stdout)
    check('the card is written once, by its first partition, with the factory file, then ejected',
          [x for x in c if x.startswith('sd ')] == ['sd /dev/disk4s1 --factory'] and 'diskutil eject disk4' in c)
    backup = m.state / 'backup'
    check('all nine partitions are copied to a private backup folder',
          sorted(f.name for f in backup.iterdir()) == sorted(f'mtd{x}.bin' for x in ('0-boot', '1-kernel', '2-root', '3-appfs', '4-recovery',
                                                                                       '5-data', '6-nv_user', '7-nv_factory', '8-rec_data'))
          and (backup.stat().st_mode & 0o777) == 0o700)
    order = [next((i for i, x in enumerate(c) if x.startswith(s)), -1) for s in
             ('usb --fetch', 'usb --timeout 60 touch /data/enable_tcpdump', 'e30ctl enroll e30 --host 10.0.0.23', 'build_appfs',
              'e30ctl update e30', 'e30ctl update e30 --apply', 'e30ctl updater e30 disable --apply', 'e30ctl reboot e30 --apply')]
    check('backup, hook, enrol, build, dry run, flash, settings and restart come in that order', -1 not in order and order == sorted(order))
    check('the flash runs once, after its dry run', c.count(APPLY) == 1 and c.index('e30ctl update e30') < c.index(APPLY))
    check('RTSP gets a password; the 1080p HomeKit stays when 4K is declined',
          'e30ctl rtsp e30 rotate --apply' in c and not any('homekit e30 4k' in x for x in c) and p['steps']['homekit']['mode'] == 'stock')
    r = m.run()
    check('a finished install does nothing more', r.returncode == 0 and m.calls() == c)
    check('--status after it: every step done', 'Finished.' in m.run(args=('install', '--status')).stdout)

    reader = [{'id': 'disk0', 'size': 500 * 10**9, 'parts': ['Apple_APFS'], 'internal': True, 'name': 'APPLE SSD'},
              {'id': 'disk4', 'size': 64 * 10**9, 'parts': ['Linux', 'Linux', 'Linux'], 'internal': True, 'removable': True, 'name': 'Built In SDXC Reader'},
              {'id': 'disk7', 'size': 128 * 10**9, 'parts': ['Linux'], 'internal': True, 'removable': False, 'name': 'Fixed disk'}]
    m = Mac(disks=reader); r = m.run(*ANSWERS)
    check("a card in the Mac's own reader is offered and written; a fixed internal disk is not offered",
          r.returncode == 0 and 'Built In SDXC Reader' in r.stdout and 'disk7' not in r.stdout and 'sd /dev/disk4s1 --factory' in m.calls())
    m = Mac(); r = m.run('', 'disk0', 'disk5', 'disk4x')
    check('an internal disk, a non-Linux one or a typo is refused, and nothing is written',
          r.returncode == 1 and r.stdout.count('not one of the cards listed') == 3 and not any(x.startswith('sd ') for x in m.calls()))
    m = Mac(disks=[]); r = m.run('', '', 'stop')
    check('with no card attached it asks again, and stop stops', r.returncode == 1 and r.stdout.count('No card with Linux') == 2
          and not any(x.startswith('sd ') for x in m.calls()))
    m = Mac(swap_card=True); r = m.run(*ANSWERS)
    check('a card that changed after it was listed is not written', r.returncode == 1 and 'changed after it was listed' in r.stderr
          and not any(x.startswith('sd ') for x in m.calls()))
    m = Mac(bad_card=True); r = m.run(*ANSWERS)
    check('failed SD verification stops before ejection even when every filename is printed', r.returncode == 1 and 'diskutil eject disk4' not in m.calls() and 'card' not in m.progress()['steps'])

    m = Mac(); (m.state / 'backup').mkdir(parents=True); (m.state / 'backup/mtd0-boot.bin').write_bytes(b'someone else')
    r = m.run(*ANSWERS)
    check('an earlier backup is never written over', r.returncode == 1 and 'already holds a backup' in r.stderr
          and (m.state / 'backup/mtd0-boot.bin').read_bytes() == b'someone else' and m.calls() == [])
    for what, over in (('another model', {'nv': '\x00T8400P0000000001\x00'}), ('other firmware', {'squash': (b'hsqs' + bytes(36) + struct.pack('<Q', 5000) + b'x' * 9000).hex()})):
        m = Mac(**over); r = m.run(*ANSWERS)
        check(f'{what}: stops after the backup, before the hook, and says how to leave factory mode',
              r.returncode == 1 and 'not an Indoor Cam E30 on stock firmware 1.2.2.2' in r.stderr and 'enter_factory_test' in r.stderr
              and not any('enable_tcpdump' in x for x in m.calls()))
    m = Mac(mtd=['boot', 'kernel', 'root', 'appfs']); r = m.run(*ANSWERS)
    check('a camera without the E30 partitions is left alone', r.returncode == 1 and 'not an E30' in r.stderr and not any('--fetch' in x for x in m.calls()))
    m = Mac(usb_down=3); r = m.run(*ANSWERS)
    check('a camera slow to show up on USB is waited for', r.returncode == 0 and 'Waiting for the camera on USB' in r.stdout)
    m = Mac(linger=2); r = m.run(*ANSWERS)
    check('factory USB still answering just after the reboot is waited out, and the reboot is not sent again',
          r.returncode == 0 and 'left factory mode' in r.stdout and m.calls().count('usb --timeout 60 reboot') == 1)
    m = Mac(drop=1); r = m.run(*ANSWERS)
    check('factory USB dropping mid-command just after the reboot is waited out, and the reboot is not sent again',
          r.returncode == 0 and 'left factory mode' in r.stdout and m.calls().count('usb --timeout 60 reboot') == 1)
    m = Mac(drop=20); r = m.run(*ANSWERS)
    check('a USB error that never settles stops with its last line, and no reboot is repeated',
          r.returncode == 1 and 'Cannot establish factory boot state: usb.core.USBError' in r.stderr and 'Traceback' not in r.stderr
          and m.calls().count('usb --timeout 60 reboot') == 1 and 'hook' not in m.progress()['steps'])
    m = Mac(reboot_drops=True); r = m.run(*ANSWERS)
    check('a transfer dropped by the reboot command itself is waited out the same way',
          r.returncode == 0 and 'left factory mode' in r.stdout and 'Traceback' not in r.stdout + r.stderr
          and m.calls().count('usb --timeout 60 reboot') == 1)
    m = Mac(); m.run(*BACKUP, 'yes', 'yes', 'no'); m.change(ssh=True)      # marker removed, then a power cut: the camera is up as normal
    r = m.run(*HOOK[3:], 'yes', 'yes', *SETTINGS, '', 'no')
    check('a camera that restarted by itself after the marker went is taken as out of factory mode, with no reboot sent',
          r.returncode == 0 and 'left factory mode' in r.stdout and m.calls().count('usb --timeout 60 reboot') == 0)

    m = Mac(); r = m.run(*BACKUP, *HOOK, 'yes', 'no')
    check('declining the flash writes nothing', r.returncode == 1 and 'Not flashed' in r.stderr and APPLY not in m.calls())
    r = m.run('yes', 'yes', *SETTINGS, '', 'no')
    check('the next run carries on at the flash, with a new dry run, and finishes', r.returncode == 0 and m.calls().count('e30ctl update e30') == 2
          and m.calls().count('sd /dev/disk4s1 --factory') == 1)
    m = Mac(identity_bad=True); r = m.run(*ANSWERS)
    check('a camera that fails the identity check stops at once', r.returncode == 1 and 'Unsupported camera identity' in r.stderr and 'network' not in m.progress()['steps'])

    m = Mac(flash_mode='dies'); r = m.run(*ANSWERS)
    check('a flash that does not report back stops the install', r.returncode == 1 and 'never starts the same flash twice' in r.stderr)
    r = m.run(*SETTINGS, '', 'no')
    check('...and the next run reads the camera back instead of flashing again', r.returncode == 0 and m.calls().count(APPLY) == 1
          and 'read back: verified' in r.stdout and 'flash' in m.progress()['steps'])
    m = Mac(flash_mode='not_written'); m.run(*ANSWERS); r = m.run('yes', 'yes', *SETTINGS, '', 'no')
    check('a flash that never landed is closed as failed and asked for again', r.returncode == 0 and 'closed as failed' in r.stdout
          and m.calls().count(APPLY) == 2)
    m = Mac(flash_mode='before'); m.run(*ANSWERS); r = m.run('yes', 'yes', *SETTINGS, '', 'no')
    check('a flash attempt that left no journal stops, and says how to carry on', r.returncode == 1 and 'Cannot identify' in r.stderr
          and './' + APPLY in r.stderr and m.calls().count(APPLY) == 1)
    subprocess.run([str(m.fake / 'e30ctl'), *APPLY.split()[1:]], env=m.env, check=True)
    r = m.run('yes', *SETTINGS, '', 'no')
    check('...and after that flash by hand the install reads it back and finishes', r.returncode == 0 and 'flash' in m.progress()['steps']
          and m.calls().count(APPLY) == 2)
    m = Mac(flash_mode='unconfirmed'); m.run(*ANSWERS); r = m.run('yes', *SETTINGS, '', 'no')
    check('an image written but closed as failed (its boot not confirmed) is found on the camera, not flashed again',
          r.returncode == 0 and m.calls().count(APPLY) == 1 and 'closed as failed' not in r.stdout)

    m = Mac(reboot_dies=True); r = m.run(*ANSWERS)
    check('a restart that does not report back stops the install', r.returncode == 1 and 'settings' not in m.progress()['steps'])
    r = m.run('', 'no')
    check('...and is not asked for again once the boot has changed', r.returncode == 0 and m.calls().count('e30ctl reboot e30 --apply') == 1
          and m.calls().count('e30ctl rtsp e30 rotate --apply') == 1)
    m = Mac(rtsp_auth=True); m.run(*ANSWERS[:-3], '', 'no')
    check('an RTSP password already set is kept', 'e30ctl rtsp e30 rotate --apply' not in m.calls())
    m = Mac(health='unhealthy (rtsp)'); r = m.run(*ANSWERS)
    check('a boot that is not confirmed stops the install', r.returncode == 1 and 'not confirmed' in r.stderr and 'settings' not in m.progress()['steps'])

    m = Mac(); r = m.run(*ANSWERS[:-1], 'yes', 'yes', 'yes', '')
    c = m.calls()
    check('yes to 4K saves it, restarts, checks hk3tx and asks for the re-add in Home', r.returncode == 0 and 'e30ctl homekit e30 4k --apply' in c
          and c.count('e30ctl reboot e30 --apply') == 2 and 'add it again' in r.stdout and m.progress()['steps']['homekit']['mode'] == '4k')

    m = Mac(mbr=True, fail_fetch=0); r = m.run(*BACKUP)
    check('an MBR card is identified by its media entry and the first interrupted fetch is resumable',
          'ioreg -a -r -c IOMedia -d 1' in m.calls() and r.returncode and not list((m.state / 'backup').iterdir())
          and m.progress().get('factory_md5'))
    m.change(fail_fetch=None); r = m.run('')
    check('verified backup stops for comparison before any camera write', r.returncode == 0
          and 'Backup verified' in r.stdout and not m.get().get('hook'))
    original = m.get()['nv']; m.change(nv=original.replace('01', '02')); r = m.run('yes')
    check('changing cameras after the backup refuses the hook', 'identity differs' in r.stderr and not m.get().get('hook'))
    m.change(nv=original, mount_fails=True); r = m.run('no')
    check('declining the named hook write leaves the camera alone', '/data/enable_tcpdump' in r.stdout and not m.get().get('hook'))
    r = m.run('yes', 'yes')
    check('a definite marker removal failure stops before the reboot', 'mount failed' in r.stderr and 'usb --timeout 60 reboot' not in m.calls())
    m.change(mount_fails=False, factory_pending=True); m.run('yes', 'yes'); r = m.run('yes')
    check('a pending factory reboot checks the marker and cannot be repeated', 'marker absent' in r.stderr
          and m.calls().count('usb --timeout 60 reboot') == 1 and 'hook' not in m.progress()['steps'])

    m = Mac(fail_fetch=2); m.run(*BACKUP)
    saved = (m.state / 'backup/mtd0-boot.bin').read_bytes()
    m.change(nv='T8417TEST00000002', fail_fetch=None); r = m.run('')
    check('a different factory partition on resume stops before another fetch', 'identity differs' in r.stderr
          and not (m.state / 'backup/mtd2-root.bin').exists() and (m.state / 'backup/mtd0-boot.bin').read_bytes() == saved)
    m = Mac(disks=reader + [dict(reader[1], id='disk6')]); r = m.run('', 'disk4')
    check('two candidate cards require the other one to be disconnected', 'Disconnect' in r.stderr and 'sd ' not in ' '.join(m.calls()))

    m = Mac(dry_rc=1); r = m.run(*ANSWERS)
    check('a failed preflight never shows flash confirmation', 'The dry run failed' in r.stdout and 'Flash the image (' not in r.stdout and APPLY not in m.calls())
    image = m.state / 'build/appfs-e30.img'; original = image.read_bytes()
    image.write_bytes(b'X' * len(original)); r = m.run('yes')
    check('a same-size replacement after the build stops before preflight', 'differs from the verified build' in r.stderr and m.calls().count('e30ctl update e30') == 1)
    image.write_bytes(original); m.change(dry_rc=0, replace_image=True); r = m.run('yes', 'yes')
    check('the approved hash is checked against the bytes at dispatch', APPLY in m.calls() and 'image changed' in r.stdout
          and not m.get()['flashed'] and not (m.state / 'updates').exists())
    m = Mac(flash_mode='not_written'); m.run(*ANSWERS)
    journal = next((m.state / 'updates').glob('*.json')); before = journal.read_bytes()
    m.change(writer=True); r = m.run('yes')
    check('a running writer keeps its journal and is never offered again', 'still running on the camera' in r.stdout
          and 'Flash the image (' not in r.stdout and m.calls().count(APPLY) == 1 and journal.read_bytes() == before)

    m = Mac(reboot_pending=True); m.run(*ANSWERS); r = m.run('yes')
    check('the same boot ID is polled without another reboot', 'Pending reboot' in r.stderr and m.calls().count('e30ctl reboot e30 --apply') == 1)
    m.change(boot=''); r = m.run('yes')
    check('an empty boot ID cannot finish the pending reboot', 'Pending reboot' in r.stderr and 'settings' not in m.progress()['steps'])
    m = Mac(rtsp_error=True); m.state.mkdir(); cred = m.state / 'rtsp-credentials'; cred.write_text('user:saved\n'); r = m.run(*ANSWERS)
    check('a failed RTSP write stays pending', cred.read_text() == 'user:saved\n' and 'rtsp' not in m.progress()['settings_done'] and 'e30ctl reboot e30 --apply' not in m.calls())

    # Drive each persistent settings prompt with a refusal and resume.
    m = Mac(); m.run(*BACKUP, *HOOK, 'yes', 'yes', 'no')
    for prompt, cmd in [('updater block', 'updater e30 disable'), ('cloud block', 'cloud e30 disable'),
                        ('RTSP password', 'rtsp e30 rotate'), ('Reboot the camera', 'reboot e30')]:
        r = m.run('no')
        check('typed approval before ' + cmd, prompt in r.stdout and 'e30ctl ' + cmd + ' --apply' not in m.calls())
        m.run('yes')
    r = m.run('', 'yes', 'no')
    check('clip loss is disclosed before the choice and mode write needs approval',
          'deletes its Home clips' in r.stdout and 'e30ctl homekit e30 4k --apply' not in m.calls())
    r = m.run('yes', 'yes', '')
    check('existing pairing and saving clips are explained before removal', 'Check the existing pairing' in r.stdout
          and 'Removing the camera deletes its Home clips' in r.stdout and r.returncode == 0)

    test_guides(check)
    test_fetch(check)
    test_real_dry_run(check)

    m = Mac(); r = m.run()
    check('no answer stops cleanly', r.returncode == 1 and 'No answer' in r.stderr)
    r = m.run(*ANSWERS[:2])
    s = m.run(args=('install', '--status')).stdout
    check('--status shows where it stopped', 'done ' in s and 'next' in s and '3. Factory mode and the backup' in s)
    m = Mac(); (m.t / 'brew/opt/e2fsprogs/sbin/debugfs').unlink(); r = m.run(args=('doctor',))
    check('the doctor names what is missing and how to get it', r.returncode == 1 and 'MISSING  e2fsprogs' in r.stdout and 'brew install e2fsprogs' in r.stdout)
    r = m.run(*ANSWERS)
    check('the install will not start without it', r.returncode == 1 and m.calls() == [])
    print('ALL PASS' if ok else 'SOME FAILED')
    return 0 if ok else 1


if __name__ == '__main__':
    sys.exit(main())
