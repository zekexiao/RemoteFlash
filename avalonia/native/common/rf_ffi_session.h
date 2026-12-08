#pragma once

// Glue between the shared desktop rf_* implementation (rf_ffi_common.cpp)
// and the platform file that owns the session handles and video pipeline.

namespace remoteflash {
class StreamClient;
}

// The session client behind an rf_create handle, or null for an unknown one.
// Implemented by the platform file (rf_ffi_win.cpp, rf_ffi_linux.cpp).
remoteflash::StreamClient* rfClient(void* h);
