"""Run one shell command on an E30 in factory mode over its USB RNDIS gadget.

macOS has no RNDIS host driver, so this speaks RNDIS over libusb and carries a
minimal ARP/IPv4/TCP/telnet client on top. Needs pyusb. Usage:

    e30_usb_shell.py 'uname -a'          # prints the command's output
    e30_usb_shell.py --timeout 60 'cmd'
    e30_usb_shell.py --fetch /dev/mtdblock0 boot.bin   # binary copy, MD5-checked
    e30_usb_shell.py --push tool.bin /tmp/tool.bin      # host to camera, MD5-checked
    ssh -o ProxyCommand='python e30_usb_shell.py --connect 2222' root@e30   # real ssh over the USB link
"""
import argparse, os, random, re, struct, sys, tempfile, time
import usb.core, usb.util

VID, PID = 0x0502, 0x3235
HOST_MAC = bytes.fromhex('020000000001')
HOST_IP, CAM_IP = bytes([192, 168, 33, 1]), bytes([192, 168, 33, 222])
BCAST = b'\xff' * 6


def csum(data):
    if len(data) & 1: data += b'\0'
    s = sum(struct.unpack('!%dH' % (len(data) // 2), data))
    while s >> 16: s = (s & 0xffff) + (s >> 16)
    return ~s & 0xffff


class Rndis:
    def __init__(self):
        self.dev = usb.core.find(idVendor=VID, idProduct=PID)
        if self.dev is None: raise SystemExit('Camera RNDIS device not found on USB.')
        try: self.dev.set_configuration()
        except usb.core.USBError: pass
        usb.util.claim_interface(self.dev, 0); usb.util.claim_interface(self.dev, 1)
        self.rid = 1; self.rx = b''
        self.ctrl(struct.pack('<6I', 2, 24, self.next(), 1, 0, 0x4000), 0x80000002)
        self.ctrl(struct.pack('<8I', 5, 32, self.next(), 0x0001010E, 4, 20, 0, 0x0F), 0x80000005)

    def next(self):
        self.rid += 1; return self.rid

    def ctrl(self, msg, expect):
        self.dev.ctrl_transfer(0x21, 0, 0, 0, msg, timeout=2000)
        deadline = time.time() + 3
        while time.time() < deadline:
            try: r = bytes(self.dev.ctrl_transfer(0xA1, 1, 0, 0, 1025, timeout=500))
            except usb.core.USBError: r = b''
            if len(r) >= 16 and struct.unpack_from('<I', r)[0] == expect:
                if struct.unpack_from('<I', r, 12)[0] != 0: raise SystemExit('RNDIS request refused.')
                return r
            time.sleep(0.05)
        raise SystemExit('RNDIS control response timed out.')

    def send(self, frame):
        hdr = struct.pack('<11I', 1, 44 + len(frame), 36, len(frame), 0, 0, 0, 0, 0, 0, 0)
        self.dev.write(0x01, hdr + frame, timeout=2000)

    def recv(self, timeout_ms=200):
        frames = []
        try: self.rx += bytes(self.dev.read(0x81, 16384, timeout=timeout_ms))
        except usb.core.USBError: pass
        while len(self.rx) >= 8:
            kind, length = struct.unpack_from('<2I', self.rx)
            if length < 8 or length > len(self.rx): break
            msg, self.rx = self.rx[:length], self.rx[length:]
            if kind == 1 and length >= 44:
                off, dlen = struct.unpack_from('<2I', msg, 8)
                frames.append(msg[8 + off:8 + off + dlen])
        return frames


class Tcp:
    def __init__(self, link, port):
        self.link, self.dport, self.sport = link, port, random.randint(20000, 60000)
        self.seq = random.getrandbits(32); self.ack = 0; self.cam_mac = None
        self.inbuf = b''; self.closed = False; self.ipid = random.getrandbits(16)
        self.arp(); self.connect()

    def eth(self, dst, etype, payload):
        self.link.send(dst + HOST_MAC + struct.pack('!H', etype) + payload)

    def arp_packet(self, op, tha, tpa):
        return struct.pack('!HHBBH', 1, 0x0800, 6, 4, op) + HOST_MAC + HOST_IP + tha + tpa

    def arp(self):
        deadline = time.time() + 10
        while time.time() < deadline and not self.cam_mac:
            self.eth(BCAST, 0x0806, self.arp_packet(1, b'\0' * 6, CAM_IP))
            self.pump(300)
        if not self.cam_mac: raise SystemExit('No ARP reply from 192.168.33.222.')

    def segment(self, flags, data=b'', opts=b''):
        off = (20 + len(opts)) // 4
        tcp = struct.pack('!HHIIBBHHH', self.sport, self.dport, self.seq & 0xffffffff, self.ack & 0xffffffff,
                          off << 4, flags, 16384, 0, 0) + opts + data
        pseudo = HOST_IP + CAM_IP + struct.pack('!BBH', 0, 6, len(tcp))
        tcp = tcp[:16] + struct.pack('!H', csum(pseudo + tcp)) + tcp[18:]
        self.ipid = (self.ipid + 1) & 0xffff
        ip = struct.pack('!BBHHHBBH', 0x45, 0, 20 + len(tcp), self.ipid, 0x4000, 64, 6, 0) + HOST_IP + CAM_IP
        ip = ip[:10] + struct.pack('!H', csum(ip)) + ip[12:]
        self.eth(self.cam_mac, 0x0800, ip + tcp)

    def pump(self, timeout_ms=100):
        for f in self.link.recv(timeout_ms):
            if len(f) < 14: continue
            etype = struct.unpack_from('!H', f, 12)[0]
            if etype == 0x0806 and len(f) >= 42:
                op = struct.unpack_from('!H', f, 20)[0]; sha, spa, tpa = f[22:28], f[28:32], f[38:42]
                if spa == CAM_IP: self.cam_mac = sha
                if op == 1 and tpa == HOST_IP: self.eth(sha, 0x0806, self.arp_packet(2, sha, spa))
            elif etype == 0x0800 and len(f) >= 54 and f[23] == 6 and f[26:30] == CAM_IP:
                ihl = (f[14] & 15) * 4; total = struct.unpack_from('!H', f, 16)[0]
                t = f[14 + ihl:14 + total]
                sp, dp, seq, ack, offb, flags = struct.unpack_from('!HHIIBB', t)
                if sp != self.dport or dp != self.sport: continue
                data = t[(offb >> 4) * 4:]
                if flags & 0x04: self.closed = True; continue
                if flags & 0x12 == 0x12 and self.ack == 0:
                    self.ack = seq + 1; self.seq += 1; self.segment(0x10); self.synack = True; continue
                if data and seq == self.ack & 0xffffffff:
                    self.inbuf += data; self.ack += len(data)
                if flags & 0x10: self.acked = ack
                if flags & 0x01 and seq + len(data) == self.ack & 0xffffffff:
                    self.ack += 1; self.closed = True
                if data or flags & 0x01: self.segment(0x10)

    def connect(self):
        self.synack = False; self.acked = 0
        for _ in range(5):
            self.segment(0x02, opts=struct.pack('!BBH', 2, 4, 1400))
            end = time.time() + 1
            while time.time() < end and not self.synack: self.pump(100)
            if self.synack: return
        raise SystemExit('Telnet port did not answer.')

    def write(self, data):
        """Send with a small go-back-N window; the USB link does not lose frames in practice."""
        base = self.seq; sent = 0; seg = 1000; window = 12
        while sent < len(data):
            burst = data[sent:sent + seg * window]
            for i in range(0, len(burst), seg):
                self.seq = base + sent + i; self.segment(0x18, burst[i:i + seg])
            target = (base + sent + len(burst)) & 0xffffffff
            end = time.time() + 2
            while time.time() < end and self.acked != target: self.pump(20)
            if self.acked == target: sent += len(burst); stalls = 0; continue
            progressed = (self.acked - (base + sent)) & 0xffffffff
            if 0 < progressed <= len(burst): sent += progressed; stalls = 0
            else:
                stalls = locals().get('stalls', 0) + 1
                if stalls > 6: raise SystemExit('Camera stopped acknowledging data.')
        self.seq = base + len(data)

    def close(self):
        try: self.segment(0x11); self.pump(200)
        except usb.core.USBError: pass


class Telnet:
    def __init__(self, tcp):
        self.tcp = tcp; self.text = b''

    def feed(self):
        self.tcp.pump(100)
        raw, self.tcp.inbuf = self.tcp.inbuf, b''
        i = 0; reply = b''
        while i < len(raw):
            c = raw[i]
            if c == 255 and i + 2 < len(raw) + 1 and i + 1 < len(raw):
                cmd = raw[i + 1]
                if cmd in (251, 252, 253, 254) and i + 2 < len(raw):
                    opt = raw[i + 2]
                    if cmd == 253: reply += bytes([255, 252, opt])           # DO -> WONT
                    elif cmd == 251: reply += bytes([255, 253 if opt in (1, 3) else 254, opt])  # WILL -> DO/DONT
                    i += 3; continue
                i += 2; continue
            self.text += bytes([c]); i += 1
        if reply: self.tcp.write(reply)

    def until(self, needles, timeout):
        end = time.time() + timeout
        while time.time() < end:
            self.feed()
            for n in needles:
                if n in self.text: return n
            if self.tcp.closed: break
        return None


def run(command, timeout):
    tcp = Tcp(Rndis(), 23); tn = Telnet(tcp)
    try:
        hit = tn.until([b'login:', b'# ', b'$ '], 15)
        if hit == b'login:':
            tn.text = b''; tcp.write(b'root\n')
            hit = tn.until([b'Password:', b'# ', b'$ '], 10)
            if hit == b'Password:':
                tn.text = b''; tcp.write(b'\n'); hit = tn.until([b'# ', b'$ ', b'incorrect'], 10)
        if hit not in (b'# ', b'$ '): raise SystemExit('No shell prompt: ' + tn.text[-200:].decode('latin1'))
        # The telnet echo of this line wraps at the terminal width, so the marker must
        # never appear literally in what is typed: the shell assembles it from two halves.
        num = random.getrandbits(32); tag = 'E30END%d' % num
        tn.text = b''; tcp.write(('M=E30; echo "${M}END%dBEGIN"; %s; echo "${M}END%d$?"\n' % (num, command, num)).encode())
        end_re = (tag).encode()
        deadline = time.time() + timeout
        while time.time() < deadline:
            tn.feed()
            body = tn.text.split((tag + 'BEGIN').encode() + b'\r\n')
            if len(body) > 1 and re.search(end_re + rb'\d+\r?\n', body[-1]):
                out, _, status = body[-1].rpartition(end_re)
                sys.stdout.write(out.replace(b'\r\n', b'\n').decode('utf-8', 'replace'))
                return int(status.splitlines()[0])
            if tcp.closed: break
        raise SystemExit('Command did not finish: ' + tn.text[-300:].decode('latin1'))
    finally:
        tcp.close(); usb.util.dispose_resources(tcp.link.dev)


def fetch(remote, local, port=9000, expected_size=None, expected_md5=None):
    """Copy one remote file or device to the host through a one-shot nc listener, then compare MD5s."""
    import hashlib, io, contextlib
    if os.path.lexists(local): raise SystemExit(f'{local} already exists. Keep the existing copy.')
    buf = io.StringIO()
    with contextlib.redirect_stdout(buf):
        rc = run("(nc -l -p %d < %s >/dev/null 2>&1 &); md5sum %s" % (port, remote, remote), 120)
    if rc or not buf.getvalue().split(): raise SystemExit('Could not read the camera hash.')
    want = buf.getvalue().split()[0]
    with tempfile.NamedTemporaryFile(dir=os.path.dirname(os.path.abspath(local))) as out:
        tcp = Tcp(Rndis(), port); digest = hashlib.md5(); size = 0; idle = time.time()
        try:
            while not tcp.closed and time.time() - idle < 20:
                tcp.pump(200)
                if tcp.inbuf:
                    chunk, tcp.inbuf = tcp.inbuf, b''
                    out.write(chunk); digest.update(chunk); size += len(chunk); idle = time.time()
        finally:
            tcp.close(); usb.util.dispose_resources(tcp.link.dev)
        if digest.hexdigest() != want or (expected_md5 is not None and want != expected_md5) or (expected_size is not None and size != expected_size):
            raise SystemExit(f'{remote}: hash or size mismatch after {size} bytes.')
        out.flush(); os.fsync(out.fileno())
        os.link(out.name, local)
    print(f'{remote} -> {local}: {size} bytes, md5 {want}, matches camera')
    return 0


def push(local, remote, port=9001):
    """Copy one host file to the camera through a one-shot nc listener, then compare MD5s."""
    import hashlib, io, contextlib
    data = open(local, 'rb').read(); want = hashlib.md5(data).hexdigest()
    with contextlib.redirect_stdout(io.StringIO()):
        run("(nc -l -p %d > %s 2>/dev/null &); sleep 1" % (port, remote), 30)
    tcp = Tcp(Rndis(), port); tcp.write(data); tcp.close(); time.sleep(0.5); usb.util.dispose_resources(tcp.link.dev)
    buf = io.StringIO()
    with contextlib.redirect_stdout(buf):
        run("sync; md5sum %s" % remote, 60)
    got = buf.getvalue().split()[0]
    print('%s -> %s: %d bytes, %s' % (local, remote, len(data), 'md5 matches' if got == want else 'MISMATCH (camera %s, host %s)' % (got, want)))
    return 0 if got == want else 1


def connect(port):
    """Pipe stdin/stdout to a TCP port on the camera, for use as an ssh ProxyCommand."""
    import select
    tcp = Tcp(Rndis(), port); out = sys.stdout.buffer; fd = sys.stdin.fileno(); eof = False
    try:
        while not tcp.closed:
            tcp.pump(5)
            if tcp.inbuf:
                chunk, tcp.inbuf = tcp.inbuf, b''; out.write(chunk); out.flush()
            if not eof and select.select([fd], [], [], 0)[0]:
                data = os.read(fd, 8192)
                if data: tcp.write(data)
                else: eof = True; break
    finally:
        tcp.close(); usb.util.dispose_resources(tcp.link.dev)
    return 0


if __name__ == '__main__':
    p = argparse.ArgumentParser(); p.add_argument('command', nargs='?'); p.add_argument('--timeout', type=float, default=30)
    p.add_argument('--fetch', nargs=2, metavar=('REMOTE', 'LOCAL'))
    p.add_argument('--expect-md5', help='required source hash for --fetch')
    p.add_argument('--expect-size', type=int, help='required byte count for --fetch')
    p.add_argument('--push', nargs=2, metavar=('LOCAL', 'REMOTE'))
    p.add_argument('--connect', type=int, metavar='PORT')
    a = p.parse_args()
    sys.exit(connect(a.connect) if a.connect else fetch(*a.fetch, expected_size=a.expect_size, expected_md5=a.expect_md5) if a.fetch else push(*a.push) if a.push else run(a.command, a.timeout))
