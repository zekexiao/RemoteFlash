#include "elevation.h"

#include <QCoreApplication>
#include <QDir>

#include <string>
#include <utility>

#ifdef Q_OS_WIN
#include <windows.h>
#include <shellapi.h>
#endif

namespace remoteflash::elevation {

namespace {

std::function<void()> g_lockReleaser;

}  // namespace

bool isElevated() {
#ifdef Q_OS_WIN
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token))
        return false;
    TOKEN_ELEVATION elevation{};
    DWORD size = sizeof(elevation);
    const bool elevated =
        GetTokenInformation(token, TokenElevation, &elevation, sizeof(elevation), &size) &&
        elevation.TokenIsElevated != 0;
    CloseHandle(token);
    return elevated;
#else
    return true;
#endif
}

void setInstanceLockReleaser(std::function<void()> releaser) {
    g_lockReleaser = std::move(releaser);
}

void releaseInstanceLock() {
    if (!g_lockReleaser)
        return;
    auto releaser = std::move(g_lockReleaser);
    g_lockReleaser = nullptr;
    releaser();
}

bool relaunchElevated(const QStringList& arguments) {
#ifdef Q_OS_WIN
    const QString exe = QDir::toNativeSeparators(QCoreApplication::applicationFilePath());
    QString argLine;
    for (const QString& argument : arguments) {
        if (!argLine.isEmpty())
            argLine += QLatin1Char(' ');
        argLine += argument.contains(QLatin1Char(' '))
                       ? QStringLiteral("\"%1\"").arg(argument)
                       : argument;
    }
    const std::wstring exeW = exe.toStdWString();
    const std::wstring argsW = argLine.toStdWString();
    // ShellExecuteW waits for the consent UI; a cancelled prompt returns an
    // error code <= 32 instead of launching the process.
    const HINSTANCE result =
        ShellExecuteW(nullptr, L"runas", exeW.c_str(), argsW.empty() ? nullptr : argsW.c_str(), nullptr,
                      SW_SHOWNORMAL);
    return reinterpret_cast<INT_PTR>(result) > 32;
#else
    (void)arguments;
    return false;
#endif
}

}  // namespace remoteflash::elevation
