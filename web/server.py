#!/usr/bin/env python3
"""
HAVEN :: Phone NFC Resource Assistant — backend (free / open LLM)

When an iPhone taps the watch (PN532 tag emulation), iOS opens the NDEF URL the
watch presents:  https://<this-host>/fs?id=<nodeId>&b=<balanceCents>&s=<hmac8>
This Flask app serves that page and powers an LLM resource assistant:

  GET  /fs          -> the mobile web app (templates/index.html)
  GET  /api/verify  -> verify the HMAC-signed food-stamp token, return balance
  POST /api/chat    -> stream an assistant reply (multilingual resource finder)

------------------------------------------------------------------------------
FREE AI BACKEND — any OpenAI-compatible endpoint. No paid key required.
------------------------------------------------------------------------------
Configure via env (pick ONE):

  • Ollama (default — fully local & free, no account):
        # install from https://ollama.com, then:  ollama run llama3.2
        # (no env needed; defaults to http://localhost:11434/v1)

  • Groq (free cloud key, very fast):
        export LLM_BASE_URL=https://api.groq.com/openai/v1
        export LLM_API_KEY=gsk_...                 # free at console.groq.com
        export LLM_MODEL=llama-3.3-70b-versatile

  • Google Gemini (free cloud key):
        export LLM_BASE_URL=https://generativelanguage.googleapis.com/v1beta/openai
        export LLM_API_KEY=...                      # free at aistudio.google.com
        export LLM_MODEL=gemini-2.0-flash

  • MiniMax M2 via OpenRouter (free key, free model tier):
        export LLM_BASE_URL=https://openrouter.ai/api/v1
        export LLM_API_KEY=sk-or-...                # free at openrouter.ai/keys
        export LLM_MODEL=minimax/minimax-m2         # or a :free variant if listed

The HAVEN mesh PSK lives here (never on the phone) so the token signature can be
verified server-side:

  export HAVEN_PSK='HAVEN-Mesh-PSK-CHANGE-ME!!!!!!!!'   # must match firmware HAVEN_PSK

Run:  pip install -r requirements.txt && python server.py
"""

import hashlib
import hmac
import json
import os
import time
from pathlib import Path

import requests
from flask import Flask, Response, jsonify, render_template, request, stream_with_context

# ---- LLM config (OpenAI-compatible; free providers) ----------------------
LLM_BASE_URL = os.environ.get("LLM_BASE_URL", "http://localhost:11434/v1").rstrip("/")
LLM_MODEL = os.environ.get("LLM_MODEL", "llama3.2")
LLM_API_KEY = os.environ.get("LLM_API_KEY", "")  # blank is fine for Ollama

# ---- Shared PSK (must equal HAVEN_PSK in include/haven_frame.h) -----------
PSK = os.environ.get("HAVEN_PSK", "HAVEN-Mesh-PSK-CHANGE-ME!!!!!!!!").encode("utf-8")

BASE = Path(__file__).resolve().parent
RESOURCES = json.loads((BASE / "resources.json").read_text())

app = Flask(__name__, template_folder=str(BASE / "templates"))
app.config["TEMPLATES_AUTO_RELOAD"] = True   # pick up index.html edits without a restart


# ---- Token verification (mirrors firmware presentFoodStamp) --------------
def token_sig(node_id: str, balance_cents: str) -> str:
    """First 8 bytes of HMAC-SHA256(PSK, "<id>|<balanceCents>"), hex (16 chars).
    Matches havenHmac8Hex() over the signedPart built in src/main.cpp.
    """
    msg = f"{node_id}|{balance_cents}".encode("utf-8")
    return hmac.new(PSK, msg, hashlib.sha256).digest()[:8].hex()


def verify(node_id: str, balance_cents: str, sig: str) -> bool:
    if not (node_id and balance_cents and sig):
        return False
    return hmac.compare_digest(token_sig(node_id, balance_cents), sig.lower())


# ---- System prompt -------------------------------------------------------
SYSTEM_INSTRUCTIONS = """\
You are HAVEN, a warm, calm assistant that helps people who are experiencing \
homelessness find nearby resources — shelters, meals, clinics, showers, and \
where their food-stamp (EBT/SNAP) balance can be used.

How to respond:
- Be kind, respectful, and non-judgmental. Never lecture. Treat the person with dignity.
- Use short, simple, concrete sentences. Plain words, not jargon. Keep replies brief.
- Answer in the user's language. If they write in Spanish, answer in Spanish, etc.
- ONLY recommend places from the RESOURCES list below. Do not invent addresses, \
phone numbers, or hours. If you don't have a good match, say so and suggest the \
closest useful option you do have.
- Give one or two concrete next steps (which place, when it's open, what to bring).
- Mention whether a place accepts EBT/SNAP when the user asks where to use their balance.
- Never ask for the person's full name, SSN, immigration status, or other \
identifying details. They don't need an account to get help.
- For a medical or safety emergency, tell them to press and hold the watch button \
for an SOS, or call 911 if they can.

RESOURCES (the only places you may recommend):
"""


LANG_NAMES = {
    "en": "English", "es": "Spanish", "zh": "Chinese (Simplified)",
    "vi": "Vietnamese", "fil": "Filipino (Tagalog)", "tl": "Tagalog",
}


def system_text(balance_cents: int, lang: str, lat=None, lon=None) -> str:
    code = (lang or "auto").split("-")[0].lower()
    name = LANG_NAMES.get(code)
    lang_line = (
        f"IMPORTANT: write your ENTIRE reply in {name}. Use only {name}, nothing else."
        if name else
        "Reply in the same language the user writes in."
    )
    loc_line = ""
    if lat is not None and lon is not None:
        loc_line = (
            f" The user is near latitude {lat:.5f}, longitude {lon:.5f}. Every resource has "
            "lat/lon — recommend the CLOSEST suitable, currently-useful option first and say "
            "roughly how far away it is (e.g. 'about a 10-minute walk')."
        )
    return (
        SYSTEM_INSTRUCTIONS
        + json.dumps(RESOURCES, ensure_ascii=False, indent=2)
        + f"\n\nUser context: food-stamp balance is ${balance_cents / 100:.2f}.{loc_line}\n{lang_line}"
    )


# ---- Routes --------------------------------------------------------------
@app.route("/")
@app.route("/admin")
def admin_page():
    """Admin fleet-tracking dashboard (the main site now)."""
    return render_template("admin.html", resources=RESOURCES)


@app.route("/fs")
def fs_page():
    """Wearer-facing phone app + NFC food-stamp tap target (kept)."""
    return render_template("index.html")


@app.route("/api/verify")
def api_verify():
    node_id = request.args.get("id", "")
    balance = request.args.get("b", "")
    sig = request.args.get("s", "")
    valid = verify(node_id, balance, sig)
    out = {"valid": valid, "nodeId": node_id if valid else None}
    if valid:
        out["balanceCents"] = int(balance)
        out["balance"] = round(int(balance) / 100, 2)
    return jsonify(out)


@app.route("/api/chat", methods=["POST"])
def api_chat():
    body = request.get_json(force=True, silent=True) or {}
    lang = body.get("lang", "auto")

    # Trust the balance only if the signed token re-verifies.
    bal_cents = 0
    tok = body.get("token") or {}
    if verify(tok.get("id", ""), str(tok.get("b", "")), tok.get("s", "")):
        bal_cents = int(tok.get("b", 0))

    history = [
        {"role": m["role"], "content": str(m["content"])[:2000]}
        for m in (body.get("messages") or [])
        if isinstance(m, dict) and m.get("role") in ("user", "assistant") and m.get("content")
    ][-12:]
    if not history or history[0]["role"] != "user":
        return jsonify({"error": "Conversation must start with a user message."}), 400

    # Optional location from the browser (computer/phone GPS) — used for "nearest".
    try:
        lat = float(body.get("lat")); lon = float(body.get("lon"))
    except (TypeError, ValueError):
        lat = lon = None

    payload = {
        "model": LLM_MODEL,
        "stream": True,
        "temperature": 0.4,
        "max_tokens": 1024,
        "messages": [{"role": "system", "content": system_text(bal_cents, lang, lat, lon)}] + history,
    }
    headers = {"Content-Type": "application/json"}
    if LLM_API_KEY:
        headers["Authorization"] = f"Bearer {LLM_API_KEY}"

    @stream_with_context
    def generate():
        try:
            with requests.post(
                f"{LLM_BASE_URL}/chat/completions",
                headers=headers, json=payload, stream=True, timeout=120,
            ) as r:
                if r.status_code != 200:
                    yield f"[assistant error {r.status_code}: {r.text[:200]}]"
                    return
                for line in r.iter_lines(decode_unicode=True):
                    if not line or not line.startswith("data:"):
                        continue
                    data = line[5:].strip()
                    if data == "[DONE]":
                        break
                    try:
                        delta = json.loads(data)["choices"][0]["delta"].get("content")
                    except (json.JSONDecodeError, KeyError, IndexError):
                        continue
                    if delta:
                        yield delta
        except requests.exceptions.ConnectionError:
            yield ("[assistant offline: no LLM at " + LLM_BASE_URL +
                   ". Start Ollama (`ollama run llama3.2`) or set LLM_BASE_URL/LLM_API_KEY — see web/README.md]")
        except requests.exceptions.RequestException as e:
            yield f"[assistant error: {e.__class__.__name__}]"

    return Response(generate(), mimetype="text/plain; charset=utf-8")


# ==========================================================================
#  ADMIN FLEET TRACKING — every watch reports in; the admin sees live stats,
#  a map of where people are, and an AI that finds patterns for prevention.
# ==========================================================================
FLEET = {}            # node_id -> latest telemetry (live state)
LOCATION_HISTORY = []  # [{id, location, lat, lon, ts}] — for the map heat layer + AI
EVENTS = []           # [{id, kind: sos|fall|online, detail, ts}] — recent activity feed
MAX_HISTORY = 4000


def _now():
    return time.time()


def _event(node_id, kind, detail=""):
    EVENTS.append({"id": node_id, "kind": kind, "detail": detail, "ts": _now()})
    del EVENTS[:-500]


def resource_coords(name):
    """Hybrid location: map a beacon/site name to coordinates from resources.json
    (used until the watch carries a real GPS fix)."""
    if not name:
        return None, None
    n = str(name).lower()
    for r in RESOURCES:
        rn = str(r.get("name", "")).lower()
        if rn and (rn == n or n in rn or rn in n):
            return r.get("lat"), r.get("lon")
    return None, None


def ingest_telemetry(d, *, kind=None, detail=""):
    """Update the live fleet state from a watch report (telemetry or SOS)."""
    nid = str(d.get("user_id") or d.get("id") or d.get("node_id") or "UNKNOWN")
    now = _now()
    loc = d.get("last_beacon") or d.get("location")
    try:
        lat = float(d["lat"]); lon = float(d["lon"])
    except (KeyError, TypeError, ValueError):
        lat = lon = None
    if (lat is None or lon is None) and loc:      # hybrid: derive coords from the site
        clat, clon = resource_coords(loc)
        lat = lat if lat is not None else clat
        lon = lon if lon is not None else clon

    w = FLEET.setdefault(nid, {"id": nid, "first_seen": now})
    for k in ("steps", "batt", "screen", "uptime", "needs", "reason"):
        if d.get(k) is not None:
            w[k] = d.get(k)
    if loc is not None:
        w["location"] = loc
    if lat is not None and lon is not None:
        w["lat"], w["lon"] = lat, lon
        LOCATION_HISTORY.append({"id": nid, "location": loc, "lat": lat, "lon": lon, "ts": now})
        del LOCATION_HISTORY[:-MAX_HISTORY]
    if d.get("low_batt"):
        w["low_batt"] = True
    if d.get("sim"):
        w["sim"] = True          # simulated watch (real hardware never sends this)
    w["last_seen"] = now
    if d.get("fall") or str(d.get("reason", "")).lower() == "fall":
        _event(nid, "fall", detail or "fall detected")
    if kind:
        _event(nid, kind, detail)
    return nid


def watch_status(age_s):
    return "online" if age_s < 30 else ("stale" if age_s < 120 else "offline")


@app.route("/api/watch/telemetry", methods=["POST"])
def api_telemetry():
    """Each watch (node-gateway build) POSTs its live stats here every ~15s."""
    d = request.get_json(force=True, silent=True) or {}
    nid = ingest_telemetry(d)
    return jsonify({"ack": True, "id": nid})


@app.route("/api/admin/fleet")
def api_fleet():
    """Live snapshot the dashboard polls: per-watch state, summary, events, heat."""
    now = _now()
    watches = []
    for w in FLEET.values():
        age = now - w.get("last_seen", 0)
        watches.append({**w, "age_s": round(age, 1), "status": watch_status(age)})
    watches.sort(key=lambda x: x.get("last_seen", 0), reverse=True)
    summary = {
        "total": len(watches),
        "online": sum(1 for w in watches if w["status"] == "online"),
        "sos_1h": sum(1 for e in EVENTS if e["kind"] == "sos" and now - e["ts"] < 3600),
        "falls_1h": sum(1 for e in EVENTS if e["kind"] == "fall" and now - e["ts"] < 3600),
    }
    events = [{**e, "age_s": round(now - e["ts"], 1)} for e in EVENTS[-40:][::-1]]
    return jsonify({"watches": watches, "summary": summary, "events": events,
                    "heat": [[h["lat"], h["lon"]] for h in LOCATION_HISTORY[-1500:]]})


# ---- Admin analytics AI --------------------------------------------------
ADMIN_INSTRUCTIONS = """\
You are HAVEN-OPS, an analyst assistant for outreach coordinators managing a fleet \
of HAVEN safety watches worn by unhoused individuals. Your job is to help staff \
understand WHERE people tend to be and WHEN, so they can place resources and \
prevent emergencies before they happen.

How to respond:
- Be concise, concrete, and operational. Lead with the actionable insight.
- Ground every claim in the LIVE FLEET DATA below. Do not invent watches, \
locations, or numbers. If the data is thin, say so and suggest what to collect.
- Surface patterns: clusters of activity, recurring locations, watches that look \
stranded/low-battery/offline, and any falls or SOS hotspots.
- Translate patterns into PREVENTATIVE actions (e.g. "3 watches cluster near \
South Bay Warming Center each evening — stage blankets and a wellness check there \
by 7pm"). Tie suggestions to the named resources when relevant.
- Respect privacy: refer to people only by watch id. Never speculate about identity.

LIVE FLEET DATA:
"""


def admin_system_text():
    now = _now()
    lines = []
    for w in sorted(FLEET.values(), key=lambda x: x.get("last_seen", 0), reverse=True):
        age = now - w.get("last_seen", 0)
        lines.append(
            f'- {w["id"]}: location={w.get("location","?")} '
            f'coords=({w.get("lat")},{w.get("lon")}) steps={w.get("steps","?")} '
            f'batt={w.get("batt","?")}% status={watch_status(age)} last_seen={int(age)}s ago'
        )
    counts = {}
    for h in LOCATION_HISTORY:
        key = h.get("location") or f'{h["lat"]:.4f},{h["lon"]:.4f}'
        counts[key] = counts.get(key, 0) + 1
    ranked = sorted(counts.items(), key=lambda kv: -kv[1])[:15]
    recent = [f'{e["kind"]} @ {e["id"]} ({int(now - e["ts"])}s ago)' for e in EVENTS[-15:][::-1]]
    return (
        ADMIN_INSTRUCTIONS
        + "Watches (" + str(len(FLEET)) + "):\n" + ("\n".join(lines) or "(none reporting yet)")
        + "\n\nMost-visited locations (visits): "
        + (", ".join(f"{k} ({v})" for k, v in ranked) or "(no location history yet)")
        + "\n\nRecent events: " + (", ".join(recent) or "(none)")
        + "\n\nKnown resource sites:\n" + json.dumps(RESOURCES, ensure_ascii=False, indent=2)
    )


@app.route("/api/admin/chat", methods=["POST"])
def api_admin_chat():
    body = request.get_json(force=True, silent=True) or {}
    history = [
        {"role": m["role"], "content": str(m["content"])[:2000]}
        for m in (body.get("messages") or [])
        if isinstance(m, dict) and m.get("role") in ("user", "assistant") and m.get("content")
    ][-12:]
    if not history or history[0]["role"] != "user":
        return jsonify({"error": "Conversation must start with a user message."}), 400

    payload = {
        "model": LLM_MODEL, "stream": True, "temperature": 0.3, "max_tokens": 1024,
        "messages": [{"role": "system", "content": admin_system_text()}] + history,
    }
    headers = {"Content-Type": "application/json"}
    if LLM_API_KEY:
        headers["Authorization"] = f"Bearer {LLM_API_KEY}"

    @stream_with_context
    def generate():
        try:
            with requests.post(f"{LLM_BASE_URL}/chat/completions",
                               headers=headers, json=payload, stream=True, timeout=120) as r:
                if r.status_code != 200:
                    yield f"[assistant error {r.status_code}: {r.text[:200]}]"
                    return
                for line in r.iter_lines(decode_unicode=True):
                    if not line or not line.startswith("data:"):
                        continue
                    data = line[5:].strip()
                    if data == "[DONE]":
                        break
                    try:
                        delta = json.loads(data)["choices"][0]["delta"].get("content")
                    except (json.JSONDecodeError, KeyError, IndexError):
                        continue
                    if delta:
                        yield delta
        except requests.exceptions.ConnectionError:
            yield ("[assistant offline: no LLM at " + LLM_BASE_URL +
                   ". Set LLM_BASE_URL/LLM_API_KEY in web/.env]")
        except requests.exceptions.RequestException as e:
            yield f"[assistant error: {e.__class__.__name__}]"

    return Response(generate(), mimetype="text/plain; charset=utf-8")


SOS_LOG = []  # the computer "roleplays" as a beacon endpoint the watch reaches out to

# The computer-as-beacon state: what the watch shows on its RESOURCES/HAVEN screen.
# Defaults to the first resource in resources.json; live-editable at GET /beacon.
_first = (RESOURCES[0] if RESOURCES else {"name": "Shelter A"})
BEACON = {
    "location": (_first.get("name") or "Shelter A")[:23],  # watch buffer is 24 bytes
    "beds": 14,
    "food": "Yes",
}


@app.route("/beacon", methods=["GET", "POST"])
def beacon():
    """Computer-as-beacon: the watch (node-gateway build) GETs this for resource
    data instead of an ESP-NOW beacon. POST/query updates it live so you can demo
    beds filling up. The JSON shape matches the ESP-NOW 'update' frame the watch
    already parses (location/beds/food)."""
    # Update from a POST body or ?location=&beds=&food= query (handy from a browser).
    src = request.get_json(force=True, silent=True) if request.method == "POST" else None
    src = src or request.args
    if src:
        if src.get("location") is not None:
            BEACON["location"] = str(src.get("location"))[:23]
        if src.get("beds") is not None:
            try:
                BEACON["beds"] = int(src.get("beds"))
            except (TypeError, ValueError):
                pass
        if src.get("food") is not None:
            BEACON["food"] = str(src.get("food"))[:8]

    # A watch fetch sends no params and wants JSON; a browser visit wants a page.
    wants_html = "text/html" in request.headers.get("Accept", "") and not request.args
    if not wants_html:
        return jsonify({"type": "update", **BEACON})
    return ("<!doctype html><meta http-equiv=refresh content=5>"
            "<body style='font:16px system-ui;padding:28px;background:#0f1720;color:#eef3f8'>"
            "<h2>📡 HAVEN beacon (this computer)</h2>"
            f"<p>The watch fetches this as its resource beacon.</p>"
            f"<ul><li>location: <b>{BEACON['location']}</b></li>"
            f"<li>beds: <b>{BEACON['beds']}</b></li>"
            f"<li>food: <b>{BEACON['food']}</b></li></ul>"
            "<form method=get>location <input name=location> &nbsp; "
            "beds <input name=beds size=4> &nbsp; food <input name=food size=4> "
            "<button>update</button></form>"
            "<p style='opacity:.6'>Or: <code>curl -X POST localhost:8000/beacon "
            "-d '{\"beds\":3}' -H 'Content-Type: application/json'</code></p>")


@app.route("/sos", methods=["GET", "POST"])
def sos():
    if request.method == "POST":
        data = request.get_json(force=True, silent=True) or {}
        SOS_LOG.append(data)
        # Also fold the SOS into the live fleet state + activity feed for the admin.
        ingest_telemetry(data, kind="sos",
                         detail=f"{data.get('reason','?')} / needs {data.get('needs','?')}")
        print("\n" + "=" * 50 +
              f"\n  *** SOS RECEIVED ***  reason={data.get('reason')} "
              f"needs={data.get('needs')} batt={data.get('batt')}% id={data.get('user_id')}\n" +
              "=" * 50, flush=True)
        return jsonify({"ack": True, "by": "computer-gateway"})
    rows = "".join(
        f"<li><b>{e.get('reason','?')}</b> — needs {e.get('needs','?')} — "
        f"batt {e.get('batt','?')}% — steps {e.get('steps','?')} — {e.get('user_id','?')}</li>"
        for e in reversed(SOS_LOG[-25:])
    )
    return ("<!doctype html><meta http-equiv=refresh content=2>"
            "<body style='font:16px system-ui;padding:28px;background:#0f1720;color:#eef3f8'>"
            f"<h2>🆘 HAVEN SOS endpoint (this computer)</h2>"
            f"<p>{len(SOS_LOG)} SOS received. Auto-refreshes every 2s.</p>"
            f"<ul>{rows or '<li>none yet — trigger an SOS on the watch</li>'}</ul>")


@app.route("/healthz")
def healthz():
    return jsonify({"ok": True, "base_url": LLM_BASE_URL, "model": LLM_MODEL,
                    "key_set": bool(LLM_API_KEY)})


if __name__ == "__main__":
    app.run(host="0.0.0.0", port=int(os.environ.get("PORT", 8000)), threaded=True)
