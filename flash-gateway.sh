#!/usr/bin/env bash
# ============================================================================
#  HAVEN :: flash the watch as a WiFi gateway (computer = beacon + SOS endpoint)
#  --------------------------------------------------------------------------
#  Builds & flashes the `node-gateway` firmware so the watch joins your WiFi and
#  uses THIS computer's web server as its resource beacon (GET /beacon) and SOS
#  endpoint (POST /sos) — no second ESP32 needed.
#
#  WiFi creds are injected at BUILD TIME via env vars, so your password is never
#  written into the git-tracked platformio.ini.
#
#  Usage:
#    ./flash-gateway.sh                       # prompts for SSID + password
#    ./flash-gateway.sh "MyWiFi" "mypass"     # creds on the command line
#    ./flash-gateway.sh "MyWiFi" "mypass" 192.168.1.50 8000   # force IP + port
#
#  After flashing: make sure the web server is running (and RESTART it if it was
#  already up before /beacon existed), then on the watch the RESOURCES / HAVEN
#  screens fill from this computer. Watch <-> computer must be on the same network.
# ============================================================================
set -euo pipefail
cd "$(dirname "$0")"

SSID="${1:-}"
PASS="${2:-}"
IP="${3:-}"
PORT="${4:-8000}"

# ---- locate pio --------------------------------------------------------------
PIO="$(command -v pio || true)"
[ -z "$PIO" ] && [ -x "$HOME/.platformio/penv/bin/pio" ] && PIO="$HOME/.platformio/penv/bin/pio"
if [ -z "$PIO" ]; then echo "ERROR: 'pio' (PlatformIO) not found on PATH." >&2; exit 1; fi

# ---- auto-detect this computer's IP (interface behind the default route) ------
if [ -z "$IP" ]; then
  IFACE="$(route -n get default 2>/dev/null | awk '/interface:/{print $2}')"
  [ -n "$IFACE" ] && IP="$(ipconfig getifaddr "$IFACE" 2>/dev/null || true)"
  # fall back to the first interface that has an IPv4
  if [ -z "$IP" ]; then
    for i in en0 en1 en2 en3; do IP="$(ipconfig getifaddr "$i" 2>/dev/null || true)"; [ -n "$IP" ] && break; done
  fi
fi
if [ -z "$IP" ]; then echo "ERROR: could not auto-detect this computer's IP. Pass it as arg 3." >&2; exit 1; fi

# ---- auto-detect the watch's serial port -------------------------------------
UPLOAD_PORT="$(ls /dev/cu.usbmodem* 2>/dev/null | head -1 || true)"

# ---- prompt for WiFi creds if not given --------------------------------------
if [ -z "$SSID" ]; then read -r -p "WiFi network name (SSID): " SSID; fi
# Password may be empty for an OPEN network — press Enter to leave it blank.
if [ -z "${PASS+x}" ]; then read -r -s -p "WiFi password (Enter if none): " PASS; echo; fi
if [ -z "$SSID" ]; then echo "ERROR: SSID is required." >&2; exit 1; fi

SOS_URL="http://$IP:$PORT/sos"
BEACON_URL="http://$IP:$PORT/beacon"
TELEMETRY_URL="http://$IP:$PORT/api/watch/telemetry"

echo
echo "  computer IP : $IP"
echo "  beacon URL  : $BEACON_URL"
echo "  SOS    URL  : $SOS_URL"
echo "  telemetry   : $TELEMETRY_URL"
echo "  WiFi SSID   : $SSID${PASS:+  (with password)}${PASS:-  (OPEN, no password)}"
echo "  watch port  : ${UPLOAD_PORT:-<auto>}"
echo "  NOTE: a captive-portal network (click-a-button-to-join) will NOT work —"
echo "        the watch can't tap the button. Use a phone hotspot or computer AP."
echo

# ---- warn if the running server doesn't have /beacon yet (needs a restart) ----
if command -v curl >/dev/null 2>&1; then
  code="$(curl -s -o /dev/null -w '%{http_code}' -m 2 "http://localhost:$PORT/beacon" 2>/dev/null || echo 000)"
  if [ "$code" = "404" ]; then
    echo "  ⚠  A server is running on :$PORT but has no /beacon — RESTART it to load the new endpoint."
    echo
  elif [ "$code" = "000" ]; then
    echo "  ⚠  No server detected on :$PORT — start the web server before relying on the beacon."
    echo
  fi
fi

# ---- build with creds injected at build time (kept out of git) ---------------
# command-line -D overrides the placeholders in platformio.ini (warnings are cosmetic).
export PLATFORMIO_BUILD_FLAGS="-DWATCH_WIFI_SSID=\"$SSID\" -DWATCH_WIFI_PASS=\"$PASS\" -DSOS_GATEWAY_URL=\"$SOS_URL\" -DBEACON_GATEWAY_URL=\"$BEACON_URL\" -DTELEMETRY_GATEWAY_URL=\"$TELEMETRY_URL\""

echo "Building + flashing node-gateway ..."
ARGS=(run -e node-gateway -t upload)
[ -n "$UPLOAD_PORT" ] && ARGS+=(--upload-port "$UPLOAD_PORT")

# Free the port from a stray serial reader first.
pkill -f 'device monitor' 2>/dev/null || true
pkill -f 'cat /dev/cu'    2>/dev/null || true

# Hide the cosmetic macro-redefinition warnings; surface everything else.
if "$PIO" "${ARGS[@]}" 2>&1 | grep -avE '"(WATCH_WIFI_SSID|WATCH_WIFI_PASS|SOS_GATEWAY_URL|BEACON_GATEWAY_URL|TELEMETRY_GATEWAY_URL)" redefined|location of the previous|<command-line>'; then :; fi

echo
echo "Done. Next:"
echo "  1. Ensure the web server is running on :$PORT (restart it if endpoints were just added)."
echo "  2. Watch joins '$SSID' on boot: pulls /beacon (~8s) and POSTs telemetry (~15s)."
echo "  3. Admin dashboard (all watches, live):  http://$IP:$PORT/"
echo "  4. Demo beds filling up:  curl -X POST http://$IP:$PORT/beacon -d '{\"beds\":3}' -H 'Content-Type: application/json'"
echo "  5. Live serial (your own terminal):  $PIO device monitor -e node-gateway"
