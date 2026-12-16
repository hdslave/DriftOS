// A stereo signal for STEREO IMAGE's tests and pictures, and the view "meter.stereo" read from it the way the engine
// reads it (a 300 ms exponential mean). Four parts, one a band, so that each band's correlation is known by what went
// into it: a mono kick and bass; low mids a little to the left; high mids spread; highs of their own in either channel.
#pragma once

#include "gui/screens/mixer/StereoImageView.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <random>
#include <vector>

namespace meterrig
{
class StereoDemo
{
public:
    using View = gui::screens::StereoImageView;
    static constexpr double kRate = 44100.0;
    float spread = 1.0f;   // the high mids' SIDE
    bool opposite = false; // the right channel turned over

    StereoDemo()
    {
        view.points = ring_.data();
        view.pointCapacity = static_cast<int>(ring_.size());
        view.live = view.accumulating = true;
    }
    // `seconds` more of it.
    void play(double seconds)
    {
        const auto frames = static_cast<long>(seconds * kRate);
        constexpr float alpha = 1.0f / (0.3f * static_cast<float>(kRate));
        std::normal_distribution<float> noise(0.0f, 1.0f);
        for (long n = 0; n < frames; ++n, ++frame_)
        {
            const double t = static_cast<double>(frame_) / kRate, beat = std::fmod(t, 0.5);
            const auto sine = [t](double hz, double turn = 0.0)
            { return static_cast<float>(std::sin(6.283185307 * (hz * t + turn))); };
            const auto decay = [](double s, double by) { return static_cast<float>(std::exp(-s / by)); };
            std::array<std::array<float, 2>, 4> part {};
            const float low = 0.42f * sine(52) * decay(beat, 0.18) + 0.10f * sine(98);
            part[0] = {low, low};
            const float body = 0.10f * (sine(220) + sine(330) + 0.6f * sine(440));
            part[1] = {1.15f * body, 0.85f * body + 0.03f * sine(277)};
            const float mid = 0.05f * (sine(1480) + sine(2217) + sine(3300)), side = 0.05f * spread *
                (sine(1480, 0.21 + 0.1 * std::sin(1.1 * t)) + sine(2217, 0.13) + sine(3300, 0.3));
            part[2] = {mid - side, mid + side};
            const float hat = 0.05f * decay(std::fmod(t, 0.125), 0.03);
            part[3] = {hat * noise(random_), hat * noise(random_)};
            std::array<float, 2> all {};
            for (std::size_t b = 0; b < part.size(); ++b)
            {
                if (opposite)
                    part[b][1] = -part[b][1];
                add(1 + b, part[b][0], part[b][1], alpha);
                all[0] += part[b][0];
                all[1] += part[b][1];
            }
            add(0, all[0], all[1], alpha);
            if (frame_ % 4 == 0)
                ring_[view.pointTotal++ % ring_.size()] = {packed(all[0]), packed(all[1])};
        }
        read();
    }
    // One tone instead: L = `left`·sin, R = `right`·sin shifted by `turn` of a turn.
    void tone(double seconds, float left, float right, double turn = 0.0)
    {
        const auto frames = static_cast<long>(seconds * kRate);
        for (long n = 0; n < frames; ++n, ++frame_)
            if (frame_ % 4 == 0)
            {
                const double w = 6.283185307 * 997.0 * static_cast<double>(frame_) / kRate;
                ring_[view.pointTotal++ % ring_.size()] = {
                    packed(left * static_cast<float>(std::sin(w))),
                    packed(right * static_cast<float>(std::sin(w + 6.283185307 * turn)))};
            }
        ++view.serial;
    }

    View view;

private:
    struct Sums
    {
        float ll = 0, rr = 0, lr = 0;
    };
    std::int16_t packed(float v) const
    {
        return static_cast<std::int16_t>(std::clamp(v, -1.99f, 1.99f) * view.pointFull);
    }
    void add(std::size_t s, float l, float r, float alpha)
    {
        auto& m = sums_[s];
        m.ll += alpha * (l * l - m.ll);
        m.rr += alpha * (r * r - m.rr);
        m.lr += alpha * (l * r - m.lr);
    }
    void read()
    {
        const auto db = [](float ms) { return ms > 1e-12f ? 10.0f * std::log10(ms) : View::kNone; };
        for (std::size_t s = 0; s < sums_.size(); ++s)
        {
            const auto& m = sums_[s];
            view.valid[s] = m.ll > 1e-7f && m.rr > 1e-7f;
            view.correlation[s] = view.valid[s] ? m.lr / std::sqrt(m.ll * m.rr) : 0.0f;
        }
        const auto& a = sums_[0];
        const float half = 0.5f * (a.ll + a.rr), mm = std::max(half + a.lr, 0.0f), ss = std::max(half - a.lr, 0.0f);
        view.leftDb = db(a.ll);
        view.rightDb = db(a.rr);
        view.midDb = db(mm);
        view.sideDb = db(ss);
        view.levelValid = half > 1e-6f;
        view.balanceDb = view.rightDb - view.leftDb;
        view.width = 200.0f * std::sqrt(ss) / std::max(std::sqrt(mm) + std::sqrt(ss), 1e-9f);
        view.monoDb = db(mm) - db(mm + ss);
        if (frame_ > static_cast<long>(kRate))
        {
            view.programValid = true;
            view.correlationMin = std::min(view.correlationMin, view.correlation[0]);
            view.widthMax = std::max(view.widthMax, view.width);
            view.monoWorstDb = std::min(view.monoWorstDb, view.monoDb);
        }
        view.programSeconds = static_cast<double>(frame_) / kRate;
        ++view.serial;
    }

    std::vector<View::Point> ring_ = std::vector<View::Point>(4096);
    std::array<Sums, View::kSignals> sums_ {};
    std::mt19937 random_ {7};
    long frame_ = 0;
};
} // namespace meterrig
