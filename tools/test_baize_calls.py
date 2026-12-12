"""Offline status reads against a sparse stand-in for Baize memory."""
import os
from pathlib import Path
import tempfile
import threading
import time
from types import SimpleNamespace
from unittest.mock import patch

import e30ctl as ctl


def check_switch(tmp, proc):
    args = SimpleNamespace(camera='fixture', command='motion', action='off', apply=False, json=False)
    endpoint = Path(tmp) / 'hk3/motion-17'
    endpoint.mkdir(parents=True)
    slot = endpoint / 'slot'
    maps = proc / 'maps'
    maps.write_text('/system/bin/homekit\n')
    os.environ['E30CTL_TMP'] = tmp

    def refused(call, text):
        try:
            call()
        except ctl.Stop as exc:
            assert text in str(exc), exc
        else:
            raise AssertionError('request should be refused')

    refused(lambda: ctl.motion({}, args), 'homekit fixture 4k --apply')
    assert not slot.exists()
    maps.write_text('/run/e30-hk3/hk3.so\n')
    assert '--apply' in ctl.motion({}, args) and not slot.exists()
    print('PASS stock refusal and 4K preview leave the mailbox empty')

    def switch(action, outcome):
        args.action, args.apply = action, True
        calls = []
        with (proc / 'mem').open('r+b') as mem:                      # each case starts from the other value
            mem.seek(0x9cc837)
            mem.write(bytes([int(action != 'on')]))

        def consume():
            for _ in range(500):
                if (slot / 'request').exists(): break
                time.sleep(.005)
            req = slot / 'request'
            request, value = req.read_text().split()
            req.unlink()
            calls.append(value)
            if outcome == 'slow': time.sleep(6)                      # taken, with the reply after the Mac's first five seconds
            if outcome in ('ok', 'slow', 'lost', 'stale', 'error'):
                with (proc / 'mem').open('r+b') as mem:
                    mem.seek(0x9cc837)
                    mem.write(bytes([int(value)]))
            if outcome != 'lost':
                (slot / 'reply').write_text(f'{"old" if outcome == "stale" else request} '
                                           f'{int(outcome == "error")}\n')

        worker = threading.Thread(target=consume)
        worker.start()
        if outcome in ('ok', 'slow'):
            assert f"motion is now {action}" in ctl.motion({}, args)
            assert not slot.exists()
        else:
            refused(lambda: ctl.motion({}, args), 'No retry was sent')
            refused(lambda: ctl.motion({}, args), 'unresolved')
            if (slot / 'reply').exists(): (slot / 'reply').unlink()
            slot.rmdir()
        worker.join()
        assert calls == [str(int(action == 'on'))]

    switch('off', 'ok')
    assert 'already' in ctl.motion({}, args) and not slot.exists()
    for failure in ('stale', 'error', 'mismatch', 'lost'):
        switch('on', failure)
    print('PASS matching reply and policy required, uncertain requests stay locked')
    switch('off', 'slow'); switch('on', 'ok')
    print('PASS a request taken at the last moment is waited for, not left locked')
    # A request left under an earlier homekit's mailbox blocks a new one under this homekit's.
    earlier = Path(tmp) / 'hk3/motion-4/slot'; earlier.mkdir(parents=True)
    with (proc / 'mem').open('r+b') as mem:
        mem.seek(0x9cc837); mem.write(b'\x01')
    args.action, args.apply = 'off', True
    refused(lambda: ctl.motion({}, args), 'unresolved')
    assert not slot.exists()
    earlier.rmdir(); earlier.parent.rmdir()
    print('PASS a request left under an earlier homekit blocks another')
    refused(lambda: ctl.motion({}, args), 'withdrawn: nothing was sent')          # no worker: five seconds, then the request is taken back
    assert not slot.exists()
    print('PASS a request the camera never takes is withdrawn and leaves no lock')
    # Setup must never save a boot setting named motion.
    setup = SimpleNamespace(camera='fixture', choices=['motion=off'], non_interactive=True, apply=True)
    probe = ctl.SETUP_FEATURES['motion'][2]
    assert ctl.remote({}, 'if ' + probe + '; then echo yes; fi').strip() == 'yes'
    with patch.object(ctl, 'remote', side_effect=['motion\n', '']), patch.object(ctl, 'setup_running', return_value={}), \
         patch.object(ctl, 'baize_status', return_value={'policy': 'on'}), \
         patch.object(ctl, 'motion', side_effect=['preview', 'applied']) as run, patch.object(ctl, 'setup_save') as save:
        assert ctl.setup({}, setup) == 'applied' and run.call_count == 2
        save.assert_not_called()
    print('PASS setup dispatches the vendor setting separately')


def check():
    root = Path(__file__).resolve().parents[1] / 'local/cx-tmp'
    root.mkdir(exist_ok=True, parents=True)
    with tempfile.TemporaryDirectory(dir=root) as tmp:
        proc = Path(tmp) / '17'
        proc.mkdir()
        (proc / 'exe').write_text('fixture')
        for name, body in [('pidof', 'echo 17'), ('md5sum', 'echo "$FIXTURE_HASH  exe"')]:
            path = Path(tmp) / name
            path.write_text('#!/bin/sh\n' + body + '\n')
            path.chmod(0o755)
        env = dict(PATH=tmp + ':' + os.environ['PATH'], E30CTL_LOCAL='1',
                   E30CTL_PROC=tmp, FIXTURE_HASH='76e4da8eab9d91a55aae1221a90f668e')
        with patch.dict(os.environ, env):
            args = SimpleNamespace(camera='fixture', command='motion', json=True)
            with (proc / 'mem').open('wb') as mem:
                mem.seek(0x9cc837)
                mem.write(b'\x01')
            assert ctl.baize_status({}, args) == dict(camera='fixture', policy='on')
            assert not args.failed
            print('PASS the motion policy is read from the app')
            check_switch(tmp, proc)
            with (proc / 'mem').open('r+b') as mem:
                mem.truncate(0x9cc837)
            assert ctl.baize_status({}, args)['policy'] == 'unknown' and args.failed
            print('PASS short read is unknown')
            os.environ['FIXTURE_HASH'] = 'other'
            try:
                ctl.baize_status({}, args)
            except ctl.Stop as error:
                assert 'Unsupported Baize build' in str(error)
            else:
                raise AssertionError('unsupported executable accepted')
            print('PASS refuses other build')


if __name__ == '__main__':
    check()
