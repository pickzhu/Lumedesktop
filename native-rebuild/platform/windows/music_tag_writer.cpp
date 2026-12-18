#include "platform/windows/music_tag_writer.h"

#include <windows.h>
#include <objbase.h>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>

namespace lume::music {
namespace {

namespace fs = std::filesystem;

constexpr std::size_t kMaxRewriteBytes = 256ull * 1024 * 1024;

struct Handle {
    HANDLE value = INVALID_HANDLE_VALUE;
    ~Handle() { if (value != INVALID_HANDLE_VALUE) CloseHandle(value); }
};

bool ReadWholeFile(const std::wstring& path, std::string& out) {
    out.clear();
    Handle file;
    file.value = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (file.value == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER size{};
    if (!GetFileSizeEx(file.value, &size) || size.QuadPart < 8 ||
        static_cast<std::uint64_t>(size.QuadPart) > kMaxRewriteBytes) return false;
    out.resize(static_cast<std::size_t>(size.QuadPart));
    std::size_t done = 0;
    while (done < out.size()) {
        DWORD read = 0;
        const auto chunk = static_cast<DWORD>(std::min<std::size_t>(out.size() - done, 1u << 20));
        if (!ReadFile(file.value, out.data() + done, chunk, &read, nullptr) || !read) {
            out.clear();
            return false;
        }
        done += read;
    }
    return true;
}

// Header plus the untouched audio body lands in a temp sibling; the target keeps
// playing until the very last step, and a crash only leaves a .tmp behind.
bool WriteReplaced(const std::wstring& path, std::string_view header, std::string_view body) {
    const fs::path target(path);
    GUID guid{};
    if (FAILED(CoCreateGuid(&guid))) return false;
    wchar_t name[40]{};
    if (!StringFromGUID2(guid, name, 40)) return false;
    const auto temporary = target.parent_path() / (std::wstring(name) + L".tags.tmp");
    bool ok = false;
    {
        Handle file;
        file.value = CreateFileW(temporary.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
            FILE_ATTRIBUTE_NORMAL, nullptr);
        if (file.value == INVALID_HANDLE_VALUE) return false;
        auto write = [&](std::string_view bytes) {
            std::size_t done = 0;
            while (done < bytes.size()) {
                DWORD written = 0;
                const auto chunk = static_cast<DWORD>(
                    std::min<std::size_t>(bytes.size() - done, 1u << 20));
                if (!WriteFile(file.value, bytes.data() + done, chunk, &written, nullptr) || !written)
                    return false;
                done += written;
            }
            return true;
        };
        ok = write(header) && write(body) && FlushFileBuffers(file.value);
    }
    if (ok && MoveFileExW(temporary.c_str(), target.c_str(),
        MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) return true;
    DeleteFileW(temporary.c_str());
    return false;
}

std::uint32_t Le32(std::string_view bytes, std::size_t offset) {
    return static_cast<std::uint32_t>(static_cast<unsigned char>(bytes[offset])) |
        (static_cast<std::uint32_t>(static_cast<unsigned char>(bytes[offset + 1])) << 8) |
        (static_cast<std::uint32_t>(static_cast<unsigned char>(bytes[offset + 2])) << 16) |
        (static_cast<std::uint32_t>(static_cast<unsigned char>(bytes[offset + 3])) << 24);
}

std::uint32_t Be32(std::string_view bytes, std::size_t offset) {
    return (static_cast<std::uint32_t>(static_cast<unsigned char>(bytes[offset])) << 24) |
        (static_cast<std::uint32_t>(static_cast<unsigned char>(bytes[offset + 1])) << 16) |
        (static_cast<std::uint32_t>(static_cast<unsigned char>(bytes[offset + 2])) << 8) |
        static_cast<std::uint32_t>(static_cast<unsigned char>(bytes[offset + 3]));
}

std::uint32_t SyncSafe32(std::string_view bytes, std::size_t offset) {
    return (static_cast<std::uint32_t>(static_cast<unsigned char>(bytes[offset]) & 0x7f) << 21) |
        (static_cast<std::uint32_t>(static_cast<unsigned char>(bytes[offset + 1]) & 0x7f) << 14) |
        (static_cast<std::uint32_t>(static_cast<unsigned char>(bytes[offset + 2]) & 0x7f) << 7) |
        static_cast<std::uint32_t>(static_cast<unsigned char>(bytes[offset + 3]) & 0x7f);
}

void PutLe32(std::string& out, std::uint32_t value) {
    for (int index = 0; index < 4; ++index) out.push_back(static_cast<char>((value >> (8 * index)) & 0xff));
}

void PutBe32(std::string& out, std::uint32_t value) {
    for (int index = 3; index >= 0; --index) out.push_back(static_cast<char>((value >> (8 * index)) & 0xff));
}

// Reads the header of a file only: tags and pictures live at the front, so a check
// never has to touch the audio body of a 90 MB song.
bool ReadFileHead(const std::wstring& path, std::size_t limit, std::string& out) {
    out.clear();
    Handle file;
    file.value = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
        OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (file.value == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER size{};
    if (!GetFileSizeEx(file.value, &size) || size.QuadPart < 8) return false;
    const auto wanted = static_cast<std::size_t>(
        std::min<std::uint64_t>(static_cast<std::uint64_t>(size.QuadPart), limit));
    out.resize(wanted);
    std::size_t done = 0;
    while (done < out.size()) {
        DWORD read = 0;
        const auto chunk = static_cast<DWORD>(std::min<std::size_t>(out.size() - done, 1u << 20));
        if (!ReadFile(file.value, out.data() + done, chunk, &read, nullptr) || !read) {
            out.clear();
            return false;
        }
        done += read;
    }
    return true;
}

// Width, height and bit depth from a PNG header; other formats report nothing.
bool PngShape(std::string_view png, std::uint32_t& width, std::uint32_t& height,
    std::uint32_t& depth) {
    static constexpr char kSignature[] = "\x89PNG\r\n\x1a\n";
    if (png.size() < 26 || png.compare(0, 8, kSignature, 8) != 0) return false;
    if (png.compare(12, 4, "IHDR", 4) != 0) return false;
    width = Be32(png, 16);
    height = Be32(png, 20);
    const auto bitDepth = static_cast<unsigned char>(png[24]);
    const auto colorType = static_cast<unsigned char>(png[25]);
    unsigned channels = 3;
    if (colorType == 0 || colorType == 3) channels = 1;
    else if (colorType == 4) channels = 2;
    else if (colorType == 6) channels = 4;
    depth = static_cast<std::uint32_t>(bitDepth) * channels;
    return width > 0 && height > 0;
}

void PutSyncSafe32(std::string& out, std::uint32_t value) {
    out.push_back(static_cast<char>((value >> 21) & 0x7f));
    out.push_back(static_cast<char>((value >> 14) & 0x7f));
    out.push_back(static_cast<char>((value >> 7) & 0x7f));
    out.push_back(static_cast<char>(value & 0x7f));
}

std::string Lower(std::string_view text) {
    std::string out(text);
    for (auto& unit : out) if (unit >= 'A' && unit <= 'Z') unit = static_cast<char>(unit + 32);
    return out;
}

bool IsFlac(std::string_view bytes) {
    return bytes.size() > 4 && bytes.compare(0, 4, "fLaC") == 0;
}

bool IsMp3Tag(std::string_view bytes) {
    return bytes.size() > 10 && bytes.compare(0, 3, "ID3") == 0;
}

// ---------------------------------------------------------------- FLAC

struct FlacBlock {
    unsigned type = 0;
    std::string data;
};

struct FlacImage {
    unsigned pictureType = 0;
    std::string mime;
    std::string description;
    std::uint32_t width = 0, height = 0, depth = 0, colors = 0;
    std::string data;
};

bool ParseFlacBlocks(std::string_view bytes, std::vector<FlacBlock>& blocks,
    std::size_t& audioOffset) {
    if (!IsFlac(bytes)) return false;
    std::size_t position = 4;
    bool last = false;
    while (position + 4 <= bytes.size()) {
        const auto header = static_cast<unsigned char>(bytes[position]);
        last = (header & 0x80) != 0;
        const unsigned type = header & 0x7f;
        const auto length = (static_cast<std::uint32_t>(static_cast<unsigned char>(bytes[position + 1])) << 16) |
            (static_cast<std::uint32_t>(static_cast<unsigned char>(bytes[position + 2])) << 8) |
            static_cast<std::uint32_t>(static_cast<unsigned char>(bytes[position + 3]));
        position += 4;
        if (position + length > bytes.size()) return false;
        blocks.push_back({type, std::string(bytes.substr(position, length))});
        position += length;
        if (last) break;
    }
    if (blocks.empty() || blocks.front().type != 0) return false;
    audioOffset = position;
    return true;
}

// Every field of a FLAC PICTURE block is big-endian, unlike the Vorbis comment next
// to it. A little-endian picture is what used to make Windows drop the whole tag.
bool ParseFlacImage(std::string_view data, FlacImage& image) {
    if (data.size() < 32) return false;
    image.pictureType = Be32(data, 0);
    if (image.pictureType > 20) return false;
    const auto mimeLength = Be32(data, 4);
    if (mimeLength > 64 || 8ull + mimeLength + 4 > data.size()) return false;
    image.mime.assign(data.substr(8, mimeLength));
    const auto descriptionLength = Be32(data, 8 + mimeLength);
    std::size_t position = 8 + mimeLength + 4;
    if (position + descriptionLength + 20 > data.size()) return false;
    image.description.assign(data.substr(position, descriptionLength));
    position += descriptionLength;
    image.width = Be32(data, position);
    image.height = Be32(data, position + 4);
    image.depth = Be32(data, position + 8);
    image.colors = Be32(data, position + 12);
    const auto dataLength = Be32(data, position + 16);
    position += 20;
    if (position + dataLength > data.size()) return false;
    image.data.assign(data.substr(position, dataLength));
    return true;
}

std::string BuildFlacImage(std::string_view coverPng) {
    std::uint32_t width = 0, height = 0, depth = 0;
    const bool sized = PngShape(coverPng, width, height, depth);
    std::string out;
    PutBe32(out, 3);  // front cover
    PutBe32(out, 9);
    out += "image/png";
    PutBe32(out, 0);  // description
    PutBe32(out, sized ? width : 0);
    PutBe32(out, sized ? height : 0);
    PutBe32(out, sized ? depth : 0);
    PutBe32(out, 0);  // palette colours; 0 for everything else
    PutBe32(out, static_cast<std::uint32_t>(coverPng.size()));
    out.append(coverPng);
    return out;
}

bool ParseVorbisComment(const std::string& data, std::string& vendor,
    std::vector<std::string>& entries) {
    if (data.size() < 8) return false;
    const auto vendorLength = Le32(data, 0);
    if (vendorLength > data.size() - 8) return false;
    vendor.assign(data.substr(4, vendorLength));
    std::size_t position = 4 + vendorLength;
    if (position + 4 > data.size()) return false;
    const auto count = Le32(data, position);
    position += 4;
    for (std::uint32_t index = 0; index < count; ++index) {
        if (position + 4 > data.size()) return false;
        const auto length = Le32(data, position);
        position += 4;
        if (position + length > data.size()) return false;
        entries.emplace_back(data.substr(position, length));
        position += length;
    }
    return true;
}

std::string BuildVorbisComment(const std::string& vendor,
    const std::vector<std::string>& entries) {
    std::string out;
    PutLe32(out, static_cast<std::uint32_t>(vendor.size()));
    out += vendor;
    PutLe32(out, static_cast<std::uint32_t>(entries.size()));
    for (const auto& entry : entries) {
        PutLe32(out, static_cast<std::uint32_t>(entry.size()));
        out += entry;
    }
    return out;
}

bool HasFlacKey(const std::vector<std::string>& entries, std::string_view key) {
    const auto prefix = Lower(key);
    for (const auto& entry : entries) {
        const auto separator = entry.find('=');
        if (separator == std::string::npos) continue;
        if (Lower(std::string_view(entry).substr(0, separator)) == prefix) return true;
    }
    return false;
}

TagWriteResult EmbedFlac(std::string_view bytes, const CachedTrackMeta& meta,
    std::string_view coverPng, std::string_view lrc, const std::wstring& path) {
    std::vector<FlacBlock> blocks;
    std::size_t audioOffset = 0;
    if (!ParseFlacBlocks(bytes, blocks, audioOffset)) return TagWriteResult::Unsupported;
    std::vector<std::string> entries;
    std::string vendor = "Lume";
    int commentIndex = -1;
    bool frontCover = false;
    for (std::size_t index = 0; index < blocks.size(); ++index) {
        if (blocks[index].type == 4 && commentIndex < 0) {
            commentIndex = static_cast<int>(index);
            if (!ParseVorbisComment(blocks[index].data, vendor, entries)) return TagWriteResult::Unsupported;
        } else if (blocks[index].type == 6) {
            FlacImage image;
            if (ParseFlacImage(blocks[index].data, image) && image.pictureType == 3) frontCover = true;
        }
    }
    struct Field { const char* key; std::string_view value; };
    const Field fields[] = {{"TITLE", meta.title}, {"ARTIST", meta.artist}, {"ALBUM", meta.album},
        {"LYRICS", lrc}};
    bool changed = false;
    for (const auto& field : fields) {
        if (field.value.empty() || HasFlacKey(entries, field.key)) continue;
        entries.push_back(std::string(field.key) + "=" + std::string(field.value));
        changed = true;
    }
    const bool addCover = !frontCover && !coverPng.empty();
    if (!changed && !addCover) return TagWriteResult::Unchanged;

    std::string header("fLaC");
    std::vector<const FlacBlock*> keep;
    FlacBlock comment;
    comment.type = 4;
    comment.data = BuildVorbisComment(vendor, entries);
    FlacBlock picture;
    picture.type = 6;
    picture.data = BuildFlacImage(coverPng);
    for (std::size_t index = 0; index < blocks.size(); ++index) {
        if (blocks[index].type == 4 || blocks[index].type == 1) continue;  // rebuilt below
        // Pictures are replaced rather than added to, so a copy written by an older
        // build keeps one valid front cover instead of a broken block beside it.
        if (blocks[index].type == 6 && addCover) continue;
        keep.push_back(&blocks[index]);
    }
    keep.push_back(&comment);
    if (addCover) keep.push_back(&picture);
    FlacBlock padding;
    padding.type = 1;
    padding.data.assign(4096, '\0');
    keep.push_back(&padding);
    for (std::size_t index = 0; index < keep.size(); ++index) {
        const auto& block = *keep[index];
        header.push_back(static_cast<char>((index + 1 == keep.size() ? 0x80 : 0) | (block.type & 0x7f)));
        header.push_back(static_cast<char>((block.data.size() >> 16) & 0xff));
        header.push_back(static_cast<char>((block.data.size() >> 8) & 0xff));
        header.push_back(static_cast<char>(block.data.size() & 0xff));
        header += block.data;
    }
    // Every metadata block is at most a few hundred KB; the body is streamed from
    // the original buffer so peak memory stays at one copy of the file.
    return WriteReplaced(path, header, bytes.substr(audioOffset)) ? TagWriteResult::Updated
                                                                  : TagWriteResult::Failed;
}

// ---------------------------------------------------------------- MP3

struct Mp3Frame {
    std::string id;
    std::string body;
    bool frontCover = false;
};

bool ParseMp3(std::string_view bytes, std::vector<Mp3Frame>& frames, std::size_t& audioOffset) {
    if (!IsMp3Tag(bytes)) {
        audioOffset = 0;
        return true;
    }
    const unsigned major = static_cast<unsigned char>(bytes[3]);
    const auto flags = static_cast<unsigned char>(bytes[5]);
    const auto tagSize = SyncSafe32(bytes, 6);
    audioOffset = 10 + tagSize + ((flags & 0x10) ? 10 : 0);
    if (audioOffset > bytes.size()) return false;
    if (major < 3 || (flags & 0x80)) return true;  // rebuildable, frames are dropped
    std::size_t position = 10;
    const auto end = 10 + tagSize;
    if (flags & 0x40) {
        if (position + 4 > end) return false;
        const auto extended = major >= 4 ? SyncSafe32(bytes, position) : Be32(bytes, position);
        if (!extended || position + extended > end) return false;
        position += extended;
    }
    while (position + 10 <= end) {
        const std::string id(bytes.substr(position, 4));
        if (id[0] == '\0') break;
        const auto size = major >= 4 ? SyncSafe32(bytes, position + 4) : Be32(bytes, position + 4);
        const auto frameFlags = static_cast<unsigned char>(bytes[position + 8]) << 8 |
            static_cast<unsigned char>(bytes[position + 9]);
        if (!size || position + 10 + size > end) break;
        if (!frameFlags) {
            Mp3Frame frame;
            frame.id = id;
            frame.body.assign(bytes.substr(position + 10, size));
            if (id == "APIC" && frame.body.size() > 4) {
                // encoding byte, then a latin-1 MIME string, then the picture type.
                const auto mimeEnd = frame.body.find('\0', 1);
                if (mimeEnd != std::string::npos && mimeEnd + 1 < frame.body.size())
                    frame.frontCover = static_cast<unsigned char>(frame.body[mimeEnd + 1]) == 3;
            }
            frames.push_back(std::move(frame));
        }
        position += 10 + size;
    }
    return true;
}

std::string Mp3FrameBytes(std::string_view id, std::string_view body) {
    std::string out(id);
    PutSyncSafe32(out, static_cast<std::uint32_t>(body.size()));
    out.push_back(0);
    out.push_back(0);
    out.append(body);
    return out;
}

std::string Mp3TextBody(std::string_view text) {
    std::string out;
    out.push_back(3);  // UTF-8
    out.append(text);
    return out;
}

TagWriteResult EmbedMp3(std::string_view bytes, const CachedTrackMeta& meta, std::string_view coverPng,
    std::string_view lrc, const std::wstring& path) {
    std::vector<Mp3Frame> frames;
    std::size_t audioOffset = 0;
    if (!ParseMp3(bytes, frames, audioOffset)) return TagWriteResult::Unsupported;
    bool hasTitle = false, hasArtist = false, hasAlbum = false, hasLyrics = false, hasCover = false;
    std::string rebuilt;
    for (const auto& frame : frames) {
        if (frame.id == "TIT2") hasTitle = true;
        else if (frame.id == "TPE1") hasArtist = true;
        else if (frame.id == "TALB") hasAlbum = true;
        else if (frame.id == "USLT") hasLyrics = true;
        else if (frame.id == "APIC" && frame.frontCover) hasCover = true;
        rebuilt += Mp3FrameBytes(frame.id, frame.body);
    }
    std::vector<std::string> added;
    if (!meta.title.empty() && !hasTitle) added.push_back(Mp3FrameBytes("TIT2", Mp3TextBody(meta.title)));
    if (!meta.artist.empty() && !hasArtist) added.push_back(Mp3FrameBytes("TPE1", Mp3TextBody(meta.artist)));
    if (!meta.album.empty() && !hasAlbum) added.push_back(Mp3FrameBytes("TALB", Mp3TextBody(meta.album)));
    if (!coverPng.empty() && !hasCover) {
        std::string body;
        // Latin-1, not UTF-8: Windows' own tag reader skips an APIC frame whose text
        // encoding byte is 3, and an empty description holds nothing but ASCII anyway.
        body.push_back(0);
        body += "image/png";
        body.push_back('\0');
        body.push_back(3);
        body.push_back('\0');
        body.append(coverPng);
        added.push_back(Mp3FrameBytes("APIC", body));
    }
    if (!lrc.empty() && !hasLyrics) {
        std::string body;
        body.push_back(3);
        body += "eng";
        body.push_back('\0');
        body.append(lrc);
        added.push_back(Mp3FrameBytes("USLT", body));
    }
    if (added.empty()) return TagWriteResult::Unchanged;
    for (const auto& frame : added) rebuilt += frame;
    rebuilt.append(2048, '\0');
    std::string header("ID3");
    header.push_back(4);
    header.push_back(0);
    header.push_back(0);
    PutSyncSafe32(header, static_cast<std::uint32_t>(rebuilt.size()));
    header += rebuilt;
    return WriteReplaced(path, header, bytes.substr(audioOffset)) ? TagWriteResult::Updated
                                                                 : TagWriteResult::Failed;
}

}  // namespace

TagWriteResult EmbedCachedTags(const std::wstring& path, const CachedTrackMeta& meta,
    std::string_view coverPng, std::string_view lrc) noexcept {
    try {
        if (path.empty()) return TagWriteResult::Unsupported;
        if (coverPng.size() > kMaxCachedCoverBytes || lrc.size() > kMaxCachedLyricsBytes)
            return TagWriteResult::Unsupported;
        const auto extension = Lower(fs::path(path).extension().string());
        if (extension != ".flac" && extension != ".mp3") return TagWriteResult::Unsupported;
        std::string bytes;
        if (!ReadWholeFile(path, bytes)) return TagWriteResult::Failed;
        if (extension == ".flac")
            return EmbedFlac(bytes, meta, coverPng, lrc, path);
        return EmbedMp3(bytes, meta, coverPng, lrc, path);
    } catch (...) {
        return TagWriteResult::Failed;
    }
}

// Answers whether one file already carries everything worth writing. The answer is
// per file, not per song: two quality variants of one track are separate copies, and
// a copy written by an older build has to be recognised as incomplete so it can be
// repaired. Only the front of the file is read.
bool CachedTagsComplete(const std::wstring& path, const CachedTrackMeta& meta, bool wantCover,
    bool wantLyrics) noexcept {
    try {
        const auto extension = Lower(fs::path(path).extension().string());
        std::string bytes;
        if (!ReadFileHead(path, 8u << 20, bytes)) return false;
        if (extension == ".flac") {
            std::vector<FlacBlock> blocks;
            std::size_t audioOffset = 0;
            if (!ParseFlacBlocks(bytes, blocks, audioOffset)) return false;
            bool cover = false;
            bool text = false;
            bool lyrics = false;
            for (const auto& block : blocks) {
                if (block.type == 6) {
                    FlacImage image;
                    // A picture written before the byte-order fix does not parse, so it
                    // never counts as a cover and the file is rewritten.
                    if (ParseFlacImage(block.data, image) && image.pictureType == 3 && !image.data.empty())
                        cover = true;
                    continue;
                }
                if (block.type != 4) continue;
                std::vector<std::string> entries;
                std::string vendor;
                if (!ParseVorbisComment(block.data, vendor, entries)) return false;
                text = (!meta.title.empty() ? HasFlacKey(entries, "TITLE") : true) &&
                    (!meta.artist.empty() ? HasFlacKey(entries, "ARTIST") : true) &&
                    (!meta.album.empty() ? HasFlacKey(entries, "ALBUM") : true);
                lyrics = HasFlacKey(entries, "LYRICS");
            }
            return text && (lyrics || !wantLyrics) && (cover || !wantCover);
        }
        if (extension == ".mp3") {
            std::vector<Mp3Frame> frames;
            std::size_t audioOffset = 0;
            if (!ParseMp3(bytes, frames, audioOffset)) return false;
            bool hasTitle = false, hasArtist = false, hasAlbum = false, hasLyrics = false, hasCover = false;
            for (const auto& frame : frames) {
                if (frame.id == "TIT2") hasTitle = true;
                else if (frame.id == "TPE1") hasArtist = true;
                else if (frame.id == "TALB") hasAlbum = true;
                else if (frame.id == "USLT") hasLyrics = true;
                else if (frame.id == "APIC" && frame.frontCover) hasCover = true;
            }
            return (meta.title.empty() || hasTitle) && (meta.artist.empty() || hasArtist) &&
                (meta.album.empty() || hasAlbum) && (!wantLyrics || hasLyrics) &&
                (!wantCover || hasCover);
        }
        return false;
    } catch (...) {
        return false;
    }
}

bool HasFrontCover(const std::wstring& path) noexcept {
    try {
        const auto extension = Lower(fs::path(path).extension().string());
        if (extension != ".flac" && extension != ".mp3") return false;
        std::string bytes;
        // Only the metadata blocks matter here, and the file may sit on a network
        // share, so this reads a couple of megabytes instead of the usual window.
        if (!ReadFileHead(path, 2u << 20, bytes)) return false;
        if (extension == ".flac") {
            std::vector<FlacBlock> blocks;
            std::size_t audioOffset = 0;
            if (!ParseFlacBlocks(bytes, blocks, audioOffset)) return false;
            for (const auto& block : blocks) {
                if (block.type != 6) continue;
                FlacImage image;
                if (ParseFlacImage(block.data, image) && image.pictureType == 3 && !image.data.empty())
                    return true;
            }
            return false;
        }
        std::vector<Mp3Frame> frames;
        std::size_t audioOffset = 0;
        if (!ParseMp3(bytes, frames, audioOffset)) return false;
        for (const auto& frame : frames)
            if (frame.id == "APIC" && frame.frontCover) return true;
        return false;
    } catch (...) {
        return false;
    }
}

}  // namespace lume::music
