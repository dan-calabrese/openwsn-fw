# mqtt_bridge.py
# Reads BME688 values arriving over the OpenWSN mesh at the DAGroot's serial
# port, prints them, and republishes each reading to an MQTT broker.
# Run with openv-server stopped.

import json
import struct
import time

import serial
import paho.mqtt.client as mqtt

# ---------------------------------------------------------------- settings
PORT, BAUD = 'COM11', 115200
BROKER, MQTT_PORT = 'argus.paris.inria.fr', 1883
TOPIC_BASE = 'villanova/wildfire/node'
MARK = b'uinject'
DEBUG = True                            # True = also print the raw 14 payload bytes

# ---------------------------------------------------------------- mqtt
try:
    mq = mqtt.Client(mqtt.CallbackAPIVersion.VERSION2)   # paho-mqtt 2.x
except AttributeError:
    mq = mqtt.Client()                                   # paho-mqtt 1.x
mq.connect(BROKER, MQTT_PORT, 60)
mq.loop_start()
print(f'publishing to {BROKER}:{MQTT_PORT} under {TOPIC_BASE}/<node>')


# ---------------------------------------------------------------- framing
def deesc(f):
    out, i = bytearray(), 0
    while i < len(f):
        b = f[i]
        if b == 0x7d and i + 1 < len(f):
            i += 1
            out.append(f[i] ^ 0x20)
        elif b == 0x12 and i + 1 < len(f):
            i += 1
            out.append(f[i] ^ 0x10)
        else:
            out.append(b)
        i += 1
    return bytes(out)


# ---------------------------------------------------------------- main
s = serial.Serial(PORT, BAUD, timeout=0.2, xonxoff=False)
buf = bytearray()
print('BME688 over OpenWSN mesh -> MQTT   (Ctrl+C to stop)\n')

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
            if i < 0:
                continue

            start = i + len(MARK)       # payload begins right after 'uinject'
            if start + 16 > len(d):     # 14 payload bytes + 2 source bytes
                continue

            payload = d[start:start + 14]
            src = d[start + 14:start + 16][::-1].hex()
            ts = time.strftime('%H:%M:%S')

            if DEBUG:
                print(f'   raw {payload.hex()}  src {src}')

            t_raw, press, hum, gas = struct.unpack('<hIII', payload)

            if t_raw == -1 or press == 0xFFFFFFFF:
                print(f'{ts}  node {src}  SENSOR NOT RESPONDING')
                continue
            if t_raw == 0 and press == 0 and hum == 0 and gas == 0:
                print(f'{ts}  node {src}  no sensor data (setup failed or warming up)')
                continue

            temp = t_raw / 100.0        # degC
            pressure = press            # Pa
            humidity = hum / 1000.0     # %RH
            gas_ohm = gas               # ohm

            print(f'{ts}  node {src}   '
                  f'T {temp:6.2f} C   '
                  f'P {pressure / 100.0:8.2f} hPa   '
                  f'RH {humidity:5.2f} %   '
                  f'Gas {gas_ohm} ohm')

            mq.publish(
                f'{TOPIC_BASE}/{src}',
                json.dumps({
                    'node': src,
                    'ts': ts,
                    'temp_c': round(temp, 2),
                    'pressure_pa': pressure,
                    'humidity_pct': round(humidity, 2),
                    'gas_ohm': gas_ohm,
                }),
                retain=True,
            )

except KeyboardInterrupt:
    pass
finally:
    mq.loop_stop()
    s.close()
    print('\nstopped')