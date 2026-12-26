#include "gui/film/Mixer.h"

#include "base/simd/PictureRows.h"
#include "gui/film/Grain.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <utility>

namespace gui::film
{
namespace
{
// The byte that stands for a step of 5 or 6 bits lies up to so far beside it, in 1/255 of a step. The grain keeps that
// far from both ends of a step, and such a byte always stays on its own.
constexpr int kOff5 = 22, kOff6 = 46;

constexpr auto makeGrain()
{
    // The three colours take their grain from different places of the tile, so that they do not move together.
    std::array<std::array<std::array<std::uint8_t, kGrainSize>, kGrainSize>, 3> out{};
    for (std::size_t c = 0; c < out.size(); ++c)
        for (std::size_t y = 0; y < kGrainSize; ++y)
            for (std::size_t x = 0; x < kGrainSize; ++x)
            {
                const int v =
                    kGrain[(y + kGrainSize * 2 - c * 23) % kGrainSize][(x + kGrainSize * 2 - c * 41) % kGrainSize];
                const int off = c == 1 ? kOff6 : kOff5;
                out[c][y][x] = static_cast<std::uint8_t>(off + ((v * (255 - 2 * off)) >> 8));
            }
    return out;
}
constexpr auto kGrainOf = makeGrain();

// The two rows of a chroma plane that row `y` of the luma lies between, the nearer one first.
std::pair<const std::uint8_t*, const std::uint8_t*> chromaRows(const std::vector<std::uint8_t>& plane, int width,
                                                               int height, int y)
{
    const int near = y / 2, far = std::clamp((y & 1) != 0 ? near + 1 : near - 1, 0, height / 2 - 1);
    const auto stride = static_cast<std::ptrdiff_t>(width / 2);
    return {plane.data() + near * stride, plane.data() + far * stride};
}
} // namespace

HomeView::HomeView(int width, int height, bool sixteenBit)
    : width_(width), height_(height), sixteenBit_(sixteenBit), column_(static_cast<std::size_t>(width) / 2 + 2),
      right_(static_cast<std::size_t>(width)), down_(right_.size())
{
}

void HomeView::prepareHome(std::span<std::uint32_t> pixels) const
{
    using namespace base::simd;
    if (! sixteenBit_)
        return;
    for (auto& p : pixels)
    {
        const int r = static_cast<int>(p >> 16 & 0xFFu), g = static_cast<int>(p >> 8 & 0xFFu),
                  b = static_cast<int>(p & 0xFFu);
        p = 0xFF000000u |
            static_cast<std::uint32_t>(widen5(over255(r * 31 + 127)) << 16 | widen6(over255(g * 63 + 127)) << 8 |
                                       widen5(over255(b * 31 + 127)));
    }
}
void HomeView::look(const Planes& view, std::span<const std::uint32_t> home, float reach, SeenHome& out)
{
    using namespace base::simd;
    const auto stride = static_cast<std::size_t>(width_), rows = static_cast<std::size_t>(height_);
    for (auto& plane : out.colours)
        plane.resize(stride * rows);
    out.rows.assign(rows, {});
    if (home.size() != stride * rows)
        return;
    for (int y = 0; y < height_; ++y)
    {
        const auto at = static_cast<std::size_t>(y) * stride;
        const auto* bright = view.y.data() + at;
        int first = 0, last = width_;
        while (first < last && bright[first] < 2)
            ++first;
        while (last > first && bright[last - 1] < 2)
            --last;
        if (first == last)
            continue;
        first = first / 8 * 8;
        last = (last + 7) / 8 * 8;
        const auto cb = chromaRows(view.cb, width_, height_, y), cr = chromaRows(view.cr, width_, height_, y);
        chromaRowFine(cb.first, cb.second, column_.data(), right_.data(), width_ / 2);
        chromaRowFine(cr.first, cr.second, column_.data(), down_.data(), width_ / 2);
        const BentRow row{home.data(),
                          width_,
                          height_,
                          y,
                          right_.data(),
                          down_.data(),
                          std::min(static_cast<int>(reach / 127.0f * 32768.0f + 0.5f), 32767)};
        bentRow(row, bright, out.colours[0].data() + at, out.colours[1].data() + at, out.colours[2].data() + at, first,
                last);
        out.rows[static_cast<std::size_t>(y)] = {first, last};
    }
}

Mixer::Mixer(int width, int height, bool sixteenBit)
    : width_(width), height_(height), sixteenBit_(sixteenBit), cb_(static_cast<std::size_t>(width)), cr_(cb_.size()),
      column_(static_cast<std::size_t>(width) / 2 + 2)
{
    for (auto& row : colours_)
        row.resize(cb_.size());
}

void Mixer::mix(const Planes& picture, const SeenHome* home, std::span<std::uint32_t> out, bool mirrored)
{
    mixRows(picture, home, out, mirrored, 0, height_);
}

void Mixer::mixRows(const Planes& picture, const SeenHome* home, std::span<std::uint32_t> out, bool mirrored, int first,
                    int last)
{
    using namespace base::simd;
    const auto stride = static_cast<std::size_t>(width_);
    auto& [r, g, b] = colours_;
    for (int y = first; y < last; ++y)
    {
        const auto at = static_cast<std::size_t>(y) * stride;
        const auto cb = chromaRows(picture.cb, width_, height_, y), cr = chromaRows(picture.cr, width_, height_, y);
        chromaRow(cb.first, cb.second, column_.data(), cb_.data(), width_ / 2);
        chromaRow(cr.first, cr.second, column_.data(), cr_.data(), width_ / 2);
        colourRow(picture.y.data() + at, cb_.data(), cr_.data(), r.data(), g.data(), b.data(), width_);
        if (home != nullptr)
        {
            const auto part = home->rows[static_cast<std::size_t>(y)];
            for (std::size_t c = 0; c < colours_.size(); ++c)
                addLightRow(colours_[c].data(), home->colours[c].data() + at, part.first, part.last);
        }
        if (mirrored)
            for (auto& row : colours_)
                std::reverse(row.begin(), row.end());
        if (sixteenBit_)
        {
            const auto row = static_cast<std::size_t>(y) % kGrainSize;
            pixelRow565(r.data(), g.data(), b.data(), kGrainOf[0][row].data(), kGrainOf[1][row].data(),
                        kGrainOf[2][row].data(), static_cast<int>(kGrainSize), out.data() + at, width_);
        }
        else
            pixelRow(r.data(), g.data(), b.data(), out.data() + at, width_);
    }
}
} // namespace gui::film
