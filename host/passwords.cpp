#include "passwords.h"

#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <fstream>

#include "remoteflash/crypto.h"

namespace {

constexpr size_t kTempLength = 6;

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
    // File format: two lines, the password and the creation date. Anything
    // damaged or missing means a fresh one; losing one is a nuisance, never a
    // failure. Pre-rename installs stored it as pin.dat: read that once and
    // carry the password forward so handed-out passwords survive the upgrade.
    const std::string p = path();
    if (!p.empty()) {
        const std::string legacy = p.substr(0, p.find_last_of('\\') + 1) + "pin.dat";
        std::string password, date;
        const auto readStore = [&](const std::string& file) {
            std::ifstream in(file);
            return in && std::getline(in, password) && std::getline(in, date) &&
                   password.size() == kTempLength &&
                   password.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789") == std::string::npos &&
                   !date.empty();
        };
        if (readStore(p) || readStore(legacy)) {
            temp_ = password;
            createdDate_ = date;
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
        out << temp_ << '\n' << createdDate_ << '\n';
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

std::string Passwords::rotateTemp() {
    std::lock_guard lk(m_);
    if (fixed_)
        return {};
    temp_ = generateTemp();
    createdDate_ = todayString();
    persistLocked();
    return temp_;
}

std::string Passwords::rotateTempIfStale() {
    std::lock_guard lk(m_);
    if (fixed_ || createdDate_ == todayString())
        return {};
    temp_ = generateTemp();
    createdDate_ = todayString();
    persistLocked();
    return temp_;
}

std::string Passwords::rotateTempAfterUse() {
    // Same as rotateTemp; it exists as a separate name so the call site reads
    // as the policy it implements, and so a future grace period touches one
    // function instead of the call sites.
    return rotateTemp();
}

void Passwords::setPermanent(std::string password) {
    std::lock_guard lk(m_);
    permanent_ = std::move(password);
}
