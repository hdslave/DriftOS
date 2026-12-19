// The row under every waveform (PLAYBACK, CHOP on a track, SAMPLING/EDIT, CHOP on a file): the overview strip, then the
// zoom keys − and +, and UNDO (REDO while SHIFT is held) where the screen edits the project. The keys stand at the row's
// right end on each screen, so they are found without looking. A zoom key doubles the zoom a press and repeats while it
// is held. The overview's own touch is OverviewTouch (WaveTouch.h).
//
// Also the tool keys these screens put under that row: plain keys (one or two lines) and toggles with a lamp.
#pragma once

#include "gui/widgets/WaveTouch.h"

#include <cstdint>
#include <string_view>

namespace gui
{
class WaveNav
{
public:
    enum class Key : std::uint8_t { None, ZoomOut, ZoomIn, Undo };
    static constexpr double kRepeatAfterMs = 400, kRepeatMs = 160;
    static constexpr float kKeyW = 72, kGap = 8;

    constexpr explicit WaveNav(RectF row, bool undo = true) noexcept : row_(row), undo_(undo) {}
    void moveTo(RectF row) noexcept { row_ = row; } // a popup's row rises with it
    RectF overview() const noexcept { return {row_.x, row_.y, row_.w - static_cast<float>(keys()) * (kKeyW + kGap), row_.h}; }
    RectF key(Key k) const noexcept
    {
        const int at = static_cast<int>(k) - 1; // 0 −, 1 +, 2 UNDO
        return {overview().right() + kGap + static_cast<float>(at) * (kKeyW + kGap), row_.y, kKeyW, row_.h};
    }
    // `frames` 0 = no sample: the zoom keys are greyed. `edits` false (a take runs): UNDO too.
    void draw(DrawList&, const UiContext&, const WaveformModel&, float plotW, bool redo, bool edits = true) const;

    // The key under the finger acts at once; None: not on one.
    Key down(float x, float y, double nowMs) noexcept;
    void up() noexcept { held_ = Key::None; }
    Key tick(double nowMs) noexcept; // each frame: a held zoom key's repeat
    bool held() const noexcept { return held_ != Key::None; }

private:
    constexpr int keys() const noexcept { return undo_ ? 3 : 2; }
    RectF row_;
    bool undo_;
    Key held_ = Key::None;
    double nextMs_ = 0;
};

struct WaveKey
{
    std::string_view label {}, line2 {};
    bool toggle = false, on = false, disabled = false, focused = false, primary = false, destructive = false;
};
void drawWaveKey(DrawList&, const UiContext&, RectF, const WaveKey&);

// Key `i` of a row of `n` whose groups start at the keys in `groups` (bit i): keys stand 8 lpx apart, groups 20.
constexpr RectF waveKeyCell(RectF row, int i, int n, std::uint32_t groups) noexcept
{
    constexpr float kGap = 8, kGroupGap = 20;
    float gaps = 0, before = 0;
    for (int k = 1; k < n; ++k)
    {
        const float g = ((groups >> k) & 1u) != 0 ? kGroupGap : kGap;
        gaps += g;
        before += k <= i ? g : 0.0f;
    }
    const float w = (row.w - gaps) / static_cast<float>(n);
    return {row.x + w * static_cast<float>(i) + before, row.y, w, row.h};
}
} // namespace gui
