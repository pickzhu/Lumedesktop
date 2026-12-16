#include "platform/windows/music_remote_cache.h"

#include <windows.h>
#include <shlobj.h>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>

namespace lume::music {
namespace {
namespace fs = std::filesystem;

// Staged copies exist only to bridge a redirector that Media Foundation and the
// property handler cannot read in place. Keep the budget modest and evict by
// age so a large NAS library never fills the system drive.
constexpr std::uint64_t kCacheBudgetBytes = 6ull * 1024 * 1024 * 1024;
constexpr std::uint64_t kMaxCacheSourceBytes = 256ull * 1024 * 1024;
constexpr std::size_t kChunkBytes = 1u << 20;
constexpr wchar_t kCachePrefix[] = L"cache-";

std::wstring KnownFolder(REFKNOWNFOLDERID id) {
    PWSTR value = nullptr;
    if (FAILED(SHGetKnownFolderPath(id, KF_FLAG_CREATE, nullptr, &value)) || !value) {
        CoTaskMemFree(value);
        return {};
    }
    std::wstring path(value);
    CoTaskMemFree(value);
    return path;
}

std::uint64_t Hash(const std::wstring& text) {
    std::uint64_t hash = 1469598103934665603ull;
    for (const auto unit : text) {
        hash ^= static_cast<std::uint16_t>(unit);
        hash *= 1099511628211ull;
    }
    return hash;
}

std::wstring CacheName(const std::wstring& source, std::uint64_t bytes, std::uint64_t modified) {
    const auto key = source + L"\n" + std::to_wstring(bytes) + L"\n" + std::to_wstring(modified);
    wchar_t name[96]{};
    auto extension = fs::path(source).extension().wstring();
    if (extension.size() > 10) extension.clear();
    swprintf_s(name, L"cache-%016llx-%llu-%llu%s",
        static_cast<unsigned long long>(Hash(key)),
        static_cast<unsigned long long>(bytes), static_cast<unsigned long long>(modified),
        extension.c_str());
    return name;
}

std::wstring CachePath(const std::wstring& source, std::uint64_t bytes, std::uint64_t modified) {
    const auto directory = MusicCacheDirectory();
    if (directory.empty()) return {};
    return (fs::path(directory) / CacheName(source, bytes, modified)).wstring();
}

bool CopyInto(const std::wstring& source, const std::wstring& destination) {    HANDLE input = CreateFileW(source.c_str(), GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (input == INVALID_HANDLE_VALUE) return false;
    const auto partial = destination + L".part";
    HANDLE output = CreateFileW(partial.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
        FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (output == INVALID_HANDLE_VALUE) {
        CloseHandle(input);
        return false;
    }
    bool copied = false;
    std::vector<char> buffer(kChunkBytes);
    for (;;) {
        DWORD read = 0;
        if (!ReadFile(input, buffer.data(), static_cast<DWORD>(buffer.size()), &read, nullptr)) {
            copied = false;
            break;
        }
        if (!read) {
            copied = true;
            break;
        }
        DWORD written = 0;
        if (!WriteFile(output, buffer.data(), read, &written, nullptr) || written != read) break;
    }
    FlushFileBuffers(output);
    CloseHandle(output);
    CloseHandle(input);
    if (!copied) {
        DeleteFileW(partial.c_str());
        return false;
    }
    return MoveFileExW(partial.c_str(), destination.c_str(),
        MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != 0;
}

// Compares one block at `offset` in both handles. Files are compared by size plus
// their head and tail rather than a full hash: audio files are megabytes long and
// these two probes are enough to tell two songs apart even in a large library.
bool SameBlock(HANDLE left, HANDLE right, std::uint64_t offset, DWORD bytes) {
    LARGE_INTEGER position{};
    position.QuadPart = static_cast<LONGLONG>(offset);
    if (!SetFilePointerEx(left, position, nullptr, FILE_BEGIN)) return false;
    if (!SetFilePointerEx(right, position, nullptr, FILE_BEGIN)) return false;
    std::vector<char> first(bytes), second(bytes);
    DWORD readLeft = 0, readRight = 0;
    if (!ReadFile(left, first.data(), bytes, &readLeft, nullptr)) return false;
    if (!ReadFile(right, second.data(), bytes, &readRight, nullptr)) return false;
    if (readLeft != readRight) return false;
    return readLeft == 0 || std::memcmp(first.data(), second.data(), readLeft) == 0;
}

bool LooksCached(const std::wstring& name) {
    if (name.size() < 8 || name.size() > 200) return false;
    if (name.rfind(kCachePrefix, 0) != 0 && name.rfind(L"nas-", 0) != 0) return false;
    return name.size() < 5 || name.compare(name.size() - 5, 5, L".part") != 0;
}
}  // namespace

std::wstring FindCachedCopy(const std::wstring& source) noexcept {
    try {
        const auto directory = MusicCacheDirectory();
        if (directory.empty()) return {};
        HANDLE input = CreateFileW(source.c_str(), GENERIC_READ,
            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
            FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
        if (input == INVALID_HANDLE_VALUE) return {};
        LARGE_INTEGER size{};
        const bool measured = GetFileSizeEx(input, &size);
        if (!measured || size.QuadPart <= 0 ||
            static_cast<std::uint64_t>(size.QuadPart) > kMaxCacheSourceBytes) {
            CloseHandle(input);
            return {};
        }
        const auto bytes = static_cast<std::uint64_t>(size.QuadPart);
        const auto probe = static_cast<DWORD>(std::min<std::uint64_t>(262144, bytes));
        const auto own = fs::path(source).filename().wstring();
        std::wstring match;
        std::error_code ignored;
        for (fs::directory_iterator it(directory, ignored), end; !ignored && it != end; it.increment(ignored)) {
            const auto name = it->path().filename().wstring();
            if (!LooksCached(name) || name == own) continue;
            std::error_code failed;
            if (fs::file_size(it->path(), failed) != bytes || failed) continue;
            HANDLE candidate = CreateFileW(it->path().c_str(), GENERIC_READ,
                FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
            if (candidate == INVALID_HANDLE_VALUE) continue;
            const bool head = SameBlock(input, candidate, 0, probe);
            const bool tail = head && SameBlock(input, candidate, bytes - probe, probe);
            CloseHandle(candidate);
            if (head && tail) { match = it->path().wstring(); break; }
        }
        CloseHandle(input);
        return match;
    } catch (...) { return {}; }
}

bool IsRemoteMusicPath(const std::wstring& path) noexcept {
    try {
        if (path.size() < 4 || path.size() > 4096) return false;
        if (path[0] == L'\\' && path[1] == L'\\' && path[2] != L'\\' && path[2] != L'?' && path[2] != L'.')
            return true;
        if (path.size() < 3 || path[1] != L':') return false;
        return GetDriveTypeW(path.substr(0, 3).c_str()) == DRIVE_REMOTE;
    } catch (...) { return false; }
}

std::wstring MusicCacheDirectory() noexcept {
    try {
        // The shell points this at the configured user data directory so large
        // audio caches never land on the system drive. Children inherit the value.
        std::wstring configured(32768, L'\0');
        const auto length = GetEnvironmentVariableW(L"LUME_MUSIC_CACHE", configured.data(),
            static_cast<DWORD>(configured.size()));
        fs::path directory;
        if (length > 2 && length < configured.size()) {
            configured.resize(length);
            directory = configured;
        } else {
            const auto base = KnownFolder(FOLDERID_LocalAppData);
            if (base.empty()) return {};
            directory = fs::path(base) / L"Lume" / L"music-cache";
        }
        if (!directory.is_absolute()) return {};
        std::error_code ignored;
        fs::create_directories(directory, ignored);
        return fs::exists(directory) ? directory.wstring() : std::wstring{};
    } catch (...) { return {}; }
}

std::wstring EnsureCachedMusic(const std::wstring& source) noexcept {
    try {
        if (!IsRemoteMusicPath(source)) return {};
        const auto attributes = GetFileAttributesW(source.c_str());
        if (attributes == INVALID_FILE_ATTRIBUTES ||
            (attributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT))) return {};
        const auto handle = CreateFileW(source.c_str(), GENERIC_READ,
            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
            FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
        if (handle == INVALID_HANDLE_VALUE) return {};
        LARGE_INTEGER size{};
        BY_HANDLE_FILE_INFORMATION info{};
        const bool measured = GetFileSizeEx(handle, &size) && GetFileInformationByHandle(handle, &info);
        CloseHandle(handle);
        if (!measured || size.QuadPart <= 0 ||
            static_cast<std::uint64_t>(size.QuadPart) > kMaxCacheSourceBytes) return {};
        // WebDAV gateways re-stamp write times between sessions; quantize to two
        // seconds so a reconnect reuses the cached copy instead of downloading again.
        const auto modified = ((static_cast<std::uint64_t>(info.ftLastWriteTime.dwHighDateTime) << 32) |
            info.ftLastWriteTime.dwLowDateTime) / 20000000ull * 20000000ull;
        const auto destination = CachePath(source, static_cast<std::uint64_t>(size.QuadPart), modified);
        if (destination.empty()) return {};
        std::error_code ignored;
        if (fs::exists(destination, ignored)) {
            // Touch the access time only: the write time is part of the cache
            // key, and eviction should follow recent use.
            const auto touch = CreateFileW(destination.c_str(), FILE_WRITE_ATTRIBUTES,
                FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                FILE_ATTRIBUTE_NORMAL, nullptr);
            if (touch != INVALID_HANDLE_VALUE) {
                FILETIME now{};
                GetSystemTimeAsFileTime(&now);
                SetFileTime(touch, nullptr, &now, nullptr);
                CloseHandle(touch);
            }
            return destination;
        }
        // A copy of these exact bytes may already be here from another source
        // (the NAS stream of the same song), and one copy is enough.
        if (const auto existing = FindCachedCopy(source); !existing.empty()) return existing;
        if (!CopyInto(source, destination)) return {};
        TrimMusicCache();
        return destination;
    } catch (...) { return {}; }
}

void TrimMusicCache() noexcept {
    try {
        const auto directory = MusicCacheDirectory();
        if (directory.empty()) return;
        struct Entry { std::wstring path; std::uint64_t bytes; FILETIME written; };
        std::vector<Entry> entries;
        std::uint64_t total = 0;
        std::error_code ignored;
        for (fs::directory_iterator it(directory, ignored), end; !ignored && it != end; it.increment(ignored)) {
            const auto name = it->path().filename().wstring();
            if (name.rfind(kCachePrefix, 0) != 0) continue;
            WIN32_FILE_ATTRIBUTE_DATA data{};
            if (!GetFileAttributesExW(it->path().c_str(), GetFileExInfoStandard, &data)) continue;
            const auto bytes = (static_cast<std::uint64_t>(data.nFileSizeHigh) << 32) | data.nFileSizeLow;
            entries.push_back({it->path().wstring(), bytes, data.ftLastWriteTime});
            total += bytes;
        }
        if (total <= kCacheBudgetBytes) return;
        std::sort(entries.begin(), entries.end(), [](const Entry& left, const Entry& right) {
            return CompareFileTime(&left.written, &right.written) < 0;
        });
        for (const auto& entry : entries) {
            if (total <= kCacheBudgetBytes) break;
            if (DeleteFileW(entry.path.c_str())) total = total > entry.bytes ? total - entry.bytes : 0;
        }
    } catch (...) {}
}

}  // namespace lume::music
