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
        if (frame != drawn_ || accent_ != p.accent || head_ != p.playhead || low_ != p.meterLow)
        {
            drawn_ = frame;
            accent_ = p.accent;
            head_ = p.playhead;
            low_ = p.meterLow;
            pixels_.resize(static_cast<std::size_t>(width_) * height_);
            paint(static_cast<float>(frame) / kFrames);
            image_ = {pixels_.data(), width_, height_, width_, image_.serial + 1};
        }
        dl.image(box, image_);
    }

    bool dirty(double nowMs) const { return moving_ && drawn_ != frameAt(nowMs); }

private:
    static constexpr int kFrames = 72;
    static int frameAt(double ms) { return static_cast<int>(std::fmod(std::max(0.0, ms) * 0.03, kFrames)); }

    const std::uint16_t width_, height_;
    mutable std::vector<std::uint32_t> pixels_;
    mutable Image image_;
    mutable int drawn_ = -1;
    mutable bool moving_ = false;
    mutable std::uint32_t accent_ = 0, head_ = 0, low_ = 0;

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
        const float cursor = (0.5f - 0.46f * std::cos(t)) * (width_ - 1);
        float cursorY = cy;
        const auto trace = mix(accent_, head_, 88);
        const auto echo = mix(accent_, low_, 160);
        std::fill(pixels_.begin(), pixels_.end(), 0u);
        float prev[4] = {cy, cy, cy, cy};
        for (int x = 0; x < width_; ++x)
        {
            const float u = static_cast<float>(x) / (width_ - 1);
            const float envelope = std::sin(u * turn * 0.5f);
            const float gain = envelope * envelope;
            const float bend = 0.46f * std::sin(u * turn * 2 + t);
            const float a = u * turn * (compact ? 2.4f : 3.4f) - 2 * t + bend;
            const float peak = cy * gain * (0.78f + 0.17f * std::cos(t - u * turn * 2));
            const float d = std::abs(static_cast<float>(x) - cursor);
            const auto put = [&](int y, std::uint32_t colour, float alpha) {
                if (y < 0 || y >= height_ || alpha <= 0)
                    return;
                auto& pixel = pixels_[static_cast<std::size_t>(y * width_ + x)];
                const auto opacity = static_cast<unsigned>(std::min(255.0f, alpha));
                if (opacity >= (pixel >> 24))
                    pixel = (opacity << 24) | (colour & 0xFFFFFFu);
            };

            // Time marks and the centre line fade out at the ends of the display.
            const int mid = height_ / 2;
            put(mid, accent_, 90 * envelope);
            if (large && (x - width_ / 2) % 14 == 0)
            {
                const int tick = (x - width_ / 2) % 56 == 0 ? 4 : 2;
                for (int i = -tick; i <= tick; ++i)
                    put(mid + i, head_, 80 * envelope);
                for (int i = 12; i < mid; i += 12)
                {
                    put(mid + i, accent_, 70 * gain);
                    put(mid - i, accent_, 70 * gain);
                }
            }

            // The scope's main voice bends through two harmonics. Short trails separate as the
            // slope steepens. Join adjacent columns before antialiasing to keep steep edges whole.
            for (int line = compact ? 1 : 3; line >= 0; --line)
            {
                const float lag = static_cast<float>(line);
                const float angle = a + lag * 0.42f;
                const float signal = 0.77f * std::sin(angle) + 0.23f * std::sin(2 * angle + 3 * t);
                const float y = cy - peak * (1 - 0.13f * lag) * signal;
                const float middle = (prev[line] + y) * 0.5f;
                const float half = std::abs(prev[line] - y) * 0.5f;
                prev[line] = y;
                const float radius = line == 0 ? (large ? 1.55f : 1.24f) : 1.15f;
                const float reach = line == 0 && ! compact ? 6 : radius;
                const auto colour = line == 0 ? trace : line == 1 ? accent_ : echo;
                const float alpha = (line == 0 ? 255 : 154 - 30 * lag) * std::min(1.0f, 3 * envelope);
                const int last = static_cast<int>(middle + half + reach);
                for (int row = static_cast<int>(middle - half - reach); row <= last; ++row)
                {
                    const float distance = std::max(0.0f, std::abs(static_cast<float>(row) - middle) - half);
                    if (line == 0 && ! compact)
                        put(row, accent_, (reach - distance) * 10 * gain);
                    put(row, colour, alpha * std::min(1.0f, radius - distance));
                }
            }
            if (d <= 0.5f)
                cursorY = prev[0];
            if (compact || d > 4)
                continue;
            const float intensity = 0.45f + 0.55f * envelope;
            if (d < 1)
                for (int y = 3; y < height_ - 3; ++y)
                    put(y, head_, 138 * intensity * (1 - d));
            for (int y = 0; y < 4; ++y)
                if (d < 4 - y)
                    put(y, head_, 255 * intensity);
        }
        if (compact)
            return;
        // A round playhead even at steep crossings, where the trace can rise several pixels per column.
        const int x0 = static_cast<int>(cursor), y0 = static_cast<int>(cursorY);
        for (int y = std::max(0, y0 - 4); y <= std::min(height_ - 1, y0 + 4); ++y)
            for (int x = std::max(0, x0 - 4); x <= std::min(width_ - 1, x0 + 4); ++x)
            {
                const float dx = static_cast<float>(x) - cursor, dy = static_cast<float>(y) - cursorY;
                const float alpha = std::clamp((10 - dx * dx - dy * dy) * 0.23f, 0.0f, 1.0f);
                auto& pixel = pixels_[static_cast<std::size_t>(y * width_ + x)];
                const auto coverage = std::max(pixel >> 24, static_cast<unsigned>(255 * alpha));
                pixel = (coverage << 24) | mix(pixel, head_, static_cast<unsigned>(256 * alpha));
            }
    }
};
} // namespace gui
