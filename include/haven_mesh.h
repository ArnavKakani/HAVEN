/**********************************************************************************
 *  HAVEN  ::  SHARED MESH PROTOCOL
 *  --------------------------------------------------------------------------
 *  Common definitions shared by every role in the mesh:
 *
 *      Wearable Node  (src/main.cpp)    — battery, deep-sleep, listens / SOS
 *      Stationary Beacon (src/beacon.cpp) — mains, broadcasts resources, ACKs SOS
 *      Repeater       (src/repeater.cpp)  — mains, re-floods frames to extend range
 *
 *  This header is included by EXACTLY ONE source file per PlatformIO env (see
 *  build_src_filter in platformio.ini), so every symbol here uses internal
 *  linkage (`static` / `static inline`) and is safe to define in the header.
 *
 *  ----------------------------------------------------------------------------
 *  WIRE PROTOCOL  (JSON over ESP-NOW broadcast, <= 250 bytes / frame)
 *  ----------------------------------------------------------------------------
 *  Every frame carries a common envelope so any role can validate + route it:
 *
 *      "v"   : protocol version            (int)  — reject mismatched versions
 *      "net" : network magic id            (str)  — reject foreign / junk frames
 *      "type": "update" | "request" | "ack"(str)  — message routing
 *      "id"  : unique message id           (u32)  — dedup + ACK correlation
 *      "ttl" : remaining mesh hops         (int)  — flood loop / storm prevention
 *
 *  type=update  (beacon -> nodes):  + location, beds, food, ts
 *  type=request (node  -> beacons): + user_id, needs, batt
 *  type=ack     (beacon -> node):   + ack_id (the request id being acknowledged),
 *                                     location
 *********************************************************************************/

#pragma once
#include <Arduino.h>
#include <esp_now.h>

// ============================================================================
//  PROTOCOL CONSTANTS  (must be identical on every device in the mesh)
// ============================================================================

#define HAVEN_PROTO_VERSION 1            // Bump on any breaking schema change.
#define HAVEN_NETWORK_ID    "DGNTY"      // DEPRECATED label — frame authenticity is
                                           // now enforced by the HMAC in haven_frame.h,
                                           // which replaced this plaintext magic-id.

// ESP-NOW has no channel scanning — ALL devices must share this one channel.
#define ESPNOW_CHANNEL        1

// ESP-NOW frames cap at 250 bytes; our JSON envelopes fit comfortably under it.
#define JSON_DOC_SIZE         250

// Default mesh time-to-live (number of repeater hops a frame may take).
// 0 = no relaying; 3 covers a few city blocks of repeaters without storming.
#define MESH_DEFAULT_TTL      3

// The ESP-NOW broadcast address — heard by every device on the channel,
// no pairing required.
static uint8_t BROADCAST_MAC[6] = { 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF };

// ============================================================================
//  SMALL SHARED HELPERS
// ============================================================================

/** Format a 6-byte MAC into `out` (must be >= 18 bytes) as AA:BB:CC:DD:EE:FF. */
static inline void formatMac(const uint8_t *mac, char *out) {
  snprintf(out, 18, "%02X:%02X:%02X:%02X:%02X:%02X",
           mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
}

/** Print a MAC to Serial inline (convenience wrapper around formatMac). */
static inline void printMac(const uint8_t *mac) {
  char buf[18];
  formatMac(mac, buf);
  Serial.print(buf);
}

/**
 * Generate a hardware-random 32-bit message id. esp_random() is a true RNG once
 * the RF subsystem is up (which it always is when we're sending ESP-NOW), so
 * collisions across the small mesh are negligible. Never returns 0 (0 is our
 * "empty slot" sentinel in the dedup ring).
 */
static inline uint32_t meshNewMsgId() {
  uint32_t id = esp_random();
  return id == 0 ? 1 : id;
}

/**
 * In-RAM dedup cache for always-on roles (beacon / repeater) that stay awake.
 * Returns true if `id` was seen recently (caller should DROP the frame); else
 * records it and returns false. A 32-entry ring is plenty for a small mesh.
 *
 * NOTE: the Wearable Node needs dedup to survive DEEP SLEEP, so it keeps its
 * own RTC-memory ring in main.cpp rather than using this one.
 */
static inline bool meshSeenRAM(uint32_t id) {
  static const int N = 32;
  static uint32_t ring[N] = { 0 };
  static int idx = 0;
  if (id == 0) return false;
  for (int i = 0; i < N; i++) {
    if (ring[i] == id) return true;     // duplicate
  }
  ring[idx] = id;
  idx = (idx + 1) % N;
  return false;                          // first time we've seen it
}
