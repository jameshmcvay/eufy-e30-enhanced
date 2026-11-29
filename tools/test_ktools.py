"""Mac tests for tools/e30_oomtest.c and tools/e30_kpatch.c against made-up /proc and /dev/mem files.

    test_ktools.py PATH_TO_OOMTEST_HOST PATH_TO_KPATCH_HOST

e30_oomtest runs as an ordinary task here (--prio 0): the fork loop, spotting
reserves and timing their release, one that is never released, the app
disappearing, and refusing a zone it cannot recognise; and --observe, which
forks nothing and only logs reserves, releases, held reserves and the app. e30_kpatch: check, apply, revert, exactly one byte changed, and
refusing another kernel or unexpected bytes. Real-time priority, the real
reserve and the real kernel are tried on the camera.
"""
import os, struct, subprocess, sys, tempfile, time
from pathlib import Path

ZONE, SITE = 0x6654c0, 0xae040
ORIGINAL = bytes.fromhex('25384000 0c00e28e 0140422c 05004010')
VERSION = 'Linux version 4.4.94 (iotbuild@52b71a886696) (gcc version 7.2.0) #1 SMP PREEMPT Mon Oct 13 11:24:14 CST 2025\n'


def poke(path, addr, data):
    with open(path, 'r+b' if path.exists() else 'wb') as f: f.seek(addr); f.write(data)


def main():
    oomtest, kpatch = sys.argv[1], sys.argv[2]
    ok = True
    def check(name, cond):
        nonlocal ok
        ok &= bool(cond); print(('PASS ' if cond else 'FAIL ') + name)
    tmp = Path(tempfile.mkdtemp(prefix='e30k-', dir='/tmp')); proc, mem, log = tmp / 'proc', tmp / 'devmem', tmp / 'oom.log'
    (proc / '555').mkdir(parents=True)
    (proc / '555/comm').write_text('baize_eufy\n')
    (proc / 'zoneinfo').write_text('Node 0, zone   Normal\n  pages free     2000\n        min      1280\n        low      1600\n        high     1920\n')
    (proc / 'meminfo').write_text('MemTotal: 124480 kB\nMemFree: 7000 kB\nCached: 50000 kB\n')
    (proc / 'version').write_text(VERSION)
    def zone(reserved, marks=(1280, 1600, 1920)): poke(mem, ZONE, struct.pack('<4I', *marks, reserved))
    zone(0)
    base = [oomtest, '--prio', '0', '--proc', str(proc), '--devmem', str(mem), '--log', str(log)]

    r = subprocess.run(base + ['--seconds', '1', '--gap-us', '2000'], capture_output=True, text=True, timeout=20)
    end = r.stdout.splitlines()[-1]
    check('no reserve: exit 3 after forking for the whole time', r.returncode == 3 and 'reserves seen 0, released 0' in end
          and int(end.split('end: ')[1].split()[0]) > 20)
    check('start line names the app and the low mark', 'start prio=0' in r.stdout and 'low=1600 pages' in r.stdout and 'baize_eufy=555' in r.stdout)

    log.unlink()
    p = subprocess.Popen(base + ['--seconds', '3', '--watch-s', '5'], stdout=subprocess.PIPE, text=True)
    time.sleep(0.6); zone(16384)
    time.sleep(0.5); zone(0)
    time.sleep(0.5); zone(16384)
    time.sleep(0.3); zone(0)
    out, _ = p.communicate(timeout=20)
    end = out.splitlines()[-1]
    check('each reserve is seen and its release timed, and forking goes on', p.returncode == 0 and out.count('RESERVED: seen by') == 2
          and out.count('RELEASED within') == 2 and 'reserves seen 2, released 2' in end and 'reserved now 0' in end)
    check('the end line says the app is alive', end.endswith('baize_eufy=alive'))
    check('every line is in the log file too', log.read_text() == out)

    p = subprocess.Popen(base + ['--seconds', '10', '--watch-s', '2.5'], stdout=subprocess.PIPE, text=True)
    time.sleep(0.5); zone(16384)
    time.sleep(1.3); os.rename(proc / '555', proc / '999')
    out, _ = p.communicate(timeout=20)
    check('a reserve that is not released ends the run with exit 4', p.returncode == 4 and 'RELEASED' not in out and 'reserves seen 1, released 0' in out)
    check('while it is held the app is reported, alive then gone', 'held t=1 s reserved=16384' in out and 'baize_eufy=alive' in out
          and out.splitlines()[-1].endswith('baize_eufy=GONE'))
    os.rename(proc / '999', proc / '555')

    zone(0, marks=(1280, 1600, 1921))
    r = subprocess.run(base + ['--seconds', '1'], capture_output=True, text=True, timeout=20)
    check('a zone that does not match /proc/zoneinfo: exit 1, no forking', r.returncode == 1 and 'cannot find the zone' in r.stdout and 'start' not in r.stdout)
    zone(16384)
    r = subprocess.run(base + ['--seconds', '1'], capture_output=True, text=True, timeout=20)
    check('a block already reserved: exit 1', r.returncode == 1 and 'already reserved' in r.stdout)
    r = subprocess.run([oomtest, '--prio', '100'], capture_output=True, text=True, timeout=20)
    check('oomtest: bad arguments are a usage error', r.returncode == 2 and 'usage' in r.stderr)

    zone(0)
    log.unlink()
    p = subprocess.Popen(base[:1] + ['--observe', '5', '--summary-s', '1'] + base[1:], stdout=subprocess.PIPE, text=True)
    time.sleep(0.4); zone(16384); time.sleep(0.06); zone(0)
    time.sleep(0.4); zone(16384); time.sleep(0.03); zone(0)
    time.sleep(0.4); zone(16384)
    time.sleep(10.6); os.rename(proc / '555', proc / '999'); (proc / '999/comm').write_text('sh\n')
    time.sleep(0.3); (proc / '777').mkdir(); (proc / '777/comm').write_text('baize_eufy\n')
    time.sleep(0.3); zone(0)
    time.sleep(0.3); p.send_signal(15)
    out, _ = p.communicate(timeout=20)
    lines = out.splitlines()
    rel = [float(l.split('RELEASED within ')[1].split()[0]) for l in lines if 'RELEASED within' in l]
    check('observe: forks nothing and says so at the start', 'observe poll_ms=5.0' in lines[0] and 'start prio' not in out)
    check('observe: each reserve and release logged, timed to a few ms', out.count('RESERVED 16384 pages (#') == 3
          and len(rel) == 3 and 40 < rel[0] < 120 and 15 < rel[1] < 90 and rel[2] > 10000)
    check('observe: a held reserve is reported every 10 s with the app', 'HELD for 10 s, 16384 pages' in out and 'baize_eufy=alive' in out)
    check('observe: the app going and coming back under a new pid', 'baize_eufy (pid 555) is GONE' in out and 'baize_eufy is pid 777' in out)
    check('observe: summaries while it runs', sum('summary: reserves' in l for l in lines) >= 8)
    check('observe: SIGTERM ends it with the totals', p.returncode == 0 and lines[-1].startswith(lines[-1].split(' end:')[0]) and ' end: ' in lines[-1]
          and 'reserves 3, released 3' in lines[-1] and log.read_text() == out)
    import shutil; shutil.rmtree(proc / '777'); os.rename(proc / '999', proc / '555'); (proc / '555/comm').write_text('baize_eufy\n')
    zone(16384)
    r = subprocess.run(base[:1] + ['--observe', '5', '--seconds', '0.3'] + base[1:], capture_output=True, text=True, timeout=20)
    check('observe: a reserve already there at start is counted, and --seconds ends it', r.returncode == 0
          and 'RESERVED already at start: 16384 pages' in r.stdout and 'reserves 1, released 0' in r.stdout)
    zone(0)

    poke(mem, SITE - 16, bytes(16) + ORIGINAL + bytes(16))
    before = mem.read_bytes()
    k = lambda *a: subprocess.run([kpatch, *a, '--devmem', str(mem), '--proc', str(proc)], capture_output=True, text=True, timeout=20)
    r = k('check'); check('kpatch check on the shipped bytes says original', r.returncode == 0 and r.stdout.strip() == 'original')
    r = k('apply'); after = mem.read_bytes()
    diff = [i for i in range(len(before)) if before[i] != after[i]]
    check('apply changes exactly one byte, 0x40 to 0x00 at 0x800ae049', r.returncode == 0 and 'applied' in r.stdout
          and diff == [SITE + 9] and before[SITE + 9] == 0x40 and after[SITE + 9] == 0)
    check('the instruction is now sltiu v0, v0, 1', struct.unpack_from('<I', after, SITE + 8)[0] == 0x2c420001)
    r = k('check'); check('check then says patched', r.stdout.strip() == 'patched')
    r = k('apply'); check('apply twice is harmless', r.returncode == 0 and 'already patched' in r.stdout and mem.read_bytes() == after)
    r = k('revert'); check('revert restores the shipped bytes', r.returncode == 0 and 'reverted' in r.stdout and mem.read_bytes() == before)
    (proc / 'version').write_text(VERSION.replace('Oct 13', 'Oct 14'))
    r = k('apply'); check('another kernel build is refused and nothing is written', r.returncode == 1 and mem.read_bytes() == before)
    (proc / 'version').write_text(VERSION)
    poke(mem, SITE + 4, b'\x0d')
    odd = mem.read_bytes()
    r = k('apply'); check('unexpected bytes are refused and nothing is written', r.returncode == 1 and 'unexpected bytes' in r.stderr and mem.read_bytes() == odd)
    r = subprocess.run([kpatch, 'explode'], capture_output=True, text=True)
    check('kpatch: an unknown verb is a usage error', r.returncode == 2 and 'usage' in r.stderr)
    print('ALL PASS' if ok else 'SOME FAILED')
    return 0 if ok else 1


if __name__ == '__main__':
    sys.exit(main())
