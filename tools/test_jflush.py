"""Mac test for tools/e30_jflush.c, built with -DFAKE_FREEZE (macOS has no FIFREEZE).

    test_jflush.py PATH_TO_FAKE_BUILD

Covers the period and count, a refused freeze, a thaw that fails twice before
it works, a missing card, bad arguments and SIGTERM during the wait. The real
freeze is tried on the camera.
"""
import os, signal, subprocess, sys, tempfile, time


def main():
    tool, ok = sys.argv[1], True
    def check(name, cond):
        nonlocal ok
        ok &= bool(cond); print(('PASS ' if cond else 'FAIL ') + name)
    card = tempfile.mkdtemp(prefix='e30q-', dir='/tmp')
    def run(*args, fake=''):
        t = time.time()
        r = subprocess.run([tool, '--card', card, *args], capture_output=True, text=True, timeout=20,
                           env={**os.environ, 'E30_FAKE': fake})
        return r, time.time() - t

    r, took = run('--every-s', '1', '--count', '2', fake='slow')
    lines = r.stderr.splitlines()
    check('two flushes, a period before each', r.returncode == 0 and len(lines) == 2 and 1.9 < took < 3.5)
    check('each line has the three times', all(l.startswith('e30_jflush: 20') and 'sync ' in l and 'freeze ' in l and ' thaw ' in l for l in lines))
    r, _ = run('--every-s', '1', '--count', '1', fake='freeze-fails')
    check('a refused freeze is reported and nothing is thawed', 'freeze failed (Resource busy)' in r.stderr and 'thaw' not in r.stderr)
    r, _ = run('--every-s', '1', '--count', '1', fake='thaw-fails-twice')
    check('a thaw that fails is retried until it works', 'after retries' in r.stderr and 'FAILED' not in r.stderr)
    r = subprocess.run([tool, '--card', card + '-missing', '--every-s', '1', '--count', '1'], capture_output=True, text=True, timeout=10)
    check('a missing card is reported', r.returncode == 0 and 'cannot open the card' in r.stderr)
    for bad in (['--every-s', '0'], ['--card'], ['--bogus', '1']):
        r = subprocess.run([tool, *bad], capture_output=True, text=True, timeout=10)
        check(f'bad arguments {bad} are a usage error', r.returncode == 2 and 'usage' in r.stderr)
    p = subprocess.Popen([tool, '--card', card, '--every-s', '300'], stderr=subprocess.PIPE, text=True)
    time.sleep(0.5); t = time.time(); p.send_signal(signal.SIGTERM); p.wait(timeout=5)
    check('SIGTERM during the wait ends it at once, with no flush', p.returncode == 0 and time.time() - t < 1.5 and p.stderr.read() == '')
    os.rmdir(card)
    print('ALL PASS' if ok else 'SOME FAILED')
    return 0 if ok else 1


if __name__ == '__main__':
    sys.exit(main())
