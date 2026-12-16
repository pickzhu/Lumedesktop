#include "platform/windows/music_online_cache.h"

#include "platform/windows/diagnostics/runtime_log.h"

#include <windows.h>
#include <winhttp.h>

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace lume::platform {
namespace {

namespace fs = std::filesystem;
namespace diag = lume::platform::windows::diag;

constexpr std::uint64_t kDefaultLimit = 6ull * 1024 * 1024 * 1024;
constexpr std::size_t kMaxTrackBytes = 512ull * 1024 * 1024;
constexpr std::size_t kChunkBytes = 64 * 1024;
constexpr std::wstring_view kPrefix = L"online-";

std::wstring Wide(const std::string& text) {
    if (text.empty()) return {};
    const auto size = MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0);
    if (size <= 0) return {};
    std::wstring out(static_cast<std::size_t>(size), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), out.data(), size);
    return out;
}

std::string Utf8(const std::wstring& text) {
    if (text.empty()) return {};
    const auto size = WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()),
        nullptr, 0, nullptr, nullptr);
    if (size <= 0) return {};
    std::string out(static_cast<std::size_t>(size), '\0');
    WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), out.data(), size,
        nullptr, nullptr);
    return out;
}

// Same readable, filesystem-safe rule as the NAS cache names.
std::wstring NamePart(const std::wstring& text) {
    std::wstring safe;
    for (const auto unit : text) {
        const auto code = static_cast<unsigned int>(static_cast<std::uint16_t>(unit));
        const bool keep = (code >= u'a' && code <= u'z') || (code >= u'A' && code <= u'Z') ||
            (code >= u'0' && code <= u'9') || (code >= 0x4e00u && code <= 0x9fffu);
        if (keep) safe.push_back(unit);
        else if (!safe.empty() && safe.back() != L'-') safe.push_back(L'-');
        if (safe.size() >= 48) break;
    }
    while (!safe.empty() && safe.back() == L'-') safe.pop_back();
    return safe;
}

std::wstring CacheDirectory() {
    std::wstring root;
    DWORD size = GetEnvironmentVariableW(L"LUME_MUSIC_CACHE", nullptr, 0);
    if (size > 1) {
        std::wstring value(size, L'\0');
        const auto read = GetEnvironmentVariableW(L"LUME_MUSIC_CACHE", value.data(), size);
        if (read > 0) {
            value.resize(read);
            if (value.size() > 3 && value[1] == L':' && value.find(L'\\', 3) != std::wstring::npos)
                root = value;
        }
    }
    if (root.empty()) {
        size = GetEnvironmentVariableW(L"LOCALAPPDATA", nullptr, 0);
        if (size > 1) {
            std::wstring value(size, L'\0');
            const auto read = GetEnvironmentVariableW(L"LOCALAPPDATA", value.data(), size);
            if (read > 0) {
                value.resize(read);
                root = value + L"\\Lume\\music-cache";
            }
        }
    }
    if (root.empty()) return {};
    std::error_code ignored;
    fs::create_directories(fs::path(root), ignored);
    return root;
}

// The extension decides which decoder path the host takes, so keep it when the CDN
// URL carries a plain one and stay on the safe default otherwise.
std::wstring ExtensionOf(const std::wstring& url) {
    const auto query = url.find(L'?');
    const auto path = query == std::wstring::npos ? url : url.substr(0, query);
    const auto dot = path.rfind(L'.');
    if (dot == std::wstring::npos) return L"mp3";
    auto extension = path.substr(dot + 1);
    std::transform(extension.begin(), extension.end(), extension.begin(), [](wchar_t unit) {
        return static_cast<wchar_t>(towlower(unit));
    });
    for (const auto* allowed : {L"mp3", L"m4a", L"aac", L"flac", L"ogg", L"wav", L"mp4"})
        if (extension == allowed) return extension;
    return L"mp3";
}

std::wstring QualityPart(std::string_view quality) {
    auto part = NamePart(Wide(std::string(quality)));
    return part.empty() ? std::wstring(L"standard") : part;
}

// `online-<provider>-<track>-`, the readable identity of one playable stream. A
// platform track id already starts with its provider, so that part is not repeated.
std::wstring KeyBase(std::string_view provider, std::string_view trackId) {
    auto providerPart = NamePart(Wide(std::string(provider)));
    if (providerPart.empty()) providerPart = L"platform";
    auto idPart = NamePart(Wide(std::string(trackId)));
    if (idPart.empty()) idPart = L"track";
    if (idPart.size() > providerPart.size() && idPart.compare(0, providerPart.size(), providerPart) == 0 &&
        idPart.size() > providerPart.size() && idPart[providerPart.size()] == L'-')
        idPart = idPart.substr(providerPart.size() + 1);
    if (idPart.empty()) idPart = L"track";
    return std::wstring(kPrefix) + providerPart + L"-" + idPart;
}

void Touch(const fs::path& path) {
    std::error_code ignored;
    fs::last_write_time(path, fs::file_time_type::clock::now(), ignored);
}

bool Download(const std::wstring& url, const fs::path& target, const std::atomic<bool>& stopping,
    std::wstring& reason) {
    reason.clear();
    if (url.empty() || url.size() > 8192) { reason = L"url-empty-or-long"; return false; }
    URL_COMPONENTS parts{};
    parts.dwStructSize = sizeof(parts);
    parts.dwSchemeLength = static_cast<DWORD>(-1);
    parts.dwHostNameLength = static_cast<DWORD>(-1);
    parts.dwUrlPathLength = static_cast<DWORD>(-1);
    parts.dwExtraInfoLength = static_cast<DWORD>(-1);
    if (!WinHttpCrackUrl(url.c_str(), 0, 0, &parts)) { reason = L"crack"; return false; }
    const std::wstring host(parts.lpszHostName, parts.dwHostNameLength);
    const std::wstring path = std::wstring(parts.lpszUrlPath, parts.dwUrlPathLength) +
        std::wstring(parts.lpszExtraInfo ? parts.lpszExtraInfo : L"", parts.dwExtraInfoLength);
    const bool secure = parts.nScheme == INTERNET_SCHEME_HTTPS;

    const auto closer = [](HINTERNET handle) { if (handle) WinHttpCloseHandle(handle); };
    std::unique_ptr<void, decltype(closer)> session(
        WinHttpOpen(L"Lume/1.0", WINHTTP_ACCESS_TYPE_NO_PROXY, WINHTTP_NO_PROXY_NAME,
            WINHTTP_NO_PROXY_BYPASS, 0), closer);
    if (!session) { reason = L"session"; return false; }
    WinHttpSetTimeouts(session.get(), 5000, 5000, 10000, 15000);
    std::unique_ptr<void, decltype(closer)> connection(
        WinHttpConnect(session.get(), host.c_str(), static_cast<INTERNET_PORT>(parts.nPort), 0), closer);
    if (!connection) { reason = L"connect@" + host; return false; }
    std::unique_ptr<void, decltype(closer)> request(
        WinHttpOpenRequest(connection.get(), L"GET", path.c_str(), nullptr, WINHTTP_NO_REFERER,
            WINHTTP_DEFAULT_ACCEPT_TYPES, secure ? WINHTTP_FLAG_SECURE : 0), closer);
    if (!request) { reason = L"request@" + host; return false; }
    if (!WinHttpSendRequest(request.get(), WINHTTP_NO_ADDITIONAL_HEADERS, 0, nullptr, 0, 0, 0)) {
        reason = L"send@" + host + L"#" + std::to_wstring(GetLastError());
        return false;
    }
    if (!WinHttpReceiveResponse(request.get(), nullptr)) {
        reason = L"response@" + host + L"#" + std::to_wstring(GetLastError());
        return false;
    }
    DWORD code = 0;
    DWORD codeSize = sizeof(code);
    if (!WinHttpQueryHeaders(request.get(), WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
        WINHTTP_HEADER_NAME_BY_INDEX, &code, &codeSize, WINHTTP_NO_HEADER_INDEX)) {
        reason = L"status-query@" + host;
        return false;
    }
    if (code < 200 || code >= 300) { reason = L"status=" + std::to_wstring(code) + L"@" + host; return false; }

    const fs::path part = target.wstring() + L".part";
    HANDLE file = CreateFileW(part.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
        FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) { reason = L"part-file#" + std::to_wstring(GetLastError()); return false; }
    bool ok = true;
    std::size_t total = 0;
    std::vector<char> buffer(kChunkBytes);
    for (;;) {
        if (stopping.load()) { ok = false; reason = L"stopped"; break; }
        DWORD read = 0;
        if (!WinHttpReadData(request.get(), buffer.data(), static_cast<DWORD>(buffer.size()), &read)) {
            ok = false;
            reason = L"read#" + std::to_wstring(GetLastError()) + L"@" + std::to_wstring(total);
            break;
        }
        if (read == 0) break;
        total += read;
        if (total > kMaxTrackBytes) { ok = false; reason = L"too-large"; break; }
        DWORD written = 0;
        if (!WriteFile(file, buffer.data(), read, &written, nullptr) || written != read) {
            ok = false;
            reason = L"write";
            break;
        }
    }
    CloseHandle(file);
    if (!ok || total == 0) {
        DeleteFileW(part.c_str());
        if (reason.empty()) reason = L"empty-body@" + host;
        return false;
    }
    std::error_code failed;
    fs::remove(target, failed);
    fs::rename(part, target, failed);
    if (failed) {
        fs::remove(part, failed);
        reason = L"rename#" + std::to_wstring(failed.value());
        return false;
    }
    return true;
}

struct Job {
    std::wstring stem;
    std::wstring url;
};

class Cache {
public:
    Cache() = default;
    Cache(const Cache&) = delete;
    Cache& operator=(const Cache&) = delete;
    ~Cache() {
        {
            std::lock_guard lock(mutex_);
            stopping_ = true;
            queue_.clear();
        }
        wake_.notify_all();
        if (worker_.joinable()) worker_.join();
    }

    std::string Find(std::string_view provider, std::string_view trackId, std::string_view quality) const {
        const auto directory = CacheDirectory();
        if (directory.empty()) return {};
        const auto prefix = KeyBase(provider, trackId) + L"-";
        const auto suffix = L"-" + QualityPart(quality) + L".";
        std::error_code ignored;
        for (const auto& entry : fs::directory_iterator(fs::path(directory), ignored)) {
            const auto name = entry.path().filename().wstring();
            if (name.rfind(prefix, 0) != 0) continue;
            // The quality is the last token before the extension; the title sits
            // between, so a renamed song still resolves to the same copy.
            const auto qualityAt = name.rfind(suffix);
            if (qualityAt == std::wstring::npos) continue;
            if (!entry.is_regular_file(ignored) || entry.file_size(ignored) == 0) continue;
            Touch(entry.path());
            return Utf8(entry.path().wstring());
        }
        return {};
    }

    void Add(std::wstring stem, std::wstring url) {
        {
            std::lock_guard lock(mutex_);
            if (stopping_) return;
            if (busy_ == stem) return;
            const auto duplicate = std::any_of(queue_.begin(), queue_.end(),
                [&](const Job& job) { return job.stem == stem; });
            if (duplicate) return;
            queue_.push_back({std::move(stem), std::move(url)});
            if (!worker_.joinable()) worker_ = std::thread([this] { Run(); });
        }
        wake_.notify_one();
    }

    std::uint64_t Limit() const { return limit_.load(); }
    void SetLimit(std::uint64_t bytes) {
        limit_ = bytes ? bytes : kDefaultLimit;
        Evict();
    }

    std::uint64_t Bytes() const {
        const auto directory = CacheDirectory();
        if (directory.empty()) return 0;
        std::error_code ignored;
        std::uint64_t total = 0;
        for (const auto& entry : fs::directory_iterator(fs::path(directory), ignored)) {
            const auto name = entry.path().filename().wstring();
            if (name.rfind(kPrefix, 0) != 0) continue;
            if (name.size() > 5 && name.compare(name.size() - 5, 5, L".part") == 0) continue;
            total += entry.file_size(ignored);
        }
        return total;
    }

    // Keep the newest copies and drop the least recently used ones.
    void Evict() const {
        const auto directory = CacheDirectory();
        if (directory.empty()) return;
        const auto limit = limit_.load();
        struct Item {
            fs::path path;
            std::uint64_t size;
            fs::file_time_type when;
        };
        std::vector<Item> items;
        std::uint64_t total = 0;
        std::error_code ignored;
        for (const auto& entry : fs::directory_iterator(fs::path(directory), ignored)) {
            const auto name = entry.path().filename().wstring();
            if (name.rfind(kPrefix, 0) != 0) continue;
            if (name.size() > 5 && name.compare(name.size() - 5, 5, L".part") == 0) continue;
            items.push_back({entry.path(), entry.file_size(ignored), entry.last_write_time(ignored)});
            total += items.back().size;
        }
        if (total <= limit) return;
        std::sort(items.begin(), items.end(),
            [](const Item& left, const Item& right) { return left.when < right.when; });
        const auto target = limit - limit / 10;
        for (const auto& item : items) {
            if (total <= target) break;
            std::error_code dropped;
            fs::remove(item.path, dropped);
            if (!dropped) total -= std::min<std::uint64_t>(item.size, total);
        }
    }

private:
    void Run() {
        for (;;) {
            Job job;
            {
                std::unique_lock lock(mutex_);
                wake_.wait(lock, [this] { return stopping_ || !queue_.empty(); });
                if (stopping_) return;
                job = std::move(queue_.front());
                queue_.pop_front();
                busy_ = job.stem;
            }
            bool stored = false;
            std::wstring reason;
            const auto directory = CacheDirectory();
            if (!directory.empty()) {
                const auto target = fs::path(directory) / (job.stem + L"." + ExtensionOf(job.url));
                std::error_code ignored;
                if (fs::exists(target, ignored) && fs::file_size(target, ignored) > 0) {
                    stored = true;
                } else {
                    stored = Download(job.url, target, stopping_, reason);
                }
            }
            {
                std::lock_guard lock(mutex_);
                busy_.clear();
            }
            if (stored) {
                diag::Log("music", "online cache stored " + Utf8(job.stem));
                Evict();
            } else {
                diag::Log("music", "online cache failed " + Utf8(job.stem) + " [" + Utf8(reason) + "]");
            }
        }
    }

    mutable std::mutex mutex_;
    std::condition_variable wake_;
    std::thread worker_;
    std::deque<Job> queue_;
    std::wstring busy_;
    std::atomic<bool> stopping_{false};
    std::atomic<std::uint64_t> limit_{kDefaultLimit};
};

Cache& Instance() {
    static Cache cache;
    return cache;
}
} // namespace

std::string FindOnlineAudioCache(std::string_view provider, std::string_view trackId,
    std::string_view quality) {
    return Instance().Find(provider, trackId, quality);
}

void CacheOnlineAudio(std::string_view provider, std::string_view trackId,
    std::string_view title, std::string_view quality, std::string_view url) {
    if (url.empty() || url.size() > 8192) return;
    auto stem = KeyBase(provider, trackId);
    const auto titlePart = NamePart(Wide(std::string(title)));
    if (!titlePart.empty()) stem += L"-" + titlePart;
    stem += L"-" + QualityPart(quality);
    Instance().Add(std::move(stem), Wide(std::string(url)));
}

std::uint64_t OnlineAudioCacheLimit() { return Instance().Limit(); }
void SetOnlineAudioCacheLimit(std::uint64_t bytes) { Instance().SetLimit(bytes); }
std::uint64_t OnlineAudioCacheBytes() { return Instance().Bytes(); }
} // namespace lume::platform
