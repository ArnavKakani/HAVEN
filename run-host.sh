#!/usr/bin/env bash
# ============================================================================
#  HAVEN :: run the COMPUTER-SIDE HOST for the watch
#  --------------------------------------------------------------------------
#  Starts this computer's web server, which is everything the watch talks to over
#  WiFi (the computer replaces the ESP-NOW mesh / beacon hardware):
#
#    • /beacon  — the resource "beacon" the watch pulls (location, beds, food)
#    • /sos     — the SOS endpoint the watch posts alerts to
#    • /fs      — the phone app / NFC tap target + AI resource assistant
#
#  Pairs with ./flash-gateway.sh, which flashes the watch to point at this computer.
#
#  Usage:
#    ./run-host.sh            # venv + run the server (foreground)
#    PORT=9000 ./run-host.sh  # override the port
#
#  Config/secrets: put LLM keys + HAVEN_PSK in web/.env (gitignored; see
#  web/.env.example). Beacon + SOS work WITHOUT any LLM key — only the chat needs it.
# ============================================================================
set -euo pipefail
cd "$(dirname "$0")/web"

PY="${PY:-python3}"
PORT="${PORT:-8000}"

# ---- refuse to start if the port is already taken (e.g. an old server) -------
if lsof -nP -iTCP:"$PORT" -sTCP:LISTEN >/dev/null 2>&1; then
  echo "⚠  Something is already listening on :$PORT — stop it first:"
  echo "     lsof -nP -iTCP:$PORT -sTCP:LISTEN     # find the PID"
  echo "     kill <pid>                            # then re-run this script"
  exit 1
fi

# ---- venv + deps -------------------------------------------------------------
if [ ! -d .venv ]; then echo "Creating venv (.venv) ..."; "$PY" -m venv .venv; fi
# shellcheck disable=SC1091
. .venv/bin/activate
pip install -q -r requirements.txt

# ---- load config/secrets from web/.env if present (gitignored) --------------
if [ -f .env ]; then echo "Loading web/.env"; set -a; . ./.env; set +a; fi

# ---- defaults (HAVEN_PSK MUST match the firmware) ---------------------------
export HAVEN_PSK="${HAVEN_PSK:-HAVEN-Mesh-PSK-CHANGE-ME!!!!!!!!}"
export PORT

# ---- detect this computer's IP (what the watch must reach) ------------------
IFACE="$(route -n get default 2>/dev/null | awk '/interface:/{print $2}')"
IP="$(ipconfig getifaddr "$IFACE" 2>/dev/null || true)"
if [ -z "$IP" ]; then
  for i in en0 en1 en2 en3; do IP="$(ipconfig getifaddr "$i" 2>/dev/null || true)"; [ -n "$IP" ] && break; done
fi
[ -z "$IP" ] && IP="localhost"

echo
echo "==================== HAVEN host (this computer) ===================="
echo "  Beacon  (watch pulls resources) : http://$IP:$PORT/beacon"
echo "  SOS     (watch posts alerts)    : http://$IP:$PORT/sos"
echo "  Phone app / NFC target          : http://$IP:$PORT/fs"
echo "  Health                          : http://$IP:$PORT/healthz"
if [ -n "${LLM_API_KEY:-}" ]; then
  echo "  Assistant LLM : ${LLM_MODEL:-?}  via  ${LLM_BASE_URL:-?}"
else
  echo "  Assistant LLM : none set — chat disabled (beacon + SOS still work)."
  echo "                  add keys to web/.env (see web/.env.example) to enable it."
fi
echo
echo "  Point the watch at this computer:   ./flash-gateway.sh   (auto-detects $IP)"
echo "  Demo beds filling up:"
echo "     curl -X POST http://$IP:$PORT/beacon -d '{\"beds\":3}' -H 'Content-Type: application/json'"
echo "==================================================================="
echo "  Serving on 0.0.0.0:$PORT  —  Ctrl-C to stop."
echo

exec "$PY" server.py
