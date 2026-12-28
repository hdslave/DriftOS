// A GLES2 render surface without a GPU: every entry point of hal::Gles2Api is a stub that succeeds, and the calls that
// hand data to the driver (texImage2D, texSubImage2D, bufferData, bufferSubData) are recorded, so the GLES2 backend's
// own bookkeeping (gui::FrameTiming's upload fields) can be checked headless. Nothing is drawn: pixels are not
// checked here (the GPU tests in platform_linux_gpu compare them against the soft rasteriser). Header-only.
#pragma once

#include "hal/Display.h"
#include "hal/Gles2.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <type_traits>
#include <utility>
#include <vector>

namespace fakegles
{
// What the stubs saw since the last reset() (one fake surface at a time: the stubs are plain function pointers).
struct Record
{
    std::size_t texImageBytes = 0;  // pixel data given to texImage2D (null data counts 0)
    int texImageCalls = 0;          // texImage2D calls, data or not
    std::size_t texSubImageBytes = 0;
    std::size_t bufferBytes = 0;    // bufferSubData, plus bufferData with data
    int bufferUploads = 0;          // the calls that brought them
    std::vector<std::array<int, 4>> scissors; // the rectangles set, in GL's bottom-up coordinates
    std::vector<std::byte> vertices; // the latest bufferSubData, or bufferData with data
    int texturesMade = 0;           // names genTextures handed out
    int texturesDeleted = 0;        // names given to deleteTextures
    // The backend draws its batches with drawElements (always, with these stubs), and only the stored copy's
    // full-screen triangle with drawArrays: so imageAtDraw and framebufferAtDraw are the batches, copies the copies.
    std::vector<unsigned> imageAtDraw;       // the texture bound on unit 1 (the image unit) at each batch draw
    std::vector<std::pair<unsigned, int>> imageFilters; // filter changes on unit 1
    std::vector<unsigned> framebufferAtDraw; // the framebuffer bound at each batch draw (0: the window)
    int copies = 0;                          // drawArrays calls: the stored copy drawn to the window
    std::vector<std::pair<unsigned, unsigned>> reads; // format and type of each readPixels
    struct Read
    {
        unsigned framebuffer = 0; // bound when it read (0: the window)
        int y = 0, height = 0;    // GL rows, from the bottom
        int presents = 0;         // frames presented since the last reset() when it read
    };
    std::vector<Read> readAt; // where each readPixels read
    int presents = 0;
    void reset() { *this = {}; }
};

inline Record& record() noexcept
{
    static Record r;
    return r;
}

// The active texture unit and each unit's bound texture: GL state, so record().reset() leaves it.
struct Bindings
{
    unsigned unit = 0;
    std::array<unsigned, 8> bound {};
    unsigned framebuffer = 0;
};

inline Bindings& bindings() noexcept
{
    static Bindings b;
    return b;
}

template <class R>
R zero() noexcept
{
    if constexpr (! std::is_void_v<R>)
        return R {};
}

inline hal::Gles2Api api()
{
    hal::Gles2Api table;
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-parameter"
#define FAKE_GLES2_STUB(member, name, ret, params) table.member = [] params -> ret { return zero<ret>(); };
    APP_HAL_GLES2(FAKE_GLES2_STUB)
#undef FAKE_GLES2_STUB
    static unsigned nextName = 1;
    const auto gen = [](int n, unsigned* names)
    {
        for (int i = 0; i < n; ++i)
            names[i] = nextName++;
    };
    table.genTextures = [](int n, unsigned* names)
    {
        for (int i = 0; i < n; ++i)
            names[i] = nextName++;
        record().texturesMade += n;
    };
    table.deleteTextures = [](int n, const unsigned*) { record().texturesDeleted += n; };
    table.activeTexture = [](unsigned unit) { bindings().unit = (unit - 0x84C0u) % 8u; }; // GL_TEXTURE0
    table.bindTexture = [](unsigned, unsigned texture) { bindings().bound[bindings().unit] = texture; };
    table.texParameteri = [](unsigned, unsigned name, int value)
    {
        if (bindings().unit == 1 && (name == hal::gl::kTextureMinFilter || name == hal::gl::kTextureMagFilter))
            record().imageFilters.emplace_back(name, value);
    };
    table.bindFramebuffer = [](unsigned, unsigned framebuffer) { bindings().framebuffer = framebuffer; };
    table.drawArrays = [](unsigned, int, int) { ++record().copies; };
    table.readPixels = [](int, int y, int, int height, unsigned format, unsigned type, void*)
    {
        record().reads.emplace_back(format, type);
        record().readAt.push_back({bindings().framebuffer, y, height, record().presents});
    };
    table.drawElements = [](unsigned, int, unsigned, const void*)
    {
        record().imageAtDraw.push_back(bindings().bound[1]);
        record().framebufferAtDraw.push_back(bindings().framebuffer);
    };
    table.genBuffers = gen;
    table.genFramebuffers = gen;
    table.createShader = [](unsigned) -> unsigned { return nextName++; };
    table.createProgram = []() -> unsigned { return nextName++; };
    table.getShaderiv = [](unsigned, unsigned, int* params) { *params = 1; };
    table.getProgramiv = [](unsigned, unsigned, int* params) { *params = 1; };
    table.getIntegerv = [](unsigned, int* data) { *data = 8; };
    table.checkFramebufferStatus = [](unsigned) -> unsigned { return 0x8CD5; }; // GL_FRAMEBUFFER_COMPLETE
    table.getString = [](unsigned) -> const unsigned char* { return reinterpret_cast<const unsigned char*>("fake"); };
    table.texImage2D = [](unsigned, int, int, int width, int height, int, unsigned, unsigned, const void* pixels)
    {
        ++record().texImageCalls;
        if (pixels != nullptr)
            record().texImageBytes += static_cast<std::size_t>(width) * static_cast<std::size_t>(height) * 4;
    };
    table.texSubImage2D = [](unsigned, int, int, int, int width, int height, unsigned, unsigned, const void*)
    { record().texSubImageBytes += static_cast<std::size_t>(width) * static_cast<std::size_t>(height) * 4; };
    table.bufferData = [](unsigned target, std::ptrdiff_t size, const void* data, unsigned)
    {
        if (data == nullptr || target != hal::gl::kArrayBuffer)
            return;
        record().bufferBytes += static_cast<std::size_t>(size);
        ++record().bufferUploads;
        record().vertices.assign(static_cast<const std::byte*>(data), static_cast<const std::byte*>(data) + size);
    };
    table.bufferSubData = [](unsigned target, std::ptrdiff_t, std::ptrdiff_t size, const void* data)
    {
        if (target != hal::gl::kArrayBuffer)
            return;
        record().bufferBytes += static_cast<std::size_t>(size);
        ++record().bufferUploads;
        record().vertices.assign(static_cast<const std::byte*>(data), static_cast<const std::byte*>(data) + size);
    };
    table.scissor = [](int x, int y, int w, int h) { record().scissors.push_back({x, y, w, h}); };
#pragma GCC diagnostic pop
    return table;
}

class Surface final : public hal::RenderSurface
{
public:
    explicit Surface(hal::Size size, bool vertexBuffers = true) : size_(size), api_(api())
    {
        if (! vertexBuffers)
            api_.genBuffers = nullptr; // client-side vertex arrays (the backend's fallback)
    }
    hal::RenderBackend backend() const noexcept override { return hal::RenderBackend::Gles2; }
    hal::Size size() const noexcept override { return size_; }
    bool makeCurrent() noexcept override { return true; }
    const hal::Gles2Api* gles() const noexcept override { return &api_; }
    hal::Gles2Api& table() noexcept { return api_; } // to swap a stub before a renderer is made
    void present(std::span<const hal::Rect> damage) override
    {
        damage_.assign(damage.begin(), damage.end());
        ++presents_;
        ++record().presents;
    }
    int presents() const noexcept { return presents_; }
    const std::vector<hal::Rect>& damage() const noexcept { return damage_; } // of the last one

private:
    hal::Size size_;
    hal::Gles2Api api_;
    std::vector<hal::Rect> damage_;
    int presents_ = 0;
};
} // namespace fakegles
