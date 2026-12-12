#!/usr/bin/env python3
"""Build the 4K HomeKit programs the image carries: hk3.so, hk3tx (the lean build) and hk3fdk.

    build_hk3.py [--out DIR]

hk3fdk is linked against two of the camera's own libraries. They are taken from the flash
backup (libfdk-aac.so from the app partition, libuClibc from the root partition) and checked
against firmware 1.2.2.2's hashes. hksv3/build.sh then builds the three programs, with no
FDK-AAC of our own, and they go where build_appfs.py reads them (the build folder, or DIR).
"""
import argparse, hashlib, os, shutil, subprocess, sys, tempfile
from pathlib import Path

REPO = Path(__file__).resolve().parent.parent
B = Path.home() / '.local/state/eufy-e30/build'
# partition of the backup, path inside its squashfs, sha256
LIBS = {'libfdk-aac.so': ('mtd3-appfs.bin', 'lib/libfdk-aac.so', 'ad9bb75663d05f37074d234bfd707de020836509f3677756f9ed49d9a4f40a64'),
        'libuClibc-0.9.33.2.so': ('mtd2-root.bin', 'lib/libuClibc-0.9.33.2.so', '567a122755c51a12a85e730ab25f6edce9554f59cb41dcd8bdebe517e5791634')}


def sha(p): return hashlib.sha256(Path(p).read_bytes()).hexdigest()


def camera_libs(backup, dest):
    """The camera's libraries in dest, unpacked from the backup unless the right ones are already there."""
    dest.mkdir(parents=True, exist_ok=True)
    for name, (part, inside, want) in LIBS.items():
        if (dest / name).is_file() and sha(dest / name) == want: continue
        image = backup / part
        if not image.is_file(): sys.exit(f'{image} is missing: the flash backup of docs/INSTALL.md step 3 holds it.')
        with tempfile.TemporaryDirectory() as t:
            r = subprocess.run(['unsquashfs', '-no-progress', '-d', f'{t}/x', str(image), inside], capture_output=True, text=True)
            got = Path(t) / 'x' / inside
            if not got.is_file(): sys.exit(f'{inside} could not be unpacked from {image}: {r.stderr.strip()[-300:]}')
            if sha(got) != want: sys.exit(f'{inside} in {image} is not the one of firmware 1.2.2.2 (sha256 differs).')
            shutil.copyfile(got, dest / name)


def main():
    p = argparse.ArgumentParser(description=__doc__.splitlines()[0]); p.add_argument('--out', type=Path, default=B)
    a = p.parse_args()
    sys.path.insert(0, str(REPO / 'tools')); import build_appfs
    libs = B / 'camera-lib'; camera_libs(build_appfs.default_vendor().parent, libs)
    work = B / 'hk3-build'; work.mkdir(parents=True, exist_ok=True)
    env = dict(os.environ, HK3_LEAN='only', E30_CAMERA_LIB=str(libs))
    r = subprocess.run(['sh', str(REPO / 'hksv3/build.sh'), str(work / 'hk3.so')], env=env, capture_output=True, text=True)
    if r.returncode: sys.exit((r.stdout + r.stderr)[-3000:])
    a.out.mkdir(parents=True, exist_ok=True)
    for built, name in (('hk3.so', 'hk3.so'), ('hk3tx-lean', 'hk3tx'), ('hk3fdk', 'hk3fdk')):
        shutil.copyfile(work / built, a.out / name)
        print(f'{sha(a.out / name)}  {name}')


if __name__ == '__main__':
    main()
