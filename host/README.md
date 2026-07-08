# HAVEN Laptop Host

`haven_host.py` connects a laptop to a watch that's sitting in host mode so you can read its live telemetry and push a little config. The watch offers two ways in, both defined in `include/haven_host.h`. Over WiFi it runs a SoftAP with a line-based TCP server on port 3333. Over BLE it exposes a NimBLE GATT service that pushes telemetry notifications and takes config writes.

Host mode is a deliberate awake state, so nothing here touches the ESP-NOW mesh. On the bench build you tap through to the HOST MODE screen and hold the button to bring it up. Because it's separate from the mesh, this script never needs the HMAC key that authenticates the firmware-to-firmware frames. The host link leans on the SoftAP's WPA2 password and on BLE proximity instead.

## Setup

```bash
cd host
python3 -m venv .venv && source .venv/bin/activate
pip install -r requirements.txt          # only needed for BLE mode
```

## WiFi mode

Put the watch into host mode, then join its WiFi. The SSID is the watch's node id, something like `N-1A2B3C`, and the password is `havenmesh123`. Once you're on it:

```bash
python haven_host.py wifi                          # stream (default IP 192.168.4.1)
python haven_host.py wifi --set sleep_min=5         # change sleep interval to 5 min
python haven_host.py wifi --set sleep_min=10 --set privacy=1
```

## BLE mode

Nothing to join here, you just need to be in range:

```bash
python haven_host.py ble                            # scan, auto-pick a HAVEN watch
python haven_host.py ble --name N-1A2B3C            # target a specific watch
python haven_host.py ble --set privacy=0            # push config over BLE
```

Either transport prints the same kind of line:

```
  steps=  1284  batt= 82%  node=N-1A2B3C  beacon=Shelter A
```

## Config keys

| Key | Type | Effect (firmware `hostApplyConfig`) |
|-----|------|--------------------------------------|
| `sleep_min` | int 1–120 | deep-sleep / sync interval in minutes |
| `privacy`   | 0 / 1     | rotating anti-tracking node id on/off (persisted to NVS) |

Add more by extending `hostApplyConfig()` in `src/main.cpp`.

The `SVC`, `TELE`, and `CFG` UUIDs, the WiFi port `3333`, and the AP password all live in both `include/haven_host.h` and the top of `haven_host.py`, so change them together. Swap out `havenmesh123` before this goes anywhere real.
