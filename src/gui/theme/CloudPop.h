// Cloud Pop uses one grid for touch, text, glass and the space between the pads.
// Place its edges on whole panel pixels before converting to canvas units.
#pragma once

#include "gui/core/Layout.h"

#include <algorithm>
#include <array>
#include <string_view>

namespace gui::theme::cloud
{
inline constexpr float px = touch::kToCanvas;
inline constexpr int margin = 10, gap = 8, padW = 170, padH = 68, top = 97;
inline constexpr int pitchX = padW + gap, pitchY = padH + gap;

constexpr bool padGrid(std::string_view screen) noexcept
{
    return screen == "home" || screen == "trackSetting";
}

constexpr RectF pad(int track) noexcept
{
    const int col = (track - 1) % 4, row = 3 - (track - 1) / 4;
    const float x = static_cast<float>(margin + pitchX * col);
    const float y = static_cast<float>(top + pitchY * row);
    return {x * px, y * px, (x + padW) * px - x * px, (y + padH) * px - y * px};
}

inline constexpr float masterX = (margin + 4 * pitchX) * px;
inline constexpr RectF master {masterX, top * px, layout::canvasW - margin * px - masterX, (3 * pitchY + padH) * px};
// The first row of controls begins ten pixels below the toolbar. Split that
// space evenly on either side of the top edge of the frosted sheet.
inline constexpr RectF sheet {0, layout::bodyY + layout::gap, layout::canvasW, layout::bodyH - layout::gap};
// Project, tempo, scene, position, two source keys and the menu or track controls.
using Toolbar = std::array<RectF, 6 + layout::menuCount>;
inline constexpr RectF stripLabel {300 * px, 419 * px, 200 * px, 40 * px};
inline constexpr RectF stripFace {margin * px, 401 * px, layout::canvasW - 2 * margin * px, 75 * px};
constexpr float keyRadius(RectF key) noexcept { return key.h * (key.w <= 126 ? 0.43f : 0.36f); }
// Centre the bar beads under the 60 px beat graphic and the position digits.
// Leave extra room at the curved ends of the glass, even with SHIFT held.
inline constexpr int barWidth = 65;
inline constexpr RectF barStrip(RectF position) noexcept
{
    const float w = std::min(barWidth * px, position.w - 18 * px);
    return {position.x + (position.w - w) / 2, position.y, w, position.h - px};
}

inline constexpr int beatWidth = 60, beatHeight = 20;
const std::uint32_t* beatFrame(std::string_view position) noexcept;
void drawToolbar(DrawList& dl, const Toolbar& keys, std::uint32_t ink);
void drawStrip(DrawList& dl, std::uint32_t ink, bool labelOnly);

// A single lens encloses a key and its number. Both rows use fixed screen positions.
enum class Bank { Mixer, Steps };
inline constexpr float bankRadius = 11 * px;
void drawBank(DrawList& dl, Bank bank, RectF first, float pitch, std::uint32_t ink);

// Track Menu and Utility share one sheet of refracted sky. Only the geometry
// belongs here. Focus, names, plots and settings are drawn live above it.
class Panels
{
public:
    void add(RectF rect, float radius);
    void draw(DrawList& dl, std::uint32_t ink) const;
    // For a dynamic layout, queue the image behind the controls, collect the
    // hit rectangles as they are drawn, then update it before the frame ends.
    static void queue(DrawList& dl, std::uint32_t ink);
    void update() const;

private:
    struct Face
    {
        RectF rect;
        float radius;
    };
    std::array<Face, 32> faces_ {}; // also covers the touch strip picker and its navigation keys
    std::size_t count_ = 0;
};

inline constexpr RectF utilityTitle {16, 152, 1248, 44};
inline constexpr RectF listFace(RectF r) noexcept { return {r.x, r.y + 2, r.w, r.h - 4}; }
} // namespace gui::theme::cloud
