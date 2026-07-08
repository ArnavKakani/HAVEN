# HAVEN — Phone NFC Resource Assistant

When an iPhone taps the watch, the PN532 presents an NDEF URL and iOS opens it:

```
https://<your-host>/fs?id=<nodeId>&b=<balanceCents>&s=<hmac8>
```

This `web/` app serves that page and turns the tap into an **LLM-powered,
multilingual resource finder** (shelters, meals, clinics, where the EBT/SNAP
balance can be used) — with voice in/out. It runs on a **free, open LLM**.

```
┌────────┐  NFC tap   ┌────────────┐  HTTPS   ┌──────────────┐  OpenAI-compatible
│ Watch  │──────────▶ │  iPhone    │────────▶ │ this Flask   │────────────▶ free LLM
│ (PN532)│  NDEF URL  │  Safari    │  /fs     │ app (server) │   (Ollama/Groq/Gemini)
└────────┘            └────────────┘          └──────────────┘
```

## Why a web app (not an iOS app)
Apple lets any iPhone read NFC tags and open a URL — no App Store, no install.
The watch is the tag; the phone is the reader; this page is what opens. The
**LLM key (if any) and the mesh PSK never leave the server**.

## 1. Pick a free AI backend
Any OpenAI-compatible endpoint works. Choose one:

| Backend | Cost | Setup | Env |
|---------|------|-------|-----|
| **Ollama** (default) | Free, local, offline | Install from [ollama.com](https://ollama.com), then `ollama run llama3.2` | *(none — defaults to localhost)* |
| **MiniMax M2** (OpenRouter) | Free cloud | Free key at [openrouter.ai/keys](https://openrouter.ai/keys) | `LLM_BASE_URL`, `LLM_API_KEY`, `LLM_MODEL` |
| **Groq** | Free cloud, very fast | Free key at [console.groq.com](https://console.groq.com) | `LLM_BASE_URL`, `LLM_API_KEY`, `LLM_MODEL` |
| **Google Gemini** | Free cloud | Free key at [aistudio.google.com](https://aistudio.google.com) | `LLM_BASE_URL`, `LLM_API_KEY`, `LLM_MODEL` |

```bash
# MiniMax M2 via OpenRouter (free)
export LLM_BASE_URL=https://openrouter.ai/api/v1
export LLM_API_KEY=sk-or-...
export LLM_MODEL=minimax/minimax-m2      # use a ":free" variant if OpenRouter lists one

# Groq example
export LLM_BASE_URL=https://api.groq.com/openai/v1
export LLM_API_KEY=gsk_...
export LLM_MODEL=llama-3.3-70b-versatile

# Gemini example
export LLM_BASE_URL=https://generativelanguage.googleapis.com/v1beta/openai
export LLM_API_KEY=...
export LLM_MODEL=gemini-2.0-flash
```

> MiniMax also runs its own OpenAI-compatible platform ([platform.minimax.io](https://platform.minimax.io)) —
> set `LLM_BASE_URL`/`LLM_MODEL` per their docs if you prefer a direct key.

## 2. Run the server
```bash
cd web
python3 -m venv .venv && source .venv/bin/activate
pip install -r requirements.txt

export HAVEN_PSK='HAVEN-Mesh-PSK-CHANGE-ME!!!!!!!!'   # MUST match firmware HAVEN_PSK
python server.py            # http://localhost:8000
```

Check the backend is wired up: `curl localhost:8000/healthz`.

## 3. Open a token URL to test
The signature must match (computed from `HAVEN_PSK`). Generate one:

```bash
python3 - <<'PY'
import hmac, hashlib, os
psk = os.environ.get("HAVEN_PSK","HAVEN-Mesh-PSK-CHANGE-ME!!!!!!!!").encode()
nid, cents = "N-1A2B3C", "5000"
sig = hmac.new(psk, f"{nid}|{cents}".encode(), hashlib.sha256).digest()[:8].hex()
print(f"http://localhost:8000/fs?id={nid}&b={cents}&s={sig}")
PY
```

Open that URL in a browser (or phone). You'll see the verified balance, then
chat / talk to the assistant.

### Demo without the watch (fake the NFC tap)
`make_link.py` prints the exact signed URL the watch would present, plus a QR:

```bash
python make_link.py --id N-1A2B3C --balance 75.00          # local browser test
python make_link.py --host https://abc123.ngrok.app        # for a real phone tap
```

Then either open the URL / scan the QR, **or** write the URL to a blank NTAG NFC
sticker with a free phone app (e.g. "NFC Tools" → Write → URL). Tapping the
sticker opens the assistant in the background — identical to tapping the watch.
(`pip install qrcode` to get a scannable QR in the terminal.)

## Connecting the real watch
The firmware builds the URL host from `HAVEN_FS_HOST` in `src/main.cpp`
(default `haven.gov`). Point it at your deployment — iOS only opens **https**
NFC URLs in the background:

```ini
# platformio.ini, [env:node] build_flags
-D HAVEN_FS_HOST='"haven-xyz.example.com"'
```

For a quick demo, expose localhost over HTTPS with `ngrok http 8000` (or
Cloudflare Tunnel) and use that hostname.

## Token verification
The page is untrusted, so the server re-verifies the HMAC on every request that
uses the balance. The signature is computed exactly as the firmware does
(`havenHmac8Hex` in `include/haven_frame.h`):

```
s = HMAC_SHA256(HAVEN_PSK, f"{id}|{balanceCents}").digest()[:8].hex()
```

`/api/chat` only trusts the balance if the token re-verifies — a tampered `b`
fails the signature and is ignored. Redemption/deduction should happen
**server-side** against a real benefits backend; this demo only *reads* the
signed balance (the watch never deducts locally).

## Endpoints
| Route | Method | Purpose |
|-------|--------|---------|
| `/fs` | GET | the mobile web app |
| `/api/verify?id=&b=&s=` | GET | verify token, return balance |
| `/api/chat` | POST | stream a reply (`{messages, lang, token}`) |
| `/healthz` | GET | which LLM backend is configured |

## Files
```
server.py        Flask: token verify + OpenAI-compatible streaming proxy
resources.json   the ONLY places the assistant may recommend (edit for your area)
templates/
  index.html     mobile web app: balance, chat, voice, language selector
requirements.txt flask + requests (no paid SDK)
```

## Notes
- **Resources** are a small JSON list the model is told never to deviate from
  (no invented addresses). Swap in your city's real data.
- **Privacy**: the assistant never asks for name, SSN, or immigration status —
  no account needed to get help.
- Production hardening (not done here): HTTPS, rate-limit `/api/*`, rotate
  `HAVEN_PSK`, wire `/api/verify` to a real benefits backend.
