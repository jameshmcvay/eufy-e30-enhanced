"""Mac test for tools/e30_flight.c against a made-up /proc, kernel log and guard memory.

    test_flight.py PATH_TO_HOST_BUILD

Covers the line fields, D-state tasks, guard's globals and main-frame locals,
new kernel records only once, pids written on change, a guard restart, a
missing card, the high-atomic reserve (counter and block count, and a zone
that does not match /proc/zoneinfo) and a clean stop. Nothing here touches a
camera.
"""
import os, re, signal, struct, subprocess, sys, tempfile, time
from pathlib import Path

STACK_LO, STACK_HI = 0x7fe00000, 0x7fe21000
FRAME = 0x7fe20c00
ZONE = 0x6654c0


def stat(pid, comm, state): return f'{pid} ({comm}) {state} 1 1 1 0 -1 4194560 0 0 0 0 0 0 0 0 20 0 1 0 100 0 0\n'


def task(proc, pid, tid, comm, state, wchan=None):
    t = proc / str(pid) / 'task' / str(tid); t.mkdir(parents=True, exist_ok=True)
    (t / 'stat').write_text(stat(tid, comm, state))
    if wchan: (t / 'wchan').write_text(wchan)


def put(f, addr, data): f.seek(addr); f.write(data)


def guard_mem(path, hb=1234, miss=2, apps=(0, 0, 1, 0, 0, 0), argv0=b'/system/bin/guard'):
    with open(path, 'wb') as f:
        for addr, v in ((0x414d90, 1), (0x414ea0, 0), (0x414ea4, 0), (0x414ea8, hb), (0x414eac, 0)):
            put(f, addr, struct.pack('<I', v))
        put(f, FRAME + 0x30, struct.pack('<II', max(hb - 4, 0), miss))
        put(f, FRAME + 0x40, struct.pack('<6I', *apps))
        put(f, FRAME + 0x6c, struct.pack('<III', 0x777dd820, 1, FRAME + 0x200))
        put(f, FRAME + 0x200, struct.pack('<II', FRAME + 0x300, 0))
        put(f, FRAME + 0x300, argv0 + b'\0')
        upper = FRAME + 0x12c                                # as on the camera: argc/argv above main, ra = main
        put(f, upper + 0x30, struct.pack('<II', 0, 11))
        put(f, upper + 0x40, struct.pack('<6I', 0, 13, 0, 14, 0, 4207616))
        put(f, upper + 0x6c, struct.pack('<III', 0x403400, 1, FRAME + 0x200))
        lower = FRAME - 0x400                                # a lower frame that also looks like main
        put(f, lower + 0x30, struct.pack('<II', 7, 99))
        put(f, lower + 0x6c, struct.pack('<III', 0x777dd820, 1, FRAME + 0x200))
        put(f, STACK_HI - 4, b'\0\0\0\0')


def devmem(path, reserved=0, marks=(1280, 1600, 1920)):
    with open(path, 'wb') as f: put(f, ZONE, struct.pack('<4I', *marks, reserved))


def pagetypeinfo(proc, blocks):
    (proc / 'pagetypeinfo').write_text(
        'Page block order: 14\nPages per block:  16384\n\n'
        'Free pages count per migrate type at order       0      1      2 \n'
        'Node    0, zone   Normal, type    Unmovable      1    543    443 \n'
        'Node    0, zone   Normal, type   HighAtomic    938    670    421 \n\n'
        'Number of blocks type     Unmovable      Movable  Reclaimable   HighAtomic \n'
        f'Node 0, zone   Normal            2            1            0            {blocks} \n')


def main():
    tmp = Path(tempfile.mkdtemp(prefix='e30f-', dir='/tmp'))
    proc, card, out, kmsg, mem = tmp / 'proc', tmp / 'card', tmp / 'card' / 'flight', tmp / 'kmsg', tmp / 'devmem'
    ok = True
    def check(name, cond):
        nonlocal ok
        ok &= bool(cond); print(('PASS ' if cond else 'FAIL ') + name)

    (proc / 'sys/kernel/random').mkdir(parents=True); card.mkdir()
    (proc / 'sys/kernel/random/boot_id').write_text('0123abcd-4567-89ab-cdef-0123456789ab\n')
    (proc / 'uptime').write_text('123.45 100.00\n')
    (proc / 'loadavg').write_text('1.20 0.80 0.50 2/250 1234\n')
    (proc / 'meminfo').write_text('MemTotal: 112000 kB\nMemFree: 7000 kB\nMemAvailable: 30000 kB\n'
                                  'Buffers: 100 kB\nSwapCached: 9 kB\nCached: 21000 kB\nDirty: 300 kB\n'
                                  'Writeback: 40 kB\nSlab: 5000 kB\n')
    (proc / 'zoneinfo').write_text('Node 0, zone   Normal\n  pages free     18281\n        min      1280\n'
                                   '        low      1600\n        high     1920\n        scanned  0\n'
                                   '        managed  31120\n    nr_free_pages 18281\n')
    pagetypeinfo(proc, 0); devmem(mem)
    task(proc, 2, 2, 'jbd2/mmcblk0p1-8', 'D', 'jbd2_journal_commit_transaction')
    task(proc, 555, 555, 'baize_eufy', 'S')
    task(proc, 555, 600, 'rec thread', 'D', 'jbd2_log_wait_commit')
    task(proc, 555, 601, 'a (b) c', 'D')
    task(proc, 556, 556, 'guard', 'S')
    task(proc, 700, 700, 'e30_rec', 'R'); task(proc, 701, 701, 'e30_rec', 'S')
    (proc / '556/maps').write_text(f'00400000-00405000 r-xp 00000000 1f:03 12 /system/bin/guard\n'
                                   f'00414000-00415000 rw-p 00004000 1f:03 14 /system/bin/guard\n'
                                   f'77780000-777e0000 r-xp 00000000 1f:02 33 /lib/libuClibc-0.9.33.2.so\n'
                                   f'{STACK_LO:08x}-{STACK_HI:08x} rwxp 00000000 00:00 0          [stack]\n')
    guard_mem(proc / '556/mem')
    kmsg.write_bytes(b'6,100,5304931,-;EXT4-fs (mmcblk0p1): mounted filesystem with ordered data mode. Opts: barrier\n'
                     b' SUBSYSTEM=block\n 4,101,9932005,-;not a record\n'
                     b'4,102,9945281,-;tab\there\n')

    args = [sys.argv[1], '--out', str(out), '--card', str(card), '--proc', str(proc), '--kmsg', str(kmsg), '--devmem', str(mem)]
    r = subprocess.run(args + ['--count', '3', '--period-ms', '150'], capture_output=True, text=True, timeout=20)
    files = sorted(out.glob('flight-*.log'))
    check('exits 0 and makes one file named by UTC time and boot id',
          r.returncode == 0 and len(files) == 1 and re.fullmatch(r'flight-\d{8}T\d{6}Z-0123abcd\.log', files[0].name))
    lines = files[0].read_text().splitlines()
    ticks = [l for l in lines if ' up=' in l]
    check('a start line, three samples and a stop line', 'start e30_flight' in lines[0] and len(ticks) == 3 and lines[-1].endswith(' stop'))
    t = ticks[0]
    for want in ('up=123.45', 'load=1.20,0.80,0.50,2/250', 'free=7000', 'avail=30000', 'cached=21000', 'dirty=300',
                 'wb=40', 'slab=5000', 'hb=1234 rflag=0 reason=0 wd_off=0 grun=1', 'hb_seen=1230 miss=2 app_miss=0,0,1,0,0,0'):
        check(f'sample has {want}', f' {want}' in t)
    check('card space is a number', re.search(r' card_free_mb=\d+ ', t))
    check('reserve counter on every sample, block count on the first only',
          ' ha_res=0 ha_blocks=0 ' in t and ' ha_res=0 D=' in ticks[1] and 'ha_blocks' not in ticks[1] + ticks[2])
    check('D-state tasks with wchan, odd names and kernel threads',
          '2/2:jbd2/mmcblk0p1-8:jbd2_journal_commit_transaction' in t and '555/600:rec thread:jbd2_log_wait_commit' in t
          and '555/601:a (b) c:?' in t and 'tasks=7' in t)
    pid_lines = [l for l in lines if ' pids ' in l]
    check('pids written once while unchanged, both e30_rec listed',
          len(pid_lines) == 1 and 'baize_eufy=555' in pid_lines[0] and 'guard=556' in pid_lines[0]
          and re.search(r'e30_rec=70[01]\+70[01]', pid_lines[0]) and 'homekit=-' in pid_lines[0])
    k = [l for l in lines if l.startswith('K ')]
    check('kernel records once, with times, dictionary lines skipped, control characters blanked',
          k == ['K 5.304931 EXT4-fs (mmcblk0p1): mounted filesystem with ordered data mode. Opts: barrier',
                'K 9.945281 tab here'])

    p = subprocess.Popen(args + ['--period-ms', '150'], stderr=subprocess.PIPE, text=True)
    time.sleep(0.5)
    with open(kmsg, 'ab') as f: f.write(b'3,103,20000001,-;mmc0: Timeout waiting for hardware interrupt.\n')
    guard_mem(proc / '556/mem', hb=1300, miss=5, apps=(2, 0, 0, 0, 0, 0))
    pagetypeinfo(proc, 1); devmem(mem, reserved=16384)
    time.sleep(0.5)
    pagetypeinfo(proc, 0); devmem(mem)
    (proc / '556/task/556/stat').unlink(); (proc / '556/task/556').rmdir()
    task(proc, 557, 557, 'guard', 'S'); os.rename(proc / '556/maps', proc / '557/maps'); os.rename(proc / '556/mem', proc / '557/mem')
    guard_mem(proc / '557/mem', hb=3, miss=0, apps=(0,) * 6, argv0=b'guard')
    time.sleep(0.5)
    card_saved = tmp / 'card-away'; os.rename(card, card_saved)
    time.sleep(0.4)
    os.rename(card_saved, card)
    time.sleep(0.4)
    p.send_signal(signal.SIGTERM)
    p.wait(timeout=5)
    files = sorted(out.glob('flight-*.log'))
    text = '\n'.join(f.read_text() for f in files)
    lines = text.splitlines()
    check('SIGTERM stops it cleanly', p.returncode == 0 and lines[-1].endswith(' stop'))
    check('a new kernel record shows up once', text.count('K 20.000001 mmc0: Timeout waiting for hardware interrupt.') == 1)
    check('guard counters follow its memory', ' hb=1300 ' in text and 'hb_seen=1296 miss=5 app_miss=2,0,0,0,0,0' in text)
    check('a restarted guard is found again', 'guard=557' in text and ' hb=3 ' in text and 'hb_seen=0 miss=0' in text)
    check('a missing card is reported and the file picks up again afterwards',
          ' card_free_mb=? ' in text and re.search(r' card_free_mb=\d+ .*\n.*stop$', text))
    took = text.find(' ha_res=16384 ha_blocks=1 '); back = text.find(' ha_res=0 ha_blocks=0 ', took)
    check('a reserved block shows at once, and its release too', 0 < took < back)
    for label, setup in (('a zone that does not match /proc/zoneinfo', lambda: devmem(mem, reserved=16384, marks=(1280, 1600, 9999))),
                         ('no /dev/mem', lambda: mem.unlink())):
        setup()
        for f in out.glob('flight-*.log'): f.unlink()
        subprocess.run(args + ['--count', '2', '--period-ms', '150'], capture_output=True, text=True, timeout=20)
        t = '\n'.join(f.read_text() for f in out.glob('flight-*.log'))
        check(f'{label}: counter not trusted, block count still read', t.count(' ha_res=? ') == 2 and ' ha_res=? ha_blocks=0 ' in t)
    r = subprocess.run([sys.argv[1]], capture_output=True, text=True)
    check('no --out is a usage error', r.returncode == 2 and 'usage' in r.stderr)
    print('ALL PASS' if ok else 'SOME FAILED')
    return 0 if ok else 1


if __name__ == '__main__':
    sys.exit(main())
