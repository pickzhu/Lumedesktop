#pragma once

#include "platform/windows/music_cache_meta.h"

#include <string>
#include <string_view>

namespace lume::music {

enum class TagWriteResult { Updated, Unchanged, Unsupported, Failed };

// Fills the missing title/artist/album/lyrics and a front cover into a cached FLAC
// or MP3 copy, so the file stays readable outside Lume. Fields that already exist
// are never replaced, which also keeps repeated calls from rewriting a 40 MB file.
// The new file is written to a sibling temp path and swapped in only when complete.
TagWriteResult EmbedCachedTags(const std::wstring& path, const CachedTrackMeta& meta,
    std::string_view coverPng, std::string_view lrc) noexcept;

// True when this file already carries what this run could add: the text fields that
// are known, a front cover when one is available (`wantCover`) and lyrics when they
// are available (`wantLyrics`). Judged per file, not per song, so a second quality
// variant and a copy written by an older build both answer false. Only the front of
// the file is read.
bool CachedTagsComplete(const std::wstring& path, const CachedTrackMeta& meta, bool wantCover,
    bool wantLyrics) noexcept;

// True when the file carries a readable front cover already. Reads the front of the
// file only, so it is cheap enough to ask about every copy in a folder.
bool HasFrontCover(const std::wstring& path) noexcept;

}  // namespace lume::music
