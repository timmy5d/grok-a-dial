#pragma once

namespace web {

constexpr const char *AP_SSID = "Grok-A-Dial-Setup";
constexpr const char *AP_IP = "192.168.4.1";

void begin();
void loop();
void startSetup();
bool setupOn();

}  // namespace web
