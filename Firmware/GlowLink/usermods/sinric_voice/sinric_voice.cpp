/*
 * sinric_voice.cpp
 * Google Home and Alexa voice control through Sinric Pro (WLED usermod)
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
 * Voice control through Sinric Pro (Google Home and Amazon Alexa) for GlowLink (Universal LED Controller).
 * WLED v16.0.1 usermod, EUPL-1.2.
 *
 * Independent implementation of the Sinric Pro device protocol (payloadVersion 2, signatureVersion 1) as used
 * by the official SDK, https://github.com/sinricpro/esp8266-esp32-sdk (SinricPro.h, SinricProSignature.cpp,
 * SinricProWebsocket.h, Capabilities/). The SDK itself is not linked: it needs ArduinoJson 7 (WLED bundles 6)
 * and is CC-BY-SA. This file uses WLED's ArduinoJson, AsyncTCP and mbedTLS crypto instead.
 *
 * - The board is a "Smart Light Bulb" device (power, brightness, colour, colour temperature) plus an optional
 *   second "effects" device made from a Sinric Pro device template with Power and Mode. The free plan allows
 *   only 3 capabilities per template, so the bulb and the effects device are separate. setMode (with a mode
 *   such as "Pattern") picks a WLED effect or saved preset by name ("Rainbow", "Fire 2012", ...). Both device
 *   IDs drive the same lights; either can send any supported action.
 * - Only a board on Wi-Fi talks to the cloud. Commands become normal WLED state changes
 *   (CALL_MODE_DIRECT_CHANGE), so the rs485_sync usermod relays them to offline boards.
 * - Transport: a small RFC 6455 WebSocket client over AsyncTCP to ws://ws.sinric.pro:80, the SDK's documented
 *   SINRICPRO_NOSSL mode. WLED 16's ESP32-S3 framework (Tasmota Arduino 2.0.18) is built with
 *   CONFIG_MBEDTLS_TLS_DISABLED, so TLS (wss://) is not available on this base. Every message is still signed,
 *   base64(HMAC-SHA256(payload JSON text, app secret)): commands cannot be forged and the secret never leaves
 *   the board, but the app key and commands are not encrypted. Use wss:// on a TLS-enabled base (e.g. IDF 5).
 * - App key and app secret are stored in NVS, never in cfg.json (WLED serves cfg.json and other files on the
 *   LAN). The device ID is not secret and lives in cfg.json.
 */
#include "wled.h"
#include <Preferences.h>
#include <AsyncTCP.h>
#include <freertos/stream_buffer.h>
#include <mbedtls/md.h>
#include <mbedtls/sha1.h>
#include <mbedtls/base64.h>
#include <algorithm>
#include <string>
#include <vector>

#define SINRIC_HOST          "ws.sinric.pro"
#define SINRIC_PORT          80
#define SINRIC_PROTOCOL_SDK  "5.1.1"   // protocol level implemented here (header field "SDKVersion")
#define SINRIC_MAX_MSG       4096

class SinricVoice : public Usermod {
  private:
    static const char _name[], _enabled[], _deviceId[], _fxDeviceId[], _appKey[], _appSecret[], _credentials[];

    // settings
    bool   enabled = false;
    String deviceId;                       // 24 hex characters, from the Sinric Pro portal (Smart Light Bulb)
    String fxDeviceId;                     // optional effects device (template with Power + Mode), or empty
    String appKey, appSecret;              // NVS only
    bool   nvsLoaded = false;
    bool   restart = false;                // credentials or device changed: reconnect

    // WebSocket over AsyncTCP. TCP callbacks run in the async_tcp task and only set flags / push bytes.
    enum WsState : uint8_t { WS_IDLE, WS_CONNECTING, WS_HANDSHAKE, WS_OPEN };
    WsState  wsState = WS_IDLE;
    AsyncClient *tcp = nullptr;
    StreamBufferHandle_t rx = nullptr;
    volatile bool tcpConnected = false, tcpClosed = false, rxOverflow = false;
    String   wsKey;
    std::vector<uint8_t> inBuf;            // unparsed bytes (loop task)
    std::string msgBuf;                    // text message being assembled from fragments
    uint32_t lastRx = 0, lastPing = 0, nextConnect = 0, backoff = 2000;
    bool     wasUp = false;

    // time: Sinric sends {"timestamp":epoch} after connecting; createdAt must carry it
    uint32_t tsBase = 0, tsAt = 0;

    // state reporting back to Google Home / Alexa
    bool     applying = false;             // true while we apply a cloud command (no echo event)
    bool     dirty = false;
    bool     repValid = false, repOn = false;      // what Sinric Pro last heard for the bulb device
    bool     repValid2 = false, repOn2 = false;    // ... and for the effects device
    bool     cmdFx = false;                        // the command being applied came from the effects device
    uint8_t  repPct = 0;
    uint32_t lastEvent = 0;
    uint16_t kelvin = 4000;

    // statistics
    uint32_t requests = 0, badSignatures = 0, rxMessages = 0;
    String   lastError;
    String   failMsg;                      // reason sent back when an action cannot be done
    static constexpr uint8_t LOG_LEN = 6;
    String   cmdLog[LOG_LEN];              // recent commands, newest first (shown in /json/info and the dashboard)

    void logCmd(const String &line) {
      for (int i = LOG_LEN - 1; i > 0; i--) cmdLog[i] = cmdLog[i - 1];
      cmdLog[0] = line;
    }

    // Effect data is "Name@sliders;colours;palette;flags;defaults" (WLED fxdata). Section k of it, or "" if absent.
    static String fxSection(const char *d, int k) {
      const char *p = d ? strchr(d, '@') : nullptr;
      if (!p) return String();
      p++;
      for (int n = 0; n < k && p; n++) { p = strchr(p, ';'); if (p) p++; }
      if (!p) return String();
      const char *e = strchr(p, ';');
      String s(p);
      return e ? s.substring(0, e - p) : s;
    }
    // flags: 0 = works on a single light (PWM/analog), 1 = 1D strip, 2 = 2D, v/f = sound. Empty means 1D only.
    static String fxFlags(uint8_t fx, const char *d) {
      if (fx == 0) return F("01");                                          // Solid works everywhere
      String f = fxSection(d, 3);
      return f.length() ? f : String('1');
    }
    static bool isAudioFx(const char *d) { String f = fxSection(d, 3); return f.indexOf('v') >= 0 || f.indexOf('f') >= 0; }
    static bool usesColours(const char *d) { return fxSection(d, 1).length() > 0; }
    static bool hasDefaultPalette(const char *d) { String s = String(',') + fxSection(d, 4); return s.indexOf(F(",pal=")) >= 0; }
    // Can effect fx run on segment seg? A one-light segment (the analog RGBW output) needs a 0D effect.
    static bool fxFits(uint8_t fx, const char *d, const Segment &seg) {
      String f = fxFlags(fx, d);
      return f.indexOf(seg.length() <= 1 ? '0' : seg.is2D() ? '2' : '1') >= 0;
    }
    String okNote;                                 // extra text for the command log on success

    static String norm(const String &in) {            // "Fire 2012" -> "fire2012"
      String o;
      for (char c : in) if (isalnum((unsigned char)c)) o += (char)tolower((unsigned char)c);
      return o;
    }

    bool configured() const { return deviceId.length() == 24 && appKey.length() == 36 && appSecret.length() == 73; }
    bool fxValid() const { return fxDeviceId.length() == 24; }
    bool online() const { return wsState == WS_OPEN; }
    uint32_t timestamp() const { return tsBase ? tsBase + (millis() - tsAt) / 1000 : 0; }
    void setTimestamp(uint32_t t) { if (t > 1600000000UL) { tsBase = t; tsAt = millis(); } }
    static uint8_t toPct(uint8_t b) { return (uint8_t)((b * 100 + 127) / 255); }

    /* ---------------- storage and crypto ---------------- */

    void loadNvs() {
      if (nvsLoaded) return;
      Preferences p;
      if (p.begin("urgbsinric", true)) { appKey = p.getString("key", ""); appSecret = p.getString("secret", ""); p.end(); }
      nvsLoaded = true;
    }
    void saveNvs() {
      Preferences p;
      if (p.begin("urgbsinric", false)) { p.putString("key", appKey); p.putString("secret", appSecret); p.end(); }
    }

    static String base64(const uint8_t *data, size_t len) {
      unsigned char out[64];
      size_t olen = 0;
      if (mbedtls_base64_encode(out, sizeof(out), &olen, data, len) != 0) return String();
      return String((const char *)out).substring(0, olen);
    }

    String hmacBase64(const String &message) const {
      uint8_t mac[32];
      mbedtls_md_context_t ctx;
      mbedtls_md_init(&ctx);
      mbedtls_md_setup(&ctx, mbedtls_md_info_from_type(MBEDTLS_MD_SHA256), 1);
      mbedtls_md_hmac_starts(&ctx, (const unsigned char *)appSecret.c_str(), appSecret.length());
      mbedtls_md_hmac_update(&ctx, (const unsigned char *)message.c_str(), message.length());
      mbedtls_md_hmac_finish(&ctx, mac);
      mbedtls_md_free(&ctx);
      return base64(mac, sizeof(mac));
    }

    // the signed text is exactly the bytes between "payload": and ,"signature" (as the SDK and server do)
    static String extractPayload(const char *raw) {
      const char *b = strstr(raw, "\"payload\":");
      if (!b) return String();
      const char *e = strstr(b, ",\"signature\"");
      if (!e) return String();
      b += 10;
      return String(b).substring(0, e - b);
    }

    static String newToken() {   // random UUID v4, used as replyToken for events
      uint8_t r[16];
      for (int i = 0; i < 16; i += 4) { uint32_t v = esp_random(); memcpy(r + i, &v, 4); }
      r[6] = (r[6] & 0x0F) | 0x40;
      r[8] = (r[8] & 0x3F) | 0x80;
      char s[37];
      snprintf(s, sizeof(s), "%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x",
               r[0], r[1], r[2], r[3], r[4], r[5], r[6], r[7], r[8], r[9], r[10], r[11], r[12], r[13], r[14], r[15]);
      return String(s);
    }

    /* ---------------- WebSocket client (RFC 6455, client side) ---------------- */

    void wsConnect() {
      tcpConnected = tcpClosed = rxOverflow = false;
      xStreamBufferReset(rx);
      inBuf.clear();
      msgBuf.clear();
      tcp = new AsyncClient();
      tcp->onConnect([](void *a, AsyncClient *) { ((SinricVoice *)a)->tcpConnected = true; }, this);
      tcp->onDisconnect([](void *a, AsyncClient *) { ((SinricVoice *)a)->tcpClosed = true; }, this);
      tcp->onError([](void *a, AsyncClient *, int8_t) { ((SinricVoice *)a)->tcpClosed = true; }, this);
      tcp->onTimeout([](void *a, AsyncClient *c, uint32_t) { c->close(); }, this);
      tcp->onData([](void *a, AsyncClient *, void *d, size_t n) {
        SinricVoice *s = (SinricVoice *)a;
        if (xStreamBufferSend(s->rx, d, n, 0) != n) s->rxOverflow = true;
      }, this);
      wsState = WS_CONNECTING;
      lastRx = millis();
      if (!tcp->connect(SINRIC_HOST, SINRIC_PORT)) tcpClosed = true;
    }

    void wsDrop(const __FlashStringHelper *why) {
      if (tcp) {
        tcp->onConnect(nullptr); tcp->onDisconnect(nullptr); tcp->onError(nullptr);
        tcp->onTimeout(nullptr); tcp->onData(nullptr);
        tcp->close(true);
        delete tcp;
        tcp = nullptr;
      }
      if (why && wsState != WS_IDLE) lastError = why;
      wsState = WS_IDLE;
      wasUp = false;
      nextConnect = millis() + backoff;
      backoff = std::min<uint32_t>(backoff * 2, 60000);
    }

    void sendHandshake() {
      uint8_t k[16];
      for (int i = 0; i < 16; i += 4) { uint32_t v = esp_random(); memcpy(k + i, &v, 4); }
      wsKey = base64(k, sizeof(k));
      String req = String(F("GET / HTTP/1.1\r\nHost: " SINRIC_HOST "\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Key: ")) +
                   wsKey + F("\r\nSec-WebSocket-Version: 13\r\n") +
                   F("appkey:") + appKey + F("\r\ndeviceids:") + deviceId + (fxValid() ? String(';') + fxDeviceId : String()) +   // ';'-separated, as the SDK
                   F("\r\nrestoredevicestates:false\r\nip:") + Network.localIP().toString() +
                   F("\r\nmac:") + WiFi.macAddress() +
                   F("\r\nplatform:ESP32\r\nSDKVersion:" SINRIC_PROTOCOL_SDK "\r\nrssi:") + String(WiFi.RSSI()) +
                   F("\r\nfirmwareVersion:") + String(versionString) + F("\r\n\r\n");
      tcp->write(req.c_str(), req.length());
      wsState = WS_HANDSHAKE;
      lastRx = millis();
    }

    bool checkHandshake() {          // returns true once the 101 response has been consumed
      static const uint8_t end[] = {'\r', '\n', '\r', '\n'};
      auto it = std::search(inBuf.begin(), inBuf.end(), end, end + 4);
      if (it == inBuf.end()) return false;
      std::string head(inBuf.begin(), it);
      inBuf.erase(inBuf.begin(), it + 4);
      if (head.compare(0, 12, "HTTP/1.1 101") != 0) {
        lastError = String(head.substr(0, head.find('\r')).c_str());   // e.g. "HTTP/1.1 401 Unauthorized"
        wsDrop(nullptr);
        return false;
      }
      // Sec-WebSocket-Accept must be base64(SHA-1(key + RFC 6455 GUID))
      String src = wsKey + F("258EAFA5-E914-47DA-95CA-C5AB0DC85B11");
      uint8_t sha[20];
      mbedtls_sha1_ret((const unsigned char *)src.c_str(), src.length(), sha);
      String expect = base64(sha, sizeof(sha));
      std::string lower = head;
      for (auto &c : lower) c = tolower(c);
      size_t p = lower.find("sec-websocket-accept:");
      bool ok = false;
      if (p != std::string::npos) {
        p += 21;
        while (p < head.size() && head[p] == ' ') p++;
        ok = head.compare(p, expect.length(), expect.c_str()) == 0;
      }
      if (!ok) { lastError = F("bad WebSocket handshake"); wsDrop(nullptr); return false; }
      wsState = WS_OPEN;
      backoff = 2000;
      lastPing = millis();
      return true;
    }

    bool sendFrame(uint8_t opcode, const uint8_t *data, size_t len) {
      if (!tcp || wsState != WS_OPEN || len > 65535) return false;
      std::string f;
      f.reserve(len + 8);
      f.push_back((char)(0x80 | opcode));                          // FIN + opcode
      if (len < 126) f.push_back((char)(0x80 | len));               // client frames are always masked
      else { f.push_back((char)(0x80 | 126)); f.push_back((char)(len >> 8)); f.push_back((char)(len & 0xFF)); }
      uint32_t m = esp_random();
      uint8_t mask[4];
      memcpy(mask, &m, 4);
      f.append((const char *)mask, 4);
      for (size_t i = 0; i < len; i++) f.push_back((char)(data[i] ^ mask[i & 3]));
      if (tcp->space() < f.size()) { lastError = F("send buffer full"); return false; }
      return tcp->write(f.data(), f.size()) == f.size();
    }

    void parseFrames() {
      while (inBuf.size() >= 2 && wsState == WS_OPEN) {
        bool fin = inBuf[0] & 0x80;
        uint8_t op = inBuf[0] & 0x0F;
        bool masked = inBuf[1] & 0x80;
        uint64_t len = inBuf[1] & 0x7F;
        size_t pos = 2;
        if (len == 126) { if (inBuf.size() < 4) return; len = (inBuf[2] << 8) | inBuf[3]; pos = 4; }
        else if (len == 127) { if (inBuf.size() < 10) return; len = 0; for (int i = 2; i < 10; i++) len = (len << 8) | inBuf[i]; pos = 10; }
        if (len > SINRIC_MAX_MSG) { wsDrop(F("message too large")); return; }
        uint8_t mask[4] = {0, 0, 0, 0};
        if (masked) { if (inBuf.size() < pos + 4) return; memcpy(mask, &inBuf[pos], 4); pos += 4; }
        if (inBuf.size() < pos + len) return;                       // wait for the rest
        uint8_t *p = &inBuf[pos];
        if (masked) for (size_t i = 0; i < len; i++) p[i] ^= mask[i & 3];
        switch (op) {
          case 0x1: msgBuf.assign((const char *)p, len); break;      // text
          case 0x0: msgBuf.append((const char *)p, len); break;      // continuation
          case 0x8: wsDrop(F("closed by server")); return;
          case 0x9: sendFrame(0xA, p, len); break;                   // ping -> pong
          default:  break;                                           // pong, binary: ignore
        }
        bool complete = fin && (op == 0x1 || op == 0x0);
        inBuf.erase(inBuf.begin(), inBuf.begin() + pos + len);
        if (complete) { std::string m; m.swap(msgBuf); handleMessage(m.c_str()); }
      }
    }

    void wsLoop() {
      if (wsState == WS_IDLE) { if ((int32_t)(millis() - nextConnect) >= 0) wsConnect(); return; }
      if (rxOverflow) { wsDrop(F("receive buffer overflow")); return; }
      uint8_t tmp[512];
      size_t n;
      while ((n = xStreamBufferReceive(rx, tmp, sizeof(tmp), 0)) > 0) { inBuf.insert(inBuf.end(), tmp, tmp + n); lastRx = millis(); }
      if (wsState == WS_CONNECTING) {
        if (tcpConnected) sendHandshake();
        else if (tcpClosed) wsDrop(F("cannot reach ws.sinric.pro"));
        else if (millis() - lastRx > 15000) wsDrop(F("connect timeout"));
        return;
      }
      if (wsState == WS_HANDSHAKE && !checkHandshake()) {
        if (wsState == WS_HANDSHAKE && (tcpClosed || millis() - lastRx > 15000)) wsDrop(F("no handshake reply"));
        return;
      }
      parseFrames();
      if (wsState != WS_OPEN) return;
      if (tcpClosed) { wsDrop(F("connection closed")); return; }
      if (millis() - lastPing > 60000) { lastPing = millis(); sendFrame(0x9, nullptr, 0); }   // keep NAT alive, detect dead links
      if (millis() - lastRx > 150000) wsDrop(F("server stopped answering"));
    }

    /* ---------------- Sinric Pro messages ---------------- */

    void sendSigned(JsonObject payload) {
      String p;
      serializeJson(payload, p);
      String msg = String(F("{\"header\":{\"payloadVersion\":2,\"signatureVersion\":1},\"payload\":")) + p +
                   F(",\"signature\":{\"HMAC\":\"") + hmacBase64(p) + F("\"}}");
      sendFrame(0x1, (const uint8_t *)msg.c_str(), msg.length());
    }

    void sendResponse(JsonObject req, bool ok, const char *message, JsonObject value) {
      DynamicJsonDocument d(1024);
      JsonObject p = d.to<JsonObject>();               // same key order as the SDK's prepareResponse()
      p[F("action")]     = req[F("action")];
      p[F("clientId")]   = req[F("clientId")];
      p[F("scope")]      = req[F("scope")];
      p[F("createdAt")]  = timestamp();
      p[F("deviceId")]   = req[F("deviceId")];
      if (req[F("instanceId")].is<const char *>()) p[F("instanceId")] = req[F("instanceId")];
      p[F("message")]    = message;
      p[F("replyToken")] = req[F("replyToken")];
      p[F("success")]    = ok;
      p[F("type")]       = F("response");
      JsonObject v = p.createNestedObject(F("value"));
      if (!value.isNull()) for (JsonPair kv : value) v[kv.key()] = kv.value();
      sendSigned(p);
    }

    bool sendEvent(const char *action, JsonObject value, const String &dev) {
      if (!online() || !timestamp()) return false;
      DynamicJsonDocument d(768);
      JsonObject p = d.to<JsonObject>();               // same key order as the SDK's prepareEvent()
      p[F("action")] = action;
      p[F("cause")][F("type")] = F("PHYSICAL_INTERACTION");
      p[F("createdAt")] = timestamp();
      p[F("deviceId")] = dev;
      p[F("replyToken")] = newToken();
      p[F("type")] = F("event");
      JsonObject v = p.createNestedObject(F("value"));
      for (JsonPair kv : value) v[kv.key()] = kv.value();
      sendSigned(p);
      lastEvent = millis();
      return true;
    }

    /* ---------------- applying commands to WLED ---------------- */

    void applyState(JsonObject s) {
      applying = true;
      deserializeState(s, CALL_MODE_DIRECT_CHANGE);      // a normal state change: RS-485 sync relays it
      applying = false;
      bool on = bri > 0;                                 // the sending device learns the result from our response;
      if (cmdFx) { repOn2 = on; repValid2 = true; }      // the other one is told by reportState()
      else { repOn = on; if (on) repPct = toPct(bri); repValid = true; }
      dirty = true;
    }

    void applyBrightnessPct(int pct) {
      DynamicJsonDocument d(128);
      JsonObject s = d.to<JsonObject>();
      if (pct <= 0) s["on"] = false;
      else { s["on"] = true; s["bri"] = std::max(1, (pct * 255 + 50) / 100); }
      applyState(s);
      if (pct > 0) repPct = pct;
    }

    void applyColor(uint8_t r, uint8_t g, uint8_t b) {
      DynamicJsonDocument d(1536);
      JsonObject s = d.to<JsonObject>();
      s["on"] = true;
      JsonArray segs = s.createNestedArray("seg");
      for (size_t i = 0; i < strip.getSegmentsNum(); i++) {
        const Segment &seg = strip.getSegment(i);
        if (!seg.isActive()) continue;
        JsonObject sg = segs.createNestedObject();
        sg["id"] = i;
        // "make it blue": an effect that uses colours (Breathe, Chase, ...) keeps running in blue, with the palette
        // set to Default so the colour shows; anything else (Rainbow, Fire 2012, ...) becomes solid blue
        if (seg.mode != 0 && usesColours(strip.getModeData(seg.mode))) { if (seg.palette) sg["pal"] = 0; }
        else sg["fx"] = 0;
        JsonArray c = sg.createNestedArray("col").createNestedArray();
        c.add(r); c.add(g); c.add(b); c.add(0);
      }
      applyState(s);
    }

    void applyKelvin(int k) {
      kelvin = constrain(k, 1900, 10091);
      byte rgb[3];
      colorKtoRGB(kelvin, rgb);
      applyColor(rgb[0], rgb[1], rgb[2]);
    }

    bool handleAction(const char *action, JsonObject value, JsonObject out) {
      static const uint16_t steps[] = {2200, 2700, 4000, 5500, 7000};
      if (!strcmp(action, "setPowerState")) {
        bool on = !strcmp(value["state"] | "", "On");
        DynamicJsonDocument d(64); JsonObject s = d.to<JsonObject>(); s["on"] = on;
        applyState(s);
        out["state"] = on ? "On" : "Off";
      } else if (!strcmp(action, "setBrightness")) {
        int p = constrain((int)(value["brightness"] | 0), 0, 100);
        applyBrightnessPct(p);
        out["brightness"] = p;
      } else if (!strcmp(action, "adjustBrightness")) {
        int p = constrain((bri ? toPct(bri) : 0) + (int)(value["brightnessDelta"] | 0), 0, 100);
        applyBrightnessPct(p);
        out["brightness"] = p;
      } else if (!strcmp(action, "setColor")) {
        JsonObject c = value["color"];
        uint8_t r = c["r"] | 0, g = c["g"] | 0, b = c["b"] | 0;
        applyColor(r, g, b);
        JsonObject oc = out.createNestedObject("color");
        oc["r"] = r; oc["g"] = g; oc["b"] = b;
      } else if (!strcmp(action, "setColorTemperature")) {
        applyKelvin(value["colorTemperature"] | 4000);
        out["colorTemperature"] = kelvin;
      } else if (!strcmp(action, "increaseColorTemperature") || !strcmp(action, "decreaseColorTemperature")) {
        bool up = action[0] == 'i';
        int idx = 0;
        while (idx < 4 && steps[idx] < kelvin) idx++;
        idx = constrain(idx + (up ? 1 : -1), 0, 4);
        applyKelvin(steps[idx]);
        out["colorTemperature"] = kelvin;
      } else if (!strcmp(action, "setMode")) {
        String want = value["mode"] | "";
        out["mode"] = want;
        return applyModeByName(want);
      } else {
        failMsg = String(F("Action not supported: ")) + action;
        return false;
      }
      return true;
    }

    // A mode value names a WLED effect ("Rainbow", "Fire 2012", "Gravimeter") or a saved preset.
    // An effect goes only to the outputs that can show it: a strip effect such as Chase skips the analog output.
    bool applyModeByName(const String &want) {
      String key = norm(want);
      if (!key.length()) { failMsg = F("Empty mode"); return false; }
      char name[48];
      for (uint8_t i = 0; i < strip.getModeCount(); i++) {               // effects: in memory, fast
        const char *d = strip.getModeData(i);
        if (!d) continue;
        strncpy_P(name, d, sizeof(name) - 1);
        name[sizeof(name) - 1] = 0;
        char *at = strchr(name, '@');
        if (at) *at = 0;
        if (norm(String(name)) != key) continue;
        DynamicJsonDocument doc(1536);
        JsonObject s = doc.to<JsonObject>();
        s["on"] = true;
        JsonArray segs = s.createNestedArray("seg");
        uint8_t used = 0, skipped = 0;
        for (size_t j = 0; j < strip.getSegmentsNum(); j++) {
          const Segment &seg = strip.getSegment(j);
          if (!seg.isActive()) continue;
          if (!fxFits(i, d, seg)) { skipped++; continue; }              // e.g. Chase on the one-light analog output
          JsonObject sg = segs.createNestedObject();
          sg["id"] = j;
          sg["fx"] = i;
          sg["fxdef"] = true;                                            // the effect's own speed/intensity/palette
          if (!hasDefaultPalette(d)) sg["pal"] = 0;                      // Default palette: the effect uses your colours
          used++;
        }
        if (!used) { failMsg = String(name) + F(" needs a pixel strip"); return false; }
        if (isAudioFx(d)) s["AudioReactive"]["enabled"] = true;          // sound effects need the microphone on
        if (skipped) okNote = F(" (pixel strip only)");
        applyState(s);
        return true;
      }
      for (uint8_t id = 1; id <= 100; id++) {                             // then saved presets by name
        String pn;
        if (getPresetName(id, pn) && norm(pn) == key) { applyPreset(id, CALL_MODE_DIRECT_CHANGE); return true; }
      }
      failMsg = String(F("No effect or preset called ")) + want;
      return false;
    }

    void handleMessage(const char *raw) {
      rxMessages++;
      if (!strncmp(raw, "{\"timestamp\":", 13)) {        // sent unsigned right after connecting
        StaticJsonDocument<64> t;
        if (!deserializeJson(t, raw)) setTimestamp(t["timestamp"] | 0UL);
        return;
      }
      DynamicJsonDocument doc(3072);
      if (deserializeJson(doc, raw)) { lastError = F("unreadable message"); return; }
      JsonObject p = doc["payload"];
      if (p.isNull()) return;
      setTimestamp(p["createdAt"] | 0UL);
      if (strcmp(p["type"] | "", "request") != 0) return;           // responses to our events: nothing to do
      String sig = doc["signature"]["HMAC"] | "";
      String body = extractPayload(raw);
      DynamicJsonDocument vdoc(256);
      JsonObject out = vdoc.to<JsonObject>();
      if (!body.length() || hmacBase64(body) != sig) {
        badSignatures++;
        lastError = F("request with invalid signature (check the app secret)");
        sendResponse(p, false, "Signature is invalid", out);
        return;
      }
      String dev = p["deviceId"] | "";
      cmdFx = fxValid() && dev == fxDeviceId;
      if (dev != deviceId && !cmdFx) return;
      requests++;
      failMsg = "";
      okNote = "";
      const char *action = p["action"] | "";
      bool ok = handleAction(action, p["value"], out);
      String detail;
      serializeJson(p["value"], detail);
      logCmd((cmdFx ? String(F("effects: ")) : String()) + action + " " + detail + (ok ? String(F(" ok")) + okNote : String(F(" failed: ")) + failMsg));
      cmdFx = false;
      sendResponse(p, ok, ok ? "OK" : failMsg.c_str(), out);
    }

    void reportState() {                               // keep the Google Home / Alexa apps in sync
      bool on = bri > 0;
      uint8_t pct = on ? toPct(bri) : repPct;
      StaticJsonDocument<96> d;
      JsonObject v = d.to<JsonObject>();
      if (!repValid || on != repOn) {
        v["state"] = on ? "On" : "Off";
        if (sendEvent("setPowerState", v, deviceId)) { repOn = on; repValid = true; }
        return;                                        // at most one event per second; the rest next time
      }
      if (fxValid() && (!repValid2 || on != repOn2)) {
        v["state"] = on ? "On" : "Off";
        if (sendEvent("setPowerState", v, fxDeviceId)) { repOn2 = on; repValid2 = true; }
        return;
      }
      if (on && pct != repPct) {
        v["brightness"] = pct;
        if (sendEvent("setBrightness", v, deviceId)) repPct = pct;
        return;
      }
      dirty = false;
    }

  public:
    void setup() override {
      loadNvs();
      rx = xStreamBufferCreate(8192, 1);
    }

    void loop() override {
      if (restart) { restart = false; wsDrop(nullptr); backoff = 2000; nextConnect = millis(); }
      if (!rx || !enabled || !configured() || !WLED_CONNECTED) {   // only the board on Wi-Fi talks to the cloud
        if (wsState != WS_IDLE) wsDrop(nullptr);
        return;
      }
      wsLoop();
      if (online() && !wasUp) { wasUp = true; lastError = ""; repValid = repValid2 = false; dirty = true; }
      if (dirty && online() && millis() - lastEvent > 1000) reportState();
    }

    void onStateChange(uint8_t mode) override {
      if (!applying && mode != CALL_MODE_INIT) dirty = true;
    }

    void addToJsonInfo(JsonObject &root) override {
      JsonObject user = root["u"];
      if (user.isNull()) user = root.createNestedObject("u");
      JsonArray line = user.createNestedArray(F("Voice (Sinric Pro)"));
      // "connected" only once the server has sent its timestamp, i.e. it accepted our app key
      const char *st = !enabled ? "off" : !configured() ? "not set up" : !WLED_CONNECTED ? "needs Wi-Fi"
                     : !online() ? "connecting" : !tsBase ? "waiting for server (check the app key)" : "connected";
      line.add(st);
      JsonObject s = root.createNestedObject(F("sinric"));
      s[F("enabled")] = enabled;
      s[F("configured")] = configured();
      s[F("deviceId")] = deviceId.length() == 24;
      s[F("fxDevice")] = fxValid();
      s[F("keys")] = appKey.length() == 36 && appSecret.length() == 73;
      s[F("connected")] = online() && tsBase;
      s[F("socket")] = online();
      s[F("rx")] = rxMessages;
      s[F("state")] = st;
      s[F("requests")] = requests;
      s[F("badSig")] = badSignatures;
      s[F("error")] = lastError;
      JsonArray lg = s.createNestedArray(F("log"));
      for (const String &l : cmdLog) if (l.length()) lg.add(l);
    }

    void addToConfig(JsonObject &root) override {
      JsonObject top = root.createNestedObject(FPSTR(_name));
      top[FPSTR(_enabled)] = enabled;
      top[FPSTR(_deviceId)] = deviceId;
      top[FPSTR(_fxDeviceId)] = fxDeviceId;
      top[FPSTR(_appKey)] = "";                          // secrets are never written to cfg.json
      top[FPSTR(_appSecret)] = "";
      top[FPSTR(_credentials)] = (appKey.length() == 36 && appSecret.length() == 73) ? "stored on the board" : "missing";
    }

    bool readFromConfig(JsonObject &root) override {
      loadNvs();
      JsonObject top = root[FPSTR(_name)];
      if (top.isNull()) return false;
      bool oldEnabled = enabled;
      String oldDevice = deviceId, oldFx = fxDeviceId;
      getJsonValue(top[FPSTR(_enabled)], enabled);
      String dev = top[FPSTR(_deviceId)] | deviceId.c_str();
      dev.trim();
      deviceId = dev;
      String fx = top[FPSTR(_fxDeviceId)] | fxDeviceId.c_str();
      fx.trim();
      if (fx.length() && fx.length() != 24) lastError = F("effects device ID must be 24 characters");
      fxDeviceId = fx;
      String k = top[FPSTR(_appKey)] | "", s = top[FPSTR(_appSecret)] | "";   // empty = keep the stored value
      k.trim(); s.trim();
      bool keysChanged = false;
      if (k.length()) { if (k.length() == 36) { appKey = k; keysChanged = true; } else lastError = F("app key must be 36 characters"); }
      if (s.length()) { if (s.length() == 73) { appSecret = s; keysChanged = true; } else lastError = F("app secret must be 73 characters"); }
      if (top[F("forget")] | false) { appKey = ""; appSecret = ""; keysChanged = true; }   // dashboard "Forget keys"
      if (keysChanged) saveNvs();
      if (keysChanged || deviceId != oldDevice || fxDeviceId != oldFx || enabled != oldEnabled) restart = true;
      return true;
    }

    void appendConfigData(Print &settingsScript) override {
      settingsScript.print(F("addInfo('SinricPro:deviceId',1,'24 characters, from the Sinric Pro portal');"));
      settingsScript.print(F("addInfo('SinricPro:fxDeviceId',1,'optional effects device (template with Power + Mode)');"));
      settingsScript.print(F("addInfo('SinricPro:appKey',1,'leave empty to keep the stored key');"));
      settingsScript.print(F("addInfo('SinricPro:appSecret',1,'leave empty to keep the stored secret');"));
    }
};

const char SinricVoice::_name[]        PROGMEM = "SinricPro";
const char SinricVoice::_enabled[]     PROGMEM = "enabled";
const char SinricVoice::_deviceId[]    PROGMEM = "deviceId";
const char SinricVoice::_fxDeviceId[]  PROGMEM = "fxDeviceId";
const char SinricVoice::_appKey[]      PROGMEM = "appKey";
const char SinricVoice::_appSecret[]   PROGMEM = "appSecret";
const char SinricVoice::_credentials[] PROGMEM = "credentials";

static SinricVoice sinricVoice;
REGISTER_USERMOD(sinricVoice);
