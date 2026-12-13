#include "config.h"

#include <Arduino.h>
#include <Preferences.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#include "board.h"
#include "bots.h"

namespace {

Preferences prefs;
bool ready = false;

struct State {
  char ssid[33];
  char pass[65];
  char relay[128];
  char dialId[24];
  char token[80];
  char name[24];
  uint8_t en[BOT_COUNT];
  uint8_t bright;
  uint8_t led;
  bool reverse;
  bool quiet;
  uint8_t qStart;
  uint8_t qEnd;
  uint8_t prox;
  uint8_t smode;
  char akey[65];
} S;

void copyClip(char *dst, size_t n, const char *src) {
  if (!src) src = "";
  snprintf(dst, n, "%s", src);
}

void loadEnabled(const String &csv) {
  for (int i = 0; i < BOT_COUNT; i++) S.en[i] = 0;
  int start = 0;
  while (start < (int)csv.length()) {
    int comma = csv.indexOf(',', start);
    if (comma < 0) comma = csv.length();
    String id = csv.substring(start, comma);
    id.trim();
    int idx = botIndex(id.c_str());
    if (idx >= 0) S.en[idx] = 1;
    start = comma + 1;
  }
}

String enabledCsv() {
  String out;
  for (int i = 0; i < BOT_COUNT; i++) {
    if (!S.en[i]) continue;
    if (out.length()) out += ',';
    out += BOTS[i].id;
  }
  return out;
}

}  // namespace

namespace config {

void applyBacklight() {
  if (!ready) {
    ledcSetup(0, 5000, 8);
    ledcAttachPin(PIN_BACKLIGHT, 0);
    ready = true;
  }
  int pct = S.bright;
  if (pct < 8) pct = 8;
  if (pct > 100) pct = 100;
  ledcWrite(0, pct * 255 / 100);
}

void begin() {
  memset(&S, 0, sizeof(S));
  prefs.begin("grokadial", false);
  copyClip(S.ssid, sizeof(S.ssid), prefs.getString("ssid", "").c_str());
  copyClip(S.pass, sizeof(S.pass), prefs.getString("pass", "").c_str());
  copyClip(S.relay, sizeof(S.relay), prefs.getString("relay", DEFAULT_RELAY).c_str());
  copyClip(S.dialId, sizeof(S.dialId), prefs.getString("dialid", "").c_str());
  copyClip(S.token, sizeof(S.token), prefs.getString("token", "").c_str());
  copyClip(S.name, sizeof(S.name), prefs.getString("name", "Grok-A-Dial").c_str());
  S.bright = prefs.getUChar("bright", 80);
  S.led = prefs.getUChar("led", 40);
  S.reverse = prefs.getBool("rev", false);
  S.quiet = prefs.getBool("quiet", false);
  S.qStart = prefs.getUChar("qstart", 22);
  S.qEnd = prefs.getUChar("qend", 7);
  S.prox = prefs.getUChar("prox", 1);
  if (S.prox > 2) S.prox = 1;
  S.smode = prefs.getUChar("smode", 0) ? 1 : 0;
  copyClip(S.akey, sizeof(S.akey), prefs.getString("akey", "").c_str());
  if (!prefs.isKey("en")) {
    for (int i = 0; i < BOT_COUNT; i++) S.en[i] = 1;
  } else {
    loadEnabled(prefs.getString("en", ""));
  }
  if (!S.relay[0]) copyClip(S.relay, sizeof(S.relay), DEFAULT_RELAY);
  applyBacklight();
}

void save() {
  prefs.putString("ssid", S.ssid);
  prefs.putString("pass", S.pass);
  prefs.putString("relay", S.relay);
  prefs.putString("dialid", S.dialId);
  prefs.putString("token", S.token);
  prefs.putString("name", S.name);
  prefs.putUChar("bright", S.bright);
  prefs.putUChar("led", S.led);
  prefs.putBool("rev", S.reverse);
  prefs.putBool("quiet", S.quiet);
  prefs.putUChar("qstart", S.qStart);
  prefs.putUChar("qend", S.qEnd);
  prefs.putString("en", enabledCsv());
  prefs.putUChar("prox", S.prox);
  prefs.putUChar("smode", S.smode);
  prefs.putString("akey", S.akey);
}

void ensureDialId(const char *suffix) {
  if (S.dialId[0]) return;
  snprintf(S.dialId, sizeof(S.dialId), "dial-%s", suffix && suffix[0] ? suffix : "desk");
  prefs.putString("dialid", S.dialId);
}

const char *ssid() { return S.ssid; }
const char *password() { return S.pass; }
const char *relayUrl() { return S.relay; }
const char *dialId() { return S.dialId; }
const char *dialToken() { return S.token; }
const char *dialName() { return S.name; }
bool hasWifi() { return S.ssid[0] != 0; }
int brightness() { return S.bright; }
int ledBrightness() { return S.led; }
bool reversed() { return S.reverse; }
bool quietEnabled() { return S.quiet; }
int quietStart() { return S.qStart; }
int quietEnd() { return S.qEnd; }

int proxRange() { return S.prox; }
int squadMode() { return S.smode; }
const char *accountKey() { return S.akey; }

const char *proxRangeName() {
  if (S.prox == 0) return "off";
  if (S.prox == 2) return "room";
  return "desk";
}

const char *squadModeName() { return S.smode ? "carousel" : "auto"; }

bool quietNow() {
  if (!S.quiet) return false;
  time_t now = time(nullptr);
  if (now < 1700000000) return false;
  struct tm t;
  gmtime_r(&now, &t);
  int h = t.tm_hour;
  int a = S.qStart % 24;
  int b = S.qEnd % 24;
  if (a == b) return true;
  if (a < b) return h >= a && h < b;
  return h >= a || h < b;
}

bool botEnabled(int index) { return index >= 0 && index < BOT_COUNT && S.en[index]; }

int enabledCount() {
  int n = 0;
  for (int i = 0; i < BOT_COUNT; i++)
    if (S.en[i]) n++;
  return n;
}

int enabledAt(int slot) {
  if (slot < 0) return 0;
  int n = 0;
  for (int i = 0; i < BOT_COUNT; i++) {
    if (!S.en[i]) continue;
    if (n == slot) return i;
    n++;
  }
  return 0;
}

void update(const Patch &in) {
  if (in.ssid && in.ssid[0]) copyClip(S.ssid, sizeof(S.ssid), in.ssid);
  if (in.password && in.password[0]) copyClip(S.pass, sizeof(S.pass), in.password);
  if (in.relayUrl && in.relayUrl[0]) copyClip(S.relay, sizeof(S.relay), in.relayUrl);
  if (in.dialId && in.dialId[0]) copyClip(S.dialId, sizeof(S.dialId), in.dialId);
  if (in.dialToken && in.dialToken[0]) copyClip(S.token, sizeof(S.token), in.dialToken);
  if (in.dialName && in.dialName[0]) copyClip(S.name, sizeof(S.name), in.dialName);
  if (in.brightness >= 0) S.bright = (uint8_t)constrain(in.brightness, 8, 100);
  if (in.ledBrightness >= 0) S.led = (uint8_t)constrain(in.ledBrightness, 0, 100);
  S.reverse = in.reverse;
  S.quiet = in.quietEnabled;
  S.qStart = (uint8_t)constrain(in.quietStart, 0, 23);
  S.qEnd = (uint8_t)constrain(in.quietEnd, 0, 23);
  if (in.hasEnabled && in.enabled) {
    for (int i = 0; i < BOT_COUNT; i++) S.en[i] = in.enabled[i] ? 1 : 0;
  }
  if (in.proximity && in.proximity[0]) {
    if (!strcmp(in.proximity, "off") || !strcmp(in.proximity, "0")) S.prox = 0;
    else if (!strcmp(in.proximity, "room") || !strcmp(in.proximity, "2")) S.prox = 2;
    else if (!strcmp(in.proximity, "desk") || !strcmp(in.proximity, "1")) S.prox = 1;
  }
  if (in.squadMode && in.squadMode[0]) {
    if (!strcmp(in.squadMode, "carousel") || !strcmp(in.squadMode, "1")) S.smode = 1;
    else if (!strcmp(in.squadMode, "auto") || !strcmp(in.squadMode, "0")) S.smode = 0;
  }
  if (in.hasAccountKey) copyClip(S.akey, sizeof(S.akey), in.accountKey ? in.accountKey : "");
  save();
  applyBacklight();
}

}  // namespace config
