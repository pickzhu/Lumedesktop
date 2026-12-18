// Exercise the real DockSession -> DockWindow -> modal menu path on a desktop
// that is never switched to. Preferences stay in memory; no app is launched.
#include "apps/shell/dock_session.h"
#include "platform/windows/dock/dock_summon_edge.h"
#include "platform/windows/dock/dock_window.h"
#include "platform/windows/lume_window_ids.h"
#include "platform/windows/dock/launchpad_window.h"
#include "platform/windows/dock/dock_sources.h"
#include "platform/windows/organizer/organizer_icon_client.h"
#include "platform/windows/organizer/organizer_text.h"
#include "platform/windows/ui_stall_trace.h"
#include "platform/windows/widget_ui/desktop_level.h"
#include "vendor/nlohmann/json.hpp"
#include <windowsx.h>
#include <objbase.h>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <filesystem>
#include <fstream>
#include <iterator>

namespace {
using lume::shell::DockSession;
using lume::platform::windows::DockWindow;
using lume::ui::PageCommand;
void Check(bool ok, const char* why) {
    if (!ok) { std::fprintf(stderr, "FAIL: %s\n", why); std::exit(1); }
}
struct Files final : lume::settings::IFileStore {
    std::map<std::string, std::string> values;
    bool failWrites = false;
    bool Read(const std::string& path, std::string& out) const override {
        const auto found = values.find(path);
        if (found == values.end()) return false;
        out = found->second; return true;
    }
    bool Exists(const std::string& path) const override { return values.count(path) != 0; }
    bool Write(const std::string& path, const std::string& value) override {
        if (failWrites) return false;
        values[path] = value; return true;
    }
    bool Rename(const std::string& from, const std::string& to) override {
        const auto found = values.find(from);
        if (found == values.end()) return false;
        values[to] = found->second; values.erase(found); return true;
    }
    bool Remove(const std::string& path) override { values.erase(path); return true; }
};
HWND Find(const wchar_t* name, HWND owner = nullptr) {
    struct Search { const wchar_t* name; HWND owner; HWND result = nullptr; } search{name, owner};
    EnumThreadWindows(GetCurrentThreadId(), [](HWND hwnd, LPARAM data) -> BOOL {
        auto& state = *reinterpret_cast<Search*>(data);
        wchar_t name[64]{}; GetClassNameW(hwnd, name, 64);
        if (_wcsicmp(name, state.name) != 0) return TRUE;
        if (state.owner && GetWindow(hwnd, GW_OWNER) != state.owner) return TRUE;
        state.result = hwnd; return FALSE;
    }, reinterpret_cast<LPARAM>(&search));
    return search.result;
}
enum class Action { Cancel, Settings, UnpinAfterRefresh, DisableWhileOpen, NewCollection, Rename, Delete, PinLume, AddStart, MaterialLiquid };
struct Drive { DockSession* session; Action action; unsigned opened = 0; HWND rootMenu = nullptr; };
Drive* drive = nullptr;
void CALLBACK MenuTimer(HWND, UINT, UINT_PTR timer, DWORD) {
    if (drive->action == Action::MaterialLiquid) {
        if (!drive->rootMenu) {
            const HWND root = Find(L"LumeWidgetMenuWindow");
            if (!root) return;
            drive->rootMenu = root;
            ++drive->opened;
            PostMessageW(root, WM_KEYDOWN, VK_HOME, 0);
            PostMessageW(root, WM_KEYDOWN, VK_DOWN, 0); // Material
            PostMessageW(root, WM_KEYDOWN, VK_RIGHT, 0);
            return;
        }
        const HWND child = Find(L"LumeWidgetMenuWindow", drive->rootMenu);
        if (!child) return;
        KillTimer(nullptr, timer);
        PostMessageW(child, WM_KEYDOWN, VK_HOME, 0); // Liquid is first in Dock's material submenu.
        PostMessageW(child, WM_KEYDOWN, VK_RETURN, 0);
        return;
    }
    const HWND menu = Find(L"LumeWidgetMenuWindow");
    if (!menu) return;
    KillTimer(nullptr, timer);
    ++drive->opened;
    switch (drive->action) {
    case Action::NewCollection:
    case Action::AddStart:
    case Action::PinLume:
    case Action::Rename:
    case Action::Delete:
        PostMessageW(menu, WM_KEYDOWN, VK_HOME, 0);
        if (drive->action == Action::PinLume || drive->action == Action::AddStart) {
            PostMessageW(menu, WM_KEYDOWN, VK_DOWN, 0);
            PostMessageW(menu, WM_KEYDOWN, VK_DOWN, 0);
        }
        if (drive->action == Action::Delete) PostMessageW(menu, WM_KEYDOWN, VK_DOWN, 0);
        PostMessageW(menu, WM_KEYDOWN, VK_RETURN, 0);
        break;
    case Action::UnpinAfterRefresh:
        // A settings/heartbeat update dispatches inside the modal message loop
        // and replaces the session's items vector before the command returns.
        Check(drive->session->HandlePage(PageCommand::DockReflectionOn).has_value(), "refresh during menu");
        PostMessageW(menu, WM_KEYDOWN, VK_END, 0);
        PostMessageW(menu, WM_KEYDOWN, VK_UP, 0);  // 移除图标, immediately above 关闭 Dock
        PostMessageW(menu, WM_KEYDOWN, VK_RETURN, 0);
        break;
    case Action::Settings:
        PostMessageW(menu, WM_KEYDOWN, VK_END, 0);
        PostMessageW(menu, WM_KEYDOWN, VK_UP, 0);
        PostMessageW(menu, WM_KEYDOWN, VK_RETURN, 0);
        break;
    case Action::DisableWhileOpen:
        Check(drive->session->HandlePage(PageCommand::DockDisable).has_value(), "disable while menu open");
        break;
    default: PostMessageW(menu, WM_KEYDOWN, VK_ESCAPE, 0); break;
    }
}
LPARAM At(DockSession& session, float x, float y) {
    RECT bar{}, icons{};
    Check(GetWindowRect(Find(L"LumeNativeDesktopDockBar"), &bar) &&
          GetWindowRect(session.Handle(), &icons), "find Dock layers");
    const double scale = GetDpiForWindow(session.Handle()) / 96.0;
    return MAKELPARAM(bar.left - icons.left + static_cast<int>(std::lround(x * scale)),
                     bar.top - icons.top + static_cast<int>(std::lround(y * scale)));
}
void RightClick(DockSession& session, float x, float y, Action action = Action::Cancel) {
    Drive current{&session, action}; drive = &current;
    const auto timer = SetTimer(nullptr, 0, 20, MenuTimer);
    Check(timer != 0, "start modal menu driver");
    SendMessageW(session.Handle(), WM_RBUTTONUP, 0, At(session, x, y));
    KillTimer(nullptr, timer); drive = nullptr;
    Check(current.opened == 1 && !Find(L"LumeWidgetMenuWindow"), "one real menu opens and closes");
}
void Pump(DWORD ms) {
    const auto end = GetTickCount64() + ms;
    do {
        MSG message{};
        while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) { TranslateMessage(&message); DispatchMessageW(&message); }
        Sleep(2);
    } while (GetTickCount64() < end);
}
void ToggleLatencyProbe(bool animation = false) {
    using namespace lume;
    Check(SUCCEEDED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED)), "initialize toggle fixture COM");
    Files files;
    dock::Preferences prefs;
    prefs.transparent = true;
    prefs.animation = animation;
    prefs.lumeVisible = false;
    prefs.showRunning = false;
    wchar_t windows[MAX_PATH]{};
    Check(GetWindowsDirectoryW(windows, MAX_PATH) != 0, "locate Windows fixture icons");
    const auto root = std::filesystem::path(windows);
    for (const auto& relative : {L"explorer.exe", L"System32\\notepad.exe", L"System32\\Taskmgr.exe"})
        prefs.pinned.push_back((root / relative).u8string());
    Check(dock::Encode(prefs, files.values["toggle-latency.json"]), "encode toggle fixture preferences");
    DockSession session(GetModuleHandleW(nullptr), {"toggle-latency.json", true}, {}, {}, {}, [] { return false; }, &files);
    Check(session.Restore() && !session.Running(), "restore disabled toggle fixture");
    for (unsigned cycle = 0; cycle < 4; ++cycle) {
        const auto start = platform::windows::ui_stall::Now();
        const auto response = session.HandlePage(PageCommand::DockEnable);
        const auto enabledMs = platform::windows::ui_stall::Now() - start;
        Check(response && session.Running(), "enable real native Dock");
        const auto initial = nlohmann::json::parse(*response);
        if (cycle) Check(initial.value("missingIcons", 0u) == 0,
                         "reenabled Dock paints its pinned icons in the first native frame");
        const auto deadline = GetTickCount64() + 5000;
        auto state = initial;
        while (state.value("missingIcons", 0u) && GetTickCount64() < deadline) {
            Pump(5);
            state = nlohmann::json::parse(session.State());
        }
        Check(state.value("missingIcons", 0u) == 0, "fixture icons complete before deadline");
        const auto readyMs = platform::windows::ui_stall::Now() - start;
        const auto stop = platform::windows::ui_stall::Now();
        const auto disabled = session.HandlePage(PageCommand::DockDisable);
        const auto disabledMs = platform::windows::ui_stall::Now() - stop;
        Check(disabled && !session.Running(), "disable real native Dock");
        Check(nlohmann::json::parse(session.State()).value("iconCachePaths", 0u) >= prefs.pinned.size(),
              "disable retains completed bounded icon cache without a worker");
        std::printf("dock-toggle animation=%u cycle=%u enable_ms=%.2f ready_ms=%.2f disable_ms=%.2f first_missing=%u cache=%u\n",
                    animation, cycle, enabledMs, readyMs, disabledMs, initial.value("missingIcons", 0u),
                    nlohmann::json::parse(session.State()).value("iconCachePaths", 0u));
        Pump(20);
    }
    session.Shutdown();
    CoUninitialize();
}
void Drag(HWND window, LPARAM from, LPARAM to) {
    SendMessageW(window, WM_LBUTTONDOWN, MK_LBUTTON, from);
    for (int i = 1; i <= 24; ++i) {
        const int x = GET_X_LPARAM(from) + (GET_X_LPARAM(to) - GET_X_LPARAM(from)) * i / 24;
        const int y = GET_Y_LPARAM(from) + (GET_Y_LPARAM(to) - GET_Y_LPARAM(from)) * i / 24;
        SendMessageW(window, WM_MOUSEMOVE, MK_LBUTTON, MAKELPARAM(x, y)); Pump(4);
    }
    SendMessageW(window, WM_LBUTTONUP, 0, to);
    SendMessageW(window, WM_MOUSELEAVE, 0, 0); Pump(650);
}
LPARAM PanelAt(HWND window, float x, float y) {
    const auto dpi = GetDpiForWindow(window);
    return MAKELPARAM(static_cast<int>(std::lround(x * dpi / 96)), static_cast<int>(std::lround(y * dpi / 96)));
}
void RunningAreaScenario() {
    using namespace lume;
    const auto on = ui::ParsePageCommand(L"v1|dock|showRunning|true");
    const auto off = ui::ParsePageCommand(L"v1|dock|showRunning|false");
    Check(on == PageCommand::DockShowRunningOn && off == PageCommand::DockShowRunningOff,
          "running-area commands map exact boolean values to typed intents");
    for (const auto* invalid : {L"v1|dock|showRunning|1", L"v1|dock|showRunning|False",
                               L"v1|dock|showRunning|true|extra", L"v1|dock|showRunning"}) {
        Check(ui::ParsePageCommand(invalid) == PageCommand::Invalid, "invalid running-area command is rejected");
    }
    Files files;
    dock::Preferences prefs;
    prefs.enabled = prefs.transparent = true;
    prefs.controlCenter = prefs.lumeVisible = true;
    prefs.pinned = {"C:\\LumeContextFixture\\running-area-first.exe", "C:\\LumeContextFixture\\running-area-second.exe"};
    Check(dock::Encode(prefs, files.values["running-area.json"]), "encode running-area fixture");
    auto legacy = nlohmann::json::parse(files.values["running-area.json"]);
    legacy.erase("showRunning");
    legacy.erase("runningPreview");
    legacy.erase("animationDuration");
    legacy.erase("edge");
    legacy.erase("showStartMenu");
    legacy.erase("launchpadEnabled");
    files.values["running-area.json"] = legacy.dump();
    unsigned managerActivations = 0, trayActivations = 0;
    POINT trayAnchor{};
    shell::DockSessionOptions options{"running-area.json", true};
    options.openNotificationAreaForTest = [&](POINT p) { ++trayActivations; trayAnchor = p; };
    DockSession session(GetModuleHandleW(nullptr), std::move(options), {},
                        [&] { ++managerActivations; }, {}, [] { return true; }, &files);
    Check(session.Snapshot().showRunning, "old configuration without showRunning defaults to enabled");
    Check(session.Restore() && session.Running(), "restore running-area session");
    const auto initial = nlohmann::json::parse(session.State());
    Check(initial.value("animationDuration", 0) == 400, "missing Dock animation duration defaults to 400 ms");
    Check(initial.value("showRunning", false), "native snapshot publishes the default running-area state");
    Check(initial.value("edge", "") == "bottom" && initial.value("showStartMenu", false),
          "legacy preferences keep the bottom edge and show Start");
    for (const auto* edge : {L"top", L"left", L"right", L"bottom"}) {
        const auto command = ui::ParsePageCommand(std::wstring(L"v1|dock|edge|") + edge);
        const auto response = session.HandlePage(command);
        Check(response && nlohmann::json::parse(*response).value("saved", false) &&
              nlohmann::json::parse(*response).value("edge", "") == platform::windows::OrganizerUtf8(edge) &&
              session.Running(), "edge changes are applied and saved by the native session");
    }
    Check(initial.value("launchpadEnabled", false), "older files enable the launchpad by default");
    const auto acrylic = session.HandlePage(ui::ParsePageCommand(L"v1|dock|material|acrylic"));
    Check(acrylic && nlohmann::json::parse(*acrylic).value("material", "") == "acrylic" && session.Snapshot().acrylic,
          "Dock selects and saves acrylic through its native command");
    dock::Preferences acrylicSaved;
    Check(dock::Decode(files.values["running-area.json"], acrylicSaved, platform::windows::dock_sources::PathKey) &&
          acrylicSaved.acrylic && acrylicSaved.pinned == prefs.pinned,
          "Acrylic round-trips without changing pinned apps");
    Check(session.ToggleLaunchpad(), "Dock opens its launchpad while using Acrylic");
    session.ToggleLaunchpad();
    Check(session.HandlePage(PageCommand::DockNoMaterial).has_value() && !session.Snapshot().acrylic,
          "changing Dock material clears acrylic");
    session.HandlePage(ui::ParsePageCommand(L"v1|dock|launchpadScale|83"));
    session.HandlePage(ui::ParsePageCommand(L"v1|dock|launchpadIconScale|77"));
    const auto padOff = session.HandlePage(ui::ParsePageCommand(L"v1|dock|launchpadEnabled|false"));
    Check(padOff && nlohmann::json::parse(*padOff).value("saved", false) && !session.ToggleLaunchpad(),
          "disabled launchpad cannot open");
    dock::Preferences restored;
    Check(dock::Decode(files.values["running-area.json"], restored, platform::windows::dock_sources::PathKey) && !restored.launchpadEnabled &&
          restored.launchpadScale == 83 && restored.launchpadIconScale == 77, "disabling preserves both sizes on disk");
    const auto withoutPad = dock::DockItemsFor(restored, {}, {}, platform::windows::dock_sources::PathKey);
    Check(!withoutPad.empty() && withoutPad.front().kind == dock::Kind::StartMenu &&
          std::none_of(withoutPad.begin(), withoutPad.end(), [](const auto& item){return item.kind == dock::Kind::Launchpad;}),
          "Start stays first when the launchpad is hidden");
    session.HandlePage(ui::ParsePageCommand(L"v1|dock|launchpadEnabled|true"));
    Check(session.Snapshot().launchpadEnabled && session.Snapshot().launchpadScale == 83 &&
          session.Snapshot().launchpadIconScale == 77, "re-enabling restores the saved sizes");
    const auto startOff = session.HandlePage(ui::ParsePageCommand(L"v1|dock|showStartMenu|false"));
    Check(startOff && nlohmann::json::parse(*startOff).value("saved", false) && !session.Snapshot().showStartMenu,
          "Start visibility can be saved independently");
    Check(!nlohmann::json::parse(files.values["running-area.json"]).value("showStartMenu", true),
          "Start visibility persists");
    session.HandlePage(ui::ParsePageCommand(L"v1|dock|showStartMenu|true"));
    Check(!initial.value("runningPreview", true), "existing configurations keep app icons");
    const auto preview = session.HandlePage(ui::ParsePageCommand(L"v1|dock|runningPreview|true"));
    Check(preview && nlohmann::json::parse(*preview).value("runningPreview", false) &&
          session.Snapshot().runningPreview, "preview mode is applied by the native session");
    const auto reply = session.HandlePage(off);
    Check(reply.has_value(), "running-area switch is accepted by the real session");
    const auto disabled = nlohmann::json::parse(*reply);
    Check(disabled.value("saved", false) && !disabled.value("showRunning", true) &&
          !session.Snapshot().showRunning && session.Running(), "turning off saves and retains the Dock runtime");
    Check(!nlohmann::json::parse(files.values["running-area.json"]).value("showRunning", true),
          "running-area setting is written to preferences");
    wchar_t module[32768]{}; GetModuleFileNameW(nullptr, module, 32768);
    const auto lumePath = platform::windows::OrganizerUtf8(module);
    const std::vector<dock::RunningApp> apps{{"C:\\LumeContextFixture\\other-running.exe", "Other running app"}};
    const auto hidden = dock::DockItemsFor(session.Snapshot(), prefs.pinned, apps,
        platform::windows::dock_sources::PathKey, lumePath, true);
    Check(std::none_of(hidden.begin(), hidden.end(), [](const auto& item) {
        return item.kind == dock::Kind::Running || item.kind == dock::Kind::Window;
    }) && std::count_if(hidden.begin(), hidden.end(), [](const auto& item) {
        return item.kind == dock::Kind::Separator;
    }) == 1, "disabled running area removes running items and retains only the control-center separator");
    Check(std::count_if(hidden.begin(), hidden.end(), [](const auto& item) { return item.kind == dock::Kind::Pinned; }) == 2 &&
          std::count_if(hidden.begin(), hidden.end(), [](const auto& item) { return item.kind == dock::Kind::Lume; }) == 1 &&
          hidden.front().kind == dock::Kind::Launchpad && hidden.back().kind == dock::Kind::SystemTray,
          "fixed applications, fixed Lume, launchpad and control center stay visible");
    Check(disabled.value("visibleItems", std::size_t{0}) == hidden.size() &&
          initial.value("visibleItems", std::size_t{0}) > hidden.size(),
          "real Dock item projection removes the manager running entry immediately");
    const auto clickSystem = [&](const std::vector<dock::Item>& projection, dock::Kind kind) {
        const auto item = std::find_if(projection.begin(), projection.end(), [=](const auto& i) { return i.kind == kind; });
        Check(item != projection.end(), "expected system icon is visible");
        SendMessageW(session.Handle(), WM_MOUSELEAVE, 0, 0);
        const auto slot = DockWindow::Slot(projection, item - projection.begin());
        const auto point = At(session, slot.x + slot.width / 2, 50);
        SendMessageW(session.Handle(), WM_LBUTTONDOWN, MK_LBUTTON, point);
        SendMessageW(session.Handle(), WM_LBUTTONUP, 0, point);
    };
    Pump(350);
    clickSystem(hidden, dock::Kind::SystemTray);
    Check(trayActivations == 0, "Control Center does not open the system tray");
    clickSystem(hidden, dock::Kind::NotificationArea);
    RECT dockBounds{};
    Check(trayActivations == 1, "only the separate tray icon opens the tray");
    Check(GetWindowRect(Find(L"LumeNativeDesktopDockBar"), &dockBounds) && trayAnchor.y < dockBounds.top &&
          trayAnchor.x > dockBounds.left && trayAnchor.x < dockBounds.right, "notification overflow is anchored above the Dock bar");
    const auto trayOff = session.HandlePage(ui::ParsePageCommand(L"v1|dock|showNotificationArea|false"));
    Check(trayOff && !nlohmann::json::parse(*trayOff).value("showNotificationArea", true) && session.Snapshot().controlCenter,
          "the tray setting hides only the tray, not Control Center");
    const auto trayOn = session.HandlePage(ui::ParsePageCommand(L"v1|dock|showNotificationArea|true"));
    Check(trayOn && nlohmann::json::parse(*trayOn).value("showNotificationArea", false), "restore the separate tray icon");

    const auto stored = files.values["running-area.json"];
    files.failWrites = true;
    const auto failed = session.HandlePage(on);
    Check(failed.has_value() && !nlohmann::json::parse(*failed).value("saved", true) &&
          !nlohmann::json::parse(*failed).value("showRunning", true) && !session.Snapshot().showRunning &&
          files.values["running-area.json"] == stored, "failed running-area save restores the prior state and file");
    Check(nlohmann::json::parse(session.State()).value("visibleItems", std::size_t{0}) == hidden.size(),
          "failed save also restores the actual visible item projection");
    files.failWrites = false;
    session.Refresh();
    Check(!session.Snapshot().showRunning && session.Snapshot().pinned == prefs.pinned,
          "background refresh preserves the disabled section and pinned order");
    session.Shutdown();
    DockSession reopened(GetModuleHandleW(nullptr), {"running-area.json", true}, {}, {}, {}, [] { return true; }, &files);
    Check(reopened.Snapshot().runningPreview && !reopened.Snapshot().showRunning && reopened.Restore() && reopened.Running(),
          "disabled running area survives session destruction and reopening");
    const auto reset = reopened.HandlePage(PageCommand::DockReset);
    Check(reset.has_value() && nlohmann::json::parse(*reset).value("saved", false) &&
          reopened.Snapshot().animationDuration == 400 && reopened.Snapshot().runningPreview && reopened.Snapshot().showRunning && reopened.Snapshot().pinned == prefs.pinned && reopened.Snapshot().controlCenter,
          "restore defaults enables the running area and preserves previews, fixed apps and control center");
    const auto resetPreferences=nlohmann::json::parse(files.values["running-area.json"]);
    Check(resetPreferences.value("showRunning", false)&&resetPreferences.value("runningPreview", false),
          "restore defaults persists the enabled running area and selected preview layout");
    Check(managerActivations == 0, "configuration changes never launch or activate an application");
    reopened.Shutdown();
}
void SummonEdgeScenario() {
    using lume::dock::Edge;
    using lume::platform::windows::DisplayMonitor;
    using lume::platform::windows::DockSummonEdge;
    const DisplayMonitor primary{L"DISPLAY1", {0, 0, 1440, 900}, {0, 0, 1440, 860}, true};
    const DisplayMonitor secondary{L"DISPLAY2", {-1440, -180, 0, 900}, {-1440, -180, 0, 860}, false};
    const std::vector<DisplayMonitor> monitors{primary, secondary};
    DockSummonEdge edge;
    edge.Reset(POINT{-500, 899}, monitors, Edge::Bottom);
    Check(!edge.Move({-400, 899}, monitors, Edge::Bottom), "starting on a Dock edge does not summon immediately");
    Check(!edge.Move({-400, 859}, monitors, Edge::Bottom), "the work area boundary is not the physical screen edge");
    Check(edge.Move({-400, 899}, monitors, Edge::Bottom) == std::size_t{1},
          "entering the bottom physical edge selects the negative-coordinate monitor");
    Check(!edge.Move({10, 899}, monitors, Edge::Bottom), "crossing aligned bottom edges does not repeatedly summon");
    Check(!edge.Move({10, 898}, monitors, Edge::Bottom) &&
          edge.Move({10, 899}, monitors, Edge::Bottom) == std::size_t{0},
          "leaving the edge re-arms a new summon on the primary monitor");

    const std::vector<DisplayMonitor> primaryOnly{primary};
    edge.Reset(POINT{10, 898}, primaryOnly, Edge::Bottom);
    Check(!edge.Move({-400, 899}, primaryOnly, Edge::Bottom), "edges on unconfigured monitors do not summon Dock");
    Check(!edge.Move({1440, 899}, primaryOnly, Edge::Bottom) &&
          !edge.Move({10, 900}, primaryOnly, Edge::Bottom), "monitor bounds exclude the right and bottom endpoints");

    struct EdgeSample { Edge side; POINT inside, atEdge; };
    for (const auto& sample : {EdgeSample{Edge::Top, {-400, -179}, {-400, -180}},
                               EdgeSample{Edge::Left, {-1439, 300}, {-1440, 300}},
                               EdgeSample{Edge::Right, {-2, 300}, {-1, 300}}}) {
        edge.Reset(sample.inside, monitors, sample.side);
        Check(edge.Move(sample.atEdge, monitors, sample.side) == std::size_t{1},
              "top, left and right Dock edges respect the selected monitor bounds");
    }
}
void DisplayScenario() {
    using namespace lume::platform::windows;
    const DisplayMonitor primary{L"DISPLAY1", {0,0,1440,900}, {0,0,1440,860}, true, L"A", L"First panel"};
    const DisplayMonitor secondary{L"DISPLAY2", {-1440,0,0,900}, {-1440,0,0,860}, false, L"B", L"Second panel"};
    std::vector<DisplayMonitor> monitors{primary,secondary};
    Files files;
    lume::dock::Preferences prefs;
    prefs.enabled = prefs.transparent = true;
    Check(lume::dock::Encode(prefs, files.values["screens"]), "encode screen fixture");
    DockSession session(GetModuleHandleW(nullptr), {"screens",true,{},[&]{return monitors;}}, {}, {}, {}, {}, &files);
    auto choose = [&](int screen) {
        const auto result = session.HandlePage(lume::ui::ParsePageCommand(L"v1|dock|screen|" + std::to_wstring(screen)));
        return result && nlohmann::json::parse(*result).value("saved",false);
    };
    auto bars = [] {
        std::vector<bool> onPrimary;
        EnumThreadWindows(GetCurrentThreadId(), [](HWND window, LPARAM data) -> BOOL {
            wchar_t name[128]{}; GetClassNameW(window,name,128);
            RECT rect{};
            if (std::wstring(name) == lume::window_ids::DockIconsClass && IsWindowVisible(window) && GetWindowRect(window,&rect))
                reinterpret_cast<std::vector<bool>*>(data)->push_back((rect.left+rect.right)/2 >= 0);
            return TRUE;
        }, reinterpret_cast<LPARAM>(&onPrimary));
        std::sort(onPrimary.begin(),onPrimary.end());
        return onPrimary;
    };
    Check(session.Restore() && bars()==std::vector<bool>{true}, "default Dock stays on primary");
    Check(choose(0) && bars()==std::vector<bool>{false,true}, "all displays have separate Dock windows");
    Check(choose(2) && bars()==std::vector<bool>{false}, "single secondary Dock at negative coordinates");
    const auto saved = files.values.at("screens");
    Check(nlohmann::json::parse(saved)["screenIdentity"]=="B", "Dock saves the selected physical screen");
    files.failWrites=true;
    Check(!choose(0) && bars()==std::vector<bool>{false}, "failed save restores single-screen projection");
    files.failWrites=false;
    monitors={primary};
    Check(session.Restore() && bars()==std::vector<bool>{true} && session.Snapshot().screen==2, "disconnected screen falls back without overwriting preference");
    Check(!choose(2), "stale screen choice is rejected");
    auto replacement = secondary;
    replacement.identity = L"C";
    monitors.push_back(replacement);
    Check(session.Restore() && bars()==std::vector<bool>{true} && nlohmann::json::parse(session.State())["screen"]>2,
          "a replacement in the same slot stays unselected");
    monitors={secondary,primary};
    std::swap(monitors[0].device,monitors[1].device);
    Check(!choose(2) && files.values.at("screens")==saved, "a pending click cannot bind to a different monitor");
    const auto reordered=nlohmann::json::parse(session.State());
    Check(bars()==std::vector<bool>{false} && reordered["screen"]==1 &&
          reordered["screenNames"]==nlohmann::json({"Second panel","First panel"}), "Dock and labels follow the returning monitor");
    session.Shutdown();
    DockSession reopened(GetModuleHandleW(nullptr), {"screens",true,{},[&]{return monitors;}}, {}, {}, {}, {}, &files);
    Check(reopened.Restore() && bars()==std::vector<bool>{false} && nlohmann::json::parse(reopened.State())["screen"]==1,
          "saved Dock binding survives restart with different device numbers");
    reopened.Shutdown();
    prefs.screen=2;
    Check(lume::dock::Encode(prefs, files.values["screens"]), "encode legacy screen choice");
    monitors={primary};
    DockSession legacy(GetModuleHandleW(nullptr), {"screens",true,{},[&]{return monitors;}}, {}, {}, {}, {}, &files);
    Check(legacy.Restore() && bars()==std::vector<bool>{true} && legacy.Snapshot().screenIdentity.empty(),
          "a missing legacy slot cannot bind to the fallback");
    monitors.push_back(secondary);
    Check(legacy.Restore() && bars()==std::vector<bool>{false} && legacy.Snapshot().screenIdentity=="B", "reconnected legacy screen restored");
    legacy.Shutdown();
    const auto live = ConnectedDisplayMonitors();
    if (live.size() >= 2) {
        DockSession actual(GetModuleHandleW(nullptr), {"screens",true}, {}, {}, {}, {}, &files);
        RECT rect{};
        Check(actual.Restore() && GetWindowRect(Find(lume::window_ids::DockIconsClass), &rect), "read physical Dock position");
        const POINT center{(rect.left+rect.right)/2,(rect.top+rect.bottom)/2};
        Check(PtInRect(&live[1].bounds,center) && nlohmann::json::parse(actual.State())["screen"]==2,
              "legacy screen 2 places Dock on the second wallpaper display");
        std::printf("Dock screen 2 %s center=(%ld,%ld) id=%llu\n",OrganizerUtf8(live[1].friendlyName).c_str(),
                    center.x,center.y,live[1].id);
        actual.Shutdown();
    }
}
void StartupRecoveryScenario() {
    Check(SUCCEEDED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED)), "initialize startup recovery fixture COM");
    using lume::platform::windows::DisplayMonitor;
    const DisplayMonitor primary{L"DISPLAY1", {0,0,1440,900}, {0,0,1440,860}, true};
    for (const bool disableBeforeRetry : {false, true}) {
        Files files;
        lume::dock::Preferences prefs;
        prefs.enabled = prefs.transparent = true;
        prefs.controlCenter = prefs.launchpadEnabled = false;
        const std::string path = "startup-recovery.json";
        Check(lume::dock::Encode(prefs, files.values[path]), "encode enabled startup recovery fixture");
        const auto savedBeforeRestore = files.values.at(path);
        std::vector<DisplayMonitor> monitors;
        unsigned inventoryReads = 0, notifications = 0;
        nlohmann::json notifiedState;
        bool notifiedAttention = true;
        DockSession session(GetModuleHandleW(nullptr), {path, true, {}, [&] {
            ++inventoryReads;
            return monitors;
        }}, [&](const std::wstring& state, bool attention) {
            ++notifications;
            notifiedState = nlohmann::json::parse(state);
            notifiedAttention = attention;
        }, {}, {}, {}, &files);

        Check(!session.Restore() && !session.Running() && session.Snapshot().enabled,
              "missing startup monitor prevents Dock creation without disabling the saved setting");
        if (disableBeforeRetry) {
            const auto result = session.HandlePage(PageCommand::DockDisable);
            Check(result && nlohmann::json::parse(*result).value("saved", false) && !session.Snapshot().enabled,
                  "user can save Dock disabled while startup recovery is pending");
            const auto readsAtDisable = inventoryReads;
            const auto notificationsAtDisable = notifications;
            monitors.push_back(primary);
            Pump(1800);
            Check(!session.Running() && !session.Handle() && inventoryReads == readsAtDisable &&
                  notifications == notificationsAtDisable, "user disable prevents pending Dock startup recovery");
        } else {
            monitors.push_back(primary);
            const auto deadline = GetTickCount64() + 5000;
            while (!session.Running() && GetTickCount64() < deadline) Pump(20);
            Check(session.Running() && session.Handle() && IsWindowVisible(session.Handle()),
                  "Dock automatically creates a visible window once the startup monitor is available");
            Check(notifications == 1 && !notifiedAttention && notifiedState.value("running", false) &&
                  notifiedState.value("error", std::string("missing")).empty(),
                  "successful Dock startup recovery publishes running state and clears the error");
            Check(files.values.at(path) == savedBeforeRestore, "startup recovery leaves saved Dock settings intact");
        }
        session.Shutdown();
    }
    CoUninitialize();
}
struct NativeMenuDrive {
    WNDPROC previous = nullptr;
    unsigned opened = 0;
    bool wrapped = false;
};
thread_local NativeMenuDrive* nativeMenu = nullptr;
LRESULT CALLBACK InspectNativeMenu(HWND hwnd, UINT message, WPARAM w, LPARAM l) {
    if (message == WM_INITMENUPOPUP && nativeMenu->opened == 0) {
        const auto menu = reinterpret_cast<HMENU>(w);
        const auto submenu = GetSubMenu(menu, 0);
        wchar_t label[40]{};
        GetMenuStringW(menu, 0, label, ARRAYSIZE(label), MF_BYPOSITION);
        ++nativeMenu->opened;
        nativeMenu->wrapped = GetMenuItemCount(menu) == 1 && wcscmp(label, L"LumeDesktop") == 0 &&
                              submenu && GetMenuItemCount(submenu) > 0;
    }
    return CallWindowProcW(nativeMenu->previous, hwnd, message, w, l);
}
void CALLBACK DismissNativeMenu(HWND, UINT, UINT_PTR, DWORD) { EndMenu(); }
void ShellMenuScenario() {
    using namespace lume::platform::windows;
    using lume::dock::Kind;
    const auto module = GetModuleHandleW(nullptr);
    wchar_t windows[MAX_PATH]{}, system[MAX_PATH]{};
    const auto windowsLength = GetWindowsDirectoryW(windows, MAX_PATH);
    const auto systemLength = GetSystemDirectoryW(system, MAX_PATH);
    Check(windowsLength && windowsLength < MAX_PATH && systemLength && systemLength < MAX_PATH,
          "locate existing folders for Shell context menu fixture");
    Files files;
    lume::dock::Preferences prefs;
    prefs.enabled = prefs.transparent = true;
    prefs.lumeVisible = prefs.showRunning = prefs.showStartMenu = false;
    prefs.controlCenter = true;
    prefs.pinned = {OrganizerUtf8(windows), OrganizerUtf8(system)};
    Check(lume::dock::Encode(prefs, files.values["shell-menu.json"]), "save Shell context menu fixture");
    lume::shell::DockSessionOptions options{"shell-menu.json", true};
    DockShellMenuAction action = DockShellMenuAction::None;
    bool submit = true;
    unsigned requests = 0, settings = 0;
    HWND owner = nullptr, reply = nullptr;
    POINT anchor{};
    std::wstring target;
    DockShellMenuOptions projected;
    UINT_PTR token = 0;
    const auto respond = [&] {
        Check(PostMessageW(reply, DockShellMenuResultMessage, token, static_cast<LPARAM>(action)) != FALSE,
              "post asynchronous system menu action");
    };
    options.shellContextMenu = [&](HWND parent, POINT where, const std::wstring& path,
                                   DockShellMenuOptions menu, HWND resultWindow, UINT_PTR resultToken) {
        ++requests;
        owner = parent; anchor = where; target = path; projected = menu;
        reply = resultWindow; token = resultToken;
        Check(IsWindow(reply) && token, "system menu has a live reply window and request token");
        if (submit && action != DockShellMenuAction::Unpin) respond();
        return submit;
    };
    DockSession session(module, std::move(options), {}, {}, [&] { ++settings; }, {}, &files);
    Check(session.Restore() && session.Running(), "restore Dock with Shell menu service");
    const auto items = lume::dock::DockItemsFor(prefs, prefs.pinned, {}, dock_sources::PathKey);
    Check(items.front().kind == Kind::Launchpad && items.back().kind == Kind::SystemTray,
          "fixture contains both built-in Dock controls");
    const auto click = [&](std::size_t index, bool fallback = false) {
        const auto slot = DockWindow::Slot(items, index);
        const auto at = At(session, slot.x + slot.width / 2, 50);
        POINT expected{GET_X_LPARAM(at), GET_Y_LPARAM(at)};
        Check(ClientToScreen(session.Handle(), &expected) != FALSE, "locate Shell popup anchor");
        const HWND window = session.Handle();
        NativeMenuDrive inspection;
        nativeMenu = &inspection;
        inspection.previous = reinterpret_cast<WNDPROC>(SetWindowLongPtrW(
            window, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(InspectNativeMenu)));
        Check(inspection.previous != nullptr, "observe the native popup menu on its owner window");
        const auto timer = SetTimer(nullptr, 0, 20, DismissNativeMenu);
        Check(timer != 0, "start Shell menu fallback driver");
        SendMessageW(window, WM_RBUTTONUP, 0, at);
        Pump(60);
        KillTimer(nullptr, timer);
        SetWindowLongPtrW(window, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(inspection.previous));
        nativeMenu = nullptr;
        Check(inspection.opened == (fallback ? 1u : 0u) && (!fallback || inspection.wrapped),
              "when needed, the fallback opens just one LumeDesktop submenu");
        return expected;
    };
    const auto folder = DockWindow::Slot(items, 1);
    RightClick(session, folder.x + folder.width / 2, 96, Action::Settings);
    const auto nextFolder = DockWindow::Slot(items, 2);
    RightClick(session, (folder.x + folder.width + nextFolder.x) / 2, 50);
    Check(requests == 0 && settings == 1, "bar space under and between icons keeps the original Dock menu");
    for (const auto index : {std::size_t{0}, items.size() - 1}) {
        const auto slot = DockWindow::Slot(items, index);
        RightClick(session, slot.x + slot.width / 2, 50, Action::Settings);
    }
    Check(requests == 0 && settings == 3, "Launchpad and Control Center expose Dock settings on their root menu");
    settings = 0;
    const auto first = click(1);
    Check(requests == 1 && owner == session.Handle() && anchor.x == first.x && anchor.y == first.y &&
          dock_sources::PathKey(OrganizerUtf8(target)) == dock_sources::PathKey(prefs.pinned[0]) &&
          (projected.actions & DockShellMenuBit(DockShellMenuAction::Unpin)) &&
          !(projected.actions & DockShellMenuBit(DockShellMenuAction::CloseWindow)) &&
          session.Snapshot().pinned == prefs.pinned,
          "a pinned folder delegates to Shell at the clicked point; dismissing changes nothing");

    submit = false; click(2, true);
    Check(requests == 2 && session.Snapshot().pinned == prefs.pinned, "submission failure leaves Dock state unchanged");
    submit = true; action = DockShellMenuAction::Unavailable; click(2, true);
    Check(requests == 3 && session.Snapshot().pinned == prefs.pinned, "asynchronous menu failure leaves Dock state unchanged");

    action = DockShellMenuAction::Settings; click(2);
    respond(); Pump(60);
    Check(requests == 4 && settings == 1, "settings choice reaches Dock once even if its result is repeated");
    action = DockShellMenuAction::Unpin; click(2);
    Check(session.Snapshot().pinned == prefs.pinned, "unpin waits for the system menu selection");
    session.Refresh();
    respond(); Pump(80);
    lume::dock::Preferences persisted;
    Check(requests == 5 && session.Snapshot().pinned == std::vector<std::string>{prefs.pinned.front()} &&
          lume::dock::Decode(files.values["shell-menu.json"], persisted, dock_sources::PathKey) &&
          persisted.pinned == session.Snapshot().pinned,
          "system menu unpins and saves the clicked target after the Dock item list refreshes");
    session.Shutdown();
}
void Scenario() {
    Check(SUCCEEDED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED)), "initialize COM");
    ShellMenuScenario();
    {
        Files files;
        lume::dock::Preferences prefs;
        prefs.enabled = prefs.transparent = true;
        prefs.showStartMenu = false;
        prefs.summonEnabled = true;
        prefs.summonShortcutCode = 7 * 256 + VK_F24; // Ctrl+Alt+Shift+F24 on the isolated desktop.
        prefs.pinned = {"C:\\LumeContextFixture\\first-application.exe", "C:\\LumeContextFixture\\second-application.exe",
                        "C:\\LumeContextFixture\\third-application.exe"};
        Check(lume::dock::Encode(prefs, files.values["dock.json"]), "encode in-memory preferences");
        unsigned settings = 0;
        lume::shell::DockSessionOptions options{"dock.json", true};
        std::vector<int> startEvents;
        options.sendStartInput = [&](UINT count, INPUT* input, int) {
            for (UINT i = 0; i < count; ++i) {
                const int key = input[i].ki.wVk;
                startEvents.push_back(input[i].ki.dwFlags & KEYEVENTF_KEYUP ? -key : key);
            }
            return count;
        };
        DockSession session(GetModuleHandleW(nullptr), std::move(options), {}, {}, [&] { ++settings; }, [] { return false; }, &files);
        Check(session.Restore() && session.Running(), "restore real Dock session");
        const HWND helper = FindWindowExW(HWND_MESSAGE, nullptr, L"LumeDockSession", nullptr);
        Check(helper && GetWindowThreadProcessId(helper, nullptr) == GetCurrentThreadId() &&
              nlohmann::json::parse(session.State()).value("summonHotkeyRegistered", false),
              "find the session helper with the registered summon hotkey");
        const HWND icons = session.Handle(), bar = Find(lume::window_ids::DockBarClass);
        Check(icons && bar, "find both Dock layers for the summon test");
        const auto topmost = [](HWND window) { return (GetWindowLongPtrW(window, GWL_EXSTYLE) & WS_EX_TOPMOST) != 0; };
        const auto summon = [&] {
            constexpr WPARAM summonHotkeyId = 0x7b6;
            SendMessageW(helper, WM_HOTKEY, summonHotkeyId, MAKELPARAM(MOD_CONTROL | MOD_ALT | MOD_SHIFT, VK_F24));
        };
        Check(!topmost(icons) && !topmost(bar), "Dock initially stays in the desktop band");
        summon();
        Check(topmost(icons) && topmost(bar), "the summon shortcut raises both Dock layers");
        summon();
        Check(!topmost(icons) && !topmost(bar), "pressing the shortcut again restores both Dock layers");
        const auto changeSummonMode = [&](PageCommand command) {
            const auto result = session.HandlePage(command);
            Check(result && nlohmann::json::parse(*result).value("saved", false), "save the chosen Dock summon mode");
            return nlohmann::json::parse(*result);
        };
        summon();
        Check(topmost(icons) && topmost(bar), "raise Dock before changing modes");
        const auto edgeState = changeSummonMode(PageCommand::DockSummonEdgeMode);
        Check(edgeState.value("summonEnabled", false) && edgeState.value("summonMode", "") == "edge" &&
              !edgeState.value("summonHotkeyRegistered", true),
              "edge mode stays enabled with the old shortcut unregistered");
        Check(!topmost(icons) && !topmost(bar), "switching modes restores both layers to the desktop band");
        summon();
        Check(!topmost(icons) && !topmost(bar), "a stale hotkey message cannot raise Dock in edge mode");
        const auto shortcutState = changeSummonMode(PageCommand::DockSummonShortcutMode);
        Check(shortcutState.value("summonMode", "") == "shortcut" && shortcutState.value("summonHotkeyRegistered", false) &&
              session.Snapshot().summonShortcutCode == prefs.summonShortcutCode,
              "switching back to shortcut mode re-registers the same custom shortcut");
        summon();
        Check(topmost(icons) && topmost(bar), "the restored shortcut raises Dock again");
        summon();
        const auto items = lume::dock::DockItems(prefs.pinned, prefs.pinned, {},
            lume::platform::windows::dock_sources::PathKey);
        for (int i = 0; i < 10; ++i) {
            RightClick(session, 2, 50);  // padding: no Item exists
            RightClick(session, DockWindow::Width(items) - 2, 50);
            RightClick(session, 30, 3);  // above the icon hit area
        }
        RightClick(session, 2, 50, Action::Settings);
        Check(settings == 1 && session.Running(), "background menu routes to settings without exiting");
        {
            unsigned requests = 0;
            PageCommand selected = PageCommand::Invalid;
            HWND source = nullptr;
            const auto before = session.Snapshot();
            const auto stored = files.values["dock.json"];
            session.SetMaterialSelectionHandler([&](PageCommand command, HWND owner) {
                ++requests; selected = command; source = owner;
            });
            RightClick(session, 2, 50, Action::MaterialLiquid);
            Check(requests == 1 && selected == PageCommand::DockLiquidGlass && source == session.Handle(),
                  "real Dock material submenu sends one typed intent with its source window");
            Check(session.Snapshot().frosted == before.frosted && session.Snapshot().transparent == before.transparent &&
                  files.values["dock.json"] == stored, "material intent waits for host replay without applying or saving preferences");
            Check(session.HandlePage(selected).has_value() && !session.Snapshot().frosted &&
                  !session.Snapshot().transparent && requests == 1, "host material replay applies once without requesting recursively");
            session.SetMaterialSelectionHandler({});
            Check(session.HandlePage(PageCommand::DockNoMaterial).has_value() && session.Snapshot().transparent,
                  "clearing the host material port preserves isolated session handling");
        }
        for(const auto& value:{std::pair{L"v1|dock|launchpadScale|83",83},std::pair{L"v1|dock|launchpadIconScale|50",50}}){
            const auto command=lume::ui::ParsePageCommand(value.first);
            Check(command!=PageCommand::Invalid&&session.HandlePage(command).has_value(),"launchpad size applies through session");
        }
        Check(session.Snapshot().launchpadScale==83&&session.Snapshot().launchpadIconScale==50,"session owns independent launchpad preferences");
        const auto stored=files.values["dock.json"];files.failWrites=true;
        session.HandlePage(lume::ui::ParsePageCommand(L"v1|dock|launchpadIconScale|120"));
        Check(session.Snapshot().launchpadIconScale==50&&files.values["dock.json"]==stored,"failed scale save restores previous runtime and file");
        files.failWrites=false;
        session.HandlePage(lume::ui::ParsePageCommand(L"v1|dock|launchpadScale|100"));
        session.HandlePage(lume::ui::ParsePageCommand(L"v1|dock|launchpadIconScale|100"));
        for (const std::size_t index : {0u, 1u, 2u, 3u}) {
            const auto slot = DockWindow::Slot(items, index);
            RightClick(session, slot.x + slot.width / 2, 50);
        }
        const auto pinned = DockWindow::Slot(items, 2);
        RightClick(session, pinned.x + pinned.width / 2, 50, Action::UnpinAfterRefresh);
        Check(session.Snapshot().pinned == std::vector<std::string>{prefs.pinned[1], prefs.pinned[2]},
              "menu command keeps the original item after list replacement");
        RightClick(session, 2, 50, Action::AddStart); Pump(600);
        Check(session.Snapshot().showStartMenu, "background menu pins the Start menu");
        const auto startSlot = DockWindow::Slot({{lume::dock::Kind::Launchpad}, {lume::dock::Kind::StartMenu}}, 1);
        const auto startPoint = At(session, startSlot.x + startSlot.width / 2, 42);
        const auto beforeStart = files.values["dock.json"];
        SendMessageW(session.Handle(), WM_RBUTTONUP, 0, startPoint);
        Check(startEvents == std::vector<int>{VK_LWIN, 'X', -'X', -VK_LWIN} &&
              files.values["dock.json"] == beforeStart, "Start right-click requests Windows Quick Link without changing the pin");
        startEvents.clear();
        SendMessageW(session.Handle(), WM_LBUTTONDOWN, MK_LBUTTON, startPoint);
        SendMessageW(session.Handle(), WM_LBUTTONUP, 0, startPoint);
        Check(startEvents == std::vector<int>{VK_LWIN, -VK_LWIN}, "Start left-click still opens Windows Start");
        Drag(session.Handle(), startPoint,
             MAKELPARAM(GET_X_LPARAM(startPoint), GET_Y_LPARAM(startPoint) - 155));
        Check(!session.Snapshot().showStartMenu, "dragging Start out of Dock unpins it");
        lume::dock::Preferences savedStart;
        Check(lume::dock::Decode(files.values["dock.json"], savedStart, lume::platform::windows::dock_sources::PathKey) &&
              !savedStart.showStartMenu, "Start removal survives decoding settings");
        RightClick(session, 2, 50, Action::NewCollection); Pump(600);
        Check(session.Snapshot().dockCollections.size() == 1, "background right click creates Dock collection");
        const auto id = session.Snapshot().dockCollections[0];
        const auto currentItems = lume::dock::DockItemsFor(session.Snapshot(), session.Snapshot().pinned, {},
            lume::platform::windows::dock_sources::PathKey);
        Check(currentItems[1].kind == lume::dock::Kind::Collection, "collection initially next to launchpad");
        const auto groupSlot = DockWindow::Slot(currentItems, 1), source = DockWindow::Slot(currentItems, 3);
        files.failWrites = true;
        Drag(session.Handle(), At(session, source.x + source.width / 2, 50), At(session, groupSlot.x + groupSlot.width / 2, 50));
        Check(session.Snapshot().pinned.size() == 2 && lume::dock::FindCollection(session.Snapshot(), id)->paths.empty(),
              "save failure retains source icon and empty collection");
        files.failWrites = false;
        for (int i = 0; i < 2; ++i) {
            Drag(session.Handle(), At(session, source.x + source.width / 2, 50), At(session, groupSlot.x + groupSlot.width / 2, 50));
        }
        Check(session.Snapshot().pinned.empty() && lume::dock::FindCollection(session.Snapshot(), id)->paths ==
              std::vector<std::string>{prefs.pinned[1], prefs.pinned[2]}, "real Dock drags move icons into collection");
        const auto groupAt = At(session, groupSlot.x + groupSlot.width / 2, 50);
        SendMessageW(session.Handle(), WM_LBUTTONDOWN, MK_LBUTTON, groupAt);
        SendMessageW(session.Handle(), WM_LBUTTONUP, 0, groupAt); Pump(600);
        const HWND popup = Find(L"LumeDockCollectionPopup");
        RECT client{};
        Check(popup && IsWindowVisible(popup) && GetClientRect(popup, &client), "collection opens a separate popup");
        const float dpi = GetDpiForWindow(popup) / 96.f;
        Check(client.right / dpi < 430 && client.bottom / dpi < 450 && !IsWindowVisible(Find(L"LumeDockLaunchpad")),
              "small popup does not open or depend on the large launchpad");
        RightClick(session, groupSlot.x + groupSlot.width / 2, 50, Action::Rename);
        const HWND edit = Find(L"EDIT", popup);
        Check(edit && IsWindowVisible(edit), "Dock collection rename opens native edit");
        SetWindowTextW(edit, L"我的 Dock 收纳"); SendMessageW(edit, WM_KEYDOWN, VK_RETURN, 0); Pump(60);
        Check(lume::dock::FindCollection(session.Snapshot(), id)->title == "我的 Dock 收纳" && !IsWindowVisible(edit),
              "rename saves and restores popup title without a search state");
        const auto layout = lume::platform::windows::LaunchpadWindow::PopupLayoutFor(client.right / dpi, client.bottom / dpi);
        const auto cell0 = lume::platform::windows::LaunchpadWindow::Cell(layout, 0);
        const auto cell1 = lume::platform::windows::LaunchpadWindow::Cell(layout, 1);
        Drag(popup, PanelAt(popup, cell0.x + cell0.width / 2, cell0.y + cell0.height / 2),
             PanelAt(popup, cell1.x + cell1.width / 2, cell1.y + cell1.height / 2));
        Check(lume::dock::FindCollection(session.Snapshot(), id)->paths[0] == prefs.pinned[2], "popup native drag saves member ordering");
        POINT outside{GET_X_LPARAM(At(session, groupSlot.x + groupSlot.width + 100, 50)), GET_Y_LPARAM(At(session, groupSlot.x + groupSlot.width + 100, 50))};
        ClientToScreen(session.Handle(), &outside); ScreenToClient(popup, &outside);
        Drag(popup, PanelAt(popup, cell0.x + cell0.width / 2, cell0.y + cell0.height / 2), MAKELPARAM(outside.x, outside.y));
        Check(session.Snapshot().pinned == std::vector<std::string>{prefs.pinned[2]} &&
              lume::dock::FindCollection(session.Snapshot(), id)->paths == std::vector<std::string>{prefs.pinned[1]},
              "dragging member from popup back to Dock is atomic");
        session.HandlePage(lume::ui::ParsePageCommand(L"v1|dock|launchpadScale|83"));
        session.HandlePage(lume::ui::ParsePageCommand(L"v1|dock|launchpadIconScale|57"));
        session.HandlePage(lume::ui::ParsePageCommand(L"v1|dock|iconScale|73"));
        session.HandlePage(lume::ui::ParsePageCommand(L"v1|dock|reflectionRatio|80"));
        session.HandlePage(lume::ui::ParsePageCommand(L"v1|dock|reflectionTransparency|50"));
        session.HandlePage(PageCommand::DockReflectionOff);
        session.Shutdown();
        DockSession restarted(GetModuleHandleW(nullptr), {"dock.json", true}, {}, {}, {}, [] { return false; }, &files);
        Check(restarted.Snapshot().launchpadScale == 83 && restarted.Snapshot().launchpadIconScale == 57 &&
              restarted.Snapshot().iconScale == 73 && !restarted.Snapshot().reflection &&
              restarted.Snapshot().reflectionRatio == 80 && restarted.Snapshot().reflectionTransparency == 50,
              "nondefault Dock scales, disabled reflection and its percentages survive restart");
        Check(restarted.Restore() && restarted.Snapshot().dockCollections == std::vector<std::string>{id} &&
              lume::dock::FindCollection(restarted.Snapshot(), id)->title == "我的 Dock 收纳" && restarted.Snapshot().pinned.size() == 1,
              "collection binding title members and Dock items persist after restart");
        restarted.HandlePage(lume::ui::ParsePageCommand(L"v1|dock|iconScale|100"));
        Pump(400);
        RightClick(restarted, groupSlot.x + groupSlot.width / 2, 50, Action::Delete); Pump(300);
        Check(restarted.Snapshot().dockCollections.empty() && restarted.Snapshot().collections.empty() &&
              restarted.Snapshot().pinned.size() == 2, "delete collection returns members to Dock without deleting files");
        RightClick(restarted, 2, 50, Action::DisableWhileOpen);
        Check(!restarted.Running() && !restarted.Snapshot().enabled, "closing owner unwinds modal menu safely");
        restarted.Shutdown();
    }
    {
        Files files;
        lume::dock::Preferences prefs;
        prefs.enabled = prefs.transparent = true;
        prefs.lumeVisible = false;
        prefs.pinned = {"C:\\LumeContextFixture\\application.exe"};
        prefs.lumePosition = 1;
        Check(lume::dock::Encode(prefs, files.values["self.json"]), "encode hidden Lume fixture");
        bool managerOpen = false;
        unsigned activations = 0;
        DockSession session(GetModuleHandleW(nullptr), {"self.json", true}, {}, [&] { ++activations; }, {},
                            [&] { return managerOpen; }, &files);
        Check(session.Restore(), "restore Dock with hidden Lume pin");
        wchar_t module[32768]{};
        GetModuleFileNameW(nullptr, module, 32768);
        const auto path = lume::platform::windows::OrganizerUtf8(module);
        const auto currentItems = [&] {
            return lume::dock::DockItemsFor(session.Snapshot(), prefs.pinned, {},
                lume::platform::windows::dock_sources::PathKey, path, managerOpen);
        };
        const auto checkWidth = [&] {
            Pump(400);
            RECT bounds{};
            Check(GetWindowRect(Find(L"LumeNativeDesktopDockBar"), &bounds), "read real Dock bar bounds");
            const auto expected = DockWindow::Width(currentItems()) * GetDpiForWindow(session.Handle()) / 96.f;
            Check(std::abs(bounds.right - bounds.left - expected) <= 2, "real Dock follows manager visibility");
        };
        checkWidth();
        managerOpen = true;
        session.Refresh();
        checkWidth();
        const auto items = currentItems();
        // The control center remains the final item. Locate the running Lume
        // entry by identity so this tests its real activation and pin actions.
        const auto self = std::find_if(items.begin(), items.end(), [&](const auto& item) {
            return item.kind == lume::dock::Kind::Running &&
                lume::platform::windows::dock_sources::PathKey(item.path) ==
                lume::platform::windows::dock_sources::PathKey(path);
        });
        Check(self != items.end(), "open manager supplies a running Lume entry with its pin hidden");
        const auto slot = DockWindow::Slot(items, static_cast<std::size_t>(std::distance(items.begin(), self)));
        const auto point = At(session, slot.x + slot.width / 2, 50);
        SendMessageW(session.Handle(), WM_LBUTTONDOWN, MK_LBUTTON, point);
        SendMessageW(session.Handle(), WM_LBUTTONUP, 0, point);
        Check(activations == 1, "running Lume activates the existing manager callback");
        RightClick(session, slot.x + slot.width / 2, 50, Action::PinLume);
        Check(session.Snapshot().lumeVisible && session.Snapshot().lumePosition == 1 &&
              session.Snapshot().pinned == prefs.pinned, "pinning running Lume restores its saved slot without a duplicate executable");
        checkWidth();
        const auto withPin = currentItems();
        const auto pinnedLume = std::find_if(withPin.begin(), withPin.end(), [](const auto& item) { return item.kind == lume::dock::Kind::Lume; });
        const auto pinnedSlot = DockWindow::Slot(withPin, static_cast<std::size_t>(pinnedLume - withPin.begin()));
        RightClick(session, pinnedSlot.x + pinnedSlot.width / 2, 50, Action::UnpinAfterRefresh);
        checkWidth();
        const auto start = At(session, slot.x + slot.width / 2, 50);
        const auto front = At(session, DockWindow::Padding + DockWindow::IconSize / 2, 50);
        SendMessageW(session.Handle(), WM_LBUTTONDOWN, MK_LBUTTON, start);
        SendMessageW(session.Handle(), WM_MOUSEMOVE, MK_LBUTTON, front);
        SendMessageW(session.Handle(), WM_LBUTTONUP, 0, front);
        SendMessageW(session.Handle(), WM_MOUSELEAVE, 0, 0);
        const auto stored = nlohmann::json::parse(files.values.at("self.json"));
        Check(stored.at("lumeVisible") == true && stored.at("lumePosition") == 0 && stored.at("pinned") == prefs.pinned,
              "dropping running Lume in the app section persists the chosen slot without pinning its exe twice");
        checkWidth();
        managerOpen = false;
        session.Refresh();
        checkWidth();
        Check(activations == 1 && session.Running(), "closing manager retains the resident Dock and fixed Lume pin");
        session.Shutdown();
    }
    RunningAreaScenario();
    DisplayScenario();
    CoUninitialize();
}
LRESULT CALLBACK PreviewBackground(HWND window, UINT message, WPARAM w, LPARAM l) {
    if (message == WM_PAINT) {
        PAINTSTRUCT paint{}; const HDC dc = BeginPaint(window, &paint);
        RECT r{}; GetClientRect(window, &r);
        for (int y = 0; y < r.bottom; y += 8) {
            const auto brush = CreateSolidBrush(RGB(25 + y / 18, 48 + y / 10, 78 + y / 7));
            const RECT stripe{0, y, r.right, y + 8}; FillRect(dc, &stripe, brush); DeleteObject(brush);
        }
        const auto brush = CreateSolidBrush(RGB(170, 194, 188)); const auto old = SelectObject(dc, brush);
        Ellipse(dc, 240, 60, 520, 340); SelectObject(dc, old); DeleteObject(brush);
        EndPaint(window, &paint); return 0;
    }
    return DefWindowProcW(window, message, w, l);
}
void SavePopup(HWND window, const std::filesystem::path& path) {
    RECT r{}; GetWindowRect(window, &r); const int width = r.right - r.left, height = r.bottom - r.top;
    const HDC screen = GetDC(nullptr), memory = CreateCompatibleDC(screen);
    BITMAPINFO info{}; info.bmiHeader = {sizeof(BITMAPINFOHEADER), width, -height, 1, 32, BI_RGB};
    void* pixels = nullptr;
    const HBITMAP bitmap = CreateDIBSection(screen, &info, DIB_RGB_COLORS, &pixels, nullptr, 0);
    Check(bitmap && memory, "create preview pixels"); const auto old = SelectObject(memory, bitmap);
    Check(BitBlt(memory, 0, 0, width, height, screen, r.left, r.top, SRCCOPY | CAPTUREBLT) != FALSE, "capture own popup");
    BITMAPFILEHEADER header{}; header.bfType = 0x4d42; header.bfOffBits = sizeof(header) + sizeof(BITMAPINFOHEADER);
    header.bfSize = header.bfOffBits + width * height * 4;
    std::ofstream out(path, std::ios::binary);
    out.write(reinterpret_cast<const char*>(&header), sizeof(header));
    out.write(reinterpret_cast<const char*>(&info.bmiHeader), sizeof(info.bmiHeader));
    out.write(static_cast<const char*>(pixels), static_cast<std::streamsize>(width) * height * 4);
    Check(out.good(), "save preview bitmap");
    SelectObject(memory, old); DeleteObject(bitmap); DeleteDC(memory); ReleaseDC(nullptr, screen);
}
void PopupProbe(bool preview) {
    using namespace lume::platform::windows;
    Check(SUCCEEDED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED)), "initialize popup COM");
    const HWND previous = GetForegroundWindow();
    HWND background = nullptr;
    MONITORINFO monitor{}; monitor.cbSize = sizeof(monitor);
    Check(GetMonitorInfoW(MonitorFromPoint({0, 0}, MONITOR_DEFAULTTOPRIMARY), &monitor) != FALSE, "read popup monitor");
    const int middle = (monitor.rcWork.left + monitor.rcWork.right) / 2;
    const RECT anchor{middle - 30, monitor.rcWork.bottom - 110, middle + 30, monitor.rcWork.bottom - 50};
    if (preview) {
        WNDCLASSW type{}; type.hInstance = GetModuleHandleW(nullptr); type.lpfnWndProc = PreviewBackground;
        type.lpszClassName = L"LumeCollectionPreviewBackdrop"; RegisterClassW(&type);
        background = CreateWindowExW(WS_EX_TOOLWINDOW, type.lpszClassName, L"Lume collection preview", WS_POPUP | WS_VISIBLE,
            middle - 400, anchor.top - 620, 800, 640, nullptr, nullptr, type.hInstance, nullptr);
        Check(background != nullptr, "create own preview backdrop");
    }
    {
        std::vector<lume::dock::Entry> entries;
        std::map<std::string, std::shared_ptr<const WidgetBitmap>> icons;
        const wchar_t* names[]{L"浏览器", L"文件夹", L"编辑器", L"音乐", L"图片", L"工具", L"文档", L"日历", L"游戏", L"更多", L"终端", L"项目"};
        for (int i = 0; i < 12; ++i) {
            const auto path = "C:\\PopupFixture\\app" + std::to_string(i) + ".exe";
            entries.push_back({path, lume::platform::windows::OrganizerUtf8(names[i]), true});
            WidgetCanvas icon; WidgetBitmap pixels;
            Check(icon.Begin(64, 64, 96), "begin fixture icon");
            icon.Rounded({1, 1, 62, 62}, 14, 0x279bccu + static_cast<unsigned>(i) * 0x071501u, 1);
            icon.Text(std::to_wstring(i + 1), {0, 10, 64, 44}, 28, 0xffffff, 1, true, WidgetTextAlign::Center);
            Check(icon.Finish(pixels), "finish fixture icon");
            icons[path] = std::make_shared<const WidgetBitmap>(std::move(pixels));
        }
        unsigned opened = 0, contexts = 0;
        LaunchpadWindow* pointer = nullptr;
        LaunchpadPorts ports;
        ports.entries = [&] { return entries; };
        ports.icon = [&](const std::string& path) { return icons.at(path); };
        ports.open = [&](const lume::dock::Entry&) { ++opened; };
        ports.backgroundContext = [&](POINT) { ++contexts; };
        ports.back = [&] { pointer->Hide(); };
        LaunchpadWindow popup(GetModuleHandleW(nullptr), std::move(ports), LaunchpadWindow::Presentation::CollectionPopup);
        pointer = &popup;
        popup.SetCollection("fixture", "工作与工具");
        Check(popup.Show(anchor, false), "show standalone compact collection"); Pump(180); popup.Settle();
        Check(popup.Pages() == 2 && popup.PageEntries().size() == 9, "compact collection pages by nine");
        popup.Turn(1); popup.Settle();
        Check(popup.PageEntries().size() == 3, "second compact page contains remaining members");
        popup.Turn(-1); popup.Settle();
        SendMessageW(popup.Handle(), WM_RBUTTONUP, 0, PanelAt(popup.Handle(), 195, 25));
        Check(contexts == 1 && popup.Visible(), "popup header supports collection context without closing");
        if (preview) {
            wchar_t directory[32768]{};
            Check(GetEnvironmentVariableW(L"LUME_DOCK_COLLECTION_PREVIEW", directory, 32768) != 0, "preview output supplied");
            std::filesystem::create_directories(directory);
            Pump(450); SavePopup(popup.Handle(), std::filesystem::path(directory) / "popup-liquid.bmp");
            popup.SetFrosted(true); Pump(300); SavePopup(popup.Handle(), std::filesystem::path(directory) / "popup-frosted.bmp");
            std::printf("preview material state=%d\n", static_cast<int>(popup.MaterialState()));
        }
        SendMessageW(popup.Handle(), WM_ACTIVATE, WA_INACTIVE, reinterpret_cast<LPARAM>(background));
        Check(!popup.Visible(), "clicking outside compact popup dismisses it without a deferred reopen");
        popup.SetCollection("fixture", "工作与工具");
        Check(popup.Show(anchor, false), "reopen after outside activation"); popup.Settle();
        RECT frame{}; GetClientRect(popup.Handle(), &frame);
        const float dpi = GetDpiForWindow(popup.Handle()) / 96.f;
        const auto layout = LaunchpadWindow::PopupLayoutFor(frame.right / dpi, frame.bottom / dpi);
        const auto cell = LaunchpadWindow::Cell(layout, 0);
        const auto at = PanelAt(popup.Handle(), cell.x + cell.width / 2, cell.y + cell.height / 2);
        SendMessageW(popup.Handle(), WM_LBUTTONDOWN, MK_LBUTTON, at);
        SendMessageW(popup.Handle(), WM_LBUTTONUP, 0, at);
        Check(opened == 1 && !popup.Visible(), "member click hides popup and invokes launch port once");
        popup.SetCollection("fixture", "空收纳"); entries.clear();
        Check(popup.Show(anchor, true), "reopen empty compact collection"); popup.Settle();
        Check(popup.PageEntries().empty() && popup.Pages() == 1, "empty collection keeps a usable panel");
        SendMessageW(popup.Handle(), WM_KEYDOWN, VK_ESCAPE, 0); Check(!popup.Visible(), "Escape closes compact collection");
        popup.Stop();
    }
    if (background) DestroyWindow(background);
    if (preview && previous) SetForegroundWindow(previous);
    CoUninitialize();
}
// A dragged launchpad item leaves the panel in its own topmost window: the old
// in-panel copy was clipped at the client edge and covered by the Dock.
void DragGhostProbe(bool acrylic = false) {
    using namespace lume::platform::windows;
    Check(SUCCEEDED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED)), "initialize drag ghost COM");
    const RECT anchor{0, 1200, 900, 1300};
    std::vector<lume::dock::Entry> entries;
    std::map<std::string, std::shared_ptr<const WidgetBitmap>> icons;
    for (int i = 0; i < 92; ++i) {
        const auto path = "C:\\DragGhostFixture\\item" + std::to_string(i) + ".exe";
        entries.push_back({path, lume::platform::windows::OrganizerUtf8(L"Item" + std::to_wstring(i + 1)), true});
        WidgetCanvas icon;
        WidgetBitmap pixels;
        Check(icon.Begin(64, 64, 96), "begin drag fixture icon");
        icon.Rounded({1, 1, 62, 62}, 14, 0x3a7bd5u + static_cast<unsigned>(i) * 0x101010u, 1);
        Check(icon.Finish(pixels), "finish drag fixture icon");
        icons[path] = std::make_shared<const WidgetBitmap>(std::move(pixels));
    }
    unsigned drops = 0, leaves = 0;
    std::string dropped;
    std::vector<std::string> arranged;
    LaunchpadPorts ports;
    ports.entries = [&] { return entries; };
    ports.icon = [&](const std::string& path) { return icons.at(path); };
    ports.dragOutside = [](POINT) { return true; };
    ports.dropOutside = [&](const lume::dock::Entry& entry, POINT) { dropped = entry.path; ++drops; return true; };
    ports.leaveOutside = [&] { ++leaves; };
    ports.arrange = [&](std::vector<std::string> order) { arranged = std::move(order); };
    LaunchpadWindow pad(GetModuleHandleW(nullptr), std::move(ports));
    Check(pad.Show(anchor, false, lume::dock::Edge::Bottom, false, acrylic), "show the launchpad with fixture entries");
    Pump(200);
    pad.Settle();
    if(acrylic) Check(pad.MaterialState()==lume::platform::windows::WidgetMaterialState::Detached, "acrylic launchpad does not attach a capture material");
    wchar_t temp[MAX_PATH]{};
    Check(GetTempPathW(MAX_PATH, temp) != 0, "locate isolated trace folder");
    const auto traceFolder = std::filesystem::path(temp) / (L"lume-drag-diagnostics-" + std::to_wstring(GetCurrentProcessId()));
    std::filesystem::create_directories(traceFolder);
    const auto traceFile = traceFolder / L"launchpad-frames.log";
    const auto priorLog = ui_stall::logPath;
    ui_stall::SetLogPath(traceFile.wstring());
    const auto readTrace = [&] {
        std::ifstream file(traceFile, std::ios::binary);
        return std::string(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
    };
    RECT client{};
    GetClientRect(pad.Handle(), &client);
    const auto dpi = GetDpiForWindow(pad.Handle()) / 96.f;
    const auto layout = LaunchpadWindow::LayoutFor(client.right / dpi, client.bottom / dpi);
    const auto cell = LaunchpadWindow::Cell(layout, 0);
    const auto press = PanelAt(pad.Handle(), cell.x + cell.width / 2, cell.y + cell.height / 2);
    SendMessageW(pad.Handle(), WM_LBUTTONDOWN, MK_LBUTTON, press);
    SendMessageW(pad.Handle(), WM_MOUSEMOVE, MK_LBUTTON,
                 MAKELPARAM(GET_X_LPARAM(press) + 20, GET_Y_LPARAM(press) + 20));
    const auto target = LaunchpadWindow::Cell(layout, 2);
    SendMessageW(pad.Handle(), WM_MOUSEMOVE, MK_LBUTTON,
                 PanelAt(pad.Handle(), target.x + target.width / 2, target.y + target.height / 2));
    Pump(45);
    Check(!std::filesystem::exists(traceFile), "pointer and frame messages perform no diagnostic disk writes during a drag");
    const HWND ghost = Find(L"LumeLaunchpadDragIcon");
    Check(ghost != nullptr, "a drag creates the pointer window");
    Check(IsWindowVisible(ghost) != FALSE, "the pointer window is visible during the drag");
    Check(!(GetWindowLongW(ghost,GWL_EXSTYLE)&WS_EX_TOPMOST)&&
          lume::platform::windows::desktop_level::Above(ghost,pad.Handle()),
          "the pointer window stays above its launchpad within the non-topmost application band");
    RECT startGhost{};
    GetWindowRect(ghost, &startGhost);
    // Far outside the client area: the icon must follow the pointer there.
    const int outsideX = client.right + 40, outsideY = 40;
    SendMessageW(pad.Handle(), WM_MOUSEMOVE, MK_LBUTTON, MAKELPARAM(outsideX, outsideY));
    RECT frame{};
    GetWindowRect(pad.Handle(), &frame);
    RECT ghostRect{};
    GetWindowRect(ghost, &ghostRect);
    Check(IsWindowVisible(ghost) != FALSE, "the pointer window survives leaving the panel");
    Check(ghostRect.right > frame.right, "the dragged icon is drawn outside the panel");
    // The icon keeps its grab offset, so compare the window's own movement with
    // the pointer's movement instead of centring it under the cursor.
    const auto lastInside = PanelAt(pad.Handle(), target.x + target.width / 2, target.y + target.height / 2);
    Check(std::abs((ghostRect.left - startGhost.left) - (outsideX - GET_X_LPARAM(lastInside))) <= 2 &&
          std::abs((ghostRect.top - startGhost.top) - (outsideY - GET_Y_LPARAM(lastInside))) <= 2,
          "the dragged icon follows the pointer");
    Check(leaves == 0, "the panel keeps the drop while the pointer is outside");
    SendMessageW(pad.Handle(), WM_LBUTTONUP, 0, MAKELPARAM(outsideX, outsideY));
    Check(drops == 1 && dropped == entries[0].path, "releasing over the Dock hands the item to it");
    Check(IsWindowVisible(ghost) == FALSE, "the pointer window disappears after the drop");
    const auto trace = readTrace();
    Check(trace.find("launchpad-drag") != std::string::npos && trace.find("outcome=dock-drop") != std::string::npos &&
          trace.find("items=92 ") != std::string::npos && trace.find("pointer_moves=3 ") != std::string::npos &&
          trace.find("pointer_releases=1 ") != std::string::npos && trace.find("ghost=1 ") != std::string::npos,
          "real 92-item drag emits one complete gesture summary");
    const auto metric = [&](const char* key) {
        const auto offset = trace.find(std::string(key) + "=");
        Check(offset != std::string::npos, key);
        return std::stod(trace.substr(offset + std::strlen(key) + 1));
    };
    Check(metric("frames") > 0 && metric("paints") > 0 && metric("drop_changes") > 0 &&
          metric("preview_source_items") >= 92 && metric("preview_ms") > 0 &&
          metric("paint_max_ms") > 0 && metric("ghost_moves") >= 3,
          "summary measures actual animation, painting, preview copies and pointer movement");
    Check(trace.find("DragGhostFixture") == std::string::npos && trace.find("Item1") == std::string::npos &&
          std::count(trace.begin(), trace.end(), '\n') == 1, "gesture log contains no item paths/names and only one summary");
    const auto beginAgain = [&] {
        SendMessageW(pad.Handle(), WM_LBUTTONDOWN, MK_LBUTTON, press);
        SendMessageW(pad.Handle(), WM_MOUSEMOVE, MK_LBUTTON,
                     MAKELPARAM(GET_X_LPARAM(press) + 20, GET_Y_LPARAM(press) + 20));
    };
    beginAgain();
    SendMessageW(pad.Handle(), WM_MOUSEMOVE, MK_LBUTTON, lastInside);
    Pump(30);
    SendMessageW(pad.Handle(), WM_LBUTTONUP, 0, lastInside);
    Check(arranged.size() == entries.size() && arranged[2] == entries[0].path &&
          readTrace().find("drag=2 outcome=commit") != std::string::npos,
          "diagnostics preserves the committed reorder and includes its release timing");
    beginAgain();
    ReleaseCapture();
    Check(readTrace().find("drag=3 outcome=capture-lost") != std::string::npos, "capture loss retains cancelled drag data");
    beginAgain();
    pad.Hide();
    Check(readTrace().find("drag=4 outcome=hidden") != std::string::npos, "hiding the panel retains an interrupted drag");
    Check(pad.Show(anchor, false, lume::dock::Edge::Bottom, false, acrylic), "reopen after cancelled drag");
    pad.Settle();
    beginAgain();
    pad.Stop();
    const auto allTraces = readTrace();
    Check(allTraces.find("drag=5 outcome=stopped") != std::string::npos, "panel teardown retains an interrupted drag");
    Check(std::count(allTraces.begin(), allTraces.end(), '\n') == 5, "each completed or cancelled gesture writes exactly one line");
    Check(Find(L"LumeLaunchpadDragIcon") == nullptr, "stopping the panel destroys the pointer window");
    ui_stall::SetLogPath(priorLog);
    if (GetEnvironmentVariableW(L"LUME_KEEP_DRAG_TRACE", nullptr, 0)) std::printf("%s", allTraces.c_str());
    std::filesystem::remove_all(traceFolder);
    CoUninitialize();
}
}  // namespace
int wmain(int argc, wchar_t** argv) {
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    if (argc > 1 && wcscmp(argv[1], L"--toggle-latency-scenario") == 0) {
        ToggleLatencyProbe();
        std::puts("PASS isolated real Dock repeated toggle latency and first-frame icons");
        return 0;
    }
    if (argc > 1 && wcscmp(argv[1], L"--toggle-animation-latency-scenario") == 0) {
        ToggleLatencyProbe(true);
        std::puts("PASS isolated animated Dock repeated toggle latency and first-frame icons");
        return 0;
    }
    if (argc > 1 && wcscmp(argv[1], L"--preview") == 0) { PopupProbe(true); return 0; }
    if (argc > 1 && wcscmp(argv[1], L"--startup-recovery-scenario") == 0) {
        StartupRecoveryScenario();
        std::puts("PASS isolated Dock startup recovery and cancellation after user disable");
        return 0;
    }
    if (argc > 1 && wcscmp(argv[1], L"--drag-diagnostics-scenario") == 0) {
        DragGhostProbe(true);
        std::puts("PASS isolated acrylic launchpad drag diagnostics and unchanged pointer behavior");
        return 0;
    }
    if (argc > 1 && wcscmp(argv[1], L"--scenario") == 0) {
        StartupRecoveryScenario();
        SummonEdgeScenario(); Scenario(); PopupProbe(false); DragGhostProbe();
        std::puts("PASS Dock collection lifecycle, transactional dragging, popup paging and launch, menu crash regressions and the launchpad drag pointer window");
        return 0;
    }
    const auto name = L"LumeDockContextTest-" + std::to_wstring(GetCurrentProcessId());
    HDESK desktop = CreateDesktopW(name.c_str(), nullptr, nullptr, 0, GENERIC_ALL, nullptr);
    Check(desktop != nullptr, "create isolated desktop");
    wchar_t executable[32768]{}; GetModuleFileNameW(nullptr, executable, 32768);
    const bool diagnosticOnly = argc > 1 && wcscmp(argv[1], L"--drag-diagnostics") == 0;
    const bool toggleOnly = argc > 1 && wcscmp(argv[1], L"--toggle-latency") == 0;
    const bool animationToggleOnly = argc > 1 && wcscmp(argv[1], L"--toggle-animation-latency") == 0;
    const bool recoveryOnly = argc > 1 && wcscmp(argv[1], L"--startup-recovery") == 0;
    auto command = std::wstring(L"\"") + executable + (animationToggleOnly ? L"\" --toggle-animation-latency-scenario" :
        toggleOnly ? L"\" --toggle-latency-scenario" :
        recoveryOnly ? L"\" --startup-recovery-scenario" :
        diagnosticOnly ? L"\" --drag-diagnostics-scenario" : L"\" --scenario");
    auto location = std::wstring(L"WinSta0\\") + name;
    STARTUPINFOW startup{}; startup.cb = sizeof(startup); startup.lpDesktop = location.data();
    startup.dwFlags = STARTF_USESTDHANDLES;
    startup.hStdInput = GetStdHandle(STD_INPUT_HANDLE); startup.hStdOutput = GetStdHandle(STD_OUTPUT_HANDLE); startup.hStdError = GetStdHandle(STD_ERROR_HANDLE);
    PROCESS_INFORMATION child{};
    const HANDLE job = CreateJobObjectW(nullptr, nullptr);
    Check(job != nullptr, "create bounded fixture job");
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{}; limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    Check(SetInformationJobObject(job, JobObjectExtendedLimitInformation, &limits, sizeof(limits)) != FALSE, "set fixture lifetime");
    Check(CreateProcessW(executable, command.data(), nullptr, nullptr, TRUE, CREATE_SUSPENDED | CREATE_NO_WINDOW,
          nullptr, nullptr, &startup, &child) != FALSE, "start isolated scenario");
    Check(AssignProcessToJobObject(job, child.hProcess) != FALSE, "bound scenario process"); ResumeThread(child.hThread);
    Check(WaitForSingleObject(child.hProcess, 25000) == WAIT_OBJECT_0, "scenario completes in time");
    DWORD code = 1; Check(GetExitCodeProcess(child.hProcess, &code) != FALSE, "read scenario result");
    CloseHandle(child.hThread); CloseHandle(child.hProcess); CloseHandle(job);
    Check(CloseDesktop(desktop) != FALSE, "release isolated desktop");
    return static_cast<int>(code);
}
