#include "base/os/Fpu.h"
#include "dsp/kernels/dynamics_math.h"
#include "fx/effects/FreqShifter.h"
#include "fx/effects/Resonator.h"
#include "fx/effects/StereoImager.h"
#include "unit/fx/FxTestUtil.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <memory>
#include <vector>

namespace
{
constexpr int N = base::kBlockFrames;
constexpr double kFs = 48000.0;
constexpr double kPi = 3.141592653589793;

struct Stereo
{
    std::vector<float> l, r;
    explicit Stereo(std::size_t n = 0) : l(n, 0.0f), r(n, 0.0f) {}
    std::size_t size() const { return l.size(); }
};

struct Noise // xorshift32, uniform in (−a, a)
{
    std::uint32_t s = 0x5EED1600u;
    float next(float a)
    {
        s ^= s << 13;
        s ^= s >> 17;
        s ^= s << 5;
        return a * (static_cast<float>(s >> 8) * (2.0f / 16777216.0f) - 1.0f);
    }
};

template <class E> std::unique_ptr<E> make(std::initializer_list<float> v)
{
    auto e = std::make_unique<E>();
    e->prepare(kFs, N);
    int k = 0;
    for (float x : v)
        e->setParam(k++, x);
    e->reset();
    return e;
}

// Runs whole blocks (the input is padded to a block multiple).
Stereo run(fx::EffectBase& e, Stereo in)
{
    const base::os::ScopedDenormalsOff ftz;
    const std::size_t n = (in.size() + N - 1) / N * N;
    in.l.resize(n, 0.0f);
    in.r.resize(n, 0.0f);
    const auto ctx = fxtest::context(kFs);
    for (std::size_t i = 0; i < n; i += N)
        e.process(in.l.data() + i, in.r.data() + i, ctx);
    return in;
}

Stereo sine(double hz, double seconds, float amp = 0.5f)
{
    Stereo s(static_cast<std::size_t>(seconds * kFs));
    for (std::size_t i = 0; i < s.size(); ++i)
        s.l[i] = s.r[i] = amp * static_cast<float>(std::sin(2.0 * kPi * hz * static_cast<double>(i) / kFs));
    return s;
}

// The magnitude of `hz` in x[from, from + len) (Hann window, normalised so a full-scale sine reads 1).
double level(const std::vector<float>& x, double hz, std::size_t from, std::size_t len)
{
    double re = 0.0, im = 0.0, wsum = 0.0;
    for (std::size_t i = 0; i < len; ++i)
    {
        const double w = 0.5 - 0.5 * std::cos(2.0 * kPi * static_cast<double>(i) / static_cast<double>(len));
        const double ph = 2.0 * kPi * hz * static_cast<double>(i) / kFs;
        re += w * static_cast<double>(x[from + i]) * std::cos(ph);
        im += w * static_cast<double>(x[from + i]) * std::sin(ph);
        wsum += w;
    }
    return 2.0 * std::sqrt(re * re + im * im) / wsum;
}
double db(double a)
{
    return 20.0 * std::log10(std::max(a, 1e-12));
}
float peak(const std::vector<float>& x, std::size_t from = 0, std::size_t to = SIZE_MAX)
{
    float p = 0.0f;
    for (std::size_t i = from; i < std::min(to, x.size()); ++i)
        p = std::max(p, std::fabs(x[i]));
    return p;
}
double rms(const std::vector<float>& x, std::size_t from, std::size_t len)
{
    double s = 0.0;
    for (std::size_t i = from; i < from + len; ++i)
        s += static_cast<double>(x[i]) * static_cast<double>(x[i]);
    return std::sqrt(s / static_cast<double>(len));
}
bool finite(const Stereo& s)
{
    for (std::size_t i = 0; i < s.size(); ++i)
        if (! std::isfinite(s.l[i]) || ! std::isfinite(s.r[i]))
            return false;
    return true;
}
} // namespace

TEST_CASE("fx.imager: neutral is transparent, WIDTH 0 is mono", "[fx][imager]")
{
    Stereo in(static_cast<std::size_t>(0.2 * kFs));
    Noise n;
    for (std::size_t i = 0; i < in.size(); ++i)
    {
        in.l[i] = n.next(0.5f);
        in.r[i] = n.next(0.5f);
    }
    auto neutral = make<fx::StereoImager>({0.5f, 0.0f, 0.0f, 0.0f, 0.5f, 1.0f});
    const auto a = run(*neutral, in);
    for (std::size_t i = 0; i < in.size(); ++i)
    {
        REQUIRE(a.l[i] == Catch::Approx(in.l[i]).margin(1e-6));
        REQUIRE(a.r[i] == Catch::Approx(in.r[i]).margin(1e-6));
    }
    auto mono = make<fx::StereoImager>({0.0f, 0.0f, 0.0f, 0.0f, 0.5f, 1.0f});
    const auto b = run(*mono, in);
    for (std::size_t i = 0; i < in.size(); ++i)
    {
        REQUIRE(b.l[i] == b.r[i]);
        REQUIRE(b.l[i] == Catch::Approx(0.5f * (in.l[i] + in.r[i])).margin(1e-6));
    }
}

TEST_CASE("fx.imager: SPACE widens a mono source and keeps its mono sum", "[fx][imager]")
{
    Stereo in(static_cast<std::size_t>(0.3 * kFs));
    Noise n;
    for (std::size_t i = 0; i < in.size(); ++i)
        in.l[i] = in.r[i] = n.next(0.5f);
    auto e = make<fx::StereoImager>({0.5f, 1.0f, 0.0f, 0.0f, 0.5f, 1.0f});
    const auto out = run(*e, in);
    double side = 0.0;
    for (std::size_t i = 0; i < in.size(); ++i)
    {
        REQUIRE(out.l[i] + out.r[i] == Catch::Approx(2.0f * in.l[i]).margin(1e-5));
        side += static_cast<double>(std::fabs(out.l[i] - out.r[i]));
    }
    CHECK(side / static_cast<double>(in.size()) > 0.05);
}

TEST_CASE("fx.imager: MONO BASS takes the low side content out, keeps the high", "[fx][imager]")
{
    using fx::StereoImager;
    // the side alone: L = s, R = −s
    auto sideSine = [](double hz)
    {
        auto s = sine(hz, 0.5, 0.5f);
        for (float& x : s.r)
            x = -x;
        return s;
    };
    const float mono120 = 61.0f / 100.0f;
    CHECK(StereoImager::monoBassHz(mono120) == Catch::Approx(122.0f).margin(2.0f));
    auto e = make<StereoImager>({0.5f, 0.0f, mono120, 0.0f, 0.5f, 1.0f});
    const auto low = run(*e, sideSine(40.0));
    const std::size_t from = static_cast<std::size_t>(0.25 * kFs), len = static_cast<std::size_t>(0.2 * kFs);
    CHECK(db(level(low.l, 40.0, from, len) / 0.5) < -18.0);
    e->reset();
    const auto high = run(*e, sideSine(2000.0));
    CHECK(db(level(high.l, 2000.0, from, len) / 0.5) == Catch::Approx(0.0).margin(0.5));
}

TEST_CASE("fx.imager: a steady cascade and live edits match separate bass and air stages", "[fx][imager][automation]")
{
    // An anti-phase input isolates the side. At unity width and centre balance
    // the second instance recovers the first stage's side exactly.
    auto both = make<fx::StereoImager>({0.5f, 0.0f, 0.6f, 0.4f, 0.5f, 1.0f});
    auto bass = make<fx::StereoImager>({0.5f, 0.0f, 0.6f, 0.0f, 0.5f, 1.0f});
    auto air = make<fx::StereoImager>({0.5f, 0.0f, 0.0f, 0.4f, 0.5f, 1.0f});
    Noise noise;
    Stereo input(N);
    constexpr float cutoffs[] = {0.6f, 0.9f, 0.0f}, shelves[] = {0.4f, 0.7f, 0.0f};
    for (int block = 0; block < 96; ++block)
    {
        CAPTURE(block);
        const float cutoff = cutoffs[(block / 7) % 3];
        const float shelf = shelves[(block / 5) % 3];
        both->setParam(2, cutoff);
        bass->setParam(2, cutoff);
        both->setParam(3, shelf);
        air->setParam(3, shelf);
        for (int i = 0; i < N; ++i)
        {
            input.l[i] = noise.next(0.3f);
            input.r[i] = -input.l[i];
        }
        const auto combined = run(*both, input);
        const auto separate = run(*air, run(*bass, input));
        REQUIRE(combined.l == separate.l);
        REQUIRE(combined.r == separate.r);
    }
}

TEST_CASE("fx.imager: live MONO BASS and AIR edits start from the previous side signal", "[fx][imager][automation]")
{
    auto e = make<fx::StereoImager>({0.5f, 0.0f, 0.0f, 0.0f, 0.5f, 1.0f});
    Stereo in(N);
    std::fill(in.l.begin(), in.l.end(), 0.2f);
    std::fill(in.r.begin(), in.r.end(), -0.2f);
    auto out = run(*e, in);
    e->setParam(2, 1.0f);
    const auto enabled = run(*e, in);
    CHECK(enabled.l.front() == Catch::Approx(out.l.back()).margin(1e-6));
    CHECK(enabled.r.front() == Catch::Approx(out.r.back()).margin(1e-6));
    for (int b = 0; b < 64; ++b)
        out = run(*e, in);
    e->setParam(2, 0.0f);
    const auto disabled = run(*e, in);
    CHECK(disabled.l.front() == Catch::Approx(out.l.back()).margin(1e-4));
    CHECK(disabled.r.front() == Catch::Approx(out.r.back()).margin(1e-4));
    out = run(*e, in);
    CHECK(out.l.front() == Catch::Approx(in.l.front()).margin(1e-6));
    CHECK(out.r.front() == Catch::Approx(in.r.front()).margin(1e-6));
    e->setParam(3, 1.0f);
    const auto air = run(*e, in);
    CHECK(air.l.front() == Catch::Approx(out.l.back()).margin(1e-6));
    CHECK(air.r.front() == Catch::Approx(out.r.back()).margin(1e-6));
}

namespace
{
float shiftV(int i) // the SHIFT knob's step i (−100 … 100)
{
    return static_cast<float>(i + 100) / 200.0f;
}
} // namespace

TEST_CASE("fx.freqshift: live ring and feedback edits preserve the first sample", "[fx][freqshift][automation]")
{
    auto unchanged = make<fx::FreqShifter>({0.645f, 0.0f, 0.37f, 0.0f, 0.0f, 0.5f});
    auto edited = make<fx::FreqShifter>({0.645f, 0.0f, 0.37f, 0.0f, 0.0f, 0.5f});
    const auto signal = sine(440.0, 0.3, 0.3f);
    run(*unchanged, signal);
    run(*edited, signal);
    Stereo in(N);
    for (int i = 0; i < N; ++i)
        in.l[i] = in.r[i] = 0.3f * static_cast<float>(std::sin(0.15 * static_cast<double>(i)));
    edited->setParam(1, 0.8f);
    edited->setParam(4, 1.0f);
    const auto before = run(*unchanged, in), after = run(*edited, in);
    CHECK(after.l.front() == Catch::Approx(before.l.front()).margin(1e-6));
    CHECK(after.r.front() == Catch::Approx(before.r.front()).margin(1e-6));
    CHECK(finite(after));
}

TEST_CASE("fx.freqshift: rotation steps match libm on the stereo grid", "[fx][freqshift]")
{
    // The lowest rate also takes the large-angle fallback. Include
    // negative zero when SPREAD reverses a zero shift.
    for (const double rate : {8000.0, 44100.0, 48000.0, 96000.0})
    {
        int differences = 0;
        for (int step = -100; step <= 100; ++step)
        {
            const auto hz = static_cast<double>(fx::FreqShifter::shiftHz(shiftV(step)));
            for (int spread = 0; spread <= 100; ++spread)
            {
                const double angle = 2.0 * kPi * (hz * (1.0 - 2.0 * spread / 100.0) / rate);
                float c, s;
                dsp::dynamics::rotationStep(angle, c, s);
                const auto bits = [](float f) { return std::bit_cast<std::uint32_t>(f); };
                if (bits(c) != bits(static_cast<float>(std::cos(angle))) ||
                    bits(s) != bits(static_cast<float>(std::sin(angle))))
                    ++differences;
            }
        }
        INFO("rate " << rate);
        CHECK(differences == 0);
    }
}

TEST_CASE("fx.freqshift: the laws", "[fx][freqshift]")
{
    using fx::FreqShifter;
    CHECK(FreqShifter::shiftHz(shiftV(0)) == 0.0f);
    CHECK(FreqShifter::shiftHz(shiftV(50)) == Catch::Approx(250.0f));
    CHECK(FreqShifter::shiftHz(shiftV(-100)) == Catch::Approx(-2000.0f));
    CHECK(FreqShifter::delayMs(0.0f) == Catch::Approx(2.0f));
    CHECK(FreqShifter::delayMs(1.0f) == Catch::Approx(250.0f));
}

TEST_CASE("fx.freqshift: a sine moves by SHIFT hertz, one sideband, in the knob's direction", "[fx][freqshift]")
{
    const auto in = sine(1000.0, 0.5, 0.5f);
    const std::size_t from = static_cast<std::size_t>(0.2 * kFs), len = static_cast<std::size_t>(0.25 * kFs);
    for (int dir : {1, -1})
    {
        INFO("direction " << dir);
        auto e = make<fx::FreqShifter>({shiftV(50 * dir), 0.0f, 0.37f, 0.0f, 0.0f, 1.0f});
        const auto out = run(*e, in);
        const double want = level(out.l, 1000.0 + 250.0 * dir, from, len);
        const double image = level(out.l, 1000.0 - 250.0 * dir, from, len);
        const double carrier = level(out.l, 1000.0, from, len);
        CHECK(db(want / 0.5) == Catch::Approx(0.0).margin(0.5));
        CHECK(db(image / want) < -30.0);
        CHECK(db(carrier / want) < -30.0);
        CHECK(db(level(out.r, 1000.0 + 250.0 * dir, from, len) / want) == Catch::Approx(0.0).margin(0.1));
    }
    // RING 100 %: both sidebands, equal; SPREAD 100 %: the right side moves down
    auto ring = make<fx::FreqShifter>({shiftV(50), 0.0f, 0.37f, 0.0f, 1.0f, 1.0f});
    const auto r = run(*ring, in);
    CHECK(db(level(r.l, 1250.0, from, len) / level(r.l, 750.0, from, len)) == Catch::Approx(0.0).margin(0.5));
    CHECK(db(level(r.l, 1000.0, from, len) / level(r.l, 1250.0, from, len)) < -30.0);
    auto spread = make<fx::FreqShifter>({shiftV(50), 0.0f, 0.37f, 1.0f, 0.0f, 1.0f});
    const auto s = run(*spread, in);
    CHECK(db(level(s.l, 1250.0, from, len) / level(s.l, 750.0, from, len)) > 30.0);
    CHECK(db(level(s.r, 750.0, from, len) / level(s.r, 1250.0, from, len)) > 30.0);
}

TEST_CASE("fx.freqshift: FEEDBACK at the top stays bounded, a DELAY sweep glides", "[fx][freqshift]")
{
    auto e = make<fx::FreqShifter>({shiftV(20), 1.0f, 0.2f, 0.5f, 0.3f, 1.0f});
    Stereo in(static_cast<std::size_t>(3.0 * kFs));
    Noise n;
    for (std::size_t i = 0; i < in.size() / 3; ++i)
    {
        in.l[i] = n.next(0.9f);
        in.r[i] = n.next(0.9f);
    }
    // sweep DELAY while it runs (a block at a time)
    const base::os::ScopedDenormalsOff ftz;
    const auto ctx = fxtest::context(kFs);
    float worst = 0.0f;
    for (std::size_t i = 0; i < in.size(); i += N)
    {
        e->setParam(2, static_cast<float>(i % 48000) / 48000.0f);
        e->process(in.l.data() + i, in.r.data() + i, ctx);
        for (std::size_t k = i; k < i + N; ++k)
        {
            REQUIRE(std::isfinite(in.l[k]));
            worst = std::max(worst, std::max(std::fabs(in.l[k]), std::fabs(in.r[k])));
        }
    }
    CHECK(worst < 4.0f);
}

namespace
{
float noteV(int midi)
{
    return static_cast<float>(midi - fx::Resonator::kMinNote) /
           static_cast<float>(fx::Resonator::kMaxNote - fx::Resonator::kMinNote);
}
float chordV(int c)
{
    return static_cast<float>(c) / 7.0f;
}
// The strongest frequency in [lo, hi] (0.25 Hz steps).
double peakHz(const std::vector<float>& x, double lo, double hi, std::size_t from, std::size_t len)
{
    double best = lo, bestL = -1.0;
    for (double f = lo; f <= hi; f += 0.25)
        if (const double l = level(x, f, from, len); l > bestL)
        {
            bestL = l;
            best = f;
        }
    return best;
}
} // namespace

TEST_CASE("fx.resonator: the laws", "[fx][resonator]")
{
    using fx::Resonator;
    CHECK(Resonator::note(noteV(24)) == 24);
    CHECK(Resonator::note(noteV(96)) == 96);
    CHECK(Resonator::chord(chordV(7)) == 7);
    CHECK(std::string(Resonator::chordName(3)) == "MAJOR");
    CHECK(Resonator::decaySec(0.0f) == Catch::Approx(0.05f));
    CHECK(Resonator::decaySec(1.0f) == Catch::Approx(10.0f));
    CHECK(Resonator::brightHz(0.0f) == Catch::Approx(500.0f));
    CHECK(Resonator::brightHz(1.0f) == Catch::Approx(16000.0f));
}

TEST_CASE("fx.resonator: an impulse rings at the chord's pitches, in tune with the damping on", "[fx][resonator]")
{
    for (float bright : {1.0f, 0.5f, 0.2f})
    {
        INFO("bright " << bright);
        // A3 OCTAVES (220, 440, 880, 1760 Hz), long decay, no spread
        auto e = make<fx::Resonator>({noteV(57), chordV(1), 0.9f, bright, 0.0f, 1.0f});
        Stereo in(static_cast<std::size_t>(1.2 * kFs));
        in.l[0] = in.r[0] = 1.0f;
        const auto out = run(*e, in);
        const std::size_t from = static_cast<std::size_t>(0.1 * kFs), len = static_cast<std::size_t>(1.0 * kFs);
        CHECK(peakHz(out.l, 210.0, 230.0, from, len) == Catch::Approx(220.0).margin(0.5));
        CHECK(peakHz(out.r, 210.0, 230.0, from, len) == Catch::Approx(220.0).margin(0.5));
        // A5 (880 Hz, the lowest string: the others' partials are above it), where the damping's delay matters most;
        // at BRIGHT 20 % the loop loses a quarter per period there (no ring left to measure)
        if (bright < 0.4f)
            continue;
        auto hi = make<fx::Resonator>({noteV(81), chordV(1), 0.9f, bright, 0.0f, 1.0f});
        const auto y = run(*hi, in);
        const std::size_t early = static_cast<std::size_t>(0.005 * kFs), span = static_cast<std::size_t>(0.1 * kFs);
        CHECK(peakHz(y.l, 860.0, 900.0, early, span) == Catch::Approx(880.0).margin(1.0));
    }
    // MINOR on C4: the minor third (311 Hz) rings, the major third (330 Hz) does not
    auto minor = make<fx::Resonator>({noteV(60), chordV(4), 0.8f, 0.8f, 0.0f, 1.0f});
    Stereo in(static_cast<std::size_t>(1.0 * kFs));
    in.l[0] = in.r[0] = 1.0f;
    const auto out = run(*minor, in);
    const std::size_t from = static_cast<std::size_t>(0.1 * kFs), len = static_cast<std::size_t>(0.8 * kFs);
    CHECK(db(level(out.l, 311.13, from, len) / level(out.l, 329.63, from, len)) > 20.0);
}

TEST_CASE("fx.resonator: damping first changes the impulse at the shorter fractional tap",
          "[fx][resonator][automation]")
{
    // The excitation is identical until the first string returns. In OCTAVES
    // the highest voice has the shortest period. Compute its phase delay independently.
    for (int note : {48, 69, 81, 93, 96})
    {
        auto dark = make<fx::Resonator>({noteV(note), chordV(1), 0.5f, 0.0f, 0.0f, 1.0f});
        auto bright = make<fx::Resonator>({noteV(note), chordV(1), 0.5f, 1.0f, 0.0f, 1.0f});
        const double period = dark->period(0, fx::Resonator::kVoices - 1);
        const double w = 2.0 * kPi / period;
        const auto tap = [&](double hz) {
            const double a = std::exp(-2.0 * kPi * hz / kFs);
            const double phase = std::atan2(a * std::sin(w), 1.0 - a * std::cos(w));
            return std::floor(std::max(1.0, period - phase / w));
        };
        const auto first = static_cast<std::size_t>(std::min(tap(500.0), tap(16000.0)));
        Stereo hit(N);
        hit.l[0] = 0.5f;
        const auto low = run(*dark, hit), high = run(*bright, hit);
        CAPTURE(note, first);
        REQUIRE(first < low.size());
        for (std::size_t i = 0; i < first; ++i)
            REQUIRE(low.l[i] == high.l[i]);
        REQUIRE(low.l[first] != high.l[first]);
    }
}

TEST_CASE("fx.resonator: four samples of a string at a time are its samples one by one, bit for bit", "[fx][resonator]")
{
    const base::os::ScopedDenormalsOff ftz; // as on the audio thread
    Noise n;
    const auto random = [&n] { return 0.5f + n.next(0.5f); };
    for (int c = 0; c < 24; ++c)
    {
        INFO("case " << c);
        auto one = make<fx::Resonator>({0.5f, 0.0f, 0.5f, 0.5f, 0.5f, 1.0f});
        auto four = make<fx::Resonator>({0.5f, 0.0f, 0.5f, 0.5f, 0.5f, 1.0f});
        const auto turn = [&](int knob, float v) {
            one->setParam(knob, v);
            four->setParam(knob, v);
        };
        // The highest notes have strings shorter than four samples; the lowest go round the ring's end less often.
        turn(0, c % 3 == 0 ? 1.0f : random());
        for (int k = 1; k < 5; ++k)
            turn(k, random());
        for (int b = 0; b < 200; ++b)
        {
            if (c % 2 != 0 && b % 5 == 0)
                turn(b / 5 % 5, random());
            alignas(16) float l1[N], r1[N], l4[N], r4[N];
            for (int i = 0; i < N; ++i)
            {
                l1[i] = l4[i] = b % 40 < 25 ? n.next(0.8f) : 0.0f;
                r1[i] = r4[i] = b % 60 < 25 ? n.next(0.8f) : 0.0f;
            }
            one->processScalar(l1, r1);
            four->process(l4, r4, fx::ProcessContext{kFs, 120.0, true, 0u, {}, 0});
            REQUIRE(std::memcmp(l1, l4, sizeof l1) == 0);
            REQUIRE(std::memcmp(r1, r4, sizeof r1) == 0);
        }
    }
}

TEST_CASE("fx.resonator: decays to about −60 dB in DECAY; noise at the longest decay stays bounded", "[fx][resonator]")
{
    // C2, UNISON, DECAY 0.71 s, full brightness
    auto e = make<fx::Resonator>({noteV(36), chordV(0), 0.5f, 1.0f, 0.0f, 1.0f});
    const double t60 = static_cast<double>(fx::Resonator::decaySec(0.5f));
    Stereo in(static_cast<std::size_t>(1.0 * kFs)); // ≥ DECAY + the window
    in.l[0] = in.r[0] = 1.0f;
    const auto out = run(*e, in);
    const std::size_t win = static_cast<std::size_t>(0.05 * kFs);
    const double drop = db(rms(out.l, static_cast<std::size_t>(t60 * kFs), win) / rms(out.l, win, win));
    CHECK(drop < -50.0);
    CHECK(drop > -75.0);

    auto drone = make<fx::Resonator>({noteV(31), chordV(1), 1.0f, 0.3f, 1.0f, 1.0f});
    Stereo noise(static_cast<std::size_t>(4.0 * kFs));
    Noise n;
    for (std::size_t i = 0; i < noise.size(); ++i)
    {
        noise.l[i] = n.next(1.0f);
        noise.r[i] = n.next(1.0f);
    }
    const auto y = run(*drone, noise);
    CHECK(finite(y));
    CHECK(peak(y.l) <= 1.0f);
    CHECK(peak(y.r) <= 1.0f);
}

TEST_CASE("fx.resonator: a NOTE change glides to the new pitch", "[fx][resonator]")
{
    auto e = make<fx::Resonator>({noteV(48), chordV(1), 0.5f, 1.0f, 0.0f, 1.0f});
    const double p0 = e->period(0, 0);
    CHECK(p0 == Catch::Approx(kFs / 130.8128).epsilon(1e-6));
    e->setParam(0, noteV(60));
    Stereo in(N);
    const auto ctx = fxtest::context(kFs);
    e->process(in.l.data(), in.r.data(), ctx);
    const double p1 = e->period(0, 0);
    CHECK(p1 < p0);
    CHECK(p1 > p0 / 2.0); // not there at once
    for (int b = 0; b < 100; ++b)
        e->process(in.l.data(), in.r.data(), ctx);
    CHECK(e->period(0, 0) == Catch::Approx(p0 / 2.0).epsilon(1e-6));
}

TEST_CASE("fx.resonator: returning spread to zero preserves the glide and independent stereo rings", "[fx][resonator]")
{
    auto live = make<fx::Resonator>({noteV(69), chordV(3), 0.8f, 0.6f, 1.0f, 1.0f});
    auto parked = make<fx::Resonator>({noteV(69), chordV(4), 0.8f, 0.6f, 0.0f, 1.0f});
    live->setParam(4, 0.0f);
    Stereo hit(N);
    hit.l[0] = 0.5f;
    const auto first = run(*live, hit);
    CHECK(live->period(0, 0) != live->period(1, 0));
    CHECK(first.l[0] != 0.0f);
    CHECK(first.r[0] == 0.0f);
    live->setParam(1, chordV(4)); // two shared intervals and one new third, plus the root
    const auto tail = run(*live, Stereo(40 * N));
    CHECK(std::all_of(tail.r.begin(), tail.r.end(), [](float s) { return s == 0.0f; }));
    CHECK(std::any_of(tail.l.begin(), tail.l.end(), [](float s) { return s != 0.0f; }));
    for (int ch = 0; ch < 2; ++ch)
        for (int v = 0; v < fx::Resonator::kVoices; ++v)
            REQUIRE(live->period(ch, v) == parked->period(ch, v));

    // Clear only the delay rings. The live tuning must already match the reset design.
    live->setOption(fx::kClearState, 1);
    Stereo stereo(16 * N);
    stereo.l[0] = 0.25f;
    stereo.r[2] = -0.5f;
    const auto a = run(*live, stereo), b = run(*parked, stereo);
    REQUIRE(a.l == b.l);
    REQUIRE(a.r == b.r);
}
