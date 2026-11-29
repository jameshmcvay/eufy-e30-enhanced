"""Build the key-only Dropbear used on the E30 (static, MIPS32r2 little-endian, musl).

Same pinned source, compiler and options as the Indoor Cam 2K project, read from
its download cache. One difference: root's home is /run/e30-ssh. Dropbear walks
up from authorized_keys checking ownership until it reaches the home directory,
and on this camera both / (uid 1000) and /tmp (world-writable) fail that check.

    build_dropbear.py        # writes ~/.local/state/eufy-e30/build/dropbearmulti
"""
import hashlib, os, shlex, shutil, subprocess, sys, tarfile
from pathlib import Path

CACHE = Path.home() / '.cache/eufy-installer-v1'
PINNED = {'dropbear-2026.94.tar.bz2': 'e098034a843699200c8c977a991fff73159735bf795d5f72ef672c41a6b1ae81'}
OUT = Path.home() / '.local/state/eufy-e30/build'
HOME_DIR = '/run/e30-ssh'
LOCALOPTIONS = '''/* Key-only server; no password or forwarding code is compiled. */
#define DROPBEAR_SVR_PASSWORD_AUTH 0
#define DROPBEAR_SVR_PAM_AUTH 0
#define DROPBEAR_SVR_PUBKEY_AUTH 1
#define DROPBEAR_SVR_AGENTFWD 0
#define DROPBEAR_SVR_LOCALTCPFWD 0
#define DROPBEAR_SVR_REMOTETCPFWD 0
#define DROPBEAR_SVR_LOCALSTREAMFWD 0
#define DROPBEAR_SVR_REMOTESTREAMFWD 0
#define DROPBEAR_X11FWD 0
#define DROPBEAR_SFTPSERVER 0
#define DROPBEAR_RSA 0
#define DROPBEAR_ECDSA 0
#define DROPBEAR_SK_KEYS 0
#define DROPBEAR_ED25519 1
#define MAX_UNAUTH_PER_IP 2
#define MAX_UNAUTH_CLIENTS 4
#define MAX_AUTH_TRIES 3
#define MAX_PUBKEY_QUERIES 3
#define DO_MOTD 0
'''


def sha(p): return hashlib.sha256(Path(p).read_bytes()).hexdigest()


def main():
    sys.path.insert(0, str(Path(__file__).resolve().parent)); import fetch
    tarball = fetch.fetch('dropbear-2026.94.tar.bz2'); fetch.fetch('zig-aarch64-macos-0.14.1.tar.xz')
    if sha(tarball) != PINNED[tarball.name]: sys.exit('Dropbear source archive does not match its pinned hash.')
    work = OUT / 'dropbear-build'
    if work.exists(): shutil.rmtree(work)
    work.mkdir(parents=True)
    with tarfile.open(tarball) as t: t.extractall(work, filter='data')
    with tarfile.open(CACHE / 'zig-aarch64-macos-0.14.1.tar.xz') as t: t.extractall(work, filter='data')
    zig = work / 'zig-aarch64-macos-0.14.1/zig'; drop = work / 'dropbear-2026.94'
    (drop / 'localoptions.h').write_text(LOCALOPTIONS)
    src = drop / 'src/common-session.c'; body = src.read_text()
    old = '\tses.authstate.pw_dir = m_strdup(pw->pw_dir);'
    if body.count(old) != 1: sys.exit('Dropbear source layout changed.')
    src.write_text(body.replace(old, f'\tses.authstate.pw_dir = m_strdup(pw->pw_uid == 0 ? "{HOME_DIR}" : pw->pw_dir);'))
    cc = work / 'cc'
    cc.write_text('#!/bin/sh\nexec ' + shlex.quote(str(zig)) + ' cc -target mipsel-linux.3.10-musleabi -mcpu=mips32r2 -msoft-float "$@"\n'); cc.chmod(0o700)
    for name in ('ar', 'ranlib'):
        w = work / name; w.write_text('#!/bin/sh\nexec ' + shlex.quote(str(zig)) + ' ' + name + ' "$@"\n'); w.chmod(0o700)
    env = dict(os.environ, CC=shlex.quote(str(cc)), AR=shlex.quote(str(work / 'ar')), RANLIB=shlex.quote(str(work / 'ranlib')),
               CFLAGS='-Os', LDFLAGS='-static -Wl,--build-id=none -Wl,-s', SOURCE_DATE_EPOCH='1784813578')
    run = lambda a: subprocess.run(a, cwd=drop, env=env, check=True, capture_output=True, text=True)
    run(['./configure', '--host=mipsel-linux-musl', '--enable-static', '--disable-zlib', '--disable-lastlog',
         '--disable-utmp', '--disable-utmpx', '--disable-wtmp', '--disable-wtmpx'])
    run(['make', '-j1', 'PROGRAMS=dropbear dropbearkey', 'MULTI=1'])
    out = OUT / 'dropbearmulti'; shutil.copyfile(drop / 'dropbearmulti', out); os.chmod(out, 0o755)
    shutil.rmtree(work)
    print(f'{out}\n  {out.stat().st_size} bytes, sha256 {sha(out)}, root home {HOME_DIR}')


if __name__ == '__main__':
    main()
