// WAVEFORM STYLE (UTILITY › DISPLAY, gui/widgets/WaveformEditor.h WaveLook): STANDARD is the default and draws the
// columns as before; TWO TONE (from tristantinus's SP-16 APP) draws the peak envelope in the muted tone and the ± RMS
// loudness band in the strong tone, exact from the overview's power pyramid, with the band fading in from 4 to 16
// frames a column, the curve itself below 4, a minimum line and the tones mirrored on a light plot; the shell hands the
// setting to every waveform (PLAYBACK through UiContext), and LIVE SAMPLING's ring follows it too. A disabled card
// (a frozen track's PLUGIN card) keeps its waveform, in text-3.
#include "snapshot/Fixture.h"

#include "gui/screens/playback/SampleView.h"
#include "gui/screens/utility/SettingsList.h"
#include "gui/screens/utility/UtilityView.h"
#include "gui/widgets/ModuleCard.h"
#include "gui/widgets/RingView.h"
#include "gui/widgets/WaveformEditor.h"

#include <algorithm>
#include <cmath>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include <catch_amalgamated.hpp>

namespace
{
using gui::DrawCmd;
using gui::WaveLook;
using gui::WaveOverview;
using gui::WaveStyle;

// A mono test sample and its pyramid as the library builds it (64-frame bins, 4× coarser per level; min, max and the
// bins' mean square), with or without the bins' power and the samples behind them. `bits` 16 or 24: the samples are
// held as 16-bit values or packed 24-bit ones (16- / 24-bit sample memory), x their exact float reading.
struct Sample
{
    std::vector<float> x;
    std::vector<std::int16_t> x16;
    std::vector<std::uint8_t> x24; // three bytes a value, little-endian
    std::vector<std::vector<float>> mins, maxs, power;
    std::vector<WaveOverview::Level> levels;
    const void* ch[1] {};
    WaveOverview o;

    explicit Sample(std::vector<float> samples, bool withPower = true, bool withSamples = true, int bits = 0)
        : x(std::move(samples))
    {
        const auto frames = static_cast<std::int64_t>(x.size());
        if (bits == 16)
            for (auto& v : x)
            {
                const auto q = static_cast<std::int16_t>(std::clamp(std::lround(v * 32768.0f), -32768L, 32767L));
                x16.push_back(q);
                v = static_cast<float>(q) / 32768.0f;
            }
        if (bits == 24)
            for (auto& v : x)
            {
                const auto q = std::clamp(std::lround(v * 8388608.0f), -8388608L, 8388607L);
                const auto u = static_cast<std::uint32_t>(q);
                x24.insert(x24.end(), {static_cast<std::uint8_t>(u), static_cast<std::uint8_t>(u >> 8),
                                       static_cast<std::uint8_t>(u >> 16)});
                v = static_cast<float>(q) / 8388608.0f;
            }
        std::int64_t fpb = 64;
        auto bins = static_cast<std::size_t>((frames + 63) / 64);
        for (; bins > 0; fpb *= 4)
        {
            std::vector<float> lo(bins), hi(bins), pw(bins);
            for (std::size_t b = 0; b < bins; ++b)
            {
                const auto a = static_cast<std::int64_t>(b) * fpb, e = std::min(frames, a + fpb);
                lo[b] = 2;
                hi[b] = -2;
                double sum = 0;
                for (auto i = a; i < e; ++i)
                {
                    const float v = x[static_cast<std::size_t>(i)];
                    lo[b] = std::min(lo[b], v);
                    hi[b] = std::max(hi[b], v);
                    sum += static_cast<double>(v) * static_cast<double>(v);
                }
                pw[b] = static_cast<float>(sum / static_cast<double>(e - a));
            }
            mins.push_back(std::move(lo));
            maxs.push_back(std::move(hi));
            power.push_back(std::move(pw));
            if (bins == 1)
                break;
            bins = (bins + 3) / 4;
        }
        fpb = 64;
        for (std::size_t k = 0; k < mins.size(); ++k, fpb *= 4)
            levels.push_back({mins[k].data(), maxs[k].data(), static_cast<std::int64_t>(mins[k].size()),
                              static_cast<double>(fpb), withPower ? power[k].data() : nullptr});
        ch[0] = bits == 16   ? static_cast<const void*>(x16.data())
                : bits == 24 ? static_cast<const void*>(x24.data())
                             : static_cast<const void*>(x.data());
        o.levels = levels;
        o.frames = frames;
        if (withSamples)
        {
            o.data = ch;
            o.int16 = bits == 16;
            o.int24 = bits == 24;
            o.channels = 1;
        }
    }
    Sample(const Sample&) = delete;
    Sample& operator= (const Sample&) = delete;
};

std::vector<float> sine(std::size_t n, float amplitude, int period)
{
    std::vector<float> x(n);
    for (std::size_t i = 0; i < n; ++i)
        x[i] = amplitude * std::sin(6.2831853f * static_cast<float>(i % static_cast<std::size_t>(period)) /
                                    static_cast<float>(period));
    return x;
}

std::vector<float> alternating(std::size_t n, float amplitude) // + − + −: every column holds ± amplitude, RMS = it
{
    std::vector<float> x(n);
    for (std::size_t i = 0; i < n; ++i)
        x[i] = i % 2 == 0 ? amplitude : -amplitude;
    return x;
}

std::vector<const DrawCmd*> fills(const gui::DrawList& dl, std::uint32_t argb)
{
    std::vector<const DrawCmd*> out;
    for (const auto& c : dl.commands())
        if (c.op == DrawCmd::Op::Fill && c.argb == argb)
            out.push_back(&c);
    return out;
}

constexpr std::uint32_t kInk = 0xFF4080C0u;
constexpr float kCy = 200, kH = 100;
const WaveLook kTwoTone {WaveStyle::TwoTone, 0.012f, false};
} // namespace

TEST_CASE("wave style: the setting is STANDARD by default, TWO TONE its other choice, under DISPLAY",
          "[snapshot][wavestyle]")
{
    namespace u = gui::screens::utility;
    const auto* s = u::findSetting("ui.waveStyle");
    REQUIRE(s != nullptr);
    CHECK(s->defaultValue == 0.0f);
    CHECK(s->column.label == "WAVEFORM STYLE");
    char text[16];
    s->column.formatValue(0, text, sizeof text);
    CHECK(std::string(text) == "STANDARD");
    s->column.formatValue(1, text, sizeof text);
    CHECK(std::string(text) == "TWO TONE");
    CHECK(s->column.maxValue == 1.0f);
    snapshot::TableSource values;
    const u::UtilityView desktop {};
    const auto rows = u::rowLabels("utility.display", values, &desktop);
    CHECK(std::find(rows.begin(), rows.end(), "WAVEFORM STYLE") != rows.end());
    gui::FocusState focus;
    const gui::TextMeasure measure = &snapshot::measure;
    const gui::UiContext ctx {gui::theme::palette(), measure, 0, focus};
    CHECK(ctx.waveStyle == WaveStyle::Standard); // a context nobody set draws as before
}

TEST_CASE("wave style: the tones of a colour, mirrored on a light plot, in every theme", "[snapshot][wavestyle]")
{
    std::uint32_t muted = 0, strong = 0;
    gui::waveTones(kInk, false, muted, strong);
    CHECK(muted == 0xFF23466Au);  // × 0.55
    CHECK(strong == 0xFF6FBFFFu); // × 1.25 + 0.12, clipped
    gui::waveTones(0x80BF7F3Fu, true, muted, strong); // the ink's mirror image on a light plot; its alpha kept
    CHECK(muted == 0x80DCB995u);
    CHECK(strong == 0x80904000u);
    gui::FocusState focus;
    const gui::TextMeasure measure = &snapshot::measure;
    for (const auto skin :
         {gui::theme::Skin::Dark, gui::theme::Skin::Light, gui::theme::Skin::DriftOS, gui::theme::Skin::Classic})
    {
        INFO(static_cast<int>(skin));
        gui::UiContext ctx {gui::theme::palette(skin), measure, 0, focus};
        CHECK(WaveLook::of(ctx, 0.03f).style == WaveStyle::Standard);
        ctx.waveStyle = WaveStyle::TwoTone;
        const auto look = WaveLook::of(ctx, 0.03f);
        CHECK(look.style == WaveStyle::TwoTone);
        CHECK(look.minHalf == 0.03f);
        CHECK(look.lightPlot == (skin == gui::theme::Skin::Light)); // only LIGHT's plot is light
    }
}

TEST_CASE("wave style: TWO TONE draws the envelope muted and the RMS band strong; STANDARD is unchanged",
          "[snapshot][wavestyle]")
{
    const Sample s(sine(64 * 256, 0.8f, 64)); // each 256-frame column holds four whole cycles: RMS = 0.8 / √2
    const double frames = static_cast<double>(s.o.frames);
    std::uint32_t muted = 0, strong = 0;
    gui::waveTones(kInk, false, muted, strong);

    gui::DrawList standard, standardLook;
    gui::WaveformEditor::drawColumns(standard, s.o, 0, frames, 64, 10, 3, 1.8f, kCy, kH, 0, s.o.frames, kInk);
    gui::WaveformEditor::drawColumns(standardLook, s.o, 0, frames, 64, 10, 3, 1.8f, kCy, kH, 0, s.o.frames, kInk,
                                     WaveLook {});
    REQUIRE(fills(standard, kInk).size() == 64);
    CHECK(fills(standard, muted).empty());
    CHECK(fills(standard, strong).empty());
    REQUIRE(standardLook.commands().size() == standard.commands().size());
    for (std::size_t i = 0; i < standard.commands().size(); ++i)
    {
        const auto &a = standardLook.commands()[i], &b = standard.commands()[i];
        CHECK(a.rect.x == b.rect.x);
        CHECK(a.rect.y == b.rect.y);
        CHECK(a.rect.w == b.rect.w);
        CHECK(a.rect.h == b.rect.h);
        CHECK(a.radius == b.radius);
        CHECK(a.argb == b.argb);
    }

    for (const bool exact : {true, false}) // with the samples (the exact pyramid walk) and from the levels alone
    {
        INFO("exact " << exact);
        const Sample t(sine(64 * 256, 0.8f, 64), true, exact);
        gui::DrawList dl;
        gui::WaveformEditor::drawColumns(dl, t.o, 0, frames, 64, 10, 3, 1.8f, kCy, kH, 0, t.o.frames, kInk, kTwoTone);
        const auto body = fills(dl, muted), band = fills(dl, strong);
        REQUIRE(body.size() == 64);
        REQUIRE(band.size() == 64);
        CHECK(fills(dl, kInk).empty());
        const float rms = 0.8f / std::sqrt(2.0f);
        for (std::size_t i = 0; i < 64; ++i)
        {
            const auto& b = *body[i];
            const auto& c = *band[i];
            CHECK(b.rect.x == 10 + 3 * static_cast<float>(i)); // contiguous columns, a pitch wide, square
            CHECK(b.rect.w == 3);
            CHECK(b.radius == 0);
            CHECK(c.rect.x == b.rect.x);
            CHECK(c.rect.w == 3);
            CHECK(b.rect.y == Catch::Approx(kCy - 0.8f * kH).margin(0.05));
            CHECK(b.rect.h == Catch::Approx(1.6f * kH).margin(0.1));
            CHECK(c.rect.y == Catch::Approx(kCy - rms * kH).margin(0.01));
            CHECK(c.rect.h == Catch::Approx(2 * rms * kH).margin(0.02));
        }
    }

    const Sample bare(sine(64 * 256, 0.8f, 64), false, false); // an overview without power: the envelope only
    gui::DrawList dl;
    gui::WaveformEditor::drawColumns(dl, bare.o, 0, frames, 64, 10, 3, 1.8f, kCy, kH, 0, bare.o.frames, kInk, kTwoTone);
    CHECK(fills(dl, muted).size() == 64);
    CHECK(fills(dl, strong).empty());
}

TEST_CASE("wave style: a sample on the drive is drawn from its levels down to 64 frames a column", "[snapshot][wavestyle]")
{
    const Sample s(sine(64 * 1024, 0.8f, 64));
    const std::vector<float> silence(s.x.size()); // what reading the drive gives here: it shows which one was drawn
    const void* raw[1] {silence.data()};
    WaveOverview o = s.o;
    o.data = raw;
    o.onDrive = true;
    o.levels = std::span<const WaveOverview::Level>(s.levels).subspan(1); // a long one: no bins of 64 frames
    REQUIRE(o.levels.front().framesPerBin == 256);
    const auto heights = [&](double framesPerColumn, const WaveLook& look, std::uint32_t colour) {
        gui::DrawList dl;
        gui::WaveformEditor::drawColumns(dl, o, 0, framesPerColumn * 64, 64, 0, 3, 1.8f, kCy, kH, 0, o.frames, kInk, look);
        std::vector<float> out;
        for (const auto* c : fills(dl, colour))
            out.push_back(c->rect.h);
        return out;
    };
    std::uint32_t muted = 0, strong = 0;
    gui::waveTones(kInk, false, muted, strong);
    for (const double per : {64.0, 100.0, 256.0, 1000.0})
    {
        INFO("frames a column " << per);
        const auto columns = heights(per, WaveLook {}, kInk);
        REQUIRE(columns.size() == 64);
        CHECK(std::all_of(columns.begin(), columns.end(), [](float h) { return h > 1.59f * kH; }));
        const auto band = heights(per, kTwoTone, strong);
        REQUIRE(band.size() == 64);
        CHECK(std::all_of(band.begin(), band.end(), [](float h) { return h > 1.1f * kH && h < 1.2f * kH; }));
    }
    const auto close = heights(63.0, WaveLook {}, kInk);
    REQUIRE(close.size() == 64);
    CHECK(std::all_of(close.begin(), close.end(), [](float h) { return h < 0.1f * kH; }));
}

TEST_CASE("wave style: the band is exact where columns cut bins, fades in from 4 to 16 frames, the curve below 4",
          "[snapshot][wavestyle]")
{
    // A level that changes every 300 frames (never on a bin edge): the band of every column is the RMS of its frames.
    std::vector<float> x(48000);
    for (std::size_t i = 0; i < x.size(); ++i)
        x[i] = (0.1f + 0.08f * static_cast<float>((i / 300) % 10)) * (i % 2 == 0 ? 1.0f : -1.0f);
    std::uint32_t muted = 0, strong = 0;
    gui::waveTones(kInk, false, muted, strong);
    const double f0 = 1234.5, f1 = 41234.5;
    const int columns = 137; // ≈ 292 frames a column, against 64-frame bins and 4× levels
    const double per = (f1 - f0) / columns;
    for (const bool exact : {true, false})
    {
        INFO("exact " << exact);
        const Sample s(x, true, exact);
        gui::DrawList dl;
        gui::WaveformEditor::drawColumns(dl, s.o, f0, f1, columns, 0, 3, 1.8f, kCy, kH, 0, s.o.frames, kInk, kTwoTone);
        const auto band = fills(dl, strong);
        REQUIRE(band.size() == static_cast<std::size_t>(columns));
        if (! exact)
            continue; // the levels alone: the bins the column touches (checked above on whole bins)
        const auto trace = [&](double t) // the straight line between samples, as the envelope reads a column's ends
        {
            const auto j = static_cast<std::size_t>(t);
            return x[j] + (x[j + 1] - x[j]) * static_cast<float>(t - static_cast<double>(j));
        };
        int clipped = 0;
        for (int i = 0; i < columns; ++i)
        {
            const double a = f0 + per * i, b = a + per;
            const auto i0 = static_cast<std::size_t>(std::ceil(a)), i1 = static_cast<std::size_t>(std::ceil(b));
            double sum = 0;
            float lo = std::min(trace(a), trace(b)), hi = std::max(trace(a), trace(b));
            for (auto k = i0; k < i1; ++k)
            {
                sum += static_cast<double>(x[k]) * static_cast<double>(x[k]);
                lo = std::min(lo, x[k]);
                hi = std::max(hi, x[k]);
            }
            const auto rms = static_cast<float>(std::sqrt(sum / static_cast<double>(i1 - i0)));
            // ± RMS about the centre line, clipped to the envelope (a column holding a single frame of a louder
            // stretch has an envelope lopsided towards that frame's sign)
            clipped += rms > hi || rms > -lo ? 1 : 0;
            INFO("column " << i);
            CHECK(band[static_cast<std::size_t>(i)]->rect.h ==
                  Catch::Approx((std::min(hi, rms) + std::min(-lo, rms)) * kH).margin(1e-3));
        }
        CHECK(clipped > 0); // the signal does exercise the clip
        CHECK(clipped < columns / 4);
    }

    const Sample t(alternating(64 * 64, 0.6f)); // an envelope of ± 0.6 in every column, RMS 0.6
    const auto bands = [&](double frames, std::size_t& bodies)
    {
        gui::DrawList dl;
        gui::WaveformEditor::drawColumns(dl, t.o, 0, frames, 64, 0, 3, 1.8f, kCy, kH, 0, t.o.frames, kInk, kTwoTone);
        bodies = fills(dl, muted).size();
        std::vector<float> h;
        for (const auto* c : fills(dl, strong))
            h.push_back(c->rect.h);
        return h;
    };
    std::size_t bodies = 0;
    auto h = bands(64.0 * 10, bodies); // 10 frames a column: the band at half
    REQUIRE(h.size() == 64);
    CHECK(bodies == 64);
    for (const float v : h)
        CHECK(v == Catch::Approx(2 * 0.6f * 0.5f * kH).margin(1e-3));
    h = bands(64.0 * 16, bodies); // 16: the whole band, which covers the envelope
    REQUIRE(h.size() == 64);
    CHECK(bodies == 0);
    for (const float v : h)
        CHECK(v == Catch::Approx(2 * 0.6f * kH).margin(1e-3));
    h = bands(64.0 * 4, bodies); // 4: none yet
    CHECK(h.empty());
    CHECK(bodies == 64);

    const Sample curve(sine(64 * 64, 0.8f, 64));
    gui::DrawList dl;
    gui::WaveformEditor::drawColumns(dl, curve.o, 0, 128, 64, 0, 3, 1.8f, kCy, kH, 0, curve.o.frames, kInk,
                                     kTwoTone); // 2 frames a column: the curve itself, strong
    CHECK(fills(dl, muted).empty());
    CHECK(fills(dl, strong).size() == 64);
}

TEST_CASE("wave style: TWO TONE draws a 16- or 24-bit sample exactly as its float reading", "[snapshot][wavestyle]")
{
    const int bits = GENERATE(16, 24);
    INFO(bits << "-bit");
    // The level changes every 300 frames, so the columns' ragged edges read the raw frames (rawSpan, rawPower).
    std::vector<float> x(48000);
    for (std::size_t i = 0; i < x.size(); ++i)
        x[i] = (0.1f + 0.08f * static_cast<float>((i / 300) % 10)) * (i % 2 == 0 ? 1.0f : -1.0f);
    const Sample held(x, true, true, bits);
    const Sample twin(held.x, true, true, 0);
    std::uint32_t muted = 0, strong = 0;
    gui::waveTones(kInk, false, muted, strong);
    gui::DrawList a, b;
    gui::WaveformEditor::drawColumns(a, held.o, 1234.5, 41234.5, 137, 0, 3, 1.8f, kCy, kH, 0, held.o.frames, kInk,
                                     kTwoTone);
    gui::WaveformEditor::drawColumns(b, twin.o, 1234.5, 41234.5, 137, 0, 3, 1.8f, kCy, kH, 0, twin.o.frames, kInk,
                                     kTwoTone);
    REQUIRE(fills(a, strong).size() == 137);
    REQUIRE(a.commands().size() == b.commands().size());
    for (std::size_t i = 0; i < a.commands().size(); ++i)
    {
        const auto& p = a.commands()[i];
        const auto& q = b.commands()[i];
        INFO("command " << i);
        CHECK(p.op == q.op);
        CHECK(p.argb == q.argb);
        CHECK(p.rect.x == q.rect.x);
        CHECK(p.rect.y == q.rect.y);
        CHECK(p.rect.w == q.rect.w);
        CHECK(p.rect.h == q.rect.h);
    }
}

TEST_CASE("wave style: a silent column is the minimum line; outside START … END both tones dim to 35 %",
          "[snapshot][wavestyle]")
{
    std::uint32_t muted = 0, strong = 0;
    gui::waveTones(kInk, false, muted, strong);
    const WaveLook look {WaveStyle::TwoTone, 0.03f, false};
    const Sample s(std::vector<float>(64 * 64, 0.0f));
    gui::DrawList dl;
    gui::WaveformEditor::drawColumns(dl, s.o, 0, 64 * 64, 32, 0, 2, 1.2f, kCy, kH, 0, 64 * 32, kInk, look);
    const auto lit = fills(dl, muted), dim = fills(dl, gui::theme::withOpacity(muted, 0.35f));
    REQUIRE(lit.size() == 16);
    REQUIRE(dim.size() == 16);
    for (const auto* c : lit)
    {
        CHECK(c->rect.y == Catch::Approx(kCy - 0.03f * kH));
        CHECK(c->rect.h == Catch::Approx(0.06f * kH));
    }
    CHECK(fills(dl, strong).empty()); // no loudness, no band

    const Sample loud(sine(64 * 64, 0.5f, 64));
    gui::DrawList d2;
    gui::WaveformEditor::drawColumns(d2, loud.o, 0, 64 * 64, 32, 0, 2, 1.2f, kCy, kH, 64 * 16, 64 * 32, kInk, look);
    CHECK(fills(d2, strong).size() == 8);
    CHECK(fills(d2, gui::theme::withOpacity(strong, 0.35f)).size() == 24);
    CHECK(fills(d2, muted).size() == 8);
    CHECK(fills(d2, gui::theme::withOpacity(muted, 0.35f)).size() == 24);
}

TEST_CASE("wave style: PLAYBACK's editor follows the setting through the shell", "[snapshot][wavestyle]")
{
    const Sample s(sine(44100, 0.7f, 100));
    gui::screens::SampleViews samples;
    samples.tracks[0] = {&s.o, s.o.frames, 44100, "sine"};
    const auto columns = [&](int style)
    {
        snapshot::ShellFixture fx;
        fx.views["samples"] = &samples;
        fx.values.set("ui.waveStyle", 0, static_cast<float>(style));
        fx.shell->state().selectedTrack = 1;
        REQUIRE(fx.shell->open("track.playback"));
        const auto& dl = fx.settle();
        const auto e = gui::WaveformEditor::kEditor;
        int square = 0, round = 0;
        for (const auto& c : dl.commands())
            if (c.op == DrawCmd::Op::Fill && c.rect.x >= e.x && c.rect.x < e.x + e.w && c.rect.y >= e.y &&
                c.rect.y < e.y + e.h)
            {
                square += c.rect.w == 3 && c.radius == 0 ? 1 : 0;  // TWO TONE's columns
                round += c.rect.w == 1.8f && c.radius > 0 ? 1 : 0; // STANDARD's (DARK)
            }
        return std::pair {square, round};
    };
    const auto standard = columns(0), twoTone = columns(1);
    CHECK(standard.second > 250);
    CHECK(twoTone.first >= standard.first + 250); // the editor's other square fills (its markers) are in both
    CHECK(twoTone.second == 0);
}

TEST_CASE("wave style: LIVE SAMPLING's ring draws the input in TWO TONE too", "[snapshot][wavestyle]")
{
    base::capture::CaptureRing ring;
    REQUIRE(ring.allocate(1 << 18));
    const auto x = sine(2520 * 20, 0.8f, 63); // 20 columns at 120 BPM (2,520 frames a column), whole cycles each
    for (std::size_t i = 0; i < x.size(); i += 2520)
        ring.write(x.data() + i, x.data() + i, 2520);
    gui::RingView view;
    gui::LiveSamplingFeed feed;
    feed.ring = &ring;
    feed.playing = true;
    view.setFeed(feed);
    view.update();
    REQUIRE(view.framesPerColumn() == 2520.0);
    gui::FocusState focus;
    const gui::TextMeasure measure = &snapshot::measure;
    const auto& p = gui::theme::palette(gui::theme::Skin::Dark);
    std::uint32_t muted = 0, strong = 0;
    gui::waveTones(p.text2, false, muted, strong);
    gui::UiContext ctx {p, measure, 0, focus};
    gui::DrawList standard;
    view.build(standard, ctx);
    CHECK(fills(standard, p.text2).size() == 20);
    CHECK(fills(standard, strong).empty());
    ctx.waveStyle = WaveStyle::TwoTone;
    gui::DrawList dl;
    view.build(dl, ctx);
    const auto band = fills(dl, strong);
    REQUIRE(band.size() == 20);
    CHECK(fills(dl, muted).size() == 20);
    CHECK(fills(dl, p.text2).empty());
    for (const auto* c : band)
    {
        CHECK(c->rect.w == 3);
        CHECK(c->rect.h == Catch::Approx(2 * 0.8f / std::sqrt(2.0f) * 140 * 0.92f).margin(0.05));
    }
}

TEST_CASE("wave style: a disabled card keeps its waveform, in text-3 (a frozen track's print)", "[snapshot][wavestyle]")
{
    const Sample sample(sine(48000, 0.8f, 480));
    gui::FocusState focus;
    const gui::TextMeasure measure = &snapshot::measure;
    using gui::theme::Skin;
    const auto skin = GENERATE(Skin::Dark, Skin::Light, Skin::DriftOS, Skin::Classic);
    const auto& p = gui::theme::palette(skin);
    const gui::UiContext ctx{p, measure, 0, focus};
    gui::ModuleCardModel m;
    m.title = "FROZEN : Bass Station";
    m.thumb = gui::ModuleCardModel::Thumb::Wave;
    m.colour = kInk;
    m.wave = &sample.o;
    m.waveFrom = 0;
    m.waveTo = 48000;
    gui::DrawList rest, disabled;
    gui::ModuleCard::draw(rest, ctx, m);
    m.state = gui::ModuleCardModel::State::Disabled;
    gui::ModuleCard::draw(disabled, ctx, m);
    const auto columns = fills(rest, kInk).size();
    REQUIRE(columns > 0);
    CHECK(fills(rest, p.text3).empty());
    CHECK(fills(disabled, kInk).empty());
    CHECK(fills(disabled, p.text3).size() == columns);
    // Other thumbnails stay blank on a disabled card.
    m.thumb = gui::ModuleCardModel::Thumb::Lfo;
    gui::DrawList lfo;
    gui::ModuleCard::draw(lfo, ctx, m);
    CHECK(fills(lfo, kInk).empty());
}
