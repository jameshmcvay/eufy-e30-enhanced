#!/usr/bin/env python3
"""Download the pinned build inputs into ~/.cache/eufy-installer-v1 and unpack zig.

    fetch.py        # zig 0.14.1 for Apple Silicon macOS and the Dropbear 2026.94 source

Each file is checked against its size and SHA-256 before use; one already in the
cache is reused when it matches.
"""
import hashlib, platform, shutil, sys, tarfile, urllib.request
from pathlib import Path

CACHE = Path.home() / '.cache/eufy-installer-v1'
ZIG_DIR = Path.home() / '.local/state/eufy-e30/build/zig'
SOURCES = {
    'zig-aarch64-macos-0.14.1.tar.xz': ('https://ziglang.org/download/0.14.1/zig-aarch64-macos-0.14.1.tar.xz', 45903552,
                                        '39f3dc5e79c22088ce878edc821dedb4ca5a1cd9f5ef915e9b3cc3053e8faefa'),
    'dropbear-2026.94.tar.bz2': ('https://dropbear.nl/mirror/releases/dropbear-2026.94.tar.bz2', 2386978,
                                 'e098034a843699200c8c977a991fff73159735bf795d5f72ef672c41a6b1ae81'),
}


def sha(p): return hashlib.sha256(Path(p).read_bytes()).hexdigest()


def fetch(name):
    url, size, want = SOURCES[name]; path = CACHE / name
    if path.exists() and path.stat().st_size == size and sha(path) == want: return path
    CACHE.mkdir(parents=True, exist_ok=True); part = path.with_suffix(path.suffix + '.part')
    print(f'downloading {url}', file=sys.stderr)
    with urllib.request.urlopen(url, timeout=60) as r, open(part, 'wb') as f: shutil.copyfileobj(r, f)
    if part.stat().st_size != size or sha(part) != want: part.unlink(); sys.exit(f'{name} does not match its pinned size and hash.')
    part.replace(path); return path


def zig():
    """The zig binary, unpacked once from the pinned archive."""
    if sys.platform != 'darwin' or platform.machine() != 'arm64': sys.exit('The pinned zig toolchain is for Apple Silicon macOS.')
    exe = ZIG_DIR / 'zig-aarch64-macos-0.14.1/zig'
    if not exe.exists():
        ZIG_DIR.mkdir(parents=True, exist_ok=True)
        with tarfile.open(fetch('zig-aarch64-macos-0.14.1.tar.xz')) as t: t.extractall(ZIG_DIR, filter='data')
    return exe


if __name__ == '__main__':
    for n in SOURCES: print(fetch(n))
    print(zig())
