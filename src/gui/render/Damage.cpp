#include "gui/render/Damage.h"

#include "gui/render/GlyphAtlas.h"
#include "gui/render/Renderer.h"
#include "gui/theme/Theme.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>

namespace gui
{
namespace
{
RectF uniteF(const RectF& a, const RectF& b) noexcept
{
    const float x0 = std::min(a.x, b.x), y0 = std::min(a.y, b.y);
    return {x0, y0, std::max(a.right(), b.right()) - x0, std::max(a.bottom(), b.bottom()) - y0};
}
float areaF(const RectF& r) noexcept
{
    return std::max(0.0f, r.w) * std::max(0.0f, r.h);
}
// Overlapping or closer than `slack` lpx: merging costs less than drawing the commands twice.
bool near(const RectF& a, const RectF& b, float slack) noexcept
{
    return a.x - slack < b.right() && b.x - slack < a.right() && a.y - slack < b.bottom() && b.y - slack < a.bottom();
}

inline std::uint64_t mix(std::uint64_t h, std::uint64_t v) noexcept
{
    h ^= v + 0x9e3779b97f4a7c15ull + (h << 6) + (h >> 2);
    return h * 0xff51afd7ed558ccdull;
}
inline std::uint32_t bits(float f) noexcept
{
    std::uint32_t u;
    std::memcpy(&u, &f, 4);
    return u;
}
// Of thousands of them in a frame: words of 32 bits, which is what the unit multiplies in one go. Each goes into two
// sums that turn as they go.
std::uint64_t barsHash(std::span<const Bar> bars) noexcept
{
    std::uint32_t a = 0x9E3779B9u, b = 0x85EBCA6Bu;
    const auto take = [&a, &b](std::uint32_t word)
    {
        a = std::rotl(a ^ word * 0xCC9E2D51u, 13) * 0x1B873593u;
        b = std::rotl(b + word, 7) * 0xE6546B65u;
    };
    for (const auto& bar : bars)
    {
        take(bits(bar.rect.x));
        take(bits(bar.rect.y));
        take(bits(bar.rect.w));
        take(bits(bar.rect.h));
        take(bar.argb);
    }
    return mix(bars.size(), static_cast<std::uint64_t>(a) << 32 | b);
}
} // namespace

IRect unite(const IRect& a, const IRect& b) noexcept
{
    if (a.empty())
        return b;
    if (b.empty())
        return a;
    return {std::min(a.x0, b.x0), std::min(a.y0, b.y0), std::max(a.x1, b.x1), std::max(a.y1, b.y1)};
}

IRect intersect(const IRect& a, const IRect& b) noexcept
{
    IRect r{std::max(a.x0, b.x0), std::max(a.y0, b.y0), std::min(a.x1, b.x1), std::min(a.y1, b.y1)};
    return r.empty() ? IRect{} : r;
}

void DamageTracker::invalidate(RectF r) noexcept
{
    if (full_ || r.w <= 0 || r.h <= 0)
        return;
    const float x0 = std::max(0.0f, r.x), y0 = std::max(0.0f, r.y);
    const float x1 = std::min(kCanvasW, r.right()), y1 = std::min(kCanvasH, r.bottom());
    if (x1 <= x0 || y1 <= y0)
        return;
    add({x0, y0, x1 - x0, y1 - y0});
}

void DamageTracker::add(RectF r) noexcept
{
    for (;;) // absorb every rect it touches, repeatedly (a merge can reach further rects)
    {
        bool merged = false;
        for (int i = 0; i < count_; ++i)
            if (near(rects_[static_cast<std::size_t>(i)], r, 4.0f))
            {
                r = uniteF(r, rects_[static_cast<std::size_t>(i)]);
                rects_[static_cast<std::size_t>(i)] = rects_[static_cast<std::size_t>(--count_)];
                merged = true;
                break;
            }
        if (! merged)
            break;
    }
    if (count_ < kMaxRects)
    {
        rects_[static_cast<std::size_t>(count_++)] = r;
        return;
    }
    // Full: merge into the rect whose union grows least.
    int best = 0;
    float bestGrowth = 1e30f;
    for (int i = 0; i < count_; ++i)
    {
        const auto& e = rects_[static_cast<std::size_t>(i)];
        const float growth = areaF(uniteF(e, r)) - areaF(e);
        if (growth < bestGrowth)
            bestGrowth = growth, best = i;
    }
    const RectF u = uniteF(rects_[static_cast<std::size_t>(best)], r);
    rects_[static_cast<std::size_t>(best)] = rects_[static_cast<std::size_t>(--count_)];
    add(u);
}

void DamageTracker::invalidateAll() noexcept
{
    full_ = true;
    count_ = 0;
}

std::span<const RectF> DamageTracker::take() noexcept
{
    std::size_t n = 0;
    if (full_)
        taken_[n++] = {0, 0, kCanvasW, kCanvasH};
    else
        for (int i = 0; i < count_; ++i)
            taken_[n++] = rects_[static_cast<std::size_t>(i)];
    full_ = false;
    count_ = 0;
    return {taken_.data(), n};
}

long toSurface(std::span<const RectF> canvas, const CanvasTransform& t, int width, int height, std::vector<IRect>& out)
{
    out.clear();
    const IRect surface{0, 0, width, height};
    for (const auto& r : canvas)
    {
        // 1 px anti-aliasing margin on top of outward rounding: rasterisers touch at most one pixel beyond a shape's
        // fractional edge.
        IRect s{static_cast<int>(std::floor(t.offsetX + r.x * t.scale)) - 1,
                static_cast<int>(std::floor(t.offsetY + r.y * t.scale)) - 1,
                static_cast<int>(std::ceil(t.offsetX + r.right() * t.scale)) + 1,
                static_cast<int>(std::ceil(t.offsetY + r.bottom() * t.scale)) + 1};
        s = intersect(s, surface);
        if (s.empty())
            continue;
        for (bool merged = true; merged;)
        {
            merged = false;
            for (std::size_t i = 0; i < out.size(); ++i)
                if (! intersect(out[i], s).empty())
                {
                    s = unite(s, out[i]);
                    out[i] = out.back();
                    out.pop_back();
                    merged = true;
                    break;
                }
        }
        out.push_back(s);
    }
    long area = 0;
    for (const auto& r : out)
        area += r.area();
    return area;
}

std::uint64_t FrameDiff::contentHash(const DrawList& list, const DrawCmd& c) noexcept
{
    std::uint64_t h = static_cast<std::uint64_t>(c.op) | static_cast<std::uint64_t>(c.align) << 8 |
                      static_cast<std::uint64_t>(c.style) << 16 | static_cast<std::uint64_t>(c.marquee) << 24;
    h = mix(h, (static_cast<std::uint64_t>(bits(c.rect.x)) << 32) | bits(c.rect.y));
    h = mix(h, (static_cast<std::uint64_t>(bits(c.rect.w)) << 32) | bits(c.rect.h));
    h = mix(h, (static_cast<std::uint64_t>(bits(c.radius)) << 32) | bits(c.strokeWidth));
    h = mix(h, (static_cast<std::uint64_t>(bits(c.tracking)) << 32) | c.argb);
    if (c.op == DrawCmd::Op::Image && c.image != nullptr) // its pixels are followed by serial (diffImages)
    {
        h = mix(h, static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(c.image)));
        if (c.image->smoothRing())
            h = mix(h, static_cast<std::uint64_t>(c.image->phase));
        h = mix(h, static_cast<std::uint64_t>(c.imageFilter) << 48 | static_cast<std::uint64_t>(c.image->width) << 32 |
                       static_cast<std::uint64_t>(c.image->turn) << 16 | c.image->height);
    }
    if (c.op == DrawCmd::Op::Fills)
        h = mix(h, barsHash(list.barsOf(c)));
    if (c.op == DrawCmd::Op::Text)
    {
        if (c.textClip.active())
            h = mix(h, (static_cast<std::uint64_t>(bits(c.textClip.left)) << 32) | bits(c.textClip.right));
        if (! c.marquee && c.scrollPixels != 0)
            h = mix(h, static_cast<std::uint32_t>(c.scrollPixels));
        const auto s = list.textOf(c);
        std::size_t i = 0;
        for (; i + 8 <= s.size(); i += 8)
        {
            std::uint64_t w;
            std::memcpy(&w, s.data() + i, 8);
            h = mix(h, w);
        }
        std::uint64_t tail = s.size();
        for (; i < s.size(); ++i)
            tail = (tail << 8) | static_cast<unsigned char>(s[i]);
        h = mix(h, tail);
    }
    return h;
}

RectF FrameDiff::bounds(const DrawList& list, const DrawCmd& c) const noexcept
{
    constexpr float aa = 1.0f; // lpx; toSurface adds one more surface pixel
    switch (c.op)
    {
    case DrawCmd::Op::Fill:
    case DrawCmd::Op::Fills:
        return {c.rect.x - aa, c.rect.y - aa, c.rect.w + 2 * aa, c.rect.h + 2 * aa};
    case DrawCmd::Op::Stroke:
    {
        const float g = c.strokeWidth * 0.5f + aa;
        return {c.rect.x - g, c.rect.y - g, c.rect.w + 2 * g, c.rect.h + 2 * g};
    }
    case DrawCmd::Op::Image:
        return c.rect;
    case DrawCmd::Op::Text:
        break;
    }
    const float size = theme::textStyle(c.style).size;
    if (c.textClip.active())
    {
        float top = c.rect.y - size, bottom = c.rect.y + size;
        if (atlas_ != nullptr && atlas_->loaded())
        {
            // The viewport is horizontal. Use the actual glyph rows to keep its damage away from adjacent controls.
            float first = 0, last = 0;
            const auto text = list.textOf(c);
            for (std::size_t i = 0; i < text.size();)
            {
                const auto& g = *atlas_->find(c.style, nextCodepoint(text, i));
                if (g.w != 0 && g.h != 0)
                {
                    first = std::min(first, g.top);
                    last = std::max(last, g.top + static_cast<float>(g.h));
                }
            }
            const auto base = atlas_->metrics(c.style).baselineBelowCentre();
            top = c.rect.y + (first + base) / atlas_->scale() - aa;
            bottom = c.rect.y + (last + base) / atlas_->scale() + aa;
        }
        return {c.textClip.left - aa, top, c.textClip.right - c.textClip.left + 2 * aa, bottom - top};
    }
    if (atlas_ == nullptr || atlas_->scale() <= 0)
        return {0, c.rect.y - size, DamageTracker::kCanvasW, 2 * size};
    const float w = atlas_->measure(c.style, list.textOf(c), c.tracking * atlas_->scale()) / atlas_->scale();
    const float x = c.rect.x - static_cast<float>(c.scrollPixels) / atlas_->scale() -
                    (c.align == Align::Left ? 0.0f : c.align == Align::Centre ? w * 0.5f : w);
    const float pad = size * 0.25f + 2.0f; // side bearings, tracking, synthetic bold
    return {x - pad, c.rect.y - size, w + 2 * pad, 2 * size};
}

void FrameDiff::diffImages(DamageTracker& out) const
{
    for (const auto& n : nowImages_)
        for (const auto& p : prevImages_)
        {
            if (p.image != n.image || p.rect.x != n.rect.x || p.rect.y != n.rect.y || p.rect.w != n.rect.w ||
                p.rect.h != n.rect.h)
                continue; // moved or new: its command's hash changed, the alignment damaged it
            if (p.serial == n.serial)
                break;
            const auto& img = *n.image;
            if (n.serial != p.serial + 1 || img.dirty.empty() || img.turn != 0 || img.smoothRing())
            {
                out.invalidate(n.rect);
                break;
            }
            const float sx = n.rect.w / static_cast<float>(img.width), sy = n.rect.h / static_cast<float>(img.height);
            // A linear sample can see half a source pixel beyond the changed rectangle on each side.
            const float pad = n.filter == ImageFilter::Linear ? 0.5f : 0.0f;
            for (const auto& d : img.dirty)
                out.invalidate({n.rect.x + (d.x - pad) * sx, n.rect.y + (d.y - pad) * sy,
                                (d.w + 2 * pad) * sx, (d.h + 2 * pad) * sy});
            break;
        }
}

bool FrameDiff::diff(const DrawList& now, DamageTracker& out, bool hasBackdrop)
{
    const auto cmds = now.commands();
    nowHash_.resize(cmds.size());
    nowBounds_.resize(cmds.size());
    nowImages_.clear();
    bool sameContent = valid_ && cmds.size() == prevHash_.size();
    bool marqueeMoved = false;
    for (std::size_t i = 0; i < cmds.size(); ++i)
    {
        const auto& c = cmds[i];
        nowHash_[i] = {contentHash(now, c), c.marquee ? c.scrollPixels : 0};
        const bool sameCommand = valid_ && i < prevHash_.size() && nowHash_[i].content == prevHash_[i].content;
        sameContent &= sameCommand;
        if (c.marquee && sameCommand)
            marqueeMoved |= c.scrollPixels != prevHash_[i].marqueeOffset;
        nowBounds_[i] = sameCommand ? prevBounds_[i] : bounds(now, c);
        if (c.op == DrawCmd::Op::Image && c.image != nullptr)
            nowImages_.push_back({c.image, c.rect, c.image->serial, c.imageFilter});
    }
    sceneUnchanged_ =
        sameContent && std::equal(nowImages_.begin(), nowImages_.end(), prevImages_.begin(), prevImages_.end(),
                                  [](const Shown& a, const Shown& b) { return a.serial == b.serial; });
    if (! valid_)
        out.invalidateAll();
    else if (sameContent)
    {
        if (marqueeMoved && ! hasBackdrop)
            for (std::size_t i = 0; i < cmds.size(); ++i)
                if (nowHash_[i].marqueeOffset != prevHash_[i].marqueeOffset)
                    out.invalidate(nowBounds_[i]);
        if (! sceneUnchanged_)
            diffImages(out);
    }
    else
    {
        // Order-preserving greedy alignment: equal hashes advance both sides; otherwise look ahead (kLook commands)
        // for the nearest resynchronisation (an inserted or removed command) and damage what is skipped.
        // With a separate backdrop, a matched marquee's offset belongs to its overlay, even when other commands change.
        const auto matches = [hasBackdrop](const Stamp& a, const Stamp& b)
        { return a.content == b.content && (hasBackdrop || a.marqueeOffset == b.marqueeOffset); };
        constexpr std::size_t kLook = 16;
        marqueeMoved = false;
        const std::size_t n = prevHash_.size(), m = nowHash_.size();
        std::size_t i = 0, j = 0;
        while (i < n && j < m)
        {
            if (matches(prevHash_[i], nowHash_[j]))
            {
                marqueeMoved |= prevHash_[i].marqueeOffset != nowHash_[j].marqueeOffset;
                ++i;
                ++j;
                continue;
            }
            std::size_t skipOld = 0, skipNew = 0;
            bool found = false;
            for (std::size_t k = 1; k <= kLook && ! found; ++k)
            {
                if (i + k < n && matches(prevHash_[i + k], nowHash_[j]))
                    skipOld = k, found = true;
                else if (j + k < m && matches(prevHash_[i], nowHash_[j + k]))
                    skipNew = k, found = true;
            }
            if (! found) // changed in place
                skipOld = skipNew = 1;
            for (std::size_t k = 0; k < skipOld; ++k)
                out.invalidate(prevBounds_[i + k]);
            for (std::size_t k = 0; k < skipNew; ++k)
                out.invalidate(nowBounds_[j + k]);
            i += skipOld;
            j += skipNew;
        }
        for (; i < n; ++i)
            out.invalidate(prevBounds_[i]);
        for (; j < m; ++j)
            out.invalidate(nowBounds_[j]);
        diffImages(out);
    }
    std::swap(prevHash_, nowHash_);
    std::swap(prevBounds_, nowBounds_);
    std::swap(prevImages_, nowImages_);
    valid_ = true;
    return hasBackdrop && marqueeMoved;
}

namespace
{
// Whether the outline `c` leaves the box (surface pixels) clear: the box lies inside the ring's inner edge. The ring's
// ink ends half its width plus half a pixel inside the rect's edge (the GLES2 shader's coverage of an outline, its
// radius clamped to the rect); a rounded corner's arc comes in further, by under 0.3 of its radius; one more pixel is
// spare. An outline of no width is no ring: the shader fills it.
bool insideOutline(const DrawCmd& c, float scale, float left, float top, float right, float bottom) noexcept
{
    if (! (c.strokeWidth > 0))
        return false;
    const float x0 = c.rect.x * scale, y0 = c.rect.y * scale;
    const float x1 = x0 + c.rect.w * scale, y1 = y0 + c.rect.h * scale;
    const float radius = std::max(0.0f, std::min(c.radius * scale, 0.5f * std::min(x1 - x0, y1 - y0)));
    const float inset = c.strokeWidth * scale * 0.5f + 0.5f + 0.3f * radius + 1.0f;
    return left >= x0 + inset && right <= x1 - inset && top >= y0 + inset && bottom <= y1 - inset;
}
} // namespace

std::size_t marqueesOnTop(const DrawList& list, std::span<const RectF> bounds, float scale,
                          std::span<std::size_t> indices, long& pixels) noexcept
{
    std::size_t count = 0;
    pixels = 0;
    const auto commands = list.commands();
    if (bounds.size() != commands.size())
        return 0;
    // Damage bounds already include one canvas pixel. Allow one full surface pixel for shape quads.
    const float pad = std::max(0.0f, 1.0f - scale);
    for (std::size_t i = 0; i < commands.size(); ++i)
    {
        if (! commands[i].marquee)
            continue;
        if (count == indices.size())
            return 0;
        const auto& ink = bounds[i];
        const auto& clip = commands[i].textClip;
        // The horizontal clip snaps exactly to pixel edges. Test the first and last sample centres.
        const float left = std::round(clip.left * scale) + 0.5f;
        const float right = std::round(clip.right * scale) - 0.5f;
        const float top = ink.y * scale - pad, bottom = ink.bottom() * scale + pad;
        // Compositing the names last is only safe when no later static painter can cover them.
        for (std::size_t j = i + 1; j < commands.size(); ++j)
        {
            const auto& b = bounds[j];
            if (commands[j].marquee || left > b.right() * scale + pad || right < b.x * scale - pad ||
                top > b.bottom() * scale + pad || bottom < b.y * scale - pad)
                continue;
            if (commands[j].op == DrawCmd::Op::Stroke && insideOutline(commands[j], scale, left, top, right, bottom))
                continue;
            return 0;
        }
        indices[count++] = i;
        pixels += static_cast<long>(std::ceil(ink.w * scale)) * static_cast<long>(std::ceil(ink.h * scale));
    }
    return count;
}

FrameDamage::Kind FrameDamage::compute(const DrawList& list, int width, int height, bool hasBackdrop)
{
    if (width != w_ || height != h_)
    {
        diff_.reset();
        w_ = width;
        h_ = height;
    }
    const bool forcedFull = ! enabled_ || list.invalidatedAll();
    most_ = false;
    const auto noBackdropDamage = diff_.diff(list, tracker_, ! forcedFull && hasBackdrop) ? Kind::Marquees : Kind::None;
    sceneUnchanged_ = ! forcedFull && list.invalidated().empty() && diff_.sceneUnchanged();
    if (forcedFull)
        tracker_.invalidateAll();
    for (const auto& r : list.invalidated())
        tracker_.invalidate(r);
    if (tracker_.empty())
    {
        rects_.clear();
        pixels_ = 0;
        return noBackdropDamage;
    }
    const bool full = tracker_.full();
    const auto canvas = tracker_.take();
    const long total = static_cast<long>(width) * height;
    if (! full)
    {
        pixels_ = toSurface(canvas, CanvasTransform::fit(width, height), width, height, rects_);
        if (rects_.empty())
            return noBackdropDamage;
        if (static_cast<float>(pixels_) <= kFullShare * static_cast<float>(total))
            return Kind::Partial;
        most_ = true;
        changed_.swap(rects_);
    }
    rects_.assign(1, IRect{0, 0, width, height});
    pixels_ = total;
    return Kind::Full;
}
} // namespace gui
