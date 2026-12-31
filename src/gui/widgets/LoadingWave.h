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
    static constexpr float kTurn = 6.2831853f;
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

    void put(int x, int y, std::uint32_t colour, float alpha) const
    {
        if (y < 0 || y >= height_ || alpha < 1)
            return;
        auto& pixel = pixels_[static_cast<std::size_t>(y * width_ + x)];
        const auto opacity = static_cast<unsigned>(std::min(255.0f, alpha));
        const auto under = (pixel >> 24) * (255 - opacity) / 255;
        if (under == 0)
            pixel = (opacity << 24) | (colour & 0xFFFFFFu);
        else
            pixel = ((opacity + under) << 24) | mix(pixel, colour, 256 * opacity / (opacity + under));
    }

    // Echo fan for the 280 x 96 project search. The small indicators keep their own stroke widths.
    void paintEchoFan(float t) const
    {
        const auto grid = mix(accent_, highlight_, 100);
        for (int x = 20; x <= 260; x += 10)
        {
            const bool major = (x - 20) % 40 == 0;
            for (int k = -3; k <= 3; ++k)
                put(x, 48 + 10 * k, grid, k == 0 ? 109 : major ? 62 : 30);
            if (major)
                for (int y = 46; y <= 50; ++y)
                    put(x, y, grid, 82);
        }

        // Draw oldest first. Each earlier trace is lower and fainter, even after a skipped frame.
        const auto lead = mix(accent_, highlight_, 184);
        const auto echo = mix(accent_, low_, 92);
        for (int layer = 5; layer >= 0; --layer)
        {
            const float time = t - 0.136f * layer;
            const float height = 28 - 2.45f * layer;
            const float alpha = layer ? 162 - 23 * layer : 255;
            const float halfWidth = 0.5f * (layer ? 1.04f : 1.59f);
            const auto colour = layer ? mix(accent_, echo, 45 * layer) : lead;
            const auto sample = [&](float x) {
                const float u = (x - 10) / 260;
                const float envelope = std::sin(0.5f * kTurn * u);
                // Slightly offset the bend and the change in height so successive crests differ.
                const float bend = 0.13f * std::cos(time + kTurn * u - 0.78f);
                const float breath = 1 + 0.04f * std::sin(2 * time - kTurn * u);
                const float angle = 3.08f * kTurn * u - 2 * time + bend;
                const float signal = 0.925f * std::sin(angle) + 0.075f * std::sin(2 * angle + time);
                return 48 - height * (envelope * envelope) * breath * signal;
            };

            // Measure perpendicular to the curve using the two edges of each pixel column.
            float left = sample(9.5f);
            for (int x = 10; x <= 270; ++x)
            {
                const float right = sample(x + 0.5f);
                const float slope = right - left;
                const float middle = 0.5f * (left + right);
                left = right;
                const float scale = std::sqrt(1 + slope * slope);
                const float extent = (halfWidth + (layer ? 1.0f : 3.5f)) * scale;
                const float fade = std::min(1.0f, std::min(x - 10, 270 - x) / 34.0f);
                for (int y = static_cast<int>(middle - extent); y <= middle + extent; ++y)
                {
                    const float distance = std::abs(y - middle) / scale;
                    if (layer == 0)
                    {
                        const float glow = std::max(0.0f, 1 - distance / 3.5f);
                        put(x, y, colour, 48 * fade * (glow * glow));
                    }
                    const float coverage = std::clamp(0.5f + halfWidth - distance, 0.0f, 1.0f);
                    put(x, y, colour, alpha * fade * coverage);
                }
            }
        }
    }

    void paint(float phase) const
    {
        std::fill(pixels_.begin(), pixels_.end(), 0u);
        const float t = phase * kTurn;
        if (width_ == 280 && height_ == 96)
        {
            paintEchoFan(t);
            return;
        }
        const float cy = (height_ - 1) * 0.5f;
        const bool compact = height_ < 32;
        const bool large = height_ >= 80;
        const auto trace = mix(accent_, highlight_, compact ? 108 : 88);
        const auto echo = mix(accent_, low_, 160);
        const float stroke = compact ? 1.22f : large ? 1.55f : 1.24f;
        const float trail = compact ? 1.0f : 1.15f;
        float prev[4] = {cy, cy, cy, cy};
        for (int x = 0; x < width_; ++x)
        {
            const float u = compact ? static_cast<float>(x + 1) / width_
                                    : static_cast<float>(x) / (width_ - 1);
            const float envelope = std::sin(u * kTurn * 0.5f);
            const float gain = envelope * envelope;
            const float carrier = u * kTurn * (compact ? 2.0f : 3.15f);
            const float fade = compact ? std::min(1.0f, 4.5f * std::min(x, width_ - 1 - x) / width_)
                                       : std::min(1.0f, 3 * envelope);

            // Time marks and the centre line fade out at the ends of the display.
            const int mid = height_ / 2;
            put(x, mid, accent_, compact ? 46 * gain : 90 * envelope);
            if (large && (x - width_ / 2) % 14 == 0)
            {
                const int tick = (x - width_ / 2) % 56 == 0 ? 4 : 2;
                for (int i = -tick; i <= tick; ++i)
                    put(x, mid + i, highlight_, 80 * envelope);
                for (int i = 12; i < mid; i += 12)
                {
                    put(x, mid + i, accent_, 70 * gain);
                    put(x, mid - i, accent_, 70 * gain);
                }
            }

            // Evaluate the same signal at earlier times for the fading trails. They keep their
            // spacing across skipped frames. Whole cycles in time keep both position and velocity
            // continuous at the loop boundary. Taper to silence at both ends of the trace.
            for (int line = compact ? 1 : 3; line >= 0; --line)
            {
                const float lag = static_cast<float>(line);
                const float time = t - lag * (compact ? 0.12f : 0.17f);
                // Keep most motion horizontal, with a gentle change in height and speed.
                const float bend = 0.12f * std::sin(u * kTurn + time);
                const float angle = carrier - 2 * time + bend;
                const float breath = (compact ? 0.62f : 0.56f) + 0.035f * std::sin(2 * time - u * kTurn);
                const float signal = 0.90f * std::sin(angle) + 0.10f * std::sin(2 * angle + time);
                const float y = cy - cy * gain * breath * signal;
                const float middle = (prev[line] + y) * 0.5f;
                const float slope = y - prev[line];
                prev[line] = y;

                // On the small tile measure across the stroke so steep sections stay as fine as crests.
                const float scale = compact ? std::sqrt(1.0f + slope * slope) : 1.0f;
                const float half = compact ? 0.0f : std::abs(slope) * 0.5f;
                const float radius = line == 0 ? stroke : trail;
                const float reach = line == 0 && ! compact ? 6 : radius;
                const auto colour = line == 0 ? trace : line == 1 ? accent_ : echo;
                const float tailAlpha = compact ? 108 * gain : (155 - 34 * lag) * fade;
                const float alpha = line == 0 ? 255 * fade : tailAlpha;
                const float normal = compact ? 1.0f / scale : 1.0f;
                const float extent = half + reach * scale;
                const int last = static_cast<int>(middle + extent);
                for (int row = static_cast<int>(middle - extent); row <= last; ++row)
                {
                    const float distance = std::max(0.0f, std::abs(static_cast<float>(row) - middle) - half) * normal;
                    if (line == 0 && ! compact)
                        put(x, row, accent_, (reach - distance) * 10 * gain);
                    put(x, row, colour, alpha * std::min(1.0f, radius - distance));
                }
            }
        }
    }
};
} // namespace gui
