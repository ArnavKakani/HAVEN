#!/usr/bin/env python3
"""
make_link.py — make a HAVEN food-stamp link (and QR) WITHOUT the watch.

The signed URL this prints is byte-for-byte what the watch's PN532 would present
over NFC. Use it to fake the tap for a demo:

  • open the URL in a browser, or scan the QR, or
  • write the URL to a cheap blank NFC sticker (NTAG213/215) with a free phone
    app — then an iPhone tap opens the resource assistant in the background,
    exactly like tapping the real watch.

Usage:
  python make_link.py                              # defaults: N-DEMO01, $50.00
  python make_link.py --id N-1A2B3C --balance 75.00
  python make_link.py --host https://abc123.ngrok.app   # for a real phone tap
  HAVEN_FS_HOST=https://abc123.ngrok.app python make_link.py

The HAVEN_PSK env var MUST match the server's (and the firmware's) — default is
the firmware placeholder. The web server must be reachable at --host.
"""

import argparse
import hashlib
import hmac
import os


def sign(psk: bytes, node_id: str, cents: int) -> str:
    """First 8 bytes of HMAC-SHA256(PSK, "<id>|<cents>"), hex — same as firmware."""
    return hmac.new(psk, f"{node_id}|{cents}".encode(), hashlib.sha256).digest()[:8].hex()


def main():
    ap = argparse.ArgumentParser(description="Generate a signed HAVEN food-stamp link + QR.")
    ap.add_argument("--host", default=os.environ.get("HAVEN_FS_HOST", "http://localhost:8000"),
                    help="web host (use your https tunnel for a real phone tap)")
    ap.add_argument("--id", default="N-DEMO01", help="node id shown on the card")
    ap.add_argument("--balance", default="50.00",
                    help="dollars (e.g. 75.00) or cents with a 'c' suffix (e.g. 7500c)")
    args = ap.parse_args()

    psk = os.environ.get("HAVEN_PSK", "HAVEN-Mesh-PSK-CHANGE-ME!!!!!!!!").encode("utf-8")
    b = args.balance.strip().lower()
    cents = int(b[:-1]) if b.endswith("c") else round(float(b) * 100)

    host = args.host.rstrip("/")
    if not host.startswith("http"):
        host = "https://" + host
    url = f"{host}/fs?id={args.id}&b={cents}&s={sign(psk, args.id, cents)}"

    print(f"\nHAVEN food-stamp link  (id={args.id}, balance=${cents/100:.2f}):\n")
    print("  " + url + "\n")

    try:
        import qrcode
        qr = qrcode.QRCode(border=1)
        qr.add_data(url)
        qr.make()
        qr.print_ascii(invert=True)
        try:
            qrcode.make(url).save("haven_link.png")
            print("\nSaved QR image -> haven_link.png")
        except Exception:
            pass
    except ImportError:
        print("(tip: `pip install qrcode` to print a scannable QR here)")

    print("""
Fake the watch tap on an iPhone:
  • Quick demo:  open the URL above, or scan the QR.
  • Real NFC:    write the URL to a blank NTAG NFC sticker using a free app
                 (e.g. "NFC Tools" -> Write -> Add a record -> URL/URI).
                 Tapping the sticker then opens the assistant in the background.

Notes:
  • For a real phone tap the host must be a public **https** URL (e.g. ngrok),
    not http://localhost — pass --host or set HAVEN_FS_HOST.
  • HAVEN_PSK here must equal the server's, and the server must be running.
""")


if __name__ == "__main__":
    main()
