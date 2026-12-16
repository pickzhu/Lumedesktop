#pragma once

#include "core/ui/music_page_protocol.h"
#include "platform/windows/widget_ui/native_widget_window.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace lume::platform::windows {

// A bounded projection, not a second queue/library or playback owner.
struct MusicDesktopState {
    std::uint64_t session = 0;
    std::string trackId;
    std::wstring title, artist, album;
    music::PlaybackStatus status = music::PlaybackStatus::Empty;
    double position = 0, duration = 0;
    bool playing = false, canToggle = false, canSkip = false, canSeek = false;
};

MusicDesktopState ProjectMusicDesktopState(const music::MusicSnapshot&);
std::optional<ui::MusicPageCommand> MusicDesktopCommand(
    const MusicDesktopState&, ui::MusicAction, double position = 0);

// Account imports keep their cover outside the audio file, so a track whose
// source is not a readable path asks its owner for the PNG bytes instead.
// Runs on the cover worker: the owner must be thread-safe and must not touch
// UI state.
using MusicArtworkFallback = std::function<std::vector<std::uint8_t>(const music::Track&)>;

// Resolves a track's cover (online URL or embedded local artwork) into a
// data URL on a background worker, for surfaces that only draw data URLs.
// UI-thread object; `wake` runs on the worker when a cover becomes ready.
class MusicCoverResolver final {
public:
    explicit MusicCoverResolver(std::function<void()> wake, MusicArtworkFallback artwork = {});
    ~MusicCoverResolver();
    MusicCoverResolver(const MusicCoverResolver&) = delete;
    MusicCoverResolver& operator=(const MusicCoverResolver&) = delete;
    // Returns the cover as a data URL, or empty while it is being fetched.
    std::string Resolve(const music::Track&);
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

class MusicDesktopControls final {
public:
    using CommandHandler = std::function<void(const ui::MusicPageCommand&)>;
    using WidgetHandler = std::function<void(WidgetAction, const widget::Preferences&)>;
    using MaterialHandler = std::function<void(WidgetAction, HWND source)>;
    using WakeHandler = std::function<void()>;
    static constexpr widget::Limits Limits{320, 152, 320, 152, 720, 720};

    // All public calls and destruction belong to the constructing UI thread.
    // The parent initializes COM, owns persistence and keeps callbacks short.
    // Callbacks may Update/Hide/Shutdown but must defer object destruction.
    // Construction/Update never shows a window or enables system media controls.
    MusicDesktopControls(HINSTANCE, CommandHandler, WidgetHandler = {}, WakeHandler = {});
    ~MusicDesktopControls();
    MusicDesktopControls(const MusicDesktopControls&) = delete;
    MusicDesktopControls& operator=(const MusicDesktopControls&) = delete;

    void Update(const music::MusicSnapshot&);
    // Cover bytes for tracks whose artwork is not inside a local file.
    // UI thread only; forwarded to the cover worker.
    void SetArtworkFallback(MusicArtworkFallback);
    // The snapshots that follow are of another program's playback, shown here
    // but not Lume's own: they are never published to the system media
    // controls (the system would hand them straight back as "now playing"),
    // and they cannot be seeked.
    void SetExternal(bool external);
    bool Configure(const widget::Preferences&);
    void SetGlassScope(std::uint32_t);
    // Explicit native material choices are intents before local application.
    // Clearing the handler restores standalone/isolated controls behavior.
    void SetMaterialSelectionHandler(MaterialHandler);
    bool Show();
    void Hide(); // Releases widget/material/decoded cover, not playback or SMTC.
    bool Visible() const;
    HWND Handle() const;
    widget::Preferences Bounds() const;
    widget::Preferences PreferredBounds() const;
    const MusicDesktopState& State() const;

    // Preferred: lazily owns an invisible, nonactivating top-level HWND.
    // Independent of the manager window and desktop widget visibility.
    HRESULT EnableSystemMediaControls();
    // Explicit opt-in. owner must be this UI thread's live top-level HWND,
    // and must outlive this registration. Call Disable before destroying it.
    // A failed HRESULT is observable; widget controls remain usable.
    HRESULT EnableSystemMediaControls(HWND owner);
    void DisableSystemMediaControls();
    bool SystemMediaControlsEnabled() const;
    HRESULT SystemMediaResult() const;

    // Forward the parent's WM_APPCOMMAND here before DefWindowProc.
    // For the explicit HWND overload also forward its WM_NCDESTROY.
    // While SMTC is registered, Windows alone routes media keys (no double fire).
    std::optional<LRESULT> ProcessMessage(HWND, UINT, WPARAM, LPARAM);
    // Optional IsDialogMessage-equivalent for the widget's keyboard traversal.
    bool PreTranslateMessage(const MSG&);
    void Shutdown();

    // Production painter, also usable on an offscreen WidgetCanvas.
    void Draw(WidgetCanvas&, float width, float height);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace lume::platform::windows
