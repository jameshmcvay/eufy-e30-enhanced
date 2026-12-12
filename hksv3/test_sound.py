"""The camera's sound for the hub route, on the Mac: a tone encoded as the camera app encodes its
sound (AAC-ELD, sound_tone.c) is fed into a stream-buffer file in real time, hk3tx --sound-probe
makes Opus of it (sound.c), and the Opus is decoded again (sound_check.c). Passes when every frame
decodes, the packets come 50 a second, and the result is the same two tones at the same level,
with either of Opus's coders.

    python3 -I hksv3/test_sound.py WORK_DIR
"""
import math, os, re, struct, subprocess, sys, time

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(HERE)

def tone(pcm, hz, rate=16000):
    """Goertzel power of one frequency, as a share of the signal's power"""
    if not pcm: return 0.0
    w = 2 * math.pi * hz / rate; c = 2 * math.cos(w); s1 = s2 = 0.0
    for x in pcm: s1, s2 = x + c * s1 - s2, s1
    p = s1 * s1 + s2 * s2 - c * s1 * s2
    return p / (len(pcm) * sum(x * x for x in pcm) / 2 or 1)

def main():
    work = sys.argv[1]; os.makedirs(work, exist_ok=True)
    out = lambda *c: subprocess.run(c, capture_output=True, text=True, check=True).stdout.strip()
    opus, fdk = out(os.path.join(HERE, 'opus.sh'), 'mac'), out(os.path.join(HERE, 'fdk.sh'), 'mac')
    fs = os.path.join(fdk, '..', 'src', 'fdk-aac-2.0.3')
    tx, tone_tool, check_tool = (os.path.join(work, n) for n in ('hk3tx', 'sound_tone', 'sound_check'))
    subprocess.run([os.path.join(HERE, 'build_host.sh'), tx], check=True)
    subprocess.run(['c++', '-x', 'c', '-O2', '-Wall', '-Wextra', '-isystem', os.path.join(fs, 'libAACenc/include'), '-isystem', os.path.join(fs, 'libSYS/include'),
                    os.path.join(HERE, 'sound_tone.c'), '-x', 'none', os.path.join(fdk, 'libfdk.a'), '-o', tone_tool], check=True)
    subprocess.run(['cc', '-O2', '-Wall', '-Wextra', '-Werror', '-I' + os.path.join(opus, '..', 'opus-1.5.2', 'include'), os.path.join(HERE, 'sound_check.c'),
                    os.path.join(opus, 'libopus.a'), '-lm', '-o', check_tool], check=True)
    units, ring = os.path.join(work, 'tone.units'), os.path.join(work, 'sound-ring.bin')
    subprocess.run([tone_tool, units, '4', '440', '1000'], check=True)
    checks = []
    lean = os.environ.get('HK3_AAC') == 'helper'                # built as hk3tx-lean is: hk3fdk for the AAC, no speech coder in Opus
    for coder, level in (('general', '3'),) if lean else (('general', '3'), ('speech', '3')):
        packets, pcmf = os.path.join(work, f'sound-{coder}.opus'), os.path.join(work, f'sound-{coder}.pcm')
        feeder = subprocess.Popen([sys.executable, '-I', os.path.join(REPO, 'tools/ring_feeder.py'), units, ring, '--units', str(16000 / 480), '--size', str(1 << 16)])
        try:
            time.sleep(0.5)
            probe = subprocess.run([tx, '--audio-file', ring, '--sound-probe', '6', '--sound-out', packets, '--sound-coder', coder, level], capture_output=True, text=True)
        finally:
            feeder.terminate(); feeder.wait()
        said = probe.stdout.strip()
        m = re.search(r'(\d+) AAC-ELD frames in ([\d.]+) s \(biggest (\d+) bytes\), (\d+) not decodable, (\d+) Opus packets, ([\d.]+) kbit/s, level (-?\d+) dBFS', said)
        check = subprocess.run([check_tool, packets, pcmf], capture_output=True, text=True)
        c = re.search(r'(\d+) packets, (\d+) not decodable, (\d+) of silence, (\d+) CELT, (\d+) SILK, (\d+) samples', check.stdout)
        raw = open(pcmf, 'rb').read() if os.path.exists(pcmf) else b''
        pcm = struct.unpack(f'<{len(raw) // 2}h', raw[:len(raw) // 2 * 2])
        # quarter-second windows, the first skipped while the codecs settle: each one tone or the other, but for the two where they change
        windows = [pcm[i:i + 4000] for i in range(4000, len(pcm) - 3999, 4000)]
        shares = [(tone(w, 440), tone(w, 1000)) for w in windows]
        low, high = sum(a > 0.9 for a, b in shares), sum(b > 0.9 for a, b in shares)
        rms = math.sqrt(sum(x * x for x in pcm[4000:]) / max(1, len(pcm) - 4000))
        dbfs = 20 * math.log10(rms / 32768) if rms else -120
        frames, n_out = (int(m.group(1)), int(m.group(5))) if m else (0, 0)
        checks += [
            (probe.returncode == 0 and m is not None and frames >= 190 and m.group(4) == '0', f'{coder}: every AAC-ELD frame from the buffer decodes ({said})'),
            (m is not None and abs(n_out - frames * 480 / 320) <= 2 and abs(float(m.group(6)) - 24) < 6, f'{coder}: three Opus packets for every two frames, about 24 kbit/s: {n_out} for {frames}, {m.group(6) if m else "?"} kbit/s'),
            (check.returncode == 0 and c is not None and c.group(2) == '0' and int(c.group(6)) == n_out * 320, f'{coder}: every packet decodes to 20 ms ({check.stdout.strip()})'),
            (c is not None and (int(c.group(4)) == n_out if coder == 'general' else int(c.group(5)) == n_out), f"{coder}: Opus's {'general (CELT)' if coder == 'general' else 'speech (SILK)'} coder was used"),
            (low >= 6 and high >= 6 and low + high >= len(windows) - 3, f'{coder}: the tones come out, 440 Hz and 1000 Hz in turn: {low} and {high} of {len(windows)} quarter seconds'),
            (abs(dbfs - -15.05) < 1.5, f'{coder}: at the level that went in, {dbfs:.1f} dBFS (a -12 dBFS sine is -15 RMS)'),
        ]
    if lean:
        voice = os.path.join(work, 'voice.units')
        subprocess.run([tone_tool, voice, '4', '440', '1000', 'talk'], check=True)
        loss = os.path.join(work, 'test_helper_loss')
        subprocess.run(['cc', '-O2', '-I' + HERE, os.path.join(HERE, 'test_helper_loss.c'),
                        *(os.path.join(work, 'host-obj', name + '.o') for name in ('talk', 'sound', 'opus_nosilk')),
                        os.path.join(opus, 'libopus.a'), '-lm', '-o', loss], check=True)
        subprocess.run([loss, os.path.join(work, 'hk3fdk'), units, voice], check=True)
        refused = subprocess.run([tx, '--audio-file', ring, '--sound-probe', '1', '--sound-coder', 'speech', '3'], capture_output=True, text=True)
        checks.append((refused.returncode != 0 and 'did not open' in refused.stdout, f"the lean build has no speech coder and says so: {refused.stdout.strip()[:80]}"))
    ok = True
    for good, what in checks:
        print(('ok   ' if good else 'FAIL ') + what); ok = ok and good
    print('PASS' if ok else 'FAIL')
    return 0 if ok else 1

if __name__ == '__main__':
    sys.exit(main())
