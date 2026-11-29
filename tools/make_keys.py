#!/usr/bin/env python3
"""Make the SSH keys the image and e30ctl use, in ~/.local/state/eufy-e30/ssh. Never overwrites a key.

    make_keys.py                       # your login key and the camera's host key (Dropbear format)
    make_keys.py --known-host ADDRESS  # also trust that host key at ADDRESS:2222 in ssh/known_hosts

The host key is made here, so the first connection needs no trust-on-first-use.
"""
import argparse, base64, os, struct, subprocess, sys, tempfile
from pathlib import Path

SSH = Path.home() / '.local/state/eufy-e30/ssh'


def string(b): return struct.pack('>I', len(b)) + b


def openssh_ed25519(path):
    """(seed+public 64 bytes, public blob) from an unencrypted OpenSSH ed25519 private key."""
    text = path.read_text().split('-----')[2]
    d = base64.b64decode(''.join(text.split()))
    if not d.startswith(b'openssh-key-v1\0'): sys.exit('unexpected ssh-keygen output')
    i = 15
    def take():
        nonlocal i; n = struct.unpack_from('>I', d, i)[0]; v = d[i + 4:i + 4 + n]; i += 4 + n; return v
    if take() != b'none' or take() != b'none': sys.exit('ssh-keygen made an encrypted key')
    take(); i += 4; pub = take(); priv = take()
    j = 8; n = struct.unpack_from('>I', priv, j)[0]; j += 4 + n          # skip the check ints and key type
    j += 4 + 32; n = struct.unpack_from('>I', priv, j)[0]; secret = priv[j + 4:j + 4 + n]
    if len(secret) != 64: sys.exit('unexpected ed25519 key length')
    return secret, pub


def keygen(path):
    subprocess.run(['ssh-keygen', '-q', '-t', 'ed25519', '-N', '', '-C', 'e30', '-f', str(path)], check=True)


def main():
    p = argparse.ArgumentParser(description=__doc__.splitlines()[0]); p.add_argument('--known-host')
    a = p.parse_args()
    SSH.mkdir(parents=True, exist_ok=True); os.chmod(SSH, 0o700)
    login = SSH / 'id_ed25519'
    if not login.exists(): keygen(login); print(f'made {login} and {login}.pub')
    host = SSH / 'ssh_host_ed25519_key'; host_pub = SSH / 'ssh_host_ed25519_key.pub'
    if not host.exists():
        with tempfile.TemporaryDirectory() as t:
            tmp = Path(t) / 'k'; keygen(tmp); secret, blob = openssh_ed25519(tmp)
        host.write_bytes(string(b'ssh-ed25519') + string(secret)); os.chmod(host, 0o600)
        host_pub.write_text('ssh-ed25519 ' + base64.b64encode(blob).decode() + ' e30-host\n')
        print(f'made {host} (Dropbear format) and {host_pub}')
    if a.known_host:
        known = SSH / 'known_hosts'; pub = host_pub.read_text().split()
        line = f'[{a.known_host}]:2222 {pub[0]} {pub[1]}'
        lines = known.read_text().splitlines() if known.exists() else []
        if line not in lines: known.write_text('\n'.join(lines + [line]) + '\n'); os.chmod(known, 0o600); print(f'trusted the host key at {a.known_host}:2222')


if __name__ == '__main__':
    main()
