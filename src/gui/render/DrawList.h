// A frame's drawing commands in canvas coordinates (lpx on the 1280 x 768 canvas, 03-layout-grid.md). Screens and
// widgets only ever append to a DrawList; every Renderer backend (GLES2, the software rasteriser) consumes the same
// list, so backends are interchangeable and comparable. Ported from v1 ui/render/DrawList.h unchanged.
//
// Colours are 0xAARRGGBB with straight alpha (theme tokens). Text is UTF-8, positioned by its vertical centre line
// like the mockups' dominant-baseline="middle": the alphabetic baseline sits half the style's
// x-height below y. That centres lowercase letters and leaves capitals and figures (most labels and every readout)
// above the line, so a text that stands alone in a box is drawn at CapMid{the box's centre} instead: the middle of
// its capitals. After reserve(), appending does not allocate.
//
// Damage (gui/render/Damage.h): a DrawList is always the whole frame; backends diff it against the previous frame and
// redraw only what changed. invalidate()/invalidateAll() add explicit damage on top (the shell forwards Widget::dirty
// rects, or forces a full redraw); clear() drops it with the commands.
//
// Images (Op::Image, a CLAP plug-in's canvas, a skin's artwork): the list holds a pointer to the producer's Image,
// which must stay as it is while a frame that names it is drawn. Its serial says when the pixels changed and its dirty
// rectangles what changed since the serial before, so the damage covers only those and a GPU backend uploads only
// those.
#pragma once

#include "gui/ThemeTokens.h"

#include <algorithm>
#include <cstdint>
#include <span>
#include <string_view>
#include <vector>

namespace gui
{
struct RectF
{
    float x = 0, y = 0, w = 0, h = 0;
    float right() const noexcept { return x + w; }
    float bottom() const noexcept { return y + h; }
};

enum class Align : std::uint8_t
{
    Left,
    Centre,
    Right
};

// The token type styles (tokens.json font.style), in generated order.
enum class TextStyleId : std::uint8_t
{
    Caption,
    Label,
    Body,
    BodyStrong,
    Title,
    ValueS,
    Value,
    ValueL,
    Display,
    ClassicCaption,
    ClassicLabel,
    ClassicBody,
    ClassicBodyStrong,
    ClassicTitle,
    ClassicValueS,
    ClassicValue,
    ClassicValueL,
    ClassicDisplay,
    NoirCaption,
    NoirLabel,
    NoirBody,
    NoirBodyStrong,
    NoirTitle,
    NoirValueS,
    NoirValue,
    NoirValueL,
    NoirDisplay,
    CloudPopCaption,
    CloudPopLabel,
    CloudPopBody,
    CloudPopBodyStrong,
    CloudPopTitle,
    CloudPopValueS,
    CloudPopValue,
    CloudPopValueL,
    CloudPopDisplay,
    Count
};

inline constexpr auto kBaseTextStyles = static_cast<std::uint8_t>(TextStyleId::ClassicCaption);
static_assert(static_cast<std::uint8_t>(TextStyleId::NoirCaption) == 2 * kBaseTextStyles);
static_assert(static_cast<std::uint8_t>(TextStyleId::CloudPopCaption) == 3 * kBaseTextStyles);
static_assert(static_cast<std::uint8_t>(TextStyleId::Count) == 4 * kBaseTextStyles);

enum class TextFace : std::uint8_t
{
    Base,
    Classic,
    Noir,
    CloudPop,
};

constexpr TextFace textFace(const tokens::Palette& p) noexcept
{
    if (p.cloudPop)
        return TextFace::CloudPop;
    return p.noir ? TextFace::Noir : (p.classic && ! p.driftos ? TextFace::Classic : TextFace::Base);
}

// Only a base style is remapped: one that already has its face keeps it.
constexpr TextStyleId faceTextStyle(TextFace face, TextStyleId s) noexcept
{
    const auto i = static_cast<std::uint8_t>(s);
    return i < kBaseTextStyles ? static_cast<TextStyleId>(i + static_cast<int>(face) * kBaseTextStyles) : s;
}

constexpr TextStyleId classicTextStyle(TextStyleId s) noexcept
{
    return faceTextStyle(TextFace::Classic, s);
}

constexpr TextStyleId baseTextStyle(TextStyleId s) noexcept
{
    const auto i = static_cast<std::uint8_t>(s);
    return static_cast<TextStyleId>(i % kBaseTextStyles);
}

// A text's y given as the middle of its capitals and figures (DrawList::text). Use it for a label or a readout
// centred in a box, a key or a row; a line set by its place in a stack of lines keeps the plain y.
struct CapMid
{
    float y = 0;
};

// How far the capitals' middle lies above a text command's centre line, in lpx: half of Inter 4.1's cap height less
// its x-height (1490 and 1118 of 2048 font units, in every weight) at the style's size.
constexpr float capMidAboveCentre(TextStyleId style) noexcept
{
    constexpr float sizes[] = {tokens::caption.size,    tokens::label.size,  tokens::body.size,
                               tokens::bodyStrong.size, tokens::title.size,  tokens::valueS.size,
                               tokens::value.size,      tokens::valueL.size, tokens::display.size};
    return sizes[static_cast<std::uint8_t>(baseTextStyle(style))] * ((1490.0f - 1118.0f) / 2048.0f / 2.0f);
}

// A horizontal text viewport, in canvas coordinates.
struct TextClip
{
    float left = 0, right = 0;
    bool active() const noexcept { return right > left; }
};

// A clipped text that runs on past an edge of its clip fades out over kClipFadeLpx inside that edge, so a name cut by
// its room (SCROLL NAMES, before and while it scrolls) ends in a fade, not in half a letter. In surface pixels: the
// clip's edges, the fade's width, and the sides the text runs past. at(x) weighs the column whose centre is at x.
inline constexpr float kClipFadeLpx = 12.0f;
struct ClipFade
{
    float left = 0, right = 0, width = 1;
    bool fadeLeft = false, fadeRight = false;
    // textLeft/textRight: where the text's pen starts and ends (scroll applied); it runs past a side by half a pixel.
    static ClipFade of(float left, float right, float textLeft, float textRight, float width) noexcept
    {
        return {left, right, width, textLeft < left - 0.5f, textRight > right + 0.5f};
    }
    bool any() const noexcept { return fadeLeft || fadeRight; }
    float at(float x) const noexcept
    {
        float f = 1;
        if (fadeLeft)
            f = std::min(f, (x - left) / width);
        if (fadeRight)
            f = std::min(f, (right - x) / width);
        return std::clamp(f, 0.0f, 1.0f);
    }
};

// A rectangle of image pixels.
struct ImageRect
{
    std::uint16_t x = 0, y = 0, w = 0, h = 0;
};

// Pixels a frame shows: 0xAARRGGBB with straight alpha, rows `stride` pixels apart, owned by the producer. `serial`
// changes whenever the pixels do; `dirty` lists what changed from serial − 1 to serial (empty = everything).
// `persistent`: the pixels stay at this address for the life of the program and change only with the serial (static
// theme art), so a renderer may keep a copy of its own between frames. An image whose buffer can be freed and reused
// (a plug-in's screen) is not persistent: another image could take its address with the same size and serial (one whose
// serials nobody else ever has may be, all the same).
// `turn`: the image is a ring, and its column `turn` is shown at the left edge, so a picture that moves sideways changes
// only the columns that come in.
struct Image
{
    const std::uint32_t* pixels = nullptr;
    std::uint16_t width = 0, height = 0, stride = 0;
    std::uint64_t serial = 0;
    std::span<const ImageRect> dirty {};
    bool persistent = false;
    std::uint16_t turn = 0; // below width
    // For smooth scrolling, show width - 2 columns starting at turn + phase / 256. Keep one more
    // column ahead for interpolation and repeat column zero at the end for the seam on clamped textures.
    std::int16_t phase = -1; // 0..255, or -1 for an ordinary image
    bool smoothRing() const noexcept { return phase >= 0 && width > 2 && turn < width - 1; }
    float offset() const noexcept { return static_cast<float>(phase) / 256.0f; }
};

enum class ImageFilter : std::uint8_t
{
    Nearest,
    Linear // blend the four neighbouring pixels at the sample centre
};

// One of the rectangles of an Op::Fills.
struct Bar
{
    RectF rect {};
    std::uint32_t argb = 0;
};

struct DrawCmd
{
    enum class Op : std::uint8_t
    {
        Fill,   // rounded rectangle, radius may be 0
        Stroke, // rounded rectangle outline of strokeWidth, centred on the rect edge
        Text,
        Image, // `image` scaled into rect using imageFilter, its alpha × argb's alpha
        Fills  // many rectangles without a radius, in turn (DrawList::Together); rect is what they cover, argb is 0
    };
    Op op = Op::Fill;
    Align align = Align::Left;
    TextStyleId style = TextStyleId::Body;
    bool marquee = false; // clipped text animated only by its horizontal pixel offset
    RectF rect{}; // Text: x = anchor x, y = centre line
    float radius = 0, strokeWidth = 0;
    std::uint32_t argb = 0;
    std::uint32_t textOffset = 0, textLength = 0; // Op::Fills: its bars
    const gui::Image* image = nullptr; // Op::Image
    float tracking = 0;                // Op::Text: extra lpx between adjacent glyphs
    TextClip textClip{};               // Op::Text: optional horizontal viewport
    int scrollPixels = 0;              // Op::Text: shift left after snapping glyphs to surface pixels
    int scrollTravelPixels = 0;        // Op::Text: maximum shift when using the screen's shared scroll cycle
    ImageFilter imageFilter = ImageFilter::Nearest; // Op::Image
};

class DrawList
{
public:
    void reserve(std::size_t commands, std::size_t textBytes)
    {
        cmds_.reserve(commands);
        text_.reserve(textBytes);
        damage_.reserve(32);
    }
    void clear() noexcept
    {
        cmds_.clear();
        text_.clear();
        bars_.clear();
        damage_.clear();
        damageAll_ = false;
        scrollingText_ = false;
        maxTextScrollTravel_ = 0;
    }

    // Explicit damage in canvas lpx, redrawn even when the commands there did not change.
    void invalidate(RectF r)
    {
        if (r.w > 0 && r.h > 0)
            damage_.push_back(r);
    }
    void invalidateAll() noexcept { damageAll_ = true; }
    std::span<const RectF> invalidated() const noexcept { return damage_; }
    bool invalidatedAll() const noexcept { return damageAll_; }

    // Kept across clear(): the shell sets it at the start of every frame.
    void setTextFace(TextFace face) noexcept { face_ = face; }
    bool scrollingText() const noexcept { return scrollingText_; }
    int maxTextScrollTravel() const noexcept { return maxTextScrollTravel_; }
    void setSharedTextScrollOffset(int pixels) noexcept
    {
        if (maxTextScrollTravel_ == 0)
            return;
        for (auto& cmd : cmds_)
            if (cmd.scrollTravelPixels > 0)
                cmd.scrollPixels = std::min(pixels, cmd.scrollTravelPixels);
    }

    // While there is one, fills without a radius are one command: for a curve of some for every column, that moves as a
    // whole. They are told apart from the last frame's together and redrawn together; they look the same.
    class Together
    {
    public:
        explicit Together(DrawList& list) noexcept : list_(list) { list_.together_ = list_.joins_ = true; }
        ~Together()
        {
            list_.together_ = false;
            list_.cover();
        }
        Together(const Together&) = delete;
        Together& operator=(const Together&) = delete;

    private:
        DrawList& list_;
    };

    void fill(RectF r, std::uint32_t argb, float radius = 0)
    {
        if ((argb >> 24) == 0)
            return;
        if (together_ && radius <= 0)
            join(r, argb);
        else
            cmds_.push_back({DrawCmd::Op::Fill, Align::Left, TextStyleId::Body, false, r, radius, 0, argb, 0,
                             0, nullptr});
    }
    void stroke(RectF r, std::uint32_t argb, float width, float radius = 0)
    {
        if ((argb >> 24) != 0)
            cmds_.push_back({DrawCmd::Op::Stroke, Align::Left, TextStyleId::Body, false, r, radius, width,
                             argb, 0, 0, nullptr});
    }
    // `img` scaled into r; only argb's alpha is used (the opacity). An image without pixels draws nothing.
    void image(RectF r, const Image& img, std::uint32_t argb = 0xFFFFFFFFu, ImageFilter filter = ImageFilter::Nearest)
    {
        if (img.pixels != nullptr && img.width > 0 && img.height > 0 && img.stride >= img.width && r.w > 0 && r.h > 0 &&
            (argb >> 24) != 0)
        {
            cmds_.push_back({DrawCmd::Op::Image, Align::Left, TextStyleId::Body, false, r, 0, 0, argb, 0, 0, &img});
            // Only padded rings support filtering across the seam.
            if (img.smoothRing())
                cmds_.back().imageFilter = ImageFilter::Linear;
            else if (img.turn == 0)
                cmds_.back().imageFilter = filter;
        }
    }
    void text(float x, float yCentre, Align align, TextStyleId style, std::uint32_t argb, std::string_view utf8,
              float tracking = 0, TextClip clip = {}, int scrollPixels = 0, bool marquee = false,
              int scrollTravelPixels = 0)
    {
        marquee = marquee && clip.active();
        scrollingText_ |= marquee;
        maxTextScrollTravel_ = std::max(maxTextScrollTravel_, scrollTravelPixels);
        const auto offset = static_cast<std::uint32_t>(text_.size());
        text_.insert(text_.end(), utf8.begin(), utf8.end());
        cmds_.push_back({DrawCmd::Op::Text,
                         align,
                         faceTextStyle(face_, style),
                         marquee,
                         {x, yCentre, 0, 0},
                         0,
                         0,
                         argb,
                         offset,
                         static_cast<std::uint32_t>(utf8.size()),
                         nullptr,
                         tracking,
                         clip,
                         scrollPixels,
                         scrollTravelPixels});
    }

    // The same with y as the middle of the text's capitals and figures (CapMid).
    void text(float x, CapMid mid, Align align, TextStyleId style, std::uint32_t argb, std::string_view utf8,
              float tracking = 0, TextClip clip = {}, int scrollPixels = 0, bool marquee = false)
    {
        text(x, mid.y + capMidAboveCentre(style), align, style, argb, utf8, tracking, clip, scrollPixels, marquee);
    }

    std::span<const DrawCmd> commands() const noexcept { return cmds_; }
    std::string_view textOf(const DrawCmd& c) const noexcept { return {text_.data() + c.textOffset, c.textLength}; }
    std::span<const Bar> barsOf(const DrawCmd& c) const noexcept { return {bars_.data() + c.textOffset, c.textLength}; }

private:
    void join(RectF r, std::uint32_t argb)
    {
        if (joins_ || cmds_.back().op != DrawCmd::Op::Fills)
        {
            cover();
            joins_ = false;
            cmds_.push_back({DrawCmd::Op::Fills, Align::Left, TextStyleId::Body, false, r, 0, 0, 0,
                             static_cast<std::uint32_t>(bars_.size()), 0, nullptr});
            open_ = cmds_.size();
        }
        bars_.push_back({r, argb});
    }
    // The last Op::Fills has all of its bars: how many, and what they cover.
    void cover() noexcept
    {
        if (open_ == 0)
            return;
        auto& c = cmds_[open_ - 1];
        open_ = 0;
        c.textLength = static_cast<std::uint32_t>(bars_.size()) - c.textOffset;
        float left = c.rect.x, top = c.rect.y, right = c.rect.right(), bottom = c.rect.bottom();
        for (const auto& bar : barsOf(c))
        {
            left = std::min(left, bar.rect.x);
            top = std::min(top, bar.rect.y);
            right = std::max(right, bar.rect.right());
            bottom = std::max(bottom, bar.rect.bottom());
        }
        c.rect = {left, top, right - left, bottom - top};
    }

    std::vector<DrawCmd> cmds_;
    std::vector<char> text_;
    std::vector<Bar> bars_;
    std::vector<RectF> damage_;
    bool damageAll_ = false;
    bool together_ = false, joins_ = false; // joins_: the next one begins a command
    std::size_t open_ = 0;                  // the Op::Fills that is being filled, counted from 1
    TextFace face_ = TextFace::Base;
    bool scrollingText_ = false;
    int maxTextScrollTravel_ = 0;
};

// Decodes one UTF-8 code point and advances i; invalid bytes decode as U+FFFD.
inline char32_t nextCodepoint(std::string_view s, std::size_t& i) noexcept
{
    const auto b = static_cast<unsigned char>(s[i++]);
    if (b < 0x80)
        return b;
    int extra = (b >= 0xF0) ? 3 : (b >= 0xE0) ? 2 : (b >= 0xC0) ? 1 : -1;
    if (extra < 0)
        return 0xFFFD;
    char32_t cp = b & (0x3F >> extra);
    while (extra-- > 0)
    {
        if (i >= s.size())
            return 0xFFFD;
        cp = (cp << 6) | (static_cast<unsigned char>(s[i++]) & 0x3F);
    }
    return cp;
}
} // namespace gui
