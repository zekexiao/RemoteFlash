#pragma once

#include <mutex>
#include <string>
#include <vector>

// Temporary-password lifecycle for the host. The temporary password has two
// expiration modes: after its first successful use, or when the local date
// changes. The date change remains a backstop in after-use mode too, and manual
// refresh always rotates immediately. The password and mode are persisted so a
// host restart does not invalidate passwords already handed out. With --password
// the lifecycle is overridden entirely: fixed value, no persistence, no rotation
// (standalone/testing use).
//
// The permanent password is different in kind: the user chooses it and it
// never rotates. The control center owns its persistence and passes it to the
// host at launch; this class only holds the current value.
class Passwords {
public:
    enum class TempPasswordMode {
        AfterUse,
        Daily,
    };

    struct Entry {
        std::string value;
        bool isTemp = false;
    };

    // Loads or creates the persisted temporary password. `fixed` (from
    // --password) overrides the lifecycle when non-empty.
    void init(const std::string& fixed);

    // Expiration policy. AfterUse expires on the first successful connection;
    // Daily allows reuse until the local date changes.
    void setTempPasswordMode(TempPasswordMode mode);
    TempPasswordMode tempPasswordMode() const;

    // Every password a client may connect with right now: the temporary one
    // plus the permanent one when set.
    std::vector<Entry> validPasswords() const;

    // Rotation. All return the new temporary password, or an empty string when the
    // fixed override, date check, or expiration mode means nothing changed.
    std::string rotateTemp();
    std::string rotateTempIfStale();
    // One-time-use semantics: rotates only in AfterUse mode, after a session
    // authenticated with the temporary password.
    std::string rotateTempAfterUse();

    void setPermanent(std::string password);

private:
    std::string path() const;
    void persistLocked() const;
    static std::string todayString();
    static std::string generateTemp();
    std::string rotateTempLocked();

    mutable std::mutex m_;
    std::string temp_;
    std::string permanent_;
    std::string createdDate_;  // local date YYYYMMDD
    TempPasswordMode tempPasswordMode_ = TempPasswordMode::AfterUse;
    bool fixed_ = false;
};
