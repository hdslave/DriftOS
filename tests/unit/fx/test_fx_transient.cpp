// TRANSIENT (fx/effects/Transient.*; ported from tristantinus's SP-16 APP): neutral is bit-exact
// pass-through, ATTACK and SUSTAIN shape a drum hit's onset and body in both directions, the shaping is the same at
// every level, a steady tone is left alone, CLIP bounds the output, and zero in gives exactly zero out.
#include "unit/fx/FxTestUtil.h"

#include "fx/effects/Transient.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

using fx::Transient;

namespace
{
constexpr int N = base::kBlockFrames;
constexpr double kFs = 44100.0;

float amount(int a) // ATTACK / SUSTAIN −100 … +100 as the catalogue's step fraction
{
    return static_cast<float>(a + 100) / 200.0f;
}

Transient make(int attack, int sustain)
{
    Transient t;
    t.prepare(kFs, N);
    t.setParam(0, amount(attack));
    t.setParam(1, amount(sustain));
    t.reset();
    return t;
}

// A drum-like hit: 50 ms of silence, then a 150 Hz tone with a 2 ms rise and a 60 ms exponential decay.
std::vector<float> hit(float level, int blocks = 300)
{
    std::vector<float> x(static_cast<std::size_t>(blocks * N), 0.0f);
    const int start = static_cast<int>(0.05 * kFs);
    for (int i = start; i < static_cast<int>(x.size()); ++i)
    {
        const double t = (i - start) / kFs;
        const double env = std::min(1.0, t / 0.002) * std::exp(-t / 0.06);
        x[static_cast<std::size_t>(i)] = level * static_cast<float>(env * std::sin(6.283185307179586 * 150.0 * t));
    }
    return x;
}

std::vector<float> run(Transient& t, const std::vector<float>& in)
{
    std::vector<float> out(in.size());
    const auto ctx = fxtest::context(kFs);
    for (std::size_t b = 0; b + N <= in.size(); b += N)
    {
        float l[N], r[N];
        std::copy(in.begin() + static_cast<long>(b), in.begin() + static_cast<long>(b + N), l);
        std::copy(l, l + N, r);
        t.process(l, r, ctx);
        std::copy(l, l + N, out.begin() + static_cast<long>(b));
    }
    return out;
}

// Peak |x| over [a, b) seconds.
float peak(const std::vector<float>& x, double a, double b)
{
    float p = 0.0f;
    for (auto i = static_cast<std::size_t>(a * kFs); i < static_cast<std::size_t>(b * kFs) && i < x.size(); ++i)
        p = std::max(p, std::fabs(x[i]));
    return p;
}
float db(float a, float b)
{
    return 20.0f * std::log10(a / b);
}
} // namespace

TEST_CASE("fx.transient: neutral settings are bit-exact pass-through", "[fx][transient]")
{
    auto t = make(0, 0);
    const auto in = hit(0.7f);
    const auto out = run(t, in);
    CHECK(std::equal(in.begin(), in.end(), out.begin()));
}

TEST_CASE("fx.transient: ATTACK shapes the onset, SUSTAIN the body, both ways", "[fx][transient]")
{
    const auto in = hit(0.5f);
    auto neutral = make(0, 0), atkUp = make(100, 0), atkDown = make(-100, 0), susUp = make(0, 100),
         susDown = make(0, -100);
    const auto n = run(neutral, in), au = run(atkUp, in), ad = run(atkDown, in), su = run(susUp, in),
               sd = run(susDown, in);
    const double onset0 = 0.050, onset1 = 0.058, body0 = 0.120, body1 = 0.250;
    CHECK(db(peak(au, onset0, onset1), peak(n, onset0, onset1)) > 3.0f);
    CHECK(db(peak(ad, onset0, onset1), peak(n, onset0, onset1)) < -3.0f);
    CHECK(db(peak(su, body0, body1), peak(n, body0, body1)) > 3.0f);
    CHECK(db(peak(sd, body0, body1), peak(n, body0, body1)) < -3.0f);
}

TEST_CASE("fx.transient: the same shaping 20 dB lower; a steady tone is left alone", "[fx][transient]")
{
    auto loud = make(100, 0), quiet = make(100, 0);
    const auto hl = hit(0.5f), hq = hit(0.05f);
    const auto ol = run(loud, hl), oq = run(quiet, hq);
    const double a = 0.050, b = 0.058;
    CHECK(std::fabs(db(peak(ol, a, b), peak(hl, a, b)) - db(peak(oq, a, b), peak(hq, a, b))) < 0.5f);
    // a steady 150 Hz sine: after the detector settles, ATTACK and SUSTAIN at ±100 move it by under 0.1 dB
    std::vector<float> sine(static_cast<std::size_t>(80 * N));
    for (std::size_t i = 0; i < sine.size(); ++i)
        sine[i] = 0.3f * static_cast<float>(std::sin(6.283185307179586 * 150.0 * static_cast<double>(i) / kFs));
    for (int a2 : {-100, 100})
    {
        auto t = make(a2, a2);
        const auto o = run(t, sine);
        INFO("amount " << a2);
        CHECK(std::fabs(db(peak(o, 0.08, 0.11), peak(sine, 0.08, 0.11))) < 0.1f);
    }
}

TEST_CASE("fx.transient: CLIP bounds the output; zero in gives exactly zero out", "[fx][transient]")
{
    auto t = make(100, 100);
    t.setParam(3, 1.0f); // OUTPUT +15 dB
    t.setOption(Transient::kOptClip, 1);
    const auto o = run(t, hit(0.9f));
    CHECK(*std::max_element(o.begin(), o.end(), [](float a, float b) { return std::fabs(a) < std::fabs(b); }) <= 1.0f);
    std::vector<float> zeros(static_cast<std::size_t>(20 * N), 0.0f);
    auto fresh = make(50, -50);
    const auto z = run(fresh, zeros);
    CHECK(std::all_of(z.begin(), z.end(), [](float x) { return x == 0.0f; }));
    // after the hit has died away
    std::vector<float> tail = hit(0.9f, 40);
    tail.resize(static_cast<std::size_t>(400 * N), 0.0f);
    const auto after = run(t, tail);
    CHECK(std::all_of(after.end() - 10 * N, after.end(), [](float x) { return x == 0.0f; }));
}

TEST_CASE("fx.transient: CLIP edits follow both curves without a step or a first-hit fade", "[fx][transient]")
{
    auto t = make(0, 0);
    float l[N], r[N];
    const auto render = [&](float x) {
        std::fill_n(l, N, x);
        std::fill_n(r, N, -x);
        t.process(l, r, fxtest::context(kFs));
    };
    constexpr float input = 0.85f;
    t.setOption(Transient::kOptClip, 1);
    render(input);
    const float soft = l[0];
    REQUIRE(soft < input);
    CHECK(l[N - 1] == soft);
    for (int enabled : {0, 1})
    {
        t.setOption(Transient::kOptClip, enabled);
        render(input);
        CHECK(l[0] == (enabled ? input : soft));
        CHECK(l[N - 1] == (enabled ? soft : input));
        for (int i = 1; i < N; ++i)
        {
            REQUIRE(std::abs(l[i] - l[i - 1]) < 0.005f);
            REQUIRE(r[i] == -l[i]);
        }
    }
    t.setOption(Transient::kOptClip, 0);
    render(2.0f);
    t.setOption(Transient::kOptClip, 1);
    render(2.0f);
    for (int i = 0; i < N; ++i)
        REQUIRE((l[i] <= 1.0f && r[i] >= -1.0f));
    t.setOption(Transient::kOptClip, 0);
    render(input);
    t.setOption(Transient::kOptClip, 1);
    t.reset();
    render(input);
    CHECK(l[0] == soft);
}
