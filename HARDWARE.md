# HAVEN Hardware Guide

An offline-first ESP-NOW mesh that delivers shelter and resource data and an SOS for unhoused individuals, with no internet, no router, and no cell service, built around a wearable smart-watch. This file covers the watch that physically exists today, how it's wired, and what still needs bench work.

## The watch as it stands

The board is an ESP32-C3 SuperMini. It's a RISC-V chip with WiFi and BLE, it flashes over native USB with auto-download (no BOOT-button dance), and it shows up on macOS as `/dev/cu.usbmodem1101`. Three peripherals share one I²C bus, and a single button drives the interface.

| Part | I²C address | Wiring |
|------|-------------|--------|
| SSD1306 OLED, 0.96" | 0x3C | SDA on GPIO8, SCL on GPIO9 |
| MPU-6500 accel + gyro | 0x68 (WHO_AM_I 0x70) | shares the I²C bus |
| PN532 NFC module (I²C mode) | 0x24 | shares the I²C bus |
| Tactile button | — | GPIO2, active-low to GND (INPUT_PULLUP) |

Note this is an MPU-6500, not the MPU-6050 an earlier draft assumed. It has no on-chip pedometer or free-fall engine, so steps and falls are both computed in software while the CPU is awake. The firmware's `imuPresent()` accepts 0x68, 0x70, or 0x71 so a 6050, 6500, or 9250 all work.

Several things are designed into the firmware but left unwired for now, each gated off by a build flag so their absence breaks nothing: the MPU motion-interrupt wake pin (GPIO3), the battery voltage divider (GPIO4, so battery reports a hardcoded 94%), the USB-5V sense for charge detection (GPIO5), the haptic motor driver (GPIO21), and the PN532 IRQ and reset lines (GPIO20 and GPIO10).

## Bill of materials (watch)

| # | Part | Qty | Notes |
|---|------|-----|-------|
| 1 | ESP32-C3 SuperMini | 1 | RISC-V, WiFi + BLE, native USB, tiny enough to wear |
| 2 | MPU-6500 accel + gyro breakout | 1 | I²C 0x68; software steps and fall |
| 3 | 0.96" SSD1306 OLED, I²C | 1 | I²C 0x3C; text display |
| 4 | PN532 NFC module (v3), set to I²C | 1 | I²C 0x24; food-stamp tag emulation |
| 5 | LiPo 3.7V with protection | 1 | ESP32-C3 SuperMini has onboard charging |
| 6 | Tactile button | 1 | GPIO2, wired to GND, internal pull-up |
| 7 | 3D-printed case + fabric strap | 1 | PLA case, cut strap |

Parts that show up in the wiring notes but aren't populated yet: a 2:1 battery divider (two 100kΩ to GPIO4), a VBUS divider to GPIO5, and a coin vibration motor driven through an NPN transistor from GPIO21. Wire those when you want real battery readout, charge detection, and haptics.

## Wiring (watch)

```
                         ESP32-C3 SuperMini
                        +---------------------+
  LiPo ──── BAT pads ───┤ (onboard charger)   │
                        │              3V3/GND ├─── shared 3V3 + GND rails
  I2C BUS (3 devices):  │ GPIO8=SDA  GPIO9=SCL │   OLED 0x3C · MPU-6500 0x68 · PN532 0x24
  BUTTON:           GND─┤ GPIO2  (INPUT_PULLUP, press pulls LOW)
                        +---------------------+

  Stubbed off in firmware (not populated on this build):
    GPIO3  ← MPU INT (motion wake)     GPIO4 ← battery divider
    GPIO5  ← USB-5V sense              GPIO21 → haptic (via NPN)
    GPIO20 ← PN532 IRQ                 GPIO10 → PN532 RSTPDN
```

The button uses the chip's internal pull-up, so a press reads LOW and no external resistor is needed. Serial runs over the native USB (`ARDUINO_USB_CDC_ON_BOOT=1`), which frees the UART pins but means the port drops whenever the chip enters deep sleep. That's why the bench build stays awake. If devices in a real mesh can't hear each other, check that `ESPNOW_CHANNEL` matches everywhere and that every device shares the same `HAVEN_PSK`, since a key mismatch silently drops frames at HMAC verification by design.

## Optional mesh boards

The mesh design has two more roles, and their firmware still builds under the `esp32dev` platform even though the demo replaces them with a laptop gateway. A beacon (`src/beacon.cpp`, env `beacon`) is a mains-powered ESP32 at a shelter that broadcasts bed and meal counts and acknowledges an SOS. A repeater (`src/repeater.cpp`, env `repeater`) is a bare ESP32, ideally with an external antenna, that verifies a frame, decrements its TTL, and re-floods it to reach farther. `MESH_DEFAULT_TTL` is 3, so a frame survives three hops of roughly 30 to 50 meters each indoors. Raise it in `include/haven_mesh.h` for a sprawling site. Neither board is required to run the current demo.

## Build, flash, demo

The watch has three C3 builds. `node` is the production deep-sleep build that wakes on a timer and the button. `node-bench` stays awake over USB and runs the interactive UI, and it's the one we demo. `node-gateway` is the bench build plus WiFi, so the watch can reach a laptop over HTTP.

```bash
# Interactive bench build (stays awake, full UI)
pio run -e node-bench -t upload --upload-port /dev/cu.usbmodem1101
pio device monitor -e node-bench          # run this in your own terminal

# Scan the I2C bus if the screen or IMU misbehaves
pio run -e i2cscan -t upload && pio device monitor -e i2cscan

# Optional mesh boards
pio run -e beacon   -t upload
pio run -e repeater -t upload
```

The interface: tap the button to move to the next screen, hold it about a second to act. Screens stay put so nothing scrolls past before you can read it. You cycle through HAVEN (steps, battery, mesh), MOTION (live accelerometer axes), RESOURCES, FOOD STAMP (hold to present the NFC tag), SOS (hold to send), and HOST MODE (hold to pair a laptop over BLE or WiFi). Turn the watch face-up and the screen wakes; face-down and it powers off. When the accelerometer sees a drop below about 0.40g followed by an impact above 3.20g, a FALL screen overrides everything: tap to say you're fine, hold to send a fall SOS, or wait and it sends on its own.

For the laptop-as-beacon path, flash `node-gateway` with `./flash-gateway.sh`. It prompts for your WiFi, detects the watch's port and your computer's IP, and injects the credentials at build time so they never land in git. The watch then GETs `/beacon` for live resource numbers, POSTs an SOS to `/sos`, and POSTs telemetry to `/api/watch/telemetry` every fifteen seconds. Captive-portal WiFi won't work, so use a phone hotspot with a WPA2 password or share the computer's own connection.

Feature flags for the watch live in `platformio.ini` under the node environments: `ENABLE_IMU`, `ENABLE_NFC`, `DISPLAY_OLED`, `ENABLE_BLE_HOST`, `ENABLE_WIFI_HOST`, `HAVEN_FS_HOST` (the domain the NFC tap opens), plus `BTN_ACTIVE_LOW`, `BATTERY_FAKE_PCT`, `ENABLE_MOTION_WAKE`, and `ENABLE_VBUS_SENSE` for the stubbed hardware, and `SOS_GATEWAY_URL`, `BEACON_GATEWAY_URL`, `WATCH_WIFI_SSID`, `WATCH_WIFI_PASS` for the gateway.

## What's verified, and what isn't

Confirmed on the real board this build: flashing works over USB-JTAG, the I²C scan finds the OLED at 0x3C, the MPU-6500 at 0x68, and the PN532 at 0x24. The accelerometer reads about 1g at rest and the gyro tracks motion into the hundreds of degrees per second. Button navigation works after the active-low fix, and the step thresholds were raised (`STEP_HI_G 1.45`, `STEP_LO_G 0.80`, `STEP_MIN_MS 350`) to stop phantom counts. The OLED renders every screen, an SOS builds a properly signed frame, and battery shows the hardcoded 94%.

Still waiting on hardware: the PN532 iPhone tap is parked, since the Type-4 tag emulation in `include/haven_nfc.h` compiles but isn't tuned against a real phone (its APDU timing varies by PN532 firmware and iOS version). The ESP-NOW receive path and the two-way SOS ACK want a second ESP32 acting as a beacon, or you lean on the laptop gateway instead. And the real battery divider, the MPU interrupt wiring, and the haptic motor are all still stubbed out.

## Roadmap

Replay-hardening for the HMAC layer is the main gap: a monotonic counter or timestamp inside the signed JSON so a captured-but-valid frame can't be rebroadcast later, since today the msg-id dedup only covers recently-seen ids. Beyond that, move the PSK out of `haven_frame.h` into a git-ignored key file and rotate it per deployment, add OTA reflash over BLE or the host AP, wire the real battery divider and MPU interrupt, bench-validate the PN532 tap, and polish the OLED icons and multi-language UI for low-literacy or non-English wearers.
