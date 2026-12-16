#pragma once
#include <windows.h>
#include "apps/shell/material_selection_request.h"
#include "core/ui/page_bridge.h"
#include "platform/windows/material/glass_scope.h"
#include <array>
#include <filesystem>
#include <fstream>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace lume::shell {
// The widgets of one kind on the desktop. The first is the one the component
// list switches on and off; the others are added with 新建 in a widget's
// right-click menu and are gone again once closed. Each keeps its own
// preferences file: the first at the kind's path, the others at
// "<path>.instance-<n>.json" (the to-do list's convention). A closed slot is
// reused by the next 新建, starting from the defaults.
//
// The settings page shows one widget at a time, "组件一", "组件二", ...: page
// commands go to the selected one, and its state carries "instance" (which
// one, from 1) and "instances" (how many are on the desktop).
//
// The component list's switch is for the whole kind: off takes every widget
// of the kind from the desktop, on brings back the ones it took. Those are
// "paused", not closed: their slots are kept, and which they are is written
// to "<path>.paused" so that it holds over a restart. 关闭组件 in a widget's
// own menu still closes that one widget for good.
//
// Session needs Restore(), Shutdown(), HandlePage(PageCommand), State(),
// Handle(), SetMaterialSelectionHandler() and SetCreateHandler().
template<class Session> class WidgetInstances final {
public:
    using Notify = std::function<void(const std::wstring&, bool)>;
    using Make = std::function<std::unique_ptr<Session>(std::string path, Notify notify)>;
    using Enabled = std::function<bool(const Session&)>;
    // The page's "instance|1..Limit" commands are selectFirst and the Limit - 1 after it.
    static constexpr std::size_t Limit = 16;

    WidgetInstances(std::string path, ui::PageCommand selectFirst, ui::PageCommand enable, Notify notify, Make make, Enabled enabled)
        : path_(std::move(path)), selectFirst_(selectFirst), enable_(enable), notify_(std::move(notify)),
          make_(std::move(make)), enabled_(std::move(enabled)) {
        items_[0] = Created(0);
    }
    WidgetInstances(const WidgetInstances&) = delete;
    WidgetInstances& operator=(const WidgetInstances&) = delete;

    // The first widget stands for the kind where one is enough (the shared
    // weather reading, the window the lifecycle watches).
    Session* operator->() { return items_[0].get(); }
    const Session* operator->() const { return items_[0].get(); }
    // The kind's glass scope: added widgets get one of their own derived from
    // it. reset: called with the scope of a slot about to be reused, so the
    // new widget starts with the default glass and corner too. changed: the
    // settings page now shows another widget of the kind.
    void SetGlassKind(uint32_t kind, std::function<void(uint32_t)> reset, std::function<void()> changed) {
        glassKind_ = kind; resetScope_ = std::move(reset); changed_ = std::move(changed);
        for (std::size_t index = 0; index < Limit; ++index)
            if (items_[index]) items_[index]->SetGlassScope(platform::windows::glass_scope::ForInstance(kind, static_cast<uint32_t>(index)));
    }
    // The scope of the widget the settings page shows.
    uint32_t SelectedGlassScope() const {
        return platform::windows::glass_scope::ForInstance(glassKind_, static_cast<uint32_t>(Shown()));
    }
    // The window native pickers opened from the settings page appear over.
    void SetOwner(std::function<HWND()> owner) { owner_ = std::move(owner); }
    // Every widget of the kind, the closed slots left out.
    template<class Visit> void ForEach(Visit&& visit) { for (auto& item : items_) if (item) visit(*item); }
    Session& Selected() { return *items_[Shown()]; }
    const Session& Selected() const { return *items_[Shown()]; }
    HWND Handle() const { return items_[0]->Handle(); }
    // A command that carries data the kind does not share (the weather's
    // searched address): it belongs to the widget the page shows, not to the
    // first one, and the reply is tagged with that widget so the page keeps
    // showing it. Without the tag the page rejects the state as malformed.
    template<class Apply> std::optional<std::wstring> ApplySelected(Apply&& apply) {
        auto reply = apply(Selected());
        if (!reply) return {};
        return Tagged(*reply);
    }

    bool Restore() {
        const bool ok = items_[0]->Restore();
        if (!loaded_) {
            loaded_ = true;
            LoadPaused();
            std::error_code error;
            for (std::size_t index = 1; index < Limit; ++index) {
                if (path_.empty() || !std::filesystem::exists(std::filesystem::u8path(Path(index)), error)) continue;
                items_[index] = Created(index);
                items_[index]->Restore();
                // A closed widget's file stays until its slot is reused.
                if (!enabled_(*items_[index])) items_[index].reset();
            }
        } else {
            for (std::size_t index = 1; index < Limit; ++index) if (items_[index]) items_[index]->Restore();
        }
        return ok;
    }
    void Shutdown() { for (auto& item : items_) if (item) item->Shutdown(); }
    void SetMaterialSelectionHandler(MaterialSelectionHandler handler) {
        material_ = std::move(handler);
        for (auto& item : items_) if (item) item->SetMaterialSelectionHandler(material_);
    }
    std::wstring State() const { return Tagged(Selected().State()); }
    // source: the widget window a native menu acted on, when there is one;
    // a command from the settings page goes to the selected widget.
    std::optional<std::wstring> HandlePage(ui::PageCommand command, HWND source = nullptr) {
        const int choice = static_cast<int>(command) - static_cast<int>(selectFirst_);
        if (choice >= 0 && choice < static_cast<int>(Limit)) {
            // The page counts the widgets on the desktop; closed slots are skipped.
            int seen = 0;
            for (std::size_t index = 0; index < Limit; ++index) {
                if (!Active(index)) continue;
                if (seen++ == choice) { selected_ = index; break; }
            }
            Announce();
            return State();
        }
        Session* target = &Selected();
        if (source) for (auto& item : items_) if (item && item->Handle() == source) { target = item.get(); break; }
        const bool shown = target == &Selected();
        const bool wasOn = enabled_(*target);
        auto reply = Page(*target, command, owner_ ? owner_() : nullptr, 0);
        if (!reply) return {};
        // The list's switch, which comes from the page and not from a widget:
        // what it did to the widget the page shows, it does to all the others.
        if (!source) {
            if (command == enable_) ResumeAll();
            else if (wasOn && !enabled_(*target)) PauseAll(command, target);
        }
        // The page shows the selected widget only. When that one has just been
        // closed, the page goes back to the first and still learns that its
        // request went through.
        if (shown && target == &Selected()) return Tagged(*reply);
        Announce();
        auto state = State();
        if (shown) Replace(state, L"\"result\":\"snapshot\"", L"\"result\":\"applied\"");
        return state;
    }

    // The settings page turns to the widget kept at `path` (the one whose
    // 打开设置 was chosen).
    void Show(const std::string& path) {
        for (std::size_t index = 0; index < Limit; ++index) {
            if (!Active(index) || Path(index) != path) continue;
            if (index == selected_) return;
            selected_ = index;
            Announce();
            if (notify_) notify_(State(), false);
            return;
        }
    }

    // 新建 in any widget's menu: the first free slot starts from the defaults.
    void Create() {
        for (std::size_t index = 1; index < Limit; ++index) {
            // A paused widget keeps its slot: it comes back with the kind.
            if (Active(index) || paused_[index]) continue;
            // Never the widget whose menu is open: that one is on the desktop.
            items_[index].reset();
            Forget(index);
            items_[index] = Created(index);
            items_[index]->Restore();
            Page(*items_[index], enable_, nullptr, 0);
            if (!enabled_(*items_[index])) items_[index].reset();
            if (notify_) notify_(State(), false);
            return;
        }
    }

private:
    // A session's page handler takes the command alone, or with the window
    // its pickers open over (the calendar's colours).
    template<class S> static auto Page(S& session, ui::PageCommand command, HWND owner, int)
        -> decltype(session.HandlePage(command, owner)) { return session.HandlePage(command, owner); }
    template<class S> static auto Page(S& session, ui::PageCommand command, HWND, long)
        -> decltype(session.HandlePage(command)) { return session.HandlePage(command); }
    // A reused slot starts from the defaults: its preferences go, and with
    // them everything stored beside them under the same name (the backup the
    // store would otherwise recover from, a style file, a cache).
    void Forget(std::size_t index) const {
        if (!index || path_.empty()) return;
        std::error_code error;
        const auto file = std::filesystem::u8path(Path(index));
        if (resetScope_ && glassKind_) resetScope_(platform::windows::glass_scope::ForInstance(glassKind_, static_cast<uint32_t>(index)));
        const auto name = file.filename().wstring();
        std::vector<std::filesystem::path> stale;
        for (std::filesystem::directory_iterator entry(file.parent_path(), error), end; !error && entry != end; entry.increment(error))
            if (entry->path().filename().wstring().rfind(name, 0) == 0) stale.push_back(entry->path());
        for (const auto& path : stale) std::filesystem::remove_all(path, error);
    }
    std::string Path(std::size_t index) const {
        return index ? path_ + ".instance-" + std::to_string(index) + ".json" : path_;
    }
    bool Active(std::size_t index) const {
        return index < Limit && items_[index] && enabled_(*items_[index]);
    }
    // The widget the page shows: the chosen one while it is on the desktop,
    // else the first that is, so that the list's switch reads "on" as long as
    // any widget of the kind is there.
    std::size_t Shown() const {
        if (Active(selected_)) return selected_;
        for (std::size_t index = 0; index < Limit; ++index)
            if (items_[index] && enabled_(*items_[index])) return index;
        return 0;
    }
    // Off for the kind: `command` took `done` from the desktop; the same is
    // sent to every other widget, and the added ones are remembered.
    void PauseAll(ui::PageCommand command, const Session* done) {
        for (std::size_t index = 0; index < Limit; ++index) {
            if (!items_[index] || !enabled_(*items_[index])) {
                if (index && items_[index].get() == done) paused_[index] = true;
                continue;
            }
            if (items_[index].get() != done) Page(*items_[index], command, owner_ ? owner_() : nullptr, 0);
            if (index && !enabled_(*items_[index])) paused_[index] = true;
        }
        SavePaused();
    }
    // On for the kind: the first widget, and every one the switch had taken.
    void ResumeAll() {
        if (!enabled_(*items_[0])) Page(*items_[0], enable_, owner_ ? owner_() : nullptr, 0);
        bool any = false;
        for (std::size_t index = 1; index < Limit; ++index) {
            if (!paused_[index]) continue;
            any = true; paused_[index] = false;
            // After a restart a paused widget has no session yet; its file is still there.
            if (!items_[index]) { items_[index] = Created(index); items_[index]->Restore(); }
            Page(*items_[index], enable_, owner_ ? owner_() : nullptr, 0);
            if (!enabled_(*items_[index])) items_[index].reset();
        }
        if (any) SavePaused();
    }
    std::filesystem::path PausedFile() const { return std::filesystem::u8path(path_ + ".paused"); }
    void LoadPaused() {
        paused_.fill(false);
        if (path_.empty()) return;
        std::ifstream in(PausedFile());
        // Slot numbers, one after another; a slot whose file is gone is not kept.
        std::error_code error;
        for (std::size_t index = 0; in >> index;)
            if (index >= 1 && index < Limit && std::filesystem::exists(std::filesystem::u8path(Path(index)), error)) paused_[index] = true;
    }
    void SavePaused() const {
        if (path_.empty()) return;
        std::error_code error;
        bool any = false;
        for (std::size_t index = 1; index < Limit; ++index) any = any || paused_[index];
        if (!any) { std::filesystem::remove(PausedFile(), error); return; }
        std::ofstream out(PausedFile(), std::ios::trunc);
        for (std::size_t index = 1; index < Limit; ++index) if (paused_[index]) out << index << '\n';
    }
    std::unique_ptr<Session> Created(std::size_t index) {
        auto session = make_(Path(index), [this, index](const std::wstring& state, bool attention) { Notified(index, state, attention); });
        session->SetCreateHandler([this] { Create(); });
        if (glassKind_) session->SetGlassScope(platform::windows::glass_scope::ForInstance(glassKind_, static_cast<uint32_t>(index)));
        if (material_) session->SetMaterialSelectionHandler(material_);
        return session;
    }
    void Notified(std::size_t index, const std::wstring& state, bool attention) {
        if (!notify_) return;
        // Another widget of the kind moved or closed: the page keeps showing
        // the selected one, with the count as it is now.
        if (index == selected_ && Active(index)) notify_(Tagged(state), attention);
        else { Announce(); notify_(State(), false); }
    }
    // Tells the owner when the page's widget is another one than last time.
    void Announce() {
        const std::size_t shown = Shown();
        if (shown == announced_) return;
        announced_ = shown;
        if (changed_) changed_();
    }
    static void Replace(std::wstring& text, std::wstring_view from, std::wstring_view to) {
        const auto at = text.find(from);
        if (at != std::wstring::npos) text.replace(at, from.size(), to);
    }
    std::wstring Tagged(std::wstring state) const {
        if (state.empty() || state.back() != L'}') return state;
        int count = 0, position = 1;
        const std::size_t shown = Shown();
        for (std::size_t index = 0; index < Limit; ++index) {
            if (!Active(index)) continue;
            ++count;
            if (index == shown) position = count;
        }
        if (count == 0) count = 1;
        state.pop_back();
        return state + L",\"instance\":" + std::to_wstring(position) + L",\"instances\":" + std::to_wstring(count) + L"}";
    }

    std::string path_;
    ui::PageCommand selectFirst_, enable_;
    Notify notify_;
    Make make_;
    Enabled enabled_;
    MaterialSelectionHandler material_;
    std::function<HWND()> owner_;
    uint32_t glassKind_ = 0;
    std::function<void(uint32_t)> resetScope_;
    std::function<void()> changed_;
    std::size_t announced_ = 0;
    std::array<std::unique_ptr<Session>, Limit> items_;
    std::array<bool, Limit> paused_{};
    std::size_t selected_ = 0;
    bool loaded_ = false;
};
}  // namespace lume::shell
