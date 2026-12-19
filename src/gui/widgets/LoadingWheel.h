// Electric pinwheel. Three pairs of arms repeat every third of a turn. Cache only that arc,
// one frame at a time on first use. The renderer can retain each immutable sprite.
#pragma once

#include "gui/render/DrawList.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>

namespace gui
{
class LoadingWheel
{
public:
    void draw(DrawList& dl, double nowMs, bool reduceMotion, float x, float y, float radius) const
    {
        frame_ = reduceMotion ? -1 : frameAt(nowMs);
        static std::array<Sprite, kFrames> sprites;
        const int index = std::max(0, frame_);
        auto& sprite = sprites[static_cast<std::size_t>(index)];
        if (! sprite.image.pixels)
            sprite.paint(index);
        dl.image({x - radius, y - radius, 2 * radius, 2 * radius}, sprite.image);
    }

    bool dirty(double nowMs) const { return frame_ >= 0 && frame_ != frameAt(nowMs); }

private:
    static constexpr int kSize = 80, kFrames = 18;
    static int frameAt(double ms) { return static_cast<int>(std::fmod(std::max(0.0, ms) / 40.0, kFrames)); }
    mutable int frame_ = -1;

    struct Sprite
    {
        std::array<std::uint32_t, kSize * kSize> pixels {};
        Image image {};

        // A soft brush with straight-alpha edges. Coordinates are relative to the hub.
        void dot(float x, float y, float radius, unsigned colour)
        {
            x += (kSize - 1) * 0.5f;
            y += (kSize - 1) * 0.5f;
            const float inv = 1 / (radius * radius);
            const int right = std::min(kSize - 1, static_cast<int>(x + radius));
            const int bottom = std::min(kSize - 1, static_cast<int>(y + radius));
            for (int j = std::max(0, static_cast<int>(y - radius)); j <= bottom; ++j)
                for (int i = std::max(0, static_cast<int>(x - radius)); i <= right; ++i)
                {
                    const float dx = static_cast<float>(i) - x, dy = static_cast<float>(j) - y;
                    const float w = 1 - (dx * dx + dy * dy) * inv;
                    if (w <= 0)
                        continue;
                    auto& p = pixels[static_cast<std::size_t>(j * kSize + i)];
                    const auto a = static_cast<unsigned>(static_cast<float>(colour >> 24) * w);
                    const auto b = (p >> 24) * (255 - a) / 255;
                    if (a == 0)
                        continue;
                    const auto channel = [&](unsigned shift) {
                        return ((((colour >> shift) & 255) * a + ((p >> shift) & 255) * b) / (a + b)) << shift;
                    };
                    p = ((a + b) << 24) | channel(16) | channel(8) | channel(0);
                }
        }

        void star(float x, float y, float size)
        {
            dot(x, y, size * 1.6f, 0x9660EFFF);
            for (float d = -size; d <= size; d += 0.5f)
            {
                const float r = 0.7f + (size - std::abs(d)) * 0.22f;
                dot(x + d * 0.8f, y, r, 0xEDDEFFFF);
                dot(x, y + d, r, 0xEDFFFFFF);
            }
        }

        void paint(int index)
        {
            constexpr float turn = 6.2831853f;
            const float phase = turn * static_cast<float>(index) / kFrames;
            dot(0, 0, 39, 0xD3070F3F);
            dot(0, 0, 30, 0xE721167D);
            constexpr int pairs = 3;
            for (int arm = 0; arm < pairs * 2; ++arm)
            {
                const float start = (phase + static_cast<float>(arm) * turn / 2) / pairs;
                const bool ice = arm % 2 == 0;
                // Sweep a tapered ribbon, then trace a broken arc of white fire along its edge.
                for (int layer = 0; layer < 3; ++layer)
                    for (int i = 0; i <= 48; ++i)
                    {
                        const float t = static_cast<float>(i) / 48;
                        const float taper = 1 - t;
                        const float wave = std::sin(phase * 2 + t * 27 + (ice ? 0 : turn / 2));
                        const float a = start - t * (0.65f + 0.87f * t);
                        const float r = 4 + 29 * t + (layer == 2 ? wave * t * 1.85f : 0);
                        const float angle = a + (layer == 2 ? 0.18f * taper : 0);
                        const float x = r * std::cos(angle), y = r * std::sin(angle);
                        if (layer == 0)
                            dot(x, y, 4 + taper * 6, ice ? 0x25006CFF : 0x284926FF);
                        else if (layer == 1)
                            dot(x, y, 1.5f + taper * 5, ice ? 0xC10DDEFF : 0xD59243FF);
                        else
                            dot(x, y, 1.15f + taper * 1.65f, ice ? 0xFFFFFFFF : 0xFFFFDAFF);
                    }
                // Forks lift off the trailing edge and fade into tiny orbiting sparks.
                const float a = start - 1.52f;
                const float side = a + 0.65f;
                for (int i = 0; i < 15; ++i)
                {
                    const float t = static_cast<float>(i) / 15;
                    const float r = 24 + t * 10 + (i >= 7 && i < 10 ? -2 : 0);
                    const float angle = side - 0.32f * t + 0.05f * std::sin(phase);
                    dot(r * std::cos(angle), r * std::sin(angle), 1.7f - t, ice ? 0xD585FCFF : 0xDCDF9BFF);
                }
                star(33 * std::cos(a), 33 * std::sin(a), ice ? 4.5f : 2.5f);
                dot(36 * std::cos(a + 0.28f), 36 * std::sin(a + 0.28f), 1.6f, 0xCCACF5FF);
            }
            dot(0, 0, 9, 0xFF2E86FF);
            dot(0, 0, 5, 0xFFFFFFFF);
            star(0, 0, 8 + std::sin(phase));
            image = {pixels.data(), kSize, kSize, kSize, 1, {}, true};
        }
    };
};
} // namespace gui
