#include "platform/windows/music_cache_sync.h"
#include "platform/windows/music_cache_meta.h"

#include <windows.h>

#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>

namespace {

namespace fs = std::filesystem;
bool passed = true;

void Check(bool value, const char* message) {
    if (!value) {
        passed = false;
        std::cerr << "FAIL: " << message << '\n';
    }
}

std::string ReadAll(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return {};
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

void WriteAll(const fs::path& path, const std::string& bytes) {
    std::error_code ignored;
    fs::create_directories(path.parent_path(), ignored);
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
}

}  // namespace

int main() {
    using namespace lume::platform;

    // ---------------------------------------------------------------- naming
    const auto hires = PlanMusicSync(L"online-kugou-ABC123-坠落-hires.flac");
    Check(hires.valid, "a streamed copy is a sync candidate");
    Check(hires.trackId == "kugou:ABC123", "identity keeps the provider prefix the metadata uses");
    Check(hires.quality == L"hires", "quality is parsed from the last segment");
    Check(hires.fileName == L"坠落-hires.flac", "the folder keeps the source name minus the prefix");

    const auto dashed = PlanMusicSync(L"online-kugou-ABC123-How-Long-带感慢摇版-hires.flac");
    Check(dashed.valid && dashed.fileName == L"How-Long-带感慢摇版-hires.flac",
        "dashes inside the title survive");

    const auto standard = PlanMusicSync(L"online-kugou-ABC123-稻香-standard.mp3");
    Check(standard.valid && standard.quality == L"standard" && standard.fileName == L"稻香-standard.mp3",
        "a lower quality copy is still a candidate");

    Check(!PlanMusicSync(L"nas-music-45-过季短袖.flac").valid, "NAS copies stay out of the folder");
    Check(!PlanMusicSync(L"cache-053129aeb4cb6268-30165038.flac").valid, "staged copies stay out");
    Check(!PlanMusicSync(L"online-kugou-ABC123.flac").valid, "a name without a title is rejected");
    Check(!PlanMusicSync(L"online-kugou--稻香-hires.flac").valid, "a name without an identity is rejected");
    Check(!PlanMusicSync(L"online-kugou-ABC123-稻香.flac").valid, "a name without a quality is rejected");
    Check(!PlanMusicSync(L"").valid, "an empty name is rejected");

    const auto dirty = PlanMusicSync(L"online-kugou-ABC123-a:b*c?-hires.flac");
    Check(dirty.valid && dirty.fileName == L"a b c -hires.flac", "characters a name cannot hold are replaced");

    // ---------------------------------------------------------------- folders
    Check(MusicSyncFolder("蔡健雅", "天使与魔鬼的对话") == L"蔡健雅", "the artist names the folder");
    Check(MusicSyncFolder("", "天使与魔鬼的对话") == L"天使与魔鬼的对话", "the album is the fallback");
    Check(MusicSyncFolder("", "") == L"未归类", "a song without tags is filed as 未归类");
    Check(MusicSyncFolder("AC/DC", "") == L"AC DC", "a slash cannot create a nested folder");
    Check(MusicSyncFolder("  ", " E:/x ") == L"E x", "trailing and leading spaces are dropped");

    // ---------------------------------------------------------------- copying
    wchar_t temporary[MAX_PATH]{};
    if (!GetTempPathW(MAX_PATH, temporary)) return 1;
    const auto root = fs::path(temporary) / ("lume-cache-sync-test-" + std::to_string(GetCurrentProcessId()));
    std::error_code ignored;
    fs::remove_all(root, ignored);
    fs::create_directories(root / L"cache", ignored);
    const auto cache = (root / L"cache").wstring();
    _wputenv_s(L"LUME_MUSIC_CACHE", cache.c_str());

    const std::string audio(4096, '\x7a');
    const auto name = std::wstring(L"online-kugou-ABC123-坠落-hires.flac");
    WriteAll(fs::path(cache) / name, audio);

    lume::music::CachedTrackMeta meta;
    meta.id = "kugou:ABC123";
    meta.title = "坠落";
    meta.artist = "蔡健雅";
    meta.quality = "hires";
    meta.audioFile = "online-kugou-ABC123-坠落-hires.flac";
    Check(lume::music::WriteCachedMeta(meta), "metadata is available to the sync");

    const auto metaDirectory = lume::music::CachedMetaDirectory();
    Check(!metaDirectory.empty(), "metadata directory resolves");
    const auto coverBytes = std::string("\x89PNG\r\n\x1a\ncover", 13);
    const auto lyricsBytes = std::string("[00:05.50]第一行\n");
    WriteAll(fs::path(metaDirectory) / L"kugou-ABC123.png", coverBytes);
    WriteAll(fs::path(metaDirectory) / L"kugou-ABC123.lrc", lyricsBytes);

    const auto target = (root / L"library").wstring();
    fs::create_directories(fs::path(target), ignored);  // the folder is the user's, never created by Lume
    const auto first = CopyCachedMusic(name, target, true);
    Check(!first.path.empty() && first.error.empty(), "the copy lands in the folder");
    const auto expected = fs::path(target) / L"蔡健雅" / L"坠落-hires.flac";
    Check(fs::path(first.path) == expected, "the song is filed under its artist with its own name");
    Check(ReadAll(expected) == audio, "the copy keeps every audio byte");
    Check(ReadAll(expected.parent_path() / L"坠落-hires.png") == coverBytes,
        "the sleeve follows the audio under the same name");
    Check(ReadAll(expected.parent_path() / L"坠落-hires.lrc") == lyricsBytes,
        "the timeline follows the audio under the same name");
    Check(!fs::exists(expected.parent_path() / L"坠落-hires.flac.part", ignored),
        "no temporary file is left behind");

    const auto second = CopyCachedMusic(name, target, true);
    Check(second.path == first.path && second.existed, "a second sweep reports the copy instead of rewriting");
    Check(ReadAll(expected) == audio, "the existing copy is untouched");

    const auto bare = (root / L"bare").wstring();
    fs::create_directories(fs::path(bare), ignored);
    const auto withoutMeta = CopyCachedMusic(name, bare, false);
    Check(!withoutMeta.path.empty(), "the audio alone can be copied");
    Check(ReadAll(fs::path(bare) / L"蔡健雅" / L"坠落-hires.flac") == audio, "audio only keeps the bytes");
    Check(!fs::exists(fs::path(bare) / L"蔡健雅" / L"坠落-hires.png", ignored),
        "no sleeve when metadata is switched off");

    const auto rejected = CopyCachedMusic(L"nas-music-45-过季短袖.flac", target, true);
    Check(rejected.path.empty() && rejected.error == "name", "NAS copies are refused");

    // The cached file changed after it was collected (tags repaired, better quality):
    // a refresh replaces the copy instead of leaving the old one behind.
    WriteAll(fs::path(cache) / name, std::string(2048, '\x7b'));
    const auto refreshed = CopyCachedMusic(name, target, true, true);
    Check(!refreshed.path.empty(), "a refresh rewrites the copy");
    Check(ReadAll(expected) == std::string(2048, '\x7b'), "the refreshed copy holds the new bytes");
    const auto unchanged = CopyCachedMusic(name, target, true, false);
    Check(unchanged.existed, "a plain pass still leaves the copy alone");

    const auto missing = CopyCachedMusic(L"online-kugou-ZZZ-无-hires.flac", target, true);
    Check(missing.path.empty() && missing.error == "missing", "a vanished cache entry is reported");

    const auto noTarget = CopyCachedMusic(name, L"", true);
    Check(noTarget.path.empty(), "an empty folder copies nothing");

    // A mount that is not attached must not become a folder on the local disk.
    const auto unattached = (root / L"not-mounted").wstring();
    const auto absent = CopyCachedMusic(name, unattached, true);
    Check(absent.path.empty() && absent.error == "target", "a missing folder is refused");
    Check(!fs::exists(fs::path(unattached), ignored), "a missing folder is not created");

    fs::remove_all(root, ignored);
    if (passed) std::cout << "music cache sync passed\n";
    return passed ? 0 : 1;
}
