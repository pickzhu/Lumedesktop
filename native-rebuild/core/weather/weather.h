#pragma once
#include <array>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace lume::weather {
using Millis = std::int64_t;
constexpr Millis Hour = 3600000;
constexpr Millis Day = 24 * Hour;
constexpr std::size_t ProviderMaxBytes = 512 * 1024;
constexpr std::size_t SnapshotMaxBytes = 128 * 1024;
struct Location {
    double latitude = 0, longitude = 0;
    std::string name, timezone;
};
struct City {
    const char* id;
    const char* name;
    double latitude, longitude;
};
// The id reserved for a place the user typed in instead of the device location.
inline constexpr std::string_view CustomCityId = "custom";
const std::array<City, 9>& Cities();
// The page command carries a transient index. Preferences always store the stable ID.
constexpr std::size_t SearchCityCapacity = 8192;
std::optional<std::size_t> SearchCityIndex(std::string_view id) noexcept;
std::optional<std::string> SearchCityId(std::size_t index);
bool ValidCity(std::string_view);
std::optional<Location> NamedLocation(std::string_view);
bool ValidLocation(const Location&);
// A place saved by the settings page: coordinates, a display name and an IANA zone.
bool ValidPlace(const Location&);
enum class Source { Qweather, MetNorway, OpenMeteo };
struct ForecastHour {
    std::string time;
    double temperature = 0;
    int weatherCode = 999;
    std::string condition;
    std::optional<bool> isDay;
};
struct ForecastDay {
    std::string date;
    double high = 0, low = 0;
    int weatherCode = 999;
    std::string condition;
};
struct Snapshot {
    std::string cityId, cityName;
    Location location;
    Source source = Source::MetNorway;
    std::string sourceUrl, timezone;
    Millis updatedAt = 0, sourceUpdatedAt = 0, validAt = 0;
    double temperature = 0, humidity = 0;
    std::optional<double> apparentTemperature, windSpeed;
    std::optional<double> windDirection,pressure,visibility,uv,precipitation;
    std::string sunrise,sunset; // Provider-local HH:mm; absent when not supplied.
    int weatherCode = 999;
    std::string condition;
    bool isDay = true, remainingDay = false;
    std::vector<ForecastHour> hourly;
    std::vector<ForecastDay> forecast;
    bool approximateLocation = false;
};
// A platform timezone port, never the computer's implicit local timezone.
// Input is UTC milliseconds, output is YYYY-MM-DDTHH:mm in the requested IANA zone.
using LocalTime = std::function<std::optional<std::string>(Millis, std::string_view)>;
std::optional<Millis> ParseUtc(std::string_view);
std::optional<Millis> ParseLocalMinute(std::string_view, int offsetMinutes);
std::optional<std::string> FormatOffset(Millis, int offsetMinutes);
std::string ConditionLabel(int code);
bool ValidSnapshot(const Snapshot&);

std::optional<Snapshot> ParseMet(std::string_view body, const Location&,
    std::string_view cityId, Millis now, Millis fetchedAt, const LocalTime&);
// Open-Meteo answers in the place's own local time (timezone=auto), so no
// timezone port is needed. The body also carries the zone name it used.
std::optional<Snapshot> ParseOpenMeteo(std::string_view body, const Location&,
    std::string_view cityId, Millis now, Millis fetchedAt);
// slug is the page's location (e.g. "tianhe-101280109"); when given, a district
// is shown with its city ("广州 · 天河区").
std::optional<Snapshot> ParseQweather(std::string_view html, const Location&,
    std::string_view cityId, Millis now, Millis fetchedAt, std::string_view slug = {});
// One validated display snapshot, matched to city and bounded to 24 hours.
std::optional<std::string> EncodeCache(const Snapshot&);
std::optional<Snapshot> DecodeCache(std::string_view text, std::string_view cityId, Millis now);
} // namespace lume::weather
