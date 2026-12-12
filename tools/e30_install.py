#!/usr/bin/env python3
"""Guided install for the Eufy Indoor Cam E30: INSTALL.md's steps in order, each checked before the next.

    e30ctl doctor              what this Mac still needs; installs nothing
    e30ctl install             from a stock camera to a confirmed boot, 4K HomeKit asked at the end
    e30ctl install --status    how far the install has got

Progress is kept in ~/.local/state/eufy-e30/install/progress.json, so a run that stops starts
again at the step it stopped in. A card is written only after its name has been typed back,
nothing is flashed before the flash step shows the dry run and asks, and a flash whose outcome
is unknown is read back from the camera, never started again. E30_INSTALL_FAKE (the tests)
replaces every command the install runs with a stand-in from that folder.
"""
import argparse, fcntl, hashlib, importlib.util, ipaddress, json, os, platform, plistlib, re, shutil, struct, subprocess, sys, time
from contextlib import contextmanager
from pathlib import Path

REPO = Path(__file__).resolve().parent.parent
STATE = Path(os.environ.get('E30_INSTALL_STATE') or Path.home() / '.local/state/eufy-e30')
FAKE = os.environ.get('E30_INSTALL_FAKE')
BREW = Path(os.environ.get('E30_INSTALL_BREW') or '/opt/homebrew')
VENV = Path(os.environ.get('E30_INSTALL_VENV') or REPO / 'local/venv/bin/python')
POLL = float(os.environ.get('E30_INSTALL_POLL_S', 10))
PARTITIONS = ['0-boot', '1-kernel', '2-root', '3-appfs', '4-recovery', '5-data', '6-nv_user', '7-nv_factory', '8-rec_data']
LINUX = {'Linux', 'Linux Filesystem', '0FC63DAF-8483-4772-8E79-3D69D8477DE4'}
STEPS = [('prepare', '1. Dropbear and keys'), ('card', '2. The SD card'), ('backup', '3. Factory mode and the backup'),
         ('hook', '3. The SSH hook, then out of factory mode'), ('network', '4. SSH on your network'), ('build', '5. Build the image'),
         ('flash', '6. Flash'), ('settings', '7. First settings'), ('router', '8. Your router'), ('homekit', '9. 4K in Apple Home')]
AGAIN = 'Run ./e30ctl install again to carry on from here.'


class Stop(Exception):
    pass


def now(): return time.strftime('%Y-%m-%d %H:%M:%S')
def md5(path): return hashlib.md5(Path(path).read_bytes()).hexdigest()


# Commands

def argv(name, *args):
    """The command line of one tool the install runs, or its stand-in under E30_INSTALL_FAKE."""
    if FAKE: return [str(Path(FAKE) / name), *map(str, args)]
    py, t = [sys.executable], REPO / 'tools'
    real = {'fetch': py + [t / 'fetch.py'], 'dropbear': py + [t / 'build_dropbear.py'], 'keys': py + [t / 'make_keys.py'],
            'build_camera': py + [t / 'build_camera.py'], 'build_hk3': py + [t / 'build_hk3.py'], 'build_appfs': py + [t / 'build_appfs.py'],
            'e30ctl': py + [t / 'e30ctl.py'], 'usb': [VENV, t / 'e30_usb_shell.py'], 'sd': ['sudo', t / 'sd_update.sh'], 'diskutil': ['diskutil'], 'ioreg': ['ioreg']}
    return [str(x) for x in real[name] + list(args)]


def run(name, *args, show=True, check=True):
    """Runs a tool with its output shown as it comes, indented; returns (exit status, output)."""
    p = subprocess.Popen(argv(name, *args), stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, errors='replace')
    out = []
    for line in p.stdout:
        out.append(line)
        if show: print('    ' + line.rstrip(), flush=True)
    p.wait(); text = ''.join(out)
    if check and p.returncode:
        raise Stop(f'{" ".join([name, *map(str, args)])} stopped with an error (exit {p.returncode}).' +
                   ('' if show else '\n' + '\n'.join('    ' + l for l in text.strip().splitlines()[-6:])))
    return p.returncode, text


def ctl_json(*args):
    """One e30ctl reading as a dict, or a Stop with its message."""
    r = subprocess.run(argv('e30ctl', *args, '--json'), stdin=subprocess.DEVNULL, capture_output=True, text=True)
    if r.returncode: raise Stop(r.stderr.strip() or f'e30ctl {args[0]} failed.')
    return json.loads(r.stdout)


def usb(command, check=True, timeout=60):
    """One shell command on the camera in factory mode, over USB."""
    return run('usb', '--timeout', str(timeout), command, show=False, check=check)


# Questions

def ask(text):
    print('\n' + text, flush=True)
    try: return input('> ').strip()
    except EOFError: raise Stop('No answer, so the install stopped here. ' + AGAIN) from None


def wait_for(text): ask(text + '\nPress Return when that is done.')


def confirm(text): return ask(text + '\nType yes to go on; anything else stops here.').lower() == 'yes'


def authorize(change):
    if not confirm(change): raise Stop('Stopped before that change. ' + AGAIN)


# Progress

class Progress:
    def __init__(self, path):
        self.path = path; self.d = json.loads(path.read_text()) if path.exists() else {'started': now(), 'steps': {}}

    def done(self, step): return step in self.d['steps']
    def get(self, key, default=None): return self.d.get(key, default)

    def set(self, key, value): self.d[key] = value; self.save()

    def mark(self, step, **info): self.d['steps'][step] = {'at': now(), **info}; self.save()

    def save(self):
        self.path.parent.mkdir(parents=True, exist_ok=True); self.path.parent.chmod(0o700)
        tmp = self.path.with_suffix('.new'); tmp.write_text(json.dumps(self.d, indent=2) + '\n'); tmp.chmod(0o600); os.replace(tmp, self.path)


@contextmanager
def locked():
    (STATE / 'install').mkdir(parents=True, exist_ok=True)
    with open(STATE / 'install/lock', 'w') as f:
        try: fcntl.flock(f, fcntl.LOCK_EX | fcntl.LOCK_NB)
        except OSError: raise Stop('Another install is running on this Mac.') from None
        yield


# Doctor

def venv_ok():
    if not VENV.exists(): return False
    return subprocess.run([str(VENV), '-c', 'import usb'], capture_output=True).returncode == 0


def checks():
    """(what, present, how to get it, needed for the install) for everything the install uses on this Mac."""
    w = lambda *names: all(shutil.which(n) for n in names)
    e2 = BREW / 'opt/e2fsprogs/sbin'
    return [('Apple Silicon macOS', sys.platform == 'darwin' and platform.machine() == 'arm64', 'the pinned compiler runs on Apple Silicon Macs only', True),
            ('Python 3.9 or later', sys.version_info >= (3, 9), 'install a newer Python 3', True),
            ('Xcode command-line tools (cc)', w('cc'), 'xcode-select --install', True),
            ('Homebrew', (BREW / 'bin/brew').exists(), 'see https://brew.sh', True),
            ('squashfs (mksquashfs, unsquashfs)', w('mksquashfs', 'unsquashfs'), 'brew install squashfs', True),
            ('e2fsprogs (e2fsck, debugfs)', (e2 / 'e2fsck').exists() and (e2 / 'debugfs').exists(), 'brew install e2fsprogs', True),
            ('libusb', any((BREW / 'opt/libusb/lib').glob('libusb-1.0*.dylib')), 'brew install libusb', True),
            ('OpenSSH (ssh, ssh-keygen)', w('ssh', 'ssh-keygen'), 'part of macOS', True),
            ('pyusb in local/venv', venv_ok(), 'python3 -m venv local/venv && local/venv/bin/pip install pyusb', True),
            ('ffmpeg, for ./e30ctl check and the tests', w('ffmpeg'), 'brew install ffmpeg', False)]


def doctor():
    rows = checks()
    for what, ok, fix, needed in rows: print(f"{'ok     ' if ok else 'MISSING' if needed else 'missing'}  {what}" + ('' if ok else f'  ({fix})'))
    missing = [r for r in rows if r[3] and not r[1]]
    print('\n' + ('Ready: ./e30ctl install' if not missing else f'{len(missing)} needed item{"s" if len(missing) > 1 else ""} missing. Nothing was installed.'))
    return 0 if not missing else 1


# Steps

def prepare(p):
    for tool in ('fetch', 'dropbear', 'keys'): run(tool)
    need = [STATE / 'build/dropbearmulti', STATE / 'ssh/id_ed25519', STATE / 'ssh/id_ed25519.pub', STATE / 'ssh/ssh_host_ed25519_key']
    missing = [str(f) for f in need if not f.exists()]
    if missing: raise Stop('These should exist now and do not: ' + ', '.join(missing))
    p.mark('prepare')


def disk_info(ident):
    r = subprocess.run(argv('diskutil', 'info', '-plist', ident), stdin=subprocess.DEVNULL, capture_output=True)
    return plistlib.loads(r.stdout) if r.returncode == 0 and r.stdout else None


def removable(info):
    """A card in a reader, built in or not; never the Mac's own disk."""
    return bool(info) and (info.get('Internal') is False or any(info.get(k) for k in ('RemovableMedia', 'Removable')))


def media_entry_id(first):
    # MBR Linux partitions may have no UUID. Reinsertion creates a new IOMedia entry.
    r = subprocess.run(argv('ioreg', '-a', '-r', '-c', 'IOMedia', '-d', '1'), capture_output=True)
    if r.returncode or not r.stdout: return None
    return next((d.get('IORegistryEntryID') for d in plistlib.loads(r.stdout) if d.get('BSD Name') == first), None)


def cards():
    """Removable disks whose first partition is a Linux one, as the camera formats its card."""
    r = subprocess.run(argv('diskutil', 'list', '-plist', 'physical'), stdin=subprocess.DEVNULL, capture_output=True)
    found = []
    for d in (plistlib.loads(r.stdout).get('AllDisksAndPartitions', []) if r.returncode == 0 and r.stdout else []):
        parts = d.get('Partitions', [])
        if not parts or parts[0].get('Content') not in LINUX: continue
        info = disk_info(d['DeviceIdentifier']) or {}
        if not removable(info) or not re.fullmatch(r'disk\d+', d['DeviceIdentifier']): continue
        first = parts[0].get('DeviceIdentifier')
        if first != d['DeviceIdentifier'] + 's1': continue
        part = disk_info(first) or {}
        identity = [v for k in ('DiskUUID', 'MediaUUID', 'VolumeUUID') for v in (part.get(k), info.get(k)) if v]
        if not identity: identity = media_entry_id(first)
        found.append({'id': d['DeviceIdentifier'], 'size': info.get('Size') or info.get('TotalSize') or d.get('Size', 0), 'first': first,
                      'name': info.get('MediaName') or 'no name', 'identity': identity, 'parts': parts})
    return found


def card(p):
    wait_for('Power the camera off, take out its microSD card and put the card in this Mac.\n'
             'If macOS offers to initialise a disk it cannot read, choose Ignore.')
    while True:
        found = cards()
        if not found:
            if ask('No card with Linux partitions is attached. Press Return to look again, or type stop.').lower() == 'stop':
                raise Stop('Stopped; nothing was written. ' + AGAIN)
            continue
        print('\nCards that look like the camera\'s:')
        for c in found:
            layout = ', '.join(x['DeviceIdentifier'] + ' ' + x['Content'] for x in c['parts'])
            print(f"    {c['id']}  {c['size'] / 1e9:.1f} GB  {c['name']}  {layout}")
        pick = ask("Type the camera card's disk name to write its first partition.")
        c = next((x for x in found if x['id'] == pick), None)
        if c: break
        print('That is not one of the cards listed. Nothing was written.')
    def description(d):
        return d['size'], d['name'], [(x.get('Content'), x.get('Size')) for x in d['parts']]
    if sum(description(d) == description(c) for d in found) > 1:
        raise Stop('Disconnect the indistinguishable Linux disk and select the camera card again. ' + AGAIN)
    if not c['identity']: raise Stop('macOS did not identify this card or its partition. Nothing was written.')
    if c not in cards():
        raise Stop(f"{c['id']} changed after it was listed. Nothing was written. " + AGAIN)
    print(f"Writing the factory files to /dev/{c['first']}. sudo asks for this Mac's password.")
    run('sd', f"/dev/{c['first']}", '--factory')
    run('diskutil', 'eject', c['id'])
    p.mark('card', card_bytes=c['size'])


def stock_appfs(path):
    """The backup's app partition holds the pinned stock 1.2.2.2 squashfs, as build_appfs.py requires."""
    spec = importlib.util.spec_from_file_location('build_appfs', REPO / 'tools/build_appfs.py'); b = importlib.util.module_from_spec(spec); spec.loader.exec_module(b)
    want = (os.environ.get('E30_INSTALL_TEST_STOCK') if FAKE else None) or b.VENDOR_SHA256
    data = Path(path).read_bytes()
    if len(data) < 48 or data[:4] != b'hsqs': return False
    used = -(-struct.unpack_from('<Q', data, 40)[0] // 4096) * 4096
    return hashlib.sha256(data[:used]).hexdigest() == want


REMOVE_MARKER = ("(grep -q ' /media/mmcblk0p1 ' /proc/mounts || mount -t ext4 /dev/mmcblk0p1 /media/mmcblk0p1) && "
                 "rm -f /media/mmcblk0p1/.enter_factory_test && sync")
MARKER_STATE = ("grep -q ' /media/mmcblk0p1 ' /proc/mounts && "
                "if test -e /media/mmcblk0p1/.enter_factory_test; then echo present; else echo absent; fi")



def foreign_backup(p):
    """A backup this install did not take is never written over, so the install will not start beside one."""
    b = STATE / 'backup'
    if not p.done('backup') and not p.get('backup') and not p.get('factory_md5') and b.exists() and any(b.iterdir()):
        raise Stop(f'{b} already holds a backup this install did not take, perhaps of another camera. '
                   'Move it somewhere safe (never delete it), then ' + AGAIN[0].lower() + AGAIN[1:])


def partition_md5(n):
    _, out = usb(f'md5sum /dev/mtdblock{n}')
    match = re.fullmatch(r'([0-9a-f]{32})\s+/dev/mtdblock' + str(n), out.strip())
    if not match: raise Stop(f'Could not verify the hash of partition {n}.')
    return match[1]


def check_factory(p):
    if partition_md5(7) != (p.get('factory_md5') or p.get('backup', {}).get('7-nv_factory')):
        raise Stop('Camera identity differs from the backup. Check the USB connection.')


def backup(p):
    b = STATE / 'backup'; mine = p.get('backup', {})
    foreign_backup(p)
    wait_for("Put the card back in the camera. Then power the camera from this Mac's USB port, not its own charger.\n"
             'It starts in factory mode and shows up on USB about 30 seconds later.')
    for i in range(int(180 / POLL) + 1):
        rc, mtd = usb('cat /proc/mtd', check=False)
        if rc == 0: break
        if i == 0: print('Waiting for the camera on USB...', flush=True)
        time.sleep(POLL)
    else: raise Stop('The camera did not show up on USB within 3 minutes. Check the cable is a data cable and the card is in the camera. ' + AGAIN)
    sizes = {f'{n}-{name}': int(size, 16) for n, size, name in
             re.findall(r'^mtd(\d+): ([0-9a-f]+) [0-9a-f]+ "([^"]+)"', mtd, re.M)}
    if list(sizes) != PARTITIONS: raise Stop("The camera's flash partitions are not an E30's. Nothing was changed on it.")
    # All source hashes and the factory identity come from one USB connection.
    devices = [f"/dev/mtdblock{part.split('-')[0]}" for part in PARTITIONS]
    _, sums = usb('md5sum ' + ' '.join(devices), timeout=300)
    hashes = {dev: digest for digest, dev in re.findall(r'^([0-9a-f]{32}) +(/dev/mtdblock\d+)$', sums, re.M)}
    if hashes.keys() != set(devices): raise Stop('Could not read the nine partition hashes.')
    identity = hashes[devices[7]]
    if p.get('factory_md5') and identity != p.get('factory_md5'):
        raise Stop('Camera identity differs from the backup. Check the USB connection.')
    if not p.get('factory_md5'):
        if mine and mine.get('7-nv_factory') != identity: raise Stop('Cannot identify the camera that started this backup.')
        if not mine: b.mkdir(mode=0o700, parents=True, exist_ok=True)
        p.set('factory_md5', identity)
    check_factory(p)
    if not b.is_dir() or b.is_symlink(): raise Stop('The reserved backup directory is missing or has changed.')
    b.chmod(0o700)
    print(f'Copying all nine flash partitions to {b}.')
    for part, dev in zip(PARTITIONS, devices):
        f = b / f'mtd{part}.bin'; want = hashes[dev]
        if not f.exists():
            run('usb', '--fetch', dev, f, '--expect-size', sizes[part], '--expect-md5', want)
        if f.stat().st_size != sizes[part] or md5(f) != want or mine.get(part, want) != want:
            raise Stop(f'{f} differs from the partition. Preserve the backup and investigate.')
        mine[part] = want; p.set('backup', mine)
    check_factory(p)
    if not re.search(rb'T8417[A-Z0-9]{8,20}', (b / 'mtd7-nv_factory.bin').read_bytes()) or not stock_appfs(b / 'mtd3-appfs.bin'):
        raise Stop('This camera is not an Indoor Cam E30 on stock firmware 1.2.2.2, so the install stops. Nothing was written to it.\n'
                   'The card still has the factory-mode file. With the camera on USB, remove it with:\n'
                   f"    local/venv/bin/python tools/e30_usb_shell.py \"{REMOVE_MARKER} && reboot\"")
    p.mark('backup')
    print('The backup holds your camera\'s identity and its HomeKit pairing. Keep it, and never share it.')


def hook(p):
    stage = p.get('hook')
    if stage not in ('leaving', 'rebooting'):
        for part in PARTITIONS:
            f = STATE / 'backup' / f'mtd{part}.bin'
            if not f.is_file() or md5(f) != p.get('backup', {}).get(part):
                raise Stop(f'The verified backup changed: {f}')
        gone = False
        try: check_factory(p)
        except Stop as e:                            # marker removed, then the camera restarted without us (a power cut)
            if stage != 'removed' or 'Camera RNDIS device not found' not in str(e): raise
            gone = True
    if stage not in ('leaving', 'rebooting') and not gone:
        if stage not in ('enabled', 'removed'):
            authorize('Next, the SSH hook: create /data/enable_tcpdump on the camera?')
            check_factory(p)
            usb('touch /data/enable_tcpdump && sync && ls /data/enable_tcpdump')
            p.set('hook', 'enabled')
        if stage != 'removed':
            authorize('Mount the camera card and remove its factory-mode marker?')
            check_factory(p)
            usb(REMOVE_MARKER)
            p.set('hook', 'removed')
        _, marker = usb(MARKER_STATE)
        if marker.strip() != 'absent': raise Stop('Factory marker removal has not been verified.')
        authorize('Reboot the camera out of factory mode?')
        check_factory(p)
        p.set('hook', 'rebooting')
        usb('reboot', check=False)                   # whatever it answers, the poll below reads where the camera is
    for _ in range(6):                               # the shell can answer, or drop mid-command, for a moment after the reboot
        rc, out = usb(MARKER_STATE, check=False)
        if rc and 'Camera RNDIS device not found' in out: break
        time.sleep(POLL)
    else:
        if not rc: raise Stop(f'Factory USB still answers a minute after the reboot (marker {out.strip()}). Check the camera. No reboot was repeated.')
        raise Stop('Cannot establish factory boot state: ' + (out.strip().splitlines() or [''])[-1] + ' No reboot was repeated.')
    print('The camera has left factory mode.')
    wait_for('Unplug the camera from this Mac and power it from its own charger, as normal.')
    p.mark('hook')


def status_when_up(minutes):
    """status --json once SSH answers; an identity refusal stops at once."""
    deadline = time.time() + minutes * 60; last = ''
    while True:
        try: return ctl_json('status', 'e30')
        except Stop as e: last = str(e)
        if re.search(r'identity|not a known E30|not the camera first seen', last): raise Stop(last)
        if time.time() > deadline: raise Stop(last)
        time.sleep(POLL)


def network(p):
    host = p.get('host')
    while not host:
        h = ask("Find the camera in your router's client list, reserve its address there, and type the address (for example 10.0.0.23).")
        try: ip = ipaddress.ip_address(h)
        except ValueError: print('That is not an IP address.'); continue
        if ip.version != 4 or not ip.is_private: print('That is not an address on a home network.'); continue
        host = h; p.set('host', host)
    run('keys', '--known-host', host)
    run('e30ctl', 'enroll', 'e30', '--host', host)
    print('Waiting for SSH; it can take a few minutes after power-on.', flush=True)
    try: st = status_when_up(10)
    except Stop as e:
        if re.search(r'identity|not a known E30|not the camera first seen', str(e)): raise
        p.set('host', None)
        raise Stop(f'No SSH from {host} after 10 minutes ({e}). Check the address and the actual boot state. ' + AGAIN) from None
    print(f"SSH works. The camera runs the {st.get('appfs')} app partition; its clock is "
          + ('in step with this Mac.' if abs(int(st.get('clock_offset_s') or 0)) <= 2 else f"{int(st['clock_offset_s']):+d} s from this Mac."))
    p.mark('network', host=host)


def build(p):
    for tool in ('build_camera', 'build_hk3', 'build_appfs'): run(tool)
    img = STATE / 'build/appfs-e30.img'
    if not img.exists(): raise Stop(f'{img} was not made. Read the output above.')
    p.mark('build', image_md5=md5(img), image_bytes=img.stat().st_size)


def dispatch_journal(dispatch):
    """Only an unambiguous journal created by this dispatch can resolve it."""
    found = []
    for f in sorted((STATE / 'updates').glob('*-e30.json')):
        if f.name in dispatch.get('prior_journals', []): continue
        j = json.loads(f.read_text())
        if j.get('started', '') >= dispatch['dispatched']: found.append(j)
    return found[0] if len(found) == 1 else None


def update_check(reconciling=False):
    if not reconciling:
        authorize('Stage the flash files on the camera card for the dry run?')
    rc, out = run('e30ctl', 'update', 'e30', check=False)
    if rc or 'The dry run failed' in out: raise Stop('The update checks failed. No flash will be offered.')
    return 'already runs this image' in out


def flash(p):
    img = STATE / 'build/appfs-e30.img'; built = p.d['steps']['build']; want = built['image_md5']
    if not img.exists() or img.stat().st_size != built['image_bytes'] or md5(img) != want:
        raise Stop('The image differs from the verified build. Check the build before flashing.')
    f = p.get('flash') or {}
    print('Reading the camera and running update checks before any flash.', flush=True)
    before = dispatch_journal(f) if f.get('dispatched') else None
    already = update_check(reconciling=before and before.get('phase') not in ('failed', 'verified'))
    if f.get('dispatched'):
        j = dispatch_journal(f)
        if not j:                                    # update writes its journal before it starts the writer
            raise Stop('Cannot identify the previous flash attempt: it left no single update journal. If the checks above passed, it stopped\n'
                       'before anything reached the camera. To carry on, run the flash yourself and then this install again:\n'
                       f'    ./e30ctl update e30 --apply --expect-md5 {want}')
        if j.get('image_md5') != want or f.get('image_md5') != want:
            raise Stop('Cannot identify the previous dispatch. Check the journal and camera before continuing.')
        if j.get('phase') == 'verified':
            if not already and before and before.get('phase') == 'verified':
                raise Stop('The previous flash verified, but the camera now holds another image.')
            already = True
        elif j.get('phase') != 'failed': raise Stop('The last flash is still unresolved.')
        elif not already:
            print('The previous flash is closed as failed. Running a fresh dry run.')
            already = update_check()
    if md5(img) != want: raise Stop('The image changed during the update checks.')
    if already: return p.mark('flash', image_md5=want)
    if not confirm(f'Flash the image ({built["image_bytes"]} bytes, md5 {want}) to the camera now? It restarts by itself and is checked afterwards,\n'
                   'which takes about 15 minutes. Keep it powered until this says it has finished.'):
        raise Stop('Not flashed. ' + AGAIN)
    prior = [j.name for j in (STATE / 'updates').glob('*-e30.json')]
    p.set('flash', {'dispatched': now(), 'image_md5': want, 'prior_journals': prior})
    rc, _ = run('e30ctl', 'update', 'e30', '--apply', '--expect-md5', want, check=False)
    if rc: raise Stop('The flash did not report back as finished. Keep the camera powered. ' + AGAIN +
                      ' It reads the camera first and never starts the same flash twice.')
    j = dispatch_journal(p.get('flash'))
    if not j or j.get('phase') != 'verified' or j.get('image_md5') != want:
        raise Stop('The update returned without a matching verified journal. Check the camera before continuing.')
    p.mark('flash', image_md5=want)


def reboot_once(p, key):
    """A restart that is never repeated: once the camera's boot has changed since it was asked for, it counts as done."""
    asked = p.get(key + '_reboot')
    if asked:
        if not asked.get('boot_before'): raise Stop('Missing the boot ID before the pending reboot.')
        for _ in range(24):
            boot = status_when_up(4).get('boot_id')
            if boot and boot != asked['boot_before']: return
            time.sleep(POLL)
        raise Stop('Pending reboot has no confirmed new boot. Check the camera. No reboot was repeated.')
    authorize(f'Reboot the camera to apply the {key} changes?')
    boot = ctl_json('status', 'e30').get('boot_id')
    if not boot: raise Stop('Cannot read the current boot ID.')
    p.set(key + '_reboot', {'boot_before': boot, 'at': now()})
    run('e30ctl', 'reboot', 'e30', '--apply')


def healthy(minutes=15):
    """Waits for the boot's verdict; a boot that is not confirmed stops the install."""
    deadline = time.time() + minutes * 60
    while True:
        st = status_when_up(5); health = st.get('health') or ''
        if health.startswith(('confirmed', 'unhealthy', 'refused')) or time.time() > deadline: break
        time.sleep(3 * POLL)
    if not health.startswith('confirmed'):
        raise Stop(f"The boot is not confirmed ({health or 'no verdict after 15 minutes'}). See ./e30ctl status e30. " + AGAIN)
    off = int(st.get('clock_offset_s') or 0)
    print('Boot health: confirmed. Clock: ' + ('in step with this Mac.' if abs(off) <= 2 else
          f'{off:+d} s from this Mac; the camera sets it over NTP, so let NTP through your router.'))
    return st


def settings(p):
    did = p.get('settings_done', [])
    for name, args in (('updater', ['updater', 'e30', 'disable', '--apply']), ('cloud', ['cloud', 'e30', 'disable', '--apply'])):
        if name not in did:
            authorize(f'Save the {name} block on the camera?')
            run('e30ctl', *args); did.append(name); p.set('settings_done', did)
    if 'rtsp' not in did:
        if not ctl_json('rtsp', 'e30').get('authentication'):
            authorize('Set a new RTSP password on the camera?')
            run('e30ctl', 'rtsp', 'e30', 'rotate', '--apply')
        did.append('rtsp'); p.set('settings_done', did)
    reboot_once(p, 'settings')
    print('Waiting for the boot to be confirmed, about ten minutes after the restart.', flush=True)
    healthy()
    p.mark('settings')


def router(p):
    answer = ask("The camera's own blocks stop Eufy's updater and cloud API. Its P2P and WebRTC connections use fixed\n"
                 "server addresses, so only your router can stop those: block the camera's internet traffic there, and\n"
                 'allow NTP (UDP port 123) or its clock drifts.\nPress Return once that is done, or type later to do it afterwards.')
    p.mark('router', blocked=answer.lower() != 'later')


def homekit(p):
    choice = p.get('homekit_choice')
    if not choice:
        yes = ask("Turn on 4K in Apple Home? It is built for the new HomeKit Secure Video of iOS 27 and tvOS 27: it needs iOS 27\n"
                  'on the devices you view from and a home hub on tvOS 27, and has been tested only with those. The camera then offers\n'
                  "new services. Removing it from Home deletes its Home clips. Save wanted clips before removal.\nType yes for 4K; anything else keeps Eufy's 1080p HomeKit, and you can switch later.")
        choice = 'yes' if yes.lower() == 'yes' else 'no'; p.set('homekit_choice', choice)
    if choice == 'no': return p.mark('homekit', mode='stock')
    if not p.get('homekit_saved'):
        authorize('Save 4K HomeKit mode on the camera?')
        run('e30ctl', 'homekit', 'e30', '4k', '--apply')
        p.set('homekit_saved', True)
    reboot_once(p, 'homekit')
    healthy()
    h = ctl_json('homekit', 'e30')
    if h.get('running') != '4k' or h.get('hk3tx') != 'running':
        raise Stop(f"4K HomeKit did not start (homekit {h.get('running')}, hk3tx {h.get('hk3tx')}). "
                   './e30ctl homekit e30 stock --apply and a reboot bring the 1080p HomeKit back.')
    wait_for('Check the existing pairing in Home first. If it lacks the new services, save wanted clips. Removing the camera deletes its Home clips. Only then remove it and add it again with the label code.\n'
             "Talk plays through the camera's speaker for anyone in your home who holds Talk. To keep it silent:\n"
             '    ./e30ctl talk e30 off --apply && ./e30ctl reboot e30 --apply')
    p.mark('homekit', mode='4k')


RUN = {'prepare': prepare, 'card': card, 'backup': backup, 'hook': hook, 'network': network, 'build': build,
       'flash': flash, 'settings': settings, 'router': router, 'homekit': homekit}


def show_status(p):
    if not p.path.exists(): print('No install has started on this Mac.'); return 0
    print(f"Install started {p.get('started')}" + (f", camera at {p.get('host')}" if p.get('host') else ''))
    nxt = next((t for s, t in STEPS if not p.done(s)), None)
    for s, title in STEPS: print(f"    {('done ' + p.d['steps'][s]['at']) if p.done(s) else ('next' if title == nxt else ''):24} {title}")
    if (p.get('flash') or {}).get('dispatched') and not p.done('flash'):
        print('A flash was started at ' + p.get('flash')['dispatched'] + ' and has not reported back: ./e30ctl install reads the camera first.')
    print('Finished.' if nxt is None else 'Carry on with: ./e30ctl install')
    return 0


def install():
    if any(r[3] and not r[1] for r in checks()):
        doctor(); raise Stop('Install what is missing, then run ./e30ctl install.')
    with locked():
        p = Progress(STATE / 'install/progress.json')
        foreign_backup(p)
        if not p.d['steps']:
            print('This takes about an hour, most of it waiting. Step 3 writes a file in /data after the backup. Step 6 rewrites appfs. Each asks first.\n'
                  'You need the camera on firmware 1.2.2.2, already added to Apple Home, its microSD card, a USB data cable,\n'
                  "and access to your router's client list.")
        for step, title in STEPS:
            if p.done(step): continue
            print(f'\n== {title} ==', flush=True)
            RUN[step](p)
            if step == 'backup':
                print(f'Backup verified and saved in {STATE / "backup"}. Nothing has been written to the camera yet.\n'
                      'Look it over if you want to, then run ./e30ctl install again to go on. Keep the camera on USB.')
                return 0
        print('\nInstalled.\n    ./e30ctl status e30                      how it is running\n'
              '    ./e30ctl rtsp e30 --reveal --url-only    the RTSP address, with its password\n'
              f'Keep the flash backup in {STATE / "backup"}: it holds your camera\'s identity and HomeKit pairing.')
    return 0


def main():
    a = argparse.ArgumentParser(prog='e30ctl', description=__doc__.splitlines()[0])
    sub = a.add_subparsers(dest='command', required=True)
    sub.add_parser('doctor', help='What this Mac still needs; installs nothing')
    sub.add_parser('install', help='Install on a stock camera, step by step').add_argument('--status', action='store_true')
    a = a.parse_args()
    if a.command == 'doctor': return doctor()
    if a.status: return show_status(Progress(STATE / 'install/progress.json'))
    return install()


if __name__ == '__main__':
    try: sys.exit(main())
    except Stop as e: print('\n' + str(e), file=sys.stderr); sys.exit(1)
    except KeyboardInterrupt: print('\nStopped. ' + AGAIN, file=sys.stderr); sys.exit(130)
