# Reads BME688 values arriving over the OpenWSN mesh at the DAGroot's serial port.
# Run with openv-server stopped.

import serial, time

PORT, BAUD = 'COM11', 115200
MARK = b'uinject'

def deesc(f):
    out, i = bytearray(), 0
    while i < len(f):
        b = f[i]
        if b == 0x7d and i + 1 < len(f):
            i += 1; out.append(f[i] ^ 0x20)
        elif b == 0x12 and i + 1 < len(f):
            i += 1; out.append(f[i] ^ 0x10)
        else:
            out.append(b)
        i += 1
    return bytes(out)

s = serial.Serial(PORT, BAUD, timeout=0.2, xonxoff=False)
buf = bytearray()
print('BME688 over OpenWSN mesh -- Ctrl+C to stop\n')
try:
    while True:
        buf += s.read(512)
        clean = bytes(b for b in buf if b not in (0x11, 0x13))
        parts = clean.split(b'\x7e')
        buf = bytearray(parts[-1])
        for p in parts[:-1]:
            if len(p) < 3:
                continue
            d = deesc(p)
            if d[0] != ord('D'):
                continue
            i = d.find(MARK)
            if i < 0 or i + 11 > len(d):
                continue
            raw = d[i+7] | (d[i+8] << 8)
            src = d[i+9:i+11].hex()
            ts  = time.strftime('%H:%M:%S')

            if raw == 0xffff:
                print(f'{ts}  node {src}  SENSOR NOT RESPONDING')
            elif raw == 0:
                print(f'{ts}  node {src}  warming up...')
            else:
                print(f'{ts}  node {src}   T {raw/100:6.2f} C      (raw {raw})')
except KeyboardInterrupt:
    s.close()
