# HAVEN Phone NFC Resource Assistant

When an iPhone taps the watch, the PN532 hands over an NDEF URL and iOS opens it:

```
https://<your-host>/fs?id=<nodeId>&b=<balanceCents>&s=<hmac8>
```

This `web/` app serves that page and turns the tap into a multilingual resource finder that runs on a free, open LLM. It points people at shelters, meals, and clinics, tells them where the EBT or SNAP balance actually works, and does it all with voice in and out. The same Flask server also powers the fleet dashboard described in the top-level README, so a single process covers both the wearer app and the staff view.

```
┌────────┐  NFC tap   ┌────────────┐  HTTPS   ┌──────────────┐  OpenAI-compatible
│ Watch  │──────────▶ │  iPhone    │────────▶ │ this Flask   │────────────▶ free LLM
│ (PN532)│  NDEF URL  │  Safari    │  /fs     │ app (server) │   (Ollama/Groq/Gemini)
└────────┘            └────────────┘          └──────────────┘
```

Why a web page and not an iOS app? Any iPhone can read an NFC tag and open a URL with no App Store trip and no install, so the watch plays the tag, the phone reads it, and this page is what comes up. The LLM key, if there is one, and the mesh PSK both stay on the server and never reach the phone.

## 1. Pick a free AI backend

Any OpenAI-compatible endpoint works. Pick whichever suits you:

| Backend | Cost | Setup | Env |
|---------|------|-------|-----|
| **Ollama** (default) | Free, local, offline | Install from [ollama.com](https://ollama.com), then `ollama run llama3.2` | none, defaults to localhost |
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

MiniMax also runs its own OpenAI-compatible platform at [platform.minimax.io](https://platform.minimax.io) if you'd rather use a direct key. Set `LLM_BASE_URL` and `LLM_MODEL` per their docs.

## 2. Run the server

```bash
cd web
python3 -m venv .venv && source .venv/bin/activate
pip install -r requirements.txt

export HAVEN_PSK='HAVEN-Mesh-PSK-CHANGE-ME!!!!!!!!'   # must match firmware HAVEN_PSK
python server.py            # http://localhost:8000
```

To confirm the backend is wired up, hit `curl localhost:8000/healthz`.

## 3. Open a token URL to test

The signature has to match the one computed from `HAVEN_PSK`, so generate a valid one:

```bash
python3 - <<'PY'
import hmac, hashlib, os
psk = os.environ.get("HAVEN_PSK","HAVEN-Mesh-PSK-CHANGE-ME!!!!!!!!").encode()
nid, cents = "N-1A2B3C", "5000"
sig = hmac.new(psk, f"{nid}|{cents}".encode(), hashlib.sha256).digest()[:8].hex()
print(f"http://localhost:8000/fs?id={nid}&b={cents}&s={sig}")
PY
```

Open that URL in a browser or on a phone and you'll see the verified balance, then you can chat with or talk to the assistant.

To demo without the watch, `make_link.py` prints the exact signed URL the watch would present, plus a QR code:

```bash
python make_link.py --id N-1A2B3C --balance 75.00          # local browser test
python make_link.py --host https://abc123.ngrok.app        # for a real phone tap
```

Open the URL or scan the QR. You can also write the URL onto a blank NTAG sticker with a free phone app like "NFC Tools" (Write, then URL). Tapping that sticker opens the assistant exactly the way tapping the watch would. Run `pip install qrcode` first if you want the scannable QR in the terminal.

## Connecting the real watch

The firmware builds the URL host from `HAVEN_FS_HOST` in `src/main.cpp`, which defaults to `haven.gov`. Point it at your deployment, and remember iOS only opens https NFC URLs in the background:

```ini
# platformio.ini, [env:node] build_flags
-D HAVEN_FS_HOST='"haven-xyz.example.com"'
```

For a quick demo, expose localhost over HTTPS with `ngrok http 8000` or a Cloudflare Tunnel and use that hostname.

## Token verification

The page itself is untrusted, so the server re-verifies the HMAC on every request that leans on the balance. It computes the signature exactly the way the firmware does (`havenHmac8Hex` in `include/haven_frame.h`):

```
s = HMAC_SHA256(HAVEN_PSK, f"{id}|{balanceCents}").digest()[:8].hex()
```

`/api/chat` only trusts the balance when the token re-verifies, so a tampered `b` fails the signature and gets ignored. Real redemption and deduction should happen server-side against an actual benefits backend. This demo only reads the signed balance, and the watch never deducts anything locally.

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
resources.json   the only places the assistant may recommend (edit for your area)
templates/
  index.html     mobile web app: balance, chat, voice, language selector
requirements.txt flask + requests (no paid SDK)
```

A couple of things worth knowing. The resources are a small JSON list the model is told to stick to, so it won't invent an address that doesn't exist, and you should swap in your city's real data. On privacy, the assistant never asks for a name, an SSN, or immigration status, and nobody needs an account to get help. Production hardening isn't done here, so before real use you'd want HTTPS, rate limits on `/api/*`, a rotated `HAVEN_PSK`, and `/api/verify` wired to an actual benefits backend.
