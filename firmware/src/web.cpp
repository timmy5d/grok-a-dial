#include "web.h"

#include <Arduino.h>
#include <ArduinoJson.h>
#include <DNSServer.h>
#include <ESPmDNS.h>
#include <Update.h>
#include <WebServer.h>
#include <WiFi.h>

#include "bots.h"
#include "config.h"
#include "input.h"
#include "net.h"
#include "proximity.h"
#include "ui.h"
#include "webapp.h"

namespace {

WebServer server(80);
DNSServer dns;
bool apOn = false;
bool httpOn = false;
bool mdnsOn = false;
int otaPct = -1;
size_t otaExpect = 0;
size_t otaGot = 0;

void sendJson(int code, const String &body) {
  server.sendHeader("Cache-Control", "no-store");
  server.send(code, "application/json", body);
}

void handleApp() {
  server.sendHeader("Content-Encoding", "gzip");
  server.sendHeader("Cache-Control", "no-cache");
  server.send_P(200, "text/html", (const char *)WEBAPP_GZ, WEBAPP_GZ_LEN);
}

void addProximity(JsonDocument &doc) {
  JsonObject prox = doc["proximity"].to<JsonObject>();
  prox["range"] = config::proxRangeName();
  prox["mode"] = config::squadModeName();
  prox["accountKey"] = config::accountKey();
  prox["accountFromRelay"] = proximity::accountFromRelay();
  int cluster = 1;
  int slot1 = 1;
  proximity::badge(cluster, slot1);
  prox["cluster"] = cluster;
  prox["slot"] = slot1;
  JsonArray peers = prox["peers"].to<JsonArray>();
  int n = proximity::peerCount();
  for (int i = 0; i < n; i++) {
    proximity::PeerView view;
    if (!proximity::peerAt(i, view)) continue;
    JsonObject o = peers.add<JsonObject>();
    o["dialId"] = view.dialId;
    o["botName"] = view.botName;
    o["rssi"] = view.rssi;
  }
}

void handleConfig() {
  JsonDocument doc;
  doc["fw"] = FW_VERSION;
  doc["relayUrl"] = config::relayUrl();
  JsonObject dial = doc["dial"].to<JsonObject>();
  dial["id"] = config::dialId();
  dial["name"] = config::dialName();
  dial["brightness"] = config::brightness();
  dial["ledBrightness"] = config::ledBrightness();
  dial["reverse"] = config::reversed();
  dial["quietEnabled"] = config::quietEnabled();
  dial["quietStart"] = config::quietStart();
  dial["quietEnd"] = config::quietEnd();
  addProximity(doc);
  String out;
  serializeJson(doc, out);
  sendJson(200, out);
}

void handleState() {
  JsonDocument doc;
  doc["fw"] = FW_VERSION;
  JsonObject wifi = doc["wifi"].to<JsonObject>();
  wifi["connected"] = net::wifiConnected();
  wifi["ssid"] = config::ssid();
  wifi["ip"] = net::ip();
  wifi["rssi"] = net::rssi();
  JsonObject relay = doc["relay"].to<JsonObject>();
  relay["connected"] = net::relayConnected();
  relay["url"] = config::relayUrl();
  JsonObject ap = doc["ap"].to<JsonObject>();
  ap["on"] = apOn;
  ap["ssid"] = web::AP_SSID;
  ap["ip"] = web::AP_IP;
  JsonObject dial = doc["dial"].to<JsonObject>();
  dial["id"] = config::dialId();
  dial["name"] = config::dialName();
  dial["token"] = config::dialToken();
  dial["brightness"] = config::brightness();
  dial["ledBrightness"] = config::ledBrightness();
  dial["reverse"] = config::reversed();
  dial["quietEnabled"] = config::quietEnabled();
  dial["quietStart"] = config::quietStart();
  dial["quietEnd"] = config::quietEnd();
  addProximity(doc);
  JsonArray bots = doc["bots"].to<JsonArray>();
  for (int i = 0; i < BOT_COUNT; i++) {
    JsonObject b = bots.add<JsonObject>();
    b["id"] = BOTS[i].id;
    b["name"] = BOTS[i].name;
    b["role"] = BOTS[i].role;
    char color[8];
    snprintf(color, sizeof(color), "#%06lX", (unsigned long)BOTS[i].color);
    b["color"] = color;
    b["enabled"] = config::botEnabled(i);
    b["unread"] = net::unread(BOTS[i].id);
  }
  JsonArray messages = doc["messages"].to<JsonArray>();
  int n = net::msgCount();
  int start = n > 30 ? n - 30 : 0;
  for (int i = start; i < n; i++) {
    const net::Msg *m = net::msgAt(i);
    if (!m) continue;
    JsonObject o = messages.add<JsonObject>();
    o["botId"] = m->botId;
    o["from"] = m->fromBot ? "bot" : "user";
    o["title"] = m->title;
    o["body"] = m->body;
    o["text"] = m->text;
    o["ts"] = m->ts;
    if (m->voice[0]) o["voicePrompt"] = m->voice;
    o["urgent"] = (bool)m->urgent;
  }
  String out;
  serializeJson(doc, out);
  sendJson(200, out);
}

void handleScan() {
  int found = WiFi.scanNetworks();
  JsonDocument doc;
  JsonArray arr = doc["networks"].to<JsonArray>();
  int added = 0;
  for (int i = 0; i < found && added < 16; i++) {
    String ssid = WiFi.SSID(i);
    if (!ssid.length()) continue;
    bool seen = false;
    for (JsonObject existing : arr) {
      if (ssid == (existing["ssid"] | "")) {
        seen = true;
        break;
      }
    }
    if (seen) continue;
    JsonObject o = arr.add<JsonObject>();
    o["ssid"] = ssid;
    o["rssi"] = WiFi.RSSI(i);
    o["open"] = WiFi.encryptionType(i) == WIFI_AUTH_OPEN;
    added++;
  }
  WiFi.scanDelete();
  String out;
  serializeJson(doc, out);
  sendJson(200, out);
}

void handleSettings() {
  JsonDocument doc;
  if (deserializeJson(doc, server.arg("plain"))) {
    sendJson(400, "{\"error\":\"bad_request\"}");
    return;
  }
  bool enabled[BOT_COUNT];
  bool hasEnabled = doc["enabled"].is<JsonArray>();
  if (hasEnabled) {
    for (int i = 0; i < BOT_COUNT; i++) enabled[i] = false;
    for (JsonVariant v : doc["enabled"].as<JsonArray>()) {
      int idx = botIndex(v | "");
      if (idx >= 0) enabled[idx] = true;
    }
  }
  const char *relay = doc["relayUrl"] | "";
  if (relay[0] && strncmp(relay, "ws://", 5) && strncmp(relay, "wss://", 6)) relay = "";
  config::Patch patch{};
  patch.ssid = doc["ssid"] | "";
  patch.password = doc["password"] | "";
  patch.relayUrl = relay;
  patch.dialId = doc["dialId"] | "";
  patch.dialToken = doc["dialToken"] | "";
  patch.dialName = doc["dialName"] | "";
  patch.brightness = doc["brightness"] | config::brightness();
  patch.ledBrightness = doc["ledBrightness"] | config::ledBrightness();
  patch.reverse = doc["reverse"] | false;
  patch.quietEnabled = doc["quietEnabled"] | false;
  patch.quietStart = doc["quietStart"] | config::quietStart();
  patch.quietEnd = doc["quietEnd"] | config::quietEnd();
  patch.enabled = enabled;
  patch.hasEnabled = hasEnabled;
  patch.proximity = doc["proximity"].is<const char *>() ? (doc["proximity"] | "") : nullptr;
  patch.squadMode = doc["squadMode"].is<const char *>() ? (doc["squadMode"] | "") : nullptr;
  patch.hasAccountKey = doc["accountKey"].is<const char *>();
  patch.accountKey = patch.hasAccountKey ? (doc["accountKey"] | "") : "";
  config::update(patch);
  input::setReversed(config::reversed());
  sendJson(200, "{\"ok\":true,\"reboot\":true}");
  delay(300);
  ESP.restart();
}

void handleReply() {
  JsonDocument doc;
  if (deserializeJson(doc, server.arg("plain"))) {
    sendJson(400, "{\"error\":\"bad_request\"}");
    return;
  }
  const char *botId = doc["botId"] | "";
  const char *text = doc["text"] | "";
  const char *optionId = doc["optionId"] | "";
  if (!botId[0] || !text[0]) {
    sendJson(400, "{\"error\":\"bad_request\"}");
    return;
  }
  if (!net::relayConnected()) {
    sendJson(503, "{\"ok\":false,\"error\":\"offline\"}");
    return;
  }
  net::sendReply(botId, text, optionId);
  sendJson(200, "{\"ok\":true}");
}

void handleOtaDone() {
  bool ok = !Update.hasError() && otaPct == 100;
  server.sendHeader("Connection", "close");
  sendJson(ok ? 200 : 500, ok ? "{\"ok\":true}" : "{\"ok\":false}");
  delay(400);
  if (ok) ESP.restart();
  otaPct = -1;
}

void handleOtaUpload() {
  HTTPUpload &up = server.upload();
  if (up.status == UPLOAD_FILE_START) {
    otaGot = 0;
    otaExpect = (size_t)server.header("Content-Length").toInt();
    otaPct = 0;
    ui::drawOta(0);
    if (!Update.begin(UPDATE_SIZE_UNKNOWN)) Update.printError(Serial);
  } else if (up.status == UPLOAD_FILE_WRITE) {
    if (Update.write(up.buf, up.currentSize) != up.currentSize) Update.printError(Serial);
    otaGot += up.currentSize;
    int pct = otaExpect ? (int)(otaGot * 100 / otaExpect) : 50;
    if (pct > 99) pct = 99;
    if (pct != otaPct) {
      otaPct = pct;
      ui::drawOta(pct);
    }
  } else if (up.status == UPLOAD_FILE_END) {
    if (Update.end(true)) {
      otaPct = 100;
      ui::drawOta(100);
    } else {
      Update.printError(Serial);
      otaPct = -1;
    }
  } else if (up.status == UPLOAD_FILE_ABORTED) {
    Update.abort();
    otaPct = -1;
  }
}

void handleNotFound() {
  if (server.uri().startsWith("/api/")) {
    sendJson(404, "{\"error\":\"not_found\"}");
    return;
  }
  handleApp();
}

void startHttp() {
  if (httpOn) return;
  const char *keys[] = {"Content-Length"};
  server.collectHeaders(keys, 1);
  server.on("/", HTTP_GET, handleApp);
  server.on("/index.html", HTTP_GET, handleApp);
  server.on("/api/state", HTTP_GET, handleState);
  server.on("/api/config", HTTP_GET, handleConfig);
  server.on("/api/wifi/scan", HTTP_GET, handleScan);
  server.on("/api/settings", HTTP_POST, handleSettings);
  server.on("/api/reply", HTTP_POST, handleReply);
  server.on("/api/ota", HTTP_POST, handleOtaDone, handleOtaUpload);
  server.on("/generate_204", HTTP_GET, handleApp);
  server.on("/gen_204", HTTP_GET, handleApp);
  server.on("/hotspot-detect.html", HTTP_GET, handleApp);
  server.on("/library/test/success.html", HTTP_GET, handleApp);
  server.on("/connecttest.txt", HTTP_GET, handleApp);
  server.on("/ncsi.txt", HTTP_GET, handleApp);
  server.on("/fwlink", HTTP_ANY, handleApp);
  server.onNotFound(handleNotFound);
  server.begin();
  httpOn = true;
}

}  // namespace

namespace web {

void begin() {
  startHttp();
  if (!config::hasWifi()) startSetup();
}

void startSetup() {
  if (!apOn) {
    WiFi.mode(WIFI_AP_STA);
    IPAddress ip(192, 168, 4, 1);
    WiFi.softAPConfig(ip, ip, IPAddress(255, 255, 255, 0));
    WiFi.softAP(AP_SSID);
    dns.setErrorReplyCode(DNSReplyCode::NoError);
    dns.start(53, "*", ip);
    apOn = true;
    Serial.printf("setup AP %s at %s\n", AP_SSID, AP_IP);
    if (config::hasWifi() && WiFi.status() != WL_CONNECTED) WiFi.begin(config::ssid(), config::password());
  }
  startHttp();
}

void loop() {
  if (apOn) dns.processNextRequest();
  server.handleClient();
  if (!mdnsOn && net::wifiConnected()) {
    if (MDNS.begin("grokadial")) mdnsOn = true;
  }
}

bool setupOn() { return apOn; }

}  // namespace web
