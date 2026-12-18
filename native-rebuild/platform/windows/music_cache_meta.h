#pragma once

#include "core/music/music_lyrics.h"
#include "platform/windows/music_metadata.h"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace lume::music {

inline constexpr std::size_t kMaxCachedMetaBytes = 8 * 1024;
inline constexpr std::size_t kMaxCachedCoverBytes = kMaxMusicArtworkBytes;
inline constexpr std::size_t kMaxCachedLyricsBytes = kLyricsMaxFileBytes;
inline constexpr std::uint64_t kDefaultCachedMetaLimit = 64ull * 1024 * 1024;

// Metadata that survives a restart beside the streamed audio copy: the song keeps
// its title, sleeve and lyrics even when the provider or its CDN is unreachable.
// Files live in <music-cache>/meta/<track>-{json,png,lrc}, keyed by the platform
// track identity only, so every quality level of one song shares one entry.
struct CachedTrackMeta {
    std::string id;  // provider:rawId, the platform identity the page already uses
    std::string title;
    std::string artist;
    std::string album;
    double duration = 0.0;
    std::string quality;    // level of the copy that was stored last
    std::string audioFile;  // cached audio file name, empty until the copy exists
    bool cover = false;
    bool lyrics = false;
    // True once the cached copy already carries the tags, so a repeat play does not
    // read a 40 MB file just to find nothing left to do.
    bool tagsEmbedded = false;
    std::int64_t updated = 0;  // Unix seconds; zero means "never written"
};

// Empty when the cache directory is unavailable.
std::wstring CachedMetaDirectory() noexcept;
// Filesystem-safe, stable stem for one platform identity ("kugou-<id>").
std::string CachedMetaStem(std::string_view trackId) noexcept;

bool WriteCachedMeta(const CachedTrackMeta& meta) noexcept;
std::optional<CachedTrackMeta> ReadCachedMeta(std::string_view trackId) noexcept;

// Re-encodes any supported image to a 256 px PNG and stores it; false when the
// bytes are not an image or exceed the artwork budget.
bool StoreCachedCover(std::string_view trackId, std::string_view bytes) noexcept;
bool HasCachedCover(std::string_view trackId) noexcept;
std::string CachedCoverBytes(std::string_view trackId) noexcept;
std::wstring CachedCoverPath(std::string_view trackId) noexcept;

// Plain LRC text, validated before it is accepted.
bool StoreCachedLyrics(std::string_view trackId, std::string_view lrc) noexcept;
std::string CachedLyrics(std::string_view trackId) noexcept;

void ForgetCachedMeta(std::string_view trackId) noexcept;
std::uint64_t CachedMetaBytes() noexcept;
// Drops entries whose audio copy is gone and enforces the byte budget.
void TrimCachedMeta(std::uint64_t limitBytes = kDefaultCachedMetaLimit) noexcept;

// Timeline lyrics as LRC: one timestamp per line, the translation on its own line.
std::string EncodeCachedLyrics(const std::vector<LyricLine>& lines) noexcept;

}  // namespace lume::music
