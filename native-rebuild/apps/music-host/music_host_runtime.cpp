#include "apps/music-host/music_host_runtime.h"

#include <windows.h>

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <mutex>
#include <system_error>
#include <utility>

namespace lume::music {
namespace {

// One append-only line per event, beside lume.log but owned by this process:
// the host has no access to the shell's diag module. Best effort and silent.
std::filesystem::path TraceFile() {
    static const std::filesystem::path file = []() -> std::filesystem::path {
        wchar_t buffer[32768] = {};
        std::filesystem::path cache;
        const DWORD length = GetEnvironmentVariableW(L"LUME_MUSIC_CACHE", buffer, 32768);
        if (length > 0 && length < 32768) {
            cache = std::filesystem::path(buffer);
        } else {
            const DWORD local = GetEnvironmentVariableW(L"LOCALAPPDATA", buffer, 32768);
            if (local == 0 || local >= 32768) return {};
            cache = std::filesystem::path(buffer) / L"Lume" / L"music-cache";
        }
        std::error_code error;
        const auto directory = cache.parent_path() / L"Diagnostics";
        std::filesystem::create_directories(directory, error);
        return directory / L"music-host.log";
    }();
    return file;
}

void Trace(const std::string& line) noexcept {
    try {
        static std::mutex lock;
        std::lock_guard guard(lock);
        const auto file = TraceFile();
        if (file.empty()) return;
        std::error_code error;
        if (std::filesystem::exists(file, error) &&
            std::filesystem::file_size(file, error) > 4u * 1024u * 1024u) {
            auto backup = file;
            backup += L".1";
            std::filesystem::remove(backup, error);
            std::filesystem::rename(file, backup, error);
        }
        SYSTEMTIME now{};
        GetLocalTime(&now);
        char stamp[80];
        const int stampLength = snprintf(stamp, sizeof stamp,
            "%04u-%02u-%02u %02u:%02u:%02u.%03u pid=%lu tid=%lu ",
            now.wYear, now.wMonth, now.wDay, now.wHour, now.wMinute, now.wSecond, now.wMilliseconds,
            GetCurrentProcessId(), GetCurrentThreadId());
        std::string text(stamp, static_cast<std::size_t>(stampLength > 0 ? stampLength : 0));
        text += line;
        text += "\r\n";
        const HANDLE handle = CreateFileW(file.c_str(), FILE_APPEND_DATA,
            FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (handle == INVALID_HANDLE_VALUE) return;
        DWORD written = 0;
        WriteFile(handle, text.data(), static_cast<DWORD>(text.size()), &written, nullptr);
        CloseHandle(handle);
    } catch (...) {
    }
}

std::string Snapshot(const EngineDiagnostics& value) {
    char buffer[448];
    const int length = snprintf(buffer, sizeof buffer,
        "pos=%.3f dur=%.3f playing=%d paused=%d loaded=%d failed=%d end=%d discard=%d target=%lld reads=%llu dropped=%llu lastTs=%lld stage=%d iter=%llu dec=%d",
        value.position, value.duration, value.playing ? 1 : 0, value.paused ? 1 : 0, value.loaded ? 1 : 0,
        value.failed ? 1 : 0, value.ending ? 1 : 0, value.discardPending ? 1 : 0,
        value.discardTarget, static_cast<unsigned long long>(value.reads),
        static_cast<unsigned long long>(value.discardedReads), value.lastTimestamp,
        value.stage, value.iterations, value.decoder);
    if (length <= 0) return {};
    const int bounded = length < static_cast<int>(sizeof buffer) ? length : static_cast<int>(sizeof buffer) - 1;
    return std::string(buffer, static_cast<std::size_t>(bounded));
}

std::string Describe(const std::string& action, double value, bool flag) {
    char buffer[128];
    snprintf(buffer, sizeof buffer, "%s value=%.3f flag=%d", action.c_str(), value, flag ? 1 : 0);
    return buffer;
}

}  // namespace

std::string MusicHostRuntime::Event(std::uint64_t sequence, const char* status, const char* error, bool analysis) const {
    HostEvent event;
    event.session = session_;
    event.sequence = sequence;
    event.status = status;
    // This legacy field is a source hint, not queue identity. Responses are
    // correlated by session/sequence, including sources beyond its wire limit.
    event.trackId = source_.size() <= 128 ? source_ : "";
    event.position = audio_.Position();
    event.duration = audio_.Duration();
    event.playing = audio_.Playing();
    event.ready = audio_.Ready();
    event.canToggle = loaded_;
    event.canSeek = loaded_ && event.duration > 0.0;
    event.error = error;
    event.volume = volume_;
    event.muted = muted_;
    if (analysis && event.playing && error[0] == '\0') event.analysis = audio_.Analysis();
    return EncodeHostEvent(event);
}

std::string MusicHostRuntime::Error(std::uint64_t sequence, const char* error) const {
    return Event(sequence, "error", error);
}

std::optional<std::string> MusicHostRuntime::Handle(std::string_view frame) {
    if (closed_) return std::nullopt;
    const auto command = DecodeHostCommand(frame);
    if (!command) return std::nullopt;

    if (session_.empty()) session_ = command->session;
    if (command->session != session_) return Error(command->sequence, "session");
    if (command->sequence <= lastSequence_) return Error(command->sequence, "sequence");
    lastSequence_ = command->sequence;

    if (command->action == "hello") {
        const auto now = std::chrono::steady_clock::now();
        if (loaded_ && now - lastTrace_ >= std::chrono::seconds(2)) {
            lastTrace_ = now;
            Trace("poll " + Snapshot(audio_.Diagnostics()));
        }
        return Event(command->sequence, loaded_ ? "ready" : "empty", "", command->analysis);
    }
    if (command->action == "setVolume" || command->action == "setMuted") {
        const bool volume = command->action == "setVolume";
        if (!(volume ? audio_.SetVolume(command->value) : audio_.SetMuted(command->flag)))
            return Error(command->sequence, "control-failed");
        if (volume) volume_ = command->value;
        else muted_ = command->flag;
        return Event(command->sequence, loaded_ ? (audio_.Playing() ? "playing" : "paused") : "empty");
    }
    if (command->action == "load") {
        audio_.Stop();
        if (!audio_.Load(command->source)) {
            audio_.Stop();
            loaded_ = false;
            source_.clear();
            Trace("load failed len=" + std::to_string(command->source.size()) + " " +
                Snapshot(audio_.Diagnostics()));
            return Error(command->sequence, "load-failed");
        }
        source_ = command->source;
        loaded_ = true;
        lastTrace_ = std::chrono::steady_clock::now();
        Trace("load ok len=" + std::to_string(command->source.size()) + " " +
            Snapshot(audio_.Diagnostics()));
        return Event(command->sequence, "ready");
    }
    if (command->action == "close") {
        audio_.Stop();
        loaded_ = false;
        source_.clear();
        closed_ = true;
        return Event(command->sequence, "closed");
    }
    if (!loaded_) return Error(command->sequence, "not-loaded");

    bool accepted = false;
    if (command->action == "play") accepted = audio_.Play();
    else if (command->action == "pause") accepted = audio_.Pause();
    else if (command->action == "toggle") accepted = audio_.Playing() ? audio_.Pause() : audio_.Play();
    else if (command->action == "prepare") accepted = audio_.Prepare(command->value, command->follow);
    else if (command->action == "seek") {
        const bool playing = audio_.Playing();
        const auto before = audio_.Diagnostics();
        accepted = audio_.Seek(command->value);
        bool resumed = false;
        if (accepted && playing) {
            resumed = audio_.Play();
            accepted = resumed;
        }
        char head[160];
        snprintf(head, sizeof head, "seek to=%.3f wasPlaying=%d accepted=%d resumed=%d before(",
            command->value, playing ? 1 : 0, accepted ? 1 : 0, resumed ? 1 : 0);
        Trace(std::string(head) + Snapshot(before) + ") after(" + Snapshot(audio_.Diagnostics()) + ")");
    }
    else if (command->action == "next" || command->action == "previous") return Error(command->sequence, "queue-owned-by-shell");
    if (!accepted) {
        Trace("failed " + Describe(command->action, command->value, command->flag) +
            " error=" + (command->action == "seek" ? "seek-failed" : "playback-failed") +
            " " + Snapshot(audio_.Diagnostics()));
        return Error(command->sequence, command->action == "seek" ? "seek-failed" : "playback-failed");
    }
    const char* status = audio_.Playing() ? "playing" : "paused";
    Trace("done " + Describe(command->action, command->value, command->flag) + " status=" + status +
        " " + Snapshot(audio_.Diagnostics()));
    return Event(command->sequence, status);
}

}  // namespace lume::music
