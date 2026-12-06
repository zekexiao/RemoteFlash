#include "desktop.h"

// X11 has a single input desktop per display; there is nothing to follow.
bool followInputDesktop() {
    return true;
}

bool followInputDesktopNow() {
    return true;
}
