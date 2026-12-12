"""End-to-end check of hk3tx on the Mac: a 4K H.265 test pattern goes through a stream-buffer
file, hk3tx packetizes and encrypts it, and ffmpeg's own SRTP and RTP code receives, decrypts
and decodes it. Passes when ffmpeg reports no errors and every received picture matches the
source picture for picture. Meanwhile a phone's microphone is played to it (phone_talk.c: AAC-ELD
as a phone sends it, under the session's audio key): the voice must come out of talk.c as the same
tones, and again from the units meant for the camera's speaker, decoded as the camera app would.

    python3 -I hksv3/test_hk3tx.py HK3TX_BINARY WORK_DIR
"""
import base64, math, os, re, socket, struct, subprocess, sys, time

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(HERE)
BASE, PHONE_PORT = 15039, 50000

def tlv(t, v): return bytes([t, len(v)]) + v

def framemd5(path):
    out = subprocess.run(['ffmpeg', '-hide_banner', '-loglevel', 'error', '-i', path, '-f', 'framemd5', '-'],
                         capture_output=True, text=True, check=True).stdout
    return [l.split(',')[-1].strip() for l in out.splitlines() if l and not l.startswith('#')]

def tone(pcm, hz, rate=16000):
    """Goertzel power of one frequency, as a share of the signal's power"""
    if not pcm: return 0.0
    w = 2 * math.pi * hz / rate; c = 2 * math.cos(w); s1 = s2 = 0.0
    for x in pcm: s1, s2 = x + c * s1 - s2, s1
    p = s1 * s1 + s2 * s2 - c * s1 * s2
    return p / (len(pcm) * sum(x * x for x in pcm) / 2 or 1)

def tones(path):
    """Quarter seconds of a PCM file that are 440 Hz, that are 1000 Hz, how many there are, and the level in dBFS"""
    raw = open(path, 'rb').read() if os.path.exists(path) else b''
    pcm = struct.unpack(f'<{len(raw) // 2}h', raw[:len(raw) // 2 * 2])
    shares = [(tone(pcm[i:i + 4000], 440), tone(pcm[i:i + 4000], 1000)) for i in range(4000, len(pcm) - 3999, 4000)]
    rms = math.sqrt(sum(x * x for x in pcm[4000:]) / max(1, len(pcm) - 4000))
    return sum(a > 0.9 for a, b in shares), sum(b > 0.9 for a, b in shares), len(shares), 20 * math.log10(rms / 32768) if rms else -120

def main():
    tx, work = sys.argv[1], sys.argv[2]; os.makedirs(work, exist_ok=True)
    out = lambda *c: subprocess.run(c, capture_output=True, text=True, check=True).stdout.strip()
    fdk = out(os.path.join(HERE, 'fdk.sh'), 'mac'); fs = os.path.join(fdk, '..', 'src', 'fdk-aac-2.0.3')
    tone_tool, phone, eld_check, voice, pcmf, flag, unitsf, playedf = (os.path.join(work, n) for n in
        ('sound_tone', 'phone_talk', 'talk_eld_check', 'voice.units', 'talk.pcm', 'play-flag', 'talk.units', 'played.pcm'))
    subprocess.run(['c++', '-x', 'c', '-O2', '-w', '-I' + os.path.join(fs, 'libAACenc/include'), '-I' + os.path.join(fs, 'libSYS/include'),
                    os.path.join(HERE, 'sound_tone.c'), '-x', 'none', os.path.join(fdk, 'libfdk.a'), '-o', tone_tool], check=True)
    subprocess.run(['c++', '-x', 'c', '-O2', '-w', '-I' + os.path.join(fs, 'libAACdec/include'), '-I' + os.path.join(fs, 'libSYS/include'),
                    os.path.join(HERE, 'talk_eld_check.c'), '-x', 'none', os.path.join(fdk, 'libfdk.a'), '-o', eld_check], check=True)
    subprocess.run(['cc', '-O2', '-Wall', '-Wextra', '-Werror', '-Wno-unused-function', '-I' + HERE, os.path.join(HERE, 'phone_talk.c'), '-o', phone], check=True)
    subprocess.run([tone_tool, voice, '4', '440', '1000', 'talk'], check=True)
    open(flag, 'w').close()
    for p in (pcmf, unitsf, playedf):
        if os.path.exists(p): os.unlink(p)
    speaker = socket.socket(socket.AF_INET, socket.SOCK_DGRAM); speaker.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, 1 << 20)
    speaker.bind(('127.0.0.1', BASE + 6)); speaker.setblocking(False)             # where hk3.so would take the units for the speaker
    src, ring, sdp, got = (os.path.join(work, n) for n in ('test-ip.h265', 'ring.bin', 'rx.sdp', 'got.h265'))
    if not os.path.exists(src):
        subprocess.run(['ffmpeg', '-hide_banner', '-loglevel', 'error', '-y', '-f', 'lavfi', '-i', 'testsrc2=size=3840x2160:rate=15',
                        '-t', '8', '-pix_fmt', 'yuv420p', '-c:v', 'libx265', '-preset', 'ultrafast',
                        '-x265-params', 'aud=1:bframes=0:keyint=30:min-keyint=30:scenecut=0:repeat-headers=1:log-level=error', '-b:v', '3000k', src], check=True)
    for p in (ring, got):
        if os.path.exists(p): os.unlink(p)
    key, salt = os.urandom(16), os.urandom(14)
    open(sdp, 'w').write('v=0\no=- 0 0 IN IP4 127.0.0.1\ns=hk3tx\nc=IN IP4 127.0.0.1\nt=0 0\n'
                         f'm=video {PHONE_PORT} RTP/SAVP 99\na=rtpmap:99 H265/90000\n'
                         f'a=crypto:1 AES_CM_128_HMAC_SHA1_80 inline:{base64.b64encode(key + salt).decode()}\n')
    feeder = subprocess.Popen([sys.executable, '-I', os.path.join(REPO, 'tools/ring_feeder.py'), src, ring, '--fps', '15', '--loops', '4'])
    time.sleep(1.5)
    missing = subprocess.run([tx, '--file', ring, '--audio-file', os.path.join(work, 'absent-audio')],
                             capture_output=True, timeout=3)
    assert missing.returncode == 1 and b'hk3tx ready' not in missing.stderr
    routes = os.path.join(work, 'routes')
    with open(routes, 'wb') as f: f.write(struct.pack('=5I', 0, 1, 1, 1, 0))
    log = os.path.join(work, 'hk3tx.log')
    with open(log, 'wb') as f: f.write(b'.' * 262145)
    sender = subprocess.Popen([tx, '--file', ring, '--base', str(BASE), '--talk-pcm', pcmf, '--talk-play-flag', flag, '--talk-codec', 'lc'],
                              stderr=open(log, 'a'), env=dict(os.environ, HK3_ROUTE_FILE=routes))
    rx = subprocess.Popen(['ffmpeg', '-hide_banner', '-loglevel', 'warning', '-protocol_whitelist', 'file,udp,rtp',
                           '-buffer_size', '1048576', '-i', sdp, '-t', '6', '-c', 'copy', '-f', 'hevc', got], stderr=subprocess.PIPE, text=True)
    time.sleep(1.5)
    with open(ring, 'rb') as f: index = f.read(32 + 1000 * 56)
    before = max(struct.unpack_from('<Q', index, 32 + 56 * i + 32)[0] for i in range(1000))
    with open(routes + '.new', 'wb') as f: f.write(struct.pack('=5I', 0, 1, 1, 1, 7))
    os.replace(routes + '.new', routes)
    session = os.urandom(16)
    addr = tlv(1, b'\0') + tlv(2, b'127.0.0.1') + tlv(3, struct.pack('<H', PHONE_PORT)) + tlv(4, struct.pack('<H', PHONE_PORT + 2))
    srtp = tlv(2, key) + tlv(3, salt) + tlv(1, b'\0')
    c = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    # Every numeric field has its own width; the other port can still be valid.
    fields = [bytes([0]), b'127.0.0.1', struct.pack('<H', PHONE_PORT), struct.pack('<H', PHONE_PORT + 2)]
    def setup(address, params):
        return b'S' + struct.pack('<II', 1, 2) + tlv(1, session) + tlv(3, address) + tlv(4, params) + tlv(5, srtp)
    for wrong in (0, 2, 3):
        address = b''.join(tlv(i + 1, v + bytes(1) if i == wrong else v) for i, v in enumerate(fields))
        c.sendto(setup(address, srtp), ('127.0.0.1', BASE))
    c.sendto(setup(addr, tlv(2, key) + tlv(3, salt) + tlv(1, bytes(2))), ('127.0.0.1', BASE))
    c.sendto(b'S' + struct.pack('<II', 0x1234abcd, 0x5678ef01) + tlv(1, session) + tlv(3, addr) + tlv(4, srtp) + tlv(5, srtp), ('127.0.0.1', BASE))
    def active():
        c.settimeout(2)
        c.sendto(b'?\x02' + session, ('127.0.0.1', BASE))
        return c.recv(2)
    assert active() == b'\x01'
    time.sleep(0.2)
    c.sendto(b'C' + tlv(1, session) + tlv(2, b'\x02') + tlv(3, b'\x01'), ('127.0.0.1', BASE))
    talker = subprocess.Popen([phone, key.hex(), salt.hex(), str(BASE + 3), voice], stdout=subprocess.PIPE, text=True)
    err = rx.communicate(timeout=60)[1]
    sent = re.search(r'(\d+) units sent', talker.communicate(timeout=30)[0])
    with open(routes + '.new', 'wb') as f: f.write(struct.pack('=5I', 0, 1, 2, 1, 5))
    os.replace(routes + '.new', routes)   # disable RTP only, drop the notification
    time.sleep(0.3)
    assert active() == b'\x00'
    sender.terminate(); sender.wait(); feeder.terminate(); feeder.wait()
    text = open(os.path.join(work, 'hk3tx.log')).read()
    assert text.count('not an IPv4 controller address') == 3 and 'setup: SRTP is not AES_CM' in text
    assert os.path.getsize(log) < 262144 and "stopped (streaming switch)" in text
    print(text.rstrip())
    with open(unitsf, 'wb') as f:
        n_units = 0
        while True:
            try: m = speaker.recv(2048)
            except BlockingIOError: break
            if m[:1] == b'P': f.write(struct.pack('>H', len(m) - 1) + m[1:]); n_units += 1
    played = subprocess.run([eld_check, 'lc', unitsf, playedf], capture_output=True, text=True)
    handed = re.search(r"the phone's microphone: (\d+) AAC-ELD units handed on, (\d+) packets not opened", text)
    summary = re.search(r'talk direct: (\d+) frames decoded in all, level (-?\d+) dBFS, peak (-?\d+) dBFS, (\d+) concealed, (\d+) not decodable', text)
    v_low, v_high, v_n, v_db = tones(pcmf); p_low, p_high, p_n, p_db = tones(playedf)
    problems = [l for l in err.splitlines() if l.strip()]
    print('ffmpeg said:', *problems[:12], sep='\n  ') if problems else print('ffmpeg said nothing')
    want, have = framemd5(src), framemd5(got)[:-1]       # ffmpeg's -t can cut the last picture short
    start = next((i for i in range(len(want)) if want[i] == have[0]), None) if have else None
    looped = want * 5
    match = start is not None and looped[start:start + len(have)] == have
    print(f'received {len(have)} pictures, starting at source picture {start}; all match the source: {match}')
    bad = [l for l in problems if re.search(r'HMAC|mismatch|error|corrupt|missing|invalid', l, re.I)]
    ok = match and len(have) >= 60 and not bad and start > before
    checks = [
        (sent is not None and int(sent.group(1)) >= 128 and handed is not None and handed.group(1) == sent.group(1) and handed.group(2) == '0',
         f"the phone's microphone: every unit sent is opened (SRTP across a sequence wrap) and handed on: {sent.group(0) if sent else 'none'}; {handed.group(0) if handed else 'none'}"),
        (summary is not None and summary.group(1) == (sent.group(1) if sent else '') and summary.group(5) == '0' and abs(v_db - -15.05) < 1.5,
         f"decoded as the app's stock decoder is opened, every unit: {summary.group(0) if summary else 'no summary'}; {v_db:.1f} dBFS"),
        (v_low >= 5 and v_high >= 5 and v_low + v_high >= v_n - 3, f'the voice is the tones that went in, 440 Hz then 1000 Hz: {v_low} and {v_high} of {v_n} quarter seconds'),
        (played.returncode == 0 and n_units >= 55 and p_low >= 5 and p_high >= 5 and abs(p_db - -15.05) < 2,
         f"what the speaker would get, decoded as the camera app would (ADTS AAC-LC): {n_units} units, {p_low} and {p_high} of {p_n} quarter seconds, {p_db:.1f} dBFS ({played.stdout.strip()})"),
    ]
    for good, what in checks:
        print(('ok   ' if good else 'FAIL ') + what); ok = ok and good
    print('PASS' if ok else 'FAIL')
    return 0 if ok else 1

if __name__ == '__main__':
    sys.exit(main())
