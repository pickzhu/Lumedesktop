// Real settings DOM -> WebView bridge -> DesktopApplication -> DockSession ->
// isolated preferences, including manager destruction/reopening. No user file
// is modified and no pinned fixture application is launched.
#include "apps/shell/desktop_application.h"
#include "platform/windows/dock/dock_sources.h"
#include "platform/windows/lume_window_ids.h"
#include "vendor/nlohmann/json.hpp"
#include <filesystem>
#include <fstream>
#include <cstring>
#include <iostream>
#include <string>

namespace {
using namespace lume;
bool passed=true;
void Check(bool ok,const char* why){if(!ok){passed=false;std::cerr<<"FAIL: "<<why<<'\n';}}
HWND DockWindow(){
    HWND found=nullptr;
    EnumThreadWindows(GetCurrentThreadId(),[](HWND hwnd,LPARAM data)->BOOL{
        wchar_t name[128]{};GetClassNameW(hwnd,name,128);
        if(std::wstring(name)==window_ids::DockIconsClass)*reinterpret_cast<HWND*>(data)=hwnd;
        return TRUE;
    },reinterpret_cast<LPARAM>(&found));
    return found;
}
nlohmann::json Read(const std::filesystem::path& path){
    std::ifstream input(path,std::ios::binary);
    if(!input)return {};
    return nlohmann::json::parse(input,nullptr,false);
}
struct Probe {
    shell::DesktopApplication* app=nullptr;
    std::filesystem::path preferences;
    std::vector<std::string> pinned;
    unsigned phase=0,snapshots=0,savedOff=0,savedOn=0;
    bool initialDefault=false,reopenedDisabled=false,summonOnly=false,summonFinished=false,acrylicOnly=false,acrylicSaved=false;
    bool enabled=false,showRunning=true,controlCenter=false;
    std::size_t visibleItems=0,pinnedCount=0;
    ULONGLONG deadline=0,closedAt=0;
    HWND dock=nullptr;
    void Message(const std::wstring& message){
        if(message.find(L"\"type\":\"dock-state\"")==std::wstring::npos)return;
        const auto state=nlohmann::json::parse(message);
        Check(state.contains("showRunning")&&state["showRunning"].is_boolean(),"host publishes a typed showRunning state");
        enabled=state.value("enabled",false);showRunning=state.value("showRunning",true);
        controlCenter=state.value("systemTray",false);
        visibleItems=state.value("visibleItems",std::size_t{0});pinnedCount=state.value("pinned",std::size_t{0});
        ++snapshots;
        if(acrylicOnly&&state.value("saved",false)&&state.value("material","")=="acrylic")acrylicSaved=true;
        if(summonOnly&&state.value("saved",false)&&state.value("summonMode",std::string{})=="edge"&&
           !state.value("summonEnabled",true))summonFinished=true;
        if(phase==0&&!state.value("saved",false)&&showRunning)initialDefault=true;
        if(phase==2&&!state.value("saved",false)&&!showRunning)reopenedDisabled=true;
        if(state.value("saved",false)){
            if(!showRunning)++savedOff;
            if(phase==2&&showRunning)++savedOn;
        }
    }
    void CheckStored(bool expected){
        const auto stored=Read(preferences);
        Check(stored.is_object()&&stored.contains("showRunning")&&stored.value("showRunning",!expected)==expected,
              "real WebView toggle writes the selected running-area value to disk");
        if(!stored.is_object())return;
        Check(!stored.value("animation",true) && stored.value("animateClose",false) &&
              stored.value("animationDuration",0)==400,"unmodified Dock animation settings survive reopening the native WebView");
        Check(!stored.value("runningPreview",true),"unmodified preview style survives reopening the native WebView");
        Check(stored.value("enabled",false)&&stored.value("controlCenter",false)&&stored.value("lumeVisible",false)&&
              stored.value("pinned",std::vector<std::string>{})==pinned,
              "running-area setting preserves enabled Dock preferences, control center and fixed application order");
    }
    void Tick(){
        if(GetTickCount64()>deadline){
            std::cerr<<"dock settings timeout phase="<<phase<<" snapshots="<<snapshots<<" savedOff="<<savedOff
                <<" savedOn="<<savedOn<<" manager="<<app->ManagerHandle()<<" showRunning="<<showRunning<<'\n';
            Check(false,"real Dock settings lifecycle finishes before deadline");app->Exit();return;
        }
        if(acrylicOnly){
            if(app->ManagerReady()&&acrylicSaved){
                const auto stored=Read(preferences);
                Check(stored.is_object()&&stored.value("acrylic",false)&&stored.value("pinned",std::vector<std::string>{})==pinned,
                      "Dock Acrylic is saved without changing the existing pins");
                phase=3;app->Exit();
            }
            return;
        }
        if(summonOnly){
            if(app->ManagerReady()&&summonFinished){
                const auto stored=Read(preferences);
                Check(stored.is_object()&&!stored.value("summonEnabled",true)&&
                    stored.value("summonMode",std::string{"shortcut"})=="edge"&&
                    stored.value("summonShortcutCode",1)==0,
                    "edge summon mode survives reopening while its shortcut value is preserved");
                phase=3;app->Exit();
            }
            return;
        }
        if(phase==0&&app->ManagerReady()&&savedOff){
            Check(initialDefault,"legacy preferences reach WebView with running area enabled by default");
            Check(enabled&&!showRunning&&controlCenter&&pinnedCount==pinned.size(),
                  "real settings click updates native state while retaining fixed controls");
            // Two pins, fixed Lume, launchpad, Start, Control Center, its
            // separator and the separate notification-area icon remain.
            Check(visibleItems==pinned.size()+6,"native Dock hides its running section and retains both fixed tray icons");
            dock=DockWindow();Check(dock&&IsWindow(dock),"Dock window remains alive with running area hidden");
            CheckStored(false);
            phase=1;app->CloseManager();closedAt=GetTickCount64();
        }else if(phase==1&&!app->ManagerHandle()&&GetTickCount64()-closedAt>1100){
            Check(dock&&IsWindow(dock),"closing settings preserves the running Dock session");
            phase=2;app->Open(shell::ManagerPage::Dock);
        }else if(phase==2&&app->ManagerReady()&&savedOn){
            Check(reopenedDisabled,"reopened real WebView receives the persisted disabled setting before the next click");
            Check(showRunning&&enabled&&controlCenter&&pinnedCount==pinned.size(),
                  "reopened settings switch restores the native running area");
            Check(visibleItems>pinned.size()+6,"manager's running Lume entry returns when running area is enabled");
            Check(DockWindow()==dock,"settings reopen and toggle reuse the same native Dock window");
            CheckStored(true);
            Check(!app->ClockRunning()&&!app->CalendarRunning(),"Dock settings do not enable unrelated widgets");
            phase=3;app->Exit();
        }
    }
};
Probe* current=nullptr;
void CALLBACK Tick(HWND,UINT,UINT_PTR,DWORD){if(current)current->Tick();}
}

int main(int argc,char** argv){
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    wchar_t executable[32768]{};GetModuleFileNameW(nullptr,executable,32768);
    const auto root=std::filesystem::path(executable).parent_path()/L"verification"/L"desktop-dock-settings"/
        std::to_wstring(GetCurrentProcessId());
    std::filesystem::create_directories(root);
    Probe probe;probe.preferences=root/L"dock.json";
    probe.acrylicOnly=argc==2&&std::strcmp(argv[1],"--acrylic-only")==0;
    probe.summonOnly=argc==2&&std::strcmp(argv[1],"--summon-only")==0;
    probe.pinned={"C:\\LumeDockSettingsFixture\\first.exe","C:\\LumeDockSettingsFixture\\second.exe"};
    dock::Preferences seed;seed.enabled=seed.transparent=true;seed.pinned=probe.pinned;
    seed.controlCenter=seed.lumeVisible=true;
    if(probe.summonOnly){seed.summonEnabled=true;seed.summonMode=dock::SummonMode::Edge;seed.summonShortcutCode=0;}
    std::string encoded;
    Check(dock::Encode(seed,encoded),"encode isolated Dock preferences");
    auto legacy=nlohmann::json::parse(encoded);legacy.erase("showRunning");legacy.erase("runningPreview");
    if(probe.summonOnly)legacy["summonMode"]="edge";
    {std::ofstream output(probe.preferences,std::ios::binary);output<<legacy.dump();}
    shell::DesktopApplicationOptions options;options.verification=true;
    options.clockPreferencesPath=(root/L"clock.json").u8string();
    options.calendarPreferencesPath=(root/L"calendar.json").u8string();
    options.performancePreferencesPath=(root/L"performance.json").u8string();
    options.spectrumPreferencesPath=(root/L"spectrum.json").u8string();
    options.almanacPreferencesPath=(root/L"almanac.json").u8string();
    options.weatherPreferencesPath=(root/L"weather.json").u8string();
    options.todayTodoPreferencesPath=(root/L"today-todo.json").u8string();
    options.dynamicIslandPreferencesPath=(root/L"island.json").u8string();
    options.organizerPreferencesPath=(root/L"organizer.json").u8string();
    options.desktopIconsPreferencesPath=(root/L"desktop-icons.json").u8string();
    options.minimizePreferencesPath=(root/L"minimize.json").u8string();
    options.diagnosticsPath=(root/L"diagnostics.json").u8string();
    options.applicationSettings.preferencesPath=(root/L"application-settings.json").u8string();
    options.wallpaperOptions.root=(root/L"wallpaper").u8string();
    options.radial.preferencesPath=(root/L"radial.json").u8string();
    options.radialVisible=options.notesVisible=options.minimizeVisible=false;
    options.dock.preferencesPath=probe.preferences.u8string();
    options.onMessage=[&](const auto& text){probe.Message(text);};
    options.readyScript=probe.acrylicOnly?LR"JS((()=>{
      let clicked=false;
      const timer=setInterval(()=>{
        const section=document.querySelector('[data-settings-scope="dock"]');
        const settings=section?.querySelector('[data-tab="settings"]');
        if(settings&&settings.getAttribute('aria-selected')!=='true'){settings.click();return;}
        const material=section?.querySelector('[data-dock-material="acrylic"]');
        if(!clicked&&material&&!material.disabled&&material.getAttribute('aria-disabled')!=='true'){
          clicked=true;
          material.click();
        }
      },40);
      window.addEventListener('beforeunload',()=>clearInterval(timer),{once:true});
    })();)JS":probe.summonOnly?LR"JS((()=>{
      let clicked=false;
      const act=()=>{
        const section=document.querySelector('[data-settings-scope="dock"]');
        if(!section)return;
        const settings=section.querySelector('[data-tab="settings"]');
        if(settings&&settings.getAttribute('aria-selected')!=='true'){settings.click();return;}
        const summon=section.querySelector('[data-action="dock-summon-enabled"]');
        const modes=section.querySelector('[data-dock-summon-mode-row]');
        const hint=section.querySelector('[data-dock-summon-edge-hint]');
        const shortcut=section.querySelector('.dock-summon-shortcut-row');
        const edge=section.querySelector('[data-dock-summon-mode="edge"]');
        if(!modes||!hint||!shortcut||!summon||summon.disabled||summon.getAttribute('aria-disabled')==='true')return;
        // The stored edge mode must render as the selected segment with its hint visible.
        if(hint.hidden||!edge||edge.getAttribute('aria-pressed')!=='true'||!shortcut.hidden)return;
        if(!clicked&&summon.getAttribute('aria-checked')==='true'){
          clicked=true;summon.click();
        }
      };
      const timer=setInterval(act,40);
      window.addEventListener('beforeunload',()=>clearInterval(timer),{once:true});
    })();)JS":LR"JS((()=>{
      let clicked=false;
      const act=()=>{
        if(clicked)return;
        const section=document.querySelector('[data-settings-scope="dock"]');
        if(!section)return;
        const settings=section.querySelector('[data-tab="settings"]');
        if(settings&&settings.getAttribute('aria-selected')!=='true'){settings.click();return;}
        const toggle=section.querySelector('[data-action="dock-show-running"]');
        if(!toggle||toggle.disabled||toggle.getAttribute('aria-disabled')==='true')return;
        // First visit changes the native default true to false; the recreated
        // WebView must read persisted false and changes it back to true.
        clicked=true;toggle.click();
      };
      const timer=setInterval(act,40);
      window.addEventListener('beforeunload',()=>clearInterval(timer),{once:true});
    })();)JS";
    shell::DesktopApplication app(GetModuleHandleW(nullptr),std::move(options));
    probe.app=&app;probe.deadline=GetTickCount64()+35000;current=&probe;
    app.Open(shell::ManagerPage::Dock);
    const auto timer=SetTimer(nullptr,0,40,Tick);Check(timer!=0,"create Dock lifecycle driver");
    if(!timer)return 1;
    const auto result=app.Run();KillTimer(nullptr,timer);current=nullptr;
    if(probe.acrylicOnly){
        Check(result==0&&probe.phase==3&&probe.acrylicSaved,"Dock Acrylic selection crosses the real WebView bridge");
        return passed?0:1;
    }
    if(probe.summonOnly){
        Check(result==0&&probe.phase==3&&probe.summonFinished,
              "legacy edge mode keeps the screen-edge summon selectable and persists the change");
        Check(!DockWindow()&&!app.ManagerHandle(),"application exit releases Dock and manager windows");
        return passed?0:1;
    }
    Check(result==0&&probe.phase==3&&probe.savedOff==1&&probe.savedOn==1,
          "two real settings visits each send one successful running-area change");
    Check(!DockWindow()&&!app.ManagerHandle(),"application exit releases Dock and manager windows");
    std::cout<<(passed?"PASS":"FAIL")<<" real Dock settings bridge, persistence, fixed items and manager reopen\n";
    return passed?0:1;
}
