#pragma once

#include <mutex>
#include <string>
#include <vector>

// Temporary-password lifecycle for the host. The temp PIN rotates: after its
// first successful use, when the local date changes, or on explicit request.
// It is persisted so a host restart does not invalidate PINs already handed
// out. With --pin the lifecycle is overridden entirely: fixed value, no
// persistence, no rotation (standalone/testing use).
//
// The permanent password is different in kind: the user chooses it and it
// never rotates. The control center owns its persistence and passes it to the
// host at launch; this class only holds the current value.
class Passwords {
public:
    struct Pin {
        std::string value;
        bool isTemp = false;
    };

    // Loads or creates the persisted temp PIN. `fixedPin` (from --pin)
    // overrides the lifecycle when non-empty.
    void init(const std::string& fixedPin);

    // Every PIN a client may connect with right now: the temp PIN plus the
    // permanent password when one is set.
    std::vector<Pin> validPins() const;

    // Rotation. All return the new temp PIN, or an empty string when nothing
    // changed (fixed override, or the date did not change for the daily check).
    std::string rotateTemp();
    std::string rotateTempIfStale();
    std::string rotateTempAfterUse();  // one-time-use semantics: a session authenticated with it

    void setPermanentPin(std::string pin);

private:
    std::string path() const;
    void persistLocked() const;
    static std::string todayString();
    static std::string generatePin();

    mutable std::mutex m_;
    std::string temp_;
    std::string permanent_;
    std::string createdDate_;  // local date YYYYMMDD
    bool fixed_ = false;
};
