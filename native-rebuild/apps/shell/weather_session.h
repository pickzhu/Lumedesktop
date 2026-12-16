#pragma once
#include "apps/shell/material_selection_request.h"
#include "core/ui/page_bridge.h"
#include "core/weather/weather_preferences.h"
#include "platform/windows/weather/weather_worker.h"
#include <windows.h>
namespace lume::shell {
class WeatherSession final {
public:
    using Notify=std::function<void(const std::wstring&,bool)>;
    WeatherSession(HINSTANCE,std::string path,Notify,std::function<void()> settings,
        settings::IFileStore* files=nullptr,platform::windows::WeatherBackendFactory={},
        weather::Clock={});
    ~WeatherSession();
    bool Restore();
    void SetMaterialSelectionHandler(MaterialSelectionHandler);
    // Keep the same weather worker alive for another view, without showing the widget.
    bool SetSharedConsumer(bool);
    // 新建天气 in the right-click menu; the entry is shown once this is set.
    void SetCreateHandler(std::function<void()>);
    // Whose glass settings and corner radius this widget uses (glass_scope.h).
    void SetGlassScope(uint32_t scope);
    std::optional<std::wstring> HandlePage(ui::PageCommand);
    // Saves a hand-entered place from the settings page and refreshes the widget.
    std::optional<std::wstring> HandlePlace(weather::Location);
    std::wstring State()const;
    void Shutdown();
    bool Running()const;
    HWND Handle()const;
    const weather::Preferences& Snapshot()const;
    platform::windows::WeatherReading Reading()const;
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
}
