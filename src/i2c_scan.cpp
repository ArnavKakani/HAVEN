/**********************************************************************************
 *  HAVEN :: I2C BUS SCANNER  (bench bring-up tool)
 *  --------------------------------------------------------------------------
 *  Flash this to the watch (XIAO ESP32-C3) to confirm the OLED, MPU-6050, and
 *  PN532 actually answer on the shared I2C bus BEFORE trusting the full firmware.
 *  It isolates "is the wiring/mode right" from "is the code right".
 *
 *    pio run -e i2cscan -t upload && pio device monitor -e i2cscan
 *
 *  Re-scans every 3s so you can wiggle wires and watch devices appear/disappear.
 *********************************************************************************/

#include <Arduino.h>
#include <Wire.h>

// Watch I2C pins (ESP32-C3 SuperMini: GPIO8 SDA, GPIO9 SCL). Override with -D.
#ifndef I2C_SDA
#define I2C_SDA 8
#endif
#ifndef I2C_SCL
#define I2C_SCL 9
#endif

struct Known { uint8_t addr; const char *name; };
static const Known KNOWN[] = {
  { 0x3C, "SSD1306 OLED" },        { 0x3D, "SSD1306 OLED (alt addr)" },
  { 0x68, "MPU-6050" },            { 0x69, "MPU-6050 (AD0 high)" },
  { 0x24, "PN532 NFC (I2C mode)" },
};

static const char *nameFor(uint8_t a) {
  for (const auto &k : KNOWN) if (k.addr == a) return k.name;
  return "unknown device";
}

static void scan() {
  Serial.printf("\nScanning I2C  (SDA=GPIO%d, SCL=GPIO%d) ...\n", I2C_SDA, I2C_SCL);
  int found = 0;
  bool oled = false, mpu = false, pn = false;

  for (uint8_t a = 1; a < 127; a++) {
    Wire.beginTransmission(a);
    if (Wire.endTransmission() == 0) {
      found++;
      Serial.printf("  found 0x%02X  -> %s\n", a, nameFor(a));
      if (a == 0x3C || a == 0x3D) oled = true;
      if (a == 0x68 || a == 0x69) mpu = true;
      if (a == 0x24)              pn  = true;
    }
  }
  if (!found) Serial.println(F("  (no devices responded)"));

  Serial.println(F("--- expected on the HAVEN watch ---"));
  Serial.printf("  [%s] OLED     0x3C\n", oled ? "OK" : "  ");
  Serial.printf("  [%s] MPU-6050 0x68\n", mpu  ? "OK" : "  ");
  Serial.printf("  [%s] PN532    0x24\n", pn   ? "OK" : "  ");

  if (!found)
    Serial.println(F("  ! Nothing at all -> check SDA(GPIO6)/SCL(GPIO7), 3V3, and GND."));
  else {
    if (!pn)   Serial.println(F("  ! PN532 missing -> set its DIP switch to I2C; check VCC/SDA/SCL."));
    if (!oled) Serial.println(F("  ! OLED missing -> some modules are 0x3D; check wiring."));
    if (!mpu)  Serial.println(F("  ! MPU-6050 missing -> check VCC/SDA/SCL (AD0 low = 0x68)."));
  }
}

void setup() {
  Serial.begin(115200);
  delay(300);
  Wire.begin(I2C_SDA, I2C_SCL);
  Wire.setClock(100000);   // slow clock = most forgiving for bring-up
  Serial.println(F("\n=== HAVEN I2C scanner ==="));
}

void loop() {
  scan();
  delay(3000);
}
