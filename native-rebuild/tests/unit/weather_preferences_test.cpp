#include "core/weather/weather_preferences.h"
#include <cstdlib>
#include <iostream>
#include <map>
using namespace lume;
namespace {
void Expect(bool value,const char* why){if(!value){std::cerr<<why<<'\n';std::exit(1);}}
struct Files:settings::IFileStore {
    std::map<std::string,std::string> data;bool fail=false;
    mutable int boundedReads=0;
    bool ReadBounded(const std::string& p,std::size_t limit,std::string& out)const override{++boundedReads;Expect(limit==8192,"weather settings use pre-read size bound");const auto it=data.find(p);if(it!=data.end()&&it->second.size()>limit)return false;return Read(p,out);}
    bool Read(const std::string& p,std::string& out)const override{auto it=data.find(p);if(it==data.end())return false;out=it->second;return true;}
    bool Exists(const std::string& p)const override{return data.count(p)!=0;}
    bool Write(const std::string& p,const std::string& v)override{if(fail)return false;data[p]=v;return true;}
    bool Rename(const std::string& a,const std::string& b)override{if(fail||!Exists(a))return false;data[b]=data[a];data.erase(a);return true;}
    bool Remove(const std::string& p)override{data.erase(p);return true;}
};
}
int main(){
    weather::Preferences p,read;std::string text;
    Expect(p.city=="auto"&&!p.window.enabled&&p.window.width==400&&p.window.height==190,"enlarged defaults");
    p.city="shanghai";p.window.enabled=true;p.window.x=-800;p.window.placed=true;
    Expect(weather::EncodePreferences(p,text)&&weather::DecodePreferences(text,read)&&read.city=="shanghai"&&read.window.x==-800,"atomic city and geometry roundtrip");
    p.style=3;Expect(weather::EncodePreferences(p,text)&&weather::DecodePreferences(text,read)&&read.style==3,"style roundtrip");
    {
        weather::Preferences old;std::string window;const auto at=text.find(",\"style\":3");
        Expect(at!=std::string::npos,"style is written");window=text;window.erase(at,10);
        Expect(weather::DecodePreferences(window,old)&&old.style==1&&old.city=="shanghai","files without a style still load");
        window=text;window.replace(at,10,",\"style\":9");Expect(!weather::DecodePreferences(window,old),"unknown style rejected");
        p.style=5;Expect(!weather::EncodePreferences(p,window),"unknown style never written");p.style=3;
    }
    const auto original=text;text.insert(1,"\"city\":\"auto\",");
    Expect(!weather::DecodePreferences(text,read)&&read.city=="shanghai","duplicate city rejected without mutating destination");
    text=original;text.insert(text.find("\"enabled\""),"\"enabled\":false,");
    Expect(!weather::DecodePreferences(text,read),"nested duplicate rejected");
    p.city="invalid";
    Expect(!weather::EncodePreferences(p,text),"unknown city rejected");
    {
        // A hand-entered place travels with the custom city and must survive a
        // roundtrip; custom without a place and place without custom are invalid.
        weather::Preferences custom;custom.city=weather::CustomCityId;
        custom.place=weather::Location{23.1291,113.2644,"天河区","Asia/Shanghai"};
        Expect(weather::EncodePreferences(custom,text)&&weather::DecodePreferences(text,read)&&
            read.city==weather::CustomCityId&&read.place&&read.place->name=="天河区"&&
            read.place->timezone=="Asia/Shanghai"&&read.place->latitude>23.12&&read.place->latitude<23.13,
            "custom place roundtrip");
        custom.place.reset();Expect(!weather::EncodePreferences(custom,text),"custom city without place rejected");
        weather::Preferences stray;stray.city="beijing";stray.place=weather::Location{23.1,113.2,"天河","Asia/Shanghai"};
        Expect(!weather::EncodePreferences(stray,text),"place without custom city rejected");
        custom.city=weather::CustomCityId;custom.place=weather::Location{95.0,113.2,"天河","Asia/Shanghai"};
        Expect(!weather::EncodePreferences(custom,text),"out-of-range latitude rejected");
    }
    Expect(!weather::DecodePreferences(std::string(9000,' '),read),"bounded settings");
    Files files;weather::PreferencesStore store(files);
    Expect(store.Load("weather").state==widget::LoadState::Fresh,"fresh file");
    p.city="shanghai";Expect(store.Save("weather",p),"first save");
    p.city="beijing";Expect(store.Save("weather",p),"second save");
    Expect(store.Load("weather").value.city=="beijing","current file wins");
    files.data["weather"]="broken";
    const auto recovered=store.Load("weather");
    Expect(recovered.state==widget::LoadState::Recovered&&recovered.value.city=="shanghai","backup recovery");
    Expect(store.Save("weather",p)&&files.data["weather.corrupt"]=="broken","corrupt data isolated");
    const auto saved=files.data["weather"];files.fail=true;p.city="auto";
    Expect(!store.Save("weather",p)&&files.data["weather"]==saved,"save failure preserves existing settings");
    files.fail=false;files.data["weather"]=std::string(100000,'x');
    Expect(store.Load("weather").state==widget::LoadState::Recovered&&!store.Save("weather",p)&&files.boundedReads>0,"oversized weather main uses bounded backup and is preserved on write");
    std::cout<<"weather preferences passed\n";
}
