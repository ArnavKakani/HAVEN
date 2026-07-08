/**********************************************************************************
 *  HAVEN  ::  AUTHENTICATED FRAMING  (HMAC-SHA256)
 *  --------------------------------------------------------------------------
 *  ESP-NOW broadcast frames are unauthenticated — anyone with a $3 ESP32 could
 *  forge a beacon "update" (send people to a shelter that's full) or spoof/replay
 *  an SOS. This layer wraps every mesh payload in a keyed authentication tag so
 *  only holders of the shared pre-shared key (PSK) can produce frames our devices
 *  will accept.
 *
 *  WIRE FORMAT (text, <=250 bytes for ESP-NOW):
 *
 *        <ttl>|<hmac16hex>|<json>
 *
 *      ttl       — remaining mesh hops. OUTSIDE the signed blob ON PURPOSE: a
 *                  repeater must decrement it every hop, and keeping it unsigned
 *                  means repeaters never have to re-sign (they don't even need to
 *                  re-serialize). Worst case an attacker tweaks ttl = a tiny
 *                  flooding nuisance; the actual CONTENT stays authenticated.
 *      hmac16hex — first 8 bytes of HMAC-SHA256(PSK, json), hex-encoded (16 chars).
 *                  Truncation to 64 bits is plenty to stop forgery on a LAN-scale
 *                  mesh while leaving room under the 250-byte cap.
 *      json      — the message itself (the EXACT bytes the HMAC was computed over,
 *                  so verification never depends on re-serialization order).
 *
 *  Because a valid HMAC already proves network membership, the old plaintext
 *  "net" magic-id field is gone (saves ~14 bytes too).
 *
 *  >>> KEY MANAGEMENT <<<
 *  The PSK below is a PLACEHOLDER. Before any real deployment: generate a random
 *  32-byte key, share it ONLY with your devices, and DO NOT commit the real key.
 *  Recommended: move the key to include/haven_key.h (git-ignored) and #include
 *  it here, or inject via a build flag. The Python laptop-host script does NOT
 *  need this key — it talks BLE/WiFi (host mode), not ESP-NOW.
 *********************************************************************************/

#pragma once
#include <Arduino.h>
#include <string.h>
#include "mbedtls/md.h"

// ---- 32-byte pre-shared key (CHANGE ME — see KEY MANAGEMENT note above) -----
static const uint8_t HAVEN_PSK[32] = {  // ASCII "HAVEN-Mesh-PSK-CHANGE-ME!!!!!!!!"
  0x48, 0x41, 0x56, 0x45, 0x4e, 0x2d, 0x4d, 0x65,
  0x73, 0x68, 0x2d, 0x50, 0x53, 0x4b, 0x2d, 0x43,
  0x48, 0x41, 0x4e, 0x47, 0x45, 0x2d, 0x4d, 0x45,
  0x21, 0x21, 0x21, 0x21, 0x21, 0x21, 0x21, 0x21
};
#define HAVEN_PSK_LEN 32

// ============================================================================
//  HMAC-SHA256 -> first 8 bytes, hex (uses the ESP32's built-in mbedTLS)
// ============================================================================
static inline void havenHmac8Hex(const char *msg, size_t len, char outHex[17]) {
  unsigned char mac[32];
  const mbedtls_md_info_t *info = mbedtls_md_info_from_type(MBEDTLS_MD_SHA256);
  mbedtls_md_context_t ctx;
  mbedtls_md_init(&ctx);
  mbedtls_md_setup(&ctx, info, 1 /* HMAC */);
  mbedtls_md_hmac_starts(&ctx, HAVEN_PSK, HAVEN_PSK_LEN);
  mbedtls_md_hmac_update(&ctx, (const unsigned char *)msg, len);
  mbedtls_md_hmac_finish(&ctx, mac);
  mbedtls_md_free(&ctx);

  static const char *hexd = "0123456789abcdef";
  for (int i = 0; i < 8; i++) {
    outHex[i * 2]     = hexd[mac[i] >> 4];
    outHex[i * 2 + 1] = hexd[mac[i] & 0x0F];
  }
  outHex[16] = '\0';
}

// ============================================================================
//  BUILD  — wrap json into "<ttl>|<hmac>|<json>". Returns length, or -1 if it
//           would overflow `outsz` (i.e. exceed the ESP-NOW frame budget).
// ============================================================================
static inline int frameBuild(char *out, int outsz, int ttl, const char *json) {
  char mac[17];
  havenHmac8Hex(json, strlen(json), mac);
  int n = snprintf(out, outsz, "%d|%s|%s", ttl, mac, json);
  if (n <= 0 || n >= outsz) return -1;
  return n;
}

// ============================================================================
//  PARSE + VERIFY  — splits `buf` IN PLACE (must be NUL-terminated). On success
//  sets ttl and points *json at the verified payload. Returns false on any
//  malformed frame OR HMAC mismatch (forgery / corruption / wrong key).
// ============================================================================
static inline bool frameParse(char *buf, int &ttl, char **json) {
  char *p1 = strchr(buf, '|');        if (!p1) return false;
  *p1 = '\0';
  char *p2 = strchr(p1 + 1, '|');     if (!p2) return false;
  *p2 = '\0';

  ttl = atoi(buf);
  const char *macRecv = p1 + 1;
  char *payload       = p2 + 1;
  if (strlen(macRecv) != 16) return false;

  char macCalc[17];
  havenHmac8Hex(payload, strlen(payload), macCalc);

  // Constant-time compare (don't early-out on the first differing nibble).
  uint8_t diff = 0;
  for (int i = 0; i < 16; i++) diff |= (uint8_t)(macRecv[i] ^ macCalc[i]);
  if (diff != 0) return false;

  *json = payload;
  return true;
}
