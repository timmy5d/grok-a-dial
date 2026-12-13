#pragma once
#include <stdint.h>

constexpr const char *FW_VERSION = "1.0.0";
constexpr const char *DEFAULT_RELAY = "wss://relay.example.com/ws";

namespace config {

void begin();
void save();
void applyBacklight();

const char *ssid();
const char *password();
const char *relayUrl();
const char *dialId();
const char *dialToken();
const char *dialName();
void ensureDialId(const char *suffix);
bool hasWifi();

int brightness();
int ledBrightness();
bool reversed();
bool quietEnabled();
int quietStart();
int quietEnd();
bool quietNow();

// Proximity squad. 0 = off, 1 = desk, 2 = room. Squad mode 0 = auto-spread, 1 = carousel.
// NVS keys are new; settings live in the "grokadial" namespace.
int proxRange();
int squadMode();
const char *accountKey();
const char *proxRangeName();
const char *squadModeName();

bool botEnabled(int index);
int enabledCount();
int enabledAt(int slot);

struct Patch {
  const char *ssid;
  const char *password;
  const char *relayUrl;
  const char *dialId;
  const char *dialToken;
  const char *dialName;
  int brightness;
  int ledBrightness;
  bool reverse;
  bool quietEnabled;
  int quietStart;
  int quietEnd;
  const bool *enabled;
  bool hasEnabled;
  const char *proximity;
  const char *squadMode;
  const char *accountKey;
  bool hasAccountKey;
};

void update(const Patch &in);

}  // namespace config
