#!/usr/bin/env python3
"""The stock app's bin/ folder for the tests: vendor/ when present, else unpacked once from the flash backup.

    vendor_bin.py    # prints the folder, or exits 1 when there is neither
"""
import shutil, subprocess, sys, tempfile
from pathlib import Path

REPO = Path(__file__).resolve().parent.parent
OUT = Path.home() / '.local/state/eufy-e30/build/vendor-appfs'


def tree():
    v = REPO / 'vendor/T8417_v1.2.2.2/appfs/bin'
    if v.is_dir(): return v
    if (OUT / 'bin/baize_eufy').exists(): return OUT / 'bin'
    sys.path.insert(0, str(REPO / 'tools')); import build_appfs
    backup = build_appfs.default_vendor()
    if not backup.exists(): return None
    with tempfile.TemporaryDirectory() as t:
        img = Path(t) / 'appfs.img'; img.write_bytes(build_appfs.stock_appfs(backup))
        if OUT.exists(): shutil.rmtree(OUT)
        subprocess.run(['unsquashfs', '-no-progress', '-d', str(OUT), str(img)], check=True, capture_output=True)
    return OUT / 'bin'


if __name__ == '__main__':
    t = tree()
    if not t: sys.exit(1)
    print(t)
