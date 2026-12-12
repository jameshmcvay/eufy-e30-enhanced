"""Check of hk3tx's recordings on the Mac: an H.265 pattern (I and P frames, a key frame every 2 s)
and AAC audio go into stream-buffer files in real time (tools/ring_feeder.py), a recording is
started 7 s in with a 4 s pre-buffer, and a reader takes one media fragment every four seconds. Passes
when the joined recording decodes without errors, its pictures and coded audio frames are an unbroken run
of the source's, it starts at a key frame about 4 s before the start message, every moof has a prft,
the CMAF splitter reads two tracks of sync-start fragments, and nothing is left behind after 'E'.
Set HK3_TEST_PRIVACY to store or ring to request the clip immediately after re-enable.
The splitter is not part of this repository: without one, that check is skipped and says so.

    python3 -I hksv3/test_hk3tx_rec.py WORK_DIR [SPLITTER.cjs]
"""
import fcntl, json, os, shutil, signal, socket, struct, subprocess, sys, time

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(HERE)
BASE, FPS, SECS = 26039, 20, 18

def run(*cmd):
    return subprocess.run(cmd, capture_output=True, text=True, check=True)

def hashes(path, stream):
    out = run('ffmpeg', '-hide_banner', '-loglevel', 'error', '-i', path, '-map', '0:' + stream, '-f', 'framemd5', '-').stdout
    return [l.split(',')[-1].strip() for l in out.splitlines() if l and not l.startswith('#')]

def adts_frames(path):
    raw, out, i = open(path, 'rb').read(), [], 0
    while i + 7 <= len(raw) and raw[i] == 0xff:
        n = (raw[i + 3] & 3) << 11 | raw[i + 4] << 3 | raw[i + 5] >> 5
        out.append(raw[i + (7 if raw[i + 1] & 1 else 9):i + n]); i += n
    return out

def run_in(src, got):
    """index where got appears as an unbroken run in src, or -1"""
    for i in range(len(src) - len(got) + 1):
        if src[i:i + len(got)] == got: return i
    return -1

def boxes(data):
    i, out = 0, []
    while i + 8 <= len(data):
        size, kind = struct.unpack('>I4s', data[i:i + 8]); out.append((kind.decode('latin1'), i, size)); i += size
    assert i == len(data), 'trailing bytes'
    return out

SPLIT = r'''
const m = require(process.argv[1]), b = require('fs').readFileSync(process.argv[2]);
const bx = []; for (let o = 0; o < b.length;) { const s = b.readUInt32BE(o); bx.push({ t: b.toString('latin1', o + 4, o + 8), o, s }); o += s; }
const mv = bx.findIndex(x => x.t === 'moov'), tracks = m.splitInitSegment(b.subarray(0, bx[mv].o + bx[mv].s));
const frags = []; let start = null;
for (const x of bx.slice(mv + 1)) { if (start === null) start = x.o; if (x.t === 'mdat') { frags.push(b.subarray(start, x.o + x.s)); start = null; } }
console.log(JSON.stringify({ tracks: tracks.map(t => t.kind), sync: frags.map(f => m.splitMediaSegment(f, tracks).every(p => p.startsWithSync)),
  first: m.producerTime(frags[0]).getTime() }));
'''

def main():
    work = sys.argv[1]
    splitter = os.path.abspath(sys.argv[2] if len(sys.argv) > 2 else os.path.join(REPO, 'local', 'scrypted-hksv3', 'cmaf-ingest-sv.cjs'))
    os.makedirs(work, exist_ok=True)
    tx = os.path.join(work, 'hk3tx-mac')
    run(os.path.join(HERE, 'build_host.sh'), tx)
    src, aac = os.path.join(work, 'rec-src.hevc'), os.path.join(work, 'rec-src.aac')
    if not os.path.exists(src):
        run('nice', '-n', '19', 'ffmpeg', '-hide_banner', '-loglevel', 'error', '-y', '-f', 'lavfi', '-i', 'testsrc2=size=1280x720:rate=%d' % FPS,
            '-t', str(SECS), '-pix_fmt', 'yuv420p', '-c:v', 'libx265', '-preset', 'ultrafast',
            '-x265-params', 'aud=1:bframes=0:keyint=%d:min-keyint=%d:scenecut=0:repeat-headers=1:log-level=error' % (2 * FPS, 2 * FPS),
            '-b:v', '2000k', '-f', 'hevc', src)
        run('ffmpeg', '-hide_banner', '-loglevel', 'error', '-y', '-f', 'lavfi', '-i', 'sine=frequency=440:sample_rate=16000',
            '-t', str(SECS), '-ac', '1', '-c:a', 'aac', '-b:a', '32k', '-f', 'adts', aac)
    vring, aring, rec = (os.path.join(work, n) for n in ('rec-video.bin', 'rec-audio.bin', 'rec'))
    os.makedirs(rec, exist_ok=True)
    for f in os.listdir(rec): os.unlink(os.path.join(rec, f))
    generation = 0x1234abcd
    gen = struct.pack('<I', generation)
    for name in ('feedface-1.m4s', 'feedface-init.tmp', '1.m4s'):
        open(os.path.join(rec, name), 'wb').close()
    privacy = os.environ.get('HK3_TEST_PRIVACY')
    state, routes = (os.path.join(work, name) for name in ('switches', 'routes'))
    if os.path.exists(routes): os.unlink(routes)
    open(state, 'wb').write(bytes([int(privacy != 'ring'), 1, 1, 1]))
    feeder = os.path.join(REPO, 'tools', 'ring_feeder.py')
    # a 1 MB video buffer (about 4 s here) cannot reach back 4 s from a key frame on its own: the pre-buffer must
    feeders = [subprocess.Popen([sys.executable, '-I', feeder, src, vring, '--fps', str(FPS), '--loops', '1', '--size', str(1 << 20)]),
               subprocess.Popen([sys.executable, '-I', feeder, aac, aring, '--aac', '--loops', '1', '--pts-offset', '5000'])]   # audio on its own clock, as on the camera
    t0 = time.time(); time.sleep(0.5)
    log = open(os.path.join(work, 'rec-hk3tx.log'), 'w')
    env = dict(os.environ, HK3_SWITCH_FILE=state, HK3_ROUTE_FILE=routes)
    step = os.path.join(work, 'step-clock')
    if os.path.exists(step): os.unlink(step)
    if sys.platform == 'darwin':
        shim = os.path.abspath(os.path.join(work, 'clock-step.dylib'))
        run('cc', '-dynamiclib', os.path.join(HERE, 'test_clock_step.c'), '-o', shim)
        env.update(DYLD_INSERT_LIBRARIES=shim, HK3_TEST_CLOCK_STEP=step)
    proc = subprocess.Popen([tx, '--file', vring, '--audio-file', aring, '--rec-dir', rec, '--rec-audio', '1408:16000:1024',
                             '--base', str(BASE), '--prebuffer', '0' if privacy == 'ring' else '4000'], stderr=log,
                            env=env)
    asked = socket.socket(socket.AF_INET, socket.SOCK_DGRAM); asked.bind(('127.0.0.1', BASE + 6)); asked.setblocking(False)   # hk3.so's port
    ctl = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    send = lambda m: ctl.sendto(m, ('127.0.0.1', BASE))
    time.sleep(max(0, t0 + 7 - time.time()))
    if privacy:
        # Wait for source frame 140; loading the source can take longer on a busy Mac.
        with open(vring, 'rb', buffering=0) as f:
            while time.time() < t0 + 15:
                f.seek(32 + 140 * 56 + 40)
                if int.from_bytes(f.read(8), 'little') >= 7000: break
                time.sleep(.02)
            else: raise AssertionError('video feeder did not reach seven seconds')
        if privacy == 'ring':
            send(b'R' + struct.pack('<H', 4000) + gen); time.sleep(.15)
            assert not os.listdir(rec), 'recording started with the kept switch off'
        # Counters also cover an off/on pair between polls, with both datagrams lost.
        with open(routes + '.new', 'wb') as f: f.write(struct.pack('=5I', 0, 1, 1, 1, 7))
        os.replace(routes + '.new', routes)
    assert not os.listdir(rec), "abandoned recording survived sender startup"
    started = time.time(); send(b'R' + struct.pack('<H', 4000) + gen)
    parts, k, last_keep, next_read = [], 0, 0, 0
    until = started + 10 if privacy else t0 + SECS - 1.5
    while time.time() < until:
        if time.time() - last_keep > 1: send(b'K' + gen); last_keep = time.time()
        name = os.path.join(rec, '%08x-' % generation + ('init.mp4' if k == 0 else '%d.m4s' % k))
        if time.monotonic() >= next_read and os.path.exists(name):
            parts.append(open(name, 'rb').read()); os.unlink(name); k += 1
            if k == 1:
                directory = os.open(rec, os.O_RDONLY)
                try:
                    try: fcntl.flock(directory, fcntl.LOCK_SH | fcntl.LOCK_NB)
                    except BlockingIOError: pass
                    else: raise AssertionError('no producer holds this recording')
                finally: os.close(directory)
                open(step, 'wb').close()
            if k > 1: next_read = time.monotonic() + 4
        else: time.sleep(0.02)
    send(b'E' + gen); time.sleep(0.5)
    left = os.listdir(rec)
    proc.send_signal(signal.SIGTERM); proc.wait()
    for f in feeders: f.terminate(); f.wait()
    out = os.path.join(work, 'rec-out.mp4')
    open(out, 'wb').write(b''.join(parts))
    print(open(os.path.join(work, 'rec-hk3tx.log')).read().strip())

    assert k >= (3 if privacy else 4), 'only %d objects' % k
    for part in parts[1:]:
        trun = part.index(b'trun')  # video track first: count, data offset, then duration/size/flags
        count, = struct.unpack_from('>I', part, trun + 8)
        sync = [i for i in range(count) if not struct.unpack_from('>I', part, trun + 24 + 12*i)[0] & 0x10000]
        assert count == 4 * FPS and sync == [0, 2 * FPS], (count, sync)
    requests = []
    try:
        while True: requests.append(asked.recv(16))
    except BlockingIOError: pass
    assert requests == [b'G\x00'], 'key frames 2 s apart: HomeKit\'s interval asked for %r, not once' % requests
    assert not left, 'left behind: %s' % left
    errors = subprocess.run(['ffmpeg', '-hide_banner', '-loglevel', 'error', '-i', out, '-f', 'null', '-'], capture_output=True, text=True).stderr.strip()
    assert not errors, errors[:400]
    streams = json.loads(run('ffprobe', '-v', 'error', '-show_entries', 'stream=codec_name,codec_tag_string,width,height,sample_rate',
                             '-of', 'json', out).stdout)['streams']
    assert [(s['codec_name'], s['codec_tag_string']) for s in streams] == [('hevc', 'hvc1'), ('aac', 'mp4a')], streams
    src_v, got_v = hashes(src, 'v'), hashes(out, 'v')
    i = run_in(src_v, got_v)
    assert i >= 0, 'video: not an unbroken run of the source (%d pictures)' % len(got_v)
    assert (i == 8 * FPS if privacy else i % (2 * FPS) == 0 and FPS <= i <= 4 * FPS), 'video starts at picture %d' % i
    # audio compared as coded frames: a decoder starting mid-stream gives different samples at first
    copied = os.path.join(work, 'rec-out-audio.aac')
    run('ffmpeg', '-hide_banner', '-loglevel', 'error', '-y', '-i', out, '-map', '0:a', '-c:a', 'copy', '-f', 'adts', copied)
    src_a, got_a = adts_frames(aac), adts_frames(copied)
    j = run_in(src_a, got_a)
    assert j >= 0 and len(got_a) > 40, 'audio: %d frames, not an unbroken run of the source' % len(got_a)
    if privacy: assert j * 1024 / 16000 >= 7, 'audio predates re-enable'
    kinds = [b[0] for b in boxes(open(out, 'rb').read())]
    assert kinds[:2] == ['ftyp', 'moov'] and kinds[2:] == ['prft', 'moof', 'mdat'] * (k - 1), kinds[:8]
    if os.path.exists(splitter) and shutil.which('node'):
        res = json.loads(run('node', '-e', SPLIT, splitter, out).stdout)
        assert res['tracks'] == ['video', 'audio'] and all(res['sync']), res
        back = started - res['first'] / 1000
        assert (-2 <= back < 0 if privacy else 4.0 <= back < 6.5), 'pre-buffer reaches back %.1f s' % back
        reach = 'pre-buffer %.1f s' % back
    else:
        reach = "skipped: no CMAF splitter (second argument) or no node, so the tracks and the pre-buffer's reach were not read through one"
    print('ok: %d fragments, %d pictures from picture %d, %d audio frames, %s, nothing left behind' % (
        k - 1, len(got_v), i, len(got_a), reach))

if __name__ == '__main__':
    main()
