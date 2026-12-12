#!/usr/bin/env python3
"""The camera's busybox has no cut, head, uniq, tee or expr. Every script that runs there must do without them.
The Mac has them all, so the other tests cannot notice; this reads the scripts instead."""
import re, sys
from pathlib import Path

REPO = Path(__file__).resolve().parent.parent
MISSING = ('cut', 'head', 'uniq', 'tee', 'expr')
USE = re.compile(r'(?:^|[;&|(`]|\$\(|\b(?:then|do|else|elif|if|while|until)\b)\s*(' + '|'.join(MISSING) + r')(?=\s|$|[;|)&])')


def camera_scripts():
    for p in sorted((REPO / 'image').rglob('*.sh')): yield p
    yield REPO / 'sdcard/tcpdump'
    yield REPO / 'tools/flash_appfs.sh'


def uses(path):
    text = path.read_text(errors='replace')
    if path.name == 'flash_appfs.sh': text = text.split('\nfi\n', 1)[1]      # the Mac's half comes first
    for n, line in enumerate(text.splitlines(), 1):
        code = re.sub(r'(^|\s)#.*', '', line)
        for m in USE.finditer(code): yield n, m.group(1)


failed = 0
def check(name, ok):
    global failed
    print(('PASS ' if ok else 'FAIL ') + name); failed += not ok


check('the pattern finds a use it should', [m.group(1) for m in USE.finditer('x=$(md5sum f | cut -c1-32); head -n 1 y')] == ['cut', 'head'])
check('...and not a word in a sentence', not list(USE.finditer('echo "the ring head moved"')))
for p in camera_scripts():
    found = list(uses(p))
    check(f'{p.relative_to(REPO)} uses none of {", ".join(MISSING)}' + (f': {found}' if found else ''), not found)
print('ALL PASS' if not failed else f'{failed} failed'); sys.exit(1 if failed else 0)
