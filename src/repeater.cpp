/**********************************************************************************
 *  HAVEN  ::  REPEATER FIRMWARE  (v1)
 *  --------------------------------------------------------------------------
 *  A cheap, mains/USB- or solar-powered range extender. It has NO display, NO
 *  resources of its own, and NO battery concerns. Its only job is to make the
 *  mesh bigger: when a wearable is too far from any beacon, repeaters bucket-
 *  brigade the frames across the gap.
 *
 *  ----------------------------------------------------------------------------
 *  HOW THE FLOOD WORKS  (controlled flooding, not a routing table)
 *  ----------------------------------------------------------------------------
 *    1. Hear any valid mesh frame (update / request / ack).
 *    2. DEDUP by message id — if we've already relayed this id, drop it. This
 *       is what stops broadcast storms / infinite loops between repeaters.
 *    3. Decrement TTL. If it hits 0, drop it (bounds how far a frame travels).
 *    4. Re-broadcast the frame with the lowered TTL.
 *
 *  Because every device shares the dedup + TTL rules, a frame ripples outward
 *  exactly once per repeater and then dies. Drop a few of these between a far
 *  encampment and a shelter and SOS requests still get through.
 *
 *  Deploy density: place repeaters so each is within ~radio range of the next.
 *  Indoors that's ~30–50 m; outdoors line-of-sight much more.
 *********************************************************************************/

#include "haven_mesh.h"
#include "haven_frame.h"
#include <WiFi.h>
#include <esp_wifi.h>
#include <ArduinoJson.h>

#define PIN_STATUS_LED  2

// ============================================================================
//  FORWARD DECLARATIONS
// ============================================================================
void onDataRecv(const uint8_t *mac, const uint8_t *data, int len);

// ============================================================================
//  RECEIVE — validate, dedup, decrement TTL, re-flood
// ============================================================================
void onDataRecv(const uint8_t *mac, const uint8_t *data, int len) {
  if (len <= 0 || len >= JSON_DOC_SIZE) return;

  char buf[JSON_DOC_SIZE];
  memcpy(buf, data, len);
  buf[len] = '\0';

  // ---- Authenticate: only relay frames carrying a valid HMAC. --------------
  // This also gives us ttl (outside the signature) and the verified json blob.
  int ttl; char *json;
  if (!frameParse(buf, ttl, &json)) return;

  StaticJsonDocument<JSON_DOC_SIZE> doc;
  if (deserializeJson(doc, json)) return;
  if ((doc["v"] | 0) != HAVEN_PROTO_VERSION) return;

  uint32_t msgId = doc["id"] | 0UL;

  // ---- Loop prevention: never relay a frame id we've already relayed. ------
  if (meshSeenRAM(msgId)) return;

  // ---- TTL bound: stop the ripple after MESH_DEFAULT_TTL hops. -------------
  if (ttl <= 1) {
    Serial.print(F("[RELAY] id=")); Serial.print(msgId);
    Serial.println(F(" TTL expired — dropping."));
    return;
  }

  // ---- Re-flood with TTL-1. Because ttl lives OUTSIDE the HMAC and the json
  //      payload is byte-for-byte unchanged, we just re-frame the SAME verified
  //      json with the decremented ttl — no re-signing, no re-serializing. -----
  char out[JSON_DOC_SIZE];
  int outLen = frameBuild(out, sizeof(out), ttl - 1, json);
  if (outLen < 0) return;
  esp_now_send(BROADCAST_MAC, (const uint8_t *)out, outLen);

  Serial.print(F("[RELAY] id="));   Serial.print(msgId);
  Serial.print(F(" type="));        Serial.print((const char *)(doc["type"] | "?"));
  Serial.print(F(" ttl "));         Serial.print(ttl);
  Serial.print(F("->"));            Serial.print(ttl - 1);
  Serial.print(F(" from "));        printMac(mac); Serial.println();

  // Quick LED wink so you can see the mesh moving traffic.
  digitalWrite(PIN_STATUS_LED, HIGH); delay(8); digitalWrite(PIN_STATUS_LED, LOW);
}

// ============================================================================
//  ARDUINO ENTRY POINTS
// ============================================================================
void setup() {
  Serial.begin(115200);
  delay(100);
  pinMode(PIN_STATUS_LED, OUTPUT); digitalWrite(PIN_STATUS_LED, LOW);

  Serial.println();
  Serial.println(F("=================================================="));
  Serial.println(F("  HAVEN REPEATER (v1) — BOOT"));
  Serial.println(F("=================================================="));

  WiFi.mode(WIFI_STA);
  WiFi.disconnect();
  esp_wifi_set_channel(ESPNOW_CHANNEL, WIFI_SECOND_CHAN_NONE);
  Serial.print(F("[INIT] Repeater MAC: ")); Serial.println(WiFi.macAddress());

  if (esp_now_init() != ESP_OK) {
    Serial.println(F("[ERROR] esp_now_init() failed. Restarting in 3s..."));
    delay(3000); ESP.restart();
  }

  esp_now_peer_info_t peer = {};
  memcpy(peer.peer_addr, BROADCAST_MAC, 6);
  peer.channel = ESPNOW_CHANNEL;
  peer.encrypt = false;
  if (esp_now_add_peer(&peer) != ESP_OK) {
    Serial.println(F("[ERROR] Failed to add broadcast peer. Restarting in 3s..."));
    delay(3000); ESP.restart();
  }

  esp_now_register_recv_cb(onDataRecv);
  Serial.println(F("[INIT] Repeater online — flooding valid frames."));
}

void loop() {
  // All work happens in the RX callback; nothing to do here.
  delay(100);
}
