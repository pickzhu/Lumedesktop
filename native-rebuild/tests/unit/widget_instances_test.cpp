// Several widgets of one kind: real almanac sessions with real preference
// files in a directory of their own.
#include "apps/shell/almanac_session.h"
#include "apps/shell/calendar_session.h"
#include "apps/shell/clock_session.h"
#include "apps/shell/glass_settings_session.h"
#include "platform/windows/widget_ui/widget_corner.h"
#include <fstream>
#include <iterator>
#include <map>
#include "apps/shell/widget_instances.h"
#include <objbase.h>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <string>
#include <vector>

namespace {
using lume::shell::AlmanacSession;
using lume::ui::PageCommand;
using Group = lume::shell::WidgetInstances<AlmanacSession>;

void Expect(bool ok, const char* message) { if (!ok) { std::cerr << "FAIL: " << message << '\n'; std::exit(1); } }
bool Has(const std::wstring& text, const wchar_t* part) { return text.find(part) != std::wstring::npos; }
void Pump() { MSG message{}; while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) { TranslateMessage(&message); DispatchMessageW(&message); } }
PageCommand Instance(int number) {
    return static_cast<PageCommand>(static_cast<int>(PageCommand::AlmanacInstanceFirst) + number - 1);
}

struct Fixture {
    std::vector<std::wstring> notified;
    Group group;
    Fixture(HINSTANCE instance, const std::string& path)
        : group(path, PageCommand::AlmanacInstanceFirst, PageCommand::AlmanacEnable,
              [this](const std::wstring& state, bool) { notified.push_back(state); },
              [instance](std::string file, AlmanacSession::Notify notify) {
                  return std::make_unique<AlmanacSession>(instance, std::move(file), std::move(notify), [] {});
              },
              [](const AlmanacSession& session) { return session.Snapshot().enabled; }) {}
};
}  // namespace

int main() {
    Expect(SUCCEEDED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED)), "COM");
    Expect(lume::ui::ParsePageCommand(L"v1|almanac|instance|1") == PageCommand::AlmanacInstanceFirst &&
           lume::ui::ParsePageCommand(L"v1|almanac|instance|16") == PageCommand::AlmanacInstanceLast &&
           lume::ui::ParsePageCommand(L"v1|almanac|instance|17") == PageCommand::Invalid &&
           lume::ui::ParsePageCommand(L"v1|almanac|instance|0") == PageCommand::Invalid, "instance commands cover 1 to 16 only");
    const auto instance = GetModuleHandleW(nullptr);
    wchar_t exe[32768]{};
    GetModuleFileNameW(nullptr, exe, 32768);
    const auto root = std::filesystem::path(exe).parent_path() / "widget-instances-artifacts" / std::to_wstring(GetCurrentProcessId());
    std::error_code error;
    std::filesystem::remove_all(root, error);
    std::filesystem::create_directories(root);
    const auto path = (root / "almanac.json").u8string();
    const auto second = std::filesystem::u8path(path + ".instance-1.json");
    {
        Fixture f(instance, path);
        namespace scope = lume::platform::windows::glass_scope;
        std::vector<uint32_t> forgotten;
        int selections = 0;
        f.group.SetGlassKind(scope::Almanac, [&](uint32_t which) { forgotten.push_back(which); }, [&] { ++selections; });
        Expect(f.group.SelectedGlassScope() == scope::Almanac, "the first widget keeps the kind's glass scope");
        Expect(f.group.Restore(), "the first widget restores");
        Expect(Has(f.group.State(), L"\"instance\":1,\"instances\":1}"), "an empty widget list keeps its valid first selection");
        auto reply = f.group.HandlePage(PageCommand::AlmanacEnable);
        Expect(reply && Has(*reply, L"\"enabled\":true") && Has(*reply, L"\"instances\":1}") && f.group.Handle(), "the first widget is enabled from the page");
        Expect(!f.group.HandlePage(PageCommand::WeatherEnable), "another kind's command is not consumed");
        const HWND first = f.group.Handle();

        // 新建: the widget's own menu entry reaches the group through its create handler.
        f.notified.clear();
        f.group.Create();
        Pump();
        Expect(Has(f.group.State(), L"\"instance\":1,\"instances\":2}"), "a second widget is on the desktop; the page still shows the first");
        Expect(!f.notified.empty() && Has(f.notified.back(), L"\"instances\":2}"), "the page learns the new count");
        Expect(std::filesystem::exists(second), "the second widget keeps its own preferences file");

        reply = f.group.HandlePage(Instance(2));
        Expect(reply && Has(*reply, L"\"instance\":2,\"instances\":2}"), "the page switches to the second widget");
        Expect(f.group.SelectedGlassScope() == scope::ForInstance(scope::Almanac, 1) && f.group.SelectedGlassScope() != scope::Almanac &&
               selections == 1, "the second widget has a glass scope of its own, and the owner hears that the page shows it");
        const HWND other = f.group.Selected().Handle();
        Expect(other && other != first && IsWindowVisible(other) && IsWindowVisible(first), "both widgets are real windows on the desktop");

        // Settings are per widget.
        Expect(!f.group->Snapshot().frosted && !f.group.Selected().Snapshot().frosted, "both start on the default material");
        reply = f.group.HandlePage(PageCommand::AlmanacFrostedGlass);
        Expect(reply && Has(*reply, L"\"material\":\"frosted-glass\"") && Has(*reply, L"\"instance\":2"), "a page command changes the selected widget");
        Expect(f.group.Selected().Snapshot().frosted && !f.group->Snapshot().frosted, "and leaves the other one as it was");

        // A command that carries the page's own data (the weather's searched
        // address) must reach the widget the page shows, not the first one,
        // and its reply keeps the page on that widget.
        auto found = f.group.ApplySelected([&](auto& session) {
            return std::optional<std::wstring>(session.Handle() == other ? L"{\"ok\":true}" : L"{\"ok\":false}");
        });
        Expect(found && Has(*found, L"\"ok\":true") && Has(*found, L"\"instance\":2,\"instances\":2}"),
               "a selected-only command reaches the second widget and its reply names it");

        // A native menu acts on the widget it was opened on, whichever the page shows.
        reply = f.group.HandlePage(PageCommand::AlmanacFrostedGlass, first);
        Expect(reply && f.group->Snapshot().frosted && Has(*reply, L"\"instance\":2,\"instances\":2}"),
               "a command from a widget's own menu reaches that widget; the page keeps showing the selected one");
        reply = f.group.HandlePage(PageCommand::AlmanacLiquidGlass, first);
        Expect(reply && !f.group->Snapshot().frosted && f.group.Selected().Snapshot().frosted, "the first widget is back on liquid glass");

        // Closing an added widget from its own menu removes it from the page.
        reply = f.group.HandlePage(PageCommand::AlmanacDisable, other);
        Expect(reply && Has(*reply, L"\"instance\":1,\"instances\":1}") && Has(*reply, L"\"result\":\"applied\"") && Has(*reply, L"\"enabled\":true"),
               "closing the second widget returns the page to the first and acknowledges the request");
        Expect(!IsWindow(other) && IsWindowVisible(first), "the closed widget's window is gone; the first stays");
        Expect(f.group.SelectedGlassScope() == scope::Almanac && selections == 2, "the page is back on the first widget's glass");
        reply = f.group.HandlePage(Instance(2));
        Expect(reply && Has(*reply, L"\"instance\":1,\"instances\":1}"), "there is no second widget to select any more");

        // The freed slot starts over from the defaults.
        forgotten.clear();
        f.group.Create();
        Expect(forgotten.size() == 1 && forgotten[0] == scope::ForInstance(scope::Almanac, 1), "reusing a slot forgets its glass settings too");
        Pump();
        reply = f.group.HandlePage(Instance(2));
        Expect(reply && Has(*reply, L"\"instance\":2,\"instances\":2}") && !f.group.Selected().Snapshot().frosted,
               "a new widget in the reused slot does not inherit the closed one's settings");
        reply = f.group.HandlePage(PageCommand::AlmanacFrostedGlass);
        Expect(reply && f.group.Selected().Snapshot().frosted, "the new widget takes its own material");
        f.group.Shutdown();
    }
    {
        // Next start: both widgets come back with their own settings.
        Fixture f(instance, path);
        Expect(f.group.Restore(), "restores after a restart");
        Expect(Has(f.group.State(), L"\"instance\":1,\"instances\":2}"), "both widgets are restored");
        auto reply = f.group.HandlePage(Instance(2));
        Expect(reply && Has(*reply, L"\"material\":\"frosted-glass\"") && !f.group->Snapshot().frosted, "each with the material it was left with");
        // The component list's switch is for the whole kind, whichever widget the page shows.
        const HWND added = f.group.Selected().Handle();
        Expect(f.group.Handle() && added && added != f.group.Handle(), "two windows before the switch");
        reply = f.group.HandlePage(PageCommand::AlmanacDisable);
        Expect(reply && Has(*reply, L"\"enabled\":false") && Has(*reply, L"\"result\":\"applied\"") && !f.group.Handle() && !IsWindow(added),
               "switching the kind off takes every widget of it from the desktop");
        Expect(std::filesystem::exists(std::filesystem::u8path(path + ".paused")) && std::filesystem::exists(second),
               "the added widget is paused, not closed: its slot and its file are kept");
        f.group.Shutdown();
    }
    {
        // Off holds over a restart, and on brings back what off had taken.
        Fixture f(instance, path);
        Expect(f.group.Restore() && !f.group.Handle() && Has(f.group.State(), L"\"enabled\":false"), "after a restart the kind is still off");
        auto reply = f.group.HandlePage(PageCommand::AlmanacEnable);
        Expect(reply && Has(*reply, L"\"enabled\":true") && f.group.Handle(), "switching it on shows the first widget");
        int windows = 0;
        f.group.ForEach([&](AlmanacSession& session) { if (session.Handle() && session.Snapshot().enabled) ++windows; });
        Expect(windows >= 2 && Has(f.group.State(), L"\"instances\":"), "and the added one with it");
        reply = f.group.HandlePage(Instance(2));
        Expect(reply && Has(*reply, L"\"instance\":2,") && Has(*reply, L"\"material\":\"frosted-glass\""), "with the settings it had");
        Expect(!std::filesystem::exists(std::filesystem::u8path(path + ".paused")), "nothing is paused any more");
        f.group.Shutdown();
    }
    {
        // Glass settings and corner radius are kept per widget: the page names
        // the component and means the widget it shows.
        namespace scope = lume::platform::windows::glass_scope;
        namespace corner = lume::platform::windows::widget_corner;
        const auto glassPath = (root / "glass-settings.json").u8string();
        const uint32_t added = scope::ForInstance(scope::Almanac, 1);
        Expect(scope::KindOf(added) == scope::Almanac && scope::SlotOf(added) == 1 && scope::KindOf(scope::Almanac) == scope::Almanac &&
               scope::SlotOf(scope::Almanac) == 0 && added < corner::Scopes, "an added widget's scope maps back to its kind and slot");
        const auto set = [](const char* key, double value) {
            return std::wstring(L"{\"version\":1,\"scope\":\"glass-settings\",\"action\":\"set\",\"component\":\"almanac\",\"key\":\"") +
                std::wstring(key, key + std::strlen(key)) + L"\",\"value\":" + std::to_wstring(value) + L",\"final\":true}";
        };
        const auto almanacPart = [](const std::wstring& state) { return state.substr(state.find(L"\"almanac\":")); };
        {
            uint32_t shown = scope::Almanac;
            lume::shell::GlassSettingsSession glass(glassPath);
            glass.SetResolver([&](uint32_t kind) { return kind == scope::Almanac ? shown : kind; });
            auto reply = glass.Handle(set("cornerRadius", 10));
            Expect(reply && Has(almanacPart(*reply), L"\"cornerRadius\":10.0") && corner::Resolve(scope::Almanac, 22) == 10 &&
                   corner::Resolve(added, 22) == 22, "the first widget's radius is set; the added one keeps the default");
            glass.Handle(set("acrylicOpacity", 21));
            shown = added;
            Expect(Has(almanacPart(glass.State()), L"\"cornerRadius\":22.0") &&
                   Has(almanacPart(glass.State()), L"\"acrylicOpacity\":66"), "the page shows the added widget's own defaults");
            reply = glass.Handle(set("cornerRadius", 30));
            glass.Handle(set("refThickness", 44));
            glass.Handle(set("acrylicColor", 0x204060));
            glass.Handle(set("acrylicOpacity", 74));
            Expect(reply && corner::Resolve(added, 22) == 30 && corner::Resolve(scope::Almanac, 22) == 10 &&
                   Has(almanacPart(glass.State()), L"\"refThickness\":44.0"), "the added widget takes its own radius and glass");
            shown = scope::Almanac;
            Expect(Has(almanacPart(glass.State()), L"\"cornerRadius\":10.0") && Has(almanacPart(glass.State()), L"\"refThickness\":20.0"),
                   "the first widget's values are untouched");
        }
        std::ifstream stored(std::filesystem::u8path(glassPath), std::ios::binary);
        const std::string text((std::istreambuf_iterator<char>(stored)), std::istreambuf_iterator<char>());
        Expect(text.find("\"almanac\"") != std::string::npos && text.find("\"almanac.1\"") != std::string::npos, "both widgets are stored, the added one under almanac.1");
        {
            uint32_t shown = added;
            lume::shell::GlassSettingsSession glass(glassPath);
            glass.SetResolver([&](uint32_t kind) { return kind == scope::Almanac ? shown : kind; });
            Expect(corner::Resolve(added, 22) == 30 && corner::Resolve(scope::Almanac, 22) == 10 &&
                   Has(almanacPart(glass.State()), L"\"refThickness\":44.0") &&
                   Has(almanacPart(glass.State()), L"\"acrylicColor\":2113632") &&
                   Has(almanacPart(glass.State()), L"\"acrylicOpacity\":74"), "glass, radius and acrylic settings come back after a restart");
            glass.Handle(LR"({"version":1,"scope":"glass-settings","action":"reset","component":"almanac","target":"acrylic"})");
            Expect(Has(almanacPart(glass.State()), L"\"acrylicOpacity\":66") &&
                   Has(almanacPart(glass.State()), L"\"refThickness\":44.0") &&
                   corner::Resolve(added, 22) == 30, "acrylic reset preserves the chosen widget's glass and shape");
            glass.ResetScope(added);
            Expect(corner::Resolve(added, 22) == 22 && corner::Resolve(scope::Almanac, 22) == 10 &&
                   Has(almanacPart(glass.State()), L"\"refThickness\":20.0"), "a reused slot starts from the default glass; the first widget keeps its own");
            shown = scope::Almanac;
            Expect(Has(almanacPart(glass.State()), L"\"acrylicOpacity\":21"), "the first widget keeps its own acrylic values");
            glass.Reset("almanac");
            Expect(corner::Resolve(scope::Almanac, 22) == 22, "the page's restore-defaults puts the shown widget back");
            glass.Flush();
        }
    }
    {
        // The calendar: its page handler takes the pickers' owner, and 新建日历
        // arrives as a native action of the calendar's own window.
        using lume::shell::CalendarSession;
        const auto calendarPath = (root / "calendar.json").u8string();
        std::vector<std::wstring> notified;
        lume::shell::WidgetInstances<CalendarSession> calendars(calendarPath, PageCommand::CalendarInstanceFirst, PageCommand::CalendarEnable,
            [&](const std::wstring& state, bool) { notified.push_back(state); },
            [instance](std::string file, CalendarSession::Notify notify) {
                return std::make_unique<CalendarSession>(instance, std::move(file), std::move(notify), [] {});
            },
            [](const CalendarSession& session) { return session.Snapshot().enabled; });
        Expect(calendars.Restore(), "the first calendar restores");
        auto reply = calendars.HandlePage(PageCommand::CalendarEnable);
        Pump();
        Expect(reply && Has(*reply, L"\"instance\":1,\"instances\":1}") && calendars->Running(), "the first calendar is enabled");
        calendars->HandleNative({lume::calendar::ActionType::Create});
        Pump();
        Expect(Has(calendars.State(), L"\"instances\":2}"), "新建日历 from the calendar's own menu adds a second calendar");
        // 打开设置 on the second calendar: the page turns to it and is told.
        notified.clear();
        calendars.Show(calendarPath + ".instance-1.json");
        Expect(Has(calendars.State(), L"\"instance\":2,\"instances\":2}") && !notified.empty() &&
               Has(notified.back(), L"\"instance\":2,"), "opening settings from the second calendar shows the second calendar");
        calendars.Show(calendarPath + ".instance-9.json");
        Expect(Has(calendars.State(), L"\"instance\":2,"), "a widget that is not on the desktop changes nothing");
        calendars.Show(calendarPath);
        Expect(Has(calendars.State(), L"\"instance\":1,"), "and from the first, the first");
        const auto calendarCommand = [](int number) {
            return static_cast<PageCommand>(static_cast<int>(PageCommand::CalendarInstanceFirst) + number - 1);
        };
        reply = calendars.HandlePage(calendarCommand(2));
        Expect(reply && Has(*reply, L"\"instance\":2,\"instances\":2}") && calendars.Selected().Handle() != calendars.Handle(),
               "the page switches to the second calendar, a window of its own");
        reply = calendars.HandlePage(PageCommand::CalendarIsland);
        Expect(reply && calendars.Selected().Snapshot().theme == lume::calendar::Theme::Island &&
               calendars->Snapshot().theme != lume::calendar::Theme::Island, "a style chosen for the second calendar leaves the first alone");
        reply = calendars.HandlePage(PageCommand::CalendarDisable, calendars.Selected().Handle());
        Expect(reply && Has(*reply, L"\"instance\":1,\"instances\":1}") && Has(*reply, L"\"result\":\"applied\"") && calendars->Running(),
               "closing the second calendar leaves the first running");
        calendars.Shutdown();
    }
    {
        // The time widget: each one saves through its own Save; here into
        // memory, as the application saves the first into its settings file
        // and an added one into a file of its own.
        using lume::shell::ClockSession;
        const auto clockPath = (root / "clock.json").u8string();
        std::map<std::string, lume::settings::ClockSettings> saved;
        lume::shell::WidgetInstances<ClockSession> clocks(clockPath, PageCommand::ClockInstanceFirst, PageCommand::ClockEnable,
            [](const std::wstring&, bool) {},
            [&, instance](std::string file, ClockSession::Notify notify) {
                return std::make_unique<ClockSession>(instance, saved[file],
                    [&saved, file](const lume::settings::ClockSettings& value) { saved[file] = value; return true; }, std::move(notify), [] {});
            },
            [](const ClockSession& session) { return session.Snapshot().enabled; });
        Expect(clocks.Restore(), "the first time widget restores");
        auto reply = clocks.HandlePage(PageCommand::ClockEnable);
        Pump();
        Expect(reply && Has(*reply, L"\"instance\":1,\"instances\":1}") && clocks->Running() && saved[clockPath].enabled, "the first time widget is enabled and saved");
        clocks.Create();
        Pump();
        const auto clockCommand = [](int number) {
            return static_cast<PageCommand>(static_cast<int>(PageCommand::ClockInstanceFirst) + number - 1);
        };
        reply = clocks.HandlePage(clockCommand(2));
        Expect(reply && Has(*reply, L"\"instance\":2,\"instances\":2}") && clocks.Selected().Handle() && clocks.Selected().Handle() != clocks.Handle(),
               "a second time widget is on the desktop, a window of its own");
        reply = clocks.HandlePage(PageCommand::ClockSimple);
        Expect(reply && clocks.Selected().Snapshot().style == "simple" && clocks->Snapshot().style == "welfare", "a style chosen for the second leaves the first alone");
        // The page's size slider moves in single percents; sizes are kept in tens.
        reply = clocks.HandlePage(static_cast<PageCommand>(static_cast<int>(PageCommand::ClockScaleFirst) + 137 - 50));
        Expect(reply && clocks.Selected().Snapshot().Active().scale == 140 && clocks->Snapshot().Active().scale == 100, "and so does its size");
        Expect(saved.size() == 2 && saved[clockPath].style == "welfare", "each time widget saved its own settings");
        reply = clocks.HandlePage(PageCommand::ClockDisable, clocks.Handle());
        Expect(reply && Has(*reply, L"\"instance\":1,\"instances\":1}") && !clocks->Running() && clocks.Selected().Running(),
               "closing the first time widget leaves only the enabled second in the settings count");
        reply = clocks.HandlePage(PageCommand::ClockEnable, clocks.Handle());
        Expect(reply && Has(*reply, L"\"instance\":2,\"instances\":2}") && clocks->Running(),
               "the first time widget can be enabled again while the second remains selected");
        reply = clocks.HandlePage(PageCommand::ClockDisable, clocks.Selected().Handle());
        Expect(reply && Has(*reply, L"\"instance\":1,\"instances\":1}") && clocks->Running(), "closing the second time widget leaves the first running");
        clocks.Shutdown();
    }
    std::filesystem::remove_all(root, error);
    CoUninitialize();
    std::cout << "widget instances passed\n";
    return 0;
}
