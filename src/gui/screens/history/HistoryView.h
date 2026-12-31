// UNDO / REDO (SHIFT + the UTILITY key): the project's undo and redo steps, a row each, to see what they hold and to go
// to any of them (view "history.view", command "history.go"; app/views/frame/HistoryViews.cpp).
#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace gui::screens
{
inline constexpr std::string_view kHistoryScreen = "history";
inline constexpr std::string_view kHistoryView = "history.view";
inline constexpr std::string_view kHistoryGo = "history.go"; // a = steps: -3 undoes three, 2 redoes two

struct HistoryView
{
    struct Step
    {
        std::string name;   // what the step changed, as the UNDO message calls it: "VOLUME", "PASTE TRACK"
        std::string place;  // where: "SCENE 01 · TRACK 3"
        std::string change; // the value before and after ("64 → 72"), how much a larger step holds ("5 STEPS"), or ""
        friend bool operator== (const Step&, const Step&) = default;
    };
    std::vector<Step> steps;   // the newest first
    int undone = 0;            // the first `undone` of them are: REDO brings them back, the last of these next
    bool recording = false;    // a pass being recorded: no step runs until it ends
    std::uint64_t changes = 0; // counts up with every change of the above
};
} // namespace gui::screens
