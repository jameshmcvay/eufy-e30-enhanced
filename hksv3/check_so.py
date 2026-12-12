"""check_so.py SO: fails unless the preload library exports nothing, needs nothing and has one constructor.

Anything it exported would replace the same name in homekit for the whole program."""
import struct, sys
d = open(sys.argv[1], 'rb').read()
shoff, = struct.unpack_from('<I', d, 0x20); shentsize, shnum, shstrndx = struct.unpack_from('<HHH', d, 0x2e)
secs = [struct.unpack_from('<10I', d, shoff + i * shentsize) for i in range(shnum)]
names = secs[shstrndx]
def name(off, strtab): end = d.index(b'\0', strtab + off); return d[strtab + off:end].decode()
byname = {name(s[0], names[4]): s for s in secs}
dyn, dstr = byname['.dynsym'], byname['.dynstr']
defined, undefined = [], []
for i in range(1, dyn[5] // 16):
    st_name, value, size, info, other, shndx = struct.unpack_from('<IIIBBH', d, dyn[4] + i * 16)
    n = name(st_name, dstr[4]); bind = info >> 4
    (undefined if shndx == 0 else defined).append(f'{n} ({"global" if bind == 1 else "weak" if bind == 2 else "local"}, size {size})')
print('exported:', defined or 'none'); print('undefined:', undefined or 'none')
print('init_array entries:', byname['.init_array'][5] // 4 if '.init_array' in byname else 0)
inits = byname['.init_array'][5] // 4 if '.init_array' in byname else 0
sys.exit(0 if not defined and not undefined and inits == 1 else 1)
