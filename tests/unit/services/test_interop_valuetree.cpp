// Container + tree codec (FMT-043; research docs/project-format.md "Container", "JUCE binary ValueTree encoding").
#include "services/interop/sp16/StepMatrix.h"
#include "services/interop/sp16/ValueTreeCodec.h"
#include "InteropFixtures.h"

#include <catch_amalgamated.hpp>
#include <zlib.h>

#include <algorithm>
#include <bit>
#include <functional>
#include <span>
#include <utility>
#include <vector>

using namespace services::interop::sp16;

namespace
{
std::vector<std::byte> b(std::initializer_list<int> v)
{
    std::vector<std::byte> out;
    for (int x : v)
        out.push_back(static_cast<std::byte>(x));
    return out;
}

Node sample()
{
    Node n;
    n.type = "Root7";
    n.props = {{"i", Var::ofInt(-5)},           {"t", Var::ofBool(true)},  {"f", Var::ofBool(false)},
               {"d", Var::ofDouble(131.0)},     {"s", Var::ofString("ünï")}, {"l", Var::ofInt64(1ll << 40)},
               {"v", Var {}},                   {"bin", Var::ofBinary(b({1, 2, 3}))},
               {"a", Var::ofArray({Var::ofString("None"), Var::ofDouble(0.4), Var::ofArray({})})}};
    Node c;
    c.type = "Child";
    n.children = {c, c};
    return n;
}

} // namespace

TEST_CASE("prj tree: compressed ints are minimal and keep the sign bit", "[services][interop]")
{
    Node n;
    n.type = "N";
    n.props = {{"a", Var::ofInt(0)}};
    const auto bytes = encodeTree(n);
    // "N\0" · count 1 (01 01) · "a\0" · var N=5 (01 05) · marker 1 · 00 00 00 00 · children 0 (00)
    CHECK(bytes == b({'N', 0, 1, 1, 'a', 0, 1, 5, 1, 0, 0, 0, 0, 0}));
    Node e;
    e.type = "E";
    CHECK(encodeTree(e) == b({'E', 0, 0, 0})); // 0 = the single byte 00
    // A negative compressed count is refused; a non-minimal one decodes and is counted.
    CHECK_FALSE(decodeTree(b({'E', 0, 0x81, 1, 0})));
    DecodeInfo info;
    auto r = decodeTree(b({'E', 0, 1, 0, 0}), {}, &info);
    REQUIRE(r);
    CHECK(info.nonMinimalInts == 1);
    CHECK_FALSE(decodeTree(b({'E', 0, 5, 0, 0, 0, 0, 0, 0}))); // length byte > 4
}

TEST_CASE("prj tree: every var type round-trips byte for byte and has JUCE's bytes", "[services][interop]")
{
    const Node n = sample();
    const auto bytes = encodeTree(n);
    auto back = decodeTree(bytes);
    REQUIRE(back);
    CHECK(back.value() == n);
    CHECK(encodeTree(back.value()) == bytes);
    // Strings carry their NUL like JUCE's writer; a payload without one is kept as such.
    Node u = n;
    u.props[4].second.unterminated = true;
    auto ub = decodeTree(encodeTree(u));
    REQUIRE(ub);
    CHECK(ub.value().props[4].second.unterminated);
    CHECK(encodeTree(ub.value()) == encodeTree(u));

    // The bytes JUCE's writer gives for this tree (checked against juce::ValueTree in v1): the header and the first
    // property, then the size of the whole.
    CHECK(std::vector<std::byte>(bytes.begin(), bytes.begin() + 16) ==
          b({'R', 'o', 'o', 't', '7', 0, 1, 9, 'i', 0, 1, 5, 1, 0xfb, 0xff, 0xff}));
}

TEST_CASE("prj tree: suffixes", "[services][interop]")
{
    CHECK(splitSuffix("SceneData15") == std::pair<std::string_view, std::optional<int>> {"SceneData", 15});
    CHECK(splitSuffix("PlaybackData").second == std::nullopt);
    CHECK(splitSuffix("MidiCc1Data").second == std::nullopt); // digits inside the name are not a suffix
    CHECK(splitSuffix("7").second == std::nullopt);
}

TEST_CASE("prj tree: limits and damage are errors, never a crash or a short tree", "[services][interop]")
{
    const auto good = encodeTree(sample());
    for (std::size_t cut = 0; cut < good.size(); ++cut)
        CHECK_FALSE(decodeTree(std::span(good).first(cut)));
    auto trailing = good;
    trailing.push_back(std::byte {0});
    CHECK_FALSE(decodeTree(trailing));
    // Depth: a chain of 100 nodes is refused with the default limit of 64.
    Node deep;
    deep.type = "D";
    for (int k = 0; k < 100; ++k)
    {
        Node up;
        up.type = "D";
        up.children.push_back(std::move(deep));
        deep = std::move(up);
    }
    const auto deepBytes = encodeTree(deep);
    auto r = decodeTree(deepBytes);
    REQUIRE_FALSE(r);
    CHECK(r.error().message.find("deeper") != std::string::npos);
    Limits loose;
    loose.maxDepth = 200;
    CHECK(decodeTree(deepBytes, loose));
    // A child count of 2^31 − 1 with two bytes left.
    CHECK_FALSE(decodeTree(b({'E', 0, 0, 4, 0xff, 0xff, 0xff, 0x7f, 0, 0})));
    // Unknown var marker.
    CHECK_FALSE(decodeTree(b({'E', 0, 1, 'x', 0, 1, 0x0b, 0})));
}

TEST_CASE("Only complete project trees can open without the normal wrapper", "[services][interop]")
{
    Node project;
    project.type = "ProjectData";
    project.props = {{"versionNo", Var::ofInt(1)}};
    const auto raw = encodeTree(project);
    // The same tree compressed independently with gzip.
    const auto gzip = b({31, 139, 8, 0, 0, 0, 0, 0, 0, 255, 11, 40, 202, 207, 74, 77, 46, 113, 73, 44, 73, 100, 96,
                         100, 44, 75, 45, 42, 206, 204, 207, 243, 203, 103, 96, 100, 101, 100, 100, 0, 2, 0, 185, 146,
                         4, 253, 32, 0, 0, 0});
    for (const auto& data : {raw, deflateZlib(raw, 6), gzip})
    {
        CHECK_FALSE(readContainer(data)); // no change to sidecars and metadata
        const auto parsed = readProjectContainer(data);
        REQUIRE(parsed);
        CHECK(parsed.value() == project);
        CHECK_FALSE(readProjectContainer(data, {.maxInflated = raw.size() - 1}));
        CHECK_FALSE(readProjectContainer(std::span(data).first(data.size() - 1)));
        auto extra = data;
        extra.insert(extra.end(), data.end() - 4, data.end());
        CHECK_FALSE(readProjectContainer(extra));
    }
    auto bad = gzip;
    bad[bad.size() - 8] ^= std::byte {1};
    CHECK_FALSE(readProjectContainer(bad));
    CHECK_FALSE(readProjectContainer({}));
    CHECK_FALSE(readProjectContainer(encodeTree(sample())));
    CHECK_FALSE(readProjectContainer(deflateZlib(encodeTree(sample()), 1)));
    auto prefixed = raw;
    prefixed.insert(prefixed.begin(), std::byte {0});
    CHECK_FALSE(readProjectContainer(prefixed));
    auto broken = writeContainer(project);
    broken.back() ^= std::byte {1};
    CHECK_FALSE(readProjectContainer(broken));
}

TEST_CASE("prj container: zlib header, checksum and size cap", "[services][interop]")
{
    const Node n = sample();
    const auto c = writeContainer(n);
    REQUIRE(hasContainerMagic(c));
    CHECK(static_cast<int>(c[8]) == 0x78);
    CHECK(static_cast<int>(c[9]) == 0x01); // outer level 1
    auto back = readContainer(c);
    REQUIRE(back);
    CHECK(back.value() == n);
    auto damaged = c;
    damaged[c.size() - 1] ^= std::byte {1}; // Adler-32
    CHECK_FALSE(readContainer(damaged));
    CHECK_FALSE(readContainer(std::span(c).first(c.size() - 5)));
    for (const std::size_t more : {1, 4, 100}) // bytes after the stream
    {
        auto longer = c;
        longer.resize(c.size() + more, std::byte {0x5a});
        CHECK_FALSE(readContainer(longer));
    }
    // A zip bomb: 64 MB of zeros (a ~64 KB stream) against a 1 MB cap.
    std::vector<std::byte> zeros(64u << 20);
    const auto bomb = deflateZlib(zeros, 9);
    auto capped = inflateZlib(bomb, 1u << 20);
    REQUIRE_FALSE(capped);
    CHECK(capped.error().message.find("expands") != std::string::npos);
    CHECK(deflateZlib(asBytes("x"), 6)[1] == std::byte {0x9c});
}

namespace
{
struct Inflated
{
    std::vector<std::byte> bytes;
    int result = Z_OK;
    std::size_t left = 0; // of the stream
    bool operator== (const Inflated&) const = default;
};

// A raw deflate stream, given in pieces of up to `in` bytes and taken in pieces of up to `out`. Each piece is a block of
// its own, so that the sanitizer builds see a step past its end.
Inflated inflated(std::span<const std::byte> stream, std::size_t in, std::size_t out)
{
    Inflated all;
    z_stream z {};
    REQUIRE(inflateInit2(&z, -MAX_WBITS) == Z_OK);
    while (all.result == Z_OK && all.bytes.size() < (1u << 20))
    {
        std::vector<std::byte> piece(stream.begin(), stream.begin() + static_cast<std::ptrdiff_t>(std::min(in, stream.size())));
        std::vector<std::byte> room(out);
        z.next_in = reinterpret_cast<Bytef*>(piece.data());
        z.avail_in = static_cast<uInt>(piece.size());
        z.next_out = reinterpret_cast<Bytef*>(room.data());
        z.avail_out = static_cast<uInt>(room.size());
        all.result = inflate(&z, Z_NO_FLUSH);
        stream = stream.subspan(piece.size() - z.avail_in);
        all.bytes.insert(all.bytes.end(), room.begin(), room.end() - static_cast<std::ptrdiff_t>(z.avail_out));
    }
    inflateEnd(&z);
    all.left = stream.size();
    return all;
}
} // namespace

namespace
{
// The streams of 120 made-up sounds and texts, one after the other, by `level`. Given and taken in pieces.
std::uint32_t deflated(int level, std::size_t& size)
{
    std::uint32_t seed = 20270102u + static_cast<std::uint32_t>(level);
    const auto next = [&](std::uint32_t below) {
        seed = seed * 1664525u + 1013904223u;
        return (seed >> 8) % below;
    };
    uLong sum = 0;
    for (int round = 0; round < 120; ++round)
    {
        const auto kind = round % 6;
        std::vector<unsigned char> data(next(round % 4 == 0 ? 300 : 20'000) + (kind == 5 ? 60'000 : 0));
        int wave = 0;
        for (std::size_t i = 0; i < data.size(); ++i)
        {
            auto value = next(256);
            if (kind == 1) // few values: many short matches
                value = next(5);
            else if (kind == 2 && i > 700 && next(8) != 0)
                value = data[i - 1 - next(700)];
            else if (kind == 3) // a 16-bit sound
                value = static_cast<std::uint32_t>((i % 2 == 0 ? wave += static_cast<int>(next(801)) - 400 : wave >> 8) & 0xff);
            else if (kind == 4) // long matches, up to the longest
                value = i % 700 > 30 ? static_cast<std::uint32_t>(round) : value;
            else if (kind == 5) // from as far back as a match can be, and a little farther
                value = i > 33'000 && i % 1000 > 9 ? data[i - 32'467 - i / 1000] : value;
            data[i] = static_cast<unsigned char>(value);
        }
        z_stream z {};
        const bool usual = round % 3 != 0;
        // Keep the seeded fixture identical on every target. C++ does not order function argument evaluation.
        const int windowBits = usual ? -MAX_WBITS : -9 - static_cast<int>(next(7));
        const int memLevel = usual ? 8 : 1 + static_cast<int>(next(9));
        REQUIRE(deflateInit2(&z, level, Z_DEFLATED, windowBits, memLevel,
                             round % 11 == 10 ? Z_FIXED : Z_DEFAULT_STRATEGY) == Z_OK);
        std::vector<unsigned char> out(1 + next(5000));
        const auto most = usual ? 1u << 16 : 1 + next(9000);
        z.next_in = data.data();
        for (int result = Z_OK; result != Z_STREAM_END;)
        {
            const auto left = static_cast<std::uint32_t>(data.data() + data.size() - z.next_in);
            z.avail_in = std::min(left, 1 + next(most));
            z.next_out = out.data();
            z.avail_out = static_cast<uInt>(out.size());
            const int flush = z.avail_in == left ? Z_FINISH : round % 7 == 6 && next(4) == 0 ? Z_SYNC_FLUSH : Z_NO_FLUSH;
            result = deflate(&z, flush);
            REQUIRE((result == Z_OK || result == Z_BUF_ERROR || result == Z_STREAM_END));
            const auto made = static_cast<uInt>(out.size()) - z.avail_out;
            sum = crc32(sum, out.data(), made);
            size += made;
        }
        deflateEnd(&z);
    }
    return static_cast<std::uint32_t>(sum);
}
} // namespace

// deflate_fast() and compress_block() are changed (third_party/zlib). The values are of zlib 1.3.2 as it was.
TEST_CASE("zlib: deflating gives the bytes that the stock firmware's does", "[services][interop]")
{
    constexpr std::pair<std::uint32_t, std::size_t> kAsItWas[] {
        {0xe99f3586u, 1785938}, {0x4c88415fu, 1814871}, {0x02921299u, 1732165}, {0xfbb19645u, 1681318}, {0x48c9c12au, 1764080},
        {0xbf835e81u, 1755037}, {0x84b038d0u, 1748680}, {0x026fd6e1u, 1832339}, {0x1a365d1au, 1674596}};
    for (int level = 1; level <= 9; ++level)
    {
        CAPTURE(level);
        std::size_t size = 0;
        const auto sum = deflated(level, size);
        CHECK(sum == kAsItWas[level - 1].first);
        CHECK(size == kAsItWas[level - 1].second);
    }
}

// zlib's fast loop is changed (third_party/zlib/inffast.c). Given one byte at a time it never runs, and zlib's own code
// for that is the measure.
TEST_CASE("zlib: the fast loop gives what the careful one does, for whole and for broken streams", "[services][interop]")
{
    std::uint32_t seed = 20270101;
    const auto next = [&](std::uint32_t below) {
        seed = seed * 1664525u + 1013904223u;
        return (seed >> 8) % below;
    };
    int whole = 0, broken = 0;
    for (int round = 0; round < 600; ++round)
    {
        const auto kind = round % 6;
        std::vector<std::byte> data(1 + next(round % 5 == 0 ? 600 : 12'000) + (kind == 5 ? 34'000 : 0));
        int level = 0; // of a wave
        for (std::size_t i = 0; i < data.size(); ++i)
        {
            auto value = next(256);
            if (kind == 1) // few values: short codes, three literals in a round
                value = next(5);
            else if (kind == 2 && i > 700 && next(8) != 0) // matches, near
                value = static_cast<std::uint32_t>(data[i - 1 - next(700)]);
            else if (kind == 3) // a 16-bit sound
                value = static_cast<std::uint32_t>((i % 2 == 0 ? level += static_cast<int>(next(801)) - 400 : level >> 8) & 0xff);
            else if (kind == 4) // some values far rarer than others: codes of up to 15 bits
                value = static_cast<std::uint32_t>(std::countl_zero(next(1u << 20) | 1u)) * 9 + next(2);
            else if (kind == 5) // long matches, from far back
                value = i > 33'000 ? static_cast<std::uint32_t>(data[i - 32'768]) : i > 300 && i % 400 > 20 ? 7 : value;
            data[i] = static_cast<std::byte>(value);
        }
        z_stream z {};
        REQUIRE(deflateInit2(&z, 1 + round % 9, Z_DEFLATED, -MAX_WBITS, 8, round % 4 == 3 ? Z_FIXED : Z_DEFAULT_STRATEGY) == Z_OK);
        std::vector<std::byte> stream(deflateBound(&z, static_cast<uLong>(data.size())));
        z.next_in = reinterpret_cast<Bytef*>(data.data());
        z.avail_in = static_cast<uInt>(data.size());
        z.next_out = reinterpret_cast<Bytef*>(stream.data());
        z.avail_out = static_cast<uInt>(stream.size());
        REQUIRE(deflate(&z, Z_FINISH) == Z_STREAM_END);
        stream.resize(stream.size() - z.avail_out);
        deflateEnd(&z);
        const bool breaks = round % 3 == 2;
        if (breaks) // in the codes' lengths, or anywhere
            stream[next(static_cast<std::uint32_t>(round % 2 == 0 ? std::min<std::size_t>(stream.size(), 90) : stream.size()))] ^=
                static_cast<std::byte>(1u << next(8));
        const std::size_t after = next(20); // of the file that the stream is in
        for (std::size_t i = 0; i < after; ++i)
            stream.push_back(static_cast<std::byte>(next(256)));
        const auto careful = inflated(stream, 1, 1000);
        INFO("round " << round << ", " << data.size() << " bytes");
        if (! breaks)
        {
            REQUIRE(careful.bytes == data);
            REQUIRE(careful.left == after);
        }
        constexpr std::pair<std::size_t, std::size_t> kPieces[] {{64 * 1024, 64 * 1024}, {64 * 1024, 300}, {14, 700}, {1000, 259}};
        for (const auto& [in, out] : kPieces)
            CHECK(inflated(stream, in, out) == careful);
        ++(careful.result == Z_STREAM_END ? whole : broken);
    }
    CHECK(whole >= 400);
    CHECK(broken >= 40);
}

TEST_CASE("prj container: synthetic projects round-trip byte-identical (FMT-043)", "[services][interop]")
{
    for (const char* name : {"basic", "full", "sparse", "observed"})
    {
        INTEROP_FIXTURE(g, name);
        INFO(name);
        const auto bytes = interop_test::bytesOf(g.prj);
        DecodeInfo info;
        std::size_t inflated = 0;
        auto tree = readContainer(bytes, {}, &info, &inflated);
        REQUIRE(tree);
        CHECK(info.nonMinimalInts == 0);
        // The fixture was written by an independent encoder (Python's zlib): the bundled zlib must reproduce it. If
        // this fails only on the zlib bytes, the vendored zlib (third_party/zlib) changed.
        const auto again = writeContainer(tree.value());
        CHECK(again.size() == bytes.size());
        CHECK(again == bytes);
        auto inner = inflateZlib(std::span(bytes).subspan(8), 64u << 20);
        REQUIRE(inner);
        CHECK(encodeTree(tree.value()) == inner.value());
        // Every inner blob too: Steps and Sections at level 6.
        std::function<void(const Node&)> blobs = [&](const Node& n)
        {
            if (const auto* s = n.prop("Steps"); s != nullptr && s->t == Var::T::Binary)
            {
                auto rec = decodeSteps(s->bin);
                REQUIRE(rec);
                CHECK(encodeSteps(rec.value()) == s->bin);
            }
            if (const auto* s = n.prop("Sections"); s != nullptr && s->t == Var::T::Binary)
            {
                auto rec = decodeSections(s->bin);
                REQUIRE(rec);
                CHECK(rec.value().size() == 999u);
                CHECK(encodeSections(rec.value()) == s->bin);
            }
            for (const auto& c : n.children)
                blobs(c);
        };
        blobs(tree.value());
    }
}
