# MQTT and dashboard

Host-side files for distributing sensor readings off the mesh.
Full instructions: see SETUP.md sections 8, 9 and 10.

| File | Purpose |
|---|---|
| `mqtt_bridge.py` | Reads the root node's serial port, decodes each 14-byte payload, publishes JSON to `villanova/wildfire/node/<id>` |
| `mosquitto-laptop.conf` | Broker config for a Windows host. Bridges topics **in** from INRIA |
| `mosquitto-pi.conf` | Broker config for a Raspberry Pi host. Bridges topics **out** to INRIA |
| `wildfire-dashboard.html` | Browser dashboard. Open the file directly, no server needed |

Edit `PORT` and `BROKER` at the top of `mqtt_bridge.py` to match your host
before running it.

`remote_clientid` in the broker configs must be unique per installation —
two brokers sharing one will disconnect each other in a loop.