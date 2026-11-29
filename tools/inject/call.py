"""Make the running baize_eufy call one of its own functions once (RAM only).

    call.py OUTDIR FN A0 A1 A2 [BUFHEX]    writes OUTDIR/{stub,params,hook,unhook,zero}.bin

A stub in unused memory after .bss (0xb72d80) is called from the periodic log
call in video_main_callback (0x45f364). It runs FN(A0, A1, A2) once and then
carries on to the logger. BUFHEX is placed at 0xb72e60; pass that address as an
argument to hand the function a structure. call.sh on the camera installs it.
"""
import struct, sys
out, fn, a0, a1, a2 = sys.argv[1].rstrip('/') + '/', *(int(x, 0) for x in sys.argv[2:6])
buf = bytes.fromhex(sys.argv[6]) if len(sys.argv) > 6 else b''
stub = [0x27bdffd0, 0xafbf002c, 0xafa40028, 0xafa50024, 0xafa60020, 0xafa7001c,   # save ra, a0-a3
        0x3c0800b7, 0x8d092e04, 0x15200008, 0,                                     # skip if the flag is set
        0x24090001, 0xad092e04,                                                    # set the flag
        0x8d042e44, 0x8d052e48, 0x8d192e40, 0x0320f809, 0x8d062e4c,               # FN(A0, A1, A2)
        0x8fbf002c, 0x8fa40028, 0x8fa50024, 0x8fa60020, 0x8fa7001c, 0x08266af8, 0x27bd0030]  # restore; j logger
params = struct.pack('<4I', fn, a0 & 0xffffffff, a1 & 0xffffffff, a2 & 0xffffffff) + bytes(16) + buf
params += bytes(-len(params) % 4)
for name, data in (('stub.bin', struct.pack('<%dI' % len(stub), *stub)), ('params.bin', params),
                   ('hook.bin', struct.pack('<I', 0x0c2dcb60)), ('unhook.bin', struct.pack('<I', 0x0c266af8)),
                   ('zero.bin', bytes(4))):
    open(out + name, 'wb').write(data)
