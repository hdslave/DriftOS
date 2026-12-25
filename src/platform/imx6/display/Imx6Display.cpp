// The unit's screen (see Imx6Display.h).
#include "platform/imx6/display/Imx6Display.h"

#include "base/Log.h"
#include "base/os/DynLib.h"
#include "platform/imx6/display/BacklightPath.h"
#include "platform/imx6/io/ScreenMath.h"
#include "platform/shared/Settings.h"
#include "platform/shared/linux/display/EglSurface.h"

#include <fcntl.h>
#include <linux/fb.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <limits>
#include <span>
#include <vector>

namespace platform::imx6
{
namespace gl = shared::linux_gl;

namespace
{
constexpr gl::GlDriver kVivanteFb {"vivante-fb", "libGAL-fb.so", "libEGL-fb.so", "libGLESv2-fb.so.2.0.0"};
constexpr char kPrimaryFb[] = "/dev/fb0";

int readInt(const std::string& path, int fallback)
{
    std::ifstream in(path);
    int v = fallback;
    if (in >> v)
        return v;
    return fallback;
}

// The -fb flavour's window system: a display per frame buffer, a window on it.
struct FbApi
{
    base::os::DynLib gal, egl; // the -fb flavour, kept loaded (makeEglSurface opens the same libraries again)
    void* (*getDisplayByIndex)(int) = nullptr;
    void (*getDisplayGeometry)(void*, int*, int*) = nullptr;
    void* (*createWindow)(void*, int, int, int, int) = nullptr;
};

FbApi& fbApi()
{
    static FbApi api;
    return api;
}

// The soft surface: the GUI's XRGB8888 back buffer, converted into the mapped RGB565 frame buffer on present().
class FbSoftSurface final : public hal::RenderSurface
{
public:
    FbSoftSurface(int fd, void* map, std::size_t mapBytes, int stridePixels, hal::Size size)
        : fd_(fd), map_(static_cast<std::uint16_t*>(map)), mapBytes_(mapBytes), stridePixels_(stridePixels), size_(size),
          pixels_(static_cast<std::size_t>(size.width) * static_cast<std::size_t>(size.height))
    {
        back_.pixels = pixels_.data();
        back_.strideBytes = size.width * 4;
        back_.size = size;
        back_.format = hal::PixelFormat::Xrgb8888;
    }
    ~FbSoftSurface() override { ::munmap(map_, mapBytes_); }

    hal::RenderBackend backend() const noexcept override { return hal::RenderBackend::Soft; }
    hal::Size size() const noexcept override { return size_; }
    bool keepsBackBuffer() const noexcept override { return true; }
    hal::FrameBuffer* backBuffer() noexcept override { return &back_; }
    void present(std::span<const hal::Rect> damage) override
    {
        const hal::Rect whole {0, 0, size_.width, size_.height};
        const std::span<const hal::Rect> rects = damage.empty() ? std::span<const hal::Rect>(&whole, 1) : damage;
        int arg = 0;
        (void) ::ioctl(fd_, FBIO_WAITFORVSYNC, &arg); // best effort: copy right after the vertical blank
        for (const auto& r : rects)
        {
            const int x0 = std::clamp(r.x, 0, size_.width), x1 = std::clamp(r.x + r.width, 0, size_.width);
            const int y0 = std::clamp(r.y, 0, size_.height), y1 = std::clamp(r.y + r.height, 0, size_.height);
            for (int y = y0; y < y1; ++y)
                io::toRgb565(pixels_.data() + static_cast<std::size_t>(y) * static_cast<std::size_t>(size_.width) +
                             static_cast<std::size_t>(x0),
                         map_ + static_cast<std::size_t>(y) * static_cast<std::size_t>(stridePixels_) + x0,
                         x1 - x0);
        }
    }

private:
    int fd_;
    std::uint16_t* map_; // the frame buffer: RGB565, line_length / 2 pixels per row
    std::size_t mapBytes_;
    int stridePixels_;
    hal::Size size_;
    std::vector<std::uint32_t> pixels_;
    hal::FrameBuffer back_;
};
} // namespace

Imx6Display::Imx6Display(const hal::PlatformSettings& settings)
    : fbDevice_(shared::setting(settings, "fb_device", kPrimaryFb)),
      backlightDir_(shared::setting(settings, "backlight", "/sys/class/backlight/pwm-backlight.1"))
{
    fb_ = ::open(fbDevice_.c_str(), O_RDWR | O_CLOEXEC);
    const auto which = shared::setting(settings, "display");
    if (which == "x11" || (which.empty() && fb_ < 0 && std::getenv("DISPLAY") != nullptr))
    {
        shared::linux_x11::X11WindowOptions o; // unmanaged: borderless, covering the screen, no cursor
        o.threads = true; // the emulator's shim sends the touches from a thread of its own
        auto w = shared::linux_x11::X11Window::open(o);
        if (w)
        {
            window_ = std::move(w.value());
            size_ = window_->size();
            note_ = "X11 window";
        }
        else
            note_ = "no X11 window: " + w.error().message;
    }
    fb_var_screeninfo var {};
    if (fb_ >= 0 && ::ioctl(fb_, FBIOGET_VSCREENINFO, &var) == 0 && var.xres > 0 && var.yres > 0)
        size_ = {static_cast<int>(var.xres), static_cast<int>(var.yres)};
    if (backlightDir_ != "none")
    {
        std::error_code error;
        const auto dir = resolveBacklightDir(backlightDir_, "/sys/class/backlight/backlight", error);
        if (! dir.empty())
        {
            backlightDir_ = dir.string();
            backlightMax_ = readInt(backlightDir_ + "/max_brightness", 0);
        }
        else if (! error)
            APP_LOG_WARN("display", "backlight: refusing unsafe sysfs node %s (INV-MS-BL)", backlightDir_.c_str());
    }
}

Imx6Display::~Imx6Display()
{
    window_.reset();
    if (fb_ >= 0)
        ::close(fb_);
}

std::string Imx6Display::describe() const
{
    return (window_ ? std::string("X11") : fbDevice_) + " " + std::to_string(size_.width) + "x" + std::to_string(size_.height) +
           (note_.empty() ? "" : " (" + note_ + ")") + (backlightMax_ > 0 ? ", backlight" : ", no backlight");
}

base::Result<std::unique_ptr<hal::RenderSurface>> Imx6Display::createSurface(hal::RenderBackend backend)
{
    if (window_)
    {
        if (backend == hal::RenderBackend::Gles2)
            return gl::makeEglSurface(*window_, gl::kVivanteX11);
        return shared::linux_x11::makeX11SoftSurface(*window_);
    }
    auto surface = backend == hal::RenderBackend::Gles2 ? createGles2() : createSoft();
    framebufferUsed_ = framebufferUsed_ || surface.ok();
    return surface;
}

base::Result<std::unique_ptr<hal::RenderSurface>> Imx6Display::createGles2()
{
    using R = base::Result<std::unique_ptr<hal::RenderSurface>>;
    if (fb_ < 0)
        return R::failure("No frame buffer", fbDevice_);
    if (fbDevice_ != kPrimaryFb)
    {
        // Vivante opens index 0 separately. Only accept another path if it refers to the same device.
        struct stat selected {}, primary {};
        if (::fstat(fb_, &selected) != 0 || ::stat(kPrimaryFb, &primary) != 0 ||
            ! S_ISCHR(selected.st_mode) || ! S_ISCHR(primary.st_mode) || selected.st_rdev != primary.st_rdev)
            return R::failure("Vivante GLES2 requires the primary frame buffer", fbDevice_);
    }
    // Pin the page count before loading Vivante so EGL can use the existing framebuffer allocation.
    fb_var_screeninfo var {};
    fb_fix_screeninfo fix {};
    int pages = 1;
    if (::ioctl(fb_, FBIOGET_VSCREENINFO, &var) == 0 && ::ioctl(fb_, FBIOGET_FSCREENINFO, &fix) == 0)
    {
        const char* requested = std::getenv("FB_MULTI_BUFFER");
        const bool singlePageRequested = requested != nullptr && std::strcmp(requested, "1") == 0;
        pages = io::framebufferPageCount(var.yres, var.yres_virtual, fix.line_length, fix.smem_len, singlePageRequested);
    }
    if (::setenv("FB_MULTI_BUFFER", pages == 2 ? "2" : "1", 1) != 0)
        return R::failure("Cannot configure the frame buffer for GLES2", std::strerror(errno));
    auto& api = fbApi();
    if (! api.egl.loaded())
    {
        auto gal = base::os::DynLib::open(kVivanteFb.gal);
        if (! gal)
            return R::failure("The graphics driver is missing", gal.error().detail);
        api.gal = std::move(gal.value());
        auto egl = base::os::DynLib::open(kVivanteFb.egl);
        if (! egl)
            return R::failure("The graphics driver is missing", egl.error().detail);
        api.egl = std::move(egl.value());
        api.getDisplayByIndex = api.egl.function<void* (*)(int)>("fbGetDisplayByIndex");
        api.getDisplayGeometry = api.egl.function<void (*)(void*, int*, int*)>("fbGetDisplayGeometry");
        api.createWindow = api.egl.function<void* (*)(void*, int, int, int, int)>("fbCreateWindow");
    }
    if (api.getDisplayByIndex == nullptr || api.createWindow == nullptr)
        return R::failure("The graphics driver has no frame buffer windows", kVivanteFb.egl);
    void* display = api.getDisplayByIndex(0);
    int w = size_.width, h = size_.height;
    if (display != nullptr && api.getDisplayGeometry != nullptr)
        api.getDisplayGeometry(display, &w, &h);
    void* window = display != nullptr ? api.createWindow(display, 0, 0, w, h) : nullptr;
    if (window == nullptr)
        return R::failure("Cannot open the frame buffer for GLES2", fbDevice_);
    gl::EglTarget target;
    target.nativeDisplay = display;
    target.nativeWindow = reinterpret_cast<std::uintptr_t>(window);
    const hal::Size size {w, h};
    target.size = [size] { return size; };
    target.rgb565 = true;
    target.showing = pages == 2 ? hal::Showing::Flipped : hal::Showing::AtOnce;
    auto s = gl::makeEglSurface(target, kVivanteFb);
    if (s)
        note_ = std::string("GLES2 ") + kVivanteFb.flavour + (pages == 2 ? ", 2 pages" : ", 1 page");
    return s;
}

base::Result<std::unique_ptr<hal::RenderSurface>> Imx6Display::createSoft()
{
    using R = base::Result<std::unique_ptr<hal::RenderSurface>>;
    if (fb_ < 0)
        return R::failure("No frame buffer", fbDevice_);
    fb_var_screeninfo var {};
    fb_fix_screeninfo fix {};
    if (::ioctl(fb_, FBIOGET_VSCREENINFO, &var) != 0 || ::ioctl(fb_, FBIOGET_FSCREENINFO, &fix) != 0)
        return R::failure("Cannot read the frame buffer's mode", fbDevice_);
    if (var.bits_per_pixel != 16)
        return R::failure("The frame buffer is not RGB565", std::to_string(var.bits_per_pixel) + " bits per pixel");
    if (! io::rgb565FrameFits(var.xres, var.yres, fix.line_length, fix.smem_len))
        return R::failure("The frame buffer cannot fit an RGB565 frame", fbDevice_);
    constexpr auto maxBackBufferWidth = std::numeric_limits<int>::max() / sizeof(std::uint32_t);
    const auto backBufferPixels = static_cast<std::uint64_t>(var.xres) * var.yres;
    if (var.xres > maxBackBufferWidth || backBufferPixels > std::vector<std::uint32_t>().max_size())
        return R::failure("The frame buffer is too large for the software renderer", fbDevice_);

    if (var.xoffset != 0 || var.yoffset != 0)
    {
        var.xoffset = 0;
        var.yoffset = 0;
        (void) ::ioctl(fb_, FBIOPAN_DISPLAY, &var); // draw on page 0
    }
    void* map = ::mmap(nullptr, fix.smem_len, PROT_READ | PROT_WRITE, MAP_SHARED, fb_, 0);
    if (map == MAP_FAILED)
        return R::failure("Cannot map the frame buffer", fbDevice_);
    size_ = {static_cast<int>(var.xres), static_cast<int>(var.yres)};
    note_ = "soft RGB565";
    return std::unique_ptr<hal::RenderSurface>(std::make_unique<FbSoftSurface>(
        fb_, map, fix.smem_len, static_cast<int>(fix.line_length / sizeof(std::uint16_t)), size_));
}

bool Imx6Display::waitForRefresh() noexcept
{
    int arg = 0;
    return fb_ >= 0 && ! window_ && ::ioctl(fb_, FBIO_WAITFORVSYNC, &arg) == 0;
}

void Imx6Display::setBacklight(float level01)
{
    level_ = std::clamp(level01, 0.0f, 1.0f);
    if (backlightMax_ <= 0 || dimmed_)
        return;
    std::ofstream out(backlightDir_ + "/brightness");
    out << io::backlightValue(level_, backlightMax_) << '\n';
    if (! out)
        APP_LOG_WARN("display", "backlight: cannot write %s/brightness", backlightDir_.c_str());
}

void Imx6Display::setDimmed(bool on)
{
    constexpr float kDimLevel = 0.1f;
    if (backlightMax_ <= 0)
        return;
    dimmed_ = on;
    std::ofstream out(backlightDir_ + "/brightness");
    out << io::backlightValue(on ? kDimLevel * level_ : level_, backlightMax_) << '\n';
}

void Imx6Display::restore() noexcept
{
    if (fb_ < 0 || ! framebufferUsed_)
        return;
    fb_fix_screeninfo fix {};
    fb_var_screeninfo var {};
    const bool varOk = ::ioctl(fb_, FBIOGET_VSCREENINFO, &var) == 0;
    if (::ioctl(fb_, FBIOGET_FSCREENINFO, &fix) == 0 && fix.smem_len > 0)
    {
        void* map = ::mmap(nullptr, fix.smem_len, PROT_READ | PROT_WRITE, MAP_SHARED, fb_, 0);
        if (map != MAP_FAILED)
        {
            const std::span memory(static_cast<std::byte*>(map), fix.smem_len);
            if (! keepPicture_)
                std::memset(map, 0, fix.smem_len);
            else if (varOk) // page 0 shows the same picture before it is panned to: what draws next draws there
                io::copyPageToFront(memory, std::size_t{var.yoffset} * fix.line_length,
                                    std::size_t{var.yres} * fix.line_length);
            ::munmap(map, fix.smem_len);
        }
    }
    if (varOk)
    {
        var.xoffset = 0;
        var.yoffset = 0;
        (void) ::ioctl(fb_, FBIOPAN_DISPLAY, &var);
    }
    int vsyncArg = 0;
    (void) ::ioctl(fb_, FBIO_WAITFORVSYNC, &vsyncArg);
}
} // namespace platform::imx6
