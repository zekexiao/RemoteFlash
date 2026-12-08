#pragma once

#include <cstdint>
#include <string>

#include "input_inject.h"
#include "remoteflash/hid_keyboard.h"

namespace input_backend {

bool available();
void flush();
int keyCodeFor(const remoteflash::HidScanMap& key);
void keyEvent(int code, bool down);
void moveAbsolute(uint16_t x, uint16_t y, const remoteflash::media::DisplayBounds& mon);
void sendMouseButton(uint8_t button, bool down);
void wheel(int clicksX, int clicksY);
void typeUnicode(const std::string& utf8, bool keysHeld);
void editKey(uint8_t action);

}  // namespace input_backend
