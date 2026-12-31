// Freq Shifter — see FreqShifter.h.
#include "fx/effects/FreqShifter.h"

#include "dsp/kernels/delay_kernels.h"
#include "dsp/kernels/vec_math.h"
#include "dsp/kernels/dynamics_math.h"
#include "fx/EffectRegistryOrder.h"
#include "fx/FxShell.h"
#include "fx/effects/Effects.h"

#include <array>
#include <cmath>

namespace fx
{
namespace
{
constexpr int kN = base::kBlockFrames;
static_assert(kN % 4 == 0);
using F = base::simd::F32x4;
using dsp::delay::rintIdx;

// O. Niemitalo's 90° all-pass pair ("Hilbert transform", polyphase IIR, a ∈ (0, 1); each stage uses a²).
constexpr double kA[FreqShifter::kStages] = {0.6923878, 0.9360654322959, 0.9882295226860, 0.9987488452737};
constexpr double kB[FreqShifter::kStages] = {0.4021921162426, 0.8561710882420, 0.9722909545651, 0.9952884791278};

// The loop's block read, out of line with n unknown to it (as the Reverb calls it): with n = 64 propagated, GCC 13
// -O3 (32-bit ARM) misjudges the Ring's scalar tail loop and fails the build with -Waggressive-loop-optimizations.
// Clang has no noipa (and no such propagation): plain noinline there.
#if defined(__clang__)
[[gnu::noinline]]
#else
[[gnu::noipa]]
#endif
void readLoop(const dsp::reverb::Ring& ring, float a0, float da, float* out, int n) noexcept
{
    ring.readLerp<true>(a0, da, out, n);
}
} // namespace

// ---------------------------------------------------------------------------------------------------- laws

float FreqShifter::shiftHz(float v) noexcept
{
    const int i = rintIdx(-100, 101, v);
    const double a = static_cast<double>(i < 0 ? -i : i) / 100.0;
    const double hz = 2000.0 * a * a * a;
    return static_cast<float>(i < 0 ? -hz : hz);
}
float FreqShifter::delayMs(float v) noexcept
{
    return dsp::dynamics::scaledPowF(2.0, 125.0, static_cast<double>(rintIdx(0, 101, v)) / 100.0);
}
int FreqShifter::percent(float v) noexcept
{
    return rintIdx(0, 101, v);
}

// ---------------------------------------------------------------------------------------------------- set-up

void FreqShifter::prepare(double sampleRate, int)
{
    // DELAY is quantized before its exponential curve. Share the grid
    // across sample rates and keep the final sample rounding per instance.
    static const auto delays = [] {
        std::array<float, 101> grid{};
        for (std::size_t i = 0; i < grid.size(); ++i)
            grid[i] = delayMs(static_cast<float>(i) / 100.0f);
        return grid;
    }();
    delaysMs_ = delays.data();
    fs_ = sampleRate;
    const int len = static_cast<int>(std::ceil(static_cast<double>(kMaxDelayMs) * sampleRate / 1000.0)) + kN + 4;
    loopL_.prepare(len);
    loopR_.prepare(len);
    for (int s = 0; s < kStages; ++s)
    {
        const auto a = static_cast<float>(kA[s] * kA[s]), b = static_cast<float>(kB[s] * kB[s]);
        coef_[s][0] = a;
        coef_[s][1] = b;
        coef_[s][2] = a;
        coef_[s][3] = b;
    }
    reset();
}

void FreqShifter::clearState() noexcept
{
    for (int s = 0; s <= kStages; ++s)
        for (int l = 0; l < 4; ++l)
            zEven_[s][l] = zOdd_[s][l] = 0.0f;
    prevIn_[0] = prevIn_[1] = 0.0f;
    osc_[0] = osc_[2] = 1.0f;
    osc_[1] = osc_[3] = 0.0f;
    loopL_.clear();
    loopR_.clear();
}

void FreqShifter::reset() noexcept
{
    for (auto& v : lastV_)
        v = -1.0f;
    targets(true);
    clearState();
}

void FreqShifter::setParam(int index, float value01) noexcept
{
    if (index >= 0 && index < base::kKnobs)
        v_[index] = value01;
}

void FreqShifter::setOption(int which, int value) noexcept
{
    if (which == kClearState && value != 0)
        clearState();
}

void FreqShifter::targets(bool snap) noexcept
{
    if (v_[0] != lastV_[0] || v_[3] != lastV_[3])
    {
        lastV_[0] = v_[0];
        lastV_[3] = v_[3];
        const double hz = static_cast<double>(shiftHz(v_[0]));
        const double perSample[2] = {hz / fs_, hz * (1.0 - 2.0 * static_cast<double>(percent(v_[3])) / 100.0) / fs_};
        for (int ch = 0; ch < 2; ++ch)
        {
            const double w = 2.0 * dsp::delay::kPi * perSample[ch];
            float cd, sd;
            dsp::dynamics::rotationStep(w, cd, sd);
            rotC_[2 * ch] = rotC_[2 * ch + 1] = cd;
            rotS_[2 * ch] = -sd;
            rotS_[2 * ch + 1] = sd;
        }
    }
    if (v_[1] != lastV_[1])
    {
        lastV_[1] = v_[1];
        fb_ = kFeedbackMax * static_cast<float>(percent(v_[1])) / 100.0f;
    }
    if (v_[2] != lastV_[2])
    {
        lastV_[2] = v_[2];
        const int step = percent(v_[2]);
        const float ms = delaysMs_ && step >= 0 && step <= 100 ? delaysMs_[step] : delayMs(v_[2]);
        delayTgt_ = std::round(ms * static_cast<float>(fs_ / 1000.0));
        const float lo = static_cast<float>(kN + 2);
        delayTgt_ = delayTgt_ < lo ? lo : delayTgt_;
    }
    if (v_[4] != lastV_[4])
    {
        lastV_[4] = v_[4];
        ring_ = static_cast<float>(percent(v_[4])) / 100.0f;
    }
    if (snap)
    {
        delay_ = delayTgt_;
        fbCur_ = fb_;
        ringCur_ = ring_;
    }
}

// ---------------------------------------------------------------------------------------------------- audio

void FreqShifter::process(float* left, float* right, const ProcessContext&) noexcept
{
    namespace s = base::simd;
    namespace vm = dsp::vmath;
    targets(false);

    // the loop: a block of the output DELAY ago (gliding toward a new DELAY), soft-clipped, × FEEDBACK into the input
    float da = (delayTgt_ - delay_) / static_cast<float>(kN);
    const float maxStep = kDelayGlide;
    da = da > maxStep ? maxStep : (da < -maxStep ? -maxStep : da);
    if (fb_ > 0.0f || fbCur_ > 0.0f)
    {
        readLoop(loopL_, delay_, da, fbL_, kN);
        readLoop(loopR_, delay_, da, fbR_, kN);
        const float dfb = (fb_ - fbCur_) / static_cast<float>(kN);
        const F steps = F::set(0.0f, 1.0f, 2.0f, 3.0f) * dfb;
        for (int i = 0; i < kN; i += 4)
        {
            const F g = dfb == 0.0f ? F::splat(fb_) : F::splat(fbCur_ + static_cast<float>(i) * dfb) + steps;
            addProduct(F::load(left + i), g, vm::softClip(F::load(fbL_ + i))).store(left + i);
            addProduct(F::load(right + i), g, vm::softClip(F::load(fbR_ + i))).store(right + i);
        }
    }
    fbCur_ = fb_;
    delay_ = delay_ + da * static_cast<float>(kN);

    // the oscillators o = {cos L, sin L, cos R, sin R}, rotated per sample by o·rotC + swapPairs(o)·rotS (a complex
    // multiply per channel), back to unit length at the block start: o·(3 − |o|²)/2 (one Newton step of 1/√)
    F o = F::load(osc_);
    {
        const F m = o * o;
        o = o * (F::splat(1.5f) - F::splat(0.5f) * (m + s::swapPairs(m)));
    }
    const F rc = F::load(rotC_), rs = F::load(rotS_);

    // the input rows {L₋₁, L, R₋₁, R} (chain a runs one sample late), four samples per transpose; the first
    // group's older sample is the previous block's last (kept in prevIn_), the rest read the input directly
    alignas(16) float hl[4] = {prevIn_[0], left[0], left[1], left[2]};
    alignas(16) float hr[4] = {prevIn_[1], right[0], right[1], right[2]};
    prevIn_[0] = left[kN - 1];
    prevIn_[1] = right[kN - 1];
    for (int i = 0; i < kN; i += 4)
    {
        const float* pl = i == 0 ? hl : left + i - 1;
        const float* pr = i == 0 ? hr : right + i - 1;
        F a = F::load(pl), b = F::load(left + i), cc = F::load(pr), d = F::load(right + i);
        s::transpose4(a, b, cc, d);
        a.store(rows_[i]);
        b.store(rows_[i + 1]);
        cc.store(rows_[i + 2]);
        d.store(rows_[i + 3]);
    }

    // the all-pass pairs, one vector per sample (y = a²·(x + y₋₂) − x₋₂), even and odd samples on their own chains;
    // the row becomes {I·cos, Q·sin} of both channels
    F coef[kStages], ze[kStages + 1], zo[kStages + 1];
    for (int st = 0; st < kStages; ++st)
        coef[st] = F::load(coef_[st]);
    for (int st = 0; st <= kStages; ++st)
    {
        ze[st] = F::load(zEven_[st]);
        zo[st] = F::load(zOdd_[st]);
    }
    auto stagesOf = [&coef](F x, F* z) noexcept
    {
        for (int st = 0; st < kStages; ++st)
        {
            const F y = coef[st] * (x + z[st + 1]) - z[st];
            z[st] = x;
            x = y;
        }
        z[kStages] = x;
        return x;
    };
    for (int i = 0; i < kN; i += 2)
    {
        (stagesOf(F::load(rows_[i]), ze) * o).store(rows_[i]);
        o = addProduct(o * rc, s::swapPairs(o), rs);
        (stagesOf(F::load(rows_[i + 1]), zo) * o).store(rows_[i + 1]);
        o = addProduct(o * rc, s::swapPairs(o), rs);
    }
    for (int st = 0; st <= kStages; ++st)
    {
        ze[st].store(zEven_[st]);
        zo[st].store(zOdd_[st]);
    }
    o.store(osc_);

    // the mixer, four samples per vector: up = I·cos + Q·sin, down = I·cos − Q·sin, y = (up + RING·down)/(1 + RING)
    const bool ringMoves = ringCur_ != ring_;
    const float q0 = ringMoves ? (1.0f - ringCur_) / (1.0f + ringCur_) : 0.0f;
    const float dq = ringMoves ? ((1.0f - ring_) / (1.0f + ring_) - q0) / static_cast<float>(kN) : 0.0f;
    const F ring = F::splat(ring_), norm = F::splat(1.0f / (1.0f + ring_));
    const F qStep = F::set(0.0f, 1.0f, 2.0f, 3.0f) * dq;
    for (int i = 0; i < kN; i += 4)
    {
        F p0 = F::load(rows_[i]), p1 = F::load(rows_[i + 1]), p2 = F::load(rows_[i + 2]), p3 = F::load(rows_[i + 3]);
        s::transpose4(p0, p1, p2, p3); // p0 = I·cos L, p1 = Q·sin L, p2 = I·cos R, p3 = Q·sin R
        if (ringMoves)
        {
            // Interpolate the actual normalized quadrature contribution, not a discontinuously switched sideband.
            const F q = F::splat(q0 + static_cast<float>(i) * dq) + qStep;
            addProduct(p0, p1, q).store(left + i);
            addProduct(p2, p3, q).store(right + i);
        }
        else
        {
            (addProduct(p0 + p1, ring, p0 - p1) * norm).store(left + i);
            (addProduct(p2 + p3, ring, p2 - p3) * norm).store(right + i);
        }
    }
    ringCur_ = ring_;
    loopL_.write(left, kN);
    loopR_.write(right, kN);
}
} // namespace fx

// Registration: every slot kind; the input never faded, no wet high-pass (the shift moves DC into the band, the
// chain has no DC gain to remove), MIX = the shell's crossfade.
const fx::EffectDescriptor fx::effects::kFreqShifterEffect{
    .id = "freqshift",
    .name = "FREQ SHIFTER",
    .slots = fx::kAllSlotKinds,
    .params = {"fx.freqshift.shift", "fx.freqshift.feedback", "fx.freqshift.delay", "fx.freqshift.spread",
               "fx.freqshift.ring", "fx.freqshift.mix"},
    .options = {},
    .visual = "none",
    .shell = {.gateMode = static_cast<std::uint8_t>(fx::GateMode::Open),
              .mixLaw = static_cast<std::uint8_t>(fx::MixLaw::CrossfadeK5),
              .wetHighPass = false,
              .skipWhenSilent = false,
              .clampOutput = false},
    .create = &fx::make<fx::FreqShifter>,
    .featureFlag = {}};
