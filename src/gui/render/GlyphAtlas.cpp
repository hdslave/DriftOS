#include "gui/render/GlyphAtlas.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <type_traits>

namespace gui
{
namespace
{
constexpr std::uint32_t kLegacyFormat = 3;
constexpr std::uint32_t kClassicFormat = 4;
constexpr std::uint32_t kKerningFormat = 5;
constexpr std::uint32_t kNoirFormat = 6;
constexpr std::uint32_t kFormat = 7;
constexpr char kMagic[8] = {'S', 'X', 'A', 'T', 'L', 'A', 'S', '\0'};
constexpr std::size_t kStyles = static_cast<std::size_t>(TextStyleId::Count);
static_assert(std::is_trivially_copyable_v<GlyphAtlas::Glyph> && sizeof(GlyphAtlas::Glyph) == 20);
static_assert(std::is_trivially_copyable_v<GlyphAtlas::StyleMetrics> && sizeof(GlyphAtlas::StyleMetrics) == 16); // lint-ok: struct size in bytes

// FNV-1a over 64-bit words (byte tail): the file checksum.
std::uint64_t fnv(const unsigned char* p, std::size_t n) noexcept
{
    std::uint64_t h = 0xcbf29ce484222325ull;
    constexpr std::uint64_t prime = 0x100000001b3ull;
    for (; n >= 8; n -= 8, p += 8)
    {
        std::uint64_t w;
        std::memcpy(&w, p, 8);
        h = (h ^ w) * prime;
    }
    for (; n > 0; --n, ++p)
        h = (h ^ *p) * prime;
    return h;
}

std::string scaleText(float scale)
{
    char buf[32];
    std::snprintf(buf, sizeof buf, "%.4g", static_cast<double>(scale));
    return buf;
}
} // namespace

std::string GlyphAtlas::fileName(float scale)
{
    return "atlas-" + std::string(kFontSet) + "-" + scaleText(scale) + ".bin";
}

bool GlyphAtlas::loadFrom(std::string_view dir, float scale, std::string& error)
{
    std::string d(dir);
    while (d.size() > 1 && d.back() == '/')
        d.pop_back();
    const std::string path = d + "/" + fileName(scale);
    if (std::FILE* f = std::fopen(path.c_str(), "rb"); f != nullptr)
    {
        std::fclose(f);
        return load(path, scale, error); // a file on disk wins over the built-in copy
    }
    if (const auto bytes = embedded(scale); ! bytes.empty())
        return loadBytes(bytes, scale, "(built in) " + fileName(scale), error);
    return error = "no atlas " + path, false;
}

bool GlyphAtlas::load(const std::string& path, float scale, std::string& error)
{
    std::FILE* f = std::fopen(path.c_str(), "rb");
    if (f == nullptr)
        return error = "no atlas " + path, false;
    std::vector<unsigned char> in;
    unsigned char buf[65536];
    for (std::size_t n; (n = std::fread(buf, 1, sizeof buf, f)) > 0;)
        in.insert(in.end(), buf, buf + n);
    std::fclose(f);
    return loadBytes(in, scale, path, error);
}

bool GlyphAtlas::loadBytes(std::span<const unsigned char> in, float scale, const std::string& path, std::string& error)
{
    std::size_t at = 0;
    auto get = [&](void* p, std::size_t n)
    {
        if (at + n > in.size())
            return false;
        std::memcpy(p, in.data() + at, n);
        at += n;
        return true;
    };
    char magic[8];
    std::uint32_t format = 0, endian = 0;
    std::uint64_t key = 0;
    float fileScale = 0;
    std::int32_t w = 0, h = 0;
    if (in.size() < 8 + 8 + 8 || ! get(magic, 8) || std::memcmp(magic, kMagic, 8) != 0 || ! get(&format, 4) ||
        (format < kLegacyFormat || format > kFormat) || ! get(&endian, 4) || endian != 0x01020304u)
        return error = "atlas " + path + ": not an atlas of this format", false;
    std::uint64_t stored = 0;
    std::memcpy(&stored, in.data() + in.size() - 8, 8);
    if (stored != fnv(in.data(), in.size() - 8))
        return error = "atlas " + path + ": checksum mismatch", false;
    if (! get(&key, 8) || ! get(&fileScale, 4) || fileScale != scale)
        return error = "atlas " + path + ": written for another scale", false;
    std::array<StyleMetrics, kStyles> metrics{};
    std::vector<StyleGlyphs> styles(kStyles); // more than a worker thread has stack
    const std::size_t styleCount = format >= kFormat ? kStyles
                                  : format >= kNoirFormat ? 3 * kBaseTextStyles
                                  : format >= kClassicFormat ? 2 * kBaseTextStyles
                                                             : kBaseTextStyles;
    if (! get(&w, 4) || ! get(&h, 4) || w <= 0 || h <= 0 || w > 8192 || h > 8192 ||
        ! get(metrics.data(), styleCount * sizeof(StyleMetrics)))
        return error = "atlas " + path + ": truncated", false;
    for (std::size_t i = 0; i < styleCount; ++i)
    {
        auto& st = styles[i];
        std::uint32_t n = 0;
        if (! get(st.direct.data(), sizeof st.direct) || ! get(&n, 4) || n > 4096)
            return error = "atlas " + path + ": truncated", false;
        st.symbols.resize(n);
        for (auto& [cp, g] : st.symbols)
        {
            std::uint32_t c = 0;
            if (! get(&c, 4) || ! get(&g, sizeof g))
                return error = "atlas " + path + ": truncated", false;
            cp = static_cast<char32_t>(c);
        }
        if (! std::is_sorted(st.symbols.begin(), st.symbols.end(),
                             [](const auto& a, const auto& b) { return a.first < b.first; }))
            return error = "atlas " + path + ": symbols not sorted", false;
        if (format >= kKerningFormat)
        {
            constexpr auto kPairCount = kKernLetters * kKernLetters;
            std::uint32_t pairs = 0;
            if (! get(&pairs, sizeof pairs) || pairs > kPairCount)
                return error = "atlas " + path + ": invalid kerning table size", false;
            if (pairs != 0)
                st.kerning.resize(kPairCount);
            for (std::uint32_t p = 0; p < pairs; ++p)
            {
                std::uint16_t index = 0;
                std::int8_t adjustment = 0;
                if (! get(&index, sizeof index) || ! get(&adjustment, sizeof adjustment) ||
                    index >= kPairCount || adjustment == 0 || st.kerning[index] != 0)
                    return error = "atlas " + path + ": invalid kerning pair", false;
                st.kerning[index] = adjustment;
            }
        }
    }
    const auto count = static_cast<std::size_t>(w) * static_cast<std::size_t>(h);
    if (at + count + 8 != in.size())
        return error = "atlas " + path + ": size mismatch", false;
    // every glyph rect inside the atlas
    for (const auto& st : styles)
    {
        auto inside = [&](const Glyph& g) { return g.x + g.w <= w && g.y + g.h <= h; };
        if (! std::all_of(st.direct.begin(), st.direct.end(), inside) ||
            ! std::all_of(st.symbols.begin(), st.symbols.end(), [&](const auto& e) { return inside(e.second); }))
            return error = "atlas " + path + ": glyph outside the atlas", false;
    }
    pixels_.assign(in.begin() + static_cast<std::ptrdiff_t>(at), in.begin() + static_cast<std::ptrdiff_t>(at + count));
    std::move(styles.begin(), styles.end(), styles_.begin());
    metrics_ = metrics;
    width_ = w;
    height_ = h;
    styleCount_ = styleCount;
    fitted_ = format >= kKerningFormat;
    scale_ = fileScale;
    key_ = key;
    path_ = path;
    return true;
}

const GlyphAtlas::Glyph* GlyphAtlas::find(TextStyleId style, char32_t cp) const noexcept
{
    const auto& st = styles_[styleIndex(style)];
    if (cp >= kDirectFirst && cp <= kDirectLast)
        return &st.direct[cp - kDirectFirst];
    const auto it = std::lower_bound(st.symbols.begin(), st.symbols.end(), cp,
                                     [](const auto& e, char32_t c) { return e.first < c; });
    if (it != st.symbols.end() && it->first == cp)
        return &it->second;
    return &st.direct['?' - kDirectFirst];
}

void GlyphAtlas::fitRun(Placed* run, std::size_t n, bool fitted) noexcept
{
    if (! fitted)
    {
        for (std::size_t k = 0; k < n; ++k)
            run[k].x = static_cast<int>(std::lround(run[k].edge));
        return;
    }
    if (n == 0)
        return;
    // Two choices per edge: c = 0 is the pixel at or before it, c = 1 the next one; e(k, c) how far that moves it.
    // A gap's error is the difference of its two edges' moves. Viterbi: cost[c] is the least cost of the run so far
    // with this edge at choice c, and bit c of from[k] the previous edge's choice on that path.
    constexpr float kPull = 0.1f;
    auto e = [run](std::size_t k, int c) noexcept { return std::floor(run[k].edge) + static_cast<float>(c) - run[k].edge; };
    std::array<std::uint8_t, kRun> from{};
    float cost[2] = {kPull * e(0, 0) * e(0, 0), kPull * e(0, 1) * e(0, 1)};
    for (std::size_t k = 1; k < n; ++k)
    {
        float next[2];
        std::uint8_t bits = 0;
        for (int c = 0; c < 2; ++c)
        {
            const float here = e(k, c);
            const float g0 = here - e(k - 1, 0), g1 = here - e(k - 1, 1);
            const float via0 = cost[0] + g0 * g0, via1 = cost[1] + g1 * g1;
            if (via1 < via0)
                bits = static_cast<std::uint8_t>(bits | (1u << c));
            next[c] = std::min(via0, via1) + kPull * here * here;
        }
        from[k] = bits;
        cost[0] = next[0];
        cost[1] = next[1];
    }
    int c = cost[1] < cost[0] ? 1 : 0;
    for (std::size_t k = n; k-- > 0;)
    {
        run[k].x = static_cast<int>(std::floor(run[k].edge)) + c;
        c = (from[k] >> c) & 1;
    }
}

float GlyphAtlas::measure(TextStyleId style, std::string_view utf8, float trackingPx) const noexcept
{
    float w = 0;
    char32_t previous = 0;
    for (std::size_t i = 0; i < utf8.size();)
    {
        const bool first = i == 0;
        const auto cp = nextCodepoint(utf8, i);
        if (! first)
            w += trackingPx + kerning(style, previous, cp);
        w += find(style, cp)->advance;
        previous = cp;
    }
    return w;
}

std::size_t GlyphAtlas::glyphCount() const noexcept
{
    std::size_t n = 0;
    for (std::size_t i = 0; i < styleCount_; ++i)
        n += styles_[i].direct.size() + styles_[i].symbols.size();
    return n;
}

std::string GlyphAtlas::describe() const
{
    char buf[96];
    std::snprintf(buf, sizeof buf, "%dx%d %s %zu glyphs", width_, height_, std::string(kFontSet).c_str(),
                  glyphCount());
    return std::string(buf) + ", " + path_;
}
} // namespace gui
