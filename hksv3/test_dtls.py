"""Check of dtls.c on the Mac: the in-memory tests (test_dtls.c), then OpenSSL's s_client as the
DTLS client over UDP. OpenSSL must accept the camera's certificate by its fingerprint, dtls.c must
accept OpenSSL's, and the SRTP keys dtls.c exports must equal OpenSSL's EXTRACTOR-dtls_srtp output.

    python3 -I hksv3/test_dtls.py WORK_DIR
"""
import os, re, socket, subprocess, sys

HERE = os.path.dirname(os.path.abspath(__file__))
OPENSSL = '/opt/homebrew/bin/openssl'

def build(work):
    lib = subprocess.run([os.path.join(HERE, 'mbedtls.sh'), 'mac'], capture_output=True, text=True, check=True).stdout.strip()
    exe = os.path.join(work, 'test_dtls')
    subprocess.run(['cc', '-O2', '-Wall', '-Wextra', '-Werror', '-I' + os.path.join(os.path.dirname(lib), 'mbedtls-3.6.2', 'include'),
                    '-I' + HERE, '-DMBEDTLS_CONFIG_FILE="hk3_mbedtls_config.h"', '-o', exe, os.path.join(HERE, 'test_dtls.c'),
                    os.path.join(HERE, 'dtls.c'), os.path.join(lib, 'libmbedtls.a')], check=True)
    return exe

def fingerprint_of(pem):
    der = subprocess.run([OPENSSL, 'x509', '-outform', 'DER'], input=pem, capture_output=True, check=True).stdout
    import hashlib
    return 'sha-256 ' + ':'.join('%02X' % b for b in hashlib.sha256(der).digest())

def main():
    work = sys.argv[1]; os.makedirs(work, exist_ok=True)
    exe = build(work)
    r = subprocess.run([exe], capture_output=True, text=True); print(r.stdout.strip())
    ok = r.returncode == 0

    key, crt = os.path.join(work, 'peer.key'), os.path.join(work, 'peer.crt')
    subprocess.run([OPENSSL, 'req', '-x509', '-newkey', 'ec', '-pkeyopt', 'ec_paramgen_curve:P-256', '-nodes', '-subj', '/CN=peer',
                    '-days', '1', '-keyout', key, '-out', crt], capture_output=True, check=True)
    peer_fp = fingerprint_of(open(crt, 'rb').read())
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM); s.bind(('127.0.0.1', 0)); port = s.getsockname()[1]; s.close()
    server = subprocess.Popen([exe, 'serve', str(port), peer_fp], stdout=subprocess.PIPE, text=True)
    camera_fp = server.stdout.readline().strip()
    client = subprocess.run([OPENSSL, 's_client', '-dtls1_2', '-connect', '127.0.0.1:%d' % port, '-cert', crt, '-key', key,
                             '-use_srtp', 'SRTP_AES128_CM_SHA1_80', '-keymatexport', 'EXTRACTOR-dtls_srtp', '-keymatexportlen', '60',
                             '-showcerts'], input=b'', capture_output=True, timeout=20)
    out = client.stdout.decode(errors='replace')
    keys = server.communicate(timeout=20)[0].strip()
    pem = re.search(r'-----BEGIN CERTIFICATE-----.*?-----END CERTIFICATE-----\n', out, re.S)
    material = re.search(r'Keying material: ([0-9A-F]+)', out)
    checks = [
        (pem is not None and fingerprint_of(pem.group(0).encode()) == camera_fp, "OpenSSL: the camera's certificate has the fingerprint dtls.c gives for the SDP"),
        ('SRTP Extension negotiated, profile=SRTP_AES128_CM_SHA1_80' in out, 'OpenSSL: SRTP_AES128_CM_SHA1_80 negotiated'),
        (server.returncode == 0 and re.fullmatch(r'[0-9a-f]{120}', keys or '') is not None, "dtls.c accepts OpenSSL's certificate and exports keys"),
        (material is not None and material.group(1).lower() == keys, "the SRTP keys match OpenSSL's EXTRACTOR-dtls_srtp, in RFC 5764's order"),
    ]
    for good, what in checks:
        print('%s %s' % ('ok  ' if good else 'FAIL', what)); ok &= good
    if not ok:
        print(keys); print(out[-1500:]); print(client.stderr.decode(errors='replace')[-800:])
    print('all passed' if ok else 'SOME FAILED')
    return 0 if ok else 1

if __name__ == '__main__':
    sys.exit(main())
