# Wildfire Sensor Mesh — Setup Guide

OpenWSN firmware for the **Seeed Studio XIAO nRF52840** with a **Bosch BME688**
environmental sensor, forming a 6TiSCH wireless mesh.

One board is the **root node**, wired to a host computer over serial. Every
other board is a **sensor node**: it joins the mesh, reads its BME688, and
sends the readings hop-by-hop to the root. The host runs OpenVisualizer, which
manages the mesh, and a bridge that republishes the readings over MQTT so they
can be viewed in a browser.

```
[BME688]--I2C--[XIAO sensor node]  ))) radio (((  [XIAO root node]--UART--[Pico]--USB--[Host]
[BME688]--I2C--[XIAO sensor node]  ))) radio (((                                        |
                                                                            MQTT broker + dashboard
```

The radio is IEEE 802.15.4-2015 TSCH at 20 ms slots. Nodes find the root on
their own — there is nothing to configure per node.

### What is in this guide

| Sections | Covers |
|---|---|
| 1-5 | Hardware, wiring, host software, building and flashing the firmware |
| 6-7 | Running the mesh and reading sensor data on one machine |
| 8-9 | Getting the data off the network: MQTT distribution and the browser dashboard |
| 10 | Running the whole gateway on a Raspberry Pi instead of a laptop |
| 11-12 | Troubleshooting, and what differs from upstream OpenWSN |

Sections 3 through 9 are written for a **Windows laptop**. If the host is a
**Raspberry Pi**, read sections 1, 2, 4 and 5 for the hardware and firmware,
then go to **section 10**, which replaces the host-side instructions end to
end.

### Files in this repository

Everything this guide refers to is in the repository. There is nothing to
download separately.

| Path | What it is |
|---|---|
| `projects/nrf52840_dk/nrf52840_dk.emProject` | SEGGER project — builds the firmware |
| `bsp/boards/nrf52840_dk/` | Board support: I2C, radio, UART, timers for the XIAO |
| `drivers/bme68x/` | Bosch BME68x sensor driver |
| `openapps/uinject/` | The application that reads the sensor and sends the payload |
| `watch_bme.py` | Decodes readings straight off the serial port (section 7) |
| `mqtt/mqtt_bridge.py` | Serial-to-MQTT bridge (sections 8 and 10) |
| `mqtt/mosquitto-laptop.conf` | Broker config for a Windows host |
| `mqtt/mosquitto-pi.conf` | Broker config for a Raspberry Pi host |
| `mqtt/wildfire-dashboard.html` | Browser dashboard (sections 9 and 10) |
| `mqtt/README.md` | Short summary of the host-side files |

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

## 3. Host software (Windows laptop)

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

## 8. Distributing the data over MQTT

Sections 1-7 get readings onto one laptop over one serial port. Windows allows
exactly one process to hold that port, so a second viewer is impossible — this
is why `openv-server` and the decoder script cannot run at the same time.

MQTT solves that by moving distribution above the serial layer. One process
reads the port and republishes each reading; any number of machines subscribe.

### How the pieces fit

```
[XIAO root]--USB--[mqtt_bridge.py] --publish--> argus.paris.inria.fr:1883
                                                         |
                                            local Mosquitto pulls it back "in"
                                                         |
                                             localhost:9001 (websockets)
                                                         |
                                            wildfire-dashboard.html in a browser
```

Two things to understand about this shape:

**Readings are published to INRIA, not to the local broker.** `argus.paris.inria.fr`
is the project's upstream broker. The local Mosquitto then *pulls them back down*
with a bridge connection in the `in` direction. The round trip looks odd but it
means the upstream broker is always the source of truth.

**A browser cannot speak raw MQTT.** It has no way to open a TCP socket to port
1883. That is the entire reason the local broker exists — it offers the same
topics over WebSockets on port 9001, which a browser can use.

### Install

```
pip install paho-mqtt
```

Plus **Mosquitto** from `mosquitto.org` (Windows installer).

### Broker configuration

The broker configuration ships with this repository as
**`mqtt/mosquitto-laptop.conf`**. Its contents:

```
listener 1883 0.0.0.0
protocol mqtt

listener 9001 0.0.0.0
protocol websockets

allow_anonymous true

connection argus-inria
address argus.paris.inria.fr:1883
remote_clientid villanova-dash-danca
topic villanova/wildfire/# in 0
try_private false
cleansession true
```

| Line | Why |
|---|---|
| `listener 1883` | Plain MQTT. Not strictly required, but it is the only way to test with `mosquitto_sub`, which cannot speak WebSockets |
| `listener 9001 ... websockets` | What the dashboard connects to |
| `allow_anonymous true` | No credentials. Fine on a closed lab network, not acceptable for a deployment — a real system needs TLS and authentication |
| `topic ... in 0` | Pull matching topics **down** from INRIA. Nothing is pushed up by the broker; `mqtt_bridge.py` does that directly |
| `remote_clientid` | Must be unique. Two brokers sharing a client ID will disconnect each other in a loop |

### Stop the Mosquitto Windows service first

This is the single most confusing failure in this setup. The installer registers
Mosquitto as a service that starts automatically and binds **1883 on localhost
only**. Start your own broker on top of it and you end up with two brokers: the
service on 1883 and yours on 9001. The bridge publishes into one and the
dashboard subscribes to the other, so everything looks healthy and no data moves.

From an **Administrator** PowerShell:

```powershell
Stop-Service mosquitto
Set-Service mosquitto -StartupType Manual
```

`Access is denied` means the window is not actually elevated — the service runs
as SYSTEM. Check the title bar says `Administrator:`.

Verify both ports belong to one process:

```powershell
Get-NetTCPConnection -LocalPort 1883,9001 -State Listen | Select-Object LocalAddress,LocalPort,OwningProcess
```

Two rows, both `0.0.0.0`, the **same** `OwningProcess`.

### Start the broker

Run from the root of this repository:

```powershell
mosquitto -c mqtt\mosquitto-laptop.conf -v
```

If `mosquitto` is not recognised, it is not on your `PATH`:

```powershell
& "C:\Program Files\mosquitto\mosquitto.exe" -c mqtt\mosquitto-laptop.conf -v
```

Leave the window open. Allow the Windows Firewall prompt if one appears.

### The bridge

`mqtt/mqtt_bridge.py` reads the root's serial port, decodes each 14-byte payload, and
republishes it as JSON. Settings at the top of the file:

```python
PORT, BAUD = 'COM11', 115200
BROKER, MQTT_PORT = 'argus.paris.inria.fr', 1883
TOPIC_BASE = 'villanova/wildfire/node'
```

One topic per node — `villanova/wildfire/node/8425` — carrying:

```json
{"node": "8425", "ts": "16:02:10", "temp_c": 20.5,
 "pressure_pa": 100773, "humidity_pct": 37.93, "gas_ohm": 28800}
```

Published with **retain**, so a dashboard opened later immediately receives the
last reading from every node instead of waiting a full reporting period.

### Run order

Order matters, because the bridge and `openv-server` both want the serial port.

1. Start `openv-server` and wait until the sensor nodes have joined (section 6)
2. **Stop `openv-server`** — Ctrl+C, or:
   ```powershell
   Get-Process python,pythonw,openv-server -ErrorAction SilentlyContinue | Stop-Process -Force
   ```
3. Start the broker, if it is not already running
4. Run the bridge, from the root of this repository:
   ```powershell
   python mqtt\mqtt_bridge.py
   ```
5. Open the dashboard

Leave every board powered throughout. Stopping the server does not disturb the
mesh. **Power-cycling the root does** — that clears the DAGroot flag.

### Check it without the dashboard

```powershell
mosquitto_sub -h localhost -p 1883 -t "villanova/wildfire/#" -v
```

Everything that prints in the first second is retained state; anything after
that is live. This separates "the broker has no data" from "the dashboard is
not displaying it", which is worth knowing before you start editing HTML.

---

## 9. The browser dashboard

`mqtt/wildfire-dashboard.html` is a single self-contained file — no build
step, no web server, no dependencies. Double-click it, or serve the folder if
you want other machines to load it:

```powershell
cd mqtt
python -m http.server 8080
```

Then `http://<laptop-ip>:8080/wildfire-dashboard.html` from any browser on the
network.

### Connecting

Set the broker field, then press **Connect**:

| Where the browser is | What to enter |
|---|---|
| Same laptop as the broker | `localhost:9001` |
| Another machine | `192.168.1.x:9001` — the broker laptop's IPv4 address |

Host and port only. No `http://`, no `ws://`, no trailing slash. The status chip
goes **connecting → live** and nodes appear within a second or two.

It subscribes to `villanova/wildfire/node/+`, matching `TOPIC_BASE` in the
bridge. Override it with `?topic=` in the URL if you ever change that.

### What it shows

* A card per node with its latest temperature, pressure, humidity and gas reading
* Four charts — pin specific nodes, or let it plot all of them
* A sortable, searchable table that stays usable with hundreds of nodes
* Export to CSV, JSON or TXT
* Pause, to freeze the view while reading a value
* Four themes, including a Villanova palette

A node that stops reporting keeps its last card, with a timestamp that stops
advancing. Compare timestamps across cards to spot a node that has dropped out —
that is usually the first sign of trouble.

### Nodes that will not go away

Retained messages are permanent until explicitly deleted. A node you unplugged
weeks ago still has its last reading sitting on the broker, and every dashboard
that connects gets it. Refreshing the page does not help, and neither does
restarting the local broker — it re-pulls the message from INRIA.

Delete it at the source, then locally:

```powershell
mosquitto_pub -h argus.paris.inria.fr -t villanova/wildfire/node/c184 -r -n
mosquitto_pub -h localhost -p 1883 -t villanova/wildfire/node/c184 -r -n
```

`-r -n` means "retained, empty payload", which is MQTT's way of saying forget
this topic. List everything that currently exists with:

```powershell
mosquitto_sub -h localhost -p 1883 -t "villanova/wildfire/#" -v -W 2
```

---

## 10. Running the gateway on a Raspberry Pi

Sections 1-9 assume a Windows laptop as the host. A Raspberry Pi 5 does the
same job, and is the better choice for a permanent installation: it can sit
next to the root node indefinitely, drive a monitor showing the dashboard, and
start everything automatically on boot.

Everything below replaces section 3 (laptop software) and the host-side half of
sections 6 through 9. The firmware, the wiring and the flashing procedure are
unchanged.

### 10.1 Operating system

Flash **Raspberry Pi OS (64-bit)** with Raspberry Pi Imager. In Imager's
settings screen, before writing, set:

* hostname (this guide uses `wildfire-gw`)
* a username and password
* your Wi-Fi SSID, password and country
* **Enable SSH** with password authentication

Setting these in Imager matters. Without them the Pi boots with no network and
no way in, and you are reduced to hunting for a monitor and keyboard.

First boot takes two or three minutes. The green activity LED settling from
flashing to mostly off means the boot completed.

```
ssh <username>@wildfire-gw.local
```

If the name does not resolve, find the Pi's address from your router and use
the IP instead. `wildfire-gw.local` relies on mDNS, which some networks block.

### 10.2 Packages

```
sudo apt update && sudo apt full-upgrade -y
sudo apt install -y python3-venv python3-pip git mosquitto mosquitto-clients openocd
```

### 10.3 OpenVisualizer in a virtual environment

Raspberry Pi OS enforces PEP 668, so `pip install` into the system Python is
refused. Use a virtual environment:

```
python3 -m venv ~/owsn
~/owsn/bin/pip install --upgrade pip
~/owsn/bin/pip install openvisualizer pyserial paho-mqtt
```

Every command below calls the venv binaries explicitly (`~/owsn/bin/...`) so
there is no activation step to forget.

Apply the `parserdata.py` patch from section 3 here as well — the file lives
under `~/owsn/lib/python3.*/site-packages/openvisualizer/`. Find it with:

```
find ~/owsn -name parserdata.py
```

### 10.4 Serial port access

Add yourself to the `dialout` group, then log out and back in — group
membership is only read at login:

```
sudo usermod -aG dialout $USER
exit
```

After reconnecting, confirm with `groups`. Then identify the port:

```
ls -l /dev/serial/by-id/
```

**Use the `by-id` path, never `/dev/ttyACM0`.** The `ttyACM` number changes
with plug order and with what else is attached; the `by-id` name is derived
from the device's serial number and is stable across reboots. This is the
Linux equivalent of the COM-port churn on Windows, solved permanently.

If nothing appears, check `dmesg | tail -20` for the USB enumeration. A
surprising number of micro-USB cables are charge-only.

### 10.5 Firmware tree for `--fw-path`

`openv-server` will not start without a path to the OpenWSN-FW source — it
parses the headers there to name components and log messages. Copy this
repository to the Pi. From the machine that has it:

```
tar --exclude=.git --exclude=Output -czf openwsn-fw.tar.gz openwsn-xiao
scp openwsn-fw.tar.gz <username>@<pi-ip>:~/
```

Then on the Pi:

```
tar -xzf ~/openwsn-fw.tar.gz -C ~/
ls ~/openwsn-xiao/inc/opendefs.h
```

This copy is read for header definitions only. It is never built or flashed
from the Pi.

### 10.6 Make the paths permanent

```
echo 'export OPENWSN_FW_BASE=$HOME/openwsn-xiao' >> ~/.bashrc
echo 'export NODE=/dev/serial/by-id/<paste the by-id name from 10.4>' >> ~/.bashrc
source ~/.bashrc
echo "$NODE"; echo "$OPENWSN_FW_BASE"
```

Both variables are used throughout the rest of this section.

### 10.7 Mosquitto

Mosquitto on Debian reads anything in `/etc/mosquitto/conf.d/`, so drop in the
configuration that ships with this repository rather than editing the stock
file. The firmware tree copied in step 10.5 already contains it:

```
sudo cp "$OPENWSN_FW_BASE/mqtt/mosquitto-pi.conf" /etc/mosquitto/conf.d/wildfire.conf
sudo systemctl restart mosquitto
systemctl status mosquitto --no-pager
ss -ltnp | grep -E '1883|9001'
```

Its contents:

```
listener 1883 0.0.0.0
protocol mqtt

listener 9001 0.0.0.0
protocol websockets

allow_anonymous true

connection argus
address argus.paris.inria.fr:1883
topic villanova/wildfire/# out 0
```

Two listeners, both on `0.0.0.0`.

**Note the bridge direction.** This configuration forwards topics **out** to
INRIA, while the laptop configuration in section 8 pulls them **in**. The
difference is deliberate and it matters:

| | Laptop (section 8) | Raspberry Pi |
|---|---|---|
| `mqtt_bridge.py` publishes to | `argus.paris.inria.fr` | `localhost` |
| Local broker bridge direction | `in` — pulls from INRIA | `out` — pushes to INRIA |
| If the link to INRIA drops | dashboard goes blank | dashboard keeps working |

The Pi arrangement is the more robust of the two, because the dashboard reads
from the local broker directly and the upstream copy is a side effect.

### 10.8 Host-side files

`mqtt_bridge.py` and `wildfire-dashboard.html` are already on the Pi — they
came across with the repository in step 10.5, under `$OPENWSN_FW_BASE/mqtt/`.
Point the bridge at the Pi's hardware:

```
cd "$OPENWSN_FW_BASE/mqtt"
sed -i "s|^PORT, BAUD.*|PORT, BAUD   = '$NODE', 115200|" mqtt_bridge.py
sed -i "s|^BROKER, MQTT_PORT.*|BROKER, MQTT_PORT = 'localhost', 1883|" mqtt_bridge.py
grep -n -E "^(PORT|BROKER|TOPIC_BASE)" mqtt_bridge.py
```

### 10.9 Running

The run order is the same as on the laptop, because the single-serial-port
constraint is the same. Use two terminals.

**Terminal 1 — start the mesh:**

```
~/owsn/bin/openv-server --fw-path "$OPENWSN_FW_BASE" -r "$NODE" hardware -p "$NODE"
```

Check two lines before continuing:

```
SUCCESS Discovered serial-port(s): ['/dev/serial/by-id/...']
INFO registering DAGroot 7b-38-3f-9a-37-5d-39-c9
```

An empty list means the port mask matched nothing, and nothing downstream will
work. A single `wrong state 1 in startSlot` immediately before the DAGroot
line is normal.

Power the sensor nodes and wait for them to join.

**Terminal 2 — confirm they joined:**

```
~/owsn/bin/openv-client network motes
~/owsn/bin/openv-client view neighbors
```

Do not proceed until a node appears here.

**Terminal 1 — hand the port to the bridge:**

```
# Ctrl+C to stop openv-server, then:
sudo lsof "$NODE"          # expect no output
~/owsn/bin/python "$OPENWSN_FW_BASE/mqtt/mqtt_bridge.py"
```

**Terminal 2 — confirm the data reached the broker:**

```
mosquitto_sub -h localhost -t 'villanova/wildfire/#' -v -W 3
```

And that it reached INRIA:

```
mosquitto_sub -h argus.paris.inria.fr -t 'villanova/wildfire/#' -v -W 5
```

### 10.10 The dashboard on the Pi's own monitor

```
chromium "$OPENWSN_FW_BASE/mqtt/wildfire-dashboard.html"
```

The binary is `chromium`, not `chromium-browser`, on current Raspberry Pi OS.
Set the broker field to `localhost:9001` and press Connect.

For a wall display, scale it up and run full screen with no browser chrome:

```
chromium --force-device-scale-factor=1.6 --kiosk --hide-scrollbars \
  "$OPENWSN_FW_BASE/mqtt/wildfire-dashboard.html"
```

Adjust the scale factor to suit the screen and viewing distance. `F11` or
`Alt+F4` exits kiosk mode.

To serve the dashboard to other machines on the network instead:

```
cd "$OPENWSN_FW_BASE/mqtt" && python3 -m http.server 8080
```

Then browse to `http://<pi-ip>:8080/wildfire-dashboard.html` and set the
broker field to `<pi-ip>:9001`.

### 10.11 Clearing stale nodes

Retained messages persist until deleted, so a node you unplugged weeks ago
still appears on every dashboard that connects. With the bridge running,
sweeping all of them is self-healing — live nodes republish within one
reporting period and dead ones stay gone:

```
mosquitto_sub -h localhost -t 'villanova/wildfire/node/+' -v -W 2 2>/dev/null \
  | awk '{print $1}' | sort -u \
  | while read -r t; do mosquitto_pub -h localhost -t "$t" -r -n; done
```

Wait about fifteen seconds, then reload the dashboard with `Ctrl+Shift+R` —
the page keeps its own in-memory history for the life of the tab.

Because this broker bridges **out**, the deletions propagate to INRIA
automatically. On the laptop, which bridges **in**, they must be cleared at
`argus.paris.inria.fr` first or they return on the next reconnect.

---

## 11. Troubleshooting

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
| Dashboard stuck on `connecting` | Nothing listening on 9001. Check the config loaded and the broker is running |
| Dashboard connects but stays empty | Two brokers. Check both ports share one `OwningProcess` |
| `mosquitto` not recognised | Not on `PATH`. Call it by full path |
| A node shows an old timestamp that never advances | It dropped off the mesh, or it is a retained ghost. See section 9 |
| Bridge prints readings but nothing reaches subscribers | `BROKER` points somewhere the subscribers are not watching |
| Pi: `Permission denied` on the serial port | Not in the `dialout` group, or you have not logged out and back in since being added |
| Pi: `readiness to read but returned no data` | The USB device dropped out, or ModemManager grabbed the port. Check `dmesg \| tail`, and `sudo systemctl disable --now ModemManager` |
| Pi: `pip install` refused | PEP 668. Install into the `~/owsn` virtual environment, not the system Python |
| Pi: `chromium-browser: command not found` | The binary is `chromium` on current Raspberry Pi OS |
| Pi: nothing on the HDMI monitor | The Pi 5 has two micro-HDMI ports. A full-size HDMI or mini-HDMI cable will not fit correctly; both ports report `disconnected` |

---

## 12. What was changed from upstream OpenWSN

| File | Change |
|---|---|
| `bsp/boards/nrf52840_dk/i2c.c` | TWIM0 driver targeting the XIAO's D4/D5 pins at 400 kHz |
| `drivers/bme68x/` | Bosch's BME68x reference driver, unmodified |
| `openapps/uinject/uinject.c` | Reads the BME688 and sends the 14-byte payload instead of a counter |
| `openapps/openapps.c` | `adcread_init()` disabled — it conflicts with the sensor app |
| `projects/nrf52840_dk/` | SEGGER project and flash placement updated for the XIAO |

The board support package is named `nrf52840_dk` for the Nordic development kit,
but the pin assignments in it target the XIAO.
