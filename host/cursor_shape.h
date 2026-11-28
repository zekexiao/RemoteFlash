#pragma once

#include <windows.h>

#include <cstdint>

// Returns the remoteflash cursor-shape code for the given cursor handle,
// capturing pixels for custom cursors.
uint8_t systemCursorShape(HCURSOR cursor);
