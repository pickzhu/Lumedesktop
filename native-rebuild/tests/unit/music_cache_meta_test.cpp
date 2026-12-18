#include "platform/windows/music_cache_meta.h"
#include "platform/windows/music_tag_writer.h"

#include <windows.h>

#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <string>
#include <vector>

namespace {

namespace fs = std::filesystem;
bool passed = true;

void Check(bool value, const char* message) {
    if (!value) {
        passed = false;
        std::cerr << "FAIL: " << message << '\n';
    }
}

void PutLe32(std::string& out, std::uint32_t value) {
    for (int index = 0; index < 4; ++index) out.push_back(static_cast<char>((value >> (8 * index)) & 0xff));
}

void PutSyncSafe32(std::string& out, std::uint32_t value) {
    out.push_back(static_cast<char>((value >> 21) & 0x7f));
    out.push_back(static_cast<char>((value >> 14) & 0x7f));
    out.push_back(static_cast<char>((value >> 7) & 0x7f));
    out.push_back(static_cast<char>(value & 0x7f));
}

std::uint32_t ReadBe32(const std::string& bytes, std::size_t offset) {
    return (static_cast<std::uint32_t>(static_cast<unsigned char>(bytes[offset])) << 24) |
        (static_cast<std::uint32_t>(static_cast<unsigned char>(bytes[offset + 1])) << 16) |
        (static_cast<std::uint32_t>(static_cast<unsigned char>(bytes[offset + 2])) << 8) |
        static_cast<std::uint32_t>(static_cast<unsigned char>(bytes[offset + 3]));
}

std::uint32_t ReadLe32(const std::string& bytes, std::size_t offset) {
    return static_cast<std::uint32_t>(static_cast<unsigned char>(bytes[offset])) |
        (static_cast<std::uint32_t>(static_cast<unsigned char>(bytes[offset + 1])) << 8) |
        (static_cast<std::uint32_t>(static_cast<unsigned char>(bytes[offset + 2])) << 16) |
        (static_cast<std::uint32_t>(static_cast<unsigned char>(bytes[offset + 3])) << 24);
}

std::uint32_t SyncSafeAt(const std::string& bytes, std::size_t offset) {
    return (static_cast<std::uint32_t>(static_cast<unsigned char>(bytes[offset]) & 0x7f) << 21) |
        (static_cast<std::uint32_t>(static_cast<unsigned char>(bytes[offset + 1]) & 0x7f) << 14) |
        (static_cast<std::uint32_t>(static_cast<unsigned char>(bytes[offset + 2]) & 0x7f) << 7) |
        static_cast<std::uint32_t>(static_cast<unsigned char>(bytes[offset + 3]) & 0x7f);
}

std::string ReadAll(const fs::path& path) {
    const auto size = fs::file_size(path);
    std::string bytes(static_cast<std::size_t>(size), '\0');
    HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return {};
    DWORD read = 0;
    const auto ok = ReadFile(file, bytes.data(), static_cast<DWORD>(bytes.size()), &read, nullptr);
    CloseHandle(file);
    return ok && read == bytes.size() ? bytes : std::string{};
}

void WriteAll(const fs::path& path, const std::string& bytes) {
    HANDLE file = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
        FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return;
    DWORD written = 0;
    WriteFile(file, bytes.data(), static_cast<DWORD>(bytes.size()), &written, nullptr);
    CloseHandle(file);
}

const std::string kAudio = std::string(2048, '\x5a');

std::string FlacFixture() {
    std::string out("fLaC");
    out.push_back(static_cast<char>(0x80));  // STREAMINFO, last block
    out.push_back(0);
    out.push_back(0);
    out.push_back(34);
    out.append(34, '\x11');
    out += kAudio;
    return out;
}

std::string Mp3Fixture() {
    std::string frames;
    const std::string body = std::string(1, '\0') + "Old title";
    frames += "TIT2";
    PutSyncSafe32(frames, static_cast<std::uint32_t>(body.size()));
    frames.push_back(0);
    frames.push_back(0);
    frames += body;
    std::string out("ID3");
    out.push_back(3);
    out.push_back(0);
    out.push_back(0);
    PutSyncSafe32(out, static_cast<std::uint32_t>(frames.size()));
    out += frames;
    out += kAudio;
    return out;
}

// Every block of a FLAC header, for assertions about what the writer produced.
struct Block {
    unsigned type = 0;
    std::string data;
};

std::vector<Block> FlacBlocks(const std::string& bytes, std::size_t& audioOffset) {
    std::vector<Block> blocks;
    std::size_t position = 4;
    for (;;) {
        if (position + 4 > bytes.size()) break;
        const auto header = static_cast<unsigned char>(bytes[position]);
        const auto length = (static_cast<std::uint32_t>(static_cast<unsigned char>(bytes[position + 1])) << 16) |
            (static_cast<std::uint32_t>(static_cast<unsigned char>(bytes[position + 2])) << 8) |
            static_cast<std::uint32_t>(static_cast<unsigned char>(bytes[position + 3]));
        position += 4;
        if (position + length > bytes.size()) break;
        blocks.push_back({static_cast<unsigned>(header & 0x7f), bytes.substr(position, length)});
        position += length;
        if (header & 0x80) break;
    }
    audioOffset = position;
    return blocks;
}

bool VorbisHas(const std::string& block, const std::string& entry) {
    return block.find(entry) != std::string::npos;
}

const char kPng[] = "\x89PNG\r\n\x1a\n";

// A real 1x1 PNG; the store decodes and re-encodes, so fake bytes would be rejected.
std::string OnePixelPng() {
    const std::string hex =
        "89504e470d0a1a0a0000000d49484452000000010000000108060000001f15c489000000017352474200aece1ce9"
        "0000000467414d410000b18f0bfc6105000000097048597300000ec300000ec301c76fa8640000000d4944415418"
        "576310a938f11f00044c02548cfc10df0000000049454e44ae426082";
    std::string bytes;
    for (std::size_t index = 0; index + 1 < hex.size(); index += 2)
        bytes.push_back(static_cast<char>(std::stoi(hex.substr(index, 2), nullptr, 16)));
    return bytes;
}

}  // namespace

int main() {
    wchar_t temporary[MAX_PATH]{};
    if (!GetTempPathW(MAX_PATH, temporary)) return 1;
    const auto root = fs::path(temporary) / ("lume-cache-meta-test-" + std::to_string(GetCurrentProcessId()));
    std::error_code ignored;
    fs::remove_all(root, ignored);
    fs::create_directories(root / L"cache", ignored);
    const auto cache = (root / L"cache").wstring();
    _wputenv_s(L"LUME_MUSIC_CACHE", cache.c_str());
    const auto directory = lume::music::CachedMetaDirectory();
    Check(!directory.empty(), "metadata directory resolves under LUME_MUSIC_CACHE");
    Check(fs::path(directory).filename() == L"meta", "metadata lives in its own subdirectory");

    const std::string id = "kugou:ABC123";
    const std::string stem = lume::music::CachedMetaStem(id);
    Check(stem == "kugou-ABC123", "identity becomes one safe, stable file stem");

    // ---------------------------------------------------------------- metadata
    lume::music::CachedTrackMeta meta;
    meta.id = id;
    meta.title = "坠落";
    meta.artist = "蔡健雅";
    meta.album = "天使与魔鬼的对话";
    meta.duration = 263.4;
    meta.quality = "hires";
    meta.audioFile = "online-kugou-ABC123-坠落-hires.flac";
    Check(lume::music::WriteCachedMeta(meta), "metadata JSON is written");
    const auto read = lume::music::ReadCachedMeta(id);
    Check(read.has_value(), "metadata JSON reads back");
    Check(read && read->title == meta.title && read->artist == meta.artist &&
        read->album == meta.album && read->duration == meta.duration &&
        read->quality == meta.quality, "metadata fields round-trip");
    Check(!lume::music::ReadCachedMeta("kugou:other").has_value(), "unknown identity has no metadata");
    Check(!lume::music::WriteCachedMeta(lume::music::CachedTrackMeta{}), "empty identity is rejected");

    // ---------------------------------------------------------------- lyrics
    std::vector<lume::music::LyricLine> lines(2);
    lines[0].startTime = 5.5;
    lines[0].fullText = "第一行";
    lines[0].translation = "first line";
    lines[1].startTime = 65.25;
    lines[1].fullText = "第二行";
    const auto lrc = lume::music::EncodeCachedLyrics(lines);
    Check(lrc == "[00:05.50]第一行\n[00:05.50]first line\n[01:05.25]第二行\n",
        "timeline serializes to LRC with the translation on its own line");
    Check(lume::music::StoreCachedLyrics(id, lrc), "lyrics are stored");
    Check(lume::music::CachedLyrics(id) == lrc, "lyrics read back");
    Check(!lume::music::StoreCachedLyrics(id, "not a timeline"), "non-LRC text is rejected");
    Check(!lume::music::StoreCachedLyrics(id, std::string(lume::music::kMaxCachedLyricsBytes + 1, 'x')),
        "oversized lyrics are rejected");

    // ---------------------------------------------------------------- cover
    Check(!lume::music::StoreCachedCover(id, "not an image"), "non-image bytes are rejected");
    Check(!lume::music::HasCachedCover(id), "rejected cover leaves no file");
    Check(lume::music::StoreCachedCover(id, OnePixelPng()), "image bytes are accepted");
    const auto cover = lume::music::CachedCoverBytes(id);
    Check(!cover.empty() && cover.size() <= lume::music::kMaxCachedCoverBytes,
        "stored cover is a bounded image");
    Check(cover.compare(0, 8, std::string(kPng, 8)) == 0, "stored cover is normalized to PNG");

    // ---------------------------------------------------------------- FLAC tags
    const auto flac = root / L"song.flac";
    WriteAll(flac, FlacFixture());
    const auto updated = lume::music::EmbedCachedTags(flac.wstring(), meta, cover, lrc);
    Check(updated == lume::music::TagWriteResult::Updated, "FLAC copy receives the missing tags");
    const auto flacBytes = ReadAll(flac);
    std::size_t audioOffset = 0;
    const auto blocks = FlacBlocks(flacBytes, audioOffset);
    Check(blocks.size() >= 3, "FLAC keeps its stream info and gains comment/picture blocks");
    bool hasComment = false, hasPicture = false;
    for (const auto& block : blocks) {
        if (block.type == 4) {
            hasComment = true;
            Check(VorbisHas(block.data, "TITLE=坠落"), "FLAC comment carries the title");
            Check(VorbisHas(block.data, "ARTIST=蔡健雅"), "FLAC comment carries the artist");
            Check(VorbisHas(block.data, "ALBUM=天使与魔鬼的对话"), "FLAC comment carries the album");
            Check(VorbisHas(block.data, "LYRICS=[00:05.50]第一行"), "FLAC comment carries the lyrics");
        }
        if (block.type == 6) {
            hasPicture = true;
            // FLAC picture fields are big-endian; a little-endian block is what made
            // Windows drop every tag in the file.
            Check(ReadBe32(block.data, 0) == 3, "FLAC picture is marked as the front cover");
            Check(ReadBe32(block.data, 4) == 9, "FLAC picture declares the PNG mime length big-endian");
            Check(block.data.compare(8, 9, "image/png") == 0, "FLAC picture mime is image/png");
            Check(ReadBe32(block.data, 17) == 0, "FLAC picture description is empty");
            Check(ReadBe32(block.data, 21) > 0 && ReadBe32(block.data, 25) > 0,
                "FLAC picture carries the real image size");
            Check(block.data.find(std::string(kPng, 8)) != std::string::npos, "FLAC picture embeds the PNG");
        }
    }
    Check(hasComment && hasPicture, "FLAC gains both comment and picture blocks");
    Check(flacBytes.size() > audioOffset && flacBytes.compare(audioOffset, kAudio.size(), kAudio) == 0,
        "FLAC audio body is preserved byte for byte");
    Check(lume::music::CachedTagsComplete(flac.wstring(), meta, true, true), "FLAC copy reports complete tags");
    Check(lume::music::CachedTagsComplete(flac.wstring(), meta, true, false),
        "a copy without lyrics is still complete when no lyrics are known");
    Check(lume::music::EmbedCachedTags(flac.wstring(), meta, cover, lrc) == lume::music::TagWriteResult::Unchanged,
        "a complete FLAC copy is not rewritten again");
    Check(ReadAll(flac).size() == flacBytes.size(), "skipped rewrite leaves the file untouched");

    // A copy written by the older build: the picture block sits there in the wrong
    // byte order. It must not count as a cover, and the repair must leave exactly one
    // valid picture behind.
    const auto legacy = root / L"legacy.flac";
    {
        auto broken = flacBytes;
        for (std::size_t index = 0; index + 4 <= broken.size(); ++index) {
            if (broken.compare(index, 9, "image/png") != 0) continue;
            // type and mime length right before the mime string, little-endian
            for (int byte = 0; byte < 8; ++byte) broken[index - 8 + byte] = '\0';
            broken[index - 8] = 3;   // 03 00 00 00
            broken[index - 4] = 9;   // 09 00 00 00
            break;
        }
        WriteAll(legacy, broken);
    }
    Check(!lume::music::CachedTagsComplete(legacy.wstring(), meta, true, true),
        "a little-endian cover does not count as complete");
    Check(!lume::music::HasFrontCover(legacy.wstring()),
        "a little-endian cover is not seen as art, so the copy is refreshed");
    Check(lume::music::HasFrontCover(flac.wstring()), "a written cover is seen as art");
    Check(lume::music::EmbedCachedTags(legacy.wstring(), meta, cover, lrc) == lume::music::TagWriteResult::Updated,
        "a copy with a broken cover is rewritten");
    const auto legacyBytes = ReadAll(legacy);
    std::size_t legacyAudio = 0;
    const auto legacyBlocks = FlacBlocks(legacyBytes, legacyAudio);
    int pictures = 0;
    for (const auto& block : legacyBlocks) {
        if (block.type != 6) continue;
        ++pictures;
        Check(ReadBe32(block.data, 0) == 3, "the repaired picture is the front cover");
    }
    Check(pictures == 1, "the broken picture is replaced, not kept beside the new one");
    Check(lume::music::CachedTagsComplete(legacy.wstring(), meta, true, true), "the repaired copy is complete");

    // ---------------------------------------------------------------- MP3 tags
    const auto mp3 = root / L"song.mp3";
    WriteAll(mp3, Mp3Fixture());
    Check(lume::music::EmbedCachedTags(mp3.wstring(), meta, cover, lrc) == lume::music::TagWriteResult::Updated,
        "MP3 copy receives the missing tags");
    const auto mp3Bytes = ReadAll(mp3);
    Check(mp3Bytes.compare(0, 3, "ID3") == 0 && mp3Bytes[3] == 4, "MP3 tag is rewritten as ID3v2.4");
    Check(mp3Bytes.find("TIT2") != std::string::npos && mp3Bytes.find("Old title") != std::string::npos,
        "MP3 keeps its original title frame");
    Check(mp3Bytes.find("TPE1") != std::string::npos && mp3Bytes.find("TALB") != std::string::npos,
        "MP3 gains artist and album frames");
    Check(mp3Bytes.find("APIC") != std::string::npos && mp3Bytes.find("USLT") != std::string::npos,
        "MP3 gains cover and lyrics frames");
    // Windows skips an APIC whose text encoding byte is UTF-8, so the cover frame must
    // declare Latin-1 and an ASCII mime string.
    const auto apic = mp3Bytes.find("APIC");
    Check(apic != std::string::npos && mp3Bytes.size() > apic + 19, "the cover frame is addressable");
    if (apic != std::string::npos && mp3Bytes.size() > apic + 19) {
        Check(static_cast<unsigned char>(mp3Bytes[apic + 10]) == 0,
            "the cover frame is labelled Latin-1, which Windows accepts");
        Check(mp3Bytes.compare(apic + 11, 9, "image/png") == 0, "the cover frame carries the png mime");
    }
    Check(mp3Bytes.find(kAudio) != std::string::npos, "MP3 audio body is preserved");
    Check(lume::music::CachedTagsComplete(mp3.wstring(), meta, true, true), "MP3 copy reports complete tags");
    Check(lume::music::EmbedCachedTags(mp3.wstring(), meta, cover, lrc) == lume::music::TagWriteResult::Unchanged,
        "a complete MP3 copy is not rewritten again");

    const auto other = root / L"song.m4a";
    WriteAll(other, "m4a-body");
    Check(lume::music::EmbedCachedTags(other.wstring(), meta, cover, lrc) ==
        lume::music::TagWriteResult::Unsupported, "formats without a writer are left alone");

    // ---------------------------------------------------------------- real file
    // A copy of a file the user already cached, when there is one: the writer must
    // preserve the stream exactly. `online-*` files are the ones this pipeline
    // produces, so they are tried first. Skipped when there is no cache at all.
    wchar_t localAppData[MAX_PATH]{};
    if (GetEnvironmentVariableW(L"LOCALAPPDATA", localAppData, MAX_PATH)) {
        const auto cached = fs::path(localAppData) / L"Lume" / L"music-cache";
        std::error_code probe;
        if (fs::is_directory(cached, probe)) {
            std::vector<fs::path> candidates[2];
            for (const auto& entry : fs::directory_iterator(cached, probe)) {
                const auto name = entry.path().filename().wstring();
                const auto extension = entry.path().extension();
                if (extension != L".flac" && extension != L".mp3") continue;
                const auto online = name.rfind(L"online-", 0) == 0;
                candidates[online ? 0 : 1].push_back(entry.path());
            }
            for (const auto& list : candidates) {
                for (const auto& path : list) {
                    if (path.extension() != L".flac") continue;
                    const auto original = ReadAll(path);
                    if (original.size() < 4096 || original.compare(0, 4, "fLaC") != 0) continue;
                    std::size_t originalOffset = 0;
                    const auto originalBlocks = FlacBlocks(original, originalOffset);
                    if (originalBlocks.empty() || originalOffset >= original.size()) continue;
                    const auto copy = root / L"real.flac";
                    WriteAll(copy, original);
                    const auto outcome = lume::music::EmbedCachedTags(copy.wstring(), meta, cover, lrc);
                    std::cout << "real FLAC checked: " << path.filename().string()
                              << " (" << original.size() << " bytes)\n";
                    Check(outcome != lume::music::TagWriteResult::Failed,
                        "a real cached FLAC is rewritten successfully");
                    const auto after = ReadAll(copy);
                    std::size_t offset = 0;
                    FlacBlocks(after, offset);
                    const auto tail = original.size() - originalOffset;
                    Check(after.size() > offset && after.size() - offset == tail &&
                        after.compare(offset, tail, original, originalOffset, tail) == 0,
                        "a real FLAC keeps every audio byte");
                    break;
                }
            }
            for (const auto& list : candidates) {
                for (const auto& path : list) {
                    if (path.extension() != L".mp3") continue;
                    const auto original = ReadAll(path);
                    if (original.size() < 4096 || original.compare(0, 3, "ID3") != 0) continue;
                    const auto copy = root / L"real.mp3";
                    WriteAll(copy, original);
                    const auto outcome = lume::music::EmbedCachedTags(copy.wstring(), meta, cover, lrc);
                    std::cout << "real MP3 checked: " << path.filename().string()
                              << " (" << original.size() << " bytes)\n";
                    Check(outcome != lume::music::TagWriteResult::Failed,
                        "a real cached MP3 is rewritten successfully");
                    const auto after = ReadAll(copy);
                    const auto oldBody = 10 + SyncSafeAt(original, 6) +
                        ((static_cast<unsigned char>(original[5]) & 0x10) ? 10 : 0);
                    const auto newBody = 10 + SyncSafeAt(after, 6);
                    Check(after.size() >= newBody && original.size() >= oldBody &&
                        after.size() - newBody == original.size() - oldBody &&
                        after.compare(newBody, after.size() - newBody, original, oldBody,
                            original.size() - oldBody) == 0,
                        "a real MP3 keeps every audio byte");
                    Check(after.find("TIT2") != std::string::npos &&
                        after.find("APIC") != std::string::npos &&
                        after.find("USLT") != std::string::npos,
                        "a real MP3 gains title, cover and lyrics frames");
                    break;
                }
            }
        }
    }

    // ---------------------------------------------------------------- eviction
    const auto audioName = fs::path(directory).parent_path() / "online-kugou-ABC123-坠落-hires.flac";
    WriteAll(audioName, std::string(1024, '\x01'));
    lume::music::TrimCachedMeta();
    Check(lume::music::HasCachedCover(id), "metadata with its audio copy survives the trim");

    lume::music::CachedTrackMeta orphan;
    orphan.id = "kugou:ORPHAN";
    orphan.title = "orphan";
    Check(lume::music::WriteCachedMeta(orphan), "orphan metadata is written");
    Check(lume::music::StoreCachedLyrics("kugou:ORPHAN", lrc), "orphan lyrics are written");
    for (const auto& name : {"kugou-ORPHAN.json", "kugou-ORPHAN.lrc"})
        fs::last_write_time(fs::path(directory) / name,
            fs::file_time_type::clock::now() - std::chrono::seconds(700));
    lume::music::TrimCachedMeta();
    Check(!lume::music::ReadCachedMeta("kugou:ORPHAN").has_value(),
        "metadata whose audio copy is gone is dropped");
    Check(lume::music::CachedMetaBytes() > 0, "surviving metadata is still measured");

    fs::remove_all(root, ignored);
    if (!passed) return 1;
    std::cout << "music cache metadata passed\n";
    return 0;
}
