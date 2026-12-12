"""Cross-build the programs that run on the camera, outside its main app.

    build_camera.py [NAME...]   writes e30_rtspd, e30_rec, e30_motion, e30_fill, e30_flight, e30_jwalk, e30_jflush, e30_oomtest, e30_kpatch and e30_stub (or only the NAMEs given, which may also be the FDK programs) to ~/.local/state/eufy-e30/build

Static MIPS32r2 little-endian binaries (musl, zig; tools/fetch.py gets zig). The
image needs none of the FDK-AAC programs (e30_rtspd-lc, e30_rec-pcm, eld_tool):
they are test tools, built only when named and when the FDK-AAC library is already built there
(fdk-mips/libfdk-enc.a). Nothing is copied to the camera.
"""
import hashlib, os, subprocess, sys
from pathlib import Path

REPO = Path(__file__).resolve().parent.parent
B = Path.home() / '.local/state/eufy-e30/build'
ZIG = B / 'zig/zig-aarch64-macos-0.14.1/zig'
FDK_PROGRAMS = {'e30_rtspd-lc', 'e30_rec-pcm', 'eld_tool'}
FDK = B / 'src/fdk-aac-2.0.3'
TARGET = ['-target', 'mipsel-linux.3.10-musleabi', '-mcpu=mips32r2', '-msoft-float']
INC = ['-isystem', f'{FDK}/libAACenc/include', '-isystem', f'{FDK}/libSYS/include']      # its headers warn; ours must not
LIB = B / 'fdk-mips/libfdk-enc.a'
MP4 = ['plain_mp4.c', 'mp4_packets.c', 'hevc_config.c', 'h264_dimensions.c']


def run(*a):
    r = subprocess.run(['nice', '-n', '19', str(ZIG), *map(str, a)], capture_output=True, text=True)
    if r.returncode: sys.exit(r.stderr[-3000:])


def cc(src, *flags):
    obj = B / 'obj' / (Path(src).name + ''.join(f for f in flags if f.startswith('-D')) + '.o')
    obj.parent.mkdir(exist_ok=True)
    warn = ['-w'] if src.startswith('third_party/') else ['-Wall', '-Wextra', '-Werror']
    run('cc', *TARGET, '-D_GNU_SOURCE', '-Os', '-ffunction-sections', '-fdata-sections', *warn, *flags, '-c', '-o', obj, REPO / src)
    return obj


def link(name, objs, cxx=False):
    out = B / name
    run('c++' if cxx else 'cc', *TARGET, '-static', '-s', '-Wl,--gc-sections', '-o', out, *objs, *([LIB] if cxx else []))
    print(f'{name}: {out.stat().st_size} bytes, sha256 {hashlib.sha256(out.read_bytes()).hexdigest()[:16]}…')


PROGRAMS = {
    'e30_rtspd': lambda: link('e30_rtspd', [cc('rtsp/e30_rtspd.c')]),
    'e30_rtspd-lc': lambda: link('e30_rtspd-lc', [cc('rtsp/e30_rtspd.c', '-DWITH_FDK', *INC)], cxx=True),
    'e30_rec': lambda: link('e30_rec', [cc('rtsp/e30_rec.c'), *[cc(f'third_party/eufy2k-recording/{f}') for f in MP4]]),
    'e30_rec-pcm': lambda: link('e30_rec-pcm', [cc('rtsp/e30_rec.c', '-DWITH_FDK', *INC),
                                                *[cc(f'third_party/eufy2k-recording/{f}') for f in MP4]], cxx=True),
    'e30_motion': lambda: link('e30_motion', [cc('rtsp/e30_motion.c', '-DWITH_ONVIF'), cc('rtsp/e30_onvif.c')]),
    'e30_fill': lambda: link('e30_fill', [cc('tools/e30_fill.c')]),
    'e30_flight': lambda: link('e30_flight', [cc('tools/e30_flight.c')]),
    'e30_jwalk': lambda: link('e30_jwalk', [cc('tools/e30_jwalk.c')]),
    'e30_jflush': lambda: link('e30_jflush', [cc('tools/e30_jflush.c')]),
    'e30_oomtest': lambda: link('e30_oomtest', [cc('tools/e30_oomtest.c')]),
    'e30_kpatch': lambda: link('e30_kpatch', [cc('tools/e30_kpatch.c')]),
    'e30_stub': lambda: link('e30_stub', [cc('tools/e30_stub.c')]),
    'eld_tool': lambda: link('eld_tool', [cc('tools/eld_tool.c', *INC), cc('audio/eld.c', *INC)], cxx=True),
}


def main():
    if not ZIG.exists():
        sys.path.insert(0, str(REPO / 'tools')); import fetch; fetch.zig()
    names = sys.argv[1:] or [n for n in PROGRAMS if n not in FDK_PROGRAMS]
    unknown = [n for n in names if n not in PROGRAMS]
    if unknown: sys.exit(f'unknown program: {" ".join(unknown)}')
    if FDK_PROGRAMS & set(names) and not LIB.exists(): sys.exit(f'{LIB} is missing')
    for n in names: PROGRAMS[n]()


if __name__ == '__main__':
    main()
