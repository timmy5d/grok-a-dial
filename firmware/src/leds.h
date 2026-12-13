#pragma once
#include <stdint.h>

namespace leds {

void begin();
void bootFrame(float t);
void setLevel(uint8_t percent);
void setQuiet(bool on);
void sweep(uint32_t color, float pos);
void pulse(uint32_t color, bool fast);
void breathe(uint32_t color);
void flashOk();
void loop(uint32_t now);

}  // namespace leds
