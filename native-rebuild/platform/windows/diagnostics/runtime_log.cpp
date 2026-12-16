#include "platform/windows/diagnostics/runtime_log.h"
#include "vendor/nlohmann/json.hpp"
#include <windows.h>
#include <dbghelp.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <cwctype>
#include <eh.h>
#include <exception>
#include <thread>
#include <cstdio>
#include <mutex>
#include <system_error>
#include <vector>

namespace lume::platform::windows::diag {
namespace {
constexpr ULONGLONG MaxLogBytes = 4ull << 20;
constexpr ULONGLONG MaxTotalLogBytes = 96ull << 20;
constexpr int RetentionDays = 7;
constexpr std::size_t MaxLineBytes = 2048;
constexpr std::size_t MaxPageRecords = 200;
constexpr std::size_t KeptDumps = 3;
constexpr std::uintmax_t MaxDumpBytes = 16ull << 20;

std::mutex& Lock() { static std::mutex lock; return lock; }
std::filesystem::path& Root() { static std::filesystem::path root; return root; }
std::atomic<int>& ThresholdValue() { static std::atomic<int> value{static_cast<int>(Level::Info)}; return value; }
ULONGLONG& LastCheckAt() { static ULONGLONG value = 0; return value; }
ULONGLONG& LastPruneAt() { static ULONGLONG value = 0; return value; }

char LetterOf(std::string_view level) {
    if (level == "error") return 'E';
    if (level == "warn") return 'W';
    if (level == "debug") return 'D';
    return 'I';
}

std::string Stamp() {
    SYSTEMTIME now{};
    GetLocalTime(&now);
    char text[64]{};
    std::snprintf(text, sizeof(text), "%04u-%02u-%02u %02u:%02u:%02u.%03u [%5lu] ", now.wYear, now.wMonth, now.wDay,
                  now.wHour, now.wMinute, now.wSecond, now.wMilliseconds, GetCurrentThreadId());
    return text;
}

std::wstring DateSuffix(const SYSTEMTIME& time, bool withClock) {
    wchar_t text[32]{};
    if (withClock)
        swprintf_s(text, L"%04u%02u%02u-%02u%02u%02u", time.wYear, time.wMonth, time.wDay, time.wHour, time.wMinute,
                   time.wSecond);
    else
        swprintf_s(text, L"%04u%02u%02u", time.wYear, time.wMonth, time.wDay);
    return text;
}

bool IsHistoryName(const std::wstring& name) {
    std::wstring lower;
    lower.reserve(name.size());
    for (const auto c : name) lower.push_back(static_cast<wchar_t>(towlower(c)));
    if (lower == L"lume.1.log") return true;
    return lower.size() > 9 && lower.rfind(L"lume-", 0) == 0 && lower.compare(lower.size() - 4, 4, L".log") == 0;
}

// Renames the current file out of the way; the page never shows a half file.
void RotateLocked(const std::filesystem::path& root, const std::filesystem::path& file, const SYSTEMTIME& time,
                  bool withClock) {
    std::error_code error;
    auto target = root / (L"lume-" + DateSuffix(time, withClock) + L".log");
    for (int index = 2; index < 100 && std::filesystem::exists(target, error); ++index)
        target = root / (L"lume-" + DateSuffix(time, withClock) + L"-" + std::to_wstring(index) + L".log");
    std::error_code moveError;
    if (!MoveFileExW(file.c_str(), target.c_str(), 0)) std::filesystem::rename(file, target, moveError);
}

// Anything older than a week, or past the total budget, is dropped silently.
void PruneLocked(const std::filesystem::path& root) {
    const auto now = GetTickCount64();
    auto& last = LastPruneAt();
    if (last && now > last && now - last < 300000) return;
    last = now;
    std::error_code error;
    struct Entry {
        std::filesystem::path path;
        std::filesystem::file_time_type time;
        std::uintmax_t size = 0;
    };
    std::vector<Entry> history;
    for (const auto& item : std::filesystem::directory_iterator(root, error)) {
        if (item.is_symlink(error) || !item.is_regular_file(error)) continue;
        if (!IsHistoryName(item.path().filename().wstring())) continue;
        Entry entry{item.path(), item.last_write_time(error), item.file_size(error)};
        if (error) continue;
        history.push_back(std::move(entry));
    }
    const auto cutoff = std::filesystem::file_time_type::clock::now() - std::chrono::hours(24 * RetentionDays);
    for (auto it = history.begin(); it != history.end();) {
        if (it->time < cutoff) {
            std::error_code ignored;
            std::filesystem::remove(it->path, ignored);
            it = history.erase(it);
        } else {
            ++it;
        }
    }
    std::sort(history.begin(), history.end(), [](const auto& a, const auto& b) { return a.time < b.time; });
    std::uintmax_t total = 0;
    for (const auto& entry : history) total += entry.size;
    for (const auto& entry : history) {
        if (total <= MaxTotalLogBytes) break;
        std::error_code ignored;
        std::filesystem::remove(entry.path, ignored);
        total -= entry.size;
    }
}

// Called with Lock(): keeps today's file a manageable size and bounded in age.
void MaintainLocked(const std::filesystem::path& root, const std::filesystem::path& file) {
    const auto now = GetTickCount64();
    auto& last = LastCheckAt();
    const bool due = !last || now < last || now - last >= 10000;
    if (due) {
        WIN32_FILE_ATTRIBUTE_DATA info{};
        SYSTEMTIME today{};
        GetLocalTime(&today);
        if (GetFileAttributesExW(file.c_str(), GetFileExInfoStandard, &info)) {
            FILETIME local{};
            SYSTEMTIME written{};
            if (FileTimeToLocalFileTime(&info.ftLastWriteTime, &local) && FileTimeToSystemTime(&local, &written)) {
                const auto size = (static_cast<ULONGLONG>(info.nFileSizeHigh) << 32) | info.nFileSizeLow;
                const bool newDay = written.wYear != today.wYear || written.wMonth != today.wMonth ||
                                    written.wDay != today.wDay;
                if (newDay) RotateLocked(root, file, written, false);
                else if (size >= MaxLogBytes) RotateLocked(root, file, today, true);
            }
        }
        LastCheckAt() = GetTickCount64();
    }
    PruneLocked(root);
}

void AppendLocked(const std::string& line) {
    const auto& root = Root();
    if (root.empty()) return;
    const auto file = root / L"lume.log";
    MaintainLocked(root, file);
    const auto handle = CreateFileW(file.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                    nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (handle == INVALID_HANDLE_VALUE) return;
    DWORD written = 0;
    WriteFile(handle, line.data(), static_cast<DWORD>(line.size()), &written, nullptr);
    CloseHandle(handle);
}

std::wstring DumpName(const wchar_t* kind) {
    SYSTEMTIME now{};
    GetLocalTime(&now);
    wchar_t name[96]{};
    swprintf_s(name, L"LumeShell-%ls-%04u%02u%02u-%02u%02u%02u-%lu.dmp", kind, now.wYear, now.wMonth, now.wDay, now.wHour,
               now.wMinute, now.wSecond, GetCurrentProcessId());
    return name;
}

void PruneDumps(const std::filesystem::path& folder) {
    std::error_code error;
    std::vector<std::filesystem::directory_entry> dumps;
    for (const auto& entry : std::filesystem::directory_iterator(folder, error)) {
        if (!entry.is_regular_file(error) || entry.is_symlink(error) ||
            entry.path().filename().wstring().rfind(L"LumeShell-", 0) != 0 || entry.path().extension() != L".dmp") continue;
        const auto bytes = entry.file_size(error);
        if (!error && bytes > MaxDumpBytes) { std::filesystem::remove(entry.path(), error); continue; }
        if (!error) dumps.push_back(entry);
    }
    std::sort(dumps.begin(), dumps.end(), [](const auto& a, const auto& b) {
        std::error_code ignored;
        return a.last_write_time(ignored) > b.last_write_time(ignored);
    });
    for (std::size_t i = KeptDumps; i < dumps.size(); ++i) std::filesystem::remove(dumps[i].path(), error);
}

// The crash may have happened while the lock was held: never wait for it here.
void CrashLog(const std::string& message) {
    std::string line = Stamp() + "E crash: " + message + "\r\n";
    std::unique_lock<std::mutex> lock(Lock(), std::try_to_lock);
    AppendLocked(line);
}

// Every thread's stack, plus the faulting context when there is one. Bounded:
// no full memory, newest KeptDumps files kept.
void WriteDump(EXCEPTION_POINTERS* exception, const wchar_t* kind) {
    const auto root = Root();
    if (root.empty()) return;
    const auto folder = root / L"crashes";
    std::error_code error;
    std::filesystem::create_directories(folder, error);
    const auto path = folder / DumpName(kind);
    const auto file = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file != INVALID_HANDLE_VALUE) {
        MINIDUMP_EXCEPTION_INFORMATION info{GetCurrentThreadId(), exception, FALSE};
        const auto type = static_cast<MINIDUMP_TYPE>(MiniDumpWithThreadInfo | MiniDumpWithIndirectlyReferencedMemory |
                                                     MiniDumpScanMemory | MiniDumpWithUnloadedModules);
        const bool written = MiniDumpWriteDump(GetCurrentProcess(), GetCurrentProcessId(), file, type,
                                               exception ? &info : nullptr, nullptr, nullptr) != FALSE;
        CloseHandle(file);
        std::error_code sizeError;
        const auto bytes = std::filesystem::file_size(path, sizeError);
        if (!written || sizeError || bytes > MaxDumpBytes) DeleteFileW(path.c_str());
        else CrashLog("minidump written: " + path.filename().u8string());
    }
    PruneDumps(folder);
}

// Exits that skip the unhandled-exception filter: record them the same way.
[[noreturn]] void FatalExit(const char* reason) {
    static volatile LONG entered = 0;
    if (!InterlockedExchange(&entered, 1)) {
        CrashLog(std::string("LumeShell aborted: ") + reason);
        WriteDump(nullptr, L"abort");
    }
    TerminateProcess(GetCurrentProcess(), 3);
    std::abort();
}
void OnTerminate() { FatalExit("std::terminate (unhandled C++ exception)"); }
void OnPureCall() { FatalExit("pure virtual call"); }
void OnInvalidParameter(const wchar_t*, const wchar_t*, const wchar_t*, unsigned, uintptr_t) {
    FatalExit("invalid CRT parameter");
}

LONG WINAPI CrashFilter(EXCEPTION_POINTERS* exception) {
    static volatile LONG entered = 0;
    if (InterlockedExchange(&entered, 1)) return EXCEPTION_CONTINUE_SEARCH;
    const auto code = exception && exception->ExceptionRecord ? exception->ExceptionRecord->ExceptionCode : 0;
    const auto address = exception && exception->ExceptionRecord ? exception->ExceptionRecord->ExceptionAddress : nullptr;
    HMODULE module = nullptr;
    wchar_t moduleName[MAX_PATH]{};
    if (address && GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                      static_cast<LPCWSTR>(address), &module))
        GetModuleFileNameW(module, moduleName, MAX_PATH);
    char line[640]{};
    std::snprintf(line, sizeof(line), "LumeShell crashed: %s at %p in %ls (+0x%llx)", ExitCodeText(code).c_str(), address,
                  moduleName[0] ? std::filesystem::path(moduleName).filename().c_str() : L"?",
                  module ? static_cast<unsigned long long>(static_cast<const char*>(address) - reinterpret_cast<const char*>(module)) : 0ull);
    CrashLog(line);
    WriteDump(exception, L"crash");
    // Windows Error Reporting still records the crash in the event log.
    return EXCEPTION_CONTINUE_SEARCH;
}

struct Record {
    std::string time, level, module, text;
};

struct LogFile {
    std::filesystem::path path;
    std::wstring name;
    std::uint64_t size = 0;
    std::filesystem::file_time_type time{};
};

// Newest first: today's file, then the dated history, then the legacy rotation.
std::vector<LogFile> ListLogFiles() {
    std::vector<LogFile> files;
    const auto root = Root();
    if (root.empty()) return files;
    std::error_code error;
    const auto current = root / L"lume.log";
    if (const auto size = std::filesystem::file_size(current, error); !error)
        files.push_back({current, L"lume.log", size, {}});
    std::vector<LogFile> history;
    for (const auto& item : std::filesystem::directory_iterator(root, error)) {
        if (item.is_symlink(error) || !item.is_regular_file(error)) continue;
        const auto name = item.path().filename().wstring();
        if (!IsHistoryName(name) || name == L"lume.1.log") continue;
        LogFile file{item.path(), name, item.file_size(error), item.last_write_time(error)};
        if (error) continue;
        history.push_back(std::move(file));
    }
    std::sort(history.begin(), history.end(), [](const auto& a, const auto& b) { return a.time > b.time; });
    files.insert(files.end(), history.begin(), history.end());
    const auto legacy = root / L"lume.1.log";
    if (const auto size = std::filesystem::file_size(legacy, error); !error)
        files.push_back({legacy, L"lume.1.log", size, {}});
    return files;
}

// Whole lines only: the window may start mid line, so the probe trims to the
// first newline instead of pretending a fragment is a record.
bool ReadLines(const std::filesystem::path& path, std::uint64_t from, std::uint64_t end,
               std::vector<std::pair<std::uint64_t, std::string>>& lines) {
    if (end <= from) return true;
    const auto handle = CreateFileW(path.c_str(), GENERIC_READ,
                                    FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                                    FILE_ATTRIBUTE_NORMAL, nullptr);
    if (handle == INVALID_HANDLE_VALUE) return false;
    const std::uint64_t probe = from > 4096 ? from - 4096 : 0;
    std::string bytes(static_cast<std::size_t>(end - probe), '\0');
    LARGE_INTEGER at{};
    at.QuadPart = static_cast<LONGLONG>(probe);
    bool ok = SetFilePointerEx(handle, at, nullptr, FILE_BEGIN) != FALSE;
    DWORD read = 0;
    if (ok) ok = ReadFile(handle, bytes.data(), static_cast<DWORD>(bytes.size()), &read, nullptr) != FALSE;
    CloseHandle(handle);
    if (!ok) return false;
    bytes.resize(read);
    std::size_t index = 0;
    if (probe < from) {
        const auto newline = bytes.find('\n');
        if (newline == std::string::npos) return true;
        index = newline + 1;
    }
    while (index < bytes.size()) {
        const auto newline = bytes.find('\n', index);
        const auto stop = newline == std::string::npos ? bytes.size() : newline;
        std::size_t length = stop - index;
        if (length && bytes[index + length - 1] == '\r') --length;
        if (length) lines.emplace_back(probe + index, bytes.substr(index, length));
        if (newline == std::string::npos) break;
        index = newline + 1;
    }
    return true;
}

bool ParseRecord(const std::string& line, Record& record) {
    if (line.size() < 25) return false;
    record.time = line.substr(0, 23);
    std::string rest = line.substr(23);
    const auto bracket = rest.find(']');
    if (bracket == std::string::npos) return false;
    rest.erase(0, bracket + 1);
    const auto start = rest.find_first_not_of(' ');
    rest = start == std::string::npos ? std::string{} : rest.substr(start);
    // Lines written before levels existed carry no letter and are Info.
    char letter = 'I';
    if (rest.size() >= 2 && rest[1] == ' ' &&
        (rest[0] == 'E' || rest[0] == 'W' || rest[0] == 'I' || rest[0] == 'D')) {
        letter = rest[0];
        rest.erase(0, 2);
    }
    const auto colon = rest.find(": ");
    if (colon == std::string::npos) {
        record.text = std::move(rest);
    } else {
        record.module = rest.substr(0, colon);
        record.text = rest.substr(colon + 2);
    }
    record.level = letter == 'E' ? "error" : letter == 'W' ? "warn" : letter == 'D' ? "debug" : "info";
    return true;
}

int RankOf(std::string_view level) {
    if (level == "error") return 1;
    if (level == "warn") return 2;
    if (level == "debug") return 4;
    return 3;
}

// Newest first, at most `need` matches, growing the window until the file start
// so a page of a quiet log still reaches back far enough. `maxRank` is the least
// severe level shown (error = 1 … debug = 4).
void TakeFromFile(const LogFile& file, std::uint64_t end, std::size_t need, int maxRank, std::string_view module,
                  std::vector<std::pair<std::uint64_t, Record>>& taken) {
    std::uint64_t window = 64 * 1024;
    for (;;) {
        const std::uint64_t from = end > window ? end - window : 0;
        std::vector<std::pair<std::uint64_t, std::string>> lines;
        if (!ReadLines(file.path, from, end, lines)) { taken.clear(); return; }
        taken.clear();
        for (auto it = lines.rbegin(); it != lines.rend() && taken.size() < need; ++it) {
            Record record;
            if (!ParseRecord(it->second, record)) continue;
            if (!module.empty() && record.module != module) continue;
            if (RankOf(record.level) > maxRank) continue;
            taken.emplace_back(it->first, std::move(record));
        }
        if (taken.size() >= need || from == 0) return;
        window *= 4;
    }
}

std::wstring Widen(const std::string& text) {
    if (text.empty()) return {};
    const int size = MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0);
    if (size <= 0) return {};
    std::wstring wide(static_cast<std::size_t>(size), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), wide.data(), size);
    return wide;
}
}  // namespace

Level ParseLevel(std::string_view name) {
    if (name == "off") return Level::Off;
    if (name == "error") return Level::Error;
    if (name == "warn") return Level::Warn;
    if (name == "debug") return Level::Debug;
    return Level::Info;
}

std::string LevelName(Level level) {
    switch (level) {
    case Level::Off: return "off";
    case Level::Error: return "error";
    case Level::Warn: return "warn";
    case Level::Debug: return "debug";
    default: return "info";
    }
}

void SetLevel(Level level) { ThresholdValue().store(static_cast<int>(level)); }
Level Threshold() { return static_cast<Level>(ThresholdValue().load()); }

void Initialize(const std::filesystem::path& directory) {
    std::error_code error;
    std::filesystem::create_directories(directory, error);
    try { PruneDumps(directory / L"crashes"); } catch (...) {}
    std::lock_guard<std::mutex> lock(Lock());
    Root() = directory;
    PruneLocked(directory);
    // The material DLL has its own CRT and cannot call the shell logger. Share
    // only a Unicode output path; detailed timing remains explicitly opt-in.
    const auto materialLog=directory/L"material.log";
    SetEnvironmentVariableW(L"LUME_MATERIAL_DIAGNOSTIC_LOG",materialLog.c_str());
}

std::filesystem::path Directory() {
    std::lock_guard<std::mutex> lock(Lock());
    return Root();
}

void LogLevel(Level level, std::string_view module, std::string_view message) {
    try {
        // The threshold is checked before building the line: Debug stays free
        // for call sites that log often.
        if (static_cast<int>(level) > ThresholdValue().load()) return;
        std::string line = Stamp();
        line.push_back(LetterOf(LevelName(level)));
        line.push_back(' ');
        line.append(module.substr(0, 24));
        line.append(": ");
        line.append(message.substr(0, MaxLineBytes));
        for (auto& c : line) if (c == '\r' || c == '\n') c = ' ';
        line.append("\r\n");
        std::lock_guard<std::mutex> lock(Lock());
        AppendLocked(line);
    } catch (...) {}
}

void Log(std::string_view module, std::string_view message) { LogLevel(Level::Info, module, message); }

std::optional<std::wstring> HandleLogPage(std::wstring_view message) {
    if (message.empty() || message.size() > 512) return {};
    try {
        std::string utf8;
        utf8.reserve(message.size());
        for (const auto c : message) {
            if (static_cast<unsigned int>(c) > 127) return {};
            utf8.push_back(static_cast<char>(c));
        }
        using Json = nlohmann::json;
        const auto json = Json::parse(utf8);
        if (!json.is_object() || json.value("version", 0) != 1 || json.value("scope", std::string{}) != "log" ||
            json.value("action", std::string{}) != "page")
            return {};
        std::string before = json.value("before", std::string{});
        std::string level = json.value("level", std::string{"all"});
        std::string module = json.value("module", std::string{});
        int limit = json.value("limit", 200);
        if (before.size() > 96 || module.size() > 24 || module.find_first_not_of(
                "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-") != std::string::npos)
            return {};
        if (level != "all" && level != "error" && level != "warn" && level != "info" && level != "debug") return {};
        limit = std::clamp(limit, 1, static_cast<int>(MaxPageRecords));
        const std::size_t wanted = static_cast<std::size_t>(limit);
        const int maxRank = level == "all" ? 4 : RankOf(level);

        const auto files = ListLogFiles();
        std::size_t index = 0;
        std::uint64_t cursorEnd = 0;
        if (!before.empty()) {
            const auto bar = before.rfind('|');
            if (bar == std::string::npos) return {};
            const std::wstring name(before.begin(), before.begin() + static_cast<std::ptrdiff_t>(bar));
            const auto offset = std::strtoull(before.c_str() + bar + 1, nullptr, 10);
            bool found = false;
            for (std::size_t i = 0; i < files.size(); ++i)
                if (files[i].name == name) { index = i; cursorEnd = offset; found = true; break; }
            // A rotated or pruned file no longer exists: show the newest page
            // instead of an empty one.
            if (!found) { index = 0; cursorEnd = 0; }
        }

        std::vector<Record> records;
        std::vector<std::pair<std::wstring, std::uint64_t>> cursors;
        for (std::size_t i = index; i < files.size() && records.size() <= wanted; ++i) {
            const auto limitEnd = (i == index && cursorEnd) ? std::min(cursorEnd, files[i].size) : files[i].size;
            std::vector<std::pair<std::uint64_t, Record>> taken;
            TakeFromFile(files[i], limitEnd, wanted + 1 - records.size(), maxRank, module, taken);
            for (auto& entry : taken) {
                if (records.size() >= wanted + 1) break;
                cursors.emplace_back(files[i].name, entry.first);
                records.push_back(std::move(entry.second));
            }
            if (records.size() >= wanted + 1) break;
        }
        bool hasMore = records.size() > wanted;
        if (hasMore) {
            records.pop_back();
            cursors.pop_back();
        }
        std::string cursor;
        if (hasMore && !cursors.empty()) {
            for (const auto c : cursors.back().first)
                cursor.push_back(static_cast<unsigned char>(c) < 128 ? static_cast<char>(c) : '?');
            cursor.push_back('|');
            cursor.append(std::to_string(cursors.back().second));
        }
        Json reply{{"version", 1}, {"type", "log-page"}, {"hasMore", hasMore}, {"before", cursor},
                   {"records", Json::array()}};
        for (const auto& record : records)
            reply["records"].push_back({{"time", record.time}, {"level", record.level}, {"module", record.module},
                                        {"text", record.text}});
        return Widen(reply.dump(-1, ' ', false));
    } catch (...) {
        return {};
    }
}

void InstallCrashHandler() {
    SetUnhandledExceptionFilter(CrashFilter);
    std::set_terminate(OnTerminate);
    _set_purecall_handler(OnPureCall);
    _set_invalid_parameter_handler(OnInvalidParameter);
}

void StartHangWatch(HWND window) {
    static std::atomic_bool started{false};
    if (!window || started.exchange(true)) return;
    try {
        std::thread([window] {
            constexpr DWORD ProbeMs = 5000, HangMs = 15000;
            int dumps = 0;
            bool hung = false;
            ULONGLONG since = 0;
            while (IsWindow(window)) {
                DWORD_PTR ignored = 0;
                const auto start = GetTickCount64();
                const bool answered = SendMessageTimeoutW(window, WM_NULL, 0, 0, SMTO_BLOCK | SMTO_ABORTIFHUNG,
                                                          ProbeMs, &ignored) != 0;
                if (answered) {
                    if (hung) LogLevel(Level::Warn, "hang", "UI thread responsive again after " + std::to_string((GetTickCount64() - since) / 1000) + " s");
                    hung = false; since = 0;
                    Sleep(ProbeMs);
                    continue;
                }
                if (!IsWindow(window)) break;
                if (!since) since = start;
                if (!hung && GetTickCount64() - since >= HangMs) {
                    hung = true;
                    LogLevel(Level::Error, "hang", "UI thread not responding for " + std::to_string((GetTickCount64() - since) / 1000) + " s");
                    // The dump shows where the UI thread is stuck. Two per run at most.
                    if (dumps < 2) { ++dumps; WriteDump(nullptr, L"hang"); }
                }
                Sleep(1000);
            }
        }).detach();
    } catch (...) {}
}

std::string ExitCodeText(unsigned long code) {
    const char* meaning = nullptr;
    switch (code) {
    case 0: meaning = "normal"; break;
    case 0xC0000005: meaning = "access violation"; break;
    case 0xC0000017: meaning = "out of memory"; break;
    case 0xC00000FD: meaning = "stack overflow"; break;
    case 0xC0000374: meaning = "heap corruption"; break;
    case 0xC0000409: meaning = "fail fast / stack buffer overrun"; break;
    case 0xC000001D: meaning = "illegal instruction"; break;
    case 0xC0000135: meaning = "DLL not found"; break;
    case 0xC0000142: meaning = "DLL initialization failed"; break;
    case 0x40010004: meaning = "terminated by debugger"; break;
    case 0xC000013A: meaning = "Ctrl+C / closed"; break;
    case 0x80000003: meaning = "breakpoint"; break;
    case 0xE06D7363: meaning = "C++ exception"; break;
    case 1: meaning = "terminated"; break;
    default: break;
    }
    char text[96]{};
    if (meaning) std::snprintf(text, sizeof(text), "0x%08lX (%s)", code, meaning);
    else std::snprintf(text, sizeof(text), "0x%08lX", code);
    return text;
}
}  // namespace lume::platform::windows::diag
