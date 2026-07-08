/**********************************************************************************
 *  HAVEN  ::  WEARABLE FIRMWARE  (v5 — ESP32-C3 / OLED / MPU6050 / PN532)
 *  --------------------------------------------------------------------------
 *  Offline-first wearable for unhoused individuals. Shows nearby shelter/resource
 *  data over an ESP-NOW mesh, counts steps, detects falls, fires an SOS, and taps
 *  an iPhone to present a digital "food-stamp" credential over NFC.
 *
 *  HARDWARE (this build):
 *    • Seeed XIAO ESP32-C3   (RISC-V, single core, BLE5 + WiFi)
 *    • 0.96" SSD1306 OLED    (I2C, text)
 *    • MPU-6050 gyro/accel   (I2C; software steps + software fall + motion-wake)
 *    • PN532 NFC             (I2C; Type-4 tag emulation for the iPhone)
 *    • Pushbutton            (gestures: SOS / NFC / host)
 *
 *  ============================================================================
 *  ESP32-C3 DEEP-SLEEP NOTE  (different from classic ESP32!)
 *  ============================================================================
 *  The C3 has NO ext0/ext1. Deep-sleep wake is timer + GPIO via
 *  esp_deep_sleep_enable_gpio_wakeup(), and only GPIO0–5 can wake. We wake on the
 *  button (GPIO2) OR the MPU-6050 motion INT (GPIO3). After a GPIO wake we read
 *  the pins to learn which fired. setup() is still our main(): handle the wake
 *  reason, then either run an awake loop (if charging — the HYBRID power model)
 *  or go back to deep sleep. Every error path sleeps; no infinite loops.
 *
 *  POWER MODEL = HYBRID: on battery we deep-sleep (steps counted only in short
 *  motion-triggered bursts — the MPU-6050 has no hardware pedometer). When the
 *  watch is charging/docked we stay awake for accurate steps, a live screen, and
 *  always-ready NFC.
 *********************************************************************************/

#ifndef ENABLE_IMU
#define ENABLE_IMU 1
#endif
#ifndef ENABLE_NFC
#define ENABLE_NFC 1
#endif

#include "haven_mesh.h"
#include "haven_frame.h"
#include "haven_display.h"
#if ENABLE_IMU
  #include "haven_imu.h"
#endif
#if ENABLE_NFC
  #include "haven_nfc.h"
#endif
#include "haven_host.h"        // WiFi + BLE (NimBLE) + Preferences
#include <esp_wifi.h>
#include <esp_sleep.h>
#if defined(SOS_GATEWAY_URL) || defined(BEACON_GATEWAY_URL)
  #include <HTTPClient.h>     // watch <-> computer over WiFi (SOS POST / beacon GET)
#endif

// ============================================================================
//  PIN MAP  (Seeed XIAO ESP32-C3 — see HARDWARE.md)
// ============================================================================
// --- ESP32-C3 SuperMini wiring (current hardware) -------------------------
// Wired right now: I2C bus (GPIO8/9) + button (GPIO2). The rest are defined for
// when their peripherals get added — gate them with the flags below.
#ifndef I2C_SDA
#define I2C_SDA          8     // shared: OLED + MPU-6500 + PN532
#endif
#ifndef I2C_SCL
#define I2C_SCL          9
#endif
#define PIN_BUTTON       2     // wake-capable (GPIO0–5)
#define PIN_MPU_INT      3     // MPU INT — only used if ENABLE_MOTION_WAKE
#define PIN_BATTERY_ADC  4     // ADC1_CH4 via 2:1 divider (if wired)
#define PIN_VBUS_SENSE   5     // charge detect — only used if ENABLE_VBUS_SENSE
#define PIN_HAPTIC       21    // haptic via NPN (harmless if unwired)
#define PIN_NFC_IRQ      20    // PN532 IRQ — unused (driver polls over I2C)
#define PIN_NFC_RST      10    // PN532 RSTPDN — tie high / onboard pull-up

// Which optional peripherals are physically wired (0 = SuperMini bring-up):
#ifndef ENABLE_MOTION_WAKE
#define ENABLE_MOTION_WAKE 0   // set 1 once MPU INT -> GPIO3 is wired
#endif
#ifndef ENABLE_VBUS_SENSE
#define ENABLE_VBUS_SENSE  0   // set 1 once a USB-5V divider -> GPIO5 is wired
#endif
// Bench bring-up: never deep-sleep — keep USB serial alive and show a live
// MPU/steps/mesh status screen. Flash via env `node-bench`.
#ifndef BENCH_STAY_AWAKE
#define BENCH_STAY_AWAKE   0
#endif
// Button wiring polarity. Default active-LOW (button -> GND, internal pull-up) —
// matches the symptom "phantom presses while floating, nothing once pulled down".
// If a press still doesn't register, set this to 0 (button -> 3V3).
#ifndef BTN_ACTIVE_LOW
#define BTN_ACTIVE_LOW 1
#endif
#if BTN_ACTIVE_LOW
  #define BTN_MODE INPUT_PULLUP
  #define BTN_DOWN LOW
#else
  #define BTN_MODE INPUT_PULLDOWN
  #define BTN_DOWN HIGH
#endif
static inline bool btnDown() { return digitalRead(PIN_BUTTON) == BTN_DOWN; }

// ============================================================================
//  TIMING / CONFIG
// ============================================================================
#define uS_PER_SECOND     1000000ULL
#define LISTEN_WINDOW_MS  5000
#define ACK_WAIT_MS       2000
#define SOS_HOLD_MS       2000     // hold the button this long = SOS (panic hold)
#define FALL_CANCEL_MS    10000
#define FALL_SAMPLE_MS    1500     // post-motion window we sample for a fall
#define NFC_PRESENT_MS    20000    // how long to present the food-stamp tag
// Host the iPhone opens on tap. Point this at your deployed web/ app (the NDEF
// URI prefix 0x04 = "https://" is added by the PN532 layer). See web/README.md.
#ifndef HAVEN_FS_HOST
#define HAVEN_FS_HOST     "haven.gov"
#endif
#define BATTERY_LOW_PCT   20

#ifndef PRIVACY_ROTATING_ID
#define PRIVACY_ROTATING_ID 1
#endif
static const char *STABLE_NODE_ID = "NODE_WATCH_01";

// ============================================================================
//  PERSISTENT STATE (RTC memory survives deep sleep)
// ============================================================================
RTC_DATA_ATTR uint32_t rtcBootCount     = 0;
RTC_DATA_ATTR uint32_t rtcDedupRing[16] = { 0 };
RTC_DATA_ATTR int      rtcDedupIdx      = 0;
RTC_DATA_ATTR int      rtcSleepMin      = 10;
RTC_DATA_ATTR bool     rtcHaveData      = false;
RTC_DATA_ATTR char     rtcLocation[24]  = { 0 };
RTC_DATA_ATTR int      rtcBeds          = 0;
RTC_DATA_ATTR uint32_t rtcSteps         = 0;       // software step total

// ============================================================================
//  VOLATILE STATE
// ============================================================================
volatile bool g_validUpdateReceived = false;
volatile bool g_ackReceived         = false;
uint32_t      g_pendingRequestId    = 0;
char          g_nodeId[20]          = { 0 };
bool          g_imuOk               = false;
uint32_t      g_balanceCents        = 0;           // food-stamp balance (NVS-backed)
const char   *g_uiScreen            = "HAVEN";      // current screen name (for telemetry)

// Button gestures.
enum Gesture { GST_NONE, GST_SINGLE, GST_DOUBLE, GST_SOS_HOLD };

// ============================================================================
//  FORWARD DECLARATIONS
// ============================================================================
void enterDeepSleep();
void initEspNowOrSleep();
void onDataRecv(const uint8_t *mac, const uint8_t *data, int len);
void routineSync();
void handleButtonWake();
void handleMotionWake();
void doSos(const char *reason, const char *needs);
void presentFoodStamp();
void enterHostMode();
void runChargingAwakeLoop();
Gesture readGesture();
bool rtcSeen(uint32_t id);
int  readBatteryPercent();
bool isCharging();
void resolveNodeId();
void feedbackPulse(int onMs, int pulses);
void loadBalance();

// ============================================================================
//  DEEP SLEEP  (C3 GPIO wake + timer)
// ============================================================================
void enterDeepSleep() {
  Serial.println(F("[SLEEP] entering deep sleep..."));
  digitalWrite(PIN_HAPTIC, LOW);
#if ENABLE_IMU
  if (g_imuOk) (void)imuMotionFlag();      // clear latched motion so we don't insta-wake
#endif
  esp_now_deinit();
  WiFi.disconnect(true);
  WiFi.mode(WIFI_OFF);

  // Wake on button OR MPU motion (both active-high). C3: only GPIO0–5 qualify.
  uint64_t wake_mask = (1ULL << PIN_BUTTON);
#if ENABLE_MOTION_WAKE
  wake_mask |= (1ULL << PIN_MPU_INT);   // only if the MPU INT pin is actually wired
#endif
  esp_deep_sleep_enable_gpio_wakeup(wake_mask, BTN_ACTIVE_LOW ? ESP_GPIO_WAKEUP_GPIO_LOW : ESP_GPIO_WAKEUP_GPIO_HIGH);
  esp_sleep_enable_timer_wakeup((uint64_t)rtcSleepMin * 60ULL * uS_PER_SECOND);

  Serial.flush();
  esp_deep_sleep_start();
}

// ============================================================================
//  ESP-NOW RX  (HMAC-authenticated, same protocol as beacon/repeater)
// ============================================================================
void onDataRecv(const uint8_t *mac, const uint8_t *data, int len) {
  if (len <= 0 || len >= JSON_DOC_SIZE) return;
  char buf[JSON_DOC_SIZE];
  memcpy(buf, data, len); buf[len] = '\0';

  int ttl; char *json;
  if (!frameParse(buf, ttl, &json)) return;       // drop forgeries

  StaticJsonDocument<JSON_DOC_SIZE> doc;
  if (deserializeJson(doc, json)) return;
  if ((doc["v"] | 0) != HAVEN_PROTO_VERSION) return;
  if (rtcSeen(doc["id"] | 0UL)) return;

  const char *type = doc["type"] | "";
  if (strcmp(type, "ack") == 0) {
    if (g_pendingRequestId && (uint32_t)(doc["ack_id"] | 0UL) == g_pendingRequestId) {
      g_ackReceived = true;
      Serial.println(F("[ACK] SOS acknowledged."));
    }
    return;
  }
  if (strcmp(type, "update") == 0 || strcmp(type, "beacon") == 0) {
    String location = doc["location"] | "Unknown";
    int    beds     = doc["beds"]     | 0;
    location.toCharArray(rtcLocation, sizeof(rtcLocation));
    rtcBeds = beds; rtcHaveData = true;
    displayShow("RESOURCES", location, String("Beds: ") + beds + (beds > 0 ? " open" : " full"),
                String("Steps: ") + rtcSteps);
    g_validUpdateReceived = true;
  }
}

void initEspNowOrSleep() {
  WiFi.mode(WIFI_STA);
  WiFi.disconnect();
  esp_wifi_set_channel(ESPNOW_CHANNEL, WIFI_SECOND_CHAN_NONE);
  // Idempotent: if ESP-NOW is already up (e.g. re-entered from the charging
  // loop), esp_now_init() errors — reset and retry instead of sleeping.
  if (esp_now_init() != ESP_OK) {
    esp_now_deinit();
    if (esp_now_init() != ESP_OK) { Serial.println(F("[ERR] esp_now_init")); enterDeepSleep(); }
  }
  esp_now_peer_info_t peer = {};
  memcpy(peer.peer_addr, BROADCAST_MAC, 6);
  peer.channel = ESPNOW_CHANNEL; peer.encrypt = false;
  esp_err_t pr = esp_now_add_peer(&peer);
  if (pr != ESP_OK && pr != ESP_ERR_ESPNOW_EXIST) { Serial.println(F("[ERR] add_peer")); enterDeepSleep(); }
  esp_now_register_recv_cb(onDataRecv);
}

// ============================================================================
//  SOS
// ============================================================================
#if defined(SOS_GATEWAY_URL) || defined(BEACON_GATEWAY_URL) || defined(TELEMETRY_GATEWAY_URL)
// Bring up (or reuse) the WiFi link to the computer. Connecting disrupts ESP-NOW,
// which is fine in the gateway build — the computer IS the beacon, over WiFi.
//
// Robust to a hotspot that drops and comes back:
//   • setAutoReconnect/persistent — the radio rejoins on its own when the AP returns.
//   • Background callers (beacon/telemetry) use a short window + a cooldown so a
//     down hotspot never freezes the watch UI; they just retry next cycle.
//   • urgent=true (an SOS) ignores the cooldown and waits longer — that one matters.
static bool ensureWifi(bool urgent = false) {
  if (WiFi.status() == WL_CONNECTED) return true;
  static bool configured = false;
  if (!configured) {
    WiFi.mode(WIFI_STA);
    WiFi.persistent(true);
    WiFi.setAutoReconnect(true);   // auto-rejoin the hotspot the moment it's back
    configured = true;
  }
  static uint32_t lastTry = 0;
  if (!urgent && lastTry && millis() - lastTry < 5000) return false;  // UI-friendly cooldown
  lastTry = millis();
  WiFi.mode(WIFI_STA);
  WiFi.begin(WATCH_WIFI_SSID, WATCH_WIFI_PASS);
  uint32_t window = urgent ? 15000 : 8000;
  uint32_t t0 = millis();
  while (WiFi.status() != WL_CONNECTED && millis() - t0 < window) delay(150);
  if (WiFi.status() != WL_CONNECTED) { Serial.println(F("[WiFi] not connected (will retry)")); return false; }
  Serial.print(F("[WiFi] connected, IP ")); Serial.println(WiFi.localIP());
  lastTry = 0;
  return true;
}
#endif

#ifdef SOS_GATEWAY_URL
// Deliver the SOS to a server on your computer over WiFi — the computer plays the
// role of a beacon/endpoint. Returns true on HTTP 200 (treated as an ACK).
static bool postSosToGateway(const char *json) {
  displayShow("SOS", "Wi-Fi -> gateway", "connecting...", "");
  if (!ensureWifi(true)) { Serial.println(F("[SOS] gateway: WiFi connect failed")); return false; }
  HTTPClient http;
  http.begin(SOS_GATEWAY_URL);
  http.addHeader("Content-Type", "application/json");
  int code = http.POST((uint8_t *)json, strlen(json));
  Serial.printf("[SOS] gateway POST %s -> HTTP %d\n", SOS_GATEWAY_URL, code);
  http.end();
  return code == 200;
}
#endif

#ifdef BEACON_GATEWAY_URL
// Computer-as-beacon: GET resource data from the computer's /beacon endpoint and
// load it into the same RTC fields an ESP-NOW "update" frame would populate, so
// the RESOURCES/HAVEN screens show live data without a separate ESP32 beacon.
static bool fetchBeaconFromGateway() {
  if (!ensureWifi()) return false;
  HTTPClient http;
  http.begin(BEACON_GATEWAY_URL);
  int code = http.GET();
  if (code != 200) { Serial.printf("[BEACON] GET %s -> HTTP %d\n", BEACON_GATEWAY_URL, code); http.end(); return false; }
  String body = http.getString();
  http.end();
  StaticJsonDocument<JSON_DOC_SIZE> doc;
  if (deserializeJson(doc, body)) { Serial.println(F("[BEACON] bad JSON")); return false; }
  String location = doc["location"] | "Unknown";
  int    beds     = doc["beds"]     | 0;
  location.toCharArray(rtcLocation, sizeof(rtcLocation));
  rtcBeds = beds; rtcHaveData = true; g_validUpdateReceived = true;
  Serial.printf("[BEACON] %s  beds=%d\n", rtcLocation, beds);
  return true;
}
#endif

#ifdef TELEMETRY_GATEWAY_URL
// Report this watch's live stats to the computer so it shows up on the admin fleet
// dashboard. Best-effort: a failure just means it retries next cycle.
static bool postTelemetryToGateway() {
  if (!ensureWifi()) return false;
  StaticJsonDocument<JSON_DOC_SIZE> doc;
  doc["user_id"]     = g_nodeId;
  doc["steps"]       = rtcSteps;
  doc["batt"]        = readBatteryPercent();
  doc["last_beacon"] = rtcHaveData ? rtcLocation : "unknown";
  doc["screen"]      = g_uiScreen;
  doc["uptime"]      = (uint32_t)(millis() / 1000);
  if (readBatteryPercent() <= BATTERY_LOW_PCT) doc["low_batt"] = true;
  char json[220]; serializeJson(doc, json, sizeof(json));
  HTTPClient http;
  http.begin(TELEMETRY_GATEWAY_URL);
  http.addHeader("Content-Type", "application/json");
  int code = http.POST((uint8_t *)json, strlen(json));
  http.end();
  if (code == 200) Serial.printf("[TELEM] steps=%lu batt=%d%% -> ok\n", (unsigned long)rtcSteps, readBatteryPercent());
  else             Serial.printf("[TELEM] POST -> HTTP %d (will retry)\n", code);
  return code == 200;
}
#endif

void doSos(const char *reason, const char *needs) {
  displayShow("SOS", String("Reason: ") + reason, "Broadcasting...", "");
  initEspNowOrSleep();
  int batt = readBatteryPercent();
  g_pendingRequestId = meshNewMsgId();

  StaticJsonDocument<JSON_DOC_SIZE> doc;
  doc["v"]           = HAVEN_PROTO_VERSION;
  doc["type"]        = "sos";
  doc["id"]          = g_pendingRequestId;
  doc["user_id"]     = g_nodeId;
  doc["reason"]      = reason;
  doc["needs"]       = needs;
  doc["batt"]        = batt;
  doc["steps"]       = rtcSteps;
  if (batt <= BATTERY_LOW_PCT) doc["low_batt"] = true;
  doc["last_beacon"] = rtcHaveData ? rtcLocation : "unknown";

  char json[210]; serializeJson(doc, json, sizeof(json));
  char out[JSON_DOC_SIZE];
  int len = frameBuild(out, sizeof(out), MESH_DEFAULT_TTL, json);
  Serial.print(F("[SOS] ")); Serial.println(out);
  rtcSeen(g_pendingRequestId);

  for (int i = 0; i < 4; i++) { if (len > 0) esp_now_send(BROADCAST_MAC, (const uint8_t *)out, len); delay(40); }

#ifdef SOS_GATEWAY_URL
  if (postSosToGateway(json)) g_ackReceived = true;   // computer endpoint = ACK
#endif

  uint32_t start = millis();
  while (millis() - start < ACK_WAIT_MS) { if (g_ackReceived) break; delay(10); }
  uint32_t latency = millis() - start;

  if (g_ackReceived) {
    Serial.print(F("[SOS] ACK round-trip ms: ")); Serial.println(latency);
    displayShow("SOS DELIVERED", rtcHaveData ? rtcLocation : "", "Help notified", "");
    feedbackPulse(120, 2);
  } else {
    displayShow("SOS SENT", "", "Unconfirmed", "");
    feedbackPulse(400, 1);
  }
}

// ============================================================================
//  NFC FOOD STAMP — present a signed token the iPhone reads by tapping
// ============================================================================
void presentFoodStamp() {
#if ENABLE_NFC
  setCpuFrequencyMhz(160);
  Serial.println(F("[NFC] Presenting food-stamp token."));

  // Build a signed Universal-Link token: haven.gov/fs?id=..&b=..&s=<hmac8>.
  // The merchant/iPhone verifies the HMAC server-side and redeems the balance.
  char signedPart[48];
  snprintf(signedPart, sizeof(signedPart), "%s|%lu", g_nodeId, (unsigned long)g_balanceCents);
  char sig[17]; havenHmac8Hex(signedPart, strlen(signedPart), sig);
  char url[120];
  snprintf(url, sizeof(url), "%s/fs?id=%s&b=%lu&s=%s",
           HAVEN_FS_HOST, g_nodeId, (unsigned long)g_balanceCents, sig);
  nfcSetToken(url);

  displayShow("FOOD STAMP", String("$") + String(g_balanceCents / 100.0, 2), "Tap your phone", "to the watch");

  if (!nfcBegin()) {
    displayShow("FOOD STAMP", "NFC error", "Check PN532", "wiring/I2C");
    feedbackPulse(400, 1);
    return;
  }
  bool read = nfcPresentOnce(NFC_PRESENT_MS);
  if (read) { displayShow("FOOD STAMP", "Read OK", "Phone got token", ""); feedbackPulse(120, 2); }
  else      { displayShow("FOOD STAMP", "No tap", "Try again", ""); }
#else
  displayShow("FOOD STAMP", "NFC disabled", "", "");
#endif
}

// ============================================================================
//  BUTTON GESTURES  — hold=SOS, single=NFC, double=host
// ============================================================================
Gesture readGesture() {
  pinMode(PIN_BUTTON, BTN_MODE);
  uint32_t t0 = millis();
  // Measure the initial hold.
  while (btnDown()) {
    if (millis() - t0 >= SOS_HOLD_MS) return GST_SOS_HOLD;   // panic hold
    delay(10);
  }
  // Released quickly — look for a second tap within 400 ms.
  uint32_t releaseT = millis();
  while (millis() - releaseT < 400) {
    if (btnDown()) {
      while (btnDown()) delay(10);     // wait for 2nd release
      return GST_DOUBLE;
    }
    delay(10);
  }
  return GST_SINGLE;
}

void handleButtonWake() {
  Gesture g = readGesture();
  switch (g) {
    case GST_SOS_HOLD: feedbackPulse(80, 1); doSos("button", "blanket"); break;
    case GST_DOUBLE:   enterHostMode();                                  break;
    case GST_SINGLE:   presentFoodStamp();                               break;
    default: break;
  }
}

// ============================================================================
//  MOTION WAKE  — sample for a fall; otherwise count a burst of steps
// ============================================================================
void handleMotionWake() {
#if ENABLE_IMU
  (void)imuMotionFlag();                         // clear the latched interrupt
  if (imuDetectFall(FALL_SAMPLE_MS)) {
    Serial.println(F("[FALL] suspected — cancel window."));
    uint32_t start = millis();
    while (millis() - start < FALL_CANCEL_MS) {
      displayShow("FALL DETECTED", "Are you OK?", "Press button", "to cancel SOS");
      feedbackPulse(150, 2);
      for (int i = 0; i < 40; i++) {
        if (btnDown()) {
          displayShow("FALL", "Cancelled", "Stay safe", ""); delay(800); return;
        }
        delay(20);
      }
    }
    doSos("fall", "medical");
    return;
  }
  // Not a fall: count steps for a short active burst.
  uint32_t start = millis(); uint32_t added = 0;
  while (millis() - start < 4000) { if (imuPollStep()) { rtcSteps++; added++; } delay(8); }
  if (added) { Serial.print(F("[STEP] +")); Serial.print(added); Serial.print(F(" = ")); Serial.println(rtcSteps); }
#endif
}

// ============================================================================
//  ROUTINE MESH SYNC
// ============================================================================
void routineSync() {
  initEspNowOrSleep();
  if (rtcHaveData)
    displayShow("HAVEN", String(rtcLocation), String("Beds: ") + rtcBeds, String("Steps: ") + rtcSteps);
  else
    displayShow("HAVEN", "Searching mesh...", String("Steps: ") + rtcSteps, "");
  uint32_t start = millis();
  while (millis() - start < LISTEN_WINDOW_MS) { if (g_validUpdateReceived) break; delay(10); }
}

// ============================================================================
//  HYBRID POWER — stay awake while charging
// ============================================================================
bool isCharging() {
#if ENABLE_VBUS_SENSE
  pinMode(PIN_VBUS_SENSE, INPUT);
  return digitalRead(PIN_VBUS_SENSE) == HIGH;     // USB 5V (via divider) present
#else
  return false;   // VBUS sense not wired → normal deep-sleep cycle (no floating read)
#endif
}

void runChargingAwakeLoop() {
  Serial.println(F("[PWR] Charging — staying awake (accurate steps + live screen)."));
  initEspNowOrSleep();
  uint32_t lastUi = 0, lastSync = 0;
  while (isCharging()) {
#if ENABLE_IMU
    if (g_imuOk && imuPollStep()) rtcSteps++;     // accurate steps while awake
#endif
    if (millis() - lastUi > 1000) {
      lastUi = millis();
      displayShow("CHARGING", rtcHaveData ? rtcLocation : "no beacon",
                  String("Steps: ") + rtcSteps, String("Batt: ") + readBatteryPercent() + "%");
    }
    if (millis() - lastSync > 30000) { lastSync = millis(); g_validUpdateReceived = false; }
    // Button still works while docked.
    if (btnDown()) handleButtonWake();
    delay(8);
  }
}

#if BENCH_STAY_AWAKE
static const char *UI_SCREENS[] = { "HAVEN", "MOTION", "RESOURCES", "FOOD STAMP", "SOS", "HOST MODE" };
static const int UI_NUM = 6;

// Interactive watch UI (the bench/awake build). Never returns.
//   short tap = next screen          long hold (>=0.9s) = activate current screen
//   face down (Z<-0.5g) = screen off    face up (Z>+0.5g) = screen on
//   free-fall dip + impact -> FALL screen (tap = "I'm fine", hold = send SOS)
// Each screen stays up until you tap — nothing flashes by. Axes logged to serial.
void runBenchLoop() {
  Serial.println(F("[UI] tap=next screen | hold=activate | face-down=screen off. Logging IMU axes."));
  pinMode(PIN_BUTTON, BTN_MODE);     // kill the floating-button false triggers
  initEspNowOrSleep();

  int  screen = 0;
  bool dispOn = true, fall = false, ffSeen = false, prevBtn = false;
  uint32_t ffAt = 0, btnAt = 0, lastDraw = 0, lastLog = 0;

#ifdef BEACON_GATEWAY_URL
  // Computer-as-beacon: join WiFi once and pull the first resource update up front,
  // then refresh periodically below. (ESP-NOW is moot here — the computer beacons.)
  displayShow("RESOURCES", "Wi-Fi beacon", "connecting...", "");
  fetchBeaconFromGateway();
  uint32_t lastBeaconFetch = millis();
#endif
#ifdef TELEMETRY_GATEWAY_URL
  postTelemetryToGateway();                 // first check-in so the watch appears on the dashboard
  uint32_t lastTelemetry = millis();
#endif

  while (true) {
    g_uiScreen = UI_SCREENS[screen];        // expose current screen to telemetry
#ifdef BEACON_GATEWAY_URL
    if (millis() - lastBeaconFetch > 8000) { lastBeaconFetch = millis(); fetchBeaconFromGateway(); lastDraw = 0; }
#endif
#ifdef TELEMETRY_GATEWAY_URL
    if (millis() - lastTelemetry > 15000) { lastTelemetry = millis(); postTelemetryToGateway(); }
#endif
    float ax = 0, ay = 0, az = 0, gx = 0, gy = 0, gz = 0, amag = 1.0f;
#if ENABLE_IMU
    if (g_imuOk) {
      imuReadRaw(ax, ay, az, gx, gy, gz);
      amag = sqrtf(ax * ax + ay * ay + az * az);
      if (imuPollStep()) rtcSteps++;
    }
#endif
    // Fall: weightless dip (<0.45g) then a ground impact (>2.3g) within 0.8 s.
    if (amag < FALL_FREEFALL_G) { ffSeen = true; ffAt = millis(); }
    else if (ffSeen && amag > FALL_IMPACT_G && millis() - ffAt < 800) { fall = true; ffSeen = false; Serial.println(F("[FALL] detected!")); }
    else if (ffSeen && millis() - ffAt > 800) ffSeen = false;

    // Orientation: Z is the screen-normal axis. Face up = on, face down = off.
    if (az < -0.5f && dispOn)        { dispOn = false; displayPower(false); }
    else if (az > 0.5f && !dispOn)   { dispOn = true;  displayPower(true); lastDraw = 0; }

    // Button: short = next screen, long (>=0.9s) = activate the current screen.
    bool btn = btnDown();
    if (btn && !prevBtn) btnAt = millis();
    if (!btn && prevBtn) {
      uint32_t held = millis() - btnAt;
      if (held < 40) {}                                  // debounce
      else if (fall) { if (held >= 900) doSos("fall", "medical"); fall = false; lastDraw = 0; }
      else if (held >= 900) {                            // activate screen
        if      (screen == 3) presentFoodStamp();
        else if (screen == 4) doSos("button", "blanket");
        else if (screen == 5) enterHostMode();
        lastDraw = 0;
      } else { screen = (screen + 1) % UI_NUM; lastDraw = 0; }  // next screen
    }
    prevBtn = btn;

    // Render (only when the screen is on; persists until you tap).
    if (dispOn && (fall || millis() - lastDraw > 300)) {
      lastDraw = millis();
      if (fall) displayShow("!! FALL !!", "Are you OK?", "tap = I'm fine", "hold = send SOS");
      else switch (screen) {
        case 0: displayShow("HAVEN", String("steps  ") + rtcSteps,
                  String("batt   ") + readBatteryPercent() + "%",
                  rtcHaveData ? (String("near ") + rtcLocation) : String("mesh: searching")); break;
        case 1: displayShow("MOTION",
                  "ax" + String(ax, 2) + " ay" + String(ay, 2) + " az" + String(az, 2),
                  "gy " + String(gx, 0) + " " + String(gy, 0) + " " + String(gz, 0),
                  String("|a|") + String(amag, 2) + "g " + (az > 0.5f ? "UP" : az < -0.5f ? "DOWN" : "SIDE")); break;
        case 2: displayShow("RESOURCES", rtcHaveData ? String(rtcLocation) : String("no beacon yet"),
                  rtcHaveData ? (String("beds ") + rtcBeds) : String("(power a beacon)"), "tap for next >"); break;
        case 3: displayShow("FOOD STAMP", String("$") + String(g_balanceCents / 100.0, 2),
                  "hold to show", "to a phone (NFC)"); break;
        case 4: displayShow("SOS", "hold the button", "to call for help", ""); break;
        case 5: displayShow("HOST MODE", "hold to pair", "a laptop over", "BLE / WiFi"); break;
      }
    }
    if (millis() - lastLog > 250) {                      // serial: full axes + orientation
      lastLog = millis();
      Serial.printf("[IMU] ax=%+.2f ay=%+.2f az=%+.2f | gx=%+7.1f gy=%+7.1f gz=%+7.1f | |a|=%.2fg face=%s screen=%s steps=%lu\n",
        ax, ay, az, gx, gy, gz, amag, az > 0.5f ? "UP" : (az < -0.5f ? "DOWN" : "SIDE"),
        UI_SCREENS[screen], (unsigned long)rtcSteps);
    }
    delay(10);
  }
}
#endif

// ============================================================================
//  HOST MODE glue (BLE + WiFi)
// ============================================================================
static WatchTelemetry hostRefresh() {
  WatchTelemetry t;
  t.nodeId = g_nodeId; t.steps = rtcSteps; t.battery = readBatteryPercent();
  t.lastBeacon = rtcHaveData ? rtcLocation : "none"; t.beds = rtcBeds;
  return t;
}
static bool hostExitPressed() { return btnDown(); }

bool hostApplyConfig(const char *key, JsonVariant value) {
  if (strcmp(key, "sleep_min") == 0) {
    int m = value.as<int>();
    if (m >= 1 && m <= 120) { rtcSleepMin = m; return true; }
  } else if (strcmp(key, "privacy") == 0) {
    Preferences p; p.begin("haven", false); p.putUChar("privacy", value.as<int>() ? 1 : 0); p.end();
    return true;
  } else if (strcmp(key, "fs_balance") == 0) {          // set food-stamp balance (cents)
    g_balanceCents = value.as<uint32_t>();
    Preferences p; p.begin("haven", false); p.putUInt("fs_bal", g_balanceCents); p.end();
    return true;
  }
  return false;
}

void enterHostMode() {
  setCpuFrequencyMhz(160);
  pinMode(PIN_BUTTON, BTN_MODE);
  while (btnDown()) delay(10);
  hostModeRun(g_nodeId, hostRefresh, hostExitPressed);
}

// ============================================================================
//  HELPERS
// ============================================================================
bool rtcSeen(uint32_t id) {
  if (id == 0) return false;
  for (int i = 0; i < 16; i++) if (rtcDedupRing[i] == id) return true;
  rtcDedupRing[rtcDedupIdx] = id; rtcDedupIdx = (rtcDedupIdx + 1) % 16;
  return false;
}

// No battery divider is wired yet, so the ADC floats. Report a fixed value until
// real sensing is added: set BATTERY_FAKE_PCT to -1 (and wire GPIO4) to use the ADC.
#ifndef BATTERY_FAKE_PCT
#define BATTERY_FAKE_PCT 94
#endif
int readBatteryPercent() {
#if BATTERY_FAKE_PCT >= 0
  return BATTERY_FAKE_PCT;
#else
  uint32_t mv = analogReadMilliVolts(PIN_BATTERY_ADC) * 2;   // undo 2:1 divider
  int pct = (int)(((float)mv - 3300.0f) / (4200.0f - 3300.0f) * 100.0f);
  return pct < 0 ? 0 : (pct > 100 ? 100 : pct);
#endif
}

void resolveNodeId() {
  Preferences prefs; prefs.begin("haven", false);
  uint8_t privacy = prefs.getUChar("privacy", PRIVACY_ROTATING_ID);
  if (privacy) {
    uint32_t secret = prefs.getUInt("secret", 0);
    if (secret == 0) { secret = meshNewMsgId(); prefs.putUInt("secret", secret); }
    uint32_t bucket = rtcBootCount / (1440 / (rtcSleepMin ? rtcSleepMin : 10));
    uint32_t h = 2166136261u ^ (secret + bucket);
    for (int i = 0; i < 4; i++) { h ^= (h >> 13); h *= 16777619u; }
    snprintf(g_nodeId, sizeof(g_nodeId), "N-%06X", h & 0xFFFFFF);
  } else {
    strncpy(g_nodeId, STABLE_NODE_ID, sizeof(g_nodeId) - 1);
  }
  prefs.end();
  Serial.print(F("[ID] ")); Serial.println(g_nodeId);
}

void loadBalance() {
  Preferences p; p.begin("haven", true);
  g_balanceCents = p.getUInt("fs_bal", 5000);    // default demo balance $50.00
  p.end();
}

void feedbackPulse(int onMs, int pulses) {
  for (int i = 0; i < pulses; i++) {
    digitalWrite(PIN_HAPTIC, HIGH); delay(onMs); digitalWrite(PIN_HAPTIC, LOW);
    if (i < pulses - 1) delay(150);
  }
}

// ============================================================================
//  ENTRY POINTS
// ============================================================================
void setup() {
  setCpuFrequencyMhz(80);
  Serial.begin(115200);
  delay(100);

  pinMode(PIN_HAPTIC, OUTPUT); digitalWrite(PIN_HAPTIC, LOW);
  pinMode(PIN_BUTTON, BTN_MODE);
  analogReadResolution(12);

  Wire.begin(I2C_SDA, I2C_SCL);
  Wire.setClock(100000);   // 100 kHz: most reliable on the shared OLED+MPU+NFC bus
  delay(20);               // let the bus + MPU power-up settle before the first probe
  rtcBootCount++;

  esp_sleep_wakeup_cause_t cause = esp_sleep_get_wakeup_cause();

#if ENABLE_IMU
  g_imuOk = imuPresent();
  if (g_imuOk) imuConfigure();      // MPU-6050 has no step counter to wipe — safe each wake
#endif
  displayBegin();
  resolveNodeId();
  loadBalance();

  Serial.println();
  Serial.print(F("[BOOT] #")); Serial.print(rtcBootCount);
  Serial.print(F("  batt ")); Serial.print(readBatteryPercent());
  Serial.print(F("%  imu ")); Serial.println(g_imuOk ? F("ok") : F("absent"));

  switch (cause) {
    case ESP_SLEEP_WAKEUP_GPIO: {
      // Which GPIO actually fired? Use the latched wake mask, not the current pin
      // level — a quick NFC tap is released during boot and would otherwise be
      // misread as motion. Fall back to the live level if the mask is empty.
      uint64_t wmask = esp_sleep_get_gpio_wakeup_status();
      bool byButton = (wmask & (1ULL << PIN_BUTTON)) || btnDown();
      if (byButton) { Serial.println(F("[WAKE] BUTTON")); handleButtonWake(); }
      else          { Serial.println(F("[WAKE] MOTION")); handleMotionWake(); }
      break;
    }
    case ESP_SLEEP_WAKEUP_TIMER:
      Serial.println(F("[WAKE] TIMER")); routineSync(); break;
    default:
      Serial.println(F("[WAKE] COLD BOOT")); routineSync(); break;
  }

#if BENCH_STAY_AWAKE
  runBenchLoop();                 // bench bring-up: never sleeps (USB stays alive)
#endif
  // HYBRID: if on the charger, stay awake; otherwise sleep.
  if (isCharging()) runChargingAwakeLoop();
  enterDeepSleep();
}

void loop() { /* unused — see setup() */ }
