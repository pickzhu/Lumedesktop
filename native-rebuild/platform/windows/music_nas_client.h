#pragma once

#include "core/music/music_lyrics.h"

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace lume::platform {

// One song as Audio Station knows it. `id` is the Audio Station song id, which is
// what Stream/Cover/Lyrics expect; `path` is informational only.
struct NasSong {
    std::string id;
    std::string title;
    std::string artist;
    std::string album;
    std::string path;
    std::string coverId;
    std::string extension = "mp3";
    double duration = 0.0;
    // Audio frame size as Audio Station reports it; used as the library's byte count.
    std::uint64_t bytes = 0;
};

// Synology Audio Station client over plain HTTP on the local network. Every call is
// blocking and honors `cancelled` between chunks; the caller owns the thread.
class MusicNasClient final {
public:
    MusicNasClient();
    ~MusicNasClient();
    MusicNasClient(const MusicNasClient&) = delete;
    MusicNasClient& operator=(const MusicNasClient&) = delete;

    // "192.168.3.8:8000", "http://192.168.3.8:8000" and trailing slashes all normalize
    // to host[:port]. Empty result means the address is not usable.
    static std::string NormalizeServer(std::string server);
    static bool ValidServer(std::string_view server) noexcept;

    bool Login(const std::string& server, const std::string& user, const std::string& password,
        const std::function<bool()>& cancelled, std::string& error);
    void Logout();
    bool SignedIn() const { return !sid_.empty(); }
    const std::string& Server() const { return server_; }
    const std::string& User() const { return user_; }

    // Paged Audio Station song list. Stops early (partial list) only on cancellation.
    bool ListSongs(const std::function<bool()>& cancelled, std::vector<NasSong>& songs,
        std::string& error);

    // Cover art as PNG bytes (empty when the server has none for this song).
    std::string Cover(const NasSong& song, int size, const std::function<bool()>& cancelled);

    // Cover art from Audio Station, falling back to the ID3 APIC frame inside the file
    // itself: DSMs that never indexed artwork only have the embedded picture.
    std::string Artwork(const NasSong& song, int size, const std::function<bool()>& cancelled);

    music::LocalLyricsResult Lyrics(const std::string& songId,
        const std::function<bool()>& cancelled) const;

    // Stream URL for the cached download. Carries the session id, so it is derived on
    // demand and never persisted.
    std::wstring StreamUrl(const std::string& songId) const;

    // Downloads the song into <cache>/nas-<key>.<ext>; returns the local path, or empty
    // on failure (error explains why). Existing cached copies are reused.
    std::wstring EnsureCached(const NasSong& song, const std::function<bool()>& cancelled,
        std::string& error);

    static std::wstring CacheDirectory();

private:
    std::string Request(const std::string& url, const std::function<bool()>& cancelled,
        std::string& error, long& status, std::size_t maxBytes) const;
    // Reads the head of the stream (ID3v2 tag lives there) and pulls out the picture.
    std::string EmbeddedArtwork(const NasSong& song, const std::function<bool()>& cancelled);

    std::string sid_;
    std::string server_;
    std::string user_;
};

}  // namespace lume::platform
