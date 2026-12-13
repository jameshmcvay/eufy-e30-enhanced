"""How hk3tx times live view on the direct route, on the Mac.

A feeder publishes made-up frames shaped like the camera's 4K stream: 20 a second, a 330 KiB key
frame every 80 and 13.4 KiB frames between. hk3tx sends them to a socket here, which reads each
packet's RTP time (the header is in clear under SRTP). Once a session has settled, every frame must
be stamped 50 ms after the one before, the frame after a key frame too. With the trial switch that
stamps as v1.2 did, the gap after a key frame must show, so the test is known to see the fault.

    python3 -I hksv3/test_hk3tx_timing.py HK3TX_BINARY WORK_DIR
"""
import mmap, os, socket, struct, subprocess, sys, threading, time

N, ENTRY, SIZE = 1000, 56, 0x200000
DATA = 32 + N * ENTRY + 16
BASE, PHONE = 17039, 52000
FPS, GOP, KEY, OTHER = 20, 80, 330 * 1024, 13722

def check(name, ok):
    print(('ok   ' if ok else 'FAIL ') + name, flush=True)
    return ok

def tlv(t, v): return bytes([t, len(v)]) + v

def frame(key):
    head = b'\x00\x00\x00\x01' + (b'\x26\x01' if key else b'\x02\x01')        # an IDR slice or a trailing one
    return head + b'\x55' * ((KEY if key else OTHER) - len(head))

def feed(ring, stop):
    """The stock writer's order: entry, payload, head."""
    key_frame, other = frame(True), frame(False)
    with open(ring, 'wb') as f: f.truncate(DATA + SIZE)
    f = open(ring, 'r+b'); m = mmap.mmap(f.fileno(), 0)
    struct.pack_into('<8I', m, 0, 0, 0, 0, 0, SIZE, 0x20004, 0, 0x5555ffff)
    head = idx = seq = 0; t0 = time.monotonic()
    while not stop.is_set():
        key = seq % GOP == 0; fr = key_frame if key else other
        struct.pack_into('<8IQQ2I', m, 32 + idx * ENTRY, len(fr), head, int(key), 0, 3840, 2160, 0, FPS, seq, seq * 1000 // FPS, 0, 0)
        first = min(len(fr), SIZE - head)
        m[DATA + head:DATA + head + first] = fr[:first]; m[DATA:DATA + len(fr) - first] = fr[first:]
        head = (head + len(fr)) % SIZE; idx = (idx + 1) % N; seq += 1
        struct.pack_into('<I', m, 0, head)
        time.sleep(max(0, t0 + seq / FPS - time.monotonic()))

def session(control, rx, seconds):
    """One live view. Returns (RTP time, bytes) of each frame from two seconds in, and how many packets never reached this socket."""
    key, salt, sid = os.urandom(16), os.urandom(14), os.urandom(16)
    addr = tlv(1, b'\0') + tlv(2, b'127.0.0.1') + tlv(3, struct.pack('<H', PHONE)) + tlv(4, struct.pack('<H', PHONE + 2))
    srtp = tlv(2, key) + tlv(3, salt) + tlv(1, b'\0')
    control.sendto(b'S' + struct.pack('<II', 0x1111, 0x2222) + tlv(1, sid) + tlv(3, addr) + tlv(4, srtp) + tlv(5, srtp), ('127.0.0.1', BASE))
    time.sleep(0.2)
    control.sendto(b'C' + tlv(1, sid) + tlv(2, b'\x02') + tlv(3, b'\x01'), ('127.0.0.1', BASE))
    start = time.monotonic(); frames = []; rx.settimeout(0.5); seq = None; lost = 0
    while time.monotonic() - start < seconds:
        try: p = rx.recv(4096)
        except socket.timeout: continue
        if len(p) < 14 or 72 <= (p[1] & 0x7f) <= 79: continue                  # a sender report on the same port
        n, ts = struct.unpack_from('>HI', p, 2)
        if seq is not None: lost += (n - seq - 1) & 0xffff
        seq = n
        if not frames or frames[-1][0] != ts: frames.append([ts, 0, time.monotonic() - start])
        frames[-1][1] += len(p) - 22
    control.sendto(b'C' + tlv(1, sid) + tlv(2, b'\x01'), ('127.0.0.1', BASE)); time.sleep(0.6)
    rx.settimeout(0.05)
    try:
        while True: rx.recv(4096)
    except socket.timeout: pass
    return [(ts, n) for ts, n, at in frames[:-1] if at >= 2.0], lost        # the last frame is cut by the stop

def gaps(frames):
    """ms between RTP times, and the same for the frame after each key frame"""
    every = [((b[0] - a[0]) & 0xffffffff) / 90 for a, b in zip(frames, frames[1:])]
    return every, [g for g, a in zip(every, frames) if a[1] > 100 * 1024]

def main():
    tx, work = sys.argv[1], sys.argv[2]; os.makedirs(work, exist_ok=True)
    ring, routes, switch = (os.path.join(work, n) for n in ('ring.bin', 'routes', 'stamps-old'))
    if os.path.exists(switch): os.unlink(switch)
    stop = threading.Event(); threading.Thread(target=feed, args=(ring, stop), daemon=True).start(); time.sleep(1.0)
    with open(routes, 'wb') as f: f.write(struct.pack('=5I', 0, 1, 1, 1, 7))
    sender = subprocess.Popen([tx, '--file', ring, '--base', str(BASE), '--audio-key', '0'], stderr=open(os.path.join(work, 'hk3tx.log'), 'wb'),
                              env=dict(os.environ, HK3_ROUTE_FILE=routes, HK3_STAMPS_OLD_FILE=switch))
    rx = socket.socket(socket.AF_INET, socket.SOCK_DGRAM); rx.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, 4 << 20); rx.bind(('127.0.0.1', PHONE))
    control = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    try:
        time.sleep(1.0)
        def whole():                                                        # a session with every packet received
            for _ in range(3):
                frames, lost = session(control, rx, 11.5)
                if not lost: return gaps(frames)
                print(f'{lost} packets did not reach the test socket; again', flush=True)
            sys.exit('SOME FAILED: the test socket keeps losing packets')
        now, now_keys = whole()
        open(switch, 'w').close()
        old, old_keys = whole()
    finally:
        sender.terminate(); sender.wait(); stop.set()
    ok = check(f'a settled session was seen: {len(now)} frames, {len(now_keys)} key frames', len(now) > 150 and len(now_keys) >= 2)
    ok &= check(f'every frame is stamped 50 ms after the one before: {min(now, default=0):.1f} to {max(now, default=0):.1f} ms', bool(now) and all(abs(g - 50) < 0.5 for g in now))
    ok &= check(f'so is the frame after a key frame: {[round(g, 1) for g in now_keys]}', bool(now_keys) and all(abs(g - 50) < 0.5 for g in now_keys))
    ok &= check(f'with the v1.2 switch the gap after a key frame shows: {[round(g) for g in old_keys]} ms', bool(old_keys) and all(g > 100 for g in old_keys))
    paced = [l for l in open(os.path.join(work, 'hk3tx.log'), errors='replace') if 'sending paced' in l]
    ok &= check(f'each live view asks for nice -15 (a Mac user may be refused it): {len(paced)} sessions', len(paced) >= 2 and all('(asked -15)' in l for l in paced))
    print('PASS' if ok else 'SOME FAILED')
    sys.exit(0 if ok else 1)

if __name__ == '__main__': main()
