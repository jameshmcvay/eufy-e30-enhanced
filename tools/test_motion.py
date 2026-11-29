"""Mac test for rtsp/e30_motion.c: plays the camera's PUB socket on a unix socket.

    test_motion.py PATH_TO_HOST_BUILD

Covers the handshake, other topics, split writes, wrong channel and type, an
oversized message, the hold timeout, a publisher restart and a clean exit.
Nothing here touches a camera.
"""
import os, signal, socket, struct, subprocess, sys, tempfile, time
from pathlib import Path

TOPIC = b'/platform/v1/homekit/motion'


def frame(body): return b'\x01' + struct.pack('>Q', len(body)) + body
def motion(chan=0, kind=12): return frame(TOPIC + b'|' + struct.pack('<II', chan, kind) + b'\xaa' * 12 + b'\0')
def record(): return frame(b'/platform/v1/baize/strategy/module_record|' + bytes(208) + b'\0')


def main():
    tmp = Path(tempfile.mkdtemp(prefix='e30m-', dir='/tmp')); sock = tmp / 'pub'; flag = tmp / 'motion'
    ok = True
    def check(name, cond):
        nonlocal ok
        ok &= bool(cond); print(('PASS ' if cond else 'FAIL ') + name)
    def serve():
        s = socket.socket(socket.AF_UNIX); s.bind(str(sock)); s.listen(1); s.settimeout(5)
        c, _ = s.accept(); c.settimeout(5)
        hello = c.recv(8); c.sendall(b'\0SP\0\0\x20\0\0')
        return s, c, hello
    def wait(state, limit):
        end = time.time() + limit
        while time.time() < end:
            if flag.exists() == state: return True
            time.sleep(0.02)
        return False

    flag.write_text('stale')
    s = socket.socket(socket.AF_UNIX); s.bind(str(sock)); s.listen(1); s.settimeout(5)
    p = subprocess.Popen([sys.argv[1], '--file', str(flag), '--socket', str(sock), '--hold', '1'], stderr=subprocess.PIPE, text=True)
    c, _ = s.accept(); c.settimeout(5)
    check('sends the SUB handshake and nothing else', c.recv(8) == b'\0SP\0\0\x21\0\0')
    c.sendall(b'\0SP\0\0\x20\0\0')
    check('a stale motion file is removed at start', wait(False, 1))
    c.sendall(record() + motion(chan=1) + motion(kind=7) + frame(TOPIC + b'|\0') + frame(TOPIC + b'_other|' + struct.pack('<II', 0, 12) + b'\0'))
    time.sleep(0.4)
    check('other topics, channels, types and a short payload do not count', not flag.exists())
    c.sendall(frame(b'x' * 20000) + motion())
    check('motion after an oversized message is seen', wait(True, 1))
    for _ in range(3):
        time.sleep(0.7); m = motion(); c.sendall(m[:5]); time.sleep(0.05); c.sendall(m[5:30]); time.sleep(0.05); c.sendall(m[30:])
    check('repeats keep it on, also when split across writes', flag.exists())
    t0 = time.time()
    check('off about one hold time after the last message', wait(False, 2) and 0.7 < time.time() - t0 < 1.4)
    c.sendall(motion(kind=1)); check('PIR type counts too', wait(True, 1))
    c.close(); s.close(); sock.unlink()
    check('off when the publisher goes away', wait(False, 1))
    s, c, hello = serve()
    c.sendall(motion()); check('reconnects to a restarted publisher', hello == b'\0SP\0\0\x21\0\0' and wait(True, 1))
    c.setblocking(False)
    try: extra = c.recv(64)
    except BlockingIOError: extra = b''
    check('never sends after the handshake', extra == b'')
    p.send_signal(signal.SIGTERM); err = p.communicate(timeout=5)[1]
    check('exits cleanly on SIGTERM and removes the file', p.returncode == 0 and not flag.exists())
    print(err.strip().splitlines()[-1])
    print('ALL PASS' if ok else 'FAILURES'); sys.exit(0 if ok else 1)


if __name__ == '__main__':
    main()
