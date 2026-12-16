#include "apps/shell/music_nas_session.h"
#include "platform/windows/diagnostics/runtime_log.h"
#include "platform/windows/text_util.h"
#include "vendor/nlohmann/json.hpp"

#include <windows.h>
#include <wincrypt.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cmath>
#include <cstring>
#include <map>
#include <mutex>
#include <set>
#include <thread>
#include <utility>

namespace lume::shell {
namespace {

using Json = nlohmann::json;
using lume::text::Utf8;
using lume::text::Wide;
using lume::platform::NasSong;
namespace diag = lume::platform::windows::diag;

constexpr std::size_t kMaxAccountBytes = 64 * 1024;
constexpr std::size_t kMaxCovers = 200;
constexpr std::size_t kMaxArtworks = 64;
constexpr int kCoverSize = 400;

bool ReadFileBytes(const std::filesystem::path& path, std::size_t limit, std::string& out) {
    out.clear();
    const HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
        OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER size{};
    if (!GetFileSizeEx(file, &size) || size.QuadPart < 0 ||
        static_cast<std::uint64_t>(size.QuadPart) > limit) {
        CloseHandle(file);
        return false;
    }
    out.resize(static_cast<std::size_t>(size.QuadPart));
    std::size_t done = 0;
    bool ok = true;
    while (done < out.size()) {
        DWORD read = 0;
        const auto chunk = static_cast<DWORD>(std::min<std::size_t>(out.size() - done, 1 << 16));
        if (!ReadFile(file, out.data() + done, chunk, &read, nullptr) || !read) { ok = false; break; }
        done += read;
    }
    CloseHandle(file);
    if (!ok) out.clear();
    return ok;
}

bool WriteFileBytes(const std::filesystem::path& path, const std::string& bytes) {
    std::error_code ec;
    std::filesystem::create_directories(path.parent_path(), ec);
    auto temporary = path;
    temporary += L".tmp";
    const HANDLE file = CreateFileW(temporary.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
        FILE_ATTRIBUTE_NORMAL | FILE_FLAG_WRITE_THROUGH, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;
    std::size_t done = 0;
    bool ok = true;
    while (done < bytes.size()) {
        DWORD written = 0;
        const auto chunk = static_cast<DWORD>(std::min<std::size_t>(bytes.size() - done, 1 << 16));
        if (!WriteFile(file, bytes.data() + done, chunk, &written, nullptr) || !written) { ok = false; break; }
        done += written;
    }
    CloseHandle(file);
    if (!ok) { DeleteFileW(temporary.c_str()); return false; }
    return MoveFileExW(temporary.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != 0;
}

std::string ToHex(const std::string& bytes) {
    static constexpr char kDigits[] = "0123456789abcdef";
    std::string text;
    text.reserve(bytes.size() * 2);
    for (const unsigned char c : bytes) {
        text.push_back(kDigits[c >> 4]);
        text.push_back(kDigits[c & 0x0f]);
    }
    return text;
}

std::string FromHex(std::string_view text) {
    const auto digit = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    };
    if (text.size() % 2) return {};
    std::string bytes;
    bytes.reserve(text.size() / 2);
    for (std::size_t i = 0; i < text.size(); i += 2) {
        const auto high = digit(text[i]), low = digit(text[i + 1]);
        if (high < 0 || low < 0) return {};
        bytes.push_back(static_cast<char>((high << 4) | low));
    }
    return bytes;
}

bool Protect(std::string_view plain, std::string& hex) {
    if (plain.empty()) return false;
    DATA_BLOB input{static_cast<DWORD>(plain.size()), reinterpret_cast<BYTE*>(const_cast<char*>(plain.data()))};
    DATA_BLOB output{};
    if (!CryptProtectData(&input, L"Lume NAS", nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &output))
        return false;
    hex = ToHex(std::string(reinterpret_cast<const char*>(output.pbData), output.cbData));
    LocalFree(output.pbData);
    return true;
}

bool Unprotect(std::string_view hex, std::string& plain) {
    const auto bytes = FromHex(hex);
    if (bytes.empty()) return false;
    DATA_BLOB input{static_cast<DWORD>(bytes.size()), reinterpret_cast<BYTE*>(const_cast<char*>(bytes.data()))};
    DATA_BLOB output{};
    if (!CryptUnprotectData(&input, nullptr, nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &output))
        return false;
    plain.assign(reinterpret_cast<const char*>(output.pbData), output.cbData);
    LocalFree(output.pbData);
    return true;
}

// Song ids may contain '#', which separates the id from the file extension.
std::string EncodeId(std::string_view id) {
    static constexpr char kDigits[] = "0123456789ABCDEF";
    std::string out;
    for (const unsigned char c : id) {
        if ((c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
            c == '-' || c == '_' || c == '.' || c == ':') {
            out.push_back(static_cast<char>(c));
        } else {
            out.push_back('%');
            out.push_back(kDigits[c >> 4]);
            out.push_back(kDigits[c & 0x0f]);
        }
    }
    return out;
}

std::string DecodeId(std::string_view text) {
    const auto digit = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        return -1;
    };
    std::string out;
    for (std::size_t i = 0; i < text.size(); ++i) {
        if (text[i] == '%' && i + 2 < text.size()) {
            const auto high = digit(text[i + 1]), low = digit(text[i + 2]);
            if (high >= 0 && low >= 0) {
                out.push_back(static_cast<char>((high << 4) | low));
                i += 2;
                continue;
            }
        }
        out.push_back(text[i]);
    }
    return out;
}

bool AudioExtension(std::string_view extension) {
    static const std::set<std::string, std::less<>> kAllowed{
        "mp3", "flac", "m4a", "aac", "ogg", "oga", "opus", "wav", "wma", "ape", "alac", "aiff", "aif"};
    return kAllowed.count(std::string(extension)) > 0;
}

std::string Lower(std::string text) {
    for (auto& c : text) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return text;
}

std::string SongExtension(const NasSong& song) {
    auto extension = Lower(song.extension);
    if (extension.empty()) {
        const auto dot = song.path.find_last_of('.');
        if (dot != std::string::npos) extension = Lower(song.path.substr(dot + 1));
    }
    if (!AudioExtension(extension)) extension = "mp3";
    return extension;
}

std::string BaseName(const std::string& path) {
    const auto slash = path.find_last_of("/\\");
    return slash == std::string::npos ? path : path.substr(slash + 1);
}

}  // namespace

struct MusicNasSession::Impl {
    explicit Impl(MusicNasOptions input) : options(std::move(input)) {}

    void Post() const {
        const auto message = StateJson();
        {
            std::lock_guard<std::mutex> guard(outbox);
            if (pending.size() >= 32) pending.erase(pending.begin());
            pending.push_back(message);
        }
        if (!options.wake) return;
        try { options.wake(); } catch (...) {}
    }

    std::vector<std::wstring> Drain() {
        std::vector<std::wstring> out;
        {
            std::lock_guard<std::mutex> guard(outbox);
            out.swap(pending);
        }
        return out;
    }

    std::wstring StateJson() const {
        std::lock_guard<std::mutex> guard(mutex);
        return Wide(Json{{"version", 1}, {"scope", "musicNas"}, {"type", "music-nas-state"},
            {"status", status}, {"server", server}, {"user", user}, {"tracks", tracks},
            {"error", error}, {"revision", revision}}.dump());
    }

    void SetStatus(std::string value, std::string message = {}) {
        {
            std::lock_guard<std::mutex> guard(mutex);
            status = std::move(value);
            error = std::move(message);
        }
        Repost();
    }

    // Bumps the revision so the page never drops a state it has already seen.
    void Repost() {
        {
            std::lock_guard<std::mutex> guard(mutex);
            ++revision;
        }
        Post();
    }

    std::filesystem::path AccountPath() const { return options.root / "account.json"; }

    void LoadAccount() {
        std::string bytes, plain;
        if (!ReadFileBytes(AccountPath(), kMaxAccountBytes, bytes)) return;
        const auto json = Json::parse(bytes, nullptr, false);
        if (json.is_discarded() || !json.is_object()) return;
        const auto savedServer = json.value("server", std::string{});
        const auto savedUser = json.value("user", std::string{});
        if (savedServer.empty() || savedUser.empty() || !Unprotect(json.value("secret", std::string{}), plain))
            return;
        std::lock_guard<std::mutex> guard(mutex);
        server = savedServer;
        user = savedUser;
        password = plain;
        remember = true;
    }

    void SaveAccount() const {
        std::string secret, savedServer, savedUser;
        {
            std::lock_guard<std::mutex> guard(mutex);
            if (!remember || password.empty()) return;
            savedServer = server;
            savedUser = user;
            secret = password;
        }
        std::string hex;
        if (!Protect(secret, hex)) return;
        const auto bytes = Json{{"version", 1}, {"server", savedServer}, {"user", savedUser},
            {"secret", hex}}.dump();
        WriteFileBytes(AccountPath(), bytes);
    }

    void DropAccount() const {
        std::error_code ec;
        std::filesystem::remove(AccountPath(), ec);
    }

    // Caller holds `io`.
    bool SignedInLocked(const std::function<bool()>& cancelled) {
        if (client.SignedIn()) return true;
        std::string savedServer, savedUser, savedPassword;
        {
            std::lock_guard<std::mutex> guard(mutex);
            savedServer = server;
            savedUser = user;
            savedPassword = password;
        }
        if (savedServer.empty() || savedUser.empty() || savedPassword.empty()) {
            diag::Log("music-nas", "sign-in skipped: no saved account");
            return false;
        }
        std::string failure;
        if (!client.Login(savedServer, savedUser, savedPassword, cancelled, failure)) {
            diag::Log("music-nas", "login failed: " + (failure.empty() ? std::string("login") : failure));
            SetStatus("error", failure.empty() ? "login-failed" : failure);
            return false;
        }
        return true;
    }

    void SignIn(std::string inputServer, std::string inputUser, std::string inputPassword) {
        const auto normalized = lume::platform::MusicNasClient::NormalizeServer(inputServer);
        if (!lume::platform::MusicNasClient::ValidServer(normalized)) {
            SetStatus("error", "invalid-server");
            return;
        }
        if (inputUser.empty() || inputUser.size() > 128) { SetStatus("error", "invalid-account"); return; }
        if (inputPassword.empty() || inputPassword.size() > 256) { SetStatus("error", "invalid-password"); return; }
        JoinWorker();
        {
            std::lock_guard<std::mutex> guard(mutex);
            server = normalized;
            user = inputUser;
            password = inputPassword;
            tracks = 0;
            remember = true;
        }
        SetStatus("loading");
        StartWorker([this] { Sync(true); });
    }

    void SignOut() {
        JoinWorker();
        {
            std::lock_guard<std::mutex> guard(io);
            client.Logout();
        }
        {
            std::lock_guard<std::mutex> guard(mutex);
            password.clear();
            tracks = 0;
            remember = false;
        }
        DropAccount();
        if (options.publish) {
            try { options.publish({}, true); } catch (...) {}
        }
        SetStatus("signed-out");
    }

    void Refresh() {
        bool signedIn = false;
        {
            std::lock_guard<std::mutex> guard(mutex);
            signedIn = !server.empty() && !password.empty();
        }
        if (!signedIn) { SetStatus("signed-out", "account-required"); return; }
        JoinWorker();
        StartWorker([this] { Sync(false); });
    }

    void StartWorker(std::function<void()> work) {
        std::lock_guard<std::mutex> guard(mutex);
        if (stopping.load() || worker.joinable()) return;
        workerCancel = false;
        try { worker = std::thread(std::move(work)); } catch (...) { SetStatus("error", "thread-failed"); }
    }

    void JoinWorker() {
        if (!worker.joinable()) return;
        if (worker.get_id() == std::this_thread::get_id()) return;
        const auto self = std::this_thread::get_id();
        workerCancel = true;
        // A catalog pass exits at its next cancellation check.
        worker.join();
        workerCancel = false;
        (void)self;
    }

    void Start() {
        LoadAccount();
        std::string currentServer;
        {
            std::lock_guard<std::mutex> guard(mutex);
            currentServer = server;
        }
        if (currentServer.empty()) {
            diag::Log("music-nas", "start: no saved account");
            SetStatus("signed-out");
            return;
        }
        diag::Log("music-nas", "start: saved account");
        SetStatus("loading");
        StartWorker([this] { Sync(false); });
    }

    void Sync(bool explicitSignIn) {
        if (stopping.load()) return;
        std::lock_guard<std::mutex> lock(io);
        const auto cancelled = [this] { return stopping.load() || workerCancel.load(); };
        if (!SignedInLocked(cancelled)) return; // SignedInLocked already reported the failure.
        if (explicitSignIn) SaveAccount();
        std::vector<NasSong> songs;
        std::string failure;
        if (!client.ListSongs(cancelled, songs, failure)) {
            if (cancelled()) return;
            diag::Log("music-nas", "catalog failed: " + (failure.empty() ? std::string("list-failed") : failure));
            SetStatus("error", failure.empty() ? "list-failed" : failure);
            return;
        }
        // One cover fetch per album image, shared by every song that references it.
        std::map<std::string, std::string> covers;
        std::size_t coversFound = 0;
        std::vector<MusicLibraryRemoteTrack> catalog;
        catalog.reserve(songs.size());
        for (const auto& song : songs) {
            if (cancelled()) return;
            if (song.id.empty()) continue;
            MusicLibraryRemoteTrack item;
            const auto extension = SongExtension(song);
            item.identity = "nas-" + song.id;
            item.track.source = "synology://" + EncodeId(song.id) + "#" + extension;
            const auto fallback = BaseName(song.path);
            item.track.title = song.title.empty() ? fallback : song.title;
            item.track.artist = song.artist;
            item.track.album = song.album;
            item.track.duration = std::isfinite(song.duration) && song.duration > 0.0 ? song.duration : 0.0;
            item.bytes = song.bytes;
            const auto coverKey = song.coverId.empty() ? "#" + song.id : song.coverId;
            if ((!song.coverId.empty() || !song.id.empty()) &&
                (covers.count(coverKey) || covers.size() < kMaxCovers)) {
                auto found = covers.find(coverKey);
                if (found == covers.end())
                    found = covers.emplace(coverKey, client.Artwork(song, kCoverSize, cancelled)).first;
                if (!found->second.empty()) {
                    item.artworkPng = found->second;
                    ++coversFound;
                    // Native surfaces (island, widget) ask for bytes, not paths.
                    if (artworks.size() < kMaxArtworks && !artworks.count(song.id))
                        artworks.emplace(song.id,
                            std::vector<std::uint8_t>(found->second.begin(), found->second.end()));
                }
                diag::Log("music-nas", "art " + song.id + "=" +
                    std::to_string(item.artworkPng.size()) + " key=" + coverKey);
            }
            catalog.push_back(std::move(item));
        }
        if (cancelled()) return;
        const auto count = catalog.size();
        if (options.publish) {
            try { options.publish(std::move(catalog), true); } catch (...) {}
        }
        {
            std::lock_guard<std::mutex> guard(mutex);
            tracks = count;
        }
        diag::Log("music-nas", "catalog songs=" + std::to_string(count) +
            " artwork=" + std::to_string(coversFound));
        SetStatus("signed-in");
    }

    std::string ResolvePlayable(const music::Track& track, const std::function<bool()>& cancelled) {
        const auto id = SongIdOf(track.source);
        if (id.empty()) {
            diag::Log("music-nas", "play failed: no song id in source");
            return {};
        }
        std::lock_guard<std::mutex> lock(io);
        if (!SignedInLocked(cancelled)) {
            diag::Log("music-nas", "play failed: signed out for " + id);
            return {};
        }
        NasSong song;
        song.id = id;
        song.extension = ExtensionOf(track.source);
        // The cached file is named after the song, so the cache folder is readable.
        song.title = track.title;
        std::string failure;
        const auto path = client.EnsureCached(song, cancelled, failure);
        if (path.empty()) {
            diag::Log("music-nas", "play failed: cache " + id + " " +
                (failure.empty() ? std::string("unknown") : failure));
            return {};
        }
        diag::Log("music-nas", "play ready " + id);
        return Utf8(path);
    }

    music::LocalLyricsResult ReadLyrics(const music::Track& track,
        const std::function<bool()>& cancelled) {
        const auto id = SongIdOf(track.source);
        if (id.empty()) return {};
        std::lock_guard<std::mutex> lock(io);
        if (!SignedInLocked(cancelled)) return {};
        auto lyrics = client.Lyrics(id, cancelled);
        if (lyrics.error.empty()) diag::Log("music-nas", "lyrics " + id + " lines=" + std::to_string(lyrics.lines.size()));
        else diag::Log("music-nas", "lyrics " + id + " failed: " + lyrics.error);
        return lyrics;
    }

    std::vector<std::uint8_t> Artwork(const music::Track& track,
        const std::function<bool()>& cancelled) {
        const auto id = SongIdOf(track.source);
        if (id.empty()) return {};
        std::lock_guard<std::mutex> lock(io);
        if (const auto found = artworks.find(id); found != artworks.end()) {
            diag::Log("music-nas", "cover hit " + id + "=" + std::to_string(found->second.size()));
            return found->second;
        }
        if (!SignedInLocked(cancelled)) return {};
        NasSong song;
        song.id = id;
        auto png = client.Artwork(song, kCoverSize, cancelled);
        if (!png.empty()) {
            if (artworks.size() >= kMaxArtworks) artworks.clear();
            artworks.emplace(id, std::vector<std::uint8_t>(png.begin(), png.end()));
            diag::Log("music-nas", "cover " + id + "=" + std::to_string(png.size()));
        }
        return {png.begin(), png.end()};
    }

    static std::string SongIdOf(std::string_view source) {
        if (source.rfind("synology://", 0) != 0) return {};
        auto rest = std::string(source.substr(11));
        const auto hash = rest.find('#');
        if (hash != std::string::npos) rest.resize(hash);
        return DecodeId(rest);
    }

    static std::string ExtensionOf(std::string_view source) {
        const auto hash = source.find('#');
        if (hash == std::string_view::npos) return "mp3";
        auto extension = Lower(std::string(source.substr(hash + 1)));
        if (!AudioExtension(extension)) extension = "mp3";
        return extension;
    }

    bool Managed(std::string_view source) const {
        if (source.rfind("synology://", 0) != 0) return false;
        std::lock_guard<std::mutex> guard(mutex);
        return !server.empty() && !password.empty();
    }

    void Shutdown() {
        {
            std::lock_guard<std::mutex> guard(mutex);
            if (stopping.load()) return;
            stopping = true;
            workerCancel = true;
        }
        JoinWorker();
        std::lock_guard<std::mutex> guard(io);
        client.Logout();
    }

    MusicNasOptions options;
    mutable std::mutex mutex;  // status fields below
    mutable std::mutex io;     // serialised client calls
    mutable std::mutex outbox;
    mutable std::vector<std::wstring> pending;
    lume::platform::MusicNasClient client;
    std::map<std::string, std::vector<std::uint8_t>> artworks;  // io: song id -> PNG
    std::atomic<bool> stopping{false};
    std::atomic<bool> workerCancel{false};
    std::thread worker;
    std::string status = "signed-out", error, server, user, password;
    std::size_t tracks = 0;
    std::uint64_t revision = 0;
    bool remember = false;
};

std::optional<MusicNasCommand> ParseMusicNasCommand(std::wstring_view input) noexcept {
    try {
        if (input.empty() || input.size() > 8192) return {};
        bool invalid = false;
        auto json = Json::parse(input.begin(), input.end(),
            [&](int depth, Json::parse_event_t, Json&) {
                if (depth > 2) invalid = true;
                return true;
            }, false);
        if (invalid || !json.is_object()) return {};
        if (!json.contains("version") || !json["version"].is_number_integer() || json["version"] != 1) return {};
        if (!json.contains("scope") || json["scope"] != "music-nas") return {};
        if (!json.contains("action") || !json["action"].is_string()) return {};
        MusicNasCommand command;
        if (json.contains("request")) {
            if (!json["request"].is_number_unsigned()) return {};
            command.request = json["request"].get<std::uint64_t>();
        }
        command.action = json["action"].get<std::string>();
        const auto text = [](const Json& value, std::size_t limit, std::string& out) {
            if (!value.is_string()) return false;
            out = value.get<std::string>();
            return out.size() <= limit && out.find_first_of(std::string("\r\n\0", 3)) == std::string::npos;
        };
        if (command.action == "login") {
            std::set<std::string> keys{"version", "scope", "action", "request", "server", "user", "password"};
            for (const auto& key : json.items()) {
                if (!keys.count(key.key())) return {};
            }
            for (const auto& key : {"server", "user", "password"})
                if (!json.contains(key)) return {};
            if (!text(json["server"], 128, command.server) || !text(json["user"], 128, command.user) ||
                !text(json["password"], 256, command.password)) return {};
            return command;
        }
        if (command.action == "logout" || command.action == "refresh" || command.action == "snapshot") {
            std::set<std::string> keys{"version", "scope", "action", "request"};
            for (const auto& key : json.items()) {
                if (!keys.count(key.key())) return {};
            }
            return command;
        }
        return {};
    } catch (...) {
        return {};
    }
}

MusicNasSession::MusicNasSession(MusicNasOptions options)
    : impl_(std::make_unique<Impl>(std::move(options))) {}
MusicNasSession::~MusicNasSession() { Shutdown(); }
void MusicNasSession::Start() { impl_->Start(); }
void MusicNasSession::SignIn(std::string server, std::string user, std::string password) {
    impl_->SignIn(std::move(server), std::move(user), std::move(password));
}
void MusicNasSession::SignOut() { impl_->SignOut(); }
void MusicNasSession::Refresh() { impl_->Refresh(); }
bool MusicNasSession::Managed(std::string_view source) const { return impl_->Managed(source); }
std::string MusicNasSession::ResolvePlayable(const music::Track& track,
    const std::function<bool()>& cancelled) {
    try { return impl_->ResolvePlayable(track, cancelled); }
    catch (...) { return {}; }
}
music::LocalLyricsResult MusicNasSession::ReadLyrics(const music::Track& track,
    const std::function<bool()>& cancelled) {
    try { return impl_->ReadLyrics(track, cancelled); }
    catch (...) { return {}; }
}
std::vector<std::uint8_t> MusicNasSession::Artwork(const music::Track& track,
    const std::function<bool()>& cancelled) {
    try { return impl_->Artwork(track, cancelled); }
    catch (...) { return {}; }
}
std::wstring MusicNasSession::State() const { return impl_->StateJson(); }
void MusicNasSession::Republish() { impl_->Repost(); }
std::vector<std::wstring> MusicNasSession::Drain() {
    try { return impl_->Drain(); } catch (...) { return {}; }
}
void MusicNasSession::Shutdown() {
    try { impl_->Shutdown(); } catch (...) {}
}

}  // namespace lume::shell
