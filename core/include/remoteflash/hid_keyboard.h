#pragma once

#include <cstdint>
#include <optional>

// USB HID usage page 0x07 (Keyboard/Keypad) <-> PC/AT scan set 1 mapping,
// shared verbatim by controlling endpoints (which translate their platform
// key codes to HID usages) and the Windows host injector (usage -> scan +
// extended bit). The wire protocol only ever carries HID page/usage, so no
// platform's quirks leak into the protocol.
//
// `ext` marks the E0 prefix (right-side modifiers, navigation cluster,
// numpad Enter/divide). Keys that need exotic sequences (Pause E1) are not
// covered and reported as unmapped.
namespace remoteflash {

inline constexpr uint16_t kHidPageKeyboard = 0x07;

struct HidScanMap {
    uint16_t usage;
    uint8_t scan;
    uint8_t ext;  // 0 or 0xE0
};

// clang-format off
inline constexpr HidScanMap kHidKeyboardMap[] = {
    // letters
    {0x04, 0x1E, 0}, {0x05, 0x30, 0}, {0x06, 0x2E, 0}, {0x07, 0x20, 0}, {0x08, 0x12, 0},
    {0x09, 0x21, 0}, {0x0A, 0x22, 0}, {0x0B, 0x23, 0}, {0x0C, 0x17, 0}, {0x0D, 0x24, 0},
    {0x0E, 0x25, 0}, {0x0F, 0x26, 0}, {0x10, 0x32, 0}, {0x11, 0x31, 0}, {0x12, 0x18, 0},
    {0x13, 0x19, 0}, {0x14, 0x10, 0}, {0x15, 0x13, 0}, {0x16, 0x1F, 0}, {0x17, 0x14, 0},
    {0x18, 0x16, 0}, {0x19, 0x2F, 0}, {0x1A, 0x11, 0}, {0x1B, 0x2D, 0}, {0x1C, 0x15, 0},
    {0x1D, 0x2C, 0},
    // digits 1..9,0
    {0x1E, 0x02, 0}, {0x1F, 0x03, 0}, {0x20, 0x04, 0}, {0x21, 0x05, 0}, {0x22, 0x06, 0},
    {0x23, 0x07, 0}, {0x24, 0x08, 0}, {0x25, 0x09, 0}, {0x26, 0x0A, 0}, {0x27, 0x0B, 0},
    // controls and punctuation
    {0x28, 0x1C, 0},  // Enter
    {0x29, 0x01, 0},  // Escape
    {0x2A, 0x0E, 0},  // Backspace
    {0x2B, 0x0F, 0},  // Tab
    {0x2C, 0x39, 0},  // Space
    {0x2D, 0x0C, 0},  // -
    {0x2E, 0x0D, 0},  // =
    {0x2F, 0x1A, 0},  // [
    {0x30, 0x1B, 0},  // ]
    {0x31, 0x2B, 0},  // backslash
    {0x32, 0x2B, 0},  // non-US # (aliases backslash scan; layout territory)
    {0x33, 0x27, 0},  // ;
    {0x34, 0x28, 0},  // '
    {0x35, 0x29, 0},  // `
    {0x36, 0x33, 0},  // ,
    {0x37, 0x34, 0},  // .
    {0x38, 0x35, 0},  // /
    {0x39, 0x3A, 0},  // Caps Lock
    // function keys
    {0x3A, 0x3B, 0}, {0x3B, 0x3C, 0}, {0x3C, 0x3D, 0}, {0x3D, 0x3E, 0}, {0x3E, 0x3F, 0},
    {0x3F, 0x40, 0}, {0x40, 0x41, 0}, {0x41, 0x42, 0}, {0x42, 0x43, 0}, {0x43, 0x44, 0},
    {0x44, 0x57, 0}, {0x45, 0x58, 0},
    // nav cluster
    {0x46, 0x37, 0xE0},  // PrintScreen
    {0x47, 0x46, 0},     // ScrollLock
    {0x49, 0x52, 0xE0},  // Insert
    {0x4A, 0x47, 0xE0},  // Home
    {0x4B, 0x49, 0xE0},  // PageUp
    {0x4C, 0x53, 0xE0},  // Delete
    {0x4D, 0x4F, 0xE0},  // End
    {0x4E, 0x51, 0xE0},  // PageDown
    {0x4F, 0x4D, 0xE0},  // Right
    {0x50, 0x4B, 0xE0},  // Left
    {0x51, 0x50, 0xE0},  // Down
    {0x52, 0x48, 0xE0},  // Up
    // keypad
    {0x53, 0x45, 0},     // NumLock
    {0x54, 0x35, 0xE0},  // KP /
    {0x55, 0x37, 0},     // KP *
    {0x56, 0x4A, 0},     // KP -
    {0x57, 0x4E, 0},     // KP +
    {0x58, 0x1C, 0xE0},  // KP Enter
    {0x59, 0x4F, 0}, {0x5A, 0x50, 0}, {0x5B, 0x51, 0},
    {0x5C, 0x4B, 0}, {0x5D, 0x4C, 0}, {0x5E, 0x4D, 0},
    {0x5F, 0x47, 0}, {0x60, 0x48, 0}, {0x61, 0x49, 0},
    {0x62, 0x52, 0}, {0x63, 0x53, 0},
    {0x64, 0x56, 0},     // non-US backslash \<>
    {0x65, 0x5D, 0xE0},  // Application menu
    // modifiers
    {0xE0, 0x1D, 0},     // Left Ctrl
    {0xE1, 0x2A, 0},     // Left Shift
    {0xE2, 0x38, 0},     // Left Alt
    {0xE3, 0x5B, 0xE0},  // Left GUI
    {0xE4, 0x1D, 0xE0},  // Right Ctrl
    {0xE5, 0x36, 0},     // Right Shift
    {0xE6, 0x38, 0xE0},  // Right Alt
    {0xE7, 0x5C, 0xE0},  // Right GUI
};
// clang-format on

inline std::optional<HidScanMap> hidUsageToScan(uint16_t usage) {
    for (const auto& m : kHidKeyboardMap)
        if (m.usage == usage)
            return m;
    return std::nullopt;
}

// Reverse direction for controlling endpoints: a PC scan code (with the E0
// extended marker) back to its HID usage. The non-US '#' alias (usage 0x32)
// never wins a reverse lookup (first match on scan 0x2B is backslash).
inline std::optional<uint16_t> hidScanToUsage(uint8_t scan, bool extended) {
    for (const auto& m : kHidKeyboardMap) {
        if (m.scan == scan && (m.ext != 0) == extended)
            return m.usage;
    }
    return std::nullopt;
}

// PC scan code set 1 (E0 marker in `extended`) <-> Linux evdev key code
// (input-event-codes.h). X11 keycodes are evdev + 8 on every current server.
// Plain set-1 codes equal evdev for the main block; the E0 forms do not.
struct EvdevScanMap {
    uint8_t scan;
    uint16_t evdev;
};

// clang-format off
inline constexpr EvdevScanMap kEvdevExtendedMap[] = {
    {0x1C, 96},   // KP Enter
    {0x1D, 97},   // Right Ctrl
    {0x35, 98},   // KP /
    {0x37, 99},   // PrintScreen (SysRq)
    {0x38, 100},  // Right Alt
    {0x47, 102},  // Home
    {0x48, 103},  // Up
    {0x49, 104},  // PageUp
    {0x4B, 105},  // Left
    {0x4D, 106},  // Right
    {0x4F, 107},  // End
    {0x50, 108},  // Down
    {0x51, 109},  // PageDown
    {0x52, 110},  // Insert
    {0x53, 111},  // Delete
    {0x5B, 125},  // Left GUI
    {0x5C, 126},  // Right GUI
    {0x5D, 127},  // Application menu
};
// clang-format on

// 0 when the scan code has no evdev equivalent.
inline uint16_t hidScanToEvdev(uint8_t scan, bool extended) {
    if (!extended)
        return scan >= 0x01 && scan <= 0x58 ? scan : 0;
    for (const auto& m : kEvdevExtendedMap)
        if (m.scan == scan)
            return m.evdev;
    return 0;
}

// Reverse of hidScanToEvdev, straight to the HID usage.
inline std::optional<uint16_t> evdevToHidUsage(uint16_t evdev) {
    if (evdev >= 0x01 && evdev <= 0x58)
        return hidScanToUsage(static_cast<uint8_t>(evdev), false);
    for (const auto& m : kEvdevExtendedMap)
        if (m.evdev == evdev)
            return hidScanToUsage(m.scan, true);
    return std::nullopt;
}

}  // namespace remoteflash
