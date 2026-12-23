// STEREO IMAGE's two pictures, drawn into pixels at the surface's own resolution:
//
//   field   the stereo field as half a disc: the level in every direction (StereoField) from the disc's middle
//           outward, filled, and the held level as a line. Rings and the two lines at ±45° (only left, only right)
//           under it.
//   scope   the goniometer: every point of the signal at (SIDE, MID), left up the left edge and right up the right
//           one, glowing for TRAIL. The diamond is full scale at 0 dB of ZOOM.
//
// The page shows one of them at a time and draws only that one. clearScope() when it changes, so that the goniometer
// starts dark.
//
// Both take the accent where left and right agree (|SIDE| < |MID|) and turn toward the warning and the record red beyond
// ±45°, where a sum to mono cancels: the louder the sound there, the more, so a quiet wash of it stays calm.
//
// setup() makes the parts that stay (every pixel's direction, distance, ink and grid); it allocates, and runs only when
// the colours or the surface's scale change. The rest touches each pixel once a frame.
#pragma once

#include "gui/render/DrawList.h"
#include "gui/screens/mixer/GlowPicture.h"
#include "gui/screens/mixer/StereoField.h"

#include <array>
#include <cstdint>
#include <span>
#include <vector>

namespace gui::screens
{
class StereoPainter
{
public:
    // In canvas lpx. The disc's middle is at (kFieldW / 2, kFieldH) of its picture, the diamond's at its picture's.
    static constexpr float kFieldW = 552, kFieldH = 280, kFieldRadius = 272, kScopeSide = 304;
    static constexpr float kFieldTopDb = -10.0f, kRingDb = 10.0f; // the disc's edge; a ring every so much under it
    struct Inks
    {
        std::uint32_t face = 0, grid = 0, line = 0; // the panel's, the rings', the held line's
        std::uint32_t inPhase = 0, edge = 0, opposite = 0;
        bool light = false; // a light panel
        bool operator== (const Inks&) const = default;
    };

    using DirectionInks = std::array<std::uint32_t, 361>; // every quarter of a degree from the centre outward

    StereoPainter() = default;
    StereoPainter(const StereoPainter&) = delete; // the images point into it
    StereoPainter& operator= (const StereoPainter&) = delete;

    void setup(const Inks& inks, float scale, float rangeDb); // `scale`: surface pixels per lpx
    void field(const StereoField& f) noexcept;
    // The points the field took last, at `gain` (linear, 1 = full scale on the diamond), `seconds` after the last call.
    void scope(const StereoField& f, float pointFull, float gain, float seconds, float trailSeconds) noexcept;
    void clearScope() noexcept;

    const Image& fieldImage() const noexcept { return fieldImage_; }
    const Image& scopeImage() const noexcept { return scope_.image(); }
    bool glowing() const noexcept { return scope_.glowing(); }

private:
    static constexpr int kAngles = 720; // a quarter of a degree each
    struct Spot
    {
        std::uint16_t angle = 0, radius = 0; // radius in 1/32 pixel
    };
    struct Row
    {
        int first = 0, last = 0; // the pixels of a row inside the disc
    };
    void setupField(const DirectionInks& inks);
    void setupScope(const DirectionInks& inks);

    Inks inks_ {};
    float scale_ = 0.0f, rangeDb_ = 0.0f;
    int fieldW_ = 0, fieldH_ = 0;
    std::vector<Spot> spots_;
    std::vector<Row> rows_;
    std::vector<std::uint32_t> fieldGround_, fieldInk_, fieldPixels_;
    GlowPicture scope_;
    std::array<std::uint16_t, kAngles + 1> fill_ {}, held_ {}, fillSlope_ {}, heldSlope_ {};
    Image fieldImage_ {};
    float drawn_ = 0.0f; // how far out the field picture has been drawn on (pixels)
};
} // namespace gui::screens
