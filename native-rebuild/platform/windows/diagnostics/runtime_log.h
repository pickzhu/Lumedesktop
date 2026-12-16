#pragma once
#include <windows.h>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>

// Lume's own runtime log, kept so a user's diagnostic report carries what
// happened before a problem instead of a description of it. One line per
// event, local time and thread id first; never credentials, tokens or URLs
// with query strings. Thread safe; every call is best effort and silent.
//
// Files live next to the crash dumps. lume.log is today's file; when the day
// changes or it passes 4 MiB it is renamed to lume-YYYYMMDD[-HHMMSS].log, so a
// week of history stays readable from the settings page and nothing older than
// a week (or past the total budget) is kept.
namespace lume::platform::windows::diag {
// Verbosity threshold, highest first. Off silences the file as well.
enum class Level { Off = 0, Error = 1, Warn = 2, Info = 3, Debug = 4 };
// Opens <directory>\lume.log and keeps crash dumps in <directory>\crashes.
// Before this call Log() only drops lines.
void Initialize(const std::filesystem::path& directory);
std::filesystem::path Directory();
// "" or an unknown name keeps Info; only the settings page and the start-up
// restore use SetLevel.
Level ParseLevel(std::string_view name);
std::string LevelName(Level level);
void SetLevel(Level level);
Level Threshold();
void LogLevel(Level level, std::string_view module, std::string_view message);
void Log(std::string_view module, std::string_view message);
// Answers one "log" scoped page request from the settings page with the newest
// records first; empty when the message is not a log request.
std::optional<std::wstring> HandleLogPage(std::wstring_view message);
// Writes a minidump of LumeShell on an unhandled exception, std::terminate,
// a pure virtual call or an invalid CRT parameter (newest three, each at most
// 16 MiB, retained; larger dumps discarded) and logs
// the exception code and address.
void InstallCrashHandler();
// Probes the UI thread through `window` every five seconds; after fifteen
// seconds without an answer it logs the hang and writes one dump of where
// every thread is (at most two per run). Once per process.
void StartHangWatch(HWND window);
// "0xC0000005 (access violation)" style text for a process exit code.
std::string ExitCodeText(unsigned long code);
}  // namespace lume::platform::windows::diag
