#include "gui/render/GlesRenderer.h"

#include "base/os/Time.h"
#include "gui/render/GlyphAtlas.h"
#include "hal/Display.h"
#include "hal/Gles2.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>
#include <vector>

namespace gui
{
namespace
{
// The GLES2 constants (hal::gl), plus the two this backend alone needs.
namespace gl
{
using namespace hal::gl;
constexpr unsigned kAlpha = 0x1906, kDither = 0x0BD0;
constexpr unsigned kFramebuffer = 0x8D40, kColorAttachment0 = 0x8CE0, kFramebufferComplete = 0x8CD5;
constexpr unsigned kRedBits = 0x0D52, kGreenBits = 0x0D53, kBlueBits = 0x0D54;
constexpr unsigned kRgb = 0x1907, kUnsignedShort565 = 0x8363;
constexpr unsigned kImplementationColorReadType = 0x8B9A, kImplementationColorReadFormat = 0x8B9B;
} // namespace gl

// Vertex: position (surface px), atlas uv (u < 0: shape), local coords relative to the rect centre, rect half size,
// corner radius, stroke width (0 = fill; < 0 with uv ≥ 0: the image texture), colour. 48 bytes.
struct Vertex
{
    float x, y, u, v, lx, ly, hw, hh, radius, strokeW;
    std::uint8_t rgba[4];
    float pad;
};

constexpr int kQuadVertices = 4;
constexpr int kQuadIndices = 6;
constexpr int kIndexedQuads = 4096; // each draw can reuse the same bounded 16-bit index range
constexpr auto kQuadIndexBuffer = []
{
    std::array<std::uint16_t, kIndexedQuads * kQuadIndices> indices {};
    for (int q = 0; q < kIndexedQuads; ++q)
    {
        const auto vertex = static_cast<std::uint16_t>(q * kQuadVertices);
        const auto i = static_cast<std::size_t>(q * kQuadIndices);
        indices[i] = vertex;
        indices[i + 1] = vertex + 1;
        indices[i + 2] = vertex + 2;
        indices[i + 3] = vertex + 2;
        indices[i + 4] = vertex + 1;
        indices[i + 5] = vertex + 3;
    }
    return indices;
}();

constexpr const char* kVertexShader = R"(
attribute vec2 a_pos; attribute vec2 a_uv; attribute vec4 a_shape; attribute vec2 a_rs; attribute vec4 a_col;
uniform vec2 u_scale;
varying vec2 v_uv; varying vec4 v_shape; varying vec2 v_rs; varying vec4 v_col;
void main() {
  gl_Position = vec4(a_pos * u_scale + vec2(-1.0, 1.0), 0.0, 1.0);
  v_uv = a_uv; v_shape = a_shape; v_rs = a_rs; v_col = a_col;
})";
// The image texture holds 0xAARRGGBB words as RGBA bytes (little-endian: B, G, R, A): .bgra gives the colour back.
constexpr const char* kFragmentShader = R"(
precision mediump float;
uniform sampler2D u_atlas;
uniform sampler2D u_image;
varying vec2 v_uv; varying vec4 v_shape; varying vec2 v_rs; varying vec4 v_col;
void main() {
  if (v_uv.x >= 0.0 && v_rs.y < 0.0) {
    vec4 px = texture2D(u_image, v_uv).bgra;
    gl_FragColor = vec4(px.rgb, px.a * v_col.a);
    return;
  }
  float a;
  if (v_uv.x >= 0.0) {
    a = texture2D(u_atlas, v_uv).a;
  } else {
    vec2 q = abs(v_shape.xy) - (v_shape.zw - vec2(v_rs.x));
    float d = length(max(q, 0.0)) + min(max(q.x, q.y), 0.0) - v_rs.x;
    a = v_rs.y > 0.0 ? clamp(0.5 - (abs(d) - 0.5 * v_rs.y), 0.0, 1.0) : clamp(0.5 - d, 0.0, 1.0);
  }
  gl_FragColor = vec4(v_col.rgb, v_col.a * a);
})";

constexpr const char* kCopyVertex = R"(
attribute vec2 a_pos;
void main() { gl_Position = vec4(a_pos, 0.0, 1.0); })";
constexpr const char* kCopyFragment = R"(
#ifdef GL_FRAGMENT_PRECISION_HIGH
precision highp float;
#else
precision mediump float;
#endif
uniform sampler2D u_backing;
uniform vec2 u_inverseSize;
void main() { gl_FragColor = vec4(texture2D(u_backing, gl_FragCoord.xy * u_inverseSize).rgb, 1.0); })";

double nowMs() noexcept
{
    return static_cast<double>(base::os::monotonicNs()) / 1e6;
}

// Names a renderer in the captures it fills (FrameCapture::source): a buffer another one filled is read whole.
std::atomic<std::uint64_t> nextRendererId {1};

class GlesRenderer final : public Renderer
{
public:
    GlesRenderer(hal::RenderSurface& s, const GlyphAtlas& atlas) : surface_(s), atlas_(atlas), damage_(&atlas) {}
    ~GlesRenderer() override
    {
        if (api_ != nullptr && surface_.makeCurrent())
        {
            if (atlasTex_ != 0)
                api_->deleteTextures(1, &atlasTex_);
            if (shared_.tex != 0)
                api_->deleteTextures(1, &shared_.tex);
            for (auto& held : persistent_)
                if (held.tex != 0)
                    api_->deleteTextures(1, &held.tex);
            if (program_ != 0)
                api_->deleteProgram(program_);
            if (copyProgram_ != 0)
                api_->deleteProgram(copyProgram_);
            if (backingFbo_ != 0)
                api_->deleteFramebuffers(1, &backingFbo_);
            if (backingTex_ != 0)
                api_->deleteTextures(1, &backingTex_);
            if (api_->deleteBuffers != nullptr)
            {
                api_->deleteBuffers(static_cast<int>(vbos_.size()), vbos_.data());
                if (indexBuffer_ != 0)
                    api_->deleteBuffers(1, &indexBuffer_);
            }
        }
    }

    bool init(std::string& error)
    {
        api_ = surface_.gles();
        if (surface_.backend() != hal::RenderBackend::Gles2 || api_ == nullptr || ! surface_.makeCurrent())
            return fail(error, "the surface has no GLES2 context");
        const auto& g = *api_;
        w_ = surface_.size().width;
        h_ = surface_.size().height;
        bandAt_.assign(static_cast<std::size_t>((h_ + FrameCapture::kBand - 1) / FrameCapture::kBand), serial_);
        if (! buildProgram(error))
            return false;
        g.genTextures(1, &atlasTex_);
        g.bindTexture(gl::kTexture2D, atlasTex_);
        g.texParameteri(gl::kTexture2D, gl::kTextureMinFilter, static_cast<int>(gl::kLinear));
        g.texParameteri(gl::kTexture2D, gl::kTextureMagFilter, static_cast<int>(gl::kLinear));
        g.texParameteri(gl::kTexture2D, gl::kTextureWrapS, static_cast<int>(gl::kClampToEdge));
        g.texParameteri(gl::kTexture2D, gl::kTextureWrapT, static_cast<int>(gl::kClampToEdge));
        g.pixelStorei(gl::kUnpackAlignment, 1);
        g.texImage2D(gl::kTexture2D, 0, static_cast<int>(gl::kAlpha), atlas_.width(), atlas_.height(), 0, gl::kAlpha,
                     gl::kUnsignedByte, atlas_.pixels());
        // The shared image texture on unit 1: one opaque white pixel until a frame shows an image.
        g.activeTexture(gl::kTexture0 + 1);
        shared_.tex = newImageTexture();
        constexpr std::uint32_t kWhite = 0xFFFFFFFFu;
        g.texImage2D(gl::kTexture2D, 0, static_cast<int>(gl::kRgba), 1, 1, 0, gl::kRgba, gl::kUnsignedByte, &kWhite);
        g.activeTexture(gl::kTexture0);
        g.viewport(0, 0, w_, h_);
        g.disable(gl::kDither);
        g.disable(gl::kScissorTest);
        g.enable(gl::kBlend);
        g.blendFunc(gl::kSrcAlpha, gl::kOneMinusSrcAlpha);
        verts_.reserve(16384);
        batches_.reserve(4);
        initGeometryBuffers();
        const auto* renderer = reinterpret_cast<const char*>(g.getString(gl::kRenderer));
        const auto* version = reinterpret_cast<const char*>(g.getString(gl::kVersion));
        char info[320];
        std::snprintf(info, sizeof info, "gles2 surface %dx%d atlas %.3f GL_RENDERER=%s GL_VERSION=%s", w_, h_,
                      static_cast<double>(atlas_.scale()), renderer != nullptr ? renderer : "?",
                      version != nullptr ? version : "?");
        info_ = info;
        info_ += makeBacking(); // the log's word on whether partial redraws work on this driver
        info_ += chooseCaptureFormat();
        return true;
    }

    std::string_view name() const noexcept override { return "gles2"; }
    int width() const noexcept override { return w_; }
    int height() const noexcept override { return h_; }
    std::string describe() const override
    {
        return info_ + (streamVertices_ ? " indexed-vbo" : indexed_ ? " indexed-client" : "");
    }
    void setDamageTracking(bool on) override { damage_.setEnabled(on); }
    void invalidate() override { damage_.forceFull(); }

    bool render(const DrawList& list, FrameTiming& t) override
    {
        return renderFrame(list, t, nullptr, nullptr);
    }

    bool renderAndRead(const DrawList& list, FrameTiming& t, std::vector<std::uint32_t>& out) override
    {
        return renderFrame(list, t, &out, nullptr);
    }

    bool renderAndCapture(const DrawList& list, FrameTiming& t, FrameCapture& out) override
    {
        return renderFrame(list, t, nullptr, &out);
    }

    // xrgb: the frame as readPixels gives it. raw: as the driver reads it (a viewer's capture, converted elsewhere).
    bool renderFrame(const DrawList& list, FrameTiming& t, std::vector<std::uint32_t>* xrgb, FrameCapture* raw)
    {
        const double a = nowMs();
        ++frames_;
        uploads_ = {};
        t.textureBytes = 0;
        t.textureAllocs = 0;
        t.vertexBytes = 0;
        const bool namesApart = backing_ == Backing::Backdrop;
        const auto kind = damage_.compute(list, w_, h_, namesApart);
        if (kind == FrameDamage::Kind::None)
        {
            // An off-screen command can move the name commands in the list without changing the window.
            if (backing_ == Backing::Backdrop && ! damage_.sceneUnchanged() && ! prepareMarquees(list))
                invalidate();
            t.damagedPixels = 0;
            t.rasterMs = nowMs() - a;
            t.presentMs = 0;
            return xrgb != nullptr ? readPixels(*xrgb) : raw == nullptr || captureLast(*raw);
        }
        if (! surface_.makeCurrent())
        {
            invalidate();
            return false;
        }
        const auto nextBg = background(list);
        const bool sameBg = nextBg == bg_;
        const bool partial = sameBg && kind == FrameDamage::Kind::Partial;
        const bool stable = damage_.sceneUnchanged() && (partial || kind == FrameDamage::Kind::Marquees);
        if (! stable)
        {
            steadyScrollFrames_ = 0;
            marqueeChecked_ = false;
        }
        bg_ = nextBg;
        const long screenPixels = static_cast<long>(w_) * h_;
        std::span<const IRect> drawn;
        bool includeNames = false;
        // Every screen repairs its damage in the stored copy, which is then copied whole to the window: the
        // window's back buffer is undefined after a swap. Whole frames go through it too, so a screen is never drawn
        // two ways: a driver may sample a scaled image a texel row apart in its window and in a texture (Mesa does).
        if (damage_.enabled() && backingFbo_ != 0)
        {
            const bool names = list.scrollingText();
            const bool reuse = names && sameBg && kind == FrameDamage::Kind::Marquees &&
                               (damage_.sceneUnchanged() || prepareMarquees(list));
            const bool repair = names && partial && backing_ == Backing::Backdrop && prepareMarquees(list);
            const bool seed = names && stable && backing_ == Backing::Complete && shouldSeedBackdrop(list);
            if (reuse || repair || seed)
            {
                // A fresh backdrop changes the capture source. Once it is in use, only the repairs and
                // the overlaid names can change, even when the window is read before the swap.
                includeNames = reuse || repair;
                if (repair)
                    drawn = damage_.rects();
                t.damagedPixels = marqueePixels_;
                if (! reuse)
                {
                    const bool patch = repair || marqueeCount_ == 1;
                    paintBacking(list, patch ? damage_.rects() : std::span<const IRect>{}, Pass::Backdrop);
                    backing_ = Backing::Backdrop;
                    t.damagedPixels = patch ? damage_.pixels() : screenPixels;
                }
                build(list, nullptr, Pass::Marquees);
                copyBacking();
                draw(false);
            }
            else
            {
                const bool patch = partial && backing_ == Backing::Complete;
                paintBacking(list, patch ? damage_.rects() : std::span<const IRect>{});
                copyBacking();
                backing_ = Backing::Complete;
                t.damagedPixels = patch ? damage_.pixels() : screenPixels;
                if (patch)
                    drawn = damage_.rects();
            }
        }
        else
        {
            backing_ = Backing::None;
            build(list);
            draw();
            t.damagedPixels = screenPixels;
        }
        noteDrawn(drawn, includeNames);
        // A viewer's capture waits for the GPU (glReadPixels). When the stored copy holds the whole frame, it is read
        // from there after the frame is shown, and only where the window changed since the capture was last filled.
        // Otherwise the window is read before the swap, while its back buffer is defined.
        const bool afterShow = raw != nullptr && copyHoldsFrame();
        if (xrgb != nullptr)
            readBackBuffer(*xrgb);
        else if (raw != nullptr && ! afterShow)
            readBands(*raw, false);
        // All of the window is copied, but the rest of it is as it was.
        std::array<hal::Rect, DamageTracker::kMaxRects + kMaxMarqueesOnTop> changed;
        std::size_t changes = 0;
        const auto change = [&](const IRect& r)
        {
            if (changes < changed.size())
                changed[changes] = {r.x0, r.y0, r.x1 - r.x0, r.y1 - r.y0};
            ++changes;
        };
        if (sameBg && (includeNames || (! namesApart && kind != FrameDamage::Kind::Marquees)))
        {
            for (const auto& r : damage_.changed())
                change(r);
            for (std::size_t i = 0; includeNames && i < marqueeCount_; ++i)
                change(nameArea(i));
            if (changes > changed.size())
                changes = 0; // all of it
        }
        const double b = nowMs();
        surface_.present({changed.data(), changes}); // waits for vsync where the platform does
        t.rasterMs = b - a;
        t.presentMs = nowMs() - b;
        if (afterShow)
            readBands(*raw, true);
        t.textureBytes = uploads_.textureBytes;
        t.textureAllocs = uploads_.textureAllocs;
        t.vertexBytes = uploads_.vertexBytes;
        return true;
    }

    bool readPixels(std::vector<std::uint32_t>& out) override
    {
        if (! reconstructWindow())
            return false;
        readBackBuffer(out);
        return true;
    }

    bool captureLast(FrameCapture& out) override
    {
        if (out.prepare(w_, h_, captureLayout()) && out.source == id_ && ! drawnSince(out.serial))
        {
            std::ranges::fill(out.changed, std::uint8_t{0}); // it holds the last frame already: no GPU read
            return true;
        }
        if (copyHoldsFrame())
        {
            if (! surface_.makeCurrent())
                return false;
            readBands(out, true);
            return true;
        }
        if (! reconstructWindow())
            return false;
        readBands(out, false);
        return true;
    }

private:
    // The window's back buffer is undefined after a swap. Redraw the last frame there before reading it.
    bool reconstructWindow()
    {
        if (! surface_.makeCurrent())
            return false;
        if (backing_ == Backing::None)
            draw();
        else
        {
            copyBacking();
            if (backing_ == Backing::Backdrop)
                draw(false);
        }
        return true;
    }

    // Captures are read as the driver stores the window: 5:6:5 when it is 16-bit and the driver's preferred read format
    // says so (no conversion in the driver, half the bytes), else RGBA bytes. Bottom row first; no per-pixel work here.
    FrameCapture::Layout captureLayout() const noexcept
    {
        return read565_ ? FrameCapture::Layout::Rgb565BottomUp : FrameCapture::Layout::Rgba8888BottomUp;
    }

    // Rows [y0, y1) counted from the top, into their place in the capture, from the bound framebuffer.
    void readRows(FrameCapture& out, int y0, int y1)
    {
        const auto row = static_cast<std::size_t>(w_) * (read565_ ? 2u : 4u);
        api_->readPixels(0, h_ - y1, w_, y1 - y0, read565_ ? gl::kRgb : gl::kRgba,
                         read565_ ? gl::kUnsignedShort565 : gl::kUnsignedByte,
                         reinterpret_cast<unsigned char*>(out.words.data()) + static_cast<std::size_t>(h_ - y1) * row);
    }

    // Read runs of missing bands from the stored copy after presentation, or the window before the swap.
    // A buffer this renderer did not fill is read whole.
    void readBands(FrameCapture& out, bool fromCopy)
    {
        const bool whole = ! out.prepare(w_, h_, captureLayout()) || out.source != id_;
        const auto lacks = [&](int band) { return whole || bandAt_[static_cast<std::size_t>(band)] > out.serial; };
        const int bands = out.bands();
        bool bound = false;
        for (int k = 0; k < bands;)
        {
            if (! lacks(k))
            {
                out.changed[static_cast<std::size_t>(k++)] = 0;
                continue;
            }
            if (! bound)
            {
                if (fromCopy)
                    api_->bindFramebuffer(gl::kFramebuffer, backingFbo_);
                api_->pixelStorei(gl::kPackAlignment, 1);
                bound = true;
            }
            const int first = k;
            for (; k < bands && lacks(k); ++k)
                out.changed[static_cast<std::size_t>(k)] = 1;
            readRows(out, first * FrameCapture::kBand, std::min(k * FrameCapture::kBand, h_));
        }
        if (bound && fromCopy)
            api_->bindFramebuffer(gl::kFramebuffer, 0);
        out.source = id_;
        out.serial = serial_;
    }

    // Keep the union of changes across frames the viewer skipped. With a separate backdrop the damage
    // tracker excludes a matched name's scrolling offset, so include the name's ink and rounding margin.
    void noteDrawn(std::span<const IRect> rects, bool includeNames)
    {
        ++serial_;
        if (rects.empty() && ! includeNames)
        {
            std::ranges::fill(bandAt_, serial_);
            return;
        }
        const auto mark = [&](int top, int bottom)
        {
            for (int k = std::max(top, 0) / FrameCapture::kBand;
                 k < static_cast<int>(bandAt_.size()) && k * FrameCapture::kBand < bottom; ++k)
                bandAt_[static_cast<std::size_t>(k)] = serial_;
        };
        for (const auto& r : rects)
            mark(r.y0, r.y1);
        if (includeNames)
            for (std::size_t i = 0; i < marqueeCount_; ++i)
                mark(nameArea(i).y0, nameArea(i).y1);
    }

    // Where a name drawn over the backdrop can have ink, with a pixel around it.
    IRect nameArea(std::size_t i) const noexcept
    {
        const auto& r = damage_.commandBounds()[marqueeIndices_[i]];
        const float s = atlas_.scale();
        return {static_cast<int>(std::floor(r.x * s)) - 1, static_cast<int>(std::floor(r.y * s)) - 1,
                static_cast<int>(std::ceil(r.right() * s)) + 1, static_cast<int>(std::ceil(r.bottom() * s)) + 1};
    }

    bool drawnSince(std::uint64_t serial) const noexcept
    {
        return std::ranges::any_of(bandAt_, [serial](std::uint64_t at) { return at > serial; });
    }

    // The window is exactly the stored copy (no names drawn over it) and the copy reads in the capture's layout.
    bool copyHoldsFrame() const noexcept { return backing_ == Backing::Complete && copyReadable_; }

    // GLES2 reads RGBA bytes everywhere, and one more format/type pair the driver chooses for the bound framebuffer.
    std::string chooseCaptureFormat()
    {
        const auto& g = *api_;
        int red = 0, green = 0, blue = 0, format = 0, type = 0;
        g.getIntegerv(gl::kRedBits, &red);
        g.getIntegerv(gl::kGreenBits, &green);
        g.getIntegerv(gl::kBlueBits, &blue);
        g.getIntegerv(gl::kImplementationColorReadFormat, &format);
        g.getIntegerv(gl::kImplementationColorReadType, &type);
        const bool bits565 = red == 5 && green == 6 && blue == 5; // lint-ok: RGB565 bit depths
        read565_ = bits565 && static_cast<unsigned>(format) == gl::kRgb &&
                   static_cast<unsigned>(type) == gl::kUnsignedShort565;
        // The stored copy has the window's depth. RGBA bytes read from any framebuffer; 5:6:5 only where its own
        // preferred read format says so.
        copyReadable_ = backingFbo_ != 0 && ! read565_;
        if (backingFbo_ != 0 && read565_)
        {
            g.bindFramebuffer(gl::kFramebuffer, backingFbo_);
            g.getIntegerv(gl::kImplementationColorReadFormat, &format);
            g.getIntegerv(gl::kImplementationColorReadType, &type);
            g.bindFramebuffer(gl::kFramebuffer, 0);
            copyReadable_ = static_cast<unsigned>(format) == gl::kRgb &&
                            static_cast<unsigned>(type) == gl::kUnsignedShort565;
        }
        return std::string(read565_ ? " capture rgb565" : " capture rgba8888") +
               (copyReadable_ ? " after-show" : " before-swap");
    }

    void readBackBuffer(std::vector<std::uint32_t>& out)
    {
        // Read straight into the caller's reusable frame. A live viewer otherwise
        // allocates and clears a second 1.5 MB canvas on every 800x480 capture.
        out.resize(static_cast<std::size_t>(w_) * static_cast<std::size_t>(h_));
        api_->pixelStorei(gl::kPackAlignment, 1);
        api_->readPixels(0, 0, w_, h_, gl::kRgba, gl::kUnsignedByte, out.data());
        const auto xrgb = [](const std::uint32_t& rgba)
        {
            const auto* p = reinterpret_cast<const unsigned char*>(&rgba);
            return static_cast<std::uint32_t>(p[0]) << 16 | static_cast<std::uint32_t>(p[1]) << 8 | p[2];
        };
        // Flip and repack together. On odd heights both pointers meet at the middle row.
        for (int y = 0; y < (h_ + 1) / 2; ++y)
        {
            auto* top = out.data() + y * w_;
            auto* bottom = out.data() + (h_ - 1 - y) * w_;
            for (int x = 0; x < w_; ++x)
            {
                const auto pixel = xrgb(top[x]);
                top[x] = xrgb(bottom[x]);
                bottom[x] = pixel;
            }
        }
    }

    enum class Backing : std::uint8_t
    {
        None,
        Complete,
        Backdrop
    };
    enum class Pass : std::uint8_t
    {
        All,
        Backdrop,
        Marquees
    };

    bool shouldSeedBackdrop(const DrawList& list)
    {
        // Warm a backdrop once the scene settles.
        constexpr unsigned stableFrames = 3;
        if (marqueeChecked_ || ++steadyScrollFrames_ < stableFrames)
            return false;
        marqueeChecked_ = true;
        return prepareMarquees(list);
    }

    // Compositing the names last is only safe when no later static painter can cover them (gui::marqueesOnTop).
    bool prepareMarquees(const DrawList& list)
    {
        marqueeCount_ = marqueesOnTop(list, damage_.commandBounds(), atlas_.scale(), marqueeIndices_, marqueePixels_);
        return marqueeCount_ != 0;
    }

    // The stored copy of the screen that partial frames repair: a texture of the window's size and colour depth
    // behind a framebuffer, made once with the renderer. Returns what describe() adds: its format, or why there is
    // none (then every drawn frame is a whole redraw).
    std::string makeBacking()
    {
        const auto scale = atlas_.scale();
        if (w_ != static_cast<int>(DamageTracker::kCanvasW * scale) ||
            h_ != static_cast<int>(DamageTracker::kCanvasH * scale))
            return " stored-copy off (the surface is not the canvas)"; // damage and atlas share the canvas transform

        const auto& g = *api_;
        int red = 0, green = 0, blue = 0;
        g.getIntegerv(gl::kRedBits, &red);
        g.getIntegerv(gl::kGreenBits, &green);
        g.getIntegerv(gl::kBlueBits, &blue);
        const bool rgb565 = red == 5 && green == 6 && blue == 5; // lint-ok: RGB565 channel bit depths
        g.activeTexture(gl::kTexture0 + 2);
        g.genTextures(1, &backingTex_);
        g.bindTexture(gl::kTexture2D, backingTex_);
        g.texParameteri(gl::kTexture2D, gl::kTextureMinFilter, static_cast<int>(gl::kNearest));
        g.texParameteri(gl::kTexture2D, gl::kTextureMagFilter, static_cast<int>(gl::kNearest));
        g.texParameteri(gl::kTexture2D, gl::kTextureWrapS, static_cast<int>(gl::kClampToEdge));
        g.texParameteri(gl::kTexture2D, gl::kTextureWrapT, static_cast<int>(gl::kClampToEdge));
        const auto format = rgb565 ? gl::kRgb : gl::kRgba;
        ++uploads_.textureAllocs;
        g.texImage2D(gl::kTexture2D, 0, static_cast<int>(format), w_, h_, 0, format,
                     rgb565 ? gl::kUnsignedShort565 : gl::kUnsignedByte, nullptr);
        g.activeTexture(gl::kTexture0);
        g.genFramebuffers(1, &backingFbo_);
        g.bindFramebuffer(gl::kFramebuffer, backingFbo_);
        g.framebufferTexture2D(gl::kFramebuffer, gl::kColorAttachment0, gl::kTexture2D, backingTex_, 0);
        const bool complete = backingTex_ != 0 && backingFbo_ != 0 &&
                              g.checkFramebufferStatus(gl::kFramebuffer) == gl::kFramebufferComplete;
        g.bindFramebuffer(gl::kFramebuffer, 0);

        std::string error;
        constexpr const char* attribs[] = {"a_pos"};
        if (complete)
            copyProgram_ = linkProgram(kCopyVertex, kCopyFragment, attribs, error);
        if (copyProgram_ == 0)
        {
            g.deleteFramebuffers(1, &backingFbo_);
            g.deleteTextures(1, &backingTex_);
            backingFbo_ = backingTex_ = 0;
            return complete ? " stored-copy off (copy program: " + error + ")"
                            : std::string(" stored-copy off (framebuffer incomplete)");
        }
        g.useProgram(copyProgram_);
        g.uniform1i(g.getUniformLocation(copyProgram_, "u_backing"), 2);
        g.uniform2f(g.getUniformLocation(copyProgram_, "u_inverseSize"), 1.0f / static_cast<float>(w_),
                    1.0f / static_cast<float>(h_));
        g.useProgram(program_);
        return rgb565 ? " stored-copy rgb565" : " stored-copy rgba8888";
    }

    void paintBacking(const DrawList& list, std::span<const IRect> rects, Pass pass = Pass::All)
    {
        const auto& g = *api_;
        g.bindFramebuffer(gl::kFramebuffer, backingFbo_);
        if (rects.empty())
        {
            build(list, nullptr, pass);
            draw();
        }
        else
        {
            // Every rectangle's vertices go to the driver together. A buffer filled again for the next rectangle, with
            // the draw before it still queued, makes a driver wait for that draw or keep a copy.
            verts_.clear();
            batches_.clear();
            regionEnds_.clear();
            for (const auto& r : rects)
            {
                append(list, &r, pass);
                regionEnds_.push_back(batches_.size());
            }
            const bool buffered = beginGeometry();
            g.enable(gl::kScissorTest);
            std::size_t from = 0;
            for (std::size_t i = 0; i < rects.size(); ++i)
            {
                const auto& r = rects[i];
                g.scissor(r.x0, h_ - r.y1, r.x1 - r.x0, r.y1 - r.y0);
                clearBackground();
                drawBatches(from, regionEnds_[i], buffered);
                from = regionEnds_[i];
            }
            g.disable(gl::kScissorTest);
            endGeometry(buffered);
        }
        g.bindFramebuffer(gl::kFramebuffer, 0);
    }

    void copyBacking()
    {
        const auto& g = *api_;
        static constexpr float triangle[]{-1, -1, 3, -1, -1, 3};
        g.useProgram(copyProgram_);
        g.disable(gl::kBlend);
        g.vertexAttribPointer(0, 2, gl::kFloat, 0, 0, triangle);
        g.drawArrays(gl::kTriangles, 0, 3);
        g.enable(gl::kBlend);
        g.useProgram(program_);
    }

    void initGeometryBuffers()
    {
        const auto& g = *api_;
        indexed_ = g.drawElements != nullptr && g.bindBuffer != nullptr;
        if (! indexed_ || g.genBuffers == nullptr || g.deleteBuffers == nullptr || g.bufferData == nullptr ||
            g.bufferSubData == nullptr || g.getError == nullptr)
            return;
        g.genBuffers(static_cast<int>(vbos_.size()), vbos_.data());
        streamVertices_ = std::ranges::all_of(vbos_, [](unsigned buffer) { return buffer != 0; });
        g.genBuffers(1, &indexBuffer_);
        if (indexBuffer_ != 0)
        {
            g.bindBuffer(gl::kElementArrayBuffer, indexBuffer_);
            g.bufferData(gl::kElementArrayBuffer, sizeof(kQuadIndexBuffer), kQuadIndexBuffer.data(), gl::kStaticDraw);
            g.bindBuffer(gl::kElementArrayBuffer, 0);
            if (g.getError() != gl::kNoError)
            {
                g.deleteBuffers(1, &indexBuffer_);
                indexBuffer_ = 0;
            }
        }
    }

    bool uploadVertices()
    {
        constexpr std::size_t maxBytes = 4 * 1024 * 1024; // bounded GPU storage per slot
        const auto bytes = verts_.size() * sizeof(Vertex);
        if (! streamVertices_ || bytes > maxBytes)
            return false;
        const auto& g = *api_;
        const auto useClientVertices = [&]
        {
            g.bindBuffer(gl::kArrayBuffer, 0);
            g.deleteBuffers(static_cast<int>(vbos_.size()), vbos_.data());
            vbos_.fill(0);
            streamVertices_ = false;
            return false;
        };
        vboIndex_ = (vboIndex_ + 1) % vbos_.size();
        g.bindBuffer(gl::kArrayBuffer, vbos_[vboIndex_]);
        auto& capacity = vboCapacity_[vboIndex_];
        if (bytes > capacity)
        {
            const auto requested = std::min(maxBytes, std::max(bytes, capacity * 2));
            g.bufferData(gl::kArrayBuffer, static_cast<std::ptrdiff_t>(requested), nullptr, gl::kStreamDraw);
            if (g.getError() != gl::kNoError)
                return useClientVertices();
            capacity = requested;
        }
        g.bufferSubData(gl::kArrayBuffer, 0, static_cast<std::ptrdiff_t>(bytes), verts_.data());
        if (g.getError() != gl::kNoError)
            return useClientVertices();
        return true;
    }

    void bindVertices(int first, bool buffered)
    {
        const auto& g = *api_;
        const auto* base = reinterpret_cast<const char*>(verts_.data() + first);
        const auto pointer = [&](std::size_t member) -> const void*
        {
            return buffered ? reinterpret_cast<const void*>(static_cast<std::size_t>(first) * sizeof(Vertex) + member)
                            : base + member;
        };
        constexpr int stride = static_cast<int>(sizeof(Vertex));
        g.vertexAttribPointer(0, 2, gl::kFloat, 0, stride, pointer(offsetof(Vertex, x)));
        g.vertexAttribPointer(1, 2, gl::kFloat, 0, stride, pointer(offsetof(Vertex, u)));
        g.vertexAttribPointer(2, 4, gl::kFloat, 0, stride, pointer(offsetof(Vertex, lx)));
        g.vertexAttribPointer(3, 2, gl::kFloat, 0, stride, pointer(offsetof(Vertex, radius)));
        g.vertexAttribPointer(4, 4, gl::kUnsignedByte, 1, stride, pointer(offsetof(Vertex, rgba)));
    }

    void clearBackground()
    {
        const auto& g = *api_;
        g.clearColor(static_cast<float>((bg_ >> 16) & 0xFF) / 255.0f, static_cast<float>((bg_ >> 8) & 0xFF) / 255.0f,
                     static_cast<float>(bg_ & 0xFF) / 255.0f, 1.0f);
        g.clear(gl::kColorBufferBit);
    }

    void draw(bool clear = true)
    {
        if (clear)
            clearBackground();
        const bool buffered = beginGeometry();
        drawBatches(0, batches_.size(), buffered);
        endGeometry(buffered);
    }

    // Hands the built vertices to the driver, once for all the draws up to endGeometry. True: they are in a buffer.
    bool beginGeometry()
    {
        if (verts_.empty())
            return false;
        uploads_.vertexBytes += verts_.size() * sizeof(Vertex); // the VBO upload, or what the client-array draws read
        const bool buffered = uploadVertices();
        if (indexBuffer_ != 0)
            api_->bindBuffer(gl::kElementArrayBuffer, indexBuffer_);
        bindVertices(0, buffered);
        vertexBase_ = 0;
        return buffered;
    }

    void endGeometry(bool buffered)
    {
        if (indexBuffer_ != 0)
            api_->bindBuffer(gl::kElementArrayBuffer, 0);
        if (buffered)
            api_->bindBuffer(gl::kArrayBuffer, 0); // the backing-copy triangle still uses a client pointer
    }

    void drawBatches(std::size_t from, std::size_t to, bool buffered)
    {
        const auto& g = *api_;
        for (std::size_t i = from; i < to; ++i)
        {
            const auto& b = batches_[i];
            if (b.count <= 0)
                continue;
            if (b.imageCmd != nullptr)
                bindImage(*b.imageCmd->image, b.imageCmd->imageFilter);
            if (! indexed_)
            {
                g.drawArrays(gl::kTriangles, b.first, b.count);
                continue;
            }
            // Large lists reuse the indices with an offset vertex binding, preserving painter order across batches.
            constexpr int chunkVertices = kIndexedQuads * kQuadVertices;
            const int end = b.first + b.count;
            for (int first = b.first; first < end;)
            {
                const int chunk = first - first % chunkVertices;
                if (chunk != vertexBase_)
                {
                    bindVertices(chunk, buffered);
                    vertexBase_ = chunk;
                }
                const int count = std::min(end, chunk + chunkVertices) - first;
                const auto index = static_cast<std::size_t>((first - chunk) / kQuadVertices * kQuadIndices);
                const void* indices = indexBuffer_ != 0
                                          ? reinterpret_cast<const void*>(index * sizeof(std::uint16_t))
                                          : kQuadIndexBuffer.data() + index;
                g.drawElements(gl::kTriangles, count / kQuadVertices * kQuadIndices, gl::kUnsignedShort, indices);
                first += count;
            }
        }
    }

    // What an image texture holds: an image's pixels at a serial, and the frame that last drew it.
    struct Held
    {
        unsigned tex = 0;
        const std::uint32_t* pixels = nullptr;
        std::uint16_t width = 0, height = 0, stride = 0;
        std::uint64_t serial = 0, drawn = 0;
        ImageFilter filter = ImageFilter::Nearest;
    };
    static constexpr std::size_t kPersistentTextures = 8; // the theme art: DRIFTOS's flare, knob wash, print crops

    // A texture for images, initially sampled nearest, clamped; bound on the active unit.
    unsigned newImageTexture()
    {
        const auto& g = *api_;
        unsigned tex = 0;
        g.genTextures(1, &tex);
        g.bindTexture(gl::kTexture2D, tex);
        g.texParameteri(gl::kTexture2D, gl::kTextureMinFilter, static_cast<int>(gl::kNearest));
        g.texParameteri(gl::kTexture2D, gl::kTextureMagFilter, static_cast<int>(gl::kNearest));
        g.texParameteri(gl::kTexture2D, gl::kTextureWrapS, static_cast<int>(gl::kClampToEdge));
        g.texParameteri(gl::kTexture2D, gl::kTextureWrapT, static_cast<int>(gl::kClampToEdge));
        return tex;
    }

    // Binds the texture `img` is drawn from on unit 1, brought to its serial. A persistent image (static theme art)
    // keeps a texture of its own, so the images a frame shows are not uploaded again each frame; every other image
    // shares one texture, which a plug-in's screen then keeps to itself between its dirty-rectangle uploads.
    void bindImage(const Image& img, ImageFilter filter)
    {
        auto& held = img.persistent ? persistentTexture(img) : shared_;
        held.drawn = frames_;
        const auto& g = *api_;
        g.activeTexture(gl::kTexture0 + 1);
        g.bindTexture(gl::kTexture2D, held.tex);
        // Sampling belongs to the draw, even when the compact and expanded views share the same upload.
        if (held.filter != filter)
        {
            const int mode = static_cast<int>(filter == ImageFilter::Linear ? gl::kLinear : gl::kNearest);
            g.texParameteri(gl::kTexture2D, gl::kTextureMinFilter, mode);
            g.texParameteri(gl::kTexture2D, gl::kTextureMagFilter, mode);
            held.filter = filter;
        }
        upload(img, held);
        g.activeTexture(gl::kTexture0);
    }

    // The persistent texture that holds `img`, else a free one, else the one drawn longest ago, replaced whole. One
    // this frame has drawn is never replaced: with more persistent images in a frame than textures, the ones past the
    // last texture go through the shared texture each frame, and the others stay where they are (replacing the least
    // recently drawn would replace, in a repeating frame, exactly the image drawn next, and upload every one again).
    Held& persistentTexture(const Image& img)
    {
        Held* pick = &persistent_[0];
        for (auto& held : persistent_)
        {
            if (held.tex != 0 && held.pixels == img.pixels && held.width == img.width && held.height == img.height &&
                held.stride == img.stride)
                return held;
            const bool free = held.tex == 0 && pick->tex != 0;
            const bool older = (held.tex == 0) == (pick->tex == 0) && held.drawn < pick->drawn;
            if (free || older)
                pick = &held;
        }
        if (pick->tex != 0 && pick->drawn == frames_)
            return shared_;
        if (pick->tex == 0)
        {
            api_->activeTexture(gl::kTexture0 + 1);
            pick->tex = newImageTexture();
            pick->width = pick->height = 0; // no storage yet: the upload allocates it
        }
        pick->pixels = nullptr; // what it held is replaced whole
        return *pick;
    }

    // Brings the bound texture `held` to `img`'s serial: nothing when it holds it, its dirty rectangles when it holds
    // the serial before (same pixels, same size), else the whole image. GLES2 has no unpack row length: rows that are
    // not contiguous go through a scratch copy.
    void upload(const Image& img, Held& held)
    {
        const bool same =
            img.pixels == held.pixels && img.width == held.width && img.height == held.height && img.stride == held.stride;
        if (same && img.serial == held.serial)
            return;
        const auto& g = *api_;
        g.pixelStorei(gl::kUnpackAlignment, 4);
        if (img.width != held.width || img.height != held.height)
        {
            ++uploads_.textureAllocs;
            g.texImage2D(gl::kTexture2D, 0, static_cast<int>(gl::kRgba), img.width, img.height, 0, gl::kRgba,
                         gl::kUnsignedByte, nullptr);
        }
        const ImageRect whole {0, 0, img.width, img.height};
        const bool partial = same && img.serial == held.serial + 1 && ! img.dirty.empty();
        const std::span<const ImageRect> rects = partial ? img.dirty : std::span<const ImageRect>(&whole, 1);
        for (const auto& r : rects)
        {
            const int x = std::min<int>(r.x, img.width), y = std::min<int>(r.y, img.height);
            const int w = std::min<int>(r.w, img.width - x), h = std::min<int>(r.h, img.height - y);
            if (w <= 0 || h <= 0)
                continue;
            const std::uint32_t* src = img.pixels + static_cast<std::ptrdiff_t>(y) * img.stride + x;
            if (w != img.stride)
            {
                scratch_.resize(static_cast<std::size_t>(w) * static_cast<std::size_t>(h));
                for (int row = 0; row < h; ++row)
                    std::memcpy(scratch_.data() + static_cast<std::ptrdiff_t>(row) * w,
                                src + static_cast<std::ptrdiff_t>(row) * img.stride,
                                static_cast<std::size_t>(w) * sizeof(std::uint32_t));
                src = scratch_.data();
            }
            g.texSubImage2D(gl::kTexture2D, 0, x, y, w, h, gl::kRgba, gl::kUnsignedByte, src);
            uploads_.textureBytes += static_cast<std::size_t>(w) * static_cast<std::size_t>(h) * sizeof(std::uint32_t);
        }
        g.pixelStorei(gl::kUnpackAlignment, 1);
        held.pixels = img.pixels;
        held.width = img.width;
        held.height = img.height;
        held.stride = img.stride;
        held.serial = img.serial;
    }

    bool fail(std::string& error, const std::string& what)
    {
        error = "gles2: " + what;
        return false;
    }

    unsigned shader(unsigned type, const char* src, std::string& error)
    {
        const auto& g = *api_;
        const unsigned s = g.createShader(type);
        g.shaderSource(s, 1, &src, nullptr);
        g.compileShader(s);
        int ok = 0;
        g.getShaderiv(s, gl::kCompileStatus, &ok);
        if (ok == 0)
        {
            char log[512] = "";
            g.getShaderInfoLog(s, sizeof log, nullptr, log);
            g.deleteShader(s);
            fail(error, std::string("shader compile: ") + log);
            return 0;
        }
        return s;
    }

    unsigned linkProgram(const char* vertex, const char* fragment, std::span<const char* const> attribs,
                         std::string& error)
    {
        const auto& g = *api_;
        const unsigned vs = shader(gl::kVertexShader, vertex, error);
        if (vs == 0)
            return 0;
        const unsigned fs = shader(gl::kFragmentShader, fragment, error);
        if (fs == 0)
        {
            g.deleteShader(vs);
            return 0;
        }
        const unsigned program = g.createProgram();
        g.attachShader(program, vs);
        g.attachShader(program, fs);
        for (unsigned i = 0; i < attribs.size(); ++i)
            g.bindAttribLocation(program, i, attribs[i]);
        g.linkProgram(program);
        g.deleteShader(vs);
        g.deleteShader(fs);
        int linked = 0;
        g.getProgramiv(program, gl::kLinkStatus, &linked);
        if (linked == 0)
        {
            char log[512] = "";
            g.getProgramInfoLog(program, sizeof log, nullptr, log);
            fail(error, std::string("shader link: ") + log);
            g.deleteProgram(program);
            return 0;
        }
        return program;
    }

    bool buildProgram(std::string& error)
    {
        constexpr const char* attribs[] = {"a_pos", "a_uv", "a_shape", "a_rs", "a_col"};
        program_ = linkProgram(kVertexShader, kFragmentShader, attribs, error);
        if (program_ == 0)
            return false;
        const auto& g = *api_;
        g.useProgram(program_);
        g.uniform2f(g.getUniformLocation(program_, "u_scale"), 2.0f / static_cast<float>(w_),
                    -2.0f / static_cast<float>(h_));
        g.uniform1i(g.getUniformLocation(program_, "u_atlas"), 0);
        g.uniform1i(g.getUniformLocation(program_, "u_image"), 1);
        for (unsigned i = 0; i < 5; ++i)
            g.enableVertexAttribArray(i);
        return true;
    }

    // The canvas background: the first command when it is a fill of the whole canvas, else black.
    static std::uint32_t background(const DrawList& list) noexcept
    {
        const auto cmds = list.commands();
        if (! cmds.empty() && cmds.front().op == DrawCmd::Op::Fill && cmds.front().rect.x <= 0 && cmds.front().rect.y <= 0)
            return cmds.front().argb;
        return 0;
    }

    static std::uint32_t faded(std::uint32_t argb, float weight) noexcept
    {
        const auto a = static_cast<std::uint32_t>(std::lround(static_cast<float>(argb >> 24) * weight));
        return (argb & 0x00FFFFFFu) | (a << 24);
    }

    void quad(float x0, float y0, float x1, float y1, float u0, float v0, float u1, float v1, float cx, float cy,
              float hw, float hh, float r, float sw, std::uint32_t argb)
    {
        quad(x0, y0, x1, y1, u0, v0, u1, v1, cx, cy, hw, hh, r, sw, argb, argb);
    }
    // The left two vertices take `argb`, the right two `argbRight` (a horizontal ramp: the fade of clipped text).
    void quad(float x0, float y0, float x1, float y1, float u0, float v0, float u1, float v1, float cx, float cy,
              float hw, float hh, float r, float sw, std::uint32_t argb, std::uint32_t argbRight)
    {
        const auto bytes = [](std::uint32_t v) {
            return std::array<std::uint8_t, 4>{static_cast<std::uint8_t>(v >> 16), static_cast<std::uint8_t>(v >> 8),
                                               static_cast<std::uint8_t>(v), static_cast<std::uint8_t>(v >> 24)};
        };
        const std::array<std::uint8_t, 4> sides[2] = {bytes(argb), bytes(argbRight)};
        const float xs[kQuadVertices] = {x0, x1, x0, x1}, ys[kQuadVertices] = {y0, y0, y1, y1};
        const float us[kQuadVertices] = {u0, u1, u0, u1}, vs[kQuadVertices] = {v0, v0, v1, v1};
        const int count = indexed_ ? kQuadVertices : kQuadIndices;
        // Client triangles need the same diagonal and winding as the indexed path.
        constexpr int fallback[kQuadIndices] = {0, 1, 2, 2, 1, 3};
        for (int i = 0; i < count; ++i)
        {
            const int k = indexed_ ? i : fallback[i];
            const auto& c = sides[k & 1]; // vertices 1 and 3 are the right side
            verts_.push_back({xs[k], ys[k], us[k], vs[k], xs[k] - cx, ys[k] - cy, hw, hh, r, sw,
                              {c[0], c[1], c[2], c[3]}, 0});
        }
    }

    // Where a bar's quad ends for an edge at `at`: with the pixels that the edge goes through (whose centres are less
    // than half a pixel outside), and none beyond an edge that lies between two pixels. A column of a curve is one
    // pixel wide: with a margin each side, the shader would work out three pixels for it and draw one.
    static float reach(float at, float outward) noexcept
    {
        const auto whole = static_cast<float>(static_cast<int>(at + 0.5f));
        return std::abs(at - whole) < 1.0f / 512 ? whole : at + outward * 0.625f;
    }

    // An Op::Fills: every bar as quad() has a fill without a radius, but for the reach of its margins.
    void bars(std::span<const Bar> bars, float ox, float oy, const IRect* region)
    {
        const float s = atlas_.scale();
        constexpr int corners[kQuadIndices] = {0, 1, 2, 2, 1, 3}; // as quad() has them without an index buffer
        const auto count = static_cast<std::size_t>(indexed_ ? kQuadVertices : kQuadIndices);
        const auto first = verts_.size();
        verts_.resize(first + bars.size() * count);
        auto* out = verts_.data() + first;
        constexpr float kAnywhere = std::numeric_limits<float>::max();
        const float fromX = region != nullptr ? static_cast<float>(region->x0) : -kAnywhere,
                    fromY = region != nullptr ? static_cast<float>(region->y0) : -kAnywhere,
                    toX = region != nullptr ? static_cast<float>(region->x1) : kAnywhere,
                    toY = region != nullptr ? static_cast<float>(region->y1) : kAnywhere;
        for (const auto& bar : bars)
        {
            const float x0 = ox + bar.rect.x * s, y0 = oy + bar.rect.y * s;
            const float hw = bar.rect.w * s * 0.5f, hh = bar.rect.h * s * 0.5f;
            const float left = reach(x0, -1), top = reach(y0, -1);
            const float right = reach(x0 + 2 * hw, 1), bottom = reach(y0 + 2 * hh, 1);
            if (left >= toX || right <= fromX || top >= toY || bottom <= fromY)
                continue;
            const float cx = x0 + hw, cy = y0 + hh;
            const auto corner = [&](float x, float y) -> Vertex
            {
                return {x, y, -1, -1, x - cx, y - cy, hw, hh, 0, 0,
                        {static_cast<std::uint8_t>(bar.argb >> 16), static_cast<std::uint8_t>(bar.argb >> 8),
                         static_cast<std::uint8_t>(bar.argb), static_cast<std::uint8_t>(bar.argb >> 24)}, 0};
            };
            const Vertex four[kQuadVertices] = {corner(left, top), corner(right, top), corner(left, bottom),
                                                corner(right, bottom)};
            if (indexed_)
                std::ranges::copy(four, out);
            else
                for (std::size_t i = 0; i < count; ++i)
                    out[i] = four[corners[i]];
            out += count;
        }
        verts_.resize(static_cast<std::size_t>(out - verts_.data()));
    }

    struct Batch
    {
        int first = 0, count = 0;
        const DrawCmd* imageCmd = nullptr; // the image and sampling mode for this batch
    };

    // A batch ends where an image starts (its texture is brought up to date before its draw).
    void cut(const DrawCmd* next)
    {
        const int at = static_cast<int>(verts_.size());
        if (batches_.empty() || at > batches_.back().first)
            batches_.push_back({at, 0, next});
        else
            batches_.back().imageCmd = next;
    }

    void build(const DrawList& list, const IRect* region = nullptr, Pass pass = Pass::All)
    {
        verts_.clear();
        batches_.clear();
        append(list, region, pass);
    }

    // The list's vertices after those already built, in batches of their own.
    void append(const DrawList& list, const IRect* region, Pass pass)
    {
        const std::size_t firstBatch = batches_.size();
        batches_.push_back({static_cast<int>(verts_.size()), 0, nullptr});
        // The canvas at the atlas's scale (glyph metrics are surface pixels at that scale), centred like the soft path.
        const float s = atlas_.scale();
        const float ox = std::round((static_cast<float>(w_) - 1280.0f * s) * 0.5f); // lint-ok: the canvas size
        const float oy = std::round((static_cast<float>(h_) - 768.0f * s) * 0.5f);  // lint-ok: the canvas size
        const float aw = 1.0f / static_cast<float>(atlas_.width()), ah = 1.0f / static_cast<float>(atlas_.height());
        const auto visible = [region](float left, float top, float right, float bottom)
        {
            return region == nullptr ||
                   (left < region->x1 && right > region->x0 && top < region->y1 && bottom > region->y0);
        };
        const auto commands = list.commands();
        // The area each command can touch, as the damage was found from: outside the region, a text is not laid out.
        const auto bounds = damage_.commandBounds();
        const bool bounded = region != nullptr && bounds.size() == commands.size();
        const auto touches = [&](const RectF& r)
        {
            return visible(ox + r.x * s - 1, oy + r.y * s - 1, ox + (r.x + r.w) * s + 1, oy + (r.y + r.h) * s + 1);
        };
        const std::size_t count = pass == Pass::Marquees ? marqueeCount_ : commands.size();
        for (std::size_t index = 0; index < count; ++index)
        {
            const auto& c = commands[pass == Pass::Marquees ? marqueeIndices_[index] : index];
            if (pass == Pass::Backdrop && c.marquee)
                continue;
            if (c.op == DrawCmd::Op::Image)
            {
                if (c.image == nullptr)
                    continue;
                const float x0 = ox + c.rect.x * s, y0 = oy + c.rect.y * s;
                const float x1 = x0 + c.rect.w * s, y1 = y0 + c.rect.h * s;
                if (! visible(x0, y0, x1, y1))
                    continue;
                cut(&c);
                if (c.image->smoothRing())
                {
                    // Split at the centre of the repeated texel. Both quads see the same colour there,
                    // even on GLES2 where a non-power-of-two texture must clamp at its edges.
                    const float w = c.image->width, start = c.image->turn + c.image->offset();
                    const float span = w - 2, end = start + span, split = w - 0.5f;
                    const float seam = end <= split ? x1 : x0 + (split - start) * (x1 - x0) / span;
                    quad(x0, y0, seam, y1, start / w, 0, std::min(end, split) / w, 1, 0, 0, 0, 0, 0, -1, c.argb);
                    if (end > split)
                        quad(seam, y0, x1, y1, 0.5f / w, 0, (end - (w - 1)) / w, 1, 0, 0, 0, 0, 0, -1, c.argb);
                }
                else if (c.image->turn == 0)
                    quad(x0, y0, x1, y1, 0, 0, 1, 1, 0, 0, 0, 0, 0, -1, c.argb);
                else // the ring from its turn to its end, then from its start
                {
                    const float turn = static_cast<float>(c.image->turn) / static_cast<float>(c.image->width);
                    const float seam = x1 - turn * (x1 - x0);
                    quad(x0, y0, seam, y1, turn, 0, 1, 1, 0, 0, 0, 0, 0, -1, c.argb);
                    quad(seam, y0, x1, y1, 0, 0, turn, 1, 0, 0, 0, 0, 0, -1, c.argb);
                }
                cut(nullptr);
                continue;
            }
            if (c.op == DrawCmd::Op::Text)
            {
                if (bounded && ! touches(bounds[pass == Pass::Marquees ? marqueeIndices_[index] : index]))
                    continue;
                const auto& m = atlas_.metrics(c.style);
                const float centreY = oy + c.rect.y * s;
                if (region != nullptr && (centreY - 2 * m.sizePx >= region->y1 || centreY + 2 * m.sizePx <= region->y0))
                    continue;
                const auto text = list.textOf(c);
                float pen = ox + c.rect.x * s;
                const float tracking = c.tracking * s;
                const float shift = static_cast<float>(c.scrollPixels);
                const bool clipped = c.textClip.active();
                const float clipLeft = clipped ? std::round(ox + c.textClip.left * s) : 0.0f;
                const float clipRight = clipped ? std::round(ox + c.textClip.right * s) : 0.0f;
                if (c.align != Align::Left)
                {
                    const float w = atlas_.measure(c.style, text, tracking);
                    pen -= c.align == Align::Centre ? w * 0.5f : w;
                }
                if (clipped && ! visible(clipLeft, centreY - 2 * m.sizePx, clipRight, centreY + 2 * m.sizePx))
                    continue;
                const float baseline = centreY + m.baselineBelowCentre();
                ClipFade fade;
                if (clipped && atlas_.refined())
                {
                    const float w = atlas_.measure(c.style, text, tracking);
                    fade = ClipFade::of(clipLeft, clipRight, pen - shift, pen + w - shift, kClipFadeLpx * s);
                }
                atlas_.layout(c.style, text, pen, tracking, [&](const GlyphAtlas::Glyph& g, int x) noexcept {
                    const float gx = static_cast<float>(x) - shift, gy = std::round(baseline + g.top);
                    const float gw = static_cast<float>(g.w), gh = static_cast<float>(g.h);
                    const float x0 = clipped ? std::max(gx, clipLeft) : gx;
                    const float x1 = clipped ? std::min(gx + gw, clipRight) : gx + gw;
                    if (x1 > x0 && visible(x0, gy, x1, gy + gh))
                    {
                        const float v0 = static_cast<float>(g.y) * ah;
                        auto piece = [&](float a, float b) // a strip of the glyph, its ink weighed by the fade at each end
                        {
                            const float u0 = (static_cast<float>(g.x) + a - gx) * aw;
                            const float u1 = (static_cast<float>(g.x) + b - gx) * aw;
                            quad(a, gy, b, gy + gh, u0, v0, u1, v0 + gh * ah, 0, 0, 0, 0, 0, 0,
                                 faded(c.argb, fade.at(a)), faded(c.argb, fade.at(b)));
                        };
                        if (! fade.any())
                        {
                            const float u0 = (static_cast<float>(g.x) + x0 - gx) * aw;
                            const float u1 = (static_cast<float>(g.x) + x1 - gx) * aw;
                            quad(x0, gy, x1, gy + gh, u0, v0, u1, v0 + gh * ah, 0, 0, 0, 0, 0, 0, c.argb);
                            return;
                        }
                        // The fade is linear between these points (where each side's ramp ends, and where the two
                        // ramps meet on a clip narrower than both): the colours interpolate exactly between them.
                        float cuts[5] = {x0, fade.left + fade.width, fade.right - fade.width,
                                         (fade.left + fade.right) * 0.5f, x1};
                        std::sort(cuts + 1, cuts + 4);
                        float a = x0;
                        for (int k = 1; k < 5; ++k)
                            if (cuts[k] > a && cuts[k] <= x1)
                            {
                                piece(a, cuts[k]);
                                a = cuts[k];
                            }
                    }
                });
                continue;
            }
            if (c.op == DrawCmd::Op::Fills)
            {
                if (visible(ox + c.rect.x * s - 1, oy + c.rect.y * s - 1, ox + c.rect.right() * s + 1,
                            oy + c.rect.bottom() * s + 1))
                    bars(list.barsOf(c), ox, oy, region);
                continue;
            }
            const float x0 = ox + c.rect.x * s, y0 = oy + c.rect.y * s;
            const float hw = c.rect.w * s * 0.5f, hh = c.rect.h * s * 0.5f;
            const float cx = x0 + hw, cy = y0 + hh;
            const float sw = c.op == DrawCmd::Op::Stroke ? c.strokeWidth * s : 0.0f;
            const float r = std::min(c.radius * s, std::min(hw, hh));
            const float grow = sw * 0.5f + 1.0f; // room for the outline and the anti-aliased edge
            const float left = x0 - grow, top = y0 - grow, right = x0 + 2 * hw + grow, bottom = y0 + 2 * hh + grow;
            if (visible(left, top, right, bottom))
                quad(left, top, right, bottom, -1, -1, -1, -1, cx, cy, hw, hh, r, sw, c.argb);
        }
        for (std::size_t k = firstBatch; k < batches_.size(); ++k)
            batches_[k].count =
                (k + 1 < batches_.size() ? batches_[k + 1].first : static_cast<int>(verts_.size())) - batches_[k].first;
    }

    hal::RenderSurface& surface_;
    const GlyphAtlas& atlas_;
    const hal::Gles2Api* api_ = nullptr;
    int w_ = 0, h_ = 0;
    unsigned program_ = 0, atlasTex_ = 0;
    std::array<unsigned, 3> vbos_ {};
    std::array<std::size_t, 3> vboCapacity_ {};
    std::size_t vboIndex_ = 0;
    unsigned indexBuffer_ = 0;
    bool indexed_ = false, streamVertices_ = false;
    std::vector<Vertex> verts_;
    std::vector<Batch> batches_;
    std::vector<std::size_t> regionEnds_; // paintBacking: where each rectangle's batches end
    int vertexBase_ = 0;                  // the vertex the attributes are bound from
    Held shared_ {0, nullptr, 1, 1, 0, 0, 0}; // starts as one white pixel
    std::array<Held, kPersistentTextures> persistent_ {};
    std::uint64_t frames_ = 0;
    std::vector<std::uint32_t> scratch_;
    std::uint32_t bg_ = 0;
    std::string info_;
    unsigned backingFbo_ = 0, backingTex_ = 0, copyProgram_ = 0;
    bool read565_ = false;      // viewer captures read 5:6:5 (chooseCaptureFormat)
    bool copyReadable_ = false; // and can be read from the stored copy in that layout
    const std::uint64_t id_ = nextRendererId.fetch_add(1);
    std::uint64_t serial_ = 1;          // frames presented, plus one (a capture's serial 0 means never filled here)
    std::vector<std::uint64_t> bandAt_; // per band of FrameCapture::kBand rows: serial_ of the last frame drawn there
    bool marqueeChecked_ = false;
    Backing backing_ = Backing::None;
    std::array<std::size_t, kMaxMarqueesOnTop> marqueeIndices_{};
    std::size_t marqueeCount_ = 0;
    long marqueePixels_ = 0;
    unsigned steadyScrollFrames_ = 0;
    FrameDamage damage_;
    struct Uploads
    {
        std::size_t textureBytes = 0, vertexBytes = 0;
        int textureAllocs = 0;
    } uploads_; // the frame being rendered (FrameTiming's upload fields)
};
} // namespace

std::unique_ptr<Renderer> makeGlesRenderer(hal::RenderSurface& surface, const GlyphAtlas& atlas, std::string& error)
{
    if (! atlas.loaded())
    {
        error = "gles2: the glyph atlas is not loaded";
        return nullptr;
    }
    auto r = std::make_unique<GlesRenderer>(surface, atlas);
    if (! r->init(error))
        return nullptr;
    return r;
}
} // namespace gui
