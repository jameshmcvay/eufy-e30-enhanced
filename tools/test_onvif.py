"""Offline PullPoint tests. HTTP runs over AF_UNIX, with no IP listener or camera."""
import base64
from contextlib import contextmanager
import hashlib
import json
import os
from pathlib import Path
import signal
import socket
import struct
import subprocess
import sys
import tempfile
import time
from unittest.mock import patch
from urllib.parse import urlsplit
import xml.etree.ElementTree as ET

import test_motion
import test_start

ROOT = Path(__file__).resolve().parents[1]
NS = dict(s='http://www.w3.org/2003/05/soap-envelope', d='http://www.onvif.org/ver10/device/wsdl',
          e='http://www.onvif.org/ver10/events/wsdl', tt='http://www.onvif.org/ver10/schema',
          b='http://docs.oasis-open.org/wsn/b-2', w='http://www.w3.org/2005/08/addressing',
          t='http://docs.oasis-open.org/wsn/t-1', topic='http://www.onvif.org/ver10/topics')
WSS = 'http://docs.oasis-open.org/wss/2004/01/oasis-200401-wss-'
NS.update(sec=WSS + 'wssecurity-secext-1.0.xsd', u=WSS + 'wssecurity-utility-1.0.xsd')
DEVICE, EVENTS = '/onvif/device_service', '/onvif/events'
SET = 'http://www.onvif.org/ver10/tev/topicExpression/ConcreteSet'
CELL, ALARM = 'topic:RuleEngine/CellMotionDetector/Motion', 'topic:VideoSource/MotionAlarm'
SOURCES = {'tns1:RuleEngine/CellMotionDetector/Motion': ('cell', 'IsMotion', {
               'VideoSourceConfigurationToken': 'Video0', 'VideoAnalyticsConfigurationToken': 'Analytics0', 'Rule': 'Motion'}),
           'tns1:VideoSource/MotionAlarm': ('alarm', 'State', {'Source': 'Video0'})}


def check(name, condition):
    assert condition, name
    print('PASS', name, flush=True)


def utc(at):
    return time.strftime('%Y-%m-%dT%H:%M:%SZ', time.gmtime(at))


def packet(path, op, password='sample-secret', age=0):
    created = utc(time.time() + age)
    nonce = os.urandom(18)
    digest = hashlib.sha1(nonce + created.encode() + (password or '').encode()).digest()
    b64 = lambda b: base64.b64encode(b).decode()
    auth = (f'<sec:Security><sec:UsernameToken><sec:Username>test</sec:Username>'
            f'<sec:Password Type="{WSS}username-token-profile-1.0#PasswordDigest">{b64(digest)}</sec:Password>'
            f'<sec:Nonce>{b64(nonce)}</sec:Nonce><u:Created>{created}</u:Created>'
            '</sec:UsernameToken></sec:Security>') if password else ''
    ns = ' '.join(f'xmlns:{k}="{v}"' for k, v in NS.items())
    body = (f'<?xml version="1.0"?><s:Envelope {ns}><s:Header><w:MessageID>urn:uuid:abc</w:MessageID>'
            f'{auth}</s:Header><s:Body>{op}</s:Body></s:Envelope>').encode()
    return f'POST {path} HTTP/1.1\r\nHost: fixture\r\nContent-Length: {len(body)}\r\n\r\n'.encode() + body


def send(data):
    s = socket.socket(socket.AF_UNIX)
    s.settimeout(4)
    s.connect('http')
    s.sendall(data)
    return s


def receive(sock):
    with sock:
        body = bytearray()
        while chunk := sock.recv(16384):
            body.extend(chunk)
    header, body = body.split(b'\r\n\r\n', 1)
    return int(header.split()[1]), ET.fromstring(body)


def call(path, op, **kw):
    return receive(send(packet(path, op, **kw)))


def success(path, op):
    status, root = call(path, op)
    assert status == 200, (op, ET.tostring(root))
    assert root.findtext('s:Header/w:RelatesTo', namespaces=NS) == 'urn:uuid:abc'
    return root


def create_op(life=60, topic=CELL, dialect=SET):
    filt = f'<e:Filter><b:TopicExpression Dialect="{dialect}">{topic}</b:TopicExpression></e:Filter>' if topic is not None else ''
    return (f'<e:CreatePullPointSubscription>{filt}<e:InitialTerminationTime>PT{life}S'
            '</e:InitialTerminationTime></e:CreatePullPointSubscription>')


def create(life=60, **kw):
    root = success(EVENTS, create_op(life, **kw))
    return urlsplit(root.findtext('.//w:Address', namespaces=NS)).path


def pull_op(seconds=0, limit=8):
    return f'<e:PullMessages><e:Timeout>PT{seconds}S</e:Timeout><e:MessageLimit>{limit}</e:MessageLimit></e:PullMessages>'


def messages(root, want='cell'):
    """(operation, value) of each message of the one topic wanted, or (topic, operation, value) with want=None."""
    events = []
    for item in root.findall('.//b:NotificationMessage', NS):
        topic, data, source = SOURCES[item.findtext('b:Topic', namespaces=NS)]
        m = item.find('b:Message/tt:Message', NS)
        time.strptime(m.attrib['UtcTime'], '%Y-%m-%dT%H:%M:%SZ')
        assert {it.attrib['Name']: it.attrib['Value'] for it in m.findall('tt:Source/tt:SimpleItem', NS)} == source
        value = m.find('tt:Data/tt:SimpleItem', NS)
        assert value.get('Name') == data and want in (None, topic)
        events.append((m.attrib['PropertyOperation'], value.get('Value')) if want else (topic, m.attrib['PropertyOperation'], value.get('Value')))
    return events


def eventually(test):
    deadline = time.monotonic() + 2
    while not test():
        assert time.monotonic() < deadline
        time.sleep(0.02)


@contextmanager
def process(args, **kw):
    p = subprocess.Popen(args, **kw)
    try: yield p
    finally:
        if p.poll() is None: p.terminate()
        p.wait(timeout=4)


def history_fixture(count, generation):
    events = [(0, 0)] * 16
    for i in range(count):
        events[i % 16] = (int(time.time()), i % 2)
    raw = struct.pack('=qQ', generation, count) + b''.join(struct.pack('=qi4x', *v) for v in events)
    Path('next').write_bytes(raw)
    os.replace('next', 'history')


def service():
    with socket.socket(socket.AF_UNIX) as http, socket.socket(socket.AF_UNIX) as pub:
        http.bind('http'); http.listen(8)
        pub.bind('pub'); pub.listen(1); pub.settimeout(3)
        Path('credentials').write_text('test:sample-secret\n')
        with process(['./server', str(http.fileno()), 'credentials', 'history'], pass_fds=(http.fileno(),)), \
             process(['./motion', '--file', 'flag', '--socket', 'pub', '--feed', 'history']):
            sender, _ = pub.accept()
            with sender:
                assert sender.recv(8) == b'\0SP\0\0\x21\0\0'
                sender.sendall(b'\0SP\0\0\x20\0\0')
                caps = success(DEVICE, '<d:GetCapabilities/>')
                check('capabilities advertise PullPoint and the event URL', caps.findtext('.//tt:WSPullPointSupport', namespaces=NS) == 'true'
                      and caps.findtext('.//tt:Events/tt:XAddr', namespaces=NS).endswith(EVENTS))
                services = success(DEVICE, '<d:GetServices/>')
                check('GetServices returns both addresses', [urlsplit(e.text).path for e in services.findall('.//d:XAddr', NS)] == [DEVICE, EVENTS])
                prop = success(EVENTS, '<e:GetEventProperties/>')
                check('motion topic is a boolean property', prop.find('.//t:TopicSet/topic:RuleEngine/CellMotionDetector/Motion/tt:MessageDescription', NS).get('IsProperty') == 'true'
                      and prop.find('.//tt:Data/tt:SimpleItemDescription', NS).get('Type') == 'xs:boolean')
                alarm = prop.find('.//t:TopicSet/topic:VideoSource/MotionAlarm/tt:MessageDescription', NS)
                check('MotionAlarm is advertised too, a boolean State of a video source', alarm.get('IsProperty') == 'true'
                      and [(e.get('Name'), e.get('Type')) for e in alarm.iter('{%s}SimpleItemDescription' % NS['tt'])] ==
                      [('Source', 'tt:ReferenceToken'), ('State', 'xs:boolean')])
                for kw in [dict(password=None), dict(password='incorrect'), dict(age=-180), dict(age=180)]:
                    check('authentication refuses missing, wrong or stale credentials', call(DEVICE, '<d:GetServices/>', **kw)[0] == 401)
                wire = packet(DEVICE, '<d:GetServices/>')
                check('a captured token is usable once', receive(send(wire))[0] == 200 and receive(send(wire))[0] == 401)
                check('a wrong security namespace is refused', receive(send(packet(DEVICE, '<d:GetServices/>').replace(b'secext-', b'seczzz-')))[0] == 401)
                check('oversize HTTP request refused', receive(send(b'POST / HTTP/1.1\r\nContent-Length: 8192\r\n\r\n'))[0] == 413)
                filt = create_op()
                ref = success(EVENTS, filt).findtext('.//w:Address', namespaces=NS)
                success(urlsplit(ref).path, '<b:Unsubscribe/>')
                check('topic filters accept the advertised property and refuse unknown ones',
                      call(EVENTS, filt.replace('topic:RuleEngine', 'd:RuleEngine'))[0] == 400)
                a = create()
                check('quiet initial state', messages(success(a, pull_op())) == [('Initialized', 'false')])
                pending = send(packet(a, pull_op(3)))
                sender.sendall(test_motion.motion())
                check('pending pull wakes on motion', messages(receive(pending)[1]) == [('Changed', 'true')])
                b = create()
                check('second subscriber initializes during motion', messages(success(b, pull_op())) == [('Initialized', 'true')])
                time.sleep(4.05)
                check('SD clears in three seconds and ONVIF bridges a four-second gap', not Path('flag').exists() and not messages(success(a, pull_op())))
                sender.sendall(test_motion.motion())
                eventually(Path('flag').exists)
                check('repeat publication produces no duplicate', not messages(success(a, pull_op())))
                with send(packet(a, pull_op(8))) as sock:
                    sock.settimeout(10)
                    clear = receive(sock)[1]
                check('clear after independent six-second hold', messages(clear) == [('Changed', 'false')])
                sender.sendall(test_motion.motion())
                eventually(Path('flag').exists)
            eventually(lambda: not Path('flag').exists())
            check('disconnect clears state; stalled subscriber keeps transitions', messages(success(b, pull_op())) ==
                  [('Changed', 'false'), ('Changed', 'true'), ('Changed', 'false')])
            peer, _ = pub.accept()
            with peer:
                peer.recv(8); peer.sendall(b'\0SP\0\0\x20\0\0' + test_motion.motion())
                eventually(Path('flag').exists)
                check('reconnected publisher continues in order', messages(success(a, pull_op())) ==
                      [('Changed', 'true'), ('Changed', 'false'), ('Changed', 'true')])
                success(a, '<e:SetSynchronizationPoint/>')
                check('synchronization reports current state', messages(success(a, pull_op())) == [('Initialized', 'true')])
            eventually(lambda: not Path('flag').exists())
            history_fixture(1, 123)
            check('publisher generation change reinitializes', messages(success(a, pull_op())) == [('Initialized', 'false')])
            for i in range(2, 22):
                history_fixture(i, 123)
                assert messages(success(a, pull_op(limit=1))) == [('Changed', 'true' if i % 2 == 0 else 'false')]
            check('independent overflow reinitializes only the stalled client', messages(success(b, pull_op())) == [('Initialized', 'false')])
            start = time.monotonic()
            slow = send(packet(a, pull_op(1)))
            with send(b'POST ') as partial:
                success(DEVICE, '<d:GetServices/>')
                check('partial HTTP and waiting subscriber leave other clients responsive', time.monotonic() - start < 0.8)
            check('empty pull honors timeout', not messages(receive(slow)[1]) and time.monotonic() - start >= 0.9)
            c, d = create(1), create(1)
            check('fixed subscriber limit', call(EVENTS, '<e:CreatePullPointSubscription/>')[0] == 503)
            success(d, '<b:Renew><b:TerminationTime>PT3S</b:TerminationTime></b:Renew>')
            time.sleep(1.1)
            check('expired subscription faults and renewed subscription survives', call(c, pull_op())[0] == 400
                  and messages(success(d, pull_op())) == [('Initialized', 'false')])
            success(d, '<b:Unsubscribe/>')
            check('unsubscribe invalidates its endpoint', call(d, pull_op())[0] == 400)
            alarm, both = create(topic=ALARM), create(topic=None)
            check('a MotionAlarm subscriber gets State from the video source', messages(success(alarm, pull_op()), 'alarm') == [('Initialized', 'false')])
            check('an unfiltered subscriber gets both topics for one state', messages(success(both, pull_op()), None) ==
                  [('cell', 'Initialized', 'false'), ('alarm', 'Initialized', 'false')])
            history_fixture(22, 123)
            check('a transition reaches the MotionAlarm subscriber once', messages(success(alarm, pull_op()), 'alarm') == [('Changed', 'true')]
                  and not messages(success(alarm, pull_op()), 'alarm'))
            check('a message limit of one splits an event across pulls without loss',
                  [messages(success(both, pull_op(limit=1)), None) for _ in range(3)] ==
                  [[('cell', 'Changed', 'true')], [('alarm', 'Changed', 'true')], []])
            success(alarm, '<b:Unsubscribe/>'); success(both, '<b:Unsubscribe/>')
            pair = create(topic=f'{CELL}|{ALARM}')
            check('the set dialect names both topics', [m[0] for m in messages(success(pair, pull_op()), None)] == ['cell', 'alarm'])
            success(pair, '<b:Unsubscribe/>')
            check('other filters are refused', all(call(EVENTS, create_op(**kw))[0] == 400 for kw in [
                dict(topic=f'{CELL}|{ALARM}', dialect='http://docs.oasis-open.org/wsn/t-1/TopicExpression/Concrete'),
                dict(topic='topic:VideoSource/Other'), dict(topic=f'{ALARM}|'), dict(topic=''), dict(topic=ALARM.replace('topic:', 'd:'))]))
            Path('credentials').write_text('test:replacement\n')
            check('rotation takes effect on the next request', call(a, pull_op())[0] == 401 and call(a, pull_op(), password='replacement')[0] == 200)
            Path('credentials').unlink()
            check('credential removal fails closed', call(a, pull_op(), password='replacement')[0] == 401)


def cli():
    import test_e30ctl as fixture
    t, card = fixture.card()
    fixture.image_layout(t)
    def run(*args):
        return fixture.run(t, card, 'onvif', 'e30', *args)
    check('older image refused', run('on', '--apply').returncode == 1 and not (t / 'data').exists())
    prog = t / 'sys/bin/e30_onvif'
    prog.parent.mkdir(); prog.touch(); prog.chmod(0o700)
    check('status defaults off', json.loads(run('--json').stdout)['saved'] == 'off')
    (card / 'settings').write_text('future=keep\nhomekit=stock')
    check('preview leaves state untouched', '--apply' in run('on').stdout and not (t / 'data').exists())
    settings = t / 'data/settings'
    check('apply preserves unrelated settings and requests reboot', 'reboot' in run('on', '--apply').stdout and
          settings.read_text() == 'future=keep\nhomekit=stock\nonvif=on\n')
    check('repeat apply is a no-op', 'already' in run('on', '--apply').stdout and json.loads(run('--json').stdout)['saved'] == 'on')
    check('off removes prior preference and saves once', run('off', '--apply').returncode == 0 and
          settings.read_text() == 'future=keep\nhomekit=stock\nonvif=off\n')
    (t / 'data/rtsp-credentials').unlink()
    check('enable requires credentials', run('on', '--apply').returncode == 1 and settings.read_text().endswith('onvif=off\n'))


def boot(folder):
    base = 'patch=off\nuhd=off\naudio=off\nrtsp=off\n'
    mkdtemp = tempfile.mkdtemp
    with patch.object(tempfile, 'mkdtemp', lambda **kw: mkdtemp(**{**kw, 'dir': folder})):
        for on, events, rec, card, creds in [(False, False, False, False, True), (True, False, False, False, True),
                                              (True, True, True, False, True), (True, False, True, False, True),
                                              (True, False, False, True, False)]:
            settings = base + f'events={"on" if events else "off"}\nrec={"on" if rec else "off"}\n'
            if on: settings += 'onvif=on\n'
            _, _, log, calls, status = test_start.run(settings=settings, card=card, credentials=creds)
            assert status.startswith('confirmed'), status
            assert ('ONVIF unavailable' in status) == (on and creds)
            launched = [c for c in calls if c.startswith('events ')]
            assert len(launched) == int(events or (on and creds))
            assert (' motion' in log.split('sequence:')[-1].splitlines()[0]) == (on and creds and not events)
            assert any(c.startswith('rec ') for c in calls) == rec
            check(f'boot onvif={on} events={events} rec={rec} card={card} credentials={creds}', True)


def launcher(folder):
    src = folder / 'programs'
    src.mkdir()
    fake = 'echo "${0##*/} $*" >> "$CALLS"\nexec sleep 30\n'
    test_start.script(src / 'e30_rec', fake)
    test_start.script(src / 'e30_motion', fake)
    test_start.script(src / 'ip', 'echo "inet 10.0.22.7/24"')
    test_start.script(src / 'pidof', 'echo 42')
    (folder / '42').mkdir()
    (folder / '42/maps').write_text('123 SYSV5555888f rw\n')
    for mode, on, card in [('motion', True, False), ('events', False, True), ('events', True, True)]:
        with tempfile.TemporaryDirectory(dir=folder) as temp:
            ram = Path(temp)
            calls = ram / 'calls'
            run = ram / 'run'
            mounts = ram / 'mounts'
            mounts.write_text('/dev/card /media/mmcblk0p1 ext4 rw\n' if card else '')
            env = dict(os.environ, E30_PATH=f'{src}:/usr/bin:/bin', E30_RAM=temp, E30_EVENTS_RUN=str(run),
                       E30_STATE=temp, E30_PROC=str(folder), E30_MOUNTS=str(mounts),
                       CALLS=str(calls), E30_STARTED='onvif' if on else '', E30_EVENT_MODE=mode)
            cmd = ['sh', ROOT / 'image/rec/start-events.sh', src, ram / 'settings']
            p = subprocess.Popen(cmd, env=env, start_new_session=True)
            try:
                want = 1 + on + (mode == 'events')
                eventually(lambda: calls.exists() and len(calls.read_text().splitlines()) == want)
                subprocess.run(cmd, env=env, check=True, timeout=1)
                lines = calls.read_text().splitlines()
                listener = [line for line in lines if line.startswith('e30_motion ')]
                assert len(listener) == 1 and ('--feed ' in listener[0]) == on
                assert len([line for line in lines if line.startswith('e30_onvif --onvif 10.0.22.7 ')]) == int(on)
                assert len([line for line in lines if line.startswith('e30_rec ')]) == int(mode == 'events')
                check(f'launcher starts one listener, mode={mode}, onvif={on}, mounted={card}', True)
            finally:
                os.killpg(p.pid, signal.SIGTERM)
                p.wait(timeout=2)


def main():
    scratch = ROOT / 'local/cx-tmp'
    scratch.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=scratch) as work:
        prior = Path.cwd()
        try:
            os.chdir(work)
            tempfile.tempdir = work
            for name, source in [('server', 'test_onvif_server.c'), ('motion', 'e30_motion.c')]:
                subprocess.run(['nice', '-n', '19', 'cc', '-Os', '-Wall', '-Wextra', '-Werror', '-o', name, ROOT/'rtsp'/source], check=True)
            cli()
            boot(work)
            launcher(Path(work))
            service()
        finally:
            os.chdir(prior)


if __name__ == '__main__': main()
