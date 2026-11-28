#pragma once

#include <mutex>
#include <string>
#include <vector>

// Temporary-password lifecycle for the host. The temporary password rotates: after its
// first successful use, when the local date changes, or on explicit request.
// It is persisted so a host restart does not invalidate passwords already
// handed out. With --password the lifecycle is overridden entirely: fixed value, no
// persistence, no rotation (standalone/testing use).
//
// The permanent password is different in kind: the user chooses it and it
// never rotates. The control center owns its persistence and passes it to the
// host at launch; this class only holds the current value.
class Passwords {
public:
    struct Entry {
        std::string value;
        bool isTemp = false;
    };

    // Loads or creates the persisted temporary password. `fixed` (from
    // --password) overrides the lifecycle when non-empty.
    void init(const std::string& fixed);

    // Every password a client may connect with right now: the temporary one
    // plus the permanent one when set.
    std::vector<Entry> validPasswords() const;

    // Rotation. All return the new temporary password, or an empty string when nothing
    // changed (fixed override, or the date did not change for the daily check).
    std::string rotateTemp();
    std::string rotateTempIfStale();
    std::string rotateTempAfterUse();  // one-time-use semantics: a session authenticated with it

    void setPermanent(std::string password);

private:
    std::string path() const;
    void persistLocked() const;
    static std::string todayString();
    static std::string generateTemp();

    mutable std::mutex m_;
    std::string temp_;
    std::string permanent_;
    std::string createdDate_;  // local date YYYYMMDD
    bool fixed_ = false;
};
