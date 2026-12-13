#pragma once
#include <Arduino.h>

struct InputEvents {
  int detents = 0;
  bool click = false;
  bool doubleClick = false;
  bool tripleClick = false;
  bool longPress = false;
  bool tap = false;
  bool dragging = false;
  int dragY = 0;
  bool holding = false;
  bool holdRelease = false;
  uint32_t holdMs = 0;
  int16_t x = 0, y = 0;

  bool any() const {
    return detents || click || doubleClick || tripleClick || longPress || tap || dragging || dragY || holding || holdRelease;
  }
};

constexpr uint32_t HOLD_MS = 700;

namespace input {
void begin();
InputEvents poll();
void setReversed(bool on);
bool active();
}  // namespace input
