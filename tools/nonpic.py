"""Static helper for non-PIC MIPS32 executables (nothing is executed).

  nonpic.py ELF xref STRING...      functions that reference each string
  nonpic.py ELF trace 0xADDR...     calls, strings and branches of the function at ADDR
  nonpic.py ELF callers 0xADDR...   functions containing a jal to ADDR
"""
import struct, subprocess, sys, re

path = sys.argv[1]
data = open(path, 'rb').read()
u32 = lambda o: struct.unpack_from('<I', data, o)[0]
u16 = lambda o: struct.unpack_from('<H', data, o)[0]
shoff, shentsize, shnum, shstrndx = u32(0x20), u16(0x2e), u16(0x30), u16(0x32)
secs = []
for i in range(shnum):
    o = shoff + i * shentsize
    secs.append(dict(name=u32(o), type=u32(o + 4), addr=u32(o + 12), off=u32(o + 16), size=u32(o + 20)))
def cstr(o):
    e = data.index(b'\0', o); return data[o:e].decode('latin1')
for s in secs: s['name'] = cstr(secs[shstrndx]['off'] + s['name'])
sec = {s['name']: s for s in secs}
text = sec['.text']
T0, T1 = text['addr'], text['addr'] + text['size']

def v2o(va):
    for s in secs:
        if s['addr'] and s['type'] != 8 and s['addr'] <= va < s['addr'] + s['size']:
            return va - s['addr'] + s['off']
    return None
def s16(x): return x - 0x10000 if x & 0x8000 else x
def string_at(va):
    o = v2o(va)
    if o is None: return None
    e = data.find(b'\0', o)
    s = data[o:e]
    if 0 < len(s) < 240 and all(32 <= c < 127 or c in (9, 10, 13) for c in s): return s.decode()
    return None
imports = {}
for line in subprocess.run(['rabin2', '-s', path], capture_output=True, text=True).stdout.splitlines():
    m = re.search(r'0x[0-9a-f]+ (0x[0-9a-f]+) .* (imp\.\S+)$', line)
    if m: imports[int(m.group(1), 16)] = m.group(2)[4:]

slots = {}
for line in subprocess.run(['rabin2', '-R', path], capture_output=True, text=True).stdout.splitlines():
    f = line.split()
    if len(f) >= 5 and f[0].startswith('0x') and f[2].startswith('SET'): slots[int(f[0], 16)] = f[-1]
stubs = {}
for s_ in secs:
    if s_['name'] in ('.MIPS.stubs', '.plt'):
        for pc in range(s_['addr'], s_['addr'] + s_['size'] - 4, 4):
            w0, w1 = u32(v2o(pc)), u32(v2o(pc + 4))
            if (w0 >> 16) == 0x3c0f and (w1 >> 16) == 0x8df9:
                slot = ((w0 & 0xffff) << 16) + s16(w1 & 0xffff)
                if slot in slots: stubs[pc] = slots[slot]
imports.update(stubs)
if len(sys.argv) > 2 and sys.argv[2] == 'stub':
    for a, n in stubs.items():
        if any(k in n for k in sys.argv[3:]): print(hex(a), n)

def func_start(pc):
    while pc > T0:
        w = u32(v2o(pc))
        if (w >> 16) == 0x27bd and (w & 0x8000): return pc
        pc -= 4
    return None
def func_end(start):
    pc = start + 4
    while pc < T1:
        w = u32(v2o(pc))
        if (w >> 16) == 0x27bd and (w & 0x8000): return pc
        pc += 4
    return T1

def fname(start):
    """Best-effort name: the first identifier-like string the function passes to its logger."""
    reg = {}
    for pc in range(start, func_end(start), 4):
        w = u32(v2o(pc)); op = w >> 26; rs = (w >> 21) & 31; rt = (w >> 16) & 31; imm = w & 0xffff
        if op == 0x0f: reg[rt] = imm << 16
        elif op == 0x09 and rs in reg:
            s = string_at(reg[rs] + s16(imm))
            if s and re.fullmatch(r'[A-Za-z_][A-Za-z0-9_]{5,}', s) and not s.isupper(): return s
    return None

def xref(strings):
    want = {}
    for s in strings:
        b = s.encode() + b'\0'; o = -1
        while True:
            o = data.find(b, o + 1)
            if o < 0: break
            if data[o - 1] != 0 and not s.startswith(';'): continue
            for sc in secs:
                if sc['addr'] and sc['off'] <= o < sc['off'] + sc['size']:
                    want[o - sc['off'] + sc['addr']] = s
    reg = {}
    for pc in range(T0, T1, 4):
        w = u32(v2o(pc)); op = w >> 26; rs = (w >> 21) & 31; rt = (w >> 16) & 31; imm = w & 0xffff
        if op == 0x0f: reg[rt] = imm << 16
        elif op == 0x09 and rs in reg:
            tgt = reg[rs] + s16(imm)
            if tgt in want:
                f = func_start(pc)
                print(f'{want[tgt]!r} referenced at 0x{pc:x} in function 0x{f:x} ({fname(f)})')

def callers(addrs):
    for a in addrs:
        word = 0x0c000000 | ((a >> 2) & 0x3ffffff)
        for pc in range(T0, T1, 4):
            if u32(v2o(pc)) == word:
                f = func_start(pc)
                print(f'0x{a:x} called at 0x{pc:x} in function 0x{f:x} ({fname(f)})')

def trace(start):
    end = func_end(start)
    print(f'=== 0x{start:x}..0x{end:x} ({fname(start)})')
    reg = {}
    for pc in range(start, end, 4):
        w = u32(v2o(pc)); op = w >> 26; rs = (w >> 21) & 31; rt = (w >> 16) & 31; imm = w & 0xffff
        if op == 0x0f: reg[rt] = ('hi', imm << 16)
        elif op == 0x09:
            src = reg.get(rs)
            if src and src[0] == 'hi':
                tgt = src[1] + s16(imm); s = string_at(tgt)
                reg[rt] = ('str', s) if s is not None else ('addr', tgt)
                if s is not None and not s.endswith('.c'): print(f'  {pc:06x}     str {s!r}')
            elif rs == 0: reg[rt] = ('imm', s16(imm))
            elif rs == 29: reg[rt] = ('stack', s16(imm))
            else: reg.pop(rt, None)
        elif op == 0x0d and rs == 0: reg[rt] = ('imm', imm)
        elif op == 0 and (w & 0x7ff) == 0x25:
            rd = (w >> 11) & 31
            if rt == 0 and rs in reg: reg[rd] = reg[rs]
            else: reg.pop(rd, None)
        elif op == 3:
            tgt = (pc & 0xf0000000) | ((w & 0x3ffffff) << 2)
            a = []
            for r in (4, 5, 6, 7):
                x = reg.get(r)
                a.append(repr(x[1]) if x and x[0] == 'str' else str(x[1]) if x and x[0] == 'imm' else f'sp+0x{x[1]:x}' if x and x[0] == 'stack' else hex(x[1]) if x and x[0] == 'addr' else '?')
            name = imports.get(tgt) or (fname(tgt) and f'{fname(tgt)}@{tgt:x}') or f'local_{tgt:x}'
            print(f'  {pc:06x} call {name}({", ".join(a)})')
            for r in (2, 3, 4, 5, 6, 7): reg.pop(r, None)
        elif op in (4, 5, 1, 6, 7, 0x14, 0x15):
            tgt = pc + 4 + (s16(imm) << 2)
            if op == 4 and rs == 0 and rt == 0: print(f'  {pc:06x}   goto {tgt:06x}')
            else: print(f'  {pc:06x}   branch({ {4:"==",5:"!=",1:"<0/>=0",6:"<=0",7:">0",0x14:"==",0x15:"!="}[op] }) -> {tgt:06x}')
        elif op in (0x23, 0x21, 0x25, 0x20, 0x24): reg.pop(rt, None)

mode = sys.argv[2]
if mode == 'stub': pass
elif mode == 'xref': xref(sys.argv[3:])
elif mode == 'callers': callers([int(a, 16) for a in sys.argv[3:]])
elif mode == 'trace':
    for a in sys.argv[3:]: trace(int(a, 16))

def pictrace(start, n):
    """Unoptimised PIC code linked into the executable: resolve gp-relative GOT loads."""
    w0, w1 = u32(v2o(start)), u32(v2o(start + 4))
    gp = start + ((w0 & 0xffff) << 16) + s16(w1 & 0xffff)
    print(f'=== pic 0x{start:x} gp=0x{gp:x}')
    reg = {}; gpreg = set()
    def val(off):
        o = v2o(gp + off)
        return u32(o) if o is not None else None
    def nm(t):
        return imports.get(t) or (fname(t) and f'{fname(t)}@{t:x}') or f'local_{t:x}'
    for pc in range(start, start + 4 * n, 4):
        w = u32(v2o(pc)); op = w >> 26; rs = (w >> 21) & 31; rt = (w >> 16) & 31; imm = w & 0xffff; fn = w & 0x3f; rd = (w >> 11) & 31
        if op == 0 and fn == 0x21 and (rs == 28 or rt == 28):  # addu x, y, gp
            gpreg.add(rd); reg.pop(rd, None)
        elif op == 0x23 and (rs == 28 or rs in gpreg):
            v = val(s16(imm)); reg[rt] = ('got', v); gpreg.discard(rt)
        elif op == 0x09:
            src = reg.get(rs)
            if src and src[0] == 'got' and src[1] is not None:
                tgt = src[1] + s16(imm); s = string_at(tgt)
                reg[rt] = ('str', s) if s is not None else ('got', tgt)
                if s is not None and not s.endswith('.c'): print(f'  {pc:06x}     str {s!r}')
            elif rs == 0: reg[rt] = ('imm', s16(imm))
            elif rs in (29, 30): reg[rt] = ('stack', s16(imm))
            else: reg.pop(rt, None)
            gpreg.discard(rt)
        elif op == 0x0f:
            reg.pop(rt, None); gpreg.discard(rt)
        elif op == 0x0d and rs == 0: reg[rt] = ('imm', imm)
        elif op == 0 and (w & 0x7ff) == 0x25:
            if rt == 0 and rs in reg: reg[rd] = reg[rs]
            else: reg.pop(rd, None)
        elif op == 0 and fn == 0x09:
            t = reg.get(rs); a = []
            for r in (4, 5, 6, 7):
                x = reg.get(r)
                a.append(repr(x[1]) if x and x[0] == 'str' else str(x[1]) if x and x[0] == 'imm' else f'fp+0x{x[1]:x}' if x and x[0] == 'stack' else '?')
            print(f'  {pc:06x} call {nm(t[1]) if t and t[0] == "got" and t[1] else "?"}({", ".join(a)})')
            for r in (2, 3, 4, 5, 6, 7): reg.pop(r, None)
        elif op in (4, 5, 1, 6, 7):
            tgt = pc + 4 + (s16(imm) << 2)
            if op == 4 and rs == 0 and rt == 0: print(f'  {pc:06x}   goto {tgt:06x}')
            else: print(f'  {pc:06x}   branch({ {4:"==",5:"!=",1:"<0/>=0",6:"<=0",7:">0"}[op] }) -> {tgt:06x}')
        elif op == 0 and fn == 0x08 and rs == 31:
            print(f'  {pc:06x} return'); 
        elif op in (0x23, 0x21, 0x25, 0x20, 0x24): reg.pop(rt, None)

if mode == 'pic':
    for a, n in zip(sys.argv[3::2], sys.argv[4::2]): pictrace(int(a, 16), int(n))
