#!/usr/bin/env python3
"""
haven_host.py — laptop companion for the HAVEN "host mode".

When you long-press the watch button (~3s) it enters HOST MODE and brings up
BOTH a BLE GATT service and a WiFi SoftAP with a TCP server. This script talks
to either transport to:

    • stream live telemetry  (steps, battery, last beacon, ...), and
    • push JSON config        (e.g. sleep_min, privacy) to the watch.

It does NOT touch the ESP-NOW mesh, so it needs no HMAC pre-shared key — that
key only secures firmware-to-firmware mesh frames. The host channel is protected
by the SoftAP's WPA2 password / BLE proximity instead.

------------------------------------------------------------------------------
USAGE
------------------------------------------------------------------------------
  # WiFi: first join the watch's AP (SSID = the watch's node id, e.g. "N-1A2B3C",
  # password "havenmesh123"), then:
  python haven_host.py wifi                       # stream telemetry (default IP)
  python haven_host.py wifi --ip 192.168.4.1
  python haven_host.py wifi --set sleep_min=5 --set privacy=1

  # BLE: no pairing/AP needed, just be in range:
  python haven_host.py ble                        # scan + stream telemetry
  python haven_host.py ble --name N-1A2B3C        # target a specific watch
  python haven_host.py ble --set sleep_min=5

Dependencies:  pip install -r requirements.txt     (only 'bleak', for the BLE mode)
"""

import argparse
import json
import socket
import sys
import time

# ---- Must match include/haven_host.h --------------------------------------
SVC_UUID  = "d1611000-0000-1000-8000-00805f9b34fb"
TELE_UUID = "d1611001-0000-1000-8000-00805f9b34fb"  # notify: telemetry JSON
CFG_UUID  = "d1611002-0000-1000-8000-00805f9b34fb"  # write:  config JSON
WIFI_PORT = 3333
DEFAULT_AP_IP = "192.168.4.1"                        # ESP32 SoftAP default gateway


# ============================================================================
#  Helpers
# ============================================================================
def parse_set_args(pairs):
    """Turn ['sleep_min=5', 'privacy=1'] into {'sleep_min': 5, 'privacy': 1}.

    Values that look like ints become ints (the firmware expects numbers for
    sleep_min / privacy); everything else stays a string.
    """
    cfg = {}
    for p in pairs or []:
        if "=" not in p:
            print(f"  ! ignoring malformed --set '{p}' (need key=value)", file=sys.stderr)
            continue
        k, v = p.split("=", 1)
        try:
            cfg[k] = int(v)
        except ValueError:
            cfg[k] = v
    return cfg


def pretty(telemetry: dict) -> str:
    return (f"steps={telemetry.get('steps','?'):>6}  "
            f"batt={telemetry.get('battery','?'):>3}%  "
            f"node={telemetry.get('nodeId','?')}  "
            f"beacon={telemetry.get('lastBeacon','-')}")


# ============================================================================
#  WiFi transport (SoftAP + TCP line server on :3333)
# ============================================================================
def run_wifi(args):
    cfg = parse_set_args(args.set)
    print(f"[wifi] connecting to {args.ip}:{WIFI_PORT} ...")
    with socket.create_connection((args.ip, WIFI_PORT), timeout=10) as sock:
        sock.settimeout(2.0)
        print("[wifi] connected. Ctrl+C to stop.\n")

        if cfg:
            line = (json.dumps(cfg) + "\n").encode()
            sock.sendall(line)
            print(f"[wifi] sent config: {cfg}")

        buf = b""
        try:
            while True:
                try:
                    chunk = sock.recv(512)
                    if not chunk:
                        print("[wifi] connection closed by watch.")
                        break
                    buf += chunk
                    # The firmware writes one JSON object per line.
                    while b"\n" in buf:
                        raw, buf = buf.split(b"\n", 1)
                        raw = raw.strip()
                        if not raw:
                            continue
                        try:
                            print("  " + pretty(json.loads(raw)))
                        except json.JSONDecodeError:
                            print("  [raw] " + raw.decode(errors="replace"))
                except socket.timeout:
                    continue
        except KeyboardInterrupt:
            print("\n[wifi] bye.")


# ============================================================================
#  BLE transport (NimBLE GATT service)
# ============================================================================
def run_ble(args):
    try:
        import asyncio
        from bleak import BleakScanner, BleakClient
    except ImportError:
        print("BLE mode needs 'bleak'.  pip install -r requirements.txt", file=sys.stderr)
        sys.exit(1)

    cfg = parse_set_args(args.set)

    async def _main():
        print("[ble] scanning (5s)...")
        device = None
        devices = await BleakScanner.discover(timeout=5.0)
        for d in devices:
            name = d.name or ""
            if args.name and name == args.name:
                device = d; break
            # Otherwise grab the first device advertising our service / N- name.
            if not args.name and (name.startswith("N-") or name == "NODE_WATCH_01"):
                device = d; break

        if not device:
            print("[ble] no HAVEN found. Is it in host mode (long-press)?",
                  file=sys.stderr)
            seen = ", ".join(sorted({d.name for d in devices if d.name})) or "(none)"
            print(f"[ble] advertised names seen: {seen}", file=sys.stderr)
            return

        print(f"[ble] connecting to {device.name} [{device.address}] ...")
        async with BleakClient(device) as client:
            print("[ble] connected. Ctrl+C to stop.\n")

            if cfg:
                await client.write_gatt_char(CFG_UUID, (json.dumps(cfg)).encode(), response=True)
                print(f"[ble] sent config: {cfg}")

            def on_tele(_handle, data: bytearray):
                try:
                    print("  " + pretty(json.loads(data.decode())))
                except (json.JSONDecodeError, UnicodeDecodeError):
                    print("  [raw] " + data.hex())

            await client.start_notify(TELE_UUID, on_tele)
            try:
                while client.is_connected:
                    await asyncio.sleep(1.0)
            except KeyboardInterrupt:
                pass
            finally:
                try:
                    await client.stop_notify(TELE_UUID)
                except Exception:
                    pass
            print("\n[ble] bye.")

    import asyncio
    asyncio.run(_main())


# ============================================================================
#  CLI
# ============================================================================
def main():
    ap = argparse.ArgumentParser(description="HAVEN laptop host (BLE / WiFi).")
    sub = ap.add_subparsers(dest="mode", required=True)

    w = sub.add_parser("wifi", help="connect over the watch's WiFi SoftAP (TCP :3333)")
    w.add_argument("--ip", default=DEFAULT_AP_IP, help=f"watch AP IP (default {DEFAULT_AP_IP})")
    w.add_argument("--set", action="append", metavar="key=value",
                   help="push a config key (repeatable), e.g. --set sleep_min=5")

    b = sub.add_parser("ble", help="connect over BLE GATT")
    b.add_argument("--name", help="exact advertised name to target (e.g. N-1A2B3C)")
    b.add_argument("--set", action="append", metavar="key=value",
                   help="push a config key (repeatable), e.g. --set privacy=1")

    args = ap.parse_args()
    if args.mode == "wifi":
        run_wifi(args)
    elif args.mode == "ble":
        run_ble(args)


if __name__ == "__main__":
    main()
