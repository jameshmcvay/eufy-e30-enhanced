"""Build the in-app pieces into image/audiotap/: tap.bin (the capture wrapper) and call6.bin (the call stub).

Each is the .text of a freestanding MIPS32r2 object with no relocations in it,
so the bytes run from whatever address they are written to.
"""
import struct, subprocess, sys
from pathlib import Path

REPO = Path(__file__).resolve().parent.parent
ZIG = Path.home() / '.local/state/eufy-e30/build/zig/zig-aarch64-macos-0.14.1/zig'
OUT = REPO / 'image/audiotap'
FLAGS = ['-target', 'mipsel-freestanding-none', '-mcpu=mips32r2', '-msoft-float', '-ffreestanding',
         '-fno-pic', '-mno-abicalls', '-Os', '-Wall', '-c']


def text_of(obj):
    d = obj.read_bytes()
    shoff, shentsize, shnum, shstrndx = struct.unpack_from('<I', d, 0x20)[0], *struct.unpack_from('<HHH', d, 0x2e)
    secs = [struct.unpack_from('<10I', d, shoff + i * shentsize) for i in range(shnum)]
    name = lambda s: d[secs[shstrndx][4] + s[0]:].split(b'\0')[0].decode()
    names = [name(s) for s in secs]
    for s in secs:                      # SHT_REL / SHT_RELA whose target is .text
        if s[1] in (4, 9) and names[s[7]] == '.text': sys.exit(f'{obj.name}: relocations in .text')
    for bad in ('.data', '.rodata', '.bss', '.sdata', '.got'):
        if any(n.startswith(bad) and s[5] for n, s in zip(names, secs)): sys.exit(f'{obj.name}: has {bad}')
    t = secs[names.index('.text')]
    return d[t[4]:t[4] + t[5]]


def main():
    OUT.mkdir(parents=True, exist_ok=True)
    tmp = REPO / 'local/bin'; tmp.mkdir(parents=True, exist_ok=True)
    for src, out in (('audio_tap.c', 'tap.bin'), ('call6.S', 'call6.bin')):
        obj = tmp / (src + '.o')
        subprocess.run([str(ZIG), 'cc', *FLAGS, '-o', str(obj), str(REPO / 'inapp' / src)], check=True, capture_output=True)
        code = text_of(obj)
        (OUT / out).write_bytes(code)
        print(f'{out}: {len(code)} bytes')


def pipe():
    """The audio pipeline: several functions and static data, linked at a fixed address."""
    # The camera's app calls its own libfdk-aac.so.1, so the image is built against that generation's
    # headers (the set the 2K project pinned), not the 2.0 source used for the Mac tools.
    inc = [f"-I{Path.home() / '.cache/eufy-installer-v1/fdk-headers'}", '-DELD_FDK_V1']
    tmp = REPO / 'local/bin'; out = REPO / 'image/audiopipe'; out.mkdir(parents=True, exist_ok=True)
    objs = []
    for src, extra in (('inapp/audio_pipe_entry.S', []), ('inapp/audio_pipe.c', inc), ('inapp/audio_pipe_mem.c', []),
                       ('audio/eld.c', inc + ['-DELD_NO_DEFAULT_API'])):
        obj = tmp / ('pipe-' + Path(src).name + '.o')
        subprocess.run([str(ZIG), 'cc', *FLAGS, '-G0', *extra, '-o', str(obj), str(REPO / src)], check=True, capture_output=True)
        objs.append(str(obj))
    elf = tmp / 'audio_pipe.elf'
    subprocess.run([str(ZIG), 'cc', '-target', 'mipsel-freestanding-none', '-mcpu=mips32r2', '-msoft-float', '-nostdlib', '-static',
                    '-Wl,-T,' + str(REPO / 'inapp/audio_pipe.ld'), '-Wl,--build-id=none', '-Wl,--no-eh-frame-hdr', '-o', str(elf), *objs], check=True, capture_output=True)
    d = elf.read_bytes()                    # take the .image section and two symbols straight from the ELF
    shoff, shentsize, shnum, shstrndx = struct.unpack_from('<I', d, 0x20)[0], *struct.unpack_from('<HHH', d, 0x2e)
    secs = [struct.unpack_from('<10I', d, shoff + i * shentsize) for i in range(shnum)]
    names = [d[secs[shstrndx][4] + s[0]:].split(b'\0')[0].decode() for s in secs]
    img = secs[names.index('.image')]
    (out / 'pipe.bin').write_bytes(d[img[4]:img[4] + img[5]])
    sym = next(s for s in secs if s[1] == 2); strtab = secs[sym[6]]
    values = {}
    for o in range(sym[4], sym[4] + sym[5], 16):
        name_off, value = struct.unpack_from('<II', d, o)
        values[d[strtab[4] + name_off:].split(b'\0')[0].decode()] = value
    base, image_end, bss_end = 0x08000000, values['__image_end'], values['__bss_end']
    blob = (out / 'pipe.bin').read_bytes()
    blob += bytes(-len(blob) % 4); (out / 'pipe.bin').write_bytes(blob)
    assert values['pipe_vectors'] == base and image_end - base <= len(blob) <= image_end - base + 3
    (out / 'pipe.env').write_text(f'PIPE_BASE={base:#x}\nPIPE_BYTES={len(blob)}\nPIPE_MAP={(bss_end - base + 4095) // 4096 * 4096}\n'
                                  f'PIPE_PUSHED={values["pushed"]:#x}\nPIPE_FAILED={values["failed"]:#x}\nPIPE_CAPTURES={values["captures"]:#x}\n')
    print(f'pipe.bin: {len(blob)} bytes at {base:#x}, {bss_end - image_end} bytes of zeroed data after it')


if __name__ == '__main__':
    main()
    pipe()
