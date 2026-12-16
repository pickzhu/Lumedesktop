#pragma once

#include "core/music/music_library.h"

#include <filesystem>
#include <functional>
#include <memory>

namespace lume::shell {

struct MusicLibrarySessionOptions {
    // Required absolute, local root. No user-config discovery, no account coupling.
    std::filesystem::path root;
    std::size_t maxTracks = music::kMaxLibraryTracks;
    // Optional cooperative cancellation, checked between files. Must not reenter.
    std::function<bool()> cancelled = {};
    // Sources the app serves itself (a network catalog). They are never inspected on
    // disk; availability follows this predicate instead.
    std::function<bool(std::string_view)> managedSource = {};
};

// A catalog track the app already resolved (title/artist/album/duration/cover). The
// library only stores it and caches the artwork; identity is stable and app-defined.
struct MusicLibraryRemoteTrack {
    music::Track track;
    std::string identity;
    std::string artworkPng;
    // Server-reported size, used for the entry's byte count (0 falls back to 1).
    std::uint64_t bytes = 0;
};

struct MusicLibraryImportFailure {
    std::size_t input = 0;
    std::string error;
};

struct MusicLibraryImportResult {
    std::size_t added = 0;
    std::size_t updated = 0;
    std::size_t unchanged = 0;
    std::vector<MusicLibraryImportFailure> failures;
    std::vector<MusicLibraryImportFailure> warnings;
    // Set for the automatic rescan so the page does not announce a no-op.
    bool background = false;
    // Nonempty means no index changes were committed.
    std::string error;
};

class MusicLibrarySession final {
public:
    explicit MusicLibrarySession(MusicLibrarySessionOptions options);
    ~MusicLibrarySession();
    MusicLibrarySession(const MusicLibrarySession&) = delete;
    MusicLibrarySession& operator=(const MusicLibrarySession&) = delete;

    // Synchronous, single-owner API: parent schedules disk/metadata work off its UI thread.
    // Construction and State are I/O-free. Other calls lazily restore the index.
    bool Restore();
    // Up to 256 selected paths; explicit directories scan up to 1024 audio files,
    // 16384 entries and 16 levels. No background discovery or directory watching.
    MusicLibraryImportResult Import(const std::vector<std::wstring>& paths);
    // Re-scans the folders remembered from earlier folder imports (no dialog needed).
    MusicLibraryImportResult SyncFolders();
    // Commits an app-resolved catalog (network source). prune=true drops entries of the
    // same managed family that the catalog no longer lists.
    MusicLibraryImportResult ImportRemote(const std::vector<MusicLibraryRemoteTrack>& tracks,
        bool prune = false);
    // Native only. Rechecks file identity/access; never expose returned sources to the bridge.
    std::vector<music::Track> Tracks();
    // Re-inspects every local entry and refreshes its availability. A drive or network
    // share mounted after startup (Z: today, anything tomorrow) becomes playable again
    // without re-importing; a still-missing volume fails fast and changes nothing.
    void Revalidate();
    std::optional<music::Track> Resolve(std::string_view id);
    bool Remove(std::string_view id);
    // Local-only queue, <= kMaxMusicTracks; unknown/provider IDs fail without replacing disk state.
    bool SaveQueue(const music::MusicSnapshot& snapshot);
    std::optional<music::MusicSnapshot> RestoredQueue();
    // account: "" or a source group ("local" imports, "nas" account catalog).
    std::wstring State(std::size_t offset = 0, std::size_t limit = 100, std::string_view account = {}) const;
    // Bounded PNG bytes for a native resource handler; never a file path or data URI.
    std::optional<std::string> Artwork(std::string_view id);
    const std::string& LastError() const noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace lume::shell
