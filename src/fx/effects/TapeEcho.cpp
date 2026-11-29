// TAPE ECHO — see TapeEcho.h. The per-sample loop is the original's, line for line, with the wet signal as the output.
#include "fx/effects/TapeEcho.h"

#include "fx/EffectRegistryOrder.h"
#include "fx/FxShell.h"
#include "fx/effects/Effects.h"

#include <cmath>

namespace fx
{
namespace
{
constexpr float kDenorm = 1.0e-20f;  // added to the low-pass states (denormal guard)
constexpr float kSilentIn = 1.0e-6f; // −120 dBFS: input below this counts as silence
constexpr float kSilentTail = 1.0e-6f;
constexpr int kLowTail = 8 * base::kBlockFrames; // the wet output must be below kSilentTail this long before sleeping
constexpr double kMaxSeconds = 2.9525;           // 2950 ms plus the largest wow + drift offset the TIME clamp subtracts
constexpr int kMargin = 520;                     // modulation excursion + interpolation (the original's 512, + 8)

// Note values in beats, ascending: 1/32, 1/16T, 1/16, 1/8T, 1/16D, 1/8, 1/4T, 1/8D, 1/4, 1/2T, 1/4D, 1/2, 1/2D, 1 BAR.
constexpr float kDivBeats[TapeEcho::kDivisions] = {0.125f, 1.0f / 6.0f, 0.25f, 1.0f / 3.0f, 0.375f,
                                                   0.5f,   2.0f / 3.0f, 0.75f, 1.0f,        4.0f / 3.0f,
                                                   1.5f,   2.0f,        3.0f,  4.0f};

inline float absf(float x) noexcept
{
    return x < 0.0f ? -x : x;
}
inline float clamp01(float x) noexcept
{
    return x < 0.0f ? 0.0f : (x > 1.0f ? 1.0f : x);
}
// sin(2π·ph) for ph in [0, 1): a parabola with one refinement (error < 0.1 %), the original's
inline float sin2pi(float ph) noexcept
{
    const float x = ph < 0.5f ? ph : ph - 1.0f;
    const float y = 8.0f * x - 16.0f * x * absf(x);
    return y + 0.225f * (y * absf(y) - y);
}
// tanh-like soft clip, |x| held at 3 (exactly 1 there), the original's
inline float sat(float x) noexcept
{
    if (x > 3.0f)
        x = 3.0f;
    else if (x < -3.0f)
        x = -3.0f;
    const float x2 = x * x;
    return x * (27.0f + x2) / (27.0f + 9.0f * x2);
}
// one-pole coefficient a = w/(1 + w), w = 2π·fc/fs
inline float onePole(float fc, float fs) noexcept
{
    const float w = 6.2831853f * fc / fs;
    return w / (1.0f + w);
}
} // namespace

double TapeEcho::freeMs(float v) noexcept
{
    return 10.0 * std::pow(295.0, static_cast<double>(clamp01(v)));
}

float TapeEcho::divisionBeats(int i) noexcept
{
    return kDivBeats[i < 0 ? 0 : (i >= kDivisions ? kDivisions - 1 : i)];
}

int TapeEcho::divisionOf(float v) noexcept
{
    const float x = clamp01(v) * static_cast<float>(kDivisions - 1);
    return static_cast<int>(std::nearbyint(static_cast<double>(x))); // the knob set's stepIndex (half to even)
}

void TapeEcho::prepare(double sampleRate, int)
{
    fs_ = static_cast<float>(sampleRate);
    cap_ = static_cast<int>(std::ceil(kMaxSeconds * sampleRate)) + kMargin;
    maxD_ = cap_ - 512;
    tape_ = std::make_unique<float[]>(static_cast<std::size_t>(cap_)); // rt-ok: message thread, prepare()
    reset();
}

void TapeEcho::clearTape() noexcept // the original's te_clear, with a logical clear of the tape
{
    filled_ = 0;
    lpL_ = lpR_ = hpX_ = hpY_ = 0.0f;
    lowTail_ = sinceWrite_ = 0;
    snap_ = true;
}

void TapeEcho::reset() noexcept // the original's te_init (the knob values are kept), asleep on an empty tape
{
    bpm_ = 120.0f;
    glide_ = 1.0f / (0.12f * fs_); // ≈ 120 ms slew
    hpA_ = onePole(100.0f, fs_);
    wowPh_ = 0.0f;
    wowInc_ = 0.6f / fs_;
    flutPh_ = 0.25f;
    flutInc_ = 6.5f / fs_;
    drift_ = 0.0f;
    driftC_ = onePole(1.5f, fs_);
    rng_ = 0x12345678u;
    w_ = 0;
    derive();
    dCur_ = dTgt_;
    fbCur_ = v_[1] * 1.1f;
    clearTape();
    asleep_ = true;
}

void TapeEcho::derive() noexcept // the original's te_derive
{
    const double ms = sync_
                          ? static_cast<double>(divisionBeats(divisionOf(v_[0]))) * 60000.0 / static_cast<double>(bpm_)
                          : freeMs(v_[0]);
    const float wow = clamp01(v_[4]);
    wowA_ = wow * 0.008f * fs_ / (6.2831853f * 0.6f);
    flutA_ = wow * 0.0025f * fs_ / (6.2831853f * 6.5f);
    driftA_ = wow * 0.003f * fs_ / (6.2831853f * 1.5f);
    float d = static_cast<float>(ms * 0.001 * static_cast<double>(fs_));
    if (d > static_cast<float>(maxD_) - wowA_ - driftA_)
        d = static_cast<float>(maxD_) - wowA_ - driftA_;
    if (d < 4.0f)
        d = 4.0f;
    dTgt_ = d;
    timeMs_ = d * 1000.0f / fs_;
    lpA_ = onePole(1500.0f * std::exp2(3.0f * clamp01(v_[2])), fs_); // 1.5 … 12 kHz
    const float drive = clamp01(v_[3]);
    const float g = 1.0f + 7.0f * drive * drive; // 1 … 8
    drvG_ = g;
    drvIg_ = 1.0f / g;
    makeUp_ = std::sqrt(g);
    if (snap_)
        dCur_ = dTgt_;
}

void TapeEcho::setParam(int index, float value01) noexcept
{
    if (index < 0 || index > 4 || v_[index] == value01)
        return; // k5 MIX is the shell's
    v_[index] = value01;
    derive();
}

void TapeEcho::setOption(int which, int value) noexcept
{
    if (which == kOptSync)
    {
        if (sync_ != (value != 0))
        {
            sync_ = value != 0;
            derive();
        }
    }
    else if (which == kClearState && value != 0)
    {
        clearTape();
        dCur_ = dTgt_;
        asleep_ = true;
    }
}

float TapeEcho::read(float d) const noexcept // cubic Hermite at fractional delay d behind the record head
{
    d = d < 1.0f ? 1.0f : (d > static_cast<float>(cap_ - 4) ? static_cast<float>(cap_ - 4) : d);
    const int di = static_cast<int>(d);
    const float f = d - static_cast<float>(di);
    const float xm1 = tap(di - 1), x0 = tap(di), x1 = tap(di + 1), x2 = tap(di + 2);
    const float c1 = 0.5f * (x1 - xm1);
    const float c2 = xm1 - 2.5f * x0 + 2.0f * x1 - 0.5f * x2;
    const float c3 = 0.5f * (x2 - xm1) + 1.5f * (x0 - x1);
    return ((c3 * f + c2) * f + c1) * f + x0;
}

void TapeEcho::process(float* left, float* right, const ProcessContext& ctx) noexcept
{
    constexpr int n = base::kBlockFrames;
    const auto bpm = static_cast<float>(ctx.bpm);
    if (bpm >= 20.0f && bpm <= 999.0f && bpm != bpm_)
    {
        bpm_ = bpm;
        if (sync_)
            derive();
    }
    if (snap_)
        dCur_ = dTgt_;

    const float fbT = clamp01(v_[1]) * 1.1f, fb0 = fbCur_;
    const float dfb = (fbT - fb0) * (1.0f / static_cast<float>(n));

    // idle gate: the input level
    float inPeak = 0.0f;
    for (int i = 0; i < n; ++i)
    {
        const float a = absf(left[i]) + absf(right[i]);
        inPeak = a > inPeak ? a : inPeak;
    }
    if (inPeak >= kSilentIn)
        asleep_ = false;
    if (asleep_)
    {
        for (int i = 0; i < n; ++i)
            left[i] = right[i] = 0.0f;
        fbCur_ = fbT;
        dCur_ = dTgt_;
        return;
    }

    float d = dCur_;
    const float dt = dTgt_, gl = glide_;
    const float lpa = lpA_, hpa = hpA_, g = drvG_, ig = drvIg_, mk = makeUp_;
    float lpL = lpL_, lpR = lpR_, hpx = hpX_, hpy = hpY_;
    float wph = wowPh_, fph = flutPh_;
    const float winc = wowInc_, finc = flutInc_, wa = wowA_, fa = flutA_, da = driftA_, dc = driftC_;
    float drift = drift_;
    unsigned rng = rng_;
    float wetPeak = 0.0f;
    int since = sinceWrite_;

    for (int i = 0; i < n; ++i)
    {
        const float fbk = fb0 + dfb * static_cast<float>(i);
        const float inL = left[i], inR = right[i];

        // modulation
        d += (dt - d) * gl;
        wph += winc;
        if (wph >= 1.0f)
            wph -= 1.0f;
        fph += finc;
        if (fph >= 1.0f)
            fph -= 1.0f;
        rng = rng * 1664525u + 1013904223u;
        const float noise = static_cast<float>(static_cast<int>(rng >> 9)) * (1.0f / 4194304.0f) - 1.0f; // [−1, 1)
        drift += (noise - drift) * dc;
        const float sw = sin2pi(wph), sf = sin2pi(fph);
        const float base = d + da * drift * 4.0f;
        const float dL = base + wa * (1.0f + sw) + fa * (1.0f + sf);
        // R head: wow in quadrature, flutter inverted: decorrelated, the same mean delay
        float wph2 = wph + 0.25f;
        if (wph2 >= 1.0f)
            wph2 -= 1.0f;
        const float dR = base + wa * (1.0f + sin2pi(wph2)) + fa * (1.0f - sf);

        const float yL = read(dL), yR = read(dR);
        lpL += (yL - lpL) * lpa + kDenorm;
        lpR += (yR - lpR) * lpa + kDenorm;
        // feedback path: the L playback, high-passed
        hpy = (1.0f - hpa) * (hpy + lpL - hpx);
        hpx = lpL;

        const float rec = 0.5f * (inL + inR) + fbk * hpy;
        if (++w_ == cap_)
            w_ = 0;
        const float wr = sat(rec * g) * ig;
        tape_[static_cast<std::size_t>(w_)] = wr;
        if (filled_ < cap_)
            ++filled_;
        if (absf(wr) > kSilentTail)
            since = 0;
        else if (since < 0x7fffffff)
            ++since;

        const float aL = absf(lpL);
        wetPeak = aL > wetPeak ? aL : wetPeak;
        left[i] = lpL * mk;
        right[i] = lpR * mk;
    }

    dCur_ = d;
    snap_ = false;
    lpL_ = lpL;
    lpR_ = lpR;
    hpX_ = hpx;
    hpY_ = hpy;
    wowPh_ = wph;
    flutPh_ = fph;
    drift_ = drift;
    rng_ = rng;
    fbCur_ = fbT;
    sinceWrite_ = since;
    if (wetPeak < kSilentTail)
        lowTail_ += lowTail_ < kLowTail ? n : 0;
    else
        lowTail_ = 0;

    // Sleep only when nothing audible has been written to the tape for longer than the longest read delay (+ 0.5 s):
    // every echo on the tape has played out (feedback re-writes each repeat, which keeps it awake while it
    // recirculates), and the output tail is gone too.
    if (static_cast<float>(since) > 0.5f * fs_ + d + wowA_ * 2.0f + flutA_ * 2.0f + driftA_ * 4.0f &&
        lowTail_ >= kLowTail)
    {
        clearTape();
        asleep_ = true;
        dCur_ = dTgt_;
    }
}
} // namespace fx

namespace
{
constexpr std::string_view kTapeEchoOptions[] = {"fx.tapeecho.sync"};
} // namespace

// Registration: the track inserts (as in the SP-16 APP), the shell's input fade (as the delays), no wet high-pass,
// MIX = dry 1 − v / wet v.
const fx::EffectDescriptor fx::effects::kTapeEchoEffect{
    .id = "tapeecho",
    .name = "TAPE ECHO",
    .slots = static_cast<std::uint8_t>(fx::SlotKind::Insert),
    .params = {"fx.tapeecho.time", "fx.tapeecho.feedback", "fx.tapeecho.tone", "fx.tapeecho.drive",
               "fx.tapeecho.flutter", "fx.tapeecho.mix"},
    .options = kTapeEchoOptions,
    .visual = "delayTaps",
    .shell = {.gateMode = static_cast<std::uint8_t>(fx::GateMode::InputFade),
              .mixLaw = static_cast<std::uint8_t>(fx::MixLaw::CrossfadeK5),
              .wetHighPass = false,
              .skipWhenSilent = false,
              .clampOutput = false},
    .create = &fx::make<fx::TapeEcho>,
    .featureFlag = {}};
