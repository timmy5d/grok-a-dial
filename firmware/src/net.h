#pragma once
#include <stdint.h>

namespace net {

struct Opt {
  char id[16];
  char label[20];
  char value[24];
};

struct Popup {
  char botId[20];
  char botName[24];
  char title[48];
  char body[140];
  char voice[80];
  uint8_t urgent;
  uint8_t preferVoice;
  uint8_t nopt;
  Opt opt[5];
  uint16_t unread;
};

struct Msg {
  char botId[20];
  char title[48];
  char body[140];
  char text[80];
  char voice[80];
  uint8_t fromBot;
  uint8_t urgent;
  uint32_t ts;
};

using PopupFn = void (*)(const Popup &);

void begin();
void loop(uint32_t now);
void setPopupHandler(PopupFn fn);

bool wifiConnected();
bool relayConnected();
bool connectTimedOut();
int rssi();
const char *ip();

void sendReply(const char *botId, const char *text, const char *optionId);

int msgCount();
const Msg *msgAt(int i);
uint16_t unread(const char *botId);
int optionCount(const char *botId);
const Opt *optionAt(const char *botId, int i);

}  // namespace net
