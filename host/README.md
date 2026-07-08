# HAVEN — Laptop Host

`haven_host.py` pairs a laptop with a watch that's in **host mode** to read
live telemetry and push config. It speaks the two transports the watch exposes
in `include/haven_host.h`:

- **WiFi** — the watch runs a SoftAP + a line-based TCP server on `:3333`.
- **BLE** — a NimBLE GATT service (telemetry notify + config write).

> Host mode is a deliberate, awake state — **long-press the watch button (~3s)**
> to enter it. It is *not* the ESP-NOW mesh, so this script needs **no HMAC key**
> (that key only authenticates firmware-to-firmware mesh frames). The host link
> is protected by the SoftAP's WPA2 password / BLE proximity.

## Setup

```bash
cd host
python3 -m venv .venv && source .venv/bin/activate
pip install -r requirements.txt          # only needed for BLE mode
```

## WiFi mode

1. Long-press the watch to enter host mode.
2. Join its WiFi: SSID = the watch's node id (e.g. `N-1A2B3C`), password `havenmesh123`.
3. Stream telemetry / push config:

```bash
python haven_host.py wifi                          # stream (default IP 192.168.4.1)
python haven_host.py wifi --set sleep_min=5         # change sleep interval to 5 min
python haven_host.py wifi --set sleep_min=10 --set privacy=1
```

## BLE mode

No AP join needed — just be in range:

```bash
python haven_host.py ble                            # scan, auto-pick a HAVEN watch
python haven_host.py ble --name N-1A2B3C            # target a specific watch
python haven_host.py ble --set privacy=0            # push config over BLE
```

Sample output (either transport):

```
  steps=  1284  batt= 82%  node=N-1A2B3C  beacon=Shelter A
```

## Recognized config keys

| Key | Type | Effect (firmware `hostApplyConfig`) |
|-----|------|--------------------------------------|
| `sleep_min` | int 1–120 | deep-sleep / sync interval in minutes |
| `privacy`   | 0 / 1     | rotating anti-tracking node id on/off (persisted to NVS) |

Add more by extending `hostApplyConfig()` in `src/main.cpp`.

## Constants kept in sync with firmware

`SVC/TELE/CFG` UUIDs, the WiFi port (`3333`), and the AP password live in both
`include/haven_host.h` and the top of `haven_host.py`. Change them together.
**Change `havenmesh123` before any real deployment.**
```
