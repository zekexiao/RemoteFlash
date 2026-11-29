#include "passwords.h"

#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <fstream>

#include "remoteflash/crypto.h"

namespace {

constexpr size_t kTempLength = 6;

const char* tempPasswordModeName(Passwords::TempPasswordMode mode) {
    switch (mode) {
    case Passwords::TempPasswordMode::AfterUse:
        return "after-use";
    case Passwords::TempPasswordMode::Daily:
        return "daily";
    }
    return "after-use";
}

}  // namespace

std::string Passwords::path() const {
    const char* appdata = std::getenv("APPDATA");
    if (!appdata)
        return {};
    return std::string(appdata) + "\\remoteflash\\password.dat";
}

std::string Passwords::todayString() {
    std::time_t t = std::time(nullptr);
    std::tm tm{};
    localtime_s(&tm, &t);
    char out[16];
    std::snprintf(out, sizeof(out), "%04d%02d%02d", tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday);
    return out;
}

std::string Passwords::generateTemp() {
    // Unambiguous alphanumeric: no 0/o, 1/l/i lookalikes - these passwords get
    // read aloud and typed by hand. 31^6 is ~890M combinations, and the
    // rotation policy means each one is short-lived anyway.
    static constexpr char kAlphabet[] = "abcdefghjkmnpqrstuvwxyz23456789";
    std::string password(kTempLength, 'a');
    for (char& c : password)
        c = kAlphabet[remoteflash::cryptoRandomUniform(sizeof(kAlphabet) - 1)];
    return password;
}

void Passwords::init(const std::string& fixed) {
    std::lock_guard lk(m_);
    if (!fixed.empty()) {
        temp_ = fixed;
        fixed_ = true;
        return;
    }
    // File format: password, creation date, expiration mode. The mode line is
    // optional because pre-mode installs wrote only the first two. Anything
    // damaged or missing means a fresh one; losing one is a nuisance, never a
    // failure. Pre-rename installs stored it as pin.dat: read that once and
    // carry the password forward so handed-out passwords survive the upgrade.
    const std::string p = path();
    if (!p.empty()) {
        const std::string legacy = p.substr(0, p.find_last_of('\\') + 1) + "pin.dat";
        struct Stored {
            std::string password;
            std::string date;
            TempPasswordMode mode = TempPasswordMode::AfterUse;
        };
        const auto readStore = [&](const std::string& file, Stored& stored) {
            std::ifstream in(file);
            if (!in || !std::getline(in, stored.password) || !std::getline(in, stored.date) ||
                stored.password.size() != kTempLength ||
                stored.password.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789") != std::string::npos ||
                stored.date.empty())
                return false;
            std::string mode;
            if (!std::getline(in, mode) || mode.empty() || mode == "after-use")
                stored.mode = TempPasswordMode::AfterUse;
            else if (mode == "daily")
                stored.mode = TempPasswordMode::Daily;
            else
                return false;
            return true;
        };
        Stored stored;
        if (readStore(p, stored) || readStore(legacy, stored)) {
            temp_ = stored.password;
            createdDate_ = stored.date;
            tempPasswordMode_ = stored.mode;
            std::error_code ec;
            std::filesystem::remove(legacy, ec);
            persistLocked();
            return;
        }
    }
    temp_ = generateTemp();
    createdDate_ = todayString();
    persistLocked();
}

void Passwords::persistLocked() const {
    const std::string p = path();
    if (p.empty())
        return;
    if (const auto slash = p.find_last_of('\\'); slash != std::string::npos) {
        std::error_code ec;
        std::filesystem::create_directories(p.substr(0, slash), ec);
    }
    std::ofstream out(p, std::ios::trunc);
    if (out)
        out << temp_ << '\n' << createdDate_ << '\n' << tempPasswordModeName(tempPasswordMode_) << '\n';
}

void Passwords::setTempPasswordMode(TempPasswordMode mode) {
    std::lock_guard lk(m_);
    if (tempPasswordMode_ == mode)
        return;
    tempPasswordMode_ = mode;
    if (!fixed_)
        persistLocked();
}

Passwords::TempPasswordMode Passwords::tempPasswordMode() const {
    std::lock_guard lk(m_);
    return tempPasswordMode_;
}

std::vector<Passwords::Entry> Passwords::validPasswords() const {
    std::lock_guard lk(m_);
    std::vector<Entry> out;
    if (!temp_.empty())
        out.push_back({temp_, true});
    if (!permanent_.empty())
        out.push_back({permanent_, false});
    return out;
}

std::string Passwords::rotateTempLocked() {
    if (fixed_)
        return {};
    temp_ = generateTemp();
    createdDate_ = todayString();
    persistLocked();
    return temp_;
}

std::string Passwords::rotateTemp() {
    std::lock_guard lk(m_);
    return rotateTempLocked();
}

std::string Passwords::rotateTempIfStale() {
    std::lock_guard lk(m_);
    if (createdDate_ == todayString())
        return {};
    return rotateTempLocked();
}

std::string Passwords::rotateTempAfterUse() {
    std::lock_guard lk(m_);
    if (tempPasswordMode_ != TempPasswordMode::AfterUse)
        return {};
    return rotateTempLocked();
}

void Passwords::setPermanent(std::string password) {
    std::lock_guard lk(m_);
    permanent_ = std::move(password);
}
