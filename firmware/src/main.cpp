#include <Arduino.h>

#include "board.h"
#include "bootlogo.h"
#include "config.h"
#include "input.h"
#include "leds.h"
#include "net.h"
#include "proximity.h"
#include "ui.h"
#include "web.h"

LGFX tft;

static void showBootSplash() {
  // Draw on the panel itself. The UI sprite does not exist yet.
  tft.fillScreen(TFT_BLACK);
  if (!tft.drawJpg(BOOT_LOGO_JPG, BOOT_LOGO_JPG_LEN, 0, 0)) Serial.println("boot logo skipped");
  uint32_t start = millis();
  while (millis() - start < 1800) {
    float t = (millis() - start) / 1800.0f;
    if (t > 1) t = 1;
    leds::bootFrame(t);
    delay(16);
  }
}

static void debugConsole(InputEvents &ev) {
  static char line[32];
  static int len = 0;
  while (Serial.available()) {
    char ch = Serial.read();
    if (ch != '\n' && ch != '\r') {
      if (len < (int)sizeof(line) - 1) line[len++] = ch;
      continue;
    }
    line[len] = 0;
    if (!len) continue;
    len = 0;
    int a = 0, b = 0;
    switch (line[0]) {
      case 'r': ev.detents += line[1] ? atoi(line + 1) : 1; break;
      case 'l': ev.detents -= line[1] ? atoi(line + 1) : 1; break;
      case 'c': ev.click = true; break;
      case 'T': ev.tripleClick = true; break;
      case 'L': ev.longPress = true; break;
      case 't':
        if (sscanf(line + 1, "%d %d", &a, &b) == 2) {
          ev.tap = true;
          ev.x = a;
          ev.y = b;
        }
        break;
      case 's': {
        LGFX_Sprite &f = ui::frame();
        const uint8_t *p = (const uint8_t *)f.getBuffer();
        if (!p) {
          Serial.println("no sprite");
          break;
        }
        Serial.setTxTimeoutMs(500);
        Serial.printf("SHOT %d %d\n", f.width(), f.height());
        int bpp = f.getColorDepth() > 8 ? 2 : 1;
        size_t n = (size_t)f.width() * f.height() * (size_t)bpp;
        for (size_t off = 0; off < n; off += 1024) Serial.write(p + off, n - off > 1024 ? 1024 : n - off);
        Serial.flush();
        Serial.setTxTimeoutMs(0);
        break;
      }
      default: break;
    }
  }
}

void setup() {
  Serial.begin(115200);
  Serial.setTxTimeoutMs(0);
  delay(200);
  Serial.println("Grok-A-Dial boot");

  pinMode(PIN_POWER_LED, OUTPUT);
  digitalWrite(PIN_POWER_LED, LOW);
  pinMode(PIN_PWR_EN_1, OUTPUT);
  digitalWrite(PIN_PWR_EN_1, HIGH);
  pinMode(PIN_PWR_EN_2, OUTPUT);
  digitalWrite(PIN_PWR_EN_2, HIGH);

  config::begin();
  input::begin();
  leds::begin();

  tft.init();
  tft.setRotation(0);
  tft.fillScreen(TFT_BLACK);
  config::applyBacklight();
  showBootSplash();

  ui::begin(tft);
  net::begin();
  proximity::begin();
  web::begin();
  Serial.println("Grok-A-Dial ready");
}

void loop() {
  uint32_t now = millis();
  InputEvents ev = input::poll();
  debugConsole(ev);
  proximity::poll(now);
  net::loop(now);
  web::loop();
  ui::handle(ev, now);
  ui::render(now);
  proximity::beacon(now);
  delay(5);
}
