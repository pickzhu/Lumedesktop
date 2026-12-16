#include "core/application_settings/application_settings.h"
#include "core/application_settings/json_codec.h"
#include <algorithm>
#include <cstring>

namespace lume::application_settings {
DecodedPreferences DecodePreferences(std::string_view bytes) noexcept {
    try {
        const auto json = detail::ParseObject(bytes);
        if (!json.contains("version") || !json["version"].is_number_integer())
            return {{}, "preferences-invalid"};
        // Version 3 adds interfaceScale, version 4 adds the interface theme,
        // version 5 adds update reminders, and version 6 adds performance
        // settings together with the diagnostic log level.
        if (json["version"] < 1 || json["version"] > 6)
            return {{}, "preferences-version"};
        const auto version = json["version"].get<int>();
        const bool hasDirectory = json.contains("wallpaperDirectory");
        const bool hasScale = json.contains("interfaceScale");
        const bool hasTheme = json.contains("uiTheme");
        const bool hasUpdateReminders = json.contains("updateReminders");
        const bool hasPerformanceSettings = json.contains("performanceSettings");
        const bool hasLogLevel = json.contains("logLevel");
        const bool hasBalancedMode = json.contains("balancedMode");
        // Version 6 was published from two branches: one wrote the performance
        // settings and dropped balancedMode, the other wrote the log level and
        // kept it. Both shapes stay readable; every save writes both fields.
        if ((version >= 3 && (!hasScale || !hasDirectory)) ||
            (version < 3 && hasScale) || (version >= 4 && !hasTheme) ||
            (version < 4 && hasTheme) || (version == 5 && !hasUpdateReminders) ||
            (version < 5 && hasUpdateReminders) ||
            (version < 6 && (hasPerformanceSettings || hasLogLevel)) ||
            (version == 6 && !hasPerformanceSettings && !hasLogLevel))
            return {{}, "preferences-invalid"};
        const bool hasGames=json.contains("gamePrograms");
        auto expectedKeys = 3u;  // version, language, autostart
        expectedKeys += hasGames ? 1u : 0u;
        expectedKeys += hasDirectory ? 1u : 0u;
        expectedKeys += hasScale ? 1u : 0u;
        expectedKeys += hasTheme ? 1u : 0u;
        expectedKeys += hasUpdateReminders ? 1u : 0u;
        expectedKeys += hasPerformanceSettings ? 1u : 0u;
        expectedKeys += hasLogLevel ? 1u : 0u;
        expectedKeys += hasBalancedMode ? 1u : 0u;
        if (json.size() != expectedKeys || !json.at("language").is_string() ||
            (hasBalancedMode && !json.at("balancedMode").is_boolean()) || !json.at("autostart").is_boolean())
            return {{}, "preferences-invalid"};
        Preferences preferences;
        preferences.language = json["language"].get<std::string>();
        if (hasBalancedMode) {
            preferences.balancedMode = json["balancedMode"].get<bool>();
            // Preserve the old master switch's fullscreen intent when upgrading.
            // The new settings retain the screenshot defaults for fresh installs.
            if (!preferences.balancedMode) preferences.performanceSettings.fullscreenBehavior = "ignore";
        }
        preferences.autostart = json["autostart"].get<bool>();
        if (hasPerformanceSettings) {
            const auto& value = json["performanceSettings"];
            if (!value.is_object() || value.size() != 8 ||
                !value.contains("fullscreenBehavior") || !value["fullscreenBehavior"].is_string() ||
                !value.contains("focusBehavior") || !value["focusBehavior"].is_string() ||
                !value.contains("batteryBehavior") || !value["batteryBehavior"].is_string() ||
                !value.contains("powerSaverBehavior") || !value["powerSaverBehavior"].is_string() ||
                !value.contains("remoteDesktopBehavior") || !value["remoteDesktopBehavior"].is_string() ||
                !value.contains("restartAfterLockScreen") || !value["restartAfterLockScreen"].is_boolean() ||
                !value.contains("displayPausePolicy") || !value["displayPausePolicy"].is_string() ||
                !value.contains("algorithm") || !value["algorithm"].is_string())
                return {{}, "preferences-invalid"};
            auto& settings = preferences.performanceSettings;
            settings.fullscreenBehavior = value["fullscreenBehavior"].get<std::string>();
            settings.focusBehavior = value["focusBehavior"].get<std::string>();
            settings.batteryBehavior = value["batteryBehavior"].get<std::string>();
            settings.powerSaverBehavior = value["powerSaverBehavior"].get<std::string>();
            settings.remoteDesktopBehavior = value["remoteDesktopBehavior"].get<std::string>();
            settings.restartAfterLockScreen = value["restartAfterLockScreen"].get<bool>();
            settings.displayPausePolicy = value["displayPausePolicy"].get<std::string>();
            settings.algorithm = value["algorithm"].get<std::string>();
            if (!IsValidPerformanceSettings(settings)) return {{}, "preferences-invalid"};
        }
        if (hasLogLevel) {
            if (!json.at("logLevel").is_string()) return {{}, "preferences-invalid"};
            preferences.logLevel = json.at("logLevel").get<std::string>();
            if (preferences.logLevel != "off" && preferences.logLevel != "error" &&
                preferences.logLevel != "warn" && preferences.logLevel != "info" &&
                preferences.logLevel != "debug") return {{}, "preferences-invalid"};
        }
        if (hasUpdateReminders) {
            if (!json.at("updateReminders").is_boolean()) return {{}, "preferences-invalid"};
            preferences.updateReminders = json.at("updateReminders").get<bool>();
        }
        if (hasDirectory) {
            const auto& directory = json["wallpaperDirectory"];
            if (!directory.is_string()) return {{}, "preferences-invalid"};
            preferences.wallpaperDirectory = directory.get<std::string>();
            if (preferences.wallpaperDirectory.size() > 260) return {{}, "preferences-invalid"};
            for (const auto c : preferences.wallpaperDirectory)
                if (static_cast<unsigned char>(c) < 32) return {{}, "preferences-invalid"};
        }
        if (preferences.language != "zh-CN" && preferences.language != "zh-TW" && preferences.language != "en")
            return {{}, "preferences-invalid"};
        if (hasTheme) {
            if (!json.at("uiTheme").is_string()) return {{}, "preferences-invalid"};
            preferences.uiTheme = json.at("uiTheme").get<std::string>();
            if (preferences.uiTheme != "dark-violet" && preferences.uiTheme != "light-blue")
                return {{}, "preferences-invalid"};
        }
        if (hasScale) {
            const auto& percent = json["interfaceScale"];
            if (!percent.is_number_integer() || percent < 50 || percent > 75)
                return {{}, "preferences-invalid"};
            preferences.interfaceScale = percent.get<int>();
        }
        if (hasGames) {
            if (!hasScale || !json["gamePrograms"].is_array() || json["gamePrograms"].size()>16)
                return {{}, "preferences-invalid"};
            for (const auto& item : json["gamePrograms"]) {
                if (!item.is_string()) return {{}, "preferences-invalid"};
                const auto path=item.get<std::string>();
                if (path.empty() || path.size()>2048 || path.find_first_of("\r\n")!=std::string::npos ||
                    path.find('\0')!=std::string::npos) return {{}, "preferences-invalid"};
                preferences.gamePrograms.push_back(path);
            }
        }
        return {preferences, {}};
    } catch (...) { return {{}, "preferences-invalid"}; }
}
std::string EncodePreferences(const Preferences& preferences) {
    const auto& performance = preferences.performanceSettings;
    auto json=nlohmann::json{{"version", 6}, {"language", preferences.language},
        {"autostart", preferences.autostart},
        {"wallpaperDirectory", preferences.wallpaperDirectory}, {"interfaceScale", preferences.interfaceScale},
        {"uiTheme", preferences.uiTheme}, {"updateReminders", preferences.updateReminders},
        {"logLevel", preferences.logLevel},
        {"performanceSettings", {{"fullscreenBehavior", performance.fullscreenBehavior},
            {"focusBehavior", performance.focusBehavior}, {"batteryBehavior", performance.batteryBehavior},
            {"powerSaverBehavior", performance.powerSaverBehavior},
            {"remoteDesktopBehavior", performance.remoteDesktopBehavior},
            {"restartAfterLockScreen", performance.restartAfterLockScreen},
            {"displayPausePolicy", performance.displayPausePolicy}, {"algorithm", performance.algorithm}}}};
    if (!preferences.gamePrograms.empty()) json["gamePrograms"]=preferences.gamePrograms;
    return json.dump();
}
std::wstring SerializeSnapshot(const Snapshot& state) {
    const auto& performance = state.preferences.performanceSettings;
    auto json = nlohmann::json{{"version", 1}, {"type", "app-settings-state"},
        {"revision", state.revision}, {"language", state.preferences.language},
        {"performanceSettings", {{"fullscreenBehavior", performance.fullscreenBehavior},
            {"focusBehavior", performance.focusBehavior}, {"batteryBehavior", performance.batteryBehavior},
            {"powerSaverBehavior", performance.powerSaverBehavior},
            {"remoteDesktopBehavior", performance.remoteDesktopBehavior},
            {"restartAfterLockScreen", performance.restartAfterLockScreen},
            {"displayPausePolicy", performance.displayPausePolicy}, {"algorithm", performance.algorithm}}},
        {"autostart", state.preferences.autostart},
        {"updateReminders", state.preferences.updateReminders},
        {"logLevel", state.preferences.logLevel},
        {"interfaceScale", state.preferences.interfaceScale}, {"gamePrograms", state.preferences.gamePrograms},
        {"uiTheme", state.preferences.uiTheme},
        {"dataDirectory", state.dataDirectory}, {"wallpaperDirectory", state.wallpaperDirectory},
        {"busy", state.busy}, {"error", state.error}, {"update", {
            {"status", state.update.status}, {"version", state.update.version},
            {"progress", std::clamp(state.update.progress, 0, 100)}}}};
    if (!state.pendingDataDirectory.empty()) json["pendingDataDirectory"] = state.pendingDataDirectory;
    if (!state.dataDirectoryError.empty()) json["dataDirectoryError"] = state.dataDirectoryError;
    const auto encoded = json.dump(-1, ' ', true);
    return {encoded.begin(), encoded.end()};
}
std::optional<std::wstring> StartupCommand(std::wstring_view executable) noexcept {
    try {
        if (executable.size() < 4 || executable.size() > 32760) return {};
        const bool drive = ((executable[0] >= L'A' && executable[0] <= L'Z') ||
                            (executable[0] >= L'a' && executable[0] <= L'z')) &&
                           executable[1] == L':' && (executable[2] == L'\\' || executable[2] == L'/');
        const bool unc = executable.size() > 4 && executable.substr(0, 2) == L"\\\\";
        if (!drive && !unc) return {};
        for (const auto c : executable) if (c < 32 || c == L'"') return {};
        auto command = L"\"" + std::wstring(executable) + L"\" --tray-only";
        if (command.size() > 260) return {};
        return command;
    } catch (...) { return {}; }
}
StartupEntry EnabledStartupEntry(std::wstring_view command) {
    StartupEntry entry{true, 1, std::vector<std::uint8_t>((command.size() + 1) * sizeof(wchar_t), 0)};
    std::memcpy(entry.bytes.data(), command.data(), command.size() * sizeof(wchar_t));
    return entry;
}
bool SameStartupEntry(const StartupEntry& left, const StartupEntry& right) noexcept {
    return left.exists == right.exists && (!left.exists || (left.type == right.type && left.bytes == right.bytes));
}
namespace {
bool SamePath(std::wstring_view left, std::wstring_view right) noexcept {
    const auto normalize = [](wchar_t c) {
        if (c == L'/') return L'\\';
        return c >= L'A' && c <= L'Z' ? static_cast<wchar_t>(c + (L'a' - L'A')) : c;
    };
    return left.size() == right.size() && std::equal(left.begin(), left.end(), right.begin(),
        [&](wchar_t a, wchar_t b) { return normalize(a) == normalize(b); });
}
}
StartupEntryKind ClassifyStartupEntry(const StartupEntry& entry, std::wstring_view executable) noexcept {
    if (!entry.exists) return StartupEntryKind::Missing;
    try {
        if (entry.type != 1 || entry.bytes.empty() || entry.bytes.size() % sizeof(wchar_t) != 0)
            return StartupEntryKind::Foreign;
        std::wstring command(entry.bytes.size() / sizeof(wchar_t), L'\0');
        std::memcpy(command.data(), entry.bytes.data(), entry.bytes.size());
        if (command.back() != L'\0') return StartupEntryKind::Foreign;
        command.pop_back();
        if (command.empty() || command.front() != L'"') return StartupEntryKind::Foreign;
        const auto closing = command.find(L'"', 1);
        if (closing == std::wstring::npos) return StartupEntryKind::Foreign;
        const std::wstring_view path(command.data() + 1, closing - 1);
        const std::wstring_view arguments(command.data() + closing + 1, command.size() - closing - 1);
        if (!StartupCommand(path)) return StartupEntryKind::Foreign;
        if (arguments == L" --tray-only" && SamePath(path, executable)) return StartupEntryKind::Current;
        const auto directoryEnd = path.find_last_of(L"\\/");
        const auto name = path.substr(directoryEnd + 1);
        // 只接受已核实的旧版文件名及单短横线参数，不猜测其他历史命令。
        if (SamePath(name, L"lume.exe") && arguments == L" -tray-only") {
            const auto executableEnd = executable.find_last_of(L"\\/");
            if (executableEnd != std::wstring_view::npos &&
                SamePath(path.substr(0, directoryEnd + 1), executable.substr(0, executableEnd + 1)))
                return StartupEntryKind::Legacy;
            return StartupEntryKind::OtherInstallation;
        }
        if (SamePath(name, L"LumeShell.exe") && arguments == L" --tray-only")
            return StartupEntryKind::OtherInstallation;
    } catch (...) {}
    return StartupEntryKind::Foreign;
}
}
