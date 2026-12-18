#include "platform/windows/music_cache_meta.h"

#include "platform/windows/music_remote_cache.h"
#include "vendor/nlohmann/json.hpp"

#include <windows.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <map>
#include <vector>

namespace lume::music {
namespace {

namespace fs = std::filesystem;
using Json = nlohmann::json;
using Microsoft::WRL::ComPtr;

std::string Utf8(const std::wstring& text) {
    if (text.empty()) return {};
    // WideCharToMultiByte's int parameters are narrowed on purpose: every value
    // here is derived from a ≤ 4 KiB path.
    const auto size = WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()),
        nullptr, 0, nullptr, nullptr);
    if (size <= 0) return {};
    std::string out(static_cast<std::size_t>(size), '\0');
    WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), out.data(), size,
        nullptr, nullptr);
    return out;
}

std::wstring Wide(const std::string& text) {
    if (text.empty()) return {};
    const auto size = MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()),
        nullptr, 0);
    if (size <= 0) return {};
    std::wstring out(static_cast<std::size_t>(size), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), out.data(), size);
    return out;
}

struct Handle {
    HANDLE value = INVALID_HANDLE_VALUE;
    ~Handle() { if (value != INVALID_HANDLE_VALUE) CloseHandle(value); }
};

bool ReadFileBytes(const fs::path& path, std::size_t limit, std::string& out) {
    out.clear();
    Handle file;
    file.value = CreateFileW(path.c_str(), GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (file.value == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER size{};
    if (!GetFileSizeEx(file.value, &size) || size.QuadPart <= 0 ||
        static_cast<std::uint64_t>(size.QuadPart) > limit) return false;
    out.resize(static_cast<std::size_t>(size.QuadPart));
    DWORD read = 0;
    if (!ReadFile(file.value, out.data(), static_cast<DWORD>(out.size()), &read, nullptr) ||
        read != out.size()) { out.clear(); return false; }
    return true;
}

// Same contract as the library store: write a sibling temp file, flush it, then
// replace the target, so a crash never leaves a half-written entry behind.
bool AtomicWrite(const fs::path& target, std::string_view bytes, std::size_t limit) {
    if (bytes.size() > limit) return false;
    const auto attributes = GetFileAttributesW(target.c_str());
    if (attributes != INVALID_FILE_ATTRIBUTES &&
        (attributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY))) return false;
    GUID guid{};
    if (FAILED(CoCreateGuid(&guid))) return false;
    wchar_t name[40]{};
    if (!StringFromGUID2(guid, name, 40)) return false;
    const auto temporary = target.parent_path() / (std::wstring(name) + L".tmp");
    bool written = false;
    {
        Handle file;
        file.value = CreateFileW(temporary.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
            FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
        if (file.value == INVALID_HANDLE_VALUE) return false;
        DWORD actual = 0;
        written = WriteFile(file.value, bytes.data(), static_cast<DWORD>(bytes.size()), &actual,
            nullptr) && actual == bytes.size() && FlushFileBuffers(file.value);
    }
    if (written && MoveFileExW(temporary.c_str(), target.c_str(),
        MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) return true;
    DeleteFileW(temporary.c_str());
    return false;
}

bool Regular(const fs::path& path) {
    const auto attributes = GetFileAttributesW(path.c_str());
    return attributes != INVALID_FILE_ATTRIBUTES &&
        !(attributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT));
}

std::int64_t Now() { return static_cast<std::int64_t>(std::time(nullptr)); }

fs::path MetaPath(const std::wstring& directory, std::string_view stem, std::wstring_view extension) {
    return fs::path(directory) / (Wide(std::string(stem)) + std::wstring(extension));
}

std::wstring Directory() {
    const auto root = MusicCacheDirectory();
    if (root.empty()) return {};
    const auto meta = fs::path(root) / L"meta";
    std::error_code ignored;
    fs::create_directories(meta, ignored);
    return fs::exists(meta) ? meta.wstring() : std::wstring{};
}

// An identity may carry a provider prefix and arbitrary text; only letters, digits
// and CJK survive so the name stays a safe, stable single path component.
std::string StemOf(std::string_view trackId) {
    if (trackId.size() > 512) return {};
    const auto text = Wide(std::string(trackId));
    std::wstring safe;
    for (const auto unit : text) {
        const auto code = static_cast<unsigned int>(static_cast<std::uint16_t>(unit));
        const bool keep = (code >= u'a' && code <= u'z') || (code >= u'A' && code <= u'Z') ||
            (code >= u'0' && code <= u'9') || (code >= 0x4e00u && code <= 0x9fffu);
        if (keep) safe.push_back(unit);
        else if (!safe.empty() && safe.back() != L'-') safe.push_back(L'-');
        if (safe.size() >= 64) break;
    }
    while (!safe.empty() && safe.back() == L'-') safe.pop_back();
    if (safe.empty()) return {};
    return Utf8(safe);
}

// Provider covers are large; the cache keeps the same 256 px PNG the library uses.
std::string NormalizeCover(std::string_view bytes) {
    if (bytes.empty() || bytes.size() > 8 * 1024 * 1024) return {};
    const auto apartment = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    const bool initialized = SUCCEEDED(apartment);
    if (!initialized && apartment != RPC_E_CHANGED_MODE) return {};
    std::string result;
    {
        ComPtr<IStream> input;
        if (SUCCEEDED(CreateStreamOnHGlobal(nullptr, TRUE, &input)) && input) {
            ULONG written = 0;
            if (SUCCEEDED(input->Write(bytes.data(), static_cast<ULONG>(bytes.size()), &written)) &&
                written == bytes.size()) {
                LARGE_INTEGER zero{};
                ComPtr<IWICImagingFactory> factory;
                ComPtr<IWICBitmapDecoder> decoder;
                ComPtr<IWICBitmapFrameDecode> frame;
                if (SUCCEEDED(input->Seek(zero, STREAM_SEEK_SET, nullptr)) &&
                    SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                        IID_PPV_ARGS(&factory))) &&
                    SUCCEEDED(factory->CreateDecoderFromStream(input.Get(), nullptr,
                        WICDecodeMetadataCacheOnDemand, &decoder)) &&
                    SUCCEEDED(decoder->GetFrame(0, &frame))) {
                    UINT width = 0, height = 0;
                    if (SUCCEEDED(frame->GetSize(&width, &height)) && width && height &&
                        width <= 8192 && height <= 8192 &&
                        static_cast<std::uint64_t>(width) * height <= 16 * 1024 * 1024) {
                        const auto edge = std::max(width, height);
                        const auto outWidth = std::max(1u, edge > kMusicArtworkEdge
                            ? width * kMusicArtworkEdge / edge : width);
                        const auto outHeight = std::max(1u, edge > kMusicArtworkEdge
                            ? height * kMusicArtworkEdge / edge : height);
                        ComPtr<IWICBitmapScaler> scaler;
                        ComPtr<IWICFormatConverter> converter;
                        ComPtr<IStream> output;
                        ComPtr<IWICBitmapEncoder> encoder;
                        ComPtr<IWICBitmapFrameEncode> encoded;
                        if (SUCCEEDED(factory->CreateBitmapScaler(&scaler)) &&
                            SUCCEEDED(scaler->Initialize(frame.Get(), outWidth, outHeight,
                                WICBitmapInterpolationModeFant)) &&
                            SUCCEEDED(factory->CreateFormatConverter(&converter)) &&
                            SUCCEEDED(converter->Initialize(scaler.Get(), GUID_WICPixelFormat32bppBGRA,
                                WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeCustom)) &&
                            SUCCEEDED(CreateStreamOnHGlobal(nullptr, TRUE, &output)) &&
                            SUCCEEDED(factory->CreateEncoder(GUID_ContainerFormatPng, nullptr, &encoder)) &&
                            SUCCEEDED(encoder->Initialize(output.Get(), WICBitmapEncoderNoCache)) &&
                            SUCCEEDED(encoder->CreateNewFrame(&encoded, nullptr)) &&
                            SUCCEEDED(encoded->Initialize(nullptr)) &&
                            SUCCEEDED(encoded->SetSize(outWidth, outHeight))) {
                            auto format = GUID_WICPixelFormat32bppBGRA;
                            STATSTG stat{};
                            if (SUCCEEDED(encoded->SetPixelFormat(&format)) &&
                                SUCCEEDED(encoded->WriteSource(converter.Get(), nullptr)) &&
                                SUCCEEDED(encoded->Commit()) && SUCCEEDED(encoder->Commit()) &&
                                SUCCEEDED(output->Stat(&stat, STATFLAG_NONAME)) &&
                                stat.cbSize.QuadPart > 0 &&
                                stat.cbSize.QuadPart <= kMaxCachedCoverBytes &&
                                SUCCEEDED(output->Seek(zero, STREAM_SEEK_SET, nullptr))) {
                                result.resize(static_cast<std::size_t>(stat.cbSize.QuadPart));
                                ULONG read = 0;
                                if (FAILED(output->Read(result.data(),
                                        static_cast<ULONG>(result.size()), &read)) ||
                                    read != result.size()) result.clear();
                            }
                        }
                    }
                }
            }
        }
    }
    if (initialized) CoUninitialize();
    return result;
}

bool ValidLyricsText(std::string_view lrc) {
    if (lrc.empty() || lrc.size() > kMaxCachedLyricsBytes) return false;
    std::size_t lines = 0;
    for (const auto unit : lrc) if (unit == '\n' && ++lines > kLyricsMaxLines) return false;
    const auto parsed = ParseLrc(std::string(lrc));
    // Text without a single timestamp carries nothing to display; keep it out.
    return parsed.error.empty() && !parsed.lines.empty() && ValidateLyrics(parsed.lines);
}

// HasAudio: the audio copy of one identity is named online-<stem>-<title>-<quality>.<ext>
// so the stem is a prefix, not the whole name.
bool HasAudioCopy(const std::wstring& root, const std::wstring& stem) {
    std::error_code ignored;
    for (fs::directory_iterator it(root, ignored), end; !ignored && it != end; it.increment(ignored)) {
        const auto name = it->path().filename().wstring();
        if (name.rfind(L"online-", 0) != 0) continue;
        const auto rest = name.substr(7);
        if (rest.size() <= stem.size() || rest.compare(0, stem.size(), stem) != 0) continue;
        if (rest[stem.size()] != L'-') continue;
        if (it->is_regular_file(ignored) && it->file_size(ignored) > 0) return true;
    }
    return false;
}

std::int64_t WriteTime(const fs::path& path) {
    WIN32_FILE_ATTRIBUTE_DATA data{};
    if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &data)) return 0;
    ULARGE_INTEGER stamp{};
    stamp.LowPart = data.ftLastWriteTime.dwLowDateTime;
    stamp.HighPart = data.ftLastWriteTime.dwHighDateTime;
    // FILETIME counts 100 ns ticks from 1601; the Unix epoch is a fixed offset away.
    constexpr std::uint64_t kUnixEpoch = 116444736000000000ull;
    if (stamp.QuadPart < kUnixEpoch) return 0;
    return static_cast<std::int64_t>((stamp.QuadPart - kUnixEpoch) / 10000000ull);
}

}  // namespace

std::wstring CachedMetaDirectory() noexcept {
    try { return Directory(); } catch (...) { return {}; }
}

std::string CachedMetaStem(std::string_view trackId) noexcept {
    try { return StemOf(trackId); } catch (...) { return {}; }
}

bool WriteCachedMeta(const CachedTrackMeta& value) noexcept {
    try {
        const auto stem = StemOf(value.id);
        if (stem.empty()) return false;
        const auto directory = Directory();
        if (directory.empty()) return false;
        auto merged = ReadCachedMeta(value.id).value_or(CachedTrackMeta{});
        merged.id = value.id;
        if (!value.title.empty()) merged.title = value.title;
        if (!value.artist.empty()) merged.artist = value.artist;
        if (!value.album.empty()) merged.album = value.album;
        if (value.duration > 0.0) merged.duration = value.duration;
        if (!value.quality.empty()) merged.quality = value.quality;
        if (!value.audioFile.empty()) merged.audioFile = value.audioFile;
        merged.cover = Regular(MetaPath(directory, stem, L".png"));
        merged.lyrics = Regular(MetaPath(directory, stem, L".lrc"));
        merged.tagsEmbedded = merged.tagsEmbedded || value.tagsEmbedded;
        merged.updated = Now();
        const Json json{{"version", 1}, {"id", merged.id}, {"title", merged.title},
            {"artist", merged.artist}, {"album", merged.album}, {"duration", merged.duration},
            {"quality", merged.quality}, {"audio", merged.audioFile}, {"cover", merged.cover},
            {"lyrics", merged.lyrics}, {"tags", merged.tagsEmbedded}, {"updated", merged.updated}};
        return AtomicWrite(MetaPath(directory, stem, L".json"), json.dump(), kMaxCachedMetaBytes);
    } catch (...) {
        return false;
    }
}

std::optional<CachedTrackMeta> ReadCachedMeta(std::string_view trackId) noexcept {
    try {
        const auto stem = StemOf(trackId);
        if (stem.empty()) return std::nullopt;
        const auto directory = Directory();
        if (directory.empty()) return std::nullopt;
        std::string bytes;
        if (!ReadFileBytes(MetaPath(directory, stem, L".json"), kMaxCachedMetaBytes, bytes))
            return std::nullopt;
        const auto json = Json::parse(bytes, nullptr, false);
        if (json.is_discarded() || !json.is_object()) return std::nullopt;
        CachedTrackMeta meta;
        meta.id = json.value("id", std::string{});
        if (meta.id != std::string(trackId)) return std::nullopt;
        meta.title = json.value("title", std::string{});
        meta.artist = json.value("artist", std::string{});
        meta.album = json.value("album", std::string{});
        const auto duration = json.value("duration", Json(0.0));
        if (duration.is_number()) meta.duration = duration.get<double>();
        meta.quality = json.value("quality", std::string{});
        meta.audioFile = json.value("audio", std::string{});
        meta.updated = json.value("updated", Json(std::int64_t{0})).get<std::int64_t>();
        meta.tagsEmbedded = json.value("tags", false);
        meta.cover = Regular(MetaPath(directory, stem, L".png"));
        meta.lyrics = Regular(MetaPath(directory, stem, L".lrc"));
        return meta;
    } catch (...) {
        return std::nullopt;
    }
}

bool StoreCachedCover(std::string_view trackId, std::string_view bytes) noexcept {
    try {
        const auto stem = StemOf(trackId);
        if (stem.empty()) return false;
        const auto directory = Directory();
        if (directory.empty()) return false;
        const auto png = NormalizeCover(bytes);
        if (png.empty()) return false;
        return AtomicWrite(MetaPath(directory, stem, L".png"), png, kMaxCachedCoverBytes);
    } catch (...) {
        return false;
    }
}

std::wstring CachedCoverPath(std::string_view trackId) noexcept {
    try {
        const auto stem = StemOf(trackId);
        if (stem.empty()) return {};
        const auto directory = Directory();
        if (directory.empty()) return {};
        const auto path = MetaPath(directory, stem, L".png");
        return Regular(path) ? path.wstring() : std::wstring{};
    } catch (...) {
        return {};
    }
}

bool HasCachedCover(std::string_view trackId) noexcept {
    return !CachedCoverPath(trackId).empty();
}

std::string CachedCoverBytes(std::string_view trackId) noexcept {
    try {
        const auto path = CachedCoverPath(trackId);
        if (path.empty()) return {};
        std::string bytes;
        if (!ReadFileBytes(path, kMaxCachedCoverBytes, bytes)) return {};
        return bytes;
    } catch (...) {
        return {};
    }
}

bool StoreCachedLyrics(std::string_view trackId, std::string_view lrc) noexcept {
    try {
        const auto stem = StemOf(trackId);
        if (stem.empty() || !ValidLyricsText(lrc)) return false;
        const auto directory = Directory();
        if (directory.empty()) return false;
        return AtomicWrite(MetaPath(directory, stem, L".lrc"), lrc, kMaxCachedLyricsBytes);
    } catch (...) {
        return false;
    }
}

std::string CachedLyrics(std::string_view trackId) noexcept {
    try {
        const auto stem = StemOf(trackId);
        if (stem.empty()) return {};
        const auto directory = Directory();
        if (directory.empty()) return {};
        std::string bytes;
        if (!ReadFileBytes(MetaPath(directory, stem, L".lrc"), kMaxCachedLyricsBytes, bytes))
            return {};
        if (bytes.size() >= 3 && bytes.compare(0, 3, "\xEF\xBB\xBF") == 0) bytes.erase(0, 3);
        if (!ValidLyricsText(bytes)) return {};
        return bytes;
    } catch (...) {
        return {};
    }
}

void ForgetCachedMeta(std::string_view trackId) noexcept {
    try {
        const auto stem = StemOf(trackId);
        if (stem.empty()) return;
        const auto directory = Directory();
        if (directory.empty()) return;
        std::error_code ignored;
        for (const auto* extension : {L".json", L".png", L".lrc"}) {
            std::error_code failed;
            fs::remove(MetaPath(directory, stem, extension), failed);
        }
    } catch (...) {}
}

std::uint64_t CachedMetaBytes() noexcept {
    try {
        const auto directory = Directory();
        if (directory.empty()) return 0;
        std::uint64_t total = 0;
        std::error_code ignored;
        for (fs::directory_iterator it(fs::path(directory), ignored), end; !ignored && it != end;
            it.increment(ignored)) {
            if (!it->is_regular_file(ignored)) continue;
            total += it->file_size(ignored);
        }
        return total;
    } catch (...) {
        return 0;
    }
}

void TrimCachedMeta(std::uint64_t limitBytes) noexcept {
    try {
        const auto directory = Directory();
        const auto root = MusicCacheDirectory();
        if (directory.empty() || root.empty()) return;
        if (!limitBytes) limitBytes = kDefaultCachedMetaLimit;
        struct Group {
            std::wstring stem;
            std::vector<fs::path> files;
            std::uint64_t bytes = 0;
            std::int64_t newest = 0;
        };
        std::map<std::wstring, Group> groups;
        std::error_code ignored;
        for (fs::directory_iterator it(fs::path(directory), ignored), end; !ignored && it != end;
            it.increment(ignored)) {
            if (!it->is_regular_file(ignored)) continue;
            const auto path = it->path();
            const auto name = path.filename().wstring();
            const auto extension = path.extension().wstring();
            // Leftover temp files from an interrupted write.
            if (extension == L".tmp") {
                if (WriteTime(path) < Now() - 86400) {
                    std::error_code failed;
                    fs::remove(path, failed);
                }
                continue;
            }
            if (extension != L".json" && extension != L".png" && extension != L".lrc") continue;
            auto& group = groups[path.stem().wstring()];
            group.stem = path.stem().wstring();
            group.files.push_back(path);
            group.bytes += it->file_size(ignored);
            group.newest = std::max(group.newest, WriteTime(path));
        }
        const auto now = Now();
        std::vector<Group> kept;
        for (auto& [stem, group] : groups) {
            // A fresh entry may precede its audio copy by a moment; only drop an
            // entry that has been orphaned for long enough to be real.
            if (!HasAudioCopy(root, stem) && group.newest < now - 600) {
                for (const auto& file : group.files) {
                    std::error_code failed;
                    fs::remove(file, failed);
                }
                continue;
            }
            kept.push_back(std::move(group));
        }
        std::uint64_t total = 0;
        for (const auto& group : kept) total += group.bytes;
        if (total <= limitBytes) return;
        std::sort(kept.begin(), kept.end(),
            [](const Group& left, const Group& right) { return left.newest < right.newest; });
        const auto target = limitBytes - limitBytes / 10;
        for (const auto& group : kept) {
            if (total <= target) break;
            for (const auto& file : group.files) {
                std::error_code failed;
                fs::remove(file, failed);
                if (!failed) total = total > group.bytes ? total - group.bytes : 0;
            }
        }
    } catch (...) {}
}

std::string EncodeCachedLyrics(const std::vector<LyricLine>& lines) noexcept {
    try {
        std::string out;
        out.reserve(lines.size() * 32);
        std::size_t count = 0;
        for (const auto& line : lines) {
            if (count >= kLyricsMaxLines) break;
            if (line.fullText.empty()) continue;
            const auto start = std::max(0.0, line.startTime);
            const auto minutes = static_cast<int>(start / 60.0);
            const auto seconds = start - minutes * 60.0;
            char stamp[32];
            std::snprintf(stamp, sizeof stamp, "[%02d:%05.2f]", minutes, seconds);
            out += stamp;
            out += line.fullText;
            out += '\n';
            if (!line.translation.empty()) {
                out += stamp;
                out += line.translation;
                out += '\n';
            }
            ++count;
            if (out.size() > kMaxCachedLyricsBytes) return {};
        }
        if (out.empty()) return {};
        return ValidLyricsText(out) ? out : std::string{};
    } catch (...) {
        return {};
    }
}

}  // namespace lume::music
