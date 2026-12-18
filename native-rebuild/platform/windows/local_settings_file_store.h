#pragma once

#include "core/settings/file_store.h"

#include <string>

namespace lume::platform::windows {

class LocalSettingsFileStore final : public settings::IFileStore {
public:
    bool Read(const std::string& path, std::string& out) const override;
    bool ReadBounded(const std::string& path,std::size_t limit,std::string& out) const override;
    bool Exists(const std::string& path) const override;
    bool Write(const std::string& path, const std::string& value) override;
    bool Rename(const std::string& from, const std::string& to) override;
    bool Remove(const std::string& path) override;
};

std::string GetUiPreferencesPath();
std::string GetCalendarPreferencesPath();
std::string GetPerformancePreferencesPath();
std::string GetPomodoroPreferencesPath();
std::string GetCountdownPreferencesPath();
std::string GetMomentsPreferencesPath();
std::string GetSpectrumPreferencesPath();
std::string GetAlmanacPreferencesPath();
std::string GetTodayTodoPreferencesPath();
std::string GetWeatherPreferencesPath();
std::string GetOrganizerPreferencesPath();
std::string GetRadialPreferencesPath();
std::string GetDockPreferencesPath();
std::string GetDynamicIslandPreferencesPath();
std::string GetDesktopIconsPreferencesPath();
std::string GetTaskbarPreferencesPath();
std::string GetMinimizePreferencesPath();
std::string GetMusicPreferencesPath();
std::string GetMusicBackgroundRootPath();
std::string GetMusicBackgroundPreferencesPath();
std::string GetWallpaperRootPath();
// Same, honouring a directory chosen in Settings (empty follows the program).
std::string GetWallpaperRootPath(const std::string& preferred);
// The wallpaper root for a program installed in programFolder (exposed for tests).
std::string GetWallpaperRootPathFor(const std::wstring& programFolder);
// Same, but an explicitly chosen directory wins when it can be written.
std::string GetWallpaperRootPathFor(const std::wstring& programFolder, const std::string& preferred);
// New profiles use <install>\Data when available. Existing profiles keep the
// directory they actually used until the user chooses another one.
std::string GetUserDataRootPath();
// Returns an error code or the empty string on success. Choosing the current
// directory cancels a previous request. Neither operation moves live files.
std::string SetDataDirectoryChoice(const std::string& directory, std::string& pending);
std::string PendingDataDirectory();
// Moves the data folder to a pending choice before anything reads it; on failure
// the previous folder stays in use and error explains why.
bool ApplyPendingDataMove(std::string& error);
bool ApplyPendingDataMoveFor(const std::wstring& programFolder, std::string& error);
std::string GetApplicationSettingsPath();
std::string GetDiagnosticsPath();

}  // namespace lume::platform::windows
