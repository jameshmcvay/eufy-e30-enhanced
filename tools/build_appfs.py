"""Build an E30 appfs image: the vendor image plus key-only SSH and everything of ours.

    build_appfs.py [--vendor FILE] [--dropbear PATH] [--out DIR]

FILE is the stock 1.2.2.2 appfs: the camera's own mtd3 backup (the default, from the
flash backup folder) or the vendor appfs.img. Either must hold the pinned squashfs.

Changes from the vendor image, and nothing else:
  init/app_init.sh  the kernel fix before anything starts, SSH, the cloud-name block
                    before the app (only when it is switched on), a sleeping stub in
                    place of ai_eufy, e30/start.sh right after guard, and in 4K HomeKit
                    mode (homekit=4k) guard and homekit started with e30/hk3/hk3.so;
                    /data/e30-off brings back the stock start, apart from SSH
  ssh/              Dropbear and its keys
  e30/              the boot scripts, our programs (built lean by build_camera.py), the
                    guarded patch sets, the 4K step with its 15 and 20 fps files, the
                    audio pipe, 4K HomeKit (prepare.sh, and hk3.so, hk3tx and hk3fdk, which
                    tools/build_hk3.py builds into the build folder; hk3fdk is the helper the lean hk3tx
                    does its AAC work with), and manifest.md5, which start.sh checks before it
                    runs anything (and prepare.sh for its own files)
embdb_eufy is left alone: baize_eufy starts it itself, so a stub would only run beside it.
Output and keys stay outside the repository. Nothing is flashed.
"""
import argparse, difflib, hashlib, importlib.util, os, struct, subprocess, sys, tempfile
from pathlib import Path

REPO = Path(__file__).resolve().parent.parent
VENDOR_SHA256 = '393fb9a72b0488345509cf9b34594f1565583b824829f699f8614049627f86fe'  # appfs 1.2.2.2, 17,616,896 bytes
STATE = Path.home() / '.local/state/eufy-e30'
PARTITION_BYTES = 17984 * 1024
DROPBEAR_SHA256 = 'c1c17ff2e07e59ba431a21bf07d679691f67aab1050a3c867fdc582c920d63bf'  # the build on the card since 23 Nov
OFF = '/data/e30-off'
EDITS = [  # (vendor text, replacement); each vendor text must occur once
    ('/system/bin/system_call_daemon &\n',
     f'# e30: the kernel fix before anything starts. {OFF} starts the camera as shipped, apart from SSH.\n'
     f'[ -f {OFF} ] || /system/e30/kpatch/e30_kpatch apply > /tmp/e30-kpatch.log 2>&1\n\n'
     '/system/bin/system_call_daemon &\n'
     '/system/ssh/start-ssh.sh >> /tmp/e30-ssh.log 2>&1 &\n'),
    ('\t/system/bin/ai_eufy &\n',
     f'\tif [ -f {OFF} ]; then /system/bin/ai_eufy & else /system/e30/stub/ai_eufy & fi\n'),
    ('\t/system/bin/baize_eufy &\n',
     f'\t[ -f {OFF} ] || /system/e30/cloud.sh > /tmp/e30-cloud.log 2>&1\n'
     '\t/system/bin/baize_eufy &\n'),
    ('\t/system/bin/guard &\n',       # 4K HomeKit: guard starts with the library too, so a homekit it restarts keeps it
     f'\tHK3=; [ -f {OFF} ] || HK3=$(/system/e30/hk3/prepare.sh 2>> /tmp/e30-hk3.log)\n'
     '\t${HK3:+/usr/bin/env LD_PRELOAD=$HK3 }/system/bin/guard &\n'
     f'\t[ -f {OFF} ] || /system/e30/start.sh >> /tmp/e30-start.log 2>&1 &\n'),
    ('\t/system/bin/homekit &\n',     # empty HK3, stock mode: exactly the vendor's line
     '\t${HK3:+/usr/bin/env LD_PRELOAD=$HK3 }/system/bin/homekit &\n'),
]
B = STATE / 'build'
PROGRAMS = ['e30_rtspd', 'e30_rec', 'e30_motion', 'e30_flight', 'e30_jflush']
SETS = ['patch', 'recstop', 'uhd', 'audiopipe', 'updater']      # folders of image/ copied whole


def contents(dropbear):
    """Path in the image -> (bytes, mode) for everything this build adds."""
    spec = importlib.util.spec_from_file_location('e30ctl', REPO / 'tools/e30ctl.py'); ctl = importlib.util.module_from_spec(spec); spec.loader.exec_module(ctl)
    src = {'ssh/dropbearmulti': (dropbear, 0o755), 'ssh/start-ssh.sh': (REPO / 'image/ssh/start-ssh.sh', 0o755),
           'ssh/authorized_keys': (STATE / 'ssh/id_ed25519.pub', 0o644), 'ssh/ssh_host_ed25519_key': (STATE / 'ssh/ssh_host_ed25519_key', 0o600),
           'e30/kpatch/e30_kpatch': (B / 'e30_kpatch', 0o755), 'e30/stub/ai_eufy': (B / 'e30_stub', 0o755),
           'e30/start-rtsp.sh': (REPO / 'image/rtsp/start-rtsp.sh', 0o755), 'e30/start-rec.sh': (REPO / 'image/rec/start-rec.sh', 0o755),
           'e30/start-events.sh': (REPO / 'image/rec/start-events.sh', 0o755),
           'e30/hk3/prepare.sh': (REPO / 'image/hk3/prepare.sh', 0o755), 'e30/hk3/hk3.so': (B / 'hk3.so', 0o644),
           'e30/hk3/hk3tx': (B / 'hk3tx', 0o755)}
    if (B / 'hk3fdk').exists(): src['e30/hk3/hk3fdk'] = (B / 'hk3fdk', 0o755)
    src.update({f'e30/{n}': (REPO / 'image/appfs' / n, 0o755) for n in ('start.sh', 'sequence.sh', 'health.sh', 'cloud.sh')})
    src['e30/cloud-hosts'] = (REPO / 'image/appfs/cloud-hosts', 0o644)
    src.update({f'e30/bin/{n}': (B / n, 0o755) for n in PROGRAMS})
    # Squashfs stores identical files once. Separate names identify the two processes.
    src['e30/bin/e30_onvif'] = (B / 'e30_motion', 0o755)
    if b'--onvif\0' not in (B / 'e30_motion').read_bytes():
        sys.exit('Rebuild e30_motion with tools/build_camera.py before packaging ONVIF.')
    for d in SETS:
        for f in sorted((REPO / 'image' / d).rglob('*')):
            if f.is_file(): src[f'e30/{d}/{f.relative_to(REPO / "image" / d)}'] = (f, 0o755 if f.suffix == '.sh' else 0o644)
    out = {rel: (f.read_bytes(), mode) for rel, (f, mode) in src.items()}
    for fps in (15, 20):        # the frame-rate steps, one folder per rate, from the same code e30ctl uses
        steps = ctl.step_files(fps)
        out.update({f'e30/uhd/fps{fps}/{i + 1}.bin': (steps[32 * i:32 * i + 32], 0o644) for i in range(5)})
    if out['e30/uhd/fps15/1.bin'][0] != out['e30/uhd/steps/1.bin'][0]: sys.exit('The generated 15 fps steps differ from image/uhd/steps.')
    manifest = ''.join(f'{md5(data)}  {rel[4:]}\n' for rel, (data, _) in sorted(out.items()) if rel.startswith('e30/'))
    out['e30/manifest.md5'] = (manifest.encode(), 0o644)
    return out


def sha(data): return hashlib.sha256(data).hexdigest()
def md5(data): return hashlib.md5(data).hexdigest()
def run(args, **kw): return subprocess.run(['nice', '-n', '19', *args], check=True, capture_output=True, text=True, **kw)


def stock_appfs(path):
    """The squashfs at the start of a vendor appfs.img or an mtd3 backup, padded to 4 KiB as the vendor ships it."""
    return stock_bytes(path.read_bytes(), path)


def stock_bytes(data, path):
    if len(data) < 48 or data[:4] != b'hsqs': sys.exit(f'{path} does not start with a squashfs image.')
    used = -(-struct.unpack_from('<Q', data, 40)[0] // 4096) * 4096
    if sha(data[:used]) != VENDOR_SHA256: sys.exit(f'{path} is not the stock 1.2.2.2 appfs (sha256 differs).')
    return data[:used]


def default_vendor():
    spec = importlib.util.spec_from_file_location('e30ctl', REPO / 'tools/e30ctl.py'); ctl = importlib.util.module_from_spec(spec); spec.loader.exec_module(ctl)
    return ctl.backup_dir() / 'mtd3-appfs.bin'


def main():
    p = argparse.ArgumentParser(); p.add_argument('--vendor', type=Path)
    p.add_argument('--dropbear', type=Path, default=B / 'dropbearmulti')
    p.add_argument('--out', type=Path, default=B)
    a = p.parse_args()
    if sha(a.dropbear.read_bytes()) != DROPBEAR_SHA256: sys.exit('Dropbear binary is not the reviewed key-only build.')
    if not all((B / n).is_file() for n in ('hk3.so', 'hk3tx', 'hk3fdk')): sys.exit('The 4K HomeKit programs are not in the build folder: run tools/build_hk3.py.')
    vendor = stock_appfs(a.vendor or default_vendor())

    a.out.mkdir(parents=True, exist_ok=True); os.chmod(a.out, 0o700)
    with tempfile.TemporaryDirectory(dir=a.out) as folder:
        assemble(Path(folder), a.out / 'appfs-e30.img', vendor, a.dropbear)


def assemble(work, final, vendor, dropbear):
    VENDOR = work / 'vendor-appfs.img'; VENDOR.write_bytes(vendor); os.chmod(VENDOR, 0o600)
    tree = work / 'tree'; image = work / 'appfs-e30.img'
    run(['unsquashfs', '-no-progress', '-d', str(tree), str(VENDOR)])
    info = run(['unsquashfs', '-s', str(VENDOR)]).stdout
    mkfs_time = next(l for l in run(['unsquashfs', '-mkfs-time', str(VENDOR)]).stdout.split() if l.isdigit())

    init = tree / 'init/app_init.sh'; before = init.read_text(); text = before
    for old, new in EDITS:
        if text.count(old) != 1: sys.exit(f'Unexpected app_init.sh: {old.strip()!r} is not there exactly once.')
        text = text.replace(old, new)
    init.write_text(text)
    if subprocess.run(['sh', '-n', str(init)]).returncode: sys.exit('The new app_init.sh does not parse.')

    files = contents(dropbear)
    for rel, (data, mode) in files.items():
        dst = tree / rel; dst.parent.mkdir(parents=True, exist_ok=True)
        dst.write_bytes(data); os.chmod(dst, mode)
    for d in [tree / 'ssh', tree / 'e30', *(p for p in (tree / 'e30').rglob('*') if p.is_dir())]: os.chmod(d, 0o755)
    for rel in ['e30/kpatch/e30_kpatch', 'e30/stub/ai_eufy', 'e30/hk3/hk3.so', 'e30/hk3/hk3tx', *(['e30/hk3/hk3fdk'] if 'e30/hk3/hk3fdk' in files else []),
                *(f'e30/bin/{n}' for n in PROGRAMS)]:
        if 'MIPS' not in run(['file', '-b', str(tree / rel)]).stdout: sys.exit(f'{rel} is not a MIPS program.')
    for rel in files:
        if rel.endswith('.sh') and subprocess.run(['sh', '-n', str(tree / rel)]).returncode: sys.exit(f'{rel} does not parse.')

    run(['mksquashfs', str(tree), str(image), '-noappend', '-comp', 'xz', '-b', '131072', '-force-uid', '1000',
         '-force-gid', '1000', '-no-tailends', '-no-xattrs', '-mkfs-time', mkfs_time, '-all-time', mkfs_time,
         '-no-progress', '-processors', '1'])
    size = image.stat().st_size
    if size > PARTITION_BYTES: sys.exit(f'Image is {size} bytes; partition holds {PARTITION_BYTES}.')

    # Re-extract and compare with the vendor tree: only the intended changes may differ.
    check, orig = work / 'check', work / 'orig'
    run(['unsquashfs', '-no-progress', '-d', str(check), str(image)])
    run(['unsquashfs', '-no-progress', '-d', str(orig), str(VENDOR)])
    diff = subprocess.run(['diff', '-rq', '--no-dereference', str(orig), str(check)], capture_output=True, text=True).stdout.strip().splitlines()
    expected = {f'Files {orig}/init/app_init.sh and {check}/init/app_init.sh differ', f'Only in {check}: ssh', f'Only in {check}: e30'}
    if set(diff) != expected: sys.exit('Unexpected differences:\n' + '\n'.join(diff))
    modes = [(p.relative_to(orig), oct(p.lstat().st_mode), oct((check / p.relative_to(orig)).lstat().st_mode)) for p in orig.rglob('*')]
    bad = [m for m in modes if m[1] != m[2]]
    if bad: sys.exit(f'File modes changed: {bad[:5]}')
    if not (check / '.system').is_file(): sys.exit('/system/.system is missing; rcS would erase the partition.')
    for rel, (data, mode) in files.items():
        if (check / rel).read_bytes() != data: sys.exit(f'{rel} did not survive the round trip.')
        if (check / rel).stat().st_mode & 0o777 != mode: sys.exit(f'{rel} has the wrong mode in the image.')
    listed = {l.split('  ', 1)[1] for l in (check / 'e30/manifest.md5').read_text().splitlines()}
    present = {str(f.relative_to(check / 'e30')) for f in (check / 'e30').rglob('*') if f.is_file()} - {'manifest.md5'}
    if listed != present: sys.exit(f'The manifest and /system/e30 disagree: {sorted(listed ^ present)[:5]}')
    added = sorted((str(p.relative_to(check)), oct(p.stat().st_mode & 0o777), md5(p.read_bytes()))
                   for d in ('ssh', 'e30') for p in (check / d).rglob('*') if p.is_file())
    os.chmod(image, 0o600); data = image.read_bytes(); image.replace(final)
    print(f'{final}\n  {size} bytes ({PARTITION_BYTES - size} spare), sha256 {sha(data)}, md5 {md5(data)}')
    print('  vendor superblock: ' + ' / '.join(l for l in info.splitlines() if l.startswith(('Compression', 'Block size'))))
    print('  every vendor file unchanged except init/app_init.sh; added:')
    for rel, mode, m in added: print(f'    {rel:28} {mode}  md5 {m}')
    print('  init/app_init.sh:')
    for l in difflib.unified_diff(before.splitlines(), text.splitlines(), 'vendor', 'e30', lineterm='', n=1): print('    ' + l)


if __name__ == '__main__':
    main()
