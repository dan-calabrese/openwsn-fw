# Wildfire Sensor Mesh — Setup Guide

OpenWSN firmware for the **Seeed Studio XIAO nRF52840** with a **Bosch BME688**
environmental sensor, forming a 6TiSCH wireless mesh.

One board is the **root node**, wired to a laptop over serial. Every other board
is a **sensor node**: it joins the mesh, reads its BME688, and sends the readings
hop-by-hop to the root. The laptop runs OpenVisualizer, which manages the mesh
and exposes the data.

```
[BME688]--I2C--[XIAO sensor node]  ))) radio (((  [XIAO root node]--UART--[Pico]--USB--[Laptop]
[BME688]--I2C--[XIAO sensor node]  ))) radio (((
```

The radio is IEEE 802.15.4-2015 TSCH at 20 ms slots. Nodes find the root on
their own — there is nothing to configure per node.

---

## 1. Hardware

Per **sensor node**:

| Item | Notes |
|---|---|
| Seeed Studio XIAO nRF52840 | The plain or Sense variant both work |
| BME688 breakout | I²C. Must have pull-up resistors on SDA/SCL (most breakouts do) |
| 4 jumper wires | 3V3, GND, SDA, SCL |

For the **root node**, the same XIAO plus:

| Item | Notes |
|---|---|
| Raspberry Pi Pico | Running the **debugprobe** firmware — acts as both SWD programmer and USB-serial bridge |
| 5 jumper wires | SWDIO, SWCLK, GND for flashing; two more for the UART |

One Pico can flash every board; only the root needs it permanently attached.

---

## 2. Wiring

### BME688 to XIAO (every sensor node)

| BME688 | XIAO | nRF52840 pin |
|---|---|---|
| VIN / VCC | 3V3 | — |
| GND | GND | — |
| SDA | **D4** | P0.04 |
| SCL | **D5** | P0.05 |

The firmware expects the sensor at I²C address **0x77**. Some breakouts strap it
to 0x76 — change `BME688_I2C_ADDR` in `openapps/uinject/uinject.c` if yours does.

### Pico to XIAO — serial (root node only)

| Pico | XIAO |
|---|---|
| UART TX | **D7** (P1.12, XIAO RX) |
| UART RX | **D6** (P1.11, XIAO TX) |
| GND | GND |

Cross TX and RX. Getting this backwards is the most common reason the root
appears dead.

### Pico to XIAO — SWD (flashing any board)

| Pico | XIAO |
|---|---|
| SWDIO | SWDIO pad |
| SWCLK | SWCLK pad |
| GND | GND |

The XIAO must have its own power (USB-C) while being flashed.

---

## 3. Laptop software

Tested on Windows with Python 3.

```
pip install openvisualizer pyserial
```

Also install:

* **SEGGER Embedded Studio for ARM** — builds the firmware
* **OpenOCD** — flashes the boards over SWD

Both are free. OpenOCD must be on your `PATH`, or call it by full path.

### One required patch to OpenVisualizer

OpenVisualizer assumes every status frame carries 8 bytes of duty-cycle
counters. These boards send shorter frames, so `struct.unpack` raises and the
frame is dropped — the symptom is a mote that connects but shows no data.

Find `parserdata.py` inside your OpenVisualizer install:

```
python -c "import openvisualizer, os; print(os.path.dirname(openvisualizer.__file__))"
```

It is at `motehandler/moteconnector/openparser/parserdata.py`. Find this block:

```python
                num_ticks_on = struct.unpack('<I', bytes(data[offset:offset+4]))[0]
                offset += 4

                num_ticks_in_total = struct.unpack('<I', bytes(data[offset:offset+4]))[0]
                offset += 4

                pkt_info['dutyCycle'] = float(num_ticks_on) / float(num_ticks_in_total)
```

and replace it with:

```python
                if len(data) >= offset + 8:
                    num_ticks_on = struct.unpack('<I', bytes(data[offset:offset+4]))[0]
                    offset += 4

                    num_ticks_in_total = struct.unpack('<I', bytes(data[offset:offset+4]))[0]
                    offset += 4

                    pkt_info['dutyCycle'] = float(num_ticks_on) / float(num_ticks_in_total) if num_ticks_in_total else 0.0
                else:
                    pkt_info['dutyCycle'] = 0.0
```

The second change guards against a divide-by-zero on a node's first report.

---

## 4. Build the firmware

Open `projects/nrf52840_dk/nrf52840_dk.emProject` in SEGGER Embedded Studio and
choose **Build → Rebuild**.

The output lands at:

```
projects/nrf52840_dk/Output/Debug/Exe/03oos_openwsn.hex
```

The same image runs on the root and on sensor nodes. Nothing is configured at
build time — a board becomes the root at runtime.

---

## 5. Flash a board

Wire SWD, power the XIAO, then:

```
openocd -f interface/cmsis-dap.cfg -c "transport select swd" -c "adapter speed 1000" -f target/nordic/nrf52.cfg -c "program <full/path/to>/03oos_openwsn.hex verify reset exit"
```

Use forward slashes in the path — OpenOCD parses it as Tcl.

Look for `** Verified OK **`. If you get `Error connecting DP: cannot read IDR`,
press reset on the XIAO and run it again, or connect while holding reset:

```
openocd -f interface/cmsis-dap.cfg -c "transport select swd" -c "adapter speed 100" -c "reset_config srst_only srst_nogate connect_assert_srst" -f target/nordic/nrf52.cfg -c "program <full/path/to>/03oos_openwsn.hex verify reset exit"
```

Repeat for every board.

---

## 6. Run the network

Plug the Pico into the laptop and find its COM port in Device Manager (or
`ls /dev/serial/by-id/` on Linux — use that path rather than `ttyACM0`, which
changes between reboots).

Start the server and mark the attached board as root in one command:

```
openv-server --fw-path <path/to/this/repo> -r COM11 hardware -p COM11
```

You want to see:

```
SUCCESS Discovered serial-port(s): ['COM11']
INFO registering DAGroot 7b-38-3f-9a-37-5d-39-c9
```

A single `[IEEE802154E] wrong state 1 in startSlot` line just before that is
normal — it is the TSCH state machine reacting to the root flag being set.

Now power the sensor nodes. Joining takes anywhere from 30 seconds to several
minutes, depending on when each node catches a beacon.

### Check who has joined

In a second terminal:

```
openv-client network motes
openv-client view neighbors
openv-client view motestatus
openv-client view schedule
```

`neighbors` is the quickest confirmation that a node is on the mesh.
`schedule` shows which TSCH cells it was allocated.

**Do not power-cycle the root node.** The DAGroot flag lives in its RAM. Pulling
power clears it and every node has to rejoin.

---

## 7. Read the sensor data

Each sensor node sends a 14-byte payload every 10 seconds (set by
`UINJECT_PERIOD_MS` in `openapps/uinject/uinject.h`):

| Field | Type | Scaling |
|---|---|---|
| Temperature | `int16` | value / 100 → °C |
| Pressure | `uint32` | Pa |
| Humidity | `uint32` | value / 1000 → %RH |
| Gas resistance | `uint32` | Ω |

followed by the 2-byte sender address.

`watch_bme.py` in this repo decodes them straight off the serial port:

```
python watch_bme.py
```

**Stop `openv-server` first.** Only one process can hold the serial port, and
the second one fails with `PermissionError(13, 'Access is denied.')` on Windows.
Stopping the server does not disturb the mesh — OpenVisualizer only reads the
port, it is not in the data path, and the nodes stay joined.

---

## 8. Troubleshooting

| Symptom | Cause |
|---|---|
| `cannot read IDR` when flashing | Target unpowered, SWD wires loose or swapped, or the chip is asleep. Reset the XIAO, or connect under reset |
| `unable to find a matching CMSIS-DAP device` | Something else holds the probe. Close OpenOCD, stop any SES debug session |
| `Discovered serial-port(s): []` | Wrong port, or a typo in the `-p` argument |
| Mote connects but shows no data | The `parserdata.py` patch in section 3 is missing |
| `PermissionError(13)` on the COM port | `openv-server` still has it. Kill it by name — it installs as its own executable, so killing only `python` misses it |
| Node never joins | Out of radio range, or the root lost its DAGroot flag after a power cycle |
| A node that was unplugged still appears | OpenVisualizer caches motes it has seen. Restart the server |
| Sensor reads all zeros | BME688 at the wrong I²C address, or SDA/SCL swapped. Check `BME688_I2C_ADDR` |

---

## 9. What was changed from upstream OpenWSN

| File | Change |
|---|---|
| `bsp/boards/nrf52840_dk/i2c.c` | TWIM0 driver targeting the XIAO's D4/D5 pins at 400 kHz |
| `drivers/bme68x/` | Bosch's BME68x reference driver, unmodified |
| `openapps/uinject/uinject.c` | Reads the BME688 and sends the 14-byte payload instead of a counter |
| `openapps/openapps.c` | `adcread_init()` disabled — it conflicts with the sensor app |
| `projects/nrf52840_dk/` | SEGGER project and flash placement updated for the XIAO |

The board support package is named `nrf52840_dk` for the Nordic development kit,
but the pin assignments in it target the XIAO.
