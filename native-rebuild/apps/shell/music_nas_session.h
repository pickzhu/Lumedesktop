#pragma once

#include "apps/shell/music_library_session.h"
#include "core/music/music_types.h"
#include "platform/windows/music_nas_client.h"

#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace lume::shell {

struct MusicNasOptions {
    // <user data>/music-nas: holds the saved account (password is DPAPI protected).
    std::filesystem::path root;
    // Wakes the UI thread; queued page messages are returned by Drain() there. WebView2
    // refuses messages posted off its own thread, so the session never posts directly.
    std::function<void()> wake;
    // Called with a finished catalog so the library worker can commit it.
    std::function<void(std::vector<MusicLibraryRemoteTrack>, bool)> publish;
};

struct MusicNasCommand {
    std::string action;  // login | logout | refresh
    std::uint64_t request = 0;
    std::string server, user, password;
};

// Strict page command: {"version":1,"scope":"music-nas","action":...,"request":N,...}
std::optional<MusicNasCommand> ParseMusicNasCommand(std::wstring_view input) noexcept;

// Synology Audio Station account and catalog. Playback and lyric lookups block on the
// network and are expected on the caller's worker thread.
class MusicNasSession final {
public:
    explicit MusicNasSession(MusicNasOptions options);
    ~MusicNasSession();
    MusicNasSession(const MusicNasSession&) = delete;
    MusicNasSession& operator=(const MusicNasSession&) = delete;

    // Restores the saved account and silently re-syncs the catalog in the background.
    void Start();
    void SignIn(std::string server, std::string user, std::string password);
    void SignOut();
    void Refresh();
    // Library availability: NAS entries live as long as the account is usable.
    bool Managed(std::string_view source) const;
    // Blocking: local cache path for a synology:// track, empty on failure.
    std::string ResolvePlayable(const music::Track& track, const std::function<bool()>& cancelled);
    music::LocalLyricsResult ReadLyrics(const music::Track& track,
        const std::function<bool()>& cancelled);
    // Blocking, any thread: the embedded cover PNG for a synology:// track.
    // Served from the memory cache filled by the catalog sync when possible.
    std::vector<std::uint8_t> Artwork(const music::Track& track,
        const std::function<bool()>& cancelled);
    std::wstring State() const;
    // Re-sends the current state with a new revision (page just mounted).
    void Republish();
    // Takes the queued page messages; UI thread only.
    std::vector<std::wstring> Drain();
    void Shutdown();

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace lume::shell
