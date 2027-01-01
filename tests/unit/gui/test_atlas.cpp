// The offline glyph atlases (resources/atlas, gui/render/GlyphAtlas.h): every shipped scale loads; corrupt,
// truncated, foreign or other-scale files are rejected and leave the atlas unchanged; the tables cover the charset
// (gui/render/Charset.h) with '?' for code points outside it; text metrics are sane.
#include "unit/gui/RenderFixtures.h"

#include "base/os/Thread.h"
#include "gui/render/Charset.h"
#include "gui/render/GlyphAtlas.h"

#include <catch_amalgamated.hpp>

#include <cmath>
#include <cstdio>
#include <fstream>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

namespace
{
std::vector<char> readAll(const std::string& p)
{
    std::ifstream f(p, std::ios::binary);
    std::ostringstream text;
    text << f.rdbuf();
    const std::string bytes = std::move(text).str();
    return {bytes.begin(), bytes.end()};
}
std::string writeTemp(const std::vector<char>& bytes, const char* name)
{
    const std::string p = std::string(APP_ARTIFACT_DIR) + "/" + name;
    std::ofstream(p, std::ios::binary).write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    return p;
}
} // namespace

TEST_CASE("render atlas: every shipped scale loads with the charset and sane metrics", "[render][atlas]")
{
    for (const float scale : gui::GlyphAtlas::kScales)
    {
        INFO("scale " << scale);
        const auto& a = rendertest::atlas(scale);
        CHECK(a.scale() == scale);
        CHECK(a.width() == (scale < 0.8f ? 1024 : 2048));
        CHECK(a.glyphCount() > 3000);
        for (int s = 0; s < static_cast<int>(gui::TextStyleId::Count); ++s)
        {
            const auto st = static_cast<gui::TextStyleId>(s);
            const auto& m = a.metrics(st);
            CHECK(m.sizePx > 8.0f * scale);
            CHECK(m.ascent > 0.0f);
            CHECK(m.xHeight > 0.0f);
            for (char32_t cp = 0x21; cp < 0x7F; ++cp) // printable ASCII: real glyphs with ink, distinct from '?'
            {
                const auto* g = a.find(st, cp);
                CHECK(g->advance > 0.0f);
                if (cp != U'?')
                    CHECK(g != a.find(st, U'?'));
            }
            for (char32_t cp : gui::fonts::kSymbols)
                CHECK(a.find(st, cp) != a.find(st, 0x1F600)); // every symbol present (U+1F600 is not: falls back)
            CHECK(a.find(st, 0x1F600) == a.find(st, U'?'));
        }
        for (const auto style : {gui::TextStyleId::Body, gui::TextStyleId::ClassicTitle, gui::TextStyleId::CloudPopTitle})
        {
            const auto kern = a.kerning(style, U'A', U'V');
            CHECK(kern < 0);
            CHECK(a.kerning(style, U'T', U'o') < 0);
            const float plain = a.find(style, U'A')->advance + a.find(style, U'V')->advance;
            CHECK(a.measure(style, "AV") == Catch::Approx(plain + kern));
            CHECK(rendertest::atlas(scale, rendertest::v1AtlasDir()).kerning(style, U'A', U'V') == 0);
        }
        CHECK(a.measure(gui::TextStyleId::CloudPopLabel, "III") < a.measure(gui::TextStyleId::CloudPopLabel, "WWW"));
        CHECK(a.measure(gui::TextStyleId::CloudPopTitle, "Home") != a.measure(gui::TextStyleId::Title, "Home"));
        CHECK(a.measure(gui::TextStyleId::CloudPopValue, "100.0") == a.measure(gui::TextStyleId::CloudPopValue, "119.9"));
        CHECK(a.measure(gui::TextStyleId::NoirLabel, "III") == a.measure(gui::TextStyleId::NoirLabel, "WWW"));
        CHECK(a.measure(gui::TextStyleId::NoirTitle, "III") < a.measure(gui::TextStyleId::NoirTitle, "WWW"));
        CHECK(a.measure(gui::TextStyleId::NoirDisplay, "11") == a.measure(gui::TextStyleId::NoirDisplay, "88"));
        const auto legacyDir = rendertest::v1AtlasDir();
        const auto& legacy = rendertest::atlas(scale, legacyDir);
        CHECK(legacy.find(gui::TextStyleId::CloudPopLabel, U'A') == legacy.find(gui::TextStyleId::Label, U'A'));
        CHECK(legacy.find(gui::TextStyleId::NoirDisplay, U'2') == legacy.find(gui::TextStyleId::Display, U'2'));
        CHECK(a.measure(gui::TextStyleId::ClassicValue, "100") < a.measure(gui::TextStyleId::Value, "100"));
        CHECK(a.measure(gui::TextStyleId::ClassicValue, "100") == a.measure(gui::TextStyleId::ClassicValue, "119"));
        CHECK(a.measure(gui::TextStyleId::ClassicValue, "11:11") == a.measure(gui::TextStyleId::ClassicValue, "99:99"));
    }
}

namespace
{
struct Edge
{
    float ideal; // the bitmap's left edge as the font places it
    int x;       // where layout() draws it
};
// Each inked glyph of `s` from a pen at `pen`: the font's edge, worked out here from the advances and pairs, and the
// pixel layout() picks.
std::vector<Edge> edgesOf(const gui::GlyphAtlas& a, gui::TextStyleId style, std::string_view s, float start)
{
    std::vector<Edge> out;
    float pen = start;
    char32_t previous = 0;
    for (std::size_t i = 0; i < s.size();)
    {
        const auto cp = gui::nextCodepoint(s, i);
        pen += a.kerning(style, previous, cp);
        previous = cp;
        const auto& g = *a.find(style, cp);
        if (g.w != 0)
            out.push_back({pen + g.left, 0});
        pen += g.advance;
    }
    std::size_t k = 0;
    a.layout(style, s, start, 0.0f, [&](const gui::GlyphAtlas::Glyph&, int x) {
        if (k < out.size())
            out[k].x = x;
        ++k;
    });
    REQUIRE(k == out.size());
    return out;
}
} // namespace

TEST_CASE("render atlas: text stays on whole pixels with the gaps between letters even", "[render][atlas]")
{
    // Rounding each letter on its own put neighbouring gaps up to a pixel apart at the unit's sizes ("S MPL",
    // "Clo ck"); drawing letters between pixels blurred them. layout() keeps every letter on a whole pixel no more than
    // a pixel from the font's place, and fits the run so a gap is rarely off by more than half a pixel.
    using gui::TextStyleId;
    constexpr std::string_view kTexts[] = {"13 SMPL OFF",   "Quantize, song, metronome", "Clock source, Pro DJ Link",
                                           "MOTION RECORD", "ANALOG FILTER SETTING",     "Hat_Closed_01 Snare_01",
                                           "RETRIGGER SPD", "BAR:BEAT:STEP 001:01:01"};
    for (const float scale : gui::GlyphAtlas::kScales)
    {
        CAPTURE(scale);
        const auto& a = rendertest::atlas(scale);
        double squares = 0, worst = 0;
        int gaps = 0, wide = 0;
        for (const auto style : {TextStyleId::ClassicCaption, TextStyleId::ClassicLabel, TextStyleId::Caption,
                                 TextStyleId::Label, TextStyleId::Body, TextStyleId::ClassicTitle})
            for (const auto text : kTexts)
                for (int phase = 0; phase < 16; ++phase)
                {
                    const auto edges = edgesOf(a, style, text, 10.0f + static_cast<float>(phase) / 16.0f);
                    REQUIRE(edges.size() > 3);
                    for (std::size_t k = 0; k < edges.size(); ++k)
                    {
                        CAPTURE(text, static_cast<int>(style), phase, k);
                        CHECK(std::abs(static_cast<float>(edges[k].x) - edges[k].ideal) <= 1.0f);
                        if (k == 0)
                            continue;
                        const double error =
                            static_cast<double>((edges[k].x - edges[k - 1].x) - (edges[k].ideal - edges[k - 1].ideal));
                        squares += error * error;
                        worst = std::max(worst, std::abs(error));
                        wide += std::abs(error) > 0.5 ? 1 : 0;
                        ++gaps;
                    }
                }
        // Rounding each edge on its own: worst about 0.99 px, rms 0.41, a quarter of the gaps off by more than 0.5.
        CHECK(worst <= 0.8);
        CHECK(std::sqrt(squares / gaps) <= 0.33);
        CHECK(wide * 10 <= gaps);
    }
}

TEST_CASE("render atlas: v1's atlases place every letter at its nearest whole pixel, as v1 drew them", "[render][atlas]")
{
    const auto dir = rendertest::v1AtlasDir();
    const auto& v1 = rendertest::atlas(0.625f, dir);
    for (int phase = 0; phase < 8; ++phase)
        for (const auto& e : edgesOf(v1, gui::TextStyleId::Label, "13 SMPL OFF ISO", 10.1f + static_cast<float>(phase) / 8))
            CHECK(e.x == static_cast<int>(std::lround(e.ideal)));
}

TEST_CASE("render atlas: corrupt, truncated, foreign and other-scale files are rejected", "[render][atlas]")
{
    const std::string good = rendertest::atlasDir() + "/" + gui::GlyphAtlas::fileName(0.625f);
    CHECK(gui::GlyphAtlas::fileName(0.625f) == "atlas-inter-4.1-0.625.bin");
    CHECK(gui::GlyphAtlas::fileName(1.0f) == "atlas-inter-4.1-1.bin");
    const auto bytes = readAll(good);
    REQUIRE(bytes.size() > 1000);
    std::string error;
    gui::GlyphAtlas a;
    CHECK_FALSE(a.load(good, 1.0f, error)); // written for 0.625
    CHECK_FALSE(a.loaded());
    CHECK_FALSE(a.load(rendertest::atlasDir() + "/missing.bin", 0.625f, error));
    auto flipped = bytes;
    flipped[flipped.size() / 2] = static_cast<char>(flipped[flipped.size() / 2] ^ 1);
    CHECK_FALSE(a.load(writeTemp(flipped, "atlas-flipped.bin"), 0.625f, error));
    CHECK(error.find("checksum") != std::string::npos);
    auto cut = bytes;
    cut.resize(cut.size() / 3);
    CHECK_FALSE(a.load(writeTemp(cut, "atlas-cut.bin"), 0.625f, error));
    auto foreign = bytes;
    foreign[0] = 'X';
    CHECK_FALSE(a.load(writeTemp(foreign, "atlas-foreign.bin"), 0.625f, error));
    CHECK_FALSE(a.load(writeTemp({}, "atlas-empty.bin"), 0.625f, error));
    CHECK_FALSE(a.loaded());
    REQUIRE(a.load(good, 0.625f, error));
    CHECK(a.loaded());
    CHECK(a.describe().find("1024x" + std::to_string(a.height()) + " inter-4.1") == 0);
}

TEST_CASE("atlas: loadBytes reads an atlas from memory; a desktop build carries none built in", "[gui][atlas]")
{
    const std::string path = std::string(APP_SOURCE_DIR) + "/resources/atlas/" + gui::GlyphAtlas::fileName(0.625f);
    std::FILE* f = std::fopen(path.c_str(), "rb");
    REQUIRE(f != nullptr);
    std::vector<unsigned char> bytes;
    unsigned char buf[65536];
    for (std::size_t n; (n = std::fread(buf, 1, sizeof buf, f)) > 0;)
        bytes.insert(bytes.end(), buf, buf + n);
    std::fclose(f);
    gui::GlyphAtlas a;
    std::string error;
    REQUIRE(a.loadBytes(bytes, 0.625f, "memory", error));
    CHECK(a.scale() == 0.625f);
    CHECK(a.find(gui::TextStyleId::Body, U'A') != nullptr);
    // The start loads it on a worker thread, which has a small stack.
    gui::GlyphAtlas onWorker;
    bool loaded = false;
    auto worker = base::os::Thread::start({}, [&] {
        std::string workerError;
        loaded = onWorker.loadBytes(bytes, 0.625f, "memory", workerError);
    });
    REQUIRE(worker);
    worker.value().join();
    CHECK(loaded);
    CHECK(onWorker.glyphCount() == a.glyphCount());
    gui::GlyphAtlas b;
    CHECK_FALSE(b.loadBytes(std::span(bytes).first(bytes.size() - 1), 0.625f, "memory", error)); // truncated
    CHECK(gui::GlyphAtlas::embedded(1.0f).empty());
#if ! APP_PLATFORM_imx6
    CHECK(gui::GlyphAtlas::embedded(0.625f).empty());
    CHECK_FALSE(b.loadFrom("/nonexistent", 0.625f, error));
#endif
}
