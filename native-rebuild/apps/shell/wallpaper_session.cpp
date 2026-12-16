#include "apps/shell/wallpaper_session.h"
#include "apps/shell/wallpaper_resource_monitor.h"
#include "platform/windows/text_util.h"
#include "platform/windows/shell_surface.h"
#include "core/wallpaper/library.h"
#include "core/wallpaper/playback_preferences.h"
#include "platform/windows/local_settings_file_store.h"
#include "platform/windows/mpv_process_controller.h"
#include "platform/windows/diagnostics/runtime_log.h"
#include "platform/windows/wallpaper/download.h"
#include "platform/windows/wallpaper/media_server.h"
#include "platform/windows/wallpaper/static_image.h"
#include "platform/windows/wallpaper/system_wallpaper.h"
#include "vendor/nlohmann/json.hpp"
#include <shobjidl.h>
#include <wtsapi32.h>
#include <dwmapi.h>
#include <algorithm>
#include <atomic>
#include <cctype>
#include <charconv>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <filesystem>
#include <fstream>
#include <optional>
#include <map>
#include <mutex>
#include <set>
#include <thread>
namespace lume::shell {
bool detail::WallpaperDisplayCovered(const RECT& display,const std::vector<WallpaperCoverageWindow>& windows,
                                     bool desktopForeground) {
    if(desktopForeground)return false;
    for(const auto& window:windows) {
        if(window.shellOverlay)continue;
        const auto& bounds=window.bounds;
        if(bounds.left>display.left+2||bounds.top>display.top+2||
            bounds.right<display.right-2||bounds.bottom<display.bottom-2)continue;
        // A game may remain visible and unminimized behind Show Desktop. Once
        // the desktop above it is reached in Z order it cannot cover this screen.
        return !window.desktop;
    }
    return false;
}
bool detail::WallpaperDisplayGridCovered(const RECT& display,
    const std::vector<WallpaperCoverageWindow>& windows,bool desktopForeground) {
    if(desktopForeground)return false;
    const auto width=static_cast<std::int64_t>(display.right)-display.left;
    const auto height=static_cast<std::int64_t>(display.bottom)-display.top;
    if(width<=0||height<=0)return false;
    constexpr std::int64_t tileSize=50;
    constexpr std::int64_t coveragePercent=95;
    const auto columns=(width+tileSize-1)/tileSize;
    const auto rows=(height+tileSize-1)/tileSize;
    const auto total=rows*columns;
    std::vector<std::uint8_t> occupied(static_cast<std::size_t>(total));
    std::int64_t covered=0;
    for(const auto& window:windows) {
        if(window.shellOverlay)continue;
        if(window.desktop)break;
        const auto left=std::max<std::int64_t>(display.left,window.bounds.left);
        const auto top=std::max<std::int64_t>(display.top,window.bounds.top);
        const auto right=std::min<std::int64_t>(display.right,window.bounds.right);
        const auto bottom=std::min<std::int64_t>(display.bottom,window.bounds.bottom);
        if(left>=right||top>=bottom)continue;
        if(window.maximized)return true;
        const auto intersectionWidth=right-left;
        const auto intersectionHeight=bottom-top;
        if(intersectionWidth*intersectionHeight*100>=width*height*coveragePercent)return true;
        const auto firstColumn=(left-display.left)/tileSize;
        const auto lastColumn=(right-1-display.left)/tileSize;
        const auto firstRow=(top-display.top)/tileSize;
        const auto lastRow=(bottom-1-display.top)/tileSize;
        for(auto row=firstRow;row<=lastRow;++row) {
            for(auto column=firstColumn;column<=lastColumn;++column) {
                auto& tile=occupied[static_cast<std::size_t>(row*columns+column)];
                if(!tile) {
                    tile=1;
                    ++covered;
                    if(covered*100>=total*coveragePercent)return true;
                }
            }
        }
    }
    return false;
}
bool detail::WallpaperForegroundWindowIntersectsDisplay(const RECT& window,const RECT& display) {
    RECT overlap{};
    return IntersectRect(&overlap,&window,&display)!=FALSE;
}
namespace {
using Json=nlohmann::json;
using namespace platform::windows;
namespace net=platform::windows::wallpaper;
namespace fs=std::filesystem;
using Action=ui::WallpaperAction;
using PerformanceSettings=application_settings::Preferences::PerformanceSettings;
constexpr UINT NotifyMessage=WM_APP+111;
constexpr std::size_t MaxImportFiles=32;
constexpr std::size_t MaxQueuedDownloads=32;
struct ImportPathLess {
    bool operator()(const std::wstring& left,const std::wstring& right)const {
        return CompareStringOrdinal(left.data(),static_cast<int>(left.size()),
            right.data(),static_cast<int>(right.size()),TRUE)==CSTR_LESS_THAN;
    }
};
constexpr auto SignInFrameGrace=std::chrono::minutes(2);
constexpr DWORD SignInFrameGraceMs=static_cast<DWORD>(
    std::chrono::duration_cast<std::chrono::milliseconds>(SignInFrameGrace).count());
bool IsSignInFrameName(std::wstring_view name) {
    constexpr std::wstring_view prefix=L"display-",suffix=L".jpg";
    if(name.size()<=prefix.size()+suffix.size()||name.substr(0,prefix.size())!=prefix||
        name.substr(name.size()-suffix.size())!=suffix)return false;
    name.remove_prefix(prefix.size());
    name.remove_suffix(suffix.size());
    const auto hyphen=name.find(L'-');
    const auto digits=[](std::wstring_view part){
        return !part.empty()&&part.size()<=20&&std::all_of(part.begin(),part.end(),
            [](wchar_t ch){return ch>=L'0'&&ch<=L'9';});
    };
    return hyphen!=name.npos&&digits(name.substr(0,hyphen))&&digits(name.substr(hyphen+1));
}
std::wstring ReferencedFileName(const fs::path& path) {
    // Keep references through Windows short paths as well as ordinary paths.
    const auto name=path.filename().wstring();
    if(name.find(L'~')==name.npos)return name;
    wchar_t expanded[MAX_PATH]{};
    const auto length=GetLongPathNameW(path.c_str(),expanded,MAX_PATH);
    return length&&length<MAX_PATH?fs::path(expanded).filename().wstring():name;
}
bool SafeFrameDirectory(const fs::path& directory) {
    const auto attributes=GetFileAttributesW(directory.c_str());
    return attributes!=INVALID_FILE_ATTRIBUTES&&(attributes&FILE_ATTRIBUTE_DIRECTORY)&&
        !(attributes&FILE_ATTRIBUTE_REPARSE_POINT);
}
using lume::text::Wide;
using lume::text::Utf8;
std::string Kind(lume::wallpaper::MediaKind value) {
    return value==lume::wallpaper::MediaKind::Video?"video":"image";
}
std::string ChooseMedia(HWND owner) {
    IFileOpenDialog* dialog=nullptr;
    if(FAILED(CoCreateInstance(CLSID_FileOpenDialog,nullptr,CLSCTX_INPROC_SERVER,IID_PPV_ARGS(&dialog))))return {};
    const COMDLG_FILTERSPEC filters[]={
        {L"壁纸视频和图片",L"*.mp4;*.webm;*.mkv;*.mov;*.avi;*.jpg;*.jpeg;*.png;*.webp;*.bmp"}
    };
    dialog->SetOptions(FOS_FILEMUSTEXIST|FOS_PATHMUSTEXIST|FOS_FORCEFILESYSTEM|FOS_DONTADDTORECENT);
    dialog->SetFileTypes(1,filters);dialog->SetTitle(L"导入本地壁纸");
    std::string result;
    if(SUCCEEDED(dialog->Show(owner))) {
        IShellItem* item=nullptr;
        if(SUCCEEDED(dialog->GetResult(&item))) {
            PWSTR path=nullptr;
            if(SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH,&path))){result=Utf8(path);CoTaskMemFree(path);}
            item->Release();
        }
    }
    dialog->Release();return result;
}
}
namespace {
struct DisplayWindowSnapshot {
    DWORD shellPid=0;
    std::vector<detail::WallpaperCoverageWindow> windows;
    bool desktopForeground=false;
};
DisplayWindowSnapshot ReadDisplayWindowSnapshot(const RECT& display) {
    DisplayWindowSnapshot result;
    const auto shell=GetShellWindow();
    if(shell)GetWindowThreadProcessId(shell,&result.shellPid);
    struct Context {DWORD shellPid;RECT display;std::vector<detail::WallpaperCoverageWindow>* windows;};
    Context context{result.shellPid,display,&result.windows};
    EnumWindows([](HWND window,LPARAM data)->BOOL {
        auto& context=*reinterpret_cast<Context*>(data);
        if(!IsWindowVisible(window)||IsIconic(window))return TRUE;
        DWORD pid=0;GetWindowThreadProcessId(window,&pid);
        if(pid==GetCurrentProcessId())return TRUE;
        wchar_t name[128]{};GetClassNameW(window,name,128);
        const bool desktop=pid==context.shellPid&&(wcscmp(name,L"Progman")==0||wcscmp(name,L"WorkerW")==0);
        if(wcscmp(name,L"Shell_TrayWnd")==0||wcscmp(name,L"Shell_SecondaryTrayWnd")==0)return TRUE;
        const auto style=GetWindowLongPtrW(window,GWL_EXSTYLE);
        if(!desktop&&((style&(WS_EX_TOOLWINDOW|WS_EX_TRANSPARENT))||
            (GetWindow(window,GW_OWNER)&&!(style&WS_EX_APPWINDOW))))return TRUE;
        DWORD cloaked=0;DwmGetWindowAttribute(window,DWMWA_CLOAKED,&cloaked,sizeof(cloaked));if(cloaked)return TRUE;
        RECT bounds{};if(!GetWindowRect(window,&bounds))return TRUE;
        // Query process identity only for windows that can cover this display.
        // Taskbar thumbnails, Start and search are transparent shell surfaces,
        // so they must not pause/recreate a video playing behind them.
        const auto& screen=context.display;
        const bool covers=bounds.left<=screen.left+2&&bounds.top<=screen.top+2&&
            bounds.right>=screen.right-2&&bounds.bottom>=screen.bottom-2;
        const bool overlay=!desktop&&covers&&platform::windows::shell_surface::ShellSurface(window);
        context.windows->push_back({bounds,desktop,overlay,IsZoomed(window)!=FALSE});
        return TRUE;
    },reinterpret_cast<LPARAM>(&context));
    // The Explorer desktop in front means the user has explicitly returned to
    // it, even when a borderless game leaves its WS_VISIBLE flag set behind it.
    const auto foreground=GetAncestor(GetForegroundWindow(),GA_ROOT);
    if(foreground) {
        DWORD pid=0;GetWindowThreadProcessId(foreground,&pid);
        wchar_t name[128]{};GetClassNameW(foreground,name,128);
        RECT bounds{};
        result.desktopForeground=pid==result.shellPid&&(wcscmp(name,L"Progman")==0||wcscmp(name,L"WorkerW")==0)&&
            GetWindowRect(foreground,&bounds)&&bounds.left<=display.left+2&&bounds.top<=display.top+2&&
            bounds.right>=display.right-2&&bounds.bottom>=display.bottom-2;
    }
    return result;
}
bool FullscreenBounds(const RECT& window,const RECT& display) {
    return window.left<=display.left+2&&window.top<=display.top+2&&
        window.right>=display.right-2&&window.bottom>=display.bottom-2;
}
bool IntersectsDisplay(const RECT& window,const RECT& display) {
    RECT intersection{};
    return IntersectRect(&intersection,&window,&display)!=FALSE;
}
}
bool detail::WallpaperDisplayCoveredNative(const RECT& display) {
    const auto snapshot=ReadDisplayWindowSnapshot(display);
    return WallpaperDisplayCovered(display,snapshot.windows,snapshot.desktopForeground);
}
bool detail::WallpaperDisplayGridCoveredNative(const RECT& display) {
    const auto snapshot=ReadDisplayWindowSnapshot(display);
    return WallpaperDisplayGridCovered(display,snapshot.windows,snapshot.desktopForeground);
}
bool detail::WallpaperFullscreenWindowNative(const RECT& display,bool foregroundOnly) {
    const auto snapshot=ReadDisplayWindowSnapshot(display);
    if(snapshot.desktopForeground)return false;
    if(foregroundOnly) {
        const HWND active=GetForegroundWindow();
        HWND window=active?GetAncestor(active,GA_ROOTOWNER):nullptr;
        if(!window)window=active;
        if(!window||!WallpaperExternalApplicationForegroundNative(active))return false;
        RECT bounds{};
        return GetWindowRect(window,&bounds)&&IntersectsDisplay(bounds,display)&&
            (IsZoomed(window)||FullscreenBounds(bounds,display));
    }
    for(const auto& window:snapshot.windows) {
        if(window.desktop||window.shellOverlay||!IntersectsDisplay(window.bounds,display))continue;
        if(window.maximized||FullscreenBounds(window.bounds,display))return true;
    }
    return false;
}
bool detail::WallpaperExternalApplicationForegroundNative(HWND active) {
    HWND window=active?GetAncestor(active,GA_ROOTOWNER):nullptr;
    if(!window)window=active;
    if(!window||!IsWindowVisible(window)||IsIconic(window))return false;
    DWORD pid=0,shellPid=0;
    GetWindowThreadProcessId(window,&pid);
    GetWindowThreadProcessId(GetShellWindow(),&shellPid);
    if(!pid||pid==GetCurrentProcessId())return false;
    wchar_t name[128]{};GetClassNameW(window,name,128);
    const bool shellSurface=(shellPid==pid&&(!wcscmp(name,L"Progman")||!wcscmp(name,L"WorkerW")))||
        !wcscmp(name,L"Shell_TrayWnd")||!wcscmp(name,L"Shell_SecondaryTrayWnd")||
        platform::windows::shell_surface::ShellSurface(window);
    const auto exStyle=GetWindowLongPtrW(window,GWL_EXSTYLE);
    return detail::WallpaperForegroundApplicationEligible(IsWindowVisible(window)!=FALSE,IsIconic(window)!=FALSE,
        pid==GetCurrentProcessId(),shellSurface,static_cast<DWORD>(exStyle));
}
bool detail::WallpaperForegroundApplicationEligible(bool visible,bool iconic,bool sameProcess,bool shellSurface,DWORD exStyle) {
    return visible&&!iconic&&!sameProcess&&!shellSurface&&!(exStyle&(WS_EX_TOOLWINDOW|WS_EX_LAYERED|WS_EX_TRANSPARENT));
}
struct WallpaperSession::Impl {
    HINSTANCE instance;WallpaperSessionOptions options;Notify notify;
    HWND window=nullptr;HANDLE wake=nullptr,actorFinished=nullptr;
    HPOWERNOTIFY power=nullptr,energySaverPower=nullptr;
    std::thread actor,network,catalogWorker;
    std::atomic<bool> stopping{false},cancel{false},work{false},locked{false},suspended{false},displayOff{false},
        energySaver{false},unlockedPending{false},rejected{false};
    std::atomic<bool> cancelCatalog{false};
    std::atomic<std::uint64_t> resumeGeneration{0};
    std::atomic<std::uint64_t> gpuRefreshGeneration{0};
    std::atomic<bool> initializing{false};
    std::atomic<unsigned> pendingCommands{0};
    std::atomic<std::uint64_t> operationCancellation{0};
    mutable std::mutex queueMutex,snapshotMutex;
    struct Job {std::uint64_t sequence;std::function<void()> run;};
    std::deque<Job> jobs,completions;
    struct PerformanceRequest {
        std::mutex mutex;
        std::condition_variable ready;
        enum class Status {Queued,Running,Done};
        Status status=Status::Queued;
        bool result=false;
        const PerformanceSettings settings;
        const std::chrono::steady_clock::time_point deadline=
            std::chrono::steady_clock::now()+std::chrono::seconds(2);
        explicit PerformanceRequest(PerformanceSettings settings):settings(std::move(settings)){}
        void CancelPending() {
            std::lock_guard<std::mutex> lock(mutex);
            if(status==Status::Queued){status=Status::Done;ready.notify_all();}
        }
    };
    std::vector<std::shared_ptr<PerformanceRequest>> performanceRequests;
    PerformanceSettings performanceSettings;
    bool acceptingPerformance=false,performanceConfirmed=false;
    std::uint64_t nextJob=0;
    std::atomic<std::uint64_t> downloadGeneration{0};
    Json snapshot=Json::object(),pendingSnapshot=Json::object();
    Json latestProgress;
    bool notifyPending=false,fullNotification=false;
    std::unique_ptr<MpvProcessController> controller;
    // The music page mirrors the running wallpaper by playing this very lease,
    // so the lease server has to answer CORS for the app origin (a crossOrigin
    // media element refuses a stream without it).
    WallpaperMediaServer media{"https://lume.local"};
    LocalSettingsFileStore files;
    lume::wallpaper::PlaybackPreferencesStore preferencesStore{files};
    lume::wallpaper::PlaybackPreferences preferences;
    lume::wallpaper::Library library;
    lume::wallpaper::CatalogCache catalogCache;
    std::vector<lume::wallpaper::CatalogItem> catalog;
    std::vector<MpvDisplay> displays;
    std::map<std::uint64_t,std::string> errors;
    std::map<std::uint64_t,unsigned> retries;
    std::map<std::uint64_t,ULONGLONG> retryAfter;
    std::map<std::uint64_t,ULONGLONG> healthySince;
    std::map<std::uint64_t,ULONGLONG> systemPausedSince;
    std::map<std::uint64_t,ULONGLONG> lastPlayerRebuildAt;
    std::map<std::uint64_t,std::uint64_t> lastPlayerGpuGeneration;
    std::set<std::uint64_t> pendingGpuRefresh;
    std::set<std::uint64_t> parked;
    std::set<std::uint64_t> lockSuppressed;
    std::uint64_t observedResumeGeneration=0;
    // Right after sign-in Lume can start before Explorer has a desktop to
    // attach to. Until this tick that case is retried every DesktopRetryMs and
    // does not count as one of the three retries for a failing player.
    ULONGLONG desktopWaitUntil=0;
    static constexpr ULONGLONG DesktopRetryMs=500,DesktopWaitMs=60000;
    static constexpr ULONGLONG RecoveryRetryMs=5000,RecoveryCooldownMs=30000,RecoveryHealthyMs=60000,ParkAfterMs=30000,
        ResumeCoalesceMs=3000;
    static constexpr std::uint64_t MpvSoftMemoryLimit=1024ull<<20,MpvHardMemoryLimit=2048ull<<20;
    static constexpr ULONGLONG HeartbeatMs=10*60*1000;
    ULONGLONG lastHeartbeat=0;
    std::unique_ptr<WallpaperResourceMonitor> resourceMonitor;
    Json frames;
    bool framesLoaded=false,framesDirty=false;
    ULONGLONG frameSweepAt=0;
    std::map<std::uint64_t,std::uint64_t> lastPrivate;
    HWND foregroundCacheWindow=nullptr;
    DWORD foregroundCachePid=0;
    bool foregroundCacheIsApplication=false;
    ULONGLONG foregroundCacheAt=0;
    // Foreground observations renew this lease. A missed exit or a stalled
    // shell UI cannot leave playback parked indefinitely. The wallpaper actor
    // independently continues its normal per-display coverage checks.
    static constexpr ULONGLONG GameLeaseMs=8000;
    std::atomic<ULONGLONG> gameIdleUntil{0};
    // Latest reading pushed from the weather worker. Poll() is the only place
    // that touches playback state, so these stay plain atomics.
    std::atomic<int> weatherCode{-1};
    std::atomic<bool> weatherDay{true};
    std::atomic<bool> weatherPending{false};
    bool GameIdle() const {return GetTickCount64()<gameIdleUntil.load();}
    bool ForegroundApplicationActive(const MpvDisplay* display=nullptr) {
        if(options.verification){
            if(!options.verificationParent)return false;
            if(display&&options.verificationForegroundApplicationOnDisplay)
                return options.verificationForegroundApplicationOnDisplay(display->id);
            return options.verificationForegroundApplication&&options.verificationForegroundApplication();
        }
        const HWND active=GetForegroundWindow();
        HWND foregroundWindow=active?GetAncestor(active,GA_ROOTOWNER):nullptr;
        if(!foregroundWindow)foregroundWindow=active;
        DWORD pid=0;if(foregroundWindow)GetWindowThreadProcessId(foregroundWindow,&pid);
        const auto now=GetTickCount64();
        const bool cached=foregroundWindow==foregroundCacheWindow&&pid==foregroundCachePid&&now-foregroundCacheAt<1000;
        if(!cached){
            foregroundCacheWindow=foregroundWindow;foregroundCachePid=pid;foregroundCacheAt=now;
            foregroundCacheIsApplication=detail::WallpaperExternalApplicationForegroundNative(active);
        }
        if(!foregroundCacheIsApplication)return false;
        if(!display)return true;
        RECT bounds{};
        return GetWindowRect(foregroundWindow,&bounds)&&
            detail::WallpaperForegroundWindowIntersectsDisplay(bounds,display->bounds);
    }

    bool Inactive()const{return locked.load()||suspended.load()||displayOff.load();}
    ULONGLONG Interval(ULONGLONG normal)const{
        if(options.verification&&options.verificationParent&&options.verificationRecoveryMilliseconds)
            return std::max<ULONGLONG>(1,normal*std::max(100u,options.verificationRecoveryMilliseconds)/RecoveryCooldownMs);
        return normal;
    }
    bool GridCovered(const MpvDisplay& display)const{
        if(options.verification)return options.verificationParent&&options.verificationFullscreen?
            options.verificationFullscreen(display.id):false;
        return detail::WallpaperDisplayGridCoveredNative(display.bounds);
    }
    bool FullscreenApplication(const MpvDisplay& display,bool foregroundOnly)const{
        if(options.verification)return options.verificationParent&&options.verificationFullscreen?
            options.verificationFullscreen(display.id):false;
        return detail::WallpaperFullscreenWindowNative(display.bounds,foregroundOnly);
    }
    bool OnBatteryPower()const{
        if(options.verification)return false;
        SYSTEM_POWER_STATUS status{};
        return GetSystemPowerStatus(&status)&&status.ACLineStatus==0;
    }
    bool PowerSaverActive()const{
        if(options.verification)return false;
        SYSTEM_POWER_STATUS status{};
        return energySaver.load()||(GetSystemPowerStatus(&status)&&status.SystemStatusFlag!=0);
    }
    bool RemoteDesktopActive()const{
        return !options.verification&&GetSystemMetrics(SM_REMOTESESSION)!=0;
    }
    bool PolicyPauseForDisplay(const MpvDisplay& display){
        bool fullscreen=false;
        if(performanceSettings.fullscreenBehavior=="pause") {
            if(performanceSettings.algorithm=="foreground")fullscreen=FullscreenApplication(display,true);
            else if(performanceSettings.algorithm=="all")fullscreen=FullscreenApplication(display,false);
            else if(performanceSettings.algorithm=="grid")fullscreen=GridCovered(display);
        }
        const bool focus=performanceSettings.focusBehavior=="pause"&&ForegroundApplicationActive(&display);
        return fullscreen||focus;
    }
    bool ShouldPause(const MpvDisplay& display){
        if(GameIdle())return true;
        if(lockSuppressed.count(display.id)||Inactive()||
            (performanceSettings.batteryBehavior=="pause"&&OnBatteryPower())||
            (performanceSettings.powerSaverBehavior=="pause"&&PowerSaverActive())||
            (performanceSettings.remoteDesktopBehavior=="pause"&&RemoteDesktopActive()))return true;
        if(performanceSettings.displayPausePolicy!="all")return PolicyPauseForDisplay(display);
        for(const auto& candidate:displays)
            if(PolicyPauseForDisplay(candidate))return true;
        return false;
    }
    void ResetRecovery(std::uint64_t id,ULONGLONG now){
        retries[id]=0;retryAfter[id]=now;healthySince.erase(id);
    }
    void RecoveryAttempt(std::uint64_t id,ULONGLONG now){
        auto& count=retries[id];if(count<3)++count;
        retryAfter[id]=now+Interval(count>=3?RecoveryCooldownMs:RecoveryRetryMs);
        healthySince.erase(id);
    }
    bool WaitingForDesktop()const{
        if(GetTickCount64()>=desktopWaitUntil)return false;
        for(const auto& [id,failure]:errors)if(failure=="MPV_DESKTOP_NOT_READY")return true;
        return false;
    }
    std::set<std::uint64_t> automaticPause;
    std::map<std::string,std::string> mediaUrls;
    std::vector<std::uint64_t> pendingApplyTargets;
    struct DownloadRequest {
        std::string id;
        std::vector<std::uint64_t> applyTargets;
        std::uint64_t cancellation;
    };
    std::deque<DownloadRequest> downloadQueue;
    std::string previewId,loadStatus="fresh",error,catalogStatus="idle",catalogError;
    Json download={{"id",""},{"status","idle"},{"received",0},{"total",0},{"error",""}};
    bool writable=true,networkBusy=false,playerAvailable=false,catalogDirty=true,libraryDirty=true;
    bool imageCatalogKnown=false,videoCatalogKnown=false;
    std::vector<std::pair<std::string,std::string>> pendingDownloadRecords;
    struct Admission {
        lume::wallpaper::CatalogItem item;
        std::string source;
        std::uint64_t generation;
        std::uint64_t cancellation;
    };
    std::vector<Admission> pendingAdmissions;
    std::shared_ptr<bool> admissionAlive = std::make_shared<bool>(true); // UI-thread gate.
    std::uint64_t revision=0;
    Impl(HINSTANCE instance,WallpaperSessionOptions options,Notify notify)
        :instance(instance),options(std::move(options)),notify(std::move(notify)),
        performanceSettings(this->options.performanceSettings),
        library(this->options.root),catalogCache(this->options.root){}
    std::string SettingsPath()const{return (fs::u8path(options.root)/"preferences.json").u8string();}
    void MigrateLegacyDisplayPreferences() {
        auto next = preferences;
        std::set<std::uint64_t> occupied;
        for (const auto& pref : next.displays) {
            if (std::any_of(displays.begin(), displays.end(), [&](const auto& display) {
                    return display.id == pref.display;
                })) occupied.insert(pref.display);
        }

        bool changed = false;
        for (auto& pref : next.displays) {
            if (occupied.count(pref.display)) continue;
            const MpvDisplay* match = nullptr;
            bool ambiguous = false;
            for (const auto& display : displays) {
                if (display.legacyId != pref.display) continue;
                if (match) {
                    ambiguous = true;
                    break;
                }
                match = &display;
            }
            if (!match || ambiguous || occupied.count(match->id)) continue;
            pref.display = match->id;
            occupied.insert(match->id);
            changed = true;
        }
        if (!changed) return;

        preferences = std::move(next);
        if (!writable || !preferencesStore.Save(SettingsPath(), preferences)) {
            error = "WALLPAPER_SAVE_FAILED";
            return;
        }
        loadStatus = "loaded";
    }
    static LRESULT CALLBACK WindowProc(HWND window,UINT message,WPARAM w,LPARAM l) {
        auto self=reinterpret_cast<Impl*>(GetWindowLongPtrW(window,GWLP_USERDATA));
        if(message==WM_NCCREATE) {
            self=static_cast<Impl*>(reinterpret_cast<CREATESTRUCTW*>(l)->lpCreateParams);
            SetWindowLongPtrW(window,GWLP_USERDATA,reinterpret_cast<LONG_PTR>(self));
        }
        if(!self)return DefWindowProcW(window,message,w,l);
        if(message==NotifyMessage) {
            std::wstring update;
            std::vector<std::pair<std::string,std::string>> records;
            std::vector<Admission> admissions;
            {
                std::lock_guard<std::mutex> lock(self->snapshotMutex);
                update=self->fullNotification?Wide(self->pendingSnapshot.dump()):Wide(Json{{"version",1},{"type","wallpaper-progress"},
                    {"download",self->latestProgress}}.dump());
                self->pendingSnapshot=Json::object();
                self->notifyPending=false;self->fullNotification=false;
                records.swap(self->pendingDownloadRecords);
                admissions.swap(self->pendingAdmissions);
            }
            if(!self->stopping&&self->options.downloadCompleted)for(auto& record:records) {
                try {self->options.downloadCompleted(std::move(record.first),std::move(record.second));}
                catch (...) {}
            }
            if (!self->stopping) for (auto& request : admissions) {
                if(request.generation!=self->downloadGeneration)continue;
                const auto alive = self->admissionAlive;
                auto id = request.item.id;
                auto completed = [self, alive, item=std::move(request.item), generation=request.generation,
                                  cancellation=request.cancellation](std::string failure) {
                    if (!*alive) return;
                    self->Complete([self, item, generation, cancellation, failure=std::move(failure)] {
                        if (generation!=self->downloadGeneration) return;
                        const bool cancelled=self->cancel||cancellation!=self->operationCancellation;
                        if (cancelled||!failure.empty()) {
                            self->networkBusy=false;
                            self->pendingApplyTargets.clear();
                            self->download["status"]=cancelled||failure=="WALLPAPER_CANCELLED" ? "cancelled" : "failed";
                            self->download["error"]=cancelled ? "WALLPAPER_CANCELLED" : failure;
                            self->PublishDownloadFinished();
                            return;
                        }
                        self->StartDownload(item,generation);
                    });
                };
                if(request.cancellation!=self->operationCancellation)completed("WALLPAPER_CANCELLED");
                else self->options.authorizeDownload(std::move(id),std::move(request.source),std::move(completed));
            }
            if(!self->stopping&&self->notify)self->notify(update);
            return 0;
        }
        if(message==WM_WTSSESSION_CHANGE) {
            if(w==WTS_SESSION_LOCK)self->locked=true;
            if(w==WTS_SESSION_UNLOCK){
                const bool wasInactive=self->Inactive();
                self->locked=false;self->suspended=false;self->displayOff=false;
                self->unlockedPending=true;
                if(wasInactive)++self->gpuRefreshGeneration;
                ++self->resumeGeneration;
            }
            SetEvent(self->wake);return 0;
        }
        if(message==WM_POWERBROADCAST) {
            if(w==PBT_APMSUSPEND)self->suspended=true;
            if(w==PBT_APMRESUMEAUTOMATIC||w==PBT_APMRESUMESUSPEND){
                const bool wasSuspended=self->suspended.exchange(false);
                const bool wasDisplayOff=w==PBT_APMRESUMESUSPEND&&self->displayOff.exchange(false);
                if(wasSuspended||wasDisplayOff)++self->gpuRefreshGeneration;
                ++self->resumeGeneration;
            }
            if(w==PBT_POWERSETTINGCHANGE&&l) {
                const auto setting=reinterpret_cast<POWERBROADCAST_SETTING*>(l);
                if(setting->DataLength==sizeof(DWORD)&&IsEqualGUID(setting->PowerSetting,GUID_CONSOLE_DISPLAY_STATE)){
                    const bool off=*reinterpret_cast<const DWORD*>(setting->Data)==0;
                    if(self->displayOff.exchange(off)&&!off){++self->gpuRefreshGeneration;++self->resumeGeneration;}
                }else if(setting->DataLength==sizeof(DWORD)&&
                         IsEqualGUID(setting->PowerSetting,GUID_POWER_SAVING_STATUS)){
                    self->energySaver=*reinterpret_cast<const DWORD*>(setting->Data)!=0;
                }
            }
            SetEvent(self->wake);return TRUE;
        }
        if(message==WM_DISPLAYCHANGE){++self->gpuRefreshGeneration;++self->resumeGeneration;SetEvent(self->wake);return 0;}
        return DefWindowProcW(window,message,w,l);
    }
    bool Enqueue(std::function<void()> job) {
        std::lock_guard<std::mutex> lock(queueMutex);
        if(stopping||!wake)return false;
        if(jobs.size()>=64){rejected=true;SetEvent(wake);return false;}
        jobs.push_back({++nextJob,std::move(job)});++pendingCommands;SetEvent(wake);return true;
    }
    void CancelPerformanceRequests() {
        // queueMutex also serializes admission with Restore/Shutdown.
        acceptingPerformance=false;
        for(const auto& request:performanceRequests)request->CancelPending();
    }
    void ConfirmUnchangedPerformanceRequests() {
        // queueMutex is held. Only the actor confirms a policy; startup file
        // I/O and first frames need not finish to acknowledge that same policy.
        if(stopping||!performanceConfirmed)return;
        for(const auto& request:performanceRequests) {
            std::lock_guard<std::mutex> lock(request->mutex);
            if(request->status==PerformanceRequest::Status::Done)continue;
            if(request->status!=PerformanceRequest::Status::Queued)break;
            if(std::chrono::steady_clock::now()<request->deadline) {
                // A later no-op cannot overtake an earlier actual mode change.
                if(request->settings!=performanceSettings)break;
                request->result=true;
            }
            request->status=PerformanceRequest::Status::Done;
            request->ready.notify_all();
        }
    }
    bool SetPerformanceSettings(const PerformanceSettings& settings) {
        if(!application_settings::IsValidPerformanceSettings(settings))return false;
        auto request=std::make_shared<PerformanceRequest>(settings);
        {
            std::lock_guard<std::mutex> lock(queueMutex);
            if(stopping||!acceptingPerformance)return false;
            if(performanceConfirmed&&performanceSettings==settings&&
                std::all_of(performanceRequests.begin(),performanceRequests.end(),[](const auto& pending) {
                    std::lock_guard<std::mutex> lock(pending->mutex);
                    return pending->status==PerformanceRequest::Status::Done;
                }))return true;
            if(jobs.size()>=64)return false;
            jobs.push_back({++nextJob,[this,request,settings] {
                {
                    std::lock_guard<std::mutex> lock(request->mutex);
                    if(request->status!=PerformanceRequest::Status::Queued)return;
                    if(stopping||std::chrono::steady_clock::now()>=request->deadline) {
                        request->status=PerformanceRequest::Status::Done;request->ready.notify_all();return;
                    }
                    request->status=PerformanceRequest::Status::Running;
                    request->ready.notify_all();
                }
                {
                    std::lock_guard<std::mutex> queueLock(queueMutex);
                    performanceSettings=settings;
                    performanceConfirmed=true;
                    {
                        std::lock_guard<std::mutex> lock(request->mutex);
                        request->result=true;request->status=PerformanceRequest::Status::Done;
                    }
                    ConfirmUnchangedPerformanceRequests();
                }
                Poll();
                request->ready.notify_all();
            }});
            performanceRequests.push_back(request);
            ++pendingCommands;SetEvent(wake);
        }
        bool result=false;
        {
            std::unique_lock<std::mutex> lock(request->mutex);
            request->ready.wait_until(lock,request->deadline,[&]{
            return request->status!=PerformanceRequest::Status::Queued;
            });
        if(request->status==PerformanceRequest::Status::Queued)
            request->status=PerformanceRequest::Status::Done;
            // Once claimed by the actor, only its bounded transaction may
            // decide the result. A caller timeout cannot race a late commit.
            request->ready.wait(lock,[&]{return request->status==PerformanceRequest::Status::Done;});
            result=request->result;
        }
        {
            std::lock_guard<std::mutex> lock(queueMutex);
            performanceRequests.erase(std::remove(performanceRequests.begin(),performanceRequests.end(),request),
                performanceRequests.end());
        }
        return result;
    }
    bool SetBalancedMode(bool enabled) {
        auto settings=performanceSettings;
        settings.fullscreenBehavior=enabled?"pause":"ignore";
        return SetPerformanceSettings(settings);
    }
    void Complete(std::function<void()> job) {
        std::lock_guard<std::mutex> lock(queueMutex);
        if(stopping||!wake)return;
        // Worker completions have a separate queue so page commands cannot
        // prevent the catalog and media workers from retiring.
        completions.push_back({++nextJob,std::move(job)});++pendingCommands;SetEvent(wake);
    }
    std::wstring Snapshot()const {
        std::lock_guard<std::mutex> lock(snapshotMutex);
        return snapshot.empty()?std::wstring{}:Wide(snapshot.dump());
    }
    bool NotificationPending()const {
        std::lock_guard<std::mutex> lock(snapshotMutex);
        return notifyPending;
    }
    void PublishProgress() {
        bool post=false;
        {
            std::lock_guard<std::mutex> lock(snapshotMutex);
            latestProgress=download;
            snapshot["download"]=download;
            if(fullNotification)pendingSnapshot["download"]=download;
            if(!notifyPending){notifyPending=true;post=true;}
        }
        if(post&&window&&!stopping)PostMessageW(window,NotifyMessage,0,0);
    }
    std::string Url(const lume::wallpaper::LibraryEntry& entry)const {
        const auto found=mediaUrls.find(entry.item.id);
        if(found!=mediaUrls.end())return found->second;
        if(!entry.protectedMedia)return "https://lume-wallpaper.local/"+fs::u8path(entry.localPath).filename().u8string();
        return {};
    }
    lume::wallpaper::LibraryResult ResolveProtected(const lume::wallpaper::LibraryEntry& entry) {
        if(const auto it=mediaUrls.find(entry.item.id);it!=mediaUrls.end())return {true,entry.item.id,it->second,{}};
        std::string failure;
        auto reader=net::EncryptedMediaReader::Open(options.root,entry.localPath,failure);
        if(!reader)return {false,entry.item.id,{},failure};
        WallpaperMediaSource source;source.bytes=reader->Size();
        source.extension=lume::wallpaper::MediaExtension(entry.item);
        if(!source.extension.empty()&&source.extension.front()=='.')source.extension.erase(0,1);
        if(source.extension=="jpg"||source.extension=="jpeg")source.contentType="image/jpeg";
        else if(source.extension=="png")source.contentType="image/png";
        else if(source.extension=="webp")source.contentType="image/webp";
        else if(source.extension=="bmp")source.contentType="image/bmp";
        else if(source.extension=="webm")source.contentType="video/webm";
        else if(source.extension=="mkv")source.contentType="video/x-matroska";
        else source.contentType="video/mp4";
        source.read=[reader](std::uint64_t offset,char* buffer,std::size_t capacity,std::size_t& read){
            return reader->Read(offset,buffer,capacity,read);
        };
        net::StaticImageSource staticSource{source.bytes,source.read};
        auto url=media.Register(entry.item.id,std::move(source));
        if(url.empty())return {false,entry.item.id,{},"WALLPAPER_MEDIA_SERVER"};
        if(entry.item.kind==lume::wallpaper::MediaKind::Image) {
            const auto slash=url.rfind('/');
            const auto prefix=slash==std::string::npos?std::string{}:url.substr(0,slash+1);
            if(!controller->AllowMediaUrlPrefix(prefix)||
                !controller->AllowStaticImageSource(url,std::move(staticSource))) {
                controller->RevokeMediaUrlPrefix(prefix);media.Remove(entry.item.id);
                return {false,entry.item.id,{},"WALLPAPER_MEDIA_CAPABILITY"};
            }
        }
        mediaUrls[entry.item.id]=url;catalogDirty=true;libraryDirty=true;
        return {true,entry.item.id,url,{}};
    }
    void ReleaseMedia() {
        std::set<std::string> retained;
        if(!previewId.empty())retained.insert(previewId);
        for(const auto& pref:preferences.displays)if(controller->IsRunning(pref.display))retained.insert(pref.wallpaperId);
        for(auto it=mediaUrls.begin();it!=mediaUrls.end();) {
            if(!retained.count(it->first)){
                const auto slash=it->second.rfind('/');
                if(slash!=std::string::npos)controller->RevokeMediaUrlPrefix(it->second.substr(0,slash+1));
                media.Remove(it->first);it=mediaUrls.erase(it);catalogDirty=true;libraryDirty=true;
            }
            else ++it;
        }
    }
    void Publish(bool complete=false) {
        UpdateResourceMonitor();
        if(complete){catalogDirty=true;libraryDirty=true;}
        Json items=Json::array(),local=Json::array(),screens=Json::array();
        std::map<std::string,const lume::wallpaper::LibraryEntry*> storedById;
        if(catalogDirty)for(const auto& entry:library.Items())storedById.emplace(entry.item.id,&entry);
        if(catalogDirty)for(const auto& item:catalog) {
            const auto found=storedById.find(item.id);
            const auto* stored=found==storedById.end()?nullptr:found->second;
            // A video not downloaded yet previews from its short clip when the
            // catalog has one; the page only shows this URL, never downloads it.
            const auto& remote=item.previewUrl.empty()?item.mediaUrl:item.previewUrl;
            Json record={{"id",item.id},{"title",item.title},{"kind",Kind(item.kind)},{"thumbnail",item.thumbnailUrl},
                {"url",stored?Url(*stored):remote},{"width",item.width},{"height",item.height},{"bytes",item.sizeBytes},
                {"libraryId",stored?item.id:""}};
            if(!item.heroThumbnailUrl.empty())record["heroThumbnail"]=item.heroThumbnailUrl;
            if(item.homeOrder)record["homeOrder"]=*item.homeOrder;
            items.push_back(std::move(record));
        }
        if(libraryDirty)for(const auto& entry:library.Items()) {
            std::error_code ec;
            Json record={{"id",entry.item.id},{"title",entry.item.title},{"kind",Kind(entry.item.kind)},
                {"thumbnail",entry.item.thumbnailUrl},{"url",Url(entry)},{"bytes",entry.item.sizeBytes},
                {"official",!entry.imported},{"width",entry.item.width},{"height",entry.item.height},
                {"missing",!fs::is_regular_file(fs::u8path(entry.localPath),ec)}};
            if(!entry.item.heroThumbnailUrl.empty())record["heroThumbnail"]=entry.item.heroThumbnailUrl;
            if(entry.item.homeOrder)record["homeOrder"]=*entry.item.homeOrder;
            local.push_back(std::move(record));
        }
        for(const auto& display:displays) {
            const auto pref=std::find_if(preferences.displays.begin(),preferences.displays.end(),[&](const auto& p){return p.display==display.id;});
            const bool has=pref!=preferences.displays.end(),running=controller&&controller->IsRunning(display.id);
            const bool paused=has&&(pref->paused||automaticPause.count(display.id));
            screens.push_back({{"id",std::to_string(display.id)},{"name",Utf8(display.name)},
                {"width",display.bounds.right-display.bounds.left},{"height",display.bounds.bottom-display.bounds.top},
                {"primary",display.primary},{"wallpaperId",has?pref->wallpaperId:""},
                {"state",!errors[display.id].empty()?"failed":running?(paused?"paused":"playing"):"stopped"},
                {"autoPaused",automaticPause.count(display.id)!=0},{"fit",!has||pref->cover?"cover":"contain"},
                {"volume",has?pref->volume:0},{"error",errors[display.id]}});
        }
        // A temporarily disconnected or cooling-down display still needs the
        // actor to recover it later, even when no player process exists.
        const bool recoveryPending=!preferences.displays.empty();
        work=networkBusy||!downloadQueue.empty()||catalogStatus=="loading"||recoveryPending||
            (controller&&!controller->ActiveDisplays().empty());
        auto queued=Json::array();
        for(const auto& request:downloadQueue)queued.push_back(request.id);
        Json update={{"version",1},{"type","wallpaper-state"},{"revision",++revision},
            {"status",networkBusy?"busy":"idle"},{"error",error},{"loadStatus",loadStatus},
            {"playerAvailable",playerAvailable},{"catalogStatus",catalogStatus},{"catalogError",catalogError},
            {"displays",std::move(screens)},{"download",download},{"downloadQueue",std::move(queued)},
            {"pauseFullscreen",preferences.pauseFullscreen},{"weatherFollow",preferences.weatherFollow},
            {"weatherDefault",preferences.weatherDefault}};
        if(catalogDirty){update["catalog"]=std::move(items);catalogDirty=false;}
        if(libraryDirty){update["library"]=std::move(local);libraryDirty=false;}
        if(complete||!snapshot.contains("likedIds"))update["likedIds"]=Json::array();
        bool post=false;
        {
            std::lock_guard<std::mutex> lock(snapshotMutex);
            // Keep a complete snapshot for reopening the page, but only send
            // changed collections across WebView's JSON boundary.
            snapshot.update(update);
            if(notifyPending&&fullNotification)pendingSnapshot.update(update);
            else pendingSnapshot=update;
            latestProgress=download;
            fullNotification=true;if(!notifyPending){notifyPending=true;post=true;}
        }
        if(post&&window&&!stopping)PostMessageW(window,NotifyMessage,0,0);
    }
    bool StartPlayback(const lume::wallpaper::PlaybackPreference& pref,bool updateStill=true) {
        const bool started=StartPlaybackOnce(pref);
        if(started&&updateStill)ApplySignInStill(pref);
        diag::Log("wallpaper",started?"display "+std::to_string(pref.display)+" playing "+pref.wallpaperId:
            "display "+std::to_string(pref.display)+" failed to play "+pref.wallpaperId+": "+errors[pref.display]);
        return started;
    }
    bool StartPlaybackOnce(const lume::wallpaper::PlaybackPreference& pref) {
        const auto entry=library.Find(pref.wallpaperId);
        if(!entry){errors[pref.display]="WALLPAPER_LIBRARY_NOT_FOUND";return false;}
        if(!playerAvailable&&entry->item.kind==lume::wallpaper::MediaKind::Video) {
            errors[pref.display]="WALLPAPER_PLAYER_MISSING";return false;
        }
        if(options.verification&&!options.verificationParent){errors[pref.display]="WALLPAPER_SYSTEM_EFFECTS_DISABLED";return false;}
        auto resolved=library.ResolvePlayablePath(pref.wallpaperId);
        if(!resolved.ok){errors[pref.display]=resolved.error;return false;}
        if(resolved.path.find("http://127.0.0.1:")==0) {
            const auto slash=resolved.path.rfind('/');
            if(slash==std::string::npos||!controller->AllowMediaUrlPrefix(resolved.path.substr(0,slash+1))) {
                errors[pref.display]="WALLPAPER_MEDIA_CAPABILITY";return false;
            }
        }
        const auto monitor=std::find_if(displays.begin(),displays.end(),[&](const auto& d){return d.id==pref.display;});
        const bool autoPause=monitor!=displays.end()&&ShouldPause(*monitor);
        const auto previousPlayer=controller->PlayerIdentity(pref.display);
        const auto refreshGeneration=gpuRefreshGeneration.load();
        if(!controller->Start(pref.display,resolved.path)) {
            // Start either restores the previous media or stops its owned player.
            errors[pref.display]=controller->LastError();return false;
        }
        if(!controller->SetFit(pref.display,pref.cover)||
            !controller->SetVolume(pref.display,pref.volume)||
            !controller->Command(pref.display,(pref.paused||autoPause)?
                lume::wallpaper::MpvCommand::Pause:lume::wallpaper::MpvCommand::Resume)) {
            errors[pref.display]=controller->LastError();controller->Stop(pref.display);return false;
        }
        errors[pref.display].clear();
        const auto currentPlayer=controller->PlayerIdentity(pref.display);
        // Switching media may reuse the same mpv process. Only a newly created
        // player establishes that its GPU resources belong to this return.
        if(currentPlayer&&(!previousPlayer||currentPlayer->pid!=previousPlayer->pid||
            currentPlayer->createdFileTime!=previousPlayer->createdFileTime)){
            lastPlayerRebuildAt[pref.display]=GetTickCount64();
            lastPlayerGpuGeneration[pref.display]=refreshGeneration;
            pendingGpuRefresh.erase(pref.display);
        }else if(entry->item.kind!=lume::wallpaper::MediaKind::Video)pendingGpuRefresh.erase(pref.display);
        if(autoPause&&!pref.paused)automaticPause.insert(pref.display);else automaticPause.erase(pref.display);
        return true;
    }
    bool Save(const lume::wallpaper::PlaybackPreferences& next) {
        if(!writable||!preferencesStore.Save(SettingsPath(),next)){error="WALLPAPER_SAVE_FAILED";return false;}
        preferences=next;loadStatus="loaded";error.clear();return true;
    }
    // Weather-following matching. The official catalog carries no weather
    // tags and undownloaded entries cannot be played, so only the local
    // library is searched by English title keywords grouped from WMO codes.
    static std::string LowerAscii(std::string text) {
        std::transform(text.begin(),text.end(),text.begin(),[](unsigned char c){
            return static_cast<char>(std::tolower(c));
        });
        return text;
    }
    std::string WeatherWallpaper(int code,bool day) const {
        static const std::vector<std::string> snow{"snow","winter","frost","ice","blizzard","雪","冬","冰"};
        static const std::vector<std::string> rain{"rain","storm","thunder","lightning","drizzle","monsoon","umbrella","雨","雷","暴风"};
        static const std::vector<std::string> fog{"fog","mist","haze","smog","雾","霾"};
        static const std::vector<std::string> cloud{"cloud","overcast","gloomy","grey","gray","云","阴天"};
        static const std::vector<std::string> clear{"sun","sunny","sunrise","sunset","sky","summer","blue","晴","日出","日落","蓝天","阳光"};
        static const std::vector<std::string> night{"night","moon","star","galaxy","aurora","nebula","milky","dark","夜","月","星","银河"};
        const std::vector<std::string>* group=nullptr;
        if(code==0)group=&clear;
        else if(code>=1&&code<=3)group=&cloud;
        else if(code==45||code==48)group=&fog;
        else if((code>=51&&code<=67)||(code>=80&&code<=82)||code>=95)group=&rain;
        else if((code>=71&&code<=77)||code==85||code==86)group=&snow;
        const auto has=[&](const lume::wallpaper::LibraryEntry& entry,const std::vector<std::string>& keys){
            const auto title=LowerAscii(entry.item.title);
            return std::any_of(keys.begin(),keys.end(),[&](const auto& key){
                return title.find(key)!=std::string::npos;
            });
        };
        const auto& entries=library.Items();
        if(group) {
            if(!day)for(const auto& entry:entries)if(has(entry,*group)&&has(entry,night))return entry.item.id;
            for(const auto& entry:entries)if(has(entry,*group))return entry.item.id;
        }
        if(!day)for(const auto& entry:entries)if(has(entry,night))return entry.item.id;
        if(!preferences.weatherDefault.empty()&&library.Find(preferences.weatherDefault))
            return preferences.weatherDefault;
        return {};
    }
    void ApplyWeather() {
        if(!preferences.weatherFollow)return;
        const int code=weatherCode.load();
        if(code<0||code>99)return;
        if(!weatherPending.exchange(false))return;
        const bool day=weatherDay.load();
        const auto id=WeatherWallpaper(code,day);
        if(id.empty()||!library.Find(id))return;
        std::vector<std::uint64_t> targets;
        for(const auto& pref:preferences.displays)targets.push_back(pref.display);
        if(targets.empty())return;
        bool same=true;
        for(const auto display:targets) {
            const auto pref=std::find_if(preferences.displays.begin(),preferences.displays.end(),
                [&](const auto& item){return item.display==display;});
            if(pref==preferences.displays.end()||pref->wallpaperId!=id){same=false;break;}
        }
        if(same)return;
        diag::Log("wallpaper","weather "+std::to_string(code)+(day?" day":" night")+" selects "+id);
        ApplyOnDisplays(id,targets);
    }
    void Control(const ui::WallpaperPageCommand& command) {
        error.clear();
        if(command.action==Action::PauseFullscreen) {
            // Older wallpaper pages can still send this field. Playback policy
            // is now owned by the application Performance settings.
            Publish();return;
        }
        if(command.action==Action::WeatherFollow) {
            auto next=preferences;next.weatherFollow=command.flag;
            if(command.flag&&next.weatherDefault.empty()) {
                // The wallpaper on screen when the option is switched on becomes
                // the fallback for weather the library cannot match.
                for(const auto& pref:next.displays)
                    if(library.Find(pref.wallpaperId)){next.weatherDefault=pref.wallpaperId;break;}
                if(next.weatherDefault.empty()&&!library.Items().empty())
                    next.weatherDefault=library.Items().front().item.id;
            }
            if(Save(next)) {
                diag::Log("wallpaper",std::string("weather follow ")+(command.flag?"enabled":"disabled"));
                weatherPending=command.flag;
            }
            Poll();Publish();return;
        }
        if(command.action==Action::StopAll) {
            pendingApplyTargets.clear();
            for(auto& request:downloadQueue)request.applyTargets.clear();
            auto next=preferences;next.displays.clear();
            if(Save(next)){for(auto id:controller->ActiveDisplays())controller->Stop(id);errors.clear();automaticPause.clear();lockSuppressed.clear();healthySince.clear();ReleaseMedia();RestoreSystemWallpaper();}
            Publish();return;
        }
        const auto display=std::find_if(displays.begin(),displays.end(),[&](const auto& d){return d.id==command.display;});
        if(display==displays.end()){error="WALLPAPER_DISPLAY_MISSING";Publish();return;}
        if(command.action==Action::Stop) {
            SupersedePendingApply({command.display});
        }
        auto next=preferences;
        auto pref=std::find_if(next.displays.begin(),next.displays.end(),[&](const auto& p){return p.display==command.display;});
        if(command.action==Action::Apply) {
            if(!library.Find(command.id)){error="WALLPAPER_LIBRARY_NOT_FOUND";Publish();return;}
            const bool hadPrevious=pref!=next.displays.end();
            const bool wasLockSuppressed=lockSuppressed.erase(command.display)!=0;
            const auto previousFailure=errors[command.display];
            if(pref==next.displays.end()){next.displays.push_back({command.display,command.id,false,0,true});pref=next.displays.end()-1;}
            else {pref->wallpaperId=command.id;pref->paused=false;}
            if(!StartPlayback(*pref,false)){
                if(wasLockSuppressed)lockSuppressed.insert(command.display);
                error=errors[command.display];
                // A rejected candidate can leave the previous media restored
                // and verified by Start. Report that application failure at
                // page level without labelling the retained wallpaper failed.
                if(hadPrevious&&controller->IsRunning(command.display))errors[command.display]=previousFailure;
                ReleaseMedia();Publish();return;
            }
            if(!Save(next)) {
                if(wasLockSuppressed)lockSuppressed.insert(command.display);
                controller->Stop(command.display);
                for(const auto& previous:preferences.displays)if(previous.display==command.display)StartPlayback(previous);
            }else {ApplySignInStill(*pref);}
        } else if(pref==next.displays.end()){error="WALLPAPER_NOT_PLAYING";}
        else if(command.action==Action::Stop) {
            next.displays.erase(pref);
            if(Save(next)){controller->Stop(command.display);errors.erase(command.display);automaticPause.erase(command.display);lockSuppressed.erase(command.display);healthySince.erase(command.display);RestoreSystemWallpaper(command.display);}
        } else {
            const auto original=*pref;bool applied=false;
            if(command.action==Action::Pause){pref->paused=true;applied=controller->Command(command.display,lume::wallpaper::MpvCommand::Pause);}
            else if(command.action==Action::Resume){pref->paused=false;applied=controller->Command(command.display,lume::wallpaper::MpvCommand::Resume);}
            else if(command.action==Action::Fit){pref->cover=command.flag;applied=controller->SetFit(command.display,command.flag);}
            else if(command.action==Action::Volume){pref->volume=command.volume;applied=controller->SetVolume(command.display,command.volume);}
            if(!applied)error=controller->LastError();
            else if(!Save(next)) {
                controller->SetFit(original.display,original.cover);controller->SetVolume(original.display,original.volume);
                controller->Command(original.display,(original.paused||automaticPause.count(original.display))?
                    lume::wallpaper::MpvCommand::Pause:lume::wallpaper::MpvCommand::Resume);
            }else if(command.action==Action::Pause||command.action==Action::Resume){
                automaticPause.erase(command.display);
                if(command.action==Action::Resume)lockSuppressed.erase(command.display);
            }
            else if(command.action==Action::Fit)ApplySignInStill(*pref);
        }
        ResetRecovery(command.display,GetTickCount64());
        ReleaseMedia();Publish();
    }
    void ApplyOnDisplays(const std::string& id,const std::vector<std::uint64_t>& targets,bool cancelDownload=false) {
        std::string failure;
        for(const auto display:targets) {
            if(stopping||(cancelDownload&&cancel))break;
            ui::WallpaperPageCommand command;command.action=Action::Apply;command.id=id;command.display=display;
            Control(command);
            if(!error.empty()&&failure.empty())failure=error;
        }
        if(!failure.empty()){error=failure;Publish();}
    }
    void SupersedePendingApply(const std::vector<std::uint64_t>& targets) {
        const auto clear=[&](auto& pending) {
            pending.erase(std::remove_if(pending.begin(),pending.end(),[&](auto display) {
                return std::find(targets.begin(),targets.end(),display)!=targets.end();
            }),pending.end());
        };
        clear(pendingApplyTargets);
        for(auto& request:downloadQueue)clear(request.applyTargets);
    }
    bool IsDownloaded(const std::string& id) {
        const auto stored=library.Find(id);
        std::error_code fileError;
        return stored&&fs::is_regular_file(fs::u8path(stored->localPath),fileError);
    }
    void RequestApply(const ui::WallpaperPageCommand& command,std::uint64_t requestCancellation) {
        if(!writable){error="WALLPAPER_SAVE_FAILED";Publish();return;}
        std::vector<std::uint64_t> targets;
        for(const auto& display:displays) {
            if(command.action==Action::ApplyAll||display.id==command.display)targets.push_back(display.id);
        }
        if(targets.empty()){error="WALLPAPER_DISPLAY_MISSING";Publish();return;}
        if(IsDownloaded(command.id)) {
            SupersedePendingApply(targets);
            ApplyOnDisplays(command.id,targets);
        }else RequestDownload(command.id,std::move(targets),requestCancellation);
    }
    void AcceptCatalog(lume::wallpaper::CatalogResult result,bool loading=false) {
        catalogError=result.error;
        if(result.imageCatalogLoaded||result.videoCatalogLoaded) {
            auto merged=std::move(result.items);
            for(const auto& previous:catalog) {
                const bool replaced=previous.kind==lume::wallpaper::MediaKind::Image?
                    result.imageCatalogLoaded:result.videoCatalogLoaded;
                if(!replaced)merged.push_back(previous);
            }
            std::set<std::string> names;
            bool valid=merged.size()<=lume::wallpaper::kMaxLibraryItems;
            for(const auto& item:merged) {
                auto id=item.id;
                std::transform(id.begin(),id.end(),id.begin(),[](unsigned char c){
                    return static_cast<char>(std::tolower(c));
                });
                if(!names.insert(id).second){valid=false;break;}
            }
            if(!valid) {
                catalogError="WALLPAPER_CATALOG_CONFLICT";
                catalogStatus=loading?"loading":(imageCatalogKnown||videoCatalogKnown)?"ready":"failed";Publish();return;
            }
            catalog=std::move(merged);
            imageCatalogKnown=imageCatalogKnown||result.imageCatalogLoaded;
            videoCatalogKnown=videoCatalogKnown||result.videoCatalogLoaded;
            // Persist the latest complete in-memory collections. A failed
            // collection or disk write must not roll back the other collection.
            lume::wallpaper::CatalogResult cacheValue{catalog,{},imageCatalogKnown,videoCatalogKnown};
            const auto saved=catalogCache.Save(cacheValue);
            if(!saved.ok)catalogError="WALLPAPER_CATALOG_CACHE_SAVE:"+saved.error;
            catalogDirty=true;catalogStatus=loading?"loading":"ready";
        }else {
            catalogStatus=(imageCatalogKnown||videoCatalogKnown)?"ready":"failed";
            if(imageCatalogKnown||videoCatalogKnown)catalogError="WALLPAPER_CATALOG_OFFLINE:"+result.error;
        }
        Publish();
    }
    void Refresh(bool videoOnly=false) {
        if(catalogStatus=="loading")return;
        // A previous first-run image fetch may have been interrupted. Preserve
        // the lightweight path only when that collection is already complete.
        videoOnly=videoOnly&&imageCatalogKnown;
        cancelCatalog=false;catalogStatus="loading";catalogError.clear();Publish();
        catalogWorker=std::thread([this,videoOnly] {
            net::CatalogFetchOptions fetchOptions;
            fetchOptions.videoOnly=videoOnly;
            const net::VideoCatalogReady videosReady=[this](const auto& videos) {
                // New installs can preview videos while image metadata is
                // still loading.
                Complete([this,videos]{AcceptCatalog(videos,true);});
            };
            auto result=options.verification&&options.verificationCatalogFetch?
                options.verificationCatalogFetch(cancelCatalog,videosReady):net::FetchCatalog(cancelCatalog,fetchOptions,videosReady);
            Complete([this,result=std::move(result)]()mutable {
                catalogWorker.join();AcceptCatalog(std::move(result));
            });
        });
    }
    void RequestDownload(const std::string& id,std::vector<std::uint64_t> applyTargets,
                         std::uint64_t requestCancellation) {
        if(requestCancellation!=operationCancellation)return;
        const auto selected=std::find_if(catalog.begin(),catalog.end(),[&](const auto& i){return i.id==id;});
        if(selected==catalog.end()){error="WALLPAPER_CATALOG_NOT_FOUND";Publish();return;}
        if(!applyTargets.empty()&&!playerAvailable&&selected->kind==lume::wallpaper::MediaKind::Video) {
            error="WALLPAPER_PLAYER_MISSING";Publish();return;
        }
        if(IsDownloaded(id)){Publish();return;}
        const bool active=networkBusy&&download["status"]=="running"&&download["id"]==id;
        const auto queued=std::find_if(downloadQueue.begin(),downloadQueue.end(),[&](const auto& request) {
            return request.id==id;
        });
        if(!active&&queued==downloadQueue.end()&&downloadQueue.size()>=MaxQueuedDownloads) {
            error="WALLPAPER_DOWNLOAD_QUEUE_FULL";Publish();return;
        }
        const bool startNow=!networkBusy&&downloadQueue.empty();
        if(!applyTargets.empty())SupersedePendingApply(applyTargets);
        if(active)pendingApplyTargets.insert(pendingApplyTargets.end(),applyTargets.begin(),applyTargets.end());
        else if(queued!=downloadQueue.end())
            queued->applyTargets.insert(queued->applyTargets.end(),applyTargets.begin(),applyTargets.end());
        else downloadQueue.push_back({id,std::move(applyTargets),requestCancellation});
        if(startNow)AdvanceDownloads();
        else Publish();
    }
    void AdvanceDownloads() {
        while(!stopping&&!networkBusy&&!downloadQueue.empty()) {
            auto request=std::move(downloadQueue.front());
            downloadQueue.pop_front();
            if(request.cancellation!=operationCancellation){Publish();continue;}
            if(IsDownloaded(request.id)) {
                ApplyOnDisplays(request.id,request.applyTargets);
                Publish();continue;
            }
            const auto selected=std::find_if(catalog.begin(),catalog.end(),[&](const auto& item) {
                return item.id==request.id;
            });
            if(selected==catalog.end()){error="WALLPAPER_CATALOG_NOT_FOUND";Publish();continue;}
            cancel=false;
            if(request.cancellation!=operationCancellation){Publish();continue;}
            BeginDownload(*selected,std::move(request.applyTargets),request.cancellation);
        }
    }
    void PublishDownloadFinished() {
        if(!downloadQueue.empty()&&download["status"]=="failed")error=download["error"].get<std::string>();
        if(download["error"]=="WALLPAPER_DOWNLOAD_QUOTA")downloadQueue.clear();
        Publish();
    }
    void CancelDownload(const std::string& id) {
        if(networkBusy&&download["status"]=="running"&&download["id"]==id) {
            cancel=true;
            pendingApplyTargets.clear();
            download["status"]="cancelled";
            download["error"]="WALLPAPER_CANCELLED";
            if(!network.joinable()) {
                // Release the queue while the account service finishes any request
                // it already admitted. A late callback cannot restart this transfer.
                ++downloadGeneration;
                networkBusy=false;
            }
        } else {
            downloadQueue.erase(std::remove_if(downloadQueue.begin(),downloadQueue.end(),[&](const auto& request) {
                return request.id==id;
            }),downloadQueue.end());
        }
        Publish();
    }
    void BeginDownload(const lume::wallpaper::CatalogItem& item,std::vector<std::uint64_t> applyTargets,
                       std::uint64_t requestCancellation) {
        networkBusy=true;pendingApplyTargets=std::move(applyTargets);
        const auto generation=++downloadGeneration;
        download={{"id",item.id},{"status","running"},{"received",0},{"total",item.sizeBytes},{"error",""}};
        if (options.authorizeDownload) {
            auto source=item.mediaUrl;
            constexpr std::string_view cos="https://lume-12345-1444884137.cos.ap-nanjing.myqcloud.com";
            if(source.compare(0,cos.size(),cos)==0)source.replace(0,cos.size(),"https://static.lumedesktop.com");
            { std::lock_guard<std::mutex> lock(snapshotMutex);
              pendingAdmissions.push_back({item,std::move(source),generation,requestCancellation}); }
            Publish();return;
        }
        if (!options.verification) {
            networkBusy=false;pendingApplyTargets.clear();download["status"]="failed";
            download["error"]="WALLPAPER_DOWNLOAD_AUTHORIZATION";PublishDownloadFinished();return;
        }
        Publish();
        StartDownload(item,generation);
    }
    void StartDownload(lume::wallpaper::CatalogItem item,std::uint64_t generation) {
        network=std::thread([this,item,generation] {
            net::DownloadOptions setup;setup.protectedWriter=net::MakeProtectedWriterFactory(options.root);
            ULONGLONG last=0;
            const auto destination=(fs::u8path(options.root)/"media"/(item.id+".apk")).u8string();
            auto result=net::Download(item,destination,cancel,[this,&last,generation](const net::DownloadProgress& progress){
                const auto now=GetTickCount64();if(now-last<500&&progress.receivedBytes!=progress.totalBytes)return;last=now;
                Enqueue([this,progress,generation]{
                    if(generation!=downloadGeneration||download["status"]!="running")return;
                    download["received"]=progress.receivedBytes;download["total"]=progress.totalBytes;PublishProgress();
                });
            },setup);
            Complete([this,item,result=std::move(result)] {
                if(network.joinable())network.join();
                networkBusy=false;download["received"]=result.receivedBytes;
                const auto applyTargets=std::move(pendingApplyTargets);pendingApplyTargets.clear();
                if(download["status"]=="cancelled") {
                    // The worker may have finished writing while its completion
                    // was queued. An accepted cancellation owns that unregistered file.
                    if(result.ok) {
                        std::error_code removeError;
                        fs::remove(fs::u8path(result.path),removeError);
                    }
                    Publish();return;
                }
                download["status"]=result.ok?"complete":result.cancelled?"cancelled":"failed";download["error"]=result.error;
                if(result.ok) {
                    const auto registered=library.RegisterDownload(item,result.path);
                    if(!registered.ok){download["status"]="failed";download["error"]=registered.error;}
                    else {
                        catalogDirty=true;libraryDirty=true;
                        if(options.downloadCompleted && !options.authorizeDownload) {
                            auto source=item.mediaUrl;
                            constexpr std::string_view cos="https://lume-12345-1444884137.cos.ap-nanjing.myqcloud.com";
                            if(source.compare(0,cos.size(),cos)==0)
                                source.replace(0,cos.size(),"https://static.lumedesktop.com");
                            std::lock_guard<std::mutex> lock(snapshotMutex);
                            pendingDownloadRecords.emplace_back(item.id,std::move(source));
                        }
                        if(!cancel&&!applyTargets.empty())ApplyOnDisplays(item.id,applyTargets,true);
                    }
                }
                PublishDownloadFinished();
            });
        });
    }
    void ImportFiles(std::vector<std::string> imported,std::uint64_t requestCancellation) {
        if (imported.empty()) return;
        if (networkBusy) { error="WALLPAPER_BUSY"; Publish(); return; }
        if (network.joinable()) network.join();
        networkBusy=true; cancel=false; error.clear(); Publish();
        network=std::thread([this,imported=std::move(imported),requestCancellation] {
            lume::wallpaper::Library isolated(options.root);
            std::string failure;
            const auto remember=[&](const std::string& value){if(failure.empty())failure=value;};
            const auto cancelled=[&]{
                if(stopping||cancel||requestCancellation!=operationCancellation) {
                    cancel=true;remember("WALLPAPER_CANCELLED");return true;
                }
                return false;
            };
            if (!cancelled()) {
                const auto loaded=isolated.Load();
                if (!loaded.ok) remember(loaded.error);
                std::set<std::wstring,ImportPathLess> seen;
                std::size_t importedCount=0;
                for (const auto& path:imported) {
                    if (!loaded.ok||cancelled()) break;
                    try {
                        if(path.empty()||path.find('\0')!=std::string::npos) {
                            remember("WALLPAPER_IMPORT_PATH");continue;
                        }
                        const auto source=fs::absolute(fs::u8path(path)).lexically_normal().make_preferred();
                        if(source.native().size()>32767){remember("WALLPAPER_IMPORT_PATH");continue;}
                        if(!seen.insert(source.native()).second)continue;
                        if(importedCount>=MaxImportFiles){remember("WALLPAPER_IMPORT_LIMIT");break;}
                        if(cancelled())break;
                        const auto result=isolated.ImportLocal(source.u8string(),&cancel);
                        if(result.ok)++importedCount;
                        else {
                            remember(result.error);
                            if(result.error=="WALLPAPER_CANCELLED")break;
                        }
                    }catch(const std::exception&){remember("WALLPAPER_IMPORT_PATH");}
                }
            }
            Complete([this,failure=std::move(failure)] {
                if (network.joinable()) network.join();
                networkBusy=false;
                const auto refreshed=library.Load();
                error=!failure.empty()?failure:refreshed.ok?std::string{}:refreshed.error;
                if (refreshed.ok) {
                    catalogDirty=true;
                    libraryDirty=true;
                }
                Publish();
            });
        });
    }
    void Command(const ui::WallpaperPageCommand& command,const std::string& imported,
        std::uint64_t requestCancellation) {
        error.clear();
        switch(command.action) {
        case Action::Snapshot:Publish(true);break;
        case Action::Refresh:Refresh();break;
        case Action::RefreshVideos:Refresh(true);break;
        case Action::Download:RequestDownload(command.id,{},requestCancellation);break;
        case Action::Apply:case Action::ApplyAll:RequestApply(command,requestCancellation);break;
        case Action::Like: {
            const auto stored=library.Find(command.id);
            const bool known=(stored&&!stored->imported)||
                std::any_of(catalog.begin(),catalog.end(),[&](const auto& item){return item.id==command.id;});
            if(!known){error="WALLPAPER_CATALOG_NOT_FOUND";Publish();break;}
            error="WALLPAPER_AUTH_REQUIRED";
            Publish();break;
        }
        case Action::Stats:case Action::EndStats:break;
        case Action::Cancel:downloadQueue.clear();pendingApplyTargets.clear();Publish();break;
        case Action::CancelDownload:CancelDownload(command.id);break;
        case Action::Import: {
            if(imported.empty())break;
            ImportFiles({imported},requestCancellation);
            break;
        }
        case Action::Preview: {
            previewId=command.id;
            if(const auto entry=library.Find(command.id);entry&&entry->protectedMedia) {
                const auto result=ResolveProtected(*entry);if(!result.ok)error=result.error;
            }
            ReleaseMedia();Publish();break;
        }
        case Action::EndPreview:previewId.clear();ReleaseMedia();Publish();break;
        case Action::Remove: {
            if(networkBusy){error="WALLPAPER_BUSY";Publish();break;}
            const bool active=std::any_of(preferences.displays.begin(),preferences.displays.end(),[&](const auto& p){return p.wallpaperId==command.id;});
            if(active||previewId==command.id){error="WALLPAPER_MEDIA_IN_USE";Publish();break;}
            const auto result=library.Remove(command.id);if(!result.ok)error=result.error;
            else {catalogDirty=true;libraryDirty=true;}
            Publish();break;
        }
        default:Control(command);break;
        }
    }
    void Poll() {
        ApplyWeather();
        const auto now=GetTickCount64();
        const bool unlocked=unlockedPending.exchange(false);
        const bool gaming=GameIdle();
        const auto generation=resumeGeneration.load();
        const bool resumed=generation!=observedResumeGeneration;
        observedResumeGeneration=generation;
        auto current=EnumerateMpvDisplays();bool changed=current.size()!=displays.size();
        if(!changed)for(std::size_t i=0;i<current.size();++i)
            if(current[i].id!=displays[i].id||!EqualRect(&current[i].bounds,&displays[i].bounds)){changed=true;break;}
        displays=std::move(current);
        if(changed)MigrateLegacyDisplayPreferences();
        if(changed)++gpuRefreshGeneration;
        if(resumed||changed){
            desktopWaitUntil=now+DesktopWaitMs;
            for(const auto& pref:preferences.displays){
                ResetRecovery(pref.display,now);
                if(unlocked&&!performanceSettings.restartAfterLockScreen) {
                    lockSuppressed.insert(pref.display);
                    pendingGpuRefresh.erase(pref.display);
                }else {
                    if(unlocked)lockSuppressed.erase(pref.display);
                    pendingGpuRefresh.insert(pref.display);
                }
            }
            if(writable&&loadStatus=="loaded")RestoreSystemWallpaper();
            ScheduleFrameSweep(5000);
        }
        for(const auto id:controller->ActiveDisplays()) {
            if(std::none_of(displays.begin(),displays.end(),[&](const auto& d){return d.id==id;})){
                controller->Stop(id);automaticPause.erase(id);changed=true;
            }
        }
        for(const auto& pref:preferences.displays) {
            const auto display=std::find_if(displays.begin(),displays.end(),[&](const auto& d){return d.id==pref.display;});
            if(display==displays.end())continue;
            const auto entry=library.Find(pref.wallpaperId);
            const bool shouldPause=ShouldPause(*display);
            auto& pausedSince=systemPausedSince[pref.display];
            if(shouldPause){if(!pausedSince)pausedSince=now;}else pausedSince=0;
            if(shouldPause&&pausedSince&&now-pausedSince>=Interval(gaming ? 2000 : ParkAfterMs)&&entry&&
                entry->item.kind==lume::wallpaper::MediaKind::Video){
                // Keep the saved wallpaper and Windows static still, but release
                // the video decoder and process while another app is foreground.
                if(parked.insert(pref.display).second){
                    controller->Stop(pref.display);healthySince.erase(pref.display);errors[pref.display].clear();changed=true;
                    const auto reason=gaming?"balanced game policy":"desktop covered or inactive";
                    diag::Log("wallpaper","display "+std::to_string(pref.display)+" player parked: "+reason);
                }
                if(!pref.paused)automaticPause.insert(pref.display);else automaticPause.erase(pref.display);
                continue;
            }
            if(parked.count(pref.display)){
                if(shouldPause)continue;
                parked.erase(pref.display);ResetRecovery(pref.display,now);changed=true;
                RecoveryAttempt(pref.display,now);StartPlayback(pref);continue;
            }
            // A normal fullscreen/desktop transition only changes pause. Keep
            // the healthy player and its last frame attached; rebuilding here
            // exposes the static wallpaper on every return or taskbar switch.
            // Power/display notifications still request fresh GPU resources,
            // and EnsurePlayback below recovers a stalled or failed player.
            if(pendingGpuRefresh.count(pref.display)&&!shouldPause&&entry&&
                entry->item.kind==lume::wallpaper::MediaKind::Video&&controller->IsRunning(pref.display)){
                const auto previous=lastPlayerRebuildAt.find(pref.display);
                const auto builtGeneration=lastPlayerGpuGeneration.find(pref.display);
                if(previous!=lastPlayerRebuildAt.end()&&now-previous->second<ResumeCoalesceMs&&
                    builtGeneration!=lastPlayerGpuGeneration.end()&&builtGeneration->second==gpuRefreshGeneration.load()){
                    // Resume, unlock and display-on normally arrive together.
                    // A recent start from before a new return is not fresh:
                    // coalesce only a player built for this resource generation.
                    pendingGpuRefresh.erase(pref.display);
                }else{
                    RecoveryAttempt(pref.display,now);
                    controller->Stop(pref.display);
                    diag::Log("wallpaper","display "+std::to_string(pref.display)+" rebuilding GPU resources after desktop resume");
                    StartPlayback(pref);changed=true;continue;
                }
            }
            if(!controller->IsRunning(pref.display)) {
                if(errors[pref.display].empty()){
                    errors[pref.display]="WALLPAPER_PLAYER_EXITED";changed=true;
                    const auto code=controller->ExitCode(pref.display);
                    diag::Log("wallpaper","display "+std::to_string(pref.display)+" player exited, code "+
                        (code?diag::ExitCodeText(*code):std::string("unknown"))+", last private "+std::to_string(lastPrivate[pref.display]>>20)+" MB");
                }
                const bool desktop=errors[pref.display]=="MPV_DESKTOP_NOT_READY"&&GetTickCount64()<desktopWaitUntil;
                if(GetTickCount64()>=retryAfter[pref.display]) {
                    if(desktop)retryAfter[pref.display]=GetTickCount64()+DesktopRetryMs;
                    else RecoveryAttempt(pref.display,GetTickCount64());
                    StartPlayback(pref);changed=true;
                }
                continue;
            }
            if(!controller->EnsurePlayback(pref.display,pref.paused||shouldPause)) {
                errors[pref.display]=controller->LastError();changed=true;
                healthySince.erase(pref.display);
                if(GetTickCount64()>=retryAfter[pref.display]) {
                    RecoveryAttempt(pref.display,GetTickCount64());
                    diag::Log("wallpaper","display "+std::to_string(pref.display)+" playback recovery: "+errors[pref.display]);
                    controller->Stop(pref.display);StartPlayback(pref);
                }
                continue;
            }
            if(!errors[pref.display].empty()){errors[pref.display].clear();changed=true;}
            // Reconcile the actual player on every poll, even if a previous
            // pause write succeeded but its acknowledgement was lost. Intent
            // comes from the current manual/system policy, never an old edge.
            const bool wasAutomatic=automaticPause.count(pref.display)!=0;
            if(!pref.paused&&shouldPause)automaticPause.insert(pref.display);else automaticPause.erase(pref.display);
            changed=changed||(wasAutomatic!=(automaticPause.count(pref.display)!=0));
            auto& healthy=healthySince[pref.display];
            if(!healthy)healthy=now;
            if(retries[pref.display]&&now-healthy>=Interval(RecoveryHealthyMs)){
                retries[pref.display]=0;retryAfter[pref.display]=0;
            }
            // Some GPU drivers make mpv grow without bound over hours of looping
            // (users saw 15 GB overnight). Restart the player once it is clearly
            // past normal use: while hidden past the soft limit, at once past the
            // hard one. Start keeps media, pause, volume and fit.
            const auto bytes=options.verification&&options.verificationParent&&options.verificationPrivateBytes?
                options.verificationPrivateBytes(pref.display):controller->PrivateBytes(pref.display);
            if(bytes){
                lastPrivate[pref.display]=bytes;
                const bool hidden=Inactive()||pref.paused||automaticPause.count(pref.display);
                if(bytes>=(hidden?MpvSoftMemoryLimit:MpvHardMemoryLimit)){
                    diag::Log("wallpaper","display "+std::to_string(pref.display)+" player at "+std::to_string(bytes>>20)+
                        " MB private, restarting ("+(hidden?"hidden":"visible")+")");
                }
                if(bytes>=(hidden?MpvSoftMemoryLimit:MpvHardMemoryLimit)&&GetTickCount64()>=retryAfter[pref.display]){
                    RecoveryAttempt(pref.display,GetTickCount64());
                    // Recover preserves the player's pause state. Keep its automatic
                    // ownership too, so the next poll can resume it even when the
                    // covering app, lock or display-off condition ended mid-restart.
                    const auto refreshGeneration=gpuRefreshGeneration.load();
                    if(controller->Recover(pref.display)){
                        lastPlayerRebuildAt[pref.display]=GetTickCount64();
                        lastPlayerGpuGeneration[pref.display]=refreshGeneration;pendingGpuRefresh.erase(pref.display);
                    }else errors[pref.display]=controller->LastError();
                    changed=true;continue;
                }
            }
        }
        UpdateResourceMonitor();
        Heartbeat();
        ReleaseMedia();if(changed)Publish();
    }
    // Windows shows its own desktop wallpaper from sign-in until Lume starts.
    // Make that a still of the Lume wallpaper (a video's first frame), so the
    // desktop looks right at once and the live wallpaper simply takes over.
    // frames.json keeps which still each display has and the user's own
    // wallpaper, put back when the Lume wallpaper is removed.
    fs::path FramesDirectory()const{return fs::u8path(options.root)/"frames";}
    void LoadFrames() {
        if(framesLoaded)return;
        const auto directory=FramesDirectory();
        const auto directoryAttributes=GetFileAttributesW(directory.c_str());
        if(directoryAttributes!=INVALID_FILE_ATTRIBUTES&&!SafeFrameDirectory(directory))return;
        const auto file=directory/"frames.json";
        const auto attributes=GetFileAttributesW(file.c_str());
        if(attributes==INVALID_FILE_ATTRIBUTES) {
            const auto code=GetLastError();
            if(code==ERROR_FILE_NOT_FOUND||code==ERROR_PATH_NOT_FOUND) {
                frames=Json::object();
                framesLoaded=true;
            }
            return;
        }
        if(attributes&(FILE_ATTRIBUTE_DIRECTORY|FILE_ATTRIBUTE_REPARSE_POINT))return;
        std::string contents;
        if(!files.ReadBounded(file.u8string(),256*1024,contents))return;
        auto index=Json::parse(contents,nullptr,false);
        if(!index.is_object())return;
        for(const auto& entry:index) {
            if(!entry.is_object())return;
            for(const auto field:{"key","image","original"})
                if(entry.contains(field)&&!entry[field].is_string())return;
        }
        frames=std::move(index);
        framesLoaded=true;
    }
    bool SaveFrames(const Json& index) {
        const auto directory=FramesDirectory();
        if(!SafeFrameDirectory(directory))return false;
        const auto path=directory/"frames.json",temp=directory/"frames.json.tmp";
        const auto attributes=GetFileAttributesW(temp.c_str());
        if(attributes!=INVALID_FILE_ATTRIBUTES&&(attributes&(FILE_ATTRIBUTE_DIRECTORY|FILE_ATTRIBUTE_REPARSE_POINT)))
            return false;
        return files.Write(temp.u8string(),index.dump(2))&&files.Rename(temp.u8string(),path.u8string());
    }
    void ScheduleFrameSweep(DWORD delay=SignInFrameGraceMs) {
        if(options.verification&&!options.verificationSystemWallpaperPaths)return;
        const auto due=GetTickCount64()+delay;
        if(!frameSweepAt||due<frameSweepAt)frameSweepAt=due;
    }
    void SweepFrames() {
        frameSweepAt=0;
        const auto directory=FramesDirectory();
        if(!SafeFrameDirectory(directory))return;
        if(framesDirty) {
            if(!SaveFrames(frames))return;
            framesDirty=false;
        }
        // Check the durable index at the time of collection.
        framesLoaded=false;
        LoadFrames();
        if(!framesLoaded)return;
        std::set<std::wstring,ImportPathLess> referenced;
        for(const auto& entry:frames) {
            for(const auto field:{"image","original"}) {
                const auto path=entry.value(field,std::string{});
                if(!path.empty())referenced.insert(ReferencedFileName(fs::u8path(path)));
            }
        }
        const auto now=fs::file_time_type::clock::now();
        std::vector<fs::path> candidates;
        std::error_code scanError;
        for(fs::directory_iterator item(directory,scanError),end;!scanError&&item!=end;item.increment(scanError)) {
            const auto& path=item->path();
            const auto name=path.filename().wstring();
            if(!IsSignInFrameName(name)||referenced.count(name))continue;
            const auto attributes=GetFileAttributesW(path.c_str());
            if(attributes==INVALID_FILE_ATTRIBUTES||(attributes&(FILE_ATTRIBUTE_DIRECTORY|FILE_ATTRIBUTE_REPARSE_POINT)))
                continue;
            std::error_code timeError;
            const auto modified=item->last_write_time(timeError);
            if(timeError)continue;
            if(modified<=now-SignInFrameGrace)candidates.push_back(path);
            else if(modified<=now)ScheduleFrameSweep();
        }
        if(scanError||candidates.empty())return;
        const auto paths=options.verification?options.verificationSystemWallpaperPaths():net::SystemWallpaperPaths();
        if(!paths)return;
        for(const auto& path:*paths)referenced.insert(ReferencedFileName(fs::path(path)));
        for(const auto& path:candidates) {
            if(!referenced.count(path.filename().wstring()))DeleteFileW(path.c_str());
        }
    }
    bool IsManagedFrame(const fs::path& path,const std::string& displayId={}) const {
        if(path.empty())return false;
        const auto name=ReferencedFileName(path);
        if(!IsSignInFrameName(name))return false;
        if(!displayId.empty()&&name.rfind(L"display-"+Wide(displayId)+L"-",0)!=0)return false;
        std::error_code ec;
        return fs::equivalent(path.parent_path(),FramesDirectory(),ec);
    }
    void ApplySignInStill(const lume::wallpaper::PlaybackPreference& pref){
        if(options.verification)return;
        const auto display=std::find_if(displays.begin(),displays.end(),[&](const auto& d){return d.id==pref.display;});
        if(display==displays.end())return;
        LoadFrames();
        if(!framesLoaded)return;
        const auto displayId=std::to_string(pref.display);
        const auto key=pref.wallpaperId+(pref.cover?"|cover":"|fit");
        auto entry=frames.value(displayId,Json::object());
        std::error_code fsError;
        const auto current=fs::u8path(entry.value("image",std::string{}));
        if(entry.value("key",std::string{})==key&&!current.empty()&&fs::is_regular_file(current,fsError))return;
        const auto directory=FramesDirectory();
        fs::create_directories(directory,fsError);
        if(fsError||!SafeFrameDirectory(directory))return;
        if(!entry.contains("original")) {
            const auto original=net::SystemWallpaper(display->bounds);
            if(!original)return;
            entry["original"]=IsManagedFrame(fs::path(*original))?std::string{}:Utf8(*original);
            // Save the original before changing Windows, even on the first apply.
            auto next=frames;
            next[displayId]=entry;
            if(!SaveFrames(next))return;
            frames=std::move(next);
            framesDirty=false;
        }
        // A new name per still: Windows keeps its cached copy for an unchanged path.
        ULONGLONG stamp=GetTickCount64();
        fs::path image;
        while(true) {
            image=directory/("display-"+displayId+"-"+std::to_string(stamp++)+".jpg");
            if(GetFileAttributesW(image.c_str())!=INVALID_FILE_ATTRIBUTES)continue;
            if(GetLastError()!=ERROR_FILE_NOT_FOUND)return;
            break;
        }
        ScheduleFrameSweep();
        if(!controller->SaveFrame(pref.display,image.wstring())||!fs::is_regular_file(image,fsError)||
            fs::file_size(image,fsError)==0||fsError) {
            diag::Log("wallpaper","display "+std::to_string(pref.display)+" sign-in still not captured: "+controller->LastError());
            return;
        }
        if(!net::SetSystemWallpaper(display->bounds,image.wstring(),pref.cover)){
            diag::Log("wallpaper","display "+std::to_string(pref.display)+" sign-in still could not be set as the Windows wallpaper");
            return;
        }
        entry["key"]=key;entry["image"]=image.u8string();
        frames[displayId]=std::move(entry);
        framesDirty=!SaveFrames(frames);
        if(framesDirty)diag::Log("wallpaper","sign-in still index could not be saved");
        diag::Log("wallpaper","display "+std::to_string(pref.display)+" sign-in still set to "+pref.wallpaperId);
    }
    // Puts the user's own Windows wallpaper back (one display, or all of them).
    void RestoreSystemWallpaper(std::optional<std::uint64_t> only={}){
        if(options.verification)return;
        LoadFrames();
        if(!framesLoaded||frames.empty())return;
        auto next=frames;
        bool changed=false;
        for(auto item=next.begin();item!=next.end();) {
            std::uint64_t id=0;
            const auto& displayId=item.key();
            const auto end=displayId.data()+displayId.size();
            const auto parsed=std::from_chars(displayId.data(),end,id);
            if(parsed.ec!=std::errc{}||parsed.ptr!=end||(only&&*only!=id)||
                std::any_of(preferences.displays.begin(),preferences.displays.end(),
                    [id](const auto& pref){return pref.display==id;})) {++item;continue;}
            const auto display=std::find_if(displays.begin(),displays.end(),[&](const auto& d){return d.id==id;});
            if(display==displays.end()){++item;continue;}
            const auto system=net::SystemWallpaper(display->bounds);
            if(!system){++item;continue;}
            if(IsManagedFrame(fs::path(*system),displayId)) {
                // A failed or interrupted restore must leave Windows' still available.
                const auto original=fs::u8path(item.value().value("original",std::string{}));
                std::error_code fsError;
                if(original.empty()||IsManagedFrame(original)||!fs::is_regular_file(original,fsError)||
                    !net::SetSystemWallpaper(display->bounds,original.wstring(),true)) {++item;continue;}
            }
            item=next.erase(item);
            changed=true;
        }
        if(changed) {
            if(SaveFrames(next)) {
                frames=std::move(next);
                framesDirty=false;
            }
            ScheduleFrameSweep(5000);
        }
    }
    void UpdateResourceMonitor() {
        if(!resourceMonitor||!controller)return;
        Json context=Json::array();
        for(const auto& pref:preferences.displays){
            const auto identity=controller->PlayerIdentity(pref.display);
            const auto pausedAt=systemPausedSince.find(pref.display);
            const bool systemPaused=Inactive()||lockSuppressed.count(pref.display)!=0||
                (pausedAt!=systemPausedSince.end()&&pausedAt->second!=0);
            // A stable opaque grouping key, without local names or media URLs.
            std::uint64_t wallpaperKey=14695981039346656037ull;
            for(const unsigned char byte:pref.wallpaperId){wallpaperKey^=byte;wallpaperKey*=1099511628211ull;}
            const auto failure=errors.find(pref.display);
            const auto code=failure==errors.end()?std::string{}:failure->second;
            const bool running=controller->IsRunning(pref.display);
            context.push_back({{"displayId",std::to_string(pref.display)},
                {"wallpaperId",std::to_string(wallpaperKey)},
                {"pid",identity?identity->pid:DWORD{0}},
                {"createdFileTime",identity?std::to_string(identity->createdFileTime):"0"},
                {"state",!code.empty()?"failed":running?
                    (pref.paused||systemPaused?"paused":"playing"):"stopped"},
                {"manualPaused",pref.paused},{"systemPaused",systemPaused},
                {"parked",false},{"error",code}});
        }
        resourceMonitor->Update(std::move(context));
    }
    // One line every ten minutes, alongside the separate bounded minute history.
    void Heartbeat() {
        const auto now=GetTickCount64();
        if(lastHeartbeat&&now-lastHeartbeat<HeartbeatMs)return;
        lastHeartbeat=now;
        std::string line;
        for(const auto& pref:preferences.displays){
            line+=" display "+std::to_string(pref.display)+"="+pref.wallpaperId+" "+
                (controller->IsRunning(pref.display)?
                    std::to_string(controller->PrivateBytes(pref.display)>>20)+"MB "+controller->PlaybackDiagnostics(pref.display):std::string("stopped"))+
                (pref.paused||automaticPause.count(pref.display)?" paused":"");
        }
        if(!line.empty())diag::Log("wallpaper","heartbeat"+line+(locked?" locked":"")+
            (suspended?" suspended":"")+(displayOff?" display-off":""));
    }
    void StopWorkers() {
        cancel=true;cancelCatalog=true;
        if(network.joinable())network.join();
        if(catalogWorker.joinable())catalogWorker.join();
    }
    void RunActor() {
        const auto historyDirectory=!options.verification?diag::Directory():
            options.verificationParent?fs::u8path(options.verificationResourceHistoryDirectory):fs::path{};
        if(!historyDirectory.empty())try{resourceMonitor=std::make_unique<WallpaperResourceMonitor>(historyDirectory,
            options.verification?options.verificationResourceHistoryIntervalMilliseconds:60000);}catch(...){}
        controller=std::make_unique<MpvProcessController>(options.executable,options.verificationParent);
        controller->SetCancellation(&stopping);
        {
            std::lock_guard<std::mutex> lock(queueMutex);
            performanceConfirmed=true;
            ConfirmUnchangedPerformanceRequests();
        }
        std::error_code ec;playerAvailable=!options.executable.empty()&&fs::is_regular_file(options.executable,ec);
        library.SetProtectedResolver([this](const auto& entry){return ResolveProtected(entry);});
        const auto loaded=library.Load();
        if(!loaded.ok){error=loaded.error;writable=false;loadStatus="failed";}
        const auto config=preferencesStore.Load(SettingsPath());
        preferences=config.value;writable=writable&&config.writable;
        loadStatus=writable?(library.Recovered()?"recovered":config.status):"failed";
        // Playback first: the saved wallpaper needs only the local library. The
        // online catalog cache (megabytes of JSON) is for the manager page.
        displays=EnumerateMpvDisplays();desktopWaitUntil=GetTickCount64()+DesktopWaitMs;
        MigrateLegacyDisplayPreferences();
        for(const auto& pref:preferences.displays) {
            if(stopping)break;
            if(std::any_of(displays.begin(),displays.end(),[&](const auto& d){return d.id==pref.display;})) {
                StartPlayback(pref);
                retryAfter[pref.display]=GetTickCount64()+(errors[pref.display]=="MPV_DESKTOP_NOT_READY"?DesktopRetryMs:5000);
            }
        }
        const auto cached=catalogCache.Load();
        if(cached.ok&&cached.found) {
            catalog=catalogCache.Items();catalogStatus="ready";catalogError="WALLPAPER_CATALOG_CACHED";
            imageCatalogKnown=catalogCache.HasImageCatalog();videoCatalogKnown=catalogCache.HasVideoCatalog();
        }else if(!cached.ok)catalogError=cached.error;
        if(options.verification&&options.verificationSystemWallpaperPaths)SweepFrames();
        else ScheduleFrameSweep(5000);
        Publish();
        initializing=false;
        if(!work&&!NotificationPending())Publish();
        if(!stopping&&writable&&config.status=="loaded")RestoreSystemWallpaper();
        while(!stopping) {
            auto wait=preferences.displays.empty()?INFINITE:WaitingForDesktop()?static_cast<DWORD>(DesktopRetryMs):500;
            if(frameSweepAt) {
                const auto now=GetTickCount64();
                wait=std::min(wait,frameSweepAt<=now?0UL:static_cast<DWORD>(frameSweepAt-now));
            }
            MsgWaitForMultipleObjects(1,&wake,FALSE,wait,QS_ALLINPUT);
            MSG message{};while(PeekMessageW(&message,nullptr,0,0,PM_REMOVE)){TranslateMessage(&message);DispatchMessageW(&message);}
            std::deque<Job> pending;
            {
                std::lock_guard<std::mutex> lock(queueMutex);
                // Terminal callbacks have reserved capacity, not priority:
                // earlier Stop/Cancel jobs must precede a completed download.
                while(!jobs.empty()||!completions.empty()) {
                    auto& source=jobs.empty()?completions:completions.empty()?jobs:
                        jobs.front().sequence<completions.front().sequence?jobs:completions;
                    pending.push_back(std::move(source.front()));source.pop_front();
                }
            }
            for(auto& job:pending){if(stopping)break;job.run();--pendingCommands;}
            if(rejected.exchange(false)&&!stopping){error="WALLPAPER_BUSY";Publish();}
            if(!stopping) {
                AdvanceDownloads();
                Poll();
                if(frameSweepAt&&GetTickCount64()>=frameSweepAt)SweepFrames();
            }
            // A page can close while a command is queued. Notify again after
            // the final command finishes so Shell can reevaluate keep-alive.
            if(!stopping&&!pending.empty()&&!pendingCommands&&!work&&!NotificationPending())Publish();
        }
        StopWorkers();
        for(auto id:controller->ActiveDisplays())controller->Stop(id);
        UpdateResourceMonitor();resourceMonitor.reset();
        media.Stop();mediaUrls.clear();controller.reset();work=false;pendingCommands=0;initializing=false;
    }
    bool Restore() {
        if(stopping)return false;
        if(actor.joinable())return true;
        if(options.root.empty())return false;
        std::error_code ec;fs::create_directories(fs::u8path(options.root)/"media",ec);if(ec)return false;
        wake=CreateEventW(nullptr,FALSE,FALSE,nullptr);if(!wake)return false;
        actorFinished=CreateEventW(nullptr,TRUE,FALSE,nullptr);
        if(!actorFinished){CloseHandle(wake);wake=nullptr;return false;}
        WNDCLASSEXW klass{};klass.cbSize=sizeof(klass);klass.hInstance=instance;klass.lpfnWndProc=WindowProc;
        klass.lpszClassName=L"LumeNativeWallpaperSession";
        if(!RegisterClassExW(&klass)&&GetLastError()!=ERROR_CLASS_ALREADY_EXISTS){
            CloseHandle(wake);wake=nullptr;CloseHandle(actorFinished);actorFinished=nullptr;return false;
        }
        window=CreateWindowExW(0,klass.lpszClassName,L"",WS_POPUP,0,0,0,0,nullptr,nullptr,instance,this);
        if(!window){
            CloseHandle(wake);wake=nullptr;CloseHandle(actorFinished);actorFinished=nullptr;return false;
        }
        if(!options.verification) {
            WTSRegisterSessionNotification(window,NOTIFY_FOR_THIS_SESSION);
            power=RegisterPowerSettingNotification(window,&GUID_CONSOLE_DISPLAY_STATE,DEVICE_NOTIFY_WINDOW_HANDLE);
            energySaverPower=RegisterPowerSettingNotification(window,&GUID_POWER_SAVING_STATUS,DEVICE_NOTIFY_WINDOW_HANDLE);
        }
        initializing=true;
        try{
            std::lock_guard<std::mutex> lock(queueMutex);
            acceptingPerformance=true;
            actor=std::thread([this] {
            try{RunActor();}catch(...){
                {
                    std::lock_guard<std::mutex> lock(queueMutex);
                    CancelPerformanceRequests();
                }
                StopWorkers();
                error="WALLPAPER_RUNTIME_FAILED";work=false;pendingCommands=0;initializing=false;
                if(controller){for(auto id:controller->ActiveDisplays())controller->Stop(id);}
                resourceMonitor.reset();
                media.Stop();mediaUrls.clear();
                try{Publish();}catch(...){}
                controller.reset();
            }
            {
                std::lock_guard<std::mutex> lock(queueMutex);
                CancelPerformanceRequests();
            }
            SetEvent(actorFinished);
        });}catch(...){Shutdown();return false;}
        return true;
    }
    void Shutdown() {
        *admissionAlive=false;
        {
            std::lock_guard<std::mutex> lock(queueMutex);
            stopping=true;cancel=true;cancelCatalog=true;CancelPerformanceRequests();if(wake)SetEvent(wake);
        }
        if(actor.joinable()) {
            // Destroying an actor-owned child can synchronously notify its
            // UI-thread parent. A plain join would block both threads.
            // Only service sent messages; do not reenter page/timer callbacks
            // or consume WM_QUIT while ownership is being torn down.
            while(MsgWaitForMultipleObjectsEx(1,&actorFinished,INFINITE,QS_SENDMESSAGE,
                MWMO_INPUTAVAILABLE)!=WAIT_OBJECT_0) {
                MSG sent{};PeekMessageW(&sent,nullptr,0,0,PM_NOREMOVE|PM_QS_SENDMESSAGE);
            }
            actor.join();
        }
        StopWorkers();
        media.Stop();work=false;pendingCommands=0;initializing=false;
        if(power){UnregisterPowerSettingNotification(power);power=nullptr;}
        if(energySaverPower){UnregisterPowerSettingNotification(energySaverPower);energySaverPower=nullptr;}
        if(window){WTSUnRegisterSessionNotification(window);DestroyWindow(window);window=nullptr;}
        if(wake){CloseHandle(wake);wake=nullptr;}
        if(actorFinished){CloseHandle(actorFinished);actorFinished=nullptr;}
        std::lock_guard<std::mutex> lock(queueMutex);jobs.clear();completions.clear();
    }
};
WallpaperSession::WallpaperSession(HINSTANCE instance,WallpaperSessionOptions options,Notify notify)
    :impl_(std::make_unique<Impl>(instance,std::move(options),std::move(notify))){}
WallpaperSession::~WallpaperSession(){Shutdown();}
bool WallpaperSession::Restore(){return impl_->Restore();}
void WallpaperSession::SetGameIdle(bool idle){
    const auto now=GetTickCount64();
    const auto until=impl_->gameIdleUntil.exchange(idle ? now+Impl::GameLeaseMs : 0);
    if ((until>now)!=idle && impl_->wake) SetEvent(impl_->wake);
}
bool WallpaperSession::SetPerformanceSettings(
    const application_settings::Preferences::PerformanceSettings& settings) {
    return impl_->SetPerformanceSettings(settings);
}
void WallpaperSession::SetWeather(int code,bool isDay){
    if(code<0||code>99)return;
    const bool changed=code!=impl_->weatherCode.load()||isDay!=impl_->weatherDay.load();
    impl_->weatherCode=code;impl_->weatherDay=isDay;
    if(changed)impl_->weatherPending=true;
    if(changed&&impl_->wake)SetEvent(impl_->wake);
}
bool WallpaperSession::SetBalancedMode(bool enabled){return impl_->SetBalancedMode(enabled);}
void WallpaperSession::HandlePage(const ui::WallpaperPageCommand& command,HWND owner) {
    if(impl_->stopping)return;
    if(command.action==Action::Cancel) {
        ++impl_->operationCancellation;impl_->cancel=true;
        impl_->Complete([self=impl_.get(),command]{self->Command(command,{},0);});
        return;
    }
    std::string path;
    if(command.action==Action::Import){if(impl_->options.verification)return;path=ChooseMedia(owner);if(path.empty())return;}
    const auto requestCancellation=impl_->operationCancellation.load();
    impl_->Enqueue([self=impl_.get(),command,path=std::move(path),requestCancellation]{
        self->Command(command,path,requestCancellation);
    });
}
void WallpaperSession::HandleDroppedFiles(std::vector<std::wstring> paths) {
    if(impl_->stopping||paths.empty())return;
    const auto requestCancellation=impl_->operationCancellation.load();
    std::vector<std::string> imported;
    imported.reserve(paths.size());
    for(const auto& path:paths) {
        // Keep invalid inputs in order so the worker reports the first error.
        imported.push_back(path.size()>32767?std::string{}:Utf8(path));
    }
    impl_->Enqueue([self=impl_.get(),imported=std::move(imported),requestCancellation]{
        self->ImportFiles(std::move(imported),requestCancellation);
    });
}
std::wstring WallpaperSession::State()const{return impl_->Snapshot();}
bool WallpaperSession::IsOfficialId(std::string_view id)const {
    if(!ui::ValidWallpaperId(id)||impl_->stopping)return false;
    std::lock_guard<std::mutex> lock(impl_->snapshotMutex);
    for(const auto* key:{"catalog","library"}) {
        const auto records=impl_->snapshot.find(key);
        if(records==impl_->snapshot.end()||!records->is_array())continue;
        for(const auto& item:*records)if(item.value("id",std::string{})==id&&
            (std::string_view(key)=="catalog"||item.value("official",false)))return true;
    }
    return false;
}
std::wstring WallpaperSession::MediaDirectory()const {
    return impl_->options.root.empty()?std::wstring{}:(fs::u8path(impl_->options.root)/"media").wstring();
}
bool WallpaperSession::HasWork()const{return impl_->work||impl_->initializing||impl_->pendingCommands!=0;}
void WallpaperSession::Shutdown(){impl_->Shutdown();}
}
