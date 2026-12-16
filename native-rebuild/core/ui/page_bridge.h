#pragma once

#include "core/dynamic_island/expanded_widgets.h"
#include "core/weather/weather.h"
#include <optional>
#include <string>
#include <string_view>

namespace lume::ui {

enum class PageCommand {
    Invalid,
    Ready,
    Minimize,
    ToggleFullscreen,
    Close,
    Drag,
    WallpaperDropZoneLocal,
    MusicDropZone,
    WallpaperDropZoneNone,
    WallpaperDropFiles,
    MusicDropFiles,
    ClockEnable,
    ClockDisable,
    ClockWelfare,
    ClockMond,
    ClockInsideDream,
    ClockSimple,
    ClockLargeDate, ClockAnalogClassic, ClockDigitalCard, ClockAnalogMinimal, ClockAnalogSquare,
    ClockMaterialNone, ClockMaterialLiquid, ClockMaterialFrosted, ClockMaterialAcrylic,
    ClockReset,
    CalendarEnable,
    CalendarDisable,
    CalendarSpacious,
    CalendarSplit,
    CalendarTodo,
    CalendarIsland,
    CalendarLiquidGlass,
    CalendarFrostedGlass, CalendarAcrylic,
    CalendarSolid,
    CalendarTextColor,
    CalendarHighlightColor,
    CalendarPanelColor,
    CalendarReset,
    PerformanceEnable,
    PerformanceDisable,
    PerformanceLiquidGlass,
    PerformanceFrostedGlass, PerformanceAcrylic,
    PerformanceReset,
    PerformanceResourceSnapshot,
    AlmanacEnable,
    AlmanacDisable,
    AlmanacLiquidGlass,
    AlmanacFrostedGlass, AlmanacAcrylic,
    AlmanacReset,
    WeatherEnable, WeatherDisable, WeatherLiquidGlass, WeatherFrostedGlass, WeatherAcrylic, WeatherReset, WeatherRefresh,
    WeatherLocationSettings,
    WeatherCityAuto, WeatherCityBeijing, WeatherCityShanghai, WeatherCityGuangzhou,
    WeatherCityShenzhen, WeatherCityHangzhou, WeatherCityChengdu, WeatherCityWuhan, WeatherCityNanjing, WeatherCityZhengzhou,
    WeatherStyle1, WeatherStyle2, WeatherStyle3, WeatherStyle4,
    OrganizerEnable, OrganizerDisable, OrganizerLiquidGlass, OrganizerFrostedGlass, OrganizerAcrylic, OrganizerReset,
    OrganizerIconScaleFirst,
    OrganizerIconScaleLast = OrganizerIconScaleFirst + 70,
    OrganizerIconSpacingFirst,
    OrganizerIconSpacingLast = OrganizerIconSpacingFirst + 24,
    OrganizerShowNamesOn,
    OrganizerShowNamesOff,
    IconsEnable, IconsDisable, IconsAutoHideOn, IconsAutoHideOff, IconsRestoreOn, IconsRestoreOff, IconsReset,
    // Canonical integer delay commands map into this bounded contiguous range.
    IconsDelayFirst,
    IconsDelayLast = IconsDelayFirst + 57,
    TaskbarEnable, TaskbarDisable, TaskbarTransparentOn, TaskbarTransparentOff,
    TaskbarAutoHideOn, TaskbarAutoHideOff, TaskbarHideFully, TaskbarHideAuto, TaskbarReset,
    MinimizeEnable, MinimizeDisable, MinimizeRestoreOn, MinimizeRestoreOff,
    MinimizeLaunchOn, MinimizeLaunchOff, MinimizeMultiMonitorOn, MinimizeMultiMonitorOff,
    MinimizeUnhideTaskbarOn, MinimizeUnhideTaskbarOff, MinimizeModern, MinimizeClassic, MinimizeReset,
    MinimizeDurationFirst,
    MinimizeDurationLast = MinimizeDurationFirst + 1950,
    MinimizeUnhideDurationFirst,
    MinimizeUnhideDurationLast = MinimizeUnhideDurationFirst + 5000,
    RadialEnable, RadialDisable, RadialLiquidGlass, RadialFrostedGlass, RadialAcrylic, RadialReset,
    RadialCaptureBegin, RadialCaptureEnd,
    // The range represents encoded shortcut codes 1..4095; invalid keys have no command.
    RadialShortcutFirst,
    RadialShortcutLast = RadialShortcutFirst + 4094,
    DockEnable, DockDisable, DockLiquidGlass, DockFrostedGlass, DockAcrylic, DockReset,
    DockNoMaterial, DockReflectionOn, DockReflectionOff,
    DockSystemTrayOn, DockSystemTrayOff,
    DockNotificationAreaOn, DockNotificationAreaOff,
    DockSummonEnable, DockSummonDisable, DockSummonCaptureBegin, DockSummonCaptureEnd,
    DockSummonShortcutMode, DockSummonEdgeMode,
    DockSummonShortcutFirst,
    DockSummonShortcutLast = DockSummonShortcutFirst + 4095,
    DockScreenFirst, DockScreenLast = DockScreenFirst + 64,
    DockIconScaleFirst,
    DockIconScaleLast = DockIconScaleFirst + 70,
    DockPositionFirst,
    DockPositionLast = DockPositionFirst + 100,
    DockPositionModeCenter, DockPositionModeLeft, DockPositionModeRight,
    DockEdgeBottom, DockEdgeTop, DockEdgeLeft, DockEdgeRight, DockStartMenuOn, DockStartMenuOff,
    DockLaunchpadEnable, DockLaunchpadDisable,
    DockPositionOffsetFirst,
    DockPositionOffsetLast = DockPositionOffsetFirst + 50,
    DockBottomOffsetFirst,
    DockBottomOffsetLast = DockBottomOffsetFirst + 160,
    DockIconSpacingFirst,
    DockIconSpacingLast = DockIconSpacingFirst + 20,
    DockLaunchpadScaleFirst,
    DockLaunchpadScaleLast=DockLaunchpadScaleFirst+80,
    DockLaunchpadIconScaleFirst,
    DockLaunchpadIconScaleLast=DockLaunchpadIconScaleFirst+70,
    DockReflectionRatioFirst,
    DockReflectionRatioLast = DockReflectionRatioFirst + 100,
    DockReflectionTransparencyFirst,
    DockReflectionTransparencyLast = DockReflectionTransparencyFirst + 100,
    TodayTodoEnable, TodayTodoDisable, TodayTodoLiquidGlass, TodayTodoFrostedGlass, TodayTodoAcrylic, TodayTodoSolid, TodayTodoReset,
    IslandEnable, IslandDisable, IslandLock, IslandUnlock, IslandReset,
    IslandExpand, IslandCollapse, IslandFocus, IslandStopFocus,
    IslandHideFullscreenOn, IslandHideFullscreenOff,
    IslandTopmostOn, IslandTopmostOff, IslandHoverOn, IslandHoverOff, IslandAutoHideOn, IslandAutoHideOff,
    IslandSizeSmall, IslandSizeStandard, IslandSizeLarge,
    IslandMaterialNone, IslandMaterialLiquid, IslandMaterialFrosted, IslandMaterialAcrylic,
    IslandShapeStandard, IslandShapeCapsule, IslandResetAppearance,
    IslandClockSimple, IslandClockProgress, IslandClockDigital, IslandClockDate, IslandClockFlip, IslandClockPixel,
    IslandAnimationSlow, IslandAnimationNormal, IslandAnimationFast,
    IslandBounceSubtle, IslandBounceNormal, IslandBounceBouncy,
    IslandPreviewCompact, IslandPreviewExpanded, IslandPreviewStop,
    IslandLeftWidgetFirst,
    IslandLeftWidgetLast=IslandLeftWidgetFirst+30,
    IslandRightWidgetFirst,
    IslandRightWidgetLast=IslandRightWidgetFirst+30,
    IslandScreenFirst,
    IslandScreenLast=IslandScreenFirst+64,
    IslandHoverDelayFirst,
    IslandHoverDelayLast=IslandHoverDelayFirst+900,
    IslandExpandedLayoutFirst,
    IslandExpandedLayoutLast=IslandExpandedLayoutFirst+dynamic_island::ExpandedLayoutMaximum,
    SpectrumEnable, SpectrumDisable, SpectrumReset, SpectrumStylePulse, SpectrumStyleBlocks, SpectrumStyleWaves,
    SpectrumSizeFirst,
    SpectrumSizeLast = SpectrumSizeFirst + 250,
    // Per-style bar settings; ranges are 2..24 and 0..12.
    SpectrumPulseBarWidthFirst,
    SpectrumPulseBarWidthLast = SpectrumPulseBarWidthFirst + 22,
    SpectrumPulseBarGapFirst,
    SpectrumPulseBarGapLast = SpectrumPulseBarGapFirst + 12,
    SpectrumBarWidthFirst,
    SpectrumBarWidthLast = SpectrumBarWidthFirst + 22,
    SpectrumBarGapFirst,
    SpectrumBarGapLast = SpectrumBarGapFirst + 12,
    SpectrumWavesBarWidthFirst,
    SpectrumWavesBarWidthLast = SpectrumWavesBarWidthFirst + 22,
    SpectrumWavesBarGapFirst,
    SpectrumWavesBarGapLast = SpectrumWavesBarGapFirst + 12,
    // Append new commands so existing numeric ranges keep their values.
    DockShowRunningOn, DockShowRunningOff,
    IslandCalendarDefault, IslandCalendarChineseAlmanac,
    DockRunningIcons, DockRunningPreviews,
    DockAnimationOn, DockAnimationOff,
    DockAnimateRestoreOn, DockAnimateRestoreOff,
    DockAnimateLaunchOn, DockAnimateLaunchOff,
    DockAnimateCloseOn, DockAnimateCloseOff,
    DockAnimationDurationFirst, DockAnimationDurationLast = DockAnimationDurationFirst + 1950,
    IslandCountdownDateFirst, IslandCountdownDateLast = IslandCountdownDateFirst + 2932896,
    IslandCountdownStandard,
    IslandCountdownViolet,
    IslandAutoPopupOn, IslandAutoPopupOff,
    // Settings that used to live in the widgets' right-click menus. The
    // colour and position commands open the native picker over the manager.
    ClockColor, ClockPosition, ClockCenter, ClockCenterHorizontal,
    ClockScaleFirst, ClockScaleLast = ClockScaleFirst + 260,
    PerformanceStyle1, PerformanceStyle2, PerformanceColor,
    SpectrumColor, TodayTodoColor,
    // "instance|1..16": the widget of that kind the settings page shows.
    WeatherInstanceFirst, WeatherInstanceLast = WeatherInstanceFirst + 15,
    PerformanceInstanceFirst, PerformanceInstanceLast = PerformanceInstanceFirst + 15,
    AlmanacInstanceFirst, AlmanacInstanceLast = AlmanacInstanceFirst + 15,
    CalendarInstanceFirst, CalendarInstanceLast = CalendarInstanceFirst + 15,
    ClockInstanceFirst, ClockInstanceLast = ClockInstanceFirst + 15,
    SpectrumInstanceFirst, SpectrumInstanceLast = SpectrumInstanceFirst + 15,
    PerformanceStyle3, CalendarTile, CalendarGrid, CalendarCountdown, CalendarRemaining, ClockCityCard,
    // Organizer selection follows the collection model's capacity.
    OrganizerInstanceFirst, OrganizerInstanceLast = OrganizerInstanceFirst + 63,
    OrganizerCollectNewOn, OrganizerCollectNewOff,
    // The tomato timer.
    PomodoroEnable, PomodoroDisable, PomodoroLiquidGlass, PomodoroFrostedGlass, PomodoroAcrylic, PomodoroReset,
    PomodoroStyleFirst, PomodoroStyleLast = PomodoroStyleFirst + 1,
    PomodoroFocusFirst, PomodoroFocusLast = PomodoroFocusFirst + 119,
    PomodoroShortBreakFirst, PomodoroShortBreakLast = PomodoroShortBreakFirst + 59,
    PomodoroLongBreakFirst, PomodoroLongBreakLast = PomodoroLongBreakFirst + 59,
    PomodoroRoundsFirst, PomodoroRoundsLast = PomodoroRoundsFirst + 6,
    PomodoroAutoStartOn, PomodoroAutoStartOff, PomodoroSoundOn, PomodoroSoundOff,
    PomodoroToggle, PomodoroSkip, PomodoroRestart, PomodoroColor,
    PomodoroInstanceFirst, PomodoroInstanceLast = PomodoroInstanceFirst + 15,
    // The countdown.
    CountdownEnable, CountdownDisable, CountdownLiquidGlass, CountdownFrostedGlass, CountdownAcrylic, CountdownReset,
    CountdownStyleFirst, CountdownStyleLast = CountdownStyleFirst + 2,
    CountdownPresetFirst, CountdownPresetLast = CountdownPresetFirst + 7,
    CountdownYearlyOn, CountdownYearlyOff, CountdownCountUpOn, CountdownCountUpOff, CountdownEdit, CountdownColor, CountdownAccent,
    CountdownLunarOn, CountdownLunarOff, CountdownLunarDateFirst, CountdownLunarDateLast = CountdownLunarDateFirst + 1129,
    CountdownInstanceFirst, CountdownInstanceLast = CountdownInstanceFirst + 15,
    CountdownDateFirst, CountdownDateLast = CountdownDateFirst + 2932896,
    // 时光: photos and videos.
    MomentsEnable, MomentsDisable, MomentsLiquidGlass, MomentsFrostedGlass, MomentsAcrylic, MomentsReset,
    MomentsStyleFirst, MomentsStyleLast = MomentsStyleFirst + 1,
    MomentsIntervalFirst, MomentsIntervalLast = MomentsIntervalFirst + 597,
    MomentsShuffleOn, MomentsShuffleOff, MomentsAdd, MomentsClear,
    MomentsRemoveFirst, MomentsRemoveLast = MomentsRemoveFirst + 59,
    MomentsInstanceFirst, MomentsInstanceLast = MomentsInstanceFirst + 15,
    OrganizerRename,
    // Appended so existing numeric command ranges remain stable.
    CalendarMaterialNone, PerformanceMaterialNone, AlmanacMaterialNone,
    WeatherMaterialNone, OrganizerMaterialNone, RadialMaterialNone,
    TodayTodoMaterialNone, PomodoroMaterialNone, CountdownMaterialNone,
    MomentsMaterialNone,
    WeatherSearchCityFirst,
    WeatherSearchCityLast = WeatherSearchCityFirst + weather::SearchCityCapacity - 1,
    TodayTodoInstanceFirst, TodayTodoInstanceLast = TodayTodoInstanceFirst + 31,
    // Size commands are appended to keep all existing page command values stable.
    WeatherScaleFirst, WeatherScaleLast = WeatherScaleFirst + 250,
    AlmanacScaleFirst, AlmanacScaleLast = AlmanacScaleFirst + 250,
    PerformanceScaleFirst, PerformanceScaleLast = PerformanceScaleFirst + 250,
    TodayTodoScaleFirst, TodayTodoScaleLast = TodayTodoScaleFirst + 250,
    CalendarScaleFirst, CalendarScaleLast = CalendarScaleFirst + 250,
    MomentsScaleFirst, MomentsScaleLast = MomentsScaleFirst + 250,
    PomodoroScaleFirst, PomodoroScaleLast = PomodoroScaleFirst + 250,
    CountdownScaleFirst, CountdownScaleLast = CountdownScaleFirst + 250,
    // Native pickers for the local music library (folder scan, then files).
    MusicImportFolder, MusicImportFiles,
};

// Only the exact, versioned page protocol is accepted; no normalization.
PageCommand ParsePageCommand(std::wstring_view message) noexcept;

// WebView JSON must be a canonical, unescaped JSON string with no surrounding whitespace.
PageCommand ParsePageJson(std::wstring_view json) noexcept;

struct OrganizerRenamePageCommand {
    std::string collectionId;
    std::string title;
};

// The settings editor sends the collection ID and a bounded, hex-encoded UTF-8 title.
std::optional<OrganizerRenamePageCommand> ParseOrganizerRenamePageJson(std::wstring_view json) noexcept;

struct WeatherPlacePageCommand {
    double latitude = 0, longitude = 0;
    std::string name;      // Decoded UTF-8 display name.
    std::string timezone;  // IANA zone the geocoder reported.
};

// "v1|weather|place|<latitude>|<longitude>|<timezone>|<hex UTF-8 name>"; the
// session still validates the decoded place before it is saved.
std::optional<WeatherPlacePageCommand> ParseWeatherPlacePageJson(std::wstring_view json) noexcept;

}  // namespace lume::ui
