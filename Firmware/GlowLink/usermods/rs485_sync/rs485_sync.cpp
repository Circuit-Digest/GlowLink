/*
 * rs485_sync.cpp
 * RS-485 state sync between GlowLink boards (WLED usermod)
 *
 * GlowLink: Universal LED Controller
 *
 * Copyright (c) 2026 Dharagesh and Circuit Digest
 * https://github.com/Circuit-Digest/GlowLink
 * Licensed under the European Union Public Licence v1.2 (EUPL-1.2)
 */

/*
   ██████╗ ██╗      ██████╗ ██╗    ██╗██╗     ██╗███╗   ██╗██╗  ██╗
  ██╔════╝ ██║     ██╔═══██╗██║    ██║██║     ██║████╗  ██║██║ ██╔╝
  ██║  ███╗██║     ██║   ██║██║ █╗ ██║██║     ██║██╔██╗ ██║█████╔╝
  ██║   ██║██║     ██║   ██║██║███╗██║██║     ██║██║╚██╗██║██╔═██╗
  ╚██████╔╝███████╗╚██████╔╝╚███╔███╔╝███████╗██║██║ ╚████║██║  ██╗
   ╚═════╝ ╚══════╝ ╚═════╝  ╚══╝╚══╝ ╚══════╝╚═╝╚═╝  ╚═══╝╚═╝  ╚═╝
*/

/*
 * RS-485 state sync for GlowLink (Universal LED Controller) (WLED v16.0.1 usermod, EUPL-1.2).
 *
 * A board that is on the network sends its WLED state over RS-485; boards that are offline
 * apply it. This is the wired counterpart of WLED's own ESP-NOW sync (wled00/udp.cpp:
 * notify() sends, espNowReceiveCB() ignores packets while WLED_CONNECTED).
 *
 * Hardware (rev 1 PCB): MAX3485 half-duplex transceiver, RO -> GPIO16, DI <- GPIO17,
 * DE and /RE tied together on GPIO4 (10 k pull-down = receive). An idle bus can pick up noise bytes,
 * so every frame carries a sync word, a length and a CRC, and anything else is dropped.
 *
 * Frame:  0xA5 0x5A | type (1) | source id (2, LE) | sequence (1) | length (2, LE) | payload | CRC-16 (2, LE)
 *         CRC-16/CCITT-FALSE (poly 0x1021, init 0xFFFF) over type .. payload.
 * Type 0x01 payload: WLED state JSON as produced by serializeState(forPreset = true,
 * segmentBounds = false) plus "tb" (effect timebase), so the receiver keeps its own segment
 * bounds and LED counts, never loads a preset id it may not have, and runs effects in phase.
 */
#include "wled.h"
#include <driver/gpio.h>

class RS485Sync : public Usermod {
  private:
    enum Role : uint8_t { ROLE_AUTO = 0, ROLE_SEND = 1, ROLE_RECEIVE = 2, ROLE_BOTH = 3 };

    static constexpr uint8_t  SYNC0 = 0xA5, SYNC1 = 0x5A;
    static constexpr uint8_t  TYPE_STATE = 0x01;
    static constexpr size_t   HEADER_LEN = 6;            // type, src(2), seq, len(2) after the sync word
    static constexpr size_t   MAX_PAYLOAD = 2048;
    static constexpr uint32_t MIN_GAP_MS = 40;           // coalesce bursts (slider drags) to <= 25 frames/s
    static constexpr uint32_t RX_FRAME_TIMEOUT_MS = 50;  // drop a half-received frame after this silence
    static constexpr uint8_t  JSON_LOCK_RS485 = 101;     // only used to tag the JSON buffer lock owner

    static const char _name[];
    static const char _enabled[];
    static const char _role[];
    static const char _baud[];
    static const char _rxPin[];
    static const char _txPin[];
    static const char _dePin[];
    static const char _resync[];

    // settings
    bool     enabled  = true;
    uint8_t  role     = ROLE_AUTO;
    uint32_t baud     = 460800;
    int8_t   rxPin    = 16;
    int8_t   txPin    = 17;
    int8_t   dePin    = 4;
    uint16_t resyncMs = 2000;                            // full-state repeat so late joiners catch up (0 = off)

    // runtime
    bool     portOpen = false;
    bool     needReopen = false;
    bool     pending = false;                            // local state changed, not sent yet
    bool     applyingRx = false;                         // true while we apply a received state (no echo)
    uint16_t srcId = 0;
    uint8_t  txSeq = 0;
    uint32_t lastSend = 0;
    uint32_t lastRxByte = 0;
    uint32_t lastApplied = 0;

    uint8_t  rxBuf[HEADER_LEN + MAX_PAYLOAD + 2];
    size_t   rxPos = 0;                                  // bytes stored in rxBuf
    uint8_t  syncState = 0;                              // 0: want SYNC0, 1: want SYNC1, 2: in frame
    uint8_t  txBuf[2 + HEADER_LEN + MAX_PAYLOAD + 2];

    // statistics (shown on the Info page and in /json/info "rs485")
    uint32_t txFrames = 0, rxFrames = 0, rxApplied = 0, crcErrors = 0, jsonErrors = 0, overflows = 0;
    managed_pin_type pins[3];

    static uint16_t crc16(const uint8_t *data, size_t len) {
      uint16_t crc = 0xFFFF;
      while (len--) {
        crc ^= (uint16_t)(*data++) << 8;
        for (unsigned i = 0; i < 8; i++) crc = (crc & 0x8000) ? (crc << 1) ^ 0x1021 : (crc << 1);
      }
      return crc;
    }

    bool sending() const {
      if (!enabled || !portOpen) return false;
      return role == ROLE_SEND || role == ROLE_BOTH || (role == ROLE_AUTO && WLED_CONNECTED);
    }

    bool receiving() const {
      if (!enabled || !portOpen) return false;
      return role == ROLE_RECEIVE || role == ROLE_BOTH || (role == ROLE_AUTO && !WLED_CONNECTED);
    }

    const char *roleName() const {
      switch (role) {
        case ROLE_SEND:    return "send";
        case ROLE_RECEIVE: return "receive";
        case ROLE_BOTH:    return "send + receive";
        default:           return "auto";
      }
    }

    void openPort() {
      if (portOpen || !enabled) return;
      pins[0] = {rxPin, false};
      pins[1] = {txPin, true};
      pins[2] = {dePin, true};
      if (!PinManager::allocateMultiplePins(pins, 3, PinOwner::UM_Unspecified)) {
        DEBUG_PRINTLN(F("RS485Sync: pins in use, disabled"));
        enabled = false;
        return;
      }
      pinMode(dePin, OUTPUT);
      digitalWrite(dePin, LOW);                          // receive (DE low, /RE low)
      Serial1.setRxBufferSize(4096);                     // must precede begin(); WLED's loop can stall for tens of ms
      Serial1.begin(baud, SERIAL_8N1, rxPin, txPin);
      gpio_pullup_en((gpio_num_t)rxPin);                 // RO is Hi-Z while /RE is high (during our own TX)
      srcId = (uint16_t)(ESP.getEfuseMac() >> 32) ^ (uint16_t)ESP.getEfuseMac();
      syncState = 0;
      rxPos = 0;
      portOpen = true;
    }

    void closePort() {
      if (!portOpen) return;
      Serial1.end();
      digitalWrite(dePin, LOW);
      PinManager::deallocateMultiplePins(pins, 3, PinOwner::UM_Unspecified);
      portOpen = false;
    }

    // ---- transmit -------------------------------------------------------------------------

    bool busIdle(uint32_t now) const {
      // a fixed per-board hold-off (3..10 ms) keeps two senders from starting together
      return syncState == 0 && (now - lastRxByte) > (3 + (srcId & 7));
    }

    void sendState() {
      if (!requestJSONBufferLock(JSON_LOCK_RS485)) return;   // try again on the next loop
      pDoc->clear();
      JsonObject root = pDoc->to<JsonObject>();
      serializeState(root, true, true, false);
      // effect timebase, advanced by the time the frame spends on the wire
      size_t estimate = measureJson(*pDoc) + 2 + HEADER_LEN + 2 + 16;
      root["tb"] = millis() + strip.timebase + (uint32_t)((estimate * 10000ULL) / baud);
      size_t need = measureJson(*pDoc);                  // serializeJson() would truncate silently
      size_t len = (need < MAX_PAYLOAD) ? serializeJson(*pDoc, (char *)txBuf + 2 + HEADER_LEN, MAX_PAYLOAD) : 0;
      releaseJSONBufferLock();
      if (len == 0 || len != need) {
        overflows++;
        pending = false;
        return;
      }
      txBuf[0] = SYNC0;
      txBuf[1] = SYNC1;
      txBuf[2] = TYPE_STATE;
      txBuf[3] = srcId & 0xFF;
      txBuf[4] = srcId >> 8;
      txBuf[5] = txSeq++;
      txBuf[6] = len & 0xFF;
      txBuf[7] = len >> 8;
      uint16_t crc = crc16(txBuf + 2, HEADER_LEN + len);
      txBuf[2 + HEADER_LEN + len]     = crc & 0xFF;
      txBuf[2 + HEADER_LEN + len + 1] = crc >> 8;

      digitalWrite(dePin, HIGH);                         // driver on, receiver off
      delayMicroseconds(5);
      Serial1.write(txBuf, 2 + HEADER_LEN + len + 2);
      Serial1.flush();                                   // blocks until the last stop bit has left
      delayMicroseconds(5);
      digitalWrite(dePin, LOW);
      while (Serial1.available()) Serial1.read();        // discard whatever RO produced while disabled
      syncState = 0;
      rxPos = 0;

      pending = false;
      lastSend = millis();
      txFrames++;
    }

    // ---- receive --------------------------------------------------------------------------

    void handleFrame() {
      rxFrames++;
      uint8_t  type = rxBuf[0];
      uint16_t src  = rxBuf[1] | (rxBuf[2] << 8);
      uint16_t len  = rxBuf[4] | (rxBuf[5] << 8);
      if (type != TYPE_STATE || src == srcId || !receiving()) return;
      if (!requestJSONBufferLock(JSON_LOCK_RS485)) return;
      DeserializationError err = deserializeJson(*pDoc, (const char *)(rxBuf + HEADER_LEN), len);
      if (err) {
        jsonErrors++;
      } else {
        applyingRx = true;
        deserializeState(pDoc->as<JsonObject>(), CALL_MODE_NOTIFICATION);
        applyingRx = false;
        rxApplied++;
        lastApplied = millis();
      }
      releaseJSONBufferLock();
    }

    void receiveBytes(uint32_t now) {
      if (syncState != 0 && (now - lastRxByte) > RX_FRAME_TIMEOUT_MS) { syncState = 0; rxPos = 0; }
      int budget = 4096;                                 // bound the work done per loop()
      while (Serial1.available() && budget--) {
        uint8_t c = Serial1.read();
        lastRxByte = now;
        if (syncState == 0) { if (c == SYNC0) syncState = 1; continue; }
        if (syncState == 1) { syncState = (c == SYNC1) ? 2 : (c == SYNC0 ? 1 : 0); rxPos = 0; continue; }
        rxBuf[rxPos++] = c;
        if (rxPos < HEADER_LEN) continue;
        size_t len = rxBuf[4] | (rxBuf[5] << 8);
        if (len > MAX_PAYLOAD) { overflows++; syncState = 0; rxPos = 0; continue; }
        if (rxPos < HEADER_LEN + len + 2) continue;
        uint16_t got = rxBuf[HEADER_LEN + len] | (rxBuf[HEADER_LEN + len + 1] << 8);
        if (got == crc16(rxBuf, HEADER_LEN + len)) handleFrame();
        else crcErrors++;
        syncState = 0;
        rxPos = 0;
      }
    }

  public:
    void setup() override {
      openPort();
    }

    void loop() override {
      if (needReopen) { closePort(); needReopen = false; openPort(); }
      if (!enabled || !portOpen) return;
      uint32_t now = millis();
      receiveBytes(now);
      if (!sending()) return;
      bool due = pending && (now - lastSend) >= MIN_GAP_MS;
      bool resync = resyncMs && (now - lastSend) >= resyncMs;
      if ((due || resync) && busIdle(now)) sendState();
    }

    void onStateChange(uint8_t mode) override {
      if (applyingRx || mode == CALL_MODE_INIT || mode == CALL_MODE_WS_SEND) return;
      pending = true;                                    // UDP-sync changes (CALL_MODE_NOTIFICATION) are bridged too
    }

    void addToJsonInfo(JsonObject &root) override {
      JsonObject user = root["u"];
      if (user.isNull()) user = root.createNestedObject("u");
      JsonArray line = user.createNestedArray(F("RS-485 sync"));
      if (!enabled || !portOpen) { line.add(F("off")); return; }
      String mode = roleName();
      mode += sending() ? F(" - sending") : (receiving() ? F(" - receiving") : F(" - idle"));
      line.add(mode);
      JsonArray frames = user.createNestedArray(F("RS-485 frames"));
      frames.add(String(txFrames) + F(" tx / ") + rxApplied + F(" applied / ") + crcErrors + F(" CRC err"));

      JsonObject rs = root.createNestedObject(F("rs485"));   // machine-readable copy for test scripts
      rs[F("role")] = roleName();
      rs[F("sending")] = sending();
      rs[F("receiving")] = receiving();
      rs[F("baud")] = baud;
      rs[F("tx")] = txFrames;
      rs[F("rx")] = rxFrames;
      rs[F("applied")] = rxApplied;
      rs[F("crc")] = crcErrors;
      rs[F("json")] = jsonErrors;
      rs[F("ovf")] = overflows;
      rs[F("lastApplied")] = lastApplied ? (int32_t)(millis() - lastApplied) : -1;
    }

    void addToConfig(JsonObject &root) override {
      JsonObject top = root.createNestedObject(FPSTR(_name));
      top[FPSTR(_enabled)] = enabled;
      top[FPSTR(_role)]    = role;
      top[FPSTR(_baud)]    = baud;
      top[FPSTR(_rxPin)]   = rxPin;
      top[FPSTR(_txPin)]   = txPin;
      top[FPSTR(_dePin)]   = dePin;
      top[FPSTR(_resync)]  = resyncMs;
    }

    bool readFromConfig(JsonObject &root) override {
      JsonObject top = root[FPSTR(_name)];
      if (top.isNull()) return false;                    // first boot: write defaults
      bool    oldEnabled = enabled;
      uint32_t oldBaud = baud;
      int8_t  oldRx = rxPin, oldTx = txPin, oldDe = dePin;
      getJsonValue(top[FPSTR(_enabled)], enabled);
      getJsonValue(top[FPSTR(_role)], role);
      getJsonValue(top[FPSTR(_baud)], baud);
      getJsonValue(top[FPSTR(_rxPin)], rxPin);
      getJsonValue(top[FPSTR(_txPin)], txPin);
      getJsonValue(top[FPSTR(_dePin)], dePin);
      getJsonValue(top[FPSTR(_resync)], resyncMs);
      if (role > ROLE_BOTH) role = ROLE_AUTO;
      if (baud < 9600 || baud > 2000000) baud = 460800;
      if (portOpen && (enabled != oldEnabled || baud != oldBaud || rxPin != oldRx || txPin != oldTx || dePin != oldDe)) {
        // close with the old pins, reopen with the new ones from loop()
        int8_t nRx = rxPin, nTx = txPin, nDe = dePin;
        rxPin = oldRx; txPin = oldTx; dePin = oldDe;
        closePort();
        rxPin = nRx; txPin = nTx; dePin = nDe;
        needReopen = true;
      }
      return true;
    }

    void appendConfigData(Print &settingsScript) override {
      settingsScript.print(F("dd=addDropdown('RS485Sync','role');"));
      settingsScript.print(F("addOption(dd,'Auto: online sends, offline receives',0);"));
      settingsScript.print(F("addOption(dd,'Send only',1);"));
      settingsScript.print(F("addOption(dd,'Receive only',2);"));
      settingsScript.print(F("addOption(dd,'Send and receive',3);"));
      settingsScript.print(F("addInfo('RS485Sync:baud',1,'all boards on the bus must match');"));
      settingsScript.print(F("addInfo('RS485Sync:resyncMs',1,'ms, full-state repeat (0 = off)');"));
    }
};

const char RS485Sync::_name[]    PROGMEM = "RS485Sync";
const char RS485Sync::_enabled[] PROGMEM = "enabled";
const char RS485Sync::_role[]    PROGMEM = "role";
const char RS485Sync::_baud[]    PROGMEM = "baud";
const char RS485Sync::_rxPin[]   PROGMEM = "rxPin";
const char RS485Sync::_txPin[]   PROGMEM = "txPin";
const char RS485Sync::_dePin[]   PROGMEM = "dePin";
const char RS485Sync::_resync[]  PROGMEM = "resyncMs";

static RS485Sync rs485Sync;
REGISTER_USERMOD(rs485Sync);
