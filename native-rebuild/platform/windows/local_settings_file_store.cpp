#include "platform/windows/local_settings_file_store.h"
#include "platform/windows/user_data_files.h"

#include <windows.h>

#include <filesystem>
#include <atomic>
#include <iterator>
#include <cstdint>
#include <fstream>
#include <sstream>

namespace lume::platform::windows {

bool LocalSettingsFileStore::ReadBounded(const std::string& path,std::size_t limit,std::string& out) const {
    if(path.empty())return false;
    std::ifstream input(std::filesystem::u8path(path),std::ios::binary|std::ios::ate);
    if(!input)return false;
    const auto length=input.tellg();
    if(length<0||static_cast<std::uint64_t>(length)>limit)return false;
    std::string value(static_cast<std::size_t>(length),'\0');
    input.seekg(0);
    if(!input.read(value.data(),static_cast<std::streamsize>(value.size()))||input.peek()!=std::char_traits<char>::eof())return false;
    out=std::move(value);return true;
}

bool LocalSettingsFileStore::Read(const std::string& path, std::string& out) const {
    if (path.empty()) return false;
    std::ifstream input(std::filesystem::u8path(path), std::ios::binary);
    if (!input) return false;
    std::ostringstream buffer;
    buffer << input.rdbuf();
    out = buffer.str();
    return true;
}

bool LocalSettingsFileStore::Exists(const std::string& path) const {
    if (path.empty()) return false;
    std::error_code error;
    return std::filesystem::exists(std::filesystem::u8path(path), error);
}

bool LocalSettingsFileStore::Write(const std::string& path, const std::string& value) {
    if (path.empty() || value.size() > MAXDWORD) return false;
    const auto target = std::filesystem::u8path(path);
    HANDLE file = CreateFileW(target.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;
    DWORD written = 0;
    const bool ok = WriteFile(file, value.data(), static_cast<DWORD>(value.size()), &written, nullptr) &&
        written == value.size() && FlushFileBuffers(file);
    CloseHandle(file);
    return ok;
}

bool LocalSettingsFileStore::Rename(const std::string& from, const std::string& to) {
    if (from.empty() || to.empty()) return false;
    const auto source = std::filesystem::u8path(from);
    const auto destination = std::filesystem::u8path(to);
    return MoveFileExW(source.c_str(), destination.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != FALSE;
}

bool LocalSettingsFileStore::Remove(const std::string& path) {
    if (path.empty()) return false;
    std::error_code error;
    std::filesystem::remove(std::filesystem::u8path(path), error);
    return !error;
}

namespace {
namespace fs = std::filesystem;
bool Writable(const std::filesystem::path& folder);
// The active and requested paths must survive a move of the settings file.
constexpr wchar_t DataKey[] = L"Software\\Lume";
constexpr wchar_t DataValue[] = L"DataDirectory";
constexpr wchar_t PendingValue[] = L"PendingDataDirectory";
std::wstring ModuleFolder() {
    wchar_t module[32768]{};
    const DWORD length = GetModuleFileNameW(nullptr, module, static_cast<DWORD>(std::size(module)));
    if (!length || length >= std::size(module)) return {};
    return std::filesystem::path(module).parent_path().wstring();
}
std::wstring ReadRegistry(const wchar_t* name) {
    wchar_t value[32768]{};
    DWORD size = static_cast<DWORD>(sizeof(value)), type = 0;
    if (RegGetValueW(HKEY_CURRENT_USER, DataKey, name, RRF_RT_REG_SZ, &type, value, &size) != ERROR_SUCCESS)
        return {};
    return value;
}
bool WriteRegistry(const wchar_t* name, const std::wstring& value) {
    HKEY key = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, DataKey, 0, nullptr, 0, KEY_SET_VALUE, nullptr, &key, nullptr) != ERROR_SUCCESS)
        return false;
    const auto bytes = static_cast<DWORD>((value.size() + 1) * sizeof(wchar_t));
    const bool ok = RegSetValueExW(key, name, 0, REG_SZ, reinterpret_cast<const BYTE*>(value.c_str()), bytes) == ERROR_SUCCESS;
    RegCloseKey(key);
    return ok;
}
bool DeleteRegistry(const wchar_t* name) {
    const auto result = RegDeleteKeyValueW(HKEY_CURRENT_USER, DataKey, name);
    return result == ERROR_SUCCESS || result == ERROR_FILE_NOT_FOUND || result == ERROR_PATH_NOT_FOUND;
}
std::filesystem::path LegacyDataRoot() {
    wchar_t value[32768]{};
    const DWORD length = GetEnvironmentVariableW(L"LOCALAPPDATA", value, static_cast<DWORD>(std::size(value)));
    if (!length || length >= std::size(value)) return {};
    return std::filesystem::path(value) / L"Lume";
}
fs::path InitialRoot(const fs::path& program, const fs::path& configured, bool startup) {
    const auto legacy = LegacyDataRoot();
    std::error_code ec;
    if (!configured.empty()) {
        // Never recreate an absent source as an empty profile during a move.
        if (configured.is_absolute() && fs::is_directory(configured, ec) && Writable(configured)) return configured;
        return legacy;
    }
    // Older versions used the per-user folder. Do not treat browser caches
    // or shell shortcuts left under that folder as a settings profile.
    std::vector<fs::path> files;
    if (!legacy.empty() && fs::is_directory(legacy, ec) &&
        (!user_data::Inventory(legacy, files) || !files.empty())) return legacy;
    // Installations can be shared by multiple Windows users. Claim a fresh
    // Data folder in this user's HKCU; a second profile must not silently open
    // the first user's settings or to-dos.
    const auto beside = program / L"Data";
    if (program.is_absolute() && Writable(beside) && user_data::Inventory(beside, files) &&
        files.empty() && (!startup || WriteRegistry(DataValue, beside.wstring()))) return beside;
    return legacy;
}
// Set once, before the desktop sessions are constructed. Choosing a directory
// in the live settings window must never split the running profile in two.
fs::path& ActiveRoot() {
    static fs::path root;
    return root;
}
const fs::path& DataRootWide() {
    const auto& active = ActiveRoot();
    if (!active.empty()) return active;
    static const auto initial = InitialRoot(ModuleFolder(), ReadRegistry(DataValue), false);
    return initial;
}
std::string PathUnderLume(const wchar_t* relative, bool createLeaf) {
    const auto& root = DataRootWide();
    if (root.empty()) return {};
    const std::filesystem::path target = root / relative;
    std::error_code error;
    std::filesystem::create_directories(createLeaf ? target : target.parent_path(), error);
    if (error) return {};
    const auto wide = target.wstring();
    const int bytes = WideCharToMultiByte(CP_UTF8, 0, wide.c_str(), -1, nullptr, 0, nullptr, nullptr);
    std::string result(static_cast<std::size_t>(bytes > 0 ? bytes : 0), '\0');
    if (bytes > 0) {
        WideCharToMultiByte(CP_UTF8, 0, wide.c_str(), -1, result.data(), bytes, nullptr, nullptr);
        result.resize(static_cast<std::size_t>(bytes - 1));
    }
    return result;
}
std::string PreferencesPath(const wchar_t* filename) { return PathUnderLume(filename, false); }
}
std::string GetUiPreferencesPath() { return PreferencesPath(L"ui-preferences.json"); }
std::string GetCalendarPreferencesPath() { return PreferencesPath(L"calendar-preferences.json"); }
std::string GetPerformancePreferencesPath() { return PreferencesPath(L"performance-preferences.json"); }
std::string GetPomodoroPreferencesPath() { return PreferencesPath(L"pomodoro-preferences.json"); }
std::string GetCountdownPreferencesPath() { return PreferencesPath(L"countdown-preferences.json"); }
std::string GetMomentsPreferencesPath() { return PreferencesPath(L"moments-preferences.json"); }
std::string GetSpectrumPreferencesPath() { return PreferencesPath(L"spectrum-preferences.json"); }
std::string GetAlmanacPreferencesPath() { return PreferencesPath(L"almanac-preferences.json"); }
std::string GetTodayTodoPreferencesPath(){return PreferencesPath(L"today-todo-preferences.json");}
std::string GetWeatherPreferencesPath() { return PreferencesPath(L"weather-preferences.json"); }
std::string GetOrganizerPreferencesPath() { return PreferencesPath(L"organizer-preferences.json"); }
std::string GetRadialPreferencesPath() { return PreferencesPath(L"radial-preferences.json"); }
std::string GetDockPreferencesPath() { return PreferencesPath(L"dock-preferences.json"); }
std::string GetDynamicIslandPreferencesPath() { return PreferencesPath(L"dynamic-island-preferences.json"); }
std::string GetDesktopIconsPreferencesPath() { return PreferencesPath(L"desktop-icons-preferences.json"); }
std::string GetTaskbarPreferencesPath() { return PreferencesPath(L"taskbar-state.json"); }
std::string GetMinimizePreferencesPath() { return PreferencesPath(L"minimize-animation-preferences.json"); }
std::string GetMusicPreferencesPath() { return PreferencesPath(L"music-preferences.json"); }
std::string GetMusicBackgroundRootPath() { return PathUnderLume(L"MusicBackground", true); }
std::string GetMusicBackgroundPreferencesPath() {
    const auto root = GetMusicBackgroundRootPath();
    return root.empty() ? std::string{} : (std::filesystem::u8path(root) / "music-background.json").u8string();
}
namespace {
std::string Utf8Path(const std::filesystem::path& path) {
    const auto wide = path.wstring();
    const int bytes = WideCharToMultiByte(CP_UTF8, 0, wide.c_str(), -1, nullptr, 0, nullptr, nullptr);
    std::string result(static_cast<std::size_t>(bytes > 0 ? bytes : 0), '\0');
    if (bytes > 0) {
        WideCharToMultiByte(CP_UTF8, 0, wide.c_str(), -1, result.data(), bytes, nullptr, nullptr);
        result.resize(static_cast<std::size_t>(bytes - 1));
    }
    return result;
}
bool Writable(const std::filesystem::path& folder) {
    if (!folder.is_absolute()) return false;
    std::error_code error;
    std::filesystem::create_directories(folder, error);
    if (error) return false;
    static std::atomic_uint sequence{};
    const auto probe = folder / (L".lume-write-probe-" + std::to_wstring(GetCurrentProcessId()) +
                                 L"-" + std::to_wstring(++sequence));
    const HANDLE file = CreateFileW(probe.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
        FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;
    CloseHandle(file);
    return true;
}
// Moves a library from the old per-user folder. Same volume: one rename.
// Across volumes the copy is staged beside the target and only renamed into
// place once complete, so an interrupted move leaves the old library in use.
bool MoveLibrary(const std::filesystem::path& from, const std::filesystem::path& to) {
    std::error_code error;
    if (fs::exists(to, error) && (!fs::is_empty(to, error) || !fs::remove(to, error))) return false;
    if (error) return false;
    std::filesystem::rename(from, to, error);
    if (!error) return true;
    const auto staging = fs::path(to).concat(L".moving-" + std::to_wstring(GetCurrentProcessId()) +
                                              L"-" + std::to_wstring(GetTickCount64()));
    if (!fs::create_directory(staging, error)) return false;
    std::filesystem::copy(from, staging, std::filesystem::copy_options::recursive, error);
    if (!error) std::filesystem::rename(staging, to, error);
    if (error) { std::filesystem::remove_all(staging, error); return false; }
    std::filesystem::remove_all(from, error);
    return true;
}
}  // namespace

// Wallpapers live beside the installed program, on the drive the user chose,
// not under %LOCALAPPDATA% on C:. If that folder cannot be written (a protected
// install location) the per-user folder is used instead. A library still in the
// per-user folder from an earlier version is moved over once.
std::string GetWallpaperRootPath() {
    wchar_t module[32768]{};
    const DWORD length = GetModuleFileNameW(nullptr, module, static_cast<DWORD>(std::size(module)));
    if (!length || length >= std::size(module)) return PathUnderLume(L"Wallpapers", true);
    return GetWallpaperRootPathFor(std::filesystem::path(module).parent_path().wstring());
}
std::string GetWallpaperRootPathFor(const std::wstring& programFolder) {
    return GetWallpaperRootPathFor(programFolder, {});
}
std::string GetWallpaperRootPath(const std::string& preferred) {
    wchar_t module[32768]{};
    const DWORD length = GetModuleFileNameW(nullptr, module, static_cast<DWORD>(std::size(module)));
    if (!length || length >= std::size(module)) return PathUnderLume(L"Wallpapers", true);
    return GetWallpaperRootPathFor(std::filesystem::path(module).parent_path().wstring(), preferred);
}
std::string GetWallpaperRootPathFor(const std::wstring& programFolder, const std::string& preferred) {
    // A directory the user picked in Settings wins, as long as it can be written.
    if (!preferred.empty()) {
        const auto chosen = std::filesystem::u8path(preferred);
        if (chosen.is_absolute() && Writable(chosen)) return Utf8Path(chosen);
    }
    const auto legacy = Utf8Path(LegacyDataRoot() / L"Wallpapers");
    const auto target = std::filesystem::path(programFolder) / L"Wallpapers";
    if (!Writable(target)) return legacy.empty() ? PathUnderLume(L"Wallpapers", true) : legacy;
    std::error_code error;
    const auto old = std::filesystem::u8path(legacy);
    if (!legacy.empty() && std::filesystem::exists(old / "library.json", error) &&
        !std::filesystem::exists(target / "library.json", error) &&
        !std::filesystem::equivalent(old, target, error) && !MoveLibrary(old, target))
        return legacy;
    return Utf8Path(target);
}
std::string GetUserDataRootPath() {
    return Utf8Path(DataRootWide());
}
namespace {
bool Under(const fs::path& child, const fs::path& parent) {
    auto part = child.begin();
    for (const auto& wanted : parent) {
        if (part == child.end() || _wcsicmp(part->c_str(), wanted.c_str()) != 0) return false;
        ++part;
    }
    return true;
}
std::string CheckDestination(const fs::path& current, const fs::path& target, bool& same) {
    same = false;
    std::error_code ec;
    if (!current.is_absolute() || !target.is_absolute()) return "data-directory-invalid";
    const auto from = fs::canonical(current, ec);
    if (ec) return "data-move";
    const auto to = fs::weakly_canonical(target, ec);
    if (ec || to == to.root_path()) return "data-directory-invalid";
    same = fs::equivalent(from, to, ec);
    if (same) return {};
    if (Under(from, to) || Under(to, from)) return "data-directory-invalid";
    if (!fs::is_directory(to, ec) || !Writable(to)) return "data-directory-unwritable";
    std::vector<fs::path> existing;
    if (!user_data::Inventory(to, existing) || !existing.empty()) return "data-directory-conflict";
    return {};
}

// Keep the source authoritative until the complete copy and the HKCU switch
// succeed. Never replace existing destination files, including files created
// after the picker closed. This works identically on and across volumes.
std::string TransferData(const fs::path& from, const fs::path& to) {
    std::vector<fs::path> files;
    if (!user_data::Inventory(from, files)) return "data-move";
    std::error_code ec;
    const auto stage = to / (L".lume-move-" + std::to_wstring(GetCurrentProcessId()) +
                             L"-" + std::to_wstring(GetTickCount64()));
    if (!fs::create_directory(stage, ec)) return "data-move";
    struct Staging {
        const fs::path& directory;
        ~Staging() { std::error_code ignored; fs::remove_all(directory, ignored); }
    } staging{stage};
    for (const auto& file : files) {
        const auto copy = stage / file;
        fs::create_directories(copy.parent_path(), ec);
        if (ec || !fs::copy_file(from / file, copy, fs::copy_options::none, ec)) return "data-move";
    }
    std::size_t published = 0;
    std::string error;
    for (const auto& file : files) {
        const auto destination = to / file;
        fs::create_directories(destination.parent_path(), ec);
        if (ec || !MoveFileExW((stage / file).c_str(), destination.c_str(), MOVEFILE_WRITE_THROUGH)) {
            error = "data-move";
            break;
        }
        ++published;
    }
    // The account store is gone, so nothing outside the moved folder pins its
    // old location any more.
    if (error.empty() && !WriteRegistry(DataValue, to.wstring())) error = "data-directory-save";
    if (!error.empty()) {
        while (published) DeleteFileW((to / files[--published]).c_str());
        return error;
    }
    // Only retire files on the list we copied, never the source directory.
    for (const auto& file : files) DeleteFileW((from / file).c_str());
    return {};
}
}  // namespace
std::string SetDataDirectoryChoice(const std::string& directory, std::string& pending) {
    const auto chosen = fs::u8path(directory).lexically_normal();
    bool same = false;
    const auto error = CheckDestination(DataRootWide(), chosen, same);
    if (!error.empty()) return error;
    if (same) {
        if (!DeleteRegistry(PendingValue)) return "data-directory-save";
        pending.clear();
        return {};
    }
    // Bind the request to the actual profile, including installs that had
    // never recorded a path. An unavailable drive must not redirect a move.
    const fs::path configured = ReadRegistry(DataValue);
    if (!configured.empty() && configured != DataRootWide()) return "data-directory-unavailable";
    if (configured.empty() && !WriteRegistry(DataValue, DataRootWide().wstring())) return "data-directory-save";
    if (!WriteRegistry(PendingValue, chosen.wstring())) return "data-directory-save";
    pending = Utf8Path(chosen);
    return {};
}
std::string PendingDataDirectory() {
    const auto pending = ReadRegistry(PendingValue);
    return pending.empty() ? std::string{} : Utf8Path(std::filesystem::path(pending));
}
bool ApplyPendingDataMove(std::string& error) {
    return ApplyPendingDataMoveFor(ModuleFolder(), error);
}
bool ApplyPendingDataMoveFor(const std::wstring& programFolder, std::string& error) {
    error.clear();
    auto& current = ActiveRoot();
    const fs::path configured = ReadRegistry(DataValue);
    current = InitialRoot(programFolder, configured, true);
    const fs::path target = ReadRegistry(PendingValue);
    std::error_code ec;
    if (!configured.empty() && (current != configured || !fs::is_directory(configured, ec))) {
        error = "data-directory-unavailable";
        if (!target.empty()) DeleteRegistry(PendingValue);
        return false;
    }
    if (target.empty()) return true;
    bool same = false;
    error = CheckDestination(current, target, same);
    if (error.empty() && !same) {
        error = TransferData(current, target);
        if (error.empty()) current = target;
    }
    if (!DeleteRegistry(PendingValue) && error.empty()) error = "data-directory-save";
    return error.empty();
}
std::string GetApplicationSettingsPath() { return PreferencesPath(L"application-settings.json"); }
std::string GetDiagnosticsPath() { return PreferencesPath(L"diagnostics.json"); }

}  // namespace lume::platform::windows
