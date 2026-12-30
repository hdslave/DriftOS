#include "engine/mix/Mixer.h"
#include "engine/mix/Xfader.h"

#include "engine/ExchangeBits.h"

#include <algorithm>

#include "base/simd/F32x4.h"
#include "base/simd/Stream.h"
#include "dsp/BlockOps.h"
#include "dsp/GainLaw.h"

#include <bit>
#include <cmath>
#include <cstring>
#include <utility>

namespace engine::mix
{
namespace
{
constexpr int kN = kBlockFrames;
constexpr int kReturnRouteFadeFrames = static_cast<int>(base::kEngineRate / 100); // 10 ms

int roundIndex(float v) noexcept
{
    if (! (v == v)) // NaN
        return 0;
    return static_cast<int>(v < 0.0f ? v - 0.5f : v + 0.5f);
}

int clampi(int v, int lo, int hi) noexcept { return v < lo ? lo : (v > hi ? hi : v); }

// Linear balance (track_mix.pan_gains, F097): 0 dB in the centre, no cross-feed.
void panGains(int p, float& l, float& r) noexcept
{
    l = r = 1.0f;
    if (p < 0)
        r = static_cast<float>(p + 64) * 0.015625f;
    else if (p > 0)
        l = static_cast<float>(64 - p) * 0.015625f;
}

float faderGain(int index) noexcept { return dsp::GainLaw::gain(index); }
float sendGain(int index) noexcept { return dsp::GainLaw::gain(index) * 0.5f; } // 127 → 1.0, 100 → 0.5

StripParams sanitise(StripParams p) noexcept
{
    p.volume = static_cast<std::uint8_t>(p.volume > 127 ? 127 : p.volume);
    p.send = static_cast<std::uint8_t>(p.send > 127 ? 127 : p.send);
    p.pan = static_cast<std::int8_t>(clampi(p.pan, -64, 64));
    p.sendChannel = static_cast<std::uint8_t>(p.sendChannel > 1 ? 1 : p.sendChannel);
    return p;
}

// dst = src × ramp (in place when dst == src); skips the multiply when the ramp is idle at exactly 1.
void applyGain(GainRamp& g, float* gainBuf, float* dstL, float* dstR, const float* srcL, const float* srcR) noexcept
{
    if (g.idle())
    {
        const float v = g.current();
        if (v == 1.0f)
        {
            if (dstL != srcL)
            {
                std::memcpy(dstL, srcL, sizeof(float) * kN);
                std::memcpy(dstR, srcR, sizeof(float) * kN);
            }
            return;
        }
        dsp::scale(dstL, srcL, v, kN);
        dsp::scale(dstR, srcR, v, kN);
        return;
    }
    g.fill(gainBuf, kN);
    if (dstL != srcL)
    {
        std::memcpy(dstL, srcL, sizeof(float) * kN);
        std::memcpy(dstR, srcR, sizeof(float) * kN);
    }
    dsp::multiply(dstL, gainBuf, kN);
    dsp::multiply(dstR, gainBuf, kN);
}

// A settled unity fader taps the panned signal in either send position.
// Keep the pan multiply even at centre to flush subnormals just like stripTrack.
APP_NOINLINE void tapPanned(StereoBlock& tap, StereoBlock& in, float panL, float panR, float gain) noexcept
{
    using base::simd::F32x4;
    static_assert(kN % 4 == 0);
    for (int i = 0; i < kN; i += 4)
    {
        const auto l = F32x4::load(in.l + i) * panL;
        const auto r = F32x4::load(in.r + i) * panR;
        l.store(in.l + i);
        r.store(in.r + i);
        (l * gain).store(tap.l + i);
        (r * gain).store(tap.r + i);
    }
}

void storeMeter(MeterBlock& m, int index, const kernels::StereoMeter& v) noexcept
{
    m.peak[index][0] = v.peakL;
    m.peak[index][1] = v.peakR;
    m.sumSq[index][0] = v.sumL;
    m.sumSq[index][1] = v.sumR;
    if (v.peakL >= 1.0f || v.peakR >= 1.0f)
        m.clip |= 1u << index;
}
} // namespace

// ---- SoftLimiter ----

SoftLimiter::SoftLimiter() noexcept
{
    const double t = std::pow(10.0, -3.0 / 20.0);
    const double c = std::pow(10.0, -0.3 / 20.0);
    threshold_ = static_cast<float>(t);
    ceiling_ = static_cast<float>(c);
    if (static_cast<double>(ceiling_) > c)
        ceiling_ = std::nextafter(ceiling_, 0.0f); // the ceiling is never above −0.3 dBFS
    const double d = c - static_cast<double>(threshold_);
    scale_ = static_cast<float>(kTable / static_cast<double>(kRange) / d);
    for (int k = 0; k <= kTable; ++k)
    {
        const double u = k * static_cast<double>(kRange) / kTable;
        const float y = static_cast<float>(static_cast<double>(threshold_) + d * std::tanh(u));
        table_[k] = y < ceiling_ ? y : ceiling_;
    }
}

float SoftLimiter::shape(float x) const noexcept
{
    const float a = x < 0.0f ? -x : x;
    if (! (a > threshold_))
        return x;
    float u = (a - threshold_) * scale_;
    u = u < static_cast<float>(kTable) ? u : static_cast<float>(kTable);
    int i = static_cast<int>(u);
    i = i < kTable - 1 ? i : kTable - 1;
    const float f = u - static_cast<float>(i);
    const float t0 = table_[i], t1 = table_[i + 1];
    float y = t0 + f * (t1 - t0);
    y = y < ceiling_ ? y : ceiling_;
    return x < 0.0f ? -y : y;
}

void SoftLimiter::processChannel(float* x, int n) const noexcept
{
    if (dsp::peakAbs(x, n) <= threshold_)
        return; // transparent below −3 dBFS: nothing to do (the usual block)
    for (int i = 0; i < n; ++i)
        x[i] = shape(x[i]);
}

void SoftLimiter::process(float* l, float* r, int n) noexcept
{
    processChannel(l, n);
    processChannel(r, n);
}

float outputTrimGain(int index) noexcept
{
    // The 1.60 curve, measured from outside on the stock PHONES (tristantinus's SP-16 APP notes: the emulator at
    // 20 / 256 / 512 / 768 / 1023, the unit a hair above the end stop); linear in dB between the points.
    struct Knot
    {
        int index;
        double db;
    };
    static constexpr std::array<Knot, 6> kKnots {
        {{1, -44.0}, {20, -40.7}, {256, -24.5}, {512, -14.2}, {768, -6.7}, {1023, 0.0}}};
    static const std::array<float, 1024> table = [] {
        std::array<float, 1024> t {};
        std::size_t k = 1;
        for (int i = 1; i < 1024; ++i)
        {
            while (kKnots[k].index < i)
                ++k;
            const Knot a = kKnots[k - 1], b = kKnots[k];
            const double db = a.db + (b.db - a.db) * (i - a.index) / (b.index - a.index);
            t[static_cast<std::size_t>(i)] = static_cast<float>(std::pow(10.0, db / 20.0));
        }
        return t;
    }();
    return table[static_cast<std::size_t>(clampi(index, 0, 1023))];
}

// ---- Mixer ----

Mixer::Mixer() noexcept
{
    (void) dsp::GainLaw::gain(0); // build the lazy tables here (message thread), never first on the audio thread
    (void) outputTrimGain(0);
    for (int t = 0; t < kTracks; ++t)
        retarget(t, 0);
    updateGates(0);
    mainGain_.fill(1.0f); // every track in the main bus
    prepare(44100.0, kN);
}

void Mixer::prepare(double, int, MeterDetail meters)
{
    sumSquares_ = meters == MeterDetail::Full;
    // Every ramp lands on its target: the mixer starts settled at its parameters (our choice: no start-up ramps —
    // the research model's smoothers start at 1.0 and its mute fades in over the first 128 samples).
    for (int t = 0; t < kTracks; ++t)
    {
        const auto ti = static_cast<std::size_t>(t);
        for (auto& r : rt_[ti].ramps)
            r.reset(r.target());
        rt_[ti].mute.reset(((audible_ >> t) & 1u) == 0);
        mainGain_[ti] = ((mainExcluded_ >> t) & 1u) != 0 ? 0.0f : 1.0f;
    }
    busyRamps_ = 0;
    hardCut_ = 0;
    silentTracks_ = false;
    returnRoute_.reset(static_cast<float>(global(GlobalParam::SendIntoMaster)));
    returnRamp_.reset(faderGain(global(GlobalParam::SendReturnVolume)));
    masterRamp_.reset(faderGain(global(GlobalParam::MasterVolume)));
    trimRamp_.reset(outputTrimGain(global(GlobalParam::OutputTrim)));
    return_.clear();
    returnActive_ = false;
    meters_ = {};
}

const StripParams& Mixer::strip(int scene, int track) const noexcept
{
    return params_[static_cast<std::size_t>(clampi(scene, 0, kScenes - 1))]
                  [static_cast<std::size_t>(clampi(track, 0, kTracks - 1))];
}

StripParams Mixer::effective(int track) const noexcept
{
    StripParams p = params_[static_cast<std::size_t>(scene_)][static_cast<std::size_t>(track)];
    const LockState& l = locks_[static_cast<std::size_t>(track)];
    if (l.mask & 1u)
        p.volume = static_cast<std::uint8_t>(clampi(roundIndex(l.volume), 0, 127));
    if (l.mask & 2u)
        p.pan = static_cast<std::int8_t>(clampi(roundIndex(l.pan), -64, 64));
    if (l.mask & 4u)
        p.send = static_cast<std::uint8_t>(clampi(roundIndex(l.send), 0, 127));
    if (l.mask & 8u)
        p.mute = l.mute;
    // Modulation on top of the stored or locked value: an override replaces it, the offsets add, one clamp.
    const auto ti = static_cast<std::size_t>(track);
    const auto& m = mod_[ti];
    const auto& o = override_[ti];
    const std::uint8_t ov = overridden_[ti];
    const auto modded = [&](int w, int base, int lo, int hi) noexcept {
        const auto wi = static_cast<std::size_t>(w);
        if ((ov >> w) & 1u)
        {
            const float weight = overrideWeight_[ti][wi];
            const float baseValue = static_cast<float>(base);
            const float value = weight == 1.0f ? o[wi] : baseValue + (o[wi] - baseValue) * weight;
            return clampi(roundIndex(value + m[wi]), lo, hi);
        }
        return m[wi] != 0.0f ? clampi(base + roundIndex(m[wi]), lo, hi) : base;
    };
    p.volume = static_cast<std::uint8_t>(modded(0, p.volume, 0, 127));
    p.pan = static_cast<std::int8_t>(modded(1, p.pan, -64, 64));
    p.send = static_cast<std::uint8_t>(modded(2, p.send, 0, 127));
    return p;
}

void Mixer::setModulation(int track, StripMod which, float offset, bool hasOverride, float override,
                          float weight) noexcept
{
    const auto w = static_cast<std::size_t>(which);
    if (track < 0 || track >= kTracks || w >= 3)
        return;
    const auto ti = static_cast<std::size_t>(track);
    const auto bit = static_cast<std::uint8_t>(1u << w);
    const bool had = (overridden_[ti] & bit) != 0;
    float& m = mod_[ti][w];
    float& o = override_[ti][w];
    auto& blend = overrideWeight_[ti][w];
    if (m == offset && had == hasOverride && (! hasOverride || (o == override && blend == weight)))
        return;
    m = offset;
    o = hasOverride ? override : 0.0f;
    blend = hasOverride ? weight : 0.0f;
    overridden_[ti] = static_cast<std::uint8_t>(hasOverride ? overridden_[ti] | bit : overridden_[ti] & ~bit);
    retarget(track, 0);
}

void Mixer::retarget(int track, int frame) noexcept
{
    const StripParams p = effective(track);
    levels_[static_cast<std::size_t>(track)] = {p.volume, p.send, p.pan};
    levelsChanged_ = true; // a stored level may have moved under an unchanged lock
    float gl = 1.0f, gr = 1.0f;
    panGains(p.pan, gl, gr);
    auto& r = rt_[static_cast<std::size_t>(track)].ramps;
    r[kernels::PanL].setTarget(gl, frame);
    r[kernels::PanR].setTarget(gr, frame);
    r[kernels::Send].setTarget(sendGain(p.send), frame);
    r[kernels::Fader].setTarget(faderGain(p.volume), frame);
    for (const auto& lane : r)
        if (! lane.idle())
            busyRamps_ |= 1u << track;
}

void Mixer::updateGates(int frame) noexcept
{
    // MIX-003 / SCN-012 (OQ-11): a track feeds the buses only if it is muted at neither the track nor the pattern level
    // and, when any solo is set at either level, it is soloed at either level. Changes go through the mute ramp.
    std::uint16_t mute = patternMute_, solo = patternSolo_, baseMute = patternMute_, lockMute = 0, steps = 0;
    for (int t = 0; t < kTracks; ++t)
    {
        // Only a mute lock can override a gate. Leave gain, pan and send modulation to retarget().
        const auto& own = params_[static_cast<std::size_t>(scene_)][static_cast<std::size_t>(t)];
        const auto& lock = locks_[static_cast<std::size_t>(t)];
        const bool gateMute = (lock.mask & 8u) != 0 ? lock.mute : own.mute;
        mute = static_cast<std::uint16_t>(mute | (gateMute ? 1u << t : 0u));
        solo = static_cast<std::uint16_t>(solo | (own.solo ? 1u << t : 0u));
        baseMute = static_cast<std::uint16_t>(baseMute | (own.mute ? 1u << t : 0u));
        steps = static_cast<std::uint16_t>(steps | (own.stopSteps ? 1u << t : 0u));
        if (gateMute && ! own.mute)
            lockMute = static_cast<std::uint16_t>(lockMute | 1u << t); // a step's MUTE lock (it silences its step)
    }
    const std::uint16_t soloMask = solo != 0 ? solo : 0xFFFFu;
    // A track whose MUTE MODE is STOP STEPS keeps sounding when muted / unsoloed (its ringing notes, live hits) and the
    // router skips its sequencer steps instead (the track's own and the pattern's mutes, solo — not a step's MUTE lock,
    // which still silences its own step). The other tracks (STOP SOUND) are gated here.
    stepAllowed_ = static_cast<std::uint16_t>(~patternMute_ & soloMask);
    stepMuted_ = static_cast<std::uint16_t>(steps & ~(~baseMute & soloMask));
    const auto audible = static_cast<std::uint16_t>((~mute & soloMask & ~steps) | (~lockMute & steps));
    std::uint32_t changed = static_cast<std::uint16_t>(audible ^ audible_);
    for (std::uint32_t t = 0; changed != 0; ++t, changed >>= 1)
        if (changed & 1u)
            rt_[t].mute.set(((audible >> t) & 1u) == 0, frame);
    audible_ = audible;
}

void Mixer::setStrip(int scene, int track, const StripParams& p, int frame) noexcept
{
    if (scene < 0 || scene >= kScenes || track < 0 || track >= kTracks)
        return;
    auto& stored = params_[static_cast<std::size_t>(scene)][static_cast<std::size_t>(track)];
    const auto next = sanitise(p);
    if (scene != scene_)
    {
        stored = next;
        return;
    }
    const auto previous = stored;
    stored = next;
    // A fader move only changes this strip's ramps. Mute, solo and mute mode affect the whole mix.
    if (previous.volume != stored.volume || previous.pan != stored.pan || previous.send != stored.send)
        retarget(track, frame);
    if (previous.mute != stored.mute || previous.solo != stored.solo || previous.stopSteps != stored.stopSteps)
        updateGates(frame);
}

void Mixer::setGlobal(GlobalParam p, float value, int frame) noexcept
{
    const auto i = static_cast<std::size_t>(p);
    if (i >= globals_.size())
        return;
    const int v = roundIndex(value);
    switch (p)
    {
        case GlobalParam::MasterVolume:
            projectMasterVolume_ = clampi(v, 0, 127);
            retargetMaster(frame);
            break;
        case GlobalParam::SendReturnVolume:
            globals_[i] = clampi(v, 0, 127);
            returnRamp_.setTarget(faderGain(globals_[i]), frame);
            break;
        case GlobalParam::HeadphoneVolume: globals_[i] = clampi(v, 0, 127); break;
        case GlobalParam::SoftLimiter:
        case GlobalParam::MasterLimiter: globals_[i] = value >= 0.5f ? 1 : 0; break;
        case GlobalParam::SendIntoMaster:
            globals_[i] = value >= 0.5f ? 1 : 0;
            returnRoute_.setTarget<kReturnRouteFadeFrames>(static_cast<float>(globals_[i]), frame);
            break;
        case GlobalParam::OutputTrim:
            globals_[i] = clampi(v, 0, 1023);
            trimRamp_.setTarget(outputTrimGain(globals_[i]), frame);
            break;
    }
}

void Mixer::retargetMaster(int frame) noexcept
{
    const int volume = masterVolumePerScene_
                           ? sceneMasterVolume_[static_cast<std::size_t>(scene_)].value_or(projectMasterVolume_)
                           : projectMasterVolume_;
    globals_[static_cast<std::size_t>(GlobalParam::MasterVolume)] = volume;
    masterRamp_.setTarget(faderGain(volume), frame);
}

void Mixer::setSceneMasterVolume(int scene, int value) noexcept
{
    if (scene < 0 || scene >= kScenes)
        return;
    sceneMasterVolume_[static_cast<std::size_t>(scene)] =
        value < 0 ? std::nullopt : std::optional {clampi(value, 0, 127)};
    if (masterVolumePerScene_ && scene == scene_)
        retargetMaster(0);
}

void Mixer::setMasterVolumePerScene(bool enabled) noexcept
{
    masterVolumePerScene_ = enabled;
    retargetMaster(0);
}

void Mixer::exchangeTracks(int scene, int a, int b, bool live) noexcept
{
    if (scene < 0 || scene >= kScenes || a < 0 || a >= kTracks || b < 0 || b >= kTracks || a == b)
        return;
    const auto i = static_cast<std::size_t>(a), j = static_cast<std::size_t>(b);
    std::swap(params_[static_cast<std::size_t>(scene)][i], params_[static_cast<std::size_t>(scene)][j]);
    levelsChanged_ = true;
    if (! live)
        return;
    std::swap(locks_[i], locks_[j]);
    std::swap(levels_[i], levels_[j]);
    std::swap(mod_[i], mod_[j]);
    std::swap(override_[i], override_[j]);
    std::swap(overrideWeight_[i], overrideWeight_[j]);
    std::swap(rt_[i], rt_[j]);
    std::swap(sendTap_[i], sendTap_[j]);
    std::swap(overridden_[i], overridden_[j]);
    busyRamps_ = exchangeBits(busyRamps_, a, b);
    audible_ = exchangeBits(audible_, a, b);
    patternMute_ = exchangeBits(patternMute_, a, b); // the new image's masks (the switcher sends them as they are)
    patternSolo_ = exchangeBits(patternSolo_, a, b);
    hardCut_ = exchangeBits(hardCut_, a, b);
    stepAllowed_ = exchangeBits(stepAllowed_, a, b);
    stepMuted_ = exchangeBits(stepMuted_, a, b);
    stripOut_ = exchangeBits(stripOut_, a, b);
}

bool Mixer::stepAudible(int track, int muteLock) const noexcept
{
    if (track < 0 || track >= kTracks || !(stepAllowed_ & (1u << track)) || stepsMuted(track))
        return false;
    const auto& lock = locks_[static_cast<std::size_t>(track)];
    if (muteLock >= 0)
        return muteLock == 0;
    return (lock.hold & 8u) ? ! lock.mute : ! strip(scene_, track).mute;
}

void Mixer::setPatternMuteSolo(std::uint16_t mute, std::uint16_t solo, int frame) noexcept
{
    patternMute_ = mute;
    patternSolo_ = solo;
    updateGates(frame);
}

void Mixer::setScene(int scene, int frame) noexcept
{
    if (scene < 0 || scene >= kScenes || scene == scene_)
        return;
    scene_ = scene;
    if (masterVolumePerScene_)
        retargetMaster(frame);
    for (int t = 0; t < kTracks; ++t)
        retarget(t, frame);
    updateGates(frame);
}

void Mixer::applyLockValues(int track, std::uint8_t mask, std::uint8_t hold, const float* values, int frame) noexcept
{
    if (releaseAt_ >= 0 && frame >= releaseAt_)
        flushRelease(); // the switch comes first
    LockState& l = locks_[static_cast<std::size_t>(track)];
    for (int k = 0; k < 4; ++k)
    {
        const auto bit = static_cast<std::uint8_t>(1u << k);
        if (mask & bit)
        {
            switch (k)
            {
                case 0: l.volume = values[0]; break;
                case 1: l.pan = values[1]; break;
                case 2: l.send = values[2]; break;
                default: l.mute = values[3] >= 0.5f; break;
            }
            l.mask = static_cast<std::uint8_t>(l.mask | bit);
            l.hold = static_cast<std::uint8_t>((l.hold & ~bit) | (hold & bit));
        }
        else if ((l.hold & bit) == 0)
            l.mask = static_cast<std::uint8_t>(l.mask & ~bit); // Revert: back to the strip's own value
    }
    retarget(track, frame);
    updateGates(frame);
}

void Mixer::flushRelease() noexcept
{
    if (releaseAt_ < 0)
        return;
    const int frame = releaseAt_;
    releaseAt_ = -1;
    releaseHolds(frame);
}

void Mixer::releaseHolds(int frame) noexcept
{
    bool any = false;
    for (int t = 0; t < kTracks; ++t)
    {
        LockState& l = locks_[static_cast<std::size_t>(t)];
        if (l.hold == 0)
            continue;
        l.mask = static_cast<std::uint8_t>(l.mask & ~l.hold);
        l.hold = 0;
        retarget(t, frame);
        any = true;
    }
    if (any)
        updateGates(frame);
}

void Mixer::hardMute(int track) noexcept
{
    if (track < 0 || track >= kTracks)
        return;
    rt_[static_cast<std::size_t>(track)].mute.cut();
    hardCut_ = static_cast<std::uint16_t>(hardCut_ | 1u << track);
}

namespace
{
APP_NOINLINE bool finishLanes(std::array<GainRamp, kernels::kLanes>& ramps, const float* acc) noexcept
{
    int remaining = 0;
    for (auto& ramp : ramps)
        remaining |= ramp.finishBlock(*acc++, kN);
    return remaining == 0;
}
} // namespace

void Mixer::beginTracks(BlockBuffers& b) noexcept
{
    b.mainBus.clear();
    silentTracks_ = false;
    if (xyTracks_ != 0)
        xyBus_.clear();
    sendUsed_ = false; // the send bus is cleared by its first tap (or by processSend): most blocks have no send
    stripOut_ = 0;
    std::memset(&meters_, 0, sizeof meters_);
}

bool Mixer::finishSilentTracks() noexcept
{
    if (busyRamps_ != 0 || hardCut_ != 0)
        return false;
    for (const auto& tr : rt_)
        if (! tr.mute.settled())
            return false;
    silentTracks_ = true;
    // beginTracks cleared the buses, meters and valid strips. Only the direct routing can still change.
    for (std::size_t i = 0; i < mainGain_.size(); ++i)
        mainGain_[i] = ((mainExcluded_ >> i) & 1u) != 0 ? 0.0f : 1.0f;
    return true;
}

void Mixer::stripTrack(int t, BlockBuffers& b, const Hooks& h, bool active) noexcept
{
    StripPass pass;
    if (! beginStrip(t, b, h, active, pass))
        return;
    if (h.xfader != nullptr)
    {
        auto& blk = b.track[static_cast<std::size_t>(t & (kTracks - 1))];
        h.xfader->process(t, blk.l, blk.r);
    }
    // The guard already supplied the final peaks on an open, unmodulated unity strip.
    // Process the crossfader above even in bypass so its per-track bookkeeping stays current.
    if (pass.metered)
    {
        const auto ti = static_cast<std::size_t>(t & (kTracks - 1));
        rt_[ti].result.out = true;
        if (b.trackFeed.captures(t)) // unity: the block as it is
        {
            const auto& blk = b.track[ti];
            auto& feed = b.trackFeed.write(t);
            std::memcpy(feed.l, blk.l, sizeof feed.l);
            std::memcpy(feed.r, blk.r, sizeof feed.r);
        }
        return;
    }
    endStrip(t, b, pass);
}

bool Mixer::beginStrip(int t, BlockBuffers& b, const Hooks& h, bool active, StripPass& pass) noexcept
{
    const auto ti = static_cast<std::size_t>(t & (kTracks - 1));
    auto& tr = rt_[ti];
    auto& res = tr.result;
    // endTracks only reads the meter on output strips. Each of those writes all four values.
    res.out = res.send = res.rampsIdle = false;
    auto& blk = b.track[ti];
    auto& r = tr.ramps;
    float* muteGain = muteGain_[ti];
    const bool busy = ((busyRamps_ >> ti) & 1u) != 0;
    const MuteRamp::Kind mk = tr.mute.fill(active ? muteGain : nullptr, kN);
    pass.busy = busy;
    pass.mute = mk;

    kernels::Ramp4& lanes = pass.lanes;
    if (busy)
        for (int k = 0; k < kernels::kLanes; ++k)
        {
            const auto& g = r[static_cast<std::size_t>(k)];
            lanes.cur[k] = g.current();
            lanes.step[k] = g.step();
            lanes.target[k] = g.target();
            lanes.start[k] = g.startIn(kN);
            lanes.end[k] = g.endIn(kN);
        }

    if (! active || mk == MuteRamp::Kind::Closed)
    {
        if (active && (b.cueCapture & (1u << ti)) != 0)
        {
            auto& tap = b.cueTap[ti];
            if ((hardCut_ & (1u << ti)) != 0)
                tap.clear();
            else
            {
                tap = blk;
                kernels::clearNonFinite(tap.l, tap.r);
            }
        }
        // Silent or fully muted: nothing reaches the buses, the ramps advance exactly as if they had run.
        if (busy)
        {
            alignas(16) float acc[kernels::kLanes];
            kernels::rampAdvance(lanes, acc, kN);
            res.rampsIdle = finishLanes(r, acc);
        }
        return false;
    }
    // Capture the dry block after the existing finite check, before inserts, crossfader, mute and fader.
    const bool insert = h.insert[ti] != nullptr;
    // Only the unity path keeps the guard's peaks. The other strips meter after applying their gains.
    pass.metered = ! sumSquares_ && ! busy && mk == MuteRamp::Kind::Open &&
                   r[kernels::Send].current() == 0.0f &&
                   r[kernels::PanL].current() == 1.0f && r[kernels::PanR].current() == 1.0f &&
                   r[kernels::Fader].current() == 1.0f &&
                   (h.xfader == nullptr || h.xfader->bypassed(ti));
    guardTrack(t, blk.l, blk.r, ! insert && pass.metered ? &res.meter : nullptr);
    if ((b.cueCapture & (1u << ti)) != 0)
        b.cueTap[ti] = blk;
    if (insert)
    {
        h.insert[ti]->process(blk.l, blk.r);
        guardTrack(t, blk.l, blk.r, pass.metered ? &res.meter : nullptr);
    }
    return true;
}

namespace
{
// What the plug-ins that listen to a track get of it: the strip up to its fader, as its send taps it, whatever the send
// level is. `gains` as kernels::StripArgs::gains.
APP_NOINLINE void feedStrip(base::TrackFeed::Block& out, const StereoBlock& in, const float* gains, bool ramps,
                            const float* mute) noexcept
{
    using base::simd::F32x4;
    const float* panL = gains + kernels::PanL * (ramps ? kN : 1);
    const float* panR = gains + kernels::PanR * (ramps ? kN : 1);
    const auto open = F32x4::splat(1.0f);
    const auto steadyL = F32x4::splat(*panL), steadyR = F32x4::splat(*panR);
    for (int i = 0; i < kN; i += 4)
    {
        const auto m = mute != nullptr ? F32x4::load(mute + i) : open;
        (F32x4::load(in.l + i) * (ramps ? F32x4::load(panL + i) : steadyL) * m).store(out.l + i);
        (F32x4::load(in.r + i) * (ramps ? F32x4::load(panR + i) : steadyR) * m).store(out.r + i);
    }
}
} // namespace

void Mixer::endStrip(int t, BlockBuffers& b, const StripPass& pass) noexcept
{
    const auto ti = static_cast<std::size_t>(t & (kTracks - 1));
    auto& tr = rt_[ti];
    auto& res = tr.result;
    auto& blk = b.track[ti];
    auto& r = tr.ramps;
    float* muteGain = muteGain_[ti];
    const bool busy = pass.busy;
    const MuteRamp::Kind mk = pass.mute;
    const kernels::Ramp4& lanes = pass.lanes;

    kernels::StripArgs a;
    a.sumSquares = sumSquares_;
    a.l = blk.l;
    a.r = blk.r; // the main bus is summed by endTracks (track order)
    a.mute = mk == MuteRamp::Kind::Buffer ? muteGain : nullptr;
    alignas(16) float constant[kernels::kLanes];
    const auto& sendLane = r[kernels::Send];
    const bool sendOn = sendLane.current() != 0.0f || sendLane.target() != 0.0f;
    if (sendOn)
    {
        auto& tap = sendTap_[ti];
        a.sendL = tap.l;
        a.sendR = tap.r;
        a.sendPostFader = params_[static_cast<std::size_t>(scene_)][ti].sendPostFader;
        res.send = true;
    }
    if (busy)
    {
        // One strip consumes its gains before returning. Each worker reuses its own stack space.
        alignas(16) float gains[kernels::kLanes * kN], acc[kernels::kLanes];
        kernels::rampFill(lanes, gains, acc, kN);
        res.rampsIdle = finishLanes(r, acc);
        a.gains = gains;
        a.rampGains = true;
        if (b.trackFeed.captures(t))
            feedStrip(b.trackFeed.write(t), blk, gains, true, a.mute);
        res.meter = kernels::stripTrack(a, kN);
    }
    else
    {
        for (int k = 0; k < kernels::kLanes; ++k)
            constant[k] = r[static_cast<std::size_t>(k)].current();
        a.gains = constant;
        if (b.trackFeed.captures(t))
            feedStrip(b.trackFeed.write(t), blk, constant, false, a.mute);
        if (a.mute == nullptr && constant[kernels::Fader] == 1.0f &&
            (sendOn || (constant[kernels::PanL] == 1.0f && constant[kernels::PanR] == 1.0f)))
        {
            if (! pass.metered)
            {
                if (sendOn)
                    tapPanned(sendTap_[ti], blk, constant[kernels::PanL], constant[kernels::PanR],
                              constant[kernels::Send]);
                res.meter = kernels::meter(blk.l, blk.r, kN, sumSquares_);
            }
        }
        else
            res.meter = kernels::stripTrack(a, kN);
    }
    res.out = true;
}

namespace
{
// Sum consecutive strips routed to the same bus. Both channels share the loop, but each sample still sees
// the original left-to-right additions, including the first addition to the cleared bus.
APP_NOINLINE void addStrips(StereoBlock& dst, const StereoBlock* src, int count) noexcept
{
    using base::simd::F32x4;
    static_assert(kN % 8 == 0);
    if (count == 1)
    {
        dsp::add(dst.l, src->l, kN);
        dsp::add(dst.r, src->r, kN);
        return;
    }
    for (int i = 0; i < kN; i += 8)
    {
        auto l0 = F32x4::load(dst.l + i), l1 = F32x4::load(dst.l + i + 4);
        auto r0 = F32x4::load(dst.r + i), r1 = F32x4::load(dst.r + i + 4);
#if APP_SIMD_NEON && ! APP_SIMD_NEON_64
        const float *left = src->l + i, *right = src->r + i;
        // Fold the stride to the next strip into each ARMv7 load. GCC otherwise computes each address apart.
        const auto loadStrip = [](const float*& p) {
            base::simd::F32x8 x;
            __asm__("vld1.32 %h0, [%1], %2" : "=w"(x.v), "+r"(p)
                    : "r"(sizeof(StereoBlock)), "m"(*reinterpret_cast<const float (*)[8]>(p)));
            return x;
        };
#endif
        for (int n = 0; n < count; ++n)
        {
#if APP_SIMD_NEON && ! APP_SIMD_NEON_64
            const auto l = loadStrip(left), r = loadStrip(right);
#else
            const float *left = src[n].l + i, *right = src[n].r + i;
            const auto l = base::simd::loadNext(left), r = base::simd::loadNext(right);
#endif
            l0 = l0 + l.lo();
            l1 = l1 + l.hi();
            r0 = r0 + r.lo();
            r1 = r1 + r.hi();
        }
        l0.store(dst.l + i);
        l1.store(dst.l + i + 4);
        r0.store(dst.r + i);
        r1.store(dst.r + i + 4);
    }
}
} // namespace

void Mixer::endTracks(BlockBuffers& b) noexcept
{
    int summed = 0;
    std::uint32_t sends = 0;
    for (int t = 0; t < kTracks; ++t)
    {
        const auto ti = static_cast<std::size_t>(t);
        const TrackResult& res = rt_[ti].result;
        if (res.rampsIdle)
            busyRamps_ &= ~(1u << t);
        if (! res.out) // silent: its main-bus share settles at once
        {
            mainGain_[ti] = ((mainExcluded_ >> t) & 1u) != 0 ? 0.0f : 1.0f;
            continue;
        }
        const auto& blk = b.track[ti];
        auto& bus = (xyTracks_ & (1u << t)) != 0 ? xyBus_ : b.mainBus;
        const float target = ((mainExcluded_ >> t) & 1u) != 0 ? 0.0f : 1.0f;
        float& g = mainGain_[ti];
        if (g == target)
        {
            // Strips summed with an earlier one still run their own sends and meters below.
            if (target != 0.0f && t >= summed)
            {
                const auto onBus = ((xyTracks_ >> t) & 1u) != 0 ? xyTracks_ : ~xyTracks_;
                const auto joins = [&](int i) {
                    const auto n = static_cast<std::size_t>(i);
                    return ((onBus & ~mainExcluded_) >> i & 1u) != 0 && rt_[n].result.out && mainGain_[n] == 1.0f;
                };
                summed = t + 1;
                while (summed < kTracks && joins(summed))
                    ++summed;
                addStrips(bus, &blk, summed - t);
            }
        }
        else // to or from a direct output: a linear ramp of kMainFadeFrames
        {
            constexpr float step = 1.0f / static_cast<float>(kMainFadeFrames);
            for (int i = 0; i < kN; ++i)
            {
                g = target > g ? std::min(target, g + step) : std::max(target, g - step);
                mainRamp_[i] = g;
            }
            for (int i = 0; i < kN; ++i)
            {
                bus.l[i] += blk.l[i] * mainRamp_[i];
                bus.r[i] += blk.r[i] * mainRamp_[i];
            }
        }
        if (res.send)
            sends |= 1u << t;
        storeMeter(meters_, t, res.meter);
        stripOut_ = static_cast<std::uint16_t>(stripOut_ | 1u << t); // the assign feed is valid
    }
    // Each run of taps is independent of main, direct and XY routing. Never read a gap's stale data.
    if (sends != 0)
    {
        static_assert(kTracks < 32); // The last run can shift the mask by kTracks.
        sendUsed_ = true;
        b.sendBus.clear();
        while (sends != 0)
        {
            const int t = std::countr_zero(sends);
            const int count = std::countr_one(sends >> t);
            addStrips(b.sendBus, &sendTap_[static_cast<std::size_t>(t)], count);
            sends &= ~0u << (t + count);
        }
    }
    // A hard-muted track that is still audible fades back in from the next block.
    for (std::uint32_t cut = hardCut_, t = 0; cut != 0; ++t, cut >>= 1)
        if ((cut & 1u) != 0 && ((audible_ >> t) & 1u) != 0)
            rt_[t].mute.set(false, 0);
    hardCut_ = 0;
}

namespace
{
void processBusFx(BusInsert& effect, StereoBlock& block, std::uint64_t& invalid) noexcept
{
    effect.process(block.l, block.r);
    if (const unsigned repaired = kernels::clearNonFinite(block.l, block.r))
        invalid += repaired;
}
} // namespace

void Mixer::processSend(BlockBuffers& b, const Hooks& h) noexcept
{
    if (h.sendFx == nullptr)
    {
        // Send FX Off: the return is silence (audio-engine.md "Buses"; there is no dry path around the send FX).
        returnRamp_.fill(nullptr, kN);
        returnActive_ = false;
        b.sendActive = false;
        return;
    }
    if (! sendUsed_)
        b.sendBus.clear();
    sendUsed_ = true;
    processBusFx(*h.sendFx, b.sendBus, invalidSend_);
    applyGain(returnRamp_, busGain_, return_.l, return_.r, b.sendBus.l, b.sendBus.r);
    returnActive_ = true;
    b.sendActive = true;
    storeMeter(meters_, kMeterSend, kernels::meter(return_.l, return_.r, kN, sumSquares_));
}

void Mixer::processMaster(BlockBuffers& b, const Hooks& h) noexcept
{
    // No return, monitor, click, preview, FX or gain changes: the cleared master meter already matches.
    if (silentTracks_ && ! returnActive_ && monitorL_ == nullptr && ! b.auxActive && ! b.masterAuxActive &&
        h.masterFx == nullptr && h.xyFx == nullptr && returnRoute_.idle() && masterRamp_.idle() && trimRamp_.idle())
    {
        b.master.clear();
        return;
    }
    silentTracks_ = false;
    if (xyTracks_ != 0)
    {
        if (h.xyFx != nullptr)
            processBusFx(*h.xyFx, xyBus_, invalidMaster_);
        dsp::add(b.mainBus.l, xyBus_.l, kN);
        dsp::add(b.mainBus.r, xyBus_.r, kN);
    }
    const StereoBlock* wet = returnActive_ ? &return_ : nullptr;
    auto& m = b.master;
    if (! returnRoute_.idle() && h.masterFx != nullptr && wet != nullptr)
    {
        // Split the return around one live master processor so delay lines and other FX tails keep advancing once.
        returnRoute_.fill(busGain_, kN);
        for (int i = 0; i < kN; ++i)
        {
            m.l[i] = b.mainBus.l[i] + wet->l[i] * busGain_[i];
            m.r[i] = b.mainBus.r[i] + wet->r[i] * busGain_[i];
        }
        processBusFx(*h.masterFx, m, invalidMaster_);
        for (int i = 0; i < kN; ++i)
        {
            m.l[i] += wet->l[i] * (1.0f - busGain_[i]);
            m.r[i] += wet->r[i] * (1.0f - busGain_[i]);
        }
    }
    else
    {
        if (! returnRoute_.idle())
            returnRoute_.fill(nullptr, kN);
        const bool serial = h.masterFx != nullptr && global(GlobalParam::SendIntoMaster) != 0;
        if (h.masterFx != nullptr && ! serial)
            processBusFx(*h.masterFx, b.mainBus, invalidMaster_);
        std::memcpy(&m, &b.mainBus, sizeof(StereoBlock));
        if (wet != nullptr)
        {
            dsp::add(m.l, wet->l, kN);
            dsp::add(m.r, wet->r, kN);
        }
        if (serial)
            processBusFx(*h.masterFx, m, invalidMaster_);
    }
    if (monitorL_ != nullptr && monitorR_ != nullptr) // + input monitor, before the master fader
    {
        dsp::add(m.l, monitorL_, kN);
        dsp::add(m.r, monitorR_, kN);
    }
    if (xyTracks_ == 0 && h.xyFx != nullptr) // XY FX (freesp16): the whole bus as it reaches the master fader
        h.xyFx->process(m.l, m.r);
    applyGain(masterRamp_, busGain_, m.l, m.r, m.l, m.r);
    if (b.auxActive) // post-master additions (preview, metronome)
    {
        dsp::add(m.l, b.aux.l, kN);
        dsp::add(m.r, b.aux.r, kN);
    }
    if (b.masterAuxActive) // the click with METRONOME MONITOR = MASTER
    {
        dsp::add(m.l, b.masterAux.l, kN);
        dsp::add(m.r, b.masterAux.r, kN);
    }
    if (! stockPlayback_ && globals_[static_cast<std::size_t>(GlobalParam::MasterLimiter)] != 0)
        limiter_.process(m.l, m.r, kN);
    storeMeter(meters_, kMeterMaster, kernels::meter(m.l, m.r, kN, sumSquares_));
    if (trimInMaster_) // MIX-060 output trim (main); otherwise the output stage trims every output
        applyGain(trimRamp_, busGain2_, m.l, m.r, m.l, m.r);
    else
        trimRamp_.fill(nullptr, kN); // keep the ramp's state (global() / a later setTrimInMaster(true))
}
} // namespace engine::mix
