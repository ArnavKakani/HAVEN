/**********************************************************************************
 *  HAVEN  ::  TEXT DISPLAY ABSTRACTION
 *  --------------------------------------------------------------------------
 *  The watch screen is text-only. This header hides WHICH panel is fitted behind
 *  one tiny API:
 *
 *      displayBegin();
 *      displayShow(title, line1, line2, line3);
 *
 *  Pick the backend with a build flag (see platformio.ini):
 *
 *      DISPLAY_SERIAL  (default) — ASCII dashboard to the Serial Monitor. Great
 *                                  for development before any panel is wired.
 *      DISPLAY_OLED              — 128x64 SSD1306 OLED over I2C (shares the IMU
 *                                  bus). Needs Adafruit_GFX + Adafruit_SSD1306.
 *      DISPLAY_EINK              — see note; E-Ink holds text at zero power during
 *                                  deep sleep (best battery, slower refresh).
 *
 *  Included by exactly one translation unit (main.cpp).
 *********************************************************************************/

#pragma once
#include <Arduino.h>

// Default backend if none was set by the build.
#if !defined(DISPLAY_SERIAL) && !defined(DISPLAY_OLED) && !defined(DISPLAY_EINK)
#define DISPLAY_SERIAL 1
#endif

#if defined(DISPLAY_OLED)
  #include <Wire.h>
  #include <Adafruit_GFX.h>
  #include <Adafruit_SSD1306.h>
  #ifndef OLED_ADDR
  #define OLED_ADDR 0x3C
  #endif
  static Adafruit_SSD1306 g_oled(128, 64, &Wire, -1);
#endif

#if defined(DISPLAY_EINK)
  // 2.13" B/W panel (Waveshare GxEPD2_213_B74). Change the class to match yours.
  // Pins mirror main.cpp's PIN_EINK_* (SCK=18, MOSI=23 are the VSPI defaults).
  #include <GxEPD2_BW.h>
  #ifndef EINK_CS
  #define EINK_CS   5
  #define EINK_DC   27
  #define EINK_RST  14
  #define EINK_BUSY 4
  #endif
  static GxEPD2_BW<GxEPD2_213_B74, GxEPD2_213_B74::HEIGHT>
    g_eink(GxEPD2_213_B74(EINK_CS, EINK_DC, EINK_RST, EINK_BUSY));
#endif

// ============================================================================
//  INIT
// ============================================================================
static inline void displayBegin() {
#if defined(DISPLAY_OLED)
  // NOTE: the caller (main.cpp setup) already did Wire.begin(I2C_SDA, I2C_SCL).
  // Don't re-init here — a bare Wire.begin() would reset to default pins.
  if (!g_oled.begin(SSD1306_SWITCHCAPVCC, OLED_ADDR)) {
    Serial.println(F("[DISP] SSD1306 not found — falling back to Serial only."));
  }
  g_oled.clearDisplay();
  g_oled.setTextColor(SSD1306_WHITE);
  g_oled.display();
#elif defined(DISPLAY_EINK)
  g_eink.init(115200);
  g_eink.setRotation(1);
  g_eink.setTextColor(GxEPD_BLACK);
#endif
  Serial.println(F("[DISP] Display ready."));
}

// Power the panel on/off (used for the face-down = screen-off behavior).
static inline void displayPower(bool on) {
#if defined(DISPLAY_OLED)
  g_oled.ssd1306_command(on ? SSD1306_DISPLAYON : SSD1306_DISPLAYOFF);
#endif
}

// ============================================================================
//  SHOW  — render up to a title + three lines of text
// ============================================================================
static inline void displayShow(const String &title,
                               const String &l1,
                               const String &l2 = "",
                               const String &l3 = "") {
#if defined(DISPLAY_OLED)
  g_oled.clearDisplay();
  g_oled.setTextSize(1);
  g_oled.setCursor(0, 0);   g_oled.println(title);
  g_oled.drawFastHLine(0, 10, 128, SSD1306_WHITE);
  g_oled.setCursor(0, 16);  g_oled.println(l1);
  g_oled.setCursor(0, 30);  g_oled.println(l2);
  g_oled.setCursor(0, 44);  g_oled.println(l3);
  g_oled.display();

#elif defined(DISPLAY_EINK)
  // E-Ink holds this text with ZERO power while the ESP32 deep-sleeps — ideal for
  // a glanceable watch face. Full-window refresh (use partial windows for speed
  // once you've picked a panel). hibernate() drops the panel to ~0 µA after draw.
  g_eink.setFullWindow();
  g_eink.firstPage();
  do {
    g_eink.fillScreen(GxEPD_WHITE);
    g_eink.setCursor(4, 18);  g_eink.print(title);
    g_eink.setCursor(4, 44);  g_eink.print(l1);
    g_eink.setCursor(4, 68);  g_eink.print(l2);
    g_eink.setCursor(4, 92);  g_eink.print(l3);
  } while (g_eink.nextPage());
  g_eink.hibernate();

#else  // DISPLAY_SERIAL
  auto pad = [](String s) { while (s.length() < 30) s += ' '; return "  | " + s + "|"; };
  Serial.println();
  Serial.println(F("  +-------------------------------+"));
  Serial.println(pad(title));
  Serial.println(F("  +-------------------------------+"));
  Serial.println(pad(l1));
  if (l2.length()) Serial.println(pad(l2));
  if (l3.length()) Serial.println(pad(l3));
  Serial.println(F("  +-------------------------------+"));
#endif
}
