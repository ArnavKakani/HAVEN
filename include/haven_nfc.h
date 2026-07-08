/**********************************************************************************
 *  HAVEN  ::  NFC  (PN532 — Type-4 tag emulation for iPhone)
 *  --------------------------------------------------------------------------
 *  Goal: let an iPhone TAP the watch to read a "digital food-stamp" credential.
 *  Apple does not allow third-party card emulation on the phone, but iPhones DO
 *  read NFC tags in the background. So the watch acts as the TAG: the PN532 is
 *  put into ISO-14443-4 target mode and emulates an NFC Forum Type-4 tag exposing
 *  one NDEF record — a signed URI token. The iPhone reads it and (via a Universal
 *  Link / app) verifies + redeems the balance server-side.
 *
 *  This is a compact, self-contained PN532 I2C driver (no external NFC library):
 *  command framing, ACK handling, SAMConfiguration, and a Type-4 APDU state
 *  machine (SELECT app / SELECT CC / READ CC / SELECT NDEF / READ NDEF).
 *
 *  >>> BENCH VALIDATION REQUIRED <<<  Tag emulation timing is finicky and varies
 *  by PN532 board/firmware and by iOS version. Treat the APDU flow below as a
 *  correct-by-construction starting point to verify against a real iPhone.
 *
 *  Wiring: PN532 in I2C mode (set the board's DIP switches to I2C), sharing the
 *  watch's SDA/SCL with the OLED + MPU-6050. IRQ + RSTPDN go to GPIOs (see main).
 *  Caller must Wire.begin(SDA,SCL) first.
 *********************************************************************************/

#pragma once
#include <Arduino.h>
#include <Wire.h>

#ifndef PN532_I2C_ADDR
#define PN532_I2C_ADDR 0x24
#endif

// NFC Forum Type-4 "NDEF Tag Application" AID.
static const uint8_t NDEF_AID[7] = { 0xD2, 0x76, 0x00, 0x00, 0x85, 0x01, 0x01 };

// Capability Container: NDEF file id E104, max NDEF size 0x00FF, read-only.
static const uint8_t NFC_CC_FILE[15] = {
  0x00, 0x0F, 0x20, 0x00, 0xFF, 0x00, 0xFF,
  0x04, 0x06, 0xE1, 0x04, 0x00, 0xFF, 0x00, 0xFF
};

// The NDEF file we serve: [NLEN_hi][NLEN_lo][NDEF message]. Built by nfcSetToken().
static uint8_t  g_ndefFile[256];
static uint16_t g_ndefLen = 0;          // total bytes in g_ndefFile (incl. 2-byte NLEN)

// ============================================================================
//  PN532 FRAME I/O (I2C)
// ============================================================================
static inline bool pn532ReadReady() {
  Wire.requestFrom((int)PN532_I2C_ADDR, 1);
  return Wire.available() && (Wire.read() & 0x01);   // bit0 = ready
}

// Send a command frame: 00 00 FF LEN LCS D4 <cmd+data...> DCS 00
static inline void pn532WriteCommand(const uint8_t *cmd, uint8_t cmdLen) {
  uint8_t len = cmdLen + 1;                 // +1 for TFI (0xD4)
  uint8_t lcs = (uint8_t)(~len + 1);
  uint8_t dcs = 0xD4;
  Wire.beginTransmission(PN532_I2C_ADDR);
  Wire.write((uint8_t)0x00); Wire.write((uint8_t)0x00); Wire.write((uint8_t)0xFF);
  Wire.write(len); Wire.write(lcs);
  Wire.write((uint8_t)0xD4);
  for (uint8_t i = 0; i < cmdLen; i++) { Wire.write(cmd[i]); dcs += cmd[i]; }
  Wire.write((uint8_t)(~dcs + 1));
  Wire.write((uint8_t)0x00);
  Wire.endTransmission();
}

// Wait for + consume the 6-byte ACK (00 00 FF 00 FF 00).
static inline bool pn532ReadAck(uint16_t timeoutMs) {
  uint32_t start = millis();
  while (!pn532ReadReady()) { if (millis() - start > timeoutMs) return false; delay(1); }
  uint8_t ack[7];
  Wire.requestFrom((int)PN532_I2C_ADDR, 7);
  for (int i = 0; i < 7 && Wire.available(); i++) ack[i] = Wire.read();
  // ack[0] is the ready byte; ack[1..6] should be 00 00 FF 00 FF 00
  return ack[2] == 0x00 && ack[3] == 0xFF && ack[4] == 0x00 && ack[5] == 0xFF;
}

// Read a response frame's data payload (after TFI+PD0). Returns payload length.
static inline int pn532ReadResponse(uint8_t *buf, uint8_t bufLen, uint16_t timeoutMs) {
  uint32_t start = millis();
  while (!pn532ReadReady()) { if (millis() - start > timeoutMs) return -1; delay(1); }
  // Read generously; frame: RDY 00 00 FF LEN LCS TFI(0xD5) PD0 <data...> DCS 00
  uint8_t raw[64];
  int n = (int)bufLen + 8; if (n > 64) n = 64;
  Wire.requestFrom((int)PN532_I2C_ADDR, n);
  int got = 0;
  while (Wire.available() && got < 64) raw[got++] = Wire.read();
  if (got < 7) return -1;
  uint8_t len = raw[4];                      // frame length (TFI + data)
  if (len < 2) return 0;
  int dataLen = len - 2;                     // minus TFI + PD0
  int idx = 7;                               // raw[7] = first data byte
  int out = 0;
  for (int i = 0; i < dataLen && idx < got && out < bufLen; i++) buf[out++] = raw[idx++];
  return out;
}

// ============================================================================
//  INIT
// ============================================================================
static inline bool nfcBegin() {
  // Wake + GetFirmwareVersion (0x02)
  uint8_t fw[] = { 0x02 };
  pn532WriteCommand(fw, 1);
  if (!pn532ReadAck(50)) { Serial.println(F("[NFC] no ACK to GetFirmwareVersion.")); return false; }
  uint8_t resp[8];
  if (pn532ReadResponse(resp, sizeof(resp), 100) < 4) { Serial.println(F("[NFC] no firmware resp.")); return false; }
  Serial.print(F("[NFC] PN532 fw chip=0x")); Serial.println(resp[0], HEX);

  // SAMConfiguration: normal mode, no timeout, IRQ used.
  uint8_t sam[] = { 0x14, 0x01, 0x00, 0x01 };
  pn532WriteCommand(sam, sizeof(sam));
  if (!pn532ReadAck(50)) return false;
  uint8_t r2[4]; pn532ReadResponse(r2, sizeof(r2), 100);
  Serial.println(F("[NFC] PN532 ready."));
  return true;
}

// ============================================================================
//  BUILD THE NDEF FILE  — one URI record from an https token URL.
//  Pass the URL WITHOUT the scheme, e.g. "haven.gov/fs?t=ABC123" (we prepend the
//  0x04 = "https://" URI prefix that NDEF defines).
// ============================================================================
static inline void nfcSetToken(const char *urlNoScheme) {
  uint8_t uriLen = (uint8_t)strlen(urlNoScheme);
  uint8_t payloadLen = uriLen + 1;          // +1 for the prefix byte

  uint8_t msg[200]; uint16_t m = 0;
  msg[m++] = 0xD1;                          // MB|ME|SR|TNF=0x01 (well-known)
  msg[m++] = 0x01;                          // type length
  msg[m++] = payloadLen;                    // payload length
  msg[m++] = 0x55;                          // type 'U' (URI)
  msg[m++] = 0x04;                          // URI prefix 0x04 = "https://"
  for (uint8_t i = 0; i < uriLen; i++) msg[m++] = (uint8_t)urlNoScheme[i];

  g_ndefFile[0] = (uint8_t)(m >> 8);        // NLEN
  g_ndefFile[1] = (uint8_t)(m & 0xFF);
  memcpy(&g_ndefFile[2], msg, m);
  g_ndefLen = m + 2;
}

// ============================================================================
//  TAG EMULATION  — present the NDEF token until an iPhone reads it or timeout.
//  Returns true if the reader completed an NDEF read.
//  (Uses tgInitAsTarget 0x8C, then tgGetData 0x86 / tgSetData 0x8E for APDUs.)
// ============================================================================
static inline bool nfcPresentOnce(uint16_t timeoutMs) {
  // tgInitAsTarget: PICC-only (ISO14443-4), with MIFARE + FeliCa + NFCID params.
  uint8_t tg[] = {
    0x8C, 0x04,                                  // cmd, mode = PICC only (passive)
    0x08, 0x00, 0x12, 0x34, 0x56, 0x40,          // MIFARE: SENS_RES, NFCID1, SEL_RES
    0x01, 0xFE, 0xA2, 0xA3, 0xA4, 0xA5, 0xA6, 0xA7, 0xC0, 0xC1, 0xC2, 0xC3,
    0xC4, 0xC5, 0xC6, 0xC7, 0xFF, 0xFF,          // FeliCa params (18)
    0xAA, 0x99, 0x88, 0x77, 0x66, 0x55, 0x44, 0x33, 0x22, 0x11,  // NFCID3t (10)
    0x00, 0x00                                   // general/historical bytes len
  };
  pn532WriteCommand(tg, sizeof(tg));
  if (!pn532ReadAck(50)) return false;
  uint8_t init[64];
  if (pn532ReadResponse(init, sizeof(init), timeoutMs) < 0) return false;  // wait for reader

  bool ndefRead = false;
  uint8_t selectedFile = 0;                      // 0=none, 1=CC, 2=NDEF
  uint32_t start = millis();
  while (millis() - start < timeoutMs) {
    // tgGetData: pull the reader's APDU.
    uint8_t getData[] = { 0x86 };
    pn532WriteCommand(getData, 1);
    if (!pn532ReadAck(20)) break;
    uint8_t apdu[64];
    int n = pn532ReadResponse(apdu, sizeof(apdu), 200);
    if (n <= 1) { delay(2); continue; }          // apdu[0] is status byte

    uint8_t *c = &apdu[1]; int clen = n - 1;     // skip PN532 status byte
    uint8_t respBuf[260]; int rlen = 0;

    if (clen >= 4 && c[1] == 0xA4) {             // SELECT
      if (clen >= 12 && memcmp(&c[5], NDEF_AID, 7) == 0) {           // SELECT app by AID
        rlen = 0; respBuf[rlen++] = 0x90; respBuf[rlen++] = 0x00;
      } else if (clen >= 7 && c[5] == 0xE1 && c[6] == 0x03) {        // SELECT CC
        selectedFile = 1; respBuf[rlen++] = 0x90; respBuf[rlen++] = 0x00;
      } else if (clen >= 7 && c[5] == 0xE1 && c[6] == 0x04) {        // SELECT NDEF
        selectedFile = 2; respBuf[rlen++] = 0x90; respBuf[rlen++] = 0x00;
      } else { respBuf[rlen++] = 0x6A; respBuf[rlen++] = 0x82; }      // file not found
    } else if (clen >= 5 && c[1] == 0xB0) {      // READ BINARY
      uint16_t off = (c[2] << 8) | c[3];
      uint8_t  le  = c[4];
      const uint8_t *src = nullptr; uint16_t srcLen = 0;
      if (selectedFile == 1) { src = NFC_CC_FILE; srcLen = sizeof(NFC_CC_FILE); }
      else if (selectedFile == 2) { src = g_ndefFile; srcLen = g_ndefLen; }
      if (src && off < srcLen) {
        uint16_t cnt = (off + le > srcLen) ? (srcLen - off) : le;
        for (uint16_t i = 0; i < cnt; i++) respBuf[rlen++] = src[off + i];
        respBuf[rlen++] = 0x90; respBuf[rlen++] = 0x00;
        if (selectedFile == 2 && off + cnt >= srcLen) ndefRead = true;  // full read done
      } else { respBuf[rlen++] = 0x6A; respBuf[rlen++] = 0x82; }
    } else {
      respBuf[rlen++] = 0x6D; respBuf[rlen++] = 0x00;                 // INS not supported
    }

    // tgSetData: hand the response back to the reader.
    uint8_t set[1 + 260]; set[0] = 0x8E;
    for (int i = 0; i < rlen; i++) set[1 + i] = respBuf[i];
    pn532WriteCommand(set, 1 + rlen);
    if (!pn532ReadAck(20)) break;
    uint8_t ok[4]; pn532ReadResponse(ok, sizeof(ok), 100);

    if (ndefRead) return true;                   // iPhone has read the token
  }
  return ndefRead;
}
