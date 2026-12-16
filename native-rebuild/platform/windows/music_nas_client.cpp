#include "platform/windows/music_nas_client.h"

#include "platform/windows/diagnostics/runtime_log.h"
#include "platform/windows/music_metadata.h"
#include "platform/windows/music_remote_cache.h"
#include "vendor/nlohmann/json.hpp"

#include <windows.h>
#include <objbase.h>
#include <wincodec.h>
#include <winhttp.h>

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string_view>

namespace lume::platform {
namespace {

namespace fs = std::filesystem;
using Json = nlohmann::json;
namespace diag = lume::platform::windows::diag;

constexpr std::size_t kMaxJsonBytes = 4 * 1024 * 1024;
constexpr std::size_t kMaxCoverBytes = 8 * 1024 * 1024;
constexpr std::size_t kMaxAudioBytes = 512ull * 1024 * 1024;
constexpr std::size_t kPageSize = 500;
constexpr std::size_t kMaxSongs = 20000;

// A cache file name has to stay readable and filesystem-safe: letters, digits and
// CJK survive, everything else collapses into a single '-'.
std::wstring CacheNamePart(const std::wstring& text) {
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

std::wstring Wide(const std::string& text) {
    if (text.empty()) return {};
    const auto size = MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()),
        nullptr, 0);
    if (size <= 0) return {};
    std::wstring out(static_cast<std::size_t>(size), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), out.data(), size);
    return out;
}

std::string PercentEncode(std::string_view input) {
    std::string out;
    out.reserve(input.size());
    for (const unsigned char value : input) {
        const bool plain = std::isalnum(value) || value == '-' || value == '_' || value == '.' ||
            value == '~';
        if (plain) { out.push_back(static_cast<char>(value)); continue; }
        char buffer[4]{};
        static constexpr char kHex[] = "0123456789ABCDEF";
        buffer[0] = '%';
        buffer[1] = kHex[value >> 4];
        buffer[2] = kHex[value & 15];
        out.append(buffer, 3);
    }
    return out;
}

struct InternetHandle {
    HINTERNET value = nullptr;
    ~InternetHandle() { if (value) WinHttpCloseHandle(value); }
    InternetHandle() = default;
    InternetHandle(const InternetHandle&) = delete;
    InternetHandle& operator=(const InternetHandle&) = delete;
    void reset(HINTERNET next) noexcept { if (value) WinHttpCloseHandle(value); value = next; }
    explicit operator bool() const noexcept { return value != nullptr; }
};

struct ComApartment {
    ComApartment() {
        result = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        owns = result == S_OK || result == S_FALSE;
    }
    ~ComApartment() { if (owns) CoUninitialize(); }
    ComApartment(const ComApartment&) = delete;
    ComApartment& operator=(const ComApartment&) = delete;
    bool owns = false;
    HRESULT result = E_FAIL;
};

// Blocking GET. Writes either to `body` or, when `file` is valid, into that file.
bool Fetch(const std::wstring& url, const std::function<bool()>& cancelled, std::string& error,
    long& status, std::size_t maxBytes, std::string* body, HANDLE file,
    const wchar_t* range = nullptr) {
    status = 0;
    if (url.empty() || url.size() > 8192) { error = "invalid-url"; return false; }
    URL_COMPONENTS parts{};
    parts.dwStructSize = sizeof(parts);
    parts.dwSchemeLength = static_cast<DWORD>(-1);
    parts.dwHostNameLength = static_cast<DWORD>(-1);
    parts.dwUrlPathLength = static_cast<DWORD>(-1);
    parts.dwExtraInfoLength = static_cast<DWORD>(-1);
    if (!WinHttpCrackUrl(url.c_str(), 0, 0, &parts)) { error = "invalid-url"; return false; }
    const std::wstring host(parts.lpszHostName, parts.dwHostNameLength);
    const std::wstring path = std::wstring(parts.lpszUrlPath, parts.dwUrlPathLength) +
        std::wstring(parts.lpszExtraInfo ? parts.lpszExtraInfo : L"", parts.dwExtraInfoLength);
    const bool secure = parts.nScheme == INTERNET_SCHEME_HTTPS;

    InternetHandle session;
    session.reset(WinHttpOpen(L"Lume/1.0", WINHTTP_ACCESS_TYPE_NO_PROXY,
        WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0));
    if (!session) { error = "network"; return false; }
    WinHttpSetTimeouts(session.value, 8000, 8000, 15000, 30000);

    InternetHandle connection;
    connection.reset(WinHttpConnect(session.value, host.c_str(),
        static_cast<INTERNET_PORT>(parts.nPort), 0));
    if (!connection) { error = "network"; return false; }
    InternetHandle request;
    request.reset(WinHttpOpenRequest(connection.value, L"GET", path.c_str(), nullptr,
        WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, secure ? WINHTTP_FLAG_SECURE : 0));
    if (!request) { error = "network"; return false; }
    if (range) {
        const std::wstring header = std::wstring(L"Range: ") + range;
        if (!WinHttpAddRequestHeaders(request.value, header.c_str(), static_cast<DWORD>(-1),
            WINHTTP_ADDREQ_FLAG_ADD)) { error = "network"; return false; }
    }
    if (!WinHttpSendRequest(request.value, WINHTTP_NO_ADDITIONAL_HEADERS, 0, nullptr, 0, 0, 0)) {
        error = "network"; return false;
    }
    if (!WinHttpReceiveResponse(request.value, nullptr)) { error = "network"; return false; }

    DWORD code = 0;
    DWORD codeSize = sizeof(code);
    if (!WinHttpQueryHeaders(request.value, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
        WINHTTP_HEADER_NAME_BY_INDEX, &code, &codeSize, WINHTTP_NO_HEADER_INDEX)) {
        error = "network"; return false;
    }
    status = static_cast<long>(code);
    if (code < 200 || code >= 300) { error = "http-status"; return false; }

    std::size_t total = 0;
    for (;;) {
        if (cancelled && cancelled()) { error = "cancelled"; return false; }
        DWORD available = 0;
        if (!WinHttpQueryDataAvailable(request.value, &available)) { error = "network"; return false; }
        if (available == 0) break;
        char buffer[64 * 1024];
        while (available > 0) {
            const DWORD chunk = std::min<DWORD>(available, sizeof(buffer));
            DWORD read = 0;
            if (!WinHttpReadData(request.value, buffer, chunk, &read)) {
                error = "network"; return false;
            }
            if (read == 0) break;
            if (total + read > maxBytes) { error = "too-large"; return false; }
            if (file != INVALID_HANDLE_VALUE && file != nullptr) {
                DWORD written = 0;
                if (!WriteFile(file, buffer, read, &written, nullptr) || written != read) {
                    error = "write"; return false;
                }
            } else if (body) {
                body->append(buffer, read);
            }
            total += read;
            available -= read;
        }
    }
    return true;
}

std::string Get(const std::string& server, const std::string& path,
    const std::function<bool()>& cancelled, std::string& error, long& status,
    std::size_t maxBytes = kMaxJsonBytes) {
    std::string body;
    if (!Fetch(Wide("http://" + server + path), cancelled, error, status, maxBytes, &body, nullptr))
        return {};
    return body;
}

// Audio Station error codes are stable; the page shows the mapped reason.
std::string AuthError(int code) {
    switch (code) {
    case 400: return "account";
    case 401: return "account";
    case 402: return "permission";
    case 403: return "otp";
    case 404: return "otp";
    case 407: return "blocked";
    case 105: return "permission";
    default: return "login";
    }
}

std::string JsonString(const Json& value, const char* key) {
    const auto it = value.find(key);
    if (it == value.end() || it->is_null()) return {};
    if (it->is_string()) return it->get<std::string>();
    if (it->is_number_integer()) return std::to_string(it->get<long long>());
    return {};
}

std::string LowerExtension(const std::string& path) {
    const auto dot = path.find_last_of('.');
    if (dot == std::string::npos || path.size() - dot > 6) return "mp3";
    std::string extension = path.substr(dot + 1);
    std::transform(extension.begin(), extension.end(), extension.begin(),
        [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return extension.empty() ? "mp3" : extension;
}

std::string CoverIdOf(const Json& song) {
    const auto additional = song.find("additional");
    if (additional != song.end() && additional->is_object()) {
        const auto tag = additional->find("song_tag");
        if (tag != additional->end()) {
            if (tag->is_object()) {
                for (const auto* key : {"cover", "cover_id"}) {
                    const auto value = tag->find(key);
                    if (value != tag->end() && !value->is_null()) {
                        if (value->is_string()) return value->get<std::string>();
                        if (value->is_number()) return std::to_string(value->get<long long>());
                        if (value->is_object()) {
                            const auto id = value->find("id");
                            if (id != value->end() && !id->is_null())
                                return id->is_string() ? id->get<std::string>()
                                                       : std::to_string(id->get<long long>());
                        }
                    }
                }
            }
        }
    }
    for (const auto* key : {"cover", "cover_id"}) {
        const auto value = song.find(key);
        if (value != song.end() && !value->is_null()) {
            if (value->is_string()) return value->get<std::string>();
            if (value->is_number()) return std::to_string(value->get<long long>());
        }
    }
    return {};
}

// Re-encodes one frame at `edge` pixels and returns the PNG, or empty when the
// result would still be too large for the library's artwork budget.
std::string EncodePng(IWICImagingFactory* factory, IWICBitmapSource* source, UINT width,
    UINT height, UINT edge) {
    const auto longest = std::max(width, height);
    const auto outWidth = std::max(1u, longest > edge ? width * edge / longest : width);
    const auto outHeight = std::max(1u, longest > edge ? height * edge / longest : height);
    IWICBitmapScaler* scaler = nullptr;
    IWICBitmapEncoder* encoder = nullptr;
    IWICBitmapFrameEncode* encodeFrame = nullptr;
    IStream* pngStream = nullptr;
    HGLOBAL pngBlock = nullptr;
    std::string out;
    do {
        if (FAILED(factory->CreateBitmapScaler(&scaler)) ||
            FAILED(scaler->Initialize(source, outWidth, outHeight, WICBitmapInterpolationModeFant)) ||
            FAILED(CreateStreamOnHGlobal(nullptr, TRUE, &pngStream)) ||
            FAILED(factory->CreateEncoder(GUID_ContainerFormatPng, nullptr, &encoder)) ||
            FAILED(encoder->Initialize(pngStream, WICBitmapEncoderNoCache)) ||
            FAILED(encoder->CreateNewFrame(&encodeFrame, nullptr)) ||
            FAILED(encodeFrame->Initialize(nullptr)) ||
            FAILED(encodeFrame->SetSize(outWidth, outHeight))) break;
        auto format = GUID_WICPixelFormat32bppBGRA;
        if (FAILED(encodeFrame->SetPixelFormat(&format)) ||
            FAILED(encodeFrame->WriteSource(scaler, nullptr)) ||
            FAILED(encodeFrame->Commit()) || FAILED(encoder->Commit())) break;
        STATSTG stat{};
        if (FAILED(pngStream->Stat(&stat, STATFLAG_NONAME)) || stat.cbSize.QuadPart <= 0 ||
            static_cast<std::uint64_t>(stat.cbSize.QuadPart) > music::kMaxMusicArtworkBytes) break;
        if (FAILED(GetHGlobalFromStream(pngStream, &pngBlock)) || !pngBlock) break;
        const void* data = GlobalLock(pngBlock);
        if (!data) break;
        out.assign(static_cast<const char*>(data), static_cast<std::size_t>(stat.cbSize.QuadPart));
        GlobalUnlock(pngBlock);
    } while (false);
    if (encodeFrame) encodeFrame->Release();
    if (encoder) encoder->Release();
    if (pngStream) pngStream->Release();
    if (pngBlock) GlobalFree(pngBlock);
    if (scaler) scaler->Release();
    return out;
}

// JPEG (or anything WIC can decode) to PNG, because the library stores PNG artwork.
// Artwork larger than the library's budget is downscaled until it fits.
std::string ToPng(const std::string& bytes) {
    if (bytes.size() >= 8 && bytes.compare(0, 8, "\x89PNG\r\n\x1a\n", 8) == 0 &&
        bytes.size() <= music::kMaxMusicArtworkBytes) return bytes;
    if (bytes.empty() || bytes.size() > 8 * 1024 * 1024) return {};
    ComApartment apartment;
    if (!apartment.owns && apartment.result != RPC_E_CHANGED_MODE) return {};
    IWICImagingFactory* factory = nullptr;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
        IID_PPV_ARGS(&factory))) || !factory) return {};
    std::string out;
    IWICBitmapDecoder* decoder = nullptr;
    IWICBitmapFrameDecode* frame = nullptr;
    IStream* memory = nullptr;
    HGLOBAL block = GlobalAlloc(GMEM_MOVEABLE, bytes.size());
    if (block) {
        void* target = GlobalLock(block);
        if (target) {
            memcpy(target, bytes.data(), bytes.size());
            GlobalUnlock(block);
            if (SUCCEEDED(CreateStreamOnHGlobal(block, TRUE, &memory)) &&
                SUCCEEDED(factory->CreateDecoderFromStream(memory, nullptr,
                    WICDecodeMetadataCacheOnDemand, &decoder)) &&
                SUCCEEDED(decoder->GetFrame(0, &frame))) {
                UINT width = 0, height = 0;
                if (SUCCEEDED(frame->GetSize(&width, &height)) && width && height &&
                    width <= 8192 && height <= 8192) {
                    for (const UINT edge : {640u, 400u, 256u, 160u}) {
                        out = EncodePng(factory, frame, width, height, edge);
                        if (!out.empty()) break;
                    }
                }
            }
        }
        if (memory) memory->Release();
        if (decoder) decoder->Release();
        if (frame) frame->Release();
    }
    factory->Release();
    return out;
}

std::uint64_t Fnv(const std::string& text) {
    std::uint64_t hash = 1469598103934665603ull;
    for (const unsigned char value : text) {
        hash ^= value;
        hash *= 1099511628211ull;
    }
    return hash;
}

// 1 MiB is enough for the ID3v2 header plus almost every embedded cover.
constexpr std::size_t kEmbeddedHeadBytes = 1u << 20;
constexpr std::size_t kMaxEmbeddedTagBytes = 16u << 20;

std::uint32_t SyncSafe(const unsigned char* bytes) {
    return (static_cast<std::uint32_t>(bytes[0] & 0x7f) << 21) |
        (static_cast<std::uint32_t>(bytes[1] & 0x7f) << 14) |
        (static_cast<std::uint32_t>(bytes[2] & 0x7f) << 7) |
        static_cast<std::uint32_t>(bytes[3] & 0x7f);
}

std::uint32_t FrameSize(const std::string& bytes, std::size_t at, int version) {
    const auto* raw = reinterpret_cast<const unsigned char*>(bytes.data()) + at;
    if (version == 4) return SyncSafe(raw);
    return (static_cast<std::uint32_t>(raw[0]) << 24) | (static_cast<std::uint32_t>(raw[1]) << 16) |
        (static_cast<std::uint32_t>(raw[2]) << 8) | static_cast<std::uint32_t>(raw[3]);
}

// Image bytes after the encoding, mime type, picture type and description of an APIC body.
std::string ApicImage(const std::string& bytes, std::size_t at, std::size_t end) {
    if (at + 2 > end) return {};
    std::size_t cursor = at;
    const auto encoding = static_cast<unsigned char>(bytes[cursor]);
    ++cursor;
    while (cursor < end && bytes[cursor]) ++cursor;  // mime type
    ++cursor;
    ++cursor;  // picture type
    if (encoding == 1 || encoding == 2) {
        while (cursor + 1 < end && (bytes[cursor] || bytes[cursor + 1])) cursor += 2;
        cursor += 2;
    } else {
        while (cursor < end && bytes[cursor]) ++cursor;
        ++cursor;
    }
    if (cursor >= end) return {};
    return bytes.substr(cursor, end - cursor);
}

// First picture frame of an ID3v2 tag (APIC, or PIC in v2.2), returned as raw image bytes.
std::string Id3Picture(const std::string& bytes) {
    if (bytes.size() < 10 || bytes.compare(0, 3, "ID3") != 0) return {};
    const auto version = static_cast<unsigned char>(bytes[3]);
    if (version < 2 || version > 4) return {};
    const auto flags = static_cast<unsigned char>(bytes[5]);
    if ((flags & 0x80) != 0) return {};  // unsynchronised tags would need unscrambling
    const auto tagSize = static_cast<std::size_t>(
        SyncSafe(reinterpret_cast<const unsigned char*>(bytes.data()) + 6));
    const std::size_t limit = std::min(bytes.size(), static_cast<std::size_t>(10) + tagSize);
    std::size_t at = 10;
    if ((flags & 0x40) != 0 && at + 4 <= limit) {
        // Extended header: the 2.3 size excludes its own four bytes, the 2.4 one includes them.
        const auto* raw = reinterpret_cast<const unsigned char*>(bytes.data()) + at;
        std::size_t extended = version == 4 ? SyncSafe(raw)
            : (static_cast<std::size_t>(raw[0]) << 24) | (static_cast<std::size_t>(raw[1]) << 16) |
              (static_cast<std::size_t>(raw[2]) << 8) | static_cast<std::size_t>(raw[3]);
        if (version == 3) extended += 4;
        if (extended <= limit - at) at += extended;
    }
    if (version == 2) {
        while (at + 6 <= limit) {
            const std::string id = bytes.substr(at, 3);
            if (id == std::string(3, '\0')) break;
            const auto* raw = reinterpret_cast<const unsigned char*>(bytes.data()) + at;
            const std::size_t size = (static_cast<std::size_t>(raw[3]) << 16) |
                (static_cast<std::size_t>(raw[4]) << 8) | static_cast<std::size_t>(raw[5]);
            at += 6;
            if (size == 0 || at + size > limit) break;
            if (id == "PIC" && size > 5) {
                std::size_t cursor = at + 5;  // encoding, 3 byte format, picture type
                while (cursor < at + size && bytes[cursor]) ++cursor;
                ++cursor;
                if (cursor < at + size) return bytes.substr(cursor, at + size - cursor);
            }
            at += size;
        }
        return {};
    }
    while (at + 10 <= limit) {
        const std::string id = bytes.substr(at, 4);
        if (id[0] == '\0') break;
        // 2.4 declares sync-safe frame sizes; encoders that ignore this are common enough
        // that a frame running past the tag is re-read with the other interpretation.
        std::size_t size = FrameSize(bytes, at + 4, version);
        if (at + 10 + size > limit) {
            const auto other = version == 4 ? FrameSize(bytes, at + 4, 3) : FrameSize(bytes, at + 4, 4);
            if (at + 10 + other <= limit) size = other;
        }
        at += 10;
        if (size == 0 || at + size > limit) break;
        if (id == "APIC") {
            if (auto image = ApicImage(bytes, at, at + size); !image.empty()) return image;
        }
        at += size;
    }
    // Last resort: a frame chain we could not walk still leaves the marker in the tag.
    for (std::size_t pos = 10; pos + 14 < limit; ++pos) {
        if (bytes.compare(pos, 4, "APIC") != 0) continue;
        const auto body = pos + 10;
        const std::size_t declared = FrameSize(bytes, pos + 4, 4);
        const auto end = declared && body + declared <= limit ? body + declared
            : std::min(limit, body + kEmbeddedHeadBytes);
        if (auto image = ApicImage(bytes, body, end); !image.empty()) return image;
    }
    return {};
}

}  // namespace

MusicNasClient::MusicNasClient() = default;
MusicNasClient::~MusicNasClient() = default;

std::string MusicNasClient::NormalizeServer(std::string server) {
    while (!server.empty() && (server.back() == '/' || server.back() == ' ')) server.pop_back();
    while (!server.empty() && server.front() == ' ') server.erase(server.begin());
    for (const std::string_view scheme : {"http://", "https://"}) {
        if (server.rfind(scheme, 0) == 0) server.erase(0, scheme.size());
    }
    if (server.find('/') != std::string::npos) server.erase(server.find('/'));
    if (!ValidServer(server)) return {};
    return server;
}

bool MusicNasClient::ValidServer(std::string_view server) noexcept {
    if (server.empty() || server.size() > 255) return false;
    for (const char value : server) {
        const bool plain = std::isalnum(static_cast<unsigned char>(value)) || value == '.' ||
            value == '-' || value == ':' || value == '_';
        if (!plain) return false;
    }
    return true;
}

bool MusicNasClient::Login(const std::string& server, const std::string& user,
    const std::string& password, const std::function<bool()>& cancelled, std::string& error) {
    error.clear();
    const auto host = NormalizeServer(server);
    if (host.empty()) { error = "server"; return false; }
    if (user.empty() || user.size() > 128) { error = "account"; return false; }
    if (password.empty() || password.size() > 256) { error = "password"; return false; }
    const std::string path = "/webapi/entry.cgi?api=SYNO.API.Auth&version=6&method=login&account=" +
        PercentEncode(user) + "&passwd=" + PercentEncode(password) +
        "&session=AudioStation&format=sid&device_name=Lume";
    long status = 0;
    const auto body = Get(host, path, cancelled, error, status);
    if (body.empty()) { if (error == "http-status") error = "login"; return false; }
    const auto json = Json::parse(body, nullptr, false);
    if (json.is_discarded() || !json.is_object()) { error = "login"; return false; }
    if (!json.value("success", false)) {
        error = AuthError(json.contains("error") && json["error"].is_object()
            ? json["error"].value("code", 0) : 0);
        return false;
    }
    const auto data = json.find("data");
    if (data == json.end() || !data->is_object()) { error = "login"; return false; }
    const auto sid = JsonString(*data, "sid");
    if (sid.empty() || sid.size() > 256) { error = "login"; return false; }
    sid_ = sid;
    server_ = host;
    user_ = user;
    return true;
}

void MusicNasClient::Logout() {
    if (!sid_.empty() && !server_.empty()) {
        std::string error;
        long status = 0;
        Get(server_, "/webapi/entry.cgi?api=SYNO.API.Auth&version=6&method=logout&session=AudioStation&_sid=" +
            PercentEncode(sid_), {}, error, status);
    }
    sid_.clear();
}

std::string MusicNasClient::Request(const std::string& url,
    const std::function<bool()>& cancelled, std::string& error, long& status,
    std::size_t maxBytes) const {
    return Get(server_, url, cancelled, error, status, maxBytes);
}

bool MusicNasClient::ListSongs(const std::function<bool()>& cancelled,
    std::vector<NasSong>& songs, std::string& error) {
    songs.clear();
    error.clear();
    if (sid_.empty()) { error = "signed-out"; return false; }
    std::size_t offset = 0;
    for (;;) {
        if (cancelled && cancelled()) { error = "cancelled"; return false; }
        long status = 0;
        const std::string path = "/webapi/AudioStation/song.cgi?api=SYNO.AudioStation.Song"
            "&version=3&method=list&library=all&additional=song_tag,song_audio&limit=" +
            std::to_string(kPageSize) + "&offset=" + std::to_string(offset) +
            "&_sid=" + PercentEncode(sid_);
        const auto body = Request(path, cancelled, error, status, kMaxJsonBytes);
        if (body.empty()) {
            if (error == "cancelled") return false;
            if (!songs.empty()) return true;  // keep what we already have
            if (error == "http-status") error = "catalog";
            return false;
        }
        const auto json = Json::parse(body, nullptr, false);
        if (json.is_discarded() || !json.is_object() || !json.value("success", false)) {
            if (!songs.empty()) return true;
            error = "catalog";
            return false;
        }
        const auto data = json.find("data");
        if (data == json.end() || !data->is_object()) { error = "catalog"; return false; }
        const auto list = data->find("songs");
        std::size_t page = 0;
        if (list != data->end() && list->is_array()) {
            for (const auto& item : *list) {
                if (songs.size() >= kMaxSongs) break;
                if (!item.is_object()) continue;
                NasSong song;
                song.id = JsonString(item, "id");
                if (song.id.empty()) continue;
                song.title = JsonString(item, "title");
                song.artist = JsonString(item, "artist");
                song.album = JsonString(item, "album");
                song.path = JsonString(item, "path");
                song.coverId = CoverIdOf(item);
                song.extension = LowerExtension(song.path);
                // Real payload: tags and audio properties live under "additional".
                if (const auto additional = item.find("additional");
                    additional != item.end() && additional->is_object()) {
                    if (const auto tag = additional->find("song_tag");
                        tag != additional->end() && tag->is_object()) {
                        if (song.artist.empty()) song.artist = JsonString(*tag, "artist");
                        if (song.artist.empty()) song.artist = JsonString(*tag, "album_artist");
                        if (song.album.empty()) song.album = JsonString(*tag, "album");
                    }
                    if (const auto audio = additional->find("song_audio");
                        audio != additional->end() && audio->is_object()) {
                        const auto duration = audio->find("duration");
                        if (duration != audio->end() && duration->is_number())
                            song.duration = duration->get<double>();
                        const auto size = audio->find("filesize");
                        if (size != audio->end() && size->is_number() && size->get<double>() > 0)
                            song.bytes = static_cast<std::uint64_t>(size->get<double>());
                    }
                }
                if (song.duration <= 0.0) {
                    const auto duration = item.find("duration");
                    if (duration != item.end() && duration->is_number())
                        song.duration = duration->get<double>();
                }
                if (song.title.empty()) {
                    const auto slash = song.path.find_last_of('/');
                    song.title = slash == std::string::npos ? song.path : song.path.substr(slash + 1);
                }
                songs.push_back(std::move(song));
                ++page;
            }
        }
        offset += page;
        const auto total = data->find("total");
        if (page == 0 || (total != data->end() && total->is_number() &&
            offset >= total->get<std::size_t>())) break;
        if (page < kPageSize) break;
    }
    return true;
}

std::string MusicNasClient::Cover(const NasSong& song, int size,
    const std::function<bool()>& cancelled) {
    if (sid_.empty()) return {};
    // Newer builds expose per-song covers through the song id; older ones use cover_id.
    const std::string selector = !song.coverId.empty()
        ? "cover_id=" + PercentEncode(song.coverId)
        : (!song.id.empty() ? "id=" + PercentEncode(song.id) : std::string{});
    if (selector.empty()) return {};
    const int requested = size >= 1024 ? std::min(size, 2048) : 640;
    std::string error;
    long status = 0;
    std::string body;
    const std::string path = "/webapi/AudioStation/cover.cgi?api=SYNO.AudioStation.Cover"
        "&version=3&method=getcover&" + selector +
        "&size=" + std::to_string(requested) + "&_sid=" + PercentEncode(sid_);
    if (!Fetch(Wide("http://" + server_ + path), cancelled, error, status, kMaxCoverBytes, &body,
        nullptr)) return {};
    return ToPng(body);
}

std::string MusicNasClient::Artwork(const NasSong& song, int size,
    const std::function<bool()>& cancelled) {
    if (auto png = Cover(song, size, cancelled); !png.empty()) return png;
    return EmbeddedArtwork(song, cancelled);
}

std::string MusicNasClient::EmbeddedArtwork(const NasSong& song,
    const std::function<bool()>& cancelled) {
    const auto url = StreamUrl(song.id);
    if (url.empty()) return {};
    std::string error;
    long status = 0;
    std::string head;
    if (!Fetch(url, cancelled, error, status, kEmbeddedHeadBytes, &head, nullptr,
        L"bytes=0-1048575")) return {};
    if (head.size() < 10 || head.compare(0, 3, "ID3") != 0) {
        diag::Log("music-nas", "embed " + song.id + ": no ID3 head (" + std::to_string(head.size()) + ")");
        return {};
    }
    const auto tagSize = static_cast<std::size_t>(
        SyncSafe(reinterpret_cast<const unsigned char*>(head.data()) + 6));
    const std::size_t required = 10 + tagSize;
    if (required > head.size()) {
        // The tag is larger than the probe window: fetch exactly the tag.
        if (required > kMaxEmbeddedTagBytes) return {};
        const std::wstring range = L"bytes=0-" + std::to_wstring(required - 1);
        head.clear();
        std::string retryError;
        long retryStatus = 0;
        if (!Fetch(url, cancelled, retryError, retryStatus, required, &head, nullptr,
            range.c_str())) return {};
    }
    const auto picture = Id3Picture(head);
    const auto png = ToPng(picture);
    diag::Log("music-nas", "embed " + song.id + ": head=" + std::to_string(head.size()) +
        " tag=" + std::to_string(tagSize) + " picture=" + std::to_string(picture.size()) +
        " png=" + std::to_string(png.size()));
    return png;
}

music::LocalLyricsResult MusicNasClient::Lyrics(const std::string& songId,
    const std::function<bool()>& cancelled) const {
    music::LocalLyricsResult result;
    if (sid_.empty()) { result.error = "signed-out"; return result; }
    std::string error;
    long status = 0;
    // Audio Station answers the lyric through getlyrics; query is rejected with 103.
    const std::string base = "/webapi/AudioStation/lyrics.cgi?api=SYNO.AudioStation.Lyrics"
        "&version=2&method=";
    const std::string tail = "&id=" + PercentEncode(songId) + "&_sid=" + PercentEncode(sid_);
    nlohmann::json json;
    for (const auto* method : {"getlyrics", "query"}) {
        error.clear();
        const auto body = Get(server_, base + method + tail, cancelled, error, status);
        if (body.empty()) continue;
        json = Json::parse(body, nullptr, false);
        if (!json.is_discarded() && json.is_object() && json.value("success", false)) break;
        if (cancelled()) { result.error = "cancelled"; return result; }
    }
    if (json.is_discarded() || !json.is_object() || !json.value("success", false)) {
        result.error = error.empty() ? "lyrics" : error;
        return result;
    }
    const auto data = json.find("data");
    if (data == json.end()) { result.error = "lyrics"; return result; }
    std::string text;
    if (data->is_object()) {
        for (const auto* key : {"lyrics", "lyric", "text"}) {
            const auto value = data->find(key);
            if (value != data->end() && value->is_string()) { text = value->get<std::string>(); break; }
        }
    } else if (data->is_string()) {
        text = data->get<std::string>();
    }
    if (text.empty()) { result.error = "empty"; return result; }
    if (text.size() > music::kLyricsMaxFileBytes) text.resize(music::kLyricsMaxFileBytes);
    result = music::ParseLrc(text, 0);
    return result;
}

std::wstring MusicNasClient::StreamUrl(const std::string& songId) const {
    if (sid_.empty() || songId.empty()) return {};
    return Wide("http://" + server_ + "/webapi/AudioStation/stream.cgi?api=SYNO.AudioStation.Stream"
        "&version=2&method=stream&id=" + PercentEncode(songId) + "&_sid=" + PercentEncode(sid_));
}

std::wstring MusicNasClient::CacheDirectory() {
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

std::wstring MusicNasClient::EnsureCached(const NasSong& song,
    const std::function<bool()>& cancelled, std::string& error) {
    error.clear();
    const auto directory = CacheDirectory();
    if (directory.empty()) { error = "cache"; return {}; }
    const auto key = std::to_string(Fnv(server_ + "|" + song.id));
    const auto extension = Wide(song.extension.empty() ? std::string("mp3") : song.extension);
    // The name says what the file is: the Audio Station id plus the title. An
    // opaque hash told the user nothing about what the cache folder held.
    const auto named = fs::path(directory) /
        (L"nas-" + CacheNamePart(Wide(song.id)) +
            (song.title.empty() ? std::wstring{} : L"-" + CacheNamePart(Wide(song.title))) +
            L"." + extension);
    const auto legacy = fs::path(directory) / (L"nas-" + Wide(key) + L"." + extension);
    // One song, one copy: a mirror staged from the Z: mount holds the same bytes,
    // so the redundant one is dropped once the readable name is in place.
    const auto dropDuplicates = [&](const fs::path& keep) {
        const auto duplicate = music::FindCachedCopy(keep.wstring());
        if (duplicate.empty() || duplicate == keep.wstring()) return;
        std::error_code dropped;
        fs::remove(fs::path(duplicate), dropped);
        if (!dropped) diag::Log("music-nas", "cache dedupe " + song.id);
    };
    std::error_code ignored;
    if (fs::exists(named, ignored) && fs::file_size(named, ignored) > 0) {
        dropDuplicates(named);
        return named.wstring();
    }
    if (fs::exists(legacy, ignored) && fs::file_size(legacy, ignored) > 0) {
        // Rename the copy already on disk instead of downloading it again.
        std::error_code failed;
        fs::rename(legacy, named, failed);
        if (failed) return legacy.wstring();
        dropDuplicates(named);
        return named.wstring();
    }
    const auto url = StreamUrl(song.id);
    if (url.empty()) { error = "signed-out"; return {}; }
    const fs::path part = named.wstring() + L".part";
    HANDLE file = CreateFileW(part.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
        FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) { error = "cache"; return {}; }
    long status = 0;
    const bool ok = Fetch(url, cancelled, error, status, kMaxAudioBytes, nullptr, file);
    CloseHandle(file);
    if (!ok) {
        DeleteFileW(part.c_str());
        if (error == "http-status") error = "stream";
        return {};
    }
    // The same song may already be cached from the Z: mount; keep one copy and
    // drop the one just downloaded instead of storing the bytes twice.
    if (const auto existing = music::FindCachedCopy(part.wstring()); !existing.empty()) {
        std::error_code dropped;
        fs::remove(part, dropped);
        return existing;
    }
    std::error_code failure;
    fs::remove(named, failure);
    fs::rename(part, named, failure);
    if (failure) {
        fs::remove(part, failure);
        error = "cache";
        return {};
    }
    return named.wstring();
}

}  // namespace lume::platform
