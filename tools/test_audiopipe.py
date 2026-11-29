"""Mac test for image/audiopipe/load.sh and unload.sh.

    test_audiopipe.py TEXT.bin DATA.bin

TEXT.bin and DATA.bin are a copy of the running app's memory (0x400000 and
0x9ac000 onwards, read from /proc/PID/mem). The scripts are pointed at a file
built from them, and this test plays the app's part for each call they request
through the stub. Nothing here touches a camera.
"""
import hashlib, os, struct, subprocess, sys, tempfile, threading, time
from pathlib import Path

REPO = Path(__file__).resolve().parent.parent
PIPE = REPO / 'image/audiopipe'
ENV = dict(l.split('=') for l in (PIPE / 'pipe.env').read_text().split())
BASE, MAP, NBYTES = int(ENV['PIPE_BASE'], 0), int(ENV['PIPE_MAP']), int(ENV['PIPE_BYTES'])
TABLE_RAW = 0x9b2200
TABLE, HOOK, MASKCALL, STUB, FLAG, PARAMS, RESULT = 0x9b21fc, 0x45f364, 0x46e2fc, 0xb72d80, 0xb72e20, 0xb72e40, 0xb72e5c
MMAP, SWITCH = 0x99a900, 0x454cb0
ORIG_TABLE, ORIG_MASK, ORIG_HOOK = bytes.fromhex('fc016b00'), bytes.fromhex('b3da110c'), bytes.fromhex('f86a260c')
SIZE = BASE + 0x10000
MAPS = '00400000-0099c000 r-xp 00000000 1f:03 5 /system/bin/baize_eufy\n009ac000-009bd000 rw-p 0059c000 1f:03 5 /system/bin/baize_eufy\n' \
       '009bd000-00b73000 rwxp 00000000 00:00 0\n00c4e000-011e9000 rwxp 00000000 00:00 0 [heap]\n30d0d000-30d0e000 ---p 00000000 00:00 0\n'
LIVE = [Path(a) for a in sys.argv[1:3]]


assert STUB + (PIPE / 'call6.bin').stat().st_size <= FLAG < PARAMS, 'the stub must end before its flag and parameters'


def image(path):
    with open(path, 'wb') as f:
        f.truncate(SIZE)
        f.seek(0x400000); f.write(LIVE[0].read_bytes())
        f.seek(0x9ac000); f.write(LIVE[1].read_bytes())


def rd(path, addr, n=4):
    with open(path, 'rb') as f:
        f.seek(addr); return f.read(n)


def wr(path, addr, data):
    with open(path, 'r+b') as f:
        f.seek(addr); f.write(data)


def fake_app(path, stop, calls, behaviour):
    """Act as the stub: one call per redirect of the log call site."""
    while not stop.is_set():
        if rd(path, HOOK) == struct.pack('<I', 0x0c2dcb60) and struct.unpack('<I', rd(path, FLAG))[0] == 0:
            fn, *args = struct.unpack('<7I', rd(path, PARAMS, 28))
            if fn == MMAP: result = behaviour.get('mmap', args[0])
            elif fn == BASE:
                result = behaviour.get('init', 0)
                if 'after_init' in behaviour: behaviour['after_init']()
            elif fn == SWITCH: result = 0
            else: result = 0xffffffff
            calls.append((fn, args))
            wr(path, RESULT, struct.pack('<I', result)); wr(path, FLAG, struct.pack('<I', 2))
        time.sleep(0.02)


def popen(script, mem, maps, *extra):       # E30_LIVE: the file that stands in for a HomeKit live view
    env = dict(os.environ, E30_PID='1', E30_MEM=str(mem), E30_MAPS=str(maps), PATH=f"{mem.parent / 'bin'}:{os.environ['PATH']}",
               E30_LIVE=str(mem.parent / 'live'), E30_LIVE_POLL='0.1')
    return subprocess.Popen(['sh', str(PIPE / script), str(PIPE), *extra], env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)


def run(script, mem, maps, *extra):
    p = popen(script, mem, maps, *extra); out, _ = p.communicate(timeout=90)
    return subprocess.CompletedProcess(p.args, p.returncode, out, '')


def digest(path): return hashlib.sha256(Path(path).read_bytes()).hexdigest()


def main():
    if len(LIVE) != 2: sys.exit(__doc__)
    tmp = Path(tempfile.mkdtemp(prefix='e30-audiopipe-')); mem = tmp / 'mem'; maps = tmp / 'maps'
    (tmp / 'bin').mkdir()
    shim = tmp / 'bin/usleep'; shim.write_text('#!/bin/sh\nsleep 0.05\n'); shim.chmod(0o755)   # macOS has no usleep
    maps.write_text(MAPS)
    ok = True
    def check(name, cond, detail=''):
        nonlocal ok
        ok &= bool(cond); print(('PASS ' if cond else 'FAIL ') + name + (f'  [{detail.strip()[-300:]}]' if detail and not cond else ''))
    def hooks_untouched(): return rd(mem, TABLE) == ORIG_TABLE and rd(mem, TABLE_RAW) == bytes.fromhex('24076b00') and rd(mem, MASKCALL) == ORIG_MASK and rd(mem, HOOK) == ORIG_HOOK

    image(mem); before = digest(mem)
    r = run('load.sh', mem, maps, '--check')
    check('check mode passes on the copy of the running app', r.returncode == 0 and 'checks passed' in r.stdout, r.stdout + r.stderr)
    check('check mode writes nothing', digest(mem) == before)

    for name, addr, data in (('capture entry already changed', TABLE, struct.pack('<I', 0x08000008)),
                             ('mask call differs', MASKCALL, struct.pack('<I', 0x0c123456)),
                             ('log call site differs', HOOK, struct.pack('<I', 0x0c123456)),
                             ('the AAC library is not loaded', 0x9bc828, bytes(4)),
                             ('unknown code in the stub area', STUB, b'\x01\x02\x03\x04' * 4)):
        image(mem); wr(mem, addr, data); before = digest(mem)
        r = run('load.sh', mem, maps)
        check(f'refuses when {name}', r.returncode != 0 and digest(mem) == before, r.stdout + r.stderr)
    image(mem); before = digest(mem); busy = tmp / 'maps-busy'; busy.write_text(MAPS + '07fff000-08002000 rw-p 00000000 00:00 0\n')
    r = run('load.sh', mem, busy)
    check('refuses when its address is already mapped', r.returncode != 0 and digest(mem) == before, r.stdout + r.stderr)

    # failures part-way: nothing the app executes may have been redirected
    for name, behaviour in (('mmap returns another address', {'mmap': 0x30000000}), ('pipe_init fails', {'init': 0xfffffffe})):
        image(mem); stop = threading.Event(); calls = []
        t = threading.Thread(target=fake_app, args=(mem, stop, calls, behaviour), daemon=True); t.start()
        r = run('load.sh', mem, maps); stop.set(); t.join()
        check(f'stops when {name}, hooks untouched', r.returncode != 0 and hooks_untouched() and not any(c[0] == SWITCH for c in calls), r.stdout + r.stderr)
    image(mem)
    r = run('load.sh', mem, maps)
    check('gives up when the app does not answer, hooks untouched', r.returncode != 0 and hooks_untouched(), r.stdout + r.stderr)

    # an earlier load that stopped after mapping: the mapping is reused, blanked, and not mapped again
    image(mem); wr(mem, BASE, b'\xee' * MAP); stop = threading.Event(); calls = []
    ours = tmp / 'maps-ours'; ours.write_text(MAPS + f'{BASE:08x}-{BASE + MAP:08x} rwxp 00000000 00:00 0\n')
    t = threading.Thread(target=fake_app, args=(mem, stop, calls, {}), daemon=True); t.start()
    r = run('load.sh', mem, ours); stop.set(); t.join()
    blob = (PIPE / 'pipe.bin').read_bytes()
    check('reuses its own earlier mapping without a second mmap, blanked first',
          r.returncode == 0 and not any(c[0] == MMAP for c in calls) and rd(mem, BASE, NBYTES) == blob and rd(mem, BASE + NBYTES, MAP - NBYTES) == bytes(MAP - NBYTES), r.stdout + r.stderr)

    # a HomeKit live view: the codec switch crashes the app during one, so the load holds
    live = tmp / 'live'; switched = lambda: any(c[0] == SWITCH for c in calls)
    image(mem); before = digest(mem); live.touch(); stop = threading.Event(); calls = []
    t = threading.Thread(target=fake_app, args=(mem, stop, calls, {}), daemon=True); t.start()
    p = popen('load.sh', mem, maps); time.sleep(1.5); held = p.poll() is None and digest(mem) == before and not calls
    live.unlink(); out, _ = p.communicate(timeout=90); stop.set(); t.join()
    check('with a live view open nothing is changed; the load runs when it closes', held and p.returncode == 0 and switched()
          and 'waiting for the HomeKit live view to close' in out, out)
    image(mem); stop = threading.Event(); calls = []
    t = threading.Thread(target=fake_app, args=(mem, stop, calls, {'after_init': live.touch}), daemon=True); t.start()
    p = popen('load.sh', mem, maps); time.sleep(3); held = p.poll() is None and len(calls) == 2 and not switched()
    live.unlink(); out, _ = p.communicate(timeout=90); stop.set(); t.join()
    check('a live view that opens during the load holds the codec switch until it closes', held and p.returncode == 0 and switched(), out + str(calls))
    image(mem); wr(mem, TABLE, struct.pack('<I', BASE + 8)); live.touch(); stop = threading.Event(); calls = []
    t = threading.Thread(target=fake_app, args=(mem, stop, calls, {}), daemon=True); t.start()
    p = popen('unload.sh', mem, maps); time.sleep(1.5); held = p.poll() is None and not calls
    live.unlink(); out, _ = p.communicate(timeout=90); stop.set(); t.join()
    check('unload holds its codec switch during a live view too', held and p.returncode == 0 and calls == [(SWITCH, [2, 0, 0, 0, 0, 0])], out + str(calls))

    # full load, then unload
    image(mem); stop = threading.Event(); calls = []
    t = threading.Thread(target=fake_app, args=(mem, stop, calls, {}), daemon=True); t.start()
    r = run('load.sh', mem, maps)
    check('load completes', r.returncode == 0, r.stdout + r.stderr)
    check('mmap(base, size, RWX, PRIVATE|ANONYMOUS, -1, 0) was requested', calls[:1] == [(MMAP, [BASE, MAP, 7, 0x802, 0xffffffff, 0])], str(calls[:1]))
    check('pipe_init was called second', [c[0] for c in calls[1:2]] == [BASE], str(calls[1:2]))
    check('codec switch to AAC-LC was last', calls[2:] == [(SWITCH, [1, 0, 0, 0, 0, 0])], str(calls[2:]))
    check('code written at its link address', rd(mem, BASE, NBYTES) == (PIPE / 'pipe.bin').read_bytes())
    check('both capture entries point at the pipeline', struct.unpack('<I', rd(mem, TABLE))[0] == BASE + 8 and struct.unpack('<I', rd(mem, TABLE_RAW))[0] == BASE + 28)
    check('mask call is "jal pipe_sub_mask"', struct.unpack('<I', rd(mem, MASKCALL))[0] == 0x0c000000 | (BASE + 16) >> 2)
    check('log call site restored', rd(mem, HOOK) == ORIG_HOOK)
    before = digest(mem)
    r = run('load.sh', mem, maps)
    check('second load refuses', r.returncode != 0 and digest(mem) == before, r.stdout + r.stderr)
    calls.clear()
    r = run('unload.sh', mem, maps)
    check('unload switches the codec back to AAC-ELD first', r.returncode == 0 and calls == [(SWITCH, [2, 0, 0, 0, 0, 0])], r.stdout + r.stderr + str(calls))
    check('unload restores both hooks', hooks_untouched())
    r = run('unload.sh', mem, maps)
    check('second unload is a no-op', r.returncode == 0 and 'not loaded' in r.stdout, r.stdout + r.stderr)
    stop.set(); t.join()
    print('ALL PASS' if ok else 'FAILURES'); sys.exit(0 if ok else 1)


if __name__ == '__main__':
    main()
