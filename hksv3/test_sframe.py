"""Check of sframe.c on the Mac: RFC 9605's test vectors (test_sframe.c), then Apple's suites and
per-stream step against sframe_ref.py, an independent implementation. Built with mbedtls.sh mac,
the camera's mbedTLS config.

    python3 -I hksv3/test_sframe.py WORK_DIR
"""
import os, subprocess, sys

HERE = os.path.dirname(os.path.abspath(__file__))
CASES = [  # suite, ssrc, kid, ctr, plaintext length
    (6, 0x12345678, 0x100, 0, 52), (6, 0x12345678, 0x100, 300, 52), (6, 0xdeadbeef, 0x100, 70000, 5000), (6, 0x77777777, 0x100, 1, 262144),
    (6, 0x01020304, 3, 9, 1), (6, 0x0a0b0c0d, 0x100, 7, 0), (8, 0xdeadbeef, 0x100, 7, 160), (8, 0x5eed5eed, 0x100, 123456, 3),
    (7, 0x11111111, 0x101, 2, 33)]

def main():
    work = sys.argv[1]; os.makedirs(work, exist_ok=True)
    exe = os.path.join(work, 'test_sframe')
    lib = subprocess.run([os.path.join(HERE, 'mbedtls.sh'), 'mac'], capture_output=True, text=True, check=True).stdout.strip()
    subprocess.run(['cc', '-O2', '-Wall', '-Wextra', '-Werror', '-I' + os.path.join(os.path.dirname(lib), 'mbedtls-3.6.2', 'include'), '-I' + HERE,
                    '-DMBEDTLS_CONFIG_FILE="hk3_mbedtls_config.h"', '-o', exe, os.path.join(HERE, 'test_sframe.c'), os.path.join(HERE, 'sframe.c'),
                    os.path.join(lib, 'libmbedtls.a')], check=True)
    r = subprocess.run([exe], capture_output=True, text=True); print(r.stdout.strip())
    ok = r.returncode == 0
    group = bytes(range(32)).hex()
    for suite, ssrc, kid, ctr, n in CASES:
        pt = os.urandom(n).hex()
        args = [group, hex(ssrc), hex(kid), str(ctr), str(suite), pt]
        c = subprocess.run([exe, 'apple', *args], capture_output=True, text=True)
        ref = subprocess.run([sys.executable, '-I', os.path.join(HERE, 'sframe_ref.py'), *args], capture_output=True, text=True, check=True)
        same = c.returncode == 0 and c.stdout.split() == ref.stdout.split()
        print('%s Apple suite %#06x ssrc %08x kid %#x ctr %d, %d bytes: base, key, salt and SFrame match the reference%s' % (
            'ok  ' if same else 'FAIL', suite, ssrc, kid, ctr, n, '' if c.returncode == 0 else ' (and decrypts)'))
        ok &= same
    print('all passed' if ok else 'SOME FAILED')
    return 0 if ok else 1

if __name__ == '__main__':
    sys.exit(main())
