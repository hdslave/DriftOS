#include "gui/screens/trackmenu/FxIconMotion.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <initializer_list>

namespace gui::screens
{
namespace
{
constexpr double kTwoPi = 6.283185307179586;

bool oneOf(std::string_view id, std::initializer_list<std::string_view> ids) noexcept
{
    return std::find(ids.begin(), ids.end(), id) != ids.end();
}
} // namespace

FxIconDrive fxIconDrive(std::string_view visual, const fxvis::VisualModel& m, double bpm) noexcept
{
    FxIconDrive d;
    const double beat = 60.0 / std::max(20.0, bpm);
    double hz = 1;
    if (visual == "lfoCurve") // its cycles over the page's window: 4 s free, 4 bars synced
    {
        hz = static_cast<double>(m.cycles) / (m.sync ? 16 * beat : 4.0);
        d.depth = m.depth;
    }
    else if (visual == "delayTaps") // one repeat per tap; the page's window is 2 s free, 1 bar synced
    {
        hz = 1.0 / std::max(0.02, static_cast<double>(m.tapFraction) * (m.sync ? 4 * beat : 2.0));
        d.depth = m.feedback;
    }
    else if (visual == "decayCurve") // a ring leaves the source every 0.4 … 2.8 s, slower the longer the tail
    {
        hz = 1.0 / (0.4 + 2.4 * static_cast<double>(m.lengthFraction));
        d.depth = 1 - 0.7f * m.damping;
    }
    else if (visual == "meters")
    {
        d.depth = 1 - 1 / std::max(1.0f, m.ratio);
        d.threshold = m.threshold;
    }
    else if (visual == "duckEnvelope")
    {
        d.depth = m.duckDepth;
        d.releaseMs = 100 + 1500 * m.releaseFraction;
    }
    else if (visual == "pitchSplice") // the read pointer sweeps faster the further the pitch moves
    {
        const float octaves = std::fabs(std::log2(std::max(0.01f, m.pitchRatio)));
        hz = 0.25 + 3 * static_cast<double>(octaves);
        d.depth = octaves;
    }
    d.hz = static_cast<float>(std::clamp(hz, 0.05, 4.0));
    d.depth = std::clamp(d.depth, 0.0f, 1.0f);
    return d;
}

IconMotion fxIconMotion(std::string_view icon, const FxIconDrive& d, double phase, double nowMs) noexcept
{
    IconMotion m;
    const auto cycle = static_cast<float>(phase - std::floor(phase));                // 0 … 1 within a cycle
    const auto wave = static_cast<float>(std::sin(kTwoPi * phase));                  // −1 … 1
    const auto sweep = 0.5f - 0.5f * static_cast<float>(std::cos(kTwoPi * phase)); // 0 → 1 → 0
    const float depth = d.depth, level = std::clamp(d.level, 0.0f, 1.0f);
    const double since = std::max(0.0, d.sinceHitMs);
    if (oneOf(icon, {"chorus", "flanger", "phaser"})) // modulation: a light sweeps across, wider the deeper
    {
        m.spot = sweep;
        m.spotWidth = 0.12f + 0.3f * depth;
        m.spotFloor = 0.45f;
    }
    else if (icon == "tremolo") // the bars swell and dip
    {
        const float dip = depth * 0.5f * (1 + wave);
        m.gain = 1 - 0.45f * dip;
        m.squash = 1 - 0.4f * dip;
    }
    else if (icon == "autopan") // the source swings between the sides and lights the side it leans to
    {
        const float at = 12 + 7 * depth * wave; // grid x
        m.partDx[2] = at - 14;                  // the disc is drawn at x 14
        m.spot = at / 24;
        m.spotWidth = 0.35f;
        m.spotFloor = 0.55f;
    }
    else if (icon == "ringmod") // the multiplier rocks
        m.partTurn[1] = 0.6f * depth * wave;
    else if (oneOf(icon, {"delay", "delayBus"})) // the repeats light in turn, each quieter by the feedback
    {
        const auto at = static_cast<float>(std::fmod(phase, 3.0)); // the phase counts repeats: three circles
        float echo = 1;
        for (std::size_t k = 0; k < 3; ++k, echo *= std::max(0.2f, depth))
        {
            const float t = at - static_cast<float>(k);
            m.partGain[k] = 0.5f + (t >= 0 && t < 1 ? 1 - t : 0) * echo; // a sharp onset, then it fades
        }
    }
    else if (icon == "tapeecho") // the tape runs past, the hubs pulse with each repeat
    {
        m.spot = cycle;
        m.spotWidth = 0.18f;
        m.spotFloor = 0.5f;
        m.partGain[2] = m.partGain[3] = 0.6f + 0.4f * (1 - cycle) * std::max(0.2f, depth);
    }
    else if (oneOf(icon, {"reverb", "platereverb"})) // rings leave the source and die away
    {
        const bool plate = icon == "platereverb";
        m.ringX = plate ? 12 : 4.5f;
        m.ringY = plate ? 13.25f : 12;
        m.ring = cycle * (plate ? 10.0f : 18.0f);
        m.ringWidth = plate ? 2.0f : 3.0f;
        m.ringFloor = 0.45f;
        m.gain = 1 - 0.35f * cycle * (1 - depth); // a damped tail fades sooner
    }
    else if (icon == "vpitch") // the read pointer sweeps
    {
        m.spot = cycle;
        m.spotWidth = 0.15f;
        m.spotFloor = 0.45f;
    }
    else if (icon == "autowah") // the band follows the level
    {
        m.spot = 0.2f + 0.6f * level;
        m.spotWidth = 0.25f;
        m.spotFloor = 0.5f;
    }
    else if (oneOf(icon, {"eq2", "filter", "afsControl", "channeleq", "parameq", "dynamiceq"})) // the curve glows with the level
        m.gain = 0.55f + 0.45f * level;
    else if (icon == "compressor") // squashes as the level passes the threshold
    {
        const float over = std::clamp((level - d.threshold) / std::max(0.05f, 1 - d.threshold), 0.0f, 1.0f);
        m.squash = 1 - 0.35f * over * depth;
    }
    else if (icon == "limiter") // the signal pushes against the wall, which lights as it is hit
    {
        m.partDx[2] = 2.5f * level;
        m.partGain[0] = 0.6f + 0.4f * level;
    }
    else if (icon == "ducker") // the level dips at the source's hit and recovers
        m.partDy[1] = 4 * depth * static_cast<float>(std::exp(-since / static_cast<double>(d.releaseMs)));
    else if (icon == "transient") // flashes at the track's onsets
        m.gain = 0.55f + 0.45f * static_cast<float>(std::exp(-since / 150.0));
    else if (icon == "distortion") // jitters with the level, a new pattern twelve times a second
    {
        m.jitter = 1.2f * level;
        m.seed = static_cast<std::uint32_t>(static_cast<std::int64_t>(std::max(0.0, nowMs) / 83.0));
    }
    else if (icon == "lofi") // the steps light one at a time
    {
        m.spot = (std::floor(cycle * 7) + 0.5f) / 7;
        m.spotWidth = 0.08f;
        m.spotFloor = 0.5f;
    }
    return m;
}
} // namespace gui::screens
