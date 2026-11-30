#pragma once

#include <filesystem>

namespace remoteflash::log {

// Process-wide logging on top of spdlog. init() installs two sinks: a console
// sink that prints the bare message (the host's stdout is a machine-readable
// protocol parsed by the control center, so it must stay byte-identical to the
// old printf output) and a daily rotating file sink in dir(). Files older than
// seven days are pruned at startup and then once an hour. Logging before
// init() still reaches the console, just without a file copy - this keeps the
// unit tests readable without any setup. dirOverride moves the file sink (and
// pruning) elsewhere, which service mode uses to log into ProgramData.
void init(const char* appName, const std::filesystem::path& dirOverride = {});
void shutdown();

// printf-style. A trailing newline in the format string is fine and stripped
// internally; the sinks terminate each record themselves.
void debug(const char* fmt, ...);
void info(const char* fmt, ...);
void warn(const char* fmt, ...);
void error(const char* fmt, ...);

// Console-only machine/status channel. Neither function touches the file sink;
// event lines are the control-center protocol, consoleOnly is for secrets.
inline constexpr const char* kEventPrefix = "@event ";
void consoleOnly(const char* fmt, ...);
void event(const char* name, const char* value = nullptr);

// %APPDATA%/remoteflash/logs on Windows, $XDG_CONFIG_HOME/remoteflash/logs
// (or ~/.config) elsewhere.
std::filesystem::path dir();

// Deletes every log file in dir(). Files currently held open by a running
// process cannot be removed on Windows; the calling process drops and
// recreates its own file sink first so at least its own history always goes.
// Returns the number of files that could not be deleted.
int clearAll();

}  // namespace remoteflash::log
