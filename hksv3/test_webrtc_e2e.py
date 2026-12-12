"""End-to-end check of hk3tx's WebRTC on the Mac, with werift as Apple's relay
(test_webrtc_peer.mjs): a 4K H.265 test pattern without B-frames, as the camera sends, goes through a stream-buffer file, hk3tx offers,
werift answers and connects over ICE, DTLS and SRTP, and each SFrame it receives is opened by the
peer's own JavaScript SFrame. Passes when the offer has what Apple asks for, both ends accept each
other, every frame opens, the first is a key frame with its parameter sets, ffmpeg decodes the
result without errors and every picture matches the source, and End closes the session.

    python3 -I hksv3/test_webrtc_e2e.py WORK_DIR [WERIFT_DIR]
"""
import json, math, os, re, shutil, socket, struct, subprocess, sys, time

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(HERE)
BASE = 16039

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

def main():
    work = sys.argv[1]; os.makedirs(work, exist_ok=True)
    werift = sys.argv[2] if len(sys.argv) > 2 else os.path.expanduser('~/.local/state/eufy-e30/build/webrtc-peer/node_modules/..')
    node = shutil.which('node') or os.environ.get('NODE')
    if not node or not os.path.isdir(os.path.join(werift, 'node_modules', 'werift')):
        print('skip  test_webrtc_e2e.py (needs node, and werift from npm in a folder given as the second argument)'); return
    tx = os.path.join(work, 'hk3tx')
    subprocess.run([os.path.join(HERE, 'build_host.sh'), tx], check=True)
    src, ring, got, ipf, log, pcmf = (os.path.join(work, n) for n in ('test-ip-g60.h265', 'ring.bin', 'got.h265', 'ip', 'hk3tx.log', 'talk.pcm'))
    tone_tool = os.path.join(work, 'talk_tone')
    opus_dir = subprocess.run([os.path.join(HERE, 'opus.sh'), 'mac'], check=True, capture_output=True, text=True).stdout.strip()
    subprocess.run(['cc', '-O2', '-I' + os.path.join(os.path.dirname(opus_dir), 'opus-1.5.2', 'include'), '-o', tone_tool,
                    os.path.join(HERE, 'talk_tone.c'), os.path.join(opus_dir, 'libopus.a'), '-lm'], check=True)
    subprocess.run([tone_tool, os.path.join(work, 'voice.opus'), '4', '16', '440', '1000'], check=True)    # the voice stream the reoffer names
    subprocess.run([tone_tool, os.path.join(work, 'copy.opus'), '4', '32', '700', '700'], check=True)     # the second stream, with bigger packets
    # the camera app's side of Talk's playback: FDK's decoder, opened as the app opens its own
    fdk_dir = subprocess.run([os.path.join(HERE, 'fdk.sh'), 'mac'], check=True, capture_output=True, text=True).stdout.strip()
    fdk_src = os.path.join(os.path.dirname(fdk_dir), 'src', 'fdk-aac-2.0.3')
    eld_check, flag, unitsf, playedf = (os.path.join(work, n) for n in ('talk_eld_check', 'play-flag', 'talk.units', 'played.pcm'))
    subprocess.run(['cc', '-O2', '-w', '-I' + os.path.join(fdk_src, 'libAACdec/include'), '-I' + os.path.join(fdk_src, 'libSYS/include'),
                    '-c', os.path.join(HERE, 'talk_eld_check.c'), '-o', eld_check + '.o'], check=True)
    subprocess.run(['c++', '-o', eld_check, eld_check + '.o', os.path.join(fdk_dir, 'libfdk.a')], check=True)
    open(flag, 'w').close()
    # the camera's sound: AAC-ELD as the app makes it, 8 s of two tones from the peer's first frame on, in a buffer file of its own, and silence after
    sound_tone, sound_check, soundu, aring, sound_got, sound_pcm = (os.path.join(work, n) for n in ('sound_tone', 'sound_check', 'sound.units', 'audio-ring.bin', 'sound-got.opus', 'sound-got.pcm'))
    subprocess.run(['c++', '-x', 'c', '-O2', '-w', '-I' + os.path.join(fdk_src, 'libAACenc/include'), '-I' + os.path.join(fdk_src, 'libSYS/include'),
                    os.path.join(HERE, 'sound_tone.c'), '-x', 'none', os.path.join(fdk_dir, 'libfdk.a'), '-o', sound_tone], check=True)
    subprocess.run(['cc', '-O2', '-I' + os.path.join(os.path.dirname(opus_dir), 'opus-1.5.2', 'include'), os.path.join(HERE, 'sound_check.c'),
                    os.path.join(opus_dir, 'libopus.a'), '-lm', '-o', sound_check], check=True)
    subprocess.run([sound_tone, soundu, '4', '440', '1000'], check=True)
    if not os.path.exists(src):
        subprocess.run(['ffmpeg', '-hide_banner', '-loglevel', 'error', '-y', '-f', 'lavfi', '-i', 'testsrc2=size=3840x2160:rate=15',
                        '-t', '8', '-pix_fmt', 'yuv420p', '-c:v', 'libx265', '-preset', 'ultrafast',
                        '-x265-params', 'aud=1:keyint=60:bframes=0:repeat-headers=1:log-level=error', '-b:v', '3000k', src], check=True)
    sound_start = os.path.join(work, 'sound-start')
    for p in (ring, got, pcmf, sound_start, sound_got, os.path.join(work, 'routes')):
        if os.path.exists(p): os.unlink(p)
    open(ipf, 'w').write('127.0.0.1\n')
    keys = socket.socket(socket.AF_INET, socket.SOCK_DGRAM); keys.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, 1 << 20)
    keys.bind(('127.0.0.1', BASE + 6)); keys.setblocking(False)
    feeder = subprocess.Popen([sys.executable, '-I', os.path.join(REPO, 'tools/ring_feeder.py'), src, ring, '--fps', '15', '--loops', '4'])
    sound_feeder = subprocess.Popen([sys.executable, '-I', os.path.join(REPO, 'tools/ring_feeder.py'), soundu, aring, '--units', str(16000 / 480), '--size', str(1 << 16), '--loops', '2', '--wait-for', sound_start])
    time.sleep(1.5)
    sender = subprocess.Popen([tx, '--file', ring, '--base', str(BASE), '--ip-file', ipf, '--prebuffer', '0', '--audio-file', aring, '--talk-pcm', pcmf, '--talk-play-flag', flag, '--talk-codec', 'eld'],
                              stderr=open(log, 'w'), env=dict(os.environ, HK3_ROUTE_FILE=os.path.join(work, 'routes')))
    time.sleep(3.0)                     # lands the connection mid-way between the feeder's key frames, 4 s apart
    peer = subprocess.run([node, os.path.join(HERE, 'test_webrtc_peer.mjs'), str(BASE), work, werift, '7'], capture_output=True, text=True, timeout=60)
    time.sleep(0.5)
    sender.terminate(); sender.wait(); feeder.terminate(); feeder.wait(); sound_feeder.terminate(); sound_feeder.wait()
    asks, units, views = [], [], []     # what hk3.so would get: key-frame requests, Talk's access units for the speaker, word of an open view
    while True:
        try: m = keys.recv(2048)
        except BlockingIOError: break
        (units if m[:1] == b'P' else views if m[:1] == b'T' else asks).append(m)
    with open(unitsf, 'wb') as f:
        for u in units: f.write(struct.pack('>H', len(u) - 1) + u[1:])
    played = subprocess.run([eld_check, 'eld', unitsf, playedf], capture_output=True, text=True)
    praw = open(playedf, 'rb').read() if os.path.exists(playedf) else b''
    ppcm = struct.unpack('<%dh' % (len(praw) // 2), praw)
    text = open(log).read()
    print(text.rstrip())
    if peer.stderr.strip(): print('node said:', peer.stderr.strip()[-1500:])
    r = json.load(open(os.path.join(work, 'peer-result.json')))
    print(json.dumps(r, indent=1))
    dec = subprocess.run(['ffmpeg', '-hide_banner', '-loglevel', 'error', '-i', got, '-f', 'null', '-'], capture_output=True, text=True)
    want, have = framemd5(src), framemd5(got) if os.path.getsize(got) else []
    start = next((i for i in range(len(want)) if have and want[i] == have[0]), None)
    match = start is not None and (want * 6)[start:start + len(have)] == have
    v, o = r.get('video', {}), r.get('offer', {})
    raw = open(pcmf, 'rb').read() if os.path.exists(pcmf) else b''
    pcm = struct.unpack('<%dh' % (len(raw) // 2), raw)
    tk = r.get('talk', {})
    au = r.get('audio', {})
    sc = subprocess.run([sound_check, sound_got, sound_pcm], capture_output=True, text=True) if os.path.exists(sound_got) else None
    sound_ok, sound_said = sc is not None and sc.returncode == 0, sc.stdout.strip() if sc else 'nothing arrived'
    sraw = open(sound_pcm, 'rb').read() if sound_ok else b''
    spcm = struct.unpack(f'<{len(sraw) // 2}h', sraw[:len(sraw) // 2 * 2])
    s_shares = [(tone(spcm[i:i + 4000], 440), tone(spcm[i:i + 4000], 1000)) for i in range(4000, len(spcm) - 3999, 4000)]
    s_low, s_high = sum(a > 0.9 for a, b in s_shares), sum(b > 0.9 for a, b in s_shares)
    picked = re.search(r'voice stream ([0-9a-f]{8}) \(named in the reoffer\), payload type 119, (\d+) bytes a packet, (\d+) ticks apart \((\d+) Hz\), of (\d+) streams', text)
    summary = re.search(r'talk 0: (\d+) frames decoded in all, level (-?\d+) dBFS, peak (-?\d+) dBFS, (\d+) concealed, (\d+) not decodable', text)
    mic = re.search(r"the viewer's microphone: (\d+) frames handed on, voice stream ([0-9a-f]{8}) \((\d+) packets, (\d+) opened, (\d+) failing SRTP, (\d+) failing SFrame, (\d+) without a key\)", text)
    # the PCM once the voice stream was picked: 440 Hz until the middle of the 4 s, then 1000 Hz; 2 s of each would be 32000 samples
    frames = int(summary.group(1)) if summary else 0
    half = len(pcm) - 32000 if len(pcm) > 32000 else len(pcm) // 2
    first, second = pcm[1600:max(1600, half - 1600)], pcm[half + 1600:len(pcm) - 1600]
    tones = [round(tone(first, 440), 2), round(tone(first, 1000), 2), round(tone(second, 1000), 2), round(tone(second, 440), 2), round(tone(pcm[1600:], 700), 3)]
    phalf = len(ppcm) - 32000 if len(ppcm) > 32000 else len(ppcm) // 2      # the encoder and decoder add a delay at the front
    ptones = [round(tone(ppcm[2400:max(2400, phalf - 2400)], 440), 2), round(tone(ppcm[phalf + 2400:len(ppcm) - 2400], 1000), 2), round(tone(ppcm[2400:], 700), 3)]
    prms = math.sqrt(sum(x * x for x in ppcm) / len(ppcm)) if ppcm else 0
    plevel = 20 * math.log10(prms / 32768) if prms else -99
    rms = math.sqrt(sum(x * x for x in pcm) / len(pcm)) if pcm else 0
    level = 20 * math.log10(rms / 32768) if rms else -99
    m = re.search(r'first frame ([0-9.]+) s after connecting, (.*)', text)
    first = (float(m.group(1)), m.group(2)) if m else None
    checks = [
        (r.get('unknownSessionStatus') == 1, 'a write for an unknown session gets Unknown Session Identifier'),
        (o.get('status') == 0 and o.get('sessionBytes') == 16 and o.get('groupKeyBytes') == 32 and o.get('kid') == 0x100, 'offer: success, a session UUID, a 32-byte SFrame key with KID 0x100'),
        (all(o.get('has', {}).values()) and o.get('tlvCandidates') == 1, 'offer: BUNDLE, actpass, H.265 SRST, Opus, rid and simulcast, bitrate lines, host candidate (also as a TLV)'),
        (r.get('answerSetup') == 'active' and r.get('answerStatus') == 0, 'answer: werift takes setup:active and hk3tx accepts the answer'),
        ('connected' in r.get('states', []) and r.get('authenticatedCamera'), "werift connects and the camera's certificate matches the offer's fingerprint"),
        (v.get('frames', 0) >= 60 and not v.get('failures') and v.get('ctrSequential') and v.get('ssrcMatches'), 'video: at least 60 frames, every SFrame opens, counters run on, the SSRC is the offered one'),
        (v.get('keyFirst') and v.get('paramSetsFirst') and not v.get('aud'), 'video: starts at a key frame with VPS, SPS and PPS in band, no access unit delimiters'),
        (not v.get('seqGaps') and not v.get('tsBackwards'), 'video: no sequence gaps, timestamps only go forward'),
        (dec.returncode == 0 and not dec.stderr.strip() and match, f'ffmpeg decodes it cleanly and all {len(have)} pictures match the source from picture {start}'),
        (r.get('endStatus') == 0 and r.get('afterEndStatus') == 1 and 'closed (the hub ended it)' in text, 'End closes the session; a second End finds none'),
        ('first frame' in text and 'connected' in text, 'hk3tx logs the connection and the first frame'),
        (len(asks) >= 2 and all(a == b'K\0' for a in asks), f'hk3tx asks hk3.so for key frames (K, stream 0) at the start and on the PLI: {len(asks)}'),
        (views[:1] == [b'T\1'] and views[-1:] == [b'T\0'] and views.count(b'T\0') == 1,
         f"hk3tx tells hk3.so while the view is open and once when it has closed, for the app's speaker: {views.count(bytes([84, 1]))} and {views.count(bytes([84, 0]))}"),
        (first is not None and first[0] <= 1.0, f'first frame within 1 s of connecting: {first[0] if first else None} s ({first[1] if first else "none"}); '
                                               'the feeder cannot make a key frame on request, so after 700 ms the last is replayed'),
        (v.get('framesInSecondAfterPli', 0) >= 10 and v.get('longestGapMsAfterFirst', 9999) < 1000, f"frames keep coming after the PLI: {v.get('framesInSecondAfterPli')} in the next second, longest gap {v.get('longestGapMsAfterFirst')} ms"),
        (r.get('relayReoffer', {}).get('status') == 0 and r.get('relayReoffer', {}).get('sections') == 3 and r.get('relayReoffer', {}).get('mids') == ['0', '1', 'talk-mid'] and r.get('relayReoffer', {}).get('dirs') == ['sendonly', 'sendonly', 'recvonly']
         and r.get('relayReoffer', {}).get('passive') and r.get('relayReoffer', {}).get('bundle') and r.get('relayReoffer', {}).get('talkCodec') and r.get('relayReoffer', {}).get('ridSend') and r.get('relayReoffer', {}).get('sameIce'),
         f"the hub's renegotiation answered: three sections in order, sendonly/sendonly/recvonly, setup:passive, same ICE: {r.get('relayReoffer', {})}"),
        (r.get('weriftReofferStatus') == 0 and r.get('weriftReofferApplied') and r.get('framesAfterReoffer', 0) >= 30,
         f"werift renegotiates mid-stream, applies the answer, and video goes on: {r.get('framesAfterReoffer')} frames after, {r.get('weriftReofferError', 'no error')}"),
        (au.get('packets', 0) >= 250 and au.get('opened') == au.get('packets') and not au.get('failures') and au.get('ssrcMatches') and au.get('tsSteps') == [960]
         and 380 <= au.get('sound', 0) <= 402 and [k for k, n in au.get('runs', [])] == ['silence', 'sound', 'silence'] and au['runs'][2][1] >= 50,
         f"audio: silence, then the camera's sound for the 8 s its buffer has any (400 packets), then silence again, on the offered SSRC, each packet opened with suite 0x0008 and 960 ticks after the last: {au}"),
        (sound_ok and s_low >= 4 and s_high >= 4 and s_low + s_high >= len(s_shares) - 4,
         f"the camera's sound arrives as it went in: 440 Hz and 1000 Hz in turn, {s_low} and {s_high} of {len(s_shares)} quarter seconds ({sound_said})"),
        (tk.get('addStatus') == 0 and tk.get('removeStatus') == 0 and 'update session, 1 receive keys added, 0 removed, KIDs +2a' in text
         and 'update session, 0 receive keys added, 1 removed, KIDs -2a' in text, f"Update Session: the viewer's key (KID 2a) stored, later removed: {tk.get('addStatus')}, {tk.get('removeStatus')}"),
        (picked is not None and picked.group(1) == '5eed0001' and picked.group(3) == '960' and picked.group(4) == '48000' and picked.group(5) == '2',
         f"of the two microphone streams the one the reoffer named is the voice, though the other has bigger packets: {picked.group(0) if picked else 'none'}"),
        # of the 3 sent before the key, the last can be read after the key is stored when the Mac is busy
        (mic is not None and mic.group(5) == '0' and mic.group(6) == '1' and 1 <= int(mic.group(7)) - tk.get('afterRemoval', -99) <= 3
         and int(mic.group(4)) + 1 + int(mic.group(7)) == int(mic.group(3)) == tk.get('voiceSent'),
         f"one replay after a duplicate key update is dropped, every fresh voice packet decrypts (SRTP across a sequence wrap) and opens (SFrame 0x0008); up to 3 before the key and {tk.get('afterRemoval')} after its removal are held back, the rest opened: {mic.groups() if mic else 'none'}"),
        (summary is not None and int(summary.group(4)) == 2 and summary.group(5) == '0' and frames >= 180 and abs(len(pcm) - (frames + 2) * 320) <= 320,
         f"Opus decoded: {frames} frames, the 2 lost packets concealed, {len(pcm)} samples ({len(pcm) / 16000:.2f} s) of 16 kHz PCM: {summary.group(0) if summary else 'no summary'}"),
        (tones[0] > 0.9 and tones[1] < 0.01 and tones[2] > 0.9 and tones[3] < 0.01 and tones[4] < 0.01 and -17 < level < -13,
         f"the PCM is the voice stream's tones, 440 Hz then 1000 Hz, none of the copy's 700 Hz, at {level:.1f} dBFS (a -12 dBFS sine is -15 RMS): {tones}"),
        ((tk.get('reportOnVoice') or {}).get('lost') == 2 and (tk.get('reportOnVoice') or {}).get('highest', 0) > 65535 and tk.get('reportOnCopy') is not None
         and r.get('relayReoffer', {}).get('micSsrc') and all((tk.get(k) or {}).get('type') == 201 and (tk.get(k) or {}).get('from') == r['relayReoffer']['micSsrc'] for k in ('reportOnVoice', 'reportOnCopy')),
         f"receiver reports from the SSRC our answer names in the microphone section carry both microphone streams (voice: 2 lost, sequence past the wrap): {tk.get('reportOnVoice')}, {tk.get('reportOnCopy')}"),
        (not tk.get('error'), f"the Talk part ran: {tk.get('error', 'no error')}"),
        (played.returncode == 0 and 'object type 39, 16000 Hz, 480 samples' in played.stdout and len(units) >= 120 and 'playing through the camera' in text,
         f"playback (flag file present, the app's ELD decoder named): {len(units)} AAC-ELD units for hk3.so, all decoded by FDK opened with the app's own configuration: {played.stdout.strip() or played.stderr.strip()}"),
        (len(ppcm) > 48000 and ptones[0] > 0.9 and ptones[1] > 0.9 and ptones[2] < 0.01 and -18 < plevel < -12,
         f"what the speaker would get is the voice: 440 Hz then 1000 Hz, none of the copy's 700 Hz, at {plevel:.1f} dBFS, {len(ppcm) / 16000:.2f} s: {ptones}"),
        (r.get('ridPackets') == 0 and r.get('videoPackets', 0) > 0, f"no rid extension unless /tmp/hk3-wr-rid (Apple's relay would not start the player with it): {r.get('ridPackets')} of {r.get('videoPackets')}"),
        (r.get('pendingAfterSwitch') == 1, "disabling WebRTC clears an unanswered offer"),
        (r['audio']['srOffsets'] and all(abs(x) < 48000 for x in r['audio']['srOffsets']), "audio sender reports stay within a second of the audio packets"),
        (r.get('rtcpTypes', {}).get('202', 0) >= 4 and r.get('rtcpTypes', {}).get('200', 0) >= 4, f"sender reports come with SDES (CNAME): {r.get('rtcpTypes')}"),
        (abs(v.get('medianTsDelta', 0) - 6000) <= 300 and v.get('tsDeltasNearMedian', 0) >= 0.8, f"RTP timestamps keep the 15 fps spacing: median {v.get('medianTsDelta')}, {100 * v.get('tsDeltasNearMedian', 0):.0f}% within 30 ms of it"),
    ]
    ok = 'error' not in r
    for good, what in checks:
        print('%s %s' % ('ok  ' if good else 'FAIL', what)); ok &= bool(good)
    if dec.stderr.strip(): print('ffmpeg said:', dec.stderr.strip()[:800])
    print('PASS' if ok else 'FAIL')
    return 0 if ok else 1

if __name__ == '__main__':
    sys.exit(main())
