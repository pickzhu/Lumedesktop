#include "core/ui/page_bridge.h"
#include "core/dock/dock_model.h"
#include "core/dynamic_island/expanded_widgets.h"
#include "core/organizer/organizer_model.h"
#include <cmath>

namespace lume::ui {
namespace {
static_assert(static_cast<int>(PageCommand::OrganizerInstanceLast) -
    static_cast<int>(PageCommand::OrganizerInstanceFirst) + 1 == static_cast<int>(organizer::MaxCollections));

bool ValidRadialShortcut(int code) noexcept {
    if (code < 1 || code > 4095) return false;
    const int vk = code % 256, mods = code / 256;
    const bool key = vk == 8 || vk == 9 || vk == 13 || vk == 19 || vk == 20 ||
        vk == 32 || vk == 44 || vk == 45 || vk == 46 || vk == 144 || vk == 145 ||
        (vk >= 33 && vk <= 40) || (vk >= 48 && vk <= 57) || (vk >= 65 && vk <= 90) ||
        (vk >= 96 && vk <= 135) || (vk >= 186 && vk <= 192) ||
        (vk >= 219 && vk <= 222) || vk == 226;
    return key && !((vk == 9 && (mods & 9)) || (vk == 46 && (mods & 3) == 3) ||
        (vk == 76 && (mods & 8)));
}
}

PageCommand ParsePageJson(std::wstring_view json) noexcept {
    // get_WebMessageAsJson returns a JSON value, not an already decoded string.
    // Protocol strings contain no quotes or escapes; the exact allowlist rejects
    // all noncanonical JSON representations, including embedded NUL characters.
    if (json.size() < 2 || json.front() != L'"' || json.back() != L'"') {
        return PageCommand::Invalid;
    }
    return ParsePageCommand(json.substr(1, json.size() - 2));
}

std::optional<OrganizerRenamePageCommand> ParseOrganizerRenamePageJson(std::wstring_view json) noexcept {
    constexpr std::wstring_view prefix = L"\"v1|organizer|rename|";
    constexpr std::size_t maxIdLength = 36;
    constexpr std::size_t maxHexLength = 2 * 4 * organizer::MaxTitleLength;
    if (json.size() <= prefix.size() || json.size() > prefix.size() + maxIdLength + 1 + maxHexLength + 1 ||
        json.substr(0, prefix.size()) != prefix || json.back() != L'"') return {};
    const auto payload = json.substr(prefix.size(), json.size() - prefix.size() - 1);
    const auto separator = payload.find(L'|');
    if (separator == std::wstring_view::npos || separator > maxIdLength) return {};
    const auto hex = payload.substr(separator + 1);
    if (hex.empty() || hex.size() > maxHexLength || hex.size() % 2 != 0) return {};
    const auto hexDigit = [](wchar_t c) {
        if (c >= L'0' && c <= L'9') return static_cast<int>(c - L'0');
        if (c >= L'a' && c <= L'f') return static_cast<int>(c - L'a' + 10);
        return -1;
    };
    try {
        OrganizerRenamePageCommand command;
        for (const auto c : payload.substr(0, separator)) {
            if (c == L'\0' || static_cast<unsigned int>(c) > 127) return {};
            command.collectionId.push_back(static_cast<char>(c));
        }
        if (command.collectionId != organizer::DefaultCollectionId && !organizer::ValidId(command.collectionId)) return {};
        command.title.reserve(hex.size() / 2);
        for (std::size_t i = 0; i < hex.size(); i += 2) {
            const int high = hexDigit(hex[i]), low = hexDigit(hex[i + 1]);
            if (high < 0 || low < 0) return {};
            command.title.push_back(static_cast<char>((high << 4) | low));
        }
        // The session validates the decoded title and reports invalid names to the editor.
        return command;
    } catch (...) { return {}; }
}

std::optional<WeatherPlacePageCommand> ParseWeatherPlacePageJson(std::wstring_view json) noexcept {
    constexpr std::wstring_view prefix = L"\"v1|weather|place|";
    constexpr std::size_t maxCoordinateLength = 16;
    constexpr std::size_t maxTimezoneLength = 64;
    constexpr std::size_t maxNameBytes = 120, maxHexLength = 2 * maxNameBytes;
    if (json.size() <= prefix.size() || json.size() > prefix.size() + 2 * maxCoordinateLength +
        maxTimezoneLength + maxHexLength + 4 || json.substr(0, prefix.size()) != prefix || json.back() != L'"')
        return {};
    const auto payload = json.substr(prefix.size(), json.size() - prefix.size() - 1);
    std::size_t bars[3]{};
    std::size_t count = 0;
    for (std::size_t i = 0; i < payload.size(); ++i) {
        if (payload[i] != L'|') continue;
        if (count == 3) return {};
        bars[count++] = i;
    }
    if (count != 3) return {};
    const auto number = [](std::wstring_view text) -> std::optional<double> {
        if (text.empty() || text.size() > 16) return {};
        std::string narrow;
        for (const auto c : text) {
            if (c == L'\0' || static_cast<unsigned int>(c) > 127) return {};
            if (!((c >= L'0' && c <= L'9') || c == L'-' || c == L'+' || c == L'.')) return {};
            narrow.push_back(static_cast<char>(c));
        }
        try {
            std::size_t used = 0;
            const double value = std::stod(narrow, &used);
            if (used != narrow.size() || !std::isfinite(value)) return {};
            return value;
        } catch (...) { return {}; }
    };
    const auto hexDigit = [](wchar_t c) {
        if (c >= L'0' && c <= L'9') return static_cast<int>(c - L'0');
        if (c >= L'a' && c <= L'f') return static_cast<int>(c - L'a' + 10);
        return -1;
    };
    try {
        WeatherPlacePageCommand command;
        const auto latitude = number(payload.substr(0, bars[0]));
        const auto longitude = number(payload.substr(bars[0] + 1, bars[1] - bars[0] - 1));
        if (!latitude || !longitude) return {};
        if (std::abs(*latitude) > 90 || std::abs(*longitude) > 180) return {};
        command.latitude = *latitude;
        command.longitude = *longitude;
        const auto zone = payload.substr(bars[1] + 1, bars[2] - bars[1] - 1);
        if (zone.empty() || zone.size() > maxTimezoneLength) return {};
        for (const auto c : zone) {
            if (!((c >= L'A' && c <= L'Z') || (c >= L'a' && c <= L'z') || (c >= L'0' && c <= L'9') ||
                c == L'/' || c == L'_' || c == L'-' || c == L'+' || c == L'.')) return {};
            command.timezone.push_back(static_cast<char>(c));
        }
        const auto hex = payload.substr(bars[2] + 1);
        if (hex.empty() || hex.size() > maxHexLength || hex.size() % 2 != 0) return {};
        command.name.reserve(hex.size() / 2);
        for (std::size_t i = 0; i < hex.size(); i += 2) {
            const int high = hexDigit(hex[i]), low = hexDigit(hex[i + 1]);
            if (high < 0 || low < 0) return {};
            command.name.push_back(static_cast<char>((high << 4) | low));
        }
        // The name must be well-formed UTF-8 without control characters; the
        // session validates length and the rest of the place before saving.
        std::size_t i = 0;
        while (i < command.name.size()) {
            const auto c = static_cast<unsigned char>(command.name[i]);
            std::size_t extra = 0;
            if (c < 0x80) { if (c < 0x20 || c == 0x7f) return {}; }
            else if ((c & 0xe0) == 0xc0) extra = 1;
            else if ((c & 0xf0) == 0xe0) extra = 2;
            else if ((c & 0xf8) == 0xf0) extra = 3;
            else return {};
            if (i + extra >= command.name.size() && extra) return {};
            for (std::size_t j = 1; j <= extra; ++j)
                if ((static_cast<unsigned char>(command.name[i + j]) & 0xc0) != 0x80) return {};
            i += extra + 1;
        }
        return command;
    } catch (...) { return {}; }
}

PageCommand ParsePageCommand(std::wstring_view message) noexcept {
    // The longest supported v1 message bounds work before any character access.
    constexpr std::wstring_view longestMessage = L"v1|dynamicIsland|calendarStyle|chinese-almanac";
    if (message.empty() || message.size() > longestMessage.size()) {
        return PageCommand::Invalid;
    }
    constexpr std::wstring_view weatherCityPrefix = L"v1|weather|city|geo-";
    if (message.substr(0, weatherCityPrefix.size()) == weatherCityPrefix) {
        const auto digits = message.substr(weatherCityPrefix.size());
        char id[14] = {'g', 'e', 'o', '-'};
        if (digits.empty() || digits.size() > sizeof(id) - 4) return PageCommand::Invalid;
        for (std::size_t index = 0; index < digits.size(); ++index) {
            if (digits[index] < L'0' || digits[index] > L'9') return PageCommand::Invalid;
            id[index + 4] = static_cast<char>(digits[index]);
        }
        if (const auto index = weather::SearchCityIndex({id, digits.size() + 4}))
            return static_cast<PageCommand>(static_cast<int>(PageCommand::WeatherSearchCityFirst) + static_cast<int>(*index));
        return PageCommand::Invalid;
    }
    struct NumericCommand { std::wstring_view prefix; int minimum,maximum; PageCommand first; };
    constexpr NumericCommand numericCommands[] {
        {L"v1|dynamicIsland|leftWidget|",0,30,PageCommand::IslandLeftWidgetFirst},
        {L"v1|dynamicIsland|rightWidget|",0,30,PageCommand::IslandRightWidgetFirst},
        {L"v1|dock|screen|",0,64,PageCommand::DockScreenFirst},
        {L"v1|dynamicIsland|screen|",0,64,PageCommand::IslandScreenFirst},
        {L"v1|dynamicIsland|hoverDelayMs|",100,1000,PageCommand::IslandHoverDelayFirst},
        {L"v1|dynamicIsland|expandedLayout|",0,dynamic_island::ExpandedLayoutMaximum,PageCommand::IslandExpandedLayoutFirst},
        {L"v1|dynamicIsland|countdownDate|",0,2932896,PageCommand::IslandCountdownDateFirst},
        {L"v1|minimize|durationMs|",50,2000,PageCommand::MinimizeDurationFirst},
        {L"v1|minimize|unhideDurationMs|",0,5000,PageCommand::MinimizeUnhideDurationFirst},
        {L"v1|radial|shortcut|",1,4095,PageCommand::RadialShortcutFirst},
        {L"v1|dock|summonShortcut|",0,4095,PageCommand::DockSummonShortcutFirst},
        {L"v1|dock|iconScale|",50,120,PageCommand::DockIconScaleFirst},
        {L"v1|organizer|iconScale|",50,120,PageCommand::OrganizerIconScaleFirst},
        {L"v1|clock|scale|",40,300,PageCommand::ClockScaleFirst},
        {L"v1|weather|scale|",50,300,PageCommand::WeatherScaleFirst},
        {L"v1|almanac|scale|",50,300,PageCommand::AlmanacScaleFirst},
        {L"v1|performance|scale|",50,300,PageCommand::PerformanceScaleFirst},
        {L"v1|todayTodo|scale|",50,300,PageCommand::TodayTodoScaleFirst},
        {L"v1|calendar|scale|",50,300,PageCommand::CalendarScaleFirst},
        {L"v1|moments|scale|",50,300,PageCommand::MomentsScaleFirst},
        {L"v1|pomodoro|scale|",50,300,PageCommand::PomodoroScaleFirst},
        {L"v1|countdown|scale|",50,300,PageCommand::CountdownScaleFirst},
        {L"v1|weather|instance|",1,16,PageCommand::WeatherInstanceFirst},
        {L"v1|performance|instance|",1,16,PageCommand::PerformanceInstanceFirst},
        {L"v1|almanac|instance|",1,16,PageCommand::AlmanacInstanceFirst},
        {L"v1|calendar|instance|",1,16,PageCommand::CalendarInstanceFirst},
        {L"v1|todayTodo|instance|",1,32,PageCommand::TodayTodoInstanceFirst},
        {L"v1|clock|instance|",1,16,PageCommand::ClockInstanceFirst},
        {L"v1|spectrum|instance|",1,16,PageCommand::SpectrumInstanceFirst},
        {L"v1|organizer|instance|",1,64,PageCommand::OrganizerInstanceFirst},
        {L"v1|pomodoro|style|",1,2,PageCommand::PomodoroStyleFirst},
        {L"v1|pomodoro|focus|",1,120,PageCommand::PomodoroFocusFirst},
        {L"v1|pomodoro|shortBreak|",1,60,PageCommand::PomodoroShortBreakFirst},
        {L"v1|pomodoro|longBreak|",1,60,PageCommand::PomodoroLongBreakFirst},
        {L"v1|pomodoro|rounds|",2,8,PageCommand::PomodoroRoundsFirst},
        {L"v1|pomodoro|instance|",1,16,PageCommand::PomodoroInstanceFirst},
        {L"v1|countdown|style|",1,3,PageCommand::CountdownStyleFirst},
        {L"v1|countdown|instance|",1,16,PageCommand::CountdownInstanceFirst},
        {L"v1|countdown|date|",0,2932896,PageCommand::CountdownDateFirst},
        {L"v1|countdown|lunarDate|",101,1230,PageCommand::CountdownLunarDateFirst},
        {L"v1|moments|style|",1,2,PageCommand::MomentsStyleFirst},
        {L"v1|moments|interval|",3,600,PageCommand::MomentsIntervalFirst},
        {L"v1|moments|remove|",1,60,PageCommand::MomentsRemoveFirst},
        {L"v1|moments|instance|",1,16,PageCommand::MomentsInstanceFirst},
        {L"v1|organizer|iconSpacing|",0,24,PageCommand::OrganizerIconSpacingFirst},
        {L"v1|dock|position|",0,100,PageCommand::DockPositionFirst},
        {L"v1|dock|positionOffset|",0,50,PageCommand::DockPositionOffsetFirst},
        {L"v1|dock|bottomOffset|",0,160,PageCommand::DockBottomOffsetFirst},
        {L"v1|dock|iconSpacing|",4,24,PageCommand::DockIconSpacingFirst},
        {L"v1|dock|animationDuration|",50,2000,PageCommand::DockAnimationDurationFirst},
        {L"v1|dock|launchpadScale|",60,140,PageCommand::DockLaunchpadScaleFirst},
        {L"v1|dock|launchpadIconScale|",50,120,PageCommand::DockLaunchpadIconScaleFirst},
        {L"v1|dock|reflectionRatio|",0,100,PageCommand::DockReflectionRatioFirst},
        {L"v1|dock|reflectionTransparency|",0,100,PageCommand::DockReflectionTransparencyFirst},
        {L"v1|spectrum|size|",50,300,PageCommand::SpectrumSizeFirst},
        {L"v1|spectrum|pulse|barWidth|",2,24,PageCommand::SpectrumPulseBarWidthFirst},
        {L"v1|spectrum|pulse|barGap|",0,12,PageCommand::SpectrumPulseBarGapFirst},
        {L"v1|spectrum|blocks|barWidth|",2,24,PageCommand::SpectrumBarWidthFirst},
        {L"v1|spectrum|blocks|barGap|",0,12,PageCommand::SpectrumBarGapFirst},
        {L"v1|spectrum|waves|barWidth|",2,24,PageCommand::SpectrumWavesBarWidthFirst},
        {L"v1|spectrum|waves|barGap|",0,12,PageCommand::SpectrumWavesBarGapFirst},
    };
    for(const auto& command:numericCommands) {
        if(message.substr(0,command.prefix.size())!=command.prefix)continue;
        const auto number=message.substr(command.prefix.size());
        if(number.empty()||number.size()>7||(number.size()>1&&number.front()==L'0'))return PageCommand::Invalid;
        int value=0;
        for(const auto ch:number) {
            if(ch<L'0'||ch>L'9')return PageCommand::Invalid;
            value=value*10+ch-L'0';
        }
        if(value<command.minimum||value>command.maximum)return PageCommand::Invalid;
        if(command.first==PageCommand::RadialShortcutFirst&&!ValidRadialShortcut(value))return PageCommand::Invalid;
        if(command.first==PageCommand::DockSummonShortcutFirst&&!dock::ValidSummonShortcut(static_cast<unsigned>(value)))return PageCommand::Invalid;
        if(command.first==PageCommand::IslandExpandedLayoutFirst){
            std::vector<dynamic_island::ExpandedWidget> layout;
            if(!dynamic_island::DecodeExpandedLayout(static_cast<unsigned>(value),layout))return PageCommand::Invalid;
        }
        return static_cast<PageCommand>(static_cast<int>(command.first)+value-command.minimum);
    }
    constexpr std::wstring_view delayPrefix = L"v1|icons|delay|";
    if (message.substr(0, delayPrefix.size()) == delayPrefix) {
        const auto number = message.substr(delayPrefix.size());
        if (number.empty() || number.size() > 2 || number.front() == L'0') return PageCommand::Invalid;
        int delay = 0;
        for (const auto ch : number) {
            if (ch < L'0' || ch > L'9') return PageCommand::Invalid;
            delay = delay * 10 + (ch - L'0');
        }
        if (delay < 3 || delay > 60) return PageCommand::Invalid;
        return static_cast<PageCommand>(static_cast<int>(PageCommand::IconsDelayFirst) + delay - 3);
    }

    struct Entry {
        std::wstring_view message;
        PageCommand command;
    };
    static constexpr Entry commands[] = {
        {L"v1|dynamicIsland|enabled|true",PageCommand::IslandEnable},
        {L"v1|dynamicIsland|enabled|false",PageCommand::IslandDisable},
        {L"v1|dynamicIsland|locked|true",PageCommand::IslandLock},
        {L"v1|dynamicIsland|locked|false",PageCommand::IslandUnlock},
        {L"v1|dynamicIsland|reset",PageCommand::IslandReset},
        {L"v1|dynamicIsland|expand",PageCommand::IslandExpand},
        {L"v1|dynamicIsland|collapse",PageCommand::IslandCollapse},
        {L"v1|dynamicIsland|focus",PageCommand::IslandFocus},
        {L"v1|dynamicIsland|stopFocus",PageCommand::IslandStopFocus},
        {L"v1|dynamicIsland|hideFullscreen|true",PageCommand::IslandHideFullscreenOn},
        {L"v1|dynamicIsland|hideFullscreen|false",PageCommand::IslandHideFullscreenOff},
        {L"v1|dynamicIsland|topmost|true",PageCommand::IslandTopmostOn},
        {L"v1|dynamicIsland|topmost|false",PageCommand::IslandTopmostOff},
        {L"v1|dynamicIsland|hover|true",PageCommand::IslandHoverOn},
        {L"v1|dynamicIsland|hover|false",PageCommand::IslandHoverOff},
        {L"v1|dynamicIsland|autoHide|true",PageCommand::IslandAutoHideOn},
        {L"v1|dynamicIsland|autoHide|false",PageCommand::IslandAutoHideOff},
        {L"v1|dynamicIsland|autoPopupEnabled|true",PageCommand::IslandAutoPopupOn},
        {L"v1|dynamicIsland|autoPopupEnabled|false",PageCommand::IslandAutoPopupOff},
        {L"v1|dynamicIsland|size|small",PageCommand::IslandSizeSmall},
        {L"v1|dynamicIsland|size|standard",PageCommand::IslandSizeStandard},
        {L"v1|dynamicIsland|size|large",PageCommand::IslandSizeLarge},
        {L"v1|dynamicIsland|material|none",PageCommand::IslandMaterialNone},
        {L"v1|dynamicIsland|material|liquid-glass",PageCommand::IslandMaterialLiquid},
        {L"v1|dynamicIsland|material|frosted-glass",PageCommand::IslandMaterialFrosted},
        {L"v1|dynamicIsland|material|acrylic",PageCommand::IslandMaterialAcrylic},
        {L"v1|dynamicIsland|shape|standard",PageCommand::IslandShapeStandard},
        {L"v1|dynamicIsland|shape|capsule",PageCommand::IslandShapeCapsule},
        {L"v1|dynamicIsland|clockStyle|simple",PageCommand::IslandClockSimple},
        {L"v1|dynamicIsland|clockStyle|progress",PageCommand::IslandClockProgress},
        {L"v1|dynamicIsland|clockStyle|digital",PageCommand::IslandClockDigital},
        {L"v1|dynamicIsland|clockStyle|date",PageCommand::IslandClockDate},
        {L"v1|dynamicIsland|clockStyle|flip",PageCommand::IslandClockFlip},
        {L"v1|dynamicIsland|clockStyle|pixel",PageCommand::IslandClockPixel},
        {L"v1|dynamicIsland|calendarStyle|default",PageCommand::IslandCalendarDefault},
        {L"v1|dynamicIsland|calendarStyle|chinese-almanac",PageCommand::IslandCalendarChineseAlmanac},
        {L"v1|dynamicIsland|countdownStyle|standard",PageCommand::IslandCountdownStandard},
        {L"v1|dynamicIsland|countdownStyle|violet",PageCommand::IslandCountdownViolet},
        {L"v1|dynamicIsland|resetAppearance",PageCommand::IslandResetAppearance},
        {L"v1|dynamicIsland|animationSpeed|slow",PageCommand::IslandAnimationSlow},
        {L"v1|dynamicIsland|animationSpeed|normal",PageCommand::IslandAnimationNormal},
        {L"v1|dynamicIsland|animationSpeed|fast",PageCommand::IslandAnimationFast},
        {L"v1|dynamicIsland|bounce|subtle",PageCommand::IslandBounceSubtle},
        {L"v1|dynamicIsland|bounce|normal",PageCommand::IslandBounceNormal},
        {L"v1|dynamicIsland|bounce|bouncy",PageCommand::IslandBounceBouncy},
        {L"v1|dynamicIsland|preview|compact",PageCommand::IslandPreviewCompact},
        {L"v1|dynamicIsland|preview|expanded",PageCommand::IslandPreviewExpanded},
        {L"v1|dynamicIsland|preview|stop",PageCommand::IslandPreviewStop},
        {L"v1|todayTodo|enabled|true",PageCommand::TodayTodoEnable},
        {L"v1|todayTodo|enabled|false",PageCommand::TodayTodoDisable},
        {L"v1|todayTodo|material|liquid-glass",PageCommand::TodayTodoLiquidGlass},
        {L"v1|todayTodo|material|frosted-glass",PageCommand::TodayTodoFrostedGlass},
        {L"v1|todayTodo|material|acrylic",PageCommand::TodayTodoAcrylic},
        {L"v1|todayTodo|material|solid",PageCommand::TodayTodoSolid},
        {L"v1|todayTodo|material|none",PageCommand::TodayTodoMaterialNone},
        {L"v1|todayTodo|reset",PageCommand::TodayTodoReset},
        {L"v1|ready", PageCommand::Ready},
        {L"v1|window|minimize", PageCommand::Minimize},
        {L"v1|window|maximize", PageCommand::ToggleFullscreen},
        {L"v1|window|close", PageCommand::Close},
        {L"v1|window|drag", PageCommand::Drag},
        {L"v1|window|dropzone-local", PageCommand::WallpaperDropZoneLocal},
        {L"v1|window|dropzone-music", PageCommand::MusicDropZone},
        {L"v1|window|dropzone-none", PageCommand::WallpaperDropZoneNone},
        {L"v1|wallpaper|dropFiles", PageCommand::WallpaperDropFiles},
        {L"v1|music|dropFiles", PageCommand::MusicDropFiles},
        {L"v1|window|music-import-folder", PageCommand::MusicImportFolder},
        {L"v1|window|music-import-files", PageCommand::MusicImportFiles},
        {L"v1|clock|enabled|true", PageCommand::ClockEnable},
        {L"v1|clock|enabled|false", PageCommand::ClockDisable},
        {L"v1|clock|style|welfare", PageCommand::ClockWelfare},
        {L"v1|clock|style|mond", PageCommand::ClockMond},
        {L"v1|clock|style|insideDream", PageCommand::ClockInsideDream},
        {L"v1|clock|style|simple", PageCommand::ClockSimple},
        {L"v1|clock|style|largeDate", PageCommand::ClockLargeDate},
        {L"v1|clock|style|analogClassic", PageCommand::ClockAnalogClassic},
        {L"v1|clock|style|digitalCard", PageCommand::ClockDigitalCard},
        {L"v1|clock|style|analogMinimal", PageCommand::ClockAnalogMinimal},
        {L"v1|clock|style|analogSquare", PageCommand::ClockAnalogSquare},
        {L"v1|clock|style|cityCard", PageCommand::ClockCityCard},
        {L"v1|clock|material|none", PageCommand::ClockMaterialNone},
        {L"v1|clock|material|liquid-glass", PageCommand::ClockMaterialLiquid},
        {L"v1|clock|material|frosted-glass", PageCommand::ClockMaterialFrosted},
        {L"v1|clock|material|acrylic", PageCommand::ClockMaterialAcrylic},
        {L"v1|clock|reset", PageCommand::ClockReset},
        {L"v1|clock|color", PageCommand::ClockColor},
        {L"v1|clock|position", PageCommand::ClockPosition},
        {L"v1|clock|center", PageCommand::ClockCenter},
        {L"v1|clock|centerHorizontal", PageCommand::ClockCenterHorizontal},
        {L"v1|performance|style|1", PageCommand::PerformanceStyle1},
        {L"v1|performance|style|2", PageCommand::PerformanceStyle2},
        {L"v1|performance|style|3", PageCommand::PerformanceStyle3},
        {L"v1|performance|color", PageCommand::PerformanceColor},
        {L"v1|spectrum|color", PageCommand::SpectrumColor},
        {L"v1|todayTodo|color", PageCommand::TodayTodoColor},
        {L"v1|calendar|enabled|true", PageCommand::CalendarEnable},
        {L"v1|calendar|enabled|false", PageCommand::CalendarDisable},
        {L"v1|calendar|theme|spacious", PageCommand::CalendarSpacious},
        {L"v1|calendar|theme|split", PageCommand::CalendarSplit},
        {L"v1|calendar|theme|todo", PageCommand::CalendarTodo},
        {L"v1|calendar|theme|island", PageCommand::CalendarIsland},
        {L"v1|calendar|theme|tile", PageCommand::CalendarTile},
        {L"v1|calendar|theme|grid", PageCommand::CalendarGrid},
        {L"v1|calendar|theme|countdown", PageCommand::CalendarCountdown},
        {L"v1|calendar|theme|remaining", PageCommand::CalendarRemaining},
        {L"v1|calendar|material|liquid-glass", PageCommand::CalendarLiquidGlass},
        {L"v1|calendar|material|frosted-glass", PageCommand::CalendarFrostedGlass},
        {L"v1|calendar|material|acrylic", PageCommand::CalendarAcrylic},
        {L"v1|calendar|material|solid", PageCommand::CalendarSolid},
        {L"v1|calendar|material|none", PageCommand::CalendarMaterialNone},
        {L"v1|calendar|textColor", PageCommand::CalendarTextColor},
        {L"v1|calendar|highlightColor", PageCommand::CalendarHighlightColor},
        {L"v1|calendar|panelColor", PageCommand::CalendarPanelColor},
        {L"v1|calendar|reset", PageCommand::CalendarReset},
        {L"v1|performance|enabled|true", PageCommand::PerformanceEnable},
        {L"v1|performance|enabled|false", PageCommand::PerformanceDisable},
        {L"v1|performance|material|liquid-glass", PageCommand::PerformanceLiquidGlass},
        {L"v1|performance|material|frosted-glass", PageCommand::PerformanceFrostedGlass},
        {L"v1|performance|material|acrylic", PageCommand::PerformanceAcrylic},
        {L"v1|performance|material|none", PageCommand::PerformanceMaterialNone},
        {L"v1|performance|reset", PageCommand::PerformanceReset},
        {L"v1|spectrum|enabled|true", PageCommand::SpectrumEnable},
        {L"v1|spectrum|enabled|false", PageCommand::SpectrumDisable},
        {L"v1|spectrum|reset", PageCommand::SpectrumReset},
        {L"v1|spectrum|style|pulse", PageCommand::SpectrumStylePulse},
        {L"v1|spectrum|style|blocks", PageCommand::SpectrumStyleBlocks},
        {L"v1|spectrum|style|waves", PageCommand::SpectrumStyleWaves},
        {L"v1|performance|resource-snapshot", PageCommand::PerformanceResourceSnapshot},
        {L"v1|almanac|enabled|true", PageCommand::AlmanacEnable},
        {L"v1|almanac|enabled|false", PageCommand::AlmanacDisable},
        {L"v1|almanac|material|liquid-glass", PageCommand::AlmanacLiquidGlass},
        {L"v1|almanac|material|frosted-glass", PageCommand::AlmanacFrostedGlass},
        {L"v1|almanac|material|acrylic", PageCommand::AlmanacAcrylic},
        {L"v1|almanac|material|none", PageCommand::AlmanacMaterialNone},
        {L"v1|almanac|reset", PageCommand::AlmanacReset},
        {L"v1|weather|enabled|true", PageCommand::WeatherEnable},
        {L"v1|weather|enabled|false", PageCommand::WeatherDisable},
        {L"v1|weather|material|liquid-glass", PageCommand::WeatherLiquidGlass},
        {L"v1|weather|material|frosted-glass", PageCommand::WeatherFrostedGlass},
        {L"v1|weather|material|acrylic", PageCommand::WeatherAcrylic},
        {L"v1|weather|material|none", PageCommand::WeatherMaterialNone},
        {L"v1|weather|reset", PageCommand::WeatherReset},
        {L"v1|weather|refresh", PageCommand::WeatherRefresh},
        {L"v1|weather|location-settings", PageCommand::WeatherLocationSettings},
        {L"v1|weather|city|auto", PageCommand::WeatherCityAuto},
        {L"v1|weather|city|beijing", PageCommand::WeatherCityBeijing},
        {L"v1|weather|city|shanghai", PageCommand::WeatherCityShanghai},
        {L"v1|weather|city|guangzhou", PageCommand::WeatherCityGuangzhou},
        {L"v1|weather|city|shenzhen", PageCommand::WeatherCityShenzhen},
        {L"v1|weather|city|hangzhou", PageCommand::WeatherCityHangzhou},
        {L"v1|weather|city|chengdu", PageCommand::WeatherCityChengdu},
        {L"v1|weather|city|wuhan", PageCommand::WeatherCityWuhan},
        {L"v1|weather|city|nanjing", PageCommand::WeatherCityNanjing},
        {L"v1|weather|city|zhengzhou", PageCommand::WeatherCityZhengzhou},
        {L"v1|weather|style|1", PageCommand::WeatherStyle1},
        {L"v1|weather|style|2", PageCommand::WeatherStyle2},
        {L"v1|weather|style|3", PageCommand::WeatherStyle3},
        {L"v1|weather|style|4", PageCommand::WeatherStyle4},
        {L"v1|organizer|enabled|true", PageCommand::OrganizerEnable},
        {L"v1|organizer|enabled|false", PageCommand::OrganizerDisable},
        {L"v1|organizer|material|liquid-glass", PageCommand::OrganizerLiquidGlass},
        {L"v1|organizer|material|frosted-glass", PageCommand::OrganizerFrostedGlass},
        {L"v1|organizer|material|acrylic", PageCommand::OrganizerAcrylic},
        {L"v1|organizer|material|none", PageCommand::OrganizerMaterialNone},
        {L"v1|organizer|reset", PageCommand::OrganizerReset},
        {L"v1|organizer|showNames|true", PageCommand::OrganizerShowNamesOn},
        {L"v1|organizer|showNames|false", PageCommand::OrganizerShowNamesOff},
        {L"v1|organizer|collectNew|true", PageCommand::OrganizerCollectNewOn},
        {L"v1|organizer|collectNew|false", PageCommand::OrganizerCollectNewOff},
        {L"v1|organizer|rename", PageCommand::OrganizerRename},
        {L"v1|pomodoro|enabled|true", PageCommand::PomodoroEnable},
        {L"v1|pomodoro|enabled|false", PageCommand::PomodoroDisable},
        {L"v1|pomodoro|material|liquid-glass", PageCommand::PomodoroLiquidGlass},
        {L"v1|pomodoro|material|frosted-glass", PageCommand::PomodoroFrostedGlass},
        {L"v1|pomodoro|material|acrylic", PageCommand::PomodoroAcrylic},
        {L"v1|pomodoro|material|none", PageCommand::PomodoroMaterialNone},
        {L"v1|pomodoro|reset", PageCommand::PomodoroReset},
        {L"v1|pomodoro|autoStart|true", PageCommand::PomodoroAutoStartOn},
        {L"v1|pomodoro|autoStart|false", PageCommand::PomodoroAutoStartOff},
        {L"v1|pomodoro|sound|true", PageCommand::PomodoroSoundOn},
        {L"v1|pomodoro|sound|false", PageCommand::PomodoroSoundOff},
        {L"v1|pomodoro|toggle", PageCommand::PomodoroToggle},
        {L"v1|pomodoro|skip", PageCommand::PomodoroSkip},
        {L"v1|pomodoro|restart", PageCommand::PomodoroRestart},
        {L"v1|pomodoro|color", PageCommand::PomodoroColor},
        {L"v1|countdown|enabled|true", PageCommand::CountdownEnable},
        {L"v1|countdown|enabled|false", PageCommand::CountdownDisable},
        {L"v1|countdown|material|liquid-glass", PageCommand::CountdownLiquidGlass},
        {L"v1|countdown|material|frosted-glass", PageCommand::CountdownFrostedGlass},
        {L"v1|countdown|material|acrylic", PageCommand::CountdownAcrylic},
        {L"v1|countdown|material|none", PageCommand::CountdownMaterialNone},
        {L"v1|countdown|reset", PageCommand::CountdownReset},
        {L"v1|countdown|preset|custom", PageCommand::CountdownPresetFirst},
        {L"v1|countdown|preset|newYear", static_cast<PageCommand>(static_cast<int>(PageCommand::CountdownPresetFirst)+1)},
        {L"v1|countdown|preset|springFestival", static_cast<PageCommand>(static_cast<int>(PageCommand::CountdownPresetFirst)+2)},
        {L"v1|countdown|preset|labourDay", static_cast<PageCommand>(static_cast<int>(PageCommand::CountdownPresetFirst)+3)},
        {L"v1|countdown|preset|dragonBoat", static_cast<PageCommand>(static_cast<int>(PageCommand::CountdownPresetFirst)+4)},
        {L"v1|countdown|preset|midAutumn", static_cast<PageCommand>(static_cast<int>(PageCommand::CountdownPresetFirst)+5)},
        {L"v1|countdown|preset|nationalDay", static_cast<PageCommand>(static_cast<int>(PageCommand::CountdownPresetFirst)+6)},
        {L"v1|countdown|preset|christmas", static_cast<PageCommand>(static_cast<int>(PageCommand::CountdownPresetFirst)+7)},
        {L"v1|countdown|yearly|true", PageCommand::CountdownYearlyOn},
        {L"v1|countdown|yearly|false", PageCommand::CountdownYearlyOff},
        {L"v1|countdown|mode|up", PageCommand::CountdownCountUpOn},
        {L"v1|countdown|mode|down", PageCommand::CountdownCountUpOff},
        {L"v1|countdown|lunar|true", PageCommand::CountdownLunarOn},
        {L"v1|countdown|lunar|false", PageCommand::CountdownLunarOff},
        {L"v1|countdown|edit", PageCommand::CountdownEdit},
        {L"v1|countdown|color", PageCommand::CountdownColor},
        {L"v1|countdown|accent", PageCommand::CountdownAccent},
        {L"v1|moments|enabled|true", PageCommand::MomentsEnable},
        {L"v1|moments|enabled|false", PageCommand::MomentsDisable},
        {L"v1|moments|material|liquid-glass", PageCommand::MomentsLiquidGlass},
        {L"v1|moments|material|frosted-glass", PageCommand::MomentsFrostedGlass},
        {L"v1|moments|material|acrylic", PageCommand::MomentsAcrylic},
        {L"v1|moments|material|none", PageCommand::MomentsMaterialNone},
        {L"v1|moments|reset", PageCommand::MomentsReset},
        {L"v1|moments|shuffle|true", PageCommand::MomentsShuffleOn},
        {L"v1|moments|shuffle|false", PageCommand::MomentsShuffleOff},
        {L"v1|moments|add", PageCommand::MomentsAdd},
        {L"v1|moments|clear", PageCommand::MomentsClear},
        {L"v1|icons|enabled|true", PageCommand::IconsEnable},
        {L"v1|icons|enabled|false", PageCommand::IconsDisable},
        {L"v1|icons|autoHide|true", PageCommand::IconsAutoHideOn},
        {L"v1|icons|autoHide|false", PageCommand::IconsAutoHideOff},
        {L"v1|icons|restoreOnInput|true", PageCommand::IconsRestoreOn},
        {L"v1|icons|restoreOnInput|false", PageCommand::IconsRestoreOff},
        {L"v1|icons|reset", PageCommand::IconsReset},
        {L"v1|taskbar|enabled|true", PageCommand::TaskbarEnable},
        {L"v1|taskbar|enabled|false", PageCommand::TaskbarDisable},
        {L"v1|taskbar|transparent|true", PageCommand::TaskbarTransparentOn},
        {L"v1|taskbar|transparent|false", PageCommand::TaskbarTransparentOff},
        {L"v1|taskbar|autoHide|true", PageCommand::TaskbarAutoHideOn},
        {L"v1|taskbar|autoHide|false", PageCommand::TaskbarAutoHideOff},
        {L"v1|taskbar|hideBehavior|fully-hidden", PageCommand::TaskbarHideFully},
        {L"v1|taskbar|hideBehavior|auto-hide", PageCommand::TaskbarHideAuto},
        {L"v1|taskbar|reset", PageCommand::TaskbarReset},
        {L"v1|minimize|enabled|true", PageCommand::MinimizeEnable},
        {L"v1|minimize|enabled|false", PageCommand::MinimizeDisable},
        {L"v1|minimize|restore|true", PageCommand::MinimizeRestoreOn},
        {L"v1|minimize|restore|false", PageCommand::MinimizeRestoreOff},
        {L"v1|minimize|launch|true", PageCommand::MinimizeLaunchOn},
        {L"v1|minimize|launch|false", PageCommand::MinimizeLaunchOff},
        {L"v1|minimize|multiMonitor|true", PageCommand::MinimizeMultiMonitorOn},
        {L"v1|minimize|multiMonitor|false", PageCommand::MinimizeMultiMonitorOff},
        {L"v1|minimize|unhideTaskbar|true", PageCommand::MinimizeUnhideTaskbarOn},
        {L"v1|minimize|unhideTaskbar|false", PageCommand::MinimizeUnhideTaskbarOff},
        {L"v1|minimize|engine|modern", PageCommand::MinimizeModern},
        {L"v1|minimize|engine|classic", PageCommand::MinimizeClassic},
        {L"v1|minimize|reset", PageCommand::MinimizeReset},
        {L"v1|radial|enabled|true", PageCommand::RadialEnable},
        {L"v1|radial|enabled|false", PageCommand::RadialDisable},
        {L"v1|radial|material|liquid-glass", PageCommand::RadialLiquidGlass},
        {L"v1|radial|material|frosted-glass", PageCommand::RadialFrostedGlass},
        {L"v1|radial|material|acrylic", PageCommand::RadialAcrylic},
        {L"v1|radial|material|none", PageCommand::RadialMaterialNone},
        {L"v1|radial|reset", PageCommand::RadialReset},
        {L"v1|radial|capture|true", PageCommand::RadialCaptureBegin},
        {L"v1|radial|capture|false", PageCommand::RadialCaptureEnd},
        {L"v1|dock|enabled|true", PageCommand::DockEnable},
        {L"v1|dock|enabled|false", PageCommand::DockDisable},
        {L"v1|dock|material|liquid-glass", PageCommand::DockLiquidGlass},
        {L"v1|dock|material|frosted-glass", PageCommand::DockFrostedGlass},
        {L"v1|dock|material|acrylic", PageCommand::DockAcrylic},
        {L"v1|dock|reset", PageCommand::DockReset},
        {L"v1|dock|positionMode|center", PageCommand::DockPositionModeCenter},
        {L"v1|dock|positionMode|left", PageCommand::DockPositionModeLeft},
        {L"v1|dock|positionMode|right", PageCommand::DockPositionModeRight},
        {L"v1|dock|edge|bottom", PageCommand::DockEdgeBottom},
        {L"v1|dock|edge|top", PageCommand::DockEdgeTop},
        {L"v1|dock|edge|left", PageCommand::DockEdgeLeft},
        {L"v1|dock|edge|right", PageCommand::DockEdgeRight},
        {L"v1|dock|launchpadEnabled|true", PageCommand::DockLaunchpadEnable},
        {L"v1|dock|launchpadEnabled|false", PageCommand::DockLaunchpadDisable},
        {L"v1|dock|showStartMenu|true", PageCommand::DockStartMenuOn},
        {L"v1|dock|showStartMenu|false", PageCommand::DockStartMenuOff},
        {L"v1|dock|material|none", PageCommand::DockNoMaterial},
        {L"v1|dock|reflection|true", PageCommand::DockReflectionOn},
        {L"v1|dock|reflection|false", PageCommand::DockReflectionOff},
        {L"v1|dock|animation|true", PageCommand::DockAnimationOn},
        {L"v1|dock|animation|false", PageCommand::DockAnimationOff},
        {L"v1|dock|animateRestore|true", PageCommand::DockAnimateRestoreOn},
        {L"v1|dock|animateRestore|false", PageCommand::DockAnimateRestoreOff},
        {L"v1|dock|animateLaunch|true", PageCommand::DockAnimateLaunchOn},
        {L"v1|dock|animateLaunch|false", PageCommand::DockAnimateLaunchOff},
        {L"v1|dock|animateClose|true", PageCommand::DockAnimateCloseOn},
        {L"v1|dock|animateClose|false", PageCommand::DockAnimateCloseOff},
        {L"v1|dock|runningPreview|false", PageCommand::DockRunningIcons},
        {L"v1|dock|runningPreview|true", PageCommand::DockRunningPreviews},
        {L"v1|dock|showRunning|true", PageCommand::DockShowRunningOn},
        {L"v1|dock|showRunning|false", PageCommand::DockShowRunningOff},
        {L"v1|dock|systemTray|true", PageCommand::DockSystemTrayOn},
        {L"v1|dock|systemTray|false", PageCommand::DockSystemTrayOff},
        {L"v1|dock|showNotificationArea|true", PageCommand::DockNotificationAreaOn},
        {L"v1|dock|showNotificationArea|false", PageCommand::DockNotificationAreaOff},
        {L"v1|dock|summonEnabled|true", PageCommand::DockSummonEnable},
        {L"v1|dock|summonEnabled|false", PageCommand::DockSummonDisable},
        {L"v1|dock|summonMode|shortcut", PageCommand::DockSummonShortcutMode},
        {L"v1|dock|summonMode|edge", PageCommand::DockSummonEdgeMode},
        {L"v1|dock|summonCapture|true", PageCommand::DockSummonCaptureBegin},
        {L"v1|dock|summonCapture|false", PageCommand::DockSummonCaptureEnd},
    };
    // Exact string_view equality also rejects embedded NUL and other controls.
    for (const auto& entry : commands) {
        if (message == entry.message) return entry.command;
    }
    return PageCommand::Invalid;
}

}  // namespace lume::ui
