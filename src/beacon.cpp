/**********************************************************************************
 *  HAVEN  ::  STATIONARY BEACON FIRMWARE  (v2)
 *  --------------------------------------------------------------------------
 *  Mains/USB-powered fixed installation at a resource site (shelter, food bank,
 *  warming center). Never deep-sleeps. Two jobs:
 *
 *    1. BROADCAST a "update" payload every few seconds describing live
 *       resources, so any wearable in range hears it.
 *    2. LISTEN for "request" (SOS) frames from wearables, alert on-site staff,
 *       and send an "ack" back so the wearable can confirm delivery to the user.
 *
 *  ----------------------------------------------------------------------------
 *  WHAT'S NEW vs v1  (all marked inline)
 *  ----------------------------------------------------------------------------
 *    [+] Shared protocol: network magic-id, versioning, msg-id dedup, TTL
 *    [+] Sends ACKs back to requesting nodes (closes the SOS loop)
 *    [+] Battery/low-batt awareness in the staff alert
 *    [+] Status LED heartbeat; richer staff-alert banner
 *    [+] TX send-status callback logging
 *********************************************************************************/

#include "haven_mesh.h"
#include "haven_frame.h"
#include <WiFi.h>
#include <esp_wifi.h>
#include <ArduinoJson.h>

// ============================================================================
//  CONFIG  (>>> INTEGRATION POINTS marked for real data sources <<<)
// ============================================================================
static const char *SITE_LOCATION = "Shelter A";
static int         g_beds        = 14;        // mocked; mutated to simulate use
static const char *SITE_FOOD     = "Yes";

#define BROADCAST_INTERVAL_MS  5000
#define PIN_STATUS_LED         2

uint32_t g_lastBroadcastMs = 0;

// ============================================================================
//  FORWARD DECLARATIONS
// ============================================================================
void onDataRecv(const uint8_t *mac, const uint8_t *data, int len);
void onDataSent(const uint8_t *mac, esp_now_send_status_t status);
void broadcastUpdate();
void sendAck(uint32_t requestId);

// ============================================================================
//  RECEIVE — handle wearable SOS requests, ACK them, alert staff
// ============================================================================
void onDataRecv(const uint8_t *mac, const uint8_t *data, int len) {
  if (len <= 0 || len >= JSON_DOC_SIZE) return;

  char buf[JSON_DOC_SIZE];
  memcpy(buf, data, len);
  buf[len] = '\0';

  // ---- Authenticate first: drop any frame without a valid HMAC. ------------
  int ttl; char *json;
  if (!frameParse(buf, ttl, &json)) return;

  StaticJsonDocument<JSON_DOC_SIZE> doc;
  if (deserializeJson(doc, json)) return;

  // Version check + dedup (a request may arrive directly AND via repeater).
  if ((doc["v"] | 0) != HAVEN_PROTO_VERSION) return;

  uint32_t msgId = doc["id"] | 0UL;
  const char *type = doc["type"] | "";
  // Accept both "sos" (watch firmware) and "request" (legacy node) frames.
  if (strcmp(type, "sos") != 0 && strcmp(type, "request") != 0) return;
  if (meshSeenRAM(msgId)) return;             // already handled this SOS

  const char *userId   = doc["user_id"] | "UNKNOWN";
  const char *needs    = doc["needs"]   | "unspecified";
  const char *reason   = doc["reason"]  | "button";
  int         batt     = doc["batt"]    | -1;
  bool        lowBatt  = doc["low_batt"] | false;
  uint32_t    steps    = doc["steps"]   | 0UL;
  const char *lastBcn  = doc["last_beacon"] | "unknown";
  bool        hasGps   = doc.containsKey("lat") && doc.containsKey("lon");

  // ---- STAFF ALERT (mocked to Serial) --------------------------------------
  //  >>> INTEGRATION POINT: drive a buzzer/LED tower, push to a staff tablet
  //      over BLE/serial, or log to SD here. A reason=="fall" should escalate. <<<
  Serial.println();
  Serial.println(F("  ************************************************"));
  if (strcmp(reason, "fall") == 0)
    Serial.println(F("  *        !! FALL-TRIGGERED SOS  !!             *"));
  else
    Serial.println(F("  *           INCOMING SOS / REQUEST             *"));
  Serial.println(F("  ************************************************"));
  Serial.print  (F("  *  From node : ")); Serial.println(userId);
  Serial.print  (F("  *  Reason    : ")); Serial.println(reason);
  Serial.print  (F("  *  Needs     : ")); Serial.println(needs);
  Serial.print  (F("  *  Battery   : "));
  if (batt >= 0) { Serial.print(batt); Serial.print(F("%")); } else { Serial.print(F("n/a")); }
  Serial.println(lowBatt ? F("  [LOW BATTERY!]") : F(""));
  Serial.print  (F("  *  Steps     : ")); Serial.println(steps);
  Serial.print  (F("  *  Location  : "));
  if (hasGps) { Serial.print(F("GPS ")); Serial.print((double)doc["lat"], 5); Serial.print(F(",")); Serial.print((double)doc["lon"], 5); }
  else        { Serial.print(F("near ")); Serial.print(lastBcn); }
  Serial.println();
  Serial.print  (F("  *  Radio src : ")); printMac(mac); Serial.println();
  Serial.println(F("  ************************************************"));
  Serial.println();

  // Blink the status LED to physically flag the alert at the desk.
  for (int i = 0; i < 4; i++) {
    digitalWrite(PIN_STATUS_LED, HIGH); delay(60);
    digitalWrite(PIN_STATUS_LED, LOW);  delay(60);
  }

  // ---- Close the loop: ACK the wearable so it can confirm delivery. --------
  sendAck(msgId);
}

// ============================================================================
//  TX SEND-STATUS CALLBACK  (optional diagnostics)
// ============================================================================
void onDataSent(const uint8_t *mac, esp_now_send_status_t status) {
  // Broadcasts always report SUCCESS at the MAC layer (no ACK frame), so this is
  // mainly useful for unicast diagnostics / link health. Kept quiet by default.
  // Serial.print(F("[TX] status=")); Serial.println(status == ESP_NOW_SEND_SUCCESS ? "OK" : "FAIL");
}

// ============================================================================
//  SEND ACK  (beacon -> the node that requested)
// ============================================================================
void sendAck(uint32_t requestId) {
  StaticJsonDocument<JSON_DOC_SIZE> doc;
  doc["v"]        = HAVEN_PROTO_VERSION;
  doc["type"]     = "ack";
  doc["id"]       = meshNewMsgId();      // the ACK's own id (for repeater dedup)
  doc["ack_id"]   = requestId;           // which request we're acknowledging
  doc["location"] = SITE_LOCATION;

  char json[200];
  serializeJson(doc, json, sizeof(json));
  char out[JSON_DOC_SIZE];
  int len = frameBuild(out, sizeof(out), MESH_DEFAULT_TTL, json);   // sign + frame
  if (len < 0) { Serial.println(F("[ACK] Frame too large!")); return; }

  // Send a few times — the node only listens for a short ACK window.
  for (int i = 0; i < 3; i++) {
    esp_now_send(BROADCAST_MAC, (const uint8_t *)out, len);
    delay(30);
  }
  Serial.print(F("[ACK] Sent ack for request id ")); Serial.println(requestId);
}

// ============================================================================
//  BROADCAST RESOURCE UPDATE
// ============================================================================
void broadcastUpdate() {
  StaticJsonDocument<JSON_DOC_SIZE> doc;
  doc["v"]        = HAVEN_PROTO_VERSION;
  doc["type"]     = "update";
  doc["id"]       = meshNewMsgId();
  doc["location"] = SITE_LOCATION;
  doc["beds"]     = g_beds;
  doc["food"]     = SITE_FOOD;
  // millis()/1000 is a stand-in clock. >>> INTEGRATION POINT: read a real epoch
  // from a DS3231 RTC so nodes can show true data age. <<<
  doc["ts"]       = (uint32_t)(millis() / 1000);

  char json[200];
  serializeJson(doc, json, sizeof(json));
  char out[JSON_DOC_SIZE];
  int len = frameBuild(out, sizeof(out), MESH_DEFAULT_TTL, json);   // sign + frame
  if (len < 0) { Serial.println(F("[BEACON] Frame too large!")); return; }
  esp_err_t res = esp_now_send(BROADCAST_MAC, (const uint8_t *)out, len);

  Serial.print(F("[BEACON] Update: ")); Serial.print(out);
  Serial.println(res == ESP_OK ? F("  -> queued") : F("  -> SEND FAILED"));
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
  Serial.println(F("  HAVEN STATIONARY BEACON (v2) — BOOT"));
  Serial.print  (F("  Site: ")); Serial.println(SITE_LOCATION);
  Serial.println(F("=================================================="));

  WiFi.mode(WIFI_STA);
  WiFi.disconnect();
  esp_wifi_set_channel(ESPNOW_CHANNEL, WIFI_SECOND_CHAN_NONE);
  Serial.print(F("[INIT] Beacon MAC: ")); Serial.println(WiFi.macAddress());

  // Mains-powered: on init failure, restart instead of sleeping.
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
  esp_now_register_send_cb(onDataSent);
  Serial.println(F("[INIT] Beacon online — broadcasting + listening."));
}

void loop() {
  uint32_t now = millis();
  if (now - g_lastBroadcastMs >= BROADCAST_INTERVAL_MS) {
    g_lastBroadcastMs = now;

    // ---- Simulate occupancy so the node's display visibly changes. ----------
    //  >>> INTEGRATION POINT: replace with a real bed-count input (staff
    //      console over serial/BLE, facility API, occupancy sensor). <<<
    if (g_beds > 0) g_beds--; else g_beds = 14;

    digitalWrite(PIN_STATUS_LED, HIGH);   // brief heartbeat blink
    broadcastUpdate();
    digitalWrite(PIN_STATUS_LED, LOW);
  }
  delay(20);   // yield to the Wi-Fi/ESP-NOW task so RX stays responsive
}
