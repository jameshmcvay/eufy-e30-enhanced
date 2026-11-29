"""Mac test for image/patch/patch.sh with both patch sets, against memory images built from the vendor binaries.

Covers: the stock recorder's two start handlers become "return at once" (image/recstop);
the five main-app patches apply (image/patch); HomeKit's one recording audio codec becomes AAC-LC
(image/hksv-lc, not for loading yet); a set is refused whole when any site
differs, including when it is already applied. Nothing here touches a camera.
"""
import hashlib, os, subprocess, sys, tempfile
from pathlib import Path

REPO = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(REPO / 'tools')); import vendor_bin
TREE = vendor_bin.tree()        # vendor/ or the stock app from the flash backup


def image(path, binary, data_off=None):
    d = (TREE / binary).read_bytes()
    with open(path, 'wb') as f:
        f.truncate(0xc00000)
        f.seek(0x400000); f.write(d if data_off is None else d[:data_off])
        if data_off is not None: f.seek(0x9ac000); f.write(d[data_off:data_off + 0x11000])


def run(directory, mem, name, *flags):
    env = dict(os.environ, E30_PID='1', E30_MEM=str(mem))
    return subprocess.run(['sh', str(REPO / 'image/patch/patch.sh'), *flags, str(REPO / directory), name], env=env, capture_output=True, text=True)


def rd(path, addr, n):
    with open(path, 'rb') as f:
        f.seek(addr); return f.read(n)


def main():
    tmp = Path(tempfile.mkdtemp(prefix='e30-patches-')); mem = tmp / 'mem'; ok = True
    def check(name, cond, detail=''):
        nonlocal ok
        ok &= bool(cond); print(('PASS ' if cond else 'FAIL ') + name + (f'  [{detail.strip()[-200:]}]' if detail and not cond else ''))
    for directory, binary, data_off in (('image/recstop', 'record_eufy', None), ('image/hksv-lc', 'homekit', None), ('image/patch', 'baize_eufy', 0x59c000),
                                        ('image/updater', 'baize_eufy', 0x59c000)):
        sites = [l.split() for l in (REPO / directory / 'patches.txt').read_text().splitlines()]
        image(mem, binary, data_off)
        before = hashlib.sha256(mem.read_bytes()).hexdigest()
        r = run(directory, mem, binary, '--verify')
        check(f'{directory}: --verify fails before the set is applied and writes nothing', r.returncode != 0 and hashlib.sha256(mem.read_bytes()).hexdigest() == before, r.stdout + r.stderr)
        r = run(directory, mem, binary)
        good = all(rd(mem, int(a, 0), len(e) // 2) == (REPO / directory / f'{n}.bin').read_bytes() for n, a, e in sites)
        check(f'{directory}: {len(sites)} patches apply to {binary}', r.returncode == 0 and good, r.stdout + r.stderr)
        before = hashlib.sha256(mem.read_bytes()).hexdigest()
        r = run(directory, mem, binary, '--verify')
        check(f'{directory}: --verify passes once applied and writes nothing', r.returncode == 0 and hashlib.sha256(mem.read_bytes()).hexdigest() == before, r.stdout + r.stderr)
        r = run(directory, mem, binary)
        check(f'{directory}: refused when already applied, nothing changed', r.returncode != 0 and hashlib.sha256(mem.read_bytes()).hexdigest() == before, r.stdout + r.stderr)
        image(mem, binary, data_off)
        n, a, e = sites[-1]
        with open(mem, 'r+b') as f: f.seek(int(a, 0)); f.write(b'\xde\xad\xbe\xef')
        before = hashlib.sha256(mem.read_bytes()).hexdigest()
        r = run(directory, mem, binary)
        check(f'{directory}: refused whole when the last site differs', r.returncode != 0 and hashlib.sha256(mem.read_bytes()).hexdigest() == before, r.stdout + r.stderr)
    image(mem, 'record_eufy'); run('image/recstop', mem, 'record_eufy')
    check('recorder start handlers now begin with "jr ra; nop"', rd(mem, 0x4078d8, 8) == bytes.fromhex('0800e00300000000') and rd(mem, 0x407ccc, 8) == bytes.fromhex('0800e00300000000'))
    image(mem, 'baize_eufy', 0x59c000)
    r1 = run('image/patch', mem, 'baize_eufy'); r2 = run('image/updater', mem, 'baize_eufy')
    check('the updater block applies on top of the stream patches, and both then verify',
          r1.returncode == 0 and r2.returncode == 0 and run('image/patch', mem, 'baize_eufy', '--verify').returncode == 0
          and run('image/updater', mem, 'baize_eufy', '--verify').returncode == 0, r1.stdout + r2.stdout + r2.stderr)
    # beq zero, zero keeps each branch's own 16-bit offset: the silent check always ends at "latest version no need upgrade"
    # (0x4a8460) and the download handler always at its "param is null" exit (0x4a70b0), before `baize_upgrade &`.
    def target(addr): w = int.from_bytes(rd(mem, addr, 4), 'little'); return w >> 16, addr + 4 + 4 * (w & 0xffff)
    check('updater block: both sites are unconditional branches to the no-upgrade and no-flash exits',
          target(0x4a82b4) == (0x1000, 0x4a8460) and target(0x4a6f08) == (0x1000, 0x4a70b0))
    vendor = (TREE / 'baize_eufy').read_bytes()
    check('updater block: the flasher is launched from one place only, after the patched branch',
          vendor.count(b'baize_upgrade') == 1 and 0x4a6f08 < 0x4a6fa8)
    print('ALL PASS' if ok else 'FAILURES'); sys.exit(0 if ok else 1)


if __name__ == '__main__':
    main()
