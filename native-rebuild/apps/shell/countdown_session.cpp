#include "apps/shell/countdown_session.h"
#include "apps/shell/picker_graphics.h"
#include "apps/shell/widget_shell.h"
#include "platform/windows/countdown/countdown_view.h"
#include "platform/windows/widget_ui/LumeWidgetColorPicker.h"
#include "platform/windows/widget_ui/LumeWidgetMenu.h"
#include "vendor/nlohmann/json.hpp"
#include <utility>
namespace lume::shell {
using namespace platform::windows;
namespace {
constexpr UINT_PTR kTick=0x7102;
struct Stored { countdown::Event event; CountdownLook look; };
Stored Load(settings::IFileStore& files,const std::string& path){
    Stored stored;std::string text;
    if(path.empty()||!files.ReadBounded(path,8192,text))return stored;
    const auto json=nlohmann::json::parse(text,nullptr,false);
    if(!json.is_object())return stored;
    const auto number=[&](const char* key,int low,int high,int& out){
        const auto found=json.find(key);
        if(found!=json.end()&&found->is_number_integer()&&*found>=low&&*found<=high)out=found->get<int>();
    };
    if(const auto found=json.find("preset");found!=json.end()&&found->is_string())
        if(const auto preset=countdown::ParsePreset(found->get<std::string>()))stored.event.preset=*preset;
    if(const auto found=json.find("title");found!=json.end()&&found->is_string()){
        auto title=found->get<std::string>();if(title.size()<=countdown::kTitleLimit)stored.event.title=std::move(title);
    }
    number("date",0,countdown::kLatestDate,stored.event.date);
    if(const auto found=json.find("yearly");found!=json.end()&&found->is_boolean())stored.event.yearly=found->get<bool>();
    if(const auto found=json.find("countUp");found!=json.end()&&found->is_boolean())stored.event.countUp=found->get<bool>();
    if(const auto found=json.find("lunar");found!=json.end()&&found->is_boolean())stored.event.lunar=found->get<bool>();
    number("lunarMonth",1,12,stored.event.lunarMonth);number("lunarDay",1,30,stored.event.lunarDay);
    number("style",1,kCountdownStyles,stored.look.style);number("color",0,0xffffff,stored.look.color);number("alpha",0,255,stored.look.alpha);
    number("accent",0,0xffffff,stored.look.accent);number("accentAlpha",0,255,stored.look.accentAlpha);
    return stored;
}
bool Save(settings::IFileStore& files,const std::string& path,const Stored& stored){
    if(path.empty())return true;
    const nlohmann::json json{{"version",1},{"preset",std::string(countdown::PresetName(stored.event.preset))},{"title",stored.event.title},
        {"date",stored.event.date},{"yearly",stored.event.yearly},{"countUp",stored.event.countUp},{"lunar",stored.event.lunar},
        {"lunarMonth",stored.event.lunarMonth},{"lunarDay",stored.event.lunarDay},{"style",stored.look.style},{"color",stored.look.color},
        {"alpha",stored.look.alpha},{"accent",stored.look.accent},{"accentAlpha",stored.look.accentAlpha}};
    const auto pending=path+".tmp";
    if(files.Write(pending,json.dump())&&files.Rename(pending,path))return true;
    files.Remove(pending);return false;
}
calendar::Date LocalToday(){SYSTEMTIME now{};GetLocalTime(&now);return {now.wYear,now.wMonth,now.wDay};}
std::wstring Wide(const std::string& text){
    if(text.empty())return {};
    const int size=MultiByteToWideChar(CP_UTF8,0,text.data(),static_cast<int>(text.size()),nullptr,0);
    std::wstring wide(static_cast<std::size_t>(std::max(0,size)),L'\0');
    if(size>0)MultiByteToWideChar(CP_UTF8,0,text.data(),static_cast<int>(text.size()),wide.data(),size);
    return wide;
}
// A JSON string literal of UTF-16 text.
std::wstring Quoted(const std::wstring& text){
    std::wstring out=L"\"";
    for(const wchar_t ch:text){
        if(ch==L'"'||ch==L'\\'){out+=L'\\';out+=ch;}
        else if(ch<0x20){wchar_t code[8]{};swprintf_s(code,L"\\u%04x",static_cast<unsigned>(ch));out+=code;}
        else out+=ch;
    }
    return out+L"\"";
}
const std::vector<std::wstring> kStyleNames{L"样式一",L"样式二",L"样式三"};
}
struct CountdownSession::Impl{
    Impl(HINSTANCE instance,std::string path,Notify notify,std::function<void()> settings,settings::IFileStore* files):
        shell(instance,std::move(path),std::move(notify),std::move(settings),files,Ports()),
        filePath(shell.Path().empty()?std::string{}:shell.Path()+".event"),stored(Load(shell.Files(),filePath)){}
    WidgetShellPorts Ports(){
        WidgetShellPorts ports;
        ports.type="countdown";ports.windowTitle=L"Lume 倒数日";
        ports.enable=ui::PageCommand::CountdownEnable;ports.disable=ui::PageCommand::CountdownDisable;
        ports.liquid=ui::PageCommand::CountdownLiquidGlass;ports.frosted=ui::PageCommand::CountdownFrostedGlass;ports.none=ui::PageCommand::CountdownMaterialNone;ports.acrylic=ui::PageCommand::CountdownAcrylic;
        ports.reset=ui::PageCommand::CountdownReset;
        ports.scaleFirst=ui::PageCommand::CountdownScaleFirst;ports.scaleLast=ui::PageCommand::CountdownScaleLast;
        ports.draw=[this](WidgetCanvas& canvas,float w,float h){
            shownDay=today();DrawCountdown(canvas,w,h,countdown::Read(stored.event,shownDay),stored.look);
        };
        ports.menu=[this](HWND owner,POINT point,const widget::Preferences& prefs,bool canCreate){
            // The event is edited on the settings page.
            return LumeWidgetMenu::ShowPanel(owner,point,{},L"倒数日样式",kStyleNames,
                stored.look.style,prefs.frosted,prefs.locked,canCreate?L"新建倒数日":nullptr,prefs.transparent,true,prefs.acrylic);
        };
        ports.command=[this](UINT command){
            if(command>=LumeWidgetMenu::PanelStyleCommand&&command<LumeWidgetMenu::PanelStyleCommand+kCountdownStyles){
                const bool ok=ApplyStyle(static_cast<int>(command-LumeWidgetMenu::PanelStyleCommand)+1);shell.Notify_(!ok);
            }
        };
        ports.square=[this]{return CountdownIsSquare(stored.look.style);};
        ports.event=[this](HWND,UINT message,WPARAM w,LPARAM)->std::optional<LRESULT>{
            // Midnight, a clock change or a wake from sleep: the count is of days.
            if(message==WM_TIMER&&w!=kTick)return {};
            if(message==WM_TIMER||message==WM_TIMECHANGE||message==WM_POWERBROADCAST){
                if(!(today()==shownDay)){shell.Paint();shell.Notify_();}
                return message==WM_TIMER?std::optional<LRESULT>{0}:std::nullopt;
            }
            return {};
        };
        ports.running=[this](bool on){
            if(const HWND hwnd=shell.Handle()){if(on)SetTimer(hwnd,kTick,30000,nullptr);else KillTimer(hwnd,kTick);}
        };
        ports.extra=[this]{return Extra();};
        ports.resetOwn=[this]{
            auto next=stored;next.look.color=0xffffff;next.look.alpha=255;next.look.accent=CountdownLook{}.accent;next.look.accentAlpha=255;
            const bool saved=Store(next);shell.Paint();return saved;
        };
        return ports;
    }
    std::wstring Extra()const{
        const auto reading=countdown::Read(stored.event,today());
        return L",\"style\":\""+std::to_wstring(stored.look.style)+L"\",\"color\":\""+widget_session::ColorText(stored.look.color)+
            L"\",\"accent\":\""+widget_session::ColorText(stored.look.accent)+L"\",\"preset\":\""+
            Wide(std::string(countdown::PresetName(stored.event.preset)))+L"\",\"title\":"+Quoted(Wide(reading.title))+
            L",\"date\":"+std::to_wstring(reading.set?calendar::DaysSinceUnixEpoch(reading.target):0)+
            L",\"yearly\":"+(stored.event.yearly?L"true":L"false")+L",\"mode\":\""+(stored.event.countUp?L"up":L"down")+L"\""+
            L",\"lunar\":"+(stored.event.lunar?L"true":L"false")+L",\"lunarMonth\":"+std::to_wstring(stored.event.lunarMonth)+
            L",\"lunarDay\":"+std::to_wstring(stored.event.lunarDay)+L",\"days\":"+std::to_wstring(reading.set?reading.days:0)+
            L",\"set\":"+(reading.set?L"true":L"false");
    }
    bool Store(const Stored& next){
        if(!countdown::Valid(next.event)||!Save(shell.Files(),filePath,next)){shell.SetError(L"save");return false;}
        stored=next;shell.SetError({});return true;
    }
    bool ApplyStyle(int style){
        if(style==stored.look.style)return true;
        const bool shape=CountdownIsSquare(style)!=CountdownIsSquare(stored.look.style);
        auto next=stored;next.look.style=style;
        if(!Store(next))return false;
        if(shape)return shell.Refit();
        shell.Paint();return true;
    }
    bool ApplyEvent(const countdown::Event& event){
        auto next=stored;next.event=event;
        const bool saved=Store(next);shell.Paint();return saved;
    }
    // The title and date editor; what it saves makes the event a custom one.
    void Edit(HWND owner){
        if(shell.Busy()||!editor||!owner||!IsWindow(owner))return;
        auto current=stored.event;
        // A holiday opens on its own title and next date, ready to be changed.
        const auto reading=countdown::Read(current,today());
        current.title=reading.title;if(reading.set)current.date=calendar::DaysSinceUnixEpoch(reading.target);
        editor(owner,current,[this](std::string title,int date){
            if(shell.Busy())return false;
            auto event=stored.event;event.preset=countdown::Preset::Custom;
            if(title.size()>countdown::kTitleLimit)return false;
            // The editor picks a Gregorian day, so a lunar choice no longer applies.
            event.lunar=false;
            event.title=std::move(title);event.date=date;
            const bool saved=ApplyEvent(event);shell.Notify_(!saved);return saved;
        });
    }
    std::optional<std::wstring> Pick(HWND owner,bool accent){
        if(shell.Busy()||!owner||!IsWindow(owner))return shell.State();
        PickerGraphics graphics;
        int& rgb=accent?stored.look.accent:stored.look.color;int& alpha=accent?stored.look.accentAlpha:stored.look.alpha;
        LumeWidgetColor color{static_cast<BYTE>((rgb>>16)&255),static_cast<BYTE>((rgb>>8)&255),static_cast<BYTE>(rgb&255),static_cast<BYTE>(alpha)};
        if(!graphics.Ready()||!LumeWidgetColorPicker::Show(owner,color,RGB(255,255,255))||shell.Busy())return shell.State();
        auto next=stored;
        (accent?next.look.accent:next.look.color)=(color.red<<16)|(color.green<<8)|color.blue;
        (accent?next.look.accentAlpha:next.look.alpha)=color.alpha;
        const bool saved=Store(next);shell.Paint();return shell.State(true,saved);
    }
    std::optional<std::wstring> HandlePage(ui::PageCommand command,HWND owner){
        using C=ui::PageCommand;
        if(shell.Busy())return {};
        const auto in=[&](C first,C last){return command>=first&&command<=last;};
        const auto offset=[&](C first){return static_cast<int>(command)-static_cast<int>(first);};
        if(in(C::CountdownStyleFirst,C::CountdownStyleLast))return shell.State(true,ApplyStyle(offset(C::CountdownStyleFirst)+1));
        if(command==C::CountdownColor)return Pick(owner,false);
        if(command==C::CountdownAccent)return Pick(owner,true);
        if(command==C::CountdownEdit){Edit(owner);return shell.State();}
        auto event=stored.event;
        if(in(C::CountdownPresetFirst,C::CountdownPresetLast)){
            const auto preset=static_cast<countdown::Preset>(offset(C::CountdownPresetFirst));
            if(preset==countdown::Preset::Custom&&event.preset!=countdown::Preset::Custom){
                // From a holiday to an event of one's own: start from that holiday.
                const auto reading=countdown::Read(event,today());
                event.title=reading.title;if(reading.set)event.date=calendar::DaysSinceUnixEpoch(reading.target);
            }
            event.preset=preset;
            if(preset!=countdown::Preset::Custom){event.countUp=false;event.lunar=false;}  // A holiday is always counted down to.
        }
        else if(in(C::CountdownDateFirst,C::CountdownDateLast)){event.preset=countdown::Preset::Custom;event.date=offset(C::CountdownDateFirst);event.lunar=false;
            if(event.title.empty())event.title=countdown::Read(stored.event,today()).title;}
        else if(command==C::CountdownLunarOn){
            // Keep the day currently shown when the calendar is switched, so the
            // countdown does not jump to an unrelated date.
            const auto reading=countdown::Read(stored.event,today());
            const auto day=reading.set?reading.target:today();
            event.preset=countdown::Preset::Custom;event.countUp=false;event.lunar=true;
            // A lunar day has no year: it always repeats, and the settings page
            // keeps the yearly switch on and read-only.
            event.yearly=true;
            if(const auto lunar=countdown::detail::LunarOf(day)){event.lunarMonth=lunar->first;event.lunarDay=lunar->second;}
            if(event.title.empty())event.title=reading.title;
        }
        else if(command==C::CountdownLunarOff)event.lunar=false;
        else if(in(C::CountdownLunarDateFirst,C::CountdownLunarDateLast)){
            const int value=offset(C::CountdownLunarDateFirst)+101;
            const int month=value/100,day=value%100;
            if(month<1||month>12||day<1||day>30)return shell.State();
            event.preset=countdown::Preset::Custom;event.countUp=false;event.lunar=true;
            event.lunarMonth=month;event.lunarDay=day;
            if(event.title.empty())event.title=countdown::Read(stored.event,today()).title;
        }
        else if(command==C::CountdownYearlyOn||command==C::CountdownYearlyOff){
            // The lunar calendar stores only month and day, so the countdown
            // always repeats; the visible switch is read-only in that mode.
            if(event.lunar)return shell.State();
            event.yearly=command==C::CountdownYearlyOn;
        }
        else if(command==C::CountdownCountUpOn||command==C::CountdownCountUpOff){
            event.countUp=command==C::CountdownCountUpOn;
            if(event.countUp&&event.preset!=countdown::Preset::Custom){
                // Counting up is of a day of one's own: it starts from today.
                event.preset=countdown::Preset::Custom;event.title=u8"纪念日";event.date=calendar::DaysSinceUnixEpoch(today());
            }
        }
        else return shell.HandlePage(command);
        return shell.State(true,ApplyEvent(event));
    }
    std::function<calendar::Date()> today=&LocalToday;
    calendar::Date shownDay{};
    Editor editor;
    WidgetShell shell;
    std::string filePath;Stored stored;
};
CountdownSession::CountdownSession(HINSTANCE instance,std::string path,Notify notify,std::function<void()> settings,settings::IFileStore* files):
    impl_(std::make_unique<Impl>(instance,std::move(path),std::move(notify),std::move(settings),files)){}
CountdownSession::~CountdownSession(){impl_->shell.Shutdown();}
bool CountdownSession::Restore(){return impl_->shell.Restore();}
void CountdownSession::SetMaterialSelectionHandler(MaterialSelectionHandler handler){impl_->shell.SetMaterialSelectionHandler(std::move(handler));}
void CountdownSession::SetCreateHandler(std::function<void()> handler){impl_->shell.SetCreateHandler(std::move(handler));}
void CountdownSession::SetGlassScope(uint32_t scope){impl_->shell.SetGlassScope(scope);}
void CountdownSession::SetEditor(Editor editor){impl_->editor=std::move(editor);}
std::optional<std::wstring> CountdownSession::HandlePage(ui::PageCommand command,HWND owner){return impl_->HandlePage(command,owner);}
std::wstring CountdownSession::State()const{return impl_->shell.State();}
void CountdownSession::Shutdown(){impl_->shell.Shutdown();}
bool CountdownSession::Running()const{return impl_->shell.Running();}
HWND CountdownSession::Handle()const{return impl_->shell.Handle();}
const widget::Preferences& CountdownSession::Snapshot()const{return impl_->shell.Preferences();}
const countdown::Event& CountdownSession::Event()const{return impl_->stored.event;}
void CountdownSession::SetTodayForTest(std::function<calendar::Date()> day){if(day)impl_->today=std::move(day);}
}
