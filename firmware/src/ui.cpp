#include "ui.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#include "avatars.h"
#include "bots.h"
#include "config.h"
#include "leds.h"
#include "proximity.h"
#include "web.h"

namespace {

enum Screen : uint8_t { SCR_CONNECT, SCR_SETUP, SCR_WHEEL, SCR_THREAD };

LGFX *dsp = nullptr;
LGFX_Sprite canvas;
bool spriteOk = false;

Screen screen = SCR_CONNECT;
bool setupLocked = false;
bool popup = false;
bool replies = false;
bool chipMode = false;
bool hasPending = false;
bool confirmFromPopup = false;
int slot = 0;
int chip = 0;
int scroll = 0;
float wheelPos = 0;
uint32_t shownAt = 0;
uint32_t confirmUntil = 0;
net::Popup pop{};
net::Popup pending{};

const char *kChips[] = {"Got it", "Do it", "Hold", "Call me", "More info"};
const char *kVoiceDefaults[] = {"I'm here", "Call me", "Later"};

void activate(const net::Popup &p);
int voiceTotal();
bool voiceIsLater(int i);
constexpr int kChipN = 5;

uint16_t rgb(uint32_t hex) {
  uint8_t r = (hex >> 16) & 0xFF;
  uint8_t g = (hex >> 8) & 0xFF;
  uint8_t b = hex & 0xFF;
  return ((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3);
}

uint16_t tone(uint32_t hex, bool dim) {
  if (!dim) return rgb(hex);
  uint8_t r = ((hex >> 16) & 255) / 5;
  uint8_t g = ((hex >> 8) & 255) / 5;
  uint8_t b = (hex & 255) / 5;
  return dsp->color565(r, g, b);
}

const Bot *botById(const char *id) {
  int i = botIndex(id);
  return i >= 0 ? &BOTS[i] : &BOTS[0];
}

void text(lgfx::LGFXBase &g, const char *s, int x, int y, uint16_t color, const lgfx::IFont *font, textdatum_t datum) {
  g.setFont(font);
  g.setTextColor(color);
  g.setTextDatum(datum);
  g.drawString(s ? s : "", x, y);
}

// 240×240 round glass. Content stays inside R_safe so the bezel cannot slice it.
constexpr int kCx = 120;
constexpr int kCy = 120;
constexpr int kRSafe = 102;

int circleHalfWidth(int y, int r = kRSafe) {
  int dy = y - kCy;
  if (dy < 0) dy = -dy;
  if (dy >= r) return 0;
  return (int)sqrtf((float)(r * r - dy * dy));
}

int chordWidth(int y0, int y1) {
  if (y0 > y1) {
    int tmp = y0;
    y0 = y1;
    y1 = tmp;
  }
  int a = circleHalfWidth(y0);
  int b = circleHalfWidth(y1);
  if (b < a) a = b;
  return a * 2;
}

int fontHeight(const lgfx::IFont *font) {
  if (font == &fonts::Font0) return 8;
  if (font == &fonts::Font4) return 26;
  return 16;
}

void fitCopy(lgfx::LGFXBase &g, const char *src, char *dst, int cap, int maxW) {
  if (!dst || cap <= 0) return;
  dst[0] = 0;
  if (!src || maxW <= 0) return;
  if (g.textWidth(src) <= maxW) {
    snprintf(dst, cap, "%s", src);
    return;
  }
  int n = (int)strlen(src);
  if (n > cap - 4) n = cap - 4;
  while (n > 0) {
    if (n + 3 >= cap) {
      n--;
      continue;
    }
    memcpy(dst, src, n);
    dst[n] = 0;
    while (n > 0 && dst[n - 1] == ' ') dst[--n] = 0;
    memcpy(dst + n, "...", 4);
    if (g.textWidth(dst) <= maxW) return;
    n--;
  }
  if (g.textWidth("...") <= maxW) snprintf(dst, cap, "...");
}

void drawCenteredFit(lgfx::LGFXBase &g, const char *s, int y, uint16_t color, const lgfx::IFont *font) {
  g.setFont(font);
  int h = fontHeight(font);
  int top = y - h / 2;
  int maxW = chordWidth(top, top + h - 1) - 8;
  if (maxW < 8) maxW = 8;
  char buf[72];
  fitCopy(g, s, buf, (int)sizeof(buf), maxW);
  text(g, buf, kCx, y, color, font, textdatum_t::middle_center);
}

void drawLeftFit(lgfx::LGFXBase &g, const char *s, int x, int y, int maxW, uint16_t color, const lgfx::IFont *font) {
  g.setFont(font);
  char buf[72];
  fitCopy(g, s, buf, (int)sizeof(buf), maxW);
  text(g, buf, x, y, color, font, textdatum_t::top_left);
}

int wrap(lgfx::LGFXBase &g, const char *src, int x, int y, int maxW, int maxLines, uint16_t color,
         const lgfx::IFont *font = &fonts::Font2, int lineH = 18) {
  if (!src || maxLines <= 0 || maxW < 4) return 0;
  g.setFont(font);
  g.setTextColor(color);
  g.setTextDatum(textdatum_t::top_left);
  const char *p = src;
  int drawn = 0;
  for (int line = 0; line < maxLines && *p; line++) {
    while (*p == ' ') p++;
    if (*p == '\n') {
      p++;
      y += lineH;
      drawn++;
      continue;
    }
    if (!*p) break;
    int n = 0;
    int lastSpace = -1;
    char probe[96];
    while (p[n] && p[n] != '\n' && n < (int)sizeof(probe) - 1) {
      probe[n] = p[n];
      probe[n + 1] = 0;
      if (p[n] == ' ') lastSpace = n;
      if (g.textWidth(probe) > maxW) {
        probe[n] = 0;
        break;
      }
      n++;
    }
    if (p[n] && p[n] != '\n' && lastSpace > 1 && line + 1 < maxLines) n = lastSpace;
    if (n < 1) n = 1;
    const char *rest = p + n;
    while (*rest == ' ') rest++;
    if (*rest == '\n') rest++;
    bool remains = *rest != 0;
    char out[96];
    int copy = n;
    if (copy > (int)sizeof(out) - 4) copy = (int)sizeof(out) - 4;
    memcpy(out, p, copy);
    out[copy] = 0;
    int end = copy;
    while (end > 0 && out[end - 1] == ' ') out[--end] = 0;
    if (remains && line + 1 >= maxLines) {
      int keep = end;
      bool placed = false;
      while (keep > 0) {
        if (keep + 3 < (int)sizeof(out)) {
          out[keep] = 0;
          memcpy(out + keep, "...", 4);
          if (g.textWidth(out) <= maxW) {
            placed = true;
            break;
          }
        }
        keep--;
      }
      if (!placed) snprintf(out, sizeof(out), "%s", g.textWidth("...") <= maxW ? "..." : "");
      if (out[0]) g.drawString(out, x, y);
      return drawn + 1;
    }
    if (out[0]) g.drawString(out, x, y);
    p += n;
    if (*p == '\n') p++;
    y += lineH;
    drawn++;
  }
  return drawn;
}

void focus(const char *id) {
  int n = config::enabledCount();
  for (int i = 0; i < n; i++) {
    if (!strcmp(BOTS[config::enabledAt(i)].id, id)) slot = i;
  }
}

int popCount() { return pop.nopt > 0 ? pop.nopt : kChipN; }

const char *popLabel(int i) {
  int n = popCount();
  if (n <= 0) return "";
  i = (i % n + n) % n;
  if (pop.nopt > 0) return pop.opt[i].label;
  return kChips[i];
}

int threadCount(const char *id) {
  int n = net::optionCount(id);
  return n > 0 ? n : kChipN;
}

const char *threadLabel(const char *id, int i) {
  int custom = net::optionCount(id);
  int n = threadCount(id);
  i = (i % n + n) % n;
  if (custom > 0) {
    const net::Opt *o = net::optionAt(id, i);
    return o ? o->label : "";
  }
  return kChips[i];
}

void armConfirm(bool fromPopup) {
  confirmFromPopup = fromPopup;
  confirmUntil = millis() + 720;
  leds::flashOk();
}

void dismissPopup() {
  popup = false;
  replies = false;
  if (hasPending) {
    hasPending = false;
    activate(pending);
  }
}

void sendPopupChip() {
  int n = voiceTotal();
  if (n <= 0) return;
  int i = (chip % n + n) % n;
  if (voiceIsLater(i)) {
    dismissPopup();
    return;
  }
  if (!net::relayConnected()) return;
  if (i < pop.nopt) net::sendReply(pop.botId, pop.opt[i].label, pop.opt[i].id);
  else net::sendReply(pop.botId, kVoiceDefaults[i - pop.nopt], "");
  focus(pop.botId);
  armConfirm(true);
}

void sendThreadChip() {
  if (!net::relayConnected()) return;
  const Bot &b = BOTS[config::enabledAt(slot)];
  int custom = net::optionCount(b.id);
  int n = threadCount(b.id);
  int i = (chip % n + n) % n;
  const char *oid = "";
  if (custom > 0) {
    const net::Opt *o = net::optionAt(b.id, i);
    if (o) oid = o->id;
  }
  net::sendReply(b.id, threadLabel(b.id, i), oid);
  armConfirm(false);
}

void openThread() {
  screen = SCR_THREAD;
  chipMode = false;
  chip = 0;
  scroll = 0;
}

int dragAccum = 0;

void drawAvatar(lgfx::LGFXBase &g, int botIdx, int x, int y, bool large) {
  AvatarJpg face = large ? getBotAvatarLg(botIdx) : getBotAvatarSm(botIdx);
  int side = large ? 96 : 36;
  if (face.data && face.len) {
    g.drawJpg(face.data, (uint32_t)face.len, x, y);
    return;
  }
  const Bot *b = botIdx >= 0 && botIdx < BOT_COUNT ? &BOTS[botIdx] : &BOTS[0];
  g.fillCircle(x + side / 2, y + side / 2, side / 2 - 1, rgb(b->color));
  const lgfx::IFont *font = large ? static_cast<const lgfx::IFont *>(&fonts::Font4) : static_cast<const lgfx::IFont *>(&fonts::Font0);
  text(g, b->mono, x + side / 2, y + side / 2 + 1, rgb(0x0B0D12), font, textdatum_t::middle_center);
}

struct PartyRow {
  int x, y, w, h, idx, radius;
  bool show;
  bool center;
};

int partyChord(int yOuter) {
  int half = circleHalfWidth(yOuter) - 4;
  if (half < 36) half = 36;
  int w = half * 2;
  if (w > 168) w = 168;
  return w;
}

void partyLayout(int n, PartyRow rows[3]) {
  for (int i = 0; i < 3; i++) rows[i].show = false;
  if (n <= 0) return;
  if (slot >= n) slot = 0;
  int midW = partyChord(96);
  rows[1] = {(240 - midW) / 2, 96, midW, 48, slot, 22, true, true};
  if (n > 1) {
    int w = partyChord(50);
    rows[0] = {(240 - w) / 2, 50, w, 38, (slot - 1 + n) % n, 18, true, false};
  }
  if (n > 2) {
    int w = partyChord(190);
    rows[2] = {(240 - w) / 2, 152, w, 38, (slot + 1) % n, 18, true, false};
  }
}

int partyHit(int x, int y, int n) {
  PartyRow rows[3];
  partyLayout(n, rows);
  for (int i = 0; i < 3; i++) {
    PartyRow &row = rows[i];
    if (!row.show) continue;
    if (x >= row.x && x < row.x + row.w && y >= row.y && y < row.y + row.h) return i;
  }
  return -1;
}

int voiceTotal() {
  int n = pop.nopt + 3;
  return n > 8 ? 8 : n;
}

const char *voiceLabelAt(int i) {
  int n = voiceTotal();
  if (n <= 0) return "";
  i = (i % n + n) % n;
  if (i < pop.nopt) return pop.opt[i].label;
  return kVoiceDefaults[i - pop.nopt];
}

bool voiceIsLater(int i) {
  int n = voiceTotal();
  i = (i % n + n) % n;
  return i >= pop.nopt && strcmp(kVoiceDefaults[i - pop.nopt], "Later") == 0;
}

int voiceChipY(int row) { return 162 + row * 18; }

int voiceHit(int x, int y) {
  int n = voiceTotal();
  int start = chip - 1;
  if (start < 0) start = 0;
  if (n > 3 && start > n - 3) start = n - 3;
  if (start < 0) start = 0;
  int rows = n < 3 ? n : 3;
  for (int r = 0; r < rows; r++) {
    int top = voiceChipY(r);
    int h = 16;
    int w = chordWidth(top, top + h - 1) - 12;
    if (w > 150) w = 150;
    if (w < 48) continue;
    int left = kCx - w / 2;
    if (x >= left && x < left + w && y >= top && y < top + h) return start + r;
  }
  return -1;
}

const char *voiceGreeting() {
  if (pop.voice[0]) return pop.voice;
  if (pop.title[0] && strlen(pop.title) <= 42) return pop.title;
  return "Hey there, I need you—are you there?";
}

void moveSlot(int delta) {
  int n = config::enabledCount();
  if (n <= 0 || !delta) return;
  if (proximity::carouselActive()) proximity::nudgeCarousel(delta);
  else {
    slot = (slot + delta) % n;
    if (slot < 0) slot += n;
    proximity::noteUserTurn();
    proximity::poke();
  }
}

int hitTest(int x, int y, int n) {
  float dx = x - 120.0f, dy = y - 120.0f;
  float r = sqrtf(dx * dx + dy * dy);
  if (r < 46) return -2;
  if (r < 76 || r > 118 || n <= 0) return -1;
  float ang = atan2f(dy, dx);
  int best = -1;
  float bestD = 10;
  for (int i = 0; i < n; i++) {
    float a = -PI / 2 + (i - wheelPos) * 2 * PI / n;
    float d = fabsf(atan2f(sinf(ang - a), cosf(ang - a)));
    if (d < bestD) {
      bestD = d;
      best = i;
    }
  }
  return bestD < 0.55f ? best : -1;
}

void drawStatus(lgfx::LGFXBase &g, int y) {
  bool relay = net::relayConnected();
  bool wifi = net::wifiConnected();
  uint16_t c = relay ? rgb(0x34D399) : wifi ? rgb(0xF59E0B) : rgb(0xF87171);
  const char *label = relay ? "LIVE" : wifi ? "WIFI" : "OFF";
  g.setFont(&fonts::Font0);
  int dot = 4;
  int gap = 6;
  int total = dot * 2 + gap + g.textWidth(label);
  int left = kCx - total / 2;
  int limit = circleHalfWidth(y - 4);
  int limitB = circleHalfWidth(y + 4);
  if (limitB < limit) limit = limitB;
  if (left < kCx - limit + 2) left = kCx - limit + 2;
  g.fillCircle(left + dot, y, dot, c);
  text(g, label, left + dot * 2 + gap, y + 1, c, &fonts::Font0, textdatum_t::middle_left);
}

void drawWheel(lgfx::LGFXBase &g, bool dim) {
  g.fillScreen(rgb(0x07080d));
  int n = config::enabledCount();
  const Bot *rim = n > 0 ? &BOTS[config::enabledAt(slot < n ? slot : 0)] : &BOTS[0];
  g.drawCircle(120, 120, 116, dim ? rgb(0x161B24) : rgb(rim->color));
  if (n <= 0) {
    drawCenteredFit(g, "No bots", 108, rgb(0xE8EDF7), &fonts::Font4);
    drawCenteredFit(g, "Enable one at", 142, rgb(0x93A0B8), &fonts::Font2);
    drawCenteredFit(g, "grokadial.local", 164, rgb(0x38BDF8), &fonts::Font2);
    return;
  }
  if (slot >= n) slot = 0;
  PartyRow rows[3];
  partyLayout(n, rows);
  for (int r = 0; r < 3; r++) {
    if (!rows[r].show) continue;
    const PartyRow &row = rows[r];
    const Bot &b = BOTS[config::enabledAt(row.idx)];
    bool on = row.center;
    uint16_t accent = tone(b.color, !on || dim);
    if (on) {
      g.fillRoundRect(row.x, row.y, row.w, row.h, row.radius, rgb(0x0B0F17));
      g.drawRoundRect(row.x, row.y, row.w, row.h, row.radius, accent);
      g.drawRoundRect(row.x + 2, row.y + 2, row.w - 4, row.h - 4, row.radius - 2, accent);
    } else {
      g.drawRoundRect(row.x, row.y, row.w, row.h, row.radius, rgb(0x1C2433));
    }
    int botIdx = config::enabledAt(row.idx);
    const lgfx::IFont *nameFont = on ? static_cast<const lgfx::IFont *>(&fonts::Font2) : static_cast<const lgfx::IFont *>(&fonts::Font0);
    uint16_t unread = net::unread(b.id);
    bool showBadge = unread && row.w >= 150;
    const int face = 36;
    const int gap = 8;
    const int badgeW = 26;
    int pad = 8;
    int textMax = row.w - pad * 2 - face - gap - (showBadge ? gap + badgeW : 0);
    if (textMax < 24) textMax = 24;
    g.setFont(nameFont);
    char nameBuf[40];
    fitCopy(g, b.name, nameBuf, (int)sizeof(nameBuf), textMax);
    int nameW = g.textWidth(nameBuf);
    g.setFont(&fonts::Font0);
    char roleBuf[32];
    fitCopy(g, b.role, roleBuf, (int)sizeof(roleBuf), textMax);
    int roleW = g.textWidth(roleBuf);
    int textW = nameW > roleW ? nameW : roleW;
    int group = face + gap + textW + (showBadge ? gap + badgeW : 0);
    if (group > row.w - pad * 2) group = row.w - pad * 2;
    int gx = row.x + (row.w - group) / 2;
    int fy = row.y + (row.h - face) / 2;
    drawAvatar(g, botIdx, gx, fy, false);
    g.drawCircle(gx + 18, fy + 18, 18, on ? accent : rgb(0x334155));
    int textMid = gx + face + gap + textW / 2;
    text(g, nameBuf, textMid, row.y + (on ? 8 : 6), on ? rgb(0xF8FAFC) : rgb(0xC5CEDD), nameFont, textdatum_t::top_center);
    text(g, roleBuf, textMid, row.y + (on ? 28 : 20), on ? accent : rgb(0x64748B), &fonts::Font0, textdatum_t::top_center);
    if (showBadge) {
      char badge[8];
      snprintf(badge, sizeof(badge), "%u", unread > 9 ? 9 : unread);
      if (unread > 9) snprintf(badge, sizeof(badge), "9+");
      int bx = gx + face + gap + textW + gap;
      int by = row.y + (row.h - 16) / 2;
      g.fillRoundRect(bx, by, badgeW, 16, 8, rgb(0xEF4444));
      text(g, badge, bx + badgeW / 2, by + 9, rgb(0xFFFFFF), &fonts::Font0, textdatum_t::middle_center);
    }
  }
  drawStatus(g, 202);
}

void drawCard(lgfx::LGFXBase &g, int y, int h, uint16_t accent) {
  g.fillRoundRect(30, y, 180, h, 16, rgb(0x12151C));
  g.drawRoundRect(30, y, 180, h, 16, accent);
  g.fillRoundRect(30, y, 180, 5, 2, accent);
}

void drawPopup(lgfx::LGFXBase &g, uint32_t now) {
  const Bot *b = botById(pop.botId);
  int botIdx = botIndex(pop.botId);
  g.fillScreen(rgb(0x07080d));
  g.drawCircle(kCx, kCy, 116, rgb(b->color));
  const int face = 96;
  const int ay = 32;
  const int acx = kCx;
  const int acy = ay + face / 2;
  float pulse = 0.5f + 0.5f * sinf(now / 160.0f);
  int ringMax = kRSafe - (acy > kCy ? acy - kCy : kCy - acy) - 4;
  int aboveName = 130 - acy;
  if (aboveName < ringMax) ringMax = aboveName;
  if (ringMax < face / 2) ringMax = face / 2;
  for (int i = 0; i < 3; i++) {
    int rad = 50 + i * 7 + (int)(pulse * (8 + i * 3));
    if (rad > ringMax) rad = ringMax;
    uint16_t ring = tone(b->color, i == 2);
    g.drawCircle(acx, acy, rad, ring);
  }
  drawAvatar(g, botIdx, acx - face / 2, ay, true);
  g.drawCircle(acx, acy, face / 2, rgb(b->color));
  g.drawCircle(acx, acy, face / 2 + 2, rgb(b->color));
  drawCenteredFit(g, b->name, 140, rgb(0xF8FAFC), &fonts::Font2);
  const char *greet = voiceGreeting();
  int greetY = 154;
  int greetW = chordWidth(greetY - 4, greetY + 4) - 8;
  if (greetW < 24) greetW = 24;
  wrap(g, greet, kCx - greetW / 2, greetY - 4, greetW, 1, rgb(0xE8EDF7), &fonts::Font0, 10);
  int n = voiceTotal();
  int start = chip - 1;
  if (start < 0) start = 0;
  if (n > 3 && start > n - 3) start = n - 3;
  if (start < 0) start = 0;
  int rows = n < 3 ? n : 3;
  int chosen = (chip % n + n) % n;
  for (int r = 0; r < rows; r++) {
    int idx = start + r;
    bool on = idx == chosen;
    bool primary = idx == 0 || (idx < pop.nopt ? false : idx - pop.nopt == 0);
    int y = voiceChipY(r);
    int h = 16;
    int w = chordWidth(y, y + h - 1) - 12;
    if (w > 150) w = 150;
    if (w < 48) continue;
    int x = kCx - w / 2;
    g.fillRoundRect(x, y, w, h, 8, on ? rgb(b->color) : rgb(0x1C2433));
    if (!on && primary) g.drawRoundRect(x, y, w, h, 8, rgb(b->color));
    g.setFont(&fonts::Font0);
    char lab[24];
    fitCopy(g, voiceLabelAt(idx), lab, (int)sizeof(lab), w - 10);
    text(g, lab, kCx, y + h / 2 + 1, on ? rgb(0x0B0D12) : rgb(0xE8EDF7), &fonts::Font0, textdatum_t::middle_center);
  }
}

void drawThread(lgfx::LGFXBase &g) {
  g.fillScreen(rgb(0x07080d));
  int nBots = config::enabledCount();
  if (nBots <= 0) {
    drawWheel(g, false);
    return;
  }
  if (slot >= nBots) slot = 0;
  const Bot &b = BOTS[config::enabledAt(slot)];
  g.drawCircle(kCx, kCy, 116, rgb(b.color));
  int botIdx = config::enabledAt(slot);
  constexpr int kHeaderTop = 26;
  constexpr int kFace = 36;
  int headerCap = 140;
  int ringCap = circleHalfWidth(kHeaderTop, 115) * 2;
  if (ringCap < headerCap) headerCap = ringCap;
  int textMax = headerCap - kFace - 6;
  if (textMax < 20) textMax = 20;
  g.setFont(&fonts::Font2);
  char nameBuf[40];
  fitCopy(g, b.name, nameBuf, (int)sizeof(nameBuf), textMax);
  int nameW = g.textWidth(nameBuf);
  g.setFont(&fonts::Font0);
  char roleBuf[32];
  fitCopy(g, b.role, roleBuf, (int)sizeof(roleBuf), textMax);
  int roleW = g.textWidth(roleBuf);
  int textW = nameW > roleW ? nameW : roleW;
  int groupW = kFace + 6 + textW;
  if (groupW > headerCap) groupW = headerCap;
  int left = kCx - groupW / 2;
  drawAvatar(g, botIdx, left, kHeaderTop, false);
  g.drawCircle(left + kFace / 2, kHeaderTop + kFace / 2, kFace / 2, rgb(b.color));
  int tx = left + kFace + 6;
  text(g, nameBuf, tx, kHeaderTop + 4, rgb(0xF8FAFC), &fonts::Font2, textdatum_t::top_left);
  text(g, roleBuf, tx, kHeaderTop + 22, rgb(b.color), &fonts::Font0, textdatum_t::top_left);
  int divW = 130;
  int divMax = circleHalfWidth(64) * 2 - 4;
  if (divW > divMax) divW = divMax;
  if (divW > 8) g.drawFastHLine(kCx - divW / 2, 64, divW, rgb(0x243044));

  int match[40];
  int m = 0;
  int total = net::msgCount();
  for (int i = 0; i < total && m < 40; i++) {
    const net::Msg *msg = net::msgAt(i);
    if (msg && !strcmp(msg->botId, b.id)) match[m++] = i;
  }
  int window = chipMode ? 2 : 3;
  int maxScroll = m > window ? m - window : 0;
  if (scroll < 0) scroll = 0;
  if (scroll > maxScroll) scroll = maxScroll;
  int start = m - window - scroll;
  if (start < 0) start = 0;
  if (m == 0) {
    drawCenteredFit(g, "No messages yet", 110, rgb(0x93A0B8), &fonts::Font2);
  }
  for (int row = 0; row < window && start + row < m; row++) {
    const net::Msg *msg = net::msgAt(match[start + row]);
    if (!msg) continue;
    bool mine = !msg->fromBot;
    int by = 70 + row * 36;
    int bh = 32;
    if (by + bh > 178) break;
    int bw = chordWidth(by, by + bh - 1) - 12;
    if (bw > 168) bw = 168;
    if (bw < 48) continue;
    int bx = kCx - bw / 2;
    uint16_t bg = mine ? rgb(0x1A2330) : rgb(0x141922);
    g.fillRoundRect(bx, by, bw, bh, 8, bg);
    g.fillRect(bx + 2, by + 6, 3, bh - 12, mine ? rgb(0x34D399) : rgb(b.color));
    int innerX = bx + 10;
    int innerW = bw - 18;
    const char *line = mine ? msg->text : (msg->title[0] ? msg->title : msg->body);
    const char *sub = mine || !msg->title[0] ? "" : msg->body;
    if (sub[0] && !strcmp(sub, line)) sub = "";
    if (sub[0]) {
      drawLeftFit(g, line, innerX, by + 3, innerW, rgb(0xF8FAFC), &fonts::Font0);
      drawLeftFit(g, sub, innerX, by + 16, innerW, rgb(0xC5CEDD), &fonts::Font0);
    } else {
      wrap(g, line, innerX, by + 3, innerW, 2, rgb(0xF8FAFC), &fonts::Font0, 14);
    }
  }

  if (chipMode) {
    int n = threadCount(b.id);
    int startChip = chip - 1;
    if (startChip < 0) startChip = 0;
    if (n > 3 && startChip > n - 3) startChip = n - 3;
    if (startChip < 0) startChip = 0;
    int rows = n < 3 ? n : 3;
    int chipH = 16;
    int pitch = 18;
    int y0 = 204 - chipH - (rows - 1) * pitch;
    if (y0 < 150) y0 = 150;
    for (int r = 0; r < rows; r++) {
      int idx = startChip + r;
      bool on = idx == ((chip % n + n) % n);
      int cy = y0 + r * pitch;
      int cw = chordWidth(cy, cy + chipH - 1) - 8;
      if (cw > 144) cw = 144;
      if (cw > 112 && cy + chipH >= 200) cw = 112;
      if (cw < 40) continue;
      int cx = kCx - cw / 2;
      g.fillRoundRect(cx, cy, cw, chipH, 8, on ? rgb(b.color) : rgb(0x1C2433));
      g.setFont(&fonts::Font0);
      char lab[24];
      fitCopy(g, threadLabel(b.id, idx), lab, (int)sizeof(lab), cw - 10);
      text(g, lab, kCx, cy + chipH / 2 + 1, on ? rgb(0x0B0D12) : rgb(0xE8EDF7), &fonts::Font0,
           textdatum_t::middle_center);
    }
  } else {
    const char *hint = "scroll · reply";
    g.setFont(&fonts::Font0);
    if (g.textWidth(hint) > 112) hint = "scroll - reply";
    int hy = 198;
    int maxW = chordWidth(hy - 4, hy + 4) - 4;
    if (maxW > 112) maxW = 112;
    char buf[24];
    fitCopy(g, hint, buf, (int)sizeof(buf), maxW);
    text(g, buf, kCx, hy, rgb(0x93A0B8), &fonts::Font0, textdatum_t::middle_center);
  }
}

void drawSetup(lgfx::LGFXBase &g) {
  g.fillScreen(rgb(0x07080d));
  g.drawCircle(kCx, kCy, 116, rgb(0xF59E0B));
  g.drawCircle(kCx, kCy, 108, rgb(0x1C2433));
  drawCenteredFit(g, "Grok-A-Dial", 46, rgb(0x38BDF8), &fonts::Font0);
  drawCenteredFit(g, "Wi-Fi Setup", 66, rgb(0xF8FAFC), &fonts::Font2);
  drawCenteredFit(g, "Join the network", 88, rgb(0x93A0B8), &fonts::Font0);
  int pillY = 100;
  int pillH = 28;
  int pillW = chordWidth(pillY, pillY + pillH - 1) - 16;
  if (pillW > 168) pillW = 168;
  int pillX = kCx - pillW / 2;
  g.fillRoundRect(pillX, pillY, pillW, pillH, 14, rgb(0x1C2433));
  g.setFont(&fonts::Font2);
  char ssid[28];
  fitCopy(g, web::AP_SSID, ssid, (int)sizeof(ssid), pillW - 16);
  text(g, ssid, kCx, pillY + pillH / 2 + 1, rgb(0xF59E0B), &fonts::Font2, textdatum_t::middle_center);
  drawCenteredFit(g, "Then open", 144, rgb(0x93A0B8), &fonts::Font0);
  drawCenteredFit(g, web::AP_IP, 164, rgb(0xF8FAFC), &fonts::Font4);
  drawCenteredFit(g, "Triple-click reopens", 190, rgb(0x64748B), &fonts::Font0);
}

void paintSquad(lgfx::LGFXBase &g, uint32_t now, int where) {
  int cluster = 0;
  int slot1 = 0;
  if (!proximity::badge(cluster, slot1)) return;
  char line[32];
  bool toast = where == 0 && proximity::toastText(now, line, sizeof(line));
  if (!toast) {
    if (where == 1) snprintf(line, sizeof(line), "%d/%d", slot1, cluster);
    else snprintf(line, sizeof(line), "SQUAD %d/%d", slot1, cluster);
  }
  int y = where == 0 ? 34 : 20;
  g.setFont(&fonts::Font0);
  int maxW = chordWidth(y - 4, y + 4) - 6;
  if (maxW < 12) maxW = 12;
  char fitted[32];
  fitCopy(g, line, fitted, (int)sizeof(fitted), maxW);
  text(g, fitted, kCx, y, rgb(0x34D399), &fonts::Font0, textdatum_t::middle_center);
  if (where != 0) return;
  char frac[8];
  snprintf(frac, sizeof(frac), "%d/%d", slot1, cluster);
  int fy = 202;
  int fright = kCx + circleHalfWidth(fy) - 8;
  text(g, frac, fright, fy, rgb(0x34D399), &fonts::Font0, textdatum_t::middle_right);
}

void publishLocal() {
  int n = config::enabledCount();
  if (n > 0 && slot >= n) slot = 0;
  uint8_t bot = 0;
  if (n > 0) bot = (uint8_t)config::enabledAt(slot);
  if (popup) {
    int idx = botIndex(pop.botId);
    if (idx >= 0) bot = (uint8_t)idx;
  }
  uint8_t flags = 0;
  if (screen == SCR_THREAD || replies) flags |= proximity::FLAG_BUSY;
  if (popup) flags |= proximity::FLAG_POPUP;
  uint16_t mask = 0;
  for (int i = 0; i < BOT_COUNT; i++) {
    if (net::unread(BOTS[i].id)) mask |= (uint16_t)(1u << i);
  }
  proximity::setLocal(bot, flags, mask);
}

void drawConnect(lgfx::LGFXBase &g, uint32_t now) {
  g.fillScreen(rgb(0x07080d));
  g.drawCircle(120, 120, 116, rgb(0x334155));
  drawCenteredFit(g, "Grok-A-Dial", 74, rgb(0x38BDF8), &fonts::Font2);
  drawCenteredFit(g, "Connecting", 104, rgb(0xF8FAFC), &fonts::Font4);
  drawCenteredFit(g, config::ssid(), 136, rgb(0x38BDF8), &fonts::Font2);
  int dots = (int)((now / 350) % 4);
  char buf[5];
  for (int i = 0; i < dots; i++) buf[i] = '.';
  buf[dots] = 0;
  text(g, buf, 120, 164, rgb(0x93A0B8), &fonts::Font2, textdatum_t::middle_center);
}

void drawConfirm(lgfx::LGFXBase &g) {
  g.fillCircle(120, 120, 36, rgb(0x052E1A));
  g.drawCircle(120, 120, 36, rgb(0x34D399));
  g.drawLine(104, 120, 114, 132, rgb(0x34D399));
  g.drawLine(105, 120, 115, 132, rgb(0x34D399));
  g.drawLine(114, 132, 138, 104, rgb(0x34D399));
  g.drawLine(115, 132, 139, 104, rgb(0x34D399));
  text(g, "Sent", 120, 168, rgb(0x34D399), &fonts::Font2, textdatum_t::middle_center);
}

bool trySprite(bool usePsram, uint8_t depth) {
  canvas.deleteSprite();
  canvas.setPsram(usePsram);
  canvas.setColorDepth(depth);
  void *buf = canvas.createSprite(SCREEN_W, SCREEN_H);
  if (!buf || canvas.getBuffer() == nullptr) {
    canvas.deleteSprite();
    return false;
  }
  return true;
}

void allocSprite() {
  spriteOk = false;
  // 240×240×2 = 115 KB fits in internal SRAM. PSRAM and 8-bit are fallbacks.
  if (trySprite(false, 16)) {
    Serial.println("sprite: internal 16-bit");
    spriteOk = true;
    return;
  }
  if (psramFound() && trySprite(true, 16)) {
    Serial.println("sprite: psram 16-bit");
    spriteOk = true;
    return;
  }
  if (trySprite(false, 8)) {
    Serial.println("sprite: internal 8-bit");
    spriteOk = true;
    return;
  }
  if (psramFound() && trySprite(true, 8)) {
    Serial.println("sprite: psram 8-bit");
    spriteOk = true;
    return;
  }
  Serial.println("sprite alloc failed; drawing on the panel");
}

void activate(const net::Popup &p) {
  pop = p;
  popup = true;
  replies = false;
  chip = 0;
  shownAt = millis();
  const Bot *b = botById(p.botId);
  if (p.urgent) leds::pulse(b->color, true);
  else leds::breathe(b->color);
}

}  // namespace

namespace ui {

void begin(LGFX &tft) {
  dsp = &tft;
  allocSprite();
  net::setPopupHandler(showPopup);
  screen = config::hasWifi() ? SCR_CONNECT : SCR_SETUP;
  input::setReversed(config::reversed());
}

void showPopup(const net::Popup &p) {
  int idx = botIndex(p.botId);
  if (idx >= 0 && !config::botEnabled(idx)) return;
  if (!proximity::acceptNotify(idx)) return;
  if (popup) {
    pending = p;
    hasPending = true;
    return;
  }
  activate(p);
}

void handle(const InputEvents &ev, uint32_t now) {
  (void)now;
  if (!ev.any()) return;
  if (ev.tripleClick) {
    web::startSetup();
    setupLocked = true;
    screen = SCR_SETUP;
    popup = false;
    replies = false;
    return;
  }
  if (popup) {
    if (ev.longPress) {
      dismissPopup();
      return;
    }
    if (ev.detents) {
      int nchoices = voiceTotal();
      chip = (chip + ev.detents) % nchoices;
      if (chip < 0) chip += nchoices;
    }
    if (ev.tap) {
      int hit = voiceHit(ev.x, ev.y);
      if (hit >= 0) {
        chip = hit;
        sendPopupChip();
      }
    } else if (ev.click) {
      sendPopupChip();
    }
    return;
  }
  if (screen == SCR_SETUP) {
    if (ev.longPress && net::wifiConnected()) {
      setupLocked = false;
      screen = SCR_WHEEL;
    }
    return;
  }
  if (screen == SCR_CONNECT) return;
  int n = config::enabledCount();
  if (screen == SCR_WHEEL) {
    if (n <= 0) return;
    if (ev.dragY) {
      dragAccum += ev.dragY;
      while (dragAccum <= -28) {
        dragAccum += 28;
        moveSlot(1);
      }
      while (dragAccum >= 28) {
        dragAccum -= 28;
        moveSlot(-1);
      }
    }
    if (ev.detents) moveSlot(ev.detents);
    if (ev.tap) {
      int band = partyHit(ev.x, ev.y, n);
      if (band == 1) openThread();
      else if (band == 0) moveSlot(-1);
      else if (band == 2) moveSlot(1);
    }
    if (ev.click) openThread();
    return;
  }
  if (screen == SCR_THREAD) {
    if (ev.longPress) {
      if (chipMode) chipMode = false;
      else screen = SCR_WHEEL;
      return;
    }
    if (ev.detents) {
      if (chipMode) {
        const Bot &b = BOTS[config::enabledAt(slot)];
        int c = threadCount(b.id);
        chip = (chip + ev.detents) % c;
        if (chip < 0) chip += c;
      } else {
        scroll += ev.detents;
      }
    }
    if (ev.click || ev.tap) {
      if (!chipMode) {
        chipMode = true;
        chip = 0;
      } else {
        sendThreadChip();
        chipMode = false;
      }
    }
  }
}

void render(uint32_t now) {
  if (!popup && screen == SCR_WHEEL) {
    int before = slot;
    int driven = proximity::drivenSlot(slot);
    if (driven >= 0) slot = driven;
    if (slot != before) proximity::poke();
  }
  publishLocal();
  int n = config::enabledCount();
  if (n > 0) {
    if (slot >= n) slot = 0;
    float target = (float)slot;
    float d = target - wheelPos;
    while (d > n / 2.0f) d -= n;
    while (d < -n / 2.0f) d += n;
    wheelPos += d * 0.32f;
    if (fabsf(d) < 0.02f) wheelPos = target;
  }

  if (screen == SCR_CONNECT && net::wifiConnected()) screen = SCR_WHEEL;
  if (screen == SCR_CONNECT && net::connectTimedOut()) {
    web::startSetup();
    screen = SCR_SETUP;
  }
  if (screen == SCR_SETUP && !setupLocked && net::wifiConnected() && config::hasWifi()) screen = SCR_WHEEL;

  if (confirmUntil && now >= confirmUntil) {
    confirmUntil = 0;
    if (confirmFromPopup) {
      popup = false;
      replies = false;
      screen = SCR_THREAD;
      chipMode = false;
      scroll = 0;
      confirmFromPopup = false;
      if (hasPending) {
        hasPending = false;
        activate(pending);
      }
    }
  }

  leds::setLevel((uint8_t)config::ledBrightness());
  leds::setQuiet(config::quietNow());
  if (!popup && n > 0) {
    float frac = wheelPos / n;
    frac -= floorf(frac);
    leds::sweep(BOTS[config::enabledAt(slot)].color, frac * NUM_LEDS);
  } else if (!popup) {
    leds::sweep(0x334155, 0);
  }

  lgfx::LGFXBase *out = nullptr;
  if (spriteOk && canvas.getBuffer()) out = &canvas;
  else if (dsp) out = dsp;
  if (out) {
    if (popup) drawPopup(*out, now);
    else if (screen == SCR_SETUP) drawSetup(*out);
    else if (screen == SCR_CONNECT) drawConnect(*out, now);
    else if (screen == SCR_THREAD) drawThread(*out);
    else drawWheel(*out, false);

    if (popup) paintSquad(*out, now, 2);
    else if (screen == SCR_THREAD) paintSquad(*out, now, 1);
    else if (screen == SCR_WHEEL) paintSquad(*out, now, 0);

    if (confirmUntil) drawConfirm(*out);
    // Sprite has no parent display. pushSprite(x, y) follows that null pointer.
    if (spriteOk && dsp && canvas.getBuffer()) canvas.pushSprite(dsp, 0, 0);
  }
  leds::loop(now);
}

void drawOta(int percent) {
  if (!dsp) return;
  if (percent < 0) percent = 0;
  if (percent > 100) percent = 100;
  dsp->fillScreen(rgb(0x07080d));
  dsp->setTextDatum(textdatum_t::middle_center);
  dsp->setFont(&fonts::Font4);
  dsp->setTextColor(rgb(0xF8FAFC));
  dsp->drawString("Updating", kCx, 92);
  int barY = 124;
  int barH = 14;
  int barW = chordWidth(barY, barY + barH - 1) - 16;
  if (barW > 160) barW = 160;
  if (barW < 40) barW = 40;
  int barX = kCx - barW / 2;
  dsp->fillRoundRect(barX, barY, barW, barH, 7, rgb(0x1C2433));
  int w = percent * barW / 100;
  if (w > 0) dsp->fillRoundRect(barX, barY, w, barH, 7, rgb(0x38BDF8));
  char buf[8];
  snprintf(buf, sizeof(buf), "%d%%", percent);
  dsp->setFont(&fonts::Font2);
  dsp->drawString(buf, kCx, 164);
}

LGFX_Sprite &frame() { return canvas; }

}  // namespace ui
