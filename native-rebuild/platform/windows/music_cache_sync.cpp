#include "platform/windows/music_cache_sync.h"

#include "platform/windows/diagnostics/runtime_log.h"
#include "platform/windows/local_settings_file_store.h"
#include "platform/windows/music_cache_meta.h"
#include "platform/windows/music_remote_cache.h"
#include "platform/windows/music_tag_writer.h"
#include "vendor/nlohmann/json.hpp"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <utility>

namespace lume::platform {
namespace {

namespace fs = std::filesystem;
namespace diag = lume::platform::windows::diag;

constexpr std::wstring_view kPrefix = L"online-";
constexpr std::wstring_view kUnfiled = L"未归类";
constexpr std::size_t kMaxFolderUnits = 60;
constexpr std::size_t kMaxNameUnits = 120;
constexpr std::size_t kMaxSettingsBytes = 64 * 1024;
constexpr std::size_t kMaxLedgerEntries = 4000;
// Copying is I/O bound; beyond a handful of streams the target device, not the
// source, decides the speed, and a NAS mount dislikes many parallel writers.
constexpr std::size_t kMaxCopyWorkers = 4;
constexpr wchar_t kMarker[] = L".lume-music-library";

// Set while the application is closing: a sweep of a large backlog stops between
// songs instead of holding the exit for the whole folder.
std::atomic<bool>& Stopping() {
    static std::atomic<bool> stopping{false};
    return stopping;
}

std::wstring Wide(std::string_view text) {
    if (text.empty()) return {};
    const auto size = MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0);
    if (size <= 0) return {};
    std::wstring out(static_cast<std::size_t>(size), L'\0');
    if (MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), out.data(), size) != size)
        return {};
    return out;
}

std::string Utf8(std::wstring_view text) {
    if (text.empty()) return {};
    const auto size = WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0,
        nullptr, nullptr);
    if (size <= 0) return {};
    std::string out(static_cast<std::size_t>(size), '\0');
    if (WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), out.data(), size, nullptr,
            nullptr) != size) return {};
    return out;
}

// Leaves any file the app itself reads or writes; the sync target is user data.
std::wstring ReadText(const fs::path& path, std::size_t limit, std::string& bytes) {
    bytes.clear();
    std::ifstream in(path, std::ios::binary);
    if (!in) return L"open";
    in.seekg(0, std::ios::end);
    const auto size = in.tellg();
    if (size < 0) return L"size";
    if (static_cast<std::size_t>(size) > limit) return L"size";
    in.seekg(0, std::ios::beg);
    bytes.assign(static_cast<std::size_t>(size), '\0');
    if (!bytes.empty() && !in.read(bytes.data(), static_cast<std::streamsize>(bytes.size()))) return L"read";
    return {};
}

bool WriteAtomically(const fs::path& path, std::string_view bytes) {
    try {
        std::error_code ignored;
        fs::create_directories(path.parent_path(), ignored);
        wchar_t temporary[MAX_PATH]{};
        if (!GetTempFileNameW(path.parent_path().c_str(), L"lms", 0, temporary)) return false;
        const fs::path staging(temporary);
        {
            std::ofstream out(staging, std::ios::binary | std::ios::trunc);
            if (!out) {
                fs::remove(staging, ignored);
                return false;
            }
            out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
            if (!out) {
                fs::remove(staging, ignored);
                return false;
            }
        }
        if (!MoveFileExW(staging.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING)) {
            fs::remove(staging, ignored);
            return false;
        }
        return true;
    } catch (...) { return false; }
}

bool CopyFileAtomic(const fs::path& from, const fs::path& to, std::string& error) {
    std::error_code ignored;
    fs::create_directories(to.parent_path(), ignored);
    if (ignored) {
        error = "mkdir";
        return false;
    }
    // A separate name keeps a killed run from leaving a truncated song behind.
    const auto staging = fs::path(to.wstring() + L".part" +
        std::to_wstring(static_cast<unsigned long>(GetCurrentProcessId())));
    if (!CopyFileW(from.c_str(), staging.c_str(), FALSE)) {
        error = "copy=" + std::to_string(GetLastError());
        fs::remove(staging, ignored);
        return false;
    }
    if (!MoveFileExW(staging.c_str(), to.c_str(), MOVEFILE_REPLACE_EXISTING)) {
        error = "move=" + std::to_string(GetLastError());
        fs::remove(staging, ignored);
        return false;
    }
    return true;
}

// Windows refuses a handful of characters in a name and ignores trailing dots and
// spaces, so both are handled here instead of failing the copy later.
std::wstring CleanName(std::wstring text, std::size_t limit) {
    std::wstring out;
    out.reserve(text.size());
    bool gap = false;
    for (const auto unit : text) {
        const auto code = static_cast<unsigned int>(static_cast<std::uint16_t>(unit));
        const bool illegal = code < 32 || unit == L'<' || unit == L'>' || unit == L':' || unit == L'"' ||
            unit == L'/' || unit == L'\\' || unit == L'|' || unit == L'?' || unit == L'*';
        if (illegal) {
            gap = !out.empty();
            continue;
        }
        if (gap) {
            out.push_back(L' ');
            gap = false;
        }
        out.push_back(unit);
        if (out.size() >= limit) break;
    }
    while (!out.empty() && (out.back() == L' ' || out.back() == L'.')) out.pop_back();
    while (!out.empty() && out.front() == L' ') out.erase(out.begin());
    return out;
}

fs::path SettingsPath() {
    const auto root = windows::GetUserDataRootPath();
    if (root.empty()) return {};
    return fs::u8path(root) / L"music-cache-sync.json";
}

struct Settings {
    std::wstring directory;
    bool copyMetadata = true;
};

Settings ReadSettings() {
    Settings settings;
    const auto path = SettingsPath();
    if (path.empty()) return settings;
    std::string bytes;
    if (!ReadText(path, kMaxSettingsBytes, bytes).empty()) return settings;
    try {
        const auto json = nlohmann::json::parse(bytes);
        if (!json.is_object()) return settings;
        if (json.contains("directory") && json["directory"].is_string()) {
            const auto& text = json["directory"].get_ref<const std::string&>();
            if (text.size() <= 1024) {
                const auto wide = Wide(text);
                if (!wide.empty() && wide.size() < 32000) {
                    const bool drive = wide.size() > 3 && wide[1] == L':' && (wide[2] == L'\\' || wide[2] == L'/');
                    const bool unc = wide.size() > 4 && wide.rfind(L"\\\\", 0) == 0;
                    const bool clean = std::none_of(wide.begin(), wide.end(),
                        [](wchar_t c) { return c < 32 || c == L'"' || c == L'*' || c == L'?' || c == L'|'; });
                    if ((drive || unc) && clean) settings.directory = fs::path(wide).wstring();
                }
            }
        }
        if (json.contains("copyMetadata") && json["copyMetadata"].is_boolean())
            settings.copyMetadata = json["copyMetadata"].get<bool>();
    } catch (...) { return settings; }
    return settings;
}

fs::path LedgerPath() {
    const auto root = music::MusicCacheDirectory();
    if (root.empty()) return {};
    return fs::path(root) / L"sync-state.json";
}

// The device a folder lives on. A mounted path that comes back as a different
// volume — or as a plain folder on the local disk after a failed mount — has to be
// recognised, otherwise songs are written somewhere the user is not looking.
std::uint32_t VolumeSerial(const std::wstring& directory) {
    if (directory.empty()) return 0;
    std::wstring root(32768, L'\0');
    if (!GetVolumePathNameW(directory.c_str(), root.data(), static_cast<DWORD>(root.size()))) return 0;
    root.resize(std::wcslen(root.c_str()));
    if (root.empty()) return 0;
    DWORD serial = 0;
    if (!GetVolumeInformationW(root.c_str(), nullptr, 0, &serial, nullptr, nullptr, nullptr, 0)) return 0;
    return static_cast<std::uint32_t>(serial);
}

// Logs a state change once instead of on every sweep, so a missing mount does not
// fill the log while the user is listening.
void Report(const char* state) {
    static std::string last;
    const std::string now = state ? state : std::string{};
    if (now == last) return;
    const bool wasPaused = !last.empty();
    last = now;
    if (!now.empty()) diag::Log("music", "sync paused: " + now);
    else if (wasPaused) diag::Log("music", "sync resumed");
}

struct Ledger {
    std::map<std::string, std::string> copied;
    std::uint32_t volume = 0;
    // The settings path is the same, but the folder now sits on another device.
    bool otherVolume = false;
};

// One entry per song, so a later sweep does not copy the same track again under a
// different quality or after the audio was evicted from the cache. The folder and
// the device the entries belong to are stored too: pointing the setting at a new
// folder starts the collection again instead of silently skipping every song.
Ledger LoadLedger(const std::wstring& directory, std::uint32_t volume) {
    Ledger ledger;
    const auto path = LedgerPath();
    if (path.empty()) return ledger;
    std::string bytes;
    if (!ReadText(path, 4 * 1024 * 1024, bytes).empty()) return ledger;
    try {
        const auto json = nlohmann::json::parse(bytes);
        if (!json.is_object() || !json.contains("copied") || !json["copied"].is_object()) return ledger;
        if (!json.contains("directory") || !json["directory"].is_string() ||
            json["directory"].get<std::string>() != Utf8(directory))
            return ledger;
        if (json.contains("volume") && json["volume"].is_number_unsigned())
            ledger.volume = json["volume"].get<std::uint32_t>();
        if (ledger.volume && volume && ledger.volume != volume) {
            ledger.otherVolume = true;
            return ledger;
        }
        for (const auto& item : json["copied"].items()) {
            if (ledger.copied.size() >= kMaxLedgerEntries) break;
            if (!item.value().is_string()) continue;
            if (item.key().empty() || item.key().size() > 512) continue;
            ledger.copied[item.key()] = item.value().get<std::string>();
        }
    } catch (...) { return {}; }
    return ledger;
}

void SaveLedger(const std::wstring& directory, std::uint32_t volume,
    const std::map<std::string, std::string>& copied) {
    const auto path = LedgerPath();
    if (path.empty()) return;
    nlohmann::json json;
    json["version"] = 2;
    json["directory"] = Utf8(directory);
    json["volume"] = volume;
    json["copied"] = copied;
    WriteAtomically(path, json.dump());
}

bool UnderPath(const fs::path& child, const fs::path& parent) {
    std::error_code ignored;
    const auto a = fs::weakly_canonical(child, ignored);
    if (ignored) return false;
    const auto b = fs::weakly_canonical(parent, ignored);
    if (ignored) return false;
    auto part = a.begin();
    for (const auto& wanted : b) {
        if (part == a.end() || _wcsicmp(part->c_str(), wanted.c_str()) != 0) return false;
        ++part;
    }
    return true;
}

// A copy collected before the tags were complete still sits in the folder without a
// cover, and a copy the user removed has to come back. Only those two cases are
// rewritten: anything already carrying its own art is left alone.
bool NeedsRefresh(const fs::path& source, const fs::path& copy) {
    std::error_code ignored;
    if (!fs::is_regular_file(copy, ignored)) return true;
    if (music::HasFrontCover(copy.wstring())) return false;
    return music::HasFrontCover(source.wstring());
}

void Sweep() {
    const auto settings = ReadSettings();
    if (settings.directory.empty()) return;
    const auto cache = music::MusicCacheDirectory();
    if (cache.empty()) return;
    const fs::path source(cache);
    std::error_code ignored;
    if (!fs::is_directory(source, ignored)) return;
    // Copying the cache into itself would duplicate every song on every sweep.
    if (UnderPath(settings.directory, source)) {
        diag::Log("music", "sync skipped: target inside cache");
        return;
    }
    const fs::path target(settings.directory);
    // The folder is used, never created. A mount that is not attached must not turn
    // into a plain folder on whichever disk happens to own the path; the sweep then
    // simply waits for the folder to come back.
    if (!fs::is_directory(target, ignored)) {
        Report("target missing");
        return;
    }
    const auto volume = VolumeSerial(settings.directory);
    auto ledger = LoadLedger(settings.directory, volume);
    const auto marker = target / kMarker;
    if (ledger.otherVolume) {
        // The marker says this folder was filled by Lume, so a different device means
        // the same folder came back on a new volume (a replaced disk, a re-plugged
        // drive). Without it the path is a plain folder where the mount should be.
        if (!fs::is_regular_file(marker, ignored)) {
            Report("target on another volume");
            return;
        }
        diag::Log("music", "sync adopting folder on another volume");
        ledger.copied.clear();
        ledger.volume = volume;
    }

    std::set<std::wstring> names;
    for (fs::directory_iterator it(source, ignored), end; !ignored && it != end; it.increment(ignored)) {
        if (it->is_regular_file(ignored)) names.insert(it->path().filename().wstring());
    }

    std::vector<fs::path> entries;
    for (fs::directory_iterator it(source, ignored), end; !ignored && it != end; it.increment(ignored)) {
        if (it->is_regular_file(ignored)) entries.push_back(it->path());
    }
    std::sort(entries.begin(), entries.end());

    struct Job {
        std::wstring name;
        std::string trackId;
        std::wstring folder;
        bool refresh = false;
    };
    std::vector<Job> jobs;
    for (const auto& path : entries) {
        const auto name = path.filename().wstring();
        const auto plan = PlanMusicSync(name);
        if (!plan.valid) continue;
        bool refresh = false;
        const auto known = ledger.copied.find(plan.trackId);
        if (known != ledger.copied.end()) {
            // Already collected: re-copied only when the copy lost its art or vanished
            // while the cached file does carry a cover.
            if (known->second.empty()) continue;
            // The ledger holds UTF-8, which the narrow `fs::path` constructor would
            // decode as the ANSI code page and fail on (or worse, look up a wrong name).
            if (!NeedsRefresh(path, target / fs::path(Wide(known->second)))) continue;
            refresh = true;
        }
        // Prefer the lossless copy of a song that the provider offers twice.
        if (plan.quality == L"standard") {
            std::wstring lossless(name);
            const auto quality = lossless.rfind(L"-standard.");
            if (quality != std::wstring::npos) {
                lossless.replace(quality, 10, L"-hires.");
                if (names.find(lossless) != names.end()) continue;
            }
        }
        const auto meta = music::ReadCachedMeta(plan.trackId);
        jobs.push_back({name, plan.trackId,
            MusicSyncFolder(meta ? meta->artist : std::string{}, meta ? meta->album : std::string{}),
            refresh});
    }
    if (jobs.empty()) {
        Report(nullptr);
        return;
    }

    // Reading from one disk and writing to another is what a mount usually means, so
    // a backlog is copied by a few threads at once; a single song stays inline.
    std::size_t workers = 1;
    if (jobs.size() > 1) {
        const auto cores = std::thread::hardware_concurrency();
        workers = cores > 2 ? cores / 2 : cores;
        if (workers < 2) workers = 2;
        if (workers > kMaxCopyWorkers) workers = kMaxCopyWorkers;
        if (workers > jobs.size()) workers = jobs.size();
    }

    std::atomic<std::size_t> next{0};
    std::mutex merged;
    std::map<std::string, std::string> copied;
    const auto run = [&] {
        for (;;) {
            const auto index = next.fetch_add(1);
            if (index >= jobs.size() || Stopping()) return;
            const auto& job = jobs[index];
            const auto copy = CopyCachedMusic(job.name, settings.directory, settings.copyMetadata,
                job.refresh);
            std::lock_guard lock(merged);
            if (copy.path.empty()) {
                if (!copy.error.empty())
                    diag::Log("music", "sync failed " + Utf8(job.name) + " [" + copy.error + "]");
                continue;
            }
            std::error_code relative;
            const auto stored = fs::relative(fs::path(copy.path), target, relative);
            copied[job.trackId] = relative ? std::string{} : Utf8(stored.wstring());
            const char* verb = job.refresh ? "sync updated " : (copy.existed ? "sync present " : "sync copied ");
            diag::Log("music", std::string(verb) + Utf8(job.name) + " -> " + Utf8(job.folder));
        }
    };
    std::vector<std::thread> pool;
    for (std::size_t index = 1; index < workers; ++index) {
        try { pool.emplace_back(run); } catch (...) { break; }
    }
    run();
    for (auto& thread : pool) thread.join();

    if (!copied.empty()) {
        for (const auto& item : copied) ledger.copied[item.first] = item.second;
        SaveLedger(settings.directory, volume, ledger.copied);
        // Ownership marker: tells a later sweep that this is the folder Lume filled.
        if (!fs::is_regular_file(marker, ignored)) WriteAtomically(marker, {});
        Report(nullptr);
    }
}

std::mutex& Gate() {
    static std::mutex mutex;
    return mutex;
}
std::condition_variable& Wake() {
    static std::condition_variable wake;
    return wake;
}
std::thread& Worker() {
    static std::thread worker;
    return worker;
}
bool& Requested() {
    static bool requested = false;
    return requested;
}

}  // namespace

MusicSyncPlan PlanMusicSync(std::wstring_view cacheFileName) noexcept {
    MusicSyncPlan plan;
    try {
        if (cacheFileName.size() < kPrefix.size() || cacheFileName.size() > 512) return plan;
        if (cacheFileName.substr(0, kPrefix.size()) != kPrefix) return plan;
        std::vector<std::wstring> parts;
        std::wstring current;
        for (const auto unit : cacheFileName) {
            if (unit == L'-') {
                parts.push_back(current);
                current.clear();
            } else {
                current.push_back(unit);
            }
        }
        parts.push_back(current);
        // online-<provider>-<id>-<title...>-<quality>.<ext>
        if (parts.size() < 5) return plan;
        if (parts[1].empty() || parts[2].empty()) return plan;
        std::wstring fileName;
        for (std::size_t index = 3; index < parts.size(); ++index) {
            if (!fileName.empty()) fileName.push_back(L'-');
            fileName += parts[index];
        }
        const auto dot = fileName.rfind(L'.');
        if (dot == std::wstring::npos || dot + 1 >= fileName.size()) return plan;
        std::wstring quality = fileName.substr(0, dot);
        const auto dash = quality.rfind(L'-');
        quality = dash == std::wstring::npos ? quality : quality.substr(dash + 1);
        if (quality.empty() || quality.size() > 32) return plan;
        plan.trackId = Utf8(parts[1]) + ":" + Utf8(parts[2]);
        if (plan.trackId.size() <= 1 || plan.trackId.size() > 512) return plan;
        const auto cleaned = CleanName(fileName, kMaxNameUnits + 8);
        if (cleaned.size() <= 4) return plan;
        plan.quality = quality;
        plan.fileName = cleaned;
        plan.valid = true;
    } catch (...) { return {}; }
    return plan;
}

std::wstring MusicSyncFolder(std::string_view artist, std::string_view album) noexcept {
    try {
        for (const auto candidate : {artist, album}) {
            const auto cleaned = CleanName(Wide(candidate), kMaxFolderUnits);
            if (!cleaned.empty()) return cleaned;
        }
    } catch (...) {}
    return std::wstring(kUnfiled);
}

MusicSyncCopy CopyCachedMusic(const std::wstring& cacheFileName, const std::wstring& directory,
    bool copyMetadata, bool refresh) noexcept {
    MusicSyncCopy result;
    try {
        if (directory.empty()) return result;
        const auto cache = music::MusicCacheDirectory();
        if (cache.empty()) return result;
        const auto plan = PlanMusicSync(cacheFileName);
        if (!plan.valid) {
            result.error = "name";
            return result;
        }
        const fs::path from = fs::path(cache) / cacheFileName;
        std::error_code ignored;
        if (!fs::is_regular_file(from, ignored)) {
            result.error = "missing";
            return result;
        }
        // Same rule as the sweep: the folder has to be there already, so a mount that
        // is not attached is never replaced by a folder on the local disk.
        if (!fs::is_directory(fs::path(directory), ignored)) {
            result.error = "target";
            return result;
        }
        const auto meta = music::ReadCachedMeta(plan.trackId);
        const auto folder = MusicSyncFolder(meta ? meta->artist : std::string{}, meta ? meta->album : std::string{});
        const fs::path to = fs::path(directory) / folder / plan.fileName;
        result.path = to.wstring();
        const bool present = fs::exists(to, ignored);
        // A refresh replaces the copy in place; anything else leaves an existing file
        // alone, because the user may have edited it.
        if (present && !refresh) {
            result.existed = true;
        } else if (!CopyFileAtomic(from, to, result.error)) {
            result.path.clear();
            return result;
        }
        if (!copyMetadata) return result;
        const auto metaDirectory = music::CachedMetaDirectory();
        const auto stem = music::CachedMetaStem(plan.trackId);
        if (metaDirectory.empty() || stem.empty()) return result;
        // The sleeve and the timeline keep the song's new name, so a player that
        // looks for "<name>.png" or "<name>.lrc" beside the audio finds them.
        for (const auto extension : {L".png", L".lrc"}) {
            const fs::path sidecar = fs::path(metaDirectory) / (fs::path(Wide(stem)).wstring() + extension);
            if (!fs::is_regular_file(sidecar, ignored)) continue;
            auto destination = to;
            destination.replace_extension(extension);
            if (!refresh && fs::exists(destination, ignored)) continue;
            std::string error;
            if (!CopyFileAtomic(sidecar, destination, error))
                diag::Log("music", "sync meta failed " + Utf8(destination.filename().wstring()) + " [" + error + "]");
        }
        return result;
    } catch (...) {
        result.path.clear();
        return result;
    }
}

std::wstring MusicCacheSyncSettingsPath() noexcept {
    try { return SettingsPath().wstring(); } catch (...) { return {}; }
}

void RequestMusicCacheSync() noexcept {
    try {
        std::lock_guard lock(Gate());
        if (!Worker().joinable() || Stopping().load()) return;
        Requested() = true;
        Wake().notify_one();
    } catch (...) {}
}

void StartMusicCacheSync() {
    std::lock_guard lock(Gate());
    if (Worker().joinable()) return;
    Stopping().store(false);
    Requested() = true;
    Worker() = std::thread([] {
        for (;;) {
            {
                std::unique_lock lock(Gate());
                Wake().wait(lock, [] { return Stopping().load() || Requested(); });
                if (Stopping().load()) return;
                Requested() = false;
            }
            try {
                Sweep();
            } catch (const std::exception& error) {
                diag::Log("music", std::string("sync pass failed: ") + error.what());
            } catch (...) {
                diag::Log("music", "sync pass failed: unknown");
            }
        }
    });
}

void StopMusicCacheSync() noexcept {
    try {
        std::thread worker;
        {
            std::lock_guard lock(Gate());
            if (!Worker().joinable()) return;
            Stopping().store(true);
            Wake().notify_one();
            worker = std::move(Worker());
        }
        if (worker.joinable()) worker.join();
    } catch (...) {}
}

}  // namespace lume::platform
