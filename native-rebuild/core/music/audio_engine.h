#pragma once

#include "core/music/music_types.h"

#include <cstdint>
#include <string>

namespace lume::music {

// Snapshot of the decoder's own clock, used by the host's diagnostic trace to
// tell "playing" apart from "stuck re-anchoring after a seek".
struct EngineDiagnostics {
    bool loaded = false;
    bool playing = false;
    bool paused = false;
    bool failed = false;
    bool ending = false;
    bool discardPending = false;
    double position = 0.0;
    double duration = 0.0;
    std::uint64_t reads = 0;
    std::uint64_t discardedReads = 0;
    long long lastTimestamp = 0;
    long long discardTarget = 0;
    // Where the decode thread sits (1 waiting … 7 preroll discard) and how many
    // outer loop passes it made; both stay flat when the thread is stuck.
    int stage = 0;
    unsigned long long iterations = 0;
    int decoder = 0;  // 1 dr_flac, 2 Media Foundation
};

// Playback contract shared by the host runtime and platform implementations.
// It carries no host process, wire protocol or Windows ownership.
class IAudioEngine {
public:
    virtual ~IAudioEngine() = default;
    virtual bool Load(const std::string& source) = 0;
    virtual bool Play() = 0;
    virtual bool Pause() = 0;
    virtual bool Seek(double position) = 0;
    // Decode a paused candidate before it replaces a live source. Follow keeps
    // the target moving with that source while network preroll is discarded.
    virtual bool Prepare(double position, bool follow) = 0;
    virtual bool Ready() const = 0;
    virtual void Stop() = 0;
    virtual double Position() const = 0;
    virtual double Duration() const = 0;
    virtual bool Playing() const = 0;
    virtual bool SetVolume(double volume) = 0;
    virtual bool SetMuted(bool muted) = 0;
    virtual AudioAnalysis Analysis() const = 0;
    // Diagnosis only; platforms without a decoder clock keep the default.
    virtual EngineDiagnostics Diagnostics() const { return {}; }
};

}  // namespace lume::music
