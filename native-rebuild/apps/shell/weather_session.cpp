#include "apps/shell/weather_session.h"
#include "platform/windows/local_settings_file_store.h"
#include "platform/windows/weather/weather_backend.h"
#include "platform/windows/weather/weather_view.h"
#include "platform/windows/weather/weather_tooltip.h"
#include "platform/windows/widget_ui/native_widget_window.h"
#include "platform/windows/widget_ui/LumeWidgetMenu.h"
#include "vendor/nlohmann/json.hpp"
#include <shellapi.h>
#include <optional>
#include <string>
#include <atomic>
#include <filesystem>
#include <utility>

namespace lume::shell {
using namespace platform::windows;
namespace {
WeatherBackendFactory DefaultBackend(const std::string& path,const weather::Clock& clock){
    std::filesystem::path directory;
    if(!path.empty())directory=std::filesystem::u8path(path).parent_path();
    return [directory,clock]{
        WeatherBackendOptions options;options.clock=clock;
        if(!directory.empty())options.cache=LocalWeatherCache(directory);
        return CreateWeatherBackend(std::move(options));
    };
}
// Whether Windows lets desktop apps use location (the settings the page links
// to): device-wide switch, the user's switch and "let desktop apps access".
const char* SystemLocationAccess(){
    const auto read=[](HKEY root,const wchar_t* path)->std::optional<std::wstring>{
        wchar_t value[16]{};DWORD size=sizeof(value);
        if(RegGetValueW(root,path,L"Value",RRF_RT_REG_SZ,nullptr,value,&size)!=ERROR_SUCCESS)return {};
        return std::wstring(value);
    };
    constexpr wchar_t store[]=L"Software\\Microsoft\\Windows\\CurrentVersion\\CapabilityAccessManager\\ConsentStore\\location";
    constexpr wchar_t desktop[]=L"Software\\Microsoft\\Windows\\CurrentVersion\\CapabilityAccessManager\\ConsentStore\\location\\NonPackaged";
    const auto device=read(HKEY_LOCAL_MACHINE,store),user=read(HKEY_CURRENT_USER,store),apps=read(HKEY_CURRENT_USER,desktop);
    if((device&&*device==L"Deny")||(user&&*user==L"Deny")||(apps&&*apps==L"Deny"))return "off";
    if(!device&&!user&&!apps)return "unknown";
    return "on";
}
const char* DataError(weather::ProviderError error){
    switch(error){
        case weather::ProviderError::None:return "";
        case weather::ProviderError::InvalidLocation:return "location";
        case weather::ProviderError::Unavailable:return "unavailable";
        case weather::ProviderError::RetryDelayed:return "retry-delayed";
        case weather::ProviderError::Cancelled:return "cancelled";
    }
    return "unavailable";
}
}
struct WeatherSession::Impl {
    Impl(HINSTANCE instance,std::string path,Notify notify,std::function<void()> settings,
         settings::IFileStore* files,WeatherBackendFactory factory,weather::Clock clock):
        instance(instance),path(std::move(path)),notify(std::move(notify)),openSettings(std::move(settings)),
        store(files?*files:localFiles),loaded(store.Load(this->path)),prefs(loaded.value),
        runtimeCity(prefs.city),
        window(instance,L"Lume 天气",weather::WindowLimits,WithMenu(lume::platform::windows::WithGlassScope(WidgetWindowPorts{
            [this](WidgetCanvas& canvas,float w,float h){DrawWeather(canvas,w,h,reading,DisplayCity(),prefs.style);tooltip.Resize(w,h,prefs.style);},
            [this](WidgetAction action,const auto& bounds){Native(action,bounds);},
            [this]{Updated();},
            [this]{if(!stopped&&!applying&&this->notify)this->notify(State(),false);},
            [this](HWND,UINT message,WPARAM w,LPARAM)->std::optional<LRESULT>{
                if(!stopped&&message==WM_KEYDOWN&&w==VK_F5){Refresh();return 0;}
                return {};
            },
            {},
            {},
            true
        },lume::platform::windows::glass_scope::Weather))),
        worker(factory?std::move(factory):DefaultBackend(this->path,clock?clock:weather::Clock{WeatherNow}),
            [this]{
                const auto hwnd=target.load();
                if(hwnd&&!pending.exchange(true)&&!PostMessageW(hwnd,NativeWidgetWindow::UpdateMessage,0,0))pending=false;
            },clock?std::move(clock):weather::Clock{WeatherNow}){}
    ~Impl(){Shutdown();}
    std::wstring State(bool applied=false,bool saved=false)const{
        const auto material=window.MaterialState();
        const char* status=material==WidgetMaterialState::Ready?"native-ready":material==WidgetMaterialState::Starting?"native-starting":
            material==WidgetMaterialState::Detached?"inactive":"transparent-fallback";
        const char* load=loaded.state==widget::LoadState::Loaded?"loaded":loaded.state==widget::LoadState::Recovered?"recovered":
            loaded.state==widget::LoadState::Failed?"failed":"fresh";
        nlohmann::json value{
            {"version",1},{"type","weather-state"},{"enabled",prefs.window.enabled},{"running",Running()},
            {"locked",prefs.window.locked},{"material",prefs.window.transparent?"none":prefs.window.acrylic?"acrylic":prefs.window.frosted?"frosted-glass":"liquid-glass"},
            {"materialStatus",status},{"loadStatus",load},{"error",error},{"city",prefs.city},{"style",std::to_string(prefs.style)},
            {"width",prefs.window.width},{"height",prefs.window.height},{"result",applied?"applied":"snapshot"},{"saved",saved},
            {"loading",reading.loading},{"weatherError",DataError(reading.error)},{"cacheWriteFailed",reading.cacheWriteFailed},
            {"hasWeather",reading.snapshot.has_value()},{"systemLocation",SystemLocationAccess()}
        };
        if(prefs.place){
            value["place"]=nlohmann::json{{"name",prefs.place->name},{"latitude",prefs.place->latitude},
                {"longitude",prefs.place->longitude},{"timezone",prefs.place->timezone}};
        }
        if(reading.snapshot){
            const auto& data=*reading.snapshot;
            value["source"]=data.source==weather::Source::Qweather?"qweather":
                data.source==weather::Source::OpenMeteo?"open-meteo":"met-norway";
            value["fetchedAt"]=data.updatedAt;value["sourceUpdatedAt"]=data.sourceUpdatedAt;
            value["validAt"]=data.validAt;value["remainingDay"]=data.remainingDay;
            if(data.approximateLocation)value["approximateLocation"]=true;
        }
        return WeatherText(value.dump());
    }
    bool Running()const{return window.Handle()!=nullptr&&worker.Running();}
    // The widget paints the typed place name until the first forecast arrives;
    // afterwards the snapshot's own city name takes over.
    std::string_view DisplayCity()const{
        if(runtimeCity==weather::CustomCityId&&runtimePlace)return runtimePlace->name;
        return runtimeCity;
    }
    static LRESULT CALLBACK Dispatch(HWND hwnd,UINT message,WPARAM w,LPARAM l){
        auto* self=reinterpret_cast<Impl*>(GetWindowLongPtrW(hwnd,GWLP_USERDATA));
        if(message==WM_NCCREATE){
            self=static_cast<Impl*>(reinterpret_cast<CREATESTRUCTW*>(l)->lpCreateParams);
            SetWindowLongPtrW(hwnd,GWLP_USERDATA,reinterpret_cast<LONG_PTR>(self));
        }
        if(self&&message==NativeWidgetWindow::UpdateMessage){self->Updated();return 0;}
        return DefWindowProcW(hwnd,message,w,l);
    }
    bool EnsureReceiver(){
        if(receiver)return true;
        WNDCLASSEXW cls{};cls.cbSize=sizeof(cls);cls.hInstance=instance;cls.lpfnWndProc=Dispatch;
        cls.lpszClassName=L"LumeWeatherDataReceiver";
        if(!RegisterClassExW(&cls)&&GetLastError()!=ERROR_CLASS_ALREADY_EXISTS)return false;
        receiver=CreateWindowExW(0,cls.lpszClassName,L"",0,0,0,0,0,HWND_MESSAGE,nullptr,instance,this);
        return receiver!=nullptr;
    }
    void StopWidget(){tooltip.Stop();window.Stop();}
    void StopRuntime(){
        target=nullptr;worker.Stop();pending=false;
        const auto hwnd=receiver;MSG message{};
        if(hwnd)while(PeekMessageW(&message,hwnd,NativeWidgetWindow::UpdateMessage,NativeWidgetWindow::UpdateMessage,PM_REMOVE)){}
        reading={};StopWidget();
        if(receiver){DestroyWindow(receiver);receiver=nullptr;}
    }
    bool Runtime(const weather::Preferences& value){
        const bool samePlace=runtimePlace.has_value()==value.place.has_value()&&
            (!value.place||(runtimePlace->name==value.place->name&&
                runtimePlace->latitude==value.place->latitude&&
                runtimePlace->longitude==value.place->longitude&&
                runtimePlace->timezone==value.place->timezone));
        if(!value.window.enabled&&!sharedConsumer){StopRuntime();runtimeCity=value.city;runtimePlace=value.place;return window.Configure(value.window);}
        // Clear old-city data before Configure can paint the new window state.
        if(runtimeCity!=value.city||!samePlace||!worker.Running()){
            reading={};reading.loading=true;runtimeCity=value.city;runtimePlace=value.place;
        }
        if(value.window.enabled){
            if(!window.Configure(value.window)||!window.Start())return false;
            // The hover tooltip is optional, as on the calendar; a refused
            // tooltip window must not turn the whole widget off.
            if(tooltip.Attach(window.Handle()))tooltip.Update(reading);
        }else{
            StopWidget();if(!window.Configure(value.window))return false;
        }
        if(!EnsureReceiver()){StopRuntime();return false;}
        target=receiver;
        if(!worker.Start(value.city,value.place)){StopRuntime();return false;}
        return true;
    }
    bool SetSharedConsumer(bool active){
        if(stopped)return false;
        if(sharedConsumer==active)return true;
        const bool previous=sharedConsumer;sharedConsumer=active;
        if(!Runtime(prefs)){sharedConsumer=previous;Runtime(prefs);return false;}
        if(error=="runtime")error.clear();  // a failed startup has recovered
        if(notify)notify(State(),false);
        return true;
    }
    bool Restore(){
        if(stopped)return false;
        applying=true;const bool ok=Runtime(prefs);applying=false;
        if(!ok){const bool layer=window.PlacementFailed();StopRuntime();error=layer?"layer":"runtime";}
        return ok;
    }
    bool Apply(weather::Preferences next){
        if(stopped||applying)return false;
        applying=true;const auto previous=prefs;
        if(!Runtime(next)){
            const bool layer=window.PlacementFailed();
            const bool rollback=Runtime(previous);error=layer?"layer":rollback?"runtime":"rollback";applying=false;return false;
        }
        if(next.window.enabled)next.window=widget::Clamped(window.PreferredBounds(),weather::WindowLimits);
        if(!store.Save(path,next)){
            const bool rollback=Runtime(previous);error=rollback?"save":"rollback";applying=false;return false;
        }
        prefs=std::move(next);loaded.state=widget::LoadState::Loaded;error.clear();applying=false;return true;
    }
    void Refresh(){
        if(stopped||applying||(!window.Handle()&&!sharedConsumer))return;
        // Also permits recovery if backend construction failed asynchronously.
        // A hand-entered place must be re-started with its coordinates; starting
        // with the bare "custom" id would drop them and fall back to location.
        if(!worker.Running()&&!worker.Start(runtimeCity,runtimePlace))return;
        worker.Refresh();reading=worker.Latest();tooltip.Update(reading);window.Paint();
        if(notify)notify(State(),false);
    }
    std::optional<std::wstring> HandlePage(ui::PageCommand command){
        if(stopped||applying)return {};
        if(command==ui::PageCommand::Ready)return State();
        if(command==ui::PageCommand::WeatherRefresh){Refresh();return State();}
        if(command==ui::PageCommand::WeatherLocationSettings){
            // Opens Windows' location privacy page; the user decides there.
            ShellExecuteW(nullptr,L"open",L"ms-settings:privacy-location",nullptr,nullptr,SW_SHOWNORMAL);
            return State();
        }
        if(command>=ui::PageCommand::WeatherScaleFirst&&command<=ui::PageCommand::WeatherScaleLast){
            const int percent=widget::MinScalePercent+static_cast<int>(command)-static_cast<int>(ui::PageCommand::WeatherScaleFirst);
            auto next=prefs;
            next.window=widget::Scaled(next.window,percent,weather::WindowLimits.defaultWidth,weather::WindowLimits);
            const bool saved=Apply(std::move(next));
            if(saved&&window.Handle())window.Paint();
            return State(true,saved);
        }
        auto next=prefs;
        using ui::PageCommand;
        if(command>=PageCommand::WeatherSearchCityFirst&&command<=PageCommand::WeatherSearchCityLast){
            const auto index=static_cast<int>(command)-static_cast<int>(PageCommand::WeatherSearchCityFirst);
            auto city=weather::SearchCityId(static_cast<std::size_t>(index));
            if(!city)return {};
            next.city=std::move(*city);
        }else switch(command){
            case PageCommand::WeatherEnable:next.window.enabled=true;break;
            case PageCommand::WeatherDisable:next.window.enabled=false;break;
            case PageCommand::WeatherLiquidGlass:next.window.acrylic=false;next.window.frosted=false;next.window.transparent=false;break;
            case PageCommand::WeatherFrostedGlass:next.window.acrylic=false;next.window.frosted=true;next.window.transparent=false;break;
            case PageCommand::WeatherAcrylic:next.window.acrylic=true;next.window.frosted=false;next.window.transparent=false;break;
            case PageCommand::WeatherMaterialNone:next.window.acrylic=false;next.window.frosted=false;next.window.transparent=true;break;
            case PageCommand::WeatherReset:next=weather::Preferences{};next.window.enabled=prefs.window.enabled;break;
            case PageCommand::WeatherCityAuto:next.city="auto";next.place.reset();break;
            case PageCommand::WeatherCityBeijing:next.city="beijing";next.place.reset();break;
            case PageCommand::WeatherCityShanghai:next.city="shanghai";next.place.reset();break;
            case PageCommand::WeatherCityGuangzhou:next.city="guangzhou";next.place.reset();break;
            case PageCommand::WeatherCityShenzhen:next.city="shenzhen";next.place.reset();break;
            case PageCommand::WeatherCityHangzhou:next.city="hangzhou";next.place.reset();break;
            case PageCommand::WeatherCityChengdu:next.city="chengdu";next.place.reset();break;
            case PageCommand::WeatherCityWuhan:next.city="wuhan";next.place.reset();break;
            case PageCommand::WeatherCityNanjing:next.city="nanjing";next.place.reset();break;
            case PageCommand::WeatherCityZhengzhou:next.city="zhengzhou";next.place.reset();break;
            case PageCommand::WeatherStyle1:next.style=1;break;
            case PageCommand::WeatherStyle2:next.style=2;break;
            case PageCommand::WeatherStyle3:next.style=3;break;
            case PageCommand::WeatherStyle4:next.style=4;break;
            default:return {};
        }
        const bool saved=Apply(std::move(next));if(saved&&window.Handle())window.Paint();return State(true,saved);
    }
    std::optional<std::wstring> HandlePlace(weather::Location place){
        if(stopped||applying||!weather::ValidPlace(place))return {};
        auto next=prefs;next.city=weather::CustomCityId;next.place=std::move(place);
        const bool saved=Apply(std::move(next));if(saved&&window.Handle())window.Paint();return State(true,saved);
    }
    // The right-click menu also lists the four styles, as the settings page does.
    WidgetWindowPorts WithMenu(WidgetWindowPorts ports){
        ports.menu=[this](HWND owner,POINT point,const widget::Preferences& appearance){
            return LumeWidgetMenu::ShowWeather(owner,point,prefs.style,appearance.frosted,appearance.locked,create?L"新建天气":nullptr,appearance.transparent,true,appearance.acrylic,prefs.city);
        };
        ports.command=[this](UINT command,const widget::Preferences&){
            if(stopped||applying)return;
            if(const auto city=LumeWidgetMenu::WeatherLocationFromCommand(command)){
                auto next=prefs;next.city=*city;
                const bool ok=Apply(std::move(next));if(ok&&window.Handle())window.Paint();if(notify)notify(State(ok,ok),!ok);return;
            }
            if(command<LumeWidgetMenu::WeatherStyleCommand||command>LumeWidgetMenu::WeatherStyleCommand+3)return;
            auto next=prefs;next.style=static_cast<int>(command-LumeWidgetMenu::WeatherStyleCommand)+1;
            const bool ok=Apply(std::move(next));if(ok&&window.Handle())window.Paint();if(notify)notify(State(),!ok);
        };
        return ports;
    }
    void Native(WidgetAction action,const widget::Preferences& bounds){
        if(stopped||applying)return;
        if(action==WidgetAction::Create){if(const auto another=create)another();return;}
        const auto request=materialSelection;
        if(request&&(action==WidgetAction::Liquid||action==WidgetAction::Frosted||action==WidgetAction::Transparent||action==WidgetAction::Acrylic)){
            request(action==WidgetAction::Transparent?ui::PageCommand::WeatherMaterialNone:
                action==WidgetAction::Liquid?ui::PageCommand::WeatherLiquidGlass:action==WidgetAction::Acrylic?ui::PageCommand::WeatherAcrylic:ui::PageCommand::WeatherFrostedGlass,window.Handle());return;
        }
        if(action==WidgetAction::Settings){if(openSettings)openSettings();return;}
        if(action==WidgetAction::Refresh){Refresh();return;}
        auto next=prefs;
        switch(action){
            case WidgetAction::Close:next.window.enabled=false;break;
            case WidgetAction::Lock:next.window.locked=!next.window.locked;break;
            case WidgetAction::Liquid:next.window.acrylic=false;next.window.frosted=false;next.window.transparent=false;break;
            case WidgetAction::Frosted:next.window.acrylic=false;next.window.frosted=true;next.window.transparent=false;break;
            case WidgetAction::Acrylic:next.window.acrylic=true;next.window.frosted=false;next.window.transparent=false;break;
            case WidgetAction::Transparent:next.window.acrylic=false;next.window.frosted=false;next.window.transparent=true;break;
            case WidgetAction::Solid:return;
            case WidgetAction::Reset:next=weather::Preferences{};next.window.enabled=prefs.window.enabled;break;
            case WidgetAction::Bounds:next.window=bounds;break;
            case WidgetAction::Settings:case WidgetAction::Refresh:case WidgetAction::Create:return;
        }
        const bool ok=Apply(std::move(next));if(ok&&window.Handle())window.Paint();if(notify)notify(State(),!ok);
    }
    void Updated(){
        pending=false;if(stopped||!receiver)return;
        reading=worker.Latest();
        if(reading.snapshot&&reading.snapshot->cityId!=runtimeCity)reading.snapshot.reset();
        tooltip.Update(reading);window.Paint();if(!applying&&notify)notify(State(),false);
    }
    void Shutdown(){if(stopped)return;stopped=true;StopRuntime();}
    HINSTANCE instance;HWND receiver=nullptr;
    std::string path;Notify notify;std::function<void()> openSettings;MaterialSelectionHandler materialSelection;
    std::function<void()> create;
    LocalSettingsFileStore localFiles;weather::PreferencesStore store;
    weather::LoadedPreferences loaded;weather::Preferences prefs;
    std::string runtimeCity,error;std::optional<weather::Location> runtimePlace;WeatherReading reading;
    bool stopped=false,applying=false,sharedConsumer=false;
    std::atomic<HWND> target{nullptr};std::atomic<bool> pending{false};
    WeatherTooltip tooltip;NativeWidgetWindow window;WeatherWorker worker;
};
WeatherSession::WeatherSession(HINSTANCE instance,std::string path,Notify notify,std::function<void()> settings,
    settings::IFileStore* files,WeatherBackendFactory factory,weather::Clock clock):
    impl_(std::make_unique<Impl>(instance,std::move(path),std::move(notify),std::move(settings),files,std::move(factory),std::move(clock))){}
WeatherSession::~WeatherSession()=default;
bool WeatherSession::Restore(){return impl_->Restore();}
void WeatherSession::SetMaterialSelectionHandler(MaterialSelectionHandler handler){impl_->materialSelection=std::move(handler);}
void WeatherSession::SetCreateHandler(std::function<void()> handler){impl_->create=std::move(handler);}
void WeatherSession::SetGlassScope(uint32_t scope){impl_->window.SetGlassScope(scope);}
bool WeatherSession::SetSharedConsumer(bool active){return impl_->SetSharedConsumer(active);}
std::optional<std::wstring> WeatherSession::HandlePage(ui::PageCommand command){return impl_->HandlePage(command);}
std::optional<std::wstring> WeatherSession::HandlePlace(weather::Location place){return impl_->HandlePlace(std::move(place));}
std::wstring WeatherSession::State()const{return impl_->State();}
void WeatherSession::Shutdown(){impl_->Shutdown();}
bool WeatherSession::Running()const{return impl_->Running();}
HWND WeatherSession::Handle()const{return impl_->window.Handle();}
const weather::Preferences& WeatherSession::Snapshot()const{return impl_->prefs;}
WeatherReading WeatherSession::Reading()const{return impl_->reading;}
}
