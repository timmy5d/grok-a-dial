#pragma once
#include <stdint.h>

#include "board.h"
#include "input.h"
#include "net.h"

namespace ui {

void begin(LGFX &tft);
void showPopup(const net::Popup &popup);
void handle(const InputEvents &ev, uint32_t now);
void render(uint32_t now);
void drawOta(int percent);
LGFX_Sprite &frame();

}  // namespace ui
