#pragma once

#include <cstdint>
#include <string>
#include <string_view>

namespace lume::platform {
// Online platforms stream every play from their CDN, so nothing survives the
// session today. These helpers keep the bytes that were actually played, per track
// and per quality, so a repeat play opens a local file instead of downloading again.
//
// Only what the user really listened to is stored; the budget is enforced by
// deleting the least recently used copies. NAS and imported files are untouched.

// Local path of a copy that was played before, or empty when this track/quality has
// never finished downloading. A hit refreshes the file's timestamp for the budget.
std::string FindOnlineAudioCache(std::string_view provider, std::string_view trackId,
    std::string_view quality);

// Copies `url` into the cache in the background. Returns immediately: playback keeps
// streaming the URL, and the next play of the same track/quality uses the file.
// Duplicate work for the same key is dropped.
void CacheOnlineAudio(std::string_view provider, std::string_view trackId,
    std::string_view title, std::string_view quality, std::string_view url);

// Total bytes the online copies may occupy (default 6 GiB).
std::uint64_t OnlineAudioCacheLimit();
void SetOnlineAudioCacheLimit(std::uint64_t bytes);
std::uint64_t OnlineAudioCacheBytes();
}
