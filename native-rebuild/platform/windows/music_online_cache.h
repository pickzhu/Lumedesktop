#pragma once

#include <cstdint>
#include <string>
#include <string_view>

namespace lume::platform {
// Online platforms stream every play from their CDN, so nothing survives the
// session today. These helpers keep the bytes that were actually played, per track
// and per quality, so a repeat play opens a local file instead of downloading again.
//
// The sleeve and the timeline are kept beside the audio in <cache>/meta, and are
// also written into the copy itself, so a cached song stays complete on its own.
// Only what the user really listened to is stored; the budget is enforced by
// deleting the least recently used copies. NAS and imported files are untouched.

// Everything one playback already knows about the track. Only public fields:
// identifiers, display tags and the provider's own image URL.
struct OnlineAudioRequest {
    std::string provider;
    std::string trackId;  // provider:rawId, the identity the page already uses
    std::string title;
    std::string artist;
    std::string album;
    std::string quality;
    std::string url;
    std::string artworkUrl;
    double duration = 0.0;
};

// Local path of a copy that was played before, or empty when this track/quality has
// never finished downloading. A hit refreshes the file's timestamp for the budget.
std::string FindOnlineAudioCache(std::string_view provider, std::string_view trackId,
    std::string_view quality);

// Copies `url` into the cache in the background, together with the tags, the sleeve
// and — once known — the lyrics. Returns immediately: playback keeps streaming the
// URL, and the next play of the same track/quality uses the file.
// Duplicate work for the same key is dropped.
void CacheOnlineAudio(const OnlineAudioRequest& request);

// Rewrites the sleeve and lyrics into a copy that already exists on disk. Used when
// the timeline only arrives after the audio was stored; a file in use is skipped.
void EmbedOnlineAudioMeta(std::string_view provider, std::string_view trackId);

// Total bytes the online copies may occupy (default 6 GiB).
std::uint64_t OnlineAudioCacheLimit();
void SetOnlineAudioCacheLimit(std::uint64_t bytes);
std::uint64_t OnlineAudioCacheBytes();

// Walks the copies already on disk once and rewrites the ones whose tags are missing
// or incomplete, including copies written by an earlier build. Runs on the cache
// worker, so it never holds up start-up; a complete copy only costs a header read.
void RepairOnlineAudioCacheTags();
}
