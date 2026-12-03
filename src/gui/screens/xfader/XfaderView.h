// XFADER (freesp16): what the XFADER screen shows that is not a value — the playing pattern's groups (a track in B
// or A, per pattern in the project), each track's crossfade gain, AUTO's state, and the group toggle (one undo step).
// The app provides it as the view "xfader" (app/views/frame/XfaderViews.cpp); the values are the xf.* keys
// (xf.pos for the session, starting at A; xf.hpA / xf.hpB / xf.autoLen / xf.strip preferences; xf.auto).
#pragma once

#include "base/Limits.h"

#include <array>
#include <cstdint>
#include <functional>
#include <string_view>

namespace gui::screens
{
inline constexpr std::string_view kXfaderView = "xfader";

struct XfaderView
{
    int pattern = 0;          // 0-based: the pattern whose groups these are
    std::uint16_t groupB = 0; // bit t = track t+1 in group B
    float pos = 0.0f;         // the fader as the engine has it, 0 = A … 1 = B
    bool autoRunning = false;
    float autoProgress = 0.0f;               // 0–1
    float autoTarget = 1.0f;                 // where AUTO goes (0 = A, 1 = B)
    int autoPatterns = 1;                    // AUTO LENGTH in pattern lengths
    bool enabled = true; // XFADER ON / OFF (xf.enabled): OFF leaves every track alone
    std::array<float, base::kTracks> gain{}; // each track's crossfade gain
    std::function<void(int track0)> toggle;  // moves the track to the other group (undoable)
};
} // namespace gui::screens
