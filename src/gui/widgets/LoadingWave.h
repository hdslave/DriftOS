// A synthetic scope trace for busy screens. Its phase comes from UI time, independent of playback,
// the audio callback and progress estimates. Each visible indicator reuses one small texture.
#pragma once

#include "gui/render/DrawList.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

namespace gui
{
class LoadingWave
{
public:
    LoadingWave(std::uint16_t width, std::uint16_t height) : width_(width), height_(height) {}

    void draw(DrawList& dl, const tokens::Palette& p, double nowMs, bool reduceMotion, RectF box) const
    {
        const int frame = reduceMotion ? 0 : frameAt(nowMs);
        moving_ = ! reduceMotion;
        if (frame != drawn_ || accent_ != p.accent || highlight_ != p.playhead || low_ != p.meterLow)
        {
            drawn_ = frame;
            accent_ = p.accent;
            highlight_ = p.playhead;
            low_ = p.meterLow;
            pixels_.resize(static_cast<std::size_t>(width_) * height_);
            paint(static_cast<float>(frame) / kFrames);
            image_ = {pixels_.data(), width_, height_, width_, image_.serial + 1};
        }
        dl.image(box, image_);
    }

    bool dirty(double nowMs) const { return moving_ && drawn_ != frameAt(nowMs); }

private:
    static constexpr int kFrames = 240;
    static int frameAt(double ms)
    {
        return static_cast<int>(std::fmod(std::max(0.0, ms), 4000.0) * kFrames / 4000.0);
    }

    const std::uint16_t width_, height_;
    mutable std::vector<std::uint32_t> pixels_;
    mutable Image image_;
    mutable int drawn_ = -1;
    mutable bool moving_ = false;
    mutable std::uint32_t accent_ = 0, highlight_ = 0, low_ = 0;

    static std::uint32_t mix(std::uint32_t a, std::uint32_t b, unsigned weight)
    {
        const auto channel = [&](unsigned shift) {
            return (((a >> shift & 255) * (256 - weight) + (b >> shift & 255) * weight) >> 8) << shift;
        };
        return channel(16) | channel(8) | channel(0);
    }

    void paint(float phase) const
    {
        constexpr float turn = 6.2831853f;
        const float t = phase * turn;
        const float cy = (height_ - 1) * 0.5f;
        const bool compact = height_ < 32;
        const bool large = height_ >= 80;
        const auto trace = mix(accent_, highlight_, 88);
        const auto echo = mix(accent_, low_, 160);
        std::fill(pixels_.begin(), pixels_.end(), 0u);
        float prev[4] = {cy, cy, cy, cy};
        for (int x = 0; x < width_; ++x)
        {
            const float u = static_cast<float>(x) / (width_ - 1);
            const float envelope = std::sin(u * turn * 0.5f);
            const float gain = envelope * envelope;
            const float carrier = u * turn * (compact ? 2.3f : 3.15f);
            const auto put = [&](int y, std::uint32_t colour, float alpha) {
                if (y < 0 || y >= height_ || alpha <= 0)
                    return;
                auto& pixel = pixels_[static_cast<std::size_t>(y * width_ + x)];
                const auto opacity = static_cast<unsigned>(std::min(255.0f, alpha));
                const auto under = (pixel >> 24) * (255 - opacity) / 255;
                if (under == 0)
                    pixel = (opacity << 24) | (colour & 0xFFFFFFu);
                else
                    pixel = ((opacity + under) << 24) | mix(pixel, colour, 256 * opacity / (opacity + under));
            };

            // Time marks and the centre line fade out at the ends of the display.
            const int mid = height_ / 2;
            put(mid, accent_, 90 * envelope);
            if (large && (x - width_ / 2) % 14 == 0)
            {
                const int tick = (x - width_ / 2) % 56 == 0 ? 4 : 2;
                for (int i = -tick; i <= tick; ++i)
                    put(mid + i, highlight_, 80 * envelope);
                for (int i = 12; i < mid; i += 12)
                {
                    put(mid + i, accent_, 70 * gain);
                    put(mid - i, accent_, 70 * gain);
                }
            }

            // Evaluate the same signal at earlier times for the three fading trails. They keep their
            // spacing across skipped frames. Whole cycles in time keep both position and velocity
            // continuous at the loop boundary. Taper to silence at both ends of the trace.
            for (int line = compact ? 1 : 3; line >= 0; --line)
            {
                const float lag = static_cast<float>(line);
                const float time = t - lag * 0.17f;
                const float bend = 0.34f * std::sin(u * turn + time);
                const float angle = carrier - 2 * time + bend;
                const float breath = 0.81f + 0.15f * std::sin(2 * time - u * turn);
                const float signal = 0.83f * std::sin(angle) + 0.17f * std::sin(2 * angle + time);
                const float y = cy - cy * gain * breath * signal;
                const float middle = (prev[line] + y) * 0.5f;
                const float half = std::abs(prev[line] - y) * 0.5f;
                prev[line] = y;
                const float radius = line == 0 ? (large ? 1.55f : 1.24f) : 1.15f;
                const float reach = line == 0 && ! compact ? 6 : radius;
                const auto colour = line == 0 ? trace : line == 1 ? accent_ : echo;
                const float alpha = (line == 0 ? 255 : 155 - 34 * lag) * std::min(1.0f, 3 * envelope);
                const int last = static_cast<int>(middle + half + reach);
                for (int row = static_cast<int>(middle - half - reach); row <= last; ++row)
                {
                    const float distance = std::max(0.0f, std::abs(static_cast<float>(row) - middle) - half);
                    if (line == 0 && ! compact)
                        put(row, accent_, (reach - distance) * 10 * gain);
                    put(row, colour, alpha * std::min(1.0f, radius - distance));
                }
            }
        }
    }
};
} // namespace gui
