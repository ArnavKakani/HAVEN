/**********************************************************************************
 *  HAVEN  ::  LAPTOP HOST MODE  (BLE + WiFi)
 *  --------------------------------------------------------------------------
 *  A deep-sleeping watch and an always-connected host are fundamentally at odds:
 *  a live BLE/WiFi link needs the radio (and CPU) up continuously. So host mode
 *  is a DISTINCT, EXPLICIT, AWAKE state — not something that runs during the
 *  normal sleep/sync cycle. The user enters it deliberately (long-press the
 *  button, or dock the watch), a laptop connects, and the watch leaves host mode
 *  (back to deep sleep) on disconnect or an idle timeout.
 *
 *  What the laptop can do while connected:
 *     • READ live telemetry — steps, battery %, last beacon, firmware version.
 *     • WRITE config as JSON — e.g. {"sleep_min":10,"privacy":1} — persisted to
 *       NVS so it survives reflashes/power cycles.
 *
 *  Two transports, both optional via build flags:
 *     ENABLE_BLE_HOST  — NimBLE GATT service (low power, quick control). Needs
 *                        the h2zero/NimBLE-Arduino library.
 *     ENABLE_WIFI_HOST — SoftAP + a line-based TCP server on :3333 for a richer
 *                        stream / scripting from the laptop (nc / python socket).
 *
 *  COEXISTENCE NOTE: ESP-NOW mesh and WiFi-STA must share one channel. Host mode
 *  does NOT run ESP-NOW concurrently (it's a config session), and we bring the
 *  SoftAP up on ESPNOW_CHANNEL, so there is no conflict.
 *
 *  Included by exactly one translation unit (main.cpp).
 *********************************************************************************/

#pragma once
#include <Arduino.h>
#include <ArduinoJson.h>
#include <Preferences.h>
#include "haven_mesh.h"
#include "haven_display.h"

// Default both transports on unless the build disabled them.
#ifndef ENABLE_BLE_HOST
#define ENABLE_BLE_HOST  1
#endif
#ifndef ENABLE_WIFI_HOST
#define ENABLE_WIFI_HOST 1
#endif

#define HOST_IDLE_TIMEOUT_MS  120000UL    // leave host mode after 2 min idle
#define HOST_AP_PASSWORD      "havenmesh123" // SoftAP WPA2 password (CHANGE ME)

// Live telemetry snapshot the host reads. main.cpp fills this via the refresher.
struct WatchTelemetry {
  const char *nodeId;
  uint32_t    steps;
  int         battery;
  const char *lastBeacon;
  int         beds;
};

// Apply a config key/value written by the host. Implemented in main.cpp so it
// can touch the real runtime settings. Returns true if the key was recognized.
bool hostApplyConfig(const char *key, JsonVariant value);

// ============================================================================
//  WiFi host (SoftAP + TCP line server)
// ============================================================================
#if ENABLE_WIFI_HOST
  #include <WiFi.h>
  static WiFiServer g_tcp(3333);

  static inline void wifiHostBegin(const char *apName) {
    WiFi.mode(WIFI_AP);
    // Pin the AP to the mesh channel so we never fight ESP-NOW for the radio.
    WiFi.softAP(apName, HOST_AP_PASSWORD, ESPNOW_CHANNEL);
    g_tcp.begin();
    g_tcp.setNoDelay(true);
    Serial.print(F("[HOST] WiFi AP '")); Serial.print(apName);
    Serial.print(F("' @ ")); Serial.print(WiFi.softAPIP());
    Serial.println(F("  (TCP :3333)"));
  }

  // Serve one connected client: stream telemetry JSON, accept config-JSON lines.
  static inline void wifiHostPump(const WatchTelemetry &t) {
    static WiFiClient client;
    if (!client || !client.connected()) {
      client = g_tcp.available();
      if (client) Serial.println(F("[HOST] TCP client connected."));
    }
    if (client && client.connected()) {
      // Push a telemetry frame each pump.
      StaticJsonDocument<200> doc;
      doc["nodeId"]     = t.nodeId;
      doc["steps"]      = t.steps;
      doc["battery"]    = t.battery;
      doc["lastBeacon"] = t.lastBeacon;
      doc["beds"]       = t.beds;
      serializeJson(doc, client);
      client.println();

      // Accept an inbound config line: {"sleep_min":10}
      if (client.available()) {
        String line = client.readStringUntil('\n');
        StaticJsonDocument<200> cfg;
        if (!deserializeJson(cfg, line)) {
          for (JsonPair kv : cfg.as<JsonObject>()) {
            bool ok = hostApplyConfig(kv.key().c_str(), kv.value());
            client.print(F("[cfg] ")); client.print(kv.key().c_str());
            client.println(ok ? F(" applied") : F(" unknown"));
          }
        }
      }
    }
  }
#endif // ENABLE_WIFI_HOST

// ============================================================================
//  BLE host (NimBLE GATT)
// ============================================================================
#if ENABLE_BLE_HOST
  #include <NimBLEDevice.h>

  // Custom 128-bit UUIDs for the HAVEN service.
  #define SVC_UUID  "d1611000-0000-1000-8000-00805f9b34fb"
  #define TELE_UUID "d1611001-0000-1000-8000-00805f9b34fb"  // notify telemetry JSON
  #define CFG_UUID  "d1611002-0000-1000-8000-00805f9b34fb"  // write config JSON

  static NimBLECharacteristic *g_teleChar = nullptr;
  static volatile bool         g_bleConnected = false;

  class HostServerCB : public NimBLEServerCallbacks {
    void onConnect(NimBLEServer *) override { g_bleConnected = true;  Serial.println(F("[HOST] BLE connected.")); }
    void onDisconnect(NimBLEServer *s) override { g_bleConnected = false; Serial.println(F("[HOST] BLE disconnected.")); s->startAdvertising(); }
  };

  class CfgCharCB : public NimBLECharacteristicCallbacks {
    void onWrite(NimBLECharacteristic *c) override {
      StaticJsonDocument<200> cfg;
      if (deserializeJson(cfg, c->getValue().c_str())) return;
      for (JsonPair kv : cfg.as<JsonObject>()) hostApplyConfig(kv.key().c_str(), kv.value());
    }
  };

  static inline void bleHostBegin(const char *name) {
    NimBLEDevice::init(name);
    NimBLEServer *server = NimBLEDevice::createServer();
    server->setCallbacks(new HostServerCB());

    NimBLEService *svc = server->createService(SVC_UUID);
    g_teleChar = svc->createCharacteristic(TELE_UUID, NIMBLE_PROPERTY::READ | NIMBLE_PROPERTY::NOTIFY);
    NimBLECharacteristic *cfg = svc->createCharacteristic(CFG_UUID, NIMBLE_PROPERTY::WRITE);
    cfg->setCallbacks(new CfgCharCB());
    svc->start();

    NimBLEAdvertising *adv = NimBLEDevice::getAdvertising();
    adv->addServiceUUID(SVC_UUID);
    adv->start();
    Serial.print(F("[HOST] BLE advertising as '")); Serial.print(name); Serial.println(F("'."));
  }

  static inline void bleHostPump(const WatchTelemetry &t) {
    if (!g_bleConnected || !g_teleChar) return;
    StaticJsonDocument<200> doc;
    doc["nodeId"]  = t.nodeId;
    doc["steps"]   = t.steps;
    doc["battery"] = t.battery;
    char buf[200];
    size_t n = serializeJson(doc, buf, sizeof(buf));
    g_teleChar->setValue((uint8_t *)buf, n);
    g_teleChar->notify();
  }
#endif // ENABLE_BLE_HOST

// ============================================================================
//  HOST MODE ENTRY  (blocks until the user exits or it times out)
// ============================================================================
/**
 * @param name        advertised/AP name (e.g. the rotating node id)
 * @param refresh     callback returning the latest telemetry each loop
 * @param exitPressed callback -> true when the user presses the button to leave
 */
static inline void hostModeRun(const char *name,
                               WatchTelemetry (*refresh)(),
                               bool (*exitPressed)()) {
  Serial.println(F("[HOST] Entering laptop host mode."));
  displayShow("HOST MODE", "BLE + WiFi up", "Connect laptop", "Press btn = exit");

#if ENABLE_BLE_HOST
  bleHostBegin(name);
#endif
#if ENABLE_WIFI_HOST
  wifiHostBegin(name);
#endif

  uint32_t lastActivity = millis();
  uint32_t lastPush     = 0;
  while (true) {
    WatchTelemetry t = refresh();

    if (millis() - lastPush > 1000) {       // push telemetry ~1 Hz
      lastPush = millis();
#if ENABLE_BLE_HOST
      bleHostPump(t);
#endif
#if ENABLE_WIFI_HOST
      wifiHostPump(t);
#endif
      displayShow("HOST MODE",
                  String("Steps: ") + t.steps,
                  String("Batt:  ") + t.battery + "%",
                  String(name));
    }

    // Exit on button press...
    if (exitPressed()) { Serial.println(F("[HOST] Button — exiting host mode.")); break; }
    // ...or after an idle timeout (nothing connected for a while).
#if ENABLE_BLE_HOST
    if (g_bleConnected) lastActivity = millis();
#endif
    if (millis() - lastActivity > HOST_IDLE_TIMEOUT_MS) {
      Serial.println(F("[HOST] Idle timeout — exiting host mode."));
      break;
    }
    delay(20);
  }

  // Tear the radios down cleanly before the caller returns to deep sleep.
#if ENABLE_BLE_HOST
  NimBLEDevice::deinit(true);
#endif
#if ENABLE_WIFI_HOST
  g_tcp.stop();
  WiFi.softAPdisconnect(true);
#endif
  WiFi.mode(WIFI_OFF);
}
