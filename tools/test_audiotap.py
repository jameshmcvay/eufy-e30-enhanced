"""Mac test for image/audiotap/load.sh and unload.sh.

Builds a file that looks like baize_eufy's memory (the vendor binary's code and
data at their real addresses), points the scripts at it with E30_MEM, and plays
the app's part: when the log call site is redirected to the stub, it performs
the requested call and stores a result, as inapp/call6.S would.

Covers a full load and unload, the read-only --check mode, and the refusals.
Nothing here touches a camera.

    test_audiotap.py                      image built from the vendor binary
    test_audiotap.py TEXT.bin DATA.bin    image built from a copy of the running app's memory
                                          (0x400000 and 0x9ac000 onwards, read from /proc/PID/mem)
"""
import hashlib, os, struct, subprocess, sys, tempfile, threading, time
from pathlib import Path

REPO = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(REPO / 'tools')); import vendor_bin
BIN = vendor_bin.tree() / 'baize_eufy'      # vendor/ or the stock app from the flash backup
TAP = REPO / 'image/audiotap'
TABLE, HOOK, STUB, FLAG, PARAMS, RESULT, TEXT, SLOT = 0x9b21fc, 0x45f364, 0xb72d80, 0xb72e20, 0xb72e40, 0xb72e5c, 0xb72e60, 0xb72f00
OPEN, MMAP, MALLOC = 0x99b470, 0x99a900, 0x99ae90
FAKE_FD, FAKE_RING, FAKE_CODE = 7, 0x70000000, 0x00d00000
SIZE = 0xe10000


LIVE = [Path(a) for a in sys.argv[1:3]]


assert STUB + (TAP / 'call6.bin').stat().st_size <= FLAG < PARAMS, 'the stub must end before its flag and parameters'


def image(path):
    with open(path, 'wb') as f:
        f.truncate(SIZE)
        if len(LIVE) == 2:
            f.seek(0x400000); f.write(LIVE[0].read_bytes())
            f.seek(0x9ac000); f.write(LIVE[1].read_bytes())
        else:
            d = BIN.read_bytes()
            f.seek(0x400000); f.write(d[:0x59c000])            # code, as mapped
            f.seek(0x9ac000); f.write(d[0x59c000:0x59c000 + 0x11000])   # data


def rd(path, addr, n=4):
    with open(path, 'rb') as f:
        f.seek(addr); return f.read(n)


def wr(path, addr, data):
    with open(path, 'r+b') as f:
        f.seek(addr); f.write(data)


def fake_app(path, stop, calls):
    """Act as the stub: one call per redirect of the log call site."""
    while not stop.is_set():
        if rd(path, HOOK) == struct.pack('<I', 0x0c2dcb60) and struct.unpack('<I', rd(path, FLAG))[0] == 0:
            fn, *args = struct.unpack('<7I', rd(path, PARAMS, 28))
            if fn == OPEN: result = FAKE_FD; args = [rd(path, args[0], 160).split(b'\0')[0].decode(), args[1]]
            elif fn == MMAP: result = FAKE_RING
            elif fn == MALLOC: result = FAKE_CODE; args = args[:1]
            else: result = 0xffffffff
            calls.append((fn, args))
            wr(path, RESULT, struct.pack('<I', result)); wr(path, FLAG, struct.pack('<I', 2))
        time.sleep(0.02)


def run(script, mem, ring, *extra):
    env = dict(os.environ, E30_PID='1', E30_MEM=str(mem), E30_RING_FILE=str(ring), PATH=f"{mem.parent / 'bin'}:{os.environ['PATH']}")
    return subprocess.run(['sh', str(TAP / script), str(TAP), *extra], env=env, capture_output=True, text=True, timeout=60)


def digest(path): return hashlib.sha256(Path(path).read_bytes()).hexdigest()


def main():
    tmp = Path(tempfile.mkdtemp(prefix='e30-audiotap-')); mem = tmp / 'mem'; ring = tmp / 'pcm.ring'
    (tmp / 'bin').mkdir()
    shim = tmp / 'bin/usleep'; shim.write_text('#!/bin/sh\nsleep 0.05\n'); shim.chmod(0o755)   # macOS has no usleep
    ok = True
    def check(name, cond, detail=''):
        nonlocal ok
        ok &= bool(cond); print(('PASS ' if cond else 'FAIL ') + name + (f'  [{detail}]' if detail and not cond else ''))

    print('memory image:', 'copy of the running app' if len(LIVE) == 2 else 'vendor binary')
    # --check: passes on a clean image and writes nothing
    image(mem); before = digest(mem)
    r = run('load.sh', mem, ring, '--check')
    check('check mode passes on the unmodified image', r.returncode == 0 and 'checks passed' in r.stdout, r.stdout + r.stderr)
    check('check mode writes nothing', digest(mem) == before and not ring.exists())

    # refusals: each must exit non-zero and leave memory untouched
    for name, addr, data in (('capture entry already changed', TABLE, struct.pack('<I', 0x00d00000)),
                             ('log call site differs', HOOK, struct.pack('<I', 0x0c123456)),
                             ('unknown code in the stub area', STUB, b'\x01\x02\x03\x04' * 4),
                             ('ring slot in use', SLOT, struct.pack('<I', 0x12345678))):
        image(mem); wr(mem, addr, data); before = digest(mem)
        r = run('load.sh', mem, ring)
        check(f'refuses when {name}', r.returncode != 0 and digest(mem) == before and not ring.exists(), r.stdout + r.stderr)

    # the stub the 4K boot step leaves behind is accepted
    image(mem); wr(mem, STUB, (TAP / 'stub3.bin').read_bytes())
    r = run('load.sh', mem, ring, '--check')
    check('accepts the existing three-argument stub', r.returncode == 0, r.stdout + r.stderr)

    # full load with the app simulated
    image(mem); stop = threading.Event(); calls = []
    t = threading.Thread(target=fake_app, args=(mem, stop, calls), daemon=True); t.start()
    r = run('load.sh', mem, ring)
    check('load completes', r.returncode == 0, r.stdout + r.stderr)
    check('open(path, O_RDWR) was requested', calls[:1] == [(OPEN, [str(ring), 2])], str(calls[:1]))
    check('mmap(NULL, size, RW, SHARED, fd, 0) was requested', calls[1:2] == [(MMAP, [0, 318192, 3, 1, FAKE_FD, 0])], str(calls[1:2]))
    check('malloc(512) was requested', calls[2:3] == [(MALLOC, [512])], str(calls[2:3]))
    check('tap code written to the allocated block', rd(mem, FAKE_CODE, 480) == (TAP / 'tap.bin').read_bytes())
    check('buffer address stored for the tap', struct.unpack('<I', rd(mem, SLOT))[0] == FAKE_RING)
    check('capture entry points at the tap', struct.unpack('<I', rd(mem, TABLE))[0] == FAKE_CODE)
    check('log call site restored', rd(mem, HOOK) == bytes.fromhex('f86a260c'))
    check('buffer file formatted', ring.exists() and ring.stat().st_size == 318192 and struct.unpack('<I', rd(ring, 16))[0] == 262144)

    # a second load must refuse; unload must restore
    before = digest(mem)
    r = run('load.sh', mem, ring)
    check('second load refuses', r.returncode != 0 and digest(mem) == before, r.stdout + r.stderr)
    r = run('unload.sh', mem, ring)
    check('unload restores the capture entry', r.returncode == 0 and rd(mem, TABLE) == bytes.fromhex('fc016b00'), r.stdout + r.stderr)
    check('unload clears the buffer address', rd(mem, SLOT) == bytes(4))
    stop.set(); t.join()

    # a call that never finishes: the loader must put the log call site back and stop
    image(mem)
    r = run('load.sh', mem, ring)
    check('gives up when the app does not answer', r.returncode != 0 and rd(mem, HOOK) == bytes.fromhex('f86a260c')
          and rd(mem, TABLE) == bytes.fromhex('fc016b00'), r.stdout + r.stderr)
    print('ALL PASS' if ok else 'FAILURES'); sys.exit(0 if ok else 1)


if __name__ == '__main__':
    main()
