#pragma once

#include <windows.h>
#include <cstdint>
#include <memory>
#include <string>

struct IMFSample;

namespace lume::music {
// FLAC decoding for every source that is not a bare Media Foundation URL:
// HTTP streams (frame numbers come from the stream, avoiding estimated
// timestamps when the Windows decoder seeks over HTTP) and local files, whose
// staged cache copies the Windows FLAC decoder hangs on after a backward seek.
class HttpFlacDecoder {
public:
    HttpFlacDecoder();
    ~HttpFlacDecoder();
    bool Open(const std::wstring& url);
    std::uint32_t Channels() const;
    std::uint32_t Rate() const;
    std::uint64_t Frames() const;
    HRESULT Seek(double seconds);
    HRESULT Read(IMFSample** sample, DWORD* flags, LONGLONG* timestamp);
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
}
