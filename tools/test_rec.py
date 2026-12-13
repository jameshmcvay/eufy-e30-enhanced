"""The recorder on the Mac: room made by a child while it records, the floor it stops at, a run of
refused frames, and a reader left a whole lap behind in the stream buffer.

    test_rec.py E30_REC_BINARY

A small H.265 stream from ffmpeg is published into a ring file as the camera's app would.
"""
import mmap, os, re, signal, struct, subprocess, sys, tempfile, threading, time
from pathlib import Path

N, ENTRY = 1000, 56
DATA = 32 + N * ENTRY + 16
FPS = 20

def check(name, ok):
    assert ok, name
    print('PASS', name, flush=True)

def access_units(data):
    """Split at access unit delimiters and drop them, as the camera's frames carry none."""
    starts = [m.start() for m in re.finditer(b'\x00\x00\x01', data)]
    cuts = [o - (1 if o and data[o - 1] == 0 else 0) for o in starts if ((data[o + 3] >> 1) & 0x3f) == 35] + [len(data)]
    def body(u):
        nxt = u.find(b'\x00\x00\x01', 4)
        return u[nxt - (1 if u[nxt - 1] == 0 else 0):] if nxt > 0 else u
    return [body(data[a:b]) for a, b in zip(cuts, cuts[1:])]

class Feeder(threading.Thread):
    """Publishes the frames in a loop at 20 a second: entry, payload, head. `garbage` swaps in bytes that are no frame."""
    def __init__(self, ring, frames, size):
        super().__init__(daemon=True)
        self.frames, self.size, self.garbage, self.stop, self.seq = frames, size, False, threading.Event(), 0
        with open(ring, 'wb') as f: f.truncate(DATA + size)
        self.file = open(ring, 'r+b'); self.m = mmap.mmap(self.file.fileno(), 0)
        struct.pack_into('<8I', self.m, 0, 0, 0, 0, 0, size, 0x20004, 0, 0x5555ffff)
    def run(self):
        m, size = self.m, self.size
        head = idx = 0; t0 = time.monotonic()
        while not self.stop.is_set():
            fr = self.frames[self.seq % len(self.frames)]
            key = any(((fr[o + 3] >> 1) & 0x3f) in range(16, 22) for o in (x.start() for x in re.finditer(b'\x00\x00\x01', fr)))
            if self.garbage: fr, key = b'\x55' * len(fr), False
            struct.pack_into('<8IQQ2I', m, 32 + idx * ENTRY, len(fr), head, int(key), 0, 320, 240, 0, FPS, self.seq, self.seq * 1000 // FPS, 0, 0)
            first = min(len(fr), size - head)
            m[DATA + head:DATA + head + first] = fr[:first]; m[DATA:DATA + len(fr) - first] = fr[first:]
            head = (head + len(fr)) % size; idx = (idx + 1) % N; self.seq += 1
            struct.pack_into('<I', m, 0, head)
            time.sleep(max(0, t0 + self.seq / FPS - time.monotonic()))

def wait_for(test, seconds=8):
    end = time.monotonic() + seconds
    while time.monotonic() < end:
        if test(): return True
        time.sleep(0.05)
    return False

def clips(root, kind='continue'):
    return sorted((root / 'Camera00' / kind).rglob('*.mp4'))

def video_samples(path):
    """Video samples in a clip, from its moof boxes"""
    d = path.read_bytes(); o = n = 0
    while o + 8 <= len(d):
        size, kind = struct.unpack_from('>I4s', d, o)
        if size < 8: break
        if kind == b'moof' and d[o + 8:o + size].find(b'tfhd') >= 0:
            at = o + 8 + d[o + 8:o + size].find(b'tfhd')
            n += struct.unpack_from('>I', d, at + 8)[0] == 1
        o += size
    return n

def main():
    rec = sys.argv[1]
    with tempfile.TemporaryDirectory() as t:
        t = Path(t); src = t / 'src.h265'
        subprocess.run(['ffmpeg', '-hide_banner', '-loglevel', 'error', '-y', '-f', 'lavfi', '-i', f'testsrc2=size=320x240:rate={FPS}', '-t', '4',
                        '-pix_fmt', 'yuv420p', '-c:v', 'libx265', '-preset', 'ultrafast',
                        '-x265-params', f'aud=1:bframes=0:keyint={FPS}:min-keyint={FPS}:scenecut=0:open-gop=0:repeat-headers=1:log-level=error', '-b:v', '600k', str(src)], check=True)
        frames = access_units(src.read_bytes())
        rate = sum(map(len, frames)) / (len(frames) / FPS)                      # bytes a second
        size = 1 << max(14, int(rate * 1.2).bit_length())                       # a ring that laps in a second or two
        ring, free, log = t / 'ring.bin', t / 'free-mb', t / 'rec.log'
        feeder = Feeder(ring, frames, size); feeder.start(); time.sleep(0.5)
        env = dict(os.environ, E30_REC_FREE_MB_FILE=str(free), TZ='UTC')

        def start(root, *extra):
            root.mkdir(exist_ok=True)
            return subprocess.Popen([rec, '--file', str(ring), '--root', str(root), '--segment', '2', '--reserve-mb', '1000', *extra],
                                    stderr=open(log, 'w'), env=env)
        def stop(p):
            p.send_signal(signal.SIGTERM); p.wait(timeout=5)
            return log.read_text()

        # 1. Below the reserve with old clips to delete: recording starts at once, a child deletes the oldest first.
        root = t / 'card1'
        old = [('continue', '20260101', '20260101000001'), ('event', '20260101', '20260101000002'), ('continue', '20260101', '20260101000003'),
               ('continue', '20260102', '20260102000000')]
        for kind, day, name in old:
            d = root / 'Camera00' / kind / day[:6] / day; d.mkdir(parents=True, exist_ok=True); (d / f'{name}.mp4').write_bytes(b'old')
        keep = root / 'Camera00/continue/202601/20260102/notes.txt'; keep.write_text('not ours')
        free.write_text('900')
        p = start(root, '--retention', 'oldest')
        opened = wait_for(lambda: 'H.265 320x240' in log.read_text(), 4)
        gone = wait_for(lambda: log.read_text().count('removed') == len(old))
        text = log.read_text()
        check('below the reserve, a clip opens while old ones are still there to delete', opened)
        check('the child deletes every old clip, the oldest first, from both folders',
              gone and re.findall(r'removed .*/(\d{14})\.mp4', text) == [name for _, _, name in old])
        check('a day left empty is removed, one with another file is not', not (root / 'Camera00/event/202601/20260101').exists() and keep.exists())
        free.write_text('1100'); time.sleep(2.6)
        text = stop(p)
        done = [c for c in clips(root) if c.stat().st_size > 1000]
        check(f'recording went on through it: {len(done)} clips, {[video_samples(c) for c in done]} frames',
              len(done) >= 2 and all(video_samples(c) >= FPS for c in done[:-1]) and 'refused' not in text)

        # 2. Below seven eighths of the reserve and nothing to delete: no clip until there is room.
        root = t / 'card2'; free.write_text('800')
        p = start(root, '--retention', 'oldest')
        time.sleep(2.5)
        check('under the floor with nothing to delete: not recording, and said so', not clips(root) and 'less than 1000 MiB free' in log.read_text())
        free.write_text('1100')
        check('with room again a clip opens', wait_for(lambda: len(clips(root)) == 1, 4))
        stop(p)

        # 3. Frames that are no frames: after three seconds of them the clip is closed and the reader starts again.
        root = t / 'card3'
        p = start(root)
        assert wait_for(lambda: len(clips(root)) == 1, 4)
        time.sleep(1.0); feeder.garbage = True
        told = wait_for(lambda: 'the reader starts again' in log.read_text(), 6)
        feeder.garbage = False
        resumed = wait_for(lambda: log.read_text().count('H.265 320x240') >= 2, 4)
        text = stop(p)
        check('a run of refused frames closes the clip and restarts the reader', told and re.search(r'6\d frames refused in a row', text))
        check('and the next key frame opens a new clip', resumed)

        # 4. Held for longer than the ring takes to lap, but so that the distance left looks small.
        root = t / 'card4'
        p = start(root)
        assert wait_for(lambda: len(clips(root)) == 1, 4)
        time.sleep(1.0)
        p.send_signal(signal.SIGSTOP); time.sleep(1.4 * size / rate); p.send_signal(signal.SIGCONT)
        told = wait_for(lambda: 'fallen a lap behind' in log.read_text(), 4)
        time.sleep(2.6)
        text = stop(p)
        check('a reader stopped for 1.4 laps notices and starts again', told)
        check('and no overwritten frame reaches a clip', 'refused' not in text and 'the reader starts again' not in text)
        feeder.stop.set()

if __name__ == '__main__': main()
