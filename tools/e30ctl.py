#!/usr/bin/env python3
"""Local control for the Eufy Indoor Cam E30, shaped like the 2K project's eufyctl.

    e30ctl <command> <camera> [action] [--apply] [--json]

Changes are previewed until --apply saves them on the SD card, and take effect at
the next `e30ctl reboot CAMERA --apply` (an RTSP password rotation is immediate).
Only `update` writes to flash, through tools/flash_appfs.sh.
"""
import argparse, contextlib, fcntl, hashlib, json, os, re, secrets, subprocess, sys, tempfile, time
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
            'fps': '20', 'clips': 'both', 'retention': 'oldest', 'updater': 'allowed', 'cloud': 'allowed'}
REPO = Path(__file__).resolve().parent.parent
PASSWORD = re.compile(r'[A-Za-z0-9._~-]{8,64}')


class Stop(Exception):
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


IDENTITY = r'''
echo "sn=$(dd if=${E30CTL_NV:-/dev/mtd7} bs=65536 count=1 2>/dev/null | tr -c 'A-Z0-9' '\n' | grep '^T8417' | sed -n 1p)"
echo "app=$(md5sum ${E30CTL_APP:-/system/bin/baize_eufy} | sed 's/ .*//')"
'''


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
SEED = ('if [ ! -d $D ]; then mkdir -p $D && chmod 700 $D || exit 1; '
        'for f in settings rtsp-credentials; do if [ -f $C/$f ]; then cp $C/$f $D/ && chmod 600 $D/$f; fi; done; fi; ')


def switch_on(kv, name): return kv.get('switch_' + name, '').startswith('keep')


def v2(kv): return kv.get('layout') == 'v2'


def saved(kv):
    """Every saved setting, whichever way this camera keeps them."""
    s = dict(x.split('=', 1) for x in kv.get('settings', '').split() if '=' in x)
    if v2(kv): return {**DEFAULTS, **{k: v for k, v in s.items() if k in DEFAULTS}}
    if not s and not any(kv.get('switch_' + n) for n in SWITCHES): return dict(DEFAULTS)      # a fresh install: nothing saved yet
    out = {n: 'on' if switch_on(kv, n) else 'off' for n in ('patch', 'uhd', 'audio', 'rtsp', 'rec', 'events', 'flight', 'jflush')}
    return {**out, 'fps': kv.get('fps_saved') or '15', 'clips': s.get('clips', 'both'), 'retention': s.get('retention', 'oldest'),
            'updater': 'allowed', 'cloud': 'allowed'}


def settings_text(values): return ''.join(f'{k}={values[k]}\n' for k in DEFAULTS)


def save(cam, kv, changes, legacy):
    """Saves settings: /data/e30/settings on an image with its own programs, else the card's switch files (the legacy script)."""
    if v2(kv):
        remote(cam, SEED + 'umask 077; cat > $D/settings.new && mv $D/settings.new $D/settings && sync', data=settings_text({**saved(kv), **changes}).encode())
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
        remote(cam, (SEED + 'st=$D; ' if v2(kv) else 'st=$C; ') +
                    'umask 077; cat > $st/rtsp-credentials.new && mv $st/rtsp-credentials.new $st/rtsp-credentials && sync && '
                    'if [ -d /run/e30-rtsp ]; then cp $st/rtsp-credentials /run/e30-rtsp/ && kill $(pidof e30_rtspd) 2>/dev/null; fi; true',
               data=f'{user}:{new}\n'.encode())
        if not os.environ.get('E30CTL_LOCAL'):
            f = STATE / 'rtsp-credentials'; f.write_text(f'{user}:{new}\n'); f.chmod(0o600)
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


MANIFEST = 'cd $S && while read sum name; do [ "$(md5sum "$name" | sed "s/ .*//")" = "$sum" ] || exit 1; done < manifest.md5'


def flash_state(cam, nbytes):
    """The boot ID, and the MD5 of the first nbytes of the appfs partition as it is on flash now."""
    kv = keyvalues(remote(cam, READ_STATE + 'echo "boot=$(cat ${E30CTL_BOOT_ID:-/proc/sys/kernel/random/boot_id})"; '
                               f'echo "flash_md5=$(dd if=${{E30CTL_MTD3:-/dev/mtd3}} bs=4096 count={nbytes // 4096} 2>/dev/null | md5sum | sed "s/ .*//")"'))
    return kv


def update(cam, a):
    """Flashes the built image (or the stock one) through tools/flash_appfs.sh, with a journal, and checks the result on the new boot."""
    image = Path(os.environ.get('E30CTL_IMAGE') or (backup_dir() / 'mtd3-appfs.bin' if a.stock else STATE / 'build/appfs-e30.img'))
    flash = [os.environ.get('E30CTL_FLASH') or str(REPO / 'tools/flash_appfs.sh')] + (['--stock'] if a.stock else [])
    jdir = Path(os.environ.get('E30CTL_UPDATES') or STATE / 'updates'); poll = float(os.environ.get('E30CTL_POLL_S', 10))
    data = image.read_bytes(); want = hashlib.md5(data).hexdigest()
    def write(path, j): path.parent.mkdir(parents=True, exist_ok=True); path.write_text(json.dumps(j, indent=2) + '\n'); path.chmod(0o600)
    kv = flash_state(cam, len(data))
    unfinished = [f for f in sorted(jdir.glob(f'*-{a.camera}.json')) if json.loads(f.read_text())['phase'] not in ('verified', 'failed')]
    if unfinished:          # never replay a flash whose outcome is unknown: read what the camera holds first
        path = unfinished[-1]; j = json.loads(path.read_text())
        if kv['flash_md5'] != j['image_md5']:
            j['phase'] = 'failed'; j['note'] = 'the partition does not hold this image'; write(path, j)
            return (f"An earlier update ({path.name}) stopped at '{j.get('reached', 'dispatching')}' and its image is not on the camera. "
                    'It is closed as failed; nothing was written now. Run the update again to start a new one.')
    elif kv['flash_md5'] == want and (a.stock or kv.get('in_data') == 'yes'):
        return f'{a.camera} already runs this image. Nothing to do.'
    elif not a.apply:
        r = subprocess.run(flash, capture_output=True, text=True)
        return r.stdout.strip() + ('\nAdd --apply to flash it; the camera restarts and is checked afterwards.' if r.returncode == 0 else '\nThe dry run failed; nothing can be flashed.')
    else:
        stamp = time.strftime('%Y%m%dT%H%M%S'); path = jdir / f'{stamp}-{a.camera}.json'; n = 1
        while path.exists(): n += 1; path = jdir / f'{stamp}.{n}-{a.camera}.json'       # never write over an earlier journal
        j = {'camera': a.camera, 'image': image.name, 'image_md5': want, 'image_bytes': len(data), 'stock': a.stock,
             'boot_before': kv['boot'], 'started': time.strftime('%Y-%m-%d %H:%M:%S'), 'phase': 'prepared', 'reached': 'prepared'}
        if kv['flash_md5'] != want:
            if not a.stock and not v2(kv):       # the first boot of an image with its own programs reads the card's settings file
                remote(cam, 'umask 022; cat > $C/settings.new && mv $C/settings.new $C/settings && sync', data=settings_text(saved(kv)).encode())
            remote(cam, STATE_DIR + '[ -f $S/manifest.md5 ] && rm -f $st/boot-pending; sync')
            j['phase'] = j['reached'] = 'dispatching'; write(path, j)
            if subprocess.run(flash + ['--write']).returncode:
                raise Stop(f'The flash script stopped with an error. {path.name} stays open: run the update again and it will read the camera before doing anything.')
            j['phase'] = j['reached'] = 'flashed'; write(path, j)
        else: write(path, j)
    # The new boot: the partition holds the image, the manifest verifies, the settings are in /data/e30, the boot is confirmed.
    for _ in range(int(300 / poll)):
        try: kv = flash_state(cam, len(data))
        except Stop: kv = {}
        if kv.get('boot') and kv['boot'] != j['boot_before']: break
        time.sleep(poll)
    else:
        if j['reached'] == 'flashed': raise Stop(f'The camera did not come back with a new boot. {path.name} stays open; check the camera before doing anything else.')
    if kv.get('flash_md5') != j['image_md5']:
        j['phase'] = 'failed'; j['note'] = 'after the flash the partition does not hold the image'; write(path, j)
        raise Stop('The partition does not hold the image after the flash. ' + path.name + ' is closed as failed; read the flash log on the card.')
    j['reached'] = 'booted'; j['boot_after'] = kv['boot']; write(path, j)
    if not j['stock']:
        remote(cam, MANIFEST)
        save(cam, kv, {}, '')
        for _ in range(int(900 / poll)):
            health = remote(cam, 'cat $R/status 2>/dev/null', check=False).strip()
            if health.startswith(('confirmed', 'unhealthy', 'refused')): break
            time.sleep(poll)
        j['health'] = health
        if not health.startswith('confirmed'):
            j['phase'] = 'failed'; j['note'] = 'the boot was not confirmed'; write(path, j)
            raise Stop(f'The image is on the camera but its boot is not confirmed: {health or "no verdict yet"}. See ./e30ctl status {a.camera}')
    j['phase'] = j['reached'] = 'verified'; j['finished'] = time.strftime('%Y-%m-%d %H:%M:%S'); write(path, j)
    return '\n'.join([f"{a.camera} runs {j['image']} (md5 {j['image_md5'][:12]}…), read back from flash on boot {kv['boot'][:8]}."] +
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
    p = argparse.ArgumentParser(prog='e30ctl', description='Local control for the Eufy Indoor Cam E30 (T8417)')
    p.add_argument('--config-dir', type=Path, default=Path.home() / '.config/e30ctl')
    sub = p.add_subparsers(dest='command', required=True)
    sub.add_parser('list', help='List saved cameras; no camera contact').add_argument('--json', action='store_true')
    q = sub.add_parser('enroll', help='Bind a name to the rooted E30'); q.add_argument('camera'); q.add_argument('--host', required=True)
    q.add_argument('--port', type=int, default=2222); q.add_argument('--key', default=DEFAULT_CAMERA['key']); q.add_argument('--known-hosts', default=DEFAULT_CAMERA['known_hosts'])
    q = sub.add_parser('status', help='Show camera configuration and running services'); q.add_argument('camera'); q.add_argument('--json', action='store_true')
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
    q.add_argument('--stock', action='store_true'); q.add_argument('--apply', action='store_true')
    for name, text in (('updater', 'Inspect or configure the Eufy firmware updater'), ('cloud', "Inspect or configure the camera's use of Eufy cloud host names")):
        q = sub.add_parser(name, help=text); q.add_argument('camera'); q.add_argument('action', nargs='?', default='status', choices=['status', 'disable', 'enable'])
        q.add_argument('--apply', action='store_true', help='Save the displayed change'); q.add_argument('--json', action='store_true')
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
    run = {'rtsp': rtsp, 'recording': recording, 'profile': profile, 'codec': codec, 'reboot': reboot, 'check': check, 'footage': footage,
           'update': update, 'updater': policy, 'cloud': policy}[a.command]
    if getattr(a, 'apply', False):
        with locked(a.config_dir):
            identify(a.config_dir, a.camera, cam); result = run(cam, a)
    else: result = run(cam, a)
    print(result if isinstance(result, str) else json.dumps(result, indent=2, default=str))
    if getattr(a, 'failed', False): sys.exit(1)


if __name__ == '__main__':
    try: main()
    except Stop as e: print(str(e), file=sys.stderr); sys.exit(1)
    except KeyboardInterrupt: print('Interrupted.', file=sys.stderr); sys.exit(130)
