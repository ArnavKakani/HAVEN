/**********************************************************************************
 *  HAVEN  ::  IMU DRIVER  (MPU-6050 — software steps + fall)
 *  --------------------------------------------------------------------------
 *  IMPORTANT TRADE-OFF vs the LSM6DS3: the MPU-6050 has NO hardware pedometer and
 *  no reliable free-fall engine. So unlike a sensor that counts in its sleep, the
 *  MPU-6050 needs the CPU awake to process samples. We therefore:
 *
 *    • use the MPU-6050's MOTION-DETECT interrupt to WAKE the ESP32-C3 from deep
 *      sleep when the wearer starts moving (or impacts the ground), and
 *    • do step counting and fall detection in SOFTWARE during the awake window
 *      by reading the accelerometer.
 *
 *  Consequence (see the "hybrid" power model in main.cpp): steps are counted
 *  accurately only while awake (charging/active). On battery we sample in short
 *  motion-triggered bursts, so the pedometer is approximate. This is the price of
 *  the MPU-6050; an LSM6DS3 would remove it.
 *
 *  Raw I2C (Wire) — no external library. Caller must Wire.begin(SDA,SCL) first.
 *  Register fields per the MPU-6050 register map (RM-MPU-6000A). Motion threshold
 *  / fall thresholds WANT bench-tuning for your enclosure.
 *********************************************************************************/

#pragma once
#include <Arduino.h>
#include <Wire.h>
#include <math.h>

#ifndef MPU_I2C_ADDR
#define MPU_I2C_ADDR 0x68            // AD0 low (0x69 if AD0 high)
#endif

// ---- register map (subset) -------------------------------------------------
#define MPU_SMPLRT_DIV    0x19
#define MPU_CONFIG        0x1A
#define MPU_ACCEL_CONFIG  0x1C
#define MPU_MOT_THR       0x1F
#define MPU_MOT_DUR       0x20
#define MPU_INT_PIN_CFG   0x37
#define MPU_INT_ENABLE    0x38
#define MPU_INT_STATUS    0x3A
#define MPU_ACCEL_XOUT_H  0x3B
#define MPU_MOT_DETECT_CTRL 0x69
#define MPU_PWR_MGMT_1    0x6B
#define MPU_WHO_AM_I      0x75

// ---- tunables (bench-tune!) ------------------------------------------------
#define FALL_FREEFALL_G   0.40f      // below this |a| we're ~weightless (falling)
#define FALL_IMPACT_G     3.20f      // above this |a| is the ground impact
#define STEP_HI_G         1.45f      // step peak threshold (|a| above 1g rest)
#define STEP_LO_G         0.80f      // must dip below this to re-arm a step
#define STEP_MIN_MS       350        // debounce: min time between steps

// ============================================================================
//  LOW-LEVEL I2C
// ============================================================================
static inline void mpuWrite(uint8_t reg, uint8_t val) {
  Wire.beginTransmission(MPU_I2C_ADDR); Wire.write(reg); Wire.write(val); Wire.endTransmission();
}
static inline uint8_t mpuRead(uint8_t reg) {
  Wire.beginTransmission(MPU_I2C_ADDR); Wire.write(reg); Wire.endTransmission(false);
  Wire.requestFrom((int)MPU_I2C_ADDR, 1);
  return Wire.available() ? Wire.read() : 0;
}

// ============================================================================
//  PRESENCE / CONFIG
// ============================================================================
static inline bool imuPresent() {
  // Detect by ADDRESS-ACK first (what i2cscan does — reliable on the C3 Wire),
  // not by a single WHO_AM_I read. The first I2C transaction right after
  // Wire.begin() can glitch (repeated-start hiccup), so a no-retry WHO_AM_I check
  // would wrongly report the IMU absent even though it's sitting on the bus. Retry
  // to ride out that first flaky transaction.
  for (int i = 0; i < 8; i++) {
    Wire.beginTransmission(MPU_I2C_ADDR);
    if (Wire.endTransmission() == 0) return true;     // device ACKed -> present
    delay(5);
  }
  // Fallback: WHO_AM_I value check, also retried.
  // 0x68 MPU-6050 · 0x70 MPU-6500 · 0x71 MPU-9250 — all share the accel registers
  // we use (PWR_MGMT_1, ACCEL_CONFIG, ACCEL_XOUT*), so software steps/fall work on any.
  for (int i = 0; i < 4; i++) {
    uint8_t who = mpuRead(MPU_WHO_AM_I);
    if (who == 0x68 || who == 0x70 || who == 0x71) return true;
    delay(5);
  }
  return false;
}

/**
 * Wake the sensor and arm the motion-detect interrupt on INT (active-high,
 * latched) so a movement/impact can wake the C3 from deep sleep. Safe to call on
 * every boot — the MPU-6050 has no step counter to reset, so re-config is cheap.
 */
static inline void imuConfigure() {
  mpuWrite(MPU_PWR_MGMT_1, 0x00);          // wake from sleep
  delay(10);
  mpuWrite(MPU_ACCEL_CONFIG, 0x00);        // ±2g
  mpuWrite(MPU_CONFIG, 0x01);              // DLPF ~184 Hz (smooths motion detect)
  mpuWrite(MPU_SMPLRT_DIV, 0x04);          // ~200 Hz sample rate

  // Motion-detect interrupt (classic MPU-6050 wake-on-motion sequence).
  mpuWrite(MPU_MOT_THR, 12);               // threshold (~ LSBs); TUNE
  mpuWrite(MPU_MOT_DUR, 20);               // duration (ms-ish); TUNE
  mpuWrite(MPU_MOT_DETECT_CTRL, 0x15);     // accel on-delay for motion engine
  mpuWrite(MPU_INT_PIN_CFG, 0x20);         // LATCH_INT_EN (held until cleared), active-high
  mpuWrite(MPU_INT_ENABLE, 0x40);          // MOT_EN

  (void)mpuRead(MPU_INT_STATUS);           // clear any latched event
}

// ============================================================================
//  ACCEL MAGNITUDE (in g)
// ============================================================================
static inline float imuAccelMagG() {
  Wire.beginTransmission(MPU_I2C_ADDR); Wire.write(MPU_ACCEL_XOUT_H); Wire.endTransmission(false);
  Wire.requestFrom((int)MPU_I2C_ADDR, 6);
  if (Wire.available() < 6) return 1.0f;
  int16_t x = (Wire.read() << 8) | Wire.read();
  int16_t y = (Wire.read() << 8) | Wire.read();
  int16_t z = (Wire.read() << 8) | Wire.read();
  // ±2g full-scale -> 16384 LSB/g
  float fx = x / 16384.0f, fy = y / 16384.0f, fz = z / 16384.0f;
  return sqrtf(fx * fx + fy * fy + fz * fz);
}

// Full 6-axis read: accel in g (±2g -> 16384 LSB/g), gyro in deg/s (±250 -> 131 LSB).
// Burst-reads ACCEL_XOUT_H..GYRO_ZOUT_L (14 bytes incl. temperature) deterministically.
static inline void imuReadRaw(float &ax, float &ay, float &az,
                              float &gx, float &gy, float &gz) {
  Wire.beginTransmission(MPU_I2C_ADDR); Wire.write(MPU_ACCEL_XOUT_H); Wire.endTransmission(false);
  Wire.requestFrom((int)MPU_I2C_ADDR, 14);
  uint8_t b[14] = { 0 }; int n = 0;
  while (n < 14 && Wire.available()) b[n++] = Wire.read();
  auto i16 = [&](int i) -> int16_t { return (int16_t)((b[i] << 8) | b[i + 1]); };
  ax = i16(0) / 16384.0f; ay = i16(2) / 16384.0f; az = i16(4) / 16384.0f;  // 0..5 accel, 6..7 temp
  gx = i16(8) / 131.0f;   gy = i16(10) / 131.0f;  gz = i16(12) / 131.0f;   // 8..13 gyro
}

// Clears + reports the latched motion interrupt (call right after a motion wake).
static inline bool imuMotionFlag() {
  return (mpuRead(MPU_INT_STATUS) & 0x40) != 0;   // MOT_INT bit
}

// ============================================================================
//  SOFTWARE PEDOMETER  — call repeatedly in an awake loop; returns true on a step
// ============================================================================
static inline bool imuPollStep() {
  static bool armed = true;
  static uint32_t lastStepMs = 0;
  float a = imuAccelMagG();
  uint32_t now = millis();
  if (armed && a > STEP_HI_G && (now - lastStepMs) > STEP_MIN_MS) {
    armed = false; lastStepMs = now; return true;     // peak -> count a step
  }
  if (!armed && a < STEP_LO_G) armed = true;          // re-arm on the trough
  return false;
}

// ============================================================================
//  SOFTWARE FALL DETECTION  — sample for windowMs looking for the classic
//  free-fall dip (~0g) followed by an impact spike. Returns true if both seen.
// ============================================================================
static inline bool imuDetectFall(uint32_t windowMs) {
  bool sawFreefall = false;
  uint32_t start = millis();
  while (millis() - start < windowMs) {
    float a = imuAccelMagG();
    if (a < FALL_FREEFALL_G) sawFreefall = true;
    if (sawFreefall && a > FALL_IMPACT_G) return true;  // dip then impact = fall
    delay(8);   // ~125 Hz sampling
  }
  return false;
}
