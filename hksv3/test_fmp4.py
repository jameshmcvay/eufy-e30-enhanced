"""Check of fmp4.c on the Mac: an H.265 test pattern (I and P frames, like the E30) and AAC-LC
16 kHz mono are muxed by test_fmp4 into fragmented MP4. Passes when ffmpeg reads the result with no
errors, sees hvc1 and mp4a at the source's size, rate and frame count, decodes picture for picture
and audio frame for audio frame what the sources decode to, every moof has a prft before it, and
the CMAF splitter (seydx's CMAFTracks, built into cmaf-ingest-sv.cjs) finds two tracks and
fragments that each start at a sync sample.

    python3 -I hksv3/test_fmp4.py WORK_DIR [SPLITTER.cjs]
"""
import json, os, struct, subprocess, sys

HERE = os.path.dirname(os.path.abspath(__file__))
CASES = [('1920x1080', 20, 8), ('3840x2160', 20, 4)]   # 1080 rows exercises the conformance window

def run(*cmd, **kw):
    return subprocess.run(cmd, capture_output=True, text=True, check=True, **kw)

def hashes(path, stream):
    out = run('ffmpeg', '-hide_banner', '-loglevel', 'error', '-i', path, '-map', '0:' + stream, '-f', 'framemd5', '-').stdout
    return [l.split(',')[-1].strip() for l in out.splitlines() if l and not l.startswith('#')]

def boxes(data):
    i, out = 0, []
    while i + 8 <= len(data):
        size, kind = struct.unpack('>I4s', data[i:i + 8])
        if size < 8: raise ValueError('bad box at %d' % i)
        out.append((kind.decode('latin1'), i, size)); i += size
    if i != len(data): raise ValueError('trailing bytes')
    return out

SPLIT = r'''
const m = require(process.argv[1]), b = require('fs').readFileSync(process.argv[2]);
const bx = []; for (let o = 0; o < b.length;) { const s = b.readUInt32BE(o); bx.push({ t: b.toString('latin1', o + 4, o + 8), o, s }); o += s; }
const mv = bx.findIndex(x => x.t === 'moov');
const tracks = m.splitInitSegment(b.subarray(0, bx[mv].o + bx[mv].s));
const frags = []; let start = null;
for (const x of bx.slice(mv + 1)) { if (start === null) start = x.o; if (x.t === 'mdat') { frags.push(b.subarray(start, x.o + x.s)); start = null; } }
const parts = frags.map(f => m.splitMediaSegment(f, tracks).map(p => ({ track: p.track.kind, sync: p.startsWithSync, duration: p.duration, samples: p.samples })));
console.log(JSON.stringify({ tracks: tracks.map(t => ({ kind: t.kind, codecs: t.codecs, width: t.width, height: t.height })),
  parts, times: frags.map(f => { const d = m.producerTime(f); return d ? d.getTime() : null; }) }));
'''

def check(work, splitter, size, fps, secs, hevc=None):
    """size, fps, secs describe the test pattern; with hevc, an existing stream of that size, rate and
    length is muxed instead (a capture from the camera) with a generated audio track."""
    w, h = map(int, size.split('x'))
    name = os.path.splitext(os.path.basename(hevc))[0] if hevc else size
    aac, mp4 = (os.path.join(work, '%s.%s' % (name, e)) for e in ('aac', 'mp4'))
    if not hevc:
        hevc = os.path.join(work, size + '.hevc')
        if not os.path.exists(hevc):
            run('nice', '-n', '19', 'ffmpeg', '-hide_banner', '-loglevel', 'error', '-y', '-f', 'lavfi', '-i',
                'testsrc2=size=%s:rate=%d' % (size, fps), '-t', str(secs), '-pix_fmt', 'yuv420p', '-c:v', 'libx265',
                '-preset', 'ultrafast', '-x265-params', 'aud=1:bframes=0:keyint=%d:min-keyint=%d:scenecut=0:log-level=error' % (2 * fps, 2 * fps),
                '-b:v', '3000k', '-f', 'hevc', hevc)
    if not os.path.exists(aac):
        run('ffmpeg', '-hide_banner', '-loglevel', 'error', '-y', '-f', 'lavfi', '-i', 'sine=frequency=440:sample_rate=16000',
            '-t', str(secs), '-ac', '1', '-c:a', 'aac', '-b:a', '32k', '-f', 'adts', aac)
    print(run(os.path.join(work, 'test_fmp4'), hevc, aac, str(fps), mp4).stdout.strip())

    errors = subprocess.run(['ffmpeg', '-hide_banner', '-loglevel', 'error', '-i', mp4, '-f', 'null', '-'],
                            capture_output=True, text=True).stderr.strip()
    assert not errors, 'ffmpeg errors: ' + errors[:400]
    streams = json.loads(run('ffprobe', '-v', 'error', '-show_entries',
                             'stream=codec_name,codec_tag_string,width,height,sample_rate,channels,nb_read_frames',
                             '-count_frames', '-of', 'json', mp4).stdout)['streams']
    v = [s for s in streams if s['codec_name'] == 'hevc'][0]
    a = [s for s in streams if s['codec_name'] == 'aac'][0]
    assert (v['codec_tag_string'], v['width'], v['height']) == ('hvc1', w, h), v
    assert (a['codec_tag_string'], a['sample_rate'], a['channels']) == ('mp4a', '16000', 1), a

    src_v, got_v = hashes(hevc, 'v'), hashes(mp4, 'v')
    assert len(src_v) == round(fps * secs) and got_v == src_v, 'video: %d source frames, %d muxed, %d equal' % (
        len(src_v), len(got_v), sum(x == y for x, y in zip(src_v, got_v)))
    # audio frames that start before the last picture ends; the rest has no video fragment to go in
    src_a, got_a = hashes(aac, 'a'), hashes(mp4, 'a')
    want = -(-len(src_v) * 16000 // (fps * 1024))
    assert got_a == src_a[:want], 'audio: %d source frames, %d muxed, %d expected, %d equal' % (
        len(src_a), len(got_a), want, sum(x == y for x, y in zip(src_a, got_a)))

    data = open(mp4, 'rb').read()
    kinds = [k for k, _, _ in boxes(data)]
    assert kinds[:2] == ['ftyp', 'moov'] and kinds[2:] == ['prft', 'moof', 'mdat'] * ((len(kinds) - 2) // 3), kinds[:8]

    res = json.loads(run('node', '-e', SPLIT, splitter, mp4).stdout)
    assert [t['kind'] for t in res['tracks']] == ['video', 'audio'], res['tracks']
    assert res['tracks'][0]['codecs'].startswith('hvc1.') and res['tracks'][1]['codecs'] == 'mp4a.40.2', res['tracks']
    assert all(len(p) == 2 and all(x['sync'] for x in p) for p in res['parts']), res['parts'][:3]
    vd = [p[0]['duration'] for p in res['parts']]
    assert all(abs(d - 2) < 1e-6 for d in vd[:-1]) and 0 < vd[-1] <= 2 + 1e-6, vd
    assert all(t is not None for t in res['times']) and res['times'] == sorted(res['times']), res['times']
    print('%s: ok (%s, %d fragments of %ss, %d pictures and %d audio frames identical)' % (
        name, res['tracks'][0]['codecs'], len(res['parts']), vd[0], len(got_v), len(got_a)))

def main():
    """WORK_DIR [SPLITTER.cjs [CAPTURE.h265 FPS]]: the test patterns, and a camera capture if given"""
    work = sys.argv[1]
    splitter = os.path.abspath(sys.argv[2] if len(sys.argv) > 2 else
                               os.path.join(os.path.dirname(HERE), 'local', 'scrypted-hksv3', 'cmaf-ingest-sv.cjs'))
    os.makedirs(work, exist_ok=True)
    run('cc', '-O2', '-Wall', '-Wextra', '-Werror', '-fsanitize=undefined', '-fno-sanitize-recover=undefined', '-o', os.path.join(work, 'test_fmp4'),
        os.path.join(HERE, 'test_fmp4.c'), os.path.join(HERE, 'fmp4.c'))
    for case in CASES:
        check(work, splitter, *case)
    if len(sys.argv) > 4:
        capture, fps = sys.argv[3], int(sys.argv[4])
        info = json.loads(run('ffprobe', '-v', 'error', '-count_frames', '-show_entries', 'stream=width,height,nb_read_frames',
                              '-of', 'json', capture).stdout)['streams'][0]
        check(work, splitter, '%dx%d' % (info['width'], info['height']), fps, int(info['nb_read_frames']) / fps, capture)

if __name__ == '__main__':
    main()
