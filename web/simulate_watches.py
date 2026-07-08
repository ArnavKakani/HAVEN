#!/usr/bin/env python3
"""
HAVEN :: fleet simulator — populate the admin dashboard with several moving watches.

For demos when you don't have a dozen physical watches. Each fake watch drifts
around real resource sites (from resources.json), accrues steps, drains battery,
and occasionally throws a fall or an SOS — so the live map, table, heat layer, and
the HAVEN-OPS analyst all have something real-looking to chew on.

Usage:
    python web/simulate_watches.py                  # 6 watches -> http://localhost:8000
    python web/simulate_watches.py --n 10 --host http://172.18.64.157:8000
    python web/simulate_watches.py --once           # one burst then exit
"""
import argparse
import json
import random
import time
from pathlib import Path

import requests

BASE = Path(__file__).resolve().parent
SITES = [r for r in json.loads((BASE / "resources.json").read_text())
         if r.get("lat") is not None and r.get("lon") is not None]


def make_watch(i):
    site = random.choice(SITES) if SITES else {"name": "Downtown", "lat": 37.43, "lon": -121.90}
    return {
        "id": f"N-SIM{i:02d}",
        "home": site,
        "lat": site["lat"] + random.uniform(-0.004, 0.004),
        "lon": site["lon"] + random.uniform(-0.004, 0.004),
        "steps": random.randint(0, 3000),
        "batt": random.randint(35, 100),
        "screen": "HAVEN",
    }


def step(w):
    # Drift slowly; occasionally hop toward a different site.
    if random.random() < 0.04 and SITES:
        w["home"] = random.choice(SITES)
    tx = w["home"]["lat"] - w["lat"]
    ty = w["home"]["lon"] - w["lon"]
    w["lat"] += tx * 0.15 + random.uniform(-0.0008, 0.0008)
    w["lon"] += ty * 0.15 + random.uniform(-0.0008, 0.0008)
    w["steps"] += random.randint(0, 25)
    if random.random() < 0.25:
        w["batt"] = max(2, w["batt"] - 1)
    w["screen"] = random.choice(["HAVEN", "MOTION", "RESOURCES", "SOS"])


def payload(w, *, fall=False):
    return {
        "user_id": w["id"], "steps": w["steps"], "batt": w["batt"],
        "last_beacon": w["home"]["name"], "lat": round(w["lat"], 6),
        "lon": round(w["lon"], 6), "screen": w["screen"],
        "uptime": int(time.time()) % 100000, "fall": fall,
        "sim": True,   # marks a simulated watch (real hardware never sends this)
    }


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--host", default="http://localhost:8000")
    ap.add_argument("--n", type=int, default=6)
    ap.add_argument("--interval", type=float, default=3.0)
    ap.add_argument("--once", action="store_true")
    a = ap.parse_args()

    watches = [make_watch(i) for i in range(1, a.n + 1)]
    print(f"Simulating {len(watches)} watches -> {a.host}  (Ctrl-C to stop)")
    tel = f"{a.host}/api/watch/telemetry"
    sos = f"{a.host}/sos"
    try:
        while True:
            for w in watches:
                step(w)
                fall = random.random() < 0.01
                try:
                    requests.post(tel, json=payload(w, fall=fall), timeout=3)
                    if random.random() < 0.008:   # rare SOS
                        requests.post(sos, json={
                            "user_id": w["id"], "reason": random.choice(["button", "fall"]),
                            "needs": random.choice(["blanket", "medical", "food"]),
                            "batt": w["batt"], "steps": w["steps"],
                            "last_beacon": w["home"]["name"],
                            "lat": round(w["lat"], 6), "lon": round(w["lon"], 6),
                        }, timeout=3)
                except requests.RequestException as e:
                    print(f"  ! {w['id']}: {e.__class__.__name__} (is the server up?)")
            print(f"  pushed {len(watches)} updates @ {time.strftime('%H:%M:%S')}")
            if a.once:
                break
            time.sleep(a.interval)
    except KeyboardInterrupt:
        print("\nstopped.")


if __name__ == "__main__":
    main()
