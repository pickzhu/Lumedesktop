// The tomato timer and the countdown: their rules, and their sessions with a
// real widget window.
#include "apps/shell/countdown_session.h"
#include "apps/shell/pomodoro_session.h"
#include <cstdlib>
#include <iostream>
#include <map>
#include <objbase.h>
namespace {
void Expect(bool ok,const char* message){if(!ok){std::cerr<<"FAIL: "<<message<<'\n';std::exit(1);}}
bool Has(const std::wstring& text,const wchar_t* part){return text.find(part)!=std::wstring::npos;}
class Files:public lume::settings::IFileStore{
public:
    bool Read(const std::string& p,std::string& out)const override{auto i=values.find(p);if(i==values.end())return false;out=i->second;return true;}
    bool Exists(const std::string& p)const override{return values.count(p)!=0;}
    bool Write(const std::string& p,const std::string& text)override{if(fail)return false;values[p]=text;return true;}
    bool Rename(const std::string& a,const std::string& b)override{if(fail||!values.count(a))return false;values[b]=values[a];values.erase(a);return true;}
    bool Remove(const std::string& p)override{values.erase(p);return true;}
    std::map<std::string,std::string> values;bool fail=false;
};
lume::ui::PageCommand Plus(lume::ui::PageCommand first,int offset){return static_cast<lume::ui::PageCommand>(static_cast<int>(first)+offset);}
void TimerRules(){
    using namespace lume::pomodoro;
    Timer timer;const std::int64_t minute=60000;
    auto s=timer.State();
    Expect(s.phase==Phase::Focus&&!s.running&&s.round==1&&s.remaining==25*minute&&s.Progress()==0,"a new timer waits at the start of the first focus session");
    timer.Start(1000);
    Expect(!timer.Advance(1000+10*minute)&&timer.State().remaining==15*minute,"ten minutes in, fifteen are left");
    timer.Pause(1000+10*minute);
    Expect(!timer.Advance(1000+60*minute)&&timer.State().remaining==15*minute,"a paused timer does not run");
    timer.Start(2000);
    Expect(timer.Advance(2000+15*minute),"the focus session ends");
    s=timer.State();
    Expect(s.phase==Phase::ShortBreak&&s.completed==1&&s.running&&s.remaining==5*minute&&s.round==1,"a short break follows, started by itself, and one tomato is counted");
    Expect(timer.Advance(2000+20*minute)&&timer.State().phase==Phase::Focus&&timer.State().round==2,"then the second round");
    // Skipping ends a phase without counting it.
    timer.Skip(0);
    Expect(timer.State().phase==Phase::ShortBreak&&timer.State().completed==1,"a skipped focus session is not a tomato");
    timer.Skip(0);timer.Skip(0);timer.Skip(0);timer.Skip(0);
    Expect(timer.State().phase==Phase::LongBreak&&timer.State().round==4&&timer.State().remaining==15*minute,"after the fourth focus session comes the long break");
    timer.Skip(0);
    Expect(timer.State().phase==Phase::Focus&&timer.State().round==1,"and after it the first round again");
    // A machine asleep for hours ends one phase, not several.
    Timer sleeper;sleeper.Start(0);
    Expect(sleeper.Advance(500*minute)&&sleeper.State().phase==Phase::ShortBreak&&sleeper.State().completed==1&&sleeper.State().remaining==5*minute,
        "a long sleep ends only the phase that was running");
    Settings manual;manual.autoStart=false;manual.focusMinutes=1;
    Timer waiting(manual);waiting.Start(0);
    Expect(waiting.Advance(minute)&&!waiting.State().running&&waiting.State().phase==Phase::ShortBreak,"without auto start the next phase waits");
    // New lengths keep the time already spent.
    Timer changed;changed.Start(0);changed.Advance(10*minute);
    Settings longer;longer.focusMinutes=40;
    Expect(changed.Configure(longer,10*minute)&&changed.State().remaining==30*minute,"a longer session keeps the ten minutes spent");
    Settings bad;bad.rounds=1;
    Expect(!changed.Configure(bad,0)&&!Valid(bad),"settings outside their ranges are refused");
    changed.Reset(0,true);
    Expect(changed.State().round==1&&changed.State().completed==0&&!changed.State().running,"reset all goes back to the first round");
}
void CountdownRules(){
    using namespace lume::countdown;using lume::calendar::Date;
    const Date today{2026,11,30};
    Event event;
    auto reading=Read(event,today);
    Expect(reading.set&&reading.title==u8"春节"&&reading.target==Date{2027,2,6}&&reading.days==68,"by default: 68 days to the Spring Festival of 2027");
    event.preset=Preset::NewYear;
    Expect(Read(event,today).target==Date{2027,1,1}&&Read(event,today).days==32,"New Year's Day is the next first of January");
    Expect(Read(event,Date{2027,1,1}).days==0&&Read(event,Date{2027,1,2}).target==Date{2028,1,1},"on the day it is today; the day after, next year's");
    event.preset=Preset::MidAutumn;
    Expect(Read(event,today).set&&Read(event,today).target.year==2027,"Mid-Autumn is found from the lunar calendar");
    Event own;own.preset=Preset::Custom;own.title=u8"生日";
    Expect(!Read(own,today).set&&Read(own,today).title==u8"生日","an event of one's own without a date is not set");
    own.date=lume::calendar::DaysSinceUnixEpoch({2026,12,25});
    Expect(Read(own,today).days==25,"a date ahead counts down");
    own.date=lume::calendar::DaysSinceUnixEpoch({2000,6,15});
    Expect(Read(own,today).days<0&&!Read(own,today).countUp,"a date behind is days since");
    own.yearly=true;
    Expect(Read(own,today).target==Date{2027,6,15},"every year: the next 15 June");
    own.countUp=true;
    reading=Read(own,today);
    Expect(reading.countUp&&reading.target==Date{2000,6,15}&&reading.days<0&&reading.milestone%100==0&&
        reading.toMilestone>0&&reading.toMilestone<=100&&reading.milestone==-reading.days+reading.toMilestone,
        "counting up takes the date as it is and shows the way to the next hundred days");
    Expect(ParsePreset("dragonBoat")==Preset::DragonBoat&&!ParsePreset("easter")&&PresetName(Preset::Christmas)=="christmas","preset names");
    Event lunar;lunar.preset=Preset::Custom;lunar.title=u8"中秋";lunar.lunar=true;lunar.lunarMonth=8;lunar.lunarDay=15;
    const auto lunarReading=Read(lunar,Date{2026,11,30});
    Expect(lunarReading.set&&lume::calendar::LookupLunar(lunarReading.target).lunarDate==u8"八月十五"&&lunarReading.days>0,
        "a custom lunar day counts to its next lunar occurrence");
    lunar.lunarMonth=1;lunar.lunarDay=1;
    Expect(Read(lunar,Date{2027,1,1}).target==Date{2027,2,6},"the first day of the first lunar month is the Spring Festival");
}
}
int main(){
    using lume::ui::PageCommand;
    TimerRules();
    CountdownRules();
    Expect(lume::ui::ParsePageCommand(L"v1|pomodoro|focus|25")==Plus(PageCommand::PomodoroFocusFirst,24)&&
        lume::ui::ParsePageCommand(L"v1|pomodoro|style|2")==PageCommand::PomodoroStyleLast&&
        lume::ui::ParsePageCommand(L"v1|pomodoro|style|3")==PageCommand::Invalid&&
        lume::ui::ParsePageCommand(L"v1|countdown|preset|christmas")==PageCommand::CountdownPresetLast&&
        lume::ui::ParsePageCommand(L"v1|countdown|style|3")==PageCommand::CountdownStyleLast&&
        lume::ui::ParsePageCommand(L"v1|countdown|date|20489")==Plus(PageCommand::CountdownDateFirst,20489)&&
        lume::ui::ParsePageCommand(L"v1|countdown|lunarDate|815")==Plus(PageCommand::CountdownLunarDateFirst,714)&&
        lume::ui::ParsePageCommand(L"v1|countdown|lunar|true")==PageCommand::CountdownLunarOn&&
        lume::ui::ParsePageCommand(L"v1|countdown|mode|up")==PageCommand::CountdownCountUpOn,"the page's commands for both widgets");
    Expect(SUCCEEDED(CoInitializeEx(nullptr,COINIT_APARTMENTTHREADED)),"COM");
    const auto instance=GetModuleHandleW(nullptr);
    {
        Files files;std::int64_t now=0;
        lume::shell::PomodoroSession session(instance,"pomodoro.json",{},[]{},&files);
        unsigned completionAlerts=0;
        session.SetCompletionHandler([&](lume::pomodoro::Phase){++completionAlerts;});
        session.SetClockForTest([&]{return now;});
        Expect(session.Restore()&&!session.Running(),"a timer that is off opens no window");
        Expect(!session.HandlePage(PageCommand::CalendarEnable),"it leaves other widgets' commands alone");
        auto reply=session.HandlePage(PageCommand::PomodoroEnable);
        Expect(reply&&session.Running()&&Has(*reply,L"\"type\":\"pomodoro-state\"")&&Has(*reply,L"\"saved\":true")&&
            Has(*reply,L"\"style\":\"1\"")&&Has(*reply,L"\"focus\":25")&&Has(*reply,L"\"timing\":false")&&Has(*reply,L"\"remaining\":1500"),
            "turned on: a strip, 25 minutes, waiting");
        Expect(session.Snapshot().width==400&&session.Snapshot().height==190,"a strip to begin with");
        reply=session.HandlePage(PageCommand::PomodoroStyleLast);
        Expect(reply&&Has(*reply,L"\"style\":\"2\"")&&session.Snapshot().width==190&&session.Snapshot().height==190,"the square style makes the window square");
        reply=session.HandlePage(PageCommand::PomodoroStyleFirst);
        Expect(reply&&session.Snapshot().width==400&&session.Snapshot().height==190,"and the strip style a strip again");
        Expect(session.HandlePage(PageCommand::PomodoroStyleLast).has_value(),"the square style is chosen again");
        reply=session.HandlePage(Plus(PageCommand::PomodoroFocusFirst,9));
        Expect(reply&&Has(*reply,L"\"focus\":10")&&Has(*reply,L"\"remaining\":600"),"the focus length is changed from the page");
        Expect(session.HandlePage(PageCommand::PomodoroSoundOff).has_value(),"the sound is switched off");
        reply=session.HandlePage(PageCommand::PomodoroToggle);
        Expect(reply&&session.Timer().running,"the page starts the timer");
        now=10*60000;session.TickForTest();
        Expect(session.Timer().phase==lume::pomodoro::Phase::ShortBreak&&session.Timer().completed==1,"ten minutes later the break has begun and a tomato is counted");
        Expect(completionAlerts==0,"a muted timer completion does not report an audible reminder");
        Expect(files.values.count("pomodoro.json.timer")&&files.values["pomodoro.json.timer"].find("\"completed\":1")!=std::string::npos,"the day's count is kept");
        reply=session.HandlePage(PageCommand::PomodoroDisable);
        Expect(reply&&!session.Running()&&!session.Timer().running,"closing the widget pauses the timer");
        session.Shutdown();
        // The lengths and the day's count come back; the running phase does not.
        lume::shell::PomodoroSession again(instance,"pomodoro.json",{},[]{},&files);
        Expect(again.Restore()&&again.Timer().completed==1&&again.Timer().phase==lume::pomodoro::Phase::Focus&&
            again.Timer().length==10*60000&&Has(again.State(),L"\"style\":\"2\""),"after a restart: the settings and the count, a fresh phase");
        again.Shutdown();
        // A file from when the flip clock was style 2 and the square style 3.
        Files old;
        old.values["old.json.timer"]=R"({"version":1,"style":3,"focus":30})";
        lume::shell::PomodoroSession square(instance,"old.json",{},[]{},&old);
        Expect(Has(square.State(),L"\"style\":\"2\"")&&Has(square.State(),L"\"focus\":30"),"the square of an earlier file is still the square");
        old.values["flip.json.timer"]=R"({"version":1,"style":2})";
        lume::shell::PomodoroSession flip(instance,"flip.json",{},[]{},&old);
        Expect(Has(flip.State(),L"\"style\":\"1\""),"the flip clock of an earlier file becomes the strip");
    }
    {
        Files files;
        lume::shell::CountdownSession session(instance,"countdown.json",{},[]{},&files);
        session.SetTodayForTest([]{return lume::calendar::Date{2026,11,30};});
        Expect(session.Restore()&&!session.Running(),"a countdown that is off opens no window");
        auto reply=session.HandlePage(PageCommand::CountdownEnable,nullptr);
        Expect(reply&&session.Running()&&Has(*reply,L"\"preset\":\"springFestival\"")&&Has(*reply,L"\"days\":68")&&Has(*reply,L"\"mode\":\"down\"")&&
            Has(*reply,L"\"set\":true")&&Has(*reply,L"\"accent\":\"#ffffff\""),"turned on: the Spring Festival, 68 days away");
        reply=session.HandlePage(Plus(PageCommand::CountdownStyleFirst,2),nullptr);
        Expect(reply&&Has(*reply,L"\"style\":\"3\"")&&session.Snapshot().width==190,"the calendar style is square");
        reply=session.HandlePage(Plus(PageCommand::CountdownPresetFirst,6),nullptr);
        Expect(reply&&Has(*reply,L"\"preset\":\"nationalDay\"")&&Has(*reply,L"\"days\":305"),"National Day is chosen from the page");
        const int day=lume::calendar::DaysSinceUnixEpoch({2026,12,25});
        reply=session.HandlePage(Plus(PageCommand::CountdownDateFirst,day),nullptr);
        Expect(reply&&Has(*reply,L"\"preset\":\"custom\"")&&Has(*reply,L"\"days\":25"),"a date makes it an event of one's own");
        reply=session.HandlePage(PageCommand::CountdownCountUpOn,nullptr);
        Expect(reply&&Has(*reply,L"\"mode\":\"up\""),"counting up is chosen from the page");
        // The editor gives a title and a date.
        bool opened=false;
        session.SetEditor([&](HWND,const lume::countdown::Event&,std::function<bool(std::string,int)> save){
            opened=true;Expect(save(u8"在一起",lume::calendar::DaysSinceUnixEpoch({2024,5,20})),"the editor's result is kept");});
        session.HandlePage(PageCommand::CountdownEdit,session.Handle());
        Expect(opened&&session.Event().title==u8"在一起"&&Has(session.State(),L"\"days\":-924")&&Has(session.State(),L"\"title\":\"在一起\""),
            "924 days since 20 May 2024");
        reply=session.HandlePage(Plus(PageCommand::CountdownPresetFirst,2),nullptr);
        Expect(reply&&Has(*reply,L"\"mode\":\"down\"")&&Has(*reply,L"\"days\":68"),"a holiday is counted down to again");
        session.Shutdown();
        lume::shell::CountdownSession again(instance,"countdown.json",{},[]{},&files);
        again.SetTodayForTest([]{return lume::calendar::Date{2026,11,30};});
        Expect(again.Restore()&&Has(again.State(),L"\"style\":\"3\"")&&Has(again.State(),L"\"preset\":\"springFestival\""),"the event and the style survive a restart");
        again.Shutdown();
    }
    CoUninitialize();
    std::cout<<"timer widgets passed\n";
    return 0;
}
