#include "leds.h"

#include <Adafruit_NeoPixel.h>
#include <Arduino.h>
#include <math.h>

#include "board.h"

namespace {

Adafruit_NeoPixel strip(NUM_LEDS, PIN_LEDS, NEO_GRB + NEO_KHZ800);

enum Mode : uint8_t { M_SWEEP, M_PULSE, M_BREATHE, M_FLASH };

Mode mode = M_SWEEP;
Mode back = M_SWEEP;
uint32_t color = 0x38BDF8;
float pos = 0;
bool fast = false;
bool quiet = false;
uint8_t level = 40;
uint32_t flashAt = 0;
uint32_t lastShow = 0;

uint32_t scale(uint32_t rgb, float f) {
  if (f < 0) f = 0;
  if (f > 1) f = 1;
  float user = level / 100.0f;
  if (quiet) user *= 0.22f;
  f *= user;
  uint8_t r = (uint8_t)(((rgb >> 16) & 255) * f);
  uint8_t g = (uint8_t)(((rgb >> 8) & 255) * f);
  uint8_t b = (uint8_t)((rgb & 255) * f);
  return strip.Color(r, g, b);
}

}  // namespace

namespace leds {

void begin() {
  strip.begin();
  strip.setBrightness(255);
  strip.clear();
  strip.show();
}

void bootFrame(float t) {
  if (t < 0) t = 0;
  if (t > 1) t = 1;
  const float base = fmodf(t * (NUM_LEDS * 2.0f), (float)NUM_LEDS);
  const int er = 0x34, eg = 0xD3, eb = 0x99;
  const int cr = 0x22, cg = 0xD3, cb = 0xEE;
  for (int i = 0; i < NUM_LEDS; i++) {
    float d = fabsf((float)i - base);
    if (d > NUM_LEDS / 2.0f) d = NUM_LEDS - d;
    float glow = d < 0.15f ? 1.0f : expf(-1.35f * d);
    if (glow < 0.08f) glow = 0.08f;
    float k = glow * 0.9f;
    uint8_t r = (uint8_t)((er + (int)((cr - er) * t)) * k);
    uint8_t g = (uint8_t)((eg + (int)((cg - eg) * t)) * k);
    uint8_t b = (uint8_t)((eb + (int)((cb - eb) * t)) * k);
    strip.setPixelColor(i, strip.Color(r, g, b));
  }
  strip.show();
}

void setLevel(uint8_t percent) { level = percent > 100 ? 100 : percent; }
void setQuiet(bool on) { quiet = on; }

void sweep(uint32_t c, float p) {
  if (mode == M_FLASH) {
    back = M_SWEEP;
    color = c;
    pos = p;
    return;
  }
  mode = M_SWEEP;
  back = M_SWEEP;
  color = c;
  pos = p;
}

void pulse(uint32_t c, bool isFast) {
  mode = M_PULSE;
  back = M_PULSE;
  color = c;
  fast = isFast;
}

void breathe(uint32_t c) {
  mode = M_BREATHE;
  back = M_BREATHE;
  color = c;
  fast = false;
}

void flashOk() {
  if (mode != M_FLASH) back = mode;
  mode = M_FLASH;
  flashAt = millis();
}

void loop(uint32_t now) {
  if (now - lastShow < 30) return;
  lastShow = now;
  if (mode == M_FLASH && now - flashAt > 420) mode = back;

  for (int i = 0; i < NUM_LEDS; i++) {
    float f = 0.12f;
    if (mode == M_FLASH) {
      f = 1.0f;
      strip.setPixelColor(i, scale(0xF8FAFC, f));
      continue;
    }
    if (mode == M_SWEEP) {
      float d = fabsf(i - pos);
      if (d > NUM_LEDS / 2.0f) d = NUM_LEDS - d;
      f = d < 0.35f ? 1.0f : d < 1.35f ? 0.42f : 0.10f;
    } else if (mode == M_PULSE) {
      float w = fast ? 70.0f : 220.0f;
      f = 0.25f + 0.75f * (0.5f + 0.5f * sinf(now / w));
    } else {
      f = 0.18f + 0.55f * (0.5f + 0.5f * sinf(now / 340.0f));
    }
    strip.setPixelColor(i, scale(color, f));
  }
  strip.show();
}

}  // namespace leds
