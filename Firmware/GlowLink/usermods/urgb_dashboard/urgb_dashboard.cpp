/*
 * urgb_dashboard.cpp
 * Dashboard server, board identity, output layout and effect guard (WLED usermod)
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
 * GlowLink (Universal LED Controller): dashboard, board identity and effect guard (WLED v16.0.1 usermod,
 * EUPL-1.2).
 *
 * Dashboard: serves the CircuitDigest-branded page as the board's home page, http://<board>/ (also /dashboard),
 * as one gzipped file generated at build time from Firmware/GlowLink/dashboard/ by gen_dashboard.py, plus its
 * logo/fonts under /dashboard/assets/. The page controls boards only through WLED's JSON API, including Wi-Fi,
 * LED-output and firmware-update settings, so users never need WLED's own pages. WLED's UI stays at /?wled.
 *
 * Identity: boards set up earlier still carry WLED's generic names or this project's earlier "Universal RGB"
 * names. Once, after boot, rename them: board name "WLED" / "Universal RGB XXXX" -> "GlowLink XXXX" (last 4 MAC
 * digits), setup hotspot "WLED-AP" / "UniversalRGB-xxxxxx" -> "GlowLink-xxxxxx" (WLED_BRAND + MAC), mDNS
 * "wled-xxxxxx" / "urgb-xxxxxx" -> "glowlink-xxxxxx". Custom names set by the user are kept.
 *
 * Output layout: WLED starts every default output at LED 0 (first boot, factory reset), so the analog output would
 * overlap pixel 0. Once per boot, an overlapping analog output is moved behind the others and the board restarts.
 *
 * Effect guard: every output runs only effects made for its LED type. WLED's effect flags say which fit:
 * 0 = one light (the analog RGBW MOSFET output), 1 = 1D pixel strip (also when the flags are empty), 2 = 2D.
 * WLED itself lets any effect run anywhere (its UI applies an effect to all selected segments), so "Chase" can
 * land on the analog output from the WLED app, a preset or a playlist. The guard switches such a segment to
 * Solid. The dashboard and the voice module only offer fitting effects in the first place.
 *
 * Wi-Fi setup from the access point (see keepAccessPoint(), serviceScan(), serviceJoin()):
 *  - the access point stays up while the board is not on Wi-Fi (WLED takes it down for ~12 s on every retry);
 *  - networks are scanned while no phone is connected and kept, /glowlink/networks serves the list (?scan=1 rescans);
 *  - POST /glowlink/join connects with the saved settings without a restart and keeps the access point open until the
 *    dashboard has shown the new address (POST /glowlink/join?done=1, or 2 minutes). State in /json/info "glowlink".
 */
#include "wled.h"
#include "dashboard_page.h"

#ifndef URGB_NAME
  #define URGB_NAME "GlowLink"           // board names: "GlowLink XXXX"
#endif
#ifndef URGB_MDNS
  #define URGB_MDNS "glowlink"           // network names: glowlink-xxxxxx.local
#endif
#define URGB_OLD_NAME "Universal RGB"    // names given by builds before the GlowLink rename (2026-11-30)

class UrgbDashboard : public Usermod {
  private:
    bool identityDone = false;
    bool layoutChecked = false;
    uint32_t lastFxCheck = 0;

    // Wi-Fi setup state. Web handlers run in the async_tcp task: they only set flags or copy netsJson under netsLock;
    // all Wi-Fi calls happen in loop().
    SemaphoreHandle_t netsLock = nullptr;
    String   netsJson = "[]";                    // last scan result: [{"ssid","rssi","enc"}]
    uint32_t netsAt = 0, lastScanTry = 0;        // millis() of the last finished scan (0 = none) / last start attempt
    bool     scanning = false;
    volatile bool scanRequested = false, joinRequested = false, doneRequested = false;
    enum JoinState : uint8_t { JOIN_IDLE, JOIN_CONNECTING, JOIN_CONNECTED, JOIN_FAILED };
    volatile uint8_t joinState = JOIN_IDLE;
    bool     joinViaAp = false;                  // the join was started from a phone on the access point
    uint32_t joinAt = 0, handoverUntil = 0;

    // While the board is not on Wi-Fi, WLED retries the station connection every 18 s and whenever the last phone
    // leaves the access point. On the ESP32 each retry (initConnection) switches the radio off, which takes the access
    // point down, and WLED reopens it only 12 s later, so during setup the access point comes and goes. Reopen it at
    // once whenever WLED would have it open anyway (same conditions as WLED::handleConnection()).
    void keepAccessPoint() {
      if (apActive || WLED_CONNECTED) return;
      if (apBehavior != AP_BEHAVIOR_BOOT_NO_CONN && apBehavior != AP_BEHAVIOR_NO_CONN) return;  // always/button/temporary: WLED's rules
      if (wasConnected && apBehavior != AP_BEHAVIOR_NO_CONN) return;   // after a lost connection WLED keeps it closed
      if (millis() - lastReconnectAttempt < 300) return;                // let initConnection() settle first
      WLED::instance().initAP();
    }

    // Scan without disturbing a phone on the access point: scan by itself only while no phone is connected, keep the
    // result, and scan again only on request. (Each scan makes the radio hop channels, and WLED's /json/net starts a new
    // scan after every read.)
    void serviceScan() {
      int16_t r = WiFi.scanComplete();
      if (scanning) {
        if (r == WIFI_SCAN_RUNNING) return;
        scanning = false;
        if (r >= 0) {
          DynamicJsonDocument d(4096);
          JsonArray a = d.to<JsonArray>();
          for (int i = 0; i < r && a.size() < 30; i++) {
            String s = WiFi.SSID(i);
            if (!s.length()) continue;
            int rssi = WiFi.RSSI(i);
            bool dup = false;
            for (JsonObject o : a) if (s == (const char *)o["ssid"]) { if (rssi > (int)o["rssi"]) o["rssi"] = rssi; dup = true; break; }
            if (dup) continue;
            JsonObject o = a.createNestedObject();
            o["ssid"] = s;
            o["rssi"] = rssi;
            o["enc"] = WiFi.encryptionType(i) != WIFI_AUTH_OPEN;
          }
          String out;
          serializeJson(d, out);
          xSemaphoreTake(netsLock, portMAX_DELAY);
          netsJson = out;
          netsAt = millis();
          xSemaphoreGive(netsLock);
        }
        WiFi.scanDelete();
        return;
      }
      bool stale = !netsAt || millis() - netsAt > 120000;
      bool idleScan = apActive && !WLED_CONNECTED && stale && WiFi.softAPgetStationNum() == 0;
      if (!scanRequested && !idleScan) return;
      if (r == WIFI_SCAN_RUNNING || millis() - lastScanTry < 5000) return;   // another scan running, or retry later
      lastScanTry = millis();
      scanRequested = false;
      scanning = WiFi.scanNetworks(true) == WIFI_SCAN_RUNNING;               // asynchronous; fails while STA is connecting
    }

    // Join the saved network without a restart (WLED reconnects on forceReconnect). When the join was started from a
    // phone on the access point, keep the access point open after connecting until the dashboard has shown the
    // board's new address (done request) or for 2 minutes; WLED itself closes it the moment the station connects.
    void serviceJoin() {
      if (joinRequested) {
        joinRequested = false;
        joinViaAp = apActive && !WLED_CONNECTED;
        joinState = JOIN_CONNECTING;
        joinAt = millis();
        handoverUntil = 0;
        forceReconnect = true;
        return;
      }
      if (doneRequested) { doneRequested = false; closeHandover(); return; }
      if (joinState == JOIN_CONNECTING && millis() - joinAt > 2000) {      // after WLED has dropped the old link
        if (WLED_CONNECTED) {
          joinState = JOIN_CONNECTED;
          if (joinViaAp) handoverUntil = millis() + 120000;
        } else if (millis() - joinAt > 45000) {
          joinState = JOIN_FAILED;                                         // WLED keeps retrying; the access point stays up
        }
      }
      if (handoverUntil) {
        if ((int32_t)(millis() - handoverUntil) >= 0 || !WLED_CONNECTED) { closeHandover(); return; }
        if (!apActive && apBehavior != AP_BEHAVIOR_BUTTON_ONLY) WLED::instance().initAP();
      }
    }

    void closeHandover() {
      handoverUntil = 0;
      if (apActive && WLED_CONNECTED && apBehavior != AP_BEHAVIOR_ALWAYS) {
        dnsServer.stop();
        WiFi.softAPdisconnect(true);
        apActive = false;
      }
    }

    String networksJson() {                      // called from the web task
      xSemaphoreTake(netsLock, portMAX_DELAY);
      String body = String(F("{\"scanning\":")) + ((scanning || scanRequested) ? F("true") : F("false")) +
                    F(",\"age\":") + (netsAt ? String((millis() - netsAt) / 1000) : String(F("-1"))) +
                    F(",\"networks\":") + netsJson + '}';
      xSemaphoreGive(netsLock);
      return body;
    }

    // Does effect fx fit segment seg? Flags are the 4th ';'-section after '@' in the effect data.
    static bool fxFits(uint8_t fx, const Segment &seg) {
      if (fx == 0) return true;                          // Solid fits everything
      const char *d = strip.getModeData(fx);
      const char *p = d ? strchr(d, '@') : nullptr;
      for (int n = 0; n < 3 && p; n++) p = strchr(p + 1, ';');
      char need = seg.length() <= 1 ? '0' : seg.is2D() ? '2' : '1';
      if (!p || p[1] == ';' || p[1] == '\0') return need == '1';   // no flags: 1D only
      for (p++; *p && *p != ';'; p++) if (*p == need) return true;
      return false;
    }

    // WLED creates every default output at LED 0 (cfg.cpp, first boot or factory reset), so the one-light analog
    // output overlaps pixel 0 and mirrors it. Once per boot, move every analog / on-off output that overlaps another
    // output behind all others. WLED then rebuilds its outputs, saves cfg.json and restarts; with WLED_AUTOSEGMENTS
    // the next boot creates one segment per output. Same config path as the dashboard's LED settings.
    void fixOutputLayout() {
      if (doInitBusses || !requestJSONBufferLock(JSON_LOCK_UNKNOWN)) return;   // busy: try again on the next loop
      layoutChecked = true;
      JsonObject root = pDoc->to<JsonObject>();
      serializeConfig(root);
      JsonArray ins = root["hw"]["led"]["ins"];
      auto isLight = [](JsonObject b) { uint8_t t = (b["type"] | 0) & 0x7F; return Bus::isPWM(t) || Bus::isOnOff(t); };
      unsigned next = 0;                                   // first free LED index behind every output
      for (JsonObject b : ins) next = std::max(next, (unsigned)(b["start"] | 0) + (unsigned)(b["len"] | 1));
      bool changed = false;
      for (size_t i = 0; i < ins.size(); i++) {
        JsonObject a = ins[i];
        if (!isLight(a)) continue;
        unsigned s = a["start"] | 0, l = a["len"] | 1;
        bool overlaps = false;
        for (size_t j = 0; j < ins.size() && !overlaps; j++) {
          if (j == i) continue;
          unsigned bs = ins[j]["start"] | 0, bl = ins[j]["len"] | 1;
          overlaps = s < bs + bl && bs < s + l;
        }
        if (!overlaps) continue;
        a["start"] = next;
        next += l;
        changed = true;
      }
      if (changed) {
        DynamicJsonDocument fix(4096);                     // only the outputs, like a POST of {"hw":{"led":{...}}}
        fix["hw"]["led"]["maxpwr"] = root["hw"]["led"]["maxpwr"];
        fix["hw"]["led"]["ins"].set(ins);
        deserializeConfig(fix.as<JsonObject>());           // sets doInitBusses
        doReboot = true;                                   // the main loop restarts once the outputs are rebuilt and saved
      }
      releaseJSONBufferLock();
    }

    void guardEffects() {
      bool changed = false;
      for (size_t i = 0; i < strip.getSegmentsNum(); i++) {
        Segment &seg = strip.getSegment(i);
        if (!seg.isActive() || fxFits(seg.mode, seg)) continue;
        seg.setMode(FX_MODE_STATIC);
        changed = true;
      }
      if (changed) stateUpdated(CALL_MODE_DIRECT_CHANGE);   // tell the UIs, RS-485 and voice about it
    }

    static bool looksLikeIp(const String &s) {
      if (!s.length()) return false;
      for (char c : s) if (!isdigit((unsigned char)c) && c != '.') return false;
      return true;
    }

    // The dashboard is the board's home page. Leave "/" to WLED for its own UI (/?wled, /?sliders) and, in hotspot
    // mode, for requests addressed to another host name: those are captive-portal probes that WLED redirects to
    // http://4.3.2.1 (same test as WLED's captivePortal()). Runs after the headers are parsed.
    static bool homeIsDashboard(AsyncWebServerRequest *r) {
      if (r->hasArg(F("wled")) || r->hasArg(F("sliders"))) return false;
      if (apActive && r->hasHeader(F("Host"))) {
        String h = r->getHeader(F("Host"))->value();
        if (!looksLikeIp(h) && h.indexOf(F("wled.me")) < 0 && h.indexOf(cmDNS) < 0 && h.indexOf(':') < 0) return false;
      }
      return true;
    }

    static void sendAsset(AsyncWebServerRequest *request, const char *type, const uint8_t *data, size_t len, bool gzip) {
      AsyncWebServerResponse *response = request->beginResponse_P(200, type, data, len);
      if (gzip) response->addHeader(F("Content-Encoding"), F("gzip"));
      response->addHeader(F("Cache-Control"), gzip ? F("no-cache") : F("max-age=2592000"));
      request->send(response);
    }

    void fixIdentity() {
      identityDone = true;
      bool changed = false;
      String suffix = escapedMac.substring(8);           // last 4 hex digits of the MAC
      suffix.toUpperCase();
      String oldAuto = String(F(URGB_OLD_NAME " ")) + suffix;
      if (!strcmp(serverDescription, "WLED") || !strcmp(serverDescription, URGB_NAME) ||
          !strcmp(serverDescription, URGB_OLD_NAME) || oldAuto == serverDescription) {
        snprintf(serverDescription, sizeof(serverDescription), "%s %s", URGB_NAME, suffix.c_str());
        changed = true;
      }
      if (!strncmp(apSSID, "WLED-AP", 7) || !strncmp(apSSID, "UniversalRGB-", 13)) {
        WLED_SET_AP_SSID();                              // WLED_BRAND + MAC (WLED_AP_SSID_UNIQUE); used from the next AP start
        changed = true;
      }
      if (!strncmp(cmDNS, "wled-", 5) || !strncmp(cmDNS, "urgb-", 5)) {
        snprintf(cmDNS, sizeof(cmDNS), URGB_MDNS "-%s", escapedMac.c_str() + 6);   // used after the next reboot
        changed = true;
      }
      if (changed) configNeedsWrite = true;              // saved by WLED's main loop
    }

  public:
    void setup() override {
      // registered before initServer(); WLED never resets the server, so the routes stay.
      // Assets first: "/dashboard" would otherwise also match "/dashboard/..." URLs.
      server.on(F("/dashboard/assets/logo.webp"), HTTP_GET, [](AsyncWebServerRequest *r) { sendAsset(r, "image/webp", DASH_LOGO, DASH_LOGO_LEN, false); });
      server.on(F("/dashboard/assets/lato-400.woff2"), HTTP_GET, [](AsyncWebServerRequest *r) { sendAsset(r, "font/woff2", DASH_LATO400, DASH_LATO400_LEN, false); });
      server.on(F("/dashboard/assets/lato-700.woff2"), HTTP_GET, [](AsyncWebServerRequest *r) { sendAsset(r, "font/woff2", DASH_LATO700, DASH_LATO700_LEN, false); });
      server.on(F("/dashboard"), HTTP_GET, [](AsyncWebServerRequest *r) { sendAsset(r, "text/html", DASH_HTML, DASH_HTML_LEN, true); });
      // registered before WLED's own "/" handler, so it is asked first
      server.on(F("/"), HTTP_GET, [](AsyncWebServerRequest *r) { sendAsset(r, "text/html", DASH_HTML, DASH_HTML_LEN, true); }).setFilter(homeIsDashboard);
      // Wi-Fi setup: cached network list (?scan=1 asks for a new scan) and join / handover control
      netsLock = xSemaphoreCreateMutex();
      server.on(F("/glowlink/networks"), HTTP_GET, [this](AsyncWebServerRequest *r) {
        if (r->hasArg(F("scan"))) scanRequested = true;
        r->send(200, F("application/json"), networksJson());
      });
      server.on(F("/glowlink/join"), HTTP_POST, [this](AsyncWebServerRequest *r) {
        if (r->hasArg(F("done"))) doneRequested = true; else joinRequested = true;
        r->send(200, F("application/json"), F("{\"success\":true}"));
      });
    }

    void loop() override {
      if (!identityDone && millis() > 3000) fixIdentity(); // after WLED has derived the mDNS name in setup()
      if (!layoutChecked && millis() > 2000) fixOutputLayout();
      if (millis() - lastFxCheck > 250) { lastFxCheck = millis(); guardEffects(); }
      if (millis() > 3000) { keepAccessPoint(); serviceScan(); serviceJoin(); }
    }

    void addToJsonInfo(JsonObject &root) override {
      JsonObject user = root["u"];
      if (user.isNull()) user = root.createNestedObject("u");
      JsonArray line = user.createNestedArray(F("Dashboard"));
      line.add(F("<a href=\"/dashboard\">Open</a>"));
      static const char *const states[] = {"idle", "connecting", "connected", "failed"};
      JsonObject g = root.createNestedObject(F("glowlink"));
      g[F("join")] = states[joinState < 4 ? joinState : 0];
      g[F("apOpen")] = apActive;
    }
};

static UrgbDashboard urgbDashboard;
REGISTER_USERMOD(urgbDashboard);
