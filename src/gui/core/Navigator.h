// The screen graph walker (UID-206/300): HOME is the root, the breadcrumb follows the static ScreenSpec::parent chain,
// and BACK walks a bounded visit history (falling back to static parent when empty); focus is remembered per screen
// (UI-009). Popup ids are handed to the presenter (the shell's popup stack).
#pragma once

#include "gui/core/ScreenSpec.h"

#include <array>
#include <cstdint>
#include <span>
#include <string_view>

namespace gui
{
class PopupPresenter
{
public:
    virtual ~PopupPresenter() = default;
    virtual bool present(std::string_view popupId) = 0; // false: no such popup
    virtual bool popupOpen() const = 0;
    virtual void dismissTop() = 0; // BACK: cancel the top popup
    virtual void dismissAll() = 0; // HOME: close every popup without applying
};

class Navigator
{
public:
    static constexpr std::size_t kMaxDepth = 8;
    static constexpr std::size_t kMaxHistory = 24;
    static constexpr std::string_view kRoot = "home";

    explicit Navigator(const ScreenRegistry& screens);
    void setPresenter(PopupPresenter* p) noexcept { presenter_ = p; }

    bool open(std::string_view screenId, int returnTrack = 0); // false: unknown screen (and not a popup the presenter knows)
    void back();                          // closes the top popup first, then steps back in history (or static parent)
    void backTo(std::string_view screenId); // leaves for this screen, visited on the way here or not; keeps the track
    void home();
    void forget(std::string_view screenId); // takes a visited screen out of BACK's way (each is on it once at most)

    const ScreenSpec& current() const;
    const ScreenSpec* backTarget() const noexcept;
    bool canBack() const noexcept { return backTarget() != nullptr; }
    bool hasNonHomeBack() const noexcept
    {
        const auto* t = backTarget();
        return t != nullptr && t->id != kRoot;
    }
    int lastReturnTrack() const noexcept { return lastReturnTrack_; }
    bool hasCurrent() const noexcept { return current_ != nullptr; }
    std::span<const std::string_view> breadcrumb() const noexcept { return {titles_.data(), depth_}; }
    std::span<const std::string_view> path() const noexcept { return {ids_.data(), depth_}; }
    const ScreenSpec* resolve(std::string_view id) const noexcept { return screens_.find(id); }

    int focusOf(std::string_view id) const noexcept;            // remembered focus, −1 = none
    void rememberFocus(int focus) noexcept;                     // for the current screen
    std::uint32_t changes() const noexcept { return changes_; } // bumped on every screen change
    int lastDirection() const noexcept { return direction_; }   // +1 deeper, −1 back up, 0 home / jump

private:
    struct HistoryEntry
    {
        const ScreenSpec* screen = nullptr;
        int returnTrack = 0; // 0 = keep current track, 1..16 = restore track on BACK
    };

    void setCurrent(const ScreenSpec*, int direction);
    const ScreenSpec* parentOf(const ScreenSpec*) const;

    const ScreenRegistry& screens_;
    PopupPresenter* presenter_ = nullptr;
    const ScreenSpec* current_ = nullptr;
    const ScreenSpec* returnFromHome_ = nullptr; // set only by home(), cleared on open() or BACK-to-HOME
    std::array<HistoryEntry, kMaxHistory> history_ {};
    std::size_t historyCount_ = 0;
    int lastReturnTrack_ = 0;
    std::array<std::string_view, kMaxDepth> titles_ {}, ids_ {};
    std::size_t depth_ = 0;
    struct Memory
    {
        std::string_view id;
        int focus;
    };
    std::array<Memory, 64> memory_ {};
    std::size_t memoryCount_ = 0;
    std::uint32_t changes_ = 0;
    int direction_ = 0;
};
} // namespace gui
