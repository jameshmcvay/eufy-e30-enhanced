"""Mac test for tools/e30_jwalk.c on ext4 images made by Homebrew's e2fsprogs.

    test_jwalk.py PATH_TO_HOST_BUILD

Writes hand-made transactions into the journal of a fresh image, in both tag
formats (csum v3 with 64-bit, and no checksums without 64-bit, as the camera's
own mke2fs makes them), and checks what the walk counts: committed
transactions only, revoke blocks, a log that wraps, and an empty journal.
"""
import re, struct, subprocess, sys, tempfile
from pathlib import Path

E2 = Path('/opt/homebrew/opt/e2fsprogs/sbin')
MAGIC = 0xc03b3998


def mkfs(img, opts):
    subprocess.run(['dd', 'if=/dev/zero', f'of={img}', 'bs=1m', 'count=0', 'seek=64'], check=True, capture_output=True)
    subprocess.run([E2 / 'mke2fs', '-q', '-F', '-t', 'ext4', '-b', '4096', '-J', 'size=4', *opts, str(img)], check=True)


def bmap(img, lblk):
    r = subprocess.run([E2 / 'debugfs', '-R', f'bmap <8> {lblk}', str(img)], capture_output=True, text=True, check=True)
    return int(r.stdout.split()[-1])


class Journal:
    def __init__(self, img, incompat):
        self.img, self.f, self.map = img, open(img, 'r+b'), {}
        self.jsb = bytearray(self.read(0))
        assert struct.unpack_from('>I', self.jsb, 0)[0] == MAGIC
        self.maxlen, self.first = struct.unpack_from('>II', self.jsb, 16)
        struct.pack_into('>I', self.jsb, 40, incompat)           # the kernel sets these at mount, mke2fs does not
        self.write(0, bytes(self.jsb))
        self.csum3, self.b64 = bool(incompat & 0x10), bool(incompat & 0x2)

    def pblk(self, l):
        if l not in self.map: self.map[l] = bmap(self.img, l)
        return self.map[l]

    def read(self, l): self.f.seek(self.pblk(l) * 4096); return self.f.read(4096)
    def write(self, l, data): self.f.seek(self.pblk(l) * 4096); self.f.write(data.ljust(4096, b'\0')); self.f.flush()

    def header(self, kind, seq): return struct.pack('>III', MAGIC, kind, seq)

    def descriptor(self, seq, n):
        out = self.header(1, seq)
        for i in range(n):
            flags = (0 if i == 0 else 2) | (8 if i == n - 1 else 0)
            if self.csum3: tag = struct.pack('>IIII', 1000 + i, flags, 0, 0)
            else: tag = struct.pack('>IHH', 1000 + i, 0, flags) + (b'\0' * 4 if self.b64 else b'')
            out += tag + (b'U' * 16 if i == 0 else b'')
        return out

    def transaction(self, pos, seq, n, revoke=False, commit=True):
        def put(data):
            nonlocal pos
            self.write(pos, data); pos += 1
            if pos >= self.maxlen: pos = self.first
        put(self.descriptor(seq, n))
        for _ in range(n): put(b'D' * 4096)
        if revoke: put(self.header(5, seq) + struct.pack('>I', 16))
        if commit: put(self.header(2, seq))
        return pos

    def set_start(self, start, seq):
        struct.pack_into('>II', self.jsb, 24, seq, start)
        self.write(0, bytes(self.jsb))


def run(tool, img):
    r = subprocess.run([tool, str(img)], capture_output=True, text=True, timeout=10)
    return r.returncode, dict(re.findall(r'(\w+)=(\S+)', r.stdout)), r.stderr


def main():
    tool, ok = sys.argv[1], True
    def check(name, cond):
        nonlocal ok
        ok &= bool(cond); print(('PASS ' if cond else 'FAIL ') + name)
    tmp = Path(tempfile.mkdtemp(prefix='e30j-', dir='/tmp'))
    for label, opts, incompat in (('csum v3, 64-bit', ['-O', 'metadata_csum,64bit'], 0x12),
                                  ('no csum, 32-bit', ['-O', '^metadata_csum,^64bit'], 0)):
        img = tmp / f'{label[:2]}.img'; mkfs(img, opts)
        rc, v, err = run(tool, img)
        check(f'{label}: a fresh journal is empty', rc == 0 and v.get('s_start') == '0' and v.get('replay_transactions') == '0')
        j = Journal(img, incompat)
        rc, v, err = run(tool, img)
        check(f'{label}: tag format read from the journal superblock', v.get('csum') == ('v3' if j.csum3 else 'none'))
        pos = j.transaction(j.first, 50, 3)
        pos = j.transaction(pos, 51, 2, revoke=True)
        j.transaction(pos, 52, 1, commit=False)                  # cut off by the crash
        j.set_start(j.first, 50)
        rc, v, err = run(tool, img)
        check(f'{label}: two committed transactions, the uncommitted one left out',
              rc == 0 and v['replay_transactions'] == '2' and v['replay_blocks'] == '10' and v['replay_data_blocks'] == '5')
        j.write(j.first + 5, j.header(2, 77))                    # sequence break ends the walk
        rc, v, err = run(tool, img)
        check(f'{label}: a wrong sequence number ends the walk', v['replay_transactions'] == '1' and v['replay_blocks'] == '5')
        start = j.maxlen - 3
        pos = j.transaction(start, 90, 4)                        # wraps past the end of the log
        j.transaction(pos, 91, 40)                               # 40 tags fill more than one row of UUID-free tags
        j.set_start(start, 90)
        rc, v, err = run(tool, img)
        check(f'{label}: a log that wraps round', v['replay_transactions'] == '2' and v['replay_data_blocks'] == '44'
              and v['replay_blocks'] == str(1 + 4 + 1 + 1 + 40 + 1))
        check(f'{label}: journal size and first block reported', v['journal_blocks'] == str(j.maxlen) and v['first'] == str(j.first))
    rc, v, err = run(tool, tmp / 'missing.img')
    check('a missing device is an error', rc == 1)
    (tmp / 'zero.img').write_bytes(b'\0' * 8192)
    rc, v, err = run(tool, tmp / 'zero.img')
    check('no superblock is an error', rc == 1 and 'superblock' in err)
    print('ALL PASS' if ok else 'SOME FAILED')
    return 0 if ok else 1


if __name__ == '__main__':
    sys.exit(main())
