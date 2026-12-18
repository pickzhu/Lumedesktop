#pragma once

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

namespace lume::platform {

// Cached online copies can also be collected into a folder the user keeps, so the
// same songs are usable outside Lume. The target comes from
// <user data>/music-cache-sync.json, which is read again on every sweep:
//
//   {"version":1,"directory":"D:\\Music\\Lume","copyMetadata":true}
//
// An empty or missing directory leaves the feature off; there is no setting in the
// interface. The folder must already exist and may be a mounted device: it is never
// created, and a folder that turns out to sit on a different volume than the one the
// collection was built on (a mount that did not attach) stops the sweep instead of
// receiving songs. Each track is copied once, keeping the highest quality that
// exists, under <directory>/<artist or album>/<title>-<quality>.<ext>, and the cached
// sleeve and lyrics are copied beside it under the same base name. A backlog is
// copied by a few worker threads at once.

// Naming rules for one cache entry ("online-<provider>-<id>-<title>-<quality>.<ext>").
// `valid` is false for NAS copies, temporary files and anything unrecognised.
struct MusicSyncPlan {
    bool valid = false;
    std::string trackId;  // provider:rawId, the identity the cache and metadata use
    std::wstring quality;
    std::wstring fileName;  // <title>-<quality>.<ext>, the name inside the folder
};

MusicSyncPlan PlanMusicSync(std::wstring_view cacheFileName) noexcept;

// "<artist>" or "<album>" or "未归类", cleaned so it is a legal folder name.
std::wstring MusicSyncFolder(std::string_view artist, std::string_view album) noexcept;

struct MusicSyncCopy {
    std::wstring path;  // destination file, empty when nothing was written
    bool existed = false;
    std::string error;
};

// Copies one cache entry (plus its sleeve and lyrics when requested) into
// `directory`. Existing files are left alone, unless `refresh` asks to replace a copy
// that lost its cover or disappeared while the cached file still carries art; the copy
// is written under a temporary name first so an interrupted run never leaves a half
// song in the folder. A missing `directory` is refused ("target") rather than created.
MusicSyncCopy CopyCachedMusic(const std::wstring& cacheFileName, const std::wstring& directory,
    bool copyMetadata, bool refresh = false) noexcept;

std::wstring MusicCacheSyncSettingsPath() noexcept;

// Coalesced background sweep. Cheap to call after a new copy lands in the cache.
void RequestMusicCacheSync() noexcept;
void StartMusicCacheSync();
void StopMusicCacheSync() noexcept;

}  // namespace lume::platform
