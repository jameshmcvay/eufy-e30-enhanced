"""An independent SFrame for checking sframe.c: Python's hashlib and hmac, and AES-CTR from the
openssl command, written from RFC 9605 and the description of Apple's per-stream step (HKDF-SHA512
of the group key, the SSRC as salt, "SFrame 1.0 RTP Stream"), not from sframe.c.

    python3 -I hksv3/sframe_ref.py GROUP_HEX SSRC KID CTR SUITE PT_HEX
prints base, key, salt and the SFrame as hex, one per line.
"""
import hashlib, hmac, subprocess, sys

SUITES = {1: (16, 'sha256', 10), 2: (16, 'sha256', 8), 3: (16, 'sha256', 4),
          6: (32, 'sha512', 10), 7: (32, 'sha512', 8), 8: (32, 'sha512', 4)}

def hkdf(hash_name, ikm, salt, info, length):
    h = getattr(hashlib, hash_name)
    prk = hmac.new(salt or bytes(h().digest_size), ikm, h).digest()
    out, t, i = b'', b'', 1
    while len(out) < length:
        t = hmac.new(prk, t + info + bytes([i]), h).digest(); out += t; i += 1
    return out[:length]

def min_bytes(v):
    n = 1
    while n < 8 and v >> (8 * n): n += 1
    return v.to_bytes(n, 'big')

def header(kid, ctr):
    first, rest = 0, b''
    if kid <= 7: first |= kid << 4
    else: b = min_bytes(kid); first |= 0x80 | (len(b) - 1) << 4; rest += b
    if ctr <= 7: first |= ctr
    else: b = min_bytes(ctr); first |= 0x08 | (len(b) - 1); rest += b
    return bytes([first]) + rest

def aes_ctr(key, block, data):
    return subprocess.run(['openssl', 'enc', f'-aes-{len(key) * 8}-ctr', '-K', key.hex(), '-iv', block.hex(), '-nosalt'],
                          input=data, capture_output=True, check=True).stdout

def main():
    group, ssrc, kid, ctr, suite, pt = bytes.fromhex(sys.argv[1]), int(sys.argv[2], 0), int(sys.argv[3], 0), int(sys.argv[4], 0), int(sys.argv[5], 0), bytes.fromhex(sys.argv[6])
    nka, hash_name, nt = SUITES[suite]
    nh = hashlib.new(hash_name).digest_size
    base = hkdf('sha512', group, ssrc.to_bytes(4, 'big'), b'SFrame 1.0 RTP Stream', 64)
    suffix = kid.to_bytes(8, 'big') + suite.to_bytes(2, 'big')
    key = hkdf(hash_name, base, b'', b'SFrame 1.0 Secret key ' + suffix, nka + nh)
    salt = hkdf(hash_name, base, b'', b'SFrame 1.0 Secret salt ' + suffix, 12)
    nonce = bytes(a ^ b for a, b in zip(salt, ctr.to_bytes(12, 'big')))
    hdr = header(kid, ctr)
    ct = aes_ctr(key[:nka], nonce + bytes(4), pt)
    lens = len(hdr).to_bytes(8, 'big') + len(ct).to_bytes(8, 'big') + nt.to_bytes(8, 'big')
    tag = hmac.new(key[nka:], lens + nonce + hdr + ct, getattr(hashlib, hash_name)).digest()[:nt]
    print(base.hex()); print(key.hex()); print(salt.hex()); print((hdr + ct + tag).hex())

if __name__ == '__main__':
    main()
