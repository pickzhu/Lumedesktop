#pragma once

#include <string>

namespace lume::music {

// True for UNC shares and mapped network drives. Such sources are readable but
// Media Foundation and the Windows property handler often refuse to open them
// in place (WebDAV/SMB redirectors), so they are staged into a local cache.
bool IsRemoteMusicPath(const std::wstring& path) noexcept;

// Directory holding staged copies: %LOCALAPPDATA%\Lume\music-cache.
std::wstring MusicCacheDirectory() noexcept;

// Returns the staged copy for this source, copying it first when necessary.
// Empty means "use the original path": local files, oversized or unreadable
// sources, or an unavailable cache directory.
std::wstring EnsureCachedMusic(const std::wstring& source) noexcept;

// Drops staged copies that are no longer referenced by an existing source.
void TrimMusicCache() noexcept;

// Finds an existing cache entry whose bytes match this file (same size, same head
// and tail), so a song reaches the cache once instead of once per way it arrived
// — the Z: import and the NAS stream of the same track used to store two copies.
std::wstring FindCachedCopy(const std::wstring& source) noexcept;

}  // namespace lume::music
