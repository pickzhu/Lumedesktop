#include "core/weather/weather_preferences.h"
#include "vendor/nlohmann/json.hpp"
#include <array>
#include <set>
#include <stdexcept>
namespace lume::weather {
bool DecodePreferences(const std::string& text,Preferences& out){
    if(text.empty()||text.size()>8192)return false;
    try{
        using Json=nlohmann::json;
        std::array<std::set<std::string>,4> keys;
        const auto value=Json::parse(text,[&](int depth,Json::parse_event_t event,Json& parsed){
            if(depth<0||depth>=static_cast<int>(keys.size()))throw std::runtime_error("settings depth");
            if(event==Json::parse_event_t::object_start)keys[static_cast<std::size_t>(depth)].clear();
            if(event==Json::parse_event_t::key&&!keys[static_cast<std::size_t>(depth-1)].insert(parsed.get<std::string>()).second)
                throw std::runtime_error("duplicate key");
            return true;
        });
        Preferences p;
        // "style" is absent in files written before the styles existed;
        // "place" only exists for a hand-entered location.
        const bool styled=value.is_object()&&value.contains("style");
        const bool placed=value.is_object()&&value.contains("place");
        if(!value.is_object()||value.size()!=(2u+(styled?1u:0u)+(placed?1u:0u))||!value.contains("city")||
            !value["city"].is_string()||!value.contains("window"))return false;
        if(styled){
            if(!value["style"].is_number_integer())return false;
            const auto style=value["style"].get<long long>();
            if(style<1||style>4)return false;
            p.style=static_cast<int>(style);
        }
        p.city=value["city"].get<std::string>();
        if(!ValidCity(p.city)||!widget::Decode(value["window"].dump(),p.window,WindowLimits))return false;
        if(placed){
            if(p.city!=CustomCityId)return false;
            const auto& place=value["place"];
            if(!place.is_object()||place.size()!=4)return false;
            for(const auto& key:{"name","latitude","longitude","timezone"})
                if(!place.contains(key))return false;
            if(!place["name"].is_string()||!place["latitude"].is_number()||
                !place["longitude"].is_number()||!place["timezone"].is_string())return false;
            for(auto item=place.begin();item!=place.end();++item)
                if(item.key()!="name"&&item.key()!="latitude"&&item.key()!="longitude"&&
                    item.key()!="timezone")return false;
            weather::Location location;
            location.name=place["name"].get<std::string>();
            location.latitude=place["latitude"].get<double>();
            location.longitude=place["longitude"].get<double>();
            location.timezone=place["timezone"].get<std::string>();
            if(!ValidPlace(location))return false;
            p.place=std::move(location);
        }else if(p.city==CustomCityId)return false;
        out=std::move(p);return true;
    }catch(...){return false;}
}
bool EncodePreferences(const Preferences& p,std::string& out){
    std::string window;
    if(!ValidCity(p.city)||p.style<1||p.style>4||!widget::Encode(p.window,window,WindowLimits))return false;
    if(p.city==CustomCityId){
        if(!p.place||!ValidPlace(*p.place))return false;
        try{
            using Json=nlohmann::json;
            const Json value{{"city",p.city},{"style",p.style},{"window",Json::parse(window)},
                {"place",Json{{"name",p.place->name},{"latitude",p.place->latitude},
                    {"longitude",p.place->longitude},{"timezone",p.place->timezone}}}};
            out=value.dump();return true;
        }catch(...){return false;}
    }
    if(p.place)return false;
    out="{\"city\":\""+p.city+"\",\"style\":"+std::to_string(p.style)+",\"window\":"+window+"}";return true;
}
LoadedPreferences PreferencesStore::Load(const std::string& path)const{
    LoadedPreferences loaded;
    if(path.empty()){loaded.state=widget::LoadState::Failed;return loaded;}
    std::string text;
    if(files_.Exists(path)){
        if(files_.ReadBounded(path,8192,text)&&DecodePreferences(text,loaded.value)){loaded.state=widget::LoadState::Loaded;return loaded;}
        loaded.state=widget::LoadState::Failed;
    }
    if(files_.Exists(path+".bak"))
        loaded.state=files_.ReadBounded(path+".bak",8192,text)&&DecodePreferences(text,loaded.value)?
            widget::LoadState::Recovered:widget::LoadState::Failed;
    return loaded;
}
bool PreferencesStore::Save(const std::string& path,const Preferences& p){
    std::string text;if(path.empty()||!EncodePreferences(p,text))return false;
    std::string original;bool validOriginal=false;
    if(files_.Exists(path)){
        Preferences previous;
        if(!files_.ReadBounded(path,8192,original))return false;
        validOriginal=DecodePreferences(original,previous);
        if(!validOriginal){
            bool isolated=false;
            for(unsigned i=0;i<1024;++i){
                const auto destination=path+".corrupt"+(i?"."+std::to_string(i):"");
                if(!files_.Exists(destination)){isolated=files_.Rename(path,destination);break;}
            }
            if(!isolated)return false;
        }
    }
    const auto temporary=path+".tmp",backup=path+".bak.tmp";
    const auto fail=[&]{files_.Remove(temporary);files_.Remove(backup);return false;};
    if(!files_.Write(temporary,text))return fail();
    if(validOriginal&&(!files_.Write(backup,original)||!files_.Rename(backup,path+".bak")))return fail();
    if(!files_.Rename(temporary,path))return fail();
    return true;
}
}
