#include "net.h"

#include <WebSocketsClient.h>

#include <ArduinoJson.h>
#include <WiFi.h>
#include <ctype.h>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <freertos/task.h>
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#include "bots.h"
#include "config.h"
#include "proximity.h"

namespace {

constexpr int MSG_MAX = 40;

WebSocketsClient ws;
portMUX_TYPE mux = portMUX_INITIALIZER_UNLOCKED;
QueueHandle_t popQ = nullptr;
QueueHandle_t cmdQ = nullptr;

net::Msg msgs[MSG_MAX];
int msgHead = 0;
int msgCountN = 0;
uint16_t unreads[BOT_COUNT];
net::Opt opts[BOT_COUNT][5];
uint8_t nopts[BOT_COUNT];

net::PopupFn popupFn = nullptr;
volatile bool relayUp = false;
volatile bool wifiUpFlag = false;
bool socketOn = false;
bool gaveUp = false;
bool ntp = false;
uint32_t wifiStarted = 0;
char ipBuf[16] = "";
int rssiVal = 0;

struct Cmd {
  char botId[20];
  char text[180];
  char optionId[16];
};

void clip(char *dst, size_t n, const char *src) {
  if (!src) src = "";
  snprintf(dst, n, "%s", src);
}

void urlEncode(char *dst, size_t n, const char *src) {
  size_t j = 0;
  for (size_t i = 0; src[i] && j + 4 < n; i++) {
    unsigned char c = (unsigned char)src[i];
    if (isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') dst[j++] = (char)c;
    else j += (size_t)snprintf(dst + j, n - j, "%%%02X", c);
  }
  dst[j] = 0;
}

bool parseUrl(const char *url, bool &ssl, char *host, size_t hostLen, uint16_t &port, char *path, size_t pathLen) {
  ssl = strncmp(url, "wss://", 6) == 0;
  if (!ssl && strncmp(url, "ws://", 5) != 0) return false;
  const char *p = url + (ssl ? 6 : 5);
  const char *slash = strchr(p, '/');
  const char *colon = strchr(p, ':');
  if (colon && (!slash || colon < slash)) {
    size_t n = (size_t)(colon - p);
    if (n == 0 || n >= hostLen) return false;
    memcpy(host, p, n);
    host[n] = 0;
    port = (uint16_t)atoi(colon + 1);
    if (!port) port = ssl ? 443 : 80;
  } else {
    size_t n = slash ? (size_t)(slash - p) : strlen(p);
    if (n == 0 || n >= hostLen) return false;
    memcpy(host, p, n);
    host[n] = 0;
    port = ssl ? 443 : 80;
  }
  if (!slash) snprintf(path, pathLen, "/ws");
  else snprintf(path, pathLen, "%s", slash);
  return true;
}

void pushMsg(const net::Msg &m) {
  portENTER_CRITICAL(&mux);
  msgs[msgHead] = m;
  msgHead = (msgHead + 1) % MSG_MAX;
  if (msgCountN < MSG_MAX) msgCountN++;
  portEXIT_CRITICAL(&mux);
}

bool recentUserDup(const char *botId, const char *text) {
  bool dup = false;
  portENTER_CRITICAL(&mux);
  int seen = 0;
  for (int i = 0; i < msgCountN && seen < 4; i++) {
    int idx = (msgHead - 1 - i + MSG_MAX) % MSG_MAX;
    const net::Msg &m = msgs[idx];
    if (m.fromBot || strcmp(m.botId, botId) != 0) continue;
    seen++;
    if (strcmp(m.text, text) == 0) {
      dup = true;
      break;
    }
  }
  portEXIT_CRITICAL(&mux);
  return dup;
}

void setUnread(const char *botId, uint16_t n) {
  int i = botIndex(botId);
  if (i < 0) return;
  portENTER_CRITICAL(&mux);
  unreads[i] = n;
  portEXIT_CRITICAL(&mux);
}

void setOpts(const char *botId, const net::Opt *list, uint8_t n) {
  int i = botIndex(botId);
  if (i < 0) return;
  if (n > 5) n = 5;
  portENTER_CRITICAL(&mux);
  nopts[i] = n;
  for (uint8_t k = 0; k < n; k++) opts[i][k] = list[k];
  portEXIT_CRITICAL(&mux);
}

void clearStore() {
  portENTER_CRITICAL(&mux);
  msgHead = 0;
  msgCountN = 0;
  memset(unreads, 0, sizeof(unreads));
  memset(nopts, 0, sizeof(nopts));
  portEXIT_CRITICAL(&mux);
}

net::Msg msgFrom(const char *botId, const char *title, const char *body, const char *text, bool fromBot, bool urgent,
                 uint32_t ts, const char *voice = nullptr) {
  net::Msg m{};
  clip(m.botId, sizeof(m.botId), botId);
  clip(m.title, sizeof(m.title), title);
  clip(m.body, sizeof(m.body), body);
  clip(m.text, sizeof(m.text), text);
  clip(m.voice, sizeof(m.voice), voice);
  m.fromBot = fromBot ? 1 : 0;
  m.urgent = urgent ? 1 : 0;
  m.ts = ts;
  return m;
}

uint32_t asSeconds(JsonVariant v) {
  int64_t ts = v | (int64_t)0;
  if (ts > 100000000000LL) ts /= 1000;
  if (ts < 0) ts = 0;
  return (uint32_t)ts;
}

uint8_t copyOpts(JsonArray arr, net::Opt *dst) {
  uint8_t n = 0;
  if (arr.isNull()) return 0;
  for (JsonObject o : arr) {
    if (n >= 5) break;
    clip(dst[n].id, sizeof(dst[n].id), o["id"] | "");
    clip(dst[n].label, sizeof(dst[n].label), o["label"] | "");
    clip(dst[n].value, sizeof(dst[n].value), o["value"] | "");
    if (!dst[n].label[0]) continue;
    n++;
  }
  return n;
}

void enqueuePopup(const net::Popup &p) {
  if (popQ) xQueueSend(popQ, &p, 0);
}

void handleText(uint8_t *payload, size_t len) {
  JsonDocument doc;
  if (deserializeJson(doc, payload, len)) return;
  const char *type = doc["type"] | "";
  if (!strcmp(type, "pong") || !strcmp(type, "error")) return;

  if (!strcmp(type, "sync")) {
    proximity::noteFingerprint(doc["accountFingerprint"] | "");
    clearStore();
    for (JsonObject b : doc["bots"].as<JsonArray>()) {
      const char *botId = b["botId"] | "";
      setUnread(botId, (uint16_t)(b["unread"] | 0));
      bool optsSet = false;
      for (JsonObject m : b["messages"].as<JsonArray>()) {
        bool fromBot = strcmp(m["from"] | "", "user") != 0;
        bool urgent = strcmp(m["priority"] | "", "urgent") == 0;
        pushMsg(msgFrom(botId, m["title"] | "", m["body"] | "", m["text"] | "", fromBot, urgent, asSeconds(m["ts"])));
        if (fromBot) {
          net::Opt tmp[5];
          uint8_t n = copyOpts(m["options"].as<JsonArray>(), tmp);
          if (n) {
            setOpts(botId, tmp, n);
            optsSet = true;
          }
        }
        (void)optsSet;
      }
    }
    return;
  }

  if (!strcmp(type, "notify")) {
    net::Popup p{};
    clip(p.botId, sizeof(p.botId), doc["botId"] | "");
    clip(p.botName, sizeof(p.botName), doc["botName"] | "");
    clip(p.title, sizeof(p.title), doc["title"] | "");
    clip(p.body, sizeof(p.body), doc["body"] | "");
    clip(p.voice, sizeof(p.voice), doc["voicePrompt"] | "");
    p.preferVoice = doc["preferVoice"] | false;
    p.urgent = strcmp(doc["priority"] | "", "urgent") == 0;
    p.unread = (uint16_t)(doc["unread"] | 1);
    p.nopt = copyOpts(doc["options"].as<JsonArray>(), p.opt);
    if (!p.botName[0]) {
      int i = botIndex(p.botId);
      if (i >= 0) clip(p.botName, sizeof(p.botName), BOTS[i].name);
    }
    setUnread(p.botId, p.unread);
    if (p.nopt) setOpts(p.botId, p.opt, p.nopt);
    pushMsg(msgFrom(p.botId, p.title, p.body, "", true, p.urgent, asSeconds(doc["ts"]), p.voice));
    enqueuePopup(p);
    return;
  }

  if (!strcmp(type, "thread_update")) {
    JsonObject m = doc["message"];
    const char *botId = doc["botId"] | (m["botId"] | "");
    const char *text = m["text"] | "";
    setUnread(botId, (uint16_t)(doc["unread"] | 0));
    if (text[0] && !recentUserDup(botId, text)) {
      pushMsg(msgFrom(botId, m["title"] | "", m["body"] | "", text, false, false, asSeconds(m["ts"])));
    }
    return;
  }

  if (!strcmp(type, "unread")) setUnread(doc["botId"] | "", (uint16_t)(doc["unread"] | 0));
}

void sendHello() {
  JsonDocument doc;
  doc["type"] = "hello";
  doc["dialId"] = config::dialId();
  doc["name"] = config::dialName();
  doc["firmwareVersion"] = FW_VERSION;
  JsonArray arr = doc["enabledBots"].to<JsonArray>();
  for (int i = 0; i < BOT_COUNT; i++)
    if (config::botEnabled(i)) arr.add(BOTS[i].id);
  char buf[512];
  serializeJson(doc, buf, sizeof(buf));
  ws.sendTXT(buf);
}

void onEvent(WStype_t type, uint8_t *payload, size_t length) {
  if (type == WStype_CONNECTED) {
    relayUp = true;
    sendHello();
    Serial.println("relay connected");
  } else if (type == WStype_DISCONNECTED) {
    relayUp = false;
    Serial.println("relay disconnected");
  } else if (type == WStype_TEXT) {
    handleText(payload, length);
  }
}

void startSocket() {
  bool ssl = false;
  char host[80];
  char path[80];
  uint16_t port = 443;
  if (!parseUrl(config::relayUrl(), ssl, host, sizeof(host), port, path, sizeof(path))) {
    Serial.println("relay url invalid");
    return;
  }
  char qtok[160], qid[80];
  urlEncode(qtok, sizeof(qtok), config::dialToken());
  urlEncode(qid, sizeof(qid), config::dialId());
  char uri[360];
  snprintf(uri, sizeof(uri), "%s%stoken=%s&dialId=%s", path, strchr(path, '?') ? "&" : "?", qtok, qid);
  // Empty fingerprint: WebSockets 2.6.1 calls WiFiClientSecure::setInsecure().
  if (ssl) ws.beginSSL(host, port, uri);
  else ws.begin(host, port, uri);
  ws.setReconnectInterval(5000);
  ws.onEvent(onEvent);
  socketOn = true;
  Serial.printf("relay dialing %s:%u\n", host, port);
}

void netTask(void *) {
  uint32_t lastPing = 0;
  for (;;) {
    if (!socketOn && wifiUpFlag && config::dialToken()[0]) startSocket();
    if (socketOn) {
      ws.loop();
      uint32_t now = millis();
      if (relayUp && now - lastPing > 15000) {
        ws.sendTXT("{\"type\":\"ping\"}");
        lastPing = now;
      }
      Cmd cmd;
      if (cmdQ && relayUp && xQueueReceive(cmdQ, &cmd, 0) == pdTRUE) {
        JsonDocument doc;
        doc["type"] = "reply";
        doc["botId"] = cmd.botId;
        doc["text"] = cmd.text;
        if (cmd.optionId[0]) doc["optionId"] = cmd.optionId;
        char buf[320];
        serializeJson(doc, buf, sizeof(buf));
        ws.sendTXT(buf);
      }
    }
    vTaskDelay(pdMS_TO_TICKS(10));
  }
}

}  // namespace

namespace net {

void setPopupHandler(PopupFn fn) { popupFn = fn; }

void begin() {
  memset(unreads, 0, sizeof(unreads));
  memset(nopts, 0, sizeof(nopts));
  WiFi.persistent(false);
  WiFi.setAutoReconnect(true);
  WiFi.setSleep(false);
  WiFi.mode(WIFI_STA);
  WiFi.setHostname("grokadial");
  uint8_t mac[6];
  WiFi.macAddress(mac);
  char suf[8];
  snprintf(suf, sizeof(suf), "%02X%02X", mac[4], mac[5]);
  config::ensureDialId(suf);
  if (config::hasWifi()) {
    WiFi.begin(config::ssid(), config::password());
    wifiStarted = millis();
    Serial.printf("wifi connecting to %s\n", config::ssid());
  } else {
    gaveUp = true;
    Serial.println("wifi not configured");
  }
  popQ = xQueueCreate(4, sizeof(Popup));
  cmdQ = xQueueCreate(6, sizeof(Cmd));
  xTaskCreate(netTask, "relay", 16384, nullptr, 1, nullptr);
}

void loop(uint32_t now) {
  bool up = WiFi.status() == WL_CONNECTED;
  wifiUpFlag = up;
  if (up) {
    gaveUp = false;
    if (now - wifiStarted > 2000 || !ipBuf[0]) {
      snprintf(ipBuf, sizeof(ipBuf), "%s", WiFi.localIP().toString().c_str());
      rssiVal = WiFi.RSSI();
    }
    if (!ntp) {
      configTime(0, 0, "pool.ntp.org", "time.nist.gov");
      ntp = true;
    }
  } else if (!gaveUp && config::hasWifi() && wifiStarted && now - wifiStarted > 15000) {
    gaveUp = true;
    Serial.println("wifi timeout");
  }
  Popup p;
  while (popQ && xQueueReceive(popQ, &p, 0) == pdTRUE) {
    if (popupFn) popupFn(p);
  }
}

bool wifiConnected() { return WiFi.status() == WL_CONNECTED; }
bool relayConnected() { return relayUp; }
bool connectTimedOut() {
  if (!config::hasWifi()) return true;
  if (WiFi.status() == WL_CONNECTED) return false;
  return gaveUp;
}
int rssi() { return rssiVal; }
const char *ip() { return ipBuf; }

void sendReply(const char *botId, const char *text, const char *optionId) {
  if (!botId || !text || !text[0]) return;
  if (!recentUserDup(botId, text)) {
    uint32_t ts = 0;
    time_t now = time(nullptr);
    if (now > 1700000000) ts = (uint32_t)now;
    pushMsg(msgFrom(botId, "", "", text, false, false, ts));
  }
  setUnread(botId, 0);
  if (!cmdQ || !relayUp) return;
  Cmd cmd{};
  clip(cmd.botId, sizeof(cmd.botId), botId);
  clip(cmd.text, sizeof(cmd.text), text);
  clip(cmd.optionId, sizeof(cmd.optionId), optionId ? optionId : "");
  xQueueSend(cmdQ, &cmd, 0);
}

int msgCount() {
  portENTER_CRITICAL(&mux);
  int n = msgCountN;
  portEXIT_CRITICAL(&mux);
  return n;
}

const Msg *msgAt(int i) {
  static Msg copy;
  portENTER_CRITICAL(&mux);
  if (i < 0 || i >= msgCountN) {
    portEXIT_CRITICAL(&mux);
    return nullptr;
  }
  int idx = (msgHead - msgCountN + i + MSG_MAX) % MSG_MAX;
  copy = msgs[idx];
  portEXIT_CRITICAL(&mux);
  return &copy;
}

uint16_t unread(const char *botId) {
  int i = botIndex(botId);
  if (i < 0) return 0;
  portENTER_CRITICAL(&mux);
  uint16_t n = unreads[i];
  portEXIT_CRITICAL(&mux);
  return n;
}

int optionCount(const char *botId) {
  int i = botIndex(botId);
  if (i < 0) return 0;
  portENTER_CRITICAL(&mux);
  int n = nopts[i];
  portEXIT_CRITICAL(&mux);
  return n;
}

const Opt *optionAt(const char *botId, int n) {
  static Opt copy;
  int i = botIndex(botId);
  if (i < 0) return nullptr;
  portENTER_CRITICAL(&mux);
  if (n < 0 || n >= nopts[i]) {
    portEXIT_CRITICAL(&mux);
    return nullptr;
  }
  copy = opts[i][n];
  portEXIT_CRITICAL(&mux);
  return &copy;
}

}  // namespace net
