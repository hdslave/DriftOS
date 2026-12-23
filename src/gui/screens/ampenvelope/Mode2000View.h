// 2000 MODE on the screens that show the amp envelope (AMP ENVELOPE's graph, the strip's ATTACK / HOLD / RELEASE
// captions, the TRACK MENU thumbnail; docs/2000-mode.md): whether a track plays the 2000's envelope (project.mode2000
// ON and a SAMPLE track) and that envelope, from the law the engine plays (params::display::ampenv2000, which is
// model/Mode2000Envelope.h). The knobs are the 2000's own parameters: ATTACK and RELEASE its 0–100 ATTACK and DECAY,
// HOLD its DECAY MODE (END / START). The captions show the value and its ramp's time (full velocity, unity pitch, no
// sample end); the graph is what a hit on the track's pad plays (full velocity, the track's PITCH, its region's length
// when it plays once). A note's own pitch and its velocity are not known here. The 30 ms rule (a one-shot with 30 ms or
// less to play is silent, model/Mode2000Envelope.h tooShort) is shown where a region or a slice is drawn: AMP
// ENVELOPE's graph and the TRACK MENU thumbnail, PLAYBACK's region and SET SLICE's slices (silentSlices below, at the
// track's PITCH and each slice's own).
#pragma once

#include "gui/core/ScreenHost.h"
#include "gui/screens/TrackInfo.h"
#include "gui/screens/ampenvelope/Mode2000Controls.h"
#include "gui/screens/playback/SampleView.h"
#include "gui/widgets/EnvelopeEditor.h"

#include "params/Display.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <span>
#include <string_view>

namespace gui::screens::amp2000
{
namespace m2k = ::params::display::ampenv2000;
namespace env = ::params::display::ampenv;
inline constexpr double kFramesPerSecond = m2k::kHardwareRate;

inline bool on(ScreenHost& host, int track) noexcept
{
    return host.values().spec("project.mode2000") != nullptr &&
           host.values().get("project.mode2000", host.state().trackScope(track)) >= 0.5f && trackMode(host, track) == 0;
}

// The 2000's time of a stage value (a knob, a held step's lock): ATTACK and RELEASE in ms of the 2000's 0–100 value,
// HOLD −1 END or 0 START (m2k::stageMs).
inline int stageMs(env::EnvStage stage, float value) noexcept
{
    return m2k::stageMs(stage, env::clampIndex(stage, value));
}

// A track's knobs as the 2000's setup: full velocity, unity pitch, no end known. `get(id, fallback)` reads a value.
template <typename Get> m2k::Setup setupOf(Get get)
{
    m2k::Setup s;
    s.attackMs = stageMs(env::EnvStage::Attack, get("env.attack", 0));
    s.holdMs = stageMs(env::EnvStage::Hold, get("env.hold", env::kInfinityIndex));
    s.decayMs = stageMs(env::EnvStage::Release, get("env.release", 0));
    return s;
}

// Whether a hit on the track's pad plays once (LOOP off, TIME STRETCH OFF, a sample): only then has its note an end.
template <typename Get> bool playsOnce(Get get, const SampleView& sample)
{
    return ! sample.empty() && get("env.bypass", 0) < 0.5f && get("playback.loop", 0) < 0.5f &&
           std::lround(get("playback.stretch", 0)) == 0;
}

// The track's TUNE in cents: tenths of a semitone, ±120.
template <typename Get> float tunedCents(Get get)
{
    return static_cast<float>(controls::tune(get("playback.pitch", 0) * 100.0f) * 10);
}

// The note a hit on the track's pad plays, as the engine's SAMPLE track makes it (SampleInstrument::mode2000Note):
// TUNE as its pitch step, and when it plays once its region's length (START and LENGTH clamped to the sample; LENGTH 0
// is the whole sample) in the 2000's frames.
template <typename Get> m2k::Note noteOf(Get get, const SampleView& sample)
{
    m2k::Note n;
    if (std::lround(get("playback.stretch", 0)) == 1) // RESAMPLE ignores TUNE
    {
        n.pitchStep = m2k::pitchStepForRate(sample.resampleRate);
        return n;
    }
    n.pitchStep = m2k::pitchStep(tunedCents(get));
    if (! playsOnce(get, sample))
        return n;
    const auto frames = [&](std::string_view id, float fallback)
    {
        const float v = get(id, fallback);
        return v <= 0.0f ? std::int64_t {0} : static_cast<std::int64_t>(std::llround(static_cast<double>(v)));
    };
    namespace pb = ::params::display::playback;
    const std::int64_t start = frames("playback.start", 0);
    const std::int64_t length = frames("playback.length", 0); // 0: the whole sample (the scene image's kWholeSample)
    const auto region = pb::clampRegion({start, start, length > 0 ? length : pb::kWholeSample}, sample.frames);
    n.frames44 = m2k::frames44(region.length, sample.sampleRate);
    return n;
}

// The 30 ms rule on SET SLICE: bit k = slice k (from starts[k] to the next start, the last to the sample's end) is
// silent when a pad hit plays it once at the track's PITCH plus its own (`cents`: SliceView::pitchCents), as the engine
// plays a SLICE note (voice::sliceRegion, sliceSound). 0 when a hit loops; the first 64 slices.
template <typename Get>
std::uint64_t silentSlices(Get get, const SampleView& sample, std::span<const std::int64_t> starts,
                           std::span<const std::int16_t> cents)
{
    if (! playsOnce(get, sample))
        return 0;
    m2k::Note n = noteOf(get, sample);
    const auto trackStep = n.pitchStep;
    std::uint64_t bits = 0;
    const std::size_t count = std::min<std::size_t>(starts.size(), 64);
    for (std::size_t k = 0; k < count; ++k)
    {
        const std::int64_t end = k + 1 < starts.size() ? starts[k + 1] : sample.frames;
        n.frames44 = m2k::frames44(end - starts[k], sample.sampleRate);
        const int own = k < cents.size() ? cents[k] : 0;
        n.pitchStep = own == 0 ? trackStep : m2k::pitchStep(tunedCents(get) + static_cast<float>(own));
        if (m2k::tooShort(n))
            bits |= std::uint64_t {1} << k;
    }
    return bits;
}

// The words the screens show for a silent note: the graphs and PLAYBACK's region, and SET SLICE's SLICE No. column.
inline constexpr std::string_view kTooShort = "TOO SHORT \xC2\xB7 SILENT IN 2000 MODE";
inline constexpr std::string_view kTooShortColumn = "TOO SHORT";

// Where the plan's held note bends, in seconds: the attack's end (its top, or the decay's start or forced stop that
// cuts it), the decay's start (−1: none; a loop's END waits for the release) and where the level stops falling (the
// decay's end or the forced stop).
struct Times
{
    float attackS = 0, decayStartS = -1, decayEndS = -1;
};
inline Times timesOf(const m2k::Plan& plan) noexcept
{
    const auto st = m2k::stages(plan);
    const auto seconds = [](std::int64_t frames)
    { return frames < 0 ? -1.0f : static_cast<float>(static_cast<double>(frames) / kFramesPerSecond); };
    return {std::max(0.0f, seconds(st.attackEnd)), seconds(st.decayStart), seconds(st.decayEnd)};
}

// The plan's held note as EnvelopeEditor's trace: the corners, eight points on the shutdown's tail, then cut where the
// sample ends (the voice stops there).
inline void traceOf(const m2k::Plan& plan, EnvelopeTrace& out) noexcept
{
    out = {};
    const auto add = [&](double frames)
    {
        if (out.n < EnvelopeTrace::kMax)
        {
            out.s[static_cast<std::size_t>(out.n)] = static_cast<float>(frames / kFramesPerSecond);
            out.level[static_cast<std::size_t>(out.n)] =
                static_cast<float>(m2k::levelAfter(plan, static_cast<std::int64_t>(frames)));
            ++out.n;
        }
    };
    add(0);
    std::int64_t corners[m2k::kMaxCorners];
    const int n = m2k::corners(plan, corners);
    const bool stops = ! plan.silent() && plan.forcedStopTicks != m2k::kNoTick;
    for (int i = 0; i < n; ++i)
    {
        if (stops && i == n - 1 && i > 0) // the shutdown's tail: 10^(−5 t / 1059), drawn through eight points
            for (int k = 1; k < 8; ++k)
                add(static_cast<double>(corners[i - 1]) + static_cast<double>(corners[i] - corners[i - 1]) * k / 8.0);
        add(static_cast<double>(corners[i]));
    }
    out.waits = ! plan.silent() && ! stops;
    const std::int64_t end = m2k::sampleEndFrames(plan);
    if (end < 0 || plan.silent())
        return;
    const float endS = static_cast<float>(static_cast<double>(end) / kFramesPerSecond); // where the sound stops
    int keep = 0;
    while (keep < out.n && out.s[static_cast<std::size_t>(keep)] <= endS)
        ++keep;
    if (keep == out.n)
        return;
    const float level = static_cast<float>(m2k::levelAfter(plan, end));
    out.n = std::min(keep, EnvelopeTrace::kMax - 2);
    out.s[static_cast<std::size_t>(out.n)] = endS;
    out.level[static_cast<std::size_t>(out.n++)] = level;
    out.s[static_cast<std::size_t>(out.n)] = endS;
    out.level[static_cast<std::size_t>(out.n++)] = 0.0f;
}
} // namespace gui::screens::amp2000
