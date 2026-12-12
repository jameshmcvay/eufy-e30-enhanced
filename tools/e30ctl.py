#!/usr/bin/env python3
"""Local control for the Eufy Indoor Cam E30, shaped like the 2K project's eufyctl.

    e30ctl <command> <camera> [action] [--apply] [--json]

Changes are previewed until --apply saves them on the SD card, and take effect at
the next `e30ctl reboot CAMERA --apply` (an RTSP password rotation is immediate).
Only `update` writes to flash, through tools/flash_appfs.sh.
"""
import argparse, contextlib, fcntl, hashlib, json, os, re, secrets, shlex, subprocess, sys, tempfile, time
from datetime import datetime
from pathlib import Path

STATE = Path.home() / '.local/state/eufy-e30'
DEFAULT_CAMERA = {'host': os.environ.get('E30_HOST', ''), 'port': 2222, 'key': str(STATE / 'ssh/id_ed25519'),
                  'known_hosts': str(STATE / 'ssh/known_hosts')}


def backup_dir():
    """The flash backup taken before anything was changed: $E30_BACKUP, else STATE/backup, else the oldest STATE/flash-backup-*."""
    if os.environ.get('E30_BACKUP'): return Path(os.environ['E30_BACKUP'])
    found = sorted(STATE.glob('flash-backup-*'))
    return STATE / 'backup' if (STATE / 'backup').exists() or not found else found[0]
CARD = 'C=${E30CTL_CARD:-/media/mmcblk0p1/e30}; S=${E30CTL_SYS:-/system/e30}; D=${E30CTL_DATA:-/data/e30}; R=${E30CTL_RUN:-/tmp/e30}; '
SWITCHES = ['flight', 'jflush', 'kpatch', 'patch', 'rtsp', 'uhd', 'audio', 'rec', 'events']
SEQUENCE = ['uhd', 'audio', 'rec', 'events']     # re-armed after ten healthy minutes; the others after 90 s
APPS = {'76e4da8eab9d91a55aae1221a90f668e': '1.2.2.2'}       # MD5 of /system/bin/baize_eufy
FUNC_ISP_FPS, FUNC_FPS, FUNC_GOP = 0x455524, 0x454BAC, 0x453510
PROFILES = {'steady20': 20, 'off': 15}           # off is the rate the stock app uses for 4K
# What image/appfs/start.sh assumes for a key that is not in the settings file.
DEFAULTS = {'patch': 'on', 'uhd': 'on', 'audio': 'on', 'rtsp': 'on', 'rec': 'on', 'events': 'on', 'flight': 'off', 'jflush': 'off',
            'fps': '20', 'clips': 'both', 'retention': 'oldest', 'updater': 'allowed', 'cloud': 'allowed', 'homekit': 'stock', 'talk': 'on', 'onvif': 'off'}
REPO = Path(__file__).resolve().parent.parent
PASSWORD = re.compile(r'[A-Za-z0-9._~-]{8,64}')


class Stop(Exception):
    pass


class Withdrawn(Exception):
    pass


# Cameras and transport

def cameras(config_dir):
    f = config_dir / 'cameras.json'
    return json.loads(f.read_text()) if f.exists() else {}


def camera(config_dir, name):
    known = cameras(config_dir)
    if name in known: return known[name]
    if name == 'e30' and (DEFAULT_CAMERA['host'] or os.environ.get('E30CTL_LOCAL')): return DEFAULT_CAMERA
    raise Stop(f'No camera called {name}. Enrol it with: ./e30ctl enroll {name} --host ADDRESS')


def remote_argv(cam, script):
    """The command that runs a shell script on the camera (or, with E30CTL_LOCAL set, on this Mac for the tests)."""
    if cam.get('serial'):
        script = f'[ "$({SERIAL})" = "{cam["serial"]}" ] || exit 1; ' + script
    if os.environ.get('E30CTL_LOCAL'): return ['sh', '-c', CARD + script]
    return ['ssh', '-F', '/dev/null', '-p', str(cam['port']), '-i', cam['key'], '-o', 'IdentitiesOnly=yes',
            '-o', 'IdentityAgent=none', '-o', 'BatchMode=yes', '-o', 'StrictHostKeyChecking=yes',
            '-o', 'UserKnownHostsFile=' + cam['known_hosts'], '-o', 'GlobalKnownHostsFile=/dev/null',
            '-o', 'ConnectTimeout=10', 'root@' + cam['host'],
            'export PATH=/system/bin:/bin:/sbin:/usr/bin:/usr/sbin; ' + CARD + script]


def remote(cam, script, data=None, check=True):
    r = subprocess.run(remote_argv(cam, script), input=b'' if data is None else data, capture_output=True)      # never our stdin: --password-stdin reads it
    if check and r.returncode:
        raise Stop('The camera did not answer or the command failed: ' + r.stderr.decode(errors='replace').strip()[-200:])
    return r.stdout.decode(errors='replace')


def keyvalues(text):
    out = {}
    for line in text.splitlines():
        if '=' in line:
            k, v = line.split('=', 1); out[k.strip()] = v.strip()
    return out


SERIAL = r"""dd if=${E30CTL_NV:-/dev/mtd7} bs=65536 count=1 2>/dev/null | tr -c 'A-Z0-9' '\n' | grep '^T8417' | sed -n 1p"""
IDENTITY = 'echo "sn=$(' + SERIAL + ')"; echo "app=$(md5sum ${E30CTL_APP:-/system/bin/baize_eufy} | sed "s/ .*//")"'


def identify(config_dir, name, cam):
    """Refuses a camera that is not an E30 on a known app, or not the one first seen under this name."""
    kv = keyvalues(remote(cam, IDENTITY))
    if not re.fullmatch(r'T8417[A-Z0-9]{8,20}', kv.get('sn', '')): raise Stop('Unsupported camera identity. Nothing changed.')
    known = set(APPS) | (set(os.environ.get('E30CTL_TEST_APPS', '').split()) if os.environ.get('E30CTL_LOCAL') else set())
    if kv.get('app') not in known: raise Stop('The app on this camera is not a known E30 build. Nothing changed.')
    digest = hashlib.sha256(kv['sn'].encode()).hexdigest()
    f = config_dir / 'identity.json'; seen = json.loads(f.read_text()) if f.exists() else {}
    if seen.get(name, digest) != digest: raise Stop(f'This is not the camera first seen as {name}. Nothing changed.')
    if name not in seen:
        config_dir.mkdir(parents=True, exist_ok=True); seen[name] = digest
        f.write_text(json.dumps(seen, indent=2) + '\n'); f.chmod(0o600)
    return kv['sn']


@contextlib.contextmanager
def locked(config_dir):
    config_dir.mkdir(parents=True, exist_ok=True)
    with open(config_dir / 'lock', 'w') as f:
        try: fcntl.flock(f, fcntl.LOCK_EX | fcntl.LOCK_NB)
        except OSError: raise Stop('Another e30ctl command is changing a camera. Try again when it has finished.') from None
        yield


# Card state

READ_STATE = r'''
for n in %s; do echo "switch_$n=$([ -f $C/$n-keep ] && echo keep)$([ -f $C/$n-once ] && echo +once)"; done
echo "settings=$(tr '\n' ' ' < $C/settings 2>/dev/null)"
echo "fps_saved=$(hexdump -v -e '8/4 "%%u " "\n"' $C/uhd/steps/2.bin 2>/dev/null | sed 's/^[0-9]* [0-9]* \([0-9]*\).*/\1/')"
echo "rtsp_user=$(sed -n '1s/:.*//p' $C/rtsp-credentials 2>/dev/null)"
echo "uptime=$(sed 's/ .*//' ${E30CTL_UPTIME:-/proc/uptime} 2>/dev/null)"
echo "appfs=$([ -d $S ] && echo e30 || echo stock)"
if [ -f $S/manifest.md5 ]; then
    st=$C; [ -d $D ] && st=$D
    echo "layout=v2"; echo "state=$st"; echo "in_data=$([ -d $D ] && echo yes)"
    echo "settings=$(tr '\n' ' ' < $st/settings 2>/dev/null)"
    echo "rtsp_user=$(sed -n '1s/:.*//p' $st/rtsp-credentials 2>/dev/null)"
    echo "health=$(cat $R/status 2>/dev/null)"
    echo "first_check=$(grep -c 'first check passed' ${E30CTL_STARTLOG:-/tmp/e30-start.log} 2>/dev/null)"
    echo "boot_failed=$(cat $st/boot-failed 2>/dev/null)"
fi
''' % ' '.join(SWITCHES)
# Where the settings and credentials live: $st, and $D made ready for a first write.
STATE_DIR = 'st=$C; [ -f $S/manifest.md5 ] && [ -d $D ] && st=$D; '
SEED = """if [ ! -d "$D" ]; then (
    umask 077; seed=$D.init.$$; mkdir "$seed" || exit 1
    trap 'if [ -d "$seed" ]; then rm -f "$seed/settings" "$seed/rtsp-credentials"; rmdir "$seed"; fi' 0
    for f in settings rtsp-credentials; do
        if [ -f "$C/$f" ]; then cp "$C/$f" "$seed/$f" && chmod 600 "$seed/$f" || exit 1; fi
    done
    [ ! -e "$D" ] && mv "$seed" "$D"
) || exit 1; fi; """


def switch_on(kv, name): return kv.get('switch_' + name, '').startswith('keep')


def v2(kv): return kv.get('layout') == 'v2'


def saved(kv):
    """Every saved setting, whichever way this camera keeps them."""
    s = dict(x.split('=', 1) for x in kv.get('settings', '').split() if '=' in x)
    if v2(kv): return {**DEFAULTS, **{k: v for k, v in s.items() if k in DEFAULTS}}
    if not any(kv.get('switch_' + n) for n in SWITCHES): return dict(DEFAULTS)      # a fresh install, whatever an earlier one left in the card's settings
    out = {n: 'on' if switch_on(kv, n) else 'off' for n in ('patch', 'uhd', 'audio', 'rtsp', 'rec', 'events', 'flight', 'jflush')}
    return {**DEFAULTS, **out, 'fps': kv.get('fps_saved') or '15', 'clips': s.get('clips', 'both'), 'retention': s.get('retention', 'oldest'),
            'updater': 'allowed', 'cloud': 'allowed', 'homekit': 'stock', 'talk': 'on', 'onvif': 'off'}


def settings_text(values): return ''.join(f'{k}={values[k]}\n' for k in DEFAULTS)


REPLACE_SETTINGS = 'umask 077; cat > "$D/settings.new" && mv "$D/settings.new" "$D/settings" && sync'


def save(cam, kv, changes, legacy):
    """Saves settings: /data/e30/settings on an image with its own programs, else the card's switch files (the legacy script)."""
    if v2(kv):
        remote(cam, SEED + REPLACE_SETTINGS, data=settings_text({**saved(kv), **changes}).encode())
    else: remote(cam, legacy + 'sync')


def disarmed(kv):
    """Extras that are enabled but will not start at the next boot: the boot that last ran them did not stay healthy."""
    up = float(kv.get('uptime') or 0)
    used = [n for n in SWITCHES if not (n == 'kpatch' and kv.get('appfs') == 'e30')]      # app_init.sh applies the kernel fix there
    return [n for n in used if kv.get('switch_' + n) == 'keep' and up > (730 if n in SEQUENCE else 130)]


def arm(names): return ''.join(f': > $C/{n}-keep && : > $C/{n}-once && ' for n in names)


def disarm(names): return ''.join(f'rm -f $C/{n}-keep $C/{n}-once && ' for n in names)


def step_files(fps):
    """uhd steps 1 to 5: sensor rate, each channel's rate, each channel's keyframe interval (2 s)."""
    calls = [(FUNC_ISP_FPS, fps), (FUNC_FPS, 0, fps), (FUNC_FPS, 1, fps), (FUNC_GOP, 0, 2 * fps), (FUNC_GOP, 1, 2 * fps)]
    out = b''
    for c in calls: out += b''.join(v.to_bytes(4, 'little') for v in c + (0,) * (8 - len(c)))
    return out


# Commands

def clock_offset(cam):
    """Camera clock against this Mac, from one reading taken between two of the Mac's."""
    t0 = time.time(); c = int(remote(cam, 'date -u +%s').strip()); t1 = time.time()
    return 0 if int(t0) <= c <= t1 else round(c + 0.5 - (t0 + t1) / 2)


def status(cam, name):
    off = clock_offset(cam)
    kv = keyvalues(remote(cam, READ_STATE + r'''
echo "boot_id=$(cat /proc/sys/kernel/random/boot_id)"
echo "kpatch=$( (/system/e30/kpatch/e30_kpatch check || /tmp/e30_kpatch check) 2>/dev/null | sed -n '$p')"
echo "started=$(grep 'started:' /tmp/e30-start.log /tmp/e30-hook.log 2>/dev/null | sed -n '$p' | sed 's/^[^:]*://')"
echo "sequence=$(grep -E ' done$|failed|stopping|waiting for the HomeKit' /tmp/e30-sequence.log 2>/dev/null | sed 's/^[0-9.]* //' | tr '\n' ',')"
for n in baize_eufy homekit record_eufy guard e30_rtspd e30_motion e30_flight e30_jflush dropbearmulti; do echo "pid_$n=$(pidof $n)"; done
for p in $(pidof e30_rec); do echo "rec_$(readlink /proc/$p/exe | sed 's|/run/e30-\([a-z]*\)/.*|\1|')=$p"; done
for p in $(pidof ai_eufy); do echo "ai_eufy=$(readlink /proc/$p/exe)"; done
impdbg --enc_info 2>/dev/null | sed -n 's/.*CHANNEL \([01]\) *\([0-9]*\)x *\([0-9]*\) *START \(H26[45]\).*Fps:\([0-9.]*\),Bitrate:\([0-9.]*\).*/enc\1=\2x\3 \4 \5 \6/p'
echo "card=$(df -k /media/mmcblk0p1 2>/dev/null | sed -n '2p')"
echo "homekit_sessions=$(netstat -tnp 2>/dev/null | grep homekit | grep -c ESTABLISHED)"
echo "mem_kb=$(sed -n 's/^MemAvailable: *\([0-9]*\).*/\1/p' /proc/meminfo)"
echo "load=$(sed 's/ .*//' /proc/loadavg)"
[ -d $S/updater ] && echo "updater_now=$(sh $S/patch/patch.sh --verify $S/updater > /dev/null 2>&1 && echo blocked || echo allowed)"
echo "cloud_now=$(grep -q ' /etc/hosts ' /proc/mounts 2>/dev/null && echo blocked || echo allowed)"
'''))
    kv['clock_offset_s'] = off
    kv['camera'] = name
    return kv


def render_status(kv):
    s = saved(kv)
    enc = lambda n: kv.get('enc%d' % n, '').split()
    e0, e1 = enc(0), enc(1)
    codec = {'H265': 'HEVC (H.265)', 'H264': 'H.264'}
    video = lambda e: f"{e[0]} {codec.get(e[1], e[1])} at {float(e[2]):.1f} fps" if len(e) >= 3 else 'not running'
    card = kv.get('card', '').split()
    free = f"{int(card[3]) / 2**20:.1f} GiB free of {int(card[1]) / 2**20:.1f} GiB" if len(card) >= 4 else 'not mounted'
    up = int(float(kv.get('uptime') or 0))
    started = re.match(r'([\d.]+) started:\s*(.*)', kv.get('started', ''))
    running = [n for n in ('continuous', 'events') if kv.get('rec_' + ('rec' if n == 'continuous' else 'events'))]
    saved_fmt = 'plain MP4' if s['rec'] == 'on' else 'native Eufy'
    health = kv.get('health') or 'not reported yet'
    if health == 'starting' and kv.get('first_check', '0') not in ('', '0'): health = 'first check passed, confirmed at ten minutes if it still holds'
    blocks = []
    for n, label in (('updater', 'updater'), ('cloud', 'cloud names')):
        now, keep = kv.get(n + '_now') == 'blocked', s[n] == 'blocked'
        if now or keep: blocks.append(label + (' blocked' if now and keep else ' blocked now but not saved, so a restart lets it run' if now
                                               else ' blocked from the next reboot'))
    clips = {'both': 'continuous and events', 'continuous': 'continuous', 'events': 'events only'}
    ret = {'oldest': 'delete oldest MP4', 'off': 'stop when full'}
    off = kv.get('clock_offset_s')
    ai = kv.get('ai_eufy', '')
    lines = [f"{kv['camera']} — Eufy Indoor Cam E30 (T8417), " + ('e30 appfs' if kv.get('appfs') == 'e30' else 'stock appfs with the card hook'),
             f'Up: {up // 3600}:{up // 60 % 60:02d}:{up % 60:02d}; streaming startup: ' +
             (f'at {started.group(1)} s ({started.group(2)})' if started else 'not started'),
             'Kernel fix: ' + (kv.get('kpatch') or 'unknown'),
             ('Boot health: ' + health + ('. Clear with: ./e30ctl profile ' + kv['camera'] + ' retry --apply' if health.startswith(('refused', 'unhealthy')) else '') +
              '; settings in ' + ('/data/e30' if kv.get('in_data') == 'yes' else 'e30/ on the card until e30ctl saves one')) if v2(kv) else
             'Startup extras: ' + ('disarmed after an unhealthy boot: ' + ' '.join(disarmed(kv)) + '. Re-arm with: ./e30ctl profile ' +
                                   kv['camera'] + ' retry --apply' if disarmed(kv) else 'armed, or running and due to re-arm'),
             'RTSP: ' + ('running' if kv.get('pid_e30_rtspd') else 'not running') + '; saved: ' + ('enabled' if s['rtsp'] == 'on' else 'disabled') +
             ('; authentication on' if kv.get('rtsp_user') else '; no credentials'),
             'Video: ' + video(e0) + '; HomeKit channel ' + video(e1),
             'Boot frame rate: ' + s['fps'] + ' fps' + (' (steady20)' if s['fps'] == '20' else '') +
             ('' if s['uhd'] == 'on' else '; 4K step off, stock 1080p at boot'),
             'SD recording: ' + ('plain MP4, ' + ' and '.join(running) if running else 'native Eufy (our recorders not running)') + '; card ' + free,
             'Saved SD recording: ' + saved_fmt + (', ' + clips[s['clips']] + ', ' + ret[s['retention']] if saved_fmt == 'plain MP4' else ''),
             'Audio: ' + ('AAC-LC for RTSP and MP4, AAC-ELD for HomeKit' if 'audio done' in kv.get('sequence', '')
                         else 'stock until the HomeKit live view closes' if 'waiting for the HomeKit' in kv.get('sequence', '') else 'stock'),
             'HomeKit: ' + ('controller connected' if kv.get('homekit_sessions', '0') != '0' else 'no controller connected'),
             'Eufy AI program: ' + ('stand-in (stopped)' if ai.startswith('/system/e30/') else 'running' if ai else 'not running'),
             'Eufy updater and cloud: ' + ('; '.join(blocks) if blocks else 'not blocked on the camera; block the camera at the router'),
             'Clock: ' + ('same second as this Mac' if off == 0 else f'{off:+d} s against this Mac; set it before media tests'),
             f"Memory: {int(kv.get('mem_kb') or 0) / 1024:.0f} MiB available; load {kv.get('load', '?')}",
             '', 'Show the stream URL: ./e30ctl rtsp ' + kv['camera'] + ' --reveal --url-only',
             'This checks configuration and processes, not Home playback or measured stream quality (./e30ctl check).']
    return '\n'.join(lines)


def rtsp(cam, a):
    kv = keyvalues(remote(cam, READ_STATE + STATE_DIR + 'echo "pid=$(pidof e30_rtspd)"; echo "cred=$(cat $st/rtsp-credentials 2>/dev/null)"'))
    user, _, pw = kv.get('cred', '').partition(':')
    if a.action == 'rotate':
        user = a.username or user or 'e30'
        new = sys.stdin.readline().strip() if a.password_stdin else secrets.token_urlsafe(18)[:24]
        if not PASSWORD.fullmatch(new): raise Stop('Use 8 to 64 characters from A-Z a-z 0-9 . _ ~ - for the password.')
        if not re.fullmatch(r'[A-Za-z0-9._~-]{1,32}', user): raise Stop('Use 1 to 32 characters from A-Z a-z 0-9 . _ ~ - for the username.')
        if not a.apply: return 'Set a new RTSP password' + (' and username ' + user if a.username else '') + ' now. Add --apply to save.'
        stored = remote(cam, (SEED + 'st=$D; ' if v2(kv) else 'st=$C; ') +
                    'umask 077; cat > $st/rtsp-credentials.new && mv $st/rtsp-credentials.new $st/rtsp-credentials && sync && '
                    'if [ -d /run/e30-rtsp ]; then cp $st/rtsp-credentials /run/e30-rtsp/ || exit 1; '
                    'p=$(pidof e30_rtspd); [ -z "$p" ] || kill $p; fi && cat $st/rtsp-credentials',
               data=f'{user}:{new}\n'.encode())
        if stored != f'{user}:{new}\n': raise Stop('RTSP credential read-back failed.')
        if not os.environ.get('E30CTL_LOCAL'):
            with tempfile.NamedTemporaryFile(dir=STATE, mode='w', delete=False) as f: f.write(stored)
            os.replace(f.name, STATE / 'rtsp-credentials')
        return 'RTSP credentials changed; the server restarts with them within 5 s.' + (f' Password: {new}' if a.reveal else ' Show them with: ./e30ctl rtsp ' + a.camera + ' --reveal')
    if a.action in ('enable', 'disable'):
        if (saved(kv)['rtsp'] == 'on') == (a.action == 'enable'): return f'RTSP is already {a.action}d for future boots. Nothing to change.'
        if not a.apply: return ('Start RTSP' if a.action == 'enable' else 'Stop starting RTSP') + ' from the next reboot. Add --apply to save.'
        save(cam, kv, {'rtsp': 'on' if a.action == 'enable' else 'off'}, arm(['rtsp']) if a.action == 'enable' else disarm(['rtsp']))
        return 'RTSP ' + a.action + 'd for future boots. Apply with: ./e30ctl reboot ' + a.camera + ' --apply'
    url = f"rtsp://{user}:{pw if a.reveal else '********'}@{cam['host']}:8554/live"
    if a.url_only: return url
    r = {'camera': a.camera, 'running': bool(kv.get('pid')), 'enabled': saved(kv)['rtsp'] == 'on', 'authentication': bool(user), 'username': user, 'url': url}
    if a.json: return r
    return '\n'.join([f"{a.camera} — RTSP " + ('running' if r['running'] else 'not running'), 'Startup: ' + ('enabled' if r['enabled'] else 'disabled'),
                      'Authentication: ' + ('on, user ' + user if user else 'off'), 'URL: ' + url,
                      'Video 3840x2160 HEVC, audio AAC-LC 16 kHz, TCP or UDP.'] + ([] if a.reveal else ['Show the password: ./e30ctl rtsp ' + a.camera + ' --reveal']))


def recording(cam, a):
    kv = keyvalues(remote(cam, READ_STATE))
    s = saved(kv)
    if a.action == 'status':
        r = {'camera': a.camera, 'format': 'plain' if s['rec'] == 'on' else 'native', 'clips': s['clips'], 'retention': s['retention']}
        return r if a.json else (f"{a.camera} — saved SD recording: " + ('plain MP4, clips ' + s['clips'] + ', retention ' + s['retention'] if r['format'] == 'plain' else 'native Eufy'))
    if a.action == 'native':
        if not a.apply: return 'Select native Eufy recording for the next reboot (our MP4 recorders off, the stock recorder writes its own files). Add --apply to save this setting.'
        save(cam, kv, {'rec': 'off', 'events': 'off'}, disarm(['rec', 'events']))
        return 'Saved native Eufy recording. Apply with: ./e30ctl reboot ' + a.camera + ' --apply'
    clips, keep = a.clips or s['clips'], a.retention or s['retention']
    plan = arm(['rec'] + (['events'] if clips in ('events', 'both') else [])) + ('' if clips in ('events', 'both') else disarm(['events']))
    lines = {'both': 'Clips: all the time in Camera00/continue, and around motion in Camera00/event.',
             'continuous': 'Clips: all the time, in Camera00/continue on the card.',
             'events': 'Clips: only around motion, in Camera00/event on the card.'}
    note = [lines[clips], 'Retention: ' + ('delete the oldest MP4 clips to keep 1.5 GiB free.' if keep == 'oldest' else 'stop recording when space is low.')]
    if not a.apply: return '\n'.join(['Select unencrypted MP4 for the next reboot. Add --apply to save this setting.'] + note)
    save(cam, kv, {'rec': 'on', 'events': 'on' if clips in ('events', 'both') else 'off', 'clips': clips, 'retention': keep},
         plan + f'umask 022; printf "clips={clips}\\nretention={keep}\\n" > $C/settings.new && mv $C/settings.new $C/settings && ')
    return '\n'.join(['Saved unencrypted MP4. Apply with: ./e30ctl reboot ' + a.camera + ' --apply'] + note)


def profile(cam, a):
    kv = keyvalues(remote(cam, READ_STATE + 'impdbg --enc_info 2>/dev/null | sed -n "s/.*CHANNEL 0.*Fps:\\([0-9.]*\\).*/running=\\1/p"'))
    if a.action == 'status':
        r = {'camera': a.camera, 'saved_fps': int(saved(kv)['fps']), 'running_fps': float(kv.get('running') or 0), '4k_step': saved(kv)['uhd'] == 'on'}
        if v2(kv): r['health'] = kv.get('health', '')
        name = {20: 'steady20', 15: 'off (15 fps, the stock 4K rate)'}.get(r['saved_fps'], str(r['saved_fps']) + ' fps')
        return r if a.json else f"{a.camera} — streaming profile: {name}; running now at {r['running_fps']:.1f} fps" + ('' if r['4k_step'] else '\nThe 4K step is off, so the saved rate is not used.')
    if a.action == 'retry' and v2(kv):
        if not kv.get('boot_failed') and not kv.get('health', '').startswith(('unhealthy', 'refused')): return 'No boot is waiting for a retry. Nothing to do.'
        if not a.apply: return 'Clear the refusal so the next boot starts everything again. Add --apply to save.'
        remote(cam, STATE_DIR + 'rm -f $st/boot-failed $st/boot-retries $st/boot-pending $st/last-verdict; sync')
        return 'Cleared. Apply with: ./e30ctl reboot ' + a.camera + ' --apply'
    if a.action == 'retry':
        off = disarmed(kv)
        if not off: return 'No startup extra is disarmed. Nothing to retry.'
        if not a.apply: return 'Re-arm ' + ' '.join(off) + ' for the next boot. Add --apply to save.'
        remote(cam, ''.join(f': > $C/{n}-once && ' for n in off) + 'sync')
        return 'Re-armed ' + ' '.join(off) + '. Apply with: ./e30ctl reboot ' + a.camera + ' --apply'
    fps = PROFILES[a.action]
    if not a.apply: return {'steady20': 'Save the steady 20 fps profile', 'off': 'Go back to 15 fps, the stock 4K rate'}[a.action] + '. Add --apply to save.'
    if v2(kv): save(cam, kv, {'fps': str(fps)}, '')
    else: remote(cam, 'cat > /tmp/e30ctl-steps && for i in 1 2 3 4 5; do dd if=/tmp/e30ctl-steps of=$C/uhd/steps/$i.bin.new bs=32 skip=$((i - 1)) count=1 2>/dev/null && '
                     'mv $C/uhd/steps/$i.bin.new $C/uhd/steps/$i.bin || exit 1; done; rm -f /tmp/e30ctl-steps; sync', data=step_files(fps))
    return 'Streaming profile saved. Apply with: ./e30ctl reboot ' + a.camera + ' --apply'


def codec(cam, a):
    kv = keyvalues(remote(cam, 'impdbg --enc_info 2>/dev/null | sed -n "s/.*CHANNEL 0 .*START \\(H26[45]\\).*/c=\\1/p"'))
    r = {'camera': a.camera, 'running': {'H265': 'h265', 'H264': 'h264'}.get(kv.get('c'), 'unknown'), 'selectable': False}
    if a.json: return r
    if a.action != 'status': return 'Not selectable on the E30: 4K on channel 0 needs HEVC (H.265). HomeKit stays H.264.'
    return f"{a.camera} — RTSP / plain MP4 codec: " + {'h265': 'HEVC (H.265)', 'h264': 'H.264'}.get(r['running'], 'unknown') + '\nHomeKit: H.264'


def reboot(cam, a):
    if not a.apply: return f'Reboot {a.camera} normally and check that it comes back with a new boot. Add --apply to reboot.'
    before = remote(cam, 'cat /proc/sys/kernel/random/boot_id').strip()
    remote(cam, STATE_DIR + 'case "$(cat $R/status 2>/dev/null)" in unhealthy*|refused*) ;; *) [ -f $S/manifest.md5 ] && rm -f $st/boot-pending ;; esac; '
                'sync; (sleep 1; reboot) > /dev/null 2>&1 &')         # an owner's restart is not an unconfirmed boot
    t0 = time.time(); kv = {}
    while time.time() - t0 < 240:
        time.sleep(10)
        try: kv = keyvalues(remote(cam, 'echo "boot=$(cat /proc/sys/kernel/random/boot_id)"; echo "up=$(sed "s/ .*//" /proc/uptime)"; '
                                        'echo "started=$(grep started: /tmp/e30-start.log /tmp/e30-hook.log 2>/dev/null | sed -n \'$p\' | sed \'s/^[^:]*://\')"'))
        except Stop: continue
        if kv.get('boot') and kv['boot'] != before and kv.get('started'): break
    if not kv.get('boot') or kv['boot'] == before: raise Stop('The camera did not come back with a new boot within 4 minutes. Check it before doing anything else.')
    for _ in range(18):                 # the camera sets its clock from the network some seconds into the boot
        off = clock_offset(cam)
        if abs(off) <= 2: break
        time.sleep(5)
    return '\n'.join([f"{a.camera} rebooted: new boot {kv['boot'][:8]}, up {float(kv['up']):.0f} s.",
                      'Streaming startup: ' + (kv.get('started') or 'not yet started'),
                      'Clock: ' + ('same second as this Mac' if off == 0 else f'{off:+d} s against this Mac' +
                                   ('' if abs(off) <= 2 else ', still not set 90 s after the boot; set it before media tests')),
                      'The 4K, audio and recording steps finish about 95 s after power-on: ./e30ctl status ' + a.camera])


POLICY = {'updater': ("Eufy's firmware updater", "Block Eufy's firmware updater from the next reboot",
                      "Let Eufy's firmware updater run from the next reboot; it can replace this firmware"),
          'cloud': ('Eufy cloud host names', 'Answer Eufy cloud host names on the camera so its requests fail at once, from the next reboot',
                    'Let Eufy cloud host names resolve normally from the next reboot')}


def policy(cam, a):
    """`updater` and `cloud`: status, disable (block) or enable, saved in /data/e30/settings and applied at boot."""
    kv = keyvalues(remote(cam, READ_STATE + 'echo "updater_now=$(sh $S/patch/patch.sh --verify $S/updater > /dev/null 2>&1 && echo blocked || echo allowed)"; '
                               'echo "cloud_now=$(grep -q " /etc/hosts " /proc/mounts 2>/dev/null && echo blocked || echo allowed)"'))
    if not v2(kv): raise Stop('This needs the image that carries its own programs: ./e30ctl update ' + a.camera)
    what, block, allow = POLICY[a.command]; now = saved(kv)[a.command]
    if a.action == 'status':
        r = {'camera': a.camera, 'running': kv.get(a.command + '_now', 'unknown'), 'saved': now}
        return r if a.json else f"{a.camera} — {what}: {r['running']} now; saved for the next boot: {now}"
    want = 'blocked' if a.action == 'disable' else 'allowed'
    if now == want: return f'{what}: already saved as {want}. Nothing to change.'
    if not a.apply: return (block if want == 'blocked' else allow) + '. Add --apply to save.'
    save(cam, kv, {a.command: want}, '')
    return ('Updater' if a.command == 'updater' else 'Cloud name') + ' policy saved. Apply with: ./e30ctl reboot ' + a.camera + ' --apply'


HOMEKIT = {'stock': "Start HomeKit as Eufy ships it (1080p, Eufy-app pairing) from the next reboot",
           '4k': ("Start HomeKit in 4K from the next reboot: Apple's newer camera services, 4K H.265 live view and Secure Video "
                  "recordings, and pairing without the Eufy app. The first time, the camera has to be removed from Home and added again")}


def homekit(cam, a):
    """`homekit`: status, or save stock (the vendor's 1080p HomeKit) or 4k (hk3.so and hk3tx) for the next boot."""
    kv = keyvalues(remote(cam, READ_STATE + 'h=$(pidof homekit 2>/dev/null); '
                               'echo "homekit_now=$([ -n "$h" ] && grep -q hk3.so ${E30CTL_PROC:-/proc}/$h/maps 2>/dev/null && echo 4k || echo stock)"; '
                               'echo "hk3tx_now=$(pidof hk3tx > /dev/null 2>&1 && echo running || echo stopped)"'))
    if not v2(kv): raise Stop('This needs the image that carries its own programs: ./e30ctl update ' + a.camera)
    now = saved(kv)['homekit']
    if a.action == 'status':
        r = {'camera': a.camera, 'running': kv.get('homekit_now', 'unknown'), 'hk3tx': kv.get('hk3tx_now', 'unknown'), 'saved': now}
        return r if a.json else f"{a.camera} — HomeKit: {r['running']} now (hk3tx {r['hk3tx']}); saved for the next boot: {now}"
    if now == a.action: return f'HomeKit: already saved as {now}. Nothing to change.'
    if not a.apply: return HOMEKIT[a.action] + '. Add --apply to save.'
    save(cam, kv, {'homekit': a.action}, '')
    return f'HomeKit saved as {a.action}. Apply with: ./e30ctl reboot {a.camera} --apply'


TALK = {'on': "Play Talk from Home through the camera's speaker in 4K HomeKit, from the next reboot",
        'off': "Keep the camera's speaker silent in 4K HomeKit from the next reboot: Talk in Home is not played"}


def talk(cam, a):
    """`talk`: status, or save whether 4K HomeKit plays Talk through the speaker (on, the default) for the next boot."""
    kv = keyvalues(remote(cam, READ_STATE + 'echo "talk_now=$([ -f ${E30CTL_TMP:-/tmp}/hk3-talk-play ] && echo on || echo off)"'))
    if not v2(kv): raise Stop('This needs the image that carries its own programs: ./e30ctl update ' + a.camera)
    now = saved(kv)['talk']
    if a.action == 'status':
        r = {'camera': a.camera, 'running': kv.get('talk_now', 'unknown'), 'saved': now}
        return r if a.json else f"{a.camera} — Talk in 4K HomeKit: {r['running']} now; saved for the next boot: {now}"
    if now == a.action: return f'Talk: already saved as {now}. Nothing to change.'
    if not a.apply: return TALK[a.action] + '. Add --apply to save.'
    save(cam, kv, {'talk': a.action}, '')
    return f'Talk saved as {a.action}. Apply with: ./e30ctl reboot {a.camera} --apply'


BAIZE_STATUS = r"""
p=$(pidof baize_eufy)
case "$p" in ''|*[!0-9]*) echo "Expected one running baize_eufy" >&2; exit 1;; esac
cd "${E30CTL_PROC:-/proc}/$p" || exit 1
hash=$(md5sum exe) || exit 1
[ "${hash%% *}" = 76e4da8eab9d91a55aae1221a90f668e ] || { echo "Unsupported Baize build" >&2; exit 1; }
read_field() {
    dd if=mem bs=1 skip=$(($1)) count=$2 2>/dev/null | hexdump -v -e '1/1 "%02x"'
}
"""


def baize_status(cam, a):
    """Eufy's camera-wide motion switch, read from the running app (its policy byte)."""
    values = keyvalues(remote(cam, BAIZE_STATUS + 'echo "policy=$(read_field 0x9cc837 1)"\n'))
    state = {'policy': {'00': 'off', '01': 'on'}.get(values.get('policy'), 'unknown')}
    a.failed = state['policy'] == 'unknown'
    if a.json: return {'camera': a.camera, **state}
    return f"{a.camera} — camera-wide motion: {state['policy']}. It is Eufy's own setting, the one the Eufy app's switch changes."


MOTION_ENDPOINT = r"""
h=$(pidof homekit)
case "$h" in ''|*[!0-9]*) exit 1;; esac
maps=${E30CTL_PROC:-/proc}/$h/maps
[ -r "$maps" ] || exit 1
if ! grep -q '/hk3\.so$' "$maps"; then echo stock
elif [ -d "${E30CTL_TMP:-/tmp}/hk3/motion-$h" ]; then echo "$h"
else echo unavailable
fi
"""


def motion(cam, a):
    if a.action == 'status':
        return baize_status(cam, a)
    pid = remote(cam, MOTION_ENDPOINT).strip()
    if pid == 'stock':
        raise Stop(f'Stock HomeKit is running. Select ./e30ctl homekit {a.camera} 4k --apply '
                   'and approve a separate reboot.')
    if not re.fullmatch('[0-9]+', pid):
        raise Stop('4K motion control is unavailable. Use a supporting image and open the camera in Home.')
    slot = f'"${{E30CTL_TMP:-/tmp}}/hk3/motion-{pid}/slot"'
    inspect = f'Inspect ./e30ctl motion {a.camera} status before any further change.'
    # a request left under an earlier homekit counts too: that homekit may have published it before it stopped
    if remote(cam, 'for d in "${E30CTL_TMP:-/tmp}"/hk3/motion-*/slot; do if [ -d "$d" ]; then echo pending; fi; done').strip():
        raise Stop('An earlier motion request is unresolved. ' + inspect)
    state_args = argparse.Namespace(command='motion', camera=a.camera, json=True)
    policy = baize_status(cam, state_args)['policy']
    if policy == 'unknown':
        raise Stop('Cannot read the current motion policy.')
    if policy == a.action:
        return f'Camera-wide motion is already {policy}.'
    if not a.apply:
        return (f"Set camera-wide motion {a.action} now. The app is expected to save it as its own setting, "
                "as it does for the Eufy app's switch. Add --apply to send it.")

    request = secrets.token_hex(8)
    try:
        # mkdir serializes different Macs. Only the matching, confirmed writer releases it.
        reply = remote(cam, f"""umask 077
mkdir {slot} && cd {slot} || exit 1
printf '%s %s\n' {request} {int(a.action == 'on')} > staged && mv staged request || exit 1
for i in 1 2 3 4 5; do
    [ -f reply ] && break
    sleep 1
done
if [ ! -f reply ]; then
    if rm request 2>/dev/null; then cd .. && rmdir slot && echo withdrawn; exit 0; fi
    for i in 1 2 3 4 5; do          # hk3.so took it at the last moment: its reply is on the way
        [ -f reply ] && break
        sleep 1
    done
fi
cat reply""").strip()
        if reply == 'withdrawn': raise Withdrawn()   # hk3.so unlinks a request before it publishes: ours was still there
        if reply != f'{request} 0':
            raise Stop('Missing success reply.')
        for attempt in range(4):
            if baize_status(cam, state_args)['policy'] == a.action:
                break
            if attempt < 3: time.sleep(1)
        else:
            raise Stop('Policy readback did not confirm the requested value.')
        remote(cam, f'cd {slot} && [ "$(cat reply)" = "{request} 0" ] && rm reply && rmdir {slot}')
    except Withdrawn:
        raise Stop('The camera did not take the request within 5 s, so it was withdrawn: nothing was sent. '
                   'Open the camera in Home once and try again.') from None
    except (Stop, OSError) as exc:
        raise Stop(f'Motion request {request} could not be confirmed or cleared. {exc} '
                   f'No retry was sent. {inspect}') from None
    return f"Camera-wide motion is now {a.action}: hk3.so published the request once and the app's running value confirms it."


# User choice: settings key, accepted values, and the implementing file in /system/e30.
HK3_FILES = 'test -f "$S/hk3/prepare.sh" && test -f "$S/hk3/hk3.so" && test -f "$S/hk3/hk3tx"'
SETUP_FEATURES = {
    'homekit': ('homekit', ('stock', '4k'), HK3_FILES),
    'motion': (None, ('on', 'off'), 'h=$(pidof homekit) && test -d "${E30CTL_TMP:-/tmp}/hk3/motion-$h"'
               ' && grep -q "/hk3\\.so$" "${E30CTL_PROC:-/proc}/$h/maps"'),
    'talk': ('talk', ('on', 'off'), HK3_FILES + ' && grep -q "^talk=" "$S/hk3/prepare.sh"'),
    'rtsp': ('rtsp', ('on', 'off'), 'test -f "$S/start-rtsp.sh"'),
    'password': (None, ('keep', 'rotate'), 'test -f "$S/start-rtsp.sh"'),
    'recording': ('rec', ('native', 'plain'), 'test -f "$S/start-rec.sh"'),
    'clips': ('clips', ('both', 'continuous', 'events'), 'test -f "$S/start-rec.sh" && test -f "$S/start-events.sh"'),
    'retention': ('retention', ('oldest', 'off'), 'test -f "$S/start-rec.sh"'),
    'fps': ('fps', ('15', '20'), 'test -f "$S/uhd/uhd.sh"'),
    'updater': ('updater', ('blocked', 'allowed'), 'test -f "$S/updater/patches.txt"'),
    'cloud': ('cloud', ('blocked', 'allowed'), 'test -f "$S/cloud.sh"'),
    'onvif': ('onvif', ('off', 'on'), 'test -x "$S/bin/e30_onvif"'),
}

SETUP_SETTINGS = STATE_DIR + 'if [ -e "$st/settings" ]; then cat "$st/settings"; fi'


def setup_running(cam):
    observed = keyvalues(remote(cam, STATE_DIR + r'''proc=${E30CTL_PROC:-/proc}
if pidof e30_rtspd >/dev/null 2>&1; then echo rtsp=on; else echo rtsp=off; fi
if [ -s "$st/rtsp-credentials" ]; then echo "password=credential saved"; else echo "password=no credential saved"; fi
impdbg --enc_info 2>/dev/null | sed -n 's/.*CHANNEL 0.*Fps:\([0-9.]*\).*/fps=\1/p'
if [ -f "$S/updater/patches.txt" ] && pidof baize_eufy >/dev/null 2>&1; then
    if sh "$S/patch/patch.sh" --verify "$S/updater" >/dev/null 2>&1; then echo updater=blocked
    else echo "updater=block unverified"; fi
fi
if [ -r "$proc/mounts" ]; then
    grep -q ' /etc/hosts ' "$proc/mounts" && echo cloud=blocked || echo cloud=allowed
fi
h=$(pidof homekit 2>/dev/null)
if [ -n "$h" ] && [ -r "$proc/$h/maps" ]; then
    if grep -Fq hk3.so "$proc/$h/maps"; then
        echo homekit=4k
        [ -f "${E30CTL_TMP:-/tmp}/hk3-talk-play" ] && echo talk=on || echo talk=off
    else echo homekit=stock; echo "talk=4K mode inactive"; fi
fi
for p in $(pidof e30_rec); do
    case "$(readlink "$proc/$p/exe")" in
        /run/e30-rec/*) kind=continuous ;;
        /run/e30-events/*) kind=events ;;
        *) continue ;;
    esac
    echo "$kind=running"
    args=$(tr '\000' ' ' < "$proc/$p/cmdline") || continue
    case " $args " in *" --retention oldest "*) echo "${kind}_retention=oldest" ;;
        *" --reserve-mb "*) echo "${kind}_retention=off" ;; esac
done
:'''))
    kinds = [k for k in ('continuous', 'events') if k in observed]
    observed['recording'] = 'plain' if kinds else 'no MP4 recorder running'
    observed['clips'] = 'both' if len(kinds) == 2 else next(iter(kinds), 'none running')
    if kinds:
        observed['retention'] = observed.get(kinds[0] + '_retention', 'unknown')
    return observed


def setup_replacement(raw, changes):
    lines = []
    remaining = changes.copy()
    for line in raw.splitlines(keepends=True):
        key, sep, _ = line.partition('=')
        if sep and key in changes:
            if key in remaining:
                lines.append(f'{key}={remaining.pop(key)}\n')
        else:
            lines.append(line)
    if remaining and lines and not lines[-1].endswith('\n'):
        lines.append('\n')
    return ''.join(lines) + ''.join(f'{k}={v}\n' for k, v in remaining.items())


def setup_write_script(raw):
    # Check the snapshot before replacing it. The host lock spans the questions and save.
    digest = hashlib.md5(raw.encode()).hexdigest()
    guard = STATE_DIR + ('if [ -e "$st/settings" ]; then sum=$(md5sum "$st/settings") || exit 1; '
                         'else sum=$(printf "" | md5sum) || exit 1; fi; '
                         f'[ "${{sum%% *}}" = "{digest}" ] || exit 1; ')
    return guard + SEED + REPLACE_SETTINGS


def setup_save(cam, raw, new):
    try:
        remote(cam, setup_write_script(raw), data=new.encode())
        if remote(cam, SETUP_SETTINGS) != new:
            raise Stop('Settings read-back differs.')
    except Stop:
        raise Stop('Could not confirm the save. Run setup again to read the saved state before retrying.') from None


def setup(cam, a):
    probes = ''.join(f'if {probe}; then echo {name}; fi\n'
                     for name, (_, _, probe) in SETUP_FEATURES.items())
    features = remote(cam, '[ -f "$S/manifest.md5" ] || exit 0\n' + probes).splitlines()
    if not features:
        raise Stop('This image has no supported setup choices.')
    raw = remote(cam, SETUP_SETTINGS)
    explicit = dict(line.split('=', 1) for line in raw.splitlines() if '=' in line)
    values = {**DEFAULTS, **explicit}
    current = {name: values.get(SETUP_FEATURES[name][0], 'unset') for name in features}
    if 'password' in current:
        current['password'] = 'keep'
    if 'recording' in current:
        current['recording'] = {'on': 'plain', 'off': 'native'}.get(values['rec'], 'unknown')
    running = setup_running(cam)
    if running.get('updater') == 'block unverified' and values['updater'] == 'allowed': running['updater'] = 'allowed'
    if 'motion' in current:
        try:
            state = baize_status(cam, argparse.Namespace(camera=a.camera, command='motion', json=True))
            running['motion'] = state['policy']
        except Stop:
            running['motion'] = 'unknown'
        current['motion'] = 'Eufy setting'
    print(f'{a.camera} (Eufy Indoor Cam E30)')
    print(f'{"Choice":12} {"Saved or default":19} Running now')
    for name in features:
        key = SETUP_FEATURES[name][0]
        default = " (default)" if key and key not in explicit else ""
        print(f'{name:12} {current[name] + default:19} {running.get(name, "unknown")}')
    if 'recording' in features:
        print('Saved event recorder switch: ' + values['events'])

    interactive = not a.choices and not a.non_interactive
    requested = {}
    try:
        if interactive:
            for name in features:
                options = '/'.join(SETUP_FEATURES[name][1])
                value = input(f'{name} ({options}) [{current[name]}]: ').strip()
                if value:
                    requested[name] = value
        else:
            for arg in a.choices:
                name, sep, value = arg.partition('=')
                if not sep or name in requested:
                    raise Stop('Give each setup choice once, as key=value.')
                requested[name] = value
    except EOFError:
        raise Stop('Setup cancelled before saving.') from None

    for name, value in requested.items():
        if name not in features:
            raise Stop('Unknown or unsupported setup choice.')
        if value not in SETUP_FEATURES[name][1]:
            raise Stop(f'Invalid {name}. Choose from ' + ', '.join(SETUP_FEATURES[name][1]) + '.')
    want = {**current, **requested}
    if want.get('recording') == 'native' and requested.keys() & {'clips', 'retention'}:
        raise Stop('Clip and retention choices require recording=plain.')
    changes = {SETUP_FEATURES[n][0]: v for n, v in requested.items() if n not in ('password', 'recording', 'motion')}
    if requested.keys() & {'recording', 'clips'}:
        plain = want.get('recording') == 'plain'
        changes.update(rec='on' if plain else 'off',
                       events='on' if plain and want.get('clips', values['clips']) in ('both', 'events') else 'off')
    changes = {k: v for k, v in changes.items() if values.get(k) != v}
    rotate = want.get('password') == 'rotate'
    if changes.get('onvif') == 'on' and running.get('password') == 'no credential saved' and not rotate:
        raise Stop('Set RTSP credentials before enabling ONVIF: choose password=rotate with it, or run ./e30ctl rtsp ' + a.camera + ' rotate --apply.')
    motion_action = requested.get('motion')
    motion_args = argparse.Namespace(action=motion_action, apply=False, camera=a.camera)
    if motion_action:
        print(motion(cam, motion_args))
    if not changes and not rotate and not motion_action:
        return 'No changes.'
    for k, v in changes.items():
        print(f'{k}: {values.get(k, "unset")} -> {v}')
    if rotate:
        print('RTSP password: rotate now (server reloads credentials).')
    if want.get('homekit') == '4k' and changes and (changes.get('homekit') or running.get('homekit') != '4k'):
        print(HOMEKIT['4k'] + '. Removing the camera can delete its Home clip history. Save wanted clips first.')
    if not a.apply:
        return 'Preview only. Add --apply to save.'
    if interactive:
        try:
            if input('Save these changes? Type yes: ').strip() != 'yes':
                return 'Setup cancelled before saving.'
        except EOFError:
            return 'Setup cancelled before saving.'
    if changes:
        setup_save(cam, raw, setup_replacement(raw, changes))
    messages = []
    if motion_action:
        motion_args.apply = True
        try:
            messages.append(motion(cam, motion_args))
        except Stop as exc:
            if changes: raise Stop(f'Boot settings were saved. {exc}') from None
            raise
    if rotate:
        try:
            messages.append(rtsp(cam, argparse.Namespace(action='rotate', camera=a.camera, username=None,
                                                         password_stdin=False, apply=True, reveal=False)))
        except (Stop, OSError):
            prefix = 'Boot settings were saved. ' if changes else ''
            if motion_action: prefix += messages[0] + ' '
            raise Stop(prefix + 'Password rotation could not be confirmed. Read the current credential with '
                       f'./e30ctl rtsp {a.camera} --reveal before requesting another rotation.') from None
    if changes:
        messages.append(f'Saved. These settings take effect after one reboot. To approve it separately: ./e30ctl reboot {a.camera} --apply')
    return '\n'.join(messages)


def onvif(cam, a):
    kv = keyvalues(remote(cam, READ_STATE +
        'echo "supported=$([ -x $S/bin/e30_onvif ] && echo yes)"; '
        'echo "running=$(pidof e30_onvif >/dev/null && netstat -tln 2>/dev/null | grep -q \':8081 \' && echo on || echo off)"'))
    if not v2(kv) or kv.get('supported') != 'yes':
        raise Stop('This image lacks ONVIF motion events. Install a supporting image first.')
    now = saved(kv)['onvif']
    if a.action == 'status':
        result = {'camera': a.camera, 'running': kv.get('running', 'unknown'), 'saved': now}
        return result if a.json else f"{a.camera} ONVIF is {result['running']}. Saved for next boot: {now}."
    if now == a.action: return f'ONVIF is already saved as {now}.'
    if a.action == 'on' and not kv.get('rtsp_user'):
        raise Stop('Set RTSP credentials before enabling ONVIF.')
    if not a.apply: return f'Set ONVIF {a.action} at the next boot. Add --apply to save.'
    # Preserve settings from other features sharing the v1.2 settings file.
    remote(cam, SEED + 'umask 077; { [ ! -f $D/settings ] || awk -F= \'$1 != "onvif" {print}\' $D/settings; } > $D/settings.new && '
           'cat >> $D/settings.new && mv $D/settings.new $D/settings && sync', data=f'onvif={a.action}\n'.encode())
    return f'ONVIF saved as {a.action}. Apply with ./e30ctl reboot {a.camera} --apply.'


MANIFEST = 'cd $S && while read sum name; do [ "$(md5sum "$name" | sed "s/ .*//")" = "$sum" ] || exit 1; done < manifest.md5'


FLASH_LOCK = 'lock=${E30CTL_TMP:-/tmp}/e30-flash.lock; '
BUSY = 'A flash is still running on the camera. Check its state before continuing.'
BOOT = 'cat ${E30CTL_BOOT_ID:-/proc/sys/kernel/random/boot_id}'


def flash_boot(cam):
    boot = remote(cam, FLASH_LOCK + 'if [ -d "$lock" ] || [ -e "${E30CTL_TMP:-/tmp}/upgrading" ]; then echo busy; else ' + BOOT + '; fi').strip()
    if boot == 'busy': raise Stop(BUSY)
    if not boot: raise Stop('Cannot read the camera boot ID.')
    return boot


def partition_md5(cam, size):
    if not isinstance(size, int) or not 0 < size <= 18415616 or size % 4096: raise Stop('Invalid appfs image size.')
    r = subprocess.run(remote_argv(cam, f'dd if=${{E30CTL_MTD3:-/dev/mtd3}} bs=4096 count={size // 4096} 2>/dev/null'),
                       stdin=subprocess.DEVNULL, capture_output=True)
    if r.returncode or len(r.stdout) != size: raise Stop('Incomplete appfs read-back. The flash outcome is unknown.')
    return hashlib.md5(r.stdout).hexdigest()


def write_journal(path, j):
    path.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.NamedTemporaryFile(dir=path.parent, mode='w', delete=False) as f:
        json.dump(j, f, indent=2); f.write('\n')
    os.replace(f.name, path)


def rollback():
    from importlib.util import module_from_spec, spec_from_file_location
    spec = spec_from_file_location('build_appfs', REPO / 'tools/build_appfs.py')
    build = module_from_spec(spec); spec.loader.exec_module(build)
    path = backup_dir() / 'mtd3-appfs.bin'; stock = path.read_bytes()
    if len(stock) != build.PARTITION_BYTES: raise Stop('The stock backup is not a full appfs partition.')
    build.stock_bytes(stock, path)
    return stock


def stock_access(cam):
    card_files = {'../tcpdump': REPO / 'sdcard/tcpdump', 'start-ssh.sh': REPO / 'image/ssh/start-ssh.sh',
                  'authorized_keys': Path(cam['key'] + '.pub'), 'ssh_host_ed25519_key': STATE / 'ssh/ssh_host_ed25519_key',
                  'dropbearmulti': STATE / 'build/dropbearmulti'}
    try:
        remote(cam, 'test -f "${D%/*}/enable_tcpdump" && test -x "$C/../tcpdump" && test -x "$C/dropbearmulti"')
        for name, src in card_files.items():
            digest = hashlib.md5(src.read_bytes()).hexdigest()
            remote(cam, f'[ "$(md5sum "$C/{name}" | sed "s/ .*//")" = {digest} ]')
    except Stop:
        raise Stop("Stock firmware would have no way back in: it needs /data/enable_tcpdump on the camera and this install's SSH files "
                   'on its card, and one is missing or differs. Nothing changed.') from None


def stage_flash(cam, a, kv, boot, data, stock, path, j):
    if a.stock: stock_access(cam)
    rec = (backup_dir() / 'mtd8-rec_data.bin').read_bytes()
    if len(rec) != 65536 or rec[:8] != bytes.fromhex('ababababcdcdcdcd'): raise Stop('Invalid rec_data backup.')
    files = {'image.bin': data, 'stock.bin': stock, 'recdata-normal.bin': rec, 'recdata-enter.bin': rec[:4] + bytes(4) + rec[8:]}
    sums = [hashlib.md5(b).hexdigest() for b in files.values()]
    args = f'{sums[0]} {len(data)} ' + ' '.join(sums[1:])
    op = secrets.token_hex(12)
    here = FLASH_LOCK + f'[ "$(cat "$lock/owner")" = "{op}" ] && cd "$C/flash" || exit 1; '
    r = remote(cam, FLASH_LOCK + f'[ "$({BOOT})" = {shlex.quote(boot)} ] || exit 1; '
               f'if mkdir "$lock"; then echo {op} > "$lock/owner"; else echo busy; fi')
    if r.strip() == 'busy': raise Stop(BUSY)
    detached = False
    try:
        remote(cam, FLASH_LOCK + f'[ "$(cat "$lock/owner")" = "{op}" ] && mkdir -p "$C/flash"')
        files['flash_appfs.sh'] = Path(os.environ.get('E30CTL_FLASH') or REPO / 'tools/flash_appfs.sh').read_bytes()
        for name, payload in files.items():
            digest = hashlib.md5(payload).hexdigest()
            remote(cam, here + f'if [ "$(md5sum {name} 2>/dev/null | sed "s/ .*//")" != {digest} ]; then '
                   f'cat > {name}.part && mv {name}.part {name}; fi', data=payload)
        # Run the same preflight on apply before changing settings or leaving an open journal.
        check = subprocess.run(remote_argv(cam, here + f'sh flash_appfs.sh check {args} {op}'), stdin=subprocess.DEVNULL,
                               capture_output=True, text=True)
        if check.returncode: raise Stop('The dry run failed.\n' + check.stdout.strip() + '\n' + check.stderr.strip())
        r = check.stdout
        if not a.apply: return r.strip() + '\nAdd --apply to flash it; the camera restarts and is checked afterwards.'
        if not a.stock and not v2(kv):
            remote(cam, here + 'umask 022; cat > "$C/settings.new" && mv "$C/settings.new" "$C/settings" && sync', data=settings_text(saved(kv)).encode())
        remote(cam, here + STATE_DIR + 'if [ -f "$S/manifest.md5" ]; then rm -f "$st/boot-pending"; fi && sync')
        j['phase'] = j['reached'] = 'dispatching'; j['operation'] = op; write_journal(path, j)
        detached = True    # a lost SSH reply cannot prove that the writer did not start
        remote(cam, here + f'[ "$(md5sum image.bin | sed "s/ .*//")" = {sums[0]} ] || exit 1; '
               f'(sh flash_appfs.sh write {args} {op} </dev/null >/dev/null 2>&1 &)')
    finally:
        if not detached:
            remote(cam, FLASH_LOCK + f'[ "$(cat "$lock/owner")" = "{op}" ] && rm "$lock/owner" && rmdir "$lock"')


def confirm_image(cam, kv, poll):
    remote(cam, MANIFEST)
    save(cam, kv, {}, '')
    health = ''
    for _ in range(int(900 / poll)):
        health = remote(cam, 'cat $R/status 2>/dev/null', check=False).strip()
        if health.startswith(('confirmed', 'unhealthy', 'refused')): break
        time.sleep(poll)
    return health


def update(cam, a):
    boot = flash_boot(cam)
    identity = hashlib.sha256(cam['serial'].encode()).hexdigest()
    jdir = Path(os.environ.get('E30CTL_UPDATES') or STATE / 'updates'); poll = float(os.environ.get('E30CTL_POLL_S', 10))
    unfinished = [f for f in sorted(jdir.glob(f'*-{a.camera}.json')) if json.loads(f.read_text())['phase'] not in ('verified', 'failed')]
    if a.stock: stock = rollback()
    if unfinished:
        path = unfinished[-1]; j = json.loads(path.read_text())
        if j.get('identity', identity) != identity: raise Stop('This update journal belongs to another camera.')
        if a.expect_md5 is not None and j['image_md5'] != a.expect_md5.lower():
            raise Stop('The open journal does not match --expect-md5.')
        if not j.get('boot_before'): raise Stop('Missing original boot ID. The flash outcome is unknown.')
        if boot == j['boot_before']:
            op = j.get('operation', '')
            if re.fullmatch('[0-9a-f]{24}', op):
                last = remote(cam, f'tail -n 1 "$C/flash/flash-{op}.log" 2>/dev/null || true')
                if last.strip().endswith('stopped before writing'):
                    j['phase'] = 'failed'; j['note'] = 'stopped before writing'; write_journal(path, j)
                    raise Stop(f'The flash stopped before writing. {path.name} is closed as failed.')
            raise Stop(f'The camera is still on the original boot. {path.name} stays open; inspect the flash log.')
    else:
        if not a.stock: stock = rollback()
        image = backup_dir() / 'mtd3-appfs.bin' if a.stock else Path(os.environ.get('E30CTL_IMAGE') or STATE / 'build/appfs-e30.img')
        data = stock if a.stock else image.read_bytes(); want = hashlib.md5(data).hexdigest()
        if a.expect_md5 is not None and want != a.expect_md5.lower(): raise Stop('Image MD5 differs from --expect-md5. Nothing changed.')
        actual = partition_md5(cam, len(data))
        kv = keyvalues(remote(cam, READ_STATE))
        if actual == want:
            if a.stock or kv.get('in_data') == 'yes': return f'{a.camera} already runs this image. Nothing to do.'
            if a.apply:
                health = confirm_image(cam, kv, poll)
                if not health.startswith('confirmed'): raise Stop('The installed image is not confirmed: ' + health)
                return f'{a.camera} already runs this image. Settings are in /data/e30 and the boot is confirmed.'
        stamp = time.strftime('%Y%m%dT%H%M%S'); path = jdir / f'{stamp}-{a.camera}.json'; n = 1
        while path.exists(): n += 1; path = jdir / f'{stamp}.{n}-{a.camera}.json'
        j = {'camera': a.camera, 'identity': identity, 'image': image.name, 'image_md5': want, 'image_bytes': len(data), 'stock': a.stock,
             'boot_before': boot, 'started': time.strftime('%Y-%m-%d %H:%M:%S'), 'phase': 'prepared', 'reached': 'prepared'}
        result = stage_flash(cam, a, kv, boot, data, stock, path, j)
        if not a.apply: return result
        seen = 0
        for _ in range(int(1200 / poll)):
            try:
                state = remote(cam, BOOT + f' || exit 1; sed -n "{seen + 1},\\$p" "$C/flash/flash-{j["operation"]}.log" 2>/dev/null || true').splitlines()
                boot = state[0] if state else ''
            except Stop: state = []; boot = ''
            for line in state[1:]: print(line, flush=True)
            seen += len(state[1:])
            if any('stopped before writing' in line for line in state[1:]):
                raise Stop(f'The flash script stopped before writing. Inspect {path.name} and its flash log.')
            if boot and boot != j['boot_before']: break
            time.sleep(poll)
        else: raise Stop(f'No new boot. {path.name} stays open; inspect flash-{j["operation"]}.log on the card.')
    if flash_boot(cam) != boot: raise Stop('Camera rebooted before read-back. The journal stays open.')
    actual = partition_md5(cam, j['image_bytes'])
    if flash_boot(cam) != boot: raise Stop('Camera rebooted during read-back. The journal stays open.')
    if actual != j['image_md5']:
        j['phase'] = 'failed'; j['note'] = 'after the flash the partition does not hold the image'; write_journal(path, j)
        raise Stop('The partition does not hold the image after the flash. ' + path.name + ' is closed as failed; read the flash log on the card.')
    kv = keyvalues(remote(cam, READ_STATE))
    j['reached'] = 'booted'; j['boot_after'] = boot; write_journal(path, j)
    if not j['stock']:
        health = confirm_image(cam, kv, poll); j['health'] = health
        if not health.startswith('confirmed'):
            j['phase'] = 'failed'; j['note'] = 'the boot was not confirmed'; write_journal(path, j)
            raise Stop(f'The image is on the camera but its boot is not confirmed: {health or "no verdict yet"}. See ./e30ctl status {a.camera}')
    j['phase'] = j['reached'] = 'verified'; j['finished'] = time.strftime('%Y-%m-%d %H:%M:%S'); write_journal(path, j)
    return '\n'.join([f"{a.camera} runs {j['image']} (md5 {j['image_md5'][:12]}…), read back from flash on boot {boot[:8]}."] +
                     ([] if j['stock'] else ['The manifest verifies, the settings are in /data/e30, and the boot is ' + j['health'] + '.']) + ['Journal: ' + str(path)])


def check(cam, a):
    cred = remote(cam, STATE_DIR + 'sed -n 1p $st/rtsp-credentials').strip()
    url = f"rtsp://{cred}@{cam['host']}:8554/live"
    # One connection, two outputs: the packets as sent (their timestamps), and a decode (its errors).
    r = subprocess.run(['ffmpeg', '-hide_banner', '-v', 'error', '-rtsp_transport', 'tcp', '-t', str(a.seconds), '-i', url,
                        '-map', '0', '-c', 'copy', '-f', 'framecrc', '-', '-map', '0:v', '-f', 'null', os.devnull],
                       capture_output=True, timeout=a.seconds + 60)
    v, au, tb = [], 0, {}
    for line in r.stdout.decode(errors='replace').splitlines():
        m = re.match(r'#tb (\d+): (\d+)/(\d+)', line)
        if m: tb[m.group(1)] = int(m.group(2)) / int(m.group(3)); continue
        f = [x.strip() for x in line.split(',')]
        if line.startswith('#') or len(f) < 5: continue
        if f[0] == '0': v.append(int(f[2]) * tb.get('0', 1 / 90000))
        elif f[0] == '1': au += 1
    errors = [l for l in r.stderr.decode(errors='replace').splitlines() if l.strip()]
    if len(v) < 2: raise Stop('No video from RTSP. ' + (errors[-1][:200] if errors else ''))
    v.sort(); span = v[-1] - v[0]; gaps = [(b - c) * 1000 for c, b in zip(v, v[1:])]
    fps = (len(v) - 1) / span
    res = {'camera': a.camera, 'seconds': round(span, 2), 'video_frames': len(v), 'fps': round(fps, 3),
           'largest_gap_ms': round(max(gaps), 1), 'gaps_over_3_frames': sum(1 for g in gaps if g > 3000 / fps),
           'audio_frames': au, 'decode_errors': len(errors)}
    res['passed'] = res['gaps_over_3_frames'] == 0 and res['decode_errors'] == 0 and au > 0
    a.failed = not res['passed']
    if a.json: return res
    return '\n'.join([f"{a.camera} — RTSP check " + ('passed' if res['passed'] else 'FAILED'),
                      f"Video: {res['video_frames']} frames in {res['seconds']} s, {res['fps']} fps, largest gap {res['largest_gap_ms']} ms, "
                      f"{res['gaps_over_3_frames']} gaps over three frames",
                      f"Audio: {au} frames; decode errors: {len(errors)}", 'Nothing was saved.'])


def when(text, default):
    if not text: return default
    for fmt in ('%Y-%m-%d %H:%M', '%Y-%m-%d', '%H:%M'):
        try:
            d = datetime.strptime(text, fmt)
            return datetime.combine(datetime.now().date(), d.time()) if fmt == '%H:%M' else d
        except ValueError: pass
    raise Stop('Times look like 14:30, 2026-11-25 or "2026-11-25 14:30".')


def clips_between(lines, since, until, folder, names):
    """Lines of 'SIZE PATH' from the card; keeps finished clips in the window, by the time in their names."""
    out = []
    for line in lines:
        size, _, path = line.partition(' ')
        m = re.search(r'Camera00/(continue|event)/\d{6}/\d{8}/(\d{14})\.mp4$', path)
        if not m or not size.isdigit(): continue
        kind = 'continuous' if m.group(1) == 'continue' else 'events'
        t = datetime.strptime(m.group(2), '%Y%m%d%H%M%S')
        if names and Path(path).name not in names: continue
        if not names and not (since <= t <= until): continue
        if folder and kind != folder: continue
        out.append({'name': Path(path).name, 'folder': kind, 'time': t.isoformat(sep=' '), 'bytes': int(size), 'path': path})
    return sorted(out, key=lambda c: (c['time'], c['folder']))


def footage(cam, a):
    since = when(a.since, datetime.combine(datetime.now().date(), datetime.min.time())); until = when(a.until, datetime.now())
    days = sorted({since.strftime('%Y%m%d'), until.strftime('%Y%m%d')} | {n[:8] for n in a.name})
    listing = remote(cam, 'for k in continue event; do for d in ' + ' '.join(days) + '; do ls -l /media/mmcblk0p1/Camera00/$k/${d%??}/$d/ 2>/dev/null | '
                     'awk -v p=/media/mmcblk0p1/Camera00/$k/${d%??}/$d/ \'$5 ~ /^[0-9]+$/ {print $5, p $9}\'; done; done; '
                     'echo "open=$(for p in $(pidof e30_rec); do ls -l /proc/$p/fd 2>/dev/null; done | sed -n "s/.*-> \\(.*\\.mp4\\)$/\\1/p" | tr "\\n" " ")"')
    lines = listing.splitlines(); open_now = set(lines[-1].partition('=')[2].split()) if lines and lines[-1].startswith('open=') else set()
    found = [c for c in clips_between(lines, since, until, a.folder, set(a.name)) if c['path'] not in open_now]
    if a.action == 'list':
        r = {'camera': a.camera, 'clips': found, 'count': len(found), 'bytes': sum(c['bytes'] for c in found)}
        if a.json: return r
        head = f"{a.camera} — {len(found)} finished clip{'' if len(found) == 1 else 's'}, {r['bytes'] / 1e9:.2f} GB, {since:%Y-%m-%d %H:%M} to {until:%Y-%m-%d %H:%M}"
        return '\n'.join([head] + [f"{c['time']}  {c['folder']:10}  {c['bytes'] / 1e6:6.1f} MB  {c['name']}" for c in found[-40:]] +
                         ([f'(the last 40 of {len(found)} shown; --json lists all)'] if len(found) > 40 else []))
    out = a.output / a.camera; out.mkdir(parents=True, exist_ok=True); got = []
    for c in found:
        dest = out / c['folder'] / c['name']; dest.parent.mkdir(exist_ok=True)
        if dest.exists() and dest.stat().st_size == c['bytes']: continue
        with tempfile.NamedTemporaryFile(dir=dest.parent, delete=False) as tmp:
            r = subprocess.run(remote_argv(cam, 'cat ' + c['path']), stdout=tmp)
        if r.returncode or Path(tmp.name).stat().st_size != c['bytes']:
            os.unlink(tmp.name); raise Stop('Download of ' + c['name'] + ' was incomplete; nothing kept for it.')
        os.replace(tmp.name, dest); got.append(str(dest))
    r = {'camera': a.camera, 'downloaded': got, 'folder': str(out)}
    return r if a.json else f"{len(got)} clips downloaded to {out} ({len(found) - len(got)} already there)."


def main():
    if sys.argv[1:2] in (['doctor'], ['install']):     # the guided install lives in its own file
        os.execv(sys.executable, [sys.executable, str(REPO / 'tools/e30_install.py'), *sys.argv[1:]])
    p = argparse.ArgumentParser(prog='e30ctl', description='Local control for the Eufy Indoor Cam E30 (T8417)')
    p.add_argument('--config-dir', type=Path, default=Path.home() / '.config/e30ctl')
    sub = p.add_subparsers(dest='command', required=True)
    sub.add_parser('doctor', help='What this Mac still needs for the install; installs nothing')
    sub.add_parser('install', help='Install on a stock camera step by step (--status: how far it has got)')
    sub.add_parser('list', help='List saved cameras; no camera contact').add_argument('--json', action='store_true')
    q = sub.add_parser('enroll', help='Bind a name to the rooted E30'); q.add_argument('camera'); q.add_argument('--host', required=True)
    q.add_argument('--port', type=int, default=2222); q.add_argument('--key', default=DEFAULT_CAMERA['key']); q.add_argument('--known-hosts', default=DEFAULT_CAMERA['known_hosts'])
    q = sub.add_parser('status', help='Show camera configuration and running services'); q.add_argument('camera'); q.add_argument('--json', action='store_true')
    q = sub.add_parser('setup', help='Review installed features and save selected changes together')
    q.add_argument('camera'); q.add_argument('choices', metavar='key=value', nargs='*')
    q.add_argument('--apply', action='store_true'); q.add_argument('--non-interactive', action='store_true', help='Skip questions')
    q = sub.add_parser('rtsp', help='Inspect or configure RTSP; credentials hidden by default'); q.add_argument('camera')
    q.add_argument('action', nargs='?', default='status', choices=['status', 'enable', 'disable', 'rotate'])
    q.add_argument('--reveal', action='store_true'); q.add_argument('--url-only', action='store_true'); q.add_argument('--username')
    q.add_argument('--password-stdin', action='store_true', help='Read a new password from stdin, never from command arguments')
    q.add_argument('--apply', action='store_true'); q.add_argument('--json', action='store_true')
    q = sub.add_parser('recording', help='Inspect or choose SD recording: native Eufy or plain MP4'); q.add_argument('camera')
    q.add_argument('action', nargs='?', default='status', choices=['status', 'native', 'plain'])
    q.add_argument('--clips', choices=['continuous', 'events', 'both'], help='With plain: all the time, only around motion, or both (the default)')
    q.add_argument('--retention', choices=['off', 'oldest'], help='With plain: stop when full, or delete the oldest MP4 clips')
    q.add_argument('--apply', action='store_true'); q.add_argument('--json', action='store_true')
    q = sub.add_parser('profile', help='Inspect or save the boot frame rate: steady20 or off (15 fps)'); q.add_argument('camera')
    q.add_argument('action', nargs='?', default='status', choices=['status', 'steady20', 'off', 'retry']); q.add_argument('--apply', action='store_true'); q.add_argument('--json', action='store_true')
    q = sub.add_parser('codec', help='Show the RTSP / MP4 codec (HEVC is required for 4K)'); q.add_argument('camera')
    q.add_argument('action', nargs='?', default='status', choices=['status', 'h264', 'h265']); q.add_argument('--json', action='store_true')
    q = sub.add_parser('update', help='Flash the built appfs image and check the new boot; --stock puts the stock appfs back'); q.add_argument('camera')
    q.add_argument('--expect-md5'); q.add_argument('--stock', action='store_true'); q.add_argument('--apply', action='store_true')
    for name, text in (('updater', 'Inspect or configure the Eufy firmware updater'), ('cloud', "Inspect or configure the camera's use of Eufy cloud host names")):
        q = sub.add_parser(name, help=text); q.add_argument('camera'); q.add_argument('action', nargs='?', default='status', choices=['status', 'disable', 'enable'])
        q.add_argument('--apply', action='store_true', help='Save the displayed change'); q.add_argument('--json', action='store_true')
    q = sub.add_parser('homekit', help='Inspect or switch HomeKit: stock (1080p, the default) or 4k'); q.add_argument('camera')
    q.add_argument('action', nargs='?', default='status', choices=['status', 'stock', '4k'])
    q.add_argument('--apply', action='store_true', help='Save the displayed change'); q.add_argument('--json', action='store_true')
    q = sub.add_parser('talk', help="Inspect or switch Talk through the speaker in 4K HomeKit: on (the default) or off"); q.add_argument('camera')
    q.add_argument('action', nargs='?', default='status', choices=['status', 'on', 'off'])
    q.add_argument('--apply', action='store_true', help='Save the displayed change'); q.add_argument('--json', action='store_true')
    q = sub.add_parser('motion', help='Inspect or change camera-wide motion'); q.add_argument('camera')
    q.add_argument('action', nargs='?', default='status', choices=['status', 'on', 'off'])
    q.add_argument('--apply', action='store_true', help="Change Eufy's saved motion setting now"); q.add_argument('--json', action='store_true')
    q = sub.add_parser('onvif', help='Inspect or switch ONVIF motion events'); q.add_argument('camera')
    q.add_argument('action', nargs='?', default='status', choices=['status', 'on', 'off'])
    q.add_argument('--apply', action='store_true'); q.add_argument('--json', action='store_true')
    q = sub.add_parser('reboot', help='Normally reboot the camera and verify its new boot'); q.add_argument('camera'); q.add_argument('--apply', action='store_true')
    q = sub.add_parser('check', help='Decode RTSP and measure frame timing without saving footage'); q.add_argument('camera')
    q.add_argument('--seconds', type=int, default=90); q.add_argument('--json', action='store_true')
    q = sub.add_parser('footage', help='List MP4 clips on the SD card or download them; nothing on the camera changes'); q.add_argument('camera')
    q.add_argument('action', nargs='?', default='list', choices=['list', 'get'])
    q.add_argument('--since', help='14:30, 2026-11-25 or "2026-11-25 14:30" (camera local time; default today 00:00)'); q.add_argument('--until', help='Same forms (default now)')
    q.add_argument('--folder', choices=['events', 'continuous']); q.add_argument('--name', action='append', default=[], help='A clip name such as 20261126194950.mp4; repeat for more')
    q.add_argument('--output', type=Path, default=Path.home() / 'Downloads/eufy-footage'); q.add_argument('--json', action='store_true')
    a = p.parse_args()

    if a.command == 'list':
        known = {**({'e30': DEFAULT_CAMERA} if DEFAULT_CAMERA['host'] else {}), **cameras(a.config_dir)}
        print(json.dumps(known, indent=2) if a.json else '\n'.join(f"{n}  {c['host']}:{c['port']}" for n, c in known.items())); return
    if a.command == 'enroll':
        known = cameras(a.config_dir); known[a.camera] = {'host': a.host, 'port': a.port, 'key': a.key, 'known_hosts': a.known_hosts}
        a.config_dir.mkdir(parents=True, exist_ok=True); (a.config_dir / 'cameras.json').write_text(json.dumps(known, indent=2) + '\n')
        print(f'Saved {a.camera} at {a.host}:{a.port}. Check it with: ./e30ctl status {a.camera}'); return
    cam = camera(a.config_dir, a.camera)
    if a.command == 'status':
        identify(a.config_dir, a.camera, cam)
        kv = status(cam, a.camera); print(json.dumps(kv, indent=2) if a.json else render_status(kv)); return
    run = {'setup': setup, 'rtsp': rtsp, 'recording': recording, 'profile': profile, 'codec': codec, 'reboot': reboot, 'check': check, 'footage': footage,
           'update': update, 'updater': policy, 'cloud': policy, 'homekit': homekit, 'talk': talk, 'onvif': onvif, 'motion': motion}[a.command]
    if a.command == 'update': flash_boot(cam)  # refuse an active writer before creating any local state
    if getattr(a, 'apply', False) or a.command == 'update':
        with locked(a.config_dir):
            serial = identify(a.config_dir, a.camera, cam)
            if a.command in ('setup', 'update', 'motion'): cam['serial'] = serial
            result = run(cam, a)
    else:
        if a.command in ('setup', 'motion'): cam['serial'] = identify(a.config_dir, a.camera, cam)
        result = run(cam, a)
    print(result if isinstance(result, str) else json.dumps(result, indent=2, default=str))
    if getattr(a, 'failed', False): sys.exit(1)


if __name__ == '__main__':
    try: main()
    except (Stop, OSError) as e: print(str(e), file=sys.stderr); sys.exit(1)
    except KeyboardInterrupt: print('Interrupted.', file=sys.stderr); sys.exit(130)
